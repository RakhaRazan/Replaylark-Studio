#pragma once

#include "core/HardwareCapabilities.hpp"
#include "core/LocalizationManager.hpp"
#include "core/PortablePaths.hpp"
#include "core/SettingsManager.hpp"
#include "data/ProjectDatabase.hpp"
#include "tagging/CodingBoardModel.hpp"
#include "tagging/HotkeyRouter.hpp"
#include "ui/ThemeManager.hpp"

#include <filesystem>
#include <functional>
#include <string>

namespace replaylark {

class StudioSettingsModal {
public:
    void open();
    void close();
    bool isOpen() const noexcept { return is_open_; }
    void setActiveTab(int tab) noexcept { active_tab_ = (tab >= 0 && tab < 7) ? tab : 0; }

    void render(
        ThemeManager& theme,
        SettingsManager& settings_mgr,
        LocalizationManager& i18n,
        const HardwareCapabilities& hw,
        const PortablePaths& paths,
        const std::filesystem::path& active_proxy_path = {},
        const std::function<void()>& on_hardware_settings_changed = nullptr,
        CodingBoardModel* coding_board = nullptr,
        HotkeyRouter* hotkey_router = nullptr,
        ProjectDatabase* project_db = nullptr,
        const std::function<void()>& on_test_dual_screen = nullptr,
        const std::function<void()>& on_vision_settings_changed = nullptr,
        const std::function<void()>& on_unload_ai_models = nullptr,
        float current_fps = 0.0f,
        const std::string& active_decoder = {},
        bool is_dual_screen_open = false,
        const std::string& dual_screen_status = {},
        const std::function<void(const std::string&)>& on_toast = nullptr
    );

private:
    void renderTab01Appearance(ThemeManager& theme, StudioSettings& s, const LocalizationManager& i18n);
    void renderTab02Language(ThemeManager& theme, StudioSettings& s, LocalizationManager& i18n);
    void renderTab03Hardware(
        const ThemeManager& theme,
        StudioSettings& s,
        const LocalizationManager& i18n,
        const HardwareCapabilities& hw,
        const std::function<void()>& on_hardware_settings_changed
    );
    void renderTab04Vision(
        const ThemeManager& theme,
        StudioSettings& s,
        const LocalizationManager& i18n,
        const HardwareCapabilities& hw,
        const PortablePaths& paths,
        const std::function<void()>& on_vision_settings_changed,
        const std::function<void()>& on_unload_ai_models
    );
    void renderTab05Shortcuts(
        const ThemeManager& theme,
        SettingsManager& settings_mgr,
        const LocalizationManager& i18n,
        const PortablePaths& paths,
        CodingBoardModel* coding_board,
        HotkeyRouter* hotkey_router,
        ProjectDatabase* project_db
    );
    void renderTab06Storage(
        const ThemeManager& theme,
        StudioSettings& s,
        const LocalizationManager& i18n,
        const PortablePaths& paths,
        const std::filesystem::path& active_proxy_path,
        const std::function<void()>& on_test_dual_screen,
        bool is_dual_screen_open,
        const std::string& dual_screen_status,
        const std::function<void(const std::string&)>& on_toast
    );
    void renderTab07Diagnostics(
        const ThemeManager& theme,
        const LocalizationManager& i18n,
        const HardwareCapabilities& hw,
        const PortablePaths& paths,
        float current_fps,
        const std::string& active_decoder,
        const std::function<void(const std::string&)>& on_toast
    );
    void resetCurrentTab(ThemeManager& theme, StudioSettings& s, LocalizationManager& i18n);

    bool is_open_ = false;
    bool open_popup_requested_ = false;
    int active_tab_ = 0; // 0..6 -> 01..07
    uint64_t cached_disk_bytes_ = 0;
    bool cache_size_dirty_ = true;
    std::string cache_status_note_;
    std::string vision_status_note_;
    std::string rebinding_button_id_;
    std::string shortcuts_status_note_;
};

} // namespace replaylark
