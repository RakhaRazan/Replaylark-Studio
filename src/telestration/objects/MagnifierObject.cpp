#include "telestration/objects/MagnifierObject.hpp"

#include <algorithm>
#include <cmath>

namespace replaylark::telestration {

MagnifierObject::MagnifierObject()
    : GraphicObject(GraphicObjectType::Magnifier) {
    style.primary_color = "#FFFFFF";
    style.fill_color = "#0F1012";
    style.opacity = 1.0f;
    style.turf_keying = false;
}

void MagnifierObject::clampProperties() noexcept {
    source_pos.x = std::clamp(source_pos.x, 0.0f, 1.0f);
    source_pos.y = std::clamp(source_pos.y, 0.0f, 1.0f);
    display_pos.x = std::clamp(display_pos.x, 0.0f, 1.0f);
    display_pos.y = std::clamp(display_pos.y, 0.0f, 1.0f);
    radius_norm = std::clamp(radius_norm, kMinRadiusNorm, kMaxRadiusNorm);
    zoom_factor = std::clamp(zoom_factor, kMinZoomFactor, kMaxZoomFactor);
    border_width = std::clamp(border_width, kMinBorderWidth, kMaxBorderWidth);
    if (border_color.size() < 7 || border_color[0] != '#') {
        border_color = "#FFFFFF";
    }
    style.primary_color = border_color;
}

bool MagnifierObject::hasLeaderOffset() const noexcept {
    const float dx = display_pos.x - source_pos.x;
    const float dy = display_pos.y - source_pos.y;
    return (dx * dx + dy * dy) > 1.0e-6f;
}

std::unique_ptr<GraphicObject> MagnifierObject::clone(const std::string& new_id) const {
    auto copy = std::make_unique<MagnifierObject>();
    copyBaseTo(*copy, new_id);
    copy->source_pos = source_pos;
    copy->display_pos = display_pos;
    copy->radius_norm = radius_norm;
    copy->zoom_factor = zoom_factor;
    copy->border_color = border_color;
    copy->border_width = border_width;
    copy->show_crosshair = show_crosshair;
    return copy;
}

void MagnifierObject::offsetPosition(Vec2 delta) {
    // Support normalized delta directly when small, or pixel-like delta normalized by 1280x720.
    const float dx = (std::abs(delta.x) > 1.0f) ? (delta.x / 1280.0f) : delta.x;
    const float dy = (std::abs(delta.y) > 1.0f) ? (delta.y / 720.0f) : delta.y;
    source_pos.x += dx;
    source_pos.y += dy;
    display_pos.x += dx;
    display_pos.y += dy;
    clampProperties();
}

nlohmann::json MagnifierObject::serializeGeometry() const {
    return nlohmann::json{
        {"subtype", "magnifier"},
        {"source_pos", {source_pos.x, source_pos.y}},
        {"display_pos", {display_pos.x, display_pos.y}},
        {"radius_norm", radius_norm},
        {"zoom_factor", zoom_factor},
        {"border_color", border_color},
        {"border_width", border_width},
        {"show_crosshair", show_crosshair}
    };
}

bool MagnifierObject::deserializeGeometry(const nlohmann::json& j) {
    if (!j.is_object()) {
        return false;
    }
    bool has_source = false;
    if (j.contains("source_pos") && j["source_pos"].is_array() && j["source_pos"].size() == 2) {
        source_pos.x = j["source_pos"][0].get<float>();
        source_pos.y = j["source_pos"][1].get<float>();
        has_source = true;
    }
    if (j.contains("display_pos") && j["display_pos"].is_array() && j["display_pos"].size() == 2) {
        display_pos.x = j["display_pos"][0].get<float>();
        display_pos.y = j["display_pos"][1].get<float>();
    } else if (has_source) {
        display_pos = source_pos;
    }
    if (j.contains("radius_norm") && j["radius_norm"].is_number()) {
        radius_norm = j["radius_norm"].get<float>();
    }
    if (j.contains("zoom_factor") && j["zoom_factor"].is_number()) {
        zoom_factor = j["zoom_factor"].get<float>();
    }
    if (j.contains("border_color") && j["border_color"].is_string()) {
        border_color = j["border_color"].get<std::string>();
    }
    if (j.contains("border_width") && j["border_width"].is_number()) {
        border_width = j["border_width"].get<float>();
    }
    if (j.contains("show_crosshair") && j["show_crosshair"].is_boolean()) {
        show_crosshair = j["show_crosshair"].get<bool>();
    }
    clampProperties();
    return true;
}

RectF MagnifierObject::screenBounds(const EvaluationContext& ctx) const {
    const float w = static_cast<float>(std::max(1, ctx.video_width));
    const float h = static_cast<float>(std::max(1, ctx.video_height));
    const float r_px = std::clamp(radius_norm, kMinRadiusNorm, kMaxRadiusNorm) * std::min(w, h);
    const float cx = display_pos.x * w;
    const float cy = display_pos.y * h;
    return RectF{cx - r_px, cy - r_px, r_px * 2.0f, r_px * 2.0f};
}

std::vector<Vec2> MagnifierObject::getControlHandles(const EvaluationContext& ctx) const {
    const float w = static_cast<float>(std::max(1, ctx.video_width));
    const float h = static_cast<float>(std::max(1, ctx.video_height));
    const float r_px = std::clamp(radius_norm, kMinRadiusNorm, kMaxRadiusNorm) * std::min(w, h);
    const Vec2 disp_px{display_pos.x * w, display_pos.y * h};
    const Vec2 radius_px{disp_px.x + r_px, disp_px.y};
    const Vec2 src_px{source_pos.x * w, source_pos.y * h};
    return {disp_px, radius_px, src_px};
}

void MagnifierObject::setControlHandle(int index, Vec2 pos, const EvaluationContext& ctx) {
    const float w = static_cast<float>(std::max(1, ctx.video_width));
    const float h = static_cast<float>(std::max(1, ctx.video_height));
    const float min_dim = std::min(w, h);

    if (index == 0) {
        const bool coupled = !hasLeaderOffset();
        display_pos.x = std::clamp(pos.x / w, 0.0f, 1.0f);
        display_pos.y = std::clamp(pos.y / h, 0.0f, 1.0f);
        if (coupled) {
            source_pos = display_pos;
        }
    } else if (index == 1) {
        const Vec2 disp_px{display_pos.x * w, display_pos.y * h};
        const float dist_px = std::hypot(pos.x - disp_px.x, pos.y - disp_px.y);
        radius_norm = std::clamp(dist_px / std::max(1.0f, min_dim), kMinRadiusNorm, kMaxRadiusNorm);
    } else if (index == 2) {
        source_pos.x = std::clamp(pos.x / w, 0.0f, 1.0f);
        source_pos.y = std::clamp(pos.y / h, 0.0f, 1.0f);
    }
    clampProperties();
}

bool MagnifierObject::hitTestScreen(
    Vec2 mouse_px,
    const EvaluationContext& ctx,
    float tolerance_px
) const {
    const float w = static_cast<float>(std::max(1, ctx.video_width));
    const float h = static_cast<float>(std::max(1, ctx.video_height));
    const float r_px = std::clamp(radius_norm, kMinRadiusNorm, kMaxRadiusNorm) * std::min(w, h);
    const float dx = mouse_px.x - (display_pos.x * w);
    const float dy = mouse_px.y - (display_pos.y * h);
    return std::hypot(dx, dy) <= (r_px + tolerance_px);
}

void MagnifierObject::buildRenderCommands(
    int64_t /*scene_time_ms*/,
    const EvaluationContext& /*ctx*/,
    std::vector<RenderCommand>& /*out_cmds*/
) const {
    // Rendered directly in FrameCompositor Pass 4 (compositor_blend.frag) sampling the clean
    // high-resolution RGB video texture before telestration burn-in.
}

} // namespace replaylark::telestration
