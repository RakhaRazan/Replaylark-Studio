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

    if (device_->device.playback.internalPeriodSizeInFrames > 0) {
        const double latency_ms =
            (static_cast<double>(device_->device.playback.internalPeriodSizeInFrames) * 1000.0) /
            static_cast<double>(AudioDecoder::kOutputSampleRate);
        output_buffer_latency_ms_.store(std::clamp(latency_ms, 2.0, 40.0), std::memory_order_release);
    }
    device_ready_.store(true, std::memory_order_release);
    Logger::info("AudioEngine: initialized miniaudio WASAPI (48000 Hz stereo f32)");
    return Result<void>::success();
}

void AudioEngine::suspend() {
    pause();
    stopScrubProbe();
    decoder_.suspend();
}

Result<void> AudioEngine::wakeup(TimecodeMs initial_seek_ms) {
    return decoder_.wakeup(initial_seek_ms);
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
    } else {
        stopScrubProbe();
    }
}

void AudioEngine::scrubProbeTo(TimecodeMs time_ms) {
    const TimecodeMs clamped = std::max<TimecodeMs>(0, time_ms);
    const auto state = scrubProbeState();
    const TimecodeMs prev_anchor = scrub_probe_anchor_ms_.load(std::memory_order_acquire);

    // Ignore tiny scrub deltas <= 200 ms while already playing a scrub snippet to prevent stutter.
    if ((state == ScrubProbeState::Playing200ms || state == ScrubProbeState::SeekAndUnmuteRamp) &&
        std::abs(clamped - prev_anchor) <= kScrubProbeDurationMs) {
        return;
    }

    scrub_probe_pending_ms_.store(clamped, std::memory_order_release);
    scrub_probe_has_pending_.store(true, std::memory_order_release);

    if (state == ScrubProbeState::IdleSilent) {
        scrub_probe_anchor_ms_.store(clamped, std::memory_order_release);
        if (decoder_.hasAudio()) {
            decoder_.seekToTimeMs(clamped);
        }
        scrub_probe_has_pending_.store(false, std::memory_order_release);
        scrub_probe_state_.store(
            static_cast<int>(ScrubProbeState::SeekAndUnmuteRamp),
            std::memory_order_release
        );
    } else if (state == ScrubProbeState::Playing200ms) {
        // Transition smoothly: Playing200ms -> MutingRamp -> SeekAndUnmuteRamp.
        scrub_probe_state_.store(
            static_cast<int>(ScrubProbeState::MutingRamp),
            std::memory_order_release
        );
    }
}

void AudioEngine::stopScrubProbe() {
    scrub_probe_has_pending_.store(false, std::memory_order_release);
    const auto state = scrubProbeState();
    if (state != ScrubProbeState::IdleSilent) {
        scrub_probe_state_.store(
            static_cast<int>(ScrubProbeState::MutingRamp),
            std::memory_order_release
        );
    }
}

StereoAudioLevels AudioEngine::stereoLevels() const noexcept {
    StereoAudioLevels lv;
    lv.left_rms_db = level_left_rms_db_.load(std::memory_order_acquire);
    lv.right_rms_db = level_right_rms_db_.load(std::memory_order_acquire);
    lv.left_peak_db = level_left_peak_db_.load(std::memory_order_acquire);
    lv.right_peak_db = level_right_peak_db_.load(std::memory_order_acquire);
    lv.duck_reduction_db = master_bus_.duckReductionDb();
    lv.clip_left = clip_left_.load(std::memory_order_acquire);
    lv.clip_right = clip_right_.load(std::memory_order_acquire);
    return lv;
}

void AudioEngine::resetClipLatch() noexcept {
    clip_left_.store(false, std::memory_order_release);
    clip_right_.store(false, std::memory_order_release);
}

void AudioEngine::applyGainRamp(
    float* stereo_interleaved,
    size_t frame_count,
    float& current_gain,
    float target_gain,
    int sample_rate,
    float ramp_ms
) noexcept {
    if (stereo_interleaved == nullptr || frame_count == 0) {
        return;
    }
    const float ramp_samples = std::max(1.0f, (static_cast<float>(sample_rate) * ramp_ms) / 1000.0f);
    const float max_step = 1.0f / ramp_samples;
    for (size_t i = 0; i < frame_count; ++i) {
        const float diff = target_gain - current_gain;
        if (std::abs(diff) <= max_step) {
            current_gain = target_gain;
        } else {
            current_gain += (diff > 0.0f) ? max_step : -max_step;
        }
        stereo_interleaved[i * 2] *= current_gain;
        stereo_interleaved[i * 2 + 1] *= current_gain;
    }
}

void AudioEngine::updateMeteringLockFree(
    const float* stereo_interleaved,
    uint32_t frame_count
) noexcept {
    if (stereo_interleaved == nullptr || frame_count == 0) {
        level_left_rms_db_.store(-60.0f, std::memory_order_release);
        level_right_rms_db_.store(-60.0f, std::memory_order_release);
        level_left_peak_db_.store(-60.0f, std::memory_order_release);
        level_right_peak_db_.store(-60.0f, std::memory_order_release);
        return;
    }

    double sum_sq_l = 0.0;
    double sum_sq_r = 0.0;
    float peak_l = 0.0f;
    float peak_r = 0.0f;

    for (uint32_t i = 0; i < frame_count; ++i) {
        const float l = stereo_interleaved[i * 2];
        const float r = stereo_interleaved[i * 2 + 1];
        const float al = std::abs(l);
        const float ar = std::abs(r);
        if (al > peak_l) peak_l = al;
        if (ar > peak_r) peak_r = ar;
        sum_sq_l += static_cast<double>(l) * static_cast<double>(l);
        sum_sq_r += static_cast<double>(r) * static_cast<double>(r);
    }

    const auto toDb = [](float v) noexcept -> float {
        if (v <= 1e-6f) return -60.0f;
        return std::clamp(20.0f * std::log10(v), -60.0f, 0.0f);
    };

    const float rms_l_db = toDb(static_cast<float>(std::sqrt(sum_sq_l / static_cast<double>(frame_count))));
    const float rms_r_db = toDb(static_cast<float>(std::sqrt(sum_sq_r / static_cast<double>(frame_count))));
    const float peak_l_db = toDb(peak_l);
    const float peak_r_db = toDb(peak_r);

    level_left_rms_db_.store(rms_l_db, std::memory_order_release);
    level_right_rms_db_.store(rms_r_db, std::memory_order_release);
    level_left_peak_db_.store(peak_l_db, std::memory_order_release);
    level_right_peak_db_.store(peak_r_db, std::memory_order_release);

    if (peak_l_db > kClipThresholdDb) {
        clip_left_.store(true, std::memory_order_release);
    }
    if (peak_r_db > kClipThresholdDb) {
        clip_right_.store(true, std::memory_order_release);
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

    if (!decoder_.hasAudio()) {
        current_gain_ = 0.0f;
        updateMeteringLockFree(output, frame_count);
        return;
    }

    const float user_vol = volume_.load(std::memory_order_acquire);
    const bool is_muted = muted_.load(std::memory_order_acquire);
    const bool is_scrubbing = scrubbing_.load(std::memory_order_acquire);

    // 4-state 200 ms Audio Scrub Probe path when scrubbing (or finishing a probe fade-out).
    const auto probe_state = scrubProbeState();
    if (is_scrubbing || probe_state != ScrubProbeState::IdleSilent) {
        audio_clock_active_.store(false, std::memory_order_release);
        if (probe_state == ScrubProbeState::IdleSilent || is_muted) {
            current_gain_ = 0.0f;
            updateMeteringLockFree(output, frame_count);
            return;
        }

        if (probe_state == ScrubProbeState::MutingRamp) {
            TimecodeMs end_ms = 0;
            (void)decoder_.readFrames(output, frame_count, &end_ms);
            applyGainRamp(output, frame_count, current_gain_, 0.0f);
            if (current_gain_ <= 0.0005f) {
                current_gain_ = 0.0f;
                if (scrub_probe_has_pending_.exchange(false, std::memory_order_acq_rel)) {
                    const TimecodeMs next_ms = scrub_probe_pending_ms_.load(std::memory_order_acquire);
                    scrub_probe_anchor_ms_.store(next_ms, std::memory_order_release);
                    decoder_.seekToTimeMs(next_ms);
                    scrub_probe_state_.store(
                        static_cast<int>(ScrubProbeState::SeekAndUnmuteRamp),
                        std::memory_order_release
                    );
                } else {
                    scrub_probe_state_.store(
                        static_cast<int>(ScrubProbeState::IdleSilent),
                        std::memory_order_release
                    );
                }
            }
            updateMeteringLockFree(output, frame_count);
            return;
        }

        if (probe_state == ScrubProbeState::SeekAndUnmuteRamp) {
            TimecodeMs end_ms = 0;
            const size_t read = decoder_.readFrames(output, frame_count, &end_ms);
            if (read > 0) {
                applyGainRamp(output, read, current_gain_, user_vol);
                scrub_probe_frames_remaining_ = static_cast<uint32_t>(
                    (kScrubProbeDurationMs * AudioDecoder::kOutputSampleRate) / 1000
                );
                scrub_probe_state_.store(
                    static_cast<int>(ScrubProbeState::Playing200ms),
                    std::memory_order_release
                );
            }
            updateMeteringLockFree(output, frame_count);
            return;
        }

        if (probe_state == ScrubProbeState::Playing200ms) {
            TimecodeMs end_ms = 0;
            const size_t read = decoder_.readFrames(output, frame_count, &end_ms);
            applyGainRamp(output, read, current_gain_, user_vol);
            if (scrub_probe_frames_remaining_ <= frame_count) {
                scrub_probe_frames_remaining_ = 0;
                scrub_probe_state_.store(
                    static_cast<int>(ScrubProbeState::MutingRamp),
                    std::memory_order_release
                );
            } else {
                scrub_probe_frames_remaining_ -= frame_count;
            }
            updateMeteringLockFree(output, frame_count);
            return;
        }
    }

    const double r = rate_.load(std::memory_order_acquire);
    const bool mute_active =
        !playing_.load(std::memory_order_acquire) ||
        is_muted ||
        (r <= 0.0) ||
        (r > 2.0);

    if (mute_active) {
        audio_clock_active_.store(false, std::memory_order_release);
        if (current_gain_ > 0.0005f) {
            // Smooth 10 ms fade-out to zero (eliminates mute/pause/Stop-Frame click!).
            TimecodeMs dummy_ms = 0;
            (void)decoder_.readFrames(output, frame_count, &dummy_ms);
            applyGainRamp(output, frame_count, current_gain_, 0.0f);
        } else {
            current_gain_ = 0.0f;
        }
        updateMeteringLockFree(output, frame_count);
        return;
    }

    TimecodeMs end_pts_ms = last_audio_pts_ms_.load(std::memory_order_acquire);

    if (std::abs(r - 1.0) < 0.001) {
        // Fast path: 1.0x direct copy + click-free gain ramp + single post-mix limiter.
        const size_t read = decoder_.readFrames(output, frame_count, &end_pts_ms);
        if (read > 0) {
            applyGainRamp(output, read, current_gain_, user_vol);
            master_bus_.applyMasterLimiter(output, read, AudioDecoder::kOutputSampleRate);
            prev_sample_l_ = output[(read - 1) * 2];
            prev_sample_r_ = output[(read - 1) * 2 + 1];
            has_prev_sample_ = true;

            hw_frames_played_.fetch_add(read, std::memory_order_acq_rel);
            last_audio_pts_ms_.store(end_pts_ms, std::memory_order_release);
            last_audio_wall_us_.store(steadyNowUs(), std::memory_order_release);
            audio_clock_active_.store(true, std::memory_order_release);
            fallback_clock_.seek(end_pts_ms);
        } else {
            audio_clock_active_.store(false, std::memory_order_release);
        }
        updateMeteringLockFree(output, frame_count);
        return;
    }

    // Rate-adjusted linear interpolation for 0.25x..2.0x playback + click-free gain ramp.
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
        updateMeteringLockFree(output, frame_count);
        return;
    }

    double pos = resample_frac_;
    uint32_t produced = 0;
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

        output[out_i * 2] = l0 + (l1 - l0) * frac;
        output[out_i * 2 + 1] = r0 + (r1 - r0) * frac;
        pos += r;
        ++produced;
    }
    resample_frac_ = pos - std::floor(pos);
    applyGainRamp(output, produced, current_gain_, user_vol);
    master_bus_.applyMasterLimiter(output, produced, AudioDecoder::kOutputSampleRate);

    hw_frames_played_.fetch_add(produced, std::memory_order_acq_rel);
    last_audio_pts_ms_.store(end_pts_ms, std::memory_order_release);
    last_audio_wall_us_.store(steadyNowUs(), std::memory_order_release);
    audio_clock_active_.store(true, std::memory_order_release);
    fallback_clock_.seek(end_pts_ms);
    updateMeteringLockFree(output, frame_count);
}

} // namespace replaylark::media
