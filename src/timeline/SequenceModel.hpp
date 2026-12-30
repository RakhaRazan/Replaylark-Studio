#pragma once

#include "core/Types.hpp"
#include "data/ProjectDatabase.hpp"
#include "telestration/AnimationEvaluator.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace replaylark::timeline {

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

    TimecodeMs timelineEndMs() const noexcept {
        return timeline_start_ms + timeline_duration_ms;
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
    std::vector<TimelineStrip>& mutableStrips() noexcept { return strips_; }

    TimelineStrip* addStrip(TimelineStrip strip);
    bool removeStrip(const std::string& strip_id);

    TimelineStrip* findStripById(const std::string& strip_id) noexcept;
    const TimelineStrip* findStripById(const std::string& strip_id) const noexcept;

    TimecodeMs totalDurationMs() const noexcept;

    // Returns active strips covering timeline_ms sorted in strict Z-order
    // (ascending track_index, then sort_order, then timeline_start_ms, then id).
    std::vector<const TimelineStrip*> stripsAtTime(TimecodeMs timeline_ms) const;

    // Returns all strips on a specific track ordered by timeline_start_ms.
    std::vector<const TimelineStrip*> stripsOnTrack(int track_index) const;

    void normalizeSortOrders();
    void clearStrips() noexcept { strips_.clear(); }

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

    // Transactional persistence with ProjectDatabase (sequences + timeline_strips).
    Result<void> saveToDatabase(ProjectDatabase& db) const;
    Result<void> loadFromDatabase(ProjectDatabase& db, const std::string& sequence_id);

private:
    static std::string toDbStripType(StripType type) noexcept;
    static std::string serializeStripMetadata(const TimelineStrip& strip);
    static TimelineStrip deserializeStripRow(const TimelineStripRow& row);

    SequenceRow metadata_;
    std::vector<TimelineStrip> strips_;
    std::vector<LowerThirdSpec> lower_thirds_;
    ProjectWatermark watermark_;
    std::vector<CameraKeyframe> camera_keyframes_;
    AudioDuckingConfig audio_ducking_;
};

} // namespace replaylark::timeline
