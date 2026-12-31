#include "effects/KeyframeCurve.hpp"

#include <algorithm>
#include <cmath>

namespace replaylark::effects {

const char* interpModeToString(InterpMode mode) noexcept {
    switch (mode) {
        case InterpMode::Hold:
            return "hold";
        case InterpMode::Linear:
            return "linear";
        case InterpMode::CubicBezier:
            return "cubic_bezier";
        case InterpMode::MonotonicHermite:
            return "monotonic_hermite";
    }
    return "linear";
}

InterpMode interpModeFromString(const std::string& text) noexcept {
    if (text == "hold" || text == "Hold") {
        return InterpMode::Hold;
    }
    if (text == "cubic_bezier" || text == "CubicBezier" || text == "bezier") {
        return InterpMode::CubicBezier;
    }
    if (text == "monotonic_hermite" || text == "MonotonicHermite" || text == "hermite" || text == "smooth") {
        return InterpMode::MonotonicHermite;
    }
    return InterpMode::Linear;
}

void Keyframe::clampTangents() noexcept {
    // Monotonic Cubic Bezier safety: keep x_c1 >= x_0 (0.0) and x_c2 <= x_1 (1.0)
    // so B_x(s) is guaranteed monotonically non-decreasing (single-valued function of time).
    out_tangent_x = std::clamp(out_tangent_x, 0.0, 1.0);
    in_tangent_x = std::clamp(in_tangent_x, 0.0, 1.0);
}

nlohmann::json Keyframe::toJson() const {
    return {
        {"ticks", ticks},
        {"value", value},
        {"interp", interpModeToString(interp)},
        {"outTangentX", out_tangent_x},
        {"outTangentY", out_tangent_y},
        {"inTangentX", in_tangent_x},
        {"inTangentY", in_tangent_y}
    };
}

Keyframe Keyframe::fromJson(const nlohmann::json& j) {
    Keyframe kf;
    if (!j.is_object()) {
        return kf;
    }
    kf.ticks = j.value("ticks", Ticks90k{0});
    kf.value = j.value("value", 0.0);
    if (j.contains("interp") && j["interp"].is_string()) {
        kf.interp = interpModeFromString(j["interp"].get<std::string>());
    }
    kf.out_tangent_x = j.value("outTangentX", 0.3333);
    kf.out_tangent_y = j.value("outTangentY", 0.0);
    kf.in_tangent_x = j.value("inTangentX", 0.6667);
    kf.in_tangent_y = j.value("inTangentY", 0.0);
    kf.clampTangents();
    return kf;
}

double KeyframeCurve::solveBezierParameter(double u, double x1, double x2) noexcept {
    u = std::clamp(u, 0.0, 1.0);
    x1 = std::clamp(x1, 0.0, 1.0);
    x2 = std::clamp(x2, 0.0, 1.0);

    if (u <= 0.0) return 0.0;
    if (u >= 1.0) return 1.0;

    // B_x(s) = 3(1-s)^2 s x1 + 3(1-s) s^2 x2 + s^3
    //        = ((a * s + b) * s + c) * s
    const double c = 3.0 * x1;
    const double b = 3.0 * (x2 - x1) - c;
    const double a = 1.0 - c - b;

    auto evalX = [a, b, c](double s) noexcept -> double {
        return ((a * s + b) * s + c) * s;
    };
    auto evalDx = [a, b, c](double s) noexcept -> double {
        return (3.0 * a * s + 2.0 * b) * s + c;
    };

    double lo = 0.0;
    double hi = 1.0;
    double s = u;

    // 4-iteration Newton-Raphson with safeguarded bisection bracket when derivative nears 0.
    for (int iter = 0; iter < 4; ++iter) {
        const double x = evalX(s);
        const double err = x - u;
        if (std::abs(err) < 1e-7) {
            return s;
        }
        if (err < 0.0) {
            lo = s;
        } else {
            hi = s;
        }

        const double dx = evalDx(s);
        if (std::abs(dx) > 1e-6) {
            const double next_s = s - err / dx;
            if (next_s > lo && next_s < hi) {
                s = next_s;
            } else {
                s = 0.5 * (lo + hi);
            }
        } else {
            s = 0.5 * (lo + hi);
        }
    }

    // One final bisection refinement if residual is still noticeable near flat inflection (x1=1, x2=0).
    for (int iter = 0; iter < 6; ++iter) {
        const double err = evalX(s) - u;
        if (std::abs(err) < 1e-6) {
            break;
        }
        if (err < 0.0) {
            lo = s;
        } else {
            hi = s;
        }
        s = 0.5 * (lo + hi);
    }

    return std::clamp(s, 0.0, 1.0);
}

double KeyframeCurve::evaluateMonotonicHermite(size_t seg_idx, Ticks90k t) const noexcept {
    const size_t n = keyframes_.size();
    if (n == 0) return 0.0;
    if (n == 1) return keyframes_[0].value;
    if (seg_idx >= n - 1) return keyframes_.back().value;

    // Fritsch-Carlson monotonic cubic Hermite spline (zero overshoot on opacity/zoom/gain curves).
    // Compute local secants around seg_idx (only needs neighbors seg_idx - 1, seg_idx, seg_idx + 1).
    auto secant = [&](size_t i) noexcept -> double {
        const double dt = static_cast<double>(keyframes_[i + 1].ticks - keyframes_[i].ticks);
        if (dt <= 0.0) return 0.0;
        return (keyframes_[i + 1].value - keyframes_[i].value) / dt;
    };

    const double d_curr = secant(seg_idx);
    if (std::abs(d_curr) < 1e-15) {
        return keyframes_[seg_idx].value;
    }

    double m0 = d_curr;
    if (seg_idx > 0) {
        const double d_prev = secant(seg_idx - 1);
        if (d_prev * d_curr <= 0.0) {
            m0 = 0.0;
        } else {
            m0 = 0.5 * (d_prev + d_curr);
        }
    }

    double m1 = d_curr;
    if (seg_idx + 2 < n) {
        const double d_next = secant(seg_idx + 1);
        if (d_curr * d_next <= 0.0) {
            m1 = 0.0;
        } else {
            m1 = 0.5 * (d_curr + d_next);
        }
    }

    // Fritsch-Carlson monotonicity constraint: alpha^2 + beta^2 <= 9.
    double alpha = m0 / d_curr;
    double beta = m1 / d_curr;
    if (alpha < 0.0) {
        alpha = 0.0;
        m0 = 0.0;
    }
    if (beta < 0.0) {
        beta = 0.0;
        m1 = 0.0;
    }
    const double r2 = alpha * alpha + beta * beta;
    if (r2 > 9.0) {
        const double tau = 3.0 / std::sqrt(r2);
        m0 = tau * alpha * d_curr;
        m1 = tau * beta * d_curr;
    }

    const Keyframe& k0 = keyframes_[seg_idx];
    const Keyframe& k1 = keyframes_[seg_idx + 1];
    const double h = static_cast<double>(k1.ticks - k0.ticks);
    if (h <= 0.0) {
        return k0.value;
    }

    const double u = std::clamp(static_cast<double>(t - k0.ticks) / h, 0.0, 1.0);
    const double u2 = u * u;
    const double u3 = u2 * u;

    const double h00 = 2.0 * u3 - 3.0 * u2 + 1.0;
    const double h10 = u3 - 2.0 * u2 + u;
    const double h01 = -2.0 * u3 + 3.0 * u2;
    const double h11 = u3 - u2;

    return h00 * k0.value + h10 * h * m0 + h01 * k1.value + h11 * h * m1;
}

double KeyframeCurve::evaluate(Ticks90k t, double fallback) const noexcept {
    if (keyframes_.empty()) {
        return fallback;
    }
    if (keyframes_.size() == 1 || t <= keyframes_.front().ticks) {
        return keyframes_.front().value;
    }
    if (t >= keyframes_.back().ticks) {
        return keyframes_.back().value;
    }

    // O(log K) upper_bound: finds first keyframe with ticks > t.
    const auto it = std::upper_bound(
        keyframes_.begin(),
        keyframes_.end(),
        t,
        [](Ticks90k target, const Keyframe& kf) noexcept {
            return target < kf.ticks;
        }
    );

    if (it == keyframes_.begin()) {
        return keyframes_.front().value;
    }
    if (it == keyframes_.end()) {
        return keyframes_.back().value;
    }

    const size_t idx1 = static_cast<size_t>(it - keyframes_.begin());
    const size_t idx0 = idx1 - 1;
    const Keyframe& k0 = keyframes_[idx0];
    const Keyframe& k1 = keyframes_[idx1];

    const Ticks90k dt = k1.ticks - k0.ticks;
    if (dt <= 0) {
        return k0.value;
    }

    const double u = std::clamp(static_cast<double>(t - k0.ticks) / static_cast<double>(dt), 0.0, 1.0);

    // Segment [k0, k1) interpolation binds STRICTLY to outgoing keyframe k0.interp!
    switch (k0.interp) {
        case InterpMode::Hold:
            return k0.value;

        case InterpMode::Linear:
            return k0.value + (k1.value - k0.value) * u;

        case InterpMode::CubicBezier: {
            const double x1 = std::clamp(k0.out_tangent_x, 0.0, 1.0);
            const double x2 = std::clamp(k1.in_tangent_x, 0.0, 1.0);
            const double s = solveBezierParameter(u, x1, x2);
            const double inv = 1.0 - s;
            const double y0 = k0.value;
            const double y1 = k0.value + k0.out_tangent_y;
            const double y2 = k1.value + k1.in_tangent_y;
            const double y3 = k1.value;
            return inv * inv * inv * y0 +
                   3.0 * inv * inv * s * y1 +
                   3.0 * inv * s * s * y2 +
                   s * s * s * y3;
        }

        case InterpMode::MonotonicHermite:
            return evaluateMonotonicHermite(idx0, t);
    }

    return k0.value + (k1.value - k0.value) * u;
}

void KeyframeCurve::upsert(Keyframe kf, Ticks90k tolerance_ticks) {
    kf.clampTangents();
    const Ticks90k tol = std::max<Ticks90k>(0, tolerance_ticks);

    // Check if an existing keyframe falls within tolerance_ticks.
    for (auto& existing : keyframes_) {
        if (std::abs(existing.ticks - kf.ticks) <= tol) {
            existing = kf;
            std::sort(
                keyframes_.begin(),
                keyframes_.end(),
                [](const Keyframe& a, const Keyframe& b) noexcept {
                    return a.ticks < b.ticks;
                }
            );
            return;
        }
    }

    const auto pos = std::lower_bound(
        keyframes_.begin(),
        keyframes_.end(),
        kf.ticks,
        [](const Keyframe& item, Ticks90k target) noexcept {
            return item.ticks < target;
        }
    );
    keyframes_.insert(pos, kf);
}

bool KeyframeCurve::removeAt(Ticks90k t, Ticks90k tolerance_ticks) {
    const Ticks90k tol = std::max<Ticks90k>(0, tolerance_ticks);
    for (auto it = keyframes_.begin(); it != keyframes_.end(); ++it) {
        if (std::abs(it->ticks - t) <= tol) {
            keyframes_.erase(it);
            return true;
        }
    }
    return false;
}

void KeyframeCurve::shiftAll(Ticks90k delta_ticks) noexcept {
    if (delta_ticks == 0) {
        return;
    }
    for (auto& kf : keyframes_) {
        kf.ticks += delta_ticks;
    }
}

std::optional<Ticks90k> KeyframeCurve::prevKeyframe(Ticks90k t) const noexcept {
    if (keyframes_.empty()) {
        return std::nullopt;
    }
    const auto it = std::lower_bound(
        keyframes_.begin(),
        keyframes_.end(),
        t,
        [](const Keyframe& kf, Ticks90k target) noexcept {
            return kf.ticks < target;
        }
    );
    if (it == keyframes_.begin()) {
        return std::nullopt;
    }
    return std::prev(it)->ticks;
}

std::optional<Ticks90k> KeyframeCurve::nextKeyframe(Ticks90k t) const noexcept {
    if (keyframes_.empty()) {
        return std::nullopt;
    }
    const auto it = std::upper_bound(
        keyframes_.begin(),
        keyframes_.end(),
        t,
        [](Ticks90k target, const Keyframe& kf) noexcept {
            return target < kf.ticks;
        }
    );
    if (it == keyframes_.end()) {
        return std::nullopt;
    }
    return it->ticks;
}

nlohmann::json KeyframeCurve::toJson() const {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& kf : keyframes_) {
        arr.push_back(kf.toJson());
    }
    return arr;
}

KeyframeCurve KeyframeCurve::fromJson(const nlohmann::json& j) {
    KeyframeCurve curve;
    if (!j.is_array()) {
        return curve;
    }
    curve.keyframes_.reserve(j.size());
    for (const auto& item : j) {
        if (item.is_object()) {
            curve.keyframes_.push_back(Keyframe::fromJson(item));
        }
    }
    std::sort(
        curve.keyframes_.begin(),
        curve.keyframes_.end(),
        [](const Keyframe& a, const Keyframe& b) noexcept {
            return a.ticks < b.ticks;
        }
    );
    return curve;
}

} // namespace replaylark::effects
