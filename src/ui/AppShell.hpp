#pragma once

#include "core/HardwareCapabilities.hpp"
#include "core/LocalizationManager.hpp"
#include "core/PortablePaths.hpp"
#include "core/SettingsManager.hpp"
#include "core/Types.hpp"
#include "data/ProjectDatabase.hpp"
#include "data/StatePresetStore.hpp"
#include "render/GlContextManager.hpp"
#include "render/ShaderLibrary.hpp"
#include "ui/HardwareStatusBar.hpp"
#include "ui/StudioSettingsModal.hpp"
#include "ui/ThemeManager.hpp"
#include "ui/ViewportCanvas.hpp"

#include <filesystem>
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

    CodingBoardData active_board_;
    StatePresetStore state_store_;

    bool imgui_initialized_ = false;
    bool request_exit_ = false;
    bool dual_screen_active_ = false;

    WorkspaceTab active_tab_ = WorkspaceTab::Tagging;

    // Workspace 1 state
    bool show_coding_panel_ = true;
    bool show_clip_panel_ = true;
    int clip_sort_mode_ = 0;   // 0 = By Time, 1 = By Group
    int clip_filter_mode_ = 0; // 0 = All, 1 = Positive, 2 = Negative
    std::filesystem::path opened_video_path_;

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
