#pragma once

#include "core/Types.hpp"
#include "data/ProjectDatabase.hpp"
#include "effects/EffectStack.hpp"
#include "telestration/AnimationEvaluator.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace replaylark::timeline {

// Rational-tick timeline clock: 90,000 ticks/sec (exact for 23.976, 24, 25, 29.97, 30, 50, 59.94, 60 fps).
using Ticks90k = int64_t;
inline constexpr Ticks90k kTicksPerSecond = 90000;
inline constexpr Ticks90k kTicksPerMs = 90;

enum class TickAlignMode : int {
    Round = 0,
    Floor = 1,
    Ceil = 2
};

constexpr Ticks90k msToTicks90k(TimecodeMs ms) noexcept {
    return static_cast<Ticks90k>(ms) * kTicksPerMs;
}

constexpr TimecodeMs ticks90kToMs(Ticks90k ticks) noexcept {
    return (ticks >= 0)
        ? static_cast<TimecodeMs>((ticks + (kTicksPerMs / 2)) / kTicksPerMs)
        : static_cast<TimecodeMs>((ticks - (kTicksPerMs / 2)) / kTicksPerMs);
}

inline Ticks90k ticksPerFrame90k(int fps_num, int fps_den) noexcept {
    const int64_t num = (fps_num > 0) ? static_cast<int64_t>(fps_num) : 30;
    const int64_t den = (fps_den > 0) ? static_cast<int64_t>(fps_den) : 1;
    const int64_t numerator = kTicksPerSecond * den;
    return std::max<Ticks90k>(1, (numerator + num / 2) / num);
}

inline Ticks90k alignTicksToFps(
    Ticks90k ticks,
    int fps_num,
    int fps_den,
    TickAlignMode mode = TickAlignMode::Round
) noexcept {
    const int64_t num = (fps_num > 0) ? static_cast<int64_t>(fps_num) : 30;
    const int64_t den = (fps_den > 0) ? static_cast<int64_t>(fps_den) : 1;
    const int64_t denom = kTicksPerSecond * den; // e.g. 90000 or 90090000

    // Frame index k such that frame k starts at (k * denom) / num ticks.
    const bool neg = ticks < 0;
    const int64_t abs_ticks = neg ? -ticks : ticks;
    const int64_t scaled = abs_ticks * num;

    int64_t frame_idx = 0;
    if (mode == TickAlignMode::Floor) {
        if (!neg) {
            frame_idx = scaled / denom;
        } else {
            frame_idx = -((scaled + denom - 1) / denom);
        }
    } else if (mode == TickAlignMode::Ceil) {
        if (!neg) {
            frame_idx = (scaled + denom - 1) / denom;
        } else {
            frame_idx = -(scaled / denom);
        }
    } else {
        const int64_t rounded = (scaled + denom / 2) / denom;
        frame_idx = neg ? -rounded : rounded;
    }

    const int64_t tick_num = frame_idx * denom;
    if (tick_num >= 0) {
        return (tick_num + num / 2) / num;
    }
    return -(((-tick_num) + num / 2) / num);
}

struct ClipGroup {
    std::string group_id;
    uint32_t color_rgba = 0x5B4CE6FFu;
    std::vector<std::string> strip_ids;

    nlohmann::json toJson() const;
    static ClipGroup fromJson(const nlohmann::json& j);
};

struct TrackState {
    bool muted = false;
    bool soloed = false;
    bool locked = false;
    bool visible = true;
    bool collapsed = false;
    float gain_db = 0.0f;

    void clamp() noexcept;
    nlohmann::json toJson() const;
    static TrackState fromJson(const nlohmann::json& j);
};

struct OverlapTransition {
    std::string id;
    int track_index = 0;
    std::string front_strip_id;
    std::string rear_strip_id;
    Ticks90k start_ticks = 0;
    Ticks90k end_ticks = 0;
    std::string transition_type = "crossfade"; // "crossfade" | "dissolve" | "dip_to_black" | "wipe" | "slide" | "push" | "equal_power"
    int direction = 0;                         // 0=Left->Right, 1=Right->Left, 2=Top->Bottom, 3=Bottom->Top
    float feather = 0.02f;                     // Wipe / Luma-burn smoothstep feather [0.002, 0.25]

    nlohmann::json toJson() const;
    static OverlapTransition fromJson(const nlohmann::json& j);
};

struct TimelineMarker {
    std::string id;
    Ticks90k ticks = 0;
    std::string label;
    std::string color = "#F8B4CB";

    nlohmann::json toJson() const;
    static TimelineMarker fromJson(const nlohmann::json& j);
};

// Standardized Z-order tracks (lower index renders underneath higher index).
inline constexpr int kTrackVideo = 0;        // Match clips & board2d placeholders
inline constexpr int kTrackStopFrame = 1;    // Non-destructive time-freeze intervals bound to a video strip
inline constexpr int kTrackColorMatte = 2;   // Solid background mattes for title cards / transitions
inline constexpr int kTrackTelestration = 3; // DrawingScene overlays
inline constexpr int kTrackOverlay = 4;      // Text headings, date labels, club logos, watermarks
inline constexpr int kTrackAudio = 5;        // Optional background music track
inline constexpr int kTrackVoiceOver = 6;    // Recorded analyst microphone commentary clips
inline constexpr int kTrackCount = 7;

enum class StripType : int {
    Video = 0,
    Board2d = 1,
    StopFrame = 2,
    ColorMatte = 3,
    Telestration = 4,
    Text = 5,
    Image = 6,
    Audio = 7,
    VoiceOver = 8
};

const char* stripTypeToString(StripType type) noexcept;
StripType stripTypeFromString(const std::string& text) noexcept;
int defaultTrackForStripType(StripType type) noexcept;

struct StopFrameSegment {
    std::string id;
    TimecodeMs anchor_src_ms = 0;
    TimecodeMs hold_duration_ms = 500;
};

struct SpeedRampSegment {
    static constexpr float kMinSpeed = 0.20f;
    static constexpr float kMaxSpeed = 4.0f;

    TimecodeMs source_start_ms = 0;
    TimecodeMs source_end_ms = 0;
    float speed = 1.0f;
    TimecodeMs ease_ms = 200;
    bool mute_during_slowmo = false;

    void clamp() noexcept;
    nlohmann::json toJson() const;
    static SpeedRampSegment fromJson(const nlohmann::json& j);
};

struct CameraKeyframe {
    static constexpr float kMinZoom = 1.0f;
    static constexpr float kMaxZoom = 3.5f;

    TimecodeMs timeline_ms = 0;
    float zoom = 1.0f;
    float center_x = 0.5f;
    float center_y = 0.5f;
    telestration::EasingType easing = telestration::EasingType::EaseInOutCubic;

    void clamp() noexcept;
    nlohmann::json toJson() const;
    static CameraKeyframe fromJson(const nlohmann::json& j);
};

// Evaluates smoothly interpolated, border-safe normalized crop rect (x, y, w, h) at timeline_ms.
// Guarantees x >= 0, y >= 0, x + w <= 1, y + h <= 1 (zero black borders at any zoom/corner).
RectF evaluateCameraTransform(
    const std::vector<CameraKeyframe>& keyframes,
    TimecodeMs timeline_ms
) noexcept;

struct AudioDuckingConfig {
    bool enabled = true;
    float duck_db = -12.0f;            // Music attenuation when voice-over is active
    float video_bed_duck_db = -6.0f;   // Optional crowd bed attenuation on video track
    int attack_ms = 120;
    int release_ms = 350;
    float voice_threshold_db = -36.0f;

    void clamp() noexcept;
    nlohmann::json toJson() const;
    static AudioDuckingConfig fromJson(const nlohmann::json& j);
};

struct ColorMattePayload {
    std::string color_hex = "#331D8A";
    float opacity = 1.0f;
};

struct TextOverlayPayload {
    std::string text;
    std::string font_family = "Segoe UI";
    float font_size_px = 56.0f;
    bool bold = true;
    std::string color_hex = "#FFFFFF";
    bool drop_shadow = true;
    std::string shadow_color_hex = "#0F1012";
    Vec2 position_norm = Vec2{0.5f, 0.45f};
    std::string horizontal_align = "center";
};

struct ImageOverlayPayload {
    std::string relative_path;
    int width_px = 0;
    int height_px = 0;
    int channels = 4;
    Vec2 position_norm = Vec2{0.5f, 0.25f};
    Vec2 scale_norm = Vec2{0.18f, 0.18f};
    float opacity = 1.0f;
};

struct AudioClipPayload {
    std::string relative_path;
    float gain = 1.0f;
    bool muted = false;
    TimecodeMs fade_in_ms = 0;
    TimecodeMs fade_out_ms = 0;
};

enum class TransitionType : int {
    None = 0,
    Crossfade = 1,
    DipToBlack = 2
};

const char* transitionTypeToString(TransitionType type) noexcept;
TransitionType transitionTypeFromString(const std::string& text) noexcept;

struct TransitionSpec {
    TransitionType type = TransitionType::None;
    TimecodeMs duration_ms = 350;

    // Clamps transition duration safely to <= 45% of clip_duration_ms.
    TimecodeMs clampedDurationMs(TimecodeMs clip_duration_ms) const noexcept;
    nlohmann::json toJson() const;
    static TransitionSpec fromJson(const nlohmann::json& j);
};

struct TransitionEval {
    TransitionType type = TransitionType::None;
    float progress = 0.0f;        // [0..1]
    float outgoing_weight = 1.0f; // [0..1] video/audio weight of outgoing clip
    float incoming_weight = 0.0f; // [0..1] video/audio weight of incoming clip
    float black_fade = 0.0f;      // [0..1] dip-to-black darkness factor (1.0 = full black)
};

// Pure smoothstep transition curve evaluator for both video compositing and audio crossfade/fade-out.
TransitionEval evaluateTransitionWeight(TransitionType type, float t_norm) noexcept;

enum class OverlayCorner : int {
    BottomLeft = 0,
    BottomRight = 1,
    TopLeft = 2,
    TopRight = 3
};

const char* overlayCornerToString(OverlayCorner corner) noexcept;
OverlayCorner overlayCornerFromString(const std::string& text) noexcept;

struct LowerThirdSpec {
    std::string id;
    std::string title;
    std::string subtitle;
    std::string accent_color = "#5B4CE6";
    OverlayCorner corner = OverlayCorner::BottomLeft; // BottomLeft | BottomRight | TopLeft
    TimecodeMs start_ms = 0;
    TimecodeMs end_ms = 4000;
    TimecodeMs animate_in_ms = 300; // 300 ms cubic ease-out slide + accent bar
    bool enabled = true;

    bool isActiveAt(TimecodeMs timeline_ms) const noexcept;
    // Returns [0..1] cubic ease-out slide/fade progress at timeline_ms.
    float evaluateAnimProgress(TimecodeMs timeline_ms) const noexcept;
    uint64_t contentHash(int target_width, int target_height) const noexcept;
    nlohmann::json toJson() const;
    static LowerThirdSpec fromJson(const nlohmann::json& j);
};

struct ProjectWatermark {
    static constexpr float kMinOpacity = 0.15f;
    static constexpr float kMaxOpacity = 1.0f;
    static constexpr float kMinScalePct = 5.0f;
    static constexpr float kMaxScalePct = 25.0f;
    static constexpr int kMinMarginPx = 0;
    static constexpr int kMaxMarginPx = 200;

    bool enabled = false;
    std::string image_path;
    OverlayCorner corner = OverlayCorner::TopRight; // TopRight | TopLeft | BottomRight | BottomLeft
    float opacity = 0.65f;   // [0.15..1.0]
    float scale_pct = 12.0f; // [5.0..25.0] (% of frame width)
    int margin_px = 24;      // [0..200]

    void clamp() noexcept;
    nlohmann::json toJson() const;
    static ProjectWatermark fromJson(const nlohmann::json& j);
};

struct TimelineStrip {
    std::string id;
    std::string sequence_id;
    StripType type = StripType::Video;
    int track_index = kTrackVideo;
    int sort_order = 0;

    TimecodeMs timeline_start_ms = 0;
    TimecodeMs timeline_duration_ms = 0;

    // Canonical 90 kHz rational-tick coordinates (transparently synced with ms fields).
    Ticks90k start_ticks = 0;
    Ticks90k duration_ticks = 0;
    Ticks90k source_in_ticks = 0;
    Ticks90k source_out_ticks = 0;
    Ticks90k media_duration_ticks = 0;
    std::string group_id;

    std::string media_id;
    TimecodeMs media_duration_ms = 0;
    TimecodeMs source_in_ms = 0;
    TimecodeMs source_out_ms = 0;
    double playback_rate = 1.0;

    std::string board2d_id;
    std::string tagged_clip_id;
    std::string display_label;
    std::string tag_color_hex;
    std::string drawing_scene_id;
    std::string parent_strip_id;
    TimecodeMs anchor_src_ms = 0;

    TimecodeMs transition_in_ms = 0;
    TimecodeMs transition_out_ms = 0;
    TransitionSpec transition_in;
    TransitionSpec transition_out;

    std::vector<StopFrameSegment> stop_frames;
    std::vector<SpeedRampSegment> speed_ramps;
    std::vector<CameraKeyframe> camera_keyframes;
    ColorMattePayload color_matte;
    TextOverlayPayload text_overlay;
    ImageOverlayPayload image_overlay;
    AudioClipPayload audio_clip;
    std::string payload_json = "{}";

    // Phase E3: Per-clip audio mastering & flat ordered EffectStack.
    float gain_db = 0.0f; // [-24.0..+12.0 dB]
    Ticks90k fade_in_ticks = 0;
    Ticks90k fade_out_ticks = 0;
    std::string fade_curve = "equal_power"; // "equal_power" | "linear" | "s_curve"
    effects::EffectStack effect_stack;

    TimecodeMs timelineEndMs() const noexcept {
        return timeline_start_ms + timeline_duration_ms;
    }

    Ticks90k effectiveStartTicks() const noexcept {
        if ((duration_ticks > 0 || start_ticks > 0) &&
            ticks90kToMs(start_ticks) == timeline_start_ms) {
            return start_ticks;
        }
        return msToTicks90k(timeline_start_ms);
    }

    Ticks90k effectiveDurationTicks() const noexcept {
        if (duration_ticks > 0 &&
            ticks90kToMs(duration_ticks) == timeline_duration_ms) {
            return duration_ticks;
        }
        return msToTicks90k(timeline_duration_ms);
    }

    Ticks90k endTicks() const noexcept {
        return effectiveStartTicks() + effectiveDurationTicks();
    }

    void syncTicksFromMs() noexcept {
        start_ticks = msToTicks90k(timeline_start_ms);
        duration_ticks = msToTicks90k(timeline_duration_ms);
        source_in_ticks = msToTicks90k(source_in_ms);
        source_out_ticks = msToTicks90k(source_out_ms);
        media_duration_ticks = msToTicks90k(media_duration_ms);
    }

    void syncMsFromTicks() noexcept {
        timeline_start_ms = ticks90kToMs(start_ticks);
        timeline_duration_ms = ticks90kToMs(duration_ticks);
        source_in_ms = ticks90kToMs(source_in_ticks);
        source_out_ms = ticks90kToMs(source_out_ticks);
        media_duration_ms = ticks90kToMs(media_duration_ticks);
    }

    void ensureTicksSynced() noexcept {
        if (duration_ticks == 0 && timeline_duration_ms > 0) {
            syncTicksFromMs();
            return;
        }
        if (ticks90kToMs(start_ticks) != timeline_start_ms) {
            start_ticks = msToTicks90k(timeline_start_ms);
        }
        if (ticks90kToMs(duration_ticks) != timeline_duration_ms) {
            duration_ticks = msToTicks90k(timeline_duration_ms);
        }
        if (ticks90kToMs(source_in_ticks) != source_in_ms) {
            source_in_ticks = msToTicks90k(source_in_ms);
        }
        if (ticks90kToMs(source_out_ticks) != source_out_ms) {
            source_out_ticks = msToTicks90k(source_out_ms);
        }
        if (ticks90kToMs(media_duration_ticks) != media_duration_ms) {
            media_duration_ticks = msToTicks90k(media_duration_ms);
        }
    }

    bool containsTimelineMs(TimecodeMs ms) const noexcept {
        return ms >= timeline_start_ms && ms < timelineEndMs();
    }
};

class SequenceModel {
public:
    SequenceModel();

    SequenceRow& metadata() noexcept { return metadata_; }
    const SequenceRow& metadata() const noexcept { return metadata_; }

    const std::vector<TimelineStrip>& strips() const noexcept { return strips_; }
    std::vector<TimelineStrip>& mutableStrips() noexcept {
        invalidateSpatialIndex();
        return strips_;
    }

    TimelineStrip* addStrip(TimelineStrip strip);
    bool removeStrip(const std::string& strip_id);

    TimelineStrip* findStripById(const std::string& strip_id) noexcept;
    const TimelineStrip* findStripById(const std::string& strip_id) const noexcept;

    TimecodeMs totalDurationMs() const noexcept;

    // Returns active strips covering timeline_ms sorted in strict Z-order
    // (ascending track_index, then sort_order, then timeline_start_ms, then id).
    // Uses lazily-built sorted interval index + std::upper_bound in O(log N + K).
    std::vector<const TimelineStrip*> stripsAtTime(TimecodeMs timeline_ms) const;

    // Returns all strips on a specific track ordered by timeline_start_ms.
    std::vector<const TimelineStrip*> stripsOnTrack(int track_index) const;

    void normalizeSortOrders();
    void clearStrips() noexcept {
        strips_.clear();
        invalidateSpatialIndex();
    }

    // Monotonic mutation counter for lazy TimelineSnapIndex rebuilds.
    uint64_t mutationRevision() const noexcept { return mutation_revision_; }
    void invalidateSpatialIndex() noexcept {
        strip_index_dirty_ = true;
        overlap_index_dirty_ = true;
        ++mutation_revision_;
    }

    std::string generateUniqueStripId(const std::string& prefix = "strip") const;

    // Broadcast Lower-Third overlays & Club/Channel Watermark.
    const std::vector<LowerThirdSpec>& lowerThirds() const noexcept { return lower_thirds_; }
    std::vector<LowerThirdSpec>& mutableLowerThirds() noexcept { return lower_thirds_; }
    const LowerThirdSpec* activeLowerThirdAt(TimecodeMs timeline_ms) const noexcept;

    const ProjectWatermark& watermark() const noexcept { return watermark_; }
    ProjectWatermark& mutableWatermark() noexcept { return watermark_; }

    const std::vector<CameraKeyframe>& cameraKeyframes() const noexcept { return camera_keyframes_; }
    std::vector<CameraKeyframe>& mutableCameraKeyframes() noexcept { return camera_keyframes_; }
    RectF evaluateCameraTransform(TimecodeMs timeline_ms) const noexcept;

    const AudioDuckingConfig& audioDucking() const noexcept { return audio_ducking_; }
    AudioDuckingConfig& mutableAudioDucking() noexcept { return audio_ducking_; }

    nlohmann::json broadcastVisualsToJson() const;
    void loadBroadcastVisualsFromJson(const nlohmann::json& j);

    // Phase E2: Per-track states, ClipGroups, Overlaps, In/Out range, Markers.
    const std::array<TrackState, kTrackCount>& trackStates() const noexcept { return track_states_; }
    std::array<TrackState, kTrackCount>& mutableTrackStates() noexcept { return track_states_; }
    const TrackState& trackState(int track_index) const noexcept;
    TrackState& mutableTrackState(int track_index) noexcept;
    bool isTrackLocked(int track_index) const noexcept;
    bool anyTrackSoloed() const noexcept;
    bool isTrackAudible(int track_index) const noexcept;

    const std::vector<ClipGroup>& clipGroups() const noexcept { return clip_groups_; }
    std::vector<ClipGroup>& mutableClipGroups() noexcept { return clip_groups_; }
    const ClipGroup* findGroupById(const std::string& group_id) const noexcept;
    ClipGroup* findGroupById(const std::string& group_id) noexcept;
    const ClipGroup* findGroupForStrip(const std::string& strip_id) const noexcept;

    const std::vector<OverlapTransition>& overlaps() const noexcept { return overlaps_; }
    std::vector<OverlapTransition>& mutableOverlaps() noexcept {
        overlap_index_dirty_ = true;
        ++mutation_revision_;
        return overlaps_;
    }

    // O(log M + K) lookup of overlaps covering timeline_ticks on track_index.
    void findOverlapsAtTicks(
        int track_index,
        Ticks90k timeline_ticks,
        std::vector<const OverlapTransition*>& out
    ) const;

    Ticks90k markInTicks() const noexcept { return mark_in_ticks_; }
    Ticks90k markOutTicks() const noexcept { return mark_out_ticks_; }
    void setMarkInOutTicks(Ticks90k mark_in, Ticks90k mark_out) noexcept;

    const std::vector<TimelineMarker>& markers() const noexcept { return markers_; }
    std::vector<TimelineMarker>& mutableMarkers() noexcept {
        ++mutation_revision_;
        return markers_;
    }

    nlohmann::json timelineE2StateToJson() const;
    void loadTimelineE2StateFromJson(const nlohmann::json& j);

    // Transactional persistence with ProjectDatabase (sequences + timeline_strips).
    Result<void> saveToDatabase(ProjectDatabase& db) const;
    Result<void> loadFromDatabase(ProjectDatabase& db, const std::string& sequence_id);

private:
    static std::string toDbStripType(StripType type) noexcept;
    static std::string serializeStripMetadata(const TimelineStrip& strip);
    static TimelineStrip deserializeStripRow(const TimelineStripRow& row);

    struct SortedStripEntry {
        size_t strip_index = 0;
        TimecodeMs start_ms = 0;
        TimecodeMs end_ms = 0;
        TimecodeMs prefix_max_end_ms = 0;
    };

    struct SortedOverlapEntry {
        size_t overlap_index = 0;
        Ticks90k start_ticks = 0;
        Ticks90k end_ticks = 0;
        Ticks90k prefix_max_end_ticks = 0;
    };

    void ensureStripIndexBuilt() const;
    void ensureOverlapIndexBuilt() const;

    SequenceRow metadata_;
    std::vector<TimelineStrip> strips_;
    std::vector<LowerThirdSpec> lower_thirds_;
    ProjectWatermark watermark_;
    std::vector<CameraKeyframe> camera_keyframes_;
    AudioDuckingConfig audio_ducking_;
    std::array<TrackState, kTrackCount> track_states_{};
    std::vector<ClipGroup> clip_groups_;
    std::vector<OverlapTransition> overlaps_;
    Ticks90k mark_in_ticks_ = -1;
    Ticks90k mark_out_ticks_ = -1;
    std::vector<TimelineMarker> markers_;

    // Lazily rebuilt sorted interval indexes for O(log N + K) active strip & overlap queries.
    mutable std::vector<SortedStripEntry> sorted_strip_index_;
    mutable bool strip_index_dirty_ = true;
    mutable std::vector<SortedOverlapEntry> sorted_overlap_index_;
    mutable bool overlap_index_dirty_ = true;
    uint64_t mutation_revision_ = 1;
};

} // namespace replaylark::timeline
