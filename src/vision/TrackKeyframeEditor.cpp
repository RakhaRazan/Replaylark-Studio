#include "vision/TrackKeyframeEditor.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>

namespace replaylark::vision {

TrackKeyframeEditor::TrackKeyframeEditor(TrackedEntityTrack track)
    : track_(std::move(track)) {}

void TrackKeyframeEditor::setTrack(TrackedEntityTrack track) {
    track_ = std::move(track);
}

void TrackKeyframeEditor::upsertKeyframe(const TrackKeyframe& kf) {
    track_.detached = false;
    track_.keyframes[kf.frame_index] = kf;
}

void TrackKeyframeEditor::forgetPlayer() noexcept {
    track_.detached = true;
    track_.manual_mode = true;
}

void TrackKeyframeEditor::correctPosition(
    int64_t frame_index,
    Vec2 new_foot_px,
    std::optional<RectF> new_roi_px,
    TimecodeMs time_ms
) {
    track_.detached = false;

    RectF resolved_roi;
    if (new_roi_px.has_value()) {
        resolved_roi = *new_roi_px;
    } else if (const auto existing = sampleEntityRoi(frame_index);
               existing.has_value() && existing->w > 1.0f && existing->h > 1.0f) {
        resolved_roi = roiFromFoot(new_foot_px, existing->w, existing->h);
    } else {
        resolved_roi = roiFromFoot(new_foot_px, 32.0f, 64.0f);
    }

    TrackKeyframe anchor;
    anchor.frame_index = frame_index;
    anchor.time_ms = time_ms;
    anchor.foot_px = new_foot_px;
    anchor.roi_px = resolved_roi;
    anchor.confidence = 1.0f;
    anchor.is_manual_anchor = true;

    // Preserve existing timestamp if caller passed 0 and frame already existed.
    const auto it_old = track_.keyframes.find(frame_index);
    if (time_ms == 0 && it_old != track_.keyframes.end()) {
        anchor.time_ms = it_old->second.time_ms;
    }

    // Compute correction delta before overwriting, for smooth forward shift if no later manual anchor exists.
    Vec2 delta{0.0f, 0.0f};
    bool had_old = false;
    if (it_old != track_.keyframes.end()) {
        delta.x = new_foot_px.x - it_old->second.foot_px.x;
        delta.y = new_foot_px.y - it_old->second.foot_px.y;
        had_old = true;
    }

    track_.keyframes[frame_index] = anchor;
    smoothReinterpolateAround(frame_index);

    // If there are auto-tracked frames after this anchor with NO subsequent manual anchor,
    // smoothly shift them by the anchor correction delta so trajectories don't jump backward.
    if (had_old && (std::abs(delta.x) > 1e-3f || std::abs(delta.y) > 1e-3f)) {
        auto it_next = track_.keyframes.upper_bound(frame_index);
        bool has_future_manual = false;
        for (auto it = it_next; it != track_.keyframes.end(); ++it) {
            if (it->second.is_manual_anchor) {
                has_future_manual = true;
                break;
            }
        }
        if (!has_future_manual) {
            for (auto it = it_next; it != track_.keyframes.end(); ++it) {
                it->second.foot_px.x += delta.x;
                it->second.foot_px.y += delta.y;
                it->second.roi_px.x += delta.x;
                it->second.roi_px.y += delta.y;
            }
        }
    }
}

void TrackKeyframeEditor::smoothReinterpolateAround(int64_t anchor_frame) {
    const auto it_anchor = track_.keyframes.find(anchor_frame);
    if (it_anchor == track_.keyframes.end()) {
        return;
    }

    // Re-interpolate non-manual keyframes between previous manual anchor and anchor_frame.
    auto it_prev_manual = track_.keyframes.end();
    for (auto it = track_.keyframes.begin(); it != it_anchor; ++it) {
        if (it->second.is_manual_anchor) {
            it_prev_manual = it;
        }
    }
    if (it_prev_manual != track_.keyframes.end()) {
        const int64_t f0 = it_prev_manual->first;
        const int64_t f1 = it_anchor->first;
        if (f1 > f0) {
            const TrackKeyframe& k0 = it_prev_manual->second;
            const TrackKeyframe& k1 = it_anchor->second;
            for (auto it = std::next(it_prev_manual); it != it_anchor; ++it) {
                const float t = static_cast<float>(it->first - f0) / static_cast<float>(f1 - f0);
                it->second.foot_px = Vec2{
                    k0.foot_px.x + t * (k1.foot_px.x - k0.foot_px.x),
                    k0.foot_px.y + t * (k1.foot_px.y - k0.foot_px.y)
                };
                it->second.roi_px = RectF{
                    k0.roi_px.x + t * (k1.roi_px.x - k0.roi_px.x),
                    k0.roi_px.y + t * (k1.roi_px.y - k0.roi_px.y),
                    k0.roi_px.w + t * (k1.roi_px.w - k0.roi_px.w),
                    k0.roi_px.h + t * (k1.roi_px.h - k0.roi_px.h)
                };
            }
        }
    }

    // Re-interpolate non-manual keyframes between anchor_frame and next manual anchor.
    auto it_next_manual = track_.keyframes.end();
    for (auto it = std::next(it_anchor); it != track_.keyframes.end(); ++it) {
        if (it->second.is_manual_anchor) {
            it_next_manual = it;
            break;
        }
    }
    if (it_next_manual != track_.keyframes.end()) {
        const int64_t f0 = it_anchor->first;
        const int64_t f1 = it_next_manual->first;
        if (f1 > f0) {
            const TrackKeyframe& k0 = it_anchor->second;
            const TrackKeyframe& k1 = it_next_manual->second;
            for (auto it = std::next(it_anchor); it != it_next_manual; ++it) {
                const float t = static_cast<float>(it->first - f0) / static_cast<float>(f1 - f0);
                it->second.foot_px = Vec2{
                    k0.foot_px.x + t * (k1.foot_px.x - k0.foot_px.x),
                    k0.foot_px.y + t * (k1.foot_px.y - k0.foot_px.y)
                };
                it->second.roi_px = RectF{
                    k0.roi_px.x + t * (k1.roi_px.x - k0.roi_px.x),
                    k0.roi_px.y + t * (k1.roi_px.y - k0.roi_px.y),
                    k0.roi_px.w + t * (k1.roi_px.w - k0.roi_px.w),
                    k0.roi_px.h + t * (k1.roi_px.h - k0.roi_px.h)
                };
            }
        }
    }
}

int TrackKeyframeEditor::retrackForwardFromAnchor(
    int64_t anchor_frame_index,
    int64_t end_frame_index,
    IPlayerTracker& tracker,
    const std::function<bool(int64_t, cv::Mat&, TimecodeMs&)>& frame_provider
) {
    if (track_.detached || track_.manual_mode || !frame_provider || end_frame_index <= anchor_frame_index) {
        return 0;
    }

    const auto it_anchor = track_.keyframes.find(anchor_frame_index);
    if (it_anchor == track_.keyframes.end()) {
        return 0;
    }

    cv::Mat anchor_frame;
    TimecodeMs anchor_ms = 0;
    if (!frame_provider(anchor_frame_index, anchor_frame, anchor_ms) || anchor_frame.empty()) {
        return 0;
    }

    if (!tracker.init(anchor_frame, it_anchor->second.roi_px).ok()) {
        return 0;
    }

    int updated_frames = 0;
    for (int64_t f = anchor_frame_index + 1; f <= end_frame_index; ++f) {
        // Stop before overwriting a user-authored manual anchor further ahead.
        const auto existing = track_.keyframes.find(f);
        if (existing != track_.keyframes.end() && existing->second.is_manual_anchor) {
            break;
        }

        cv::Mat frame;
        TimecodeMs t_ms = 0;
        if (!frame_provider(f, frame, t_ms) || frame.empty()) {
            break;
        }

        RectF out_roi;
        float out_conf = 0.0f;
        if (!tracker.update(frame, out_roi, out_conf)) {
            break;
        }

        TrackKeyframe kf;
        kf.frame_index = f;
        kf.time_ms = t_ms;
        kf.roi_px = out_roi;
        kf.foot_px = footFromRoi(out_roi);
        kf.confidence = out_conf;
        kf.is_manual_anchor = false;
        track_.keyframes[f] = kf;
        ++updated_frames;
    }

    return updated_frames;
}

std::optional<Vec2> TrackKeyframeEditor::sampleEntityPosition(int64_t frame_index) const noexcept {
    if (track_.keyframes.empty()) {
        return std::nullopt;
    }

    const auto it = track_.keyframes.lower_bound(frame_index);
    if (it != track_.keyframes.end() && it->first == frame_index) {
        return it->second.foot_px;
    }
    if (it == track_.keyframes.begin()) {
        return it->second.foot_px;
    }
    if (it == track_.keyframes.end()) {
        return std::prev(it)->second.foot_px;
    }

    const auto it_prev = std::prev(it);
    const int64_t f0 = it_prev->first;
    const int64_t f1 = it->first;
    const float t = static_cast<float>(frame_index - f0) / static_cast<float>(f1 - f0);
    return Vec2{
        it_prev->second.foot_px.x + t * (it->second.foot_px.x - it_prev->second.foot_px.x),
        it_prev->second.foot_px.y + t * (it->second.foot_px.y - it_prev->second.foot_px.y)
    };
}

std::optional<RectF> TrackKeyframeEditor::sampleEntityRoi(int64_t frame_index) const noexcept {
    if (track_.keyframes.empty()) {
        return std::nullopt;
    }

    const auto it = track_.keyframes.lower_bound(frame_index);
    if (it != track_.keyframes.end() && it->first == frame_index) {
        return it->second.roi_px;
    }
    if (it == track_.keyframes.begin()) {
        return it->second.roi_px;
    }
    if (it == track_.keyframes.end()) {
        return std::prev(it)->second.roi_px;
    }

    const auto it_prev = std::prev(it);
    const int64_t f0 = it_prev->first;
    const int64_t f1 = it->first;
    const float t = static_cast<float>(frame_index - f0) / static_cast<float>(f1 - f0);
    return RectF{
        it_prev->second.roi_px.x + t * (it->second.roi_px.x - it_prev->second.roi_px.x),
        it_prev->second.roi_px.y + t * (it->second.roi_px.y - it_prev->second.roi_px.y),
        it_prev->second.roi_px.w + t * (it->second.roi_px.w - it_prev->second.roi_px.w),
        it_prev->second.roi_px.h + t * (it->second.roi_px.h - it_prev->second.roi_px.h)
    };
}

std::string TrackKeyframeEditor::serializeSamplesJson() const {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& [_, kf] : track_.keyframes) {
        arr.push_back({
            {"frame_index", kf.frame_index},
            {"time_ms", kf.time_ms},
            {"foot_px", {kf.foot_px.x, kf.foot_px.y}},
            {"roi_px", {kf.roi_px.x, kf.roi_px.y, kf.roi_px.w, kf.roi_px.h}},
            {"confidence", kf.confidence},
            {"is_manual_anchor", kf.is_manual_anchor}
        });
    }
    return arr.dump();
}

bool TrackKeyframeEditor::deserializeSamplesJson(const std::string& json_str) {
    try {
        const auto doc = nlohmann::json::parse(json_str);
        if (!doc.is_array()) {
            return false;
        }
        track_.keyframes.clear();
        for (const auto& item : doc) {
            if (!item.is_object()) {
                continue;
            }
            TrackKeyframe kf;
            kf.frame_index = item.value("frame_index", int64_t{0});
            kf.time_ms = item.value("time_ms", TimecodeMs{0});
            if (item.contains("foot_px") && item["foot_px"].is_array() && item["foot_px"].size() == 2) {
                kf.foot_px.x = item["foot_px"][0].get<float>();
                kf.foot_px.y = item["foot_px"][1].get<float>();
            }
            if (item.contains("roi_px") && item["roi_px"].is_array() && item["roi_px"].size() == 4) {
                kf.roi_px.x = item["roi_px"][0].get<float>();
                kf.roi_px.y = item["roi_px"][1].get<float>();
                kf.roi_px.w = item["roi_px"][2].get<float>();
                kf.roi_px.h = item["roi_px"][3].get<float>();
            }
            kf.confidence = item.value("confidence", 1.0f);
            kf.is_manual_anchor = item.value("is_manual_anchor", false);
            track_.keyframes[kf.frame_index] = kf;
        }
        return true;
    } catch (...) {
        return false;
    }
}

} // namespace replaylark::vision
