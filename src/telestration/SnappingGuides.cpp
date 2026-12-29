#include "telestration/SnappingGuides.hpp"

#include <cmath>

namespace replaylark::telestration {

namespace {

struct SnapCandidate {
    float coord = 0.0f;
    const char* label = "";
};

} // namespace

SnapResult SnappingGuides::snapPoint(
    Vec2 candidate_px,
    float viewport_w,
    float viewport_h,
    const std::vector<SiblingSnapBox>& siblings,
    float threshold_px
) {
    SnapResult res;
    res.snapped_px = candidate_px;

    if (viewport_w <= 1.0f || viewport_h <= 1.0f || threshold_px <= 0.0f) {
        return res;
    }

    std::vector<SnapCandidate> x_targets = {
        {viewport_w * 0.5f, "viewport_center_x"},
        {viewport_w / 3.0f, "viewport_third_left"},
        {(viewport_w * 2.0f) / 3.0f, "viewport_third_right"}
    };
    std::vector<SnapCandidate> y_targets = {
        {viewport_h * 0.5f, "viewport_center_y"},
        {viewport_h / 3.0f, "viewport_third_top"},
        {(viewport_h * 2.0f) / 3.0f, "viewport_third_bottom"}
    };

    for (const auto& sib : siblings) {
        if (sib.bounds_px.w <= 0.0f && sib.bounds_px.h <= 0.0f) {
            continue;
        }
        const float cx = sib.bounds_px.x + 0.5f * sib.bounds_px.w;
        const float cy = sib.bounds_px.y + 0.5f * sib.bounds_px.h;
        x_targets.push_back({sib.bounds_px.x, "sibling_left"});
        x_targets.push_back({cx, "sibling_center_x"});
        x_targets.push_back({sib.bounds_px.x + sib.bounds_px.w, "sibling_right"});

        y_targets.push_back({sib.bounds_px.y, "sibling_top"});
        y_targets.push_back({cy, "sibling_center_y"});
        y_targets.push_back({sib.bounds_px.y + sib.bounds_px.h, "sibling_bottom"});
    }

    float best_dx = threshold_px + 1.0f;
    SnapCandidate best_x{};
    for (const auto& t : x_targets) {
        const float d = std::abs(candidate_px.x - t.coord);
        if (d <= threshold_px && d < best_dx) {
            best_dx = d;
            best_x = t;
            res.snapped_x = true;
        }
    }
    if (res.snapped_x) {
        res.snapped_px.x = best_x.coord;
        res.guides.push_back(SnapGuideLine{true, best_x.coord, best_x.label});
    }

    float best_dy = threshold_px + 1.0f;
    SnapCandidate best_y{};
    for (const auto& t : y_targets) {
        const float d = std::abs(candidate_px.y - t.coord);
        if (d <= threshold_px && d < best_dy) {
            best_dy = d;
            best_y = t;
            res.snapped_y = true;
        }
    }
    if (res.snapped_y) {
        res.snapped_px.y = best_y.coord;
        res.guides.push_back(SnapGuideLine{false, best_y.coord, best_y.label});
    }

    return res;
}

SnapResult SnappingGuides::snapRectCenter(
    const RectF& candidate_rect,
    float viewport_w,
    float viewport_h,
    const std::vector<SiblingSnapBox>& siblings,
    float threshold_px
) {
    const Vec2 center{
        candidate_rect.x + 0.5f * candidate_rect.w,
        candidate_rect.y + 0.5f * candidate_rect.h
    };
    return snapPoint(center, viewport_w, viewport_h, siblings, threshold_px);
}

} // namespace replaylark::telestration
