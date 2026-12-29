#include "media/HwAccelContext.hpp"

#include "core/Logger.hpp"

#include <algorithm>
#include <cctype>
#include <vector>

namespace replaylark::media {

namespace {

std::string toLowerAscii(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

bool isHardwarePixFmt(AVPixelFormat fmt) noexcept {
    const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(fmt);
    return (desc != nullptr) && ((desc->flags & AV_PIX_FMT_FLAG_HWACCEL) != 0);
}

} // namespace

void HwAccelContext::reset() noexcept {
    hw_device_ctx_.reset();
    sws_ctx_.reset();
    sws_src_w_ = 0;
    sws_src_h_ = 0;
    sws_src_fmt_ = AV_PIX_FMT_NONE;
    active_backend_ = DecoderBackend::Software;
    hw_pix_fmt_ = AV_PIX_FMT_NONE;
    hw_format_rejected_ = false;
}

void HwAccelContext::configureSoftwareOnly(
    AVCodecContext* codec_ctx,
    const HardwareCapabilities& hw_caps
) noexcept {
    reset();
    if (codec_ctx == nullptr) {
        return;
    }

    const uint32_t cores = std::max<uint32_t>(1u, hw_caps.cpu_physical_cores);
    codec_ctx->thread_count = static_cast<int>(std::min<uint32_t>(8u, cores));
    codec_ctx->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
    codec_ctx->opaque = nullptr;
    codec_ctx->get_format = avcodec_default_get_format;
    active_backend_ = DecoderBackend::Software;
}

bool HwAccelContext::tryInitHardwareType(
    const AVCodec* codec,
    AVCodecContext* codec_ctx,
    AVHWDeviceType device_type,
    DecoderBackend backend
) {
    if (codec == nullptr || codec_ctx == nullptr) {
        return false;
    }

    AVPixelFormat matched_fmt = AV_PIX_FMT_NONE;
    for (int i = 0;; ++i) {
        const AVCodecHWConfig* config = avcodec_get_hw_config(codec, i);
        if (config == nullptr) {
            break;
        }
        if ((config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) != 0 &&
            config->device_type == device_type) {
            matched_fmt = config->pix_fmt;
            break;
        }
    }

    if (matched_fmt == AV_PIX_FMT_NONE) {
        return false;
    }

    AVBufferRef* raw_device = nullptr;
    const int err = av_hwdevice_ctx_create(&raw_device, device_type, nullptr, nullptr, 0);
    if (err < 0 || raw_device == nullptr) {
        Logger::info(
            "HwAccelContext: {} init unavailable ({}), trying next backend",
            decoderBackendLabel(backend),
            ffmpegErrorToString(err)
        );
        return false;
    }

    hw_device_ctx_.reset(raw_device);
    hw_pix_fmt_ = matched_fmt;
    active_backend_ = backend;
    hw_format_rejected_ = false;

    codec_ctx->hw_device_ctx = av_buffer_ref(hw_device_ctx_.get());
    codec_ctx->opaque = this;
    codec_ctx->get_format = &HwAccelContext::selectHwPixelFormat;
    codec_ctx->thread_count = 1; // HW decode uses single-threaded submission to avoid driver stalls.

    Logger::info("HwAccelContext: initialized {} hardware decoder", decoderBackendLabel(backend));
    return true;
}

Result<void> HwAccelContext::configureCodecContext(
    const AVCodec* codec,
    AVCodecContext* codec_ctx,
    const HardwareCapabilities& hw_caps,
    const std::string& decoder_mode
) {
    if (codec == nullptr || codec_ctx == nullptr) {
        return Result<void>::failure(
            ErrorCode::InvalidArgument,
            "Null codec or codec context in HwAccelContext::configureCodecContext"
        );
    }

    reset();
    const std::string mode = toLowerAscii(decoder_mode);

    // Explicit software mode or pure software/Tier 0 render driver.
    if (mode == "sw" || mode == "software" ||
        (mode == "auto" && hw_caps.tier == HardwareTier::Tier0_LegacyCpu &&
         hw_caps.selected_gpu.is_software)) {
        configureSoftwareOnly(codec_ctx, hw_caps);
        return Result<void>::success();
    }

    struct Candidate {
        AVHWDeviceType type;
        DecoderBackend backend;
    };

    std::vector<Candidate> candidates;
    if (mode == "dxva2") {
        candidates.push_back({AV_HWDEVICE_TYPE_DXVA2, DecoderBackend::DXVA2});
    } else {
        // Default ("auto" or "d3d11va"): D3D11VA first, then DXVA2.
        candidates.push_back({AV_HWDEVICE_TYPE_D3D11VA, DecoderBackend::D3D11VA});
        candidates.push_back({AV_HWDEVICE_TYPE_DXVA2, DecoderBackend::DXVA2});
    }

    for (const auto& c : candidates) {
        if (tryInitHardwareType(codec, codec_ctx, c.type, c.backend)) {
            return Result<void>::success();
        }
    }

    // Graceful fallback to multi-threaded CPU software decode.
    Logger::info("HwAccelContext: falling back to multi-threaded SW decoder");
    configureSoftwareOnly(codec_ctx, hw_caps);
    return Result<void>::success();
}

AVPixelFormat HwAccelContext::selectHwPixelFormat(
    AVCodecContext* ctx,
    const AVPixelFormat* pix_fmts
) {
    auto* self = static_cast<HwAccelContext*>(ctx->opaque);
    if (self != nullptr && self->hw_pix_fmt_ != AV_PIX_FMT_NONE) {
        for (const AVPixelFormat* p = pix_fmts; *p != AV_PIX_FMT_NONE; ++p) {
            if (*p == self->hw_pix_fmt_) {
                return *p;
            }
        }
        // Hardware pixel format was not offered (e.g. unsupported codec profile like 10-bit HEVC).
        self->hw_format_rejected_ = true;
    }

    // Fall back to a software pixel format if available.
    for (const AVPixelFormat* p = pix_fmts; *p != AV_PIX_FMT_NONE; ++p) {
        if (*p == AV_PIX_FMT_YUV420P || *p == AV_PIX_FMT_NV12) {
            return *p;
        }
    }
    for (const AVPixelFormat* p = pix_fmts; *p != AV_PIX_FMT_NONE; ++p) {
        if (!isHardwarePixFmt(*p)) {
            return *p;
        }
    }
    return pix_fmts[0];
}

Result<AvFramePtr> HwAccelContext::convertToYuv420p(const AVFrame* src) {
    if (src == nullptr || src->width <= 0 || src->height <= 0) {
        return Result<AvFramePtr>::failure(
            ErrorCode::InvalidArgument,
            "Invalid source frame for pixel format conversion"
        );
    }

    const auto src_fmt = static_cast<AVPixelFormat>(src->format);
    if (!sws_ctx_ || sws_src_w_ != src->width || sws_src_h_ != src->height ||
        sws_src_fmt_ != src_fmt) {
        SwsContext* raw_sws = sws_getContext(
            src->width,
            src->height,
            src_fmt,
            src->width,
            src->height,
            AV_PIX_FMT_YUV420P,
            SWS_BILINEAR,
            nullptr,
            nullptr,
            nullptr
        );
        if (raw_sws == nullptr) {
            return Result<AvFramePtr>::failure(
                ErrorCode::InternalError,
                "sws_getContext failed while normalizing frame to YUV420P"
            );
        }
        sws_ctx_.reset(raw_sws);
        sws_src_w_ = src->width;
        sws_src_h_ = src->height;
        sws_src_fmt_ = src_fmt;
    }

    AvFramePtr dst = makeAvFrame();
    if (!dst) {
        return Result<AvFramePtr>::failure(
            ErrorCode::InternalError,
            "Failed to allocate YUV420P destination AVFrame"
        );
    }

    dst->format = AV_PIX_FMT_YUV420P;
    dst->width = src->width;
    dst->height = src->height;

    const int buf_err = av_frame_get_buffer(dst.get(), 32);
    if (buf_err < 0) {
        return Result<AvFramePtr>::failure(
            ErrorCode::InternalError,
            "av_frame_get_buffer failed: " + ffmpegErrorToString(buf_err)
        );
    }

    sws_scale(
        sws_ctx_.get(),
        src->data,
        src->linesize,
        0,
        src->height,
        dst->data,
        dst->linesize
    );

    (void)av_frame_copy_props(dst.get(), src);
    return Result<AvFramePtr>::success(std::move(dst));
}

Result<AvFramePtr> HwAccelContext::transferToCpuYuv(const AVFrame* frame) {
    if (frame == nullptr) {
        return Result<AvFramePtr>::failure(
            ErrorCode::InvalidArgument,
            "Null AVFrame passed to transferToCpuYuv"
        );
    }

    const auto fmt = static_cast<AVPixelFormat>(frame->format);
    if (isHardwarePixFmt(fmt)) {
        AvFramePtr sw_frame = makeAvFrame();
        if (!sw_frame) {
            return Result<AvFramePtr>::failure(
                ErrorCode::InternalError,
                "Failed to allocate CPU transfer AVFrame"
            );
        }

        const int xfer_err = av_hwframe_transfer_data(sw_frame.get(), frame, 0);
        if (xfer_err < 0) {
            return Result<AvFramePtr>::failure(
                ErrorCode::HardwareError,
                "av_hwframe_transfer_data failed: " + ffmpegErrorToString(xfer_err)
            );
        }

        (void)av_frame_copy_props(sw_frame.get(), frame);

        if (sw_frame->format == AV_PIX_FMT_NV12 || sw_frame->format == AV_PIX_FMT_YUV420P) {
            return Result<AvFramePtr>::success(std::move(sw_frame));
        }
        return convertToYuv420p(sw_frame.get());
    }

    // Already on CPU.
    if (fmt == AV_PIX_FMT_NV12 || fmt == AV_PIX_FMT_YUV420P) {
        AvFramePtr out = makeAvFrame();
        if (!out) {
            return Result<AvFramePtr>::failure(
                ErrorCode::InternalError,
                "Failed to allocate ref-counted AVFrame"
            );
        }
        const int ref_err = av_frame_ref(out.get(), frame);
        if (ref_err < 0) {
            return Result<AvFramePtr>::failure(
                ErrorCode::InternalError,
                "av_frame_ref failed: " + ffmpegErrorToString(ref_err)
            );
        }
        return Result<AvFramePtr>::success(std::move(out));
    }

    return convertToYuv420p(frame);
}

} // namespace replaylark::media
