#pragma once

#include "core/HardwareCapabilities.hpp"
#include "core/Types.hpp"
#include "media/FfmpegRaii.hpp"

#include <string>

namespace replaylark::media {

enum class DecoderBackend : int {
    Software = 0,
    D3D11VA = 1,
    DXVA2 = 2
};

inline const char* decoderBackendLabel(DecoderBackend backend) noexcept {
    switch (backend) {
        case DecoderBackend::D3D11VA: return "D3D11VA";
        case DecoderBackend::DXVA2: return "DXVA2";
        case DecoderBackend::Software: return "SW";
    }
    return "SW";
}

class HwAccelContext {
public:
    HwAccelContext() = default;
    ~HwAccelContext() = default;

    HwAccelContext(const HwAccelContext&) = delete;
    HwAccelContext& operator=(const HwAccelContext&) = delete;

    // Configures codec_ctx with tiered hardware acceleration:
    //   D3D11VA -> DXVA2 -> multi-threaded CPU software decode.
    // Respects HardwareCapabilities and user decoder_mode ("auto", "d3d11va", "dxva2", "sw").
    Result<void> configureCodecContext(
        const AVCodec* codec,
        AVCodecContext* codec_ctx,
        const HardwareCapabilities& hw_caps,
        const std::string& decoder_mode = "auto"
    );

    // Configures codec_ctx strictly for multi-threaded CPU software decode.
    void configureSoftwareOnly(
        AVCodecContext* codec_ctx,
        const HardwareCapabilities& hw_caps
    ) noexcept;

    // Transfers a hardware AVFrame to CPU NV12/YUV420P (or normalizes a CPU AVFrame
    // to NV12/YUV420P). Returns HardwareError if HW transfer fails so caller can
    // perform mid-stream software fallback.
    Result<AvFramePtr> transferToCpuYuv(const AVFrame* frame);

    DecoderBackend activeBackend() const noexcept { return active_backend_; }
    const char* activeBackendLabel() const noexcept {
        return decoderBackendLabel(active_backend_);
    }
    AVPixelFormat hwPixelFormat() const noexcept { return hw_pix_fmt_; }
    bool isHardwareActive() const noexcept {
        return active_backend_ != DecoderBackend::Software && hw_device_ctx_ != nullptr;
    }
    bool hwFormatRejected() const noexcept { return hw_format_rejected_; }

    void reset() noexcept;

private:
    bool tryInitHardwareType(
        const AVCodec* codec,
        AVCodecContext* codec_ctx,
        AVHWDeviceType device_type,
        DecoderBackend backend
    );

    Result<AvFramePtr> convertToYuv420p(const AVFrame* src);

    static AVPixelFormat selectHwPixelFormat(
        AVCodecContext* ctx,
        const AVPixelFormat* pix_fmts
    );

    AvBufferRefPtr hw_device_ctx_;
    DecoderBackend active_backend_ = DecoderBackend::Software;
    AVPixelFormat hw_pix_fmt_ = AV_PIX_FMT_NONE;
    bool hw_format_rejected_ = false;

    // Cached SwsContext for normalizing exotic pixel formats (e.g. P010, YUV422P) to YUV420P.
    SwsCtxPtr sws_ctx_;
    int sws_src_w_ = 0;
    int sws_src_h_ = 0;
    AVPixelFormat sws_src_fmt_ = AV_PIX_FMT_NONE;
};

} // namespace replaylark::media
