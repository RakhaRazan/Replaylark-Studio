#pragma once

#include "core/Types.hpp"
#include "data/ProjectDatabase.hpp"
#include "telestration/GraphicObject.hpp"
#include "telestration/SnappingGuides.hpp"
#include "vision/TurfSegmentation.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace replaylark::telestration {

struct SceneDimmingParams {
    static constexpr float kMinOpacity = 0.0f;
    static constexpr float kMaxOpacity = 0.75f;
    static constexpr float kMinFeatherPx = 1.0f;
    static constexpr float kMaxFeatherPx = 240.0f;

    bool enabled = false;       // Default false so legacy v1.2 scenes remain bit-for-bit identical.
    float opacity = 0.45f;      // Clamped to [0.0, 0.75]
    float feather_px = 36.0f;   // Soft radial falloff in pixels

    void clamp() noexcept {
        opacity = std::clamp(opacity, kMinOpacity, kMaxOpacity);
        feather_px = std::clamp(feather_px, kMinFeatherPx, kMaxFeatherPx);
    }

    nlohmann::json toJson() const {
        return nlohmann::json{
            {"enabled", enabled},
            {"opacity", std::clamp(opacity, kMinOpacity, kMaxOpacity)},
            {"feather_px", std::clamp(feather_px, kMinFeatherPx, kMaxFeatherPx)}
        };
    }

    static SceneDimmingParams fromJson(const nlohmann::json& j) {
        SceneDimmingParams p;
        if (!j.is_object()) {
            return p;
        }
        if (j.contains("enabled") && j["enabled"].is_boolean()) {
            p.enabled = j["enabled"].get<bool>();
        } else if (j.contains("dimming_enabled") && j["dimming_enabled"].is_boolean()) {
            p.enabled = j["dimming_enabled"].get<bool>();
        }
        if (j.contains("opacity") && j["opacity"].is_number()) {
            p.opacity = j["opacity"].get<float>();
        } else if (j.contains("dimming_opacity") && j["dimming_opacity"].is_number()) {
            p.opacity = j["dimming_opacity"].get<float>();
        }
        if (j.contains("feather_px") && j["feather_px"].is_number()) {
            p.feather_px = j["feather_px"].get<float>();
        } else if (j.contains("dimming_feather_px") && j["dimming_feather_px"].is_number()) {
            p.feather_px = j["dimming_feather_px"].get<float>();
        }
        p.clamp();
        return p;
    }
};

struct DimmingCutout {
    float cx = 0.5f;  // Normalized [0..1] X
    float cy = 0.5f;  // Normalized [0..1] Y
    float rx = 0.08f; // Normalized semi-axis X
    float ry = 0.12f; // Normalized semi-axis Y
};

struct MagnifierRenderParams {
    Vec2 source_pos{0.5f, 0.5f};
    Vec2 display_pos{0.5f, 0.5f};
    float radius_norm = 0.09f;
    float zoom_factor = 2.2f;
    float border_width_px = 3.0f;
    ColorRgba border_color{1.0f, 1.0f, 1.0f, 1.0f};
    float opacity = 1.0f;
    bool show_crosshair = true;
};

// Pure CPU equivalent of the GLSL 3.30 dimming mask math in compositor_blend.frag.
// Returns brightness multiplier in [1.0 - opacity, 1.0] (1.0 = un-dimmed).
float evaluateSceneDimmingBrightness(
    Vec2 uv,
    const SceneDimmingParams& params,
    const std::vector<DimmingCutout>& cutouts,
    int video_width,
    int video_height
) noexcept;

struct DrawingScene {
    std::string id;
    std::string sequence_id;
    std::string strip_id;
    std::string media_id;
    std::string name = "Telestration Scene";
    DrawMode mode = DrawMode::Hybrid3D;
    int64_t start_ms = 0;
    int64_t end_ms = 6000;
    bool turf_key_enabled = true;
    vision::TurfHsvParams turf_params;
    SceneDimmingParams dimming;
};

class SceneGraph {
public:
    SceneGraph() = default;

    DrawingScene& scene() noexcept { return scene_; }
    const DrawingScene& scene() const noexcept { return scene_; }

    GraphicObject* addObject(std::unique_ptr<GraphicObject> obj);
    bool removeObject(const std::string& id);
    GraphicObject* findObject(const std::string& id) noexcept;
    const GraphicObject* findObject(const std::string& id) const noexcept;

    const std::vector<std::unique_ptr<GraphicObject>>& objects() const noexcept {
        return objects_;
    }

    void clearObjects() noexcept { objects_.clear(); }

    // Z-order management.
    bool setZOrder(const std::string& id, int z_order);
    bool bringToFront(const std::string& id);
    bool sendToBack(const std::string& id);
    void sortByZOrder();

    // Duplicates an existing object with a new unique id and slight offset.
    GraphicObject* duplicateObject(
        const std::string& source_id,
        const std::string& new_id,
        Vec2 offset = Vec2{1.5f, 1.5f}
    );

    // Top-most Z-order hit test in screen pixels.
    GraphicObject* hitTest(
        Vec2 mouse_px,
        const EvaluationContext& ctx,
        int64_t scene_time_ms,
        float tolerance_px = 14.0f
    ) const;

    // Collects screen bounds of sibling objects for SnappingGuides.
    std::vector<SiblingSnapBox> collectSiblingSnapBoxes(
        const std::string& exclude_id,
        const EvaluationContext& ctx
    ) const;

    // Builds all active render commands sorted in Z-order for FrameCompositor Pass 3.
    std::vector<RenderCommand> buildRenderList(
        int64_t scene_time_ms,
        const EvaluationContext& ctx
    ) const;

    // Collects up to max_cutouts (default 8) active spotlight/player-ring cutout regions for Scene Dimming.
    std::vector<DimmingCutout> collectDimmingCutouts(
        int64_t scene_time_ms,
        const EvaluationContext& ctx,
        int max_cutouts = 8
    ) const;

    // Collects up to max_magnifiers (default 4) active zoom loupes for FrameCompositor Pass 4.
    std::vector<MagnifierRenderParams> collectMagnifiers(
        int64_t scene_time_ms,
        int max_magnifiers = 4
    ) const;

    // SQLite persistence (drawing_scenes + graphic_objects).
    Result<void> saveToDatabase(ProjectDatabase& db) const;
    Result<void> loadFromDatabase(
        ProjectDatabase& db,
        const std::string& scene_id,
        const std::string& sequence_id = ""
    );

private:
    DrawingScene scene_;
    std::vector<std::unique_ptr<GraphicObject>> objects_;
};

} // namespace replaylark::telestration
