#include "ui/CodingBoardPanel.hpp"
#include "ui/IconsLucide.hpp"

#include "core/PortablePaths.hpp"
#include "data/CodingBoardSerializer.hpp"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

namespace replaylark {

namespace {

// Computes contrast-aware ink color (dark vs light) against a parsed button/category background.
ImVec4 contrastInkFor(const ImVec4& bg, const ThemePalette& pal) noexcept {
    const float luma = 0.2126f * bg.x + 0.7152f * bg.y + 0.0722f * bg.z;
    if (luma > 0.52f) {
        return pal.is_dark ? pal.canvas : pal.ink;
    }
    return pal.is_dark ? pal.ink : pal.accent_text;
}

std::string rgbaToHex(const float rgb[3]) {
    const int r = std::clamp(static_cast<int>(std::lround(rgb[0] * 255.0f)), 0, 255);
    const int g = std::clamp(static_cast<int>(std::lround(rgb[1] * 255.0f)), 0, 255);
    const int b = std::clamp(static_cast<int>(std::lround(rgb[2] * 255.0f)), 0, 255);
    char buf[16] = {};
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X", r, g, b);
    return std::string(buf);
}

void copyStringToBuffer(const std::string& src, char* dst, size_t dst_size) {
    if (dst_size == 0) return;
    const size_t n = std::min(src.size(), dst_size - 1);
    std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

} // namespace

std::string CodingBoardPanel::formatClockTimecode(TimecodeMs ms) {
    const int64_t clamped = std::max<TimecodeMs>(0, ms);
    const int64_t total_sec = clamped / 1000;
    const int64_t hours = total_sec / 3600;
    const int64_t mins = (total_sec % 3600) / 60;
    const int64_t secs = total_sec % 60;
    char buf[32] = {};
    std::snprintf(
        buf,
        sizeof(buf),
        "%02lld:%02lld:%02lld",
        static_cast<long long>(hours),
        static_cast<long long>(mins),
        static_cast<long long>(secs)
    );
    return std::string(buf);
}

bool CodingBoardPanel::triggerButton(
    CodingBoardModel& board,
    ClipManager* clip_manager,
    const std::string& button_id,
    TimecodeMs playhead_ms,
    TimecodeMs media_duration_ms,
    const LocalizationManager& i18n,
    const CodingBoardPanelCallbacks& callbacks
) {
    if (clip_manager == nullptr || media_duration_ms <= 0) {
        if (callbacks.on_toast) {
            callbacks.on_toast(i18n.tr("toasts.import_video_for_tagging"), false);
        }
        return false;
    }

    const auto trig_res = board.triggerButton(button_id, playhead_ms, media_duration_ms);
    if (!trig_res.ok()) {
        return false;
    }

    const TriggerClipResult& trig = trig_res.value();
    if (trig.opened_pending) {
        if (callbacks.on_toast) {
            callbacks.on_toast(
                i18n.tr("tagging.recording_live") + ": " + trig.label +
                    " [" + formatClockTimecode(trig.in_ms) + "]",
                false
            );
        }
        return true;
    }

    if (trig.completed) {
        TaggedClip clip;
        clip.media_id = clip_manager->activeMediaId();
        clip.board_id = board.boardId();
        clip.button_id = trig.button_id;
        clip.category_id = trig.category_id;
        clip.group_name = trig.group_name;
        clip.event_code = trig.event_code;
        clip.label = trig.label;
        clip.color_hex = trig.color_hex;
        clip.in_ms = trig.in_ms;
        clip.out_ms = trig.out_ms;

        const auto add_res = clip_manager->addClip(std::move(clip));
        if (add_res.ok()) {
            clip_manager->selectClip(add_res.value(), false);
            if (callbacks.on_toast) {
                callbacks.on_toast(
                    "Klip '" + trig.label + "' ditambahkan [" + formatClockTimecode(trig.in_ms) + "]",
                    true
                );
            }
            return true;
        }
        if (callbacks.on_toast) {
            callbacks.on_toast(i18n.tr("toasts.save_clip_failed") + ": " + add_res.error().message, false);
        }
    }

    return false;
}

void CodingBoardPanel::render(
    CodingBoardModel& board,
    ClipManager* clip_manager,
    ProjectDatabase* db,
    const HotkeyRouter& hotkey_router,
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    const std::filesystem::path& templates_dir,
    bool has_video,
    TimecodeMs playhead_ms,
    TimecodeMs media_duration_ms,
    const CodingBoardPanelCallbacks& callbacks
) {
    const auto& pal = theme.palette();

    renderTopBar(board, db, theme, i18n, templates_dir, callbacks);

    ImGui::Separator();
    ImGui::Spacing();

    if (edit_mode_) {
        renderBoardEditor(board, db, hotkey_router, theme, i18n, templates_dir, callbacks);
        return;
    }

    if (!has_video) {
        ImGui::PushStyleColor(ImGuiCol_Text, pal.muted);
        ImGui::TextWrapped("%s", i18n.tr("tagging.no_video_empty_board").c_str());
        ImGui::PopStyleColor();
        ImGui::Spacing();
    }

    renderTaggingGrid(
        board,
        clip_manager,
        hotkey_router,
        theme,
        i18n,
        has_video,
        playhead_ms,
        media_duration_ms,
        callbacks
    );
}

void CodingBoardPanel::renderTopBar(
    CodingBoardModel& board,
    ProjectDatabase* db,
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    const std::filesystem::path& templates_dir,
    const CodingBoardPanelCallbacks& callbacks
) {
    const auto& pal = theme.palette();

    if (board.templateId() == "pro_tactical") {
        selected_template_idx_ = 0;
    } else if (board.templateId() == "simple_youth") {
        selected_template_idx_ = 1;
    } else if (!board.templateId().empty()) {
        selected_template_idx_ = 2;
    }

    const std::string t_pro = i18n.tr("tagging.template_pro");
    const std::string t_youth = i18n.tr("tagging.template_youth");
    const std::string t_custom = i18n.tr("tagging.template_custom");
    const char* template_labels[3] = {t_pro.c_str(), t_youth.c_str(), t_custom.c_str()};

    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
    if (ImGui::Combo("##cb_template_combo", &selected_template_idx_, template_labels, 3)) {
        std::string filename;
        std::string loaded_name;
        if (selected_template_idx_ == 0) {
            filename = "Pro_Tactical.json";
            loaded_name = t_pro;
        } else if (selected_template_idx_ == 1) {
            filename = "Simple_Youth.json";
            loaded_name = t_youth;
        } else {
            edit_mode_ = true;
            if (callbacks.on_toast) {
                callbacks.on_toast(i18n.tr("toasts.coding_board_edit_active"), false);
            }
        }
        if (!filename.empty() && board.loadBuiltInTemplate(templates_dir, filename).ok()) {
            if (db != nullptr && db->isOpen()) {
                (void)board.saveToDatabase(*db, true);
            }
            if (callbacks.on_board_changed) {
                callbacks.on_board_changed();
            }
            if (callbacks.on_toast) {
                callbacks.on_toast(i18n.tr("toasts.coding_board_template_loaded") + ": " + loaded_name, false);
            }
        }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.coding_template_desc").c_str());
    }

    ImGui::Spacing();

    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float half_w = std::max(60.0f, (avail_w - spacing) * 0.5f);

    // Live Mode toggle (Pre/Post-Roll vs Start/Stop).
    const bool live_on = board.isGlobalLiveToggleMode();
    if (live_on) {
        ImGui::PushStyleColor(ImGuiCol_Button, pal.negative);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.negative);
        ImGui::PushStyleColor(ImGuiCol_Text, pal.accent_text);
    } else {
        ImGui::PushStyleColor(ImGuiCol_Button, pal.card);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.card_hover);
        ImGui::PushStyleColor(ImGuiCol_Text, pal.ink);
    }
    const std::string mode_label =
        (live_on ? i18n.tr("tagging.mode_live_toggle") : i18n.tr("tagging.mode_pre_post")) +
        "##cb_live_toggle";
    if (ImGui::Button(mode_label.c_str(), ImVec2(half_w, 26.0f))) {
        board.setGlobalLiveToggleMode(!live_on);
        if (!board.isGlobalLiveToggleMode()) {
            board.cancelAllPendingClips();
        }
        if (callbacks.on_toast) {
            callbacks.on_toast(
                board.isGlobalLiveToggleMode()
                    ? "Mode rekam Live (Start / Stop) aktif"
                    : "Mode Pre-Roll / Post-Roll otomatis aktif",
                false
            );
        }
    }
    ImGui::PopStyleColor(3);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", i18n.tr("tagging.live_mode_tooltip").c_str());
    }

    ImGui::SameLine();

    // Edit Board toggle.
    if (edit_mode_) {
        ImGui::PushStyleColor(ImGuiCol_Button, pal.accent);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.accent_hover);
        ImGui::PushStyleColor(ImGuiCol_Text, pal.accent_text);
    } else {
        ImGui::PushStyleColor(ImGuiCol_Button, pal.card);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.card_hover);
        ImGui::PushStyleColor(ImGuiCol_Text, pal.ink);
    }
    const std::string edit_label =
        (edit_mode_ ? i18n.tr("tagging.done_editing") : i18n.tr("tagging.edit_board")) +
        "##cb_edit_toggle";
    if (ImGui::Button(edit_label.c_str(), ImVec2(half_w, 26.0f))) {
        edit_mode_ = !edit_mode_;
        if (!edit_mode_) {
            if (db != nullptr && db->isOpen()) {
                (void)board.saveToDatabase(*db, true);
            }
            if (callbacks.on_toast) {
                callbacks.on_toast(i18n.tr("toasts.coding_board_saved"), false);
            }
        }
    }
    ImGui::PopStyleColor(3);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.coding_edit_board_desc").c_str());
    }
}

void CodingBoardPanel::renderTaggingGrid(
    CodingBoardModel& board,
    ClipManager* clip_manager,
    const HotkeyRouter& hotkey_router,
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    bool has_video,
    TimecodeMs playhead_ms,
    TimecodeMs media_duration_ms,
    const CodingBoardPanelCallbacks& callbacks
) {
    const auto& pal = theme.palette();

    std::map<std::string, size_t> counts_by_button;
    if (clip_manager != nullptr) {
        counts_by_button = clip_manager->computeSummaryStats().count_by_button;
    }

    // Group buttons by group_name, ordered by board.phaseSortOrder().
    std::map<std::string, std::vector<const TagButton*>> grouped;
    for (const auto& btn : board.buttons()) {
        const std::string g = btn.group_name.empty() ? btn.category_id : btn.group_name;
        grouped[g].push_back(&btn);
    }

    std::vector<std::string> ordered_groups;
    for (const auto& phase : board.phaseSortOrder()) {
        if (grouped.count(phase) > 0) {
            ordered_groups.push_back(phase);
        }
    }
    for (const auto& [g, _] : grouped) {
        if (std::find(ordered_groups.begin(), ordered_groups.end(), g) == ordered_groups.end()) {
            ordered_groups.push_back(g);
        }
    }

    const UiMetrics& m = theme.metrics();
    const int cols = std::clamp(board.columns(), 1, 3);
    const float spacing = m.sp_8;
    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float btn_w = std::max(64.0f, (avail_w - spacing * static_cast<float>(cols - 1)) /
                                            static_cast<float>(cols));
    const float btn_h = 44.0f;
    const float pulse_phase = 0.5f + 0.5f * std::sin(static_cast<float>(ImGui::GetTime()) * 6.0f);

    // Active Live Recording Indicator Banner whenever a moment tag is open.
    for (const auto& b : board.buttons()) {
        const auto pend = board.pendingClip(b.id);
        if (pend.has_value()) {
            const TimecodeMs elapsed_ms = std::max<TimecodeMs>(0, playhead_ms - pend->start_ms);
            const float rec_banner_h = std::max(
                std::round(56.0f * theme.dpiScale()),
                std::ceil(ImGui::GetTextLineHeight() + ImGui::GetFrameHeight() + 20.0f)
            );
            ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.card);
            ImGui::PushStyleColor(ImGuiCol_Border, pal.negative);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 6.0f));
            if (ImGui::BeginChild(
                    "##cb_active_rec_banner",
                    ImVec2(-1.0f, rec_banner_h),
                    ImGuiChildFlags_Border,
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
                ImDrawList* rdl = ImGui::GetWindowDrawList();
                const ImVec2 rp = ImGui::GetCursorScreenPos();
                ImVec4 dot_col = pal.negative;
                dot_col.w = 0.45f + 0.55f * pulse_phase;
                rdl->AddCircleFilled(ImVec2(rp.x + 6.0f, rp.y + 8.0f), 4.5f, ThemePalette::toU32(dot_col));
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 16.0f);
                ImGui::TextColored(
                    pal.negative,
                    "REC: %s (%.1fs)",
                    b.label.c_str(),
                    static_cast<double>(elapsed_ms) / 1000.0
                );
                if (ImGui::SmallButton((i18n.tr("tagging.done_editing") + "##cb_rec_finish").c_str())) {
                    (void)triggerButton(
                        board,
                        clip_manager,
                        b.id,
                        playhead_ms,
                        media_duration_ms,
                        i18n,
                        callbacks
                    );
                }
                ImGui::SameLine(0.0f, 6.0f);
                if (ImGui::SmallButton((i18n.tr("common.cancel") + "###cb_rec_cancel").c_str())) {
                    board.cancelAllPendingClips();
                    if (callbacks.on_toast) {
                        callbacks.on_toast(i18n.tr("toasts.tag_recording_cancelled"), false);
                    }
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(2);
            ImGui::Spacing();
            break;
        }
    }

    if (ImGui::BeginChild("##cb_grid_scroll", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None)) {
        ImGuiStorage* storage = ImGui::GetStateStorage();
        for (const auto& group_name : ordered_groups) {
            const auto& group_buttons = grouped[group_name];
            if (group_buttons.empty()) {
                continue;
            }

            // Custom Group Header: 16 px Lucide Chevron spaced strictly 8 px from title
            const ImGuiID grp_id = ImGui::GetID(("cb_grp_open_" + group_name).c_str());
            bool open = (storage->GetInt(grp_id, 1) != 0);
            const ImVec2 hdr_pos = ImGui::GetCursorScreenPos();
            const float hdr_w = ImGui::GetContentRegionAvail().x;
            const float hdr_h = m.control_h_sm;
            if (ImGui::InvisibleButton(("##cb_grp_btn_" + group_name).c_str(), ImVec2(hdr_w, hdr_h))) {
                open = !open;
                storage->SetInt(grp_id, open ? 1 : 0);
            }
            const bool hdr_hov = ImGui::IsItemHovered();
            ImDrawList* hdl = ImGui::GetWindowDrawList();
            if (hdr_hov) {
                hdl->AddRectFilled(
                    hdr_pos,
                    ImVec2(hdr_pos.x + hdr_w, hdr_pos.y + hdr_h),
                    ThemePalette::toU32(pal.bg_control_hover),
                    m.radius_control
                );
            }
            const char* chev = open ? icons::kChevronDown : icons::kChevronRight;
            const ImVec2 chev_sz = ImGui::CalcTextSize(chev);
            const float chev_x = hdr_pos.x + m.sp_4;
            const float chev_y = hdr_pos.y + (hdr_h - chev_sz.y) * 0.5f;
            hdl->AddText(ImVec2(chev_x, chev_y), ThemePalette::toU32(pal.text_secondary), chev);

            const float title_x = chev_x + chev_sz.x + m.sp_8;
            const float title_y = hdr_pos.y + (hdr_h - ImGui::GetTextLineHeight()) * 0.5f;
            std::string grp_key = "coding_board.cat_";
            for (unsigned char ch : group_name) {
                if (ch == ' ' || ch == '-') grp_key.push_back('_');
                else if (ch >= 'A' && ch <= 'Z') grp_key.push_back(static_cast<char>(ch - 'A' + 'a'));
                else grp_key.push_back(static_cast<char>(ch));
            }
            const std::string disp_group = i18n.hasKey(grp_key) ? i18n.tr(grp_key) : group_name;
            hdl->AddText(ImVec2(title_x, title_y), ThemePalette::toU32(pal.text_primary), disp_group.c_str());

            if (!open) {
                continue;
            }

            const float grid_avail_w = ImGui::GetContentRegionAvail().x;
            const float col_w = std::max(
                64.0f,
                (grid_avail_w - spacing * static_cast<float>(cols - 1)) / static_cast<float>(cols)
            );
            (void)btn_w;

            for (size_t i = 0; i < group_buttons.size(); ++i) {
                const TagButton& btn = *group_buttons[i];
                const bool is_last_odd_in_2col =
                    (cols == 2) && (group_buttons.size() % 2 == 1) && (i + 1 == group_buttons.size());
                if (!is_last_odd_in_2col && (i % static_cast<size_t>(cols) != 0)) {
                    ImGui::SameLine(0.0f, spacing);
                }

                const float this_w = is_last_odd_in_2col ? grid_avail_w : col_w;
                const ImVec2 pos = ImGui::GetCursorScreenPos();
                const ImVec2 sz(this_w, btn_h);
                const std::string invis_id = "##cb_btn_" + btn.id;

                ImGui::BeginDisabled(!has_video);
                ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
                const bool clicked = ImGui::InvisibleButton(invis_id.c_str(), sz);
                ImGui::PopItemFlag();
                const bool hovered = ImGui::IsItemHovered();
                const bool held = ImGui::IsItemActive();
                ImGui::EndDisabled();

                const std::string evt_key = "coding_board.evt_" + btn.id;
                const std::string disp_btn_label = i18n.hasKey(evt_key) ? i18n.tr(evt_key) : btn.label;

                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
                    if (!has_video) {
                        ImGui::SetTooltip("%s", i18n.tr("tooltips.import_video_first").c_str());
                    } else {
                        const std::string hk_tip = hotkey_router.effectiveHotkeyForButton(btn);
                        ImGui::SetTooltip(
                            "%s%s\n%s: -%.0fs | %s: +%.0fs",
                            disp_btn_label.c_str(),
                            hk_tip.empty() ? "" : (" [" + hk_tip + "]").c_str(),
                            i18n.tr("tagging.pre_roll").c_str(),
                            static_cast<double>(btn.pre_roll_ms) / 1000.0,
                            i18n.tr("tagging.post_roll").c_str(),
                            static_cast<double>(btn.post_roll_ms) / 1000.0
                        );
                    }
                }

                if (clicked && has_video) {
                    triggerButton(
                        board,
                        clip_manager,
                        btn.id,
                        playhead_ms,
                        media_duration_ms,
                        i18n,
                        callbacks
                    );
                }

                ImDrawList* dl = ImGui::GetWindowDrawList();
                const ImVec2 p_max(pos.x + sz.x, pos.y + sz.y);
                const ImVec4 cat_col = ThemeManager::parseHexColor(btn.color_hex, pal.accent);
                const auto pending = board.pendingClip(btn.id);

                const ImVec4 fill = held ? pal.accent_subtle : (hovered ? pal.card_hover : pal.card);
                dl->AddRectFilled(pos, p_max, ThemePalette::toU32(fill), 5.0f);

                // Left category accent bar.
                dl->AddRectFilled(
                    pos,
                    ImVec2(pos.x + 4.0f, p_max.y),
                    ThemePalette::toU32(cat_col),
                    5.0f,
                    ImDrawFlags_RoundCornersLeft
                );

                // Subtle border or pulsing Live Toggle recording ring.
                if (pending.has_value()) {
                    ImVec4 ring_col = pal.negative;
                    ring_col.w = 0.55f + 0.45f * pulse_phase;
                    dl->AddRect(pos, p_max, ThemePalette::toU32(ring_col), 5.0f, 0, 2.0f);
                } else {
                    dl->AddRect(pos, p_max, ThemePalette::toU32(pal.hairline), 5.0f, 0, 1.0f);
                }

                // Hotkey pill (top-right).
                const std::string hk = hotkey_router.effectiveHotkeyForButton(btn);
                float right_reserved = 6.0f;
                if (!hk.empty()) {
                    const ImVec2 hk_sz = ImGui::CalcTextSize(hk.c_str());
                    const float pill_w = std::max(18.0f, hk_sz.x + 8.0f);
                    const float pill_h = 16.0f;
                    const ImVec2 pill_min(p_max.x - pill_w - 5.0f, pos.y + 4.0f);
                    const ImVec2 pill_max(p_max.x - 5.0f, pos.y + 4.0f + pill_h);
                    ImVec4 pill_bg = cat_col;
                    pill_bg.w = 0.85f;
                    dl->AddRectFilled(pill_min, pill_max, ThemePalette::toU32(pill_bg), 3.0f);
                    const ImVec4 hk_ink = contrastInkFor(cat_col, pal);
                    dl->AddText(
                        ImVec2(
                            pill_min.x + (pill_w - hk_sz.x) * 0.5f,
                            pill_min.y + (pill_h - hk_sz.y) * 0.5f
                        ),
                        ThemePalette::toU32(hk_ink),
                        hk.c_str()
                    );
                    right_reserved = pill_w + 10.0f;
                }

                // Label text clipped cleanly before hotkey pill.
                const ImVec2 text_min(pos.x + 9.0f, pos.y + 5.0f);
                const ImVec2 text_max(p_max.x - right_reserved, pos.y + 22.0f);
                dl->PushClipRect(text_min, text_max, true);
                dl->AddText(text_min, ThemePalette::toU32(pal.ink), disp_btn_label.c_str());
                dl->PopClipRect();

                // Bottom row: either Live Toggle elapsed timer or inline tag counter badge.
                if (pending.has_value()) {
                    const TimecodeMs elapsed_ms = std::max<TimecodeMs>(
                        0,
                        playhead_ms - pending->start_ms
                    );
                    char rec_buf[32] = {};
                    std::snprintf(
                        rec_buf,
                        sizeof(rec_buf),
                        "%s %.1fs",
                        i18n.tr("tagging.recording_live").c_str(),
                        static_cast<double>(elapsed_ms) / 1000.0
                    );
                    if (theme.fontMono() != nullptr) {
                        ImGui::PushFont(theme.fontMono());
                    }
                    dl->AddText(
                        ImVec2(pos.x + 9.0f, pos.y + 23.0f),
                        ThemePalette::toU32(pal.negative),
                        rec_buf
                    );
                    if (theme.fontMono() != nullptr) {
                        ImGui::PopFont();
                    }
                } else {
                    const size_t count = counts_by_button.count(btn.id)
                        ? counts_by_button.at(btn.id)
                        : 0u;
                    char sub_buf[32] = {};
                    if (count > 0) {
                        std::snprintf(sub_buf, sizeof(sub_buf), "#%zu", count);
                    } else {
                        std::snprintf(
                            sub_buf,
                            sizeof(sub_buf),
                            "-%.0f/+%.0fs",
                            static_cast<double>(btn.pre_roll_ms) / 1000.0,
                            static_cast<double>(btn.post_roll_ms) / 1000.0
                        );
                    }
                    dl->AddText(
                        ImVec2(pos.x + 9.0f, pos.y + 24.0f),
                        ThemePalette::toU32(count > 0 ? pal.accent : pal.muted),
                        sub_buf
                    );
                }
            }
            ImGui::Spacing();
        }
    }
    ImGui::EndChild();
}

void CodingBoardPanel::renderBoardEditor(
    CodingBoardModel& board,
    ProjectDatabase* db,
    const HotkeyRouter& hotkey_router,
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    const std::filesystem::path& templates_dir,
    const CodingBoardPanelCallbacks& callbacks
) {
    const auto& pal = theme.palette();

    int cols = std::clamp(board.columns(), 1, 3);
    ImGui::SetNextItemWidth(90.0f);
    if (ImGui::SliderInt((i18n.tr("tagging.columns") + "##cb_cols").c_str(), &cols, 1, 3)) {
        board.setColumns(cols);
    }

    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float half_w = std::max(60.0f, (avail_w - spacing) * 0.5f);

    if (ImGui::Button((i18n.tr("tagging.add_button") + "##cb_add_btn").c_str(), ImVec2(half_w, 26.0f))) {
        TagButton nb;
        nb.label = "New Event";
        nb.group_name = "Attacking";
        nb.category_id = "attacking";
        nb.color_hex = "#5B4CE6";
        nb.pre_roll_ms = board.defaultPreRollMs();
        nb.post_roll_ms = board.defaultPostRollMs();
        const auto add_res = board.addButton(std::move(nb));
        if (add_res.ok()) {
            editing_button_id_ = add_res.value();
            if (db != nullptr && db->isOpen()) {
                (void)board.saveToDatabase(*db, true);
            }
            if (callbacks.on_toast) {
                callbacks.on_toast(i18n.tr("toasts.tag_button_added"), false);
            }
        }
    }

    ImGui::SameLine();

    if (ImGui::Button((i18n.tr("tagging.save_template") + "##cb_save_tpl").c_str(), ImVec2(half_w, 26.0f))) {
        const std::string safe_name = PortablePaths::sanitizeNtfsFilenameUtf8(
            board.name().empty() ? "Custom_Board" : board.name()
        );
        const std::filesystem::path out_path =
            templates_dir / PortablePaths::utf8ToWide(safe_name + ".json");
        const auto exp_res = CodingBoardSerializer::exportToFile(board.toBoardData(true), out_path);
        if (callbacks.on_toast) {
            if (exp_res.ok()) {
                callbacks.on_toast(i18n.tr("tagging.saved_template") + ": " + safe_name + ".json", false);
            } else {
                callbacks.on_toast(i18n.tr("toasts.save_template_failed") + ": " + exp_res.error().message, false);
            }
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (ImGui::BeginChild("##cb_editor_list", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None)) {
        // Iterate over a snapshot of button IDs because buttons can be reordered or deleted.
        std::vector<std::string> ids;
        ids.reserve(board.buttons().size());
        for (const auto& b : board.buttons()) {
            ids.push_back(b.id);
        }

        for (size_t idx = 0; idx < ids.size(); ++idx) {
            const auto btn_opt = board.findButtonById(ids[idx]);
            if (!btn_opt.has_value()) {
                continue;
            }
            TagButton btn = *btn_opt;
            ImGui::PushID(btn.id.c_str());

            const bool selected = (editing_button_id_ == btn.id);
            const std::string row_hdr = btn.label + " [" + btn.hotkey + "]##cb_ed_hdr";
            if (ImGui::Selectable(row_hdr.c_str(), selected)) {
                editing_button_id_ = selected ? "" : btn.id;
            }

            if (editing_button_id_ == btn.id) {
                ImGui::Indent(8.0f);
                bool dirty = false;

                char lbl_buf[64] = {};
                copyStringToBuffer(btn.label, lbl_buf, sizeof(lbl_buf));
                ImGui::SetNextItemWidth(-1.0f);
                if (ImGui::InputText((i18n.tr("tagging.button_label") + "##ed_lbl").c_str(),
                                     lbl_buf, sizeof(lbl_buf))) {
                    if (lbl_buf[0] != '\0') {
                        btn.label = lbl_buf;
                        dirty = true;
                    }
                }

                char grp_buf[64] = {};
                copyStringToBuffer(btn.group_name, grp_buf, sizeof(grp_buf));
                ImGui::SetNextItemWidth(-1.0f);
                if (ImGui::InputText((i18n.tr("tagging.button_group") + "##ed_grp").c_str(),
                                     grp_buf, sizeof(grp_buf))) {
                    btn.group_name = grp_buf;
                    btn.category_id = grp_buf;
                    dirty = true;
                }

                char hk_buf[16] = {};
                copyStringToBuffer(btn.hotkey, hk_buf, sizeof(hk_buf));
                ImGui::SetNextItemWidth(72.0f);
                if (ImGui::InputText((i18n.tr("tagging.button_hotkey") + "##ed_hk").c_str(),
                                     hk_buf, sizeof(hk_buf))) {
                    btn.hotkey = CodingBoardModel::normalizeHotkey(hk_buf);
                    dirty = true;
                }

                const auto conflict = hotkey_router.checkBindingConflict(board, btn.hotkey, btn.id);
                if (conflict.has_value()) {
                    ImGui::PushStyleColor(ImGuiCol_Text, pal.warning);
                    ImGui::TextWrapped("%s: %s", i18n.tr("tagging.hotkey_conflict").c_str(), conflict->c_str());
                    ImGui::PopStyleColor();
                }

                ImVec4 col = ThemeManager::parseHexColor(btn.color_hex, pal.accent);
                float rgb[3] = {col.x, col.y, col.z};
                if (ImGui::ColorEdit3((i18n.tr("tagging.button_color") + "##ed_col").c_str(),
                                      rgb, ImGuiColorEditFlags_NoInputs)) {
                    btn.color_hex = rgbaToHex(rgb);
                    dirty = true;
                }

                float pre_sec = static_cast<float>(btn.pre_roll_ms) / 1000.0f;
                float post_sec = static_cast<float>(btn.post_roll_ms) / 1000.0f;
                ImGui::SetNextItemWidth(80.0f);
                if (ImGui::DragFloat((i18n.tr("tagging.button_pre_roll") + "##ed_pre").c_str(),
                                     &pre_sec, 0.5f, 0.0f, 30.0f, "%.1f")) {
                    btn.pre_roll_ms = static_cast<TimecodeMs>(std::llround(pre_sec * 1000.0f));
                    dirty = true;
                }
                ImGui::SetNextItemWidth(80.0f);
                if (ImGui::DragFloat((i18n.tr("tagging.button_post_roll") + "##ed_post").c_str(),
                                     &post_sec, 0.5f, 0.0f, 30.0f, "%.1f")) {
                    btn.post_roll_ms = static_cast<TimecodeMs>(std::llround(post_sec * 1000.0f));
                    dirty = true;
                }

                if (ImGui::Checkbox((i18n.tr("tagging.button_live_toggle") + "##ed_tog").c_str(),
                                    &btn.is_toggle_mode)) {
                    dirty = true;
                }

                if (dirty) {
                    (void)board.updateButton(btn);
                    if (db != nullptr && db->isOpen()) {
                        (void)board.saveToDatabase(*db, true);
                    }
                    if (callbacks.on_board_changed) {
                        callbacks.on_board_changed();
                    }
                }

                // Reorder & Delete controls.
                ImGui::BeginDisabled(idx == 0);
                if (ImGui::SmallButton((i18n.tr("tagging.move_up") + "##ed_up").c_str())) {
                    (void)board.reorderButton(btn.id, static_cast<int>(idx) - 1);
                    if (db != nullptr && db->isOpen()) {
                        (void)board.saveToDatabase(*db, true);
                    }
                    if (callbacks.on_toast) {
                        callbacks.on_toast(i18n.tr("toasts.button_moved_up"), false);
                    }
                }
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && idx == 0) {
                    ImGui::SetTooltip("%s", i18n.tr("tooltips.already_at_top").c_str());
                }
                ImGui::SameLine();
                const bool is_last = (idx + 1 >= ids.size());
                ImGui::BeginDisabled(is_last);
                if (ImGui::SmallButton((i18n.tr("tagging.move_down") + "##ed_dn").c_str())) {
                    (void)board.reorderButton(btn.id, static_cast<int>(idx) + 1);
                    if (db != nullptr && db->isOpen()) {
                        (void)board.saveToDatabase(*db, true);
                    }
                    if (callbacks.on_toast) {
                        callbacks.on_toast(i18n.tr("toasts.button_moved_down"), false);
                    }
                }
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && is_last) {
                    ImGui::SetTooltip("%s", i18n.tr("tooltips.already_at_bottom").c_str());
                }
                ImGui::SameLine();
                ImGui::PushStyleColor(ImGuiCol_Button, pal.negative);
                ImGui::PushStyleColor(ImGuiCol_Text, pal.accent_text);
                if (ImGui::SmallButton((i18n.tr("tagging.delete_button") + "##ed_del").c_str())) {
                    const std::string del_label = btn.label;
                    (void)board.removeButton(btn.id);
                    editing_button_id_.clear();
                    if (db != nullptr && db->isOpen()) {
                        (void)board.saveToDatabase(*db, true);
                    }
                    if (callbacks.on_toast) {
                        callbacks.on_toast(i18n.tr("toasts.button_deleted") + ": " + del_label, false);
                    }
                }
                ImGui::PopStyleColor(2);

                ImGui::Unindent(8.0f);
                ImGui::Spacing();
            }

            ImGui::PopID();
        }
    }
    ImGui::EndChild();
}

} // namespace replaylark
