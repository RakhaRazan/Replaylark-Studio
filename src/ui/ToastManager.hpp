#pragma once

#include "ui/ThemeManager.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace replaylark {

enum class ToastKind : int {
    Info = 0,
    Success = 1,
    Warning = 2,
    Error = 3
};

struct ToastAction {
    std::string label;
    std::function<void()> callback;
};

// Lightweight, theme-aware bottom-right Toast overlay.
// Renders on ImGui::GetForegroundDrawList() so toasts always appear above all
// panels and modals without stealing keyboard or mouse focus.
class ToastManager {
public:
    static constexpr size_t kMaxVisible = 3;
    static constexpr double kDefaultDurationSec = 3.0;
    static constexpr double kFadeOutSec = 0.45;
    static constexpr double kSlideInSec = 0.14;

    void push(
        const std::string& message,
        ToastKind kind = ToastKind::Info,
        double duration_sec = kDefaultDurationSec,
        std::optional<ToastAction> action = std::nullopt
    );

    void info(const std::string& message, std::optional<ToastAction> action = std::nullopt) {
        push(message, ToastKind::Info, kDefaultDurationSec, std::move(action));
    }

    void success(const std::string& message, std::optional<ToastAction> action = std::nullopt) {
        push(message, ToastKind::Success, kDefaultDurationSec, std::move(action));
    }

    void warning(const std::string& message, std::optional<ToastAction> action = std::nullopt) {
        push(message, ToastKind::Warning, kDefaultDurationSec + 0.5, std::move(action));
    }

    void error(const std::string& message, std::optional<ToastAction> action = std::nullopt) {
        push(message, ToastKind::Error, kDefaultDurationSec + 1.0, std::move(action));
    }

    void clear() noexcept { entries_.clear(); }
    bool empty() const noexcept { return entries_.empty(); }
    size_t count() const noexcept { return entries_.size(); }

    void render(
        const ThemeManager& theme,
        float viewport_w,
        float viewport_h,
        float bottom_margin_px
    );

private:
    struct ToastEntry {
        uint64_t id = 0;
        std::string message;
        ToastKind kind = ToastKind::Info;
        double created_time_sec = -1.0;
        double duration_sec = kDefaultDurationSec;
        double remaining_sec = kDefaultDurationSec;
        std::optional<ToastAction> action;
    };

    uint64_t next_id_ = 1;
    double last_frame_time_sec_ = -1.0;
    std::vector<ToastEntry> entries_;
};

} // namespace replaylark
