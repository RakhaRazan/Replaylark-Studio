#include "timeline/EditAlgebra.hpp"
#include "timeline/TimeRemapper.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <unordered_map>
#include <unordered_set>

namespace replaylark::timeline {

namespace {

// Pure-delta ICommand that mutates SequenceModel directly without ever invoking UI snapping or drag clamping.
class PureSequenceDeltaCommand final : public ICommand {
public:
    PureSequenceDeltaCommand(
        SequenceModel& model,
        ProjectDatabase* db,
        std::string label,
        SequenceModelSnapshot before,
        SequenceModelSnapshot after
    )
        : model_(model),
          db_(db),
          label_(std::move(label)),
          before_(std::move(before)),
          after_(std::move(after)) {}

    void execute() override {
        applySnapshot(after_);
        persist();
    }

    void undo() override {
        applySnapshot(before_);
        persist();
    }

    std::string label() const override { return label_; }

    const Result<void>& lastPersistResult() const noexcept { return last_persist_result_; }

private:
    void applySnapshot(const SequenceModelSnapshot& snap) {
        model_.mutableStrips() = snap.strips;
        model_.mutableClipGroups() = snap.clip_groups;
        model_.mutableOverlaps() = snap.overlaps;
        model_.mutableMarkers() = snap.markers;
        model_.setMarkInOutTicks(snap.mark_in_ticks, snap.mark_out_ticks);
        model_.normalizeSortOrders();
    }

    void persist() {
        if (db_ != nullptr && db_->isOpen()) {
            last_persist_result_ = model_.saveToDatabase(*db_);
        } else {
            last_persist_result_ = Result<void>::success();
        }
    }

    SequenceModel& model_;
    ProjectDatabase* db_ = nullptr;
    std::string label_;
    SequenceModelSnapshot before_;
    SequenceModelSnapshot after_;
    Result<void> last_persist_result_ = Result<void>::success();
};

struct TickInterval {
    Ticks90k start = 0;
    Ticks90k end = 0;
};

std::vector<TickInterval> collect2DeepZones(
    const std::vector<TimelineStrip>& strips,
    int track_index,
    const std::string& exclude_id
) {
    std::vector<TickInterval> others;
    for (const auto& s : strips) {
        if (s.track_index == track_index && s.id != exclude_id) {
            const Ticks90k st = s.effectiveStartTicks();
            const Ticks90k en = s.endTicks();
            if (en > st) {
                others.push_back(TickInterval{st, en});
            }
        }
    }

    std::vector<TickInterval> zones;
    for (size_t i = 0; i < others.size(); ++i) {
        for (size_t j = i + 1; j < others.size(); ++j) {
            if (intervalsOverlap(others[i].start, others[i].end, others[j].start, others[j].end)) {
                const Ticks90k zs = std::max(others[i].start, others[j].start);
                const Ticks90k ze = std::min(others[i].end, others[j].end);
                if (ze > zs) {
                    zones.push_back(TickInterval{zs, ze});
                }
            }
        }
    }
    return zones;
}

bool isAudioTrack(int track_index) noexcept {
    return track_index == kTrackAudio || track_index == kTrackVoiceOver;
}

std::string makeOverlapKey(int track_index, const std::string& a, const std::string& b) {
    if (a < b) {
        return std::to_string(track_index) + ":" + a + ":" + b;
    }
    return std::to_string(track_index) + ":" + b + ":" + a;
}

} // namespace

EditAlgebra::EditAlgebra(
    SequenceModel& model,
    CommandStack& command_stack,
    ProjectDatabase* db
) noexcept
    : model_(model), command_stack_(command_stack), db_(db) {}

SequenceModelSnapshot EditAlgebra::captureSnapshot(const SequenceModel& model) {
    SequenceModelSnapshot snap;
    snap.strips = model.strips();
    for (auto& s : snap.strips) {
        s.ensureTicksSynced();
    }
    snap.clip_groups = model.clipGroups();
    snap.overlaps = model.overlaps();
    snap.markers = model.markers();
    snap.mark_in_ticks = model.markInTicks();
    snap.mark_out_ticks = model.markOutTicks();
    return snap;
}

Result<void> EditAlgebra::commitPureDelta(
    SequenceModel& model,
    CommandStack& command_stack,
    ProjectDatabase* db,
    std::string label,
    SequenceModelSnapshot before,
    SequenceModelSnapshot after
) {
    auto cmd = std::make_unique<PureSequenceDeltaCommand>(
        model,
        db,
        std::move(label),
        std::move(before),
        std::move(after)
    );
    PureSequenceDeltaCommand* raw = cmd.get();
    command_stack.pushAndExecute(std::move(cmd));
    return raw->lastPersistResult();
}

TimelineStrip* EditAlgebra::findStrip(std::vector<TimelineStrip>& strips, const std::string& id) noexcept {
    for (auto& s : strips) {
        if (s.id == id) return &s;
    }
    return nullptr;
}

const TimelineStrip* EditAlgebra::findStrip(const std::vector<TimelineStrip>& strips, const std::string& id) noexcept {
    for (const auto& s : strips) {
        if (s.id == id) return &s;
    }
    return nullptr;
}

std::string EditAlgebra::uniqueId(const std::vector<TimelineStrip>& strips, const std::string& prefix) {
    const std::string safe = prefix.empty() ? "strip" : prefix;
    for (int i = 1; i < 1000000; ++i) {
        const std::string cand = safe + "_" + std::to_string(i);
        if (findStrip(strips, cand) == nullptr) {
            return cand;
        }
    }
    return safe + "_overflow";
}

std::string EditAlgebra::uniqueGroupId(const std::vector<ClipGroup>& groups) {
    for (int i = 1; i < 1000000; ++i) {
        const std::string cand = "grp_" + std::to_string(i);
        const bool exists = std::any_of(
            groups.begin(),
            groups.end(),
            [&cand](const ClipGroup& g) { return g.group_id == cand; }
        );
        if (!exists) return cand;
    }
    return "grp_overflow";
}

Ticks90k EditAlgebra::clampMoveDeltaForMax2Overlap(
    const std::vector<TimelineStrip>& strips,
    int track_index,
    const std::string& moving_strip_id,
    Ticks90k orig_start,
    Ticks90k orig_dur,
    Ticks90k desired_delta
) noexcept {
    const Ticks90k orig_end = orig_start + orig_dur;
    Ticks90k d = std::max<Ticks90k>(-orig_start, desired_delta);
    if (orig_dur <= 0 || d == 0) {
        return d;
    }

    const auto zones = collect2DeepZones(strips, track_index, moving_strip_id);
    if (zones.empty()) {
        return d;
    }

    // Iterate to fixed point: [orig_start + d, orig_end + d) overlaps [z.start, z.end)
    // iff (z.start - orig_end) < d < (z.end - orig_start).
    for (size_t iter = 0; iter <= zones.size(); ++iter) {
        bool adjusted = false;
        for (const auto& z : zones) {
            if (!intervalsOverlap(orig_start + d, orig_end + d, z.start, z.end)) {
                continue;
            }
            const Ticks90k left_bound = z.start - orig_end;
            const Ticks90k right_bound = z.end - orig_start;
            if (d > 0) {
                const Ticks90k clamped = std::max<Ticks90k>(0, left_bound);
                if (clamped < d) {
                    d = clamped;
                    adjusted = true;
                }
            } else if (d < 0) {
                const Ticks90k clamped = std::min<Ticks90k>(0, right_bound);
                if (clamped > d) {
                    d = clamped;
                    adjusted = true;
                }
            }
        }
        if (!adjusted) {
            break;
        }
    }

    return std::max<Ticks90k>(-orig_start, d);
}

Ticks90k EditAlgebra::clampTrimDeltaForMax2Overlap(
    const std::vector<TimelineStrip>& strips,
    int track_index,
    const std::string& trimming_strip_id,
    bool is_left_edge,
    Ticks90k orig_start,
    Ticks90k orig_end,
    Ticks90k desired_delta
) noexcept {
    Ticks90k d = desired_delta;
    if (d == 0) {
        return 0;
    }

    const auto zones = collect2DeepZones(strips, track_index, trimming_strip_id);
    if (zones.empty()) {
        return is_left_edge ? std::max<Ticks90k>(-orig_start, d) : d;
    }

    if (is_left_edge) {
        d = std::max<Ticks90k>(-orig_start, d);
        if (d < 0) {
            // Expanding left: [orig_start + d, orig_end) must not overlap any 2-deep zone.
            for (const auto& z : zones) {
                if (intervalsOverlap(orig_start + d, orig_end, z.start, z.end)) {
                    const Ticks90k legal_delta = std::min<Ticks90k>(0, z.end - orig_start);
                    if (legal_delta > d) {
                        d = legal_delta;
                    }
                }
            }
        }
    } else {
        if (d > 0) {
            // Expanding right: [orig_start, orig_end + d) must not overlap any 2-deep zone.
            for (const auto& z : zones) {
                if (intervalsOverlap(orig_start, orig_end + d, z.start, z.end)) {
                    const Ticks90k legal_delta = std::max<Ticks90k>(0, z.start - orig_end);
                    if (legal_delta < d) {
                        d = legal_delta;
                    }
                }
            }
        }
    }

    return d;
}

void EditAlgebra::reconcileTrackOverlaps(
    const std::vector<TimelineStrip>& strips,
    std::vector<OverlapTransition>& overlaps,
    int track_index
) {
    // Preserve existing transition_type selections by pair key.
    std::unordered_map<std::string, std::string> existing_types;
    for (const auto& ov : overlaps) {
        if (ov.track_index == track_index) {
            existing_types[makeOverlapKey(track_index, ov.front_strip_id, ov.rear_strip_id)] = ov.transition_type;
        }
    }

    // Remove old overlaps for this track.
    overlaps.erase(
        std::remove_if(
            overlaps.begin(),
            overlaps.end(),
            [track_index](const OverlapTransition& ov) { return ov.track_index == track_index; }
        ),
        overlaps.end()
    );

    // Collect and sort strips on track_index.
    std::vector<const TimelineStrip*> track_strips;
    for (const auto& s : strips) {
        if (s.track_index == track_index) {
            track_strips.push_back(&s);
        }
    }
    std::sort(
        track_strips.begin(),
        track_strips.end(),
        [](const TimelineStrip* a, const TimelineStrip* b) {
            if (a->effectiveStartTicks() != b->effectiveStartTicks()) {
                return a->effectiveStartTicks() < b->effectiveStartTicks();
            }
            return a->id < b->id;
        }
    );

    const std::string default_type = isAudioTrack(track_index) ? "equal_power" : "crossfade";

    for (size_t i = 0; i < track_strips.size(); ++i) {
        const TimelineStrip* a = track_strips[i];
        const Ticks90k as = a->effectiveStartTicks();
        const Ticks90k ae = a->endTicks();
        for (size_t j = i + 1; j < track_strips.size(); ++j) {
            const TimelineStrip* b = track_strips[j];
            const Ticks90k bs = b->effectiveStartTicks();
            const Ticks90k be = b->endTicks();
            if (bs >= ae) {
                break;
            }
            if (intervalsOverlap(as, ae, bs, be)) {
                OverlapTransition ov;
                ov.track_index = track_index;
                ov.front_strip_id = a->id;
                ov.rear_strip_id = b->id;
                ov.start_ticks = std::max(as, bs);
                ov.end_ticks = std::min(ae, be);
                ov.id = "ov_" + std::to_string(track_index) + "_" + a->id + "_" + b->id;
                const std::string key = makeOverlapKey(track_index, a->id, b->id);
                const auto it = existing_types.find(key);
                ov.transition_type = (it != existing_types.end()) ? it->second : default_type;
                overlaps.push_back(std::move(ov));
            }
        }
    }
}

void EditAlgebra::reconcileAllTrackOverlaps(
    const std::vector<TimelineStrip>& strips,
    std::vector<OverlapTransition>& overlaps
) {
    for (int t = 0; t < kTrackCount; ++t) {
        reconcileTrackOverlaps(strips, overlaps, t);
    }
}

Result<Ticks90k> EditAlgebra::moveStripClamped(
    const std::string& strip_id,
    int new_track_index,
    Ticks90k delta_ticks,
    bool bypass_group
) {
    const TimelineStrip* existing = model_.findStripById(strip_id);
    if (existing == nullptr) {
        return Result<Ticks90k>::failure(ErrorCode::NotFound, "Strip not found: " + strip_id);
    }
    if (new_track_index < 0 || new_track_index >= kTrackCount) {
        return Result<Ticks90k>::failure(ErrorCode::InvalidArgument, "Track index out of range");
    }
    if (model_.isTrackLocked(existing->track_index) || model_.isTrackLocked(new_track_index)) {
        return Result<Ticks90k>::failure(ErrorCode::InvalidArgument, "LockedTrack: Track is locked");
    }

    SequenceModelSnapshot before = captureSnapshot(model_);
    SequenceModelSnapshot after = before;

    // Collect target strip IDs (single strip if bypass_group, else whole ClipGroup).
    std::vector<std::string> targets;
    if (!bypass_group && !existing->group_id.empty()) {
        if (const ClipGroup* grp = model_.findGroupById(existing->group_id)) {
            for (const auto& sid : grp->strip_ids) {
                if (const TimelineStrip* peer = findStrip(after.strips, sid)) {
                    if (model_.isTrackLocked(peer->track_index)) {
                        return Result<Ticks90k>::failure(ErrorCode::InvalidArgument, "LockedTrack: Linked track is locked");
                    }
                    targets.push_back(sid);
                }
            }
        }
    }
    if (targets.empty()) {
        targets.push_back(strip_id);
    }

    // Clamp delta across all moving members so none creates a 3-way overlap or goes < 0.
    Ticks90k effective_delta = delta_ticks;
    for (const auto& tid : targets) {
        const TimelineStrip* s = findStrip(after.strips, tid);
        if (!s) continue;
        const int target_track = (tid == strip_id) ? new_track_index : s->track_index;
        const Ticks90k clamped = clampMoveDeltaForMax2Overlap(
            after.strips,
            target_track,
            tid,
            s->start_ticks,
            s->duration_ticks,
            effective_delta
        );
        if (effective_delta > 0) {
            effective_delta = std::min(effective_delta, clamped);
        } else if (effective_delta < 0) {
            effective_delta = std::max(effective_delta, clamped);
        }
    }

    for (const auto& tid : targets) {
        TimelineStrip* s = findStrip(after.strips, tid);
        if (!s) continue;
        if (tid == strip_id) {
            s->track_index = new_track_index;
        }
        s->start_ticks = std::max<Ticks90k>(0, s->start_ticks + effective_delta);
        s->syncMsFromTicks();
    }

    reconcileAllTrackOverlaps(after.strips, after.overlaps);

    const auto commit_res = commitPureDelta(
        model_,
        command_stack_,
        db_,
        "Move strip",
        std::move(before),
        std::move(after)
    );
    if (!commit_res) {
        return Result<Ticks90k>::failure(commit_res.error().code, commit_res.error().message);
    }
    return Result<Ticks90k>::success(effective_delta);
}

Result<Ticks90k> EditAlgebra::trimStripClamped(
    const std::string& strip_id,
    bool is_left_edge,
    Ticks90k delta_ticks,
    bool bypass_group
) {
    const TimelineStrip* existing = model_.findStripById(strip_id);
    if (existing == nullptr) {
        return Result<Ticks90k>::failure(ErrorCode::NotFound, "Strip not found: " + strip_id);
    }
    if (model_.isTrackLocked(existing->track_index)) {
        return Result<Ticks90k>::failure(ErrorCode::InvalidArgument, "LockedTrack: Track is locked");
    }

    const Ticks90k frame_ticks = ticksPerFrame90k(model_.metadata().fps_num, model_.metadata().fps_den);
    SequenceModelSnapshot before = captureSnapshot(model_);
    SequenceModelSnapshot after = before;

    std::vector<std::string> targets;
    if (!bypass_group && !existing->group_id.empty()) {
        if (const ClipGroup* grp = model_.findGroupById(existing->group_id)) {
            for (const auto& sid : grp->strip_ids) {
                if (const TimelineStrip* peer = findStrip(after.strips, sid)) {
                    if (model_.isTrackLocked(peer->track_index)) {
                        return Result<Ticks90k>::failure(ErrorCode::InvalidArgument, "LockedTrack: Linked track is locked");
                    }
                    targets.push_back(sid);
                }
            }
        }
    }
    if (targets.empty()) {
        targets.push_back(strip_id);
    }

    Ticks90k effective_delta = delta_ticks;
    for (const auto& tid : targets) {
        const TimelineStrip* s = findStrip(after.strips, tid);
        if (!s) continue;

        Ticks90k bound = effective_delta;
        if (is_left_edge) {
            // Cannot trim past source_in = 0, timeline = 0, or shrink below 1 frame.
            const Ticks90k min_d = std::max<Ticks90k>(-s->start_ticks, -s->source_in_ticks);
            const Ticks90k max_d = std::max<Ticks90k>(0, s->duration_ticks - frame_ticks);
            bound = std::clamp(bound, min_d, max_d);
        } else {
            const Ticks90k min_d = -(std::max<Ticks90k>(0, s->duration_ticks - frame_ticks));
            Ticks90k max_d = std::numeric_limits<Ticks90k>::max() / 4;
            if (s->media_duration_ticks > 0) {
                max_d = std::max<Ticks90k>(0, s->media_duration_ticks - s->source_out_ticks);
            }
            bound = std::clamp(bound, min_d, max_d);
        }

        bound = clampTrimDeltaForMax2Overlap(
            after.strips,
            s->track_index,
            tid,
            is_left_edge,
            s->start_ticks,
            s->endTicks(),
            bound
        );

        if (effective_delta > 0) {
            effective_delta = std::min(effective_delta, bound);
        } else if (effective_delta < 0) {
            effective_delta = std::max(effective_delta, bound);
        }
    }

    for (const auto& tid : targets) {
        TimelineStrip* s = findStrip(after.strips, tid);
        if (!s) continue;
        if (is_left_edge) {
            s->start_ticks += effective_delta;
            s->duration_ticks = std::max(frame_ticks, s->duration_ticks - effective_delta);
            s->source_in_ticks = std::max<Ticks90k>(0, s->source_in_ticks + effective_delta);
            if (effective_delta != 0) {
                s->effect_stack.shiftOnLeftTrim(effective_delta);
            }
        } else {
            s->duration_ticks = std::max(frame_ticks, s->duration_ticks + effective_delta);
            s->source_out_ticks = std::max(s->source_in_ticks + frame_ticks, s->source_out_ticks + effective_delta);
        }
        s->syncMsFromTicks();
    }

    reconcileAllTrackOverlaps(after.strips, after.overlaps);

    const auto commit_res = commitPureDelta(
        model_,
        command_stack_,
        db_,
        is_left_edge ? "Trim strip start" : "Trim strip end",
        std::move(before),
        std::move(after)
    );
    if (!commit_res) {
        return Result<Ticks90k>::failure(commit_res.error().code, commit_res.error().message);
    }
    return Result<Ticks90k>::success(effective_delta);
}

Result<Ticks90k> EditAlgebra::rippleDelete(const std::vector<std::string>& strip_ids) {
    if (strip_ids.empty()) {
        return Result<Ticks90k>::failure(ErrorCode::InvalidArgument, "No strips specified for ripple delete");
    }

    SequenceModelSnapshot before = captureSnapshot(model_);
    SequenceModelSnapshot after = before;

    std::unordered_set<std::string> to_delete(strip_ids.begin(), strip_ids.end());
    Ticks90k min_start = std::numeric_limits<Ticks90k>::max();
    Ticks90k max_end = 0;

    for (const auto& id : strip_ids) {
        const TimelineStrip* s = findStrip(after.strips, id);
        if (!s) {
            return Result<Ticks90k>::failure(ErrorCode::NotFound, "Strip not found: " + id);
        }
        if (model_.isTrackLocked(s->track_index)) {
            return Result<Ticks90k>::failure(ErrorCode::InvalidArgument, "LockedTrack: Track is locked");
        }
        min_start = std::min(min_start, s->start_ticks);
        max_end = std::max(max_end, s->endTicks());
        // Also remove bound Stop-Frame strips on Track 1
        for (const auto& child : after.strips) {
            if (child.type == StripType::StopFrame && child.parent_strip_id == s->id) {
                to_delete.insert(child.id);
            }
        }
    }

    const Ticks90k gap_ticks = std::max<Ticks90k>(0, max_end - min_start);

    // Erase deleted strips
    after.strips.erase(
        std::remove_if(
            after.strips.begin(),
            after.strips.end(),
            [&to_delete](const TimelineStrip& s) { return to_delete.count(s.id) > 0; }
        ),
        after.strips.end()
    );

    // Clean ClipGroups
    for (auto& g : after.clip_groups) {
        g.strip_ids.erase(
            std::remove_if(
                g.strip_ids.begin(),
                g.strip_ids.end(),
                [&to_delete](const std::string& id) { return to_delete.count(id) > 0; }
            ),
            g.strip_ids.end()
        );
    }
    after.clip_groups.erase(
        std::remove_if(
            after.clip_groups.begin(),
            after.clip_groups.end(),
            [](const ClipGroup& g) { return g.strip_ids.size() < 2; }
        ),
        after.clip_groups.end()
    );

    // Shift downstream unlocked strips left by gap_ticks
    if (gap_ticks > 0) {
        for (auto& s : after.strips) {
            if (model_.isTrackLocked(s.track_index)) {
                continue;
            }
            if (s.start_ticks >= max_end) {
                s.start_ticks = std::max<Ticks90k>(0, s.start_ticks - gap_ticks);
                s.syncMsFromTicks();
            }
        }
        // Shift downstream markers left by gap_ticks
        for (auto& m : after.markers) {
            if (m.ticks >= max_end) {
                m.ticks = std::max<Ticks90k>(0, m.ticks - gap_ticks);
            }
        }
    }

    reconcileAllTrackOverlaps(after.strips, after.overlaps);

    const auto commit_res = commitPureDelta(
        model_,
        command_stack_,
        db_,
        "Ripple delete",
        std::move(before),
        std::move(after)
    );
    if (!commit_res) {
        return Result<Ticks90k>::failure(commit_res.error().code, commit_res.error().message);
    }
    return Result<Ticks90k>::success(gap_ticks);
}

Result<Ticks90k> EditAlgebra::rippleTrim(
    const std::string& strip_id,
    bool is_left_edge,
    Ticks90k delta_ticks
) {
    const TimelineStrip* existing = model_.findStripById(strip_id);
    if (!existing) {
        return Result<Ticks90k>::failure(ErrorCode::NotFound, "Strip not found: " + strip_id);
    }
    if (model_.isTrackLocked(existing->track_index)) {
        return Result<Ticks90k>::failure(ErrorCode::InvalidArgument, "LockedTrack: Track is locked");
    }

    const Ticks90k frame_ticks = ticksPerFrame90k(model_.metadata().fps_num, model_.metadata().fps_den);
    SequenceModelSnapshot before = captureSnapshot(model_);
    SequenceModelSnapshot after = before;

    TimelineStrip* target = findStrip(after.strips, strip_id);
    if (!target) {
        return Result<Ticks90k>::failure(ErrorCode::InternalError, "Strip missing in snapshot");
    }

    const Ticks90k orig_end = target->endTicks();
    Ticks90k actual_shift = 0;

    if (is_left_edge) {
        // Ripple trim left: keep timeline start fixed, adjust source_in by delta_ticks, shrink/grow duration by -delta_ticks,
        // and ripple downstream clips by -delta_ticks.
        const Ticks90k min_d = -target->source_in_ticks;
        const Ticks90k max_d = std::max<Ticks90k>(0, target->duration_ticks - frame_ticks);
        const Ticks90k clamped_d = std::clamp(delta_ticks, min_d, max_d);
        target->source_in_ticks += clamped_d;
        target->duration_ticks -= clamped_d;
        if (clamped_d != 0) {
            target->effect_stack.shiftOnLeftTrim(clamped_d);
        }
        target->syncMsFromTicks();
        actual_shift = -clamped_d;
    } else {
        const Ticks90k min_d = -(std::max<Ticks90k>(0, target->duration_ticks - frame_ticks));
        Ticks90k max_d = std::numeric_limits<Ticks90k>::max() / 4;
        if (target->media_duration_ticks > 0) {
            max_d = std::max<Ticks90k>(0, target->media_duration_ticks - target->source_out_ticks);
        }
        const Ticks90k clamped_d = std::clamp(delta_ticks, min_d, max_d);
        target->duration_ticks += clamped_d;
        target->source_out_ticks += clamped_d;
        target->syncMsFromTicks();
        actual_shift = clamped_d;
    }

    if (actual_shift != 0) {
        for (auto& s : after.strips) {
            if (s.id == strip_id || model_.isTrackLocked(s.track_index)) {
                continue;
            }
            if (s.start_ticks >= orig_end) {
                s.start_ticks = std::max<Ticks90k>(0, s.start_ticks + actual_shift);
                s.syncMsFromTicks();
            }
        }
        for (auto& m : after.markers) {
            if (m.ticks >= orig_end) {
                m.ticks = std::max<Ticks90k>(0, m.ticks + actual_shift);
            }
        }
    }

    reconcileAllTrackOverlaps(after.strips, after.overlaps);

    const auto commit_res = commitPureDelta(
        model_,
        command_stack_,
        db_,
        "Ripple trim",
        std::move(before),
        std::move(after)
    );
    if (!commit_res) {
        return Result<Ticks90k>::failure(commit_res.error().code, commit_res.error().message);
    }
    return Result<Ticks90k>::success(actual_shift);
}

Result<Ticks90k> EditAlgebra::rollingEdit(
    const std::string& left_strip_id,
    const std::string& right_strip_id,
    Ticks90k delta_ticks
) {
    const TimelineStrip* a_ex = model_.findStripById(left_strip_id);
    const TimelineStrip* b_ex = model_.findStripById(right_strip_id);
    if (!a_ex || !b_ex) {
        return Result<Ticks90k>::failure(ErrorCode::NotFound, "Rolling edit requires valid left and right strips");
    }
    if (a_ex->track_index != b_ex->track_index) {
        return Result<Ticks90k>::failure(ErrorCode::InvalidArgument, "Rolling edit strips must be on the same track");
    }
    if (model_.isTrackLocked(a_ex->track_index)) {
        return Result<Ticks90k>::failure(ErrorCode::InvalidArgument, "LockedTrack: Track is locked");
    }

    const Ticks90k frame_ticks = ticksPerFrame90k(model_.metadata().fps_num, model_.metadata().fps_den);
    SequenceModelSnapshot before = captureSnapshot(model_);
    SequenceModelSnapshot after = before;

    TimelineStrip* a = findStrip(after.strips, left_strip_id);
    TimelineStrip* b = findStrip(after.strips, right_strip_id);
    if (!a || !b) {
        return Result<Ticks90k>::failure(ErrorCode::InternalError, "Strip missing in snapshot");
    }

    // Clamp to [max(-(A.len - 1f), -B.sourceIn), min(A.sourceRemaining, B.len - 1f)]
    const Ticks90k min_left = std::max<Ticks90k>(
        -(std::max<Ticks90k>(0, a->duration_ticks - frame_ticks)),
        -b->source_in_ticks
    );
    const Ticks90k a_remaining = (a->media_duration_ticks > 0)
        ? std::max<Ticks90k>(0, a->media_duration_ticks - a->source_out_ticks)
        : (std::numeric_limits<Ticks90k>::max() / 4);
    const Ticks90k max_right = std::min<Ticks90k>(
        a_remaining,
        std::max<Ticks90k>(0, b->duration_ticks - frame_ticks)
    );

    const Ticks90k clamped = std::clamp(delta_ticks, min_left, max_right);

    a->duration_ticks += clamped;
    a->source_out_ticks += clamped;
    a->syncMsFromTicks();

    b->start_ticks += clamped;
    b->duration_ticks -= clamped;
    b->source_in_ticks += clamped;
    if (clamped != 0) {
        b->effect_stack.shiftOnLeftTrim(clamped);
    }
    b->syncMsFromTicks();

    reconcileTrackOverlaps(after.strips, after.overlaps, a->track_index);

    const auto commit_res = commitPureDelta(
        model_,
        command_stack_,
        db_,
        "Rolling edit",
        std::move(before),
        std::move(after)
    );
    if (!commit_res) {
        return Result<Ticks90k>::failure(commit_res.error().code, commit_res.error().message);
    }
    return Result<Ticks90k>::success(clamped);
}

Result<Ticks90k> EditAlgebra::slipEdit(const std::string& strip_id, Ticks90k delta_ticks) {
    const TimelineStrip* existing = model_.findStripById(strip_id);
    if (!existing) {
        return Result<Ticks90k>::failure(ErrorCode::NotFound, "Strip not found: " + strip_id);
    }
    if (model_.isTrackLocked(existing->track_index)) {
        return Result<Ticks90k>::failure(ErrorCode::InvalidArgument, "LockedTrack: Track is locked");
    }

    SequenceModelSnapshot before = captureSnapshot(model_);
    SequenceModelSnapshot after = before;

    TimelineStrip* s = findStrip(after.strips, strip_id);
    if (!s) {
        return Result<Ticks90k>::failure(ErrorCode::InternalError, "Strip missing in snapshot");
    }

    const Ticks90k min_d = -s->source_in_ticks;
    Ticks90k max_d = std::numeric_limits<Ticks90k>::max() / 4;
    if (s->media_duration_ticks > 0) {
        max_d = std::max<Ticks90k>(0, s->media_duration_ticks - s->source_out_ticks);
    }
    const Ticks90k clamped = std::clamp(delta_ticks, min_d, max_d);

    s->source_in_ticks += clamped;
    s->source_out_ticks += clamped;
    s->syncMsFromTicks();

    const auto commit_res = commitPureDelta(
        model_,
        command_stack_,
        db_,
        "Slip edit",
        std::move(before),
        std::move(after)
    );
    if (!commit_res) {
        return Result<Ticks90k>::failure(commit_res.error().code, commit_res.error().message);
    }
    return Result<Ticks90k>::success(clamped);
}

Result<Ticks90k> EditAlgebra::slideEdit(const std::string& strip_id, Ticks90k delta_ticks) {
    const TimelineStrip* existing = model_.findStripById(strip_id);
    if (!existing) {
        return Result<Ticks90k>::failure(ErrorCode::NotFound, "Strip not found: " + strip_id);
    }
    if (model_.isTrackLocked(existing->track_index)) {
        return Result<Ticks90k>::failure(ErrorCode::InvalidArgument, "LockedTrack: Track is locked");
    }

    const Ticks90k frame_ticks = ticksPerFrame90k(model_.metadata().fps_num, model_.metadata().fps_den);
    SequenceModelSnapshot before = captureSnapshot(model_);
    SequenceModelSnapshot after = before;

    TimelineStrip* b = findStrip(after.strips, strip_id);
    if (!b) {
        return Result<Ticks90k>::failure(ErrorCode::InternalError, "Strip missing in snapshot");
    }

    // Find immediate left neighbor A and immediate right neighbor C on the same track.
    TimelineStrip* a = nullptr;
    TimelineStrip* c = nullptr;
    for (auto& s : after.strips) {
        if (s.track_index != b->track_index || s.id == b->id) continue;
        if (s.endTicks() <= b->start_ticks) {
            if (!a || s.endTicks() > a->endTicks()) {
                a = &s;
            }
        }
        if (s.start_ticks >= b->endTicks()) {
            if (!c || s.start_ticks < c->start_ticks) {
                c = &s;
            }
        }
    }

    Ticks90k min_d = -b->start_ticks;
    Ticks90k max_d = std::numeric_limits<Ticks90k>::max() / 4;

    if (a != nullptr) {
        min_d = std::max<Ticks90k>(min_d, -(std::max<Ticks90k>(0, a->duration_ticks - frame_ticks)));
        if (a->media_duration_ticks > 0) {
            max_d = std::min<Ticks90k>(max_d, std::max<Ticks90k>(0, a->media_duration_ticks - a->source_out_ticks));
        }
    }
    if (c != nullptr) {
        min_d = std::max<Ticks90k>(min_d, -c->source_in_ticks);
        max_d = std::min<Ticks90k>(max_d, std::max<Ticks90k>(0, c->duration_ticks - frame_ticks));
    }

    const Ticks90k clamped = std::clamp(delta_ticks, min_d, max_d);

    b->start_ticks += clamped;
    b->syncMsFromTicks();

    if (a != nullptr) {
        a->duration_ticks += clamped;
        a->source_out_ticks += clamped;
        a->syncMsFromTicks();
    }
    if (c != nullptr) {
        c->start_ticks += clamped;
        c->duration_ticks -= clamped;
        c->source_in_ticks += clamped;
        if (clamped != 0) {
            c->effect_stack.shiftOnLeftTrim(clamped);
        }
        c->syncMsFromTicks();
    }

    reconcileTrackOverlaps(after.strips, after.overlaps, b->track_index);

    const auto commit_res = commitPureDelta(
        model_,
        command_stack_,
        db_,
        "Slide edit",
        std::move(before),
        std::move(after)
    );
    if (!commit_res) {
        return Result<Ticks90k>::failure(commit_res.error().code, commit_res.error().message);
    }
    return Result<Ticks90k>::success(clamped);
}

Result<RazorCutResult> EditAlgebra::razorCut(const std::string& strip_id, Ticks90k cut_ticks) {
    const TimelineStrip* primary = model_.findStripById(strip_id);
    if (!primary) {
        return Result<RazorCutResult>::failure(ErrorCode::NotFound, "Strip not found: " + strip_id);
    }
    if (model_.isTrackLocked(primary->track_index)) {
        return Result<RazorCutResult>::failure(ErrorCode::InvalidArgument, "LockedTrack: Track is locked");
    }

    const Ticks90k frame_ticks = ticksPerFrame90k(model_.metadata().fps_num, model_.metadata().fps_den);
    SequenceModelSnapshot before = captureSnapshot(model_);
    SequenceModelSnapshot after = before;

    // Collect primary strip + all ClipGroup peers that cross cut_ticks.
    std::vector<std::string> cut_targets;
    std::string orig_group_id = primary->group_id;
    uint32_t orig_group_color = 0x5B4CE6FFu;

    if (!orig_group_id.empty()) {
        if (const ClipGroup* g = model_.findGroupById(orig_group_id)) {
            orig_group_color = g->color_rgba;
            for (const auto& sid : g->strip_ids) {
                const TimelineStrip* s = findStrip(after.strips, sid);
                if (!s) continue;
                if (cut_ticks > s->start_ticks + frame_ticks && cut_ticks < s->endTicks() - frame_ticks) {
                    if (model_.isTrackLocked(s->track_index)) {
                        return Result<RazorCutResult>::failure(ErrorCode::InvalidArgument, "LockedTrack: Linked track is locked");
                    }
                    cut_targets.push_back(sid);
                }
            }
        }
    }
    if (std::find(cut_targets.begin(), cut_targets.end(), strip_id) == cut_targets.end()) {
        const TimelineStrip* s = findStrip(after.strips, strip_id);
        if (!s || cut_ticks <= s->start_ticks + frame_ticks || cut_ticks >= s->endTicks() - frame_ticks) {
            return Result<RazorCutResult>::failure(ErrorCode::InvalidArgument, "Cut point must leave at least 1 frame on each side");
        }
        cut_targets.push_back(strip_id);
    }

    // Block razor cut inside any active overlap on any target strip!
    for (const auto& tid : cut_targets) {
        for (const auto& ov : after.overlaps) {
            if ((ov.front_strip_id == tid || ov.rear_strip_id == tid) &&
                cut_ticks >= ov.start_ticks && cut_ticks <= ov.end_ticks) {
                return Result<RazorCutResult>::failure(
                    ErrorCode::InvalidArgument,
                    "OverlapBlocked: Cannot razor-split inside an active overlap transition"
                );
            }
        }
    }

    RazorCutResult out;
    std::string new_right_group_id;
    if (cut_targets.size() >= 2 && !orig_group_id.empty()) {
        new_right_group_id = uniqueGroupId(after.clip_groups);
        out.new_right_group_id = new_right_group_id;
    }

    std::vector<TimelineStrip> new_right_strips;
    for (const auto& tid : cut_targets) {
        TimelineStrip* left = findStrip(after.strips, tid);
        if (!left) continue;

        const Ticks90k left_dur = cut_ticks - left->start_ticks;
        const Ticks90k right_dur = left->endTicks() - cut_ticks;

        TimelineStrip right = *left;
        right.id = uniqueId(after.strips, stripTypeToString(left->type));
        // Ensure unique against already queued right strips too
        while (std::any_of(new_right_strips.begin(), new_right_strips.end(),
                           [&right](const TimelineStrip& s) { return s.id == right.id; })) {
            right.id += "_r";
        }

        const Ticks90k split_src_ticks = left->source_in_ticks + left_dur;

        left->duration_ticks = left_dur;
        left->source_out_ticks = split_src_ticks;
        left->syncMsFromTicks();

        right.start_ticks = cut_ticks;
        right.duration_ticks = right_dur;
        right.source_in_ticks = split_src_ticks;
        if (!new_right_group_id.empty()) {
            right.group_id = new_right_group_id;
        } else {
            right.group_id.clear();
        }
        right.syncMsFromTicks();

        // Hand off any right-side OverlapTransition references from left.id -> right.id
        for (auto& ov : after.overlaps) {
            if (ov.start_ticks >= cut_ticks) {
                if (ov.front_strip_id == left->id) {
                    ov.front_strip_id = right.id;
                }
                if (ov.rear_strip_id == left->id) {
                    ov.rear_strip_id = right.id;
                }
            }
        }

        out.left_strip_ids.push_back(left->id);
        out.right_strip_ids.push_back(right.id);
        new_right_strips.push_back(std::move(right));
    }

    for (auto& rs : new_right_strips) {
        after.strips.push_back(std::move(rs));
    }

    if (!new_right_group_id.empty()) {
        ClipGroup right_grp;
        right_grp.group_id = new_right_group_id;
        right_grp.color_rgba = orig_group_color;
        right_grp.strip_ids = out.right_strip_ids;
        after.clip_groups.push_back(std::move(right_grp));
    }

    reconcileAllTrackOverlaps(after.strips, after.overlaps);

    const auto commit_res = commitPureDelta(
        model_,
        command_stack_,
        db_,
        "Razor split",
        std::move(before),
        std::move(after)
    );
    if (!commit_res) {
        return Result<RazorCutResult>::failure(commit_res.error().code, commit_res.error().message);
    }
    return Result<RazorCutResult>::success(std::move(out));
}

Result<std::string> EditAlgebra::linkClips(const std::vector<std::string>& strip_ids) {
    if (strip_ids.size() < 2) {
        return Result<std::string>::failure(ErrorCode::InvalidArgument, "Link requires at least 2 strips");
    }

    SequenceModelSnapshot before = captureSnapshot(model_);
    SequenceModelSnapshot after = before;

    std::vector<std::string> valid_ids;
    for (const auto& sid : strip_ids) {
        const TimelineStrip* s = findStrip(after.strips, sid);
        if (!s) {
            return Result<std::string>::failure(ErrorCode::NotFound, "Strip not found: " + sid);
        }
        if (model_.isTrackLocked(s->track_index)) {
            return Result<std::string>::failure(ErrorCode::InvalidArgument, "LockedTrack: Track is locked");
        }
        if (std::find(valid_ids.begin(), valid_ids.end(), sid) == valid_ids.end()) {
            valid_ids.push_back(sid);
        }
    }

    // Remove these strips from any previous groups
    for (auto& g : after.clip_groups) {
        g.strip_ids.erase(
            std::remove_if(
                g.strip_ids.begin(),
                g.strip_ids.end(),
                [&valid_ids](const std::string& id) {
                    return std::find(valid_ids.begin(), valid_ids.end(), id) != valid_ids.end();
                }
            ),
            g.strip_ids.end()
        );
    }
    after.clip_groups.erase(
        std::remove_if(
            after.clip_groups.begin(),
            after.clip_groups.end(),
            [](const ClipGroup& g) { return g.strip_ids.size() < 2; }
        ),
        after.clip_groups.end()
    );

    const std::string gid = uniqueGroupId(after.clip_groups);
    for (const auto& sid : valid_ids) {
        if (TimelineStrip* s = findStrip(after.strips, sid)) {
            s->group_id = gid;
        }
    }

    ClipGroup grp;
    grp.group_id = gid;
    grp.color_rgba = 0x5B4CE6FFu;
    grp.strip_ids = valid_ids;
    after.clip_groups.push_back(std::move(grp));

    const auto commit_res = commitPureDelta(
        model_,
        command_stack_,
        db_,
        "Link clips",
        std::move(before),
        std::move(after)
    );
    if (!commit_res) {
        return Result<std::string>::failure(commit_res.error().code, commit_res.error().message);
    }
    return Result<std::string>::success(gid);
}

Result<void> EditAlgebra::unlinkClips(const std::vector<std::string>& strip_ids) {
    if (strip_ids.empty()) {
        return Result<void>::failure(ErrorCode::InvalidArgument, "Unlink requires at least 1 strip");
    }

    SequenceModelSnapshot before = captureSnapshot(model_);
    SequenceModelSnapshot after = before;

    std::unordered_set<std::string> targets(strip_ids.begin(), strip_ids.end());
    for (const auto& sid : strip_ids) {
        TimelineStrip* s = findStrip(after.strips, sid);
        if (!s) continue;
        if (model_.isTrackLocked(s->track_index)) {
            return Result<void>::failure(ErrorCode::InvalidArgument, "LockedTrack: Track is locked");
        }
        s->group_id.clear();
    }

    for (auto& g : after.clip_groups) {
        g.strip_ids.erase(
            std::remove_if(
                g.strip_ids.begin(),
                g.strip_ids.end(),
                [&targets](const std::string& id) { return targets.count(id) > 0; }
            ),
            g.strip_ids.end()
        );
    }
    // Clear group_id on any singleton left behind
    for (auto& g : after.clip_groups) {
        if (g.strip_ids.size() == 1) {
            if (TimelineStrip* last = findStrip(after.strips, g.strip_ids.front())) {
                last->group_id.clear();
            }
        }
    }
    after.clip_groups.erase(
        std::remove_if(
            after.clip_groups.begin(),
            after.clip_groups.end(),
            [](const ClipGroup& g) { return g.strip_ids.size() < 2; }
        ),
        after.clip_groups.end()
    );

    return commitPureDelta(
        model_,
        command_stack_,
        db_,
        "Unlink clips",
        std::move(before),
        std::move(after)
    );
}

Result<void> EditAlgebra::setOverlapTransition(
    const std::string& overlap_id,
    const std::string& transition_type
) {
    if (transition_type != "crossfade" &&
        transition_type != "dissolve" &&
        transition_type != "dip_to_black" &&
        transition_type != "wipe" &&
        transition_type != "slide" &&
        transition_type != "push" &&
        transition_type != "equal_power") {
        return Result<void>::failure(ErrorCode::InvalidArgument, "Unsupported overlap transition type");
    }

    SequenceModelSnapshot before = captureSnapshot(model_);
    SequenceModelSnapshot after = before;

    bool found = false;
    for (auto& ov : after.overlaps) {
        if (ov.id == overlap_id) {
            if (model_.isTrackLocked(ov.track_index)) {
                return Result<void>::failure(ErrorCode::InvalidArgument, "LockedTrack: Track is locked");
            }
            ov.transition_type = transition_type;
            found = true;
            break;
        }
    }
    if (!found) {
        return Result<void>::failure(ErrorCode::NotFound, "Overlap transition not found: " + overlap_id);
    }

    return commitPureDelta(
        model_,
        command_stack_,
        db_,
        "Set overlap transition",
        std::move(before),
        std::move(after)
    );
}

} // namespace replaylark::timeline
