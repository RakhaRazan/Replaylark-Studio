#include "ui/AppShell.hpp"
#include "core/Logger.hpp"
#include "data/CodingBoardSerializer.hpp"
#include "data/XmlInterchange.hpp"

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

constexpr float kTopBarHeight = 40.0f;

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

    active_tab_ = WorkspaceTab::Tagging;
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
}

void AppShell::promptOpenVideoDialog() {
    const auto picked = gl_ctx_.showOpenVideoDialog();
    if (!picked.empty()) {
        openVideoFile(picked);
    }
}

void AppShell::shutdown() noexcept {
    if (gl_ctx_.window() != nullptr) {
        glfwSetDropCallback(gl_ctx_.window(), nullptr);
        glfwSetWindowUserPointer(gl_ctx_.window(), nullptr);
    }
    closeProject();
    clip_list_panel_.shutdown();
    lineup_overlay_panel_.shutdown();
    viewport_.shutdown();
    shader_lib_.clear();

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

    renderTopBar(w);

    const float work_y = kTopBarHeight;
    const float work_h = std::max(100.0f, h - kTopBarHeight - HardwareStatusBar::kHeightPx);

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
            renderWorkspaceReport(0.0f, work_y, w, work_h);
            break;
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
        h - HardwareStatusBar::kHeightPx
    );

    if (active_tab_ == WorkspaceTab::Tagging) {
        lineup_overlay_panel_.render(theme_, *i18n_, viewport_);
    }
    renderNewProjectModal();
    renderRelinkVideoModal();
    renderToastOverlay(w, h);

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
        project_db_.isOpen() ? &project_db_ : nullptr
    );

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

    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(width, kTopBarHeight));

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 6.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, pal.panel);

    constexpr ImGuiWindowFlags kBarFlags =
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##TopBar", nullptr, kBarFlags)) {
        // Bottom hairline
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddLine(
            ImVec2(0.0f, kTopBarHeight - 1.0f),
            ImVec2(width, kTopBarHeight - 1.0f),
            ThemePalette::toU32(pal.hairline),
            1.0f
        );

        // Left: Crisp mipmapped logo mark + lowercase bold "replaylark" wordmark
        const ImTextureID logo_id = theme_.activeLogoTextureId();
        if (logo_id != 0) {
            ImGui::SetCursorPosY(9.0f);
            ImGui::Image(logo_id, ImVec2(22.0f, 22.0f));
            ImGui::SameLine(0.0f, 7.0f);
        }

        ImGui::SetCursorPosY(10.0f);
        ImGui::PushFont(theme_.fontBold());
        ImGui::TextUnformatted("replaylark");
        ImGui::PopFont();

        ImGui::SameLine(0.0f, 16.0f);
        ImGui::SetCursorPosY(7.0f);

        // Compact studio menus: File | Edit | View | Tools | Help
        auto menuButton = [&](const char* label, const char* popup_id) {
            ImGui::PushStyleColor(ImGuiCol_Button, pal.panel);
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
            if (ImGui::Button(label)) {
                ImGui::OpenPopup(popup_id);
            }
            ImGui::PopStyleColor(2);
            ImGui::SameLine(0.0f, 2.0f);
        };

        menuButton((i18n_->tr("menus.file") + "##MenuFile").c_str(), "##PopupFile");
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
            if (ImGui::MenuItem(i18n_->tr("tagging.close_project").c_str(), nullptr, false, project_db_.isOpen())) {
                closeProject();
            }
            ImGui::Separator();
            if (ImGui::MenuItem(i18n_->tr("menus.file_import_video").c_str())) {
                promptOpenVideoDialog();
            }
            const bool has_project = project_db_.isOpen() && clip_manager_ != nullptr && !active_project_media_id_.empty();
            if (ImGui::MenuItem((i18n_->tr("menus.file_import_tags") + "...").c_str(), nullptr, false, has_project)) {
                promptImportSportscodeXml();
            }
            if (ImGui::BeginMenu(i18n_->tr("menus.file_export_tags").c_str(), has_project)) {
                const bool has_sel = clip_manager_ && !clip_manager_->selectedClipIds().empty();
                if (ImGui::MenuItem(i18n_->tr("tagging.export_all_xml").c_str())) {
                    promptExportInterchange(true, false);
                }
                if (ImGui::MenuItem(i18n_->tr("tagging.export_selected_xml").c_str(), nullptr, false, has_sel)) {
                    promptExportInterchange(true, true);
                }
                ImGui::Separator();
                if (ImGui::MenuItem(i18n_->tr("tagging.export_all_csv").c_str())) {
                    promptExportInterchange(false, false);
                }
                if (ImGui::MenuItem(i18n_->tr("tagging.export_selected_csv").c_str(), nullptr, false, has_sel)) {
                    promptExportInterchange(false, true);
                }
                ImGui::EndMenu();
            }
            ImGui::Separator();
            if (ImGui::MenuItem(i18n_->tr("menus.file_settings").c_str())) {
                settings_modal_.open();
            }
            ImGui::Separator();
            if (ImGui::MenuItem(i18n_->tr("menus.file_exit").c_str())) {
                request_exit_ = true;
            }
            ImGui::EndPopup();
        }

        menuButton((i18n_->tr("menus.edit") + "##MenuEdit").c_str(), "##PopupEdit");
        if (ImGui::BeginPopup("##PopupEdit")) {
            if (ImGui::MenuItem(i18n_->tr("menus.edit_undo").c_str(), "Ctrl+Z", false, command_stack_.canUndo())) {
                (void)command_stack_.undo();
            }
            if (ImGui::MenuItem(i18n_->tr("menus.edit_redo").c_str(), "Ctrl+Y", false, command_stack_.canRedo())) {
                (void)command_stack_.redo();
            }
            ImGui::EndPopup();
        }

        menuButton((i18n_->tr("menus.view") + "##MenuView").c_str(), "##PopupView");
        if (ImGui::BeginPopup("##PopupView")) {
            ImGui::MenuItem("Coding Board Panel", nullptr, &show_coding_panel_);
            ImGui::MenuItem("Clip Manager Panel", nullptr, &show_clip_panel_);
            ImGui::Separator();
            ImGui::MenuItem(i18n_->tr("menus.view_dual_screen").c_str(), "F11", &dual_screen_active_);
            ImGui::EndPopup();
        }

        menuButton("Tools##MenuTools", "##PopupTools");
        if (ImGui::BeginPopup("##PopupTools")) {
            if (ImGui::MenuItem(i18n_->tr("menus.file_settings").c_str())) {
                settings_modal_.open();
            }
            ImGui::EndPopup();
        }

        menuButton((i18n_->tr("menus.help") + "##MenuHelp").c_str(), "##PopupHelp");
        if (ImGui::BeginPopup("##PopupHelp")) {
            ImGui::TextUnformatted("Replaylark v1.0.0");
            ImGui::TextColored(pal.muted, "%s", i18n_->tr("app.tagline").c_str());
            ImGui::EndPopup();
        }

        // Center: 4-tab Workspace Switcher
        const std::array<std::string, 4> tab_labels = {
            "1 " + i18n_->tr("workspaces.tagging"),
            "2 " + i18n_->tr("workspaces.editor"),
            "3 " + i18n_->tr("workspaces.board2d"),
            "4 " + i18n_->tr("workspaces.report")
        };

        float total_tabs_w = 0.0f;
        for (const auto& lbl : tab_labels) {
            total_tabs_w += ImGui::CalcTextSize(lbl.c_str()).x + 24.0f + 4.0f;
        }
        const float center_x = std::max(ImGui::GetCursorPosX() + 12.0f, (width - total_tabs_w) * 0.5f);
        ImGui::SameLine(center_x);
        ImGui::SetCursorPosY(6.0f);

        for (int i = 0; i < 4; ++i) {
            if (i > 0) {
                ImGui::SameLine(0.0f, 4.0f);
            }
            const bool active = (static_cast<int>(active_tab_) == i);
            ImGui::PushID(i + 100);
            if (active) {
                pushAccentButton(pal);
            }
            if (ImGui::Button(tab_labels[static_cast<size_t>(i)].c_str(), ImVec2(0.0f, 28.0f))) {
                active_tab_ = static_cast<WorkspaceTab>(i);
            }
            if (active) {
                popAccentButton();
            }
            ImGui::PopID();
        }

        // Right: Dual-Screen toggle + Settings button
        const std::string dual_lbl = i18n_->tr("toolbar.dual_screen") + "##TopDual";
        const std::string set_lbl = i18n_->tr("toolbar.settings") + "##TopSettings";
        const float right_w =
            ImGui::CalcTextSize(i18n_->tr("toolbar.dual_screen").c_str()).x + 22.0f +
            ImGui::CalcTextSize(i18n_->tr("toolbar.settings").c_str()).x + 22.0f + 8.0f;

        ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 12.0f, width - right_w - 12.0f));
        ImGui::SetCursorPosY(6.0f);

        if (dual_screen_active_) {
            pushAccentButton(pal);
        }
        if (ImGui::Button(dual_lbl.c_str(), ImVec2(0.0f, 28.0f))) {
            dual_screen_active_ = !dual_screen_active_;
        }
        if (dual_screen_active_) {
            popAccentButton();
        }

        ImGui::SameLine(0.0f, 6.0f);
        if (ImGui::Button(set_lbl.c_str(), ImVec2(0.0f, 28.0f))) {
            settings_modal_.open();
        }
    }
    ImGui::End();

    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
}

void AppShell::renderWorkspaceTagging(float x, float y, float w, float h) {
    const ThemePalette& pal = theme_.palette();

    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, pal.canvas);

    constexpr ImGuiWindowFlags kHostFlags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##WorkspaceTagging", nullptr, kHostFlags)) {
        const float pad = 8.0f;
        const float inner_h = h - pad * 2.0f;
        const float left_w = show_coding_panel_ ? 260.0f : 0.0f;
        const float right_w = show_clip_panel_ ? 320.0f : 0.0f;
        const float center_w = std::max(280.0f, w - pad * 2.0f - left_w - right_w -
                                        (show_coding_panel_ ? 8.0f : 0.0f) -
                                        (show_clip_panel_ ? 8.0f : 0.0f));

        // Left: Collapsible 260 px Coding Board Panel
        if (show_coding_panel_) {
            ImGui::BeginChild("##CodingBoardPanel", ImVec2(left_w, inner_h), ImGuiChildFlags_Border);
            ImGui::PushFont(theme_.fontBold());
            ImGui::TextUnformatted(i18n_->tr("tagging.coding_board_title").c_str());
            ImGui::PopFont();
            ImGui::SameLine(left_w - 34.0f);
            if (ImGui::SmallButton("<##HideCoding")) {
                show_coding_panel_ = false;
            }
            ImGui::Separator();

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
            ImGui::SameLine(0.0f, 8.0f);
        }

        // Center: Neutral Video Viewport + Empty State Card + Lineup toggle
        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.canvas);
        ImGui::BeginChild("##TaggingViewport", ImVec2(center_w, inner_h), ImGuiChildFlags_Border);
        {
            if (!show_coding_panel_) {
                if (ImGui::SmallButton(("> " + i18n_->tr("tagging.coding_board_title") + "##ShowCoding").c_str())) {
                    show_coding_panel_ = true;
                }
                ImGui::SameLine();
            }
            if (!show_clip_panel_) {
                if (ImGui::SmallButton(("< " + i18n_->tr("tagging.clip_list_title") + "##ShowClips").c_str())) {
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

        // Right: Collapsible 320 px Clip Manager Panel
        if (show_clip_panel_) {
            ImGui::SameLine(0.0f, 8.0f);
            ImGui::BeginChild("##ClipManagerPanel", ImVec2(right_w, inner_h), ImGuiChildFlags_Border);
            ImGui::PushFont(theme_.fontBold());
            ImGui::TextUnformatted(i18n_->tr("tagging.clip_list_title").c_str());
            ImGui::PopFont();
            ImGui::SameLine(right_w - 34.0f);
            if (ImGui::SmallButton(">##HideClips")) {
                show_clip_panel_ = false;
            }
            ImGui::Separator();

            if (clip_manager_) {
                ClipListPanelCallbacks cl_callbacks;
                cl_callbacks.on_seek_to_ms = [this](TimecodeMs ms) { viewport_.seekToTimeMs(ms); };
                cl_callbacks.on_play_video = [this]() { viewport_.play(); };
                cl_callbacks.on_pause_video = [this]() { viewport_.pause(); };
                cl_callbacks.on_toast = [this](const std::string& msg, bool show_undo) {
                    showToast(msg, show_undo);
                };
                cl_callbacks.on_sent_to_editor = [this](const std::string&, size_t) {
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
    ImGui::PopStyleVar();
}

void AppShell::renderWorkspaceEditor(float x, float y, float w, float h) {
    const ThemePalette& pal = theme_.palette();

    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, pal.canvas);

    constexpr ImGuiWindowFlags kHostFlags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##WorkspaceEditor", nullptr, kHostFlags)) {
        const float pad = 8.0f;
        const float top_h = std::max(200.0f, h - timeline_height_ - pad * 3.0f);
        const float rail_w = 56.0f;
        const float insp_w = 290.0f;
        const float vp_w = std::max(260.0f, w - pad * 2.0f - rail_w - insp_w - 16.0f);

        // Left 56 px vertical tool rail
        ImGui::BeginChild("##EditorToolRail", ImVec2(rail_w, top_h), ImGuiChildFlags_Border);
        {
            static constexpr std::array<const char*, 3> kModes = {"2D", "H3D", "D3D"};
            for (int m = 0; m < 3; ++m) {
                const bool active = (draw_mode_idx_ == m);
                ImGui::PushID(m + 300);
                if (active) pushAccentButton(pal);
                if (ImGui::Button(kModes[static_cast<size_t>(m)], ImVec2(38.0f, 24.0f))) {
                    draw_mode_idx_ = m;
                }
                if (active) popAccentButton();
                ImGui::PopID();
            }
            ImGui::Separator();

            static constexpr std::array<const char*, 8> kTools = {
                "Sel", "Rng", "Spt", "Arr", "Zon", "Rul", "Off", "Trf"
            };
            for (int t = 0; t < 8; ++t) {
                const bool active = (active_tool_idx_ == t);
                ImGui::PushID(t + 400);
                if (active) pushAccentButton(pal);
                if (ImGui::Button(kTools[static_cast<size_t>(t)], ImVec2(38.0f, 28.0f))) {
                    active_tool_idx_ = t;
                }
                if (active) popAccentButton();
                ImGui::PopID();
            }
        }
        ImGui::EndChild();

        ImGui::SameLine(0.0f, 8.0f);

        // Center neutral video canvas (shared ViewportCanvas with Workspace 1)
        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.canvas);
        ImGui::BeginChild("##EditorCanvas", ImVec2(vp_w, top_h), ImGuiChildFlags_Border);
        {
            const char* mode_names[] = {"Static", "Hybrid 3D", "Dynamic 3D"};
            ImGui::TextColored(pal.muted, "Telestration Canvas  |  Mode: %s  |  OpenGL 3.3 Core", mode_names[draw_mode_idx_]);
            ImGui::Separator();
            viewport_.render(theme_, *i18n_, [this]() {
                promptOpenVideoDialog();
            });
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();

        ImGui::SameLine(0.0f, 8.0f);

        // Right 290 px Object Inspector & Saved States
        ImGui::BeginChild("##EditorInspector", ImVec2(insp_w, top_h), ImGuiChildFlags_Border);
        {
            ImGui::PushFont(theme_.fontBold());
            ImGui::TextUnformatted("Object Inspector & Saved States");
            ImGui::PopFont();
            ImGui::Separator();
            ImGui::TextColored(pal.muted, "Reusable Drawing States:");

            static constexpr std::array<const char*, 6> kStateKeys = {
                "player_ring", "spotlight", "arrow_path",
                "zone_polygon", "ruler_measure", "offside_line"
            };
            for (const char* key : kStateKeys) {
                auto def = state_store_.getDefaultState(key);
                ImGui::BulletText("%s (%s)", key, def.ok() ? "ready" : "default");
            }
        }
        ImGui::EndChild();

        ImGui::Spacing();

        // Bottom resizable 210 px Multi-Track Timeline strip
        ImGui::BeginChild("##EditorTimeline", ImVec2(w - pad * 2.0f, timeline_height_), ImGuiChildFlags_Border);
        {
            ImGui::PushFont(theme_.fontBold());
            ImGui::TextUnformatted("Multi-Track Timeline");
            ImGui::PopFont();
            ImGui::SameLine(w - pad * 2.0f - 155.0f);
            pushAccentButton(pal);
            ImGui::Button("Render Video##RenderVideoBtn", ImVec2(135.0f, 26.0f));
            popAccentButton();
            ImGui::Separator();

            const char* tracks[] = {"V1  Match Video", "G1  Telestration & Stop-Frames", "B1  2D Board Clips"};
            for (const char* tr : tracks) {
                ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.card);
                ImGui::BeginChild(tr, ImVec2(0.0f, 42.0f), ImGuiChildFlags_Border);
                ImGui::TextColored(pal.muted, "%s", tr);
                ImGui::EndChild();
                ImGui::PopStyleColor();
            }
        }
        ImGui::EndChild();
    }
    ImGui::End();

    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

void AppShell::renderWorkspaceBoard2D(float x, float y, float w, float h) {
    const ThemePalette& pal = theme_.palette();

    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, pal.canvas);

    constexpr ImGuiWindowFlags kHostFlags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##WorkspaceBoard2D", nullptr, kHostFlags)) {
        const float pad = 8.0f;
        const float bottom_h = 130.0f;
        const float top_h = std::max(200.0f, h - bottom_h - pad * 3.0f);
        const float left_w = 240.0f;
        const float right_w = 260.0f;
        const float center_w = std::max(260.0f, w - pad * 2.0f - left_w - right_w - 16.0f);

        // Left 240 px Squad & Pitch Preset
        ImGui::BeginChild("##Board2DSquad", ImVec2(left_w, top_h), ImGuiChildFlags_Border);
        {
            ImGui::PushFont(theme_.fontBold());
            ImGui::TextUnformatted("Squad & Pitch Blueprint");
            ImGui::PopFont();
            ImGui::Separator();

            ImGui::RadioButton("FIFA 105 x 68 m##PitchFifa", &pitch_preset_idx_, 0);
            ImGui::RadioButton("Futsal 40 x 20 m##PitchFutsal", &pitch_preset_idx_, 1);
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::TextColored(pal.muted, "Home (Indigo) vs Away (Red)");
            ImGui::TextWrapped("Drag-and-drop animated tokens and passing lanes plug in at Phase 6.");
        }
        ImGui::EndChild();

        ImGui::SameLine(0.0f, 8.0f);

        // Center Top-Down 2D Vector Pitch Preview
        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.canvas);
        ImGui::BeginChild("##Board2DPitch", ImVec2(center_w, top_h), ImGuiChildFlags_Border);
        {
            const ImVec2 avail = ImGui::GetContentRegionAvail();
            const ImVec2 origin = ImGui::GetCursorScreenPos();
            const float aspect = (pitch_preset_idx_ == 0) ? (105.0f / 68.0f) : (40.0f / 20.0f);

            float pw = avail.x - 40.0f;
            float ph = pw / aspect;
            if (ph > avail.y - 40.0f) {
                ph = avail.y - 40.0f;
                pw = ph * aspect;
            }
            const float px = origin.x + (avail.x - pw) * 0.5f;
            const float py = origin.y + (avail.y - ph) * 0.5f;

            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImU32 grass = ThemePalette::toU32(pal.pitch_grass);
            const ImU32 line = ThemePalette::toU32(pal.pitch_lines);

            dl->AddRectFilled(ImVec2(px, py), ImVec2(px + pw, py + ph), grass, 4.0f);
            dl->AddRect(ImVec2(px, py), ImVec2(px + pw, py + ph), line, 0.0f, 0, 1.8f);
            // Halfway line & center circle
            dl->AddLine(ImVec2(px + pw * 0.5f, py), ImVec2(px + pw * 0.5f, py + ph), line, 1.5f);
            dl->AddCircle(ImVec2(px + pw * 0.5f, py + ph * 0.5f), ph * 0.135f, line, 48, 1.5f);
            dl->AddCircleFilled(ImVec2(px + pw * 0.5f, py + ph * 0.5f), 3.0f, line);
            // Penalty boxes
            const float box_w = pw * 0.157f;
            const float box_h = ph * 0.59f;
            const float box_y = py + (ph - box_h) * 0.5f;
            dl->AddRect(ImVec2(px, box_y), ImVec2(px + box_w, box_y + box_h), line, 0.0f, 0, 1.5f);
            dl->AddRect(ImVec2(px + pw - box_w, box_y), ImVec2(px + pw, box_y + box_h), line, 0.0f, 0, 1.5f);
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();

        ImGui::SameLine(0.0f, 8.0f);

        // Right 260 px Step Inspector
        ImGui::BeginChild("##Board2DInspector", ImVec2(right_w, top_h), ImGuiChildFlags_Border);
        {
            ImGui::PushFont(theme_.fontBold());
            ImGui::TextUnformatted("Step Inspector");
            ImGui::PopFont();
            ImGui::Separator();
            ImGui::TextColored(pal.muted, "Duration: 6.0 s @ 30 FPS");
            ImGui::TextColored(pal.muted, "Easing: Ease In / Out");
        }
        ImGui::EndChild();

        ImGui::Spacing();

        // Bottom 130 px Keyframe strip
        ImGui::BeginChild("##Board2DKeyframes", ImVec2(w - pad * 2.0f, bottom_h), ImGuiChildFlags_Border);
        {
            ImGui::PushFont(theme_.fontBold());
            ImGui::TextUnformatted("Board Keyframes");
            ImGui::PopFont();
            ImGui::SameLine(w - pad * 2.0f - 340.0f);
            pushAccentButton(pal);
            ImGui::Button("Insert into Video Timeline##InsertBoardBtn", ImVec2(195.0f, 26.0f));
            popAccentButton();
            ImGui::SameLine(0.0f, 8.0f);
            ImGui::Button("Export MP4 / PNG##ExportBoardBtn", ImVec2(125.0f, 26.0f));
            ImGui::Separator();
            ImGui::TextColored(pal.muted, "Keyframe 01 (00:00.0)  ->  Keyframe 02 (00:03.0)  ->  Keyframe 03 (00:06.0)");
        }
        ImGui::EndChild();
    }
    ImGui::End();

    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

void AppShell::renderWorkspaceReport(float x, float y, float w, float h) {
    const ThemePalette& pal = theme_.palette();

    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, pal.canvas);

    constexpr ImGuiWindowFlags kHostFlags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##WorkspaceReport", nullptr, kHostFlags)) {
        const float pad = 8.0f;
        const float inner_h = h - pad * 2.0f;
        const float left_w = 280.0f;
        const float right_w = 300.0f;
        const float center_w = std::max(260.0f, w - pad * 2.0f - left_w - right_w - 16.0f);

        // Left 280 px Report Builder & Clip Picker
        ImGui::BeginChild("##ReportBuilder", ImVec2(left_w, inner_h), ImGuiChildFlags_Border);
        {
            ImGui::PushFont(theme_.fontBold());
            ImGui::TextUnformatted("Report Builder & Clip Picker");
            ImGui::PopFont();
            ImGui::Separator();
            ImGui::TextColored(pal.muted, "Included Sections:");
            ImGui::BulletText("Match Summary & Event Stats");
            ImGui::BulletText("Annotated Storyboard Frames");
            ImGui::BulletText("2D Tactical Board Diagrams");
            ImGui::BulletText("QR Match Metadata");
        }
        ImGui::EndChild();

        ImGui::SameLine(0.0f, 8.0f);

        // Center Live A4 Page Preview Canvas (neutral white paper)
        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.canvas);
        ImGui::BeginChild("##ReportPreviewHost", ImVec2(center_w, inner_h), ImGuiChildFlags_Border);
        {
            const float a4_h = std::min(inner_h - 32.0f, 640.0f);
            const float a4_w = a4_h * (210.0f / 297.0f);
            const float px = std::max(12.0f, (center_w - a4_w) * 0.5f);
            const float py = std::max(12.0f, (inner_h - a4_h) * 0.5f);

            ImGui::SetCursorPos(ImVec2(px, py));
            ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.paper_bg);
            ImGui::PushStyleColor(ImGuiCol_Text, pal.paper_ink);
            if (ImGui::BeginChild("##A4PagePreview", ImVec2(a4_w, a4_h), ImGuiChildFlags_Border)) {
                ImGui::PushFont(theme_.fontBold());
                ImGui::TextUnformatted("REPLAYLARK TACTICAL REPORT");
                ImGui::PopFont();
                ImGui::TextColored(
                    pal.paper_muted,
                    "Output Language: %s  |  A4 Portrait Preview",
                    settings_mgr_->settings().report_language.c_str()
                );
                ImGui::Separator();
                ImGui::Spacing();
                ImGui::TextWrapped("Automatic tagging statistics, telestration storyboard stills, and 2D diagrams render here in Phase 7.");
            }
            ImGui::EndChild();
            ImGui::PopStyleColor(2);
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();

        ImGui::SameLine(0.0f, 8.0f);

        // Right 300 px Tactical Notes + Independent Output Language + Export CTA
        ImGui::BeginChild("##ReportInspector", ImVec2(right_w, inner_h), ImGuiChildFlags_Border);
        {
            ImGui::PushFont(theme_.fontBold());
            ImGui::TextUnformatted("Tactical Notes & Export");
            ImGui::PopFont();
            ImGui::Separator();

            static constexpr const char* kRepLangs[] = {
                "en", "id", "es", "fr", "de", "it", "pt", "nl", "ru", "vi", "ja", "ko", "zh"
            };
            std::string& rep_lang = settings_mgr_->mutableSettings().report_language;
            int idx = 0;
            for (int i = 0; i < 13; ++i) {
                if (rep_lang == kRepLangs[i]) idx = i;
            }
            ImGui::SetNextItemWidth(right_w - 24.0f);
            if (ImGui::Combo("Output Language##RepLang", &idx, kRepLangs, 13)) {
                rep_lang = kRepLangs[idx];
            }

            ImGui::Spacing();
            ImGui::TextColored(pal.muted, "Coach Notes (optional):");
            static char notes_buf[512] = "";
            ImGui::InputTextMultiline("##ReportNotes", notes_buf, sizeof(notes_buf), ImVec2(right_w - 24.0f, 160.0f));

            ImGui::Spacing();
            pushAccentButton(pal);
            ImGui::Button("Export PDF Report##ExportPdfBtn", ImVec2(right_w - 24.0f, 36.0f));
            popAccentButton();
        }
        ImGui::EndChild();
    }
    ImGui::End();

    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

void AppShell::showToast(const std::string& message, bool show_undo) {
    toast_message_ = message;
    toast_show_undo_ = show_undo;
    toast_expire_time_sec_ = ImGui::GetTime() + 4.0;
}

void AppShell::renderToastOverlay(float viewport_w, float viewport_h) {
    if (toast_message_.empty() || ImGui::GetTime() > toast_expire_time_sec_) {
        toast_message_.clear();
        toast_show_undo_ = false;
        return;
    }

    const ThemePalette& pal = theme_.palette();
    const float toast_y = viewport_h - HardwareStatusBar::kHeightPx - 48.0f;
    ImGui::SetNextWindowPos(
        ImVec2(viewport_w * 0.5f, toast_y),
        ImGuiCond_Always,
        ImVec2(0.5f, 1.0f)
    );
    ImGui::SetNextWindowBgAlpha(0.94f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, pal.card);
    ImGui::PushStyleColor(ImGuiCol_Border, pal.accent);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 6.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 7.0f));

    constexpr ImGuiWindowFlags kToastFlags =
        ImGuiWindowFlags_NoDecoration |
        ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoFocusOnAppearing |
        ImGuiWindowFlags_NoNav;

    if (ImGui::Begin("##TaggingToastOverlay", nullptr, kToastFlags)) {
        ImGui::TextColored(pal.ink, "%s", toast_message_.c_str());
        if (toast_show_undo_ && command_stack_.canUndo()) {
            ImGui::SameLine(0.0f, 10.0f);
            pushAccentButton(pal);
            if (ImGui::SmallButton((i18n_->tr("tagging.undo_action") + "##ToastUndo").c_str())) {
                (void)command_stack_.undo();
                toast_message_.clear();
                toast_show_undo_ = false;
            }
            popAccentButton();
        }
    }
    ImGui::End();

    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}

void AppShell::handleTaggingHotkeys() {
    const ImGuiIO& io = ImGui::GetIO();
    const bool modal_open =
        settings_modal_.isOpen() ||
        new_project_modal_open_ ||
        relink_modal_open_ ||
        ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);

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
                (void)command_stack_.undo();
                break;
            case HotkeyActionKind::EditRedo:
                (void)command_stack_.redo();
                break;
            case HotkeyActionKind::FileSave:
                if (project_db_.isOpen()) {
                    (void)coding_board_.saveToDatabase(project_db_, true);
                }
                if (settings_mgr_ != nullptr && paths_ != nullptr) {
                    (void)settings_mgr_->save(paths_->settingsPath());
                }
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
        ImGui::InputText((i18n_->tr("tagging.project_title") + "##np_title").c_str(),
                         np_title_buf_, sizeof(np_title_buf_));
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputText((i18n_->tr("tagging.home_team") + "##np_home").c_str(),
                         np_home_buf_, sizeof(np_home_buf_));
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputText((i18n_->tr("tagging.away_team") + "##np_away").c_str(),
                         np_away_buf_, sizeof(np_away_buf_));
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
            const std::string home = np_home_buf_;
            const std::string away = np_away_buf_;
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

} // namespace replaylark
