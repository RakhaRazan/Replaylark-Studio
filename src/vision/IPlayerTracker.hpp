#pragma once

#include "core/Types.hpp"

#include <opencv2/core.hpp>

#include <cstdint>
#include <string>

namespace replaylark::vision {

enum class TrackerBackendKind : int {
    ClassicalOpenCV = 0,
    DirectMLOnnx = 1
};

class IPlayerTracker {
public:
    virtual ~IPlayerTracker() = default;

    virtual Result<void> init(const cv::Mat& frame_bgr, const RectF& roi_px) = 0;
    virtual bool update(const cv::Mat& frame_bgr, RectF& out_roi_px, float& out_conf) = 0;
    virtual void reset() = 0;

    virtual bool supportsMultiObject() const noexcept = 0;
    virtual uint32_t vramEstimateMb() const noexcept = 0;
    virtual std::string backendName() const = 0;
    virtual TrackerBackendKind backendKind() const noexcept = 0;
};

} // namespace replaylark::vision
