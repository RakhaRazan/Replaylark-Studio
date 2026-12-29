#include "ui/AppShell.hpp"
#include "core/Logger.hpp"
#include "data/CodingBoardSerializer.hpp"

#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>

#include <algorithm>
#include <array>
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
    const std::filesystem::path pro_board_path =
        paths.assetsDir() / L"templates" / L"coding_boards" / L"Pro_Tactical.json";
    auto board_res = CodingBoardSerializer::loadFromFile(pro_board_path);
    if (board_res.ok()) {
        active_board_ = std::move(board_res.value());
    }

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
    (void)viewport_.openVideo(path, *hw_, settings_mgr_->settings(), paths_->cacheDir());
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
    viewport_.shutdown();
    shader_lib_.clear();

    if (imgui_initialized_) {
        if (settings_mgr_ != nullptr && paths_ != nullptr && gl_ctx_.window() != nullptr) {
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

    const bool video_workspace_active =
        (active_tab_ == WorkspaceTab::Tagging || active_tab_ == WorkspaceTab::VideoEditor);
    viewport_.update(video_workspace_active);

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

    settings_modal_.render(
        theme_,
        *settings_mgr_,
        *i18n_,
        *hw_,
        *paths_,
        viewport_.activeProxyPath(),
        [this]() {
            viewport_.applyHardwareSettings(settings_mgr_->settings());
        }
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
            if (ImGui::MenuItem(i18n_->tr("menus.file_import_video").c_str())) {
                promptOpenVideoDialog();
            }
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
            ImGui::MenuItem(i18n_->tr("menus.edit_undo").c_str(), "Ctrl+Z", false, false);
            ImGui::MenuItem(i18n_->tr("menus.edit_redo").c_str(), "Ctrl+Y", false, false);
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

        // Left: Collapsible 260 px Coding Board grid (Pro_Tactical.json)
        if (show_coding_panel_) {
            ImGui::BeginChild("##CodingBoardPanel", ImVec2(left_w, inner_h), ImGuiChildFlags_Border);
            ImGui::PushFont(theme_.fontBold());
            ImGui::TextUnformatted(active_board_.name.empty() ? "Coding Board" : active_board_.name.c_str());
            ImGui::PopFont();
            ImGui::SameLine(left_w - 34.0f);
            if (ImGui::SmallButton("<##HideCoding")) {
                show_coding_panel_ = false;
            }
            ImGui::Separator();

            const float btn_w = (left_w - 28.0f) * 0.5f;
            int col = 0;
            for (size_t i = 0; i < active_board_.buttons.size(); ++i) {
                const auto& btn = active_board_.buttons[i];
                if (col > 0) {
                    ImGui::SameLine(0.0f, 6.0f);
                }
                const ImVec4 cat_col = ThemeManager::parseHexColor(btn.category_color, pal.accent);
                const ImVec4 subtle_bg(cat_col.x, cat_col.y, cat_col.z, pal.is_dark ? 0.22f : 0.14f);
                const ImVec4 subtle_hov(cat_col.x, cat_col.y, cat_col.z, pal.is_dark ? 0.36f : 0.24f);

                ImGui::PushID(static_cast<int>(i));
                ImGui::PushStyleColor(ImGuiCol_Button, subtle_bg);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, subtle_hov);
                ImGui::PushStyleColor(ImGuiCol_Border, cat_col);
                const std::string caption = "[" + btn.hotkey + "] " + btn.label;
                ImGui::Button(caption.c_str(), ImVec2(btn_w, 34.0f));
                ImGui::PopStyleColor(3);
                ImGui::PopID();

                col = (col + 1) % 2;
            }
            ImGui::EndChild();
            ImGui::SameLine(0.0f, 8.0f);
        }

        // Center: Neutral Video Viewport + Empty State Card
        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.canvas);
        ImGui::BeginChild("##TaggingViewport", ImVec2(center_w, inner_h), ImGuiChildFlags_Border);
        {
            if (!show_coding_panel_) {
                if (ImGui::SmallButton("> Coding Board##ShowCoding")) {
                    show_coding_panel_ = true;
                }
                ImGui::SameLine();
            }
            if (!show_clip_panel_) {
                if (ImGui::SmallButton("< Clips##ShowClips")) {
                    show_clip_panel_ = true;
                }
            }

            viewport_.render(theme_, *i18n_, [this]() {
                promptOpenVideoDialog();
            });
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();

        // Right: Collapsible 320 px Clip Manager
        if (show_clip_panel_) {
            ImGui::SameLine(0.0f, 8.0f);
            ImGui::BeginChild("##ClipManagerPanel", ImVec2(right_w, inner_h), ImGuiChildFlags_Border);
            ImGui::PushFont(theme_.fontBold());
            ImGui::TextUnformatted("Clip Manager");
            ImGui::PopFont();
            ImGui::SameLine(right_w - 34.0f);
            if (ImGui::SmallButton(">##HideClips")) {
                show_clip_panel_ = false;
            }
            ImGui::Separator();

            // By Time | By Group
            if (clip_sort_mode_ == 0) pushAccentButton(pal);
            if (ImGui::Button("By Time##SortTime", ImVec2(142.0f, 26.0f))) clip_sort_mode_ = 0;
            if (clip_sort_mode_ == 0) popAccentButton();
            ImGui::SameLine(0.0f, 6.0f);
            if (clip_sort_mode_ == 1) pushAccentButton(pal);
            if (ImGui::Button("By Group##SortGroup", ImVec2(142.0f, 26.0f))) clip_sort_mode_ = 1;
            if (clip_sort_mode_ == 1) popAccentButton();

            ImGui::Spacing();

            // All | Positive | Negative
            const char* filters[] = {"All##FAll", "Positive##FPos", "Negative##FNeg"};
            for (int f = 0; f < 3; ++f) {
                if (f > 0) ImGui::SameLine(0.0f, 6.0f);
                const bool active = (clip_filter_mode_ == f);
                if (active) pushAccentButton(pal);
                if (ImGui::Button(filters[f], ImVec2(92.0f, 24.0f))) clip_filter_mode_ = f;
                if (active) popAccentButton();
            }

            ImGui::Spacing();
            ImGui::Separator();

            const float list_h = std::max(80.0f, inner_h - 170.0f);
            ImGui::BeginChild("##ClipListEmpty", ImVec2(0.0f, list_h), ImGuiChildFlags_None);
            ImGui::TextColored(pal.muted, "No tagged clips yet.");
            ImGui::TextWrapped("Press coding board buttons or hotkeys during playback to capture moments.");
            ImGui::EndChild();

            pushAccentButton(pal);
            if (ImGui::Button("Send Selected to Editor ->##SendToEditor", ImVec2(right_w - 20.0f, 34.0f))) {
                active_tab_ = WorkspaceTab::VideoEditor;
            }
            popAccentButton();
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

} // namespace replaylark
