#include <gtest/gtest.h>

#include "core/BackgroundJobManager.hpp"
#include "data/ProjectDatabase.hpp"
#include "vision/VideoStabilizer.hpp"

#include <opencv2/imgproc.hpp>

#include <atomic>
#include <cmath>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <vector>

using namespace replaylark;
using namespace replaylark::core;
using namespace replaylark::vision;

namespace {

// Generates a richly textured synthetic sideline football pitch canvas (960x540)
// so a 640x360 camera window can pan and jitter across it with moving foreground players.
cv::Mat buildSyntheticPitchCanvas() {
    cv::Mat canvas(540, 960, CV_8UC1, cv::Scalar(92));

    // Alternating mowed grass stripes
    for (int x = 0; x < 960; x += 48) {
        cv::rectangle(canvas, cv::Rect(x, 60, 24, 420), cv::Scalar(106), cv::FILLED);
    }

    // Stadium ad boards & stands along top edge (strong static corner anchors!)
    for (int x = 20; x < 940; x += 40) {
        cv::rectangle(canvas, cv::Rect(x, 15, 28, 34), cv::Scalar((x % 80 == 0) ? 215 : 42), cv::FILLED);
        cv::rectangle(canvas, cv::Rect(x + 4, 22, 10, 12), cv::Scalar(160), cv::FILLED);
    }

    // Crisp white pitch markings (touchlines, halfway line, center circle, penalty boxes)
    cv::rectangle(canvas, cv::Rect(60, 75, 840, 390), cv::Scalar(242), 3);
    cv::line(canvas, cv::Point(480, 75), cv::Point(480, 465), cv::Scalar(242), 3);
    cv::circle(canvas, cv::Point(480, 270), 68, cv::Scalar(242), 3);
    cv::rectangle(canvas, cv::Rect(60, 155, 130, 230), cv::Scalar(242), 3);
    cv::rectangle(canvas, cv::Rect(770, 155, 130, 230), cv::Scalar(242), 3);
    cv::rectangle(canvas, cv::Rect(60, 210, 55, 120), cv::Scalar(242), 3);
    cv::rectangle(canvas, cv::Rect(845, 210, 55, 120), cv::Scalar(242), 3);

    // Subtle turf texture markers
    for (int y = 95; y < 450; y += 36) {
        for (int x = 90; x < 880; x += 52) {
            cv::circle(canvas, cv::Point(x, y), 2, cv::Scalar(130), cv::FILLED);
        }
    }
    return canvas;
}

} // namespace

TEST(E5BgTasksVidstabTest, PriorityOrderingPauseResumeAndTerminalCancel) {
    BackgroundJobManager mgr(1);

    std::mutex gateMtx;
    std::condition_variable gateCv;
    bool releaseBlocker = false;
    std::atomic<bool> blockerEntered{false};

    std::mutex orderMtx;
    std::vector<std::string> execOrder;

    // 1. Occupy the single background worker so we can enqueue out-of-order priorities
    const std::string blockerId = mgr.enqueue(
        "proxy",
        "Blocker",
        JobPriority::Proxy,
        [&](JobContext& ctx) {
            blockerEntered.store(true);
            std::unique_lock<std::mutex> lk(gateMtx);
            gateCv.wait(lk, [&]() { return releaseBlocker || ctx.isCancelled(); });
            return true;
        }
    );

    // Wait until blocker starts running
    for (int i = 0; i < 200 && !blockerEntered.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_TRUE(blockerEntered.load());

    // Enqueue in reverse priority order: Proxy, Analysis, Export, Interactive
    const std::string idProxy = mgr.enqueue("proxy", "P3", JobPriority::Proxy, [&](JobContext&) {
        std::lock_guard<std::mutex> lk(orderMtx);
        execOrder.push_back("proxy");
        return true;
    });
    const std::string idAnalysis = mgr.enqueue("stabilize", "P2", JobPriority::Analysis, [&](JobContext&) {
        std::lock_guard<std::mutex> lk(orderMtx);
        execOrder.push_back("analysis");
        return true;
    });
    const std::string idExport = mgr.enqueue("export", "P1", JobPriority::Export, [&](JobContext&) {
        std::lock_guard<std::mutex> lk(orderMtx);
        execOrder.push_back("export");
        return true;
    });
    const std::string idInter = mgr.enqueue("interactive", "P0", JobPriority::Interactive, [&](JobContext&) {
        std::lock_guard<std::mutex> lk(orderMtx);
        execOrder.push_back("interactive");
        return true;
    });

    // Release blocker
    {
        std::lock_guard<std::mutex> lk(gateMtx);
        releaseBlocker = true;
    }
    gateCv.notify_all();

    ASSERT_TRUE(mgr.waitForJob(blockerId, 5000));
    ASSERT_TRUE(mgr.waitForJob(idInter, 5000));
    ASSERT_TRUE(mgr.waitForJob(idExport, 5000));
    ASSERT_TRUE(mgr.waitForJob(idAnalysis, 5000));
    ASSERT_TRUE(mgr.waitForJob(idProxy, 5000));

    ASSERT_EQ(execOrder.size(), 4u);
    EXPECT_EQ(execOrder[0], "interactive");
    EXPECT_EQ(execOrder[1], "export");
    EXPECT_EQ(execOrder[2], "analysis");
    EXPECT_EQ(execOrder[3], "proxy");

    // 2. Test Pause / Resume via CV + Cancel NEVER overwritten by Done
    std::atomic<int> stepsRun{0};
    std::atomic<bool> reachedMid{false};
    const std::string cancelJobId = mgr.enqueue(
        "stabilize",
        "PauseCancelJob",
        JobPriority::Analysis,
        [&](JobContext& ctx) {
            for (int i = 0; i < 50; ++i) {
                if (!ctx.checkPausedOrCancelled()) {
                    // Even if caller mistakenly returns true after cancellation,
                    // BackgroundJobManager MUST keep state == Cancelled!
                    return true;
                }
                stepsRun.fetch_add(1);
                if (i == 2) reachedMid.store(true);
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return true;
        }
    );

    for (int i = 0; i < 200 && !reachedMid.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_TRUE(mgr.pause(cancelJobId));
    auto pausedSnap = mgr.getSnapshot(cancelJobId);
    ASSERT_TRUE(pausedSnap.has_value());
    EXPECT_EQ(pausedSnap->state, JobState::Paused);

    EXPECT_TRUE(mgr.resume(cancelJobId));
    EXPECT_TRUE(mgr.cancel(cancelJobId));
    ASSERT_TRUE(mgr.waitForJob(cancelJobId, 5000));

    auto finalSnap = mgr.getSnapshot(cancelJobId);
    ASSERT_TRUE(finalSnap.has_value());
    EXPECT_EQ(finalSnap->state, JobState::Cancelled);

    mgr.shutdown();
}

TEST(E5BgTasksVidstabTest, SyntheticShakySidelineJitterReductionAndBorderFreeInvariant) {
    const cv::Mat canvas = buildSyntheticPitchCanvas();
    const int viewW = 640;
    const int viewH = 360;
    const int totalFrames = 75;

    // Generate synthetic shaky sideline footage: smooth wing pan + +-14 px jitter + +-2.5 deg roll + moving players
    auto provider = [&](int64_t idx, cv::Mat& out_gray, int64_t& out_pts_ms, cv::Mat& /*out_bgr*/) -> bool {
        if (idx >= totalFrames) return false;
        out_pts_ms = idx * 33;

        const double t = static_cast<double>(idx);
        const double panX = 120.0 + t * 1.1; // smooth horizontal pan
        const double jitterX = 12.0 * std::sin(t * 1.9) + 4.0 * std::cos(t * 2.7);
        const double jitterY = 9.0 * std::cos(t * 2.1) + 3.0 * std::sin(t * 1.4);
        const double jitterDeg = 2.2 * std::sin(t * 1.7);

        const cv::Point2f center(static_cast<float>(panX + viewW * 0.5 + jitterX),
                                 static_cast<float>(90.0 + viewH * 0.5 + jitterY));
        cv::Mat rot = cv::getRotationMatrix2D(center, jitterDeg, 1.0);
        rot.at<double>(0, 2) -= (center.x - viewW * 0.5);
        rot.at<double>(1, 2) -= (center.y - viewH * 0.5);

        cv::warpAffine(canvas, out_gray, rot, cv::Size(viewW, viewH), cv::INTER_LINEAR, cv::BORDER_REPLICATE);

        // Draw 6 moving foreground player blobs (must be rejected by RANSAC + grid seeding!)
        for (int p = 0; p < 6; ++p) {
            const int px = static_cast<int>(std::fmod(100.0 + p * 85.0 + t * (p % 2 == 0 ? 5.5 : -4.5) + 640.0, 560.0)) + 40;
            const int py = 140 + (p % 3) * 60;
            cv::circle(out_gray, cv::Point(px, py), 11, cv::Scalar(25), cv::FILLED);
        }
        return true;
    };

    const auto motionRes = VideoStabilizer::analyzeFromProvider(totalFrames, provider, nullptr);
    ASSERT_TRUE(motionRes.ok()) << motionRes.error().message;
    ASSERT_EQ(motionRes.value().size(), static_cast<size_t>(totalFrames));

    StabilizationSettings cfg;
    cfg.enabled = true;
    cfg.mode = StabMode::FootballPan;
    cfg.smoothing_frames = 18;
    cfg.max_zoom_cap = 1.12f;
    cfg.zoom_speed = 0.15f;

    const StabTrajectory traj = VideoStabilizer::computeTrajectory(motionRes.value(), cfg, viewW, viewH);
    ASSERT_EQ(traj.corrections.size(), static_cast<size_t>(totalFrames));
    EXPECT_GT(traj.avg_confidence, 0.5);
    EXPECT_GT(traj.rms_jitter_before, 0.005);

    const double reduction = 1.0 - (traj.rms_jitter_after / std::max(1.0e-9, traj.rms_jitter_before));
    EXPECT_GE(reduction, 0.75) << "Expected >= 75% RMS jitter reduction, got " << (reduction * 100.0) << "%";

    // Verify exact 4-corner border-free invariant under max_zoom_cap = 1.12x for EVERY frame!
    const float ar = static_cast<float>(viewW) / static_cast<float>(viewH);
    for (const auto& c : traj.corrections) {
        EXPECT_LE(c.zoom, cfg.max_zoom_cap + 1.0e-4f);
        const float ext = VideoStabilizer::maxCornerExtent(c.cdx, c.cdy, c.cda, c.zoom, ar);
        EXPECT_LE(ext, 1.0001f) << "Black border detected at frame " << c.frame_index << " (extent=" << ext << ")";
    }
}

TEST(E5BgTasksVidstabTest, CorruptShortClipSafetyAndSqliteRoundTrip) {
    // 1. 0-frame clip returns clean error without divide-by-zero
    auto emptyRes = VideoStabilizer::analyzeFromProvider(
        0,
        [](int64_t, cv::Mat&, int64_t&, cv::Mat&) { return false; },
        nullptr
    );
    EXPECT_FALSE(emptyRes.ok());

    // 2. Dropped/null mid-frames advance frame_index cleanly and record 0-confidence
    const cv::Mat frame = buildSyntheticPitchCanvas()(cv::Rect(0, 0, 640, 360)).clone();
    auto dropRes = VideoStabilizer::analyzeFromProvider(
        5,
        [&](int64_t idx, cv::Mat& out_gray, int64_t& out_pts_ms, cv::Mat&) {
            if (idx >= 5) return false;
            out_pts_ms = idx * 33;
            if (idx == 2) {
                out_gray.release(); // simulate corrupt/dropped frame
            } else {
                out_gray = frame.clone();
            }
            return true;
        },
        nullptr
    );
    ASSERT_TRUE(dropRes.ok());
    ASSERT_EQ(dropRes.value().size(), 5u);
    EXPECT_FLOAT_EQ(dropRes.value()[2].confidence, 0.0f);
    EXPECT_EQ(dropRes.value()[2].frame_index, 2);

    // 3. SQLite clip_stabilization_motion & settings round-trip
    const auto tmpDir = std::filesystem::temp_directory_path() / "replaylark_test_e5_db";
    std::error_code ec;
    std::filesystem::remove_all(tmpDir, ec);
    std::filesystem::create_directories(tmpDir, ec);

    {
        ProjectDatabase db;
        ASSERT_TRUE(db.open(tmpDir).ok());

        std::vector<ProjectDatabase::StabilizationMotionRow> rows;
        for (const auto& r : dropRes.value()) {
            rows.push_back(ProjectDatabase::StabilizationMotionRow{
                r.frame_index, r.pts_ms, r.dx, r.dy, r.da, r.log_ds, r.inliers, r.confidence
            });
        }
        ASSERT_TRUE(db.saveStabilizationMotion("strip_v0", rows).ok());

        StabilizationSettings cfg;
        cfg.enabled = true;
        cfg.mode = StabMode::TripodLock;
        cfg.smoothing_frames = 25;
        cfg.max_zoom_cap = 1.15f;
        ASSERT_TRUE(db.saveStabilizationSettings("strip_v0", cfg.toJson().dump()).ok());

        auto loadedMotion = db.loadStabilizationMotion("strip_v0");
        ASSERT_TRUE(loadedMotion.ok());
        ASSERT_EQ(loadedMotion.value().size(), 5u);
        EXPECT_EQ(loadedMotion.value()[2].frame_index, 2);

        auto loadedSet = db.loadStabilizationSettings("strip_v0");
        ASSERT_TRUE(loadedSet.ok());
        ASSERT_TRUE(loadedSet.value().has_value());
        auto parsedCfg = StabilizationSettings::fromJson(nlohmann::json::parse(*loadedSet.value()));
        EXPECT_TRUE(parsedCfg.enabled);
        EXPECT_EQ(parsedCfg.mode, StabMode::TripodLock);
        EXPECT_EQ(parsedCfg.smoothing_frames, 25);

        ASSERT_TRUE(db.deleteStabilizationData("strip_v0").ok());
        auto afterDel = db.loadStabilizationMotion("strip_v0");
        ASSERT_TRUE(afterDel.ok());
        EXPECT_TRUE(afterDel.value().empty());
        db.close();
    }

    std::filesystem::remove_all(tmpDir, ec);
}
