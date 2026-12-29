#pragma once

#include "core/HardwareCapabilities.hpp"
#include "core/LocalizationManager.hpp"
#include "core/PortablePaths.hpp"
#include "core/SettingsManager.hpp"
#include "ui/ThemeManager.hpp"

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
        const PortablePaths& paths
    );

private:
    void renderTab01Appearance(ThemeManager& theme, StudioSettings& s, const LocalizationManager& i18n);
    void renderTab02Language(ThemeManager& theme, StudioSettings& s, LocalizationManager& i18n);
    void renderTab03Hardware(const ThemeManager& theme, StudioSettings& s, const HardwareCapabilities& hw);
    void renderTab04Vision(const ThemeManager& theme, StudioSettings& s);
    void renderTab05Shortcuts(const ThemeManager& theme, StudioSettings& s);
    void renderTab06Storage(const ThemeManager& theme, StudioSettings& s, const PortablePaths& paths);
    void resetCurrentTab(ThemeManager& theme, StudioSettings& s, LocalizationManager& i18n);

    bool is_open_ = false;
    bool open_popup_requested_ = false;
    int active_tab_ = 0; // 0..5 -> 01..06
};

} // namespace replaylark
