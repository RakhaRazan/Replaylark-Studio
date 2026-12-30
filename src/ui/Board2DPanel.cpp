#include "ui/Board2DPanel.hpp"
#include "ui/IconsLucide.hpp"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace replaylark {

namespace {

constexpr float kPi = 3.14159265358979323846f;

void pushAccentButton(const ThemePalette& pal) {
    ImGui::PushStyleColor(ImGuiCol_Button, pal.accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.accent_hover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.accent_active);
    ImGui::PushStyleColor(ImGuiCol_Text, pal.accent_text);
}

void popAccentButton() {
    ImGui::PopStyleColor(4);
}

ImVec2 toIm(Vec2 p) noexcept {
    return ImVec2(p.x, p.y);
}

void drawDashedPolylineImGui(
    ImDrawList* dl,
    const std::vector<Vec2>& pts,
    ImU32 col,
    float thickness,
    float dash_len,
    float gap_len
) {
    if (pts.size() < 2) {
        return;
    }
    const float cycle = std::max(2.0f, dash_len + gap_len);
    float dist_acc = 0.0f;
    for (size_t i = 0; i + 1 < pts.size(); ++i) {
        const Vec2 a = pts[i];
        const Vec2 b = pts[i + 1];
        const float dx = b.x - a.x;
        const float dy = b.y - a.y;
        const float seg_len = std::hypot(dx, dy);
        if (seg_len < 0.5f) {
            continue;
        }
        const float ux = dx / seg_len;
        const float uy = dy / seg_len;
        float pos = 0.0f;
        while (pos < seg_len) {
            const float phase = std::fmod(dist_acc, cycle);
            if (phase < dash_len) {
                const float draw_len = std::min(dash_len - phase, seg_len - pos);
                dl->AddLine(
                    ImVec2(a.x + ux * pos, a.y + uy * pos),
                    ImVec2(a.x + ux * (pos + draw_len), a.y + uy * (pos + draw_len)),
                    col,
                    thickness
                );
                pos += draw_len;
                dist_acc += draw_len;
            } else {
                const float skip_len = std::min(cycle - phase, seg_len - pos);
                pos += skip_len;
                dist_acc += skip_len;
            }
        }
    }
}

void drawArrowHeadImGui(
    ImDrawList* dl,
    Vec2 from,
    Vec2 tip,
    ImU32 col,
    float head_len
) {
    const float dx = tip.x - from.x;
    const float dy = tip.y - from.y;
    const float len = std::hypot(dx, dy);
    if (len < 1.0f) {
        return;
    }
    const float ux = dx / len;
    const float uy = dy / len;
    const float px = -uy;
    const float py = ux;
    const float hw = head_len * 0.44f;
    const Vec2 base{tip.x - ux * head_len, tip.y - uy * head_len};
    dl->AddTriangleFilled(
        toIm(tip),
        ImVec2(base.x + px * hw, base.y + py * hw),
        ImVec2(base.x - px * hw, base.y - py * hw),
        col
    );
}

void copyStringToBuf(const std::string& src, char* dst, size_t dst_size) noexcept {
    if (dst == nullptr || dst_size == 0) {
        return;
    }
    const size_t n = std::min(src.size(), dst_size - 1);
    if (n > 0) {
        std::memcpy(dst, src.data(), n);
    }
    dst[n] = '\0';
}

Vec2 clampPitchPos(Vec2 p, float len_m, float wid_m, float margin_m = 0.8f) noexcept {
    const float mx = std::min(margin_m, len_m * 0.2f);
    const float my = std::min(margin_m, wid_m * 0.2f);
    return Vec2{
        std::clamp(p.x, mx, std::max(mx, len_m - mx)),
        std::clamp(p.y, my, std::max(my, wid_m - my))
    };
}

} // namespace

void Board2DPanel::resetSelection() noexcept {
    selected_token_id_.clear();
    selected_ann_id_.clear();
    ball_selected_ = false;
    drag_mode_ = DragMode::None;
    drag_target_id_.clear();
    synced_token_id_.clear();
    synced_ann_id_.clear();
}

void Board2DPanel::stopPlayback() noexcept {
    is_playing_ = false;
    playhead_ms_ = 0;
}

void Board2DPanel::syncActiveBoardState(std::vector<board2d::BoardDocument>& documents) {
    board2d::BoardDocument::ensureValidDocumentList(documents, active_doc_index_, active_step_index_);
    const auto& active_doc = documents[active_doc_index_];
    if (synced_doc_id_ != active_doc.id) {
        copyStringToBuf(active_doc.name, doc_name_buf_, sizeof(doc_name_buf_));
        copyStringToBuf(active_doc.keyframes[active_step_index_].caption, caption_buf_, sizeof(caption_buf_));
        synced_doc_id_ = active_doc.id;
        synced_step_idx_ = active_step_index_;
        synced_token_id_.clear();
        synced_ann_id_.clear();
    } else if (synced_step_idx_ != active_step_index_) {
        copyStringToBuf(active_doc.keyframes[active_step_index_].caption, caption_buf_, sizeof(caption_buf_));
        synced_step_idx_ = active_step_index_;
        synced_token_id_.clear();
        synced_ann_id_.clear();
    }
}

void Board2DPanel::queueBoardAction(PendingBoardAction action, size_t select_index) noexcept {
    pending_action_ = action;
    pending_select_index_ = select_index;
}

bool Board2DPanel::applyPendingAction(
    std::vector<board2d::BoardDocument>& documents,
    ProjectDatabase* db,
    const LocalizationManager* i18n,
    const Board2DPanelCallbacks& cb
) {
    const PendingBoardAction action = pending_action_;
    const size_t select_idx = pending_select_index_;
    pending_action_ = PendingBoardAction::None;
    pending_select_index_ = 0;

    if (action == PendingBoardAction::None) {
        return false;
    }

    auto tr = [i18n](const char* key, const char* fallback) -> std::string {
        if (i18n == nullptr) {
            return std::string(fallback);
        }
        const std::string v = i18n->tr(key);
        return (v.empty() || v == key) ? std::string(fallback) : v;
    };

    switch (action) {
        case PendingBoardAction::CreateNew: {
            const auto res = board2d::BoardDocument::createNewInList(documents, db, "Tactical Play");
            active_doc_index_ = res.active_index;
            active_step_index_ = 0;
            stopPlayback();
            resetSelection();
            synced_doc_id_.clear();
            synced_step_idx_ = static_cast<size_t>(-1);
            syncActiveBoardState(documents);
            if (cb.on_toast) {
                if (!res.db_error.empty()) {
                    cb.on_toast(tr("toasts.board2d_created", "Board created") + " (DB: " + res.db_error + ")");
                } else {
                    cb.on_toast(tr("toasts.board2d_created", "Board created"));
                }
            }
            return res.mutated;
        }
        case PendingBoardAction::DuplicateActive: {
            const std::string copy_suffix = tr("board2d.copy_suffix", " (Copy)");
            const auto res = board2d::BoardDocument::duplicateInList(documents, active_doc_index_, db, copy_suffix);
            active_doc_index_ = res.active_index;
            active_step_index_ = 0;
            stopPlayback();
            resetSelection();
            synced_doc_id_.clear();
            synced_step_idx_ = static_cast<size_t>(-1);
            syncActiveBoardState(documents);
            if (cb.on_toast) {
                if (!res.db_error.empty()) {
                    cb.on_toast(tr("toasts.board2d_duplicated", "Board duplicated") + " (DB: " + res.db_error + ")");
                } else {
                    cb.on_toast(tr("toasts.board2d_duplicated", "Board duplicated"));
                }
            }
            return res.mutated;
        }
        case PendingBoardAction::DeleteActive: {
            if (documents.size() <= 1) {
                syncActiveBoardState(documents);
                return false;
            }
            std::function<Result<void>(const std::string&)> del_hook;
            if (cb.on_delete_document) {
                del_hook = [&cb](const std::string& del_id) -> Result<void> {
                    cb.on_delete_document(del_id);
                    return Result<void>::success();
                };
            }
            const auto res = board2d::BoardDocument::deleteFromList(documents, active_doc_index_, db, del_hook);
            active_doc_index_ = res.active_index;
            active_step_index_ = 0;
            stopPlayback();
            resetSelection();
            synced_doc_id_.clear();
            synced_step_idx_ = static_cast<size_t>(-1);
            syncActiveBoardState(documents);
            if (cb.on_toast && res.mutated) {
                if (!res.db_error.empty()) {
                    cb.on_toast(tr("toasts.board2d_deleted", "Board deleted") + " (DB: " + res.db_error + ")");
                } else {
                    cb.on_toast(tr("toasts.board2d_deleted", "Board deleted"));
                }
            }
            return res.mutated;
        }
        case PendingBoardAction::SelectIndex: {
            board2d::BoardDocument::ensureValidDocumentList(documents, active_doc_index_, active_step_index_);
            const size_t clamped = std::min(select_idx, documents.size() - 1);
            if (clamped != active_doc_index_) {
                active_doc_index_ = clamped;
                active_step_index_ = 0;
                stopPlayback();
                resetSelection();
                synced_doc_id_.clear();
                synced_step_idx_ = static_cast<size_t>(-1);
                syncActiveBoardState(documents);
                return true;
            }
            return false;
        }
        case PendingBoardAction::None:
        default:
            return false;
    }
}

std::string Board2DPanel::colorFloat3ToHex(const float rgb[3]) {
    const int r = std::clamp(static_cast<int>(std::lround(rgb[0] * 255.0f)), 0, 255);
    const int g = std::clamp(static_cast<int>(std::lround(rgb[1] * 255.0f)), 0, 255);
    const int b = std::clamp(static_cast<int>(std::lround(rgb[2] * 255.0f)), 0, 255);
    char buf[16] = {};
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X", r, g, b);
    return std::string(buf);
}

void Board2DPanel::hexToColorFloat3(const std::string& hex, float out_rgb[3]) noexcept {
    const ImVec4 c = ThemeManager::parseHexColor(hex, ImVec4(0.2f, 0.12f, 0.54f, 1.0f));
    out_rgb[0] = c.x;
    out_rgb[1] = c.y;
    out_rgb[2] = c.z;
}

void Board2DPanel::drawPitchVectorImGui(
    ImDrawList* dl,
    const board2d::BoardPitchRect& rect,
    board2d::PitchMode mode,
    const ThemePalette& pal,
    bool is_mini_preview
) {
    const float L = rect.pitch_length_m;
    const float W = rect.pitch_width_m;
    const ImU32 line_col = ThemePalette::toU32(pal.pitch_lines);
    const float lw = is_mini_preview ? 1.0f : 1.75f;

    // Domain pitch grass with subtle alternating mowed stripes.
    const ImVec4 base_grass = pal.pitch_grass;
    const ImVec4 stripe_grass(
        std::max(0.0f, base_grass.x - 0.03f),
        std::max(0.0f, base_grass.y - 0.04f),
        std::max(0.0f, base_grass.z - 0.02f),
        1.0f
    );
    const ImU32 grass_a = ThemePalette::toU32(base_grass);
    const ImU32 grass_b = ThemePalette::toU32(stripe_grass);

    const int stripes = is_mini_preview ? 6 : (mode == board2d::PitchMode::HalfPitch ? 6 : 10);
    for (int i = 0; i < stripes; ++i) {
        const float x0 = (static_cast<float>(i) / static_cast<float>(stripes)) * L;
        const float x1 = (static_cast<float>(i + 1) / static_cast<float>(stripes)) * L;
        const Vec2 p0 = rect.pitchToPixel({x0, 0.0f});
        const Vec2 p1 = rect.pitchToPixel({x1, W});
        dl->AddRectFilled(
            ImVec2(std::min(p0.x, p1.x), std::min(p0.y, p1.y)),
            ImVec2(std::max(p0.x, p1.x), std::max(p0.y, p1.y)),
            (i % 2 == 0) ? grass_a : grass_b
        );
    }

    auto lineM = [&](Vec2 a, Vec2 b) {
        dl->AddLine(toIm(rect.pitchToPixel(a)), toIm(rect.pitchToPixel(b)), line_col, lw);
    };
    auto rectM = [&](float x0, float y0, float x1, float y1) {
        lineM({x0, y0}, {x1, y0});
        lineM({x1, y0}, {x1, y1});
        lineM({x1, y1}, {x0, y1});
        lineM({x0, y1}, {x0, y0});
    };

    auto arcM = [&](Vec2 center_m, float r_m, float a0_rad, float a1_rad, int segs) {
        std::vector<ImVec2> pts;
        pts.reserve(static_cast<size_t>(segs) + 1);
        for (int i = 0; i <= segs; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(segs);
            const float ang = a0_rad + (a1_rad - a0_rad) * t;
            pts.push_back(toIm(rect.pitchToPixel({
                center_m.x + std::cos(ang) * r_m,
                center_m.y + std::sin(ang) * r_m
            })));
        }
        dl->AddPolyline(pts.data(), static_cast<int>(pts.size()), line_col, ImDrawFlags_None, lw);
    };

    rectM(0.0f, 0.0f, L, W);

    // 4 Corner Quarter-Arcs
    if (!is_mini_preview) {
        const float cr = (mode == board2d::PitchMode::Futsal) ? 0.5f : 1.5f;
        arcM({0.0f, 0.0f}, cr, 0.0f, kPi * 0.5f, 10);
        arcM({L, 0.0f},    cr, kPi * 0.5f, kPi, 10);
        arcM({L, W},       cr, kPi, kPi * 1.5f, 10);
        arcM({0.0f, W},    cr, kPi * 1.5f, kPi * 2.0f, 10);
    }

    if (mode == board2d::PitchMode::HalfPitch) {
        const float cy = W * 0.5f;
        rectM(L - 16.5f, cy - 20.16f, L, cy + 20.16f);
        if (!is_mini_preview) {
            rectM(L - 5.5f, cy - 9.16f, L, cy + 9.16f);
            dl->AddCircleFilled(toIm(rect.pitchToPixel({L - 11.0f, cy})), 2.8f, line_col);
            const float d_half = std::acos(5.5f / 9.15f);
            arcM({L - 11.0f, cy}, 9.15f, kPi - d_half, kPi + d_half, 18);
            rectM(L, cy - 3.66f, L + 1.8f, cy + 3.66f);
        }
        return;
    }

    const float cx = L * 0.5f;
    const float cy = W * 0.5f;
    lineM({cx, 0.0f}, {cx, W});

    const float cc_r = (mode == board2d::PitchMode::Futsal) ? 3.0f
                     : (mode == board2d::PitchMode::MiniSoccer) ? 6.0f
                     : 9.15f;
    dl->AddCircle(
        toIm(rect.pitchToPixel({cx, cy})),
        std::max(3.0f, rect.metersToPixels(cc_r)),
        line_col,
        is_mini_preview ? 16 : 40,
        lw
    );

    const float pa_d = (mode == board2d::PitchMode::Futsal) ? 6.0f
                     : (mode == board2d::PitchMode::MiniSoccer) ? 10.0f
                     : 16.5f;
    const float pa_w = (mode == board2d::PitchMode::Futsal) ? 12.0f
                     : (mode == board2d::PitchMode::MiniSoccer) ? 22.0f
                     : 40.32f;
    rectM(0.0f, cy - pa_w * 0.5f, pa_d, cy + pa_w * 0.5f);
    rectM(L - pa_d, cy - pa_w * 0.5f, L, cy + pa_w * 0.5f);

    if (!is_mini_preview) {
        dl->AddCircleFilled(toIm(rect.pitchToPixel({cx, cy})), 3.0f, line_col);
        const float ga_d = (mode == board2d::PitchMode::Futsal) ? 0.0f
                         : (mode == board2d::PitchMode::MiniSoccer) ? 3.5f
                         : 5.5f;
        const float ga_w = (mode == board2d::PitchMode::Futsal) ? 0.0f
                         : (mode == board2d::PitchMode::MiniSoccer) ? 10.0f
                         : 18.32f;
        if (ga_d > 0.0f) {
            rectM(0.0f, cy - ga_w * 0.5f, ga_d, cy + ga_w * 0.5f);
            rectM(L - ga_d, cy - ga_w * 0.5f, L, cy + ga_w * 0.5f);
        }
        const float p_spot = (mode == board2d::PitchMode::Futsal) ? 6.0f
                           : (mode == board2d::PitchMode::MiniSoccer) ? 8.0f
                           : 11.0f;
        dl->AddCircleFilled(toIm(rect.pitchToPixel({p_spot, cy})), 2.8f, line_col);
        dl->AddCircleFilled(toIm(rect.pitchToPixel({L - p_spot, cy})), 2.8f, line_col);

        // Penalty D-Arcs outside both penalty boxes
        if (mode == board2d::PitchMode::Full11v11) {
            const float d_half = std::acos((pa_d - p_spot) / 9.15f);
            arcM({p_spot, cy},     9.15f, -d_half, d_half, 18);
            arcM({L - p_spot, cy}, 9.15f, kPi - d_half, kPi + d_half, 18);
        } else if (mode == board2d::PitchMode::MiniSoccer) {
            const float d_r = 5.0f;
            const float d_half = std::acos((pa_d - p_spot) / d_r);
            arcM({p_spot, cy},     d_r, -d_half, d_half, 16);
            arcM({L - p_spot, cy}, d_r, kPi - d_half, kPi + d_half, 16);
        }

        const float goal_w = (mode == board2d::PitchMode::Futsal) ? 3.0f
                           : (mode == board2d::PitchMode::MiniSoccer) ? 5.0f
                           : 7.32f;
        const float gd = std::max(1.0f, L * 0.018f);
        rectM(-gd, cy - goal_w * 0.5f, 0.0f, cy + goal_w * 0.5f);
        rectM(L, cy - goal_w * 0.5f, L + gd, cy + goal_w * 0.5f);
    }
}

void Board2DPanel::drawFrameStateImGui(
    ImDrawList* dl,
    const board2d::BoardPitchRect& rect,
    const board2d::BoardFrameState& state,
    const ThemePalette& pal,
    const std::string& selected_token_id,
    const std::string& selected_ann_id,
    bool ball_selected,
    bool is_mini_preview
) {
    drawPitchVectorImGui(dl, rect, state.pitch_mode, pal, is_mini_preview);

    const float scale_ref = std::min(rect.w, rect.h);
    const float stroke_w = is_mini_preview ? 1.2f : std::max(2.2f, scale_ref * 0.0055f);

    // 1. Zones underneath everything.
    for (const auto& ann : state.annotations) {
        if (ann.type != board2d::BoardAnnotationType::ZonePolygon || ann.points_m.size() < 3) {
            continue;
        }
        ImVec4 col_v = ThemeManager::parseHexColor(ann.color_hex, pal.accent);
        const ImU32 stroke_col = ThemePalette::toU32(col_v);
        col_v.w = std::clamp(ann.opacity, 0.08f, 0.75f);
        const ImU32 fill_col = ThemePalette::toU32(col_v);

        std::vector<ImVec2> pts;
        pts.reserve(ann.points_m.size());
        for (const auto& pm : ann.points_m) {
            pts.push_back(toIm(rect.pitchToPixel(pm)));
        }
        dl->AddConvexPolyFilled(pts.data(), static_cast<int>(pts.size()), fill_col);
        dl->AddPolyline(pts.data(), static_cast<int>(pts.size()), stroke_col, ImDrawFlags_Closed, stroke_w);
    }

    // 2. Arrows, formation lines, and text callouts.
    for (const auto& ann : state.annotations) {
        const ImVec4 col_v = ThemeManager::parseHexColor(ann.color_hex, pal.warning);
        const ImU32 col = ThemePalette::toU32(col_v);
        const bool is_sel = (!is_mini_preview && ann.id == selected_ann_id);
        const float w_use = is_sel ? stroke_w + 1.5f : stroke_w;

        if (ann.type == board2d::BoardAnnotationType::ConnectedLine && ann.points_m.size() >= 2) {
            std::vector<Vec2> px_pts;
            px_pts.reserve(ann.points_m.size());
            for (const auto& pm : ann.points_m) {
                px_pts.push_back(rect.pitchToPixel(pm));
            }
            if (ann.dashed) {
                drawDashedPolylineImGui(dl, px_pts, col, w_use, 10.0f, 7.0f);
            } else {
                for (size_t i = 0; i + 1 < px_pts.size(); ++i) {
                    dl->AddLine(toIm(px_pts[i]), toIm(px_pts[i + 1]), col, w_use);
                }
            }
        } else if (ann.type == board2d::BoardAnnotationType::ArrowPath && ann.points_m.size() >= 2) {
            const Vec2 p0 = rect.pitchToPixel(ann.points_m.front());
            const Vec2 p1 = rect.pitchToPixel(ann.points_m.back());
            std::vector<Vec2> curve_pts;
            if (ann.curve_ctrl.has_value()) {
                const Vec2 c = rect.pitchToPixel(*ann.curve_ctrl);
                constexpr int kSegs = 20;
                for (int i = 0; i <= kSegs; ++i) {
                    curve_pts.push_back(board2d::BoardAnimator::evaluateQuadraticBezier(
                        p0, c, p1, static_cast<float>(i) / static_cast<float>(kSegs)
                    ));
                }
            } else {
                curve_pts = {p0, p1};
            }
            if (ann.dashed) {
                drawDashedPolylineImGui(dl, curve_pts, col, w_use, 10.0f, 7.0f);
            } else {
                for (size_t i = 0; i + 1 < curve_pts.size(); ++i) {
                    dl->AddLine(toIm(curve_pts[i]), toIm(curve_pts[i + 1]), col, w_use);
                }
            }
            const Vec2 dir_from = curve_pts.size() >= 2 ? curve_pts[curve_pts.size() - 2] : p0;
            drawArrowHeadImGui(dl, dir_from, curve_pts.back(), col, is_mini_preview ? 5.0f : 12.0f);
        } else if (!is_mini_preview && ann.type == board2d::BoardAnnotationType::TextCallout &&
                   !ann.points_m.empty() && !ann.text.empty()) {
            const Vec2 anchor = rect.pitchToPixel(ann.points_m.front());
            const ImVec2 tsz = ImGui::CalcTextSize(ann.text.c_str());
            const ImVec2 tl(anchor.x - tsz.x * 0.5f - 7.0f, anchor.y - tsz.y * 0.5f - 4.0f);
            const ImVec2 br(anchor.x + tsz.x * 0.5f + 7.0f, anchor.y + tsz.y * 0.5f + 4.0f);
            dl->AddRectFilled(tl, br, ThemePalette::toU32(pal.panel), 4.0f);
            dl->AddRect(tl, br, col, 4.0f, 0, is_sel ? 2.0f : 1.0f);
            dl->AddText(ImVec2(tl.x + 7.0f, tl.y + 4.0f), ThemePalette::toU32(pal.ink), ann.text.c_str());
        }
    }

    // 3. Player tokens (high-contrast team kit fill + crisp 2 px pure white border).
    const float token_r = is_mini_preview ? 3.2f : std::clamp(scale_ref * 0.029f, 11.0f, 20.0f);
    const ImU32 home_fill = ThemePalette::toU32(ThemeManager::parseHexColor(state.home_color_hex, pal.accent));
    const ImU32 home_txt = ThemePalette::toU32(ThemeManager::parseHexColor(state.home_text_hex, pal.accent_text));
    const ImU32 away_fill = ThemePalette::toU32(ThemeManager::parseHexColor(state.away_color_hex, pal.negative));
    const ImU32 away_txt = ThemePalette::toU32(ThemeManager::parseHexColor(state.away_text_hex, pal.accent_text));
    const ImU32 rim_col = ThemePalette::toU32(pal.accent_text);
    const ImU32 sel_ring = ThemePalette::toU32(pal.accent);

    for (const auto& pl : state.players) {
        const Vec2 c = rect.pitchToPixel({pl.x_m, pl.y_m});
        const ImU32 fill = (pl.team == board2d::TeamSide::Home) ? home_fill : away_fill;
        const ImU32 txt = (pl.team == board2d::TeamSide::Home) ? home_txt : away_txt;

        if (!is_mini_preview && pl.id == selected_token_id) {
            dl->AddCircle(toIm(c), token_r + 4.0f, sel_ring, 28, 2.5f);
        }
        dl->AddCircleFilled(toIm(c), token_r, fill, is_mini_preview ? 12 : 28);
        if (!is_mini_preview) {
            dl->AddCircle(toIm(c), token_r, rim_col, 28, 2.0f);
            if (!pl.num.empty()) {
                const ImVec2 tsz = ImGui::CalcTextSize(pl.num.c_str());
                dl->AddText(ImVec2(c.x - tsz.x * 0.5f, c.y - tsz.y * 0.5f), txt, pl.num.c_str());
            }
            if (!pl.label.empty()) {
                const ImVec2 lsz = ImGui::CalcTextSize(pl.label.c_str());
                dl->AddText(
                    ImVec2(c.x - lsz.x * 0.5f, c.y + token_r + 2.0f),
                    rim_col,
                    pl.label.c_str()
                );
            }
        }
    }

    // 4. Ball token.
    const float ball_r = is_mini_preview ? 2.4f : std::max(6.5f, token_r * 0.52f);
    const Vec2 b = rect.pitchToPixel({state.ball.x_m, state.ball.y_m});
    if (!is_mini_preview && ball_selected) {
        dl->AddCircle(toIm(b), ball_r + 4.0f, sel_ring, 20, 2.2f);
    }
    dl->AddCircleFilled(toIm(b), ball_r, rim_col, 20);
    if (!is_mini_preview) {
        dl->AddCircle(toIm(b), ball_r, ThemePalette::toU32(pal.canvas), 20, 1.8f);
        dl->AddCircleFilled(toIm(b), ball_r * 0.32f, ThemePalette::toU32(pal.canvas), 12);
    }
}

void Board2DPanel::render(
    std::vector<board2d::BoardDocument>& documents,
    CommandStack& command_stack,
    ProjectDatabase* db,
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    float w,
    float h,
    const Board2DPanelCallbacks& cb
) {
    syncActiveBoardState(documents);
    board2d::BoardDocument& doc = documents[active_doc_index_];

    // Keyboard shortcuts (safely suppressed when typing in text inputs; Ctrl+Z/Y handled globally in AppShell).
    const ImGuiIO& io = ImGui::GetIO();
    if (!io.WantTextInput) {
        if (ImGui::IsKeyPressed(ImGuiKey_Space, false)) {
            if (doc.keyframes.size() <= 1 && !is_playing_) {
                if (cb.on_toast) {
                    cb.on_toast(i18n.tr("toasts.board2d_need_2_steps"));
                }
            } else {
                is_playing_ = !is_playing_;
                if (is_playing_ && playhead_ms_ >= doc.totalDurationMs()) {
                    playhead_ms_ = 0;
                }
            }
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Delete, false)) {
            if (!selected_token_id_.empty()) {
                board2d::BoardDocument before = doc;
                board2d::BoardDocument after = doc;
                auto& players = after.keyframes[active_step_index_].players;
                players.erase(
                    std::remove_if(players.begin(), players.end(), [&](const auto& p) { return p.id == selected_token_id_; }),
                    players.end()
                );
                selected_token_id_.clear();
                board2d::BoardDocument::commitMutationById(
                    documents, doc.id, command_stack, db, "Delete Token", std::move(before), std::move(after)
                );
                if (cb.on_toast) cb.on_toast(i18n.tr("toasts.board2d_token_deleted"));
            } else if (!selected_ann_id_.empty()) {
                board2d::BoardDocument before = doc;
                board2d::BoardDocument after = doc;
                auto& anns = after.keyframes[active_step_index_].annotations;
                anns.erase(
                    std::remove_if(anns.begin(), anns.end(), [&](const auto& a) { return a.id == selected_ann_id_; }),
                    anns.end()
                );
                selected_ann_id_.clear();
                board2d::BoardDocument::commitMutationById(
                    documents, doc.id, command_stack, db, "Delete Annotation", std::move(before), std::move(after)
                );
                if (cb.on_toast) cb.on_toast(i18n.tr("toasts.board2d_annotation_deleted"));
            }
        }
    }

    // Advance smooth playback when active.
    if (is_playing_) {
        const TimecodeMs dt_ms = static_cast<TimecodeMs>(std::lround(io.DeltaTime * 1000.0f));
        playhead_ms_ += std::max<TimecodeMs>(1, dt_ms);
        const TimecodeMs total_ms = doc.totalDurationMs();
        if (playhead_ms_ >= total_ms) {
            playhead_ms_ = 0;
        }
    }

    const ThemePalette& pal = theme.palette();
    const UiMetrics& m = theme.metrics();
    (void)w;
    (void)h;
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float kGap = m.panel_gap;
    const float bottom_h = 152.0f;
    const float top_h = std::max(200.0f, avail.y - bottom_h - kGap);
    const float left_w = m.left_panel_w;
    const float right_w = m.right_panel_w;
    const float center_w = std::max(260.0f, avail.x - left_w - right_w - kGap * 2.0f);

    // 1. Left 240 px Squad & Tools Panel
    ImGui::BeginChild("##Board2DSquadTools", ImVec2(left_w, top_h), ImGuiChildFlags_Border);
    renderLeftSquadPanel(documents, doc, command_stack, db, theme, i18n, cb);
    ImGui::EndChild();

    ImGui::SameLine(0.0f, kGap);

    // 2. Center Dominant Top-Down Pitch Canvas
    ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.canvas);
    ImGui::BeginChild("##Board2DPitchCanvas", ImVec2(center_w, top_h), ImGuiChildFlags_Border);
    renderCenterPitchCanvas(documents, doc, command_stack, db, theme, i18n);
    ImGui::EndChild();
    ImGui::PopStyleColor();

    ImGui::SameLine(0.0f, kGap);

    // 3. Right 260 px Step Inspector
    ImGui::BeginChild("##Board2DStepInspector", ImVec2(right_w, top_h), ImGuiChildFlags_Border);
    renderRightStepInspector(documents, doc, command_stack, db, theme, i18n, cb);
    ImGui::EndChild();

    const float v_extra = std::max(0.0f, kGap - ImGui::GetStyle().ItemSpacing.y);
    if (v_extra > 0.0f) {
        ImGui::Dummy(ImVec2(0.0f, v_extra));
    }

    // 4. Bottom Keyframe Strip
    ImGui::BeginChild("##Board2DKeyframeStrip", ImVec2(avail.x, bottom_h), ImGuiChildFlags_Border);
    renderBottomKeyframeStrip(documents, doc, command_stack, db, theme, i18n, cb);
    ImGui::EndChild();

    // Execute any deferred structural mutation (New / Duplicate / Delete / Select)
    // AFTER all widgets and child panels finish referencing `doc` for this frame.
    (void)applyPendingAction(documents, db, &i18n, cb);
}

void Board2DPanel::renderLeftSquadPanel(
    std::vector<board2d::BoardDocument>& documents,
    board2d::BoardDocument& doc,
    CommandStack& command_stack,
    ProjectDatabase* db,
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    const Board2DPanelCallbacks& cb
) {
    const ThemePalette& pal = theme.palette();
    const UiMetrics& m = theme.metrics();

    {
        const float hdr_y = ImGui::GetCursorPosY();
        const float hdr_h = m.control_h_sm;
        ImGui::PushFont(theme.fontPanelTitle());
        ImGui::SetCursorPosY(hdr_y + (hdr_h - ImGui::GetTextLineHeight()) * 0.5f);
        ImGui::TextUnformatted(i18n.tr("board2d.squad_tools_title").c_str());
        ImGui::PopFont();
        ImGui::SetCursorPosY(hdr_y + hdr_h);
    }
    ImGui::Separator();

    // Document Switcher (New / Duplicate / Delete) -- all structural mutations
    // are deferred via queueBoardAction() and executed after render() finishes.
    ImGui::Dummy(ImVec2(0.0f, 2.0f));
    ImGui::PushFont(theme.fontCaption());
    ImGui::TextColored(pal.text_secondary, "%s", i18n.tr("board2d.documents").c_str());
    ImGui::PopFont();
    ImGui::SetNextItemWidth(-1.0f);
    Ui::PushPopupStyle(theme);
    if (ImGui::BeginCombo("##BoardDocCombo", doc.name.c_str())) {
        for (size_t i = 0; i < documents.size(); ++i) {
            const bool is_sel = (i == active_doc_index_);
            const std::string item_lbl = documents[i].name + "##DocItem" + std::to_string(i);
            if (ImGui::Selectable(item_lbl.c_str(), is_sel)) {
                queueBoardAction(PendingBoardAction::SelectIndex, i);
            }
            if (is_sel) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }
    Ui::PopPopupStyle();

    const float doc_btn_w = (ImGui::GetContentRegionAvail().x - 2.0f * m.sp_4) / 3.0f;
    if (ImGui::Button((i18n.tr("board2d.doc_new") + "##NewBoardDoc").c_str(), ImVec2(doc_btn_w, m.control_h_sm))) {
        queueBoardAction(PendingBoardAction::CreateNew);
    }
    ImGui::SameLine(0.0f, m.sp_4);
    if (ImGui::Button((i18n.tr("board2d.doc_duplicate") + "##DupBoardDoc").c_str(), ImVec2(doc_btn_w, m.control_h_sm))) {
        queueBoardAction(PendingBoardAction::DuplicateActive);
    }
    ImGui::SameLine(0.0f, m.sp_4);
    const bool can_delete = (documents.size() > 1);
    ImGui::BeginDisabled(!can_delete);
    if (ImGui::Button((i18n.tr("board2d.doc_delete") + "##DelBoardDoc").c_str(), ImVec2(doc_btn_w, m.control_h_sm))) {
        if (can_delete) {
            queueBoardAction(PendingBoardAction::DeleteActive);
        }
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !can_delete) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.min_one_board").c_str());
    }

    // Document Name Input
    if (synced_doc_id_ != doc.id) {
        copyStringToBuf(doc.name, doc_name_buf_, sizeof(doc_name_buf_));
        synced_doc_id_ = doc.id;
    }
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::InputText("##BoardDocName", doc_name_buf_, sizeof(doc_name_buf_))) {
        doc.name = doc_name_buf_;
        if (db != nullptr && db->isOpen()) {
            const auto save_res = doc.saveToDatabase(*db);
            if (!save_res.ok() && cb.on_toast) {
                cb.on_toast("DB save failed: " + save_res.error().message);
            }
        }
    }

    ImGui::Dummy(ImVec2(0.0f, m.sp_4));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0.0f, m.sp_4));

    // Pitch Mode & Orientation
    ImGui::PushFont(theme.fontCaption());
    ImGui::TextColored(pal.text_secondary, "%s", i18n.tr("board2d.pitch_mode").c_str());
    ImGui::PopFont();
    const std::string mode_labels[4] = {
        i18n.tr("board2d.pitch_full_11v11"),
        i18n.tr("board2d.pitch_half"),
        i18n.tr("board2d.pitch_futsal"),
        i18n.tr("board2d.pitch_mini_soccer")
    };
    int mode_idx = static_cast<int>(doc.pitch_mode);
    ImGui::SetNextItemWidth(-1.0f);
    Ui::PushPopupStyle(theme);
    if (ImGui::BeginCombo("##PitchModeCombo", mode_labels[std::clamp(mode_idx, 0, 3)].c_str())) {
        for (int i = 0; i < 4; ++i) {
            const bool sel = (i == mode_idx);
            if (ImGui::Selectable((mode_labels[i] + "##PM" + std::to_string(i)).c_str(), sel)) {
                board2d::BoardDocument before = doc;
                board2d::BoardDocument after = doc;
                after.setPitchMode(static_cast<board2d::PitchMode>(i), true);
                board2d::BoardDocument::commitMutationById(
                    documents, doc.id, command_stack, db, "Change Pitch Mode", std::move(before), std::move(after)
                );
            }
        }
        ImGui::EndCombo();
    }
    Ui::PopPopupStyle();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.board2d_pitch_mode_desc").c_str());
    }

    const float half_w = (ImGui::GetContentRegionAvail().x - m.sp_4) * 0.5f;
    const bool is_horiz = (doc.orientation == board2d::PitchOrientation::Horizontal);
    if (is_horiz) pushAccentButton(pal);
    if (ImGui::Button((i18n.tr("board2d.orient_horizontal") + "##OrientH").c_str(), ImVec2(half_w, m.control_h_sm))) {
        if (!is_horiz) {
            board2d::BoardDocument before = doc;
            board2d::BoardDocument after = doc;
            after.orientation = board2d::PitchOrientation::Horizontal;
            board2d::BoardDocument::commitMutationById(
                documents, doc.id, command_stack, db, "Horizontal Pitch", std::move(before), std::move(after)
            );
        }
    }
    if (is_horiz) popAccentButton();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.board2d_orient_desc").c_str());
    }
    ImGui::SameLine(0.0f, m.sp_4);
    if (!is_horiz) pushAccentButton(pal);
    if (ImGui::Button((i18n.tr("board2d.orient_vertical") + "##OrientV").c_str(), ImVec2(half_w, m.control_h_sm))) {
        if (is_horiz) {
            board2d::BoardDocument before = doc;
            board2d::BoardDocument after = doc;
            after.orientation = board2d::PitchOrientation::Vertical;
            board2d::BoardDocument::commitMutationById(
                documents, doc.id, command_stack, db, "Vertical Pitch", std::move(before), std::move(after)
            );
        }
    }
    if (!is_horiz) popAccentButton();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.board2d_orient_desc").c_str());
    }

    ImGui::Dummy(ImVec2(0.0f, m.sp_4));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0.0f, m.sp_4));

    // Home / Away Kit Color Pickers
    ImGui::PushFont(theme.fontCaption());
    ImGui::TextColored(pal.text_secondary, "%s", i18n.tr("board2d.teams").c_str());
    ImGui::PopFont();
    float home_rgb[3] = {};
    float away_rgb[3] = {};
    hexToColorFloat3(doc.home_color_hex, home_rgb);
    hexToColorFloat3(doc.away_color_hex, away_rgb);
    if (ImGui::ColorEdit3((i18n.tr("board2d.home_kit") + "##HomeKitCol").c_str(), home_rgb, ImGuiColorEditFlags_NoInputs)) {
        doc.home_color_hex = colorFloat3ToHex(home_rgb);
        if (db != nullptr && db->isOpen()) {
            (void)doc.saveToDatabase(*db);
        }
    }
    if (ImGui::ColorEdit3((i18n.tr("board2d.away_kit") + "##AwayKitCol").c_str(), away_rgb, ImGuiColorEditFlags_NoInputs)) {
        doc.away_color_hex = colorFloat3ToHex(away_rgb);
        if (db != nullptr && db->isOpen()) {
            (void)doc.saveToDatabase(*db);
        }
    }

    ImGui::Dummy(ImVec2(0.0f, m.sp_4));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0.0f, m.sp_4));

    // Formation Presets
    ImGui::PushFont(theme.fontCaption());
    ImGui::TextColored(pal.text_secondary, "%s", i18n.tr("board2d.formations").c_str());
    ImGui::PopFont();
    int team_int = (formation_target_team_ == board2d::TeamSide::Home) ? 0 : 1;
    ImGui::RadioButton((i18n.tr("board2d.apply_home") + "##FmtHome").c_str(), &team_int, 0);
    ImGui::SameLine(0.0f, m.sp_12);
    ImGui::RadioButton((i18n.tr("board2d.apply_away") + "##FmtAway").c_str(), &team_int, 1);
    formation_target_team_ = (team_int == 0) ? board2d::TeamSide::Home : board2d::TeamSide::Away;

    struct FmtBtn { const char* id; const char* tr_key; };
    const FmtBtn fmts[] = {
        {"4-3-3",   "board2d.formation_433"},
        {"4-2-3-1", "board2d.formation_4231"},
        {"3-5-2",   "board2d.formation_352"},
        {"4-4-2",   "board2d.formation_442"},
        {"1-2-1",   "board2d.formation_121_futsal"}
    };
    for (int i = 0; i < 5; ++i) {
        const bool full_row = (i == 4);
        const float bw = full_row ? -1.0f : half_w;
        if (ImGui::Button((i18n.tr(fmts[i].tr_key) + "##FmtBtn" + std::to_string(i)).c_str(), ImVec2(bw, m.control_h_sm))) {
            board2d::BoardDocument before = doc;
            board2d::BoardDocument after = doc;
            after.applyFormationPreset(formation_target_team_, fmts[i].id, active_step_index_);
            const float min_space_m = (after.pitch_mode == board2d::PitchMode::Futsal) ? 3.5f : 6.0f;
            if (active_step_index_ < after.keyframes.size()) {
                board2d::BoardDocument::enforceMinimumTokenSpacing(
                    after.keyframes[active_step_index_],
                    after.pitchLengthMeters(),
                    after.pitchWidthMeters(),
                    min_space_m
                );
            }
            board2d::BoardDocument::commitMutationById(
                documents, doc.id, command_stack, db, std::string("Apply ") + fmts[i].id, std::move(before), std::move(after)
            );
            if (cb.on_toast) {
                cb.on_toast(i18n.tr("toasts.board2d_formation_applied") + ": " + fmts[i].id);
            }
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("%s", i18n.tr("tooltips.board2d_formation_desc").c_str());
        }
        if (!full_row && (i % 2 == 0)) {
            ImGui::SameLine(0.0f, m.sp_4);
        }
    }

    ImGui::Dummy(ImVec2(0.0f, m.sp_4));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0.0f, m.sp_4));

    // Grouped 2-Column Icon+Label Tool Grid with Unmistakable Active-Tool Highlight
    ImGui::PushFont(theme.fontCaption());
    ImGui::TextColored(pal.text_secondary, "%s", i18n.tr("board2d.tools").c_str());
    ImGui::PopFont();
    struct ToolDef { Board2DTool tool; const char* icon; const char* tr_key; const char* desc_key; };
    const ToolDef tools[] = {
        {Board2DTool::Select,         icons::kMousePointer2, "board2d.tool_select",         "tooltips.board2d_select_desc"},
        {Board2DTool::AddPlayer,      icons::kUserPlus,      "board2d.tool_add_player",     "tooltips.board2d_add_player_desc"},
        {Board2DTool::PassArrow,      icons::kArrowUpRight,  "board2d.tool_pass_arrow",     "tooltips.board2d_pass_arrow_desc"},
        {Board2DTool::RunArrowDashed, icons::kTrendingUp,    "board2d.tool_run_arrow",      "tooltips.board2d_run_arrow_desc"},
        {Board2DTool::SpaceZone,      icons::kPentagon,      "board2d.tool_space_zone",     "tooltips.board2d_space_zone_desc"},
        {Board2DTool::FormationLine,  icons::kSpline,        "board2d.tool_formation_line", "tooltips.board2d_formation_line_desc"},
        {Board2DTool::TextNote,       icons::kType,          "board2d.tool_text_note",      "tooltips.board2d_text_note_desc"}
    };
    const float tool_col_w = (ImGui::GetContentRegionAvail().x - m.sp_4) * 0.5f;
    const float frame_pad_x = ImGui::GetStyle().FramePadding.x;
    auto fitToolLabel = [&](const char* icon, const std::string& full_label, float btn_w, bool is_active) -> std::string {
        const float max_text_w = std::max(16.0f, btn_w - frame_pad_x * 2.0f - (is_active ? 6.0f : 0.0f));
        const std::string combined = std::string(icon) + " " + full_label;
        if (ImGui::CalcTextSize(combined.c_str()).x <= max_text_w) {
            return combined;
        }
        // UTF-8 safe ellipsis truncation so characters are never sliced mid-glyph
        const std::string ell = "...";
        std::string prefix = combined;
        while (!prefix.empty()) {
            // Drop one full UTF-8 codepoint from the end
            size_t end = prefix.size() - 1;
            while (end > 0 && (static_cast<unsigned char>(prefix[end]) & 0xC0) == 0x80) {
                --end;
            }
            prefix.resize(end);
            const std::string cand = prefix + ell;
            if (ImGui::CalcTextSize(cand.c_str()).x <= max_text_w) {
                return cand;
            }
        }
        return std::string(icon);
    };
    for (int i = 0; i < 7; ++i) {
        const bool full_row = (i == 6);
        const bool active = (active_tool_ == tools[i].tool);
        const ImVec2 btn_pos = ImGui::GetCursorScreenPos();
        if (active) {
            pushAccentButton(pal);
            ImGui::PushStyleColor(ImGuiCol_Border, pal.accent);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 2.0f);
        } else {
            ImGui::PushStyleColor(ImGuiCol_Button, pal.bg_card);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.bg_control_hover);
            ImGui::PushStyleColor(ImGuiCol_Border, pal.border);
        }
        const float actual_w = full_row ? ImGui::GetContentRegionAvail().x : tool_col_w;
        const std::string disp_lbl = fitToolLabel(tools[i].icon, i18n.tr(tools[i].tr_key), actual_w, active);
        const std::string lbl = disp_lbl + "##B2DTool" + std::to_string(i);
        if (ImGui::Button(lbl.c_str(), ImVec2(full_row ? -FLT_MIN : tool_col_w, m.control_h))) {
            active_tool_ = tools[i].tool;
        }
        if (active) {
            // Crisp white active indicator bar on the left edge of the active tool button
            ImGui::GetWindowDrawList()->AddRectFilled(
                ImVec2(btn_pos.x + 3.0f, btn_pos.y + 6.0f),
                ImVec2(btn_pos.x + 6.0f, btn_pos.y + m.control_h - 6.0f),
                ThemePalette::toU32(pal.accent_text),
                2.0f
            );
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
            popAccentButton();
        } else {
            ImGui::PopStyleColor(3);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::BeginTooltip();
            ImGui::PushTextWrapPos(290.0f);
            ImGui::TextColored(pal.text_primary, "%s", i18n.tr(tools[i].tr_key).c_str());
            ImGui::TextColored(pal.text_secondary, "%s", i18n.tr(tools[i].desc_key).c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
        if (!full_row && (i % 2 == 0)) {
            ImGui::SameLine(0.0f, m.sp_4);
        }
    }
}

void Board2DPanel::renderCenterPitchCanvas(
    std::vector<board2d::BoardDocument>& documents,
    board2d::BoardDocument& doc,
    CommandStack& command_stack,
    ProjectDatabase* db,
    const ThemeManager& theme,
    const LocalizationManager& /*i18n*/
) {
    const ThemePalette& pal = theme.palette();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const ImVec2 origin = ImGui::GetCursorScreenPos();

    const board2d::BoardFrameState state = is_playing_
        ? board2d::BoardAnimator::evaluateAt(doc, playhead_ms_)
        : board2d::BoardAnimator::evaluateStep(doc, active_step_index_);

    const float caption_h = state.caption.empty() ? 0.0f : 34.0f;
    const board2d::BoardPitchRect rect = board2d::BoardAnimator::computePitchRect(
        origin.x,
        origin.y,
        avail.x,
        std::max(80.0f, avail.y - caption_h),
        doc.pitchLengthMeters(),
        doc.pitchWidthMeters(),
        doc.orientation,
        22.0f
    );

    ImDrawList* dl = ImGui::GetWindowDrawList();

    // Draw interactive pitch + tokens + ball + annotations.
    drawFrameStateImGui(
        dl,
        rect,
        state,
        pal,
        is_playing_ ? std::string{} : selected_token_id_,
        is_playing_ ? std::string{} : selected_ann_id_,
        !is_playing_ && ball_selected_,
        false
    );

    // Draw motion trajectory preview + magnetic curve handles when editing step > 0.
    std::vector<std::pair<std::string, Vec2>> curve_handles_px; // id ("__ball__" or token id) -> handle px
    if (!is_playing_ && active_step_index_ > 0 && active_step_index_ < doc.keyframes.size()) {
        const auto& prev_kf = doc.keyframes[active_step_index_ - 1];
        const auto& curr_kf = doc.keyframes[active_step_index_];
        const ImU32 guide_col = ThemePalette::toU32(pal.accent_subtle);
        const ImU32 handle_col = ThemePalette::toU32(pal.accent);

        // Ball motion path preview.
        const float b_dist = std::hypot(curr_kf.ball.x_m - prev_kf.ball.x_m, curr_kf.ball.y_m - prev_kf.ball.y_m);
        if (b_dist > 1.0f) {
            const Vec2 p0 = rect.pitchToPixel({prev_kf.ball.x_m, prev_kf.ball.y_m});
            const Vec2 p1 = rect.pitchToPixel({curr_kf.ball.x_m, curr_kf.ball.y_m});
            const Vec2 ctrl_m = curr_kf.ball.curve_ctrl.value_or(
                Vec2{(prev_kf.ball.x_m + curr_kf.ball.x_m) * 0.5f, (prev_kf.ball.y_m + curr_kf.ball.y_m) * 0.5f}
            );
            const Vec2 c = rect.pitchToPixel(ctrl_m);
            std::vector<Vec2> pts;
            for (int i = 0; i <= 16; ++i) {
                pts.push_back(board2d::BoardAnimator::evaluateQuadraticBezier(
                    p0, c, p1, static_cast<float>(i) / 16.0f
                ));
            }
            drawDashedPolylineImGui(dl, pts, guide_col, 1.8f, 6.0f, 5.0f);
            const Vec2 mid = board2d::BoardAnimator::evaluateQuadraticBezier(p0, c, p1, 0.5f);
            dl->AddCircleFilled(toIm(mid), 5.0f, handle_col);
            curve_handles_px.emplace_back("__ball__", mid);
        }

        // Token motion path previews.
        for (const auto& pl : curr_kf.players) {
            for (const auto& prev_pl : prev_kf.players) {
                if (prev_pl.id != pl.id) {
                    continue;
                }
                const float d = std::hypot(pl.x_m - prev_pl.x_m, pl.y_m - prev_pl.y_m);
                if (d > 1.0f) {
                    const Vec2 p0 = rect.pitchToPixel({prev_pl.x_m, prev_pl.y_m});
                    const Vec2 p1 = rect.pitchToPixel({pl.x_m, pl.y_m});
                    const Vec2 ctrl_m = pl.curve_ctrl.value_or(
                        Vec2{(prev_pl.x_m + pl.x_m) * 0.5f, (prev_pl.y_m + pl.y_m) * 0.5f}
                    );
                    const Vec2 c = rect.pitchToPixel(ctrl_m);
                    std::vector<Vec2> pts;
                    for (int i = 0; i <= 16; ++i) {
                        pts.push_back(board2d::BoardAnimator::evaluateQuadraticBezier(
                            p0, c, p1, static_cast<float>(i) / 16.0f
                        ));
                    }
                    drawDashedPolylineImGui(dl, pts, guide_col, 1.8f, 6.0f, 5.0f);
                    const Vec2 mid = board2d::BoardAnimator::evaluateQuadraticBezier(p0, c, p1, 0.5f);
                    dl->AddCircleFilled(toIm(mid), 5.0f, handle_col);
                    curve_handles_px.emplace_back(pl.id, mid);
                }
                break;
            }
        }
    }

    // Live drag preview for drawing annotations.
    if (drag_mode_ == DragMode::DrawAnnotation) {
        const Vec2 p0 = rect.pitchToPixel(draw_start_m_);
        const Vec2 p1 = rect.pitchToPixel(draw_current_m_);
        const ImU32 prev_col = ThemePalette::toU32(pal.warning);
        if (active_tool_ == Board2DTool::SpaceZone) {
            dl->AddRect(
                ImVec2(std::min(p0.x, p1.x), std::min(p0.y, p1.y)),
                ImVec2(std::max(p0.x, p1.x), std::max(p0.y, p1.y)),
                prev_col,
                0.0f,
                0,
                2.0f
            );
        } else {
            dl->AddLine(toIm(p0), toIm(p1), prev_col, 2.5f);
            if (active_tool_ == Board2DTool::PassArrow || active_tool_ == Board2DTool::RunArrowDashed) {
                drawArrowHeadImGui(dl, p0, p1, prev_col, 11.0f);
            }
        }
    }

    // Interactive invisible button covering the pitch canvas.
    ImGui::SetCursorScreenPos(origin);
    ImGui::InvisibleButton("##PitchCanvasHitbox", ImVec2(std::max(1.0f, avail.x), std::max(1.0f, avail.y - caption_h)));
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 mouse_im = ImGui::GetIO().MousePos;
    const Vec2 mouse_px{mouse_im.x, mouse_im.y};
    const Vec2 mouse_m = clampPitchPos(rect.pixelToPitch(mouse_px), doc.pitchLengthMeters(), doc.pitchWidthMeters());

    if (!is_playing_ && hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        auto& kf = doc.keyframes[active_step_index_];
        if (active_tool_ == Board2DTool::AddPlayer) {
            board2d::BoardDocument before = doc;
            board2d::BoardDocument after = doc;
            board2d::BoardPlayerToken tok;
            tok.id = after.generateUniqueTokenId(formation_target_team_);
            tok.team = formation_target_team_;
            tok.num = std::to_string(after.keyframes[active_step_index_].players.size() + 1);
            tok.x_m = mouse_m.x;
            tok.y_m = mouse_m.y;
            after.keyframes[active_step_index_].players.push_back(tok);
            selected_token_id_ = tok.id;
            selected_ann_id_.clear();
            ball_selected_ = false;
            board2d::BoardDocument::commitMutationById(
                documents, doc.id, command_stack, db, "Add Player Token", std::move(before), std::move(after)
            );
        } else if (active_tool_ == Board2DTool::TextNote) {
            board2d::BoardDocument before = doc;
            board2d::BoardDocument after = doc;
            board2d::BoardAnnotation ann;
            ann.id = after.generateUniqueAnnotationId();
            ann.type = board2d::BoardAnnotationType::TextCallout;
            ann.points_m = {mouse_m};
            ann.color_hex = "#FFD166";
            ann.text = "Tactical Note";
            after.keyframes[active_step_index_].annotations.push_back(ann);
            selected_ann_id_ = ann.id;
            selected_token_id_.clear();
            ball_selected_ = false;
            board2d::BoardDocument::commitMutationById(
                documents, doc.id, command_stack, db, "Add Text Note", std::move(before), std::move(after)
            );
            active_tool_ = Board2DTool::Select;
        } else if (active_tool_ == Board2DTool::PassArrow ||
                   active_tool_ == Board2DTool::RunArrowDashed ||
                   active_tool_ == Board2DTool::SpaceZone ||
                   active_tool_ == Board2DTool::FormationLine) {
            drag_mode_ = DragMode::DrawAnnotation;
            drag_before_snapshot_ = doc;
            draw_start_m_ = mouse_m;
            draw_current_m_ = mouse_m;
        } else {
            // Select / Move mode: hit-test curve handles, ball, player tokens, annotations.
            bool hit = false;
            for (const auto& [hid, hpx] : curve_handles_px) {
                if (std::hypot(mouse_px.x - hpx.x, mouse_px.y - hpx.y) <= 10.0f) {
                    drag_before_snapshot_ = doc;
                    drag_target_id_ = hid;
                    if (hid == "__ball__") {
                        drag_mode_ = DragMode::MoveBallCurve;
                        ball_selected_ = true;
                        selected_token_id_.clear();
                        selected_ann_id_.clear();
                    } else {
                        drag_mode_ = DragMode::MoveTokenCurve;
                        selected_token_id_ = hid;
                        ball_selected_ = false;
                        selected_ann_id_.clear();
                    }
                    hit = true;
                    break;
                }
            }

            if (!hit) {
                const Vec2 b_px = rect.pitchToPixel({kf.ball.x_m, kf.ball.y_m});
                if (std::hypot(mouse_px.x - b_px.x, mouse_px.y - b_px.y) <= 14.0f) {
                    drag_mode_ = DragMode::MoveBall;
                    drag_before_snapshot_ = doc;
                    ball_selected_ = true;
                    selected_token_id_.clear();
                    selected_ann_id_.clear();
                    hit = true;
                }
            }

            if (!hit) {
                for (auto it = kf.players.rbegin(); it != kf.players.rend(); ++it) {
                    const Vec2 p_px = rect.pitchToPixel({it->x_m, it->y_m});
                    if (std::hypot(mouse_px.x - p_px.x, mouse_px.y - p_px.y) <= 20.0f) {
                        drag_mode_ = DragMode::MoveToken;
                        drag_target_id_ = it->id;
                        drag_before_snapshot_ = doc;
                        selected_token_id_ = it->id;
                        selected_ann_id_.clear();
                        ball_selected_ = false;
                        hit = true;
                        break;
                    }
                }
            }

            if (!hit) {
                for (auto it = kf.annotations.rbegin(); it != kf.annotations.rend(); ++it) {
                    if (it->points_m.empty()) continue;
                    const Vec2 a_px = rect.pitchToPixel(it->points_m.front());
                    if (std::hypot(mouse_px.x - a_px.x, mouse_px.y - a_px.y) <= 24.0f) {
                        selected_ann_id_ = it->id;
                        selected_token_id_.clear();
                        ball_selected_ = false;
                        hit = true;
                        break;
                    }
                }
            }

            if (!hit) {
                selected_token_id_.clear();
                selected_ann_id_.clear();
                ball_selected_ = false;
            }
        }
    }

    // Active drag update.
    if (drag_mode_ != DragMode::None && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        auto& kf = doc.keyframes[active_step_index_];
        if (drag_mode_ == DragMode::MoveBall) {
            kf.ball.x_m = mouse_m.x;
            kf.ball.y_m = mouse_m.y;
        } else if (drag_mode_ == DragMode::MoveToken) {
            for (auto& pl : kf.players) {
                if (pl.id == drag_target_id_) {
                    pl.x_m = mouse_m.x;
                    pl.y_m = mouse_m.y;
                    break;
                }
            }
        } else if (drag_mode_ == DragMode::MoveBallCurve && active_step_index_ > 0) {
            // Convert dragged midpoint to Bezier control point: C = 2*M - 0.5*(P0 + P1)
            const auto& prev_kf = doc.keyframes[active_step_index_ - 1];
            kf.ball.curve_ctrl = Vec2{
                2.0f * mouse_m.x - 0.5f * (prev_kf.ball.x_m + kf.ball.x_m),
                2.0f * mouse_m.y - 0.5f * (prev_kf.ball.y_m + kf.ball.y_m)
            };
        } else if (drag_mode_ == DragMode::MoveTokenCurve && active_step_index_ > 0) {
            const auto& prev_kf = doc.keyframes[active_step_index_ - 1];
            for (auto& pl : kf.players) {
                if (pl.id != drag_target_id_) continue;
                for (const auto& prev_pl : prev_kf.players) {
                    if (prev_pl.id == pl.id) {
                        pl.curve_ctrl = Vec2{
                            2.0f * mouse_m.x - 0.5f * (prev_pl.x_m + pl.x_m),
                            2.0f * mouse_m.y - 0.5f * (prev_pl.y_m + pl.y_m)
                        };
                        break;
                    }
                }
                break;
            }
        } else if (drag_mode_ == DragMode::DrawAnnotation) {
            draw_current_m_ = mouse_m;
        }
    }

    // Drag release -> commit undoable CommandStack mutation.
    if (drag_mode_ != DragMode::None && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        if (drag_mode_ == DragMode::DrawAnnotation) {
            const float dist = std::hypot(draw_current_m_.x - draw_start_m_.x, draw_current_m_.y - draw_start_m_.y);
            if (dist > 1.5f) {
                board2d::BoardDocument after = drag_before_snapshot_;
                board2d::BoardAnnotation ann;
                ann.id = after.generateUniqueAnnotationId();
                if (active_tool_ == Board2DTool::PassArrow) {
                    ann.type = board2d::BoardAnnotationType::ArrowPath;
                    ann.points_m = {draw_start_m_, draw_current_m_};
                    ann.color_hex = "#FFD166";
                    ann.dashed = false;
                } else if (active_tool_ == Board2DTool::RunArrowDashed) {
                    ann.type = board2d::BoardAnnotationType::ArrowPath;
                    ann.points_m = {draw_start_m_, draw_current_m_};
                    ann.color_hex = "#F8B4CB";
                    ann.dashed = true;
                } else if (active_tool_ == Board2DTool::SpaceZone) {
                    ann.type = board2d::BoardAnnotationType::ZonePolygon;
                    const float x0 = std::min(draw_start_m_.x, draw_current_m_.x);
                    const float x1 = std::max(draw_start_m_.x, draw_current_m_.x);
                    const float y0 = std::min(draw_start_m_.y, draw_current_m_.y);
                    const float y1 = std::max(draw_start_m_.y, draw_current_m_.y);
                    ann.points_m = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}};
                    ann.color_hex = "#5B4CE6";
                    ann.opacity = 0.28f;
                } else if (active_tool_ == Board2DTool::FormationLine) {
                    ann.type = board2d::BoardAnnotationType::ConnectedLine;
                    ann.points_m = {draw_start_m_, draw_current_m_};
                    ann.color_hex = "#FFFFFF";
                    ann.dashed = false;
                }
                after.keyframes[active_step_index_].annotations.push_back(ann);
                selected_ann_id_ = ann.id;
                selected_token_id_.clear();
                ball_selected_ = false;
                board2d::BoardDocument::commitMutationById(
                    documents, doc.id, command_stack, db, "Add Tactical Annotation",
                    std::move(drag_before_snapshot_), std::move(after)
                );
            }
            active_tool_ = Board2DTool::Select;
        } else {
            board2d::BoardDocument after = doc;
            board2d::BoardDocument::commitMutationById(
                documents, doc.id, command_stack, db, "Move Board Element",
                std::move(drag_before_snapshot_), std::move(after)
            );
        }
        drag_mode_ = DragMode::None;
    }

    // Clean caption overlay bar at bottom of pitch canvas.
    if (!state.caption.empty()) {
        const ImVec2 bar_tl(origin.x + 12.0f, origin.y + avail.y - 30.0f);
        const ImVec2 bar_br(origin.x + avail.x - 12.0f, origin.y + avail.y - 4.0f);
        dl->AddRectFilled(bar_tl, bar_br, ThemePalette::toU32(pal.card), 4.0f);
        dl->AddRect(bar_tl, bar_br, ThemePalette::toU32(pal.hairline), 4.0f);
        const ImVec2 tsz = ImGui::CalcTextSize(state.caption.c_str());
        const float tx = bar_tl.x + std::max(8.0f, (bar_br.x - bar_tl.x - tsz.x) * 0.5f);
        const float ty = bar_tl.y + (bar_br.y - bar_tl.y - tsz.y) * 0.5f;
        dl->AddText(ImVec2(tx, ty), ThemePalette::toU32(pal.ink), state.caption.c_str());
    }
}

void Board2DPanel::renderRightStepInspector(
    std::vector<board2d::BoardDocument>& documents,
    board2d::BoardDocument& doc,
    CommandStack& command_stack,
    ProjectDatabase* db,
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    const Board2DPanelCallbacks& cb
) {
    const ThemePalette& pal = theme.palette();
    const UiMetrics& m = theme.metrics();
    auto& kf = doc.keyframes[active_step_index_];

    {
        const float hdr_y = ImGui::GetCursorPosY();
        const float hdr_h = m.control_h_sm;
        ImGui::PushFont(theme.fontPanelTitle());
        ImGui::SetCursorPosY(hdr_y + (hdr_h - ImGui::GetTextLineHeight()) * 0.5f);
        ImGui::Text("%s - %s %zu",
                    i18n.tr("board2d.inspector_title").c_str(),
                    i18n.tr("board2d.step_label").c_str(),
                    active_step_index_ + 1);
        ImGui::PopFont();
        ImGui::SetCursorPosY(hdr_y + hdr_h);
    }
    ImGui::Separator();

    // Step duration slider (0.5s .. 8.0s)
    float dur_sec = static_cast<float>(kf.duration_ms) / 1000.0f;
    ImGui::TextColored(pal.muted, "%s", i18n.tr("board2d.step_duration").c_str());
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::SliderFloat("##StepDurSlider", &dur_sec, 0.5f, 8.0f, "%.1f s")) {
        kf.duration_ms = std::clamp<int64_t>(
            static_cast<int64_t>(std::lround(dur_sec * 1000.0f)),
            board2d::BoardDocument::kMinStepDurationMs,
            board2d::BoardDocument::kMaxStepDurationMs
        );
    }
    if (ImGui::IsItemDeactivatedAfterEdit() && db != nullptr && db->isOpen()) {
        (void)doc.saveToDatabase(*db);
    }

    // Easing dropdown
    const std::string easing_labels[3] = {
        i18n.tr("board2d.easing_linear"),
        i18n.tr("board2d.easing_ease_out"),
        i18n.tr("board2d.easing_ease_in_out")
    };
    int ease_idx = static_cast<int>(kf.easing);
    ImGui::TextColored(pal.muted, "%s", i18n.tr("board2d.step_easing").c_str());
    ImGui::SetNextItemWidth(-1.0f);
    Ui::PushPopupStyle(theme);
    if (ImGui::BeginCombo("##StepEasingCombo", easing_labels[std::clamp(ease_idx, 0, 2)].c_str())) {
        for (int i = 0; i < 3; ++i) {
            if (ImGui::Selectable((easing_labels[i] + "##Ease" + std::to_string(i)).c_str(), i == ease_idx)) {
                board2d::BoardDocument before = doc;
                board2d::BoardDocument after = doc;
                after.keyframes[active_step_index_].easing = static_cast<telestration::EasingType>(i);
                board2d::BoardDocument::commitMutationById(
                    documents, doc.id, command_stack, db, "Change Step Easing", std::move(before), std::move(after)
                );
            }
        }
        ImGui::EndCombo();
    }
    Ui::PopPopupStyle();

    // Curve Reset Button (for selected token or ball)
    if (ball_selected_ && kf.ball.curve_ctrl.has_value()) {
        if (ImGui::Button((i18n.tr("board2d.reset_curve") + "##ResetBallCurve").c_str(), ImVec2(-1.0f, 0.0f))) {
            board2d::BoardDocument before = doc;
            board2d::BoardDocument after = doc;
            after.keyframes[active_step_index_].ball.curve_ctrl.reset();
            board2d::BoardDocument::commitMutationById(
                documents, doc.id, command_stack, db, "Reset Ball Curve", std::move(before), std::move(after)
            );
            if (cb.on_toast) cb.on_toast(i18n.tr("toasts.board2d_ball_curve_reset"));
        }
    }

    ImGui::Spacing();
    ImGui::Separator();

    // Selected Token Editor
    if (!selected_token_id_.empty()) {
        board2d::BoardPlayerToken* tok = nullptr;
        for (auto& pl : kf.players) {
            if (pl.id == selected_token_id_) {
                tok = &pl;
                break;
            }
        }
        if (tok != nullptr) {
            ImGui::TextColored(pal.muted, "%s", i18n.tr("board2d.selected_token").c_str());
            if (synced_token_id_ != tok->id || synced_step_idx_ != active_step_index_) {
                copyStringToBuf(tok->num, token_num_buf_, sizeof(token_num_buf_));
                copyStringToBuf(tok->label, token_label_buf_, sizeof(token_label_buf_));
                synced_token_id_ = tok->id;
            }
            ImGui::TextColored(pal.muted, "%s", i18n.tr("board2d.jersey_number").c_str());
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::InputText("##TokNum", token_num_buf_, sizeof(token_num_buf_))) {
                tok->num = token_num_buf_;
                if (db != nullptr && db->isOpen()) {
                    (void)doc.saveToDatabase(*db);
                }
            }
            ImGui::TextColored(pal.muted, "%s", i18n.tr("board2d.player_label").c_str());
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::InputText("##TokLbl", token_label_buf_, sizeof(token_label_buf_))) {
                tok->label = token_label_buf_;
                if (db != nullptr && db->isOpen()) {
                    (void)doc.saveToDatabase(*db);
                }
            }
            if (tok->curve_ctrl.has_value()) {
                if (ImGui::Button((i18n.tr("board2d.reset_curve") + "##ResetTokCurve").c_str(), ImVec2(-1.0f, 0.0f))) {
                    board2d::BoardDocument before = doc;
                    board2d::BoardDocument after = doc;
                    for (auto& p : after.keyframes[active_step_index_].players) {
                        if (p.id == tok->id) {
                            p.curve_ctrl.reset();
                            break;
                        }
                    }
                    board2d::BoardDocument::commitMutationById(
                        documents, doc.id, command_stack, db, "Reset Token Curve", std::move(before), std::move(after)
                    );
                    if (cb.on_toast) cb.on_toast(i18n.tr("toasts.board2d_player_curve_reset"));
                }
            }
            if (ImGui::Button((i18n.tr("board2d.delete_token") + "##DelTokBtn").c_str(), ImVec2(-1.0f, 0.0f))) {
                board2d::BoardDocument before = doc;
                board2d::BoardDocument after = doc;
                auto& players = after.keyframes[active_step_index_].players;
                players.erase(
                    std::remove_if(players.begin(), players.end(), [&](const auto& p) { return p.id == selected_token_id_; }),
                    players.end()
                );
                selected_token_id_.clear();
                board2d::BoardDocument::commitMutationById(
                    documents, doc.id, command_stack, db, "Delete Token", std::move(before), std::move(after)
                );
                if (cb.on_toast) cb.on_toast(i18n.tr("toasts.board2d_token_deleted"));
            }
            ImGui::Spacing();
            ImGui::Separator();
        }
    }

    // Selected Annotation Editor
    if (!selected_ann_id_.empty()) {
        board2d::BoardAnnotation* ann = nullptr;
        for (auto& a : kf.annotations) {
            if (a.id == selected_ann_id_) {
                ann = &a;
                break;
            }
        }
        if (ann != nullptr) {
            ImGui::TextColored(pal.muted, "%s", i18n.tr("board2d.annotation_props").c_str());
            float rgb[3] = {};
            hexToColorFloat3(ann->color_hex, rgb);
            if (ImGui::ColorEdit3((i18n.tr("board2d.annotation_color") + "##AnnCol").c_str(), rgb, ImGuiColorEditFlags_NoInputs)) {
                ann->color_hex = colorFloat3ToHex(rgb);
                if (db != nullptr && db->isOpen()) {
                    (void)doc.saveToDatabase(*db);
                }
            }
            if (ann->type == board2d::BoardAnnotationType::ArrowPath ||
                ann->type == board2d::BoardAnnotationType::ConnectedLine) {
                if (ImGui::Checkbox((i18n.tr("board2d.annotation_dashed") + "##AnnDash").c_str(), &ann->dashed)) {
                    if (db != nullptr && db->isOpen()) {
                        (void)doc.saveToDatabase(*db);
                    }
                }
            }
            if (ann->type == board2d::BoardAnnotationType::ZonePolygon) {
                ImGui::SetNextItemWidth(-1.0f);
                if (ImGui::SliderFloat("##AnnOpac", &ann->opacity, 0.08f, 0.75f, "%.2f")) {
                    if (db != nullptr && db->isOpen()) {
                        (void)doc.saveToDatabase(*db);
                    }
                }
            }
            if (ann->type == board2d::BoardAnnotationType::TextCallout) {
                if (synced_ann_id_ != ann->id) {
                    copyStringToBuf(ann->text, ann_text_buf_, sizeof(ann_text_buf_));
                    synced_ann_id_ = ann->id;
                }
                ImGui::TextColored(pal.muted, "%s", i18n.tr("board2d.annotation_text").c_str());
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::InputText("##AnnTxt", ann_text_buf_, sizeof(ann_text_buf_))) {
                    ann->text = ann_text_buf_;
                    if (db != nullptr && db->isOpen()) {
                        (void)doc.saveToDatabase(*db);
                    }
                }
            }
            if (ImGui::Button((i18n.tr("board2d.delete_annotation") + "##DelAnnBtn").c_str(), ImVec2(-1.0f, 0.0f))) {
                board2d::BoardDocument before = doc;
                board2d::BoardDocument after = doc;
                auto& anns = after.keyframes[active_step_index_].annotations;
                anns.erase(
                    std::remove_if(anns.begin(), anns.end(), [&](const auto& a) { return a.id == selected_ann_id_; }),
                    anns.end()
                );
                selected_ann_id_.clear();
                board2d::BoardDocument::commitMutationById(
                    documents, doc.id, command_stack, db, "Delete Annotation", std::move(before), std::move(after)
                );
                if (cb.on_toast) cb.on_toast(i18n.tr("toasts.board2d_annotation_deleted"));
            }
            ImGui::Spacing();
            ImGui::Separator();
        }
    }

    // Tactical Caption Multi-Line Input
    if (synced_step_idx_ != active_step_index_ || synced_doc_id_ != doc.id) {
        copyStringToBuf(kf.caption, caption_buf_, sizeof(caption_buf_));
        synced_step_idx_ = active_step_index_;
    }
    ImGui::TextColored(pal.muted, "%s", i18n.tr("board2d.step_caption").c_str());
    const float cap_h = std::max(60.0f, ImGui::GetContentRegionAvail().y - 6.0f);
    if (ImGui::InputTextMultiline("##StepCaptionInput", caption_buf_, sizeof(caption_buf_), ImVec2(-1.0f, cap_h))) {
        kf.caption = caption_buf_;
        if (db != nullptr && db->isOpen()) {
            (void)doc.saveToDatabase(*db);
        }
    }
}

void Board2DPanel::renderBottomKeyframeStrip(
    std::vector<board2d::BoardDocument>& documents,
    board2d::BoardDocument& doc,
    CommandStack& command_stack,
    ProjectDatabase* db,
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    const Board2DPanelCallbacks& cb
) {
    const ThemePalette& pal = theme.palette();

    // Top row: Transport + Keyframe Step Actions + Export + Insert into Video Timeline CTA
    const std::string play_lbl =
        std::string(is_playing_ ? icons::kPause : icons::kPlay) + "  " +
        (is_playing_ ? i18n.tr("board2d.pause") : i18n.tr("board2d.play")) + "##B2DPlayBtn";
    if (Ui::CompactButton(play_lbl.c_str(), theme)) {
        if (doc.keyframes.size() <= 1 && !is_playing_) {
            if (cb.on_toast) {
                cb.on_toast(i18n.tr("toasts.board2d_need_2_steps"));
            }
        } else {
            is_playing_ = !is_playing_;
            if (is_playing_ && playhead_ms_ >= doc.totalDurationMs()) {
                playhead_ms_ = 0;
            }
        }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.board2d_play_desc").c_str());
    }
    ImGui::SameLine(0.0f, 6.0f);
    const std::string stop_lbl = std::string(icons::kSquare) + "  " + i18n.tr("board2d.stop") + "##B2DStopBtn";
    if (Ui::CompactButton(stop_lbl.c_str(), theme)) {
        stopPlayback();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.board2d_stop_desc").c_str());
    }
    ImGui::SameLine(0.0f, 12.0f);

    const std::string add_lbl = std::string(icons::kPlus) + "  " + i18n.tr("board2d.add_step") + "##B2DAddStep";
    if (Ui::CompactButton(add_lbl.c_str(), theme)) {
        board2d::BoardDocument before = doc;
        board2d::BoardDocument after = doc;
        const size_t new_idx = after.addKeyframe();
        board2d::BoardDocument::commitMutationById(
            documents, doc.id, command_stack, db, "Add Board Keyframe", std::move(before), std::move(after)
        );
        active_step_index_ = new_idx;
        stopPlayback();
        if (cb.on_toast) {
            cb.on_toast(i18n.tr("toasts.board2d_step_added") + " " + std::to_string(new_idx + 1));
        }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.board2d_add_step_desc").c_str());
    }
    ImGui::SameLine(0.0f, 6.0f);
    if (ImGui::Button((i18n.tr("board2d.duplicate_step") + "##B2DDupStep").c_str())) {
        board2d::BoardDocument before = doc;
        board2d::BoardDocument after = doc;
        const size_t new_idx = after.duplicateKeyframe(active_step_index_);
        board2d::BoardDocument::commitMutationById(
            documents, doc.id, command_stack, db, "Duplicate Board Keyframe", std::move(before), std::move(after)
        );
        active_step_index_ = new_idx;
        stopPlayback();
        if (cb.on_toast) {
            cb.on_toast(i18n.tr("toasts.board2d_step_duplicated") + " " + std::to_string(new_idx + 1));
        }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.board2d_dup_step_desc").c_str());
    }
    ImGui::SameLine(0.0f, 6.0f);
    const bool single_step = (doc.keyframes.size() <= 1);
    ImGui::BeginDisabled(single_step);
    if (ImGui::Button((i18n.tr("board2d.delete_step") + "##B2DDelStep").c_str())) {
        board2d::BoardDocument before = doc;
        board2d::BoardDocument after = doc;
        if (after.removeKeyframe(active_step_index_)) {
            board2d::BoardDocument::commitMutationById(
                documents, doc.id, command_stack, db, "Delete Board Keyframe", std::move(before), std::move(after)
            );
            if (active_step_index_ >= doc.keyframes.size()) {
                active_step_index_ = doc.keyframes.size() - 1;
            }
            stopPlayback();
            if (cb.on_toast) {
                cb.on_toast(i18n.tr("toasts.board2d_step_deleted"));
            }
        }
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && single_step) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.min_one_step").c_str());
    }

    // Right-aligned Export PNG / Export MP4 / Primary Accent Insert into Video Timeline
    const std::string png_lbl = i18n.tr("board2d.export_png") + "##B2DExportPng";
    const std::string mp4_lbl = i18n.tr("board2d.export_mp4") + "##B2DExportMp4";
    const std::string ins_lbl = i18n.tr("board2d.insert_into_timeline") + "##B2DInsertTimeline";

    const float btn_pad = ImGui::GetStyle().FramePadding.x * 2.0f;
    const float w_png = ImGui::CalcTextSize(i18n.tr("board2d.export_png").c_str()).x + btn_pad;
    const float w_mp4 = ImGui::CalcTextSize(i18n.tr("board2d.export_mp4").c_str()).x + btn_pad;
    const float w_ins = ImGui::CalcTextSize(i18n.tr("board2d.insert_into_timeline").c_str()).x + btn_pad + 8.0f;
    const float right_group_w = w_png + w_mp4 + w_ins + 16.0f;
    const float cur_x = ImGui::GetCursorPosX();
    const float target_x = ImGui::GetWindowContentRegionMax().x - right_group_w;
    if (target_x > cur_x + 8.0f) {
        ImGui::SameLine();
        ImGui::SetCursorPosX(target_x);
    } else {
        ImGui::SameLine(0.0f, 12.0f);
    }

    if (ImGui::Button(png_lbl.c_str(), ImVec2(w_png, 0.0f))) {
        if (cb.on_export_png) {
            cb.on_export_png(doc, active_step_index_);
        }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.board2d_export_png_desc").c_str());
    }
    ImGui::SameLine(0.0f, 6.0f);
    if (ImGui::Button(mp4_lbl.c_str(), ImVec2(w_mp4, 0.0f))) {
        if (cb.on_export_mp4) {
            cb.on_export_mp4(doc);
        }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.board2d_export_mp4_desc").c_str());
    }
    ImGui::SameLine(0.0f, 8.0f);
    pushAccentButton(pal);
    if (ImGui::Button(ins_lbl.c_str(), ImVec2(w_ins, 0.0f))) {
        if (cb.on_insert_into_timeline) {
            cb.on_insert_into_timeline(doc);
        }
    }
    popAccentButton();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.board2d_insert_timeline_desc").c_str());
    }

    ImGui::Spacing();

    // Horizontal scrollable keyframe cards with crisp header & mini pitch previews
    ImGui::BeginChild(
        "##Board2DKeyframeCards",
        ImVec2(-1.0f, -1.0f),
        ImGuiChildFlags_None,
        ImGuiWindowFlags_HorizontalScrollbar
    );
    {
        const UiMetrics& bm = theme.metrics();
        const float card_w = 156.0f;
        const float card_h = std::max(84.0f, ImGui::GetContentRegionAvail().y - 4.0f);
        for (size_t i = 0; i < doc.keyframes.size(); ++i) {
            if (i > 0) {
                ImGui::SameLine(0.0f, bm.sp_8);
            }
            const bool is_sel = (i == active_step_index_);
            ImGui::PushStyleColor(ImGuiCol_ChildBg, is_sel ? pal.bg_elevated : pal.bg_card);
            ImGui::PushStyleColor(ImGuiCol_Border, is_sel ? pal.accent : pal.border);
            ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, is_sel ? 2.0f : 1.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 6.0f));
            const std::string cid = "##StepCard" + std::to_string(i);
            if (ImGui::BeginChild(
                    cid.c_str(),
                    ImVec2(card_w, card_h),
                    ImGuiChildFlags_Border,
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
                const ImVec2 c_min = ImGui::GetWindowPos();
                ImDrawList* cdl = ImGui::GetWindowDrawList();
                if (is_sel) {
                    cdl->AddRectFilled(
                        ImVec2(c_min.x, c_min.y),
                        ImVec2(c_min.x + card_w, c_min.y + 3.0f),
                        ThemePalette::toU32(pal.accent),
                        bm.radius_panel
                    );
                }

                // Clean header row: Step label left, duration right
                char step_buf[32] = {};
                std::snprintf(step_buf, sizeof(step_buf), "%s %zu", i18n.tr("board2d.step_label").c_str(), i + 1);
                char dur_buf[24] = {};
                std::snprintf(dur_buf, sizeof(dur_buf), "%.1fs", static_cast<double>(doc.keyframes[i].duration_ms) / 1000.0);

                ImGui::PushFont(theme.fontCaption());
                ImGui::TextColored(is_sel ? pal.accent : pal.text_primary, "%s", step_buf);
                const float dur_w = ImGui::CalcTextSize(dur_buf).x;
                ImGui::SameLine(std::max(60.0f, card_w - 16.0f - dur_w));
                ImGui::TextColored(pal.text_secondary, "%s", dur_buf);
                ImGui::PopFont();

                // Mini pitch thumbnail strictly inside the remaining region below header
                const ImVec2 mini_origin = ImGui::GetCursorScreenPos();
                const ImVec2 mini_avail = ImGui::GetContentRegionAvail();
                if (mini_avail.x >= 20.0f && mini_avail.y >= 16.0f) {
                    const board2d::BoardPitchRect mini_rect = board2d::BoardAnimator::computePitchRect(
                        mini_origin.x,
                        mini_origin.y,
                        mini_avail.x,
                        mini_avail.y,
                        doc.pitchLengthMeters(),
                        doc.pitchWidthMeters(),
                        doc.orientation,
                        2.0f
                    );
                    const board2d::BoardFrameState mini_st = board2d::BoardAnimator::evaluateStep(doc, i);
                    drawFrameStateImGui(cdl, mini_rect, mini_st, pal, {}, {}, false, true);
                }

                ImGui::SetCursorScreenPos(c_min);
                if (ImGui::InvisibleButton(("##StepSelectBtn" + std::to_string(i)).c_str(), ImVec2(card_w, card_h))) {
                    active_step_index_ = i;
                    is_playing_ = false;
                    playhead_ms_ = doc.keyframeStartMs(i);
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor(2);
        }
    }
    ImGui::EndChild();
}

} // namespace replaylark
