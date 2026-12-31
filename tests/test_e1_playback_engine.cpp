#include "media/AudioEngine.hpp"
#include "media/DecoderPool.hpp"
#include "media/PlaybackClock.hpp"
#include "media/VideoDecoder.hpp"
#include "render/VideoEncoder.hpp"
#include "timeline/SequenceModel.hpp"
#include "timeline/TimeRemapper.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <vector>

namespace {

using namespace replaylark;
using namespace replaylark::media;
using namespace replaylark::timeline;

std::filesystem::path synthesizeTestMp4(const std::filesystem::path& dir, const std::string& name, int frames = 60) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const auto out_path = dir / name;

    render::VideoEncoder encoder;
    render::VideoEncoderConfig cfg;
    cfg.output_path = out_path;
    cfg.width = 320;
    cfg.height = 180;
    cfg.fps_num = 30;
    cfg.fps_den = 1;
    cfg.video_bitrate_bps = 600000;
    cfg.preferred_encoder = "libopenh264";
    cfg.include_audio = false;

    auto open_res = encoder.open(cfg);
    if (!open_res.ok()) {
        return {};
    }

    std::vector<uint8_t> rgba(static_cast<size_t>(cfg.width) * cfg.height * 4, 0);
    for (int f = 0; f < frames; ++f) {
        const uint8_t r = static_cast<uint8_t>((f * 7) % 255);
        const uint8_t g = static_cast<uint8_t>(120);
        const uint8_t b = static_cast<uint8_t>((255 - f * 4) % 255);
        for (size_t p = 0; p < rgba.size(); p += 4) {
            rgba[p] = r;
            rgba[p + 1] = g;
            rgba[p + 2] = b;
            rgba[p + 3] = 255;
        }
        auto wr = encoder.pushVideoFrameRgba(rgba.data(), cfg.width * 4, f);
        if (!wr.ok()) {
            return {};
        }
    }
    if (!encoder.finalize().ok()) {
        return {};
    }
    return out_path;
}

TEST(E1PlaybackEngine, AtomicCasStaleFrameDrop) {
    DecodeTaskState task1;
    EXPECT_FALSE(task1.isDropped());
    EXPECT_FALSE(task1.isStarted());

    // Dropped before start -> worker cannot start it.
    EXPECT_TRUE(task1.tryDrop());
    EXPECT_TRUE(task1.isDropped());
    EXPECT_FALSE(task1.tryStart());
    EXPECT_FALSE(task1.isStarted());

    // Started before drop -> producer cannot drop it.
    DecodeTaskState task2;
    EXPECT_TRUE(task2.tryStart());
    EXPECT_TRUE(task2.isStarted());
    EXPECT_FALSE(task2.tryDrop());
    EXPECT_FALSE(task2.isDropped());
}

TEST(E1PlaybackEngine, DecoderPoolFiftyClipsBoundedConcurrency) {
    DecoderPool pool;
    HardwareCapabilities hw;
    pool.configure(hw, "sw", 16);

    // 50-clip timeline (each 3000 ms, sequential back-to-back = 150 seconds total).
    std::vector<PoolClipSpec> clips;
    clips.reserve(50);
    for (int i = 0; i < 50; ++i) {
        PoolClipSpec spec;
        spec.clip_id = "clip_" + std::to_string(i);
        spec.timeline_start_ms = static_cast<TimecodeMs>(i) * 3000;
        spec.timeline_duration_ms = 3000;
        spec.source_in_ms = 0;
        spec.source_out_ms = 3000;
        spec.has_video = true;
        spec.has_audio = true;
        clips.push_back(spec);
    }
    pool.registerClips(clips);

    for (TimecodeMs t = 0; t <= 150000; t += 500) {
        pool.updatePlayhead(t);
        const auto st = pool.stats();
        EXPECT_LE(st.active_video_decoders, DecoderPool::kMaxConcurrentVideoDecoders);
        EXPECT_LE(st.active_audio_decoders, DecoderPool::kMaxConcurrentAudioDecoders);
        EXPECT_LE(st.active_video_decoders + st.active_audio_decoders, size_t{6});
    }

    // Verify distant clips are suspended outside +-1000 ms window.
    pool.updatePlayhead(75000); // Middle of clip 25
    EXPECT_TRUE(pool.isClipVideoActive("clip_25"));
    EXPECT_TRUE(pool.isClipAudioActive("clip_25"));
    EXPECT_FALSE(pool.isClipVideoActive("clip_0"));
    EXPECT_FALSE(pool.isClipAudioActive("clip_0"));
    EXPECT_FALSE(pool.isClipVideoActive("clip_49"));
    EXPECT_FALSE(pool.isClipAudioActive("clip_49"));

    pool.suspendAll();
    const auto after_suspend = pool.stats();
    EXPECT_EQ(after_suspend.active_video_decoders, size_t{0});
    EXPECT_EQ(after_suspend.active_audio_decoders, size_t{0});
}

TEST(E1PlaybackEngine, AudioGainRampZeroClicksAndScrubProbeStates) {
    // 1. Click-free 10 ms gain ramp max sample-to-sample derivative test.
    constexpr size_t kFrames = 960; // 20 ms at 48 kHz
    std::vector<float> buf(kFrames * 2, 1.0f);
    float current_gain = 0.0f;
    AudioEngine::applyGainRamp(buf.data(), kFrames, current_gain, 1.0f, 48000, 10.0f);

    float max_delta = 0.0f;
    for (size_t i = 1; i < kFrames; ++i) {
        max_delta = std::max(max_delta, std::abs(buf[i * 2] - buf[(i - 1) * 2]));
    }
    // 1.0 / 480 = 0.0020833 per sample -> strictly click-free (< 0.005).
    EXPECT_LT(max_delta, 0.005f);
    EXPECT_NEAR(current_gain, 1.0f, 0.001f);

    // 2. 4-state 200 ms Audio Scrub Probe transitions.
    AudioEngine engine;
    EXPECT_EQ(engine.scrubProbeState(), ScrubProbeState::IdleSilent);
    engine.setScrubbing(true);
    engine.scrubProbeTo(1500);
    EXPECT_EQ(engine.scrubProbeState(), ScrubProbeState::SeekAndUnmuteRamp);

    // Tiny delta <= 200 ms while active should be ignored (no stutter).
    engine.scrubProbeTo(1620);
    EXPECT_EQ(engine.scrubProbeState(), ScrubProbeState::SeekAndUnmuteRamp);

    engine.stopScrubProbe();
    EXPECT_EQ(engine.scrubProbeState(), ScrubProbeState::MutingRamp);
}

TEST(E1PlaybackEngine, PlaybackClockAudioMasterAndStopFrameSpeedRampContinuity) {
    replaylark::media::PlaybackClock clock;
    clock.seek(1000);
    clock.play();

    // Feed monotonic hardware samples: 48000 frames = 1000 ms at 48 kHz.
    clock.syncFromAudioHardware(48000, 48000, 10.0, true);
    EXPECT_EQ(clock.clockSource(), ClockSource::Audio);
    EXPECT_NEAR(static_cast<double>(clock.currentTimelineMs()), 1000.0, 12.0);

    // Advance by 2.5 seconds of audio hardware frames (120000 frames).
    clock.syncFromAudioHardware(48000 + 120000, 48000, 10.0, true);
    EXPECT_NEAR(static_cast<double>(clock.currentTimelineMs()), 3500.0, 12.0);

    // Verify Stop-Frame + Speed Ramp continuity via TimeRemapper pull-sampling.
    TimelineStrip strip;
    strip.id = "v1";
    strip.type = StripType::Video;
    strip.timeline_start_ms = 0;
    strip.source_in_ms = 0;
    strip.source_out_ms = 10000;
    strip.playback_rate = 1.0;

    StopFrameSegment sf;
    sf.id = "sf_1";
    sf.anchor_src_ms = 2000;
    sf.hold_duration_ms = 2000;
    strip.stop_frames.push_back(sf);

    SpeedRampSegment sr;
    sr.source_start_ms = 4000;
    sr.source_end_ms = 6000;
    sr.speed = 0.5f;
    strip.speed_ramps.push_back(sr);
    strip.timeline_duration_ms = TimeRemapper::effectiveDurationMs(strip);

    // Inside Stop-Frame hold [2000..4000 ms] -> source freezes at 2000 ms.
    clock.pause();
    clock.seek(3000);
    const auto hold_sample = clock.sampleStrip(strip);
    EXPECT_TRUE(hold_sample.is_frozen);
    EXPECT_EQ(hold_sample.source_ms, 2000);

    // After Stop-Frame hold -> continuous source progression.
    clock.seek(4500);
    const auto post_sample = clock.sampleStrip(strip);
    EXPECT_FALSE(post_sample.is_frozen);
    EXPECT_GE(post_sample.source_ms, 2400);

    // Scrub freezes clock cleanly.
    clock.beginScrub(5200);
    EXPECT_TRUE(clock.isScrubbing());
    EXPECT_EQ(clock.currentTimelineMs(), 5200);
    clock.updateScrubTarget(6100);
    EXPECT_EQ(clock.currentTimelineMs(), 6100);
    clock.endScrub();
    EXPECT_FALSE(clock.isScrubbing());
    EXPECT_EQ(clock.currentTimelineMs(), 6100);
}

TEST(E1PlaybackEngine, VideoDecoderSeekElisionAndSuspendWakeup) {
    const auto tmp_dir = std::filesystem::temp_directory_path() / "replaylark_e1_unit_test";
    const auto mp4_path = synthesizeTestMp4(tmp_dir, "e1_seek_test.mp4", 60);
    ASSERT_FALSE(mp4_path.empty());

    HardwareCapabilities hw;
    VideoDecoder decoder;
    ASSERT_TRUE(decoder.open(mp4_path, hw, "sw", 20).ok());

    const uint64_t seeks_after_open = decoder.realSeekCount();
    const uint64_t elisions_after_open = decoder.seekElisionCount();

    // Sequential forward steps within same GOP should elide avformat_seek_file.
    for (int f = 1; f <= 6; ++f) {
        auto r = decoder.seekToFrame(f);
        ASSERT_TRUE(r.ok());
        EXPECT_EQ(r.value()->frame_index, f);
    }
    EXPECT_GT(decoder.seekElisionCount(), elisions_after_open);
    EXPECT_EQ(decoder.realSeekCount(), seeks_after_open);

    // Out-of-window jump triggers a real seek and returns valid frame.
    auto far_res = decoder.seekToFrame(50);
    ASSERT_TRUE(far_res.ok());
    EXPECT_EQ(far_res.value()->frame_index, 50);

    // Seeking-flash fallback frame is always non-null during scrub.
    EXPECT_NE(decoder.getFrameForScrub(1000), nullptr);

    // Suspend frees decoder resources while retaining PacketIndex, and wakeup resumes cleanly.
    decoder.suspend();
    EXPECT_TRUE(decoder.isSuspended());
    EXPECT_FALSE(decoder.isOpen());
    EXPECT_GT(decoder.totalFrames(), 0);

    ASSERT_TRUE(decoder.wakeup(500).ok());
    EXPECT_FALSE(decoder.isSuspended());
    EXPECT_TRUE(decoder.isOpen());
    auto post_wake = decoder.seekToFrame(20);
    ASSERT_TRUE(post_wake.ok());
    EXPECT_EQ(post_wake.value()->frame_index, 20);

    decoder.close();
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
}

} // namespace
