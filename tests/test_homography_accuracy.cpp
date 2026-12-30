#include "vision/CameraMotionTracker.hpp"
#include "vision/ClassicalTracker.hpp"
#include "vision/HomographySolver.hpp"
#include "vision/PitchAutoDetector.hpp"
#include "vision/PitchModel.hpp"
#include "vision/TrackKeyframeEditor.hpp"
#include "vision/TurfSegmentation.hpp"

#include <gtest/gtest.h>
#include <opencv2/imgproc.hpp>

#include <cmath>
#include <filesystem>
#include <vector>

namespace {

using namespace replaylark;
using namespace replaylark::vision;

// Synthesizes a realistic broadcast camera perspective projection (pitch meters -> image px)
// for a 105m x 68m FIFA pitch viewed from an elevated main-stand camera.
Mat3x3 makeSyntheticBroadcastHomography(int width, int height, double pan_x_m = 0.0) {
    // Camera at (52.5 + pan_x_m, 95.0, 26.0) looking toward (52.5 + pan_x_m, 34.0, 0.0).
    // Build exact projective matrix mapping pitch plane (X, Y, 0, 1) -> (u, v, 1).
    const double cx_cam = 52.5 + pan_x_m;
    const double cy_cam = 95.0;
    const double cz_cam = 26.0;

    const double tx = 52.5 + pan_x_m;
    const double ty = 34.0;
    const double tz = 0.0;

    // Camera basis vectors (forward z_c, right x_c, down y_c).
    double fx = tx - cx_cam;
    double fy = ty - cy_cam;
    double fz = tz - cz_cam;
    const double flen = std::sqrt(fx * fx + fy * fy + fz * fz);
    fx /= flen; fy /= flen; fz /= flen;

    // World up = (0, 0, 1). Right = forward x up.
    double rx = fy * 1.0 - fz * 0.0;
    double ry = fz * 0.0 - fx * 1.0;
    double rz = fx * 0.0 - fy * 0.0;
    const double rlen = std::sqrt(rx * rx + ry * ry + rz * rz);
    rx /= rlen; ry /= rlen; rz /= rlen;

    // Camera down = forward x right (so +v goes downward in image).
    const double dx = fy * rz - fz * ry;
    const double dy = fz * rx - fx * rz;
    const double dz = fx * ry - fy * rx;

    const double focal = static_cast<double>(width) * 0.92;
    const double pp_x = static_cast<double>(width) * 0.5;
    const double pp_y = static_cast<double>(height) * 0.52;

    // For a point P = (X, Y, 0) on the ground plane:
    // p_cam = [r . (P - C), d . (P - C), f . (P - C)]^T
    const double r_dot_c = rx * cx_cam + ry * cy_cam + rz * cz_cam;
    const double d_dot_c = dx * cx_cam + dy * cy_cam + dz * cz_cam;
    const double f_dot_c = fx * cx_cam + fy * cy_cam + fz * cz_cam;

    // H = K * [r_x r_y -r.C; d_x d_y -d.C; f_x f_y -f.C]
    double h[9] = {
        focal * rx + pp_x * fx, focal * ry + pp_x * fy, -focal * r_dot_c - pp_x * f_dot_c,
        focal * dx + pp_y * fx, focal * dy + pp_y * fy, -focal * d_dot_c - pp_y * f_dot_c,
        fx,                     fy,                     -f_dot_c
    };

    const double norm = (std::abs(h[8]) > 1e-9) ? h[8] : 1.0;
    Mat3x3 out;
    for (int i = 0; i < 9; ++i) {
        out.m[static_cast<size_t>(i)] = static_cast<float>(h[i] / norm);
    }
    return out;
}

// Renders a textured synthetic football pitch frame from a pitch->image homography
// so Shi-Tomasi corners and pyramidal LK optical flow have realistic pitch features.
cv::Mat renderSyntheticPitchFrame(
    int width,
    int height,
    const Mat3x3& H_pitch_to_img,
    const PitchModel& pitch
) {
    cv::Mat frame(height, width, CV_8UC3, cv::Scalar(22, 26, 28));

    auto proj = [&](float mx, float my) -> cv::Point {
        const auto p = HomographySolver::pitchToImage(H_pitch_to_img, Vec2{mx, my});
        if (!p.has_value()) {
            return cv::Point(0, 0);
        }
        return cv::Point(static_cast<int>(std::lround(p->x)), static_cast<int>(std::lround(p->y)));
    };

    const float L = pitch.lengthMeters();
    const float W = pitch.widthMeters();

    // Draw mowed grass stripes across pitch.
    constexpr int kStripes = 18;
    const float stripe_w = L / static_cast<float>(kStripes);
    for (int i = 0; i < kStripes; ++i) {
        const float x0 = static_cast<float>(i) * stripe_w;
        const float x1 = x0 + stripe_w;
        const std::vector<cv::Point> poly = {
            proj(x0, 0.0f), proj(x1, 0.0f), proj(x1, W), proj(x0, W)
        };
        const cv::Scalar col = (i % 2 == 0) ? cv::Scalar(48, 128, 52) : cv::Scalar(42, 114, 46);
        cv::fillConvexPoly(frame, poly, col, cv::LINE_AA);
    }

    // Draw subtle turf texture markers (grass blade variation / grid intersections)
    // to mimic real stadium grass texture for sparse LK optical flow.
    for (int gx = 3; gx < static_cast<int>(L); gx += 4) {
        for (int gy = 3; gy < static_cast<int>(W); gy += 4) {
            const cv::Point p = proj(static_cast<float>(gx), static_cast<float>(gy));
            if (p.x >= 4 && p.x < width - 4 && p.y >= 4 && p.y < height - 4) {
                const int shade = ((gx * 13 + gy * 7) % 2 == 0) ? 18 : -16;
                const cv::Scalar dot_col(
                    std::clamp(45 + shade, 15, 90),
                    std::clamp(122 + shade, 80, 165),
                    std::clamp(48 + shade, 15, 90)
                );
                cv::circle(frame, p, 2, dot_col, -1, cv::LINE_AA);
            }
        }
    }

    // Draw crisp white pitch lines.
    const cv::Scalar white(242, 245, 242);
    auto drawLineM = [&](float x0, float y0, float x1, float y1) {
        cv::line(frame, proj(x0, y0), proj(x1, y1), white, 2, cv::LINE_AA);
    };

    // Outer boundary & halfway line.
    drawLineM(0.0f, 0.0f, L, 0.0f);
    drawLineM(L, 0.0f, L, W);
    drawLineM(L, W, 0.0f, W);
    drawLineM(0.0f, W, 0.0f, 0.0f);
    drawLineM(L * 0.5f, 0.0f, L * 0.5f, W);

    // Penalty boxes & 6-yard boxes.
    const auto& mk = pitch.markings();
    const float pa_top = 0.5f * (W - mk.penalty_area_width);
    const float pa_bot = 0.5f * (W + mk.penalty_area_width);
    drawLineM(0.0f, pa_top, mk.penalty_area_depth, pa_top);
    drawLineM(mk.penalty_area_depth, pa_top, mk.penalty_area_depth, pa_bot);
    drawLineM(mk.penalty_area_depth, pa_bot, 0.0f, pa_bot);

    drawLineM(L, pa_top, L - mk.penalty_area_depth, pa_top);
    drawLineM(L - mk.penalty_area_depth, pa_top, L - mk.penalty_area_depth, pa_bot);
    drawLineM(L - mk.penalty_area_depth, pa_bot, L, pa_bot);

    // Center circle polygon.
    constexpr int kSegs = 36;
    for (int i = 0; i < kSegs; ++i) {
        const float a0 = static_cast<float>(i) * 6.2831853f / static_cast<float>(kSegs);
        const float a1 = static_cast<float>(i + 1) * 6.2831853f / static_cast<float>(kSegs);
        drawLineM(
            0.5f * L + mk.center_circle_radius * std::cos(a0),
            0.5f * W + mk.center_circle_radius * std::sin(a0),
            0.5f * L + mk.center_circle_radius * std::cos(a1),
            0.5f * W + mk.center_circle_radius * std::sin(a1)
        );
    }

    return frame;
}

cv::Mat renderSyntheticPlayerFrame(int width, int height, float player_cx, float player_cy) {
    cv::Mat frame(height, width, CV_8UC3, cv::Scalar(44, 122, 48));
    // Subtle background turf stripes.
    for (int x = 0; x < width; x += 64) {
        cv::rectangle(frame, cv::Rect(x, 0, 32, height), cv::Scalar(40, 114, 44), -1);
    }

    // Distinct high-contrast player kit (royal indigo jersey + white shorts + dark boots).
    const int cx = static_cast<int>(std::lround(player_cx));
    const int cy = static_cast<int>(std::lround(player_cy));
    cv::rectangle(frame, cv::Rect(cx - 12, cy - 28, 24, 24), cv::Scalar(160, 40, 55), -1);
    cv::rectangle(frame, cv::Rect(cx - 10, cy - 4, 20, 14), cv::Scalar(235, 235, 240), -1);
    cv::circle(frame, cv::Point(cx, cy - 34), 7, cv::Scalar(170, 195, 225), -1);
    cv::rectangle(frame, cv::Rect(cx - 9, cy + 10, 7, 16), cv::Scalar(35, 35, 45), -1);
    cv::rectangle(frame, cv::Rect(cx + 2, cy + 10, 7, 16), cv::Scalar(35, 35, 45), -1);
    // Jersey number stripe for distinctive template gradient.
    cv::line(frame, cv::Point(cx - 6, cy - 22), cv::Point(cx + 6, cy - 10), cv::Scalar(240, 210, 90), 2);
    return frame;
}

TEST(VisionPitchModel, LoadsFifaAndFutsalBlueprints) {
    const auto fifa_res = PitchModel::loadFromFile(
        std::filesystem::path("assets/templates/pitch_blueprints/FIFA_105x68.json")
    );
    ASSERT_TRUE(fifa_res.ok()) << fifa_res.error().message;
    EXPECT_FLOAT_EQ(fifa_res.value().lengthMeters(), 105.0f);
    EXPECT_FLOAT_EQ(fifa_res.value().widthMeters(), 68.0f);
    EXPECT_TRUE(fifa_res.value().landmark("penalty_box_left_top_inner").has_value());
    EXPECT_TRUE(fifa_res.value().landmark("goal_box_right_bottom_inner").has_value());
    EXPECT_TRUE(fifa_res.value().landmark("center_circle_top").has_value());
    EXPECT_NEAR(
        PitchModel::distanceMeters(Vec2{10.0f, 20.0f}, Vec2{28.0f, 20.0f}),
        18.0f,
        1e-4f
    );

    const auto futsal_res = PitchModel::loadFromFile(
        std::filesystem::path("assets/templates/pitch_blueprints/Futsal_40x20.json")
    );
    ASSERT_TRUE(futsal_res.ok()) << futsal_res.error().message;
    EXPECT_FLOAT_EQ(futsal_res.value().lengthMeters(), 40.0f);
    EXPECT_FLOAT_EQ(futsal_res.value().widthMeters(), 20.0f);
    EXPECT_TRUE(futsal_res.value().landmark("second_penalty_spot_left").has_value());
}

TEST(VisionHomography, AccuracyRulerAndResolutionScaling) {
    const PitchModel pitch = PitchModel::createFifa105x68();
    const Mat3x3 gt_p2i_720p = makeSyntheticBroadcastHomography(1280, 720, 0.0);

    const std::vector<std::string> landmark_keys = {
        "halfway_top",
        "halfway_bottom",
        "penalty_box_left_top_inner",
        "penalty_box_left_bottom_inner",
        "penalty_box_right_top_inner",
        "penalty_box_right_bottom_inner"
    };

    std::vector<PointCorrespondence> corrs_720p;
    for (const auto& k : landmark_keys) {
        const auto m_opt = pitch.landmark(k);
        ASSERT_TRUE(m_opt.has_value());
        const auto px_opt = HomographySolver::pitchToImage(gt_p2i_720p, *m_opt);
        ASSERT_TRUE(px_opt.has_value());
        corrs_720p.push_back(PointCorrespondence{*px_opt, *m_opt});
    }

    const auto solved = HomographySolver::solve(corrs_720p, 3.0);
    ASSERT_TRUE(solved.ok()) << solved.error().message;

    // 1) Reprojection error < 1.0 px.
    EXPECT_LT(solved.value().reprojection_error_px, 1.0);

    // 2) Real-world Ruler distance between two players 18.0 m apart within < 2.0% error.
    const Vec2 p1_m{43.5f, 29.0f};
    const Vec2 p2_m{61.5f, 29.0f}; // Exactly 18.0 m apart.
    const auto p1_px = HomographySolver::pitchToImage(gt_p2i_720p, p1_m);
    const auto p2_px = HomographySolver::pitchToImage(gt_p2i_720p, p2_m);
    ASSERT_TRUE(p1_px.has_value() && p2_px.has_value());

    const auto p1_est = HomographySolver::imageToPitch(solved.value().image_to_pitch, *p1_px);
    const auto p2_est = HomographySolver::imageToPitch(solved.value().image_to_pitch, *p2_px);
    ASSERT_TRUE(p1_est.has_value() && p2_est.has_value());

    const float measured_m = PitchModel::distanceMeters(*p1_est, *p2_est);
    EXPECT_GE(measured_m, 17.64f);
    EXPECT_LE(measured_m, 18.36f);

    // 3) scaleHomographyForResolution from 1280x720 to 1920x1080 preserves < 0.5 px accuracy.
    const Mat3x3 H_1080p_i2p = HomographySolver::scaleHomographyForResolution(
        solved.value().image_to_pitch,
        1280,
        720,
        1920,
        1080
    );
    const auto H_1080p_p2i = HomographySolver::invert(H_1080p_i2p);
    ASSERT_TRUE(H_1080p_p2i.has_value());

    const Mat3x3 gt_p2i_1080p = makeSyntheticBroadcastHomography(1920, 1080, 0.0);
    std::vector<PointCorrespondence> corrs_1080p;
    for (const auto& k : landmark_keys) {
        const auto m_opt = pitch.landmark(k);
        const auto px_1080 = HomographySolver::pitchToImage(gt_p2i_1080p, *m_opt);
        ASSERT_TRUE(px_1080.has_value());
        corrs_1080p.push_back(PointCorrespondence{*px_1080, *m_opt});
    }
    const double scaled_err_px = HomographySolver::computeReprojectionErrorPx(*H_1080p_p2i, corrs_1080p);
    EXPECT_LT(scaled_err_px, 0.5);

    // Reject collinear calibration points cleanly.
    std::vector<PointCorrespondence> collinear = {
        {Vec2{100.0f, 100.0f}, Vec2{0.0f, 0.0f}},
        {Vec2{200.0f, 100.0f}, Vec2{10.0f, 0.0f}},
        {Vec2{300.0f, 100.0f}, Vec2{20.0f, 0.0f}},
        {Vec2{400.0f, 100.0f}, Vec2{30.0f, 0.0f}}
    };
    EXPECT_FALSE(HomographySolver::solve(collinear, 3.0).ok());
}

TEST(VisionCameraMotion, TracksSyntheticPanWithin2PxDrift) {
    const PitchModel pitch = PitchModel::createFifa105x68();
    constexpr int kW = 960;
    constexpr int kH = 540;

    const Mat3x3 H0_p2i = makeSyntheticBroadcastHomography(kW, kH, 0.0);
    const auto H0_i2p = HomographySolver::invert(H0_p2i);
    ASSERT_TRUE(H0_i2p.has_value());

    const cv::Mat frame0 = renderSyntheticPitchFrame(kW, kH, H0_p2i, pitch);
    CameraMotionTracker tracker;
    tracker.reset(frame0, *H0_i2p, 0, 0);

    // Track 10 frames of smooth horizontal camera pan (0.6 m per frame = 6.0 m total pan).
    double max_drift_px = 0.0;
    const Vec2 probe_pitch = Vec2{52.5f, 34.0f}; // Center spot.

    for (int f = 1; f <= 10; ++f) {
        const double pan_m = static_cast<double>(f) * 0.6;
        const Mat3x3 gt_p2i = makeSyntheticBroadcastHomography(kW, kH, pan_m);
        const cv::Mat frame = renderSyntheticPitchFrame(kW, kH, gt_p2i, pitch);

        const auto res = tracker.trackNextFrame(frame, f, f * 33);
        ASSERT_FALSE(res.drift_flagged) << "Drift flagged at frame " << f << ": " << res.drift_reason;
        EXPECT_GE(res.inlier_count, 12);

        const auto gt_px = HomographySolver::pitchToImage(gt_p2i, probe_pitch);
        const auto est_px = HomographySolver::pitchToImage(res.pitch_to_image, probe_pitch);
        ASSERT_TRUE(gt_px.has_value() && est_px.has_value());

        const double err = std::hypot(
            static_cast<double>(gt_px->x - est_px->x),
            static_cast<double>(gt_px->y - est_px->y)
        );
        max_drift_px = std::max(max_drift_px, err);
    }

    EXPECT_LT(max_drift_px, 2.0);
}

TEST(VisionTurfAndAutoDetector, EstimatesTurfAndHandlesNoisyFrames) {
    const PitchModel pitch = PitchModel::createFifa105x68();
    const Mat3x3 gt_p2i = makeSyntheticBroadcastHomography(640, 360, 0.0);
    const cv::Mat frame = renderSyntheticPitchFrame(640, 360, gt_p2i, pitch);

    const TurfHsvParams params = TurfSegmentation::estimateFromPitchInterior(frame, gt_p2i, pitch);
    EXPECT_LT(params.h_min, params.h_max);
    EXPECT_GE(params.h_min, 25.0f);
    EXPECT_LE(params.h_max, 92.0f);
    EXPECT_LE(params.h_max - params.h_min, 42.0f);
    EXPECT_GE(params.s_min, 35.0f);
    EXPECT_GE(params.v_min, 25.0f);

    const cv::Mat mask = TurfSegmentation::buildTurfMask(frame, params);
    ASSERT_FALSE(mask.empty());
    EXPECT_GT(cv::countNonZero(mask), 5000);

    // Mixed non-grass (yellow/cyan/white/red LED boards & crowd) + green pitch must stay tight.
    cv::Mat mixed(360, 640, CV_8UC3, cv::Scalar(42, 128, 48));
    cv::rectangle(mixed, cv::Rect(0, 0, 640, 90), cv::Scalar(20, 210, 235), -1);   // Bright yellow/orange LED
    cv::rectangle(mixed, cv::Rect(0, 90, 220, 70), cv::Scalar(230, 200, 30), -1); // Bright cyan banner
    cv::rectangle(mixed, cv::Rect(220, 90, 200, 70), cv::Scalar(240, 240, 240), -1); // White overlay
    cv::rectangle(mixed, cv::Rect(420, 90, 220, 70), cv::Scalar(40, 40, 220), -1); // Red kit/board
    const TurfHsvParams mixed_params = TurfSegmentation::estimateFromFrame(mixed);
    EXPECT_GE(mixed_params.h_min, 25.0f);
    EXPECT_LE(mixed_params.h_max, 92.0f);
    EXPECT_LE(mixed_params.h_max - mixed_params.h_min, 42.0f);
    EXPECT_GE(mixed_params.s_min, 35.0f);
    EXPECT_GE(mixed_params.v_min, 25.0f);

    // Non-grass close-up (< 8% grass) must return safe stadium-turf fallback.
    const cv::Mat no_grass(360, 640, CV_8UC3, cv::Scalar(200, 40, 40));
    const TurfHsvParams fb = TurfSegmentation::estimateFromFrame(no_grass);
    EXPECT_FLOAT_EQ(fb.h_min, 32.0f);
    EXPECT_FLOAT_EQ(fb.h_max, 82.0f);
    EXPECT_FLOAT_EQ(fb.s_min, 40.0f);
    EXPECT_FLOAT_EQ(fb.v_min, 35.0f);

    // PitchAutoDetector must return std::nullopt cleanly on dark/noisy non-pitch frame.
    PitchAutoDetector detector;
    const cv::Mat dark_noise(360, 640, CV_8UC3, cv::Scalar(12, 12, 12));
    EXPECT_FALSE(detector.detect(dark_noise, pitch).has_value());
}

TEST(VisionPlayerTracker, ZeroVramTrackingAndKeyframeCorrection) {
    ClassicalTracker tracker(ClassicalTrackerAlgorithm::KCF);
    EXPECT_EQ(tracker.vramEstimateMb(), 0u);
    EXPECT_EQ(tracker.backendKind(), TrackerBackendKind::ClassicalOpenCV);

    constexpr int kW = 640;
    constexpr int kH = 360;
    const float start_x = 180.0f;
    const float start_y = 180.0f;
    const float vx = 5.0f;
    const float vy = 1.5f;

    std::vector<cv::Mat> frames;
    frames.reserve(21);
    for (int f = 0; f <= 20; ++f) {
        frames.push_back(renderSyntheticPlayerFrame(
            kW,
            kH,
            start_x + static_cast<float>(f) * vx,
            start_y + static_cast<float>(f) * vy
        ));
    }

    const RectF init_roi{start_x - 16.0f, start_y - 44.0f, 32.0f, 74.0f};
    ASSERT_TRUE(tracker.init(frames[0], init_roi).ok());

    // Confirm clamped <= 256x256 local search window.
    const cv::Rect win = tracker.currentSearchWindow();
    EXPECT_LE(win.width, ClassicalTracker::kMaxSearchWindowSize);
    EXPECT_LE(win.height, ClassicalTracker::kMaxSearchWindowSize);

    TrackKeyframeEditor editor;
    editor.upsertKeyframe(TrackKeyframe{
        0, 0, TrackKeyframeEditor::footFromRoi(init_roi), init_roi, 1.0f, true
    });

    for (int f = 1; f <= 20; ++f) {
        RectF out_roi;
        float out_conf = 0.0f;
        const bool ok = tracker.update(frames[static_cast<size_t>(f)], out_roi, out_conf);
        ASSERT_TRUE(ok) << "Tracker failed at frame " << f;

        const Vec2 foot = TrackKeyframeEditor::footFromRoi(out_roi);
        editor.upsertKeyframe(TrackKeyframe{f, f * 33, foot, out_roi, out_conf, false});

        const float gt_cx = start_x + static_cast<float>(f) * vx;
        const float gt_foot_y = start_y + static_cast<float>(f) * vy + 30.0f;
        const float err = std::hypot(foot.x - gt_cx, foot.y - gt_foot_y);
        EXPECT_LT(err, 12.0f) << "Tracking error too high at frame " << f;
    }

    // Simulate manual correction at frame 10 and re-track forward cleanly.
    const float corr_x = start_x + 10.0f * vx;
    const float corr_foot_y = start_y + 10.0f * vy + 30.0f;
    const RectF corr_roi = TrackKeyframeEditor::roiFromFoot(Vec2{corr_x, corr_foot_y}, 32.0f, 74.0f);
    editor.correctPosition(10, Vec2{corr_x, corr_foot_y}, corr_roi, 330);

    const int retracked = editor.retrackForwardFromAnchor(
        10,
        20,
        tracker,
        [&](int64_t idx, cv::Mat& out_f, TimecodeMs& out_ms) {
            if (idx < 0 || idx >= static_cast<int64_t>(frames.size())) {
                return false;
            }
            out_f = frames[static_cast<size_t>(idx)];
            out_ms = idx * 33;
            return true;
        }
    );
    EXPECT_EQ(retracked, 10);

    const auto sampled_20 = editor.sampleEntityPosition(20);
    ASSERT_TRUE(sampled_20.has_value());
    const float err_20 = std::hypot(
        sampled_20->x - (start_x + 20.0f * vx),
        sampled_20->y - (start_y + 20.0f * vy + 30.0f)
    );
    EXPECT_LT(err_20, 12.0f);

    // Verify forgetPlayer() detaches for static stop-frame positioning.
    editor.forgetPlayer();
    EXPECT_TRUE(editor.isDetached());
    EXPECT_TRUE(editor.isManualMode());
}

} // namespace
