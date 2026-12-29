#pragma once

#include "core/LocalizationManager.hpp"
#include "core/Types.hpp"
#include "data/ProjectDatabase.hpp"
#include "tagging/ClipManager.hpp"
#include "tagging/CodingBoardModel.hpp"
#include "tagging/HotkeyRouter.hpp"
#include "ui/ThemeManager.hpp"

#include <filesystem>
#include <functional>
#include <string>

namespace replaylark {

struct CodingBoardPanelCallbacks {
    std::function<void(const std::string& message, bool show_undo)> on_toast;
    std::function<void()> on_board_changed;
};

class CodingBoardPanel {
public:
    CodingBoardPanel() = default;

    // Renders the full Coding Board inside the active ImGui child window.
    void render(
        CodingBoardModel& board,
        ClipManager* clip_manager,
        ProjectDatabase* db,
        const HotkeyRouter& hotkey_router,
        const ThemeManager& theme,
        const LocalizationManager& i18n,
        const std::filesystem::path& templates_dir,
        bool has_video,
        TimecodeMs playhead_ms,
        TimecodeMs media_duration_ms,
        const CodingBoardPanelCallbacks& callbacks
    );

    // Triggers a button by id (used by both mouse click and HotkeyRouter).
    bool triggerButton(
        CodingBoardModel& board,
        ClipManager* clip_manager,
        const std::string& button_id,
        TimecodeMs playhead_ms,
        TimecodeMs media_duration_ms,
        const LocalizationManager& i18n,
        const CodingBoardPanelCallbacks& callbacks
    );

    bool isEditingBoard() const noexcept { return edit_mode_; }
    void setEditingBoard(bool editing) noexcept { edit_mode_ = editing; }

    static std::string formatClockTimecode(TimecodeMs ms);

private:
    void renderTopBar(
        CodingBoardModel& board,
        ProjectDatabase* db,
        const ThemeManager& theme,
        const LocalizationManager& i18n,
        const std::filesystem::path& templates_dir,
        const CodingBoardPanelCallbacks& callbacks
    );

    void renderTaggingGrid(
        CodingBoardModel& board,
        ClipManager* clip_manager,
        const HotkeyRouter& hotkey_router,
        const ThemeManager& theme,
        const LocalizationManager& i18n,
        bool has_video,
        TimecodeMs playhead_ms,
        TimecodeMs media_duration_ms,
        const CodingBoardPanelCallbacks& callbacks
    );

    void renderBoardEditor(
        CodingBoardModel& board,
        ProjectDatabase* db,
        const HotkeyRouter& hotkey_router,
        const ThemeManager& theme,
        const LocalizationManager& i18n,
        const std::filesystem::path& templates_dir,
        const CodingBoardPanelCallbacks& callbacks
    );

    bool edit_mode_ = false;
    int selected_template_idx_ = 0; // 0 = Pro_Tactical, 1 = Simple_Youth, 2 = Custom
    std::string editing_button_id_;
};

} // namespace replaylark
