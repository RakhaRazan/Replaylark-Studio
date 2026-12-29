#pragma once

#include "core/Types.hpp"
#include "data/ProjectDatabase.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace replaylark {

struct TagButton {
    std::string id;
    std::string board_id;
    std::string category_id;
    std::string group_name;
    std::string color_hex = "#5B4CE6";
    std::string event_id;
    std::string label;
    std::string hotkey;
    bool is_toggle_mode = false; // false = Auto Pre/Post-Roll, true = Live Toggle
    TimecodeMs pre_roll_ms = 4000;
    TimecodeMs post_roll_ms = 6000;
    int sort_order = 0;
};

struct PendingLiveClip {
    std::string button_id;
    std::string category_id;
    std::string group_name;
    std::string event_code;
    std::string label;
    std::string color_hex;
    TimecodeMs start_ms = 0;
};

struct TriggerClipResult {
    bool completed = false;
    bool opened_pending = false;
    std::string button_id;
    std::string category_id;
    std::string group_name;
    std::string event_code;
    std::string label;
    std::string color_hex;
    TimecodeMs in_ms = 0;
    TimecodeMs out_ms = 0;
};

class CodingBoardModel {
public:
    static constexpr int kMinColumns = 1;
    static constexpr int kMaxColumns = 8;
    static constexpr TimecodeMs kMinLiveToggleDurationMs = 1000;
    static constexpr TimecodeMs kMinAutoClipDurationMs = 250;

    CodingBoardModel();

    // Board metadata accessors.
    const std::string& boardId() const noexcept { return board_id_; }
    void setBoardId(std::string id) { board_id_ = std::move(id); }

    const std::string& templateId() const noexcept { return template_id_; }
    void setTemplateId(std::string id) { template_id_ = std::move(id); }

    const std::string& name() const noexcept { return name_; }
    void setName(std::string name) { name_ = std::move(name); }

    const std::string& description() const noexcept { return description_; }
    void setDescription(std::string desc) { description_ = std::move(desc); }

    int columns() const noexcept { return columns_; }
    void setColumns(int columns);

    const std::vector<std::string>& phaseSortOrder() const noexcept { return phase_sort_order_; }
    void setPhaseSortOrder(std::vector<std::string> order);

    TimecodeMs defaultPreRollMs() const noexcept { return default_pre_roll_ms_; }
    TimecodeMs defaultPostRollMs() const noexcept { return default_post_roll_ms_; }
    void setDefaultRollMs(TimecodeMs pre_roll_ms, TimecodeMs post_roll_ms);

    const std::vector<TagButton>& buttons() const noexcept { return buttons_; }

    // Button CRUD & conflict detection.
    Result<std::string> addButton(TagButton button);
    Result<void> updateButton(const TagButton& button);
    Result<void> removeButton(const std::string& button_id);
    Result<void> reorderButton(const std::string& button_id, int new_index);

    std::optional<TagButton> findButtonById(const std::string& button_id) const;
    std::optional<TagButton> findButtonByHotkey(const std::string& hotkey) const;
    std::optional<TagButton> findHotkeyConflict(
        const std::string& hotkey,
        const std::string& ignore_button_id = ""
    ) const;

    // Dual tagging mode (Auto Pre/Post-Roll vs Live Toggle).
    void setGlobalLiveToggleMode(bool enabled) noexcept { global_live_toggle_mode_ = enabled; }
    bool isGlobalLiveToggleMode() const noexcept { return global_live_toggle_mode_; }

    Result<TriggerClipResult> triggerButton(
        const std::string& button_id,
        TimecodeMs playhead_ms,
        TimecodeMs media_duration_ms
    );

    bool hasPendingClip(const std::string& button_id) const;
    std::optional<PendingLiveClip> pendingClip(const std::string& button_id) const;
    const std::map<std::string, PendingLiveClip>& pendingClips() const noexcept {
        return pending_clips_;
    }
    void cancelPendingClip(const std::string& button_id);
    void cancelAllPendingClips();

    // Serialization & SQLite persistence.
    CodingBoardData toBoardData(bool is_active = true) const;
    void fromBoardData(const CodingBoardData& data);

    Result<void> saveToDatabase(ProjectDatabase& db, bool set_active = true) const;
    Result<bool> loadFromDatabase(const ProjectDatabase& db);
    Result<void> loadTemplateFromFile(const std::filesystem::path& template_path);
    Result<void> loadBuiltInTemplate(
        const std::filesystem::path& templates_dir,
        const std::string& template_filename
    );

    static std::string normalizeHotkey(const std::string& hotkey);
    static std::vector<std::string> defaultPhaseSortOrder();

private:
    void normalizeSortOrders();
    std::string generateButtonId() const;

    std::string board_id_ = "board_default";
    std::string template_id_;
    std::string name_ = "Default Tactical Board";
    std::string description_;
    int columns_ = 4;
    TimecodeMs default_pre_roll_ms_ = 4000;
    TimecodeMs default_post_roll_ms_ = 6000;
    std::vector<std::string> phase_sort_order_;
    std::vector<TagButton> buttons_;

    bool global_live_toggle_mode_ = false;
    std::map<std::string, PendingLiveClip> pending_clips_;
};

} // namespace replaylark
