#include "vision/ClassicalTracker.hpp"

#include <opencv2/imgproc.hpp>
#include <opencv2/video/tracking.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

namespace replaylark::vision {

ClassicalTracker::ClassicalTracker(ClassicalTrackerAlgorithm algorithm)
    : requested_algo_(algorithm) {}

std::string ClassicalTracker::backendName() const {
    switch (active_algo_) {
        case ClassicalTrackerAlgorithm::CSRT:
            return "classical_opencv_csrt";
        case ClassicalTrackerAlgorithm::KCF:
            return "classical_opencv_kcf";
        case ClassicalTrackerAlgorithm::LkTemplateFallback:
            return "classical_opencv_lk_template";
    }
    return "classical_opencv_lk_template";
}

void ClassicalTracker::reset() {
    initialized_ = false;
    search_window_ = cv::Rect();
    current_roi_px_ = RectF{};
    template_gray_.release();
    prev_crop_gray_.release();
    prev_local_roi_ = cv::Rect();
#if REPLAYLARK_HAS_OPENCV_CONTRIB_TRACKING
    cv_tracker_.release();
#endif
}

cv::Rect ClassicalTracker::clampRectToBounds(
    const RectF& roi,
    const cv::Size& bounds
) noexcept {
    if (bounds.width <= 0 || bounds.height <= 0) {
        return cv::Rect();
    }
    const int x = std::clamp(static_cast<int>(std::floor(roi.x)), 0, bounds.width - 1);
    const int y = std::clamp(static_cast<int>(std::floor(roi.y)), 0, bounds.height - 1);
    const int w = std::clamp(static_cast<int>(std::ceil(roi.w)), 2, bounds.width - x);
    const int h = std::clamp(static_cast<int>(std::ceil(roi.h)), 2, bounds.height - y);
    return cv::Rect(x, y, w, h);
}

cv::Rect ClassicalTracker::computeClampedSearchWindow(
    const cv::Size& frame_size,
    const RectF& roi_px
) noexcept {
    const int win_w = std::min(kMaxSearchWindowSize, frame_size.width);
    const int win_h = std::min(kMaxSearchWindowSize, frame_size.height);

    const float cx = roi_px.x + 0.5f * roi_px.w;
    const float cy = roi_px.y + 0.5f * roi_px.h;

    int x0 = static_cast<int>(std::lround(cx)) - win_w / 2;
    int y0 = static_cast<int>(std::lround(cy)) - win_h / 2;
    x0 = std::clamp(x0, 0, std::max(0, frame_size.width - win_w));
    y0 = std::clamp(y0, 0, std::max(0, frame_size.height - win_h));

    return cv::Rect(x0, y0, win_w, win_h);
}

bool ClassicalTracker::initInternalBackend(
    const cv::Mat& crop_bgr,
    const cv::Rect& local_roi
) {
    if (crop_bgr.empty() || local_roi.width < 2 || local_roi.height < 2) {
        return false;
    }

    cv::Mat crop_gray;
    if (crop_bgr.channels() == 1) {
        crop_gray = crop_bgr.clone();
    } else {
        cv::cvtColor(crop_bgr, crop_gray, cv::COLOR_BGR2GRAY);
    }

    prev_crop_gray_ = crop_gray;
    prev_local_roi_ = local_roi;

#if REPLAYLARK_HAS_OPENCV_CONTRIB_TRACKING
    cv_tracker_.release();
    if (requested_algo_ == ClassicalTrackerAlgorithm::CSRT) {
        try {
            cv_tracker_ = cv::TrackerCSRT::create();
            if (cv_tracker_) {
                cv_tracker_->init(crop_bgr, local_roi);
                active_algo_ = ClassicalTrackerAlgorithm::CSRT;
                return true;
            }
        } catch (...) {
            cv_tracker_.release();
        }
    } else if (requested_algo_ == ClassicalTrackerAlgorithm::KCF) {
        try {
            cv_tracker_ = cv::TrackerKCF::create();
            if (cv_tracker_) {
                cv_tracker_->init(crop_bgr, local_roi);
                active_algo_ = ClassicalTrackerAlgorithm::KCF;
                return true;
            }
        } catch (...) {
            cv_tracker_.release();
        }
    }
#endif

    // Automatic LK / Template-ROI fallback.
    active_algo_ = ClassicalTrackerAlgorithm::LkTemplateFallback;
    return true;
}

Result<void> ClassicalTracker::init(const cv::Mat& frame_bgr, const RectF& roi_px) {
    reset();

    if (frame_bgr.empty() || frame_bgr.cols < 8 || frame_bgr.rows < 8) {
        return Result<void>::failure(
            ErrorCode::InvalidArgument,
            "Cannot initialize ClassicalTracker on empty or tiny frame"
        );
    }
    if (roi_px.w < 4.0f || roi_px.h < 4.0f) {
        return Result<void>::failure(
            ErrorCode::InvalidArgument,
            "Player ROI must be at least 4x4 pixels"
        );
    }

    const cv::Rect clamped_full = clampRectToBounds(roi_px, frame_bgr.size());
    current_roi_px_ = RectF{
        static_cast<float>(clamped_full.x),
        static_cast<float>(clamped_full.y),
        static_cast<float>(clamped_full.width),
        static_cast<float>(clamped_full.height)
    };

    search_window_ = computeClampedSearchWindow(frame_bgr.size(), current_roi_px_);
    const cv::Mat crop_bgr = frame_bgr(search_window_);

    const RectF local_f{
        current_roi_px_.x - static_cast<float>(search_window_.x),
        current_roi_px_.y - static_cast<float>(search_window_.y),
        current_roi_px_.w,
        current_roi_px_.h
    };
    const cv::Rect local_roi = clampRectToBounds(local_f, crop_bgr.size());

    // Save initial appearance patch for template matching & confidence scoring.
    cv::Mat patch = frame_bgr(clamped_full);
    if (patch.channels() == 1) {
        template_gray_ = patch.clone();
    } else {
        cv::cvtColor(patch, template_gray_, cv::COLOR_BGR2GRAY);
    }

    if (!initInternalBackend(crop_bgr, local_roi)) {
        reset();
        return Result<void>::failure(
            ErrorCode::InternalError,
            "Failed to initialize classical tracker backend"
        );
    }

    initialized_ = true;
    return Result<void>::success();
}

float ClassicalTracker::computeTemplateConfidence(
    const cv::Mat& frame_bgr,
    const cv::Rect& box
) const {
    if (template_gray_.empty() || frame_bgr.empty() || box.width < 2 || box.height < 2) {
        return 0.0f;
    }
    const cv::Rect safe_box = box & cv::Rect(0, 0, frame_bgr.cols, frame_bgr.rows);
    if (safe_box.width < 2 || safe_box.height < 2) {
        return 0.0f;
    }

    cv::Mat patch_gray;
    const cv::Mat patch = frame_bgr(safe_box);
    if (patch.channels() == 1) {
        patch_gray = patch;
    } else {
        cv::cvtColor(patch, patch_gray, cv::COLOR_BGR2GRAY);
    }

    cv::Mat resized;
    if (patch_gray.size() != template_gray_.size()) {
        cv::resize(patch_gray, resized, template_gray_.size(), 0.0, 0.0, cv::INTER_LINEAR);
    } else {
        resized = patch_gray;
    }

    cv::Mat corr;
    cv::matchTemplate(resized, template_gray_, corr, cv::TM_CCOEFF_NORMED);
    const float raw = corr.empty() ? 0.0f : corr.at<float>(0, 0);
    if (!std::isfinite(raw)) {
        return 0.0f;
    }
    return std::clamp(0.5f * (raw + 1.0f), 0.0f, 1.0f);
}

bool ClassicalTracker::updateLkTemplate(
    const cv::Mat& crop_bgr,
    cv::Rect& io_local_roi,
    float& out_conf
) {
    cv::Mat curr_gray;
    if (crop_bgr.channels() == 1) {
        curr_gray = crop_bgr;
    } else {
        cv::cvtColor(crop_bgr, curr_gray, cv::COLOR_BGR2GRAY);
    }

    // 1. Try normalized template match inside the clamped <=256x256 search crop.
    cv::Rect best_box = io_local_roi;
    float best_corr = 0.0f;

    if (!template_gray_.empty() &&
        template_gray_.cols <= curr_gray.cols &&
        template_gray_.rows <= curr_gray.rows) {
        cv::Mat res;
        cv::matchTemplate(curr_gray, template_gray_, res, cv::TM_CCOEFF_NORMED);
        double max_val = 0.0;
        cv::Point max_loc;
        cv::minMaxLoc(res, nullptr, &max_val, nullptr, &max_loc);
        if (std::isfinite(max_val)) {
            best_corr = static_cast<float>(std::clamp(0.5 * (max_val + 1.0), 0.0, 1.0));
            best_box = cv::Rect(
                max_loc.x,
                max_loc.y,
                template_gray_.cols,
                template_gray_.rows
            );
        }
    }

    // 2. Refine/validate with sparse LK optical flow over previous ROI grid.
    if (!prev_crop_gray_.empty() && prev_crop_gray_.size() == curr_gray.size()) {
        std::vector<cv::Point2f> pts;
        const int gx = 4;
        const int gy = 4;
        for (int iy = 0; iy < gy; ++iy) {
            for (int ix = 0; ix < gx; ++ix) {
                const float px = static_cast<float>(prev_local_roi_.x) +
                    (static_cast<float>(ix) + 0.5f) * static_cast<float>(prev_local_roi_.width) / static_cast<float>(gx);
                const float py = static_cast<float>(prev_local_roi_.y) +
                    (static_cast<float>(iy) + 0.5f) * static_cast<float>(prev_local_roi_.height) / static_cast<float>(gy);
                pts.emplace_back(px, py);
            }
        }

        std::vector<cv::Point2f> next_pts;
        std::vector<uint8_t> status;
        std::vector<float> err;
        cv::calcOpticalFlowPyrLK(prev_crop_gray_, curr_gray, pts, next_pts, status, err);

        std::vector<float> dxs;
        std::vector<float> dys;
        for (size_t i = 0; i < status.size(); ++i) {
            if (status[i] != 0 && err[i] < 20.0f) {
                dxs.push_back(next_pts[i].x - pts[i].x);
                dys.push_back(next_pts[i].y - pts[i].y);
            }
        }
        if (dxs.size() >= 4 && best_corr < 0.65f) {
            std::nth_element(dxs.begin(), dxs.begin() + dxs.size() / 2, dxs.end());
            std::nth_element(dys.begin(), dys.begin() + dys.size() / 2, dys.end());
            const float mdx = dxs[dxs.size() / 2];
            const float mdy = dys[dys.size() / 2];
            best_box = clampRectToBounds(
                RectF{
                    static_cast<float>(prev_local_roi_.x) + mdx,
                    static_cast<float>(prev_local_roi_.y) + mdy,
                    static_cast<float>(prev_local_roi_.width),
                    static_cast<float>(prev_local_roi_.height)
                },
                curr_gray.size()
            );
            best_corr = std::max(best_corr, 0.55f);
        }
    }

    prev_crop_gray_ = curr_gray.clone();
    prev_local_roi_ = best_box;
    io_local_roi = best_box;
    out_conf = best_corr;
    return best_corr >= 0.30f;
}

bool ClassicalTracker::update(
    const cv::Mat& frame_bgr,
    RectF& out_roi_px,
    float& out_conf
) {
    out_conf = 0.0f;
    if (!initialized_ || frame_bgr.empty()) {
        return false;
    }

    const cv::Rect frame_bounds(0, 0, frame_bgr.cols, frame_bgr.rows);
    search_window_ = search_window_ & frame_bounds;
    if (search_window_.width < 8 || search_window_.height < 8) {
        return false;
    }

    const cv::Mat crop_bgr = frame_bgr(search_window_);
    cv::Rect local_box = prev_local_roi_;
    bool tracked = false;

#if REPLAYLARK_HAS_OPENCV_CONTRIB_TRACKING
    if (cv_tracker_ && active_algo_ != ClassicalTrackerAlgorithm::LkTemplateFallback) {
        try {
            tracked = cv_tracker_->update(crop_bgr, local_box);
        } catch (...) {
            tracked = false;
        }
        if (tracked) {
            local_box = local_box & cv::Rect(0, 0, crop_bgr.cols, crop_bgr.rows);
            if (local_box.width < 2 || local_box.height < 2) {
                tracked = false;
            }
        }
    }
#endif

    if (!tracked) {
        // Fallback smoothly to LK + Template-ROI inside the same <=256x256 crop.
        tracked = updateLkTemplate(crop_bgr, local_box, out_conf);
        if (!tracked) {
            return false;
        }
    }

    const cv::Rect full_box = cv::Rect(
        search_window_.x + local_box.x,
        search_window_.y + local_box.y,
        local_box.width,
        local_box.height
    ) & frame_bounds;

    if (full_box.width < 2 || full_box.height < 2) {
        return false;
    }

    const float tpl_conf = computeTemplateConfidence(frame_bgr, full_box);
    out_conf = (out_conf > 0.0f) ? std::max(out_conf, tpl_conf) : tpl_conf;

    current_roi_px_ = RectF{
        static_cast<float>(full_box.x),
        static_cast<float>(full_box.y),
        static_cast<float>(full_box.width),
        static_cast<float>(full_box.height)
    };
    out_roi_px = current_roi_px_;
    prev_local_roi_ = local_box;

    // Re-center the <=256x256 sliding search window when player nears crop edge.
    constexpr int kEdgeMargin = 20;
    const bool near_left = (local_box.x < kEdgeMargin) && (search_window_.x > 0);
    const bool near_top = (local_box.y < kEdgeMargin) && (search_window_.y > 0);
    const bool near_right =
        (local_box.x + local_box.width > search_window_.width - kEdgeMargin) &&
        (search_window_.x + search_window_.width < frame_bgr.cols);
    const bool near_bottom =
        (local_box.y + local_box.height > search_window_.height - kEdgeMargin) &&
        (search_window_.y + search_window_.height < frame_bgr.rows);

    if (near_left || near_top || near_right || near_bottom) {
        search_window_ = computeClampedSearchWindow(frame_bgr.size(), current_roi_px_);
        const cv::Mat new_crop = frame_bgr(search_window_);
        const RectF new_local_f{
            current_roi_px_.x - static_cast<float>(search_window_.x),
            current_roi_px_.y - static_cast<float>(search_window_.y),
            current_roi_px_.w,
            current_roi_px_.h
        };
        const cv::Rect new_local = clampRectToBounds(new_local_f, new_crop.size());
        (void)initInternalBackend(new_crop, new_local);
    }

    return true;
}

} // namespace replaylark::vision
