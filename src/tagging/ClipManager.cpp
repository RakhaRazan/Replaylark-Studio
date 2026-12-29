#include "tagging/ClipManager.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <memory>
#include <utility>

namespace replaylark {

namespace {

int64_t steadyNonce() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()
    ).count();
}

} // namespace

// ---------------------------------------------------------------------------
// TaggedClip <-> TaggedClipRow Conversion
// ---------------------------------------------------------------------------

TaggedClip TaggedClip::fromRow(const TaggedClipRow& row) {
    TaggedClip clip;
    clip.id = row.id;
    clip.media_id = row.media_id;
    clip.board_id = row.board_id;
    clip.button_id = row.button_id;
    clip.category_id = row.category_id;
    clip.group_name = row.category_id;
    clip.event_code = row.event_code;
    clip.label = row.label;
    clip.in_ms = row.start_ms;
    clip.out_ms = row.end_ms;
    clip.team_name = row.team_name;
    clip.player_label = row.player_label;
    clip.notes = row.notes;
    clip.color_hex = row.color_hex;
    clip.created_at_utc = row.created_at_utc;
    clip.updated_at_utc = row.updated_at_utc;

    if (!row.qualifiers_json.empty()) {
        const auto q = nlohmann::json::parse(row.qualifiers_json, nullptr, false);
        if (!q.is_discarded() && q.is_object()) {
            if (q.contains("group_name") && q["group_name"].is_string()) {
                const std::string g = q["group_name"].get<std::string>();
                if (!g.empty()) {
                    clip.group_name = g;
                }
            }
            if (q.contains("sort_order") && q["sort_order"].is_number_integer()) {
                clip.manual_sort_order = q["sort_order"].get<int>();
            }
            if (q.contains("flags") && q["flags"].is_object()) {
                const auto& flags = q["flags"];
                const bool pos = flags.value("positive", false);
                const bool neg = flags.value("negative", false);
                if (pos) {
                    clip.sentiment_flag = SentimentFlag::Positive;
                } else if (neg) {
                    clip.sentiment_flag = SentimentFlag::Negative;
                } else {
                    clip.sentiment_flag = SentimentFlag::Neutral;
                }
            }
            if (q.contains("custom_tags") && q["custom_tags"].is_array()) {
                for (const auto& item : q["custom_tags"]) {
                    if (item.is_string()) {
                        clip.custom_tags.push_back(item.get<std::string>());
                    }
                }
            }
        }
    }

    return clip;
}

TaggedClipRow TaggedClip::toRow() const {
    TaggedClipRow row;
    row.id = id;
    row.media_id = media_id;
    row.board_id = board_id;
    row.button_id = button_id;
    row.category_id = category_id.empty() ? group_name : category_id;
    row.event_code = event_code;
    row.label = label;
    row.start_ms = in_ms;
    row.end_ms = out_ms;
    row.team_name = team_name;
    row.player_label = player_label;
    row.notes = notes;
    row.color_hex = color_hex.empty() ? "#5B4CE6" : color_hex;
    row.created_at_utc = created_at_utc;
    row.updated_at_utc = updated_at_utc;

    nlohmann::json q = nlohmann::json::object();
    q["group_name"] = group_name.empty() ? row.category_id : group_name;
    q["sort_order"] = manual_sort_order;
    q["flags"] = {
        {"positive", sentiment_flag == SentimentFlag::Positive},
        {"negative", sentiment_flag == SentimentFlag::Negative}
    };
    q["custom_tags"] = custom_tags;
    row.qualifiers_json = q.dump();
    return row;
}

// ---------------------------------------------------------------------------
// Undo/Redo Commands
// ---------------------------------------------------------------------------

CmdAddClip::CmdAddClip(ClipManager& manager, TaggedClip clip)
    : manager_(manager), clip_(std::move(clip)) {}

void CmdAddClip::execute() {
    (void)manager_.applyInsertClip(clip_);
}

void CmdAddClip::undo() {
    (void)manager_.applyDeleteClip(clip_.id);
}

std::string CmdAddClip::label() const {
    return "Add Clip: " + clip_.label;
}

CmdDeleteClip::CmdDeleteClip(ClipManager& manager, TaggedClip snapshot)
    : manager_(manager), snapshot_(std::move(snapshot)) {}

void CmdDeleteClip::execute() {
    (void)manager_.applyDeleteClip(snapshot_.id);
}

void CmdDeleteClip::undo() {
    (void)manager_.applyInsertClip(snapshot_);
}

std::string CmdDeleteClip::label() const {
    return "Delete Clip: " + snapshot_.label;
}

CmdTrimClip::CmdTrimClip(
    ClipManager& manager,
    std::string clip_id,
    TimecodeMs old_in_ms,
    TimecodeMs old_out_ms,
    TimecodeMs new_in_ms,
    TimecodeMs new_out_ms
)
    : manager_(manager),
      clip_id_(std::move(clip_id)),
      old_in_ms_(old_in_ms),
      old_out_ms_(old_out_ms),
      new_in_ms_(new_in_ms),
      new_out_ms_(new_out_ms) {}

void CmdTrimClip::execute() {
    (void)manager_.applyTrimClip(clip_id_, new_in_ms_, new_out_ms_);
}

void CmdTrimClip::undo() {
    (void)manager_.applyTrimClip(clip_id_, old_in_ms_, old_out_ms_);
}

std::string CmdTrimClip::label() const {
    return "Trim Clip";
}

CmdSetClipFlag::CmdSetClipFlag(
    ClipManager& manager,
    std::string clip_id,
    SentimentFlag old_flag,
    SentimentFlag new_flag
)
    : manager_(manager),
      clip_id_(std::move(clip_id)),
      old_flag_(old_flag),
      new_flag_(new_flag) {}

void CmdSetClipFlag::execute() {
    (void)manager_.applySetClipFlag(clip_id_, new_flag_);
}

void CmdSetClipFlag::undo() {
    (void)manager_.applySetClipFlag(clip_id_, old_flag_);
}

std::string CmdSetClipFlag::label() const {
    return std::string("Set Clip Flag: ") + sentimentFlagToString(new_flag_);
}

CmdUpdateClipMeta::CmdUpdateClipMeta(
    ClipManager& manager,
    TaggedClip before_state,
    TaggedClip after_state
)
    : manager_(manager),
      before_state_(std::move(before_state)),
      after_state_(std::move(after_state)) {}

void CmdUpdateClipMeta::execute() {
    (void)manager_.applyUpdateClipMeta(after_state_);
}

void CmdUpdateClipMeta::undo() {
    (void)manager_.applyUpdateClipMeta(before_state_);
}

std::string CmdUpdateClipMeta::label() const {
    return "Update Clip Metadata";
}

CmdReorderClips::CmdReorderClips(
    ClipManager& manager,
    std::vector<std::pair<std::string, int>> old_orders,
    std::vector<std::pair<std::string, int>> new_orders
)
    : manager_(manager),
      old_orders_(std::move(old_orders)),
      new_orders_(std::move(new_orders)) {}

void CmdReorderClips::execute() {
    (void)manager_.applyReorderClips(new_orders_);
}

void CmdReorderClips::undo() {
    (void)manager_.applyReorderClips(old_orders_);
}

std::string CmdReorderClips::label() const {
    return "Reorder Clips";
}

CmdImportClips::CmdImportClips(ClipManager& manager, std::vector<TaggedClip> clips)
    : manager_(manager), clips_(std::move(clips)) {}

void CmdImportClips::execute() {
    (void)manager_.applyInsertClipsBatch(clips_);
}

void CmdImportClips::undo() {
    std::vector<std::string> ids;
    ids.reserve(clips_.size());
    for (const auto& c : clips_) {
        ids.push_back(c.id);
    }
    (void)manager_.applyDeleteClipsBatch(ids);
}

std::string CmdImportClips::label() const {
    return "Import Clips (" + std::to_string(clips_.size()) + ")";
}

// ---------------------------------------------------------------------------
// ClipManager Implementation
// ---------------------------------------------------------------------------

ClipManager::ClipManager(ProjectDatabase& db, CommandStack& command_stack)
    : db_(db), command_stack_(command_stack) {}

Result<void> ClipManager::loadFromDatabase(
    const std::string& media_id,
    TimecodeMs media_duration_ms
) {
    active_media_id_ = media_id;
    media_duration_ms_ = media_duration_ms;

    auto rows_res = db_.queryClipsByTime(media_id);
    if (!rows_res.ok()) {
        return Result<void>::failure(rows_res.error().code, rows_res.error().message);
    }

    clips_.clear();
    clips_.reserve(rows_res.value().size());
    for (const auto& row : rows_res.value()) {
        clips_.push_back(TaggedClip::fromRow(row));
    }
    pruneSelection();
    return Result<void>::success();
}

std::optional<TaggedClip> ClipManager::findClipById(const std::string& clip_id) const {
    for (const auto& c : clips_) {
        if (c.id == clip_id) {
            return c;
        }
    }
    return std::nullopt;
}

Result<void> ClipManager::validateBounds(
    TimecodeMs in_ms,
    TimecodeMs out_ms,
    TimecodeMs media_duration_ms
) {
    if (media_duration_ms <= 0) {
        return Result<void>::failure(
            ErrorCode::InvalidArgument,
            "media_duration_ms must be > 0"
        );
    }
    if (in_ms < 0 || out_ms > media_duration_ms || in_ms >= out_ms) {
        return Result<void>::failure(
            ErrorCode::InvalidArgument,
            "Clip bounds out of range: must satisfy 0 <= in_ms < out_ms <= media_duration_ms"
        );
    }
    const TimecodeMs min_dur = std::min<TimecodeMs>(kMinClipDurationMs, media_duration_ms);
    if ((out_ms - in_ms) < min_dur) {
        return Result<void>::failure(
            ErrorCode::InvalidArgument,
            "Clip duration must be at least " + std::to_string(min_dur) + " ms"
        );
    }
    return Result<void>::success();
}

Result<std::string> ClipManager::addClip(TaggedClip clip) {
    if (clip.media_id.empty()) {
        clip.media_id = active_media_id_;
    }
    if (clip.media_id.empty()) {
        return Result<std::string>::failure(
            ErrorCode::InvalidArgument,
            "Clip media_id must not be empty"
        );
    }
    if (clip.label.empty()) {
        return Result<std::string>::failure(
            ErrorCode::InvalidArgument,
            "Clip label must not be empty"
        );
    }

    const auto bounds_res = validateBounds(clip.in_ms, clip.out_ms, media_duration_ms_);
    if (!bounds_res.ok()) {
        return Result<std::string>::failure(bounds_res.error().code, bounds_res.error().message);
    }

    if (clip.id.empty()) {
        clip.id = generateClipId();
    } else if (findClipById(clip.id).has_value()) {
        return Result<std::string>::failure(
            ErrorCode::InvalidArgument,
            "Duplicate clip id: " + clip.id
        );
    }

    if (clip.group_name.empty()) {
        clip.group_name = clip.category_id.empty() ? "General" : clip.category_id;
    }
    if (clip.category_id.empty()) {
        clip.category_id = clip.group_name;
    }
    if (clip.event_code.empty()) {
        clip.event_code = clip.label;
    }
    if (clip.manual_sort_order == 0 && !clips_.empty()) {
        int max_order = -1;
        for (const auto& existing : clips_) {
            max_order = std::max(max_order, existing.manual_sort_order);
        }
        clip.manual_sort_order = max_order + 1;
    }
    const std::string now = ProjectDatabase::utcNowIso8601();
    if (clip.created_at_utc.empty()) {
        clip.created_at_utc = now;
    }
    clip.updated_at_utc = now;

    const std::string clip_id = clip.id;
    last_error_ = Error{};
    command_stack_.pushAndExecute(std::make_unique<CmdAddClip>(*this, std::move(clip)));
    if (!last_error_.isOk()) {
        return Result<std::string>::failure(last_error_.code, last_error_.message);
    }
    return Result<std::string>::success(clip_id);
}

Result<void> ClipManager::deleteClip(const std::string& clip_id) {
    const auto existing = findClipById(clip_id);
    if (!existing.has_value()) {
        return Result<void>::failure(ErrorCode::NotFound, "Clip not found: " + clip_id);
    }

    last_error_ = Error{};
    command_stack_.pushAndExecute(std::make_unique<CmdDeleteClip>(*this, *existing));
    if (!last_error_.isOk()) {
        return Result<void>::failure(last_error_.code, last_error_.message);
    }
    return Result<void>::success();
}

Result<void> ClipManager::trimClip(
    const std::string& clip_id,
    TimecodeMs new_in_ms,
    TimecodeMs new_out_ms
) {
    const auto existing = findClipById(clip_id);
    if (!existing.has_value()) {
        return Result<void>::failure(ErrorCode::NotFound, "Clip not found: " + clip_id);
    }

    const auto bounds_res = validateBounds(new_in_ms, new_out_ms, media_duration_ms_);
    if (!bounds_res.ok()) {
        return bounds_res;
    }

    last_error_ = Error{};
    command_stack_.pushAndExecute(std::make_unique<CmdTrimClip>(
        *this,
        clip_id,
        existing->in_ms,
        existing->out_ms,
        new_in_ms,
        new_out_ms
    ));
    if (!last_error_.isOk()) {
        return Result<void>::failure(last_error_.code, last_error_.message);
    }
    return Result<void>::success();
}

Result<void> ClipManager::setClipFlag(const std::string& clip_id, SentimentFlag flag) {
    const auto existing = findClipById(clip_id);
    if (!existing.has_value()) {
        return Result<void>::failure(ErrorCode::NotFound, "Clip not found: " + clip_id);
    }

    last_error_ = Error{};
    command_stack_.pushAndExecute(std::make_unique<CmdSetClipFlag>(
        *this,
        clip_id,
        existing->sentiment_flag,
        flag
    ));
    if (!last_error_.isOk()) {
        return Result<void>::failure(last_error_.code, last_error_.message);
    }
    return Result<void>::success();
}

Result<void> ClipManager::updateClipMeta(const std::string& clip_id, const ClipMetaPatch& patch) {
    const auto existing = findClipById(clip_id);
    if (!existing.has_value()) {
        return Result<void>::failure(ErrorCode::NotFound, "Clip not found: " + clip_id);
    }

    TaggedClip updated = *existing;
    if (patch.label.has_value()) {
        if (patch.label->empty()) {
            return Result<void>::failure(ErrorCode::InvalidArgument, "Clip label cannot be empty");
        }
        updated.label = *patch.label;
    }
    if (patch.group_name.has_value()) {
        updated.group_name = *patch.group_name;
    }
    if (patch.category_id.has_value()) {
        updated.category_id = *patch.category_id;
    }
    if (patch.event_code.has_value()) {
        updated.event_code = *patch.event_code;
    }
    if (patch.team_name.has_value()) {
        updated.team_name = *patch.team_name;
    }
    if (patch.player_label.has_value()) {
        updated.player_label = *patch.player_label;
    }
    if (patch.notes.has_value()) {
        updated.notes = *patch.notes;
    }
    if (patch.color_hex.has_value()) {
        updated.color_hex = *patch.color_hex;
    }
    if (patch.custom_tags.has_value()) {
        updated.custom_tags = *patch.custom_tags;
    }
    updated.updated_at_utc = ProjectDatabase::utcNowIso8601();

    last_error_ = Error{};
    command_stack_.pushAndExecute(std::make_unique<CmdUpdateClipMeta>(
        *this,
        *existing,
        std::move(updated)
    ));
    if (!last_error_.isOk()) {
        return Result<void>::failure(last_error_.code, last_error_.message);
    }
    return Result<void>::success();
}

Result<void> ClipManager::reorderClips(const std::vector<std::pair<std::string, int>>& new_orders) {
    if (new_orders.empty()) {
        return Result<void>::success();
    }

    std::vector<std::pair<std::string, int>> old_orders;
    old_orders.reserve(new_orders.size());
    for (const auto& [clip_id, _] : new_orders) {
        const auto existing = findClipById(clip_id);
        if (!existing.has_value()) {
            return Result<void>::failure(ErrorCode::NotFound, "Clip not found: " + clip_id);
        }
        old_orders.emplace_back(clip_id, existing->manual_sort_order);
    }

    last_error_ = Error{};
    command_stack_.pushAndExecute(std::make_unique<CmdReorderClips>(
        *this,
        std::move(old_orders),
        new_orders
    ));
    if (!last_error_.isOk()) {
        return Result<void>::failure(last_error_.code, last_error_.message);
    }
    return Result<void>::success();
}

Result<size_t> ClipManager::importClipsBatch(std::vector<TaggedClip> clips) {
    if (active_media_id_.empty()) {
        return Result<size_t>::failure(
            ErrorCode::InvalidArgument,
            "No active media loaded for clip import"
        );
    }
    if (clips.empty()) {
        return Result<size_t>::success(0u);
    }

    int next_order = 0;
    for (const auto& existing : clips_) {
        next_order = std::max(next_order, existing.manual_sort_order + 1);
    }

    const std::string now = ProjectDatabase::utcNowIso8601();
    const int64_t nonce = steadyNonce();
    std::vector<TaggedClip> prepared;
    prepared.reserve(clips.size());

    for (size_t i = 0; i < clips.size(); ++i) {
        TaggedClip c = std::move(clips[i]);
        c.media_id = active_media_id_;
        c.board_id.clear();
        c.button_id.clear();

        if (media_duration_ms_ > 0) {
            c.in_ms = std::clamp<TimecodeMs>(c.in_ms, 0, std::max<TimecodeMs>(0, media_duration_ms_ - 1));
            c.out_ms = std::clamp<TimecodeMs>(c.out_ms, c.in_ms, media_duration_ms_);
            const TimecodeMs min_dur = std::min<TimecodeMs>(kMinClipDurationMs, media_duration_ms_);
            if (c.out_ms - c.in_ms < min_dur) {
                c.out_ms = std::min<TimecodeMs>(media_duration_ms_, c.in_ms + min_dur);
                if (c.out_ms - c.in_ms < min_dur) {
                    c.in_ms = std::max<TimecodeMs>(0, c.out_ms - min_dur);
                }
            }
        }
        if (c.out_ms <= c.in_ms) {
            continue;
        }

        if (c.id.empty() || findClipById(c.id).has_value()) {
            c.id = "imp_" + std::to_string(nonce) + "_" + std::to_string(i + 1);
        }
        if (c.label.empty()) {
            c.label = c.event_code.empty() ? "Imported Clip" : c.event_code;
        }
        if (c.group_name.empty()) {
            c.group_name = c.category_id.empty() ? "General" : c.category_id;
        }
        if (c.category_id.empty()) {
            c.category_id = c.group_name;
        }
        if (c.event_code.empty()) {
            c.event_code = c.label;
        }
        c.manual_sort_order = next_order++;
        c.created_at_utc = now;
        c.updated_at_utc = now;
        prepared.push_back(std::move(c));
    }

    if (prepared.empty()) {
        return Result<size_t>::success(0u);
    }

    const size_t count = prepared.size();
    last_error_ = Error{};
    command_stack_.pushAndExecute(std::make_unique<CmdImportClips>(*this, std::move(prepared)));
    if (!last_error_.isOk()) {
        return Result<size_t>::failure(last_error_.code, last_error_.message);
    }
    return Result<size_t>::success(count);
}

void ClipManager::selectClip(const std::string& clip_id, bool additive) {
    if (!findClipById(clip_id).has_value()) {
        return;
    }
    if (!additive) {
        selected_clip_ids_.clear();
    }
    if (!isClipSelected(clip_id)) {
        selected_clip_ids_.push_back(clip_id);
    }
    focused_clip_id_ = clip_id;
}

void ClipManager::deselectClip(const std::string& clip_id) {
    selected_clip_ids_.erase(
        std::remove(selected_clip_ids_.begin(), selected_clip_ids_.end(), clip_id),
        selected_clip_ids_.end()
    );
    if (focused_clip_id_ == clip_id) {
        focused_clip_id_ = selected_clip_ids_.empty() ? "" : selected_clip_ids_.back();
    }
}

void ClipManager::toggleSelectClip(const std::string& clip_id) {
    if (isClipSelected(clip_id)) {
        deselectClip(clip_id);
    } else {
        selectClip(clip_id, true);
    }
}

void ClipManager::setSelectedClipIds(std::vector<std::string> ids) {
    selected_clip_ids_.clear();
    for (const auto& id : ids) {
        if (findClipById(id).has_value() && !isClipSelected(id)) {
            selected_clip_ids_.push_back(id);
        }
    }
    focused_clip_id_ = selected_clip_ids_.empty() ? "" : selected_clip_ids_.back();
}

void ClipManager::clearSelection() {
    selected_clip_ids_.clear();
    focused_clip_id_.clear();
}

bool ClipManager::isClipSelected(const std::string& clip_id) const {
    return std::find(selected_clip_ids_.begin(), selected_clip_ids_.end(), clip_id) !=
           selected_clip_ids_.end();
}

void ClipManager::setFocusedClipId(const std::string& clip_id) {
    if (clip_id.empty() || findClipById(clip_id).has_value()) {
        focused_clip_id_ = clip_id;
    }
}

Result<std::string> ClipManager::buildEditorSequenceFromSelected(
    const std::string& sequence_name,
    int width,
    int height,
    int fps_num,
    int fps_den
) {
    if (sequence_name.empty()) {
        return Result<std::string>::failure(
            ErrorCode::InvalidArgument,
            "sequence_name must not be empty"
        );
    }
    if (selected_clip_ids_.empty()) {
        return Result<std::string>::failure(
            ErrorCode::InvalidArgument,
            "No clips selected for sequence export"
        );
    }

    // Reuse existing sequence with the same name or create a new one.
    std::string sequence_id;
    TimecodeMs cursor_ms = 0;
    int next_sort_order = 0;

    const auto existing_seqs = db_.listSequences();
    if (!existing_seqs.ok()) {
        return Result<std::string>::failure(
            existing_seqs.error().code,
            existing_seqs.error().message
        );
    }

    for (const auto& seq : existing_seqs.value()) {
        if (seq.name == sequence_name) {
            sequence_id = seq.id;
            const auto existing_strips = db_.queryTimelineStrips(sequence_id);
            if (!existing_strips.ok()) {
                return Result<std::string>::failure(
                    existing_strips.error().code,
                    existing_strips.error().message
                );
            }
            for (const auto& st : existing_strips.value()) {
                cursor_ms = std::max<TimecodeMs>(
                    cursor_ms,
                    st.timeline_start_ms + st.timeline_duration_ms
                );
                next_sort_order = std::max(next_sort_order, st.sort_order + 1);
            }
            break;
        }
    }

    if (sequence_id.empty()) {
        SequenceRow seq;
        seq.id = generateSequenceId();
        seq.name = sequence_name;
        seq.width = (width > 0) ? width : 1920;
        seq.height = (height > 0) ? height : 1080;
        seq.fps_num = (fps_num > 0) ? fps_num : 30;
        seq.fps_den = (fps_den > 0) ? fps_den : 1;
        const std::string now = ProjectDatabase::utcNowIso8601();
        seq.created_at_utc = now;
        seq.updated_at_utc = now;

        const auto seq_res = db_.upsertSequence(seq);
        if (!seq_res.ok()) {
            return Result<std::string>::failure(seq_res.error().code, seq_res.error().message);
        }
        sequence_id = seq.id;
    }

    for (const auto& clip_id : selected_clip_ids_) {
        const auto clip_opt = findClipById(clip_id);
        if (!clip_opt.has_value()) {
            continue;
        }
        const TaggedClip& clip = *clip_opt;
        const TimecodeMs dur_ms = clip.durationMs();
        if (dur_ms <= 0) {
            continue;
        }

        TimelineStripRow strip;
        strip.id = generateStripId(sequence_id, next_sort_order);
        strip.sequence_id = sequence_id;
        // Locked schema CHECK constraint: 'video_clip' | 'stop_frame' | 'board2d_clip'.
        strip.strip_type = "video_clip";
        strip.track_index = 0;
        strip.sort_order = next_sort_order;
        strip.timeline_start_ms = cursor_ms;
        strip.timeline_duration_ms = dur_ms;
        strip.media_id = clip.media_id;
        strip.source_in_ms = clip.in_ms;
        strip.source_out_ms = clip.out_ms;
        strip.playback_rate = 1.0;
        strip.tagged_clip_id = clip.id;
        strip.metadata_json = nlohmann::json{
            {"label", clip.label},
            {"group_name", clip.group_name},
            {"sentiment", sentimentFlagToString(clip.sentiment_flag)}
        }.dump();

        const auto st_res = db_.upsertTimelineStrip(strip);
        if (!st_res.ok()) {
            return Result<std::string>::failure(st_res.error().code, st_res.error().message);
        }

        cursor_ms += dur_ms;
        ++next_sort_order;
    }

    return Result<std::string>::success(sequence_id);
}

ClipSummaryStats ClipManager::computeSummaryStats() const {
    ClipSummaryStats stats;
    stats.total_clips = clips_.size();
    stats.count_by_sentiment[SentimentFlag::Neutral] = 0;
    stats.count_by_sentiment[SentimentFlag::Positive] = 0;
    stats.count_by_sentiment[SentimentFlag::Negative] = 0;

    for (const auto& clip : clips_) {
        stats.total_duration_ms += clip.durationMs();
        const std::string group_key = clip.group_name.empty() ? clip.category_id : clip.group_name;
        stats.count_by_group[group_key] += 1;
        if (!clip.button_id.empty()) {
            stats.count_by_button[clip.button_id] += 1;
        }
        stats.count_by_sentiment[clip.sentiment_flag] += 1;
    }

    return stats;
}

Result<void> ClipManager::applyInsertClip(const TaggedClip& clip) {
    const auto res = db_.insertClip(clip.toRow());
    if (!res.ok()) {
        last_error_ = res.error();
        return res;
    }

    const auto it = std::find_if(clips_.begin(), clips_.end(), [&](const TaggedClip& c) {
        return c.id == clip.id;
    });
    if (it != clips_.end()) {
        *it = clip;
    } else {
        clips_.push_back(clip);
    }
    return Result<void>::success();
}

Result<void> ClipManager::applyDeleteClip(const std::string& clip_id) {
    const auto res = db_.deleteClip(clip_id);
    if (!res.ok()) {
        last_error_ = res.error();
        return res;
    }

    clips_.erase(
        std::remove_if(clips_.begin(), clips_.end(), [&](const TaggedClip& c) {
            return c.id == clip_id;
        }),
        clips_.end()
    );
    pruneSelection();
    return Result<void>::success();
}

Result<void> ClipManager::applyTrimClip(
    const std::string& clip_id,
    TimecodeMs in_ms,
    TimecodeMs out_ms
) {
    const auto res = db_.updateClipTrim(clip_id, in_ms, out_ms);
    if (!res.ok()) {
        last_error_ = res.error();
        return res;
    }

    for (auto& c : clips_) {
        if (c.id == clip_id) {
            c.in_ms = in_ms;
            c.out_ms = out_ms;
            c.updated_at_utc = ProjectDatabase::utcNowIso8601();
            break;
        }
    }
    return Result<void>::success();
}

Result<void> ClipManager::applySetClipFlag(const std::string& clip_id, SentimentFlag flag) {
    const bool is_pos = (flag == SentimentFlag::Positive);
    const bool is_neg = (flag == SentimentFlag::Negative);

    const auto r1 = db_.updateClipFlag(clip_id, "positive", is_pos);
    if (!r1.ok()) {
        last_error_ = r1.error();
        return r1;
    }
    const auto r2 = db_.updateClipFlag(clip_id, "negative", is_neg);
    if (!r2.ok()) {
        last_error_ = r2.error();
        return r2;
    }

    for (auto& c : clips_) {
        if (c.id == clip_id) {
            c.sentiment_flag = flag;
            c.updated_at_utc = ProjectDatabase::utcNowIso8601();
            break;
        }
    }
    return Result<void>::success();
}

Result<void> ClipManager::applyUpdateClipMeta(const TaggedClip& full_clip) {
    const TaggedClipRow row = full_clip.toRow();

    SqliteStmt stmt;
    const auto prep = stmt.prepare(
        db_.connection(),
        "UPDATE tagged_clips "
        "SET category_id = ?1, event_code = ?2, label = ?3, team_name = ?4, "
        "player_label = ?5, qualifiers_json = ?6, notes = ?7, color_hex = ?8, "
        "updated_at_utc = ?9 "
        "WHERE id = ?10;"
    );
    if (!prep.ok()) {
        last_error_ = prep.error();
        return prep;
    }

    const std::string now = ProjectDatabase::utcNowIso8601();
    auto b = stmt.bindText(1, row.category_id);
    if (b.ok()) b = stmt.bindText(2, row.event_code);
    if (b.ok()) b = stmt.bindText(3, row.label);
    if (b.ok()) b = stmt.bindText(4, row.team_name);
    if (b.ok()) b = stmt.bindText(5, row.player_label);
    if (b.ok()) b = stmt.bindText(6, row.qualifiers_json);
    if (b.ok()) b = stmt.bindText(7, row.notes);
    if (b.ok()) b = stmt.bindText(8, row.color_hex);
    if (b.ok()) b = stmt.bindText(9, now);
    if (b.ok()) b = stmt.bindText(10, row.id);
    if (!b.ok()) {
        last_error_ = b.error();
        return b;
    }

    const auto step_res = stmt.stepDone();
    if (!step_res.ok()) {
        last_error_ = step_res.error();
        return step_res;
    }

    for (auto& c : clips_) {
        if (c.id == full_clip.id) {
            c = full_clip;
            c.updated_at_utc = now;
            break;
        }
    }
    return Result<void>::success();
}

Result<void> ClipManager::applyReorderClips(const std::vector<std::pair<std::string, int>>& orders) {
    SqliteTransaction tx(db_.connection());
    const auto begin_res = tx.beginImmediate();
    if (!begin_res.ok()) {
        last_error_ = begin_res.error();
        return begin_res;
    }

    for (const auto& [clip_id, order] : orders) {
        const auto res = db_.updateClipSortOrder(clip_id, order);
        if (!res.ok()) {
            last_error_ = res.error();
            return res;
        }
    }

    const auto commit_res = tx.commit();
    if (!commit_res.ok()) {
        last_error_ = commit_res.error();
        return commit_res;
    }

    for (const auto& [clip_id, order] : orders) {
        for (auto& c : clips_) {
            if (c.id == clip_id) {
                c.manual_sort_order = order;
                break;
            }
        }
    }
    return Result<void>::success();
}

Result<void> ClipManager::applyInsertClipsBatch(const std::vector<TaggedClip>& clips) {
    SqliteTransaction tx(db_.connection());
    const auto begin_res = tx.beginImmediate();
    if (!begin_res.ok()) {
        last_error_ = begin_res.error();
        return begin_res;
    }

    for (const auto& clip : clips) {
        const auto res = db_.insertClip(clip.toRow());
        if (!res.ok()) {
            last_error_ = res.error();
            return res;
        }
    }

    const auto commit_res = tx.commit();
    if (!commit_res.ok()) {
        last_error_ = commit_res.error();
        return commit_res;
    }

    for (const auto& clip : clips) {
        const auto it = std::find_if(clips_.begin(), clips_.end(), [&](const TaggedClip& c) {
            return c.id == clip.id;
        });
        if (it != clips_.end()) {
            *it = clip;
        } else {
            clips_.push_back(clip);
        }
    }
    return Result<void>::success();
}

Result<void> ClipManager::applyDeleteClipsBatch(const std::vector<std::string>& clip_ids) {
    SqliteTransaction tx(db_.connection());
    const auto begin_res = tx.beginImmediate();
    if (!begin_res.ok()) {
        last_error_ = begin_res.error();
        return begin_res;
    }

    for (const auto& clip_id : clip_ids) {
        const auto res = db_.deleteClip(clip_id);
        if (!res.ok()) {
            last_error_ = res.error();
            return res;
        }
    }

    const auto commit_res = tx.commit();
    if (!commit_res.ok()) {
        last_error_ = commit_res.error();
        return commit_res;
    }

    for (const auto& clip_id : clip_ids) {
        clips_.erase(
            std::remove_if(clips_.begin(), clips_.end(), [&](const TaggedClip& c) {
                return c.id == clip_id;
            }),
            clips_.end()
        );
    }
    pruneSelection();
    return Result<void>::success();
}

std::string ClipManager::generateClipId() const {
    const int64_t nonce = steadyNonce();
    size_t suffix = clips_.size() + 1;
    while (true) {
        std::string id = "clip_" + std::to_string(nonce) + "_" + std::to_string(suffix);
        if (!findClipById(id).has_value()) {
            return id;
        }
        ++suffix;
    }
}

std::string ClipManager::generateSequenceId() const {
    return "seq_" + std::to_string(steadyNonce());
}

std::string ClipManager::generateStripId(const std::string& sequence_id, int index) const {
    return sequence_id + "_strip_" + std::to_string(index) + "_" + std::to_string(steadyNonce());
}

void ClipManager::pruneSelection() {
    selected_clip_ids_.erase(
        std::remove_if(
            selected_clip_ids_.begin(),
            selected_clip_ids_.end(),
            [&](const std::string& id) { return !findClipById(id).has_value(); }
        ),
        selected_clip_ids_.end()
    );
    if (!focused_clip_id_.empty() && !findClipById(focused_clip_id_).has_value()) {
        focused_clip_id_ = selected_clip_ids_.empty() ? "" : selected_clip_ids_.back();
    }
}

} // namespace replaylark
