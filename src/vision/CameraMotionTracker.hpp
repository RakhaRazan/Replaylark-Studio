#pragma once

#include "core/ThreadPool.hpp"
#include "core/Types.hpp"
#include "data/ProjectDatabase.hpp"

#include <opencv2/core.hpp>

#include <cstdint>
#include <functional>
#include <future>
#include <stop_token>
#include <string>
#include <vector>

namespace replaylark::vision {

struct CameraMotionConfig {
    int max_corners = 240;
    double quality_level = 0.01;
    double min_distance_px = 12.0;
    int min_inliers = 12;
    double ransac_reproj_thresh_px = 2.5;
    double max_scale_jump = 0.15;
    double max_shear_jump = 0.12;
    int pyr_win_size = 21;
    int pyr_max_level = 3;
};

struct CameraTrackFrameResult {
    int64_t frame_index = 0;
    TimecodeMs time_ms = 0;
    Mat3x3 image_to_pitch = Mat3x3::identity();
    Mat3x3 pitch_to_image = Mat3x3::identity();
    int tracked_points = 0;
    int inlier_count = 0;
    double confidence = 0.0;
    bool drift_flagged = false;
    std::string drift_reason;
};

class CameraMotionTracker {
public:
    explicit CameraMotionTracker(CameraMotionConfig config = {});

    void reset(
        const cv::Mat& anchor_frame_bgr,
        const Mat3x3& anchor_H_img_to_pitch,
        int64_t anchor_frame_index = 0,
        TimecodeMs anchor_time_ms = 0
    );

    CameraTrackFrameResult trackNextFrame(
        const cv::Mat& frame_bgr,
        int64_t frame_index,
        TimecodeMs time_ms,
        const cv::Mat& optional_turf_mask = cv::Mat()
    );

    bool isInitialized() const noexcept { return initialized_; }
    const Mat3x3& currentImageToPitch() const noexcept { return current_H_img_to_pitch_; }
    const Mat3x3& currentPitchToImage() const noexcept { return current_H_pitch_to_img_; }

    // Background execution via ThreadPool (cancellable via std::stop_token)
    // with optional persistence into ProjectDatabase (homography_keyframes).
    static std::future<std::vector<CameraTrackFrameResult>> trackSequenceAsync(
        ThreadPool& pool,
        std::stop_token stop_token,
        std::function<bool(int64_t, cv::Mat&, TimecodeMs&)> frame_provider,
        int64_t start_frame,
        int64_t end_frame,
        const Mat3x3& anchor_H_img_to_pitch,
        CameraMotionConfig config = {},
        const std::string& scene_id = "",
        const std::string& pitch_id = "fifa_105x68",
        ProjectDatabase* optional_db = nullptr,
        std::function<void(int64_t, int64_t)> progress_cb = nullptr
    );

    static Result<void> persistKeyframes(
        ProjectDatabase& db,
        const std::string& scene_id,
        const std::string& pitch_id,
        const std::vector<CameraTrackFrameResult>& results
    );

    static cv::Mat buildFieldFeatureMask(
        const cv::Mat& frame_bgr,
        const cv::Mat& optional_turf_mask = cv::Mat()
    );

private:
    static cv::Mat toGray(const cv::Mat& frame_bgr);
    bool validateDeltaHomography(
        const cv::Mat& delta_H,
        std::string& out_reason
    ) const;

    CameraMotionConfig config_;
    bool initialized_ = false;
    cv::Mat prev_gray_;
    cv::Mat prev_bgr_;
    Mat3x3 current_H_img_to_pitch_ = Mat3x3::identity();
    Mat3x3 current_H_pitch_to_img_ = Mat3x3::identity();
    int64_t last_frame_index_ = 0;
    TimecodeMs last_time_ms_ = 0;
};

} // namespace replaylark::vision
