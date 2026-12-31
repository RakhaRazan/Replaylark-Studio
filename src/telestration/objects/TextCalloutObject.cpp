#include "telestration/objects/TextCalloutObject.hpp"

namespace replaylark::telestration {

TextCalloutObject::TextCalloutObject()
    : GraphicObject(GraphicObjectType::TextCallout) {
    style.primary_color = "#5B4CE6";
    style.fill_color = "#0F1012";
    style.text_color = "#FFFFFF";
    style.text_bg_color = "#0F1012";
    style.text_bg_enabled = true;
    style.text_shadow = true;
    style.opacity = 0.88f;
    style.turf_keying = false; // Always above players in overlay layer.
}

std::unique_ptr<GraphicObject> TextCalloutObject::clone(const std::string& new_id) const {
    auto copy = std::make_unique<TextCalloutObject>();
    copyBaseTo(*copy, new_id);
    copy->position_px = position_px;
    copy->box_size_px = box_size_px;
    copy->text = text;
    return copy;
}

void TextCalloutObject::offsetPosition(Vec2 delta) {
    position_px.x += delta.x;
    position_px.y += delta.y;
}

nlohmann::json TextCalloutObject::serializeGeometry() const {
    return nlohmann::json{
        {"subtype", "text_callout"},
        {"position_px", {position_px.x, position_px.y}},
        {"box_size_px", {box_size_px.x, box_size_px.y}},
        {"text", text}
    };
}

bool TextCalloutObject::deserializeGeometry(const nlohmann::json& j) {
    if (!j.is_object()) {
        return false;
    }
    if (j.contains("position_px") && j["position_px"].is_array() && j["position_px"].size() == 2) {
        position_px = Vec2{j["position_px"][0].get<float>(), j["position_px"][1].get<float>()};
    }
    if (j.contains("box_size_px") && j["box_size_px"].is_array() && j["box_size_px"].size() == 2) {
        box_size_px = Vec2{j["box_size_px"][0].get<float>(), j["box_size_px"][1].get<float>()};
    }
    text = j.value("text", std::string{});
    return true;
}

RectF TextCalloutObject::screenBounds(const EvaluationContext& /*ctx*/) const {
    return RectF{
        position_px.x - 0.5f * box_size_px.x,
        position_px.y - 0.5f * box_size_px.y,
        box_size_px.x,
        box_size_px.y
    };
}

std::vector<Vec2> TextCalloutObject::getControlHandles(const EvaluationContext& /*ctx*/) const {
    return {position_px};
}

void TextCalloutObject::setControlHandle(int index, Vec2 pos, const EvaluationContext& /*ctx*/) {
    if (index == 0) {
        position_px = pos;
    }
}

bool TextCalloutObject::hitTestScreen(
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

void TextCalloutObject::buildRenderCommands(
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

    const RectF b = screenBounds(ctx);
    RenderCommand cmd;
    cmd.shape_type = 1; // Screen-space background pill (rasterized via FreeType overlay pass)
    cmd.use_homography = false;
    cmd.use_turf_key = false;
    cmd.is_text_callout = true;
    cmd.primary_color = ColorRgba::fromHex(style.primary_color, 1.0f);
    cmd.fill_color = ColorRgba::fromHex(style.text_bg_color, style.text_bg_opacity);
    cmd.opacity = style.opacity * anim.alpha;
    cmd.anim_progress = anim.draw_progress;
    cmd.overlay_text = text;
    cmd.overlay_anchor_px = position_px;
    cmd.rotation_deg = rotation_deg;
    cmd.font_size_px = style.font_size_px;
    cmd.font_bold = style.font_bold;
    cmd.text_color = ColorRgba::fromHex(style.text_color, 1.0f);
    cmd.text_bg_color = ColorRgba::fromHex(style.text_bg_color, style.text_bg_opacity);
    cmd.text_bg_enabled = style.text_bg_enabled;
    cmd.text_border_enabled = style.text_border_enabled;
    (void)b;

    out_cmds.push_back(std::move(cmd));
}

} // namespace replaylark::telestration
