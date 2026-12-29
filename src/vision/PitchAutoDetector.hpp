#pragma once

#include "vision/HomographySolver.hpp"
#include "vision/PitchModel.hpp"

#include <opencv2/core.hpp>

#include <cstdint>
#include <filesystem>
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

// Optional Phase 7 ONNX DirectML/CPU pitch keypoint initializer for pitch_keypoints_lite.onnx.
std::shared_ptr<IPitchKeypointInitializer> createOnnxPitchKeypointInitializer(
    const std::filesystem::path& model_path,
    bool prefer_directml = true,
    uint32_t physical_cores = 4
);

struct AutoPitchProposal {
    std::vector<PointCorrespondence> correspondences;
    HomographyResult homography;
    double confidence = 0.0;
    std::string source = "classical_hough";
};

class PitchAutoDetector {
public:
    void setExternalInitializer(std::shared_ptr<IPitchKeypointInitializer> initializer);

    // Wires or refreshes optional <models_dir>/pitch_keypoints_lite.onnx initializer.
    // Falls back seamlessly to classical Hough when absent or invalid.
    bool configureOnnxKeypointsModel(
        const std::filesystem::path& models_dir,
        bool prefer_directml = true,
        uint32_t physical_cores = 4
    );

    // Releases ONNX keypoint session to free VRAM immediately.
    void unloadOnnxKeypointsModel() noexcept;

    bool hasExternalInitializer() const noexcept { return external_initializer_ != nullptr; }

    // Proposes initial pitch calibration points using optional ONNX keypoints first,
    // then green pitch convex mask + Canny + Probabilistic Hough Lines + intersection clustering.
    // Returns std::nullopt cleanly when camera angle/lighting is too noisy.
    std::optional<AutoPitchProposal> detect(
        const cv::Mat& frame_bgr,
        const PitchModel& pitch
    ) const;

private:
    std::shared_ptr<IPitchKeypointInitializer> external_initializer_;
};

} // namespace replaylark::vision
