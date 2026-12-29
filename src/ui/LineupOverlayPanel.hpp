#pragma once

#include "core/LocalizationManager.hpp"
#include "core/Types.hpp"
#include "render/GlContextManager.hpp"
#include "ui/ThemeManager.hpp"
#include "ui/ViewportCanvas.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace replaylark {

// Floating draggable/resizable starting-XI reference overlay.
// Supports Open Image (.png/.jpg/.webp via WIC), Paste from Clipboard (Ctrl+V CF_DIB/CF_BITMAP),
// and Capture Current Frame directly from ViewportCanvas. Never blocks keyboard tagging hotkeys.
class LineupOverlayPanel {
public:
    LineupOverlayPanel() = default;
    ~LineupOverlayPanel();

    LineupOverlayPanel(const LineupOverlayPanel&) = delete;
    LineupOverlayPanel& operator=(const LineupOverlayPanel&) = delete;

    void shutdown() noexcept;

    bool isVisible() const noexcept { return visible_; }
    void setVisible(bool visible) noexcept { visible_ = visible; }
    void toggleVisible() noexcept { visible_ = !visible_; }
    bool* visiblePtr() noexcept { return &visible_; }

    Result<void> loadImageFromFile(const std::filesystem::path& path);
    Result<void> pasteFromClipboard();
    Result<void> captureFromViewport(const ViewportCanvas& viewport);
    void clearImage() noexcept;

    void render(
        const ThemeManager& theme,
        const LocalizationManager& i18n,
        const ViewportCanvas& viewport
    );

    bool hasImage() const noexcept { return texture_.valid() && img_width_ > 0 && img_height_ > 0; }

private:
    void promptOpenImageDialog();
    void uploadRgbaImage(int width, int height, const uint8_t* rgba);

    bool visible_ = false;
    float opacity_ = 0.88f; // Clamped to [0.40, 1.00]
    bool zoom_100_ = false;
    bool flip_h_ = false;

    GlTexture texture_;
    int img_width_ = 0;
    int img_height_ = 0;
    std::string status_message_;
};

} // namespace replaylark
