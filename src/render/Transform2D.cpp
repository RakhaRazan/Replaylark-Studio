#include "render/Transform2D.hpp"

#include <algorithm>
#include <cmath>

namespace replaylark::render {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr float kRadToDeg = 180.0f / kPi;
constexpr float kEps = 1.0e-5f;

float dot2(Vec2 a, Vec2 b) noexcept {
    return a.x * b.x + a.y * b.y;
}

float dist2(Vec2 a, Vec2 b) noexcept {
    return std::hypot(a.x - b.x, a.y - b.y);
}

bool pointInConvexQuad(Vec2 p, const std::array<Vec2, 4>& q) noexcept {
    bool hasPos = false;
    bool hasNeg = false;
    for (int i = 0; i < 4; ++i) {
        const Vec2 a = q[static_cast<size_t>(i)];
        const Vec2 b = q[static_cast<size_t>((i + 1) % 4)];
        const float cross = (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
        if (cross > 1.0e-4f) hasPos = true;
        else if (cross < -1.0e-4f) hasNeg = true;
        if (hasPos && hasNeg) return false;
    }
    return true;
}

} // namespace

void Transform2DParams::setOpacity(float v) noexcept {
    opacity = std::clamp(v, 0.0f, 1.0f);
}

void Transform2DParams::setRotationDeg(float deg) noexcept {
    float r = std::fmod(deg, 360.0f);
    if (r > 180.0f) r -= 360.0f;
    if (r < -180.0f) r += 360.0f;
    rotationDeg = r;
}

void Transform2DParams::sanitizeCrops() noexcept {
    cropL = std::clamp(cropL, 0.0f, 1.0f);
    cropR = std::clamp(cropR, 0.0f, 1.0f);
    cropT = std::clamp(cropT, 0.0f, 1.0f);
    cropB = std::clamp(cropB, 0.0f, 1.0f);

    // Inverted-crop swap guard: if L + R >= 1.0, swap to (1 - R, 1 - L).
    if (cropL + cropR >= 1.0f) {
        const float newL = std::clamp(1.0f - cropR, 0.0f, 0.98f);
        const float newR = std::clamp(1.0f - cropL, 0.0f, 0.98f);
        cropL = newL;
        cropR = newR;
    }
    if (cropL + cropR > 0.98f) {
        const float excess = (cropL + cropR - 0.98f) * 0.5f;
        cropL = std::max(0.0f, cropL - excess);
        cropR = std::max(0.0f, cropR - excess);
    }

    if (cropT + cropB >= 1.0f) {
        const float newT = std::clamp(1.0f - cropB, 0.0f, 0.98f);
        const float newB = std::clamp(1.0f - cropT, 0.0f, 0.98f);
        cropT = newT;
        cropB = newB;
    }
    if (cropT + cropB > 0.98f) {
        const float excess = (cropT + cropB - 0.98f) * 0.5f;
        cropT = std::max(0.0f, cropT - excess);
        cropB = std::max(0.0f, cropB - excess);
    }
}

bool Transform2DParams::hasActiveTransform(
    const effects::EffectStack& stack,
    effects::Ticks90k clipLocalTicks
) noexcept {
    for (const auto& inst : stack.instances()) {
        if (inst.effect_id == "transform_2d" && inst.isActiveAt(clipLocalTicks)) {
            return true;
        }
    }
    return false;
}

Transform2DParams Transform2DParams::fromEffectStack(
    const effects::EffectStack& stack,
    effects::Ticks90k clipLocalTicks,
    int outW,
    int outH
) noexcept {
    Transform2DParams out;
    const float fw = static_cast<float>(std::max(1, outW));
    const float fh = static_cast<float>(std::max(1, outH));

    for (const auto& inst : stack.instances()) {
        if (inst.effect_id != "transform_2d" || !inst.isActiveAt(clipLocalTicks)) {
            continue;
        }
        const float posXPx = static_cast<float>(effects::EffectStack::evaluateParam(inst, "pos_x", clipLocalTicks));
        const float posYPx = static_cast<float>(effects::EffectStack::evaluateParam(inst, "pos_y", clipLocalTicks));
        out.scaleX = std::clamp(static_cast<float>(effects::EffectStack::evaluateParam(inst, "scale_x", clipLocalTicks)), 0.05f, 8.0f);
        out.scaleY = std::clamp(static_cast<float>(effects::EffectStack::evaluateParam(inst, "scale_y", clipLocalTicks)), 0.05f, 8.0f);
        out.keepAspectRatio = std::abs(out.scaleX - out.scaleY) < 1.0e-4f;
        if (auto it = inst.params.find("keep_aspect"); it != inst.params.end() && it->second.is_boolean()) {
            out.keepAspectRatio = it->second.get<bool>();
        }
        out.setRotationDeg(static_cast<float>(effects::EffectStack::evaluateParam(inst, "rotation_deg", clipLocalTicks)));
        out.cropL = static_cast<float>(effects::EffectStack::evaluateParam(inst, "crop_l", clipLocalTicks));
        out.cropT = static_cast<float>(effects::EffectStack::evaluateParam(inst, "crop_t", clipLocalTicks));
        out.cropR = static_cast<float>(effects::EffectStack::evaluateParam(inst, "crop_r", clipLocalTicks));
        out.cropB = static_cast<float>(effects::EffectStack::evaluateParam(inst, "crop_b", clipLocalTicks));
        out.setOpacity(static_cast<float>(effects::EffectStack::evaluateParam(inst, "opacity", clipLocalTicks)));
        const int modeInt = static_cast<int>(std::llround(effects::EffectStack::evaluateParam(inst, "aspect_mode", clipLocalTicks)));
        out.aspectMode = aspectFitModeFromInt(modeInt);

        if (auto it = inst.params.find("pivot_x"); it != inst.params.end() && it->second.is_number()) {
            out.pivotX = std::clamp(it->second.get<float>(), 0.0f, 1.0f);
        }
        if (auto it = inst.params.find("pivot_y"); it != inst.params.end() && it->second.is_number()) {
            out.pivotY = std::clamp(it->second.get<float>(), 0.0f, 1.0f);
        }

        // Convert pixel offset stored in EffectStack into normalized [-1, 1] ratio.
        const Vec2 fs = out.calcFinalScale(outW, outH, outW, outH);
        const float denomX = std::max(1.0f, (fw * fs.x + fw) * 0.5f);
        const float denomY = std::max(1.0f, (fh * fs.y + fh) * 0.5f);
        out.setPosOffsetX(posXPx / denomX);
        out.setPosOffsetY(posYPx / denomY);
        out.sanitizeCrops();
        break;
    }
    return out;
}

Vec2 Transform2DParams::calcAspectFitScale(
    int inW,
    int inH,
    int outW,
    int outH,
    AspectFitMode mode
) noexcept {
    const float iw = static_cast<float>(std::max(1, inW));
    const float ih = static_cast<float>(std::max(1, inH));
    const float ow = static_cast<float>(std::max(1, outW));
    const float oh = static_cast<float>(std::max(1, outH));
    const float sx = ow / iw;
    const float sy = oh / ih;
    switch (mode) {
        case AspectFitMode::Fit: {
            const float s = std::min(sx, sy);
            return Vec2{s, s};
        }
        case AspectFitMode::Fill: {
            const float s = std::max(sx, sy);
            return Vec2{s, s};
        }
        case AspectFitMode::Crop:
            return Vec2{1.0f, 1.0f};
        case AspectFitMode::Stretch:
            return Vec2{sx, sy};
    }
    const float s = std::min(sx, sy);
    return Vec2{s, s};
}

Vec2 Transform2DParams::calcFinalScale(int inW, int inH, int outW, int outH) const noexcept {
    const Vec2 aspect = calcAspectFitScale(inW, inH, outW, outH, aspectMode);
    const float sx = std::max(kEps, aspect.x * std::max(kEps, scaleX));
    const float sy = std::max(kEps, aspect.y * std::max(kEps, keepAspectRatio ? scaleX : scaleY));
    return Vec2{sx, sy};
}

Vec2 Transform2DParams::calcPosOffsetPx(int inW, int inH, int outW, int outH) const noexcept {
    const Vec2 fs = calcFinalScale(inW, inH, outW, outH);
    const float iw = static_cast<float>(std::max(1, inW));
    const float ih = static_cast<float>(std::max(1, inH));
    const float ow = static_cast<float>(std::max(1, outW));
    const float oh = static_cast<float>(std::max(1, outH));
    return Vec2{
        (iw * fs.x + ow) * posX * 0.5f,
        (ih * fs.y + oh) * posY * 0.5f
    };
}

bool Transform2DParams::isIdentity(int inW, int inH, int outW, int outH) const noexcept {
    if (inW != outW || inH != outH) {
        return false;
    }
    const Vec2 fs = calcFinalScale(inW, inH, outW, outH);
    return std::abs(fs.x - 1.0f) < 1.0e-4f &&
           std::abs(fs.y - 1.0f) < 1.0e-4f &&
           std::abs(rotationDeg) < 1.0e-4f &&
           std::abs(posX) < 1.0e-5f &&
           std::abs(posY) < 1.0e-5f &&
           cropL < 1.0e-5f &&
           cropT < 1.0e-5f &&
           cropR < 1.0e-5f &&
           cropB < 1.0e-5f &&
           std::abs(opacity - 1.0f) < 1.0e-4f;
}

Vec2 Transform2DParams::transformInputPxToOutputPx(
    Vec2 inPx,
    int inW,
    int inH,
    int outW,
    int outH
) const noexcept {
    const Vec2 fs = calcFinalScale(inW, inH, outW, outH);
    const Vec2 posOff = calcPosOffsetPx(inW, inH, outW, outH);
    const float iw = static_cast<float>(std::max(1, inW));
    const float ih = static_cast<float>(std::max(1, inH));
    const float ow = static_cast<float>(std::max(1, outW));
    const float oh = static_cast<float>(std::max(1, outH));

    const Vec2 pivIn{pivotX * iw, pivotY * ih};
    const Vec2 outOrigin{
        ow * 0.5f + posOff.x + (pivotX - 0.5f) * iw * fs.x,
        oh * 0.5f + posOff.y + (pivotY - 0.5f) * ih * fs.y
    };

    const float px = (inPx.x - pivIn.x) * fs.x;
    const float py = (inPx.y - pivIn.y) * fs.y;
    const float rad = rotationDeg * kDegToRad;
    const float c = std::cos(rad);
    const float s = std::sin(rad);

    return Vec2{
        c * px - s * py + outOrigin.x,
        s * px + c * py + outOrigin.y
    };
}

Affine2x3 Transform2DParams::calcInverseAffine2x3(
    int inW,
    int inH,
    int outW,
    int outH
) const noexcept {
    const Vec2 fs = calcFinalScale(inW, inH, outW, outH);
    const Vec2 posOff = calcPosOffsetPx(inW, inH, outW, outH);
    const float iw = static_cast<float>(std::max(1, inW));
    const float ih = static_cast<float>(std::max(1, inH));
    const float ow = static_cast<float>(std::max(1, outW));
    const float oh = static_cast<float>(std::max(1, outH));

    const Vec2 pivIn{pivotX * iw, pivotY * ih};
    const Vec2 outOrigin{
        ow * 0.5f + posOff.x + (pivotX - 0.5f) * iw * fs.x,
        oh * 0.5f + posOff.y + (pivotY - 0.5f) * ih * fs.y
    };

    const float invSx = 1.0f / std::max(kEps, fs.x);
    const float invSy = 1.0f / std::max(kEps, fs.y);
    const float rad = rotationDeg * kDegToRad;
    const float c = std::cos(rad);
    const float s = std::sin(rad);

    Affine2x3 m;
    m.m00 = c * invSx;
    m.m01 = s * invSx;
    m.m02 = pivIn.x - (m.m00 * outOrigin.x + m.m01 * outOrigin.y);
    m.m10 = -s * invSy;
    m.m11 = c * invSy;
    m.m12 = pivIn.y - (m.m10 * outOrigin.x + m.m11 * outOrigin.y);
    return m;
}

TransformGizmoGeometry Transform2DParams::calcCornerPoints(
    int inW,
    int inH,
    int outW,
    int outH
) const noexcept {
    Transform2DParams clean = *this;
    clean.sanitizeCrops();

    const float iw = static_cast<float>(std::max(1, inW));
    const float ih = static_cast<float>(std::max(1, inH));
    const float oh = static_cast<float>(std::max(1, outH));

    const float x0 = clean.cropL * iw;
    const float x1 = (1.0f - clean.cropR) * iw;
    const float y0 = clean.cropT * ih;
    const float y1 = (1.0f - clean.cropB) * ih;

    TransformGizmoGeometry g;
    g.corners[0] = clean.transformInputPxToOutputPx(Vec2{x0, y0}, inW, inH, outW, outH); // TL
    g.corners[1] = clean.transformInputPxToOutputPx(Vec2{x1, y0}, inW, inH, outW, outH); // TR
    g.corners[2] = clean.transformInputPxToOutputPx(Vec2{x1, y1}, inW, inH, outW, outH); // BR
    g.corners[3] = clean.transformInputPxToOutputPx(Vec2{x0, y1}, inW, inH, outW, outH); // BL

    // Edge midpoints: L, T, R, B
    g.cropHandles[0] = Vec2{(g.corners[0].x + g.corners[3].x) * 0.5f, (g.corners[0].y + g.corners[3].y) * 0.5f};
    g.cropHandles[1] = Vec2{(g.corners[0].x + g.corners[1].x) * 0.5f, (g.corners[0].y + g.corners[1].y) * 0.5f};
    g.cropHandles[2] = Vec2{(g.corners[1].x + g.corners[2].x) * 0.5f, (g.corners[1].y + g.corners[2].y) * 0.5f};
    g.cropHandles[3] = Vec2{(g.corners[3].x + g.corners[2].x) * 0.5f, (g.corners[3].y + g.corners[2].y) * 0.5f};

    g.croppedCenter = Vec2{
        (g.corners[0].x + g.corners[1].x + g.corners[2].x + g.corners[3].x) * 0.25f,
        (g.corners[0].y + g.corners[1].y + g.corners[2].y + g.corners[3].y) * 0.25f
    };
    g.pivotPx = clean.transformInputPxToOutputPx(Vec2{clean.pivotX * iw, clean.pivotY * ih}, inW, inH, outW, outH);

    // Top-stalk rotation handle along outward top normal
    g.rotStalkBase = g.cropHandles[1];
    Vec2 upDir{g.corners[0].x - g.corners[3].x, g.corners[0].y - g.corners[3].y};
    const float upLen = std::hypot(upDir.x, upDir.y);
    if (upLen > 1.0e-4f) {
        upDir.x /= upLen;
        upDir.y /= upLen;
    } else {
        upDir = Vec2{0.0f, -1.0f};
    }
    const float stalkLen = std::max(24.0f, oh * 0.042f);
    g.rotHandle = Vec2{
        g.rotStalkBase.x + upDir.x * stalkLen,
        g.rotStalkBase.y + upDir.y * stalkLen
    };
    return g;
}

nlohmann::json Transform2DParams::toJson() const {
    return {
        {"posX", posX},
        {"posY", posY},
        {"scaleX", scaleX},
        {"scaleY", scaleY},
        {"keepAspectRatio", keepAspectRatio},
        {"rotationDeg", rotationDeg},
        {"pivotX", pivotX},
        {"pivotY", pivotY},
        {"cropL", cropL},
        {"cropT", cropT},
        {"cropR", cropR},
        {"cropB", cropB},
        {"opacity", opacity},
        {"aspectMode", static_cast<int>(aspectMode)}
    };
}

Transform2DParams Transform2DParams::fromJson(const nlohmann::json& j) {
    Transform2DParams p;
    p.posX = j.value("posX", 0.0f);
    p.posY = j.value("posY", 0.0f);
    p.scaleX = std::clamp(j.value("scaleX", 1.0f), 0.05f, 8.0f);
    p.scaleY = std::clamp(j.value("scaleY", 1.0f), 0.05f, 8.0f);
    p.keepAspectRatio = j.value("keepAspectRatio", true);
    p.setRotationDeg(j.value("rotationDeg", 0.0f));
    p.pivotX = std::clamp(j.value("pivotX", 0.5f), 0.0f, 1.0f);
    p.pivotY = std::clamp(j.value("pivotY", 0.5f), 0.0f, 1.0f);
    p.cropL = j.value("cropL", 0.0f);
    p.cropT = j.value("cropT", 0.0f);
    p.cropR = j.value("cropR", 0.0f);
    p.cropB = j.value("cropB", 0.0f);
    p.setOpacity(j.value("opacity", 1.0f));
    p.aspectMode = aspectFitModeFromInt(j.value("aspectMode", 0));
    p.sanitizeCrops();
    return p;
}

GizmoHitHandle hitTestGizmo(
    Vec2 mouseOutPx,
    const TransformGizmoGeometry& geom,
    float hitRadiusPx
) noexcept {
    const float r = std::max(4.0f, hitRadiusPx);
    // 1. 4 corner scale handles
    static constexpr std::array<GizmoHitHandle, 4> kCorners = {
        GizmoHitHandle::CornerTL,
        GizmoHitHandle::CornerTR,
        GizmoHitHandle::CornerBR,
        GizmoHitHandle::CornerBL
    };
    for (size_t i = 0; i < 4; ++i) {
        if (dist2(mouseOutPx, geom.corners[i]) <= r) {
            return kCorners[i];
        }
    }
    // 2. 4 rotated edge-midpoint crop handles
    static constexpr std::array<GizmoHitHandle, 4> kCrops = {
        GizmoHitHandle::CropL,
        GizmoHitHandle::CropT,
        GizmoHitHandle::CropR,
        GizmoHitHandle::CropB
    };
    for (size_t i = 0; i < 4; ++i) {
        if (dist2(mouseOutPx, geom.cropHandles[i]) <= r) {
            return kCrops[i];
        }
    }
    // 3. Top-stalk rotation handle
    if (dist2(mouseOutPx, geom.rotHandle) <= r * 1.15f) {
        return GizmoHitHandle::Rotate;
    }
    // 4. Interior convex polygon move
    if (pointInConvexQuad(mouseOutPx, geom.corners)) {
        return GizmoHitHandle::Move;
    }
    return GizmoHitHandle::None;
}

Transform2DParams solveCornerScaleDrag(
    const Transform2DParams& startParams,
    GizmoHitHandle corner,
    Vec2 startMouseOutPx,
    Vec2 curMouseOutPx,
    int inW,
    int inH,
    int outW,
    int outH,
    bool uniformOverride
) noexcept {
    int dragIdx = -1;
    switch (corner) {
        case GizmoHitHandle::CornerTL: dragIdx = 0; break;
        case GizmoHitHandle::CornerTR: dragIdx = 1; break;
        case GizmoHitHandle::CornerBR: dragIdx = 2; break;
        case GizmoHitHandle::CornerBL: dragIdx = 3; break;
        default: return startParams;
    }

    Transform2DParams next = startParams;
    next.sanitizeCrops();

    const TransformGizmoGeometry startGeom = next.calcCornerPoints(inW, inH, outW, outH);
    const int oppIdx = (dragIdx + 2) % 4;
    const Vec2 anchorPx = startGeom.corners[static_cast<size_t>(oppIdx)];
    const Vec2 newHandlePx{
        startGeom.corners[static_cast<size_t>(dragIdx)].x + (curMouseOutPx.x - startMouseOutPx.x),
        startGeom.corners[static_cast<size_t>(dragIdx)].y + (curMouseOutPx.y - startMouseOutPx.y)
    };

    const float rad = next.rotationDeg * kDegToRad;
    const Vec2 uAxis{std::cos(rad), std::sin(rad)};
    const Vec2 vAxis{-std::sin(rad), std::cos(rad)};
    const Vec2 deltaFromAnchor{newHandlePx.x - anchorPx.x, newHandlePx.y - anchorPx.y};

    const float projX = dot2(deltaFromAnchor, uAxis);
    const float projY = dot2(deltaFromAnchor, vAxis);

    float newW = (dragIdx == 1 || dragIdx == 2) ? projX : -projX;
    float newH = (dragIdx == 2 || dragIdx == 3) ? projY : -projY;
    newW = std::max(8.0f, newW);
    newH = std::max(8.0f, newH);

    const float iw = static_cast<float>(std::max(1, inW));
    const float ih = static_cast<float>(std::max(1, inH));
    const float ow = static_cast<float>(std::max(1, outW));
    const float oh = static_cast<float>(std::max(1, outH));

    const float cropInW = std::max(1.0f, (1.0f - next.cropL - next.cropR) * iw);
    const float cropInH = std::max(1.0f, (1.0f - next.cropT - next.cropB) * ih);
    const Vec2 aspect = Transform2DParams::calcAspectFitScale(inW, inH, outW, outH, next.aspectMode);

    const float rawScaleX = std::clamp(newW / std::max(kEps, cropInW * aspect.x), 0.05f, 8.0f);
    const float rawScaleY = std::clamp(newH / std::max(kEps, cropInH * aspect.y), 0.05f, 8.0f);

    if (next.keepAspectRatio || uniformOverride) {
        const float uni = std::clamp(0.5f * (rawScaleX + rawScaleY), 0.05f, 8.0f);
        next.scaleX = uni;
        next.scaleY = uni;
    } else {
        next.scaleX = rawScaleX;
        next.scaleY = rawScaleY;
    }

    // Opposite-corner re-pinning: shift (posX, posY) so corners[oppIdx] stays strictly at anchorPx.
    const TransformGizmoGeometry afterScaleGeom = next.calcCornerPoints(inW, inH, outW, outH);
    const Vec2 driftPx{
        anchorPx.x - afterScaleGeom.corners[static_cast<size_t>(oppIdx)].x,
        anchorPx.y - afterScaleGeom.corners[static_cast<size_t>(oppIdx)].y
    };
    const Vec2 nextFs = next.calcFinalScale(inW, inH, outW, outH);
    const float denomX = std::max(1.0f, (iw * nextFs.x + ow) * 0.5f);
    const float denomY = std::max(1.0f, (ih * nextFs.y + oh) * 0.5f);
    next.setPosOffsetX(next.posX + driftPx.x / denomX);
    next.setPosOffsetY(next.posY + driftPx.y / denomY);
    return next;
}

Transform2DParams solveEdgeCropDrag(
    const Transform2DParams& startParams,
    GizmoHitHandle edge,
    Vec2 startMouseOutPx,
    Vec2 curMouseOutPx,
    int inW,
    int inH,
    int outW,
    int outH
) noexcept {
    Transform2DParams next = startParams;
    next.sanitizeCrops();

    const Vec2 fs = next.calcFinalScale(inW, inH, outW, outH);
    const float iw = static_cast<float>(std::max(1, inW));
    const float ih = static_cast<float>(std::max(1, inH));
    const float rad = next.rotationDeg * kDegToRad;
    const Vec2 uAxis{std::cos(rad), std::sin(rad)};
    const Vec2 vAxis{-std::sin(rad), std::cos(rad)};
    const Vec2 delta{curMouseOutPx.x - startMouseOutPx.x, curMouseOutPx.y - startMouseOutPx.y};

    switch (edge) {
        case GizmoHitHandle::CropL: {
            const float dRatio = dot2(delta, uAxis) / std::max(1.0f, iw * fs.x);
            next.cropL = std::clamp(startParams.cropL + dRatio, 0.0f, std::max(0.0f, 0.96f - next.cropR));
            break;
        }
        case GizmoHitHandle::CropR: {
            const float dRatio = -dot2(delta, uAxis) / std::max(1.0f, iw * fs.x);
            next.cropR = std::clamp(startParams.cropR + dRatio, 0.0f, std::max(0.0f, 0.96f - next.cropL));
            break;
        }
        case GizmoHitHandle::CropT: {
            const float dRatio = dot2(delta, vAxis) / std::max(1.0f, ih * fs.y);
            next.cropT = std::clamp(startParams.cropT + dRatio, 0.0f, std::max(0.0f, 0.96f - next.cropB));
            break;
        }
        case GizmoHitHandle::CropB: {
            const float dRatio = -dot2(delta, vAxis) / std::max(1.0f, ih * fs.y);
            next.cropB = std::clamp(startParams.cropB + dRatio, 0.0f, std::max(0.0f, 0.96f - next.cropT));
            break;
        }
        default:
            break;
    }
    next.sanitizeCrops();
    return next;
}

Transform2DParams solveRotationDrag(
    const Transform2DParams& startParams,
    Vec2 startMouseOutPx,
    Vec2 curMouseOutPx,
    int inW,
    int inH,
    int outW,
    int outH,
    bool snap15Deg
) noexcept {
    Transform2DParams next = startParams;
    next.sanitizeCrops();

    const TransformGizmoGeometry startGeom = next.calcCornerPoints(inW, inH, outW, outH);
    const Vec2 center = startGeom.croppedCenter;

    const float a0 = std::atan2(startMouseOutPx.y - center.y, startMouseOutPx.x - center.x);
    const float a1 = std::atan2(curMouseOutPx.y - center.y, curMouseOutPx.x - center.x);
    float newRot = startParams.rotationDeg + (a1 - a0) * kRadToDeg;
    if (snap15Deg) {
        newRot = std::round(newRot / 15.0f) * 15.0f;
    }
    next.setRotationDeg(newRot);

    // Compensate offset so rotating a cropped image pivots around its visible cropped center.
    const TransformGizmoGeometry afterRotGeom = next.calcCornerPoints(inW, inH, outW, outH);
    const Vec2 driftPx{
        center.x - afterRotGeom.croppedCenter.x,
        center.y - afterRotGeom.croppedCenter.y
    };
    const Vec2 fs = next.calcFinalScale(inW, inH, outW, outH);
    const float denomX = std::max(1.0f, (static_cast<float>(inW) * fs.x + static_cast<float>(outW)) * 0.5f);
    const float denomY = std::max(1.0f, (static_cast<float>(inH) * fs.y + static_cast<float>(outH)) * 0.5f);
    next.setPosOffsetX(next.posX + driftPx.x / denomX);
    next.setPosOffsetY(next.posY + driftPx.y / denomY);
    return next;
}

Transform2DParams solveMoveDrag(
    const Transform2DParams& startParams,
    Vec2 startMouseOutPx,
    Vec2 curMouseOutPx,
    int inW,
    int inH,
    int outW,
    int outH,
    float centerSnapPx
) noexcept {
    Transform2DParams next = startParams;
    const Vec2 fs = next.calcFinalScale(inW, inH, outW, outH);
    const float denomX = std::max(1.0f, (static_cast<float>(inW) * fs.x + static_cast<float>(outW)) * 0.5f);
    const float denomY = std::max(1.0f, (static_cast<float>(inH) * fs.y + static_cast<float>(outH)) * 0.5f);

    const Vec2 delta{curMouseOutPx.x - startMouseOutPx.x, curMouseOutPx.y - startMouseOutPx.y};
    next.setPosOffsetX(std::clamp(startParams.posX + delta.x / denomX, -1.5f, 1.5f));
    next.setPosOffsetY(std::clamp(startParams.posY + delta.y / denomY, -1.5f, 1.5f));

    if (centerSnapPx > 0.0f) {
        const TransformGizmoGeometry geom = next.calcCornerPoints(inW, inH, outW, outH);
        const float cx = static_cast<float>(outW) * 0.5f;
        const float cy = static_cast<float>(outH) * 0.5f;
        if (std::abs(geom.croppedCenter.x - cx) <= centerSnapPx) {
            next.setPosOffsetX(next.posX + (cx - geom.croppedCenter.x) / denomX);
        }
        if (std::abs(geom.croppedCenter.y - cy) <= centerSnapPx) {
            next.setPosOffsetY(next.posY + (cy - geom.croppedCenter.y) / denomY);
        }
    }
    return next;
}

} // namespace replaylark::render
