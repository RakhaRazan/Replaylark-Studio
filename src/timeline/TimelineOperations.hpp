#pragma once

#include "core/CommandStack.hpp"
#include "core/Types.hpp"
#include "data/ProjectDatabase.hpp"
#include "timeline/SequenceModel.hpp"

#include <optional>
#include <string>
#include <vector>

namespace replaylark::timeline {

struct SplitStripResult {
    std::string left_strip_id;
    std::string right_strip_id;
    TimecodeMs split_source_ms = 0;
};

// Undoable, CommandStack-integrated NLE timeline operations persisted to ProjectDatabase.
class TimelineOperations {
public:
    static constexpr TimecodeMs kMinStripDurationMs = 200;
    static constexpr TimecodeMs kDefaultSnapThresholdMs = 120;

    TimelineOperations(
        SequenceModel& model,
        CommandStack& command_stack,
        ProjectDatabase* db = nullptr
    ) noexcept;

    // Splits a video/audio/overlay strip cleanly into two contiguous halves with zero gap/overlap.
    Result<SplitStripResult> splitStripAt(const std::string& strip_id, TimecodeMs timeline_ms);

    // Non-destructively trims left or right edge, clamped to [0..media_duration_ms] and >= 200 ms.
    Result<void> trimStripEdge(
        const std::string& strip_id,
        bool is_left_edge,
        TimecodeMs new_timeline_ms
    );

    // Clones a strip (including payload_json and stop-frames) immediately after the original
    // or onto a target track.
    Result<std::string> duplicateStrip(
        const std::string& strip_id,
        std::optional<int> target_track_index = std::nullopt
    );

    // Adds a non-destructive stop-frame hold bound to a video strip and ripples downstream strips.
    Result<std::string> addStopFrame(
        const std::string& video_strip_id,
        TimecodeMs timeline_ms,
        TimecodeMs hold_duration_ms = 500
    );

    // Updates an existing stop-frame's hold duration and ripples downstream strips cleanly.
    Result<void> updateStopFrameDuration(
        const std::string& stop_frame_id,
        TimecodeMs new_hold_duration_ms
    );

    // Removes a stop-frame and ripples downstream strips back by -hold_duration_ms.
    Result<void> removeStopFrame(const std::string& stop_frame_id);

    // Closes all empty dead-time gaps on track_index so strips pack contiguously.
    // When ripple_linked_tracks is true, linked overlays/audio anchored to shifted strips follow.
    // Returns number of gaps closed.
    Result<int> removeGapsBetweenStrips(int track_index, bool ripple_linked_tracks = false);

    // Moves a strip to new_track_index / new_start_ms with magnetic snap-to-edge.
    // Returns final snapped timeline_start_ms.
    Result<TimecodeMs> moveStrip(
        const std::string& strip_id,
        int new_track_index,
        TimecodeMs new_start_ms,
        TimecodeMs snap_threshold_ms = kDefaultSnapThresholdMs
    );

    // Pure magnetic snap-to-edge helper for UI drag previews and moveStrip.
    static TimecodeMs computeSnappedStartMs(
        const SequenceModel& model,
        const std::string& moving_strip_id,
        TimecodeMs proposed_start_ms,
        TimecodeMs strip_duration_ms,
        TimecodeMs snap_threshold_ms = kDefaultSnapThresholdMs
    ) noexcept;

    // Inserts a new strip onto the sequence via CommandStack (undoable + persisted).
    Result<std::string> insertStrip(TimelineStrip strip, std::string label = "Insert Strip");

    // Shared undoable commit helper used by TimelineOperations and TitleCardBuilder.
    static Result<void> commitSequenceMutation(
        SequenceModel& model,
        CommandStack& command_stack,
        ProjectDatabase* db,
        std::string label,
        std::vector<TimelineStrip> before_strips,
        std::vector<TimelineStrip> after_strips
    );

private:
    static TimelineStrip* findStripInVec(
        std::vector<TimelineStrip>& strips,
        const std::string& strip_id
    ) noexcept;

    static void syncStopFrameStripsForVideo(
        std::vector<TimelineStrip>& strips,
        const std::string& video_strip_id
    );

    static void shiftDownstreamOnTrack(
        std::vector<TimelineStrip>& strips,
        int track_index,
        const std::string& exclude_strip_id,
        TimecodeMs threshold_start_ms,
        TimecodeMs delta_ms
    );

    SequenceModel& model_;
    CommandStack& command_stack_;
    ProjectDatabase* db_ = nullptr;
};

} // namespace replaylark::timeline
