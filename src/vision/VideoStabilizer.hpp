#pragma once

#include "core/BackgroundJobManager.hpp"
#include "core/Types.hpp"

#include <nlohmann/json.hpp>
#include <opencv2/core.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace replaylark::vision {

enum class StabMode : int {
    FootballPan = 0,
    GaussianSmooth = 1,
    TripodLock = 2
};

inline const char* stabModeToString(StabMode m) noexcept {
    switch (m) {
        case StabMode::FootballPan: return "football_pan";
        case StabMode::GaussianSmooth: return "gaussian_smooth";
        case StabMode::TripodLock: return "tripod_lock";
    }
    return "football_pan";
}

inline StabMode stabModeFromString(const std::string& s) noexcept {
    if (s == "gaussian_smooth") return StabMode::GaussianSmooth;
    if (s == "tripod_lock") return StabMode::TripodLock;
    return StabMode::FootballPan;
}

struct StabilizationSettings {
    bool enabled = false;
    StabMode mode = StabMode::FootballPan;
    int smoothing_frames = 20;     // [5..60]
    float max_zoom_cap = 1.12f;    // [1.00..1.25] (112% default)
    float zoom_speed = 0.15f;      // [0.05..0.50] (% per frame)
    float max_shift_norm = 0.18f;  // max shift correction relative to frame dim
    float max_angle_deg = 8.0f;    // max rotational correction in degrees

    void clamp() noexcept;
    nlohmann::json toJson() const;
    static StabilizationSettings fromJson(const nlohmann::json& j);
};

// Compact 32-byte per-frame motion record (Pass 1 output, persisted in SQLite).
struct StabFrameMotion {
    int64_t frame_index = 0;
    int64_t pts_ms = 0;
    float dx = 0.0f;      // normalized to frame width
    float dy = 0.0f;      // normalized to frame height
    float da = 0.0f;      // radians
    float log_ds = 0.0f;  // log(scale)
    uint16_t inliers = 0;
    float confidence = 0.0f;
};

struct StabFrameCorrection {
    int64_t frame_index = 0;
    int64_t pts_ms = 0;
    float cdx = 0.0f;  // normalized X correction
    float cdy = 0.0f;  // normalized Y correction
    float cda = 0.0f;  // rotation correction (radians)
    float zoom = 1.0f; // uniform border-free zoom [1.0, max_zoom_cap]
};

struct StabTrajectory {
    std::vector<StabFrameCorrection> corrections;
    StabilizationSettings settings;
    double avg_confidence = 0.0;
    double rms_jitter_before = 0.0;
    double rms_jitter_after = 0.0;
    double pass2_elapsed_ms = 0.0;

    bool empty() const noexcept { return corrections.empty(); }

    // O(1) / O(log N) lookup returning aspect-ratio-corrected 3x3 UV matrix (36 bytes)
    // for zero-VRAM GLSL 3.30 Core playback (u_stab_uv_matrix).
    Mat3x3 uvMatrixForFrame(int64_t frame_index, int width, int height) const noexcept;
    Mat3x3 uvMatrixForPtsMs(int64_t pts_ms, int width, int height) const noexcept;

    // CPU fallback 2x3 pixel affine matrix for cv::warpAffine(..., INTER_CUBIC, BORDER_REPLICATE).
    cv::Mat pixelAffineForFrame(int64_t frame_index, int width, int height) const;
    cv::Mat pixelAffineForPtsMs(int64_t pts_ms, int width, int height) const;

    static Mat3x3 makeUvMatrix(const StabFrameCorrection& corr, int width, int height) noexcept;
    static cv::Mat makePixelAffine(const StabFrameCorrection& corr, int width, int height);
};

// 100% MIT C++20 + OpenCV (Apache 2.0) + LGPL FFmpeg decode 2-Pass Sideline Football Stabilizer.
// ZERO GPL libvidstab / vidstabdetect / vidstabtransform usage!
class VideoStabilizer {
public:
    // Pass 1: Background luma motion estimation from an FFmpeg-decoded video file.
    // Extracts Y plane directly (zero RGB conversion) and downscales to 640x360 (or 480x270 on <=2 cores).
    static Result<std::vector<StabFrameMotion>> analyzeVideoFile(
        const std::filesystem::path& media_path,
        int64_t start_ms = 0,
        int64_t end_ms = -1,
        core::JobContext* job_ctx = nullptr
    );

    // Pass 1: Motion estimation from a generic frame provider (used by unit tests & synthetic self-test).
    // Provider returns false at EOF; if out_gray is empty on a valid frame, records 0-confidence and advances.
    static Result<std::vector<StabFrameMotion>> analyzeFromProvider(
        int64_t total_frames_hint,
        const std::function<bool(int64_t frame_idx, cv::Mat& out_gray, int64_t& out_pts_ms, cv::Mat& out_optional_bgr)>& provider,
        core::JobContext* job_ctx = nullptr
    );

    // Pass 2: < 5 ms CPU trajectory smoothing + exact 4-corner border-free zoom + max_zoom_cap backoff.
    static StabTrajectory computeTrajectory(
        const std::vector<StabFrameMotion>& motion,
        const StabilizationSettings& settings,
        int width = 1280,
        int height = 720
    );

    // Exact 4-corner inverse projection check: returns max(2*|u_c|, 2*|v_c|) across all 4 output corners.
    // Value <= 1.0 guarantees all 4 corners lie strictly inside source [0, 1]^2 (zero black borders).
    static float maxCornerExtent(
        float cdx,
        float cdy,
        float cda,
        float zoom,
        float aspect_ratio
    ) noexcept;
};

} // namespace replaylark::vision
