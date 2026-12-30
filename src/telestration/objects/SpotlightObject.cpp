#include "telestration/objects/SpotlightObject.hpp"

#include <algorithm>
#include <cmath>

namespace replaylark::telestration {

SpotlightObject::SpotlightObject()
    : GraphicObject(GraphicObjectType::Spotlight) {
    style.primary_color = "#FFE49E";
    style.fill_color = "#FFF4D2";
    style.fill_enabled = true;
    style.opacity = 0.38f;
    style.diameter_m = 2.6f;
    style.cutoff = 0.35f;
    style.height_m = 4.2f;
    style.turf_keying = false; // Vertical light cone overlays player.
}

Vec2 SpotlightObject::resolvedCenter(const EvaluationContext& ctx) const noexcept {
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

std::unique_ptr<GraphicObject> SpotlightObject::clone(const std::string& new_id) const {
    auto copy = std::make_unique<SpotlightObject>();
    copyBaseTo(*copy, new_id);
    copy->center = center;
    return copy;
}

void SpotlightObject::offsetPosition(Vec2 delta) {
    center.x += delta.x;
    center.y += delta.y;
}

nlohmann::json SpotlightObject::serializeGeometry() const {
    return nlohmann::json{
        {"center", {center.x, center.y}}
    };
}

bool SpotlightObject::deserializeGeometry(const nlohmann::json& j) {
    if (!j.is_object()) {
        return false;
    }
    if (j.contains("center") && j["center"].is_array() && j["center"].size() == 2) {
        center.x = j["center"][0].get<float>();
        center.y = j["center"][1].get<float>();
    }
    return true;
}

RectF SpotlightObject::screenBounds(const EvaluationContext& ctx) const {
    const Vec2 foot_px = ctx.toScreenPx(resolvedCenter(ctx));
    const float half_w = std::max(24.0f, style.diameter_m * 16.0f);
    const float cone_h = std::max(60.0f, style.height_m * 36.0f);
    return RectF{foot_px.x - half_w, foot_px.y - cone_h, half_w * 2.0f, cone_h};
}

std::vector<Vec2> SpotlightObject::getControlHandles(const EvaluationContext& ctx) const {
    const Vec2 c = resolvedCenter(ctx);
    const float r = ctx.has3DHomography() ? (0.5f * style.diameter_m) : std::max(22.0f, style.diameter_m * 15.0f);
    return {c, Vec2{c.x + r, c.y}};
}

void SpotlightObject::setControlHandle(int index, Vec2 pos, const EvaluationContext& ctx) {
    if (index == 0) {
        center = pos;
        linked_entity_id.clear();
    } else if (index == 1) {
        const Vec2 c = resolvedCenter(ctx);
        const float new_r = std::hypot(pos.x - c.x, pos.y - c.y);
        if (ctx.has3DHomography()) {
            style.diameter_m = std::clamp(2.0f * new_r, 0.4f, 30.0f);
        } else {
            style.diameter_m = std::clamp(new_r / 15.0f, 0.4f, 30.0f);
        }
    }
}

bool SpotlightObject::hitTestScreen(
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

void SpotlightObject::buildRenderCommands(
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
    const Vec2 foot_px = ctx.toScreenPx(c);

    // Estimate local screen-space pixel radius from homography when in 3D mode.
    float half_w_px = std::max(22.0f, style.diameter_m * 15.0f);
    if (ctx.has3DHomography()) {
        const Vec2 edge_px = ctx.toScreenPx(Vec2{c.x + 0.5f * style.diameter_m, c.y});
        half_w_px = std::clamp(std::hypot(edge_px.x - foot_px.x, edge_px.y - foot_px.y), 16.0f, 180.0f);
    }
    const float cone_h_px = std::clamp(half_w_px * (style.height_m / std::max(0.5f, style.diameter_m * 0.5f)), 48.0f, static_cast<float>(ctx.video_height));
    const float top_half_w_px = half_w_px * 0.55f;

    // Perspective vertical light cone rendered in screen space over the player's foot anchor.
    RenderCommand cmd;
    cmd.shape_type = 2; // Spotlight vertical light cone
    cmd.use_homography = false;
    cmd.use_turf_key = false;
    cmd.primary_color = ColorRgba::fromHex(style.primary_color, 1.0f);
    cmd.fill_color = ColorRgba::fromHex(style.fill_color, 1.0f);
    cmd.opacity = style.opacity * anim.alpha;
    cmd.anim_progress = anim.draw_progress;
    cmd.cutoff = style.cutoff;

    const float top_y = foot_px.y - cone_h_px;
    const RenderMeshVertex tl{foot_px.x - top_half_w_px, top_y,     -1.0f, 1.0f};
    const RenderMeshVertex tr{foot_px.x + top_half_w_px, top_y,      1.0f, 1.0f};
    const RenderMeshVertex br{foot_px.x + half_w_px,     foot_px.y,  1.0f, 0.0f};
    const RenderMeshVertex bl{foot_px.x - half_w_px,     foot_px.y, -1.0f, 0.0f};
    cmd.vertices = {tl, tr, br, tl, br, bl};

    out_cmds.push_back(std::move(cmd));
}

} // namespace replaylark::telestration
