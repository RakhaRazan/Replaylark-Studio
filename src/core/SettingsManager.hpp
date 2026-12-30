#pragma once

#include "core/Types.hpp"

#include <array>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace replaylark {

struct GuidedTourSettings {
    bool visible = true;
    bool collapsed = false;
    bool dismissed = false;
    std::array<bool, 5> steps_done = {false, false, false, false, false};

    int completedCount() const noexcept {
        int c = 0;
        for (bool b : steps_done) {
            if (b) ++c;
        }
        return c;
    }
};

struct StudioSettings {
    std::string schema_version = "1.0.0";

    // 01 General & Language
    std::string ui_language = "en";
    std::string report_language = "en";
    std::string unit_system = "metric";
    bool single_instance = true;
    std::string last_project_rel;
    std::vector<std::string> recent_projects; // Max 10 project directory paths (UTF-8)
    bool show_start_screen = true;
    GuidedTourSettings guided_tour;

    // 02 Appearance & Accents
    std::string theme = "dark";
    std::string accent = "indigo";
    double ui_scale = 1.0;
    std::string reduced_effects_mode = "auto"; // "auto" | "on" | "off"
    bool auto_hide_transport = true;
    float default_stop_frame_sec = 5.0f;       // [0.5 .. 60.0]
    bool default_auto_ducking = true;
    float default_duck_db = -12.0f;            // [-30.0 .. 0.0]

    // 03 Hardware & Performance
    std::string tier_override = "auto";
    std::string decode_backend = "auto";
    std::string encode_backend = "auto";
    std::string viewport_mode = "auto";        // "auto" | "child_hwnd"
    int ring_buffer_frames = 20;

    // 04 Media & Auto-Proxy
    bool auto_proxy_enabled = true;
    std::string auto_proxy_policy = "gt_1080p_or_hevc"; // "never" | "gt_1080p_or_hevc" | "always"
    int proxy_height = 720;
    int proxy_trigger_height = 1080;
    std::string cache_dir_rel = "./data/cache/";
    double max_cache_gb = 10.0;
    int auto_save_interval_min = 3;            // 0 | 1 | 3 | 5 | 10

    // Vision & Tracking
    std::string default_backend = "classical_opencv";
    std::string default_tracker_algo = "classical_kcf"; // "classical_csrt" | "classical_kcf" | "directml_onnx"
    std::string default_pitch_blueprint = "fifa_105x68"; // "fifa_105x68" | "futsal_40x20"
    bool default_turf_keying = true;
    bool enable_directml_onnx = false;
    std::string onnx_execution_provider = "auto_dml"; // "auto_dml" | "cpu_only"
    std::string custom_yolo_model_path;               // Optional custom .onnx override
    std::string models_dir_rel = "./models/";

    // 06 Shortcuts & Storage
    std::string active_coding_board = "pro_tactical";
    std::map<std::string, std::string> bindings = {
        {"command_palette", "Ctrl+K"},
        {"save_project", "Ctrl+S"},
        {"undo", "Ctrl+Z"},
        {"redo", "Ctrl+Y"},
        {"dual_screen", "F11"},
        {"studio_settings", "Ctrl+,"},
        {"play_pause", "Space"},
        {"step_back", "Left"},
        {"step_forward", "Right"},
        {"jump_back_5s", "J"},
        {"jump_forward_5s", "L"},
        {"select_tool", "V"},
        {"split_clip", "S"},
        {"stop_frame", "H"},
        {"duplicate_object", "Ctrl+D"},
        {"delete_selected", "Delete"},
        {"tag_buildup", "Q"},
        {"tag_progression", "W"},
        {"tag_final_third", "E"},
        {"tag_key_play", "K"},
        {"tag_shot", "S"},
        {"tag_atk_def", "A"},
        {"tag_def_atk", "D"},
        {"tag_high_press", "1"},
        {"tag_mid_block", "2"},
        {"tag_low_block", "3"},
        {"tag_corner", "C"},
        {"tag_free_kick", "F"}
    };

    // Window bounds & Dual-Screen
    WindowRect window;
    int dual_screen_monitor_index = 1;
    bool dual_screen_borderless = true;

    UnitSystem unitSystemEnum() const noexcept {
        return (unit_system == "imperial") ? UnitSystem::Imperial : UnitSystem::Metric;
    }
};

class SettingsManager {
public:
    Result<void> load(const std::filesystem::path& path);
    Result<void> save(const std::filesystem::path& path) const;

    const StudioSettings& settings() const noexcept { return settings_; }
    StudioSettings& mutableSettings() noexcept { return settings_; }
    void resetToDefaults();
    void validate();
    void addRecentProject(const std::string& project_dir_utf8);
    void removeRecentProject(const std::string& project_dir_utf8);

    static bool isSupportedLanguage(const std::string& code) noexcept;

private:
    StudioSettings settings_;
};

} // namespace replaylark
