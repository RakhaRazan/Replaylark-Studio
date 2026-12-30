#pragma once

#include "core/LocalizationManager.hpp"
#include "ui/ThemeManager.hpp"

#include <filesystem>
#include <functional>

namespace replaylark {

struct QuickStartCallbacks {
    std::function<void()> on_open_project;
    std::function<void()> on_import_video;
    std::function<void(bool)> on_dismissed_flag_changed;
};

class QuickStartModal {
public:
    void open(bool current_dont_show_again = false) noexcept;
    void close() noexcept;
    bool isOpen() const noexcept { return is_open_; }
    bool dontShowAgain() const noexcept { return dont_show_again_; }
    void setDontShowAgain(bool value) noexcept { dont_show_again_ = value; }

    void render(
        const ThemeManager& theme,
        const LocalizationManager& i18n,
        const std::filesystem::path& settings_path,
        const QuickStartCallbacks& callbacks
    );

    // Persists "hide_quick_start" inside settings.json using atomic write.
    static bool loadDismissedFlag(const std::filesystem::path& settings_path) noexcept;
    static void saveDismissedFlag(const std::filesystem::path& settings_path, bool dismissed) noexcept;

private:
    bool is_open_ = false;
    bool open_popup_requested_ = false;
    bool dont_show_again_ = false;
};

} // namespace replaylark
