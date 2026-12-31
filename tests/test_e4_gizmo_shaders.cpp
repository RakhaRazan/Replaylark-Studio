#include <gtest/gtest.h>

#include "effects/EffectStack.hpp"
#include "render/Transform2D.hpp"

#include <cmath>

using namespace replaylark;
using namespace replaylark::render;
using namespace replaylark::effects;

TEST(E4GizmoShadersTest, ForwardInverseAffineRoundTripAccuracy) {
    const int inW = 1920;
    const int inH = 1080;
    const int outW = 1280;
    const int outH = 720;

    const AspectFitMode modes[] = {
        AspectFitMode::Fit,
        AspectFitMode::Fill,
        AspectFitMode::Crop,
        AspectFitMode::Stretch
    };

    for (AspectFitMode mode : modes) {
        Transform2DParams p;
        p.aspectMode = mode;
        p.setPosOffsetX(0.18f);
        p.setPosOffsetY(-0.22f);
        p.scaleX = 1.45f;
        p.scaleY = 1.15f;
        p.keepAspectRatio = false;
        p.setRotationDeg(37.0f);
        p.pivotX = 0.35f;
        p.pivotY = 0.62f;
        p.cropL = 0.08f;
        p.cropT = 0.12f;
        p.cropR = 0.14f;
        p.cropB = 0.09f;

        const Affine2x3 inv = p.calcInverseAffine2x3(inW, inH, outW, outH);
        const Vec2 samples[] = {
            {0.0f, 0.0f},
            {960.0f, 540.0f},
            {320.5f, 811.25f},
            {1800.0f, 100.0f}
        };
        for (const Vec2& inPt : samples) {
            const Vec2 outPt = p.transformInputPxToOutputPx(inPt, inW, inH, outW, outH);
            const Vec2 backPt = inv.apply(outPt);
            EXPECT_NEAR(backPt.x, inPt.x, 1.0e-3f);
            EXPECT_NEAR(backPt.y, inPt.y, 1.0e-3f);
            EXPECT_LT(std::hypot(backPt.x - inPt.x, backPt.y - inPt.y), 1.0e-3f);
        }
    }
}

TEST(E4GizmoShadersTest, OppositeCornerRepinningUnderRotationAndCrop) {
    const int w = 1280;
    const int h = 720;

    Transform2DParams start;
    start.setPosOffsetX(0.08f);
    start.setPosOffsetY(-0.05f);
    start.scaleX = 0.85f;
    start.scaleY = 0.85f;
    start.keepAspectRatio = true;
    start.setRotationDeg(37.0f);
    start.cropL = 0.10f;
    start.cropT = 0.08f;
    start.cropR = 0.15f;
    start.cropB = 0.12f;

    const TransformGizmoGeometry g0 = start.calcCornerPoints(w, h, w, h);

    struct CornerCase {
        GizmoHitHandle handle;
        size_t dragIdx;
        size_t oppIdx;
        Vec2 delta;
    };
    const CornerCase cases[] = {
        {GizmoHitHandle::CornerTL, 0, 2, Vec2{-45.0f, -30.0f}},
        {GizmoHitHandle::CornerTR, 1, 3, Vec2{52.0f, -24.0f}},
        {GizmoHitHandle::CornerBR, 2, 0, Vec2{40.0f, 35.0f}},
        {GizmoHitHandle::CornerBL, 3, 1, Vec2{-38.0f, 44.0f}}
    };

    for (const auto& c : cases) {
        const Vec2 startMouse = g0.corners[c.dragIdx];
        const Vec2 curMouse{startMouse.x + c.delta.x, startMouse.y + c.delta.y};
        const Transform2DParams next = solveCornerScaleDrag(
            start, c.handle, startMouse, curMouse, w, h, w, h, false
        );
        const TransformGizmoGeometry g1 = next.calcCornerPoints(w, h, w, h);
        const float drift = std::hypot(
            g1.corners[c.oppIdx].x - g0.corners[c.oppIdx].x,
            g1.corners[c.oppIdx].y - g0.corners[c.oppIdx].y
        );
        EXPECT_LT(drift, 1.0e-3f) << "Opposite corner drifted for handle " << static_cast<int>(c.handle);
    }
}

TEST(E4GizmoShadersTest, InvertedCropGuardIdentityAndNoMecTypos) {
    // 1. Identity fast path
    Transform2DParams id;
    EXPECT_TRUE(id.isIdentity(1280, 720, 1280, 720));
    EXPECT_FALSE(id.isIdentity(1920, 1080, 1280, 720));

    // 2. Zero MEC typos: setPosOffsetY sets Y (not X); opacity is independent of rotation
    id.setPosOffsetX(0.12f);
    id.setPosOffsetY(-0.34f);
    EXPECT_FLOAT_EQ(id.posX, 0.12f);
    EXPECT_FLOAT_EQ(id.posY, -0.34f);

    id.setRotationDeg(45.0f);
    id.setOpacity(0.6f);
    EXPECT_FLOAT_EQ(id.rotationDeg, 45.0f);
    EXPECT_FLOAT_EQ(id.opacity, 0.6f);
    EXPECT_FALSE(id.isIdentity(1280, 720, 1280, 720));

    // 3. Inverted-crop swap/clamp guard
    Transform2DParams badCrop;
    badCrop.cropL = 0.70f;
    badCrop.cropR = 0.60f; // sum = 1.30 >= 1.0
    badCrop.cropT = 0.80f;
    badCrop.cropB = 0.50f; // sum = 1.30 >= 1.0
    badCrop.sanitizeCrops();
    EXPECT_LT(badCrop.cropL + badCrop.cropR, 1.0f);
    EXPECT_LT(badCrop.cropT + badCrop.cropB, 1.0f);
    EXPECT_NEAR(badCrop.cropL, 0.40f, 1.0e-4f);
    EXPECT_NEAR(badCrop.cropR, 0.30f, 1.0e-4f);
}

TEST(E4GizmoShadersTest, PremultipliedAlphaPorterDuffOverZeroDarkHalo) {
    // 50% translucent white overlay composited over 100% opaque white background
    // MUST yield pure white (1.0, 1.0, 1.0, 1.0) with ZERO dark halo.
    const RgbaF srcPremul = premultiply(RgbaF{1.0f, 1.0f, 1.0f, 0.5f});
    const RgbaF dstPremul = premultiply(RgbaF{1.0f, 1.0f, 1.0f, 1.0f});
    const RgbaF out = porterDuffOverPremul(srcPremul, dstPremul);
    EXPECT_NEAR(out.r, 1.0f, 1.0e-5f);
    EXPECT_NEAR(out.g, 1.0f, 1.0e-5f);
    EXPECT_NEAR(out.b, 1.0f, 1.0e-5f);
    EXPECT_NEAR(out.a, 1.0f, 1.0e-5f);

    // 50% translucent red over 50% translucent blue -> exact Porter-Duff Over
    const RgbaF red50 = premultiply(RgbaF{1.0f, 0.0f, 0.0f, 0.5f});
    const RgbaF blue50 = premultiply(RgbaF{0.0f, 0.0f, 1.0f, 0.5f});
    const RgbaF blended = porterDuffOverPremul(red50, blue50);
    EXPECT_NEAR(blended.r, 0.5f, 1.0e-5f);
    EXPECT_NEAR(blended.g, 0.0f, 1.0e-5f);
    EXPECT_NEAR(blended.b, 0.25f, 1.0e-5f);
    EXPECT_NEAR(blended.a, 0.75f, 1.0e-5f);
}

TEST(E4GizmoShadersTest, EffectStackKeyframeRoundTripToTransform2D) {
    EffectStack stack;
    auto* inst = stack.addEffect("transform_2d");
    ASSERT_NE(inst, nullptr);

    Keyframe k0;
    k0.ticks = 0;
    k0.value = 1.0;
    k0.interp = InterpMode::Linear;
    Keyframe k1;
    k1.ticks = 90000; // 1.0 s
    k1.value = 2.0;
    k1.interp = InterpMode::Linear;
    inst->curves["scale_x"].upsert(k0);
    inst->curves["scale_x"].upsert(k1);
    inst->curves["scale_y"].upsert(k0);
    inst->curves["scale_y"].upsert(k1);

    Keyframe r0;
    r0.ticks = 0;
    r0.value = 0.0;
    Keyframe r1;
    r1.ticks = 90000;
    r1.value = 30.0;
    inst->curves["rotation_deg"].upsert(r0);
    inst->curves["rotation_deg"].upsert(r1);

    const Transform2DParams mid = Transform2DParams::fromEffectStack(stack, 45000, 1280, 720);
    EXPECT_NEAR(mid.scaleX, 1.5f, 1.0e-4f);
    EXPECT_NEAR(mid.scaleY, 1.5f, 1.0e-4f);
    EXPECT_NEAR(mid.rotationDeg, 15.0f, 1.0e-4f);
}
