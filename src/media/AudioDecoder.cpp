#include "media/AudioDecoder.hpp"

#include "core/Logger.hpp"

#include <algorithm>
#include <cstring>

namespace replaylark::media {

AudioDecoder::~AudioDecoder() {
    close();
}

Result<void> AudioDecoder::open(const std::filesystem::path& path) {
    close();
    media_path_ = path;
    suspended_.store(false, std::memory_order_release);

    auto fmt_res = openInputFormat(path);
    if (!fmt_res.ok()) {
        return Result<void>::failure(fmt_res.error().code, fmt_res.error().message);
    }
    AvFormatPtr fmt = std::move(fmt_res.value());

    const int audio_idx = av_find_best_stream(fmt.get(), AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (audio_idx < 0 || fmt->streams[audio_idx] == nullptr ||
        fmt->streams[audio_idx]->codecpar == nullptr) {
        // Video-only file: valid per Audit Gate A5.
        is_open_.store(true, std::memory_order_release);
        has_audio_.store(false, std::memory_order_release);
        eof_.store(true, std::memory_order_release);
        Logger::info("AudioDecoder: no audio stream in file (video-only mode)");
        return Result<void>::success();
    }

    const AVStream* astream = fmt->streams[audio_idx];
    const AVCodecParameters* apar = astream->codecpar;
    const AVCodec* decoder = avcodec_find_decoder(apar->codec_id);
    if (decoder == nullptr) {
        Logger::warn("AudioDecoder: unsupported audio codec id={}, running muted", static_cast<int>(apar->codec_id));
        is_open_.store(true, std::memory_order_release);
        has_audio_.store(false, std::memory_order_release);
        eof_.store(true, std::memory_order_release);
        return Result<void>::success();
    }

    AvCodecCtxPtr ctx(avcodec_alloc_context3(decoder));
    if (!ctx) {
        return Result<void>::failure(ErrorCode::InternalError, "avcodec_alloc_context3 failed for audio");
    }

    int err = avcodec_parameters_to_context(ctx.get(), apar);
    if (err < 0) {
        return Result<void>::failure(
            ErrorCode::ParseError,
            "avcodec_parameters_to_context (audio) failed: " + ffmpegErrorToString(err)
        );
    }
    ctx->pkt_timebase = astream->time_base;

    err = avcodec_open2(ctx.get(), decoder, nullptr);
    if (err < 0) {
        Logger::warn("AudioDecoder: avcodec_open2 failed ({}), running muted", ffmpegErrorToString(err));
        is_open_.store(true, std::memory_order_release);
        has_audio_.store(false, std::memory_order_release);
        eof_.store(true, std::memory_order_release);
        return Result<void>::success();
    }

    // FFmpeg 7+ channel layout handling (never use deprecated channels/channel_layout).
    AVChannelLayout in_layout{};
    if (ctx->ch_layout.nb_channels > 0) {
        err = av_channel_layout_copy(&in_layout, &ctx->ch_layout);
    } else {
        av_channel_layout_default(&in_layout, 2);
        err = 0;
    }
    if (err < 0) {
        av_channel_layout_default(&in_layout, 2);
    }

    AVChannelLayout out_layout = AV_CHANNEL_LAYOUT_STEREO;
    SwrContext* raw_swr = nullptr;
    err = swr_alloc_set_opts2(
        &raw_swr,
        &out_layout,
        AV_SAMPLE_FMT_FLT,
        kOutputSampleRate,
        &in_layout,
        ctx->sample_fmt,
        (ctx->sample_rate > 0) ? ctx->sample_rate : kOutputSampleRate,
        0,
        nullptr
    );
    av_channel_layout_uninit(&in_layout);

    if (err < 0 || raw_swr == nullptr) {
        return Result<void>::failure(
            ErrorCode::InternalError,
            "swr_alloc_set_opts2 failed: " + ffmpegErrorToString(err)
        );
    }
    SwrCtxPtr swr(raw_swr);

    err = swr_init(swr.get());
    if (err < 0) {
        return Result<void>::failure(
            ErrorCode::InternalError,
            "swr_init failed: " + ffmpegErrorToString(err)
        );
    }

    format_ctx_ = std::move(fmt);
    codec_ctx_ = std::move(ctx);
    swr_ctx_ = std::move(swr);
    audio_stream_index_ = audio_idx;
    stream_time_base_ = (astream->time_base.num > 0 && astream->time_base.den > 0)
        ? astream->time_base
        : AVRational{1, 1000};
    base_pts_ticks_ = (astream->start_time != AV_NOPTS_VALUE) ? astream->start_time : 0;

    {
        std::lock_guard<std::mutex> lock(ring_mutex_);
        ring_samples_.assign(kRingCapacityFrames * kOutputChannels, 0.0f);
        clearRingLocked();
    }

    {
        std::lock_guard<std::mutex> lock(worker_mutex_);
        seek_requested_ = false;
        pending_seek_ms_ = 0;
    }

    eof_.store(false, std::memory_order_release);
    has_audio_.store(true, std::memory_order_release);
    is_open_.store(true, std::memory_order_release);

    worker_thread_ = std::jthread([this](std::stop_token st) {
        workerLoop(std::move(st));
    });

    Logger::info(
        "AudioDecoder: opened {} ({} Hz, {} ch -> 48000 Hz stereo f32)",
        avcodec_get_name(apar->codec_id),
        codec_ctx_->sample_rate,
        codec_ctx_->ch_layout.nb_channels
    );
    return Result<void>::success();
}

void AudioDecoder::suspend() {
    if (!is_open_.load(std::memory_order_acquire) || suspended_.load(std::memory_order_acquire)) {
        return;
    }

    is_open_.store(false, std::memory_order_release);
    if (worker_thread_.joinable()) {
        worker_thread_.request_stop();
        worker_cv_.notify_all();
        worker_thread_.join();
    }

    swr_ctx_.reset();
    codec_ctx_.reset();
    format_ctx_.reset();
    audio_stream_index_ = -1;

    {
        std::lock_guard<std::mutex> lock(ring_mutex_);
        ring_samples_.clear();
        ring_samples_.shrink_to_fit();
        clearRingLocked();
    }
    suspended_.store(true, std::memory_order_release);
}

Result<void> AudioDecoder::wakeup(TimecodeMs initial_seek_ms) {
    if (is_open_.load(std::memory_order_acquire) && !suspended_.load(std::memory_order_acquire)) {
        if (initial_seek_ms > 0) {
            seekToTimeMs(initial_seek_ms);
        }
        return Result<void>::success();
    }
    if (media_path_.empty()) {
        return Result<void>::failure(ErrorCode::InvalidArgument, "AudioDecoder cannot wakeup without media path");
    }
    const std::filesystem::path saved_path = media_path_;
    auto res = open(saved_path);
    if (res.ok() && hasAudio() && initial_seek_ms > 0) {
        seekToTimeMs(initial_seek_ms);
    }
    return res;
}

bool AudioDecoder::checkAndCorrectSampleDrift(int64_t expected_sample_pos) {
    std::lock_guard<std::mutex> lock(ring_mutex_);
    if (!anchor_valid_) {
        return false;
    }
    const int64_t current_sample_pos =
        (anchor_time_ms_ * kOutputSampleRate) / 1000 + consumed_frames_since_anchor_;
    const int64_t drift = expected_sample_pos - current_sample_pos;
    if (std::abs(drift) <= kMaxAllowedMismatchSamples) {
        return false;
    }
    if (drift > 0) {
        // Skip ahead within buffered ring frames.
        const size_t skip = std::min<size_t>(available_frames_, static_cast<size_t>(drift));
        read_pos_ = (read_pos_ + skip) % kRingCapacityFrames;
        available_frames_ -= skip;
        consumed_frames_since_anchor_ += static_cast<int64_t>(skip);
    } else {
        // Re-anchor smoothly backward by zero-padding deficit (caller ramps gain).
        consumed_frames_since_anchor_ += drift;
    }
    return true;
}

void AudioDecoder::close() {
    is_open_.store(false, std::memory_order_release);
    suspended_.store(false, std::memory_order_release);
    has_audio_.store(false, std::memory_order_release);

    if (worker_thread_.joinable()) {
        worker_thread_.request_stop();
        worker_cv_.notify_all();
        worker_thread_.join();
    }

    swr_ctx_.reset();
    codec_ctx_.reset();
    format_ctx_.reset();
    audio_stream_index_ = -1;
    media_path_.clear();

    std::lock_guard<std::mutex> lock(ring_mutex_);
    ring_samples_.clear();
    clearRingLocked();
}

void AudioDecoder::clearRingLocked() {
    read_pos_ = 0;
    write_pos_ = 0;
    available_frames_ = 0;
    consumed_frames_since_anchor_ = 0;
    anchor_valid_ = false;
}

void AudioDecoder::seekToTimeMs(TimecodeMs target_ms) {
    if (!hasAudio()) {
        return;
    }
    const TimecodeMs clamped = std::max<TimecodeMs>(0, target_ms);
    {
        std::lock_guard<std::mutex> rlock(ring_mutex_);
        clearRingLocked();
        anchor_time_ms_ = clamped;
    }
    {
        std::lock_guard<std::mutex> wlock(worker_mutex_);
        seek_requested_ = true;
        pending_seek_ms_ = clamped;
    }
    eof_.store(false, std::memory_order_release);
    worker_cv_.notify_one();
}

size_t AudioDecoder::bufferedFrames() const noexcept {
    std::lock_guard<std::mutex> lock(ring_mutex_);
    return available_frames_;
}

void AudioDecoder::pushFrames(
    const float* interleaved,
    size_t frame_count,
    TimecodeMs first_frame_time_ms
) {
    if (interleaved == nullptr || frame_count == 0) {
        return;
    }

    std::lock_guard<std::mutex> lock(ring_mutex_);
    if (ring_samples_.empty()) {
        return;
    }

    if (!anchor_valid_) {
        anchor_time_ms_ = first_frame_time_ms;
        consumed_frames_since_anchor_ = 0;
        anchor_valid_ = true;
    }

    const size_t free_frames = kRingCapacityFrames - available_frames_;
    const size_t to_write = std::min(frame_count, free_frames);
    if (to_write == 0) {
        return;
    }

    const size_t first_chunk = std::min(to_write, kRingCapacityFrames - write_pos_);
    std::memcpy(
        ring_samples_.data() + write_pos_ * kOutputChannels,
        interleaved,
        first_chunk * kOutputChannels * sizeof(float)
    );
    const size_t second_chunk = to_write - first_chunk;
    if (second_chunk > 0) {
        std::memcpy(
            ring_samples_.data(),
            interleaved + first_chunk * kOutputChannels,
            second_chunk * kOutputChannels * sizeof(float)
        );
    }

    write_pos_ = (write_pos_ + to_write) % kRingCapacityFrames;
    available_frames_ += to_write;
}

size_t AudioDecoder::readFrames(
    float* out_interleaved,
    size_t max_frames,
    TimecodeMs* out_end_time_ms
) {
    if (out_interleaved == nullptr || max_frames == 0 || !hasAudio()) {
        return 0;
    }

    size_t to_read = 0;
    {
        std::lock_guard<std::mutex> lock(ring_mutex_);
        to_read = std::min(max_frames, available_frames_);
        if (to_read > 0) {
            const size_t first_chunk = std::min(to_read, kRingCapacityFrames - read_pos_);
            std::memcpy(
                out_interleaved,
                ring_samples_.data() + read_pos_ * kOutputChannels,
                first_chunk * kOutputChannels * sizeof(float)
            );
            const size_t second_chunk = to_read - first_chunk;
            if (second_chunk > 0) {
                std::memcpy(
                    out_interleaved + first_chunk * kOutputChannels,
                    ring_samples_.data(),
                    second_chunk * kOutputChannels * sizeof(float)
                );
            }

            read_pos_ = (read_pos_ + to_read) % kRingCapacityFrames;
            available_frames_ -= to_read;
            consumed_frames_since_anchor_ += static_cast<int64_t>(to_read);

            if (out_end_time_ms != nullptr && anchor_valid_) {
                const TimecodeMs delta_ms =
                    (consumed_frames_since_anchor_ * 1000) / kOutputSampleRate;
                *out_end_time_ms = anchor_time_ms_ + delta_ms;
            }
        }
    }

    if (to_read > 0) {
        worker_cv_.notify_one();
    }
    return to_read;
}

void AudioDecoder::performSeekOnWorker(TimecodeMs target_ms) {
    if (!format_ctx_ || !codec_ctx_ || audio_stream_index_ < 0) {
        return;
    }

    const int64_t seek_pts = base_pts_ticks_ + timeMsToPts(target_ms, stream_time_base_);
    const int err = av_seek_frame(
        format_ctx_.get(),
        audio_stream_index_,
        seek_pts,
        AVSEEK_FLAG_BACKWARD
    );
    if (err < 0) {
        (void)av_seek_frame(format_ctx_.get(), audio_stream_index_, 0, AVSEEK_FLAG_BACKWARD);
    }
    avcodec_flush_buffers(codec_ctx_.get());
    if (swr_ctx_) {
        // Drain swr internal delay buffer cleanly on seek.
        swr_convert(swr_ctx_.get(), nullptr, 0, nullptr, 0);
    }
    eof_.store(false, std::memory_order_release);
}

void AudioDecoder::workerLoop(std::stop_token stop_token) {
    AvPacketPtr pkt = makeAvPacket();
    AvFramePtr frame = makeAvFrame();
    if (!pkt || !frame) {
        return;
    }

    std::vector<float> resampled_scratch;
    constexpr size_t kHighWaterFrames = kRingCapacityFrames - (kOutputSampleRate / 4); // Keep <= 1.75s

    bool has_pending_pkt = false;
    bool sent_eof = false;

    while (!stop_token.stop_requested()) {
        // Check for seek requests first.
        bool do_seek = false;
        TimecodeMs seek_target = 0;
        {
            std::unique_lock<std::mutex> lock(worker_mutex_);
            worker_cv_.wait(lock, stop_token, [&]() {
                return seek_requested_ || (!eof_.load(std::memory_order_acquire) &&
                                           bufferedFrames() < kHighWaterFrames);
            });
            if (stop_token.stop_requested()) {
                break;
            }
            if (seek_requested_) {
                do_seek = true;
                seek_target = pending_seek_ms_;
                seek_requested_ = false;
            }
        }

        if (do_seek) {
            if (has_pending_pkt) {
                av_packet_unref(pkt.get());
                has_pending_pkt = false;
            }
            sent_eof = false;
            performSeekOnWorker(seek_target);
            continue;
        }

        if (eof_.load(std::memory_order_acquire)) {
            continue;
        }

        // Read & send one audio packet.
        if (!sent_eof) {
            if (!has_pending_pkt) {
                const int read_err = av_read_frame(format_ctx_.get(), pkt.get());
                if (read_err == AVERROR_EOF || read_err < 0) {
                    sent_eof = true;
                    (void)avcodec_send_packet(codec_ctx_.get(), nullptr);
                } else if (pkt->stream_index != audio_stream_index_) {
                    av_packet_unref(pkt.get());
                    continue;
                } else {
                    has_pending_pkt = true;
                }
            }

            if (has_pending_pkt) {
                const int send_err = avcodec_send_packet(codec_ctx_.get(), pkt.get());
                if (send_err != AVERROR(EAGAIN)) {
                    av_packet_unref(pkt.get());
                    has_pending_pkt = false;
                }
            }
        }

        // Drain all decoded audio frames.
        while (!stop_token.stop_requested()) {
            const int recv_err = avcodec_receive_frame(codec_ctx_.get(), frame.get());
            if (recv_err == AVERROR(EAGAIN)) {
                break;
            }
            if (recv_err == AVERROR_EOF) {
                eof_.store(true, std::memory_order_release);
                break;
            }
            if (recv_err < 0) {
                break;
            }

            const int64_t pts = (frame->best_effort_timestamp != AV_NOPTS_VALUE)
                ? frame->best_effort_timestamp
                : frame->pts;
            TimecodeMs frame_time_ms = 0;
            if (pts != AV_NOPTS_VALUE) {
                frame_time_ms = std::max<TimecodeMs>(
                    0,
                    ptsToTimeMs(pts - base_pts_ticks_, stream_time_base_)
                );
            }

            const int max_out_samples = swr_get_out_samples(swr_ctx_.get(), frame->nb_samples);
            if (max_out_samples > 0) {
                resampled_scratch.resize(static_cast<size_t>(max_out_samples) * kOutputChannels);
                uint8_t* out_planes[1] = {
                    reinterpret_cast<uint8_t*>(resampled_scratch.data())
                };
                const int converted = swr_convert(
                    swr_ctx_.get(),
                    out_planes,
                    max_out_samples,
                    const_cast<const uint8_t**>(frame->extended_data),
                    frame->nb_samples
                );
                if (converted > 0) {
                    // Wait briefly if ring is temporarily full while checking for seeks/stop.
                    size_t offset = 0;
                    size_t remaining = static_cast<size_t>(converted);
                    while (remaining > 0 && !stop_token.stop_requested()) {
                        {
                            std::lock_guard<std::mutex> wlock(worker_mutex_);
                            if (seek_requested_) {
                                remaining = 0;
                                break;
                            }
                        }
                        const size_t free_space = kRingCapacityFrames - bufferedFrames();
                        if (free_space == 0) {
                            std::unique_lock<std::mutex> wlock(worker_mutex_);
                            worker_cv_.wait_for(wlock, stop_token, std::chrono::milliseconds(5), [&]() {
                                return seek_requested_ || bufferedFrames() < kHighWaterFrames;
                            });
                            continue;
                        }
                        const size_t chunk = std::min(remaining, free_space);
                        const TimecodeMs chunk_ms =
                            frame_time_ms + static_cast<TimecodeMs>((offset * 1000) / kOutputSampleRate);
                        pushFrames(
                            resampled_scratch.data() + offset * kOutputChannels,
                            chunk,
                            chunk_ms
                        );
                        offset += chunk;
                        remaining -= chunk;
                    }
                }
            }

            av_frame_unref(frame.get());
        }
    }

    if (has_pending_pkt) {
        av_packet_unref(pkt.get());
    }
}

} // namespace replaylark::media
