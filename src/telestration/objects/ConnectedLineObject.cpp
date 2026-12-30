#include "telestration/objects/ConnectedLineObject.hpp"

#include <algorithm>
#include <cmath>

namespace replaylark::telestration {

ConnectedLineObject::ConnectedLineObject()
    : GraphicObject(GraphicObjectType::ConnectedLine) {
    style.primary_color = "#4CC9F0";
    style.fill_color = "#4CC9F0";
    style.opacity = 0.90f;
    style.stroke_width_m = 0.16f;
    style.dashed = false;
    style.turf_keying = true;

    nodes = {
        {Vec2{30.0f, 16.0f}, ""},
        {Vec2{31.0f, 28.0f}, ""},
        {Vec2{31.0f, 40.0f}, ""},
        {Vec2{30.0f, 52.0f}, ""}
    };
}

std::vector<Vec2> ConnectedLineObject::resolvedPoints(const EvaluationContext& ctx) const {
    std::vector<Vec2> out;
    out.reserve(nodes.size());
    for (const auto& n : nodes) {
        Vec2 pt = n.position;
        if (!n.linked_entity_id.empty() && ctx.entity_foot_resolver) {
            if (const auto foot = ctx.entity_foot_resolver(n.linked_entity_id); foot.has_value()) {
                if (ctx.has3DHomography()) {
                    if (const auto p = ctx.screenToPitch(*foot); p.has_value()) {
                        pt = *p;
                    }
                } else {
                    pt = *foot;
                }
            }
        }
        out.push_back(pt);
    }
    return out;
}

std::unique_ptr<GraphicObject> ConnectedLineObject::clone(const std::string& new_id) const {
    auto copy = std::make_unique<ConnectedLineObject>();
    copyBaseTo(*copy, new_id);
    copy->nodes = nodes;
    return copy;
}

void ConnectedLineObject::offsetPosition(Vec2 delta) {
    for (auto& n : nodes) {
        n.position.x += delta.x;
        n.position.y += delta.y;
    }
}

nlohmann::json ConnectedLineObject::serializeGeometry() const {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& n : nodes) {
        arr.push_back({
            {"x", n.position.x},
            {"y", n.position.y},
            {"linked_entity_id", n.linked_entity_id}
        });
    }
    return nlohmann::json{
        {"subtype", "connected_line"},
        {"nodes", arr}
    };
}

bool ConnectedLineObject::deserializeGeometry(const nlohmann::json& j) {
    if (!j.is_object() || !j.contains("nodes") || !j["nodes"].is_array()) {
        return false;
    }
    std::vector<ConnectedNode> loaded;
    for (const auto& item : j["nodes"]) {
        if (!item.is_object()) {
            continue;
        }
        ConnectedNode n;
        n.position.x = item.value("x", 0.0f);
        n.position.y = item.value("y", 0.0f);
        n.linked_entity_id = item.value("linked_entity_id", std::string{});
        loaded.push_back(std::move(n));
    }
    if (loaded.size() >= 2) {
        nodes = std::move(loaded);
    }
    return true;
}

RectF ConnectedLineObject::screenBounds(const EvaluationContext& ctx) const {
    const auto pts = resolvedPoints(ctx);
    if (pts.empty()) {
        return RectF{};
    }
    float min_x = 1e9f, min_y = 1e9f, max_x = -1e9f, max_y = -1e9f;
    for (const auto& p : pts) {
        const Vec2 s = ctx.toScreenPx(p);
        min_x = std::min(min_x, s.x);
        min_y = std::min(min_y, s.y);
        max_x = std::max(max_x, s.x);
        max_y = std::max(max_y, s.y);
    }
    return RectF{min_x, min_y, std::max(1.0f, max_x - min_x), std::max(1.0f, max_y - min_y)};
}

std::vector<Vec2> ConnectedLineObject::getControlHandles(const EvaluationContext& ctx) const {
    return resolvedPoints(ctx);
}

void ConnectedLineObject::setControlHandle(int index, Vec2 pos, const EvaluationContext& /*ctx*/) {
    if (index >= 0 && static_cast<size_t>(index) < nodes.size()) {
        nodes[static_cast<size_t>(index)].position = pos;
        nodes[static_cast<size_t>(index)].linked_entity_id.clear();
    }
}

bool ConnectedLineObject::hitTestScreen(
    Vec2 mouse_px,
    const EvaluationContext& ctx,
    float tolerance_px
) const {
    const auto pts = resolvedPoints(ctx);
    if (pts.size() < 2) {
        return false;
    }
    for (size_t i = 0; i + 1 < pts.size(); ++i) {
        const Vec2 a = ctx.toScreenPx(pts[i]);
        const Vec2 b = ctx.toScreenPx(pts[i + 1]);
        const float vx = b.x - a.x;
        const float vy = b.y - a.y;
        const float len2 = vx * vx + vy * vy;
        float dist = 1e9f;
        if (len2 < 1e-6f) {
            dist = std::hypot(mouse_px.x - a.x, mouse_px.y - a.y);
        } else {
            const float t = std::clamp(((mouse_px.x - a.x) * vx + (mouse_px.y - a.y) * vy) / len2, 0.0f, 1.0f);
            dist = std::hypot(mouse_px.x - (a.x + t * vx), mouse_px.y - (a.y + t * vy));
        }
        if (dist <= tolerance_px) {
            return true;
        }
    }
    return false;
}

void ConnectedLineObject::buildRenderCommands(
    int64_t scene_time_ms,
    const EvaluationContext& ctx,
    std::vector<RenderCommand>& out_cmds
) const {
    if (!is_visible || nodes.size() < 2) {
        return;
    }
    const AnimationState anim = evaluateAnimation(scene_time_ms);
    if (!anim.active || anim.alpha <= 0.001f || anim.draw_progress <= 0.01f) {
        return;
    }

    const auto pts = resolvedPoints(ctx);
    const bool use_3d = ctx.has3DHomography();
    const float half_w = use_3d ? (0.5f * style.stroke_width_m) : std::max(1.5f, style.stroke_width_m * 14.0f);

    float total_len = 0.0f;
    for (size_t i = 0; i + 1 < pts.size(); ++i) {
        total_len += std::hypot(pts[i + 1].x - pts[i].x, pts[i + 1].y - pts[i].y);
    }
    if (total_len < 1e-4f) {
        return;
    }
    const float target_len = total_len * anim.draw_progress;

    RenderCommand cmd;
    cmd.shape_type = style.dashed ? 3 : 1;
    cmd.use_homography = use_3d;
    cmd.use_turf_key = style.turf_keying;
    cmd.primary_color = ColorRgba::fromHex(style.primary_color, 1.0f);
    cmd.fill_color = cmd.primary_color;
    cmd.opacity = style.opacity * anim.alpha;
    cmd.anim_progress = anim.draw_progress;
    cmd.dashed = style.dashed;

    float accum = 0.0f;
    for (size_t i = 0; i + 1 < pts.size() && accum < target_len; ++i) {
        const Vec2 a = pts[i];
        Vec2 b = pts[i + 1];
        const float dx = b.x - a.x;
        const float dy = b.y - a.y;
        const float seg_len = std::hypot(dx, dy);
        if (seg_len < 1e-4f) {
            continue;
        }
        float drawn_len = seg_len;
        if (accum + seg_len > target_len) {
            const float frac = (target_len - accum) / seg_len;
            b.x = a.x + dx * frac;
            b.y = a.y + dy * frac;
            drawn_len = target_len - accum;
        }

        const float nx = -dy / seg_len;
        const float ny = dx / seg_len;
        const RenderMeshVertex v0{a.x + nx * half_w, a.y + ny * half_w, accum, -1.0f};
        const RenderMeshVertex v1{a.x - nx * half_w, a.y - ny * half_w, accum,  1.0f};
        const RenderMeshVertex v2{b.x - nx * half_w, b.y - ny * half_w, accum + drawn_len,  1.0f};
        const RenderMeshVertex v3{b.x + nx * half_w, b.y + ny * half_w, accum + drawn_len, -1.0f};
        cmd.vertices.insert(cmd.vertices.end(), {v0, v1, v2, v0, v2, v3});
        accum += drawn_len;
    }

    if (!cmd.vertices.empty()) {
        out_cmds.push_back(std::move(cmd));
    }
}

} // namespace replaylark::telestration
