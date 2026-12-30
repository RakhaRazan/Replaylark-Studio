#pragma once

#include "core/Types.hpp"
#include "timeline/SequenceModel.hpp"

#include <string>
#include <vector>

namespace replaylark::timeline {

struct RemapSample {
    TimecodeMs source_ms = 0;
    bool is_frozen = false;
    std::string stop_frame_id;
    TimecodeMs freeze_elapsed_ms = 0;
    TimecodeMs freeze_duration_ms = 0;
    float active_speed = 1.0f;
    bool in_range = false;
};

// Stateless stop-frame time-remapper separating Playback Clock (timeline_ms)
// from Source Video Clock (source_ms) without duplicating video frames.
class TimeRemapper {
public:
    static constexpr TimecodeMs kMinHoldDurationMs = 500;
    static constexpr TimecodeMs kMaxHoldDurationMs = 10000;

    static TimecodeMs clampHoldDurationMs(TimecodeMs hold_duration_ms) noexcept;

    // Returns active stop-frames within [strip.source_in_ms, strip.source_out_ms]
    // sorted ascending by anchor_src_ms (tie-broken by id).
    static std::vector<StopFrameSegment> sortedActiveStopFrames(const TimelineStrip& strip);

    // Effective timeline duration: ((source_out_ms - source_in_ms) / rate) + sum(hold_duration_ms).
    static TimecodeMs effectiveDurationMs(const TimelineStrip& strip) noexcept;

    // Maps playback timeline_ms -> source_ms and freeze state.
    static RemapSample mapTimelineToSource(const TimelineStrip& strip, TimecodeMs timeline_ms);

    // Inverse mapping: returns the first timeline_ms where source_ms is reached.
    static TimecodeMs mapSourceToTimeline(const TimelineStrip& strip, TimecodeMs source_ms);

    // Computes the timeline start timestamp of a specific stop-frame segment on a video strip.
    static TimecodeMs stopFrameTimelineStartMs(
        const TimelineStrip& strip,
        const std::string& stop_frame_id
    );

    // Cleanly resamples/time-stretches stereo float32 PCM for a speed ramp segment
    // with 25ms boundary crossfades, subtle -9 dB ducking (or mute) during slow-mo,
    // and tanh soft-clipping safety.
    static void processSpeedRampAudio(
        const float* src_stereo,
        size_t src_frames,
        float speed,
        bool mute_during_slowmo,
        int sample_rate,
        std::vector<float>& out_stereo
    );
};

} // namespace replaylark::timeline
