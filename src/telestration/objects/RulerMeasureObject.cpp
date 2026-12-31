#include "telestration/objects/RulerMeasureObject.hpp"

#include "core/LocalizationManager.hpp"

#include <algorithm>
#include <cmath>

namespace replaylark::telestration {

RulerMeasureObject::RulerMeasureObject()
    : GraphicObject(GraphicObjectType::RulerMeasure) {
    style.primary_color = "#FFFFFF";
    style.fill_color = "#0F1012";
    style.opacity = 0.96f;
    style.stroke_width_m = 0.22f;
    style.text_bg_enabled = true;
    style.turf_keying = true;
}

Vec2 RulerMeasureObject::resolvedPointA(const EvaluationContext& ctx) const noexcept {
    if (!linked_entity_a.empty() && ctx.entity_foot_resolver) {
        if (const auto foot = ctx.entity_foot_resolver(linked_entity_a); foot.has_value()) {
            if (ctx.has3DHomography()) {
                if (const auto p = ctx.screenToPitch(*foot); p.has_value()) {
                    return *p;
                }
            } else {
                return *foot;
            }
        }
    }
    return point_a;
}

Vec2 RulerMeasureObject::resolvedPointB(const EvaluationContext& ctx) const noexcept {
    if (!linked_entity_b.empty() && ctx.entity_foot_resolver) {
        if (const auto foot = ctx.entity_foot_resolver(linked_entity_b); foot.has_value()) {
            if (ctx.has3DHomography()) {
                if (const auto p = ctx.screenToPitch(*foot); p.has_value()) {
                    return *p;
                }
            } else {
                return *foot;
            }
        }
    }
    return point_b;
}

float RulerMeasureObject::distanceMeters(const EvaluationContext& ctx) const noexcept {
    if (!ctx.has3DHomography()) {
        return 0.0f;
    }
    return vision::PitchModel::distanceMeters(resolvedPointA(ctx), resolvedPointB(ctx));
}

std::string RulerMeasureObject::formattedLabel(const EvaluationContext& ctx) const {
    if (!custom_text_override.empty()) {
        return custom_text_override;
    }
    if (!ctx.has3DHomography()) {
        const Vec2 a = resolvedPointA(ctx);
        const Vec2 b = resolvedPointB(ctx);
        const int dist_px = std::max(1, static_cast<int>(std::lround(std::hypot(b.x - a.x, b.y - a.y))));
        return std::to_string(dist_px) + " px";
    }
    const double meters = static_cast<double>(distanceMeters(ctx));
    // Clamp unrealistic distances from skewed homographies (FIFA pitch diagonal <= ~125 m).
    if (!std::isfinite(meters) || meters <= 0.01 || meters > 150.0) {
        const Vec2 a_px = ctx.toScreenPx(resolvedPointA(ctx));
        const Vec2 b_px = ctx.toScreenPx(resolvedPointB(ctx));
        const int dist_px = std::max(1, static_cast<int>(std::lround(std::hypot(b_px.x - a_px.x, b_px.y - a_px.y))));
        return std::to_string(dist_px) + " px";
    }
    return LocalizationManager::formatDistance(meters, ctx.unit_system);
}

std::unique_ptr<GraphicObject> RulerMeasureObject::clone(const std::string& new_id) const {
    auto copy = std::make_unique<RulerMeasureObject>();
    copyBaseTo(*copy, new_id);
    copy->point_a = point_a;
    copy->point_b = point_b;
    copy->linked_entity_a = linked_entity_a;
    copy->linked_entity_b = linked_entity_b;
    copy->custom_text_override = custom_text_override;
    return copy;
}

void RulerMeasureObject::offsetPosition(Vec2 delta) {
    point_a.x += delta.x;
    point_a.y += delta.y;
    point_b.x += delta.x;
    point_b.y += delta.y;
}

nlohmann::json RulerMeasureObject::serializeGeometry() const {
    return nlohmann::json{
        {"point_a", {point_a.x, point_a.y}},
        {"point_b", {point_b.x, point_b.y}},
        {"linked_entity_a", linked_entity_a},
        {"linked_entity_b", linked_entity_b},
        {"custom_text_override", custom_text_override}
    };
}

bool RulerMeasureObject::deserializeGeometry(const nlohmann::json& j) {
    if (!j.is_object()) {
        return false;
    }
    if (j.contains("point_a") && j["point_a"].is_array() && j["point_a"].size() == 2) {
        point_a = Vec2{j["point_a"][0].get<float>(), j["point_a"][1].get<float>()};
    }
    if (j.contains("point_b") && j["point_b"].is_array() && j["point_b"].size() == 2) {
        point_b = Vec2{j["point_b"][0].get<float>(), j["point_b"][1].get<float>()};
    }
    linked_entity_a = j.value("linked_entity_a", std::string{});
    linked_entity_b = j.value("linked_entity_b", std::string{});
    custom_text_override = j.value("custom_text_override", std::string{});
    return true;
}

RectF RulerMeasureObject::screenBounds(const EvaluationContext& ctx) const {
    const Vec2 sa = ctx.toScreenPx(resolvedPointA(ctx));
    const Vec2 sb = ctx.toScreenPx(resolvedPointB(ctx));
    const float min_x = std::min(sa.x, sb.x);
    const float min_y = std::min(sa.y, sb.y);
    const float max_x = std::max(sa.x, sb.x);
    const float max_y = std::max(sa.y, sb.y);
    return RectF{min_x, min_y, std::max(1.0f, max_x - min_x), std::max(1.0f, max_y - min_y)};
}

std::vector<Vec2> RulerMeasureObject::getControlHandles(const EvaluationContext& ctx) const {
    return {resolvedPointA(ctx), resolvedPointB(ctx)};
}

void RulerMeasureObject::setControlHandle(int index, Vec2 pos, const EvaluationContext& /*ctx*/) {
    if (index == 0) {
        point_a = pos;
        linked_entity_a.clear();
    } else if (index == 1) {
        point_b = pos;
        linked_entity_b.clear();
    }
}

bool RulerMeasureObject::hitTestScreen(
    Vec2 mouse_px,
    const EvaluationContext& ctx,
    float tolerance_px
) const {
    const Vec2 a = ctx.toScreenPx(resolvedPointA(ctx));
    const Vec2 b = ctx.toScreenPx(resolvedPointB(ctx));
    const float vx = b.x - a.x;
    const float vy = b.y - a.y;
    const float len2 = vx * vx + vy * vy;
    if (len2 < 1e-6f) {
        return std::hypot(mouse_px.x - a.x, mouse_px.y - a.y) <= tolerance_px;
    }
    const float t = std::clamp(((mouse_px.x - a.x) * vx + (mouse_px.y - a.y) * vy) / len2, 0.0f, 1.0f);
    const float px = a.x + t * vx;
    const float py = a.y + t * vy;
    return std::hypot(mouse_px.x - px, mouse_px.y - py) <= tolerance_px;
}

void RulerMeasureObject::buildRenderCommands(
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

    const Vec2 a = resolvedPointA(ctx);
    const Vec2 b_full = resolvedPointB(ctx);
    // Smooth entrance growth from point A toward point B.
    const Vec2 b{
        a.x + anim.draw_progress * (b_full.x - a.x),
        a.y + anim.draw_progress * (b_full.y - a.y)
    };

    const float dx = b.x - a.x;
    const float dy = b.y - a.y;
    const float len = std::hypot(dx, dy);
    if (len < 1e-4f) {
        return;
    }

    const bool use_3d = ctx.has3DHomography();
    const float half_w = use_3d ? (0.5f * style.stroke_width_m) : std::max(3.0f, style.stroke_width_m * 18.0f);
    const float nx = -dy / len;
    const float ny = dx / len;

    RenderCommand cmd;
    cmd.shape_type = style.dashed ? 3 : 1;
    cmd.use_homography = use_3d;
    cmd.use_turf_key = style.turf_keying;
    cmd.primary_color = ColorRgba::fromHex(style.primary_color, 1.0f);
    cmd.fill_color = cmd.primary_color;
    cmd.opacity = style.opacity * anim.alpha;
    cmd.anim_progress = anim.draw_progress;
    cmd.dashed = style.dashed;

    const RenderMeshVertex v0{a.x + nx * half_w, a.y + ny * half_w, 0.0f, -1.0f};
    const RenderMeshVertex v1{a.x - nx * half_w, a.y - ny * half_w, 0.0f,  1.0f};
    const RenderMeshVertex v2{b.x - nx * half_w, b.y - ny * half_w, len,   1.0f};
    const RenderMeshVertex v3{b.x + nx * half_w, b.y + ny * half_w, len,  -1.0f};
    cmd.vertices = {v0, v1, v2, v0, v2, v3};

    // Endpoint ticks perpendicular to ruler segment.
    const float tick_h = half_w * 3.5f;
    const float dir_x = dx / len;
    const float dir_y = dy / len;
    auto pushTick = [&](Vec2 pt) {
        const RenderMeshVertex t0{pt.x + nx * tick_h - dir_x * half_w, pt.y + ny * tick_h - dir_y * half_w, 0.0f, 0.0f};
        const RenderMeshVertex t1{pt.x - nx * tick_h - dir_x * half_w, pt.y - ny * tick_h - dir_y * half_w, 0.0f, 0.0f};
        const RenderMeshVertex t2{pt.x - nx * tick_h + dir_x * half_w, pt.y - ny * tick_h + dir_y * half_w, 0.0f, 0.0f};
        const RenderMeshVertex t3{pt.x + nx * tick_h + dir_x * half_w, pt.y + ny * tick_h + dir_y * half_w, 0.0f, 0.0f};
        cmd.vertices.insert(cmd.vertices.end(), {t0, t1, t2, t0, t2, t3});
    };
    pushTick(a);
    pushTick(b);

    const Vec2 mid{0.5f * (a.x + b.x), 0.5f * (a.y + b.y)};
    cmd.overlay_text = formattedLabel(ctx);
    cmd.overlay_anchor_px = ctx.toScreenPx(mid);
    cmd.font_size_px = 22;
    cmd.font_bold = true;
    cmd.text_color = ColorRgba{1.0f, 1.0f, 1.0f, 1.0f};
    cmd.text_bg_color = ColorRgba{15.0f / 255.0f, 16.0f / 255.0f, 18.0f / 255.0f, 0.86f};
    cmd.text_bg_enabled = true;
    cmd.text_border_enabled = true;

    out_cmds.push_back(std::move(cmd));
}

} // namespace replaylark::telestration
