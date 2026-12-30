#include "core/SettingsManager.hpp"
#include "core/PortablePaths.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <fstream>
#include <sstream>

namespace replaylark {

namespace {

using json = nlohmann::json;

template <typename T>
T readOr(const json& obj, const char* key, const T& fallback) {
    if (!obj.is_object()) {
        return fallback;
    }
    const auto it = obj.find(key);
    if (it == obj.end() || it->is_null()) {
        return fallback;
    }
    try {
        return it->get<T>();
    } catch (...) {
        return fallback;
    }
}

bool isInSet(const std::string& value, std::initializer_list<const char*> allowed) {
    for (const char* item : allowed) {
        if (value == item) {
            return true;
        }
    }
    return false;
}

} // namespace

bool SettingsManager::isSupportedLanguage(const std::string& code) noexcept {
    static constexpr std::array<const char*, 13> kSupported = {
        "id", "en", "es", "fr", "de", "it", "pt", "nl", "ru", "vi", "ja", "ko", "zh"
    };
    for (const char* lang : kSupported) {
        if (code == lang) {
            return true;
        }
    }
    return false;
}

void SettingsManager::resetToDefaults() {
    settings_ = StudioSettings{};
}

void SettingsManager::validate() {
    if (settings_.schema_version.empty()) {
        settings_.schema_version = "1.0.0";
    }
    if (!isSupportedLanguage(settings_.ui_language)) {
        settings_.ui_language = "en";
    }
    if (!isSupportedLanguage(settings_.report_language)) {
        settings_.report_language = "en";
    }
    if (!isInSet(settings_.unit_system, {"metric", "imperial"})) {
        settings_.unit_system = "metric";
    }
    if (!isInSet(settings_.theme, {"dark", "light", "system"})) {
        settings_.theme = "dark";
    }
    if (!isInSet(settings_.accent, {"indigo", "orange", "green", "red", "blue"})) {
        settings_.accent = "indigo";
    }
    settings_.ui_scale = std::clamp(settings_.ui_scale, 0.75, 2.0);
    if (!isInSet(settings_.reduced_effects_mode, {"auto", "on", "off"})) {
        settings_.reduced_effects_mode = "auto";
    }
    settings_.default_stop_frame_sec = std::clamp(settings_.default_stop_frame_sec, 0.5f, 60.0f);
    settings_.default_duck_db = std::clamp(settings_.default_duck_db, -30.0f, 0.0f);

    if (!isInSet(settings_.tier_override, {"auto", "tier0", "tier1", "tier2"})) {
        settings_.tier_override = "auto";
    }
    if (!isInSet(settings_.decode_backend, {"auto", "d3d11va", "dxva2", "sw"})) {
        settings_.decode_backend = "auto";
    }
    if (!isInSet(settings_.encode_backend, {"auto", "nvenc", "amf", "qsv", "libx264"})) {
        settings_.encode_backend = "auto";
    }
    if (!isInSet(settings_.viewport_mode, {"auto", "child_hwnd"})) {
        settings_.viewport_mode = "auto";
    }
    settings_.ring_buffer_frames = std::clamp(settings_.ring_buffer_frames, 16, 24);
    if (!isInSet(settings_.auto_proxy_policy, {"never", "gt_1080p_or_hevc", "always"})) {
        settings_.auto_proxy_policy = "gt_1080p_or_hevc";
    }
    settings_.max_cache_gb = std::clamp(settings_.max_cache_gb, 1.0, 200.0);
    if (settings_.auto_save_interval_min != 0 &&
        settings_.auto_save_interval_min != 1 &&
        settings_.auto_save_interval_min != 3 &&
        settings_.auto_save_interval_min != 5 &&
        settings_.auto_save_interval_min != 10) {
        settings_.auto_save_interval_min = 3;
    }

    if (settings_.proxy_height < 360 || settings_.proxy_height > 1080) {
        settings_.proxy_height = 720;
    }
    if (settings_.proxy_trigger_height < 720 || settings_.proxy_trigger_height > 4320) {
        settings_.proxy_trigger_height = 1080;
    }
    if (settings_.cache_dir_rel.empty()) {
        settings_.cache_dir_rel = "./data/cache/";
    }
    if (!isInSet(settings_.default_backend, {"classical_opencv", "directml_onnx"})) {
        settings_.default_backend = "classical_opencv";
    }
    if (!isInSet(settings_.default_tracker_algo, {"classical_csrt", "classical_kcf", "directml_onnx"})) {
        settings_.default_tracker_algo = "classical_kcf";
    }
    if (!isInSet(settings_.default_pitch_blueprint, {"fifa_105x68", "futsal_40x20"})) {
        settings_.default_pitch_blueprint = "fifa_105x68";
    }
    if (settings_.onnx_execution_provider == "directml") {
        settings_.onnx_execution_provider = "auto_dml";
    } else if (settings_.onnx_execution_provider == "cpu") {
        settings_.onnx_execution_provider = "cpu_only";
    }
    if (!isInSet(settings_.onnx_execution_provider, {"auto_dml", "cpu_only"})) {
        settings_.onnx_execution_provider = "auto_dml";
    }
    if (settings_.models_dir_rel.empty()) {
        settings_.models_dir_rel = "./models/";
    }
    if (settings_.active_coding_board.empty()) {
        settings_.active_coding_board = "pro_tactical";
    }
    if (settings_.window.width < 640) {
        settings_.window.width = 1440;
    }
    if (settings_.window.height < 480) {
        settings_.window.height = 900;
    }
    if (settings_.dual_screen_monitor_index < 0) {
        settings_.dual_screen_monitor_index = 1;
    }
    if (settings_.recent_projects.size() > 10u) {
        settings_.recent_projects.resize(10u);
    }
}

void SettingsManager::addRecentProject(const std::string& project_dir_utf8) {
    if (project_dir_utf8.empty()) {
        return;
    }
    auto& list = settings_.recent_projects;
    list.erase(std::remove(list.begin(), list.end(), project_dir_utf8), list.end());
    list.insert(list.begin(), project_dir_utf8);
    if (list.size() > 10u) {
        list.resize(10u);
    }
    settings_.last_project_rel = project_dir_utf8;
}

void SettingsManager::removeRecentProject(const std::string& project_dir_utf8) {
    if (project_dir_utf8.empty()) {
        return;
    }
    auto& list = settings_.recent_projects;
    list.erase(std::remove(list.begin(), list.end(), project_dir_utf8), list.end());
    if (settings_.last_project_rel == project_dir_utf8) {
        settings_.last_project_rel = list.empty() ? std::string{} : list.front();
    }
}

Result<void> SettingsManager::load(const std::filesystem::path& path) {
    resetToDefaults();

    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        validate();
        return Result<void>::success();
    }

    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        return Result<void>::failure(ErrorCode::IoError, "Unable to open settings file");
    }

    std::ostringstream ss;
    ss << ifs.rdbuf();

    json root;
    try {
        root = json::parse(ss.str());
    } catch (const std::exception& ex) {
        validate();
        return Result<void>::failure(
            ErrorCode::ParseError,
            std::string("Failed to parse settings JSON: ") + ex.what()
        );
    }

    if (!root.is_object()) {
        validate();
        return Result<void>::failure(ErrorCode::ParseError, "Settings root must be a JSON object");
    }

    settings_.schema_version = readOr<std::string>(root, "schema_version", "1.0.0");

    if (root.contains("general") && root["general"].is_object()) {
        const auto& g = root["general"];
        settings_.ui_language = readOr<std::string>(g, "ui_language", settings_.ui_language);
        settings_.report_language = readOr<std::string>(g, "report_language", settings_.report_language);
        settings_.unit_system = readOr<std::string>(g, "unit_system", settings_.unit_system);
        settings_.single_instance = readOr<bool>(g, "single_instance", settings_.single_instance);
        settings_.last_project_rel = readOr<std::string>(g, "last_project_rel", settings_.last_project_rel);
        settings_.show_start_screen = readOr<bool>(g, "show_start_screen", settings_.show_start_screen);
        if (g.contains("recent_projects") && g["recent_projects"].is_array()) {
            settings_.recent_projects.clear();
            for (const auto& item : g["recent_projects"]) {
                if (item.is_string()) {
                    const std::string p = item.get<std::string>();
                    if (!p.empty() && settings_.recent_projects.size() < 10u) {
                        settings_.recent_projects.push_back(p);
                    }
                }
            }
        }
    }

    if (root.contains("appearance") && root["appearance"].is_object()) {
        const auto& a = root["appearance"];
        if (a.contains("theme")) {
            settings_.theme = readOr<std::string>(a, "theme", settings_.theme);
        } else if (a.contains("theme_mode")) {
            settings_.theme = readOr<std::string>(a, "theme_mode", settings_.theme);
        }
        settings_.accent = readOr<std::string>(a, "accent", settings_.accent);
        settings_.ui_scale = readOr<double>(a, "ui_scale", settings_.ui_scale);
        settings_.reduced_effects_mode = readOr<std::string>(a, "reduced_effects_mode", settings_.reduced_effects_mode);
        settings_.auto_hide_transport = readOr<bool>(a, "auto_hide_transport", settings_.auto_hide_transport);
        settings_.default_stop_frame_sec = readOr<float>(a, "default_stop_frame_sec", settings_.default_stop_frame_sec);
        settings_.default_auto_ducking = readOr<bool>(a, "default_auto_ducking", settings_.default_auto_ducking);
        settings_.default_duck_db = readOr<float>(a, "default_duck_db", settings_.default_duck_db);
    }

    if (root.contains("hardware") && root["hardware"].is_object()) {
        const auto& h = root["hardware"];
        settings_.tier_override = readOr<std::string>(h, "tier_override", settings_.tier_override);
        settings_.decode_backend = readOr<std::string>(h, "decode_backend", settings_.decode_backend);
        settings_.encode_backend = readOr<std::string>(h, "encode_backend", settings_.encode_backend);
        settings_.viewport_mode = readOr<std::string>(h, "viewport_mode", settings_.viewport_mode);
        settings_.ring_buffer_frames = readOr<int>(h, "ring_buffer_frames", settings_.ring_buffer_frames);
    }

    if (root.contains("media") && root["media"].is_object()) {
        const auto& m = root["media"];
        settings_.auto_proxy_enabled = readOr<bool>(m, "auto_proxy_enabled", settings_.auto_proxy_enabled);
        settings_.auto_proxy_policy = readOr<std::string>(m, "auto_proxy_policy", settings_.auto_proxy_policy);
        settings_.proxy_height = readOr<int>(m, "proxy_height", settings_.proxy_height);
        settings_.proxy_trigger_height = readOr<int>(m, "proxy_trigger_height", settings_.proxy_trigger_height);
        settings_.cache_dir_rel = readOr<std::string>(m, "cache_dir_rel", settings_.cache_dir_rel);
        settings_.max_cache_gb = readOr<double>(m, "max_cache_gb", settings_.max_cache_gb);
        settings_.auto_save_interval_min = readOr<int>(m, "auto_save_interval_min", settings_.auto_save_interval_min);
    }

    if (root.contains("tracking") && root["tracking"].is_object()) {
        const auto& t = root["tracking"];
        settings_.default_backend = readOr<std::string>(t, "default_backend", settings_.default_backend);
        settings_.default_tracker_algo = readOr<std::string>(t, "default_tracker_algo", settings_.default_tracker_algo);
        settings_.default_pitch_blueprint = readOr<std::string>(t, "default_pitch_blueprint", settings_.default_pitch_blueprint);
        settings_.default_turf_keying = readOr<bool>(t, "default_turf_keying", settings_.default_turf_keying);
        settings_.enable_directml_onnx = readOr<bool>(t, "enable_directml_onnx", settings_.enable_directml_onnx);
        settings_.onnx_execution_provider = readOr<std::string>(t, "onnx_execution_provider", settings_.onnx_execution_provider);
        settings_.custom_yolo_model_path = readOr<std::string>(t, "custom_yolo_model_path", settings_.custom_yolo_model_path);
        settings_.models_dir_rel = readOr<std::string>(t, "models_dir_rel", settings_.models_dir_rel);
    }

    if (root.contains("shortcuts") && root["shortcuts"].is_object()) {
        const auto& s = root["shortcuts"];
        settings_.active_coding_board = readOr<std::string>(s, "active_coding_board", settings_.active_coding_board);
        if (s.contains("bindings") && s["bindings"].is_object()) {
            for (const auto& [k, v] : s["bindings"].items()) {
                if (v.is_string()) {
                    settings_.bindings[k] = v.get<std::string>();
                }
            }
        }
    }

    if (root.contains("guided_tour") && root["guided_tour"].is_object()) {
        const auto& gt = root["guided_tour"];
        settings_.guided_tour.visible = readOr<bool>(gt, "visible", settings_.guided_tour.visible);
        settings_.guided_tour.collapsed = readOr<bool>(gt, "collapsed", settings_.guided_tour.collapsed);
        settings_.guided_tour.dismissed = readOr<bool>(gt, "dismissed", settings_.guided_tour.dismissed);
        if (gt.contains("steps_done") && gt["steps_done"].is_array()) {
            const auto& arr = gt["steps_done"];
            for (size_t i = 0; i < settings_.guided_tour.steps_done.size() && i < arr.size(); ++i) {
                if (arr[i].is_boolean()) {
                    settings_.guided_tour.steps_done[i] = arr[i].get<bool>();
                }
            }
        }
    }

    if (root.contains("window") && root["window"].is_object()) {
        const auto& w = root["window"];
        settings_.window.x = readOr<int>(w, "x", settings_.window.x);
        settings_.window.y = readOr<int>(w, "y", settings_.window.y);
        settings_.window.width = readOr<int>(w, "width", settings_.window.width);
        settings_.window.height = readOr<int>(w, "height", settings_.window.height);
        settings_.window.maximized = readOr<bool>(w, "maximized", settings_.window.maximized);
        settings_.dual_screen_monitor_index =
            readOr<int>(w, "dual_screen_monitor_index", settings_.dual_screen_monitor_index);
    }

    validate();
    return Result<void>::success();
}

Result<void> SettingsManager::save(const std::filesystem::path& path) const {
    StudioSettings validated = settings_;
    SettingsManager temp;
    temp.settings_ = validated;
    temp.validate();
    const auto& s = temp.settings_;

    json bindings_json = json::object();
    for (const auto& [k, v] : s.bindings) {
        bindings_json[k] = v;
    }

    json root = {
        {"schema_version", s.schema_version},
        {"general", {
            {"ui_language", s.ui_language},
            {"report_language", s.report_language},
            {"unit_system", s.unit_system},
            {"single_instance", s.single_instance},
            {"last_project_rel", s.last_project_rel},
            {"show_start_screen", s.show_start_screen},
            {"recent_projects", s.recent_projects}
        }},
        {"guided_tour", {
            {"visible", s.guided_tour.visible},
            {"collapsed", s.guided_tour.collapsed},
            {"dismissed", s.guided_tour.dismissed},
            {"steps_done", {
                s.guided_tour.steps_done[0],
                s.guided_tour.steps_done[1],
                s.guided_tour.steps_done[2],
                s.guided_tour.steps_done[3],
                s.guided_tour.steps_done[4]
            }}
        }},
        {"appearance", {
            {"theme", s.theme},
            {"accent", s.accent},
            {"ui_scale", s.ui_scale},
            {"reduced_effects_mode", s.reduced_effects_mode},
            {"auto_hide_transport", s.auto_hide_transport},
            {"default_stop_frame_sec", s.default_stop_frame_sec},
            {"default_auto_ducking", s.default_auto_ducking},
            {"default_duck_db", s.default_duck_db}
        }},
        {"hardware", {
            {"tier_override", s.tier_override},
            {"decode_backend", s.decode_backend},
            {"encode_backend", s.encode_backend},
            {"viewport_mode", s.viewport_mode},
            {"ring_buffer_frames", s.ring_buffer_frames}
        }},
        {"media", {
            {"auto_proxy_enabled", s.auto_proxy_enabled},
            {"auto_proxy_policy", s.auto_proxy_policy},
            {"proxy_height", s.proxy_height},
            {"proxy_trigger_height", s.proxy_trigger_height},
            {"cache_dir_rel", s.cache_dir_rel},
            {"max_cache_gb", s.max_cache_gb},
            {"auto_save_interval_min", s.auto_save_interval_min}
        }},
        {"tracking", {
            {"default_backend", s.default_backend},
            {"default_tracker_algo", s.default_tracker_algo},
            {"default_pitch_blueprint", s.default_pitch_blueprint},
            {"default_turf_keying", s.default_turf_keying},
            {"enable_directml_onnx", s.enable_directml_onnx},
            {"onnx_execution_provider", s.onnx_execution_provider},
            {"custom_yolo_model_path", s.custom_yolo_model_path},
            {"models_dir_rel", s.models_dir_rel}
        }},
        {"shortcuts", {
            {"active_coding_board", s.active_coding_board},
            {"bindings", bindings_json}
        }},
        {"window", {
            {"x", s.window.x},
            {"y", s.window.y},
            {"width", s.window.width},
            {"height", s.window.height},
            {"maximized", s.window.maximized},
            {"dual_screen_monitor_index", s.dual_screen_monitor_index}
        }}
    };

    return PortablePaths::atomicWriteText(path, root.dump(2) + "\n");
}

} // namespace replaylark
