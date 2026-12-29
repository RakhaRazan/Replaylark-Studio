#include "telestration/AnimationEvaluator.hpp"

#include <algorithm>
#include <cmath>

namespace replaylark::telestration {

float AnimationEvaluator::applyEasing(float t, EasingType easing) noexcept {
    const float x = std::clamp(t, 0.0f, 1.0f);
    switch (easing) {
        case EasingType::Linear:
            return x;
        case EasingType::EaseOutCubic: {
            const float inv = 1.0f - x;
            return 1.0f - inv * inv * inv;
        }
        case EasingType::EaseInOutCubic: {
            if (x < 0.5f) {
                return 4.0f * x * x * x;
            }
            const float f = -2.0f * x + 2.0f;
            return 1.0f - (f * f * f) * 0.5f;
        }
    }
    return x;
}

AnimationState AnimationEvaluator::evaluate(
    int64_t scene_time_ms,
    const AnimationTiming& timing
) noexcept {
    AnimationState st;
    if (timing.duration_ms <= 0) {
        return st;
    }

    const int64_t end_ms = timing.start_offset_ms + timing.duration_ms;
    if (scene_time_ms < timing.start_offset_ms || scene_time_ms > end_ms) {
        return st;
    }

    st.active = true;
    const int64_t elapsed = scene_time_ms - timing.start_offset_ms;
    const int64_t remaining = end_ms - scene_time_ms;

    float in_factor = 1.0f;
    if (timing.anim_in_ms > 0 && elapsed < timing.anim_in_ms) {
        const float u = static_cast<float>(elapsed) / static_cast<float>(timing.anim_in_ms);
        in_factor = applyEasing(u, timing.easing);
    }

    float out_factor = 1.0f;
    if (timing.anim_out_ms > 0 && remaining < timing.anim_out_ms) {
        const float u = static_cast<float>(remaining) / static_cast<float>(timing.anim_out_ms);
        out_factor = applyEasing(u, timing.easing);
    }

    st.draw_progress = std::clamp(in_factor, 0.0f, 1.0f);
    st.alpha = std::clamp(in_factor * out_factor, 0.0f, 1.0f);
    return st;
}

} // namespace replaylark::telestration
