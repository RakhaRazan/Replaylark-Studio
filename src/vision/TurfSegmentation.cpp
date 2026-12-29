#include "vision/TurfSegmentation.hpp"

#include "vision/HomographySolver.hpp"

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

namespace replaylark::vision {

namespace {

float percentileFromSorted(const std::vector<uint8_t>& sorted, double p) noexcept {
    if (sorted.empty()) {
        return 0.0f;
    }
    const double idx = std::clamp(p, 0.0, 1.0) * static_cast<double>(sorted.size() - 1);
    const size_t lo = static_cast<size_t>(std::floor(idx));
    const size_t hi = std::min(sorted.size() - 1, lo + 1);
    const double frac = idx - static_cast<double>(lo);
    return static_cast<float>(
        static_cast<double>(sorted[lo]) * (1.0 - frac) +
        static_cast<double>(sorted[hi]) * frac
    );
}

} // namespace

void TurfHsvParams::clamp() noexcept {
    h_min = std::clamp(h_min, 0.0f, 180.0f);
    h_max = std::clamp(h_max, 0.0f, 180.0f);
    if (h_min > h_max) {
        std::swap(h_min, h_max);
    }
    s_min = std::clamp(s_min, 0.0f, 255.0f);
    s_max = std::clamp(s_max, 0.0f, 255.0f);
    if (s_min > s_max) {
        std::swap(s_min, s_max);
    }
    v_min = std::clamp(v_min, 0.0f, 255.0f);
    v_max = std::clamp(v_max, 0.0f, 255.0f);
    if (v_min > v_max) {
        std::swap(v_min, v_max);
    }
    feather = std::clamp(feather, 0.0f, 0.25f);
    key_strength = std::clamp(key_strength, 0.0f, 1.0f);
}

TurfHsvParams TurfSegmentation::estimateFromPitchInterior(
    const cv::Mat& frame_bgr,
    const Mat3x3& H_pitch_to_img,
    const PitchModel& pitch
) {
    if (frame_bgr.empty()) {
        return TurfHsvParams{};
    }

    // Inset pitch boundary slightly (5%) to avoid perimeter boards.
    const float L = pitch.lengthMeters();
    const float W = pitch.widthMeters();
    const float mx = 0.05f * L;
    const float my = 0.05f * W;

    const Vec2 pitch_quad[4] = {
        {mx, my},
        {L - mx, my},
        {L - mx, W - my},
        {mx, W - my}
    };

    std::vector<cv::Point> poly;
    poly.reserve(4);
    for (const auto& pt_m : pitch_quad) {
        const auto px = HomographySolver::pitchToImage(H_pitch_to_img, pt_m);
        if (!px.has_value()) {
            return estimateFromFrame(frame_bgr);
        }
        const int ix = std::clamp(static_cast<int>(std::lround(px->x)), 0, frame_bgr.cols - 1);
        const int iy = std::clamp(static_cast<int>(std::lround(px->y)), 0, frame_bgr.rows - 1);
        poly.emplace_back(ix, iy);
    }

    cv::Mat mask = cv::Mat::zeros(frame_bgr.size(), CV_8UC1);
    cv::fillConvexPoly(mask, poly, cv::Scalar(255));

    cv::Mat hsv;
    cv::cvtColor(frame_bgr, hsv, cv::COLOR_BGR2HSV);
    return estimateFromMaskedHsv(hsv, mask);
}

TurfHsvParams TurfSegmentation::estimateFromFrame(const cv::Mat& frame_bgr) {
    if (frame_bgr.empty()) {
        return TurfHsvParams{};
    }
    cv::Mat hsv;
    cv::cvtColor(frame_bgr, hsv, cv::COLOR_BGR2HSV);
    cv::Mat full_mask(frame_bgr.size(), CV_8UC1, cv::Scalar(255));
    return estimateFromMaskedHsv(hsv, full_mask);
}

TurfHsvParams TurfSegmentation::estimateFromMaskedHsv(
    const cv::Mat& hsv,
    const cv::Mat& sample_mask
) {
    TurfHsvParams params;
    if (hsv.empty() || sample_mask.empty()) {
        return params;
    }

    // Subsample stride for fast CPU execution on 1080p/4K frames.
    const int step = std::max(1, hsv.cols / 320);

    std::vector<uint8_t> h_vals;
    std::vector<uint8_t> s_vals;
    std::vector<uint8_t> v_vals;
    h_vals.reserve(16384);
    s_vals.reserve(16384);
    v_vals.reserve(16384);

    for (int y = 0; y < hsv.rows; y += step) {
        const cv::Vec3b* row_hsv = hsv.ptr<cv::Vec3b>(y);
        const uint8_t* row_m = sample_mask.ptr<uint8_t>(y);
        for (int x = 0; x < hsv.cols; x += step) {
            if (row_m[x] == 0) {
                continue;
            }
            const uint8_t h = row_hsv[x][0];
            const uint8_t s = row_hsv[x][1];
            const uint8_t v = row_hsv[x][2];

            // Broad green-to-olive-to-teal turf prior (excludes white lines, dark shadows, red/blue kits).
            if (h >= 22 && h <= 98 && s >= 28 && v >= 28) {
                h_vals.push_back(h);
                s_vals.push_back(s);
                v_vals.push_back(v);
            }
        }
    }

    if (h_vals.size() < 64) {
        return params;
    }

    std::sort(h_vals.begin(), h_vals.end());
    std::sort(s_vals.begin(), s_vals.end());
    std::sort(v_vals.begin(), v_vals.end());

    const float h_lo = percentileFromSorted(h_vals, 0.05);
    const float h_hi = percentileFromSorted(h_vals, 0.95);
    const float s_lo = percentileFromSorted(s_vals, 0.08);
    const float v_lo = percentileFromSorted(v_vals, 0.08);

    // Add gentle margin to cover mowed grass stripes and slight illumination gradients.
    params.h_min = std::max(18.0f, h_lo - 6.0f);
    params.h_max = std::min(105.0f, h_hi + 6.0f);
    params.s_min = std::max(24.0f, s_lo - 15.0f);
    params.s_max = 255.0f;
    params.v_min = std::max(24.0f, v_lo - 18.0f);
    params.v_max = 255.0f;
    params.feather = 0.04f;
    params.key_strength = 0.90f;
    params.clamp();
    return params;
}

TurfHsvParams TurfSegmentation::applyManualOverride(
    const TurfHsvParams& base,
    float h_min,
    float h_max,
    float s_min,
    float v_min,
    float feather,
    float key_strength
) noexcept {
    TurfHsvParams out = base;
    out.h_min = h_min;
    out.h_max = h_max;
    out.s_min = s_min;
    out.v_min = v_min;
    out.feather = feather;
    out.key_strength = key_strength;
    out.clamp();
    return out;
}

cv::Mat TurfSegmentation::buildTurfMask(
    const cv::Mat& frame_bgr,
    const TurfHsvParams& params
) {
    if (frame_bgr.empty()) {
        return cv::Mat();
    }

    TurfHsvParams p = params;
    p.clamp();

    cv::Mat hsv;
    cv::cvtColor(frame_bgr, hsv, cv::COLOR_BGR2HSV);

    cv::Mat mask;
    cv::inRange(
        hsv,
        cv::Scalar(p.h_min, p.s_min, p.v_min),
        cv::Scalar(p.h_max, p.s_max, p.v_max),
        mask
    );

    // Clean small speckle noise while preserving player silhouettes.
    const cv::Mat k = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(3, 3));
    cv::morphologyEx(mask, mask, cv::MORPH_OPEN, k);
    return mask;
}

} // namespace replaylark::vision
