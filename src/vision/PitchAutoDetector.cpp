#include "vision/PitchAutoDetector.hpp"

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>

namespace replaylark::vision {

namespace {

constexpr double kPi = 3.14159265358979323846;

struct LineSeg {
    cv::Point2d p1;
    cv::Point2d p2;
    double angle_rad = 0.0; // [0, pi)
    double length = 0.0;
};

std::optional<cv::Point2d> intersectLines(const LineSeg& a, const LineSeg& b) {
    const double x1 = a.p1.x, y1 = a.p1.y;
    const double x2 = a.p2.x, y2 = a.p2.y;
    const double x3 = b.p1.x, y3 = b.p1.y;
    const double x4 = b.p2.x, y4 = b.p2.y;

    const double denom = (x1 - x2) * (y3 - y4) - (y1 - y2) * (x3 - x4);
    if (std::abs(denom) < 1e-6) {
        return std::nullopt;
    }

    const double px = ((x1 * y2 - y1 * x2) * (x3 - x4) - (x1 - x2) * (x3 * y4 - y3 * x4)) / denom;
    const double py = ((x1 * y2 - y1 * x2) * (y3 - y4) - (y1 - y2) * (x3 * y4 - y3 * x4)) / denom;
    if (!std::isfinite(px) || !std::isfinite(py)) {
        return std::nullopt;
    }
    return cv::Point2d(px, py);
}

std::vector<cv::Point2d> clusterPoints(
    const std::vector<cv::Point2d>& pts,
    double radius_px
) {
    struct Cluster {
        double sum_x = 0.0;
        double sum_y = 0.0;
        int count = 0;
    };

    std::vector<Cluster> clusters;
    const double r2 = radius_px * radius_px;
    for (const auto& p : pts) {
        bool merged = false;
        for (auto& c : clusters) {
            const double cx = c.sum_x / static_cast<double>(c.count);
            const double cy = c.sum_y / static_cast<double>(c.count);
            const double dx = p.x - cx;
            const double dy = p.y - cy;
            if (dx * dx + dy * dy <= r2) {
                c.sum_x += p.x;
                c.sum_y += p.y;
                ++c.count;
                merged = true;
                break;
            }
        }
        if (!merged) {
            clusters.push_back(Cluster{p.x, p.y, 1});
        }
    }

    std::sort(clusters.begin(), clusters.end(), [](const Cluster& a, const Cluster& b) {
        return a.count > b.count;
    });

    std::vector<cv::Point2d> out;
    out.reserve(clusters.size());
    for (const auto& c : clusters) {
        out.emplace_back(
            c.sum_x / static_cast<double>(c.count),
            c.sum_y / static_cast<double>(c.count)
        );
    }
    return out;
}

} // namespace

void PitchAutoDetector::setExternalInitializer(
    std::shared_ptr<IPitchKeypointInitializer> initializer
) {
    external_initializer_ = std::move(initializer);
}

std::optional<AutoPitchProposal> PitchAutoDetector::detect(
    const cv::Mat& frame_bgr,
    const PitchModel& pitch
) const {
    if (frame_bgr.empty() || frame_bgr.cols < 64 || frame_bgr.rows < 64) {
        return std::nullopt;
    }

    // 1. Optional Phase 7 ONNX keypoint initializer hook.
    if (external_initializer_) {
        auto ext_corrs = external_initializer_->detectKeypoints(frame_bgr, pitch);
        if (ext_corrs.has_value() && ext_corrs->size() >= 4) {
            auto solved = HomographySolver::solve(*ext_corrs, 3.0);
            if (solved.ok() && solved.value().reprojection_error_px <= 4.0) {
                AutoPitchProposal proposal;
                proposal.correspondences = std::move(*ext_corrs);
                proposal.homography = solved.value();
                proposal.confidence = 0.90;
                proposal.source = external_initializer_->backendName();
                return proposal;
            }
        }
    }

    // 2. Fast classical CPU initializer (downscale if >960px wide for 2015 CPUs).
    double scale = 1.0;
    cv::Mat work_bgr;
    if (frame_bgr.cols > 960) {
        scale = 960.0 / static_cast<double>(frame_bgr.cols);
        cv::resize(
            frame_bgr,
            work_bgr,
            cv::Size(),
            scale,
            scale,
            cv::INTER_AREA
        );
    } else {
        work_bgr = frame_bgr;
    }

    cv::Mat hsv;
    cv::cvtColor(work_bgr, hsv, cv::COLOR_BGR2HSV);

    // Green pitch mask.
    cv::Mat green_mask;
    cv::inRange(hsv, cv::Scalar(28, 35, 35), cv::Scalar(92, 255, 255), green_mask);

    const cv::Mat morph_k = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(9, 9));
    cv::morphologyEx(green_mask, green_mask, cv::MORPH_CLOSE, morph_k);
    cv::morphologyEx(green_mask, green_mask, cv::MORPH_OPEN, morph_k);

    std::vector<std::vector<cv::Point>> contours;
    cv::findContours(green_mask, contours, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_SIMPLE);
    if (contours.empty()) {
        return std::nullopt;
    }

    size_t best_idx = 0;
    double best_area = 0.0;
    for (size_t i = 0; i < contours.size(); ++i) {
        const double area = cv::contourArea(contours[i]);
        if (area > best_area) {
            best_area = area;
            best_idx = i;
        }
    }

    const double frame_area = static_cast<double>(work_bgr.cols) * static_cast<double>(work_bgr.rows);
    if (best_area < 0.15 * frame_area) {
        return std::nullopt;
    }

    // Build convex pitch interior mask.
    std::vector<cv::Point> hull;
    cv::convexHull(contours[best_idx], hull);
    cv::Mat pitch_mask = cv::Mat::zeros(work_bgr.size(), CV_8UC1);
    cv::fillConvexPoly(pitch_mask, hull, cv::Scalar(255));

    // Extract white pitch line candidates inside convex pitch mask.
    cv::Mat white_mask;
    cv::inRange(hsv, cv::Scalar(0, 0, 175), cv::Scalar(180, 70, 255), white_mask);
    cv::bitwise_and(white_mask, pitch_mask, white_mask);

    cv::Mat edges;
    cv::Canny(white_mask, edges, 50, 150, 3);

    std::vector<cv::Vec4i> raw_lines;
    const double min_len = std::max(24.0, static_cast<double>(work_bgr.cols) * 0.05);
    cv::HoughLinesP(edges, raw_lines, 1.0, kPi / 180.0, 40, min_len, 18.0);
    if (raw_lines.size() < 4) {
        return std::nullopt;
    }

    // Split segments into two dominant orientation families:
    // horizontal-ish (touchlines) vs vertical-ish (goal / halfway / box lines).
    std::vector<LineSeg> horiz_lines;
    std::vector<LineSeg> vert_lines;
    for (const auto& l : raw_lines) {
        const double dx = static_cast<double>(l[2] - l[0]);
        const double dy = static_cast<double>(l[3] - l[1]);
        const double len = std::hypot(dx, dy);
        if (len < min_len) {
            continue;
        }
        double ang = std::atan2(dy, dx);
        if (ang < 0.0) {
            ang += kPi;
        }
        LineSeg seg{
            cv::Point2d(l[0], l[1]),
            cv::Point2d(l[2], l[3]),
            ang,
            len
        };
        const double deg = ang * (180.0 / kPi);
        if (deg <= 30.0 || deg >= 150.0) {
            horiz_lines.push_back(seg);
        } else if (deg >= 45.0 && deg <= 135.0) {
            vert_lines.push_back(seg);
        }
    }

    if (horiz_lines.size() < 2 || vert_lines.size() < 2) {
        return std::nullopt;
    }

    // Compute pairwise intersections within frame bounds (with small margin).
    std::vector<cv::Point2d> intersections;
    const double margin = 20.0;
    for (const auto& h : horiz_lines) {
        for (const auto& v : vert_lines) {
            const auto pt = intersectLines(h, v);
            if (!pt.has_value()) {
                continue;
            }
            if (pt->x >= -margin && pt->x <= work_bgr.cols + margin &&
                pt->y >= -margin && pt->y <= work_bgr.rows + margin) {
                intersections.push_back(*pt);
            }
        }
    }

    if (intersections.size() < 4) {
        return std::nullopt;
    }

    const auto clustered = clusterPoints(intersections, 18.0);
    if (clustered.size() < 4) {
        return std::nullopt;
    }

    // Pick extreme corners (TL, TR, BR, BL) from clustered intersections.
    cv::Point2d tl = clustered[0];
    cv::Point2d tr = clustered[0];
    cv::Point2d br = clustered[0];
    cv::Point2d bl = clustered[0];

    double min_sum = 1e18, max_sum = -1e18;
    double min_diff = 1e18, max_diff = -1e18;
    for (const auto& p : clustered) {
        const double s = p.x + p.y;
        const double d = p.y - p.x;
        if (s < min_sum) { min_sum = s; tl = p; }
        if (s > max_sum) { max_sum = s; br = p; }
        if (d < min_diff) { min_diff = d; tr = p; }
        if (d > max_diff) { max_diff = d; bl = p; }
    }

    // Verify quad spans reasonable area and is convex.
    const std::vector<cv::Point2f> quad = {
        cv::Point2f(static_cast<float>(tl.x), static_cast<float>(tl.y)),
        cv::Point2f(static_cast<float>(tr.x), static_cast<float>(tr.y)),
        cv::Point2f(static_cast<float>(br.x), static_cast<float>(br.y)),
        cv::Point2f(static_cast<float>(bl.x), static_cast<float>(bl.y))
    };
    const double quad_area = cv::contourArea(quad);
    if (!cv::isContourConvex(quad) || quad_area < 0.08 * frame_area) {
        return std::nullopt;
    }

    const float inv_scale = static_cast<float>(1.0 / scale);
    const auto c_tl = pitch.landmark("corner_tl");
    const auto c_tr = pitch.landmark("corner_tr");
    const auto c_br = pitch.landmark("corner_br");
    const auto c_bl = pitch.landmark("corner_bl");
    if (!c_tl || !c_tr || !c_br || !c_bl) {
        return std::nullopt;
    }

    std::vector<PointCorrespondence> corrs = {
        {Vec2{quad[0].x * inv_scale, quad[0].y * inv_scale}, *c_tl},
        {Vec2{quad[1].x * inv_scale, quad[1].y * inv_scale}, *c_tr},
        {Vec2{quad[2].x * inv_scale, quad[2].y * inv_scale}, *c_br},
        {Vec2{quad[3].x * inv_scale, quad[3].y * inv_scale}, *c_bl}
    };

    const auto solved = HomographySolver::solve(corrs, 3.0);
    if (!solved.ok() || solved.value().reprojection_error_px > 4.0) {
        return std::nullopt;
    }

    AutoPitchProposal proposal;
    proposal.correspondences = std::move(corrs);
    proposal.homography = solved.value();
    proposal.confidence = std::clamp(quad_area / frame_area, 0.35, 0.85);
    proposal.source = "classical_hough";
    return proposal;
}

} // namespace replaylark::vision
