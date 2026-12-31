#include "media/VideoDecoder.hpp"

#include "core/Logger.hpp"

#include <algorithm>
#include <utility>

namespace replaylark::media {

namespace {

constexpr int64_t kSequentialDecodeThreshold = 8;

int64_t resolveFramePts(const AVFrame* frame) noexcept {
    if (frame == nullptr) {
        return AV_NOPTS_VALUE;
    }
    if (frame->best_effort_timestamp != AV_NOPTS_VALUE) {
        return frame->best_effort_timestamp;
    }
    if (frame->pts != AV_NOPTS_VALUE) {
        return frame->pts;
    }
    return frame->pkt_dts;
}

} // namespace

VideoDecoder::~VideoDecoder() {
    close();
}

Result<void> VideoDecoder::openCodecLocked(bool force_software) {
    if (!format_ctx_ || media_info_.video_stream_index < 0) {
        return Result<void>::failure(
            ErrorCode::InvalidArgument,
            "VideoDecoder format context is not initialized"
        );
    }

    const AVStream* vstream = format_ctx_->streams[media_info_.video_stream_index];
    if (vstream == nullptr || vstream->codecpar == nullptr) {
        return Result<void>::failure(
            ErrorCode::ParseError,
            "Missing video stream codec parameters"
        );
    }

    const AVCodec* decoder = avcodec_find_decoder(vstream->codecpar->codec_id);
    if (decoder == nullptr) {
        return Result<void>::failure(
            ErrorCode::ParseError,
            "No FFmpeg decoder available for codec: " + media_info_.video_codec
        );
    }

    AvCodecCtxPtr ctx(avcodec_alloc_context3(decoder));
    if (!ctx) {
        return Result<void>::failure(
            ErrorCode::InternalError,
            "avcodec_alloc_context3 failed"
        );
    }

    const int param_err = avcodec_parameters_to_context(ctx.get(), vstream->codecpar);
    if (param_err < 0) {
        return Result<void>::failure(
            ErrorCode::ParseError,
            "avcodec_parameters_to_context failed: " + ffmpegErrorToString(param_err)
        );
    }

    ctx->pkt_timebase = vstream->time_base;

    if (force_software) {
        hw_accel_.configureSoftwareOnly(ctx.get(), hw_caps_);
    } else {
        auto hw_res = hw_accel_.configureCodecContext(
            decoder,
            ctx.get(),
            hw_caps_,
            requested_decoder_mode_
        );
        if (!hw_res.ok()) {
            hw_accel_.configureSoftwareOnly(ctx.get(), hw_caps_);
        }
    }

    const int open_err = avcodec_open2(ctx.get(), decoder, nullptr);
    if (open_err < 0) {
        if (!force_software && hw_accel_.isHardwareActive()) {
            Logger::warn(
                "VideoDecoder: avcodec_open2 failed on {} ({}), retrying in SW mode",
                hw_accel_.activeBackendLabel(),
                ffmpegErrorToString(open_err)
            );
            return openCodecLocked(true);
        }
        return Result<void>::failure(
            ErrorCode::ParseError,
            "avcodec_open2 failed: " + ffmpegErrorToString(open_err)
        );
    }

    codec_ctx_ = std::move(ctx);
    active_backend_.store(
        static_cast<int>(hw_accel_.activeBackend()),
        std::memory_order_release
    );
    decoder_cursor_frame_ = -1;
    decoder_eof_ = false;
    return Result<void>::success();
}

Result<void> VideoDecoder::open(
    const std::filesystem::path& path,
    const HardwareCapabilities& hw_caps,
    const std::string& decoder_mode,
    size_t ring_buffer_frames,
    std::optional<PacketIndex> prebuilt_index
) {
    close();

    auto probe_res = MediaProbe::probe(path);
    if (!probe_res.ok()) {
        return Result<void>::failure(probe_res.error().code, probe_res.error().message);
    }

    PacketIndex index;
    if (prebuilt_index.has_value() && !prebuilt_index->empty()) {
        index = std::move(*prebuilt_index);
    } else {
        auto idx_res = PacketIndex::buildFromFile(path, probe_res.value().video_stream_index);
        if (!idx_res.ok()) {
            return Result<void>::failure(idx_res.error().code, idx_res.error().message);
        }
        index = std::move(idx_res.value());
    }

    auto fmt_res = openInputFormat(path);
    if (!fmt_res.ok()) {
        return Result<void>::failure(fmt_res.error().code, fmt_res.error().message);
    }

    media_path_ = path;
    hw_caps_ = hw_caps;
    requested_decoder_mode_ = decoder_mode;
    media_info_ = std::move(probe_res.value());
    if (index.isVfr()) {
        media_info_.is_vfr = true;
    }
    if (media_info_.duration_ms <= 0 && index.durationMs() > 0) {
        media_info_.duration_ms = index.durationMs();
    }
    packet_index_ = std::move(index);
    format_ctx_ = std::move(fmt_res.value());

    ring_buffer_.clear();
    configured_ring_frames_ = ring_buffer_frames;
    ring_buffer_.setMaxFrames(ring_buffer_frames);
    suspended_.store(false, std::memory_order_release);
    seek_elisions_.store(0, std::memory_order_release);
    real_seeks_.store(0, std::memory_order_release);
    dropped_frames_.store(0, std::memory_order_release);
    last_demuxed_pts_ = AV_NOPTS_VALUE;
    ring_buffer_head_pts_ = AV_NOPTS_VALUE;
    {
        std::lock_guard<std::mutex> lock(scrub_frame_mutex_);
        last_valid_scrub_frame_.reset();
    }

    auto codec_res = openCodecLocked(false);
    if (!codec_res.ok()) {
        close();
        return codec_res;
    }

    {
        std::lock_guard<std::mutex> lock(request_mutex_);
        has_seek_request_ = false;
        seek_completed_ = false;
        prefetch_enabled_ = false;
        prefetch_anchor_frame_ = 0;
        generation_.store(1, std::memory_order_release);
        current_frame_index_.store(0, std::memory_order_release);
        is_open_.store(true, std::memory_order_release);
    }

    worker_thread_ = std::jthread([this](std::stop_token st) {
        workerLoop(std::move(st));
    });

    // Decode frame 0 immediately so the first frame is ready on open.
    auto first_res = seekToFrame(0);
    if (!first_res.ok()) {
        close();
        return Result<void>::failure(first_res.error().code, first_res.error().message);
    }

    return Result<void>::success();
}

void VideoDecoder::suspend() {
    if (!is_open_.load(std::memory_order_acquire) || suspended_.load(std::memory_order_acquire)) {
        return;
    }

    is_open_.store(false, std::memory_order_release);
    generation_.fetch_add(1, std::memory_order_acq_rel);

    if (worker_thread_.joinable()) {
        worker_thread_.request_stop();
        {
            std::lock_guard<std::mutex> lock(request_mutex_);
            prefetch_enabled_ = false;
            has_seek_request_ = false;
            if (pending_seek_task_) {
                (void)pending_seek_task_->tryDrop();
                pending_seek_task_.reset();
            }
        }
        request_cv_.notify_all();
        worker_thread_.join();
    }

    // Free heavy FFmpeg handles & frame ring buffer while preserving PacketIndex + MediaInfo.
    codec_ctx_.reset();
    format_ctx_.reset();
    hw_accel_.reset();
    ring_buffer_.clear();
    decoder_cursor_frame_ = -1;
    last_demuxed_pts_ = AV_NOPTS_VALUE;
    ring_buffer_head_pts_ = AV_NOPTS_VALUE;
    decoder_eof_ = false;
    suspended_.store(true, std::memory_order_release);
}

Result<void> VideoDecoder::wakeup(TimecodeMs initial_seek_ms) {
    if (is_open_.load(std::memory_order_acquire) && !suspended_.load(std::memory_order_acquire)) {
        if (initial_seek_ms > 0) {
            (void)seekToTimeMs(initial_seek_ms);
        }
        return Result<void>::success();
    }
    if (media_path_.empty() || packet_index_.empty()) {
        return Result<void>::failure(
            ErrorCode::InvalidArgument,
            "VideoDecoder cannot wakeup without cached metadata"
        );
    }

    auto fmt_res = openInputFormat(media_path_);
    if (!fmt_res.ok()) {
        return Result<void>::failure(fmt_res.error().code, fmt_res.error().message);
    }
    format_ctx_ = std::move(fmt_res.value());
    ring_buffer_.clear();
    ring_buffer_.setMaxFrames(configured_ring_frames_);

    auto codec_res = openCodecLocked(false);
    if (!codec_res.ok()) {
        format_ctx_.reset();
        return codec_res;
    }

    {
        std::lock_guard<std::mutex> lock(request_mutex_);
        has_seek_request_ = false;
        pending_seek_task_.reset();
        seek_completed_ = false;
        prefetch_enabled_ = false;
        prefetch_anchor_frame_ = 0;
        generation_.fetch_add(1, std::memory_order_acq_rel);
        suspended_.store(false, std::memory_order_release);
        is_open_.store(true, std::memory_order_release);
    }

    worker_thread_ = std::jthread([this](std::stop_token st) {
        workerLoop(std::move(st));
    });

    auto seek_res = seekToTimeMs(initial_seek_ms);
    if (!seek_res.ok()) {
        suspend();
        return Result<void>::failure(seek_res.error().code, seek_res.error().message);
    }
    return Result<void>::success();
}

void VideoDecoder::close() {
    is_open_.store(false, std::memory_order_release);
    suspended_.store(false, std::memory_order_release);
    generation_.fetch_add(1, std::memory_order_acq_rel);

    if (worker_thread_.joinable()) {
        worker_thread_.request_stop();
        {
            std::lock_guard<std::mutex> lock(request_mutex_);
            prefetch_enabled_ = false;
            has_seek_request_ = false;
            if (pending_seek_task_) {
                (void)pending_seek_task_->tryDrop();
                pending_seek_task_.reset();
            }
        }
        request_cv_.notify_all();
        worker_thread_.join();
    }

    codec_ctx_.reset();
    format_ctx_.reset();
    hw_accel_.reset();
    ring_buffer_.clear();
    {
        std::lock_guard<std::mutex> lock(scrub_frame_mutex_);
        last_valid_scrub_frame_.reset();
    }
    packet_index_ = PacketIndex{};
    media_info_ = MediaInfo{};
    media_path_.clear();
    decoder_cursor_frame_ = -1;
    last_demuxed_pts_ = AV_NOPTS_VALUE;
    ring_buffer_head_pts_ = AV_NOPTS_VALUE;
    decoder_eof_ = false;
    current_frame_index_.store(0, std::memory_order_release);
    active_backend_.store(
        static_cast<int>(DecoderBackend::Software),
        std::memory_order_release
    );
}

std::string VideoDecoder::activeDecoderLabel() const {
    return decoderBackendLabel(activeDecoderBackend());
}

DecoderBackend VideoDecoder::activeDecoderBackend() const noexcept {
    return static_cast<DecoderBackend>(active_backend_.load(std::memory_order_acquire));
}

Result<std::shared_ptr<const DecodedVideoFrame>> VideoDecoder::seekToFrame(
    int64_t target_frame_index
) {
    if (!isOpen() || packet_index_.empty()) {
        return Result<std::shared_ptr<const DecodedVideoFrame>>::failure(
            ErrorCode::InvalidArgument,
            "VideoDecoder is not open"
        );
    }

    const int64_t clamped = std::clamp<int64_t>(
        target_frame_index,
        0,
        static_cast<int64_t>(packet_index_.size() - 1)
    );

    // Fast path: check bounded FrameRingBuffer first (elides seek completely).
    if (auto cached = ring_buffer_.get(clamped)) {
        seek_elisions_.fetch_add(1, std::memory_order_relaxed);
        current_frame_index_.store(clamped, std::memory_order_release);
        {
            std::lock_guard<std::mutex> slock(scrub_frame_mutex_);
            last_valid_scrub_frame_ = cached;
        }
        requestPrefetchFrom(clamped + 1);
        return Result<std::shared_ptr<const DecodedVideoFrame>>::success(std::move(cached));
    }

    const uint64_t my_gen = generation_.fetch_add(1, std::memory_order_acq_rel) + 1;
    {
        std::lock_guard<std::mutex> lock(request_mutex_);
        if (pending_seek_task_ && pending_seek_task_->tryDrop()) {
            dropped_frames_.fetch_add(1, std::memory_order_relaxed);
        }
        has_seek_request_ = true;
        pending_seek_target_ = clamped;
        pending_seek_generation_ = my_gen;
        pending_seek_task_.reset();
        seek_completed_ = false;
        prefetch_enabled_ = false;
    }
    request_cv_.notify_one();

    std::unique_lock<std::mutex> lock(request_mutex_);
    response_cv_.wait(lock, [&]() {
        return !is_open_.load(std::memory_order_acquire) ||
               (seek_completed_ && completed_seek_generation_ >= my_gen);
    });

    if (!is_open_.load(std::memory_order_acquire)) {
        return Result<std::shared_ptr<const DecodedVideoFrame>>::failure(
            ErrorCode::InternalError,
            "VideoDecoder closed during seek"
        );
    }

    auto result = std::move(completed_seek_result_);
    if (result.ok()) {
        current_frame_index_.store(clamped, std::memory_order_release);
        {
            std::lock_guard<std::mutex> slock(scrub_frame_mutex_);
            last_valid_scrub_frame_ = result.value();
        }
        prefetch_anchor_frame_ = clamped + 1;
        prefetch_enabled_ = true;
        lock.unlock();
        request_cv_.notify_one();
    }
    return result;
}

void VideoDecoder::requestAsyncSeekToTimeMs(
    TimecodeMs ms,
    std::shared_ptr<DecodeTaskState> task_state
) {
    if (!isOpen() || packet_index_.empty()) {
        if (task_state) {
            (void)task_state->tryDrop();
        }
        return;
    }

    const int64_t target_idx = std::clamp<int64_t>(
        packet_index_.frameForTimeMs(ms),
        0,
        static_cast<int64_t>(packet_index_.size() - 1)
    );

    if (auto cached = ring_buffer_.get(target_idx)) {
        seek_elisions_.fetch_add(1, std::memory_order_relaxed);
        current_frame_index_.store(target_idx, std::memory_order_release);
        {
            std::lock_guard<std::mutex> slock(scrub_frame_mutex_);
            last_valid_scrub_frame_ = cached;
        }
        requestPrefetchFrom(target_idx + 1);
        return;
    }

    const uint64_t my_gen = generation_.fetch_add(1, std::memory_order_acq_rel) + 1;
    {
        std::lock_guard<std::mutex> lock(request_mutex_);
        if (pending_seek_task_ && pending_seek_task_->tryDrop()) {
            dropped_frames_.fetch_add(1, std::memory_order_relaxed);
        }
        has_seek_request_ = true;
        pending_seek_target_ = target_idx;
        pending_seek_generation_ = my_gen;
        pending_seek_task_ = std::move(task_state);
        prefetch_enabled_ = false;
    }
    request_cv_.notify_one();
}

std::shared_ptr<const DecodedVideoFrame> VideoDecoder::getFrameForScrub(TimecodeMs ms) {
    if (!packet_index_.empty()) {
        const int64_t target_idx = std::clamp<int64_t>(
            packet_index_.frameForTimeMs(ms),
            0,
            static_cast<int64_t>(packet_index_.size() - 1)
        );
        // Non-blocking tryGet so the 60 Hz UI render thread NEVER stalls on the decode worker mutex.
        if (auto cached = ring_buffer_.tryGet(target_idx)) {
            current_frame_index_.store(target_idx, std::memory_order_release);
            std::unique_lock<std::mutex> slock(scrub_frame_mutex_, std::try_to_lock);
            if (slock.owns_lock()) {
                last_valid_scrub_frame_ = cached;
            }
            return cached;
        }
    }
    std::unique_lock<std::mutex> slock(scrub_frame_mutex_, std::try_to_lock);
    if (slock.owns_lock()) {
        return last_valid_scrub_frame_;
    }
    return nullptr;
}

Result<std::shared_ptr<const DecodedVideoFrame>> VideoDecoder::seekToTimeMs(TimecodeMs ms) {
    if (!isOpen() || packet_index_.empty()) {
        return Result<std::shared_ptr<const DecodedVideoFrame>>::failure(
            ErrorCode::InvalidArgument,
            "VideoDecoder is not open"
        );
    }
    const int64_t target_idx = packet_index_.frameForTimeMs(ms);
    return seekToFrame(target_idx);
}

Result<std::shared_ptr<const DecodedVideoFrame>> VideoDecoder::stepFrame(int64_t delta) {
    if (!isOpen() || packet_index_.empty()) {
        return Result<std::shared_ptr<const DecodedVideoFrame>>::failure(
            ErrorCode::InvalidArgument,
            "VideoDecoder is not open"
        );
    }
    const int64_t cur = current_frame_index_.load(std::memory_order_acquire);
    const int64_t target = std::clamp<int64_t>(
        cur + delta,
        0,
        static_cast<int64_t>(packet_index_.size() - 1)
    );
    return seekToFrame(target);
}

void VideoDecoder::requestPrefetchFrom(int64_t start_frame_index) {
    if (!isOpen() || packet_index_.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(request_mutex_);
    if (has_seek_request_) {
        return;
    }
    prefetch_anchor_frame_ = std::clamp<int64_t>(
        start_frame_index,
        0,
        static_cast<int64_t>(packet_index_.size() - 1)
    );
    prefetch_enabled_ = true;
    request_cv_.notify_one();
}

Result<void> VideoDecoder::fallbackToSoftwareOnWorker() {
    Logger::warn(
        "VideoDecoder: mid-stream hardware decode failure on {}, switching to SW decode",
        hw_accel_.activeBackendLabel()
    );
    return openCodecLocked(true);
}

void VideoDecoder::workerLoop(std::stop_token stop_token) {
    while (!stop_token.stop_requested()) {
        bool do_seek = false;
        int64_t seek_target = 0;
        uint64_t seek_gen = 0;
        std::shared_ptr<DecodeTaskState> seek_task;
        bool do_prefetch = false;
        int64_t prefetch_anchor = 0;
        uint64_t current_gen = 0;

        {
            std::unique_lock<std::mutex> lock(request_mutex_);
            request_cv_.wait(lock, stop_token, [&]() {
                return has_seek_request_ || prefetch_enabled_;
            });

            if (stop_token.stop_requested()) {
                break;
            }

            if (has_seek_request_) {
                do_seek = true;
                seek_target = pending_seek_target_;
                seek_gen = pending_seek_generation_;
                seek_task = std::move(pending_seek_task_);
                has_seek_request_ = false;
            } else if (prefetch_enabled_) {
                do_prefetch = true;
                prefetch_anchor = prefetch_anchor_frame_;
                current_gen = generation_.load(std::memory_order_acquire);
            }
        }

        if (do_seek) {
            if (seek_task && !seek_task->tryStart()) {
                dropped_frames_.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            auto res = decodeTargetOnWorker(seek_target, seek_gen, stop_token);
            if (res.ok() && res.value()) {
                current_frame_index_.store(res.value()->frame_index, std::memory_order_release);
                std::lock_guard<std::mutex> slock(scrub_frame_mutex_);
                last_valid_scrub_frame_ = res.value();
            }
            {
                std::lock_guard<std::mutex> lock(request_mutex_);
                completed_seek_result_ = std::move(res);
                completed_seek_generation_ = seek_gen;
                seek_completed_ = true;
            }
            response_cv_.notify_all();
            continue;
        }

        if (do_prefetch) {
            const int64_t max_lookahead = static_cast<int64_t>(
                std::max<size_t>(4, ring_buffer_.maxFrames() / 2)
            );
            const int64_t end_prefetch = std::min<int64_t>(
                static_cast<int64_t>(packet_index_.size() - 1),
                prefetch_anchor + max_lookahead - 1
            );

            // Check if the next frame to prefetch is already cached or out of range.
            if (decoder_eof_ ||
                decoder_cursor_frame_ < 0 ||
                decoder_cursor_frame_ >= end_prefetch) {
                std::lock_guard<std::mutex> lock(request_mutex_);
                prefetch_enabled_ = false;
                continue;
            }

            if (ring_buffer_.contains(decoder_cursor_frame_ + 1)) {
                // Already cached; stop eager prefetching until playhead moves.
                std::lock_guard<std::mutex> lock(request_mutex_);
                prefetch_enabled_ = false;
                continue;
            }

            if (!decodeNextSequentialFrameOnWorker(current_gen, stop_token)) {
                std::lock_guard<std::mutex> lock(request_mutex_);
                prefetch_enabled_ = false;
            }
        }
    }
}

Result<std::shared_ptr<const DecodedVideoFrame>> VideoDecoder::decodeTargetOnWorker(
    int64_t target_frame_index,
    uint64_t request_generation,
    std::stop_token stop_token
) {
    if (auto cached = ring_buffer_.get(target_frame_index)) {
        seek_elisions_.fetch_add(1, std::memory_order_relaxed);
        return Result<std::shared_ptr<const DecodedVideoFrame>>::success(std::move(cached));
    }

    // Keyframe Seek Elision via PacketIndex:
    // If the nearest keyframe <= target is already at/behind last_demuxed_pts_ AND
    // target_pts >= ring_buffer_head_pts_ (within the same GOP / sequential window),
    // elide avformat_seek_file and decode sequentially without flushing the codec!
    const int64_t kf_idx = packet_index_.nearestKeyframeBefore(target_frame_index);
    const int64_t kf_pts = (kf_idx >= 0) ? packet_index_.entry(kf_idx).pts_ticks : 0;
    const int64_t target_pts = packet_index_.entry(target_frame_index).pts_ticks;

    const bool same_gop_elision =
        !decoder_eof_ &&
        decoder_cursor_frame_ >= 0 &&
        target_frame_index > decoder_cursor_frame_ &&
        last_demuxed_pts_ != AV_NOPTS_VALUE &&
        kf_pts <= last_demuxed_pts_ &&
        (ring_buffer_head_pts_ == AV_NOPTS_VALUE || target_pts >= ring_buffer_head_pts_) &&
        (target_frame_index - decoder_cursor_frame_) <= 64;

    const bool short_sequential =
        !decoder_eof_ &&
        decoder_cursor_frame_ >= 0 &&
        target_frame_index > decoder_cursor_frame_ &&
        (target_frame_index - decoder_cursor_frame_) <= kSequentialDecodeThreshold;

    if (same_gop_elision || short_sequential) {
        seek_elisions_.fetch_add(1, std::memory_order_relaxed);
        while (!stop_token.stop_requested() &&
               generation_.load(std::memory_order_acquire) == request_generation &&
               decoder_cursor_frame_ < target_frame_index &&
               !decoder_eof_) {
            if (!decodeNextSequentialFrameOnWorker(request_generation, stop_token)) {
                break;
            }
        }
        if (auto cached = ring_buffer_.get(target_frame_index)) {
            return Result<std::shared_ptr<const DecodedVideoFrame>>::success(std::move(cached));
        }
    }

    return decodeFromKeyframeOnWorker(target_frame_index, request_generation, stop_token, true);
}

Result<std::shared_ptr<const DecodedVideoFrame>> VideoDecoder::decodeFromKeyframeOnWorker(
    int64_t target_frame_index,
    uint64_t request_generation,
    std::stop_token stop_token,
    bool allow_sw_fallback
) {
    const int stream_idx = media_info_.video_stream_index;
    const int64_t keyframe_idx = packet_index_.nearestKeyframeBefore(target_frame_index);
    const int64_t stream_start_pts = packet_index_.entry(0).pts_ticks;
    const int64_t target_pts = packet_index_.entry(target_frame_index).pts_ticks;
    int64_t seek_pts = packet_index_.entry(keyframe_idx).pts_ticks;
    const int64_t frame_interval_pts =
        (packet_index_.size() >= 2)
            ? std::max<int64_t>(1, packet_index_.entry(1).pts_ticks - packet_index_.entry(0).pts_ticks)
            : 1;

    AvPacketPtr pkt = makeAvPacket();
    AvFramePtr raw_frame = makeAvFrame();
    if (!pkt || !raw_frame) {
        return Result<std::shared_ptr<const DecodedVideoFrame>>::failure(
            ErrorCode::InternalError,
            "Failed to allocate AVPacket/AVFrame for decoding"
        );
    }

    // Only keep the trailing window up to ring buffer capacity so huge GOPs never churn cache.
    const int64_t cache_window_start = std::max<int64_t>(
        0,
        target_frame_index - static_cast<int64_t>(ring_buffer_.maxFrames()) + 1
    );

    std::shared_ptr<const DecodedVideoFrame> target_frame;
    std::shared_ptr<const DecodedVideoFrame> last_decoded_frame;
    bool hw_failed = false;

    // Overshoot backoff loop: if first decoded packet after seek has pts > target_pts,
    // back off by 4 * frame_interval_pts (clamped to stream_start_pts) and retry cleanly.
    for (int attempt = 0; attempt < 4; ++attempt) {
        real_seeks_.fetch_add(1, std::memory_order_relaxed);
        int seek_err = avformat_seek_file(
            format_ctx_.get(),
            stream_idx,
            INT64_MIN,
            seek_pts,
            seek_pts,
            AVSEEK_FLAG_BACKWARD
        );
        if (seek_err < 0) {
            seek_err = av_seek_frame(
                format_ctx_.get(),
                stream_idx,
                seek_pts,
                AVSEEK_FLAG_BACKWARD
            );
        }
        if (seek_err < 0) {
            (void)av_seek_frame(format_ctx_.get(), stream_idx, 0, AVSEEK_FLAG_BACKWARD);
        }
        avcodec_flush_buffers(codec_ctx_.get());
        decoder_cursor_frame_ = -1;
        last_demuxed_pts_ = AV_NOPTS_VALUE;
        ring_buffer_head_pts_ = AV_NOPTS_VALUE;
        decoder_eof_ = false;

        target_frame.reset();
        last_decoded_frame.reset();
        bool sent_eof = false;
        bool has_pending_packet = false;
        bool saw_first_pts = false;
        int64_t min_pts_after_seek = AV_NOPTS_VALUE;
        bool overshoot_retry = false;

        while (!stop_token.stop_requested()) {
            if (generation_.load(std::memory_order_acquire) != request_generation) {
                return Result<std::shared_ptr<const DecodedVideoFrame>>::failure(
                    ErrorCode::InternalError,
                    "Seek superseded by newer request"
                );
            }

            if (!sent_eof) {
                if (!has_pending_packet) {
                    const int read_err = av_read_frame(format_ctx_.get(), pkt.get());
                    if (read_err == AVERROR_EOF || read_err < 0) {
                        sent_eof = true;
                        (void)avcodec_send_packet(codec_ctx_.get(), nullptr);
                    } else if (pkt->stream_index != stream_idx) {
                        av_packet_unref(pkt.get());
                        continue;
                    } else {
                        if (pkt->pts != AV_NOPTS_VALUE) {
                            last_demuxed_pts_ = std::max(last_demuxed_pts_, pkt->pts);
                        }
                        has_pending_packet = true;
                    }
                }

                if (has_pending_packet) {
                    const int send_err = avcodec_send_packet(codec_ctx_.get(), pkt.get());
                    if (send_err == AVERROR(EAGAIN)) {
                        // Keep pkt alive and drain frames before resending.
                    } else {
                        av_packet_unref(pkt.get());
                        has_pending_packet = false;
                        if (send_err < 0) {
                            if (allow_sw_fallback && hw_accel_.isHardwareActive()) {
                                hw_failed = true;
                                break;
                            }
                        }
                    }
                }
            }

            while (true) {
                const int recv_err = avcodec_receive_frame(codec_ctx_.get(), raw_frame.get());
                if (recv_err == AVERROR(EAGAIN)) {
                    break;
                }
                if (recv_err == AVERROR_EOF) {
                    decoder_eof_ = true;
                    break;
                }
                if (recv_err < 0) {
                    if (allow_sw_fallback && hw_accel_.isHardwareActive()) {
                        hw_failed = true;
                    }
                    break;
                }

                if (allow_sw_fallback && hw_accel_.isHardwareActive() && hw_accel_.hwFormatRejected()) {
                    av_frame_unref(raw_frame.get());
                    hw_failed = true;
                    break;
                }

                const int64_t pts = resolveFramePts(raw_frame.get());
                if (pts != AV_NOPTS_VALUE) {
                    if (!saw_first_pts) {
                        saw_first_pts = true;
                        min_pts_after_seek = pts;
                        if (min_pts_after_seek > target_pts &&
                            target_pts > stream_start_pts &&
                            seek_pts > stream_start_pts &&
                            attempt < 3) {
                            av_frame_unref(raw_frame.get());
                            seek_pts = std::max(stream_start_pts, seek_pts - 4 * frame_interval_pts);
                            overshoot_retry = true;
                            break;
                        }
                    }
                    last_demuxed_pts_ = std::max(last_demuxed_pts_, pts);
                }

                int64_t frame_idx = (pts != AV_NOPTS_VALUE)
                    ? packet_index_.frameForPtsTicks(pts)
                    : (decoder_cursor_frame_ + 1);
                frame_idx = std::clamp<int64_t>(
                    frame_idx,
                    0,
                    static_cast<int64_t>(packet_index_.size() - 1)
                );
                decoder_cursor_frame_ = frame_idx;

                if (frame_idx >= cache_window_start) {
                    auto cpu_res = hw_accel_.transferToCpuYuv(raw_frame.get());
                    if (!cpu_res.ok()) {
                        av_frame_unref(raw_frame.get());
                        if (allow_sw_fallback && hw_accel_.isHardwareActive()) {
                            hw_failed = true;
                            break;
                        }
                        return Result<std::shared_ptr<const DecodedVideoFrame>>::failure(
                            cpu_res.error().code,
                            cpu_res.error().message
                        );
                    }

                    const TimecodeMs time_ms = packet_index_.timeMsForFrame(frame_idx);
                    auto decoded_res = DecodedVideoFrame::fromCpuAvFrame(
                        cpu_res.value().get(),
                        frame_idx,
                        time_ms,
                        media_info_.color_space_bt709,
                        media_info_.full_range
                    );
                    if (decoded_res.ok()) {
                        auto frame_ptr = std::move(decoded_res.value());
                        last_decoded_frame = frame_ptr;
                        ring_buffer_.put(frame_ptr);
                        if (pts != AV_NOPTS_VALUE) {
                            if (ring_buffer_head_pts_ == AV_NOPTS_VALUE) {
                                ring_buffer_head_pts_ = pts;
                            } else {
                                ring_buffer_head_pts_ = std::min(ring_buffer_head_pts_, pts);
                            }
                        }
                        if (frame_idx == target_frame_index ||
                            (frame_idx > target_frame_index && !target_frame)) {
                            target_frame = frame_ptr;
                        }
                    }
                }

                av_frame_unref(raw_frame.get());

                if (target_frame || frame_idx >= target_frame_index) {
                    break;
                }
            }

            if (overshoot_retry || hw_failed || target_frame || decoder_eof_) {
                break;
            }
        }

        if (!overshoot_retry) {
            break;
        }
    }

    if (hw_failed && allow_sw_fallback) {
        auto fb_res = fallbackToSoftwareOnWorker();
        if (!fb_res.ok()) {
            return Result<std::shared_ptr<const DecodedVideoFrame>>::failure(
                fb_res.error().code,
                fb_res.error().message
            );
        }
        return decodeFromKeyframeOnWorker(target_frame_index, request_generation, stop_token, false);
    }

    if (target_frame) {
        return Result<std::shared_ptr<const DecodedVideoFrame>>::success(std::move(target_frame));
    }
    if (auto cached = ring_buffer_.get(target_frame_index)) {
        return Result<std::shared_ptr<const DecodedVideoFrame>>::success(std::move(cached));
    }
    if (last_decoded_frame) {
        return Result<std::shared_ptr<const DecodedVideoFrame>>::success(
            std::move(last_decoded_frame)
        );
    }

    return Result<std::shared_ptr<const DecodedVideoFrame>>::failure(
        ErrorCode::ParseError,
        "Failed to decode target frame index " + std::to_string(target_frame_index)
    );
}

bool VideoDecoder::decodeNextSequentialFrameOnWorker(
    uint64_t expected_generation,
    std::stop_token stop_token
) {
    if (decoder_eof_ || !format_ctx_ || !codec_ctx_) {
        return false;
    }

    AvPacketPtr pkt = makeAvPacket();
    AvFramePtr raw_frame = makeAvFrame();
    if (!pkt || !raw_frame) {
        return false;
    }

    const int stream_idx = media_info_.video_stream_index;

    while (!stop_token.stop_requested()) {
        if (generation_.load(std::memory_order_acquire) != expected_generation) {
            return false;
        }

        // First try draining a buffered frame from the decoder before reading more packets.
        const int recv_err = avcodec_receive_frame(codec_ctx_.get(), raw_frame.get());
        if (recv_err == 0) {
            const int64_t pts = resolveFramePts(raw_frame.get());
            int64_t frame_idx = (pts != AV_NOPTS_VALUE)
                ? packet_index_.frameForPtsTicks(pts)
                : (decoder_cursor_frame_ + 1);
            frame_idx = std::clamp<int64_t>(
                frame_idx,
                0,
                static_cast<int64_t>(packet_index_.size() - 1)
            );
            decoder_cursor_frame_ = frame_idx;

            auto cpu_res = hw_accel_.transferToCpuYuv(raw_frame.get());
            av_frame_unref(raw_frame.get());
            if (!cpu_res.ok()) {
                if (hw_accel_.isHardwareActive()) {
                    (void)fallbackToSoftwareOnWorker();
                }
                return false;
            }

            const TimecodeMs time_ms = packet_index_.timeMsForFrame(frame_idx);
            auto decoded_res = DecodedVideoFrame::fromCpuAvFrame(
                cpu_res.value().get(),
                frame_idx,
                time_ms,
                media_info_.color_space_bt709,
                media_info_.full_range
            );
            if (decoded_res.ok()) {
                ring_buffer_.put(std::move(decoded_res.value()));
                return true;
            }
            return false;
        }

        if (recv_err == AVERROR_EOF) {
            decoder_eof_ = true;
            return false;
        }
        if (recv_err != AVERROR(EAGAIN)) {
            return false;
        }

        const int read_err = av_read_frame(format_ctx_.get(), pkt.get());
        if (read_err == AVERROR_EOF) {
            (void)avcodec_send_packet(codec_ctx_.get(), nullptr);
            continue;
        }
        if (read_err < 0) {
            decoder_eof_ = true;
            return false;
        }

        if (pkt->stream_index != stream_idx) {
            av_packet_unref(pkt.get());
            continue;
        }

        const int send_err = avcodec_send_packet(codec_ctx_.get(), pkt.get());
        if (send_err == AVERROR(EAGAIN)) {
            // Drain one frame on next loop iteration, then resend.
            // To avoid leaking/dropping pkt, re-send immediately after draining.
            const int drain_err = avcodec_receive_frame(codec_ctx_.get(), raw_frame.get());
            if (drain_err == 0) {
                const int64_t pts = resolveFramePts(raw_frame.get());
                int64_t frame_idx = (pts != AV_NOPTS_VALUE)
                    ? packet_index_.frameForPtsTicks(pts)
                    : (decoder_cursor_frame_ + 1);
                frame_idx = std::clamp<int64_t>(
                    frame_idx,
                    0,
                    static_cast<int64_t>(packet_index_.size() - 1)
                );
                decoder_cursor_frame_ = frame_idx;

                auto cpu_res = hw_accel_.transferToCpuYuv(raw_frame.get());
                av_frame_unref(raw_frame.get());
                (void)avcodec_send_packet(codec_ctx_.get(), pkt.get());
                av_packet_unref(pkt.get());
                if (!cpu_res.ok()) {
                    if (hw_accel_.isHardwareActive()) {
                        (void)fallbackToSoftwareOnWorker();
                    }
                    return false;
                }
                const TimecodeMs time_ms = packet_index_.timeMsForFrame(frame_idx);
                auto decoded_res = DecodedVideoFrame::fromCpuAvFrame(
                    cpu_res.value().get(),
                    frame_idx,
                    time_ms,
                    media_info_.color_space_bt709,
                    media_info_.full_range
                );
                if (decoded_res.ok()) {
                    ring_buffer_.put(std::move(decoded_res.value()));
                    return true;
                }
                return false;
            }
            av_packet_unref(pkt.get());
            return false;
        }
        av_packet_unref(pkt.get());
        if (send_err < 0) {
            return false;
        }
    }

    return false;
}

} // namespace replaylark::media
