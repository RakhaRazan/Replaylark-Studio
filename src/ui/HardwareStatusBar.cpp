#include "ui/HardwareStatusBar.hpp"

#include <windows.h>
#include <psapi.h>

#include <imgui.h>

#include <cstdio>

namespace replaylark {

uint64_t HardwareStatusBar::queryProcessWorkingSetMb() noexcept {
    PROCESS_MEMORY_COUNTERS pmc{};
    pmc.cb = sizeof(pmc);
    if (::GetProcessMemoryInfo(::GetCurrentProcess(), &pmc, sizeof(pmc))) {
        return static_cast<uint64_t>(pmc.WorkingSetSize) / (1024ull * 1024ull);
    }
    return 0;
}

void HardwareStatusBar::render(
    const ThemeManager& theme,
    const HardwareCapabilities& hw,
    float fps,
    const std::string& proxy_status,
    const std::string& timecode_text,
    const std::string& active_decoder,
    float window_width,
    float y_pos
) const {
    const ThemePalette& pal = theme.palette();

    ImGui::SetNextWindowPos(ImVec2(0.0f, y_pos));
    ImGui::SetNextWindowSize(ImVec2(window_width, kHeightPx));

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 3.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, pal.panel);

    constexpr ImGuiWindowFlags kFlags =
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoBringToFrontOnFocus;

    if (ImGui::Begin("##HardwareStatusBar", nullptr, kFlags)) {
        // Top hairline divider
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddLine(
            ImVec2(0.0f, y_pos),
            ImVec2(window_width, y_pos),
            ThemePalette::toU32(pal.hairline),
            1.0f
        );

        ImGui::PushFont(theme.fontMono());

        char left_buf[160] = {};
        std::snprintf(
            left_buf,
            sizeof(left_buf),
            "%.0f FPS  |  %s  |  %s",
            static_cast<double>(fps),
            proxy_status.c_str(),
            timecode_text.c_str()
        );
        ImGui::TextColored(pal.muted, "%s", left_buf);

        const std::string& dec_label = active_decoder.empty()
            ? hw.defaults.decoder_mode
            : active_decoder;
        const uint64_t ram_mb = queryProcessWorkingSetMb();
        char right_buf[256] = {};
        std::snprintf(
            right_buf,
            sizeof(right_buf),
            "Tier %d  |  %s  |  %s  |  RAM %llu MB",
            static_cast<int>(hw.tier),
            hw.selected_gpu.name.c_str(),
            dec_label.c_str(),
            static_cast<unsigned long long>(ram_mb)
        );

        const float right_w = ImGui::CalcTextSize(right_buf).x;
        const float cursor_x = window_width - right_w - 12.0f;
        if (cursor_x > ImGui::GetCursorPosX() + 16.0f) {
            ImGui::SameLine(cursor_x);
            ImGui::TextColored(pal.muted, "%s", right_buf);
        }

        ImGui::PopFont();
    }
    ImGui::End();

    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
}

} // namespace replaylark
