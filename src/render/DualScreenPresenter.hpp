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
    std::string device_name;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    bool is_primary = false;
};

// Zero-copy shared-OpenGL-context Dual-Screen Presenter window.
// Displays FrameCompositor::outputTextureId() (or 2D Tactical Board framebuffer) directly
// on an external Extend Display monitor (or compact floating Preview Presenter window if
// only 1 monitor is connected) with 0 ms pixel copy overhead and hot-unplug resilience.
class DualScreenPresenter {
public:
    DualScreenPresenter() = default;
    ~DualScreenPresenter() noexcept { close(); }

    DualScreenPresenter(const DualScreenPresenter&) = delete;
    DualScreenPresenter& operator=(const DualScreenPresenter&) = delete;

    static std::vector<DisplayMonitorInfo> enumerateMonitors();

    // Opens the presenter window sharing textures with shared_main_window.
    // Matches preferred_device_name or target_monitor_index safely (falling back to any
    // non-primary monitor if index drifted, or a floating Preview Presenter on 1 monitor).
    Result<void> open(
        GLFWwindow* shared_main_window,
        int target_monitor_index = 1,
        bool borderless_fullscreen = true,
        const std::string& preferred_device_name = {}
    );
    void close() noexcept;

    bool isOpen() const noexcept { return presenter_window_ != nullptr; }
    bool isBorderlessExtendMode() const noexcept { return borderless_extend_mode_; }
    bool isSingleMonitorPreview() const noexcept { return single_monitor_preview_; }
    bool wasHotUnplugged() const noexcept { return hot_unplugged_.load(std::memory_order_acquire); }
    const std::string& activeMonitorLabel() const noexcept { return active_monitor_label_; }
    int activeMonitorIndex() const noexcept { return active_monitor_index_; }

    // Blits compositor_output_tex directly with aspect-ratio-preserving letterboxing (0 ms copy).
    // Renders a clean standby tactical pitch pattern if no active video/board texture is bound.
    // Automatically handles HDMI/DP hot-unplug, ESC key press, or user window close.
    void presentFrame(GLuint compositor_output_tex, int tex_width, int tex_height);

private:
    bool initBlitPipeline();
    void releaseBlitPipeline() noexcept;
    static void onMonitorEvent(GLFWmonitor* monitor, int event);

    GLFWwindow* presenter_window_ = nullptr;
    GLFWwindow* shared_main_window_ = nullptr;
    GLFWmonitor* target_monitor_ = nullptr;
    bool borderless_extend_mode_ = false;
    bool single_monitor_preview_ = false;
    int active_monitor_index_ = -1;
    std::string active_monitor_label_;
    size_t opened_monitor_count_ = 0;
    int frame_counter_ = 0;

    GLuint blit_program_ = 0;
    GLuint blit_vao_ = 0;
    GLint loc_tex_ = -1;
    GLint loc_has_tex_ = -1;
    GLint loc_resolution_ = -1;

    static std::atomic<DualScreenPresenter*> active_instance_;
    std::atomic<bool> hot_unplugged_{false};
};

} // namespace replaylark::render
