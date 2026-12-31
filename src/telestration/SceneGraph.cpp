#include "telestration/SceneGraph.hpp"

#include "telestration/objects/ArrowPathObject.hpp"
#include "telestration/objects/ConnectedLineObject.hpp"
#include "telestration/objects/MagnifierObject.hpp"
#include "telestration/objects/OffsideLineObject.hpp"
#include "telestration/objects/PlayerRingObject.hpp"
#include "telestration/objects/RulerMeasureObject.hpp"
#include "telestration/objects/SpotlightObject.hpp"
#include "telestration/objects/TextCalloutObject.hpp"
#include "telestration/objects/ZonePolygonObject.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace replaylark::telestration {

namespace {

float smoothstepf(float edge0, float edge1, float x) noexcept {
    if (edge1 <= edge0) {
        return (x >= edge1) ? 1.0f : 0.0f;
    }
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

std::unique_ptr<GraphicObject> createByType(GraphicObjectType type) {
    switch (type) {
        case GraphicObjectType::PlayerRing: return std::make_unique<PlayerRingObject>();
        case GraphicObjectType::Spotlight: return std::make_unique<SpotlightObject>();
        case GraphicObjectType::ArrowPath: return std::make_unique<ArrowPathObject>();
        case GraphicObjectType::ZonePolygon: return std::make_unique<ZonePolygonObject>();
        case GraphicObjectType::RulerMeasure: return std::make_unique<RulerMeasureObject>();
        case GraphicObjectType::OffsideLine: return std::make_unique<OffsideLineObject>();
        case GraphicObjectType::ConnectedLine: return std::make_unique<ConnectedLineObject>();
        case GraphicObjectType::TextCallout: return std::make_unique<TextCalloutObject>();
        case GraphicObjectType::Magnifier: return std::make_unique<MagnifierObject>();
    }
    return nullptr;
}

// Maps all 9 object types onto the 6 canonical SQLite CHECK-constrained values in schema v1.
// Extended types (connected_line, text_callout, magnifier) carry "subtype" in geometry_json for lossless reload.
std::string dbObjectTypeFor(GraphicObjectType type) {
    switch (type) {
        case GraphicObjectType::ConnectedLine:
            return "arrow_path";
        case GraphicObjectType::TextCallout:
            return "zone_polygon";
        case GraphicObjectType::Magnifier:
            return "spotlight";
        default:
            return objectTypeToString(type);
    }
}

} // namespace

float evaluateSceneDimmingBrightness(
    Vec2 uv,
    const SceneDimmingParams& params,
    const std::vector<DimmingCutout>& cutouts,
    int video_width,
    int video_height
) noexcept {
    if (!params.enabled) {
        return 1.0f;
    }
    const float opacity = std::clamp(params.opacity, SceneDimmingParams::kMinOpacity, SceneDimmingParams::kMaxOpacity);
    if (opacity <= 1.0e-5f) {
        return 1.0f;
    }
    const float res_x = static_cast<float>(std::max(1, video_width));
    const float res_y = static_cast<float>(std::max(1, video_height));
    const float feather_px = std::max(params.feather_px, 1.0f);

    float keep_bright = 0.0f;
    const size_t count = std::min<size_t>(cutouts.size(), 8);
    for (size_t i = 0; i < count; ++i) {
        const auto& c = cutouts[i];
        const float dx_px = (uv.x - c.cx) * res_x;
        const float dy_px = (uv.y - c.cy) * res_y;
        const float rx_px = std::max(c.rx * res_x, 2.0f);
        const float ry_px = std::max(c.ry * res_y, 2.0f);
        const float qx = dx_px / rx_px;
        const float qy = dy_px / ry_px;
        const float d = std::hypot(qx, qy);
        const float q_len = std::hypot(qx + 1.0e-5f, qy);
        const float dir_x = (qx + 1.0e-5f) / q_len;
        const float dir_y = qy / q_len;
        const float avg_rad_px = std::max(std::hypot(rx_px * dir_x, ry_px * dir_y), 2.0f);
        const float feather_norm = feather_px / avg_rad_px;
        const float cutout = 1.0f - smoothstepf(
            std::max(0.0f, 1.0f - feather_norm * 0.5f),
            1.0f + feather_norm * 0.5f,
            d
        );
        keep_bright = std::max(keep_bright, cutout);
    }

    const float dim_alpha = opacity * (1.0f - keep_bright);
    return std::clamp(1.0f - dim_alpha, 0.0f, 1.0f);
}

std::unique_ptr<GraphicObject> GraphicObject::fromJson(const nlohmann::json& j) {
    if (!j.is_object() || !j.contains("object_type") || !j["object_type"].is_string()) {
        return nullptr;
    }

    std::string type_str = j["object_type"].get<std::string>();
    if (j.contains("geometry") && j["geometry"].is_object() &&
        j["geometry"].contains("subtype") && j["geometry"]["subtype"].is_string()) {
        type_str = j["geometry"]["subtype"].get<std::string>();
    }

    const auto type_opt = objectTypeFromString(type_str);
    if (!type_opt.has_value()) {
        return nullptr;
    }

    auto obj = createByType(*type_opt);
    if (!obj) {
        return nullptr;
    }

    obj->id = j.value("id", std::string{});
    obj->linked_entity_id = j.value("linked_entity_id", std::string{});
    obj->start_offset_ms = j.value("start_offset_ms", int64_t{0});
    obj->duration_ms = j.value("duration_ms", int64_t{4000});
    obj->anim_in_ms = j.value("anim_in_ms", int64_t{250});
    obj->anim_out_ms = j.value("anim_out_ms", int64_t{250});
    obj->z_order = j.value("z_order", 0);
    obj->is_visible = j.value("is_visible", true);
    if (j.contains("rotation_deg") && j["rotation_deg"].is_number()) {
        obj->rotation_deg = j["rotation_deg"].get<float>();
    } else if (j.contains("geometry") && j["geometry"].is_object() &&
               j["geometry"].contains("rotation_deg") && j["geometry"]["rotation_deg"].is_number()) {
        obj->rotation_deg = j["geometry"]["rotation_deg"].get<float>();
    }

    if (j.contains("style") && j["style"].is_object()) {
        obj->style = StyleProps::fromJson(j["style"]);
    }
    if (j.contains("geometry") && j["geometry"].is_object()) {
        if (!obj->deserializeGeometry(j["geometry"])) {
            return nullptr;
        }
    }

    return obj;
}

GraphicObject* SceneGraph::addObject(std::unique_ptr<GraphicObject> obj) {
    if (!obj) {
        return nullptr;
    }
    GraphicObject* raw = obj.get();
    objects_.push_back(std::move(obj));
    sortByZOrder();
    return raw;
}

bool SceneGraph::removeObject(const std::string& id) {
    const auto it = std::find_if(
        objects_.begin(),
        objects_.end(),
        [&](const std::unique_ptr<GraphicObject>& o) { return o && o->id == id; }
    );
    if (it == objects_.end()) {
        return false;
    }
    objects_.erase(it);
    return true;
}

GraphicObject* SceneGraph::findObject(const std::string& id) noexcept {
    for (auto& o : objects_) {
        if (o && o->id == id) {
            return o.get();
        }
    }
    return nullptr;
}

const GraphicObject* SceneGraph::findObject(const std::string& id) const noexcept {
    for (const auto& o : objects_) {
        if (o && o->id == id) {
            return o.get();
        }
    }
    return nullptr;
}

bool SceneGraph::setZOrder(const std::string& id, int z_order) {
    GraphicObject* obj = findObject(id);
    if (obj == nullptr) {
        return false;
    }
    obj->z_order = z_order;
    sortByZOrder();
    return true;
}

bool SceneGraph::bringToFront(const std::string& id) {
    GraphicObject* obj = findObject(id);
    if (obj == nullptr) {
        return false;
    }
    int max_z = std::numeric_limits<int>::min();
    for (const auto& o : objects_) {
        if (o) {
            max_z = std::max(max_z, o->z_order);
        }
    }
    obj->z_order = (max_z == std::numeric_limits<int>::min()) ? 0 : (max_z + 1);
    sortByZOrder();
    return true;
}

bool SceneGraph::sendToBack(const std::string& id) {
    GraphicObject* obj = findObject(id);
    if (obj == nullptr) {
        return false;
    }
    int min_z = std::numeric_limits<int>::max();
    for (const auto& o : objects_) {
        if (o) {
            min_z = std::min(min_z, o->z_order);
        }
    }
    obj->z_order = (min_z == std::numeric_limits<int>::max()) ? 0 : (min_z - 1);
    sortByZOrder();
    return true;
}

void SceneGraph::sortByZOrder() {
    std::stable_sort(
        objects_.begin(),
        objects_.end(),
        [](const std::unique_ptr<GraphicObject>& a, const std::unique_ptr<GraphicObject>& b) {
            return a->z_order < b->z_order;
        }
    );
}

GraphicObject* SceneGraph::duplicateObject(
    const std::string& source_id,
    const std::string& new_id,
    Vec2 offset
) {
    const GraphicObject* src = findObject(source_id);
    if (src == nullptr) {
        return nullptr;
    }
    auto copy = src->clone(new_id);
    if (!copy) {
        return nullptr;
    }
    copy->offsetPosition(offset);
    copy->z_order = src->z_order + 1;
    return addObject(std::move(copy));
}

GraphicObject* SceneGraph::hitTest(
    Vec2 mouse_px,
    const EvaluationContext& ctx,
    int64_t scene_time_ms,
    float tolerance_px
) const {
    // Iterate in reverse Z-order so top-most visible object wins.
    for (auto it = objects_.rbegin(); it != objects_.rend(); ++it) {
        const auto& obj = *it;
        if (!obj || !obj->is_visible) {
            continue;
        }
        const AnimationState anim = obj->evaluateAnimation(scene_time_ms);
        if (!anim.active) {
            continue;
        }
        if (obj->hitTestScreen(mouse_px, ctx, tolerance_px)) {
            return obj.get();
        }
    }
    return nullptr;
}

std::vector<SiblingSnapBox> SceneGraph::collectSiblingSnapBoxes(
    const std::string& exclude_id,
    const EvaluationContext& ctx
) const {
    std::vector<SiblingSnapBox> boxes;
    boxes.reserve(objects_.size());
    for (const auto& obj : objects_) {
        if (!obj || !obj->is_visible || obj->id == exclude_id) {
            continue;
        }
        boxes.push_back(SiblingSnapBox{obj->id, obj->screenBounds(ctx)});
    }
    return boxes;
}

std::vector<RenderCommand> SceneGraph::buildRenderList(
    int64_t scene_time_ms,
    const EvaluationContext& ctx
) const {
    std::vector<RenderCommand> cmds;
    cmds.reserve(objects_.size() * 2);
    for (const auto& obj : objects_) {
        if (obj && obj->is_visible) {
            const size_t before = cmds.size();
            obj->buildRenderCommands(scene_time_ms, ctx, cmds);
            if (std::abs(obj->rotation_deg) > 0.01f) {
                const float rad = obj->rotation_deg * 3.14159265358979323846f / 180.0f;
                const float cs = std::cos(rad);
                const float sn = std::sin(rad);
                for (size_t i = before; i < cmds.size(); ++i) {
                    auto& c = cmds[i];
                    c.rotation_deg = obj->rotation_deg;
                    if (!c.vertices.empty() && !c.is_text_callout) {
                        float min_x = c.vertices[0].x, max_x = c.vertices[0].x;
                        float min_y = c.vertices[0].y, max_y = c.vertices[0].y;
                        for (const auto& v : c.vertices) {
                            min_x = std::min(min_x, v.x);
                            max_x = std::max(max_x, v.x);
                            min_y = std::min(min_y, v.y);
                            max_y = std::max(max_y, v.y);
                        }
                        const float cx = 0.5f * (min_x + max_x);
                        const float cy = 0.5f * (min_y + max_y);
                        for (auto& v : c.vertices) {
                            const float dx = v.x - cx;
                            const float dy = v.y - cy;
                            v.x = cx + dx * cs - dy * sn;
                            v.y = cy + dx * sn + dy * cs;
                        }
                    }
                }
            }
        }
    }
    return cmds;
}

std::vector<DimmingCutout> SceneGraph::collectDimmingCutouts(
    int64_t scene_time_ms,
    const EvaluationContext& ctx,
    int max_cutouts
) const {
    std::vector<DimmingCutout> cutouts;
    if (max_cutouts <= 0) {
        return cutouts;
    }
    const float w = static_cast<float>(std::max(1, ctx.video_width));
    const float h = static_cast<float>(std::max(1, ctx.video_height));

    for (const auto& obj : objects_) {
        if (static_cast<int>(cutouts.size()) >= max_cutouts) {
            break;
        }
        if (!obj || !obj->is_visible) {
            continue;
        }
        if (obj->object_type != GraphicObjectType::Spotlight &&
            obj->object_type != GraphicObjectType::PlayerRing) {
            continue;
        }
        const AnimationState anim = obj->evaluateAnimation(scene_time_ms);
        if (!anim.active || anim.alpha <= 0.01f) {
            continue;
        }

        const RectF b = obj->screenBounds(ctx);
        DimmingCutout cut;
        if (obj->object_type == GraphicObjectType::Spotlight) {
            // Elliptical cutout covering player body + spotlight base.
            cut.cx = std::clamp((b.x + 0.5f * b.w) / w, 0.0f, 1.0f);
            cut.cy = std::clamp((b.y + 0.62f * b.h) / h, 0.0f, 1.0f);
            cut.rx = std::clamp((0.60f * b.w) / w, 0.015f, 0.45f);
            cut.ry = std::clamp((0.52f * b.h) / h, 0.02f, 0.45f);
        } else {
            // PlayerRing cutout slightly expanded vertically to keep the standing player un-dimmed.
            cut.cx = std::clamp((b.x + 0.5f * b.w) / w, 0.0f, 1.0f);
            cut.cy = std::clamp((b.y + 0.35f * b.h) / h, 0.0f, 1.0f);
            cut.rx = std::clamp((0.65f * b.w) / w, 0.015f, 0.45f);
            cut.ry = std::clamp(std::max(0.85f * b.h, 0.65f * b.w) / h, 0.02f, 0.45f);
        }
        cutouts.push_back(cut);
    }
    return cutouts;
}

std::vector<MagnifierRenderParams> SceneGraph::collectMagnifiers(
    int64_t scene_time_ms,
    int max_magnifiers
) const {
    std::vector<MagnifierRenderParams> out;
    if (max_magnifiers <= 0) {
        return out;
    }
    for (const auto& obj : objects_) {
        if (static_cast<int>(out.size()) >= max_magnifiers) {
            break;
        }
        if (!obj || !obj->is_visible || obj->object_type != GraphicObjectType::Magnifier) {
            continue;
        }
        const AnimationState anim = obj->evaluateAnimation(scene_time_ms);
        if (!anim.active || anim.alpha <= 0.01f) {
            continue;
        }
        const auto* mag = static_cast<const MagnifierObject*>(obj.get());
        MagnifierRenderParams p;
        p.source_pos = mag->source_pos;
        p.display_pos = mag->display_pos;
        p.radius_norm = std::clamp(mag->radius_norm, MagnifierObject::kMinRadiusNorm, MagnifierObject::kMaxRadiusNorm);
        p.zoom_factor = std::clamp(mag->zoom_factor, MagnifierObject::kMinZoomFactor, MagnifierObject::kMaxZoomFactor);
        p.border_width_px = std::clamp(mag->border_width, MagnifierObject::kMinBorderWidth, MagnifierObject::kMaxBorderWidth);
        p.border_color = ColorRgba::fromHex(mag->border_color, 1.0f);
        p.opacity = std::clamp(mag->style.opacity * anim.alpha, 0.0f, 1.0f);
        p.show_crosshair = mag->show_crosshair;
        out.push_back(p);
    }
    return out;
}

Result<void> SceneGraph::saveToDatabase(ProjectDatabase& db) const {
    if (!db.isOpen() || scene_.id.empty()) {
        return Result<void>::failure(
            ErrorCode::InvalidArgument,
            "Database is closed or scene id is empty"
        );
    }

    DrawingSceneRow srow;
    srow.id = scene_.id;
    srow.sequence_id = scene_.sequence_id;
    srow.strip_id = scene_.strip_id;
    srow.media_id = scene_.media_id;
    srow.name = scene_.name;
    srow.start_ms = scene_.start_ms;
    srow.end_ms = scene_.end_ms;
    srow.turf_key_enabled = scene_.turf_key_enabled;
    srow.turf_key_json = nlohmann::json{
        {"mode", drawModeToString(scene_.mode)},
        {"h_min", scene_.turf_params.h_min},
        {"h_max", scene_.turf_params.h_max},
        {"s_min", scene_.turf_params.s_min},
        {"s_max", scene_.turf_params.s_max},
        {"v_min", scene_.turf_params.v_min},
        {"v_max", scene_.turf_params.v_max},
        {"feather", scene_.turf_params.feather},
        {"key_strength", scene_.turf_params.key_strength},
        {"dimming_enabled", scene_.dimming.enabled},
        {"dimming_opacity", std::clamp(scene_.dimming.opacity, SceneDimmingParams::kMinOpacity, SceneDimmingParams::kMaxOpacity)},
        {"dimming_feather_px", std::clamp(scene_.dimming.feather_px, SceneDimmingParams::kMinFeatherPx, SceneDimmingParams::kMaxFeatherPx)}
    }.dump();

    const auto s_res = db.upsertDrawingScene(srow);
    if (!s_res.ok()) {
        return s_res;
    }

    for (const auto& obj : objects_) {
        if (!obj) {
            continue;
        }
        GraphicObjectRow grow;
        grow.id = obj->id;
        grow.scene_id = scene_.id;
        grow.object_type = dbObjectTypeFor(obj->object_type);
        grow.draw_mode = drawModeToString(scene_.mode);
        grow.tracked_entity_id = obj->linked_entity_id;
        grow.z_order = obj->z_order;
        grow.start_ms = obj->start_offset_ms;
        grow.end_ms = obj->start_offset_ms + obj->duration_ms;

        nlohmann::json geom = obj->serializeGeometry();
        geom["anim_in_ms"] = obj->anim_in_ms;
        geom["anim_out_ms"] = obj->anim_out_ms;
        geom["rotation_deg"] = obj->rotation_deg;
        grow.geometry_json = geom.dump();
        grow.style_json = obj->style.toJson().dump();
        grow.is_visible = obj->is_visible;

        const auto g_res = db.upsertGraphicObject(grow);
        if (!g_res.ok()) {
            return g_res;
        }
    }

    return Result<void>::success();
}

Result<void> SceneGraph::loadFromDatabase(
    ProjectDatabase& db,
    const std::string& scene_id,
    const std::string& sequence_id
) {
    if (!db.isOpen() || scene_id.empty()) {
        return Result<void>::failure(
            ErrorCode::InvalidArgument,
            "Database is closed or scene id is empty"
        );
    }

    if (!sequence_id.empty()) {
        const auto scenes_res = db.queryDrawingScenes(sequence_id);
        if (scenes_res.ok()) {
            for (const auto& s : scenes_res.value()) {
                if (s.id == scene_id) {
                    scene_.id = s.id;
                    scene_.sequence_id = s.sequence_id;
                    scene_.strip_id = s.strip_id;
                    scene_.media_id = s.media_id;
                    scene_.name = s.name;
                    scene_.start_ms = s.start_ms;
                    scene_.end_ms = s.end_ms;
                    scene_.turf_key_enabled = s.turf_key_enabled;
                    try {
                        const auto tj = nlohmann::json::parse(s.turf_key_json);
                        scene_.mode = drawModeFromString(tj.value("mode", std::string("hybrid_3d")));
                        scene_.turf_params.h_min = tj.value("h_min", 30.0f);
                        scene_.turf_params.h_max = tj.value("h_max", 88.0f);
                        scene_.turf_params.s_min = tj.value("s_min", 35.0f);
                        scene_.turf_params.s_max = tj.value("s_max", 255.0f);
                        scene_.turf_params.v_min = tj.value("v_min", 35.0f);
                        scene_.turf_params.v_max = tj.value("v_max", 255.0f);
                        scene_.turf_params.feather = tj.value("feather", 0.04f);
                        scene_.turf_params.key_strength = tj.value("key_strength", 0.90f);
                        scene_.dimming = SceneDimmingParams::fromJson(tj);
                    } catch (...) {
                    }
                    break;
                }
            }
        }
    } else {
        scene_.id = scene_id;
    }

    const auto objs_res = db.queryGraphicObjects(scene_id);
    if (!objs_res.ok()) {
        return Result<void>::failure(objs_res.error().code, objs_res.error().message);
    }

    objects_.clear();
    for (const auto& grow : objs_res.value()) {
        try {
            const auto geom_j = nlohmann::json::parse(grow.geometry_json);
            const auto style_j = nlohmann::json::parse(grow.style_json);
            nlohmann::json full = {
                {"id", grow.id},
                {"object_type", grow.object_type},
                {"linked_entity_id", grow.tracked_entity_id},
                {"start_offset_ms", grow.start_ms},
                {"duration_ms", std::max<int64_t>(1, grow.end_ms - grow.start_ms)},
                {"anim_in_ms", geom_j.value("anim_in_ms", int64_t{250})},
                {"anim_out_ms", geom_j.value("anim_out_ms", int64_t{250})},
                {"z_order", grow.z_order},
                {"is_visible", grow.is_visible},
                {"style", style_j},
                {"geometry", geom_j}
            };
            if (auto obj = GraphicObject::fromJson(full)) {
                objects_.push_back(std::move(obj));
            }
        } catch (...) {
        }
    }

    sortByZOrder();
    return Result<void>::success();
}

} // namespace replaylark::telestration
