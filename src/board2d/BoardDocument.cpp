#include "board2d/BoardDocument.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <memory>
#include <set>
#include <utility>

namespace replaylark::board2d {

namespace {

std::string toLowerCopy(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

Vec2 clampToPitch(Vec2 p, float len_m, float wid_m, float margin_m = 1.0f) noexcept {
    const float mx = std::min(margin_m, len_m * 0.2f);
    const float my = std::min(margin_m, wid_m * 0.2f);
    return Vec2{
        std::clamp(p.x, mx, std::max(mx, len_m - mx)),
        std::clamp(p.y, my, std::max(my, wid_m - my))
    };
}

struct FormationSlot {
    const char* num;
    const char* label;
    float x_norm; // [0..1] along team attacking direction (0 = own goal line, 1 = opp goal line)
    float y_norm; // [0..1] across pitch width (0 = top touchline, 1 = bottom touchline)
};

std::vector<FormationSlot> formationSlotsForPreset(const std::string& preset_id) {
    const std::string p = toLowerCopy(preset_id);
    if (p == "1-2-1" || p == "1-2-1 futsal" || p == "1-2-1_futsal" || p == "futsal") {
        return {
            {"1",  "GK",  0.07f, 0.50f},
            {"4",  "FIX", 0.24f, 0.50f},
            {"7",  "ALA", 0.36f, 0.20f},
            {"11", "ALA", 0.36f, 0.80f},
            {"9",  "PIV", 0.46f, 0.50f}
        };
    }
    if (p == "4-2-3-1") {
        return {
            {"1",  "GK",  0.06f, 0.50f},
            {"2",  "RB",  0.19f, 0.84f},
            {"4",  "CB",  0.17f, 0.62f},
            {"5",  "CB",  0.17f, 0.38f},
            {"3",  "LB",  0.19f, 0.16f},
            {"6",  "DM",  0.29f, 0.60f},
            {"8",  "DM",  0.29f, 0.40f},
            {"7",  "RW",  0.39f, 0.82f},
            {"10", "AM",  0.39f, 0.50f},
            {"11", "LW",  0.39f, 0.18f},
            {"9",  "ST",  0.47f, 0.50f}
        };
    }
    if (p == "3-5-2") {
        return {
            {"1",  "GK",  0.06f, 0.50f},
            {"4",  "CB",  0.17f, 0.72f},
            {"5",  "CB",  0.16f, 0.50f},
            {"3",  "CB",  0.17f, 0.28f},
            {"2",  "RWB", 0.31f, 0.88f},
            {"6",  "CM",  0.28f, 0.50f},
            {"8",  "CM",  0.33f, 0.66f},
            {"10", "CM",  0.33f, 0.34f},
            {"11", "LWB", 0.31f, 0.12f},
            {"9",  "ST",  0.46f, 0.60f},
            {"7",  "ST",  0.46f, 0.40f}
        };
    }
    if (p == "4-4-2") {
        return {
            {"1",  "GK",  0.06f, 0.50f},
            {"2",  "RB",  0.18f, 0.84f},
            {"4",  "CB",  0.17f, 0.62f},
            {"5",  "CB",  0.17f, 0.38f},
            {"3",  "LB",  0.18f, 0.16f},
            {"7",  "RM",  0.33f, 0.84f},
            {"6",  "CM",  0.32f, 0.60f},
            {"8",  "CM",  0.32f, 0.40f},
            {"11", "LM",  0.33f, 0.16f},
            {"9",  "ST",  0.46f, 0.60f},
            {"10", "ST",  0.46f, 0.40f}
        };
    }
    // Default: 4-3-3
    return {
        {"1",  "GK",  0.06f, 0.50f},
        {"2",  "RB",  0.19f, 0.84f},
        {"4",  "CB",  0.17f, 0.62f},
        {"5",  "CB",  0.17f, 0.38f},
        {"3",  "LB",  0.19f, 0.16f},
        {"6",  "DM",  0.29f, 0.50f},
        {"8",  "CM",  0.34f, 0.68f},
        {"10", "CM",  0.34f, 0.32f},
        {"7",  "RW",  0.44f, 0.82f},
        {"9",  "ST",  0.47f, 0.50f},
        {"11", "LW",  0.44f, 0.18f}
    };
}

class BoardDocumentSnapshotCommand final : public ICommand {
public:
    BoardDocumentSnapshotCommand(
        BoardDocument& target_doc,
        ProjectDatabase* db,
        std::string label,
        BoardDocument before_state,
        BoardDocument after_state
    )
        : target_doc_(target_doc),
          db_(db),
          label_(std::move(label)),
          before_(std::move(before_state)),
          after_(std::move(after_state)) {}

    void execute() override {
        target_doc_ = after_;
        if (db_ != nullptr && db_->isOpen()) {
            (void)target_doc_.saveToDatabase(*db_);
        }
    }

    void undo() override {
        target_doc_ = before_;
        if (db_ != nullptr && db_->isOpen()) {
            (void)target_doc_.saveToDatabase(*db_);
        }
    }

    std::string label() const override { return label_; }

private:
    BoardDocument& target_doc_;
    ProjectDatabase* db_ = nullptr;
    std::string label_;
    BoardDocument before_;
    BoardDocument after_;
};

class BoardDocumentByIdSnapshotCommand final : public ICommand {
public:
    BoardDocumentByIdSnapshotCommand(
        std::vector<BoardDocument>& documents,
        std::string doc_id,
        ProjectDatabase* db,
        std::string label,
        BoardDocument before_state,
        BoardDocument after_state
    )
        : documents_(documents),
          doc_id_(std::move(doc_id)),
          db_(db),
          label_(std::move(label)),
          before_(std::move(before_state)),
          after_(std::move(after_state)) {}

    void execute() override {
        applyState(after_);
    }

    void undo() override {
        applyState(before_);
    }

    std::string label() const override { return label_; }

private:
    void applyState(const BoardDocument& state) {
        for (auto& d : documents_) {
            if (d.id == doc_id_) {
                d = state;
                d.ensureAtLeastOneKeyframe();
                if (db_ != nullptr && db_->isOpen()) {
                    (void)d.saveToDatabase(*db_);
                }
                return;
            }
        }
    }

    std::vector<BoardDocument>& documents_;
    std::string doc_id_;
    ProjectDatabase* db_ = nullptr;
    std::string label_;
    BoardDocument before_;
    BoardDocument after_;
};

} // namespace

const char* pitchModeToString(PitchMode mode) noexcept {
    switch (mode) {
        case PitchMode::Full11v11:  return "full_11v11";
        case PitchMode::HalfPitch:  return "half_pitch";
        case PitchMode::Futsal:     return "futsal";
        case PitchMode::MiniSoccer: return "mini_soccer";
    }
    return "full_11v11";
}

PitchMode pitchModeFromString(const std::string& text) noexcept {
    const std::string t = toLowerCopy(text);
    if (t == "half_pitch" || t == "half") {
        return PitchMode::HalfPitch;
    }
    if (t == "futsal" || t == "futsal_40x20") {
        return PitchMode::Futsal;
    }
    if (t == "mini_soccer" || t == "mini" || t == "mini_60x40") {
        return PitchMode::MiniSoccer;
    }
    return PitchMode::Full11v11;
}

std::string pitchModeToBlueprintId(PitchMode mode) {
    switch (mode) {
        case PitchMode::Full11v11:  return "fifa_105x68";
        case PitchMode::HalfPitch:  return "half_pitch";
        case PitchMode::Futsal:     return "futsal_40x20";
        case PitchMode::MiniSoccer: return "mini_soccer";
    }
    return "fifa_105x68";
}

void pitchModeDimensionsMeters(PitchMode mode, float& out_length_m, float& out_width_m) noexcept {
    switch (mode) {
        case PitchMode::Full11v11:
            out_length_m = 105.0f;
            out_width_m = 68.0f;
            return;
        case PitchMode::HalfPitch:
            out_length_m = 52.5f;
            out_width_m = 68.0f;
            return;
        case PitchMode::Futsal:
            out_length_m = 40.0f;
            out_width_m = 20.0f;
            return;
        case PitchMode::MiniSoccer:
            out_length_m = 60.0f;
            out_width_m = 40.0f;
            return;
    }
    out_length_m = 105.0f;
    out_width_m = 68.0f;
}

const char* pitchOrientationToString(PitchOrientation orientation) noexcept {
    return orientation == PitchOrientation::Vertical ? "vertical" : "horizontal";
}

PitchOrientation pitchOrientationFromString(const std::string& text) noexcept {
    return toLowerCopy(text) == "vertical" ? PitchOrientation::Vertical : PitchOrientation::Horizontal;
}

const char* teamSideToString(TeamSide side) noexcept {
    return side == TeamSide::Away ? "away" : "home";
}

TeamSide teamSideFromString(const std::string& text) noexcept {
    return toLowerCopy(text) == "away" ? TeamSide::Away : TeamSide::Home;
}

const char* annotationTypeToString(BoardAnnotationType type) noexcept {
    switch (type) {
        case BoardAnnotationType::ArrowPath:     return "arrow_path";
        case BoardAnnotationType::ZonePolygon:   return "zone_polygon";
        case BoardAnnotationType::ConnectedLine: return "connected_line";
        case BoardAnnotationType::TextCallout:   return "text_callout";
    }
    return "arrow_path";
}

BoardAnnotationType annotationTypeFromString(const std::string& text) noexcept {
    const std::string t = toLowerCopy(text);
    if (t == "zone_polygon")   return BoardAnnotationType::ZonePolygon;
    if (t == "connected_line") return BoardAnnotationType::ConnectedLine;
    if (t == "text_callout")   return BoardAnnotationType::TextCallout;
    return BoardAnnotationType::ArrowPath;
}

BoardDocument::BoardDocument() {
    ensureAtLeastOneKeyframe();
}

BoardDocument BoardDocument::createDefault(const std::string& doc_id, const std::string& doc_name) {
    BoardDocument doc;
    doc.id = doc_id.empty() ? "board2d_1" : doc_id;
    doc.name = doc_name.empty() ? "Tactical Play 1" : doc_name;
    doc.pitch_mode = PitchMode::Full11v11;
    doc.orientation = PitchOrientation::Horizontal;
    doc.fps = 30;
    doc.keyframes.clear();
    doc.ensureAtLeastOneKeyframe();
    doc.applyFormationPreset(TeamSide::Home, "4-3-3", 0);
    doc.applyFormationPreset(TeamSide::Away, "4-4-2", 0);
    doc.keyframes[0].ball.x_m = doc.pitchLengthMeters() * 0.5f;
    doc.keyframes[0].ball.y_m = doc.pitchWidthMeters() * 0.5f;
    return doc;
}

float BoardDocument::pitchLengthMeters() const noexcept {
    float len = 105.0f;
    float wid = 68.0f;
    pitchModeDimensionsMeters(pitch_mode, len, wid);
    return len;
}

float BoardDocument::pitchWidthMeters() const noexcept {
    float len = 105.0f;
    float wid = 68.0f;
    pitchModeDimensionsMeters(pitch_mode, len, wid);
    return wid;
}

std::string BoardDocument::blueprintId() const {
    return pitchModeToBlueprintId(pitch_mode);
}

TimecodeMs BoardDocument::totalDurationMs() const noexcept {
    if (keyframes.empty()) {
        return kDefaultStepDurationMs;
    }
    TimecodeMs sum = 0;
    for (const auto& kf : keyframes) {
        sum += std::clamp(kf.duration_ms, kMinStepDurationMs, kMaxStepDurationMs);
    }
    return std::max<TimecodeMs>(kMinStepDurationMs, sum);
}

TimecodeMs BoardDocument::keyframeStartMs(size_t index) const noexcept {
    TimecodeMs acc = 0;
    const size_t limit = std::min(index, keyframes.size());
    for (size_t i = 0; i < limit; ++i) {
        acc += std::clamp(keyframes[i].duration_ms, kMinStepDurationMs, kMaxStepDurationMs);
    }
    return acc;
}

void BoardDocument::ensureAtLeastOneKeyframe() {
    if (keyframes.empty()) {
        BoardKeyframe kf;
        kf.duration_ms = kDefaultStepDurationMs;
        kf.ball.x_m = pitchLengthMeters() * 0.5f;
        kf.ball.y_m = pitchWidthMeters() * 0.5f;
        keyframes.push_back(std::move(kf));
    }
}

void BoardDocument::setPitchMode(PitchMode new_mode, bool clamp_positions) {
    const float old_len = pitchLengthMeters();
    const float old_wid = pitchWidthMeters();
    pitch_mode = new_mode;
    const float new_len = pitchLengthMeters();
    const float new_wid = pitchWidthMeters();

    if (!clamp_positions || old_len <= 0.0f || old_wid <= 0.0f) {
        return;
    }

    const float sx = new_len / old_len;
    const float sy = new_wid / old_wid;

    for (auto& kf : keyframes) {
        const Vec2 nb = clampToPitch(Vec2{kf.ball.x_m * sx, kf.ball.y_m * sy}, new_len, new_wid);
        kf.ball.x_m = nb.x;
        kf.ball.y_m = nb.y;
        if (kf.ball.curve_ctrl.has_value()) {
            kf.ball.curve_ctrl = clampToPitch(
                Vec2{kf.ball.curve_ctrl->x * sx, kf.ball.curve_ctrl->y * sy},
                new_len,
                new_wid
            );
        }
        for (auto& pl : kf.players) {
            const Vec2 np = clampToPitch(Vec2{pl.x_m * sx, pl.y_m * sy}, new_len, new_wid);
            pl.x_m = np.x;
            pl.y_m = np.y;
            if (pl.curve_ctrl.has_value()) {
                pl.curve_ctrl = clampToPitch(
                    Vec2{pl.curve_ctrl->x * sx, pl.curve_ctrl->y * sy},
                    new_len,
                    new_wid
                );
            }
        }
        for (auto& ann : kf.annotations) {
            for (auto& pt : ann.points_m) {
                pt = clampToPitch(Vec2{pt.x * sx, pt.y * sy}, new_len, new_wid, 0.5f);
            }
            if (ann.curve_ctrl.has_value()) {
                ann.curve_ctrl = clampToPitch(
                    Vec2{ann.curve_ctrl->x * sx, ann.curve_ctrl->y * sy},
                    new_len,
                    new_wid,
                    0.5f
                );
            }
        }
    }
}

void BoardDocument::applyFormationPreset(
    TeamSide team,
    const std::string& preset_id,
    size_t step_index
) {
    ensureAtLeastOneKeyframe();
    const size_t idx = std::min(step_index, keyframes.size() - 1);
    auto& kf = keyframes[idx];

    // Remove existing players of this team on the active step.
    kf.players.erase(
        std::remove_if(
            kf.players.begin(),
            kf.players.end(),
            [team](const BoardPlayerToken& p) { return p.team == team; }
        ),
        kf.players.end()
    );

    const float len_m = pitchLengthMeters();
    const float wid_m = pitchWidthMeters();
    const auto slots = formationSlotsForPreset(preset_id);
    const char* prefix = (team == TeamSide::Home) ? "h" : "a";

    for (size_t i = 0; i < slots.size(); ++i) {
        const auto& slot = slots[i];
        float x_norm = slot.x_norm;
        float y_norm = slot.y_norm;
        if (team == TeamSide::Away) {
            x_norm = 1.0f - x_norm;
            y_norm = 1.0f - y_norm;
        }
        const Vec2 pos = clampToPitch(Vec2{x_norm * len_m, y_norm * wid_m}, len_m, wid_m);

        BoardPlayerToken tok;
        tok.id = std::string(prefix) + slot.num;
        tok.team = team;
        tok.num = slot.num;
        tok.label = slot.label;
        tok.x_m = pos.x;
        tok.y_m = pos.y;
        kf.players.push_back(std::move(tok));
    }
}

size_t BoardDocument::addKeyframe(int64_t duration_ms) {
    ensureAtLeastOneKeyframe();
    BoardKeyframe next = keyframes.back();
    next.duration_ms = std::clamp(duration_ms, kMinStepDurationMs, kMaxStepDurationMs);
    next.caption.clear();
    next.ball.curve_ctrl.reset();
    for (auto& pl : next.players) {
        pl.curve_ctrl.reset();
    }
    next.annotations.clear();
    keyframes.push_back(std::move(next));
    return keyframes.size() - 1;
}

size_t BoardDocument::duplicateKeyframe(size_t index) {
    ensureAtLeastOneKeyframe();
    const size_t clamped = std::min(index, keyframes.size() - 1);
    BoardKeyframe copy = keyframes[clamped];
    keyframes.insert(keyframes.begin() + static_cast<std::ptrdiff_t>(clamped + 1), std::move(copy));
    return clamped + 1;
}

bool BoardDocument::removeKeyframe(size_t index) {
    if (keyframes.size() <= 1 || index >= keyframes.size()) {
        return false;
    }
    keyframes.erase(keyframes.begin() + static_cast<std::ptrdiff_t>(index));
    return true;
}

bool BoardDocument::reorderKeyframe(size_t from_index, size_t to_index) {
    if (from_index >= keyframes.size() || to_index >= keyframes.size() || from_index == to_index) {
        return false;
    }
    BoardKeyframe item = std::move(keyframes[from_index]);
    keyframes.erase(keyframes.begin() + static_cast<std::ptrdiff_t>(from_index));
    keyframes.insert(keyframes.begin() + static_cast<std::ptrdiff_t>(to_index), std::move(item));
    return true;
}

std::string BoardDocument::generateUniqueTokenId(TeamSide team) const {
    std::set<std::string> used;
    for (const auto& kf : keyframes) {
        for (const auto& p : kf.players) {
            used.insert(p.id);
        }
    }
    const char* prefix = (team == TeamSide::Home) ? "h" : "a";
    for (int i = 1; i < 999; ++i) {
        std::string cand = std::string(prefix) + std::to_string(i);
        if (used.find(cand) == used.end()) {
            return cand;
        }
    }
    return std::string(prefix) + "999";
}

std::string BoardDocument::generateUniqueAnnotationId() const {
    std::set<std::string> used;
    for (const auto& kf : keyframes) {
        for (const auto& a : kf.annotations) {
            used.insert(a.id);
        }
    }
    for (int i = 1; i < 9999; ++i) {
        std::string cand = "ann_" + std::to_string(i);
        if (used.find(cand) == used.end()) {
            return cand;
        }
    }
    return "ann_9999";
}

nlohmann::json BoardDocument::toKeyframesJson() const {
    nlohmann::json j;
    j["schema_version"] = "1.0.0";
    j["blueprint_id"] = blueprintId();
    j["pitch_mode"] = pitchModeToString(pitch_mode);
    j["orientation"] = pitchOrientationToString(orientation);
    j["duration_ms"] = totalDurationMs();
    j["fps"] = fps;

    j["teams"] = nlohmann::json::array({
        {
            {"id", "home"},
            {"name", home_name},
            {"primary_color", home_color_hex},
            {"text_color", home_text_hex}
        },
        {
            {"id", "away"},
            {"name", away_name},
            {"primary_color", away_color_hex},
            {"text_color", away_text_hex}
        }
    });

    nlohmann::json kfs = nlohmann::json::array();
    TimecodeMs running_ms = 0;
    for (const auto& kf : keyframes) {
        nlohmann::json k;
        k["time_ms"] = running_ms;
        k["duration_ms"] = std::clamp(kf.duration_ms, kMinStepDurationMs, kMaxStepDurationMs);
        k["easing"] = telestration::easingToString(kf.easing);
        k["caption"] = kf.caption;

        nlohmann::json ball_j;
        ball_j["x"] = kf.ball.x_m;
        ball_j["y"] = kf.ball.y_m;
        ball_j["z"] = 0.0f;
        if (kf.ball.curve_ctrl.has_value()) {
            ball_j["curve_ctrl"] = nlohmann::json::array({kf.ball.curve_ctrl->x, kf.ball.curve_ctrl->y});
        }
        k["ball"] = std::move(ball_j);

        nlohmann::json players_j = nlohmann::json::array();
        for (const auto& pl : kf.players) {
            nlohmann::json pj;
            pj["id"] = pl.id;
            pj["team_id"] = teamSideToString(pl.team);
            pj["number"] = pl.num;
            pj["label"] = pl.label;
            pj["x"] = pl.x_m;
            pj["y"] = pl.y_m;
            if (pl.curve_ctrl.has_value()) {
                pj["curve_ctrl"] = nlohmann::json::array({pl.curve_ctrl->x, pl.curve_ctrl->y});
            }
            players_j.push_back(std::move(pj));
        }
        k["players"] = std::move(players_j);

        nlohmann::json anns_j = nlohmann::json::array();
        for (const auto& ann : kf.annotations) {
            nlohmann::json aj;
            aj["id"] = ann.id;
            aj["type"] = annotationTypeToString(ann.type);
            nlohmann::json pts = nlohmann::json::array();
            for (const auto& pt : ann.points_m) {
                pts.push_back(nlohmann::json::array({pt.x, pt.y}));
            }
            aj["points"] = std::move(pts);
            if (ann.curve_ctrl.has_value()) {
                aj["curve_ctrl"] = nlohmann::json::array({ann.curve_ctrl->x, ann.curve_ctrl->y});
            }
            aj["color"] = ann.color_hex;
            aj["dashed"] = ann.dashed;
            aj["opacity"] = ann.opacity;
            if (!ann.text.empty()) {
                aj["text"] = ann.text;
            }
            anns_j.push_back(std::move(aj));
        }
        k["annotations"] = std::move(anns_j);

        kfs.push_back(std::move(k));
        running_ms += std::clamp(kf.duration_ms, kMinStepDurationMs, kMaxStepDurationMs);
    }
    j["keyframes"] = std::move(kfs);
    return j;
}

Result<BoardDocument> BoardDocument::fromKeyframesJson(
    const nlohmann::json& j,
    const std::string& doc_id,
    const std::string& doc_name
) {
    if (!j.is_object()) {
        return Result<BoardDocument>::failure(
            ErrorCode::ParseError,
            "BoardDocument JSON root must be an object"
        );
    }

    BoardDocument doc;
    doc.id = doc_id.empty() ? "board2d_1" : doc_id;
    doc.name = doc_name.empty() ? "Tactical Play 1" : doc_name;
    doc.keyframes.clear();

    if (j.contains("pitch_mode") && j["pitch_mode"].is_string()) {
        doc.pitch_mode = pitchModeFromString(j["pitch_mode"].get<std::string>());
    } else if (j.contains("blueprint_id") && j["blueprint_id"].is_string()) {
        doc.pitch_mode = pitchModeFromString(j["blueprint_id"].get<std::string>());
    }

    if (j.contains("orientation") && j["orientation"].is_string()) {
        doc.orientation = pitchOrientationFromString(j["orientation"].get<std::string>());
    }

    if (j.contains("fps") && j["fps"].is_number_integer()) {
        doc.fps = std::clamp(j["fps"].get<int>(), 15, 60);
    }

    if (j.contains("teams") && j["teams"].is_array()) {
        for (const auto& t : j["teams"]) {
            if (!t.is_object()) {
                continue;
            }
            const std::string tid = t.value("id", "");
            if (tid == "home") {
                doc.home_name = t.value("name", doc.home_name);
                doc.home_color_hex = t.value("primary_color", doc.home_color_hex);
                doc.home_text_hex = t.value("text_color", doc.home_text_hex);
            } else if (tid == "away") {
                doc.away_name = t.value("name", doc.away_name);
                doc.away_color_hex = t.value("primary_color", doc.away_color_hex);
                doc.away_text_hex = t.value("text_color", doc.away_text_hex);
            }
        }
    }

    if (j.contains("keyframes") && j["keyframes"].is_array()) {
        const auto& arr = j["keyframes"];
        for (size_t i = 0; i < arr.size(); ++i) {
            const auto& kj = arr[i];
            if (!kj.is_object()) {
                continue;
            }
            BoardKeyframe kf;
            if (kj.contains("duration_ms") && kj["duration_ms"].is_number_integer()) {
                kf.duration_ms = std::clamp(
                    kj["duration_ms"].get<int64_t>(),
                    kMinStepDurationMs,
                    kMaxStepDurationMs
                );
            } else if (i + 1 < arr.size() &&
                       kj.contains("time_ms") && arr[i + 1].contains("time_ms")) {
                const int64_t dt = arr[i + 1].value("time_ms", int64_t{0}) - kj.value("time_ms", int64_t{0});
                kf.duration_ms = std::clamp(dt > 0 ? dt : kDefaultStepDurationMs, kMinStepDurationMs, kMaxStepDurationMs);
            }
            kf.easing = telestration::easingFromString(kj.value("easing", "ease_in_out_cubic"));
            kf.caption = kj.value("caption", "");

            if (kj.contains("ball") && kj["ball"].is_object()) {
                const auto& bj = kj["ball"];
                kf.ball.x_m = bj.value("x", doc.pitchLengthMeters() * 0.5f);
                kf.ball.y_m = bj.value("y", doc.pitchWidthMeters() * 0.5f);
                if (bj.contains("curve_ctrl") && bj["curve_ctrl"].is_array() && bj["curve_ctrl"].size() >= 2) {
                    kf.ball.curve_ctrl = Vec2{
                        bj["curve_ctrl"][0].get<float>(),
                        bj["curve_ctrl"][1].get<float>()
                    };
                }
            }

            if (kj.contains("players") && kj["players"].is_array()) {
                for (const auto& pj : kj["players"]) {
                    if (!pj.is_object()) {
                        continue;
                    }
                    BoardPlayerToken pl;
                    pl.id = pj.value("id", "");
                    pl.team = teamSideFromString(pj.value("team_id", "home"));
                    pl.num = pj.value("number", "1");
                    pl.label = pj.value("label", "");
                    pl.x_m = pj.value("x", 0.0f);
                    pl.y_m = pj.value("y", 0.0f);
                    if (pj.contains("curve_ctrl") && pj["curve_ctrl"].is_array() && pj["curve_ctrl"].size() >= 2) {
                        pl.curve_ctrl = Vec2{
                            pj["curve_ctrl"][0].get<float>(),
                            pj["curve_ctrl"][1].get<float>()
                        };
                    }
                    kf.players.push_back(std::move(pl));
                }
            }

            if (kj.contains("annotations") && kj["annotations"].is_array()) {
                for (const auto& aj : kj["annotations"]) {
                    if (!aj.is_object()) {
                        continue;
                    }
                    BoardAnnotation ann;
                    ann.id = aj.value("id", doc.generateUniqueAnnotationId());
                    ann.type = annotationTypeFromString(aj.value("type", "arrow_path"));
                    ann.color_hex = aj.value("color", "#FFD166");
                    ann.dashed = aj.value("dashed", false);
                    ann.opacity = aj.value("opacity", 0.28f);
                    ann.text = aj.value("text", "");
                    if (aj.contains("points") && aj["points"].is_array()) {
                        for (const auto& pt : aj["points"]) {
                            if (pt.is_array() && pt.size() >= 2) {
                                ann.points_m.push_back(Vec2{pt[0].get<float>(), pt[1].get<float>()});
                            }
                        }
                    }
                    if (aj.contains("curve_ctrl") && aj["curve_ctrl"].is_array() && aj["curve_ctrl"].size() >= 2) {
                        ann.curve_ctrl = Vec2{
                            aj["curve_ctrl"][0].get<float>(),
                            aj["curve_ctrl"][1].get<float>()
                        };
                    }
                    kf.annotations.push_back(std::move(ann));
                }
            }

            doc.keyframes.push_back(std::move(kf));
        }
    }

    doc.ensureAtLeastOneKeyframe();
    return Result<BoardDocument>::success(std::move(doc));
}

Board2dDocumentRow BoardDocument::toDatabaseRow() const {
    Board2dDocumentRow row;
    row.id = id;
    row.name = name;
    row.blueprint_id = blueprintId();
    row.duration_ms = totalDurationMs();
    row.fps = fps;
    row.keyframes_json = toKeyframesJson().dump();
    return row;
}

Result<BoardDocument> BoardDocument::fromDatabaseRow(const Board2dDocumentRow& row) {
    try {
        const auto parsed = nlohmann::json::parse(row.keyframes_json.empty() ? "{}" : row.keyframes_json);
        auto res = fromKeyframesJson(parsed, row.id, row.name);
        if (res.ok()) {
            if (!row.blueprint_id.empty() && !parsed.contains("pitch_mode")) {
                res.value().pitch_mode = pitchModeFromString(row.blueprint_id);
            }
            if (row.fps > 0) {
                res.value().fps = row.fps;
            }
        }
        return res;
    } catch (const std::exception& ex) {
        return Result<BoardDocument>::failure(
            ErrorCode::ParseError,
            std::string("Failed to parse board2d keyframes_json: ") + ex.what()
        );
    }
}

Result<void> BoardDocument::saveToDatabase(ProjectDatabase& db) const {
    if (!db.isOpen()) {
        return Result<void>::failure(ErrorCode::IoError, "Database is not open");
    }
    return db.upsertBoard2dDocument(toDatabaseRow());
}

Result<std::optional<BoardDocument>> BoardDocument::loadFromDatabase(
    ProjectDatabase& db,
    const std::string& doc_id
) {
    auto row_res = db.loadBoard2dDocument(doc_id);
    if (!row_res.ok()) {
        return Result<std::optional<BoardDocument>>::failure(
            row_res.error().code,
            row_res.error().message
        );
    }
    if (!row_res.value().has_value()) {
        return Result<std::optional<BoardDocument>>::success(std::nullopt);
    }
    auto doc_res = fromDatabaseRow(*row_res.value());
    if (!doc_res.ok()) {
        return Result<std::optional<BoardDocument>>::failure(
            doc_res.error().code,
            doc_res.error().message
        );
    }
    return Result<std::optional<BoardDocument>>::success(std::move(doc_res.value()));
}

Result<std::vector<BoardDocument>> BoardDocument::listFromDatabase(ProjectDatabase& db) {
    auto rows_res = db.listBoard2dDocuments();
    if (!rows_res.ok()) {
        return Result<std::vector<BoardDocument>>::failure(
            rows_res.error().code,
            rows_res.error().message
        );
    }
    std::vector<BoardDocument> docs;
    docs.reserve(rows_res.value().size());
    for (const auto& r : rows_res.value()) {
        auto parsed = fromDatabaseRow(r);
        if (parsed.ok()) {
            docs.push_back(std::move(parsed.value()));
        }
    }
    return Result<std::vector<BoardDocument>>::success(std::move(docs));
}

void BoardDocument::commitMutation(
    BoardDocument& target_doc,
    CommandStack& command_stack,
    ProjectDatabase* db,
    std::string label,
    BoardDocument before_state,
    BoardDocument after_state
) {
    command_stack.pushAndExecute(
        std::make_unique<BoardDocumentSnapshotCommand>(
            target_doc,
            db,
            std::move(label),
            std::move(before_state),
            std::move(after_state)
        )
    );
}

void BoardDocument::commitMutationById(
    std::vector<BoardDocument>& documents,
    const std::string& doc_id,
    CommandStack& command_stack,
    ProjectDatabase* db,
    std::string label,
    BoardDocument before_state,
    BoardDocument after_state
) {
    command_stack.pushAndExecute(
        std::make_unique<BoardDocumentByIdSnapshotCommand>(
            documents,
            doc_id,
            db,
            std::move(label),
            std::move(before_state),
            std::move(after_state)
        )
    );
}

std::string BoardDocument::generateUniqueDocumentId(
    const std::vector<BoardDocument>& existing,
    ProjectDatabase* db
) {
    std::set<std::string> used;
    for (const auto& d : existing) {
        if (!d.id.empty()) {
            used.insert(d.id);
        }
    }
    for (size_t idx = 1; idx < 1000000; ++idx) {
        std::string cand = "board2d_" + std::to_string(idx);
        if (used.find(cand) != used.end()) {
            continue;
        }
        if (db != nullptr && db->isOpen()) {
            try {
                const auto row_res = db->loadBoard2dDocument(cand);
                if (row_res.ok() && row_res.value().has_value()) {
                    continue;
                }
            } catch (...) {
                // Ignore DB lookup errors and still ensure uniqueness against in-memory docs.
            }
        }
        return cand;
    }
    return "board2d_" + std::to_string(existing.size() + 1000001);
}

void BoardDocument::ensureValidDocumentList(
    std::vector<BoardDocument>& documents,
    size_t& active_doc_index,
    size_t& active_step_index
) {
    if (documents.empty()) {
        documents.push_back(BoardDocument::createDefault());
        active_doc_index = 0;
        active_step_index = 0;
    }
    if (active_doc_index >= documents.size()) {
        active_doc_index = documents.size() - 1;
    }
    auto& active = documents[active_doc_index];
    active.ensureAtLeastOneKeyframe();
    if (active_step_index >= active.keyframes.size()) {
        active_step_index = active.keyframes.size() - 1;
    }
}

BoardDocument::ListMutationResult BoardDocument::createNewInList(
    std::vector<BoardDocument>& documents,
    ProjectDatabase* db,
    const std::string& name_prefix
) {
    ListMutationResult out;
    const std::string new_id = generateUniqueDocumentId(documents, db);
    std::string suffix = std::to_string(documents.size() + 1);
    const size_t pos = new_id.rfind('_');
    if (pos != std::string::npos && pos + 1 < new_id.size()) {
        suffix = new_id.substr(pos + 1);
    }
    const std::string prefix = name_prefix.empty() ? "Tactical Play" : name_prefix;
    BoardDocument nd = BoardDocument::createDefault(new_id, prefix + " " + suffix);
    nd.ensureAtLeastOneKeyframe();

    if (db != nullptr && db->isOpen()) {
        try {
            const auto res = nd.saveToDatabase(*db);
            if (!res.ok()) {
                out.db_error = res.error().message;
            }
        } catch (const std::exception& ex) {
            out.db_error = ex.what();
        } catch (...) {
            out.db_error = "Unknown database error while saving new board";
        }
    }

    documents.push_back(std::move(nd));
    out.active_index = documents.size() - 1;
    out.mutated = true;
    return out;
}

BoardDocument::ListMutationResult BoardDocument::duplicateInList(
    std::vector<BoardDocument>& documents,
    size_t source_index,
    ProjectDatabase* db,
    const std::string& copy_suffix
) {
    ListMutationResult out;
    if (documents.empty()) {
        documents.push_back(BoardDocument::createDefault());
    }
    const size_t src = std::min(source_index, documents.size() - 1);
    BoardDocument copy = documents[src];
    copy.id = generateUniqueDocumentId(documents, db);
    const std::string suffix = copy_suffix.empty() ? " (Copy)" : copy_suffix;
    copy.name = copy.name + suffix;
    copy.ensureAtLeastOneKeyframe();

    if (db != nullptr && db->isOpen()) {
        try {
            const auto res = copy.saveToDatabase(*db);
            if (!res.ok()) {
                out.db_error = res.error().message;
            }
        } catch (const std::exception& ex) {
            out.db_error = ex.what();
        } catch (...) {
            out.db_error = "Unknown database error while duplicating board";
        }
    }

    documents.push_back(std::move(copy));
    out.active_index = documents.size() - 1;
    out.mutated = true;
    return out;
}

BoardDocument::ListMutationResult BoardDocument::deleteFromList(
    std::vector<BoardDocument>& documents,
    size_t delete_index,
    ProjectDatabase* db,
    const std::function<Result<void>(const std::string&)>& on_db_delete
) {
    ListMutationResult out;
    if (documents.size() <= 1) {
        if (documents.empty()) {
            documents.push_back(BoardDocument::createDefault());
        }
        out.active_index = 0;
        out.mutated = false;
        return out;
    }

    const size_t del_idx = std::min(delete_index, documents.size() - 1);
    const std::string del_id = documents[del_idx].id;

    try {
        if (on_db_delete) {
            const auto res = on_db_delete(del_id);
            if (!res.ok()) {
                out.db_error = res.error().message;
            }
        } else if (db != nullptr && db->isOpen()) {
            const auto res = db->deleteBoard2dDocument(del_id);
            if (!res.ok()) {
                out.db_error = res.error().message;
            }
        }
    } catch (const std::exception& ex) {
        out.db_error = ex.what();
    } catch (...) {
        out.db_error = "Unknown database error while deleting board";
    }

    documents.erase(documents.begin() + static_cast<std::ptrdiff_t>(del_idx));
    out.active_index = std::min(del_idx, documents.size() - 1);
    out.mutated = true;
    return out;
}

} // namespace replaylark::board2d
