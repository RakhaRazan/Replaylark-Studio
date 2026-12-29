#pragma once

#include "vision/HomographySolver.hpp"
#include "vision/PitchModel.hpp"

#include <opencv2/core.hpp>

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace replaylark::vision {

// Pluggable hook for Phase 7 optional ONNX DirectML keypoint initialization.
class IPitchKeypointInitializer {
public:
    virtual ~IPitchKeypointInitializer() = default;

    virtual std::optional<std::vector<PointCorrespondence>> detectKeypoints(
        const cv::Mat& frame_bgr,
        const PitchModel& pitch
    ) = 0;

    virtual const char* backendName() const noexcept = 0;
};

struct AutoPitchProposal {
    std::vector<PointCorrespondence> correspondences;
    HomographyResult homography;
    double confidence = 0.0;
    std::string source = "classical_hough";
};

class PitchAutoDetector {
public:
    void setExternalInitializer(std::shared_ptr<IPitchKeypointInitializer> initializer);

    // Proposes initial pitch calibration points using green pitch convex mask +
    // Canny + Probabilistic Hough Lines + intersection clustering.
    // Returns std::nullopt cleanly when camera angle/lighting is too noisy.
    std::optional<AutoPitchProposal> detect(
        const cv::Mat& frame_bgr,
        const PitchModel& pitch
    ) const;

private:
    std::shared_ptr<IPitchKeypointInitializer> external_initializer_;
};

} // namespace replaylark::vision
