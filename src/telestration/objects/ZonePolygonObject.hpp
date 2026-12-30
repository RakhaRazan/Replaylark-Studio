#pragma once

#include "telestration/GraphicObject.hpp"

#include <vector>

namespace replaylark::telestration {

class ZonePolygonObject final : public GraphicObject {
public:
    ZonePolygonObject();

    std::vector<Vec2> points; // Polygon vertices in pitch meters (3D) or px (Static).

    std::unique_ptr<GraphicObject> clone(const std::string& new_id) const override;
    void offsetPosition(Vec2 delta) override;
    nlohmann::json serializeGeometry() const override;
    bool deserializeGeometry(const nlohmann::json& j) override;
    bool hitTestScreen(Vec2 mouse_px, const EvaluationContext& ctx, float tolerance_px) const override;
    RectF screenBounds(const EvaluationContext& ctx) const override;
    std::vector<Vec2> getControlHandles(const EvaluationContext& ctx) const override;
    void setControlHandle(int index, Vec2 pos, const EvaluationContext& ctx) override;
    void buildRenderCommands(
        int64_t scene_time_ms,
        const EvaluationContext& ctx,
        std::vector<RenderCommand>& out_cmds
    ) const override;
};

} // namespace replaylark::telestration
