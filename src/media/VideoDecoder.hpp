#pragma once

#include "core/HardwareCapabilities.hpp"
#include "core/Types.hpp"
#include "media/FfmpegRaii.hpp"
#include "media/FrameRingBuffer.hpp"
#include "media/HwAccelContext.hpp"
#include "media/MediaProbe.hpp"
#include "media/PacketIndex.hpp"
#include "media/PlaybackClock.hpp"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>

namespace replaylark::media {

class VideoDecoder {
public:
    VideoDecoder() = default;
    ~VideoDecoder();

    VideoDecoder(const VideoDecoder&) = delete;
    VideoDecoder& operator=(const VideoDecoder&) = delete;

    // Opens a media file with HardwareCapabilities + decoder_mode ("auto"|"d3d11va"|"dxva2"|"sw"),
    // bounded FrameRingBuffer (16-24 frames), and optional pre-built PacketIndex (e.g. from SQLite).
    Result<void> open(
        const std::filesystem::path& path,
        const HardwareCapabilities& hw_caps,
        const std::string& decoder_mode = "auto",
        size_t ring_buffer_frames = 20,
        std::optional<PacketIndex> prebuilt_index = std::nullopt
    );

    void close();
    bool isOpen() const noexcept { return is_open_.load(std::memory_order_acquire); }

    // Resource lifecycle for +-1000 ms Active-Window DecoderPool:
    // suspend() joins decode thread, flushes FrameRingBuffer, and frees AVCodecContext/AVFormatContext
    // while keeping lightweight PacketIndex & MediaInfo resident.
    // wakeup() re-opens container/codec using cached metadata and seeks cleanly.
    void suspend();
    Result<void> wakeup(TimecodeMs initial_seek_ms = 0);
    bool isSuspended() const noexcept { return suspended_.load(std::memory_order_acquire); }

    // Exact keyframe-based seek & decode to target frame_index (or time_ms).
    // Immediately flushes stale queued prefetch tasks.
    Result<std::shared_ptr<const DecodedVideoFrame>> seekToFrame(int64_t target_frame_index);
    Result<std::shared_ptr<const DecodedVideoFrame>> seekToTimeMs(TimecodeMs ms);

    // Non-blocking async seek with atomic CAS stale-frame drop (never blocks 60 Hz UI render thread).
    void requestAsyncSeekToTimeMs(TimecodeMs ms, std::shared_ptr<DecodeTaskState> task_state = nullptr);

    // Non-blocking scrub frame lookup: returns cached target frame if present, otherwise
    // returns last_valid_scrub_frame_ so rapid scrubbing never flashes black.
    std::shared_ptr<const DecodedVideoFrame> getFrameForScrub(TimecodeMs ms);

    // Deterministic single-frame or multi-frame stepping (+1 / -1 / +/-N).
    Result<std::shared_ptr<const DecodedVideoFrame>> stepFrame(int64_t delta);

    // Non-blocking hint to asynchronously prefetch upcoming frames on the decode worker.
    void requestPrefetchFrom(int64_t start_frame_index);

    // Telemetry accessors for HardwareStatusBar and DecoderPool.
    std::string activeDecoderLabel() const;
    DecoderBackend activeDecoderBackend() const noexcept;
    void setRingBufferFrames(size_t frames) { ring_buffer_.setMaxFrames(frames); }
    size_t bufferMemoryBytes() const noexcept { return ring_buffer_.memoryBytes(); }
    size_t bufferedFrameCount() const noexcept { return ring_buffer_.frameCount(); }
    size_t ringBufferCapacity() const noexcept { return ring_buffer_.maxFrames(); }
    size_t ringBufferMaxBytes() const noexcept { return ring_buffer_.maxBytes(); }
    uint64_t seekElisionCount() const noexcept { return seek_elisions_.load(std::memory_order_acquire); }
    uint64_t realSeekCount() const noexcept { return real_seeks_.load(std::memory_order_acquire); }
    uint64_t droppedFrameCount() const noexcept { return dropped_frames_.load(std::memory_order_acquire); }

    int64_t currentFrameIndex() const noexcept {
        return current_frame_index_.load(std::memory_order_acquire);
    }
    int64_t totalFrames() const noexcept {
        return static_cast<int64_t>(packet_index_.size());
    }
    const MediaInfo& mediaInfo() const noexcept { return media_info_; }
    const PacketIndex& packetIndex() const noexcept { return packet_index_; }

private:
    Result<void> openCodecLocked(bool force_software);
    void workerLoop(std::stop_token stop_token);

    // Runs exclusively on the worker thread.
    Result<std::shared_ptr<const DecodedVideoFrame>> decodeTargetOnWorker(
        int64_t target_frame_index,
        uint64_t request_generation,
        std::stop_token stop_token
    );
    Result<std::shared_ptr<const DecodedVideoFrame>> decodeFromKeyframeOnWorker(
        int64_t target_frame_index,
        uint64_t request_generation,
        std::stop_token stop_token,
        bool allow_sw_fallback
    );
    bool decodeNextSequentialFrameOnWorker(
        uint64_t expected_generation,
        std::stop_token stop_token
    );
    Result<void> fallbackToSoftwareOnWorker();

    std::filesystem::path media_path_;
    HardwareCapabilities hw_caps_;
    std::string requested_decoder_mode_ = "auto";
    MediaInfo media_info_;
    PacketIndex packet_index_;

    AvFormatPtr format_ctx_;
    AvCodecCtxPtr codec_ctx_;
    HwAccelContext hw_accel_;
    FrameRingBuffer ring_buffer_;

    // Worker-only decode state.
    int64_t decoder_cursor_frame_ = -1;
    int64_t last_demuxed_pts_ = AV_NOPTS_VALUE;
    int64_t ring_buffer_head_pts_ = AV_NOPTS_VALUE;
    bool decoder_eof_ = false;
    size_t configured_ring_frames_ = 20;

    // Last valid decoded frame for seeking-flash prevention (getFrameForScrub).
    mutable std::mutex scrub_frame_mutex_;
    std::shared_ptr<const DecodedVideoFrame> last_valid_scrub_frame_;

    // Shared synchronization state between callers and decode worker.
    mutable std::mutex request_mutex_;
    std::condition_variable_any request_cv_;
    std::condition_variable response_cv_;

    std::atomic<bool> is_open_{false};
    std::atomic<bool> suspended_{false};
    std::atomic<int64_t> current_frame_index_{0};
    std::atomic<int> active_backend_{static_cast<int>(DecoderBackend::Software)};
    std::atomic<uint64_t> generation_{0};
    std::atomic<uint64_t> seek_elisions_{0};
    std::atomic<uint64_t> real_seeks_{0};
    std::atomic<uint64_t> dropped_frames_{0};

    bool has_seek_request_ = false;
    int64_t pending_seek_target_ = 0;
    uint64_t pending_seek_generation_ = 0;
    std::shared_ptr<DecodeTaskState> pending_seek_task_;

    bool seek_completed_ = false;
    uint64_t completed_seek_generation_ = 0;
    Result<std::shared_ptr<const DecodedVideoFrame>> completed_seek_result_ =
        Result<std::shared_ptr<const DecodedVideoFrame>>::failure(
            ErrorCode::InternalError,
            "No frame decoded"
        );

    bool prefetch_enabled_ = false;
    int64_t prefetch_anchor_frame_ = 0;

    std::jthread worker_thread_;
};

} // namespace replaylark::media
