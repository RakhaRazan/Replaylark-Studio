#pragma once

#include "telestration/GraphicObject.hpp"

namespace replaylark::telestration {

class SpotlightObject final : public GraphicObject {
public:
    SpotlightObject();

    Vec2 center{52.5f, 34.0f}; // Foot anchor (pitch meters in 3D, px in Static).

    Vec2 resolvedCenter(const EvaluationContext& ctx) const noexcept;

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
