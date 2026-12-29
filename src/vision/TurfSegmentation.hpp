#pragma once

#include "core/Types.hpp"
#include "vision/PitchModel.hpp"

#include <opencv2/core.hpp>

namespace replaylark::vision {

// OpenCV HSV ranges: H in [0, 180], S in [0, 255], V in [0, 255].
struct TurfHsvParams {
    float h_min = 30.0f;
    float h_max = 88.0f;
    float s_min = 35.0f;
    float s_max = 255.0f;
    float v_min = 35.0f;
    float v_max = 255.0f;
    float feather = 0.04f;
    float key_strength = 0.90f;

    // Normalized [0, 1] shader uniform values for pitch_turf_key.frag
    // (docs/CONTRACTS.md Section 4.1).
    Vec3 shaderHueRange() const noexcept {
        return Vec3{
            h_min / 180.0f,
            h_max / 180.0f,
            feather
        };
    }

    Vec2 shaderSatMinMax() const noexcept {
        return Vec2{s_min / 255.0f, s_max / 255.0f};
    }

    Vec2 shaderValMinMax() const noexcept {
        return Vec2{v_min / 255.0f, v_max / 255.0f};
    }

    void clamp() noexcept;
};

class TurfSegmentation {
public:
    // Samples the calibrated pitch interior in HSV space to auto-estimate
    // (h_min, h_max, s_min, v_min) for sunny grass, floodlights, or worn turf.
    static TurfHsvParams estimateFromPitchInterior(
        const cv::Mat& frame_bgr,
        const Mat3x3& H_pitch_to_img,
        const PitchModel& pitch
    );

    // Uncalibrated fallback: estimates grass bounds from the full frame.
    static TurfHsvParams estimateFromFrame(const cv::Mat& frame_bgr);

    // Manual slider override helper (clamped safely to valid HSV bounds).
    static TurfHsvParams applyManualOverride(
        const TurfHsvParams& base,
        float h_min,
        float h_max,
        float s_min,
        float v_min,
        float feather = 0.04f,
        float key_strength = 0.90f
    ) noexcept;

    // Generates a CV_8UC1 turf matte (255 = grass, 0 = players/lines/background).
    static cv::Mat buildTurfMask(
        const cv::Mat& frame_bgr,
        const TurfHsvParams& params
    );

private:
    static TurfHsvParams estimateFromMaskedHsv(
        const cv::Mat& hsv,
        const cv::Mat& sample_mask
    );
};

} // namespace replaylark::vision
