#pragma once

#include "core/CommandStack.hpp"
#include "core/Types.hpp"
#include "data/ProjectDatabase.hpp"
#include "timeline/SequenceModel.hpp"

#include <string>
#include <vector>

namespace replaylark::timeline {

// Standard interval overlap test: [a_start, a_end) intersects [b_start, b_end)
// Covers partial overlap, exact match, and full containment cleanly.
constexpr bool intervalsOverlap(
    Ticks90k a_start,
    Ticks90k a_end,
    Ticks90k b_start,
    Ticks90k b_end
) noexcept {
    return a_start < b_end && b_start < a_end;
}

struct RazorCutResult {
    std::vector<std::string> left_strip_ids;
    std::vector<std::string> right_strip_ids;
    std::string new_right_group_id;
};

struct SequenceModelSnapshot {
    std::vector<TimelineStrip> strips;
    std::vector<ClipGroup> clip_groups;
    std::vector<OverlapTransition> overlaps;
    std::vector<TimelineMarker> markers;
    Ticks90k mark_in_ticks = -1;
    Ticks90k mark_out_ticks = -1;
};

// Complete Pro NLE Edit Algebra with Max-2-Overlap clamping, Auto-Crossfades,
// Linked A/V ClipGroups, Locked-Track guards, and Pure-Delta Undo/Redo (capped at 200).
class EditAlgebra {
public:
    static constexpr size_t kMaxUndoEntries = 200;

    EditAlgebra(
        SequenceModel& model,
        CommandStack& command_stack,
        ProjectDatabase* db = nullptr
    ) noexcept;

    // Captures a pure structural snapshot of SequenceModel (strips, groups, overlaps, markers, in/out).
    static SequenceModelSnapshot captureSnapshot(const SequenceModel& model);

    // Commits a pure-delta ICommand restoring exact SequenceModel state WITHOUT re-invoking UI snapping.
    static Result<void> commitPureDelta(
        SequenceModel& model,
        CommandStack& command_stack,
        ProjectDatabase* db,
        std::string label,
        SequenceModelSnapshot before,
        SequenceModelSnapshot after
    );

    // Clamps a move delta so the moving strip NEVER creates a 3-way overlap on track_index.
    // Returns the exact legal boundary delta (never hard-rejects to 0 when partial movement is legal).
    static Ticks90k clampMoveDeltaForMax2Overlap(
        const std::vector<TimelineStrip>& strips,
        int track_index,
        const std::string& moving_strip_id,
        Ticks90k orig_start,
        Ticks90k orig_dur,
        Ticks90k desired_delta
    ) noexcept;

    // Clamps a trim delta so trimming left or right edge NEVER creates a 3-way overlap on track_index.
    static Ticks90k clampTrimDeltaForMax2Overlap(
        const std::vector<TimelineStrip>& strips,
        int track_index,
        const std::string& trimming_strip_id,
        bool is_left_edge,
        Ticks90k orig_start,
        Ticks90k orig_end,
        Ticks90k desired_delta
    ) noexcept;

    // Automatically creates, resizes, or deletes OverlapTransition entities for all 2-clip overlaps on track_index.
    // Defaults to "equal_power" on audio tracks and "crossfade" on video/overlay tracks.
    static void reconcileTrackOverlaps(
        const std::vector<TimelineStrip>& strips,
        std::vector<OverlapTransition>& overlaps,
        int track_index
    );

    static void reconcileAllTrackOverlaps(
        const std::vector<TimelineStrip>& strips,
        std::vector<OverlapTransition>& overlaps
    );

    // Move strip (and its ClipGroup peers unless bypass_group is true) with max-2-overlap clamping.
    Result<Ticks90k> moveStripClamped(
        const std::string& strip_id,
        int new_track_index,
        Ticks90k delta_ticks,
        bool bypass_group = false
    );

    // Trim strip edge (and ClipGroup peers unless bypass_group is true) with max-2-overlap clamping.
    Result<Ticks90k> trimStripClamped(
        const std::string& strip_id,
        bool is_left_edge,
        Ticks90k delta_ticks,
        bool bypass_group = false
    );

    // Ripple Delete: removes strips and shifts downstream unlocked strips, Stop-Frames, and markers left.
    Result<Ticks90k> rippleDelete(const std::vector<std::string>& strip_ids);

    // Ripple Trim: trims strip edge and ripples downstream unlocked strips & markers by delta.
    Result<Ticks90k> rippleTrim(
        const std::string& strip_id,
        bool is_left_edge,
        Ticks90k delta_ticks
    );

    // Rolling Edit: moves shared edit boundary T -> T + delta between adjacent clips A and B,
    // clamped to [max(-(A.len - 1f), -B.sourceIn), min(A.sourceRemaining, B.len - 1f)].
    Result<Ticks90k> rollingEdit(
        const std::string& left_strip_id,
        const std::string& right_strip_id,
        Ticks90k delta_ticks
    );

    // Slip Edit: keeps [start, end] fixed while shifting source_in/source_out by delta, clamped to media bounds.
    Result<Ticks90k> slipEdit(const std::string& strip_id, Ticks90k delta_ticks);

    // Slide Edit: moves clip B between neighbors A and C by delta, trimming A.end and C.start simultaneously.
    Result<Ticks90k> slideEdit(const std::string& strip_id, Ticks90k delta_ticks);

    // Group-Aware Razor Split: blocked inside an active overlap; splits hovered clip AND all ClipGroup peers
    // crossing cut_ticks, creates a new right-hand ClipGroup, and hands off right-side OverlapTransition refs.
    Result<RazorCutResult> razorCut(const std::string& strip_id, Ticks90k cut_ticks);

    // Linked A/V ClipGroup management.
    Result<std::string> linkClips(const std::vector<std::string>& strip_ids);
    Result<void> unlinkClips(const std::vector<std::string>& strip_ids);

    // Updates transition_type ("crossfade" | "dip_to_black" | "equal_power") on an OverlapTransition.
    Result<void> setOverlapTransition(
        const std::string& overlap_id,
        const std::string& transition_type
    );

private:
    static TimelineStrip* findStrip(std::vector<TimelineStrip>& strips, const std::string& id) noexcept;
    static const TimelineStrip* findStrip(const std::vector<TimelineStrip>& strips, const std::string& id) noexcept;
    static std::string uniqueId(const std::vector<TimelineStrip>& strips, const std::string& prefix);
    static std::string uniqueGroupId(const std::vector<ClipGroup>& groups);

    SequenceModel& model_;
    CommandStack& command_stack_;
    ProjectDatabase* db_ = nullptr;
};

} // namespace replaylark::timeline
