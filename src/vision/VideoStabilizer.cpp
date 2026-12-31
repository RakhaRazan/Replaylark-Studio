#include "vision/VideoStabilizer.hpp"
#include "vision/CameraMotionTracker.hpp"
#include "core/PortablePaths.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/frame.h>
}

#include <opencv2/calib3d.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/video/tracking.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <numeric>
#include <thread>

namespace replaylark::vision {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;

// Reflect-101 boundary index helper for smooth endpoint padding.
int reflect101(int idx, int n) noexcept {
    if (n <= 1) return 0;
    while (idx < 0 || idx >= n) {
        if (idx < 0) idx = -idx;
        if (idx >= n) idx = 2 * (n - 1) - idx;
    }
    return idx;
}

// 1D Gaussian low-pass filter with reflect-101 padding.
std::vector<double> smoothGaussian(const std::vector<double>& src, int radius) {
    const int n = static_cast<int>(src.size());
    if (n <= 1 || radius <= 0) return src;
    const double sigma = std::max(1.0, static_cast<double>(radius) / 3.0);
    const double two_sig_sq = 2.0 * sigma * sigma;

    std::vector<double> kernel(static_cast<size_t>(2 * radius + 1), 0.0);
    double sum = 0.0;
    for (int k = -radius; k <= radius; ++k) {
        const double w = std::exp(-(static_cast<double>(k * k)) / two_sig_sq);
        kernel[static_cast<size_t>(k + radius)] = w;
        sum += w;
    }
    for (double& w : kernel) w /= std::max(1.0e-12, sum);

    std::vector<double> dst(src.size(), 0.0);
    for (int i = 0; i < n; ++i) {
        double acc = 0.0;
        for (int k = -radius; k <= radius; ++k) {
            const int ri = reflect101(i + k, n);
            // Linear trend reflection at endpoints preserves pan velocity without edge snap
            double val = src[static_cast<size_t>(ri)];
            if (i + k < 0) {
                val = 2.0 * src[0] - src[static_cast<size_t>(ri)];
            } else if (i + k >= n) {
                val = 2.0 * src[static_cast<size_t>(n - 1)] - src[static_cast<size_t>(ri)];
            }
            acc += val * kernel[static_cast<size_t>(k + radius)];
        }
        dst[static_cast<size_t>(i)] = acc;
    }
    return dst;
}

// Savitzky-Golay degree-2 polynomial smoother (preserves constant-velocity football pans!).
std::vector<double> smoothSavitzkyGolay2(const std::vector<double>& src, int radius) {
    const int n = static_cast<int>(src.size());
    if (n <= 2 || radius <= 1) return src;

    const int m = radius;
    const double md = static_cast<double>(m);
    const double s0 = 2.0 * md + 1.0;
    const double s2 = md * (md + 1.0) * (2.0 * md + 1.0) / 3.0;
    const double s4 = md * (md + 1.0) * (2.0 * md + 1.0) * (3.0 * md * md + 3.0 * md - 1.0) / 15.0;
    const double det = s0 * s4 - s2 * s2;
    if (std::abs(det) < 1.0e-12) {
        return smoothGaussian(src, radius);
    }

    std::vector<double> weights(static_cast<size_t>(2 * m + 1), 0.0);
    double wsum = 0.0;
    for (int k = -m; k <= m; ++k) {
        const double kd = static_cast<double>(k);
        const double w = (s4 - s2 * kd * kd) / det;
        weights[static_cast<size_t>(k + m)] = w;
        wsum += w;
    }
    if (std::abs(wsum) > 1.0e-12) {
        for (double& w : weights) w /= wsum;
    }

    std::vector<double> dst(src.size(), 0.0);
    for (int i = 0; i < n; ++i) {
        double acc = 0.0;
        for (int k = -m; k <= m; ++k) {
            const int ri = reflect101(i + k, n);
            double val = src[static_cast<size_t>(ri)];
            if (i + k < 0) {
                val = 2.0 * src[0] - src[static_cast<size_t>(ri)];
            } else if (i + k >= n) {
                val = 2.0 * src[static_cast<size_t>(n - 1)] - src[static_cast<size_t>(ri)];
            }
            acc += val * weights[static_cast<size_t>(k + m)];
        }
        dst[static_cast<size_t>(i)] = acc;
    }
    // Mild secondary Gaussian polish (radius / 3) removes any residual high-freq SG ripple
    return smoothGaussian(dst, std::max(2, radius / 3));
}

double medianOf(std::vector<double> v) {
    if (v.empty()) return 0.0;
    const size_t mid = v.size() / 2;
    std::nth_element(v.begin(), v.begin() + static_cast<ptrdiff_t>(mid), v.end());
    return v[mid];
}

// Compute exact minimum uniform zoom z >= 1.0 needed to keep all 4 corners inside [-0.5, 0.5]^2.
float calcRequiredZoom(float cdx, float cdy, float cda, float ar) noexcept {
    if (std::abs(cdx) >= 0.495f || std::abs(cdy) >= 0.495f) {
        return 10.0f;
    }
    const float c = std::cos(cda);
    const float s = std::sin(cda);
    const float invAr = 1.0f / std::max(0.1f, ar);
    static constexpr std::array<std::pair<float, float>, 4> kCorners = {{
        {-0.5f, -0.5f}, {0.5f, -0.5f}, {0.5f, 0.5f}, {-0.5f, 0.5f}
    }};

    float zReq = 1.0f;
    for (const auto& [x, y] : kCorners) {
        const float rx = (x * ar * c + y * s) * invAr;
        const float ry = -x * ar * s + y * c;

        if (rx > 0.0f) {
            zReq = std::max(zReq, rx / std::max(1.0e-4f, 0.5f + cdx));
        } else if (rx < 0.0f) {
            zReq = std::max(zReq, -rx / std::max(1.0e-4f, 0.5f - cdx));
        }
        if (ry > 0.0f) {
            zReq = std::max(zReq, ry / std::max(1.0e-4f, 0.5f + cdy));
        } else if (ry < 0.0f) {
            zReq = std::max(zReq, -ry / std::max(1.0e-4f, 0.5f - cdy));
        }
    }
    return zReq;
}

// Grid-seeded Shi-Tomasi corners (4x3 grid, max 240 corners total) anchored on static pitch lines & stands.
void detectGridCorners(
    const cv::Mat& gray,
    const cv::Mat& mask,
    std::vector<cv::Point2f>& out_pts
) {
    out_pts.clear();
    const int gridX = 4;
    const int gridY = 3;
    const int perCell = 20; // 4 * 3 * 20 = 240 max corners
    const int cellW = std::max(16, gray.cols / gridX);
    const int cellH = std::max(16, gray.rows / gridY);

    for (int gy = 0; gy < gridY; ++gy) {
        for (int gx = 0; gx < gridX; ++gx) {
            const int x0 = gx * cellW;
            const int y0 = gy * cellH;
            const int w = (gx == gridX - 1) ? (gray.cols - x0) : cellW;
            const int h = (gy == gridY - 1) ? (gray.rows - y0) : cellH;
            if (w <= 4 || h <= 4) continue;

            const cv::Rect roi(x0, y0, w, h);
            cv::Mat subGray = gray(roi);
            cv::Mat subMask = mask.empty() ? cv::Mat() : mask(roi);

            std::vector<cv::Point2f> cellPts;
            cv::goodFeaturesToTrack(subGray, cellPts, perCell, 0.01, 12.0, subMask, 3, false, 0.04);
            for (auto& pt : cellPts) {
                pt.x += static_cast<float>(x0);
                pt.y += static_cast<float>(y0);
                out_pts.push_back(pt);
            }
        }
    }
}

// Estimates 4-DOF similarity motion (dx, dy, da, log_ds) between prev_gray and curr_gray.
StabFrameMotion estimatePairMotion(
    const cv::Mat& prev_gray,
    const cv::Mat& curr_gray,
    const cv::Mat& optional_prev_bgr,
    int64_t frame_index,
    int64_t pts_ms
) {
    StabFrameMotion rec;
    rec.frame_index = frame_index;
    rec.pts_ms = pts_ms;

    if (prev_gray.empty() || curr_gray.empty() || prev_gray.size() != curr_gray.size()) {
        return rec;
    }

    // Build sideline foreground exclusion mask using CameraMotionTracker field mask when BGR is available.
    // Moving foreground players are rejected by 4x3 grid-seeded Shi-Tomasi + FB-LK + 4-DOF RANSAC
    // without falsely masking high-contrast static pitch lines during camera shake.
    cv::Mat mask;
    if (!optional_prev_bgr.empty() && optional_prev_bgr.size() == prev_gray.size()) {
        mask = CameraMotionTracker::buildFieldFeatureMask(optional_prev_bgr);
    }

    std::vector<cv::Point2f> prevPts;
    detectGridCorners(prev_gray, mask, prevPts);
    if (prevPts.size() < 12 && !mask.empty()) {
        // Fallback without mask if scene had too few masked corners
        detectGridCorners(prev_gray, cv::Mat(), prevPts);
    }
    if (prevPts.size() < 12) {
        return rec;
    }

    // Forward-Backward Pyramidal LK optical flow (rejects moving players & occlusions)
    std::vector<cv::Point2f> currPts;
    std::vector<cv::Point2f> backPts;
    std::vector<uint8_t> statusFwd;
    std::vector<uint8_t> statusBwd;
    std::vector<float> errFwd;
    std::vector<float> errBwd;

    const cv::Size winSize(21, 21);
    const cv::TermCriteria criteria(cv::TermCriteria::COUNT | cv::TermCriteria::EPS, 30, 0.01);
    cv::calcOpticalFlowPyrLK(prev_gray, curr_gray, prevPts, currPts, statusFwd, errFwd, winSize, 3, criteria);
    cv::calcOpticalFlowPyrLK(curr_gray, prev_gray, currPts, backPts, statusBwd, errBwd, winSize, 3, criteria);

    std::vector<cv::Point2f> goodPrev;
    std::vector<cv::Point2f> goodCurr;
    goodPrev.reserve(prevPts.size());
    goodCurr.reserve(prevPts.size());

    for (size_t i = 0; i < prevPts.size(); ++i) {
        if (!statusFwd[i] || !statusBwd[i]) continue;
        const float fbErr = std::hypot(prevPts[i].x - backPts[i].x, prevPts[i].y - backPts[i].y);
        if (fbErr > 1.0f) continue;
        if (currPts[i].x < 0.0f || currPts[i].x >= static_cast<float>(curr_gray.cols) ||
            currPts[i].y < 0.0f || currPts[i].y >= static_cast<float>(curr_gray.rows)) {
            continue;
        }
        goodPrev.push_back(prevPts[i]);
        goodCurr.push_back(currPts[i]);
    }

    if (goodPrev.size() < 12) {
        return rec;
    }

    // Fit 4-DOF similarity transform (tx, ty, rotation, uniform scale) via RANSAC
    // Center coordinates around frame center so translation is decoupled from rotation/scale!
    const float cx = static_cast<float>(curr_gray.cols) * 0.5f;
    const float cy = static_cast<float>(curr_gray.rows) * 0.5f;
    for (auto& p : goodPrev) { p.x -= cx; p.y -= cy; }
    for (auto& p : goodCurr) { p.x -= cx; p.y -= cy; }

    cv::Mat inlierMask;
    cv::Mat M = cv::estimateAffinePartial2D(goodPrev, goodCurr, inlierMask, cv::RANSAC, 2.5, 2000, 0.995);
    if (M.empty() || M.rows != 2 || M.cols != 3) {
        return rec;
    }

    const int inliers = cv::countNonZero(inlierMask);
    if (inliers < 12) {
        return rec;
    }

    const double m00 = M.at<double>(0, 0);
    const double m10 = M.at<double>(1, 0);
    const double tx = M.at<double>(0, 2);
    const double ty = M.at<double>(1, 2);
    const double scale = std::hypot(m00, m10);
    const double angle = std::atan2(m10, m00);

    if (!std::isfinite(scale) || !std::isfinite(angle) ||
        std::abs(scale - 1.0) > 0.15 || std::abs(angle) > 0.15) {
        return rec;
    }

    rec.dx = static_cast<float>(tx / static_cast<double>(std::max(1, curr_gray.cols)));
    rec.dy = static_cast<float>(ty / static_cast<double>(std::max(1, curr_gray.rows)));
    rec.da = static_cast<float>(angle);
    rec.log_ds = static_cast<float>(std::log(std::max(0.5, scale)));
    rec.inliers = static_cast<uint16_t>(std::min(65535, inliers));
    rec.confidence = std::clamp(static_cast<float>(inliers) / static_cast<float>(std::max<size_t>(12, goodPrev.size())), 0.0f, 1.0f);
    return rec;
}

} // namespace

void StabilizationSettings::clamp() noexcept {
    smoothing_frames = std::clamp(smoothing_frames, 5, 60);
    max_zoom_cap = std::clamp(max_zoom_cap, 1.00f, 1.25f);
    zoom_speed = std::clamp(zoom_speed, 0.05f, 0.50f);
    max_shift_norm = std::clamp(max_shift_norm, 0.02f, 0.35f);
    max_angle_deg = std::clamp(max_angle_deg, 0.5f, 20.0f);
}

nlohmann::json StabilizationSettings::toJson() const {
    return {
        {"enabled", enabled},
        {"mode", stabModeToString(mode)},
        {"smoothingFrames", smoothing_frames},
        {"maxZoomPct", static_cast<int>(std::lround(max_zoom_cap * 100.0f))},
        {"maxZoomCap", max_zoom_cap},
        {"zoomSpeed", zoom_speed},
        {"maxShiftNorm", max_shift_norm},
        {"maxAngleDeg", max_angle_deg}
    };
}

StabilizationSettings StabilizationSettings::fromJson(const nlohmann::json& j) {
    StabilizationSettings s;
    if (!j.is_object()) return s;
    s.enabled = j.value("enabled", false);
    s.mode = stabModeFromString(j.value("mode", std::string{"football_pan"}));
    s.smoothing_frames = j.value("smoothingFrames", 20);
    if (j.contains("maxZoomPct") && j["maxZoomPct"].is_number()) {
        s.max_zoom_cap = j["maxZoomPct"].get<float>() / 100.0f;
    } else if (j.contains("maxZoomCap") && j["maxZoomCap"].is_number()) {
        s.max_zoom_cap = j["maxZoomCap"].get<float>();
    }
    s.zoom_speed = j.value("zoomSpeed", 0.15f);
    s.max_shift_norm = j.value("maxShiftNorm", 0.18f);
    s.max_angle_deg = j.value("maxAngleDeg", 8.0f);
    s.clamp();
    return s;
}

float VideoStabilizer::maxCornerExtent(
    float cdx,
    float cdy,
    float cda,
    float zoom,
    float aspect_ratio
) noexcept {
    const float ar = std::max(0.1f, aspect_ratio);
    const float invAr = 1.0f / ar;
    const float invZ = 1.0f / std::max(1.0e-4f, zoom);
    const float c = std::cos(cda);
    const float s = std::sin(cda);

    static constexpr std::array<std::pair<float, float>, 4> kCorners = {{
        {-0.5f, -0.5f}, {0.5f, -0.5f}, {0.5f, 0.5f}, {-0.5f, 0.5f}
    }};

    float maxExt = 0.0f;
    for (const auto& [x, y] : kCorners) {
        const float u = ((x * ar * c + y * s) * invZ) * invAr - cdx;
        const float v = ((-x * ar * s + y * c) * invZ) - cdy;
        maxExt = std::max(maxExt, std::max(2.0f * std::abs(u), 2.0f * std::abs(v)));
    }
    return maxExt;
}

Mat3x3 StabTrajectory::makeUvMatrix(
    const StabFrameCorrection& corr,
    int width,
    int height
) noexcept {
    const float ar = static_cast<float>(std::max(1, width)) / static_cast<float>(std::max(1, height));
    const float invAr = 1.0f / ar;
    const float invZ = 1.0f / std::max(1.0e-4f, corr.zoom);
    const float c = std::cos(corr.cda);
    const float s = std::sin(corr.cda);

    // Maps output UV (u_out, v_out) in [0,1]^2 -> source UV (u_src, v_src) in [0,1]^2:
    // x = u_out - 0.5, y = v_out - 0.5
    // u_src = ((x*ar*c + y*s)*invZ)*invAr - cdx + 0.5
    // v_src = ((-x*ar*s + y*c)*invZ) - cdy + 0.5
    const float a00 = c * invZ;
    const float a01 = s * invZ * invAr;
    const float a02 = 0.5f - corr.cdx - 0.5f * (a00 + a01);

    const float a10 = -s * ar * invZ;
    const float a11 = c * invZ;
    const float a12 = 0.5f - corr.cdy - 0.5f * (a10 + a11);

    Mat3x3 mat;
    mat.m = {
        a00, a01, a02,
        a10, a11, a12,
        0.0f, 0.0f, 1.0f
    };
    return mat;
}

cv::Mat StabTrajectory::makePixelAffine(
    const StabFrameCorrection& corr,
    int width,
    int height
) {
    const Mat3x3 uv = makeUvMatrix(corr, width, height);
    const double w = static_cast<double>(std::max(1, width));
    const double h = static_cast<double>(std::max(1, height));
    // x_src = w * (a00*(x_out/w) + a01*(y_out/h) + a02)
    // y_src = h * (a10*(x_out/w) + a11*(y_out/h) + a12)
    cv::Mat M = (cv::Mat_<double>(2, 3) <<
        static_cast<double>(uv.m[0]), static_cast<double>(uv.m[1]) * (w / h), static_cast<double>(uv.m[2]) * w,
        static_cast<double>(uv.m[3]) * (h / w), static_cast<double>(uv.m[4]), static_cast<double>(uv.m[5]) * h);
    return M;
}

Mat3x3 StabTrajectory::uvMatrixForFrame(int64_t frame_index, int width, int height) const noexcept {
    if (!settings.enabled || corrections.empty()) {
        return Mat3x3::identity();
    }
    const size_t idx = static_cast<size_t>(std::clamp<int64_t>(
        frame_index,
        0,
        static_cast<int64_t>(corrections.size() - 1)
    ));
    return makeUvMatrix(corrections[idx], width, height);
}

Mat3x3 StabTrajectory::uvMatrixForPtsMs(int64_t pts_ms, int width, int height) const noexcept {
    if (!settings.enabled || corrections.empty()) {
        return Mat3x3::identity();
    }
    auto it = std::lower_bound(
        corrections.begin(),
        corrections.end(),
        pts_ms,
        [](const StabFrameCorrection& c, int64_t t) { return c.pts_ms < t; }
    );
    if (it == corrections.end()) {
        return makeUvMatrix(corrections.back(), width, height);
    }
    return makeUvMatrix(*it, width, height);
}

cv::Mat StabTrajectory::pixelAffineForFrame(int64_t frame_index, int width, int height) const {
    if (!settings.enabled || corrections.empty()) {
        return (cv::Mat_<double>(2, 3) << 1.0, 0.0, 0.0, 0.0, 1.0, 0.0);
    }
    const size_t idx = static_cast<size_t>(std::clamp<int64_t>(
        frame_index,
        0,
        static_cast<int64_t>(corrections.size() - 1)
    ));
    return makePixelAffine(corrections[idx], width, height);
}

cv::Mat StabTrajectory::pixelAffineForPtsMs(int64_t pts_ms, int width, int height) const {
    if (!settings.enabled || corrections.empty()) {
        return (cv::Mat_<double>(2, 3) << 1.0, 0.0, 0.0, 0.0, 1.0, 0.0);
    }
    auto it = std::lower_bound(
        corrections.begin(),
        corrections.end(),
        pts_ms,
        [](const StabFrameCorrection& c, int64_t t) { return c.pts_ms < t; }
    );
    if (it == corrections.end()) {
        return makePixelAffine(corrections.back(), width, height);
    }
    return makePixelAffine(*it, width, height);
}

Result<std::vector<StabFrameMotion>> VideoStabilizer::analyzeFromProvider(
    int64_t total_frames_hint,
    const std::function<bool(int64_t, cv::Mat&, int64_t&, cv::Mat&)>& provider,
    core::JobContext* job_ctx
) {
    if (!provider) {
        return Result<std::vector<StabFrameMotion>>::failure(ErrorCode::InvalidArgument, "Null frame provider");
    }

    const int analysisW = (std::thread::hardware_concurrency() <= 2) ? 480 : 640;
    const int analysisH = (std::thread::hardware_concurrency() <= 2) ? 270 : 360;

    std::vector<StabFrameMotion> records;
    if (total_frames_hint > 0) {
        records.reserve(static_cast<size_t>(std::min<int64_t>(total_frames_hint, 36000)));
    }

    cv::Mat prevGray;
    cv::Mat prevBgr;
    const auto t0 = std::chrono::steady_clock::now();

    for (int64_t idx = 0; ; ++idx) {
        if (job_ctx && !job_ctx->checkPausedOrCancelled()) {
            return Result<std::vector<StabFrameMotion>>::failure(ErrorCode::InternalError, "Stabilization analysis cancelled");
        }

        cv::Mat rawGray;
        cv::Mat rawBgr;
        int64_t pts_ms = 0;
        const bool hasFrame = provider(idx, rawGray, pts_ms, rawBgr);
        if (!hasFrame) {
            break;
        }

        // Guardrail: on null/corrupt frame, record 0-confidence and ALWAYS advance frame_index!
        if (rawGray.empty()) {
            StabFrameMotion emptyRec;
            emptyRec.frame_index = idx;
            emptyRec.pts_ms = pts_ms;
            records.push_back(emptyRec);
            prevGray.release();
            prevBgr.release();
            continue;
        }

        cv::Mat scaledGray;
        if (rawGray.cols != analysisW || rawGray.rows != analysisH) {
            cv::resize(rawGray, scaledGray, cv::Size(analysisW, analysisH), 0.0, 0.0, cv::INTER_AREA);
        } else {
            scaledGray = rawGray;
        }

        cv::Mat scaledBgr;
        if (!rawBgr.empty()) {
            if (rawBgr.cols != analysisW || rawBgr.rows != analysisH) {
                cv::resize(rawBgr, scaledBgr, cv::Size(analysisW, analysisH), 0.0, 0.0, cv::INTER_AREA);
            } else {
                scaledBgr = rawBgr;
            }
        }

        if (prevGray.empty()) {
            StabFrameMotion first;
            first.frame_index = idx;
            first.pts_ms = pts_ms;
            first.confidence = 1.0f;
            records.push_back(first);
        } else {
            records.push_back(estimatePairMotion(prevGray, scaledGray, prevBgr, idx, pts_ms));
        }

        prevGray = scaledGray;
        prevBgr = scaledBgr;

        if (job_ctx && total_frames_hint > 0 && (idx % 5 == 0)) {
            const float prog = std::clamp(
                static_cast<float>(idx + 1) / static_cast<float>(std::max<int64_t>(1, total_frames_hint)),
                0.0f,
                0.99f
            );
            const double elapsedSec = std::max(0.001, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
            const double fps = static_cast<double>(idx + 1) / elapsedSec;
            const double eta = (fps > 0.1) ? static_cast<double>(std::max<int64_t>(0, total_frames_hint - idx - 1)) / fps : -1.0;
            job_ctx->reportProgress(prog, fps / 30.0, eta);
        }
    }

    if (records.empty()) {
        return Result<std::vector<StabFrameMotion>>::failure(ErrorCode::InvalidArgument, "Zero frames decoded for stabilization");
    }
    if (job_ctx) {
        job_ctx->reportProgress(1.0f, 0.0, 0.0);
    }
    return Result<std::vector<StabFrameMotion>>::success(std::move(records));
}

Result<std::vector<StabFrameMotion>> VideoStabilizer::analyzeVideoFile(
    const std::filesystem::path& media_path,
    int64_t start_ms,
    int64_t end_ms,
    core::JobContext* job_ctx
) {
    if (media_path.empty() || !std::filesystem::exists(media_path)) {
        return Result<std::vector<StabFrameMotion>>::failure(ErrorCode::NotFound, "Video file not found for stabilization");
    }

    const std::string utf8Path = PortablePaths::wideToUtf8(media_path.wstring());
    AVFormatContext* fmt_ctx = nullptr;
    if (avformat_open_input(&fmt_ctx, utf8Path.c_str(), nullptr, nullptr) < 0 || !fmt_ctx) {
        return Result<std::vector<StabFrameMotion>>::failure(ErrorCode::IoError, "Failed to open video file for stabilization");
    }
    struct FmtGuard {
        AVFormatContext* p = nullptr;
        ~FmtGuard() { if (p) avformat_close_input(&p); }
    } fmt_guard{fmt_ctx};

    if (avformat_find_stream_info(fmt_ctx, nullptr) < 0) {
        return Result<std::vector<StabFrameMotion>>::failure(ErrorCode::IoError, "Failed to probe video stream info");
    }

    int vstream = av_find_best_stream(fmt_ctx, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (vstream < 0) {
        return Result<std::vector<StabFrameMotion>>::failure(ErrorCode::NotFound, "No video stream found");
    }

    AVStream* st = fmt_ctx->streams[vstream];
    const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec) {
        return Result<std::vector<StabFrameMotion>>::failure(ErrorCode::HardwareError, "Unsupported video codec");
    }

    AVCodecContext* dec_ctx = avcodec_alloc_context3(codec);
    if (!dec_ctx) {
        return Result<std::vector<StabFrameMotion>>::failure(ErrorCode::InternalError, "Failed to allocate AVCodecContext");
    }
    struct DecGuard {
        AVCodecContext* p = nullptr;
        ~DecGuard() { if (p) avcodec_free_context(&p); }
    } dec_guard{dec_ctx};

    if (avcodec_parameters_to_context(dec_ctx, st->codecpar) < 0 || avcodec_open2(dec_ctx, codec, nullptr) < 0) {
        return Result<std::vector<StabFrameMotion>>::failure(ErrorCode::HardwareError, "Failed to open video decoder");
    }

    AVPacket* pkt = av_packet_alloc();
    AVFrame* frm = av_frame_alloc();
    struct PktFrmGuard {
        AVPacket* p = nullptr;
        AVFrame* f = nullptr;
        ~PktFrmGuard() {
            if (p) av_packet_free(&p);
            if (f) av_frame_free(&f);
        }
    } pf_guard{pkt, frm};

    if (start_ms > 0) {
        const int64_t ts = av_rescale_q(start_ms, AVRational{1, 1000}, st->time_base);
        av_seek_frame(fmt_ctx, vstream, ts, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(dec_ctx);
    }

    // Estimate total frames safely (never divide by zero!)
    double fps = 30.0;
    if (st->avg_frame_rate.num > 0 && st->avg_frame_rate.den > 0) {
        fps = av_q2d(st->avg_frame_rate);
    }
    const int64_t dur_ms = (fmt_ctx->duration > 0) ? (fmt_ctx->duration / 1000) : 0;
    const int64_t range_ms = (end_ms > start_ms) ? (end_ms - start_ms) : std::max<int64_t>(0, dur_ms - start_ms);
    const int64_t est_frames = std::max<int64_t>(1, static_cast<int64_t>(std::llround((static_cast<double>(range_ms) / 1000.0) * fps)));

    bool eof_flushed = false;
    auto readNextLuma = [&](int64_t /*idx*/, cv::Mat& out_gray, int64_t& out_pts_ms, cv::Mat& /*out_bgr*/) -> bool {
        while (true) {
            const int r = avcodec_receive_frame(dec_ctx, frm);
            if (r == 0) {
                const int64_t raw_pts = (frm->best_effort_timestamp != AV_NOPTS_VALUE)
                    ? frm->best_effort_timestamp : frm->pts;
                const int64_t pts_ms = (raw_pts != AV_NOPTS_VALUE)
                    ? av_rescale_q(raw_pts, st->time_base, AVRational{1, 1000})
                    : 0;
                if (pts_ms < start_ms) {
                    av_frame_unref(frm);
                    continue;
                }
                if (end_ms > start_ms && pts_ms > end_ms) {
                    av_frame_unref(frm);
                    return false;
                }
                out_pts_ms = pts_ms;
                // Extract Y (luma) plane directly with zero RGB conversion!
                if (frm->data[0] != nullptr && frm->width > 0 && frm->height > 0 && frm->linesize[0] >= frm->width) {
                    cv::Mat yView(frm->height, frm->width, CV_8UC1, frm->data[0], static_cast<size_t>(frm->linesize[0]));
                    out_gray = yView.clone();
                } else {
                    out_gray.release();
                }
                av_frame_unref(frm);
                return true;
            }
            if (r == AVERROR_EOF) {
                return false;
            }
            if (eof_flushed) {
                return false;
            }

            // Feed next video packet
            bool sent = false;
            while (av_read_frame(fmt_ctx, pkt) >= 0) {
                if (pkt->stream_index == vstream) {
                    avcodec_send_packet(dec_ctx, pkt);
                    av_packet_unref(pkt);
                    sent = true;
                    break;
                }
                av_packet_unref(pkt);
            }
            if (!sent) {
                avcodec_send_packet(dec_ctx, nullptr); // Proper EOF drain!
                eof_flushed = true;
            }
        }
    };

    return analyzeFromProvider(est_frames, readNextLuma, job_ctx);
}

StabTrajectory VideoStabilizer::computeTrajectory(
    const std::vector<StabFrameMotion>& motion,
    const StabilizationSettings& raw_settings,
    int width,
    int height
) {
    const auto t0 = std::chrono::steady_clock::now();
    StabTrajectory traj;
    traj.settings = raw_settings;
    traj.settings.clamp();

    const size_t n = motion.size();
    if (n == 0) {
        return traj;
    }

    // 1. Integrate cumulative camera trajectory (X, Y, A, S)
    std::vector<double> X(n, 0.0), Y(n, 0.0), A(n, 0.0), S(n, 0.0);
    double confSum = 0.0;
    for (size_t i = 0; i < n; ++i) {
        confSum += motion[i].confidence;
        if (i == 0) continue;
        X[i] = X[i - 1] + motion[i].dx;
        Y[i] = Y[i - 1] + motion[i].dy;
        A[i] = A[i - 1] + motion[i].da;
        S[i] = S[i - 1] + motion[i].log_ds;
    }
    traj.avg_confidence = confSum / static_cast<double>(n);

    // 2. Smooth trajectory according to selected StabMode
    std::vector<double> Xs, Ys, As;
    if (traj.settings.mode == StabMode::TripodLock) {
        const double mx = medianOf(X);
        const double my = medianOf(Y);
        const double ma = medianOf(A);
        Xs.assign(n, mx);
        Ys.assign(n, my);
        As.assign(n, ma);
    } else if (traj.settings.mode == StabMode::GaussianSmooth) {
        Xs = smoothGaussian(X, traj.settings.smoothing_frames);
        Ys = smoothGaussian(Y, traj.settings.smoothing_frames);
        As = smoothGaussian(A, traj.settings.smoothing_frames);
    } else {
        // FootballPan (default): Savitzky-Golay degree-2 preserving wing pans
        Xs = smoothSavitzkyGolay2(X, traj.settings.smoothing_frames);
        Ys = smoothSavitzkyGolay2(Y, traj.settings.smoothing_frames);
        As = smoothSavitzkyGolay2(A, traj.settings.smoothing_frames);
    }

    // 3. Build 5-frame feather weights around low-confidence frames & scene cuts
    std::vector<float> feather(n, 1.0f);
    for (size_t i = 0; i < n; ++i) {
        const bool bad = (motion[i].confidence < 0.15f) ||
                         (std::abs(motion[i].dx) > 0.12f) ||
                         (std::abs(motion[i].dy) > 0.12f);
        if (bad) {
            for (int d = -5; d <= 5; ++d) {
                const int j = static_cast<int>(i) + d;
                if (j >= 0 && j < static_cast<int>(n)) {
                    const float w = static_cast<float>(std::abs(d)) / 5.0f;
                    feather[static_cast<size_t>(j)] = std::min(feather[static_cast<size_t>(j)], w);
                }
            }
        }
    }

    // 4. Residual corrections + clamping
    const float maxShift = traj.settings.max_shift_norm;
    const float maxAngleRad = traj.settings.max_angle_deg * kDegToRad;
    const float ar = static_cast<float>(std::max(1, width)) / static_cast<float>(std::max(1, height));

    traj.corrections.resize(n);
    std::vector<float> zReq(n, 1.0f);

    for (size_t i = 0; i < n; ++i) {
        StabFrameCorrection& c = traj.corrections[i];
        c.frame_index = motion[i].frame_index;
        c.pts_ms = motion[i].pts_ms;
        const float fw = feather[i];
        c.cdx = std::clamp(static_cast<float>(Xs[i] - X[i]) * fw, -maxShift, maxShift);
        c.cdy = std::clamp(static_cast<float>(Ys[i] - Y[i]) * fw, -maxShift, maxShift);
        c.cda = std::clamp(static_cast<float>(As[i] - A[i]) * fw, -maxAngleRad, maxAngleRad);
        zReq[i] = calcRequiredZoom(c.cdx, c.cdy, c.cda, ar);
    }

    // 5. Forward-backward asymmetric rate-limited adaptive zoom capped at max_zoom_cap
    const float maxStep = traj.settings.zoom_speed * 0.01f; // e.g. 0.15% / frame
    const float zCap = traj.settings.max_zoom_cap;
    std::vector<float> zFwd(n, 1.0f);
    std::vector<float> zBwd(n, 1.0f);

    for (size_t i = 0; i < n; ++i) {
        const float req = std::min(zCap, std::max(1.0f, zReq[i]));
        if (i == 0) {
            zFwd[i] = req;
        } else {
            zFwd[i] = std::max(req, zFwd[i - 1] - maxStep);
        }
    }
    for (int i = static_cast<int>(n) - 1; i >= 0; --i) {
        const size_t ui = static_cast<size_t>(i);
        const float req = std::min(zCap, std::max(1.0f, zReq[ui]));
        if (i == static_cast<int>(n) - 1) {
            zBwd[ui] = req;
        } else {
            zBwd[ui] = std::max(req, zBwd[ui + 1] - maxStep);
        }
    }

    // 6. Exact 4-corner border-free invariant + bisection backoff alpha(t) whenever zReq > zCap
    for (size_t i = 0; i < n; ++i) {
        StabFrameCorrection& c = traj.corrections[i];
        c.zoom = std::clamp(std::max(zFwd[i], zBwd[i]), 1.0f, zCap);

        if (maxCornerExtent(c.cdx, c.cdy, c.cda, c.zoom, ar) > 1.0f - 1.0e-4f) {
            float lo = 0.0f;
            float hi = 1.0f;
            for (int iter = 0; iter < 14; ++iter) {
                const float mid = 0.5f * (lo + hi);
                if (maxCornerExtent(c.cdx * mid, c.cdy * mid, c.cda * mid, c.zoom, ar) <= 1.0f - 1.0e-4f) {
                    lo = mid;
                } else {
                    hi = mid;
                }
            }
            c.cdx *= lo;
            c.cdy *= lo;
            c.cda *= lo;
        }
    }

    // 7. Compute high-frequency RMS jitter before vs after (second-difference metric)
    if (n >= 3) {
        double sumBefore = 0.0;
        double sumAfter = 0.0;
        for (size_t i = 1; i + 1 < n; ++i) {
            const double d2x0 = X[i + 1] - 2.0 * X[i] + X[i - 1];
            const double d2y0 = Y[i + 1] - 2.0 * Y[i] + Y[i - 1];
            sumBefore += d2x0 * d2x0 + d2y0 * d2y0;

            const double sxPrev = X[i - 1] + traj.corrections[i - 1].cdx;
            const double sxCur  = X[i]     + traj.corrections[i].cdx;
            const double sxNext = X[i + 1] + traj.corrections[i + 1].cdx;
            const double syPrev = Y[i - 1] + traj.corrections[i - 1].cdy;
            const double syCur  = Y[i]     + traj.corrections[i].cdy;
            const double syNext = Y[i + 1] + traj.corrections[i + 1].cdy;

            const double d2x1 = sxNext - 2.0 * sxCur + sxPrev;
            const double d2y1 = syNext - 2.0 * syCur + syPrev;
            sumAfter += d2x1 * d2x1 + d2y1 * d2y1;
        }
        const double denom = static_cast<double>(n - 2);
        traj.rms_jitter_before = std::sqrt(sumBefore / denom);
        traj.rms_jitter_after = std::sqrt(sumAfter / denom);
    }

    traj.pass2_elapsed_ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - t0
    ).count();
    return traj;
}

} // namespace replaylark::vision
