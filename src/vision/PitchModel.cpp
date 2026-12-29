#include "vision/PitchModel.hpp"

#include <nlohmann/json.hpp>

#include <cmath>
#include <fstream>

namespace replaylark::vision {

PitchModel::PitchModel() {
    rebuildLandmarks();
}

Result<PitchModel> PitchModel::loadFromFile(const std::filesystem::path& json_path) {
    std::ifstream ifs(json_path, std::ios::binary);
    if (!ifs.is_open()) {
        return Result<PitchModel>::failure(
            ErrorCode::NotFound,
            "Failed to open pitch blueprint file"
        );
    }

    nlohmann::json doc;
    try {
        ifs >> doc;
    } catch (const std::exception& e) {
        return Result<PitchModel>::failure(
            ErrorCode::ParseError,
            std::string("Invalid pitch blueprint JSON: ") + e.what()
        );
    }

    if (!doc.is_object() || !doc.contains("dimensions") || !doc["dimensions"].is_object()) {
        return Result<PitchModel>::failure(
            ErrorCode::ParseError,
            "Pitch blueprint JSON missing dimensions object"
        );
    }

    PitchModel model;
    model.id_ = doc.value("id", std::string("custom_pitch"));
    model.name_ = doc.value("name", std::string("Custom Pitch"));

    const auto& dims = doc["dimensions"];
    model.length_m_ = dims.value("length", 105.0f);
    model.width_m_ = dims.value("width", 68.0f);
    if (model.length_m_ <= 1.0f || model.width_m_ <= 1.0f) {
        return Result<PitchModel>::failure(
            ErrorCode::InvalidArgument,
            "Pitch dimensions must be positive"
        );
    }

    if (doc.contains("markings") && doc["markings"].is_object()) {
        const auto& m = doc["markings"];
        PitchMarkings mk;
        mk.line_width = m.value("line_width", 0.12f);
        mk.center_circle_radius = m.value("center_circle_radius", 9.15f);
        mk.center_spot_radius = m.value("center_spot_radius", 0.22f);
        mk.corner_arc_radius = m.value("corner_arc_radius", 1.0f);
        mk.goal_width = m.value("goal_width", 7.32f);
        mk.goal_depth = m.value("goal_depth", 2.44f);

        if (m.contains("penalty_area_radius")) {
            mk.is_futsal = true;
            mk.penalty_area_depth = m.value("penalty_area_radius", 6.0f);
            mk.penalty_area_width = m.value("penalty_area_straight_width", 3.16f) +
                                    2.0f * mk.penalty_area_depth;
            mk.goal_area_depth = 0.0f;
            mk.goal_area_width = mk.goal_width;
            mk.penalty_spot_distance = m.value("first_penalty_spot_distance", 6.0f);
            mk.second_penalty_spot_distance = m.value("second_penalty_spot_distance", 10.0f);
            mk.penalty_arc_radius = mk.penalty_area_depth;
        } else {
            mk.is_futsal = false;
            mk.penalty_area_depth = m.value("penalty_area_depth", 16.5f);
            mk.penalty_area_width = m.value("penalty_area_width", 40.32f);
            mk.goal_area_depth = m.value("goal_area_depth", 5.5f);
            mk.goal_area_width = m.value("goal_area_width", 18.32f);
            mk.penalty_spot_distance = m.value("penalty_spot_distance", 11.0f);
            mk.second_penalty_spot_distance = 0.0f;
            mk.penalty_arc_radius = m.value("penalty_arc_radius", 9.15f);
        }
        model.markings_ = mk;
    }

    model.rebuildLandmarks();
    return Result<PitchModel>::success(std::move(model));
}

PitchModel PitchModel::createFifa105x68() {
    PitchModel model;
    model.id_ = "fifa_105x68";
    model.name_ = "FIFA Standard Pitch (105m x 68m)";
    model.length_m_ = 105.0f;
    model.width_m_ = 68.0f;
    model.markings_ = PitchMarkings{};
    model.rebuildLandmarks();
    return model;
}

PitchModel PitchModel::createFutsal40x20() {
    PitchModel model;
    model.id_ = "futsal_40x20";
    model.name_ = "Futsal Court (40m x 20m)";
    model.length_m_ = 40.0f;
    model.width_m_ = 20.0f;
    PitchMarkings mk;
    mk.is_futsal = true;
    mk.line_width = 0.08f;
    mk.center_circle_radius = 3.0f;
    mk.center_spot_radius = 0.12f;
    mk.penalty_area_depth = 6.0f;
    mk.penalty_area_width = 15.16f;
    mk.goal_area_depth = 0.0f;
    mk.goal_area_width = 3.0f;
    mk.penalty_spot_distance = 6.0f;
    mk.second_penalty_spot_distance = 10.0f;
    mk.penalty_arc_radius = 6.0f;
    mk.corner_arc_radius = 0.25f;
    mk.goal_width = 3.0f;
    mk.goal_depth = 1.0f;
    model.markings_ = mk;
    model.rebuildLandmarks();
    return model;
}

std::optional<Vec2> PitchModel::landmark(const std::string& key) const {
    const auto it = landmarks_.find(key);
    if (it == landmarks_.end()) {
        return std::nullopt;
    }
    return it->second;
}

std::vector<std::string> PitchModel::landmarkNames() const {
    std::vector<std::string> names;
    names.reserve(landmarks_.size());
    for (const auto& [k, _] : landmarks_) {
        names.push_back(k);
    }
    return names;
}

bool PitchModel::isInsidePitch(Vec2 pitch_m, float margin_m) const noexcept {
    return pitch_m.x >= -margin_m &&
           pitch_m.x <= (length_m_ + margin_m) &&
           pitch_m.y >= -margin_m &&
           pitch_m.y <= (width_m_ + margin_m);
}

float PitchModel::distanceMeters(Vec2 p1, Vec2 p2) noexcept {
    const float dx = p2.x - p1.x;
    const float dy = p2.y - p1.y;
    return std::hypot(dx, dy);
}

void PitchModel::rebuildLandmarks() {
    landmarks_.clear();

    const float L = length_m_;
    const float W = width_m_;
    const float half_L = 0.5f * L;
    const float half_W = 0.5f * W;
    const float rc = markings_.center_circle_radius;

    // 4 pitch corners (origin top-left).
    landmarks_["corner_tl"] = Vec2{0.0f, 0.0f};
    landmarks_["corner_tr"] = Vec2{L, 0.0f};
    landmarks_["corner_br"] = Vec2{L, W};
    landmarks_["corner_bl"] = Vec2{0.0f, W};

    // Halfway line intersections and center spot.
    landmarks_["halfway_top"] = Vec2{half_L, 0.0f};
    landmarks_["halfway_bottom"] = Vec2{half_L, W};
    landmarks_["center_spot"] = Vec2{half_L, half_W};

    // Center circle cardinal points.
    landmarks_["center_circle_top"] = Vec2{half_L, half_W - rc};
    landmarks_["center_circle_bottom"] = Vec2{half_L, half_W + rc};
    landmarks_["center_circle_left"] = Vec2{half_L - rc, half_W};
    landmarks_["center_circle_right"] = Vec2{half_L + rc, half_W};

    // Penalty spots.
    landmarks_["penalty_spot_left"] = Vec2{markings_.penalty_spot_distance, half_W};
    landmarks_["penalty_spot_right"] = Vec2{L - markings_.penalty_spot_distance, half_W};
    if (markings_.second_penalty_spot_distance > 0.0f) {
        landmarks_["second_penalty_spot_left"] = Vec2{markings_.second_penalty_spot_distance, half_W};
        landmarks_["second_penalty_spot_right"] = Vec2{L - markings_.second_penalty_spot_distance, half_W};
    }

    // 18-yard / penalty area box corners.
    const float pa_d = markings_.penalty_area_depth;
    const float pa_top = half_W - 0.5f * markings_.penalty_area_width;
    const float pa_bot = half_W + 0.5f * markings_.penalty_area_width;

    landmarks_["penalty_box_left_top_outer"] = Vec2{0.0f, pa_top};
    landmarks_["penalty_box_left_top_inner"] = Vec2{pa_d, pa_top};
    landmarks_["penalty_box_left_bottom_inner"] = Vec2{pa_d, pa_bot};
    landmarks_["penalty_box_left_bottom_outer"] = Vec2{0.0f, pa_bot};

    landmarks_["penalty_box_right_top_outer"] = Vec2{L, pa_top};
    landmarks_["penalty_box_right_top_inner"] = Vec2{L - pa_d, pa_top};
    landmarks_["penalty_box_right_bottom_inner"] = Vec2{L - pa_d, pa_bot};
    landmarks_["penalty_box_right_bottom_outer"] = Vec2{L, pa_bot};

    // 6-yard / goal area box corners (standard FIFA pitch).
    if (!markings_.is_futsal && markings_.goal_area_depth > 0.0f) {
        const float ga_d = markings_.goal_area_depth;
        const float ga_top = half_W - 0.5f * markings_.goal_area_width;
        const float ga_bot = half_W + 0.5f * markings_.goal_area_width;

        landmarks_["goal_box_left_top_outer"] = Vec2{0.0f, ga_top};
        landmarks_["goal_box_left_top_inner"] = Vec2{ga_d, ga_top};
        landmarks_["goal_box_left_bottom_inner"] = Vec2{ga_d, ga_bot};
        landmarks_["goal_box_left_bottom_outer"] = Vec2{0.0f, ga_bot};

        landmarks_["goal_box_right_top_outer"] = Vec2{L, ga_top};
        landmarks_["goal_box_right_top_inner"] = Vec2{L - ga_d, ga_top};
        landmarks_["goal_box_right_bottom_inner"] = Vec2{L - ga_d, ga_bot};
        landmarks_["goal_box_right_bottom_outer"] = Vec2{L, ga_bot};
    }

    // Goal post intersections on goal lines.
    const float g_top = half_W - 0.5f * markings_.goal_width;
    const float g_bot = half_W + 0.5f * markings_.goal_width;
    landmarks_["goal_left_top"] = Vec2{0.0f, g_top};
    landmarks_["goal_left_bottom"] = Vec2{0.0f, g_bot};
    landmarks_["goal_right_top"] = Vec2{L, g_top};
    landmarks_["goal_right_bottom"] = Vec2{L, g_bot};
}

} // namespace replaylark::vision
