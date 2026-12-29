#include "report/ReportSnapshotter.hpp"
#include "board2d/BoardAnimator.hpp"
#include "core/PortablePaths.hpp"

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <fstream>

namespace replaylark::report {

void ReportSnapshotter::renderOfflinePlaceholderRgba(
    int width,
    int height,
    const std::string& title,
    const std::string& notice,
    std::vector<uint8_t>& out_rgba
) {
    // Neutral studio dark card (#181A1D) in BGRA
    cv::Mat bgra(height, width, CV_8UC4, cv::Scalar(29, 26, 24, 255));

    // Subtle pitch frame outline
    const int margin_x = width / 10;
    const int margin_y = height / 8;
    const cv::Scalar line_col(75, 72, 68, 255);
    cv::rectangle(
        bgra,
        cv::Point(margin_x, margin_y),
        cv::Point(width - margin_x, height - margin_y),
        line_col,
        2,
        cv::LINE_AA
    );
    cv::line(
        bgra,
        cv::Point(width / 2, margin_y),
        cv::Point(width / 2, height - margin_y),
        line_col,
        1,
        cv::LINE_AA
    );
    cv::circle(
        bgra,
        cv::Point(width / 2, height / 2),
        std::min(width, height) / 7,
        line_col,
        1,
        cv::LINE_AA
    );

    // Centered title + offline notice
    const std::string top_txt = title.empty() ? "Replaylark Frame" : title;
    const std::string sub_txt = notice.empty()
        ? "Video source offline - frame preview unavailable"
        : notice;

    int base1 = 0;
    const cv::Size sz1 = cv::getTextSize(top_txt, cv::FONT_HERSHEY_SIMPLEX, 0.85, 2, &base1);
    cv::putText(
        bgra,
        top_txt,
        cv::Point(std::max(16, (width - sz1.width) / 2), height / 2 - 10),
        cv::FONT_HERSHEY_SIMPLEX,
        0.85,
        cv::Scalar(242, 242, 240, 255),
        2,
        cv::LINE_AA
    );

    int base2 = 0;
    const cv::Size sz2 = cv::getTextSize(sub_txt, cv::FONT_HERSHEY_SIMPLEX, 0.55, 1, &base2);
    cv::putText(
        bgra,
        sub_txt,
        cv::Point(std::max(16, (width - sz2.width) / 2), height / 2 + 26),
        cv::FONT_HERSHEY_SIMPLEX,
        0.55,
        cv::Scalar(168, 165, 160, 255),
        1,
        cv::LINE_AA
    );

    out_rgba.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u);
    cv::Mat rgba(height, width, CV_8UC4, out_rgba.data());
    cv::cvtColor(bgra, rgba, cv::COLOR_BGRA2RGBA);
}

Result<std::vector<uint8_t>> ReportSnapshotter::encodeRgbaToJpeg(
    const std::vector<uint8_t>& rgba,
    int width,
    int height,
    int quality
) {
    if (rgba.size() != static_cast<size_t>(width) * static_cast<size_t>(height) * 4u) {
        return Result<std::vector<uint8_t>>::failure(
            ErrorCode::InvalidArgument,
            "Invalid RGBA buffer size for JPEG encoding"
        );
    }

    cv::Mat rgba_mat(height, width, CV_8UC4, const_cast<uint8_t*>(rgba.data()));
    cv::Mat bgr_mat;
    cv::cvtColor(rgba_mat, bgr_mat, cv::COLOR_RGBA2BGR);

    std::vector<uint8_t> jpeg;
    const std::vector<int> params = {
        cv::IMWRITE_JPEG_QUALITY,
        std::clamp(quality, 50, 98)
    };
    if (!cv::imencode(".jpg", bgr_mat, jpeg, params) || jpeg.empty()) {
        return Result<std::vector<uint8_t>>::failure(
            ErrorCode::IoError,
            "cv::imencode(.jpg) failed"
        );
    }
    return Result<std::vector<uint8_t>>::success(std::move(jpeg));
}

Result<CapturedSnapshot> ReportSnapshotter::captureItemSnapshot(
    const ReportItem& item,
    const ReportDataModel& model,
    const SnapshotOptions& options
) {
    const int w = std::max(64, options.width);
    const int h = std::max(64, options.height);

    std::vector<uint8_t> rgba;
    bool rendered = false;
    bool used_placeholder = false;

    if (item.kind == ReportItemKind::Board2dKeyframe) {
        const auto it = model.board2d_docs.find(item.board2d_doc_id);
        if (it != model.board2d_docs.end()) {
            const board2d::BoardFrameState st =
                board2d::BoardAnimator::evaluateStep(it->second, item.board2d_step_index);
            if (board2d::BoardAnimator::renderFrameToRgba(st, w, h, rgba, false).ok() &&
                rgba.size() == static_cast<size_t>(w) * static_cast<size_t>(h) * 4u) {
                rendered = true;
            }
        }
    } else if (options.video_frame_provider) {
        if (options.video_frame_provider(item, w, h, rgba) &&
            rgba.size() == static_cast<size_t>(w) * static_cast<size_t>(h) * 4u) {
            rendered = true;
        }
    }

    if (!rendered) {
        renderOfflinePlaceholderRgba(w, h, item.title, options.offline_placeholder_text, rgba);
        used_placeholder = true;
    }

    auto jpeg_res = encodeRgbaToJpeg(rgba, w, h, options.jpeg_quality);
    // Free raw RGBA buffer immediately to keep RAM footprint minimal.
    rgba.clear();
    rgba.shrink_to_fit();

    if (!jpeg_res.ok()) {
        return Result<CapturedSnapshot>::failure(jpeg_res.error().code, jpeg_res.error().message);
    }

    CapturedSnapshot out;
    out.jpeg_bytes = std::move(jpeg_res.value());
    out.width = w;
    out.height = h;
    out.used_offline_placeholder = used_placeholder;

    // Optional cache write under <project_dir>/report_snapshots/
    if (!options.snapshot_cache_dir.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(options.snapshot_cache_dir, ec);
        const std::wstring safe_stem = PortablePaths::sanitizeNtfsFilename(
            PortablePaths::utf8ToWide(item.id.empty() ? "snapshot" : item.id)
        );
        const std::filesystem::path file_path = options.snapshot_cache_dir / (safe_stem + L".jpg");
        std::ofstream ofs(file_path, std::ios::binary | std::ios::trunc);
        if (ofs.is_open()) {
            ofs.write(
                reinterpret_cast<const char*>(out.jpeg_bytes.data()),
                static_cast<std::streamsize>(out.jpeg_bytes.size())
            );
            ofs.flush();
            if (ofs.good()) {
                out.cached_file_path = file_path;
            }
        }
    }

    return Result<CapturedSnapshot>::success(std::move(out));
}

void ReportSnapshotter::cleanupSnapshots(const std::filesystem::path& cache_dir) noexcept {
    if (cache_dir.empty()) {
        return;
    }
    std::error_code ec;
    if (std::filesystem::exists(cache_dir, ec)) {
        std::filesystem::remove_all(cache_dir, ec);
    }
}

} // namespace replaylark::report
