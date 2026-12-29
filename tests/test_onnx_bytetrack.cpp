#include "vision/ByteTracker.hpp"
#include "vision/ClassicalTracker.hpp"
#include "vision/OnnxDetectorTracker.hpp"
#include "vision/PitchAutoDetector.hpp"

#include <gtest/gtest.h>
#include <opencv2/core.hpp>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <vector>

namespace {

using namespace replaylark;
using namespace replaylark::vision;

TEST(ByteTrackerTest, StableIdsAcross30FramesWithOcclusionAndCrossing) {
    ByteTracker tracker;

    // Two players moving along crossing linear paths across 30 frames:
    // Player A: (100, 140) -> moving (+12, +4) px/frame
    // Player B: (440, 140) -> moving (-12, +4) px/frame
    // They cross near frame 14..15, and Player A has a 4-frame full occlusion (frames 12..15).
    int id_a_before = -1;
    int id_b_before = -1;
    int id_a_after = -1;
    int id_b_after = -1;

    for (int f = 0; f < 30; ++f) {
        const RectF box_a{
            100.0f + static_cast<float>(f) * 12.0f,
            140.0f + static_cast<float>(f) * 4.0f,
            34.0f,
            76.0f
        };
        const RectF box_b{
            440.0f - static_cast<float>(f) * 12.0f,
            140.0f + static_cast<float>(f) * 4.0f,
            34.0f,
            76.0f
        };

        std::vector<Detection> dets;
        const bool a_occluded = (f >= 12 && f <= 15);
        if (!a_occluded) {
            // Exercise Stage-2 low-confidence association on frame 22.
            const float score_a = (f == 22) ? 0.30f : 0.88f;
            dets.push_back(Detection{box_a, score_a, 0});
        }
        dets.push_back(Detection{box_b, 0.90f, 0});

        const auto tracked = tracker.update(dets);

        for (const auto& t : tracked) {
            // Verify foot anchor mapping: (box.x + box.w * 0.5f, box.y + box.h).
            EXPECT_NEAR(t.foot_px.x, t.box.x + 0.5f * t.box.w, 1e-3f);
            EXPECT_NEAR(t.foot_px.y, t.box.y + t.box.h, 1e-3f);

            const float iou_a = ByteTracker::computeIoU(t.box, box_a);
            const float iou_b = ByteTracker::computeIoU(t.box, box_b);
            if (f == 5) {
                if (iou_a > 0.5f) id_a_before = t.track_id;
                if (iou_b > 0.5f) id_b_before = t.track_id;
            } else if (f == 25) {
                if (iou_a > 0.5f) id_a_after = t.track_id;
                if (iou_b > 0.5f) id_b_after = t.track_id;
            }
        }
    }

    EXPECT_GT(id_a_before, 0);
    EXPECT_GT(id_b_before, 0);
    EXPECT_NE(id_a_before, id_b_before);
    EXPECT_EQ(id_a_before, id_a_after);
    EXPECT_EQ(id_b_before, id_b_after);
}

TEST(OnnxDetectorTrackerTest, ProbeRuntimeAndFallbackOnMissingOrZeroByteModel) {
    EXPECT_TRUE(OnnxRuntimeSupport::isCompiledWithOnnxRuntime());

    const ActiveExecutionProvider ep = OnnxRuntimeSupport::probeAvailableProvider(
        ExecutionProviderPreference::AutoDirectML,
        4,
        0
    );
    EXPECT_TRUE(ep == ActiveExecutionProvider::DirectML || ep == ActiveExecutionProvider::Cpu);

    // 1. Missing model path -> ErrorCode::ModelNotFound, zero crash.
    OnnxTrackerConfig cfg;
    cfg.model_path = std::filesystem::temp_directory_path() / L"replaylark_nonexistent_yolo11.onnx";
    OnnxDetectorTracker onnx_tracker(cfg);
    EXPECT_TRUE(onnx_tracker.supportsMultiObject());
    EXPECT_EQ(onnx_tracker.backendKind(), TrackerBackendKind::DirectMLOnnx);

    const auto missing_res = onnx_tracker.loadModel();
    EXPECT_FALSE(missing_res.ok());
    EXPECT_EQ(missing_res.error().code, ErrorCode::ModelNotFound);
    EXPECT_FALSE(onnx_tracker.isModelLoaded());

    // 2. 0-byte corrupt model file -> ErrorCode::ModelNotFound, zero crash.
    const std::filesystem::path zero_model =
        std::filesystem::temp_directory_path() / L"replaylark_zero_byte_test.onnx";
    {
        std::ofstream ofs(zero_model, std::ios::binary | std::ios::trunc);
    }
    const auto zero_res = onnx_tracker.loadModel(zero_model);
    std::error_code ec;
    std::filesystem::remove(zero_model, ec);

    EXPECT_FALSE(zero_res.ok());
    EXPECT_EQ(zero_res.error().code, ErrorCode::ModelNotFound);

    // 3. Clean fallback to 0-VRAM ClassicalTracker.
    cv::Mat synth(360, 640, CV_8UC3, cv::Scalar(40, 120, 45));
    cv::rectangle(synth, cv::Rect(200, 140, 32, 70), cv::Scalar(200, 40, 40), -1);
    const RectF roi{198.0f, 138.0f, 36.0f, 74.0f};

    EXPECT_FALSE(onnx_tracker.init(synth, roi).ok());

    ClassicalTracker fallback(ClassicalTrackerAlgorithm::KCF);
    EXPECT_EQ(fallback.vramEstimateMb(), 0u);
    EXPECT_TRUE(fallback.init(synth, roi).ok());

    // 4. PitchAutoDetector missing ONNX keypoint model returns false gracefully.
    PitchAutoDetector pitch_det;
    EXPECT_FALSE(pitch_det.configureOnnxKeypointsModel(
        std::filesystem::temp_directory_path() / L"replaylark_no_models_dir"
    ));
}

TEST(OnnxDetectorTrackerTest, YoloPostProcessAndLetterboxUnscaleBothLayouts) {
    // Source frame 1280x720 letterboxed into 640x640 -> scale = 0.5, pad_x = 0, pad_y = 140.
    cv::Mat frame(720, 1280, CV_8UC3, cv::Scalar(35, 115, 40));
    std::vector<float> chw_buf;
    cv::Mat scratch_resized;
    cv::Mat scratch_padded;

    const LetterboxParams lb = OnnxDetectorTracker::preprocessLetterbox(
        frame,
        640,
        chw_buf,
        scratch_resized,
        scratch_padded
    );

    EXPECT_NEAR(lb.scale, 0.5f, 1e-4f);
    EXPECT_NEAR(lb.pad_x, 0.0f, 1e-4f);
    EXPECT_NEAR(lb.pad_y, 140.0f, 1e-4f);
    EXPECT_EQ(chw_buf.size(), static_cast<size_t>(3 * 640 * 640));

    // Ground-truth source boxes:
    // Person (class 0): x=300, y=200, w=80, h=160 -> cx_lb=170, cy_lb=280, w_lb=40, h_lb=80
    // Ball (class 32):  x=800, y=500, w=20, h=20  -> cx_lb=405, cy_lb=395, w_lb=10, h_lb=10
    constexpr int64_t kChannels = 84;
    constexpr int64_t kAnchors = 8400;

    // Layout A: [1, 84, 8400] (channels-first)
    std::vector<float> tensor_cf(static_cast<size_t>(kChannels * kAnchors), 0.0f);
    auto setCF = [&](int64_t ch, int64_t a, float v) {
        tensor_cf[static_cast<size_t>(ch * kAnchors + a)] = v;
    };
    // Anchor 10: person (high score)
    setCF(0, 10, 170.0f); setCF(1, 10, 280.0f); setCF(2, 10, 40.0f); setCF(3, 10, 80.0f);
    setCF(4 + 0, 10, 0.92f);
    // Anchor 11: overlapping duplicate person (lower score, should be suppressed by NMS)
    setCF(0, 11, 171.0f); setCF(1, 11, 280.0f); setCF(2, 11, 40.0f); setCF(3, 11, 80.0f);
    setCF(4 + 0, 11, 0.70f);
    // Anchor 500: sports ball (class 32)
    setCF(0, 500, 405.0f); setCF(1, 500, 395.0f); setCF(2, 500, 10.0f); setCF(3, 500, 10.0f);
    setCF(4 + 32, 500, 0.85f);

    const auto dets_cf = OnnxDetectorTracker::decodeYoloOutput(
        tensor_cf.data(),
        {1, kChannels, kAnchors},
        lb,
        0.15f,
        0.45f
    );
    ASSERT_EQ(dets_cf.size(), 2u);
    EXPECT_EQ(dets_cf[0].class_id, 0);
    EXPECT_NEAR(dets_cf[0].box.x, 300.0f, 1e-2f);
    EXPECT_NEAR(dets_cf[0].box.y, 200.0f, 1e-2f);
    EXPECT_NEAR(dets_cf[0].box.w, 80.0f, 1e-2f);
    EXPECT_NEAR(dets_cf[0].box.h, 160.0f, 1e-2f);

    EXPECT_EQ(dets_cf[1].class_id, 32);
    EXPECT_NEAR(dets_cf[1].box.x, 800.0f, 1e-2f);
    EXPECT_NEAR(dets_cf[1].box.y, 500.0f, 1e-2f);
    EXPECT_NEAR(dets_cf[1].box.w, 20.0f, 1e-2f);
    EXPECT_NEAR(dets_cf[1].box.h, 20.0f, 1e-2f);

    // Layout B: [1, 8400, 84] (channels-last)
    std::vector<float> tensor_cl(static_cast<size_t>(kAnchors * kChannels), 0.0f);
    auto setCL = [&](int64_t ch, int64_t a, float v) {
        tensor_cl[static_cast<size_t>(a * kChannels + ch)] = v;
    };
    setCL(0, 10, 170.0f); setCL(1, 10, 280.0f); setCL(2, 10, 40.0f); setCL(3, 10, 80.0f);
    setCL(4 + 0, 10, 0.92f);
    setCL(0, 500, 405.0f); setCL(1, 500, 395.0f); setCL(2, 500, 10.0f); setCL(3, 500, 10.0f);
    setCL(4 + 32, 500, 0.85f);

    const auto dets_cl = OnnxDetectorTracker::decodeYoloOutput(
        tensor_cl.data(),
        {1, kAnchors, kChannels},
        lb,
        0.15f,
        0.45f
    );
    ASSERT_EQ(dets_cl.size(), 2u);
    EXPECT_EQ(dets_cl[0].class_id, 0);
    EXPECT_NEAR(dets_cl[0].box.x, 300.0f, 1e-2f);
    EXPECT_NEAR(dets_cl[0].box.y, 200.0f, 1e-2f);
    EXPECT_NEAR(dets_cl[0].box.w, 80.0f, 1e-2f);
    EXPECT_NEAR(dets_cl[0].box.h, 160.0f, 1e-2f);

    EXPECT_EQ(dets_cl[1].class_id, 32);
    EXPECT_NEAR(dets_cl[1].box.x, 800.0f, 1e-2f);
    EXPECT_NEAR(dets_cl[1].box.y, 500.0f, 1e-2f);
    EXPECT_NEAR(dets_cl[1].box.w, 20.0f, 1e-2f);
    EXPECT_NEAR(dets_cl[1].box.h, 20.0f, 1e-2f);
}

} // namespace
