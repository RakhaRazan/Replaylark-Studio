#include "vision/CameraMotionTracker.hpp"

#include "vision/HomographySolver.hpp"
#include "vision/TurfSegmentation.hpp"

#include <opencv2/calib3d.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/video/tracking.hpp>

#include <algorithm>
#include <cmath>

namespace replaylark::vision {

namespace {

bool cvMatToMat3x3(const cv::Mat& m, Mat3x3& out) noexcept {
    if (m.empty() || m.rows != 3 || m.cols != 3) {
        return false;
    }
    cv::Mat m64;
    if (m.type() != CV_64F) {
        m.convertTo(m64, CV_64F);
    } else {
        m64 = m;
    }
    double s = m64.at<double>(2, 2);
    if (!std::isfinite(s) || std::abs(s) < 1e-12) {
        s = 1.0;
    }
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            const double v = m64.at<double>(r, c) / s;
            if (!std::isfinite(v)) {
                return false;
            }
            out.m[static_cast<size_t>(r * 3 + c)] = static_cast<float>(v);
        }
    }
    return true;
}

} // namespace

CameraMotionTracker::CameraMotionTracker(CameraMotionConfig config)
    : config_(config) {}

cv::Mat CameraMotionTracker::toGray(const cv::Mat& frame_bgr) {
    if (frame_bgr.empty()) {
        return cv::Mat();
    }
    if (frame_bgr.channels() == 1) {
        return frame_bgr.clone();
    }
    cv::Mat gray;
    cv::cvtColor(frame_bgr, gray, cv::COLOR_BGR2GRAY);
    return gray;
}

cv::Mat CameraMotionTracker::buildFieldFeatureMask(
    const cv::Mat& frame_bgr,
    const cv::Mat& optional_turf_mask
) {
    cv::Mat mask;
    if (!optional_turf_mask.empty() &&
        optional_turf_mask.size() == frame_bgr.size() &&
        optional_turf_mask.type() == CV_8UC1) {
        mask = optional_turf_mask.clone();
    } else if (frame_bgr.channels() == 3) {
        const TurfHsvParams turf = TurfSegmentation::estimateFromFrame(frame_bgr);
        mask = TurfSegmentation::buildTurfMask(frame_bgr, turf);
    }

    if (mask.empty()) {
        return cv::Mat();
    }

    // Slightly dilate turf mask so white pitch lines adjacent to grass are kept as
    // high-contrast Shi-Tomasi corners while interior player blobs stay excluded.
    const cv::Mat k = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(7, 7));
    cv::dilate(mask, mask, k);

    const double coverage =
        static_cast<double>(cv::countNonZero(mask)) /
        static_cast<double>(std::max(1, mask.rows * mask.cols));
    if (coverage < 0.08) {
        // Fallback to full frame if scene has very little green turf.
        return cv::Mat();
    }
    return mask;
}

void CameraMotionTracker::reset(
    const cv::Mat& anchor_frame_bgr,
    const Mat3x3& anchor_H_img_to_pitch,
    int64_t anchor_frame_index,
    TimecodeMs anchor_time_ms
) {
    prev_bgr_ = anchor_frame_bgr.clone();
    prev_gray_ = toGray(anchor_frame_bgr);
    current_H_img_to_pitch_ = anchor_H_img_to_pitch;
    const auto inv = HomographySolver::invert(anchor_H_img_to_pitch);
    current_H_pitch_to_img_ = inv.value_or(Mat3x3::identity());
    last_frame_index_ = anchor_frame_index;
    last_time_ms_ = anchor_time_ms;
    initialized_ = !prev_gray_.empty();
}

bool CameraMotionTracker::validateDeltaHomography(
    const cv::Mat& delta_H,
    std::string& out_reason
) const {
    if (delta_H.empty() || delta_H.rows != 3 || delta_H.cols != 3) {
        out_reason = "empty_delta_homography";
        return false;
    }

    cv::Mat h64;
    delta_H.convertTo(h64, CV_64F);
    const double h22 = h64.at<double>(2, 2);
    if (!std::isfinite(h22) || std::abs(h22) < 1e-9) {
        out_reason = "degenerate_h22";
        return false;
    }
    h64 /= h22;

    const double det = cv::determinant(h64);
    if (!std::isfinite(det) || det <= 0.1 || det >= 10.0) {
        out_reason = "degenerate_determinant";
        return false;
    }

    // Inspect singular values of upper-left 2x2 submatrix to reject scale/shear jumps.
    cv::Mat A = h64(cv::Rect(0, 0, 2, 2)).clone();
    cv::Mat w;
    cv::SVD::compute(A, w, cv::SVD::NO_UV);
    const double s1 = w.at<double>(0, 0);
    const double s2 = w.at<double>(1, 0);
    if (!std::isfinite(s1) || !std::isfinite(s2)) {
        out_reason = "non_finite_svd";
        return false;
    }
    if (std::abs(s1 - 1.0) > config_.max_scale_jump ||
        std::abs(s2 - 1.0) > config_.max_scale_jump) {
        out_reason = "excessive_scale_jump";
        return false;
    }
    if (std::abs(s1 - s2) > config_.max_shear_jump) {
        out_reason = "excessive_shear_jump";
        return false;
    }
    return true;
}

CameraTrackFrameResult CameraMotionTracker::trackNextFrame(
    const cv::Mat& frame_bgr,
    int64_t frame_index,
    TimecodeMs time_ms,
    const cv::Mat& optional_turf_mask
) {
    CameraTrackFrameResult res;
    res.frame_index = frame_index;
    res.time_ms = time_ms;
    res.image_to_pitch = current_H_img_to_pitch_;
    res.pitch_to_image = current_H_pitch_to_img_;

    if (!initialized_ || frame_bgr.empty()) {
        res.drift_flagged = true;
        res.drift_reason = "tracker_not_initialized_or_empty_frame";
        return res;
    }

    cv::Mat curr_gray = toGray(frame_bgr);
    if (curr_gray.size() != prev_gray_.size()) {
        res.drift_flagged = true;
        res.drift_reason = "frame_resolution_mismatch";
        return res;
    }

    // 1. Sample Shi-Tomasi corners on pitch/field features (excluding player blobs).
    const cv::Mat feature_mask = buildFieldFeatureMask(prev_bgr_, optional_turf_mask);
    std::vector<cv::Point2f> prev_pts;
    cv::goodFeaturesToTrack(
        prev_gray_,
        prev_pts,
        config_.max_corners,
        config_.quality_level,
        config_.min_distance_px,
        feature_mask,
        3,
        false,
        0.04
    );

    if (static_cast<int>(prev_pts.size()) < config_.min_inliers) {
        res.drift_flagged = true;
        res.drift_reason = "insufficient_field_corners";
        return res;
    }

    // 2. Track corners via sparse pyramidal Lucas-Kanade optical flow.
    std::vector<cv::Point2f> curr_pts;
    std::vector<uint8_t> status;
    std::vector<float> err;
    cv::calcOpticalFlowPyrLK(
        prev_gray_,
        curr_gray,
        prev_pts,
        curr_pts,
        status,
        err,
        cv::Size(config_.pyr_win_size, config_.pyr_win_size),
        config_.pyr_max_level,
        cv::TermCriteria(cv::TermCriteria::COUNT | cv::TermCriteria::EPS, 30, 0.01)
    );

    std::vector<cv::Point2f> good_prev;
    std::vector<cv::Point2f> good_curr;
    good_prev.reserve(prev_pts.size());
    good_curr.reserve(prev_pts.size());

    for (size_t i = 0; i < status.size(); ++i) {
        if (status[i] != 0 && err[i] < 25.0f) {
            if (curr_pts[i].x >= 0.0f && curr_pts[i].x < static_cast<float>(curr_gray.cols) &&
                curr_pts[i].y >= 0.0f && curr_pts[i].y < static_cast<float>(curr_gray.rows)) {
                good_prev.push_back(prev_pts[i]);
                good_curr.push_back(curr_pts[i]);
            }
        }
    }

    res.tracked_points = static_cast<int>(good_curr.size());
    if (res.tracked_points < config_.min_inliers) {
        res.drift_flagged = true;
        res.drift_reason = "insufficient_lk_tracks";
        return res;
    }

    // 3. Estimate incremental delta homography (prev_px -> curr_px) via RANSAC.
    cv::Mat inlier_mask;
    cv::Mat delta_H = cv::findHomography(
        good_prev,
        good_curr,
        cv::RANSAC,
        config_.ransac_reproj_thresh_px,
        inlier_mask
    );

    int inliers = 0;
    if (!inlier_mask.empty()) {
        for (int i = 0; i < inlier_mask.rows; ++i) {
            if (inlier_mask.at<uchar>(i, 0) != 0) {
                ++inliers;
            }
        }
    }
    res.inlier_count = inliers;

    // 4. Drift Guard: reject < min_inliers (default 12) or excessive scale/shear jump.
    if (inliers < config_.min_inliers) {
        res.drift_flagged = true;
        res.drift_reason = "inliers_below_drift_guard_threshold";
        return res;
    }

    std::string guard_reason;
    if (!validateDeltaHomography(delta_H, guard_reason)) {
        res.drift_flagged = true;
        res.drift_reason = guard_reason;
        return res;
    }

    // 5. Chain homography: H_t = H_{t-1} * delta_H^{-1}.
    Mat3x3 delta_mat;
    if (!cvMatToMat3x3(delta_H, delta_mat)) {
        res.drift_flagged = true;
        res.drift_reason = "invalid_delta_matrix";
        return res;
    }

    const auto delta_inv_opt = HomographySolver::invert(delta_mat);
    if (!delta_inv_opt.has_value()) {
        res.drift_flagged = true;
        res.drift_reason = "delta_inversion_failed";
        return res;
    }

    const Mat3x3 next_H_i2p = HomographySolver::multiply(current_H_img_to_pitch_, *delta_inv_opt);
    const Mat3x3 next_H_p2i = HomographySolver::multiply(delta_mat, current_H_pitch_to_img_);

    current_H_img_to_pitch_ = next_H_i2p;
    current_H_pitch_to_img_ = next_H_p2i;
    prev_gray_ = std::move(curr_gray);
    prev_bgr_ = frame_bgr.clone();
    last_frame_index_ = frame_index;
    last_time_ms_ = time_ms;

    res.image_to_pitch = current_H_img_to_pitch_;
    res.pitch_to_image = current_H_pitch_to_img_;
    res.confidence = std::clamp(
        static_cast<double>(inliers) / static_cast<double>(std::max(1, res.tracked_points)),
        0.0,
        1.0
    );
    res.drift_flagged = false;
    return res;
}

Result<void> CameraMotionTracker::persistKeyframes(
    ProjectDatabase& db,
    const std::string& scene_id,
    const std::string& pitch_id,
    const std::vector<CameraTrackFrameResult>& results
) {
    if (!db.isOpen() || scene_id.empty()) {
        return Result<void>::failure(
            ErrorCode::InvalidArgument,
            "Database is closed or scene_id is empty"
        );
    }

    for (const auto& r : results) {
        if (r.drift_flagged) {
            continue;
        }
        HomographyKeyframeRow row;
        row.id = scene_id + "_kf_" + std::to_string(r.frame_index);
        row.scene_id = scene_id;
        row.time_ms = r.time_ms;
        row.matrix_json = HomographySolver::toJson(r.image_to_pitch);
        row.pitch_id = pitch_id;
        row.confidence = r.confidence;
        row.source = "opencv_flow";

        const auto up_res = db.upsertHomographyKeyframe(row);
        if (!up_res.ok()) {
            return up_res;
        }
    }
    return Result<void>::success();
}

std::future<std::vector<CameraTrackFrameResult>> CameraMotionTracker::trackSequenceAsync(
    ThreadPool& pool,
    std::stop_token stop_token,
    std::function<bool(int64_t, cv::Mat&, TimecodeMs&)> frame_provider,
    int64_t start_frame,
    int64_t end_frame,
    const Mat3x3& anchor_H_img_to_pitch,
    CameraMotionConfig config,
    const std::string& scene_id,
    const std::string& pitch_id,
    ProjectDatabase* optional_db,
    std::function<void(int64_t, int64_t)> progress_cb
) {
    return pool.submit([
        stop_token,
        frame_provider = std::move(frame_provider),
        start_frame,
        end_frame,
        anchor_H_img_to_pitch,
        config,
        scene_id,
        pitch_id,
        optional_db,
        progress_cb = std::move(progress_cb)
    ]() -> std::vector<CameraTrackFrameResult> {
        std::vector<CameraTrackFrameResult> out;
        if (end_frame < start_frame || !frame_provider) {
            return out;
        }

        CameraMotionTracker tracker(config);
        cv::Mat frame;
        TimecodeMs t_ms = 0;

        if (stop_token.stop_requested() || !frame_provider(start_frame, frame, t_ms) || frame.empty()) {
            return out;
        }

        tracker.reset(frame, anchor_H_img_to_pitch, start_frame, t_ms);

        CameraTrackFrameResult anchor_res;
        anchor_res.frame_index = start_frame;
        anchor_res.time_ms = t_ms;
        anchor_res.image_to_pitch = tracker.currentImageToPitch();
        anchor_res.pitch_to_image = tracker.currentPitchToImage();
        anchor_res.confidence = 1.0;
        anchor_res.drift_flagged = false;
        out.push_back(anchor_res);

        const int64_t total = end_frame - start_frame + 1;
        if (progress_cb) {
            progress_cb(1, total);
        }

        for (int64_t f = start_frame + 1; f <= end_frame; ++f) {
            if (stop_token.stop_requested()) {
                break;
            }
            cv::Mat next_frame;
            TimecodeMs next_ms = 0;
            if (!frame_provider(f, next_frame, next_ms) || next_frame.empty()) {
                break;
            }
            auto r = tracker.trackNextFrame(next_frame, f, next_ms);
            out.push_back(std::move(r));
            if (progress_cb) {
                progress_cb(f - start_frame + 1, total);
            }
        }

        if (optional_db != nullptr && optional_db->isOpen() && !scene_id.empty()) {
            (void)persistKeyframes(*optional_db, scene_id, pitch_id, out);
        }

        return out;
    });
}

} // namespace replaylark::vision
