#include "core/Clock.hpp"

#include <algorithm>
#include <cmath>

namespace replaylark {

PlaybackClock::PlaybackClock() : anchor_wall_(SteadyClock::now()) {}

void PlaybackClock::play() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!playing_) {
        anchor_wall_ = SteadyClock::now();
        playing_ = true;
    }
}

void PlaybackClock::pause() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (playing_) {
        anchor_media_ms_ = computeNowLocked();
        playing_ = false;
    }
}

void PlaybackClock::reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    playing_ = false;
    rate_ = 1.0;
    anchor_media_ms_ = 0;
    anchor_wall_ = SteadyClock::now();
}

void PlaybackClock::seek(TimecodeMs position_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    anchor_media_ms_ = std::max<TimecodeMs>(0, position_ms);
    anchor_wall_ = SteadyClock::now();
}

void PlaybackClock::setRate(double rate) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (playing_) {
        anchor_media_ms_ = computeNowLocked();
        anchor_wall_ = SteadyClock::now();
    }
    rate_ = std::clamp(rate, kMinRate, kMaxRate);
}

bool PlaybackClock::isPlaying() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return playing_;
}

double PlaybackClock::rate() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return rate_;
}

TimecodeMs PlaybackClock::nowMs() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return computeNowLocked();
}

TimecodeMs PlaybackClock::computeNowLocked() const {
    if (!playing_) {
        return anchor_media_ms_;
    }
    const auto elapsed = std::chrono::duration<double, std::milli>(
        SteadyClock::now() - anchor_wall_
    ).count();
    const auto delta_ms = static_cast<TimecodeMs>(std::llround(elapsed * rate_));
    return std::max<TimecodeMs>(0, anchor_media_ms_ + delta_ms);
}

} // namespace replaylark
