#include "media/AudioMasterBus.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace replaylark::media {

namespace {
constexpr float kHalfPi = 1.57079632679489661923f;
constexpr float kClipThresholdDb = -0.3f;
} // namespace

AudioMasterBus::AudioMasterBus() {
    video_bus_.reserve(4096 * 2);
    music_bus_.reserve(4096 * 2);
    vo_bus_.reserve(4096 * 2);
    strip_scratch_.reserve(4096 * 2);
    duck_scratch_.reserve(4096 * 2);
    music_duck_gain_.reserve(4096);
    overlap_scratch_.reserve(8);
    reset();
}

void AudioMasterBus::reset() noexcept {
    limiter_gain_ = 1.0f;
    duck_reduction_db_.store(0.0f, std::memory_order_release);
}

float AudioMasterBus::dbToLinear(float db) noexcept {
    if (db <= -96.0f) {
        return 0.0f;
    }
    return std::pow(10.0f, db / 20.0f);
}

float AudioMasterBus::linearToDb(float lin) noexcept {
    if (lin <= 1e-6f) {
        return -60.0f;
    }
    return std::clamp(20.0f * std::log10(lin), -60.0f, 24.0f);
}

float AudioMasterBus::evaluateFadeGain(float u, const std::string& fade_curve) noexcept {
    const float t = std::clamp(u, 0.0f, 1.0f);
    if (fade_curve == "linear") {
        return t;
    }
    if (fade_curve == "s_curve") {
        return t * t * (3.0f - 2.0f * t);
    }
    // Default: "equal_power"
    return std::sin(t * kHalfPi);
}

void AudioMasterBus::evaluateEqualPowerCrossfade(float u, float& w_out, float& w_in) noexcept {
    const float t = std::clamp(u, 0.0f, 1.0f);
    w_out = std::cos(t * kHalfPi);
    w_in = std::sin(t * kHalfPi);
}

void AudioMasterBus::applyPerSampleGainRamp(
    float* stereo_interleaved,
    size_t frame_count,
    float start_gain,
    float end_gain
) noexcept {
    if (stereo_interleaved == nullptr || frame_count == 0) {
        return;
    }
    if (frame_count == 1) {
        const float g = 0.5f * (start_gain + end_gain);
        stereo_interleaved[0] *= g;
        stereo_interleaved[1] *= g;
        return;
    }
    const float inv_denom = 1.0f / static_cast<float>(frame_count - 1);
    const float dg = end_gain - start_gain;
    for (size_t i = 0; i < frame_count; ++i) {
        const float g = start_gain + dg * (static_cast<float>(i) * inv_denom);
        stereo_interleaved[i * 2] *= g;
        stereo_interleaved[i * 2 + 1] *= g;
    }
}

void AudioMasterBus::applyMasterLimiter(
    float* stereo_interleaved,
    size_t frame_count,
    int sample_rate
) noexcept {
    if (stereo_interleaved == nullptr || frame_count == 0) {
        return;
    }
    const float sr = static_cast<float>(std::max(8000, sample_rate));
    const float attack_coeff = 1.0f - std::exp(-1.0f / (0.0015f * sr));  // 1.5 ms fast peak catch
    const float release_coeff = 1.0f - std::exp(-1.0f / (0.080f * sr));  // 80 ms smooth recovery
    constexpr float kCeiling = 0.96f;
    constexpr float kSoftKnee = 0.92f;

    for (size_t i = 0; i < frame_count; ++i) {
        // Short lookahead window peak scan within the current block (zero latency shift).
        const size_t look_end = std::min(frame_count, i + kLookaheadFrames);
        float window_peak = 0.0f;
        for (size_t k = i; k < look_end; ++k) {
            const float p = std::max(
                std::abs(stereo_interleaved[k * 2]),
                std::abs(stereo_interleaved[k * 2 + 1])
            );
            if (p > window_peak) {
                window_peak = p;
            }
        }

        const float target_gain = (window_peak > kCeiling) ? (kCeiling / window_peak) : 1.0f;
        const float coeff = (target_gain < limiter_gain_) ? attack_coeff : release_coeff;
        limiter_gain_ += coeff * (target_gain - limiter_gain_);
        limiter_gain_ = std::clamp(limiter_gain_, 0.001f, 1.0f);

        float l = stereo_interleaved[i * 2] * limiter_gain_;
        float r = stereo_interleaved[i * 2 + 1] * limiter_gain_;

        // Final smooth tanh soft-clipper above kSoftKnee strictly guaranteeing |out[i]| <= 1.0f.
        auto softClip = [](float x) noexcept -> float {
            const float ax = std::abs(x);
            if (ax <= kSoftKnee) {
                return x;
            }
            const float sign = (x >= 0.0f) ? 1.0f : -1.0f;
            const float excess = (ax - kSoftKnee) / (1.0f - kSoftKnee);
            const float shaped = kSoftKnee + (1.0f - kSoftKnee) * std::tanh(excess);
            return sign * std::min(shaped, 1.0f);
        };

        stereo_interleaved[i * 2] = softClip(l);
        stereo_interleaved[i * 2 + 1] = softClip(r);
    }
}

float AudioMasterBus::computeStripFadeAtTicks(
    const timeline::TimelineStrip& strip,
    timeline::Ticks90k clip_local_ticks
) noexcept {
    const timeline::Ticks90k dur = std::max<timeline::Ticks90k>(1, strip.effectiveDurationTicks());
    float g = 1.0f;

    const timeline::Ticks90k fi = std::clamp<timeline::Ticks90k>(strip.fade_in_ticks, 0, dur);
    if (fi > 0 && clip_local_ticks < fi) {
        const float u = static_cast<float>(std::max<timeline::Ticks90k>(0, clip_local_ticks)) /
                        static_cast<float>(fi);
        g *= evaluateFadeGain(u, strip.fade_curve);
    }

    const timeline::Ticks90k fo = std::clamp<timeline::Ticks90k>(strip.fade_out_ticks, 0, dur);
    if (fo > 0 && clip_local_ticks > (dur - fo)) {
        const timeline::Ticks90k rem = std::max<timeline::Ticks90k>(0, dur - clip_local_ticks);
        const float u = static_cast<float>(rem) / static_cast<float>(fo);
        g *= evaluateFadeGain(u, strip.fade_curve);
    }
    return g;
}

float AudioMasterBus::computeOverlapWeightAtTicks(
    const timeline::SequenceModel& sequence,
    const timeline::TimelineStrip& strip,
    timeline::Ticks90k timeline_ticks
) noexcept {
    if (sequence.overlaps().empty()) {
        return 1.0f;
    }
    float weight = 1.0f;
    sequence.findOverlapsAtTicks(strip.track_index, timeline_ticks, overlap_scratch_);
    for (const auto* ov : overlap_scratch_) {
        const timeline::Ticks90k ov_len = ov->end_ticks - ov->start_ticks;
        if (ov_len <= 0) {
            continue;
        }
        const float u = std::clamp(
            static_cast<float>(timeline_ticks - ov->start_ticks) / static_cast<float>(ov_len),
            0.0f,
            1.0f
        );
        float w_out = 1.0f;
        float w_in = 1.0f;
        evaluateEqualPowerCrossfade(u, w_out, w_in);
        if (ov->front_strip_id == strip.id) {
            weight *= w_out;
        } else if (ov->rear_strip_id == strip.id) {
            weight *= w_in;
        }
    }
    return weight;
}

float AudioMasterBus::computeStripEffectGainLinear(
    const timeline::TimelineStrip& strip,
    timeline::Ticks90k clip_local_ticks,
    float& out_pan
) noexcept {
    out_pan = 0.0f;
    float total_db = std::clamp(strip.gain_db, -24.0f, 12.0f);
    for (const auto& inst : strip.effect_stack.instances()) {
        if (inst.effect_id == "audio_gain_tone" && inst.isActiveAt(clip_local_ticks)) {
            total_db += static_cast<float>(
                effects::EffectStack::evaluateParam(inst, "gain_db", clip_local_ticks)
            );
            out_pan = std::clamp(
                static_cast<float>(effects::EffectStack::evaluateParam(inst, "pan", clip_local_ticks)),
                -1.0f,
                1.0f
            );
        }
    }
    // Preserve linear multiplier from legacy audio_clip.gain if non-1.0.
    const float legacy_gain = (strip.audio_clip.gain > 0.0f) ? strip.audio_clip.gain : 1.0f;
    return dbToLinear(total_db) * legacy_gain;
}

void AudioMasterBus::mixBlock(
    const timeline::SequenceModel& sequence,
    TimecodeMs block_start_ms,
    size_t frame_count,
    int sample_rate,
    const StripPcmProvider& pcm_provider,
    float* out_stereo
) {
    if (out_stereo == nullptr || frame_count == 0) {
        return;
    }
    const size_t total_floats = frame_count * 2u;
    std::memset(out_stereo, 0, total_floats * sizeof(float));

    const int sr = std::max(8000, sample_rate);
    const double ticks_per_sample = static_cast<double>(timeline::kTicksPerSecond) / static_cast<double>(sr);
    const timeline::Ticks90k block_start_ticks = timeline::msToTicks90k(block_start_ms);
    const timeline::Ticks90k block_end_ticks =
        block_start_ticks + static_cast<timeline::Ticks90k>(std::llround(ticks_per_sample * static_cast<double>(frame_count)));

    video_bus_.assign(total_floats, 0.0f);
    music_bus_.assign(total_floats, 0.0f);
    vo_bus_.assign(total_floats, 0.0f);
    strip_scratch_.resize(total_floats);

    for (const auto& strip : sequence.strips()) {
        if (strip.track_index != timeline::kTrackVideo &&
            strip.track_index != timeline::kTrackAudio &&
            strip.track_index != timeline::kTrackVoiceOver) {
            continue;
        }
        if (strip.audio_clip.muted) {
            continue;
        }
        if (!sequence.isTrackAudible(strip.track_index)) {
            continue;
        }

        const timeline::Ticks90k s_start = strip.effectiveStartTicks();
        const timeline::Ticks90k s_end = strip.endTicks();
        if (block_end_ticks <= s_start || block_start_ticks >= s_end) {
            continue;
        }

        std::memset(strip_scratch_.data(), 0, total_floats * sizeof(float));
        if (!pcm_provider || !pcm_provider(strip, block_start_ms, frame_count, sr, strip_scratch_.data())) {
            continue;
        }

        const float track_gain = dbToLinear(sequence.trackState(strip.track_index).gain_db);

        std::vector<float>* dest_bus = &video_bus_;
        if (strip.track_index == timeline::kTrackAudio) {
            dest_bus = &music_bus_;
        } else if (strip.track_index == timeline::kTrackVoiceOver) {
            dest_bus = &vo_bus_;
        }

        // Per-sample gain, fade-in/out, equal-power crossfade, pan, and track gain (ZERO intermediate clipping!).
        for (size_t i = 0; i < frame_count; ++i) {
            const timeline::Ticks90k t_ticks =
                block_start_ticks + static_cast<timeline::Ticks90k>(std::llround(static_cast<double>(i) * ticks_per_sample));
            if (t_ticks < s_start || t_ticks >= s_end) {
                continue;
            }
            const timeline::Ticks90k local_ticks = t_ticks - s_start;
            float pan = 0.0f;
            const float clip_gain = computeStripEffectGainLinear(strip, local_ticks, pan);
            const float fade_gain = computeStripFadeAtTicks(strip, local_ticks);
            const float ov_gain = computeOverlapWeightAtTicks(sequence, strip, t_ticks);
            const float total_g = clip_gain * fade_gain * ov_gain * track_gain;

            // Constant-power stereo pan law.
            const float pan_angle = (pan + 1.0f) * 0.5f * kHalfPi;
            const float pan_l = (std::abs(pan) < 1e-4f) ? 1.0f : (std::cos(pan_angle) * 1.41421356f);
            const float pan_r = (std::abs(pan) < 1e-4f) ? 1.0f : (std::sin(pan_angle) * 1.41421356f);

            (*dest_bus)[i * 2] += strip_scratch_[i * 2] * total_g * pan_l;
            (*dest_bus)[i * 2 + 1] += strip_scratch_[i * 2 + 1] * total_g * pan_r;
        }
    }

    // Compute Voice-Over Auto-Ducking envelope via AudioDuckingProcessor smoothly per sample.
    music_duck_gain_.clear();
    AudioDuckingProcessor::mixWithAutoDucking(
        nullptr,
        nullptr,
        vo_bus_.data(),
        frame_count,
        sr,
        sequence.audioDucking(),
        duck_scratch_,
        &music_duck_gain_
    );

    const auto& dcfg = sequence.audioDucking();
    const float music_duck_db = std::clamp(dcfg.duck_db, -24.0f, 0.0f);
    const float video_duck_db = std::clamp(dcfg.video_bed_duck_db, -24.0f, 0.0f);
    float peak_duck_db = 0.0f;

    // Sum all tracks in full 32-bit float headroom (ZERO intermediate clipping!).
    for (size_t i = 0; i < frame_count; ++i) {
        const float mg = (i < music_duck_gain_.size()) ? std::clamp(music_duck_gain_[i], 0.0f, 1.0f) : 1.0f;
        const float mg_db = (mg < 0.9999f) ? std::min(0.0f, linearToDb(mg)) : 0.0f;
        if (mg_db < peak_duck_db) {
            peak_duck_db = mg_db;
        }
        const float env_ratio = (music_duck_db < -0.01f)
            ? std::clamp(mg_db / music_duck_db, 0.0f, 1.0f)
            : 0.0f;
        const float vg = dcfg.enabled ? dbToLinear(video_duck_db * env_ratio) : 1.0f;

        out_stereo[i * 2] = video_bus_[i * 2] * vg + music_bus_[i * 2] * mg + vo_bus_[i * 2];
        out_stereo[i * 2 + 1] = video_bus_[i * 2 + 1] * vg + music_bus_[i * 2 + 1] * mg + vo_bus_[i * 2 + 1];
    }

    // ONE single post-mix lookahead peak limiter + tanh soft-clipper guaranteeing |out[i]| <= 1.0f.
    applyMasterLimiter(out_stereo, frame_count, sr);
    updateMetersLockFree(out_stereo, frame_count, peak_duck_db);
}

void AudioMasterBus::updateMetersLockFree(
    const float* stereo,
    size_t frame_count,
    float duck_db
) noexcept {
    duck_reduction_db_.store(duck_db, std::memory_order_release);
    if (stereo == nullptr || frame_count == 0) {
        return;
    }

    double sum_sq_l = 0.0;
    double sum_sq_r = 0.0;
    float peak_l = 0.0f;
    float peak_r = 0.0f;

    for (size_t i = 0; i < frame_count; ++i) {
        const float l = stereo[i * 2];
        const float r = stereo[i * 2 + 1];
        const float al = std::abs(l);
        const float ar = std::abs(r);
        if (al > peak_l) peak_l = al;
        if (ar > peak_r) peak_r = ar;
        sum_sq_l += static_cast<double>(l) * static_cast<double>(l);
        sum_sq_r += static_cast<double>(r) * static_cast<double>(r);
    }

    const float rms_l_db = std::clamp(linearToDb(static_cast<float>(std::sqrt(sum_sq_l / static_cast<double>(frame_count)))), -60.0f, 0.0f);
    const float rms_r_db = std::clamp(linearToDb(static_cast<float>(std::sqrt(sum_sq_r / static_cast<double>(frame_count)))), -60.0f, 0.0f);
    const float peak_l_db = std::clamp(linearToDb(peak_l), -60.0f, 0.0f);
    const float peak_r_db = std::clamp(linearToDb(peak_r), -60.0f, 0.0f);

    left_rms_db_.store(rms_l_db, std::memory_order_release);
    right_rms_db_.store(rms_r_db, std::memory_order_release);
    left_peak_db_.store(peak_l_db, std::memory_order_release);
    right_peak_db_.store(peak_r_db, std::memory_order_release);

    if (peak_l_db > kClipThresholdDb) {
        clip_left_.store(true, std::memory_order_release);
    }
    if (peak_r_db > kClipThresholdDb) {
        clip_right_.store(true, std::memory_order_release);
    }
}

MasterMeterSnapshot AudioMasterBus::meterSnapshot() const noexcept {
    MasterMeterSnapshot s;
    s.left_rms_db = left_rms_db_.load(std::memory_order_acquire);
    s.right_rms_db = right_rms_db_.load(std::memory_order_acquire);
    s.left_peak_db = left_peak_db_.load(std::memory_order_acquire);
    s.right_peak_db = right_peak_db_.load(std::memory_order_acquire);
    s.duck_reduction_db = duck_reduction_db_.load(std::memory_order_acquire);
    s.clip_left = clip_left_.load(std::memory_order_acquire);
    s.clip_right = clip_right_.load(std::memory_order_acquire);
    return s;
}

void AudioMasterBus::resetClipLatch() noexcept {
    clip_left_.store(false, std::memory_order_release);
    clip_right_.store(false, std::memory_order_release);
}

} // namespace replaylark::media
