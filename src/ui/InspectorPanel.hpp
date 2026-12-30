#pragma once

#include "core/LocalizationManager.hpp"
#include "data/StatePresetStore.hpp"
#include "telestration/SceneGraph.hpp"
#include "ui/ThemeManager.hpp"

#include <functional>
#include <string>
#include <unordered_map>

namespace replaylark {

struct InspectorCallbacks {
    std::function<void()> on_scene_modified;
    std::function<void(const std::string&)> on_select_object;
    std::function<void(const std::string&)> on_duplicate_object;
    std::function<void(const std::string&)> on_delete_object;
    std::function<void(const std::string&)> on_start_player_tracking;
    std::function<void()> on_auto_track_all_players;
    std::function<void()> on_open_vision_settings;
    std::function<void(bool)> on_toggle_ai_boxes;
    std::function<void()> on_cancel_player_tracking;
    std::function<void(const std::string&)> on_correct_player_position;
    std::function<void(const std::string&, bool)> on_toggle_manual_mode;
    std::function<void()> on_auto_sample_grass;
    std::function<void(const std::string&)> on_toast;
};

struct PlayerTrackingUiState {
    bool is_tracking_async = false;
    float progress = 0.0f; // [0.0 .. 1.0]
    std::string status_text;
    bool ai_model_ready = false;
    int detected_track_count = 0;
    bool show_ai_boxes = true;
    bool has_video = true;
};

// Right 290 px Object Inspector, Saved States, Player Tracking, & Turf Keying Fine-Tune.
class InspectorPanel {
public:
    static constexpr float kPanelWidth = 290.0f;

    void render(
        const ThemeManager& theme,
        const LocalizationManager& i18n,
        telestration::SceneGraph& scene_graph,
        StatePresetStore& state_store,
        const std::string& selected_object_id,
        const PlayerTrackingUiState& tracking_state,
        const InspectorCallbacks& callbacks
    );

private:
    static bool renderHexColorEdit(
        const char* label,
        std::string& hex_color
    );

    char save_preset_name_buf_[64] = "Custom Tactical";
    bool show_save_preset_input_ = false;
    bool show_ai_missing_prompt_ = false;
    int selected_preset_idx_ = -1;
    std::unordered_map<std::string, float> hidden_saved_opacity_;
};

} // namespace replaylark
