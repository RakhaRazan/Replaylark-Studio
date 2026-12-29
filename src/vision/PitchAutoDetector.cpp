#include "vision/PitchAutoDetector.hpp"

#include "core/Logger.hpp"
#include "core/PortablePaths.hpp"
#include "vision/OnnxDetectorTracker.hpp"

#include <opencv2/imgproc.hpp>

#if defined(REPLAYLARK_HAS_ONNXRUNTIME) && REPLAYLARK_HAS_ONNXRUNTIME
#include <onnxruntime_cxx_api.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>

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

#if defined(REPLAYLARK_HAS_ONNXRUNTIME) && REPLAYLARK_HAS_ONNXRUNTIME
class OnnxPitchKeypointInitializer final : public IPitchKeypointInitializer {
public:
    OnnxPitchKeypointInitializer(
        std::filesystem::path model_path,
        bool prefer_directml,
        uint32_t physical_cores
    )
        : model_path_(std::move(model_path)),
          prefer_directml_(prefer_directml),
          physical_cores_(physical_cores) {
        tryLoad();
    }

    bool isLoaded() const noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        return session_ != nullptr;
    }

    const char* backendName() const noexcept override {
        return (active_provider_ == ActiveExecutionProvider::DirectML)
            ? "directml_onnx_keypoints"
            : "cpu_onnx_keypoints";
    }

    std::optional<std::vector<PointCorrespondence>> detectKeypoints(
        const cv::Mat& frame_bgr,
        const PitchModel& pitch
    ) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!session_ || frame_bgr.empty()) {
            return std::nullopt;
        }

        try {
            const LetterboxParams lb = OnnxDetectorTracker::preprocessLetterbox(
                frame_bgr,
                input_size_,
                input_buf_,
                scratch_resized_,
                scratch_padded_
            );

            const std::array<int64_t, 4> in_shape = {
                1, 3, static_cast<int64_t>(input_size_), static_cast<int64_t>(input_size_)
            };
            Ort::MemoryInfo mem_info =
                Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
            Ort::Value in_tensor = Ort::Value::CreateTensor<float>(
                mem_info,
                input_buf_.data(),
                input_buf_.size(),
                in_shape.data(),
                in_shape.size()
            );

            const char* in_names[] = {input_name_.c_str()};
            const char* out_names[] = {output_name_.c_str()};
            auto outputs = session_->Run(
                Ort::RunOptions{nullptr},
                in_names,
                &in_tensor,
                1,
                out_names,
                1
            );

            if (outputs.empty() || !outputs[0].IsTensor()) {
                return std::nullopt;
            }

            const auto out_info = outputs[0].GetTensorTypeAndShapeInfo();
            const auto out_shape = out_info.GetShape();
            const float* out_data = outputs[0].GetTensorData<float>();
            if (out_data == nullptr) {
                return std::nullopt;
            }

            // Canonical pitch landmark ordering matching PitchModel keys.
            static constexpr std::array<const char*, 12> kCanonicalLandmarks = {{
                "corner_tl",
                "corner_tr",
                "corner_br",
                "corner_bl",
                "halfway_top",
                "halfway_bottom",
                "center_spot",
                "penalty_box_left_top_inner",
                "penalty_box_left_bottom_inner",
                "penalty_box_right_top_inner",
                "penalty_box_right_bottom_inner",
                "penalty_spot_left"
            }};

            struct ScoredCorr {
                PointCorrespondence corr;
                float conf = 0.0f;
            };
            std::vector<ScoredCorr> scored;

            const float inv_scale = (lb.scale > 1e-6f) ? (1.0f / lb.scale) : 1.0f;
            constexpr float kMinKeypointConf = 0.45f;

            // Layout A: [1, K, 3] -> (x, y, conf) where x,y in [0..1] or [0..input_size].
            if (out_shape.size() == 3 && out_shape[0] >= 1 && out_shape[2] >= 3) {
                const int64_t K = std::min<int64_t>(
                    out_shape[1],
                    static_cast<int64_t>(kCanonicalLandmarks.size())
                );
                const int64_t stride = out_shape[2];
                for (int64_t k = 0; k < K; ++k) {
                    const float raw_x = out_data[k * stride + 0];
                    const float raw_y = out_data[k * stride + 1];
                    const float conf = out_data[k * stride + 2];
                    if (conf < kMinKeypointConf) {
                        continue;
                    }
                    const auto lm = pitch.landmark(kCanonicalLandmarks[static_cast<size_t>(k)]);
                    if (!lm.has_value()) {
                        continue;
                    }
                    const float lb_x = (raw_x <= 1.5f) ? (raw_x * static_cast<float>(input_size_)) : raw_x;
                    const float lb_y = (raw_y <= 1.5f) ? (raw_y * static_cast<float>(input_size_)) : raw_y;
                    const float img_x = (lb_x - lb.pad_x) * inv_scale;
                    const float img_y = (lb_y - lb.pad_y) * inv_scale;
                    if (img_x < -20.0f || img_x > frame_bgr.cols + 20.0f ||
                        img_y < -20.0f || img_y > frame_bgr.rows + 20.0f) {
                        continue;
                    }
                    scored.push_back(ScoredCorr{PointCorrespondence{Vec2{img_x, img_y}, *lm}, conf});
                }
            }
            // Layout B: [1, K, H, W] heatmaps -> argmax per channel.
            else if (out_shape.size() == 4 && out_shape[0] >= 1 &&
                     out_shape[2] >= 8 && out_shape[3] >= 8) {
                const int64_t K = std::min<int64_t>(
                    out_shape[1],
                    static_cast<int64_t>(kCanonicalLandmarks.size())
                );
                const int64_t hm_h = out_shape[2];
                const int64_t hm_w = out_shape[3];
                const int64_t plane = hm_h * hm_w;
                for (int64_t k = 0; k < K; ++k) {
                    const float* hm = out_data + k * plane;
                    int64_t best_idx = 0;
                    float best_val = hm[0];
                    for (int64_t i = 1; i < plane; ++i) {
                        if (hm[i] > best_val) {
                            best_val = hm[i];
                            best_idx = i;
                        }
                    }
                    if (best_val < kMinKeypointConf) {
                        continue;
                    }
                    const auto lm = pitch.landmark(kCanonicalLandmarks[static_cast<size_t>(k)]);
                    if (!lm.has_value()) {
                        continue;
                    }
                    const float hx = static_cast<float>(best_idx % hm_w) + 0.5f;
                    const float hy = static_cast<float>(best_idx / hm_w) + 0.5f;
                    const float lb_x = hx * (static_cast<float>(input_size_) / static_cast<float>(hm_w));
                    const float lb_y = hy * (static_cast<float>(input_size_) / static_cast<float>(hm_h));
                    const float img_x = (lb_x - lb.pad_x) * inv_scale;
                    const float img_y = (lb_y - lb.pad_y) * inv_scale;
                    scored.push_back(ScoredCorr{PointCorrespondence{Vec2{img_x, img_y}, *lm}, best_val});
                }
            }

            if (scored.size() < 4) {
                return std::nullopt;
            }

            std::sort(
                scored.begin(),
                scored.end(),
                [](const ScoredCorr& a, const ScoredCorr& b) {
                    return a.conf > b.conf;
                }
            );

            std::vector<PointCorrespondence> corrs;
            corrs.reserve(scored.size());
            for (const auto& s : scored) {
                corrs.push_back(s.corr);
            }
            return corrs;
        } catch (const std::exception& ex) {
            Logger::warn("ONNX pitch keypoint inference failed ({}); falling back to classical Hough.", ex.what());
            return std::nullopt;
        }
    }

private:
    void tryLoad() {
        std::error_code ec;
        if (!std::filesystem::exists(model_path_, ec) || ec ||
            std::filesystem::file_size(model_path_, ec) < 64 || ec) {
            return;
        }
        try {
            Ort::Env& env = OnnxRuntimeSupport::sharedEnv();
            Ort::SessionOptions opts;
            const ExecutionProviderPreference pref = prefer_directml_
                ? ExecutionProviderPreference::AutoDirectML
                : ExecutionProviderPreference::CpuOnly;
            OnnxRuntimeSupport::configureSessionOptions(
                opts,
                pref,
                physical_cores_,
                0,
                active_provider_
            );

            const std::wstring wpath = PortablePaths::toWin32LongPath(model_path_);
            auto sess = std::make_unique<Ort::Session>(env, wpath.c_str(), opts);
            if (sess->GetInputCount() < 1 || sess->GetOutputCount() < 1) {
                return;
            }

            Ort::AllocatorWithDefaultOptions allocator;
            input_name_ = sess->GetInputNameAllocated(0, allocator).get();
            output_name_ = sess->GetOutputNameAllocated(0, allocator).get();

            const auto in_shape = sess->GetInputTypeInfo(0).GetTensorTypeAndShapeInfo().GetShape();
            if (in_shape.size() == 4 && in_shape[2] > 0 && in_shape[2] == in_shape[3]) {
                input_size_ = std::clamp(static_cast<int>(in_shape[2]), 128, 1280);
            }

            session_ = std::move(sess);
            Logger::info(
                "Loaded optional pitch keypoint ONNX model '{}' (provider={})",
                PortablePaths::wideToUtf8(model_path_.filename().wstring()),
                activeProviderToString(active_provider_)
            );
        } catch (const std::exception& ex) {
            Logger::warn("Could not load pitch_keypoints_lite.onnx ({}); using classical Hough.", ex.what());
            session_.reset();
        }
    }

    std::filesystem::path model_path_;
    bool prefer_directml_ = true;
    uint32_t physical_cores_ = 4;

    mutable std::mutex mutex_;
    std::unique_ptr<Ort::Session> session_;
    std::string input_name_;
    std::string output_name_;
    int input_size_ = 320;
    ActiveExecutionProvider active_provider_ = ActiveExecutionProvider::None;
    std::vector<float> input_buf_;
    cv::Mat scratch_resized_;
    cv::Mat scratch_padded_;
};
#endif

} // namespace

std::shared_ptr<IPitchKeypointInitializer> createOnnxPitchKeypointInitializer(
    const std::filesystem::path& model_path,
    bool prefer_directml,
    uint32_t physical_cores
) {
#if defined(REPLAYLARK_HAS_ONNXRUNTIME) && REPLAYLARK_HAS_ONNXRUNTIME
    auto init = std::make_shared<OnnxPitchKeypointInitializer>(
        model_path,
        prefer_directml,
        physical_cores
    );
    if (init->isLoaded()) {
        return init;
    }
    return nullptr;
#else
    (void)model_path;
    (void)prefer_directml;
    (void)physical_cores;
    return nullptr;
#endif
}

void PitchAutoDetector::setExternalInitializer(
    std::shared_ptr<IPitchKeypointInitializer> initializer
) {
    external_initializer_ = std::move(initializer);
}

bool PitchAutoDetector::configureOnnxKeypointsModel(
    const std::filesystem::path& models_dir,
    bool prefer_directml,
    uint32_t physical_cores
) {
    const std::filesystem::path model_path = models_dir / L"pitch_keypoints_lite.onnx";
    auto init = createOnnxPitchKeypointInitializer(model_path, prefer_directml, physical_cores);
    external_initializer_ = std::move(init);
    return external_initializer_ != nullptr;
}

void PitchAutoDetector::unloadOnnxKeypointsModel() noexcept {
    external_initializer_.reset();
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
