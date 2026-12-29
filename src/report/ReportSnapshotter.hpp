#pragma once

#include "core/Types.hpp"
#include "report/ReportDataAggregator.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace replaylark::report {

struct SnapshotOptions {
    int width = 960;
    int height = 540;
    int jpeg_quality = 88;
    std::filesystem::path snapshot_cache_dir; // e.g. <project_dir>/report_snapshots/
    std::string offline_placeholder_text = "Video source offline - frame preview unavailable";

    // Optional callback to render a video/telestration ReportItem into top-down RGBA8 (width * height * 4).
    // Typically backed by OffscreenRenderer::renderFrameRgba(...) when a GPU context is available.
    std::function<bool(
        const ReportItem& item,
        int width,
        int height,
        std::vector<uint8_t>& out_rgba
    )> video_frame_provider;
};

struct CapturedSnapshot {
    std::vector<uint8_t> jpeg_bytes;
    std::filesystem::path cached_file_path;
    int width = 0;
    int height = 0;
    bool used_offline_placeholder = false;
};

class ReportSnapshotter {
public:
    // Captures a single 960x540 JPEG snapshot for a ReportItem.
    // - Board2dKeyframe items render via BoardAnimator::renderFrameToRgba (0 VRAM).
    // - VideoFrame items invoke options.video_frame_provider, falling back cleanly to a
    //   neutral offline placeholder graphic if source video media is unavailable.
    static Result<CapturedSnapshot> captureItemSnapshot(
        const ReportItem& item,
        const ReportDataModel& model,
        const SnapshotOptions& options
    );

    // Removes temporary snapshot files created inside cache_dir.
    static void cleanupSnapshots(const std::filesystem::path& cache_dir) noexcept;

private:
    static void renderOfflinePlaceholderRgba(
        int width,
        int height,
        const std::string& title,
        const std::string& notice,
        std::vector<uint8_t>& out_rgba
    );

    static Result<std::vector<uint8_t>> encodeRgbaToJpeg(
        const std::vector<uint8_t>& rgba,
        int width,
        int height,
        int quality
    );
};

} // namespace replaylark::report
