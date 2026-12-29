#pragma once

#include "core/Types.hpp"

#include <glad/glad.h>
#include <GLFW/glfw3.h>

#include <atomic>
#include <string>
#include <vector>

namespace replaylark::render {

struct DisplayMonitorInfo {
    int index = 0;
    std::string name;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    bool is_primary = false;
};

// Zero-copy shared-OpenGL-context Dual-Screen Presenter window.
// Displays FrameCompositor::outputTextureId() directly on an external Extend Display monitor
// (or floating preview window if only 1 monitor is connected) with 0 ms pixel copy overhead
// and Audit Gate A5 HDMI/DP hot-unplug resilience.
class DualScreenPresenter {
public:
    DualScreenPresenter() = default;
    ~DualScreenPresenter() noexcept { close(); }

    DualScreenPresenter(const DualScreenPresenter&) = delete;
    DualScreenPresenter& operator=(const DualScreenPresenter&) = delete;

    static std::vector<DisplayMonitorInfo> enumerateMonitors();

    // Opens the presenter window sharing textures with shared_main_window.
    Result<void> open(GLFWwindow* shared_main_window, int target_monitor_index = 1);
    void close() noexcept;

    bool isOpen() const noexcept { return presenter_window_ != nullptr; }
    bool isBorderlessExtendMode() const noexcept { return borderless_extend_mode_; }
    bool wasHotUnplugged() const noexcept { return hot_unplugged_.load(std::memory_order_acquire); }

    // Blits compositor_output_tex directly with aspect-ratio-preserving letterboxing (0 ms copy).
    // Automatically handles HDMI/DP hot-unplug or user window close.
    void presentFrame(GLuint compositor_output_tex, int tex_width, int tex_height);

private:
    bool initBlitPipeline();
    void releaseBlitPipeline() noexcept;
    static void onMonitorEvent(GLFWmonitor* monitor, int event);

    GLFWwindow* presenter_window_ = nullptr;
    GLFWwindow* shared_main_window_ = nullptr;
    GLFWmonitor* target_monitor_ = nullptr;
    bool borderless_extend_mode_ = false;

    GLuint blit_program_ = 0;
    GLuint blit_vao_ = 0;
    GLint loc_tex_ = -1;

    static std::atomic<DualScreenPresenter*> active_instance_;
    std::atomic<bool> hot_unplugged_{false};
};

} // namespace replaylark::render
