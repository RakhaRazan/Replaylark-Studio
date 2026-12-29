#pragma once

#include "core/CommandStack.hpp"
#include "core/HardwareCapabilities.hpp"
#include "core/LocalizationManager.hpp"
#include "core/PortablePaths.hpp"
#include "core/SettingsManager.hpp"
#include "core/Types.hpp"
#include "data/ProjectDatabase.hpp"
#include "data/ProjectSession.hpp"
#include "data/StatePresetStore.hpp"
#include "render/GlContextManager.hpp"
#include "render/ShaderLibrary.hpp"
#include "tagging/ClipManager.hpp"
#include "tagging/CodingBoardModel.hpp"
#include "tagging/HotkeyRouter.hpp"
#include "ui/ClipListPanel.hpp"
#include "ui/CodingBoardPanel.hpp"
#include "ui/HardwareStatusBar.hpp"
#include "ui/LineupOverlayPanel.hpp"
#include "ui/StudioSettingsModal.hpp"
#include "ui/ThemeManager.hpp"
#include "ui/ViewportCanvas.hpp"

#include <filesystem>
#include <memory>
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
    void closeSettingsModal() { settings_modal_.close(); }

    ThemeManager& theme() noexcept { return theme_; }
    GlContextManager& glContext() noexcept { return gl_ctx_; }
    const ViewportCanvas& viewport() const noexcept { return viewport_; }

    void openVideoFile(const std::filesystem::path& path);
    void promptOpenVideoDialog();

private:
    static void onFilesDropped(GLFWwindow* window, int path_count, const char** paths);

    void renderTopBar(float width);
    void renderWorkspaceTagging(float x, float y, float w, float h);
    void renderWorkspaceEditor(float x, float y, float w, float h);
    void renderWorkspaceBoard2D(float x, float y, float w, float h);
    void renderWorkspaceReport(float x, float y, float w, float h);
    void handleTaggingHotkeys();
    void showToast(const std::string& message, bool show_undo = false);
    void renderToastOverlay(float viewport_w, float viewport_h);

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
    std::string active_project_media_id_;

    // Non-blocking toast banner state
    std::string toast_message_;
    bool toast_show_undo_ = false;
    double toast_expire_time_sec_ = 0.0;

    // Workspace 2 state
    int draw_mode_idx_ = 1; // 0 = Static, 1 = Hybrid 3D, 2 = Dynamic 3D
    int active_tool_idx_ = 0;
    float timeline_height_ = 210.0f;

    // Workspace 3 state
    int pitch_preset_idx_ = 0; // 0 = FIFA 105x68m, 1 = Futsal 40x20m

    // Workspace 4 state
    std::string report_notes_;
};

} // namespace replaylark
