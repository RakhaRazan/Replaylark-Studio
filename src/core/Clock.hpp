#pragma once

#include "core/Types.hpp"

#include <chrono>
#include <mutex>

namespace replaylark {

class PlaybackClock {
public:
    static constexpr double kMinRate = 0.25;
    static constexpr double kMaxRate = 4.0;

    PlaybackClock();

    void play();
    void pause();
    void reset();
    void seek(TimecodeMs position_ms);
    void setRate(double rate);

    bool isPlaying() const;
    double rate() const;
    TimecodeMs nowMs() const;

private:
    using SteadyClock = std::chrono::steady_clock;

    TimecodeMs computeNowLocked() const;

    mutable std::mutex mutex_;
    bool playing_ = false;
    double rate_ = 1.0;
    TimecodeMs anchor_media_ms_ = 0;
    SteadyClock::time_point anchor_wall_;
};

} // namespace replaylark
