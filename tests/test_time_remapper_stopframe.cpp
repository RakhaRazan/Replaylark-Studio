#include "core/CommandStack.hpp"
#include "data/ProjectDatabase.hpp"
#include "media/VoiceOverRecorder.hpp"
#include "timeline/SequenceModel.hpp"
#include "timeline/TimeRemapper.hpp"
#include "timeline/TimelineOperations.hpp"
#include "timeline/TitleCardBuilder.hpp"

#include <gtest/gtest.h>
#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

using namespace replaylark;
using namespace replaylark::timeline;
using namespace replaylark::media;

std::filesystem::path makeTempTestDir(const std::string& tag) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto dir = std::filesystem::temp_directory_path() /
        ("replaylark_p5_1_" + tag + "_" + std::to_string(stamp));
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

TimelineStrip makeVideoStrip(
    const std::string& id,
    TimecodeMs tl_start,
    TimecodeMs src_in,
    TimecodeMs src_out,
    TimecodeMs media_dur = 60000
) {
    TimelineStrip s;
    s.id = id;
    s.sequence_id = "seq_main";
    s.type = StripType::Video;
    s.track_index = kTrackVideo;
    s.timeline_start_ms = tl_start;
    s.source_in_ms = src_in;
    s.source_out_ms = src_out;
    s.media_duration_ms = media_dur;
    s.playback_rate = 1.0;
    s.timeline_duration_ms = TimeRemapper::effectiveDurationMs(s);
    return s;
}

TEST(TimeRemapperStopFrameTest, ExactMappingAcrossMultipleStopFrames) {
    // Source video span [5000 .. 11000] (6000 ms), placed at timeline 1000 ms.
    // Stop-frame 1: anchor 6500 ms, hold 500 ms (0.5s).
    // Stop-frame 2: anchor 9000 ms, hold 2000 ms (2.0s).
    TimelineStrip strip = makeVideoStrip("vid_1", 1000, 5000, 11000);
    strip.stop_frames.push_back(StopFrameSegment{"sf_2", 9000, 2000});
    strip.stop_frames.push_back(StopFrameSegment{"sf_1", 6500, 500});
    strip.timeline_duration_ms = TimeRemapper::effectiveDurationMs(strip);

    EXPECT_EQ(strip.timeline_duration_ms, 6000 + 500 + 2000);

    // Before sf_1: timeline [1000 .. 2500) -> source [5000 .. 6500)
    const RemapSample before_sf1 = TimeRemapper::mapTimelineToSource(strip, 1750);
    EXPECT_TRUE(before_sf1.in_range);
    EXPECT_FALSE(before_sf1.is_frozen);
    EXPECT_EQ(before_sf1.source_ms, 5750);
    EXPECT_EQ(TimeRemapper::mapSourceToTimeline(strip, 5750), 1750);

    // Inside sf_1: timeline [2500 .. 3000) -> source locked at 6500
    const RemapSample in_sf1_start = TimeRemapper::mapTimelineToSource(strip, 2500);
    EXPECT_TRUE(in_sf1_start.is_frozen);
    EXPECT_EQ(in_sf1_start.source_ms, 6500);
    EXPECT_EQ(in_sf1_start.stop_frame_id, "sf_1");
    EXPECT_EQ(in_sf1_start.freeze_elapsed_ms, 0);
    EXPECT_EQ(in_sf1_start.freeze_duration_ms, 500);

    const RemapSample in_sf1_mid = TimeRemapper::mapTimelineToSource(strip, 2850);
    EXPECT_TRUE(in_sf1_mid.is_frozen);
    EXPECT_EQ(in_sf1_mid.source_ms, 6500);
    EXPECT_EQ(in_sf1_mid.freeze_elapsed_ms, 350);

    // Between sf_1 and sf_2: timeline [3000 .. 5500) -> source [6500 .. 9000)
    const RemapSample between = TimeRemapper::mapTimelineToSource(strip, 4000);
    EXPECT_FALSE(between.is_frozen);
    EXPECT_EQ(between.source_ms, 7500);
    EXPECT_EQ(TimeRemapper::mapSourceToTimeline(strip, 7500), 4000);

    // Inside sf_2: timeline [5500 .. 7500) -> source locked at 9000
    const RemapSample in_sf2 = TimeRemapper::mapTimelineToSource(strip, 6700);
    EXPECT_TRUE(in_sf2.is_frozen);
    EXPECT_EQ(in_sf2.source_ms, 9000);
    EXPECT_EQ(in_sf2.stop_frame_id, "sf_2");
    EXPECT_EQ(in_sf2.freeze_elapsed_ms, 1200);
    EXPECT_EQ(in_sf2.freeze_duration_ms, 2000);

    // After sf_2: timeline [7500 .. 9500] -> source [9000 .. 11000]
    const RemapSample after_sf2 = TimeRemapper::mapTimelineToSource(strip, 8500);
    EXPECT_FALSE(after_sf2.is_frozen);
    EXPECT_EQ(after_sf2.source_ms, 10000);
    EXPECT_EQ(TimeRemapper::mapSourceToTimeline(strip, 10000), 8500);

    const RemapSample at_end = TimeRemapper::mapTimelineToSource(strip, 9500);
    EXPECT_TRUE(at_end.in_range);
    EXPECT_FALSE(at_end.is_frozen);
    EXPECT_EQ(at_end.source_ms, 11000);
}

TEST(TimelineOperationsTest, SplitPreservesZeroGapAndSourceContinuity) {
    SequenceModel model;
    CommandStack stack;
    TimelineOperations ops(model, stack);

    model.addStrip(makeVideoStrip("vid_1", 0, 2000, 12000));

    // Add a 1000 ms stop-frame at timeline 3000 ms (source 5000 ms).
    const auto sf_res = ops.addStopFrame("vid_1", 3000, 1000);
    ASSERT_TRUE(sf_res.ok()) << sf_res.error().message;
    const std::string sf_id = sf_res.value();

    // Total effective duration is now 10000 + 1000 = 11000 ms.
    ASSERT_EQ(model.findStripById("vid_1")->timeline_duration_ms, 11000);

    // Splitting inside the stop-frame [3000 .. 4000) must be rejected cleanly.
    const auto bad_split = ops.splitStripAt("vid_1", 3500);
    EXPECT_FALSE(bad_split.ok());

    // Split at timeline 6000 ms -> source = 2000 + (6000 - 1000) = 7000 ms.
    const auto split_res = ops.splitStripAt("vid_1", 6000);
    ASSERT_TRUE(split_res.ok()) << split_res.error().message;
    EXPECT_EQ(split_res.value().split_source_ms, 7000);

    const TimelineStrip* left = model.findStripById(split_res.value().left_strip_id);
    const TimelineStrip* right = model.findStripById(split_res.value().right_strip_id);
    ASSERT_NE(left, nullptr);
    ASSERT_NE(right, nullptr);

    // Zero 1-frame gap or overlap on both timeline and source clocks.
    EXPECT_EQ(left->timelineEndMs(), right->timeline_start_ms);
    EXPECT_EQ(left->timelineEndMs(), 6000);
    EXPECT_EQ(left->source_out_ms, right->source_in_ms);
    EXPECT_EQ(left->source_out_ms, 7000);
    EXPECT_EQ(left->timeline_duration_ms + right->timeline_duration_ms, 11000);

    // Stop-frame (anchor 5000 < 7000) stays bound to left half.
    ASSERT_EQ(left->stop_frames.size(), 1u);
    EXPECT_TRUE(right->stop_frames.empty());
    const TimelineStrip* sf_strip = model.findStripById(sf_id);
    ASSERT_NE(sf_strip, nullptr);
    EXPECT_EQ(sf_strip->parent_strip_id, left->id);

    // Undo restores single unsplit strip cleanly.
    ASSERT_TRUE(stack.undo());
    EXPECT_NE(model.findStripById("vid_1"), nullptr);
    EXPECT_EQ(model.findStripById(split_res.value().right_strip_id), nullptr);
    EXPECT_EQ(model.findStripById("vid_1")->timeline_duration_ms, 11000);
}

TEST(TimelineOperationsTest, RemoveGapsPacksStripsContiguously) {
    SequenceModel model;
    CommandStack stack;
    TimelineOperations ops(model, stack);

    // Leading gap [0..1500), clip 1 [1500..4500), gap [4500..7000), clip 2 [7000..10000), gap [10000..12500), clip 3 [12500..14500).
    model.addStrip(makeVideoStrip("v1", 1500, 0, 3000));
    model.addStrip(makeVideoStrip("v2", 7000, 0, 3000));
    model.addStrip(makeVideoStrip("v3", 12500, 0, 2000));

    const auto res = ops.removeGapsBetweenStrips(kTrackVideo, false);
    ASSERT_TRUE(res.ok()) << res.error().message;
    EXPECT_EQ(res.value(), 3);

    const auto packed = model.stripsOnTrack(kTrackVideo);
    ASSERT_EQ(packed.size(), 3u);
    EXPECT_EQ(packed[0]->timeline_start_ms, 0);
    EXPECT_EQ(packed[0]->timelineEndMs(), packed[1]->timeline_start_ms);
    EXPECT_EQ(packed[1]->timelineEndMs(), packed[2]->timeline_start_ms);
    EXPECT_EQ(model.totalDurationMs(), 8000);

    // Undo restores original gapped positions.
    ASSERT_TRUE(stack.undo());
    EXPECT_EQ(model.findStripById("v1")->timeline_start_ms, 1500);
    EXPECT_EQ(model.findStripById("v2")->timeline_start_ms, 7000);
    EXPECT_EQ(model.findStripById("v3")->timeline_start_ms, 12500);
}

TEST(TitleCardBuilderTest, InsertsZOrderedStripsAndRollsBackOnUndo) {
    const auto temp_dir = makeTempTestDir("title_card");
    const auto logo_path = temp_dir / L"club_logo.png";
    const auto corrupt_path = temp_dir / L"corrupt.png";

    // Create a valid 64x64 BGRA PNG with non-trivial alpha channel.
    cv::Mat rgba_logo(64, 64, CV_8UC4, cv::Scalar(138, 29, 51, 200));
    ASSERT_TRUE(cv::imwrite(logo_path.string(), rgba_logo));

    // Create a corrupt PNG file to verify clean rejection.
    {
        std::ofstream bad(corrupt_path, std::ios::binary);
        bad << "NOT_A_PNG_FILE";
    }

    SequenceModel model;
    CommandStack stack;
    model.addStrip(makeVideoStrip("match_clip", 0, 0, 5000));

    // Corrupt logo must fail cleanly without mutating the sequence.
    TitleCardSpec bad_spec;
    bad_spec.title_text = "Shots vs Opponent";
    bad_spec.logo_path = corrupt_path;
    const auto bad_res = TitleCardBuilder::insertIntroTitleCard(model, stack, bad_spec);
    EXPECT_FALSE(bad_res.ok());
    EXPECT_EQ(model.strips().size(), 1u);
    EXPECT_EQ(model.findStripById("match_clip")->timeline_start_ms, 0);

    // Valid title card inserts matte (Track 2) + logo + heading + subtitle (Track 4) and shifts video.
    TitleCardSpec spec;
    spec.duration_ms = 3500;
    spec.background_color_hex = kMatteReplaylarkIndigo;
    spec.title_text = "Shots vs Opponent";
    spec.subtitle_text = "2026-12-29";
    spec.logo_path = logo_path;

    const auto ok_res = TitleCardBuilder::insertIntroTitleCard(model, stack, spec);
    ASSERT_TRUE(ok_res.ok()) << ok_res.error().message;
    ASSERT_TRUE(ok_res.value().logo_info.has_value());
    EXPECT_EQ(ok_res.value().logo_info->width, 64);
    EXPECT_EQ(ok_res.value().logo_info->height, 64);
    EXPECT_EQ(ok_res.value().logo_info->channels, 4);
    EXPECT_TRUE(ok_res.value().logo_info->has_alpha);

    // Existing match clip shifted forward by 3500 ms.
    ASSERT_NE(model.findStripById("match_clip"), nullptr);
    EXPECT_EQ(model.findStripById("match_clip")->timeline_start_ms, 3500);

    // At t = 1000 ms, active strips are strictly ordered in Z-order:
    // Track 2 (ColorMatte) < Track 4 (Image logo, Text heading, Text subtitle).
    const auto active = model.stripsAtTime(1000);
    ASSERT_EQ(active.size(), 4u);
    EXPECT_EQ(active[0]->type, StripType::ColorMatte);
    EXPECT_EQ(active[0]->track_index, kTrackColorMatte);
    EXPECT_EQ(active[1]->type, StripType::Image);
    EXPECT_EQ(active[1]->track_index, kTrackOverlay);
    EXPECT_EQ(active[2]->type, StripType::Text);
    EXPECT_EQ(active[2]->text_overlay.text, "Shots vs Opponent");
    EXPECT_EQ(active[3]->type, StripType::Text);
    EXPECT_EQ(active[3]->text_overlay.text, "2026-12-29");

    // CommandStack::undo() rolls back 100% cleanly.
    ASSERT_TRUE(stack.undo());
    EXPECT_EQ(model.strips().size(), 1u);
    EXPECT_EQ(model.findStripById("match_clip")->timeline_start_ms, 0);

    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
}

TEST(SequencePersistenceTest, SqliteWalRoundTripPreservesAllTracksAndStopFrames) {
    const auto temp_dir = makeTempTestDir("sqlite_roundtrip");

    ProjectDatabase db;
    ASSERT_TRUE(db.open(temp_dir).ok());
    ASSERT_TRUE(db.createProject("proj_p5", "Phase 5 Montage").ok());

    SequenceModel saved;
    saved.metadata().id = "seq_montage_1";
    saved.metadata().name = "Half-Time Clips";
    CommandStack stack;
    TimelineOperations ops(saved, stack, &db);

    saved.addStrip(makeVideoStrip("clip_a", 0, 1000, 7000));
    saved.addStrip(makeVideoStrip("clip_b", 7000, 2000, 6000));

    const auto sf_res = ops.addStopFrame("clip_a", 2500, 1500);
    ASSERT_TRUE(sf_res.ok()) << sf_res.error().message;

    // Verify ripple pushed clip_b forward by 1500 ms.
    EXPECT_EQ(saved.findStripById("clip_b")->timeline_start_ms, 8500);

    TitleCardSpec card;
    card.duration_ms = 3500;
    card.title_text = "Pressing Triggers";
    card.subtitle_text = "First Half";
    ASSERT_TRUE(TitleCardBuilder::insertIntroTitleCard(saved, stack, card, &db).ok());

    // Add a voice-over strip on Track 6.
    TimelineStrip vo;
    vo.id = "vo_1";
    vo.sequence_id = saved.metadata().id;
    vo.type = StripType::VoiceOver;
    vo.track_index = kTrackVoiceOver;
    vo.timeline_start_ms = 3500;
    vo.timeline_duration_ms = 4000;
    vo.audio_clip.relative_path = "voiceovers/vo_test.wav";
    vo.audio_clip.gain = 0.9f;
    saved.addStrip(std::move(vo));

    ASSERT_TRUE(saved.saveToDatabase(db).ok());

    // Reload into a brand-new SequenceModel instance.
    SequenceModel loaded;
    const auto load_res = loaded.loadFromDatabase(db, "seq_montage_1");
    ASSERT_TRUE(load_res.ok()) << load_res.error().message;

    EXPECT_EQ(loaded.metadata().name, "Half-Time Clips");
    EXPECT_EQ(loaded.strips().size(), saved.strips().size());
    EXPECT_EQ(loaded.totalDurationMs(), saved.totalDurationMs());

    const TimelineStrip* loaded_clip_a = loaded.findStripById("clip_a");
    ASSERT_NE(loaded_clip_a, nullptr);
    EXPECT_EQ(loaded_clip_a->timeline_start_ms, 3500);
    ASSERT_EQ(loaded_clip_a->stop_frames.size(), 1u);
    EXPECT_EQ(loaded_clip_a->stop_frames[0].hold_duration_ms, 1500);

    const TimelineStrip* loaded_vo = loaded.findStripById("vo_1");
    ASSERT_NE(loaded_vo, nullptr);
    EXPECT_EQ(loaded_vo->type, StripType::VoiceOver);
    EXPECT_EQ(loaded_vo->track_index, kTrackVoiceOver);
    EXPECT_EQ(loaded_vo->audio_clip.relative_path, "voiceovers/vo_test.wav");

    // Verify VoiceOverRecorder atomic WAV helper & path builder.
    const auto vo_path = VoiceOverRecorder::buildDefaultOutputPath(temp_dir);
    std::vector<int16_t> pcm_silence(4800, 0); // 100 ms @ 48 kHz mono
    const auto wav_res = VoiceOverRecorder::writeWavFileAtomic(
        vo_path,
        pcm_silence.data(),
        pcm_silence.size() * sizeof(int16_t),
        48000,
        1,
        false
    );
    ASSERT_TRUE(wav_res.ok()) << wav_res.error().message;
    EXPECT_TRUE(std::filesystem::exists(vo_path));
    EXPECT_EQ(std::filesystem::file_size(vo_path), 44u + pcm_silence.size() * sizeof(int16_t));

    // Headless device listing must never crash even if 0 mics exist.
    VoiceOverRecorder recorder;
    (void)recorder.listCaptureDevices();
    EXPECT_FALSE(recorder.isRecording());
    EXPECT_FLOAT_EQ(recorder.peakLevel(), 0.0f);

    db.close();
    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
}

} // namespace
