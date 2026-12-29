#pragma once

#include "core/Types.hpp"
#include "vision/IPlayerTracker.hpp"

#include <opencv2/core.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>

namespace replaylark::vision {

struct TrackKeyframe {
    int64_t frame_index = 0;
    TimecodeMs time_ms = 0;
    Vec2 foot_px;
    RectF roi_px;
    float confidence = 1.0f;
    bool is_manual_anchor = false;
};

struct TrackedEntityTrack {
    std::string entity_id;
    std::string label;
    std::string entity_type = "player";
    int team_slot = 0;
    bool manual_mode = false;
    bool detached = false;
    std::map<int64_t, TrackKeyframe> keyframes;
};

class TrackKeyframeEditor {
public:
    TrackKeyframeEditor() = default;
    explicit TrackKeyframeEditor(TrackedEntityTrack track);

    void setTrack(TrackedEntityTrack track);
    const TrackedEntityTrack& track() const noexcept { return track_; }
    TrackedEntityTrack& mutableTrack() noexcept { return track_; }

    void upsertKeyframe(const TrackKeyframe& kf);

    // Inserts a manual anchor at frame_index and smoothly re-interpolates
    // non-manual keyframes between neighboring manual anchors.
    void correctPosition(
        int64_t frame_index,
        Vec2 new_foot_px,
        std::optional<RectF> new_roi_px = std::nullopt,
        TimecodeMs time_ms = 0
    );

    // Re-initializes tracker at anchor_frame_index and re-tracks forward
    // across occlusions up to end_frame_index (stops early at next manual anchor).
    int retrackForwardFromAnchor(
        int64_t anchor_frame_index,
        int64_t end_frame_index,
        IPlayerTracker& tracker,
        const std::function<bool(int64_t, cv::Mat&, TimecodeMs&)>& frame_provider
    );

    // Static stop-frame / manual positioning toggles.
    void setManualMode(bool enabled) noexcept { track_.manual_mode = enabled; }
    bool isManualMode() const noexcept { return track_.manual_mode; }

    // Detaches graphic object from tracker for static stop-frame positioning
    // with zero tracking overhead.
    void forgetPlayer() noexcept;
    bool isDetached() const noexcept { return track_.detached; }

    // Smooth coordinate lookup via linear interpolation between nearest keyframes.
    std::optional<Vec2> sampleEntityPosition(int64_t frame_index) const noexcept;
    std::optional<RectF> sampleEntityRoi(int64_t frame_index) const noexcept;

    // Helpers for bottom-center foot anchor <-> ROI conversion.
    static Vec2 footFromRoi(const RectF& roi) noexcept {
        return Vec2{roi.x + 0.5f * roi.w, roi.y + roi.h};
    }

    static RectF roiFromFoot(Vec2 foot_px, float width, float height) noexcept {
        return RectF{foot_px.x - 0.5f * width, foot_px.y - height, width, height};
    }

    // Serialization compatible with tracked_entities.samples_json.
    std::string serializeSamplesJson() const;
    bool deserializeSamplesJson(const std::string& json_str);

private:
    void smoothReinterpolateAround(int64_t anchor_frame);

    TrackedEntityTrack track_;
};

} // namespace replaylark::vision
