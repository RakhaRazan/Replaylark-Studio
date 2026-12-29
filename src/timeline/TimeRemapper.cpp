#include "timeline/TimeRemapper.hpp"

#include <algorithm>
#include <cmath>

namespace replaylark::timeline {

namespace {

double safePlaybackRate(double rate) noexcept {
    return rate > 0.01 ? rate : 1.0;
}

TimecodeMs sourceDeltaToTimelineMs(TimecodeMs src_delta_ms, double rate) noexcept {
    if (src_delta_ms <= 0) {
        return 0;
    }
    if (rate == 1.0) {
        return src_delta_ms;
    }
    return static_cast<TimecodeMs>(std::llround(static_cast<double>(src_delta_ms) / rate));
}

TimecodeMs timelineDeltaToSourceMs(TimecodeMs tl_delta_ms, double rate) noexcept {
    if (tl_delta_ms <= 0) {
        return 0;
    }
    if (rate == 1.0) {
        return tl_delta_ms;
    }
    return static_cast<TimecodeMs>(std::llround(static_cast<double>(tl_delta_ms) * rate));
}

} // namespace

TimecodeMs TimeRemapper::clampHoldDurationMs(TimecodeMs hold_duration_ms) noexcept {
    return std::clamp(hold_duration_ms, kMinHoldDurationMs, kMaxHoldDurationMs);
}

std::vector<StopFrameSegment> TimeRemapper::sortedActiveStopFrames(const TimelineStrip& strip) {
    std::vector<StopFrameSegment> active;
    active.reserve(strip.stop_frames.size());

    for (const auto& sf : strip.stop_frames) {
        if (sf.hold_duration_ms <= 0) {
            continue;
        }
        if (sf.anchor_src_ms < strip.source_in_ms || sf.anchor_src_ms > strip.source_out_ms) {
            continue;
        }
        active.push_back(sf);
    }

    std::sort(
        active.begin(),
        active.end(),
        [](const StopFrameSegment& a, const StopFrameSegment& b) {
            if (a.anchor_src_ms != b.anchor_src_ms) {
                return a.anchor_src_ms < b.anchor_src_ms;
            }
            return a.id < b.id;
        }
    );

    return active;
}

TimecodeMs TimeRemapper::effectiveDurationMs(const TimelineStrip& strip) noexcept {
    if (strip.type != StripType::Video) {
        return std::max<TimecodeMs>(0, strip.timeline_duration_ms);
    }

    const double rate = safePlaybackRate(strip.playback_rate);
    const TimecodeMs src_span = std::max<TimecodeMs>(0, strip.source_out_ms - strip.source_in_ms);
    TimecodeMs total = sourceDeltaToTimelineMs(src_span, rate);

    for (const auto& sf : strip.stop_frames) {
        if (sf.hold_duration_ms > 0 &&
            sf.anchor_src_ms >= strip.source_in_ms &&
            sf.anchor_src_ms <= strip.source_out_ms) {
            total += sf.hold_duration_ms;
        }
    }
    return total;
}

RemapSample TimeRemapper::mapTimelineToSource(const TimelineStrip& strip, TimecodeMs timeline_ms) {
    RemapSample sample;
    const double rate = safePlaybackRate(strip.playback_rate);
    const TimecodeMs eff_dur = effectiveDurationMs(strip);
    const TimecodeMs local_t = timeline_ms - strip.timeline_start_ms;

    if (local_t < 0) {
        sample.source_ms = strip.source_in_ms;
        sample.in_range = false;
        return sample;
    }

    if (local_t > eff_dur) {
        sample.source_ms = strip.source_out_ms;
        sample.in_range = false;
        return sample;
    }

    sample.in_range = true;

    if (strip.type != StripType::Video) {
        sample.source_ms = std::clamp(
            strip.source_in_ms + timelineDeltaToSourceMs(local_t, rate),
            strip.source_in_ms,
            std::max(strip.source_in_ms, strip.source_out_ms)
        );
        return sample;
    }

    const auto active = sortedActiveStopFrames(strip);
    TimecodeMs cursor_tl = 0;
    TimecodeMs cursor_src = strip.source_in_ms;

    for (const auto& sf : active) {
        const TimecodeMs src_delta = std::max<TimecodeMs>(0, sf.anchor_src_ms - cursor_src);
        const TimecodeMs play_dt = sourceDeltaToTimelineMs(src_delta, rate);

        if (local_t < cursor_tl + play_dt) {
            const TimecodeMs elapsed_play = local_t - cursor_tl;
            sample.source_ms = std::clamp(
                cursor_src + timelineDeltaToSourceMs(elapsed_play, rate),
                strip.source_in_ms,
                strip.source_out_ms
            );
            return sample;
        }

        cursor_tl += play_dt;
        cursor_src = sf.anchor_src_ms;

        if (local_t >= cursor_tl && local_t < cursor_tl + sf.hold_duration_ms) {
            sample.source_ms = sf.anchor_src_ms;
            sample.is_frozen = true;
            sample.stop_frame_id = sf.id;
            sample.freeze_elapsed_ms = local_t - cursor_tl;
            sample.freeze_duration_ms = sf.hold_duration_ms;
            return sample;
        }

        cursor_tl += sf.hold_duration_ms;
    }

    const TimecodeMs trailing_tl = local_t - cursor_tl;
    sample.source_ms = std::clamp(
        cursor_src + timelineDeltaToSourceMs(trailing_tl, rate),
        strip.source_in_ms,
        strip.source_out_ms
    );
    return sample;
}

TimecodeMs TimeRemapper::mapSourceToTimeline(const TimelineStrip& strip, TimecodeMs source_ms) {
    const double rate = safePlaybackRate(strip.playback_rate);
    const TimecodeMs clamped_src = std::clamp(
        source_ms,
        strip.source_in_ms,
        std::max(strip.source_in_ms, strip.source_out_ms)
    );

    const TimecodeMs base_play = sourceDeltaToTimelineMs(clamped_src - strip.source_in_ms, rate);
    if (strip.type != StripType::Video) {
        return strip.timeline_start_ms + base_play;
    }

    const auto active = sortedActiveStopFrames(strip);
    TimecodeMs prior_holds = 0;
    for (const auto& sf : active) {
        if (sf.anchor_src_ms < clamped_src) {
            prior_holds += sf.hold_duration_ms;
        }
    }

    return strip.timeline_start_ms + base_play + prior_holds;
}

TimecodeMs TimeRemapper::stopFrameTimelineStartMs(
    const TimelineStrip& strip,
    const std::string& stop_frame_id
) {
    const double rate = safePlaybackRate(strip.playback_rate);
    const auto active = sortedActiveStopFrames(strip);

    TimecodeMs cursor_tl = 0;
    TimecodeMs cursor_src = strip.source_in_ms;

    for (const auto& sf : active) {
        const TimecodeMs src_delta = std::max<TimecodeMs>(0, sf.anchor_src_ms - cursor_src);
        cursor_tl += sourceDeltaToTimelineMs(src_delta, rate);
        cursor_src = sf.anchor_src_ms;

        if (sf.id == stop_frame_id) {
            return strip.timeline_start_ms + cursor_tl;
        }

        cursor_tl += sf.hold_duration_ms;
    }

    return strip.timeline_start_ms;
}

} // namespace replaylark::timeline
