#include "telestration/objects/PlayerRingObject.hpp"

#include <cmath>

namespace replaylark::telestration {

PlayerRingObject::PlayerRingObject()
    : GraphicObject(GraphicObjectType::PlayerRing) {
    style.primary_color = "#F8B4CB";
    style.fill_color = "#331D8A";
    style.fill_enabled = true;
    style.opacity = 0.85f;
    style.diameter_m = 2.3f;
    style.stroke_width_m = 0.16f;
    style.turf_keying = true;
}

Vec2 PlayerRingObject::resolvedCenter(const EvaluationContext& ctx) const noexcept {
    if (!linked_entity_id.empty() && ctx.entity_foot_resolver) {
        if (const auto foot_px = ctx.entity_foot_resolver(linked_entity_id); foot_px.has_value()) {
            if (ctx.has3DHomography()) {
                if (const auto pitch_pt = ctx.screenToPitch(*foot_px); pitch_pt.has_value()) {
                    return *pitch_pt;
                }
            } else {
                return *foot_px;
            }
        }
    }
    return center;
}

std::unique_ptr<GraphicObject> PlayerRingObject::clone(const std::string& new_id) const {
    auto copy = std::make_unique<PlayerRingObject>();
    copyBaseTo(*copy, new_id);
    copy->center = center;
    copy->jersey_number = jersey_number;
    copy->position_label = position_label;
    return copy;
}

void PlayerRingObject::offsetPosition(Vec2 delta) {
    center.x += delta.x;
    center.y += delta.y;
}

nlohmann::json PlayerRingObject::serializeGeometry() const {
    return nlohmann::json{
        {"center", {center.x, center.y}},
        {"jersey_number", jersey_number},
        {"position_label", position_label}
    };
}

bool PlayerRingObject::deserializeGeometry(const nlohmann::json& j) {
    if (!j.is_object()) {
        return false;
    }
    if (j.contains("center") && j["center"].is_array() && j["center"].size() == 2) {
        center.x = j["center"][0].get<float>();
        center.y = j["center"][1].get<float>();
    }
    jersey_number = j.value("jersey_number", std::string{});
    position_label = j.value("position_label", std::string{});
    return true;
}

RectF PlayerRingObject::screenBounds(const EvaluationContext& ctx) const {
    const Vec2 c = resolvedCenter(ctx);
    const float r = ctx.has3DHomography() ? (0.5f * style.diameter_m) : std::max(18.0f, style.diameter_m * 14.0f);
    const Vec2 p0 = ctx.toScreenPx(Vec2{c.x - r, c.y - r});
    const Vec2 p1 = ctx.toScreenPx(Vec2{c.x + r, c.y - r});
    const Vec2 p2 = ctx.toScreenPx(Vec2{c.x + r, c.y + r});
    const Vec2 p3 = ctx.toScreenPx(Vec2{c.x - r, c.y + r});
    const float min_x = std::min({p0.x, p1.x, p2.x, p3.x});
    const float max_x = std::max({p0.x, p1.x, p2.x, p3.x});
    const float min_y = std::min({p0.y, p1.y, p2.y, p3.y});
    const float max_y = std::max({p0.y, p1.y, p2.y, p3.y});
    return RectF{min_x, min_y, std::max(1.0f, max_x - min_x), std::max(1.0f, max_y - min_y)};
}

std::vector<Vec2> PlayerRingObject::getControlHandles(const EvaluationContext& ctx) const {
    const Vec2 c = resolvedCenter(ctx);
    const float r = ctx.has3DHomography() ? (0.5f * style.diameter_m) : std::max(18.0f, style.diameter_m * 14.0f);
    return {c, Vec2{c.x + r, c.y}};
}

void PlayerRingObject::setControlHandle(int index, Vec2 pos, const EvaluationContext& ctx) {
    if (index == 0) {
        center = pos;
        linked_entity_id.clear();
    } else if (index == 1) {
        const Vec2 c = resolvedCenter(ctx);
        const float new_r = std::hypot(pos.x - c.x, pos.y - c.y);
        if (ctx.has3DHomography()) {
            style.diameter_m = std::clamp(2.0f * new_r, 0.4f, 30.0f);
        } else {
            style.diameter_m = std::clamp(new_r / 14.0f, 0.4f, 30.0f);
        }
    }
}

bool PlayerRingObject::hitTestScreen(
    Vec2 mouse_px,
    const EvaluationContext& ctx,
    float tolerance_px
) const {
    const RectF b = screenBounds(ctx);
    return mouse_px.x >= (b.x - tolerance_px) &&
           mouse_px.x <= (b.x + b.w + tolerance_px) &&
           mouse_px.y >= (b.y - tolerance_px) &&
           mouse_px.y <= (b.y + b.h + tolerance_px);
}

void PlayerRingObject::buildRenderCommands(
    int64_t scene_time_ms,
    const EvaluationContext& ctx,
    std::vector<RenderCommand>& out_cmds
) const {
    if (!is_visible) {
        return;
    }
    const AnimationState anim = evaluateAnimation(scene_time_ms);
    if (!anim.active || anim.alpha <= 0.001f) {
        return;
    }

    const Vec2 c = resolvedCenter(ctx);
    const bool use_3d = ctx.has3DHomography();
    const float base_r = use_3d ? (0.5f * style.diameter_m) : std::max(18.0f, style.diameter_m * 14.0f);
    const float r = base_r * (0.75f + 0.25f * anim.draw_progress);

    RenderCommand cmd;
    cmd.shape_type = 0; // SDF ring
    cmd.use_homography = use_3d;
    cmd.use_turf_key = style.turf_keying;
    cmd.primary_color = ColorRgba::fromHex(style.primary_color, 1.0f);
    cmd.fill_color = ColorRgba::fromHex(style.fill_color, style.fill_enabled ? 0.25f : 0.0f);
    cmd.opacity = style.opacity * anim.alpha;
    cmd.anim_progress = anim.draw_progress;
    cmd.stroke_ratio = std::clamp(style.stroke_width_m / std::max(0.2f, style.diameter_m * 0.5f), 0.05f, 0.35f);

    const RenderMeshVertex v0{c.x - r, c.y - r, -1.0f, -1.0f};
    const RenderMeshVertex v1{c.x + r, c.y - r,  1.0f, -1.0f};
    const RenderMeshVertex v2{c.x + r, c.y + r,  1.0f,  1.0f};
    const RenderMeshVertex v3{c.x - r, c.y + r, -1.0f,  1.0f};
    cmd.vertices = {v0, v1, v2, v0, v2, v3};

    if (!jersey_number.empty() || !position_label.empty()) {
        cmd.overlay_text = !jersey_number.empty()
            ? (position_label.empty() ? ("#" + jersey_number) : ("#" + jersey_number + " " + position_label))
            : position_label;
        cmd.overlay_anchor_px = ctx.toScreenPx(c);
    }

    out_cmds.push_back(std::move(cmd));
}

} // namespace replaylark::telestration
