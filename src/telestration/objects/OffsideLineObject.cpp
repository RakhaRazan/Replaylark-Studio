#include "telestration/objects/OffsideLineObject.hpp"

#include <algorithm>
#include <cmath>

namespace replaylark::telestration {

OffsideLineObject::OffsideLineObject()
    : GraphicObject(GraphicObjectType::OffsideLine) {
    style.primary_color = "#E05252";
    style.fill_color = "#E05252";
    style.opacity = 0.85f;
    style.stroke_width_m = 0.22f;
    style.height_m = 2.2f;
    style.dashed = true;
    style.turf_keying = true;
}

float OffsideLineObject::resolvedDefenderX(const EvaluationContext& ctx) const noexcept {
    if (!manual_mode && !linked_entity_id.empty() && ctx.entity_foot_resolver) {
        if (const auto foot = ctx.entity_foot_resolver(linked_entity_id); foot.has_value()) {
            if (ctx.has3DHomography()) {
                if (const auto p = ctx.screenToPitch(*foot); p.has_value()) {
                    return p->x;
                }
            } else {
                return foot->x;
            }
        }
    }
    return defender_x_m;
}

std::unique_ptr<GraphicObject> OffsideLineObject::clone(const std::string& new_id) const {
    auto copy = std::make_unique<OffsideLineObject>();
    copyBaseTo(*copy, new_id);
    copy->defender_x_m = defender_x_m;
    copy->manual_mode = manual_mode;
    return copy;
}

void OffsideLineObject::offsetPosition(Vec2 delta) {
    defender_x_m += delta.x;
}

nlohmann::json OffsideLineObject::serializeGeometry() const {
    return nlohmann::json{
        {"defender_x_m", defender_x_m},
        {"manual_mode", manual_mode}
    };
}

bool OffsideLineObject::deserializeGeometry(const nlohmann::json& j) {
    if (!j.is_object()) {
        return false;
    }
    defender_x_m = j.value("defender_x_m", 75.0f);
    manual_mode = j.value("manual_mode", false);
    return true;
}

RectF OffsideLineObject::screenBounds(const EvaluationContext& ctx) const {
    const float x = resolvedDefenderX(ctx);
    const float pitch_w = (ctx.pitch != nullptr) ? ctx.pitch->widthMeters() : 68.0f;
    const Vec2 p0 = ctx.has3DHomography() ? ctx.toScreenPx(Vec2{x, 0.0f}) : Vec2{x, 0.0f};
    const Vec2 p1 = ctx.has3DHomography() ? ctx.toScreenPx(Vec2{x, pitch_w}) : Vec2{x, static_cast<float>(ctx.video_height)};
    const float min_x = std::min(p0.x, p1.x);
    const float min_y = std::min(p0.y, p1.y);
    const float max_x = std::max(p0.x, p1.x);
    const float max_y = std::max(p0.y, p1.y);
    return RectF{min_x, min_y, std::max(4.0f, max_x - min_x), std::max(4.0f, max_y - min_y)};
}

std::vector<Vec2> OffsideLineObject::getControlHandles(const EvaluationContext& ctx) const {
    const float x = resolvedDefenderX(ctx);
    const float mid_y = ctx.has3DHomography()
        ? (0.5f * ((ctx.pitch != nullptr) ? ctx.pitch->widthMeters() : 68.0f))
        : (0.5f * static_cast<float>(ctx.video_height));
    return {Vec2{x, mid_y}};
}

void OffsideLineObject::setControlHandle(int index, Vec2 pos, const EvaluationContext& /*ctx*/) {
    if (index == 0) {
        defender_x_m = pos.x;
        manual_mode = true;
    }
}

bool OffsideLineObject::hitTestScreen(
    Vec2 mouse_px,
    const EvaluationContext& ctx,
    float tolerance_px
) const {
    const float x = resolvedDefenderX(ctx);
    const float pitch_w = (ctx.pitch != nullptr) ? ctx.pitch->widthMeters() : 68.0f;
    const Vec2 a = ctx.has3DHomography() ? ctx.toScreenPx(Vec2{x, 0.0f}) : Vec2{x, 0.0f};
    const Vec2 b = ctx.has3DHomography() ? ctx.toScreenPx(Vec2{x, pitch_w}) : Vec2{x, static_cast<float>(ctx.video_height)};

    const float vx = b.x - a.x;
    const float vy = b.y - a.y;
    const float len2 = vx * vx + vy * vy;
    if (len2 < 1e-6f) {
        return std::abs(mouse_px.x - a.x) <= tolerance_px;
    }
    const float t = std::clamp(((mouse_px.x - a.x) * vx + (mouse_px.y - a.y) * vy) / len2, 0.0f, 1.0f);
    const float px = a.x + t * vx;
    const float py = a.y + t * vy;
    return std::hypot(mouse_px.x - px, mouse_px.y - py) <= tolerance_px;
}

void OffsideLineObject::buildRenderCommands(
    int64_t scene_time_ms,
    const EvaluationContext& ctx,
    std::vector<RenderCommand>& out_cmds
) const {
    if (!is_visible) {
        return;
    }
    const AnimationState anim = evaluateAnimation(scene_time_ms);
    if (!anim.active || anim.alpha <= 0.001f || anim.draw_progress <= 0.01f) {
        return;
    }

    const bool use_3d = ctx.has3DHomography();
    const float x = resolvedDefenderX(ctx);
    const float full_span = use_3d
        ? ((ctx.pitch != nullptr) ? ctx.pitch->widthMeters() : 68.0f)
        : static_cast<float>(ctx.video_height);
    const float half_span = 0.5f * full_span * anim.draw_progress;
    const float mid_y = 0.5f * full_span;
    const float y0 = mid_y - half_span;
    const float y1 = mid_y + half_span;

    const float band_w = use_3d ? std::max(0.25f, style.stroke_width_m * 3.0f) : 6.0f;

    RenderCommand cmd;
    cmd.shape_type = 4; // Offside plane (Pass 3B)
    cmd.is_offside_plane = true;
    cmd.use_homography = use_3d;
    cmd.use_turf_key = style.turf_keying;
    cmd.primary_color = ColorRgba::fromHex(style.primary_color, 1.0f);
    cmd.fill_color = ColorRgba::fromHex(style.fill_color, 0.35f);
    cmd.opacity = style.opacity * anim.alpha;
    cmd.anim_progress = anim.draw_progress;
    cmd.dashed = style.dashed;

    // Perspective-correct full-pitch-width plane at X = defender_X.
    // vLocalUv.x in [0, 1] across thickness, vLocalUv.y in [0, 1] along pitch width for depth fade.
    const RenderMeshVertex v0{x - band_w * 0.5f, y0, 0.0f, 0.0f};
    const RenderMeshVertex v1{x + band_w * 0.5f, y0, 1.0f, 0.0f};
    const RenderMeshVertex v2{x + band_w * 0.5f, y1, 1.0f, 1.0f};
    const RenderMeshVertex v3{x - band_w * 0.5f, y1, 0.0f, 1.0f};
    cmd.vertices = {v0, v1, v2, v0, v2, v3};

    out_cmds.push_back(std::move(cmd));
}

} // namespace replaylark::telestration
