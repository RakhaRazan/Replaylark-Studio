#include "vision/OnnxDetectorTracker.hpp"

#include "core/Logger.hpp"
#include "core/PortablePaths.hpp"

#include <opencv2/imgproc.hpp>

#if defined(REPLAYLARK_HAS_ONNXRUNTIME) && REPLAYLARK_HAS_ONNXRUNTIME
#include <onnxruntime_cxx_api.h>
#include <dml_provider_factory.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>
#include <stdexcept>

namespace replaylark::vision {

namespace {

constexpr uintmax_t kMinValidOnnxBytes = 64;

std::vector<Detection> applyClassAwareNms(
    std::vector<Detection>& candidates,
    float iou_thresh
) {
    std::sort(
        candidates.begin(),
        candidates.end(),
        [](const Detection& a, const Detection& b) {
            return a.score > b.score;
        }
    );

    std::vector<Detection> kept;
    kept.reserve(candidates.size());
    std::vector<bool> suppressed(candidates.size(), false);

    for (size_t i = 0; i < candidates.size(); ++i) {
        if (suppressed[i]) {
            continue;
        }
        kept.push_back(candidates[i]);
        for (size_t j = i + 1; j < candidates.size(); ++j) {
            if (suppressed[j]) {
                continue;
            }
            if (candidates[i].class_id != candidates[j].class_id) {
                continue;
            }
            if (ByteTracker::computeIoU(candidates[i].box, candidates[j].box) > iou_thresh) {
                suppressed[j] = true;
            }
        }
    }
    return kept;
}

} // namespace

bool OnnxRuntimeSupport::isCompiledWithOnnxRuntime() noexcept {
#if defined(REPLAYLARK_HAS_ONNXRUNTIME) && REPLAYLARK_HAS_ONNXRUNTIME
    return true;
#else
    return false;
#endif
}

Ort::Env& OnnxRuntimeSupport::sharedEnv() {
#if defined(REPLAYLARK_HAS_ONNXRUNTIME) && REPLAYLARK_HAS_ONNXRUNTIME
    static Ort::Env env(ORT_LOGGING_LEVEL_WARNING, "ReplaylarkVision");
    return env;
#else
    throw std::runtime_error("ONNX Runtime is not enabled in this build.");
#endif
}

bool OnnxRuntimeSupport::configureSessionOptions(
    Ort::SessionOptions& opts,
    ExecutionProviderPreference pref,
    uint32_t physical_cores,
    int device_id,
    ActiveExecutionProvider& out_active_provider
) {
#if defined(REPLAYLARK_HAS_ONNXRUNTIME) && REPLAYLARK_HAS_ONNXRUNTIME
    opts.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);

    if (pref == ExecutionProviderPreference::AutoDirectML) {
        try {
            // DirectML mandatory safety rules: disable memory pattern & use sequential execution.
            opts.DisableMemPattern();
            opts.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
            Ort::ThrowOnError(OrtSessionOptionsAppendExecutionProvider_DML(opts, device_id));
            out_active_provider = ActiveExecutionProvider::DirectML;
            return true;
        } catch (const Ort::Exception& ex) {
            Logger::warn(
                "DirectML EP unavailable ({}); falling back cleanly to CPUExecutionProvider.",
                ex.what()
            );
        } catch (const std::exception& ex) {
            Logger::warn(
                "DirectML EP initialization failed ({}); falling back cleanly to CPUExecutionProvider.",
                ex.what()
            );
        }
    }

    // Transparent CPUExecutionProvider fallback (0 VRAM, no thread spinning on laptops/2015 CPUs).
    const int threads = std::max(1, static_cast<int>(physical_cores > 1u ? physical_cores - 1u : 1u));
    opts.SetIntraOpNumThreads(threads);
    opts.SetInterOpNumThreads(1);
    opts.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
    try {
        opts.AddConfigEntry("session.intra_op.allow_spinning", "0");
    } catch (...) {
        // Non-fatal if config entry is unsupported in future ORT versions.
    }
    out_active_provider = ActiveExecutionProvider::Cpu;
    return true;
#else
    (void)opts;
    (void)pref;
    (void)physical_cores;
    (void)device_id;
    out_active_provider = ActiveExecutionProvider::None;
    return false;
#endif
}

ActiveExecutionProvider OnnxRuntimeSupport::probeAvailableProvider(
    ExecutionProviderPreference pref,
    uint32_t physical_cores,
    int device_id
) {
#if defined(REPLAYLARK_HAS_ONNXRUNTIME) && REPLAYLARK_HAS_ONNXRUNTIME
    try {
        (void)sharedEnv();
        Ort::SessionOptions opts;
        ActiveExecutionProvider active = ActiveExecutionProvider::None;
        configureSessionOptions(opts, pref, physical_cores, device_id, active);
        return active;
    } catch (...) {
        return ActiveExecutionProvider::Cpu;
    }
#else
    (void)pref;
    (void)physical_cores;
    (void)device_id;
    return ActiveExecutionProvider::None;
#endif
}

OnnxDetectorTracker::OnnxDetectorTracker(OnnxTrackerConfig config)
    : config_(std::move(config)),
      byte_tracker_(config_.byte_track_config) {}

OnnxDetectorTracker::~OnnxDetectorTracker() {
    unloadModel();
}

std::filesystem::path OnnxDetectorTracker::resolveYoloModelPath(
    const std::filesystem::path& models_dir,
    const std::string& custom_model_path
) {
    if (!custom_model_path.empty()) {
        std::filesystem::path custom(PortablePaths::utf8ToWide(custom_model_path));
        std::error_code ec;
        if (std::filesystem::exists(custom, ec) && !ec) {
            return custom;
        }
    }
    return models_dir / L"yolo11n_football.onnx";
}

bool OnnxDetectorTracker::isModelLoaded() const noexcept {
    std::lock_guard<std::mutex> lock(session_mutex_);
    return session_ != nullptr;
}

void OnnxDetectorTracker::unloadModel() noexcept {
    std::lock_guard<std::mutex> lock(session_mutex_);
    session_.reset();
    input_name_.clear();
    output_name_.clear();
    active_provider_ = ActiveExecutionProvider::None;
    input_tensor_buf_.clear();
    input_tensor_buf_.shrink_to_fit();
    scratch_resized_.release();
    scratch_padded_.release();
}

Result<void> OnnxDetectorTracker::loadModel(const std::filesystem::path& model_path) {
    config_.model_path = model_path;
    return loadModel();
}

Result<void> OnnxDetectorTracker::loadModel() {
#if defined(REPLAYLARK_HAS_ONNXRUNTIME) && REPLAYLARK_HAS_ONNXRUNTIME
    std::lock_guard<std::mutex> lock(session_mutex_);
    session_.reset();
    active_provider_ = ActiveExecutionProvider::None;

    if (config_.model_path.empty()) {
        return Result<void>::failure(
            ErrorCode::ModelNotFound,
            "No ONNX model path configured. Install yolo11n_football.onnx in ./models/ or use the 0-VRAM Classical Tracker."
        );
    }

    std::error_code ec;
    if (!std::filesystem::exists(config_.model_path, ec) || ec ||
        !std::filesystem::is_regular_file(config_.model_path, ec) || ec) {
        return Result<void>::failure(
            ErrorCode::ModelNotFound,
            "Optional AI model not found at " +
                PortablePaths::wideToUtf8(config_.model_path.wstring()) +
                ". Use 0-VRAM Classical Tracker or install yolo11n_football.onnx in Settings -> 04 Vision & Tracking."
        );
    }

    const uintmax_t file_size = std::filesystem::file_size(config_.model_path, ec);
    if (ec || file_size < kMinValidOnnxBytes) {
        return Result<void>::failure(
            ErrorCode::ModelNotFound,
            "ONNX model file is empty or corrupt (< 64 bytes). Falling back to 0-VRAM Classical Tracker."
        );
    }

    try {
        Ort::Env& env = OnnxRuntimeSupport::sharedEnv();
        Ort::SessionOptions opts;
        ActiveExecutionProvider provider = ActiveExecutionProvider::None;
        OnnxRuntimeSupport::configureSessionOptions(
            opts,
            config_.provider_pref,
            config_.physical_cores,
            config_.directml_device_id,
            provider
        );

        const std::wstring wpath = PortablePaths::toWin32LongPath(config_.model_path);
        std::unique_ptr<Ort::Session> sess;
        try {
            sess = std::make_unique<Ort::Session>(env, wpath.c_str(), opts);
        } catch (const Ort::Exception& dml_ex) {
            if (provider == ActiveExecutionProvider::DirectML) {
                Logger::warn(
                    "DirectML session load failed ({}); retrying on CPUExecutionProvider.",
                    dml_ex.what()
                );
                Ort::SessionOptions cpu_opts;
                OnnxRuntimeSupport::configureSessionOptions(
                    cpu_opts,
                    ExecutionProviderPreference::CpuOnly,
                    config_.physical_cores,
                    config_.directml_device_id,
                    provider
                );
                sess = std::make_unique<Ort::Session>(env, wpath.c_str(), cpu_opts);
            } else {
                throw;
            }
        }

        if (sess->GetInputCount() < 1 || sess->GetOutputCount() < 1) {
            return Result<void>::failure(
                ErrorCode::ModelNotFound,
                "Invalid ONNX model: expected at least 1 input and 1 output tensor."
            );
        }

        Ort::AllocatorWithDefaultOptions allocator;
        auto in_name = sess->GetInputNameAllocated(0, allocator);
        auto out_name = sess->GetOutputNameAllocated(0, allocator);

        // Validate input tensor shape [1, 3, H, W] (allowing dynamic dims <= 0).
        const auto in_info = sess->GetInputTypeInfo(0).GetTensorTypeAndShapeInfo();
        const auto in_shape = in_info.GetShape();
        if (in_shape.size() != 4) {
            return Result<void>::failure(
                ErrorCode::ModelNotFound,
                "Invalid YOLO ONNX input rank (expected 4D NCHW tensor)."
            );
        }
        int resolved_size = config_.input_size;
        if (in_shape[2] > 0 && in_shape[3] > 0 && in_shape[2] == in_shape[3]) {
            resolved_size = static_cast<int>(in_shape[2]);
        }

        // Validate output tensor rank (expected 3D [1, 4+C, N] or [1, N, 4+C]).
        const auto out_info = sess->GetOutputTypeInfo(0).GetTensorTypeAndShapeInfo();
        const auto out_shape = out_info.GetShape();
        if (out_shape.size() != 3) {
            return Result<void>::failure(
                ErrorCode::ModelNotFound,
                "Invalid YOLO ONNX output rank (expected 3D tensor [1, 4+C, N] or [1, N, 4+C])."
            );
        }

        model_input_size_ = std::clamp(resolved_size, 320, 1280);
        input_name_ = in_name.get();
        output_name_ = out_name.get();
        active_provider_ = provider;
        session_ = std::move(sess);

        // Preallocate input tensor float buffer once (zero per-frame heap churn).
        const size_t plane_elems =
            static_cast<size_t>(model_input_size_) * static_cast<size_t>(model_input_size_);
        input_tensor_buf_.assign(3u * plane_elems, 0.0f);

        Logger::info(
            "Loaded ONNX YOLO detector '{}' ({}x{}, provider={})",
            PortablePaths::wideToUtf8(config_.model_path.filename().wstring()),
            model_input_size_,
            model_input_size_,
            activeProviderToString(active_provider_)
        );
        return Result<void>::success();
    } catch (const Ort::Exception& ex) {
        return Result<void>::failure(
            ErrorCode::ModelNotFound,
            std::string("Failed to load ONNX model: ") + ex.what() +
                ". Falling back to 0-VRAM Classical Tracker."
        );
    } catch (const std::exception& ex) {
        return Result<void>::failure(
            ErrorCode::ModelNotFound,
            std::string("Failed to load ONNX model: ") + ex.what()
        );
    }
#else
    return Result<void>::failure(
        ErrorCode::ModelNotFound,
        "ONNX Runtime support is disabled in this build."
    );
#endif
}

std::string OnnxDetectorTracker::backendName() const {
    return std::string("ONNX YOLO11 + ByteTrack (") +
           activeProviderToString(active_provider_) + ")";
}

LetterboxParams OnnxDetectorTracker::preprocessLetterbox(
    const cv::Mat& frame_bgr,
    int input_size,
    std::vector<float>& out_chw_buffer,
    cv::Mat& scratch_resized,
    cv::Mat& scratch_padded
) {
    LetterboxParams lb;
    lb.src_w = frame_bgr.cols;
    lb.src_h = frame_bgr.rows;
    lb.dst_size = input_size;

    const float scale = std::min(
        static_cast<float>(input_size) / static_cast<float>(std::max(1, frame_bgr.cols)),
        static_cast<float>(input_size) / static_cast<float>(std::max(1, frame_bgr.rows))
    );
    const int new_w = std::clamp(static_cast<int>(std::lround(frame_bgr.cols * scale)), 1, input_size);
    const int new_h = std::clamp(static_cast<int>(std::lround(frame_bgr.rows * scale)), 1, input_size);

    const int pad_x_int = (input_size - new_w) / 2;
    const int pad_y_int = (input_size - new_h) / 2;

    lb.scale = scale;
    lb.pad_x = static_cast<float>(pad_x_int);
    lb.pad_y = static_cast<float>(pad_y_int);

    cv::resize(frame_bgr, scratch_resized, cv::Size(new_w, new_h), 0.0, 0.0, cv::INTER_LINEAR);

    if (scratch_padded.rows != input_size || scratch_padded.cols != input_size ||
        scratch_padded.type() != CV_8UC3) {
        scratch_padded.create(input_size, input_size, CV_8UC3);
    }
    scratch_padded.setTo(cv::Scalar(114, 114, 114));
    scratch_resized.copyTo(scratch_padded(cv::Rect(pad_x_int, pad_y_int, new_w, new_h)));

    const size_t plane = static_cast<size_t>(input_size) * static_cast<size_t>(input_size);
    if (out_chw_buffer.size() != 3u * plane) {
        out_chw_buffer.resize(3u * plane);
    }

    float* dst_r = out_chw_buffer.data();
    float* dst_g = dst_r + plane;
    float* dst_b = dst_g + plane;
    constexpr float kInv255 = 1.0f / 255.0f;

    for (int y = 0; y < input_size; ++y) {
        const uint8_t* row = scratch_padded.ptr<uint8_t>(y);
        const size_t row_off = static_cast<size_t>(y) * static_cast<size_t>(input_size);
        for (int x = 0; x < input_size; ++x) {
            const size_t idx = row_off + static_cast<size_t>(x);
            const size_t px = static_cast<size_t>(x) * 3u;
            dst_b[idx] = static_cast<float>(row[px + 0]) * kInv255;
            dst_g[idx] = static_cast<float>(row[px + 1]) * kInv255;
            dst_r[idx] = static_cast<float>(row[px + 2]) * kInv255;
        }
    }

    return lb;
}

std::vector<Detection> OnnxDetectorTracker::decodeYoloOutput(
    const float* data,
    const std::vector<int64_t>& shape,
    const LetterboxParams& lb,
    float conf_thresh,
    float nms_iou_thresh
) {
    if (data == nullptr || shape.size() != 3 || shape[0] < 1 || shape[1] <= 4 || shape[2] <= 4) {
        return {};
    }

    // Auto-detect layout:
    //   [1, 4+C, N] (e.g. [1, 84, 8400]) -> channels_first = true
    //   [1, N, 4+C] (e.g. [1, 8400, 84]) -> channels_first = false
    const bool channels_first = (shape[1] < shape[2]);
    const int64_t num_channels = channels_first ? shape[1] : shape[2];
    const int64_t num_anchors = channels_first ? shape[2] : shape[1];
    const int64_t num_classes = num_channels - 4;
    if (num_classes <= 0 || num_anchors <= 0) {
        return {};
    }

    const bool is_coco_80 = (num_classes == 80);
    const float inv_scale = (lb.scale > 1e-6f) ? (1.0f / lb.scale) : 1.0f;
    const float max_w = static_cast<float>(std::max(1, lb.src_w));
    const float max_h = static_cast<float>(std::max(1, lb.src_h));

    auto at = [&](int64_t ch, int64_t anchor) -> float {
        if (channels_first) {
            return data[ch * num_anchors + anchor];
        }
        return data[anchor * num_channels + ch];
    };

    std::vector<Detection> candidates;
    candidates.reserve(64);

    for (int64_t a = 0; a < num_anchors; ++a) {
        int best_cls = -1;
        float best_score = conf_thresh;

        if (is_coco_80) {
            // Standard COCO: class 0 = person, class 32 = sports ball.
            const float person_sc = at(4 + 0, a);
            const float ball_sc = at(4 + 32, a);
            if (person_sc >= best_score) {
                best_score = person_sc;
                best_cls = 0;
            }
            if (ball_sc > best_score) {
                best_score = ball_sc;
                best_cls = 32;
            }
        } else {
            // Custom football YOLO11 model: inspect all classes 0..C-1.
            for (int64_t c = 0; c < num_classes; ++c) {
                const float sc = at(4 + c, a);
                if (sc >= best_score) {
                    best_score = sc;
                    best_cls = static_cast<int>(c);
                }
            }
        }

        if (best_cls < 0) {
            continue;
        }

        const float cx_lb = at(0, a);
        const float cy_lb = at(1, a);
        const float w_lb = at(2, a);
        const float h_lb = at(3, a);
        if (w_lb <= 1.0f || h_lb <= 1.0f) {
            continue;
        }

        const float x1 = std::clamp((cx_lb - 0.5f * w_lb - lb.pad_x) * inv_scale, 0.0f, max_w);
        const float y1 = std::clamp((cy_lb - 0.5f * h_lb - lb.pad_y) * inv_scale, 0.0f, max_h);
        const float x2 = std::clamp((cx_lb + 0.5f * w_lb - lb.pad_x) * inv_scale, 0.0f, max_w);
        const float y2 = std::clamp((cy_lb + 0.5f * h_lb - lb.pad_y) * inv_scale, 0.0f, max_h);

        const float bw = x2 - x1;
        const float bh = y2 - y1;
        if (bw < 2.0f || bh < 2.0f) {
            continue;
        }

        Detection det;
        det.box = RectF{x1, y1, bw, bh};
        det.score = std::clamp(best_score, 0.0f, 1.0f);
        det.class_id = best_cls;
        candidates.push_back(det);
    }

    return applyClassAwareNms(candidates, nms_iou_thresh);
}

Result<std::vector<Detection>> OnnxDetectorTracker::detectFrame(const cv::Mat& frame_bgr) {
#if defined(REPLAYLARK_HAS_ONNXRUNTIME) && REPLAYLARK_HAS_ONNXRUNTIME
    if (frame_bgr.empty() || frame_bgr.cols < 16 || frame_bgr.rows < 16) {
        return Result<std::vector<Detection>>::failure(
            ErrorCode::InvalidArgument,
            "Empty or invalid frame passed to OnnxDetectorTracker::detectFrame."
        );
    }

    std::lock_guard<std::mutex> lock(session_mutex_);
    if (!session_) {
        return Result<std::vector<Detection>>::failure(
            ErrorCode::ModelNotFound,
            "ONNX model is not loaded. Call loadModel() first or use 0-VRAM Classical Tracker."
        );
    }

    try {
        const LetterboxParams lb = preprocessLetterbox(
            frame_bgr,
            model_input_size_,
            input_tensor_buf_,
            scratch_resized_,
            scratch_padded_
        );

        const std::array<int64_t, 4> input_shape = {
            1, 3, static_cast<int64_t>(model_input_size_), static_cast<int64_t>(model_input_size_)
        };

        Ort::MemoryInfo mem_info = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        Ort::Value input_tensor = Ort::Value::CreateTensor<float>(
            mem_info,
            input_tensor_buf_.data(),
            input_tensor_buf_.size(),
            input_shape.data(),
            input_shape.size()
        );

        const char* in_names[] = {input_name_.c_str()};
        const char* out_names[] = {output_name_.c_str()};

        auto outputs = session_->Run(
            Ort::RunOptions{nullptr},
            in_names,
            &input_tensor,
            1,
            out_names,
            1
        );

        if (outputs.empty() || !outputs[0].IsTensor()) {
            return Result<std::vector<Detection>>::failure(
                ErrorCode::InternalError,
                "ONNX inference produced no output tensor."
            );
        }

        const auto out_info = outputs[0].GetTensorTypeAndShapeInfo();
        const std::vector<int64_t> out_shape = out_info.GetShape();
        const float* out_data = outputs[0].GetTensorData<float>();

        return Result<std::vector<Detection>>::success(
            decodeYoloOutput(
                out_data,
                out_shape,
                lb,
                config_.conf_threshold,
                config_.nms_iou_threshold
            )
        );
    } catch (const Ort::Exception& ex) {
        return Result<std::vector<Detection>>::failure(
            ErrorCode::HardwareError,
            std::string("ONNX inference error: ") + ex.what()
        );
    } catch (const std::exception& ex) {
        return Result<std::vector<Detection>>::failure(
            ErrorCode::InternalError,
            std::string("ONNX inference exception: ") + ex.what()
        );
    }
#else
    (void)frame_bgr;
    return Result<std::vector<Detection>>::failure(
        ErrorCode::ModelNotFound,
        "ONNX Runtime support is disabled."
    );
#endif
}

Result<std::vector<TrackedObject>> OnnxDetectorTracker::detectAndTrackFrame(const cv::Mat& frame_bgr) {
    auto det_res = detectFrame(frame_bgr);
    if (!det_res.ok()) {
        return Result<std::vector<TrackedObject>>::failure(
            det_res.error().code,
            det_res.error().message
        );
    }
    return Result<std::vector<TrackedObject>>::success(byte_tracker_.update(det_res.value()));
}

Result<MultiTrackClipResult> OnnxDetectorTracker::trackClipSegment(
    const std::vector<ClipFrameInput>& frames,
    const std::function<void(float, const std::string&)>& progress_cb,
    std::stop_token stop_token
) {
    if (!isModelLoaded()) {
        const auto load_res = loadModel();
        if (!load_res.ok()) {
            return Result<MultiTrackClipResult>::failure(
                load_res.error().code,
                load_res.error().message
            );
        }
    }

    byte_tracker_.reset();
    MultiTrackClipResult result;
    const size_t total = frames.size();
    if (total == 0) {
        return Result<MultiTrackClipResult>::success(std::move(result));
    }

    for (size_t i = 0; i < total; ++i) {
        if (stop_token.stop_requested()) {
            result.cancelled = true;
            break;
        }

        const auto& f = frames[i];
        auto tracked_res = detectAndTrackFrame(f.frame_bgr);
        if (!tracked_res.ok()) {
            return Result<MultiTrackClipResult>::failure(
                tracked_res.error().code,
                tracked_res.error().message
            );
        }

        const auto& objs = tracked_res.value();
        result.per_frame_objects[f.frame_index] = objs;

        for (const auto& obj : objs) {
            auto& track = result.tracks[obj.track_id];
            if (track.entity_id.empty()) {
                track.entity_id = "ai_track_" + std::to_string(obj.track_id);
                track.entity_type = (obj.class_id == 32) ? "ball" : "player";
                track.label = (obj.class_id == 32)
                    ? ("Ball #" + std::to_string(obj.track_id))
                    : ("Player #" + std::to_string(obj.track_id));
            }
            TrackKeyframe kf;
            kf.frame_index = f.frame_index;
            kf.time_ms = f.time_ms;
            kf.foot_px = obj.foot_px;
            kf.roi_px = obj.box;
            kf.confidence = obj.score;
            kf.is_manual_anchor = false;
            track.keyframes[f.frame_index] = kf;
        }

        ++result.frames_processed;
        if (progress_cb) {
            const float pct = static_cast<float>(i + 1) / static_cast<float>(total);
            progress_cb(
                pct,
                "AI Tracking (" + std::string(activeProviderToString(active_provider_)) +
                    "): " + std::to_string(i + 1) + "/" + std::to_string(total) +
                    " frames (" + std::to_string(result.tracks.size()) + " tracks)"
            );
        }
    }

    return Result<MultiTrackClipResult>::success(std::move(result));
}

Result<void> OnnxDetectorTracker::init(const cv::Mat& frame_bgr, const RectF& roi_px) {
    if (!isModelLoaded()) {
        const auto load_res = loadModel();
        if (!load_res.ok()) {
            return load_res;
        }
    }

    byte_tracker_.reset();
    locked_track_id_ = -1;
    last_locked_box_ = roi_px;

    auto tracked_res = detectAndTrackFrame(frame_bgr);
    if (!tracked_res.ok()) {
        return Result<void>::failure(tracked_res.error().code, tracked_res.error().message);
    }

    float best_iou = 0.05f;
    for (const auto& obj : tracked_res.value()) {
        const float iou = ByteTracker::computeIoU(obj.box, roi_px);
        if (iou > best_iou) {
            best_iou = iou;
            locked_track_id_ = obj.track_id;
            last_locked_box_ = obj.box;
        }
    }
    return Result<void>::success();
}

bool OnnxDetectorTracker::update(const cv::Mat& frame_bgr, RectF& out_roi_px, float& out_conf) {
    auto tracked_res = detectAndTrackFrame(frame_bgr);
    if (!tracked_res.ok()) {
        return false;
    }

    const auto& objs = tracked_res.value();
    if (locked_track_id_ > 0) {
        for (const auto& obj : objs) {
            if (obj.track_id == locked_track_id_) {
                last_locked_box_ = obj.box;
                out_roi_px = obj.box;
                out_conf = obj.score;
                return true;
            }
        }
    }

    // Re-acquire closest box if track_id wasn't locked yet or re-entered.
    float best_iou = 0.15f;
    const TrackedObject* best_obj = nullptr;
    for (const auto& obj : objs) {
        const float iou = ByteTracker::computeIoU(obj.box, last_locked_box_);
        if (iou > best_iou) {
            best_iou = iou;
            best_obj = &obj;
        }
    }

    if (best_obj != nullptr) {
        locked_track_id_ = best_obj->track_id;
        last_locked_box_ = best_obj->box;
        out_roi_px = best_obj->box;
        out_conf = best_obj->score;
        return true;
    }

    out_roi_px = last_locked_box_;
    out_conf = 0.0f;
    return false;
}

void OnnxDetectorTracker::reset() {
    byte_tracker_.reset();
    locked_track_id_ = -1;
    last_locked_box_ = RectF{};
}

} // namespace replaylark::vision
