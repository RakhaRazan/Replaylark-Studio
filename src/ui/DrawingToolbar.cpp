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

// Secondary toggle active state: crisp 1 px accent border without competing solid accent fill.
void pushSecondaryToggleActive(const ThemePalette& pal) {
    ImGui::PushStyleColor(ImGuiCol_Button, pal.bg_control_hover);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.bg_control_hover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.bg_control);
    ImGui::PushStyleColor(ImGuiCol_Text, pal.accent);
    ImGui::PushStyleColor(ImGuiCol_Border, pal.accent);
}

void popSecondaryToggleActive() {
    ImGui::PopStyleColor(5);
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
    const DrawingToolbarCallbacks& callbacks,
    bool has_video
) {
    const ThemePalette& pal = theme.palette();
    const UiMetrics& m = theme.metrics();
    const float btn_w = std::max(32.0f, ImGui::GetContentRegionAvail().x);
    const float btn_h = m.control_h;

    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(m.sp_4, m.sp_4));

    // Group 1: Display Mode (Static 2D | Hybrid 3D | Dynamic 3D) - Lucide 16 px icons
    struct ModeItem {
        telestration::DrawMode mode;
        const char* icon;
        const char* i18n_key;
        const char* desc_key;
    };
    static constexpr std::array<ModeItem, 3> kModes = {{
        {telestration::DrawMode::Static,    icons::kSquare, "telestration.mode_static",     "tooltips.mode_static_desc"},
        {telestration::DrawMode::Hybrid3D,  icons::kBox,    "telestration.mode_hybrid_3d",  "tooltips.mode_hybrid_3d_desc"},
        {telestration::DrawMode::Dynamic3D, icons::kOrbit,  "telestration.mode_dynamic_3d", "tooltips.mode_dynamic_3d_desc"}
    }};

    for (size_t i = 0; i < kModes.size(); ++i) {
        const bool is_active = (active_mode == kModes[i].mode);
        ImGui::PushID(static_cast<int>(100 + i));
        if (is_active) {
            pushSolidAccentBtn(pal);
        }
        if (ImGui::Button(kModes[i].icon, ImVec2(btn_w, btn_h))) {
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
            popSolidAccentBtn();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::BeginTooltip();
            ImGui::PushTextWrapPos(290.0f);
            ImGui::TextColored(pal.text_primary, "%s", i18n.tr(kModes[i].i18n_key).c_str());
            ImGui::TextColored(pal.text_secondary, "%s", i18n.tr(kModes[i].desc_key).c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
        ImGui::PopID();
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // Group 2: Calibration & Turf Keying (secondary toggles: 1 px accent border when active)
    {
        if (is_calibrating) {
            pushSecondaryToggleActive(pal);
        }
        const ImVec2 btn_pos = ImGui::GetCursorScreenPos();
        const std::string cal_lbl = std::string(icons::kCrosshair) + "##CalibratePitchBtn";
        ImGui::BeginDisabled(!has_video);
        if (ImGui::Button(cal_lbl.c_str(), ImVec2(btn_w, btn_h))) {
            if (callbacks.on_toggle_calibration) {
                callbacks.on_toggle_calibration();
            }
        }
        ImGui::EndDisabled();
        if (is_calibrating) {
            popSecondaryToggleActive();
        }
        if (is_pitch_calibrated) {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->AddCircleFilled(
                ImVec2(btn_pos.x + btn_w - 5.0f, btn_pos.y + 5.0f),
                3.5f,
                ThemePalette::toU32(pal.semantic_positive)
            );
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            if (!has_video) {
                ImGui::SetTooltip("%s", i18n.tr("tooltips.import_video_first").c_str());
            } else {
                const std::string tip = is_pitch_calibrated
                    ? (i18n.tr("telestration.calibrate_pitch") + " (" + i18n.tr("telestration.calibrated_badge") + ")")
                    : i18n.tr("telestration.calibrate_pitch");
                ImGui::BeginTooltip();
                ImGui::PushTextWrapPos(290.0f);
                ImGui::TextColored(pal.text_primary, "%s", tip.c_str());
                ImGui::TextColored(pal.text_secondary, "%s", i18n.tr("tooltips.calibrate_pitch_desc").c_str());
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
        }
    }

    {
        if (turf_keying_enabled) {
            pushSecondaryToggleActive(pal);
        }
        const std::string trf_lbl = std::string(icons::kLayers) + "##TurfKeyBtn";
        ImGui::BeginDisabled(!has_video);
        if (ImGui::Button(trf_lbl.c_str(), ImVec2(btn_w, btn_h))) {
            turf_keying_enabled = !turf_keying_enabled;
            if (callbacks.on_toggle_turf_keying) {
                callbacks.on_toggle_turf_keying(turf_keying_enabled);
            }
        }
        ImGui::EndDisabled();
        if (turf_keying_enabled) {
            popSecondaryToggleActive();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
            if (!has_video) {
                ImGui::SetTooltip("%s", i18n.tr("tooltips.import_video_first").c_str());
            } else {
                ImGui::BeginTooltip();
                ImGui::PushTextWrapPos(290.0f);
                ImGui::TextColored(pal.text_primary, "%s", i18n.tr("toolbar.turf_keying").c_str());
                ImGui::TextColored(pal.text_secondary, "%s", i18n.tr("telestration.turf_keying_tooltip").c_str());
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // Group 3: Select/Move (V) + 8 Drawing Tools (only active tool receives solid accent fill)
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
