#include "render/VideoEncoder.hpp"
#include "core/PortablePaths.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

namespace replaylark::render {

namespace {

std::string toLowerAscii(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

std::filesystem::path sanitizeOutputPath(const std::filesystem::path& path) {
    if (path.empty()) {
        return {};
    }
    const std::wstring clean_name = PortablePaths::sanitizeNtfsFilename(path.filename().wstring());
    if (path.has_parent_path()) {
        return path.parent_path() / clean_name;
    }
    return std::filesystem::path(clean_name);
}

void appendUnique(std::vector<std::string>& list, const std::string& item) {
    if (std::find(list.begin(), list.end(), item) == list.end()) {
        list.push_back(item);
    }
}

} // namespace

VideoContainer VideoEncoder::containerFromExtension(const std::filesystem::path& path) noexcept {
    const std::string ext = toLowerAscii(path.extension().string());
    if (ext == ".mkv") return VideoContainer::Mkv;
    if (ext == ".mov") return VideoContainer::Mov;
    if (ext == ".webm") return VideoContainer::Webm;
    return VideoContainer::Mp4;
}

const char* VideoEncoder::ffmpegFormatName(VideoContainer container) noexcept {
    switch (container) {
        case VideoContainer::Mp4: return "mp4";
        case VideoContainer::Mkv: return "matroska";
        case VideoContainer::Mov: return "mov";
        case VideoContainer::Webm: return "webm";
    }
    return "mp4";
}

void VideoEncoder::mixAudioTracks(
    const std::vector<AudioMixTrackInput>& tracks,
    size_t frame_count,
    std::vector<float>& out_stereo_interleaved
) {
    const size_t total_samples = frame_count * 2u;
    out_stereo_interleaved.assign(total_samples, 0.0f);

    for (const auto& track : tracks) {
        if (track.muted || track.stereo_interleaved == nullptr || track.gain <= 0.0f) {
            continue;
        }
        const size_t n_frames = std::min(frame_count, track.frame_count);
        const size_t n_samples = n_frames * 2u;
        for (size_t i = 0; i < n_samples; ++i) {
            out_stereo_interleaved[i] += track.stereo_interleaved[i] * track.gain;
        }
    }

    // Soft-clip mixed stereo float samples to [-1.0, 1.0].
    for (float& s : out_stereo_interleaved) {
        if (s > 1.0f || s < -1.0f) {
            s = std::tanh(s);
        }
    }
}

std::vector<std::string> VideoEncoder::buildCandidateEncoderList(
    const VideoEncoderConfig& config
) const {
    std::vector<std::string> candidates;

    if (config.container == VideoContainer::Webm) {
        appendUnique(candidates, "libvpx-vp9");
        appendUnique(candidates, "libvpx");
        return candidates;
    }

    const std::string pref = toLowerAscii(config.preferred_encoder);
    const bool want_hevc = (config.codec_pref == VideoCodecPreference::H265);

    if (pref == "libopenh264" || pref == "openh264" || pref == "sw" || pref == "software") {
        appendUnique(candidates, "libopenh264");
        return candidates;
    }

    if (want_hevc) {
        if (pref == "nvenc" || config.hw_caps.selected_gpu.vendor == GpuVendor::Nvidia) {
            appendUnique(candidates, "hevc_nvenc");
        } else if (pref == "amf" || config.hw_caps.selected_gpu.vendor == GpuVendor::Amd) {
            appendUnique(candidates, "hevc_amf");
        } else if (pref == "qsv" || config.hw_caps.selected_gpu.vendor == GpuVendor::Intel) {
            appendUnique(candidates, "hevc_qsv");
        }
        appendUnique(candidates, "hevc_nvenc");
        appendUnique(candidates, "hevc_amf");
        appendUnique(candidates, "hevc_qsv");
    }

    // Strictly LGPL H.264 hardware-first fallback order (ZERO GPL libx264).
    if (pref == "nvenc" || config.hw_caps.selected_gpu.vendor == GpuVendor::Nvidia) {
        appendUnique(candidates, "h264_nvenc");
    } else if (pref == "amf" || config.hw_caps.selected_gpu.vendor == GpuVendor::Amd) {
        appendUnique(candidates, "h264_amf");
    } else if (pref == "qsv" || config.hw_caps.selected_gpu.vendor == GpuVendor::Intel) {
        appendUnique(candidates, "h264_qsv");
    }

    appendUnique(candidates, "h264_nvenc");
    appendUnique(candidates, "h264_amf");
    appendUnique(candidates, "h264_qsv");
    appendUnique(candidates, "libopenh264");
    return candidates;
}

Result<void> VideoEncoder::open(const VideoEncoderConfig& config) {
    abort();

    if (config.output_path.empty()) {
        return Result<void>::failure(ErrorCode::InvalidArgument, "Encoder output path is empty");
    }
    if (config.width < 16 || config.height < 16 || (config.width % 2) != 0 || (config.height % 2) != 0) {
        return Result<void>::failure(
            ErrorCode::InvalidArgument,
            "Video dimensions must be even and >= 16x16"
        );
    }
    if (config.fps_num <= 0 || config.fps_den <= 0) {
        return Result<void>::failure(ErrorCode::InvalidArgument, "Invalid frame rate");
    }

    config_ = config;
    target_path_ = sanitizeOutputPath(config.output_path);
    tmp_path_ = target_path_;
    tmp_path_ += L".tmp";

    std::error_code ec;
    if (target_path_.has_parent_path()) {
        std::filesystem::create_directories(target_path_.parent_path(), ec);
        if (ec) {
            return Result<void>::failure(ErrorCode::IoError, "Failed to create output directory");
        }
    }

    const std::string utf8_tmp = media::pathToFfmpegUtf8(tmp_path_);
    const char* fmt_name = ffmpegFormatName(config_.container);

    AVFormatContext* raw_fmt = nullptr;
    int err = avformat_alloc_output_context2(&raw_fmt, nullptr, fmt_name, utf8_tmp.c_str());
    if (err < 0 || raw_fmt == nullptr) {
        return Result<void>::failure(
            ErrorCode::InternalError,
            "avformat_alloc_output_context2 failed: " + media::ffmpegErrorToString(err)
        );
    }
    format_ctx_.reset(raw_fmt);

    const auto vid_res = openVideoStream(config_);
    if (!vid_res) {
        abort();
        return vid_res;
    }

    if (config_.include_audio) {
        const auto aud_res = openAudioStream(config_);
        if (!aud_res) {
            abort();
            return aud_res;
        }
    }

    if ((format_ctx_->oformat->flags & AVFMT_NOFILE) == 0) {
        err = avio_open(&format_ctx_->pb, utf8_tmp.c_str(), AVIO_FLAG_WRITE);
        if (err < 0) {
            abort();
            return Result<void>::failure(
                ErrorCode::IoError,
                "avio_open failed: " + media::ffmpegErrorToString(err)
            );
        }
    }

    AVDictionary* mux_opts = nullptr;
    if (config_.container == VideoContainer::Mp4 || config_.container == VideoContainer::Mov) {
        av_dict_set(&mux_opts, "movflags", "+faststart", 0);
    }

    err = avformat_write_header(format_ctx_.get(), &mux_opts);
    av_dict_free(&mux_opts);
    if (err < 0) {
        abort();
        return Result<void>::failure(
            ErrorCode::IoError,
            "avformat_write_header failed: " + media::ffmpegErrorToString(err)
        );
    }

    packet_ = media::makeAvPacket();
    if (!packet_) {
        abort();
        return Result<void>::failure(ErrorCode::InternalError, "Failed to allocate AVPacket");
    }

    next_video_pts_ = 0;
    next_audio_pts_ = 0;
    audio_fifo_.clear();
    is_open_ = true;
    finalized_ = false;
    return Result<void>::success();
}

Result<void> VideoEncoder::openVideoStream(const VideoEncoderConfig& config) {
    const auto candidates = buildCandidateEncoderList(config);
    std::string last_err = "No LGPL video encoder available";

    for (const auto& name : candidates) {
        const AVCodec* codec = avcodec_find_encoder_by_name(name.c_str());
        if (codec == nullptr) {
            continue;
        }

        media::AvCodecCtxPtr ctx(avcodec_alloc_context3(codec));
        if (!ctx) {
            continue;
        }

        ctx->width = config.width;
        ctx->height = config.height;
        ctx->pix_fmt = AV_PIX_FMT_YUV420P;
        ctx->time_base = AVRational{config.fps_den, config.fps_num};
        ctx->framerate = AVRational{config.fps_num, config.fps_den};
        ctx->bit_rate = std::max<int64_t>(500000, config.video_bitrate_bps);
        ctx->gop_size = std::max(1, config.fps_num * 2);
        ctx->max_b_frames = 0;
        ctx->colorspace = AVCOL_SPC_BT709;
        ctx->color_primaries = AVCOL_PRI_BT709;
        ctx->color_trc = AVCOL_TRC_BT709;
        ctx->color_range = AVCOL_RANGE_MPEG;

        if ((format_ctx_->oformat->flags & AVFMT_GLOBALHEADER) != 0) {
            ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        }

        AVDictionary* enc_opts = nullptr;
        if (name.find("nvenc") != std::string::npos) {
            av_dict_set(&enc_opts, "preset", "p4", 0);
            av_dict_set(&enc_opts, "rc", "vbr", 0);
        } else if (name.find("amf") != std::string::npos) {
            av_dict_set(&enc_opts, "quality", "balanced", 0);
        } else if (name.find("qsv") != std::string::npos) {
            av_dict_set(&enc_opts, "preset", "medium", 0);
        }

        const int open_err = avcodec_open2(ctx.get(), codec, &enc_opts);
        av_dict_free(&enc_opts);
        if (open_err < 0) {
            last_err = name + ": " + media::ffmpegErrorToString(open_err);
            continue;
        }

        video_stream_ = avformat_new_stream(format_ctx_.get(), nullptr);
        if (video_stream_ == nullptr) {
            return Result<void>::failure(ErrorCode::InternalError, "avformat_new_stream(video) failed");
        }

        const int par_err = avcodec_parameters_from_context(video_stream_->codecpar, ctx.get());
        if (par_err < 0) {
            return Result<void>::failure(
                ErrorCode::InternalError,
                "avcodec_parameters_from_context(video) failed: " + media::ffmpegErrorToString(par_err)
            );
        }

        video_stream_->time_base = ctx->time_base;
        video_stream_->avg_frame_rate = ctx->framerate;
        video_enc_ctx_ = std::move(ctx);
        active_video_encoder_ = name;
        break;
    }

    if (!video_enc_ctx_) {
        return Result<void>::failure(
            ErrorCode::HardwareError,
            "Failed to open any LGPL video encoder (" + last_err + ")"
        );
    }

    video_frame_ = media::makeAvFrame();
    if (!video_frame_) {
        return Result<void>::failure(ErrorCode::InternalError, "Failed to allocate video AVFrame");
    }
    video_frame_->format = video_enc_ctx_->pix_fmt;
    video_frame_->width = config.width;
    video_frame_->height = config.height;
    const int buf_err = av_frame_get_buffer(video_frame_.get(), 32);
    if (buf_err < 0) {
        return Result<void>::failure(
            ErrorCode::InternalError,
            "av_frame_get_buffer(video) failed: " + media::ffmpegErrorToString(buf_err)
        );
    }

    sws_ctx_.reset(sws_getContext(
        config.width,
        config.height,
        AV_PIX_FMT_RGBA,
        config.width,
        config.height,
        video_enc_ctx_->pix_fmt,
        SWS_BILINEAR,
        nullptr,
        nullptr,
        nullptr
    ));
    if (!sws_ctx_) {
        return Result<void>::failure(ErrorCode::InternalError, "sws_getContext(RGBA->YUV420P) failed");
    }

    return Result<void>::success();
}

Result<void> VideoEncoder::openAudioStream(const VideoEncoderConfig& config) {
    const AVCodec* audio_codec = nullptr;
    if (config.container == VideoContainer::Webm) {
        audio_codec = avcodec_find_encoder_by_name("libopus");
        if (audio_codec == nullptr) {
            audio_codec = avcodec_find_encoder(AV_CODEC_ID_OPUS);
        }
    } else {
        // Built-in LGPL FFmpeg AAC encoder.
        audio_codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    }

    if (audio_codec == nullptr) {
        return Result<void>::failure(ErrorCode::HardwareError, "LGPL audio encoder not available");
    }

    media::AvCodecCtxPtr ctx(avcodec_alloc_context3(audio_codec));
    if (!ctx) {
        return Result<void>::failure(ErrorCode::InternalError, "avcodec_alloc_context3(audio) failed");
    }

    // FFmpeg 7+ AVChannelLayout API.
    av_channel_layout_default(&ctx->ch_layout, config.audio_channels);
    ctx->sample_rate = config.audio_sample_rate;
    ctx->bit_rate = config.audio_bitrate_bps;
    ctx->sample_fmt = AV_SAMPLE_FMT_FLTP;
    ctx->time_base = AVRational{1, config.audio_sample_rate};
    if ((format_ctx_->oformat->flags & AVFMT_GLOBALHEADER) != 0) {
        ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    }

    int err = avcodec_open2(ctx.get(), audio_codec, nullptr);
    if (err < 0) {
        return Result<void>::failure(
            ErrorCode::InternalError,
            "avcodec_open2(audio) failed: " + media::ffmpegErrorToString(err)
        );
    }

    audio_stream_ = avformat_new_stream(format_ctx_.get(), nullptr);
    if (audio_stream_ == nullptr) {
        return Result<void>::failure(ErrorCode::InternalError, "avformat_new_stream(audio) failed");
    }

    err = avcodec_parameters_from_context(audio_stream_->codecpar, ctx.get());
    if (err < 0) {
        return Result<void>::failure(
            ErrorCode::InternalError,
            "avcodec_parameters_from_context(audio) failed: " + media::ffmpegErrorToString(err)
        );
    }
    audio_stream_->time_base = ctx->time_base;

    // FFmpeg 7+ swr_alloc_set_opts2 for interleaved float -> encoder planar float.
    AVChannelLayout in_layout{};
    av_channel_layout_default(&in_layout, 2);

    SwrContext* raw_swr = nullptr;
    err = swr_alloc_set_opts2(
        &raw_swr,
        &ctx->ch_layout,
        ctx->sample_fmt,
        ctx->sample_rate,
        &in_layout,
        AV_SAMPLE_FMT_FLT,
        config.audio_sample_rate,
        0,
        nullptr
    );
    av_channel_layout_uninit(&in_layout);
    if (err < 0 || raw_swr == nullptr) {
        return Result<void>::failure(
            ErrorCode::InternalError,
            "swr_alloc_set_opts2 failed: " + media::ffmpegErrorToString(err)
        );
    }
    swr_ctx_.reset(raw_swr);

    err = swr_init(swr_ctx_.get());
    if (err < 0) {
        return Result<void>::failure(
            ErrorCode::InternalError,
            "swr_init failed: " + media::ffmpegErrorToString(err)
        );
    }

    audio_frame_ = media::makeAvFrame();
    if (!audio_frame_) {
        return Result<void>::failure(ErrorCode::InternalError, "Failed to allocate audio AVFrame");
    }
    audio_frame_->nb_samples = ctx->frame_size > 0 ? ctx->frame_size : 1024;
    audio_frame_->format = ctx->sample_fmt;
    audio_frame_->sample_rate = ctx->sample_rate;
    err = av_channel_layout_copy(&audio_frame_->ch_layout, &ctx->ch_layout);
    if (err < 0) {
        return Result<void>::failure(ErrorCode::InternalError, "av_channel_layout_copy failed");
    }
    err = av_frame_get_buffer(audio_frame_.get(), 0);
    if (err < 0) {
        return Result<void>::failure(
            ErrorCode::InternalError,
            "av_frame_get_buffer(audio) failed: " + media::ffmpegErrorToString(err)
        );
    }

    active_audio_encoder_ = audio_codec->name != nullptr ? audio_codec->name : "aac";
    audio_enc_ctx_ = std::move(ctx);
    return Result<void>::success();
}

Result<void> VideoEncoder::drainVideoPackets() {
    while (true) {
        const int r = avcodec_receive_packet(video_enc_ctx_.get(), packet_.get());
        if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) {
            return Result<void>::success();
        }
        if (r < 0) {
            return Result<void>::failure(
                ErrorCode::InternalError,
                "avcodec_receive_packet(video) failed: " + media::ffmpegErrorToString(r)
            );
        }
        av_packet_rescale_ts(packet_.get(), video_enc_ctx_->time_base, video_stream_->time_base);
        packet_->stream_index = video_stream_->index;
        const int w = av_interleaved_write_frame(format_ctx_.get(), packet_.get());
        av_packet_unref(packet_.get());
        if (w < 0) {
            return Result<void>::failure(
                ErrorCode::IoError,
                "av_interleaved_write_frame(video) failed: " + media::ffmpegErrorToString(w)
            );
        }
    }
}

Result<void> VideoEncoder::drainAudioPackets() {
    if (!audio_enc_ctx_ || audio_stream_ == nullptr) {
        return Result<void>::success();
    }
    while (true) {
        const int r = avcodec_receive_packet(audio_enc_ctx_.get(), packet_.get());
        if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) {
            return Result<void>::success();
        }
        if (r < 0) {
            return Result<void>::failure(
                ErrorCode::InternalError,
                "avcodec_receive_packet(audio) failed: " + media::ffmpegErrorToString(r)
            );
        }
        av_packet_rescale_ts(packet_.get(), audio_enc_ctx_->time_base, audio_stream_->time_base);
        packet_->stream_index = audio_stream_->index;
        const int w = av_interleaved_write_frame(format_ctx_.get(), packet_.get());
        av_packet_unref(packet_.get());
        if (w < 0) {
            return Result<void>::failure(
                ErrorCode::IoError,
                "av_interleaved_write_frame(audio) failed: " + media::ffmpegErrorToString(w)
            );
        }
    }
}

Result<void> VideoEncoder::pushVideoFrameRgba(
    const uint8_t* rgba,
    int stride_bytes,
    int64_t frame_index
) {
    if (!is_open_ || rgba == nullptr) {
        return Result<void>::failure(ErrorCode::InvalidArgument, "Encoder not open or null RGBA");
    }

    int err = av_frame_make_writable(video_frame_.get());
    if (err < 0) {
        return Result<void>::failure(
            ErrorCode::InternalError,
            "av_frame_make_writable(video) failed: " + media::ffmpegErrorToString(err)
        );
    }

    const uint8_t* src_slices[1] = { rgba };
    const int src_strides[1] = { stride_bytes > 0 ? stride_bytes : (config_.width * 4) };
    sws_scale(
        sws_ctx_.get(),
        src_slices,
        src_strides,
        0,
        config_.height,
        video_frame_->data,
        video_frame_->linesize
    );

    video_frame_->pts = frame_index >= 0 ? frame_index : next_video_pts_;
    next_video_pts_ = video_frame_->pts + 1;

    err = avcodec_send_frame(video_enc_ctx_.get(), video_frame_.get());
    if (err < 0) {
        return Result<void>::failure(
            ErrorCode::InternalError,
            "avcodec_send_frame(video) failed: " + media::ffmpegErrorToString(err)
        );
    }

    return drainVideoPackets();
}

Result<void> VideoEncoder::encodeAudioChunk(const float* stereo_interleaved, int frame_count) {
    if (!audio_enc_ctx_ || !swr_ctx_ || !audio_frame_) {
        return Result<void>::success();
    }

    int err = av_frame_make_writable(audio_frame_.get());
    if (err < 0) {
        return Result<void>::failure(
            ErrorCode::InternalError,
            "av_frame_make_writable(audio) failed: " + media::ffmpegErrorToString(err)
        );
    }

    const uint8_t* in_data[1] = { reinterpret_cast<const uint8_t*>(stereo_interleaved) };
    const int converted = swr_convert(
        swr_ctx_.get(),
        audio_frame_->data,
        frame_count,
        in_data,
        frame_count
    );
    if (converted < 0) {
        return Result<void>::failure(
            ErrorCode::InternalError,
            "swr_convert failed: " + media::ffmpegErrorToString(converted)
        );
    }

    audio_frame_->nb_samples = converted;
    audio_frame_->pts = next_audio_pts_;
    next_audio_pts_ += converted;

    err = avcodec_send_frame(audio_enc_ctx_.get(), audio_frame_.get());
    if (err < 0) {
        return Result<void>::failure(
            ErrorCode::InternalError,
            "avcodec_send_frame(audio) failed: " + media::ffmpegErrorToString(err)
        );
    }

    return drainAudioPackets();
}

Result<void> VideoEncoder::pushAudioSamples(const float* stereo_interleaved, size_t frame_count) {
    if (!is_open_ || !config_.include_audio || !audio_enc_ctx_) {
        return Result<void>::success();
    }
    if (stereo_interleaved == nullptr || frame_count == 0) {
        return Result<void>::success();
    }

    const size_t chunk_frames = static_cast<size_t>(
        audio_enc_ctx_->frame_size > 0 ? audio_enc_ctx_->frame_size : 1024
    );
    const size_t prev_size = audio_fifo_.size();
    audio_fifo_.resize(prev_size + frame_count * 2u);
    std::memcpy(
        audio_fifo_.data() + prev_size,
        stereo_interleaved,
        frame_count * 2u * sizeof(float)
    );

    size_t offset_frames = 0;
    const size_t total_frames = audio_fifo_.size() / 2u;
    while (total_frames - offset_frames >= chunk_frames) {
        const auto res = encodeAudioChunk(
            audio_fifo_.data() + offset_frames * 2u,
            static_cast<int>(chunk_frames)
        );
        if (!res) {
            return res;
        }
        offset_frames += chunk_frames;
    }

    if (offset_frames > 0) {
        const size_t remaining_samples = (total_frames - offset_frames) * 2u;
        if (remaining_samples > 0) {
            std::memmove(
                audio_fifo_.data(),
                audio_fifo_.data() + offset_frames * 2u,
                remaining_samples * sizeof(float)
            );
        }
        audio_fifo_.resize(remaining_samples);
    }

    return Result<void>::success();
}

Result<void> VideoEncoder::finalize() {
    if (!is_open_) {
        return Result<void>::failure(ErrorCode::InvalidArgument, "VideoEncoder is not open");
    }

    // Flush any remaining padded audio samples.
    if (config_.include_audio && audio_enc_ctx_) {
        if (!audio_fifo_.empty()) {
            const size_t chunk_frames = static_cast<size_t>(
                audio_enc_ctx_->frame_size > 0 ? audio_enc_ctx_->frame_size : 1024
            );
            audio_fifo_.resize(chunk_frames * 2u, 0.0f);
            const auto tail_res = encodeAudioChunk(
                audio_fifo_.data(),
                static_cast<int>(chunk_frames)
            );
            audio_fifo_.clear();
            if (!tail_res) {
                abort();
                return tail_res;
            }
        }
        (void)avcodec_send_frame(audio_enc_ctx_.get(), nullptr);
        const auto aud_flush = drainAudioPackets();
        if (!aud_flush) {
            abort();
            return aud_flush;
        }
    }

    // Flush video encoder.
    (void)avcodec_send_frame(video_enc_ctx_.get(), nullptr);
    const auto vid_flush = drainVideoPackets();
    if (!vid_flush) {
        abort();
        return vid_flush;
    }

    const int trailer_err = av_write_trailer(format_ctx_.get());
    if (trailer_err < 0) {
        abort();
        return Result<void>::failure(
            ErrorCode::IoError,
            "av_write_trailer failed: " + media::ffmpegErrorToString(trailer_err)
        );
    }

    // Release FFmpeg file handle before atomic rename.
    packet_.reset();
    video_frame_.reset();
    audio_frame_.reset();
    sws_ctx_.reset();
    swr_ctx_.reset();
    video_enc_ctx_.reset();
    audio_enc_ctx_.reset();
    format_ctx_.reset();
    video_stream_ = nullptr;
    audio_stream_ = nullptr;
    is_open_ = false;
    finalized_ = true;

    return PortablePaths::atomicMoveFile(tmp_path_, target_path_);
}

void VideoEncoder::abort() noexcept {
    const bool need_delete_tmp = is_open_ && !finalized_ && !tmp_path_.empty();

    packet_.reset();
    video_frame_.reset();
    audio_frame_.reset();
    sws_ctx_.reset();
    swr_ctx_.reset();
    video_enc_ctx_.reset();
    audio_enc_ctx_.reset();
    format_ctx_.reset();
    video_stream_ = nullptr;
    audio_stream_ = nullptr;
    audio_fifo_.clear();
    is_open_ = false;

    if (need_delete_tmp) {
        std::error_code ec;
        std::filesystem::remove(tmp_path_, ec);
    }
    tmp_path_.clear();
}

} // namespace replaylark::render
