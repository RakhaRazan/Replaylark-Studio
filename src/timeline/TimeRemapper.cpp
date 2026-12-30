#include "timeline/TimeRemapper.hpp"

#include <algorithm>
#include <cmath>

namespace replaylark::timeline {

namespace {

double safePlaybackRate(double rate) noexcept {
    return rate > 0.01 ? rate : 1.0;
}

TimecodeMs sourceDeltaToTimelineMs(TimecodeMs src_delta_ms, double rate) noexcept {
    if (src_delta_ms <= 0) {
        return 0;
    }
    if (rate == 1.0) {
        return src_delta_ms;
    }
    return static_cast<TimecodeMs>(std::llround(static_cast<double>(src_delta_ms) / rate));
}

TimecodeMs timelineDeltaToSourceMs(TimecodeMs tl_delta_ms, double rate) noexcept {
    if (tl_delta_ms <= 0) {
        return 0;
    }
    if (rate == 1.0) {
        return tl_delta_ms;
    }
    return static_cast<TimecodeMs>(std::llround(static_cast<double>(tl_delta_ms) * rate));
}

// Piecewise-linear inverse-speed segment over source interval [s0, s1]:
// dt/ds = u(s) = u0 + (u1 - u0) * (s - s0) / (s1 - s0), where u(s) = 1.0 / (base_rate * speed(s)).
// Strictly positive u(s) guarantees exact closed-form monotonic integration and analytical inversion.
struct InvSpeedPiece {
    double s0 = 0.0;
    double s1 = 0.0;
    double u0 = 1.0;
    double u1 = 1.0;
    double dt_total = 0.0;
};

double integratePiece(const InvSpeedPiece& p, double s) noexcept {
    const double ds = std::clamp(s - p.s0, 0.0, p.s1 - p.s0);
    const double len = p.s1 - p.s0;
    if (len <= 1.0e-9) {
        return 0.0;
    }
    return p.u0 * ds + 0.5 * ((p.u1 - p.u0) / len) * ds * ds;
}

double invertPiece(const InvSpeedPiece& p, double dt, float* out_speed, double base_rate) noexcept {
    const double clamped_dt = std::clamp(dt, 0.0, p.dt_total);
    const double len = p.s1 - p.s0;
    if (len <= 1.0e-9) {
        if (out_speed) *out_speed = static_cast<float>(1.0 / (p.u0 * base_rate));
        return p.s0;
    }
    double ds = 0.0;
    if (std::abs(p.u1 - p.u0) < 1.0e-9) {
        ds = clamped_dt / p.u0;
    } else {
        const double a = 0.5 * (p.u1 - p.u0) / len;
        const double b = p.u0;
        const double disc = std::max(0.0, b * b + 4.0 * a * clamped_dt);
        ds = (-b + std::sqrt(disc)) / (2.0 * a);
    }
    ds = std::clamp(ds, 0.0, len);
    if (out_speed != nullptr) {
        const double u_here = p.u0 + (p.u1 - p.u0) * (ds / len);
        *out_speed = static_cast<float>(std::clamp(1.0 / (u_here * base_rate), 0.20, 4.0));
    }
    return p.s0 + ds;
}

std::vector<InvSpeedPiece> buildSpeedPieces(const TimelineStrip& strip) {
    const double base_rate = safePlaybackRate(strip.playback_rate);
    const double u_base = 1.0 / base_rate;
    const double s_min = static_cast<double>(strip.source_in_ms);
    const double s_max = static_cast<double>(std::max(strip.source_in_ms, strip.source_out_ms));

    std::vector<InvSpeedPiece> pieces;
    if (s_max <= s_min) {
        return pieces;
    }

    auto pushPiece = [&](double a, double b, double ua, double ub) {
        if (b <= a + 1.0e-6) return;
        InvSpeedPiece p;
        p.s0 = a;
        p.s1 = b;
        p.u0 = ua;
        p.u1 = ub;
        p.dt_total = 0.5 * (ua + ub) * (b - a);
        pieces.push_back(p);
    };

    // Collect valid, clamped, sorted, non-overlapping speed ramp segments within [s_min, s_max].
    std::vector<SpeedRampSegment> ramps;
    for (auto r : strip.speed_ramps) {
        r.clamp();
        r.source_start_ms = std::clamp(r.source_start_ms, strip.source_in_ms, strip.source_out_ms);
        r.source_end_ms = std::clamp(r.source_end_ms, strip.source_in_ms, strip.source_out_ms);
        if (r.source_end_ms > r.source_start_ms && std::abs(r.speed - 1.0f) > 1.0e-4f) {
            r.ease_ms = std::clamp(r.ease_ms, TimecodeMs{0}, (r.source_end_ms - r.source_start_ms) / 2);
            ramps.push_back(r);
        }
    }
    std::sort(
        ramps.begin(),
        ramps.end(),
        [](const SpeedRampSegment& a, const SpeedRampSegment& b) {
            return a.source_start_ms < b.source_start_ms;
        }
    );

    double cursor = s_min;
    for (const auto& r : ramps) {
        const double rs = std::max(cursor, static_cast<double>(r.source_start_ms));
        const double re = static_cast<double>(r.source_end_ms);
        if (re <= rs + 1.0e-6) {
            continue;
        }
        if (rs > cursor) {
            pushPiece(cursor, rs, u_base, u_base);
        }
        const double u_seg = 1.0 / (base_rate * static_cast<double>(r.speed));
        const double ease = std::min(static_cast<double>(r.ease_ms), 0.5 * (re - rs));
        if (ease > 1.0e-6) {
            pushPiece(rs, rs + ease, u_base, u_seg);
            pushPiece(rs + ease, re - ease, u_seg, u_seg);
            pushPiece(re - ease, re, u_seg, u_base);
        } else {
            pushPiece(rs, re, u_seg, u_seg);
        }
        cursor = re;
    }

    if (cursor < s_max) {
        pushPiece(cursor, s_max, u_base, u_base);
    }

    return pieces;
}

double sourceSpanToPlayTimelineMs(
    const std::vector<InvSpeedPiece>& pieces,
    double src_from,
    double src_to
) noexcept {
    if (src_to <= src_from) {
        return 0.0;
    }
    double total = 0.0;
    for (const auto& p : pieces) {
        if (p.s1 <= src_from) continue;
        if (p.s0 >= src_to) break;
        const double a = std::max(p.s0, src_from);
        const double b = std::min(p.s1, src_to);
        if (b > a) {
            total += integratePiece(p, b) - integratePiece(p, a);
        }
    }
    return total;
}

double playTimelineDeltaToSourceMs(
    const std::vector<InvSpeedPiece>& pieces,
    double src_start,
    double tl_delta,
    double base_rate,
    float* out_speed
) noexcept {
    if (tl_delta <= 0.0 || pieces.empty()) {
        if (out_speed) *out_speed = 1.0f;
        return src_start;
    }
    double remaining = tl_delta;
    for (const auto& p : pieces) {
        if (p.s1 <= src_start) continue;
        const double seg_start = std::max(p.s0, src_start);
        const double dt_before = integratePiece(p, seg_start);
        const double dt_avail = p.dt_total - dt_before;
        if (remaining <= dt_avail + 1.0e-9) {
            return invertPiece(p, dt_before + remaining, out_speed, base_rate);
        }
        remaining -= dt_avail;
    }
    if (out_speed) *out_speed = 1.0f;
    return pieces.back().s1;
}

} // namespace

TimecodeMs TimeRemapper::clampHoldDurationMs(TimecodeMs hold_duration_ms) noexcept {
    return std::clamp(hold_duration_ms, kMinHoldDurationMs, kMaxHoldDurationMs);
}

std::vector<StopFrameSegment> TimeRemapper::sortedActiveStopFrames(const TimelineStrip& strip) {
    std::vector<StopFrameSegment> active;
    active.reserve(strip.stop_frames.size());

    for (const auto& sf : strip.stop_frames) {
        if (sf.hold_duration_ms <= 0) {
            continue;
        }
        if (sf.anchor_src_ms < strip.source_in_ms || sf.anchor_src_ms > strip.source_out_ms) {
            continue;
        }
        active.push_back(sf);
    }

    std::sort(
        active.begin(),
        active.end(),
        [](const StopFrameSegment& a, const StopFrameSegment& b) {
            if (a.anchor_src_ms != b.anchor_src_ms) {
                return a.anchor_src_ms < b.anchor_src_ms;
            }
            return a.id < b.id;
        }
    );

    return active;
}

TimecodeMs TimeRemapper::effectiveDurationMs(const TimelineStrip& strip) noexcept {
    if (strip.type != StripType::Video) {
        return std::max<TimecodeMs>(0, strip.timeline_duration_ms);
    }

    TimecodeMs total = 0;
    if (strip.speed_ramps.empty()) {
        const double rate = safePlaybackRate(strip.playback_rate);
        const TimecodeMs src_span = std::max<TimecodeMs>(0, strip.source_out_ms - strip.source_in_ms);
        total = sourceDeltaToTimelineMs(src_span, rate);
    } else {
        const auto pieces = buildSpeedPieces(strip);
        double play_ms = 0.0;
        for (const auto& p : pieces) {
            play_ms += p.dt_total;
        }
        total = static_cast<TimecodeMs>(std::llround(play_ms));
    }

    for (const auto& sf : strip.stop_frames) {
        if (sf.hold_duration_ms > 0 &&
            sf.anchor_src_ms >= strip.source_in_ms &&
            sf.anchor_src_ms <= strip.source_out_ms) {
            total += sf.hold_duration_ms;
        }
    }
    return total;
}

RemapSample TimeRemapper::mapTimelineToSource(const TimelineStrip& strip, TimecodeMs timeline_ms) {
    RemapSample sample;
    const double rate = safePlaybackRate(strip.playback_rate);
    const TimecodeMs eff_dur = effectiveDurationMs(strip);
    const TimecodeMs local_t = timeline_ms - strip.timeline_start_ms;

    if (local_t < 0) {
        sample.source_ms = strip.source_in_ms;
        sample.in_range = false;
        return sample;
    }

    if (local_t > eff_dur) {
        sample.source_ms = strip.source_out_ms;
        sample.in_range = false;
        return sample;
    }

    sample.in_range = true;

    if (strip.type != StripType::Video) {
        sample.source_ms = std::clamp(
            strip.source_in_ms + timelineDeltaToSourceMs(local_t, rate),
            strip.source_in_ms,
            std::max(strip.source_in_ms, strip.source_out_ms)
        );
        return sample;
    }

    const auto active = sortedActiveStopFrames(strip);
    const bool has_ramps = !strip.speed_ramps.empty();

    if (!has_ramps) {
        TimecodeMs cursor_tl = 0;
        TimecodeMs cursor_src = strip.source_in_ms;

        for (const auto& sf : active) {
            const TimecodeMs src_delta = std::max<TimecodeMs>(0, sf.anchor_src_ms - cursor_src);
            const TimecodeMs play_dt = sourceDeltaToTimelineMs(src_delta, rate);

            if (local_t < cursor_tl + play_dt) {
                const TimecodeMs elapsed_play = local_t - cursor_tl;
                sample.source_ms = std::clamp(
                    cursor_src + timelineDeltaToSourceMs(elapsed_play, rate),
                    strip.source_in_ms,
                    strip.source_out_ms
                );
                return sample;
            }

            cursor_tl += play_dt;
            cursor_src = sf.anchor_src_ms;

            if (local_t >= cursor_tl && local_t < cursor_tl + sf.hold_duration_ms) {
                sample.source_ms = sf.anchor_src_ms;
                sample.is_frozen = true;
                sample.stop_frame_id = sf.id;
                sample.freeze_elapsed_ms = local_t - cursor_tl;
                sample.freeze_duration_ms = sf.hold_duration_ms;
                sample.active_speed = 0.0f;
                return sample;
            }

            cursor_tl += sf.hold_duration_ms;
        }

        const TimecodeMs trailing_tl = local_t - cursor_tl;
        sample.source_ms = std::clamp(
            cursor_src + timelineDeltaToSourceMs(trailing_tl, rate),
            strip.source_in_ms,
            strip.source_out_ms
        );
        return sample;
    }

    // Analytical speed-ramp + stop-frame mapping.
    const auto pieces = buildSpeedPieces(strip);
    double cursor_tl = 0.0;
    double cursor_src = static_cast<double>(strip.source_in_ms);
    const double target_tl = static_cast<double>(local_t);

    for (const auto& sf : active) {
        const double anchor = static_cast<double>(sf.anchor_src_ms);
        const double play_dt = sourceSpanToPlayTimelineMs(pieces, cursor_src, anchor);

        if (target_tl < cursor_tl + play_dt) {
            const double elapsed_play = target_tl - cursor_tl;
            float spd = 1.0f;
            const double src_val = playTimelineDeltaToSourceMs(pieces, cursor_src, elapsed_play, rate, &spd);
            sample.source_ms = std::clamp(
                static_cast<TimecodeMs>(std::llround(src_val)),
                strip.source_in_ms,
                strip.source_out_ms
            );
            sample.active_speed = spd;
            return sample;
        }

        cursor_tl += play_dt;
        cursor_src = anchor;

        const double hold_d = static_cast<double>(sf.hold_duration_ms);
        if (target_tl >= cursor_tl && target_tl < cursor_tl + hold_d) {
            sample.source_ms = sf.anchor_src_ms;
            sample.is_frozen = true;
            sample.stop_frame_id = sf.id;
            sample.freeze_elapsed_ms = static_cast<TimecodeMs>(std::llround(target_tl - cursor_tl));
            sample.freeze_duration_ms = sf.hold_duration_ms;
            sample.active_speed = 0.0f;
            return sample;
        }

        cursor_tl += hold_d;
    }

    const double trailing_tl = target_tl - cursor_tl;
    float spd = 1.0f;
    const double src_val = playTimelineDeltaToSourceMs(pieces, cursor_src, trailing_tl, rate, &spd);
    sample.source_ms = std::clamp(
        static_cast<TimecodeMs>(std::llround(src_val)),
        strip.source_in_ms,
        strip.source_out_ms
    );
    sample.active_speed = spd;
    return sample;
}

TimecodeMs TimeRemapper::mapSourceToTimeline(const TimelineStrip& strip, TimecodeMs source_ms) {
    const double rate = safePlaybackRate(strip.playback_rate);
    const TimecodeMs clamped_src = std::clamp(
        source_ms,
        strip.source_in_ms,
        std::max(strip.source_in_ms, strip.source_out_ms)
    );

    TimecodeMs base_play = 0;
    if (strip.speed_ramps.empty() || strip.type != StripType::Video) {
        base_play = sourceDeltaToTimelineMs(clamped_src - strip.source_in_ms, rate);
    } else {
        const auto pieces = buildSpeedPieces(strip);
        const double play_d = sourceSpanToPlayTimelineMs(
            pieces,
            static_cast<double>(strip.source_in_ms),
            static_cast<double>(clamped_src)
        );
        base_play = static_cast<TimecodeMs>(std::llround(play_d));
    }

    if (strip.type != StripType::Video) {
        return strip.timeline_start_ms + base_play;
    }

    const auto active = sortedActiveStopFrames(strip);
    TimecodeMs prior_holds = 0;
    for (const auto& sf : active) {
        if (sf.anchor_src_ms < clamped_src) {
            prior_holds += sf.hold_duration_ms;
        }
    }

    return strip.timeline_start_ms + base_play + prior_holds;
}

TimecodeMs TimeRemapper::stopFrameTimelineStartMs(
    const TimelineStrip& strip,
    const std::string& stop_frame_id
) {
    const double rate = safePlaybackRate(strip.playback_rate);
    const auto active = sortedActiveStopFrames(strip);

    if (strip.speed_ramps.empty()) {
        TimecodeMs cursor_tl = 0;
        TimecodeMs cursor_src = strip.source_in_ms;

        for (const auto& sf : active) {
            const TimecodeMs src_delta = std::max<TimecodeMs>(0, sf.anchor_src_ms - cursor_src);
            cursor_tl += sourceDeltaToTimelineMs(src_delta, rate);
            cursor_src = sf.anchor_src_ms;

            if (sf.id == stop_frame_id) {
                return strip.timeline_start_ms + cursor_tl;
            }

            cursor_tl += sf.hold_duration_ms;
        }

        return strip.timeline_start_ms;
    }

    const auto pieces = buildSpeedPieces(strip);
    double cursor_tl = 0.0;
    double cursor_src = static_cast<double>(strip.source_in_ms);
    for (const auto& sf : active) {
        const double anchor = static_cast<double>(sf.anchor_src_ms);
        cursor_tl += sourceSpanToPlayTimelineMs(pieces, cursor_src, anchor);
        cursor_src = anchor;
        if (sf.id == stop_frame_id) {
            return strip.timeline_start_ms + static_cast<TimecodeMs>(std::llround(cursor_tl));
        }
        cursor_tl += static_cast<double>(sf.hold_duration_ms);
    }

    return strip.timeline_start_ms;
}

void TimeRemapper::processSpeedRampAudio(
    const float* src_stereo,
    size_t src_frames,
    float speed,
    bool mute_during_slowmo,
    int sample_rate,
    std::vector<float>& out_stereo
) {
    out_stereo.clear();
    if (src_stereo == nullptr || src_frames == 0) {
        return;
    }

    const float clamped_speed = std::clamp(speed, SpeedRampSegment::kMinSpeed, SpeedRampSegment::kMaxSpeed);

    // Native 1.0x passthrough with zero modification.
    if (std::abs(clamped_speed - 1.0f) < 1.0e-3f) {
        out_stereo.assign(src_stereo, src_stereo + src_frames * 2u);
        return;
    }

    const size_t out_frames = std::max<size_t>(
        1,
        static_cast<size_t>(std::llround(static_cast<double>(src_frames) / static_cast<double>(clamped_speed)))
    );
    out_stereo.resize(out_frames * 2u, 0.0f);

    if (mute_during_slowmo && clamped_speed < 0.999f) {
        return; // Clean digital silence
    }

    // Subtle -9 dB ducking during slow-mo (~0.3548 linear gain) for clean broadcast feel.
    const float gain = (clamped_speed < 0.999f) ? std::pow(10.0f, -9.0f / 20.0f) : 1.0f;
    const size_t fade_frames = std::min<size_t>(
        out_frames / 2,
        static_cast<size_t>(std::max(1, (std::max(8000, sample_rate) * 25) / 1000))
    );

    for (size_t i = 0; i < out_frames; ++i) {
        const double src_pos = static_cast<double>(i) * static_cast<double>(clamped_speed);
        const size_t idx0 = std::min(src_frames - 1, static_cast<size_t>(src_pos));
        const size_t idx1 = std::min(src_frames - 1, idx0 + 1);
        const float frac = static_cast<float>(src_pos - static_cast<double>(idx0));

        float l = src_stereo[idx0 * 2u + 0u] * (1.0f - frac) + src_stereo[idx1 * 2u + 0u] * frac;
        float r = src_stereo[idx0 * 2u + 1u] * (1.0f - frac) + src_stereo[idx1 * 2u + 1u] * frac;

        float env = 1.0f;
        if (fade_frames > 0) {
            if (i < fade_frames) {
                env = std::min(env, static_cast<float>(i) / static_cast<float>(fade_frames));
            }
            if (i + fade_frames >= out_frames) {
                env = std::min(env, static_cast<float>(out_frames - 1 - i) / static_cast<float>(fade_frames));
            }
        }

        out_stereo[i * 2u + 0u] = std::tanh(l * gain * env);
        out_stereo[i * 2u + 1u] = std::tanh(r * gain * env);
    }
}

} // namespace replaylark::timeline
