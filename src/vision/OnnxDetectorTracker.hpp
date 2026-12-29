#pragma once

#include "core/Types.hpp"
#include "vision/ByteTracker.hpp"
#include "vision/IPlayerTracker.hpp"
#include "vision/TrackKeyframeEditor.hpp"

#include <opencv2/core.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <vector>

namespace Ort {
struct Env;
struct Session;
struct SessionOptions;
} // namespace Ort

namespace replaylark::vision {

enum class ExecutionProviderPreference : int {
    AutoDirectML = 0, // Try DirectML EP -> fall back cleanly to CPU EP
    CpuOnly = 1       // Force CPUExecutionProvider (0 VRAM)
};

enum class ActiveExecutionProvider : int {
    None = 0,
    DirectML = 1,
    Cpu = 2
};

inline const char* activeProviderToString(ActiveExecutionProvider ep) noexcept {
    switch (ep) {
        case ActiveExecutionProvider::DirectML: return "DirectML";
        case ActiveExecutionProvider::Cpu: return "CPU";
        case ActiveExecutionProvider::None: return "None";
    }
    return "None";
}

struct LetterboxParams {
    float scale = 1.0f;
    float pad_x = 0.0f;
    float pad_y = 0.0f;
    int src_w = 0;
    int src_h = 0;
    int dst_size = 640;
};

struct ClipFrameInput {
    int64_t frame_index = 0;
    TimecodeMs time_ms = 0;
    cv::Mat frame_bgr;
};

struct MultiTrackClipResult {
    std::map<int, TrackedEntityTrack> tracks;
    std::map<int64_t, std::vector<TrackedObject>> per_frame_objects;
    int frames_processed = 0;
    bool cancelled = false;
};

struct OnnxTrackerConfig {
    std::filesystem::path model_path;
    ExecutionProviderPreference provider_pref = ExecutionProviderPreference::AutoDirectML;
    int directml_device_id = 0;
    uint32_t physical_cores = 4;
    int input_size = 640;
    float conf_threshold = 0.15f; // Low threshold fed to ByteTracker's 2-stage associator
    float nms_iou_threshold = 0.45f;
    ByteTrackerConfig byte_track_config;
};

// Shared ONNX Runtime process-wide environment and safe DirectML/CPU session helpers.
class OnnxRuntimeSupport {
public:
    static bool isCompiledWithOnnxRuntime() noexcept;
    static ActiveExecutionProvider probeAvailableProvider(
        ExecutionProviderPreference pref = ExecutionProviderPreference::AutoDirectML,
        uint32_t physical_cores = 4,
        int device_id = 0
    );
    static bool configureSessionOptions(
        Ort::SessionOptions& opts,
        ExecutionProviderPreference pref,
        uint32_t physical_cores,
        int device_id,
        ActiveExecutionProvider& out_active_provider
    );
    static Ort::Env& sharedEnv();
};

// Optional ONNX YOLO11 Detector + ByteTrack multi-player tracker.
// Enforces DirectML single-threaded Run() mutex, DisableMemPattern(), ORT_SEQUENTIAL,
// and transparent CPUExecutionProvider / ModelNotFound fallback with zero crash.
class OnnxDetectorTracker final : public IPlayerTracker {
public:
    explicit OnnxDetectorTracker(OnnxTrackerConfig config = OnnxTrackerConfig{});
    ~OnnxDetectorTracker() override;

    OnnxDetectorTracker(const OnnxDetectorTracker&) = delete;
    OnnxDetectorTracker& operator=(const OnnxDetectorTracker&) = delete;

    // Loads or reloads the configured .onnx model. Returns ErrorCode::ModelNotFound if absent/invalid.
    Result<void> loadModel(const std::filesystem::path& model_path);
    Result<void> loadModel();
    void unloadModel() noexcept;

    bool isModelLoaded() const noexcept;
    ActiveExecutionProvider activeProvider() const noexcept { return active_provider_; }
    const OnnxTrackerConfig& config() const noexcept { return config_; }
    void setExecutionProviderPreference(ExecutionProviderPreference pref) noexcept {
        config_.provider_pref = pref;
    }
    void setPhysicalCores(uint32_t cores) noexcept {
        config_.physical_cores = cores;
    }

    // IPlayerTracker single-target interface (locks onto player matching roi_px).
    Result<void> init(const cv::Mat& frame_bgr, const RectF& roi_px) override;
    bool update(const cv::Mat& frame_bgr, RectF& out_roi_px, float& out_conf) override;
    void reset() override;

    bool supportsMultiObject() const noexcept override { return true; }
    uint32_t vramEstimateMb() const noexcept override {
        return (active_provider_ == ActiveExecutionProvider::DirectML) ? 750u : 0u;
    }
    std::string backendName() const override;
    TrackerBackendKind backendKind() const noexcept override {
        return TrackerBackendKind::DirectMLOnnx;
    }

    // Multi-player detection and batch clip scanning API.
    Result<std::vector<Detection>> detectFrame(const cv::Mat& frame_bgr);
    Result<std::vector<TrackedObject>> detectAndTrackFrame(const cv::Mat& frame_bgr);

    Result<MultiTrackClipResult> trackClipSegment(
        const std::vector<ClipFrameInput>& frames,
        const std::function<void(float, const std::string&)>& progress_cb = nullptr,
        std::stop_token stop_token = {}
    );

    // Pure CPU preprocessing & YOLO11 postprocessing helpers (directly unit-testable).
    static LetterboxParams preprocessLetterbox(
        const cv::Mat& frame_bgr,
        int input_size,
        std::vector<float>& out_chw_buffer,
        cv::Mat& scratch_resized,
        cv::Mat& scratch_padded
    );

    static std::vector<Detection> decodeYoloOutput(
        const float* data,
        const std::vector<int64_t>& shape,
        const LetterboxParams& lb,
        float conf_thresh = 0.15f,
        float nms_iou_thresh = 0.45f
    );

    static std::filesystem::path resolveYoloModelPath(
        const std::filesystem::path& models_dir,
        const std::string& custom_model_path = {}
    );

private:
    OnnxTrackerConfig config_;
    ByteTracker byte_tracker_;
    int locked_track_id_ = -1;
    RectF last_locked_box_{};

    mutable std::mutex session_mutex_;
    std::unique_ptr<Ort::Session> session_;
    std::string input_name_;
    std::string output_name_;
    int model_input_size_ = 640;
    ActiveExecutionProvider active_provider_ = ActiveExecutionProvider::None;

    // Preallocated inference buffers (zero per-frame heap churn).
    std::vector<float> input_tensor_buf_;
    cv::Mat scratch_resized_;
    cv::Mat scratch_padded_;
};

} // namespace replaylark::vision
