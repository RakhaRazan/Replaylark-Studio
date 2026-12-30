#include "media/PlaybackClock.hpp"

#include <algorithm>
#include <cmath>

namespace replaylark::media {

PlaybackClock::PlaybackClock()
    : wall_anchor_tp_(std::chrono::steady_clock::now()) {}

void PlaybackClock::reanchorWallLocked(TimecodeMs timeline_ms) noexcept {
    wall_anchor_ms_ = std::max<TimecodeMs>(0, timeline_ms);
    wall_anchor_tp_ = std::chrono::steady_clock::now();
}

TimecodeMs PlaybackClock::computeTimelineMsLocked() const noexcept {
    if (scrubbing_) {
        return std::max<TimecodeMs>(0, scrub_target_ms_);
    }
    if (!playing_) {
        return std::max<TimecodeMs>(0, wall_anchor_ms_);
    }

    const bool can_use_audio =
        audio_master_active_ &&
        audio_anchor_valid_ &&
        !in_stop_frame_ &&
        rate_ > 0.0 &&
        rate_ <= 2.0 &&
        audio_sample_rate_ > 0;

    if (can_use_audio) {
        const uint64_t delta_frames =
            (last_hw_frames_ >= audio_anchor_frames_)
                ? (last_hw_frames_ - audio_anchor_frames_)
                : 0;
        const double raw_ms =
            (static_cast<double>(delta_frames) * 1000.0) /
            static_cast<double>(audio_sample_rate_);
        const double compensated_ms = std::max(0.0, raw_ms - audio_latency_ms_);
        const double timeline_d =
            static_cast<double>(audio_anchor_timeline_ms_) + compensated_ms * rate_;
        return std::max<TimecodeMs>(0, static_cast<TimecodeMs>(std::llround(timeline_d)));
    }

    const auto now = std::chrono::steady_clock::now();
    const double elapsed_ms =
        std::chrono::duration<double, std::milli>(now - wall_anchor_tp_).count();
    const double timeline_d = static_cast<double>(wall_anchor_ms_) + elapsed_ms * rate_;
    return std::max<TimecodeMs>(0, static_cast<TimecodeMs>(std::llround(timeline_d)));
}

void PlaybackClock::play() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (playing_) {
        return;
    }
    const TimecodeMs cur = computeTimelineMsLocked();
    reanchorWallLocked(cur);
    audio_anchor_valid_ = false;
    playing_ = true;
}

void PlaybackClock::pause() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!playing_) {
        return;
    }
    const TimecodeMs cur = computeTimelineMsLocked();
    reanchorWallLocked(cur);
    audio_master_active_ = false;
    audio_anchor_valid_ = false;
    playing_ = false;
}

void PlaybackClock::seek(TimecodeMs timeline_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    const TimecodeMs clamped = std::max<TimecodeMs>(0, timeline_ms);
    reanchorWallLocked(clamped);
    if (scrubbing_) {
        scrub_target_ms_ = clamped;
    }
    audio_anchor_timeline_ms_ = clamped;
    audio_anchor_frames_ = last_hw_frames_;
    audio_anchor_valid_ = false;
}

void PlaybackClock::setRate(double rate) {
    std::lock_guard<std::mutex> lock(mutex_);
    const double clamped = std::clamp(rate, kMinShuttleRate, kMaxShuttleRate);
    const TimecodeMs cur = computeTimelineMsLocked();
    reanchorWallLocked(cur);
    rate_ = clamped;
    audio_anchor_timeline_ms_ = cur;
    audio_anchor_frames_ = last_hw_frames_;
    if (clamped <= 0.0 || clamped > 2.0) {
        audio_master_active_ = false;
        audio_anchor_valid_ = false;
    } else {
        audio_anchor_valid_ = false;
    }
}

void PlaybackClock::setInStopFrame(bool in_stop_frame) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (in_stop_frame_ == in_stop_frame) {
        return;
    }
    const TimecodeMs cur = computeTimelineMsLocked();
    reanchorWallLocked(cur);
    in_stop_frame_ = in_stop_frame;
    if (in_stop_frame_) {
        audio_master_active_ = false;
        audio_anchor_valid_ = false;
    } else {
        // Re-anchor audio master seamlessly on Stop-Frame exit.
        audio_anchor_timeline_ms_ = cur;
        audio_anchor_frames_ = last_hw_frames_;
        audio_anchor_valid_ = false;
    }
}

void PlaybackClock::beginScrub(TimecodeMs target_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    const TimecodeMs clamped = std::max<TimecodeMs>(0, target_ms);
    scrubbing_ = true;
    scrub_target_ms_ = clamped;
    reanchorWallLocked(clamped);
    audio_master_active_ = false;
    audio_anchor_valid_ = false;
}

void PlaybackClock::updateScrubTarget(TimecodeMs target_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    const TimecodeMs clamped = std::max<TimecodeMs>(0, target_ms);
    scrub_target_ms_ = clamped;
    reanchorWallLocked(clamped);
}

void PlaybackClock::endScrub() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!scrubbing_) {
        return;
    }
    const TimecodeMs final_ms = std::max<TimecodeMs>(0, scrub_target_ms_);
    scrubbing_ = false;
    reanchorWallLocked(final_ms);
    audio_anchor_timeline_ms_ = final_ms;
    audio_anchor_frames_ = last_hw_frames_;
    audio_anchor_valid_ = false;
}

void PlaybackClock::syncFromAudioHardware(
    uint64_t played_frames,
    uint32_t sample_rate,
    double buffer_latency_ms,
    bool audio_active_unmuted
) {
    std::lock_guard<std::mutex> lock(mutex_);
    last_hw_frames_ = played_frames;
    if (sample_rate > 0) {
        audio_sample_rate_ = sample_rate;
    }
    audio_latency_ms_ = std::clamp(buffer_latency_ms, 0.0, 120.0);

    const bool eligible =
        playing_ &&
        !scrubbing_ &&
        !in_stop_frame_ &&
        audio_active_unmuted &&
        rate_ > 0.0 &&
        rate_ <= 2.0 &&
        audio_sample_rate_ > 0;

    if (!eligible) {
        if (audio_master_active_) {
            const TimecodeMs cur = computeTimelineMsLocked();
            reanchorWallLocked(cur);
            audio_master_active_ = false;
            audio_anchor_valid_ = false;
        }
        return;
    }

    if (!audio_master_active_ || !audio_anchor_valid_) {
        const TimecodeMs cur = computeTimelineMsLocked();
        audio_anchor_timeline_ms_ = cur;
        // Compensate initial latency so elapsed starts at 0 ms right at the anchor point.
        const uint64_t latency_frames = static_cast<uint64_t>(
            std::llround((audio_latency_ms_ * static_cast<double>(audio_sample_rate_)) / 1000.0)
        );
        audio_anchor_frames_ = (played_frames >= latency_frames)
            ? (played_frames - latency_frames)
            : 0;
        audio_anchor_valid_ = true;
        audio_master_active_ = true;
    }

    // Keep wall anchor tracking current audio-master time so fallback has 0 ms jump.
    const TimecodeMs cur = computeTimelineMsLocked();
    reanchorWallLocked(cur);
}

TimecodeMs PlaybackClock::currentTimelineMs() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return computeTimelineMsLocked();
}

timeline::RemapSample PlaybackClock::sampleStrip(const timeline::TimelineStrip& strip) const {
    const TimecodeMs t_ms = currentTimelineMs();
    return timeline::TimeRemapper::mapTimelineToSource(strip, t_ms);
}

ClockSource PlaybackClock::clockSource() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    const bool using_audio =
        playing_ &&
        !scrubbing_ &&
        !in_stop_frame_ &&
        audio_master_active_ &&
        audio_anchor_valid_ &&
        rate_ > 0.0 &&
        rate_ <= 2.0;
    return using_audio ? ClockSource::Audio : ClockSource::Wall;
}

bool PlaybackClock::isPlaying() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return playing_;
}

bool PlaybackClock::isScrubbing() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return scrubbing_;
}

double PlaybackClock::rate() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return rate_;
}

} // namespace replaylark::media
