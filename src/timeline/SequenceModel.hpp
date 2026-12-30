#pragma once

#include "core/Types.hpp"
#include "data/ProjectDatabase.hpp"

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

    std::vector<StopFrameSegment> stop_frames;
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

    // Transactional persistence with ProjectDatabase (sequences + timeline_strips).
    Result<void> saveToDatabase(ProjectDatabase& db) const;
    Result<void> loadFromDatabase(ProjectDatabase& db, const std::string& sequence_id);

private:
    static std::string toDbStripType(StripType type) noexcept;
    static std::string serializeStripMetadata(const TimelineStrip& strip);
    static TimelineStrip deserializeStripRow(const TimelineStripRow& row);

    SequenceRow metadata_;
    std::vector<TimelineStrip> strips_;
};

} // namespace replaylark::timeline
