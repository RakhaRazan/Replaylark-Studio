#include "data/ProjectDatabase.hpp"
#include "telestration/SceneGraph.hpp"
#include "telestration/objects/MagnifierObject.hpp"
#include "telestration/objects/PlayerRingObject.hpp"
#include "telestration/objects/SpotlightObject.hpp"
#include "timeline/SequenceModel.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <filesystem>

using namespace replaylark;
using namespace replaylark::telestration;
using namespace replaylark::timeline;

namespace {

std::filesystem::path makeTempProjectDir(const std::string& suffix) {
    const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto dir = std::filesystem::temp_directory_path() /
                     ("replaylark_v2_visuals_" + suffix + "_" + std::to_string(ticks));
    std::filesystem::create_directories(dir);
    return dir;
}

} // namespace

TEST(V2BroadcastVisualsTest, MagnifierSerializationHandlesAndClamping) {
    MagnifierObject mag;
    mag.id = "mag_1";
    mag.source_pos = Vec2{0.35f, 0.42f};
    mag.display_pos = Vec2{0.55f, 0.30f};
    mag.radius_norm = 0.99f; // Out of range -> should clamp to 0.22
    mag.zoom_factor = 8.0f;  // Out of range -> should clamp to 4.0
    mag.border_color = "#F8B4CB";
    mag.border_width = 25.0f; // Out of range -> should clamp to 12.0
    mag.show_crosshair = true;
    mag.clampProperties();

    EXPECT_FLOAT_EQ(mag.radius_norm, MagnifierObject::kMaxRadiusNorm);
    EXPECT_FLOAT_EQ(mag.zoom_factor, MagnifierObject::kMaxZoomFactor);
    EXPECT_FLOAT_EQ(mag.border_width, MagnifierObject::kMaxBorderWidth);
    EXPECT_TRUE(mag.hasLeaderOffset());

    // Round-trip through GraphicObject::toJson / fromJson
    const nlohmann::json j = mag.toJson();
    auto restored = GraphicObject::fromJson(j);
    ASSERT_NE(restored, nullptr);
    EXPECT_EQ(restored->object_type, GraphicObjectType::Magnifier);

    const auto* rmag = static_cast<const MagnifierObject*>(restored.get());
    EXPECT_NEAR(rmag->source_pos.x, 0.35f, 1e-5f);
    EXPECT_NEAR(rmag->source_pos.y, 0.42f, 1e-5f);
    EXPECT_NEAR(rmag->display_pos.x, 0.55f, 1e-5f);
    EXPECT_NEAR(rmag->display_pos.y, 0.30f, 1e-5f);
    EXPECT_NEAR(rmag->radius_norm, 0.22f, 1e-5f);
    EXPECT_NEAR(rmag->zoom_factor, 4.0f, 1e-5f);
    EXPECT_EQ(rmag->border_color, "#F8B4CB");
    EXPECT_NEAR(rmag->border_width, 12.0f, 1e-5f);
    EXPECT_TRUE(rmag->show_crosshair);

    // Control handles: 0 = center drag, 1 = radius handle, 2 = source anchor
    EvaluationContext ctx;
    ctx.video_width = 1280;
    ctx.video_height = 720;

    MagnifierObject drag_mag;
    drag_mag.source_pos = Vec2{0.5f, 0.5f};
    drag_mag.display_pos = Vec2{0.5f, 0.5f};
    drag_mag.radius_norm = 0.10f;
    const auto handles = drag_mag.getControlHandles(ctx);
    ASSERT_EQ(handles.size(), 3u);
    EXPECT_NEAR(handles[0].x, 640.0f, 0.5f);
    EXPECT_NEAR(handles[0].y, 360.0f, 0.5f);
    EXPECT_NEAR(handles[1].x, 640.0f + 0.10f * 720.0f, 0.5f);

    // Coupled drag moves both display_pos and source_pos
    drag_mag.setControlHandle(0, Vec2{320.0f, 180.0f}, ctx);
    EXPECT_NEAR(drag_mag.display_pos.x, 0.25f, 1e-4f);
    EXPECT_NEAR(drag_mag.source_pos.x, 0.25f, 1e-4f);

    // Radius handle clamps safely to [0.04..0.22]
    drag_mag.setControlHandle(1, Vec2{320.0f + 5.0f, 180.0f}, ctx);
    EXPECT_FLOAT_EQ(drag_mag.radius_norm, MagnifierObject::kMinRadiusNorm);
    drag_mag.setControlHandle(1, Vec2{320.0f + 400.0f, 180.0f}, ctx);
    EXPECT_FLOAT_EQ(drag_mag.radius_norm, MagnifierObject::kMaxRadiusNorm);
}

TEST(V2BroadcastVisualsTest, SceneDimmingUniformMathAndCutoutCollection) {
    SceneDimmingParams disabled;
    EXPECT_FALSE(disabled.enabled);
    EXPECT_FLOAT_EQ(evaluateSceneDimmingBrightness(Vec2{0.1f, 0.1f}, disabled, {}, 1280, 720), 1.0f);

    SceneDimmingParams dim;
    dim.enabled = true;
    dim.opacity = 0.90f; // Clamped to 0.75
    dim.feather_px = 36.0f;
    dim.clamp();
    EXPECT_FLOAT_EQ(dim.opacity, 0.75f);

    dim.opacity = 0.50f;
    std::vector<DimmingCutout> cutouts = {
        DimmingCutout{0.5f, 0.5f, 0.08f, 0.12f}
    };

    // Inside spotlight center: 100% brightness
    const float center_b = evaluateSceneDimmingBrightness(Vec2{0.5f, 0.5f}, dim, cutouts, 1280, 720);
    EXPECT_NEAR(center_b, 1.0f, 1e-4f);

    // Far outside spotlight: dimmed by opacity (1.0 - 0.50 = 0.50)
    const float far_b = evaluateSceneDimmingBrightness(Vec2{0.05f, 0.05f}, dim, cutouts, 1280, 720);
    EXPECT_NEAR(far_b, 0.50f, 1e-4f);

    // Right at elliptical boundary (d == 1.0): smoothly feathered between 0.50 and 1.0
    const float edge_b = evaluateSceneDimmingBrightness(Vec2{0.58f, 0.5f}, dim, cutouts, 1280, 720);
    EXPECT_GT(edge_b, 0.55f);
    EXPECT_LT(edge_b, 0.95f);

    // SceneGraph cutout collection & magnifier collection
    SceneGraph sg;
    sg.scene().id = "scene_dim_1";
    sg.scene().mode = DrawMode::Static;
    sg.scene().dimming = dim;

    auto spot = std::make_unique<SpotlightObject>();
    spot->id = "spot_1";
    spot->center = Vec2{640.0f, 400.0f};
    spot->start_offset_ms = 0;
    spot->duration_ms = 5000;
    sg.addObject(std::move(spot));

    auto mag = std::make_unique<MagnifierObject>();
    mag->id = "mag_2";
    mag->source_pos = Vec2{0.4f, 0.4f};
    mag->display_pos = Vec2{0.6f, 0.35f};
    mag->start_offset_ms = 0;
    mag->duration_ms = 5000;
    sg.addObject(std::move(mag));

    EvaluationContext ctx;
    ctx.scene_mode = DrawMode::Static;
    ctx.video_width = 1280;
    ctx.video_height = 720;

    const auto collected_cutouts = sg.collectDimmingCutouts(1000, ctx);
    EXPECT_EQ(collected_cutouts.size(), 1u);

    const auto collected_mags = sg.collectMagnifiers(1000);
    ASSERT_EQ(collected_mags.size(), 1u);
    EXPECT_NEAR(collected_mags[0].zoom_factor, 2.2f, 1e-4f);
}

TEST(V2BroadcastVisualsTest, TransitionClampingAndWeightCurves) {
    TransitionSpec spec;
    spec.type = TransitionType::Crossfade;
    spec.duration_ms = 2000;

    // Clamped safely to <= 45% of clip duration (45% of 1000 ms = 450 ms)
    EXPECT_EQ(spec.clampedDurationMs(1000), 450);
    EXPECT_EQ(spec.clampedDurationMs(5000), 2000);

    TransitionSpec none_spec;
    none_spec.type = TransitionType::None;
    none_spec.duration_ms = 500;
    EXPECT_EQ(none_spec.clampedDurationMs(5000), 0);

    // Crossfade curve: smoothstep from (out=1, in=0) -> (0.5, 0.5) -> (0, 1)
    const auto cf0 = evaluateTransitionWeight(TransitionType::Crossfade, 0.0f);
    const auto cf5 = evaluateTransitionWeight(TransitionType::Crossfade, 0.5f);
    const auto cf1 = evaluateTransitionWeight(TransitionType::Crossfade, 1.0f);
    EXPECT_FLOAT_EQ(cf0.outgoing_weight, 1.0f);
    EXPECT_FLOAT_EQ(cf0.incoming_weight, 0.0f);
    EXPECT_FLOAT_EQ(cf0.black_fade, 0.0f);
    EXPECT_NEAR(cf5.outgoing_weight, 0.5f, 1e-5f);
    EXPECT_NEAR(cf5.incoming_weight, 0.5f, 1e-5f);
    EXPECT_FLOAT_EQ(cf1.outgoing_weight, 0.0f);
    EXPECT_FLOAT_EQ(cf1.incoming_weight, 1.0f);

    // DipToBlack curve: reaches full black at midpoint t=0.5, 0 black at endpoints
    const auto db0 = evaluateTransitionWeight(TransitionType::DipToBlack, 0.0f);
    const auto db5 = evaluateTransitionWeight(TransitionType::DipToBlack, 0.5f);
    const auto db1 = evaluateTransitionWeight(TransitionType::DipToBlack, 1.0f);
    EXPECT_FLOAT_EQ(db0.black_fade, 0.0f);
    EXPECT_FLOAT_EQ(db5.black_fade, 1.0f);
    EXPECT_FLOAT_EQ(db5.outgoing_weight, 0.0f);
    EXPECT_FLOAT_EQ(db5.incoming_weight, 0.0f);
    EXPECT_FLOAT_EQ(db1.black_fade, 0.0f);
    EXPECT_FLOAT_EQ(db1.incoming_weight, 1.0f);
}

TEST(V2BroadcastVisualsTest, LowerThirdWatermarkPersistenceAndV12BackwardCompat) {
    const auto tmp_dir = makeTempProjectDir("compat");
    ProjectDatabase db;
    ASSERT_TRUE(db.open(tmp_dir).ok());
    ASSERT_TRUE(db.createProject("proj_v2", "V2 Visuals Test").ok());

    // 1. Save a full v2 SequenceModel + SceneGraph with dimming, magnifier, transitions, lower-third, watermark
    SequenceModel seq;
    seq.metadata().id = "seq_main";
    seq.metadata().name = "Main Sequence";

    TimelineStrip clip;
    clip.id = "clip_1";
    clip.sequence_id = "seq_main";
    clip.type = StripType::Video;
    clip.track_index = kTrackVideo;
    clip.timeline_start_ms = 0;
    clip.timeline_duration_ms = 5000;
    clip.transition_in = TransitionSpec{TransitionType::DipToBlack, 400};
    clip.transition_out = TransitionSpec{TransitionType::Crossfade, 350};
    seq.addStrip(clip);

    LowerThirdSpec lt;
    lt.id = "lt_1";
    lt.title = "Luka Modric #10";
    lt.subtitle = "Midfielder - 64' Pressing Trigger";
    lt.accent_color = "#5B4CE6";
    lt.corner = OverlayCorner::BottomLeft;
    lt.start_ms = 500;
    lt.end_ms = 4500;
    lt.animate_in_ms = 300;
    seq.mutableLowerThirds().push_back(lt);

    // Verify 300ms cubic ease-out curve
    EXPECT_FLOAT_EQ(lt.evaluateAnimProgress(499), 0.0f);
    EXPECT_FLOAT_EQ(lt.evaluateAnimProgress(500), 0.0f);
    const float half_in = lt.evaluateAnimProgress(650); // u = 0.5 -> 1 - 0.125 = 0.875
    EXPECT_NEAR(half_in, 0.875f, 1e-4f);
    EXPECT_FLOAT_EQ(lt.evaluateAnimProgress(2000), 1.0f);

    ProjectWatermark wm;
    wm.enabled = true;
    wm.image_path = "assets/logo_dark_256.png";
    wm.corner = OverlayCorner::TopRight;
    wm.opacity = 0.05f;   // Clamps to 0.15
    wm.scale_pct = 50.0f; // Clamps to 25.0
    wm.margin_px = 32;
    wm.clamp();
    EXPECT_FLOAT_EQ(wm.opacity, ProjectWatermark::kMinOpacity);
    EXPECT_FLOAT_EQ(wm.scale_pct, ProjectWatermark::kMaxScalePct);
    seq.mutableWatermark() = wm;

    ASSERT_TRUE(seq.saveToDatabase(db).ok());

    SceneGraph sg;
    sg.scene().id = "scene_v2";
    sg.scene().sequence_id = "seq_main";
    sg.scene().mode = DrawMode::Static;
    sg.scene().dimming.enabled = true;
    sg.scene().dimming.opacity = 0.55f;
    sg.scene().dimming.feather_px = 42.0f;

    auto mag = std::make_unique<MagnifierObject>();
    mag->id = "mag_db_1";
    mag->source_pos = Vec2{0.3f, 0.4f};
    mag->display_pos = Vec2{0.6f, 0.3f};
    mag->zoom_factor = 2.8f;
    sg.addObject(std::move(mag));
    ASSERT_TRUE(sg.saveToDatabase(db).ok());

    // Reload SequenceModel & verify round-trip
    SequenceModel reloaded_seq;
    ASSERT_TRUE(reloaded_seq.loadFromDatabase(db, "seq_main").ok());
    ASSERT_EQ(reloaded_seq.strips().size(), 1u);
    EXPECT_EQ(reloaded_seq.strips()[0].transition_in.type, TransitionType::DipToBlack);
    EXPECT_EQ(reloaded_seq.strips()[0].transition_in.duration_ms, 400);
    EXPECT_EQ(reloaded_seq.strips()[0].transition_out.type, TransitionType::Crossfade);
    EXPECT_EQ(reloaded_seq.strips()[0].transition_out.duration_ms, 350);

    ASSERT_EQ(reloaded_seq.lowerThirds().size(), 1u);
    EXPECT_EQ(reloaded_seq.lowerThirds()[0].title, "Luka Modric #10");
    EXPECT_EQ(reloaded_seq.lowerThirds()[0].subtitle, "Midfielder - 64' Pressing Trigger");
    EXPECT_EQ(reloaded_seq.lowerThirds()[0].corner, OverlayCorner::BottomLeft);

    EXPECT_TRUE(reloaded_seq.watermark().enabled);
    EXPECT_EQ(reloaded_seq.watermark().image_path, "assets/logo_dark_256.png");
    EXPECT_FLOAT_EQ(reloaded_seq.watermark().opacity, 0.15f);
    EXPECT_FLOAT_EQ(reloaded_seq.watermark().scale_pct, 25.0f);

    // Reload SceneGraph & verify dimming + MagnifierObject round-trip
    SceneGraph reloaded_sg;
    ASSERT_TRUE(reloaded_sg.loadFromDatabase(db, "scene_v2", "seq_main").ok());
    EXPECT_TRUE(reloaded_sg.scene().dimming.enabled);
    EXPECT_NEAR(reloaded_sg.scene().dimming.opacity, 0.55f, 1e-4f);
    EXPECT_NEAR(reloaded_sg.scene().dimming.feather_px, 42.0f, 1e-4f);
    ASSERT_EQ(reloaded_sg.objects().size(), 1u);
    EXPECT_EQ(reloaded_sg.objects()[0]->object_type, GraphicObjectType::Magnifier);

    // 2. Verify v1.2 backward compatibility: insert legacy sequence & scene rows with zero v2 JSON keys
    SequenceRow legacy_seq_row;
    legacy_seq_row.id = "seq_v12_legacy";
    legacy_seq_row.name = "Legacy v1.2 Sequence";
    legacy_seq_row.created_at_utc = ProjectDatabase::utcNowIso8601();
    legacy_seq_row.updated_at_utc = legacy_seq_row.created_at_utc;
    ASSERT_TRUE(db.upsertSequence(legacy_seq_row).ok());

    TimelineStripRow legacy_strip_row;
    legacy_strip_row.id = "strip_v12_1";
    legacy_strip_row.sequence_id = "seq_v12_legacy";
    legacy_strip_row.strip_type = "video_clip";
    legacy_strip_row.timeline_start_ms = 0;
    legacy_strip_row.timeline_duration_ms = 3000;
    legacy_strip_row.metadata_json = R"({"nle_strip_type":"video"})";
    ASSERT_TRUE(db.upsertTimelineStrip(legacy_strip_row).ok());

    DrawingSceneRow legacy_scene_row;
    legacy_scene_row.id = "scene_v12_legacy";
    legacy_scene_row.sequence_id = "seq_v12_legacy";
    legacy_scene_row.name = "Legacy Scene";
    legacy_scene_row.turf_key_enabled = true;
    legacy_scene_row.turf_key_json = R"({"mode":"hybrid_3d","h_min":30,"h_max":88})";
    ASSERT_TRUE(db.upsertDrawingScene(legacy_scene_row).ok());

    SequenceModel legacy_seq;
    ASSERT_TRUE(legacy_seq.loadFromDatabase(db, "seq_v12_legacy").ok());
    ASSERT_EQ(legacy_seq.strips().size(), 1u);
    EXPECT_EQ(legacy_seq.strips()[0].transition_in.type, TransitionType::None);
    EXPECT_TRUE(legacy_seq.lowerThirds().empty());
    EXPECT_FALSE(legacy_seq.watermark().enabled);

    SceneGraph legacy_sg;
    ASSERT_TRUE(legacy_sg.loadFromDatabase(db, "scene_v12_legacy", "seq_v12_legacy").ok());
    EXPECT_FALSE(legacy_sg.scene().dimming.enabled);
    EXPECT_NEAR(legacy_sg.scene().dimming.opacity, 0.45f, 1e-4f);

    db.close();
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
}
