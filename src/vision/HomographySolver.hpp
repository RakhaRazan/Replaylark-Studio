#pragma once

#include "core/Types.hpp"

#include <optional>
#include <string>
#include <vector>

namespace replaylark::vision {

struct PointCorrespondence {
    Vec2 image_px;
    Vec2 pitch_m;
};

struct HomographyResult {
    Mat3x3 image_to_pitch = Mat3x3::identity();
    Mat3x3 pitch_to_image = Mat3x3::identity();
    double reprojection_error_px = 0.0;
    int inlier_count = 0;
    double determinant = 1.0;
};

class HomographySolver {
public:
    static Result<HomographyResult> solve(
        const std::vector<PointCorrespondence>& correspondences,
        double ransac_reproj_thresh_px = 3.0
    );

    static std::optional<Vec2> projectPoint(const Mat3x3& H, Vec2 pt) noexcept;
    static std::optional<Vec2> imageToPitch(const Mat3x3& H_img_to_pitch, Vec2 px) noexcept;
    static std::optional<Vec2> pitchToImage(const Mat3x3& H_pitch_to_img, Vec2 meters) noexcept;

    static double computeReprojectionErrorPx(
        const Mat3x3& H_pitch_to_img,
        const std::vector<PointCorrespondence>& correspondences
    ) noexcept;

    // Scales an image-to-pitch homography from (from_w, from_h) to (to_w, to_h)
    // with zero mathematical accuracy loss.
    static Mat3x3 scaleHomographyForResolution(
        const Mat3x3& H_img_to_pitch,
        int from_w,
        int from_h,
        int to_w,
        int to_h
    ) noexcept;

    // Scales a pitch-to-image homography from (from_w, from_h) to (to_w, to_h).
    static Mat3x3 scalePitchToImageForResolution(
        const Mat3x3& H_pitch_to_img,
        int from_w,
        int from_h,
        int to_w,
        int to_h
    ) noexcept;

    static std::optional<Mat3x3> invert(const Mat3x3& H) noexcept;
    static Mat3x3 multiply(const Mat3x3& A, const Mat3x3& B) noexcept;

    static std::string toJson(const Mat3x3& H);
    static std::optional<Mat3x3> fromJson(const std::string& json_str);

private:
    static bool hasValidNonCollinearPoints(
        const std::vector<Vec2>& pts,
        double min_triangle_area
    ) noexcept;
};

} // namespace replaylark::vision
