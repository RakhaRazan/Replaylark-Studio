#pragma once

#include "vision/IPlayerTracker.hpp"

#include <opencv2/core.hpp>

#if defined(__has_include)
#if __has_include(<opencv2/tracking.hpp>)
#define REPLAYLARK_HAS_OPENCV_CONTRIB_TRACKING 1
#include <opencv2/tracking.hpp>
#else
#define REPLAYLARK_HAS_OPENCV_CONTRIB_TRACKING 0
#endif
#else
#define REPLAYLARK_HAS_OPENCV_CONTRIB_TRACKING 0
#endif

#include <cstdint>
#include <string>

namespace replaylark::vision {

enum class ClassicalTrackerAlgorithm : int {
    CSRT = 0,
    KCF = 1,
    LkTemplateFallback = 2
};

// 0-VRAM classical CPU player tracker operating strictly on a clamped
// local search ROI (<= 256x256) around the player for 2015-era CPUs.
class ClassicalTracker final : public IPlayerTracker {
public:
    static constexpr int kMaxSearchWindowSize = 256;

    explicit ClassicalTracker(
        ClassicalTrackerAlgorithm algorithm = ClassicalTrackerAlgorithm::KCF
    );
    ~ClassicalTracker() override = default;

    Result<void> init(const cv::Mat& frame_bgr, const RectF& roi_px) override;
    bool update(const cv::Mat& frame_bgr, RectF& out_roi_px, float& out_conf) override;
    void reset() override;

    bool supportsMultiObject() const noexcept override { return false; }
    uint32_t vramEstimateMb() const noexcept override { return 0; }
    std::string backendName() const override;
    TrackerBackendKind backendKind() const noexcept override {
        return TrackerBackendKind::ClassicalOpenCV;
    }

    ClassicalTrackerAlgorithm activeAlgorithm() const noexcept { return active_algo_; }
    cv::Rect currentSearchWindow() const noexcept { return search_window_; }

private:
    static cv::Rect computeClampedSearchWindow(
        const cv::Size& frame_size,
        const RectF& roi_px
    ) noexcept;

    static cv::Rect clampRectToBounds(const RectF& roi, const cv::Size& bounds) noexcept;

    bool initInternalBackend(const cv::Mat& crop_bgr, const cv::Rect& local_roi);
    bool updateLkTemplate(const cv::Mat& crop_bgr, cv::Rect& io_local_roi, float& out_conf);
    float computeTemplateConfidence(const cv::Mat& frame_bgr, const cv::Rect& box) const;

    ClassicalTrackerAlgorithm requested_algo_ = ClassicalTrackerAlgorithm::KCF;
    ClassicalTrackerAlgorithm active_algo_ = ClassicalTrackerAlgorithm::LkTemplateFallback;
    bool initialized_ = false;

    cv::Rect search_window_;
    RectF current_roi_px_;
    cv::Mat template_gray_;
    cv::Mat prev_crop_gray_;
    cv::Rect prev_local_roi_;

#if REPLAYLARK_HAS_OPENCV_CONTRIB_TRACKING
    cv::Ptr<cv::Tracker> cv_tracker_;
#endif
};

} // namespace replaylark::vision
