#pragma once

#include "telestration/GraphicObject.hpp"

#include <string>

namespace replaylark::telestration {

class RulerMeasureObject final : public GraphicObject {
public:
    RulerMeasureObject();

    Vec2 point_a{43.5f, 29.0f};
    Vec2 point_b{61.5f, 29.0f};
    std::string linked_entity_a;
    std::string linked_entity_b;
    std::string custom_text_override;

    Vec2 resolvedPointA(const EvaluationContext& ctx) const noexcept;
    Vec2 resolvedPointB(const EvaluationContext& ctx) const noexcept;
    float distanceMeters(const EvaluationContext& ctx) const noexcept;
    std::string formattedLabel(const EvaluationContext& ctx) const;

    std::unique_ptr<GraphicObject> clone(const std::string& new_id) const override;
    void offsetPosition(Vec2 delta) override;
    nlohmann::json serializeGeometry() const override;
    bool deserializeGeometry(const nlohmann::json& j) override;
    bool hitTestScreen(Vec2 mouse_px, const EvaluationContext& ctx, float tolerance_px) const override;
    RectF screenBounds(const EvaluationContext& ctx) const override;
    void buildRenderCommands(
        int64_t scene_time_ms,
        const EvaluationContext& ctx,
        std::vector<RenderCommand>& out_cmds
    ) const override;
};

} // namespace replaylark::telestration
