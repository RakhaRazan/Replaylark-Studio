#pragma once

#include "core/Types.hpp"
#include "media/FfmpegRaii.hpp"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <stop_token>
#include <thread>
#include <vector>

namespace replaylark::media {

// Decodes any FFmpeg audio stream and resamples to 48000 Hz Stereo float32
// using FFmpeg 7+ AVChannelLayout and swr_alloc_set_opts2.
class AudioDecoder {
public:
    static constexpr int kOutputSampleRate = 48000;
    static constexpr int kOutputChannels = 2;
    static constexpr size_t kRingCapacityFrames = kOutputSampleRate * 2; // 2.0s bounded PCM buffer
    static constexpr int64_t kMaxAllowedMismatchSamples = 200;

    AudioDecoder() = default;
    ~AudioDecoder();

    AudioDecoder(const AudioDecoder&) = delete;
    AudioDecoder& operator=(const AudioDecoder&) = delete;

    // Opens the audio stream if present. Succeeds with hasAudio() == false on video-only files.
    Result<void> open(const std::filesystem::path& path);
    void close();

    // Resource lifecycle for +-1000 ms Active-Window DecoderPool:
    // suspend() stops & joins worker thread, frees AVCodecContext/AVFormatContext/SwrContext & PCM buffer.
    void suspend();
    Result<void> wakeup(TimecodeMs initial_seek_ms = 0);
    bool isSuspended() const noexcept { return suspended_.load(std::memory_order_acquire); }

    bool isOpen() const noexcept { return is_open_.load(std::memory_order_acquire); }
    bool hasAudio() const noexcept { return has_audio_.load(std::memory_order_acquire); }
    bool isEof() const noexcept { return eof_.load(std::memory_order_acquire); }

    // Flushes the PCM buffer and seeks the audio stream to target_ms.
    void seekToTimeMs(TimecodeMs target_ms);

    // Checks sample drift against expected_sample_pos; if |drift| > kMaxAllowedMismatchSamples,
    // skips or zero-pads cleanly to resynchronize. Returns true if a correction occurred.
    bool checkAndCorrectSampleDrift(int64_t expected_sample_pos);

    // Non-blocking read for the audio callback thread.
    // Reads up to max_frames stereo float frames (2 floats per frame).
    // Returns number of stereo frames actually read.
    size_t readFrames(float* out_interleaved, size_t max_frames, TimecodeMs* out_end_time_ms = nullptr);

    size_t bufferedFrames() const noexcept;

private:
    void workerLoop(std::stop_token stop_token);
    void performSeekOnWorker(TimecodeMs target_ms);
    void pushFrames(const float* interleaved, size_t frame_count, TimecodeMs first_frame_time_ms);
    void clearRingLocked();

    std::filesystem::path media_path_;
    AvFormatPtr format_ctx_;
    AvCodecCtxPtr codec_ctx_;
    SwrCtxPtr swr_ctx_;
    int audio_stream_index_ = -1;
    AVRational stream_time_base_{1, 1000};
    int64_t base_pts_ticks_ = 0;

    // Bounded circular PCM ring buffer (mutex-guarded, non-allocating in audio callback).
    mutable std::mutex ring_mutex_;
    std::vector<float> ring_samples_; // kRingCapacityFrames * kOutputChannels
    size_t read_pos_ = 0;             // in stereo frames
    size_t write_pos_ = 0;            // in stereo frames
    size_t available_frames_ = 0;     // in stereo frames
    int64_t consumed_frames_since_anchor_ = 0;
    TimecodeMs anchor_time_ms_ = 0;
    bool anchor_valid_ = false;

    // Worker signaling.
    std::mutex worker_mutex_;
    std::condition_variable_any worker_cv_;
    bool seek_requested_ = false;
    TimecodeMs pending_seek_ms_ = 0;

    std::atomic<bool> is_open_{false};
    std::atomic<bool> suspended_{false};
    std::atomic<bool> has_audio_{false};
    std::atomic<bool> eof_{false};

    std::jthread worker_thread_;
};

} // namespace replaylark::media
