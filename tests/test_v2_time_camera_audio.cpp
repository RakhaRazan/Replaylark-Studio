#include "media/WaveformExtractor.hpp"
#include "timeline/SequenceModel.hpp"
#include "timeline/TimeRemapper.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <vector>

using namespace replaylark;
using namespace replaylark::media;
using namespace replaylark::timeline;

namespace {

constexpr double kPi = 3.14159265358979323846;

std::filesystem::path makeTempCachePath(const std::string& name) {
    const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto dir = std::filesystem::temp_directory_path() /
                     ("replaylark_wf_test_" + std::to_string(ticks));
    std::filesystem::create_directories(dir);
    return dir / name;
}

} // namespace

TEST(V2TimeCameraAudioTest, TimeRemapperSpeedRampMonotonicityRoundTripAndStopFrame) {
    TimelineStrip strip;
    strip.id = "clip_sr_1";
    strip.type = StripType::Video;
    strip.timeline_start_ms = 1000;
    strip.source_in_ms = 0;
    strip.source_out_ms = 4000;
    strip.playback_rate = 1.0;

    // 0.35x slow-mo over [1000..2000] source ms with 0 ms ease for exact analytical check:
    // Play duration = 1000 (normal) + 1000 / 0.35 (2857.14 ms) + 2000 (normal) = 5857 ms
    // Plus a 1500 ms stop-frame hold at source 2500 ms -> total effective duration = 7357 ms.
    SpeedRampSegment slow;
    slow.source_start_ms = 1000;
    slow.source_end_ms = 2000;
    slow.speed = 0.35f;
    slow.ease_ms = 0;
    strip.speed_ramps.push_back(slow);

    StopFrameSegment sf;
    sf.id = "sf_1";
    sf.anchor_src_ms = 2500;
    sf.hold_duration_ms = 1500;
    strip.stop_frames.push_back(sf);

    const TimecodeMs eff = TimeRemapper::effectiveDurationMs(strip);
    const TimecodeMs expected_eff = static_cast<TimecodeMs>(std::llround(1000.0 + (1000.0 / 0.35) + 2000.0)) + 1500;
    EXPECT_EQ(eff, expected_eff);

    // Strictly monotonic non-decreasing across the entire clip
    TimecodeMs prev_src = -1;
    for (TimecodeMs t = strip.timeline_start_ms; t <= strip.timeline_start_ms + eff; t += 25) {
        const RemapSample sample = TimeRemapper::mapTimelineToSource(strip, t);
        EXPECT_TRUE(sample.in_range);
        EXPECT_GE(sample.source_ms, prev_src);
        prev_src = sample.source_ms;
    }

    // Round-trip bijectivity outside the stop-frame hold
    for (TimecodeMs src : {TimecodeMs{0}, TimecodeMs{500}, TimecodeMs{1400}, TimecodeMs{2200}, TimecodeMs{3500}, TimecodeMs{4000}}) {
        const TimecodeMs tl = TimeRemapper::mapSourceToTimeline(strip, src);
        const RemapSample back = TimeRemapper::mapTimelineToSource(strip, tl);
        EXPECT_NEAR(static_cast<double>(back.source_ms), static_cast<double>(src), 2.0);
    }

    // Smooth eased speed ramp (ease_ms = 200) also remains strictly monotonic & bijective
    strip.speed_ramps[0].ease_ms = 200;
    strip.stop_frames.clear();
    const TimecodeMs eff_eased = TimeRemapper::effectiveDurationMs(strip);
    EXPECT_GT(eff_eased, 4000);
    for (TimecodeMs src = 0; src <= 4000; src += 250) {
        const TimecodeMs tl = TimeRemapper::mapSourceToTimeline(strip, src);
        const RemapSample back = TimeRemapper::mapTimelineToSource(strip, tl);
        EXPECT_NEAR(static_cast<double>(back.source_ms), static_cast<double>(src), 2.0);
    }

    // Audio speed-ramp resampler safety: 1.0x passthrough & 0.5x clean soft-clipped slow-mo
    std::vector<float> pcm(4800 * 2u, 0.0f);
    for (size_t i = 0; i < 4800; ++i) {
        const float s = static_cast<float>(0.8 * std::sin(2.0 * kPi * 440.0 * static_cast<double>(i) / 48000.0));
        pcm[i * 2u + 0u] = s;
        pcm[i * 2u + 1u] = s;
    }
    std::vector<float> out_pass;
    TimeRemapper::processSpeedRampAudio(pcm.data(), 4800, 1.0f, false, 48000, out_pass);
    EXPECT_EQ(out_pass.size(), pcm.size());

    std::vector<float> out_slow;
    TimeRemapper::processSpeedRampAudio(pcm.data(), 4800, 0.5f, false, 48000, out_slow);
    EXPECT_EQ(out_slow.size(), 9600u * 2u);
    for (float v : out_slow) {
        EXPECT_LE(std::abs(v), 1.0f);
    }
}

TEST(V2TimeCameraAudioTest, CameraKeyframeInterpolationAndZeroBlackBorderClamping) {
    std::vector<CameraKeyframe> kfs;
    CameraKeyframe k0;
    k0.timeline_ms = 0;
    k0.zoom = 1.0f;
    k0.center_x = 0.5f;
    k0.center_y = 0.5f;
    k0.easing = telestration::EasingType::EaseInOutCubic;

    CameraKeyframe k1;
    k1.timeline_ms = 1000;
    k1.zoom = 2.5f;
    k1.center_x = 0.98f; // Extreme bottom-right corner -> must clamp to avoid black borders
    k1.center_y = 0.99f;
    k1.easing = telestration::EasingType::EaseInOutCubic;

    kfs.push_back(k0);
    kfs.push_back(k1);

    // Start: full identity frame
    const RectF r0 = evaluateCameraTransform(kfs, 0);
    EXPECT_FLOAT_EQ(r0.x, 0.0f);
    EXPECT_FLOAT_EQ(r0.y, 0.0f);
    EXPECT_FLOAT_EQ(r0.w, 1.0f);
    EXPECT_FLOAT_EQ(r0.h, 1.0f);

    // Midpoint (EaseInOutCubic at t=0.5 == 0.5): zoom = 1.75
    const RectF r_mid = evaluateCameraTransform(kfs, 500);
    EXPECT_NEAR(r_mid.w, 1.0f / 1.75f, 1e-4f);
    EXPECT_GE(r_mid.x, 0.0f);
    EXPECT_GE(r_mid.y, 0.0f);
    EXPECT_LE(r_mid.x + r_mid.w, 1.0001f);
    EXPECT_LE(r_mid.y + r_mid.h, 1.0001f);

    // End (2.5x zoom at extreme corner): w = h = 0.4, clamped so x + w == 1.0 and y + h == 1.0
    const RectF r1 = evaluateCameraTransform(kfs, 1000);
    EXPECT_NEAR(r1.w, 0.4f, 1e-4f);
    EXPECT_NEAR(r1.h, 0.4f, 1e-4f);
    EXPECT_NEAR(r1.x, 0.6f, 1e-4f);
    EXPECT_NEAR(r1.y, 0.6f, 1e-4f);
    EXPECT_LE(r1.x + r1.w, 1.0001f);
    EXPECT_LE(r1.y + r1.h, 1.0001f);

    // Top-left corner at 2.5x zoom must clamp x=0, y=0
    CameraKeyframe k_tl;
    k_tl.timeline_ms = 0;
    k_tl.zoom = 2.5f;
    k_tl.center_x = 0.01f;
    k_tl.center_y = 0.02f;
    const RectF r_tl = evaluateCameraTransform({k_tl}, 0);
    EXPECT_FLOAT_EQ(r_tl.x, 0.0f);
    EXPECT_FLOAT_EQ(r_tl.y, 0.0f);
    EXPECT_NEAR(r_tl.w, 0.4f, 1e-4f);
}

TEST(V2TimeCameraAudioTest, WaveformStreamingExtractionDownsamplingAndCacheRoundTrip) {
    // Synthesize 2.0 seconds of 48kHz stereo PCM:
    // First 1.0s at amplitude 0.25, second 1.0s at amplitude 0.85.
    constexpr int kRate = 48000;
    constexpr size_t kFrames = 96000;
    std::vector<float> pcm(kFrames * 2u, 0.0f);
    for (size_t i = 0; i < kFrames; ++i) {
        const float amp = (i < 48000) ? 0.25f : 0.85f;
        const float v = amp * static_cast<float>(std::sin(2.0 * kPi * 220.0 * static_cast<double>(i) / static_cast<double>(kRate)));
        pcm[i * 2u + 0u] = v;
        pcm[i * 2u + 1u] = v;
    }

    const WaveformData wf = WaveformExtractor::extractFromPcmBuffer(pcm.data(), kFrames, 2, kRate, 20);
    EXPECT_EQ(wf.buckets_per_second, 20);
    EXPECT_EQ(wf.duration_ms, 2000);
    EXPECT_EQ(wf.buckets.size(), 40u);

    // Query downsampled range [0..2000ms] into 4 bins: first 2 bins ~0.25, last 2 bins ~0.85
    const auto bins = wf.getPeaksForRange(0, 2000, 4);
    ASSERT_EQ(bins.size(), 4u);
    EXPECT_NEAR(bins[0].max_val, 0.25f, 0.03f);
    EXPECT_NEAR(bins[0].min_val, -0.25f, 0.03f);
    EXPECT_NEAR(bins[3].max_val, 0.85f, 0.03f);
    EXPECT_NEAR(bins[3].min_val, -0.85f, 0.03f);

    // Binary .wf cache round-trip
    const auto cache_path = makeTempCachePath("test_peaks.wf");
    ASSERT_TRUE(wf.saveToCacheFile(cache_path).ok());
    const auto loaded = WaveformData::loadFromCacheFile(cache_path);
    ASSERT_TRUE(loaded.ok());
    EXPECT_EQ(loaded.value().duration_ms, wf.duration_ms);
    EXPECT_EQ(loaded.value().buckets.size(), wf.buckets.size());
    EXPECT_FLOAT_EQ(loaded.value().buckets[35].max_val, wf.buckets[35].max_val);

    std::error_code ec;
    std::filesystem::remove_all(cache_path.parent_path(), ec);
}

TEST(V2TimeCameraAudioTest, VoiceOverAutoDuckingEnvelopeAndZeroClipping) {
    // 2.0 seconds @ 48kHz stereo:
    // - Music: constant 0.60 amplitude sine wave throughout.
    // - Voice-Over: silent [0.0..0.3s], active 0.50 speech [0.3..1.0s], silent [1.0..2.0s].
    constexpr int kRate = 48000;
    constexpr size_t kFrames = 96000;
    std::vector<float> music(kFrames * 2u, 0.0f);
    std::vector<float> voice(kFrames * 2u, 0.0f);

    for (size_t i = 0; i < kFrames; ++i) {
        const float m = 0.60f * static_cast<float>(std::sin(2.0 * kPi * 300.0 * static_cast<double>(i) / static_cast<double>(kRate)));
        music[i * 2u + 0u] = m;
        music[i * 2u + 1u] = m;

        if (i >= 14400 && i < 48000) { // 300 ms .. 1000 ms
            const float v = 0.50f * static_cast<float>(std::sin(2.0 * kPi * 520.0 * static_cast<double>(i) / static_cast<double>(kRate)));
            voice[i * 2u + 0u] = v;
            voice[i * 2u + 1u] = v;
        }
    }

    AudioDuckingConfig cfg;
    cfg.enabled = true;
    cfg.duck_db = -12.0f; // target linear gain ~0.2512
    cfg.attack_ms = 120;
    cfg.release_ms = 350;
    cfg.voice_threshold_db = -36.0f;

    std::vector<float> mixed;
    std::vector<float> gain_env;
    AudioDuckingProcessor::mixWithAutoDucking(
        nullptr,
        music.data(),
        voice.data(),
        kFrames,
        kRate,
        cfg,
        mixed,
        &gain_env
    );

    ASSERT_EQ(mixed.size(), kFrames * 2u);
    ASSERT_EQ(gain_env.size(), kFrames);

    // Before voice starts (t = 100 ms): music gain is 1.0
    EXPECT_NEAR(gain_env[4800], 1.0f, 1e-3f);

    // Well inside active voice speech (t = 700 ms): music attenuated by ~-12 dB (~0.2512)
    const float expected_duck = std::pow(10.0f, -12.0f / 20.0f);
    EXPECT_NEAR(gain_env[33600], expected_duck, 0.03f);

    // After voice ends + release_ms (t = 1000ms + 380ms = 1380ms -> frame 66240): recovered > 0.92
    EXPECT_GT(gain_env[66240], 0.92f);
    // By t = 1900 ms: fully recovered to ~1.0
    EXPECT_NEAR(gain_env[91200], 1.0f, 0.02f);

    // Zero clipping safety across entire mix (|sample| <= 1.0f)
    for (float s : mixed) {
        EXPECT_LE(std::abs(s), 1.0f);
    }
}
