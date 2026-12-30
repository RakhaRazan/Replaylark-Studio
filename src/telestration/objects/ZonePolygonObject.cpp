#include "telestration/objects/ZonePolygonObject.hpp"

#include <algorithm>
#include <cmath>

namespace replaylark::telestration {

namespace {

bool pointInPolygon(Vec2 p, const std::vector<Vec2>& poly) noexcept {
    const size_t n = poly.size();
    if (n < 3) {
        return false;
    }
    bool inside = false;
    for (size_t i = 0, j = n - 1; i < n; j = i++) {
        const bool intersect =
            ((poly[i].y > p.y) != (poly[j].y > p.y)) &&
            (p.x < (poly[j].x - poly[i].x) * (p.y - poly[i].y) / ((poly[j].y - poly[i].y) + 1e-6f) + poly[i].x);
        if (intersect) {
            inside = !inside;
        }
    }
    return inside;
}

} // namespace

ZonePolygonObject::ZonePolygonObject()
    : GraphicObject(GraphicObjectType::ZonePolygon) {
    style.primary_color = "#5B4CE6";
    style.fill_color = "#5B4CE6";
    style.fill_enabled = true;
    style.opacity = 0.30f;
    style.stroke_width_m = 0.16f;
    style.dashed = true;
    style.turf_keying = true;

    points = {
        {68.0f, 18.0f},
        {86.0f, 18.0f},
        {86.0f, 50.0f},
        {68.0f, 50.0f}
    };
}

std::unique_ptr<GraphicObject> ZonePolygonObject::clone(const std::string& new_id) const {
    auto copy = std::make_unique<ZonePolygonObject>();
    copyBaseTo(*copy, new_id);
    copy->points = points;
    return copy;
}

void ZonePolygonObject::offsetPosition(Vec2 delta) {
    for (auto& p : points) {
        p.x += delta.x;
        p.y += delta.y;
    }
}

nlohmann::json ZonePolygonObject::serializeGeometry() const {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& p : points) {
        arr.push_back({p.x, p.y});
    }
    return nlohmann::json{{"points", arr}};
}

bool ZonePolygonObject::deserializeGeometry(const nlohmann::json& j) {
    if (!j.is_object() || !j.contains("points") || !j["points"].is_array()) {
        return false;
    }
    std::vector<Vec2> loaded;
    for (const auto& item : j["points"]) {
        if (item.is_array() && item.size() == 2) {
            loaded.push_back(Vec2{item[0].get<float>(), item[1].get<float>()});
        }
    }
    if (loaded.size() >= 3) {
        points = std::move(loaded);
    }
    return true;
}

RectF ZonePolygonObject::screenBounds(const EvaluationContext& ctx) const {
    if (points.empty()) {
        return RectF{};
    }
    float min_x = 1e9f, min_y = 1e9f, max_x = -1e9f, max_y = -1e9f;
    for (const auto& pt : points) {
        const Vec2 s = ctx.toScreenPx(pt);
        min_x = std::min(min_x, s.x);
        min_y = std::min(min_y, s.y);
        max_x = std::max(max_x, s.x);
        max_y = std::max(max_y, s.y);
    }
    return RectF{min_x, min_y, std::max(1.0f, max_x - min_x), std::max(1.0f, max_y - min_y)};
}

std::vector<Vec2> ZonePolygonObject::getControlHandles(const EvaluationContext& /*ctx*/) const {
    return points;
}

void ZonePolygonObject::setControlHandle(int index, Vec2 pos, const EvaluationContext& /*ctx*/) {
    if (index >= 0 && static_cast<size_t>(index) < points.size()) {
        points[static_cast<size_t>(index)] = pos;
    }
}

bool ZonePolygonObject::hitTestScreen(
    Vec2 mouse_px,
    const EvaluationContext& ctx,
    float tolerance_px
) const {
    std::vector<Vec2> poly_px;
    poly_px.reserve(points.size());
    for (const auto& pt : points) {
        poly_px.push_back(ctx.toScreenPx(pt));
    }
    if (pointInPolygon(mouse_px, poly_px)) {
        return true;
    }
    const RectF b = screenBounds(ctx);
    return mouse_px.x >= (b.x - tolerance_px) &&
           mouse_px.x <= (b.x + b.w + tolerance_px) &&
           mouse_px.y >= (b.y - tolerance_px) &&
           mouse_px.y <= (b.y + b.h + tolerance_px) &&
           false;
}

void ZonePolygonObject::buildRenderCommands(
    int64_t scene_time_ms,
    const EvaluationContext& ctx,
    std::vector<RenderCommand>& out_cmds
) const {
    if (!is_visible || points.size() < 3) {
        return;
    }
    const AnimationState anim = evaluateAnimation(scene_time_ms);
    if (!anim.active || anim.alpha <= 0.001f) {
        return;
    }

    const bool use_3d = ctx.has3DHomography();

    // 1. Shaded interior fill (triangle fan from centroid).
    if (style.fill_enabled) {
        Vec2 centroid{0.0f, 0.0f};
        for (const auto& p : points) {
            centroid.x += p.x;
            centroid.y += p.y;
        }
        centroid.x /= static_cast<float>(points.size());
        centroid.y /= static_cast<float>(points.size());

        RenderCommand fill_cmd;
        fill_cmd.shape_type = 1;
        fill_cmd.use_homography = use_3d;
        fill_cmd.use_turf_key = style.turf_keying;
        fill_cmd.primary_color = ColorRgba::fromHex(style.fill_color, 1.0f);
        fill_cmd.fill_color = fill_cmd.primary_color;
        fill_cmd.opacity = style.opacity * anim.alpha;
        fill_cmd.anim_progress = anim.draw_progress;

        for (size_t i = 0; i < points.size(); ++i) {
            const Vec2& a = points[i];
            const Vec2& b = points[(i + 1) % points.size()];
            fill_cmd.vertices.push_back(RenderMeshVertex{centroid.x, centroid.y, 0.0f, 0.0f});
            fill_cmd.vertices.push_back(RenderMeshVertex{a.x, a.y, 0.0f, 0.0f});
            fill_cmd.vertices.push_back(RenderMeshVertex{b.x, b.y, 0.0f, 0.0f});
        }
        out_cmds.push_back(std::move(fill_cmd));
    }

    // 2. Crisp perimeter border.
    const float half_w = use_3d ? (0.5f * style.stroke_width_m) : std::max(1.5f, style.stroke_width_m * 14.0f);
    RenderCommand border_cmd;
    border_cmd.shape_type = style.dashed ? 3 : 1;
    border_cmd.use_homography = use_3d;
    border_cmd.use_turf_key = style.turf_keying;
    border_cmd.primary_color = ColorRgba::fromHex(style.primary_color, 1.0f);
    border_cmd.fill_color = border_cmd.primary_color;
    border_cmd.opacity = std::min(1.0f, (style.opacity + 0.45f) * anim.alpha);
    border_cmd.anim_progress = anim.draw_progress;
    border_cmd.dashed = style.dashed;

    float accum = 0.0f;
    for (size_t i = 0; i < points.size(); ++i) {
        const Vec2& p0 = points[i];
        const Vec2& p1 = points[(i + 1) % points.size()];
        const float dx = p1.x - p0.x;
        const float dy = p1.y - p0.y;
        const float len = std::hypot(dx, dy);
        if (len < 1e-4f) {
            continue;
        }
        const float nx = -dy / len;
        const float ny = dx / len;
        const RenderMeshVertex v0{p0.x + nx * half_w, p0.y + ny * half_w, accum, -1.0f};
        const RenderMeshVertex v1{p0.x - nx * half_w, p0.y - ny * half_w, accum,  1.0f};
        const RenderMeshVertex v2{p1.x - nx * half_w, p1.y - ny * half_w, accum + len,  1.0f};
        const RenderMeshVertex v3{p1.x + nx * half_w, p1.y + ny * half_w, accum + len, -1.0f};
        border_cmd.vertices.insert(border_cmd.vertices.end(), {v0, v1, v2, v0, v2, v3});
        accum += len;
    }

    if (!border_cmd.vertices.empty()) {
        out_cmds.push_back(std::move(border_cmd));
    }
}

} // namespace replaylark::telestration
