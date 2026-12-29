#pragma once

#include "core/PortablePaths.hpp"
#include "core/Types.hpp"

#include <filesystem>
#include <memory>
#include <string>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/buffer.h>
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libavutil/mathematics.h>
#include <libavutil/pixdesc.h>
#include <libavutil/pixfmt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

namespace replaylark::media {

// ---------------------------------------------------------------------------
// Strict RAII unique_ptr Deleters (Audit Gate A1)
// ---------------------------------------------------------------------------

struct AvFormatInputDeleter {
    void operator()(AVFormatContext* ctx) const noexcept {
        if (ctx != nullptr) {
            avformat_close_input(&ctx);
        }
    }
};

struct AvFormatOutputDeleter {
    void operator()(AVFormatContext* ctx) const noexcept {
        if (ctx != nullptr) {
            if (ctx->pb != nullptr &&
                (ctx->oformat == nullptr || (ctx->oformat->flags & AVFMT_NOFILE) == 0)) {
                avio_closep(&ctx->pb);
            }
            avformat_free_context(ctx);
        }
    }
};

struct AvCodecCtxDeleter {
    void operator()(AVCodecContext* ctx) const noexcept {
        if (ctx != nullptr) {
            avcodec_free_context(&ctx);
        }
    }
};

struct AvFrameDeleter {
    void operator()(AVFrame* frame) const noexcept {
        if (frame != nullptr) {
            av_frame_free(&frame);
        }
    }
};

struct AvPacketDeleter {
    void operator()(AVPacket* pkt) const noexcept {
        if (pkt != nullptr) {
            av_packet_free(&pkt);
        }
    }
};

struct AvBufferRefDeleter {
    void operator()(AVBufferRef* ref) const noexcept {
        if (ref != nullptr) {
            av_buffer_unref(&ref);
        }
    }
};

struct SwsCtxDeleter {
    void operator()(SwsContext* ctx) const noexcept {
        if (ctx != nullptr) {
            sws_freeContext(ctx);
        }
    }
};

struct SwrCtxDeleter {
    void operator()(SwrContext* ctx) const noexcept {
        if (ctx != nullptr) {
            swr_free(&ctx);
        }
    }
};

using AvFormatPtr = std::unique_ptr<AVFormatContext, AvFormatInputDeleter>;
using AvOutputFormatPtr = std::unique_ptr<AVFormatContext, AvFormatOutputDeleter>;
using AvCodecCtxPtr = std::unique_ptr<AVCodecContext, AvCodecCtxDeleter>;
using AvFramePtr = std::unique_ptr<AVFrame, AvFrameDeleter>;
using AvPacketPtr = std::unique_ptr<AVPacket, AvPacketDeleter>;
using AvBufferRefPtr = std::unique_ptr<AVBufferRef, AvBufferRefDeleter>;
using SwsCtxPtr = std::unique_ptr<SwsContext, SwsCtxDeleter>;
using SwrCtxPtr = std::unique_ptr<SwrContext, SwrCtxDeleter>;

// ---------------------------------------------------------------------------
// Allocation & Conversion Helpers
// ---------------------------------------------------------------------------

inline AvFramePtr makeAvFrame() noexcept {
    return AvFramePtr(av_frame_alloc());
}

inline AvPacketPtr makeAvPacket() noexcept {
    return AvPacketPtr(av_packet_alloc());
}

inline std::string ffmpegErrorToString(int errnum) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(errnum, buf, sizeof(buf));
    return std::string(buf);
}

// Converts a filesystem path to UTF-8 suitable for FFmpeg on Windows.
// FFmpeg internally converts UTF-8 paths to UTF-16 CreateFileW on Windows.
inline std::string pathToFfmpegUtf8(const std::filesystem::path& path) {
    const std::wstring wide = path.wstring();
    if (wide.empty()) {
        return {};
    }
    if (wide.size() >= 240) {
        return PortablePaths::wideToUtf8(PortablePaths::toWin32LongPath(path));
    }
    return PortablePaths::wideToUtf8(wide);
}

inline TimecodeMs ptsToTimeMs(int64_t pts, AVRational time_base) noexcept {
    if (pts == AV_NOPTS_VALUE || time_base.den <= 0 || time_base.num <= 0) {
        return 0;
    }
    constexpr AVRational kMillisBase{1, 1000};
    return av_rescale_q(pts, time_base, kMillisBase);
}

inline int64_t timeMsToPts(TimecodeMs time_ms, AVRational time_base) noexcept {
    if (time_base.den <= 0 || time_base.num <= 0) {
        return 0;
    }
    constexpr AVRational kMillisBase{1, 1000};
    return av_rescale_q(time_ms, kMillisBase, time_base);
}

// Opens a media file with UTF-8 path handling and validates non-empty file size.
inline Result<AvFormatPtr> openInputFormat(const std::filesystem::path& path) {
    if (path.empty()) {
        return Result<AvFormatPtr>::failure(
            ErrorCode::InvalidArgument,
            "Media path is empty"
        );
    }

    std::error_code ec;
    if (!std::filesystem::exists(path, ec) || ec) {
        return Result<AvFormatPtr>::failure(
            ErrorCode::NotFound,
            "Media file not found: " + pathToFfmpegUtf8(path)
        );
    }

    if (std::filesystem::is_directory(path, ec) || ec) {
        return Result<AvFormatPtr>::failure(
            ErrorCode::InvalidArgument,
            "Media path is a directory: " + pathToFfmpegUtf8(path)
        );
    }

    const uintmax_t file_size = std::filesystem::file_size(path, ec);
    if (ec) {
        return Result<AvFormatPtr>::failure(
            ErrorCode::IoError,
            "Failed to stat media file: " + pathToFfmpegUtf8(path)
        );
    }
    if (file_size == 0) {
        return Result<AvFormatPtr>::failure(
            ErrorCode::ParseError,
            "Media file is empty (0 bytes): " + pathToFfmpegUtf8(path)
        );
    }

    const std::string utf8_path = pathToFfmpegUtf8(path);
    AVFormatContext* raw_ctx = nullptr;
    const int open_err = avformat_open_input(&raw_ctx, utf8_path.c_str(), nullptr, nullptr);
    if (open_err < 0 || raw_ctx == nullptr) {
        return Result<AvFormatPtr>::failure(
            ErrorCode::ParseError,
            "avformat_open_input failed: " + ffmpegErrorToString(open_err)
        );
    }

    AvFormatPtr fmt(raw_ctx);

    const int info_err = avformat_find_stream_info(fmt.get(), nullptr);
    if (info_err < 0) {
        return Result<AvFormatPtr>::failure(
            ErrorCode::ParseError,
            "avformat_find_stream_info failed: " + ffmpegErrorToString(info_err)
        );
    }

    return Result<AvFormatPtr>::success(std::move(fmt));
}

} // namespace replaylark::media
