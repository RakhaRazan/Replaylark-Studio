#pragma once

#include "core/Clock.hpp"
#include "core/Types.hpp"
#include "media/AudioDecoder.hpp"
#include "media/AudioMasterBus.hpp"

#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <vector>

namespace replaylark::media {

enum class ScrubProbeState : int {
    IdleSilent = 0,
    Playing200ms = 1,
    MutingRamp = 2,
    SeekAndUnmuteRamp = 3
};

struct StereoAudioLevels {
    float left_rms_db = -60.0f;
    float right_rms_db = -60.0f;
    float left_peak_db = -60.0f;
    float right_peak_db = -60.0f;
    float duck_reduction_db = 0.0f;
    bool clip_left = false;
    bool clip_right = false;
};

// Low-latency WASAPI playback engine powered by miniaudio.
// Exposes audio-master hardware sample clock, 4-state 200 ms scrub probe,
// click-free 10 ms per-sample gain ramping, and lock-free stereo VU metering.
class AudioEngine {
public:
    static constexpr TimecodeMs kScrubProbeDurationMs = 200;
    static constexpr float kGainRampMs = 10.0f; // 5-15 ms click-free linear/cosine gain ramp
    static constexpr float kClipThresholdDb = -0.3f;

    AudioEngine();
    ~AudioEngine();

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    Result<void> initialize();
    void shutdown() noexcept;

    Result<void> openMedia(const std::filesystem::path& path);
    void closeMedia();

    void suspend();
    Result<void> wakeup(TimecodeMs initial_seek_ms = 0);

    bool hasAudio() const noexcept { return decoder_.hasAudio(); }
    bool isDeviceReady() const noexcept { return device_ready_.load(std::memory_order_acquire); }

    void play();
    void pause();
    bool isPlaying() const noexcept { return playing_.load(std::memory_order_acquire); }

    void seekToTimeMs(TimecodeMs ms);
    void setRate(double rate);
    double rate() const noexcept { return rate_.load(std::memory_order_acquire); }

    void setMuted(bool muted);
    bool isMuted() const noexcept { return muted_.load(std::memory_order_acquire); }

    void setVolume(float volume); // 0.0f..1.0f
    float volume() const noexcept { return volume_.load(std::memory_order_acquire); }

    void setScrubbing(bool scrubbing);

    // 4-state 200 ms Audio Scrub Probe:
    // Playing200ms -> MutingRamp -> SeekAndUnmuteRamp -> IdleSilent.
    // Ignores tiny deltas <= 200 ms while active to eliminate scrub stutter.
    void scrubProbeTo(TimecodeMs time_ms);
    void stopScrubProbe();
    ScrubProbeState scrubProbeState() const noexcept {
        return static_cast<ScrubProbeState>(scrub_probe_state_.load(std::memory_order_acquire));
    }

    // Master media clock in milliseconds & monotonic hardware sample counter.
    TimecodeMs currentAudioTimeMs() const noexcept;
    uint64_t hardwareFramesPlayed() const noexcept {
        return hw_frames_played_.load(std::memory_order_acquire);
    }
    uint32_t outputSampleRate() const noexcept { return AudioDecoder::kOutputSampleRate; }
    double outputBufferLatencyMs() const noexcept {
        return output_buffer_latency_ms_.load(std::memory_order_acquire);
    }
    bool isAudioClockActive() const noexcept {
        return audio_clock_active_.load(std::memory_order_acquire);
    }

    // Lock-free stereo peak & RMS VU metering (+ VO ducking gain reduction dB).
    StereoAudioLevels stereoLevels() const noexcept;
    void resetClipLatch() noexcept;
    AudioMasterBus& masterBus() noexcept { return master_bus_; }
    const AudioMasterBus& masterBus() const noexcept { return master_bus_; }

    // Pure testable per-sample click-free gain ramp helper (5-15 ms cosine/linear ramp).
    static void applyGainRamp(
        float* stereo_interleaved,
        size_t frame_count,
        float& current_gain,
        float target_gain,
        int sample_rate = AudioDecoder::kOutputSampleRate,
        float ramp_ms = kGainRampMs
    ) noexcept;

    // Invoked by the miniaudio WASAPI data callback (internal).
    void onAudioCallback(float* output, uint32_t frame_count);

private:
    struct DeviceImpl;

    void updateMeteringLockFree(const float* stereo_interleaved, uint32_t frame_count) noexcept;

    AudioDecoder decoder_;
    PlaybackClock fallback_clock_;
    std::unique_ptr<DeviceImpl> device_;

    std::atomic<bool> device_ready_{false};
    std::atomic<bool> playing_{false};
    std::atomic<bool> muted_{false};
    std::atomic<bool> scrubbing_{false};
    std::atomic<float> volume_{0.85f};
    std::atomic<double> rate_{1.0};

    // Audio callback clock state (lock-free read via atomics).
    std::atomic<bool> audio_clock_active_{false};
    std::atomic<TimecodeMs> last_audio_pts_ms_{0};
    std::atomic<int64_t> last_audio_wall_us_{0};
    std::atomic<uint64_t> hw_frames_played_{0};
    std::atomic<double> output_buffer_latency_ms_{10.0};

    // 4-state 200 ms Audio Scrub Probe state (lock-free atomics).
    std::atomic<int> scrub_probe_state_{static_cast<int>(ScrubProbeState::IdleSilent)};
    std::atomic<TimecodeMs> scrub_probe_anchor_ms_{-10000};
    std::atomic<TimecodeMs> scrub_probe_pending_ms_{-1};
    std::atomic<bool> scrub_probe_has_pending_{false};
    uint32_t scrub_probe_frames_remaining_ = 0;

    // Lock-free stereo VU meter atomics.
    std::atomic<float> level_left_rms_db_{-60.0f};
    std::atomic<float> level_right_rms_db_{-60.0f};
    std::atomic<float> level_left_peak_db_{-60.0f};
    std::atomic<float> level_right_peak_db_{-60.0f};
    std::atomic<bool> clip_left_{false};
    std::atomic<bool> clip_right_{false};

    // Callback-only gain ramp & resampler state (zero mutex, zero alloc in callback).
    AudioMasterBus master_bus_;
    std::vector<float> callback_scratch_;
    float current_gain_ = 0.0f;
    double resample_frac_ = 0.0;
    float prev_sample_l_ = 0.0f;
    float prev_sample_r_ = 0.0f;
    bool has_prev_sample_ = false;
};

} // namespace replaylark::media
