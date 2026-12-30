#include "board2d/BoardAnimator.hpp"
#include "board2d/BoardDocument.hpp"
#include "board2d/BoardExporter.hpp"
#include "core/CommandStack.hpp"
#include "data/ProjectDatabase.hpp"
#include "data/ProjectMigrator.hpp"
#include "report/PdfReportWriter.hpp"
#include "report/ReportDataAggregator.hpp"
#include "timeline/SequenceModel.hpp"
#include "timeline/TimelineOperations.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

namespace replaylark::board2d {
namespace {

TEST(Board2DTest, FormationPresetPlacementStaysWithinPitchBounds) {
    BoardDocument doc = BoardDocument::createDefault("b_bounds", "Bounds Check");
    const std::vector<std::string> presets = {"4-3-3", "4-2-3-1", "3-5-2", "4-4-2", "1-2-1 Futsal"};

    for (const auto& preset : presets) {
        doc.applyFormationPreset(TeamSide::Home, preset, 0);
        doc.applyFormationPreset(TeamSide::Away, preset, 0);

        ASSERT_FALSE(doc.keyframes.empty());
        const auto& players = doc.keyframes[0].players;
        EXPECT_GE(players.size(), 10u);

        for (const auto& p : players) {
            EXPECT_GE(p.x_m, 0.0f) << "Preset " << preset << " token " << p.id;
            EXPECT_LE(p.x_m, 105.0f) << "Preset " << preset << " token " << p.id;
            EXPECT_GE(p.y_m, 0.0f) << "Preset " << preset << " token " << p.id;
            EXPECT_LE(p.y_m, 68.0f) << "Preset " << preset << " token " << p.id;
        }
    }
}

TEST(Board2DTest, LinearAndQuadraticBezierInterpolationExactPositions) {
    BoardDocument doc;
    doc.id = "b_interp";
    doc.keyframes.clear();

    BoardKeyframe kf0;
    kf0.duration_ms = 2000;
    kf0.easing = telestration::EasingType::Linear;
    kf0.ball.x_m = 20.0f;
    kf0.ball.y_m = 30.0f;

    BoardPlayerToken p0;
    p0.id = "h9";
    p0.team = TeamSide::Home;
    p0.num = "9";
    p0.x_m = 10.0f;
    p0.y_m = 20.0f;
    kf0.players.push_back(p0);

    BoardKeyframe kf1;
    kf1.duration_ms = 2000;
    kf1.easing = telestration::EasingType::Linear;
    // Linear ball from (20, 30) -> (60, 50)
    kf1.ball.x_m = 60.0f;
    kf1.ball.y_m = 50.0f;

    // Quadratic Bezier player from (10, 20) -> (50, 20) with control point (30, 60)
    // At t = 0.5: B(0.5) = 0.25*(10,20) + 0.5*(30,60) + 0.25*(50,20) = (30, 40)
    BoardPlayerToken p1 = p0;
    p1.x_m = 50.0f;
    p1.y_m = 20.0f;
    p1.curve_ctrl = Vec2{30.0f, 60.0f};
    kf1.players.push_back(p1);

    doc.keyframes.push_back(kf0);
    doc.keyframes.push_back(kf1);

    const BoardFrameState st_start = BoardAnimator::evaluateAt(doc, 0);
    EXPECT_NEAR(st_start.ball.x_m, 20.0f, 1e-4f);
    EXPECT_NEAR(st_start.ball.y_m, 30.0f, 1e-4f);
    ASSERT_EQ(st_start.players.size(), 1u);
    EXPECT_NEAR(st_start.players[0].x_m, 10.0f, 1e-4f);
    EXPECT_NEAR(st_start.players[0].y_m, 20.0f, 1e-4f);

    const BoardFrameState st_mid = BoardAnimator::evaluateAt(doc, 1000);
    EXPECT_NEAR(st_mid.ball.x_m, 40.0f, 1e-4f);
    EXPECT_NEAR(st_mid.ball.y_m, 40.0f, 1e-4f);
    ASSERT_EQ(st_mid.players.size(), 1u);
    EXPECT_NEAR(st_mid.players[0].x_m, 30.0f, 1e-4f);
    EXPECT_NEAR(st_mid.players[0].y_m, 40.0f, 1e-4f);

    const BoardFrameState st_end = BoardAnimator::evaluateAt(doc, 2000);
    EXPECT_NEAR(st_end.ball.x_m, 60.0f, 1e-4f);
    EXPECT_NEAR(st_end.ball.y_m, 50.0f, 1e-4f);
    ASSERT_EQ(st_end.players.size(), 1u);
    EXPECT_NEAR(st_end.players[0].x_m, 50.0f, 1e-4f);
    EXPECT_NEAR(st_end.players[0].y_m, 20.0f, 1e-4f);
}

TEST(Board2DTest, SqliteWalRoundTripPreservesDocumentState) {
    const std::filesystem::path tmp_dir =
        std::filesystem::temp_directory_path() / L"replaylark_test_board2d_wal";
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
    std::filesystem::create_directories(tmp_dir, ec);

    ProjectDatabase db;
    ASSERT_TRUE(db.open(tmp_dir).ok());
    ASSERT_TRUE(ProjectMigrator::migrate(db.connection()).ok());

    BoardDocument doc = BoardDocument::createDefault("doc_press_trap", "High Press Trap");
    doc.pitch_mode = PitchMode::HalfPitch;
    doc.orientation = PitchOrientation::Vertical;
    doc.home_color_hex = "#1D4ED8";
    doc.away_color_hex = "#F59E0B";
    doc.keyframes[0].caption = "Trigger press on touchline pass";

    BoardAnnotation arrow;
    arrow.id = "ann_pass_1";
    arrow.type = BoardAnnotationType::ArrowPath;
    arrow.points_m = {{20.0f, 34.0f}, {38.0f, 18.0f}};
    arrow.curve_ctrl = Vec2{30.0f, 22.0f};
    arrow.color_hex = "#FFD166";
    arrow.dashed = true;
    doc.keyframes[0].annotations.push_back(arrow);

    (void)doc.addKeyframe(3000);
    doc.keyframes[1].caption = "Winger cuts inside into half-space";

    ASSERT_TRUE(doc.saveToDatabase(db).ok());

    const auto loaded_res = BoardDocument::loadFromDatabase(db, "doc_press_trap");
    ASSERT_TRUE(loaded_res.ok());
    ASSERT_TRUE(loaded_res.value().has_value());

    const BoardDocument& loaded = *loaded_res.value();
    EXPECT_EQ(loaded.id, "doc_press_trap");
    EXPECT_EQ(loaded.name, "High Press Trap");
    EXPECT_EQ(loaded.pitch_mode, PitchMode::HalfPitch);
    EXPECT_EQ(loaded.orientation, PitchOrientation::Vertical);
    EXPECT_EQ(loaded.home_color_hex, "#1D4ED8");
    EXPECT_EQ(loaded.away_color_hex, "#F59E0B");
    ASSERT_EQ(loaded.keyframes.size(), 2u);
    EXPECT_EQ(loaded.keyframes[0].caption, "Trigger press on touchline pass");
    EXPECT_EQ(loaded.keyframes[1].caption, "Winger cuts inside into half-space");
    EXPECT_EQ(loaded.keyframes[0].players.size(), doc.keyframes[0].players.size());
    ASSERT_EQ(loaded.keyframes[0].annotations.size(), 1u);
    EXPECT_EQ(loaded.keyframes[0].annotations[0].type, BoardAnnotationType::ArrowPath);
    EXPECT_TRUE(loaded.keyframes[0].annotations[0].dashed);
    EXPECT_TRUE(loaded.keyframes[0].annotations[0].curve_ctrl.has_value());

    db.close();
    std::filesystem::remove_all(tmp_dir, ec);
}

TEST(Board2DTest, RenderFrameToRgbaProducesValidNonBlank1280x720Buffer) {
    BoardDocument doc = BoardDocument::createDefault("doc_rgba", "RGBA Render");
    doc.keyframes[0].caption = "4-3-3 vs 4-4-2";

    std::vector<uint8_t> rgba;
    const auto res = BoardExporter::renderFrameToRgba(doc, 0, 1280, 720, rgba, true);
    ASSERT_TRUE(res.ok());
    ASSERT_EQ(rgba.size(), static_cast<size_t>(1280 * 720 * 4));

    int green_pitch_pixels = 0;
    int non_black_pixels = 0;
    for (size_t i = 0; i < rgba.size(); i += 4) {
        const uint8_t r = rgba[i + 0];
        const uint8_t g = rgba[i + 1];
        const uint8_t b = rgba[i + 2];
        const uint8_t a = rgba[i + 3];
        if (a == 255 && (r > 25 || g > 25 || b > 25)) {
            ++non_black_pixels;
        }
        if (g > r + 20 && g > b + 20) {
            ++green_pitch_pixels;
        }
    }

    EXPECT_GT(non_black_pixels, 200000);
    EXPECT_GT(green_pitch_pixels, 150000);
}

TEST(Board2DTest, InsertBoard2dStripUpdatesDurationAndRollsBackOnUndo) {
    BoardDocument doc = BoardDocument::createDefault("doc_tl", "Set Piece");
    doc.keyframes[0].duration_ms = 2500;
    (void)doc.addKeyframe(3500);
    ASSERT_EQ(doc.totalDurationMs(), 6000);

    timeline::SequenceModel seq;
    CommandStack stack;
    timeline::TimelineOperations ops(seq, stack, nullptr);

    EXPECT_EQ(seq.totalDurationMs(), 0);

    const auto ins_res = BoardExporter::insertIntoTimeline(doc, seq, ops, 0);
    ASSERT_TRUE(ins_res.ok());
    EXPECT_EQ(seq.totalDurationMs(), 6000);
    ASSERT_EQ(seq.strips().size(), 1u);
    EXPECT_EQ(seq.strips()[0].type, timeline::StripType::Board2d);
    EXPECT_EQ(seq.strips()[0].track_index, timeline::kTrackVideo);
    EXPECT_EQ(seq.strips()[0].board2d_id, "doc_tl");

    ASSERT_TRUE(stack.canUndo());
    ASSERT_TRUE(stack.undo());
    EXPECT_EQ(seq.strips().size(), 0u);
    EXPECT_EQ(seq.totalDurationMs(), 0);

    ASSERT_TRUE(stack.canRedo());
    ASSERT_TRUE(stack.redo());
    EXPECT_EQ(seq.strips().size(), 1u);
    EXPECT_EQ(seq.totalDurationMs(), 6000);
}

TEST(Board2DTest, DocumentListCrudUniqueIdsClampingAndDbRoundTrip) {
    const std::filesystem::path tmp_dir =
        std::filesystem::temp_directory_path() / L"replaylark_test_board2d_crud";
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
    std::filesystem::create_directories(tmp_dir, ec);

    ProjectDatabase db;
    ASSERT_TRUE(db.open(tmp_dir).ok());
    ASSERT_TRUE(ProjectMigrator::migrate(db.connection()).ok());

    std::vector<BoardDocument> docs;
    size_t active_doc_idx = 5;
    size_t active_step_idx = 9;

    // Empty list auto-recovers with 1 valid default document and clamped indices.
    BoardDocument::ensureValidDocumentList(docs, active_doc_idx, active_step_idx);
    ASSERT_EQ(docs.size(), 1u);
    EXPECT_EQ(active_doc_idx, 0u);
    EXPECT_EQ(active_step_idx, 0u);
    ASSERT_TRUE(docs[0].saveToDatabase(db).ok());

    // Attempting delete when size == 1 is safely rejected.
    {
        const auto del_single = BoardDocument::deleteFromList(docs, 0, &db);
        EXPECT_FALSE(del_single.mutated);
        EXPECT_EQ(del_single.active_index, 0u);
        ASSERT_EQ(docs.size(), 1u);
    }

    // Record an undoable mutation via commitMutationById BEFORE vector reallocations.
    CommandStack stack;
    {
        BoardDocument before = docs[0];
        BoardDocument after = docs[0];
        after.keyframes[0].caption = "Before Realloc Caption";
        BoardDocument::commitMutationById(
            docs, docs[0].id, stack, &db, "Set Caption", std::move(before), std::move(after)
        );
        EXPECT_EQ(docs[0].keyframes[0].caption, "Before Realloc Caption");
    }

    // Repeated CreateNew -> Duplicate -> Rename -> Select -> Delete
    const auto r_new1 = BoardDocument::createNewInList(docs, &db, "Tactical Play");
    EXPECT_TRUE(r_new1.mutated);
    EXPECT_TRUE(r_new1.db_error.empty());
    EXPECT_EQ(r_new1.active_index, 1u);
    ASSERT_EQ(docs.size(), 2u);
    EXPECT_NE(docs[0].id, docs[1].id);
    EXPECT_GE(docs[1].keyframes.size(), 1u);
    EXPECT_GE(docs[1].keyframes[0].players.size(), 10u);

    // Add a 2nd step to doc 1, then duplicate it.
    (void)docs[1].addKeyframe(2500);
    docs[1].name = "Corner Press";
    ASSERT_TRUE(docs[1].saveToDatabase(db).ok());

    const auto r_dup = BoardDocument::duplicateInList(docs, 1, &db, " (Copy)");
    EXPECT_TRUE(r_dup.mutated);
    EXPECT_TRUE(r_dup.db_error.empty());
    EXPECT_EQ(r_dup.active_index, 2u);
    ASSERT_EQ(docs.size(), 3u);
    EXPECT_EQ(docs[2].name, "Corner Press (Copy)");
    EXPECT_EQ(docs[2].keyframes.size(), 2u);
    EXPECT_NE(docs[2].id, docs[0].id);
    EXPECT_NE(docs[2].id, docs[1].id);

    // Force further reallocations, then verify CommandStack undo/redo still safely
    // finds docs[0] by ID without dangling references.
    for (int i = 0; i < 6; ++i) {
        const auto r = BoardDocument::createNewInList(docs, &db, "Tactical Play");
        EXPECT_TRUE(r.mutated);
        EXPECT_TRUE(r.db_error.empty());
    }
    ASSERT_TRUE(stack.canUndo());
    ASSERT_TRUE(stack.undo());
    EXPECT_EQ(docs[0].keyframes[0].caption, "");
    ASSERT_TRUE(stack.canRedo());
    ASSERT_TRUE(stack.redo());
    EXPECT_EQ(docs[0].keyframes[0].caption, "Before Realloc Caption");

    // Delete index 0 (first board), then create a new board and confirm zero ID collision.
    const std::string deleted_first_id = docs[0].id;
    const auto r_del0 = BoardDocument::deleteFromList(docs, 0, &db);
    EXPECT_TRUE(r_del0.mutated);
    EXPECT_TRUE(r_del0.db_error.empty());
    EXPECT_EQ(r_del0.active_index, 0u);
    const auto check_deleted0 = db.loadBoard2dDocument(deleted_first_id);
    ASSERT_TRUE(check_deleted0.ok());
    EXPECT_FALSE(check_deleted0.value().has_value());

    // Undo after doc 0 was deleted must be a safe no-op (no crash).
    ASSERT_TRUE(stack.undo());

    // Delete last index and verify active_index clamps to new last element.
    const size_t last_before = docs.size() - 1;
    const std::string deleted_last_id = docs[last_before].id;
    const auto r_del_last = BoardDocument::deleteFromList(docs, last_before, &db);
    EXPECT_TRUE(r_del_last.mutated);
    EXPECT_TRUE(r_del_last.db_error.empty());
    EXPECT_EQ(r_del_last.active_index, docs.size() - 1);
    const auto check_deleted_last = db.loadBoard2dDocument(deleted_last_id);
    ASSERT_TRUE(check_deleted_last.ok());
    EXPECT_FALSE(check_deleted_last.value().has_value());

    // Verify all remaining IDs are strictly unique and persisted in DB.
    std::set<std::string> seen_ids;
    for (const auto& d : docs) {
        EXPECT_TRUE(seen_ids.insert(d.id).second) << "Duplicate doc ID detected: " << d.id;
    }
    const auto db_list = BoardDocument::listFromDatabase(db);
    ASSERT_TRUE(db_list.ok());
    EXPECT_EQ(db_list.value().size(), docs.size());

    // Deleting down to 1 leaves exactly 1 valid board and refuses further deletes.
    while (docs.size() > 1) {
        const auto r = BoardDocument::deleteFromList(docs, docs.size() - 1, &db);
        EXPECT_TRUE(r.mutated);
        EXPECT_LT(r.active_index, docs.size());
    }
    const auto r_refused = BoardDocument::deleteFromList(docs, 0, &db);
    EXPECT_FALSE(r_refused.mutated);
    EXPECT_EQ(docs.size(), 1u);

    db.close();
    std::filesystem::remove_all(tmp_dir, ec);
}

TEST(ReportEngineTest, DataAggregatorMathAndMultiPagePdfGeneration) {
    const std::filesystem::path tmp_dir =
        std::filesystem::temp_directory_path() / L"replaylark_test_pdf_report";
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
    std::filesystem::create_directories(tmp_dir, ec);

    ProjectDatabase db;
    ASSERT_TRUE(db.open(tmp_dir).ok());
    ASSERT_TRUE(ProjectMigrator::migrate(db.connection()).ok());
    ASSERT_TRUE(db.createProject("proj_rep_1", "Champions Quarter-Final").ok());
    ASSERT_TRUE(db.updateProjectMeta("home_team", "FC Indigo").ok());
    ASSERT_TRUE(db.updateProjectMeta("away_team", "Real Paper").ok());
    ASSERT_TRUE(db.updateProjectMeta("match_date", "2026-05-14").ok());

    MediaAssetRow media;
    media.id = "m_rep_1";
    media.display_name = "match.mp4";
    media.relative_path = "./match.mp4";
    media.container_format = "mp4";
    media.video_codec = "h264";
    media.width = 1280;
    media.height = 720;
    media.duration_ms = 5400000;
    media.file_size_bytes = 1024;
    ASSERT_TRUE(db.insertMediaAsset(media).ok());

    auto makeClip = [&](const std::string& id, const std::string& cat, const std::string& code,
                        const std::string& label, int64_t s, int64_t e, SentimentFlag flag,
                        const std::string& notes) {
        TaggedClip c;
        c.id = id;
        c.media_id = media.id;
        c.category_id = cat;
        c.group_name = cat;
        c.event_code = code;
        c.label = label;
        c.in_ms = s;
        c.out_ms = e;
        c.sentiment_flag = flag;
        c.notes = notes;
        return c.toRow();
    };

    ASSERT_TRUE(db.insertClip(makeClip("c1", "Attacking", "shot", "Shot on Target", 10000, 18000,
                                       SentimentFlag::Positive, "Great cutback from right half-space.")).ok());
    ASSERT_TRUE(db.insertClip(makeClip("c2", "Attacking", "buildup", "Line-Breaking Pass", 35000, 44000,
                                       SentimentFlag::Positive, "Central progression past first pressing line.")).ok());
    ASSERT_TRUE(db.insertClip(makeClip("c3", "Defending", "turnover", "High Turnover", 70000, 79000,
                                       SentimentFlag::Negative, "Late compact shift left central lane open.")).ok());
    ASSERT_TRUE(db.insertClip(makeClip("c4", "Set Piece", "corner", "Corner Routine", 120000, 130000,
                                       SentimentFlag::Neutral, "Near-post flick-on to back-post runner.")).ok());

    BoardDocument bdoc = BoardDocument::createDefault("b_rep_1", "Corner Set Piece");
    bdoc.keyframes[0].caption = "Block zonal markers and attack near post.";
    ASSERT_TRUE(bdoc.saveToDatabase(db).ok());

    // 1. Verify ReportDataAggregator math
    const auto agg_res = report::ReportDataAggregator::aggregateFromDatabase(db);
    ASSERT_TRUE(agg_res.ok());
    report::ReportDataModel model = agg_res.value();

    EXPECT_EQ(model.match.title, "Champions Quarter-Final");
    EXPECT_EQ(model.match.home_team, "FC Indigo");
    EXPECT_EQ(model.match.away_team, "Real Paper");
    EXPECT_EQ(model.match.match_date, "2026-05-14");
    EXPECT_EQ(model.match.total_clips, 4u);
    EXPECT_EQ(model.match.total_duration_ms, 8000 + 9000 + 9000 + 10000);
    EXPECT_EQ(model.positive_count, 2u);
    EXPECT_EQ(model.negative_count, 1u);
    EXPECT_EQ(model.neutral_count, 1u);
    EXPECT_EQ(model.set_piece_count, 1u);
    EXPECT_EQ(model.phase_counts["Attacking"], 2u);
    EXPECT_EQ(model.phase_counts["Defending"], 1u);
    EXPECT_EQ(model.phase_counts["Set Piece"], 1u);
    EXPECT_GE(model.items.size(), 5u);

    // Attach optional QR URLs to first two items
    model.items[0].optional_qr_url = "https://youtu.be/dQw4w9WgXcQ?t=10";
    model.items[1].optional_qr_url = "https://drive.google.com/file/d/example/view";

    auto verifyPdfHeaderAndSize = [](const std::filesystem::path& p) {
        ASSERT_TRUE(std::filesystem::exists(p));
        const auto sz = std::filesystem::file_size(p);
        EXPECT_GT(sz, 8192u);
        std::ifstream ifs(p, std::ios::binary);
        ASSERT_TRUE(ifs.is_open());
        char magic[5] = {};
        ifs.read(magic, 5);
        EXPECT_EQ(std::string(magic, 5), "%PDF-");
    };

    // 2. Generate Minimalist_Light PDF in English ("en", TwoPerPage)
    report::PdfReportConfig cfg_light;
    cfg_light.report_id = "rep_light_en";
    cfg_light.output_language = "en";
    cfg_light.template_id = "minimalist_light";
    cfg_light.layout = report::StoryboardLayout::TwoPerPage;
    cfg_light.include_summary_charts = true;
    cfg_light.include_qr = true;
    cfg_light.assets_dir = std::filesystem::path(L"assets");
    cfg_light.locales_dir = std::filesystem::path(L"assets/locales");
    cfg_light.project_dir = tmp_dir;

    const std::filesystem::path light_pdf = tmp_dir / L"report_light_en.pdf";
    const auto light_res = report::PdfReportWriter::generatePdf(model, cfg_light, light_pdf, &db);
    ASSERT_TRUE(light_res.ok()) << light_res.error().message;
    EXPECT_GE(light_res.value().page_count, 4);
    verifyPdfHeaderAndSize(light_pdf);

    // 3. Generate Dark_Brief PDF in Indonesian ("id", FourPerPage)
    report::PdfReportConfig cfg_dark = cfg_light;
    cfg_dark.report_id = "rep_dark_id";
    cfg_dark.output_language = "id";
    cfg_dark.template_id = "dark_brief";
    cfg_dark.layout = report::StoryboardLayout::FourPerPage;

    const std::filesystem::path dark_pdf = tmp_dir / L"report_dark_id.pdf";
    const auto dark_res = report::PdfReportWriter::generatePdf(model, cfg_dark, dark_pdf, &db);
    ASSERT_TRUE(dark_res.ok()) << dark_res.error().message;
    EXPECT_GE(dark_res.value().page_count, 3);
    verifyPdfHeaderAndSize(dark_pdf);

    // Verify SQLite pdf_reports persistence
    const auto saved_reports = db.listPdfReports();
    ASSERT_TRUE(saved_reports.ok());
    EXPECT_EQ(saved_reports.value().size(), 2u);

    db.close();
    std::filesystem::remove_all(tmp_dir, ec);
}

} // namespace
} // namespace replaylark::board2d
