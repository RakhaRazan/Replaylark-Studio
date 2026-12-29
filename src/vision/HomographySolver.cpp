#include "vision/HomographySolver.hpp"

#include <nlohmann/json.hpp>
#include <opencv2/calib3d.hpp>
#include <opencv2/core.hpp>

#include <cmath>
#include <limits>

namespace replaylark::vision {

namespace {

cv::Mat mat3x3ToCv64(const Mat3x3& H) {
    cv::Mat m(3, 3, CV_64F);
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            m.at<double>(r, c) = static_cast<double>(H.m[static_cast<size_t>(r * 3 + c)]);
        }
    }
    return m;
}

bool cv64ToMat3x3(const cv::Mat& m, Mat3x3& out) noexcept {
    if (m.empty() || m.rows != 3 || m.cols != 3 || m.type() != CV_64F) {
        return false;
    }
    double scale = m.at<double>(2, 2);
    if (!std::isfinite(scale) || std::abs(scale) < 1e-12) {
        scale = 1.0;
    }
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            const double val = m.at<double>(r, c) / scale;
            if (!std::isfinite(val)) {
                return false;
            }
            out.m[static_cast<size_t>(r * 3 + c)] = static_cast<float>(val);
        }
    }
    return true;
}

double triangleArea2(Vec2 a, Vec2 b, Vec2 c) noexcept {
    const double abx = static_cast<double>(b.x) - static_cast<double>(a.x);
    const double aby = static_cast<double>(b.y) - static_cast<double>(a.y);
    const double acx = static_cast<double>(c.x) - static_cast<double>(a.x);
    const double acy = static_cast<double>(c.y) - static_cast<double>(a.y);
    return std::abs(abx * acy - aby * acx);
}

} // namespace

bool HomographySolver::hasValidNonCollinearPoints(
    const std::vector<Vec2>& pts,
    double min_triangle_area
) noexcept {
    const size_t n = pts.size();
    if (n < 4) {
        return false;
    }

    // For exact 4-point calibration, no 3 of the 4 points may be collinear.
    if (n == 4) {
        const size_t triples[4][3] = {
            {0, 1, 2}, {0, 1, 3}, {0, 2, 3}, {1, 2, 3}
        };
        for (const auto& t : triples) {
            if (0.5 * triangleArea2(pts[t[0]], pts[t[1]], pts[t[2]]) < min_triangle_area) {
                return false;
            }
        }
        return true;
    }

    // For >4 points, ensure at least 4 points span non-degenerate 2D area.
    int good_triples = 0;
    for (size_t i = 0; i < n; ++i) {
        for (size_t j = i + 1; j < n; ++j) {
            for (size_t k = j + 1; k < n; ++k) {
                if (0.5 * triangleArea2(pts[i], pts[j], pts[k]) >= min_triangle_area) {
                    ++good_triples;
                    if (good_triples >= 2) {
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

Result<HomographyResult> HomographySolver::solve(
    const std::vector<PointCorrespondence>& correspondences,
    double ransac_reproj_thresh_px
) {
    if (correspondences.size() < 4) {
        return Result<HomographyResult>::failure(
            ErrorCode::InvalidArgument,
            "At least 4 point correspondences are required for homography"
        );
    }

    std::vector<Vec2> img_vec;
    std::vector<Vec2> pitch_vec;
    img_vec.reserve(correspondences.size());
    pitch_vec.reserve(correspondences.size());

    std::vector<cv::Point2d> cv_img;
    std::vector<cv::Point2d> cv_pitch;
    cv_img.reserve(correspondences.size());
    cv_pitch.reserve(correspondences.size());

    for (const auto& c : correspondences) {
        if (!std::isfinite(c.image_px.x) || !std::isfinite(c.image_px.y) ||
            !std::isfinite(c.pitch_m.x) || !std::isfinite(c.pitch_m.y)) {
            return Result<HomographyResult>::failure(
                ErrorCode::InvalidArgument,
                "Point correspondences contain non-finite coordinates"
            );
        }
        img_vec.push_back(c.image_px);
        pitch_vec.push_back(c.pitch_m);
        cv_img.emplace_back(static_cast<double>(c.image_px.x), static_cast<double>(c.image_px.y));
        cv_pitch.emplace_back(static_cast<double>(c.pitch_m.x), static_cast<double>(c.pitch_m.y));
    }

    if (!hasValidNonCollinearPoints(img_vec, 10.0)) {
        return Result<HomographyResult>::failure(
            ErrorCode::InvalidArgument,
            "Image calibration points are collinear or degenerate"
        );
    }
    if (!hasValidNonCollinearPoints(pitch_vec, 0.25)) {
        return Result<HomographyResult>::failure(
            ErrorCode::InvalidArgument,
            "Pitch landmark points are collinear or degenerate"
        );
    }

    // Solve pitch -> image first so RANSAC reprojection threshold is in image pixels.
    cv::Mat inlier_mask;
    const int method = (correspondences.size() == 4) ? 0 : cv::RANSAC;
    cv::Mat H_p2i = cv::findHomography(
        cv_pitch,
        cv_img,
        method,
        ransac_reproj_thresh_px,
        inlier_mask
    );

    if (H_p2i.empty() || H_p2i.rows != 3 || H_p2i.cols != 3) {
        return Result<HomographyResult>::failure(
            ErrorCode::InternalError,
            "cv::findHomography failed to estimate a valid matrix"
        );
    }

    if (H_p2i.type() != CV_64F) {
        H_p2i.convertTo(H_p2i, CV_64F);
    }

    const double det_p2i = cv::determinant(H_p2i);
    if (!std::isfinite(det_p2i) || std::abs(det_p2i) < 1e-10) {
        return Result<HomographyResult>::failure(
            ErrorCode::InvalidArgument,
            "Estimated homography matrix is singular or ill-conditioned"
        );
    }

    cv::Mat H_i2p;
    const double inv_cond = cv::invert(H_p2i, H_i2p, cv::DECOMP_SVD);
    if (inv_cond <= 0.0 || H_i2p.empty()) {
        return Result<HomographyResult>::failure(
            ErrorCode::InvalidArgument,
            "Failed to invert homography matrix cleanly"
        );
    }

    // Verify matrix roundtrip accuracy (H * H_inv ~ I).
    const cv::Mat prod = H_p2i * H_i2p;
    const double roundtrip_err = cv::norm(prod - cv::Mat::eye(3, 3, CV_64F), cv::NORM_INF);
    if (!std::isfinite(roundtrip_err) || roundtrip_err > 1e-3) {
        return Result<HomographyResult>::failure(
            ErrorCode::InvalidArgument,
            "Homography inversion is numerically unstable"
        );
    }

    HomographyResult out;
    if (!cv64ToMat3x3(H_i2p, out.image_to_pitch) || !cv64ToMat3x3(H_p2i, out.pitch_to_image)) {
        return Result<HomographyResult>::failure(
            ErrorCode::InternalError,
            "Homography contains non-finite entries"
        );
    }

    int inliers = 0;
    if (!inlier_mask.empty()) {
        for (int i = 0; i < inlier_mask.rows; ++i) {
            if (inlier_mask.at<uchar>(i, 0) != 0) {
                ++inliers;
            }
        }
    } else {
        inliers = static_cast<int>(correspondences.size());
    }

    if (inliers < 4) {
        return Result<HomographyResult>::failure(
            ErrorCode::InvalidArgument,
            "Homography RANSAC found fewer than 4 inliers"
        );
    }

    out.inlier_count = inliers;
    out.determinant = cv::determinant(H_i2p);
    out.reprojection_error_px = computeReprojectionErrorPx(out.pitch_to_image, correspondences);

    return Result<HomographyResult>::success(out);
}

std::optional<Vec2> HomographySolver::projectPoint(const Mat3x3& H, Vec2 pt) noexcept {
    const double x = static_cast<double>(pt.x);
    const double y = static_cast<double>(pt.y);

    const double w = static_cast<double>(H.m[6]) * x +
                     static_cast<double>(H.m[7]) * y +
                     static_cast<double>(H.m[8]);
    if (!std::isfinite(w) || std::abs(w) < 1e-9) {
        return std::nullopt;
    }

    const double px = (static_cast<double>(H.m[0]) * x +
                       static_cast<double>(H.m[1]) * y +
                       static_cast<double>(H.m[2])) / w;
    const double py = (static_cast<double>(H.m[3]) * x +
                       static_cast<double>(H.m[4]) * y +
                       static_cast<double>(H.m[5])) / w;

    if (!std::isfinite(px) || !std::isfinite(py)) {
        return std::nullopt;
    }
    return Vec2{static_cast<float>(px), static_cast<float>(py)};
}

std::optional<Vec2> HomographySolver::imageToPitch(const Mat3x3& H_img_to_pitch, Vec2 px) noexcept {
    return projectPoint(H_img_to_pitch, px);
}

std::optional<Vec2> HomographySolver::pitchToImage(const Mat3x3& H_pitch_to_img, Vec2 meters) noexcept {
    return projectPoint(H_pitch_to_img, meters);
}

double HomographySolver::computeReprojectionErrorPx(
    const Mat3x3& H_pitch_to_img,
    const std::vector<PointCorrespondence>& correspondences
) noexcept {
    if (correspondences.empty()) {
        return 0.0;
    }
    double sum_sq = 0.0;
    int valid = 0;
    for (const auto& c : correspondences) {
        const auto projected = pitchToImage(H_pitch_to_img, c.pitch_m);
        if (!projected.has_value()) {
            return std::numeric_limits<double>::infinity();
        }
        const double dx = static_cast<double>(projected->x) - static_cast<double>(c.image_px.x);
        const double dy = static_cast<double>(projected->y) - static_cast<double>(c.image_px.y);
        sum_sq += (dx * dx + dy * dy);
        ++valid;
    }
    return (valid > 0) ? std::sqrt(sum_sq / static_cast<double>(valid)) : 0.0;
}

Mat3x3 HomographySolver::scaleHomographyForResolution(
    const Mat3x3& H_img_to_pitch,
    int from_w,
    int from_h,
    int to_w,
    int to_h
) noexcept {
    if (from_w <= 0 || from_h <= 0 || to_w <= 0 || to_h <= 0) {
        return H_img_to_pitch;
    }

    const float sx = static_cast<float>(from_w) / static_cast<float>(to_w);
    const float sy = static_cast<float>(from_h) / static_cast<float>(to_h);

    // H_new = H_old * diag(sx, sy, 1)
    Mat3x3 out = H_img_to_pitch;
    out.m[0] *= sx;
    out.m[1] *= sy;
    out.m[3] *= sx;
    out.m[4] *= sy;
    out.m[6] *= sx;
    out.m[7] *= sy;
    return out;
}

Mat3x3 HomographySolver::scalePitchToImageForResolution(
    const Mat3x3& H_pitch_to_img,
    int from_w,
    int from_h,
    int to_w,
    int to_h
) noexcept {
    if (from_w <= 0 || from_h <= 0 || to_w <= 0 || to_h <= 0) {
        return H_pitch_to_img;
    }

    const float sx = static_cast<float>(to_w) / static_cast<float>(from_w);
    const float sy = static_cast<float>(to_h) / static_cast<float>(from_h);

    // H_new = diag(sx, sy, 1) * H_old
    Mat3x3 out = H_pitch_to_img;
    out.m[0] *= sx;
    out.m[1] *= sx;
    out.m[2] *= sx;
    out.m[3] *= sy;
    out.m[4] *= sy;
    out.m[5] *= sy;
    return out;
}

std::optional<Mat3x3> HomographySolver::invert(const Mat3x3& H) noexcept {
    const cv::Mat m = mat3x3ToCv64(H);
    const double det = cv::determinant(m);
    if (!std::isfinite(det) || std::abs(det) < 1e-12) {
        return std::nullopt;
    }
    cv::Mat inv;
    if (cv::invert(m, inv, cv::DECOMP_SVD) <= 0.0) {
        return std::nullopt;
    }
    Mat3x3 out;
    if (!cv64ToMat3x3(inv, out)) {
        return std::nullopt;
    }
    return out;
}

Mat3x3 HomographySolver::multiply(const Mat3x3& A, const Mat3x3& B) noexcept {
    cv::Mat mA = mat3x3ToCv64(A);
    cv::Mat mB = mat3x3ToCv64(B);
    cv::Mat prod = mA * mB;
    Mat3x3 out;
    if (!cv64ToMat3x3(prod, out)) {
        return Mat3x3::identity();
    }
    return out;
}

std::string HomographySolver::toJson(const Mat3x3& H) {
    nlohmann::json arr = nlohmann::json::array();
    for (float v : H.m) {
        arr.push_back(v);
    }
    return arr.dump();
}

std::optional<Mat3x3> HomographySolver::fromJson(const std::string& json_str) {
    try {
        const auto doc = nlohmann::json::parse(json_str);
        if (!doc.is_array() || doc.size() != 9) {
            return std::nullopt;
        }
        Mat3x3 out;
        for (size_t i = 0; i < 9; ++i) {
            out.m[i] = doc[i].get<float>();
            if (!std::isfinite(out.m[i])) {
                return std::nullopt;
            }
        }
        return out;
    } catch (...) {
        return std::nullopt;
    }
}

} // namespace replaylark::vision
