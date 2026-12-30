#pragma once

#include "bridge/RpcDispatcher.hpp"
#include "core/HardwareCapabilities.hpp"
#include "core/PortablePaths.hpp"
#include "core/SettingsManager.hpp"
#include "data/ProjectDatabase.hpp"
#include "telestration/SceneGraph.hpp"
#include "telestration/objects/MagnifierObject.hpp"
#include "timeline/SequenceModel.hpp"

#include <Windows.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace replaylark::bridge {

struct V2DisplayInfo {
    int index = 0;
    std::string name;
    std::string device_name;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    bool is_primary = false;
};

struct V2HostCallbacks {
    std::function<HWND()> get_host_hwnd;
    std::function<std::string()> get_viewport_mode;
    std::function<std::string()> get_webview2_version;
    std::function<double()> get_live_fps;
    std::function<bool()> is_force_cpu;
    std::function<bool()> toggle_presenter;
    std::function<nlohmann::json()> get_presenter_state;
};

struct ActiveProjectSummary {
    std::string id;
    std::string name;
    std::string project_dir;
    std::string db_path;
    std::string media_path;
    std::string media_name;
    int media_width = 0;
    int media_height = 0;
    int64_t duration_ms = 0;
    double fps = 0.0;
    int clip_count = 0;
    bool is_demo = false;
};

// Owns and exposes ReplaylarkCoreLib services (SettingsManager, ProjectDatabase,
// PortablePaths, HardwareCapabilities, MediaProbe, Win32 dialogs & displays) over JSON-RPC.
class V2SessionBridge {
public:
    V2SessionBridge(
        const PortablePaths& paths,
        const HardwareCapabilities& hw_caps,
        V2HostCallbacks host_callbacks
    );
    ~V2SessionBridge();

    V2SessionBridge(const V2SessionBridge&) = delete;
    V2SessionBridge& operator=(const V2SessionBridge&) = delete;

    // Registers all Phase 1 system.*, settings.*, project.*, media.*, presenter.* RPC handlers.
    void registerMethods(RpcDispatcher& dispatcher);

    // Static Win32 monitor enumeration helper.
    static std::vector<V2DisplayInfo> enumerateDisplays();

    // Accessors for headless tests or host inspection.
    const StudioSettings& settings() const noexcept { return settings_mgr_.settings(); }
    nlohmann::json settingsToJson() const;

private:
    void applySettingsFromJson(const nlohmann::json& j);
    nlohmann::json activeProjectToJson() const;
    nlohmann::json recentProjectsToJson() const;
    nlohmann::json broadcastVisualsToJson() const;
    void loadBroadcastVisualsFromDbLocked();
    void persistBroadcastVisualsToDbLocked();

    RpcResult openProjectInternal(const std::filesystem::path& db_or_dir_path);
    RpcResult createProjectInternal(
        const std::string& title,
        const std::filesystem::path& video_path
    );
    RpcResult openDemo3DInternal();

    static std::optional<std::filesystem::path> showWin32OpenFileDialog(
        HWND owner,
        const wchar_t* title,
        const wchar_t* filter_label,
        const wchar_t* filter_spec
    );

    const PortablePaths& paths_;
    HardwareCapabilities hw_caps_;
    V2HostCallbacks host_cb_;

    mutable std::mutex mutex_;
    SettingsManager settings_mgr_;
    ProjectDatabase project_db_;
    std::optional<ActiveProjectSummary> active_project_;
    std::string ui_density_ = "comfortable"; // "compact" | "comfortable"

    // Phase 2A broadcast visuals state exposed via visuals.* JSON-RPC methods.
    telestration::SceneDimmingParams dimming_state_;
    std::vector<telestration::MagnifierObject> magnifiers_state_;
    std::unordered_map<std::string, std::pair<timeline::TransitionSpec, timeline::TransitionSpec>> transitions_state_;
    std::vector<timeline::LowerThirdSpec> lower_thirds_state_;
    timeline::ProjectWatermark watermark_state_;
};

} // namespace replaylark::bridge
