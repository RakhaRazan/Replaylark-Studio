#include "ui/AppShell.hpp"
#include "ui/IconsLucide.hpp"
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
#include <chrono>
#include <cstdio>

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

    return Result<void>::success();
}

void AppShell::onFilesDropped(GLFWwindow* window, int path_count, const char** paths) {
    if (window == nullptr || path_count <= 0 || paths == nullptr || paths[0] == nullptr) {
        return;
    }
    auto* self = static_cast<AppShell*>(glfwGetWindowUserPointer(window));
    if (self != nullptr) {
        const std::filesystem::path dropped = PortablePaths::utf8ToWide(paths[0]);
        self->openVideoFile(dropped);
    }
}

void AppShell::openVideoFile(const std::filesystem::path& path) {
    if (path.empty() || hw_ == nullptr || settings_mgr_ == nullptr || paths_ == nullptr) {
        return;
    }
    opened_video_path_ = path;
    const auto vp_res = viewport_.openVideo(path, *hw_, settings_mgr_->settings(), paths_->cacheDir());
    if (!vp_res.ok()) {
        showToast("Gagal membuka video: " + vp_res.error().message, ToastKind::Error);
        return;
    }

    // Create or open a project session for this video so tagging & Undo/Redo persist to SQLite.
    command_stack_.clear();
    project_db_.close();
    active_project_media_id_.clear();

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

    clip_list_panel_.setActiveVideoSource(path, paths_->cacheDir());
    showToast(
        "Video dimuat: " + PortablePaths::wideToUtf8(path.filename().wstring()),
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

    active_tab_ = WorkspaceTab::Tagging;
    showToast(
        "Proyek dibuka: " + PortablePaths::wideToUtf8(project_dir.filename().wstring()),
        ToastKind::Success
    );
    return Result<void>::success();
}

void AppShell::closeProject() {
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
    if (clip_manager_) {
        clip_manager_->clearSelection();
    }
    board2d_documents_.clear();
    board2d_documents_.push_back(board2d::BoardDocument::createDefault());
    board2d_panel_.resetSelection();
    board2d_panel_.stopPlayback();
}

void AppShell::promptOpenVideoDialog() {
    const auto picked = gl_ctx_.showOpenVideoDialog();
    if (!picked.empty()) {
        openVideoFile(picked);
    }
}

void AppShell::shutdown() noexcept {
    // 1. Stop all background workers before releasing OpenGL or SQLite resources (Audit Gate A1).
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

    // In Workspace 1 (Tagging), HotkeyRouter owns keyboard routing (including transport + undo/redo).
    pollAsyncProjectCreation();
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
    const UiMetrics& m = theme_.metrics();

    renderTopBar(w);

    const float work_y = m.header_h;
    const float work_h = std::max(100.0f, h - m.header_h - m.status_bar_h);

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
        h - m.status_bar_h
    );

    if (active_tab_ == WorkspaceTab::Tagging) {
        lineup_overlay_panel_.render(theme_, *i18n_, viewport_);
    }
    renderNewProjectModal();
    renderRelinkVideoModal();
    renderAboutModal();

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
    const float bar_h = m.header_h;

    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(width, bar_h));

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

    if (ImGui::Begin("##TopBar", nullptr, kBarFlags)) {
        // Bottom hairline divider
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddLine(
            ImVec2(0.0f, bar_h - 1.0f),
            ImVec2(width, bar_h - 1.0f),
            ThemePalette::toU32(pal.border),
            1.0f
        );

        // ---------------------------------------------------------------------
        // LEFT: Logo mark (rendered once) + lowercase "replaylark" + menus
        // ---------------------------------------------------------------------
        float cur_x = m.topbar_inset_x;
        const ImTextureID logo_id = theme_.activeLogoTextureId();
        if (logo_id != 0) {
            const float logo_sz = std::round(22.0f * theme_.dpiScale());
            ImGui::SetCursorPos(ImVec2(cur_x, (bar_h - logo_sz) * 0.5f));
            ImGui::Image(logo_id, ImVec2(logo_sz, logo_sz));
            cur_x += logo_sz + m.sp_8;
        }

        ImGui::PushFont(theme_.fontPanelTitle());
        const ImVec2 wm_sz = ImGui::CalcTextSize("replaylark");
        ImGui::SetCursorPos(ImVec2(cur_x, (bar_h - wm_sz.y) * 0.5f));
        ImGui::TextColored(pal.text_primary, "replaylark");
        ImGui::PopFont();
        cur_x += wm_sz.x + m.sp_12;

        // Subtle vertical divider between brand mark and menu bar items
        dl->AddLine(
            ImVec2(cur_x, bar_h * 0.28f),
            ImVec2(cur_x, bar_h * 0.72f),
            ThemePalette::toU32(pal.border),
            1.0f
        );
        cur_x += m.sp_12;

        const float menu_h = m.control_h_sm;
        const float menu_y = (bar_h - menu_h) * 0.5f;
        auto menuButton = [&](const std::string& text, const char* id_suffix, const char* popup_id) {
            const float btn_w = ImGui::CalcTextSize(text.c_str()).x + m.sp_16;
            ImGui::SetCursorPos(ImVec2(cur_x, menu_y));
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.bg_control_hover);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.bg_control);
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_Text, pal.text_secondary);
            if (ImGui::Button((text + id_suffix).c_str(), ImVec2(btn_w, menu_h))) {
                ImGui::OpenPopup(popup_id);
            }
            ImGui::PopStyleColor(5);
            cur_x += btn_w + m.sp_4;
        };

        menuButton(i18n_->tr("menus.file"), "##MenuFile", "##PopupFile");
        if (ImGui::BeginPopup("##PopupFile")) {
            if (ImGui::MenuItem((i18n_->tr("menus.file_new_project") + "...").c_str())) {
                new_project_modal_open_ = true;
                new_project_popup_req_ = true;
                np_error_msg_.clear();
            }
            if (ImGui::MenuItem((i18n_->tr("menus.file_open_project") + "...").c_str())) {
                promptOpenProjectDialog();
            }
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
            if (ImGui::MenuItem(i18n_->tr("menus.file_save_project").c_str(), "Ctrl+S", false, project_db_.isOpen() || settings_mgr_ != nullptr)) {
                saveActiveProjectAndSettings();
            }
            const bool proj_open = project_db_.isOpen();
            if (ImGui::MenuItem(i18n_->tr("tagging.close_project").c_str(), nullptr, false, proj_open)) {
                closeProject();
                showToast("Proyek ditutup", ToastKind::Info);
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

        menuButton(i18n_->tr("menus.edit"), "##MenuEdit", "##PopupEdit");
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

        menuButton(i18n_->tr("menus.view"), "##MenuView", "##PopupView");
        if (ImGui::BeginPopup("##PopupView")) {
            if (ImGui::MenuItem(i18n_->tr("menus.view_coding_board").c_str(), nullptr, &show_coding_panel_)) {
                showToast(
                    show_coding_panel_ ? "Panel Papan Tagging ditampilkan" : "Panel Papan Tagging disembunyikan",
                    ToastKind::Info
                );
            }
            if (ImGui::MenuItem(i18n_->tr("menus.view_clip_manager").c_str(), nullptr, &show_clip_panel_)) {
                showToast(
                    show_clip_panel_ ? "Panel Daftar Klip ditampilkan" : "Panel Daftar Klip disembunyikan",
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

        menuButton(i18n_->tr("menus.tools"), "##MenuTools", "##PopupTools");
        if (ImGui::BeginPopup("##PopupTools")) {
            if (ImGui::MenuItem(i18n_->tr("menus.view_dual_screen").c_str(), "F11")) {
                (void)toggleDualScreenPresenter();
            }
            const bool has_vid = viewport_.hasVideo();
            if (ImGui::MenuItem(i18n_->tr("telestration.calibrate_pitch").c_str(), nullptr, false, has_vid)) {
                active_tab_ = WorkspaceTab::VideoEditor;
                is_calibrating_pitch_ = true;
                active_tool_ = DrawingTool::Select;
                showToast("Mode kalibrasi lapangan aktif - klik 4 titik di lapangan", ToastKind::Info);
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

        menuButton(i18n_->tr("menus.help"), "##MenuHelp", "##PopupHelp");
        if (ImGui::BeginPopup("##PopupHelp")) {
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

        // ---------------------------------------------------------------------
        // DEAD-CENTER: 4 equal-height 32 px workspace tabs with 16 px Lucide icons
        // ---------------------------------------------------------------------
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

        const float ctrl_h = m.control_h;
        const float ctrl_y = (bar_h - ctrl_h) * 0.5f;
        const float seg_pad = 3.0f;
        const float seg_tab_h = std::max(24.0f, ctrl_h - seg_pad * 2.0f);
        const float seg_tab_y = ctrl_y + seg_pad;
        const float tab_gap = 3.0f;

        std::array<std::string, 4> tab_texts;
        std::array<float, 4> tab_widths{};
        float total_tabs_w = seg_pad * 2.0f;
        for (size_t i = 0; i < 4; ++i) {
            tab_texts[i] = std::string(kTabs[i].icon) + "  " + i18n_->tr(kTabs[i].label_key);
            tab_widths[i] = ImGui::CalcTextSize(tab_texts[i].c_str()).x + m.sp_24;
            total_tabs_w += tab_widths[i];
            if (i > 0) total_tabs_w += tab_gap;
        }

        // ---------------------------------------------------------------------
        // RIGHT: Dual-Screen & Settings buttons with generous horizontal inset
        // ---------------------------------------------------------------------
        const std::string dual_txt = std::string(icons::kMonitor) + "  " + i18n_->tr("toolbar.dual_screen");
        const std::string set_txt = std::string(icons::kSettings) + "  " + i18n_->tr("toolbar.settings");
        const float dual_w = ImGui::CalcTextSize(dual_txt.c_str()).x + m.sp_24;
        const float set_w = ImGui::CalcTextSize(set_txt.c_str()).x + m.sp_24;
        const float right_gap = m.sp_8;
        const float right_total_w = dual_w + right_gap + set_w;
        const float right_start_x = width - m.topbar_inset_x - right_total_w;

        const float seg_track_x = std::clamp(
            (width - total_tabs_w) * 0.5f,
            cur_x + m.sp_12,
            std::max(cur_x + m.sp_12, right_start_x - m.sp_12 - total_tabs_w)
        );

        // Rounded segmented workspace tab container
        dl->AddRectFilled(
            ImVec2(seg_track_x, ctrl_y),
            ImVec2(seg_track_x + total_tabs_w, ctrl_y + ctrl_h),
            ThemePalette::toU32(pal.bg_app),
            m.radius_panel
        );
        dl->AddRect(
            ImVec2(seg_track_x, ctrl_y),
            ImVec2(seg_track_x + total_tabs_w, ctrl_y + ctrl_h),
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
            }
            if (active) {
                // Crisp unmistakable active bottom indicator pill inside the segmented tab
                const float ind_inset = 10.0f;
                dl->AddRectFilled(
                    ImVec2(tab_x + ind_inset, seg_tab_y + seg_tab_h - 2.5f),
                    ImVec2(tab_x + tab_widths[i] - ind_inset, seg_tab_y + seg_tab_h - 0.5f),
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

        ImGui::SetCursorPos(ImVec2(right_start_x + dual_w + right_gap, ctrl_y));
        ImGui::PushStyleColor(ImGuiCol_Button, pal.bg_card);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.bg_control_hover);
        ImGui::PushStyleColor(ImGuiCol_Border, pal.border);
        if (ImGui::Button((set_txt + "##TopSettings").c_str(), ImVec2(set_w, ctrl_h))) {
            settings_modal_.open();
        }
        ImGui::PopStyleColor(3);
    }
    ImGui::End();

    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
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

                clip_list_panel_.render(
                    *clip_manager_,
                    coding_board_,
                    theme_,
                    *i18n_,
                    viewport_.hasVideo(),
                    viewport_.currentTimeMs(),
                    viewport_.durationMs(),
                    viewport_.videoFps(),
                    cl_callbacks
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
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        const float kGap = m.panel_gap;
        const float top_h = std::max(200.0f, avail.y - timeline_height_ - kGap);
        const float rail_w = m.tool_rail_w;
        const float insp_w = m.right_panel_w;
        const float vp_w = std::max(260.0f, avail.x - rail_w - insp_w - kGap * 2.0f);

        // Keyboard tool shortcuts (V = Select, 1..8 = Drawing Tools, Delete = Delete selected graphic).
        // Note: Global Ctrl+Z / Ctrl+Y / Ctrl+S / F11 are handled once in handleTaggingHotkeys().
        if (!ImGui::GetIO().WantTextInput && !settings_modal_.isOpen() && !render_export_dialog_.isOpen()) {
            const ImGuiIO& eio = ImGui::GetIO();
            if (!eio.KeyCtrl && !eio.KeyAlt) {
                if (ImGui::IsKeyPressed(ImGuiKey_V, false)) {
                    active_tool_ = DrawingTool::Select;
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
                if (ImGui::IsKeyPressed(ImGuiKey_Delete, false) && !selected_editor_obj_id_.empty()) {
                    deleteEditorObjectCommand(selected_editor_obj_id_);
                }
            }
        }

        // Left 56 px vertical DrawingToolbar rail
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.sp_8, m.sp_8));
        ImGui::BeginChild("##EditorToolRail", ImVec2(rail_w, top_h), ImGuiChildFlags_Border,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        {
            DrawingToolbarCallbacks tb_cb;
            tb_cb.on_mode_changed = [this](telestration::DrawMode m_new) {
                draw_mode_idx_ = static_cast<int>(m_new);
                persistEditorScene();
                const char* mode_name = (m_new == telestration::DrawMode::Static) ? "Static 2D"
                    : (m_new == telestration::DrawMode::Hybrid3D ? "Hybrid 3D" : "Dynamic 3D");
                showToast(std::string("Mode gambar: ") + mode_name, ToastKind::Info);
            };
            tb_cb.on_toggle_calibration = [this]() {
                is_calibrating_pitch_ = !is_calibrating_pitch_;
                if (is_calibrating_pitch_) {
                    active_tool_ = DrawingTool::Select;
                    showToast("Mode kalibrasi lapangan aktif - klik 4 titik referensi", ToastKind::Info);
                } else {
                    showToast("Mode kalibrasi lapangan selesai", ToastKind::Info);
                }
            };
            tb_cb.on_toggle_turf_keying = [this](bool enabled) {
                persistEditorScene();
                showToast(enabled ? "Turf Keying (overlay di bawah pemain) aktif" : "Turf Keying nonaktif", ToastKind::Info);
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
            if (drawing_toolbar_.shouldShowLongClipBanner(editor_scene_graph_.scene().mode, clip_dur_ms)) {
                ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.card);
                if (ImGui::BeginChild("##LongClipTipBanner", ImVec2(-1.0f, 32.0f), ImGuiChildFlags_Border)) {
                    ImGui::TextColored(pal.warning, "%s", i18n_->tr("telestration.dynamic_long_clip_tip").c_str());
                    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 24.0f);
                    if (Ui::IconButton((std::string(icons::kX) + "##DismissTip").c_str(), theme_, 22.0f)) {
                        drawing_toolbar_.dismissLongClipBanner();
                    }
                }
                ImGui::EndChild();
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
            tele.on_move_object_delta = [this](const std::string& id, Vec2 delta) {
                if (auto* obj = editor_scene_graph_.findObject(id)) {
                    obj->offsetPosition(delta);
                }
            };
            tele.on_scene_committed = [this]() { persistEditorScene(); };
            tele.on_duplicate_object = [this](const std::string& id) { duplicateEditorObjectCommand(id); };
            tele.on_delete_object = [this](const std::string& id) { deleteEditorObjectCommand(id); };
            tele.on_correct_position = [this](const std::string& id) {
                if (auto* obj = editor_scene_graph_.findObject(id)) {
                    const int64_t f_idx = static_cast<int64_t>(
                        (static_cast<double>(viewport_.currentTimeMs()) * std::max(1.0, viewport_.videoFps())) / 1000.0
                    );
                    if (!obj->linked_entity_id.empty()) {
                        auto& ed = entity_tracks_[obj->linked_entity_id];
                        const auto cur = ed.sampleEntityPosition(f_idx).value_or(Vec2{640.0f, 360.0f});
                        ed.correctPosition(f_idx, cur, std::nullopt, viewport_.currentTimeMs());
                    }
                    showToast(i18n_->tr("telestration.correct_position"));
                }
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
            insp_cb.on_duplicate_object = [this](const std::string& id) { duplicateEditorObjectCommand(id); };
            insp_cb.on_delete_object = [this](const std::string& id) { deleteEditorObjectCommand(id); };
            insp_cb.on_start_player_tracking = [this](const std::string& id) {
                if (auto* obj = editor_scene_graph_.findObject(id)) {
                    if (obj->linked_entity_id.empty()) {
                        obj->linked_entity_id = "ent_" + obj->id;
                    }
                    tracking_ui_state_.is_tracking_async = false;
                    tracking_ui_state_.progress = 1.0f;
                    tracking_ui_state_.status_text = "0 MB VRAM Classical KCF Ready";
                    showToast(i18n_->tr("telestration.track_player"));
                    persistEditorScene();
                }
            };
            insp_cb.on_cancel_player_tracking = [this]() {
                cancelAutoTrackAllPlayers();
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
                if (auto* obj = editor_scene_graph_.findObject(id)) {
                    const int64_t f_idx = static_cast<int64_t>(
                        (static_cast<double>(viewport_.currentTimeMs()) * std::max(1.0, viewport_.videoFps())) / 1000.0
                    );
                    if (!obj->linked_entity_id.empty()) {
                        auto& ed = entity_tracks_[obj->linked_entity_id];
                        const auto cur = ed.sampleEntityPosition(f_idx).value_or(Vec2{640.0f, 360.0f});
                        ed.correctPosition(f_idx, cur, std::nullopt, viewport_.currentTimeMs());
                    }
                    showToast(i18n_->tr("telestration.correct_position"));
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

        const float v_extra = std::max(0.0f, kGap - ImGui::GetStyle().ItemSpacing.y);
        if (v_extra > 0.0f) {
            ImGui::Dummy(ImVec2(0.0f, v_extra));
        }

        // Bottom Interactive Multi-Track NLE Timeline (210 px default)
        ImGui::BeginChild("##EditorTimeline", ImVec2(avail.x, timeline_height_), ImGuiChildFlags_Border);
        {
            TimelinePanelCallbacks tl_cb;
            tl_cb.on_playhead_changed = [this](TimecodeMs tl_ms) {
                updateViewportForTimelinePlayhead(tl_ms);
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

            timeline_panel_.render(
                editor_sequence_,
                command_stack_,
                project_db_.isOpen() ? &project_db_ : nullptr,
                active_project_dir_,
                theme_,
                *i18n_,
                tl_cb,
                !settings_modal_.isOpen() && !render_export_dialog_.isOpen()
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
                (void)project_db_.deleteBoard2dDocument(doc_id);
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
    }
    showToast("Proyek & pengaturan tersimpan", ToastKind::Success);
}

void AppShell::executeUndoWithToast() {
    if (!command_stack_.canUndo()) {
        return;
    }
    const std::string lbl = command_stack_.undoLabel();
    if (command_stack_.undo()) {
        persistEditorScene();
        showToast("Undo: " + lbl, ToastKind::Info);
    }
}

void AppShell::executeRedoWithToast() {
    if (!command_stack_.canRedo()) {
        return;
    }
    const std::string lbl = command_stack_.redoLabel();
    if (command_stack_.redo()) {
        persistEditorScene();
        showToast("Redo: " + lbl, ToastKind::Info);
    }
}

void AppShell::renderAboutModal() {
    if (!about_modal_open_) {
        return;
    }
    const ThemePalette& pal = theme_.palette();
    const std::string popup_id = i18n_->tr("about.title") + "##AboutModal";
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
        ImGui::TextColored(pal.text_primary, "Replaylark v1.0.0");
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
            showToast("Layar Ganda ditutup", ToastKind::Info);
        }
    }
    dual_screen_active_ = dual_screen_presenter_.isOpen();
}

void AppShell::handleTaggingHotkeys() {
    const ImGuiIO& io = ImGui::GetIO();
    const bool modal_open =
        settings_modal_.isOpen() ||
        new_project_modal_open_ ||
        relink_modal_open_ ||
        about_modal_open_ ||
        render_export_dialog_.isOpen() ||
        ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);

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
    const std::string popup_id = i18n_->tr("tagging.new_project_title") + "##NewProjectModal";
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
    const std::string popup_id = i18n_->tr("tagging.relink_title") + "##RelinkVideoModal";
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
        showToast("Belum ada klip untuk diekspor", ToastKind::Warning);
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

} // namespace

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
            ar->end_pt = (std::hypot(b.x - a.x, b.y - a.y) > 0.5f) ? b : Vec2{a.x + (use_3d ? 10.0f : 90.0f), a.y};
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
            rl->point_b = (std::hypot(b.x - a.x, b.y - a.y) > 0.5f) ? b : Vec2{a.x + (use_3d ? 12.0f : 110.0f), a.y};
            obj = std::move(rl);
            break;
        }
        case telestration::GraphicObjectType::OffsideLine: {
            auto of = std::make_unique<telestration::OffsideLineObject>();
            of->defender_x_m = a.x;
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
            tc->position_px = start_px;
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

    command_stack_.pushAndExecute(
        std::make_unique<AddGraphicObjectCommand>(editor_scene_graph_, selected_editor_obj_id_, obj->toJson())
    );
    active_tool_ = DrawingTool::Select;
    persistEditorScene();
    showToast("Objek gambar ditambahkan (" + t_str + ")", ToastKind::Success, true);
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
    showToast("Objek gambar dihapus", ToastKind::Info, true);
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
    showToast("Objek gambar diduplikasi", ToastKind::Success, true);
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
        showToast("Impor video terlebih dahulu untuk mengambil sampel rumput", ToastKind::Warning);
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
    showToast("Warna rumput berhasil disampel otomatis", ToastKind::Success);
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
        showToast("Gagal membuka Layar Ganda: " + res.error().message, ToastKind::Error);
        dual_screen_active_ = false;
        return false;
    }

    dual_screen_active_ = true;
    if (dual_screen_presenter_.isSingleMonitorPreview()) {
        showToast(
            "Hanya 1 monitor terdeteksi - Jendela Preview Presenter dibuka (ESC / F11 untuk tutup)",
            ToastKind::Warning
        );
    } else {
        showToast(
            "Layar Ganda aktif di " + dual_screen_presenter_.activeMonitorLabel() + " (ESC / F11 untuk tutup)",
            ToastKind::Success
        );
    }
    return true;
}

void AppShell::closeDualScreenPresenter() noexcept {
    if (dual_screen_presenter_.isOpen()) {
        dual_screen_presenter_.close();
        if (i18n_ != nullptr) {
            showToast("Layar Ganda ditutup", ToastKind::Info);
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
    TimecodeMs cursor_ms = editor_sequence_.totalDurationMs();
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
    strip.drawing_scene_id = editor_scene_graph_.scene().id;
    strip.timeline_duration_ms = timeline::TimeRemapper::effectiveDurationMs(strip);
    const std::string new_id = strip.id;
    editor_sequence_.addStrip(std::move(strip));
    if (project_db_.isOpen()) {
        (void)editor_sequence_.saveToDatabase(project_db_);
    }
    timeline_panel_.setSelectedStripId(new_id);
    timeline_panel_.setPlayheadMs(cursor_ms);
    updateViewportForTimelinePlayhead(cursor_ms);
    showToast("Klip '" + clip.label + "' dikirim ke Timeline", ToastKind::Success);
}

void AppShell::appendClipsToEditorSequence() {
    if (!clip_manager_) {
        return;
    }
    const auto& selected_ids = clip_manager_->selectedClipIds();
    TimecodeMs cursor_ms = editor_sequence_.totalDurationMs();
    for (const auto& clip : clip_manager_->clips()) {
        if (!selected_ids.empty() &&
            std::find(selected_ids.begin(), selected_ids.end(), clip.id) == selected_ids.end()) {
            continue;
        }
        timeline::TimelineStrip strip;
        strip.id = editor_sequence_.generateUniqueStripId("clip");
        strip.sequence_id = editor_sequence_.metadata().id;
        strip.type = timeline::StripType::Video;
        strip.track_index = timeline::kTrackVideo;
        strip.timeline_start_ms = cursor_ms;
        strip.media_id = clip.media_id;
        strip.media_duration_ms = viewport_.durationMs();
        strip.source_in_ms = clip.in_ms;
        strip.source_out_ms = clip.out_ms;
        strip.tagged_clip_id = clip.id;
        strip.drawing_scene_id = editor_scene_graph_.scene().id;
        strip.timeline_duration_ms = timeline::TimeRemapper::effectiveDurationMs(strip);
        cursor_ms = strip.timelineEndMs();
        editor_sequence_.addStrip(std::move(strip));
    }
    if (project_db_.isOpen()) {
        (void)editor_sequence_.saveToDatabase(project_db_);
    }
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

void AppShell::cancelAutoTrackAllPlayers() {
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
    showToast("Pelacakan pemain AI dimulai...", ToastKind::Info);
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

} // namespace replaylark
