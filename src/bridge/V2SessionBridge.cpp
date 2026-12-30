#include "bridge/V2SessionBridge.hpp"

#include "data/ProjectSession.hpp"
#include "media/MediaProbe.hpp"

#include <psapi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <sstream>

namespace replaylark::bridge {

namespace {

BOOL CALLBACK enumDisplayProc(HMONITOR hmon, HDC, LPRECT, LPARAM lparam) {
    auto* list = reinterpret_cast<std::vector<V2DisplayInfo>*>(lparam);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(MONITORINFOEXW);
    if (!GetMonitorInfoW(hmon, &mi)) {
        return TRUE;
    }

    V2DisplayInfo info;
    info.index = static_cast<int>(list->size());
    info.device_name = PortablePaths::wideToUtf8(mi.szDevice);
    info.x = mi.rcMonitor.left;
    info.y = mi.rcMonitor.top;
    info.width = mi.rcMonitor.right - mi.rcMonitor.left;
    info.height = mi.rcMonitor.bottom - mi.rcMonitor.top;
    info.is_primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
    info.name = "Display " + std::to_string(info.index + 1) + " (" +
                std::to_string(info.width) + "x" + std::to_string(info.height) +
                (info.is_primary ? ", Primary)" : ")");
    list->push_back(std::move(info));
    return TRUE;
}

double queryProcessRssMb() {
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        return static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
    }
    return 0.0;
}

} // namespace

V2SessionBridge::V2SessionBridge(
    const PortablePaths& paths,
    const HardwareCapabilities& hw_caps,
    V2HostCallbacks host_callbacks
)
    : paths_(paths),
      hw_caps_(hw_caps),
      host_cb_(std::move(host_callbacks)) {
    const auto load_res = settings_mgr_.load(paths_.settingsPath());
    if (!load_res.ok()) {
        settings_mgr_.resetToDefaults();
    }
}

V2SessionBridge::~V2SessionBridge() {
    project_db_.close();
}

std::vector<V2DisplayInfo> V2SessionBridge::enumerateDisplays() {
    std::vector<V2DisplayInfo> out;
    EnumDisplayMonitors(nullptr, nullptr, &enumDisplayProc, reinterpret_cast<LPARAM>(&out));
    return out;
}

nlohmann::json V2SessionBridge::settingsToJson() const {
    const StudioSettings& s = settings_mgr_.settings();
    nlohmann::json steps = nlohmann::json::array();
    for (bool done : s.guided_tour.steps_done) {
        steps.push_back(done);
    }
    return {
        {"ui_language", s.ui_language},
        {"report_language", s.report_language},
        {"unit_system", s.unit_system},
        {"show_start_screen", s.show_start_screen},
        {"theme", s.theme},
        {"accent", s.accent},
        {"ui_scale", s.ui_scale},
        {"density", ui_density_},
        {"tier_override", s.tier_override},
        {"decode_backend", s.decode_backend},
        {"encode_backend", s.encode_backend},
        {"ring_buffer_frames", s.ring_buffer_frames},
        {"auto_proxy_enabled", s.auto_proxy_enabled},
        {"auto_proxy_policy", s.auto_proxy_policy},
        {"proxy_height", s.proxy_height},
        {"max_cache_gb", s.max_cache_gb},
        {"default_backend", s.default_backend},
        {"default_tracker_algo", s.default_tracker_algo},
        {"default_pitch_blueprint", s.default_pitch_blueprint},
        {"default_turf_keying", s.default_turf_keying},
        {"enable_directml_onnx", s.enable_directml_onnx},
        {"onnx_execution_provider", s.onnx_execution_provider},
        {"active_coding_board", s.active_coding_board},
        {"bindings", s.bindings},
        {"dual_screen_monitor_index", s.dual_screen_monitor_index},
        {"dual_screen_borderless", s.dual_screen_borderless},
        {"guided_tour", {
            {"visible", s.guided_tour.visible},
            {"collapsed", s.guided_tour.collapsed},
            {"dismissed", s.guided_tour.dismissed},
            {"steps_done", steps}
        }}
    };
}

void V2SessionBridge::applySettingsFromJson(const nlohmann::json& j) {
    if (!j.is_object()) return;
    StudioSettings& s = settings_mgr_.mutableSettings();

    if (j.contains("ui_language") && j["ui_language"].is_string()) {
        s.ui_language = j["ui_language"].get<std::string>();
    }
    if (j.contains("report_language") && j["report_language"].is_string()) {
        s.report_language = j["report_language"].get<std::string>();
    }
    if (j.contains("unit_system") && j["unit_system"].is_string()) {
        s.unit_system = j["unit_system"].get<std::string>();
    }
    if (j.contains("show_start_screen") && j["show_start_screen"].is_boolean()) {
        s.show_start_screen = j["show_start_screen"].get<bool>();
    }
    if (j.contains("theme") && j["theme"].is_string()) {
        s.theme = j["theme"].get<std::string>();
    }
    if (j.contains("accent") && j["accent"].is_string()) {
        s.accent = j["accent"].get<std::string>();
    }
    if (j.contains("ui_scale") && j["ui_scale"].is_number()) {
        s.ui_scale = std::clamp(j["ui_scale"].get<double>(), 0.80, 1.50);
    }
    if (j.contains("density") && j["density"].is_string()) {
        const std::string d = j["density"].get<std::string>();
        ui_density_ = (d == "compact") ? "compact" : "comfortable";
    }
    if (j.contains("tier_override") && j["tier_override"].is_string()) {
        s.tier_override = j["tier_override"].get<std::string>();
    }
    if (j.contains("decode_backend") && j["decode_backend"].is_string()) {
        s.decode_backend = j["decode_backend"].get<std::string>();
    }
    if (j.contains("encode_backend") && j["encode_backend"].is_string()) {
        s.encode_backend = j["encode_backend"].get<std::string>();
    }
    if (j.contains("ring_buffer_frames") && j["ring_buffer_frames"].is_number_integer()) {
        s.ring_buffer_frames = j["ring_buffer_frames"].get<int>();
    }
    if (j.contains("auto_proxy_enabled") && j["auto_proxy_enabled"].is_boolean()) {
        s.auto_proxy_enabled = j["auto_proxy_enabled"].get<bool>();
    }
    if (j.contains("auto_proxy_policy") && j["auto_proxy_policy"].is_string()) {
        s.auto_proxy_policy = j["auto_proxy_policy"].get<std::string>();
    }
    if (j.contains("max_cache_gb") && j["max_cache_gb"].is_number()) {
        s.max_cache_gb = std::clamp(j["max_cache_gb"].get<double>(), 1.0, 200.0);
    }
    if (j.contains("default_tracker_algo") && j["default_tracker_algo"].is_string()) {
        s.default_tracker_algo = j["default_tracker_algo"].get<std::string>();
    }
    if (j.contains("default_pitch_blueprint") && j["default_pitch_blueprint"].is_string()) {
        s.default_pitch_blueprint = j["default_pitch_blueprint"].get<std::string>();
    }
    if (j.contains("default_turf_keying") && j["default_turf_keying"].is_boolean()) {
        s.default_turf_keying = j["default_turf_keying"].get<bool>();
    }
    if (j.contains("enable_directml_onnx") && j["enable_directml_onnx"].is_boolean()) {
        s.enable_directml_onnx = j["enable_directml_onnx"].get<bool>();
    }
    if (j.contains("onnx_execution_provider") && j["onnx_execution_provider"].is_string()) {
        s.onnx_execution_provider = j["onnx_execution_provider"].get<std::string>();
    }
    if (j.contains("dual_screen_monitor_index") && j["dual_screen_monitor_index"].is_number_integer()) {
        s.dual_screen_monitor_index = j["dual_screen_monitor_index"].get<int>();
    }
    if (j.contains("dual_screen_borderless") && j["dual_screen_borderless"].is_boolean()) {
        s.dual_screen_borderless = j["dual_screen_borderless"].get<bool>();
    }
    if (j.contains("bindings") && j["bindings"].is_object()) {
        for (auto it = j["bindings"].begin(); it != j["bindings"].end(); ++it) {
            if (it.value().is_string()) {
                s.bindings[it.key()] = it.value().get<std::string>();
            }
        }
    }
    if (j.contains("guided_tour") && j["guided_tour"].is_object()) {
        const auto& gt = j["guided_tour"];
        if (gt.contains("visible") && gt["visible"].is_boolean()) {
            s.guided_tour.visible = gt["visible"].get<bool>();
        }
        if (gt.contains("collapsed") && gt["collapsed"].is_boolean()) {
            s.guided_tour.collapsed = gt["collapsed"].get<bool>();
        }
        if (gt.contains("dismissed") && gt["dismissed"].is_boolean()) {
            s.guided_tour.dismissed = gt["dismissed"].get<bool>();
        }
        if (gt.contains("steps_done") && gt["steps_done"].is_array()) {
            for (size_t i = 0; i < 5 && i < gt["steps_done"].size(); ++i) {
                if (gt["steps_done"][i].is_boolean()) {
                    s.guided_tour.steps_done[i] = gt["steps_done"][i].get<bool>();
                }
            }
        }
    }

    settings_mgr_.validate();
}

nlohmann::json V2SessionBridge::activeProjectToJson() const {
    if (!active_project_.has_value()) {
        return nullptr;
    }
    const auto& p = *active_project_;
    return {
        {"id", p.id},
        {"name", p.name},
        {"projectDir", p.project_dir},
        {"dbPath", p.db_path},
        {"mediaPath", p.media_path},
        {"mediaName", p.media_name},
        {"mediaWidth", p.media_width},
        {"mediaHeight", p.media_height},
        {"durationMs", p.duration_ms},
        {"fps", p.fps},
        {"clipCount", p.clip_count},
        {"isDemo", p.is_demo}
    };
}

nlohmann::json V2SessionBridge::recentProjectsToJson() const {
    nlohmann::json arr = nlohmann::json::array();
    std::error_code ec;
    for (const auto& dir_utf8 : settings_mgr_.settings().recent_projects) {
        const std::filesystem::path dir_path(PortablePaths::utf8ToWide(dir_utf8));
        const std::filesystem::path db_path =
            (dir_path.extension() == L".db") ? dir_path : (dir_path / L"project.db");
        const bool exists = std::filesystem::exists(db_path, ec);
        std::string name = PortablePaths::wideToUtf8(
            (dir_path.extension() == L".db" ? dir_path.parent_path() : dir_path).filename().wstring()
        );
        if (name.empty()) {
            name = dir_utf8;
        }
        arr.push_back({
            {"path", dir_utf8},
            {"name", name},
            {"dbExists", exists}
        });
    }
    return arr;
}

std::optional<std::filesystem::path> V2SessionBridge::showWin32OpenFileDialog(
    HWND owner,
    const wchar_t* title,
    const wchar_t* filter_label,
    const wchar_t* filter_spec
) {
    Microsoft::WRL::ComPtr<IFileOpenDialog> dlg;
    HRESULT hr = CoCreateInstance(
        CLSID_FileOpenDialog,
        nullptr,
        CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&dlg)
    );
    if (FAILED(hr) || !dlg) {
        return std::nullopt;
    }

    dlg->SetTitle(title);
    COMDLG_FILTERSPEC spec[] = {
        {filter_label, filter_spec},
        {L"All Files (*.*)", L"*.*"}
    };
    dlg->SetFileTypes(2, spec);
    dlg->SetFileTypeIndex(1);

    DWORD opts = 0;
    if (SUCCEEDED(dlg->GetOptions(&opts))) {
        dlg->SetOptions(opts | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST);
    }

    hr = dlg->Show(owner);
    if (FAILED(hr)) {
        return std::nullopt;
    }

    Microsoft::WRL::ComPtr<IShellItem> item;
    if (FAILED(dlg->GetResult(&item)) || !item) {
        return std::nullopt;
    }

    PWSTR file_path = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &file_path)) || !file_path) {
        return std::nullopt;
    }

    std::filesystem::path result(file_path);
    CoTaskMemFree(file_path);
    return result;
}

RpcResult V2SessionBridge::openProjectInternal(const std::filesystem::path& db_or_dir_path) {
    std::filesystem::path project_dir = db_or_dir_path;
    if (project_dir.extension() == L".db") {
        project_dir = project_dir.parent_path();
    }

    project_db_.close();
    const auto sess_res = ProjectSession::openExistingProject(project_db_, project_dir);
    if (!sess_res.ok()) {
        return RpcResult::failure("PROJECT_OPEN_FAILED", sess_res.error().message);
    }

    const auto& sess = sess_res.value();
    ActiveProjectSummary summary;
    summary.id = sess.project_id;
    summary.name = sess.project_name.empty()
        ? PortablePaths::wideToUtf8(sess.project_dir.filename().wstring())
        : sess.project_name;
    summary.project_dir = PortablePaths::wideToUtf8(sess.project_dir.wstring());
    summary.db_path = PortablePaths::wideToUtf8(sess.db_path.wstring());
    summary.clip_count = static_cast<int>(sess.clips.size());
    summary.is_demo = (summary.id == "demo_session");

    if (sess.primary_media.has_value()) {
        summary.media_name = sess.primary_media->display_name;
        summary.media_path = PortablePaths::wideToUtf8(sess.resolved_media_path.wstring());
        summary.media_width = sess.primary_media->width;
        summary.media_height = sess.primary_media->height;
        summary.duration_ms = sess.primary_media->duration_ms;
        summary.fps = (sess.primary_media->fps_den > 0)
            ? static_cast<double>(sess.primary_media->fps_num) / static_cast<double>(sess.primary_media->fps_den)
            : 30.0;
    }

    active_project_ = summary;
    loadBroadcastVisualsFromDbLocked();
    settings_mgr_.addRecentProject(summary.project_dir);
    (void)settings_mgr_.save(paths_.settingsPath());

    return RpcResult::success({
        {"activeProject", activeProjectToJson()},
        {"recentProjects", recentProjectsToJson()}
    });
}

RpcResult V2SessionBridge::createProjectInternal(
    const std::string& title,
    const std::filesystem::path& video_path
) {
    const std::string clean_title = title.empty() ? "Untitled Match" : title;
    const std::filesystem::path boards_dir = paths_.assetsDir() / L"templates" / L"coding_boards";

    project_db_.close();
    if (!video_path.empty()) {
        const auto sess_res = ProjectSession::createMatchProject(
            project_db_,
            paths_.projectsDir(),
            clean_title,
            video_path,
            boards_dir,
            "Pro_Tactical.json"
        );
        if (!sess_res.ok()) {
            return RpcResult::failure("PROJECT_CREATE_FAILED", sess_res.error().message);
        }
        return openProjectInternal(sess_res.value().project_dir);
    }

    const std::wstring safe_dir = PortablePaths::sanitizeNtfsFilename(PortablePaths::utf8ToWide(clean_title));
    const std::filesystem::path proj_dir = paths_.projectsDir() / (safe_dir.empty() ? L"untitled_match" : safe_dir);
    const auto open_res = project_db_.open(proj_dir);
    if (!open_res.ok()) {
        return RpcResult::failure("PROJECT_CREATE_FAILED", open_res.error().message);
    }
    const auto create_res = project_db_.createProject(
        PortablePaths::wideToUtf8(proj_dir.filename().wstring()),
        clean_title
    );
    if (!create_res.ok()) {
        return RpcResult::failure("PROJECT_CREATE_FAILED", create_res.error().message);
    }
    return openProjectInternal(proj_dir);
}

RpcResult V2SessionBridge::openDemo3DInternal() {
    const std::filesystem::path demo_dir = paths_.assetsDir() / L"demo";
    const std::filesystem::path demo_mp4 = demo_dir / L"replaylark_demo_pitch.mp4";
    const std::filesystem::path demo_preset = demo_dir / L"demo_preset.json";
    const std::filesystem::path boards_dir = paths_.assetsDir() / L"templates" / L"coding_boards";

    std::error_code ec;
    if (!std::filesystem::exists(demo_mp4, ec)) {
        return RpcResult::failure("DEMO_ASSET_MISSING", "Demo asset replaylark_demo_pitch.mp4 not found in assets/demo/");
    }

    project_db_.close();
    const std::filesystem::path demo_proj_parent = paths_.dataDir();
    const std::filesystem::path demo_proj_dir = demo_proj_parent / L"demo_session";
    std::filesystem::remove_all(demo_proj_dir, ec);

    const auto sess_res = ProjectSession::createMatchProject(
        project_db_,
        demo_proj_parent,
        "demo_session",
        demo_mp4,
        boards_dir,
        "Pro_Tactical.json"
    );
    if (!sess_res.ok()) {
        return RpcResult::failure("DEMO_CREATE_FAILED", sess_res.error().message);
    }

    const auto& sess = sess_res.value();
    const std::string media_id = sess.primary_media.has_value() ? sess.primary_media->id : std::string{};
    int inserted_clips = 0;

    // Seed sample clips & pre-calibrated 3D turf/homography scene from demo_preset.json
    std::ifstream ifs(demo_preset, std::ios::binary);
    if (ifs.is_open() && !media_id.empty()) {
        try {
            std::ostringstream ss;
            ss << ifs.rdbuf();
            const nlohmann::json preset = nlohmann::json::parse(ss.str());
            if (preset.contains("sample_clips") && preset["sample_clips"].is_array()) {
                int idx = 1;
                for (const auto& cj : preset["sample_clips"]) {
                    TaggedClipRow row;
                    row.id = "demo_clip_" + std::to_string(idx++);
                    row.media_id = media_id;
                    row.category_id = cj.value("group_name", "Attack");
                    row.event_code = cj.value("label", "Clip");
                    row.label = cj.value("label", "Clip");
                    row.start_ms = cj.value("start_ms", int64_t{0});
                    row.end_ms = cj.value("end_ms", int64_t{4000});
                    row.player_label = cj.value("player_label", "");
                    row.notes = cj.value("notes", "");
                    row.color_hex = "#5B4CE6";
                    row.created_at_utc = ProjectDatabase::utcNowIso8601();
                    row.updated_at_utc = row.created_at_utc;
                    if (project_db_.insertClip(row).ok()) {
                        ++inserted_clips;
                    }
                }
            }
        } catch (...) {
            // Keep demo session usable even if preset JSON is missing optional keys
        }
    }

    ActiveProjectSummary summary;
    summary.id = "demo_session";
    summary.name = "Interactive 3D Tactical Demo";
    summary.project_dir = PortablePaths::wideToUtf8(sess.project_dir.wstring());
    summary.db_path = PortablePaths::wideToUtf8(sess.db_path.wstring());
    summary.clip_count = inserted_clips;
    summary.is_demo = true;
    if (sess.primary_media.has_value()) {
        summary.media_name = sess.primary_media->display_name;
        summary.media_path = PortablePaths::wideToUtf8(demo_mp4.wstring());
        summary.media_width = sess.primary_media->width;
        summary.media_height = sess.primary_media->height;
        summary.duration_ms = sess.primary_media->duration_ms;
        summary.fps = (sess.primary_media->fps_den > 0)
            ? static_cast<double>(sess.primary_media->fps_num) / static_cast<double>(sess.primary_media->fps_den)
            : 30.0;
    }

    active_project_ = summary;
    return RpcResult::success({
        {"activeProject", activeProjectToJson()},
        {"recentProjects", recentProjectsToJson()}
    });
}

void V2SessionBridge::registerMethods(RpcDispatcher& dispatcher) {
    // -----------------------------------------------------------------------
    // system.*
    // -----------------------------------------------------------------------
    dispatcher.registerMethod("system.getBootstrap", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        const bool force_cpu = host_cb_.is_force_cpu ? host_cb_.is_force_cpu() : false;
        const int effective_tier = force_cpu ? 0 : static_cast<int>(hw_caps_.tier);
        return RpcResult::success({
            {"appVersion", "2.0.0"},
            {"hardwareTier", effective_tier},
            {"gpuName", hw_caps_.selected_gpu.name},
            {"vramMb", hw_caps_.selected_gpu.dedicated_vram_mb},
            {"ramMb", hw_caps_.total_ram_mb},
            {"viewportMode", host_cb_.get_viewport_mode ? host_cb_.get_viewport_mode() : "direct_composition"},
            {"reducedEffectsDefault", effective_tier == 0},
            {"settings", settingsToJson()},
            {"activeProject", activeProjectToJson()},
            {"recentProjects", recentProjectsToJson()},
            {"webview2Version", host_cb_.get_webview2_version ? host_cb_.get_webview2_version() : ""},
            {"dataDir", PortablePaths::wideToUtf8(paths_.dataDir().wstring())},
            {"logsDir", PortablePaths::wideToUtf8(paths_.logsDir().wstring())}
        });
    });

    dispatcher.registerMethod("system.getDiagnostics", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        const double fps = host_cb_.get_live_fps ? host_cb_.get_live_fps() : 60.0;
        const double frame_ms = (fps > 0.1) ? (1000.0 / fps) : 16.67;
        std::error_code ec;
        const bool has_yolo = std::filesystem::exists(paths_.modelsDir() / L"yolo11n_football.onnx", ec);
        const bool has_pitch_kp = std::filesystem::exists(paths_.modelsDir() / L"pitch_keypoints_lite.onnx", ec);

        return RpcResult::success({
            {"fps", fps},
            {"frameTimeMs", frame_ms},
            {"gpuName", hw_caps_.selected_gpu.name},
            {"vramMb", hw_caps_.selected_gpu.dedicated_vram_mb},
            {"totalRamMb", hw_caps_.total_ram_mb},
            {"processRssMb", queryProcessRssMb()},
            {"decodeBackend", hw_caps_.defaults.decoder_mode},
            {"encodeBackend", hw_caps_.defaults.encoder_mode},
            {"storageMode", paths_.isPortable() ? "Portable" : "AppData Fallback"},
            {"viewportMode", host_cb_.get_viewport_mode ? host_cb_.get_viewport_mode() : "direct_composition"},
            {"onnxModels", {
                {"yolo11n_football.onnx", has_yolo},
                {"pitch_keypoints_lite.onnx", has_pitch_kp}
            }}
        });
    });

    dispatcher.registerMethod("system.runQuickSystemTest", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        nlohmann::json checks = nlohmann::json::array();
        bool all_pass = true;

        // 1. Hardware adapter check
        const bool gpu_ok = !hw_caps_.selected_gpu.name.empty();
        checks.push_back({
            {"name", "DXGI Hardware Probe"},
            {"status", gpu_ok ? "PASS" : "WARN"},
            {"detail", hw_caps_.selected_gpu.name + " (Tier " + std::to_string(static_cast<int>(hw_caps_.tier)) + ")"}
        });

        // 2. Writable storage check
        const bool dir_ok = PortablePaths::probeDirectoryWritable(paths_.dataDir());
        all_pass = all_pass && dir_ok;
        checks.push_back({
            {"name", "Storage Write Check"},
            {"status", dir_ok ? "PASS" : "FAIL"},
            {"detail", paths_.isPortable() ? "Portable data directory writable" : "LocalAppData fallback writable"}
        });

        // 3. Demo media probe sanity check (verifies FFmpeg DLLs)
        const auto demo_mp4 = paths_.assetsDir() / L"demo" / L"replaylark_demo_pitch.mp4";
        std::error_code ec;
        if (std::filesystem::exists(demo_mp4, ec)) {
            const auto probe_res = media::MediaProbe::probe(demo_mp4);
            const bool media_ok = probe_res.ok();
            all_pass = all_pass && media_ok;
            checks.push_back({
                {"name", "FFmpeg MediaProbe"},
                {"status", media_ok ? "PASS" : "FAIL"},
                {"detail", media_ok
                    ? (probe_res.value().video_codec + " " + std::to_string(probe_res.value().width) + "x" + std::to_string(probe_res.value().height))
                    : probe_res.error().message}
            });
        } else {
            checks.push_back({
                {"name", "FFmpeg MediaProbe"},
                {"status", "PASS"},
                {"detail", "Demo clip optional; FFmpeg runtime linked"}
            });
        }

        return RpcResult::success({
            {"passed", all_pass},
            {"checks", checks}
        });
    });

    dispatcher.registerMethod("system.openLogsFolder", [this](const nlohmann::json&) {
        std::error_code ec;
        std::filesystem::create_directories(paths_.logsDir(), ec);
        ShellExecuteW(nullptr, L"open", paths_.logsDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return RpcResult::success({{"opened", true}});
    });

    dispatcher.registerMethod("system.openDataFolder", [this](const nlohmann::json&) {
        std::error_code ec;
        std::filesystem::create_directories(paths_.dataDir(), ec);
        ShellExecuteW(nullptr, L"open", paths_.dataDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return RpcResult::success({{"opened", true}});
    });

    // -----------------------------------------------------------------------
    // settings.*
    // -----------------------------------------------------------------------
    dispatcher.registerMethod("settings.get", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        return RpcResult::success(settingsToJson());
    });

    dispatcher.registerMethod("settings.save", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const nlohmann::json& patch = params.contains("settings") ? params["settings"] : params;
        applySettingsFromJson(patch);
        const auto save_res = settings_mgr_.save(paths_.settingsPath());
        if (!save_res.ok()) {
            return RpcResult::failure("SETTINGS_SAVE_FAILED", save_res.error().message);
        }
        return RpcResult::success(settingsToJson());
    });

    dispatcher.registerMethod("settings.resetTab", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string tab = params.value("tab", std::string{"all"});
        StudioSettings& s = settings_mgr_.mutableSettings();
        StudioSettings def;

        if (tab == "appearance") {
            s.theme = def.theme;
            s.accent = def.accent;
            s.ui_scale = def.ui_scale;
            ui_density_ = "comfortable";
        } else if (tab == "language") {
            // Strict contract: Language tab reset MUST reset both UI and report languages to "en"
            s.ui_language = "en";
            s.report_language = "en";
            s.unit_system = def.unit_system;
        } else if (tab == "hardware") {
            s.tier_override = def.tier_override;
            s.decode_backend = def.decode_backend;
            s.encode_backend = def.encode_backend;
            s.ring_buffer_frames = def.ring_buffer_frames;
            s.dual_screen_monitor_index = def.dual_screen_monitor_index;
            s.dual_screen_borderless = def.dual_screen_borderless;
        } else if (tab == "tracking") {
            s.default_backend = def.default_backend;
            s.default_tracker_algo = def.default_tracker_algo;
            s.default_pitch_blueprint = def.default_pitch_blueprint;
            s.default_turf_keying = def.default_turf_keying;
            s.enable_directml_onnx = def.enable_directml_onnx;
            s.onnx_execution_provider = def.onnx_execution_provider;
        } else if (tab == "shortcuts") {
            s.active_coding_board = def.active_coding_board;
            s.bindings = def.bindings;
        } else if (tab == "storage") {
            s.auto_proxy_enabled = def.auto_proxy_enabled;
            s.auto_proxy_policy = def.auto_proxy_policy;
            s.proxy_height = def.proxy_height;
            s.max_cache_gb = def.max_cache_gb;
        } else {
            settings_mgr_.resetToDefaults();
            ui_density_ = "comfortable";
        }

        settings_mgr_.validate();
        (void)settings_mgr_.save(paths_.settingsPath());
        return RpcResult::success(settingsToJson());
    });

    dispatcher.registerMethod("settings.clearCache", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        const uint64_t freed = PortablePaths::clearCacheDirectory(paths_.cacheDir());
        return RpcResult::success({{"freedBytes", freed}});
    });

    dispatcher.registerMethod("settings.listDisplays", [](const nlohmann::json&) {
        const auto displays = enumerateDisplays();
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& d : displays) {
            arr.push_back({
                {"index", d.index},
                {"name", d.name},
                {"deviceName", d.device_name},
                {"x", d.x},
                {"y", d.y},
                {"width", d.width},
                {"height", d.height},
                {"isPrimary", d.is_primary}
            });
        }
        return RpcResult::success({{"displays", arr}});
    });

    dispatcher.registerMethod("settings.testPresenterWindow", [this](const nlohmann::json&) {
        if (host_cb_.toggle_presenter) {
            host_cb_.toggle_presenter();
        }
        if (host_cb_.get_presenter_state) {
            return RpcResult::success(host_cb_.get_presenter_state());
        }
        return RpcResult::success({{"open", false}});
    });

    // -----------------------------------------------------------------------
    // project.* & media.*
    // -----------------------------------------------------------------------
    dispatcher.registerMethod("project.listRecent", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        return RpcResult::success({{"recentProjects", recentProjectsToJson()}});
    });

    dispatcher.registerMethod("project.removeRecent", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string path = params.value("path", std::string{});
        if (!path.empty()) {
            settings_mgr_.removeRecentProject(path);
            (void)settings_mgr_.save(paths_.settingsPath());
        }
        return RpcResult::success({{"recentProjects", recentProjectsToJson()}});
    });

    dispatcher.registerMethod("project.create", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string title = params.value("title", std::string{"Untitled Match"});
        const std::string video_utf8 = params.value("videoPath", std::string{});
        const std::filesystem::path video_path =
            video_utf8.empty() ? std::filesystem::path{} : std::filesystem::path(PortablePaths::utf8ToWide(video_utf8));
        return createProjectInternal(title, video_path);
    });

    dispatcher.registerMethod("project.open", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string path_utf8 = params.value("path", std::string{});
        if (path_utf8.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "project.open requires 'path'");
        }
        return openProjectInternal(std::filesystem::path(PortablePaths::utf8ToWide(path_utf8)));
    });

    dispatcher.registerMethod("project.openDialog", [this](const nlohmann::json&) {
        const HWND owner = host_cb_.get_host_hwnd ? host_cb_.get_host_hwnd() : nullptr;
        const auto picked = showWin32OpenFileDialog(
            owner,
            L"Open Replaylark Project",
            L"Replaylark Project (*.db)",
            L"*.db"
        );
        if (!picked.has_value()) {
            return RpcResult::success({{"canceled", true}});
        }
        std::lock_guard<std::mutex> lock(mutex_);
        RpcResult res = openProjectInternal(*picked);
        if (res.ok) {
            res.payload["canceled"] = false;
        }
        return res;
    });

    dispatcher.registerMethod("project.openDemo3D", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        return openDemo3DInternal();
    });

    dispatcher.registerMethod("project.save", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        (void)settings_mgr_.save(paths_.settingsPath());
        if (project_db_.isOpen()) {
            (void)project_db_.updateProjectMeta("last_saved_utc", ProjectDatabase::utcNowIso8601());
        }
        return RpcResult::success({{"saved", true}});
    });

    dispatcher.registerMethod("project.close", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        project_db_.close();
        active_project_.reset();
        return RpcResult::success({{"closed", true}});
    });

    dispatcher.registerMethod("media.importDialog", [this](const nlohmann::json& params) {
        const HWND owner = host_cb_.get_host_hwnd ? host_cb_.get_host_hwnd() : nullptr;
        const auto picked = showWin32OpenFileDialog(
            owner,
            L"Import Match Video",
            L"Video Files (*.mp4;*.mkv;*.mov;*.avi;*.ts;*.m2ts;*.mxf;*.webm)",
            L"*.mp4;*.mkv;*.mov;*.avi;*.ts;*.m2ts;*.mxf;*.webm"
        );
        if (!picked.has_value()) {
            return RpcResult::success({{"canceled", true}});
        }

        const auto probe_res = media::MediaProbe::probe(*picked);
        if (!probe_res.ok()) {
            return RpcResult::failure("MEDIA_PROBE_FAILED", probe_res.error().message);
        }

        const auto& mi = probe_res.value();
        nlohmann::json out = {
            {"canceled", false},
            {"path", PortablePaths::wideToUtf8(picked->wstring())},
            {"metadata", {
                {"container", mi.container_format},
                {"videoCodec", mi.video_codec},
                {"audioCodec", mi.audio_codec},
                {"width", mi.width},
                {"height", mi.height},
                {"fps", mi.fps()},
                {"durationMs", mi.duration_ms},
                {"hasAudio", mi.has_audio},
                {"fileSizeBytes", mi.file_size_bytes}
            }}
        };

        if (params.value("autoCreateProject", true)) {
            std::lock_guard<std::mutex> lock(mutex_);
            const std::string stem = PortablePaths::wideToUtf8(picked->stem().wstring());
            const auto proj_res = createProjectInternal(stem, *picked);
            if (proj_res.ok) {
                out["activeProject"] = proj_res.payload["activeProject"];
                out["recentProjects"] = proj_res.payload["recentProjects"];
            }
        }
        return RpcResult::success(std::move(out));
    });

    dispatcher.registerMethod("media.importPath", [this](const nlohmann::json& params) {
        const std::string path_utf8 = params.value("path", std::string{});
        if (path_utf8.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "media.importPath requires 'path'");
        }
        const std::filesystem::path video_path(PortablePaths::utf8ToWide(path_utf8));
        const auto probe_res = media::MediaProbe::probe(video_path);
        if (!probe_res.ok()) {
            return RpcResult::failure("MEDIA_PROBE_FAILED", probe_res.error().message);
        }

        const auto& mi = probe_res.value();
        nlohmann::json out = {
            {"path", path_utf8},
            {"metadata", {
                {"container", mi.container_format},
                {"videoCodec", mi.video_codec},
                {"audioCodec", mi.audio_codec},
                {"width", mi.width},
                {"height", mi.height},
                {"fps", mi.fps()},
                {"durationMs", mi.duration_ms},
                {"hasAudio", mi.has_audio},
                {"fileSizeBytes", mi.file_size_bytes}
            }}
        };

        if (params.value("autoCreateProject", true)) {
            std::lock_guard<std::mutex> lock(mutex_);
            const std::string stem = PortablePaths::wideToUtf8(video_path.stem().wstring());
            const auto proj_res = createProjectInternal(stem, video_path);
            if (proj_res.ok) {
                out["activeProject"] = proj_res.payload["activeProject"];
                out["recentProjects"] = proj_res.payload["recentProjects"];
            }
        }
        return RpcResult::success(std::move(out));
    });

    // -----------------------------------------------------------------------
    // presenter.*
    // -----------------------------------------------------------------------
    dispatcher.registerMethod("presenter.toggle", [this](const nlohmann::json&) {
        if (host_cb_.toggle_presenter) {
            host_cb_.toggle_presenter();
        }
        if (host_cb_.get_presenter_state) {
            return RpcResult::success(host_cb_.get_presenter_state());
        }
        return RpcResult::success({{"open", false}});
    });

    dispatcher.registerMethod("presenter.getState", [this](const nlohmann::json&) {
        if (host_cb_.get_presenter_state) {
            return RpcResult::success(host_cb_.get_presenter_state());
        }
        return RpcResult::success({{"open", false}});
    });

    // -----------------------------------------------------------------------
    // visuals.* (Phase 2A: Scene Dimming, Magnifier, Transitions, Lower-Third, Watermark)
    // -----------------------------------------------------------------------
    dispatcher.registerMethod("visuals.getDimming", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        return RpcResult::success(dimming_state_.toJson());
    });

    dispatcher.registerMethod("visuals.setDimming", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (params.is_object()) {
            if (params.contains("enabled") && params["enabled"].is_boolean()) {
                dimming_state_.enabled = params["enabled"].get<bool>();
            }
            if (params.contains("opacity") && params["opacity"].is_number()) {
                dimming_state_.opacity = params["opacity"].get<float>();
            }
            if (params.contains("feather_px") && params["feather_px"].is_number()) {
                dimming_state_.feather_px = params["feather_px"].get<float>();
            }
            dimming_state_.clamp();
            persistBroadcastVisualsToDbLocked();
        }
        return RpcResult::success(dimming_state_.toJson());
    });

    dispatcher.registerMethod("visuals.listMagnifiers", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& m : magnifiers_state_) {
            arr.push_back(m.toJson());
        }
        return RpcResult::success({{"magnifiers", arr}});
    });

    dispatcher.registerMethod("visuals.upsertMagnifier", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!params.is_object()) {
            return RpcResult::failure("INVALID_PARAMS", "visuals.upsertMagnifier expects an object");
        }
        telestration::MagnifierObject mag;
        mag.id = params.value("id", std::string{});
        if (mag.id.empty()) {
            mag.id = "mag_" + std::to_string(magnifiers_state_.size() + 1);
        }
        mag.start_offset_ms = params.value("start_offset_ms", int64_t{0});
        mag.duration_ms = params.value("duration_ms", int64_t{4000});
        mag.is_visible = params.value("is_visible", true);
        const nlohmann::json& geom = params.contains("geometry") && params["geometry"].is_object()
            ? params["geometry"]
            : params;
        (void)mag.deserializeGeometry(geom);
        mag.clampProperties();

        auto it = std::find_if(
            magnifiers_state_.begin(),
            magnifiers_state_.end(),
            [&](const telestration::MagnifierObject& existing) { return existing.id == mag.id; }
        );
        if (it != magnifiers_state_.end()) {
            *it = mag;
        } else {
            magnifiers_state_.push_back(mag);
        }
        persistBroadcastVisualsToDbLocked();
        return RpcResult::success({{"magnifier", mag.toJson()}});
    });

    dispatcher.registerMethod("visuals.removeMagnifier", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string id = params.value("id", std::string{});
        const auto prev = magnifiers_state_.size();
        magnifiers_state_.erase(
            std::remove_if(
                magnifiers_state_.begin(),
                magnifiers_state_.end(),
                [&](const telestration::MagnifierObject& m) { return m.id == id; }
            ),
            magnifiers_state_.end()
        );
        const bool removed = magnifiers_state_.size() != prev;
        if (removed) {
            persistBroadcastVisualsToDbLocked();
        }
        return RpcResult::success({{"removed", removed}});
    });

    dispatcher.registerMethod("visuals.getTransitions", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string strip_id = params.value("stripId", std::string{});
        if (!strip_id.empty()) {
            const auto it = transitions_state_.find(strip_id);
            if (it != transitions_state_.end()) {
                return RpcResult::success({
                    {"stripId", strip_id},
                    {"transitionIn", it->second.first.toJson()},
                    {"transitionOut", it->second.second.toJson()}
                });
            }
            return RpcResult::success({
                {"stripId", strip_id},
                {"transitionIn", timeline::TransitionSpec{}.toJson()},
                {"transitionOut", timeline::TransitionSpec{}.toJson()}
            });
        }
        nlohmann::json map_j = nlohmann::json::object();
        for (const auto& [sid, pair] : transitions_state_) {
            map_j[sid] = {
                {"transitionIn", pair.first.toJson()},
                {"transitionOut", pair.second.toJson()}
            };
        }
        return RpcResult::success({{"transitions", map_j}});
    });

    dispatcher.registerMethod("visuals.setTransition", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string strip_id = params.value("stripId", std::string{});
        if (strip_id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "visuals.setTransition requires 'stripId'");
        }
        auto& entry = transitions_state_[strip_id];
        if (params.contains("transitionIn") && params["transitionIn"].is_object()) {
            entry.first = timeline::TransitionSpec::fromJson(params["transitionIn"]);
        }
        if (params.contains("transitionOut") && params["transitionOut"].is_object()) {
            entry.second = timeline::TransitionSpec::fromJson(params["transitionOut"]);
        }
        persistBroadcastVisualsToDbLocked();
        return RpcResult::success({
            {"stripId", strip_id},
            {"transitionIn", entry.first.toJson()},
            {"transitionOut", entry.second.toJson()}
        });
    });

    dispatcher.registerMethod("visuals.listLowerThirds", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& lt : lower_thirds_state_) {
            arr.push_back(lt.toJson());
        }
        return RpcResult::success({{"lowerThirds", arr}});
    });

    dispatcher.registerMethod("visuals.upsertLowerThird", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!params.is_object()) {
            return RpcResult::failure("INVALID_PARAMS", "visuals.upsertLowerThird expects an object");
        }
        timeline::LowerThirdSpec lt = timeline::LowerThirdSpec::fromJson(params);
        if (lt.id.empty()) {
            lt.id = "lt_" + std::to_string(lower_thirds_state_.size() + 1);
        }
        auto it = std::find_if(
            lower_thirds_state_.begin(),
            lower_thirds_state_.end(),
            [&](const timeline::LowerThirdSpec& existing) { return existing.id == lt.id; }
        );
        if (it != lower_thirds_state_.end()) {
            *it = lt;
        } else {
            lower_thirds_state_.push_back(lt);
        }
        persistBroadcastVisualsToDbLocked();
        return RpcResult::success({{"lowerThird", lt.toJson()}});
    });

    dispatcher.registerMethod("visuals.removeLowerThird", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string id = params.value("id", std::string{});
        const auto prev = lower_thirds_state_.size();
        lower_thirds_state_.erase(
            std::remove_if(
                lower_thirds_state_.begin(),
                lower_thirds_state_.end(),
                [&](const timeline::LowerThirdSpec& lt) { return lt.id == id; }
            ),
            lower_thirds_state_.end()
        );
        const bool removed = lower_thirds_state_.size() != prev;
        if (removed) {
            persistBroadcastVisualsToDbLocked();
        }
        return RpcResult::success({{"removed", removed}});
    });

    dispatcher.registerMethod("visuals.getWatermark", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        return RpcResult::success(watermark_state_.toJson());
    });

    dispatcher.registerMethod("visuals.setWatermark", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (params.is_object()) {
            watermark_state_ = timeline::ProjectWatermark::fromJson(params);
            watermark_state_.clamp();
            persistBroadcastVisualsToDbLocked();
        }
        return RpcResult::success(watermark_state_.toJson());
    });
}

nlohmann::json V2SessionBridge::broadcastVisualsToJson() const {
    nlohmann::json mags = nlohmann::json::array();
    for (const auto& m : magnifiers_state_) {
        mags.push_back(m.toJson());
    }
    nlohmann::json trans = nlohmann::json::object();
    for (const auto& [sid, pair] : transitions_state_) {
        trans[sid] = {
            {"transitionIn", pair.first.toJson()},
            {"transitionOut", pair.second.toJson()}
        };
    }
    nlohmann::json lts = nlohmann::json::array();
    for (const auto& lt : lower_thirds_state_) {
        lts.push_back(lt.toJson());
    }
    return nlohmann::json{
        {"dimming", dimming_state_.toJson()},
        {"magnifiers", std::move(mags)},
        {"transitions", std::move(trans)},
        {"lower_thirds", std::move(lts)},
        {"watermark", watermark_state_.toJson()}
    };
}

void V2SessionBridge::loadBroadcastVisualsFromDbLocked() {
    dimming_state_ = telestration::SceneDimmingParams{};
    magnifiers_state_.clear();
    transitions_state_.clear();
    lower_thirds_state_.clear();
    watermark_state_ = timeline::ProjectWatermark{};

    if (!project_db_.isOpen()) {
        return;
    }
    const auto meta_res = project_db_.loadProjectMeta();
    if (!meta_res.ok()) {
        return;
    }
    const auto it = meta_res.value().find("v2_broadcast_visuals");
    if (it == meta_res.value().end() || it->second.empty()) {
        return;
    }
    const auto parsed = nlohmann::json::parse(it->second, nullptr, false);
    if (!parsed.is_object()) {
        return;
    }
    if (parsed.contains("dimming") && parsed["dimming"].is_object()) {
        dimming_state_ = telestration::SceneDimmingParams::fromJson(parsed["dimming"]);
    }
    if (parsed.contains("magnifiers") && parsed["magnifiers"].is_array()) {
        for (const auto& mj : parsed["magnifiers"]) {
            if (auto obj = telestration::GraphicObject::fromJson(mj)) {
                if (obj->object_type == telestration::GraphicObjectType::Magnifier) {
                    magnifiers_state_.push_back(*static_cast<const telestration::MagnifierObject*>(obj.get()));
                }
            }
        }
    }
    if (parsed.contains("transitions") && parsed["transitions"].is_object()) {
        for (auto tit = parsed["transitions"].begin(); tit != parsed["transitions"].end(); ++tit) {
            if (tit.value().is_object()) {
                timeline::TransitionSpec tin;
                timeline::TransitionSpec tout;
                if (tit.value().contains("transitionIn")) {
                    tin = timeline::TransitionSpec::fromJson(tit.value()["transitionIn"]);
                }
                if (tit.value().contains("transitionOut")) {
                    tout = timeline::TransitionSpec::fromJson(tit.value()["transitionOut"]);
                }
                transitions_state_[tit.key()] = {tin, tout};
            }
        }
    }
    if (parsed.contains("lower_thirds") && parsed["lower_thirds"].is_array()) {
        for (const auto& lj : parsed["lower_thirds"]) {
            if (lj.is_object()) {
                lower_thirds_state_.push_back(timeline::LowerThirdSpec::fromJson(lj));
            }
        }
    }
    if (parsed.contains("watermark") && parsed["watermark"].is_object()) {
        watermark_state_ = timeline::ProjectWatermark::fromJson(parsed["watermark"]);
    }
}

void V2SessionBridge::persistBroadcastVisualsToDbLocked() {
    if (!project_db_.isOpen()) {
        return;
    }
    (void)project_db_.updateProjectMeta("v2_broadcast_visuals", broadcastVisualsToJson().dump());
}

} // namespace replaylark::bridge
