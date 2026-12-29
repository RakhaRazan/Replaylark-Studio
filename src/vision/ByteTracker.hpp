#pragma once

#include "core/Types.hpp"

#include <opencv2/video/tracking.hpp>

#include <cstdint>
#include <vector>

namespace replaylark::vision {

struct Detection {
    RectF box;
    float score = 0.0f;
    int class_id = 0; // 0 = person/player, 32 = sports ball
};

struct TrackedObject {
    int track_id = 0;
    RectF box;
    Vec2 foot_px; // (box.x + box.w * 0.5f, box.y + box.h)
    float score = 0.0f;
    int class_id = 0;
    bool is_predicted = false;
};

struct ByteTrackerConfig {
    float high_conf_thresh = 0.45f;
    float low_conf_thresh = 0.15f;
    float match_iou_high = 0.25f;
    float match_iou_low = 0.20f;
    float new_track_thresh = 0.45f;
    int max_lost_frames = 25;
};

// Lightweight, 0-VRAM pure C++20 ByteTrack multi-object associator.
// Uses an 8-state constant-velocity Kalman filter [cx, cy, a, h, vcx, vcy, va, vh]
// and two-stage Hungarian IoU association.
class ByteTracker {
public:
    explicit ByteTracker(ByteTrackerConfig config = ByteTrackerConfig{});

    void reset();
    void setConfig(const ByteTrackerConfig& config) noexcept { config_ = config; }
    const ByteTrackerConfig& config() const noexcept { return config_; }

    // Processes one frame's detections and returns active tracked objects with stable IDs.
    std::vector<TrackedObject> update(const std::vector<Detection>& detections);

    size_t activeTrackCount() const noexcept { return tracks_.size(); }

    static float computeIoU(const RectF& a, const RectF& b) noexcept;
    static Vec2 footFromBox(const RectF& box) noexcept {
        return Vec2{box.x + box.w * 0.5f, box.y + box.h};
    }

private:
    enum class TrackState : int {
        Tracked = 0,
        Lost = 1
    };

    struct STrack {
        int track_id = 0;
        TrackState state = TrackState::Tracked;
        cv::KalmanFilter kf;
        RectF box;
        float score = 0.0f;
        int class_id = 0;
        int age_frames = 0;
        int hits = 0;
        int lost_frames = 0;

        void init(int id, const Detection& det);
        RectF predict();
        void updateWithDetection(const Detection& det);
        RectF stateToBox() const noexcept;
    };

    static std::vector<int> solveHungarian(
        const std::vector<std::vector<float>>& cost_matrix
    );

    void associateStage(
        const std::vector<size_t>& track_indices,
        const std::vector<size_t>& det_indices,
        const std::vector<Detection>& detections,
        float min_iou,
        std::vector<std::pair<size_t, size_t>>& out_matches,
        std::vector<size_t>& out_unmatched_tracks,
        std::vector<size_t>& out_unmatched_dets
    ) const;

    ByteTrackerConfig config_;
    std::vector<STrack> tracks_;
    int next_track_id_ = 1;
    int frame_id_ = 0;
};

} // namespace replaylark::vision
