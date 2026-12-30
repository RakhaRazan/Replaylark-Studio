#pragma once

#include "telestration/GraphicObject.hpp"

#include <string>
#include <vector>

namespace replaylark::telestration {

struct ConnectedNode {
    Vec2 position;
    std::string linked_entity_id;
};

// Multi-player formation chain connecting 2-5 tracked/manual points (e.g., back-four).
class ConnectedLineObject final : public GraphicObject {
public:
    ConnectedLineObject();

    std::vector<ConnectedNode> nodes;

    std::vector<Vec2> resolvedPoints(const EvaluationContext& ctx) const;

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
