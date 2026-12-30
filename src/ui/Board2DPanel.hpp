#pragma once

#include "board2d/BoardAnimator.hpp"
#include "board2d/BoardDocument.hpp"
#include "core/CommandStack.hpp"
#include "core/LocalizationManager.hpp"
#include "core/Types.hpp"
#include "data/ProjectDatabase.hpp"
#include "ui/ThemeManager.hpp"

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace replaylark {

enum class Board2DTool : int {
    Select = 0,
    AddPlayer = 1,
    PassArrow = 2,
    RunArrowDashed = 3,
    SpaceZone = 4,
    FormationLine = 5,
    TextNote = 6
};

enum class PendingBoardAction : int {
    None = 0,
    CreateNew = 1,
    DuplicateActive = 2,
    DeleteActive = 3,
    SelectIndex = 4
};

struct Board2DPanelCallbacks {
    std::function<void(const board2d::BoardDocument&)> on_insert_into_timeline;
    std::function<void(const board2d::BoardDocument&)> on_export_mp4;
    std::function<void(const board2d::BoardDocument&, size_t)> on_export_png;
    std::function<void(const std::string&)> on_toast;
    std::function<void(const std::string&)> on_delete_document;
};

class Board2DPanel {
public:
    Board2DPanel() = default;

    void resetSelection() noexcept;
    void stopPlayback() noexcept;
    void syncActiveBoardState(std::vector<board2d::BoardDocument>& documents);
    void queueBoardAction(PendingBoardAction action, size_t select_index = 0) noexcept;
    bool applyPendingAction(
        std::vector<board2d::BoardDocument>& documents,
        ProjectDatabase* db,
        const LocalizationManager* i18n,
        const Board2DPanelCallbacks& cb
    );

    size_t activeDocIndex() const noexcept { return active_doc_index_; }
    size_t activeStepIndex() const noexcept { return active_step_index_; }
    bool isPlaying() const noexcept { return is_playing_; }
    TimecodeMs playheadMs() const noexcept { return playhead_ms_; }

    // Renders the complete 4-zone Workspace 3 UI inside the active ImGui window.
    void render(
        std::vector<board2d::BoardDocument>& documents,
        CommandStack& command_stack,
        ProjectDatabase* db,
        const ThemeManager& theme,
        const LocalizationManager& i18n,
        float w,
        float h,
        const Board2DPanelCallbacks& cb
    );

private:
    void renderLeftSquadPanel(
        std::vector<board2d::BoardDocument>& documents,
        board2d::BoardDocument& doc,
        CommandStack& command_stack,
        ProjectDatabase* db,
        const ThemeManager& theme,
        const LocalizationManager& i18n,
        const Board2DPanelCallbacks& cb
    );

    void renderCenterPitchCanvas(
        std::vector<board2d::BoardDocument>& documents,
        board2d::BoardDocument& doc,
        CommandStack& command_stack,
        ProjectDatabase* db,
        const ThemeManager& theme,
        const LocalizationManager& i18n
    );

    void renderRightStepInspector(
        std::vector<board2d::BoardDocument>& documents,
        board2d::BoardDocument& doc,
        CommandStack& command_stack,
        ProjectDatabase* db,
        const ThemeManager& theme,
        const LocalizationManager& i18n,
        const Board2DPanelCallbacks& cb
    );

    void renderBottomKeyframeStrip(
        std::vector<board2d::BoardDocument>& documents,
        board2d::BoardDocument& doc,
        CommandStack& command_stack,
        ProjectDatabase* db,
        const ThemeManager& theme,
        const LocalizationManager& i18n,
        const Board2DPanelCallbacks& cb
    );

    static void drawPitchVectorImGui(
        ImDrawList* dl,
        const board2d::BoardPitchRect& rect,
        board2d::PitchMode mode,
        const ThemePalette& pal,
        bool is_mini_preview = false
    );

    static void drawFrameStateImGui(
        ImDrawList* dl,
        const board2d::BoardPitchRect& rect,
        const board2d::BoardFrameState& state,
        const ThemePalette& pal,
        const std::string& selected_token_id,
        const std::string& selected_ann_id,
        bool ball_selected,
        bool is_mini_preview = false
    );

    static std::string colorFloat3ToHex(const float rgb[3]);
    static void hexToColorFloat3(const std::string& hex, float out_rgb[3]) noexcept;

    size_t active_doc_index_ = 0;
    size_t active_step_index_ = 0;
    PendingBoardAction pending_action_ = PendingBoardAction::None;
    size_t pending_select_index_ = 0;
    board2d::TeamSide formation_target_team_ = board2d::TeamSide::Home;
    Board2DTool active_tool_ = Board2DTool::Select;

    // Selection state
    std::string selected_token_id_;
    std::string selected_ann_id_;
    bool ball_selected_ = false;

    // Playback state
    bool is_playing_ = false;
    TimecodeMs playhead_ms_ = 0;

    // Interactive drag state (with before-snapshot for CommandStack undo/redo)
    enum class DragMode : int {
        None = 0,
        MoveToken = 1,
        MoveBall = 2,
        MoveTokenCurve = 3,
        MoveBallCurve = 4,
        DrawAnnotation = 5
    };
    DragMode drag_mode_ = DragMode::None;
    std::string drag_target_id_;
    board2d::BoardDocument drag_before_snapshot_;
    Vec2 draw_start_m_{};
    Vec2 draw_current_m_{};

    // Inspector text buffers (synced on selection/step change)
    std::string synced_doc_id_;
    size_t synced_step_idx_ = static_cast<size_t>(-1);
    std::string synced_token_id_;
    std::string synced_ann_id_;
    char doc_name_buf_[128] = {};
    char caption_buf_[512] = {};
    char token_num_buf_[16] = {};
    char token_label_buf_[64] = {};
    char ann_text_buf_[128] = {};
};

} // namespace replaylark
