#include "ui/StartScreenPanel.hpp"
#include "ui/GuidedTourOverlay.hpp"
#include "ui/IconsLucide.hpp"
#include "core/PortablePaths.hpp"

#include <imgui.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>

namespace replaylark {

namespace {

std::string formatRelativeProjectDate(
    const std::filesystem::path& project_dir,
    const LocalizationManager& i18n
) {
    std::error_code ec;
    const std::filesystem::path db_path = project_dir / L"project.db";
    const std::filesystem::path probe = std::filesystem::exists(db_path, ec) ? db_path : project_dir;
    const auto ftime = std::filesystem::last_write_time(probe, ec);
    if (ec) {
        return "-";
    }
    const auto now_file = std::filesystem::file_time_type::clock::now();
    const auto diff_hrs = std::chrono::duration_cast<std::chrono::hours>(now_file - ftime).count();
    if (diff_hrs < 24) {
        return i18n.tr("start_screen.date_today");
    }
    const long long days = diff_hrs / 24;
    if (days == 1) {
        return i18n.tr("start_screen.date_yesterday");
    }
    if (days < 30) {
        return std::to_string(days) + i18n.tr("start_screen.date_days_ago_suffix");
    }
    const long long months = std::max<long long>(1, days / 30);
    return std::to_string(months) + i18n.tr("start_screen.date_months_ago_suffix");
}

void drawDashedRect(
    ImDrawList* dl,
    const ImVec2& a,
    const ImVec2& b,
    ImU32 col,
    float thickness = 1.5f,
    float dash = 8.0f,
    float gap = 5.0f
) {
    auto drawEdge = [&](const ImVec2& p0, const ImVec2& p1) {
        const float dx = p1.x - p0.x;
        const float dy = p1.y - p0.y;
        const float len = std::hypot(dx, dy);
        if (len < 1.0f) return;
        const float ux = dx / len;
        const float uy = dy / len;
        float pos = 0.0f;
        while (pos < len) {
            const float end = std::min(len, pos + dash);
            dl->AddLine(
                ImVec2(p0.x + ux * pos, p0.y + uy * pos),
                ImVec2(p0.x + ux * end, p0.y + uy * end),
                col,
                thickness
            );
            pos += dash + gap;
        }
    };
    drawEdge(ImVec2(a.x, a.y), ImVec2(b.x, a.y));
    drawEdge(ImVec2(b.x, a.y), ImVec2(b.x, b.y));
    drawEdge(ImVec2(b.x, b.y), ImVec2(a.x, b.y));
    drawEdge(ImVec2(a.x, b.y), ImVec2(a.x, a.y));
}

} // namespace

void StartScreenPanel::render(
    float x,
    float y,
    float w,
    float h,
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    const std::vector<std::string>& recent_projects,
    const StartScreenCallbacks& callbacks,
    TourTargetRegistry* tour_targets
) const {
    const ThemePalette& pal = theme.palette();
    const UiMetrics& m = theme.metrics();
    const float s = theme.dpiScale();

    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.sp_24, m.sp_24));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, pal.bg_app);

    constexpr ImGuiWindowFlags kHostFlags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##StartScreenHost", nullptr, kHostFlags)) {
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        const float max_content_w = std::min(std::round(860.0f * s), avail.x - m.sp_16);
        const float left_pad = std::max(0.0f, (avail.x - max_content_w) * 0.5f);
        const float top_pad = std::max(m.sp_16, (avail.y - std::round(560.0f * s)) * 0.25f);

        ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + left_pad, ImGui::GetCursorPosY() + top_pad));
        ImGui::BeginGroup();

        // 1. Hero Header: Logo + Headline + Subtitle
        {
            const ImTextureID logo_id = theme.activeLogoTextureId();
            const float logo_sz = std::round(36.0f * s);
            const std::string headline = i18n.tr("start_screen.headline");
            const std::string subtitle = i18n.tr("start_screen.subtitle");

            ImGui::PushFont(theme.fontEmptyTitle());
            const ImVec2 hl_sz = ImGui::CalcTextSize(headline.c_str());
            ImGui::PopFont();

            const float header_row_w = (logo_id != 0 ? (logo_sz + m.sp_12) : 0.0f) + hl_sz.x;
            const float row_start_x = ImGui::GetCursorPosX() + std::max(0.0f, (max_content_w - header_row_w) * 0.5f);
            const float row_y = ImGui::GetCursorPosY();

            if (logo_id != 0) {
                ImGui::SetCursorPos(ImVec2(row_start_x, row_y));
                ImGui::Image(logo_id, ImVec2(logo_sz, logo_sz));
                ImGui::SetCursorPos(ImVec2(row_start_x + logo_sz + m.sp_12, row_y + (logo_sz - hl_sz.y) * 0.5f));
            } else {
                ImGui::SetCursorPos(ImVec2(row_start_x, row_y));
            }

            ImGui::PushFont(theme.fontEmptyTitle());
            ImGui::TextColored(pal.text_primary, "%s", headline.c_str());
            ImGui::PopFont();

            ImGui::SetCursorPosY(row_y + std::max(logo_sz, hl_sz.y) + m.sp_8);
            const ImVec2 sub_sz = ImGui::CalcTextSize(subtitle.c_str());
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (max_content_w - std::min(max_content_w, sub_sz.x)) * 0.5f));
            ImGui::TextColored(pal.text_secondary, "%s", subtitle.c_str());
        }

        ImGui::Dummy(ImVec2(0.0f, m.sp_24));

        // 2. Large Interactive Drag-and-Drop Match Video Card
        {
            const float drop_h = std::round(138.0f * s);
            const ImVec2 card_screen = ImGui::GetCursorScreenPos();
            const bool clicked_drop = ImGui::InvisibleButton("##StartDropZone", ImVec2(max_content_w, drop_h));
            const bool hovered_drop = ImGui::IsItemHovered();
            if (hovered_drop) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            }

            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 card_max(card_screen.x + max_content_w, card_screen.y + drop_h);
            dl->AddRectFilled(
                card_screen,
                card_max,
                ThemePalette::toU32(hovered_drop ? pal.bg_elevated : pal.bg_card),
                m.radius_panel
            );
            drawDashedRect(
                dl,
                ImVec2(card_screen.x + 2.0f, card_screen.y + 2.0f),
                ImVec2(card_max.x - 2.0f, card_max.y - 2.0f),
                ThemePalette::toU32(hovered_drop ? pal.accent : pal.border),
                hovered_drop ? 1.8f : 1.3f,
                9.0f * s,
                6.0f * s
            );

            const std::string drop_title = i18n.tr("start_screen.drop_title");
            const std::string drop_hint = i18n.tr("start_screen.drop_hint");
            const ImVec2 icon_sz = ImGui::CalcTextSize(icons::kUpload);
            const ImVec2 dt_sz = ImGui::CalcTextSize(drop_title.c_str());
            const ImVec2 dh_sz = ImGui::CalcTextSize(drop_hint.c_str());
            const float total_text_h = icon_sz.y + m.sp_8 + dt_sz.y + m.sp_4 + dh_sz.y;
            float ty = card_screen.y + (drop_h - total_text_h) * 0.5f;

            dl->AddText(
                ImVec2(card_screen.x + (max_content_w - icon_sz.x) * 0.5f, ty),
                ThemePalette::toU32(pal.accent),
                icons::kUpload
            );
            ty += icon_sz.y + m.sp_8;
            dl->AddText(
                ImVec2(card_screen.x + (max_content_w - dt_sz.x) * 0.5f, ty),
                ThemePalette::toU32(pal.text_primary),
                drop_title.c_str()
            );
            ty += dt_sz.y + m.sp_4;
            dl->AddText(
                ImVec2(card_screen.x + (max_content_w - dh_sz.x) * 0.5f, ty),
                ThemePalette::toU32(pal.text_secondary),
                drop_hint.c_str()
            );

            if (clicked_drop && callbacks.on_import_video) {
                callbacks.on_import_video();
            }
        }

        ImGui::Dummy(ImVec2(0.0f, m.sp_16));

        // 3. Primary Action Row: Try Interactive 3D Demo | Import Match Video... | Open Existing Project...
        {
            const float gap = m.sp_12;
            const float btn_w = (max_content_w - gap * 2.0f) / 3.0f;
            const float btn_h = std::round(44.0f * s);

            const std::string demo_lbl = std::string(icons::kOrbit) + "  " + i18n.tr("start_screen.try_demo") + "##StartTryDemo";
            if (Ui::PrimaryButton(demo_lbl.c_str(), theme, btn_w, btn_h)) {
                if (callbacks.on_try_interactive_demo) {
                    callbacks.on_try_interactive_demo();
                }
            }
            if (tour_targets != nullptr) {
                tour_targets->registerTarget("demo_btn", ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("%s", i18n.tr("start_screen.try_demo_tip").c_str());
            }

            ImGui::SameLine(0.0f, gap);
            const std::string imp_lbl = std::string(icons::kFilm) + "  " + i18n.tr("start_screen.import_video") + "##StartImportVid";
            if (Ui::Button(imp_lbl.c_str(), theme, btn_w, btn_h)) {
                if (callbacks.on_import_video) {
                    callbacks.on_import_video();
                }
            }

            ImGui::SameLine(0.0f, gap);
            const std::string open_lbl = std::string(icons::kFileText) + "  " + i18n.tr("start_screen.open_project") + "##StartOpenProj";
            if (Ui::Button(open_lbl.c_str(), theme, btn_w, btn_h)) {
                if (callbacks.on_open_project) {
                    callbacks.on_open_project();
                }
            }
        }

        ImGui::Dummy(ImVec2(0.0f, m.sp_24));

        // 4. Recent Projects Strip (up to 6 recent projects)
        {
            ImGui::PushFont(theme.fontPanelTitle());
            ImGui::TextColored(pal.text_primary, "%s", i18n.tr("start_screen.recent_projects").c_str());
            ImGui::PopFont();
            ImGui::Dummy(ImVec2(0.0f, m.sp_8));

            const size_t max_show = std::min<size_t>(6u, recent_projects.size());
            if (max_show == 0) {
                ImGui::TextColored(pal.text_secondary, "%s", i18n.tr("start_screen.no_recent").c_str());
            } else {
                const float gap = m.sp_8;
                const int cols = 3;
                const float card_w = (max_content_w - gap * static_cast<float>(cols - 1)) / static_cast<float>(cols);
                const float card_h = std::round(62.0f * s);
                ImDrawList* dl = ImGui::GetWindowDrawList();

                for (size_t i = 0; i < max_show; ++i) {
                    if (i % static_cast<size_t>(cols) != 0) {
                        ImGui::SameLine(0.0f, gap);
                    }
                    const std::string& path_utf8 = recent_projects[i];
                    const std::filesystem::path proj_path(PortablePaths::utf8ToWide(path_utf8));
                    std::string title = PortablePaths::wideToUtf8(proj_path.filename().wstring());
                    if (title.empty()) {
                        title = path_utf8;
                    }
                    const std::string rel_date = formatRelativeProjectDate(proj_path, i18n);

                    ImGui::PushID(static_cast<int>(1000 + i));
                    const ImVec2 cpos = ImGui::GetCursorScreenPos();
                    const ImVec2 cmax(cpos.x + card_w, cpos.y + card_h);
                    const bool clicked = ImGui::InvisibleButton("##RecentCard", ImVec2(card_w, card_h));
                    const bool hovered = ImGui::IsItemHovered();

                    // Hover remove button hit rect in top-right corner of card
                    const float rm_sz = std::round(20.0f * s);
                    const ImVec2 rm_min(cmax.x - rm_sz - 6.0f, cpos.y + 6.0f);
                    const ImVec2 rm_max(rm_min.x + rm_sz, rm_min.y + rm_sz);
                    const ImVec2 mp = ImGui::GetIO().MousePos;
                    const bool rm_hovered =
                        hovered &&
                        mp.x >= rm_min.x && mp.x <= rm_max.x &&
                        mp.y >= rm_min.y && mp.y <= rm_max.y;

                    dl->AddRectFilled(
                        cpos,
                        cmax,
                        ThemePalette::toU32(hovered ? pal.bg_elevated : pal.bg_card),
                        m.radius_control
                    );
                    dl->AddRect(
                        cpos,
                        cmax,
                        ThemePalette::toU32(hovered ? pal.accent : pal.border),
                        m.radius_control,
                        0,
                        1.0f
                    );

                    const float tx = cpos.x + m.sp_12;
                    dl->PushClipRect(ImVec2(tx, cpos.y), ImVec2(rm_min.x - 4.0f, cmax.y), true);
                    dl->AddText(
                        ImVec2(tx, cpos.y + m.sp_12),
                        ThemePalette::toU32(pal.text_primary),
                        title.c_str()
                    );
                    dl->PopClipRect();

                    ImFont* cap_font = theme.fontCaption();
                    dl->AddText(
                        cap_font,
                        cap_font->FontSize,
                        ImVec2(tx, cpos.y + card_h - cap_font->FontSize - m.sp_12),
                        ThemePalette::toU32(pal.text_secondary),
                        rel_date.c_str()
                    );

                    if (hovered) {
                        if (rm_hovered) {
                            dl->AddRectFilled(rm_min, rm_max, ThemePalette::toU32(pal.bg_control_hover), 4.0f);
                        }
                        const ImVec2 xsz = ImGui::CalcTextSize(icons::kX);
                        dl->AddText(
                            ImVec2(rm_min.x + (rm_sz - xsz.x) * 0.5f, rm_min.y + (rm_sz - xsz.y) * 0.5f),
                            ThemePalette::toU32(rm_hovered ? pal.semantic_negative : pal.text_secondary),
                            icons::kX
                        );
                    }

                    if (clicked) {
                        if (rm_hovered) {
                            if (callbacks.on_remove_recent_project) {
                                callbacks.on_remove_recent_project(path_utf8);
                            }
                        } else if (callbacks.on_open_recent_project) {
                            callbacks.on_open_recent_project(path_utf8);
                        }
                    }
                    ImGui::PopID();
                }
            }
        }

        ImGui::Dummy(ImVec2(0.0f, m.sp_16));

        // Subtle skip-to-workspace link
        {
            const std::string skip_lbl = i18n.tr("start_screen.continue_workspace") + "##StartSkip";
            const float sw = ImGui::CalcTextSize(i18n.tr("start_screen.continue_workspace").c_str()).x + m.sp_16;
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, max_content_w - sw));
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.bg_control_hover);
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_Text, pal.text_secondary);
            if (ImGui::Button(skip_lbl.c_str(), ImVec2(sw, m.control_h_sm))) {
                if (callbacks.on_continue_empty_workspace) {
                    callbacks.on_continue_empty_workspace();
                }
            }
            ImGui::PopStyleColor(4);
        }

        ImGui::EndGroup();
    }
    ImGui::End();

    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
}

} // namespace replaylark
