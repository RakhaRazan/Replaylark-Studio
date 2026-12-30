#pragma once

#include "core/CommandStack.hpp"
#include "core/Types.hpp"
#include "data/ProjectDatabase.hpp"
#include "telestration/AnimationEvaluator.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace replaylark::board2d {

enum class PitchMode : int {
    Full11v11 = 0,   // 105.0m x 68.0m
    HalfPitch = 1,   // 52.5m x 68.0m
    Futsal = 2,      // 40.0m x 20.0m
    MiniSoccer = 3   // 60.0m x 40.0m
};

enum class PitchOrientation : int {
    Horizontal = 0,
    Vertical = 1
};

enum class TeamSide : int {
    Home = 0,
    Away = 1
};

enum class BoardAnnotationType : int {
    ArrowPath = 0,
    ZonePolygon = 1,
    ConnectedLine = 2,
    TextCallout = 3
};

const char* pitchModeToString(PitchMode mode) noexcept;
PitchMode pitchModeFromString(const std::string& text) noexcept;
std::string pitchModeToBlueprintId(PitchMode mode);
void pitchModeDimensionsMeters(PitchMode mode, float& out_length_m, float& out_width_m) noexcept;

const char* pitchOrientationToString(PitchOrientation orientation) noexcept;
PitchOrientation pitchOrientationFromString(const std::string& text) noexcept;

const char* teamSideToString(TeamSide side) noexcept;
TeamSide teamSideFromString(const std::string& text) noexcept;

const char* annotationTypeToString(BoardAnnotationType type) noexcept;
BoardAnnotationType annotationTypeFromString(const std::string& text) noexcept;

struct BoardBallState {
    float x_m = 52.5f;
    float y_m = 34.0f;
    std::optional<Vec2> curve_ctrl;
};

struct BoardPlayerToken {
    std::string id;
    TeamSide team = TeamSide::Home;
    std::string num = "9";
    std::string label;
    float x_m = 52.5f;
    float y_m = 34.0f;
    std::optional<Vec2> curve_ctrl;
};

struct BoardAnnotation {
    std::string id;
    BoardAnnotationType type = BoardAnnotationType::ArrowPath;
    std::vector<Vec2> points_m;
    std::optional<Vec2> curve_ctrl;
    std::string color_hex = "#FFD166";
    bool dashed = false;
    float opacity = 0.28f;
    std::string text;
};

struct BoardKeyframe {
    int64_t duration_ms = 2000;
    telestration::EasingType easing = telestration::EasingType::EaseInOutCubic;
    std::string caption;
    BoardBallState ball;
    std::vector<BoardPlayerToken> players;
    std::vector<BoardAnnotation> annotations;
};

class BoardDocument {
public:
    static constexpr int64_t kMinStepDurationMs = 500;
    static constexpr int64_t kMaxStepDurationMs = 8000;
    static constexpr int64_t kDefaultStepDurationMs = 2000;

    std::string id = "board2d_1";
    std::string name = "Tactical Play 1";
    PitchMode pitch_mode = PitchMode::Full11v11;
    PitchOrientation orientation = PitchOrientation::Horizontal;
    int fps = 30;

    std::string home_name = "Home";
    std::string away_name = "Away";
    std::string home_color_hex = "#2F6BFF";
    std::string home_text_hex = "#FFFFFF";
    std::string away_color_hex = "#E05252";
    std::string away_text_hex = "#FFFFFF";

    std::vector<BoardKeyframe> keyframes;

    BoardDocument();

    static BoardDocument createDefault(
        const std::string& doc_id = "board2d_1",
        const std::string& doc_name = "Tactical Play 1"
    );

    float pitchLengthMeters() const noexcept;
    float pitchWidthMeters() const noexcept;
    std::string blueprintId() const;

    TimecodeMs totalDurationMs() const noexcept;
    TimecodeMs keyframeStartMs(size_t index) const noexcept;

    void ensureAtLeastOneKeyframe();
    void setPitchMode(PitchMode new_mode, bool clamp_positions = true);

    // Replaces tokens for `team` in `step_index` using built-in formation presets:
    // "4-3-3", "4-2-3-1", "3-5-2", "4-4-2", "1-2-1" (or "1-2-1 Futsal").
    void applyFormationPreset(
        TeamSide team,
        const std::string& preset_id,
        size_t step_index = 0
    );

    // Deterministic relaxation ensuring every pair of player tokens in a keyframe
    // maintains realistic pitch spacing (>= min_dist_m center-to-center) so white
    // token rims never overlap or obscure jersey numbers.
    static void enforceMinimumTokenSpacing(
        BoardKeyframe& kf,
        float pitch_len_m,
        float pitch_wid_m,
        float min_dist_m = 6.0f
    ) noexcept {
        if (kf.players.size() < 2 || min_dist_m <= 0.1f) {
            return;
        }
        const float margin_x = std::min(3.0f, pitch_len_m * 0.08f);
        const float margin_y = std::min(3.0f, pitch_wid_m * 0.08f);
        const float max_x = std::max(margin_x, pitch_len_m - margin_x);
        const float max_y = std::max(margin_y, pitch_wid_m - margin_y);
        for (int iter = 0; iter < 12; ++iter) {
            bool moved = false;
            for (size_t i = 0; i < kf.players.size(); ++i) {
                for (size_t j = i + 1; j < kf.players.size(); ++j) {
                    float dx = kf.players[j].x_m - kf.players[i].x_m;
                    float dy = kf.players[j].y_m - kf.players[i].y_m;
                    float dist = std::hypot(dx, dy);
                    if (dist < min_dist_m) {
                        if (dist < 0.05f) {
                            dx = (kf.players[i].team == kf.players[j].team) ? 0.0f : 1.0f;
                            dy = (kf.players[i].team == kf.players[j].team) ? 1.0f : 0.35f;
                            dist = std::hypot(dx, dy);
                        }
                        const float push = (min_dist_m - dist) * 0.52f;
                        const float ux = dx / dist;
                        const float uy = dy / dist;
                        kf.players[i].x_m = std::clamp(kf.players[i].x_m - ux * push, margin_x, max_x);
                        kf.players[i].y_m = std::clamp(kf.players[i].y_m - uy * push, margin_y, max_y);
                        kf.players[j].x_m = std::clamp(kf.players[j].x_m + ux * push, margin_x, max_x);
                        kf.players[j].y_m = std::clamp(kf.players[j].y_m + uy * push, margin_y, max_y);
                        moved = true;
                    }
                }
            }
            if (!moved) {
                break;
            }
        }
    }

    // Clones last keyframe positions (clearing curve_ctrl for clean choreography).
    size_t addKeyframe(int64_t duration_ms = kDefaultStepDurationMs);
    size_t duplicateKeyframe(size_t index);
    bool removeKeyframe(size_t index);
    bool reorderKeyframe(size_t from_index, size_t to_index);

    std::string generateUniqueTokenId(TeamSide team) const;
    std::string generateUniqueAnnotationId() const;

    // Canonical JSON serialization matching docs/CONTRACTS.md Section 2.4.
    nlohmann::json toKeyframesJson() const;
    static Result<BoardDocument> fromKeyframesJson(
        const nlohmann::json& j,
        const std::string& doc_id = "board2d_1",
        const std::string& doc_name = "Tactical Play 1"
    );

    Board2dDocumentRow toDatabaseRow() const;
    static Result<BoardDocument> fromDatabaseRow(const Board2dDocumentRow& row);

    Result<void> saveToDatabase(ProjectDatabase& db) const;
    static Result<std::optional<BoardDocument>> loadFromDatabase(
        ProjectDatabase& db,
        const std::string& doc_id
    );
    static Result<std::vector<BoardDocument>> listFromDatabase(ProjectDatabase& db);

    // Undoable CommandStack mutation helper with optional SQLite WAL persistence.
    static void commitMutation(
        BoardDocument& target_doc,
        CommandStack& command_stack,
        ProjectDatabase* db,
        std::string label,
        BoardDocument before_state,
        BoardDocument after_state
    );

    // Reallocation-safe CommandStack mutation helper that looks up the document
    // by stable `doc_id` inside `documents` instead of holding a raw reference.
    static void commitMutationById(
        std::vector<BoardDocument>& documents,
        const std::string& doc_id,
        CommandStack& command_stack,
        ProjectDatabase* db,
        std::string label,
        BoardDocument before_state,
        BoardDocument after_state
    );

    // Document-list CRUD & invariant helpers (safe against vector reallocation,
    // ID collisions, empty lists, and out-of-bounds indices).
    struct ListMutationResult {
        size_t active_index = 0;
        bool mutated = false;
        std::string db_error;
    };

    static std::string generateUniqueDocumentId(
        const std::vector<BoardDocument>& existing,
        ProjectDatabase* db = nullptr
    );

    static void ensureValidDocumentList(
        std::vector<BoardDocument>& documents,
        size_t& active_doc_index,
        size_t& active_step_index
    );

    static ListMutationResult createNewInList(
        std::vector<BoardDocument>& documents,
        ProjectDatabase* db,
        const std::string& name_prefix = "Tactical Play"
    );

    static ListMutationResult duplicateInList(
        std::vector<BoardDocument>& documents,
        size_t source_index,
        ProjectDatabase* db,
        const std::string& copy_suffix = " (Copy)"
    );

    static ListMutationResult deleteFromList(
        std::vector<BoardDocument>& documents,
        size_t delete_index,
        ProjectDatabase* db,
        const std::function<Result<void>(const std::string&)>& on_db_delete = {}
    );
};

} // namespace replaylark::board2d
