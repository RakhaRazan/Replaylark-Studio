#include "board2d/BoardAnimator.hpp"
#include "board2d/BoardDocument.hpp"
#include "board2d/BoardExporter.hpp"
#include "core/CommandStack.hpp"
#include "data/ProjectDatabase.hpp"
#include "data/ProjectMigrator.hpp"
#include "timeline/SequenceModel.hpp"
#include "timeline/TimelineOperations.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <filesystem>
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

} // namespace
} // namespace replaylark::board2d
