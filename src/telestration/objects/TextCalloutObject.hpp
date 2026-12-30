#pragma once

#include "telestration/GraphicObject.hpp"

#include <string>

namespace replaylark::telestration {

class TextCalloutObject final : public GraphicObject {
public:
    TextCalloutObject();

    Vec2 position_px{640.0f, 120.0f}; // Screen-space center anchor (supports SnappingGuides).
    Vec2 box_size_px{220.0f, 44.0f};
    std::string text = "Tactical Note";

    std::unique_ptr<GraphicObject> clone(const std::string& new_id) const override;
    void offsetPosition(Vec2 delta) override;
    nlohmann::json serializeGeometry() const override;
    bool deserializeGeometry(const nlohmann::json& j) override;
    bool hitTestScreen(Vec2 mouse_px, const EvaluationContext& ctx, float tolerance_px) const override;
    RectF screenBounds(const EvaluationContext& ctx) const override;
    std::vector<Vec2> getControlHandles(const EvaluationContext& ctx) const override;
    void setControlHandle(int index, Vec2 pos, const EvaluationContext& ctx) override;
    bool usesScreenSpaceHandles() const noexcept override { return true; }
    void buildRenderCommands(
        int64_t scene_time_ms,
        const EvaluationContext& ctx,
        std::vector<RenderCommand>& out_cmds
    ) const override;
};

} // namespace replaylark::telestration
