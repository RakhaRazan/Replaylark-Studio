#include "media/AudioEngine.hpp"

#include "core/Logger.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#define MA_NO_GENERATION
#include <miniaudio.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

namespace replaylark::media {

namespace {

int64_t steadyNowUs() noexcept {
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()
    ).count();
}

void miniaudioDataCallback(
    ma_device* device,
    void* output,
    const void* /*input*/,
    ma_uint32 frame_count
) {
    if (device == nullptr || output == nullptr) {
        return;
    }
    auto* engine = static_cast<AudioEngine*>(device->pUserData);
    if (engine != nullptr) {
        engine->onAudioCallback(static_cast<float*>(output), static_cast<uint32_t>(frame_count));
    } else {
        std::memset(
            output,
            0,
            static_cast<size_t>(frame_count) * AudioDecoder::kOutputChannels * sizeof(float)
        );
    }
}

} // namespace

struct AudioEngine::DeviceImpl {
    ma_device device{};
    bool initialized = false;
};

AudioEngine::AudioEngine() : device_(std::make_unique<DeviceImpl>()) {
    // Pre-allocate scratch for up to 8192 stereo frames at 2.0x speed (zero alloc in callback).
    callback_scratch_.resize(16384 * AudioDecoder::kOutputChannels, 0.0f);
}

AudioEngine::~AudioEngine() {
    shutdown();
}

Result<void> AudioEngine::initialize() {
    if (device_ready_.load(std::memory_order_acquire)) {
        return Result<void>::success();
    }

    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.format = ma_format_f32;
    cfg.playback.channels = AudioDecoder::kOutputChannels;
    cfg.sampleRate = AudioDecoder::kOutputSampleRate;
    cfg.dataCallback = &miniaudioDataCallback;
    cfg.pUserData = this;
    cfg.performanceProfile = ma_performance_profile_low_latency;

    const ma_result init_res = ma_device_init(nullptr, &cfg, &device_->device);
    if (init_res != MA_SUCCESS) {
        // Non-fatal: headless CI or machines without an audio endpoint fall back cleanly to PlaybackClock.
        Logger::warn(
            "AudioEngine: miniaudio WASAPI device init failed (code={}), falling back to monotonic clock",
            static_cast<int>(init_res)
        );
        device_->initialized = false;
        device_ready_.store(false, std::memory_order_release);
        return Result<void>::success();
    }

    device_->initialized = true;
    const ma_result start_res = ma_device_start(&device_->device);
    if (start_res != MA_SUCCESS) {
        Logger::warn(
            "AudioEngine: miniaudio device start failed (code={}), falling back to monotonic clock",
            static_cast<int>(start_res)
        );
        ma_device_uninit(&device_->device);
        device_->initialized = false;
        device_ready_.store(false, std::memory_order_release);
        return Result<void>::success();
    }

    device_ready_.store(true, std::memory_order_release);
    Logger::info("AudioEngine: initialized miniaudio WASAPI (48000 Hz stereo f32)");
    return Result<void>::success();
}

void AudioEngine::shutdown() noexcept {
    pause();
    closeMedia();

    if (device_ && device_->initialized) {
        ma_device_uninit(&device_->device);
        device_->initialized = false;
    }
    device_ready_.store(false, std::memory_order_release);
}

Result<void> AudioEngine::openMedia(const std::filesystem::path& path) {
    pause();
    fallback_clock_.reset();
    audio_clock_active_.store(false, std::memory_order_release);
    last_audio_pts_ms_.store(0, std::memory_order_release);
    resample_frac_ = 0.0;
    has_prev_sample_ = false;

    return decoder_.open(path);
}

void AudioEngine::closeMedia() {
    pause();
    decoder_.close();
    fallback_clock_.reset();
    audio_clock_active_.store(false, std::memory_order_release);
    last_audio_pts_ms_.store(0, std::memory_order_release);
}

void AudioEngine::play() {
    const TimecodeMs cur = currentAudioTimeMs();
    fallback_clock_.seek(cur);
    fallback_clock_.setRate(rate_.load(std::memory_order_acquire));
    fallback_clock_.play();
    last_audio_pts_ms_.store(cur, std::memory_order_release);
    last_audio_wall_us_.store(steadyNowUs(), std::memory_order_release);
    playing_.store(true, std::memory_order_release);
}

void AudioEngine::pause() {
    const TimecodeMs cur = currentAudioTimeMs();
    playing_.store(false, std::memory_order_release);
    audio_clock_active_.store(false, std::memory_order_release);
    fallback_clock_.pause();
    fallback_clock_.seek(cur);
    last_audio_pts_ms_.store(cur, std::memory_order_release);
}

void AudioEngine::seekToTimeMs(TimecodeMs ms) {
    const TimecodeMs clamped = std::max<TimecodeMs>(0, ms);
    audio_clock_active_.store(false, std::memory_order_release);
    fallback_clock_.seek(clamped);
    last_audio_pts_ms_.store(clamped, std::memory_order_release);
    last_audio_wall_us_.store(steadyNowUs(), std::memory_order_release);
    resample_frac_ = 0.0;
    has_prev_sample_ = false;
    if (decoder_.hasAudio()) {
        decoder_.seekToTimeMs(clamped);
    }
}

void AudioEngine::setRate(double rate) {
    const double clamped = std::clamp(rate, PlaybackClock::kMinRate, PlaybackClock::kMaxRate);
    const TimecodeMs cur = currentAudioTimeMs();
    rate_.store(clamped, std::memory_order_release);
    fallback_clock_.seek(cur);
    fallback_clock_.setRate(clamped);
    if (clamped > 2.0) {
        audio_clock_active_.store(false, std::memory_order_release);
    }
}

void AudioEngine::setMuted(bool muted) {
    const TimecodeMs cur = currentAudioTimeMs();
    muted_.store(muted, std::memory_order_release);
    if (muted) {
        fallback_clock_.seek(cur);
        audio_clock_active_.store(false, std::memory_order_release);
    }
}

void AudioEngine::setVolume(float volume) {
    volume_.store(std::clamp(volume, 0.0f, 1.0f), std::memory_order_release);
}

void AudioEngine::setScrubbing(bool scrubbing) {
    scrubbing_.store(scrubbing, std::memory_order_release);
    if (scrubbing) {
        audio_clock_active_.store(false, std::memory_order_release);
    }
}

TimecodeMs AudioEngine::currentAudioTimeMs() const noexcept {
    if (!playing_.load(std::memory_order_acquire)) {
        return fallback_clock_.nowMs();
    }

    const double r = rate_.load(std::memory_order_acquire);
    const bool use_audio_clock =
        device_ready_.load(std::memory_order_acquire) &&
        decoder_.hasAudio() &&
        !muted_.load(std::memory_order_acquire) &&
        !scrubbing_.load(std::memory_order_acquire) &&
        r <= 2.0 &&
        audio_clock_active_.load(std::memory_order_acquire);

    if (!use_audio_clock) {
        return fallback_clock_.nowMs();
    }

    const TimecodeMs base_ms = last_audio_pts_ms_.load(std::memory_order_acquire);
    const int64_t wall_us = last_audio_wall_us_.load(std::memory_order_acquire);
    const int64_t delta_us = std::max<int64_t>(0, steadyNowUs() - wall_us);
    // Clamp inter-callback interpolation to 60ms to prevent drift if audio stalls.
    const double clamped_ms = std::min(60.0, static_cast<double>(delta_us) / 1000.0);
    return base_ms + static_cast<TimecodeMs>(clamped_ms * r);
}

void AudioEngine::onAudioCallback(float* output, uint32_t frame_count) {
    const size_t total_floats = static_cast<size_t>(frame_count) * AudioDecoder::kOutputChannels;
    std::memset(output, 0, total_floats * sizeof(float));

    if (!playing_.load(std::memory_order_acquire) || !decoder_.hasAudio()) {
        return;
    }

    const double r = rate_.load(std::memory_order_acquire);
    const bool mute_active =
        muted_.load(std::memory_order_acquire) ||
        scrubbing_.load(std::memory_order_acquire) ||
        (r > 2.0);

    if (mute_active) {
        audio_clock_active_.store(false, std::memory_order_release);
        return;
    }

    const float gain = volume_.load(std::memory_order_acquire);
    TimecodeMs end_pts_ms = last_audio_pts_ms_.load(std::memory_order_acquire);

    if (std::abs(r - 1.0) < 0.001) {
        // Fast path: 1.0x direct copy.
        const size_t read = decoder_.readFrames(output, frame_count, &end_pts_ms);
        if (read > 0) {
            const size_t count = read * AudioDecoder::kOutputChannels;
            for (size_t i = 0; i < count; ++i) {
                output[i] *= gain;
            }
            prev_sample_l_ = output[(read - 1) * 2];
            prev_sample_r_ = output[(read - 1) * 2 + 1];
            has_prev_sample_ = true;

            last_audio_pts_ms_.store(end_pts_ms, std::memory_order_release);
            last_audio_wall_us_.store(steadyNowUs(), std::memory_order_release);
            audio_clock_active_.store(true, std::memory_order_release);
            fallback_clock_.seek(end_pts_ms);
        } else {
            audio_clock_active_.store(false, std::memory_order_release);
        }
        return;
    }

    // Rate-adjusted linear interpolation for 0.25x..2.0x playback.
    const size_t needed_src = std::min<size_t>(
        callback_scratch_.size() / AudioDecoder::kOutputChannels,
        static_cast<size_t>(std::ceil(static_cast<double>(frame_count) * r)) + 2
    );
    const size_t src_read = decoder_.readFrames(
        callback_scratch_.data(),
        needed_src,
        &end_pts_ms
    );
    if (src_read == 0) {
        audio_clock_active_.store(false, std::memory_order_release);
        return;
    }

    double pos = resample_frac_;
    for (uint32_t out_i = 0; out_i < frame_count; ++out_i) {
        const size_t idx0 = static_cast<size_t>(pos);
        if (idx0 >= src_read) {
            break;
        }
        const size_t idx1 = std::min(idx0 + 1, src_read - 1);
        const float frac = static_cast<float>(pos - static_cast<double>(idx0));

        const float l0 = callback_scratch_[idx0 * 2];
        const float r0 = callback_scratch_[idx0 * 2 + 1];
        const float l1 = callback_scratch_[idx1 * 2];
        const float r1 = callback_scratch_[idx1 * 2 + 1];

        output[out_i * 2] = (l0 + (l1 - l0) * frac) * gain;
        output[out_i * 2 + 1] = (r0 + (r1 - r0) * frac) * gain;
        pos += r;
    }
    resample_frac_ = pos - std::floor(pos);

    last_audio_pts_ms_.store(end_pts_ms, std::memory_order_release);
    last_audio_wall_us_.store(steadyNowUs(), std::memory_order_release);
    audio_clock_active_.store(true, std::memory_order_release);
    fallback_clock_.seek(end_pts_ms);
}

} // namespace replaylark::media
