#include "core/CommandStack.hpp"
#include "core/PortablePaths.hpp"
#include "core/SettingsManager.hpp"
#include "data/ProjectDatabase.hpp"
#include "data/ProjectSession.hpp"
#include "data/XmlInterchange.hpp"
#include "tagging/ClipManager.hpp"
#include "tagging/ClipSorterFilter.hpp"
#include "tagging/CodingBoardModel.hpp"
#include "tagging/HotkeyRouter.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace replaylark {
namespace {

class TempDirGuard {
public:
    explicit TempDirGuard(const std::string& tag) {
        const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
        path_ = std::filesystem::temp_directory_path() /
                ("replaylark_" + tag + "_" + std::to_string(nonce));
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
        std::filesystem::create_directories(path_, ec);
    }

    ~TempDirGuard() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }

    const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

void seedTestProjectAndMedia(ProjectDatabase& db, const std::string& media_id, TimecodeMs duration_ms) {
    ASSERT_TRUE(db.createProject("proj_tag_test", "Tagging Unit Test Match").ok());
    MediaAssetRow media;
    media.id = media_id;
    media.display_name = "match_half1.mp4";
    media.relative_path = "./match_half1.mp4";
    media.container_format = "mp4";
    media.video_codec = "h264";
    media.audio_codec = "aac";
    media.width = 1920;
    media.height = 1080;
    media.fps_num = 30;
    media.fps_den = 1;
    media.duration_ms = duration_ms;
    media.file_size_bytes = 1024000;
    ASSERT_TRUE(db.insertMediaAsset(media).ok());
}

// 1. Pre/post-roll clamping at 0 ms and duration_ms + Live Toggle start/stop clip creation.
TEST(TaggingEngineTest, PrePostRollClampingAndLiveToggle) {
    CodingBoardModel board;
    board.setBoardId("board_test");
    board.setName("Test Board");

    TagButton auto_btn;
    auto_btn.id = "btn_shot";
    auto_btn.group_name = "Attacking";
    auto_btn.category_id = "attacking";
    auto_btn.event_id = "shot";
    auto_btn.label = "Shot";
    auto_btn.hotkey = "Q";
    auto_btn.is_toggle_mode = false;
    auto_btn.pre_roll_ms = 4000;
    auto_btn.post_roll_ms = 6000;
    ASSERT_TRUE(board.addButton(auto_btn).ok());

    TagButton toggle_btn;
    toggle_btn.id = "btn_press";
    toggle_btn.group_name = "Defending";
    toggle_btn.category_id = "defending";
    toggle_btn.event_id = "press";
    toggle_btn.label = "High Press";
    toggle_btn.hotkey = "W";
    toggle_btn.is_toggle_mode = true;
    ASSERT_TRUE(board.addButton(toggle_btn).ok());

    constexpr TimecodeMs kDuration = 60000;

    // Boundary clamp near 0 ms.
    const auto r_start = board.triggerButton("btn_shot", 1200, kDuration);
    ASSERT_TRUE(r_start.ok());
    EXPECT_TRUE(r_start.value().completed);
    EXPECT_FALSE(r_start.value().opened_pending);
    EXPECT_EQ(r_start.value().in_ms, 0);
    EXPECT_EQ(r_start.value().out_ms, 7200);

    // Boundary clamp near duration_ms.
    const auto r_end = board.triggerButton("btn_shot", 58000, kDuration);
    ASSERT_TRUE(r_end.ok());
    EXPECT_TRUE(r_end.value().completed);
    EXPECT_EQ(r_end.value().in_ms, 54000);
    EXPECT_EQ(r_end.value().out_ms, kDuration);

    // Live Toggle normal open/close.
    const auto t_open = board.triggerButton("btn_press", 10000, kDuration);
    ASSERT_TRUE(t_open.ok());
    EXPECT_FALSE(t_open.value().completed);
    EXPECT_TRUE(t_open.value().opened_pending);
    EXPECT_TRUE(board.hasPendingClip("btn_press"));

    const auto t_close = board.triggerButton("btn_press", 14500, kDuration);
    ASSERT_TRUE(t_close.ok());
    EXPECT_TRUE(t_close.value().completed);
    EXPECT_FALSE(t_close.value().opened_pending);
    EXPECT_FALSE(board.hasPendingClip("btn_press"));
    EXPECT_EQ(t_close.value().in_ms, 10000);
    EXPECT_EQ(t_close.value().out_ms, 14500);

    // Live Toggle closed too quickly (< 1000 ms) falls back to minimum 1000 ms duration.
    ASSERT_TRUE(board.triggerButton("btn_press", 20000, kDuration).ok());
    const auto t_quick = board.triggerButton("btn_press", 20200, kDuration);
    ASSERT_TRUE(t_quick.ok());
    EXPECT_TRUE(t_quick.value().completed);
    EXPECT_EQ(t_quick.value().in_ms, 20000);
    EXPECT_EQ(t_quick.value().out_ms, 21000);
}

// 2. HotkeyRouter blocks triggers during wantTextInput / modal / Ctrl+Alt and detects conflicts.
TEST(TaggingEngineTest, HotkeyRouterFocusGuardsAndConflicts) {
    CodingBoardModel board;
    TagButton b1;
    b1.id = "btn_1";
    b1.label = "Shot";
    b1.group_name = "Attacking";
    b1.hotkey = "Q";
    ASSERT_TRUE(board.addButton(b1).ok());

    TagButton b2;
    b2.id = "btn_2";
    b2.label = "Duplicate Shot";
    b2.group_name = "Attacking";
    b2.hotkey = "q"; // Duplicates btn_1
    ASSERT_TRUE(board.addButton(b2).ok());

    TagButton b3;
    b3.id = "btn_3";
    b3.label = "Reserved Conflict";
    b3.group_name = "Transition";
    b3.hotkey = "Space"; // Reserved transport key
    ASSERT_TRUE(board.addButton(b3).ok());

    HotkeyRouter router;

    // Detect both duplicate and reserved-key conflicts.
    const auto conflicts = router.validateBoardBindings(board);
    ASSERT_EQ(conflicts.size(), 2u);
    bool saw_duplicate = false;
    bool saw_reserved = false;
    for (const auto& c : conflicts) {
        if (c.is_reserved_conflict && c.button_id == "btn_3") saw_reserved = true;
        if (!c.is_reserved_conflict && c.button_id == "btn_2") saw_duplicate = true;
    }
    EXPECT_TRUE(saw_duplicate);
    EXPECT_TRUE(saw_reserved);
    EXPECT_TRUE(router.checkBindingConflict(board, "J").has_value());
    EXPECT_TRUE(router.checkBindingConflict(board, "Q", "btn_2").has_value());
    EXPECT_FALSE(router.checkBindingConflict(board, "E").has_value());

    // Normal tagging trigger in Tagging mode.
    HotkeyInput hit_q;
    hit_q.key = "q";
    const auto res_ok = router.routeKey(hit_q, HotkeyContextMode::Tagging, board);
    EXPECT_EQ(res_ok.action, HotkeyActionKind::TriggerTagButton);
    EXPECT_EQ(res_ok.button_id, "btn_1");

    // Blocked when want_text_input == true.
    HotkeyInput text_in = hit_q;
    text_in.want_text_input = true;
    EXPECT_EQ(router.routeKey(text_in, HotkeyContextMode::Tagging, board).action,
              HotkeyActionKind::Blocked);

    // Blocked when modal dialog is open.
    HotkeyInput modal_in = hit_q;
    modal_in.modal_open = true;
    EXPECT_EQ(router.routeKey(modal_in, HotkeyContextMode::Tagging, board).action,
              HotkeyActionKind::Blocked);

    // Blocked when Ctrl/Alt modifier held (except Ctrl+Z/Y/S).
    HotkeyInput ctrl_q = hit_q;
    ctrl_q.ctrl = true;
    EXPECT_EQ(router.routeKey(ctrl_q, HotkeyContextMode::Tagging, board).action,
              HotkeyActionKind::Blocked);

    HotkeyInput ctrl_z;
    ctrl_z.key = "Z";
    ctrl_z.ctrl = true;
    EXPECT_EQ(router.routeKey(ctrl_z, HotkeyContextMode::Tagging, board).action,
              HotkeyActionKind::EditUndo);

    // Reserved Space routes to play/pause even if a button tried to bind it.
    HotkeyInput space_in;
    space_in.key = "Space";
    EXPECT_EQ(router.routeKey(space_in, HotkeyContextMode::Tagging, board).action,
              HotkeyActionKind::TransportPlayPause);

    // SettingsManager override roundtrip.
    SettingsManager sm;
    router.setButtonHotkeyOverride("btn_2", "E");
    router.saveOverridesToSettings(sm);
    HotkeyRouter reloaded_router;
    reloaded_router.loadOverridesFromSettings(sm);
    HotkeyInput hit_e;
    hit_e.key = "E";
    const auto res_e = reloaded_router.routeKey(hit_e, HotkeyContextMode::Tagging, board);
    EXPECT_EQ(res_e.action, HotkeyActionKind::TriggerTagButton);
    EXPECT_EQ(res_e.button_id, "btn_2");
}

// 3. ClipManager Undo/Redo (CmdAddClip -> CmdTrimClip -> CmdSetClipFlag -> undo x3 -> redo x3).
TEST(TaggingEngineTest, ClipManagerUndoRedoMatchesSqlite) {
    TempDirGuard tmp("clip_undo_redo");
    ProjectDatabase db;
    ASSERT_TRUE(db.open(tmp.path()).ok());
    seedTestProjectAndMedia(db, "media_1", 120000);

    CommandStack stack(200);
    ClipManager mgr(db, stack);
    ASSERT_TRUE(mgr.loadFromDatabase("media_1", 120000).ok());

    // Bounds check rejects clips shorter than 250 ms.
    TaggedClip too_short;
    too_short.label = "Too Short";
    too_short.group_name = "Attacking";
    too_short.in_ms = 1000;
    too_short.out_ms = 1100;
    EXPECT_FALSE(mgr.addClip(too_short).ok());

    // Seed a coding board so foreign key button_id -> tag_buttons(id) is valid.
    CodingBoardModel board;
    board.setBoardId("board_undo_test");
    board.setName("Undo Test Board");
    TagButton shot_btn;
    shot_btn.id = "btn_shot";
    shot_btn.group_name = "Attacking";
    shot_btn.category_id = "attacking";
    shot_btn.event_id = "shot";
    shot_btn.label = "Shot On Target";
    shot_btn.hotkey = "Q";
    ASSERT_TRUE(board.addButton(shot_btn).ok());
    ASSERT_TRUE(board.saveToDatabase(db, true).ok());

    // Step 1: CmdAddClip
    TaggedClip c1;
    c1.id = "clip_undo_1";
    c1.board_id = board.boardId();
    c1.button_id = "btn_shot";
    c1.group_name = "Attacking";
    c1.category_id = "attacking";
    c1.event_code = "shot";
    c1.label = "Shot On Target";
    c1.in_ms = 10000;
    c1.out_ms = 18000;
    const auto add_res = mgr.addClip(c1);
    ASSERT_TRUE(add_res.ok());

    // Step 2: CmdTrimClip
    ASSERT_TRUE(mgr.trimClip("clip_undo_1", 11000, 17500).ok());

    // Step 3: CmdSetClipFlag
    ASSERT_TRUE(mgr.setClipFlag("clip_undo_1", SentimentFlag::Positive).ok());

    auto db_rows = db.queryClipsByTime("media_1");
    ASSERT_TRUE(db_rows.ok());
    ASSERT_EQ(db_rows.value().size(), 1u);
    {
        const TaggedClip from_db = TaggedClip::fromRow(db_rows.value()[0]);
        EXPECT_EQ(from_db.in_ms, 11000);
        EXPECT_EQ(from_db.out_ms, 17500);
        EXPECT_EQ(from_db.sentiment_flag, SentimentFlag::Positive);
    }

    // Undo x3
    ASSERT_TRUE(stack.undo()); // Undo SetFlag -> Neutral
    db_rows = db.queryClipsByTime("media_1");
    ASSERT_TRUE(db_rows.ok());
    ASSERT_EQ(db_rows.value().size(), 1u);
    EXPECT_EQ(TaggedClip::fromRow(db_rows.value()[0]).sentiment_flag, SentimentFlag::Neutral);

    ASSERT_TRUE(stack.undo()); // Undo Trim -> [10000, 18000]
    db_rows = db.queryClipsByTime("media_1");
    ASSERT_TRUE(db_rows.ok());
    ASSERT_EQ(db_rows.value().size(), 1u);
    EXPECT_EQ(db_rows.value()[0].start_ms, 10000);
    EXPECT_EQ(db_rows.value()[0].end_ms, 18000);

    ASSERT_TRUE(stack.undo()); // Undo Add -> 0 rows
    db_rows = db.queryClipsByTime("media_1");
    ASSERT_TRUE(db_rows.ok());
    EXPECT_TRUE(db_rows.value().empty());
    EXPECT_TRUE(mgr.clips().empty());

    // Redo x3
    ASSERT_TRUE(stack.redo()); // Redo Add
    ASSERT_TRUE(stack.redo()); // Redo Trim
    ASSERT_TRUE(stack.redo()); // Redo SetFlag

    db_rows = db.queryClipsByTime("media_1");
    ASSERT_TRUE(db_rows.ok());
    ASSERT_EQ(db_rows.value().size(), 1u);
    const TaggedClip restored = TaggedClip::fromRow(db_rows.value()[0]);
    EXPECT_EQ(restored.in_ms, 11000);
    EXPECT_EQ(restored.out_ms, 17500);
    EXPECT_EQ(restored.sentiment_flag, SentimentFlag::Positive);

    const ClipSummaryStats stats = mgr.computeSummaryStats();
    EXPECT_EQ(stats.total_clips, 1u);
    EXPECT_EQ(stats.count_by_group.at("Attacking"), 1u);
    EXPECT_EQ(stats.count_by_button.at("btn_shot"), 1u);
    EXPECT_EQ(stats.count_by_sentiment.at(SentimentFlag::Positive), 1u);

    db.close();
}

// 4. ClipSorterFilter multi-filter (sentiment + multi-tag + keyword) and phase_sort_order.
TEST(TaggingEngineTest, SorterFilterAndPhaseOrder) {
    const std::vector<std::string> phase_order = {
        "Attacking", "Transition", "Defending", "Set Pieces", "Individual"
    };

    TaggedClip c_def;
    c_def.id = "c1";
    c_def.group_name = "Defending";
    c_def.label = "Low Block";
    c_def.notes = "Compact back four";
    c_def.in_ms = 5000;
    c_def.out_ms = 12000;
    c_def.sentiment_flag = SentimentFlag::Positive;
    c_def.custom_tags = {"compact", "half1"};

    TaggedClip c_att;
    c_att.id = "c2";
    c_att.group_name = "Attacking";
    c_att.label = "Cutback Chance";
    c_att.notes = "Right half-space run";
    c_att.in_ms = 30000;
    c_att.out_ms = 38000;
    c_att.sentiment_flag = SentimentFlag::Positive;
    c_att.custom_tags = {"half-space", "half1"};

    TaggedClip c_tr;
    c_tr.id = "c3";
    c_tr.group_name = "Transition";
    c_tr.label = "Counter Loss";
    c_tr.notes = "Missed recovery run";
    c_tr.in_ms = 15000;
    c_tr.out_ms = 22000;
    c_tr.sentiment_flag = SentimentFlag::Negative;
    c_tr.custom_tags = {"half-space", "half2"};

    const std::vector<TaggedClip> all_clips = {c_def, c_att, c_tr};

    // Sort by phase_sort_order: Attacking -> Transition -> Defending.
    ClipFilterCriteria empty_filter;
    const auto by_phase = ClipSorterFilter::filterAndSort(
        all_clips,
        empty_filter,
        ClipSortRule::ByPhaseOrder,
        phase_order
    );
    ASSERT_EQ(by_phase.size(), 3u);
    EXPECT_EQ(by_phase[0].id, "c2"); // Attacking
    EXPECT_EQ(by_phase[1].id, "c3"); // Transition
    EXPECT_EQ(by_phase[2].id, "c1"); // Defending

    // Composable filter: Positive + tags("half-space", "half1") AND + keyword("HALF-SPACE").
    ClipFilterCriteria combo;
    combo.sentiment = SentimentFilter::Positive;
    combo.custom_tags = {"half-space", "half1"};
    combo.tag_match_mode = TagMatchMode::AllTagsAnd;
    combo.search_query = "HALF-SPACE";
    const auto filtered = ClipSorterFilter::filterAndSort(
        all_clips,
        combo,
        ClipSortRule::Chronological,
        phase_order
    );
    ASSERT_EQ(filtered.size(), 1u);
    EXPECT_EQ(filtered[0].id, "c2");

    // Grouped view preserves phase_sort_order.
    const auto grouped = ClipSorterFilter::groupClips(
        all_clips,
        empty_filter,
        ClipSortRule::Chronological,
        phase_order
    );
    ASSERT_EQ(grouped.size(), 3u);
    EXPECT_EQ(grouped[0].group_name, "Attacking");
    EXPECT_EQ(grouped[1].group_name, "Transition");
    EXPECT_EQ(grouped[2].group_name, "Defending");
}

// 5. buildEditorSequenceFromSelected writes contiguous timeline_strips in selected order.
TEST(TaggingEngineTest, BuildEditorSequenceFromSelectedContiguousStrips) {
    TempDirGuard tmp("seq_export");
    ProjectDatabase db;
    ASSERT_TRUE(db.open(tmp.path()).ok());
    seedTestProjectAndMedia(db, "media_seq", 180000);

    CommandStack stack;
    ClipManager mgr(db, stack);
    ASSERT_TRUE(mgr.loadFromDatabase("media_seq", 180000).ok());

    TaggedClip a;
    a.id = "clip_a";
    a.group_name = "Attacking";
    a.label = "Clip A";
    a.in_ms = 10000;
    a.out_ms = 15000; // 5000 ms
    ASSERT_TRUE(mgr.addClip(a).ok());

    TaggedClip b;
    b.id = "clip_b";
    b.group_name = "Transition";
    b.label = "Clip B";
    b.in_ms = 40000;
    b.out_ms = 47000; // 7000 ms
    ASSERT_TRUE(mgr.addClip(b).ok());

    TaggedClip c;
    c.id = "clip_c";
    c.group_name = "Defending";
    c.label = "Clip C";
    c.in_ms = 90000;
    c.out_ms = 93500; // 3500 ms
    ASSERT_TRUE(mgr.addClip(c).ok());

    // Select in custom non-chronological order: C -> A -> B.
    mgr.setSelectedClipIds({"clip_c", "clip_a", "clip_b"});
    const auto seq_res = mgr.buildEditorSequenceFromSelected("Halftime Review");
    ASSERT_TRUE(seq_res.ok());

    const auto strips_res = db.queryTimelineStrips(seq_res.value());
    ASSERT_TRUE(strips_res.ok());
    const auto& strips = strips_res.value();
    ASSERT_EQ(strips.size(), 3u);

    EXPECT_EQ(strips[0].strip_type, "video_clip");
    EXPECT_EQ(strips[0].tagged_clip_id, "clip_c");
    EXPECT_EQ(strips[0].source_in_ms, 90000);
    EXPECT_EQ(strips[0].source_out_ms, 93500);
    EXPECT_EQ(strips[0].timeline_start_ms, 0);
    EXPECT_EQ(strips[0].timeline_duration_ms, 3500);

    EXPECT_EQ(strips[1].tagged_clip_id, "clip_a");
    EXPECT_EQ(strips[1].source_in_ms, 10000);
    EXPECT_EQ(strips[1].source_out_ms, 15000);
    EXPECT_EQ(strips[1].timeline_start_ms, 3500);
    EXPECT_EQ(strips[1].timeline_duration_ms, 5000);

    EXPECT_EQ(strips[2].tagged_clip_id, "clip_b");
    EXPECT_EQ(strips[2].source_in_ms, 40000);
    EXPECT_EQ(strips[2].source_out_ms, 47000);
    EXPECT_EQ(strips[2].timeline_start_ms, 8500);
    EXPECT_EQ(strips[2].timeline_duration_ms, 7000);

    // ProjectSession::openExistingProject detects MediaMissing when video file is absent.
    db.close();
    ProjectDatabase reopen_db;
    const auto open_res = ProjectSession::openExistingProject(reopen_db, tmp.path());
    ASSERT_TRUE(open_res.ok());
    EXPECT_EQ(open_res.value().media_status, ProjectMediaStatus::MediaMissing);
    EXPECT_EQ(open_res.value().clips.size(), 3u);
    reopen_db.close();
}

// 6. Missing-media relink recovery + single undoable CmdImportClips batch.
TEST(TaggingEngineTest, MissingMediaRelinkAndBatchXmlImport) {
    TempDirGuard tmp("relink_and_import");
    ProjectDatabase db;
    ASSERT_TRUE(db.open(tmp.path()).ok());
    seedTestProjectAndMedia(db, "media_relink", 120000);

    CommandStack stack;
    ClipManager mgr(db, stack);
    ASSERT_TRUE(mgr.loadFromDatabase("media_relink", 120000).ok());

    // Batch import 2 clips in a single undoable command.
    TaggedClip imp1;
    imp1.label = "Imported Shot";
    imp1.group_name = "Attacking";
    imp1.in_ms = 2000;
    imp1.out_ms = 9000;

    TaggedClip imp2;
    imp2.label = "Imported Press";
    imp2.group_name = "Defending";
    imp2.in_ms = 25000;
    imp2.out_ms = 32000;

    const auto batch_res = mgr.importClipsBatch({imp1, imp2});
    ASSERT_TRUE(batch_res.ok());
    EXPECT_EQ(batch_res.value(), 2u);
    EXPECT_EQ(mgr.clips().size(), 2u);

    // Single undo removes both imported clips; single redo restores both.
    ASSERT_TRUE(stack.undo());
    EXPECT_TRUE(mgr.clips().empty());
    ASSERT_TRUE(stack.redo());
    EXPECT_EQ(mgr.clips().size(), 2u);

    db.close();

    // Open project while media is missing -> MediaMissing.
    ProjectDatabase reopen_db;
    const auto miss_res = ProjectSession::openExistingProject(reopen_db, tmp.path());
    ASSERT_TRUE(miss_res.ok());
    EXPECT_EQ(miss_res.value().media_status, ProjectMediaStatus::MediaMissing);
    EXPECT_EQ(miss_res.value().clips.size(), 2u);

    // Relink to a moved video file on disk.
    const std::filesystem::path moved_video = tmp.path() / L"moved_match.mp4";
    {
        std::ofstream ofs(moved_video, std::ios::binary);
        ofs << "dummy-video-bytes";
    }
    const auto rl_res = ProjectSession::relinkMediaAsset(
        reopen_db,
        tmp.path(),
        "media_relink",
        moved_video
    );
    ASSERT_TRUE(rl_res.ok());
    reopen_db.close();

    // Reopen again -> MediaStatus is now Ready and all clips intact.
    ProjectDatabase ready_db;
    const auto ready_res = ProjectSession::openExistingProject(ready_db, tmp.path());
    ASSERT_TRUE(ready_res.ok());
    EXPECT_EQ(ready_res.value().media_status, ProjectMediaStatus::Ready);
    EXPECT_EQ(ready_res.value().clips.size(), 2u);
    ready_db.close();
}

// 7. Invalid / malformed / empty XML rejection never crashes or corrupts existing clips.
TEST(TaggingEngineTest, InvalidMalformedXmlRejectedGracefully) {
    TempDirGuard tmp("bad_xml");

    const std::filesystem::path empty_xml = tmp.path() / L"empty.xml";
    {
        std::ofstream ofs(empty_xml, std::ios::binary);
    }
    const auto r_empty = XmlInterchange::importSportscodeXml(empty_xml);
    EXPECT_TRUE(!r_empty.ok() || r_empty.value().empty());

    const std::filesystem::path garbage_xml = tmp.path() / L"corrupt.xml";
    {
        std::ofstream ofs(garbage_xml, std::ios::binary);
        ofs << "<file><ALL_INSTANCES><instance><start>NOT_A_NUMBER</start><unclosed>";
    }
    const auto r_garbage = XmlInterchange::importSportscodeXml(garbage_xml);
    EXPECT_TRUE(!r_garbage.ok() || r_garbage.value().empty());

    const auto r_missing = XmlInterchange::importSportscodeXml(tmp.path() / L"does_not_exist.xml");
    EXPECT_FALSE(r_missing.ok());
}

} // namespace
} // namespace replaylark
