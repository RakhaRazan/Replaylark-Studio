#include "ui/DrawingToolbar.hpp"

#include <imgui.h>

#include <array>

namespace replaylark {

namespace {

void pushAccentBtn(const ThemePalette& pal) {
    ImGui::PushStyleColor(ImGuiCol_Button, pal.accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.accent_hover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.accent_active);
    ImGui::PushStyleColor(ImGuiCol_Text, pal.accent_text);
}

void popAccentBtn() {
    ImGui::PopStyleColor(4);
}

} // namespace

void DrawingToolbar::render(
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    telestration::DrawMode& active_mode,
    DrawingTool& active_tool,
    bool is_pitch_calibrated,
    bool is_calibrating,
    bool& turf_keying_enabled,
    int64_t active_clip_duration_ms,
    const DrawingToolbarCallbacks& callbacks
) {
    const ThemePalette& pal = theme.palette();
    constexpr float kBtnW = 38.0f;

    // 1. Drawing Mode Switcher: Static | Hybrid 3D | Dynamic 3D
    struct ModeItem {
        telestration::DrawMode mode;
        const char* glyph;
        const char* i18n_key;
    };
    static constexpr std::array<ModeItem, 3> kModes = {{
        {telestration::DrawMode::Static, "2D", "telestration.mode_static"},
        {telestration::DrawMode::Hybrid3D, "H3D", "telestration.mode_hybrid_3d"},
        {telestration::DrawMode::Dynamic3D, "D3D", "telestration.mode_dynamic_3d"}
    }};

    for (size_t i = 0; i < kModes.size(); ++i) {
        const bool is_active = (active_mode == kModes[i].mode);
        ImGui::PushID(static_cast<int>(100 + i));
        if (is_active) {
            pushAccentBtn(pal);
        }
        if (ImGui::Button(kModes[i].glyph, ImVec2(kBtnW, 24.0f))) {
            if (active_mode != kModes[i].mode) {
                active_mode = kModes[i].mode;
                if (active_mode == telestration::DrawMode::Dynamic3D &&
                    active_clip_duration_ms > kLongClipWarningMs) {
                    long_clip_banner_dismissed_ = false;
                }
                if (callbacks.on_mode_changed) {
                    callbacks.on_mode_changed(active_mode);
                }
            }
        }
        if (is_active) {
            popAccentBtn();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("%s", i18n.tr(kModes[i].i18n_key).c_str());
        }
        ImGui::PopID();
    }

    ImGui::Separator();

    // 2. Pitch Calibration Trigger (with green calibrated indicator dot) + Turf Keying toggle
    {
        if (is_calibrating) {
            pushAccentBtn(pal);
        }
        const ImVec2 btn_pos = ImGui::GetCursorScreenPos();
        if (ImGui::Button("CAL##CalibratePitchBtn", ImVec2(kBtnW, 26.0f))) {
            if (callbacks.on_toggle_calibration) {
                callbacks.on_toggle_calibration();
            }
        }
        if (is_calibrating) {
            popAccentBtn();
        }
        if (is_pitch_calibrated) {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->AddCircleFilled(
                ImVec2(btn_pos.x + kBtnW - 5.0f, btn_pos.y + 5.0f),
                3.5f,
                ThemePalette::toU32(pal.positive)
            );
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            const std::string tip = is_pitch_calibrated
                ? (i18n.tr("telestration.calibrate_pitch") + " (" + i18n.tr("telestration.calibrated_badge") + ")")
                : i18n.tr("telestration.calibrate_pitch");
            ImGui::SetTooltip("%s", tip.c_str());
        }
    }

    {
        if (turf_keying_enabled) {
            pushAccentBtn(pal);
        }
        if (ImGui::Button("TRF##TurfKeyBtn", ImVec2(kBtnW, 26.0f))) {
            turf_keying_enabled = !turf_keying_enabled;
            if (callbacks.on_toggle_turf_keying) {
                callbacks.on_toggle_turf_keying(turf_keying_enabled);
            }
        }
        if (turf_keying_enabled) {
            popAccentBtn();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip(
                "%s - %s",
                i18n.tr("toolbar.turf_keying").c_str(),
                i18n.tr("telestration.turf_keying_tooltip").c_str()
            );
        }
    }

    ImGui::Separator();

    // 3. Select/Move (V) + All 8 Graphic Tools
    struct ToolItem {
        DrawingTool tool;
        const char* glyph;
        const char* i18n_key;
        const char* shortcut;
    };
    static constexpr std::array<ToolItem, 9> kTools = {{
        {DrawingTool::Select, "V", "toolbar.tool_select", "V"},
        {DrawingTool::PlayerRing, "O", "toolbar.tool_player_ring", "1"},
        {DrawingTool::Spotlight, "S", "toolbar.tool_spotlight", "2"},
        {DrawingTool::ArrowPath, "->", "toolbar.tool_arrow_path", "3"},
        {DrawingTool::ZonePolygon, "[]", "toolbar.tool_zone_polygon", "4"},
        {DrawingTool::RulerMeasure, "M", "toolbar.tool_ruler_measure", "5"},
        {DrawingTool::OffsideLine, "|", "toolbar.tool_offside_line", "6"},
        {DrawingTool::ConnectedLine, "~", "toolbar.tool_connected_line", "7"},
        {DrawingTool::TextCallout, "T", "toolbar.tool_text_callout", "8"}
    }};

    for (size_t i = 0; i < kTools.size(); ++i) {
        const bool is_active = (active_tool == kTools[i].tool);
        ImGui::PushID(static_cast<int>(200 + i));
        if (is_active) {
            pushAccentBtn(pal);
        }
        if (ImGui::Button(kTools[i].glyph, ImVec2(kBtnW, 28.0f))) {
            active_tool = kTools[i].tool;
            if (callbacks.on_tool_changed) {
                callbacks.on_tool_changed(active_tool);
            }
        }
        if (is_active) {
            popAccentBtn();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip(
                "%s (%s)",
                i18n.tr(kTools[i].i18n_key).c_str(),
                kTools[i].shortcut
            );
        }
        ImGui::PopID();
    }
}

} // namespace replaylark
