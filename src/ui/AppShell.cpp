#include "ui/AppShell.hpp"
#include "ui/IconsLucide.hpp"
#include "ui/QuickStartModal.hpp"
#include "core/DemoAssetGenerator.hpp"
#include "timeline/TimeRemapper.hpp"
#include "timeline/TimelineOperations.hpp"
#include "core/Logger.hpp"
#include "data/CodingBoardSerializer.hpp"
#include "data/XmlInterchange.hpp"
#include "telestration/objects/ArrowPathObject.hpp"
#include "telestration/objects/ConnectedLineObject.hpp"
#include "telestration/objects/OffsideLineObject.hpp"
#include "telestration/objects/PlayerRingObject.hpp"
#include "telestration/objects/RulerMeasureObject.hpp"
#include "telestration/objects/SpotlightObject.hpp"
#include "telestration/objects/TextCalloutObject.hpp"
#include "telestration/objects/ZonePolygonObject.hpp"
#include "vision/ClassicalTracker.hpp"

#include <opencv2/imgproc.hpp>

#include <windows.h>
#include <commdlg.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace replaylark {

namespace {

void pushAccentButton(const ThemePalette& pal) {
    ImGui::PushStyleColor(ImGuiCol_Button, pal.accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.accent_hover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.accent_active);
    ImGui::PushStyleColor(ImGuiCol_Text, pal.accent_text);
}

void popAccentButton() {
    ImGui::PopStyleColor(4);
}

QuickStartModal g_quick_start_modal;
bool g_hide_quick_start_pref = false;
std::array<bool, 4> g_workspace_hint_dismissed = {false, false, false, false};
bool g_timeline_manually_cleared = false;
TimecodeMs g_last_synced_vp_ms = -1;

bool sequenceHasTrack0Video(const timeline::SequenceModel& seq) noexcept {
    for (const auto& s : seq.strips()) {
        if (s.type == timeline::StripType::Video && s.track_index == timeline::kTrackVideo) {
            return true;
        }
    }
    return false;
}

void ensureFullVideoOnTrack0(
    timeline::SequenceModel& seq,
    telestration::SceneGraph& scene_graph,
    TimelinePanel& tl_panel,
    const ViewportCanvas& vp,
    const std::string& media_id,
    ProjectDatabase* db,
    bool force_add
) {
    if (!vp.hasVideo()) {
        return;
    }
    if (sequenceHasTrack0Video(seq)) {
        return;
    }
    if (!force_add && g_timeline_manually_cleared) {
        return;
    }
    if (scene_graph.scene().id.empty()) {
        scene_graph.scene().id = "editor_scene_default";
    }
    const TimecodeMs dur_ms = std::max<TimecodeMs>(1000, vp.durationMs());
    timeline::TimelineStrip strip;
    strip.id = seq.generateUniqueStripId("vid");
    strip.sequence_id = seq.metadata().id;
    strip.type = timeline::StripType::Video;
    strip.track_index = timeline::kTrackVideo;
    strip.timeline_start_ms = 0;
    strip.media_id = media_id;
    strip.media_duration_ms = dur_ms;
    strip.source_in_ms = 0;
    strip.source_out_ms = dur_ms;
    strip.drawing_scene_id = scene_graph.scene().id;
    strip.timeline_duration_ms = dur_ms;
    const std::string new_id = strip.id;
    seq.addStrip(std::move(strip));
    tl_panel.setSelectedStripId(new_id);
    if (db != nullptr && db->isOpen()) {
        (void)seq.saveToDatabase(*db);
    }
    g_timeline_manually_cleared = false;
}

TimecodeMs mapSourceMsToTimeline(const timeline::SequenceModel& seq, TimecodeMs src_ms) noexcept {
    for (const auto& s : seq.strips()) {
        if (s.type != timeline::StripType::Video) {
            continue;
        }
        if (src_ms >= s.source_in_ms && src_ms <= s.source_out_ms) {
            TimecodeMs extra_hold = 0;
            for (const auto& sf : s.stop_frames) {
                if (sf.anchor_src_ms < src_ms) {
                    extra_hold += sf.hold_duration_ms;
                }
            }
            return s.timeline_start_ms + (src_ms - s.source_in_ms) + extra_hold;
        }
    }
    return std::max<TimecodeMs>(0, src_ms);
}

std::string localizedObjectTypeName(telestration::GraphicObjectType t, const LocalizationManager& i18n) {
    switch (t) {
        case telestration::GraphicObjectType::PlayerRing:    return i18n.tr("toolbar.tool_player_ring");
        case telestration::GraphicObjectType::Spotlight:     return i18n.tr("toolbar.tool_spotlight");
        case telestration::GraphicObjectType::ArrowPath:     return i18n.tr("toolbar.tool_arrow_path");
        case telestration::GraphicObjectType::ZonePolygon:   return i18n.tr("toolbar.tool_zone_polygon");
        case telestration::GraphicObjectType::RulerMeasure:  return i18n.tr("toolbar.tool_ruler_measure");
        case telestration::GraphicObjectType::OffsideLine:   return i18n.tr("toolbar.tool_offside_line");
        case telestration::GraphicObjectType::ConnectedLine: return i18n.tr("toolbar.tool_connected_line");
        case telestration::GraphicObjectType::TextCallout:   return i18n.tr("toolbar.tool_text_callout");
    }
    return telestration::objectTypeToString(t);
}

// Compact, subtle, dismissible 1-line workflow hint bar at top of each workspace.
void renderWorkspaceHintBanner(
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    size_t tab_index,
    const char* hint_key
) {
    if (tab_index >= g_workspace_hint_dismissed.size() || g_workspace_hint_dismissed[tab_index]) {
        return;
    }
    const ThemePalette& pal = theme.palette();
    const UiMetrics& m = theme.metrics();
    const float bar_h = std::max(
        std::round(32.0f * theme.dpiScale()),
        std::ceil(ImGui::GetFrameHeight() + 12.0f)
    );

    ImGui::PushID(static_cast<int>(900 + tab_index));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_card);
    ImGui::PushStyleColor(ImGuiCol_Border, pal.border);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(std::max(12.0f, m.sp_12), 6.0f));
    if (ImGui::BeginChild(
            "##WorkspaceHintBar",
            ImVec2(-1.0f, bar_h),
            ImGuiChildFlags_Border,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 wpos = ImGui::GetWindowPos();
        const float badge_px = theme.fontCaption()->FontSize;
        const std::string tip_lbl = i18n.tr("hints.badge_tip");
        const ImVec2 tsz = theme.fontCaption()->CalcTextSizeA(badge_px, FLT_MAX, 0.0f, tip_lbl.c_str());
        const float pill_w = tsz.x + 14.0f;
        const float pill_h = 18.0f;
        const float pill_x = wpos.x + m.sp_12;
        const float pill_y = wpos.y + (bar_h - pill_h) * 0.5f;
        const ImVec4 pill_bg(pal.accent.x, pal.accent.y, pal.accent.z, 0.16f);
        dl->AddRectFilled(
            ImVec2(pill_x, pill_y),
            ImVec2(pill_x + pill_w, pill_y + pill_h),
            ThemePalette::toU32(pill_bg),
            9.0f
        );
        dl->AddText(
            theme.fontCaption(),
            badge_px,
            ImVec2(pill_x + 7.0f, pill_y + (pill_h - tsz.y) * 0.5f),
            ThemePalette::toU32(pal.accent),
            tip_lbl.c_str()
        );

        const float text_x = m.sp_12 + pill_w + m.sp_8;
        const float close_sz = 20.0f;
        const float right_x = ImGui::GetWindowContentRegionMax().x - close_sz;
        const std::string hint_text = i18n.tr(hint_key);

        ImGui::PushFont(theme.fontCaption());
        const float ty = (bar_h - ImGui::GetTextLineHeight()) * 0.5f;
        ImGui::SetCursorPos(ImVec2(text_x, ty));
        const ImVec2 t_screen = ImGui::GetCursorScreenPos();
        dl->PushClipRect(t_screen, ImVec2(wpos.x + right_x - 6.0f, wpos.y + bar_h), true);
        ImGui::TextColored(pal.text_secondary, "%s", hint_text.c_str());
        dl->PopClipRect();
        ImGui::PopFont();

        ImGui::SetCursorPos(ImVec2(right_x, (bar_h - close_sz) * 0.5f));
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.bg_control_hover);
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        if (Ui::IconButton((std::string(icons::kX) + "##DismissHint").c_str(), theme, close_sz)) {
            g_workspace_hint_dismissed[tab_index] = true;
        }
        ImGui::PopStyleColor(3);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("%s", i18n.tr("hints.dismiss_hint").c_str());
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
    ImGui::PopID();

    const float extra_gap = std::max(0.0f, m.sp_8 - ImGui::GetStyle().ItemSpacing.y);
    if (extra_gap > 0.0f) {
        ImGui::Dummy(ImVec2(0.0f, extra_gap));
    }
}

// RAII Win32 IFileSaveDialog helper with NTFS filename sanitization (Audit Gates A1 & A4).
std::filesystem::path showWin32SaveDialog(
    const wchar_t* filter_name,
    const wchar_t* filter_spec,
    const wchar_t* default_ext,
    const std::string& suggested_stem
) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IFileSaveDialog> dialog;
    HRESULT hr = ::CoCreateInstance(
        CLSID_FileSaveDialog,
        nullptr,
        CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&dialog)
    );
    if (FAILED(hr) || !dialog) {
        return {};
    }

    const COMDLG_FILTERSPEC spec = {filter_name, filter_spec};
    (void)dialog->SetFileTypes(1, &spec);
    (void)dialog->SetDefaultExtension(default_ext);

    const std::wstring safe_name = PortablePaths::sanitizeNtfsFilename(
        PortablePaths::utf8ToWide(suggested_stem)
    );
    if (!safe_name.empty()) {
        (void)dialog->SetFileName(safe_name.c_str());
    }

    hr = dialog->Show(nullptr);
    if (FAILED(hr)) {
        return {};
    }

    ComPtr<IShellItem> item;
    if (FAILED(dialog->GetResult(&item)) || !item) {
        return {};
    }

    PWSTR raw_path = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw_path)) || raw_path == nullptr) {
        return {};
    }
    std::filesystem::path result(raw_path);
    ::CoTaskMemFree(raw_path);
    return result;
}

} // namespace

AppShell::~AppShell() {
    shutdown();
}

Result<void> AppShell::initialize(
    const PortablePaths& paths,
    const HardwareCapabilities& hw,
    SettingsManager& settings_mgr,
    LocalizationManager& i18n,
    bool hidden_headless
) {
    paths_ = &paths;
    hw_ = &hw;
    settings_mgr_ = &settings_mgr;
    i18n_ = &i18n;

    const StudioSettings& s = settings_mgr.settings();

    auto gl_res = gl_ctx_.initialize(s.window, "Replaylark", hidden_headless);
    if (!gl_res.ok()) {
        return gl_res;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // Managed explicitly via SettingsManager
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigDebugHighlightIdConflicts = false;

    if (!ImGui_ImplGlfw_InitForOpenGL(gl_ctx_.window(), true)) {
        shutdown();
        return Result<void>::failure(ErrorCode::HardwareError, "ImGui_ImplGlfw_InitForOpenGL failed");
    }
    if (!ImGui_ImplOpenGL3_Init("#version 330 core")) {
        shutdown();
        return Result<void>::failure(ErrorCode::HardwareError, "ImGui_ImplOpenGL3_Init failed");
    }
    imgui_initialized_ = true;

    auto theme_res = theme_.initialize(
        paths.assetsDir(),
        gl_ctx_.dpiScale(),
        s.theme,
        s.accent,
        s.ui_language,
        static_cast<float>(s.ui_scale),
        UiDensity::Comfortable
    );
    if (!theme_res.ok()) {
        shutdown();
        return theme_res;
    }

    // Load Pro_Tactical.json coding board for Workspace 1 grid.
    const std::filesystem::path boards_dir =
        paths.assetsDir() / L"templates" / L"coding_boards";
    (void)coding_board_.loadBuiltInTemplate(boards_dir, "Pro_Tactical.json");
    coding_board_.setColumns(2);
    hotkey_router_.loadOverridesFromSettings(settings_mgr);
    clip_manager_ = std::make_unique<ClipManager>(project_db_, command_stack_);

    // Load Default_States.json merged with user_states.json for Workspace 2 inspector.
    (void)state_store_.initialize(
        paths.assetsDir() / L"templates" / L"drawing_states" / L"Default_States.json",
        paths.dataDir() / L"user_states.json"
    );

    // Initialize GLSL 3.30 Core ShaderLibrary and shared GPU Video Viewport (Phase 2.2).
    shader_lib_.initialize(paths.assetsDir() / L"shaders");
    auto vp_res = viewport_.initialize(shader_lib_);
    if (!vp_res.ok()) {
        shutdown();
        return vp_res;
    }

    // Seed default Workspace 3 2D tactical board document & initialize Workspace 4 Report Studio.
    if (board2d_documents_.empty()) {
        board2d_documents_.push_back(board2d::BoardDocument::createDefault());
    }
    pdf_report_panel_.initialize(
        paths.assetsDir(),
        paths.localesDir(),
        s.report_language.empty() ? s.ui_language : s.report_language
    );

    // Initialize BELOW_NORMAL ThreadPool for optional Phase 7 AI multi-player tracking.
    ai_thread_pool_ = std::make_unique<ThreadPool>(hw.cpu_physical_cores, true);
    refreshAiVisionConfig();

    // Enable drag-and-drop video loading directly onto the window.
    glfwSetWindowUserPointer(gl_ctx_.window(), this);
    glfwSetDropCallback(gl_ctx_.window(), &AppShell::onFilesDropped);

    // Welcome Start Screen on real GUI launch when no project is open.
    g_hide_quick_start_pref = QuickStartModal::loadDismissedFlag(paths.settingsPath());
    g_workspace_hint_dismissed = {false, false, false, false};
    g_quick_start_modal.close();
    start_screen_active_ = !hidden_headless && s.show_start_screen;

    return Result<void>::success();
}

void AppShell::onFilesDropped(GLFWwindow* window, int path_count, const char** paths) {
    if (window == nullptr || path_count <= 0 || paths == nullptr || paths[0] == nullptr) {
        return;
    }
    auto* self = static_cast<AppShell*>(glfwGetWindowUserPointer(window));
    if (self != nullptr) {
        const std::filesystem::path dropped = PortablePaths::utf8ToWide(paths[0]);
        std::string ext = PortablePaths::wideToUtf8(dropped.extension().wstring());
        for (char& ch : ext) {
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        if (ext == ".db") {
            (void)self->openExistingProjectDir(dropped.parent_path());
        } else {
            self->openVideoFile(dropped);
        }
    }
}

void AppShell::openVideoFile(const std::filesystem::path& path) {
    if (path.empty() || hw_ == nullptr || settings_mgr_ == nullptr || paths_ == nullptr) {
        return;
    }
    cancelAutoSuggestScan();
    match_scan_result_ = MatchScanResult{};
    opened_video_path_ = path;
    const auto vp_res = viewport_.openVideo(path, *hw_, settings_mgr_->settings(), paths_->cacheDir());
    if (!vp_res.ok()) {
        showToast(i18n_->tr("toasts.video_open_failed") + ": " + vp_res.error().message, ToastKind::Error);
        return;
    }

    // Create or open a project session for this video so tagging & Undo/Redo persist to SQLite.
    command_stack_.clear();
    project_db_.close();
    active_project_media_id_.clear();
    editor_sequence_ = timeline::SequenceModel();
    track0_is_auto_full_placeholder_ = false;
    g_timeline_manually_cleared = false;
    g_last_synced_vp_ms = -1;

    const std::string project_name = PortablePaths::wideToUtf8(path.stem().wstring());
    const std::filesystem::path boards_dir =
        paths_->assetsDir() / L"templates" / L"coding_boards";
    const auto session_res = ProjectSession::createMatchProject(
        project_db_,
        paths_->projectsDir(),
        project_name.empty() ? "Match_Session" : project_name,
        path,
        boards_dir,
        "Pro_Tactical.json"
    );
    if (session_res.ok() && session_res.value().primary_media.has_value()) {
        const auto& sess = session_res.value();
        active_project_dir_ = sess.project_dir;
        active_project_media_id_ = sess.primary_media->id;
        if (!sess.coding_board.buttons().empty()) {
            coding_board_ = sess.coding_board;
            coding_board_.setColumns(2);
        }
        if (clip_manager_) {
            (void)clip_manager_->loadFromDatabase(active_project_media_id_, viewport_.durationMs());
        }
        settings_mgr_->addRecentProject(PortablePaths::wideToUtf8(sess.project_dir.wstring()));
        (void)settings_mgr_->save(paths_->settingsPath());
    }

    // Auto-populate Track 0 (Video) on the Editor Timeline so Split / Stop-Frame / Render work immediately.
    ensureFullVideoOnTrack0(
        editor_sequence_,
        editor_scene_graph_,
        timeline_panel_,
        viewport_,
        active_project_media_id_,
        project_db_.isOpen() ? &project_db_ : nullptr,
        true
    );
    track0_is_auto_full_placeholder_ = true;
    timeline_panel_.setPlayheadMs(0);
    timeline_panel_.requestFitToWindow();

    clip_list_panel_.setActiveVideoSource(path, paths_->cacheDir());
    start_screen_active_ = false;
    tour_baseline_clip_count_ = clip_manager_ ? clip_manager_->clips().size() : 0;
    markTourStepCompleted(0);
    showToast(
        i18n_->tr("toasts.video_loaded") + ": " + PortablePaths::wideToUtf8(path.filename().wstring()),
        ToastKind::Success
    );
}

Result<void> AppShell::openExistingProjectDir(const std::filesystem::path& project_dir) {
    if (project_dir.empty() || hw_ == nullptr || settings_mgr_ == nullptr || paths_ == nullptr) {
        return Result<void>::failure(ErrorCode::InvalidArgument, "Invalid project directory");
    }

    closeProject();

    const auto open_res = ProjectSession::openExistingProject(project_db_, project_dir);
    if (!open_res.ok()) {
        showToast(open_res.error().message, false);
        return Result<void>::failure(open_res.error().code, open_res.error().message);
    }

    const auto& sess = open_res.value();
    active_project_dir_ = sess.project_dir;
    if (!sess.coding_board.buttons().empty()) {
        coding_board_ = sess.coding_board;
        coding_board_.setColumns(std::clamp(coding_board_.columns(), 1, 3));
    }

    settings_mgr_->addRecentProject(PortablePaths::wideToUtf8(project_dir.wstring()));
    (void)settings_mgr_->save(paths_->settingsPath());

    if (sess.primary_media.has_value()) {
        active_project_media_id_ = sess.primary_media->id;
        TimecodeMs dur_ms = sess.primary_media->duration_ms;
        if (sess.media_status == ProjectMediaStatus::Ready) {
            opened_video_path_ = sess.resolved_media_path;
            (void)viewport_.openVideo(
                sess.resolved_media_path,
                *hw_,
                settings_mgr_->settings(),
                paths_->cacheDir()
            );
            if (viewport_.durationMs() > 0) {
                dur_ms = viewport_.durationMs();
            }
            clip_list_panel_.setActiveVideoSource(sess.resolved_media_path, paths_->cacheDir());
        } else if (sess.media_status == ProjectMediaStatus::MediaMissing) {
            relink_missing_path_ = sess.resolved_media_path;
            relink_modal_open_ = true;
            relink_popup_req_ = true;
        }
        if (clip_manager_) {
            (void)clip_manager_->loadFromDatabase(active_project_media_id_, std::max<TimecodeMs>(1000, dur_ms));
        }
    }

    auto b2d_res = board2d::BoardDocument::listFromDatabase(project_db_);
    if (b2d_res.ok() && !b2d_res.value().empty()) {
        board2d_documents_ = std::move(b2d_res.value());
    } else {
        board2d_documents_.clear();
        board2d_documents_.push_back(board2d::BoardDocument::createDefault());
    }
    board2d_panel_.resetSelection();
    board2d_panel_.stopPlayback();
    board2d_panel_.syncActiveBoardState(board2d_documents_);

    g_timeline_manually_cleared = false;
    g_last_synced_vp_ms = -1;
    if (viewport_.hasVideo()) {
        ensureFullVideoOnTrack0(
            editor_sequence_,
            editor_scene_graph_,
            timeline_panel_,
            viewport_,
            active_project_media_id_,
            project_db_.isOpen() ? &project_db_ : nullptr,
            false
        );
        track0_is_auto_full_placeholder_ = true;
        timeline_panel_.requestFitToWindow();
    }

    active_tab_ = WorkspaceTab::Tagging;
    start_screen_active_ = false;
    tour_baseline_clip_count_ = clip_manager_ ? clip_manager_->clips().size() : 0;
    if (viewport_.hasVideo()) {
        markTourStepCompleted(0);
    }
    showToast(
        i18n_->tr("toasts.project_opened") + ": " + PortablePaths::wideToUtf8(project_dir.filename().wstring()),
        ToastKind::Success
    );
    return Result<void>::success();
}

void AppShell::closeProject() {
    cancelAutoSuggestScan();
    match_scan_result_ = MatchScanResult{};
    if (np_create_future_.valid()) {
        (void)np_create_future_.wait_for(std::chrono::seconds(5));
        np_creating_async_ = false;
    }
    clip_list_panel_.stopClipPlayback();
    viewport_.closeVideo();
    command_stack_.clear();

    if (project_db_.isOpen()) {
        // Flush SQLite WAL checkpoint cleanly before closing (Audit Gate A1).
        (void)project_db_.connection().exec("PRAGMA wal_checkpoint(TRUNCATE);");
        project_db_.close();
    }

    opened_video_path_.clear();
    active_project_dir_.clear();
    active_project_media_id_.clear();
    editor_sequence_ = timeline::SequenceModel();
    track0_is_auto_full_placeholder_ = false;
    g_timeline_manually_cleared = false;
    g_last_synced_vp_ms = -1;
    if (clip_manager_) {
        clip_manager_->clearSelection();
    }
    board2d_documents_.clear();
    board2d_documents_.push_back(board2d::BoardDocument::createDefault());
    board2d_panel_.resetSelection();
    board2d_panel_.stopPlayback();
    board2d_panel_.syncActiveBoardState(board2d_documents_);
    start_screen_active_ = true;
    tour_baseline_clip_count_ = 0;
}

void AppShell::promptOpenVideoDialog() {
    const auto picked = gl_ctx_.showOpenVideoDialog();
    if (!picked.empty()) {
        openVideoFile(picked);
    }
}

void AppShell::shutdown() noexcept {
    // 1. Stop all background workers before releasing OpenGL or SQLite resources (Audit Gate A1).
    cancelAutoSuggestScan();
    cancelAutoTrackAllPlayers();
    if (ai_thread_pool_) {
        ai_thread_pool_->shutdown();
        ai_thread_pool_.reset();
    }
    onnx_tracker_.unloadModel();
    pitch_auto_detector_.unloadOnnxKeypointsModel();
    render_export_dialog_.shutdown();
    timeline_panel_.shutdown();
    dual_screen_presenter_.close();
    dual_screen_active_ = false;
    if (gl_ctx_.window() != nullptr) {
        glfwSetDropCallback(gl_ctx_.window(), nullptr);
        glfwSetWindowUserPointer(gl_ctx_.window(), nullptr);
    }

    // 2. Stop media workers (ProxyGenerator, ThumbnailStripGen, VideoDecoder) and release GL textures
    //    while the OpenGL context is still active.
    board2d_presenter_tex_.reset();
    clip_list_panel_.shutdown();
    lineup_overlay_panel_.shutdown();
    pdf_report_panel_.shutdown();
    viewport_.shutdown();
    shader_lib_.clear();

    // 3. Flush SQLite WAL checkpoint and close project database cleanly.
    closeProject();

    // 4. Persist window bounds and tear down ImGui + OpenGL context last.
    if (imgui_initialized_) {
        if (settings_mgr_ != nullptr && paths_ != nullptr && gl_ctx_.window() != nullptr) {
            hotkey_router_.saveOverridesToSettings(*settings_mgr_);
            const WindowRect rect = gl_ctx_.captureWindowRect();
            if (rect.width >= GlContextManager::kMinWidthLogical &&
                rect.height >= GlContextManager::kMinHeightLogical) {
                settings_mgr_->mutableSettings().window = rect;
            }
        }

        theme_.shutdown();
        ImGui_ImplOpenGL3_Shutdown();
        ImGui_ImplGlfw_Shutdown();
        ImGui::DestroyContext();
        imgui_initialized_ = false;
    }
    gl_ctx_.shutdown();
}

int AppShell::runMainLoop() {
    while (!gl_ctx_.shouldClose() && !request_exit_) {
        gl_ctx_.pollEvents();
        (void)renderOneFrame();
    }
    return 0;
}

bool AppShell::renderOneFrame() {
    if (!imgui_initialized_ || gl_ctx_.window() == nullptr) {
        return false;
    }

    (void)theme_.rebuildFontsIfNeeded();
    theme_.applyToFrame(gl_ctx_);

    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
    tour_targets_.beginFrame();

    // In Workspace 1 (Tagging), HotkeyRouter owns keyboard routing (including transport + undo/redo).
    pollAsyncProjectCreation();
    pollAutoSuggestScan();
    const bool viewport_direct_shortcuts = (active_tab_ == WorkspaceTab::VideoEditor);
    viewport_.update(viewport_direct_shortcuts);
    handleTaggingHotkeys();

    if (clip_manager_ && viewport_.hasVideo()) {
        ClipListPanelCallbacks playback_cb;
        playback_cb.on_seek_to_ms = [this](TimecodeMs ms) { viewport_.seekToTimeMs(ms); };
        playback_cb.on_pause_video = [this]() { viewport_.pause(); };
        clip_list_panel_.updateClipPlayback(
            *clip_manager_,
            viewport_.isPlaying(),
            viewport_.currentTimeMs(),
            playback_cb
        );
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float w = vp->Size.x;
    const float h = vp->Size.y;
    const float top_chrome_h = Ui::NavBarHeight();
    const float status_h = Ui::StatusBarHeight(theme_);

    renderTopBar(w);

    const float work_y = top_chrome_h;
    const float work_h = std::max(100.0f, h - top_chrome_h - status_h);

    if (start_screen_active_ && !project_db_.isOpen() && !viewport_.hasVideo()) {
        StartScreenCallbacks ss_cb;
        ss_cb.on_try_interactive_demo = [this]() { launchInteractiveDemo(); };
        ss_cb.on_import_video = [this]() { promptOpenVideoDialog(); };
        ss_cb.on_open_project = [this]() { promptOpenProjectDialog(); };
        ss_cb.on_open_recent_project = [this](const std::string& p) {
            (void)openExistingProjectDir(PortablePaths::utf8ToWide(p));
        };
        ss_cb.on_remove_recent_project = [this](const std::string& p) {
            if (settings_mgr_ != nullptr && paths_ != nullptr) {
                settings_mgr_->removeRecentProject(p);
                (void)settings_mgr_->save(paths_->settingsPath());
            }
        };
        ss_cb.on_continue_empty_workspace = [this]() {
            start_screen_active_ = false;
        };
        start_screen_panel_.render(
            0.0f,
            work_y,
            w,
            work_h,
            theme_,
            *i18n_,
            settings_mgr_ != nullptr ? settings_mgr_->settings().recent_projects : std::vector<std::string>{},
            ss_cb,
            &tour_targets_
        );
    } else {
        switch (active_tab_) {
            case WorkspaceTab::Tagging:
                renderWorkspaceTagging(0.0f, work_y, w, work_h);
                break;
            case WorkspaceTab::VideoEditor:
                renderWorkspaceEditor(0.0f, work_y, w, work_h);
                break;
            case WorkspaceTab::Board2D:
                renderWorkspaceBoard2D(0.0f, work_y, w, work_h);
                break;
            case WorkspaceTab::PdfReport:
                if (last_rendered_tab_ != WorkspaceTab::PdfReport) {
                    if (settings_mgr_ != nullptr && !settings_mgr_->settings().report_language.empty()) {
                        pdf_report_panel_.setOutputLanguage(settings_mgr_->settings().report_language);
                    }
                    pdf_report_panel_.refreshFromProject(
                        project_db_.isOpen() ? &project_db_ : nullptr,
                        board2d_documents_,
                        active_project_dir_,
                        true
                    );
                }
                renderWorkspaceReport(0.0f, work_y, w, work_h);
                break;
        }
        last_rendered_tab_ = active_tab_;
    }

    // Auto-tick Guided Tour milestones
    if (viewport_.hasVideo()) {
        markTourStepCompleted(0);
    }
    if (clip_manager_ &&
        (clip_manager_->clips().size() > tour_baseline_clip_count_ ||
         !clip_manager_->selectedClipIds().empty())) {
        markTourStepCompleted(1);
    }
    for (const auto& st : editor_sequence_.strips()) {
        if (!st.stop_frames.empty()) {
            markTourStepCompleted(3);
            break;
        }
    }
    if (render_export_dialog_.isOpen()) {
        markTourStepCompleted(4);
    }

    status_bar_.render(
        theme_,
        *hw_,
        ImGui::GetIO().Framerate,
        viewport_.proxyStatusText(),
        viewport_.canToggleProxy(),
        viewport_.isUsingProxy(),
        [this]() {
            (void)viewport_.toggleProxyPlayback(*hw_, settings_mgr_->settings());
        },
        viewport_.formattedTimecode(),
        viewport_.activeDecoderLabel(*hw_),
        w,
        h - status_h
    );

    if (active_tab_ == WorkspaceTab::Tagging) {
        lineup_overlay_panel_.render(theme_, *i18n_, viewport_);
    }
    renderNewProjectModal();
    renderRelinkVideoModal();
    renderAboutModal();

    if (paths_ != nullptr) {
        QuickStartCallbacks qs_cb;
        qs_cb.on_open_project = [this]() { promptOpenProjectDialog(); };
        qs_cb.on_import_video = [this]() { promptOpenVideoDialog(); };
        qs_cb.on_dismissed_flag_changed = [](bool dismissed) {
            g_hide_quick_start_pref = dismissed;
        };
        g_quick_start_modal.render(theme_, *i18n_, paths_->settingsPath(), qs_cb);
    }

    if (render_export_dialog_.isOpen()) {
        const render::OffscreenRenderContext rctx = buildOffscreenRenderContext();
        render_export_dialog_.render(
            editor_sequence_,
            rctx,
            timeline_panel_.playheadMs(),
            theme_,
            *i18n_,
            *hw_,
            *paths_
        );
    }

    settings_modal_.render(
        theme_,
        *settings_mgr_,
        *i18n_,
        *hw_,
        *paths_,
        viewport_.activeProxyPath(),
        [this]() {
            viewport_.applyHardwareSettings(settings_mgr_->settings());
        },
        &coding_board_,
        &hotkey_router_,
        project_db_.isOpen() ? &project_db_ : nullptr,
        [this]() {
            (void)toggleDualScreenPresenter();
        },
        [this]() {
            refreshAiVisionConfig();
        },
        [this]() {
            unloadAiModels();
        },
        ImGui::GetIO().Framerate,
        viewport_.activeDecoderLabel(*hw_),
        dual_screen_presenter_.isOpen(),
        dual_screen_presenter_.activeMonitorLabel(),
        [this](const std::string& msg) {
            showToast(msg, ToastKind::Success);
        }
    );

    presentDualScreenFrame();
    if (command_palette_.isOpen()) {
        command_palette_.render(theme_, *i18n_, buildCommandPaletteItems());
    } else {
        static const std::vector<CommandPaletteItem> kEmptyPaletteItems;
        command_palette_.render(theme_, *i18n_, kEmptyPaletteItems);
    }
    if (settings_mgr_ != nullptr) {
        GuidedTourCallbacks gt_cb;
        gt_cb.on_show_me = [this](int step_idx) { handleTourShowMe(step_idx); };
        gt_cb.on_state_changed = [this]() {
            if (settings_mgr_ != nullptr && paths_ != nullptr) {
                (void)settings_mgr_->save(paths_->settingsPath());
            }
        };
        guided_tour_.render(
            w,
            h,
            status_h,
            theme_,
            *i18n_,
            settings_mgr_->mutableSettings().guided_tour,
            tour_targets_,
            gt_cb
        );
    }
    renderToastOverlay(w, h);

    ImGui::Render();

    int fb_w = 0;
    int fb_h = 0;
    glfwGetFramebufferSize(gl_ctx_.window(), &fb_w, &fb_h);
    glViewport(0, 0, fb_w, fb_h);
    glClear(GL_COLOR_BUFFER_BIT);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

    gl_ctx_.swapBuffers();

    return glGetError() == GL_NO_ERROR;
}

void AppShell::renderTopBar(float width) {
    const ThemePalette& pal = theme_.palette();
    const UiMetrics& m = theme_.metrics();
    const float s = theme_.dpiScale();
    const float nav_bar_h = Ui::NavBarHeight();

    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(width, nav_bar_h));

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, pal.bg_panel);

    constexpr ImGuiWindowFlags kBarFlags =
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse |
        ImGuiWindowFlags_NoSavedSettings;

    const bool host_open = ImGui::Begin("##TopBar", nullptr, kBarFlags);
    // Pop host (0, 0) padding immediately after Begin() so NO child bar, popup, or submenu can inherit it.
    ImGui::PopStyleVar(3);

    if (host_open) {
        constexpr ImGuiWindowFlags kRowChildFlags =
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;

        // =====================================================================
        // UNIFIED STUDIO HEADER: Logo + Inline Menu | Segmented Tabs | Actions
        // =====================================================================
        std::array<float, 5> menu_item_x{};
        float header_bottom_y = nav_bar_h;
        const char* pending_popup_id = nullptr;

        const float inset_x = std::max(std::round(14.0f * s), m.topbar_inset_x);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(inset_x, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_panel);
        if (ImGui::BeginChild("##WorkspaceNavBar", ImVec2(width, nav_bar_h), ImGuiChildFlags_None, kRowChildFlags)) {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 win_pos = ImGui::GetWindowPos();
            header_bottom_y = win_pos.y + nav_bar_h;

            // Bottom hairline divider
            dl->AddLine(
                ImVec2(win_pos.x, header_bottom_y - 1.0f),
                ImVec2(win_pos.x + width, header_bottom_y - 1.0f),
                ThemePalette::toU32(pal.border),
                1.0f
            );

            // Unified vertical metrics for inline menu, segmented tabs & right-hand action buttons
            const float ctrl_h = std::min(
                nav_bar_h - std::round(10.0f * s),
                std::max(m.control_h, std::ceil(ImGui::GetTextLineHeight() + 12.0f))
            );
            const float ctrl_y = std::floor((nav_bar_h - ctrl_h) * 0.5f);

            // LEFT: Logo mark + lowercase "replaylark"
            float cur_x = inset_x;
            const ImTextureID logo_id = theme_.activeLogoTextureId();
            if (logo_id != 0) {
                const float logo_sz = std::round(22.0f * s);
                ImGui::SetCursorPos(ImVec2(cur_x, std::floor((nav_bar_h - logo_sz) * 0.5f)));
                ImGui::Image(logo_id, ImVec2(logo_sz, logo_sz));
                cur_x += logo_sz + m.sp_8;
            }

            ImGui::PushFont(theme_.fontPanelTitle());
            const ImVec2 wm_sz = ImGui::CalcTextSize("replaylark");
            ImGui::SetCursorPos(ImVec2(cur_x, std::floor((nav_bar_h - wm_sz.y) * 0.5f)));
            ImGui::TextColored(pal.text_primary, "replaylark");
            ImGui::PopFont();
            cur_x += wm_sz.x + m.sp_12;

            // Subtle vertical hairline separator between brand mark and inline menu strip
            dl->AddLine(
                ImVec2(win_pos.x + cur_x, win_pos.y + ctrl_y + 4.0f),
                ImVec2(win_pos.x + cur_x, win_pos.y + ctrl_y + ctrl_h - 4.0f),
                ThemePalette::toU32(pal.border),
                1.0f
            );
            cur_x += m.sp_8;

            // Compact inline menu strip (File | Edit | View | Tools | Help)
            const float menu_btn_h = std::max(24.0f, ctrl_h - 4.0f);
            const float menu_btn_y = std::floor((nav_bar_h - menu_btn_h) * 0.5f);
            const float menu_pad_x = std::round(7.0f * s);
            const float menu_pad_y = std::max(2.0f, std::floor((menu_btn_h - ImGui::GetTextLineHeight()) * 0.5f));
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(menu_pad_x, menu_pad_y));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, std::round(4.0f * s));

            auto menuButton = [&](size_t idx, const std::string& text, const char* id_suffix, const char* popup_id) {
                const bool is_open = ImGui::IsPopupOpen(popup_id);
                const float bw = ImGui::CalcTextSize(text.c_str()).x + menu_pad_x * 2.0f;
                ImGui::SetCursorPos(ImVec2(cur_x, menu_btn_y));
                ImGui::PushStyleColor(ImGuiCol_Button, is_open ? pal.bg_control_hover : ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.bg_control_hover);
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.bg_control);
                ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                ImGui::PushStyleColor(ImGuiCol_Text, is_open ? pal.text_primary : pal.text_secondary);
                if (ImGui::Button((text + id_suffix).c_str(), ImVec2(bw, menu_btn_h))) {
                    pending_popup_id = popup_id;
                }
                menu_item_x[idx] = ImGui::GetItemRectMin().x;
                ImGui::PopStyleColor(5);
                cur_x += bw + 2.0f;
            };

            menuButton(0, i18n_->tr("menus.file"), "##MenuFile", "##PopupFile");
            menuButton(1, i18n_->tr("menus.edit"), "##MenuEdit", "##PopupEdit");
            menuButton(2, i18n_->tr("menus.view"), "##MenuView", "##PopupView");
            menuButton(3, i18n_->tr("menus.tools"), "##MenuTools", "##PopupTools");
            menuButton(4, i18n_->tr("menus.help"), "##MenuHelp", "##PopupHelp");

            ImGui::PopStyleVar(2);

            const float seg_pad = 3.0f;
            const float seg_tab_h = std::max(24.0f, ctrl_h - seg_pad * 2.0f);
            const float seg_tab_y = ctrl_y + seg_pad;
            const float tab_gap = 3.0f;
            const float nav_frame_pad_y = std::max(2.0f, std::floor((seg_tab_h - ImGui::GetTextLineHeight()) * 0.5f));

            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(std::round(10.0f * s), nav_frame_pad_y));

            struct TabDef {
                const char* icon;
                const char* label_key;
                const char* full_key;
                const char* shortcut;
            };
            static constexpr std::array<TabDef, 4> kTabs = {{
                {icons::kTag,          "workspaces.tab_tagging", "workspaces.tagging", "1"},
                {icons::kClapperboard, "workspaces.tab_editor",  "workspaces.editor",  "2"},
                {icons::kLayoutGrid,   "workspaces.tab_tactics", "workspaces.board2d", "3"},
                {icons::kFileText,     "workspaces.tab_report",  "workspaces.report",  "4"}
            }};

            std::array<std::string, 4> tab_texts;
            std::array<float, 4> tab_widths{};
            float total_tabs_w = seg_pad * 2.0f;
            for (size_t i = 0; i < 4; ++i) {
                tab_texts[i] = std::string(kTabs[i].icon) + "  " + i18n_->tr(kTabs[i].label_key);
                tab_widths[i] = ImGui::CalcTextSize(tab_texts[i].c_str()).x + m.sp_24;
                total_tabs_w += tab_widths[i];
                if (i > 0) total_tabs_w += tab_gap;
            }

            // RIGHT: Quick Actions (Ctrl+K) pill + Dual-Screen & Settings buttons with >= 14 px horizontal inset
            const std::string cmd_txt = i18n_->tr("command_palette.header_pill") + "  Ctrl+K";
            const std::string dual_txt = std::string(icons::kMonitor) + "  " + i18n_->tr("toolbar.dual_screen");
            const std::string set_txt = std::string(icons::kSettings) + "  " + i18n_->tr("toolbar.settings");
            const float cmd_w = ImGui::CalcTextSize(cmd_txt.c_str()).x + m.sp_24;
            const float dual_w = ImGui::CalcTextSize(dual_txt.c_str()).x + m.sp_24;
            const float set_w = ImGui::CalcTextSize(set_txt.c_str()).x + m.sp_24;
            const float right_gap = m.sp_8;
            const float right_total_w = cmd_w + right_gap + dual_w + right_gap + set_w;
            const float right_start_x = width - inset_x - right_total_w;

            const float seg_track_x = std::clamp(
                (width - total_tabs_w) * 0.5f,
                cur_x + m.sp_8,
                std::max(cur_x + m.sp_8, right_start_x - m.sp_8 - total_tabs_w)
            );

            // Rounded segmented workspace tab container
            dl->AddRectFilled(
                ImVec2(win_pos.x + seg_track_x, win_pos.y + ctrl_y),
                ImVec2(win_pos.x + seg_track_x + total_tabs_w, win_pos.y + ctrl_y + ctrl_h),
                ThemePalette::toU32(pal.bg_app),
                m.radius_panel
            );
            dl->AddRect(
                ImVec2(win_pos.x + seg_track_x, win_pos.y + ctrl_y),
                ImVec2(win_pos.x + seg_track_x + total_tabs_w, win_pos.y + ctrl_y + ctrl_h),
                ThemePalette::toU32(pal.border),
                m.radius_panel,
                0,
                1.0f
            );

            float tab_x = seg_track_x + seg_pad;
            for (size_t i = 0; i < 4; ++i) {
                const bool active = (static_cast<int>(active_tab_) == static_cast<int>(i));
                ImGui::SetCursorPos(ImVec2(tab_x, seg_tab_y));
                ImGui::PushID(static_cast<int>(i + 100));
                ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, std::max(4.0f, m.radius_control - 1.0f));
                if (active) {
                    pushAccentButton(pal);
                    ImGui::PushStyleColor(ImGuiCol_Border, pal.accent);
                } else {
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.bg_control_hover);
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.bg_control);
                    ImGui::PushStyleColor(ImGuiCol_Text, pal.text_secondary);
                    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                }
                if (ImGui::Button(tab_texts[i].c_str(), ImVec2(tab_widths[i], seg_tab_h))) {
                    active_tab_ = static_cast<WorkspaceTab>(i);
                    start_screen_active_ = false;
                }
                if (i == 3) {
                    tour_targets_.registerTarget("export_btn", ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                }
                if (active) {
                    const float ind_inset = 10.0f;
                    dl->AddRectFilled(
                        ImVec2(win_pos.x + tab_x + ind_inset, win_pos.y + seg_tab_y + seg_tab_h - 2.5f),
                        ImVec2(win_pos.x + tab_x + tab_widths[i] - ind_inset, win_pos.y + seg_tab_y + seg_tab_h - 0.5f),
                        ThemePalette::toU32(ImVec4(1.0f, 1.0f, 1.0f, 0.72f)),
                        2.0f
                    );
                    ImGui::PopStyleColor();
                    popAccentButton();
                } else {
                    ImGui::PopStyleColor(5);
                }
                ImGui::PopStyleVar();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                    ImGui::SetTooltip("%s (%s)", i18n_->tr(kTabs[i].full_key).c_str(), kTabs[i].shortcut);
                }
                ImGui::PopID();
                tab_x += tab_widths[i] + tab_gap;
            }

            // Right buttons locked to exact ctrl_y with clean borders
            ImGui::SetCursorPos(ImVec2(right_start_x, ctrl_y));
            ImGui::PushStyleColor(ImGuiCol_Button, pal.bg_app);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.bg_control_hover);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.bg_control);
            ImGui::PushStyleColor(ImGuiCol_Border, pal.border);
            ImGui::PushStyleColor(ImGuiCol_Text, pal.text_secondary);
            if (ImGui::Button((cmd_txt + "##TopCmdPalette").c_str(), ImVec2(cmd_w, ctrl_h))) {
                command_palette_.open();
            }
            ImGui::PopStyleColor(5);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("%s (Ctrl+K)", i18n_->tr("command_palette.title").c_str());
            }

            const float dual_x = right_start_x + cmd_w + right_gap;
            ImGui::SetCursorPos(ImVec2(dual_x, ctrl_y));
            if (dual_screen_active_) {
                pushAccentButton(pal);
                ImGui::PushStyleColor(ImGuiCol_Border, pal.accent);
            } else {
                ImGui::PushStyleColor(ImGuiCol_Button, pal.bg_card);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.bg_control_hover);
                ImGui::PushStyleColor(ImGuiCol_Border, pal.border);
            }
            if (ImGui::Button((dual_txt + "##TopDual").c_str(), ImVec2(dual_w, ctrl_h))) {
                (void)toggleDualScreenPresenter();
            }
            if (dual_screen_active_) {
                ImGui::PopStyleColor();
                popAccentButton();
            } else {
                ImGui::PopStyleColor(3);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                if (dual_screen_active_) {
                    ImGui::SetTooltip(
                        "%s (%s)",
                        i18n_->tr("dual_screen.tooltip_active").c_str(),
                        dual_screen_presenter_.activeMonitorLabel().c_str()
                    );
                } else {
                    ImGui::SetTooltip("%s", i18n_->tr("dual_screen.tooltip_open").c_str());
                }
            }

            ImGui::SetCursorPos(ImVec2(dual_x + dual_w + right_gap, ctrl_y));
            ImGui::PushStyleColor(ImGuiCol_Button, pal.bg_card);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.bg_control_hover);
            ImGui::PushStyleColor(ImGuiCol_Border, pal.border);
            if (ImGui::Button((set_txt + "##TopSettings").c_str(), ImVec2(set_w, ctrl_h))) {
                settings_modal_.open();
            }
            ImGui::PopStyleColor(3);

            ImGui::PopStyleVar(); // FramePadding
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2); // ##WorkspaceNavBar WindowPadding + host ItemSpacing

        if (pending_popup_id != nullptr) {
            ImGui::OpenPopup(pending_popup_id);
        }

        // Render menu popups cleanly outside ##WorkspaceNavBar with unified comfortable padding & anchoring.
        const float popup_y = header_bottom_y + 3.0f;

        ImGui::SetNextWindowPos(ImVec2(menu_item_x[0], popup_y), ImGuiCond_Always);
        ImGui::SetNextWindowSizeConstraints(ImVec2(std::round(220.0f * s), 0.0f), ImVec2(FLT_MAX, FLT_MAX));
        Ui::PushPopupStyle(theme_);
        if (ImGui::BeginPopup("##PopupFile")) {
            if (ImGui::MenuItem((i18n_->tr("menus.file_new_project") + "...").c_str())) {
                new_project_modal_open_ = true;
                new_project_popup_req_ = true;
                np_error_msg_.clear();
            }
            if (ImGui::MenuItem((i18n_->tr("menus.file_open_project") + "...").c_str())) {
                promptOpenProjectDialog();
            }
            Ui::PushPopupStyle(theme_);
            if (ImGui::BeginMenu(i18n_->tr("tagging.recent_projects").c_str())) {
                const auto& recents = settings_mgr_->settings().recent_projects;
                if (recents.empty()) {
                    ImGui::MenuItem(i18n_->tr("tagging.no_recent_projects").c_str(), nullptr, false, false);
                } else {
                    for (size_t r = 0; r < recents.size(); ++r) {
                        const std::filesystem::path rp(PortablePaths::utf8ToWide(recents[r]));
                        const std::string label =
                            PortablePaths::wideToUtf8(rp.filename().wstring()) + "##rec_" + std::to_string(r);
                        if (ImGui::MenuItem(label.c_str())) {
                            (void)openExistingProjectDir(rp);
                        }
                    }
                }
                ImGui::EndMenu();
            }
            Ui::PopPopupStyle();
            if (ImGui::MenuItem(i18n_->tr("menus.file_save_project").c_str(), "Ctrl+S", false, project_db_.isOpen() || settings_mgr_ != nullptr)) {
                saveActiveProjectAndSettings();
            }
            const bool proj_open = project_db_.isOpen();
            if (ImGui::MenuItem(i18n_->tr("tagging.close_project").c_str(), nullptr, false, proj_open)) {
                closeProject();
                showToast(i18n_->tr("toasts.project_closed"), ToastKind::Info);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !proj_open) {
                ImGui::SetTooltip("%s", i18n_->tr("tooltips.no_active_project").c_str());
            }
            ImGui::Separator();
            if (ImGui::MenuItem(i18n_->tr("menus.file_import_video").c_str())) {
                promptOpenVideoDialog();
            }
            const bool has_project = project_db_.isOpen() && clip_manager_ != nullptr && !active_project_media_id_.empty();
            if (ImGui::MenuItem((i18n_->tr("menus.file_import_tags") + "...").c_str(), nullptr, false, has_project)) {
                promptImportSportscodeXml();
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !has_project) {
                ImGui::SetTooltip("%s", i18n_->tr("tooltips.import_video_or_project").c_str());
            }
            Ui::PushPopupStyle(theme_);
            if (ImGui::BeginMenu(i18n_->tr("menus.file_export_tags").c_str(), has_project)) {
                const bool has_sel = clip_manager_ && !clip_manager_->selectedClipIds().empty();
                const bool has_any_clips = clip_manager_ && !clip_manager_->clips().empty();
                if (ImGui::MenuItem(i18n_->tr("tagging.export_all_xml").c_str(), nullptr, false, has_any_clips)) {
                    promptExportInterchange(true, false);
                }
                if (ImGui::MenuItem(i18n_->tr("tagging.export_selected_xml").c_str(), nullptr, false, has_sel)) {
                    promptExportInterchange(true, true);
                }
                ImGui::Separator();
                if (ImGui::MenuItem(i18n_->tr("tagging.export_all_csv").c_str(), nullptr, false, has_any_clips)) {
                    promptExportInterchange(false, false);
                }
                if (ImGui::MenuItem(i18n_->tr("tagging.export_selected_csv").c_str(), nullptr, false, has_sel)) {
                    promptExportInterchange(false, true);
                }
                ImGui::EndMenu();
            }
            Ui::PopPopupStyle();
            ImGui::Separator();
            const bool can_export_video = !editor_sequence_.strips().empty();
            const bool can_export_still = !editor_sequence_.strips().empty() || viewport_.hasVideo();
            if (ImGui::MenuItem((i18n_->tr("menus.file_export_video") + "...").c_str(), nullptr, false, can_export_video)) {
                render_export_dialog_.openForMontage(
                    active_project_dir_.empty() ? paths_->projectsDir() : active_project_dir_
                );
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !can_export_video) {
                ImGui::SetTooltip("%s", i18n_->tr("tooltips.add_clip_to_timeline").c_str());
            }
            if (ImGui::MenuItem((i18n_->tr("menus.file_export_still") + "...").c_str(), nullptr, false, can_export_still)) {
                if (editor_sequence_.strips().empty() && viewport_.hasVideo()) {
                    // Populate a full-video reference strip so still-frame export works directly on an imported video.
                    timeline::TimelineStrip strip;
                    strip.id = editor_sequence_.generateUniqueStripId("vid");
                    strip.sequence_id = editor_sequence_.metadata().id;
                    strip.type = timeline::StripType::Video;
                    strip.track_index = timeline::kTrackVideo;
                    strip.timeline_start_ms = 0;
                    strip.media_id = active_project_media_id_;
                    strip.media_duration_ms = viewport_.durationMs();
                    strip.source_in_ms = 0;
                    strip.source_out_ms = std::max<TimecodeMs>(1000, viewport_.durationMs());
                    strip.drawing_scene_id = editor_scene_graph_.scene().id;
                    strip.timeline_duration_ms = strip.source_out_ms;
                    editor_sequence_.addStrip(std::move(strip));
                }
                render_export_dialog_.openForStillFrame(
                    editor_sequence_.strips().empty() ? viewport_.currentTimeMs() : timeline_panel_.playheadMs(),
                    active_project_dir_.empty() ? paths_->projectsDir() : active_project_dir_
                );
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !can_export_still) {
                ImGui::SetTooltip("%s", i18n_->tr("tooltips.import_video_or_clip").c_str());
            }
            ImGui::Separator();
            if (ImGui::MenuItem((i18n_->tr("menus.file_settings") + "...").c_str(), "Ctrl+,")) {
                settings_modal_.open();
            }
            ImGui::Separator();
            if (ImGui::MenuItem(i18n_->tr("menus.file_exit").c_str())) {
                request_exit_ = true;
            }
            ImGui::EndPopup();
        }
        Ui::PopPopupStyle();

        ImGui::SetNextWindowPos(ImVec2(menu_item_x[1], popup_y), ImGuiCond_Always);
        ImGui::SetNextWindowSizeConstraints(ImVec2(std::round(175.0f * s), 0.0f), ImVec2(FLT_MAX, FLT_MAX));
        Ui::PushPopupStyle(theme_);
        if (ImGui::BeginPopup("##PopupEdit")) {
            const bool can_undo = command_stack_.canUndo();
            if (ImGui::MenuItem(i18n_->tr("menus.edit_undo").c_str(), "Ctrl+Z", false, can_undo)) {
                executeUndoWithToast();
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !can_undo) {
                ImGui::SetTooltip("%s", i18n_->tr("tooltips.nothing_to_undo").c_str());
            }
            const bool can_redo = command_stack_.canRedo();
            if (ImGui::MenuItem(i18n_->tr("menus.edit_redo").c_str(), "Ctrl+Y", false, can_redo)) {
                executeRedoWithToast();
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !can_redo) {
                ImGui::SetTooltip("%s", i18n_->tr("tooltips.nothing_to_redo").c_str());
            }
            ImGui::EndPopup();
        }
        Ui::PopPopupStyle();

        ImGui::SetNextWindowPos(ImVec2(menu_item_x[2], popup_y), ImGuiCond_Always);
        ImGui::SetNextWindowSizeConstraints(ImVec2(std::round(195.0f * s), 0.0f), ImVec2(FLT_MAX, FLT_MAX));
        Ui::PushPopupStyle(theme_);
        if (ImGui::BeginPopup("##PopupView")) {
            if (ImGui::MenuItem(i18n_->tr("menus.view_coding_board").c_str(), nullptr, &show_coding_panel_)) {
                showToast(
                    i18n_->tr(show_coding_panel_ ? "toasts.panel_coding_shown" : "toasts.panel_coding_hidden"),
                    ToastKind::Info
                );
            }
            if (ImGui::MenuItem(i18n_->tr("menus.view_clip_manager").c_str(), nullptr, &show_clip_panel_)) {
                showToast(
                    i18n_->tr(show_clip_panel_ ? "toasts.panel_clips_shown" : "toasts.panel_clips_hidden"),
                    ToastKind::Info
                );
            }
            ImGui::Separator();
            bool ds_checked = dual_screen_active_;
            if (ImGui::MenuItem(i18n_->tr("menus.view_dual_screen").c_str(), "F11", &ds_checked)) {
                (void)toggleDualScreenPresenter();
            }
            ImGui::EndPopup();
        }
        Ui::PopPopupStyle();

        ImGui::SetNextWindowPos(ImVec2(menu_item_x[3], popup_y), ImGuiCond_Always);
        ImGui::SetNextWindowSizeConstraints(ImVec2(std::round(195.0f * s), 0.0f), ImVec2(FLT_MAX, FLT_MAX));
        Ui::PushPopupStyle(theme_);
        if (ImGui::BeginPopup("##PopupTools")) {
            if (ImGui::MenuItem(i18n_->tr("menus.view_dual_screen").c_str(), "F11")) {
                (void)toggleDualScreenPresenter();
            }
            const bool has_vid = viewport_.hasVideo();
            if (ImGui::MenuItem(i18n_->tr("telestration.calibrate_pitch").c_str(), nullptr, false, has_vid)) {
                active_tab_ = WorkspaceTab::VideoEditor;
                is_calibrating_pitch_ = true;
                active_tool_ = DrawingTool::Select;
                showToast(i18n_->tr("toasts.pitch_calib_started"), ToastKind::Info);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !has_vid) {
                ImGui::SetTooltip("%s", i18n_->tr("tooltips.import_video_first").c_str());
            }
            ImGui::Separator();
            if (ImGui::MenuItem((i18n_->tr("menus.file_settings") + "...").c_str(), "Ctrl+,")) {
                settings_modal_.open();
            }
            ImGui::EndPopup();
        }
        Ui::PopPopupStyle();

        ImGui::SetNextWindowPos(ImVec2(menu_item_x[4], popup_y), ImGuiCond_Always);
        ImGui::SetNextWindowSizeConstraints(ImVec2(std::round(175.0f * s), 0.0f), ImVec2(FLT_MAX, FLT_MAX));
        Ui::PushPopupStyle(theme_);
        if (ImGui::BeginPopup("##PopupHelp")) {
            if (ImGui::MenuItem((i18n_->tr("command_palette.menu_item") + "...").c_str(), "Ctrl+K")) {
                command_palette_.open();
            }
            if (ImGui::MenuItem((i18n_->tr("menus.help_quick_start") + "...").c_str())) {
                if (settings_mgr_ != nullptr) {
                    guided_tour_.reopen(settings_mgr_->mutableSettings().guided_tour);
                    if (paths_ != nullptr) {
                        (void)settings_mgr_->save(paths_->settingsPath());
                    }
                }
                if (!project_db_.isOpen() && !viewport_.hasVideo()) {
                    start_screen_active_ = true;
                }
            }
            ImGui::Separator();
            if (ImGui::MenuItem((i18n_->tr("menus.help_shortcuts") + "...").c_str())) {
                openSettingsTab(4);
            }
            if (ImGui::MenuItem((i18n_->tr("menus.help_diagnostics") + "...").c_str())) {
                openSettingsTab(6);
            }
            ImGui::Separator();
            if (ImGui::MenuItem((i18n_->tr("menus.help_about") + "...").c_str())) {
                about_modal_open_ = true;
                about_popup_req_ = true;
            }
            ImGui::EndPopup();
        }
        Ui::PopPopupStyle();
    }
    ImGui::End();

    ImGui::PopStyleColor();
}

void AppShell::renderWorkspaceTagging(float x, float y, float w, float h) {
    const ThemePalette& pal = theme_.palette();
    const UiMetrics& m = theme_.metrics();

    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.outer_margin, m.outer_margin));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, pal.bg_app);

    constexpr ImGuiWindowFlags kHostFlags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##WorkspaceTagging", nullptr, kHostFlags)) {
        if (!viewport_.hasVideo()) {
            renderWorkspaceHintBanner(theme_, *i18n_, 0, "hints.workspace_tagging");
        }
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        const float gap = m.panel_gap;
        const float inner_h = avail.y;
        const float left_w = show_coding_panel_ ? m.left_panel_w : 0.0f;
        const float right_w = show_clip_panel_ ? m.right_panel_w : 0.0f;
        const float center_w = std::max(280.0f, avail.x - left_w - right_w -
                                        (show_coding_panel_ ? gap : 0.0f) -
                                        (show_clip_panel_ ? gap : 0.0f));

        // Left: Standardized 264 px Tagging Board panel
        if (show_coding_panel_) {
            ImGui::BeginChild("##CodingBoardPanel", ImVec2(left_w, inner_h), ImGuiChildFlags_Border);
            {
                const ImVec2 wp = ImGui::GetWindowPos();
                const ImVec2 ws = ImGui::GetWindowSize();
                tour_targets_.registerTarget("coding_pad", wp, ImVec2(wp.x + ws.x, wp.y + ws.y));
                const float hdr_y = ImGui::GetCursorPosY();
                const float hdr_h = m.control_h_sm;
                ImGui::PushFont(theme_.fontPanelTitle());
                const float ty = hdr_y + (hdr_h - ImGui::GetTextLineHeight()) * 0.5f;
                ImGui::SetCursorPosY(ty);
                ImGui::TextUnformatted(i18n_->tr("tagging.coding_board_title").c_str());
                ImGui::PopFont();
                ImGui::SetCursorPos(ImVec2(ImGui::GetWindowContentRegionMax().x - hdr_h, hdr_y));
                if (Ui::IconButton((std::string(icons::kPanelLeftClose) + "##HideCoding").c_str(), theme_, hdr_h)) {
                    show_coding_panel_ = false;
                }
                ImGui::Separator();
            }

            CodingBoardPanelCallbacks cb_callbacks;
            cb_callbacks.on_toast = [this](const std::string& msg, bool show_undo) {
                showToast(msg, show_undo);
            };
            const std::filesystem::path boards_dir =
                paths_->assetsDir() / L"templates" / L"coding_boards";
            coding_board_panel_.render(
                coding_board_,
                clip_manager_.get(),
                project_db_.isOpen() ? &project_db_ : nullptr,
                hotkey_router_,
                theme_,
                *i18n_,
                boards_dir,
                viewport_.hasVideo(),
                viewport_.currentTimeMs(),
                viewport_.durationMs(),
                cb_callbacks
            );
            ImGui::EndChild();
            ImGui::SameLine(0.0f, gap);
        }

        // Center: Neutral Video Viewport + Empty State Card + Lineup toggle
        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_app);
        ImGui::BeginChild("##TaggingViewport", ImVec2(center_w, inner_h), ImGuiChildFlags_Border);
        {
            if (!show_coding_panel_) {
                const std::string lbl = std::string(icons::kPanelLeftOpen) + "  " + i18n_->tr("tagging.coding_board_title") + "##ShowCoding";
                if (Ui::CompactButton(lbl.c_str(), theme_)) {
                    show_coding_panel_ = true;
                }
                ImGui::SameLine(0.0f, m.sp_8);
            }
            if (!show_clip_panel_) {
                const std::string lbl = std::string(icons::kPanelRightOpen) + "  " + i18n_->tr("tagging.clip_list_title") + "##ShowClips";
                if (Ui::CompactButton(lbl.c_str(), theme_)) {
                    show_clip_panel_ = true;
                }
            }

            viewport_.render(
                theme_,
                *i18n_,
                [this]() { promptOpenVideoDialog(); },
                lineup_overlay_panel_.visiblePtr()
            );
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();

        // Right: Standardized 304 px Clip List panel
        if (show_clip_panel_) {
            ImGui::SameLine(0.0f, gap);
            ImGui::BeginChild("##ClipManagerPanel", ImVec2(right_w, inner_h), ImGuiChildFlags_Border);
            {
                const float hdr_y = ImGui::GetCursorPosY();
                const float hdr_h = m.control_h_sm;
                ImGui::PushFont(theme_.fontPanelTitle());
                const float ty = hdr_y + (hdr_h - ImGui::GetTextLineHeight()) * 0.5f;
                ImGui::SetCursorPosY(ty);
                ImGui::TextUnformatted(i18n_->tr("tagging.clip_list_title").c_str());
                ImGui::PopFont();
                ImGui::SetCursorPos(ImVec2(ImGui::GetWindowContentRegionMax().x - hdr_h, hdr_y));
                if (Ui::IconButton((std::string(icons::kPanelRightClose) + "##HideClips").c_str(), theme_, hdr_h)) {
                    show_clip_panel_ = false;
                }
                ImGui::Separator();
            }

            if (clip_manager_) {
                ClipListPanelCallbacks cl_callbacks;
                cl_callbacks.on_seek_to_ms = [this](TimecodeMs ms) { viewport_.seekToTimeMs(ms); };
                cl_callbacks.on_play_video = [this]() { viewport_.play(); };
                cl_callbacks.on_pause_video = [this]() { viewport_.pause(); };
                cl_callbacks.on_toast = [this](const std::string& msg, bool show_undo) {
                    showToast(msg, show_undo);
                };
                cl_callbacks.on_sent_to_editor = [this](const std::string&, size_t) {
                    appendClipsToEditorSequence();
                    active_tab_ = WorkspaceTab::VideoEditor;
                };
                cl_callbacks.on_send_single_clip_to_editor = [this](const TaggedClip& clip) {
                    appendSingleClipToEditorSequence(clip);
                    active_tab_ = WorkspaceTab::VideoEditor;
                };
                cl_callbacks.on_start_auto_suggest = [this]() { startAutoSuggestScanAsync(); };
                cl_callbacks.on_cancel_auto_suggest = [this]() { cancelAutoSuggestScan(); };
                cl_callbacks.on_preview_suggestion = [this](const SuggestedMoment& sg) {
                    if (viewport_.hasVideo()) {
                        viewport_.seekToTimeMs(sg.start_ms);
                        viewport_.play();
                    }
                };
                cl_callbacks.on_accept_suggestion = [this](const std::string& sid) { acceptSuggestedMoment(sid); };
                cl_callbacks.on_skip_suggestion = [this](const std::string& sid) { skipSuggestedMoment(sid); };
                cl_callbacks.on_accept_all_high_conf = [this]() { acceptAllHighConfSuggestions(); };

                AutoSuggestUiState suggest_ui;
                suggest_ui.is_scanning = is_scanning_suggestions_;
                {
                    std::lock_guard<std::mutex> lock(suggest_progress_mutex_);
                    suggest_ui.progress = suggest_progress_shared_;
                    suggest_ui.stage_key = suggest_stage_shared_;
                }
                suggest_ui.scan_result = &match_scan_result_;

                clip_list_panel_.render(
                    *clip_manager_,
                    coding_board_,
                    theme_,
                    *i18n_,
                    viewport_.hasVideo(),
                    viewport_.currentTimeMs(),
                    viewport_.durationMs(),
                    viewport_.videoFps(),
                    cl_callbacks,
                    &suggest_ui
                );
            }
            ImGui::EndChild();
        }
    }
    ImGui::End();

    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
}

void AppShell::renderWorkspaceEditor(float x, float y, float w, float h) {
    const ThemePalette& pal = theme_.palette();
    const UiMetrics& m = theme_.metrics();

    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.outer_margin, m.outer_margin));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, pal.bg_app);

    constexpr ImGuiWindowFlags kHostFlags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##WorkspaceEditor", nullptr, kHostFlags)) {
        // Auto-populate Track 0 with full video on Editor open unless manually cleared.
        if (viewport_.hasVideo() && !g_timeline_manually_cleared && !sequenceHasTrack0Video(editor_sequence_)) {
            ensureFullVideoOnTrack0(
                editor_sequence_,
                editor_scene_graph_,
                timeline_panel_,
                viewport_,
                active_project_media_id_,
                project_db_.isOpen() ? &project_db_ : nullptr,
                false
            );
            track0_is_auto_full_placeholder_ = true;
            timeline_panel_.requestFitToWindow();
        }

        // Keep Timeline playhead synchronized with Viewport playback / scrubbing.
        if (viewport_.hasVideo() && !timeline_panel_.isScrubbing() && sequenceHasTrack0Video(editor_sequence_)) {
            const TimecodeMs vp_ms = viewport_.currentTimeMs();
            if (vp_ms != g_last_synced_vp_ms) {
                timeline_panel_.setPlayheadMs(mapSourceMsToTimeline(editor_sequence_, vp_ms));
                g_last_synced_vp_ms = vp_ms;
            }
        }

        if (!viewport_.hasVideo()) {
            renderWorkspaceHintBanner(theme_, *i18n_, 1, "hints.workspace_editor");
        }
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        const float kGap = m.panel_gap;
        const float min_tl_h = 130.0f;
        const float max_tl_h = std::max(min_tl_h, std::min(420.0f, avail.y * 0.52f));
        timeline_height_ = std::clamp(timeline_height_, min_tl_h, max_tl_h);
        const float splitter_h = 6.0f;
        const float top_h = std::max(180.0f, avail.y - timeline_height_ - splitter_h - 4.0f);
        const float rail_w = m.tool_rail_w;
        const float insp_w = m.right_panel_w;
        const float vp_w = std::max(260.0f, avail.x - rail_w - insp_w - kGap * 2.0f);

        // Keyboard tool shortcuts (V/Esc = Select, 1..8 = Drawing Tools, Ctrl+D = Duplicate, Delete/Backspace = Delete selected graphic).
        // Note: Global Ctrl+Z / Ctrl+Y / Ctrl+S / Ctrl+K / F11 are handled once in handleTaggingHotkeys().
        if (!ImGui::GetIO().WantTextInput && !settings_modal_.isOpen() && !render_export_dialog_.isOpen() && !command_palette_.isOpen()) {
            const ImGuiIO& eio = ImGui::GetIO();
            if (eio.KeyCtrl && !eio.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_D, false) && !selected_editor_obj_id_.empty()) {
                duplicateEditorObjectCommand(selected_editor_obj_id_);
            }
            if (!eio.KeyCtrl && !eio.KeyAlt) {
                if (ImGui::IsKeyPressed(ImGuiKey_V, false)) {
                    viewport_.cancelDraft();
                    is_correcting_position_ = false;
                    correcting_obj_id_.clear();
                    active_tool_ = DrawingTool::Select;
                }
                if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                    if (is_correcting_position_) {
                        is_correcting_position_ = false;
                        correcting_obj_id_.clear();
                    } else if (viewport_.isDraftingMultiPoint()) {
                        viewport_.cancelDraft();
                    } else if (active_tool_ != DrawingTool::Select) {
                        active_tool_ = DrawingTool::Select;
                    }
                }
                if (viewport_.hasVideo()) {
                    static constexpr std::array<std::pair<ImGuiKey, DrawingTool>, 8> kNumTools = {{
                        {ImGuiKey_1, DrawingTool::PlayerRing},
                        {ImGuiKey_2, DrawingTool::Spotlight},
                        {ImGuiKey_3, DrawingTool::ArrowPath},
                        {ImGuiKey_4, DrawingTool::ZonePolygon},
                        {ImGuiKey_5, DrawingTool::RulerMeasure},
                        {ImGuiKey_6, DrawingTool::OffsideLine},
                        {ImGuiKey_7, DrawingTool::ConnectedLine},
                        {ImGuiKey_8, DrawingTool::TextCallout}
                    }};
                    for (const auto& [key, tool] : kNumTools) {
                        if (ImGui::IsKeyPressed(key, false)) {
                            active_tool_ = tool;
                        }
                    }
                }
                if ((ImGui::IsKeyPressed(ImGuiKey_Delete, false) || ImGui::IsKeyPressed(ImGuiKey_Backspace, false)) &&
                    !selected_editor_obj_id_.empty()) {
                    deleteEditorObjectCommand(selected_editor_obj_id_);
                }
            }
        }

        // Left 56 px vertical DrawingToolbar rail
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.sp_8, m.sp_8));
        ImGui::BeginChild("##EditorToolRail", ImVec2(rail_w, top_h), ImGuiChildFlags_Border,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        {
            const ImVec2 wp = ImGui::GetWindowPos();
            const ImVec2 ws = ImGui::GetWindowSize();
            tour_targets_.registerTarget("draw_rail", wp, ImVec2(wp.x + ws.x, wp.y + ws.y));
            DrawingToolbarCallbacks tb_cb;
            tb_cb.on_mode_changed = [this](telestration::DrawMode m_new) {
                draw_mode_idx_ = static_cast<int>(m_new);
                persistEditorScene();
                const std::string mode_name = (m_new == telestration::DrawMode::Static)
                    ? i18n_->tr("telestration.mode_static")
                    : (m_new == telestration::DrawMode::Hybrid3D
                        ? i18n_->tr("telestration.mode_hybrid_3d")
                        : i18n_->tr("telestration.mode_dynamic_3d"));
                showToast(i18n_->tr("toasts.draw_mode_changed") + ": " + mode_name, ToastKind::Info);
            };
            tb_cb.on_toggle_calibration = [this]() {
                is_calibrating_pitch_ = !is_calibrating_pitch_;
                if (is_calibrating_pitch_) {
                    active_tool_ = DrawingTool::Select;
                    showToast(i18n_->tr("toasts.pitch_calib_started"), ToastKind::Info);
                } else {
                    showToast(i18n_->tr("toasts.pitch_calib_done"), ToastKind::Info);
                }
            };
            tb_cb.on_toggle_turf_keying = [this](bool enabled) {
                persistEditorScene();
                showToast(
                    i18n_->tr(enabled ? "toasts.turf_keying_on" : "toasts.turf_keying_off"),
                    ToastKind::Info
                );
            };

            const int64_t clip_dur_ms = viewport_.hasVideo() ? viewport_.durationMs() : 0;
            drawing_toolbar_.render(
                theme_,
                *i18n_,
                editor_scene_graph_.scene().mode,
                active_tool_,
                has_editor_homography_,
                is_calibrating_pitch_,
                editor_scene_graph_.scene().turf_key_enabled,
                clip_dur_ms,
                tb_cb,
                viewport_.hasVideo()
            );
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();

        ImGui::SameLine(0.0f, kGap);

        // Center neutral video canvas (4-pass FrameCompositor + Interactive Calibration & Drawing)
        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.canvas);
        ImGui::BeginChild("##EditorCanvas", ImVec2(vp_w, top_h), ImGuiChildFlags_Border);
        {
            const int64_t clip_dur_ms = viewport_.hasVideo() ? viewport_.durationMs() : 0;
            renderEditorViewportModeHeader(ImGui::GetContentRegionAvail().x);
            if (drawing_toolbar_.shouldShowLongClipBanner(editor_scene_graph_.scene().mode, clip_dur_ms)) {
                const float tip_bar_h = std::max(
                    std::round(34.0f * theme_.dpiScale()),
                    std::ceil(ImGui::GetFrameHeight() + 12.0f)
                );
                ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.card);
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 6.0f));
                if (ImGui::BeginChild(
                        "##LongClipTipBanner",
                        ImVec2(-1.0f, tip_bar_h),
                        ImGuiChildFlags_Border,
                        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextColored(pal.warning, "%s", i18n_->tr("telestration.dynamic_long_clip_tip").c_str());
                    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 24.0f);
                    if (Ui::IconButton((std::string(icons::kX) + "##DismissTip").c_str(), theme_, 22.0f)) {
                        drawing_toolbar_.dismissLongClipBanner();
                    }
                }
                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor();
            }

            TelestrationOverlayState tele;
            tele.scene_graph = &editor_scene_graph_;
            tele.active_tool = active_tool_;
            tele.selected_object_id = &selected_editor_obj_id_;
            tele.unit_system = settings_mgr_->settings().unitSystemEnum();
            tele.is_calibrating = &is_calibrating_pitch_;
            tele.pitch_model = &editor_pitch_model_;
            tele.calib_points = &calib_points_;
            tele.has_homography = &has_editor_homography_;
            tele.H_img_to_pitch = &editor_H_img_to_pitch_;
            tele.H_pitch_to_img = &editor_H_pitch_to_img_;
            tele.entity_foot_resolver = [this](const std::string& ent_id) -> std::optional<Vec2> {
                const auto it = entity_tracks_.find(ent_id);
                if (it == entity_tracks_.end() || it->second.isDetached()) {
                    return std::nullopt;
                }
                const int64_t f_idx = static_cast<int64_t>(
                    (static_cast<double>(viewport_.currentTimeMs()) * std::max(1.0, viewport_.videoFps())) / 1000.0
                );
                return it->second.sampleEntityPosition(f_idx);
            };
            tele.on_create_object = [this](telestration::GraphicObjectType t, Vec2 s_px, Vec2 e_px) {
                createEditorObjectCommand(t, s_px, e_px);
            };
            tele.on_create_poly_object = [this](telestration::GraphicObjectType t, const std::vector<Vec2>& pts_px) {
                createEditorPolyObjectCommand(t, pts_px);
            };
            tele.on_move_object_delta = [this](const std::string& id, Vec2 delta) {
                if (auto* obj = editor_scene_graph_.findObject(id)) {
                    obj->offsetPosition(delta);
                }
            };
            tele.on_commit_object_edit = [this](
                const std::string& id,
                const nlohmann::json& before_json,
                const nlohmann::json& after_json
            ) {
                commitEditorObjectEditCommand(id, before_json, after_json);
            };
            tele.on_scene_committed = [this]() { persistEditorScene(); };
            tele.on_duplicate_object = [this](const std::string& id) { duplicateEditorObjectCommand(id); };
            tele.on_delete_object = [this](const std::string& id) { deleteEditorObjectCommand(id); };
            tele.on_correct_position = [this](const std::string& id) {
                if (editor_scene_graph_.findObject(id) != nullptr) {
                    is_correcting_position_ = true;
                    correcting_obj_id_ = id;
                    active_tool_ = DrawingTool::Select;
                    viewport_.cancelDraft();
                }
            };
            tele.is_correcting_position = &is_correcting_position_;
            tele.on_correct_position_click = [this](Vec2 clicked_video_px) {
                if (auto* obj = editor_scene_graph_.findObject(correcting_obj_id_)) {
                    if (obj->linked_entity_id.empty()) {
                        obj->linked_entity_id = "ent_" + obj->id;
                    }
                    const int64_t f_idx = static_cast<int64_t>(
                        (static_cast<double>(viewport_.currentTimeMs()) * std::max(1.0, viewport_.videoFps())) / 1000.0
                    );
                    auto& ed = entity_tracks_[obj->linked_entity_id];
                    ed.mutableTrack().entity_id = obj->linked_entity_id;
                    ed.mutableTrack().detached = false;
                    ed.correctPosition(f_idx, clicked_video_px, std::nullopt, viewport_.currentTimeMs());

                    telestration::EvaluationContext ectx;
                    ectx.scene_mode = editor_scene_graph_.scene().mode;
                    ectx.video_width = std::max(1, viewport_.videoFrameWidth());
                    ectx.video_height = std::max(1, viewport_.videoFrameHeight());
                    ectx.H_img_to_pitch = has_editor_homography_ ? &editor_H_img_to_pitch_ : nullptr;
                    ectx.H_pitch_to_img = has_editor_homography_ ? &editor_H_pitch_to_img_ : nullptr;
                    ectx.pitch = &editor_pitch_model_;

                    Vec2 native_pos = clicked_video_px;
                    if (!obj->usesScreenSpaceHandles() && ectx.has3DHomography()) {
                        if (const auto p = ectx.screenToPitch(clicked_video_px); p.has_value()) {
                            native_pos = *p;
                        }
                    }
                    obj->setControlHandle(0, native_pos, ectx);
                    persistEditorScene();
                    showToast(i18n_->tr("telestration.correct_position"), ToastKind::Success);
                }
                is_correcting_position_ = false;
                correcting_obj_id_.clear();
            };
            tele.on_toggle_manual_mode = [this](const std::string& id, bool enabled) {
                if (auto* obj = editor_scene_graph_.findObject(id)) {
                    if (enabled) {
                        if (!obj->linked_entity_id.empty()) {
                            entity_tracks_[obj->linked_entity_id].forgetPlayer();
                        }
                        obj->linked_entity_id.clear();
                    }
                    persistEditorScene();
                }
            };
            tele.on_save_as_state = [this](const std::string& id) {
                if (const auto* obj = editor_scene_graph_.findObject(id)) {
                    const std::string t_str = telestration::objectTypeToString(obj->object_type);
                    GraphicStatePreset p;
                    p.preset_id = t_str + "_quick_" + id;
                    p.name = "Saved " + t_str;
                    p.object_type = t_str;
                    p.style = obj->style.toJson();
                    (void)state_store_.saveState(p);
                    showToast(i18n_->tr("telestration.save_as_state"));
                }
            };
            tele.on_auto_detect_pitch = [this]() { autoDetectEditorPitch(); };
            tele.on_calibration_changed = [this]() { recomputeEditorHomography(); };
            tele.on_switch_pitch_blueprint = [this](const std::string& bp_id) { switchEditorPitchBlueprint(bp_id); };

            pollAsyncAiTracking();
            pollAsyncSinglePlayerTrack();
            const int64_t cur_vid_frame = static_cast<int64_t>(
                (static_cast<double>(viewport_.currentTimeMs()) * std::max(1.0, viewport_.videoFps())) / 1000.0
            );
            const std::vector<vision::TrackedObject>* cur_ai_dets = nullptr;
            if (tracking_ui_state_.show_ai_boxes && !ai_detected_per_frame_.empty()) {
                auto it = ai_detected_per_frame_.lower_bound(cur_vid_frame);
                if (it == ai_detected_per_frame_.end() && it != ai_detected_per_frame_.begin()) {
                    --it;
                }
                if (it != ai_detected_per_frame_.end() &&
                    std::llabs(it->first - cur_vid_frame) <= 3) {
                    cur_ai_dets = &it->second;
                }
            }
            tele.detected_players = cur_ai_dets;
            tele.on_click_detected_player = [this](const vision::TrackedObject& det) {
                attachToolToDetectedPlayer(det);
            };

            viewport_.render(
                theme_,
                *i18n_,
                [this]() { promptOpenVideoDialog(); },
                nullptr,
                &tele
            );
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();

        ImGui::SameLine(0.0f, 8.0f);

        // Right 290 px Object Inspector & Saved States
        ImGui::BeginChild("##EditorInspector", ImVec2(insp_w, top_h), ImGuiChildFlags_Border);
        {
            InspectorCallbacks insp_cb;
            insp_cb.on_scene_modified = [this]() { persistEditorScene(); };
            insp_cb.on_select_object = [this](const std::string& id) {
                selected_editor_obj_id_ = id;
                if (const auto* gobj = editor_scene_graph_.findObject(id)) {
                    const TimecodeMs tl_ms = mapSourceMsToTimeline(editor_sequence_, gobj->start_offset_ms);
                    timeline_panel_.setPlayheadMs(tl_ms);
                    updateViewportForTimelinePlayhead(tl_ms);
                    g_last_synced_vp_ms = viewport_.currentTimeMs();
                }
            };
            insp_cb.on_duplicate_object = [this](const std::string& id) { duplicateEditorObjectCommand(id); };
            insp_cb.on_delete_object = [this](const std::string& id) { deleteEditorObjectCommand(id); };
            insp_cb.on_start_player_tracking = [this](const std::string& id) {
                startSinglePlayerTrackAsync(id);
            };
            insp_cb.on_cancel_player_tracking = [this]() {
                cancelSinglePlayerTrack();
                cancelAutoTrackAllPlayers();
                showToast(i18n_->tr("telestration.tracking_canceled"), ToastKind::Info);
            };
            insp_cb.on_auto_track_all_players = [this]() {
                startAutoTrackAllPlayersAsync();
            };
            insp_cb.on_open_vision_settings = [this]() {
                openSettingsTab(3);
            };
            insp_cb.on_toggle_ai_boxes = [this](bool show) {
                tracking_ui_state_.show_ai_boxes = show;
            };
            insp_cb.on_correct_player_position = [this](const std::string& id) {
                if (editor_scene_graph_.findObject(id) != nullptr) {
                    is_correcting_position_ = true;
                    correcting_obj_id_ = id;
                    active_tool_ = DrawingTool::Select;
                    viewport_.cancelDraft();
                }
            };
            insp_cb.on_toggle_manual_mode = [this](const std::string& id, bool enabled) {
                if (auto* obj = editor_scene_graph_.findObject(id)) {
                    if (enabled && !obj->linked_entity_id.empty()) {
                        entity_tracks_[obj->linked_entity_id].forgetPlayer();
                    }
                    persistEditorScene();
                }
            };
            insp_cb.on_auto_sample_grass = [this]() { autoSampleEditorTurf(); };
            insp_cb.on_toast = [this](const std::string& msg) { showToast(msg, ToastKind::Success); };

            tracking_ui_state_.has_video = viewport_.hasVideo();
            inspector_panel_.render(
                theme_,
                *i18n_,
                editor_scene_graph_,
                state_store_,
                selected_editor_obj_id_,
                tracking_ui_state_,
                insp_cb
            );
        }
        ImGui::EndChild();

        // Interactive 6 px horizontal resizable Timeline Splitter with centered grab-pill
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 2.0f));
        const ImVec2 sp_pos = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##TimelineSplitter", ImVec2(avail.x, splitter_h));
        const bool sp_hovered = ImGui::IsItemHovered();
        const bool sp_active = ImGui::IsItemActive();
        if (sp_hovered || sp_active) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        }
        if (sp_active && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
            timeline_height_ = std::clamp(timeline_height_ - ImGui::GetIO().MouseDelta.y, min_tl_h, max_tl_h);
        }
        {
            ImDrawList* sdl = ImGui::GetWindowDrawList();
            const ImVec4 pill_col = (sp_hovered || sp_active) ? pal.accent : pal.border;
            const float pill_w = 44.0f;
            const float pill_h = 3.0f;
            const float pill_x = sp_pos.x + (avail.x - pill_w) * 0.5f;
            const float pill_y = sp_pos.y + (splitter_h - pill_h) * 0.5f;
            sdl->AddRectFilled(
                ImVec2(pill_x, pill_y),
                ImVec2(pill_x + pill_w, pill_y + pill_h),
                ThemePalette::toU32(pill_col),
                2.0f
            );
        }
        ImGui::PopStyleVar();

        // Bottom Interactive Multi-Track NLE Timeline (resizable 130..420 px)
        ImGui::BeginChild("##EditorTimeline", ImVec2(avail.x, timeline_height_), ImGuiChildFlags_Border);
        {
            const ImVec2 wp = ImGui::GetWindowPos();
            const ImVec2 ws = ImGui::GetWindowSize();
            tour_targets_.registerTarget("stop_frame_btn", wp, ImVec2(wp.x + ws.x, wp.y + ws.y));
            TimelinePanelCallbacks tl_cb;
            tl_cb.on_playhead_changed = [this](TimecodeMs tl_ms) {
                updateViewportForTimelinePlayhead(tl_ms);
                g_last_synced_vp_ms = viewport_.currentTimeMs();
            };
            tl_cb.on_open_render_dialog = [this]() {
                render_export_dialog_.openForMontage(
                    active_project_dir_.empty() ? paths_->projectsDir() : active_project_dir_
                );
            };
            tl_cb.on_export_single_clip = [this](const std::string& strip_id) {
                render_export_dialog_.openForSingleClip(
                    strip_id,
                    active_project_dir_.empty() ? paths_->projectsDir() : active_project_dir_
                );
            };
            tl_cb.on_toast = [this](const std::string& msg) {
                showToast(msg, false);
            };
            tl_cb.on_add_full_video = [this]() {
                ensureFullVideoOnTrack0(
                    editor_sequence_,
                    editor_scene_graph_,
                    timeline_panel_,
                    viewport_,
                    active_project_media_id_,
                    project_db_.isOpen() ? &project_db_ : nullptr,
                    true
                );
                timeline_panel_.setPlayheadMs(0);
                updateViewportForTimelinePlayhead(0);
                g_last_synced_vp_ms = viewport_.currentTimeMs();
                showToast(i18n_->tr("toasts.timeline_full_video_added"), ToastKind::Success);
            };
            tl_cb.on_go_to_tagging = [this]() {
                if (clip_manager_ && !clip_manager_->clips().empty()) {
                    appendClipsToEditorSequence();
                    g_timeline_manually_cleared = false;
                    showToast(i18n_->tr("toasts.clips_sent_to_timeline"), ToastKind::Success);
                } else {
                    active_tab_ = WorkspaceTab::Tagging;
                }
            };
            tl_cb.on_graphic_selected = [this](const std::string& obj_id) {
                selected_editor_obj_id_ = obj_id;
            };
            tl_cb.on_graphic_deleted = [this](const std::string& obj_id) {
                deleteEditorObjectCommand(obj_id);
            };
            tl_cb.on_scene_modified = [this]() {
                persistEditorScene();
            };
            tl_cb.on_timeline_cleared_by_user = []() {
                g_timeline_manually_cleared = true;
            };

            timeline_panel_.render(
                editor_sequence_,
                command_stack_,
                project_db_.isOpen() ? &project_db_ : nullptr,
                active_project_dir_,
                theme_,
                *i18n_,
                tl_cb,
                !settings_modal_.isOpen() && !render_export_dialog_.isOpen() && !command_palette_.isOpen(),
                &editor_scene_graph_,
                &selected_editor_obj_id_,
                viewport_.hasVideo(),
                match_scan_result_.excitement_curve.empty() ? nullptr : &match_scan_result_,
                viewport_.hasVideo() ? viewport_.durationMs() : 0
            );
        }
        ImGui::EndChild();
    }
    ImGui::End();

    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
}

void AppShell::renderWorkspaceBoard2D(float x, float y, float w, float h) {
    const ThemePalette& pal = theme_.palette();
    const UiMetrics& m = theme_.metrics();

    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.outer_margin, m.outer_margin));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, pal.bg_app);

    constexpr ImGuiWindowFlags kHostFlags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##WorkspaceBoard2D", nullptr, kHostFlags)) {
        renderWorkspaceHintBanner(theme_, *i18n_, 2, "hints.workspace_board2d");
        Board2DPanelCallbacks bcb;
        bcb.on_insert_into_timeline = [this](const board2d::BoardDocument& doc) {
            if (project_db_.isOpen()) {
                (void)doc.saveToDatabase(project_db_);
            }
            timeline::TimelineOperations ops(
                editor_sequence_,
                command_stack_,
                project_db_.isOpen() ? &project_db_ : nullptr
            );
            const auto res = board2d::BoardExporter::insertIntoTimeline(
                doc,
                editor_sequence_,
                ops,
                editor_sequence_.totalDurationMs()
            );
            if (res.ok()) {
                showToast(i18n_->tr("board2d.inserted_toast"), true);
            } else {
                showToast(res.error().message, false);
            }
        };
        bcb.on_export_mp4 = [this](const board2d::BoardDocument& doc) {
            const auto out_path = showWin32SaveDialog(
                L"MP4 Video (*.mp4)",
                L"*.mp4",
                L"mp4",
                doc.name.empty() ? "tactical_board" : doc.name
            );
            if (out_path.empty()) {
                return;
            }
            const auto res = board2d::BoardExporter::exportToMp4(
                doc,
                out_path,
                1280,
                720,
                doc.fps,
                hw_ != nullptr ? *hw_ : HardwareCapabilities{},
                settings_mgr_ != nullptr ? settings_mgr_->settings().encode_backend : "auto"
            );
            if (res.ok()) {
                showToast(i18n_->tr("board2d.exported_mp4_toast"), false);
            } else {
                showToast(i18n_->tr("board2d.export_failed_toast") + ": " + res.error().message, false);
            }
        };
        bcb.on_export_png = [this](const board2d::BoardDocument& doc, size_t step_idx) {
            const std::string stem = (doc.name.empty() ? "tactical_board" : doc.name) +
                "_step" + std::to_string(step_idx + 1);
            const auto out_path = showWin32SaveDialog(
                L"PNG Image (*.png)",
                L"*.png",
                L"png",
                stem
            );
            if (out_path.empty()) {
                return;
            }
            const auto res = board2d::BoardExporter::exportKeyframeToPng(
                doc,
                step_idx,
                out_path,
                1920,
                1080
            );
            if (res.ok()) {
                showToast(i18n_->tr("board2d.exported_png_toast"), false);
            } else {
                showToast(i18n_->tr("board2d.export_failed_toast") + ": " + res.error().message, false);
            }
        };
        bcb.on_delete_document = [this](const std::string& doc_id) {
            if (project_db_.isOpen()) {
                const auto res = project_db_.deleteBoard2dDocument(doc_id);
                if (!res.ok()) {
                    showToast("DB delete failed: " + res.error().message, false);
                }
            }
        };
        bcb.on_toast = [this](const std::string& msg) {
            showToast(msg, false);
        };

        board2d_panel_.render(
            board2d_documents_,
            command_stack_,
            project_db_.isOpen() ? &project_db_ : nullptr,
            theme_,
            *i18n_,
            w,
            h,
            bcb
        );
    }
    ImGui::End();

    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
}

void AppShell::renderWorkspaceReport(float x, float y, float w, float h) {
    const ThemePalette& pal = theme_.palette();
    const UiMetrics& m = theme_.metrics();

    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.outer_margin, m.outer_margin));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, pal.bg_app);

    constexpr ImGuiWindowFlags kHostFlags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##WorkspaceReport", nullptr, kHostFlags)) {
        renderWorkspaceHintBanner(theme_, *i18n_, 3, "hints.workspace_report");
        PdfReportPanelCallbacks rcb;
        rcb.video_frame_provider = [this](
            const report::ReportItem& item,
            int sw,
            int sh,
            std::vector<uint8_t>& out_rgba
        ) -> bool {
            if (!editor_sequence_.strips().empty()) {
                render::OffscreenRenderer off;
                if (off.initialize(shader_lib_, sw, sh).ok()) {
                    const auto rctx = buildOffscreenRenderContext();
                    const bool ok = off.renderFrameRgba(editor_sequence_, item.timeline_ms, rctx, out_rgba).ok();
                    off.shutdown();
                    if (ok && out_rgba.size() == static_cast<size_t>(sw) * static_cast<size_t>(sh) * 4u) {
                        return true;
                    }
                }
            }
            return false;
        };
        rcb.on_export_pdf_requested = [this](
            const report::ReportDataModel& model,
            const report::PdfReportConfig& base_cfg
        ) {
            const std::string stem = model.match.title.empty() ? "tactical_report" : model.match.title;
            const auto out_path = showWin32SaveDialog(
                L"PDF Document (*.pdf)",
                L"*.pdf",
                L"pdf",
                stem
            );
            if (out_path.empty()) {
                return;
            }
            report::PdfReportConfig cfg = base_cfg;
            cfg.assets_dir = paths_->assetsDir();
            cfg.locales_dir = paths_->localesDir();
            cfg.project_dir = active_project_dir_;

            render::OffscreenRenderer pdf_off;
            const bool off_ready = !editor_sequence_.strips().empty() &&
                pdf_off.initialize(shader_lib_, cfg.snapshot_options.width, cfg.snapshot_options.height).ok();
            const render::OffscreenRenderContext rctx = buildOffscreenRenderContext();
            if (off_ready) {
                cfg.snapshot_options.video_frame_provider = [&](
                    const report::ReportItem& it,
                    int sw,
                    int sh,
                    std::vector<uint8_t>& out_rgba
                ) -> bool {
                    if (sw != pdf_off.targetWidth() || sh != pdf_off.targetHeight()) {
                        return false;
                    }
                    return pdf_off.renderFrameRgba(editor_sequence_, it.timeline_ms, rctx, out_rgba).ok();
                };
            }

            const auto res = report::PdfReportWriter::generatePdf(
                model,
                cfg,
                out_path,
                project_db_.isOpen() ? &project_db_ : nullptr
            );
            if (off_ready) {
                pdf_off.shutdown();
            }

            if (res.ok()) {
                pdf_report_panel_.setLastExportedPdfPath(res.value().output_path);
                if (settings_mgr_ != nullptr) {
                    settings_mgr_->mutableSettings().report_language = cfg.output_language;
                }
                showToast(i18n_->tr("report.exported_toast"), false);
            } else {
                showToast(i18n_->tr("report.export_failed_toast") + ": " + res.error().message, false);
            }
        };
        rcb.on_toast = [this](const std::string& msg) {
            showToast(msg, false);
        };

        pdf_report_panel_.render(
            project_db_.isOpen() ? &project_db_ : nullptr,
            board2d_documents_,
            active_project_dir_,
            theme_,
            *i18n_,
            w,
            h,
            rcb
        );
    }
    ImGui::End();

    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
}

void AppShell::showToast(const std::string& message, bool show_undo) {
    showToast(message, show_undo ? ToastKind::Success : ToastKind::Info, show_undo);
}

void AppShell::showToast(const std::string& message, ToastKind kind, bool show_undo) {
    std::optional<ToastAction> act;
    if (show_undo && command_stack_.canUndo() && i18n_ != nullptr) {
        act = ToastAction{
            i18n_->tr("tagging.undo_action"),
            [this]() { executeUndoWithToast(); }
        };
    }
    toast_manager_.push(message, kind, ToastManager::kDefaultDurationSec, std::move(act));
}

void AppShell::renderToastOverlay(float viewport_w, float viewport_h) {
    toast_manager_.render(theme_, viewport_w, viewport_h, HardwareStatusBar::kHeightPx);
}

void AppShell::saveActiveProjectAndSettings() {
    if (project_db_.isOpen()) {
        (void)coding_board_.saveToDatabase(project_db_, true);
        persistEditorScene();
        (void)editor_sequence_.saveToDatabase(project_db_);
    }
    if (settings_mgr_ != nullptr && paths_ != nullptr) {
        (void)settings_mgr_->save(paths_->settingsPath());
        QuickStartModal::saveDismissedFlag(paths_->settingsPath(), g_hide_quick_start_pref);
    }
    showToast(i18n_->tr("toasts.project_saved"), ToastKind::Success);
}

void AppShell::executeUndoWithToast() {
    if (!command_stack_.canUndo()) {
        return;
    }
    const std::string lbl = command_stack_.undoLabel();
    if (command_stack_.undo()) {
        persistEditorScene();
        showToast(i18n_->tr("menus.edit_undo") + ": " + lbl, ToastKind::Info);
    }
}

void AppShell::executeRedoWithToast() {
    if (!command_stack_.canRedo()) {
        return;
    }
    const std::string lbl = command_stack_.redoLabel();
    if (command_stack_.redo()) {
        persistEditorScene();
        showToast(i18n_->tr("menus.edit_redo") + ": " + lbl, ToastKind::Info);
    }
}

void AppShell::renderAboutModal() {
    if (!about_modal_open_) {
        return;
    }
    const ThemePalette& pal = theme_.palette();
    const std::string popup_id = i18n_->tr("about.title") + "###AboutModal";
    if (about_popup_req_) {
        ImGui::OpenPopup(popup_id.c_str());
        about_popup_req_ = false;
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(450.0f, 300.0f), ImGuiCond_Always);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, pal.bg_panel);
    ImGui::PushStyleColor(ImGuiCol_Border, pal.border);

    bool open_flag = about_modal_open_;
    if (ImGui::BeginPopupModal(popup_id.c_str(), &open_flag,
                               ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
        ImGui::PushFont(theme_.fontPanelTitle());
        ImGui::TextColored(pal.text_primary, "Replaylark v1.2.0");
        ImGui::PopFont();
        ImGui::TextWrapped("%s", i18n_->tr("app.tagline").c_str());
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        if (hw_ != nullptr) {
            ImGui::TextColored(pal.text_secondary, "%s: %s",
                               i18n_->tr("settings.diagnostics.gpu_name").c_str(),
                               hw_->selected_gpu.name.c_str());
            ImGui::TextColored(pal.text_secondary, "%s: Tier %d (%s)",
                               i18n_->tr("settings.diagnostics.hardware_tier").c_str(),
                               static_cast<int>(hw_->tier), hardwareTierToString(hw_->tier));
        }
        ImGui::Spacing();
        ImGui::TextColored(pal.text_primary, "%s", i18n_->tr("about.shortcuts_heading").c_str());
        ImGui::TextColored(pal.text_secondary, "  %s", i18n_->tr("about.shortcut_space").c_str());
        ImGui::TextColored(pal.text_secondary, "  %s", i18n_->tr("about.shortcut_arrows").c_str());
        ImGui::TextColored(pal.text_secondary, "  %s", i18n_->tr("about.shortcut_undo_redo").c_str());
        ImGui::TextColored(pal.text_secondary, "  %s", i18n_->tr("about.shortcut_save").c_str());
        ImGui::TextColored(pal.text_secondary, "  %s", i18n_->tr("about.shortcut_dual").c_str());

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        pushAccentButton(pal);
        if (ImGui::Button((i18n_->tr("common.close") + "##AboutCloseBtn").c_str(), ImVec2(110.0f, 28.0f))) {
            about_modal_open_ = false;
            ImGui::CloseCurrentPopup();
        }
        popAccentButton();
        ImGui::EndPopup();
    } else {
        about_modal_open_ = false;
    }
    ImGui::PopStyleColor(2);
}

void AppShell::presentDualScreenFrame() {
    if (!dual_screen_presenter_.isOpen()) {
        dual_screen_active_ = false;
        return;
    }

    if (!ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        closeDualScreenPresenter();
        return;
    }

    const bool was_open = dual_screen_presenter_.isOpen();
    GLuint tex_id = 0;
    int tex_w = 0;
    int tex_h = 0;

    if (active_tab_ == WorkspaceTab::Board2D && !board2d_documents_.empty()) {
        const size_t doc_idx = std::min(board2d_panel_.activeDocIndex(), board2d_documents_.size() - 1);
        const auto& doc = board2d_documents_[doc_idx];
        const TimecodeMs sample_ms = board2d_panel_.isPlaying()
            ? board2d_panel_.playheadMs()
            : doc.keyframeStartMs(board2d_panel_.activeStepIndex());
        constexpr int kBoardW = 1280;
        constexpr int kBoardH = 720;
        if (board2d::BoardExporter::renderFrameToRgba(
                doc, sample_ms, kBoardW, kBoardH, board2d_preview_rgba_, true).ok()) {
            if (!board2d_presenter_tex_.valid() ||
                board2d_presenter_tex_.width() != kBoardW ||
                board2d_presenter_tex_.height() != kBoardH) {
                GLuint id = 0;
                glGenTextures(1, &id);
                board2d_presenter_tex_.assign(id, kBoardW, kBoardH);
                glBindTexture(GL_TEXTURE_2D, id);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, kBoardW, kBoardH, 0, GL_RGBA, GL_UNSIGNED_BYTE, board2d_preview_rgba_.data());
            } else {
                glBindTexture(GL_TEXTURE_2D, board2d_presenter_tex_.id());
                glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kBoardW, kBoardH, GL_RGBA, GL_UNSIGNED_BYTE, board2d_preview_rgba_.data());
            }
            glBindTexture(GL_TEXTURE_2D, 0);
            tex_id = board2d_presenter_tex_.id();
            tex_w = kBoardW;
            tex_h = kBoardH;
        }
    } else if (viewport_.hasVideo() || viewport_.hasOverrideFrame()) {
        tex_id = viewport_.outputTextureId();
        tex_w = viewport_.videoFrameWidth();
        tex_h = viewport_.videoFrameHeight();
    }

    dual_screen_presenter_.presentFrame(tex_id, tex_w, tex_h);
    if (was_open && !dual_screen_presenter_.isOpen()) {
        if (dual_screen_presenter_.wasHotUnplugged()) {
            showToast(i18n_->tr("dual_screen.hot_unplug_toast"), ToastKind::Warning);
        } else {
            showToast(i18n_->tr("toasts.dual_screen_closed"), ToastKind::Info);
        }
    }
    dual_screen_active_ = dual_screen_presenter_.isOpen();
}

void AppShell::handleTaggingHotkeys() {
    const ImGuiIO& io = ImGui::GetIO();
    const bool other_modal_open =
        settings_modal_.isOpen() ||
        g_quick_start_modal.isOpen() ||
        new_project_modal_open_ ||
        relink_modal_open_ ||
        about_modal_open_ ||
        render_export_dialog_.isOpen() ||
        (!command_palette_.isOpen() && ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId));

    // Global Ctrl+K Quick Action & Clip Palette toggle.
    if (io.KeyCtrl && !io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_K, false)) {
        if (command_palette_.isOpen()) {
            command_palette_.close();
        } else if (!other_modal_open) {
            command_palette_.open();
        }
        return;
    }

    const bool modal_open = other_modal_open || command_palette_.isOpen();

    // Global F11 Dual-Screen Presenter toggle & Ctrl+, Studio Settings shortcut.
    if (!io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_F11, false)) {
        (void)toggleDualScreenPresenter();
    }
    if (!io.WantTextInput && io.KeyCtrl && !io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_Comma, false)) {
        settings_modal_.open();
    }

    // Global Ctrl+1..4 workspace switcher outside modals/text inputs.
    if (!io.WantTextInput && !modal_open && io.KeyCtrl && !io.KeyAlt) {
        if (ImGui::IsKeyPressed(ImGuiKey_1, false)) active_tab_ = WorkspaceTab::Tagging;
        else if (ImGui::IsKeyPressed(ImGuiKey_2, false)) active_tab_ = WorkspaceTab::VideoEditor;
        else if (ImGui::IsKeyPressed(ImGuiKey_3, false)) active_tab_ = WorkspaceTab::Board2D;
        else if (ImGui::IsKeyPressed(ImGuiKey_4, false)) active_tab_ = WorkspaceTab::PdfReport;
    }

    const HotkeyContextMode mode =
        io.WantTextInput
            ? HotkeyContextMode::TextInputFocused
            : (active_tab_ == WorkspaceTab::Tagging
                   ? HotkeyContextMode::Tagging
                   : HotkeyContextMode::Editor);

    auto dispatchKey = [&](const std::string& key_name) {
        HotkeyInput in;
        in.key = key_name;
        in.ctrl = io.KeyCtrl;
        in.alt = io.KeyAlt;
        in.shift = io.KeyShift;
        in.want_text_input = io.WantTextInput;
        in.modal_open = modal_open;

        const HotkeyDispatchResult res = hotkey_router_.routeKey(in, mode, coding_board_);
        switch (res.action) {
            case HotkeyActionKind::EditUndo:
                executeUndoWithToast();
                break;
            case HotkeyActionKind::EditRedo:
                executeRedoWithToast();
                break;
            case HotkeyActionKind::FileSave:
                saveActiveProjectAndSettings();
                break;
            case HotkeyActionKind::TransportPlayPause:
                if (active_tab_ == WorkspaceTab::Tagging) viewport_.togglePlayPause();
                break;
            case HotkeyActionKind::TransportStepBack:
                if (active_tab_ == WorkspaceTab::Tagging) viewport_.stepFrame(-1);
                break;
            case HotkeyActionKind::TransportStepForward:
                if (active_tab_ == WorkspaceTab::Tagging) viewport_.stepFrame(1);
                break;
            case HotkeyActionKind::TransportShuttleReverse:
                if (active_tab_ == WorkspaceTab::Tagging) viewport_.jumpSeconds(-5.0);
                break;
            case HotkeyActionKind::TransportShuttleForward:
                if (active_tab_ == WorkspaceTab::Tagging) viewport_.jumpSeconds(5.0);
                break;
            case HotkeyActionKind::TriggerTagButton:
                if (active_tab_ == WorkspaceTab::Tagging &&
                    !coding_board_panel_.isEditingBoard() &&
                    viewport_.hasVideo()) {
                    CodingBoardPanelCallbacks cb;
                    cb.on_toast = [this](const std::string& msg, bool show_undo) {
                        showToast(msg, show_undo);
                    };
                    (void)coding_board_panel_.triggerButton(
                        coding_board_,
                        clip_manager_.get(),
                        res.button_id,
                        viewport_.currentTimeMs(),
                        viewport_.durationMs(),
                        *i18n_,
                        cb
                    );
                }
                break;
            case HotkeyActionKind::None:
            case HotkeyActionKind::Blocked:
                break;
        }
    };

    if (ImGui::IsKeyPressed(ImGuiKey_Space, false)) dispatchKey("Space");
    if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, true)) dispatchKey("Left");
    if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, true)) dispatchKey("Right");

    for (int k = 0; k < 26; ++k) {
        const ImGuiKey key = static_cast<ImGuiKey>(ImGuiKey_A + k);
        if (ImGui::IsKeyPressed(key, false)) {
            dispatchKey(std::string(1, static_cast<char>('A' + k)));
        }
    }
    for (int d = 0; d < 10; ++d) {
        const ImGuiKey key = static_cast<ImGuiKey>(ImGuiKey_0 + d);
        if (ImGui::IsKeyPressed(key, false)) {
            dispatchKey(std::string(1, static_cast<char>('0' + d)));
        }
    }
}

void AppShell::pollAsyncProjectCreation() {
    if (!np_creating_async_ || !np_create_future_.valid()) {
        return;
    }
    if (np_create_future_.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        return;
    }
    np_creating_async_ = false;
    const auto res = np_create_future_.get();
    if (!res.ok()) {
        np_error_msg_ = res.error().message;
        return;
    }
    new_project_modal_open_ = false;
    (void)openExistingProjectDir(res.value());
}

void AppShell::renderNewProjectModal() {
    if (!new_project_modal_open_) {
        return;
    }

    const ThemePalette& pal = theme_.palette();
    const std::string popup_id = i18n_->tr("tagging.new_project_title") + "###NewProjectModal";
    if (new_project_popup_req_) {
        ImGui::OpenPopup(popup_id.c_str());
        new_project_popup_req_ = false;
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(480.0f, 330.0f), ImGuiCond_Always);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, pal.panel);
    ImGui::PushStyleColor(ImGuiCol_Border, pal.hairline);

    bool open_flag = new_project_modal_open_;
    if (ImGui::BeginPopupModal(popup_id.c_str(), &open_flag,
                               ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
        ImGui::BeginDisabled(np_creating_async_);

        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint(
            (i18n_->tr("tagging.project_title") + "##np_title").c_str(),
            i18n_->tr("app.untitled_project").c_str(),
            np_title_buf_,
            sizeof(np_title_buf_)
        );
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint(
            (i18n_->tr("tagging.home_team") + "##np_home").c_str(),
            i18n_->tr("tagging.home_team").c_str(),
            np_home_buf_,
            sizeof(np_home_buf_)
        );
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint(
            (i18n_->tr("tagging.away_team") + "##np_away").c_str(),
            i18n_->tr("tagging.away_team").c_str(),
            np_away_buf_,
            sizeof(np_away_buf_)
        );
        ImGui::SetNextItemWidth(160.0f);
        ImGui::InputText((i18n_->tr("tagging.match_date") + "##np_date").c_str(),
                         np_date_buf_, sizeof(np_date_buf_));

        ImGui::Spacing();
        const std::string vid_display = np_video_path_.empty()
            ? "-"
            : PortablePaths::wideToUtf8(np_video_path_.filename().wstring());
        ImGui::Text("%s: %s", i18n_->tr("tagging.video_file").c_str(), vid_display.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton((i18n_->tr("tagging.browse") + "##np_browse").c_str())) {
            const auto picked = gl_ctx_.showOpenVideoDialog();
            if (!picked.empty()) {
                np_video_path_ = picked;
            }
        }

        const std::string b0 = i18n_->tr("tagging.template_pro");
        const std::string b1 = i18n_->tr("tagging.template_youth");
        const char* board_items[2] = {b0.c_str(), b1.c_str()};
        ImGui::SetNextItemWidth(220.0f);
        ImGui::Combo((i18n_->tr("tagging.template") + "##np_tpl").c_str(),
                     &np_board_idx_, board_items, 2);

        ImGui::EndDisabled();

        if (np_creating_async_) {
            ImGui::Spacing();
            const float prog = 0.25f + 0.5f * std::abs(std::sin(static_cast<float>(ImGui::GetTime()) * 2.0f));
            ImGui::ProgressBar(prog, ImVec2(-1.0f, 18.0f), i18n_->tr("tagging.indexing_media").c_str());
        }

        if (!np_error_msg_.empty()) {
            ImGui::Spacing();
            ImGui::TextColored(pal.negative, "%s", np_error_msg_.c_str());
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        if (ImGui::Button((i18n_->tr("common.cancel") + "##np_cancel").c_str(), ImVec2(100.0f, 28.0f)) &&
            !np_creating_async_) {
            ImGui::CloseCurrentPopup();
            new_project_modal_open_ = false;
        }
        ImGui::SameLine();
        const bool can_create = !np_creating_async_ && np_title_buf_[0] != '\0' && !np_video_path_.empty();
        ImGui::BeginDisabled(!can_create);
        pushAccentButton(pal);
        if (ImGui::Button((i18n_->tr("tagging.create_project") + "##np_create").c_str(), ImVec2(150.0f, 28.0f))) {
            np_error_msg_.clear();
            np_creating_async_ = true;
            const std::filesystem::path projects_root = paths_->projectsDir();
            const std::filesystem::path boards_dir = paths_->assetsDir() / L"templates" / L"coding_boards";
            const std::string title = np_title_buf_;
            const std::string home = (np_home_buf_[0] != '\0') ? std::string(np_home_buf_) : i18n_->tr("tagging.home_team");
            const std::string away = (np_away_buf_[0] != '\0') ? std::string(np_away_buf_) : i18n_->tr("tagging.away_team");
            const std::string date = np_date_buf_;
            const std::filesystem::path video_path = np_video_path_;
            const std::string tpl_file = (np_board_idx_ == 1) ? "Simple_Youth.json" : "Pro_Tactical.json";

            np_create_future_ = std::async(
                std::launch::async,
                [projects_root, boards_dir, title, home, away, date, video_path, tpl_file]()
                    -> Result<std::filesystem::path> {
                    ProjectDatabase temp_db;
                    const auto res = ProjectSession::createMatchProject(
                        temp_db,
                        projects_root,
                        title,
                        video_path,
                        boards_dir,
                        tpl_file
                    );
                    if (!res.ok()) {
                        return Result<std::filesystem::path>::failure(
                            res.error().code,
                            res.error().message
                        );
                    }
                    (void)temp_db.updateProjectMeta("home_team", home);
                    (void)temp_db.updateProjectMeta("away_team", away);
                    (void)temp_db.updateProjectMeta("match_date", date);
                    (void)temp_db.connection().exec("PRAGMA wal_checkpoint(TRUNCATE);");
                    const std::filesystem::path dir = res.value().project_dir;
                    temp_db.close();
                    return Result<std::filesystem::path>::success(dir);
                }
            );
        }
        popAccentButton();
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !can_create) {
            ImGui::SetTooltip("%s", i18n_->tr("tooltips.fill_project_title_video").c_str());
        }

        ImGui::EndPopup();
    } else if (!np_creating_async_) {
        new_project_modal_open_ = false;
    }

    ImGui::PopStyleColor(2);
}

void AppShell::renderRelinkVideoModal() {
    if (!relink_modal_open_) {
        return;
    }

    const ThemePalette& pal = theme_.palette();
    const std::string popup_id = i18n_->tr("tagging.relink_title") + "###RelinkVideoModal";
    if (relink_popup_req_) {
        ImGui::OpenPopup(popup_id.c_str());
        relink_popup_req_ = false;
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(480.0f, 210.0f), ImGuiCond_Always);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, pal.panel);
    ImGui::PushStyleColor(ImGuiCol_Border, pal.warning);

    bool open_flag = relink_modal_open_;
    if (ImGui::BeginPopupModal(popup_id.c_str(), &open_flag,
                               ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
        ImGui::TextWrapped("%s", i18n_->tr("tagging.relink_desc").c_str());
        ImGui::Spacing();
        ImGui::TextColored(
            pal.muted,
            "%s",
            PortablePaths::wideToUtf8(relink_missing_path_.wstring()).c_str()
        );
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        pushAccentButton(pal);
        if (ImGui::Button((i18n_->tr("tagging.relink_button") + "##rl_pick").c_str(), ImVec2(170.0f, 28.0f))) {
            const auto picked = gl_ctx_.showOpenVideoDialog();
            if (!picked.empty() && project_db_.isOpen() && !active_project_media_id_.empty()) {
                const auto rl = ProjectSession::relinkMediaAsset(
                    project_db_,
                    active_project_dir_,
                    active_project_media_id_,
                    picked
                );
                if (rl.ok()) {
                    opened_video_path_ = picked;
                    (void)viewport_.openVideo(
                        picked,
                        *hw_,
                        settings_mgr_->settings(),
                        paths_->cacheDir()
                    );
                    if (clip_manager_ && viewport_.durationMs() > 0) {
                        clip_manager_->setMediaDurationMs(viewport_.durationMs());
                    }
                    clip_list_panel_.setActiveVideoSource(picked, paths_->cacheDir());
                    ImGui::CloseCurrentPopup();
                    relink_modal_open_ = false;
                }
            }
        }
        popAccentButton();

        ImGui::SameLine(0.0f, 10.0f);
        if (ImGui::Button((i18n_->tr("tagging.continue_without_video") + "##rl_skip").c_str(), ImVec2(180.0f, 28.0f))) {
            ImGui::CloseCurrentPopup();
            relink_modal_open_ = false;
        }
        ImGui::EndPopup();
    } else {
        relink_modal_open_ = false;
    }

    ImGui::PopStyleColor(2);
}

void AppShell::promptOpenProjectDialog() {
    wchar_t file_buf[1024] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = L"Replaylark Project (project.db)\0project.db;*.db\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = static_cast<DWORD>(std::size(file_buf));
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

    if (::GetOpenFileNameW(&ofn) != FALSE) {
        const std::filesystem::path db_file(file_buf);
        (void)openExistingProjectDir(db_file.parent_path());
    }
}

void AppShell::promptImportSportscodeXml() {
    if (!clip_manager_ || active_project_media_id_.empty()) {
        return;
    }

    wchar_t file_buf[1024] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = L"Sportscode XML (*.xml)\0*.xml\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = static_cast<DWORD>(std::size(file_buf));
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

    if (::GetOpenFileNameW(&ofn) == FALSE) {
        return;
    }

    const auto imp_res = XmlInterchange::importSportscodeXml(std::filesystem::path(file_buf));
    if (!imp_res.ok() || imp_res.value().empty()) {
        showToast(i18n_->tr("tagging.import_xml_error"), false);
        return;
    }

    std::vector<TaggedClip> mapped;
    mapped.reserve(imp_res.value().size());
    for (const auto& row : imp_res.value()) {
        mapped.push_back(TaggedClip::fromRow(row));
    }

    const auto batch_res = clip_manager_->importClipsBatch(std::move(mapped));
    if (!batch_res.ok()) {
        showToast(batch_res.error().message, false);
        return;
    }

    showToast(
        i18n_->tr("tagging.import_xml_success") + " (" + std::to_string(batch_res.value()) + ")",
        true
    );
}

void AppShell::promptExportInterchange(bool is_xml, bool selected_only) {
    if (!clip_manager_) {
        return;
    }

    std::vector<TaggedClipRow> rows;
    if (selected_only) {
        for (const auto& id : clip_manager_->selectedClipIds()) {
            if (const auto c = clip_manager_->findClipById(id); c.has_value()) {
                rows.push_back(c->toRow());
            }
        }
    } else {
        rows.reserve(clip_manager_->clips().size());
        for (const auto& c : clip_manager_->clips()) {
            rows.push_back(c.toRow());
        }
    }

    if (rows.empty()) {
        showToast(i18n_->tr("toasts.no_clips_to_export"), ToastKind::Warning);
        return;
    }

    const std::string stem = active_project_dir_.empty()
        ? "replaylark_clips"
        : PortablePaths::wideToUtf8(active_project_dir_.filename().wstring());

    const std::filesystem::path out_path = is_xml
        ? showWin32SaveDialog(L"Sportscode XML (*.xml)", L"*.xml", L"xml", stem + ".xml")
        : showWin32SaveDialog(L"CSV File (*.csv)", L"*.csv", L"csv", stem + ".csv");

    if (out_path.empty()) {
        return;
    }

    const auto res = is_xml
        ? XmlInterchange::exportSportscodeXml(rows, out_path)
        : XmlInterchange::exportClipsCsv(rows, out_path);

    if (res.ok()) {
        showToast(i18n_->tr("tagging.export_success"), false);
    } else {
        showToast(res.error().message, false);
    }
}

namespace {

class AddGraphicObjectCommand final : public ICommand {
public:
    AddGraphicObjectCommand(
        telestration::SceneGraph& sg,
        std::string& selected_id,
        nlohmann::json obj_json
    ) : sg_(sg), selected_id_(selected_id), obj_json_(std::move(obj_json)) {}

    void execute() override {
        if (auto obj = telestration::GraphicObject::fromJson(obj_json_)) {
            const std::string id = obj->id;
            sg_.addObject(std::move(obj));
            selected_id_ = id;
        }
    }

    void undo() override {
        const std::string id = obj_json_.value("id", std::string{});
        (void)sg_.removeObject(id);
        if (selected_id_ == id) {
            selected_id_.clear();
        }
    }

    std::string label() const override { return "Add Graphic Object"; }

private:
    telestration::SceneGraph& sg_;
    std::string& selected_id_;
    nlohmann::json obj_json_;
};

class DeleteGraphicObjectCommand final : public ICommand {
public:
    DeleteGraphicObjectCommand(
        telestration::SceneGraph& sg,
        std::string& selected_id,
        nlohmann::json obj_json
    ) : sg_(sg), selected_id_(selected_id), obj_json_(std::move(obj_json)) {}

    void execute() override {
        const std::string id = obj_json_.value("id", std::string{});
        (void)sg_.removeObject(id);
        if (selected_id_ == id) {
            selected_id_.clear();
        }
    }

    void undo() override {
        if (auto obj = telestration::GraphicObject::fromJson(obj_json_)) {
            const std::string id = obj->id;
            sg_.addObject(std::move(obj));
            selected_id_ = id;
        }
    }

    std::string label() const override { return "Delete Graphic Object"; }

private:
    telestration::SceneGraph& sg_;
    std::string& selected_id_;
    nlohmann::json obj_json_;
};

class ModifyGraphicObjectCommand final : public ICommand {
public:
    ModifyGraphicObjectCommand(
        telestration::SceneGraph& sg,
        std::string& selected_id,
        nlohmann::json before_json,
        nlohmann::json after_json
    ) : sg_(sg),
        selected_id_(selected_id),
        before_json_(std::move(before_json)),
        after_json_(std::move(after_json)) {}

    void execute() override { apply(after_json_); }
    void undo() override { apply(before_json_); }
    std::string label() const override { return "Modify Graphic Object"; }

private:
    void apply(const nlohmann::json& j) {
        const std::string id = j.value("id", std::string{});
        if (auto* obj = sg_.findObject(id)) {
            if (j.contains("style")) {
                obj->style = telestration::StyleProps::fromJson(j["style"]);
            }
            if (j.contains("geometry")) {
                (void)obj->deserializeGeometry(j["geometry"]);
            }
            selected_id_ = id;
        }
    }

    telestration::SceneGraph& sg_;
    std::string& selected_id_;
    nlohmann::json before_json_;
    nlohmann::json after_json_;
};

} // namespace

void AppShell::commitEditorObjectEditCommand(
    const std::string& /*obj_id*/,
    const nlohmann::json& before_json,
    const nlohmann::json& after_json
) {
    command_stack_.pushAndExecute(
        std::make_unique<ModifyGraphicObjectCommand>(
            editor_scene_graph_,
            selected_editor_obj_id_,
            before_json,
            after_json
        )
    );
    persistEditorScene();
}

void AppShell::createEditorPolyObjectCommand(
    telestration::GraphicObjectType type,
    const std::vector<Vec2>& points_px
) {
    if (points_px.size() < 2) {
        return;
    }
    const bool use_3d = (editor_scene_graph_.scene().mode != telestration::DrawMode::Static) &&
                        has_editor_homography_;
    auto toCoord = [&](Vec2 px) -> Vec2 {
        if (use_3d) {
            const auto p = vision::HomographySolver::imageToPitch(editor_H_img_to_pitch_, px);
            if (p.has_value()) {
                return *p;
            }
        }
        return px;
    };

    const std::string new_id = "gobj_" + std::to_string(next_editor_obj_counter_++);
    const int64_t t_ms = std::max<int64_t>(0, viewport_.currentTimeMs());

    std::unique_ptr<telestration::GraphicObject> obj;
    if (type == telestration::GraphicObjectType::ZonePolygon) {
        if (points_px.size() < 3) {
            return;
        }
        auto z = std::make_unique<telestration::ZonePolygonObject>();
        z->points.clear();
        z->points.reserve(points_px.size());
        for (const auto& px : points_px) {
            z->points.push_back(toCoord(px));
        }
        obj = std::move(z);
    } else if (type == telestration::GraphicObjectType::ConnectedLine) {
        auto cl = std::make_unique<telestration::ConnectedLineObject>();
        cl->nodes.clear();
        cl->nodes.reserve(points_px.size());
        for (const auto& px : points_px) {
            cl->nodes.push_back(telestration::ConnectedNode{toCoord(px), ""});
        }
        obj = std::move(cl);
    } else {
        return;
    }

    obj->id = new_id;
    obj->start_offset_ms = t_ms;
    obj->duration_ms = 4000;
    obj->z_order = static_cast<int>(editor_scene_graph_.objects().size());

    const std::string t_str = telestration::objectTypeToString(type);
    if (StatePresetStore::isValidObjectType(t_str)) {
        const auto def_st = state_store_.getDefaultState(t_str);
        if (def_st.ok()) {
            obj->applyStyleJson(def_st.value());
        }
    }

    if (viewport_.hasVideo() && !sequenceHasTrack0Video(editor_sequence_)) {
        ensureFullVideoOnTrack0(
            editor_sequence_,
            editor_scene_graph_,
            timeline_panel_,
            viewport_,
            active_project_media_id_,
            project_db_.isOpen() ? &project_db_ : nullptr,
            true
        );
    }

    command_stack_.pushAndExecute(
        std::make_unique<AddGraphicObjectCommand>(editor_scene_graph_, selected_editor_obj_id_, obj->toJson())
    );
    track0_is_auto_full_placeholder_ = false;
    persistEditorScene();
    markTourStepCompleted(2);
    showToast(
        i18n_->tr("toasts.graphic_added") + " (" + localizedObjectTypeName(type, *i18n_) + ")",
        ToastKind::Success,
        true
    );
}

void AppShell::createEditorObjectCommand(
    telestration::GraphicObjectType type,
    Vec2 start_px,
    Vec2 end_px
) {
    const bool use_3d = (editor_scene_graph_.scene().mode != telestration::DrawMode::Static) &&
                        has_editor_homography_;
    auto toCoord = [&](Vec2 px) -> Vec2 {
        if (use_3d) {
            const auto p = vision::HomographySolver::imageToPitch(editor_H_img_to_pitch_, px);
            if (p.has_value()) {
                return *p;
            }
        }
        return px;
    };

    const Vec2 a = toCoord(start_px);
    const Vec2 b = toCoord(end_px);
    const float drag_px = std::hypot(end_px.x - start_px.x, end_px.y - start_px.y);
    const std::string new_id = "gobj_" + std::to_string(next_editor_obj_counter_++);
    const int64_t t_ms = std::max<int64_t>(0, viewport_.currentTimeMs());

    std::unique_ptr<telestration::GraphicObject> obj;
    switch (type) {
        case telestration::GraphicObjectType::PlayerRing: {
            auto r = std::make_unique<telestration::PlayerRingObject>();
            r->center = a;
            obj = std::move(r);
            break;
        }
        case telestration::GraphicObjectType::Spotlight: {
            auto s = std::make_unique<telestration::SpotlightObject>();
            s->center = a;
            obj = std::move(s);
            break;
        }
        case telestration::GraphicObjectType::ArrowPath: {
            auto ar = std::make_unique<telestration::ArrowPathObject>();
            ar->start_pt = a;
            ar->end_pt = (drag_px > 6.0f && std::hypot(b.x - a.x, b.y - a.y) > 0.5f)
                ? b
                : Vec2{a.x + (use_3d ? 10.0f : 90.0f), a.y};
            obj = std::move(ar);
            break;
        }
        case telestration::GraphicObjectType::ZonePolygon: {
            auto z = std::make_unique<telestration::ZonePolygonObject>();
            const float dx = std::max(use_3d ? 6.0f : 60.0f, std::abs(b.x - a.x));
            const float dy = std::max(use_3d ? 4.0f : 40.0f, std::abs(b.y - a.y));
            z->points = {
                a,
                Vec2{a.x + dx, a.y},
                Vec2{a.x + dx, a.y + dy},
                Vec2{a.x, a.y + dy}
            };
            obj = std::move(z);
            break;
        }
        case telestration::GraphicObjectType::RulerMeasure: {
            auto rl = std::make_unique<telestration::RulerMeasureObject>();
            rl->point_a = a;
            rl->point_b = (drag_px > 6.0f && std::hypot(b.x - a.x, b.y - a.y) > 0.5f)
                ? b
                : Vec2{a.x + (use_3d ? 12.0f : 110.0f), a.y};
            obj = std::move(rl);
            break;
        }
        case telestration::GraphicObjectType::OffsideLine: {
            auto of = std::make_unique<telestration::OffsideLineObject>();
            of->defender_x_m = b.x;
            of->manual_mode = true;
            obj = std::move(of);
            break;
        }
        case telestration::GraphicObjectType::ConnectedLine: {
            auto cl = std::make_unique<telestration::ConnectedLineObject>();
            const float step = use_3d ? 8.0f : 70.0f;
            cl->nodes = {
                {a, ""},
                {Vec2{a.x, a.y + step}, ""},
                {Vec2{a.x, a.y + step * 2.0f}, ""}
            };
            obj = std::move(cl);
            break;
        }
        case telestration::GraphicObjectType::TextCallout: {
            auto tc = std::make_unique<telestration::TextCalloutObject>();
            tc->position_px = end_px;
            obj = std::move(tc);
            break;
        }
    }

    if (!obj) {
        return;
    }
    obj->id = new_id;
    obj->start_offset_ms = t_ms;
    obj->duration_ms = 4000;
    obj->z_order = static_cast<int>(editor_scene_graph_.objects().size());

    const std::string t_str = telestration::objectTypeToString(type);
    if (StatePresetStore::isValidObjectType(t_str)) {
        const auto def_st = state_store_.getDefaultState(t_str);
        if (def_st.ok()) {
            obj->applyStyleJson(def_st.value());
        }
    }

    // Apply dragged radius for PlayerRing / Spotlight when the user dragged outward (> 6 px).
    if (drag_px > 6.0f &&
        (type == telestration::GraphicObjectType::PlayerRing ||
         type == telestration::GraphicObjectType::Spotlight)) {
        if (use_3d) {
            const float r_m = std::hypot(b.x - a.x, b.y - a.y);
            obj->style.diameter_m = std::clamp(2.0f * r_m, 0.5f, 25.0f);
        } else {
            const float scale = (type == telestration::GraphicObjectType::PlayerRing) ? 14.0f : 15.0f;
            obj->style.diameter_m = std::clamp(drag_px / scale, 0.5f, 25.0f);
        }
    }

    // Auto-ensure Track 0 has the active video clip so the drawn object immediately appears on
    // Track 3 (Telestration) or Track 4 (Text / Logo) and binds to the active clip.
    if (viewport_.hasVideo() && !sequenceHasTrack0Video(editor_sequence_)) {
        ensureFullVideoOnTrack0(
            editor_sequence_,
            editor_scene_graph_,
            timeline_panel_,
            viewport_,
            active_project_media_id_,
            project_db_.isOpen() ? &project_db_ : nullptr,
            true
        );
    }

    command_stack_.pushAndExecute(
        std::make_unique<AddGraphicObjectCommand>(editor_scene_graph_, selected_editor_obj_id_, obj->toJson())
    );
    track0_is_auto_full_placeholder_ = false;
    persistEditorScene();
    markTourStepCompleted(2);
    showToast(
        i18n_->tr("toasts.graphic_added") + " (" + localizedObjectTypeName(type, *i18n_) + ")",
        ToastKind::Success,
        true
    );
}

void AppShell::deleteEditorObjectCommand(const std::string& obj_id) {
    const auto* existing = editor_scene_graph_.findObject(obj_id);
    if (existing == nullptr) {
        return;
    }
    command_stack_.pushAndExecute(
        std::make_unique<DeleteGraphicObjectCommand>(editor_scene_graph_, selected_editor_obj_id_, existing->toJson())
    );
    persistEditorScene();
    showToast(i18n_->tr("toasts.graphic_deleted"), ToastKind::Info, true);
}

void AppShell::duplicateEditorObjectCommand(const std::string& obj_id) {
    const auto* src = editor_scene_graph_.findObject(obj_id);
    if (src == nullptr) {
        return;
    }
    const std::string dup_id = "gobj_" + std::to_string(next_editor_obj_counter_++);
    auto copy = src->clone(dup_id);
    if (!copy) {
        return;
    }
    const bool use_3d = (editor_scene_graph_.scene().mode != telestration::DrawMode::Static) &&
                        has_editor_homography_;
    copy->offsetPosition(use_3d ? Vec2{2.0f, 2.0f} : Vec2{24.0f, 24.0f});
    copy->z_order = src->z_order + 1;

    command_stack_.pushAndExecute(
        std::make_unique<AddGraphicObjectCommand>(editor_scene_graph_, selected_editor_obj_id_, copy->toJson())
    );
    persistEditorScene();
    showToast(i18n_->tr("toasts.graphic_duplicated"), ToastKind::Success, true);
}

void AppShell::recomputeEditorHomography() {
    if (calib_points_.size() < 4) {
        has_editor_homography_ = false;
        return;
    }
    const auto res = vision::HomographySolver::solve(calib_points_, 3.0);
    if (res.ok()) {
        editor_H_img_to_pitch_ = res.value().image_to_pitch;
        editor_H_pitch_to_img_ = res.value().pitch_to_image;
        has_editor_homography_ = true;
        persistEditorScene();
    } else {
        has_editor_homography_ = false;
    }
}

void AppShell::autoDetectEditorPitch() {
    std::vector<uint8_t> rgba;
    int fw = 0, fh = 0;
    const auto cap = viewport_.captureCurrentFrameRgba(rgba, fw, fh);
    if (!cap.ok() || !cap.value() || fw <= 0 || fh <= 0) {
        showToast(i18n_->tr("tagging.lineup_no_video_frame"));
        return;
    }

    cv::Mat mat_rgba(fh, fw, CV_8UC4, rgba.data());
    cv::Mat mat_bgr;
    cv::cvtColor(mat_rgba, mat_bgr, cv::COLOR_RGBA2BGR);

    const auto prop = pitch_auto_detector_.detect(mat_bgr, editor_pitch_model_);
    if (prop.has_value()) {
        calib_points_ = prop->correspondences;
        editor_H_img_to_pitch_ = prop->homography.image_to_pitch;
        editor_H_pitch_to_img_ = prop->homography.pitch_to_image;
        has_editor_homography_ = true;
        showToast(i18n_->tr("telestration.calibrated_badge"));
        persistEditorScene();
    } else {
        showToast(i18n_->tr("telestration.click_4_points"));
    }
}

void AppShell::autoSampleEditorTurf() {
    std::vector<uint8_t> rgba;
    int fw = 0, fh = 0;
    const auto cap = viewport_.captureCurrentFrameRgba(rgba, fw, fh);
    if (!cap.ok() || !cap.value() || fw <= 0 || fh <= 0) {
        showToast(i18n_->tr("toasts.import_video_for_turf"), ToastKind::Warning);
        return;
    }

    cv::Mat mat_rgba(fh, fw, CV_8UC4, rgba.data());
    cv::Mat mat_bgr;
    cv::cvtColor(mat_rgba, mat_bgr, cv::COLOR_RGBA2BGR);

    if (has_editor_homography_) {
        editor_scene_graph_.scene().turf_params = vision::TurfSegmentation::estimateFromPitchInterior(
            mat_bgr,
            editor_H_pitch_to_img_,
            editor_pitch_model_
        );
    } else {
        editor_scene_graph_.scene().turf_params = vision::TurfSegmentation::estimateFromFrame(mat_bgr);
    }
    persistEditorScene();
    showToast(i18n_->tr("toasts.turf_sampled"), ToastKind::Success);
}

void AppShell::switchEditorPitchBlueprint(const std::string& blueprint_id) {
    if (blueprint_id == "futsal_40x20") {
        editor_pitch_model_ = vision::PitchModel::createFutsal40x20();
    } else {
        editor_pitch_model_ = vision::PitchModel::createFifa105x68();
    }
    calib_points_.clear();
    has_editor_homography_ = false;
}

void AppShell::persistEditorScene() {
    if (!project_db_.isOpen()) {
        return;
    }
    if (editor_scene_graph_.scene().id.empty()) {
        editor_scene_graph_.scene().id = "editor_scene_default";
    }
    if (editor_scene_graph_.scene().media_id.empty()) {
        editor_scene_graph_.scene().media_id = active_project_media_id_;
    }
    (void)editor_scene_graph_.saveToDatabase(project_db_);
}

bool AppShell::toggleDualScreenPresenter() {
    if (dual_screen_presenter_.isOpen()) {
        closeDualScreenPresenter();
        return false;
    }

    if (gl_ctx_.window() == nullptr || settings_mgr_ == nullptr || i18n_ == nullptr) {
        return false;
    }

    const auto& s = settings_mgr_->settings();
    const auto res = dual_screen_presenter_.open(
        gl_ctx_.window(),
        s.dual_screen_monitor_index,
        s.dual_screen_borderless
    );
    if (!res.ok()) {
        showToast(i18n_->tr("toasts.dual_screen_failed") + ": " + res.error().message, ToastKind::Error);
        dual_screen_active_ = false;
        return false;
    }

    dual_screen_active_ = true;
    if (dual_screen_presenter_.isSingleMonitorPreview()) {
        showToast(i18n_->tr("toasts.dual_screen_preview"), ToastKind::Warning);
    } else {
        showToast(
            i18n_->tr("toasts.dual_screen_active") + " " + dual_screen_presenter_.activeMonitorLabel() + " (ESC / F11)",
            ToastKind::Success
        );
    }
    return true;
}

void AppShell::closeDualScreenPresenter() noexcept {
    if (dual_screen_presenter_.isOpen()) {
        dual_screen_presenter_.close();
        if (i18n_ != nullptr) {
            showToast(i18n_->tr("toasts.dual_screen_closed"), ToastKind::Info);
        }
    }
    dual_screen_active_ = false;
}

render::OffscreenRenderContext AppShell::buildOffscreenRenderContext() const {
    render::OffscreenRenderContext ctx;
    if (!active_project_media_id_.empty() && !opened_video_path_.empty()) {
        ctx.media_paths[active_project_media_id_] = opened_video_path_;
    }
    if (!editor_scene_graph_.scene().id.empty()) {
        ctx.scenes_by_id[editor_scene_graph_.scene().id] = &editor_scene_graph_;
        if (has_editor_homography_) {
            ctx.homography_img_to_pitch[editor_scene_graph_.scene().id] = editor_H_img_to_pitch_;
        }
    }
    for (const auto& doc : board2d_documents_) {
        ctx.board2d_docs_by_id[doc.id] = &doc;
    }
    ctx.homography_edit_width = std::max(1, viewport_.videoFrameWidth());
    ctx.homography_edit_height = std::max(1, viewport_.videoFrameHeight());
    ctx.pitch_model = &editor_pitch_model_;
    ctx.project_dir = active_project_dir_;
    if (paths_ != nullptr) {
        ctx.assets_dir = paths_->assetsDir();
    }
    if (hw_ != nullptr) {
        ctx.hw_caps = *hw_;
    }
    return ctx;
}

void AppShell::appendSingleClipToEditorSequence(const TaggedClip& clip) {
    std::vector<timeline::TimelineStrip> before = editor_sequence_.strips();
    const bool replace_placeholder =
        track0_is_auto_full_placeholder_ &&
        before.size() == 1 &&
        before[0].type == timeline::StripType::Video &&
        before[0].tagged_clip_id.empty() &&
        before[0].stop_frames.empty();

    std::vector<timeline::TimelineStrip> after = replace_placeholder
        ? std::vector<timeline::TimelineStrip>{}
        : before;
    const TimecodeMs cursor_ms = replace_placeholder ? 0 : editor_sequence_.totalDurationMs();

    timeline::TimelineStrip strip;
    strip.id = editor_sequence_.generateUniqueStripId("clip");
    strip.sequence_id = editor_sequence_.metadata().id;
    strip.type = timeline::StripType::Video;
    strip.track_index = timeline::kTrackVideo;
    strip.timeline_start_ms = cursor_ms;
    strip.media_id = clip.media_id.empty() ? active_project_media_id_ : clip.media_id;
    strip.media_duration_ms = viewport_.durationMs();
    strip.source_in_ms = clip.in_ms;
    strip.source_out_ms = clip.out_ms;
    strip.tagged_clip_id = clip.id;
    strip.display_label = clip.label;
    strip.tag_color_hex = clip.color_hex;
    strip.drawing_scene_id = editor_scene_graph_.scene().id;
    strip.timeline_duration_ms = timeline::TimeRemapper::effectiveDurationMs(strip);
    const std::string new_id = strip.id;
    after.push_back(std::move(strip));

    (void)timeline::TimelineOperations::commitSequenceMutation(
        editor_sequence_,
        command_stack_,
        project_db_.isOpen() ? &project_db_ : nullptr,
        "Send clip to Editor",
        std::move(before),
        std::move(after)
    );
    track0_is_auto_full_placeholder_ = false;
    g_timeline_manually_cleared = false;
    timeline_panel_.setSelectedStripId(new_id);
    timeline_panel_.setPlayheadMs(cursor_ms);
    updateViewportForTimelinePlayhead(cursor_ms);
    g_last_synced_vp_ms = viewport_.currentTimeMs();
    timeline_panel_.requestFitToWindow();
    showToast(i18n_->tr("toasts.clip_sent_to_timeline") + ": " + clip.label, ToastKind::Success, true);
}

void AppShell::appendClipsToEditorSequence() {
    if (!clip_manager_) {
        return;
    }
    const auto& selected_ids = clip_manager_->selectedClipIds();
    std::vector<TaggedClip> to_send;
    for (const auto& clip : clip_manager_->clips()) {
        if (!selected_ids.empty() &&
            std::find(selected_ids.begin(), selected_ids.end(), clip.id) == selected_ids.end()) {
            continue;
        }
        to_send.push_back(clip);
    }
    if (to_send.empty()) {
        return;
    }

    std::vector<timeline::TimelineStrip> before = editor_sequence_.strips();
    const bool replace_placeholder =
        track0_is_auto_full_placeholder_ &&
        before.size() == 1 &&
        before[0].type == timeline::StripType::Video &&
        before[0].tagged_clip_id.empty() &&
        before[0].stop_frames.empty();

    std::vector<timeline::TimelineStrip> after = replace_placeholder
        ? std::vector<timeline::TimelineStrip>{}
        : before;
    const TimecodeMs first_sent_start_ms = replace_placeholder ? 0 : editor_sequence_.totalDurationMs();
    TimecodeMs cursor_ms = first_sent_start_ms;
    std::string first_sent_id;

    int suffix_counter = static_cast<int>(after.size()) + 1;
    for (const auto& clip : to_send) {
        timeline::TimelineStrip strip;
        strip.id = "clip_" + std::to_string(suffix_counter++) + "_" + clip.id;
        strip.sequence_id = editor_sequence_.metadata().id;
        strip.type = timeline::StripType::Video;
        strip.track_index = timeline::kTrackVideo;
        strip.timeline_start_ms = cursor_ms;
        strip.media_id = clip.media_id.empty() ? active_project_media_id_ : clip.media_id;
        strip.media_duration_ms = viewport_.durationMs();
        strip.source_in_ms = clip.in_ms;
        strip.source_out_ms = clip.out_ms;
        strip.tagged_clip_id = clip.id;
        strip.display_label = clip.label;
        strip.tag_color_hex = clip.color_hex;
        strip.drawing_scene_id = editor_scene_graph_.scene().id;
        strip.timeline_duration_ms = timeline::TimeRemapper::effectiveDurationMs(strip);
        if (first_sent_id.empty()) {
            first_sent_id = strip.id;
        }
        cursor_ms = strip.timelineEndMs();
        after.push_back(std::move(strip));
    }

    (void)timeline::TimelineOperations::commitSequenceMutation(
        editor_sequence_,
        command_stack_,
        project_db_.isOpen() ? &project_db_ : nullptr,
        "Send selected clips to Editor",
        std::move(before),
        std::move(after)
    );
    track0_is_auto_full_placeholder_ = false;
    g_timeline_manually_cleared = false;
    timeline_panel_.setSelectedStripId(first_sent_id);
    timeline_panel_.setPlayheadMs(first_sent_start_ms);
    updateViewportForTimelinePlayhead(first_sent_start_ms);
    g_last_synced_vp_ms = viewport_.currentTimeMs();
    timeline_panel_.requestFitToWindow();
}

void AppShell::updateViewportForTimelinePlayhead(TimecodeMs tl_ms) {
    for (const auto* s : editor_sequence_.stripsAtTime(tl_ms)) {
        if (s->type == timeline::StripType::Board2d) {
            std::string doc_id = s->board2d_id;
            if (doc_id.empty() && !s->payload_json.empty()) {
                try {
                    const auto pj = nlohmann::json::parse(s->payload_json);
                    if (pj.is_object() && pj.contains("board2d_doc_id") && pj["board2d_doc_id"].is_string()) {
                        doc_id = pj["board2d_doc_id"].get<std::string>();
                    }
                } catch (...) {
                }
            }
            for (const auto& doc : board2d_documents_) {
                if (doc.id == doc_id) {
                    const TimecodeMs local_ms = std::max<TimecodeMs>(0, tl_ms - s->timeline_start_ms);
                    constexpr int kPreviewW = 1280;
                    constexpr int kPreviewH = 720;
                    if (board2d::BoardExporter::renderFrameToRgba(
                            doc, local_ms, kPreviewW, kPreviewH, board2d_preview_rgba_, true).ok()) {
                        viewport_.setOverrideFrameRgba(board2d_preview_rgba_.data(), kPreviewW, kPreviewH);
                    }
                    return;
                }
            }
        } else if (s->type == timeline::StripType::Video) {
            viewport_.clearOverrideFrame();
            const auto remap = timeline::TimeRemapper::mapTimelineToSource(*s, tl_ms);
            if (viewport_.hasVideo()) {
                viewport_.seekToTimeMs(remap.source_ms);
            }
            return;
        }
    }
    viewport_.clearOverrideFrame();
}

void AppShell::refreshAiVisionConfig() {
    if (paths_ == nullptr || settings_mgr_ == nullptr || hw_ == nullptr) {
        return;
    }
    const auto& s = settings_mgr_->settings();
    const bool prefer_dml = (s.onnx_execution_provider != "cpu_only");
    onnx_tracker_.setExecutionProviderPreference(
        prefer_dml ? vision::ExecutionProviderPreference::AutoDirectML
                   : vision::ExecutionProviderPreference::CpuOnly
    );
    onnx_tracker_.setPhysicalCores(hw_->cpu_physical_cores);

    const std::filesystem::path yolo_path = vision::OnnxDetectorTracker::resolveYoloModelPath(
        paths_->modelsDir(),
        s.custom_yolo_model_path
    );
    std::error_code ec;
    const bool yolo_ready =
        std::filesystem::exists(yolo_path, ec) && !ec &&
        std::filesystem::is_regular_file(yolo_path, ec) && !ec &&
        std::filesystem::file_size(yolo_path, ec) >= 64 && !ec;
    tracking_ui_state_.ai_model_ready = yolo_ready;

    // Wire optional pitch_keypoints_lite.onnx hook (falls back cleanly to classical Hough if absent).
    (void)pitch_auto_detector_.configureOnnxKeypointsModel(
        paths_->modelsDir(),
        prefer_dml,
        hw_->cpu_physical_cores
    );
}

void AppShell::unloadAiModels() {
    cancelAutoTrackAllPlayers();
    onnx_tracker_.unloadModel();
    pitch_auto_detector_.unloadOnnxKeypointsModel();
    ai_detected_per_frame_.clear();
    tracking_ui_state_.detected_track_count = 0;
    showToast(i18n_->tr("settings.tracking.unload_ai_done"));
}

void AppShell::cancelSinglePlayerTrack() {
    single_track_stop_source_.request_stop();
    if (single_track_future_.valid()) {
        try {
            (void)single_track_future_.get();
        } catch (...) {
        }
    }
    if (!ai_track_future_.valid()) {
        tracking_ui_state_.is_tracking_async = false;
        tracking_ui_state_.progress = 0.0f;
    }
}

void AppShell::startSinglePlayerTrackAsync(const std::string& obj_id) {
    if (tracking_ui_state_.is_tracking_async || !ai_thread_pool_ ||
        settings_mgr_ == nullptr || hw_ == nullptr) {
        return;
    }
    if (!viewport_.hasVideo() || viewport_.loadedVideoPath().empty()) {
        showToast(i18n_->tr("tagging.lineup_no_video_frame"), ToastKind::Warning);
        return;
    }
    const auto* obj = editor_scene_graph_.findObject(obj_id);
    if (obj == nullptr) {
        return;
    }

    const int vid_w = std::max(1, viewport_.videoFrameWidth());
    const int vid_h = std::max(1, viewport_.videoFrameHeight());
    telestration::EvaluationContext ectx;
    ectx.scene_mode = editor_scene_graph_.scene().mode;
    ectx.video_width = vid_w;
    ectx.video_height = vid_h;
    ectx.H_img_to_pitch = has_editor_homography_ ? &editor_H_img_to_pitch_ : nullptr;
    ectx.H_pitch_to_img = has_editor_homography_ ? &editor_H_pitch_to_img_ : nullptr;
    ectx.pitch = &editor_pitch_model_;

    Vec2 anchor_px{static_cast<float>(vid_w) * 0.5f, static_cast<float>(vid_h) * 0.5f};
    const auto handles = obj->getControlHandles(ectx);
    if (!handles.empty()) {
        anchor_px = obj->usesScreenSpaceHandles() ? handles[0] : ectx.toScreenPx(handles[0]);
    } else {
        const RectF b = obj->screenBounds(ectx);
        anchor_px = Vec2{b.x + b.w * 0.5f, b.y + b.h * 0.5f};
    }

    // Build clamped player bounding box centered horizontally on foot anchor, extending upward.
    const float box_w = std::clamp(static_cast<float>(vid_w) * 0.045f, 36.0f, 84.0f);
    const float box_h = std::clamp(static_cast<float>(vid_h) * 0.13f, 56.0f, 140.0f);
    RectF init_roi{
        std::clamp(anchor_px.x - box_w * 0.5f, 0.0f, static_cast<float>(std::max(1, vid_w - 16))),
        std::clamp(anchor_px.y - box_h * 0.90f, 0.0f, static_cast<float>(std::max(1, vid_h - 16))),
        box_w,
        box_h
    };
    if (init_roi.x + init_roi.w > static_cast<float>(vid_w)) {
        init_roi.w = std::max(12.0f, static_cast<float>(vid_w) - init_roi.x);
    }
    if (init_roi.y + init_roi.h > static_cast<float>(vid_h)) {
        init_roi.h = std::max(12.0f, static_cast<float>(vid_h) - init_roi.y);
    }

    const std::string entity_id = obj->linked_entity_id.empty()
        ? ("ent_" + obj->id)
        : obj->linked_entity_id;
    const std::filesystem::path video_path = viewport_.loadedVideoPath();
    const HardwareCapabilities hw_copy = *hw_;
    const std::string dec_backend = settings_mgr_->settings().decode_backend;
    const double fps = std::max(1.0, viewport_.videoFps());
    const std::string prog_prefix = i18n_->tr("telestration.tracking_progress");

    TimecodeMs seg_start_ms = std::max<TimecodeMs>(0, viewport_.currentTimeMs());
    TimecodeMs seg_end_ms = std::min<TimecodeMs>(viewport_.durationMs(), seg_start_ms + 12000);
    for (const auto* st : editor_sequence_.stripsAtTime(timeline_panel_.playheadMs())) {
        if (st->type == timeline::StripType::Video) {
            seg_end_ms = std::min<TimecodeMs>(
                viewport_.durationMs(),
                std::min<TimecodeMs>(st->source_out_ms, seg_start_ms + 12000)
            );
            break;
        }
    }
    if (seg_end_ms <= seg_start_ms) {
        seg_end_ms = std::min<TimecodeMs>(viewport_.durationMs(), seg_start_ms + 4000);
    }

    single_track_stop_source_ = std::stop_source{};
    const std::stop_token stop_tok = single_track_stop_source_.get_token();
    tracking_ui_state_.is_tracking_async = true;
    tracking_ui_state_.progress = 0.0f;
    tracking_ui_state_.status_text = prog_prefix + " 0%";
    {
        std::lock_guard<std::mutex> lock(ai_progress_mutex_);
        ai_progress_shared_ = 0.0f;
        ai_status_shared_ = prog_prefix + " 0%";
    }

    single_track_future_ = ai_thread_pool_->submit(
        [this, obj_id, entity_id, init_roi, video_path, hw_copy, dec_backend, fps, seg_start_ms, seg_end_ms, prog_prefix, stop_tok]()
        -> Result<SinglePlayerTrackResult> {
            media::VideoDecoder dec;
            const auto open_res = dec.open(video_path, hw_copy, dec_backend, 12);
            if (!open_res.ok()) {
                return Result<SinglePlayerTrackResult>::failure(
                    open_res.error().code,
                    open_res.error().message
                );
            }

            const int64_t f_start = dec.packetIndex().frameForTimeMs(seg_start_ms);
            const int64_t f_end = std::min<int64_t>(
                dec.totalFrames() - 1,
                std::max<int64_t>(f_start, dec.packetIndex().frameForTimeMs(seg_end_ms))
            );
            const int64_t step = std::max<int64_t>(1, static_cast<int64_t>(std::llround(fps / 12.0)));
            const int64_t total_steps = std::max<int64_t>(1, std::min<int64_t>((f_end - f_start) / step + 1, 180));

            vision::ClassicalTracker tracker(vision::ClassicalTrackerAlgorithm::KCF);
            vision::TrackedEntityTrack track;
            track.entity_id = entity_id;
            track.label = obj_id;
            track.entity_type = "player";

            auto decodeToBgr = [](const media::DecodedVideoFrame& df, cv::Mat& bgr) -> bool {
                if (df.width <= 0 || df.height <= 0 || df.plane_y.empty()) {
                    return false;
                }
                if (df.pixel_format == media::VideoPixelFormat::YUV420P &&
                    !df.plane_u.empty() && !df.plane_v.empty()) {
                    cv::Mat yuv(df.height + df.height / 2, df.width, CV_8UC1);
                    for (int r = 0; r < df.height; ++r) {
                        std::memcpy(yuv.ptr<uint8_t>(r), df.plane_y.data() + static_cast<size_t>(r) * static_cast<size_t>(df.stride_y), static_cast<size_t>(df.width));
                    }
                    const int half_w = df.width / 2;
                    const int half_h = df.height / 2;
                    uint8_t* u_dst = yuv.ptr<uint8_t>(df.height);
                    for (int r = 0; r < half_h; ++r) {
                        std::memcpy(u_dst + static_cast<size_t>(r) * static_cast<size_t>(half_w), df.plane_u.data() + static_cast<size_t>(r) * static_cast<size_t>(df.stride_u), static_cast<size_t>(half_w));
                    }
                    uint8_t* v_dst = u_dst + static_cast<size_t>(half_h) * static_cast<size_t>(half_w);
                    for (int r = 0; r < half_h; ++r) {
                        std::memcpy(v_dst + static_cast<size_t>(r) * static_cast<size_t>(half_w), df.plane_v.data() + static_cast<size_t>(r) * static_cast<size_t>(df.stride_v), static_cast<size_t>(half_w));
                    }
                    cv::cvtColor(yuv, bgr, cv::COLOR_YUV2BGR_I420);
                    return true;
                }
                if (df.pixel_format == media::VideoPixelFormat::NV12 && !df.plane_u.empty()) {
                    cv::Mat nv12(df.height + df.height / 2, df.width, CV_8UC1);
                    for (int r = 0; r < df.height; ++r) {
                        std::memcpy(nv12.ptr<uint8_t>(r), df.plane_y.data() + static_cast<size_t>(r) * static_cast<size_t>(df.stride_y), static_cast<size_t>(df.width));
                    }
                    const int half_h = df.height / 2;
                    for (int r = 0; r < half_h; ++r) {
                        std::memcpy(nv12.ptr<uint8_t>(df.height + r), df.plane_u.data() + static_cast<size_t>(r) * static_cast<size_t>(df.stride_u), static_cast<size_t>(df.width));
                    }
                    cv::cvtColor(nv12, bgr, cv::COLOR_YUV2BGR_NV12);
                    return true;
                }
                return false;
            };

            bool tracker_ready = false;
            bool was_canceled = false;
            RectF cur_roi = init_roi;

            for (int64_t s_idx = 0; s_idx < total_steps; ++s_idx) {
                if (stop_tok.stop_requested()) {
                    was_canceled = true;
                    break;
                }
                auto fr = (s_idx == 0) ? dec.seekToFrame(f_start) : dec.stepFrame(step);
                if (!fr.ok() || !fr.value()) {
                    break;
                }
                const auto& df = *fr.value();
                cv::Mat bgr;
                if (!decodeToBgr(df, bgr)) {
                    continue;
                }

                float conf = 1.0f;
                if (!tracker_ready) {
                    const auto init_res = tracker.init(bgr, cur_roi);
                    if (!init_res.ok()) {
                        dec.close();
                        return Result<SinglePlayerTrackResult>::failure(
                            init_res.error().code,
                            init_res.error().message
                        );
                    }
                    tracker_ready = true;
                } else {
                    RectF next_roi = cur_roi;
                    if (tracker.update(bgr, next_roi, conf)) {
                        cur_roi = next_roi;
                    }
                }

                vision::TrackKeyframe kf;
                kf.frame_index = df.frame_index;
                kf.time_ms = df.time_ms;
                kf.roi_px = cur_roi;
                kf.foot_px = Vec2{cur_roi.x + cur_roi.w * 0.5f, cur_roi.y + cur_roi.h * 0.90f};
                kf.confidence = conf;
                kf.is_manual_anchor = (s_idx == 0);
                track.keyframes[kf.frame_index] = kf;

                const float pct = static_cast<float>(s_idx + 1) / static_cast<float>(total_steps);
                const int pct_int = std::clamp(static_cast<int>(std::lround(pct * 100.0f)), 0, 100);
                {
                    std::lock_guard<std::mutex> lock(ai_progress_mutex_);
                    ai_progress_shared_ = pct;
                    ai_status_shared_ = prog_prefix + " " + std::to_string(pct_int) + "%";
                }
            }
            dec.close();

            SinglePlayerTrackResult out;
            out.object_id = obj_id;
            out.entity_id = entity_id;
            out.track = std::move(track);
            out.canceled = was_canceled;
            return Result<SinglePlayerTrackResult>::success(std::move(out));
        }
    );
}

void AppShell::pollAsyncSinglePlayerTrack() {
    if (!single_track_future_.valid()) {
        return;
    }

    {
        std::lock_guard<std::mutex> lock(ai_progress_mutex_);
        tracking_ui_state_.progress = ai_progress_shared_;
        tracking_ui_state_.status_text = ai_status_shared_;
    }

    if (single_track_future_.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        return;
    }

    tracking_ui_state_.is_tracking_async = false;
    auto res = single_track_future_.get();
    if (!res.ok()) {
        tracking_ui_state_.progress = 0.0f;
        tracking_ui_state_.status_text = res.error().message;
        showToast(res.error().message, ToastKind::Warning);
        return;
    }

    auto& data = res.value();
    if (data.canceled) {
        tracking_ui_state_.progress = 0.0f;
        tracking_ui_state_.status_text = i18n_->tr("telestration.tracking_canceled");
        showToast(i18n_->tr("telestration.tracking_canceled"), ToastKind::Info);
        return;
    }

    const size_t kf_count = data.track.keyframes.size();
    entity_tracks_[data.entity_id] = vision::TrackKeyframeEditor(std::move(data.track));
    if (auto* obj = editor_scene_graph_.findObject(data.object_id)) {
        obj->linked_entity_id = data.entity_id;
        if (obj->object_type == telestration::GraphicObjectType::OffsideLine) {
            static_cast<telestration::OffsideLineObject*>(obj)->manual_mode = false;
        }
    }
    tracking_ui_state_.progress = 1.0f;
    tracking_ui_state_.status_text =
        i18n_->tr("telestration.tracking_complete_fmt") + " (" + std::to_string(kf_count) + " keyframes)";
    persistEditorScene();
    showToast(tracking_ui_state_.status_text, ToastKind::Success);
}

void AppShell::cancelAutoTrackAllPlayers() {
    cancelSinglePlayerTrack();
    ai_track_stop_source_.request_stop();
    if (ai_track_future_.valid()) {
        try {
            (void)ai_track_future_.get();
        } catch (...) {
        }
    }
    tracking_ui_state_.is_tracking_async = false;
    tracking_ui_state_.progress = 0.0f;
}

void AppShell::startAutoTrackAllPlayersAsync() {
    if (tracking_ui_state_.is_tracking_async || !ai_thread_pool_ ||
        paths_ == nullptr || settings_mgr_ == nullptr || hw_ == nullptr) {
        return;
    }
    if (!viewport_.hasVideo() || viewport_.loadedVideoPath().empty()) {
        showToast(i18n_->tr("tagging.lineup_no_video_frame"));
        return;
    }

    const auto& s = settings_mgr_->settings();
    const std::filesystem::path model_path = vision::OnnxDetectorTracker::resolveYoloModelPath(
        paths_->modelsDir(),
        s.custom_yolo_model_path
    );
    const std::filesystem::path video_path = viewport_.loadedVideoPath();
    const HardwareCapabilities hw_copy = *hw_;
    const std::string dec_backend = s.decode_backend;

    // Determine active clip segment window (bounded to <= 12 s / 360 frames for RAM safety).
    TimecodeMs seg_start_ms = std::max<TimecodeMs>(0, viewport_.currentTimeMs());
    TimecodeMs seg_end_ms = std::min<TimecodeMs>(viewport_.durationMs(), seg_start_ms + 8000);
    for (const auto* st : editor_sequence_.stripsAtTime(timeline_panel_.playheadMs())) {
        if (st->type == timeline::StripType::Video) {
            seg_start_ms = std::max<TimecodeMs>(0, st->source_in_ms);
            seg_end_ms = std::min<TimecodeMs>(
                viewport_.durationMs(),
                std::min<TimecodeMs>(st->source_out_ms, seg_start_ms + 12000)
            );
            break;
        }
    }
    if (seg_end_ms <= seg_start_ms) {
        seg_end_ms = std::min<TimecodeMs>(viewport_.durationMs(), seg_start_ms + 3000);
    }

    ai_track_stop_source_ = std::stop_source{};
    const std::stop_token stop_tok = ai_track_stop_source_.get_token();
    tracking_ui_state_.is_tracking_async = true;
    tracking_ui_state_.progress = 0.0f;
    tracking_ui_state_.status_text = "Loading ONNX model...";
    showToast(i18n_->tr("toasts.ai_tracking_started"), ToastKind::Info);
    {
        std::lock_guard<std::mutex> lock(ai_progress_mutex_);
        ai_progress_shared_ = 0.0f;
        ai_status_shared_ = "Loading ONNX model...";
    }

    ai_track_future_ = ai_thread_pool_->submit([this, model_path, video_path, hw_copy, dec_backend, seg_start_ms, seg_end_ms, stop_tok]() -> Result<vision::MultiTrackClipResult> {
        const auto load_res = onnx_tracker_.loadModel(model_path);
        if (!load_res.ok()) {
            return Result<vision::MultiTrackClipResult>::failure(
                load_res.error().code,
                load_res.error().message
            );
        }

        media::VideoDecoder dec;
        const auto open_res = dec.open(video_path, hw_copy, dec_backend, 16);
        if (!open_res.ok()) {
            return Result<vision::MultiTrackClipResult>::failure(
                open_res.error().code,
                open_res.error().message
            );
        }

        const int64_t f_start = dec.packetIndex().frameForTimeMs(seg_start_ms);
        const int64_t f_end = std::min<int64_t>(
            dec.totalFrames() - 1,
            std::max<int64_t>(f_start, dec.packetIndex().frameForTimeMs(seg_end_ms))
        );
        const int64_t max_frames = std::min<int64_t>(f_end - f_start + 1, 240);

        std::vector<vision::ClipFrameInput> frames;
        frames.reserve(static_cast<size_t>(std::max<int64_t>(1, max_frames)));

        for (int64_t i = 0; i < max_frames; ++i) {
            if (stop_tok.stop_requested()) {
                break;
            }
            auto fr = (i == 0) ? dec.seekToFrame(f_start) : dec.stepFrame(1);
            if (!fr.ok() || !fr.value()) {
                break;
            }
            const auto& df = *fr.value();
            if (df.width <= 0 || df.height <= 0 || df.plane_y.empty()) {
                continue;
            }

            cv::Mat bgr;
            if (df.pixel_format == media::VideoPixelFormat::YUV420P &&
                !df.plane_u.empty() && !df.plane_v.empty()) {
                cv::Mat yuv(df.height + df.height / 2, df.width, CV_8UC1);
                for (int r = 0; r < df.height; ++r) {
                    std::memcpy(yuv.ptr<uint8_t>(r), df.plane_y.data() + static_cast<size_t>(r) * static_cast<size_t>(df.stride_y), static_cast<size_t>(df.width));
                }
                const int half_w = df.width / 2;
                const int half_h = df.height / 2;
                uint8_t* u_dst = yuv.ptr<uint8_t>(df.height);
                for (int r = 0; r < half_h; ++r) {
                    std::memcpy(u_dst + static_cast<size_t>(r) * static_cast<size_t>(half_w), df.plane_u.data() + static_cast<size_t>(r) * static_cast<size_t>(df.stride_u), static_cast<size_t>(half_w));
                }
                uint8_t* v_dst = u_dst + static_cast<size_t>(half_h) * static_cast<size_t>(half_w);
                for (int r = 0; r < half_h; ++r) {
                    std::memcpy(v_dst + static_cast<size_t>(r) * static_cast<size_t>(half_w), df.plane_v.data() + static_cast<size_t>(r) * static_cast<size_t>(df.stride_v), static_cast<size_t>(half_w));
                }
                cv::cvtColor(yuv, bgr, cv::COLOR_YUV2BGR_I420);
            } else if (df.pixel_format == media::VideoPixelFormat::NV12 && !df.plane_u.empty()) {
                cv::Mat nv12(df.height + df.height / 2, df.width, CV_8UC1);
                for (int r = 0; r < df.height; ++r) {
                    std::memcpy(nv12.ptr<uint8_t>(r), df.plane_y.data() + static_cast<size_t>(r) * static_cast<size_t>(df.stride_y), static_cast<size_t>(df.width));
                }
                const int half_h = df.height / 2;
                for (int r = 0; r < half_h; ++r) {
                    std::memcpy(nv12.ptr<uint8_t>(df.height + r), df.plane_u.data() + static_cast<size_t>(r) * static_cast<size_t>(df.stride_u), static_cast<size_t>(df.width));
                }
                cv::cvtColor(nv12, bgr, cv::COLOR_YUV2BGR_NV12);
            } else {
                continue;
            }

            frames.push_back(vision::ClipFrameInput{df.frame_index, df.time_ms, std::move(bgr)});
            {
                std::lock_guard<std::mutex> lock(ai_progress_mutex_);
                ai_progress_shared_ = 0.25f * (static_cast<float>(i + 1) / static_cast<float>(std::max<int64_t>(1, max_frames)));
                ai_status_shared_ = "Decoding frames " + std::to_string(i + 1) + "/" + std::to_string(max_frames);
            }
        }
        dec.close();

        return onnx_tracker_.trackClipSegment(
            frames,
            [this](float pct, const std::string& msg) {
                std::lock_guard<std::mutex> lock(ai_progress_mutex_);
                ai_progress_shared_ = 0.25f + 0.75f * pct;
                ai_status_shared_ = msg;
            },
            stop_tok
        );
    });
}

void AppShell::pollAsyncAiTracking() {
    if (!tracking_ui_state_.is_tracking_async || !ai_track_future_.valid()) {
        return;
    }

    {
        std::lock_guard<std::mutex> lock(ai_progress_mutex_);
        tracking_ui_state_.progress = ai_progress_shared_;
        tracking_ui_state_.status_text = ai_status_shared_;
    }

    if (ai_track_future_.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        return;
    }

    tracking_ui_state_.is_tracking_async = false;
    auto res = ai_track_future_.get();
    if (!res.ok()) {
        tracking_ui_state_.progress = 0.0f;
        tracking_ui_state_.status_text = res.error().message;
        showToast(res.error().message);
        return;
    }

    auto& data = res.value();
    ai_detected_per_frame_ = std::move(data.per_frame_objects);
    for (auto& [tid, tr] : data.tracks) {
        entity_tracks_[tr.entity_id] = vision::TrackKeyframeEditor(std::move(tr));
    }
    tracking_ui_state_.detected_track_count = static_cast<int>(data.tracks.size());
    tracking_ui_state_.progress = 1.0f;
    tracking_ui_state_.status_text =
        std::to_string(data.tracks.size()) + " tracks (" +
        vision::activeProviderToString(onnx_tracker_.activeProvider()) + ")";
    showToast(i18n_->tr("telestration.ai_track_complete"));
}

void AppShell::attachToolToDetectedPlayer(const vision::TrackedObject& det) {
    telestration::GraphicObjectType target_type = telestration::GraphicObjectType::PlayerRing;
    switch (active_tool_) {
        case DrawingTool::Spotlight:
            target_type = telestration::GraphicObjectType::Spotlight;
            break;
        case DrawingTool::ConnectedLine:
            target_type = telestration::GraphicObjectType::ConnectedLine;
            break;
        case DrawingTool::OffsideLine:
            target_type = telestration::GraphicObjectType::OffsideLine;
            break;
        default:
            target_type = telestration::GraphicObjectType::PlayerRing;
            break;
    }

    const Vec2 start_px = det.foot_px;
    const Vec2 end_px{det.foot_px.x + std::max(24.0f, det.box.w), det.foot_px.y};
    createEditorObjectCommand(target_type, start_px, end_px);

    if (!selected_editor_obj_id_.empty()) {
        if (auto* obj = editor_scene_graph_.findObject(selected_editor_obj_id_)) {
            obj->linked_entity_id = "ai_track_" + std::to_string(det.track_id);
            persistEditorScene();
        }
    }
}

void AppShell::renderEditorViewportModeHeader(float avail_w) {
    const ThemePalette& pal = theme_.palette();
    const UiMetrics& m = theme_.metrics();
    const float s = theme_.dpiScale();

    telestration::DrawMode& active_mode = editor_scene_graph_.scene().mode;
    const int64_t clip_dur_ms = viewport_.hasVideo() ? viewport_.durationMs() : 0;

    struct ModeSeg {
        telestration::DrawMode mode;
        const char* label_key;
        const char* id_suffix;
        const char* tip_key;
    };
    static constexpr std::array<ModeSeg, 3> kModeSegs = {{
        {telestration::DrawMode::Static,    "pitch_mode.mode_2d",    "###mode_2d",    "pitch_mode.mode_2d_tip"},
        {telestration::DrawMode::Hybrid3D,  "pitch_mode.mode_3d",    "###mode_3d",    "pitch_mode.mode_3d_tip"},
        {telestration::DrawMode::Dynamic3D, "pitch_mode.mode_track", "###mode_track", "pitch_mode.mode_track_tip"}
    }};

    const float seg_pad = 3.0f;
    const float seg_gap = 3.0f;
    const float btn_pad_x = std::round(12.0f * s);
    const float track_h = std::max(std::round(30.0f * s), std::ceil(ImGui::GetTextLineHeight() + 12.0f));
    const float btn_h = std::max(22.0f, track_h - seg_pad * 2.0f);
    const float btn_pad_y = std::max(1.0f, std::floor((btn_h - ImGui::GetTextLineHeight()) * 0.5f));

    std::array<std::string, 3> seg_labels;
    std::array<float, 3> seg_widths{};
    float track_w = seg_pad * 2.0f;
    for (size_t i = 0; i < 3; ++i) {
        seg_labels[i] = i18n_->tr(kModeSegs[i].label_key);
        seg_widths[i] = ImGui::CalcTextSize(seg_labels[i].c_str()).x + btn_pad_x * 2.0f;
        track_w += seg_widths[i];
        if (i > 0) {
            track_w += seg_gap;
        }
    }

    const float start_x = ImGui::GetCursorPosX() + std::max(0.0f, (avail_w - track_w) * 0.5f);
    const float start_y = ImGui::GetCursorPosY();
    ImGui::SetCursorPos(ImVec2(start_x, start_y));
    const ImVec2 track_screen = ImGui::GetCursorScreenPos();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(
        track_screen,
        ImVec2(track_screen.x + track_w, track_screen.y + track_h),
        ThemePalette::toU32(pal.bg_panel),
        m.radius_panel
    );
    dl->AddRect(
        track_screen,
        ImVec2(track_screen.x + track_w, track_screen.y + track_h),
        ThemePalette::toU32(pal.border),
        m.radius_panel,
        0,
        1.0f
    );

    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(btn_pad_x, btn_pad_y));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, std::max(4.0f, m.radius_control - 1.0f));

    float cur_x = start_x + seg_pad;
    for (size_t i = 0; i < 3; ++i) {
        const bool is_active = (active_mode == kModeSegs[i].mode);
        ImGui::SetCursorPos(ImVec2(cur_x, start_y + seg_pad));
        if (is_active) {
            pushAccentButton(pal);
            ImGui::PushStyleColor(ImGuiCol_Border, pal.accent);
        } else {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.bg_control_hover);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.bg_control);
            ImGui::PushStyleColor(ImGuiCol_Text, pal.text_secondary);
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        }

        const std::string btn_id = seg_labels[i] + kModeSegs[i].id_suffix;
        if (ImGui::Button(btn_id.c_str(), ImVec2(seg_widths[i], btn_h))) {
            if (active_mode != kModeSegs[i].mode) {
                active_mode = kModeSegs[i].mode;
                draw_mode_idx_ = static_cast<int>(active_mode);
                if (active_mode == telestration::DrawMode::Dynamic3D &&
                    clip_dur_ms > DrawingToolbar::kLongClipWarningMs) {
                    drawing_toolbar_.resetLongClipBanner();
                }
                persistEditorScene();
                showToast(i18n_->tr("toasts.draw_mode_changed") + ": " + seg_labels[i], ToastKind::Info);
            }
        }

        if (is_active) {
            ImGui::PopStyleColor();
            popAccentButton();
        } else {
            ImGui::PopStyleColor(5);
        }

        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::BeginTooltip();
            ImGui::PushTextWrapPos(std::round(280.0f * s));
            ImGui::TextColored(pal.text_primary, "%s", seg_labels[i].c_str());
            ImGui::TextColored(pal.text_secondary, "%s", i18n_->tr(kModeSegs[i].tip_key).c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
        cur_x += seg_widths[i] + seg_gap;
    }

    ImGui::PopStyleVar(2);
    ImGui::SetCursorPosY(start_y + track_h + m.sp_4);

    // Inline Guided Auto-Calibration Strip (for 3D Pitch / 3D Tracked when a video is loaded)
    const bool needs_pitch_3d =
        viewport_.hasVideo() &&
        (active_mode == telestration::DrawMode::Hybrid3D ||
         active_mode == telestration::DrawMode::Dynamic3D);
    if (!needs_pitch_3d) {
        return;
    }

    const float strip_btn_h = std::round(22.0f * s);
    const float strip_pad_x = std::round(8.0f * s);
    const float strip_pad_y = std::round(3.0f * s);
    const float strip_gap = std::round(6.0f * s);
    const float strip_h = strip_btn_h + strip_pad_y * 2.0f;
    const float small_btn_pad_x = std::round(8.0f * s);
    const float small_btn_pad_y = std::max(1.0f, std::floor((strip_btn_h - ImGui::GetTextLineHeight()) * 0.5f));

    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(small_btn_pad_x, small_btn_pad_y));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, std::max(4.0f, m.radius_control - 1.0f));

    if (!has_editor_homography_) {
        const std::string status_txt = is_calibrating_pitch_
            ? (i18n_->tr("pitch_mode.manual_progress") + " (" + std::to_string(calib_points_.size()) + "/4)")
            : i18n_->tr("pitch_mode.not_calibrated");
        const std::string auto_lbl = i18n_->tr("pitch_mode.auto_calibrate");
        const std::string manual_lbl = is_calibrating_pitch_
            ? i18n_->tr("telestration.done")
            : i18n_->tr("pitch_mode.manual_4pt");

        const float dot_w = std::round(10.0f * s);
        const float status_w = ImGui::CalcTextSize(status_txt.c_str()).x;
        const float auto_w = ImGui::CalcTextSize(auto_lbl.c_str()).x + small_btn_pad_x * 2.0f;
        const float manual_w = ImGui::CalcTextSize(manual_lbl.c_str()).x + small_btn_pad_x * 2.0f;
        const float pill_w = std::min(
            avail_w,
            strip_pad_x * 2.0f + dot_w + strip_gap + status_w + strip_gap + auto_w + strip_gap + manual_w
        );

        const float px = ImGui::GetCursorPosX() + std::max(0.0f, (avail_w - pill_w) * 0.5f);
        const float py = ImGui::GetCursorPosY();
        ImGui::SetCursorPos(ImVec2(px, py));
        const ImVec2 pscreen = ImGui::GetCursorScreenPos();

        const ImVec4 bg_col(pal.bg_panel.x, pal.bg_panel.y, pal.bg_panel.z, 0.94f);
        const ImVec4 border_col = is_calibrating_pitch_ ? pal.accent : pal.warning;
        dl->AddRectFilled(
            pscreen,
            ImVec2(pscreen.x + pill_w, pscreen.y + strip_h),
            ThemePalette::toU32(bg_col),
            m.radius_control
        );
        dl->AddRect(
            pscreen,
            ImVec2(pscreen.x + pill_w, pscreen.y + strip_h),
            ThemePalette::toU32(ImVec4(border_col.x, border_col.y, border_col.z, 0.55f)),
            m.radius_control,
            0,
            1.0f
        );

        // Status indicator dot
        dl->AddCircleFilled(
            ImVec2(pscreen.x + strip_pad_x + dot_w * 0.4f, pscreen.y + strip_h * 0.5f),
            3.5f * s,
            ThemePalette::toU32(border_col),
            16
        );

        float cx = px + strip_pad_x + dot_w + strip_gap;
        ImGui::SetCursorPos(ImVec2(cx, py + (strip_h - ImGui::GetTextLineHeight()) * 0.5f));
        ImGui::TextColored(pal.text_primary, "%s", status_txt.c_str());
        cx += status_w + strip_gap;

        ImGui::SetCursorPos(ImVec2(cx, py + strip_pad_y));
        pushAccentButton(pal);
        if (ImGui::Button((auto_lbl + "##InlineAutoCalib").c_str(), ImVec2(auto_w, strip_btn_h))) {
            autoDetectEditorPitch();
        }
        popAccentButton();
        cx += auto_w + strip_gap;

        ImGui::SetCursorPos(ImVec2(cx, py + strip_pad_y));
        ImGui::PushStyleColor(ImGuiCol_Button, pal.bg_control);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.bg_control_hover);
        ImGui::PushStyleColor(ImGuiCol_Border, pal.border);
        if (ImGui::Button((manual_lbl + "##InlineManualCalib").c_str(), ImVec2(manual_w, strip_btn_h))) {
            is_calibrating_pitch_ = !is_calibrating_pitch_;
            if (is_calibrating_pitch_) {
                active_tool_ = DrawingTool::Select;
                showToast(i18n_->tr("toasts.pitch_calib_started"), ToastKind::Info);
            } else {
                showToast(i18n_->tr("toasts.pitch_calib_done"), ToastKind::Info);
            }
        }
        ImGui::PopStyleColor(3);

        ImGui::SetCursorPosY(py + strip_h + m.sp_4);
    } else {
        // Calibrated: collapse into tiny subtle green Calibrated check pill + 1-click Turf Keying toggle pill.
        const std::string cal_lbl = i18n_->tr("pitch_mode.calibrated");
        const std::string turf_lbl = std::string(icons::kLayers) + " " + i18n_->tr("toolbar.turf_keying");
        const float chk_w = std::round(14.0f * s);
        const float cal_w = chk_w + ImGui::CalcTextSize(cal_lbl.c_str()).x + small_btn_pad_x * 2.0f;
        const float turf_w = ImGui::CalcTextSize(turf_lbl.c_str()).x + small_btn_pad_x * 2.0f;
        const float total_w = cal_w + strip_gap + turf_w;

        const float px = ImGui::GetCursorPosX() + std::max(0.0f, (avail_w - total_w) * 0.5f);
        const float py = ImGui::GetCursorPosY();
        ImGui::SetCursorPos(ImVec2(px, py));
        const ImVec2 cal_screen = ImGui::GetCursorScreenPos();

        const ImVec4 pos_bg(pal.semantic_positive.x, pal.semantic_positive.y, pal.semantic_positive.z, 0.14f);
        const ImVec4 pos_hov(pal.semantic_positive.x, pal.semantic_positive.y, pal.semantic_positive.z, 0.24f);
        ImGui::PushStyleColor(ImGuiCol_Button, pos_bg);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pos_hov);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, pos_hov);
        ImGui::PushStyleColor(ImGuiCol_Border, pal.semantic_positive);
        ImGui::PushStyleColor(ImGuiCol_Text, pal.semantic_positive);
        if (ImGui::Button("##InlineCalibCheckPill", ImVec2(cal_w, strip_btn_h))) {
            is_calibrating_pitch_ = !is_calibrating_pitch_;
            if (is_calibrating_pitch_) {
                active_tool_ = DrawingTool::Select;
                showToast(i18n_->tr("toasts.pitch_calib_started"), ToastKind::Info);
            }
        }
        ImGui::PopStyleColor(5);

        // Draw crisp vector checkmark + label inside the green pill
        const float cy = cal_screen.y + strip_btn_h * 0.5f;
        const float cx0 = cal_screen.x + small_btn_pad_x;
        const ImU32 pos_u32 = ThemePalette::toU32(pal.semantic_positive);
        dl->AddLine(ImVec2(cx0, cy), ImVec2(cx0 + 3.5f * s, cy + 3.5f * s), pos_u32, 1.8f);
        dl->AddLine(ImVec2(cx0 + 3.5f * s, cy + 3.5f * s), ImVec2(cx0 + 9.5f * s, cy - 3.5f * s), pos_u32, 1.8f);
        dl->AddText(
            ImVec2(cx0 + chk_w, cal_screen.y + (strip_btn_h - ImGui::GetTextLineHeight()) * 0.5f),
            pos_u32,
            cal_lbl.c_str()
        );
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("%s", i18n_->tr("pitch_mode.recalibrate_tip").c_str());
        }

        // Quick 1-click Turf Keying toggle pill right beside it
        ImGui::SetCursorPos(ImVec2(px + cal_w + strip_gap, py));
        bool& turf_on = editor_scene_graph_.scene().turf_key_enabled;
        if (turf_on) {
            ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_subtle);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.bg_control_hover);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.bg_control);
            ImGui::PushStyleColor(ImGuiCol_Border, pal.accent);
            ImGui::PushStyleColor(ImGuiCol_Text, pal.accent);
        } else {
            ImGui::PushStyleColor(ImGuiCol_Button, pal.bg_panel);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.bg_control_hover);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.bg_control);
            ImGui::PushStyleColor(ImGuiCol_Border, pal.border);
            ImGui::PushStyleColor(ImGuiCol_Text, pal.text_secondary);
        }
        if (ImGui::Button((turf_lbl + "##InlineTurfKeyPill").c_str(), ImVec2(turf_w, strip_btn_h))) {
            turf_on = !turf_on;
            persistEditorScene();
            showToast(
                i18n_->tr(turf_on ? "toasts.turf_keying_on" : "toasts.turf_keying_off"),
                ToastKind::Info
            );
        }
        ImGui::PopStyleColor(5);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("%s", i18n_->tr("telestration.turf_keying_tooltip").c_str());
        }

        ImGui::SetCursorPosY(py + strip_btn_h + m.sp_4);
    }

    ImGui::PopStyleVar(2);
}

std::vector<CommandPaletteItem> AppShell::buildCommandPaletteItems() {
    std::vector<CommandPaletteItem> items;
    if (i18n_ == nullptr) {
        return items;
    }

    // 1. Tagged Clips (shown in palette when query >= 1 char and a project has clips)
    if (clip_manager_ && !clip_manager_->clips().empty()) {
        const double fps = viewport_.hasVideo() ? viewport_.videoFps() : 30.0;
        for (const auto& clip : clip_manager_->clips()) {
            CommandPaletteItem it;
            it.category = PaletteCategory::Clips;
            it.id = "clip_" + clip.id;
            it.title = clip.label.empty() ? clip.id : clip.label;
            std::string sub = clip.group_name;
            if (!clip.player_label.empty()) {
                if (!sub.empty()) sub += " - ";
                sub += clip.player_label;
            }
            if (!sub.empty()) sub += "  ";
            sub += "[" + ViewportCanvas::formatTimecodeFf(clip.in_ms, fps) + "]";
            it.subtitle = std::move(sub);

            std::string extra = clip.notes;
            for (const auto& tg : clip.custom_tags) {
                extra += " " + tg;
            }
            it.search_text = std::move(extra);
            it.icon = icons::kTag;
            it.enabled = true;
            const std::string cid = clip.id;
            const TimecodeMs clip_in = clip.in_ms;
            it.on_execute = [this, cid, clip_in]() {
                if (active_tab_ != WorkspaceTab::Tagging && active_tab_ != WorkspaceTab::VideoEditor) {
                    active_tab_ = WorkspaceTab::Tagging;
                }
                if (clip_manager_) {
                    clip_manager_->selectClip(cid, false);
                }
                if (viewport_.hasVideo()) {
                    viewport_.seekToTimeMs(clip_in);
                }
            };
            items.push_back(std::move(it));
        }
    }

    // 2. Workspaces
    {
        auto addWs = [&](const char* id, const char* key, const char* icon, const char* sc, WorkspaceTab tab) {
            CommandPaletteItem it;
            it.category = PaletteCategory::Workspaces;
            it.id = id;
            it.title = i18n_->tr(key);
            it.icon = icon;
            it.shortcut = sc;
            it.on_execute = [this, tab]() { active_tab_ = tab; };
            items.push_back(std::move(it));
        };
        addWs("ws_tagging", "workspaces.tagging", icons::kTag,          "Ctrl+1", WorkspaceTab::Tagging);
        addWs("ws_editor",  "workspaces.editor",  icons::kClapperboard, "Ctrl+2", WorkspaceTab::VideoEditor);
        addWs("ws_board2d", "workspaces.board2d", icons::kLayoutGrid,   "Ctrl+3", WorkspaceTab::Board2D);
        addWs("ws_report",  "workspaces.report",  icons::kFileText,     "Ctrl+4", WorkspaceTab::PdfReport);
    }

    // 3. Studio Actions
    {
        auto addAct = [&](const char* id, std::string title, const char* icon, const char* sc, bool enabled, std::function<void()> fn) {
            CommandPaletteItem it;
            it.category = PaletteCategory::Actions;
            it.id = id;
            it.title = std::move(title);
            it.icon = icon;
            it.shortcut = sc;
            it.enabled = enabled;
            it.on_execute = std::move(fn);
            items.push_back(std::move(it));
        };

        addAct("act_new_proj", i18n_->tr("menus.file_new_project"), icons::kFileText, "", true, [this]() {
            new_project_modal_open_ = true;
            new_project_popup_req_ = true;
            np_error_msg_.clear();
        });
        addAct("act_open_proj", i18n_->tr("menus.file_open_project"), icons::kUpload, "", true, [this]() {
            promptOpenProjectDialog();
        });
        addAct("act_import_vid", i18n_->tr("menus.file_import_video"), icons::kFilm, "", true, [this]() {
            promptOpenVideoDialog();
        });
        addAct("act_save", i18n_->tr("menus.file_save_project"), icons::kFileText, "Ctrl+S",
               project_db_.isOpen() || settings_mgr_ != nullptr, [this]() {
            saveActiveProjectAndSettings();
        });

        const bool has_video_strip = sequenceHasTrack0Video(editor_sequence_);
        addAct("act_split_clip", i18n_->tr("command_palette.act_split_clip"), icons::kClapperboard, "S", has_video_strip, [this]() {
            active_tab_ = WorkspaceTab::VideoEditor;
            const TimecodeMs ph = timeline_panel_.playheadMs();
            std::string target_id = timeline_panel_.selectedStripId();
            if (target_id.empty()) {
                for (const auto* st : editor_sequence_.stripsAtTime(ph)) {
                    if (st->type == timeline::StripType::Video) {
                        target_id = st->id;
                        break;
                    }
                }
            }
            if (!target_id.empty()) {
                timeline::TimelineOperations ops(editor_sequence_, command_stack_, project_db_.isOpen() ? &project_db_ : nullptr);
                const auto res = ops.splitStripAt(target_id, ph);
                if (res.ok()) {
                    timeline_panel_.setSelectedStripId(res.value().right_strip_id);
                    showToast(i18n_->tr("command_palette.act_split_clip"), ToastKind::Success, true);
                } else {
                    showToast(res.error().message, ToastKind::Warning);
                }
            }
        });
        addAct("act_stop_frame", i18n_->tr("command_palette.act_stop_frame"), icons::kPause, "F", has_video_strip, [this]() {
            active_tab_ = WorkspaceTab::VideoEditor;
            const TimecodeMs ph = timeline_panel_.playheadMs();
            std::string target_id = timeline_panel_.selectedStripId();
            if (target_id.empty()) {
                for (const auto* st : editor_sequence_.stripsAtTime(ph)) {
                    if (st->type == timeline::StripType::Video) {
                        target_id = st->id;
                        break;
                    }
                }
            }
            if (!target_id.empty()) {
                timeline::TimelineOperations ops(editor_sequence_, command_stack_, project_db_.isOpen() ? &project_db_ : nullptr);
                const auto res = ops.addStopFrame(target_id, ph, 1000);
                if (res.ok()) {
                    showToast(i18n_->tr("toolbar.stop_frame"), ToastKind::Success, true);
                } else {
                    showToast(res.error().message, ToastKind::Warning);
                }
            }
        });
        addAct("act_calib_pitch", i18n_->tr("telestration.calibrate_pitch"), icons::kCrosshair, "", viewport_.hasVideo(), [this]() {
            active_tab_ = WorkspaceTab::VideoEditor;
            is_calibrating_pitch_ = true;
            active_tool_ = DrawingTool::Select;
            showToast(i18n_->tr("toasts.pitch_calib_started"), ToastKind::Info);
        });
        addAct("act_turf_key", i18n_->tr("command_palette.act_toggle_turf"), icons::kLayers, "", viewport_.hasVideo(), [this]() {
            bool& on = editor_scene_graph_.scene().turf_key_enabled;
            on = !on;
            persistEditorScene();
            showToast(i18n_->tr(on ? "toasts.turf_keying_on" : "toasts.turf_keying_off"), ToastKind::Info);
        });
        addAct("act_dual_screen", i18n_->tr("menus.view_dual_screen"), icons::kMonitor, "F11", true, [this]() {
            (void)toggleDualScreenPresenter();
        });
        addAct("act_export_mp4", i18n_->tr("menus.file_export_video"), icons::kFilm, "", !editor_sequence_.strips().empty(), [this]() {
            render_export_dialog_.openForMontage(active_project_dir_.empty() ? paths_->projectsDir() : active_project_dir_);
        });
        addAct("act_export_png", i18n_->tr("menus.file_export_still"), icons::kFilm, "",
               !editor_sequence_.strips().empty() || viewport_.hasVideo(), [this]() {
            if (editor_sequence_.strips().empty() && viewport_.hasVideo()) {
                ensureFullVideoOnTrack0(
                    editor_sequence_,
                    editor_scene_graph_,
                    timeline_panel_,
                    viewport_,
                    active_project_media_id_,
                    project_db_.isOpen() ? &project_db_ : nullptr,
                    true
                );
            }
            render_export_dialog_.openForStillFrame(
                editor_sequence_.strips().empty() ? viewport_.currentTimeMs() : timeline_panel_.playheadMs(),
                active_project_dir_.empty() ? paths_->projectsDir() : active_project_dir_
            );
        });
        addAct("act_settings", i18n_->tr("menus.file_settings"), icons::kSettings, "Ctrl+,", true, [this]() {
            settings_modal_.open();
        });
        addAct("act_quick_start", i18n_->tr("menus.help_quick_start"), icons::kFileText, "", true, [this]() {
            if (settings_mgr_ != nullptr) {
                guided_tour_.reopen(settings_mgr_->mutableSettings().guided_tour);
                if (paths_ != nullptr) {
                    (void)settings_mgr_->save(paths_->settingsPath());
                }
            }
            if (!project_db_.isOpen() && !viewport_.hasVideo()) {
                start_screen_active_ = true;
            }
        });
    }

    // 4. Settings Tabs
    {
        struct SetTabDef {
            const char* id;
            const char* key;
            int tab_idx;
        };
        static constexpr std::array<SetTabDef, 7> kSetTabs = {{
            {"set_appearance",  "settings.tabs.appearance",  0},
            {"set_language",    "settings.tabs.language",    1},
            {"set_hardware",    "settings.tabs.hardware",    2},
            {"set_tracking",    "settings.tabs.tracking",    3},
            {"set_shortcuts",   "settings.tabs.shortcuts",   4},
            {"set_storage",     "settings.tabs.storage",     5},
            {"set_diagnostics", "settings.tabs.diagnostics", 6}
        }};
        const std::string settings_prefix = i18n_->tr("toolbar.settings");
        for (const auto& st : kSetTabs) {
            CommandPaletteItem it;
            it.category = PaletteCategory::Settings;
            it.id = st.id;
            it.title = i18n_->tr(st.key);
            it.subtitle = settings_prefix;
            it.icon = icons::kSettings;
            const int tab_idx = st.tab_idx;
            it.on_execute = [this, tab_idx]() { openSettingsTab(tab_idx); };
            items.push_back(std::move(it));
        }
    }

    return items;
}

void AppShell::markTourStepCompleted(int step_index) {
    if (settings_mgr_ == nullptr) {
        return;
    }
    bool changed = false;
    guided_tour_.markStepDone(settings_mgr_->mutableSettings().guided_tour, step_index, changed);
    if (changed && paths_ != nullptr) {
        (void)settings_mgr_->save(paths_->settingsPath());
    }
}

void AppShell::handleTourShowMe(int step_index) {
    if (i18n_ == nullptr) {
        return;
    }
    switch (step_index) {
        case 0:
            if (!project_db_.isOpen() && !viewport_.hasVideo()) {
                start_screen_active_ = true;
            }
            guided_tour_.triggerSpotlight("demo_btn", i18n_->tr("guided_tour.spot_step1"));
            break;
        case 1:
            start_screen_active_ = false;
            show_coding_panel_ = true;
            active_tab_ = WorkspaceTab::Tagging;
            guided_tour_.triggerSpotlight("coding_pad", i18n_->tr("guided_tour.spot_step2"));
            break;
        case 2:
            start_screen_active_ = false;
            active_tab_ = WorkspaceTab::VideoEditor;
            guided_tour_.triggerSpotlight("draw_rail", i18n_->tr("guided_tour.spot_step3"));
            break;
        case 3:
            start_screen_active_ = false;
            active_tab_ = WorkspaceTab::VideoEditor;
            guided_tour_.triggerSpotlight("stop_frame_btn", i18n_->tr("guided_tour.spot_step4"));
            break;
        case 4:
            start_screen_active_ = false;
            guided_tour_.triggerSpotlight("export_btn", i18n_->tr("guided_tour.spot_step5"));
            break;
        default:
            break;
    }
}

void AppShell::launchInteractiveDemo() {
    if (paths_ == nullptr || hw_ == nullptr || settings_mgr_ == nullptr || i18n_ == nullptr) {
        return;
    }

    const std::filesystem::path demo_dir = paths_->assetsDir() / L"demo";
    const std::filesystem::path demo_mp4 = demo_dir / L"replaylark_demo_pitch.mp4";
    const std::filesystem::path demo_preset = demo_dir / L"demo_preset.json";

    std::error_code ec;
    if (!std::filesystem::exists(demo_mp4, ec)) {
        const auto gen_res = DemoAssetGenerator::generate(*paths_, *hw_);
        if (!gen_res.ok()) {
            showToast(gen_res.error().message, ToastKind::Error);
            return;
        }
    }

    closeProject();

    const auto vp_res = viewport_.openVideo(demo_mp4, *hw_, settings_mgr_->settings(), paths_->cacheDir());
    if (!vp_res.ok()) {
        showToast(i18n_->tr("toasts.video_open_failed") + ": " + vp_res.error().message, ToastKind::Error);
        return;
    }
    opened_video_path_ = demo_mp4;

    // Create writable demo project inside <data_dir>/demo_session/ so read-only Program Files installs work 100%.
    const std::filesystem::path demo_proj_parent = paths_->dataDir();
    const std::filesystem::path demo_proj_dir = demo_proj_parent / L"demo_session";
    std::filesystem::remove_all(demo_proj_dir, ec);
    const std::filesystem::path boards_dir = paths_->assetsDir() / L"templates" / L"coding_boards";
    const auto sess_res = ProjectSession::createMatchProject(
        project_db_,
        demo_proj_parent,
        "demo_session",
        demo_mp4,
        boards_dir,
        "Pro_Tactical.json"
    );
    if (sess_res.ok() && sess_res.value().primary_media.has_value()) {
        const auto& sess = sess_res.value();
        active_project_dir_ = sess.project_dir;
        active_project_media_id_ = sess.primary_media->id;
        if (!sess.coding_board.buttons().empty()) {
            coding_board_ = sess.coding_board;
            coding_board_.setColumns(2);
        }
        if (clip_manager_) {
            (void)clip_manager_->loadFromDatabase(active_project_media_id_, viewport_.durationMs());
        }
    }

    // Load exact 3D homography, HSV turf keying params, 4 sample clips, and starter 3D scene from demo_preset.json.
    editor_scene_graph_ = telestration::SceneGraph();
    editor_scene_graph_.scene().id = "editor_scene_default";
    editor_scene_graph_.scene().media_id = active_project_media_id_;
    editor_scene_graph_.scene().mode = telestration::DrawMode::Hybrid3D;
    draw_mode_idx_ = static_cast<int>(telestration::DrawMode::Hybrid3D);
    editor_scene_graph_.scene().turf_key_enabled = true;
    editor_pitch_model_ = vision::PitchModel::createFifa105x68();
    calib_points_.clear();
    has_editor_homography_ = false;

    std::ifstream ifs(demo_preset, std::ios::binary);
    if (ifs.is_open()) {
        try {
            std::ostringstream ss;
            ss << ifs.rdbuf();
            const nlohmann::json preset = nlohmann::json::parse(ss.str());

            if (preset.contains("calib_points") && preset["calib_points"].is_array()) {
                for (const auto& pt : preset["calib_points"]) {
                    if (pt.contains("image_px") && pt.contains("pitch_m") &&
                        pt["image_px"].is_array() && pt["image_px"].size() == 2 &&
                        pt["pitch_m"].is_array() && pt["pitch_m"].size() == 2) {
                        calib_points_.push_back(vision::PointCorrespondence{
                            Vec2{pt["image_px"][0].get<float>(), pt["image_px"][1].get<float>()},
                            Vec2{pt["pitch_m"][0].get<float>(), pt["pitch_m"][1].get<float>()}
                        });
                    }
                }
                recomputeEditorHomography();
            }

            if (preset.contains("turf_params") && preset["turf_params"].is_object()) {
                const auto& tp = preset["turf_params"];
                auto& dst = editor_scene_graph_.scene().turf_params;
                dst.h_min = tp.value("hue_min", 40.0f);
                dst.h_max = tp.value("hue_max", 74.0f);
                dst.s_min = tp.value("sat_min", 0.25f) * 255.0f;
                dst.v_min = tp.value("val_min", 0.18f) * 255.0f;
                dst.feather = tp.value("softness", 0.08f);
                dst.key_strength = 0.92f;
            }

            if (clip_manager_ && preset.contains("sample_clips") && preset["sample_clips"].is_array()) {
                std::vector<TaggedClip> sample_clips;
                int c_idx = 1;
                for (const auto& cj : preset["sample_clips"]) {
                    TaggedClip c;
                    c.id = "demo_clip_" + std::to_string(c_idx++);
                    c.media_id = active_project_media_id_;
                    c.label = cj.value("label", "Clip");
                    c.group_name = cj.value("group_name", "Attack");
                    c.player_label = cj.value("player_label", "");
                    c.notes = cj.value("notes", "");
                    c.color_hex = cj.value("color_hex", "#5B4CE6");
                    c.in_ms = cj.value("in_ms", int64_t{0});
                    c.out_ms = cj.value("out_ms", int64_t{3500});
                    sample_clips.push_back(std::move(c));
                }
                if (!sample_clips.empty()) {
                    (void)clip_manager_->importClipsBatch(std::move(sample_clips));
                }
            }

            if (preset.contains("starter_scene") && preset["starter_scene"].is_object()) {
                const auto& sc = preset["starter_scene"];
                if (sc.contains("spotlight_pitch_m") && sc["spotlight_pitch_m"].size() == 2) {
                    auto sp = std::make_unique<telestration::SpotlightObject>();
                    sp->id = "gobj_demo_spot";
                    sp->center = Vec2{sc["spotlight_pitch_m"][0].get<float>(), sc["spotlight_pitch_m"][1].get<float>()};
                    sp->style.primary_color = "#FACC15";
                    sp->style.diameter_m = 3.2f;
                    sp->start_offset_ms = 0;
                    sp->duration_ms = 15000;
                    sp->z_order = 0;
                    editor_scene_graph_.addObject(std::move(sp));
                }
                if (sc.contains("ring_pitch_m") && sc["ring_pitch_m"].size() == 2) {
                    auto rg = std::make_unique<telestration::PlayerRingObject>();
                    rg->id = "gobj_demo_ring";
                    rg->center = Vec2{sc["ring_pitch_m"][0].get<float>(), sc["ring_pitch_m"][1].get<float>()};
                    rg->style.primary_color = "#38BDF8";
                    rg->style.diameter_m = 2.8f;
                    rg->start_offset_ms = 0;
                    rg->duration_ms = 15000;
                    rg->z_order = 1;
                    editor_scene_graph_.addObject(std::move(rg));
                }
                if (sc.contains("arrow_start_m") && sc["arrow_start_m"].size() == 2 &&
                    sc.contains("arrow_end_m") && sc["arrow_end_m"].size() == 2) {
                    auto ar = std::make_unique<telestration::ArrowPathObject>();
                    ar->id = "gobj_demo_arrow";
                    ar->start_pt = Vec2{sc["arrow_start_m"][0].get<float>(), sc["arrow_start_m"][1].get<float>()};
                    ar->end_pt = Vec2{sc["arrow_end_m"][0].get<float>(), sc["arrow_end_m"][1].get<float>()};
                    if (sc.contains("arrow_ctrl_m") && sc["arrow_ctrl_m"].size() == 2) {
                        ar->control_pt = Vec2{sc["arrow_ctrl_m"][0].get<float>(), sc["arrow_ctrl_m"][1].get<float>()};
                    }
                    ar->style.primary_color = "#FACC15";
                    ar->style.dashed = true;
                    ar->start_offset_ms = 0;
                    ar->duration_ms = 15000;
                    ar->z_order = 2;
                    selected_editor_obj_id_ = ar->id;
                    editor_scene_graph_.addObject(std::move(ar));
                }
            }
        } catch (...) {
        }
    }

    ensureFullVideoOnTrack0(
        editor_sequence_,
        editor_scene_graph_,
        timeline_panel_,
        viewport_,
        active_project_media_id_,
        project_db_.isOpen() ? &project_db_ : nullptr,
        true
    );
    persistEditorScene();
    viewport_.seekToTimeMs(6500);
    timeline_panel_.setPlayheadMs(6500);
    g_last_synced_vp_ms = 6500;
    clip_list_panel_.setActiveVideoSource(demo_mp4, paths_->cacheDir());

    start_screen_active_ = false;
    active_tab_ = WorkspaceTab::VideoEditor;
    tour_baseline_clip_count_ = clip_manager_ ? clip_manager_->clips().size() : 0;

    guided_tour_.reopen(settings_mgr_->mutableSettings().guided_tour);
    markTourStepCompleted(0);
    showToast(i18n_->tr("start_screen.demo_loaded_toast"), ToastKind::Success);
}

void AppShell::startAutoSuggestScanAsync() {
    if (is_scanning_suggestions_ || !ai_thread_pool_ ||
        paths_ == nullptr || hw_ == nullptr || settings_mgr_ == nullptr || i18n_ == nullptr) {
        return;
    }
    if (!viewport_.hasVideo() || viewport_.loadedVideoPath().empty()) {
        showToast(i18n_->tr("tooltips.import_video_first"), ToastKind::Warning);
        return;
    }

    suggest_cancel_flag_.store(false, std::memory_order_relaxed);
    is_scanning_suggestions_ = true;
    {
        std::lock_guard<std::mutex> lock(suggest_progress_mutex_);
        suggest_progress_shared_ = 0.0f;
        suggest_stage_shared_ = "auto_suggest.stage_audio";
    }

    const auto& s = settings_mgr_->settings();
    MatchScanOptions opts;
    opts.video_path = viewport_.loadedVideoPath();
    opts.optional_yolo_model_path = vision::OnnxDetectorTracker::resolveYoloModelPath(
        paths_->modelsDir(),
        s.custom_yolo_model_path
    );
    opts.hw = *hw_;
    opts.decode_backend = s.decode_backend;
    opts.force_cpu = (s.onnx_execution_provider == "cpu_only") ||
                     (hw_->tier == HardwareTier::Tier0_LegacyCpu);
    opts.cancel_flag = &suggest_cancel_flag_;
    opts.progress_cb = [this](float p, const std::string& stage_key) {
        std::lock_guard<std::mutex> lock(suggest_progress_mutex_);
        suggest_progress_shared_ = p;
        suggest_stage_shared_ = stage_key;
    };

    suggest_future_ = ai_thread_pool_->submit([opts = std::move(opts)]() -> Result<MatchScanResult> {
        return MatchMomentScanner::scan(opts);
    });
}

void AppShell::cancelAutoSuggestScan() {
    suggest_cancel_flag_.store(true, std::memory_order_relaxed);
    if (suggest_future_.valid()) {
        try {
            (void)suggest_future_.get();
        } catch (...) {
        }
    }
    is_scanning_suggestions_ = false;
}

void AppShell::pollAutoSuggestScan() {
    if (!is_scanning_suggestions_ || !suggest_future_.valid()) {
        return;
    }
    if (suggest_future_.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        return;
    }
    is_scanning_suggestions_ = false;
    auto res = suggest_future_.get();
    if (!res.ok()) {
        showToast(res.error().message, ToastKind::Warning);
        return;
    }
    match_scan_result_ = std::move(res.value());
    if (match_scan_result_.cancelled) {
        showToast(i18n_->tr("auto_suggest.cancelled_toast"), ToastKind::Info);
        return;
    }

    const int n = match_scan_result_.pendingCount();
    if (n > 0) {
        clip_list_panel_.setActiveTab(1);
    }
    char msg[128] = {};
    std::snprintf(
        msg,
        sizeof(msg),
        "%s %d %s",
        i18n_->tr("auto_suggest.found_prefix").c_str(),
        n,
        i18n_->tr("auto_suggest.found_suffix").c_str()
    );
    showToast(msg, n > 0 ? ToastKind::Success : ToastKind::Info);
}

void AppShell::acceptSuggestedMoment(const std::string& suggestion_id) {
    if (!clip_manager_) {
        return;
    }
    for (auto& sg : match_scan_result_.suggestions) {
        if (sg.id == suggestion_id && sg.status == SuggestionStatus::Pending) {
            TaggedClip c;
            c.id = "clip_" + sg.id + "_" + std::to_string(sg.timestamp_ms);
            c.media_id = active_project_media_id_;
            c.label = sg.suggested_label;
            c.group_name = sg.group_name;
            c.color_hex = sg.color_hex;
            c.in_ms = sg.start_ms;
            c.out_ms = sg.end_ms;
            c.notes = "Auto-suggested (" + std::to_string(static_cast<int>(std::lround(sg.confidence * 100.0f))) + "%)";
            std::vector<TaggedClip> batch;
            batch.push_back(std::move(c));
            const auto res = clip_manager_->importClipsBatch(std::move(batch));
            if (res.ok()) {
                sg.status = SuggestionStatus::Accepted;
                markTourStepCompleted(1);
                showToast(i18n_->tr("auto_suggest.accepted_toast") + ": " + sg.suggested_label, ToastKind::Success, true);
            } else {
                showToast(res.error().message, ToastKind::Warning);
            }
            return;
        }
    }
}

void AppShell::skipSuggestedMoment(const std::string& suggestion_id) {
    for (auto& sg : match_scan_result_.suggestions) {
        if (sg.id == suggestion_id && sg.status == SuggestionStatus::Pending) {
            sg.status = SuggestionStatus::Skipped;
            return;
        }
    }
}

void AppShell::acceptAllHighConfSuggestions() {
    if (!clip_manager_) {
        return;
    }
    std::vector<TaggedClip> batch;
    std::vector<size_t> accepted_indices;
    for (size_t i = 0; i < match_scan_result_.suggestions.size(); ++i) {
        const auto& sg = match_scan_result_.suggestions[i];
        if (sg.status == SuggestionStatus::Pending && sg.confidence >= 0.75f) {
            TaggedClip c;
            c.id = "clip_" + sg.id + "_" + std::to_string(sg.timestamp_ms);
            c.media_id = active_project_media_id_;
            c.label = sg.suggested_label;
            c.group_name = sg.group_name;
            c.color_hex = sg.color_hex;
            c.in_ms = sg.start_ms;
            c.out_ms = sg.end_ms;
            c.notes = "Auto-suggested (" + std::to_string(static_cast<int>(std::lround(sg.confidence * 100.0f))) + "%)";
            batch.push_back(std::move(c));
            accepted_indices.push_back(i);
        }
    }
    if (batch.empty()) {
        return;
    }
    const auto res = clip_manager_->importClipsBatch(std::move(batch));
    if (res.ok()) {
        for (size_t idx : accepted_indices) {
            match_scan_result_.suggestions[idx].status = SuggestionStatus::Accepted;
        }
        markTourStepCompleted(1);
        showToast(
            i18n_->tr("auto_suggest.accepted_toast") + " (" + std::to_string(accepted_indices.size()) + ")",
            ToastKind::Success,
            true
        );
    }
}

} // namespace replaylark
