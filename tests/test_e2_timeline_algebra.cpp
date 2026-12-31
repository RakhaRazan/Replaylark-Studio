#include <gtest/gtest.h>

#include "core/CommandStack.hpp"
#include "media/WaveformExtractor.hpp"
#include "timeline/EditAlgebra.hpp"
#include "timeline/SequenceModel.hpp"
#include "timeline/TimelineSnapIndex.hpp"

#include <cmath>
#include <filesystem>
#include <vector>

using namespace replaylark;
using namespace replaylark::timeline;
using namespace replaylark::media;

namespace {

TimelineStrip makeStrip(
    const std::string& id,
    int track,
    TimecodeMs start_ms,
    TimecodeMs dur_ms,
    TimecodeMs src_in_ms = 0,
    TimecodeMs media_dur_ms = 60000
) {
    TimelineStrip s;
    s.id = id;
    s.sequence_id = "seq_test";
    s.type = (track == kTrackAudio || track == kTrackVoiceOver) ? StripType::Audio : StripType::Video;
    s.track_index = track;
    s.timeline_start_ms = start_ms;
    s.timeline_duration_ms = dur_ms;
    s.source_in_ms = src_in_ms;
    s.source_out_ms = src_in_ms + dur_ms;
    s.media_duration_ms = media_dur_ms;
    s.syncTicksFromMs();
    return s;
}

} // namespace

TEST(PhaseE2TimelineAlgebra, Ticks90kExactRoundTripAndNtscAlignment) {
    // Exact integer ms round-trip
    for (TimecodeMs ms : {0LL, 1LL, 33LL, 1000LL, 5400000LL}) {
        EXPECT_EQ(ticks90kToMs(msToTicks90k(ms)), ms);
    }

    // 29.97 fps (30000/1001): 3003 ticks per frame exact -> 30,000 frames = 1001 seconds exact (0 ms drift)
    EXPECT_EQ(ticksPerFrame90k(30000, 1001), 3003);
    const Ticks90k ntsc_1001s = 30000LL * 3003LL;
    EXPECT_EQ(alignTicksToFps(ntsc_1001s, 30000, 1001, TickAlignMode::Round), ntsc_1001s);
    EXPECT_EQ(ticks90kToMs(ntsc_1001s), 1001000LL);

    // 23.976 fps (24000/1001): 24,000 frames = 1001 seconds exact (0 ms drift)
    const Ticks90k film_1001s = 1001LL * kTicksPerSecond;
    EXPECT_EQ(alignTicksToFps(film_1001s, 24000, 1001, TickAlignMode::Round), film_1001s);

    // 59.94 fps (60000/1001): 60,000 frames = 1001 seconds exact (0 ms drift)
    EXPECT_EQ(alignTicksToFps(film_1001s, 60000, 1001, TickAlignMode::Round), film_1001s);
}

TEST(PhaseE2TimelineAlgebra, Max2OverlapBoundaryClampingMoveAndTrimAndFullContainment) {
    SequenceModel seq;
    // Clip A [1000, 5000] and Clip B [3000, 7000] create a 2-deep overlap zone at [3000, 5000].
    seq.addStrip(makeStrip("a", kTrackVideo, 1000, 4000));
    seq.addStrip(makeStrip("b", kTrackVideo, 3000, 4000));
    // Clip C [0, 800] sits to the left; moving C right by +4000 would cross [3000, 5000].
    seq.addStrip(makeStrip("c", kTrackVideo, 0, 800));

    CommandStack stack;
    EditAlgebra algebra(seq, stack);

    // Move C right by +4000ms -> MUST clamp to legal boundary where C.end == 3000ms (delta = +2200ms), NEVER hard-reject to 0!
    const auto mv = algebra.moveStripClamped("c", kTrackVideo, msToTicks90k(4000));
    ASSERT_TRUE(mv.ok());
    EXPECT_EQ(ticks90kToMs(mv.value()), 2200);
    EXPECT_EQ(seq.findStripById("c")->timeline_start_ms, 2200);
    EXPECT_EQ(seq.findStripById("c")->timelineEndMs(), 3000);

    // Trim C's right edge by +2500ms (attempting full containment over [3000, 5000]) -> clamped to 0ms expansion!
    const auto tr = algebra.trimStripClamped("c", false, msToTicks90k(2500));
    ASSERT_TRUE(tr.ok());
    EXPECT_EQ(ticks90kToMs(tr.value()), 0);
    EXPECT_EQ(seq.findStripById("c")->timelineEndMs(), 3000);

    // Full-containment interval test check
    EXPECT_TRUE(intervalsOverlap(msToTicks90k(1000), msToTicks90k(9000), msToTicks90k(3000), msToTicks90k(5000)));
    EXPECT_FALSE(intervalsOverlap(msToTicks90k(1000), msToTicks90k(3000), msToTicks90k(3000), msToTicks90k(5000)));

    // OverlapTransition between A and B auto-created
    ASSERT_GE(seq.overlaps().size(), 1u);
}

TEST(PhaseE2TimelineAlgebra, MagneticSnapAttractAndBreakFreeHysteresis) {
    SequenceModel seq;
    seq.addStrip(makeStrip("a", kTrackVideo, 0, 5000));
    seq.addStrip(makeStrip("b", kTrackVideo, 8000, 4000));
    seq.setMarkInOutTicks(msToTicks90k(2000), msToTicks90k(10000));
    seq.mutableMarkers().push_back(TimelineMarker{"m1", msToTicks90k(6000), "Chance", "#F8B4CB"});

    TimelineSnapIndex idx;
    idx.build(seq, {"b"}, msToTicks90k(7000));

    // px_per_ms = 0.1 -> 20px = 200ms attract, 4px = 40ms break-free
    const double px_per_ms = 0.1;
    // Moving b (start=8000) by -900ms -> proposed 7100ms, within 200ms of playhead 7000ms!
    const auto s1 = idx.computeMagneticSnap({msToTicks90k(8000)}, msToTicks90k(-900), px_per_ms, 30, 1);
    EXPECT_TRUE(s1.snapped);
    EXPECT_EQ(ticks90kToMs(s1.guide_ticks), 7000);
    EXPECT_EQ(s1.target_kind, SnapSource::Playhead);

    // Hysteresis: while pinned to 7000ms, small pull of +30ms (<= 40ms break-free) stays pinned!
    const auto s2 = idx.computeMagneticSnap(
        {msToTicks90k(8000)}, msToTicks90k(-970), px_per_ms, 30, 1, msToTicks90k(7000)
    );
    EXPECT_TRUE(s2.snapped);
    EXPECT_EQ(ticks90kToMs(s2.guide_ticks), 7000);

    // Pull past 200ms attract (e.g. -650ms -> 7350ms) breaks free!
    const auto s3 = idx.computeMagneticSnap(
        {msToTicks90k(8000)}, msToTicks90k(-650), px_per_ms, 30, 1, msToTicks90k(7000)
    );
    EXPECT_FALSE(s3.snapped);
    EXPECT_EQ(ticks90kToMs(s3.snapped_delta_ticks), -650);
}

TEST(PhaseE2TimelineAlgebra, RippleRollingSlipSlideRazorGroupAndJlCut) {
    SequenceModel seq;
    seq.addStrip(makeStrip("a", kTrackVideo, 0, 5000, 1000, 30000));
    seq.addStrip(makeStrip("b", kTrackVideo, 5000, 5000, 2000, 30000));
    seq.addStrip(makeStrip("c", kTrackVideo, 10000, 5000, 3000, 30000));
    seq.addStrip(makeStrip("au_a", kTrackAudio, 0, 5000, 1000, 30000));
    seq.mutableMarkers().push_back(TimelineMarker{"m_down", msToTicks90k(12000), "Late", "#FFFFFF"});

    CommandStack stack;
    EditAlgebra algebra(seq, stack);

    // Slip B by +500ms: timeline [5000, 10000] fixed, source_in 2000 -> 2500
    ASSERT_TRUE(algebra.slipEdit("b", msToTicks90k(500)).ok());
    EXPECT_EQ(seq.findStripById("b")->timeline_start_ms, 5000);
    EXPECT_EQ(seq.findStripById("b")->source_in_ms, 2500);

    // Rolling edit between A and B by +1000ms: A ends at 6000, B starts at 6000 with dur 4000
    ASSERT_TRUE(algebra.rollingEdit("a", "b", msToTicks90k(1000)).ok());
    EXPECT_EQ(seq.findStripById("a")->timelineEndMs(), 6000);
    EXPECT_EQ(seq.findStripById("b")->timeline_start_ms, 6000);
    EXPECT_EQ(seq.findStripById("b")->timeline_duration_ms, 4000);

    // Slide B by -500ms: A shrinks to 5500, B moves to [5500, 9500], C expands left to [9500, 15000]
    ASSERT_TRUE(algebra.slideEdit("b", msToTicks90k(-500)).ok());
    EXPECT_EQ(seq.findStripById("a")->timelineEndMs(), 5500);
    EXPECT_EQ(seq.findStripById("b")->timeline_start_ms, 5500);
    EXPECT_EQ(seq.findStripById("c")->timeline_start_ms, 9500);

    // Link A + au_a -> Group-Aware Razor Cut at 2500ms -> creates new right-hand ClipGroup
    const auto lnk = algebra.linkClips({"a", "au_a"});
    ASSERT_TRUE(lnk.ok());
    const auto rzr = algebra.razorCut("a", msToTicks90k(2500));
    ASSERT_TRUE(rzr.ok());
    EXPECT_EQ(rzr.value().right_strip_ids.size(), 2u);
    EXPECT_FALSE(rzr.value().new_right_group_id.empty());
    EXPECT_NE(seq.findGroupById(rzr.value().new_right_group_id), nullptr);

    // J/L-Cut via Alt-override (bypass_group = true): trim audio left independently while preserving group
    const auto jl = algebra.trimStripClamped("au_a", true, msToTicks90k(200), true);
    ASSERT_TRUE(jl.ok());
    EXPECT_EQ(seq.findStripById("au_a")->timeline_start_ms, 200);
    EXPECT_EQ(seq.findStripById("a")->timeline_start_ms, 0);
    EXPECT_FALSE(seq.findStripById("au_a")->group_id.empty());

    // Ripple Delete B: shifts C and downstream marker left by B's duration (4000ms)
    const auto rip = algebra.rippleDelete({"b"});
    ASSERT_TRUE(rip.ok());
    EXPECT_EQ(seq.findStripById("b"), nullptr);
    EXPECT_EQ(seq.findStripById("c")->timeline_start_ms, 5500);
    EXPECT_EQ(seq.markers()[0].ticks, msToTicks90k(8000));
}

TEST(PhaseE2TimelineAlgebra, TrackMuteSoloLockTruthTableAndPureDeltaUndo) {
    SequenceModel seq;
    seq.addStrip(makeStrip("a", kTrackVideo, 0, 5000));
    seq.addStrip(makeStrip("au", kTrackAudio, 0, 5000));

    // Audibility truth table: audible = anySolo ? solo : !mute
    EXPECT_TRUE(seq.isTrackAudible(kTrackVideo));
    EXPECT_TRUE(seq.isTrackAudible(kTrackAudio));
    seq.mutableTrackState(kTrackAudio).muted = true;
    EXPECT_FALSE(seq.isTrackAudible(kTrackAudio));
    seq.mutableTrackState(kTrackVideo).soloed = true;
    EXPECT_TRUE(seq.isTrackAudible(kTrackVideo));
    EXPECT_FALSE(seq.isTrackAudible(kTrackAudio));
    seq.mutableTrackState(kTrackAudio).soloed = true;
    EXPECT_TRUE(seq.isTrackAudible(kTrackAudio)); // Solo overrides mute!

    // Locked track rejects edits cleanly
    seq.mutableTrackState(kTrackVideo).locked = true;
    CommandStack stack;
    EditAlgebra algebra(seq, stack);
    const auto locked_res = algebra.moveStripClamped("a", kTrackVideo, msToTicks90k(1000));
    EXPECT_FALSE(locked_res.ok());
    EXPECT_NE(locked_res.error().message.find("LockedTrack"), std::string::npos);

    // Pure-delta Undo/Redo restores exact Ticks90k without re-invoking magnetic snapping
    seq.mutableTrackState(kTrackVideo).locked = false;
    seq.findStripById("a")->start_ticks = 12345; // Exact non-snapped sub-ms tick
    seq.findStripById("a")->syncMsFromTicks();
    ASSERT_TRUE(algebra.moveStripClamped("a", kTrackVideo, 50000).ok());
    EXPECT_EQ(seq.findStripById("a")->start_ticks, 62345);
    stack.undo();
    EXPECT_EQ(seq.findStripById("a")->start_ticks, 12345);
    stack.redo();
    EXPECT_EQ(seq.findStripById("a")->start_ticks, 62345);
}

TEST(PhaseE2TimelineAlgebra, FourLevelWaveformLodPreservesNarrowTransientPeak) {
    // 2 seconds @ 48 kHz stereo PCM with a single 4-sample whistle/kick spike of +0.98 at 1.0s
    constexpr int kSampleRate = 48000;
    constexpr size_t kFrames = kSampleRate * 2;
    std::vector<float> pcm(kFrames * 2, 0.0f);
    for (size_t i = kSampleRate; i < kSampleRate + 4; ++i) {
        pcm[i * 2] = 0.98f;
        pcm[i * 2 + 1] = 0.98f;
    }

    const WaveformData wf = WaveformExtractor::extractFromPcmBuffer(pcm.data(), kFrames, 2, kSampleRate);
    EXPECT_FALSE(wf.lod_levels[0].empty());
    EXPECT_FALSE(wf.lod_levels[1].empty());
    EXPECT_FALSE(wf.lod_levels[2].empty());
    EXPECT_FALSE(wf.lod_levels[3].empty());

    // Query at coarse zoom (widthPx = 32) and fine zoom (widthPx = 256): spike >= 0.95 MUST survive at BOTH!
    for (int width_px : {32, 128, 256}) {
        const auto peaks = wf.queryLod(0, 2000, width_px);
        ASSERT_EQ(static_cast<int>(peaks.size()), width_px);
        float max_peak = 0.0f;
        for (const auto& b : peaks) {
            max_peak = std::max(max_peak, b.max_val);
        }
        EXPECT_GT(max_peak, 0.95f) << "Transient vanished at width_px=" << width_px;
    }

    // Verify .wf2 cache round-trip
    const std::filesystem::path tmp_wf2 = std::filesystem::temp_directory_path() / L"replaylark_e2_lod_test.wf2";
    ASSERT_TRUE(wf.saveToCacheFile(tmp_wf2).ok());
    const auto loaded = WaveformData::loadFromCacheFile(tmp_wf2);
    std::error_code ec;
    std::filesystem::remove(tmp_wf2, ec);
    ASSERT_TRUE(loaded.ok());
    EXPECT_EQ(loaded.value().lod_levels[0].size(), wf.lod_levels[0].size());
    EXPECT_EQ(loaded.value().lod_levels[3].size(), wf.lod_levels[3].size());
}
