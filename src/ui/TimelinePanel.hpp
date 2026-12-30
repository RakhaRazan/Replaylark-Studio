#pragma once

#include "core/CommandStack.hpp"
#include "core/LocalizationManager.hpp"
#include "core/MatchMomentScanner.hpp"
#include "core/Types.hpp"
#include "data/ProjectDatabase.hpp"
#include "media/VoiceOverRecorder.hpp"
#include "telestration/SceneGraph.hpp"
#include "timeline/SequenceModel.hpp"
#include "ui/ThemeManager.hpp"

#include <filesystem>
#include <functional>
#include <string>

namespace replaylark {

struct TimelinePanelCallbacks {
    std::function<void(TimecodeMs)> on_playhead_changed;
    std::function<void()> on_open_render_dialog;
    std::function<void(const std::string& strip_id)> on_export_single_clip;
    std::function<void(const std::string& message)> on_toast;
    std::function<void(const std::string& strip_id)> on_strip_selected;
    std::function<void()> on_add_full_video;
    std::function<void()> on_go_to_tagging;
    std::function<void(const std::string& obj_id)> on_graphic_selected;
    std::function<void(const std::string& obj_id)> on_graphic_deleted;
    std::function<void()> on_scene_modified;
    std::function<void()> on_timeline_cleared_by_user;
};

// Interactive Multi-Track NLE Timeline UI for Workspace 2 (default 210 px height).
// Strictly pulls all UI colors from ThemePalette (Anti-Theme-Leak Rule).
class TimelinePanel {
public:
    static constexpr float kDefaultHeightPx = 210.0f;

    TimelinePanel() = default;
    ~TimelinePanel() noexcept { shutdown(); }

    TimelinePanel(const TimelinePanel&) = delete;
    TimelinePanel& operator=(const TimelinePanel&) = delete;

    void shutdown() noexcept {
        if (vo_recorder_.isRecording()) {
            (void)vo_recorder_.stopRecording();
        }
        tc_modal_open_ = false;
    }

    void render(
        timeline::SequenceModel& sequence,
        CommandStack& command_stack,
        ProjectDatabase* project_db,
        const std::filesystem::path& project_dir,
        const ThemeManager& theme,
        const LocalizationManager& i18n,
        const TimelinePanelCallbacks& callbacks,
        bool handle_shortcuts = true,
        telestration::SceneGraph* scene_graph = nullptr,
        std::string* selected_graphic_id = nullptr,
        bool has_video = false,
        const MatchScanResult* scan_result = nullptr,
        TimecodeMs loaded_video_duration_ms = 0
    );

    void requestFitToWindow() noexcept { pending_fit_to_window_ = true; }

    TimecodeMs playheadMs() const noexcept { return playhead_ms_; }
    void setPlayheadMs(TimecodeMs ms) noexcept { playhead_ms_ = ms < 0 ? 0 : ms; }
    bool isScrubbing() const noexcept { return drag_mode_ == DragMode::ScrubPlayhead; }

    const std::string& selectedStripId() const noexcept { return selected_strip_id_; }
    void setSelectedStripId(const std::string& id) { selected_strip_id_ = id; }

    bool isRecordingVoiceOver() const noexcept { return vo_recorder_.isRecording(); }

    void openTitleCardModal() noexcept {
        tc_modal_open_ = true;
        tc_popup_req_ = true;
    }
    void closeTitleCardModal() noexcept { tc_modal_open_ = false; }
    bool isTitleCardModalOpen() const noexcept { return tc_modal_open_; }

private:
    enum class DragMode : int {
        None = 0,
        ScrubPlayhead = 1,
        MoveStrip = 2,
        TrimLeft = 3,
        TrimRight = 4,
        MoveGraphic = 5,
        TrimGraphicRight = 6
    };

    void renderActionBar(
        timeline::SequenceModel& sequence,
        CommandStack& command_stack,
        ProjectDatabase* project_db,
        const std::filesystem::path& project_dir,
        const ThemeManager& theme,
        const LocalizationManager& i18n,
        const TimelinePanelCallbacks& callbacks,
        TimecodeMs loaded_video_duration_ms
    );

    void renderTitleCardModal(
        timeline::SequenceModel& sequence,
        CommandStack& command_stack,
        ProjectDatabase* project_db,
        const ThemeManager& theme,
        const LocalizationManager& i18n,
        const TimelinePanelCallbacks& callbacks
    );

    static std::filesystem::path showFilePickerDialog(const wchar_t* filter, const wchar_t* title);
    static std::string formatTimecodeShort(TimecodeMs ms);

    TimecodeMs playhead_ms_ = 0;
    float pixels_per_sec_ = 48.0f;
    float scroll_x_px_ = 0.0f;

    std::string selected_strip_id_;
    std::string context_strip_id_;
    std::string context_graphic_id_;
    int context_track_index_ = timeline::kTrackVideo;
    float last_track_area_w_ = 640.0f;
    bool pending_fit_to_window_ = false;
    bool is_dragging_hscroll_ = false;
    float hscroll_drag_offset_x_ = 0.0f;

    // Quick stop-frame duration selector: 0 = 0.5s, 1 = 1.0s, 2 = 2.0s, 3 = Custom
    int stop_frame_preset_idx_ = 0;
    float custom_stop_frame_sec_ = 1.5f;

    // Drag interaction state
    DragMode drag_mode_ = DragMode::None;
    std::string drag_strip_id_;
    std::string drag_graphic_id_;
    TimecodeMs drag_origin_start_ms_ = 0;
    TimecodeMs drag_origin_duration_ms_ = 0;
    float drag_mouse_origin_x_ = 0.0f;

    // WASAPI Voice-Over Recorder state
    media::VoiceOverRecorder vo_recorder_;
    TimecodeMs vo_start_timeline_ms_ = 0;

    // Inline Title Card Modal state
    bool tc_modal_open_ = false;
    bool tc_popup_req_ = false;
    char tc_title_buf_[128] = "Match Highlights";
    char tc_subtitle_buf_[128] = "2026-12-29";
    float tc_duration_sec_ = 3.5f;
    int tc_bg_preset_idx_ = 0; // 0 = Indigo, 1 = Dark, 2 = Light, 3 = Custom
    float tc_custom_rgb_[3] = {0.20f, 0.11f, 0.54f};
    bool tc_drop_shadow_ = true;
    std::filesystem::path tc_logo_path_;
    std::string tc_error_msg_;
};

} // namespace replaylark
