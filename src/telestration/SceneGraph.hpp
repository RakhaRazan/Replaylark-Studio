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
