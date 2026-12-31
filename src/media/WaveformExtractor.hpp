#pragma once

#include "core/Types.hpp"
#include "timeline/SequenceModel.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace replaylark::media {

struct WaveformPeakBucket {
    float min_val = 0.0f;
    float max_val = 0.0f;
};

struct WaveformData {
    static constexpr size_t kLodLevelCount = 4;
    static constexpr std::array<int, kLodLevelCount> kLodSamplesPerBucket = {256, 1024, 4096, 16384};

    int buckets_per_second = 20; // Legacy 20 buckets/sec for backward compatibility
    TimecodeMs duration_ms = 0;
    int sample_rate = 48000;
    std::vector<WaveformPeakBucket> buckets;

    // Phase E2: 4-level hierarchical min/max envelope pyramid (256, 1024, 4096, 16384 samples/bucket).
    std::array<std::vector<WaveformPeakBucket>, kLodLevelCount> lod_levels;

    // Builds levels 1..3 by exact 4:1 min/max reduction from level 0 (256 samples/bucket).
    void buildLodPyramidFromLevel0();

    // Selects coarsest level where buckets_in_window >= width_px (or level 0 when zoomed in)
    // and returns exact (min, max) pairs in O(width_px) so narrow transients never vanish.
    std::vector<WaveformPeakBucket> queryLod(
        TimecodeMs start_ms,
        TimecodeMs end_ms,
        int width_px
    ) const;

    // Downsamples [start_ms, end_ms) into target_bins min/max buckets for 60fps UI rendering.
    std::vector<WaveformPeakBucket> getPeaksForRange(
        TimecodeMs start_ms,
        TimecodeMs end_ms,
        int target_bins
    ) const;

    Result<void> saveToCacheFile(const std::filesystem::path& cache_path) const;
    static Result<WaveformData> loadFromCacheFile(const std::filesystem::path& cache_path);
};

// Low-RAM streaming audio waveform extractor.
// Streams FFmpeg packets one frame at a time into fixed-resolution min/max peak buckets
// (never loads full decoded PCM into RAM) and caches results under <cache_dir>/waveforms/<hash>.wf.
class WaveformExtractor {
public:
    static constexpr int kDefaultBucketsPerSecond = 20;

    static std::string computeCacheKey(const std::filesystem::path& media_path);
    static std::filesystem::path cacheFilePath(
        const std::filesystem::path& cache_dir,
        const std::filesystem::path& media_path,
        int buckets_per_second = kDefaultBucketsPerSecond
    );

    // Synchronous streaming extraction with disk cache + optional atomic cancel & progress callback.
    static Result<WaveformData> extractFromFile(
        const std::filesystem::path& media_path,
        const std::filesystem::path& cache_dir,
        int buckets_per_second = kDefaultBucketsPerSecond,
        const std::atomic<bool>* cancel_token = nullptr,
        const std::function<void(float)>& progress_cb = nullptr
    );

    // Streaming chunk aggregation from an in-memory interleaved float32 PCM buffer (useful for tests/live capture).
    static WaveformData extractFromPcmBuffer(
        const float* interleaved_samples,
        size_t frame_count,
        int channels,
        int sample_rate,
        int buckets_per_second = kDefaultBucketsPerSecond
    );

    // Asynchronous extraction handle with atomic progress [0..1] and cancel support.
    class AsyncJob {
    public:
        AsyncJob() = default;
        ~AsyncJob() { cancelAndJoin(); }

        AsyncJob(const AsyncJob&) = delete;
        AsyncJob& operator=(const AsyncJob&) = delete;

        void start(
            const std::filesystem::path& media_path,
            const std::filesystem::path& cache_dir,
            int buckets_per_second,
            std::function<void(Result<WaveformData>)> on_complete
        );
        void cancel() noexcept { cancel_.store(true, std::memory_order_release); }
        void cancelAndJoin();

        float progress() const noexcept { return progress_.load(std::memory_order_acquire); }
        bool isDone() const noexcept { return done_.load(std::memory_order_acquire); }

    private:
        std::atomic<bool> cancel_{false};
        std::atomic<bool> done_{false};
        std::atomic<float> progress_{0.0f};
        std::jthread worker_;
    };
};

// Multi-track Voice-Over Auto-Ducking mixer helper with exponential attack/release envelope
// and tanh soft-clipping safety (zero clicks, |sample| <= 1.0f).
class AudioDuckingProcessor {
public:
    // Mixes stereo float32 tracks (video_bed, music, voice_over; any input pointer may be nullptr)
    // into out_mixed_stereo (frame_count * 2 floats), automatically attenuating music (and video_bed)
    // whenever voice_over exceeds config.voice_threshold_db.
    // Optionally writes the per-frame music ducking gain envelope into out_music_gain_envelope.
    static void mixWithAutoDucking(
        const float* video_bed_stereo,
        const float* music_stereo,
        const float* voice_over_stereo,
        size_t frame_count,
        int sample_rate,
        const timeline::AudioDuckingConfig& config,
        std::vector<float>& out_mixed_stereo,
        std::vector<float>* out_music_gain_envelope = nullptr
    );
};

} // namespace replaylark::media
