#include "media/VoiceOverRecorder.hpp"
#include "core/PortablePaths.hpp"

// Note: MINIAUDIO_IMPLEMENTATION is already compiled in AudioEngine.cpp.
#include <miniaudio.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <sstream>

namespace replaylark::media {

namespace {

// Deterministic RAII wrapper for ma_context (Audit Gate A1).
class ScopedMaContext {
public:
    ScopedMaContext() noexcept = default;
    ~ScopedMaContext() noexcept { uninit(); }

    ScopedMaContext(const ScopedMaContext&) = delete;
    ScopedMaContext& operator=(const ScopedMaContext&) = delete;

    ma_result init() noexcept {
        if (initialized_) {
            return MA_SUCCESS;
        }
        ma_backend backends[] = { ma_backend_wasapi };
        ma_result res = ma_context_init(backends, 1, nullptr, &ctx_);
        if (res != MA_SUCCESS) {
            res = ma_context_init(nullptr, 0, nullptr, &ctx_);
        }
        if (res == MA_SUCCESS) {
            initialized_ = true;
        }
        return res;
    }

    void uninit() noexcept {
        if (initialized_) {
            ma_context_uninit(&ctx_);
            initialized_ = false;
        }
    }

    ma_context* raw() noexcept { return initialized_ ? &ctx_ : nullptr; }

private:
    ma_context ctx_{};
    bool initialized_ = false;
};

// Deterministic RAII wrapper for ma_device (Audit Gate A1).
class ScopedMaDevice {
public:
    ScopedMaDevice() noexcept = default;
    ~ScopedMaDevice() noexcept { uninit(); }

    ScopedMaDevice(const ScopedMaDevice&) = delete;
    ScopedMaDevice& operator=(const ScopedMaDevice&) = delete;

    ma_result init(ma_context* ctx, const ma_device_config* config) noexcept {
        uninit();
        const ma_result res = ma_device_init(ctx, config, &device_);
        if (res == MA_SUCCESS) {
            initialized_ = true;
        }
        return res;
    }

    ma_result start() noexcept {
        if (!initialized_) {
            return MA_DEVICE_NOT_INITIALIZED;
        }
        return ma_device_start(&device_);
    }

    void stop() noexcept {
        if (initialized_) {
            ma_device_stop(&device_);
        }
    }

    void uninit() noexcept {
        if (initialized_) {
            ma_device_uninit(&device_);
            initialized_ = false;
        }
    }

    bool isInitialized() const noexcept { return initialized_; }

private:
    ma_device device_{};
    bool initialized_ = false;
};

void writeLe16(uint8_t* dst, uint16_t val) noexcept {
    dst[0] = static_cast<uint8_t>(val & 0xFFu);
    dst[1] = static_cast<uint8_t>((val >> 8) & 0xFFu);
}

void writeLe32(uint8_t* dst, uint32_t val) noexcept {
    dst[0] = static_cast<uint8_t>(val & 0xFFu);
    dst[1] = static_cast<uint8_t>((val >> 8) & 0xFFu);
    dst[2] = static_cast<uint8_t>((val >> 16) & 0xFFu);
    dst[3] = static_cast<uint8_t>((val >> 24) & 0xFFu);
}

std::array<uint8_t, 44> buildWavHeader(
    uint32_t data_bytes,
    uint32_t sample_rate,
    uint32_t channels,
    bool is_float32
) noexcept {
    std::array<uint8_t, 44> hdr{};
    const uint16_t audio_format = is_float32 ? 3u : 1u; // 1 = PCM, 3 = IEEE float
    const uint16_t bits_per_sample = is_float32 ? 32u : 16u;
    const uint16_t block_align = static_cast<uint16_t>(channels * (bits_per_sample / 8u));
    const uint32_t byte_rate = sample_rate * block_align;
    const uint32_t riff_size = 36u + data_bytes;

    std::memcpy(hdr.data() + 0, "RIFF", 4);
    writeLe32(hdr.data() + 4, riff_size);
    std::memcpy(hdr.data() + 8, "WAVE", 4);
    std::memcpy(hdr.data() + 12, "fmt ", 4);
    writeLe32(hdr.data() + 16, 16u);
    writeLe16(hdr.data() + 20, audio_format);
    writeLe16(hdr.data() + 22, static_cast<uint16_t>(channels));
    writeLe32(hdr.data() + 24, sample_rate);
    writeLe32(hdr.data() + 28, byte_rate);
    writeLe16(hdr.data() + 32, block_align);
    writeLe16(hdr.data() + 34, bits_per_sample);
    std::memcpy(hdr.data() + 36, "data", 4);
    writeLe32(hdr.data() + 40, data_bytes);
    return hdr;
}

} // namespace

struct VoiceOverRecorder::Impl {
    ScopedMaContext context;
    ScopedMaDevice device;

    VoiceOverConfig config;
    std::filesystem::path target_path;
    std::filesystem::path tmp_path;

    std::mutex file_mutex;
    std::ofstream file_stream;
    uint64_t total_pcm_bytes = 0;

    std::atomic<bool> recording{false};
    std::atomic<float> peak_level{0.0f};
    std::atomic<uint64_t> total_frames{0};
    std::atomic<bool> write_failed{false};

    static void dataCallback(
        ma_device* pDevice,
        void* pOutput,
        const void* pInput,
        ma_uint32 frameCount
    ) {
        (void)pOutput;
        auto* self = static_cast<Impl*>(pDevice->pUserData);
        if (self == nullptr || pInput == nullptr || frameCount == 0) {
            return;
        }
        if (!self->recording.load(std::memory_order_acquire)) {
            return;
        }

        const uint32_t ch = std::max<uint32_t>(1u, self->config.channels);
        const size_t sample_count = static_cast<size_t>(frameCount) * ch;
        float peak = 0.0f;

        if (self->config.use_float32) {
            const auto* samples = static_cast<const float*>(pInput);
            for (size_t i = 0; i < sample_count; ++i) {
                const float v = std::abs(samples[i]);
                if (v > peak) {
                    peak = v;
                }
            }
        } else {
            const auto* samples = static_cast<const int16_t*>(pInput);
            for (size_t i = 0; i < sample_count; ++i) {
                const float v = std::abs(static_cast<float>(samples[i])) / 32768.0f;
                if (v > peak) {
                    peak = v;
                }
            }
        }

        peak = std::clamp(peak, 0.0f, 1.0f);
        self->peak_level.store(peak, std::memory_order_release);

        const size_t bytes_per_sample = self->config.use_float32 ? sizeof(float) : sizeof(int16_t);
        const size_t byte_count = sample_count * bytes_per_sample;

        std::lock_guard<std::mutex> lock(self->file_mutex);
        if (self->file_stream.is_open() && !self->write_failed.load(std::memory_order_relaxed)) {
            self->file_stream.write(
                static_cast<const char*>(pInput),
                static_cast<std::streamsize>(byte_count)
            );
            if (!self->file_stream) {
                self->write_failed.store(true, std::memory_order_release);
            } else {
                self->total_pcm_bytes += byte_count;
                self->total_frames.fetch_add(frameCount, std::memory_order_relaxed);
            }
        }
    }
};

VoiceOverRecorder::VoiceOverRecorder()
    : impl_(std::make_unique<Impl>()) {}

VoiceOverRecorder::~VoiceOverRecorder() noexcept {
    if (impl_ && impl_->recording.load(std::memory_order_acquire)) {
        (void)stopRecording();
    }
}

std::filesystem::path VoiceOverRecorder::buildDefaultOutputPath(
    const std::filesystem::path& project_dir
) {
    const auto now = std::chrono::system_clock::now();
    const auto ms_part = std::chrono::duration_cast<std::chrono::milliseconds>(
        now.time_since_epoch()
    ).count() % 1000;
    const std::time_t now_t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_local{};
    localtime_s(&tm_local, &now_t);

    std::ostringstream oss;
    oss << "vo_"
        << std::put_time(&tm_local, "%Y%m%d_%H%M%S")
        << "_"
        << std::setw(3) << std::setfill('0') << ms_part
        << ".wav";

    return project_dir / L"voiceovers" / PortablePaths::utf8ToWide(oss.str());
}

Result<std::vector<CaptureDeviceInfo>> VoiceOverRecorder::listCaptureDevices() const {
    ScopedMaContext ctx;
    if (ctx.init() != MA_SUCCESS) {
        return Result<std::vector<CaptureDeviceInfo>>::failure(
            ErrorCode::HardwareError,
            "Audio capture subsystem unavailable"
        );
    }

    ma_device_info* capture_infos = nullptr;
    ma_uint32 capture_count = 0;
    const ma_result res = ma_context_get_devices(
        ctx.raw(),
        nullptr,
        nullptr,
        &capture_infos,
        &capture_count
    );
    if (res != MA_SUCCESS) {
        return Result<std::vector<CaptureDeviceInfo>>::failure(
            ErrorCode::HardwareError,
            "Failed to enumerate audio capture devices"
        );
    }

    std::vector<CaptureDeviceInfo> devices;
    devices.reserve(capture_count);
    for (ma_uint32 i = 0; i < capture_count; ++i) {
        CaptureDeviceInfo info;
        info.id = "capture_" + std::to_string(i);
        info.name = capture_infos[i].name;
        info.is_default = (capture_infos[i].isDefault != 0);
        devices.push_back(std::move(info));
    }

    return Result<std::vector<CaptureDeviceInfo>>::success(std::move(devices));
}

Result<void> VoiceOverRecorder::startRecording(
    const std::filesystem::path& out_path,
    const VoiceOverConfig& config
) {
    if (out_path.empty()) {
        return Result<void>::failure(ErrorCode::InvalidArgument, "Output WAV path is empty");
    }
    if (impl_->recording.load(std::memory_order_acquire)) {
        return Result<void>::failure(ErrorCode::AlreadyRunning, "Voice-over recording already active");
    }

    VoiceOverConfig sanitized = config;
    if (sanitized.sample_rate == 0) {
        sanitized.sample_rate = 48000;
    }
    if (sanitized.channels != 1 && sanitized.channels != 2) {
        sanitized.channels = 1;
    }

    if (impl_->context.init() != MA_SUCCESS) {
        return Result<void>::failure(
            ErrorCode::HardwareError,
            "Failed to initialize WASAPI audio capture context"
        );
    }

    ma_device_info* capture_infos = nullptr;
    ma_uint32 capture_count = 0;
    const ma_result enum_res = ma_context_get_devices(
        impl_->context.raw(),
        nullptr,
        nullptr,
        &capture_infos,
        &capture_count
    );
    if (enum_res != MA_SUCCESS || capture_count == 0 || capture_infos == nullptr) {
        impl_->context.uninit();
        return Result<void>::failure(
            ErrorCode::HardwareError,
            "No microphone capture device connected"
        );
    }

    ma_device_id selected_id{};
    bool has_selected_id = false;
    if (!sanitized.device_id.empty()) {
        for (ma_uint32 i = 0; i < capture_count; ++i) {
            const std::string idx_id = "capture_" + std::to_string(i);
            if (sanitized.device_id == idx_id || sanitized.device_id == capture_infos[i].name) {
                selected_id = capture_infos[i].id;
                has_selected_id = true;
                break;
            }
        }
    }

    std::error_code ec;
    if (out_path.has_parent_path()) {
        std::filesystem::create_directories(out_path.parent_path(), ec);
        if (ec) {
            impl_->context.uninit();
            return Result<void>::failure(
                ErrorCode::IoError,
                "Failed to create voice-over directory"
            );
        }
    }

    std::filesystem::path tmp_path = out_path;
    tmp_path += L".tmp";

    {
        std::lock_guard<std::mutex> lock(impl_->file_mutex);
        impl_->file_stream.open(tmp_path, std::ios::binary | std::ios::trunc);
        if (!impl_->file_stream.is_open()) {
            impl_->context.uninit();
            return Result<void>::failure(
                ErrorCode::IoError,
                "Failed to open temporary voice-over WAV file"
            );
        }
        const auto placeholder = buildWavHeader(
            0u,
            sanitized.sample_rate,
            sanitized.channels,
            sanitized.use_float32
        );
        impl_->file_stream.write(
            reinterpret_cast<const char*>(placeholder.data()),
            static_cast<std::streamsize>(placeholder.size())
        );
        impl_->total_pcm_bytes = 0;
    }

    impl_->config = sanitized;
    impl_->target_path = out_path;
    impl_->tmp_path = tmp_path;
    impl_->total_frames.store(0, std::memory_order_relaxed);
    impl_->peak_level.store(0.0f, std::memory_order_relaxed);
    impl_->write_failed.store(false, std::memory_order_relaxed);

    ma_device_config dev_cfg = ma_device_config_init(ma_device_type_capture);
    dev_cfg.capture.format = sanitized.use_float32 ? ma_format_f32 : ma_format_s16;
    dev_cfg.capture.channels = sanitized.channels;
    dev_cfg.sampleRate = sanitized.sample_rate;
    dev_cfg.dataCallback = &Impl::dataCallback;
    dev_cfg.pUserData = impl_.get();
    if (has_selected_id) {
        dev_cfg.capture.pDeviceID = &selected_id;
    }

    if (impl_->device.init(impl_->context.raw(), &dev_cfg) != MA_SUCCESS) {
        std::lock_guard<std::mutex> lock(impl_->file_mutex);
        impl_->file_stream.close();
        std::filesystem::remove(tmp_path, ec);
        impl_->context.uninit();
        return Result<void>::failure(
            ErrorCode::HardwareError,
            "Failed to open WASAPI microphone capture device"
        );
    }

    impl_->recording.store(true, std::memory_order_release);
    if (impl_->device.start() != MA_SUCCESS) {
        impl_->recording.store(false, std::memory_order_release);
        impl_->device.uninit();
        {
            std::lock_guard<std::mutex> lock(impl_->file_mutex);
            impl_->file_stream.close();
            std::filesystem::remove(tmp_path, ec);
        }
        impl_->context.uninit();
        return Result<void>::failure(
            ErrorCode::HardwareError,
            "Failed to start WASAPI microphone capture stream"
        );
    }

    return Result<void>::success();
}

Result<std::filesystem::path> VoiceOverRecorder::stopRecording() {
    if (!impl_->recording.exchange(false, std::memory_order_acq_rel)) {
        return Result<std::filesystem::path>::failure(
            ErrorCode::InvalidArgument,
            "Voice-over recorder is not currently recording"
        );
    }

    impl_->device.stop();
    impl_->device.uninit();
    impl_->context.uninit();
    impl_->peak_level.store(0.0f, std::memory_order_release);

    std::filesystem::path final_path;
    std::filesystem::path tmp_path;
    bool io_error = impl_->write_failed.load(std::memory_order_acquire);

    {
        std::lock_guard<std::mutex> lock(impl_->file_mutex);
        final_path = impl_->target_path;
        tmp_path = impl_->tmp_path;

        if (impl_->file_stream.is_open()) {
            const uint32_t clamped_bytes = static_cast<uint32_t>(
                std::min<uint64_t>(impl_->total_pcm_bytes, 0xFFFFFF00ULL)
            );
            const auto final_header = buildWavHeader(
                clamped_bytes,
                impl_->config.sample_rate,
                impl_->config.channels,
                impl_->config.use_float32
            );
            impl_->file_stream.seekp(0, std::ios::beg);
            impl_->file_stream.write(
                reinterpret_cast<const char*>(final_header.data()),
                static_cast<std::streamsize>(final_header.size())
            );
            impl_->file_stream.flush();
            if (!impl_->file_stream) {
                io_error = true;
            }
            impl_->file_stream.close();
        }
    }

    if (io_error) {
        std::error_code ec;
        std::filesystem::remove(tmp_path, ec);
        return Result<std::filesystem::path>::failure(
            ErrorCode::IoError,
            "I/O error occurred while writing voice-over WAV file"
        );
    }

    const auto move_res = PortablePaths::atomicMoveFile(tmp_path, final_path);
    if (!move_res) {
        return Result<std::filesystem::path>::failure(
            move_res.error().code,
            move_res.error().message
        );
    }

    return Result<std::filesystem::path>::success(std::move(final_path));
}

bool VoiceOverRecorder::isRecording() const noexcept {
    return impl_ && impl_->recording.load(std::memory_order_acquire);
}

float VoiceOverRecorder::peakLevel() const noexcept {
    return impl_ ? impl_->peak_level.load(std::memory_order_acquire) : 0.0f;
}

TimecodeMs VoiceOverRecorder::recordedDurationMs() const noexcept {
    if (!impl_ || impl_->config.sample_rate == 0) {
        return 0;
    }
    const uint64_t frames = impl_->total_frames.load(std::memory_order_relaxed);
    return static_cast<TimecodeMs>((frames * 1000ULL) / impl_->config.sample_rate);
}

Result<void> VoiceOverRecorder::writeWavFileAtomic(
    const std::filesystem::path& out_path,
    const void* pcm_data,
    size_t pcm_bytes,
    uint32_t sample_rate,
    uint32_t channels,
    bool is_float32
) {
    if (out_path.empty() || sample_rate == 0 || (channels != 1 && channels != 2)) {
        return Result<void>::failure(ErrorCode::InvalidArgument, "Invalid WAV output parameters");
    }

    std::error_code ec;
    if (out_path.has_parent_path()) {
        std::filesystem::create_directories(out_path.parent_path(), ec);
        if (ec) {
            return Result<void>::failure(ErrorCode::IoError, "Failed to create WAV directory");
        }
    }

    std::filesystem::path tmp_path = out_path;
    tmp_path += L".tmp";

    const uint32_t clamped_bytes = static_cast<uint32_t>(
        std::min<uint64_t>(pcm_bytes, 0xFFFFFF00ULL)
    );
    const auto header = buildWavHeader(clamped_bytes, sample_rate, channels, is_float32);

    {
        std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return Result<void>::failure(ErrorCode::IoError, "Failed to create temporary WAV file");
        }
        ofs.write(
            reinterpret_cast<const char*>(header.data()),
            static_cast<std::streamsize>(header.size())
        );
        if (pcm_data != nullptr && clamped_bytes > 0) {
            ofs.write(
                static_cast<const char*>(pcm_data),
                static_cast<std::streamsize>(clamped_bytes)
            );
        }
        ofs.flush();
        if (!ofs) {
            ofs.close();
            std::filesystem::remove(tmp_path, ec);
            return Result<void>::failure(ErrorCode::IoError, "Failed to write WAV payload");
        }
    }

    return PortablePaths::atomicMoveFile(tmp_path, out_path);
}

} // namespace replaylark::media
