#include <gtest/gtest.h>

#include "core/CommandStack.hpp"
#include "effects/EffectDescriptor.hpp"
#include "effects/EffectStack.hpp"
#include "effects/KeyframeCurve.hpp"
#include "media/AudioMasterBus.hpp"
#include "timeline/EditAlgebra.hpp"
#include "timeline/SequenceModel.hpp"

#include <cmath>
#include <vector>

using namespace replaylark;
using namespace replaylark::effects;
using namespace replaylark::media;
using namespace replaylark::timeline;

namespace {

TEST(PhaseE3KeyframeCurve, ZeroMidpointDiscontinuityMixedInterpModes) {
    KeyframeCurve curve;
    // Segment [0, 1000ms): k0.interp = Hold, k1.interp = Linear.
    // Guardrail: segment MUST bind strictly to outgoing k0.interp (Hold) across the entire [0, 1000ms)!
    Keyframe k0;
    k0.ticks = msToTicks90k(0);
    k0.value = 0.0;
    k0.interp = InterpMode::Hold;
    curve.upsert(k0);

    Keyframe k1;
    k1.ticks = msToTicks90k(1000);
    k1.value = 10.0;
    k1.interp = InterpMode::Linear;
    curve.upsert(k1);

    Keyframe k2;
    k2.ticks = msToTicks90k(2000);
    k2.value = 20.0;
    k2.interp = InterpMode::CubicBezier;
    k2.out_tangent_x = 0.42;
    k2.in_tangent_x = 0.58;
    curve.upsert(k2);

    Keyframe k3;
    k3.ticks = msToTicks90k(3000);
    k3.value = 40.0;
    k3.interp = InterpMode::MonotonicHermite;
    curve.upsert(k3);

    // Explicitly verify zero midpoint jump at t = 499ms vs 501ms (both must be 0.0 because k0 is Hold!)
    EXPECT_DOUBLE_EQ(curve.evaluate(msToTicks90k(499)), 0.0);
    EXPECT_DOUBLE_EQ(curve.evaluate(msToTicks90k(500)), 0.0);
    EXPECT_DOUBLE_EQ(curve.evaluate(msToTicks90k(501)), 0.0);
    EXPECT_DOUBLE_EQ(curve.evaluate(msToTicks90k(999)), 0.0);

    // Segment [1000ms, 2000ms) binds strictly to k1 (Linear) -> continuous across midpoint
    const double v_pre = curve.evaluate(msToTicks90k(1499));
    const double v_mid = curve.evaluate(msToTicks90k(1500));
    const double v_post = curve.evaluate(msToTicks90k(1501));
    EXPECT_NEAR(v_mid, 15.0, 1e-6);
    EXPECT_LT(std::abs(v_post - v_pre), 0.05);

    // Segment [2000ms, 3000ms) binds strictly to k2 (CubicBezier) -> continuous & monotonic
    double prev = curve.evaluate(msToTicks90k(2000));
    for (int ms = 2010; ms <= 3000; ms += 10) {
        const double cur = curve.evaluate(msToTicks90k(ms));
        EXPECT_GE(cur + 1e-6, prev);
        EXPECT_LT(cur - prev, 1.5);
        prev = cur;
    }
    EXPECT_NEAR(curve.evaluate(msToTicks90k(3000)), 40.0, 1e-6);

    // O(log K) bounds clamping & navigation
    EXPECT_DOUBLE_EQ(curve.evaluate(msToTicks90k(-500)), 0.0);
    EXPECT_DOUBLE_EQ(curve.evaluate(msToTicks90k(9999)), 40.0);
    ASSERT_TRUE(curve.prevKeyframe(msToTicks90k(1500)).has_value());
    EXPECT_EQ(*curve.prevKeyframe(msToTicks90k(1500)), msToTicks90k(1000));
    ASSERT_TRUE(curve.nextKeyframe(msToTicks90k(1500)).has_value());
    EXPECT_EQ(*curve.nextKeyframe(msToTicks90k(1500)), msToTicks90k(2000));
}

TEST(PhaseE3KeyframeCurve, MonotonicHermiteZeroOvershootAndCubicBezierClamping) {
    KeyframeCurve hermite;
    // Step-like plateau [0 -> 0 -> 1 -> 1] that standard Catmull-Rom would overshoot outside [0, 1]!
    const std::vector<std::pair<int64_t, double>> pts = {
        {0, 0.0}, {1000, 0.0}, {2000, 1.0}, {3000, 1.0}
    };
    for (const auto& [ms, val] : pts) {
        Keyframe kf;
        kf.ticks = msToTicks90k(ms);
        kf.value = val;
        kf.interp = InterpMode::MonotonicHermite;
        hermite.upsert(kf);
    }

    for (int ms = 0; ms <= 3000; ms += 10) {
        const double v = hermite.evaluate(msToTicks90k(ms));
        EXPECT_GE(v, -1e-9);
        EXPECT_LE(v, 1.0 + 1e-9);
    }

    // Cubic Bezier tangent clamping (x1 < 0 or x2 > 1 clamped safely to [0, 1])
    KeyframeCurve bez;
    Keyframe b0;
    b0.ticks = msToTicks90k(0);
    b0.value = 0.0;
    b0.interp = InterpMode::CubicBezier;
    b0.out_tangent_x = -5.0; // must clamp to 0.0
    b0.in_tangent_x = 0.5;
    bez.upsert(b0);

    Keyframe b1;
    b1.ticks = msToTicks90k(1000);
    b1.value = 1.0;
    b1.interp = InterpMode::CubicBezier;
    b1.in_tangent_x = 9.0; // must clamp to 1.0
    bez.upsert(b1);

    EXPECT_DOUBLE_EQ(bez.keyframes()[0].out_tangent_x, 0.0);
    EXPECT_DOUBLE_EQ(bez.keyframes()[1].in_tangent_x, 1.0);
    const double mid = bez.evaluate(msToTicks90k(500));
    EXPECT_GE(mid, 0.0);
    EXPECT_LE(mid, 1.0);
}

TEST(PhaseE3EffectStack, LeftTrimKeyframeAnchoringAndUndoRedoExactRestoration) {
    SequenceModel seq;
    CommandStack cmd_stack;
    EditAlgebra algebra(seq, cmd_stack, nullptr);

    TimelineStrip strip;
    strip.id = "clip_v1";
    strip.type = StripType::Video;
    strip.track_index = kTrackVideo;
    strip.timeline_start_ms = 2000;
    strip.timeline_duration_ms = 8000;
    strip.source_in_ms = 1000;
    strip.source_out_ms = 9000;
    strip.media_duration_ms = 20000;
    strip.syncTicksFromMs();

    auto* fx = strip.effect_stack.addEffect("color_grade_uber");
    ASSERT_NE(fx, nullptr);
    fx->start_ticks = msToTicks90k(500);
    fx->end_ticks = msToTicks90k(6000);

    Keyframe k0;
    k0.ticks = msToTicks90k(1000);
    k0.value = 0.0;
    k0.interp = InterpMode::Linear;
    fx->curves["exposure"].upsert(k0);

    Keyframe k1;
    k1.ticks = msToTicks90k(3000);
    k1.value = 1.5;
    k1.interp = InterpMode::Linear;
    fx->curves["exposure"].upsert(k1);

    seq.addStrip(std::move(strip));

    // Left-trim by +1000 ms (90000 ticks)
    const auto trim_res = algebra.trimStripClamped("clip_v1", true, msToTicks90k(1000));
    ASSERT_TRUE(trim_res.ok());
    EXPECT_EQ(trim_res.value(), msToTicks90k(1000));

    const auto* trimmed = seq.findStripById("clip_v1");
    ASSERT_NE(trimmed, nullptr);
    ASSERT_EQ(trimmed->effect_stack.size(), 1u);
    const auto& inst = trimmed->effect_stack.instances()[0];
    // Effect ranges and keyframes MUST have shifted by -1000 ms!
    EXPECT_EQ(inst.start_ticks, msToTicks90k(-500));
    EXPECT_EQ(inst.end_ticks, msToTicks90k(5000));
    const auto& kfs = inst.curves.at("exposure").keyframes();
    ASSERT_EQ(kfs.size(), 2u);
    EXPECT_EQ(kfs[0].ticks, msToTicks90k(0));
    EXPECT_EQ(kfs[1].ticks, msToTicks90k(2000));

    // Pure-delta Undo MUST restore exact original ranges & keyframes
    ASSERT_TRUE(cmd_stack.undo());
    const auto* undone = seq.findStripById("clip_v1");
    ASSERT_NE(undone, nullptr);
    const auto& inst_u = undone->effect_stack.instances()[0];
    EXPECT_EQ(inst_u.start_ticks, msToTicks90k(500));
    EXPECT_EQ(inst_u.end_ticks, msToTicks90k(6000));
    EXPECT_EQ(inst_u.curves.at("exposure").keyframes()[0].ticks, msToTicks90k(1000));
    EXPECT_EQ(inst_u.curves.at("exposure").keyframes()[1].ticks, msToTicks90k(3000));

    // Redo MUST re-apply exact shifted ranges & keyframes
    ASSERT_TRUE(cmd_stack.redo());
    const auto* redone = seq.findStripById("clip_v1");
    ASSERT_NE(redone, nullptr);
    const auto& inst_r = redone->effect_stack.instances()[0];
    EXPECT_EQ(inst_r.start_ticks, msToTicks90k(-500));
    EXPECT_EQ(inst_r.curves.at("exposure").keyframes()[0].ticks, msToTicks90k(0));
}

TEST(PhaseE3EffectRegistry, RegistryDescriptorsAndStackJsonRoundTrip) {
    const auto& reg = EffectRegistry::instance();
    EXPECT_NE(reg.find("color_grade_uber"), nullptr);
    EXPECT_NE(reg.find("cas_sharpen"), nullptr);
    EXPECT_NE(reg.find("gaussian_blur"), nullptr);
    EXPECT_NE(reg.find("transform_2d"), nullptr);
    EXPECT_NE(reg.find("audio_gain_tone"), nullptr);

    EffectStack stack;
    auto* fx1 = stack.addEffect("color_grade_uber");
    ASSERT_NE(fx1, nullptr);
    fx1->params["exposure"] = 0.75;
    Keyframe kf;
    kf.ticks = msToTicks90k(500);
    kf.value = 1.25;
    kf.interp = InterpMode::CubicBezier;
    fx1->curves["exposure"].upsert(kf);

    auto* fx2 = stack.addEffect("cas_sharpen");
    ASSERT_NE(fx2, nullptr);

    const nlohmann::json j = stack.toJson();
    const EffectStack restored = EffectStack::fromJson(j);
    ASSERT_EQ(restored.size(), 2u);
    EXPECT_EQ(restored.instances()[0].effect_id, "color_grade_uber");
    EXPECT_DOUBLE_EQ(
        EffectStack::evaluateParam(restored.instances()[0], "exposure", msToTicks90k(500)),
        1.25
    );
    EXPECT_EQ(restored.instances()[1].effect_id, "cas_sharpen");
}

TEST(PhaseE3AudioMasterBus, PerSampleRampClickFreeAndEqualPowerCrossfade) {
    // 1. Equal-power crossfade energy conservation: w_out^2 + w_in^2 == 1.0
    for (int i = 0; i <= 100; ++i) {
        const float u = static_cast<float>(i) / 100.0f;
        float w_out = 0.0f;
        float w_in = 0.0f;
        AudioMasterBus::evaluateEqualPowerCrossfade(u, w_out, w_in);
        EXPECT_NEAR(w_out * w_out + w_in * w_in, 1.0f, 1e-5f);
    }

    // 2. Per-sample ramped gain click-free derivative test (DC 1.0 ramped 0 -> 1 over 480 samples)
    constexpr size_t kFrames = 480;
    std::vector<float> buf(kFrames * 2, 1.0f);
    AudioMasterBus::applyPerSampleGainRamp(buf.data(), kFrames, 0.0f, 1.0f);

    float max_deriv = 0.0f;
    for (size_t i = 1; i < kFrames; ++i) {
        const float d = std::abs(buf[i * 2] - buf[(i - 1) * 2]);
        if (d > max_deriv) max_deriv = d;
    }
    EXPECT_LT(max_deriv, 0.005f);
    EXPECT_NEAR(buf[0], 0.0f, 1e-5f);
    EXPECT_NEAR(buf[(kFrames - 1) * 2], 1.0f, 1e-5f);
}

TEST(PhaseE3AudioMasterBus, PostMixLimiterAndVoAutoDuckingUnderPlus12DbSum) {
    SequenceModel seq;
    seq.mutableAudioDucking().enabled = true;
    seq.mutableAudioDucking().duck_db = -12.0f;
    seq.mutableAudioDucking().video_bed_duck_db = -6.0f;
    seq.mutableAudioDucking().attack_ms = 20;
    seq.mutableAudioDucking().release_ms = 100;
    seq.mutableAudioDucking().voice_threshold_db = -36.0f;

    TimelineStrip vid;
    vid.id = "v1";
    vid.type = StripType::Video;
    vid.track_index = kTrackVideo;
    vid.timeline_start_ms = 0;
    vid.timeline_duration_ms = 5000;
    vid.gain_db = 12.0f; // +12 dB hot signal!
    vid.syncTicksFromMs();
    seq.addStrip(vid);

    TimelineStrip mus;
    mus.id = "m1";
    mus.type = StripType::Audio;
    mus.track_index = kTrackAudio;
    mus.timeline_start_ms = 0;
    mus.timeline_duration_ms = 5000;
    mus.gain_db = 12.0f; // +12 dB hot signal!
    mus.syncTicksFromMs();
    seq.addStrip(mus);

    TimelineStrip vo;
    vo.id = "vo1";
    vo.type = StripType::VoiceOver;
    vo.track_index = kTrackVoiceOver;
    vo.timeline_start_ms = 0;
    vo.timeline_duration_ms = 5000;
    vo.gain_db = 6.0f;
    vo.syncTicksFromMs();
    seq.addStrip(vo);

    AudioMasterBus bus;
    constexpr int kSr = 48000;
    constexpr size_t kFrames = 2400; // 50 ms
    std::vector<float> out(kFrames * 2, 0.0f);

    auto provider = [](const TimelineStrip& s, TimecodeMs, size_t frames, int sr, float* dst) -> bool {
        const float freq = (s.track_index == kTrackVoiceOver) ? 300.0f : 440.0f;
        for (size_t i = 0; i < frames; ++i) {
            const float sample = 0.8f * std::sin(2.0f * 3.14159265f * freq * static_cast<float>(i) / static_cast<float>(sr));
            dst[i * 2] = sample;
            dst[i * 2 + 1] = sample;
        }
        return true;
    };

    bus.mixBlock(seq, 0, kFrames, kSr, provider, out.data());

    // Strict post-mix limiter guarantee: |out[i]| <= 1.0f under extreme +12 dB multi-track sum!
    float peak = 0.0f;
    for (float s : out) {
        EXPECT_LE(std::abs(s), 1.0f);
        if (std::abs(s) > peak) peak = std::abs(s);
    }
    EXPECT_GT(peak, 0.5f);
    // VO auto-ducking must have engaged (negative reduction dB)
    EXPECT_LT(bus.duckReductionDb(), -3.0f);
}

} // namespace
