#include "telestration/objects/ArrowPathObject.hpp"

#include <algorithm>
#include <cmath>

namespace replaylark::telestration {

namespace {

float pointToSegmentDistSq(Vec2 p, Vec2 a, Vec2 b) noexcept {
    const float vx = b.x - a.x;
    const float vy = b.y - a.y;
    const float len2 = vx * vx + vy * vy;
    if (len2 < 1e-6f) {
        const float dx = p.x - a.x;
        const float dy = p.y - a.y;
        return dx * dx + dy * dy;
    }
    const float t = std::clamp(((p.x - a.x) * vx + (p.y - a.y) * vy) / len2, 0.0f, 1.0f);
    const float px = a.x + t * vx;
    const float py = a.y + t * vy;
    return (p.x - px) * (p.x - px) + (p.y - py) * (p.y - py);
}

} // namespace

ArrowPathObject::ArrowPathObject()
    : GraphicObject(GraphicObjectType::ArrowPath) {
    style.primary_color = "#FFD166";
    style.fill_color = "#FFD166";
    style.opacity = 0.95f;
    style.stroke_width_m = 0.24f;
    style.dashed = false;
    style.turf_keying = true;
}

Vec2 ArrowPathObject::evaluateCurve(float t) const noexcept {
    const float u = std::clamp(t, 0.0f, 1.0f);
    if (!control_pt.has_value()) {
        return Vec2{
            start_pt.x + u * (end_pt.x - start_pt.x),
            start_pt.y + u * (end_pt.y - start_pt.y)
        };
    }
    const float inv = 1.0f - u;
    return Vec2{
        inv * inv * start_pt.x + 2.0f * inv * u * control_pt->x + u * u * end_pt.x,
        inv * inv * start_pt.y + 2.0f * inv * u * control_pt->y + u * u * end_pt.y
    };
}

std::unique_ptr<GraphicObject> ArrowPathObject::clone(const std::string& new_id) const {
    auto copy = std::make_unique<ArrowPathObject>();
    copyBaseTo(*copy, new_id);
    copy->start_pt = start_pt;
    copy->end_pt = end_pt;
    copy->control_pt = control_pt;
    copy->head_size_m = head_size_m;
    return copy;
}

void ArrowPathObject::offsetPosition(Vec2 delta) {
    start_pt.x += delta.x;
    start_pt.y += delta.y;
    end_pt.x += delta.x;
    end_pt.y += delta.y;
    if (control_pt.has_value()) {
        control_pt->x += delta.x;
        control_pt->y += delta.y;
    }
}

nlohmann::json ArrowPathObject::serializeGeometry() const {
    nlohmann::json j = {
        {"start_pt", {start_pt.x, start_pt.y}},
        {"end_pt", {end_pt.x, end_pt.y}},
        {"head_size_m", head_size_m}
    };
    if (control_pt.has_value()) {
        j["control_pt"] = {control_pt->x, control_pt->y};
    }
    return j;
}

bool ArrowPathObject::deserializeGeometry(const nlohmann::json& j) {
    if (!j.is_object()) {
        return false;
    }
    if (j.contains("start_pt") && j["start_pt"].is_array() && j["start_pt"].size() == 2) {
        start_pt = Vec2{j["start_pt"][0].get<float>(), j["start_pt"][1].get<float>()};
    }
    if (j.contains("end_pt") && j["end_pt"].is_array() && j["end_pt"].size() == 2) {
        end_pt = Vec2{j["end_pt"][0].get<float>(), j["end_pt"][1].get<float>()};
    }
    if (j.contains("control_pt") && j["control_pt"].is_array() && j["control_pt"].size() == 2) {
        control_pt = Vec2{j["control_pt"][0].get<float>(), j["control_pt"][1].get<float>()};
    } else {
        control_pt.reset();
    }
    head_size_m = j.value("head_size_m", 1.15f);
    return true;
}

RectF ArrowPathObject::screenBounds(const EvaluationContext& ctx) const {
    float min_x = 1e9f, min_y = 1e9f, max_x = -1e9f, max_y = -1e9f;
    constexpr int kSamples = 12;
    for (int i = 0; i <= kSamples; ++i) {
        const Vec2 p = ctx.toScreenPx(evaluateCurve(static_cast<float>(i) / static_cast<float>(kSamples)));
        min_x = std::min(min_x, p.x);
        min_y = std::min(min_y, p.y);
        max_x = std::max(max_x, p.x);
        max_y = std::max(max_y, p.y);
    }
    return RectF{min_x, min_y, std::max(1.0f, max_x - min_x), std::max(1.0f, max_y - min_y)};
}

std::vector<Vec2> ArrowPathObject::getControlHandles(const EvaluationContext& /*ctx*/) const {
    if (control_pt.has_value()) {
        return {start_pt, end_pt, *control_pt};
    }
    return {start_pt, end_pt};
}

void ArrowPathObject::setControlHandle(int index, Vec2 pos, const EvaluationContext& /*ctx*/) {
    if (index == 0) {
        start_pt = pos;
    } else if (index == 1) {
        end_pt = pos;
    } else if (index == 2) {
        control_pt = pos;
    }
}

std::optional<Vec2> ArrowPathObject::getMidpointPromoHandle(const EvaluationContext& /*ctx*/) const {
    if (control_pt.has_value()) {
        return std::nullopt;
    }
    return Vec2{0.5f * (start_pt.x + end_pt.x), 0.5f * (start_pt.y + end_pt.y)};
}

int ArrowPathObject::promoteMidpointHandle(Vec2 pos, const EvaluationContext& /*ctx*/) {
    control_pt = pos;
    return 2;
}

bool ArrowPathObject::hitTestScreen(
    Vec2 mouse_px,
    const EvaluationContext& ctx,
    float tolerance_px
) const {
    const float tol2 = tolerance_px * tolerance_px;
    constexpr int kSegs = 12;
    Vec2 prev = ctx.toScreenPx(evaluateCurve(0.0f));
    for (int i = 1; i <= kSegs; ++i) {
        const Vec2 curr = ctx.toScreenPx(evaluateCurve(static_cast<float>(i) / static_cast<float>(kSegs)));
        if (pointToSegmentDistSq(mouse_px, prev, curr) <= tol2) {
            return true;
        }
        prev = curr;
    }
    return false;
}

void ArrowPathObject::buildRenderCommands(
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
    const float half_w = use_3d ? (0.5f * style.stroke_width_m) : std::max(2.0f, style.stroke_width_m * 16.0f);
    const float head_len = use_3d ? head_size_m : std::max(10.0f, head_size_m * 14.0f);

    constexpr int kSegs = 16;
    const float max_t = anim.draw_progress;

    RenderCommand cmd;
    cmd.shape_type = style.dashed ? 3 : 1;
    cmd.use_homography = use_3d;
    cmd.use_turf_key = style.turf_keying;
    cmd.primary_color = ColorRgba::fromHex(style.primary_color, 1.0f);
    cmd.fill_color = cmd.primary_color;
    cmd.opacity = style.opacity * anim.alpha;
    cmd.anim_progress = anim.draw_progress;
    cmd.dashed = style.dashed;

    float accum_len = 0.0f;
    Vec2 prev = evaluateCurve(0.0f);
    Vec2 last_dir{1.0f, 0.0f};
    Vec2 tip = prev;

    for (int i = 1; i <= kSegs; ++i) {
        const float t = max_t * (static_cast<float>(i) / static_cast<float>(kSegs));
        const Vec2 curr = evaluateCurve(t);
        const float dx = curr.x - prev.x;
        const float dy = curr.y - prev.y;
        const float seg_len = std::hypot(dx, dy);
        if (seg_len > 1e-4f) {
            const float nx = -dy / seg_len;
            const float ny = dx / seg_len;
            const float u0 = accum_len;
            const float u1 = accum_len + seg_len;

            const RenderMeshVertex a{prev.x + nx * half_w, prev.y + ny * half_w, u0, -1.0f};
            const RenderMeshVertex b{prev.x - nx * half_w, prev.y - ny * half_w, u0,  1.0f};
            const RenderMeshVertex c{curr.x - nx * half_w, curr.y - ny * half_w, u1,  1.0f};
            const RenderMeshVertex d{curr.x + nx * half_w, curr.y + ny * half_w, u1, -1.0f};
            cmd.vertices.insert(cmd.vertices.end(), {a, b, c, a, c, d});

            accum_len = u1;
            last_dir = Vec2{dx / seg_len, dy / seg_len};
            tip = curr;
        }
        prev = curr;
    }

    // Animated arrowhead triangle at tip.
    const Vec2 perp{-last_dir.y, last_dir.x};
    const Vec2 base{tip.x - last_dir.x * head_len, tip.y - last_dir.y * head_len};
    const float head_half_w = head_len * 0.55f;
    cmd.vertices.push_back(RenderMeshVertex{tip.x, tip.y, 0.0f, 0.0f});
    cmd.vertices.push_back(RenderMeshVertex{base.x + perp.x * head_half_w, base.y + perp.y * head_half_w, 0.0f, 0.0f});
    cmd.vertices.push_back(RenderMeshVertex{base.x - perp.x * head_half_w, base.y - perp.y * head_half_w, 0.0f, 0.0f});

    if (!cmd.vertices.empty()) {
        out_cmds.push_back(std::move(cmd));
    }
}

} // namespace replaylark::telestration
