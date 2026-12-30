#include "ui/DrawingToolbar.hpp"
#include "ui/IconsLucide.hpp"

#include <imgui.h>

#include <array>

namespace replaylark {

namespace {

void pushSolidAccentBtn(const ThemePalette& pal) {
    ImGui::PushStyleColor(ImGuiCol_Button, pal.accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.accent_hover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.accent_active);
    ImGui::PushStyleColor(ImGuiCol_Text, pal.accent_text);
    ImGui::PushStyleColor(ImGuiCol_Border, pal.accent);
}

void popSolidAccentBtn() {
    ImGui::PopStyleColor(5);
}

} // namespace

void DrawingToolbar::render(
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    telestration::DrawMode& /*active_mode*/,
    DrawingTool& active_tool,
    bool /*is_pitch_calibrated*/,
    bool /*is_calibrating*/,
    bool& /*turf_keying_enabled*/,
    int64_t /*active_clip_duration_ms*/,
    const DrawingToolbarCallbacks& callbacks,
    bool has_video
) {
    const ThemePalette& pal = theme.palette();
    const UiMetrics& m = theme.metrics();
    const float btn_w = std::max(32.0f, ImGui::GetContentRegionAvail().x);
    const float btn_h = m.control_h;

    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(m.sp_4, m.sp_4));

    // Left tool rail strictly dedicated to Select (V) + 8 Drawing Tools (1..8).
    // Pitch Mode (2D Overlay | 3D Pitch | 3D Tracked), Calibration, and Turf Keying
    // live in the centered Editor Viewport Header strip.
    struct ToolItem {
        DrawingTool tool;
        const char* icon;
        const char* i18n_key;
        const char* desc_key;
        const char* shortcut;
    };
    static constexpr std::array<ToolItem, 9> kTools = {{
        {DrawingTool::Select,        icons::kMousePointer2,     "toolbar.tool_select",         "tooltips.tool_select_desc",         "V"},
        {DrawingTool::PlayerRing,    icons::kCircleDot,         "toolbar.tool_player_ring",    "tooltips.tool_player_ring_desc",    "1"},
        {DrawingTool::Spotlight,     icons::kSun,               "toolbar.tool_spotlight",      "tooltips.tool_spotlight_desc",      "2"},
        {DrawingTool::ArrowPath,     icons::kArrowUpRight,      "toolbar.tool_arrow_path",     "tooltips.tool_arrow_path_desc",     "3"},
        {DrawingTool::ZonePolygon,   icons::kPentagon,          "toolbar.tool_zone_polygon",   "tooltips.tool_zone_polygon_desc",   "4"},
        {DrawingTool::RulerMeasure,  icons::kRuler,             "toolbar.tool_ruler_measure",  "tooltips.tool_ruler_measure_desc",  "5"},
        {DrawingTool::OffsideLine,   icons::kSeparatorVertical, "toolbar.tool_offside_line",   "tooltips.tool_offside_line_desc",   "6"},
        {DrawingTool::ConnectedLine, icons::kSpline,            "toolbar.tool_connected_line", "tooltips.tool_connected_line_desc", "7"},
        {DrawingTool::TextCallout,   icons::kType,              "toolbar.tool_text_callout",   "tooltips.tool_text_callout_desc",   "8"}
    }};

    for (size_t i = 0; i < kTools.size(); ++i) {
        const bool is_active = (active_tool == kTools[i].tool);
        const bool disabled = (!has_video && kTools[i].tool != DrawingTool::Select);
        ImGui::PushID(static_cast<int>(200 + i));
        if (is_active) {
            pushSolidAccentBtn(pal);
        }
        ImGui::BeginDisabled(disabled);
        if (ImGui::Button(kTools[i].icon, ImVec2(btn_w, btn_h))) {
            active_tool = kTools[i].tool;
            if (callbacks.on_tool_changed) {
                callbacks.on_tool_changed(active_tool);
            }
        }
        ImGui::EndDisabled();
        if (is_active) {
            popSolidAccentBtn();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            if (disabled) {
                ImGui::SetTooltip("%s", i18n.tr("tooltips.import_video_first").c_str());
            } else {
                ImGui::BeginTooltip();
                ImGui::PushTextWrapPos(290.0f);
                ImGui::TextColored(pal.text_primary, "%s (%s)", i18n.tr(kTools[i].i18n_key).c_str(), kTools[i].shortcut);
                ImGui::TextColored(pal.text_secondary, "%s", i18n.tr(kTools[i].desc_key).c_str());
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
        }
        ImGui::PopID();
    }

    ImGui::PopStyleVar(2);
}

} // namespace replaylark
