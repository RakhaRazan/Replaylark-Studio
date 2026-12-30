#include "core/SamplesSelfTest.hpp"

#include "core/CommandStack.hpp"
#include "core/HardwareCapabilities.hpp"
#include "core/Logger.hpp"
#include "core/Types.hpp"
#include "data/CodingBoardSerializer.hpp"
#include "data/ProjectDatabase.hpp"
#include "data/XmlInterchange.hpp"
#include "media/FfmpegRaii.hpp"
#include "media/FrameRingBuffer.hpp"
#include "media/MediaProbe.hpp"
#include "media/PacketIndex.hpp"
#include "media/ProxyGenerator.hpp"
#include "media/ThumbnailStripGen.hpp"
#include "media/VideoDecoder.hpp"
#include "render/GlContextManager.hpp"
#include "render/OffscreenRenderer.hpp"
#include "render/ShaderLibrary.hpp"
#include "render/VideoEncoder.hpp"
#include "report/PdfReportWriter.hpp"
#include "report/ReportDataAggregator.hpp"
#include "report/ReportSnapshotter.hpp"
#include "tagging/ClipManager.hpp"
#include "telestration/SceneGraph.hpp"
#include "telestration/objects/ArrowPathObject.hpp"
#include "telestration/objects/PlayerRingObject.hpp"
#include "telestration/objects/RulerMeasureObject.hpp"
#include "timeline/SequenceModel.hpp"
#include "timeline/TimeRemapper.hpp"
#include "timeline/TimelineOperations.hpp"
#include "timeline/TitleCardBuilder.hpp"
#include "vision/CameraMotionTracker.hpp"
#include "vision/ClassicalTracker.hpp"
#include "vision/HomographySolver.hpp"
#include "vision/OnnxDetectorTracker.hpp"
#include "vision/PitchModel.hpp"
#include "vision/TurfSegmentation.hpp"

#include <opencv2/imgproc.hpp>

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace replaylark {

namespace {

class SamplesConsole {
public:
    SamplesConsole() {
        HANDLE h_out = ::GetStdHandle(STD_OUTPUT_HANDLE);
        const DWORD type =
            (h_out != nullptr && h_out != INVALID_HANDLE_VALUE)
                ? ::GetFileType(h_out)
                : FILE_TYPE_UNKNOWN;

        if (type == FILE_TYPE_PIPE || type == FILE_TYPE_DISK) {
            pipe_out_ = h_out;
            return;
        }

        if (::AttachConsole(ATTACH_PARENT_PROCESS)) {
            attached_ = true;
            ::SetConsoleOutputCP(CP_UTF8);
            FILE* dummy = nullptr;
            (void)::freopen_s(&dummy, "CONOUT$", "w", stdout);
            (void)::freopen_s(&dummy, "CONOUT$", "w", stderr);
        }
    }

    ~SamplesConsole() {
        if (attached_) {
            std::fflush(stdout);
            std::fflush(stderr);
            ::FreeConsole();
        }
    }

    void writeLine(const std::string& line) const {
        const std::string out = line + "\n";
        if (pipe_out_ != nullptr) {
            DWORD written = 0;
            ::WriteFile(
                pipe_out_,
                out.data(),
                static_cast<DWORD>(out.size()),
                &written,
                nullptr
            );
        } else {
            std::fwrite(out.data(), 1, out.size(), stdout);
            std::fflush(stdout);
        }
    }

private:
    HANDLE pipe_out_ = nullptr;
    bool attached_ = false;
};

HardwareCapabilities detectHardware(bool force_cpu) {
    HardwareCapabilities hw = HardwareProbe::detect();
    if (force_cpu) {
        hw.tier = HardwareTier::Tier0_LegacyCpu;
        hw.selected_gpu.name = "Forced Tier 0 CPU-Only Mode";
        hw.selected_gpu.vendor = GpuVendor::Microsoft;
        hw.selected_gpu.is_software = true;
        hw.selected_gpu.dedicated_vram_mb = 0;
        hw.defaults = HardwareProbe::buildDefaults(HardwareTier::Tier0_LegacyCpu, GpuVendor::Microsoft);
        hw.defaults.decoder_mode = "sw";
        hw.defaults.encoder_mode = "libopenh264";
        hw.defaults.ring_buffer_frames = 16;
        hw.defaults.default_tracker = "classical_kcf";
    }
    return hw;
}

double queryPeakWorkingSetMb() noexcept {
    PROCESS_MEMORY_COUNTERS pmc{};
    pmc.cb = sizeof(pmc);
    if (::GetProcessMemoryInfo(::GetCurrentProcess(), &pmc, sizeof(pmc))) {
        return static_cast<double>(pmc.PeakWorkingSetSize) / (1024.0 * 1024.0);
    }
    return 0.0;
}

std::filesystem::path resolveTempBaseDir() {
    wchar_t buf[MAX_PATH + 2] = {};
    const DWORD len = ::GetTempPathW(MAX_PATH, buf);
    if (len > 0 && len < MAX_PATH) {
        return std::filesystem::path(buf);
    }
    std::error_code ec;
    return std::filesystem::temp_directory_path(ec);
}

std::string toLowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return s;
}

bool isSupportedVideoExtension(const std::filesystem::path& p) {
    const std::string ext = toLowerAscii(PortablePaths::wideToUtf8(p.extension().wstring()));
    static constexpr const char* kSupported[] = {
        ".mp4", ".mov", ".mkv", ".avi", ".m4v", ".wmv",
        ".webm", ".flv", ".ts", ".m2ts", ".mts", ".mxf"
    };
    for (const char* s : kSupported) {
        if (ext == s) {
            return true;
        }
    }
    return false;
}

std::string shortenEncoderLabel(const std::string& raw) {
    if (raw.find("nvenc") != std::string::npos) return "NVENC";
    if (raw.find("amf") != std::string::npos) return "AMF";
    if (raw.find("qsv") != std::string::npos) return "QSV";
    if (raw.find("openh264") != std::string::npos) return "libopenh264";
    return raw.empty() ? "none" : raw;
}

std::string truncateCell(const std::string& text, size_t max_len) {
    if (text.size() <= max_len) {
        return text;
    }
    if (max_len <= 3) {
        return text.substr(0, max_len);
    }
    return text.substr(0, max_len - 3) + "...";
}

bool convertDecodedFrameToBgr(
    const media::DecodedVideoFrame& frame,
    cv::Mat& out_bgr
) {
    const int w = frame.width & ~1;
    const int h = frame.height & ~1;
    if (w < 2 || h < 2 || frame.plane_y.empty() || frame.plane_u.empty()) {
        return false;
    }

    const int half_w = w / 2;
    const int half_h = h / 2;
    cv::Mat yuv(h + half_h, w, CV_8UC1);
    uint8_t* dst = yuv.data;

    if (frame.stride_y < w ||
        static_cast<size_t>(frame.stride_y) * static_cast<size_t>(h) > frame.plane_y.size()) {
        return false;
    }
    for (int y = 0; y < h; ++y) {
        std::memcpy(
            dst + static_cast<size_t>(y) * static_cast<size_t>(w),
            frame.plane_y.data() + static_cast<size_t>(y) * static_cast<size_t>(frame.stride_y),
            static_cast<size_t>(w)
        );
    }

    uint8_t* uv_dst = dst + static_cast<size_t>(h) * static_cast<size_t>(w);
    if (frame.pixel_format == media::VideoPixelFormat::NV12) {
        if (frame.stride_u < w ||
            static_cast<size_t>(frame.stride_u) * static_cast<size_t>(half_h) > frame.plane_u.size()) {
            return false;
        }
        for (int y = 0; y < half_h; ++y) {
            std::memcpy(
                uv_dst + static_cast<size_t>(y) * static_cast<size_t>(w),
                frame.plane_u.data() + static_cast<size_t>(y) * static_cast<size_t>(frame.stride_u),
                static_cast<size_t>(w)
            );
        }
        cv::cvtColor(yuv, out_bgr, cv::COLOR_YUV2BGR_NV12);
        return !out_bgr.empty();
    }

    if (frame.plane_v.empty() ||
        frame.stride_u < half_w ||
        frame.stride_v < half_w ||
        static_cast<size_t>(frame.stride_u) * static_cast<size_t>(half_h) > frame.plane_u.size() ||
        static_cast<size_t>(frame.stride_v) * static_cast<size_t>(half_h) > frame.plane_v.size()) {
        return false;
    }
    for (int y = 0; y < half_h; ++y) {
        std::memcpy(
            uv_dst + static_cast<size_t>(y) * static_cast<size_t>(half_w),
            frame.plane_u.data() + static_cast<size_t>(y) * static_cast<size_t>(frame.stride_u),
            static_cast<size_t>(half_w)
        );
    }
    uint8_t* v_dst = uv_dst + static_cast<size_t>(half_h) * static_cast<size_t>(half_w);
    for (int y = 0; y < half_h; ++y) {
        std::memcpy(
            v_dst + static_cast<size_t>(y) * static_cast<size_t>(half_w),
            frame.plane_v.data() + static_cast<size_t>(y) * static_cast<size_t>(frame.stride_v),
            static_cast<size_t>(half_w)
        );
    }
    cv::cvtColor(yuv, out_bgr, cv::COLOR_YUV2BGR_I420);
    return !out_bgr.empty();
}

// Fast zero-reencode video stream-copy into a short bounded MKV slice so
// ProxyGenerator runs on real footage in seconds even for 90-minute matches.
Result<void> extractBoundedSliceForProxy(
    const std::filesystem::path& src_path,
    const std::filesystem::path& dst_mkv_path,
    int video_stream_index,
    TimecodeMs start_ms,
    TimecodeMs duration_ms
) {
    using namespace replaylark::media;

    const std::string in_utf8 = pathToFfmpegUtf8(src_path);
    AVFormatContext* raw_in = nullptr;
    int err = avformat_open_input(&raw_in, in_utf8.c_str(), nullptr, nullptr);
    if (err < 0 || raw_in == nullptr) {
        return Result<void>::failure(
            ErrorCode::IoError,
            "avformat_open_input failed: " + ffmpegErrorToString(err)
        );
    }
    AvFormatPtr in_fmt(raw_in);

    err = avformat_find_stream_info(in_fmt.get(), nullptr);
    if (err < 0) {
        return Result<void>::failure(
            ErrorCode::IoError,
            "avformat_find_stream_info failed: " + ffmpegErrorToString(err)
        );
    }

    if (video_stream_index < 0 ||
        static_cast<unsigned int>(video_stream_index) >= in_fmt->nb_streams) {
        video_stream_index = av_find_best_stream(in_fmt.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    }
    if (video_stream_index < 0) {
        return Result<void>::failure(ErrorCode::NotFound, "No video stream found for slice copy");
    }

    AVStream* in_stream = in_fmt->streams[video_stream_index];

    const std::string out_utf8 = pathToFfmpegUtf8(dst_mkv_path);
    AVFormatContext* raw_out = nullptr;
    err = avformat_alloc_output_context2(&raw_out, nullptr, "matroska", out_utf8.c_str());
    if (err < 0 || raw_out == nullptr) {
        return Result<void>::failure(
            ErrorCode::InternalError,
            "avformat_alloc_output_context2 failed: " + ffmpegErrorToString(err)
        );
    }
    AvOutputFormatPtr out_fmt(raw_out);

    AVStream* out_stream = avformat_new_stream(out_fmt.get(), nullptr);
    if (out_stream == nullptr) {
        return Result<void>::failure(ErrorCode::InternalError, "avformat_new_stream failed");
    }

    err = avcodec_parameters_copy(out_stream->codecpar, in_stream->codecpar);
    if (err < 0) {
        return Result<void>::failure(
            ErrorCode::InternalError,
            "avcodec_parameters_copy failed: " + ffmpegErrorToString(err)
        );
    }
    out_stream->codecpar->codec_tag = 0;
    out_stream->time_base = in_stream->time_base;
    out_stream->avg_frame_rate = in_stream->avg_frame_rate;

    if ((out_fmt->oformat->flags & AVFMT_NOFILE) == 0) {
        err = avio_open(&out_fmt->pb, out_utf8.c_str(), AVIO_FLAG_WRITE);
        if (err < 0) {
            return Result<void>::failure(
                ErrorCode::IoError,
                "avio_open failed: " + ffmpegErrorToString(err)
            );
        }
    }

    err = avformat_write_header(out_fmt.get(), nullptr);
    if (err < 0) {
        return Result<void>::failure(
            ErrorCode::IoError,
            "avformat_write_header failed: " + ffmpegErrorToString(err)
        );
    }

    if (start_ms > 0) {
        const int64_t seek_ts = av_rescale_q(
            start_ms,
            AVRational{1, 1000},
            in_stream->time_base
        );
        (void)av_seek_frame(in_fmt.get(), video_stream_index, seek_ts, AVSEEK_FLAG_BACKWARD);
    }

    const int64_t target_ticks = av_rescale_q(
        std::max<TimecodeMs>(duration_ms, 2000),
        AVRational{1, 1000},
        in_stream->time_base
    );

    AvPacketPtr pkt = makeAvPacket();
    if (!pkt) {
        return Result<void>::failure(ErrorCode::InternalError, "Failed to allocate AVPacket");
    }

    bool started = false;
    int64_t base_ts = 0;
    int64_t last_dts = AV_NOPTS_VALUE;
    int64_t packets_written = 0;

    while (av_read_frame(in_fmt.get(), pkt.get()) >= 0) {
        if (pkt->stream_index != video_stream_index) {
            av_packet_unref(pkt.get());
            continue;
        }

        const int64_t raw_ts = (pkt->dts != AV_NOPTS_VALUE) ? pkt->dts : pkt->pts;
        if (!started) {
            if ((pkt->flags & AV_PKT_FLAG_KEY) == 0) {
                av_packet_unref(pkt.get());
                continue;
            }
            started = true;
            base_ts = (raw_ts != AV_NOPTS_VALUE) ? raw_ts : 0;
        }

        if (raw_ts != AV_NOPTS_VALUE &&
            packets_written >= 30 &&
            (raw_ts - base_ts) >= target_ticks) {
            av_packet_unref(pkt.get());
            break;
        }

        if (pkt->pts != AV_NOPTS_VALUE) {
            pkt->pts -= base_ts;
            if (pkt->pts < 0) pkt->pts = 0;
        }
        if (pkt->dts != AV_NOPTS_VALUE) {
            pkt->dts -= base_ts;
            if (pkt->dts < 0) pkt->dts = 0;
            if (last_dts != AV_NOPTS_VALUE && pkt->dts <= last_dts) {
                pkt->dts = last_dts + 1;
            }
            if (pkt->pts != AV_NOPTS_VALUE && pkt->pts < pkt->dts) {
                pkt->pts = pkt->dts;
            }
            last_dts = pkt->dts;
        }

        av_packet_rescale_ts(pkt.get(), in_stream->time_base, out_stream->time_base);
        pkt->stream_index = out_stream->index;
        pkt->pos = -1;

        err = av_interleaved_write_frame(out_fmt.get(), pkt.get());
        av_packet_unref(pkt.get());
        if (err < 0) {
            return Result<void>::failure(
                ErrorCode::IoError,
                "av_interleaved_write_frame failed: " + ffmpegErrorToString(err)
            );
        }
        ++packets_written;
    }

    err = av_write_trailer(out_fmt.get());
    if (err < 0) {
        return Result<void>::failure(
            ErrorCode::IoError,
            "av_write_trailer failed: " + ffmpegErrorToString(err)
        );
    }

    if (packets_written < 5) {
        return Result<void>::failure(
            ErrorCode::InternalError,
            "Slice copy produced too few video packets (" + std::to_string(packets_written) + ")"
        );
    }
    return Result<void>::success();
}

struct SampleVideoReport {
    std::string filename;
    std::string container_codec = "-";
    std::string res_fps = "-";
    std::string decoder = "-";
    std::string encoder = "-";
    std::string turf_hsv = "-";
    std::string tracking = "-";
    std::string mp4_pdf = "-";
    double elapsed_sec = 0.0;
    double peak_ram_mb = 0.0;
    bool passed = false;
    std::string failed_stage;
    std::string error_message;
};

SampleVideoReport runSingleVideoPipeline(
    const std::filesystem::path& video_path,
    const std::filesystem::path& work_dir,
    const PortablePaths& paths,
    const HardwareCapabilities& hw,
    const SamplesSelfTestOptions& opts,
    ShaderLibrary& shaders,
    const SamplesConsole& console
) {
    using namespace replaylark::media;
    using namespace replaylark::vision;
    using namespace replaylark::timeline;
    using namespace replaylark::render;
    using namespace replaylark::report;

    const auto video_t0 = std::chrono::steady_clock::now();
    SampleVideoReport rep;
    rep.filename = PortablePaths::wideToUtf8(video_path.filename().wstring());
    const std::string stem = PortablePaths::sanitizeNtfsFilenameUtf8(
        PortablePaths::wideToUtf8(video_path.stem().wstring())
    );

    auto failStage = [&](const std::string& stage, const std::string& msg) -> SampleVideoReport {
        rep.passed = false;
        rep.failed_stage = stage;
        rep.error_message = msg;
        rep.elapsed_sec = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - video_t0
        ).count();
        rep.peak_ram_mb = queryPeakWorkingSetMb();
        console.writeLine("[FAIL] " + rep.filename + " | " + stage + " | " + msg);
        Logger::error("[self-test-samples] {} {} FAILED: {}", rep.filename, stage, msg);
        return rep;
    };

    console.writeLine("------------------------------------------------------------------------");
    console.writeLine("[SAMPLE] Testing: " + rep.filename);
    Logger::info("[self-test-samples] Starting 7-stage test for {}", rep.filename);

    std::error_code ec;
    std::filesystem::remove_all(work_dir, ec);
    std::filesystem::create_directories(work_dir, ec);

    // =========================================================================
    // Stage 1 - Probe & VFR PacketIndex
    // =========================================================================
    const auto probe_res = MediaProbe::probe(video_path);
    if (!probe_res.ok()) {
        return failStage("Stage 1 (Probe)", probe_res.error().message);
    }
    const MediaInfo info = probe_res.value();
    if (info.width <= 0 || info.height <= 0 || info.video_codec.empty()) {
        return failStage("Stage 1 (Probe)", "Invalid video stream dimensions or codec");
    }

    const auto idx_t0 = std::chrono::steady_clock::now();
    const auto idx_res = PacketIndex::buildFromFile(video_path, info.video_stream_index);
    const auto idx_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - idx_t0
    ).count();
    if (!idx_res.ok() || idx_res.value().empty()) {
        return failStage(
            "Stage 1 (PacketIndex)",
            idx_res.ok() ? "Empty PacketIndex" : idx_res.error().message
        );
    }
    const PacketIndex pkt_index = idx_res.value();
    const TimecodeMs total_duration_ms =
        (info.duration_ms > 0) ? info.duration_ms : pkt_index.durationMs();
    if (total_duration_ms <= 0) {
        return failStage("Stage 1 (Probe)", "Zero media duration");
    }
    const bool is_vfr = info.is_vfr || pkt_index.isVfr();

    // Format container/codec and res/fps labels
    {
        std::string c = info.container_format;
        const size_t comma = c.find(',');
        if (comma != std::string::npos) {
            c = c.substr(0, comma);
        }
        rep.container_codec = c + "/" + info.video_codec;

        char rf[64] = {};
        std::snprintf(
            rf,
            sizeof(rf),
            "%dx%d@%.1f%s",
            info.width,
            info.height,
            info.fps(),
            is_vfr ? "v" : ""
        );
        rep.res_fps = rf;
    }

    console.writeLine(
        "  [Stage 1] Probe & Index: PASS (" + rep.container_codec +
        " audio=" + (info.has_audio ? info.audio_codec : "none") +
        " " + rep.res_fps +
        " dur=" + std::to_string(total_duration_ms) + "ms" +
        " frames=" + std::to_string(pkt_index.size()) +
        " vfr=" + (is_vfr ? "true" : "false") +
        " index_ms=" + std::to_string(idx_ms) + ")"
    );

    // Compute safe slice window [slice_start_ms, slice_start_ms + effective_slice_ms]
    const int slice_sec = std::clamp(opts.slice_sec, 2, 30);
    const TimecodeMs requested_slice_ms = static_cast<TimecodeMs>(slice_sec) * 1000;
    const TimecodeMs effective_slice_ms = std::min<TimecodeMs>(requested_slice_ms, total_duration_ms);
    TimecodeMs slice_start_ms = std::min<TimecodeMs>(10000, total_duration_ms / 4);
    if (slice_start_ms + effective_slice_ms > total_duration_ms) {
        slice_start_ms = std::max<TimecodeMs>(0, total_duration_ms - effective_slice_ms);
    }

    // =========================================================================
    // Stage 2 - Decode, Frame-Accurate Seek & Ring-Buffer Cap
    // =========================================================================
    {
        VideoDecoder decoder;
        const size_t ring_cap = static_cast<size_t>(std::clamp(hw.defaults.ring_buffer_frames, 16, 24));
        const auto open_res = decoder.open(
            video_path,
            hw,
            opts.force_cpu ? "sw" : "auto",
            ring_cap,
            pkt_index
        );
        if (!open_res.ok() || !decoder.isOpen()) {
            return failStage(
                "Stage 2 (Decode Open)",
                open_res.ok() ? "Decoder not open" : open_res.error().message
            );
        }
        rep.decoder = decoder.activeDecoderLabel();

        size_t peak_buf_frames = 0;
        size_t peak_buf_bytes = 0;
        auto checkFrameAndRing = [&](
            const Result<std::shared_ptr<const DecodedVideoFrame>>& fres,
            const std::string& label
        ) -> Result<void> {
            if (!fres.ok() || !fres.value()) {
                return Result<void>::failure(
                    ErrorCode::InternalError,
                    label + ": " + (fres.ok() ? "null frame" : fres.error().message)
                );
            }
            const auto& f = *fres.value();
            if (f.width <= 0 || f.height <= 0 || f.plane_y.empty()) {
                return Result<void>::failure(
                    ErrorCode::InternalError,
                    label + ": invalid frame dimensions or empty pixel buffer"
                );
            }
            const size_t cur_frames = decoder.bufferedFrameCount();
            const size_t cur_bytes = decoder.bufferMemoryBytes();
            peak_buf_frames = std::max(peak_buf_frames, cur_frames);
            peak_buf_bytes = std::max(peak_buf_bytes, cur_bytes);
            if (cur_bytes > decoder.ringBufferMaxBytes()) {
                return Result<void>::failure(
                    ErrorCode::InternalError,
                    label + ": ring buffer bytes " + std::to_string(cur_bytes) +
                        " exceeded ceiling " + std::to_string(decoder.ringBufferMaxBytes())
                );
            }
            if (cur_frames > decoder.ringBufferCapacity()) {
                return Result<void>::failure(
                    ErrorCode::InternalError,
                    label + ": ring buffer frames " + std::to_string(cur_frames) +
                        " exceeded capacity " + std::to_string(decoder.ringBufferCapacity())
                );
            }
            return Result<void>::success();
        };

        // Start at frame 0, step forward +3, step backward -3.
        if (auto r = checkFrameAndRing(decoder.seekToFrame(0), "seek(0)"); !r.ok()) {
            decoder.close();
            return failStage("Stage 2 (Seek/Step)", r.error().message);
        }
        const int64_t steps = std::min<int64_t>(3, std::max<int64_t>(1, decoder.totalFrames() - 1));
        for (int64_t s = 1; s <= steps; ++s) {
            if (auto r = checkFrameAndRing(decoder.stepFrame(1), "step(+1)"); !r.ok()) {
                decoder.close();
                return failStage("Stage 2 (Step Forward)", r.error().message);
            }
        }
        for (int64_t s = 1; s <= steps; ++s) {
            if (auto r = checkFrameAndRing(decoder.stepFrame(-1), "step(-1)"); !r.ok()) {
                decoder.close();
                return failStage("Stage 2 (Step Backward)", r.error().message);
            }
        }

        // 10 seeks spanning 0%, 25%, 50%, 75%, 95% of duration (forward & backward).
        static constexpr double kSeekPcts[10] = {
            0.00, 0.25, 0.50, 0.75, 0.95,
            0.00, 0.50, 0.25, 0.95, 0.75
        };
        for (int i = 0; i < 10; ++i) {
            const TimecodeMs tgt_ms = static_cast<TimecodeMs>(
                static_cast<double>(total_duration_ms) * kSeekPcts[i]
            );
            if (auto r = checkFrameAndRing(
                    decoder.seekToTimeMs(tgt_ms),
                    "seek#" + std::to_string(i + 1) + "(" + std::to_string(tgt_ms) + "ms)"
                ); !r.ok()) {
                decoder.close();
                return failStage("Stage 2 (Random Seek)", r.error().message);
            }
        }
        decoder.close();

        console.writeLine(
            "  [Stage 2] Decode & Seek: PASS (decoder=" + rep.decoder +
            " step=+/-" + std::to_string(steps) +
            " seeks=10 peak_ring=" + std::to_string(peak_buf_frames) + "/" +
            std::to_string(ring_cap) + " " +
            std::to_string(peak_buf_bytes / (1024 * 1024)) + "MB)"
        );
    }

    // =========================================================================
    // Stage 3 - Thumbnails & Bounded 720p Proxy Check
    // =========================================================================
    std::string proxy_encoder = "none";
    {
        const std::filesystem::path cache_dir = work_dir / L"cache";
        std::filesystem::create_directories(cache_dir, ec);

        // 3 thumbnails at 10%, 50%, 80%
        ThumbnailStripGen thumb_gen;
        const std::vector<TimecodeMs> thumb_ts = {
            static_cast<TimecodeMs>(static_cast<double>(total_duration_ms) * 0.10),
            static_cast<TimecodeMs>(static_cast<double>(total_duration_ms) * 0.50),
            static_cast<TimecodeMs>(static_cast<double>(total_duration_ms) * 0.80)
        };
        thumb_gen.requestThumbnails(video_path, cache_dir, thumb_ts);
        if (!thumb_gen.waitForIdle(30000)) {
            thumb_gen.cancel();
            return failStage("Stage 3 (Thumbnails)", "ThumbnailStripGen timed out");
        }
        const auto thumbs = thumb_gen.popReadyThumbnails();
        if (thumbs.size() != 3) {
            return failStage(
                "Stage 3 (Thumbnails)",
                "Expected 3 thumbnails, got " + std::to_string(thumbs.size())
            );
        }
        for (size_t i = 0; i < thumbs.size(); ++i) {
            const size_t expected_bytes =
                static_cast<size_t>(thumbs[i].width) * static_cast<size_t>(thumbs[i].height) * 4u;
            if (thumbs[i].width <= 0 || thumbs[i].height <= 0 ||
                thumbs[i].rgba_pixels.size() != expected_bytes) {
                return failStage(
                    "Stage 3 (Thumbnails)",
                    "Thumbnail #" + std::to_string(i) + " has empty or malformed RGBA buffer"
                );
            }
        }

        // Bounded 720p Proxy Check on --slice-sec window
        std::filesystem::path proxy_input = video_path;
        if (total_duration_ms > effective_slice_ms + 2000) {
            const std::filesystem::path slice_mkv = work_dir / L"proxy_slice_src.mkv";
            const auto slice_res = extractBoundedSliceForProxy(
                video_path,
                slice_mkv,
                info.video_stream_index,
                slice_start_ms,
                effective_slice_ms
            );
            if (!slice_res.ok()) {
                return failStage("Stage 3 (Proxy Slice)", slice_res.error().message);
            }
            proxy_input = slice_mkv;
        }

        ProxyGenerator proxy_gen;
        const auto start_res = proxy_gen.startProxyBuild(
            proxy_input,
            cache_dir,
            hw,
            opts.force_cpu ? "libopenh264" : "auto",
            10.0
        );
        if (!start_res.ok()) {
            return failStage("Stage 3 (Proxy Start)", start_res.error().message);
        }
        if (!proxy_gen.waitForCompletion(60000)) {
            proxy_gen.cancel();
            return failStage("Stage 3 (Proxy Timeout)", "ProxyGenerator timed out after 60s");
        }
        const ProxyProgress pst = proxy_gen.status();
        proxy_encoder = pst.encoder_name;
        if (pst.status != ProxyStatus::Ready || !std::filesystem::exists(pst.proxy_path, ec)) {
            return failStage(
                "Stage 3 (Proxy Build)",
                pst.error_message.empty() ? "Proxy failed without error message" : pst.error_message
            );
        }
        const auto proxy_probe = MediaProbe::probe(pst.proxy_path);
        if (!proxy_probe.ok() ||
            proxy_probe.value().height <= 0 ||
            proxy_probe.value().height > 720 ||
            proxy_probe.value().video_codec != "h264" ||
            proxy_probe.value().file_size_bytes <= 1024) {
            return failStage(
                "Stage 3 (Proxy Probe)",
                proxy_probe.ok()
                    ? ("Invalid 720p H.264 proxy: " + proxy_probe.value().video_codec + " " +
                       std::to_string(proxy_probe.value().width) + "x" +
                       std::to_string(proxy_probe.value().height))
                    : proxy_probe.error().message
            );
        }

        console.writeLine(
            "  [Stage 3] Thumbs & Proxy: PASS (thumbs=3/3 proxy=" +
            std::to_string(proxy_probe.value().width) + "x" +
            std::to_string(proxy_probe.value().height) + " h264 encoder=" +
            shortenEncoderLabel(proxy_encoder) + ")"
        );
    }

    // =========================================================================
    // Stage 4 - Temp SQLite WAL Project, Tagging & Sportscode XML Round-Trip
    // =========================================================================
    ProjectDatabase db;
    const std::filesystem::path project_dir = work_dir / L"project";
    const std::filesystem::path xml_path = work_dir / L"sportscode.xml";
    const std::filesystem::path csv_path = work_dir / L"clips.csv";
    const std::string media_id = "sample_media";

    {
        std::filesystem::create_directories(project_dir, ec);
        if (auto r = db.open(project_dir); !r.ok()) {
            return failStage("Stage 4 (DB Open)", r.error().message);
        }
        if (auto r = db.createProject("sample_proj", "Sample Test - " + stem); !r.ok()) {
            db.close();
            return failStage("Stage 4 (DB Project)", r.error().message);
        }

        MediaAssetRow asset;
        asset.id = media_id;
        asset.display_name = rep.filename;
        asset.relative_path = PortablePaths::wideToUtf8(video_path.wstring());
        asset.container_format = info.container_format;
        asset.video_codec = info.video_codec;
        asset.audio_codec = info.audio_codec;
        asset.width = info.width;
        asset.height = info.height;
        asset.fps_num = info.fps_num;
        asset.fps_den = info.fps_den;
        asset.is_vfr = is_vfr;
        asset.duration_ms = total_duration_ms;
        asset.has_audio = info.has_audio;
        asset.file_size_bytes = info.file_size_bytes;
        if (auto r = db.insertMediaAsset(asset); !r.ok()) {
            db.close();
            return failStage("Stage 4 (DB MediaAsset)", r.error().message);
        }

        const std::filesystem::path pro_board_path =
            paths.assetsDir() / L"templates" / L"coding_boards" / L"Pro_Tactical.json";
        const auto board_res = CodingBoardSerializer::importIntoDatabase(pro_board_path, db, true);
        if (!board_res.ok() || board_res.value().buttons.size() < 3) {
            db.close();
            return failStage(
                "Stage 4 (Pro_Tactical.json)",
                board_res.ok() ? "Fewer than 3 buttons in Pro_Tactical.json" : board_res.error().message
            );
        }
        const auto& board = board_res.value();

        CommandStack tag_stack;
        ClipManager clip_mgr(db, tag_stack);
        if (auto r = clip_mgr.loadFromDatabase(media_id, total_duration_ms); !r.ok()) {
            db.close();
            return failStage("Stage 4 (ClipManager)", r.error().message);
        }

        const TimecodeMs clip_span = std::max<TimecodeMs>(500, effective_slice_ms / 3);
        std::vector<std::string> clip_ids;
        for (int i = 0; i < 3; ++i) {
            const auto& btn = board.buttons[static_cast<size_t>(i)];
            TimecodeMs c_in = slice_start_ms + static_cast<TimecodeMs>(i) * (clip_span / 2);
            TimecodeMs c_out = c_in + clip_span;
            if (c_out > total_duration_ms) {
                c_out = total_duration_ms;
                c_in = std::max<TimecodeMs>(0, c_out - 500);
            }
            TaggedClip c;
            c.id = "sample_clip_" + std::to_string(i + 1);
            c.media_id = media_id;
            c.board_id = board.id;
            c.button_id = btn.id;
            c.category_id = btn.category_id;
            c.group_name = btn.category_name;
            c.event_code = btn.event_id;
            c.label = btn.label;
            c.in_ms = c_in;
            c.out_ms = c_out;
            c.team_name = (i % 2 == 0) ? "Home" : "Away";
            c.player_label = "#" + std::to_string(7 + i);
            c.notes = "Automated sample test clip #" + std::to_string(i + 1);
            c.color_hex = btn.category_color;

            const auto add_res = clip_mgr.addClip(c);
            if (!add_res.ok()) {
                db.close();
                return failStage("Stage 4 (Add Clip)", add_res.error().message);
            }
            clip_ids.push_back(add_res.value());
        }

        // Trim In/Out on clip 0 and toggle positive / negative flags.
        const auto c0_opt = clip_mgr.findClipById(clip_ids[0]);
        if (!c0_opt.has_value()) {
            db.close();
            return failStage("Stage 4 (Find Clip)", "Inserted clip 0 not found");
        }
        const TimecodeMs new_in = c0_opt->in_ms + 100;
        const TimecodeMs new_out = std::max<TimecodeMs>(new_in + 300, c0_opt->out_ms - 100);
        if (auto r = clip_mgr.trimClip(clip_ids[0], new_in, std::min(new_out, total_duration_ms)); !r.ok()) {
            db.close();
            return failStage("Stage 4 (Trim Clip)", r.error().message);
        }
        if (auto r = clip_mgr.setClipFlag(clip_ids[0], SentimentFlag::Positive); !r.ok()) {
            db.close();
            return failStage("Stage 4 (Flag Positive)", r.error().message);
        }
        if (auto r = clip_mgr.setClipFlag(clip_ids[1], SentimentFlag::Negative); !r.ok()) {
            db.close();
            return failStage("Stage 4 (Flag Negative)", r.error().message);
        }

        const auto queried_res = db.queryClipsByTime(media_id);
        if (!queried_res.ok() || queried_res.value().size() != 3) {
            db.close();
            return failStage("Stage 4 (Query Clips)", "Expected 3 persisted clips in SQLite");
        }

        if (auto r = XmlInterchange::exportSportscodeXml(queried_res.value(), xml_path); !r.ok()) {
            db.close();
            return failStage("Stage 4 (Export XML)", r.error().message);
        }
        if (auto r = XmlInterchange::exportClipsCsv(queried_res.value(), csv_path); !r.ok()) {
            db.close();
            return failStage("Stage 4 (Export CSV)", r.error().message);
        }
        const auto reimp_res = XmlInterchange::importSportscodeXml(xml_path);
        if (!reimp_res.ok() || reimp_res.value().size() != 3) {
            db.close();
            return failStage(
                "Stage 4 (Import XML)",
                reimp_res.ok() ? "XML round-trip clip count mismatch" : reimp_res.error().message
            );
        }
        for (size_t i = 0; i < 3; ++i) {
            const auto& orig = queried_res.value()[i];
            const auto& imp = reimp_res.value()[i];
            if (std::llabs(orig.start_ms - imp.start_ms) > 2 ||
                std::llabs(orig.end_ms - imp.end_ms) > 2) {
                db.close();
                return failStage(
                    "Stage 4 (XML Timestamp Match)",
                    "Clip " + std::to_string(i) + " timestamp mismatch after XML round-trip"
                );
            }
        }

        console.writeLine(
            "  [Stage 4] SQLite & XML: PASS (WAL=ok board=Pro_Tactical clips=3 trim/flags=ok xml+csv=ok)"
        );
    }

    // =========================================================================
    // Stage 5 - Real-Footage Vision (Turf, Homography + CameraMotion, Tracking)
    // =========================================================================
    TurfHsvParams detected_turf;
    Mat3x3 solved_H_img_to_pitch = Mat3x3::identity();
    {
        VideoDecoder vdec;
        const auto open_res = vdec.open(
            video_path,
            hw,
            opts.force_cpu ? "sw" : "auto",
            16,
            pkt_index
        );
        if (!open_res.ok()) {
            db.close();
            return failStage("Stage 5 (Vision Decode Open)", open_res.error().message);
        }

        const int64_t start_frame = pkt_index.frameForTimeMs(slice_start_ms);
        const int64_t avail_frames = std::max<int64_t>(0, vdec.totalFrames() - start_frame);
        const int frame_target = static_cast<int>(std::min<int64_t>(30, avail_frames));
        if (frame_target < 2) {
            vdec.close();
            db.close();
            return failStage("Stage 5 (Vision Frames)", "Fewer than 2 frames available in test slice");
        }

        std::vector<cv::Mat> frames_bgr;
        std::vector<TimecodeMs> frames_ms;
        frames_bgr.reserve(static_cast<size_t>(frame_target));
        frames_ms.reserve(static_cast<size_t>(frame_target));

        for (int i = 0; i < frame_target; ++i) {
            auto fres = (i == 0) ? vdec.seekToFrame(start_frame) : vdec.stepFrame(1);
            if (!fres.ok() || !fres.value()) {
                vdec.close();
                db.close();
                return failStage(
                    "Stage 5 (Vision Decode)",
                    "Frame " + std::to_string(i) + ": " +
                        (fres.ok() ? "null" : fres.error().message)
                );
            }
            cv::Mat bgr;
            if (!convertDecodedFrameToBgr(*fres.value(), bgr)) {
                vdec.close();
                db.close();
                return failStage("Stage 5 (YUV->BGR)", "Failed to convert decoded frame to BGR");
            }
            frames_bgr.push_back(std::move(bgr));
            frames_ms.push_back(fres.value()->time_ms);
        }
        vdec.close();

        const int fw = frames_bgr[0].cols;
        const int fh = frames_bgr[0].rows;

        // 5a. TurfSegmentation auto-HSV on frame 0
        detected_turf = TurfSegmentation::estimateFromFrame(frames_bgr[0]);
        const cv::Mat turf_mask0 = TurfSegmentation::buildTurfMask(frames_bgr[0], detected_turf);
        if (turf_mask0.empty()) {
            db.close();
            return failStage("Stage 5 (TurfSegmentation)", "Empty turf mask");
        }
        {
            char hsv_buf[64] = {};
            std::snprintf(
                hsv_buf,
                sizeof(hsv_buf),
                "H%.0f-%.0f S%.0f V%.0f",
                detected_turf.h_min,
                detected_turf.h_max,
                detected_turf.s_min,
                detected_turf.v_min
            );
            rep.turf_hsv = hsv_buf;
        }

        // 5b. Perspective pitch homography on frame 0 + CameraMotionTracker across 30 frames
        const float w_f = static_cast<float>(fw);
        const float h_f = static_cast<float>(fh);
        const std::vector<PointCorrespondence> corrs = {
            {Vec2{w_f * 0.25f, h_f * 0.35f}, Vec2{30.0f, 14.0f}},
            {Vec2{w_f * 0.75f, h_f * 0.35f}, Vec2{75.0f, 14.0f}},
            {Vec2{w_f * 0.85f, h_f * 0.80f}, Vec2{75.0f, 54.0f}},
            {Vec2{w_f * 0.15f, h_f * 0.80f}, Vec2{30.0f, 54.0f}}
        };
        const auto h_res = HomographySolver::solve(corrs, 3.0);
        if (!h_res.ok()) {
            db.close();
            return failStage("Stage 5 (HomographySolver)", h_res.error().message);
        }
        solved_H_img_to_pitch = h_res.value().image_to_pitch;

        CameraMotionTracker cam_tracker;
        cam_tracker.reset(frames_bgr[0], solved_H_img_to_pitch, 0, frames_ms[0]);
        int cam_tracked = 0;
        int cam_drift_flags = 0;
        for (size_t i = 1; i < frames_bgr.size(); ++i) {
            const auto tr = cam_tracker.trackNextFrame(
                frames_bgr[i],
                static_cast<int64_t>(i),
                frames_ms[i],
                turf_mask0
            );
            ++cam_tracked;
            if (tr.drift_flagged) {
                ++cam_drift_flags;
            }
        }

        // 5c. 0-VRAM ClassicalTracker on center-field ROI across 30 frames
        ClassicalTracker classical(ClassicalTrackerAlgorithm::KCF);
        if (classical.vramEstimateMb() != 0u) {
            db.close();
            return failStage("Stage 5 (ClassicalTracker)", "Non-zero VRAM reported by ClassicalTracker");
        }
        const RectF init_roi{
            w_f * 0.46f,
            h_f * 0.44f,
            std::max(24.0f, w_f * 0.08f),
            std::max(36.0f, h_f * 0.14f)
        };
        if (auto r = classical.init(frames_bgr[0], init_roi); !r.ok()) {
            db.close();
            return failStage("Stage 5 (ClassicalTracker Init)", r.error().message);
        }
        int classical_ok_frames = 0;
        for (size_t i = 1; i < frames_bgr.size(); ++i) {
            RectF out_roi{};
            float out_conf = 0.0f;
            if (classical.update(frames_bgr[i], out_roi, out_conf)) {
                if (out_roi.w <= 0.0f || out_roi.h <= 0.0f ||
                    !std::isfinite(out_roi.x) || !std::isfinite(out_roi.y)) {
                    db.close();
                    return failStage("Stage 5 (ClassicalTracker Update)", "Invalid ROI output");
                }
                ++classical_ok_frames;
            }
        }

        // 5d. Optional OnnxDetectorTracker if yolo11n_football.onnx exists and !force_cpu
        const std::filesystem::path yolo_path = paths.modelsDir() / L"yolo11n_football.onnx";
        std::string ai_status;
        if (!opts.force_cpu && std::filesystem::exists(yolo_path, ec)) {
            OnnxTrackerConfig ocfg;
            ocfg.model_path = yolo_path;
            ocfg.provider_pref = ExecutionProviderPreference::AutoDirectML;
            ocfg.physical_cores = hw.cpu_physical_cores;
            OnnxDetectorTracker onnx_tracker(ocfg);
            const auto load_res = onnx_tracker.loadModel();
            if (!load_res.ok()) {
                db.close();
                return failStage("Stage 5 (ONNX Load)", load_res.error().message);
            }
            const size_t ai_frames = std::min<size_t>(10, frames_bgr.size());
            size_t total_players = 0;
            size_t total_balls = 0;
            size_t max_tracks = 0;
            const auto ai_t0 = std::chrono::steady_clock::now();
            for (size_t i = 0; i < ai_frames; ++i) {
                const auto trk_res = onnx_tracker.detectAndTrackFrame(frames_bgr[i]);
                if (!trk_res.ok()) {
                    onnx_tracker.unloadModel();
                    db.close();
                    return failStage("Stage 5 (ONNX Detect+Track)", trk_res.error().message);
                }
                for (const auto& obj : trk_res.value()) {
                    if (obj.class_id == 32) {
                        ++total_balls;
                    } else {
                        ++total_players;
                    }
                }
                max_tracks = std::max(max_tracks, trk_res.value().size());
            }
            const double ai_ms_total = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - ai_t0
            ).count();
            const double avg_ms = ai_frames > 0 ? (ai_ms_total / static_cast<double>(ai_frames)) : 0.0;
            const double avg_players = ai_frames > 0 ? (static_cast<double>(total_players) / static_cast<double>(ai_frames)) : 0.0;
            const std::string ep_name = activeProviderToString(onnx_tracker.activeProvider());
            onnx_tracker.unloadModel();

            char ai_buf[192] = {};
            std::snprintf(
                ai_buf,
                sizeof(ai_buf),
                "AI:%s(%.1fms/f avg_players=%.1f balls=%zu max_tracks=%zu)",
                ep_name.c_str(),
                avg_ms,
                avg_players,
                total_balls,
                max_tracks
            );
            ai_status = ai_buf;
        } else if (!std::filesystem::exists(yolo_path, ec)) {
            ai_status = "AI: skipped (optional model not installed)";
        } else {
            ai_status = "AI: skipped (force-cpu)";
        }

        rep.tracking = "LK:" + std::to_string(cam_tracked) + "f(d=" +
                       std::to_string(cam_drift_flags) + ") KCF:" +
                       std::to_string(classical_ok_frames) + "/" +
                       std::to_string(frames_bgr.size() - 1);

        console.writeLine(
            "  [Stage 5] Vision: PASS (turf=" + rep.turf_hsv +
            " cam=" + std::to_string(cam_tracked) + "f drift=" + std::to_string(cam_drift_flags) +
            " kcf=" + std::to_string(classical_ok_frames) + "/" +
            std::to_string(frames_bgr.size() - 1) +
            " " + ai_status + ")"
        );
    }

    // =========================================================================
    // Stage 6 - NLE Sequence, 3D Telestration + Stop-Frame, & Full-Res Render
    // =========================================================================
    const std::filesystem::path render_mp4_path = work_dir / L"render.mp4";
    const std::filesystem::path composited_png_path = work_dir / L"frame_composited.png";
    const int out_w = std::max(64, info.width & ~1);
    const int out_h = std::max(64, info.height & ~1);
    const int out_fps = std::clamp(
        static_cast<int>(std::lround(info.fps() > 1.0 ? info.fps() : 30.0)),
        24,
        60
    );

    SequenceModel seq;
    seq.metadata().id = "seq_sample_" + stem;
    seq.metadata().name = "Sample Montage - " + stem;
    seq.metadata().width = out_w;
    seq.metadata().height = out_h;
    seq.metadata().fps_num = out_fps;
    seq.metadata().fps_den = 1;

    CommandStack nle_stack;
    TimelineOperations nle_ops(seq, nle_stack);

    TimelineStrip vid_strip;
    vid_strip.id = "sample_vid_strip";
    vid_strip.sequence_id = seq.metadata().id;
    vid_strip.type = StripType::Video;
    vid_strip.track_index = kTrackVideo;
    vid_strip.timeline_start_ms = 0;
    vid_strip.media_id = media_id;
    vid_strip.source_in_ms = slice_start_ms;
    vid_strip.source_out_ms = slice_start_ms + effective_slice_ms;
    vid_strip.media_duration_ms = total_duration_ms;
    vid_strip.playback_rate = 1.0;
    vid_strip.drawing_scene_id = "scene_sample_3d";
    vid_strip.timeline_duration_ms = TimeRemapper::effectiveDurationMs(vid_strip);
    seq.addStrip(std::move(vid_strip));

    const TimecodeMs stop_anchor_local_ms = std::max<TimecodeMs>(250, effective_slice_ms / 2);
    if (auto r = nle_ops.addStopFrame("sample_vid_strip", stop_anchor_local_ms, 500); !r.ok()) {
        db.close();
        return failStage("Stage 6 (Add Stop-Frame)", r.error().message);
    }

    TitleCardSpec tc_spec;
    tc_spec.duration_ms = 1500;
    tc_spec.background_color_hex = kMatteReplaylarkIndigo;
    tc_spec.title_text = "REPLAYLARK SAMPLE VERIFY";
    tc_spec.subtitle_text = rep.filename;
    tc_spec.canvas_width = out_w;
    tc_spec.canvas_height = out_h;
    if (auto r = TitleCardBuilder::insertIntroTitleCard(seq, nle_stack, tc_spec); !r.ok()) {
        db.close();
        return failStage("Stage 6 (Insert TitleCard)", r.error().message);
    }

    const TimecodeMs seq_total_ms = seq.totalDurationMs();
    const TimecodeMs stop_frame_mid_ms = 1500 + stop_anchor_local_ms + 250;

    // Hybrid 3D DrawingScene: PlayerRing + ArrowPath + RulerMeasure + Turf Keying
    const PitchModel pitch = PitchModel::createFifa105x68();
    telestration::SceneGraph sg;
    sg.scene().id = "scene_sample_3d";
    sg.scene().mode = telestration::DrawMode::Hybrid3D;
    sg.scene().turf_key_enabled = true;
    sg.scene().turf_params = detected_turf;

    auto ring = std::make_unique<telestration::PlayerRingObject>();
    ring->id = "sample_ring";
    sg.addObject(std::move(ring));

    auto arrow = std::make_unique<telestration::ArrowPathObject>();
    arrow->id = "sample_arrow";
    sg.addObject(std::move(arrow));

    auto ruler = std::make_unique<telestration::RulerMeasureObject>();
    ruler->id = "sample_ruler";
    sg.addObject(std::move(ruler));

    OffscreenRenderContext rctx;
    rctx.media_paths[media_id] = video_path;
    rctx.scenes_by_id["scene_sample_3d"] = &sg;
    rctx.homography_img_to_pitch["scene_sample_3d"] = solved_H_img_to_pitch;
    rctx.homography_edit_width = info.width;
    rctx.homography_edit_height = info.height;
    rctx.pitch_model = &pitch;
    rctx.project_dir = project_dir;
    rctx.assets_dir = paths.assetsDir();
    rctx.hw_caps = hw;
    rctx.show_burnout_timecode = true;
    rctx.burnout_label = "Replaylark";

    std::string render_encoder = "none";
    int64_t render_mp4_bytes = 0;
    {
        OffscreenRenderer offscreen;
        if (auto r = offscreen.initialize(shaders, out_w, out_h); !r.ok()) {
            db.close();
            return failStage("Stage 6 (OffscreenRenderer Init)", r.error().message);
        }

        VideoEncoderConfig enc_cfg;
        enc_cfg.output_path = render_mp4_path;
        enc_cfg.width = out_w;
        enc_cfg.height = out_h;
        enc_cfg.fps_num = out_fps;
        enc_cfg.fps_den = 1;
        enc_cfg.video_bitrate_bps = (out_h >= 1080) ? 8000000 : 4000000;
        enc_cfg.container = VideoContainer::Mp4;
        enc_cfg.codec_pref = VideoCodecPreference::AutoH264;
        enc_cfg.preferred_encoder = opts.force_cpu ? "libopenh264" : "auto";
        enc_cfg.include_audio = false;
        enc_cfg.hw_caps = hw;

        VideoEncoder encoder;
        if (auto r = encoder.open(enc_cfg); !r.ok()) {
            offscreen.shutdown();
            db.close();
            return failStage("Stage 6 (VideoEncoder Open)", r.error().message);
        }
        render_encoder = encoder.activeVideoEncoderName();

        const int64_t total_out_frames = std::max<int64_t>(
            1,
            (seq_total_ms * static_cast<int64_t>(out_fps) + 999) / 1000
        );
        std::vector<uint8_t> frame_rgba;
        for (int64_t f = 0; f < total_out_frames; ++f) {
            const TimecodeMs t_ms = (f * 1000) / static_cast<int64_t>(out_fps);
            if (auto r = offscreen.renderFrameRgba(seq, t_ms, rctx, frame_rgba); !r.ok()) {
                encoder.abort();
                offscreen.shutdown();
                db.close();
                return failStage("Stage 6 (Render Frame)", r.error().message);
            }
            if (auto r = encoder.pushVideoFrameRgba(frame_rgba.data(), out_w * 4, f); !r.ok()) {
                encoder.abort();
                offscreen.shutdown();
                db.close();
                return failStage("Stage 6 (Encode Frame)", r.error().message);
            }
        }

        if (auto r = encoder.finalize(); !r.ok()) {
            offscreen.shutdown();
            db.close();
            return failStage("Stage 6 (Encoder Finalize)", r.error().message);
        }

        if (auto r = offscreen.renderSingleFrameToImage(
                seq, stop_frame_mid_ms, rctx, composited_png_path
            ); !r.ok()) {
            offscreen.shutdown();
            db.close();
            return failStage("Stage 6 (Composited PNG)", r.error().message);
        }
        offscreen.shutdown();

        const auto out_probe = MediaProbe::probe(render_mp4_path);
        const TimecodeMs min_expected_dur_ms = effective_slice_ms + 1500;
        if (!out_probe.ok() ||
            out_probe.value().width != out_w ||
            out_probe.value().height != out_h ||
            out_probe.value().file_size_bytes <= 1024 ||
            out_probe.value().duration_ms < min_expected_dur_ms) {
            db.close();
            return failStage(
                "Stage 6 (Render MP4 Probe)",
                out_probe.ok()
                    ? ("Unexpected render.mp4: " + std::to_string(out_probe.value().width) + "x" +
                       std::to_string(out_probe.value().height) + " dur=" +
                       std::to_string(out_probe.value().duration_ms) + "ms (expected >= " +
                       std::to_string(min_expected_dur_ms) + "ms) bytes=" +
                       std::to_string(out_probe.value().file_size_bytes))
                    : out_probe.error().message
            );
        }
        render_mp4_bytes = out_probe.value().file_size_bytes;

        const uintmax_t png_bytes = std::filesystem::exists(composited_png_path, ec)
            ? std::filesystem::file_size(composited_png_path, ec)
            : 0;
        if (png_bytes <= 1024) {
            db.close();
            return failStage("Stage 6 (Composited PNG)", "frame_composited.png missing or too small");
        }

        rep.encoder = shortenEncoderLabel(render_encoder);
        console.writeLine(
            "  [Stage 6] NLE & Render: PASS (mp4=" +
            std::to_string(out_probe.value().width) + "x" +
            std::to_string(out_probe.value().height) + " " +
            std::to_string(out_probe.value().duration_ms) + "ms " +
            std::to_string(render_mp4_bytes / 1024) + "KB encoder=" + rep.encoder +
            " png=" + std::to_string(png_bytes / 1024) + "KB)"
        );
    }

    // =========================================================================
    // Stage 7 - Auto A4 PDF Tactical Report
    // =========================================================================
    const std::filesystem::path report_pdf_path = work_dir / L"report.pdf";
    size_t pdf_bytes = 0;
    {
        auto agg_res = ReportDataAggregator::aggregateFromDatabase(db);
        if (!agg_res.ok()) {
            db.close();
            return failStage("Stage 7 (Report Aggregator)", agg_res.error().message);
        }
        ReportDataModel rep_model = std::move(agg_res.value());
        rep_model.match.title = "Tactical Verification - " + rep.filename;
        rep_model.match.home_team = "Home";
        rep_model.match.away_team = "Away";

        // Ensure every VideoFrame item targets our composited stop-frame timestamp.
        if (rep_model.items.empty()) {
            ReportItem fallback_item;
            fallback_item.id = "sample_pdf_item_1";
            fallback_item.kind = ReportItemKind::VideoFrame;
            fallback_item.title = "Composited 3D Stop-Frame";
            fallback_item.category = "Attacking";
            fallback_item.sentiment_flag = SentimentFlag::Positive;
            fallback_item.timestamp_label = ReportDataAggregator::formatTimestamp(slice_start_ms);
            fallback_item.notes = "Real-footage Hybrid 3D telestration + Turf Keying frame.";
            fallback_item.timeline_ms = stop_frame_mid_ms;
            rep_model.items.push_back(std::move(fallback_item));
        } else {
            for (auto& item : rep_model.items) {
                if (item.kind == ReportItemKind::VideoFrame) {
                    item.timeline_ms = stop_frame_mid_ms;
                }
            }
        }

        PdfReportConfig pdf_cfg;
        pdf_cfg.report_id = "sample_report_" + stem;
        pdf_cfg.output_language = "en";
        pdf_cfg.template_id = "minimalist_light";
        pdf_cfg.layout = StoryboardLayout::TwoPerPage;
        pdf_cfg.include_summary_charts = true;
        pdf_cfg.include_timestamps = true;
        pdf_cfg.include_qr = true;
        pdf_cfg.assets_dir = paths.assetsDir();
        pdf_cfg.locales_dir = paths.localesDir();
        pdf_cfg.project_dir = project_dir;
        pdf_cfg.snapshot_options.snapshot_cache_dir = work_dir / L"report_snapshots";

        OffscreenRenderer pdf_offscreen;
        if (auto r = pdf_offscreen.initialize(shaders, 960, 540); !r.ok()) {
            db.close();
            return failStage("Stage 7 (PDF Offscreen Init)", r.error().message);
        }

        // Pre-render the real composited frame once for ReportSnapshotter.
        std::vector<uint8_t> cached_snap_rgba;
        const bool snap_rendered = pdf_offscreen.renderFrameRgba(
            seq, stop_frame_mid_ms, rctx, cached_snap_rgba
        ).ok();
        pdf_offscreen.shutdown();

        if (!snap_rendered || cached_snap_rgba.size() != 960u * 540u * 4u) {
            db.close();
            return failStage("Stage 7 (PDF Snapshot Render)", "Failed to render 960x540 snapshot");
        }

        pdf_cfg.snapshot_options.video_frame_provider = [&](
            const ReportItem&,
            int sw,
            int sh,
            std::vector<uint8_t>& out_rgba
        ) -> bool {
            if (sw != 960 || sh != 540) {
                return false;
            }
            out_rgba = cached_snap_rgba;
            return true;
        };

        // Explicit ReportSnapshotter verification on item 0.
        const auto snap_res = ReportSnapshotter::captureItemSnapshot(
            rep_model.items[0],
            rep_model,
            pdf_cfg.snapshot_options
        );
        if (!snap_res.ok() || snap_res.value().jpeg_bytes.empty() ||
            snap_res.value().used_offline_placeholder) {
            db.close();
            return failStage(
                "Stage 7 (ReportSnapshotter)",
                snap_res.ok() ? "Snapshot fell back to offline placeholder" : snap_res.error().message
            );
        }

        const auto pdf_res = PdfReportWriter::generatePdf(
            rep_model,
            pdf_cfg,
            report_pdf_path,
            &db
        );
        if (!pdf_res.ok()) {
            db.close();
            return failStage("Stage 7 (PdfReportWriter)", pdf_res.error().message);
        }

        bool magic_ok = false;
        if (std::filesystem::exists(report_pdf_path, ec)) {
            pdf_bytes = static_cast<size_t>(std::filesystem::file_size(report_pdf_path, ec));
            std::ifstream pifs(report_pdf_path, std::ios::binary);
            char magic[5] = {};
            if (pifs.read(magic, 5)) {
                magic_ok = (std::string(magic, 5) == "%PDF-");
            }
        }
        if (!magic_ok || pdf_bytes <= 10240) {
            db.close();
            return failStage(
                "Stage 7 (PDF Verify)",
                "Invalid PDF header or size <= 10 KB (" + std::to_string(pdf_bytes) + " bytes)"
            );
        }

        console.writeLine(
            "  [Stage 7] A4 PDF Report: PASS (pages=" +
            std::to_string(pdf_res.value().page_count) +
            " bytes=" + std::to_string(pdf_bytes) + ")"
        );
    }

    db.close();

    // Optional --keep-artifacts copy
    if (!opts.keep_artifacts_dir.empty()) {
        const std::filesystem::path dst_dir =
            opts.keep_artifacts_dir / PortablePaths::utf8ToWide(stem);
        std::filesystem::create_directories(dst_dir, ec);
        const std::pair<std::filesystem::path, std::wstring> artifacts[] = {
            {render_mp4_path, L"render.mp4"},
            {composited_png_path, L"frame_composited.png"},
            {xml_path, L"sportscode.xml"},
            {report_pdf_path, L"report.pdf"}
        };
        for (const auto& [src, name] : artifacts) {
            if (std::filesystem::exists(src, ec)) {
                std::filesystem::copy_file(
                    src,
                    dst_dir / name,
                    std::filesystem::copy_options::overwrite_existing,
                    ec
                );
            }
        }
    }

    {
        char sz[48] = {};
        std::snprintf(
            sz,
            sizeof(sz),
            "%.1fM/%.0fK",
            static_cast<double>(render_mp4_bytes) / (1024.0 * 1024.0),
            static_cast<double>(pdf_bytes) / 1024.0
        );
        rep.mp4_pdf = sz;
    }

    rep.elapsed_sec = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - video_t0
    ).count();
    rep.peak_ram_mb = queryPeakWorkingSetMb();
    rep.passed = true;
    return rep;
}

} // namespace

int runSamplesSelfTest(
    const PortablePaths& paths,
    const SamplesSelfTestOptions& opts
) {
    SamplesConsole console;
    const auto suite_t0 = std::chrono::steady_clock::now();

    SamplesSelfTestOptions effective_opts = opts;
    effective_opts.slice_sec = std::clamp(opts.slice_sec, 2, 30);

    const std::filesystem::path target =
        effective_opts.explicit_target_path
            ? effective_opts.target_path
            : (paths.masterRoot() / L"samples");

    std::error_code ec;
    if (!std::filesystem::exists(target, ec)) {
        const std::string target_utf8 = PortablePaths::wideToUtf8(target.wstring());
        if (effective_opts.explicit_target_path) {
            console.writeLine("[FAIL] Path not found: " + target_utf8);
            Logger::error("[self-test-samples] Path not found: {}", target_utf8);
            return 2;
        }
        console.writeLine("[SKIP] No sample videos found in " + target_utf8);
        Logger::info("[self-test-samples] Skipped (missing default samples dir): {}", target_utf8);
        return 0;
    }

    std::vector<std::filesystem::path> videos;
    if (std::filesystem::is_regular_file(target, ec)) {
        if (isSupportedVideoExtension(target)) {
            videos.push_back(target);
        }
    } else if (std::filesystem::is_directory(target, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(target, ec)) {
            if (ec) {
                break;
            }
            if (entry.is_regular_file(ec) && isSupportedVideoExtension(entry.path())) {
                videos.push_back(entry.path());
            }
        }
        std::sort(
            videos.begin(),
            videos.end(),
            [](const std::filesystem::path& a, const std::filesystem::path& b) {
                return toLowerAscii(PortablePaths::wideToUtf8(a.filename().wstring())) <
                       toLowerAscii(PortablePaths::wideToUtf8(b.filename().wstring()));
            }
        );
    }

    if (videos.empty()) {
        const std::string target_utf8 = PortablePaths::wideToUtf8(target.wstring());
        console.writeLine("[SKIP] No sample videos found in " + target_utf8);
        Logger::info("[self-test-samples] Skipped (0 supported videos in {})", target_utf8);
        return 0;
    }

    const HardwareCapabilities hw = detectHardware(effective_opts.force_cpu);

    console.writeLine("========================================================================");
    console.writeLine(
        "Replaylark --self-test-samples (mode=" +
        std::string(effective_opts.force_cpu ? "force-cpu" : "auto") +
        ", slice=" + std::to_string(effective_opts.slice_sec) +
        "s, videos=" + std::to_string(videos.size()) +
        ", gpu=" + hw.selected_gpu.name + ")"
    );
    console.writeLine("========================================================================");

    // Create shared hidden OpenGL 3.3 Core context + ShaderLibrary for Stages 6 & 7.
    GlContextManager gl_ctx;
    WindowRect hidden_rect{0, 0, 320, 180, false};
    const auto gl_res = gl_ctx.initialize(hidden_rect, "Replaylark Samples Self-Test", true);
    if (!gl_res.ok()) {
        console.writeLine("[FAIL] Failed to initialize OpenGL 3.3 Core context: " + gl_res.error().message);
        return 1;
    }

    ShaderLibrary shaders;
    shaders.initialize(paths.assetsDir() / L"shaders");

    const std::filesystem::path temp_root =
        resolveTempBaseDir() /
        (L"Replaylark_SamplesTest_" + std::to_wstring(::GetCurrentProcessId()));
    std::filesystem::remove_all(temp_root, ec);
    std::filesystem::create_directories(temp_root, ec);

    std::vector<SampleVideoReport> reports;
    reports.reserve(videos.size());
    bool all_passed = true;

    for (size_t i = 0; i < videos.size(); ++i) {
        const std::filesystem::path work_dir =
            temp_root / (L"video_" + std::to_wstring(i));
        SampleVideoReport rep = runSingleVideoPipeline(
            videos[i],
            work_dir,
            paths,
            hw,
            effective_opts,
            shaders,
            console
        );
        if (!rep.passed) {
            all_passed = false;
        }
        reports.push_back(std::move(rep));
        std::filesystem::remove_all(work_dir, ec);
    }

    shaders.clear();
    gl_ctx.shutdown();

    // Always clean up temp_root on exit (requested artifacts were already copied to --keep-artifacts).
    std::filesystem::remove_all(temp_root, ec);

    const double total_sec = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - suite_t0
    ).count();

    console.writeLine("");
    console.writeLine("==========================================================================================================================================");
    console.writeLine(
        "Replaylark --self-test-samples Summary (mode=" +
        std::string(effective_opts.force_cpu ? "force-cpu" : "auto") +
        ", slice=" + std::to_string(effective_opts.slice_sec) + "s)"
    );
    console.writeLine("------------------------------------------------------------------------------------------------------------------------------------------");
    console.writeLine(
        "File               | Container/Codec | Res/FPS        | Decoder | Encoder     | Turf HSV          | Tracking              | MP4/PDF     | Time(s) | Peak RAM(MB) | Status"
    );
    console.writeLine("------------------------------------------------------------------------------------------------------------------------------------------");

    for (const auto& r : reports) {
        char row[512] = {};
        std::snprintf(
            row,
            sizeof(row),
            "%-18s | %-15s | %-14s | %-7s | %-11s | %-17s | %-21s | %-11s | %7.2f | %12.1f | %s",
            truncateCell(r.filename, 18).c_str(),
            truncateCell(r.container_codec, 15).c_str(),
            truncateCell(r.res_fps, 14).c_str(),
            truncateCell(r.decoder, 7).c_str(),
            truncateCell(r.encoder, 11).c_str(),
            truncateCell(r.turf_hsv, 17).c_str(),
            truncateCell(r.tracking, 21).c_str(),
            truncateCell(r.mp4_pdf, 11).c_str(),
            r.elapsed_sec,
            r.peak_ram_mb,
            r.passed ? "PASS" : "FAIL"
        );
        console.writeLine(row);
    }

    console.writeLine("------------------------------------------------------------------------------------------------------------------------------------------");
    {
        char footer[256] = {};
        std::snprintf(
            footer,
            sizeof(footer),
            "TOTAL: %zu/%zu videos passed | Elapsed: %.2fs | Peak RAM: %.1f MB | Overall: %s",
            static_cast<size_t>(std::count_if(
                reports.begin(),
                reports.end(),
                [](const SampleVideoReport& r) { return r.passed; }
            )),
            reports.size(),
            total_sec,
            queryPeakWorkingSetMb(),
            all_passed ? "PASS" : "FAIL"
        );
        console.writeLine(footer);
    }
    if (!all_passed) {
        for (const auto& r : reports) {
            if (!r.passed) {
                console.writeLine(
                    "FAILURE DETAIL: " + r.filename + " -> " + r.failed_stage + ": " + r.error_message
                );
            }
        }
    }
    console.writeLine("==========================================================================================================================================");

    return all_passed ? 0 : 1;
}

} // namespace replaylark
