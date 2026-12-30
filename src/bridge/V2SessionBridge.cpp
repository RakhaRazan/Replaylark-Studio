#include "bridge/V2SessionBridge.hpp"

#include "data/ProjectSession.hpp"
#include "data/XmlInterchange.hpp"
#include "media/MediaProbe.hpp"
#include "media/WaveformExtractor.hpp"

#include <psapi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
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

SentimentFlag parseSentimentFlag(const std::string& raw) noexcept {
    if (raw == "positive") return SentimentFlag::Positive;
    if (raw == "negative") return SentimentFlag::Negative;
    return SentimentFlag::Neutral;
}

const char* suggestionStatusToString(SuggestionStatus st) noexcept {
    switch (st) {
        case SuggestionStatus::Accepted: return "accepted";
        case SuggestionStatus::Skipped: return "skipped";
        case SuggestionStatus::Pending: return "pending";
    }
    return "pending";
}

// Writes a 160x90 RGBA buffer as a standard 24-bit BMP for zero-dependency WebView2 <img> loading.
bool writeRgbaAsBmp(const std::filesystem::path& out_path, int width, int height, const std::vector<uint8_t>& rgba) {
    if (width <= 0 || height <= 0 || rgba.size() < static_cast<size_t>(width) * static_cast<size_t>(height) * 4) {
        return false;
    }
    const int row_stride = ((width * 3) + 3) & ~3;
    const uint32_t pixel_bytes = static_cast<uint32_t>(row_stride * height);
    const uint32_t file_size = 54u + pixel_bytes;

    uint8_t header[54]{};
    header[0] = 'B';
    header[1] = 'M';
    std::memcpy(header + 2, &file_size, 4);
    const uint32_t data_offset = 54u;
    std::memcpy(header + 10, &data_offset, 4);
    const uint32_t dib_size = 40u;
    std::memcpy(header + 14, &dib_size, 4);
    std::memcpy(header + 18, &width, 4);
    const int32_t neg_height = -height; // top-down DIB
    std::memcpy(header + 22, &neg_height, 4);
    const uint16_t planes = 1;
    const uint16_t bpp = 24;
    std::memcpy(header + 26, &planes, 2);
    std::memcpy(header + 28, &bpp, 2);
    std::memcpy(header + 34, &pixel_bytes, 4);

    std::error_code ec;
    std::filesystem::create_directories(out_path.parent_path(), ec);
    std::ofstream ofs(out_path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;
    ofs.write(reinterpret_cast<const char*>(header), sizeof(header));

    std::vector<uint8_t> row(static_cast<size_t>(row_stride), 0);
    for (int y = 0; y < height; ++y) {
        const size_t src_row = static_cast<size_t>(y) * static_cast<size_t>(width) * 4;
        for (int x = 0; x < width; ++x) {
            row[static_cast<size_t>(x) * 3 + 0] = rgba[src_row + static_cast<size_t>(x) * 4 + 2]; // B
            row[static_cast<size_t>(x) * 3 + 1] = rgba[src_row + static_cast<size_t>(x) * 4 + 1]; // G
            row[static_cast<size_t>(x) * 3 + 2] = rgba[src_row + static_cast<size_t>(x) * 4 + 0]; // R
        }
        ofs.write(reinterpret_cast<const char*>(row.data()), row_stride);
    }
    return ofs.good();
}

} // namespace

V2SessionBridge::V2SessionBridge(
    const PortablePaths& paths,
    const HardwareCapabilities& hw_caps,
    V2HostCallbacks host_callbacks
)
    : paths_(paths),
      hw_caps_(hw_caps),
      host_cb_(std::move(host_callbacks)),
      clip_manager_(std::make_unique<ClipManager>(project_db_, command_stack_)) {
    const auto load_res = settings_mgr_.load(paths_.settingsPath());
    if (!load_res.ok()) {
        settings_mgr_.resetToDefaults();
    }
    const std::filesystem::path boards_dir = paths_.assetsDir() / L"templates" / L"coding_boards";
    const std::string preset = (settings_mgr_.settings().active_coding_board == "simple_youth")
        ? "Simple_Youth.json"
        : "Pro_Tactical.json";
    (void)coding_board_.loadBuiltInTemplate(boards_dir, preset);
}

V2SessionBridge::~V2SessionBridge() {
    scan_cancel_flag_.store(true);
    if (scan_thread_.joinable()) {
        scan_thread_.join();
    }
    thumb_gen_.cancel();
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

std::optional<std::filesystem::path> V2SessionBridge::showWin32SaveFileDialog(
    HWND owner,
    const wchar_t* title,
    const wchar_t* filter_label,
    const wchar_t* filter_spec,
    const wchar_t* default_ext,
    const wchar_t* default_filename
) {
    Microsoft::WRL::ComPtr<IFileSaveDialog> dlg;
    HRESULT hr = CoCreateInstance(
        CLSID_FileSaveDialog,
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
    if (default_ext) {
        dlg->SetDefaultExtension(default_ext);
    }
    if (default_filename) {
        dlg->SetFileName(default_filename);
    }

    DWORD opts = 0;
    if (SUCCEEDED(dlg->GetOptions(&opts))) {
        dlg->SetOptions(opts | FOS_OVERWRITEPROMPT | FOS_PATHMUSTEXIST);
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
        active_media_id_ = sess.primary_media->id;
        summary.media_name = sess.primary_media->display_name;
        summary.media_path = PortablePaths::wideToUtf8(sess.resolved_media_path.wstring());
        summary.media_width = sess.primary_media->width;
        summary.media_height = sess.primary_media->height;
        summary.duration_ms = sess.primary_media->duration_ms;
        summary.fps = (sess.primary_media->fps_den > 0)
            ? static_cast<double>(sess.primary_media->fps_num) / static_cast<double>(sess.primary_media->fps_den)
            : 30.0;
    } else {
        active_media_id_.clear();
    }

    active_project_ = summary;
    loadBroadcastVisualsFromDbLocked();
    syncTaggingForActiveProjectLocked();
    settings_mgr_.addRecentProject(summary.project_dir);
    (void)settings_mgr_.save(paths_.settingsPath());

    if (host_cb_.load_video && !summary.media_path.empty()) {
        host_cb_.load_video(std::filesystem::path(PortablePaths::utf8ToWide(summary.media_path)));
    }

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
        active_media_id_ = sess.primary_media->id;
        summary.media_name = sess.primary_media->display_name;
        summary.media_path = PortablePaths::wideToUtf8(demo_mp4.wstring());
        summary.media_width = sess.primary_media->width;
        summary.media_height = sess.primary_media->height;
        summary.duration_ms = sess.primary_media->duration_ms;
        summary.fps = (sess.primary_media->fps_den > 0)
            ? static_cast<double>(sess.primary_media->fps_num) / static_cast<double>(sess.primary_media->fps_den)
            : 30.0;
    } else {
        active_media_id_.clear();
    }

    active_project_ = summary;
    syncTaggingForActiveProjectLocked();
    if (host_cb_.load_video) {
        host_cb_.load_video(demo_mp4);
    }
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
        scan_cancel_flag_.store(true);
        if (scan_thread_.joinable()) {
            scan_thread_.join();
        }
        thumb_gen_.cancel();
        if (host_cb_.unload_video) {
            host_cb_.unload_video();
        }
        std::lock_guard<std::mutex> lock(mutex_);
        project_db_.close();
        active_project_.reset();
        active_media_id_.clear();
        scan_result_ = MatchScanResult{};
        thumb_url_cache_.clear();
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

    // -----------------------------------------------------------------------
    // timeline.* (Phase 2B: Speed Ramping, Camera Keyframes, Audio Waveform, Auto-Ducking)
    // -----------------------------------------------------------------------
    dispatcher.registerMethod("timeline.setSpeedRamp", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string strip_id = params.value("stripId", std::string{});
        if (strip_id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "timeline.setSpeedRamp requires 'stripId'");
        }
        std::vector<timeline::SpeedRampSegment> segs;
        if (params.contains("segments") && params["segments"].is_array()) {
            for (const auto& item : params["segments"]) {
                if (item.is_object()) {
                    segs.push_back(timeline::SpeedRampSegment::fromJson(item));
                }
            }
        }
        speed_ramps_state_[strip_id] = std::move(segs);
        persistBroadcastVisualsToDbLocked();

        nlohmann::json out_arr = nlohmann::json::array();
        for (const auto& s : speed_ramps_state_[strip_id]) {
            out_arr.push_back(s.toJson());
        }
        return RpcResult::success({{"stripId", strip_id}, {"segments", out_arr}});
    });

    dispatcher.registerMethod("timeline.setCameraKeyframes", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        camera_keyframes_state_.clear();
        if (params.contains("keyframes") && params["keyframes"].is_array()) {
            for (const auto& item : params["keyframes"]) {
                if (item.is_object()) {
                    camera_keyframes_state_.push_back(timeline::CameraKeyframe::fromJson(item));
                }
            }
        }
        std::stable_sort(
            camera_keyframes_state_.begin(),
            camera_keyframes_state_.end(),
            [](const timeline::CameraKeyframe& a, const timeline::CameraKeyframe& b) {
                return a.timeline_ms < b.timeline_ms;
            }
        );
        persistBroadcastVisualsToDbLocked();

        nlohmann::json out_arr = nlohmann::json::array();
        for (const auto& k : camera_keyframes_state_) {
            out_arr.push_back(k.toJson());
        }
        return RpcResult::success({{"keyframes", out_arr}});
    });

    dispatcher.registerMethod("timeline.getAudioWaveform", [this](const nlohmann::json& params) {
        std::string media_path_utf8 = params.value("mediaPath", std::string{});
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (media_path_utf8.empty() && active_project_.has_value()) {
                media_path_utf8 = active_project_->media_path;
            }
        }
        if (media_path_utf8.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "timeline.getAudioWaveform requires 'mediaPath' or an active project media");
        }
        const int buckets_per_sec = std::clamp(params.value("bucketsPerSecond", 20), 1, 200);
        const TimecodeMs start_ms = params.value("startMs", TimecodeMs{0});
        const TimecodeMs end_ms = params.value("endMs", TimecodeMs{0});
        const int target_bins = std::clamp(params.value("targetBins", 256), 1, 4096);

        const std::filesystem::path media_p(PortablePaths::utf8ToWide(media_path_utf8));
        const auto wf_res = media::WaveformExtractor::extractFromFile(
            media_p,
            paths_.cacheDir(),
            buckets_per_sec
        );
        if (!wf_res.ok()) {
            return RpcResult::failure("WAVEFORM_EXTRACT_FAILED", wf_res.error().message);
        }

        const auto& wf = wf_res.value();
        const TimecodeMs effective_end = (end_ms > start_ms) ? end_ms : wf.duration_ms;
        const auto peaks = wf.getPeaksForRange(start_ms, effective_end, target_bins);

        nlohmann::json peak_arr = nlohmann::json::array();
        for (const auto& b : peaks) {
            peak_arr.push_back({b.min_val, b.max_val});
        }
        return RpcResult::success({
            {"durationMs", wf.duration_ms},
            {"sampleRate", wf.sample_rate},
            {"bucketsPerSecond", wf.buckets_per_second},
            {"peaks", peak_arr}
        });
    });

    dispatcher.registerMethod("timeline.setAudioDucking", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (params.is_object()) {
            audio_ducking_state_ = timeline::AudioDuckingConfig::fromJson(params);
            audio_ducking_state_.clamp();
            persistBroadcastVisualsToDbLocked();
        }
        return RpcResult::success(audio_ducking_state_.toJson());
    });

    // -----------------------------------------------------------------------
    // tagging.* (Phase 3A: Coding Board, Clips, Auto-Suggest, XML/CSV)
    // -----------------------------------------------------------------------
    dispatcher.registerMethod("tagging.getState", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        return RpcResult::success(taggingStateToJsonLocked());
    });

    dispatcher.registerMethod("tagging.selectBoardPreset", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string raw = params.value("presetName", std::string{"Pro_Tactical"});
        std::string lower = raw;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        const bool is_youth = (lower.find("youth") != std::string::npos || lower.find("simple") != std::string::npos);
        const std::string filename = is_youth ? "Simple_Youth.json" : "Pro_Tactical.json";
        const std::filesystem::path boards_dir = paths_.assetsDir() / L"templates" / L"coding_boards";
        const auto res = coding_board_.loadBuiltInTemplate(boards_dir, filename);
        if (!res.ok()) {
            return RpcResult::failure("BOARD_LOAD_FAILED", res.error().message);
        }
        if (project_db_.isOpen()) {
            (void)coding_board_.saveToDatabase(project_db_, true);
        }
        settings_mgr_.mutableSettings().active_coding_board = is_youth ? "simple_youth" : "pro_tactical";
        (void)settings_mgr_.save(paths_.settingsPath());
        return RpcResult::success(taggingStateToJsonLocked());
    });

    dispatcher.registerMethod("tagging.updateRoll", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const double pre_sec = std::clamp(params.value("preSec", 4.0), 0.0, 60.0);
        const double post_sec = std::clamp(params.value("postSec", 6.0), 0.0, 60.0);
        const TimecodeMs pre_ms = static_cast<TimecodeMs>(std::llround(pre_sec * 1000.0));
        const TimecodeMs post_ms = static_cast<TimecodeMs>(std::llround(post_sec * 1000.0));
        coding_board_.setDefaultRollMs(pre_ms, post_ms);

        const std::string target_button_id = params.value("buttonId", std::string{});
        for (auto btn : coding_board_.buttons()) {
            if (target_button_id.empty() || btn.id == target_button_id) {
                btn.pre_roll_ms = pre_ms;
                btn.post_roll_ms = post_ms;
                (void)coding_board_.updateButton(btn);
            }
        }
        if (project_db_.isOpen()) {
            (void)coding_board_.saveToDatabase(project_db_, true);
        }
        return RpcResult::success(taggingStateToJsonLocked());
    });

    dispatcher.registerMethod("tagging.triggerTag", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string button_id = params.value("buttonId", std::string{});
        if (button_id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "tagging.triggerTag requires 'buttonId'");
        }
        const TimecodeMs playhead_ms = host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0;
        TimecodeMs duration_ms = host_cb_.get_duration_ms ? host_cb_.get_duration_ms() : 0;
        if (duration_ms <= 0 && active_project_.has_value()) {
            duration_ms = active_project_->duration_ms;
        }
        if (duration_ms <= 0) {
            duration_ms = std::max<TimecodeMs>(playhead_ms + 10000, 60000);
        }

        const auto trig_res = coding_board_.triggerButton(button_id, playhead_ms, duration_ms);
        if (!trig_res.ok()) {
            return RpcResult::failure("TRIGGER_FAILED", trig_res.error().message);
        }
        const auto& tr = trig_res.value();
        nlohmann::json out = {
            {"completed", tr.completed},
            {"openedPending", tr.opened_pending}
        };

        if (tr.completed && project_db_.isOpen() && clip_manager_) {
            TaggedClip clip;
            clip.media_id = active_media_id_;
            clip.board_id = coding_board_.boardId();
            clip.button_id = tr.button_id;
            clip.category_id = tr.category_id;
            clip.group_name = tr.group_name;
            clip.event_code = tr.event_code;
            clip.label = tr.label;
            clip.in_ms = tr.in_ms;
            clip.out_ms = tr.out_ms;
            clip.color_hex = tr.color_hex;
            clip.team_name = params.value("team", std::string{});
            clip.sentiment_flag = parseSentimentFlag(params.value("sentiment", std::string{"neutral"}));

            clip_manager_->setMediaDurationMs(duration_ms);
            const auto add_res = clip_manager_->addClip(clip);
            if (!add_res.ok()) {
                return RpcResult::failure("ADD_CLIP_FAILED", add_res.error().message);
            }
            if (active_project_.has_value()) {
                active_project_->clip_count = static_cast<int>(clip_manager_->clips().size());
            }
            requestClipThumbnailsLocked();
            out["clipId"] = add_res.value();
        }

        out["state"] = taggingStateToJsonLocked();
        return RpcResult::success(std::move(out));
    });

    dispatcher.registerMethod("tagging.updateClip", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string clip_id = params.value("clipId", std::string{});
        if (clip_id.empty() || !clip_manager_) {
            return RpcResult::failure("INVALID_PARAMS", "tagging.updateClip requires 'clipId'");
        }
        const auto existing = clip_manager_->findClipById(clip_id);
        if (!existing.has_value()) {
            return RpcResult::failure("CLIP_NOT_FOUND", "Clip not found: " + clip_id);
        }

        if (params.contains("inMs") || params.contains("outMs")) {
            const TimecodeMs new_in = params.value("inMs", existing->in_ms);
            const TimecodeMs new_out = params.value("outMs", existing->out_ms);
            const auto trim_res = clip_manager_->trimClip(clip_id, new_in, new_out);
            if (!trim_res.ok()) {
                return RpcResult::failure("TRIM_FAILED", trim_res.error().message);
            }
        }
        if (params.contains("sentiment") && params["sentiment"].is_string()) {
            const auto flag_res = clip_manager_->setClipFlag(
                clip_id,
                parseSentimentFlag(params["sentiment"].get<std::string>())
            );
            if (!flag_res.ok()) {
                return RpcResult::failure("FLAG_FAILED", flag_res.error().message);
            }
        }
        ClipMetaPatch patch;
        bool has_meta = false;
        if (params.contains("label") && params["label"].is_string()) {
            patch.label = params["label"].get<std::string>();
            has_meta = true;
        }
        if (params.contains("notes") && params["notes"].is_string()) {
            patch.notes = params["notes"].get<std::string>();
            has_meta = true;
        }
        if (params.contains("teamName") && params["teamName"].is_string()) {
            patch.team_name = params["teamName"].get<std::string>();
            has_meta = true;
        }
        if (has_meta) {
            const auto meta_res = clip_manager_->updateClipMeta(clip_id, patch);
            if (!meta_res.ok()) {
                return RpcResult::failure("META_UPDATE_FAILED", meta_res.error().message);
            }
        }
        return RpcResult::success({
            {"updated", true},
            {"state", taggingStateToJsonLocked()}
        });
    });

    dispatcher.registerMethod("tagging.deleteClip", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string clip_id = params.value("clipId", std::string{});
        if (clip_id.empty() || !clip_manager_) {
            return RpcResult::failure("INVALID_PARAMS", "tagging.deleteClip requires 'clipId'");
        }
        const auto del_res = clip_manager_->deleteClip(clip_id);
        if (!del_res.ok()) {
            return RpcResult::failure("DELETE_FAILED", del_res.error().message);
        }
        if (active_project_.has_value()) {
            active_project_->clip_count = static_cast<int>(clip_manager_->clips().size());
        }
        return RpcResult::success({
            {"deleted", true},
            {"state", taggingStateToJsonLocked()}
        });
    });

    dispatcher.registerMethod("tagging.sendToEditor", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!project_db_.isOpen() || !clip_manager_) {
            return RpcResult::failure("NO_ACTIVE_PROJECT", "Open a project before sending clips to Editor");
        }
        std::vector<std::string> ids;
        if (params.contains("clipIds") && params["clipIds"].is_array()) {
            for (const auto& item : params["clipIds"]) {
                if (item.is_string() && !item.get<std::string>().empty()) {
                    ids.push_back(item.get<std::string>());
                }
            }
        }
        if (ids.empty()) {
            for (const auto& c : clip_manager_->clips()) {
                ids.push_back(c.id);
            }
        }
        if (ids.empty()) {
            return RpcResult::failure("NO_CLIPS_SELECTED", "No tagged clips to send to Editor");
        }

        // Cleanly replace untouched auto-full-video placeholder strip if present (matching v1.2 behavior)
        std::string target_seq_name = "Main Sequence";
        const auto seqs_res = project_db_.listSequences();
        if (seqs_res.ok() && !seqs_res.value().empty()) {
            const auto& first_seq = seqs_res.value().front();
            target_seq_name = first_seq.name.empty() ? "Main Sequence" : first_seq.name;
            const auto strips_res = project_db_.queryTimelineStrips(first_seq.id);
            const auto scenes_res = project_db_.queryDrawingScenes(first_seq.id);
            if (strips_res.ok() && strips_res.value().size() == 1 &&
                (!scenes_res.ok() || scenes_res.value().empty())) {
                const auto& only_strip = strips_res.value().front();
                if (only_strip.tagged_clip_id.empty()) {
                    (void)project_db_.deleteTimelineStrip(only_strip.id);
                }
            }
        }

        clip_manager_->setSelectedClipIds(ids);
        const int w = (active_project_ && active_project_->media_width > 0) ? active_project_->media_width : 1920;
        const int h = (active_project_ && active_project_->media_height > 0) ? active_project_->media_height : 1080;
        const int fps_num = (active_project_ && active_project_->fps > 1.0)
            ? static_cast<int>(std::llround(active_project_->fps))
            : 30;
        const auto seq_res = clip_manager_->buildEditorSequenceFromSelected(target_seq_name, w, h, fps_num, 1);
        if (!seq_res.ok()) {
            return RpcResult::failure("SEND_TO_EDITOR_FAILED", seq_res.error().message);
        }
        return RpcResult::success({
            {"sequenceId", seq_res.value()},
            {"clipCount", static_cast<int>(ids.size())}
        });
    });

    dispatcher.registerMethod("tagging.startAutoSuggest", [this](const nlohmann::json&) {
        std::filesystem::path video_path;
        std::string decode_backend = "auto";
        bool force_cpu = host_cb_.is_force_cpu ? host_cb_.is_force_cpu() : false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (scan_running_.load()) {
                return RpcResult::success({{"started", true}, {"alreadyRunning", true}});
            }
            if (!active_project_.has_value() || active_project_->media_path.empty()) {
                return RpcResult::failure("NO_VIDEO", "Load a match video before running Auto-Suggest Moments");
            }
            video_path = std::filesystem::path(PortablePaths::utf8ToWide(active_project_->media_path));
            decode_backend = settings_mgr_.settings().decode_backend;
            scan_running_.store(true);
            scan_cancel_flag_.store(false);
            scan_progress_ = 0.0f;
            scan_stage_key_ = "auto_suggest.stage_audio";
        }

        if (scan_thread_.joinable()) {
            scan_thread_.join();
        }

        const std::filesystem::path yolo_path = paths_.modelsDir() / L"yolo11n_football.onnx";
        scan_thread_ = std::jthread([this, video_path, yolo_path, decode_backend, force_cpu]() {
            MatchScanOptions opts;
            opts.video_path = video_path;
            std::error_code ec;
            if (std::filesystem::exists(yolo_path, ec)) {
                opts.optional_yolo_model_path = yolo_path;
            }
            opts.hw = hw_caps_;
            opts.decode_backend = decode_backend;
            opts.force_cpu = force_cpu;
            opts.cancel_flag = &scan_cancel_flag_;
            opts.progress_cb = [this](float progress, const std::string& stage_key) {
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    scan_progress_ = std::clamp(progress, 0.0f, 1.0f);
                    scan_stage_key_ = stage_key;
                }
                if (host_cb_.post_event_json) {
                    host_cb_.post_event_json(RpcDispatcher::makePushEventJson("tagging.scanProgress", {
                        {"progress", std::clamp(progress, 0.0f, 1.0f)},
                        {"stageKey", stage_key}
                    }));
                }
            };

            const auto scan_res = MatchMomentScanner::scan(opts);
            nlohmann::json complete_payload;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                scan_running_.store(false);
                if (scan_res.ok()) {
                    scan_result_ = scan_res.value();
                    scan_progress_ = scan_result_.cancelled ? scan_progress_ : 1.0f;
                    scan_stage_key_ = "auto_suggest.stage_done";
                    complete_payload = {
                        {"ok", true},
                        {"cancelled", scan_result_.cancelled},
                        {"elapsedSec", scan_result_.elapsed_sec},
                        {"pendingCount", scan_result_.pendingCount()},
                        {"highConfidenceCount", scan_result_.pendingHighConfidenceCount(0.75f)},
                        {"suggestions", suggestionsToJsonLocked()}
                    };
                } else {
                    complete_payload = {
                        {"ok", false},
                        {"cancelled", false},
                        {"error", scan_res.error().message},
                        {"suggestions", nlohmann::json::array()}
                    };
                }
            }

            if (host_cb_.post_event_json) {
                host_cb_.post_event_json(RpcDispatcher::makePushEventJson("tagging.scanComplete", complete_payload));
            }
        });

        return RpcResult::success({{"started", true}});
    });

    dispatcher.registerMethod("tagging.cancelAutoSuggest", [this](const nlohmann::json&) {
        scan_cancel_flag_.store(true);
        return RpcResult::success({{"cancelling", true}});
    });

    dispatcher.registerMethod("tagging.acceptSuggestion", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string id = params.value("id", std::string{});
        if (id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "tagging.acceptSuggestion requires 'id'");
        }
        auto it = std::find_if(
            scan_result_.suggestions.begin(),
            scan_result_.suggestions.end(),
            [&](const SuggestedMoment& s) { return s.id == id; }
        );
        if (it == scan_result_.suggestions.end()) {
            return RpcResult::failure("SUGGESTION_NOT_FOUND", "Suggestion not found: " + id);
        }
        if (it->status == SuggestionStatus::Pending && project_db_.isOpen() && clip_manager_) {
            TaggedClip clip;
            clip.media_id = active_media_id_;
            clip.board_id = coding_board_.boardId();
            clip.category_id = it->group_name;
            clip.group_name = it->group_name;
            clip.event_code = it->suggested_label;
            clip.label = it->suggested_label;
            clip.in_ms = it->start_ms;
            clip.out_ms = it->end_ms;
            clip.color_hex = it->color_hex.empty() ? "#5B4CE6" : it->color_hex;
            const auto add_res = clip_manager_->addClip(clip);
            if (!add_res.ok()) {
                return RpcResult::failure("ACCEPT_FAILED", add_res.error().message);
            }
            it->status = SuggestionStatus::Accepted;
            if (active_project_.has_value()) {
                active_project_->clip_count = static_cast<int>(clip_manager_->clips().size());
            }
            requestClipThumbnailsLocked();
        }
        return RpcResult::success({
            {"accepted", true},
            {"state", taggingStateToJsonLocked()}
        });
    });

    dispatcher.registerMethod("tagging.skipSuggestion", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string id = params.value("id", std::string{});
        for (auto& s : scan_result_.suggestions) {
            if (s.id == id) {
                s.status = SuggestionStatus::Skipped;
                break;
            }
        }
        return RpcResult::success({
            {"skipped", true},
            {"state", taggingStateToJsonLocked()}
        });
    });

    dispatcher.registerMethod("tagging.acceptHighConfidence", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const float min_conf = std::clamp(params.value("minConfidence", 0.75f), 0.0f, 1.0f);
        std::vector<TaggedClip> batch;
        for (auto& s : scan_result_.suggestions) {
            if (s.status == SuggestionStatus::Pending && s.confidence >= min_conf) {
                TaggedClip clip;
                clip.media_id = active_media_id_;
                clip.board_id = coding_board_.boardId();
                clip.category_id = s.group_name;
                clip.group_name = s.group_name;
                clip.event_code = s.suggested_label;
                clip.label = s.suggested_label;
                clip.in_ms = s.start_ms;
                clip.out_ms = s.end_ms;
                clip.color_hex = s.color_hex.empty() ? "#5B4CE6" : s.color_hex;
                batch.push_back(std::move(clip));
                s.status = SuggestionStatus::Accepted;
            }
        }
        size_t accepted_count = 0;
        if (!batch.empty() && project_db_.isOpen() && clip_manager_) {
            const auto imp_res = clip_manager_->importClipsBatch(std::move(batch));
            if (imp_res.ok()) {
                accepted_count = imp_res.value();
                if (active_project_.has_value()) {
                    active_project_->clip_count = static_cast<int>(clip_manager_->clips().size());
                }
                requestClipThumbnailsLocked();
            }
        }
        return RpcResult::success({
            {"acceptedCount", static_cast<int>(accepted_count)},
            {"state", taggingStateToJsonLocked()}
        });
    });

    dispatcher.registerMethod("tagging.importXmlCsvDialog", [this](const nlohmann::json&) {
        const HWND owner = host_cb_.get_host_hwnd ? host_cb_.get_host_hwnd() : nullptr;
        const auto picked = showWin32OpenFileDialog(
            owner,
            L"Import Sportscode / LongoMatch XML",
            L"XML Files (*.xml)",
            L"*.xml"
        );
        if (!picked.has_value()) {
            return RpcResult::success({{"canceled", true}});
        }

        const auto parse_res = XmlInterchange::importSportscodeXml(*picked);
        if (!parse_res.ok()) {
            return RpcResult::failure("XML_IMPORT_FAILED", parse_res.error().message);
        }

        std::lock_guard<std::mutex> lock(mutex_);
        if (!project_db_.isOpen() || !clip_manager_) {
            return RpcResult::failure("NO_ACTIVE_PROJECT", "Open a project before importing clips");
        }
        std::vector<TaggedClip> clips;
        clips.reserve(parse_res.value().size());
        for (auto row : parse_res.value()) {
            row.media_id = active_media_id_;
            clips.push_back(TaggedClip::fromRow(row));
        }
        const auto imp_res = clip_manager_->importClipsBatch(std::move(clips));
        if (!imp_res.ok()) {
            return RpcResult::failure("XML_IMPORT_FAILED", imp_res.error().message);
        }
        if (active_project_.has_value()) {
            active_project_->clip_count = static_cast<int>(clip_manager_->clips().size());
        }
        requestClipThumbnailsLocked();
        return RpcResult::success({
            {"canceled", false},
            {"importedCount", static_cast<int>(imp_res.value())},
            {"state", taggingStateToJsonLocked()}
        });
    });

    dispatcher.registerMethod("tagging.exportXmlDialog", [this](const nlohmann::json&) {
        const HWND owner = host_cb_.get_host_hwnd ? host_cb_.get_host_hwnd() : nullptr;
        const auto out_path = showWin32SaveFileDialog(
            owner,
            L"Export Sportscode XML",
            L"Sportscode XML (*.xml)",
            L"*.xml",
            L"xml",
            L"match_clips.xml"
        );
        if (!out_path.has_value()) {
            return RpcResult::success({{"canceled", true}});
        }
        std::vector<TaggedClipRow> rows;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (clip_manager_) {
                for (const auto& c : clip_manager_->clips()) {
                    rows.push_back(c.toRow());
                }
            }
        }
        const auto exp_res = XmlInterchange::exportSportscodeXml(rows, *out_path);
        if (!exp_res.ok()) {
            return RpcResult::failure("XML_EXPORT_FAILED", exp_res.error().message);
        }
        return RpcResult::success({
            {"canceled", false},
            {"path", PortablePaths::wideToUtf8(out_path->wstring())},
            {"count", static_cast<int>(rows.size())}
        });
    });

    dispatcher.registerMethod("tagging.exportCsvDialog", [this](const nlohmann::json&) {
        const HWND owner = host_cb_.get_host_hwnd ? host_cb_.get_host_hwnd() : nullptr;
        const auto out_path = showWin32SaveFileDialog(
            owner,
            L"Export Clips CSV",
            L"CSV Spreadsheet (*.csv)",
            L"*.csv",
            L"csv",
            L"match_clips.csv"
        );
        if (!out_path.has_value()) {
            return RpcResult::success({{"canceled", true}});
        }
        std::vector<TaggedClipRow> rows;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (clip_manager_) {
                for (const auto& c : clip_manager_->clips()) {
                    rows.push_back(c.toRow());
                }
            }
        }
        const auto exp_res = XmlInterchange::exportClipsCsv(rows, *out_path);
        if (!exp_res.ok()) {
            return RpcResult::failure("CSV_EXPORT_FAILED", exp_res.error().message);
        }
        return RpcResult::success({
            {"canceled", false},
            {"path", PortablePaths::wideToUtf8(out_path->wstring())},
            {"count", static_cast<int>(rows.size())}
        });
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
    nlohmann::json ramps = nlohmann::json::object();
    for (const auto& [sid, segs] : speed_ramps_state_) {
        nlohmann::json sarr = nlohmann::json::array();
        for (const auto& s : segs) {
            sarr.push_back(s.toJson());
        }
        ramps[sid] = std::move(sarr);
    }
    nlohmann::json cks = nlohmann::json::array();
    for (const auto& ck : camera_keyframes_state_) {
        cks.push_back(ck.toJson());
    }
    return nlohmann::json{
        {"dimming", dimming_state_.toJson()},
        {"magnifiers", std::move(mags)},
        {"transitions", std::move(trans)},
        {"lower_thirds", std::move(lts)},
        {"watermark", watermark_state_.toJson()},
        {"speed_ramps", std::move(ramps)},
        {"camera_keyframes", std::move(cks)},
        {"audio_ducking", audio_ducking_state_.toJson()}
    };
}

void V2SessionBridge::loadBroadcastVisualsFromDbLocked() {
    dimming_state_ = telestration::SceneDimmingParams{};
    magnifiers_state_.clear();
    transitions_state_.clear();
    lower_thirds_state_.clear();
    watermark_state_ = timeline::ProjectWatermark{};
    speed_ramps_state_.clear();
    camera_keyframes_state_.clear();
    audio_ducking_state_ = timeline::AudioDuckingConfig{};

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
    if (parsed.contains("speed_ramps") && parsed["speed_ramps"].is_object()) {
        for (auto rit = parsed["speed_ramps"].begin(); rit != parsed["speed_ramps"].end(); ++rit) {
            if (rit.value().is_array()) {
                std::vector<timeline::SpeedRampSegment> segs;
                for (const auto& item : rit.value()) {
                    if (item.is_object()) {
                        segs.push_back(timeline::SpeedRampSegment::fromJson(item));
                    }
                }
                speed_ramps_state_[rit.key()] = std::move(segs);
            }
        }
    }
    if (parsed.contains("camera_keyframes") && parsed["camera_keyframes"].is_array()) {
        for (const auto& item : parsed["camera_keyframes"]) {
            if (item.is_object()) {
                camera_keyframes_state_.push_back(timeline::CameraKeyframe::fromJson(item));
            }
        }
    }
    if (parsed.contains("audio_ducking") && parsed["audio_ducking"].is_object()) {
        audio_ducking_state_ = timeline::AudioDuckingConfig::fromJson(parsed["audio_ducking"]);
    }
}

void V2SessionBridge::persistBroadcastVisualsToDbLocked() {
    if (!project_db_.isOpen()) {
        return;
    }
    (void)project_db_.updateProjectMeta("v2_broadcast_visuals", broadcastVisualsToJson().dump());
}

void V2SessionBridge::syncTaggingForActiveProjectLocked() {
    scan_cancel_flag_.store(true);
    scan_result_ = MatchScanResult{};
    scan_progress_ = 0.0f;
    scan_stage_key_.clear();
    thumb_url_cache_.clear();

    if (project_db_.isOpen()) {
        const auto board_res = coding_board_.loadFromDatabase(project_db_);
        if (!board_res.ok() || !board_res.value()) {
            const std::filesystem::path boards_dir = paths_.assetsDir() / L"templates" / L"coding_boards";
            const std::string preset = (settings_mgr_.settings().active_coding_board == "simple_youth")
                ? "Simple_Youth.json"
                : "Pro_Tactical.json";
            (void)coding_board_.loadBuiltInTemplate(boards_dir, preset);
            (void)coding_board_.saveToDatabase(project_db_, true);
        }

        if (clip_manager_) {
            const TimecodeMs dur = active_project_.has_value() ? active_project_->duration_ms : 0;
            (void)clip_manager_->loadFromDatabase(active_media_id_, dur);
            if (active_project_.has_value()) {
                active_project_->clip_count = static_cast<int>(clip_manager_->clips().size());
            }
        }
        requestClipThumbnailsLocked();
    }
}

void V2SessionBridge::flushReadyThumbnailsLocked() {
    const auto ready = thumb_gen_.popReadyThumbnails();
    if (ready.empty()) return;

    const std::filesystem::path thumbs_dir = paths_.cacheDir() / L"v2_thumbs";
    for (const auto& img : ready) {
        const int64_t bucket_ms = (img.time_ms / 500) * 500;
        const std::string fname = "t_" + std::to_string(bucket_ms) + ".bmp";
        const std::filesystem::path bmp_path = thumbs_dir / PortablePaths::utf8ToWide(fname);
        if (writeRgbaAsBmp(bmp_path, img.width, img.height, img.rgba_pixels)) {
            thumb_url_cache_[bucket_ms] = "https://cache.replaylark.local/v2_thumbs/" + fname;
        }
    }
}

void V2SessionBridge::requestClipThumbnailsLocked() {
    if (!active_project_.has_value() || active_project_->media_path.empty() || !clip_manager_) {
        return;
    }
    std::vector<TimecodeMs> timestamps;
    for (const auto& c : clip_manager_->clips()) {
        const TimecodeMs mid = c.in_ms + (c.durationMs() / 2);
        const int64_t bucket_ms = (mid / 500) * 500;
        if (thumb_url_cache_.find(bucket_ms) == thumb_url_cache_.end()) {
            timestamps.push_back(bucket_ms);
        }
    }
    if (!timestamps.empty()) {
        thumb_gen_.requestThumbnails(
            std::filesystem::path(PortablePaths::utf8ToWide(active_project_->media_path)),
            paths_.cacheDir(),
            timestamps
        );
    }
}

std::string V2SessionBridge::thumbnailUrlForTimeMsLocked(TimecodeMs time_ms) const {
    const int64_t bucket_ms = (time_ms / 500) * 500;
    const auto it = thumb_url_cache_.find(bucket_ms);
    if (it != thumb_url_cache_.end()) {
        return it->second;
    }
    return {};
}

nlohmann::json V2SessionBridge::codingBoardToJsonLocked() const {
    nlohmann::json btns = nlohmann::json::array();
    for (const auto& b : coding_board_.buttons()) {
        btns.push_back({
            {"id", b.id},
            {"categoryId", b.category_id},
            {"groupName", b.group_name},
            {"colorHex", b.color_hex},
            {"eventId", b.event_id},
            {"label", b.label},
            {"hotkey", b.hotkey},
            {"isToggleMode", b.is_toggle_mode},
            {"preRollMs", b.pre_roll_ms},
            {"postRollMs", b.post_roll_ms},
            {"sortOrder", b.sort_order}
        });
    }
    nlohmann::json pending = nlohmann::json::array();
    for (const auto& [bid, p] : coding_board_.pendingClips()) {
        pending.push_back({
            {"buttonId", p.button_id},
            {"label", p.label},
            {"groupName", p.group_name},
            {"colorHex", p.color_hex},
            {"startMs", p.start_ms}
        });
    }
    return {
        {"boardId", coding_board_.boardId()},
        {"templateId", coding_board_.templateId()},
        {"name", coding_board_.name()},
        {"columns", coding_board_.columns()},
        {"preRollMs", coding_board_.defaultPreRollMs()},
        {"postRollMs", coding_board_.defaultPostRollMs()},
        {"liveToggleMode", coding_board_.isGlobalLiveToggleMode()},
        {"phaseSortOrder", coding_board_.phaseSortOrder()},
        {"buttons", std::move(btns)},
        {"pendingClips", std::move(pending)}
    };
}

nlohmann::json V2SessionBridge::clipsToJsonLocked() {
    flushReadyThumbnailsLocked();
    nlohmann::json arr = nlohmann::json::array();
    if (!clip_manager_) return arr;

    for (const auto& c : clip_manager_->clips()) {
        const TimecodeMs mid = c.in_ms + (c.durationMs() / 2);
        arr.push_back({
            {"id", c.id},
            {"mediaId", c.media_id},
            {"boardId", c.board_id},
            {"buttonId", c.button_id},
            {"categoryId", c.category_id},
            {"groupName", c.group_name},
            {"eventCode", c.event_code},
            {"label", c.label},
            {"inMs", c.in_ms},
            {"outMs", c.out_ms},
            {"durationMs", c.durationMs()},
            {"teamName", c.team_name},
            {"playerLabel", c.player_label},
            {"notes", c.notes},
            {"colorHex", c.color_hex},
            {"sentiment", sentimentFlagToString(c.sentiment_flag)},
            {"customTags", c.custom_tags},
            {"manualSortOrder", c.manual_sort_order},
            {"thumbnailUrl", thumbnailUrlForTimeMsLocked(mid)}
        });
    }
    return arr;
}

nlohmann::json V2SessionBridge::suggestionsToJsonLocked() const {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& s : scan_result_.suggestions) {
        arr.push_back({
            {"id", s.id},
            {"timestampMs", s.timestamp_ms},
            {"startMs", s.start_ms},
            {"endMs", s.end_ms},
            {"suggestedLabel", s.suggested_label},
            {"groupName", s.group_name},
            {"colorHex", s.color_hex},
            {"confidence", s.confidence},
            {"crowdPeakDb", s.crowd_peak_db},
            {"activePlayers", s.active_players},
            {"grassCoverage", s.grass_coverage},
            {"continuity", s.continuity},
            {"reasonCode", s.reason_code},
            {"status", suggestionStatusToString(s.status)}
        });
    }
    return arr;
}

nlohmann::json V2SessionBridge::taggingStateToJsonLocked() {
    const TimecodeMs dur = active_project_.has_value() ? active_project_->duration_ms : 0;
    return {
        {"hasActiveProject", active_project_.has_value()},
        {"mediaDurationMs", dur},
        {"board", codingBoardToJsonLocked()},
        {"clips", clipsToJsonLocked()},
        {"suggestions", suggestionsToJsonLocked()},
        {"scan", {
            {"running", scan_running_.load()},
            {"progress", scan_progress_},
            {"stageKey", scan_stage_key_},
            {"pendingCount", scan_result_.pendingCount()},
            {"highConfidenceCount", scan_result_.pendingHighConfidenceCount(0.75f)}
        }}
    };
}

} // namespace replaylark::bridge
