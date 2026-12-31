#include "timeline/SequenceModel.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace replaylark::timeline {

const char* stripTypeToString(StripType type) noexcept {
    switch (type) {
        case StripType::Video: return "video";
        case StripType::Board2d: return "board2d";
        case StripType::StopFrame: return "stop_frame";
        case StripType::ColorMatte: return "color_matte";
        case StripType::Telestration: return "telestration";
        case StripType::Text: return "text";
        case StripType::Image: return "image";
        case StripType::Audio: return "audio";
        case StripType::VoiceOver: return "voice_over";
    }
    return "video";
}

StripType stripTypeFromString(const std::string& text) noexcept {
    if (text == "video" || text == "video_clip") return StripType::Video;
    if (text == "board2d" || text == "board2d_clip") return StripType::Board2d;
    if (text == "stop_frame") return StripType::StopFrame;
    if (text == "color_matte") return StripType::ColorMatte;
    if (text == "telestration") return StripType::Telestration;
    if (text == "text") return StripType::Text;
    if (text == "image") return StripType::Image;
    if (text == "audio") return StripType::Audio;
    if (text == "voice_over") return StripType::VoiceOver;
    return StripType::Video;
}

int defaultTrackForStripType(StripType type) noexcept {
    switch (type) {
        case StripType::Video:
        case StripType::Board2d:
            return kTrackVideo;
        case StripType::StopFrame:
            return kTrackStopFrame;
        case StripType::ColorMatte:
            return kTrackColorMatte;
        case StripType::Telestration:
            return kTrackTelestration;
        case StripType::Text:
        case StripType::Image:
            return kTrackOverlay;
        case StripType::Audio:
            return kTrackAudio;
        case StripType::VoiceOver:
            return kTrackVoiceOver;
    }
    return kTrackVideo;
}

const char* transitionTypeToString(TransitionType type) noexcept {
    switch (type) {
        case TransitionType::None: return "none";
        case TransitionType::Crossfade: return "crossfade";
        case TransitionType::DipToBlack: return "dip_to_black";
    }
    return "none";
}

TransitionType transitionTypeFromString(const std::string& text) noexcept {
    if (text == "crossfade") return TransitionType::Crossfade;
    if (text == "dip_to_black") return TransitionType::DipToBlack;
    return TransitionType::None;
}

TimecodeMs TransitionSpec::clampedDurationMs(TimecodeMs clip_duration_ms) const noexcept {
    if (type == TransitionType::None || clip_duration_ms <= 0 || duration_ms <= 0) {
        return 0;
    }
    const TimecodeMs max_allowed = static_cast<TimecodeMs>(
        std::floor(static_cast<double>(clip_duration_ms) * 0.45)
    );
    return std::clamp(duration_ms, TimecodeMs{0}, std::max<TimecodeMs>(0, max_allowed));
}

nlohmann::json TransitionSpec::toJson() const {
    return nlohmann::json{
        {"type", transitionTypeToString(type)},
        {"duration_ms", std::max<TimecodeMs>(0, duration_ms)}
    };
}

TransitionSpec TransitionSpec::fromJson(const nlohmann::json& j) {
    TransitionSpec spec;
    if (!j.is_object()) {
        return spec;
    }
    if (j.contains("type") && j["type"].is_string()) {
        spec.type = transitionTypeFromString(j["type"].get<std::string>());
    }
    if (j.contains("duration_ms") && j["duration_ms"].is_number_integer()) {
        spec.duration_ms = std::max<TimecodeMs>(0, j["duration_ms"].get<TimecodeMs>());
    }
    return spec;
}

TransitionEval evaluateTransitionWeight(TransitionType type, float t_norm) noexcept {
    TransitionEval ev;
    ev.type = type;
    const float t = std::clamp(t_norm, 0.0f, 1.0f);
    ev.progress = t;

    auto smooth = [](float x) noexcept -> float {
        const float c = std::clamp(x, 0.0f, 1.0f);
        return c * c * (3.0f - 2.0f * c);
    };

    if (type == TransitionType::Crossfade) {
        const float s = smooth(t);
        ev.outgoing_weight = 1.0f - s;
        ev.incoming_weight = s;
        ev.black_fade = 0.0f;
    } else if (type == TransitionType::DipToBlack) {
        if (t <= 0.5f) {
            const float s = smooth(t * 2.0f);
            ev.outgoing_weight = 1.0f - s;
            ev.incoming_weight = 0.0f;
            ev.black_fade = s;
        } else {
            const float s = smooth((t - 0.5f) * 2.0f);
            ev.outgoing_weight = 0.0f;
            ev.incoming_weight = s;
            ev.black_fade = 1.0f - s;
        }
    } else {
        ev.outgoing_weight = 1.0f;
        ev.incoming_weight = 0.0f;
        ev.black_fade = 0.0f;
    }
    return ev;
}

const char* overlayCornerToString(OverlayCorner corner) noexcept {
    switch (corner) {
        case OverlayCorner::BottomLeft: return "bottom_left";
        case OverlayCorner::BottomRight: return "bottom_right";
        case OverlayCorner::TopLeft: return "top_left";
        case OverlayCorner::TopRight: return "top_right";
    }
    return "bottom_left";
}

OverlayCorner overlayCornerFromString(const std::string& text) noexcept {
    if (text == "bottom_right") return OverlayCorner::BottomRight;
    if (text == "top_left") return OverlayCorner::TopLeft;
    if (text == "top_right") return OverlayCorner::TopRight;
    return OverlayCorner::BottomLeft;
}

bool LowerThirdSpec::isActiveAt(TimecodeMs timeline_ms) const noexcept {
    return enabled && !title.empty() && timeline_ms >= start_ms && timeline_ms < end_ms;
}

float LowerThirdSpec::evaluateAnimProgress(TimecodeMs timeline_ms) const noexcept {
    if (!isActiveAt(timeline_ms)) {
        return 0.0f;
    }
    const TimecodeMs dur = std::max<TimecodeMs>(1, end_ms - start_ms);
    const TimecodeMs anim_ms = std::clamp(animate_in_ms, TimecodeMs{0}, dur / 2);
    if (anim_ms <= 0) {
        return 1.0f;
    }
    const TimecodeMs rel_in = timeline_ms - start_ms;
    const TimecodeMs rel_out = end_ms - timeline_ms;
    float p = 1.0f;
    if (rel_in < anim_ms) {
        const float u = std::clamp(static_cast<float>(rel_in) / static_cast<float>(anim_ms), 0.0f, 1.0f);
        const float inv = 1.0f - u;
        p = std::min(p, 1.0f - inv * inv * inv); // Cubic ease-out
    }
    if (rel_out < anim_ms) {
        const float u = std::clamp(static_cast<float>(rel_out) / static_cast<float>(anim_ms), 0.0f, 1.0f);
        const float inv = 1.0f - u;
        p = std::min(p, 1.0f - inv * inv * inv);
    }
    return std::clamp(p, 0.0f, 1.0f);
}

uint64_t LowerThirdSpec::contentHash(int target_width, int target_height) const noexcept {
    uint64_t h = 14695981039346656037ULL;
    auto mixBytes = [&h](const void* data, size_t len) noexcept {
        const auto* bytes = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < len; ++i) {
            h ^= static_cast<uint64_t>(bytes[i]);
            h *= 1099511628211ULL;
        }
    };
    mixBytes(title.data(), title.size());
    const uint8_t sep = 0x1F;
    mixBytes(&sep, 1);
    mixBytes(subtitle.data(), subtitle.size());
    mixBytes(&sep, 1);
    mixBytes(accent_color.data(), accent_color.size());
    const int corner_i = static_cast<int>(corner);
    mixBytes(&corner_i, sizeof(corner_i));
    mixBytes(&target_width, sizeof(target_width));
    mixBytes(&target_height, sizeof(target_height));
    return h;
}

nlohmann::json LowerThirdSpec::toJson() const {
    return nlohmann::json{
        {"id", id},
        {"title", title},
        {"subtitle", subtitle},
        {"accent_color", accent_color},
        {"corner", overlayCornerToString(corner)},
        {"start_ms", start_ms},
        {"end_ms", end_ms},
        {"animate_in_ms", std::max<TimecodeMs>(0, animate_in_ms)},
        {"enabled", enabled}
    };
}

LowerThirdSpec LowerThirdSpec::fromJson(const nlohmann::json& j) {
    LowerThirdSpec lt;
    if (!j.is_object()) {
        return lt;
    }
    lt.id = j.value("id", std::string{});
    lt.title = j.value("title", std::string{});
    lt.subtitle = j.value("subtitle", std::string{});
    lt.accent_color = j.value("accent_color", std::string{"#5B4CE6"});
    if (lt.accent_color.size() < 7 || lt.accent_color[0] != '#') {
        lt.accent_color = "#5B4CE6";
    }
    lt.corner = overlayCornerFromString(j.value("corner", std::string{"bottom_left"}));
    if (lt.corner == OverlayCorner::TopRight) {
        lt.corner = OverlayCorner::BottomLeft;
    }
    lt.start_ms = j.value("start_ms", TimecodeMs{0});
    lt.end_ms = j.value("end_ms", TimecodeMs{4000});
    if (lt.end_ms < lt.start_ms) {
        lt.end_ms = lt.start_ms;
    }
    lt.animate_in_ms = std::max<TimecodeMs>(0, j.value("animate_in_ms", TimecodeMs{300}));
    lt.enabled = j.value("enabled", true);
    return lt;
}

void ProjectWatermark::clamp() noexcept {
    opacity = std::clamp(opacity, kMinOpacity, kMaxOpacity);
    scale_pct = std::clamp(scale_pct, kMinScalePct, kMaxScalePct);
    margin_px = std::clamp(margin_px, kMinMarginPx, kMaxMarginPx);
}

void SpeedRampSegment::clamp() noexcept {
    if (source_start_ms < 0) source_start_ms = 0;
    if (source_end_ms < source_start_ms) source_end_ms = source_start_ms;
    speed = std::clamp(speed, kMinSpeed, kMaxSpeed);
    const TimecodeMs span = source_end_ms - source_start_ms;
    ease_ms = std::clamp(ease_ms, TimecodeMs{0}, std::max<TimecodeMs>(0, span / 2));
}

nlohmann::json SpeedRampSegment::toJson() const {
    SpeedRampSegment copy = *this;
    copy.clamp();
    return nlohmann::json{
        {"source_start_ms", copy.source_start_ms},
        {"source_end_ms", copy.source_end_ms},
        {"speed", copy.speed},
        {"ease_ms", copy.ease_ms},
        {"mute_during_slowmo", copy.mute_during_slowmo}
    };
}

SpeedRampSegment SpeedRampSegment::fromJson(const nlohmann::json& j) {
    SpeedRampSegment seg;
    if (!j.is_object()) {
        return seg;
    }
    seg.source_start_ms = j.value("source_start_ms", TimecodeMs{0});
    seg.source_end_ms = j.value("source_end_ms", TimecodeMs{0});
    seg.speed = j.value("speed", 1.0f);
    seg.ease_ms = j.value("ease_ms", TimecodeMs{200});
    seg.mute_during_slowmo = j.value("mute_during_slowmo", false);
    seg.clamp();
    return seg;
}

void CameraKeyframe::clamp() noexcept {
    if (timeline_ms < 0) timeline_ms = 0;
    zoom = std::clamp(zoom, kMinZoom, kMaxZoom);
    center_x = std::clamp(center_x, 0.0f, 1.0f);
    center_y = std::clamp(center_y, 0.0f, 1.0f);
}

nlohmann::json CameraKeyframe::toJson() const {
    CameraKeyframe copy = *this;
    copy.clamp();
    return nlohmann::json{
        {"timeline_ms", copy.timeline_ms},
        {"zoom", copy.zoom},
        {"center_x", copy.center_x},
        {"center_y", copy.center_y},
        {"easing", telestration::easingToString(copy.easing)}
    };
}

CameraKeyframe CameraKeyframe::fromJson(const nlohmann::json& j) {
    CameraKeyframe kf;
    if (!j.is_object()) {
        return kf;
    }
    kf.timeline_ms = j.value("timeline_ms", TimecodeMs{0});
    kf.zoom = j.value("zoom", 1.0f);
    kf.center_x = j.value("center_x", 0.5f);
    kf.center_y = j.value("center_y", 0.5f);
    if (j.contains("easing") && j["easing"].is_string()) {
        kf.easing = telestration::easingFromString(j["easing"].get<std::string>());
    }
    kf.clamp();
    return kf;
}

RectF evaluateCameraTransform(
    const std::vector<CameraKeyframe>& keyframes,
    TimecodeMs timeline_ms
) noexcept {
    if (keyframes.empty()) {
        return RectF{0.0f, 0.0f, 1.0f, 1.0f};
    }

    auto makeSafeRect = [](float zoom, float cx, float cy) noexcept -> RectF {
        const float z = std::clamp(zoom, CameraKeyframe::kMinZoom, CameraKeyframe::kMaxZoom);
        if (z <= 1.0001f) {
            return RectF{0.0f, 0.0f, 1.0f, 1.0f};
        }
        const float w = 1.0f / z;
        const float h = 1.0f / z;
        const float half_w = 0.5f * w;
        const float half_h = 0.5f * h;
        const float safe_cx = std::clamp(cx, half_w, 1.0f - half_w);
        const float safe_cy = std::clamp(cy, half_h, 1.0f - half_h);
        return RectF{
            std::clamp(safe_cx - half_w, 0.0f, 1.0f - w),
            std::clamp(safe_cy - half_h, 0.0f, 1.0f - h),
            w,
            h
        };
    };

    // Sort a lightweight copy by timeline_ms so unsorted caller input still works deterministically.
    std::vector<CameraKeyframe> sorted = keyframes;
    std::stable_sort(
        sorted.begin(),
        sorted.end(),
        [](const CameraKeyframe& a, const CameraKeyframe& b) {
            return a.timeline_ms < b.timeline_ms;
        }
    );

    if (timeline_ms <= sorted.front().timeline_ms) {
        const auto& k = sorted.front();
        return makeSafeRect(k.zoom, k.center_x, k.center_y);
    }
    if (timeline_ms >= sorted.back().timeline_ms) {
        const auto& k = sorted.back();
        return makeSafeRect(k.zoom, k.center_x, k.center_y);
    }

    for (size_t i = 0; i + 1 < sorted.size(); ++i) {
        const auto& k0 = sorted[i];
        const auto& k1 = sorted[i + 1];
        if (timeline_ms >= k0.timeline_ms && timeline_ms <= k1.timeline_ms) {
            const TimecodeMs span = k1.timeline_ms - k0.timeline_ms;
            if (span <= 0) {
                return makeSafeRect(k1.zoom, k1.center_x, k1.center_y);
            }
            const float raw_t = static_cast<float>(timeline_ms - k0.timeline_ms) / static_cast<float>(span);
            const float eased_t = telestration::AnimationEvaluator::applyEasing(raw_t, k1.easing);
            const float zoom = k0.zoom + (k1.zoom - k0.zoom) * eased_t;
            const float cx = k0.center_x + (k1.center_x - k0.center_x) * eased_t;
            const float cy = k0.center_y + (k1.center_y - k0.center_y) * eased_t;
            return makeSafeRect(zoom, cx, cy);
        }
    }

    return RectF{0.0f, 0.0f, 1.0f, 1.0f};
}

void AudioDuckingConfig::clamp() noexcept {
    duck_db = std::clamp(duck_db, -30.0f, 0.0f);
    video_bed_duck_db = std::clamp(video_bed_duck_db, -24.0f, 0.0f);
    attack_ms = std::clamp(attack_ms, 10, 1000);
    release_ms = std::clamp(release_ms, 20, 2000);
    voice_threshold_db = std::clamp(voice_threshold_db, -60.0f, -6.0f);
}

nlohmann::json AudioDuckingConfig::toJson() const {
    AudioDuckingConfig copy = *this;
    copy.clamp();
    return nlohmann::json{
        {"enabled", copy.enabled},
        {"duck_db", copy.duck_db},
        {"video_bed_duck_db", copy.video_bed_duck_db},
        {"attack_ms", copy.attack_ms},
        {"release_ms", copy.release_ms},
        {"voice_threshold_db", copy.voice_threshold_db}
    };
}

AudioDuckingConfig AudioDuckingConfig::fromJson(const nlohmann::json& j) {
    AudioDuckingConfig cfg;
    if (!j.is_object()) {
        return cfg;
    }
    cfg.enabled = j.value("enabled", true);
    cfg.duck_db = j.value("duck_db", -12.0f);
    cfg.video_bed_duck_db = j.value("video_bed_duck_db", -6.0f);
    cfg.attack_ms = j.value("attack_ms", 120);
    cfg.release_ms = j.value("release_ms", 350);
    cfg.voice_threshold_db = j.value("voice_threshold_db", -36.0f);
    cfg.clamp();
    return cfg;
}

nlohmann::json ProjectWatermark::toJson() const {
    ProjectWatermark copy = *this;
    copy.clamp();
    return nlohmann::json{
        {"enabled", copy.enabled},
        {"image_path", copy.image_path},
        {"corner", overlayCornerToString(copy.corner)},
        {"opacity", copy.opacity},
        {"scale_pct", copy.scale_pct},
        {"margin_px", copy.margin_px}
    };
}

ProjectWatermark ProjectWatermark::fromJson(const nlohmann::json& j) {
    ProjectWatermark wm;
    if (!j.is_object()) {
        return wm;
    }
    wm.enabled = j.value("enabled", false);
    wm.image_path = j.value("image_path", std::string{});
    wm.corner = overlayCornerFromString(j.value("corner", std::string{"top_right"}));
    wm.opacity = j.value("opacity", 0.65f);
    wm.scale_pct = j.value("scale_pct", 12.0f);
    wm.margin_px = j.value("margin_px", 24);
    wm.clamp();
    return wm;
}

nlohmann::json ClipGroup::toJson() const {
    return nlohmann::json{
        {"group_id", group_id},
        {"color_rgba", color_rgba},
        {"strip_ids", strip_ids}
    };
}

ClipGroup ClipGroup::fromJson(const nlohmann::json& j) {
    ClipGroup g;
    if (!j.is_object()) return g;
    g.group_id = j.value("group_id", std::string{});
    g.color_rgba = j.value("color_rgba", 0x5B4CE6FFu);
    if (j.contains("strip_ids") && j["strip_ids"].is_array()) {
        for (const auto& item : j["strip_ids"]) {
            if (item.is_string()) {
                g.strip_ids.push_back(item.get<std::string>());
            }
        }
    }
    return g;
}

void TrackState::clamp() noexcept {
    gain_db = std::clamp(gain_db, -48.0f, 12.0f);
}

nlohmann::json TrackState::toJson() const {
    TrackState copy = *this;
    copy.clamp();
    return nlohmann::json{
        {"muted", copy.muted},
        {"soloed", copy.soloed},
        {"locked", copy.locked},
        {"visible", copy.visible},
        {"collapsed", copy.collapsed},
        {"gain_db", copy.gain_db}
    };
}

TrackState TrackState::fromJson(const nlohmann::json& j) {
    TrackState ts;
    if (!j.is_object()) return ts;
    ts.muted = j.value("muted", false);
    ts.soloed = j.value("soloed", false);
    ts.locked = j.value("locked", false);
    ts.visible = j.value("visible", true);
    ts.collapsed = j.value("collapsed", false);
    ts.gain_db = j.value("gain_db", 0.0f);
    ts.clamp();
    return ts;
}

nlohmann::json OverlapTransition::toJson() const {
    return nlohmann::json{
        {"id", id},
        {"track_index", track_index},
        {"front_strip_id", front_strip_id},
        {"rear_strip_id", rear_strip_id},
        {"start_ticks", start_ticks},
        {"end_ticks", end_ticks},
        {"transition_type", transition_type},
        {"direction", direction},
        {"feather", feather}
    };
}

OverlapTransition OverlapTransition::fromJson(const nlohmann::json& j) {
    OverlapTransition ov;
    if (!j.is_object()) return ov;
    ov.id = j.value("id", std::string{});
    ov.track_index = j.value("track_index", 0);
    ov.front_strip_id = j.value("front_strip_id", std::string{});
    ov.rear_strip_id = j.value("rear_strip_id", std::string{});
    ov.start_ticks = j.value("start_ticks", Ticks90k{0});
    ov.end_ticks = j.value("end_ticks", Ticks90k{0});
    ov.transition_type = j.value("transition_type", std::string{"crossfade"});
    if (ov.transition_type != "crossfade" &&
        ov.transition_type != "dissolve" &&
        ov.transition_type != "dip_to_black" &&
        ov.transition_type != "wipe" &&
        ov.transition_type != "slide" &&
        ov.transition_type != "push" &&
        ov.transition_type != "equal_power") {
        ov.transition_type = "crossfade";
    }
    ov.direction = std::clamp(j.value("direction", 0), 0, 3);
    ov.feather = std::clamp(j.value("feather", 0.02f), 0.002f, 0.25f);
    return ov;
}

nlohmann::json TimelineMarker::toJson() const {
    return nlohmann::json{
        {"id", id},
        {"ticks", ticks},
        {"label", label},
        {"color", color}
    };
}

TimelineMarker TimelineMarker::fromJson(const nlohmann::json& j) {
    TimelineMarker m;
    if (!j.is_object()) return m;
    m.id = j.value("id", std::string{});
    m.ticks = std::max<Ticks90k>(0, j.value("ticks", Ticks90k{0}));
    m.label = j.value("label", std::string{});
    m.color = j.value("color", std::string{"#F8B4CB"});
    return m;
}

SequenceModel::SequenceModel() {
    metadata_.id = "seq_main";
    metadata_.name = "Main Sequence";
    metadata_.width = 1920;
    metadata_.height = 1080;
    metadata_.fps_num = 30;
    metadata_.fps_den = 1;
}

TimelineStrip* SequenceModel::addStrip(TimelineStrip strip) {
    if (strip.id.empty()) {
        strip.id = generateUniqueStripId(stripTypeToString(strip.type));
    }
    if (strip.sequence_id.empty()) {
        strip.sequence_id = metadata_.id;
    }
    strip.ensureTicksSynced();
    strips_.push_back(std::move(strip));
    invalidateSpatialIndex();
    return &strips_.back();
}

bool SequenceModel::removeStrip(const std::string& strip_id) {
    const auto it = std::find_if(
        strips_.begin(),
        strips_.end(),
        [&strip_id](const TimelineStrip& s) { return s.id == strip_id; }
    );
    if (it == strips_.end()) {
        return false;
    }
    strips_.erase(it);
    invalidateSpatialIndex();
    return true;
}

TimelineStrip* SequenceModel::findStripById(const std::string& strip_id) noexcept {
    for (auto& strip : strips_) {
        if (strip.id == strip_id) {
            return &strip;
        }
    }
    return nullptr;
}

const TimelineStrip* SequenceModel::findStripById(const std::string& strip_id) const noexcept {
    for (const auto& strip : strips_) {
        if (strip.id == strip_id) {
            return &strip;
        }
    }
    return nullptr;
}

TimecodeMs SequenceModel::totalDurationMs() const noexcept {
    TimecodeMs max_end = 0;
    for (const auto& strip : strips_) {
        const TimecodeMs end_ms = strip.timelineEndMs();
        if (end_ms > max_end) {
            max_end = end_ms;
        }
    }
    return max_end;
}

void SequenceModel::ensureStripIndexBuilt() const {
    if (!strip_index_dirty_) {
        return;
    }
    sorted_strip_index_.clear();
    sorted_strip_index_.reserve(strips_.size());
    for (size_t i = 0; i < strips_.size(); ++i) {
        const auto& s = strips_[i];
        sorted_strip_index_.push_back(SortedStripEntry{
            i,
            s.timeline_start_ms,
            s.timelineEndMs(),
            s.timelineEndMs()
        });
    }
    std::sort(
        sorted_strip_index_.begin(),
        sorted_strip_index_.end(),
        [](const SortedStripEntry& a, const SortedStripEntry& b) {
            if (a.start_ms != b.start_ms) {
                return a.start_ms < b.start_ms;
            }
            return a.strip_index < b.strip_index;
        }
    );
    TimecodeMs running_max = 0;
    for (auto& e : sorted_strip_index_) {
        if (e.end_ms > running_max) {
            running_max = e.end_ms;
        }
        e.prefix_max_end_ms = running_max;
    }
    strip_index_dirty_ = false;
}

void SequenceModel::ensureOverlapIndexBuilt() const {
    if (!overlap_index_dirty_) {
        return;
    }
    sorted_overlap_index_.clear();
    sorted_overlap_index_.reserve(overlaps_.size());
    for (size_t i = 0; i < overlaps_.size(); ++i) {
        const auto& ov = overlaps_[i];
        sorted_overlap_index_.push_back(SortedOverlapEntry{
            i,
            ov.start_ticks,
            ov.end_ticks,
            ov.end_ticks
        });
    }
    std::sort(
        sorted_overlap_index_.begin(),
        sorted_overlap_index_.end(),
        [](const SortedOverlapEntry& a, const SortedOverlapEntry& b) {
            if (a.start_ticks != b.start_ticks) {
                return a.start_ticks < b.start_ticks;
            }
            return a.overlap_index < b.overlap_index;
        }
    );
    Ticks90k running_max = 0;
    for (auto& e : sorted_overlap_index_) {
        if (e.end_ticks > running_max) {
            running_max = e.end_ticks;
        }
        e.prefix_max_end_ticks = running_max;
    }
    overlap_index_dirty_ = false;
}

void SequenceModel::findOverlapsAtTicks(
    int track_index,
    Ticks90k timeline_ticks,
    std::vector<const OverlapTransition*>& out
) const {
    out.clear();
    if (overlaps_.empty()) {
        return;
    }
    ensureOverlapIndexBuilt();
    const auto upper = std::upper_bound(
        sorted_overlap_index_.begin(),
        sorted_overlap_index_.end(),
        timeline_ticks,
        [](Ticks90k t, const SortedOverlapEntry& e) { return t < e.start_ticks; }
    );
    auto it = upper;
    while (it != sorted_overlap_index_.begin()) {
        --it;
        if (it->prefix_max_end_ticks <= timeline_ticks) {
            break;
        }
        if (timeline_ticks < it->end_ticks) {
            const auto& ov = overlaps_[it->overlap_index];
            if (ov.track_index == track_index) {
                out.push_back(&ov);
            }
        }
    }
}

std::vector<const TimelineStrip*> SequenceModel::stripsAtTime(TimecodeMs timeline_ms) const {
    std::vector<const TimelineStrip*> result;
    if (strips_.empty()) {
        return result;
    }
    ensureStripIndexBuilt();

    // O(log N) binary search for first strip with start_ms > timeline_ms,
    // then walk backward only while prefix_max_end_ms > timeline_ms -> O(log N + K).
    const auto upper = std::upper_bound(
        sorted_strip_index_.begin(),
        sorted_strip_index_.end(),
        timeline_ms,
        [](TimecodeMs t, const SortedStripEntry& e) { return t < e.start_ms; }
    );

    result.reserve(8);
    auto it = upper;
    while (it != sorted_strip_index_.begin()) {
        --it;
        if (it->prefix_max_end_ms <= timeline_ms) {
            break;
        }
        if (timeline_ms < it->end_ms) {
            result.push_back(&strips_[it->strip_index]);
        }
    }

    if (result.size() > 1) {
        std::sort(
            result.begin(),
            result.end(),
            [](const TimelineStrip* a, const TimelineStrip* b) {
                if (a->track_index != b->track_index) {
                    return a->track_index < b->track_index;
                }
                if (a->sort_order != b->sort_order) {
                    return a->sort_order < b->sort_order;
                }
                if (a->timeline_start_ms != b->timeline_start_ms) {
                    return a->timeline_start_ms < b->timeline_start_ms;
                }
                return a->id < b->id;
            }
        );
    }

    return result;
}

std::vector<const TimelineStrip*> SequenceModel::stripsOnTrack(int track_index) const {
    std::vector<const TimelineStrip*> result;
    for (const auto& strip : strips_) {
        if (strip.track_index == track_index) {
            result.push_back(&strip);
        }
    }

    std::sort(
        result.begin(),
        result.end(),
        [](const TimelineStrip* a, const TimelineStrip* b) {
            if (a->timeline_start_ms != b->timeline_start_ms) {
                return a->timeline_start_ms < b->timeline_start_ms;
            }
            if (a->sort_order != b->sort_order) {
                return a->sort_order < b->sort_order;
            }
            return a->id < b->id;
        }
    );

    return result;
}

void SequenceModel::normalizeSortOrders() {
    std::unordered_map<int, std::vector<TimelineStrip*>> by_track;
    for (auto& strip : strips_) {
        by_track[strip.track_index].push_back(&strip);
    }

    for (auto& [track, list] : by_track) {
        (void)track;
        std::sort(
            list.begin(),
            list.end(),
            [](const TimelineStrip* a, const TimelineStrip* b) {
                if (a->timeline_start_ms != b->timeline_start_ms) {
                    return a->timeline_start_ms < b->timeline_start_ms;
                }
                if (a->sort_order != b->sort_order) {
                    return a->sort_order < b->sort_order;
                }
                return a->id < b->id;
            }
        );
        int order = 0;
        for (TimelineStrip* s : list) {
            s->sort_order = order++;
        }
    }
    invalidateSpatialIndex();
}

std::string SequenceModel::generateUniqueStripId(const std::string& prefix) const {
    const std::string safe_prefix = prefix.empty() ? "strip" : prefix;
    for (int idx = 1; idx < 1000000; ++idx) {
        const std::string candidate = safe_prefix + "_" + std::to_string(idx);
        if (findStripById(candidate) == nullptr) {
            return candidate;
        }
    }
    return safe_prefix + "_overflow";
}

std::string SequenceModel::toDbStripType(StripType type) noexcept {
    switch (type) {
        case StripType::StopFrame:
            return "stop_frame";
        case StripType::Board2d:
            return "board2d_clip";
        case StripType::Video:
        case StripType::ColorMatte:
        case StripType::Telestration:
        case StripType::Text:
        case StripType::Image:
        case StripType::Audio:
        case StripType::VoiceOver:
            return "video_clip";
    }
    return "video_clip";
}

std::string SequenceModel::serializeStripMetadata(const TimelineStrip& strip) {
    nlohmann::json j = nlohmann::json::object();
    j["nle_strip_type"] = stripTypeToString(strip.type);
    j["media_duration_ms"] = strip.media_duration_ms;

    TimelineStrip synced = strip;
    synced.ensureTicksSynced();
    j["start_ticks"] = synced.start_ticks;
    j["duration_ticks"] = synced.duration_ticks;
    j["source_in_ticks"] = synced.source_in_ticks;
    j["source_out_ticks"] = synced.source_out_ticks;
    j["media_duration_ticks"] = synced.media_duration_ticks;
    if (!synced.group_id.empty()) {
        j["group_id"] = synced.group_id;
    }

    if (!strip.drawing_scene_id.empty()) {
        j["drawing_scene_id"] = strip.drawing_scene_id;
    }
    if (!strip.display_label.empty()) {
        j["display_label"] = strip.display_label;
    }
    if (!strip.tag_color_hex.empty()) {
        j["tag_color_hex"] = strip.tag_color_hex;
    }
    if (!strip.parent_strip_id.empty()) {
        j["parent_strip_id"] = strip.parent_strip_id;
    }
    if (strip.anchor_src_ms != 0 || strip.type == StripType::StopFrame) {
        j["anchor_src_ms"] = strip.anchor_src_ms;
    }

    if (!strip.stop_frames.empty()) {
        nlohmann::json sf_arr = nlohmann::json::array();
        for (const auto& sf : strip.stop_frames) {
            sf_arr.push_back({
                {"id", sf.id},
                {"anchor_src_ms", sf.anchor_src_ms},
                {"hold_duration_ms", sf.hold_duration_ms}
            });
        }
        j["stop_frames"] = std::move(sf_arr);
    }

    if (!strip.speed_ramps.empty()) {
        nlohmann::json sr_arr = nlohmann::json::array();
        for (const auto& sr : strip.speed_ramps) {
            sr_arr.push_back(sr.toJson());
        }
        j["speed_ramps"] = std::move(sr_arr);
    }

    if (!strip.camera_keyframes.empty()) {
        nlohmann::json ck_arr = nlohmann::json::array();
        for (const auto& ck : strip.camera_keyframes) {
            ck_arr.push_back(ck.toJson());
        }
        j["camera_keyframes"] = std::move(ck_arr);
    }

    if (strip.type == StripType::ColorMatte) {
        j["color_matte"] = {
            {"color_hex", strip.color_matte.color_hex},
            {"opacity", strip.color_matte.opacity}
        };
    } else if (strip.type == StripType::Text) {
        j["text_overlay"] = {
            {"text", strip.text_overlay.text},
            {"font_family", strip.text_overlay.font_family},
            {"font_size_px", strip.text_overlay.font_size_px},
            {"bold", strip.text_overlay.bold},
            {"color_hex", strip.text_overlay.color_hex},
            {"drop_shadow", strip.text_overlay.drop_shadow},
            {"shadow_color_hex", strip.text_overlay.shadow_color_hex},
            {"position_norm", {strip.text_overlay.position_norm.x, strip.text_overlay.position_norm.y}},
            {"horizontal_align", strip.text_overlay.horizontal_align}
        };
    } else if (strip.type == StripType::Image) {
        j["image_overlay"] = {
            {"relative_path", strip.image_overlay.relative_path},
            {"width_px", strip.image_overlay.width_px},
            {"height_px", strip.image_overlay.height_px},
            {"channels", strip.image_overlay.channels},
            {"position_norm", {strip.image_overlay.position_norm.x, strip.image_overlay.position_norm.y}},
            {"scale_norm", {strip.image_overlay.scale_norm.x, strip.image_overlay.scale_norm.y}},
            {"opacity", strip.image_overlay.opacity}
        };
    } else if (strip.type == StripType::Audio || strip.type == StripType::VoiceOver) {
        j["audio_clip"] = {
            {"relative_path", strip.audio_clip.relative_path},
            {"gain", strip.audio_clip.gain},
            {"muted", strip.audio_clip.muted},
            {"fade_in_ms", strip.audio_clip.fade_in_ms},
            {"fade_out_ms", strip.audio_clip.fade_out_ms}
        };
    }

    if (!strip.payload_json.empty() && strip.payload_json != "{}") {
        j["payload_json"] = strip.payload_json;
    }
    if (strip.transition_in.type != TransitionType::None) {
        j["transition_in"] = strip.transition_in.toJson();
    }
    if (strip.transition_out.type != TransitionType::None) {
        j["transition_out"] = strip.transition_out.toJson();
    }

    // Phase E3: Per-clip audio mastering & flat EffectStack (backward-compatible).
    if (std::abs(strip.gain_db) > 1e-4f) {
        j["gain_db"] = std::clamp(strip.gain_db, -24.0f, 12.0f);
    }
    if (strip.fade_in_ticks > 0) {
        j["fade_in_ticks"] = strip.fade_in_ticks;
    }
    if (strip.fade_out_ticks > 0) {
        j["fade_out_ticks"] = strip.fade_out_ticks;
    }
    if (!strip.fade_curve.empty() && strip.fade_curve != "equal_power") {
        j["fade_curve"] = strip.fade_curve;
    }
    if (!strip.effect_stack.empty()) {
        j["effect_stack"] = strip.effect_stack.toJson();
    }

    return j.dump();
}

TimelineStrip SequenceModel::deserializeStripRow(const TimelineStripRow& row) {
    TimelineStrip strip;
    strip.id = row.id;
    strip.sequence_id = row.sequence_id;
    strip.type = stripTypeFromString(row.strip_type);
    strip.track_index = row.track_index;
    strip.sort_order = row.sort_order;
    strip.timeline_start_ms = row.timeline_start_ms;
    strip.timeline_duration_ms = row.timeline_duration_ms;
    strip.media_id = row.media_id;
    strip.source_in_ms = row.source_in_ms;
    strip.source_out_ms = row.source_out_ms;
    strip.playback_rate = row.playback_rate > 0.0 ? row.playback_rate : 1.0;
    strip.board2d_id = row.board2d_id;
    strip.tagged_clip_id = row.tagged_clip_id;
    strip.transition_in_ms = row.transition_in_ms;
    strip.transition_out_ms = row.transition_out_ms;

    if (!row.metadata_json.empty()) {
        const auto parsed = nlohmann::json::parse(row.metadata_json, nullptr, false);
        if (parsed.is_object()) {
            if (parsed.contains("nle_strip_type") && parsed["nle_strip_type"].is_string()) {
                strip.type = stripTypeFromString(parsed["nle_strip_type"].get<std::string>());
            }
            strip.media_duration_ms = parsed.value("media_duration_ms", static_cast<TimecodeMs>(0));
            strip.display_label = parsed.value("display_label", std::string{});
            strip.tag_color_hex = parsed.value("tag_color_hex", std::string{});
            strip.drawing_scene_id = parsed.value("drawing_scene_id", std::string{});
            strip.parent_strip_id = parsed.value("parent_strip_id", std::string{});
            strip.anchor_src_ms = parsed.value("anchor_src_ms", static_cast<TimecodeMs>(0));
            strip.payload_json = parsed.value("payload_json", std::string{"{}"});

            if (parsed.contains("stop_frames") && parsed["stop_frames"].is_array()) {
                for (const auto& item : parsed["stop_frames"]) {
                    if (!item.is_object()) {
                        continue;
                    }
                    StopFrameSegment sf;
                    sf.id = item.value("id", std::string{});
                    sf.anchor_src_ms = item.value("anchor_src_ms", static_cast<TimecodeMs>(0));
                    sf.hold_duration_ms = item.value("hold_duration_ms", static_cast<TimecodeMs>(500));
                    strip.stop_frames.push_back(std::move(sf));
                }
            }

            if (parsed.contains("speed_ramps") && parsed["speed_ramps"].is_array()) {
                for (const auto& item : parsed["speed_ramps"]) {
                    if (item.is_object()) {
                        strip.speed_ramps.push_back(SpeedRampSegment::fromJson(item));
                    }
                }
            }

            if (parsed.contains("camera_keyframes") && parsed["camera_keyframes"].is_array()) {
                for (const auto& item : parsed["camera_keyframes"]) {
                    if (item.is_object()) {
                        strip.camera_keyframes.push_back(CameraKeyframe::fromJson(item));
                    }
                }
            }

            if (parsed.contains("color_matte") && parsed["color_matte"].is_object()) {
                const auto& cm = parsed["color_matte"];
                strip.color_matte.color_hex = cm.value("color_hex", std::string{"#331D8A"});
                strip.color_matte.opacity = cm.value("opacity", 1.0f);
            }

            if (parsed.contains("text_overlay") && parsed["text_overlay"].is_object()) {
                const auto& tx = parsed["text_overlay"];
                strip.text_overlay.text = tx.value("text", std::string{});
                strip.text_overlay.font_family = tx.value("font_family", std::string{"Segoe UI"});
                strip.text_overlay.font_size_px = tx.value("font_size_px", 56.0f);
                strip.text_overlay.bold = tx.value("bold", true);
                strip.text_overlay.color_hex = tx.value("color_hex", std::string{"#FFFFFF"});
                strip.text_overlay.drop_shadow = tx.value("drop_shadow", true);
                strip.text_overlay.shadow_color_hex = tx.value("shadow_color_hex", std::string{"#0F1012"});
                strip.text_overlay.horizontal_align = tx.value("horizontal_align", std::string{"center"});
                if (tx.contains("position_norm") && tx["position_norm"].is_array() &&
                    tx["position_norm"].size() == 2) {
                    strip.text_overlay.position_norm.x = tx["position_norm"][0].get<float>();
                    strip.text_overlay.position_norm.y = tx["position_norm"][1].get<float>();
                }
            }

            if (parsed.contains("image_overlay") && parsed["image_overlay"].is_object()) {
                const auto& im = parsed["image_overlay"];
                strip.image_overlay.relative_path = im.value("relative_path", std::string{});
                strip.image_overlay.width_px = im.value("width_px", 0);
                strip.image_overlay.height_px = im.value("height_px", 0);
                strip.image_overlay.channels = im.value("channels", 4);
                strip.image_overlay.opacity = im.value("opacity", 1.0f);
                if (im.contains("position_norm") && im["position_norm"].is_array() &&
                    im["position_norm"].size() == 2) {
                    strip.image_overlay.position_norm.x = im["position_norm"][0].get<float>();
                    strip.image_overlay.position_norm.y = im["position_norm"][1].get<float>();
                }
                if (im.contains("scale_norm") && im["scale_norm"].is_array() &&
                    im["scale_norm"].size() == 2) {
                    strip.image_overlay.scale_norm.x = im["scale_norm"][0].get<float>();
                    strip.image_overlay.scale_norm.y = im["scale_norm"][1].get<float>();
                }
            }

            if (parsed.contains("audio_clip") && parsed["audio_clip"].is_object()) {
                const auto& au = parsed["audio_clip"];
                strip.audio_clip.relative_path = au.value("relative_path", std::string{});
                strip.audio_clip.gain = au.value("gain", 1.0f);
                strip.audio_clip.muted = au.value("muted", false);
                strip.audio_clip.fade_in_ms = au.value("fade_in_ms", static_cast<TimecodeMs>(0));
                strip.audio_clip.fade_out_ms = au.value("fade_out_ms", static_cast<TimecodeMs>(0));
            }
            if (parsed.contains("transition_in") && parsed["transition_in"].is_object()) {
                strip.transition_in = TransitionSpec::fromJson(parsed["transition_in"]);
            }
            if (parsed.contains("transition_out") && parsed["transition_out"].is_object()) {
                strip.transition_out = TransitionSpec::fromJson(parsed["transition_out"]);
            }
            strip.gain_db = std::clamp(parsed.value("gain_db", 0.0f), -24.0f, 12.0f);
            strip.fade_in_ticks = std::max<Ticks90k>(
                0,
                parsed.value("fade_in_ticks", msToTicks90k(strip.audio_clip.fade_in_ms))
            );
            strip.fade_out_ticks = std::max<Ticks90k>(
                0,
                parsed.value("fade_out_ticks", msToTicks90k(strip.audio_clip.fade_out_ms))
            );
            strip.fade_curve = parsed.value("fade_curve", std::string{"equal_power"});
            if (strip.fade_curve != "equal_power" &&
                strip.fade_curve != "linear" &&
                strip.fade_curve != "s_curve") {
                strip.fade_curve = "equal_power";
            }
            if (parsed.contains("effect_stack") && parsed["effect_stack"].is_array()) {
                strip.effect_stack = effects::EffectStack::fromJson(parsed["effect_stack"]);
            }
            strip.group_id = parsed.value("group_id", std::string{});
            if (parsed.contains("start_ticks") && parsed.contains("duration_ticks")) {
                strip.start_ticks = parsed.value("start_ticks", msToTicks90k(strip.timeline_start_ms));
                strip.duration_ticks = parsed.value("duration_ticks", msToTicks90k(strip.timeline_duration_ms));
                strip.source_in_ticks = parsed.value("source_in_ticks", msToTicks90k(strip.source_in_ms));
                strip.source_out_ticks = parsed.value("source_out_ticks", msToTicks90k(strip.source_out_ms));
                strip.media_duration_ticks = parsed.value("media_duration_ticks", msToTicks90k(strip.media_duration_ms));
                strip.syncMsFromTicks();
            } else {
                strip.syncTicksFromMs();
            }
        } else {
            strip.syncTicksFromMs();
        }
    } else {
        strip.syncTicksFromMs();
    }

    return strip;
}

const LowerThirdSpec* SequenceModel::activeLowerThirdAt(TimecodeMs timeline_ms) const noexcept {
    for (const auto& lt : lower_thirds_) {
        if (lt.isActiveAt(timeline_ms)) {
            return &lt;
        }
    }
    return nullptr;
}

RectF SequenceModel::evaluateCameraTransform(TimecodeMs timeline_ms) const noexcept {
    // Prefer sequence-level camera keyframes; fall back to active video strip camera keyframes.
    if (!camera_keyframes_.empty()) {
        return timeline::evaluateCameraTransform(camera_keyframes_, timeline_ms);
    }
    for (const auto& strip : strips_) {
        if ((strip.type == StripType::Video || strip.type == StripType::Board2d) &&
            strip.containsTimelineMs(timeline_ms) &&
            !strip.camera_keyframes.empty()) {
            return timeline::evaluateCameraTransform(strip.camera_keyframes, timeline_ms);
        }
    }
    return RectF{0.0f, 0.0f, 1.0f, 1.0f};
}

nlohmann::json SequenceModel::broadcastVisualsToJson() const {
    nlohmann::json lts = nlohmann::json::array();
    for (const auto& lt : lower_thirds_) {
        lts.push_back(lt.toJson());
    }
    nlohmann::json cks = nlohmann::json::array();
    for (const auto& ck : camera_keyframes_) {
        cks.push_back(ck.toJson());
    }
    return nlohmann::json{
        {"lower_thirds", std::move(lts)},
        {"watermark", watermark_.toJson()},
        {"camera_keyframes", std::move(cks)},
        {"audio_ducking", audio_ducking_.toJson()}
    };
}

void SequenceModel::loadBroadcastVisualsFromJson(const nlohmann::json& j) {
    lower_thirds_.clear();
    watermark_ = ProjectWatermark{};
    camera_keyframes_.clear();
    audio_ducking_ = AudioDuckingConfig{};
    if (!j.is_object()) {
        return;
    }
    if (j.contains("lower_thirds") && j["lower_thirds"].is_array()) {
        for (const auto& item : j["lower_thirds"]) {
            if (item.is_object()) {
                lower_thirds_.push_back(LowerThirdSpec::fromJson(item));
            }
        }
    }
    if (j.contains("watermark") && j["watermark"].is_object()) {
        watermark_ = ProjectWatermark::fromJson(j["watermark"]);
    }
    if (j.contains("camera_keyframes") && j["camera_keyframes"].is_array()) {
        for (const auto& item : j["camera_keyframes"]) {
            if (item.is_object()) {
                camera_keyframes_.push_back(CameraKeyframe::fromJson(item));
            }
        }
    }
    if (j.contains("audio_ducking") && j["audio_ducking"].is_object()) {
        audio_ducking_ = AudioDuckingConfig::fromJson(j["audio_ducking"]);
    }
}

const TrackState& SequenceModel::trackState(int track_index) const noexcept {
    static const TrackState kDefaultState{};
    if (track_index < 0 || track_index >= kTrackCount) {
        return kDefaultState;
    }
    return track_states_[static_cast<size_t>(track_index)];
}

TrackState& SequenceModel::mutableTrackState(int track_index) noexcept {
    const int safe = std::clamp(track_index, 0, kTrackCount - 1);
    return track_states_[static_cast<size_t>(safe)];
}

bool SequenceModel::isTrackLocked(int track_index) const noexcept {
    if (track_index < 0 || track_index >= kTrackCount) {
        return false;
    }
    return track_states_[static_cast<size_t>(track_index)].locked;
}

bool SequenceModel::anyTrackSoloed() const noexcept {
    for (const auto& ts : track_states_) {
        if (ts.soloed) {
            return true;
        }
    }
    return false;
}

bool SequenceModel::isTrackAudible(int track_index) const noexcept {
    if (track_index < 0 || track_index >= kTrackCount) {
        return false;
    }
    const TrackState& ts = track_states_[static_cast<size_t>(track_index)];
    return anyTrackSoloed() ? ts.soloed : !ts.muted;
}

const ClipGroup* SequenceModel::findGroupById(const std::string& group_id) const noexcept {
    if (group_id.empty()) return nullptr;
    for (const auto& g : clip_groups_) {
        if (g.group_id == group_id) {
            return &g;
        }
    }
    return nullptr;
}

ClipGroup* SequenceModel::findGroupById(const std::string& group_id) noexcept {
    if (group_id.empty()) return nullptr;
    for (auto& g : clip_groups_) {
        if (g.group_id == group_id) {
            return &g;
        }
    }
    return nullptr;
}

const ClipGroup* SequenceModel::findGroupForStrip(const std::string& strip_id) const noexcept {
    if (strip_id.empty()) return nullptr;
    for (const auto& g : clip_groups_) {
        if (std::find(g.strip_ids.begin(), g.strip_ids.end(), strip_id) != g.strip_ids.end()) {
            return &g;
        }
    }
    return nullptr;
}

void SequenceModel::setMarkInOutTicks(Ticks90k mark_in, Ticks90k mark_out) noexcept {
    mark_in_ticks_ = (mark_in >= 0) ? mark_in : -1;
    mark_out_ticks_ = (mark_out >= 0) ? mark_out : -1;
    if (mark_in_ticks_ >= 0 && mark_out_ticks_ >= 0 && mark_out_ticks_ < mark_in_ticks_) {
        std::swap(mark_in_ticks_, mark_out_ticks_);
    }
    ++mutation_revision_;
}

nlohmann::json SequenceModel::timelineE2StateToJson() const {
    nlohmann::json ts_arr = nlohmann::json::array();
    for (const auto& ts : track_states_) {
        ts_arr.push_back(ts.toJson());
    }
    nlohmann::json grp_arr = nlohmann::json::array();
    for (const auto& g : clip_groups_) {
        grp_arr.push_back(g.toJson());
    }
    nlohmann::json ov_arr = nlohmann::json::array();
    for (const auto& ov : overlaps_) {
        ov_arr.push_back(ov.toJson());
    }
    nlohmann::json mk_arr = nlohmann::json::array();
    for (const auto& m : markers_) {
        mk_arr.push_back(m.toJson());
    }
    return nlohmann::json{
        {"track_states", std::move(ts_arr)},
        {"clip_groups", std::move(grp_arr)},
        {"overlaps", std::move(ov_arr)},
        {"mark_in_ticks", mark_in_ticks_},
        {"mark_out_ticks", mark_out_ticks_},
        {"markers", std::move(mk_arr)}
    };
}

void SequenceModel::loadTimelineE2StateFromJson(const nlohmann::json& j) {
    track_states_ = {};
    clip_groups_.clear();
    overlaps_.clear();
    mark_in_ticks_ = -1;
    mark_out_ticks_ = -1;
    markers_.clear();
    if (!j.is_object()) {
        return;
    }
    if (j.contains("track_states") && j["track_states"].is_array()) {
        const size_t n = std::min<size_t>(j["track_states"].size(), static_cast<size_t>(kTrackCount));
        for (size_t i = 0; i < n; ++i) {
            track_states_[i] = TrackState::fromJson(j["track_states"][i]);
        }
    }
    if (j.contains("clip_groups") && j["clip_groups"].is_array()) {
        for (const auto& item : j["clip_groups"]) {
            if (item.is_object()) {
                clip_groups_.push_back(ClipGroup::fromJson(item));
            }
        }
    }
    if (j.contains("overlaps") && j["overlaps"].is_array()) {
        for (const auto& item : j["overlaps"]) {
            if (item.is_object()) {
                overlaps_.push_back(OverlapTransition::fromJson(item));
            }
        }
    }
    mark_in_ticks_ = j.value("mark_in_ticks", Ticks90k{-1});
    mark_out_ticks_ = j.value("mark_out_ticks", Ticks90k{-1});
    if (j.contains("markers") && j["markers"].is_array()) {
        for (const auto& item : j["markers"]) {
            if (item.is_object()) {
                markers_.push_back(TimelineMarker::fromJson(item));
            }
        }
    }
    invalidateSpatialIndex();
}

Result<void> SequenceModel::saveToDatabase(ProjectDatabase& db) const {
    if (!db.isOpen()) {
        return Result<void>::failure(ErrorCode::InvalidArgument, "ProjectDatabase is not open");
    }
    if (metadata_.id.empty()) {
        return Result<void>::failure(ErrorCode::InvalidArgument, "Sequence id is empty");
    }

    SqliteTransaction tx(db.connection());
    const auto begin_res = tx.beginImmediate();
    if (!begin_res) {
        return begin_res;
    }

    SequenceRow seq = metadata_;
    const std::string now = ProjectDatabase::utcNowIso8601();
    if (seq.created_at_utc.empty()) {
        seq.created_at_utc = now;
    }
    seq.updated_at_utc = now;

    const auto seq_res = db.upsertSequence(seq);
    if (!seq_res) {
        return seq_res;
    }

    // Remove only stale strip rows so existing foreign-key references remain intact.
    const auto existing_res = db.queryTimelineStrips(seq.id);
    if (!existing_res) {
        return Result<void>::failure(existing_res.error().code, existing_res.error().message);
    }

    std::unordered_set<std::string> live_ids;
    live_ids.reserve(strips_.size());
    for (const auto& strip : strips_) {
        live_ids.insert(strip.id);
    }

    for (const auto& old_row : existing_res.value()) {
        if (live_ids.find(old_row.id) == live_ids.end()) {
            const auto del_res = db.deleteTimelineStrip(old_row.id);
            if (!del_res) {
                return del_res;
            }
        }
    }

    for (const auto& strip : strips_) {
        TimelineStripRow row;
        row.id = strip.id;
        row.sequence_id = seq.id;
        row.strip_type = toDbStripType(strip.type);
        row.track_index = strip.track_index;
        row.sort_order = strip.sort_order;
        row.timeline_start_ms = strip.timeline_start_ms;
        row.timeline_duration_ms = strip.timeline_duration_ms;
        row.media_id = strip.media_id;
        row.source_in_ms = strip.source_in_ms;
        row.source_out_ms = strip.source_out_ms;
        row.playback_rate = strip.playback_rate > 0.0 ? strip.playback_rate : 1.0;
        row.board2d_id = strip.board2d_id;
        row.tagged_clip_id = strip.tagged_clip_id;
        row.transition_in_ms = (strip.transition_in.type != TransitionType::None)
            ? strip.transition_in.clampedDurationMs(strip.timeline_duration_ms)
            : strip.transition_in_ms;
        row.transition_out_ms = (strip.transition_out.type != TransitionType::None)
            ? strip.transition_out.clampedDurationMs(strip.timeline_duration_ms)
            : strip.transition_out_ms;
        row.metadata_json = serializeStripMetadata(strip);

        const auto upsert_res = db.upsertTimelineStrip(row);
        if (!upsert_res) {
            return upsert_res;
        }
    }

    const auto bv_res = db.updateProjectMeta(
        "sequence_broadcast_visuals_" + seq.id,
        broadcastVisualsToJson().dump()
    );
    if (!bv_res) {
        return bv_res;
    }

    const auto e2_res = db.updateProjectMeta(
        "sequence_e2_state_" + seq.id,
        timelineE2StateToJson().dump()
    );
    if (!e2_res) {
        return e2_res;
    }

    return tx.commit();
}

Result<void> SequenceModel::loadFromDatabase(ProjectDatabase& db, const std::string& sequence_id) {
    if (!db.isOpen()) {
        return Result<void>::failure(ErrorCode::InvalidArgument, "ProjectDatabase is not open");
    }
    if (sequence_id.empty()) {
        return Result<void>::failure(ErrorCode::InvalidArgument, "Sequence id is empty");
    }

    const auto seqs_res = db.listSequences();
    if (!seqs_res) {
        return Result<void>::failure(seqs_res.error().code, seqs_res.error().message);
    }

    const auto seq_it = std::find_if(
        seqs_res.value().begin(),
        seqs_res.value().end(),
        [&sequence_id](const SequenceRow& s) { return s.id == sequence_id; }
    );
    if (seq_it == seqs_res.value().end()) {
        return Result<void>::failure(ErrorCode::NotFound, "Sequence not found: " + sequence_id);
    }

    const auto rows_res = db.queryTimelineStrips(sequence_id);
    if (!rows_res) {
        return Result<void>::failure(rows_res.error().code, rows_res.error().message);
    }

    metadata_ = *seq_it;
    strips_.clear();
    strips_.reserve(rows_res.value().size());

    for (const auto& row : rows_res.value()) {
        strips_.push_back(deserializeStripRow(row));
    }

    lower_thirds_.clear();
    watermark_ = ProjectWatermark{};
    track_states_ = {};
    clip_groups_.clear();
    overlaps_.clear();
    mark_in_ticks_ = -1;
    mark_out_ticks_ = -1;
    markers_.clear();
    const auto meta_res = db.loadProjectMeta();
    if (meta_res.ok()) {
        const auto& meta = meta_res.value();
        const auto bv_it = meta.find("sequence_broadcast_visuals_" + sequence_id);
        if (bv_it != meta.end() && !bv_it->second.empty()) {
            const auto parsed = nlohmann::json::parse(bv_it->second, nullptr, false);
            if (parsed.is_object()) {
                loadBroadcastVisualsFromJson(parsed);
            }
        }
        const auto e2_it = meta.find("sequence_e2_state_" + sequence_id);
        if (e2_it != meta.end() && !e2_it->second.empty()) {
            const auto parsed = nlohmann::json::parse(e2_it->second, nullptr, false);
            if (parsed.is_object()) {
                loadTimelineE2StateFromJson(parsed);
            }
        }
    }

    return Result<void>::success();
}

} // namespace replaylark::timeline
