#pragma once

#include "telestration/GraphicObject.hpp"

#include <optional>

namespace replaylark::telestration {

class ArrowPathObject final : public GraphicObject {
public:
    ArrowPathObject();

    Vec2 start_pt{45.0f, 34.0f};
    Vec2 end_pt{62.0f, 26.0f};
    std::optional<Vec2> control_pt; // When set, renders quadratic Bezier curve.
    float head_size_m = 1.15f;

    Vec2 evaluateCurve(float t) const noexcept;

    std::unique_ptr<GraphicObject> clone(const std::string& new_id) const override;
    void offsetPosition(Vec2 delta) override;
    nlohmann::json serializeGeometry() const override;
    bool deserializeGeometry(const nlohmann::json& j) override;
    bool hitTestScreen(Vec2 mouse_px, const EvaluationContext& ctx, float tolerance_px) const override;
    RectF screenBounds(const EvaluationContext& ctx) const override;
    std::vector<Vec2> getControlHandles(const EvaluationContext& ctx) const override;
    void setControlHandle(int index, Vec2 pos, const EvaluationContext& ctx) override;
    std::optional<Vec2> getMidpointPromoHandle(const EvaluationContext& ctx) const override;
    int promoteMidpointHandle(Vec2 pos, const EvaluationContext& ctx) override;
    void buildRenderCommands(
        int64_t scene_time_ms,
        const EvaluationContext& ctx,
        std::vector<RenderCommand>& out_cmds
    ) const override;
};

} // namespace replaylark::telestration
