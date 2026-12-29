#pragma once

#include "core/Types.hpp"

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace replaylark::vision {

struct PitchMarkings {
    float line_width = 0.12f;
    float center_circle_radius = 9.15f;
    float center_spot_radius = 0.22f;
    float penalty_area_depth = 16.5f;
    float penalty_area_width = 40.32f;
    float goal_area_depth = 5.5f;
    float goal_area_width = 18.32f;
    float penalty_spot_distance = 11.0f;
    float second_penalty_spot_distance = 0.0f;
    float penalty_arc_radius = 9.15f;
    float corner_arc_radius = 1.0f;
    float goal_width = 7.32f;
    float goal_depth = 2.44f;
    bool is_futsal = false;
};

class PitchModel {
public:
    PitchModel();

    static Result<PitchModel> loadFromFile(const std::filesystem::path& json_path);
    static PitchModel createFifa105x68();
    static PitchModel createFutsal40x20();

    const std::string& id() const noexcept { return id_; }
    const std::string& name() const noexcept { return name_; }
    float lengthMeters() const noexcept { return length_m_; }
    float widthMeters() const noexcept { return width_m_; }
    const PitchMarkings& markings() const noexcept { return markings_; }

    const std::map<std::string, Vec2>& landmarks() const noexcept { return landmarks_; }
    std::optional<Vec2> landmark(const std::string& key) const;
    std::vector<std::string> landmarkNames() const;

    bool isInsidePitch(Vec2 pitch_m, float margin_m = 0.0f) const noexcept;

    static float distanceMeters(Vec2 p1, Vec2 p2) noexcept;

private:
    void rebuildLandmarks();

    std::string id_ = "fifa_105x68";
    std::string name_ = "FIFA Standard Pitch (105m x 68m)";
    float length_m_ = 105.0f;
    float width_m_ = 68.0f;
    PitchMarkings markings_;
    std::map<std::string, Vec2> landmarks_;
};

} // namespace replaylark::vision
