#include "data/ProjectDatabase.hpp"
#include "data/StatePresetStore.hpp"
#include "telestration/AnimationEvaluator.hpp"
#include "telestration/SceneGraph.hpp"
#include "telestration/SnappingGuides.hpp"
#include "telestration/objects/ArrowPathObject.hpp"
#include "telestration/objects/ConnectedLineObject.hpp"
#include "telestration/objects/OffsideLineObject.hpp"
#include "telestration/objects/PlayerRingObject.hpp"
#include "telestration/objects/RulerMeasureObject.hpp"
#include "telestration/objects/SpotlightObject.hpp"
#include "telestration/objects/TextCalloutObject.hpp"
#include "telestration/objects/ZonePolygonObject.hpp"
#include "vision/PitchModel.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <filesystem>
#include <memory>
#include <vector>

namespace {

using namespace replaylark;
using namespace replaylark::telestration;

TEST(TelestrationAnimation, ClampsAndEvaluatesSmoothlyAcrossEasings) {
    AnimationTiming timing;
    timing.start_offset_ms = 1000;
    timing.duration_ms = 4000; // ends at 5000
    timing.anim_in_ms = 500;
    timing.anim_out_ms = 500;

    for (EasingType easing : {EasingType::Linear, EasingType::EaseOutCubic, EasingType::EaseInOutCubic}) {
        timing.easing = easing;

        const auto before = AnimationEvaluator::evaluate(999, timing);
        EXPECT_FALSE(before.active);
        EXPECT_FLOAT_EQ(before.alpha, 0.0f);

        const auto at_start = AnimationEvaluator::evaluate(1000, timing);
        EXPECT_TRUE(at_start.active);
        EXPECT_FLOAT_EQ(at_start.alpha, 0.0f);

        const auto mid_in = AnimationEvaluator::evaluate(1250, timing);
        EXPECT_TRUE(mid_in.active);
        EXPECT_GT(mid_in.alpha, 0.0f);
        EXPECT_LT(mid_in.alpha, 1.0f);
        EXPECT_FLOAT_EQ(mid_in.draw_progress, mid_in.alpha);

        const auto hold = AnimationEvaluator::evaluate(3000, timing);
        EXPECT_TRUE(hold.active);
        EXPECT_FLOAT_EQ(hold.alpha, 1.0f);
        EXPECT_FLOAT_EQ(hold.draw_progress, 1.0f);

        const auto mid_out = AnimationEvaluator::evaluate(4750, timing);
        EXPECT_TRUE(mid_out.active);
        EXPECT_GT(mid_out.alpha, 0.0f);
        EXPECT_LT(mid_out.alpha, 1.0f);
        EXPECT_FLOAT_EQ(mid_out.draw_progress, 1.0f);

        const auto after = AnimationEvaluator::evaluate(5001, timing);
        EXPECT_FALSE(after.active);
        EXPECT_FLOAT_EQ(after.alpha, 0.0f);
    }

    // Verify RulerMeasure and OffsideLine both animate uniformly.
    RulerMeasureObject ruler;
    ruler.start_offset_ms = 0;
    ruler.duration_ms = 2000;
    ruler.anim_in_ms = 400;
    EXPECT_GT(ruler.evaluateAnimation(200).draw_progress, 0.0f);
    EXPECT_LT(ruler.evaluateAnimation(200).draw_progress, 1.0f);

    OffsideLineObject offside;
    offside.start_offset_ms = 0;
    offside.duration_ms = 2000;
    offside.anim_in_ms = 400;
    EXPECT_GT(offside.evaluateAnimation(200).draw_progress, 0.0f);
    EXPECT_LT(offside.evaluateAnimation(200).draw_progress, 1.0f);
}

TEST(TelestrationObjects, AllEightTypesSerializeDeserializeLosslessly) {
    auto ring = std::make_unique<PlayerRingObject>();
    ring->id = "o1";
    ring->center = Vec2{52.5f, 34.0f};
    ring->jersey_number = "10";
    ring->position_label = "CAM";
    ring->linked_entity_id = "ent_10";

    auto spot = std::make_unique<SpotlightObject>();
    spot->id = "o2";
    spot->center = Vec2{60.0f, 30.0f};
    spot->style.cutoff = 0.42f;
    spot->style.height_m = 4.8f;

    auto arrow = std::make_unique<ArrowPathObject>();
    arrow->id = "o3";
    arrow->start_pt = Vec2{40.0f, 20.0f};
    arrow->end_pt = Vec2{72.0f, 35.0f};
    arrow->control_pt = Vec2{56.0f, 12.0f};
    arrow->style.dashed = true;

    auto zone = std::make_unique<ZonePolygonObject>();
    zone->id = "o4";
    zone->points = {{65.0f, 15.0f}, {85.0f, 15.0f}, {85.0f, 45.0f}, {65.0f, 45.0f}};

    auto ruler = std::make_unique<RulerMeasureObject>();
    ruler->id = "o5";
    ruler->point_a = Vec2{40.0f, 30.0f};
    ruler->point_b = Vec2{58.0f, 30.0f};
    ruler->custom_text_override = "18.0 m gap";

    auto offside = std::make_unique<OffsideLineObject>();
    offside->id = "o6";
    offside->defender_x_m = 82.4f;
    offside->manual_mode = true;

    auto chain = std::make_unique<ConnectedLineObject>();
    chain->id = "o7";
    chain->nodes = {
        {Vec2{25.0f, 12.0f}, "e1"},
        {Vec2{26.0f, 26.0f}, "e2"},
        {Vec2{26.5f, 42.0f}, "e3"},
        {Vec2{25.5f, 56.0f}, "e4"}
    };

    auto callout = std::make_unique<TextCalloutObject>();
    callout->id = "o8";
    callout->position_px = Vec2{640.0f, 110.0f};
    callout->box_size_px = Vec2{240.0f, 48.0f};
    callout->text = "Overload Half-Space";
    callout->style.text_shadow = true;

    std::vector<std::unique_ptr<GraphicObject>> all;
    all.push_back(std::move(ring));
    all.push_back(std::move(spot));
    all.push_back(std::move(arrow));
    all.push_back(std::move(zone));
    all.push_back(std::move(ruler));
    all.push_back(std::move(offside));
    all.push_back(std::move(chain));
    all.push_back(std::move(callout));

    for (const auto& orig : all) {
        const nlohmann::json serialized = orig->toJson();
        auto restored = GraphicObject::fromJson(serialized);
        ASSERT_NE(restored, nullptr) << "Failed to deserialize " << orig->id;
        EXPECT_EQ(restored->id, orig->id);
        EXPECT_EQ(restored->object_type, orig->object_type);
        EXPECT_EQ(restored->toJson(), serialized);
    }

    // Also verify SQLite ProjectDatabase roundtrip for all 8 object types.
    const std::filesystem::path temp_dir = std::filesystem::temp_directory_path() / L"replaylark_test_telestration_db";
    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
    std::filesystem::create_directories(temp_dir, ec);

    {
        ProjectDatabase db;
        ASSERT_TRUE(db.open(temp_dir).ok());
        ASSERT_TRUE(db.createProject("p_tele", "Telestration Test").ok());

        SequenceRow seq;
        seq.id = "seq_1";
        seq.name = "Main Seq";
        ASSERT_TRUE(db.upsertSequence(seq).ok());

        SceneGraph sg;
        sg.scene().id = "scene_1";
        sg.scene().sequence_id = "seq_1";
        sg.scene().name = "Counter Attack";
        sg.scene().mode = DrawMode::Hybrid3D;
        for (size_t i = 0; i < all.size(); ++i) {
            all[i]->z_order = static_cast<int>(i);
            sg.addObject(std::move(all[i]));
        }
        // Clear linked_entity_id on objects for FK integrity in SQLite (tracked_entities table empty in this test).
        for (const auto& o : sg.objects()) {
            o->linked_entity_id.clear();
        }
        ASSERT_TRUE(sg.saveToDatabase(db).ok());

        SceneGraph reloaded;
        ASSERT_TRUE(reloaded.loadFromDatabase(db, "scene_1", "seq_1").ok());
        ASSERT_EQ(reloaded.objects().size(), 8u);
        EXPECT_EQ(reloaded.objects()[6]->object_type, GraphicObjectType::ConnectedLine);
        EXPECT_EQ(reloaded.objects()[7]->object_type, GraphicObjectType::TextCallout);
        db.close();
    }

    std::filesystem::remove_all(temp_dir, ec);
}

TEST(TelestrationStatePresets, AppliesSavedPresetsToObjects) {
    const std::filesystem::path temp_dir = std::filesystem::temp_directory_path() / L"replaylark_test_presets";
    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
    std::filesystem::create_directories(temp_dir, ec);

    StatePresetStore store;
    const auto init_res = store.initialize(
        std::filesystem::path("assets/templates/drawing_states/Default_States.json"),
        temp_dir / L"user_states.json"
    );
    ASSERT_TRUE(init_res.ok()) << init_res.error().message;

    GraphicStatePreset preset;
    preset.preset_id = "neon_ring";
    preset.name = "Neon Ring";
    preset.object_type = "player_ring";
    preset.style = {
        {"primary_color", "#00F5D4"},
        {"diameter_m", 3.4},
        {"opacity", 0.77},
        {"dashed", true}
    };
    ASSERT_TRUE(store.saveState(preset).ok());

    const auto loaded = store.loadState("neon_ring");
    ASSERT_TRUE(loaded.ok() && loaded.value().has_value());

    PlayerRingObject ring;
    ring.applyState(*loaded.value());
    EXPECT_EQ(ring.style.primary_color, "#00F5D4");
    EXPECT_NEAR(ring.style.diameter_m, 3.4f, 1e-4f);
    EXPECT_NEAR(ring.style.opacity, 0.77f, 1e-4f);
    EXPECT_TRUE(ring.style.dashed);

    std::filesystem::remove_all(temp_dir, ec);
}

TEST(TelestrationSnapping, SnapsToViewportCenterAndSiblingEdges) {
    const std::vector<SiblingSnapBox> siblings = {
        {"box_1", RectF{200.0f, 150.0f, 100.0f, 60.0f}} // center (250, 180)
    };

    // Candidate near viewport center (640, 360) for 1280x720.
    const SnapResult center_snap = SnappingGuides::snapPoint(
        Vec2{644.0f, 355.0f},
        1280.0f,
        720.0f,
        siblings,
        8.0f
    );
    EXPECT_TRUE(center_snap.snapped_x);
    EXPECT_TRUE(center_snap.snapped_y);
    EXPECT_FLOAT_EQ(center_snap.snapped_px.x, 640.0f);
    EXPECT_FLOAT_EQ(center_snap.snapped_px.y, 360.0f);
    EXPECT_EQ(center_snap.guides.size(), 2u);

    // Candidate near sibling center X (250) and top edge (150).
    const SnapResult sib_snap = SnappingGuides::snapPoint(
        Vec2{253.0f, 146.0f},
        1280.0f,
        720.0f,
        siblings,
        8.0f
    );
    EXPECT_TRUE(sib_snap.snapped_x);
    EXPECT_TRUE(sib_snap.snapped_y);
    EXPECT_FLOAT_EQ(sib_snap.snapped_px.x, 250.0f);
    EXPECT_FLOAT_EQ(sib_snap.snapped_px.y, 150.0f);
}

TEST(TelestrationSceneGraph, HitTestingZOrderAndDuplication) {
    SceneGraph sg;
    sg.scene().mode = DrawMode::Static;

    EvaluationContext ctx;
    ctx.scene_mode = DrawMode::Static;
    ctx.video_width = 1280;
    ctx.video_height = 720;

    auto bottom = std::make_unique<TextCalloutObject>();
    bottom->id = "note_bottom";
    bottom->position_px = Vec2{400.0f, 300.0f};
    bottom->box_size_px = Vec2{160.0f, 50.0f};
    bottom->z_order = 1;
    sg.addObject(std::move(bottom));

    auto top = std::make_unique<TextCalloutObject>();
    top->id = "note_top";
    top->position_px = Vec2{400.0f, 300.0f};
    top->box_size_px = Vec2{160.0f, 50.0f};
    top->z_order = 5;
    sg.addObject(std::move(top));

    // Top-most Z-order object must win hit-test.
    GraphicObject* hit = sg.hitTest(Vec2{405.0f, 305.0f}, ctx, 1000);
    ASSERT_NE(hit, nullptr);
    EXPECT_EQ(hit->id, "note_top");

    // Duplicate creates independent shifted copy with higher Z-order.
    GraphicObject* dup = sg.duplicateObject("note_top", "note_top_copy", Vec2{200.0f, 0.0f});
    ASSERT_NE(dup, nullptr);
    EXPECT_EQ(sg.objects().size(), 3u);
    EXPECT_GT(dup->z_order, 5);

    GraphicObject* hit_dup = sg.hitTest(Vec2{600.0f, 300.0f}, ctx, 1000);
    ASSERT_NE(hit_dup, nullptr);
    EXPECT_EQ(hit_dup->id, "note_top_copy");
}

} // namespace
