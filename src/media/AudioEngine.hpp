#pragma once

#include "core/Clock.hpp"
#include "core/Types.hpp"
#include "media/AudioDecoder.hpp"

#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <vector>

namespace replaylark::media {

// Low-latency WASAPI playback engine powered by miniaudio.
// Exposes master A/V clock (currentAudioTimeMs) with automatic fallback to PlaybackClock
// when muted, scrubbing, rate > 2.0x, or playing video-only media.
class AudioEngine {
public:
    AudioEngine();
    ~AudioEngine();

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    Result<void> initialize();
    void shutdown() noexcept;

    Result<void> openMedia(const std::filesystem::path& path);
    void closeMedia();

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

    // Master media clock in milliseconds.
    TimecodeMs currentAudioTimeMs() const noexcept;

    // Invoked by the miniaudio WASAPI data callback (internal).
    void onAudioCallback(float* output, uint32_t frame_count);

private:
    struct DeviceImpl;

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

    // Callback-only scratch buffer for rate-adjusted linear resampling (pre-allocated on init).
    std::vector<float> callback_scratch_;
    double resample_frac_ = 0.0;
    float prev_sample_l_ = 0.0f;
    float prev_sample_r_ = 0.0f;
    bool has_prev_sample_ = false;
};

} // namespace replaylark::media
