#pragma once

#include "core/LocalizationManager.hpp"
#include "core/SettingsManager.hpp"
#include "ui/ThemeManager.hpp"

#include <imgui.h>

#include <functional>
#include <string>
#include <unordered_map>

namespace replaylark {

// Lightweight per-frame registry mapping semantic target keys to live ImGui screen rects.
struct TourTargetRegistry {
    struct Rect {
        ImVec2 min{};
        ImVec2 max{};
    };

    void beginFrame() { targets_.clear(); }
    void registerTarget(const std::string& key, const ImVec2& min_pos, const ImVec2& max_pos) {
        targets_[key] = Rect{min_pos, max_pos};
    }
    const Rect* find(const std::string& key) const {
        const auto it = targets_.find(key);
        return (it != targets_.end()) ? &it->second : nullptr;
    }

private:
    std::unordered_map<std::string, Rect> targets_;
};

struct GuidedTourCallbacks {
    std::function<void(int step_index)> on_show_me;
    std::function<void()> on_state_changed;
};

// Collapsible bottom-right 5-step self-ticking Guided Tour with non-blocking pulsing highlight ring.
class GuidedTourOverlay {
public:
    static constexpr int kStepCount = 5;
    static constexpr double kHighlightDurationSec = 4.0;

    void markStepDone(GuidedTourSettings& state, int step_index, bool& out_changed);
    void reopen(GuidedTourSettings& state);
    void triggerSpotlight(const std::string& target_key, const std::string& label);
    void clearSpotlight() noexcept { highlight_active_ = false; }

    void render(
        float viewport_w,
        float viewport_h,
        float status_bar_h,
        const ThemeManager& theme,
        const LocalizationManager& i18n,
        GuidedTourSettings& state,
        const TourTargetRegistry& targets,
        const GuidedTourCallbacks& callbacks
    );

private:
    bool highlight_active_ = false;
    bool highlight_armed_next_frame_ = false;
    std::string highlight_target_key_;
    std::string highlight_label_;
    double highlight_start_sec_ = 0.0;
};

} // namespace replaylark
