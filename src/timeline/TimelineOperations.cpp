#include "timeline/TimelineOperations.hpp"
#include "timeline/TimeRemapper.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <memory>
#include <unordered_set>

namespace replaylark::timeline {

namespace {

class SequenceSnapshotCommand final : public ICommand {
public:
    SequenceSnapshotCommand(
        SequenceModel& model,
        ProjectDatabase* db,
        std::string label,
        std::vector<TimelineStrip> before_strips,
        std::vector<TimelineStrip> after_strips
    )
        : model_(model),
          db_(db),
          label_(std::move(label)),
          before_strips_(std::move(before_strips)),
          after_strips_(std::move(after_strips)) {}

    void execute() override {
        model_.mutableStrips() = after_strips_;
        model_.normalizeSortOrders();
        persist();
    }

    void undo() override {
        model_.mutableStrips() = before_strips_;
        model_.normalizeSortOrders();
        persist();
    }

    std::string label() const override { return label_; }

    const Result<void>& lastPersistResult() const noexcept { return last_persist_result_; }

private:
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
    std::vector<TimelineStrip> before_strips_;
    std::vector<TimelineStrip> after_strips_;
    Result<void> last_persist_result_ = Result<void>::success();
};

std::string generateUniqueIdInVec(
    const std::vector<TimelineStrip>& strips,
    const std::string& prefix
) {
    const std::string safe_prefix = prefix.empty() ? "strip" : prefix;
    for (int idx = 1; idx < 1000000; ++idx) {
        const std::string candidate = safe_prefix + "_" + std::to_string(idx);
        const bool exists = std::any_of(
            strips.begin(),
            strips.end(),
            [&candidate](const TimelineStrip& s) { return s.id == candidate; }
        );
        if (!exists) {
            return candidate;
        }
    }
    return safe_prefix + "_overflow";
}

double safeRate(double rate) noexcept {
    return rate > 0.01 ? rate : 1.0;
}

} // namespace

TimelineOperations::TimelineOperations(
    SequenceModel& model,
    CommandStack& command_stack,
    ProjectDatabase* db
) noexcept
    : model_(model), command_stack_(command_stack), db_(db) {}

TimelineStrip* TimelineOperations::findStripInVec(
    std::vector<TimelineStrip>& strips,
    const std::string& strip_id
) noexcept {
    for (auto& s : strips) {
        if (s.id == strip_id) {
            return &s;
        }
    }
    return nullptr;
}

void TimelineOperations::syncStopFrameStripsForVideo(
    std::vector<TimelineStrip>& strips,
    const std::string& video_strip_id
) {
    const TimelineStrip* video = findStripInVec(strips, video_strip_id);
    if (video == nullptr) {
        return;
    }

    for (auto& strip : strips) {
        if (strip.type != StripType::StopFrame || strip.parent_strip_id != video_strip_id) {
            continue;
        }
        const auto sf_it = std::find_if(
            video->stop_frames.begin(),
            video->stop_frames.end(),
            [&strip](const StopFrameSegment& seg) { return seg.id == strip.id; }
        );
        if (sf_it != video->stop_frames.end()) {
            strip.anchor_src_ms = sf_it->anchor_src_ms;
            strip.timeline_duration_ms = sf_it->hold_duration_ms;
            strip.timeline_start_ms = TimeRemapper::stopFrameTimelineStartMs(*video, strip.id);
        }
    }
}

void TimelineOperations::shiftDownstreamOnTrack(
    std::vector<TimelineStrip>& strips,
    int track_index,
    const std::string& exclude_strip_id,
    TimecodeMs threshold_start_ms,
    TimecodeMs delta_ms
) {
    if (delta_ms == 0) {
        return;
    }

    std::unordered_set<std::string> shifted_video_ids;
    for (auto& strip : strips) {
        if (strip.track_index != track_index || strip.id == exclude_strip_id) {
            continue;
        }
        if (strip.timeline_start_ms >= threshold_start_ms) {
            strip.timeline_start_ms = std::max<TimecodeMs>(0, strip.timeline_start_ms + delta_ms);
            if (strip.type == StripType::Video) {
                shifted_video_ids.insert(strip.id);
            }
        }
    }

    if (!shifted_video_ids.empty()) {
        for (const auto& vid_id : shifted_video_ids) {
            syncStopFrameStripsForVideo(strips, vid_id);
        }
    }
}

Result<void> TimelineOperations::commitSequenceMutation(
    SequenceModel& model,
    CommandStack& command_stack,
    ProjectDatabase* db,
    std::string label,
    std::vector<TimelineStrip> before_strips,
    std::vector<TimelineStrip> after_strips
) {
    auto cmd = std::make_unique<SequenceSnapshotCommand>(
        model,
        db,
        std::move(label),
        std::move(before_strips),
        std::move(after_strips)
    );
    SequenceSnapshotCommand* raw_cmd = cmd.get();
    command_stack.pushAndExecute(std::move(cmd));
    return raw_cmd->lastPersistResult();
}

Result<SplitStripResult> TimelineOperations::splitStripAt(
    const std::string& strip_id,
    TimecodeMs timeline_ms
) {
    const TimelineStrip* existing = model_.findStripById(strip_id);
    if (existing == nullptr) {
        return Result<SplitStripResult>::failure(ErrorCode::NotFound, "Strip not found: " + strip_id);
    }

    const TimecodeMs left_dur = timeline_ms - existing->timeline_start_ms;
    const TimecodeMs right_dur = existing->timelineEndMs() - timeline_ms;
    if (left_dur < kMinStripDurationMs || right_dur < kMinStripDurationMs) {
        return Result<SplitStripResult>::failure(
            ErrorCode::InvalidArgument,
            "Split point must leave at least 200 ms on both halves"
        );
    }

    std::vector<TimelineStrip> before = model_.strips();
    std::vector<TimelineStrip> after = before;

    TimelineStrip* orig = findStripInVec(after, strip_id);
    if (orig == nullptr) {
        return Result<SplitStripResult>::failure(ErrorCode::InternalError, "Strip missing in snapshot");
    }

    TimelineStrip right_strip = *orig;
    right_strip.id = generateUniqueIdInVec(after, stripTypeToString(orig->type));

    SplitStripResult out;
    out.left_strip_id = orig->id;
    out.right_strip_id = right_strip.id;

    if (orig->type == StripType::Video) {
        const RemapSample sample = TimeRemapper::mapTimelineToSource(*orig, timeline_ms);
        if (sample.is_frozen) {
            return Result<SplitStripResult>::failure(
                ErrorCode::InvalidArgument,
                "Cannot split a video strip inside an active stop-frame hold"
            );
        }

        const TimecodeMs split_src_ms = sample.source_ms;
        out.split_source_ms = split_src_ms;

        std::vector<StopFrameSegment> left_sfs;
        std::vector<StopFrameSegment> right_sfs;
        for (const auto& sf : orig->stop_frames) {
            if (sf.anchor_src_ms < split_src_ms) {
                left_sfs.push_back(sf);
            } else {
                right_sfs.push_back(sf);
            }
        }

        orig->source_out_ms = split_src_ms;
        orig->stop_frames = std::move(left_sfs);
        orig->timeline_duration_ms = TimeRemapper::effectiveDurationMs(*orig);

        right_strip.source_in_ms = split_src_ms;
        right_strip.timeline_start_ms = orig->timelineEndMs();
        right_strip.stop_frames = std::move(right_sfs);
        right_strip.timeline_duration_ms = TimeRemapper::effectiveDurationMs(right_strip);

        // Rebind Track 1 stop-frames and Track 3 telestration strips to the correct half.
        for (auto& s : after) {
            if (s.parent_strip_id != orig->id) {
                continue;
            }
            if (s.type == StripType::StopFrame) {
                if (s.anchor_src_ms >= split_src_ms) {
                    s.parent_strip_id = right_strip.id;
                }
            } else if (s.type == StripType::Telestration) {
                if (s.timeline_start_ms >= right_strip.timeline_start_ms) {
                    s.parent_strip_id = right_strip.id;
                }
            }
        }
    } else if (orig->type == StripType::Audio || orig->type == StripType::VoiceOver) {
        const double rate = safeRate(orig->playback_rate);
        const TimecodeMs split_src_ms = orig->source_in_ms +
            static_cast<TimecodeMs>(std::llround(static_cast<double>(left_dur) * rate));
        out.split_source_ms = split_src_ms;

        orig->source_out_ms = split_src_ms;
        orig->timeline_duration_ms = left_dur;

        right_strip.source_in_ms = split_src_ms;
        right_strip.timeline_start_ms = timeline_ms;
        right_strip.timeline_duration_ms = right_dur;
    } else {
        out.split_source_ms = orig->source_in_ms + left_dur;
        orig->timeline_duration_ms = left_dur;

        right_strip.timeline_start_ms = timeline_ms;
        right_strip.timeline_duration_ms = right_dur;
    }

    const std::string left_id = orig->id;
    const std::string right_id = right_strip.id;
    after.push_back(std::move(right_strip));

    if (existing->type == StripType::Video) {
        syncStopFrameStripsForVideo(after, left_id);
        syncStopFrameStripsForVideo(after, right_id);
    }

    const auto commit_res = commitSequenceMutation(
        model_,
        command_stack_,
        db_,
        "Split strip",
        std::move(before),
        std::move(after)
    );
    if (!commit_res) {
        return Result<SplitStripResult>::failure(commit_res.error().code, commit_res.error().message);
    }

    return Result<SplitStripResult>::success(std::move(out));
}

Result<void> TimelineOperations::trimStripEdge(
    const std::string& strip_id,
    bool is_left_edge,
    TimecodeMs new_timeline_ms
) {
    const TimelineStrip* existing = model_.findStripById(strip_id);
    if (existing == nullptr) {
        return Result<void>::failure(ErrorCode::NotFound, "Strip not found: " + strip_id);
    }
    if (existing->type == StripType::StopFrame) {
        return Result<void>::failure(
            ErrorCode::InvalidArgument,
            "Use updateStopFrameDuration to adjust stop-frame holds"
        );
    }

    std::vector<TimelineStrip> before = model_.strips();
    std::vector<TimelineStrip> after = before;
    TimelineStrip* strip = findStripInVec(after, strip_id);
    if (strip == nullptr) {
        return Result<void>::failure(ErrorCode::InternalError, "Strip missing in snapshot");
    }

    const double rate = safeRate(strip->playback_rate);
    const TimecodeMs clamped_tl = std::max<TimecodeMs>(0, new_timeline_ms);

    if (strip->type == StripType::Video ||
        strip->type == StripType::Audio ||
        strip->type == StripType::VoiceOver) {
        if (is_left_edge) {
            const TimecodeMs delta_tl = clamped_tl - strip->timeline_start_ms;
            const TimecodeMs delta_src = static_cast<TimecodeMs>(
                std::llround(static_cast<double>(delta_tl) * rate)
            );
            TimecodeMs new_src_in = strip->source_in_ms + delta_src;
            new_src_in = std::max<TimecodeMs>(0, new_src_in);

            // Prevent trimming past the earliest active stop-frame anchor.
            TimecodeMs max_src_in = strip->source_out_ms -
                static_cast<TimecodeMs>(std::llround(static_cast<double>(kMinStripDurationMs) * rate));
            for (const auto& sf : strip->stop_frames) {
                if (sf.hold_duration_ms > 0) {
                    max_src_in = std::min(max_src_in, sf.anchor_src_ms);
                }
            }
            new_src_in = std::min(new_src_in, std::max<TimecodeMs>(0, max_src_in));

            const TimecodeMs actual_src_delta = new_src_in - strip->source_in_ms;
            const TimecodeMs actual_tl_delta = static_cast<TimecodeMs>(
                std::llround(static_cast<double>(actual_src_delta) / rate)
            );
            strip->source_in_ms = new_src_in;
            strip->timeline_start_ms = std::max<TimecodeMs>(0, strip->timeline_start_ms + actual_tl_delta);
            if (actual_tl_delta != 0) {
                strip->effect_stack.shiftOnLeftTrim(msToTicks90k(actual_tl_delta));
            }
            strip->timeline_duration_ms = (strip->type == StripType::Video)
                ? TimeRemapper::effectiveDurationMs(*strip)
                : static_cast<TimecodeMs>(
                      std::llround(static_cast<double>(strip->source_out_ms - strip->source_in_ms) / rate)
                  );
        } else {
            const TimecodeMs old_end = strip->timelineEndMs();
            const TimecodeMs delta_tl = clamped_tl - old_end;
            const TimecodeMs delta_src = static_cast<TimecodeMs>(
                std::llround(static_cast<double>(delta_tl) * rate)
            );
            TimecodeMs new_src_out = strip->source_out_ms + delta_src;

            TimecodeMs min_src_out = strip->source_in_ms +
                static_cast<TimecodeMs>(std::llround(static_cast<double>(kMinStripDurationMs) * rate));
            for (const auto& sf : strip->stop_frames) {
                if (sf.hold_duration_ms > 0) {
                    min_src_out = std::max(min_src_out, sf.anchor_src_ms);
                }
            }
            new_src_out = std::max(new_src_out, min_src_out);

            if (strip->media_duration_ms > 0) {
                new_src_out = std::min(new_src_out, strip->media_duration_ms);
            }

            strip->source_out_ms = new_src_out;
            strip->timeline_duration_ms = (strip->type == StripType::Video)
                ? TimeRemapper::effectiveDurationMs(*strip)
                : static_cast<TimecodeMs>(
                      std::llround(static_cast<double>(strip->source_out_ms - strip->source_in_ms) / rate)
                  );
        }

        if (strip->type == StripType::Video) {
            syncStopFrameStripsForVideo(after, strip_id);
        }
    } else {
        if (is_left_edge) {
            const TimecodeMs old_end = strip->timelineEndMs();
            const TimecodeMs max_start = std::max<TimecodeMs>(0, old_end - kMinStripDurationMs);
            const TimecodeMs final_start = std::min(clamped_tl, max_start);
            strip->timeline_start_ms = final_start;
            strip->timeline_duration_ms = old_end - final_start;
        } else {
            const TimecodeMs min_end = strip->timeline_start_ms + kMinStripDurationMs;
            const TimecodeMs final_end = std::max(clamped_tl, min_end);
            strip->timeline_duration_ms = final_end - strip->timeline_start_ms;
        }
    }

    return commitSequenceMutation(
        model_,
        command_stack_,
        db_,
        is_left_edge ? "Trim strip start" : "Trim strip end",
        std::move(before),
        std::move(after)
    );
}

Result<std::string> TimelineOperations::duplicateStrip(
    const std::string& strip_id,
    std::optional<int> target_track_index
) {
    const TimelineStrip* existing = model_.findStripById(strip_id);
    if (existing == nullptr) {
        return Result<std::string>::failure(ErrorCode::NotFound, "Strip not found: " + strip_id);
    }

    std::vector<TimelineStrip> before = model_.strips();
    std::vector<TimelineStrip> after = before;

    TimelineStrip clone = *existing;
    clone.id = generateUniqueIdInVec(after, stripTypeToString(clone.type));
    clone.track_index = target_track_index.value_or(existing->track_index);
    clone.timeline_start_ms = existing->timelineEndMs();

    std::vector<TimelineStrip> cloned_sf_strips;
    if (clone.type == StripType::Video && !clone.stop_frames.empty()) {
        for (auto& sf : clone.stop_frames) {
            const std::string new_sf_id = generateUniqueIdInVec(after, "stop_frame");
            sf.id = new_sf_id;

            TimelineStrip sf_strip;
            sf_strip.id = new_sf_id;
            sf_strip.sequence_id = clone.sequence_id;
            sf_strip.type = StripType::StopFrame;
            sf_strip.track_index = kTrackStopFrame;
            sf_strip.parent_strip_id = clone.id;
            sf_strip.anchor_src_ms = sf.anchor_src_ms;
            sf_strip.timeline_duration_ms = sf.hold_duration_ms;
            sf_strip.timeline_start_ms = TimeRemapper::stopFrameTimelineStartMs(clone, new_sf_id);
            cloned_sf_strips.push_back(std::move(sf_strip));
        }
    }

    const std::string new_id = clone.id;
    after.push_back(std::move(clone));
    for (auto& sf_s : cloned_sf_strips) {
        after.push_back(std::move(sf_s));
    }

    const auto commit_res = commitSequenceMutation(
        model_,
        command_stack_,
        db_,
        "Duplicate strip",
        std::move(before),
        std::move(after)
    );
    if (!commit_res) {
        return Result<std::string>::failure(commit_res.error().code, commit_res.error().message);
    }

    return Result<std::string>::success(new_id);
}

Result<std::string> TimelineOperations::insertStrip(TimelineStrip strip, std::string label) {
    std::vector<TimelineStrip> before = model_.strips();
    std::vector<TimelineStrip> after = before;

    if (strip.id.empty()) {
        strip.id = generateUniqueIdInVec(after, stripTypeToString(strip.type));
    }
    if (strip.sequence_id.empty()) {
        strip.sequence_id = model_.metadata().id;
    }
    strip.timeline_start_ms = std::max<TimecodeMs>(0, strip.timeline_start_ms);
    strip.timeline_duration_ms = std::max<TimecodeMs>(kMinStripDurationMs, strip.timeline_duration_ms);

    const std::string inserted_id = strip.id;
    after.push_back(std::move(strip));

    const auto commit_res = commitSequenceMutation(
        model_,
        command_stack_,
        db_,
        std::move(label),
        std::move(before),
        std::move(after)
    );
    if (!commit_res) {
        return Result<std::string>::failure(commit_res.error().code, commit_res.error().message);
    }

    return Result<std::string>::success(inserted_id);
}

Result<std::string> TimelineOperations::addStopFrame(
    const std::string& video_strip_id,
    TimecodeMs timeline_ms,
    TimecodeMs hold_duration_ms
) {
    const TimelineStrip* existing = model_.findStripById(video_strip_id);
    if (existing == nullptr) {
        return Result<std::string>::failure(
            ErrorCode::NotFound,
            "Video strip not found: " + video_strip_id
        );
    }
    if (existing->type != StripType::Video) {
        return Result<std::string>::failure(
            ErrorCode::InvalidArgument,
            "Stop-frames can only be bound to video strips"
        );
    }
    if (timeline_ms < existing->timeline_start_ms || timeline_ms > existing->timelineEndMs()) {
        return Result<std::string>::failure(
            ErrorCode::InvalidArgument,
            "Stop-frame timestamp lies outside target video strip"
        );
    }

    const TimecodeMs clamped_hold = TimeRemapper::clampHoldDurationMs(hold_duration_ms);
    const RemapSample sample = TimeRemapper::mapTimelineToSource(*existing, timeline_ms);
    const TimecodeMs anchor_src = sample.source_ms;

    std::vector<TimelineStrip> before = model_.strips();
    std::vector<TimelineStrip> after = before;

    TimelineStrip* video = findStripInVec(after, video_strip_id);
    if (video == nullptr) {
        return Result<std::string>::failure(ErrorCode::InternalError, "Video strip missing in snapshot");
    }

    const TimecodeMs old_end = video->timelineEndMs();
    const std::string sf_id = generateUniqueIdInVec(after, "stop_frame");

    StopFrameSegment seg;
    seg.id = sf_id;
    seg.anchor_src_ms = anchor_src;
    seg.hold_duration_ms = clamped_hold;
    video->stop_frames.push_back(seg);
    video->stop_frames = TimeRemapper::sortedActiveStopFrames(*video);
    video->timeline_duration_ms = TimeRemapper::effectiveDurationMs(*video);

    TimelineStrip sf_strip;
    sf_strip.id = sf_id;
    sf_strip.sequence_id = video->sequence_id;
    sf_strip.type = StripType::StopFrame;
    sf_strip.track_index = kTrackStopFrame;
    sf_strip.parent_strip_id = video->id;
    sf_strip.anchor_src_ms = anchor_src;
    sf_strip.timeline_duration_ms = clamped_hold;
    sf_strip.timeline_start_ms = TimeRemapper::stopFrameTimelineStartMs(*video, sf_id);
    after.push_back(std::move(sf_strip));

    // Sync all stop-frames on this video strip and ripple downstream strips on the same track.
    syncStopFrameStripsForVideo(after, video_strip_id);
    shiftDownstreamOnTrack(after, existing->track_index, video_strip_id, old_end, clamped_hold);

    const auto commit_res = commitSequenceMutation(
        model_,
        command_stack_,
        db_,
        "Add stop-frame",
        std::move(before),
        std::move(after)
    );
    if (!commit_res) {
        return Result<std::string>::failure(commit_res.error().code, commit_res.error().message);
    }

    return Result<std::string>::success(sf_id);
}

Result<void> TimelineOperations::updateStopFrameDuration(
    const std::string& stop_frame_id,
    TimecodeMs new_hold_duration_ms
) {
    const TimelineStrip* sf_existing = model_.findStripById(stop_frame_id);
    if (sf_existing == nullptr || sf_existing->type != StripType::StopFrame) {
        return Result<void>::failure(
            ErrorCode::NotFound,
            "Stop-frame strip not found: " + stop_frame_id
        );
    }

    const TimecodeMs clamped_hold = TimeRemapper::clampHoldDurationMs(new_hold_duration_ms);
    const std::string parent_id = sf_existing->parent_strip_id;

    std::vector<TimelineStrip> before = model_.strips();
    std::vector<TimelineStrip> after = before;

    TimelineStrip* video = findStripInVec(after, parent_id);
    if (video == nullptr) {
        return Result<void>::failure(
            ErrorCode::NotFound,
            "Parent video strip not found: " + parent_id
        );
    }

    const TimecodeMs old_end = video->timelineEndMs();
    TimecodeMs old_hold = sf_existing->timeline_duration_ms;

    for (auto& seg : video->stop_frames) {
        if (seg.id == stop_frame_id) {
            old_hold = seg.hold_duration_ms;
            seg.hold_duration_ms = clamped_hold;
            break;
        }
    }

    const TimecodeMs delta_ms = clamped_hold - old_hold;
    video->timeline_duration_ms = TimeRemapper::effectiveDurationMs(*video);
    const int video_track = video->track_index;

    syncStopFrameStripsForVideo(after, parent_id);
    shiftDownstreamOnTrack(after, video_track, parent_id, old_end, delta_ms);

    return commitSequenceMutation(
        model_,
        command_stack_,
        db_,
        "Update stop-frame duration",
        std::move(before),
        std::move(after)
    );
}

Result<void> TimelineOperations::removeStopFrame(const std::string& stop_frame_id) {
    const TimelineStrip* sf_existing = model_.findStripById(stop_frame_id);
    if (sf_existing == nullptr || sf_existing->type != StripType::StopFrame) {
        return Result<void>::failure(
            ErrorCode::NotFound,
            "Stop-frame strip not found: " + stop_frame_id
        );
    }

    const std::string parent_id = sf_existing->parent_strip_id;
    const TimecodeMs old_hold = sf_existing->timeline_duration_ms;

    std::vector<TimelineStrip> before = model_.strips();
    std::vector<TimelineStrip> after = before;

    TimelineStrip* video = findStripInVec(after, parent_id);
    TimecodeMs old_end = 0;
    int video_track = kTrackVideo;
    if (video != nullptr) {
        old_end = video->timelineEndMs();
        video_track = video->track_index;
        video->stop_frames.erase(
            std::remove_if(
                video->stop_frames.begin(),
                video->stop_frames.end(),
                [&stop_frame_id](const StopFrameSegment& seg) { return seg.id == stop_frame_id; }
            ),
            video->stop_frames.end()
        );
        video->timeline_duration_ms = TimeRemapper::effectiveDurationMs(*video);
    }

    after.erase(
        std::remove_if(
            after.begin(),
            after.end(),
            [&stop_frame_id](const TimelineStrip& s) { return s.id == stop_frame_id; }
        ),
        after.end()
    );

    if (!parent_id.empty()) {
        syncStopFrameStripsForVideo(after, parent_id);
        shiftDownstreamOnTrack(after, video_track, parent_id, old_end, -old_hold);
    }

    return commitSequenceMutation(
        model_,
        command_stack_,
        db_,
        "Remove stop-frame",
        std::move(before),
        std::move(after)
    );
}

Result<int> TimelineOperations::removeGapsBetweenStrips(
    int track_index,
    bool ripple_linked_tracks
) {
    std::vector<TimelineStrip> before = model_.strips();
    std::vector<TimelineStrip> after = before;

    std::vector<size_t> track_indices;
    for (size_t i = 0; i < after.size(); ++i) {
        if (after[i].track_index == track_index) {
            track_indices.push_back(i);
        }
    }

    if (track_indices.empty()) {
        return Result<int>::success(0);
    }

    std::sort(
        track_indices.begin(),
        track_indices.end(),
        [&after](size_t a, size_t b) {
            if (after[a].timeline_start_ms != after[b].timeline_start_ms) {
                return after[a].timeline_start_ms < after[b].timeline_start_ms;
            }
            return after[a].id < after[b].id;
        }
    );

    int gaps_closed = 0;
    TimecodeMs cursor_ms = 0;

    for (size_t idx : track_indices) {
        TimelineStrip& strip = after[idx];
        const TimecodeMs old_start = strip.timeline_start_ms;
        const TimecodeMs old_end = strip.timelineEndMs();

        if (old_start > cursor_ms) {
            const TimecodeMs shift = cursor_ms - old_start; // negative
            strip.timeline_start_ms = cursor_ms;
            ++gaps_closed;

            if (strip.type == StripType::Video) {
                syncStopFrameStripsForVideo(after, strip.id);
            }

            if (ripple_linked_tracks) {
                for (auto& other : after) {
                    if (other.track_index == track_index || other.type == StripType::StopFrame) {
                        continue;
                    }
                    const bool is_child = (other.parent_strip_id == strip.id);
                    const bool falls_within_span =
                        (other.timeline_start_ms >= old_start && other.timeline_start_ms < old_end);
                    if (is_child || falls_within_span) {
                        other.timeline_start_ms = std::max<TimecodeMs>(0, other.timeline_start_ms + shift);
                    }
                }
            }
        }

        cursor_ms = std::max(cursor_ms, strip.timelineEndMs());
    }

    if (gaps_closed == 0) {
        return Result<int>::success(0);
    }

    const auto commit_res = commitSequenceMutation(
        model_,
        command_stack_,
        db_,
        "Remove gaps on track",
        std::move(before),
        std::move(after)
    );
    if (!commit_res) {
        return Result<int>::failure(commit_res.error().code, commit_res.error().message);
    }

    return Result<int>::success(gaps_closed);
}

TimecodeMs TimelineOperations::computeSnappedStartMs(
    const SequenceModel& model,
    const std::string& moving_strip_id,
    TimecodeMs proposed_start_ms,
    TimecodeMs strip_duration_ms,
    TimecodeMs snap_threshold_ms
) noexcept {
    const TimecodeMs clamped_proposed = std::max<TimecodeMs>(0, proposed_start_ms);
    if (snap_threshold_ms <= 0) {
        return clamped_proposed;
    }

    TimecodeMs best_start = clamped_proposed;
    TimecodeMs best_dist = snap_threshold_ms + 1;

    auto testCandidate = [&](TimecodeMs candidate_start) {
        if (candidate_start < 0) {
            return;
        }
        const TimecodeMs dist = std::llabs(candidate_start - clamped_proposed);
        if (dist <= snap_threshold_ms && dist < best_dist) {
            best_dist = dist;
            best_start = candidate_start;
        }
    };

    // Always allow snapping to timeline origin 0.
    testCandidate(0);

    for (const auto& other : model.strips()) {
        if (other.id == moving_strip_id) {
            continue;
        }
        const TimecodeMs other_start = other.timeline_start_ms;
        const TimecodeMs other_end = other.timelineEndMs();

        // Snap moving left edge to other start/end.
        testCandidate(other_start);
        testCandidate(other_end);

        // Snap moving right edge to other start/end.
        testCandidate(other_start - strip_duration_ms);
        testCandidate(other_end - strip_duration_ms);
    }

    return best_start;
}

Result<TimecodeMs> TimelineOperations::moveStrip(
    const std::string& strip_id,
    int new_track_index,
    TimecodeMs new_start_ms,
    TimecodeMs snap_threshold_ms
) {
    const TimelineStrip* existing = model_.findStripById(strip_id);
    if (existing == nullptr) {
        return Result<TimecodeMs>::failure(ErrorCode::NotFound, "Strip not found: " + strip_id);
    }
    if (new_track_index < 0 || new_track_index >= kTrackCount) {
        return Result<TimecodeMs>::failure(ErrorCode::InvalidArgument, "Target track index out of range");
    }

    const TimecodeMs snapped_start = computeSnappedStartMs(
        model_,
        strip_id,
        new_start_ms,
        existing->timeline_duration_ms,
        snap_threshold_ms
    );

    std::vector<TimelineStrip> before = model_.strips();
    std::vector<TimelineStrip> after = before;

    TimelineStrip* strip = findStripInVec(after, strip_id);
    if (strip == nullptr) {
        return Result<TimecodeMs>::failure(ErrorCode::InternalError, "Strip missing in snapshot");
    }

    strip->track_index = new_track_index;
    strip->timeline_start_ms = snapped_start;

    if (strip->type == StripType::Video) {
        syncStopFrameStripsForVideo(after, strip_id);
    }

    const auto commit_res = commitSequenceMutation(
        model_,
        command_stack_,
        db_,
        "Move strip",
        std::move(before),
        std::move(after)
    );
    if (!commit_res) {
        return Result<TimecodeMs>::failure(commit_res.error().code, commit_res.error().message);
    }

    return Result<TimecodeMs>::success(snapped_start);
}

} // namespace replaylark::timeline
