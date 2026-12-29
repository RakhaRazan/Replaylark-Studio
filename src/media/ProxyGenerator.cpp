#include "media/ProxyGenerator.hpp"

#include "core/Logger.hpp"
#include "core/PortablePaths.hpp"
#include "media/FfmpegRaii.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>

namespace replaylark::media {

namespace {

std::string toLowerAscii(std::string s) {
    for (char& ch : s) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return s;
}

std::vector<std::string> buildEncoderCandidateList(const std::string& preference) {
    const std::string pref = toLowerAscii(preference);
    // Strictly LGPL encoders ONLY: h264_nvenc -> h264_amf -> h264_qsv -> libopenh264.
    if (pref == "nvenc" || pref == "h264_nvenc") {
        return {"h264_nvenc", "libopenh264"};
    }
    if (pref == "amf" || pref == "h264_amf") {
        return {"h264_amf", "libopenh264"};
    }
    if (pref == "qsv" || pref == "h264_qsv") {
        return {"h264_qsv", "libopenh264"};
    }
    if (pref == "openh264" || pref == "libopenh264" || pref == "sw" || pref == "cpu") {
        return {"libopenh264"};
    }
    return {"h264_nvenc", "h264_amf", "h264_qsv", "libopenh264"};
}

AVPixelFormat chooseEncoderPixelFormat(const AVCodecContext* ctx, const AVCodec* encoder) noexcept {
    const void* raw_fmts = nullptr;
    int num_fmts = 0;
    if (encoder != nullptr &&
        avcodec_get_supported_config(
            ctx, encoder, AV_CODEC_CONFIG_PIX_FORMAT, 0, &raw_fmts, &num_fmts
        ) >= 0 &&
        raw_fmts != nullptr && num_fmts > 0) {
        const auto* fmts = static_cast<const AVPixelFormat*>(raw_fmts);
        bool has_yuv420p = false;
        bool has_nv12 = false;
        for (int i = 0; i < num_fmts && fmts[i] != AV_PIX_FMT_NONE; ++i) {
            if (fmts[i] == AV_PIX_FMT_YUV420P) has_yuv420p = true;
            if (fmts[i] == AV_PIX_FMT_NV12) has_nv12 = true;
        }
        if (has_yuv420p) return AV_PIX_FMT_YUV420P;
        if (has_nv12) return AV_PIX_FMT_NV12;
        if (fmts[0] != AV_PIX_FMT_NONE) return fmts[0];
    }
    return AV_PIX_FMT_YUV420P;
}

int makeEvenAtLeast(int value, int minimum) noexcept {
    int v = std::max(minimum, value);
    if ((v & 1) != 0) {
        v += 1;
    }
    return v;
}

} // namespace

ProxyGenerator::~ProxyGenerator() {
    cancel();
}

bool ProxyGenerator::shouldAutoProxy(
    const MediaInfo& info,
    const HardwareCapabilities& hw,
    const std::string& policy
) noexcept {
    const std::string pol = toLowerAscii(policy);
    if (pol == "never" || pol == "off" || pol == "disabled") {
        return false;
    }
    if (pol == "always") {
        return true;
    }

    // Default policy ("gt_1080p_or_hevc"):
    // Trigger on >1080p, 1080p60+, HEVC/AV1/VP9, or Tier 0 CPU-only systems on >=1080p.
    const std::string codec = toLowerAscii(info.video_codec);
    const bool heavy_codec =
        (codec == "hevc" || codec == "h265" || codec == "av1" || codec == "vp9");
    if (heavy_codec && info.height > 720) {
        return true;
    }
    if (info.width > 1920 || info.height > 1080) {
        return true;
    }
    if (info.height >= 1080 && info.fps() >= 55.0) {
        return true;
    }
    if (hw.tier == HardwareTier::Tier0_LegacyCpu && info.height >= 1080) {
        return true;
    }
    return false;
}

std::filesystem::path ProxyGenerator::resolveProxyPath(
    const std::filesystem::path& cache_root,
    const std::filesystem::path& source_path
) {
    const std::string hash = PortablePaths::computeFastFileHashHex(source_path);
    return cache_root / L"proxies" / PortablePaths::utf8ToWide(hash + "_720p.mp4");
}

void ProxyGenerator::updateStatus(
    ProxyStatus st,
    float prog,
    const std::string& enc,
    const std::filesystem::path& path,
    const std::string& err
) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        progress_.status = st;
        progress_.progress = std::clamp(prog, 0.0f, 1.0f);
        if (!enc.empty()) {
            progress_.encoder_name = enc;
        }
        if (!path.empty()) {
            progress_.proxy_path = path;
        }
        progress_.error_message = err;
    }
    if (st == ProxyStatus::Ready || st == ProxyStatus::Failed || st == ProxyStatus::None) {
        done_cv_.notify_all();
    }
}

ProxyProgress ProxyGenerator::status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return progress_;
}

void ProxyGenerator::cancel() {
    if (worker_.joinable()) {
        worker_.request_stop();
        worker_.join();
    }
}

void ProxyGenerator::reset() {
    cancel();
    std::lock_guard<std::mutex> lock(mutex_);
    progress_ = ProxyProgress{};
    done_cv_.notify_all();
}

bool ProxyGenerator::waitForCompletion(int timeout_ms) {
    std::unique_lock<std::mutex> lock(mutex_);
    return done_cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&]() {
        return progress_.status == ProxyStatus::Ready ||
               progress_.status == ProxyStatus::Failed ||
               progress_.status == ProxyStatus::None;
    });
}

Result<void> ProxyGenerator::startProxyBuild(
    const std::filesystem::path& source_path,
    const std::filesystem::path& cache_root,
    const HardwareCapabilities& hw,
    const std::string& encoder_preference,
    double max_cache_gb,
    ProjectDatabase* optional_db,
    const std::string& media_id
) {
    cancel();

    auto probe_res = MediaProbe::probe(source_path);
    if (!probe_res.ok()) {
        updateStatus(ProxyStatus::Failed, 0.0f, {}, {}, probe_res.error().message);
        return Result<void>::failure(probe_res.error().code, probe_res.error().message);
    }

    const std::filesystem::path proxies_dir = cache_root / L"proxies";
    std::error_code ec;
    std::filesystem::create_directories(proxies_dir, ec);

    const std::filesystem::path proxy_path = resolveProxyPath(cache_root, source_path);

    // Reuse existing valid cached proxy immediately!
    if (std::filesystem::exists(proxy_path, ec) && !ec &&
        std::filesystem::file_size(proxy_path, ec) > 0 && !ec) {
        if (MediaProbe::probe(proxy_path).ok()) {
            updateStatus(ProxyStatus::Ready, 1.0f, "cached", proxy_path, {});
            Logger::info("ProxyGenerator: reusing cached 720p proxy '{}'",
                         PortablePaths::wideToUtf8(proxy_path.filename().wstring()));
            return Result<void>::success();
        }
    }

    // Estimate proxy size (~3.5 Mbps = ~440 KB/sec, minimum 4 MB) and verify 1.5x free disk space.
    const double dur_sec = std::max(1.0, static_cast<double>(probe_res.value().duration_ms) / 1000.0);
    const uint64_t estimated_bytes = std::max<uint64_t>(
        4ull * 1024ull * 1024ull,
        static_cast<uint64_t>(dur_sec * 460000.0)
    );
    auto disk_res = PortablePaths::checkFreeDiskBytes(proxies_dir, estimated_bytes);
    if (!disk_res.ok() || !disk_res.value()) {
        const std::string msg = "Insufficient disk space for 720p proxy generation";
        updateStatus(ProxyStatus::Failed, 0.0f, {}, {}, msg);
        return Result<void>::failure(ErrorCode::OutOfDiskSpace, msg);
    }

    // Prune LRU cache budget before writing new proxy.
    const uint64_t max_bytes = static_cast<uint64_t>(
        std::clamp(max_cache_gb, 1.0, 256.0) * 1024.0 * 1024.0 * 1024.0
    );
    (void)PortablePaths::pruneCacheLru(cache_root, max_bytes, proxy_path);

    updateStatus(ProxyStatus::Queued, 0.0f, {}, proxy_path, {});

    worker_ = std::jthread([this,
                            source_path,
                            proxy_path,
                            cache_root,
                            hw,
                            encoder_preference,
                            max_cache_gb,
                            optional_db,
                            media_id](std::stop_token st) {
        runBuildWorker(
            std::move(st),
            source_path,
            proxy_path,
            cache_root,
            hw,
            encoder_preference,
            max_cache_gb,
            optional_db,
            media_id
        );
    });

    return Result<void>::success();
}

void ProxyGenerator::runBuildWorker(
    std::stop_token stop_token,
    std::filesystem::path source_path,
    std::filesystem::path proxy_path,
    std::filesystem::path cache_root,
    HardwareCapabilities hw,
    std::string encoder_preference,
    double max_cache_gb,
    ProjectDatabase* optional_db,
    std::string media_id
) {
    ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);

    std::filesystem::path tmp_path = proxy_path;
    tmp_path += L".tmp." + std::to_wstring(::GetCurrentProcessId());
    auto cleanupTmp = [&]() {
        std::error_code ec;
        std::filesystem::remove(tmp_path, ec);
    };

    auto in_fmt_res = openInputFormat(source_path);
    if (!in_fmt_res.ok()) {
        updateStatus(ProxyStatus::Failed, 0.0f, {}, proxy_path, in_fmt_res.error().message);
        return;
    }
    AvFormatPtr in_fmt = std::move(in_fmt_res.value());

    const int video_idx = av_find_best_stream(in_fmt.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (video_idx < 0 || in_fmt->streams[video_idx] == nullptr) {
        updateStatus(ProxyStatus::Failed, 0.0f, {}, proxy_path, "No video stream in source");
        return;
    }

    const AVStream* in_stream = in_fmt->streams[video_idx];
    const AVCodec* decoder = avcodec_find_decoder(in_stream->codecpar->codec_id);
    if (decoder == nullptr) {
        updateStatus(ProxyStatus::Failed, 0.0f, {}, proxy_path, "No decoder for source video");
        return;
    }

    AvCodecCtxPtr dec_ctx(avcodec_alloc_context3(decoder));
    if (!dec_ctx || avcodec_parameters_to_context(dec_ctx.get(), in_stream->codecpar) < 0) {
        updateStatus(ProxyStatus::Failed, 0.0f, {}, proxy_path, "Failed to init proxy decoder");
        return;
    }
    dec_ctx->thread_count = static_cast<int>(std::min<uint32_t>(4u, std::max<uint32_t>(1u, hw.cpu_physical_cores)));
    dec_ctx->pkt_timebase = in_stream->time_base;
    if (avcodec_open2(dec_ctx.get(), decoder, nullptr) < 0) {
        updateStatus(ProxyStatus::Failed, 0.0f, {}, proxy_path, "avcodec_open2 failed for proxy decoder");
        return;
    }

    const int src_w = dec_ctx->width;
    const int src_h = dec_ctx->height;
    int dst_h = std::min(720, src_h);
    int dst_w = static_cast<int>(std::lround(static_cast<double>(src_w) * static_cast<double>(dst_h) / std::max(1, src_h)));
    dst_w = makeEvenAtLeast(dst_w, 64);
    dst_h = makeEvenAtLeast(dst_h, 64);

    // Compute source FPS safely.
    double src_fps = 30.0;
    if (in_stream->avg_frame_rate.num > 0 && in_stream->avg_frame_rate.den > 0) {
        src_fps = av_q2d(in_stream->avg_frame_rate);
    } else if (in_stream->r_frame_rate.num > 0 && in_stream->r_frame_rate.den > 0) {
        src_fps = av_q2d(in_stream->r_frame_rate);
    }
    src_fps = std::clamp(src_fps, 1.0, 120.0);
    const int64_t default_frame_dur_ms = std::max<int64_t>(1, static_cast<int64_t>(std::lround(1000.0 / src_fps)));

    const TimecodeMs total_duration_ms = (in_fmt->duration != AV_NOPTS_VALUE && in_fmt->duration > 0)
        ? (in_fmt->duration / (AV_TIME_BASE / 1000))
        : 0;

    // Allocate output MP4 context (explicit "mp4" format because tmp_path ends in .tmp.<pid>).
    const std::string utf8_tmp = pathToFfmpegUtf8(tmp_path);
    AVFormatContext* raw_out = nullptr;
    if (avformat_alloc_output_context2(&raw_out, nullptr, "mp4", utf8_tmp.c_str()) < 0 || raw_out == nullptr) {
        updateStatus(ProxyStatus::Failed, 0.0f, {}, proxy_path, "avformat_alloc_output_context2 failed");
        return;
    }
    AvOutputFormatPtr out_fmt(raw_out);

    // Probe strictly LGPL H.264 encoders: h264_nvenc -> h264_amf -> h264_qsv -> libopenh264.
    const auto candidates = buildEncoderCandidateList(encoder_preference);
    AvCodecCtxPtr enc_ctx;
    std::string chosen_encoder;
    AVPixelFormat enc_pix_fmt = AV_PIX_FMT_YUV420P;

    for (const auto& name : candidates) {
        const AVCodec* enc = avcodec_find_encoder_by_name(name.c_str());
        if (enc == nullptr) {
            continue;
        }
        AvCodecCtxPtr trial(avcodec_alloc_context3(enc));
        if (!trial) {
            continue;
        }
        enc_pix_fmt = chooseEncoderPixelFormat(trial.get(), enc);
        trial->width = dst_w;
        trial->height = dst_h;
        trial->pix_fmt = enc_pix_fmt;
        trial->time_base = AVRational{1, 1000};
        trial->framerate = AVRational{static_cast<int>(std::lround(src_fps)), 1};
        trial->bit_rate = 3500000;
        trial->gop_size = 15;       // Short-GOP for instant backward stepping
        trial->max_b_frames = 0;    // Zero B-frames for low-latency scrubbing
        trial->colorspace = AVCOL_SPC_BT709;
        if ((out_fmt->oformat->flags & AVFMT_GLOBALHEADER) != 0) {
            trial->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        }

        const int open_err = avcodec_open2(trial.get(), enc, nullptr);
        if (open_err >= 0) {
            enc_ctx = std::move(trial);
            chosen_encoder = name;
            break;
        }
        Logger::info("ProxyGenerator: encoder '{}' unavailable ({}), trying next",
                     name, ffmpegErrorToString(open_err));
    }

    if (!enc_ctx) {
        updateStatus(ProxyStatus::Failed, 0.0f, {}, proxy_path,
                     "No LGPL H.264 encoder (nvenc/amf/qsv/openh264) could be opened");
        return;
    }

    Logger::info("ProxyGenerator: building {}x{} 720p Short-GOP proxy via {}",
                 dst_w, dst_h, chosen_encoder);
    updateStatus(ProxyStatus::Building, 0.01f, chosen_encoder, proxy_path, {});

    AVStream* out_stream = avformat_new_stream(out_fmt.get(), nullptr);
    if (out_stream == nullptr ||
        avcodec_parameters_from_context(out_stream->codecpar, enc_ctx.get()) < 0) {
        cleanupTmp();
        updateStatus(ProxyStatus::Failed, 0.0f, chosen_encoder, proxy_path, "Failed to init output stream");
        return;
    }
    out_stream->time_base = enc_ctx->time_base;

    if ((out_fmt->oformat->flags & AVFMT_NOFILE) == 0) {
        if (avio_open(&out_fmt->pb, utf8_tmp.c_str(), AVIO_FLAG_WRITE) < 0) {
            cleanupTmp();
            updateStatus(ProxyStatus::Failed, 0.0f, chosen_encoder, proxy_path, "avio_open failed");
            return;
        }
    }

    if (avformat_write_header(out_fmt.get(), nullptr) < 0) {
        out_fmt.reset();
        cleanupTmp();
        updateStatus(ProxyStatus::Failed, 0.0f, chosen_encoder, proxy_path, "avformat_write_header failed");
        return;
    }

    AvPacketPtr in_pkt = makeAvPacket();
    AvPacketPtr out_pkt = makeAvPacket();
    AvFramePtr dec_frame = makeAvFrame();
    AvFramePtr scaled_frame = makeAvFrame();
    if (!in_pkt || !out_pkt || !dec_frame || !scaled_frame) {
        out_fmt.reset();
        cleanupTmp();
        updateStatus(ProxyStatus::Failed, 0.0f, chosen_encoder, proxy_path, "Frame/packet allocation failed");
        return;
    }

    scaled_frame->format = enc_pix_fmt;
    scaled_frame->width = dst_w;
    scaled_frame->height = dst_h;
    if (av_frame_get_buffer(scaled_frame.get(), 32) < 0) {
        out_fmt.reset();
        cleanupTmp();
        updateStatus(ProxyStatus::Failed, 0.0f, chosen_encoder, proxy_path, "av_frame_get_buffer failed");
        return;
    }

    SwsCtxPtr sws_ctx;
    AVPixelFormat sws_src_fmt = AV_PIX_FMT_NONE;
    int sws_src_w = 0;
    int sws_src_h = 0;

    int64_t base_pts = AV_NOPTS_VALUE;
    int64_t last_out_pts_ms = -1;
    bool write_error = false;

    auto drainEncoder = [&]() {
        while (true) {
            const int r = avcodec_receive_packet(enc_ctx.get(), out_pkt.get());
            if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) {
                break;
            }
            if (r < 0) {
                write_error = true;
                break;
            }
            if (out_pkt->duration <= 0) {
                out_pkt->duration = default_frame_dur_ms;
            }
            av_packet_rescale_ts(out_pkt.get(), enc_ctx->time_base, out_stream->time_base);
            out_pkt->stream_index = out_stream->index;
            if (av_interleaved_write_frame(out_fmt.get(), out_pkt.get()) < 0) {
                write_error = true;
            }
            av_packet_unref(out_pkt.get());
            if (write_error) {
                break;
            }
        }
    };

    auto processDecodedFrame = [&]() {
        const auto cur_fmt = static_cast<AVPixelFormat>(dec_frame->format);
        if (!sws_ctx || sws_src_fmt != cur_fmt || sws_src_w != dec_frame->width || sws_src_h != dec_frame->height) {
            SwsContext* raw_sws = sws_getContext(
                dec_frame->width,
                dec_frame->height,
                cur_fmt,
                dst_w,
                dst_h,
                enc_pix_fmt,
                SWS_BILINEAR,
                nullptr,
                nullptr,
                nullptr
            );
            if (raw_sws == nullptr) {
                write_error = true;
                return;
            }
            sws_ctx.reset(raw_sws);
            sws_src_fmt = cur_fmt;
            sws_src_w = dec_frame->width;
            sws_src_h = dec_frame->height;
        }

        if (av_frame_make_writable(scaled_frame.get()) < 0) {
            write_error = true;
            return;
        }

        sws_scale(
            sws_ctx.get(),
            dec_frame->data,
            dec_frame->linesize,
            0,
            dec_frame->height,
            scaled_frame->data,
            scaled_frame->linesize
        );

        int64_t raw_pts = (dec_frame->best_effort_timestamp != AV_NOPTS_VALUE)
            ? dec_frame->best_effort_timestamp
            : dec_frame->pts;
        if (raw_pts == AV_NOPTS_VALUE) {
            raw_pts = (last_out_pts_ms < 0) ? 0 : (last_out_pts_ms + default_frame_dur_ms);
        }
        if (base_pts == AV_NOPTS_VALUE) {
            base_pts = raw_pts;
        }

        int64_t out_pts_ms = ptsToTimeMs(raw_pts - base_pts, in_stream->time_base);
        if (out_pts_ms <= last_out_pts_ms) {
            out_pts_ms = last_out_pts_ms + 1;
        }
        last_out_pts_ms = out_pts_ms;

        scaled_frame->pts = out_pts_ms;
        scaled_frame->duration = default_frame_dur_ms;

        if (avcodec_send_frame(enc_ctx.get(), scaled_frame.get()) < 0) {
            write_error = true;
            return;
        }
        drainEncoder();

        if (total_duration_ms > 0) {
            const float prog = std::clamp(
                static_cast<float>(out_pts_ms) / static_cast<float>(total_duration_ms),
                0.01f,
                0.98f
            );
            updateStatus(ProxyStatus::Building, prog, chosen_encoder, proxy_path, {});
        }
    };

    bool cancelled = false;
    while (!stop_token.stop_requested() && !write_error) {
        const int read_err = av_read_frame(in_fmt.get(), in_pkt.get());
        if (read_err == AVERROR_EOF) {
            break;
        }
        if (read_err < 0) {
            break;
        }
        if (in_pkt->stream_index != video_idx) {
            av_packet_unref(in_pkt.get());
            continue;
        }

        const int send_err = avcodec_send_packet(dec_ctx.get(), in_pkt.get());
        av_packet_unref(in_pkt.get());
        if (send_err < 0 && send_err != AVERROR(EAGAIN)) {
            continue;
        }

        while (!stop_token.stop_requested() && !write_error) {
            const int r = avcodec_receive_frame(dec_ctx.get(), dec_frame.get());
            if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) {
                break;
            }
            if (r < 0) {
                break;
            }
            processDecodedFrame();
            av_frame_unref(dec_frame.get());
        }
    }

    if (stop_token.stop_requested()) {
        cancelled = true;
    }

    if (!cancelled && !write_error) {
        // Flush decoder and encoder tails.
        (void)avcodec_send_packet(dec_ctx.get(), nullptr);
        while (!stop_token.stop_requested() && !write_error) {
            const int r = avcodec_receive_frame(dec_ctx.get(), dec_frame.get());
            if (r < 0) {
                break;
            }
            processDecodedFrame();
            av_frame_unref(dec_frame.get());
        }
        if (!stop_token.stop_requested() && !write_error) {
            (void)avcodec_send_frame(enc_ctx.get(), nullptr);
            drainEncoder();
            if (av_write_trailer(out_fmt.get()) < 0) {
                write_error = true;
            }
        } else {
            cancelled = true;
        }
    }

    // Close output file handle before atomic rename or cleanup.
    out_fmt.reset();

    if (cancelled) {
        cleanupTmp();
        updateStatus(ProxyStatus::None, 0.0f, chosen_encoder, {}, {});
        return;
    }

    if (write_error) {
        cleanupTmp();
        updateStatus(ProxyStatus::Failed, 0.0f, chosen_encoder, proxy_path, "Proxy transcode failed");
        return;
    }

    auto move_res = PortablePaths::atomicMoveFile(tmp_path, proxy_path);
    if (!move_res.ok()) {
        cleanupTmp();
        updateStatus(ProxyStatus::Failed, 0.0f, chosen_encoder, proxy_path, move_res.error().message);
        return;
    }

    // Enforce cache budget after adding new proxy (never deleting this active proxy).
    const uint64_t max_bytes = static_cast<uint64_t>(
        std::clamp(max_cache_gb, 1.0, 256.0) * 1024.0 * 1024.0 * 1024.0
    );
    (void)PortablePaths::pruneCacheLru(cache_root, max_bytes, proxy_path);

    // Optionally record proxy path in ProjectDatabase.
    if (optional_db != nullptr && optional_db->isOpen() && !media_id.empty()) {
        auto asset_res = optional_db->loadMediaAsset(media_id);
        if (asset_res.ok() && asset_res.value().has_value()) {
            MediaAssetRow updated = *asset_res.value();
            updated.proxy_relative_path = PortablePaths::wideToUtf8(proxy_path.wstring());
            (void)optional_db->insertMediaAsset(updated);
        }
    }

    updateStatus(ProxyStatus::Ready, 1.0f, chosen_encoder, proxy_path, {});
    Logger::info("ProxyGenerator: 720p proxy ready via {} -> '{}'",
                 chosen_encoder,
                 PortablePaths::wideToUtf8(proxy_path.filename().wstring()));
}

} // namespace replaylark::media
