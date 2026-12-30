#pragma once

#include "core/LocalizationManager.hpp"
#include "telestration/GraphicObject.hpp"
#include "ui/ThemeManager.hpp"

#include <cstdint>
#include <functional>

namespace replaylark {

enum class DrawingTool : int {
    Select = 0,
    PlayerRing = 1,
    Spotlight = 2,
    ArrowPath = 3,
    ZonePolygon = 4,
    RulerMeasure = 5,
    OffsideLine = 6,
    ConnectedLine = 7,
    TextCallout = 8
};

struct DrawingToolbarCallbacks {
    std::function<void(telestration::DrawMode)> on_mode_changed;
    std::function<void(DrawingTool)> on_tool_changed;
    std::function<void()> on_toggle_calibration;
    std::function<void(bool)> on_toggle_turf_keying;
};

// Left 56 px vertical tool rail for Workspace 2 (Video Editor & Telestration).
class DrawingToolbar {
public:
    static constexpr float kRailWidth = 56.0f;
    static constexpr int64_t kLongClipWarningMs = 12000;

    void render(
        const ThemeManager& theme,
        const LocalizationManager& i18n,
        telestration::DrawMode& active_mode,
        DrawingTool& active_tool,
        bool is_pitch_calibrated,
        bool is_calibrating,
        bool& turf_keying_enabled,
        int64_t active_clip_duration_ms,
        const DrawingToolbarCallbacks& callbacks,
        bool has_video = true
    );

    bool shouldShowLongClipBanner(
        telestration::DrawMode active_mode,
        int64_t active_clip_duration_ms
    ) const noexcept {
        return !long_clip_banner_dismissed_ &&
               active_mode == telestration::DrawMode::Dynamic3D &&
               active_clip_duration_ms > kLongClipWarningMs;
    }

    void dismissLongClipBanner() noexcept { long_clip_banner_dismissed_ = true; }
    void resetLongClipBanner() noexcept { long_clip_banner_dismissed_ = false; }

private:
    bool long_clip_banner_dismissed_ = false;
};

} // namespace replaylark
