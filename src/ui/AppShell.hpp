#pragma once

#include "board2d/BoardDocument.hpp"
#include "board2d/BoardExporter.hpp"
#include "core/CommandStack.hpp"
#include "core/HardwareCapabilities.hpp"
#include "core/LocalizationManager.hpp"
#include "core/MatchMomentScanner.hpp"
#include "core/PortablePaths.hpp"
#include "core/SettingsManager.hpp"
#include "core/ThreadPool.hpp"
#include "core/Types.hpp"
#include "data/ProjectDatabase.hpp"
#include "data/ProjectSession.hpp"
#include "data/StatePresetStore.hpp"
#include "render/DualScreenPresenter.hpp"
#include "render/GlContextManager.hpp"
#include "render/OffscreenRenderer.hpp"
#include "render/ShaderLibrary.hpp"
#include "tagging/ClipManager.hpp"
#include "tagging/CodingBoardModel.hpp"
#include "tagging/HotkeyRouter.hpp"
#include "timeline/SequenceModel.hpp"
#include "ui/Board2DPanel.hpp"
#include "ui/ClipListPanel.hpp"
#include "ui/CodingBoardPanel.hpp"
#include "ui/CommandPaletteModal.hpp"
#include "ui/DrawingToolbar.hpp"
#include "ui/GuidedTourOverlay.hpp"
#include "ui/HardwareStatusBar.hpp"
#include "ui/InspectorPanel.hpp"
#include "ui/LineupOverlayPanel.hpp"
#include "ui/PdfReportPanel.hpp"
#include "ui/RenderExportDialog.hpp"
#include "ui/StartScreenPanel.hpp"
#include "ui/StudioSettingsModal.hpp"
#include "ui/ThemeManager.hpp"
#include "ui/TimelinePanel.hpp"
#include "ui/ToastManager.hpp"
#include "ui/ViewportCanvas.hpp"
#include "telestration/SceneGraph.hpp"
#include "vision/ByteTracker.hpp"
#include "vision/HomographySolver.hpp"
#include "vision/OnnxDetectorTracker.hpp"
#include "vision/PitchAutoDetector.hpp"
#include "vision/PitchModel.hpp"
#include "vision/TrackKeyframeEditor.hpp"
#include "vision/TurfSegmentation.hpp"

#include <atomic>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>

namespace replaylark {

enum class WorkspaceTab : int {
    Tagging = 0,
    VideoEditor = 1,
    Board2D = 2,
    PdfReport = 3
};

class AppShell {
public:
    AppShell() = default;
    ~AppShell();

    AppShell(const AppShell&) = delete;
    AppShell& operator=(const AppShell&) = delete;

    Result<void> initialize(
        const PortablePaths& paths,
        const HardwareCapabilities& hw,
        SettingsManager& settings_mgr,
        LocalizationManager& i18n,
        bool hidden_headless = false
    );
    void shutdown() noexcept;

    // Interactive main loop (returns exit code).
    int runMainLoop();

    // Renders a single frame and returns true if zero OpenGL errors occurred.
    bool renderOneFrame();

    // Programmatic controls (used by --smoke-ui and shortcuts).
    void setActiveWorkspace(WorkspaceTab tab) noexcept { active_tab_ = tab; }
    WorkspaceTab activeWorkspace() const noexcept { return active_tab_; }

    void openSettingsModal() { settings_modal_.open(); }
    void openSettingsTab(int tab) {
        settings_modal_.setActiveTab(tab);
        settings_modal_.open();
    }
    void closeSettingsModal() { settings_modal_.close(); }
    void setLineupOverlayVisible(bool visible) { lineup_overlay_panel_.setVisible(visible); }

    ThemeManager& theme() noexcept { return theme_; }
    GlContextManager& glContext() noexcept { return gl_ctx_; }
    const ViewportCanvas& viewport() const noexcept { return viewport_; }
    telestration::SceneGraph& editorSceneGraph() noexcept { return editor_scene_graph_; }
    timeline::SequenceModel& editorSequence() noexcept { return editor_sequence_; }
    TimelinePanel& timelinePanel() noexcept { return timeline_panel_; }
    RenderExportDialog& renderExportDialog() noexcept { return render_export_dialog_; }
    bool toggleDualScreenPresenter();
    void closeDualScreenPresenter() noexcept;
    bool isDualScreenActive() const noexcept { return dual_screen_presenter_.isOpen(); }
    void setEditorDrawMode(telestration::DrawMode mode) noexcept {
        editor_scene_graph_.scene().mode = mode;
        draw_mode_idx_ = static_cast<int>(mode);
    }
    void setEditorTurfKeying(bool enabled) noexcept {
        editor_scene_graph_.scene().turf_key_enabled = enabled;
    }
    void selectEditorObject(const std::string& id) { selected_editor_obj_id_ = id; }

    void openVideoFile(const std::filesystem::path& path);
    void promptOpenVideoDialog();
    Result<void> openExistingProjectDir(const std::filesystem::path& project_dir);
    void launchInteractiveDemo();
    void closeProject();

private:
    static void onFilesDropped(GLFWwindow* window, int path_count, const char** paths);

    void renderTopBar(float width);
    void renderWorkspaceTagging(float x, float y, float w, float h);
    void renderWorkspaceEditor(float x, float y, float w, float h);
    void renderEditorViewportModeHeader(float avail_w);
    void renderWorkspaceBoard2D(float x, float y, float w, float h);
    void renderWorkspaceReport(float x, float y, float w, float h);
    std::vector<CommandPaletteItem> buildCommandPaletteItems();
    void handleTaggingHotkeys();
    void showToast(const std::string& message, bool show_undo = false);
    void showToast(const std::string& message, ToastKind kind, bool show_undo = false);
    void renderToastOverlay(float viewport_w, float viewport_h);
    void renderAboutModal();
    void renderNewProjectModal();
    void renderRelinkVideoModal();
    void saveActiveProjectAndSettings();
    void executeUndoWithToast();
    void executeRedoWithToast();
    void appendSingleClipToEditorSequence(const TaggedClip& clip);
    void presentDualScreenFrame();
    void pollAsyncProjectCreation();
    void promptOpenProjectDialog();
    void promptImportSportscodeXml();
    void promptExportInterchange(bool is_xml, bool selected_only);
    void createEditorObjectCommand(
        telestration::GraphicObjectType type,
        Vec2 start_px,
        Vec2 end_px
    );
    void createEditorPolyObjectCommand(
        telestration::GraphicObjectType type,
        const std::vector<Vec2>& points_px
    );
    void commitEditorObjectEditCommand(
        const std::string& obj_id,
        const nlohmann::json& before_json,
        const nlohmann::json& after_json
    );
    void deleteEditorObjectCommand(const std::string& obj_id);
    void duplicateEditorObjectCommand(const std::string& obj_id);
    void recomputeEditorHomography();
    void autoDetectEditorPitch();
    void autoSampleEditorTurf();
    void persistEditorScene();
    void switchEditorPitchBlueprint(const std::string& blueprint_id);
    void refreshAiVisionConfig();
    void startSinglePlayerTrackAsync(const std::string& obj_id);
    void cancelSinglePlayerTrack();
    void pollAsyncSinglePlayerTrack();
    void startAutoTrackAllPlayersAsync();
    void cancelAutoTrackAllPlayers();
    void pollAsyncAiTracking();
    void attachToolToDetectedPlayer(const vision::TrackedObject& det);
    void unloadAiModels();
    render::OffscreenRenderContext buildOffscreenRenderContext() const;
    void appendClipsToEditorSequence();
    void updateViewportForTimelinePlayhead(TimecodeMs tl_ms);
    void markTourStepCompleted(int step_index);
    void handleTourShowMe(int step_index);
    void startAutoSuggestScanAsync();
    void cancelAutoSuggestScan();
    void pollAutoSuggestScan();
    void acceptSuggestedMoment(const std::string& suggestion_id);
    void skipSuggestedMoment(const std::string& suggestion_id);
    void acceptAllHighConfSuggestions();

    const PortablePaths* paths_ = nullptr;
    const HardwareCapabilities* hw_ = nullptr;
    SettingsManager* settings_mgr_ = nullptr;
    LocalizationManager* i18n_ = nullptr;

    GlContextManager gl_ctx_;
    ShaderLibrary shader_lib_;
    ViewportCanvas viewport_;
    ThemeManager theme_;
    HardwareStatusBar status_bar_;
    StudioSettingsModal settings_modal_;
    CommandPaletteModal command_palette_;
    StartScreenPanel start_screen_panel_;
    GuidedTourOverlay guided_tour_;
    TourTargetRegistry tour_targets_;
    bool start_screen_active_ = false;
    size_t tour_baseline_clip_count_ = 0;

    ProjectDatabase project_db_;
    CommandStack command_stack_;
    CodingBoardModel coding_board_;
    HotkeyRouter hotkey_router_;
    std::unique_ptr<ClipManager> clip_manager_;
    CodingBoardPanel coding_board_panel_;
    ClipListPanel clip_list_panel_;
    LineupOverlayPanel lineup_overlay_panel_;

    StatePresetStore state_store_;

    bool imgui_initialized_ = false;
    bool request_exit_ = false;
    bool dual_screen_active_ = false;

    WorkspaceTab active_tab_ = WorkspaceTab::Tagging;

    // Workspace 1 state
    bool show_coding_panel_ = true;
    bool show_clip_panel_ = true;
    std::filesystem::path opened_video_path_;
    std::filesystem::path active_project_dir_;
    std::string active_project_media_id_;

    // New Match Project modal + async PacketIndex creation
    bool new_project_modal_open_ = false;
    bool new_project_popup_req_ = false;
    char np_title_buf_[128] = "";
    char np_home_buf_[64] = "";
    char np_away_buf_[64] = "";
    char np_date_buf_[32] = "2026-01-01";
    std::filesystem::path np_video_path_;
    int np_board_idx_ = 0; // 0 = Pro_Tactical.json, 1 = Simple_Youth.json
    std::string np_error_msg_;
    bool np_creating_async_ = false;
    std::future<Result<std::filesystem::path>> np_create_future_;

    // Missing-Media Relink modal
    bool relink_modal_open_ = false;
    bool relink_popup_req_ = false;
    std::filesystem::path relink_missing_path_;

    // About / Help modal
    bool about_modal_open_ = false;
    bool about_popup_req_ = false;

    // Non-blocking bottom-right stacked Toast notification manager
    ToastManager toast_manager_;

    // Workspace 2 state (Telestration, Pitch Calibration, & 0-VRAM Tracking)
    int draw_mode_idx_ = 1; // 0 = Static, 1 = Hybrid 3D, 2 = Dynamic 3D
    DrawingTool active_tool_ = DrawingTool::Select;
    DrawingToolbar drawing_toolbar_;
    InspectorPanel inspector_panel_;
    telestration::SceneGraph editor_scene_graph_;
    std::string selected_editor_obj_id_;
    int next_editor_obj_counter_ = 1;

    vision::PitchModel editor_pitch_model_;
    vision::PitchAutoDetector pitch_auto_detector_;
    bool is_calibrating_pitch_ = false;
    std::vector<vision::PointCorrespondence> calib_points_;
    bool has_editor_homography_ = false;
    Mat3x3 editor_H_img_to_pitch_ = Mat3x3::identity();
    Mat3x3 editor_H_pitch_to_img_ = Mat3x3::identity();
    std::map<std::string, vision::TrackKeyframeEditor> entity_tracks_;
    PlayerTrackingUiState tracking_ui_state_;
    vision::OnnxDetectorTracker onnx_tracker_;
    std::unique_ptr<ThreadPool> ai_thread_pool_;
    struct SinglePlayerTrackResult {
        std::string object_id;
        std::string entity_id;
        vision::TrackedEntityTrack track;
        bool canceled = false;
    };
    std::stop_source single_track_stop_source_;
    std::future<Result<SinglePlayerTrackResult>> single_track_future_;
    bool is_correcting_position_ = false;
    std::string correcting_obj_id_;
    std::stop_source ai_track_stop_source_;
    std::future<Result<vision::MultiTrackClipResult>> ai_track_future_;
    std::mutex ai_progress_mutex_;
    float ai_progress_shared_ = 0.0f;
    std::string ai_status_shared_;
    std::map<int64_t, std::vector<vision::TrackedObject>> ai_detected_per_frame_;
    timeline::SequenceModel editor_sequence_;
    TimelinePanel timeline_panel_;
    RenderExportDialog render_export_dialog_;
    render::DualScreenPresenter dual_screen_presenter_;
    float timeline_height_ = TimelinePanel::kDefaultHeightPx;
    bool track0_is_auto_full_placeholder_ = false;

    // Auto-Suggest Moments streaming background scanner
    std::atomic<bool> suggest_cancel_flag_{false};
    std::future<Result<MatchScanResult>> suggest_future_;
    std::mutex suggest_progress_mutex_;
    float suggest_progress_shared_ = 0.0f;
    std::string suggest_stage_shared_;
    bool is_scanning_suggestions_ = false;
    MatchScanResult match_scan_result_;

    // Workspace 3 state (2D Animated Tactical Board)
    std::vector<board2d::BoardDocument> board2d_documents_;
    Board2DPanel board2d_panel_;
    std::vector<uint8_t> board2d_preview_rgba_;
    GlTexture board2d_presenter_tex_;

    // Workspace 4 state (Auto PDF Tactical Report Studio)
    PdfReportPanel pdf_report_panel_;
    WorkspaceTab last_rendered_tab_ = WorkspaceTab::Tagging;
};

} // namespace replaylark
