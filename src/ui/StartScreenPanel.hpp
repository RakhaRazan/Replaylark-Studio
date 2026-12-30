#pragma once

#include "core/LocalizationManager.hpp"
#include "ui/ThemeManager.hpp"

#include <functional>
#include <string>
#include <vector>

namespace replaylark {

struct TourTargetRegistry;

struct StartScreenCallbacks {
    std::function<void()> on_try_interactive_demo;
    std::function<void()> on_import_video;
    std::function<void()> on_open_project;
    std::function<void(const std::string& project_dir_utf8)> on_open_recent_project;
    std::function<void(const std::string& project_dir_utf8)> on_remove_recent_project;
    std::function<void()> on_continue_empty_workspace;
};

// Full-canvas welcoming Start Screen rendered when no project/video is currently open.
class StartScreenPanel {
public:
    void render(
        float x,
        float y,
        float w,
        float h,
        const ThemeManager& theme,
        const LocalizationManager& i18n,
        const std::vector<std::string>& recent_projects,
        const StartScreenCallbacks& callbacks,
        TourTargetRegistry* tour_targets = nullptr
    ) const;
};

} // namespace replaylark
