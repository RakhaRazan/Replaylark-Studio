#pragma once

#include "telestration/GraphicObject.hpp"

#include <string>

namespace replaylark::telestration {

class MagnifierObject final : public GraphicObject {
public:
    static constexpr float kMinRadiusNorm = 0.04f;
    static constexpr float kMaxRadiusNorm = 0.22f;
    static constexpr float kMinZoomFactor = 1.5f;
    static constexpr float kMaxZoomFactor = 4.0f;
    static constexpr float kMinBorderWidth = 1.0f;
    static constexpr float kMaxBorderWidth = 12.0f;

    MagnifierObject();

    // Normalized [0..1] target point on video.
    Vec2 source_pos{0.5f, 0.5f};
    // Normalized [0..1] loupe display center (defaults to source_pos; offset draws leader line).
    Vec2 display_pos{0.5f, 0.5f};
    float radius_norm = 0.09f;     // [0.04..0.22] relative to min(video_w, video_h)
    float zoom_factor = 2.2f;      // [1.5..4.0]
    std::string border_color = "#FFFFFF";
    float border_width = 3.0f;     // [1.0..12.0] px
    bool show_crosshair = true;

    void clampProperties() noexcept;
    bool hasLeaderOffset() const noexcept;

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
