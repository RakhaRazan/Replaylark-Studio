#pragma once

#include "core/Types.hpp"

#include <glad/glad.h>
#include <GLFW/glfw3.h>

#include <filesystem>
#include <string>

namespace replaylark {

// Deterministic RAII wrapper for OpenGL 2D textures (Audit Gate A1).
class GlTexture {
public:
    GlTexture() noexcept = default;
    ~GlTexture() noexcept { reset(); }

    GlTexture(const GlTexture&) = delete;
    GlTexture& operator=(const GlTexture&) = delete;

    GlTexture(GlTexture&& other) noexcept
        : id_(other.id_), width_(other.width_), height_(other.height_) {
        other.id_ = 0;
        other.width_ = 0;
        other.height_ = 0;
    }

    GlTexture& operator=(GlTexture&& other) noexcept {
        if (this != &other) {
            reset();
            id_ = other.id_;
            width_ = other.width_;
            height_ = other.height_;
            other.id_ = 0;
            other.width_ = 0;
            other.height_ = 0;
        }
        return *this;
    }

    void reset() noexcept;
    void assign(GLuint id, int width, int height) noexcept;

    GLuint id() const noexcept { return id_; }
    int width() const noexcept { return width_; }
    int height() const noexcept { return height_; }
    bool valid() const noexcept { return id_ != 0; }

private:
    GLuint id_ = 0;
    int width_ = 0;
    int height_ = 0;
};

class GlContextManager {
public:
    static constexpr int kMinWidthLogical = 1120;
    static constexpr int kMinHeightLogical = 680;

    GlContextManager() = default;
    ~GlContextManager();

    GlContextManager(const GlContextManager&) = delete;
    GlContextManager& operator=(const GlContextManager&) = delete;

    Result<void> initialize(
        const WindowRect& saved_rect,
        const std::string& title,
        bool hidden_headless = false
    );
    void shutdown() noexcept;

    GLFWwindow* window() const noexcept { return window_; }
    bool shouldClose() const noexcept;
    void pollEvents() const noexcept;
    void swapBuffers() const noexcept;

    float dpiScale() const noexcept { return dpi_scale_; }
    void applyTitlebarDarkMode(bool dark) const noexcept;
    WindowRect captureWindowRect() const noexcept;

    // Clamps saved window bounds against active monitors (MonitorFromRect / GetMonitorInfoW).
    static WindowRect clampToActiveMonitors(const WindowRect& rect) noexcept;

    // Loads an RGBA PNG file into a mipmapped GL_LINEAR OpenGL texture via Windows WIC.
    static Result<GlTexture> loadPngTexture(const std::filesystem::path& png_path);

    // Opens a native Win32 IFileOpenDialog for selecting a match video file.
    std::filesystem::path showOpenVideoDialog() const;

private:
    GLFWwindow* window_ = nullptr;
    bool glfw_initialized_ = false;
    bool com_initialized_ = false;
    float dpi_scale_ = 1.0f;
};

} // namespace replaylark
