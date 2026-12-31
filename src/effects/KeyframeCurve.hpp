#pragma once

#include <nlohmann/json.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace replaylark::effects {

// Canonical 90 kHz rational-tick timeline unit (matches replaylark::timeline::Ticks90k).
using Ticks90k = int64_t;

enum class InterpMode : int {
    Hold = 0,
    Linear = 1,
    CubicBezier = 2,
    MonotonicHermite = 3
};

const char* interpModeToString(InterpMode mode) noexcept;
InterpMode interpModeFromString(const std::string& text) noexcept;

struct Keyframe {
    Ticks90k ticks = 0;
    double value = 0.0;
    InterpMode interp = InterpMode::Linear;
    // Normalized Cubic Bezier handle offsets:
    // out_tangent_x in [0, 1] (control point P1.x relative to segment), out_tangent_y is value delta from k0.value.
    // in_tangent_x in [0, 1] (control point P2.x relative to segment), in_tangent_y is value delta from k1.value.
    double out_tangent_x = 0.3333;
    double out_tangent_y = 0.0;
    double in_tangent_x = 0.6667;
    double in_tangent_y = 0.0;

    void clampTangents() noexcept;
    nlohmann::json toJson() const;
    static Keyframe fromJson(const nlohmann::json& j);
};

// O(log K) sorted-vector keyframe curve engine.
// Guardrail: Segment [k0, k1) interpolation binds STRICTLY to outgoing keyframe k0.interp
// (zero midpoint curve-type discontinuity).
class KeyframeCurve {
public:
    KeyframeCurve() = default;

    bool empty() const noexcept { return keyframes_.empty(); }
    size_t size() const noexcept { return keyframes_.size(); }
    const std::vector<Keyframe>& keyframes() const noexcept { return keyframes_; }

    void clear() noexcept { keyframes_.clear(); }

    // Evaluates the curve at timestamp t in O(log K) via std::upper_bound.
    // Clamps to front().value / back().value outside bounds.
    double evaluate(Ticks90k t, double fallback = 0.0) const noexcept;

    // Inserts or updates a keyframe (merging within tolerance_ticks if provided).
    void upsert(Keyframe kf, Ticks90k tolerance_ticks = 0);

    // Removes the first keyframe within tolerance_ticks of t. Returns true if removed.
    bool removeAt(Ticks90k t, Ticks90k tolerance_ticks = 0);

    // Shifts all keyframe timestamps by delta_ticks (e.g., -trim_delta on left-trim).
    void shiftAll(Ticks90k delta_ticks) noexcept;

    // Navigation helpers for Inspector < Prev / Next > controls.
    std::optional<Ticks90k> prevKeyframe(Ticks90k t) const noexcept;
    std::optional<Ticks90k> nextKeyframe(Ticks90k t) const noexcept;

    nlohmann::json toJson() const;
    static KeyframeCurve fromJson(const nlohmann::json& j);

    // Exposed helper for testing Monotonic Cubic Bezier solver (4-iter Newton-Raphson + bisection guard).
    static double solveBezierParameter(double u, double x1, double x2) noexcept;

private:
    double evaluateMonotonicHermite(size_t seg_idx, Ticks90k t) const noexcept;

    std::vector<Keyframe> keyframes_;
};

} // namespace replaylark::effects
