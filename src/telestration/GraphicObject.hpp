#pragma once

#include "core/Types.hpp"
#include "data/StatePresetStore.hpp"
#include "telestration/AnimationEvaluator.hpp"
#include "vision/HomographySolver.hpp"
#include "vision/PitchModel.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace replaylark::telestration {

enum class GraphicObjectType : int {
    PlayerRing = 0,
    Spotlight = 1,
    ArrowPath = 2,
    ZonePolygon = 3,
    RulerMeasure = 4,
    OffsideLine = 5,
    ConnectedLine = 6,
    TextCallout = 7,
    Magnifier = 8
};

inline const char* objectTypeToString(GraphicObjectType t) noexcept {
    switch (t) {
        case GraphicObjectType::PlayerRing: return "player_ring";
        case GraphicObjectType::Spotlight: return "spotlight";
        case GraphicObjectType::ArrowPath: return "arrow_path";
        case GraphicObjectType::ZonePolygon: return "zone_polygon";
        case GraphicObjectType::RulerMeasure: return "ruler_measure";
        case GraphicObjectType::OffsideLine: return "offside_line";
        case GraphicObjectType::ConnectedLine: return "connected_line";
        case GraphicObjectType::TextCallout: return "text_callout";
        case GraphicObjectType::Magnifier: return "magnifier";
    }
    return "player_ring";
}

inline std::optional<GraphicObjectType> objectTypeFromString(const std::string& s) noexcept {
    if (s == "player_ring") return GraphicObjectType::PlayerRing;
    if (s == "spotlight") return GraphicObjectType::Spotlight;
    if (s == "arrow_path") return GraphicObjectType::ArrowPath;
    if (s == "zone_polygon") return GraphicObjectType::ZonePolygon;
    if (s == "ruler_measure") return GraphicObjectType::RulerMeasure;
    if (s == "offside_line") return GraphicObjectType::OffsideLine;
    if (s == "connected_line") return GraphicObjectType::ConnectedLine;
    if (s == "text_callout") return GraphicObjectType::TextCallout;
    if (s == "magnifier") return GraphicObjectType::Magnifier;
    return std::nullopt;
}

enum class DrawMode : int {
    Static = 0,
    Hybrid3D = 1,
    Dynamic3D = 2
};

inline const char* drawModeToString(DrawMode mode) noexcept {
    switch (mode) {
        case DrawMode::Static: return "static";
        case DrawMode::Hybrid3D: return "hybrid_3d";
        case DrawMode::Dynamic3D: return "dynamic_3d";
    }
    return "hybrid_3d";
}

inline DrawMode drawModeFromString(const std::string& s) noexcept {
    if (s == "static") return DrawMode::Static;
    if (s == "dynamic_3d" || s == "dynamic") return DrawMode::Dynamic3D;
    return DrawMode::Hybrid3D;
}

struct ColorRgba {
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;

    static ColorRgba fromHex(const std::string& hex, float alpha = 1.0f) noexcept {
        ColorRgba c{1.0f, 1.0f, 1.0f, alpha};
        if (hex.size() < 7 || hex[0] != '#') {
            return c;
        }
        auto hexVal = [](char ch) noexcept -> int {
            if (ch >= '0' && ch <= '9') return ch - '0';
            if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
            if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
            return -1;
        };
        const int r1 = hexVal(hex[1]), r2 = hexVal(hex[2]);
        const int g1 = hexVal(hex[3]), g2 = hexVal(hex[4]);
        const int b1 = hexVal(hex[5]), b2 = hexVal(hex[6]);
        if (r1 >= 0 && r2 >= 0 && g1 >= 0 && g2 >= 0 && b1 >= 0 && b2 >= 0) {
            c.r = static_cast<float>((r1 << 4) | r2) / 255.0f;
            c.g = static_cast<float>((g1 << 4) | g2) / 255.0f;
            c.b = static_cast<float>((b1 << 4) | b2) / 255.0f;
        }
        if (hex.size() >= 9) {
            const int a1 = hexVal(hex[7]), a2 = hexVal(hex[8]);
            if (a1 >= 0 && a2 >= 0) {
                c.a = (static_cast<float>((a1 << 4) | a2) / 255.0f) * alpha;
            }
        }
        return c;
    }
};

struct StyleProps {
    std::string primary_color = "#F8B4CB";
    std::string fill_color = "#331D8A";
    bool fill_enabled = true;
    float opacity = 0.90f;
    float stroke_width_m = 0.16f;
    float diameter_m = 2.3f;
    float cutoff = 0.35f;
    float height_m = 3.2f;
    EasingType easing = EasingType::EaseOutCubic;
    std::string text_color = "#FFFFFF";
    std::string text_bg_color = "#0F1012";
    bool text_bg_enabled = true;
    float text_bg_opacity = 0.86f;
    bool text_border_enabled = true;
    bool text_shadow = true;
    int font_size_px = 28;
    bool font_bold = true;
    bool dashed = false;
    float dash_length = 0.8f;
    float gap_length = 0.5f;
    bool turf_keying = true;

    nlohmann::json toJson() const {
        return nlohmann::json{
            {"primary_color", primary_color},
            {"fill_color", fill_color},
            {"fill_enabled", fill_enabled},
            {"opacity", opacity},
            {"stroke_width_m", stroke_width_m},
            {"diameter_m", diameter_m},
            {"cutoff", cutoff},
            {"height_m", height_m},
            {"easing", easingToString(easing)},
            {"text_color", text_color},
            {"text_bg_color", text_bg_color},
            {"text_bg_enabled", text_bg_enabled},
            {"text_bg_opacity", text_bg_opacity},
            {"text_border_enabled", text_border_enabled},
            {"text_shadow", text_shadow},
            {"font_size_px", font_size_px},
            {"font_bold", font_bold},
            {"dashed", dashed},
            {"dash_length", dash_length},
            {"gap_length", gap_length},
            {"turf_keying", turf_keying}
        };
    }

    void applyOverlayJson(const nlohmann::json& j) {
        if (!j.is_object()) {
            return;
        }
        if (j.contains("primary_color") && j["primary_color"].is_string()) {
            primary_color = j["primary_color"].get<std::string>();
        } else if (j.contains("stroke_color") && j["stroke_color"].is_string()) {
            primary_color = j["stroke_color"].get<std::string>();
        } else if (j.contains("ring_color") && j["ring_color"].is_string()) {
            primary_color = j["ring_color"].get<std::string>();
        }

        if (j.contains("fill_color") && j["fill_color"].is_string()) {
            fill_color = j["fill_color"].get<std::string>();
        }

        if (j.contains("fill_enabled") && j["fill_enabled"].is_boolean()) {
            fill_enabled = j["fill_enabled"].get<bool>();
        }
        if (j.contains("opacity") && j["opacity"].is_number()) {
            opacity = std::clamp(j["opacity"].get<float>(), 0.0f, 1.0f);
        } else if (j.contains("fill_opacity") && j["fill_opacity"].is_number()) {
            opacity = std::clamp(j["fill_opacity"].get<float>(), 0.0f, 1.0f);
        } else if (j.contains("dim_opacity") && j["dim_opacity"].is_number()) {
            opacity = std::clamp(j["dim_opacity"].get<float>(), 0.0f, 1.0f);
        }

        if (j.contains("stroke_width_m") && j["stroke_width_m"].is_number()) {
            stroke_width_m = std::max(0.02f, j["stroke_width_m"].get<float>());
        }
        if (j.contains("diameter_m") && j["diameter_m"].is_number()) {
            diameter_m = std::max(0.2f, j["diameter_m"].get<float>());
        } else if (j.contains("radius_meters") && j["radius_meters"].is_number()) {
            diameter_m = std::max(0.2f, 2.0f * j["radius_meters"].get<float>());
        }

        if (j.contains("cutoff") && j["cutoff"].is_number()) {
            cutoff = std::clamp(j["cutoff"].get<float>(), 0.0f, 1.0f);
        } else if (j.contains("feather_ratio") && j["feather_ratio"].is_number()) {
            cutoff = std::clamp(j["feather_ratio"].get<float>(), 0.0f, 1.0f);
        }

        if (j.contains("height_m") && j["height_m"].is_number()) {
            height_m = std::max(0.2f, j["height_m"].get<float>());
        }
        if (j.contains("easing") && j["easing"].is_string()) {
            easing = easingFromString(j["easing"].get<std::string>());
        }
        if (j.contains("text_color") && j["text_color"].is_string()) {
            text_color = j["text_color"].get<std::string>();
        }
        if (j.contains("text_bg_color") && j["text_bg_color"].is_string()) {
            text_bg_color = j["text_bg_color"].get<std::string>();
        } else if (j.contains("badge_bg") && j["badge_bg"].is_string()) {
            text_bg_color = j["badge_bg"].get<std::string>();
        }
        if (j.contains("text_bg_enabled") && j["text_bg_enabled"].is_boolean()) {
            text_bg_enabled = j["text_bg_enabled"].get<bool>();
        }
        if (j.contains("text_bg_opacity") && j["text_bg_opacity"].is_number()) {
            text_bg_opacity = std::clamp(j["text_bg_opacity"].get<float>(), 0.0f, 1.0f);
        }
        if (j.contains("text_border_enabled") && j["text_border_enabled"].is_boolean()) {
            text_border_enabled = j["text_border_enabled"].get<bool>();
        }
        if (j.contains("text_shadow") && j["text_shadow"].is_boolean()) {
            text_shadow = j["text_shadow"].get<bool>();
        }
        if (j.contains("font_size_px") && j["font_size_px"].is_number()) {
            font_size_px = std::clamp(j["font_size_px"].get<int>(), 14, 96);
        }
        if (j.contains("font_bold") && j["font_bold"].is_boolean()) {
            font_bold = j["font_bold"].get<bool>();
        }
        if (j.contains("dashed") && j["dashed"].is_boolean()) {
            dashed = j["dashed"].get<bool>();
        }
        if (j.contains("dash_length") && j["dash_length"].is_number()) {
            dash_length = std::max(0.05f, j["dash_length"].get<float>());
        }
        if (j.contains("gap_length") && j["gap_length"].is_number()) {
            gap_length = std::max(0.05f, j["gap_length"].get<float>());
        }
        if (j.contains("turf_keying") && j["turf_keying"].is_boolean()) {
            turf_keying = j["turf_keying"].get<bool>();
        }
    }

    static StyleProps fromJson(const nlohmann::json& j) {
        StyleProps s;
        s.applyOverlayJson(j);
        return s;
    }
};

struct RenderMeshVertex {
    float x = 0.0f;
    float y = 0.0f;
    float u = 0.0f;
    float v = 0.0f;
};

struct RenderCommand {
    // 0 = SDF ring, 1 = solid/fill quad, 2 = spotlight cone, 3 = dashed stroke, 4 = offside plane
    int shape_type = 1;
    bool use_homography = true;
    bool use_turf_key = true;
    bool is_offside_plane = false;
    ColorRgba primary_color;
    ColorRgba fill_color;
    float opacity = 1.0f;
    float anim_progress = 1.0f;
    float cutoff = 0.35f;
    float stroke_ratio = 0.14f;
    bool dashed = false;
    std::vector<RenderMeshVertex> vertices;
    std::string overlay_text;
    Vec2 overlay_anchor_px;
    float rotation_deg = 0.0f;
    int font_size_px = 28;
    bool font_bold = true;
    ColorRgba text_color{1.0f, 1.0f, 1.0f, 1.0f};
    ColorRgba text_bg_color{15.0f / 255.0f, 16.0f / 255.0f, 18.0f / 255.0f, 0.86f};
    bool text_bg_enabled = true;
    bool text_border_enabled = true;
    bool is_text_callout = false;
};

struct EvaluationContext {
    DrawMode scene_mode = DrawMode::Hybrid3D;
    int video_width = 1280;
    int video_height = 720;
    const Mat3x3* H_img_to_pitch = nullptr;
    const Mat3x3* H_pitch_to_img = nullptr;
    const vision::PitchModel* pitch = nullptr;
    UnitSystem unit_system = UnitSystem::Metric;
    std::function<std::optional<Vec2>(const std::string&)> entity_foot_resolver;

    bool has3DHomography() const noexcept {
        return scene_mode != DrawMode::Static &&
               H_img_to_pitch != nullptr &&
               H_pitch_to_img != nullptr;
    }

    Vec2 toScreenPx(Vec2 coord) const noexcept {
        if (has3DHomography()) {
            const auto p = vision::HomographySolver::pitchToImage(*H_pitch_to_img, coord);
            if (p.has_value()) {
                return *p;
            }
        }
        return coord;
    }

    std::optional<Vec2> screenToPitch(Vec2 px) const noexcept {
        if (has3DHomography()) {
            return vision::HomographySolver::imageToPitch(*H_img_to_pitch, px);
        }
        return px;
    }
};

class GraphicObject {
public:
    explicit GraphicObject(GraphicObjectType type) : object_type(type) {}
    virtual ~GraphicObject() = default;

    std::string id;
    GraphicObjectType object_type = GraphicObjectType::PlayerRing;
    std::string linked_entity_id;
    int64_t start_offset_ms = 0;
    int64_t duration_ms = 4000;
    int64_t anim_in_ms = 250;
    int64_t anim_out_ms = 250;
    int z_order = 0;
    bool is_visible = true;
    float rotation_deg = 0.0f;
    StyleProps style;

    AnimationState evaluateAnimation(int64_t scene_time_ms) const noexcept {
        AnimationTiming t;
        t.start_offset_ms = start_offset_ms;
        t.duration_ms = duration_ms;
        t.anim_in_ms = anim_in_ms;
        t.anim_out_ms = anim_out_ms;
        t.easing = style.easing;
        return AnimationEvaluator::evaluate(scene_time_ms, t);
    }

    void applyState(const GraphicStatePreset& preset) {
        style.applyOverlayJson(preset.style);
    }

    void applyStyleJson(const nlohmann::json& style_json) {
        style.applyOverlayJson(style_json);
    }

    virtual std::unique_ptr<GraphicObject> clone(const std::string& new_id) const = 0;
    virtual void offsetPosition(Vec2 delta) = 0;
    virtual nlohmann::json serializeGeometry() const = 0;
    virtual bool deserializeGeometry(const nlohmann::json& j) = 0;
    virtual bool hitTestScreen(
        Vec2 mouse_px,
        const EvaluationContext& ctx,
        float tolerance_px = 14.0f
    ) const = 0;
    virtual RectF screenBounds(const EvaluationContext& ctx) const = 0;
    virtual std::vector<Vec2> getControlHandles(const EvaluationContext& ctx) const {
        (void)ctx;
        return {};
    }
    virtual void setControlHandle(int index, Vec2 pos, const EvaluationContext& ctx) {
        (void)index;
        (void)pos;
        (void)ctx;
    }
    virtual bool usesScreenSpaceHandles() const noexcept { return false; }
    virtual std::optional<Vec2> getMidpointPromoHandle(const EvaluationContext& ctx) const {
        (void)ctx;
        return std::nullopt;
    }
    virtual int promoteMidpointHandle(Vec2 pos, const EvaluationContext& ctx) {
        (void)pos;
        (void)ctx;
        return -1;
    }
    virtual void buildRenderCommands(
        int64_t scene_time_ms,
        const EvaluationContext& ctx,
        std::vector<RenderCommand>& out_cmds
    ) const = 0;

    nlohmann::json toJson() const {
        return nlohmann::json{
            {"id", id},
            {"object_type", objectTypeToString(object_type)},
            {"linked_entity_id", linked_entity_id},
            {"start_offset_ms", start_offset_ms},
            {"duration_ms", duration_ms},
            {"anim_in_ms", anim_in_ms},
            {"anim_out_ms", anim_out_ms},
            {"z_order", z_order},
            {"is_visible", is_visible},
            {"rotation_deg", rotation_deg},
            {"style", style.toJson()},
            {"geometry", serializeGeometry()}
        };
    }

    static std::unique_ptr<GraphicObject> fromJson(const nlohmann::json& j);

protected:
    void copyBaseTo(GraphicObject& dst, const std::string& new_id) const {
        dst.id = new_id;
        dst.object_type = object_type;
        dst.linked_entity_id = linked_entity_id;
        dst.start_offset_ms = start_offset_ms;
        dst.duration_ms = duration_ms;
        dst.anim_in_ms = anim_in_ms;
        dst.anim_out_ms = anim_out_ms;
        dst.z_order = z_order;
        dst.is_visible = is_visible;
        dst.rotation_deg = rotation_deg;
        dst.style = style;
    }
};

} // namespace replaylark::telestration
