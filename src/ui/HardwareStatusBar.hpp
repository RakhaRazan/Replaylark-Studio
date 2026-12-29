#pragma once

#include "core/HardwareCapabilities.hpp"
#include "ui/ThemeManager.hpp"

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
        const std::string& timecode_text,
        const std::string& active_decoder,
        float window_width,
        float y_pos
    ) const;

private:
    static uint64_t queryProcessWorkingSetMb() noexcept;
};

} // namespace replaylark
