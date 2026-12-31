#include "timeline/TimelineSnapIndex.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>

namespace replaylark::timeline {

const char* snapSourceToString(SnapSource src) noexcept {
    switch (src) {
        case SnapSource::TimelineStart: return "timeline_start";
        case SnapSource::ClipEdge: return "clip_edge";
        case SnapSource::Playhead: return "playhead";
        case SnapSource::StopFrame: return "stop_frame";
        case SnapSource::MarkInOut: return "mark_in_out";
        case SnapSource::Marker: return "marker";
    }
    return "clip_edge";
}

uint64_t TimelineSnapIndex::hashExcludedSet(const std::unordered_set<std::string>& excluded) noexcept {
    // Order-independent XOR/sum FNV-1a hash of excluded strip IDs + count.
    uint64_t acc = static_cast<uint64_t>(excluded.size()) * 1099511628211ULL;
    for (const auto& s : excluded) {
        uint64_t h = 14695981039346656037ULL;
        for (unsigned char c : s) {
            h ^= c;
            h *= 1099511628211ULL;
        }
        acc ^= (h + 0x9E3779B97F4A7C15ULL);
    }
    return acc;
}

void TimelineSnapIndex::ensureBuilt(
    const SequenceModel& model,
    const std::unordered_set<std::string>& excluded_strip_ids,
    Ticks90k playhead_ticks
) {
    const uint64_t rev = model.mutationRevision();
    const size_t cnt = model.strips().size();
    const uint64_t ex_hash = hashExcludedSet(excluded_strip_ids);
    if (!snap_index_dirty_ &&
        rev == cached_model_revision_ &&
        cnt == cached_strip_count_ &&
        playhead_ticks == cached_playhead_ticks_ &&
        ex_hash == cached_excluded_hash_) {
        return;
    }
    build(model, excluded_strip_ids, playhead_ticks);
    cached_model_revision_ = rev;
    cached_strip_count_ = cnt;
    cached_playhead_ticks_ = playhead_ticks;
    cached_excluded_hash_ = ex_hash;
}

void TimelineSnapIndex::build(
    const SequenceModel& model,
    const std::unordered_set<std::string>& excluded_strip_ids,
    Ticks90k playhead_ticks
) {
    candidates_.clear();
    candidates_.reserve(model.strips().size() * 2 + model.markers().size() + 4);

    // 1. Timeline start (0)
    candidates_.push_back(SnapCandidate{0, SnapSource::TimelineStart, "origin"});

    // 2. Playhead
    if (playhead_ticks >= 0) {
        candidates_.push_back(SnapCandidate{playhead_ticks, SnapSource::Playhead, "playhead"});
    }

    // 3. Unselected clip start/end edges & Stop-Frame boundaries
    for (const auto& strip : model.strips()) {
        if (excluded_strip_ids.find(strip.id) != excluded_strip_ids.end()) {
            continue;
        }
        const SnapSource kind =
            (strip.type == StripType::StopFrame) ? SnapSource::StopFrame : SnapSource::ClipEdge;
        const Ticks90k s = strip.effectiveStartTicks();
        const Ticks90k e = strip.endTicks();
        candidates_.push_back(SnapCandidate{s, kind, strip.id});
        candidates_.push_back(SnapCandidate{e, kind, strip.id});
    }

    // 4. Mark In / Mark Out
    if (model.markInTicks() >= 0) {
        candidates_.push_back(SnapCandidate{model.markInTicks(), SnapSource::MarkInOut, "mark_in"});
    }
    if (model.markOutTicks() >= 0) {
        candidates_.push_back(SnapCandidate{model.markOutTicks(), SnapSource::MarkInOut, "mark_out"});
    }

    // 5. Named Markers
    for (const auto& m : model.markers()) {
        candidates_.push_back(SnapCandidate{m.ticks, SnapSource::Marker, m.id});
    }

    std::sort(
        candidates_.begin(),
        candidates_.end(),
        [](const SnapCandidate& a, const SnapCandidate& b) {
            if (a.ticks != b.ticks) {
                return a.ticks < b.ticks;
            }
            return static_cast<int>(a.kind) < static_cast<int>(b.kind);
        }
    );
    snap_index_dirty_ = false;
    ++rebuild_count_;
}

MagneticSnapResult TimelineSnapIndex::computeMagneticSnap(
    const std::vector<Ticks90k>& moving_edges,
    Ticks90k raw_delta_ticks,
    double px_per_ms,
    int fps_num,
    int fps_den,
    std::optional<Ticks90k> prev_snapped_target
) const noexcept {
    MagneticSnapResult res;
    res.snapped_delta_ticks = raw_delta_ticks;
    res.snapped = false;

    if (moving_edges.empty() || candidates_.empty()) {
        return res;
    }

    const double safe_px_per_ms = std::max(1.0e-6, px_per_ms);
    const Ticks90k px20_ticks = msToTicks90k(
        static_cast<TimecodeMs>(std::llround(20.0 / safe_px_per_ms))
    );
    const Ticks90k frame_ticks = ticksPerFrame90k(fps_num, fps_den);
    const Ticks90k attract_ticks = std::max<Ticks90k>(px20_ticks, 2 * frame_ticks);
    const Ticks90k break_free_ticks = std::max<Ticks90k>(1, attract_ticks / 5);

    // Hysteresis: if already pinned to prev_snapped_target, resist pull-out within break_free_ticks (4 px).
    if (prev_snapped_target.has_value()) {
        const Ticks90k target = *prev_snapped_target;
        Ticks90k best_dist = std::numeric_limits<Ticks90k>::max();
        Ticks90k best_delta = raw_delta_ticks;
        bool pinned = false;
        for (const Ticks90k edge : moving_edges) {
            const Ticks90k proposed = edge + raw_delta_ticks;
            const Ticks90k dist = std::llabs(target - proposed);
            if (dist <= break_free_ticks && dist < best_dist) {
                best_dist = dist;
                best_delta = target - edge;
                pinned = true;
            }
        }
        if (pinned) {
            // Find candidate metadata via lower_bound for accurate guide kind
            const auto it = std::lower_bound(
                candidates_.begin(),
                candidates_.end(),
                target,
                [](const SnapCandidate& c, Ticks90k val) { return c.ticks < val; }
            );
            res.snapped_delta_ticks = best_delta;
            res.snapped = true;
            res.guide_ticks = target;
            if (it != candidates_.end() && it->ticks == target) {
                res.target_kind = it->kind;
                res.target_owner_id = it->owner_id;
            }
            return res;
        }
    }

    // O(M log N) binary search across all moving edges
    Ticks90k best_dist = attract_ticks + 1;
    const SnapCandidate* best_cand = nullptr;
    Ticks90k best_delta = raw_delta_ticks;

    auto consider = [&](const SnapCandidate& cand, Ticks90k edge, Ticks90k proposed) noexcept {
        const Ticks90k dist = std::llabs(cand.ticks - proposed);
        if (dist <= attract_ticks && dist < best_dist) {
            best_dist = dist;
            best_cand = &cand;
            best_delta = cand.ticks - edge;
        }
    };

    for (const Ticks90k edge : moving_edges) {
        const Ticks90k proposed = edge + raw_delta_ticks;
        const auto it = std::lower_bound(
            candidates_.begin(),
            candidates_.end(),
            proposed,
            [](const SnapCandidate& c, Ticks90k val) { return c.ticks < val; }
        );
        if (it != candidates_.end()) {
            consider(*it, edge, proposed);
        }
        if (it != candidates_.begin()) {
            consider(*std::prev(it), edge, proposed);
        }
    }

    if (best_cand != nullptr) {
        res.snapped_delta_ticks = best_delta;
        res.snapped = true;
        res.guide_ticks = best_cand->ticks;
        res.target_kind = best_cand->kind;
        res.target_owner_id = best_cand->owner_id;
    }

    return res;
}

} // namespace replaylark::timeline
