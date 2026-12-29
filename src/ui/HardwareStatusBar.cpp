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
    bool can_toggle_proxy,
    bool using_proxy,
    const std::function<void()>& on_toggle_proxy,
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

        char fps_buf[32] = {};
        std::snprintf(fps_buf, sizeof(fps_buf), "%.0f FPS  | ", static_cast<double>(fps));
        ImGui::TextColored(pal.muted, "%s", fps_buf);

        ImGui::SameLine(0.0f, 4.0f);
        if (can_toggle_proxy) {
            ImGui::PushStyleColor(ImGuiCol_Button, using_proxy ? pal.accent : pal.card);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, using_proxy ? pal.accent_hover : pal.card_hover);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.accent_active);
            ImGui::PushStyleColor(ImGuiCol_Text, using_proxy ? pal.accent_text : pal.ink);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f, 0.0f));
            const std::string pill = proxy_status + "##ProxyTogglePill";
            if (ImGui::SmallButton(pill.c_str()) && on_toggle_proxy) {
                on_toggle_proxy();
            }
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(4);
        } else {
            ImGui::TextColored(pal.muted, "%s", proxy_status.c_str());
        }

        ImGui::SameLine(0.0f, 8.0f);
        ImGui::TextColored(pal.muted, "|  %s", timecode_text.c_str());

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
