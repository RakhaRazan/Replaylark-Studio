#include "ui/GuidedTourOverlay.hpp"
#include "ui/IconsLucide.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace replaylark {

void GuidedTourOverlay::markStepDone(GuidedTourSettings& state, int step_index, bool& out_changed) {
    if (step_index < 0 || step_index >= kStepCount) {
        return;
    }
    if (!state.steps_done[static_cast<size_t>(step_index)]) {
        state.steps_done[static_cast<size_t>(step_index)] = true;
        out_changed = true;
    }
}

void GuidedTourOverlay::reopen(GuidedTourSettings& state) {
    state.visible = true;
    state.dismissed = false;
    state.collapsed = false;
}

void GuidedTourOverlay::triggerSpotlight(const std::string& target_key, const std::string& label) {
    highlight_active_ = true;
    highlight_armed_next_frame_ = true;
    highlight_target_key_ = target_key;
    highlight_label_ = label;
    highlight_start_sec_ = ImGui::GetTime();
}

void GuidedTourOverlay::render(
    float viewport_w,
    float viewport_h,
    float status_bar_h,
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    GuidedTourSettings& state,
    const TourTargetRegistry& targets,
    const GuidedTourCallbacks& callbacks
) {
    const ThemePalette& pal = theme.palette();
    const UiMetrics& m = theme.metrics();
    const float s = theme.dpiScale();

    // 1. Render non-blocking pulsing highlight ring on ForegroundDrawList if active.
    if (highlight_active_) {
        const double elapsed = ImGui::GetTime() - highlight_start_sec_;
        const bool user_dismissed =
            (!highlight_armed_next_frame_ && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) ||
            ImGui::IsKeyPressed(ImGuiKey_Escape, false);
        highlight_armed_next_frame_ = false;

        if (elapsed >= kHighlightDurationSec || user_dismissed) {
            highlight_active_ = false;
        } else if (const auto* rect = targets.find(highlight_target_key_)) {
            ImDrawList* fg = ImGui::GetForegroundDrawList();
            const float pulse = 0.5f + 0.5f * std::sin(static_cast<float>(elapsed) * 6.0f);
            const float expand = std::round((4.0f + pulse * 5.0f) * s);
            const ImVec2 p0(rect->min.x - expand, rect->min.y - expand);
            const ImVec2 p1(rect->max.x + expand, rect->max.y + expand);

            ImVec4 glow = pal.accent;
            glow.w = 0.20f + 0.18f * pulse;
            fg->AddRect(
                ImVec2(p0.x - 3.0f, p0.y - 3.0f),
                ImVec2(p1.x + 3.0f, p1.y + 3.0f),
                ThemePalette::toU32(glow),
                m.radius_panel + 3.0f,
                0,
                5.0f
            );

            ImVec4 ring = pal.accent;
            ring.w = 0.85f + 0.15f * pulse;
            fg->AddRect(p0, p1, ThemePalette::toU32(ring), m.radius_panel, 0, 2.4f);

            if (!highlight_label_.empty()) {
                const ImVec2 tsz = ImGui::CalcTextSize(highlight_label_.c_str());
                const float pad_x = std::round(10.0f * s);
                const float pad_y = std::round(6.0f * s);
                const float pill_w = tsz.x + pad_x * 2.0f;
                const float pill_h = tsz.y + pad_y * 2.0f;
                const float cx = (p0.x + p1.x) * 0.5f;
                float lx = std::clamp(cx - pill_w * 0.5f, 12.0f, std::max(12.0f, viewport_w - pill_w - 12.0f));
                float ly = p0.y - pill_h - std::round(10.0f * s);
                bool placed_above = true;
                if (ly < 12.0f) {
                    ly = p1.y + std::round(10.0f * s);
                    placed_above = false;
                }
                const ImVec2 lmin(lx, ly);
                const ImVec2 lmax(lx + pill_w, ly + pill_h);
                fg->AddRectFilled(lmin, lmax, ThemePalette::toU32(pal.accent), m.radius_control);
                fg->AddText(ImVec2(lmin.x + pad_x, lmin.y + pad_y), ThemePalette::toU32(pal.accent_text), highlight_label_.c_str());

                // Small triangle pointer toward highlighted control
                const float ax = std::clamp(cx, lmin.x + 12.0f, lmax.x - 12.0f);
                if (placed_above) {
                    fg->AddTriangleFilled(
                        ImVec2(ax - 6.0f, lmax.y),
                        ImVec2(ax + 6.0f, lmax.y),
                        ImVec2(ax, lmax.y + 6.0f),
                        ThemePalette::toU32(pal.accent)
                    );
                } else {
                    fg->AddTriangleFilled(
                        ImVec2(ax - 6.0f, lmin.y),
                        ImVec2(ax + 6.0f, lmin.y),
                        ImVec2(ax, lmin.y - 6.0f),
                        ThemePalette::toU32(pal.accent)
                    );
                }
            }
        }
    }

    if (!state.visible || state.dismissed) {
        return;
    }

    const int done_cnt = state.completedCount();
    const float margin = std::round(14.0f * s);
    const float bottom_y = viewport_h - status_bar_h - margin;

    constexpr ImGuiWindowFlags kTourFlags =
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse |
        ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoFocusOnAppearing;

    // 2. Collapsed compact pill mode
    if (state.collapsed) {
        char pill_buf[96] = {};
        std::snprintf(
            pill_buf,
            sizeof(pill_buf),
            "%s (%d/%d)",
            i18n.tr("guided_tour.title").c_str(),
            done_cnt,
            kStepCount
        );
        const std::string pill_txt(pill_buf);
        const float pill_h = std::round(32.0f * s);
        const float pill_w = ImGui::CalcTextSize(pill_txt.c_str()).x + std::round(44.0f * s);

        ImGui::SetNextWindowPos(ImVec2(viewport_w - pill_w - margin, bottom_y - pill_h), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(pill_w, pill_h), ImGuiCond_Always);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, pal.bg_elevated);
        ImGui::PushStyleColor(ImGuiCol_Border, pal.accent);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, pill_h * 0.5f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.sp_12, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);

        if (ImGui::Begin("##GuidedTourPill", nullptr, kTourFlags)) {
            const float ty = (pill_h - ImGui::GetTextLineHeight()) * 0.5f;
            ImGui::SetCursorPosY(ty);
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_Text, pal.text_primary);
            if (ImGui::Button((pill_txt + "##ExpandTour").c_str(), ImVec2(pill_w - m.sp_24, ImGui::GetTextLineHeight()))) {
                state.collapsed = false;
                if (callbacks.on_state_changed) {
                    callbacks.on_state_changed();
                }
            }
            ImGui::PopStyleColor(4);
        }
        ImGui::End();
        ImGui::PopStyleVar(3);
        ImGui::PopStyleColor(2);
        return;
    }

    // 3. Expanded 320 px floating checklist card
    const float card_w = std::round(320.0f * s);
    const float row_h = std::round(32.0f * s);
    const float card_h = std::round(76.0f * s) + row_h * static_cast<float>(kStepCount);

    ImGui::SetNextWindowPos(ImVec2(viewport_w - card_w - margin, bottom_y - card_h), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(card_w, card_h), ImGuiCond_Always);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, pal.bg_elevated);
    ImGui::PushStyleColor(ImGuiCol_Border, pal.border);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, m.radius_panel);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.sp_12, m.sp_12));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);

    if (ImGui::Begin("##GuidedTourCard", nullptr, kTourFlags)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float inner_w = ImGui::GetContentRegionAvail().x;
        const float hdr_y = ImGui::GetCursorPosY();
        const float icon_sz = std::round(22.0f * s);

        ImGui::PushFont(theme.fontPanelTitle());
        ImGui::TextColored(pal.text_primary, "%s (%d/%d)", i18n.tr("guided_tour.title").c_str(), done_cnt, kStepCount);
        ImGui::PopFont();

        // Collapse (-) and Dismiss (x) buttons on right
        ImGui::SetCursorPos(ImVec2(ImGui::GetWindowContentRegionMax().x - icon_sz * 2.0f - 4.0f, hdr_y - 2.0f));
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.bg_control_hover);
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        if (Ui::IconButton("-##CollapseTour", theme, icon_sz)) {
            state.collapsed = true;
            if (callbacks.on_state_changed) {
                callbacks.on_state_changed();
            }
        }
        ImGui::SameLine(0.0f, 4.0f);
        if (Ui::IconButton((std::string(icons::kX) + "##DismissTour").c_str(), theme, icon_sz)) {
            state.dismissed = true;
            state.visible = false;
            highlight_active_ = false;
            if (callbacks.on_state_changed) {
                callbacks.on_state_changed();
            }
        }
        ImGui::PopStyleColor(3);

        // Progress bar
        ImGui::Dummy(ImVec2(0.0f, m.sp_4));
        const ImVec2 pb_pos = ImGui::GetCursorScreenPos();
        const float pb_h = std::round(4.0f * s);
        dl->AddRectFilled(pb_pos, ImVec2(pb_pos.x + inner_w, pb_pos.y + pb_h), ThemePalette::toU32(pal.bg_control), 2.0f);
        const float frac = static_cast<float>(done_cnt) / static_cast<float>(kStepCount);
        if (frac > 0.0f) {
            dl->AddRectFilled(
                pb_pos,
                ImVec2(pb_pos.x + inner_w * frac, pb_pos.y + pb_h),
                ThemePalette::toU32(done_cnt == kStepCount ? pal.semantic_positive : pal.accent),
                2.0f
            );
        }
        ImGui::Dummy(ImVec2(0.0f, pb_h + m.sp_8));

        static constexpr std::array<const char*, kStepCount> kStepKeys = {{
            "guided_tour.step1",
            "guided_tour.step2",
            "guided_tour.step3",
            "guided_tour.step4",
            "guided_tour.step5"
        }};

        const std::string show_lbl = i18n.tr("guided_tour.show_me");
        const float show_w = std::max(std::round(64.0f * s), ImGui::CalcTextSize(show_lbl.c_str()).x + m.sp_12);
        const float show_h = std::round(22.0f * s);

        for (int i = 0; i < kStepCount; ++i) {
            const bool done = state.steps_done[static_cast<size_t>(i)];
            const ImVec2 rpos = ImGui::GetCursorScreenPos();
            const float cy = rpos.y + row_h * 0.5f;
            const float chk_r = std::round(7.0f * s);
            const ImVec2 chk_c(rpos.x + chk_r + 2.0f, cy);

            if (done) {
                dl->AddCircleFilled(chk_c, chk_r, ThemePalette::toU32(pal.semantic_positive), 18);
                const ImU32 tick_u32 = ThemePalette::toU32(pal.accent_text);
                dl->AddLine(ImVec2(chk_c.x - 3.0f * s, chk_c.y), ImVec2(chk_c.x - 0.5f * s, chk_c.y + 2.5f * s), tick_u32, 1.8f);
                dl->AddLine(ImVec2(chk_c.x - 0.5f * s, chk_c.y + 2.5f * s), ImVec2(chk_c.x + 3.5f * s, chk_c.y - 2.5f * s), tick_u32, 1.8f);
            } else {
                dl->AddCircle(chk_c, chk_r, ThemePalette::toU32(pal.border), 18, 1.5f);
            }

            const float text_x = rpos.x + chk_r * 2.0f + m.sp_8;
            const float text_max_x = rpos.x + inner_w - (done ? 0.0f : (show_w + m.sp_4));
            const std::string step_txt = i18n.tr(kStepKeys[static_cast<size_t>(i)]);
            dl->PushClipRect(ImVec2(text_x, rpos.y), ImVec2(text_max_x, rpos.y + row_h), true);
            dl->AddText(
                ImVec2(text_x, rpos.y + (row_h - ImGui::GetTextLineHeight()) * 0.5f),
                ThemePalette::toU32(done ? pal.text_secondary : pal.text_primary),
                step_txt.c_str()
            );
            dl->PopClipRect();

            if (!done) {
                ImGui::PushID(static_cast<int>(1500 + i));
                ImGui::SetCursorPos(ImVec2(ImGui::GetWindowContentRegionMax().x - show_w, ImGui::GetCursorPosY() + (row_h - show_h) * 0.5f));
                ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_subtle);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.accent);
                ImGui::PushStyleColor(ImGuiCol_Text, pal.text_primary);
                ImGui::PushStyleColor(ImGuiCol_Border, pal.accent);
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f, 1.0f));
                if (ImGui::Button((show_lbl + "##ShowMe").c_str(), ImVec2(show_w, show_h))) {
                    if (callbacks.on_show_me) {
                        callbacks.on_show_me(i);
                    }
                }
                ImGui::PopStyleVar();
                ImGui::PopStyleColor(4);
                ImGui::PopID();
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (row_h - show_h) * 0.5f);
            } else {
                ImGui::Dummy(ImVec2(inner_w, row_h));
            }
        }
    }
    ImGui::End();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(2);
}

} // namespace replaylark
