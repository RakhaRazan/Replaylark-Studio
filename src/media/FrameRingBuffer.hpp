#pragma once

#include "core/Types.hpp"
#include "media/FfmpegRaii.hpp"

#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace replaylark::media {

// Matches docs/CONTRACTS.md Section 4.1 uPixelFormat values.
enum class VideoPixelFormat : int {
    YUV420P = 0,
    NV12 = 1
};

struct DecodedVideoFrame {
    int64_t frame_index = -1;
    TimecodeMs time_ms = 0;
    int width = 0;
    int height = 0;
    VideoPixelFormat pixel_format = VideoPixelFormat::YUV420P;
    bool bt709 = true;
    bool full_range = false;

    std::vector<uint8_t> plane_y;
    int stride_y = 0;

    // For YUV420P: U plane. For NV12: interleaved UV plane.
    std::vector<uint8_t> plane_u;
    int stride_u = 0;

    // For YUV420P: V plane. For NV12: empty.
    std::vector<uint8_t> plane_v;
    int stride_v = 0;

    size_t byteSize() const noexcept {
        return plane_y.size() + plane_u.size() + plane_v.size();
    }

    static Result<std::shared_ptr<DecodedVideoFrame>> fromCpuAvFrame(
        const AVFrame* cpu_frame,
        int64_t frame_index,
        TimecodeMs time_ms,
        bool bt709,
        bool full_range
    );
};

// Bounded thread-safe LRU cache for decoded planar NV12/YUV420P frames.
// Enforces settings.hardware.ring_buffer_frames (16-24) and a hard <= 256 MB ceiling (Audit Gate A2).
class FrameRingBuffer {
public:
    static constexpr size_t kMinFrames = 12;
    static constexpr size_t kMaxFrames = 32;
    static constexpr size_t kHardMaxBytes = 256ull * 1024ull * 1024ull;

    explicit FrameRingBuffer(
        size_t max_frames = 20,
        size_t max_bytes = kHardMaxBytes
    );

    void setMaxFrames(size_t max_frames);
    void setMaxBytes(size_t max_bytes);

    // Inserts or updates a frame, evicting least-recently-used frames to stay strictly within bounds.
    // Returns false if the single frame itself exceeds max_bytes.
    bool put(std::shared_ptr<DecodedVideoFrame> frame);

    // Returns cached frame and marks it most-recently-used, or nullptr on miss.
    std::shared_ptr<const DecodedVideoFrame> get(int64_t frame_index);

    // Non-blocking try_lock lookup for 60 Hz UI render thread (never stalls on decode worker).
    std::shared_ptr<const DecodedVideoFrame> tryGet(int64_t frame_index);

    // Non-mutating membership check.
    bool contains(int64_t frame_index) const;

    void clear();

    size_t frameCount() const noexcept;
    size_t memoryBytes() const noexcept;
    size_t maxFrames() const noexcept;
    size_t maxBytes() const noexcept;

private:
    struct CacheNode {
        std::shared_ptr<DecodedVideoFrame> frame;
        std::list<int64_t>::iterator lru_it;
        size_t bytes = 0;
    };

    void evictIfNeededLocked();

    mutable std::mutex mutex_;
    size_t max_frames_ = 20;
    size_t max_bytes_ = kHardMaxBytes;
    size_t current_bytes_ = 0;

    std::list<int64_t> lru_order_; // Front = MRU, Back = LRU
    std::unordered_map<int64_t, CacheNode> entries_;
};

} // namespace replaylark::media
