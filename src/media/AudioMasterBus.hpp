#pragma once

#include "core/Types.hpp"
#include "media/WaveformExtractor.hpp"
#include "timeline/SequenceModel.hpp"

#include <atomic>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace replaylark::media {

struct MasterMeterSnapshot {
    float left_rms_db = -60.0f;
    float right_rms_db = -60.0f;
    float left_peak_db = -60.0f;
    float right_peak_db = -60.0f;
    float duck_reduction_db = 0.0f; // <= 0.0 dB (e.g., -12.0 dB when ducking)
    bool clip_left = false;
    bool clip_right = false;
};

// Pro 32-bit float Audio Master Bus:
// - Full 32-bit float headroom through multi-track summing (ZERO intermediate [-1, 1] clipping)
// - Per-sample ramped clip gain, fade-in/fade-out, track Mute/Solo/Gain, and equal-power crossfades
// - Smooth Voice-Over Auto-Ducking via AudioDuckingProcessor
// - Single post-mix lookahead peak limiter + tanh soft-clipper guaranteeing |out[i]| <= 1.0f
class AudioMasterBus {
public:
    static constexpr int kDefaultSampleRate = 48000;
    static constexpr size_t kLookaheadFrames = 64; // ~1.33 ms lookahead at 48 kHz

    AudioMasterBus();

    void reset() noexcept;

    // Pure math helpers (unit-tested).
    static float dbToLinear(float db) noexcept;
    static float linearToDb(float lin) noexcept;

    // Evaluates fade curve u in [0, 1] -> gain in [0, 1].
    // Supports "equal_power" (sin(u*pi/2)), "linear" (u), and "s_curve" (smoothstep).
    static float evaluateFadeGain(float u, const std::string& fade_curve) noexcept;

    // Equal-power crossfade weights: w_out = cos(u*pi/2), w_in = sin(u*pi/2), w_out^2 + w_in^2 == 1.0.
    static void evaluateEqualPowerCrossfade(float u, float& w_out, float& w_in) noexcept;

    // Per-sample linearly ramped gain (click-free, zero buffer-step discontinuities).
    static void applyPerSampleGainRamp(
        float* stereo_interleaved,
        size_t frame_count,
        float start_gain,
        float end_gain
    ) noexcept;

    // Single post-mix lookahead peak limiter + tanh soft-clipper guaranteeing |out[i]| <= 1.0f.
    void applyMasterLimiter(
        float* stereo_interleaved,
        size_t frame_count,
        int sample_rate = kDefaultSampleRate
    ) noexcept;

    // Callback providing raw 32-bit float stereo PCM for a given strip over [block_start_ms, block_start_ms + dur].
    // Should write frame_count * 2 floats into out_stereo (returns true if audio was supplied).
    using StripPcmProvider = std::function<bool(
        const timeline::TimelineStrip& strip,
        TimecodeMs block_start_ms,
        size_t frame_count,
        int sample_rate,
        float* out_stereo
    )>;

    // Mixes all audible strips from sequence at block_start_ms into out_stereo (frame_count * 2 floats).
    void mixBlock(
        const timeline::SequenceModel& sequence,
        TimecodeMs block_start_ms,
        size_t frame_count,
        int sample_rate,
        const StripPcmProvider& pcm_provider,
        float* out_stereo
    );

    // Lock-free telemetry accessors.
    float duckReductionDb() const noexcept {
        return duck_reduction_db_.load(std::memory_order_acquire);
    }
    MasterMeterSnapshot meterSnapshot() const noexcept;
    void resetClipLatch() noexcept;

private:
    static float computeStripFadeAtTicks(
        const timeline::TimelineStrip& strip,
        timeline::Ticks90k clip_local_ticks
    ) noexcept;

    float computeOverlapWeightAtTicks(
        const timeline::SequenceModel& sequence,
        const timeline::TimelineStrip& strip,
        timeline::Ticks90k timeline_ticks
    ) noexcept;

    static float computeStripEffectGainLinear(
        const timeline::TimelineStrip& strip,
        timeline::Ticks90k clip_local_ticks,
        float& out_pan
    ) noexcept;

    void updateMetersLockFree(const float* stereo, size_t frame_count, float duck_db) noexcept;

    float limiter_gain_ = 1.0f;

    // Reusable scratch buffers (zero heap allocation after warm-up).
    std::vector<float> video_bus_;
    std::vector<float> music_bus_;
    std::vector<float> vo_bus_;
    std::vector<float> strip_scratch_;
    std::vector<float> duck_scratch_;
    std::vector<float> music_duck_gain_;
    std::vector<const timeline::OverlapTransition*> overlap_scratch_;

    // Lock-free meter atomics.
    std::atomic<float> left_rms_db_{-60.0f};
    std::atomic<float> right_rms_db_{-60.0f};
    std::atomic<float> left_peak_db_{-60.0f};
    std::atomic<float> right_peak_db_{-60.0f};
    std::atomic<float> duck_reduction_db_{0.0f};
    std::atomic<bool> clip_left_{false};
    std::atomic<bool> clip_right_{false};
};

} // namespace replaylark::media
