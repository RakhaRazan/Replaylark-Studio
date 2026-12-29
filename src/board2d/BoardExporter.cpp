#include "board2d/BoardExporter.hpp"
#include "core/PortablePaths.hpp"
#include "render/VideoEncoder.hpp"

#include <nlohmann/json.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <vector>

namespace replaylark::board2d {

Result<std::string> BoardExporter::insertIntoTimeline(
    const BoardDocument& doc,
    timeline::SequenceModel& sequence_model,
    timeline::TimelineOperations& timeline_ops,
    TimecodeMs insert_ms
) {
    timeline::TimelineStrip strip;
    strip.id = sequence_model.generateUniqueStripId("board2d");
    strip.sequence_id = sequence_model.metadata().id;
    strip.type = timeline::StripType::Board2d;
    strip.track_index = timeline::kTrackVideo;
    strip.timeline_start_ms = std::max<TimecodeMs>(0, insert_ms);
    strip.timeline_duration_ms = std::max<TimecodeMs>(
        BoardDocument::kMinStepDurationMs,
        doc.totalDurationMs()
    );
    strip.board2d_id = doc.id;
    strip.payload_json = nlohmann::json{
        {"board2d_doc_id", doc.id},
        {"board2d_name", doc.name}
    }.dump();

    return timeline_ops.insertStrip(std::move(strip), "Insert 2D Board into Timeline");
}

Result<void> BoardExporter::renderFrameToRgba(
    const BoardDocument& doc,
    TimecodeMs time_ms,
    int width,
    int height,
    std::vector<uint8_t>& out_rgba,
    bool show_caption
) {
    const BoardFrameState state = BoardAnimator::evaluateAt(doc, time_ms);
    return BoardAnimator::renderFrameToRgba(state, width, height, out_rgba, show_caption);
}

Result<void> BoardExporter::exportToMp4(
    const BoardDocument& doc,
    const std::filesystem::path& out_path,
    int width,
    int height,
    int fps,
    const HardwareCapabilities& hw_caps,
    const std::string& preferred_encoder
) {
    if (out_path.empty()) {
        return Result<void>::failure(ErrorCode::InvalidArgument, "Output MP4 path is empty");
    }
    const int safe_w = std::max(64, (width / 2) * 2);
    const int safe_h = std::max(64, (height / 2) * 2);
    const int safe_fps = std::clamp(fps, 15, 60);

    render::VideoEncoderConfig cfg;
    cfg.output_path = out_path;
    cfg.width = safe_w;
    cfg.height = safe_h;
    cfg.fps_num = safe_fps;
    cfg.fps_den = 1;
    cfg.video_bitrate_bps = (safe_w >= 1920) ? 8000000 : 5000000;
    cfg.container = render::VideoContainer::Mp4;
    cfg.codec_pref = render::VideoCodecPreference::H264;
    cfg.preferred_encoder = preferred_encoder;
    cfg.include_audio = false;
    cfg.hw_caps = hw_caps;

    render::VideoEncoder encoder;
    auto open_res = encoder.open(cfg);
    if (!open_res.ok()) {
        return open_res;
    }

    const TimecodeMs total_ms = std::max<TimecodeMs>(
        BoardDocument::kMinStepDurationMs,
        doc.totalDurationMs()
    );
    const int64_t total_frames = std::max<int64_t>(
        1,
        static_cast<int64_t>(std::ceil((static_cast<double>(total_ms) / 1000.0) * static_cast<double>(safe_fps)))
    );

    std::vector<uint8_t> rgba_buf;
    for (int64_t f = 0; f < total_frames; ++f) {
        const TimecodeMs t_ms = static_cast<TimecodeMs>(
            (static_cast<double>(f) * 1000.0) / static_cast<double>(safe_fps)
        );
        auto r_res = renderFrameToRgba(doc, t_ms, safe_w, safe_h, rgba_buf, true);
        if (!r_res.ok()) {
            encoder.abort();
            return r_res;
        }
        auto p_res = encoder.pushVideoFrameRgba(rgba_buf.data(), safe_w * 4, f);
        if (!p_res.ok()) {
            encoder.abort();
            return p_res;
        }
    }

    return encoder.finalize();
}

Result<void> BoardExporter::exportKeyframeToPng(
    const BoardDocument& doc,
    size_t step_index,
    const std::filesystem::path& out_path,
    int width,
    int height
) {
    if (out_path.empty()) {
        return Result<void>::failure(ErrorCode::InvalidArgument, "Output PNG path is empty");
    }
    const int safe_w = std::max(64, width);
    const int safe_h = std::max(64, height);

    const BoardFrameState state = BoardAnimator::evaluateStep(doc, step_index);
    std::vector<uint8_t> rgba;
    auto render_res = BoardAnimator::renderFrameToRgba(state, safe_w, safe_h, rgba, true);
    if (!render_res.ok()) {
        return render_res;
    }

    cv::Mat rgba_mat(safe_h, safe_w, CV_8UC4, rgba.data());
    cv::Mat bgra_mat;
    cv::cvtColor(rgba_mat, bgra_mat, cv::COLOR_RGBA2BGRA);

    std::vector<uint8_t> encoded;
    if (!cv::imencode(".png", bgra_mat, encoded) || encoded.empty()) {
        return Result<void>::failure(ErrorCode::IoError, "Failed to encode 2D board PNG");
    }

    std::error_code ec;
    if (out_path.has_parent_path()) {
        std::filesystem::create_directories(out_path.parent_path(), ec);
    }

    const std::filesystem::path tmp_path = out_path.wstring() + L".tmp";
    {
        std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return Result<void>::failure(ErrorCode::IoError, "Failed to open temporary PNG file");
        }
        ofs.write(reinterpret_cast<const char*>(encoded.data()), static_cast<std::streamsize>(encoded.size()));
        ofs.flush();
        if (!ofs.good()) {
            ofs.close();
            std::filesystem::remove(tmp_path, ec);
            return Result<void>::failure(ErrorCode::IoError, "Failed to write temporary PNG file");
        }
    }

    const auto move_res = PortablePaths::atomicMoveFile(tmp_path, out_path);
    if (!move_res.ok()) {
        std::filesystem::remove(tmp_path, ec);
        return move_res;
    }

    return Result<void>::success();
}

} // namespace replaylark::board2d
