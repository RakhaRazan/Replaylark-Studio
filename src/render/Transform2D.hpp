#pragma once

#include "core/Types.hpp"
#include "effects/EffectStack.hpp"

#include <nlohmann/json.hpp>

#include <array>

namespace replaylark::render {

enum class AspectFitMode : int {
    Fit = 0,
    Fill = 1,
    Crop = 2,
    Stretch = 3
};

inline const char* aspectFitModeToString(AspectFitMode mode) noexcept {
    switch (mode) {
        case AspectFitMode::Fit: return "fit";
        case AspectFitMode::Fill: return "fill";
        case AspectFitMode::Crop: return "crop";
        case AspectFitMode::Stretch: return "stretch";
    }
    return "fit";
}

inline AspectFitMode aspectFitModeFromInt(int v) noexcept {
    switch (v) {
        case 1: return AspectFitMode::Fill;
        case 2: return AspectFitMode::Crop;
        case 3: return AspectFitMode::Stretch;
        case 0:
        default: return AspectFitMode::Fit;
    }
}

struct Affine2x3 {
    // Row-major 2x3 matrix:
    // x_in = m00 * x_out + m01 * y_out + m02
    // y_in = m10 * x_out + m11 * y_out + m12
    float m00 = 1.0f;
    float m01 = 0.0f;
    float m02 = 0.0f;
    float m10 = 0.0f;
    float m11 = 1.0f;
    float m12 = 0.0f;

    Vec2 apply(Vec2 p) const noexcept {
        return Vec2{
            m00 * p.x + m01 * p.y + m02,
            m10 * p.x + m11 * p.y + m12
        };
    }
};

struct TransformGizmoGeometry {
    // Output pixel coordinates: [0]=TL, [1]=TR, [2]=BR, [3]=BL
    std::array<Vec2, 4> corners{};
    // Rotated edge midpoint crop handles: [0]=L, [1]=T, [2]=R, [3]=B
    std::array<Vec2, 4> cropHandles{};
    // Visible cropped center in output pixel space
    Vec2 croppedCenter{};
    // Pivot point in output pixel space
    Vec2 pivotPx{};
    // Top-stalk rotation handle in output pixel space
    Vec2 rotHandle{};
    // Base of rotation stalk (midpoint of top edge)
    Vec2 rotStalkBase{};
};

enum class GizmoHitHandle : int {
    None = 0,
    CornerTL = 1,
    CornerTR = 2,
    CornerBR = 3,
    CornerBL = 4,
    CropL = 5,
    CropT = 6,
    CropR = 7,
    CropB = 8,
    Rotate = 9,
    Move = 10
};

struct Transform2DParams {
    // Normalized [-1, 1] offset ratios (1.0 places scaled frame completely off-screen at border).
    float posX = 0.0f;
    float posY = 0.0f;
    float scaleX = 1.0f;
    float scaleY = 1.0f;
    bool keepAspectRatio = true;
    float rotationDeg = 0.0f;
    float pivotX = 0.5f;
    float pivotY = 0.5f;
    float cropL = 0.0f;
    float cropT = 0.0f;
    float cropR = 0.0f;
    float cropB = 0.0f;
    float opacity = 1.0f;
    AspectFitMode aspectMode = AspectFitMode::Fit;

    // Explicit, typo-free setters (zero MEC SetPosOffsetY / Opacity bugs).
    void setPosOffsetX(float v) noexcept { posX = v; }
    void setPosOffsetY(float v) noexcept { posY = v; }
    void setOpacity(float v) noexcept;
    void setRotationDeg(float deg) noexcept;
    void sanitizeCrops() noexcept;

    // Reads animated or static transform_2d parameters from Phase E3 EffectStack.
    static Transform2DParams fromEffectStack(
        const effects::EffectStack& stack,
        effects::Ticks90k clipLocalTicks,
        int outW = 1920,
        int outH = 1080
    ) noexcept;

    static bool hasActiveTransform(
        const effects::EffectStack& stack,
        effects::Ticks90k clipLocalTicks
    ) noexcept;

    bool isIdentity(int inW, int inH, int outW, int outH) const noexcept;

    static Vec2 calcAspectFitScale(
        int inW,
        int inH,
        int outW,
        int outH,
        AspectFitMode mode
    ) noexcept;

    Vec2 calcFinalScale(int inW, int inH, int outW, int outH) const noexcept;
    Vec2 calcPosOffsetPx(int inW, int inH, int outW, int outH) const noexcept;

    Vec2 transformInputPxToOutputPx(
        Vec2 inPx,
        int inW,
        int inH,
        int outW,
        int outH
    ) const noexcept;

    TransformGizmoGeometry calcCornerPoints(
        int inW,
        int inH,
        int outW,
        int outH
    ) const noexcept;

    // Exact inverse 2x3 affine matrix mapping output pixel coords -> source pixel coords.
    Affine2x3 calcInverseAffine2x3(
        int inW,
        int inH,
        int outW,
        int outH
    ) const noexcept;

    nlohmann::json toJson() const;
    static Transform2DParams fromJson(const nlohmann::json& j);
};

// Shared interactive gizmo hit-testing & drag solvers (used identically by RPC/CanvasHud AND glChildWndProc).
GizmoHitHandle hitTestGizmo(
    Vec2 mouseOutPx,
    const TransformGizmoGeometry& geom,
    float hitRadiusPx = 11.5f
) noexcept;

Transform2DParams solveCornerScaleDrag(
    const Transform2DParams& startParams,
    GizmoHitHandle corner,
    Vec2 startMouseOutPx,
    Vec2 curMouseOutPx,
    int inW,
    int inH,
    int outW,
    int outH,
    bool uniformOverride = false
) noexcept;

Transform2DParams solveEdgeCropDrag(
    const Transform2DParams& startParams,
    GizmoHitHandle edge,
    Vec2 startMouseOutPx,
    Vec2 curMouseOutPx,
    int inW,
    int inH,
    int outW,
    int outH
) noexcept;

Transform2DParams solveRotationDrag(
    const Transform2DParams& startParams,
    Vec2 startMouseOutPx,
    Vec2 curMouseOutPx,
    int inW,
    int inH,
    int outW,
    int outH,
    bool snap15Deg = false
) noexcept;

Transform2DParams solveMoveDrag(
    const Transform2DParams& startParams,
    Vec2 startMouseOutPx,
    Vec2 curMouseOutPx,
    int inW,
    int inH,
    int outW,
    int outH,
    float centerSnapPx = 0.0f
) noexcept;

// Premultiplied-alpha Porter-Duff Over blend helper (CPU reference + unit test target).
struct RgbaF {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
    float a = 0.0f;
};

inline RgbaF premultiply(RgbaF straight) noexcept {
    const float a = (straight.a < 0.0f) ? 0.0f : (straight.a > 1.0f ? 1.0f : straight.a);
    return RgbaF{straight.r * a, straight.g * a, straight.b * a, a};
}

inline RgbaF porterDuffOverPremul(RgbaF srcPremul, RgbaF dstPremul) noexcept {
    const float invA = 1.0f - srcPremul.a;
    return RgbaF{
        srcPremul.r + dstPremul.r * invA,
        srcPremul.g + dstPremul.g * invA,
        srcPremul.b + dstPremul.b * invA,
        srcPremul.a + dstPremul.a * invA
    };
}

} // namespace replaylark::render
