#include "ui/HardwareStatusBar.hpp"

#include <windows.h>
#include <psapi.h>

#include <imgui.h>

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
    const HardwareCapabilities& /*hw*/,
    float /*fps*/,
    const std::string& proxy_status,
    bool can_toggle_proxy,
    bool using_proxy,
    const std::function<void()>& on_toggle_proxy,
    const std::string& timecode_text,
    const std::string& /*active_decoder*/,
    float window_width,
    float y_pos
) const {
    const ThemePalette& pal = theme.palette();
    const UiMetrics& m = theme.metrics();
    const float bar_h = Ui::StatusBarHeight(theme);
    const float inset_x = std::max(12.0f, m.topbar_inset_x);

    ImGui::SetNextWindowPos(ImVec2(0.0f, y_pos));
    ImGui::SetNextWindowSize(ImVec2(window_width, bar_h));

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(inset_x, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, pal.bg_panel);

    constexpr ImGuiWindowFlags kFlags =
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse |
        ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoBringToFrontOnFocus;

    const bool open = ImGui::Begin("##HardwareStatusBar", nullptr, kFlags);
    ImGui::PopStyleVar(3);

    if (open) {
        // Top hairline divider
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddLine(
            ImVec2(0.0f, y_pos),
            ImVec2(window_width, y_pos),
            ThemePalette::toU32(pal.border),
            1.0f
        );

        ImGui::PushFont(theme.fontCaption());
        const float text_h = ImGui::GetTextLineHeight();
        const float text_y = std::floor((bar_h - text_h) * 0.5f);

        // Left: Tabular timecode with breathable left inset
        ImGui::SetCursorPos(ImVec2(inset_x, text_y));
        ImGui::TextColored(pal.text_secondary, "%s", timecode_text.c_str());

        // Right: Proxy status (clickable rounded pill when proxy is ready)
        if (can_toggle_proxy) {
            const float pill_h = std::max(20.0f, bar_h - 8.0f);
            const float pill_w = ImGui::CalcTextSize(proxy_status.c_str()).x + m.sp_16;
            ImGui::SetCursorPos(ImVec2(window_width - inset_x - pill_w, std::floor((bar_h - pill_h) * 0.5f)));
            ImGui::PushStyleColor(ImGuiCol_Button, using_proxy ? pal.accent : pal.bg_card);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, using_proxy ? pal.accent_hover : pal.bg_control_hover);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.accent_active);
            ImGui::PushStyleColor(ImGuiCol_Text, using_proxy ? pal.accent_text : pal.text_primary);
            ImGui::PushStyleColor(ImGuiCol_Border, using_proxy ? pal.accent : pal.border);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(m.sp_8, 0.0f));
            const std::string pill = proxy_status + "##ProxyTogglePill";
            if (ImGui::Button(pill.c_str(), ImVec2(pill_w, pill_h)) && on_toggle_proxy) {
                on_toggle_proxy();
            }
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(5);
        } else {
            const float proxy_w = ImGui::CalcTextSize(proxy_status.c_str()).x;
            ImGui::SetCursorPos(ImVec2(window_width - inset_x - proxy_w, text_y));
            ImGui::TextColored(pal.text_secondary, "%s", proxy_status.c_str());
        }

        ImGui::PopFont();
    }
    ImGui::End();

    ImGui::PopStyleColor();
}

} // namespace replaylark
