#include "media/FrameRingBuffer.hpp"

#include <algorithm>
#include <cstring>

namespace replaylark::media {

Result<std::shared_ptr<DecodedVideoFrame>> DecodedVideoFrame::fromCpuAvFrame(
    const AVFrame* cpu_frame,
    int64_t frame_index,
    TimecodeMs time_ms,
    bool bt709,
    bool full_range
) {
    if (cpu_frame == nullptr || cpu_frame->width <= 0 || cpu_frame->height <= 0) {
        return Result<std::shared_ptr<DecodedVideoFrame>>::failure(
            ErrorCode::InvalidArgument,
            "Invalid CPU AVFrame passed to DecodedVideoFrame::fromCpuAvFrame"
        );
    }

    const int w = cpu_frame->width;
    const int h = cpu_frame->height;
    const int chroma_h = (h + 1) / 2;

    auto out = std::make_shared<DecodedVideoFrame>();
    out->frame_index = frame_index;
    out->time_ms = time_ms;
    out->width = w;
    out->height = h;
    out->bt709 = bt709;
    out->full_range = full_range;

    if (cpu_frame->format == AV_PIX_FMT_NV12) {
        if (cpu_frame->data[0] == nullptr || cpu_frame->data[1] == nullptr) {
            return Result<std::shared_ptr<DecodedVideoFrame>>::failure(
                ErrorCode::InternalError,
                "NV12 AVFrame has null plane pointers"
            );
        }

        out->pixel_format = VideoPixelFormat::NV12;
        out->stride_y = w;
        out->plane_y.resize(static_cast<size_t>(w) * static_cast<size_t>(h));
        for (int row = 0; row < h; ++row) {
            std::memcpy(
                out->plane_y.data() + static_cast<size_t>(row) * static_cast<size_t>(w),
                cpu_frame->data[0] + static_cast<ptrdiff_t>(row) * cpu_frame->linesize[0],
                static_cast<size_t>(w)
            );
        }

        // NV12 UV plane has width bytes per row (w/2 pairs of U,V -> even width).
        const int uv_row_bytes = ((w + 1) / 2) * 2;
        out->stride_u = uv_row_bytes;
        out->plane_u.resize(static_cast<size_t>(uv_row_bytes) * static_cast<size_t>(chroma_h));
        for (int row = 0; row < chroma_h; ++row) {
            std::memcpy(
                out->plane_u.data() + static_cast<size_t>(row) * static_cast<size_t>(uv_row_bytes),
                cpu_frame->data[1] + static_cast<ptrdiff_t>(row) * cpu_frame->linesize[1],
                static_cast<size_t>(uv_row_bytes)
            );
        }

        out->stride_v = 0;
        return Result<std::shared_ptr<DecodedVideoFrame>>::success(std::move(out));
    }

    if (cpu_frame->format == AV_PIX_FMT_YUV420P) {
        if (cpu_frame->data[0] == nullptr ||
            cpu_frame->data[1] == nullptr ||
            cpu_frame->data[2] == nullptr) {
            return Result<std::shared_ptr<DecodedVideoFrame>>::failure(
                ErrorCode::InternalError,
                "YUV420P AVFrame has null plane pointers"
            );
        }

        const int chroma_w = (w + 1) / 2;
        out->pixel_format = VideoPixelFormat::YUV420P;

        out->stride_y = w;
        out->plane_y.resize(static_cast<size_t>(w) * static_cast<size_t>(h));
        for (int row = 0; row < h; ++row) {
            std::memcpy(
                out->plane_y.data() + static_cast<size_t>(row) * static_cast<size_t>(w),
                cpu_frame->data[0] + static_cast<ptrdiff_t>(row) * cpu_frame->linesize[0],
                static_cast<size_t>(w)
            );
        }

        out->stride_u = chroma_w;
        out->plane_u.resize(static_cast<size_t>(chroma_w) * static_cast<size_t>(chroma_h));
        for (int row = 0; row < chroma_h; ++row) {
            std::memcpy(
                out->plane_u.data() + static_cast<size_t>(row) * static_cast<size_t>(chroma_w),
                cpu_frame->data[1] + static_cast<ptrdiff_t>(row) * cpu_frame->linesize[1],
                static_cast<size_t>(chroma_w)
            );
        }

        out->stride_v = chroma_w;
        out->plane_v.resize(static_cast<size_t>(chroma_w) * static_cast<size_t>(chroma_h));
        for (int row = 0; row < chroma_h; ++row) {
            std::memcpy(
                out->plane_v.data() + static_cast<size_t>(row) * static_cast<size_t>(chroma_w),
                cpu_frame->data[2] + static_cast<ptrdiff_t>(row) * cpu_frame->linesize[2],
                static_cast<size_t>(chroma_w)
            );
        }

        return Result<std::shared_ptr<DecodedVideoFrame>>::success(std::move(out));
    }

    return Result<std::shared_ptr<DecodedVideoFrame>>::failure(
        ErrorCode::InvalidArgument,
        "Unsupported CPU AVFrame pixel format (expected NV12 or YUV420P)"
    );
}

FrameRingBuffer::FrameRingBuffer(size_t max_frames, size_t max_bytes)
    : max_frames_(std::clamp(max_frames, kMinFrames, kMaxFrames)),
      max_bytes_(std::min(max_bytes, kHardMaxBytes)) {}

void FrameRingBuffer::setMaxFrames(size_t max_frames) {
    std::lock_guard<std::mutex> lock(mutex_);
    max_frames_ = std::clamp(max_frames, kMinFrames, kMaxFrames);
    evictIfNeededLocked();
}

void FrameRingBuffer::setMaxBytes(size_t max_bytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    max_bytes_ = std::min(max_bytes, kHardMaxBytes);
    evictIfNeededLocked();
}

void FrameRingBuffer::evictIfNeededLocked() {
    while (!lru_order_.empty() &&
           (entries_.size() > max_frames_ || current_bytes_ > max_bytes_)) {
        const int64_t victim_idx = lru_order_.back();
        lru_order_.pop_back();
        const auto it = entries_.find(victim_idx);
        if (it != entries_.end()) {
            current_bytes_ = (current_bytes_ >= it->second.bytes)
                ? (current_bytes_ - it->second.bytes)
                : 0;
            entries_.erase(it);
        }
    }
}

bool FrameRingBuffer::put(std::shared_ptr<DecodedVideoFrame> frame) {
    if (!frame || frame->frame_index < 0) {
        return false;
    }

    const size_t bytes = frame->byteSize();
    std::lock_guard<std::mutex> lock(mutex_);
    if (bytes > max_bytes_) {
        return false;
    }

    const int64_t idx = frame->frame_index;
    const auto existing = entries_.find(idx);
    if (existing != entries_.end()) {
        current_bytes_ = (current_bytes_ >= existing->second.bytes)
            ? (current_bytes_ - existing->second.bytes)
            : 0;
        lru_order_.erase(existing->second.lru_it);
        entries_.erase(existing);
    }

    // Evict proactively before inserting to guarantee strict ceiling compliance.
    while (!lru_order_.empty() &&
           (entries_.size() + 1 > max_frames_ || current_bytes_ + bytes > max_bytes_)) {
        const int64_t victim_idx = lru_order_.back();
        lru_order_.pop_back();
        const auto it = entries_.find(victim_idx);
        if (it != entries_.end()) {
            current_bytes_ = (current_bytes_ >= it->second.bytes)
                ? (current_bytes_ - it->second.bytes)
                : 0;
            entries_.erase(it);
        }
    }

    lru_order_.push_front(idx);
    CacheNode node;
    node.frame = std::move(frame);
    node.lru_it = lru_order_.begin();
    node.bytes = bytes;
    entries_.emplace(idx, std::move(node));
    current_bytes_ += bytes;

    evictIfNeededLocked();
    return true;
}

std::shared_ptr<const DecodedVideoFrame> FrameRingBuffer::get(int64_t frame_index) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = entries_.find(frame_index);
    if (it == entries_.end()) {
        return nullptr;
    }

    // Move accessed frame to front of LRU.
    lru_order_.splice(lru_order_.begin(), lru_order_, it->second.lru_it);
    return it->second.frame;
}

std::shared_ptr<const DecodedVideoFrame> FrameRingBuffer::tryGet(int64_t frame_index) {
    std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
    if (!lock.owns_lock()) {
        return nullptr;
    }
    const auto it = entries_.find(frame_index);
    if (it == entries_.end()) {
        return nullptr;
    }
    lru_order_.splice(lru_order_.begin(), lru_order_, it->second.lru_it);
    return it->second.frame;
}

bool FrameRingBuffer::contains(int64_t frame_index) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.find(frame_index) != entries_.end();
}

void FrameRingBuffer::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
    lru_order_.clear();
    current_bytes_ = 0;
}

size_t FrameRingBuffer::frameCount() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size();
}

size_t FrameRingBuffer::memoryBytes() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return current_bytes_;
}

size_t FrameRingBuffer::maxFrames() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return max_frames_;
}

size_t FrameRingBuffer::maxBytes() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return max_bytes_;
}

} // namespace replaylark::media
