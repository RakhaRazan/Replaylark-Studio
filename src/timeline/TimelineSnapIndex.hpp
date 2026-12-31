#pragma once

#include "timeline/SequenceModel.hpp"

#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace replaylark::timeline {

enum class SnapSource : int {
    TimelineStart = 0,
    ClipEdge = 1,
    Playhead = 2,
    StopFrame = 3,
    MarkInOut = 4,
    Marker = 5
};

const char* snapSourceToString(SnapSource src) noexcept;

struct SnapCandidate {
    Ticks90k ticks = 0;
    SnapSource kind = SnapSource::ClipEdge;
    std::string owner_id;
};

struct MagneticSnapResult {
    Ticks90k snapped_delta_ticks = 0;
    bool snapped = false;
    Ticks90k guide_ticks = 0;
    SnapSource target_kind = SnapSource::ClipEdge;
    std::string target_owner_id;
};

// O(M log N) sorted magnetic snap candidate index with 20px attract & 4px break-free hysteresis.
class TimelineSnapIndex {
public:
    TimelineSnapIndex() = default;

    // Builds sorted candidate index from unselected clips, playhead, Stop-Frames, In/Out, Markers, and origin 0.
    void build(
        const SequenceModel& model,
        const std::unordered_set<std::string>& excluded_strip_ids,
        Ticks90k playhead_ticks
    );

    // Lazily rebuilds ONLY when snap_index_dirty_ is set or (model revision, excluded set, playhead) changed.
    // Eliminates O(N log N) re-sorting on every pointer move during timeline drag.
    void ensureBuilt(
        const SequenceModel& model,
        const std::unordered_set<std::string>& excluded_strip_ids,
        Ticks90k playhead_ticks
    );

    void markDirty() noexcept { snap_index_dirty_ = true; }
    bool isDirty() const noexcept { return snap_index_dirty_; }
    uint64_t rebuildCount() const noexcept { return rebuild_count_; }

    const std::vector<SnapCandidate>& candidates() const noexcept { return candidates_; }

    // Computes magnetic snap delta in O(M log N) via std::lower_bound.
    // Snap-in radius: max(msToTicks90k(20.0 / px_per_ms), 2 * frame_ticks).
    // Break-free hysteresis: attract_ticks / 5 (4 px pull-out resistance when already pinned).
    MagneticSnapResult computeMagneticSnap(
        const std::vector<Ticks90k>& moving_edges,
        Ticks90k raw_delta_ticks,
        double px_per_ms,
        int fps_num,
        int fps_den,
        std::optional<Ticks90k> prev_snapped_target = std::nullopt
    ) const noexcept;

private:
    static uint64_t hashExcludedSet(const std::unordered_set<std::string>& excluded) noexcept;

    std::vector<SnapCandidate> candidates_;
    bool snap_index_dirty_ = true;
    uint64_t cached_model_revision_ = 0;
    size_t cached_strip_count_ = 0;
    Ticks90k cached_playhead_ticks_ = -1;
    uint64_t cached_excluded_hash_ = 0;
    uint64_t rebuild_count_ = 0;
};

} // namespace replaylark::timeline
