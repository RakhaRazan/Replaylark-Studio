#include "ui/ToastManager.hpp"
#include "ui/IconsLucide.hpp"

#include <imgui.h>

#include <algorithm>
#include <cmath>

namespace replaylark {

namespace {

ImVec4 withAlpha(const ImVec4& c, float alpha) noexcept {
    return ImVec4(c.x, c.y, c.z, std::clamp(c.w * alpha, 0.0f, 1.0f));
}

ImVec4 accentForKind(ToastKind kind, const ThemePalette& pal) noexcept {
    switch (kind) {
        case ToastKind::Success: return pal.semantic_positive;
        case ToastKind::Warning: return pal.semantic_transition;
        case ToastKind::Error:   return pal.semantic_negative;
        case ToastKind::Info:
        default:                 return pal.accent;
    }
}

const char* iconForKind(ToastKind kind) noexcept {
    switch (kind) {
        case ToastKind::Success: return icons::kCheck;
        case ToastKind::Warning: return icons::kActivity;
        case ToastKind::Error:   return icons::kX;
        case ToastKind::Info:
        default:                 return icons::kSparkles;
    }
}

bool pointInRect(const ImVec2& p, const ImVec2& rmin, const ImVec2& rmax) noexcept {
    return p.x >= rmin.x && p.x <= rmax.x && p.y >= rmin.y && p.y <= rmax.y;
}

} // namespace

void ToastManager::push(
    const std::string& message,
    ToastKind kind,
    double duration_sec,
    std::optional<ToastAction> action
) {
    if (message.empty()) {
        return;
    }

    const double clamped_dur = std::clamp(duration_sec, 1.0, 10.0);

    // Deduplicate identical consecutive toast by refreshing its timer instead of spamming stack.
    if (!entries_.empty() && entries_.back().message == message && entries_.back().kind == kind) {
        entries_.back().duration_sec = clamped_dur;
        entries_.back().remaining_sec = clamped_dur;
        entries_.back().action = std::move(action);
        return;
    }

    ToastEntry entry;
    entry.id = next_id_++;
    entry.message = message;
    entry.kind = kind;
    entry.created_time_sec = -1.0;
    entry.duration_sec = clamped_dur;
    entry.remaining_sec = clamped_dur;
    entry.action = std::move(action);
    entries_.push_back(std::move(entry));

    while (entries_.size() > kMaxVisible) {
        entries_.erase(entries_.begin());
    }
}

void ToastManager::render(
    const ThemeManager& theme,
    float viewport_w,
    float viewport_h,
    float bottom_margin_px
) {
    if (entries_.empty() || viewport_w <= 10.0f || viewport_h <= 10.0f) {
        return;
    }

    const double now = ImGui::GetTime();
    double dt = 0.0;
    if (last_frame_time_sec_ >= 0.0 && now >= last_frame_time_sec_) {
        dt = std::min(0.25, now - last_frame_time_sec_);
    }
    last_frame_time_sec_ = now;

    const ThemePalette& pal = theme.palette();
    const UiMetrics& m = theme.metrics();
    const float dpi = std::max(1.0f, theme.dpiScale());

    ImDrawList* dl = ImGui::GetForegroundDrawList();
    if (dl == nullptr) {
        return;
    }

    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool mouse_clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    const float right_margin = std::round(14.0f * dpi);
    const float gap_y = std::round(8.0f * dpi);
    const float max_pill_w = std::min(std::round(400.0f * dpi), std::max(220.0f, viewport_w - right_margin * 2.0f));
    const float min_pill_w = std::round(220.0f * dpi);
    const float pad_x = std::round(12.0f * dpi);
    const float pad_y = std::round(9.0f * dpi);
    const float stripe_w = std::round(4.0f * dpi);
    const float radius = std::max(6.0f, m.radius_panel);

    ImFont* font = theme.fontBody() != nullptr ? theme.fontBody() : ImGui::GetFont();
    const float font_sz = ImGui::GetFontSize();

    float cur_bottom_y = viewport_h - bottom_margin_px - std::round(12.0f * dpi);

    // Render newest toast closest to the bottom-right corner and stack older ones upward.
    std::vector<uint64_t> dismiss_ids;
    std::function<void()> pending_action_cb;

    for (size_t rev = 0; rev < entries_.size(); ++rev) {
        const size_t idx = entries_.size() - 1 - rev;
        ToastEntry& e = entries_[idx];
        if (e.created_time_sec < 0.0) {
            e.created_time_sec = now;
        }

        const char* icon = iconForKind(e.kind);
        const ImVec2 icon_sz = font->CalcTextSizeA(font_sz, FLT_MAX, 0.0f, icon);
        const ImVec2 close_sz = font->CalcTextSizeA(font_sz * 0.9f, FLT_MAX, 0.0f, icons::kX);

        float action_w = 0.0f;
        const bool has_action = e.action.has_value() && !e.action->label.empty() && e.action->callback;
        if (has_action) {
            const ImVec2 act_sz = font->CalcTextSizeA(font_sz * 0.92f, FLT_MAX, 0.0f, e.action->label.c_str());
            action_w = act_sz.x + std::round(16.0f * dpi) + std::round(8.0f * dpi);
        }

        const float fixed_w =
            stripe_w + pad_x + icon_sz.x + std::round(8.0f * dpi) +
            action_w + std::round(8.0f * dpi) + close_sz.x + pad_x;
        const float max_text_w = std::max(80.0f, max_pill_w - fixed_w);
        const ImVec2 text_sz = font->CalcTextSizeA(font_sz, FLT_MAX, max_text_w, e.message.c_str());

        const float pill_w = std::clamp(fixed_w + text_sz.x, min_pill_w, max_pill_w);
        const float content_h = std::max(text_sz.y, std::max(icon_sz.y, std::round(20.0f * dpi)));
        const float pill_h = content_h + pad_y * 2.0f;

        // Slide-in & fade-out factors
        const double age = std::max(0.0, now - e.created_time_sec);
        const float slide_t = static_cast<float>(std::clamp(age / kSlideInSec, 0.0, 1.0));
        const float ease_slide = 1.0f - (1.0f - slide_t) * (1.0f - slide_t);
        const float slide_offset_x = (1.0f - ease_slide) * std::round(24.0f * dpi);

        const float fade_alpha = (e.remaining_sec < kFadeOutSec)
            ? static_cast<float>(std::clamp(e.remaining_sec / kFadeOutSec, 0.0, 1.0))
            : 1.0f;
        const float alpha = fade_alpha * ease_slide;

        const ImVec2 p_max(viewport_w - right_margin + slide_offset_x, cur_bottom_y);
        const ImVec2 p_min(p_max.x - pill_w, p_max.y - pill_h);

        const bool hovered = pointInRect(mouse, p_min, p_max);
        if (!hovered) {
            e.remaining_sec -= dt;
        }

        const ImVec4 sev_col = accentForKind(e.kind, pal);

        // Soft drop shadow
        dl->AddRectFilled(
            ImVec2(p_min.x + 1.0f, p_min.y + 3.0f),
            ImVec2(p_max.x + 1.0f, p_max.y + 3.0f),
            ThemePalette::toU32(ImVec4(0.0f, 0.0f, 0.0f, (pal.is_dark ? 0.36f : 0.14f) * alpha)),
            radius
        );

        // Pill surface
        ImVec4 bg_col = hovered ? pal.bg_control_hover : pal.bg_panel;
        bg_col.w = 0.97f;
        dl->AddRectFilled(p_min, p_max, ThemePalette::toU32(withAlpha(bg_col, alpha)), radius);

        // Left severity accent stripe
        dl->AddRectFilled(
            p_min,
            ImVec2(p_min.x + stripe_w, p_max.y),
            ThemePalette::toU32(withAlpha(sev_col, alpha)),
            radius,
            ImDrawFlags_RoundCornersLeft
        );

        // Subtle outer border
        ImVec4 border_col = hovered ? sev_col : pal.border;
        dl->AddRect(
            p_min,
            p_max,
            ThemePalette::toU32(withAlpha(border_col, alpha)),
            radius,
            0,
            1.0f
        );

        // Leading severity icon
        const float icon_x = p_min.x + stripe_w + pad_x;
        const float icon_y = p_min.y + (pill_h - icon_sz.y) * 0.5f;
        dl->AddText(font, font_sz, ImVec2(icon_x, icon_y), ThemePalette::toU32(withAlpha(sev_col, alpha)), icon);

        // Message body
        const float text_x = icon_x + icon_sz.x + std::round(8.0f * dpi);
        const float text_y = p_min.y + (pill_h - text_sz.y) * 0.5f;
        dl->AddText(
            font,
            font_sz,
            ImVec2(text_x, text_y),
            ThemePalette::toU32(withAlpha(pal.text_primary, alpha)),
            e.message.c_str(),
            nullptr,
            max_text_w
        );

        // Close X glyph at right
        const float close_x = p_max.x - pad_x - close_sz.x;
        const float close_y = p_min.y + (pill_h - close_sz.y) * 0.5f;
        dl->AddText(
            font,
            font_sz * 0.9f,
            ImVec2(close_x, close_y),
            ThemePalette::toU32(withAlpha(hovered ? pal.text_primary : pal.text_secondary, alpha)),
            icons::kX
        );

        // Optional action button (e.g. Undo)
        bool clicked_action = false;
        if (has_action) {
            const float btn_h = std::round(22.0f * dpi);
            const float btn_w = action_w - std::round(8.0f * dpi);
            const ImVec2 act_max(close_x - std::round(8.0f * dpi), p_min.y + (pill_h + btn_h) * 0.5f);
            const ImVec2 act_min(act_max.x - btn_w, act_max.y - btn_h);
            const bool act_hov = pointInRect(mouse, act_min, act_max);

            dl->AddRectFilled(
                act_min,
                act_max,
                ThemePalette::toU32(withAlpha(act_hov ? pal.accent_hover : pal.accent, alpha)),
                m.radius_control
            );
            const ImVec2 act_txt_sz = font->CalcTextSizeA(font_sz * 0.92f, FLT_MAX, 0.0f, e.action->label.c_str());
            dl->AddText(
                font,
                font_sz * 0.92f,
                ImVec2(act_min.x + (btn_w - act_txt_sz.x) * 0.5f, act_min.y + (btn_h - act_txt_sz.y) * 0.5f),
                ThemePalette::toU32(withAlpha(pal.accent_text, alpha)),
                e.action->label.c_str()
            );

            if (mouse_clicked && act_hov) {
                clicked_action = true;
                pending_action_cb = e.action->callback;
                dismiss_ids.push_back(e.id);
            }
        }

        // Click anywhere on pill to dismiss immediately
        if (!clicked_action && mouse_clicked && hovered) {
            dismiss_ids.push_back(e.id);
        }

        // Thin remaining-time progress bar along bottom edge
        const float progress = static_cast<float>(std::clamp(e.remaining_sec / std::max(0.1, e.duration_sec), 0.0, 1.0));
        const float prog_x0 = p_min.x + stripe_w;
        const float prog_x1 = prog_x0 + (pill_w - stripe_w - 2.0f) * progress;
        if (prog_x1 > prog_x0) {
            dl->AddLine(
                ImVec2(prog_x0, p_max.y - 1.5f),
                ImVec2(prog_x1, p_max.y - 1.5f),
                ThemePalette::toU32(withAlpha(sev_col, 0.55f * alpha)),
                2.0f
            );
        }

        if (e.remaining_sec <= 0.0) {
            dismiss_ids.push_back(e.id);
        }

        cur_bottom_y = p_min.y - gap_y;
    }

    if (!dismiss_ids.empty()) {
        entries_.erase(
            std::remove_if(
                entries_.begin(),
                entries_.end(),
                [&](const ToastEntry& item) {
                    return std::find(dismiss_ids.begin(), dismiss_ids.end(), item.id) != dismiss_ids.end();
                }
            ),
            entries_.end()
        );
    }

    if (pending_action_cb) {
        pending_action_cb();
    }
}

} // namespace replaylark
