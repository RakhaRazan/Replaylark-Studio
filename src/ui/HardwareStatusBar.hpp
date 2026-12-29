#pragma once

#include "core/HardwareCapabilities.hpp"
#include "ui/ThemeManager.hpp"

#include <functional>
#include <string>

namespace replaylark {

class HardwareStatusBar {
public:
    static constexpr float kHeightPx = 24.0f;

    void render(
        const ThemeManager& theme,
        const HardwareCapabilities& hw,
        float fps,
        const std::string& proxy_status,
        bool can_toggle_proxy,
        bool using_proxy,
        const std::function<void()>& on_toggle_proxy,
        const std::string& timecode_text,
        const std::string& active_decoder,
        float window_width,
        float y_pos
    ) const;

private:
    static uint64_t queryProcessWorkingSetMb() noexcept;
};

} // namespace replaylark
