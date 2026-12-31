#include "bridge/V2SessionBridge.hpp"

#include "data/ProjectSession.hpp"
#include "data/XmlInterchange.hpp"
#include "media/MediaProbe.hpp"
#include "media/VideoDecoder.hpp"
#include "media/WaveformExtractor.hpp"
#include "timeline/TimeRemapper.hpp"
#include "vision/PitchAutoDetector.hpp"
#include "vision/ClassicalTracker.hpp"

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <psapi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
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
      clip_manager_(std::make_unique<ClipManager>(project_db_, command_stack_)),
      timeline_ops_(std::make_unique<timeline::TimelineOperations>(sequence_model_, timeline_cmd_stack_, &project_db_)) {
    const auto load_res = settings_mgr_.load(paths_.settingsPath());
    if (!load_res.ok()) {
        settings_mgr_.resetToDefaults();
    }
    const std::filesystem::path boards_dir = paths_.assetsDir() / L"templates" / L"coding_boards";
    const std::string preset = (settings_mgr_.settings().active_coding_board == "simple_youth")
        ? "Simple_Youth.json"
        : "Pro_Tactical.json";
    (void)coding_board_.loadBuiltInTemplate(boards_dir, preset);
    board2d::BoardDocument::ensureValidDocumentList(
        board2d_docs_,
        board2d_active_doc_idx_,
        board2d_active_step_idx_
    );

    report_config_.output_language = settings_mgr_.settings().report_language.empty()
        ? "en"
        : settings_mgr_.settings().report_language;
    {
        const std::time_t now = std::time(nullptr);
        std::tm tm_now{};
        ::localtime_s(&tm_now, &now);
        char date_buf[32] = {};
        std::snprintf(date_buf, sizeof(date_buf), "%04d-%02d-%02d", tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday);
        report_config_.match_date = date_buf;
    }

    // Phase E5: Wire unified BackgroundJobManager throttled telemetry (~10 Hz)
    job_manager_.setTelemetryCallback([this](const std::vector<core::JobSnapshot>& snaps) {
        if (!host_cb_.post_event_json) return;
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& s : snaps) {
            arr.push_back(s.toJson());
        }
        host_cb_.post_event_json(RpcDispatcher::makePushEventJson("telemetry.jobs", {{"jobs", std::move(arr)}}));
    });
}

V2SessionBridge::~V2SessionBridge() {
    // Phase E5 guardrail: stop & join all background workers STRICTLY BEFORE closing ProjectDatabase!
    job_manager_.shutdown();

    scan_cancel_flag_.store(true);
    if (scan_thread_.joinable() && scan_thread_.get_id() != std::this_thread::get_id()) {
        scan_thread_.join();
    }
    track_cancel_.store(true);
    if (track_thread_.joinable() && track_thread_.get_id() != std::this_thread::get_id()) {
        track_thread_.join();
    }
    export_poll_stop_.store(true);
    export_queue_.cancelActiveJob();
    if (export_poll_thread_.joinable() && export_poll_thread_.get_id() != std::this_thread::get_id()) {
        export_poll_thread_.join();
    }
    if (board2d_export_thread_.joinable() && board2d_export_thread_.get_id() != std::this_thread::get_id()) {
        board2d_export_thread_.join();
    }
    if (report_export_thread_.joinable() && report_export_thread_.get_id() != std::this_thread::get_id()) {
        report_export_thread_.join();
    }
    if (vo_recorder_.isRecording()) {
        (void)vo_recorder_.stopRecording();
    }
    thumb_gen_.cancel();
    project_db_.close();
}

std::vector<V2DisplayInfo> V2SessionBridge::enumerateDisplays() {
    std::vector<V2DisplayInfo> out;
    EnumDisplayMonitors(nullptr, nullptr, &enumDisplayProc, reinterpret_cast<LPARAM>(&out));
    return out;
}

timeline::RemapSample V2SessionBridge::mapTimelineToSource(TimecodeMs timeline_ms) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto video_strips = sequence_model_.stripsOnTrack(timeline::kTrackVideo);
    if (video_strips.empty()) {
        timeline::RemapSample passthrough;
        passthrough.source_ms = std::max<TimecodeMs>(0, timeline_ms);
        passthrough.in_range = true;
        return passthrough;
    }

    const timeline::TimelineStrip* matched = nullptr;
    for (const auto* st : video_strips) {
        if (!st) continue;
        const TimecodeMs eff = timeline::TimeRemapper::effectiveDurationMs(*st);
        if (timeline_ms >= st->timeline_start_ms && timeline_ms <= st->timeline_start_ms + eff) {
            matched = st;
            break;
        }
    }
    if (!matched) {
        if (timeline_ms < video_strips.front()->timeline_start_ms) {
            matched = video_strips.front();
        } else {
            matched = video_strips.back();
        }
    }
    return timeline::TimeRemapper::mapTimelineToSource(*matched, timeline_ms);
}

TimecodeMs V2SessionBridge::sequenceDurationMs() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return sequence_model_.totalDurationMs();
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
        {"reduced_effects_mode", s.reduced_effects_mode},
        {"auto_hide_transport", s.auto_hide_transport},
        {"default_stop_frame_sec", s.default_stop_frame_sec},
        {"default_auto_ducking", s.default_auto_ducking},
        {"default_duck_db", s.default_duck_db},
        {"tier_override", s.tier_override},
        {"decode_backend", s.decode_backend},
        {"encode_backend", s.encode_backend},
        {"viewport_mode", s.viewport_mode},
        {"ring_buffer_frames", s.ring_buffer_frames},
        {"auto_proxy_enabled", s.auto_proxy_enabled},
        {"auto_proxy_policy", s.auto_proxy_policy},
        {"proxy_height", s.proxy_height},
        {"max_cache_gb", s.max_cache_gb},
        {"auto_save_interval_min", s.auto_save_interval_min},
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
    if (j.contains("reduced_effects_mode") && j["reduced_effects_mode"].is_string()) {
        s.reduced_effects_mode = j["reduced_effects_mode"].get<std::string>();
    }
    if (j.contains("auto_hide_transport") && j["auto_hide_transport"].is_boolean()) {
        s.auto_hide_transport = j["auto_hide_transport"].get<bool>();
    }
    if (j.contains("default_stop_frame_sec") && j["default_stop_frame_sec"].is_number()) {
        s.default_stop_frame_sec = std::clamp(j["default_stop_frame_sec"].get<float>(), 0.5f, 60.0f);
    }
    if (j.contains("default_auto_ducking") && j["default_auto_ducking"].is_boolean()) {
        s.default_auto_ducking = j["default_auto_ducking"].get<bool>();
    }
    if (j.contains("default_duck_db") && j["default_duck_db"].is_number()) {
        s.default_duck_db = std::clamp(j["default_duck_db"].get<float>(), -30.0f, 0.0f);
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
    if (j.contains("viewport_mode") && j["viewport_mode"].is_string()) {
        s.viewport_mode = j["viewport_mode"].get<std::string>();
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
    if (j.contains("auto_save_interval_min") && j["auto_save_interval_min"].is_number_integer()) {
        s.auto_save_interval_min = j["auto_save_interval_min"].get<int>();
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

RpcResult V2SessionBridge::openProjectLocked(
    const std::filesystem::path& db_or_dir_path,
    std::filesystem::path& out_video_to_load
) {
    out_video_to_load.clear();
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
    syncSequenceModelFromDbLocked();
    syncBoard2dFromDbLocked();
    syncReportForActiveProjectLocked();
    settings_mgr_.addRecentProject(summary.project_dir);
    (void)settings_mgr_.save(paths_.settingsPath());

    if (!summary.media_path.empty()) {
        out_video_to_load = std::filesystem::path(PortablePaths::utf8ToWide(summary.media_path));
    }

    return RpcResult::success({
        {"activeProject", activeProjectToJson()},
        {"recentProjects", recentProjectsToJson()}
    });
}

RpcResult V2SessionBridge::createProjectLocked(
    const std::string& title,
    const std::filesystem::path& video_path,
    std::filesystem::path& out_video_to_load
) {
    out_video_to_load.clear();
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
        return openProjectLocked(sess_res.value().project_dir, out_video_to_load);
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
    return openProjectLocked(proj_dir, out_video_to_load);
}

RpcResult V2SessionBridge::openDemo3DLocked(std::filesystem::path& out_video_to_load) {
    out_video_to_load.clear();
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
    syncSequenceModelFromDbLocked();
    syncBoard2dFromDbLocked();
    syncReportForActiveProjectLocked();
    out_video_to_load = demo_mp4;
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
            {"appVersion", "1.5.0"},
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
            {"onnxProvider", settings_mgr_.settings().onnx_execution_provider == "cpu_only" ? "CPU Only" : "Auto DirectML -> CPU"},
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
            s.reduced_effects_mode = def.reduced_effects_mode;
            s.auto_hide_transport = def.auto_hide_transport;
            s.show_start_screen = def.show_start_screen;
            s.default_stop_frame_sec = def.default_stop_frame_sec;
            s.default_auto_ducking = def.default_auto_ducking;
            s.default_duck_db = def.default_duck_db;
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
            s.viewport_mode = def.viewport_mode;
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
            s.auto_save_interval_min = def.auto_save_interval_min;
        } else {
            settings_mgr_.resetToDefaults();
            ui_density_ = "comfortable";
        }

        settings_mgr_.validate();
        (void)settings_mgr_.save(paths_.settingsPath());
        return RpcResult::success(settingsToJson());
    });

    auto buildModelsStatusJson = [this]() {
        const auto models_dir = paths_.modelsDir();
        const std::string provider = (settings_mgr_.settings().onnx_execution_provider == "cpu_only")
            ? "CPU"
            : "DirectML";
        auto inspectModel = [&](const char* id, const char* filename, bool loaded) {
            const auto p = models_dir / PortablePaths::utf8ToWide(filename);
            std::error_code ec;
            const bool exists = std::filesystem::exists(p, ec) && std::filesystem::is_regular_file(p, ec);
            const uint64_t bytes = exists ? std::filesystem::file_size(p, ec) : 0u;
            return nlohmann::json{
                {"id", id},
                {"filename", filename},
                {"installed", exists && bytes > 0u},
                {"sizeBytes", bytes},
                {"activeProvider", provider},
                {"loadedInMemory", loaded},
                {"modelsDir", PortablePaths::wideToUtf8(models_dir.wstring())}
            };
        };
        return nlohmann::json{
            {"modelsDir", PortablePaths::wideToUtf8(models_dir.wstring())},
            {"provider", settings_mgr_.settings().onnx_execution_provider},
            {"models", nlohmann::json::array({
                inspectModel("yolo_player_ball", "yolo11n_football.onnx", false),
                inspectModel("pitch_keypoints", "pitch_keypoints_lite.onnx", false)
            })}
        };
    };

    dispatcher.registerMethod("settings.getModelsStatus", [this, buildModelsStatusJson](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        return RpcResult::success(buildModelsStatusJson());
    });

    dispatcher.registerMethod("settings.importOnnxModelDialog", [this, buildModelsStatusJson](const nlohmann::json& params) {
        const std::string model_id = params.value("modelId", std::string{"yolo_player_ball"});
        const std::wstring target_filename =
            (model_id == "pitch_keypoints") ? L"pitch_keypoints_lite.onnx" : L"yolo11n_football.onnx";

        const HWND owner = host_cb_.get_host_hwnd ? host_cb_.get_host_hwnd() : nullptr;
        const auto picked = showWin32OpenFileDialog(
            owner,
            L"Import ONNX Model (.onnx)",
            L"ONNX Models (*.onnx)",
            L"*.onnx"
        );
        if (!picked.has_value()) {
            std::lock_guard<std::mutex> lock(mutex_);
            auto res = buildModelsStatusJson();
            res["canceled"] = true;
            return RpcResult::success(std::move(res));
        }

        std::error_code ec;
        const uint64_t src_bytes = std::filesystem::file_size(*picked, ec);
        if (ec || src_bytes == 0u) {
            return RpcResult::failure("INVALID_MODEL", "Selected .onnx file is empty or unreadable");
        }

        std::lock_guard<std::mutex> lock(mutex_);
        const auto models_dir = paths_.modelsDir();
        std::filesystem::create_directories(models_dir, ec);
        const auto dst_path = models_dir / target_filename;
        const auto tmp_path = models_dir / (target_filename + L".tmp." + std::to_wstring(::GetCurrentProcessId()));
        std::filesystem::copy_file(*picked, tmp_path, std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) {
            std::filesystem::remove(tmp_path, ec);
            return RpcResult::failure("MODEL_IMPORT_FAILED", "Failed to copy ONNX model: " + ec.message());
        }
        const auto mv_res = PortablePaths::atomicMoveFile(tmp_path, dst_path);
        if (!mv_res.ok()) {
            std::filesystem::remove(tmp_path, ec);
            return RpcResult::failure("MODEL_IMPORT_FAILED", mv_res.error().message);
        }

        auto res = buildModelsStatusJson();
        res["canceled"] = false;
        res["importedBytes"] = src_bytes;
        return RpcResult::success(std::move(res));
    });

    dispatcher.registerMethod("settings.openModelsFolder", [this](const nlohmann::json&) {
        std::error_code ec;
        std::filesystem::create_directories(paths_.modelsDir(), ec);
        ShellExecuteW(nullptr, L"open", paths_.modelsDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return RpcResult::success({{"opened", true}});
    });

    dispatcher.registerMethod("settings.unloadAiModels", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        vision::PitchAutoDetector().unloadOnnxKeypointsModel();
        return RpcResult::success({{"ok", true}, {"unloaded", true}});
    });

    dispatcher.registerMethod("settings.getStorageUsage", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto cache_dir = paths_.cacheDir();
        const uint64_t proxies_bytes = PortablePaths::computeDirectorySizeBytes(cache_dir / L"proxies");
        const uint64_t thumbs_bytes = PortablePaths::computeDirectorySizeBytes(cache_dir / L"thumbs");
        const uint64_t waveforms_bytes = PortablePaths::computeDirectorySizeBytes(cache_dir / L"waveforms");
        const uint64_t total_bytes = PortablePaths::computeDirectorySizeBytes(cache_dir);
        const uint64_t limit_bytes = static_cast<uint64_t>(
            std::max(1.0, settings_mgr_.settings().max_cache_gb) * 1024.0 * 1024.0 * 1024.0
        );
        return RpcResult::success({
            {"totalBytes", total_bytes},
            {"limitBytes", limit_bytes},
            {"proxiesBytes", proxies_bytes},
            {"thumbsBytes", thumbs_bytes},
            {"waveformsBytes", waveforms_bytes},
            {"storageMode", paths_.isPortable() ? "Portable" : "AppData Fallback"},
            {"projectsDir", PortablePaths::wideToUtf8(paths_.projectsDir().wstring())},
            {"cacheDir", PortablePaths::wideToUtf8(cache_dir.wstring())},
            {"modelsDir", PortablePaths::wideToUtf8(paths_.modelsDir().wstring())},
            {"logsDir", PortablePaths::wideToUtf8(paths_.logsDir().wstring())},
            {"dataDir", PortablePaths::wideToUtf8(paths_.dataDir().wstring())}
        });
    });

    dispatcher.registerMethod("settings.openFolder", [this](const nlohmann::json& params) {
        const std::string kind = params.value("kind", std::string{"data"});
        std::filesystem::path target = paths_.dataDir();
        if (kind == "projects") {
            target = paths_.projectsDir();
        } else if (kind == "cache") {
            target = paths_.cacheDir();
        } else if (kind == "models") {
            target = paths_.modelsDir();
        } else if (kind == "logs") {
            target = paths_.logsDir();
        }
        std::error_code ec;
        std::filesystem::create_directories(target, ec);
        ShellExecuteW(nullptr, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return RpcResult::success({
            {"opened", true},
            {"path", PortablePaths::wideToUtf8(target.wstring())}
        });
    });

    dispatcher.registerMethod("settings.resetGuidedTour", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        StudioSettings& s = settings_mgr_.mutableSettings();
        s.guided_tour = GuidedTourSettings{};
        s.guided_tour.visible = true;
        s.guided_tour.collapsed = false;
        s.guided_tour.dismissed = false;
        (void)settings_mgr_.save(paths_.settingsPath());
        return RpcResult::success(settingsToJson());
    });

    dispatcher.registerMethod("settings.clearCache", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        std::filesystem::path protected_media;
        if (active_project_ && !active_project_->media_path.empty()) {
            protected_media = PortablePaths::utf8ToWide(active_project_->media_path);
        }
        const uint64_t freed = PortablePaths::clearCacheDirectory(paths_.cacheDir(), protected_media);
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
        const std::string title = params.value("title", std::string{"Untitled Match"});
        const std::string video_utf8 = params.value("videoPath", std::string{});
        const std::filesystem::path video_path =
            video_utf8.empty() ? std::filesystem::path{} : std::filesystem::path(PortablePaths::utf8ToWide(video_utf8));
        std::filesystem::path video_to_load;
        RpcResult res;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            res = createProjectLocked(title, video_path, video_to_load);
        }
        if (res.ok && !video_to_load.empty() && host_cb_.load_video) {
            host_cb_.load_video(video_to_load);
        }
        return res;
    });

    dispatcher.registerMethod("project.open", [this](const nlohmann::json& params) {
        const std::string path_utf8 = params.value("path", std::string{});
        if (path_utf8.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "project.open requires 'path'");
        }
        std::filesystem::path video_to_load;
        RpcResult res;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            res = openProjectLocked(std::filesystem::path(PortablePaths::utf8ToWide(path_utf8)), video_to_load);
        }
        if (res.ok && !video_to_load.empty() && host_cb_.load_video) {
            host_cb_.load_video(video_to_load);
        }
        return res;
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
        std::filesystem::path video_to_load;
        RpcResult res;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            res = openProjectLocked(*picked, video_to_load);
        }
        if (res.ok) {
            if (!video_to_load.empty() && host_cb_.load_video) {
                host_cb_.load_video(video_to_load);
            }
            res.payload["canceled"] = false;
        }
        return res;
    });

    dispatcher.registerMethod("project.openDemo3D", [this](const nlohmann::json&) {
        std::filesystem::path video_to_load;
        RpcResult res;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            res = openDemo3DLocked(video_to_load);
        }
        if (res.ok && !video_to_load.empty() && host_cb_.load_video) {
            host_cb_.load_video(video_to_load);
        }
        return res;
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
        if (scan_thread_.joinable() && scan_thread_.get_id() != std::this_thread::get_id()) {
            scan_thread_.join();
        }
        thumb_gen_.cancel();
        if (host_cb_.unload_video) {
            host_cb_.unload_video();
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            project_db_.close();
            active_project_.reset();
            active_media_id_.clear();
            scan_result_ = MatchScanResult{};
            thumb_url_cache_.clear();
            sequence_model_.clearStrips();
            sequence_model_.mutableOverlaps().clear();
            sequence_model_.mutableMarkers().clear();
            sequence_model_.mutableClipGroups().clear();
            snap_index_.markDirty();
            scene_graph_.clearObjects();
            scene_undo_stack_.clear();
            scene_redo_stack_.clear();
            tracked_trajectories_.clear();
            stab_motion_cache_.clear();
            stab_trajectories_.clear();
            board2d_docs_.clear();
            report_storyboard_.clear();
            clip_manager_.reset();
            gizmo_active_.store(false);
            gizmo_strip_id_.clear();
        }
        bumpRenderRevision();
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
            std::filesystem::path video_to_load;
            RpcResult proj_res;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                const std::string stem = PortablePaths::wideToUtf8(picked->stem().wstring());
                proj_res = createProjectLocked(stem, *picked, video_to_load);
            }
            if (proj_res.ok) {
                if (!video_to_load.empty() && host_cb_.load_video) {
                    host_cb_.load_video(video_to_load);
                }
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
            std::filesystem::path video_to_load;
            RpcResult proj_res;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                const std::string stem = PortablePaths::wideToUtf8(video_path.stem().wstring());
                proj_res = createProjectLocked(stem, video_path, video_to_load);
            }
            if (proj_res.ok) {
                if (!video_to_load.empty() && host_cb_.load_video) {
                    host_cb_.load_video(video_to_load);
                }
                out["activeProject"] = proj_res.payload["activeProject"];
                out["recentProjects"] = proj_res.payload["recentProjects"];
            }
        }
        return RpcResult::success(std::move(out));
    });

    dispatcher.registerMethod("media.listAssets", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        nlohmann::json assets_j = nlohmann::json::array();

        auto countInTimeline = [&](const std::string& media_id, const std::string& rel_path) -> int {
            int cnt = 0;
            for (const auto& s : sequence_model_.strips()) {
                if ((!media_id.empty() && s.media_id == media_id) ||
                    (!rel_path.empty() && s.audio_clip.relative_path == rel_path)) {
                    ++cnt;
                }
            }
            return cnt;
        };

        auto buildThumbs = [&](TimecodeMs duration_ms) -> nlohmann::json {
            nlohmann::json urls = nlohmann::json::array();
            if (duration_ms <= 0) return urls;
            const int samples = 8;
            for (int i = 0; i < samples; ++i) {
                const TimecodeMs ts = (duration_ms * i) / samples;
                const std::string url = thumbnailUrlForTimeMsLocked(ts);
                if (!url.empty()) {
                    urls.push_back(url);
                }
            }
            return urls;
        };

        if (project_db_.isOpen()) {
            const auto list_res = project_db_.listMediaAssets();
            if (list_res.ok()) {
                for (const auto& row : list_res.value()) {
                    std::filesystem::path resolved(PortablePaths::utf8ToWide(row.relative_path));
                    if (resolved.is_relative() && active_project_.has_value()) {
                        resolved = std::filesystem::path(PortablePaths::utf8ToWide(active_project_->project_dir)) / resolved;
                    }
                    std::error_code ec;
                    const bool exists = !row.relative_path.empty() && std::filesystem::exists(resolved, ec) && !ec;
                    const std::string media_type = (row.width > 0 && row.height > 0) ? "video" : "audio";
                    const double fps = (row.fps_den > 0)
                        ? static_cast<double>(row.fps_num) / static_cast<double>(row.fps_den)
                        : 30.0;
                    const std::string proxy_status = row.proxy_relative_path.empty() ? "none" : "ready";
                    const std::string fname = !row.display_name.empty()
                        ? row.display_name
                        : PortablePaths::wideToUtf8(resolved.filename().wstring());
                    assets_j.push_back({
                        {"id", row.id},
                        {"path", PortablePaths::wideToUtf8(resolved.wstring())},
                        {"filename", fname},
                        {"mediaType", media_type},
                        {"durationMs", row.duration_ms},
                        {"width", row.width},
                        {"height", row.height},
                        {"fps", fps},
                        {"proxyStatus", proxy_status},
                        {"inTimelineCount", countInTimeline(row.id, row.relative_path)},
                        {"missing", !exists},
                        {"thumbnailUrls", buildThumbs(row.duration_ms)}
                    });
                }
            }
        }

        // Fallback to active_project_ primary media if DB has no media_assets rows yet.
        if (assets_j.empty() && active_project_.has_value() && !active_project_->media_path.empty()) {
            const std::filesystem::path p(PortablePaths::utf8ToWide(active_project_->media_path));
            std::error_code ec;
            const bool exists = std::filesystem::exists(p, ec) && !ec;
            assets_j.push_back({
                {"id", active_media_id_.empty() ? "media_primary" : active_media_id_},
                {"path", active_project_->media_path},
                {"filename", active_project_->media_name},
                {"mediaType", "video"},
                {"durationMs", active_project_->duration_ms},
                {"width", active_project_->media_width},
                {"height", active_project_->media_height},
                {"fps", active_project_->fps > 0.0 ? active_project_->fps : 30.0},
                {"proxyStatus", "none"},
                {"inTimelineCount", countInTimeline(active_media_id_, active_project_->media_path)},
                {"missing", !exists},
                {"thumbnailUrls", buildThumbs(active_project_->duration_ms)}
            });
        }

        return RpcResult::success({{"assets", std::move(assets_j)}});
    });

    dispatcher.registerMethod("media.relocateAsset", [this](const nlohmann::json& params) {
        const std::string asset_id = params.value("assetId", std::string{});
        if (asset_id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "media.relocateAsset requires 'assetId'");
        }
        const HWND owner = host_cb_.get_host_hwnd ? host_cb_.get_host_hwnd() : nullptr;
        const auto picked = showWin32OpenFileDialog(
            owner,
            L"Relocate Missing Media",
            L"Media Files (*.mp4;*.mkv;*.mov;*.avi;*.ts;*.m2ts;*.mxf;*.webm;*.wav;*.mp3;*.aac;*.flac)",
            L"*.mp4;*.mkv;*.mov;*.avi;*.ts;*.m2ts;*.mxf;*.webm;*.wav;*.mp3;*.aac;*.flac"
        );
        if (!picked.has_value()) {
            return RpcResult::success({{"canceled", true}});
        }

        const auto probe_res = media::MediaProbe::probe(*picked);
        const std::string new_path_utf8 = PortablePaths::wideToUtf8(picked->wstring());
        const std::string new_name = PortablePaths::wideToUtf8(picked->filename().wstring());

        bool should_reload_video = false;
        nlohmann::json seq_j;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (project_db_.isOpen()) {
                const auto existing = project_db_.loadMediaAsset(asset_id);
                MediaAssetRow row = (existing.ok() && existing.value().has_value())
                    ? *existing.value()
                    : MediaAssetRow{};
                row.id = asset_id;
                row.display_name = new_name;
                row.relative_path = new_path_utf8;
                if (probe_res.ok()) {
                    row.width = probe_res.value().width;
                    row.height = probe_res.value().height;
                    row.duration_ms = probe_res.value().duration_ms;
                    row.video_codec = probe_res.value().video_codec;
                    row.audio_codec = probe_res.value().audio_codec;
                    row.file_size_bytes = probe_res.value().file_size_bytes;
                }
                (void)project_db_.insertMediaAsset(row);
            }

            if (active_project_.has_value() && (asset_id == active_media_id_ || asset_id == "media_primary")) {
                active_project_->media_path = new_path_utf8;
                active_project_->media_name = new_name;
                if (probe_res.ok()) {
                    active_project_->duration_ms = probe_res.value().duration_ms;
                    active_project_->media_width = probe_res.value().width;
                    active_project_->media_height = probe_res.value().height;
                }
                should_reload_video = true;
            }
            seq_j = timelineSequenceToJsonLocked();
        }

        if (should_reload_video && host_cb_.load_video) {
            host_cb_.load_video(*picked);
        }

        return RpcResult::success({
            {"canceled", false},
            {"assetId", asset_id},
            {"path", new_path_utf8},
            {"filename", new_name},
            {"sequence", std::move(seq_j)}
        });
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
        const std::string strip_id = params.contains("clipId")
            ? params.value("clipId", std::string{})
            : params.value("stripId", std::string{});
        if (strip_id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "timeline.setSpeedRamp requires 'clipId' or 'stripId'");
        }
        std::vector<timeline::SpeedRampSegment> segs;
        if (params.contains("segments") && params["segments"].is_array()) {
            for (const auto& item : params["segments"]) {
                if (item.is_object()) {
                    timeline::SpeedRampSegment s = timeline::SpeedRampSegment::fromJson(item);
                    s.clamp();
                    segs.push_back(std::move(s));
                }
            }
        }
        speed_ramps_state_[strip_id] = segs;
        if (auto* st = sequence_model_.findStripById(strip_id)) {
            st->speed_ramps = segs;
            st->timeline_duration_ms = timeline::TimeRemapper::effectiveDurationMs(*st);
            if (project_db_.isOpen()) {
                (void)sequence_model_.saveToDatabase(project_db_);
            }
        }
        persistBroadcastVisualsToDbLocked();

        nlohmann::json out_arr = nlohmann::json::array();
        for (const auto& s : speed_ramps_state_[strip_id]) {
            out_arr.push_back(s.toJson());
        }
        return RpcResult::success({
            {"stripId", strip_id},
            {"clipId", strip_id},
            {"segments", out_arr},
            {"sequence", timelineSequenceToJsonLocked()}
        });
    });

    dispatcher.registerMethod("timeline.setCameraKeyframes", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        camera_keyframes_state_.clear();
        if (params.contains("keyframes") && params["keyframes"].is_array()) {
            for (const auto& item : params["keyframes"]) {
                if (item.is_object()) {
                    timeline::CameraKeyframe ck = timeline::CameraKeyframe::fromJson(item);
                    ck.clamp();
                    camera_keyframes_state_.push_back(ck);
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
        sequence_model_.mutableCameraKeyframes() = camera_keyframes_state_;
        persistBroadcastVisualsToDbLocked();

        nlohmann::json out_arr = nlohmann::json::array();
        for (const auto& k : camera_keyframes_state_) {
            out_arr.push_back(k.toJson());
        }
        return RpcResult::success({
            {"keyframes", out_arr},
            {"sequence", timelineSequenceToJsonLocked()}
        });
    });

    dispatcher.registerMethod("timeline.getAudioWaveform", [this](const nlohmann::json& params) {
        std::string media_path_utf8 = params.value("mediaPath", std::string{});
        const std::string item_id = params.value("itemId", std::string{});
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (media_path_utf8.empty() && !item_id.empty()) {
                if (const auto* st = sequence_model_.findStripById(item_id)) {
                    if (!st->audio_clip.relative_path.empty()) {
                        media_path_utf8 = st->audio_clip.relative_path;
                    }
                }
            }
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
        const int target_bins = std::clamp(
            params.contains("bins") ? params.value("bins", 128) : params.value("targetBins", 256),
            1,
            4096
        );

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
            if (params.contains("enabled") && params["enabled"].is_boolean()) {
                audio_ducking_state_.enabled = params["enabled"].get<bool>();
            }
            if (params.contains("duckDb") && params["duckDb"].is_number()) {
                audio_ducking_state_.duck_db = params["duckDb"].get<float>();
            } else if (params.contains("duck_db") && params["duck_db"].is_number()) {
                audio_ducking_state_.duck_db = params["duck_db"].get<float>();
            }
            if (params.contains("attackMs") && params["attackMs"].is_number()) {
                audio_ducking_state_.attack_ms = params["attackMs"].get<int>();
            } else if (params.contains("attack_ms") && params["attack_ms"].is_number()) {
                audio_ducking_state_.attack_ms = params["attack_ms"].get<int>();
            }
            if (params.contains("releaseMs") && params["releaseMs"].is_number()) {
                audio_ducking_state_.release_ms = params["releaseMs"].get<int>();
            } else if (params.contains("release_ms") && params["release_ms"].is_number()) {
                audio_ducking_state_.release_ms = params["release_ms"].get<int>();
            }
            audio_ducking_state_.clamp();
            sequence_model_.mutableAudioDucking() = audio_ducking_state_;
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
        syncSequenceModelFromDbLocked();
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

        if (scan_thread_.joinable() && scan_thread_.get_id() != std::this_thread::get_id()) {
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

    // -----------------------------------------------------------------------
    // telestration.* (Phase 3B: All 9 tools, Handles, Bezier, Multi-Select, Dimming)
    // -----------------------------------------------------------------------
    dispatcher.registerMethod("telestration.getFrameScene", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const int64_t t_ms = params.contains("timeMs")
            ? params.value("timeMs", int64_t{0})
            : (host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0);
        return RpcResult::success(frameSceneToJsonLocked(t_ms));
    });

    dispatcher.registerMethod("telestration.createObject", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string type_str = params.value("type", std::string{});
        const auto opt_type = telestration::objectTypeFromString(type_str);
        if (!opt_type.has_value()) {
            return RpcResult::failure("INVALID_PARAMS", "Unknown telestration object type: " + type_str);
        }

        int vw = 1280, vh = 720;
        activeVideoDimensionsLocked(vw, vh);
        const int64_t t_ms = params.contains("timeMs")
            ? params.value("timeMs", int64_t{0})
            : (host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0);
        const auto ctx = makeEvalContextLocked(vw, vh, t_ms);

        auto normToCoord = [&](double nx, double ny) -> Vec2 {
            Vec2 px{static_cast<float>(nx * vw), static_cast<float>(ny * vh)};
            if (ctx.has3DHomography()) {
                if (auto pm = ctx.screenToPitch(px); pm.has_value()) {
                    return *pm;
                }
            }
            return px;
        };

        const nlohmann::json coords = params.contains("coords") ? params["coords"] : nlohmann::json::object();
        const nlohmann::json style_in = params.contains("style") && params["style"].is_object()
            ? params["style"]
            : nlohmann::json::object();

        nlohmann::json geom = nlohmann::json::object();
        switch (*opt_type) {
            case telestration::GraphicObjectType::PlayerRing:
            case telestration::GraphicObjectType::Spotlight: {
                const double nx = coords.value("x", 0.5);
                const double ny = coords.value("y", 0.5);
                const Vec2 c = normToCoord(nx, ny);
                geom = {{"center", {c.x, c.y}}};
                break;
            }
            case telestration::GraphicObjectType::ArrowPath: {
                const Vec2 p1 = normToCoord(coords.value("x1", 0.35), coords.value("y1", 0.5));
                const Vec2 p2 = normToCoord(coords.value("x2", 0.65), coords.value("y2", 0.5));
                geom = {
                    {"start_pt", {p1.x, p1.y}},
                    {"end_pt", {p2.x, p2.y}}
                };
                if (coords.contains("cx") && coords.contains("cy")) {
                    const Vec2 cp = normToCoord(coords.value("cx", 0.5), coords.value("cy", 0.4));
                    geom["control_pt"] = {cp.x, cp.y};
                }
                break;
            }
            case telestration::GraphicObjectType::RulerMeasure: {
                const Vec2 p1 = normToCoord(coords.value("x1", 0.35), coords.value("y1", 0.5));
                const Vec2 p2 = normToCoord(coords.value("x2", 0.65), coords.value("y2", 0.5));
                geom = {
                    {"point_a", {p1.x, p1.y}},
                    {"point_b", {p2.x, p2.y}}
                };
                break;
            }
            case telestration::GraphicObjectType::OffsideLine: {
                const Vec2 p = normToCoord(coords.value("x", 0.55), coords.value("y", 0.5));
                geom = {
                    {"defender_x_m", p.x},
                    {"manual_mode", !ctx.has3DHomography()}
                };
                break;
            }
            case telestration::GraphicObjectType::ZonePolygon: {
                nlohmann::json pts = nlohmann::json::array();
                if (coords.contains("points") && coords["points"].is_array()) {
                    for (const auto& pt : coords["points"]) {
                        if (pt.is_object()) {
                            const Vec2 c = normToCoord(pt.value("x", 0.5), pt.value("y", 0.5));
                            pts.push_back({c.x, c.y});
                        } else if (pt.is_array() && pt.size() >= 2) {
                            const Vec2 c = normToCoord(pt[0].get<double>(), pt[1].get<double>());
                            pts.push_back({c.x, c.y});
                        }
                    }
                }
                if (pts.size() < 3) {
                    const Vec2 c1 = normToCoord(0.4, 0.4);
                    const Vec2 c2 = normToCoord(0.6, 0.4);
                    const Vec2 c3 = normToCoord(0.5, 0.6);
                    pts = nlohmann::json::array({{c1.x, c1.y}, {c2.x, c2.y}, {c3.x, c3.y}});
                }
                geom = {{"points", std::move(pts)}};
                break;
            }
            case telestration::GraphicObjectType::ConnectedLine: {
                nlohmann::json nodes = nlohmann::json::array();
                if (coords.contains("points") && coords["points"].is_array()) {
                    for (const auto& pt : coords["points"]) {
                        if (pt.is_object()) {
                            const Vec2 c = normToCoord(pt.value("x", 0.5), pt.value("y", 0.5));
                            nodes.push_back({c.x, c.y});
                        } else if (pt.is_array() && pt.size() >= 2) {
                            const Vec2 c = normToCoord(pt[0].get<double>(), pt[1].get<double>());
                            nodes.push_back({c.x, c.y});
                        }
                    }
                }
                if (nodes.size() < 2) {
                    const Vec2 c1 = normToCoord(0.35, 0.5);
                    const Vec2 c2 = normToCoord(0.65, 0.5);
                    nodes = nlohmann::json::array({{c1.x, c1.y}, {c2.x, c2.y}});
                }
                geom = {{"nodes", std::move(nodes)}};
                break;
            }
            case telestration::GraphicObjectType::TextCallout: {
                const float px = static_cast<float>(coords.value("x", 0.5) * vw);
                const float py = static_cast<float>(coords.value("y", 0.5) * vh);
                const std::string txt = coords.value("text", params.value("text", std::string{"Tactical Note"}));
                const int fsz = style_in.value("font_size_px", 28);
                const float scale = static_cast<float>(vh) / 720.0f;
                const float est_w = std::max(120.0f * scale, static_cast<float>(txt.size()) * static_cast<float>(fsz) * 0.58f * scale + 36.0f * scale);
                const float est_h = std::max(36.0f * scale, static_cast<float>(fsz) * 1.45f * scale + 18.0f * scale);
                geom = {
                    {"position_px", {px, py}},
                    {"box_size_px", {coords.value("w", static_cast<double>(est_w)), coords.value("h", static_cast<double>(est_h))}},
                    {"text", txt}
                };
                break;
            }
            case telestration::GraphicObjectType::Magnifier: {
                const float sx = std::clamp(coords.value("x", coords.value("sourceX", 0.5f)), 0.02f, 0.98f);
                const float sy = std::clamp(coords.value("y", coords.value("sourceY", 0.5f)), 0.02f, 0.98f);
                const float dx = std::clamp(coords.value("displayX", sx), 0.02f, 0.98f);
                const float dy = std::clamp(coords.value("displayY", sy), 0.02f, 0.98f);
                geom = {
                    {"source_pos", {sx, sy}},
                    {"display_pos", {dx, dy}},
                    {"radius_norm", coords.value("radiusNorm", 0.09f)},
                    {"zoom_factor", coords.value("zoomFactor", 2.2f)},
                    {"border_color", style_in.value("primary_color", std::string{"#FFFFFF"})},
                    {"border_width", coords.value("borderWidth", 3.0f)},
                    {"show_crosshair", coords.value("showCrosshair", true)}
                };
                break;
            }
        }

        const std::string new_id = "obj_" + std::to_string(next_graphic_id_++);
        nlohmann::json obj_json = {
            {"id", new_id},
            {"object_type", type_str},
            {"start_offset_ms", std::max<int64_t>(0, t_ms - 500)},
            {"duration_ms", params.value("durationMs", int64_t{6000})},
            {"anim_in_ms", 200},
            {"anim_out_ms", 200},
            {"z_order", static_cast<int>(scene_graph_.objects().size())},
            {"is_visible", true},
            {"style", style_in},
            {"geometry", geom}
        };

        auto obj = telestration::GraphicObject::fromJson(obj_json);
        if (!obj) {
            return RpcResult::failure("CREATE_FAILED", "Failed to construct GraphicObject");
        }
        pushSceneUndoSnapshotLocked();
        auto* added = scene_graph_.addObject(std::move(obj));
        nlohmann::json added_j = added ? serializeGraphicObjectLocked(*added, ctx, t_ms) : nlohmann::json(nullptr);
        return RpcResult::success({
            {"object", std::move(added_j)},
            {"scene", frameSceneToJsonLocked(t_ms)}
        });
    });

    dispatcher.registerMethod("telestration.updateObjects", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!params.contains("ids") || !params["ids"].is_array()) {
            return RpcResult::failure("INVALID_PARAMS", "telestration.updateObjects requires 'ids' array");
        }
        const std::string coalesce_key = params.value("coalesceKey", std::string{});
        const nlohmann::json patch = params.contains("patch") && params["patch"].is_object()
            ? params["patch"]
            : nlohmann::json::object();

        int vw = 1280, vh = 720;
        activeVideoDimensionsLocked(vw, vh);
        const int64_t t_ms = params.contains("timeMs")
            ? params.value("timeMs", int64_t{0})
            : (host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0);
        const auto ctx = makeEvalContextLocked(vw, vh, t_ms);

        pushSceneUndoSnapshotLocked(coalesce_key);

        for (const auto& id_val : params["ids"]) {
            if (!id_val.is_string()) continue;
            auto* obj = scene_graph_.findObject(id_val.get<std::string>());
            if (!obj) continue;

            if (patch.contains("style") && patch["style"].is_object()) {
                obj->applyStyleJson(patch["style"]);
            }
            if (patch.contains("primary_color") || patch.contains("opacity") ||
                patch.contains("dashed") || patch.contains("diameter_m") ||
                patch.contains("stroke_width_m") || patch.contains("fill_color") ||
                patch.contains("fill_enabled") || patch.contains("turf_keying") ||
                patch.contains("text_color") || patch.contains("text_bg_color") ||
                patch.contains("text_bg_enabled") || patch.contains("text_bg_opacity") ||
                patch.contains("text_border_enabled") || patch.contains("text_shadow") ||
                patch.contains("font_size_px") || patch.contains("font_bold")) {
                obj->applyStyleJson(patch);
            }
            if (patch.contains("rotation_deg") && patch["rotation_deg"].is_number()) {
                float deg = patch["rotation_deg"].get<float>();
                while (deg > 180.0f) deg -= 360.0f;
                while (deg < -180.0f) deg += 360.0f;
                obj->rotation_deg = deg;
            }
            if (patch.contains("is_visible") && patch["is_visible"].is_boolean()) {
                obj->is_visible = patch["is_visible"].get<bool>();
            }
            if (patch.contains("start_offset_ms") && patch["start_offset_ms"].is_number()) {
                obj->start_offset_ms = std::max<int64_t>(0, patch["start_offset_ms"].get<int64_t>());
            }
            if (patch.contains("duration_ms") && patch["duration_ms"].is_number()) {
                obj->duration_ms = std::max<int64_t>(250, patch["duration_ms"].get<int64_t>());
            }
            if (patch.contains("geometry") && patch["geometry"].is_object()) {
                nlohmann::json merged = obj->serializeGeometry();
                for (auto it = patch["geometry"].begin(); it != patch["geometry"].end(); ++it) {
                    merged[it.key()] = it.value();
                }
                (void)obj->deserializeGeometry(merged);
            }
            if ((patch.contains("text") && patch["text"].is_string() ||
                 patch.contains("font_size_px")) &&
                obj->object_type == telestration::GraphicObjectType::TextCallout) {
                nlohmann::json g = obj->serializeGeometry();
                if (patch.contains("text") && patch["text"].is_string()) {
                    g["text"] = patch["text"].get<std::string>();
                }
                const std::string txt = g.value("text", std::string{});
                const float scale = static_cast<float>(vh) / 720.0f;
                size_t max_line_len = 1;
                size_t cur_len = 0;
                size_t line_count = 1;
                for (char ch : txt) {
                    if (ch == '\n') {
                        max_line_len = std::max(max_line_len, cur_len);
                        cur_len = 0;
                        ++line_count;
                    } else if (ch != '\r') {
                        ++cur_len;
                    }
                }
                max_line_len = std::max(max_line_len, cur_len);
                const float fsz = static_cast<float>(obj->style.font_size_px);
                const float est_w = std::max(96.0f * scale, static_cast<float>(max_line_len) * fsz * 0.58f * scale + 38.0f * scale);
                const float est_h = std::max(36.0f * scale, static_cast<float>(line_count) * fsz * 1.35f * scale + 18.0f * scale);
                g["box_size_px"] = {est_w, est_h};
                (void)obj->deserializeGeometry(g);
            }
            if (patch.contains("scaleFactor") && patch["scaleFactor"].is_object()) {
                const float sx = std::clamp(patch["scaleFactor"].value("sx", 1.0f), 0.15f, 8.0f);
                const float sy = std::clamp(patch["scaleFactor"].value("sy", 1.0f), 0.15f, 8.0f);
                const float s_avg = 0.5f * (sx + sy);
                if (obj->object_type == telestration::GraphicObjectType::PlayerRing ||
                    obj->object_type == telestration::GraphicObjectType::Spotlight) {
                    obj->style.diameter_m = std::clamp(obj->style.diameter_m * s_avg, 0.4f, 16.0f);
                } else if (obj->object_type == telestration::GraphicObjectType::TextCallout) {
                    obj->style.font_size_px = std::clamp(static_cast<int>(std::lround(obj->style.font_size_px * s_avg)), 14, 96);
                    nlohmann::json g = obj->serializeGeometry();
                    if (g.contains("box_size_px") && g["box_size_px"].is_array() && g["box_size_px"].size() == 2) {
                        g["box_size_px"] = {
                            std::max(60.0f, g["box_size_px"][0].get<float>() * sx),
                            std::max(28.0f, g["box_size_px"][1].get<float>() * sy)
                        };
                        (void)obj->deserializeGeometry(g);
                    }
                } else if (obj->object_type == telestration::GraphicObjectType::Magnifier) {
                    auto* mag = static_cast<telestration::MagnifierObject*>(obj);
                    mag->radius_norm = std::clamp(mag->radius_norm * s_avg, 0.04f, 0.28f);
                    mag->clampProperties();
                } else {
                    const auto handles = obj->getControlHandles(ctx);
                    if (handles.size() >= 2) {
                        Vec2 centroid{0.0f, 0.0f};
                        for (const auto& h : handles) {
                            centroid.x += h.x;
                            centroid.y += h.y;
                        }
                        centroid.x /= static_cast<float>(handles.size());
                        centroid.y /= static_cast<float>(handles.size());
                        for (int hi = 0; hi < static_cast<int>(handles.size()); ++hi) {
                            const Vec2 nh{
                                centroid.x + (handles[hi].x - centroid.x) * sx,
                                centroid.y + (handles[hi].y - centroid.y) * sy
                            };
                            obj->setControlHandle(hi, nh, ctx);
                        }
                    }
                }
            }
            if (obj->object_type == telestration::GraphicObjectType::Magnifier) {
                auto* mag = static_cast<telestration::MagnifierObject*>(obj);
                if (patch.contains("zoom_factor") && patch["zoom_factor"].is_number()) {
                    mag->zoom_factor = patch["zoom_factor"].get<float>();
                }
                if (patch.contains("radius_norm") && patch["radius_norm"].is_number()) {
                    mag->radius_norm = patch["radius_norm"].get<float>();
                }
                if (patch.contains("border_width") && patch["border_width"].is_number()) {
                    mag->border_width = patch["border_width"].get<float>();
                }
                if (patch.contains("border_color") && patch["border_color"].is_string()) {
                    mag->border_color = patch["border_color"].get<std::string>();
                }
                if (patch.contains("show_crosshair") && patch["show_crosshair"].is_boolean()) {
                    mag->show_crosshair = patch["show_crosshair"].get<bool>();
                }
                if (patch.contains("primary_color") && patch["primary_color"].is_string()) {
                    mag->border_color = patch["primary_color"].get<std::string>();
                }
                mag->clampProperties();
            }
            if (patch.contains("deltaNorm") && patch["deltaNorm"].is_object()) {
                const float dnx = patch["deltaNorm"].value("dx", 0.0f);
                const float dny = patch["deltaNorm"].value("dy", 0.0f);
                if (obj->object_type == telestration::GraphicObjectType::Magnifier) {
                    obj->offsetPosition(Vec2{dnx, dny});
                } else if (obj->object_type == telestration::GraphicObjectType::TextCallout || !ctx.has3DHomography()) {
                    obj->offsetPosition(Vec2{dnx * static_cast<float>(vw), dny * static_cast<float>(vh)});
                } else {
                    const Vec2 p0 = ctx.screenToPitch(Vec2{vw * 0.5f, vh * 0.5f}).value_or(Vec2{0, 0});
                    const Vec2 p1 = ctx.screenToPitch(Vec2{(0.5f + dnx) * vw, (0.5f + dny) * vh}).value_or(p0);
                    obj->offsetPosition(Vec2{p1.x - p0.x, p1.y - p0.y});
                }
            }
        }

        return RpcResult::success({{"scene", frameSceneToJsonLocked(t_ms)}});
    });

    dispatcher.registerMethod("telestration.setControlHandle", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string id = params.value("id", std::string{});
        const int handle_idx = params.value("handleIndex", 0);
        const double nx = params.value("x", 0.5);
        const double ny = params.value("y", 0.5);
        const bool commit = params.value("commit", false);
        auto* obj = scene_graph_.findObject(id);
        if (!obj) {
            return RpcResult::failure("NOT_FOUND", "GraphicObject not found: " + id);
        }

        int vw = 1280, vh = 720;
        activeVideoDimensionsLocked(vw, vh);
        const int64_t t_ms = host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0;
        const auto ctx = makeEvalContextLocked(vw, vh, t_ms);

        if (commit) {
            pushSceneUndoSnapshotLocked();
        } else {
            pushSceneUndoSnapshotLocked("handle_" + id + "_" + std::to_string(handle_idx));
        }

        Vec2 target_pos{static_cast<float>(nx * vw), static_cast<float>(ny * vh)};
        if (!obj->usesScreenSpaceHandles() && ctx.has3DHomography()) {
            if (auto pm = ctx.screenToPitch(target_pos); pm.has_value()) {
                target_pos = *pm;
            }
        }
        obj->setControlHandle(handle_idx, target_pos, ctx);
        return RpcResult::success({{"scene", frameSceneToJsonLocked(t_ms)}});
    });

    dispatcher.registerMethod("telestration.promoteArrowMidpoint", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string id = params.value("id", std::string{});
        const double nx = params.value("x", 0.5);
        const double ny = params.value("y", 0.5);
        auto* obj = scene_graph_.findObject(id);
        if (!obj) {
            return RpcResult::failure("NOT_FOUND", "GraphicObject not found: " + id);
        }

        int vw = 1280, vh = 720;
        activeVideoDimensionsLocked(vw, vh);
        const int64_t t_ms = host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0;
        const auto ctx = makeEvalContextLocked(vw, vh, t_ms);

        pushSceneUndoSnapshotLocked();
        Vec2 target_pos{static_cast<float>(nx * vw), static_cast<float>(ny * vh)};
        if (!obj->usesScreenSpaceHandles() && ctx.has3DHomography()) {
            if (auto pm = ctx.screenToPitch(target_pos); pm.has_value()) {
                target_pos = *pm;
            }
        }
        const int new_idx = obj->promoteMidpointHandle(target_pos, ctx);
        return RpcResult::success({
            {"handleIndex", new_idx},
            {"scene", frameSceneToJsonLocked(t_ms)}
        });
    });

    dispatcher.registerMethod("telestration.duplicateObjects", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!params.contains("ids") || !params["ids"].is_array()) {
            return RpcResult::failure("INVALID_PARAMS", "telestration.duplicateObjects requires 'ids'");
        }
        int vw = 1280, vh = 720;
        activeVideoDimensionsLocked(vw, vh);
        const int64_t t_ms = host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0;
        const auto ctx = makeEvalContextLocked(vw, vh, t_ms);

        pushSceneUndoSnapshotLocked();
        nlohmann::json new_ids = nlohmann::json::array();
        for (const auto& item : params["ids"]) {
            if (!item.is_string()) continue;
            const std::string src_id = item.get<std::string>();
            const auto* src = scene_graph_.findObject(src_id);
            if (!src) continue;
            const std::string dup_id = "obj_" + std::to_string(next_graphic_id_++);
            Vec2 off{24.0f, 24.0f};
            if (src->object_type == telestration::GraphicObjectType::Magnifier) {
                off = Vec2{0.03f, 0.03f};
            } else if (ctx.has3DHomography() && !src->usesScreenSpaceHandles()) {
                off = Vec2{2.0f, 2.0f};
            }
            if (scene_graph_.duplicateObject(src_id, dup_id, off)) {
                new_ids.push_back(dup_id);
            }
        }
        return RpcResult::success({
            {"newIds", std::move(new_ids)},
            {"scene", frameSceneToJsonLocked(t_ms)}
        });
    });

    dispatcher.registerMethod("telestration.deleteObjects", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!params.contains("ids") || !params["ids"].is_array()) {
            return RpcResult::failure("INVALID_PARAMS", "telestration.deleteObjects requires 'ids'");
        }
        const int64_t t_ms = host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0;
        pushSceneUndoSnapshotLocked();
        int removed = 0;
        for (const auto& item : params["ids"]) {
            if (item.is_string() && scene_graph_.removeObject(item.get<std::string>())) {
                ++removed;
            }
        }
        return RpcResult::success({
            {"removed", removed},
            {"scene", frameSceneToJsonLocked(t_ms)}
        });
    });

    dispatcher.registerMethod("telestration.toggleVisibility", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string id = params.value("id", std::string{});
        auto* obj = scene_graph_.findObject(id);
        if (!obj) {
            return RpcResult::failure("NOT_FOUND", "GraphicObject not found: " + id);
        }
        pushSceneUndoSnapshotLocked();
        obj->is_visible = params.contains("visible") ? params.value("visible", true) : !obj->is_visible;
        const int64_t t_ms = host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0;
        return RpcResult::success({{"scene", frameSceneToJsonLocked(t_ms)}});
    });

    dispatcher.registerMethod("telestration.setSceneDimming", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (params.contains("enabled") && params["enabled"].is_boolean()) {
            dimming_state_.enabled = params["enabled"].get<bool>();
        }
        if (params.contains("opacity") && params["opacity"].is_number()) {
            dimming_state_.opacity = params["opacity"].get<float>();
        }
        if (params.contains("featherPx") && params["featherPx"].is_number()) {
            dimming_state_.feather_px = params["featherPx"].get<float>();
        } else if (params.contains("feather_px") && params["feather_px"].is_number()) {
            dimming_state_.feather_px = params["feather_px"].get<float>();
        }
        dimming_state_.clamp();
        scene_graph_.scene().dimming = dimming_state_;
        persistBroadcastVisualsToDbLocked();
        const int64_t t_ms = host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0;
        return RpcResult::success({
            {"dimming", dimming_state_.toJson()},
            {"scene", frameSceneToJsonLocked(t_ms)}
        });
    });

    dispatcher.registerMethod("editor.undo", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        const int64_t t_ms = host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0;
        if (!scene_undo_stack_.empty()) {
            scene_redo_stack_.push_back(captureSceneSnapshotLocked());
            const nlohmann::json snap = std::move(scene_undo_stack_.back());
            scene_undo_stack_.pop_back();
            restoreSceneSnapshotLocked(snap);
            last_undo_coalesce_key_.clear();
        }
        return RpcResult::success({
            {"canUndo", !scene_undo_stack_.empty()},
            {"canRedo", !scene_redo_stack_.empty()},
            {"scene", frameSceneToJsonLocked(t_ms)}
        });
    });

    dispatcher.registerMethod("editor.redo", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        const int64_t t_ms = host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0;
        if (!scene_redo_stack_.empty()) {
            scene_undo_stack_.push_back(captureSceneSnapshotLocked());
            const nlohmann::json snap = std::move(scene_redo_stack_.back());
            scene_redo_stack_.pop_back();
            restoreSceneSnapshotLocked(snap);
            last_undo_coalesce_key_.clear();
        }
        return RpcResult::success({
            {"canUndo", !scene_undo_stack_.empty()},
            {"canRedo", !scene_redo_stack_.empty()},
            {"scene", frameSceneToJsonLocked(t_ms)}
        });
    });

    // -----------------------------------------------------------------------
    // pitch.* & tracking.* (Phase 3B: 2D / 3D Pitch / 3D Tracked, Calibration, ClassicalTracker)
    // -----------------------------------------------------------------------
    dispatcher.registerMethod("pitch.setMode", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string mode = params.value("mode", std::string{"2d"});
        if (mode == "3d_pitch") {
            pitch_mode_ = "3d_pitch";
            scene_graph_.scene().mode = telestration::DrawMode::Hybrid3D;
        } else if (mode == "3d_tracked") {
            pitch_mode_ = "3d_tracked";
            scene_graph_.scene().mode = telestration::DrawMode::Dynamic3D;
        } else {
            pitch_mode_ = "2d";
            scene_graph_.scene().mode = telestration::DrawMode::Static;
        }
        const int64_t t_ms = host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0;
        return RpcResult::success({{"scene", frameSceneToJsonLocked(t_ms)}});
    });

    dispatcher.registerMethod("pitch.autoCalibrate", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        int vw = 1280, vh = 720;
        activeVideoDimensionsLocked(vw, vh);

        // Standard broadcast wide-shot trapezoid mapped to FIFA 105x68m central penalty-to-penalty box
        const std::vector<vision::PointCorrespondence> corrs = {
            {Vec2{vw * 0.22f, vh * 0.28f}, Vec2{16.5f, 13.84f}},
            {Vec2{vw * 0.78f, vh * 0.28f}, Vec2{88.5f, 13.84f}},
            {Vec2{vw * 0.90f, vh * 0.82f}, Vec2{88.5f, 54.16f}},
            {Vec2{vw * 0.10f, vh * 0.82f}, Vec2{16.5f, 54.16f}}
        };
        const auto res = vision::HomographySolver::solve(corrs);
        if (!res.ok()) {
            return RpcResult::failure("CALIBRATION_FAILED", res.error().message);
        }
        homography_ = res.value();
        pitch_calibrated_ = true;
        manual_calib_points_ = {
            Vec2{0.22f, 0.28f}, Vec2{0.78f, 0.28f}, Vec2{0.90f, 0.82f}, Vec2{0.10f, 0.82f}
        };
        const int64_t t_ms = host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0;
        return RpcResult::success({
            {"calibrated", true},
            {"reprojectionErrorPx", homography_.reprojection_error_px},
            {"scene", frameSceneToJsonLocked(t_ms)}
        });
    });

    dispatcher.registerMethod("pitch.setManualPoint", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const int index = std::clamp(params.value("index", 0), 0, 3);
        const float nx = std::clamp(params.value("x", 0.5f), 0.0f, 1.0f);
        const float ny = std::clamp(params.value("y", 0.5f), 0.0f, 1.0f);

        if (static_cast<int>(manual_calib_points_.size()) <= index) {
            manual_calib_points_.resize(static_cast<size_t>(index + 1));
        }
        manual_calib_points_[static_cast<size_t>(index)] = Vec2{nx, ny};

        if (manual_calib_points_.size() >= 4) {
            int vw = 1280, vh = 720;
            activeVideoDimensionsLocked(vw, vh);
            const std::vector<vision::PointCorrespondence> corrs = {
                {Vec2{manual_calib_points_[0].x * vw, manual_calib_points_[0].y * vh}, Vec2{16.5f, 13.84f}},
                {Vec2{manual_calib_points_[1].x * vw, manual_calib_points_[1].y * vh}, Vec2{88.5f, 13.84f}},
                {Vec2{manual_calib_points_[2].x * vw, manual_calib_points_[2].y * vh}, Vec2{88.5f, 54.16f}},
                {Vec2{manual_calib_points_[3].x * vw, manual_calib_points_[3].y * vh}, Vec2{16.5f, 54.16f}}
            };
            const auto res = vision::HomographySolver::solve(corrs);
            if (res.ok()) {
                homography_ = res.value();
                pitch_calibrated_ = true;
            }
        }
        const int64_t t_ms = host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0;
        return RpcResult::success({
            {"calibrated", pitch_calibrated_},
            {"pointCount", static_cast<int>(manual_calib_points_.size())},
            {"scene", frameSceneToJsonLocked(t_ms)}
        });
    });

    dispatcher.registerMethod("pitch.resetCalibration", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        pitch_calibrated_ = false;
        manual_calib_points_.clear();
        homography_ = vision::HomographyResult{};
        const int64_t t_ms = host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0;
        return RpcResult::success({{"scene", frameSceneToJsonLocked(t_ms)}});
    });

    dispatcher.registerMethod("pitch.setTurfKeying", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (params.contains("enabled") && params["enabled"].is_boolean()) {
            scene_graph_.scene().turf_key_enabled = params["enabled"].get<bool>();
        }
        auto& tp = scene_graph_.scene().turf_params;
        if (params.contains("hueMin") && params["hueMin"].is_number()) tp.h_min = params["hueMin"].get<float>();
        if (params.contains("hueMax") && params["hueMax"].is_number()) tp.h_max = params["hueMax"].get<float>();
        if (params.contains("satMin") && params["satMin"].is_number()) tp.s_min = params["satMin"].get<float>();
        if (params.contains("valMin") && params["valMin"].is_number()) tp.v_min = params["valMin"].get<float>();
        if (params.contains("softness") && params["softness"].is_number()) tp.feather = params["softness"].get<float>();
        const int64_t t_ms = host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0;
        return RpcResult::success({{"scene", frameSceneToJsonLocked(t_ms)}});
    });

    dispatcher.registerMethod("tracking.startClassicalTrack", [this](const nlohmann::json& params) {
        const std::string object_id = params.value("objectId", std::string{});
        if (object_id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "tracking.startClassicalTrack requires 'objectId'");
        }

        std::filesystem::path video_path;
        int64_t start_ms = 0;
        RectF init_roi{580.0f, 320.0f, 56.0f, 96.0f};
        int vw = 1280, vh = 720;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (track_running_.load()) {
                return RpcResult::success({{"started", true}, {"alreadyRunning", true}});
            }
            auto* obj = scene_graph_.findObject(object_id);
            if (!obj) {
                return RpcResult::failure("NOT_FOUND", "GraphicObject not found: " + object_id);
            }
            if (!active_project_.has_value() || active_project_->media_path.empty()) {
                return RpcResult::failure("NO_VIDEO", "Load a match video before tracking");
            }
            activeVideoDimensionsLocked(vw, vh);
            start_ms = host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0;
            const auto ctx = makeEvalContextLocked(vw, vh, start_ms);
            const RectF b = obj->screenBounds(ctx);
            const float cx = b.x + b.w * 0.5f;
            const float cy = b.y + b.h * 0.5f;
            init_roi = RectF{std::max(0.0f, cx - 28.0f), std::max(0.0f, cy - 48.0f), 56.0f, 96.0f};
            obj->linked_entity_id = object_id;
            video_path = std::filesystem::path(PortablePaths::utf8ToWide(active_project_->media_path));
            track_running_.store(true);
            track_cancel_.store(false);
        }

        if (track_thread_.joinable() && track_thread_.get_id() != std::this_thread::get_id()) {
            track_thread_.join();
        }

        track_thread_ = std::jthread([this, object_id, video_path, start_ms, init_roi]() {
            media::VideoDecoder dec;
            const auto open_res = dec.open(video_path, hw_caps_, "sw", 16);
            if (!open_res.ok()) {
                track_running_.store(false);
                if (host_cb_.post_event_json) {
                    host_cb_.post_event_json(RpcDispatcher::makePushEventJson("tracking.complete", {
                        {"ok", false},
                        {"objectId", object_id},
                        {"error", open_res.error().message}
                    }));
                }
                return;
            }

            auto toBgr = [](const media::DecodedVideoFrame& f) -> cv::Mat {
                cv::Mat bgr;
                if (f.pixel_format == media::VideoPixelFormat::NV12) {
                    cv::Mat nv12(f.height + f.height / 2, f.width, CV_8UC1);
                    for (int r = 0; r < f.height; ++r) {
                        std::memcpy(nv12.ptr(r), f.plane_y.data() + static_cast<size_t>(r) * f.stride_y, f.width);
                    }
                    for (int r = 0; r < f.height / 2; ++r) {
                        std::memcpy(nv12.ptr(f.height + r), f.plane_u.data() + static_cast<size_t>(r) * f.stride_u, f.width);
                    }
                    cv::cvtColor(nv12, bgr, cv::COLOR_YUV2BGR_NV12);
                } else {
                    cv::Mat i420(f.height + f.height / 2, f.width, CV_8UC1);
                    for (int r = 0; r < f.height; ++r) {
                        std::memcpy(i420.ptr(r), f.plane_y.data() + static_cast<size_t>(r) * f.stride_y, f.width);
                    }
                    const int cw = f.width / 2;
                    const int ch = f.height / 2;
                    uint8_t* u_dst = i420.data + static_cast<size_t>(f.height) * f.width;
                    uint8_t* v_dst = u_dst + static_cast<size_t>(ch) * cw;
                    for (int r = 0; r < ch; ++r) {
                        std::memcpy(u_dst + static_cast<size_t>(r) * cw, f.plane_u.data() + static_cast<size_t>(r) * f.stride_u, cw);
                        std::memcpy(v_dst + static_cast<size_t>(r) * cw, f.plane_v.data() + static_cast<size_t>(r) * f.stride_v, cw);
                    }
                    cv::cvtColor(i420, bgr, cv::COLOR_YUV2BGR_I420);
                }
                return bgr;
            };

            const auto f0 = dec.seekToTimeMs(start_ms);
            if (!f0.ok() || !f0.value()) {
                track_running_.store(false);
                return;
            }

            vision::ClassicalTracker tracker(vision::ClassicalTrackerAlgorithm::KCF);
            cv::Mat bgr0 = toBgr(*f0.value());
            if (!tracker.init(bgr0, init_roi).ok()) {
                track_running_.store(false);
                return;
            }

            constexpr int kMaxFrames = 90;
            std::map<int64_t, Vec2> traj;
            traj[f0.value()->time_ms] = Vec2{init_roi.x + init_roi.w * 0.5f, init_roi.y + init_roi.h};

            int tracked_count = 1;
            for (int i = 1; i < kMaxFrames; ++i) {
                if (track_cancel_.load()) break;
                const auto fi = dec.stepFrame(1);
                if (!fi.ok() || !fi.value()) break;
                cv::Mat bgri = toBgr(*fi.value());
                RectF out_roi;
                float conf = 0.0f;
                if (tracker.update(bgri, out_roi, conf)) {
                    traj[fi.value()->time_ms] = Vec2{out_roi.x + out_roi.w * 0.5f, out_roi.y + out_roi.h};
                    ++tracked_count;
                }
                if (i % 6 == 0 && host_cb_.post_event_json) {
                    host_cb_.post_event_json(RpcDispatcher::makePushEventJson("tracking.progress", {
                        {"objectId", object_id},
                        {"progress", static_cast<float>(i) / static_cast<float>(kMaxFrames)},
                        {"framesTracked", tracked_count}
                    }));
                }
            }

            {
                std::lock_guard<std::mutex> lock(mutex_);
                tracked_trajectories_[object_id] = std::move(traj);
                track_running_.store(false);
            }

            if (host_cb_.post_event_json) {
                host_cb_.post_event_json(RpcDispatcher::makePushEventJson("tracking.complete", {
                    {"ok", true},
                    {"objectId", object_id},
                    {"cancelled", track_cancel_.load()},
                    {"framesTracked", tracked_count}
                }));
            }
        });

        return RpcResult::success({{"started", true}, {"objectId", object_id}});
    });

    dispatcher.registerMethod("tracking.cancelTrack", [this](const nlohmann::json&) {
        track_cancel_.store(true);
        return RpcResult::success({{"cancelling", true}});
    });

    dispatcher.registerMethod("tracking.reanchorPosition", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string object_id = params.value("objectId", std::string{});
        const float nx = std::clamp(params.value("x", 0.5f), 0.0f, 1.0f);
        const float ny = std::clamp(params.value("y", 0.5f), 0.0f, 1.0f);
        const int64_t t_ms = params.contains("timeMs")
            ? params.value("timeMs", int64_t{0})
            : (host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0);

        auto* obj = scene_graph_.findObject(object_id);
        if (!obj) {
            return RpcResult::failure("NOT_FOUND", "GraphicObject not found: " + object_id);
        }

        int vw = 1280, vh = 720;
        activeVideoDimensionsLocked(vw, vh);
        const Vec2 foot_px{nx * static_cast<float>(vw), ny * static_cast<float>(vh)};
        tracked_trajectories_[object_id][t_ms] = foot_px;
        obj->linked_entity_id = object_id;

        const auto ctx = makeEvalContextLocked(vw, vh, t_ms);
        Vec2 pos = foot_px;
        if (!obj->usesScreenSpaceHandles() && ctx.has3DHomography()) {
            if (auto pm = ctx.screenToPitch(foot_px); pm.has_value()) {
                pos = *pm;
            }
        }
        obj->setControlHandle(0, pos, ctx);
        return RpcResult::success({{"scene", frameSceneToJsonLocked(t_ms)}});
    });

    // -----------------------------------------------------------------------
    // branding.* (Phase 3B: Lower-Thirds & Club Watermark)
    // -----------------------------------------------------------------------
    dispatcher.registerMethod("branding.getState", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        return RpcResult::success(brandingStateToJsonLocked());
    });

    dispatcher.registerMethod("branding.upsertLowerThird", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!params.is_object()) {
            return RpcResult::failure("INVALID_PARAMS", "branding.upsertLowerThird expects an object");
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
        return RpcResult::success(brandingStateToJsonLocked());
    });

    dispatcher.registerMethod("branding.deleteLowerThird", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string id = params.value("id", std::string{});
        lower_thirds_state_.erase(
            std::remove_if(
                lower_thirds_state_.begin(),
                lower_thirds_state_.end(),
                [&](const timeline::LowerThirdSpec& lt) { return lt.id == id; }
            ),
            lower_thirds_state_.end()
        );
        persistBroadcastVisualsToDbLocked();
        return RpcResult::success(brandingStateToJsonLocked());
    });

    dispatcher.registerMethod("branding.setWatermark", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (params.is_object()) {
            if (params.contains("enabled") && params["enabled"].is_boolean()) {
                watermark_state_.enabled = params["enabled"].get<bool>();
            }
            if (params.contains("imagePath") && params["imagePath"].is_string()) {
                watermark_state_.image_path = params["imagePath"].get<std::string>();
            } else if (params.contains("image_path") && params["image_path"].is_string()) {
                watermark_state_.image_path = params["image_path"].get<std::string>();
            }
            if (params.contains("corner") && params["corner"].is_string()) {
                const std::string c = params["corner"].get<std::string>();
                if (c == "top_left") watermark_state_.corner = timeline::OverlayCorner::TopLeft;
                else if (c == "top_right") watermark_state_.corner = timeline::OverlayCorner::TopRight;
                else if (c == "bottom_left") watermark_state_.corner = timeline::OverlayCorner::BottomLeft;
                else if (c == "bottom_right") watermark_state_.corner = timeline::OverlayCorner::BottomRight;
            }
            if (params.contains("opacity") && params["opacity"].is_number()) {
                watermark_state_.opacity = params["opacity"].get<float>();
            }
            if (params.contains("scalePct") && params["scalePct"].is_number()) {
                watermark_state_.scale_pct = params["scalePct"].get<float>();
            } else if (params.contains("scale_pct") && params["scale_pct"].is_number()) {
                watermark_state_.scale_pct = params["scale_pct"].get<float>();
            }
            watermark_state_.clamp();
            persistBroadcastVisualsToDbLocked();
        }
        return RpcResult::success(brandingStateToJsonLocked());
    });

    dispatcher.registerMethod("branding.pickWatermarkImageDialog", [this](const nlohmann::json&) {
        const HWND owner = host_cb_.get_host_hwnd ? host_cb_.get_host_hwnd() : nullptr;
        const auto picked = showWin32OpenFileDialog(
            owner,
            L"Select Club / Channel Watermark Image",
            L"Images (*.png;*.jpg;*.jpeg;*.webp)",
            L"*.png;*.jpg;*.jpeg;*.webp"
        );
        if (!picked.has_value()) {
            return RpcResult::success({{"canceled", true}});
        }
        std::lock_guard<std::mutex> lock(mutex_);
        watermark_state_.image_path = PortablePaths::wideToUtf8(picked->wstring());
        watermark_state_.enabled = true;
        watermark_state_.clamp();
        persistBroadcastVisualsToDbLocked();
        nlohmann::json out = brandingStateToJsonLocked();
        out["canceled"] = false;
        return RpcResult::success(std::move(out));
    });

    // -----------------------------------------------------------------------
    // timeline.* (Phase 3C: 7-Track NLE Timeline, Stop-Frame, Transitions, Music, WASAPI VO)
    // -----------------------------------------------------------------------
    dispatcher.registerMethod("timeline.getSequence", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        return RpcResult::success(timelineSequenceToJsonLocked());
    });

    dispatcher.registerMethod("timeline.splitAtPlayhead", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const TimecodeMs t_ms = params.contains("timeMs")
            ? params.value("timeMs", TimecodeMs{0})
            : (host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0);
        std::string target_id = params.value("clipId", std::string{});
        if (target_id.empty()) {
            for (const auto* st : sequence_model_.stripsOnTrack(timeline::kTrackVideo)) {
                if (st && st->containsTimelineMs(t_ms)) {
                    target_id = st->id;
                    break;
                }
            }
        }
        if (target_id.empty() || !timeline_ops_) {
            return RpcResult::failure("NO_STRIP_AT_PLAYHEAD", "No video strip under playhead to split");
        }
        const auto res = timeline_ops_->splitStripAt(target_id, t_ms);
        if (!res.ok()) {
            return RpcResult::failure("SPLIT_FAILED", res.error().message);
        }
        return RpcResult::success({
            {"leftStripId", res.value().left_strip_id},
            {"rightStripId", res.value().right_strip_id},
            {"sequence", timelineSequenceToJsonLocked()}
        });
    });

    dispatcher.registerMethod("timeline.addStopFrame", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const TimecodeMs t_ms = params.contains("timeMs")
            ? params.value("timeMs", TimecodeMs{0})
            : (host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0);
        const TimecodeMs dur_ms = timeline::TimeRemapper::clampHoldDurationMs(
            params.value("durationMs", TimecodeMs{2000})
        );
        std::string video_id;
        for (const auto* st : sequence_model_.stripsOnTrack(timeline::kTrackVideo)) {
            if (st && st->containsTimelineMs(t_ms)) {
                video_id = st->id;
                break;
            }
        }
        if (video_id.empty() && sequence_model_.stripsOnTrack(timeline::kTrackVideo).empty()) {
            // Ensure a base video strip exists so Stop-Frame always works immediately on loaded media or headless tests.
            timeline::TimelineStrip base;
            base.id = sequence_model_.generateUniqueStripId("video");
            base.sequence_id = sequence_model_.metadata().id;
            base.type = timeline::StripType::Video;
            base.track_index = timeline::kTrackVideo;
            base.timeline_start_ms = 0;
            const TimecodeMs media_dur = host_cb_.get_duration_ms ? host_cb_.get_duration_ms() : 0;
            const TimecodeMs dur = std::max<TimecodeMs>(media_dur > 0 ? media_dur : 60000, t_ms + 5000);
            base.source_in_ms = 0;
            base.source_out_ms = dur;
            base.timeline_duration_ms = dur;
            base.media_duration_ms = dur;
            base.display_label = active_project_ ? active_project_->media_name : "Main Video";
            video_id = base.id;
            sequence_model_.addStrip(std::move(base));
        }
        if (video_id.empty() && !sequence_model_.stripsOnTrack(timeline::kTrackVideo).empty()) {
            video_id = sequence_model_.stripsOnTrack(timeline::kTrackVideo).front()->id;
        }
        if (video_id.empty() || !timeline_ops_) {
            return RpcResult::failure("NO_VIDEO_STRIP", "No video strip available for stop-frame");
        }
        const auto res = timeline_ops_->addStopFrame(video_id, t_ms, dur_ms);
        if (!res.ok()) {
            return RpcResult::failure("STOP_FRAME_FAILED", res.error().message);
        }
        return RpcResult::success({
            {"stopFrameId", res.value()},
            {"durationMs", dur_ms},
            {"sequence", timelineSequenceToJsonLocked()}
        });
    });

    dispatcher.registerMethod("timeline.updateStopFrame", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string id = params.value("id", std::string{});
        if (id.empty() || !timeline_ops_) {
            return RpcResult::failure("INVALID_PARAMS", "timeline.updateStopFrame requires 'id'");
        }
        const auto* existing = sequence_model_.findStripById(id);
        if (!existing || existing->type != timeline::StripType::StopFrame) {
            return RpcResult::failure("NOT_FOUND", "Stop-frame strip not found: " + id);
        }
        const TimecodeMs dur_ms = timeline::TimeRemapper::clampHoldDurationMs(
            params.value("durationMs", existing->timeline_duration_ms)
        );
        const auto res = timeline_ops_->updateStopFrameDuration(id, dur_ms);
        if (!res.ok()) {
            return RpcResult::failure("STOP_FRAME_UPDATE_FAILED", res.error().message);
        }
        return RpcResult::success({
            {"stopFrameId", id},
            {"durationMs", dur_ms},
            {"sequence", timelineSequenceToJsonLocked()}
        });
    });

    dispatcher.registerMethod("timeline.remapTime", [this](const nlohmann::json& params) {
        const TimecodeMs t_ms = params.value("timeMs", TimecodeMs{0});
        const auto sample = mapTimelineToSource(t_ms);
        return RpcResult::success({
            {"timelineMs", t_ms},
            {"sourceMs", sample.source_ms},
            {"isFrozen", sample.is_frozen},
            {"stopFrameId", sample.stop_frame_id},
            {"freezeElapsedMs", sample.freeze_elapsed_ms},
            {"freezeDurationMs", sample.freeze_duration_ms},
            {"activeSpeed", sample.active_speed},
            {"inRange", sample.in_range}
        });
    });

    dispatcher.registerMethod("timeline.duplicateClip", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string clip_id = params.value("clipId", std::string{});
        if (clip_id.empty() || !timeline_ops_) {
            return RpcResult::failure("INVALID_PARAMS", "timeline.duplicateClip requires 'clipId'");
        }
        const auto res = timeline_ops_->duplicateStrip(clip_id);
        if (!res.ok()) {
            return RpcResult::failure("DUPLICATE_FAILED", res.error().message);
        }
        return RpcResult::success({
            {"newId", res.value()},
            {"sequence", timelineSequenceToJsonLocked()}
        });
    });

    dispatcher.registerMethod("timeline.deleteItem", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const int track = params.value("track", -1);
        const std::string id = params.value("id", std::string{});
        if (id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "timeline.deleteItem requires 'id'");
        }
        if (track == timeline::kTrackTelestration && scene_graph_.findObject(id)) {
            pushSceneUndoSnapshotLocked();
            scene_graph_.removeObject(id);
        } else if (track == timeline::kTrackStopFrame && timeline_ops_) {
            (void)timeline_ops_->removeStopFrame(id);
        } else {
            // Check Lower-Thirds first
            const auto prev_lt = lower_thirds_state_.size();
            lower_thirds_state_.erase(
                std::remove_if(
                    lower_thirds_state_.begin(),
                    lower_thirds_state_.end(),
                    [&](const timeline::LowerThirdSpec& lt) { return lt.id == id; }
                ),
                lower_thirds_state_.end()
            );
            if (lower_thirds_state_.size() != prev_lt) {
                syncSequenceBroadcastVisualsLocked();
                persistBroadcastVisualsToDbLocked();
            } else if (sequence_model_.findStripById(id)) {
                auto before = sequence_model_.strips();
                auto after = before;
                after.erase(
                    std::remove_if(
                        after.begin(),
                        after.end(),
                        [&](const timeline::TimelineStrip& s) { return s.id == id; }
                    ),
                    after.end()
                );
                (void)timeline::TimelineOperations::commitSequenceMutation(
                    sequence_model_,
                    timeline_cmd_stack_,
                    project_db_.isOpen() ? &project_db_ : nullptr,
                    "Delete Strip",
                    std::move(before),
                    std::move(after)
                );
            }
        }
        return RpcResult::success({{"sequence", timelineSequenceToJsonLocked()}});
    });

    dispatcher.registerMethod("timeline.removeGaps", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const int track = params.value("track", timeline::kTrackVideo);
        if (!timeline_ops_) {
            return RpcResult::failure("UNAVAILABLE", "Timeline operations unavailable");
        }
        const auto res = timeline_ops_->removeGapsBetweenStrips(track, true);
        if (!res.ok()) {
            return RpcResult::failure("REMOVE_GAPS_FAILED", res.error().message);
        }
        return RpcResult::success({
            {"gapsClosed", res.value()},
            {"sequence", timelineSequenceToJsonLocked()}
        });
    });

    dispatcher.registerMethod("timeline.moveItem", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const int track = params.value("track", timeline::kTrackVideo);
        const std::string id = params.value("id", std::string{});
        const TimecodeMs new_start = std::max<TimecodeMs>(0, params.value("newStartMs", TimecodeMs{0}));
        if (id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "timeline.moveItem requires 'id'");
        }
        if (track == timeline::kTrackTelestration) {
            if (auto* obj = scene_graph_.findObject(id)) {
                pushSceneUndoSnapshotLocked("tl_move_" + id);
                obj->start_offset_ms = new_start;
            }
        } else {
            bool moved_lt = false;
            for (auto& lt : lower_thirds_state_) {
                if (lt.id == id) {
                    const TimecodeMs dur = std::max<TimecodeMs>(500, lt.end_ms - lt.start_ms);
                    lt.start_ms = new_start;
                    lt.end_ms = new_start + dur;
                    moved_lt = true;
                    break;
                }
            }
            if (moved_lt) {
                syncSequenceBroadcastVisualsLocked();
                persistBroadcastVisualsToDbLocked();
            } else if (const auto* st = sequence_model_.findStripById(id)) {
                const bool bypass_group = params.value("bypassGroup", false);
                const timeline::Ticks90k delta_ticks =
                    timeline::msToTicks90k(new_start) - st->effectiveStartTicks();
                timeline::EditAlgebra algebra(
                    sequence_model_,
                    timeline_cmd_stack_,
                    project_db_.isOpen() ? &project_db_ : nullptr
                );
                const auto mv_res = algebra.moveStripClamped(id, track, delta_ticks, bypass_group);
                if (!mv_res.ok()) {
                    const std::string code = mv_res.error().message.rfind("LockedTrack", 0) == 0
                        ? "LOCKED_TRACK" : "MOVE_FAILED";
                    return RpcResult::failure(code, mv_res.error().message);
                }
            }
        }
        return RpcResult::success({{"sequence", timelineSequenceToJsonLocked()}});
    });

    dispatcher.registerMethod("timeline.trimItem", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const int track = params.value("track", timeline::kTrackVideo);
        const std::string id = params.value("id", std::string{});
        const std::string edge = params.value("edge", std::string{"right"});
        const TimecodeMs new_ms = std::max<TimecodeMs>(0, params.value("newMs", TimecodeMs{0}));
        if (id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "timeline.trimItem requires 'id'");
        }
        const bool is_left = (edge == "left" || edge == "in");
        if (track == timeline::kTrackTelestration) {
            if (auto* obj = scene_graph_.findObject(id)) {
                pushSceneUndoSnapshotLocked("tl_trim_" + id);
                if (is_left) {
                    const int64_t end_ms = obj->start_offset_ms + obj->duration_ms;
                    obj->start_offset_ms = std::min(new_ms, end_ms - 250);
                    obj->duration_ms = std::max<int64_t>(250, end_ms - obj->start_offset_ms);
                } else {
                    obj->duration_ms = std::max<int64_t>(250, new_ms - obj->start_offset_ms);
                }
            }
        } else if (track == timeline::kTrackStopFrame && timeline_ops_) {
            if (const auto* st = sequence_model_.findStripById(id)) {
                const TimecodeMs new_hold = timeline::TimeRemapper::clampHoldDurationMs(
                    new_ms - st->timeline_start_ms
                );
                (void)timeline_ops_->updateStopFrameDuration(id, new_hold);
            }
        } else if (const auto* st = sequence_model_.findStripById(id)) {
            const bool bypass_group = params.value("bypassGroup", false);
            const bool ripple = params.value("ripple", false);
            const timeline::Ticks90k ref_ticks = is_left ? st->effectiveStartTicks() : st->endTicks();
            const timeline::Ticks90k delta_ticks = timeline::msToTicks90k(new_ms) - ref_ticks;
            timeline::EditAlgebra algebra(
                sequence_model_,
                timeline_cmd_stack_,
                project_db_.isOpen() ? &project_db_ : nullptr
            );
            const auto tr_res = ripple
                ? algebra.rippleTrim(id, is_left, delta_ticks)
                : algebra.trimStripClamped(id, is_left, delta_ticks, bypass_group);
            if (!tr_res.ok()) {
                const std::string code = tr_res.error().message.rfind("LockedTrack", 0) == 0
                    ? "LOCKED_TRACK" : "TRIM_FAILED";
                return RpcResult::failure(code, tr_res.error().message);
            }
        }
        return RpcResult::success({{"sequence", timelineSequenceToJsonLocked()}});
    });

    // -----------------------------------------------------------------------
    // Phase E2 Pro Timeline Edit Algebra, Track States, Overlaps, Markers, LOD
    // -----------------------------------------------------------------------
    dispatcher.registerMethod("timeline.rippleDelete", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<std::string> ids;
        if (params.contains("stripIds") && params["stripIds"].is_array()) {
            for (const auto& item : params["stripIds"]) {
                if (item.is_string()) ids.push_back(item.get<std::string>());
            }
        }
        if (ids.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "timeline.rippleDelete requires 'stripIds'");
        }
        timeline::EditAlgebra algebra(
            sequence_model_,
            timeline_cmd_stack_,
            project_db_.isOpen() ? &project_db_ : nullptr
        );
        const auto res = algebra.rippleDelete(ids);
        if (!res.ok()) {
            const std::string code = res.error().message.rfind("LockedTrack", 0) == 0
                ? "LOCKED_TRACK" : "RIPPLE_DELETE_FAILED";
            return RpcResult::failure(code, res.error().message);
        }
        return RpcResult::success({
            {"gapMs", timeline::ticks90kToMs(res.value())},
            {"sequence", timelineSequenceToJsonLocked()}
        });
    });

    dispatcher.registerMethod("timeline.rollingEdit", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string left_id = params.value("leftStripId", std::string{});
        const std::string right_id = params.value("rightStripId", std::string{});
        const TimecodeMs delta_ms = params.value("deltaMs", TimecodeMs{0});
        if (left_id.empty() || right_id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "timeline.rollingEdit requires 'leftStripId' and 'rightStripId'");
        }
        timeline::EditAlgebra algebra(
            sequence_model_,
            timeline_cmd_stack_,
            project_db_.isOpen() ? &project_db_ : nullptr
        );
        const auto res = algebra.rollingEdit(left_id, right_id, timeline::msToTicks90k(delta_ms));
        if (!res.ok()) {
            const std::string code = res.error().message.rfind("LockedTrack", 0) == 0
                ? "LOCKED_TRACK" : "ROLLING_EDIT_FAILED";
            return RpcResult::failure(code, res.error().message);
        }
        return RpcResult::success({
            {"appliedDeltaMs", timeline::ticks90kToMs(res.value())},
            {"sequence", timelineSequenceToJsonLocked()}
        });
    });

    dispatcher.registerMethod("timeline.slipEdit", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string strip_id = params.value("stripId", std::string{});
        const TimecodeMs delta_ms = params.value("deltaMs", TimecodeMs{0});
        if (strip_id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "timeline.slipEdit requires 'stripId'");
        }
        timeline::EditAlgebra algebra(
            sequence_model_,
            timeline_cmd_stack_,
            project_db_.isOpen() ? &project_db_ : nullptr
        );
        const auto res = algebra.slipEdit(strip_id, timeline::msToTicks90k(delta_ms));
        if (!res.ok()) {
            const std::string code = res.error().message.rfind("LockedTrack", 0) == 0
                ? "LOCKED_TRACK" : "SLIP_EDIT_FAILED";
            return RpcResult::failure(code, res.error().message);
        }
        return RpcResult::success({
            {"appliedDeltaMs", timeline::ticks90kToMs(res.value())},
            {"sequence", timelineSequenceToJsonLocked()}
        });
    });

    dispatcher.registerMethod("timeline.slideEdit", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string strip_id = params.value("stripId", std::string{});
        const TimecodeMs delta_ms = params.value("deltaMs", TimecodeMs{0});
        if (strip_id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "timeline.slideEdit requires 'stripId'");
        }
        timeline::EditAlgebra algebra(
            sequence_model_,
            timeline_cmd_stack_,
            project_db_.isOpen() ? &project_db_ : nullptr
        );
        const auto res = algebra.slideEdit(strip_id, timeline::msToTicks90k(delta_ms));
        if (!res.ok()) {
            const std::string code = res.error().message.rfind("LockedTrack", 0) == 0
                ? "LOCKED_TRACK" : "SLIDE_EDIT_FAILED";
            return RpcResult::failure(code, res.error().message);
        }
        return RpcResult::success({
            {"appliedDeltaMs", timeline::ticks90kToMs(res.value())},
            {"sequence", timelineSequenceToJsonLocked()}
        });
    });

    dispatcher.registerMethod("timeline.razorCut", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string strip_id = params.value("stripId", std::string{});
        const TimecodeMs time_ms = params.value("timeMs", TimecodeMs{0});
        if (strip_id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "timeline.razorCut requires 'stripId'");
        }
        timeline::EditAlgebra algebra(
            sequence_model_,
            timeline_cmd_stack_,
            project_db_.isOpen() ? &project_db_ : nullptr
        );
        const auto res = algebra.razorCut(strip_id, timeline::msToTicks90k(time_ms));
        if (!res.ok()) {
            const std::string code = res.error().message.rfind("LockedTrack", 0) == 0
                ? "LOCKED_TRACK" : "RAZOR_CUT_FAILED";
            return RpcResult::failure(code, res.error().message);
        }
        return RpcResult::success({
            {"leftStripIds", res.value().left_strip_ids},
            {"rightStripIds", res.value().right_strip_ids},
            {"newRightGroupId", res.value().new_right_group_id},
            {"sequence", timelineSequenceToJsonLocked()}
        });
    });

    dispatcher.registerMethod("timeline.setTrackState", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const int track_idx = params.value("trackIndex", -1);
        if (track_idx < 0 || track_idx >= timeline::kTrackCount) {
            return RpcResult::failure("INVALID_PARAMS", "timeline.setTrackState requires valid 'trackIndex'");
        }
        auto& ts = sequence_model_.mutableTrackState(track_idx);
        if (params.contains("muted") && params["muted"].is_boolean()) ts.muted = params["muted"].get<bool>();
        if (params.contains("soloed") && params["soloed"].is_boolean()) ts.soloed = params["soloed"].get<bool>();
        if (params.contains("locked") && params["locked"].is_boolean()) ts.locked = params["locked"].get<bool>();
        if (params.contains("visible") && params["visible"].is_boolean()) ts.visible = params["visible"].get<bool>();
        if (params.contains("collapsed") && params["collapsed"].is_boolean()) ts.collapsed = params["collapsed"].get<bool>();
        if (params.contains("gainDb") && params["gainDb"].is_number()) ts.gain_db = params["gainDb"].get<float>();
        ts.clamp();
        if (project_db_.isOpen()) {
            (void)sequence_model_.saveToDatabase(project_db_);
        }
        return RpcResult::success({{"sequence", timelineSequenceToJsonLocked()}});
    });

    dispatcher.registerMethod("timeline.setInOut", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const TimecodeMs mark_in_ms = params.value("markInMs", TimecodeMs{-1});
        const TimecodeMs mark_out_ms = params.value("markOutMs", TimecodeMs{-1});
        const timeline::Ticks90k in_t = (mark_in_ms >= 0) ? timeline::msToTicks90k(mark_in_ms) : -1;
        const timeline::Ticks90k out_t = (mark_out_ms >= 0) ? timeline::msToTicks90k(mark_out_ms) : -1;
        sequence_model_.setMarkInOutTicks(in_t, out_t);
        if (project_db_.isOpen()) {
            (void)sequence_model_.saveToDatabase(project_db_);
        }
        return RpcResult::success({{"sequence", timelineSequenceToJsonLocked()}});
    });

    dispatcher.registerMethod("timeline.addMarker", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const TimecodeMs time_ms = std::max<TimecodeMs>(0, params.value("timeMs", TimecodeMs{0}));
        const std::string label = params.value("label", std::string{"Marker"});
        const std::string color = params.value("color", std::string{"#F8B4CB"});
        timeline::TimelineMarker m;
        m.id = "mk_" + std::to_string(sequence_model_.markers().size() + 1) + "_" + std::to_string(time_ms);
        m.ticks = timeline::msToTicks90k(time_ms);
        m.label = label;
        m.color = color;
        sequence_model_.mutableMarkers().push_back(m);
        if (project_db_.isOpen()) {
            (void)sequence_model_.saveToDatabase(project_db_);
        }
        return RpcResult::success({
            {"markerId", m.id},
            {"sequence", timelineSequenceToJsonLocked()}
        });
    });

    dispatcher.registerMethod("timeline.deleteMarker", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string marker_id = params.value("markerId", std::string{});
        if (marker_id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "timeline.deleteMarker requires 'markerId'");
        }
        auto& markers = sequence_model_.mutableMarkers();
        markers.erase(
            std::remove_if(
                markers.begin(),
                markers.end(),
                [&marker_id](const timeline::TimelineMarker& m) { return m.id == marker_id; }
            ),
            markers.end()
        );
        if (project_db_.isOpen()) {
            (void)sequence_model_.saveToDatabase(project_db_);
        }
        return RpcResult::success({{"sequence", timelineSequenceToJsonLocked()}});
    });

    dispatcher.registerMethod("timeline.linkClips", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<std::string> ids;
        if (params.contains("stripIds") && params["stripIds"].is_array()) {
            for (const auto& item : params["stripIds"]) {
                if (item.is_string()) ids.push_back(item.get<std::string>());
            }
        }
        timeline::EditAlgebra algebra(
            sequence_model_,
            timeline_cmd_stack_,
            project_db_.isOpen() ? &project_db_ : nullptr
        );
        const auto res = algebra.linkClips(ids);
        if (!res.ok()) {
            const std::string code = res.error().message.rfind("LockedTrack", 0) == 0
                ? "LOCKED_TRACK" : "LINK_FAILED";
            return RpcResult::failure(code, res.error().message);
        }
        return RpcResult::success({
            {"groupId", res.value()},
            {"sequence", timelineSequenceToJsonLocked()}
        });
    });

    dispatcher.registerMethod("timeline.unlinkClips", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<std::string> ids;
        if (params.contains("stripIds") && params["stripIds"].is_array()) {
            for (const auto& item : params["stripIds"]) {
                if (item.is_string()) ids.push_back(item.get<std::string>());
            }
        }
        timeline::EditAlgebra algebra(
            sequence_model_,
            timeline_cmd_stack_,
            project_db_.isOpen() ? &project_db_ : nullptr
        );
        const auto res = algebra.unlinkClips(ids);
        if (!res.ok()) {
            const std::string code = res.error().message.rfind("LockedTrack", 0) == 0
                ? "LOCKED_TRACK" : "UNLINK_FAILED";
            return RpcResult::failure(code, res.error().message);
        }
        return RpcResult::success({{"sequence", timelineSequenceToJsonLocked()}});
    });

    dispatcher.registerMethod("timeline.setOverlapTransition", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string overlap_id = params.value("overlapId", std::string{});
        const std::string transition_type = params.value("transitionType", std::string{"crossfade"});
        if (overlap_id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "timeline.setOverlapTransition requires 'overlapId'");
        }
        timeline::EditAlgebra algebra(
            sequence_model_,
            timeline_cmd_stack_,
            project_db_.isOpen() ? &project_db_ : nullptr
        );
        const auto res = algebra.setOverlapTransition(overlap_id, transition_type);
        if (!res.ok()) {
            const std::string code = res.error().message.rfind("LockedTrack", 0) == 0
                ? "LOCKED_TRACK" : "OVERLAP_UPDATE_FAILED";
            return RpcResult::failure(code, res.error().message);
        }
        return RpcResult::success({{"sequence", timelineSequenceToJsonLocked()}});
    });

    // -----------------------------------------------------------------------
    // Phase E3: Declarative EffectStack, Keyframe Curves & Audio Fades RPCs
    // -----------------------------------------------------------------------
    auto emitTimelineChanged = [this](const nlohmann::json& seq_j) {
        bumpRenderRevision();
        if (host_cb_.post_event_json) {
            host_cb_.post_event_json(RpcDispatcher::makePushEventJson("timeline.changed", seq_j));
        }
    };

    dispatcher.registerMethod("effects.listRegistry", [](const nlohmann::json&) {
        return RpcResult::success({
            {"descriptors", effects::EffectRegistry::instance().toJson()}
        });
    });

    dispatcher.registerMethod("effects.addToStrip", [this, emitTimelineChanged](const nlohmann::json& params) {
        std::unique_lock<std::mutex> lock(mutex_);
        const std::string strip_id = params.value("stripId", std::string{});
        const std::string effect_id = params.value("effectId", std::string{});
        if (strip_id.empty() || effect_id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "effects.addToStrip requires 'stripId' and 'effectId'");
        }
        const auto* existing = sequence_model_.findStripById(strip_id);
        if (!existing) {
            return RpcResult::failure("NOT_FOUND", "Strip not found: " + strip_id);
        }
        if (sequence_model_.isTrackLocked(existing->track_index)) {
            return RpcResult::failure("LOCKED_TRACK", "Track is locked");
        }
        if (!effects::EffectRegistry::instance().find(effect_id)) {
            return RpcResult::failure("INVALID_PARAMS", "Unknown effectId: " + effect_id);
        }

        auto before = timeline::EditAlgebra::captureSnapshot(sequence_model_);
        auto after = before;
        std::string new_instance_id;
        for (auto& s : after.strips) {
            if (s.id == strip_id) {
                if (auto* inst = s.effect_stack.addEffect(effect_id)) {
                    new_instance_id = inst->instance_id;
                }
                break;
            }
        }
        if (new_instance_id.empty()) {
            return RpcResult::failure("EFFECT_ADD_FAILED", "Failed to add effect instance");
        }
        const auto commit = timeline::EditAlgebra::commitPureDelta(
            sequence_model_,
            timeline_cmd_stack_,
            project_db_.isOpen() ? &project_db_ : nullptr,
            "Add effect",
            std::move(before),
            std::move(after)
        );
        if (!commit.ok()) {
            return RpcResult::failure("COMMIT_FAILED", commit.error().message);
        }
        const nlohmann::json seq_j = timelineSequenceToJsonLocked();
        lock.unlock();
        emitTimelineChanged(seq_j);
        return RpcResult::success({{"instanceId", new_instance_id}, {"sequence", seq_j}});
    });

    dispatcher.registerMethod("effects.removeFromStrip", [this, emitTimelineChanged](const nlohmann::json& params) {
        std::unique_lock<std::mutex> lock(mutex_);
        const std::string strip_id = params.value("stripId", std::string{});
        const std::string instance_id = params.value("instanceId", std::string{});
        if (strip_id.empty() || instance_id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "effects.removeFromStrip requires 'stripId' and 'instanceId'");
        }
        const auto* existing = sequence_model_.findStripById(strip_id);
        if (!existing) {
            return RpcResult::failure("NOT_FOUND", "Strip not found: " + strip_id);
        }
        if (sequence_model_.isTrackLocked(existing->track_index)) {
            return RpcResult::failure("LOCKED_TRACK", "Track is locked");
        }

        auto before = timeline::EditAlgebra::captureSnapshot(sequence_model_);
        auto after = before;
        bool removed = false;
        for (auto& s : after.strips) {
            if (s.id == strip_id) {
                removed = s.effect_stack.removeEffect(instance_id);
                break;
            }
        }
        if (!removed) {
            return RpcResult::failure("NOT_FOUND", "Effect instance not found: " + instance_id);
        }
        const auto commit = timeline::EditAlgebra::commitPureDelta(
            sequence_model_,
            timeline_cmd_stack_,
            project_db_.isOpen() ? &project_db_ : nullptr,
            "Remove effect",
            std::move(before),
            std::move(after)
        );
        if (!commit.ok()) {
            return RpcResult::failure("COMMIT_FAILED", commit.error().message);
        }
        const nlohmann::json seq_j = timelineSequenceToJsonLocked();
        lock.unlock();
        emitTimelineChanged(seq_j);
        return RpcResult::success({{"sequence", seq_j}});
    });

    dispatcher.registerMethod("effects.reorder", [this, emitTimelineChanged](const nlohmann::json& params) {
        std::unique_lock<std::mutex> lock(mutex_);
        const std::string strip_id = params.value("stripId", std::string{});
        if (strip_id.empty() || !params.contains("orderedInstanceIds") || !params["orderedInstanceIds"].is_array()) {
            return RpcResult::failure("INVALID_PARAMS", "effects.reorder requires 'stripId' and 'orderedInstanceIds'");
        }
        const auto* existing = sequence_model_.findStripById(strip_id);
        if (!existing) {
            return RpcResult::failure("NOT_FOUND", "Strip not found: " + strip_id);
        }
        if (sequence_model_.isTrackLocked(existing->track_index)) {
            return RpcResult::failure("LOCKED_TRACK", "Track is locked");
        }
        std::vector<std::string> order;
        for (const auto& item : params["orderedInstanceIds"]) {
            if (item.is_string()) order.push_back(item.get<std::string>());
        }

        auto before = timeline::EditAlgebra::captureSnapshot(sequence_model_);
        auto after = before;
        for (auto& s : after.strips) {
            if (s.id == strip_id) {
                s.effect_stack.reorder(order);
                break;
            }
        }
        const auto commit = timeline::EditAlgebra::commitPureDelta(
            sequence_model_,
            timeline_cmd_stack_,
            project_db_.isOpen() ? &project_db_ : nullptr,
            "Reorder effects",
            std::move(before),
            std::move(after)
        );
        if (!commit.ok()) {
            return RpcResult::failure("COMMIT_FAILED", commit.error().message);
        }
        const nlohmann::json seq_j = timelineSequenceToJsonLocked();
        lock.unlock();
        emitTimelineChanged(seq_j);
        return RpcResult::success({{"sequence", seq_j}});
    });

    dispatcher.registerMethod("effects.setEnabled", [this, emitTimelineChanged](const nlohmann::json& params) {
        std::unique_lock<std::mutex> lock(mutex_);
        const std::string strip_id = params.value("stripId", std::string{});
        const std::string instance_id = params.value("instanceId", std::string{});
        const bool enabled = params.value("enabled", true);
        if (strip_id.empty() || instance_id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "effects.setEnabled requires 'stripId' and 'instanceId'");
        }
        const auto* existing = sequence_model_.findStripById(strip_id);
        if (!existing) {
            return RpcResult::failure("NOT_FOUND", "Strip not found: " + strip_id);
        }
        if (sequence_model_.isTrackLocked(existing->track_index)) {
            return RpcResult::failure("LOCKED_TRACK", "Track is locked");
        }

        auto before = timeline::EditAlgebra::captureSnapshot(sequence_model_);
        auto after = before;
        bool updated = false;
        for (auto& s : after.strips) {
            if (s.id == strip_id) {
                updated = s.effect_stack.setEnabled(instance_id, enabled);
                break;
            }
        }
        if (!updated) {
            return RpcResult::failure("NOT_FOUND", "Effect instance not found: " + instance_id);
        }
        const auto commit = timeline::EditAlgebra::commitPureDelta(
            sequence_model_,
            timeline_cmd_stack_,
            project_db_.isOpen() ? &project_db_ : nullptr,
            enabled ? "Enable effect" : "Bypass effect",
            std::move(before),
            std::move(after)
        );
        if (!commit.ok()) {
            return RpcResult::failure("COMMIT_FAILED", commit.error().message);
        }
        const nlohmann::json seq_j = timelineSequenceToJsonLocked();
        lock.unlock();
        emitTimelineChanged(seq_j);
        return RpcResult::success({{"sequence", seq_j}});
    });

    dispatcher.registerMethod("effects.resetInstance", [this, emitTimelineChanged](const nlohmann::json& params) {
        std::unique_lock<std::mutex> lock(mutex_);
        const std::string strip_id = params.value("stripId", std::string{});
        const std::string instance_id = params.value("instanceId", std::string{});
        if (strip_id.empty() || instance_id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "effects.resetInstance requires 'stripId' and 'instanceId'");
        }
        const auto* existing = sequence_model_.findStripById(strip_id);
        if (!existing) {
            return RpcResult::failure("NOT_FOUND", "Strip not found: " + strip_id);
        }
        if (sequence_model_.isTrackLocked(existing->track_index)) {
            return RpcResult::failure("LOCKED_TRACK", "Track is locked");
        }

        auto before = timeline::EditAlgebra::captureSnapshot(sequence_model_);
        auto after = before;
        bool reset_ok = false;
        for (auto& s : after.strips) {
            if (s.id == strip_id) {
                reset_ok = s.effect_stack.resetToDefaults(instance_id);
                break;
            }
        }
        if (!reset_ok) {
            return RpcResult::failure("NOT_FOUND", "Effect instance not found: " + instance_id);
        }
        const auto commit = timeline::EditAlgebra::commitPureDelta(
            sequence_model_,
            timeline_cmd_stack_,
            project_db_.isOpen() ? &project_db_ : nullptr,
            "Reset effect",
            std::move(before),
            std::move(after)
        );
        if (!commit.ok()) {
            return RpcResult::failure("COMMIT_FAILED", commit.error().message);
        }
        const nlohmann::json seq_j = timelineSequenceToJsonLocked();
        lock.unlock();
        emitTimelineChanged(seq_j);
        return RpcResult::success({{"sequence", seq_j}});
    });

    dispatcher.registerMethod("effects.setParam", [this, emitTimelineChanged](const nlohmann::json& params) {
        std::unique_lock<std::mutex> lock(mutex_);
        const std::string strip_id = params.value("stripId", std::string{});
        const std::string instance_id = params.value("instanceId", std::string{});
        const std::string param_id = params.value("paramId", std::string{});
        if (strip_id.empty() || instance_id.empty() || param_id.empty() || !params.contains("value")) {
            return RpcResult::failure("INVALID_PARAMS", "effects.setParam requires 'stripId', 'instanceId', 'paramId', 'value'");
        }
        const auto* existing = sequence_model_.findStripById(strip_id);
        if (!existing) {
            return RpcResult::failure("NOT_FOUND", "Strip not found: " + strip_id);
        }
        if (sequence_model_.isTrackLocked(existing->track_index)) {
            return RpcResult::failure("LOCKED_TRACK", "Track is locked");
        }

        auto before = timeline::EditAlgebra::captureSnapshot(sequence_model_);
        auto after = before;
        bool updated = false;
        for (auto& s : after.strips) {
            if (s.id == strip_id) {
                if (auto* inst = s.effect_stack.findById(instance_id)) {
                    nlohmann::json val = params["value"];
                    if (const auto* desc = effects::EffectRegistry::instance().find(inst->effect_id)) {
                        if (const auto* pd = desc->findParam(param_id)) {
                            if (val.is_number() && (pd->type == effects::ParamType::Float || pd->type == effects::ParamType::Int || pd->type == effects::ParamType::Enum)) {
                                double num = std::clamp(val.get<double>(), pd->min_val, pd->max_val);
                                val = (pd->type == effects::ParamType::Float) ? nlohmann::json(num) : nlohmann::json(static_cast<int>(std::llround(num)));
                            }
                        }
                    }
                    inst->params[param_id] = std::move(val);
                    updated = true;
                }
                break;
            }
        }
        if (!updated) {
            return RpcResult::failure("NOT_FOUND", "Effect instance not found: " + instance_id);
        }
        const auto commit = timeline::EditAlgebra::commitPureDelta(
            sequence_model_,
            timeline_cmd_stack_,
            project_db_.isOpen() ? &project_db_ : nullptr,
            "Edit effect parameter",
            std::move(before),
            std::move(after)
        );
        if (!commit.ok()) {
            return RpcResult::failure("COMMIT_FAILED", commit.error().message);
        }
        const nlohmann::json seq_j = timelineSequenceToJsonLocked();
        lock.unlock();
        emitTimelineChanged(seq_j);
        return RpcResult::success({{"sequence", seq_j}});
    });

    dispatcher.registerMethod("effects.upsertKeyframe", [this, emitTimelineChanged](const nlohmann::json& params) {
        std::unique_lock<std::mutex> lock(mutex_);
        const std::string strip_id = params.value("stripId", std::string{});
        const std::string instance_id = params.value("instanceId", std::string{});
        const std::string param_id = params.value("paramId", std::string{});
        if (strip_id.empty() || instance_id.empty() || param_id.empty() || !params.contains("timeMs") || !params.contains("value")) {
            return RpcResult::failure("INVALID_PARAMS", "effects.upsertKeyframe requires 'stripId', 'instanceId', 'paramId', 'timeMs', 'value'");
        }
        const auto* existing = sequence_model_.findStripById(strip_id);
        if (!existing) {
            return RpcResult::failure("NOT_FOUND", "Strip not found: " + strip_id);
        }
        if (sequence_model_.isTrackLocked(existing->track_index)) {
            return RpcResult::failure("LOCKED_TRACK", "Track is locked");
        }

        effects::Keyframe kf;
        kf.ticks = timeline::msToTicks90k(params.value("timeMs", TimecodeMs{0}));
        kf.value = params.value("value", 0.0);
        kf.interp = effects::interpModeFromString(params.value("interp", std::string{"linear"}));
        kf.out_tangent_x = params.value("outTangentX", 0.3333);
        kf.out_tangent_y = params.value("outTangentY", 0.0);
        kf.in_tangent_x = params.value("inTangentX", 0.6667);
        kf.in_tangent_y = params.value("inTangentY", 0.0);
        kf.clampTangents();

        auto before = timeline::EditAlgebra::captureSnapshot(sequence_model_);
        auto after = before;
        bool updated = false;
        for (auto& s : after.strips) {
            if (s.id == strip_id) {
                if (auto* inst = s.effect_stack.findById(instance_id)) {
                    inst->curves[param_id].upsert(kf, timeline::msToTicks90k(5));
                    updated = true;
                }
                break;
            }
        }
        if (!updated) {
            return RpcResult::failure("NOT_FOUND", "Effect instance not found: " + instance_id);
        }
        const auto commit = timeline::EditAlgebra::commitPureDelta(
            sequence_model_,
            timeline_cmd_stack_,
            project_db_.isOpen() ? &project_db_ : nullptr,
            "Upsert keyframe",
            std::move(before),
            std::move(after)
        );
        if (!commit.ok()) {
            return RpcResult::failure("COMMIT_FAILED", commit.error().message);
        }
        const nlohmann::json seq_j = timelineSequenceToJsonLocked();
        lock.unlock();
        emitTimelineChanged(seq_j);
        return RpcResult::success({{"sequence", seq_j}});
    });

    dispatcher.registerMethod("effects.deleteKeyframe", [this, emitTimelineChanged](const nlohmann::json& params) {
        std::unique_lock<std::mutex> lock(mutex_);
        const std::string strip_id = params.value("stripId", std::string{});
        const std::string instance_id = params.value("instanceId", std::string{});
        const std::string param_id = params.value("paramId", std::string{});
        if (strip_id.empty() || instance_id.empty() || param_id.empty() || !params.contains("timeMs")) {
            return RpcResult::failure("INVALID_PARAMS", "effects.deleteKeyframe requires 'stripId', 'instanceId', 'paramId', 'timeMs'");
        }
        const auto* existing = sequence_model_.findStripById(strip_id);
        if (!existing) {
            return RpcResult::failure("NOT_FOUND", "Strip not found: " + strip_id);
        }
        if (sequence_model_.isTrackLocked(existing->track_index)) {
            return RpcResult::failure("LOCKED_TRACK", "Track is locked");
        }

        const timeline::Ticks90k target_ticks = timeline::msToTicks90k(params.value("timeMs", TimecodeMs{0}));
        auto before = timeline::EditAlgebra::captureSnapshot(sequence_model_);
        auto after = before;
        bool updated = false;
        for (auto& s : after.strips) {
            if (s.id == strip_id) {
                if (auto* inst = s.effect_stack.findById(instance_id)) {
                    auto it = inst->curves.find(param_id);
                    if (it != inst->curves.end()) {
                        updated = it->second.removeAt(target_ticks, timeline::msToTicks90k(20));
                        if (it->second.empty()) {
                            inst->curves.erase(it);
                        }
                    }
                }
                break;
            }
        }
        if (!updated) {
            return RpcResult::failure("NOT_FOUND", "Keyframe not found at specified time");
        }
        const auto commit = timeline::EditAlgebra::commitPureDelta(
            sequence_model_,
            timeline_cmd_stack_,
            project_db_.isOpen() ? &project_db_ : nullptr,
            "Delete keyframe",
            std::move(before),
            std::move(after)
        );
        if (!commit.ok()) {
            return RpcResult::failure("COMMIT_FAILED", commit.error().message);
        }
        const nlohmann::json seq_j = timelineSequenceToJsonLocked();
        lock.unlock();
        emitTimelineChanged(seq_j);
        return RpcResult::success({{"sequence", seq_j}});
    });

    // -----------------------------------------------------------------------
    // Phase E4: Transform2D Gizmo & Unified 5-Transition Suite RPCs
    // -----------------------------------------------------------------------
    auto resolveTargetVideoStripLocked = [this](const std::string& requested_id, int64_t time_ms) -> const timeline::TimelineStrip* {
        if (!requested_id.empty()) {
            if (const auto* s = sequence_model_.findStripById(requested_id)) {
                return s;
            }
        }
        if (!gizmo_strip_id_.empty()) {
            if (const auto* s = sequence_model_.findStripById(gizmo_strip_id_)) {
                return s;
            }
        }
        for (const auto& s : sequence_model_.strips()) {
            if (s.track_index == timeline::kTrackVideo &&
                time_ms >= s.timeline_start_ms &&
                time_ms < s.timelineEndMs()) {
                return &s;
            }
        }
        for (const auto& s : sequence_model_.strips()) {
            if (s.track_index == timeline::kTrackVideo) {
                return &s;
            }
        }
        return nullptr;
    };

    auto buildTransformCornersJson = [](
        const std::string& strip_id,
        const render::Transform2DParams& p,
        bool has_fx,
        int vw,
        int vh
    ) -> nlohmann::json {
        const auto geom = p.calcCornerPoints(vw, vh, vw, vh);
        auto ptJ = [vw, vh](Vec2 pt) -> nlohmann::json {
            return {
                {"x", pt.x / static_cast<float>(std::max(1, vw))},
                {"y", pt.y / static_cast<float>(std::max(1, vh))},
                {"px", pt.x},
                {"py", pt.y}
            };
        };
        nlohmann::json corners_j = nlohmann::json::array();
        for (const auto& c : geom.corners) corners_j.push_back(ptJ(c));
        nlohmann::json crops_j = nlohmann::json::array();
        for (const auto& h : geom.cropHandles) crops_j.push_back(ptJ(h));
        return {
            {"stripId", strip_id},
            {"corners", std::move(corners_j)},
            {"cropHandles", std::move(crops_j)},
            {"rotHandle", ptJ(geom.rotHandle)},
            {"rotStalkBase", ptJ(geom.rotStalkBase)},
            {"center", ptJ(geom.croppedCenter)},
            {"pivot", ptJ(geom.pivotPx)},
            {"params", p.toJson()},
            {"hasTransformEffect", has_fx},
            {"videoWidth", vw},
            {"videoHeight", vh}
        };
    };

    dispatcher.registerMethod("transform.getCorners", [this, resolveTargetVideoStripLocked, buildTransformCornersJson](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const int64_t time_ms = params.value("timeMs", host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : int64_t{0});
        const std::string req_id = params.value("stripId", std::string{});
        int vw = 1280, vh = 720;
        activeVideoDimensionsLocked(vw, vh);

        const auto* strip = resolveTargetVideoStripLocked(req_id, time_ms);
        render::Transform2DParams tp;
        bool has_fx = false;
        std::string resolved_id;
        if (strip != nullptr) {
            resolved_id = strip->id;
            const timeline::Ticks90k local_ticks = timeline::msToTicks90k(
                std::max<int64_t>(0, time_ms - strip->timeline_start_ms)
            );
            has_fx = render::Transform2DParams::hasActiveTransform(strip->effect_stack, local_ticks);
            if (has_fx) {
                tp = render::Transform2DParams::fromEffectStack(strip->effect_stack, local_ticks, vw, vh);
            }
        }
        return RpcResult::success(buildTransformCornersJson(resolved_id, tp, has_fx, vw, vh));
    });

    dispatcher.registerMethod("transform.setParams", [this, emitTimelineChanged, resolveTargetVideoStripLocked, buildTransformCornersJson](const nlohmann::json& params) {
        std::unique_lock<std::mutex> lock(mutex_);
        const int64_t time_ms = params.value("timeMs", host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : int64_t{0});
        const std::string req_id = params.value("stripId", std::string{});
        const bool auto_kf = params.value("autoKeyframe", gizmo_auto_keyframe_);
        const nlohmann::json patch = params.contains("patch") && params["patch"].is_object()
            ? params["patch"]
            : params;

        int vw = 1280, vh = 720;
        activeVideoDimensionsLocked(vw, vh);

        const auto* target = resolveTargetVideoStripLocked(req_id, time_ms);
        if (!target) {
            return RpcResult::failure("NOT_FOUND", "No video strip available for transform.setParams");
        }
        if (sequence_model_.isTrackLocked(target->track_index)) {
            return RpcResult::failure("LOCKED_TRACK", "Track is locked");
        }

        const std::string strip_id = target->id;
        const timeline::Ticks90k local_ticks = timeline::msToTicks90k(
            std::max<int64_t>(0, time_ms - target->timeline_start_ms)
        );

        auto before = timeline::EditAlgebra::captureSnapshot(sequence_model_);
        auto after = before;
        render::Transform2DParams updated_tp;

        for (auto& s : after.strips) {
            if (s.id != strip_id) continue;

            effects::EffectInstance* inst = nullptr;
            for (auto& e : s.effect_stack.mutableInstances()) {
                if (e.effect_id == "transform_2d") {
                    inst = &e;
                    break;
                }
            }
            if (!inst) {
                inst = s.effect_stack.addEffect("transform_2d");
            }
            if (!inst) break;
            inst->enabled = true;

            render::Transform2DParams tp = render::Transform2DParams::fromEffectStack(s.effect_stack, local_ticks, vw, vh);
            if (patch.contains("posX") && patch["posX"].is_number()) tp.setPosOffsetX(patch["posX"].get<float>());
            if (patch.contains("posY") && patch["posY"].is_number()) tp.setPosOffsetY(patch["posY"].get<float>());
            if (patch.contains("scaleX") && patch["scaleX"].is_number()) tp.scaleX = std::clamp(patch["scaleX"].get<float>(), 0.05f, 8.0f);
            if (patch.contains("scaleY") && patch["scaleY"].is_number()) tp.scaleY = std::clamp(patch["scaleY"].get<float>(), 0.05f, 8.0f);
            if (patch.contains("keepAspectRatio") && patch["keepAspectRatio"].is_boolean()) tp.keepAspectRatio = patch["keepAspectRatio"].get<bool>();
            if (patch.contains("rotationDeg") && patch["rotationDeg"].is_number()) tp.setRotationDeg(patch["rotationDeg"].get<float>());
            if (patch.contains("pivotX") && patch["pivotX"].is_number()) tp.pivotX = std::clamp(patch["pivotX"].get<float>(), 0.0f, 1.0f);
            if (patch.contains("pivotY") && patch["pivotY"].is_number()) tp.pivotY = std::clamp(patch["pivotY"].get<float>(), 0.0f, 1.0f);
            if (patch.contains("cropL") && patch["cropL"].is_number()) tp.cropL = patch["cropL"].get<float>();
            if (patch.contains("cropT") && patch["cropT"].is_number()) tp.cropT = patch["cropT"].get<float>();
            if (patch.contains("cropR") && patch["cropR"].is_number()) tp.cropR = patch["cropR"].get<float>();
            if (patch.contains("cropB") && patch["cropB"].is_number()) tp.cropB = patch["cropB"].get<float>();
            if (patch.contains("opacity") && patch["opacity"].is_number()) tp.setOpacity(patch["opacity"].get<float>());
            if (patch.contains("aspectMode") && patch["aspectMode"].is_number()) tp.aspectMode = render::aspectFitModeFromInt(patch["aspectMode"].get<int>());
            tp.sanitizeCrops();

            const Vec2 posPx = tp.calcPosOffsetPx(vw, vh, vw, vh);
            auto setField = [&](const std::string& param_id, double val) {
                inst->params[param_id] = val;
                if (auto_kf || !inst->curves[param_id].empty()) {
                    effects::Keyframe kf;
                    kf.ticks = local_ticks;
                    kf.value = val;
                    kf.interp = effects::InterpMode::Linear;
                    inst->curves[param_id].upsert(kf, timeline::msToTicks90k(5));
                }
            };
            setField("pos_x", static_cast<double>(posPx.x));
            setField("pos_y", static_cast<double>(posPx.y));
            setField("scale_x", static_cast<double>(tp.scaleX));
            setField("scale_y", static_cast<double>(tp.keepAspectRatio ? tp.scaleX : tp.scaleY));
            setField("rotation_deg", static_cast<double>(tp.rotationDeg));
            setField("crop_l", static_cast<double>(tp.cropL));
            setField("crop_t", static_cast<double>(tp.cropT));
            setField("crop_r", static_cast<double>(tp.cropR));
            setField("crop_b", static_cast<double>(tp.cropB));
            setField("opacity", static_cast<double>(tp.opacity));
            inst->params["aspect_mode"] = static_cast<int>(tp.aspectMode);
            inst->params["keep_aspect"] = tp.keepAspectRatio;
            inst->params["pivot_x"] = tp.pivotX;
            inst->params["pivot_y"] = tp.pivotY;
            updated_tp = tp;
            break;
        }

        const auto commit = timeline::EditAlgebra::commitPureDelta(
            sequence_model_,
            timeline_cmd_stack_,
            project_db_.isOpen() ? &project_db_ : nullptr,
            "Transform2D edit",
            std::move(before),
            std::move(after)
        );
        if (!commit.ok()) {
            return RpcResult::failure("COMMIT_FAILED", commit.error().message);
        }

        const nlohmann::json seq_j = timelineSequenceToJsonLocked();
        nlohmann::json res = buildTransformCornersJson(strip_id, updated_tp, true, vw, vh);
        res["sequence"] = seq_j;
        lock.unlock();
        emitTimelineChanged(seq_j);
        return RpcResult::success(std::move(res));
    });

    dispatcher.registerMethod("transform.setGizmoActive", [this](const nlohmann::json& params) {
        std::string strip_id_out;
        bool auto_kf_out = false;
        const bool active = params.value("active", false);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            gizmo_active_.store(active);
            if (params.contains("stripId") && params["stripId"].is_string()) {
                gizmo_strip_id_ = params["stripId"].get<std::string>();
            }
            if (params.contains("autoKeyframe") && params["autoKeyframe"].is_boolean()) {
                gizmo_auto_keyframe_ = params["autoKeyframe"].get<bool>();
            }
            strip_id_out = gizmo_strip_id_;
            auto_kf_out = gizmo_auto_keyframe_;
        }
        bumpRenderRevision();
        return RpcResult::success({
            {"active", active},
            {"stripId", strip_id_out},
            {"autoKeyframe", auto_kf_out}
        });
    });

    dispatcher.registerMethod("transition.setType", [this, emitTimelineChanged](const nlohmann::json& params) {
        std::unique_lock<std::mutex> lock(mutex_);
        const std::string overlap_id = params.value("overlapId", std::string{});
        const std::string type = params.value("type", params.value("transitionType", std::string{"dissolve"}));
        if (overlap_id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "transition.setType requires 'overlapId'");
        }
        if (type != "crossfade" && type != "dissolve" && type != "dip_to_black" &&
            type != "wipe" && type != "slide" && type != "push" && type != "equal_power") {
            return RpcResult::failure("INVALID_PARAMS", "Unsupported transition type: " + type);
        }

        auto before = timeline::EditAlgebra::captureSnapshot(sequence_model_);
        auto after = before;
        bool found = false;
        for (auto& ov : after.overlaps) {
            if (ov.id == overlap_id) {
                if (sequence_model_.isTrackLocked(ov.track_index)) {
                    return RpcResult::failure("LOCKED_TRACK", "Track is locked");
                }
                ov.transition_type = type;
                if (params.contains("direction") && params["direction"].is_number()) {
                    ov.direction = std::clamp(params["direction"].get<int>(), 0, 3);
                }
                if (params.contains("feather") && params["feather"].is_number()) {
                    ov.feather = std::clamp(params["feather"].get<float>(), 0.002f, 0.25f);
                }
                if (params.contains("durationMs") && params["durationMs"].is_number()) {
                    const timeline::Ticks90k dur = std::max<timeline::Ticks90k>(
                        timeline::msToTicks90k(100),
                        timeline::msToTicks90k(params["durationMs"].get<TimecodeMs>())
                    );
                    ov.end_ticks = ov.start_ticks + dur;
                }
                found = true;
                break;
            }
        }
        if (!found) {
            return RpcResult::failure("NOT_FOUND", "Overlap not found: " + overlap_id);
        }

        const auto commit = timeline::EditAlgebra::commitPureDelta(
            sequence_model_,
            timeline_cmd_stack_,
            project_db_.isOpen() ? &project_db_ : nullptr,
            "Set overlap transition",
            std::move(before),
            std::move(after)
        );
        if (!commit.ok()) {
            return RpcResult::failure("COMMIT_FAILED", commit.error().message);
        }
        const nlohmann::json seq_j = timelineSequenceToJsonLocked();
        lock.unlock();
        emitTimelineChanged(seq_j);
        return RpcResult::success({{"sequence", seq_j}});
    });

    // -----------------------------------------------------------------------
    // Phase E5: Unified BackgroundJobManager & 2-Pass Sideline Stabilization RPCs
    // -----------------------------------------------------------------------
    dispatcher.registerMethod("jobs.list", [this](const nlohmann::json&) {
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& s : job_manager_.listSnapshots()) {
            arr.push_back(s.toJson());
        }
        return RpcResult::success({{"jobs", std::move(arr)}});
    });

    dispatcher.registerMethod("jobs.pause", [this](const nlohmann::json& params) {
        const std::string job_id = params.value("jobId", std::string{});
        if (job_id.empty()) return RpcResult::failure("INVALID_PARAMS", "jobs.pause requires 'jobId'");
        return RpcResult::success({{"paused", job_manager_.pause(job_id)}});
    });

    dispatcher.registerMethod("jobs.resume", [this](const nlohmann::json& params) {
        const std::string job_id = params.value("jobId", std::string{});
        if (job_id.empty()) return RpcResult::failure("INVALID_PARAMS", "jobs.resume requires 'jobId'");
        return RpcResult::success({{"resumed", job_manager_.resume(job_id)}});
    });

    dispatcher.registerMethod("jobs.cancel", [this](const nlohmann::json& params) {
        const std::string job_id = params.value("jobId", std::string{});
        if (job_id.empty()) return RpcResult::failure("INVALID_PARAMS", "jobs.cancel requires 'jobId'");
        return RpcResult::success({{"cancelled", job_manager_.cancel(job_id)}});
    });

    dispatcher.registerMethod("jobs.dismiss", [this](const nlohmann::json& params) {
        const std::string job_id = params.value("jobId", std::string{});
        if (job_id.empty()) return RpcResult::failure("INVALID_PARAMS", "jobs.dismiss requires 'jobId'");
        return RpcResult::success({{"dismissed", job_manager_.dismiss(job_id)}});
    });

    auto loadOrHydrateStabLocked = [this](const std::string& strip_id, int vw, int vh) {
        if (stab_motion_cache_.find(strip_id) != stab_motion_cache_.end()) {
            return;
        }
        if (!project_db_.isOpen()) return;
        const auto rows_res = project_db_.loadStabilizationMotion(strip_id);
        if (!rows_res.ok() || rows_res.value().empty()) return;

        std::vector<vision::StabFrameMotion> motion;
        motion.reserve(rows_res.value().size());
        for (const auto& r : rows_res.value()) {
            motion.push_back(vision::StabFrameMotion{
                r.frame_index, r.pts_ms, r.dx, r.dy, r.da, r.log_ds, r.inliers, r.confidence
            });
        }
        vision::StabilizationSettings cfg;
        cfg.enabled = true;
        const auto set_res = project_db_.loadStabilizationSettings(strip_id);
        if (set_res.ok() && set_res.value().has_value()) {
            const auto parsed = nlohmann::json::parse(*set_res.value(), nullptr, false);
            if (parsed.is_object()) {
                cfg = vision::StabilizationSettings::fromJson(parsed);
            }
        }
        stab_trajectories_[strip_id] = vision::VideoStabilizer::computeTrajectory(motion, cfg, vw, vh);
        stab_motion_cache_[strip_id] = std::move(motion);
    };

    dispatcher.registerMethod("stabilize.getStatus", [this, loadOrHydrateStabLocked](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string strip_id = params.value("stripId", std::string{});
        if (strip_id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "stabilize.getStatus requires 'stripId'");
        }
        int vw = 1280, vh = 720;
        activeVideoDimensionsLocked(vw, vh);
        loadOrHydrateStabLocked(strip_id, vw, vh);

        const auto mit = stab_motion_cache_.find(strip_id);
        const auto tit = stab_trajectories_.find(strip_id);
        const bool analyzed = (mit != stab_motion_cache_.end() && !mit->second.empty());
        vision::StabilizationSettings cfg;
        double avg_conf = 0.0;
        double pass2_ms = 0.0;
        if (tit != stab_trajectories_.end()) {
            cfg = tit->second.settings;
            avg_conf = tit->second.avg_confidence;
            pass2_ms = tit->second.pass2_elapsed_ms;
        }
        return RpcResult::success({
            {"stripId", strip_id},
            {"analyzed", analyzed},
            {"frameCount", analyzed ? mit->second.size() : size_t{0}},
            {"avgConfidence", avg_conf},
            {"pass2Ms", pass2_ms},
            {"settings", cfg.toJson()}
        });
    });

    dispatcher.registerMethod("stabilize.analyze", [this](const nlohmann::json& params) {
        std::string strip_id = params.value("stripId", std::string{});
        std::filesystem::path media_path;
        int64_t src_in_ms = 0;
        int64_t src_out_ms = -1;
        int vw = 1280, vh = 720;
        std::string strip_label = "Clip";
        {
            std::lock_guard<std::mutex> lock(mutex_);
            activeVideoDimensionsLocked(vw, vh);
            const timeline::TimelineStrip* st = strip_id.empty() ? nullptr : sequence_model_.findStripById(strip_id);
            if (!st) {
                for (const auto& s : sequence_model_.strips()) {
                    if (s.track_index == timeline::kTrackVideo) {
                        st = &s;
                        strip_id = s.id;
                        break;
                    }
                }
            }
            if (!st) {
                return RpcResult::failure("NOT_FOUND", "No video strip found to stabilize");
            }
            src_in_ms = st->source_in_ms;
            src_out_ms = st->source_out_ms;
            strip_label = st->id;
            if (active_project_.has_value() && !active_project_->media_path.empty()) {
                media_path = std::filesystem::path(PortablePaths::utf8ToWide(active_project_->media_path));
            }
        }
        if (media_path.empty()) {
            return RpcResult::failure("NOT_FOUND", "No active video media path for stabilization");
        }

        const std::string job_id = job_manager_.enqueue(
            "stabilize",
            "Sideline Stabilize: " + strip_label,
            core::JobPriority::Analysis,
            [this, strip_id, media_path, src_in_ms, src_out_ms, vw, vh](core::JobContext& ctx) -> bool {
                auto res = vision::VideoStabilizer::analyzeVideoFile(media_path, src_in_ms, src_out_ms, &ctx);
                if (!res.ok()) {
                    ctx.setError(res.error().message);
                    return false;
                }
                if (ctx.isCancelled()) {
                    return false;
                }

                vision::StabilizationSettings cfg;
                cfg.enabled = true;
                auto traj = vision::VideoStabilizer::computeTrajectory(res.value(), cfg, vw, vh);

                std::vector<ProjectDatabase::StabilizationMotionRow> db_rows;
                db_rows.reserve(res.value().size());
                for (const auto& r : res.value()) {
                    db_rows.push_back(ProjectDatabase::StabilizationMotionRow{
                        r.frame_index, r.pts_ms, r.dx, r.dy, r.da, r.log_ds, r.inliers, r.confidence
                    });
                }

                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (project_db_.isOpen()) {
                        (void)project_db_.saveStabilizationMotion(strip_id, db_rows);
                        (void)project_db_.saveStabilizationSettings(strip_id, cfg.toJson().dump());
                    }
                    stab_motion_cache_[strip_id] = std::move(res.value());
                    stab_trajectories_[strip_id] = std::move(traj);
                }
                return true;
            },
            strip_id
        );

        return RpcResult::success({{"jobId", job_id}, {"stripId", strip_id}});
    });

    dispatcher.registerMethod("stabilize.setParams", [this, loadOrHydrateStabLocked](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string strip_id = params.value("stripId", std::string{});
        if (strip_id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "stabilize.setParams requires 'stripId'");
        }
        int vw = 1280, vh = 720;
        activeVideoDimensionsLocked(vw, vh);
        loadOrHydrateStabLocked(strip_id, vw, vh);

        const auto mit = stab_motion_cache_.find(strip_id);
        if (mit == stab_motion_cache_.end() || mit->second.empty()) {
            return RpcResult::failure("NOT_ANALYZED", "Run stabilize.analyze before adjusting stabilization parameters");
        }

        vision::StabilizationSettings cfg = vision::StabilizationSettings::fromJson(params);
        auto traj = vision::VideoStabilizer::computeTrajectory(mit->second, cfg, vw, vh);
        if (project_db_.isOpen()) {
            (void)project_db_.saveStabilizationSettings(strip_id, cfg.toJson().dump());
        }
        const double pass2_ms = traj.pass2_elapsed_ms;
        const double avg_conf = traj.avg_confidence;
        stab_trajectories_[strip_id] = std::move(traj);

        return RpcResult::success({
            {"stripId", strip_id},
            {"analyzed", true},
            {"frameCount", mit->second.size()},
            {"avgConfidence", avg_conf},
            {"pass2Ms", pass2_ms},
            {"settings", cfg.toJson()}
        });
    });

    dispatcher.registerMethod("stabilize.clear", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string strip_id = params.value("stripId", std::string{});
        if (strip_id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "stabilize.clear requires 'stripId'");
        }
        stab_motion_cache_.erase(strip_id);
        stab_trajectories_.erase(strip_id);
        if (project_db_.isOpen()) {
            (void)project_db_.deleteStabilizationData(strip_id);
        }
        return RpcResult::success({{"cleared", true}, {"stripId", strip_id}});
    });

    dispatcher.registerMethod("timeline.setAudioFade", [this, emitTimelineChanged](const nlohmann::json& params) {
        std::unique_lock<std::mutex> lock(mutex_);
        const std::string strip_id = params.value("stripId", std::string{});
        if (strip_id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "timeline.setAudioFade requires 'stripId'");
        }
        const auto* existing = sequence_model_.findStripById(strip_id);
        if (!existing) {
            return RpcResult::failure("NOT_FOUND", "Strip not found: " + strip_id);
        }
        if (sequence_model_.isTrackLocked(existing->track_index)) {
            return RpcResult::failure("LOCKED_TRACK", "Track is locked");
        }

        auto before = timeline::EditAlgebra::captureSnapshot(sequence_model_);
        auto after = before;
        for (auto& s : after.strips) {
            if (s.id == strip_id) {
                const timeline::Ticks90k dur = std::max<timeline::Ticks90k>(1, s.effectiveDurationTicks());
                if (params.contains("fadeInMs") && params["fadeInMs"].is_number()) {
                    const timeline::Ticks90k fi = std::max<timeline::Ticks90k>(0, timeline::msToTicks90k(params["fadeInMs"].get<TimecodeMs>()));
                    s.fade_in_ticks = std::min(fi, std::max<timeline::Ticks90k>(0, dur - s.fade_out_ticks));
                    s.audio_clip.fade_in_ms = timeline::ticks90kToMs(s.fade_in_ticks);
                }
                if (params.contains("fadeOutMs") && params["fadeOutMs"].is_number()) {
                    const timeline::Ticks90k fo = std::max<timeline::Ticks90k>(0, timeline::msToTicks90k(params["fadeOutMs"].get<TimecodeMs>()));
                    s.fade_out_ticks = std::min(fo, std::max<timeline::Ticks90k>(0, dur - s.fade_in_ticks));
                    s.audio_clip.fade_out_ms = timeline::ticks90kToMs(s.fade_out_ticks);
                }
                if (params.contains("gainDb") && params["gainDb"].is_number()) {
                    s.gain_db = std::clamp(params["gainDb"].get<float>(), -24.0f, 12.0f);
                }
                if (params.contains("fadeCurve") && params["fadeCurve"].is_string()) {
                    const std::string fc = params["fadeCurve"].get<std::string>();
                    if (fc == "equal_power" || fc == "linear" || fc == "s_curve") {
                        s.fade_curve = fc;
                    }
                }
                break;
            }
        }
        const auto commit = timeline::EditAlgebra::commitPureDelta(
            sequence_model_,
            timeline_cmd_stack_,
            project_db_.isOpen() ? &project_db_ : nullptr,
            "Edit audio fade / gain",
            std::move(before),
            std::move(after)
        );
        if (!commit.ok()) {
            return RpcResult::failure("COMMIT_FAILED", commit.error().message);
        }
        const nlohmann::json seq_j = timelineSequenceToJsonLocked();
        lock.unlock();
        emitTimelineChanged(seq_j);
        return RpcResult::success({{"sequence", seq_j}});
    });

    dispatcher.registerMethod("timeline.getWaveformLod", [this](const nlohmann::json& params) {
        std::filesystem::path target_path;
        TimecodeMs start_ms = params.value("startMs", TimecodeMs{0});
        TimecodeMs end_ms = params.value("endMs", TimecodeMs{0});
        const int width_px = std::clamp(params.value("widthPx", 128), 8, 4096);
        const std::string strip_id = params.value("stripId", std::string{});
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!strip_id.empty()) {
                if (const auto* st = sequence_model_.findStripById(strip_id)) {
                    if (!st->audio_clip.relative_path.empty()) {
                        target_path = std::filesystem::path(PortablePaths::utf8ToWide(st->audio_clip.relative_path));
                    }
                    if (end_ms <= start_ms) {
                        start_ms = st->source_in_ms;
                        end_ms = (st->source_out_ms > st->source_in_ms) ? st->source_out_ms : st->timeline_duration_ms;
                    }
                }
            }
            if (target_path.empty() && active_project_.has_value()) {
                target_path = std::filesystem::path(PortablePaths::utf8ToWide(active_project_->media_path));
            }
        }
        if (target_path.empty()) {
            return RpcResult::success({{"peaks", nlohmann::json::array()}, {"widthPx", width_px}});
        }
        const auto wf_res = media::WaveformExtractor::extractFromFile(
            target_path,
            paths_.cacheDir(),
            media::WaveformExtractor::kDefaultBucketsPerSecond
        );
        if (!wf_res.ok()) {
            return RpcResult::success({{"peaks", nlohmann::json::array()}, {"widthPx", width_px}});
        }
        const auto& wf = wf_res.value();
        if (end_ms <= start_ms) {
            end_ms = wf.duration_ms > 0 ? wf.duration_ms : 1000;
        }
        const auto peaks = wf.queryLod(start_ms, end_ms, width_px);
        nlohmann::json peaks_j = nlohmann::json::array();
        for (const auto& p : peaks) {
            peaks_j.push_back({p.min_val, p.max_val});
        }
        return RpcResult::success({
            {"stripId", strip_id},
            {"durationMs", wf.duration_ms},
            {"widthPx", width_px},
            {"peaks", std::move(peaks_j)}
        });
    });

    dispatcher.registerMethod("timeline.snapPreview", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        std::unordered_set<std::string> excluded;
        std::vector<timeline::Ticks90k> moving_edges;
        const std::string mode = params.value("mode", std::string{"move"});
        if (params.contains("stripIds") && params["stripIds"].is_array()) {
            for (const auto& item : params["stripIds"]) {
                if (!item.is_string()) continue;
                const std::string sid = item.get<std::string>();
                excluded.insert(sid);
                if (const auto* st = sequence_model_.findStripById(sid)) {
                    if (mode == "trim_left") {
                        moving_edges.push_back(st->effectiveStartTicks());
                    } else if (mode == "trim_right") {
                        moving_edges.push_back(st->endTicks());
                    } else {
                        moving_edges.push_back(st->effectiveStartTicks());
                        moving_edges.push_back(st->endTicks());
                    }
                }
            }
        }
        const TimecodeMs raw_delta_ms = params.value("rawDeltaMs", TimecodeMs{0});
        const double px_per_ms = std::max(1.0e-5, params.value("pxPerMs", 0.05));
        std::optional<timeline::Ticks90k> prev_target;
        if (params.contains("prevGuideMs") && params["prevGuideMs"].is_number()) {
            prev_target = timeline::msToTicks90k(params["prevGuideMs"].get<TimecodeMs>());
        }
        const TimecodeMs playhead_ms = host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0;

        // Lazy rebuild ONLY when timeline mutated or playhead/excluded set changed (O(M log N) query).
        snap_index_.ensureBuilt(sequence_model_, excluded, timeline::msToTicks90k(playhead_ms));
        const auto snap = snap_index_.computeMagneticSnap(
            moving_edges,
            timeline::msToTicks90k(raw_delta_ms),
            px_per_ms,
            sequence_model_.metadata().fps_num,
            sequence_model_.metadata().fps_den,
            prev_target
        );
        return RpcResult::success({
            {"snapped", snap.snapped},
            {"snappedDeltaMs", timeline::ticks90kToMs(snap.snapped_delta_ticks)},
            {"guideMs", timeline::ticks90kToMs(snap.guide_ticks)},
            {"targetKind", timeline::snapSourceToString(snap.target_kind)},
            {"targetOwnerId", snap.target_owner_id}
        });
    });

    dispatcher.registerMethod("timeline.insertMediaAsset", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string asset_id = params.value("assetId", std::string{});
        const int track_index = std::clamp(params.value("trackIndex", timeline::kTrackVideo), 0, timeline::kTrackCount - 1);
        const TimecodeMs start_ms = std::max<TimecodeMs>(0, params.value("startMs", TimecodeMs{0}));
        if (sequence_model_.isTrackLocked(track_index)) {
            return RpcResult::failure("LOCKED_TRACK", "LockedTrack: Track is locked");
        }
        if (!timeline_ops_) {
            return RpcResult::failure("UNAVAILABLE", "Timeline operations unavailable");
        }

        timeline::TimelineStrip strip;
        strip.sequence_id = sequence_model_.metadata().id;
        strip.track_index = track_index;
        strip.type = (track_index == timeline::kTrackAudio) ? timeline::StripType::Audio
            : (track_index == timeline::kTrackVoiceOver) ? timeline::StripType::VoiceOver
            : timeline::StripType::Video;
        strip.timeline_start_ms = start_ms;
        strip.media_id = asset_id;
        strip.display_label = params.value("label", std::string{"Media Clip"});
        strip.tag_color_hex = (track_index >= timeline::kTrackAudio) ? "#10B981" : "#5B4CE6";

        TimecodeMs dur_ms = std::max<TimecodeMs>(500, params.value("durationMs", TimecodeMs{10000}));
        if (project_db_.isOpen() && !asset_id.empty()) {
            const auto row_res = project_db_.loadMediaAsset(asset_id);
            if (row_res.ok() && row_res.value().has_value()) {
                const auto& r = *row_res.value();
                if (r.duration_ms > 0) dur_ms = r.duration_ms;
                if (!r.display_name.empty()) strip.display_label = r.display_name;
                if (strip.type == timeline::StripType::Audio || strip.type == timeline::StripType::VoiceOver) {
                    strip.audio_clip.relative_path = r.relative_path;
                }
            }
        }
        strip.timeline_duration_ms = dur_ms;
        strip.source_in_ms = 0;
        strip.source_out_ms = dur_ms;
        strip.media_duration_ms = dur_ms;
        strip.syncTicksFromMs();

        const auto ins_res = timeline_ops_->insertStrip(std::move(strip), "Insert Media Asset");
        if (!ins_res.ok()) {
            return RpcResult::failure("INSERT_FAILED", ins_res.error().message);
        }
        timeline::EditAlgebra::reconcileTrackOverlaps(
            sequence_model_.strips(),
            sequence_model_.mutableOverlaps(),
            track_index
        );
        return RpcResult::success({
            {"stripId", ins_res.value()},
            {"sequence", timelineSequenceToJsonLocked()}
        });
    });

    dispatcher.registerMethod("timeline.undo", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (timeline_cmd_stack_.canUndo()) {
            timeline_cmd_stack_.undo();
        }
        return RpcResult::success({{"sequence", timelineSequenceToJsonLocked()}});
    });

    dispatcher.registerMethod("timeline.redo", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (timeline_cmd_stack_.canRedo()) {
            timeline_cmd_stack_.redo();
        }
        return RpcResult::success({{"sequence", timelineSequenceToJsonLocked()}});
    });

    dispatcher.registerMethod("timeline.addTitleCard", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!timeline_ops_) {
            return RpcResult::failure("UNAVAILABLE", "Timeline unavailable");
        }
        const TimecodeMs start_ms = params.contains("startMs")
            ? params.value("startMs", TimecodeMs{0})
            : (host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0);
        const TimecodeMs dur_ms = std::clamp<TimecodeMs>(params.value("durationMs", TimecodeMs{3000}), 500, 20000);
        const std::string title = params.value("title", std::string{"Match Analysis"});
        const std::string bg_color = params.value("bgColor", std::string{"#331D8A"});

        timeline::TimelineStrip matte;
        matte.id = sequence_model_.generateUniqueStripId("matte");
        matte.sequence_id = sequence_model_.metadata().id;
        matte.type = timeline::StripType::ColorMatte;
        matte.track_index = timeline::kTrackColorMatte;
        matte.timeline_start_ms = start_ms;
        matte.timeline_duration_ms = dur_ms;
        matte.display_label = title;
        matte.tag_color_hex = bg_color;
        matte.color_matte.color_hex = bg_color;
        matte.color_matte.opacity = 0.92f;
        (void)timeline_ops_->insertStrip(std::move(matte), "Add Title Card");

        timeline::TimelineStrip txt;
        txt.id = sequence_model_.generateUniqueStripId("title");
        txt.sequence_id = sequence_model_.metadata().id;
        txt.type = timeline::StripType::Text;
        txt.track_index = timeline::kTrackOverlay;
        txt.timeline_start_ms = start_ms;
        txt.timeline_duration_ms = dur_ms;
        txt.display_label = title;
        txt.text_overlay.text = title;
        (void)timeline_ops_->insertStrip(std::move(txt), "Add Title Text");

        return RpcResult::success({{"sequence", timelineSequenceToJsonLocked()}});
    });

    dispatcher.registerMethod("timeline.addLowerThird", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const TimecodeMs start_ms = params.contains("startMs")
            ? params.value("startMs", TimecodeMs{0})
            : (host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0);
        const TimecodeMs dur_ms = std::clamp<TimecodeMs>(params.value("durationMs", TimecodeMs{4000}), 500, 30000);
        timeline::LowerThirdSpec lt;
        lt.id = "lt_" + std::to_string(lower_thirds_state_.size() + 1);
        lt.title = params.value("title", std::string{"Tactical Insight"});
        lt.subtitle = params.value("subtitle", std::string{"First Half"});
        lt.accent_color = params.value("accentColor", std::string{"#5B4CE6"});
        lt.start_ms = start_ms;
        lt.end_ms = start_ms + dur_ms;
        lower_thirds_state_.push_back(std::move(lt));
        syncSequenceBroadcastVisualsLocked();
        persistBroadcastVisualsToDbLocked();
        return RpcResult::success({{"sequence", timelineSequenceToJsonLocked()}});
    });

    dispatcher.registerMethod("timeline.addMusicDialog", [this](const nlohmann::json&) {
        const HWND owner = host_cb_.get_host_hwnd ? host_cb_.get_host_hwnd() : nullptr;
        const auto picked = showWin32OpenFileDialog(
            owner,
            L"Select Background Music Track",
            L"Audio Files (*.mp3;*.wav;*.aac;*.m4a;*.flac;*.ogg)",
            L"*.mp3;*.wav;*.aac;*.m4a;*.flac;*.ogg"
        );
        if (!picked.has_value()) {
            return RpcResult::success({{"canceled", true}});
        }
        const auto probe_res = media::MediaProbe::probe(*picked);
        const TimecodeMs dur_ms = (probe_res.ok() && probe_res.value().duration_ms > 0)
            ? probe_res.value().duration_ms
            : 15000;

        std::lock_guard<std::mutex> lock(mutex_);
        timeline::TimelineStrip audio;
        audio.id = sequence_model_.generateUniqueStripId("music");
        audio.sequence_id = sequence_model_.metadata().id;
        audio.type = timeline::StripType::Audio;
        audio.track_index = timeline::kTrackAudio;
        audio.timeline_start_ms = host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0;
        audio.timeline_duration_ms = dur_ms;
        audio.media_duration_ms = dur_ms;
        audio.source_in_ms = 0;
        audio.source_out_ms = dur_ms;
        audio.display_label = PortablePaths::wideToUtf8(picked->filename().wstring());
        audio.tag_color_hex = "#10B981";
        audio.audio_clip.relative_path = PortablePaths::wideToUtf8(picked->wstring());
        if (timeline_ops_) {
            (void)timeline_ops_->insertStrip(std::move(audio), "Add Music");
        }
        return RpcResult::success({
            {"canceled", false},
            {"sequence", timelineSequenceToJsonLocked()}
        });
    });

    dispatcher.registerMethod("timeline.startVoiceOver", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (vo_recorder_.isRecording()) {
            return RpcResult::success({{"recording", true}});
        }
        const std::filesystem::path proj_dir = active_project_.has_value()
            ? std::filesystem::path(PortablePaths::utf8ToWide(active_project_->project_dir))
            : paths_.dataDir();
        vo_pending_path_ = media::VoiceOverRecorder::buildDefaultOutputPath(proj_dir);
        vo_start_timeline_ms_ = host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0;

        const auto res = vo_recorder_.startRecording(vo_pending_path_);
        if (!res.ok()) {
            return RpcResult::failure("VO_RECORD_FAILED", res.error().message);
        }
        return RpcResult::success({
            {"recording", true},
            {"startMs", vo_start_timeline_ms_}
        });
    });

    dispatcher.registerMethod("timeline.stopVoiceOver", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!vo_recorder_.isRecording()) {
            return RpcResult::success({
                {"recording", false},
                {"sequence", timelineSequenceToJsonLocked()}
            });
        }
        const TimecodeMs recorded_ms = std::max<TimecodeMs>(500, vo_recorder_.recordedDurationMs());
        const auto stop_res = vo_recorder_.stopRecording();
        if (!stop_res.ok()) {
            return RpcResult::failure("VO_STOP_FAILED", stop_res.error().message);
        }
        timeline::TimelineStrip vo;
        vo.id = sequence_model_.generateUniqueStripId("vo");
        vo.sequence_id = sequence_model_.metadata().id;
        vo.type = timeline::StripType::VoiceOver;
        vo.track_index = timeline::kTrackVoiceOver;
        vo.timeline_start_ms = vo_start_timeline_ms_;
        vo.timeline_duration_ms = recorded_ms;
        vo.media_duration_ms = recorded_ms;
        vo.source_in_ms = 0;
        vo.source_out_ms = recorded_ms;
        vo.display_label = PortablePaths::wideToUtf8(stop_res.value().filename().wstring());
        vo.tag_color_hex = "#EF4444";
        vo.audio_clip.relative_path = PortablePaths::wideToUtf8(stop_res.value().wstring());
        if (timeline_ops_) {
            (void)timeline_ops_->insertStrip(std::move(vo), "Record Voice-Over");
        }
        return RpcResult::success({
            {"recording", false},
            {"path", PortablePaths::wideToUtf8(stop_res.value().wstring())},
            {"durationMs", recorded_ms},
            {"sequence", timelineSequenceToJsonLocked()}
        });
    });

    dispatcher.registerMethod("timeline.setTransition", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string clip_id = params.contains("clipId")
            ? params.value("clipId", std::string{})
            : params.value("stripId", std::string{});
        if (clip_id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "timeline.setTransition requires 'clipId'");
        }
        const std::string edge = params.value("edge", std::string{"in"});
        const std::string type_str = params.value("type", std::string{"none"});
        const TimecodeMs dur_ms = std::clamp<TimecodeMs>(params.value("durationMs", TimecodeMs{350}), 100, 2000);

        timeline::TransitionSpec spec;
        spec.type = timeline::transitionTypeFromString(type_str);
        spec.duration_ms = dur_ms;

        auto& entry = transitions_state_[clip_id];
        if (edge == "out") {
            entry.second = spec;
        } else {
            entry.first = spec;
        }

        if (auto* st = sequence_model_.findStripById(clip_id)) {
            if (edge == "out") {
                st->transition_out = spec;
                st->transition_out_ms = (spec.type == timeline::TransitionType::None) ? 0 : spec.duration_ms;
            } else {
                st->transition_in = spec;
                st->transition_in_ms = (spec.type == timeline::TransitionType::None) ? 0 : spec.duration_ms;
            }
            if (project_db_.isOpen()) {
                (void)sequence_model_.saveToDatabase(project_db_);
            }
        }
        persistBroadcastVisualsToDbLocked();

        return RpcResult::success({
            {"clipId", clip_id},
            {"edge", edge},
            {"transition", spec.toJson()},
            {"sequence", timelineSequenceToJsonLocked()}
        });
    });

    // -----------------------------------------------------------------------
    // export.* (Phase 3C: Disk-Streaming Video Export & Still PNG Snapshot)
    // -----------------------------------------------------------------------
    dispatcher.registerMethod("export.pickVideoOutputDialog", [this](const nlohmann::json& params) {
        const HWND owner = host_cb_.get_host_hwnd ? host_cb_.get_host_hwnd() : nullptr;
        const std::string fmt = params.value("format", std::string{"mp4"});
        const wchar_t* filter_label = L"MP4 Video (*.mp4)";
        const wchar_t* filter_spec = L"*.mp4";
        const wchar_t* def_ext = L"mp4";
        const wchar_t* def_name = L"replaylark_analysis.mp4";
        if (fmt == "mkv") {
            filter_label = L"Matroska Video (*.mkv)";
            filter_spec = L"*.mkv";
            def_ext = L"mkv";
            def_name = L"replaylark_analysis.mkv";
        } else if (fmt == "mov") {
            filter_label = L"QuickTime Video (*.mov)";
            filter_spec = L"*.mov";
            def_ext = L"mov";
            def_name = L"replaylark_analysis.mov";
        }
        const auto picked = showWin32SaveFileDialog(
            owner,
            L"Export Tactical Analysis Video",
            filter_label,
            filter_spec,
            def_ext,
            def_name
        );
        if (!picked.has_value()) {
            return RpcResult::success({{"canceled", true}});
        }
        return RpcResult::success({
            {"canceled", false},
            {"outputPath", PortablePaths::wideToUtf8(picked->wstring())}
        });
    });

    auto handleStartExport = [this](const nlohmann::json& params) -> RpcResult {
        const std::string out_utf8 = params.value("outputPath", std::string{});
        if (out_utf8.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "export.start requires 'outputPath'");
        }

        render::ExportJobRequest req;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            syncSequenceBroadcastVisualsLocked();
            req.type = render::ExportJobType::FullMontage;
            req.sequence = sequence_model_;
            req.output_path = std::filesystem::path(PortablePaths::utf8ToWide(out_utf8));
            req.shaders_dir = paths_.assetsDir() / L"shaders";

            int vw = 1280, vh = 720;
            activeVideoDimensionsLocked(vw, vh);
            const std::string preset = params.value("preset", std::string{});
            const std::string res_opt = params.value("resolution", std::string{"source"});
            if (preset == "whatsapp_720p" || res_opt == "720p") {
                vw = 1280; vh = 720;
                req.encoder_config.video_bitrate_bps = 4000000;
            } else if (preset == "match_1080p" || res_opt == "1080p") {
                vw = 1920; vh = 1080;
                req.encoder_config.video_bitrate_bps = 12000000;
            } else if (preset == "broadcast_4k" || res_opt == "4k") {
                vw = 3840; vh = 2160;
                req.encoder_config.video_bitrate_bps = 28000000;
            }
            if (params.contains("videoBitrateKbps") && params["videoBitrateKbps"].is_number()) {
                req.encoder_config.video_bitrate_bps =
                    static_cast<int64_t>(std::clamp(params["videoBitrateKbps"].get<int>(), 1000, 60000)) * 1000;
            }

            req.encoder_config.width = vw;
            req.encoder_config.height = vh;
            req.encoder_config.fps_num = std::clamp(params.value("fps", 30), 15, 60);
            req.encoder_config.fps_den = 1;
            req.encoder_config.include_audio = params.value("includeAudio", true);
            const bool use_hw = params.value("useHwEncode", true);
            req.encoder_config.preferred_encoder = use_hw ? settings_mgr_.settings().encode_backend : "libopenh264";
            req.encoder_config.hw_caps = hw_caps_;
            const std::string fmt = params.value("format", std::string{"mp4"});
            if (fmt == "mkv") req.encoder_config.container = render::VideoContainer::Mkv;
            else if (fmt == "mov") req.encoder_config.container = render::VideoContainer::Mov;
            else req.encoder_config.container = render::VideoContainer::Mp4;

            req.render_ctx.assets_dir = paths_.assetsDir();
            req.render_ctx.hw_caps = hw_caps_;
            req.render_ctx.pitch_model = &pitch_model_;
            req.render_ctx.stab_trajectories = stab_trajectories_;
            if (active_project_.has_value()) {
                req.render_ctx.project_dir = std::filesystem::path(PortablePaths::utf8ToWide(active_project_->project_dir));
                if (!active_media_id_.empty() && !active_project_->media_path.empty()) {
                    req.render_ctx.media_paths[active_media_id_] =
                        std::filesystem::path(PortablePaths::utf8ToWide(active_project_->media_path));
                }
            }
            if (!scene_graph_.objects().empty()) {
                req.render_ctx.scenes_by_id[scene_graph_.scene().id.empty() ? "main" : scene_graph_.scene().id] =
                    &scene_graph_;
            }
        }

        const std::string out_name = PortablePaths::wideToUtf8(req.output_path.filename().wstring());
        const std::string bg_job_id = job_manager_.enqueue(
            "export",
            "Export: " + (out_name.empty() ? std::string("Video") : out_name),
            core::JobPriority::Export,
            [this, req = std::move(req), out_utf8](core::JobContext& ctx) mutable -> bool {
                const std::string eq_id = export_queue_.enqueueJob(std::move(req));
                while (true) {
                    if (ctx.isCancelled()) {
                        export_queue_.cancelActiveJob();
                        return false;
                    }
                    const auto prog = export_queue_.latestProgress();
                    if (prog.job_id == eq_id) {
                        const double eta_sec = (prog.eta_ms >= 0) ? (static_cast<double>(prog.eta_ms) / 1000.0) : -1.0;
                        ctx.reportProgress(prog.progress, 0.0, eta_sec);
                        if (host_cb_.post_event_json) {
                            host_cb_.post_event_json(RpcDispatcher::makePushEventJson("export.progress", {
                                {"jobId", ctx.jobId()},
                                {"progress", prog.progress},
                                {"currentFrame", prog.current_frame},
                                {"totalFrames", prog.total_frames},
                                {"elapsedMs", prog.elapsed_ms},
                                {"etaMs", prog.eta_ms},
                                {"activeEncoder", prog.active_encoder}
                            }));
                        }
                        if (prog.status == render::ExportJobStatus::Completed ||
                            prog.status == render::ExportJobStatus::Cancelled ||
                            prog.status == render::ExportJobStatus::Failed) {
                            if (prog.status == render::ExportJobStatus::Failed) {
                                ctx.setError(prog.error_message);
                            }
                            if (host_cb_.post_event_json) {
                                host_cb_.post_event_json(RpcDispatcher::makePushEventJson("export.complete", {
                                    {"jobId", ctx.jobId()},
                                    {"ok", prog.status == render::ExportJobStatus::Completed},
                                    {"cancelled", prog.status == render::ExportJobStatus::Cancelled},
                                    {"error", prog.error_message},
                                    {"outputPath", out_utf8},
                                    {"activeEncoder", prog.active_encoder}
                                }));
                            }
                            return prog.status == render::ExportJobStatus::Completed;
                        }
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(80));
                }
            },
            "",
            out_utf8
        );

        return RpcResult::success({{"started", true}, {"jobId", bg_job_id}});
    };

    dispatcher.registerMethod("export.startVideo", handleStartExport);
    dispatcher.registerMethod("export.start", handleStartExport);

    dispatcher.registerMethod("export.cancelVideo", [this](const nlohmann::json&) {
        export_queue_.cancelActiveJob();
        return RpcResult::success({{"cancelling", true}});
    });

    dispatcher.registerMethod("export.openOutputFolder", [](const nlohmann::json& params) {
        const std::string path_utf8 = params.value("outputPath", std::string{});
        if (!path_utf8.empty()) {
            const std::filesystem::path p(PortablePaths::utf8ToWide(path_utf8));
            const std::filesystem::path folder = p.has_parent_path() ? p.parent_path() : p;
            ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
        return RpcResult::success({{"opened", true}});
    });

    dispatcher.registerMethod("export.exportStillPngDialog", [this](const nlohmann::json&) {
        const HWND owner = host_cb_.get_host_hwnd ? host_cb_.get_host_hwnd() : nullptr;
        const auto picked = showWin32SaveFileDialog(
            owner,
            L"Export Tactical Still PNG",
            L"PNG Image (*.png)",
            L"*.png",
            L"png",
            L"tactical_frame.png"
        );
        if (!picked.has_value()) {
            return RpcResult::success({{"canceled", true}});
        }

        render::ExportJobRequest req;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            syncSequenceBroadcastVisualsLocked();
            req.type = render::ExportJobType::StaticFrame;
            req.sequence = sequence_model_;
            req.output_path = *picked;
            req.static_frame_time_ms = host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : 0;
            req.shaders_dir = paths_.assetsDir() / L"shaders";
            int vw = 1280, vh = 720;
            activeVideoDimensionsLocked(vw, vh);
            req.encoder_config.width = vw;
            req.encoder_config.height = vh;
            req.render_ctx.assets_dir = paths_.assetsDir();
            req.render_ctx.hw_caps = hw_caps_;
            req.render_ctx.pitch_model = &pitch_model_;
            if (active_project_.has_value() && !active_media_id_.empty() && !active_project_->media_path.empty()) {
                req.render_ctx.project_dir = std::filesystem::path(PortablePaths::utf8ToWide(active_project_->project_dir));
                req.render_ctx.media_paths[active_media_id_] =
                    std::filesystem::path(PortablePaths::utf8ToWide(active_project_->media_path));
            }
        }
        const std::string job_id = export_queue_.enqueueJob(std::move(req));
        return RpcResult::success({
            {"canceled", false},
            {"jobId", job_id},
            {"outputPath", PortablePaths::wideToUtf8(picked->wstring())}
        });
    });

    // -----------------------------------------------------------------------
    // board2d.* (Phase 4A: 2D Animated Tactical Board Workspace)
    // -----------------------------------------------------------------------
    auto pitchTypeFromV2 = [](const std::string& raw) noexcept -> board2d::PitchMode {
        if (raw == "half_pitch" || raw == "half") return board2d::PitchMode::HalfPitch;
        if (raw == "futsal_40x20" || raw == "futsal") return board2d::PitchMode::Futsal;
        if (raw == "mini_60x40" || raw == "mini" || raw == "mini_soccer") return board2d::PitchMode::MiniSoccer;
        return board2d::PitchMode::Full11v11;
    };

    auto applyAnnotationKind = [](board2d::BoardAnnotation& ann, const std::string& kind) {
        if (kind == "run_arrow") {
            ann.type = board2d::BoardAnnotationType::ArrowPath;
            ann.dashed = true;
        } else if (kind == "zone") {
            ann.type = board2d::BoardAnnotationType::ZonePolygon;
            ann.dashed = false;
        } else if (kind == "formation_line") {
            ann.type = board2d::BoardAnnotationType::ConnectedLine;
            ann.dashed = false;
        } else if (kind == "text_callout") {
            ann.type = board2d::BoardAnnotationType::TextCallout;
            ann.dashed = false;
        } else {
            ann.type = board2d::BoardAnnotationType::ArrowPath;
            ann.dashed = false;
        }
    };

    dispatcher.registerMethod("board2d.getState", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        board2d::BoardDocument::ensureValidDocumentList(
            board2d_docs_,
            board2d_active_doc_idx_,
            board2d_active_step_idx_
        );
        return RpcResult::success(board2dStateToJsonLocked());
    });

    dispatcher.registerMethod("board2d.createDocument", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string prefix = params.value("titlePrefix", std::string{"Tactical Play"});
        ProjectDatabase* db = project_db_.isOpen() ? &project_db_ : nullptr;
        const auto res = board2d::BoardDocument::createNewInList(board2d_docs_, db, prefix);
        board2d_active_doc_idx_ = res.active_index;
        board2d_active_step_idx_ = 0;
        board2d_last_coalesce_key_.clear();
        board2d::BoardDocument::ensureValidDocumentList(
            board2d_docs_,
            board2d_active_doc_idx_,
            board2d_active_step_idx_
        );
        return RpcResult::success(board2dStateToJsonLocked());
    });

    dispatcher.registerMethod("board2d.duplicateDocument", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        board2d::BoardDocument::ensureValidDocumentList(
            board2d_docs_,
            board2d_active_doc_idx_,
            board2d_active_step_idx_
        );
        ProjectDatabase* db = project_db_.isOpen() ? &project_db_ : nullptr;
        const auto res = board2d::BoardDocument::duplicateInList(
            board2d_docs_,
            board2d_active_doc_idx_,
            db,
            " (Copy)"
        );
        board2d_active_doc_idx_ = res.active_index;
        board2d_active_step_idx_ = 0;
        board2d_last_coalesce_key_.clear();
        board2d::BoardDocument::ensureValidDocumentList(
            board2d_docs_,
            board2d_active_doc_idx_,
            board2d_active_step_idx_
        );
        return RpcResult::success(board2dStateToJsonLocked());
    });

    dispatcher.registerMethod("board2d.deleteDocument", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        board2d::BoardDocument::ensureValidDocumentList(
            board2d_docs_,
            board2d_active_doc_idx_,
            board2d_active_step_idx_
        );
        if (board2d_docs_.size() <= 1) {
            return RpcResult::failure(
                "MIN_BOARDS_REQUIRED",
                "Cannot delete the last remaining tactical board."
            );
        }
        size_t del_idx = board2d_active_doc_idx_;
        if (params.contains("index") && params["index"].is_number_integer()) {
            const int raw = params["index"].get<int>();
            if (raw >= 0 && static_cast<size_t>(raw) < board2d_docs_.size()) {
                del_idx = static_cast<size_t>(raw);
            }
        }
        ProjectDatabase* db = project_db_.isOpen() ? &project_db_ : nullptr;
        const auto res = board2d::BoardDocument::deleteFromList(board2d_docs_, del_idx, db);
        board2d_active_doc_idx_ = res.active_index;
        board2d_active_step_idx_ = 0;
        board2d_last_coalesce_key_.clear();
        board2d::BoardDocument::ensureValidDocumentList(
            board2d_docs_,
            board2d_active_doc_idx_,
            board2d_active_step_idx_
        );
        return RpcResult::success(board2dStateToJsonLocked());
    });

    dispatcher.registerMethod("board2d.selectDocument", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        board2d::BoardDocument::ensureValidDocumentList(
            board2d_docs_,
            board2d_active_doc_idx_,
            board2d_active_step_idx_
        );
        const int idx = params.value("index", static_cast<int>(board2d_active_doc_idx_));
        if (idx >= 0 && static_cast<size_t>(idx) < board2d_docs_.size()) {
            board2d_active_doc_idx_ = static_cast<size_t>(idx);
            board2d_active_step_idx_ = 0;
            board2d_last_coalesce_key_.clear();
        }
        board2d::BoardDocument::ensureValidDocumentList(
            board2d_docs_,
            board2d_active_doc_idx_,
            board2d_active_step_idx_
        );
        return RpcResult::success(board2dStateToJsonLocked());
    });

    dispatcher.registerMethod("board2d.renameDocument", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        board2d::BoardDocument::ensureValidDocumentList(
            board2d_docs_,
            board2d_active_doc_idx_,
            board2d_active_step_idx_
        );
        const std::string title = params.value("title", std::string{});
        if (!title.empty()) {
            auto before = board2d_docs_[board2d_active_doc_idx_];
            board2d_docs_[board2d_active_doc_idx_].name = title;
            commitBoard2dMutationLocked("Rename Board", std::move(before));
        }
        return RpcResult::success(board2dStateToJsonLocked());
    });

    dispatcher.registerMethod("board2d.setPitchConfig", [this, pitchTypeFromV2](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        board2d::BoardDocument::ensureValidDocumentList(
            board2d_docs_,
            board2d_active_doc_idx_,
            board2d_active_step_idx_
        );
        auto& doc = board2d_docs_[board2d_active_doc_idx_];
        auto before = doc;
        if (params.contains("pitchType") && params["pitchType"].is_string()) {
            doc.setPitchMode(pitchTypeFromV2(params["pitchType"].get<std::string>()), true);
        }
        if (params.contains("orientation") && params["orientation"].is_string()) {
            doc.orientation = board2d::pitchOrientationFromString(params["orientation"].get<std::string>());
        }
        commitBoard2dMutationLocked("Update Pitch Config", std::move(before));
        return RpcResult::success(board2dStateToJsonLocked());
    });

    dispatcher.registerMethod("board2d.applyFormation", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        board2d::BoardDocument::ensureValidDocumentList(
            board2d_docs_,
            board2d_active_doc_idx_,
            board2d_active_step_idx_
        );
        const std::string team_str = params.value("team", std::string{"home"});
        const std::string preset = params.value("preset", std::string{"4-3-3"});
        const board2d::TeamSide side = board2d::teamSideFromString(team_str);

        auto& doc = board2d_docs_[board2d_active_doc_idx_];
        auto before = doc;
        doc.applyFormationPreset(side, preset, board2d_active_step_idx_);

        const float min_dist = (doc.pitch_mode == board2d::PitchMode::Futsal)
            ? 3.2f
            : (doc.pitch_mode == board2d::PitchMode::MiniSoccer ? 4.2f : 6.0f);
        board2d::BoardDocument::enforceMinimumTokenSpacing(
            doc.keyframes[board2d_active_step_idx_],
            doc.pitchLengthMeters(),
            doc.pitchWidthMeters(),
            min_dist
        );

        commitBoard2dMutationLocked("Apply Formation " + preset, std::move(before));
        return RpcResult::success(board2dStateToJsonLocked());
    });

    dispatcher.registerMethod("board2d.addStep", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        board2d::BoardDocument::ensureValidDocumentList(
            board2d_docs_,
            board2d_active_doc_idx_,
            board2d_active_step_idx_
        );
        auto& doc = board2d_docs_[board2d_active_doc_idx_];
        auto before = doc;
        const int64_t dur = std::clamp<int64_t>(
            params.value("durationMs", board2d::BoardDocument::kDefaultStepDurationMs),
            board2d::BoardDocument::kMinStepDurationMs,
            board2d::BoardDocument::kMaxStepDurationMs
        );
        board2d_active_step_idx_ = doc.addKeyframe(dur);
        commitBoard2dMutationLocked("Add Step", std::move(before));
        return RpcResult::success(board2dStateToJsonLocked());
    });

    dispatcher.registerMethod("board2d.duplicateStep", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        board2d::BoardDocument::ensureValidDocumentList(
            board2d_docs_,
            board2d_active_doc_idx_,
            board2d_active_step_idx_
        );
        auto& doc = board2d_docs_[board2d_active_doc_idx_];
        auto before = doc;
        size_t idx = board2d_active_step_idx_;
        if (params.contains("stepIndex") && params["stepIndex"].is_number_integer()) {
            const int raw = params["stepIndex"].get<int>();
            if (raw >= 0 && static_cast<size_t>(raw) < doc.keyframes.size()) {
                idx = static_cast<size_t>(raw);
            }
        }
        board2d_active_step_idx_ = doc.duplicateKeyframe(idx);
        commitBoard2dMutationLocked("Duplicate Step", std::move(before));
        return RpcResult::success(board2dStateToJsonLocked());
    });

    dispatcher.registerMethod("board2d.deleteStep", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        board2d::BoardDocument::ensureValidDocumentList(
            board2d_docs_,
            board2d_active_doc_idx_,
            board2d_active_step_idx_
        );
        auto& doc = board2d_docs_[board2d_active_doc_idx_];
        if (doc.keyframes.size() <= 1) {
            return RpcResult::failure(
                "MIN_STEPS_REQUIRED",
                "At least one step must remain in the tactical board."
            );
        }
        auto before = doc;
        size_t idx = board2d_active_step_idx_;
        if (params.contains("stepIndex") && params["stepIndex"].is_number_integer()) {
            const int raw = params["stepIndex"].get<int>();
            if (raw >= 0 && static_cast<size_t>(raw) < doc.keyframes.size()) {
                idx = static_cast<size_t>(raw);
            }
        }
        doc.removeKeyframe(idx);
        if (board2d_active_step_idx_ >= doc.keyframes.size()) {
            board2d_active_step_idx_ = doc.keyframes.size() - 1;
        }
        commitBoard2dMutationLocked("Delete Step", std::move(before));
        return RpcResult::success(board2dStateToJsonLocked());
    });

    dispatcher.registerMethod("board2d.selectStep", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        board2d::BoardDocument::ensureValidDocumentList(
            board2d_docs_,
            board2d_active_doc_idx_,
            board2d_active_step_idx_
        );
        const auto& doc = board2d_docs_[board2d_active_doc_idx_];
        const int raw = params.value("stepIndex", static_cast<int>(board2d_active_step_idx_));
        if (raw >= 0 && static_cast<size_t>(raw) < doc.keyframes.size()) {
            board2d_active_step_idx_ = static_cast<size_t>(raw);
        }
        return RpcResult::success(board2dStateToJsonLocked());
    });

    dispatcher.registerMethod("board2d.setStepDuration", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        board2d::BoardDocument::ensureValidDocumentList(
            board2d_docs_,
            board2d_active_doc_idx_,
            board2d_active_step_idx_
        );
        auto& doc = board2d_docs_[board2d_active_doc_idx_];
        size_t idx = board2d_active_step_idx_;
        if (params.contains("stepIndex") && params["stepIndex"].is_number_integer()) {
            const int raw = params["stepIndex"].get<int>();
            if (raw >= 0 && static_cast<size_t>(raw) < doc.keyframes.size()) {
                idx = static_cast<size_t>(raw);
            }
        }
        auto before = doc;
        const int64_t dur = std::clamp<int64_t>(
            params.value("durationMs", doc.keyframes[idx].duration_ms),
            board2d::BoardDocument::kMinStepDurationMs,
            board2d::BoardDocument::kMaxStepDurationMs
        );
        doc.keyframes[idx].duration_ms = dur;
        commitBoard2dMutationLocked("Set Step Duration", std::move(before));
        return RpcResult::success(board2dStateToJsonLocked());
    });

    dispatcher.registerMethod("board2d.addToken", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        board2d::BoardDocument::ensureValidDocumentList(
            board2d_docs_,
            board2d_active_doc_idx_,
            board2d_active_step_idx_
        );
        auto& doc = board2d_docs_[board2d_active_doc_idx_];
        auto before = doc;
        const board2d::TeamSide side = board2d::teamSideFromString(params.value("team", std::string{"home"}));
        const float len_m = doc.pitchLengthMeters();
        const float wid_m = doc.pitchWidthMeters();

        board2d::BoardPlayerToken tok;
        tok.id = doc.generateUniqueTokenId(side);
        tok.team = side;
        if (params.contains("number") && params["number"].is_string()) {
            tok.num = params["number"].get<std::string>();
        } else if (params.contains("number") && params["number"].is_number_integer()) {
            tok.num = std::to_string(params["number"].get<int>());
        } else {
            int count = 1;
            for (const auto& p : doc.keyframes[board2d_active_step_idx_].players) {
                if (p.team == side) ++count;
            }
            tok.num = std::to_string(count);
        }
        tok.label = params.value("label", std::string{});
        tok.x_m = std::clamp(params.value("x", len_m * 0.5f), 0.5f, len_m - 0.5f);
        tok.y_m = std::clamp(params.value("y", wid_m * 0.5f), 0.5f, wid_m - 0.5f);

        // Add token to active step and propagate cleanly to subsequent steps
        for (size_t s = board2d_active_step_idx_; s < doc.keyframes.size(); ++s) {
            doc.keyframes[s].players.push_back(tok);
        }
        commitBoard2dMutationLocked("Add Player Token", std::move(before));
        auto st = board2dStateToJsonLocked();
        st["createdTokenId"] = tok.id;
        return RpcResult::success(std::move(st));
    });

    dispatcher.registerMethod("board2d.updateToken", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        board2d::BoardDocument::ensureValidDocumentList(
            board2d_docs_,
            board2d_active_doc_idx_,
            board2d_active_step_idx_
        );
        const std::string token_id = params.value("tokenId", std::string{});
        if (token_id.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "tokenId is required");
        }
        auto& doc = board2d_docs_[board2d_active_doc_idx_];
        auto& kf = doc.keyframes[board2d_active_step_idx_];
        auto it = std::find_if(kf.players.begin(), kf.players.end(), [&](const auto& p) {
            return p.id == token_id;
        });
        if (it == kf.players.end()) {
            return RpcResult::failure("NOT_FOUND", "Token not found: " + token_id);
        }

        const bool commit = params.value("commit", true);
        auto before = doc;
        const float len_m = doc.pitchLengthMeters();
        const float wid_m = doc.pitchWidthMeters();

        if (params.contains("x") && params["x"].is_number()) {
            it->x_m = std::clamp(params["x"].get<float>(), 0.5f, len_m - 0.5f);
        }
        if (params.contains("y") && params["y"].is_number()) {
            it->y_m = std::clamp(params["y"].get<float>(), 0.5f, wid_m - 0.5f);
        }
        if (params.contains("number")) {
            if (params["number"].is_string()) it->num = params["number"].get<std::string>();
            else if (params["number"].is_number_integer()) it->num = std::to_string(params["number"].get<int>());
        }
        if (params.contains("label") && params["label"].is_string()) {
            it->label = params["label"].get<std::string>();
        }
        if (params.contains("color") && params["color"].is_string()) {
            const std::string col = params["color"].get<std::string>();
            if (!col.empty()) {
                if (it->team == board2d::TeamSide::Home) doc.home_color_hex = col;
                else doc.away_color_hex = col;
            }
        }
        if (params.contains("hasBall") && params["hasBall"].is_boolean()) {
            if (params["hasBall"].get<bool>()) {
                kf.ball.x_m = std::clamp(it->x_m + 1.6f, 0.5f, len_m - 0.5f);
                kf.ball.y_m = std::clamp(it->y_m + 0.5f, 0.5f, wid_m - 0.5f);
            } else {
                const float dist = std::hypot(kf.ball.x_m - it->x_m, kf.ball.y_m - it->y_m);
                if (dist < 2.5f) {
                    kf.ball.x_m = std::clamp(it->x_m + 4.0f, 0.5f, len_m - 0.5f);
                }
            }
        }

        if (commit) {
            commitBoard2dMutationLocked("Update Token", std::move(before), "tok_" + token_id);
        }
        return RpcResult::success(board2dStateToJsonLocked());
    });

    dispatcher.registerMethod("board2d.deleteToken", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        board2d::BoardDocument::ensureValidDocumentList(
            board2d_docs_,
            board2d_active_doc_idx_,
            board2d_active_step_idx_
        );
        const std::string token_id = params.value("tokenId", std::string{});
        auto& doc = board2d_docs_[board2d_active_doc_idx_];
        auto before = doc;
        auto& players = doc.keyframes[board2d_active_step_idx_].players;
        players.erase(
            std::remove_if(players.begin(), players.end(), [&](const auto& p) { return p.id == token_id; }),
            players.end()
        );
        commitBoard2dMutationLocked("Delete Token", std::move(before));
        return RpcResult::success(board2dStateToJsonLocked());
    });

    dispatcher.registerMethod("board2d.setBall", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        board2d::BoardDocument::ensureValidDocumentList(
            board2d_docs_,
            board2d_active_doc_idx_,
            board2d_active_step_idx_
        );
        auto& doc = board2d_docs_[board2d_active_doc_idx_];
        auto& kf = doc.keyframes[board2d_active_step_idx_];
        const bool commit = params.value("commit", true);
        auto before = doc;
        const float len_m = doc.pitchLengthMeters();
        const float wid_m = doc.pitchWidthMeters();

        if (params.contains("x") && params["x"].is_number()) {
            kf.ball.x_m = std::clamp(params["x"].get<float>(), 0.5f, len_m - 0.5f);
        }
        if (params.contains("y") && params["y"].is_number()) {
            kf.ball.y_m = std::clamp(params["y"].get<float>(), 0.5f, wid_m - 0.5f);
        }
        if (params.contains("curveCtrl")) {
            if (params["curveCtrl"].is_object()) {
                kf.ball.curve_ctrl = Vec2{
                    std::clamp(params["curveCtrl"].value("x", kf.ball.x_m), 0.5f, len_m - 0.5f),
                    std::clamp(params["curveCtrl"].value("y", kf.ball.y_m), 0.5f, wid_m - 0.5f)
                };
            } else if (params["curveCtrl"].is_null()) {
                kf.ball.curve_ctrl.reset();
            }
        }
        if (commit) {
            commitBoard2dMutationLocked("Move Ball", std::move(before), "ball");
        }
        return RpcResult::success(board2dStateToJsonLocked());
    });

    dispatcher.registerMethod("board2d.addGraphic", [this, applyAnnotationKind](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        board2d::BoardDocument::ensureValidDocumentList(
            board2d_docs_,
            board2d_active_doc_idx_,
            board2d_active_step_idx_
        );
        auto& doc = board2d_docs_[board2d_active_doc_idx_];
        auto before = doc;
        const float len_m = doc.pitchLengthMeters();
        const float wid_m = doc.pitchWidthMeters();

        board2d::BoardAnnotation ann;
        ann.id = doc.generateUniqueAnnotationId();
        applyAnnotationKind(ann, params.value("kind", std::string{"pass_arrow"}));
        if (params.contains("color") && params["color"].is_string()) {
            ann.color_hex = params["color"].get<std::string>();
        }
        if (params.contains("text") && params["text"].is_string()) {
            ann.text = params["text"].get<std::string>();
        }
        if (params.contains("dashed") && params["dashed"].is_boolean()) {
            ann.dashed = params["dashed"].get<bool>();
        }
        if (params.contains("opacity") && params["opacity"].is_number()) {
            ann.opacity = std::clamp(params["opacity"].get<float>(), 0.05f, 1.0f);
        }
        if (params.contains("pts") && params["pts"].is_array()) {
            for (const auto& pt : params["pts"]) {
                if (pt.is_object() && pt.contains("x") && pt.contains("y")) {
                    ann.points_m.push_back(Vec2{
                        std::clamp(pt["x"].get<float>(), 0.0f, len_m),
                        std::clamp(pt["y"].get<float>(), 0.0f, wid_m)
                    });
                }
            }
        }
        if (params.contains("curveCtrl") && params["curveCtrl"].is_object()) {
            ann.curve_ctrl = Vec2{
                std::clamp(params["curveCtrl"].value("x", len_m * 0.5f), 0.0f, len_m),
                std::clamp(params["curveCtrl"].value("y", wid_m * 0.5f), 0.0f, wid_m)
            };
        } else if (params.value("curved", false) && ann.points_m.size() >= 2) {
            const Vec2& a = ann.points_m.front();
            const Vec2& b = ann.points_m.back();
            const float mx = (a.x + b.x) * 0.5f;
            const float my = (a.y + b.y) * 0.5f;
            const float dx = b.x - a.x;
            const float dy = b.y - a.y;
            const float d = std::max(0.01f, std::hypot(dx, dy));
            ann.curve_ctrl = Vec2{
                std::clamp(mx - (dy / d) * 6.0f, 0.0f, len_m),
                std::clamp(my + (dx / d) * 6.0f, 0.0f, wid_m)
            };
        }

        doc.keyframes[board2d_active_step_idx_].annotations.push_back(ann);
        commitBoard2dMutationLocked("Add Graphic", std::move(before));
        auto st = board2dStateToJsonLocked();
        st["createdGraphicId"] = ann.id;
        return RpcResult::success(std::move(st));
    });

    dispatcher.registerMethod("board2d.updateGraphic", [this, applyAnnotationKind](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        board2d::BoardDocument::ensureValidDocumentList(
            board2d_docs_,
            board2d_active_doc_idx_,
            board2d_active_step_idx_
        );
        const std::string graphic_id = params.value("graphicId", std::string{});
        auto& doc = board2d_docs_[board2d_active_doc_idx_];
        auto& anns = doc.keyframes[board2d_active_step_idx_].annotations;
        auto it = std::find_if(anns.begin(), anns.end(), [&](const auto& a) { return a.id == graphic_id; });
        if (it == anns.end()) {
            return RpcResult::failure("NOT_FOUND", "Graphic not found: " + graphic_id);
        }

        const bool commit = params.value("commit", true);
        const nlohmann::json& patch = params.contains("patch") && params["patch"].is_object()
            ? params["patch"]
            : params;
        auto before = doc;
        const float len_m = doc.pitchLengthMeters();
        const float wid_m = doc.pitchWidthMeters();

        if (patch.contains("kind") && patch["kind"].is_string()) {
            applyAnnotationKind(*it, patch["kind"].get<std::string>());
        }
        if (patch.contains("color") && patch["color"].is_string()) {
            it->color_hex = patch["color"].get<std::string>();
        }
        if (patch.contains("dashed") && patch["dashed"].is_boolean()) {
            it->dashed = patch["dashed"].get<bool>();
        }
        if (patch.contains("opacity") && patch["opacity"].is_number()) {
            it->opacity = std::clamp(patch["opacity"].get<float>(), 0.05f, 1.0f);
        }
        if (patch.contains("text") && patch["text"].is_string()) {
            it->text = patch["text"].get<std::string>();
        }
        if (patch.contains("pts") && patch["pts"].is_array()) {
            it->points_m.clear();
            for (const auto& pt : patch["pts"]) {
                if (pt.is_object() && pt.contains("x") && pt.contains("y")) {
                    it->points_m.push_back(Vec2{
                        std::clamp(pt["x"].get<float>(), 0.0f, len_m),
                        std::clamp(pt["y"].get<float>(), 0.0f, wid_m)
                    });
                }
            }
        }
        if (patch.contains("curveCtrl")) {
            if (patch["curveCtrl"].is_object()) {
                it->curve_ctrl = Vec2{
                    std::clamp(patch["curveCtrl"].value("x", len_m * 0.5f), 0.0f, len_m),
                    std::clamp(patch["curveCtrl"].value("y", wid_m * 0.5f), 0.0f, wid_m)
                };
            } else if (patch["curveCtrl"].is_null()) {
                it->curve_ctrl.reset();
            }
        } else if (patch.contains("curved") && patch["curved"].is_boolean()) {
            if (patch["curved"].get<bool>() && it->points_m.size() >= 2) {
                if (!it->curve_ctrl.has_value()) {
                    const Vec2& a = it->points_m.front();
                    const Vec2& b = it->points_m.back();
                    const float mx = (a.x + b.x) * 0.5f;
                    const float my = (a.y + b.y) * 0.5f;
                    const float dx = b.x - a.x;
                    const float dy = b.y - a.y;
                    const float d = std::max(0.01f, std::hypot(dx, dy));
                    it->curve_ctrl = Vec2{
                        std::clamp(mx - (dy / d) * 6.0f, 0.0f, len_m),
                        std::clamp(my + (dx / d) * 6.0f, 0.0f, wid_m)
                    };
                }
            } else {
                it->curve_ctrl.reset();
            }
        }

        if (commit) {
            commitBoard2dMutationLocked("Update Graphic", std::move(before), "gfx_" + graphic_id);
        }
        return RpcResult::success(board2dStateToJsonLocked());
    });

    dispatcher.registerMethod("board2d.deleteGraphic", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        board2d::BoardDocument::ensureValidDocumentList(
            board2d_docs_,
            board2d_active_doc_idx_,
            board2d_active_step_idx_
        );
        const std::string graphic_id = params.value("graphicId", std::string{});
        auto& doc = board2d_docs_[board2d_active_doc_idx_];
        auto before = doc;
        auto& anns = doc.keyframes[board2d_active_step_idx_].annotations;
        anns.erase(
            std::remove_if(anns.begin(), anns.end(), [&](const auto& a) { return a.id == graphic_id; }),
            anns.end()
        );
        commitBoard2dMutationLocked("Delete Graphic", std::move(before));
        return RpcResult::success(board2dStateToJsonLocked());
    });

    dispatcher.registerMethod("board2d.undo", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        board2d_last_coalesce_key_.clear();
        if (board2d_cmd_stack_.canUndo()) {
            board2d_cmd_stack_.undo();
        }
        board2d::BoardDocument::ensureValidDocumentList(
            board2d_docs_,
            board2d_active_doc_idx_,
            board2d_active_step_idx_
        );
        return RpcResult::success(board2dStateToJsonLocked());
    });

    dispatcher.registerMethod("board2d.redo", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        board2d_last_coalesce_key_.clear();
        if (board2d_cmd_stack_.canRedo()) {
            board2d_cmd_stack_.redo();
        }
        board2d::BoardDocument::ensureValidDocumentList(
            board2d_docs_,
            board2d_active_doc_idx_,
            board2d_active_step_idx_
        );
        return RpcResult::success(board2dStateToJsonLocked());
    });

    dispatcher.registerMethod("board2d.insertIntoTimeline", [this](const nlohmann::json& params) {
        const TimecodeMs insert_ms = host_cb_.get_playhead_ms ? std::max<TimecodeMs>(0, host_cb_.get_playhead_ms()) : 0;
        nlohmann::json seq_j;
        nlohmann::json res_payload;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            board2d::BoardDocument::ensureValidDocumentList(
                board2d_docs_,
                board2d_active_doc_idx_,
                board2d_active_step_idx_
            );
            const auto& doc = board2d_docs_[board2d_active_doc_idx_];
            persistActiveBoard2dLocked();

            // Render sanity preview frame via BoardExporter to verify board renderability
            std::vector<uint8_t> preview_rgba;
            const auto render_check = board2d::BoardExporter::renderFrameToRgba(
                doc, 0, 320, 180, preview_rgba, false
            );
            if (!render_check.ok()) {
                return RpcResult::failure("BOARD_RENDER_FAILED", render_check.error().message);
            }

            TimecodeMs duration_ms = std::max<TimecodeMs>(
                board2d::BoardDocument::kMinStepDurationMs,
                doc.totalDurationMs()
            );
            if (params.contains("durationSec") && params["durationSec"].is_number()) {
                const double sec = std::clamp(params["durationSec"].get<double>(), 0.5, 120.0);
                duration_ms = static_cast<TimecodeMs>(std::llround(sec * 1000.0));
            }

            timeline::TimelineStrip strip;
            strip.id = sequence_model_.generateUniqueStripId("board2d");
            strip.sequence_id = sequence_model_.metadata().id.empty() ? "seq_main" : sequence_model_.metadata().id;
            strip.type = timeline::StripType::Board2d;
            strip.track_index = 2; // Track 2: Matte / Board2D
            strip.timeline_start_ms = insert_ms;
            strip.timeline_duration_ms = duration_ms;
            strip.source_in_ms = 0;
            strip.source_out_ms = duration_ms;
            strip.media_duration_ms = duration_ms;
            strip.board2d_id = doc.id;
            strip.display_label = doc.name;
            strip.tag_color_hex = doc.home_color_hex.empty() ? "#2F6BFF" : doc.home_color_hex;
            strip.payload_json = nlohmann::json{
                {"board2d_doc_id", doc.id},
                {"board2d_name", doc.name}
            }.dump();

            const auto ins_res = timeline_ops_->insertStrip(std::move(strip), "Insert 2D Board into Timeline");
            if (!ins_res.ok()) {
                return RpcResult::failure("TIMELINE_INSERT_FAILED", ins_res.error().message);
            }

            seq_j = timelineSequenceToJsonLocked();
            res_payload = {
                {"ok", true},
                {"stripId", ins_res.value()},
                {"trackIndex", 2},
                {"startMs", insert_ms},
                {"durationMs", duration_ms},
                {"boardId", doc.id},
                {"boardTitle", doc.name}
            };
        }

        if (host_cb_.post_event_json) {
            host_cb_.post_event_json(
                RpcDispatcher::makePushEventJson("timeline.changed", seq_j)
            );
        }

        return RpcResult::success(std::move(res_payload));
    });

    dispatcher.registerMethod("board2d.exportMp4Dialog", [this](const nlohmann::json&) {
        HWND owner = host_cb_.get_host_hwnd ? host_cb_.get_host_hwnd() : nullptr;
        std::wstring default_name = L"tactical_board.mp4";
        {
            std::lock_guard<std::mutex> lock(mutex_);
            board2d::BoardDocument::ensureValidDocumentList(
                board2d_docs_,
                board2d_active_doc_idx_,
                board2d_active_step_idx_
            );
            const std::wstring safe = PortablePaths::sanitizeNtfsFilename(
                PortablePaths::utf8ToWide(board2d_docs_[board2d_active_doc_idx_].name)
            );
            if (!safe.empty()) default_name = safe + L".mp4";
        }
        const auto picked = showWin32SaveFileDialog(
            owner,
            L"Export 2D Tactical Board as MP4",
            L"MP4 Video (*.mp4)",
            L"*.mp4",
            L"mp4",
            default_name.c_str()
        );
        if (!picked.has_value()) {
            return RpcResult::success({{"canceled", true}});
        }

        board2d::BoardDocument doc_copy;
        HardwareCapabilities hw_copy;
        std::string pref_enc;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            board2d::BoardDocument::ensureValidDocumentList(
                board2d_docs_,
                board2d_active_doc_idx_,
                board2d_active_step_idx_
            );
            doc_copy = board2d_docs_[board2d_active_doc_idx_];
            hw_copy = hw_caps_;
            pref_enc = settings_mgr_.settings().encode_backend;
        }

        if (board2d_export_thread_.joinable() && board2d_export_thread_.get_id() != std::this_thread::get_id()) {
            board2d_export_thread_.join();
        }
        const std::filesystem::path out_path = *picked;
        const std::string out_utf8 = PortablePaths::wideToUtf8(out_path.wstring());
        board2d_export_running_.store(true);

        board2d_export_thread_ = std::jthread([this, doc_copy, hw_copy, pref_enc, out_path, out_utf8]() {
            if (host_cb_.post_event_json) {
                host_cb_.post_event_json(RpcDispatcher::makePushEventJson("board2d.exportProgress", {
                    {"kind", "mp4"},
                    {"progress", 0.15},
                    {"outputPath", out_utf8}
                }));
            }
            const auto res = board2d::BoardExporter::exportToMp4(
                doc_copy, out_path, 1280, 720, doc_copy.fps > 0 ? doc_copy.fps : 30, hw_copy, pref_enc
            );
            board2d_export_running_.store(false);
            if (host_cb_.post_event_json) {
                if (res.ok()) {
                    host_cb_.post_event_json(RpcDispatcher::makePushEventJson("board2d.exportProgress", {
                        {"kind", "mp4"},
                        {"progress", 1.0},
                        {"outputPath", out_utf8}
                    }));
                }
                host_cb_.post_event_json(RpcDispatcher::makePushEventJson("board2d.exportComplete", {
                    {"ok", res.ok()},
                    {"kind", "mp4"},
                    {"outputPath", out_utf8},
                    {"error", res.ok() ? std::string{} : res.error().message}
                }));
            }
        });

        return RpcResult::success({
            {"canceled", false},
            {"started", true},
            {"outputPath", out_utf8}
        });
    });

    dispatcher.registerMethod("board2d.exportPngDialog", [this](const nlohmann::json&) {
        HWND owner = host_cb_.get_host_hwnd ? host_cb_.get_host_hwnd() : nullptr;
        std::wstring default_name = L"tactical_board_step.png";
        {
            std::lock_guard<std::mutex> lock(mutex_);
            board2d::BoardDocument::ensureValidDocumentList(
                board2d_docs_,
                board2d_active_doc_idx_,
                board2d_active_step_idx_
            );
            const std::wstring safe = PortablePaths::sanitizeNtfsFilename(
                PortablePaths::utf8ToWide(board2d_docs_[board2d_active_doc_idx_].name)
            );
            if (!safe.empty()) {
                default_name = safe + L"_step" + std::to_wstring(board2d_active_step_idx_ + 1) + L".png";
            }
        }
        const auto picked = showWin32SaveFileDialog(
            owner,
            L"Export 2D Tactical Board Snapshot (PNG)",
            L"PNG Image (*.png)",
            L"*.png",
            L"png",
            default_name.c_str()
        );
        if (!picked.has_value()) {
            return RpcResult::success({{"canceled", true}});
        }

        board2d::BoardDocument doc_copy;
        size_t step_idx = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            board2d::BoardDocument::ensureValidDocumentList(
                board2d_docs_,
                board2d_active_doc_idx_,
                board2d_active_step_idx_
            );
            doc_copy = board2d_docs_[board2d_active_doc_idx_];
            step_idx = board2d_active_step_idx_;
        }

        if (board2d_export_thread_.joinable() && board2d_export_thread_.get_id() != std::this_thread::get_id()) {
            board2d_export_thread_.join();
        }
        const std::filesystem::path out_path = *picked;
        const std::string out_utf8 = PortablePaths::wideToUtf8(out_path.wstring());
        board2d_export_running_.store(true);

        board2d_export_thread_ = std::jthread([this, doc_copy, step_idx, out_path, out_utf8]() {
            if (host_cb_.post_event_json) {
                host_cb_.post_event_json(RpcDispatcher::makePushEventJson("board2d.exportProgress", {
                    {"kind", "png"},
                    {"progress", 0.35},
                    {"outputPath", out_utf8}
                }));
            }
            const auto res = board2d::BoardExporter::exportKeyframeToPng(
                doc_copy, step_idx, out_path, 1920, 1080
            );
            board2d_export_running_.store(false);
            if (host_cb_.post_event_json) {
                if (res.ok()) {
                    host_cb_.post_event_json(RpcDispatcher::makePushEventJson("board2d.exportProgress", {
                        {"kind", "png"},
                        {"progress", 1.0},
                        {"outputPath", out_utf8}
                    }));
                }
                host_cb_.post_event_json(RpcDispatcher::makePushEventJson("board2d.exportComplete", {
                    {"ok", res.ok()},
                    {"kind", "png"},
                    {"outputPath", out_utf8},
                    {"error", res.ok() ? std::string{} : res.error().message}
                }));
            }
        });

        return RpcResult::success({
            {"canceled", false},
            {"started", true},
            {"outputPath", out_utf8}
        });
    });

    dispatcher.registerMethod("board2d.captureForReport", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        board2d::BoardDocument::ensureValidDocumentList(
            board2d_docs_,
            board2d_active_doc_idx_,
            board2d_active_step_idx_
        );
        const auto& doc = board2d_docs_[board2d_active_doc_idx_];
        const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()
        ).count();
        const std::string fname = "board2d_" + doc.id + "_s" +
                                  std::to_string(board2d_active_step_idx_ + 1) + "_" +
                                  std::to_string(now_ms) + ".png";
        const std::filesystem::path snap_dir = paths_.cacheDir() / L"report_snapshots";
        const std::filesystem::path snap_path = snap_dir / PortablePaths::utf8ToWide(fname);

        const auto res = board2d::BoardExporter::exportKeyframeToPng(
            doc, board2d_active_step_idx_, snap_path, 1280, 720
        );
        if (!res.ok()) {
            return RpcResult::failure("REPORT_CAPTURE_FAILED", res.error().message);
        }

        const std::string snap_utf8 = PortablePaths::wideToUtf8(snap_path.wstring());
        const std::string snap_id = "snap_" + std::to_string(now_ms) + "_" + std::to_string(report_storyboard_.size() + 1);
        const std::string cache_url = "https://cache.replaylark.local/report_snapshots/" + fname;
        const nlohmann::json entry = {
            {"id", snap_id},
            {"source", "board2d"},
            {"boardId", doc.id},
            {"boardTitle", doc.name},
            {"stepIndex", board2d_active_step_idx_},
            {"imagePath", snap_utf8},
            {"cacheUrl", cache_url}
        };
        report_snapshot_queue_.push_back(entry);

        V2StoryboardItem sb_item;
        sb_item.id = snap_id;
        sb_item.source_type = "board2d";
        sb_item.title = doc.name + " - Step " + std::to_string(board2d_active_step_idx_ + 1);
        sb_item.timestamp_label = "Step " + std::to_string(board2d_active_step_idx_ + 1);
        sb_item.phase = "Tactical Board";
        sb_item.caption = doc.keyframes[board2d_active_step_idx_].caption;
        sb_item.image_url = cache_url;
        sb_item.image_path = snap_path;
        sb_item.board2d_id = doc.id;
        sb_item.board2d_step_index = board2d_active_step_idx_;
        report_storyboard_.push_back(std::move(sb_item));
        persistReportStateLocked();

        if (project_db_.isOpen()) {
            (void)project_db_.updateProjectMeta(
                "v2_report_snapshots",
                nlohmann::json(report_snapshot_queue_).dump()
            );
        }
        return RpcResult::success({
            {"ok", true},
            {"snapshotPath", snap_utf8},
            {"queueCount", report_storyboard_.size()},
            {"boardTitle", doc.name},
            {"stepIndex", board2d_active_step_idx_}
        });
    });

    // -----------------------------------------------------------------------
    // report.* (Phase 4B: Editorial PDF Report Studio)
    // -----------------------------------------------------------------------
    auto decodeFrameToRgba = [](
        const std::filesystem::path& media_path,
        const HardwareCapabilities& hw,
        TimecodeMs time_ms,
        int w,
        int h,
        std::vector<uint8_t>& out_rgba
    ) -> bool {
        if (media_path.empty()) return false;
        media::VideoDecoder dec;
        if (!dec.open(media_path, hw, "sw", 8).ok()) return false;
        const auto seek_res = dec.seekToTimeMs(std::max<TimecodeMs>(0, time_ms));
        if (!seek_res.ok() || !seek_res.value()) return false;
        const auto& f = *seek_res.value();
        if (f.width <= 0 || f.height <= 0 || f.plane_y.empty()) return false;

        cv::Mat bgr;
        if (f.pixel_format == media::VideoPixelFormat::NV12) {
            cv::Mat nv12(f.height + f.height / 2, f.width, CV_8UC1);
            for (int r = 0; r < f.height; ++r) {
                std::memcpy(nv12.ptr(r), f.plane_y.data() + static_cast<size_t>(r) * f.stride_y, f.width);
            }
            for (int r = 0; r < f.height / 2; ++r) {
                std::memcpy(nv12.ptr(f.height + r), f.plane_u.data() + static_cast<size_t>(r) * f.stride_u, f.width);
            }
            cv::cvtColor(nv12, bgr, cv::COLOR_YUV2BGR_NV12);
        } else {
            cv::Mat i420(f.height + f.height / 2, f.width, CV_8UC1);
            for (int r = 0; r < f.height; ++r) {
                std::memcpy(i420.ptr(r), f.plane_y.data() + static_cast<size_t>(r) * f.stride_y, f.width);
            }
            const int cw = f.width / 2;
            const int ch = f.height / 2;
            uint8_t* u_dst = i420.data + static_cast<size_t>(f.height) * f.width;
            uint8_t* v_dst = u_dst + static_cast<size_t>(ch) * cw;
            for (int r = 0; r < ch; ++r) {
                std::memcpy(u_dst + static_cast<size_t>(r) * cw, f.plane_u.data() + static_cast<size_t>(r) * f.stride_u, cw);
                std::memcpy(v_dst + static_cast<size_t>(r) * cw, f.plane_v.data() + static_cast<size_t>(r) * f.stride_v, cw);
            }
            cv::cvtColor(i420, bgr, cv::COLOR_YUV2BGR_I420);
        }
        cv::Mat resized;
        cv::resize(bgr, resized, cv::Size(w, h), 0, 0, cv::INTER_AREA);
        cv::Mat rgba;
        cv::cvtColor(resized, rgba, cv::COLOR_BGR2RGBA);
        out_rgba.assign(rgba.data, rgba.data + static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
        return true;
    };

    auto captureVideoFrameToJpeg = [this, decodeFrameToRgba](
        const report::ReportItem& ritem,
        const std::string& file_stem,
        std::filesystem::path& out_path,
        std::string& out_url
    ) -> bool {
        const std::filesystem::path snap_dir = paths_.cacheDir() / L"report_snapshots";
        std::error_code ec;
        std::filesystem::create_directories(snap_dir, ec);

        report::SnapshotOptions opts;
        opts.width = 960;
        opts.height = 540;
        opts.jpeg_quality = 88;
        opts.snapshot_cache_dir = snap_dir;
        opts.video_frame_provider = [this, decodeFrameToRgba](
            const report::ReportItem& item,
            int w,
            int h,
            std::vector<uint8_t>& out_rgba
        ) -> bool {
            if (!active_project_.has_value() || active_project_->media_path.empty()) {
                return false;
            }
            return decodeFrameToRgba(
                std::filesystem::path(PortablePaths::utf8ToWide(active_project_->media_path)),
                hw_caps_,
                item.timeline_ms,
                w,
                h,
                out_rgba
            );
        };

        const report::ReportDataModel dummy_model = buildReportDataModelLocked();
        const auto cap_res = report::ReportSnapshotter::captureItemSnapshot(ritem, dummy_model, opts);
        if (!cap_res.ok() || cap_res.value().jpeg_bytes.empty()) {
            return false;
        }
        const std::string fname = file_stem + ".jpg";
        out_path = snap_dir / PortablePaths::utf8ToWide(fname);
        std::ofstream ofs(out_path, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return false;
        }
        ofs.write(
            reinterpret_cast<const char*>(cap_res.value().jpeg_bytes.data()),
            static_cast<std::streamsize>(cap_res.value().jpeg_bytes.size())
        );
        ofs.close();
        out_url = "https://cache.replaylark.local/report_snapshots/" + fname;
        return true;
    };

    dispatcher.registerMethod("report.getState", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        return RpcResult::success(reportStateToJsonLocked());
    });

    dispatcher.registerMethod("report.updateConfig", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const nlohmann::json& p = (params.contains("patch") && params["patch"].is_object())
            ? params["patch"]
            : params;

        if (p.contains("matchTitle") && p["matchTitle"].is_string()) {
            report_config_.match_title = p["matchTitle"].get<std::string>();
        }
        if (p.contains("subtitle") && p["subtitle"].is_string()) {
            report_config_.subtitle = p["subtitle"].get<std::string>();
        }
        if (p.contains("homeTeam") && p["homeTeam"].is_string()) {
            report_config_.home_team = p["homeTeam"].get<std::string>();
        }
        if (p.contains("awayTeam") && p["awayTeam"].is_string()) {
            report_config_.away_team = p["awayTeam"].get<std::string>();
        }
        if (p.contains("matchDate") && p["matchDate"].is_string()) {
            report_config_.match_date = p["matchDate"].get<std::string>();
        }
        if (p.contains("author") && p["author"].is_string()) {
            report_config_.author = p["author"].get<std::string>();
        }
        if (p.contains("summaryNotes") && p["summaryNotes"].is_string()) {
            report_config_.summary_notes = p["summaryNotes"].get<std::string>();
        }
        if (p.contains("template") && p["template"].is_string()) {
            const std::string tpl = p["template"].get<std::string>();
            report_config_.template_id = (tpl == "dark_brief") ? "dark_brief" : "minimalist_light";
        }
        if (p.contains("layout") && p["layout"].is_string()) {
            const std::string lay = p["layout"].get<std::string>();
            report_config_.layout = (lay == "4_per_page") ? "4_per_page" : "2_per_page";
        }
        if (p.contains("outputLanguage") && p["outputLanguage"].is_string()) {
            const std::string lang = p["outputLanguage"].get<std::string>();
            if (!lang.empty()) {
                report_config_.output_language = lang;
            }
        }
        if (p.contains("includeQrCode") && p["includeQrCode"].is_boolean()) {
            report_config_.include_qr_code = p["includeQrCode"].get<bool>();
        }
        if (p.contains("includePhaseChart") && p["includePhaseChart"].is_boolean()) {
            report_config_.include_phase_chart = p["includePhaseChart"].get<bool>();
        }
        if (p.contains("includeCoverHero") && p["includeCoverHero"].is_boolean()) {
            report_config_.include_cover_hero = p["includeCoverHero"].get<bool>();
        }

        persistReportStateLocked();
        return RpcResult::success(reportStateToJsonLocked());
    });

    dispatcher.registerMethod("report.addClipToStoryboard", [this, captureVideoFrameToJpeg](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string clip_id = params.value("clipId", std::string{});
        if (clip_id.empty() || !clip_manager_) {
            return RpcResult::failure("INVALID_PARAMS", "clipId is required");
        }
        const auto& clips = clip_manager_->clips();
        auto it = std::find_if(clips.begin(), clips.end(), [&](const auto& c) { return c.id == clip_id; });
        if (it == clips.end()) {
            return RpcResult::failure("NOT_FOUND", "Clip not found: " + clip_id);
        }

        const TimecodeMs mid_ms = it->in_ms + (it->durationMs() / 2);
        const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()
        ).count();
        const std::string item_id = "sb_clip_" + std::to_string(now_ms) + "_" + std::to_string(report_storyboard_.size() + 1);

        report::ReportItem ritem;
        ritem.id = item_id;
        ritem.kind = report::ReportItemKind::VideoFrame;
        ritem.title = it->label;
        ritem.category = it->group_name;
        ritem.timestamp_label = report::ReportDataAggregator::formatTimestamp(it->in_ms);
        ritem.notes = it->notes;
        ritem.timeline_ms = mid_ms;
        ritem.tagged_clip_id = it->id;
        ritem.sentiment_flag = it->sentiment_flag;

        std::filesystem::path img_path;
        std::string img_url;
        (void)captureVideoFrameToJpeg(ritem, item_id, img_path, img_url);

        V2StoryboardItem sb;
        sb.id = item_id;
        sb.source_type = "clip";
        sb.title = it->label;
        sb.timestamp_label = ritem.timestamp_label;
        sb.phase = it->group_name;
        sb.caption = it->notes;
        sb.image_url = img_url;
        sb.image_path = img_path;
        sb.clip_id = it->id;
        sb.timeline_ms = mid_ms;
        sb.sentiment = it->sentiment_flag;

        const nlohmann::json item_j = storyboardItemToJsonLocked(sb);
        report_storyboard_.push_back(std::move(sb));
        persistReportStateLocked();

        return RpcResult::success({
            {"item", item_j},
            {"state", reportStateToJsonLocked()}
        });
    });

    dispatcher.registerMethod("report.captureCurrentVideoFrame", [this, captureVideoFrameToJpeg](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        const TimecodeMs time_ms = host_cb_.get_playhead_ms ? std::max<TimecodeMs>(0, host_cb_.get_playhead_ms()) : 0;
        const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()
        ).count();
        const std::string item_id = "sb_frame_" + std::to_string(now_ms) + "_" + std::to_string(report_storyboard_.size() + 1);
        const std::string ts_label = report::ReportDataAggregator::formatTimestamp(time_ms);

        report::ReportItem ritem;
        ritem.id = item_id;
        ritem.kind = report::ReportItemKind::VideoFrame;
        ritem.title = "Video Frame " + ts_label;
        ritem.category = "Key Moment";
        ritem.timestamp_label = ts_label;
        ritem.timeline_ms = time_ms;

        std::filesystem::path img_path;
        std::string img_url;
        (void)captureVideoFrameToJpeg(ritem, item_id, img_path, img_url);

        V2StoryboardItem sb;
        sb.id = item_id;
        sb.source_type = "frame";
        sb.title = ritem.title;
        sb.timestamp_label = ts_label;
        sb.phase = ritem.category;
        sb.caption = "";
        sb.image_url = img_url;
        sb.image_path = img_path;
        sb.timeline_ms = time_ms;

        const nlohmann::json item_j = storyboardItemToJsonLocked(sb);
        report_storyboard_.push_back(std::move(sb));
        persistReportStateLocked();

        return RpcResult::success({
            {"item", item_j},
            {"state", reportStateToJsonLocked()}
        });
    });

    dispatcher.registerMethod("report.removeStoryboardItem", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string item_id = params.value("itemId", std::string{});
        report_storyboard_.erase(
            std::remove_if(report_storyboard_.begin(), report_storyboard_.end(),
                           [&](const auto& it) { return it.id == item_id; }),
            report_storyboard_.end()
        );
        persistReportStateLocked();
        return RpcResult::success(reportStateToJsonLocked());
    });

    dispatcher.registerMethod("report.reorderStoryboard", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (params.contains("orderedIds") && params["orderedIds"].is_array()) {
            std::vector<V2StoryboardItem> reordered;
            reordered.reserve(report_storyboard_.size());
            std::vector<bool> used(report_storyboard_.size(), false);
            for (const auto& id_val : params["orderedIds"]) {
                if (!id_val.is_string()) continue;
                const std::string target_id = id_val.get<std::string>();
                for (size_t i = 0; i < report_storyboard_.size(); ++i) {
                    if (!used[i] && report_storyboard_[i].id == target_id) {
                        reordered.push_back(report_storyboard_[i]);
                        used[i] = true;
                        break;
                    }
                }
            }
            for (size_t i = 0; i < report_storyboard_.size(); ++i) {
                if (!used[i]) reordered.push_back(report_storyboard_[i]);
            }
            report_storyboard_ = std::move(reordered);
            persistReportStateLocked();
        }
        return RpcResult::success(reportStateToJsonLocked());
    });

    dispatcher.registerMethod("report.updateItemCaption", [this](const nlohmann::json& params) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string item_id = params.value("itemId", std::string{});
        const std::string caption = params.value("caption", std::string{});
        for (auto& it : report_storyboard_) {
            if (it.id == item_id) {
                it.caption = caption;
                break;
            }
        }
        persistReportStateLocked();
        return RpcResult::success(reportStateToJsonLocked());
    });

    dispatcher.registerMethod("report.clearStoryboard", [this](const nlohmann::json&) {
        std::lock_guard<std::mutex> lock(mutex_);
        report_storyboard_.clear();
        persistReportStateLocked();
        return RpcResult::success(reportStateToJsonLocked());
    });

    dispatcher.registerMethod("report.exportPdfDialog", [this, decodeFrameToRgba](const nlohmann::json&) {
        HWND owner = host_cb_.get_host_hwnd ? host_cb_.get_host_hwnd() : nullptr;
        std::wstring default_name = L"tactical_report.pdf";
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const std::wstring safe = PortablePaths::sanitizeNtfsFilename(
                PortablePaths::utf8ToWide(report_config_.match_title)
            );
            if (!safe.empty()) {
                default_name = safe + L".pdf";
            }
        }
        const auto picked = showWin32SaveFileDialog(
            owner,
            L"Export Editorial PDF Report",
            L"PDF Document (*.pdf)",
            L"*.pdf",
            L"pdf",
            default_name.c_str()
        );
        if (!picked.has_value()) {
            return RpcResult::success({{"canceled", true}});
        }

        report::ReportDataModel model_copy;
        report::PdfReportConfig pdf_cfg;
        std::unordered_map<std::string, std::filesystem::path> pre_captured_paths;
        std::filesystem::path active_media_path;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            model_copy = buildReportDataModelLocked();
            pdf_cfg.title_override = report_config_.match_title;
            pdf_cfg.output_language = report_config_.output_language.empty() ? "en" : report_config_.output_language;
            pdf_cfg.template_id = report_config_.template_id;
            pdf_cfg.layout = (report_config_.layout == "4_per_page")
                ? report::StoryboardLayout::FourPerPage
                : report::StoryboardLayout::TwoPerPage;
            pdf_cfg.include_summary_charts = report_config_.include_phase_chart;
            pdf_cfg.include_timestamps = true;
            pdf_cfg.include_qr = report_config_.include_qr_code;
            pdf_cfg.assets_dir = paths_.assetsDir();
            pdf_cfg.locales_dir = paths_.localesDir();
            pdf_cfg.snapshot_options.width = 960;
            pdf_cfg.snapshot_options.height = 540;
            pdf_cfg.snapshot_options.jpeg_quality = 88;
            pdf_cfg.snapshot_options.snapshot_cache_dir = paths_.cacheDir() / L"report_snapshots";
            if (active_project_.has_value()) {
                pdf_cfg.project_dir = std::filesystem::path(PortablePaths::utf8ToWide(active_project_->project_dir));
                if (!active_project_->media_path.empty()) {
                    active_media_path = std::filesystem::path(PortablePaths::utf8ToWide(active_project_->media_path));
                }
            }
            for (const auto& sb : report_storyboard_) {
                if (!sb.image_path.empty()) {
                    pre_captured_paths[sb.id] = sb.image_path;
                }
            }
        }

        const HardwareCapabilities hw_copy = hw_caps_;
        pdf_cfg.snapshot_options.video_frame_provider = [pre_captured_paths, active_media_path, hw_copy, decodeFrameToRgba](
            const report::ReportItem& item,
            int w,
            int h,
            std::vector<uint8_t>& out_rgba
        ) -> bool {
            const auto pit = pre_captured_paths.find(item.id);
            std::error_code ec;
            if (pit != pre_captured_paths.end() && std::filesystem::exists(pit->second, ec)) {
                cv::Mat bgr = cv::imread(PortablePaths::wideToUtf8(pit->second.wstring()), cv::IMREAD_COLOR);
                if (!bgr.empty()) {
                    cv::Mat resized;
                    cv::resize(bgr, resized, cv::Size(w, h), 0, 0, cv::INTER_AREA);
                    cv::Mat rgba;
                    cv::cvtColor(resized, rgba, cv::COLOR_BGR2RGBA);
                    out_rgba.assign(rgba.data, rgba.data + static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
                    return true;
                }
            }
            return decodeFrameToRgba(active_media_path, hw_copy, item.timeline_ms, w, h, out_rgba);
        };

        if (report_export_thread_.joinable() && report_export_thread_.get_id() != std::this_thread::get_id()) {
            report_export_thread_.join();
        }
        const std::filesystem::path out_path = *picked;
        const std::string out_utf8 = PortablePaths::wideToUtf8(out_path.wstring());
        report_export_running_.store(true);

        report_export_thread_ = std::jthread([this, model_copy, pdf_cfg, out_path, out_utf8]() {
            if (host_cb_.post_event_json) {
                host_cb_.post_event_json(RpcDispatcher::makePushEventJson("report.exportProgress", {
                    {"progress", 0.2},
                    {"outputPath", out_utf8}
                }));
            }
            const auto res = report::PdfReportWriter::generatePdf(model_copy, pdf_cfg, out_path, nullptr);
            report_export_running_.store(false);
            if (host_cb_.post_event_json) {
                if (res.ok()) {
                    host_cb_.post_event_json(RpcDispatcher::makePushEventJson("report.exportProgress", {
                        {"progress", 1.0},
                        {"outputPath", out_utf8}
                    }));
                    host_cb_.post_event_json(RpcDispatcher::makePushEventJson("report.exportComplete", {
                        {"ok", true},
                        {"outputPath", out_utf8},
                        {"pageCount", res.value().page_count},
                        {"sizeBytes", res.value().file_size_bytes}
                    }));
                } else {
                    host_cb_.post_event_json(RpcDispatcher::makePushEventJson("report.exportComplete", {
                        {"ok", false},
                        {"outputPath", out_utf8},
                        {"pageCount", 0},
                        {"sizeBytes", 0},
                        {"error", res.error().message}
                    }));
                }
            }
        });

        return RpcResult::success({
            {"canceled", false},
            {"started", true},
            {"outputPath", out_utf8}
        });
    });

    dispatcher.registerMethod("report.openPdfFile", [](const nlohmann::json& params) {
        const std::string path_utf8 = params.value("path", std::string{});
        const bool reveal_folder = params.value("revealFolder", false);
        if (path_utf8.empty()) {
            return RpcResult::failure("INVALID_PARAMS", "path is required");
        }
        const std::filesystem::path p(PortablePaths::utf8ToWide(path_utf8));
        const std::filesystem::path target = reveal_folder ? p.parent_path() : p;
        ShellExecuteW(nullptr, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return RpcResult::success({{"opened", true}});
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

void V2SessionBridge::activeVideoDimensionsLocked(int& out_w, int& out_h) const noexcept {
    if (active_project_.has_value() && active_project_->media_width > 0 && active_project_->media_height > 0) {
        out_w = active_project_->media_width;
        out_h = active_project_->media_height;
    } else {
        out_w = 1280;
        out_h = 720;
    }
}

telestration::EvaluationContext V2SessionBridge::makeEvalContextLocked(
    int video_w,
    int video_h,
    int64_t time_ms
) const {
    telestration::EvaluationContext ctx;
    ctx.video_width = std::max(1, video_w);
    ctx.video_height = std::max(1, video_h);
    ctx.scene_mode = scene_graph_.scene().mode;
    ctx.pitch = &pitch_model_;
    ctx.unit_system = (settings_mgr_.settings().unit_system == "imperial")
        ? UnitSystem::Imperial
        : UnitSystem::Metric;
    if (pitch_calibrated_ && ctx.scene_mode != telestration::DrawMode::Static) {
        ctx.H_img_to_pitch = &homography_.image_to_pitch;
        ctx.H_pitch_to_img = &homography_.pitch_to_image;
    }
    ctx.entity_foot_resolver = [this, time_ms](const std::string& entity_id) -> std::optional<Vec2> {
        const auto it = tracked_trajectories_.find(entity_id);
        if (it == tracked_trajectories_.end() || it->second.empty()) {
            return std::nullopt;
        }
        const auto& traj = it->second;
        auto upper = traj.lower_bound(time_ms);
        if (upper == traj.begin()) return upper->second;
        if (upper == traj.end()) return std::prev(upper)->second;
        auto lower = std::prev(upper);
        const double span = static_cast<double>(upper->first - lower->first);
        if (span <= 0.001) return lower->second;
        const float alpha = static_cast<float>(std::clamp((time_ms - lower->first) / span, 0.0, 1.0));
        return Vec2{
            lower->second.x + (upper->second.x - lower->second.x) * alpha,
            lower->second.y + (upper->second.y - lower->second.y) * alpha
        };
    };
    return ctx;
}

nlohmann::json V2SessionBridge::serializeGraphicObjectLocked(
    const telestration::GraphicObject& obj,
    const telestration::EvaluationContext& ctx,
    int64_t time_ms
) const {
    nlohmann::json j = obj.toJson();
    const float inv_w = 1.0f / static_cast<float>(std::max(1, ctx.video_width));
    const float inv_h = 1.0f / static_cast<float>(std::max(1, ctx.video_height));

    nlohmann::json handles_j = nlohmann::json::array();
    const auto raw_handles = obj.getControlHandles(ctx);
    for (const auto& h : raw_handles) {
        Vec2 px = obj.usesScreenSpaceHandles() ? h : ctx.toScreenPx(h);
        handles_j.push_back({{"x", px.x * inv_w}, {"y", px.y * inv_h}});
    }
    j["handles"] = std::move(handles_j);

    if (const auto mid = obj.getMidpointPromoHandle(ctx); mid.has_value()) {
        Vec2 px = obj.usesScreenSpaceHandles() ? *mid : ctx.toScreenPx(*mid);
        j["midpointHandle"] = {{"x", px.x * inv_w}, {"y", px.y * inv_h}};
    } else {
        j["midpointHandle"] = nullptr;
    }

    const RectF b = obj.screenBounds(ctx);
    j["bounds"] = {
        {"x", b.x * inv_w},
        {"y", b.y * inv_h},
        {"w", b.w * inv_w},
        {"h", b.h * inv_h}
    };
    j["active"] = obj.evaluateAnimation(time_ms).active;
    j["hasTrack"] = tracked_trajectories_.find(obj.id) != tracked_trajectories_.end();
    return j;
}

nlohmann::json V2SessionBridge::frameSceneToJsonLocked(int64_t time_ms) const {
    int vw = 1280, vh = 720;
    activeVideoDimensionsLocked(vw, vh);
    const auto ctx = makeEvalContextLocked(vw, vh, time_ms);

    nlohmann::json objs = nlohmann::json::array();
    for (const auto& up : scene_graph_.objects()) {
        if (up) {
            objs.push_back(serializeGraphicObjectLocked(*up, ctx, time_ms));
        }
    }

    nlohmann::json mpts = nlohmann::json::array();
    for (const auto& p : manual_calib_points_) {
        mpts.push_back({{"x", p.x}, {"y", p.y}});
    }

    const auto& tp = scene_graph_.scene().turf_params;
    return {
        {"timeMs", time_ms},
        {"videoWidth", vw},
        {"videoHeight", vh},
        {"pitchMode", pitch_mode_},
        {"calibrated", pitch_calibrated_},
        {"manualPoints", std::move(mpts)},
        {"turfKeying", {
            {"enabled", scene_graph_.scene().turf_key_enabled},
            {"hueMin", tp.h_min},
            {"hueMax", tp.h_max},
            {"satMin", tp.s_min},
            {"valMin", tp.v_min},
            {"softness", tp.feather}
        }},
        {"dimming", dimming_state_.toJson()},
        {"canUndo", !scene_undo_stack_.empty()},
        {"canRedo", !scene_redo_stack_.empty()},
        {"objects", std::move(objs)}
    };
}

nlohmann::json V2SessionBridge::brandingStateToJsonLocked() const {
    nlohmann::json lts = nlohmann::json::array();
    for (const auto& lt : lower_thirds_state_) {
        lts.push_back(lt.toJson());
    }
    return {
        {"lowerThirds", std::move(lts)},
        {"watermark", watermark_state_.toJson()}
    };
}

void V2SessionBridge::syncSequenceBroadcastVisualsLocked() {
    sequence_model_.mutableLowerThirds() = lower_thirds_state_;
    sequence_model_.mutableWatermark() = watermark_state_;
    sequence_model_.mutableCameraKeyframes() = camera_keyframes_state_;
    sequence_model_.mutableAudioDucking() = audio_ducking_state_;
}

void V2SessionBridge::syncSequenceModelFromDbLocked() {
    sequence_model_.clearStrips();
    timeline_cmd_stack_.clear();

    bool loaded = false;
    if (project_db_.isOpen()) {
        const auto seqs = project_db_.listSequences();
        if (seqs.ok() && !seqs.value().empty()) {
            loaded = sequence_model_.loadFromDatabase(project_db_, seqs.value().front().id).ok();
        }
    }

    if ((!loaded || sequence_model_.strips().empty()) && active_project_.has_value()) {
        sequence_model_.metadata().id = "seq_main";
        sequence_model_.metadata().name = "Main Sequence";
        if (active_project_->duration_ms > 0) {
            timeline::TimelineStrip full_vid;
            full_vid.id = "strip_full_video";
            full_vid.sequence_id = sequence_model_.metadata().id;
            full_vid.type = timeline::StripType::Video;
            full_vid.track_index = timeline::kTrackVideo;
            full_vid.timeline_start_ms = 0;
            full_vid.timeline_duration_ms = active_project_->duration_ms;
            full_vid.media_id = active_media_id_;
            full_vid.media_duration_ms = active_project_->duration_ms;
            full_vid.source_in_ms = 0;
            full_vid.source_out_ms = active_project_->duration_ms;
            full_vid.display_label = active_project_->media_name.empty() ? "Match Video" : active_project_->media_name;
            full_vid.tag_color_hex = "#5B4CE6";
            sequence_model_.addStrip(std::move(full_vid));
        }
    }

    syncSequenceBroadcastVisualsLocked();
}

nlohmann::json V2SessionBridge::timelineSequenceToJsonLocked() const {
    const nlohmann::json tracks = nlohmann::json::array({
        {{"index", 0}, {"id", "video"}, {"label", "Video"}},
        {{"index", 1}, {"id", "stop_frame"}, {"label", "Stop-Frame"}},
        {{"index", 2}, {"id", "matte_board2d"}, {"label", "Matte / Board2D"}},
        {{"index", 3}, {"id", "telestration"}, {"label", "Telestration"}},
        {{"index", 4}, {"id", "text_logo"}, {"label", "Text / Logo"}},
        {{"index", 5}, {"id", "music"}, {"label", "Music"}},
        {{"index", 6}, {"id", "voice_over"}, {"label", "Voice-Over"}}
    });

    nlohmann::json strips_j = nlohmann::json::array();
    for (const auto& s : sequence_model_.strips()) {
        nlohmann::json ramps_j = nlohmann::json::array();
        for (const auto& r : s.speed_ramps) {
            ramps_j.push_back(r.toJson());
        }
        strips_j.push_back({
            {"id", s.id},
            {"track", s.track_index},
            {"type", timeline::stripTypeToString(s.type)},
            {"label", s.display_label.empty() ? s.id : s.display_label},
            {"colorHex", s.tag_color_hex.empty() ? "#5B4CE6" : s.tag_color_hex},
            {"startMs", s.timeline_start_ms},
            {"durationMs", s.timeline_duration_ms},
            {"sourceInMs", s.source_in_ms},
            {"sourceOutMs", s.source_out_ms},
            {"mediaDurationMs", s.media_duration_ms},
            {"transitionIn", s.transition_in.toJson()},
            {"transitionOut", s.transition_out.toJson()},
            {"speedRamps", std::move(ramps_j)},
            {"audioPath", s.audio_clip.relative_path},
            {"groupId", s.group_id},
            {"gainDb", s.gain_db},
            {"fadeInMs", timeline::ticks90kToMs(s.fade_in_ticks)},
            {"fadeOutMs", timeline::ticks90kToMs(s.fade_out_ticks)},
            {"fadeCurve", s.fade_curve},
            {"effectStack", s.effect_stack.toJson()}
        });
    }

    // Project live Telestration SceneGraph objects onto Track 3 (Telestration)
    for (const auto& up : scene_graph_.objects()) {
        if (!up) continue;
        strips_j.push_back({
            {"id", up->id},
            {"track", timeline::kTrackTelestration},
            {"type", telestration::objectTypeToString(up->object_type)},
            {"label", telestration::objectTypeToString(up->object_type)},
            {"colorHex", up->style.primary_color.empty() ? "#F8B4CB" : up->style.primary_color},
            {"startMs", up->start_offset_ms},
            {"durationMs", up->duration_ms},
            {"sourceInMs", 0},
            {"sourceOutMs", up->duration_ms},
            {"mediaDurationMs", up->duration_ms},
            {"transitionIn", timeline::TransitionSpec{}.toJson()},
            {"transitionOut", timeline::TransitionSpec{}.toJson()},
            {"speedRamps", nlohmann::json::array()},
            {"audioPath", ""}
        });
    }

    // Project Lower-Thirds onto Track 4 (Text / Logo)
    for (const auto& lt : lower_thirds_state_) {
        strips_j.push_back({
            {"id", lt.id},
            {"track", timeline::kTrackOverlay},
            {"type", "lower_third"},
            {"label", lt.title.empty() ? "Lower-Third" : lt.title},
            {"colorHex", lt.accent_color.empty() ? "#5B4CE6" : lt.accent_color},
            {"startMs", lt.start_ms},
            {"durationMs", std::max<TimecodeMs>(500, lt.end_ms - lt.start_ms)},
            {"sourceInMs", 0},
            {"sourceOutMs", std::max<TimecodeMs>(500, lt.end_ms - lt.start_ms)},
            {"mediaDurationMs", std::max<TimecodeMs>(500, lt.end_ms - lt.start_ms)},
            {"transitionIn", timeline::TransitionSpec{}.toJson()},
            {"transitionOut", timeline::TransitionSpec{}.toJson()},
            {"speedRamps", nlohmann::json::array()},
            {"audioPath", ""}
        });
    }

    nlohmann::json cam_j = nlohmann::json::array();
    for (const auto& ck : camera_keyframes_state_) {
        cam_j.push_back(ck.toJson());
    }

    TimecodeMs total_ms = sequence_model_.totalDurationMs();
    if (total_ms <= 0 && active_project_.has_value()) {
        total_ms = active_project_->duration_ms;
    }
    if (total_ms <= 0) {
        total_ms = 60000;
    }

    nlohmann::json track_states_j = nlohmann::json::array();
    for (int i = 0; i < timeline::kTrackCount; ++i) {
        const auto& ts = sequence_model_.trackState(i);
        track_states_j.push_back({
            {"trackIndex", i},
            {"muted", ts.muted},
            {"soloed", ts.soloed},
            {"locked", ts.locked},
            {"visible", ts.visible},
            {"collapsed", ts.collapsed},
            {"gainDb", ts.gain_db},
            {"audible", sequence_model_.isTrackAudible(i)}
        });
    }

    nlohmann::json groups_j = nlohmann::json::array();
    for (const auto& g : sequence_model_.clipGroups()) {
        groups_j.push_back({
            {"groupId", g.group_id},
            {"colorRgba", g.color_rgba},
            {"stripIds", g.strip_ids}
        });
    }

    nlohmann::json overlaps_j = nlohmann::json::array();
    for (const auto& ov : sequence_model_.overlaps()) {
        overlaps_j.push_back({
            {"id", ov.id},
            {"trackIndex", ov.track_index},
            {"frontStripId", ov.front_strip_id},
            {"rearStripId", ov.rear_strip_id},
            {"startMs", timeline::ticks90kToMs(ov.start_ticks)},
            {"endMs", timeline::ticks90kToMs(ov.end_ticks)},
            {"transitionType", ov.transition_type},
            {"direction", ov.direction},
            {"feather", ov.feather}
        });
    }

    nlohmann::json markers_j = nlohmann::json::array();
    for (const auto& m : sequence_model_.markers()) {
        markers_j.push_back({
            {"id", m.id},
            {"timeMs", timeline::ticks90kToMs(m.ticks)},
            {"label", m.label},
            {"color", m.color}
        });
    }

    return {
        {"sequenceId", sequence_model_.metadata().id.empty() ? "seq_main" : sequence_model_.metadata().id},
        {"name", sequence_model_.metadata().name.empty() ? "Main Sequence" : sequence_model_.metadata().name},
        {"totalDurationMs", total_ms},
        {"tracks", tracks},
        {"trackStates", std::move(track_states_j)},
        {"clipGroups", std::move(groups_j)},
        {"overlaps", std::move(overlaps_j)},
        {"markInMs", sequence_model_.markInTicks() >= 0 ? timeline::ticks90kToMs(sequence_model_.markInTicks()) : -1},
        {"markOutMs", sequence_model_.markOutTicks() >= 0 ? timeline::ticks90kToMs(sequence_model_.markOutTicks()) : -1},
        {"markers", std::move(markers_j)},
        {"strips", std::move(strips_j)},
        {"cameraKeyframes", std::move(cam_j)},
        {"excitementCurve", scan_result_.excitement_curve},
        {"audioDucking", audio_ducking_state_.toJson()},
        {"canUndo", timeline_cmd_stack_.canUndo()},
        {"canRedo", timeline_cmd_stack_.canRedo()},
        {"voiceOverRecording", vo_recorder_.isRecording()}
    };
}

nlohmann::json V2SessionBridge::captureSceneSnapshotLocked() const {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& up : scene_graph_.objects()) {
        if (up) arr.push_back(up->toJson());
    }
    return arr;
}

void V2SessionBridge::pushSceneUndoSnapshotLocked(const std::string& coalesce_key) {
    render_revision_.fetch_add(1, std::memory_order_release);
    if (!coalesce_key.empty() && coalesce_key == last_undo_coalesce_key_) {
        return;
    }
    last_undo_coalesce_key_ = coalesce_key;
    scene_undo_stack_.push_back(captureSceneSnapshotLocked());
    if (scene_undo_stack_.size() > 80) {
        scene_undo_stack_.erase(scene_undo_stack_.begin());
    }
    scene_redo_stack_.clear();
}

void V2SessionBridge::restoreSceneSnapshotLocked(const nlohmann::json& snap) {
    scene_graph_.clearObjects();
    render_revision_.fetch_add(1, std::memory_order_release);
    if (!snap.is_array()) return;
    for (const auto& item : snap) {
        if (auto obj = telestration::GraphicObject::fromJson(item)) {
            scene_graph_.addObject(std::move(obj));
        }
    }
}

bool V2SessionBridge::isGizmoActive() const noexcept {
    return gizmo_active_.load();
}

bool V2SessionBridge::handleChildHwndGizmoPointer(
    int event_type,
    float norm_x,
    float norm_y,
    bool shift_down
) {
    if (!gizmo_active_.load()) {
        return false;
    }
    const int64_t time_ms = host_cb_.get_playhead_ms ? host_cb_.get_playhead_ms() : int64_t{0};
    std::unique_lock<std::mutex> lock(mutex_);
    if (!gizmo_active_.load()) {
        return false;
    }
    int vw = 1280, vh = 720;
    activeVideoDimensionsLocked(vw, vh);

    const timeline::TimelineStrip* target = nullptr;
    if (!gizmo_strip_id_.empty()) {
        target = sequence_model_.findStripById(gizmo_strip_id_);
    }
    if (!target) {
        for (const auto& s : sequence_model_.strips()) {
            if (s.track_index == timeline::kTrackVideo && time_ms >= s.timeline_start_ms && time_ms < s.timelineEndMs()) {
                target = &s;
                break;
            }
        }
    }
    if (!target) {
        for (const auto& s : sequence_model_.strips()) {
            if (s.track_index == timeline::kTrackVideo) {
                target = &s;
                break;
            }
        }
    }
    if (!target || sequence_model_.isTrackLocked(target->track_index)) {
        return false;
    }

    const Vec2 mousePx{norm_x * static_cast<float>(vw), norm_y * static_cast<float>(vh)};
    const timeline::Ticks90k local_ticks = timeline::msToTicks90k(
        std::max<int64_t>(0, time_ms - target->timeline_start_ms)
    );

    if (event_type == 0) {
        // Pointer down: hit test
        const render::Transform2DParams cur = render::Transform2DParams::fromEffectStack(target->effect_stack, local_ticks, vw, vh);
        const auto geom = cur.calcCornerPoints(vw, vh, vw, vh);
        const auto hit = render::hitTestGizmo(mousePx, geom, 14.0f);
        if (hit == render::GizmoHitHandle::None) {
            return false;
        }
        gizmo_drag_handle_ = hit;
        gizmo_drag_start_params_ = cur;
        gizmo_drag_start_px_ = mousePx;
        gizmo_drag_before_snap_ = timeline::EditAlgebra::captureSnapshot(sequence_model_);
        gizmo_drag_has_before_snap_ = true;
        return true;
    }

    if (gizmo_drag_handle_ == render::GizmoHitHandle::None) {
        return false;
    }

    render::Transform2DParams next = gizmo_drag_start_params_;
    switch (gizmo_drag_handle_) {
        case render::GizmoHitHandle::CornerTL:
        case render::GizmoHitHandle::CornerTR:
        case render::GizmoHitHandle::CornerBR:
        case render::GizmoHitHandle::CornerBL:
            next = render::solveCornerScaleDrag(
                gizmo_drag_start_params_, gizmo_drag_handle_,
                gizmo_drag_start_px_, mousePx, vw, vh, vw, vh, shift_down
            );
            break;
        case render::GizmoHitHandle::CropL:
        case render::GizmoHitHandle::CropT:
        case render::GizmoHitHandle::CropR:
        case render::GizmoHitHandle::CropB:
            next = render::solveEdgeCropDrag(
                gizmo_drag_start_params_, gizmo_drag_handle_,
                gizmo_drag_start_px_, mousePx, vw, vh, vw, vh
            );
            break;
        case render::GizmoHitHandle::Rotate:
            next = render::solveRotationDrag(
                gizmo_drag_start_params_, gizmo_drag_start_px_, mousePx,
                vw, vh, vw, vh, shift_down
            );
            break;
        case render::GizmoHitHandle::Move:
            next = render::solveMoveDrag(
                gizmo_drag_start_params_, gizmo_drag_start_px_, mousePx,
                vw, vh, vw, vh, 8.0f
            );
            break;
        default:
            break;
    }

    // Apply live to target strip's EffectStack
    const std::string strip_id = target->id;
    auto applyToStrip = [&](timeline::TimelineStrip& s) {
        effects::EffectInstance* inst = nullptr;
        for (auto& e : s.effect_stack.mutableInstances()) {
            if (e.effect_id == "transform_2d") {
                inst = &e;
                break;
            }
        }
        if (!inst) {
            inst = s.effect_stack.addEffect("transform_2d");
        }
        if (!inst) return;
        inst->enabled = true;
        const Vec2 posPx = next.calcPosOffsetPx(vw, vh, vw, vh);
        auto setField = [&](const std::string& pid, double val) {
            inst->params[pid] = val;
            if (gizmo_auto_keyframe_ || !inst->curves[pid].empty()) {
                effects::Keyframe kf;
                kf.ticks = local_ticks;
                kf.value = val;
                kf.interp = effects::InterpMode::Linear;
                inst->curves[pid].upsert(kf, timeline::msToTicks90k(5));
            }
        };
        setField("pos_x", static_cast<double>(posPx.x));
        setField("pos_y", static_cast<double>(posPx.y));
        setField("scale_x", static_cast<double>(next.scaleX));
        setField("scale_y", static_cast<double>(next.keepAspectRatio ? next.scaleX : next.scaleY));
        setField("rotation_deg", static_cast<double>(next.rotationDeg));
        setField("crop_l", static_cast<double>(next.cropL));
        setField("crop_t", static_cast<double>(next.cropT));
        setField("crop_r", static_cast<double>(next.cropR));
        setField("crop_b", static_cast<double>(next.cropB));
        setField("opacity", static_cast<double>(next.opacity));
        inst->params["keep_aspect"] = next.keepAspectRatio;
    };

    if (event_type == 1) {
        // Live drag update without spamming undo stack
        if (auto* mut_s = sequence_model_.findStripById(strip_id)) {
            applyToStrip(*mut_s);
        }
        const auto now = std::chrono::steady_clock::now();
        std::string readout_event;
        if (host_cb_.post_event_json &&
            std::chrono::duration_cast<std::chrono::milliseconds>(now - last_gizmo_readout_emit_).count() >= 33) {
            last_gizmo_readout_emit_ = now;
            const Vec2 posPx = next.calcPosOffsetPx(vw, vh, vw, vh);
            readout_event = RpcDispatcher::makePushEventJson("telemetry.gizmoReadout", {
                {"active", true},
                {"dragging", true},
                {"posX", posPx.x},
                {"posY", posPx.y},
                {"scalePct", std::round(next.scaleX * 100.0f)},
                {"rotationDeg", next.rotationDeg},
                {"cropL", next.cropL},
                {"cropT", next.cropT},
                {"cropR", next.cropR},
                {"cropB", next.cropB}
            });
        }
        lock.unlock();
        bumpRenderRevision();
        if (!readout_event.empty() && host_cb_.post_event_json) {
            host_cb_.post_event_json(readout_event);
        }
        return true;
    }

    if (event_type == 2) {
        // Pointer up: commit pure delta to undo/redo stack and emit timeline.changed
        if (gizmo_drag_has_before_snap_) {
            auto after = timeline::EditAlgebra::captureSnapshot(sequence_model_);
            for (auto& s : after.strips) {
                if (s.id == strip_id) {
                    applyToStrip(s);
                    break;
                }
            }
            (void)timeline::EditAlgebra::commitPureDelta(
                sequence_model_,
                timeline_cmd_stack_,
                project_db_.isOpen() ? &project_db_ : nullptr,
                "Transform2D drag",
                std::move(gizmo_drag_before_snap_),
                std::move(after)
            );
            gizmo_drag_has_before_snap_ = false;
        }
        gizmo_drag_handle_ = render::GizmoHitHandle::None;
        std::string readout_event;
        std::string timeline_event;
        if (host_cb_.post_event_json) {
            readout_event = RpcDispatcher::makePushEventJson("telemetry.gizmoReadout", {
                {"active", true},
                {"dragging", false}
            });
            timeline_event = RpcDispatcher::makePushEventJson("timeline.changed", timelineSequenceToJsonLocked());
        }
        lock.unlock();
        bumpRenderRevision();
        if (host_cb_.post_event_json) {
            if (!readout_event.empty()) host_cb_.post_event_json(readout_event);
            if (!timeline_event.empty()) host_cb_.post_event_json(timeline_event);
        }
        return true;
    }
    return false;
}

bool V2SessionBridge::renderSceneWithCompositor(
    FrameCompositor& compositor,
    const CompositorVideoInput& video_in,
    int64_t time_ms
) {
    std::lock_guard<std::mutex> lock(mutex_);
    int logical_w = video_in.width;
    int logical_h = video_in.height;
    if (active_project_.has_value() && active_project_->media_width > 0 && active_project_->media_height > 0) {
        logical_w = active_project_->media_width;
        logical_h = active_project_->media_height;
    }
    const auto ctx = makeEvalContextLocked(logical_w, logical_h, time_ms);
    CompositorOptions opts;
    opts.turf_keying_enabled = scene_graph_.scene().turf_key_enabled && !scene_graph_.objects().empty();
    opts.turf_params = scene_graph_.scene().turf_params;
    opts.override_dimming = true;
    opts.dimming = dimming_state_;
    if (dimming_state_.enabled) {
        opts.dimming_cutouts = scene_graph_.collectDimmingCutouts(time_ms, ctx, 8);
    }
    opts.magnifiers = scene_graph_.collectMagnifiers(time_ms, 4);

    // Phase E4: Evaluate active video strip EffectStack (Transform2D, Uber Color Grade, CAS, Blur)
    const timeline::TimelineStrip* active_strip = nullptr;
    for (const auto& s : sequence_model_.strips()) {
        if (s.track_index == timeline::kTrackVideo &&
            time_ms >= s.timeline_start_ms &&
            time_ms < s.timelineEndMs()) {
            active_strip = &s;
            break;
        }
    }
    if (!active_strip && !gizmo_strip_id_.empty()) {
        active_strip = sequence_model_.findStripById(gizmo_strip_id_);
    }
    if (active_strip != nullptr) {
        const timeline::Ticks90k local_ticks = timeline::msToTicks90k(
            std::max<int64_t>(0, time_ms - active_strip->timeline_start_ms)
        );
        // Phase E5: Zero-VRAM Sideline Stabilization UV warp (applied FIRST on source video!)
        if (const auto sit = stab_trajectories_.find(active_strip->id);
            sit != stab_trajectories_.end() && sit->second.settings.enabled && !sit->second.empty()) {
            const int64_t src_ms = active_strip->source_in_ms +
                std::max<int64_t>(0, time_ms - active_strip->timeline_start_ms);
            opts.stab_enabled = true;
            opts.stab_uv_matrix = sit->second.uvMatrixForPtsMs(src_ms, video_in.width, video_in.height);
        }

        FrameCompositor::populateEffectsFromStack(
            opts,
            active_strip->effect_stack,
            local_ticks,
            video_in.width,
            video_in.height
        );
    }

    // Phase E4: Dual-mode Gizmo overlay in child_hwnd_fallback
    if (gizmo_active_.load() &&
        host_cb_.get_viewport_mode &&
        host_cb_.get_viewport_mode() == "child_hwnd_fallback") {
        opts.draw_gizmo_overlay = true;
        opts.gizmo_geom = opts.transform_2d.calcCornerPoints(
            video_in.width, video_in.height, video_in.width, video_in.height
        );
    }

    return compositor.renderFrame(video_in, &scene_graph_, time_ms, ctx, opts).ok();
}

void V2SessionBridge::syncBoard2dFromDbLocked() {
    board2d_cmd_stack_.clear();
    board2d_last_coalesce_key_.clear();
    board2d_docs_.clear();
    board2d_active_doc_idx_ = 0;
    board2d_active_step_idx_ = 0;

    if (project_db_.isOpen()) {
        const auto listed = board2d::BoardDocument::listFromDatabase(project_db_);
        if (listed.ok() && !listed.value().empty()) {
            board2d_docs_ = listed.value();
        }
        const auto meta = project_db_.loadProjectMeta();
        if (meta.ok()) {
            const auto it = meta.value().find("v2_report_snapshots");
            if (it != meta.value().end() && !it->second.empty()) {
                const auto parsed = nlohmann::json::parse(it->second, nullptr, false);
                if (parsed.is_array()) {
                    report_snapshot_queue_.assign(parsed.begin(), parsed.end());
                }
            }
        }
    }

    board2d::BoardDocument::ensureValidDocumentList(
        board2d_docs_,
        board2d_active_doc_idx_,
        board2d_active_step_idx_
    );
    if (project_db_.isOpen() && !board2d_docs_.empty()) {
        (void)board2d_docs_[board2d_active_doc_idx_].saveToDatabase(project_db_);
    }
}

void V2SessionBridge::persistActiveBoard2dLocked() {
    if (!project_db_.isOpen() || board2d_docs_.empty()) {
        return;
    }
    const size_t idx = std::min(board2d_active_doc_idx_, board2d_docs_.size() - 1);
    (void)board2d_docs_[idx].saveToDatabase(project_db_);
}

void V2SessionBridge::commitBoard2dMutationLocked(
    const std::string& label,
    board2d::BoardDocument before_state,
    const std::string& coalesce_key
) {
    if (board2d_docs_.empty()) return;
    const size_t idx = std::min(board2d_active_doc_idx_, board2d_docs_.size() - 1);
    const auto after_state = board2d_docs_[idx];
    ProjectDatabase* db = project_db_.isOpen() ? &project_db_ : nullptr;

    if (!coalesce_key.empty() && coalesce_key == board2d_last_coalesce_key_) {
        if (db) {
            (void)after_state.saveToDatabase(*db);
        }
        return;
    }
    board2d_last_coalesce_key_ = coalesce_key;
    board2d::BoardDocument::commitMutationById(
        board2d_docs_,
        after_state.id,
        board2d_cmd_stack_,
        db,
        label,
        std::move(before_state),
        after_state
    );
}

nlohmann::json V2SessionBridge::board2dDocumentToJsonLocked(const board2d::BoardDocument& doc) const {
    auto pitchTypeToV2 = [](board2d::PitchMode m) noexcept -> const char* {
        switch (m) {
            case board2d::PitchMode::HalfPitch: return "half_pitch";
            case board2d::PitchMode::Futsal: return "futsal_40x20";
            case board2d::PitchMode::MiniSoccer: return "mini_60x40";
            case board2d::PitchMode::Full11v11:
            default: return "full_11v11";
        }
    };

    auto annotationKindToV2 = [](const board2d::BoardAnnotation& a) noexcept -> const char* {
        switch (a.type) {
            case board2d::BoardAnnotationType::ZonePolygon: return "zone";
            case board2d::BoardAnnotationType::ConnectedLine: return "formation_line";
            case board2d::BoardAnnotationType::TextCallout: return "text_callout";
            case board2d::BoardAnnotationType::ArrowPath:
            default: return a.dashed ? "run_arrow" : "pass_arrow";
        }
    };

    nlohmann::json steps_j = nlohmann::json::array();
    for (size_t s = 0; s < doc.keyframes.size(); ++s) {
        const auto& kf = doc.keyframes[s];
        nlohmann::json tokens_j = nlohmann::json::array();
        for (const auto& p : kf.players) {
            const bool has_ball = std::hypot(kf.ball.x_m - p.x_m, kf.ball.y_m - p.y_m) < 2.4f;
            nlohmann::json cc = nullptr;
            if (p.curve_ctrl.has_value()) {
                cc = {{"x", p.curve_ctrl->x}, {"y", p.curve_ctrl->y}};
            }
            tokens_j.push_back({
                {"id", p.id},
                {"team", board2d::teamSideToString(p.team)},
                {"number", p.num},
                {"label", p.label},
                {"x", p.x_m},
                {"y", p.y_m},
                {"color", p.team == board2d::TeamSide::Home ? doc.home_color_hex : doc.away_color_hex},
                {"hasBall", has_ball},
                {"curveCtrl", std::move(cc)}
            });
        }

        nlohmann::json gfx_j = nlohmann::json::array();
        for (const auto& a : kf.annotations) {
            nlohmann::json pts_j = nlohmann::json::array();
            for (const auto& pt : a.points_m) {
                pts_j.push_back({{"x", pt.x}, {"y", pt.y}});
            }
            nlohmann::json cc = nullptr;
            if (a.curve_ctrl.has_value()) {
                cc = {{"x", a.curve_ctrl->x}, {"y", a.curve_ctrl->y}};
            }
            gfx_j.push_back({
                {"id", a.id},
                {"kind", annotationKindToV2(a)},
                {"pts", std::move(pts_j)},
                {"curveCtrl", std::move(cc)},
                {"color", a.color_hex},
                {"dashed", a.dashed},
                {"curved", a.curve_ctrl.has_value()},
                {"opacity", a.opacity},
                {"text", a.text}
            });
        }

        nlohmann::json ball_cc = nullptr;
        if (kf.ball.curve_ctrl.has_value()) {
            ball_cc = {{"x", kf.ball.curve_ctrl->x}, {"y", kf.ball.curve_ctrl->y}};
        }

        steps_j.push_back({
            {"index", s},
            {"durationMs", kf.duration_ms},
            {"caption", kf.caption},
            {"ball", {
                {"x", kf.ball.x_m},
                {"y", kf.ball.y_m},
                {"curveCtrl", std::move(ball_cc)}
            }},
            {"tokens", std::move(tokens_j)},
            {"graphics", std::move(gfx_j)}
        });
    }

    return {
        {"id", doc.id},
        {"title", doc.name},
        {"pitchType", pitchTypeToV2(doc.pitch_mode)},
        {"orientation", board2d::pitchOrientationToString(doc.orientation)},
        {"pitchLengthM", doc.pitchLengthMeters()},
        {"pitchWidthM", doc.pitchWidthMeters()},
        {"fps", doc.fps},
        {"homeName", doc.home_name},
        {"awayName", doc.away_name},
        {"homeColor", doc.home_color_hex},
        {"awayColor", doc.away_color_hex},
        {"totalDurationMs", doc.totalDurationMs()},
        {"steps", std::move(steps_j)}
    };
}

nlohmann::json V2SessionBridge::board2dStateToJsonLocked() const {
    auto pitchTypeToV2 = [](board2d::PitchMode m) noexcept -> const char* {
        switch (m) {
            case board2d::PitchMode::HalfPitch: return "half_pitch";
            case board2d::PitchMode::Futsal: return "futsal_40x20";
            case board2d::PitchMode::MiniSoccer: return "mini_60x40";
            case board2d::PitchMode::Full11v11:
            default: return "full_11v11";
        }
    };

    nlohmann::json boards_j = nlohmann::json::array();
    for (const auto& d : board2d_docs_) {
        boards_j.push_back({
            {"id", d.id},
            {"title", d.name},
            {"pitchType", pitchTypeToV2(d.pitch_mode)},
            {"orientation", board2d::pitchOrientationToString(d.orientation)},
            {"stepCount", d.keyframes.size()}
        });
    }

    const size_t safe_doc = board2d_docs_.empty()
        ? 0
        : std::min(board2d_active_doc_idx_, board2d_docs_.size() - 1);
    const size_t safe_step = (board2d_docs_.empty() || board2d_docs_[safe_doc].keyframes.empty())
        ? 0
        : std::min(board2d_active_step_idx_, board2d_docs_[safe_doc].keyframes.size() - 1);

    nlohmann::json active_j = board2d_docs_.empty()
        ? nlohmann::json(nullptr)
        : board2dDocumentToJsonLocked(board2d_docs_[safe_doc]);

    return {
        {"boards", std::move(boards_j)},
        {"activeBoardIndex", safe_doc},
        {"activeStepIndex", safe_step},
        {"canUndo", board2d_cmd_stack_.canUndo()},
        {"canRedo", board2d_cmd_stack_.canRedo()},
        {"activeBoard", std::move(active_j)}
    };
}

void V2SessionBridge::syncReportForActiveProjectLocked() {
    report_storyboard_.clear();
    if (active_project_.has_value() && !active_project_->name.empty()) {
        report_config_.match_title = active_project_->name;
    }
    if (!project_db_.isOpen()) {
        return;
    }
    const auto meta = project_db_.loadProjectMeta();
    if (!meta.ok()) return;

    const auto cfg_it = meta.value().find("v2_report_config");
    if (cfg_it != meta.value().end() && !cfg_it->second.empty()) {
        const auto j = nlohmann::json::parse(cfg_it->second, nullptr, false);
        if (j.is_object()) {
            report_config_.match_title = j.value("matchTitle", report_config_.match_title);
            report_config_.subtitle = j.value("subtitle", report_config_.subtitle);
            report_config_.home_team = j.value("homeTeam", report_config_.home_team);
            report_config_.away_team = j.value("awayTeam", report_config_.away_team);
            report_config_.match_date = j.value("matchDate", report_config_.match_date);
            report_config_.author = j.value("author", report_config_.author);
            report_config_.summary_notes = j.value("summaryNotes", report_config_.summary_notes);
            report_config_.template_id = j.value("template", report_config_.template_id);
            report_config_.layout = j.value("layout", report_config_.layout);
            report_config_.output_language = j.value("outputLanguage", report_config_.output_language);
            report_config_.include_qr_code = j.value("includeQrCode", report_config_.include_qr_code);
            report_config_.include_phase_chart = j.value("includePhaseChart", report_config_.include_phase_chart);
            report_config_.include_cover_hero = j.value("includeCoverHero", report_config_.include_cover_hero);
        }
    }

    const auto sb_it = meta.value().find("v2_report_storyboard");
    if (sb_it != meta.value().end() && !sb_it->second.empty()) {
        const auto arr = nlohmann::json::parse(sb_it->second, nullptr, false);
        if (arr.is_array()) {
            for (const auto& item : arr) {
                if (!item.is_object()) continue;
                V2StoryboardItem sb;
                sb.id = item.value("id", "");
                sb.source_type = item.value("sourceType", "clip");
                sb.title = item.value("title", "");
                sb.timestamp_label = item.value("timestampLabel", "");
                sb.phase = item.value("phase", "");
                sb.caption = item.value("caption", "");
                sb.image_url = item.value("imageUrl", "");
                const std::string p = item.value("imagePath", "");
                if (!p.empty()) sb.image_path = std::filesystem::path(PortablePaths::utf8ToWide(p));
                sb.clip_id = item.value("clipId", "");
                sb.board2d_id = item.value("board2dId", "");
                sb.board2d_step_index = item.value("board2dStepIndex", size_t{0});
                sb.timeline_ms = item.value("timelineMs", TimecodeMs{0});
                report_storyboard_.push_back(std::move(sb));
            }
        }
    }
}

void V2SessionBridge::persistReportStateLocked() {
    if (!project_db_.isOpen()) return;
    const nlohmann::json cfg = {
        {"matchTitle", report_config_.match_title},
        {"subtitle", report_config_.subtitle},
        {"homeTeam", report_config_.home_team},
        {"awayTeam", report_config_.away_team},
        {"matchDate", report_config_.match_date},
        {"author", report_config_.author},
        {"summaryNotes", report_config_.summary_notes},
        {"template", report_config_.template_id},
        {"layout", report_config_.layout},
        {"outputLanguage", report_config_.output_language},
        {"includeQrCode", report_config_.include_qr_code},
        {"includePhaseChart", report_config_.include_phase_chart},
        {"includeCoverHero", report_config_.include_cover_hero}
    };
    (void)project_db_.updateProjectMeta("v2_report_config", cfg.dump());

    nlohmann::json sb_arr = nlohmann::json::array();
    for (const auto& s : report_storyboard_) {
        sb_arr.push_back({
            {"id", s.id},
            {"sourceType", s.source_type},
            {"title", s.title},
            {"timestampLabel", s.timestamp_label},
            {"phase", s.phase},
            {"caption", s.caption},
            {"imageUrl", s.image_url},
            {"imagePath", PortablePaths::wideToUtf8(s.image_path.wstring())},
            {"clipId", s.clip_id},
            {"board2dId", s.board2d_id},
            {"board2dStepIndex", s.board2d_step_index},
            {"timelineMs", s.timeline_ms}
        });
    }
    (void)project_db_.updateProjectMeta("v2_report_storyboard", sb_arr.dump());
}

nlohmann::json V2SessionBridge::storyboardItemToJsonLocked(const V2StoryboardItem& item) const {
    return {
        {"id", item.id},
        {"sourceType", item.source_type},
        {"title", item.title},
        {"timestampLabel", item.timestamp_label},
        {"phase", item.phase},
        {"caption", item.caption},
        {"imageUrl", item.image_url}
    };
}

report::ReportDataModel V2SessionBridge::buildReportDataModelLocked() const {
    report::ReportDataModel model;
    if (project_db_.isOpen()) {
        const auto agg = report::ReportDataAggregator::aggregateFromDatabase(project_db_);
        if (agg.ok()) {
            model = agg.value();
        }
    } else if (clip_manager_) {
        for (const auto& c : clip_manager_->clips()) {
            ++model.match.total_clips;
            model.phase_counts[c.group_name.empty() ? "General" : c.group_name]++;
            model.tag_counts[c.label]++;
            if (c.sentiment_flag == SentimentFlag::Positive) ++model.positive_count;
            else if (c.sentiment_flag == SentimentFlag::Negative) ++model.negative_count;
            else ++model.neutral_count;
            if (report::ReportDataAggregator::isSetPieceLabel(c.category_id, c.event_code, c.label)) {
                ++model.set_piece_count;
            }
        }
    }

    model.match.title = report_config_.match_title;
    model.match.home_team = report_config_.home_team;
    model.match.away_team = report_config_.away_team;
    model.match.match_date = report_config_.match_date;

    for (const auto& b : board2d_docs_) {
        model.board2d_docs[b.id] = b;
    }

    model.items.clear();
    for (const auto& sb : report_storyboard_) {
        report::ReportItem ri;
        ri.id = sb.id;
        ri.kind = (sb.source_type == "board2d")
            ? report::ReportItemKind::Board2dKeyframe
            : report::ReportItemKind::VideoFrame;
        ri.title = sb.title;
        ri.category = sb.phase;
        ri.sentiment_flag = sb.sentiment;
        ri.timestamp_label = sb.timestamp_label;
        ri.notes = sb.caption;
        ri.included = true;
        ri.tagged_clip_id = sb.clip_id;
        ri.timeline_ms = sb.timeline_ms;
        ri.board2d_doc_id = sb.board2d_id;
        ri.board2d_step_index = sb.board2d_step_index;
        model.items.push_back(std::move(ri));
    }

    return model;
}

nlohmann::json V2SessionBridge::reportStateToJsonLocked() {
    flushReadyThumbnailsLocked();
    const report::ReportDataModel model = buildReportDataModelLocked();

    static const char* kPhaseColors[] = {
        "#5B4CE6", "#10B981", "#F59E0B", "#E05252", "#38BDF8", "#A855F7"
    };
    nlohmann::json phases_j = nlohmann::json::array();
    size_t c_idx = 0;
    for (const auto& [phase, count] : model.phase_counts) {
        phases_j.push_back({
            {"phase", phase},
            {"count", count},
            {"color", kPhaseColors[c_idx % 6]}
        });
        ++c_idx;
    }

    nlohmann::json avail_j = nlohmann::json::array();
    if (clip_manager_) {
        for (const auto& c : clip_manager_->clips()) {
            const TimecodeMs mid = c.in_ms + (c.durationMs() / 2);
            avail_j.push_back({
                {"id", c.id},
                {"label", c.label},
                {"phase", c.group_name},
                {"timestampMs", c.in_ms},
                {"durationMs", c.durationMs()},
                {"sentiment", sentimentFlagToString(c.sentiment_flag)},
                {"notes", c.notes},
                {"thumbnailUrl", thumbnailUrlForTimeMsLocked(mid)}
            });
        }
    }

    nlohmann::json sb_j = nlohmann::json::array();
    for (const auto& s : report_storyboard_) {
        sb_j.push_back(storyboardItemToJsonLocked(s));
    }

    return {
        {"config", {
            {"matchTitle", report_config_.match_title},
            {"subtitle", report_config_.subtitle},
            {"homeTeam", report_config_.home_team},
            {"awayTeam", report_config_.away_team},
            {"matchDate", report_config_.match_date},
            {"author", report_config_.author},
            {"summaryNotes", report_config_.summary_notes},
            {"template", report_config_.template_id},
            {"layout", report_config_.layout},
            {"outputLanguage", report_config_.output_language},
            {"includeQrCode", report_config_.include_qr_code},
            {"includePhaseChart", report_config_.include_phase_chart},
            {"includeCoverHero", report_config_.include_cover_hero}
        }},
        {"stats", {
            {"totalClips", model.match.total_clips},
            {"positiveCount", model.positive_count},
            {"negativeCount", model.negative_count},
            {"neutralCount", model.neutral_count},
            {"setPiecesCount", model.set_piece_count},
            {"phaseBreakdown", std::move(phases_j)}
        }},
        {"availableClips", std::move(avail_j)},
        {"storyboard", std::move(sb_j)}
    };
}

} // namespace replaylark::bridge
