#pragma once

#include "telestration/GraphicObject.hpp"

namespace replaylark::telestration {

class OffsideLineObject final : public GraphicObject {
public:
    OffsideLineObject();

    float defender_x_m = 75.0f; // Pitch X coordinate (meters) or screen X in Static mode.
    bool manual_mode = false;   // When true, ignores linked_entity_id.

    float resolvedDefenderX(const EvaluationContext& ctx) const noexcept;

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
