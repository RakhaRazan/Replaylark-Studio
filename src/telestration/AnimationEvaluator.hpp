#pragma once

#include <cstdint>
#include <string>

namespace replaylark::telestration {

enum class EasingType : int {
    Linear = 0,
    EaseOutCubic = 1,
    EaseInOutCubic = 2
};

inline const char* easingToString(EasingType easing) noexcept {
    switch (easing) {
        case EasingType::Linear: return "linear";
        case EasingType::EaseOutCubic: return "ease_out_cubic";
        case EasingType::EaseInOutCubic: return "ease_in_out_cubic";
    }
    return "ease_out_cubic";
}

inline EasingType easingFromString(const std::string& name) noexcept {
    if (name == "linear") {
        return EasingType::Linear;
    }
    if (name == "ease_in_out_cubic" || name == "ease_in_out") {
        return EasingType::EaseInOutCubic;
    }
    return EasingType::EaseOutCubic;
}

struct AnimationTiming {
    int64_t start_offset_ms = 0;
    int64_t duration_ms = 4000;
    int64_t anim_in_ms = 250;
    int64_t anim_out_ms = 250;
    EasingType easing = EasingType::EaseOutCubic;
};

struct AnimationState {
    bool active = false;
    float alpha = 0.0f;         // [0.0 .. 1.0] opacity envelope (in + out)
    float draw_progress = 0.0f; // [0.0 .. 1.0] entrance growth progress
};

class AnimationEvaluator {
public:
    static float applyEasing(float t, EasingType easing) noexcept;
    static AnimationState evaluate(
        int64_t scene_time_ms,
        const AnimationTiming& timing
    ) noexcept;
};

} // namespace replaylark::telestration
