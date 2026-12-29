#pragma once

#include "core/HardwareCapabilities.hpp"
#include "core/LocalizationManager.hpp"
#include "core/PortablePaths.hpp"
#include "core/SettingsManager.hpp"
#include "ui/ThemeManager.hpp"

#include <filesystem>
#include <functional>

namespace replaylark {

class StudioSettingsModal {
public:
    void open();
    void close();
    bool isOpen() const noexcept { return is_open_; }

    void render(
        ThemeManager& theme,
        SettingsManager& settings_mgr,
        LocalizationManager& i18n,
        const HardwareCapabilities& hw,
        const PortablePaths& paths,
        const std::filesystem::path& active_proxy_path = {},
        const std::function<void()>& on_hardware_settings_changed = nullptr
    );

private:
    void renderTab01Appearance(ThemeManager& theme, StudioSettings& s, const LocalizationManager& i18n);
    void renderTab02Language(ThemeManager& theme, StudioSettings& s, LocalizationManager& i18n);
    void renderTab03Hardware(
        const ThemeManager& theme,
        StudioSettings& s,
        const HardwareCapabilities& hw,
        const std::function<void()>& on_hardware_settings_changed
    );
    void renderTab04Vision(const ThemeManager& theme, StudioSettings& s);
    void renderTab05Shortcuts(const ThemeManager& theme, StudioSettings& s);
    void renderTab06Storage(
        const ThemeManager& theme,
        StudioSettings& s,
        const PortablePaths& paths,
        const std::filesystem::path& active_proxy_path
    );
    void resetCurrentTab(ThemeManager& theme, StudioSettings& s, LocalizationManager& i18n);

    bool is_open_ = false;
    bool open_popup_requested_ = false;
    int active_tab_ = 0; // 0..5 -> 01..06
    uint64_t cached_disk_bytes_ = 0;
    bool cache_size_dirty_ = true;
    std::string cache_status_note_;
};

} // namespace replaylark
