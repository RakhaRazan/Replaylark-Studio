#include "ui/CommandPaletteModal.hpp"
#include "ui/IconsLucide.hpp"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>

namespace replaylark {

namespace {

std::string toLowerAscii(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

bool isWordBoundaryChar(char c) noexcept {
    return c == ' ' || c == '-' || c == '_' || c == '/' || c == '.' || c == ':' || c == '(' || c == '[';
}

const char* categoryLabelKey(PaletteCategory cat) noexcept {
    switch (cat) {
        case PaletteCategory::Clips:      return "command_palette.cat_clips";
        case PaletteCategory::Workspaces: return "command_palette.cat_workspaces";
        case PaletteCategory::Actions:    return "command_palette.cat_actions";
        case PaletteCategory::Settings:   return "command_palette.cat_settings";
    }
    return "command_palette.cat_actions";
}

} // namespace

void CommandPaletteModal::open() {
    is_open_ = true;
    open_popup_req_ = true;
    focus_input_req_ = true;
    query_buf_[0] = '\0';
    last_query_.clear();
    selected_index_ = 0;
}

void CommandPaletteModal::close() {
    is_open_ = false;
    open_popup_req_ = false;
    focus_input_req_ = false;
}

void CommandPaletteModal::toggle() {
    if (is_open_) {
        close();
    } else {
        open();
    }
}

int CommandPaletteModal::fuzzyScore(const std::string& query, const std::string& candidate) {
    if (query.empty()) {
        return 1;
    }
    if (candidate.empty()) {
        return 0;
    }

    const std::string q = toLowerAscii(query);
    const std::string c = toLowerAscii(candidate);

    // 1. Exact prefix match (highest priority)
    if (c.size() >= q.size() && c.compare(0, q.size(), q) == 0) {
        const int len_bonus = std::max(0, 60 - static_cast<int>(c.size() - q.size()));
        return 1000 + len_bonus;
    }

    // 2. Word-boundary prefix match
    size_t pos = c.find(q);
    if (pos != std::string::npos) {
        bool word_boundary = (pos == 0) || isWordBoundaryChar(c[pos - 1]);
        size_t search_pos = pos;
        while (!word_boundary && search_pos != std::string::npos) {
            search_pos = c.find(q, search_pos + 1);
            if (search_pos != std::string::npos && isWordBoundaryChar(c[search_pos - 1])) {
                word_boundary = true;
                pos = search_pos;
            }
        }
        if (word_boundary) {
            return 750 - std::min(150, static_cast<int>(pos) * 2);
        }
        // 3. Substring match
        return 500 - std::min(150, static_cast<int>(pos) * 2);
    }

    // 4. Ordered subsequence match
    size_t qi = 0;
    int first_match = -1;
    int last_match = -1;
    int consecutive_bonus = 0;
    int boundary_bonus = 0;
    for (size_t ci = 0; ci < c.size() && qi < q.size(); ++ci) {
        if (c[ci] == q[qi]) {
            if (first_match < 0) {
                first_match = static_cast<int>(ci);
            }
            if (last_match >= 0 && static_cast<int>(ci) == last_match + 1) {
                consecutive_bonus += 15;
            }
            if (ci == 0 || isWordBoundaryChar(c[ci - 1])) {
                boundary_bonus += 20;
            }
            last_match = static_cast<int>(ci);
            ++qi;
        }
    }
    if (qi < q.size()) {
        return 0;
    }
    const int span = std::max(1, last_match - first_match + 1);
    const int tightness = std::max(0, 80 - (span - static_cast<int>(q.size())) * 3);
    return 200 + std::min(120, consecutive_bonus) + std::min(80, boundary_bonus) + tightness;
}

void CommandPaletteModal::render(
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    const std::vector<CommandPaletteItem>& items
) {
    // Execute any queued command cleanly on the frame after the modal closed.
    if (pending_action_) {
        auto act = std::move(pending_action_);
        pending_action_ = nullptr;
        act();
    }

    if (!is_open_) {
        return;
    }

    const ThemePalette& pal = theme.palette();
    const UiMetrics& m = theme.metrics();
    const float s = theme.dpiScale();

    constexpr const char* kPopupId = "###CommandPaletteModal";
    if (open_popup_req_) {
        ImGui::OpenPopup(kPopupId);
        open_popup_req_ = false;
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float modal_w = std::min(std::round(580.0f * s), vp->Size.x - std::round(48.0f * s));
    const float modal_h = std::min(std::round(440.0f * s), vp->Size.y - std::round(96.0f * s));
    const ImVec2 modal_pos(
        vp->Pos.x + (vp->Size.x - modal_w) * 0.5f,
        vp->Pos.y + std::max(std::round(56.0f * s), vp->Size.y * 0.14f)
    );

    ImGui::SetNextWindowPos(modal_pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(modal_w, modal_h), ImGuiCond_Always);

    Ui::PushPopupStyle(theme);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, pal.bg_panel);
    ImGui::PushStyleColor(ImGuiCol_Border, pal.border);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.sp_12, m.sp_12));

    constexpr ImGuiWindowFlags kModalFlags =
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse;

    bool modal_open = true;
    if (ImGui::BeginPopupModal(kPopupId, &modal_open, kModalFlags)) {
        // Close immediately on Esc or clicking outside modal bounds.
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            close();
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(2);
            Ui::PopPopupStyle();
            return;
        }
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            const ImVec2 mp = ImGui::GetIO().MousePos;
            const ImVec2 wmin = ImGui::GetWindowPos();
            const ImVec2 wsize = ImGui::GetWindowSize();
            const bool inside =
                mp.x >= wmin.x && mp.x <= wmin.x + wsize.x &&
                mp.y >= wmin.y && mp.y <= wmin.y + wsize.y;
            if (!inside) {
                close();
                ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
                ImGui::PopStyleVar();
                ImGui::PopStyleColor(2);
                Ui::PopPopupStyle();
                return;
            }
        }

        // Top search input row
        const float input_h = std::round(36.0f * s);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(m.sp_12, std::max(4.0f, (input_h - ImGui::GetTextLineHeight()) * 0.5f)));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, pal.bg_app);
        ImGui::PushStyleColor(ImGuiCol_Border, pal.accent);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
        ImGui::SetNextItemWidth(-1.0f);
        if (focus_input_req_) {
            ImGui::SetKeyboardFocusHere();
            focus_input_req_ = false;
        }
        const std::string hint = i18n.tr("command_palette.placeholder");
        ImGui::InputTextWithHint("##CommandPaletteQuery", hint.c_str(), query_buf_, sizeof(query_buf_));
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(2);

        const std::string query_str(query_buf_);
        if (query_str != last_query_) {
            last_query_ = query_str;
            selected_index_ = 0;
        }

        // Score & group matching items
        struct ScoredItem {
            const CommandPaletteItem* item = nullptr;
            int score = 0;
            size_t orig_idx = 0;
        };

        std::array<std::vector<ScoredItem>, 4> grouped;
        for (size_t i = 0; i < items.size(); ++i) {
            const auto& it = items[i];
            // Tagged Clips appear only when query >= 1 character.
            if (it.category == PaletteCategory::Clips && query_str.empty()) {
                continue;
            }
            int best_score = 0;
            if (query_str.empty()) {
                best_score = 1;
            } else {
                const int s_title = fuzzyScore(query_str, it.title);
                const int s_sub = fuzzyScore(query_str, it.subtitle);
                const int s_extra = fuzzyScore(query_str, it.search_text);
                best_score = std::max({
                    s_title > 0 ? (s_title + 50) : 0,
                    s_sub,
                    s_extra > 0 ? std::max(1, s_extra - 40) : 0
                });
            }
            if (best_score > 0) {
                const size_t cat_idx = static_cast<size_t>(it.category);
                if (cat_idx < grouped.size()) {
                    grouped[cat_idx].push_back(ScoredItem{&it, best_score, i});
                }
            }
        }

        if (!query_str.empty()) {
            for (auto& vec : grouped) {
                std::stable_sort(vec.begin(), vec.end(), [](const ScoredItem& a, const ScoredItem& b) {
                    if (a.score != b.score) {
                        return a.score > b.score;
                    }
                    return a.orig_idx < b.orig_idx;
                });
            }
        }

        // Flatten in category order: Clips -> Workspaces -> Actions -> Settings
        std::vector<const CommandPaletteItem*> flat_items;
        flat_items.reserve(items.size());
        for (const auto& vec : grouped) {
            for (const auto& sc : vec) {
                flat_items.push_back(sc.item);
            }
        }

        const int total_count = static_cast<int>(flat_items.size());
        if (total_count == 0) {
            selected_index_ = 0;
        } else {
            selected_index_ = std::clamp(selected_index_, 0, total_count - 1);
            if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, true)) {
                selected_index_ = (selected_index_ + 1) % total_count;
            } else if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, true)) {
                selected_index_ = (selected_index_ - 1 + total_count) % total_count;
            }
        }

        bool trigger_selected = false;
        if (total_count > 0 &&
            (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false))) {
            trigger_selected = true;
        }

        ImGui::Dummy(ImVec2(0.0f, m.sp_4));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(0.0f, m.sp_4));

        const float footer_h = std::round(24.0f * s);
        const float list_h = std::max(80.0f, ImGui::GetContentRegionAvail().y - footer_h - m.sp_8);

        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_app);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.sp_8, m.sp_8));
        if (ImGui::BeginChild("##CommandPaletteList", ImVec2(-1.0f, list_h), ImGuiChildFlags_Border)) {
            if (total_count == 0) {
                ImGui::Dummy(ImVec2(0.0f, m.sp_16));
                const std::string empty_msg = i18n.tr("command_palette.empty_results");
                const float tw = ImGui::CalcTextSize(empty_msg.c_str()).x;
                ImGui::SetCursorPosX(std::max(0.0f, (ImGui::GetContentRegionAvail().x - tw) * 0.5f));
                ImGui::TextColored(pal.text_secondary, "%s", empty_msg.c_str());
            } else {
                ImDrawList* dl = ImGui::GetWindowDrawList();
                const float row_h = std::round(34.0f * s);
                int flat_idx = 0;

                for (size_t c = 0; c < grouped.size(); ++c) {
                    if (grouped[c].empty()) {
                        continue;
                    }
                    if (flat_idx > 0) {
                        ImGui::Dummy(ImVec2(0.0f, m.sp_4));
                    }
                    ImGui::PushFont(theme.fontCaption());
                    ImGui::TextColored(
                        pal.text_secondary,
                        "%s",
                        i18n.tr(categoryLabelKey(static_cast<PaletteCategory>(c))).c_str()
                    );
                    ImGui::PopFont();
                    ImGui::Dummy(ImVec2(0.0f, 2.0f));

                    for (const auto& sc : grouped[c]) {
                        const CommandPaletteItem& it = *sc.item;
                        const bool is_sel = (flat_idx == selected_index_);
                        const float row_w = ImGui::GetContentRegionAvail().x;
                        const ImVec2 row_pos = ImGui::GetCursorScreenPos();

                        ImGui::PushID(flat_idx);
                        ImGui::BeginDisabled(!it.enabled);
                        const bool clicked = ImGui::InvisibleButton("##PalRow", ImVec2(row_w, row_h));
                        const bool hovered = ImGui::IsItemHovered();
                        ImGui::EndDisabled();

                        if (hovered && ImGui::GetIO().MouseDelta.y != 0.0f) {
                            selected_index_ = flat_idx;
                        }
                        if (is_sel && (ImGui::IsKeyPressed(ImGuiKey_DownArrow, true) || ImGui::IsKeyPressed(ImGuiKey_UpArrow, true))) {
                            ImGui::SetScrollHereY(0.5f);
                        }

                        if (is_sel) {
                            dl->AddRectFilled(
                                row_pos,
                                ImVec2(row_pos.x + row_w, row_pos.y + row_h),
                                ThemePalette::toU32(pal.accent_subtle),
                                m.radius_control
                            );
                            dl->AddRect(
                                row_pos,
                                ImVec2(row_pos.x + row_w, row_pos.y + row_h),
                                ThemePalette::toU32(pal.accent),
                                m.radius_control,
                                0,
                                1.0f
                            );
                        } else if (hovered && it.enabled) {
                            dl->AddRectFilled(
                                row_pos,
                                ImVec2(row_pos.x + row_w, row_pos.y + row_h),
                                ThemePalette::toU32(pal.bg_control_hover),
                                m.radius_control
                            );
                        }

                        float tx = row_pos.x + m.sp_12;
                        const ImVec4 title_col = !it.enabled
                            ? pal.text_secondary
                            : (is_sel ? pal.text_primary : pal.text_primary);
                        const float text_y = row_pos.y + (row_h - ImGui::GetTextLineHeight()) * 0.5f;

                        if (it.icon != nullptr && it.icon[0] != '\0') {
                            dl->AddText(
                                ImVec2(tx, text_y),
                                ThemePalette::toU32(is_sel ? pal.accent : pal.text_secondary),
                                it.icon
                            );
                            tx += std::round(22.0f * s);
                        }

                        // Right-aligned subtle shortcut pill
                        float right_limit = row_pos.x + row_w - m.sp_12;
                        if (!it.shortcut.empty()) {
                            ImFont* cap_font = theme.fontCaption();
                            const float cap_sz = cap_font->FontSize;
                            const ImVec2 sc_sz = cap_font->CalcTextSizeA(cap_sz, FLT_MAX, 0.0f, it.shortcut.c_str());
                            const float pill_pad_x = std::round(7.0f * s);
                            const float pill_h = std::round(20.0f * s);
                            const float pill_w = sc_sz.x + pill_pad_x * 2.0f;
                            const float pill_x = right_limit - pill_w;
                            const float pill_y = row_pos.y + (row_h - pill_h) * 0.5f;
                            dl->AddRectFilled(
                                ImVec2(pill_x, pill_y),
                                ImVec2(pill_x + pill_w, pill_y + pill_h),
                                ThemePalette::toU32(is_sel ? pal.bg_panel : pal.bg_control),
                                4.0f
                            );
                            dl->AddRect(
                                ImVec2(pill_x, pill_y),
                                ImVec2(pill_x + pill_w, pill_y + pill_h),
                                ThemePalette::toU32(pal.border),
                                4.0f,
                                0,
                                1.0f
                            );
                            dl->AddText(
                                cap_font,
                                cap_sz,
                                ImVec2(pill_x + pill_pad_x, pill_y + (pill_h - sc_sz.y) * 0.5f),
                                ThemePalette::toU32(pal.text_secondary),
                                it.shortcut.c_str()
                            );
                            right_limit = pill_x - m.sp_8;
                        }

                        dl->PushClipRect(ImVec2(tx, row_pos.y), ImVec2(right_limit, row_pos.y + row_h), true);
                        dl->AddText(ImVec2(tx, text_y), ThemePalette::toU32(title_col), it.title.c_str());
                        if (!it.subtitle.empty()) {
                            const float title_w = ImGui::CalcTextSize(it.title.c_str()).x;
                            const float sub_x = tx + title_w + m.sp_8;
                            if (sub_x < right_limit - 16.0f) {
                                ImFont* cap_font = theme.fontCaption();
                                const float cap_sz = cap_font->FontSize;
                                const float sub_y = row_pos.y + (row_h - cap_sz) * 0.5f;
                                dl->AddText(
                                    cap_font,
                                    cap_sz,
                                    ImVec2(sub_x, sub_y),
                                    ThemePalette::toU32(pal.text_secondary),
                                    it.subtitle.c_str()
                                );
                            }
                        }
                        dl->PopClipRect();

                        if (clicked && it.enabled && it.on_execute) {
                            pending_action_ = it.on_execute;
                            close();
                            ImGui::CloseCurrentPopup();
                        }

                        ImGui::PopID();
                        ++flat_idx;
                    }
                }
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        if (trigger_selected && selected_index_ >= 0 && selected_index_ < total_count) {
            const CommandPaletteItem* chosen = flat_items[static_cast<size_t>(selected_index_)];
            if (chosen != nullptr && chosen->enabled && chosen->on_execute) {
                pending_action_ = chosen->on_execute;
                close();
                ImGui::CloseCurrentPopup();
            }
        }

        // Subtle footer navigation hint
        ImGui::Dummy(ImVec2(0.0f, m.sp_4));
        ImGui::PushFont(theme.fontCaption());
        ImGui::TextColored(pal.text_secondary, "%s", i18n.tr("command_palette.hint_nav").c_str());
        ImGui::PopFont();

        ImGui::EndPopup();
    } else {
        close();
    }

    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
    Ui::PopPopupStyle();
}

} // namespace replaylark
