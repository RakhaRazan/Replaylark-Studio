#pragma once

#include "core/CommandStack.hpp"
#include "core/Types.hpp"
#include "data/ProjectDatabase.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace replaylark {

enum class SentimentFlag : int {
    Neutral = 0,
    Positive = 1,
    Negative = 2
};

inline const char* sentimentFlagToString(SentimentFlag flag) noexcept {
    switch (flag) {
        case SentimentFlag::Positive: return "positive";
        case SentimentFlag::Negative: return "negative";
        case SentimentFlag::Neutral: return "neutral";
    }
    return "neutral";
}

struct TaggedClip {
    std::string id;
    std::string media_id;
    std::string board_id;
    std::string button_id;
    std::string category_id;
    std::string group_name;
    std::string event_code;
    std::string label;
    TimecodeMs in_ms = 0;
    TimecodeMs out_ms = 0;
    std::string team_name;
    std::string player_label;
    std::string notes;
    std::string color_hex = "#5B4CE6";
    SentimentFlag sentiment_flag = SentimentFlag::Neutral;
    std::vector<std::string> custom_tags;
    int manual_sort_order = 0;
    std::string created_at_utc;
    std::string updated_at_utc;

    TimecodeMs durationMs() const noexcept {
        return (out_ms > in_ms) ? (out_ms - in_ms) : 0;
    }

    static TaggedClip fromRow(const TaggedClipRow& row);
    TaggedClipRow toRow() const;
};

struct ClipMetaPatch {
    std::optional<std::string> label;
    std::optional<std::string> group_name;
    std::optional<std::string> category_id;
    std::optional<std::string> event_code;
    std::optional<std::string> team_name;
    std::optional<std::string> player_label;
    std::optional<std::string> notes;
    std::optional<std::string> color_hex;
    std::optional<std::vector<std::string>> custom_tags;
};

struct ClipSummaryStats {
    size_t total_clips = 0;
    TimecodeMs total_duration_ms = 0;
    std::map<std::string, size_t> count_by_group;
    std::map<std::string, size_t> count_by_button;
    std::map<SentimentFlag, size_t> count_by_sentiment;
};

class ClipManager;

class CmdAddClip final : public ICommand {
public:
    CmdAddClip(ClipManager& manager, TaggedClip clip);
    void execute() override;
    void undo() override;
    std::string label() const override;

private:
    ClipManager& manager_;
    TaggedClip clip_;
};

class CmdDeleteClip final : public ICommand {
public:
    CmdDeleteClip(ClipManager& manager, TaggedClip snapshot);
    void execute() override;
    void undo() override;
    std::string label() const override;

private:
    ClipManager& manager_;
    TaggedClip snapshot_;
};

class CmdTrimClip final : public ICommand {
public:
    CmdTrimClip(
        ClipManager& manager,
        std::string clip_id,
        TimecodeMs old_in_ms,
        TimecodeMs old_out_ms,
        TimecodeMs new_in_ms,
        TimecodeMs new_out_ms
    );
    void execute() override;
    void undo() override;
    std::string label() const override;

private:
    ClipManager& manager_;
    std::string clip_id_;
    TimecodeMs old_in_ms_ = 0;
    TimecodeMs old_out_ms_ = 0;
    TimecodeMs new_in_ms_ = 0;
    TimecodeMs new_out_ms_ = 0;
};

class CmdSetClipFlag final : public ICommand {
public:
    CmdSetClipFlag(
        ClipManager& manager,
        std::string clip_id,
        SentimentFlag old_flag,
        SentimentFlag new_flag
    );
    void execute() override;
    void undo() override;
    std::string label() const override;

private:
    ClipManager& manager_;
    std::string clip_id_;
    SentimentFlag old_flag_ = SentimentFlag::Neutral;
    SentimentFlag new_flag_ = SentimentFlag::Neutral;
};

class CmdUpdateClipMeta final : public ICommand {
public:
    CmdUpdateClipMeta(
        ClipManager& manager,
        TaggedClip before_state,
        TaggedClip after_state
    );
    void execute() override;
    void undo() override;
    std::string label() const override;

private:
    ClipManager& manager_;
    TaggedClip before_state_;
    TaggedClip after_state_;
};

class CmdReorderClips final : public ICommand {
public:
    CmdReorderClips(
        ClipManager& manager,
        std::vector<std::pair<std::string, int>> old_orders,
        std::vector<std::pair<std::string, int>> new_orders
    );
    void execute() override;
    void undo() override;
    std::string label() const override;

private:
    ClipManager& manager_;
    std::vector<std::pair<std::string, int>> old_orders_;
    std::vector<std::pair<std::string, int>> new_orders_;
};

class CmdImportClips final : public ICommand {
public:
    CmdImportClips(ClipManager& manager, std::vector<TaggedClip> clips);
    void execute() override;
    void undo() override;
    std::string label() const override;

private:
    ClipManager& manager_;
    std::vector<TaggedClip> clips_;
};

class ClipManager {
public:
    static constexpr TimecodeMs kMinClipDurationMs = 250;

    ClipManager(ProjectDatabase& db, CommandStack& command_stack);

    Result<void> loadFromDatabase(const std::string& media_id, TimecodeMs media_duration_ms);
    void setMediaDurationMs(TimecodeMs media_duration_ms) noexcept {
        media_duration_ms_ = media_duration_ms;
    }
    TimecodeMs mediaDurationMs() const noexcept { return media_duration_ms_; }
    const std::string& activeMediaId() const noexcept { return active_media_id_; }

    const std::vector<TaggedClip>& clips() const noexcept { return clips_; }
    std::optional<TaggedClip> findClipById(const std::string& clip_id) const;

    // Non-destructive bounds validator: 0 <= in_ms < out_ms <= media_duration_ms, dur >= 250 ms.
    static Result<void> validateBounds(
        TimecodeMs in_ms,
        TimecodeMs out_ms,
        TimecodeMs media_duration_ms
    );

    // Undoable clip operations (routed through CommandStack).
    Result<std::string> addClip(TaggedClip clip);
    Result<void> deleteClip(const std::string& clip_id);
    Result<void> trimClip(const std::string& clip_id, TimecodeMs new_in_ms, TimecodeMs new_out_ms);
    Result<void> setClipFlag(const std::string& clip_id, SentimentFlag flag);
    Result<void> updateClipMeta(const std::string& clip_id, const ClipMetaPatch& patch);
    Result<void> reorderClips(const std::vector<std::pair<std::string, int>>& new_orders);
    Result<size_t> importClipsBatch(std::vector<TaggedClip> clips);

    // Multi-selection & focus tracking.
    void selectClip(const std::string& clip_id, bool additive = false);
    void deselectClip(const std::string& clip_id);
    void toggleSelectClip(const std::string& clip_id);
    void setSelectedClipIds(std::vector<std::string> ids);
    void clearSelection();
    bool isClipSelected(const std::string& clip_id) const;
    const std::vector<std::string>& selectedClipIds() const noexcept { return selected_clip_ids_; }

    void setFocusedClipId(const std::string& clip_id);
    const std::string& focusedClipId() const noexcept { return focused_clip_id_; }

    // Builds or appends a Workspace 2 sequence with contiguous video_clip timeline_strips.
    Result<std::string> buildEditorSequenceFromSelected(
        const std::string& sequence_name,
        int width = 1920,
        int height = 1080,
        int fps_num = 30,
        int fps_den = 1
    );

    // Summary stats reusable by Phase 6 PDF Reports.
    ClipSummaryStats computeSummaryStats() const;

    // Internal primitives invoked by ICommand execute()/undo().
    Result<void> applyInsertClip(const TaggedClip& clip);
    Result<void> applyDeleteClip(const std::string& clip_id);
    Result<void> applyTrimClip(const std::string& clip_id, TimecodeMs in_ms, TimecodeMs out_ms);
    Result<void> applySetClipFlag(const std::string& clip_id, SentimentFlag flag);
    Result<void> applyUpdateClipMeta(const TaggedClip& full_clip);
    Result<void> applyReorderClips(const std::vector<std::pair<std::string, int>>& orders);
    Result<void> applyInsertClipsBatch(const std::vector<TaggedClip>& clips);
    Result<void> applyDeleteClipsBatch(const std::vector<std::string>& clip_ids);

    const Error& lastError() const noexcept { return last_error_; }

private:
    std::string generateClipId() const;
    std::string generateSequenceId() const;
    std::string generateStripId(const std::string& sequence_id, int index) const;
    void pruneSelection();

    ProjectDatabase& db_;
    CommandStack& command_stack_;
    std::string active_media_id_;
    TimecodeMs media_duration_ms_ = 0;

    std::vector<TaggedClip> clips_;
    std::vector<std::string> selected_clip_ids_;
    std::string focused_clip_id_;
    Error last_error_;
};

} // namespace replaylark
