#pragma once

#include "core/Types.hpp"

#include <string>
#include <vector>

namespace replaylark::telestration {

struct SnapGuideLine {
    bool vertical = true; // true = vertical X line, false = horizontal Y line
    float coord_px = 0.0f;
    std::string label;
};

struct SiblingSnapBox {
    std::string object_id;
    RectF bounds_px;
};

struct SnapResult {
    Vec2 snapped_px;
    bool snapped_x = false;
    bool snapped_y = false;
    std::vector<SnapGuideLine> guides;
};

class SnappingGuides {
public:
    static SnapResult snapPoint(
        Vec2 candidate_px,
        float viewport_w,
        float viewport_h,
        const std::vector<SiblingSnapBox>& siblings,
        float threshold_px = 8.0f
    );

    static SnapResult snapRectCenter(
        const RectF& candidate_rect,
        float viewport_w,
        float viewport_h,
        const std::vector<SiblingSnapBox>& siblings,
        float threshold_px = 8.0f
    );
};

} // namespace replaylark::telestration
