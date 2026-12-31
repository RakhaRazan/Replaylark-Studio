#pragma once

#include "core/Types.hpp"
#include "timeline/SequenceModel.hpp"
#include "timeline/TimeRemapper.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>

namespace replaylark::media {

// Atomic CAS stale-frame drop token shared between caller and async decode worker.
// Prevents obsolete scrub/seek tasks from burning CPU cycles when a newer target arrives.
class DecodeTaskState {
public:
    static constexpr uint8_t kDropBit = 0x1;
    static constexpr uint8_t kStartBit = 0x2;

    DecodeTaskState() noexcept = default;

    // Called by the worker right before decoding starts.
    // Returns true if transition 0 -> kStartBit succeeded, false if already dropped.
    bool tryStart() noexcept {
        uint8_t expected = 0;
        return bits_.compare_exchange_strong(
            expected,
            kStartBit,
            std::memory_order_acq_rel,
            std::memory_order_acquire
        );
    }

    // Called by the producer when a newer target supersedes this task.
    // Returns true if transition 0 -> kDropBit succeeded (dropped before start),
    // false if the worker already started it.
    bool tryDrop() noexcept {
        uint8_t expected = 0;
        return bits_.compare_exchange_strong(
            expected,
            kDropBit,
            std::memory_order_acq_rel,
            std::memory_order_acquire
        );
    }

    bool isDropped() const noexcept {
        return (bits_.load(std::memory_order_acquire) & kDropBit) != 0;
    }

    bool isStarted() const noexcept {
        return (bits_.load(std::memory_order_acquire) & kStartBit) != 0;
    }

private:
    std::atomic<uint8_t> bits_{0};
};

enum class ClockSource : int {
    Wall = 0,
    Audio = 1
};

inline const char* clockSourceToString(ClockSource src) noexcept {
    return (src == ClockSource::Audio) ? "audio" : "wall";
}

// Audio-Master Timeline Playback Clock with seamless monotonic steady_clock fallback.
// - While scrubbing: returns frozen scrub_target_ms_.
// - When audio is active, unmuted, forward <= 2.0x, and not in Stop-Frame hold:
//   derives timeline time from the monotonic audio hardware sample counter minus buffer latency.
// - Otherwise (video-only, muted, negative shuttle, > 2.0x, or Stop-Frame hold):
//   drives timeline time from std::chrono::steady_clock and re-anchors cleanly on return.
class PlaybackClock {
public:
    static constexpr double kMinShuttleRate = -4.0;
    static constexpr double kMaxShuttleRate = 4.0;

    PlaybackClock();

    void play();
    void pause();
    void seek(TimecodeMs timeline_ms);
    void setRate(double rate);
    void setInStopFrame(bool in_stop_frame);

    void beginScrub(TimecodeMs target_ms);
    void updateScrubTarget(TimecodeMs target_ms);
    void endScrub();

    // Feeds the monotonic hardware sample counter from AudioEngine so audio-master
    // timeline drift remains < 15 ms over 60+ minute matches.
    void syncFromAudioHardware(
        uint64_t played_frames,
        uint32_t sample_rate,
        double buffer_latency_ms,
        bool audio_active_unmuted
    );

    // Master timeline position in milliseconds.
    TimecodeMs currentTimelineMs() const noexcept;

    // Pull-samples a video strip through TimeRemapper at the current master timeline position.
    timeline::RemapSample sampleStrip(const timeline::TimelineStrip& strip) const;

    ClockSource clockSource() const noexcept;
    bool isPlaying() const noexcept;
    bool isScrubbing() const noexcept;
    double rate() const noexcept;

private:
    TimecodeMs computeTimelineMsLocked() const noexcept;
    void reanchorWallLocked(TimecodeMs timeline_ms) noexcept;

    mutable std::mutex mutex_;
    bool playing_ = false;
    bool scrubbing_ = false;
    bool in_stop_frame_ = false;
    double rate_ = 1.0;

    TimecodeMs scrub_target_ms_ = 0;

    // Wall-clock anchor
    TimecodeMs wall_anchor_ms_ = 0;
    std::chrono::steady_clock::time_point wall_anchor_tp_;

    // Audio-master hardware sample anchor
    bool audio_master_active_ = false;
    bool audio_anchor_valid_ = false;
    TimecodeMs audio_anchor_timeline_ms_ = 0;
    uint64_t audio_anchor_frames_ = 0;
    uint64_t last_hw_frames_ = 0;
    uint32_t audio_sample_rate_ = 48000;
    double audio_latency_ms_ = 10.0;
};

} // namespace replaylark::media
