#include "ui/ClipListPanel.hpp"
#include "ui/IconsLucide.hpp"

#include "ui/CodingBoardPanel.hpp"

#include <glad/glad.h>
#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <utility>

namespace replaylark {

namespace {

constexpr const char* kClipDragPayloadType = "REPLAYLARK_CLIP_REORDER";

TimecodeMs quantizeThumbMs(TimecodeMs ms) noexcept {
    // Round to nearest 250 ms bucket to maximize thumbnail reuse.
    return std::max<TimecodeMs>(0, (ms / 250) * 250);
}

void copyToBuf(const std::string& src, char* dst, size_t dst_size) {
    if (dst_size == 0) return;
    const size_t n = std::min(src.size(), dst_size - 1);
    std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

std::string joinTags(const std::vector<std::string>& tags) {
    std::string out;
    for (size_t i = 0; i < tags.size(); ++i) {
        if (i > 0) out += ", ";
        out += tags[i];
    }
    return out;
}

std::vector<std::string> splitTags(const std::string& csv) {
    std::vector<std::string> out;
    std::stringstream ss(csv);
    std::string item;
    while (std::getline(ss, item, ',')) {
        size_t s = 0;
        while (s < item.size() && std::isspace(static_cast<unsigned char>(item[s])) != 0) ++s;
        size_t e = item.size();
        while (e > s && std::isspace(static_cast<unsigned char>(item[e - 1])) != 0) --e;
        if (e > s) {
            out.push_back(item.substr(s, e - s));
        }
    }
    return out;
}

// Draws a crisp vector sentiment glyph (no emoji font dependency, zero hardcoded IM_COL32).
void drawSentimentIcon(ImDrawList* dl, ImVec2 center, float radius, SentimentFilter kind, ImU32 col) {
    switch (kind) {
        case SentimentFilter::Positive:
            dl->AddLine(
                ImVec2(center.x - radius, center.y),
                ImVec2(center.x + radius, center.y),
                col,
                1.6f
            );
            dl->AddLine(
                ImVec2(center.x, center.y - radius),
                ImVec2(center.x, center.y + radius),
                col,
                1.6f
            );
            break;
        case SentimentFilter::Negative:
            dl->AddLine(
                ImVec2(center.x - radius, center.y),
                ImVec2(center.x + radius, center.y),
                col,
                1.8f
            );
            break;
        case SentimentFilter::Neutral:
            dl->AddCircle(center, radius * 0.75f, col, 12, 1.5f);
            break;
        case SentimentFilter::All:
            dl->AddCircleFilled(center, radius * 0.65f, col, 12);
            break;
    }
}

} // namespace

ClipListPanel::~ClipListPanel() {
    shutdown();
}

void ClipListPanel::shutdown() noexcept {
    thumb_gen_.cancel();
    thumb_textures_.clear();
    requested_thumb_ms_.clear();
}

void ClipListPanel::setActiveVideoSource(
    const std::filesystem::path& video_path,
    const std::filesystem::path& cache_root
) {
    if (video_path == video_path_ && cache_root == cache_root_) {
        return;
    }
    thumb_gen_.cancel();
    thumb_textures_.clear();
    requested_thumb_ms_.clear();
    video_path_ = video_path;
    cache_root_ = cache_root;
    clip_playback_active_ = false;
    playback_clip_id_.clear();
}

void ClipListPanel::pumpReadyThumbnails() {
    const auto ready = thumb_gen_.popReadyThumbnails();
    for (const auto& img : ready) {
        if (img.width <= 0 || img.height <= 0 || img.rgba_pixels.empty()) {
            continue;
        }
        if (thumb_textures_.size() >= kMaxCachedThumbTextures) {
            thumb_textures_.erase(thumb_textures_.begin());
        }
        GLuint tid = 0;
        glGenTextures(1, &tid);
        if (tid != 0) {
            glBindTexture(GL_TEXTURE_2D, tid);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTexImage2D(
                GL_TEXTURE_2D,
                0,
                GL_RGBA8,
                img.width,
                img.height,
                0,
                GL_RGBA,
                GL_UNSIGNED_BYTE,
                img.rgba_pixels.data()
            );
            glBindTexture(GL_TEXTURE_2D, 0);
            GlTexture tex;
            tex.assign(tid, img.width, img.height);
            thumb_textures_[quantizeThumbMs(img.time_ms)] = std::move(tex);
        }
    }
}

void ClipListPanel::requestMissingThumbnails(const std::vector<TimecodeMs>& needed_timestamps) {
    if (video_path_.empty() || cache_root_.empty() || needed_timestamps.empty()) {
        return;
    }
    std::vector<TimecodeMs> batch;
    for (TimecodeMs ms : needed_timestamps) {
        const TimecodeMs q = quantizeThumbMs(ms);
        if (thumb_textures_.count(q) == 0 && requested_thumb_ms_.count(q) == 0) {
            requested_thumb_ms_.insert(q);
            batch.push_back(q);
        }
    }
    if (!batch.empty() && !thumb_gen_.isBusy()) {
        thumb_gen_.requestThumbnails(video_path_, cache_root_, batch);
    }
}

ImTextureID ClipListPanel::lookupThumbnail(TimecodeMs in_ms) const noexcept {
    const auto it = thumb_textures_.find(quantizeThumbMs(in_ms));
    if (it == thumb_textures_.end() || !it->second.valid()) {
        return static_cast<ImTextureID>(0);
    }
    return static_cast<ImTextureID>(static_cast<uintptr_t>(it->second.id()));
}

void ClipListPanel::updateClipPlayback(
    const ClipManager& clip_manager,
    bool is_playing,
    TimecodeMs current_playhead_ms,
    const ClipListPanelCallbacks& callbacks
) {
    if (!clip_playback_active_ || playback_clip_id_.empty()) {
        return;
    }
    const auto clip_opt = clip_manager.findClipById(playback_clip_id_);
    if (!clip_opt.has_value()) {
        clip_playback_active_ = false;
        return;
    }
    if (!is_playing) {
        clip_playback_active_ = false;
        return;
    }

    const TaggedClip& clip = *clip_opt;
    if (current_playhead_ms >= clip.out_ms) {
        if (loop_clip_) {
            if (callbacks.on_seek_to_ms) {
                callbacks.on_seek_to_ms(clip.in_ms);
            }
        } else {
            clip_playback_active_ = false;
            if (callbacks.on_pause_video) {
                callbacks.on_pause_video();
            }
        }
    }
}

void ClipListPanel::render(
    ClipManager& clip_manager,
    const CodingBoardModel& board,
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    bool has_video,
    TimecodeMs playhead_ms,
    TimecodeMs media_duration_ms,
    double video_fps,
    const ClipListPanelCallbacks& callbacks,
    AutoSuggestUiState* auto_suggest
) {
    pumpReadyThumbnails();

    const auto& pal = theme.palette();
    const UiMetrics& tm = theme.metrics();
    const float s = theme.dpiScale();

    // Auto-Suggest Moments action strip + 2-tab switch: Clips (M) | Suggested (N)
    if (auto_suggest != nullptr) {
        const float full_w = ImGui::GetContentRegionAvail().x;
        if (auto_suggest->is_scanning) {
            const float cancel_w = std::round(64.0f * s);
            const float bar_w = std::max(60.0f, full_w - cancel_w - tm.sp_4);
            const std::string stage_lbl = auto_suggest->stage_key.empty()
                ? i18n.tr("auto_suggest.scanning")
                : i18n.tr(auto_suggest->stage_key);
            char prog_txt[96] = {};
            std::snprintf(
                prog_txt,
                sizeof(prog_txt),
                "%s (%d%%)",
                stage_lbl.c_str(),
                std::clamp(static_cast<int>(std::lround(auto_suggest->progress * 100.0f)), 0, 100)
            );
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram, pal.accent);
            ImGui::ProgressBar(auto_suggest->progress, ImVec2(bar_w, tm.control_h_sm), prog_txt);
            ImGui::PopStyleColor();
            ImGui::SameLine(0.0f, tm.sp_4);
            if (ImGui::Button((i18n.tr("common.cancel") + "##CancelSuggest").c_str(), ImVec2(cancel_w, tm.control_h_sm))) {
                if (callbacks.on_cancel_auto_suggest) {
                    callbacks.on_cancel_auto_suggest();
                }
            }
        } else {
            const std::string btn_lbl = std::string(icons::kOrbit) + "  " + i18n.tr("auto_suggest.button") + "##AutoSuggestBtn";
            ImGui::BeginDisabled(!has_video);
            ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_subtle);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.bg_control_hover);
            ImGui::PushStyleColor(ImGuiCol_Border, pal.accent);
            ImGui::PushStyleColor(ImGuiCol_Text, pal.text_primary);
            if (ImGui::Button(btn_lbl.c_str(), ImVec2(full_w, tm.control_h_sm))) {
                if (callbacks.on_start_auto_suggest) {
                    callbacks.on_start_auto_suggest();
                }
            }
            ImGui::PopStyleColor(4);
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("%s", i18n.tr(has_video ? "auto_suggest.button_tip" : "tooltips.import_video_first").c_str());
            }
        }

        ImGui::Dummy(ImVec2(0.0f, tm.sp_4));

        // 2-Tab Switch: Clips (M) | Suggested (N)
        const int clip_cnt = static_cast<int>(clip_manager.clips().size());
        const int pend_cnt = (auto_suggest->scan_result != nullptr)
            ? auto_suggest->scan_result->pendingCount()
            : 0;
        const float tab_gap = 4.0f;
        const float tab_w = (full_w - tab_gap) * 0.5f;
        const float tab_h = std::round(26.0f * s);

        char t0_buf[64] = {};
        std::snprintf(t0_buf, sizeof(t0_buf), "%s (%d)##TabClips", i18n.tr("auto_suggest.tab_clips").c_str(), clip_cnt);
        char t1_buf[64] = {};
        std::snprintf(t1_buf, sizeof(t1_buf), "%s (%d)##TabSuggested", i18n.tr("auto_suggest.tab_suggested").c_str(), pend_cnt);

        for (int t = 0; t < 2; ++t) {
            if (t == 1) ImGui::SameLine(0.0f, tab_gap);
            const bool active = (active_panel_tab_ == t);
            if (active) {
                ImGui::PushStyleColor(ImGuiCol_Button, pal.accent);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.accent_hover);
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.accent_active);
                ImGui::PushStyleColor(ImGuiCol_Text, pal.accent_text);
                ImGui::PushStyleColor(ImGuiCol_Border, pal.accent);
            } else {
                ImGui::PushStyleColor(ImGuiCol_Button, pal.bg_card);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.bg_control_hover);
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.bg_control);
                ImGui::PushStyleColor(ImGuiCol_Text, (t == 1 && pend_cnt > 0) ? pal.accent : pal.text_secondary);
                ImGui::PushStyleColor(ImGuiCol_Border, (t == 1 && pend_cnt > 0) ? pal.accent : pal.border);
            }
            if (ImGui::Button(t == 0 ? t0_buf : t1_buf, ImVec2(tab_w, tab_h))) {
                active_panel_tab_ = t;
            }
            ImGui::PopStyleColor(5);
        }

        ImGui::Dummy(ImVec2(0.0f, tm.sp_4));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(0.0f, tm.sp_4));

        // Suggested Moments Tab Content
        if (active_panel_tab_ == 1) {
            const int hi_cnt = (auto_suggest->scan_result != nullptr)
                ? auto_suggest->scan_result->pendingHighConfidenceCount(0.75f)
                : 0;
            if (hi_cnt > 0) {
                char hi_lbl[96] = {};
                std::snprintf(
                    hi_lbl,
                    sizeof(hi_lbl),
                    "%s (%d)##AcceptAllHighConf",
                    i18n.tr("auto_suggest.accept_all_high").c_str(),
                    hi_cnt
                );
                if (Ui::PrimaryButton(hi_lbl, theme, full_w, tm.control_h_sm)) {
                    if (callbacks.on_accept_all_high_conf) {
                        callbacks.on_accept_all_high_conf();
                    }
                }
                ImGui::Dummy(ImVec2(0.0f, tm.sp_4));
            }

            if (ImGui::BeginChild("##SuggestedMomentsScroll", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None)) {
                if (pend_cnt == 0) {
                    ImGui::Dummy(ImVec2(0.0f, tm.sp_12));
                    ImGui::PushTextWrapPos(0.0f);
                    ImGui::TextColored(pal.text_secondary, "%s", i18n.tr("auto_suggest.empty_state").c_str());
                    ImGui::PopTextWrapPos();
                } else if (auto_suggest->scan_result != nullptr) {
                    const float card_h = std::round(96.0f * s);
                    for (size_t i = 0; i < auto_suggest->scan_result->suggestions.size(); ++i) {
                        const auto& sg = auto_suggest->scan_result->suggestions[i];
                        if (sg.status != SuggestionStatus::Pending) {
                            continue;
                        }
                        ImGui::PushID(static_cast<int>(2000 + i));
                        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_card);
                        ImGui::PushStyleColor(ImGuiCol_Border, pal.border);
                        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(tm.sp_8, tm.sp_8));
                        if (ImGui::BeginChild(
                                "##SuggCard",
                                ImVec2(-1.0f, card_h),
                                ImGuiChildFlags_Border,
                                ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
                            const float iw = ImGui::GetContentRegionAvail().x;
                            const int total_sec = static_cast<int>(sg.timestamp_ms / 1000);
                            char ts_buf[24] = {};
                            std::snprintf(ts_buf, sizeof(ts_buf), "%02d:%02d", total_sec / 60, total_sec % 60);
                            const int conf_pct = std::clamp(static_cast<int>(std::lround(sg.confidence * 100.0f)), 0, 99);

                            // Top row: Timestamp + Phase Tag + Confidence %
                            ImGui::TextColored(pal.text_primary, "%s", ts_buf);
                            ImGui::SameLine(0.0f, tm.sp_8);
                            const ImVec4 tag_col = ThemeManager::parseHexColor(sg.color_hex, pal.accent);
                            ImGui::TextColored(tag_col, "%s", sg.suggested_label.c_str());
                            char pct_buf[16] = {};
                            std::snprintf(pct_buf, sizeof(pct_buf), "%d%%", conf_pct);
                            const float pw = ImGui::CalcTextSize(pct_buf).x;
                            ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 6.0f, iw - pw));
                            ImGui::TextColored(conf_pct >= 75 ? pal.semantic_positive : pal.text_secondary, "%s", pct_buf);

                            // Thin confidence bar
                            const ImVec2 pb_pos = ImGui::GetCursorScreenPos();
                            ImDrawList* cdl = ImGui::GetWindowDrawList();
                            cdl->AddRectFilled(pb_pos, ImVec2(pb_pos.x + iw, pb_pos.y + 3.0f), ThemePalette::toU32(pal.bg_control), 1.5f);
                            cdl->AddRectFilled(
                                pb_pos,
                                ImVec2(pb_pos.x + iw * sg.confidence, pb_pos.y + 3.0f),
                                ThemePalette::toU32(conf_pct >= 75 ? pal.semantic_positive : pal.accent),
                                1.5f
                            );
                            ImGui::Dummy(ImVec2(0.0f, 5.0f));

                            // Plain-language localized reason
                            char reason_buf[160] = {};
                            if (sg.reason_code == "crowd_wide_shot") {
                                std::snprintf(
                                    reason_buf,
                                    sizeof(reason_buf),
                                    "%s +%.1f dB - %d %s",
                                    i18n.tr("auto_suggest.reason_crowd").c_str(),
                                    static_cast<double>(sg.crowd_peak_db),
                                    sg.active_players,
                                    i18n.tr("auto_suggest.reason_players_wide").c_str()
                                );
                            } else {
                                std::snprintf(
                                    reason_buf,
                                    sizeof(reason_buf),
                                    "%d %s",
                                    sg.active_players,
                                    i18n.tr("auto_suggest.reason_players_wide").c_str()
                                );
                            }
                            ImGui::PushFont(theme.fontCaption());
                            ImGui::TextColored(pal.text_secondary, "%s", reason_buf);
                            ImGui::PopFont();

                            ImGui::Dummy(ImVec2(0.0f, 4.0f));

                            // 3 instant action buttons: Preview | Accept | Skip
                            const float bgap = 4.0f;
                            const float bw = (iw - bgap * 2.0f) / 3.0f;
                            const float bh = std::round(22.0f * s);
                            if (ImGui::Button((i18n.tr("auto_suggest.preview") + "##SuggPrev").c_str(), ImVec2(bw, bh))) {
                                if (callbacks.on_preview_suggestion) {
                                    callbacks.on_preview_suggestion(sg);
                                }
                            }
                            ImGui::SameLine(0.0f, bgap);
                            ImGui::PushStyleColor(ImGuiCol_Button, pal.accent);
                            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.accent_hover);
                            ImGui::PushStyleColor(ImGuiCol_Text, pal.accent_text);
                            if (ImGui::Button((i18n.tr("auto_suggest.accept") + "##SuggAcc").c_str(), ImVec2(bw, bh))) {
                                if (callbacks.on_accept_suggestion) {
                                    callbacks.on_accept_suggestion(sg.id);
                                }
                            }
                            ImGui::PopStyleColor(3);
                            ImGui::SameLine(0.0f, bgap);
                            if (ImGui::Button((i18n.tr("auto_suggest.skip") + "##SuggSkip").c_str(), ImVec2(bw, bh))) {
                                if (callbacks.on_skip_suggestion) {
                                    callbacks.on_skip_suggestion(sg.id);
                                }
                            }
                        }
                        ImGui::EndChild();
                        ImGui::PopStyleVar();
                        ImGui::PopStyleColor(2);
                        ImGui::Dummy(ImVec2(0.0f, tm.sp_4));
                        ImGui::PopID();
                    }
                }
            }
            ImGui::EndChild();
            return;
        }
    }

    filter_.search_query = search_buf_;

    const std::vector<TaggedClip> visible_flat = ClipSorterFilter::filterAndSort(
        clip_manager.clips(),
        filter_,
        sort_rule_,
        board.phaseSortOrder()
    );

    renderFilterHeader(clip_manager, board, theme, i18n, visible_flat, callbacks);

    ImGui::Separator();
    ImGui::Spacing();

    // Reserve space at the bottom for Quick Trimmer + Primary Accent CTA.
    const float trimmer_h = meta_expanded_ ? 268.0f : 172.0f;
    const float cta_h = 40.0f;
    const float summary_h = 22.0f;
    const float list_h = std::max(80.0f, ImGui::GetContentRegionAvail().y - trimmer_h - cta_h - summary_h - 14.0f);

    std::vector<TimecodeMs> missing_thumbs;

    if (ImGui::BeginChild("##cl_rows_scroll", ImVec2(0.0f, list_h), ImGuiChildFlags_None)) {
        if (clip_manager.clips().empty()) {
            const UiMetrics& cm = theme.metrics();
            ImGui::Dummy(ImVec2(0.0f, cm.sp_12));
            ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_card);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(cm.sp_16, cm.sp_16));
            if (ImGui::BeginChild(
                    "##ClipListEmptyCard",
                    ImVec2(-1.0f, 118.0f),
                    ImGuiChildFlags_Border,
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
                const float iw = ImGui::GetContentRegionAvail().x;
                const ImVec2 isz = ImGui::CalcTextSize(icons::kTag);
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (iw - isz.x) * 0.5f));
                ImGui::TextColored(pal.accent, "%s", icons::kTag);
                ImGui::Dummy(ImVec2(0.0f, 4.0f));
                ImGui::PushFont(theme.fontPanelTitle());
                const std::string et = i18n.tr("hints.clips_empty_title");
                const ImVec2 tsz = ImGui::CalcTextSize(et.c_str());
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (iw - tsz.x) * 0.5f));
                ImGui::TextColored(pal.text_primary, "%s", et.c_str());
                ImGui::PopFont();
                ImGui::Dummy(ImVec2(0.0f, 4.0f));
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextColored(pal.text_secondary, "%s", i18n.tr("tagging.no_clips_empty").c_str());
                ImGui::PopTextWrapPos();
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
        } else if (visible_flat.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, pal.muted);
            ImGui::TextWrapped("%s", i18n.tr("tagging.no_clips_filtered").c_str());
            ImGui::PopStyleColor();
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Button, pal.accent);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.accent_hover);
            ImGui::PushStyleColor(ImGuiCol_Text, pal.accent_text);
            if (ImGui::SmallButton((i18n.tr("tagging.clear_filters") + "##cl_clr_filters").c_str())) {
                filter_ = ClipFilterCriteria{};
                search_buf_[0] = '\0';
            }
            ImGui::PopStyleColor(3);
        } else if (view_mode_ == ClipViewMode::ByTime) {
            const bool allow_drag = (sort_rule_ == ClipSortRule::ManualCustom);
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(visible_flat.size()), 60.0f);
            while (clipper.Step()) {
                for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                    renderClipRow(
                        clip_manager,
                        visible_flat[static_cast<size_t>(row)],
                        row,
                        visible_flat,
                        allow_drag,
                        has_video,
                        theme,
                        i18n,
                        callbacks,
                        missing_thumbs
                    );
                }
            }
        } else {
            const auto buckets = ClipSorterFilter::groupClips(
                clip_manager.clips(),
                filter_,
                sort_rule_,
                board.phaseSortOrder()
            );
            for (const auto& bucket : buckets) {
                char hdr[128] = {};
                std::snprintf(
                    hdr,
                    sizeof(hdr),
                    "%s (%zu)##cl_grp_%s",
                    bucket.group_name.c_str(),
                    bucket.clips.size(),
                    bucket.group_name.c_str()
                );
                ImGui::PushStyleColor(ImGuiCol_Header, pal.panel);
                ImGui::PushStyleColor(ImGuiCol_HeaderHovered, pal.card_hover);
                ImGui::PushStyleColor(ImGuiCol_HeaderActive, pal.card);
                const bool open = ImGui::CollapsingHeader(hdr, ImGuiTreeNodeFlags_DefaultOpen);
                ImGui::PopStyleColor(3);
                if (!open) {
                    continue;
                }
                ImGuiListClipper clipper;
                clipper.Begin(static_cast<int>(bucket.clips.size()), 60.0f);
                while (clipper.Step()) {
                    for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                        renderClipRow(
                            clip_manager,
                            bucket.clips[static_cast<size_t>(row)],
                            row,
                            bucket.clips,
                            true,
                            has_video,
                            theme,
                            i18n,
                            callbacks,
                            missing_thumbs
                        );
                    }
                }
            }
        }
    }
    ImGui::EndChild();

    requestMissingThumbnails(missing_thumbs);

    // Compact Project Tag Summary Strip: Visible / Total | +P | -M
    {
        const ClipSummaryStats stats = clip_manager.computeSummaryStats();
        const size_t pos_cnt = stats.count_by_sentiment.count(SentimentFlag::Positive)
            ? stats.count_by_sentiment.at(SentimentFlag::Positive)
            : 0u;
        const size_t neg_cnt = stats.count_by_sentiment.count(SentimentFlag::Negative)
            ? stats.count_by_sentiment.at(SentimentFlag::Negative)
            : 0u;
        if (theme.fontMono() != nullptr) {
            ImGui::PushFont(theme.fontMono());
        }
        if (visible_flat.size() != stats.total_clips) {
            ImGui::TextColored(
                pal.accent,
                "%zu/%zu |",
                visible_flat.size(),
                stats.total_clips
            );
        } else {
            ImGui::TextColored(
                pal.muted,
                "%s: %zu |",
                i18n.tr("tagging.summary_total").c_str(),
                stats.total_clips
            );
        }
        ImGui::SameLine(0.0f, 6.0f);
        ImGui::TextColored(pal.positive, "+%zu", pos_cnt);
        ImGui::SameLine(0.0f, 6.0f);
        ImGui::TextColored(pal.muted, "|");
        ImGui::SameLine(0.0f, 6.0f);
        ImGui::TextColored(pal.negative, "-%zu", neg_cnt);
        if (theme.fontMono() != nullptr) {
            ImGui::PopFont();
        }
    }

    ImGui::Separator();

    // Pinned Quick Non-Destructive Trimmer.
    if (ImGui::BeginChild("##cl_trimmer_box", ImVec2(0.0f, trimmer_h), ImGuiChildFlags_None)) {
        renderQuickTrimmer(
            clip_manager,
            theme,
            i18n,
            has_video,
            playhead_ms,
            media_duration_ms,
            video_fps,
            callbacks
        );
    }
    ImGui::EndChild();

    ImGui::Spacing();

    // Primary Accent CTA: Send Selected to Editor (40 px)
    const size_t sel_count = clip_manager.selectedClipIds().size();
    ImGui::BeginDisabled(sel_count == 0);
    const std::string cta_label =
        std::string(icons::kSend) + "  " +
        i18n.tr("tagging.send_to_editor") +
        (sel_count > 0 ? (" (" + std::to_string(sel_count) + ")") : "") +
        "##cl_send_editor";
    if (Ui::PrimaryButton(cta_label.c_str(), theme, -FLT_MIN, theme.metrics().cta_h)) {
        const auto seq_res = clip_manager.buildEditorSequenceFromSelected("Match Sequence");
        if (seq_res.ok()) {
            if (callbacks.on_toast) {
                callbacks.on_toast(
                    i18n.tr("tagging.sent_to_editor_toast") + " (" + std::to_string(sel_count) + ")",
                    false
                );
            }
            if (callbacks.on_sent_to_editor) {
                callbacks.on_sent_to_editor(seq_res.value(), sel_count);
            }
        }
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && sel_count == 0) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.select_clip_first").c_str());
    }
}

void ClipListPanel::renderFilterHeader(
    ClipManager& clip_manager,
    const CodingBoardModel& board,
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    const std::vector<TaggedClip>& visible_clips,
    const ClipListPanelCallbacks& callbacks
) {
    const auto& pal = theme.palette();
    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float half_w = std::max(60.0f, (avail_w - spacing) * 0.5f);

    // 1. Segmented View Switcher: By Time | By Group.
    auto drawModeBtn = [&](const std::string& label, ClipViewMode mode, const char* id) {
        const bool active = (view_mode_ == mode);
        if (active) {
            ImGui::PushStyleColor(ImGuiCol_Button, pal.accent);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.accent_hover);
            ImGui::PushStyleColor(ImGuiCol_Text, pal.accent_text);
        } else {
            ImGui::PushStyleColor(ImGuiCol_Button, pal.card);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.card_hover);
            ImGui::PushStyleColor(ImGuiCol_Text, pal.ink);
        }
        if (ImGui::Button((label + id).c_str(), ImVec2(half_w, 24.0f))) {
            view_mode_ = mode;
        }
        ImGui::PopStyleColor(3);
    };

    drawModeBtn(i18n.tr("tagging.view_by_time"), ClipViewMode::ByTime, "##cl_vtime");
    ImGui::SameLine();
    drawModeBtn(i18n.tr("tagging.view_by_group"), ClipViewMode::ByGroup, "##cl_vgrp");

    // 2. Sort dropdown + 1-click Auto-Sort by Phase.
    const std::string s0 = i18n.tr("tagging.sort_chronological");
    const std::string s1 = i18n.tr("tagging.sort_phase_order");
    const std::string s2 = i18n.tr("tagging.sort_label");
    const std::string s3 = i18n.tr("tagging.sort_manual");
    const char* sort_labels[4] = {s0.c_str(), s1.c_str(), s2.c_str(), s3.c_str()};
    int sort_idx = static_cast<int>(sort_rule_);
    ImGui::SetNextItemWidth(half_w);
    if (ImGui::Combo("##cl_sort_combo", &sort_idx, sort_labels, 4)) {
        sort_rule_ = static_cast<ClipSortRule>(sort_idx);
    }

    ImGui::SameLine();

    const bool no_clips = clip_manager.clips().empty();
    ImGui::BeginDisabled(no_clips);
    if (ImGui::Button((i18n.tr("tagging.auto_sort_phase") + "##cl_autosort").c_str(),
                      ImVec2(half_w, 24.0f))) {
        if (ClipSorterFilter::applyAutoSortToManualIndices(
                clip_manager,
                ClipSortRule::ByPhaseOrder,
                board.phaseSortOrder()
            ).ok()) {
            sort_rule_ = ClipSortRule::ManualCustom;
            if (callbacks.on_toast) {
                callbacks.on_toast(i18n.tr("toasts.clips_sorted_phase"), false);
            }
        }
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && no_clips) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.no_clips_to_sort").c_str());
    }

    // 3. Compact search input + inline clear button + live visible count.
    const bool has_search = (search_buf_[0] != '\0');
    const float clear_w = has_search ? 26.0f : 0.0f;
    ImGui::SetNextItemWidth(has_search ? std::max(60.0f, avail_w - clear_w - 4.0f) : -1.0f);
    ImGui::InputTextWithHint(
        "##cl_search",
        i18n.tr("tagging.search_placeholder").c_str(),
        search_buf_,
        sizeof(search_buf_)
    );
    if (has_search) {
        ImGui::SameLine(0.0f, 4.0f);
        if (Ui::IconButton((std::string(icons::kX) + "##cl_clr_search").c_str(), theme, 24.0f)) {
            search_buf_[0] = '\0';
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", i18n.tr("tooltips.clear_search").c_str());
        }
    }

    // 4. Flush 4-segment Sentiment Filter Control (equal widths, semantic color dots, zero ASCII hacks).
    const UiMetrics& m = theme.metrics();
    const float seg_w = avail_w * 0.25f;
    const float seg_h = m.control_h_sm;
    struct PillSpec {
        SentimentFilter kind;
        const char* tr_key;
        const char* id;
        ImVec4 dot_col;
        bool show_dot;
    };
    const PillSpec pills[4] = {
        {SentimentFilter::All,      "tagging.filter_all",      "##cl_f_all", pal.text_primary,      false},
        {SentimentFilter::Positive, "tagging.filter_positive", "##cl_f_pos", pal.semantic_positive, true},
        {SentimentFilter::Negative, "tagging.filter_negative", "##cl_f_neg", pal.semantic_negative, true},
        {SentimentFilter::Neutral,  "tagging.filter_neutral",  "##cl_f_neu", pal.text_secondary,    true}
    };

    const ImVec2 seg_origin = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    for (int i = 0; i < 4; ++i) {
        if (i > 0) ImGui::SameLine(0.0f, 0.0f);
        const bool active = (filter_.sentiment == pills[i].kind);
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const float w_this = (i == 3) ? (seg_origin.x + avail_w - pos.x) : std::round(seg_w);
        const ImVec2 sz(w_this, seg_h);

        if (ImGui::InvisibleButton(pills[i].id, sz)) {
            filter_.sentiment = pills[i].kind;
        }
        const bool hovered = ImGui::IsItemHovered();
        const ImVec2 p_max(pos.x + sz.x, pos.y + sz.y);

        const ImVec4 bg = active ? pal.accent : (hovered ? pal.bg_control_hover : pal.bg_control);
        ImDrawFlags round_flags = ImDrawFlags_RoundCornersNone;
        if (i == 0) round_flags = ImDrawFlags_RoundCornersLeft;
        else if (i == 3) round_flags = ImDrawFlags_RoundCornersRight;

        dl->AddRectFilled(pos, p_max, ThemePalette::toU32(bg), m.radius_control, round_flags);
        if (i > 0) {
            dl->AddLine(
                ImVec2(pos.x, pos.y + 1.0f),
                ImVec2(pos.x, p_max.y - 1.0f),
                ThemePalette::toU32(pal.border),
                1.0f
            );
        }

        const ImVec4 fg = active ? pal.accent_text : pal.text_primary;
        const std::string lbl = i18n.tr(pills[i].tr_key);
        ImGui::PushFont(theme.fontCaption());
        const ImVec2 lbl_sz = ImGui::CalcTextSize(lbl.c_str());
        const float dot_space = pills[i].show_dot ? 10.0f : 0.0f;
        const float content_w = dot_space + lbl_sz.x;
        const float start_x = pos.x + std::max(4.0f, (sz.x - content_w) * 0.5f);
        if (pills[i].show_dot) {
            const ImVec4 dc = active ? pal.accent_text : pills[i].dot_col;
            dl->AddCircleFilled(
                ImVec2(start_x + 3.0f, pos.y + sz.y * 0.5f),
                3.0f,
                ThemePalette::toU32(dc)
            );
        }
        const ImVec2 t_min(start_x + dot_space, pos.y + (sz.y - lbl_sz.y) * 0.5f);
        dl->PushClipRect(ImVec2(pos.x + 2.0f, pos.y), ImVec2(p_max.x - 2.0f, p_max.y), true);
        dl->AddText(t_min, ThemePalette::toU32(fg), lbl.c_str());
        dl->PopClipRect();
        ImGui::PopFont();
    }
    // Single unified outer border around the flush 4-segment control
    dl->AddRect(
        seg_origin,
        ImVec2(seg_origin.x + avail_w, seg_origin.y + seg_h),
        ThemePalette::toU32(pal.border),
        m.radius_control,
        0,
        1.0f
    );

    // 5. Select All / Clear + visible & selected counters on one vertically centered row.
    const float sel_row_y = ImGui::GetCursorPosY();
    const float sel_row_h = m.control_h_sm;
    ImGui::BeginDisabled(visible_clips.empty());
    if (Ui::CompactButton((i18n.tr("tagging.select_all") + "##cl_sel_all").c_str(), theme)) {
        std::vector<std::string> ids;
        ids.reserve(visible_clips.size());
        for (const auto& c : visible_clips) {
            ids.push_back(c.id);
        }
        clip_manager.setSelectedClipIds(std::move(ids));
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && visible_clips.empty()) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.no_visible_clips").c_str());
    }
    ImGui::SameLine(0.0f, m.sp_8);
    const size_t selected_sz = clip_manager.selectedClipIds().size();
    ImGui::BeginDisabled(selected_sz == 0);
    if (Ui::CompactButton((i18n.tr("tagging.clear_selection") + "##cl_sel_clr").c_str(), theme)) {
        clip_manager.clearSelection();
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && selected_sz == 0) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.no_selected_clips").c_str());
    }
    ImGui::SameLine(0.0f, m.sp_8);
    ImGui::PushFont(theme.fontCaption());
    const float cnt_y = sel_row_y + (sel_row_h - ImGui::GetTextLineHeight()) * 0.5f;
    ImGui::SetCursorPosY(cnt_y);
    ImGui::TextColored(
        pal.text_secondary,
        "%zu/%zu (%zu %s)",
        visible_clips.size(),
        clip_manager.clips().size(),
        selected_sz,
        i18n.tr("tagging.selected_count").c_str()
    );
    ImGui::PopFont();
    ImGui::SetCursorPosY(sel_row_y + sel_row_h);
}

void ClipListPanel::renderClipRow(
    ClipManager& clip_manager,
    const TaggedClip& clip,
    int visual_index,
    const std::vector<TaggedClip>& display_order,
    bool allow_drag_reorder,
    bool has_video,
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    const ClipListPanelCallbacks& callbacks,
    std::vector<TimecodeMs>& missing_thumbs
) {
    const auto& pal = theme.palette();
    ImGui::PushID(clip.id.c_str());

    const bool is_selected = clip_manager.isClipSelected(clip.id);
    const bool is_focused = (clip_manager.focusedClipId() == clip.id);

    const float row_h = 56.0f;
    const float row_w = ImGui::GetContentRegionAvail().x;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 p_max(pos.x + row_w, pos.y + row_h);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec4 bg = is_focused ? pal.accent_subtle : pal.card;
    dl->AddRectFilled(pos, p_max, ThemePalette::toU32(bg), 5.0f);
    dl->AddRect(
        pos,
        p_max,
        ThemePalette::toU32(is_focused ? pal.accent : pal.hairline),
        5.0f,
        0,
        is_focused ? 1.5f : 1.0f
    );

    // 1. Batch selection checkbox.
    ImGui::SetCursorScreenPos(ImVec2(pos.x + 6.0f, pos.y + 18.0f));
    bool checked = is_selected;
    if (ImGui::Checkbox("##cl_chk", &checked)) {
        clip_manager.toggleSelectClip(clip.id);
    }

    // 2. Async 160x90 thumbnail (rendered at 72x40).
    const ImVec2 thumb_min(pos.x + 30.0f, pos.y + 8.0f);
    const ImVec2 thumb_max(thumb_min.x + 72.0f, thumb_min.y + 40.0f);
    const ImTextureID tex = lookupThumbnail(clip.in_ms);
    if (tex != static_cast<ImTextureID>(0)) {
        dl->AddImageRounded(tex, thumb_min, thumb_max, ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f),
                            ThemePalette::toU32(ImVec4(1.0f, 1.0f, 1.0f, 1.0f)), 3.0f);
    } else {
        dl->AddRectFilled(thumb_min, thumb_max, ThemePalette::toU32(pal.panel), 3.0f);
        dl->AddRect(thumb_min, thumb_max, ThemePalette::toU32(pal.hairline), 3.0f);
        missing_thumbs.push_back(clip.in_ms);
    }

    // 3. Clickable body region (select/focus + seek video to clip.in_ms + drag reorder).
    const float body_x = thumb_max.x + 8.0f;
    const float right_btns_w = 78.0f;
    const float body_w = std::max(40.0f, row_w - (body_x - pos.x) - right_btns_w);

    ImGui::SetCursorScreenPos(ImVec2(body_x, pos.y + 4.0f));
    if (ImGui::InvisibleButton("##cl_body", ImVec2(body_w, row_h - 8.0f))) {
        clip_manager.setFocusedClipId(clip.id);
        if (!clip_manager.isClipSelected(clip.id)) {
            clip_manager.selectClip(clip.id, ImGui::GetIO().KeyCtrl);
        }
        if (callbacks.on_seek_to_ms) {
            callbacks.on_seek_to_ms(clip.in_ms);
        }
    }
    ImGui::SetNextWindowSizeConstraints(ImVec2(std::round(185.0f * theme.dpiScale()), 0.0f), ImVec2(FLT_MAX, FLT_MAX));
    Ui::PushPopupStyle(theme);
    if (ImGui::BeginPopupContextItem("##cl_row_ctx")) {
        ImGui::BeginDisabled(!has_video);
        if (ImGui::MenuItem(i18n.tr("tagging.play_clip").c_str())) {
            playback_clip_id_ = clip.id;
            clip_playback_active_ = true;
            if (callbacks.on_seek_to_ms) callbacks.on_seek_to_ms(clip.in_ms);
            if (callbacks.on_play_video) callbacks.on_play_video();
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !has_video) {
            ImGui::SetTooltip("%s", i18n.tr("tooltips.import_video_first").c_str());
        }
        if (ImGui::MenuItem(i18n.tr("tooltips.send_single_to_timeline").c_str())) {
            if (callbacks.on_send_single_clip_to_editor) {
                callbacks.on_send_single_clip_to_editor(clip);
            }
        }
        ImGui::Separator();
        if (ImGui::MenuItem(i18n.tr("tooltips.mark_positive").c_str())) {
            (void)clip_manager.setClipFlag(clip.id, SentimentFlag::Positive);
            if (callbacks.on_toast) callbacks.on_toast(i18n.tr("toasts.clip_marked_positive"), true);
        }
        if (ImGui::MenuItem(i18n.tr("tooltips.mark_negative").c_str())) {
            (void)clip_manager.setClipFlag(clip.id, SentimentFlag::Negative);
            if (callbacks.on_toast) callbacks.on_toast(i18n.tr("toasts.clip_marked_negative"), true);
        }
        if (ImGui::MenuItem(i18n.tr("tooltips.mark_neutral").c_str())) {
            (void)clip_manager.setClipFlag(clip.id, SentimentFlag::Neutral);
            if (callbacks.on_toast) callbacks.on_toast(i18n.tr("toasts.clip_marked_neutral"), true);
        }
        ImGui::Separator();
        if (ImGui::MenuItem(i18n.tr("tooltips.delete_clip").c_str())) {
            const std::string lbl = clip.label;
            if (clip_manager.deleteClip(clip.id).ok() && callbacks.on_toast) {
                callbacks.on_toast(i18n.tr("toasts.clip_deleted") + ": " + lbl, true);
            }
        }
        ImGui::EndPopup();
    }
    Ui::PopPopupStyle();

    if (allow_drag_reorder) {
        if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_None)) {
            ImGui::SetDragDropPayload(kClipDragPayloadType, &visual_index, sizeof(int));
            ImGui::Text("%s: %s", i18n.tr("tagging.drag_to_reorder").c_str(), clip.label.c_str());
            ImGui::EndDragDropSource();
        }
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kClipDragPayloadType)) {
                const int src_idx = *static_cast<const int*>(payload->Data);
                if (src_idx >= 0 && src_idx < static_cast<int>(display_order.size()) &&
                    src_idx != visual_index) {
                    std::vector<std::string> reordered;
                    reordered.reserve(display_order.size());
                    for (const auto& c : display_order) {
                        reordered.push_back(c.id);
                    }
                    const std::string moved_id = reordered[static_cast<size_t>(src_idx)];
                    reordered.erase(reordered.begin() + src_idx);
                    reordered.insert(reordered.begin() + visual_index, moved_id);

                    std::vector<std::pair<std::string, int>> orders;
                    orders.reserve(reordered.size());
                    for (size_t i = 0; i < reordered.size(); ++i) {
                        orders.emplace_back(reordered[i], static_cast<int>(i));
                    }
                    if (clip_manager.reorderClips(orders).ok() && callbacks.on_toast) {
                        callbacks.on_toast(i18n.tr("toasts.clip_order_updated"), true);
                    }
                    sort_rule_ = ClipSortRule::ManualCustom;
                }
            }
            ImGui::EndDragDropTarget();
        }
    }

    // Category color dot + label.
    const ImVec4 cat_col = ThemeManager::parseHexColor(clip.color_hex, pal.accent);
    dl->AddCircleFilled(ImVec2(body_x + 4.0f, pos.y + 15.0f), 4.0f, ThemePalette::toU32(cat_col));

    const ImVec2 lbl_min(body_x + 13.0f, pos.y + 7.0f);
    const ImVec2 lbl_max(body_x + body_w - 2.0f, pos.y + 26.0f);
    dl->PushClipRect(lbl_min, lbl_max, true);
    dl->AddText(lbl_min, ThemePalette::toU32(pal.ink), clip.label.c_str());
    dl->PopClipRect();

    // Tabular-mono timecode + duration.
    char tc_buf[64] = {};
    std::snprintf(
        tc_buf,
        sizeof(tc_buf),
        "%s | %.1fs",
        CodingBoardPanel::formatClockTimecode(clip.in_ms).c_str(),
        static_cast<double>(clip.durationMs()) / 1000.0
    );
    if (theme.fontMono() != nullptr) {
        ImGui::PushFont(theme.fontMono());
    }
    dl->AddText(ImVec2(body_x + 13.0f, pos.y + 29.0f), ThemePalette::toU32(pal.muted), tc_buf);
    if (theme.fontMono() != nullptr) {
        ImGui::PopFont();
    }

    // 4. Sentiment quick toggle (+ / -) + 1-click Send to Timeline button.
    const float btn_x = p_max.x - 74.0f;
    ImGui::SetCursorScreenPos(ImVec2(btn_x, pos.y + 16.0f));
    const bool is_pos = (clip.sentiment_flag == SentimentFlag::Positive);
    ImGui::PushStyleColor(ImGuiCol_Button, is_pos ? pal.positive : pal.panel);
    ImGui::PushStyleColor(ImGuiCol_Text, is_pos ? pal.accent_text : pal.ink);
    if (ImGui::Button("+##cl_pos", ImVec2(20.0f, 22.0f))) {
        const SentimentFlag next = is_pos ? SentimentFlag::Neutral : SentimentFlag::Positive;
        if (clip_manager.setClipFlag(clip.id, next).ok() && callbacks.on_toast) {
            callbacks.on_toast(
                i18n.tr(next == SentimentFlag::Positive ? "toasts.clip_marked_positive" : "toasts.clip_marked_neutral"),
                true
            );
        }
    }
    ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.mark_positive").c_str());
    }

    ImGui::SameLine(0.0f, 3.0f);
    const bool is_neg = (clip.sentiment_flag == SentimentFlag::Negative);
    ImGui::PushStyleColor(ImGuiCol_Button, is_neg ? pal.negative : pal.panel);
    ImGui::PushStyleColor(ImGuiCol_Text, is_neg ? pal.accent_text : pal.ink);
    if (ImGui::Button("-##cl_neg", ImVec2(20.0f, 22.0f))) {
        const SentimentFlag next = is_neg ? SentimentFlag::Neutral : SentimentFlag::Negative;
        if (clip_manager.setClipFlag(clip.id, next).ok() && callbacks.on_toast) {
            callbacks.on_toast(
                i18n.tr(next == SentimentFlag::Negative ? "toasts.clip_marked_negative" : "toasts.clip_marked_neutral"),
                true
            );
        }
    }
    ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.mark_negative").c_str());
    }

    ImGui::SameLine(0.0f, 3.0f);
    ImGui::PushStyleColor(ImGuiCol_Button, pal.panel);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.accent);
    ImGui::PushStyleColor(ImGuiCol_Text, pal.ink);
    if (ImGui::Button((std::string(icons::kArrowRight) + "##cl_send1").c_str(), ImVec2(22.0f, 22.0f))) {
        if (callbacks.on_send_single_clip_to_editor) {
            callbacks.on_send_single_clip_to_editor(clip);
        }
    }
    ImGui::PopStyleColor(3);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.send_single_to_timeline").c_str());
    }

    // Advance cursor cleanly below the custom row.
    ImGui::SetCursorScreenPos(ImVec2(pos.x, p_max.y + 4.0f));
    ImGui::Dummy(ImVec2(1.0f, 0.0f));
    ImGui::PopID();
}

void ClipListPanel::renderQuickTrimmer(
    ClipManager& clip_manager,
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    bool has_video,
    TimecodeMs playhead_ms,
    TimecodeMs media_duration_ms,
    double video_fps,
    const ClipListPanelCallbacks& callbacks
) {
    const auto& pal = theme.palette();

    ImGui::PushStyleColor(ImGuiCol_Text, pal.muted);
    ImGui::TextUnformatted(i18n.tr("tagging.trimmer_title").c_str());
    ImGui::PopStyleColor();

    const auto focused_opt = clip_manager.findClipById(clip_manager.focusedClipId());
    if (!focused_opt.has_value()) {
        ImGui::PushStyleColor(ImGuiCol_Text, pal.muted);
        ImGui::TextWrapped("%s", i18n.tr("tagging.trimmer_no_selection").c_str());
        ImGui::PopStyleColor();
        return;
    }

    const TaggedClip& clip = *focused_opt;
    const TimecodeMs frame_ms = std::max<TimecodeMs>(
        1,
        static_cast<TimecodeMs>(std::llround(1000.0 / ((video_fps > 1.0) ? video_fps : 30.0)))
    );

    // Sync notes/tags edit buffers when focused clip changes.
    if (meta_edit_clip_id_ != clip.id) {
        meta_edit_clip_id_ = clip.id;
        copyToBuf(clip.notes, notes_buf_, sizeof(notes_buf_));
        copyToBuf(joinTags(clip.custom_tags), tags_buf_, sizeof(tags_buf_));
    }

    // Active clip title + tabular timecode span.
    if (theme.fontMono() != nullptr) {
        ImGui::PushFont(theme.fontMono());
    }
    ImGui::Text(
        "%s - %s (%.1fs)",
        CodingBoardPanel::formatClockTimecode(clip.in_ms).c_str(),
        CodingBoardPanel::formatClockTimecode(clip.out_ms).c_str(),
        static_cast<double>(clip.durationMs()) / 1000.0
    );
    if (theme.fontMono() != nullptr) {
        ImGui::PopFont();
    }

    // Set In / Set Out at playhead + Play Clip / Loop toggle.
    ImGui::BeginDisabled(!has_video);
    if (ImGui::SmallButton((i18n.tr("tagging.set_in") + "##tr_set_in").c_str())) {
        const TimecodeMs target_in = std::clamp<TimecodeMs>(
            playhead_ms,
            0,
            std::max<TimecodeMs>(0, clip.out_ms - ClipManager::kMinClipDurationMs)
        );
        if (clip_manager.trimClip(clip.id, target_in, clip.out_ms).ok() && callbacks.on_toast) {
            callbacks.on_toast(i18n.tr("toasts.clip_in_updated"), true);
        }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !has_video) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.import_video_first").c_str());
    }
    ImGui::SameLine();
    if (ImGui::SmallButton((i18n.tr("tagging.set_out") + "###tr_set_out").c_str())) {
        const TimecodeMs target_out = std::clamp<TimecodeMs>(
            playhead_ms,
            clip.in_ms + ClipManager::kMinClipDurationMs,
            media_duration_ms
        );
        if (clip_manager.trimClip(clip.id, clip.in_ms, target_out).ok() && callbacks.on_toast) {
            callbacks.on_toast(i18n.tr("toasts.clip_out_updated"), true);
        }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !has_video) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.import_video_first").c_str());
    }
    ImGui::SameLine();
    const bool playing_this = clip_playback_active_ && (playback_clip_id_ == clip.id);
    if (ImGui::SmallButton(
            ((playing_this ? i18n.tr("tagging.stop_clip") : i18n.tr("tagging.play_clip")) +
             "##tr_play").c_str())) {
        if (playing_this) {
            clip_playback_active_ = false;
            if (callbacks.on_pause_video) callbacks.on_pause_video();
        } else {
            playback_clip_id_ = clip.id;
            clip_playback_active_ = true;
            if (callbacks.on_seek_to_ms) callbacks.on_seek_to_ms(clip.in_ms);
            if (callbacks.on_play_video) callbacks.on_play_video();
        }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !has_video) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.import_video_first").c_str());
    }
    ImGui::SameLine();
    ImGui::Checkbox((i18n.tr("tagging.loop_clip") + "##tr_loop").c_str(), &loop_clip_);
    ImGui::EndDisabled();

    // Fine nudge controls for In (-1s, -1f, +1f, +1s).
    auto nudgeIn = [&](TimecodeMs delta) {
        const TimecodeMs next_in = std::clamp<TimecodeMs>(
            clip.in_ms + delta,
            0,
            std::max<TimecodeMs>(0, clip.out_ms - ClipManager::kMinClipDurationMs)
        );
        if (next_in != clip.in_ms) {
            if (clip_manager.trimClip(clip.id, next_in, clip.out_ms).ok() && callbacks.on_toast) {
                callbacks.on_toast(i18n.tr("toasts.clip_in_updated"), true);
            }
        }
    };
    auto nudgeOut = [&](TimecodeMs delta) {
        const TimecodeMs next_out = std::clamp<TimecodeMs>(
            clip.out_ms + delta,
            clip.in_ms + ClipManager::kMinClipDurationMs,
            std::max<TimecodeMs>(clip.out_ms, media_duration_ms)
        );
        if (next_out != clip.out_ms) {
            if (clip_manager.trimClip(clip.id, clip.in_ms, next_out).ok() && callbacks.on_toast) {
                callbacks.on_toast(i18n.tr("toasts.clip_out_updated"), true);
            }
        }
    };

    ImGui::TextUnformatted("In:");
    ImGui::SameLine(36.0f);
    if (ImGui::SmallButton("-1s##in_m1s")) nudgeIn(-1000);
    ImGui::SameLine();
    if (ImGui::SmallButton("-1f##in_m1f")) nudgeIn(-frame_ms);
    ImGui::SameLine();
    if (ImGui::SmallButton("+1f##in_p1f")) nudgeIn(frame_ms);
    ImGui::SameLine();
    if (ImGui::SmallButton("+1s##in_p1s")) nudgeIn(1000);

    ImGui::TextUnformatted("Out:");
    ImGui::SameLine(36.0f);
    if (ImGui::SmallButton("-1s##out_m1s")) nudgeOut(-1000);
    ImGui::SameLine();
    if (ImGui::SmallButton("-1f##out_m1f")) nudgeOut(-frame_ms);
    ImGui::SameLine();
    if (ImGui::SmallButton("+1f##out_p1f")) nudgeOut(frame_ms);
    ImGui::SameLine();
    if (ImGui::SmallButton("+1s##out_p1s")) nudgeOut(1000);

    // 1-click focused clip actions: + Kirim ke Timeline & Hapus Klip.
    if (ImGui::SmallButton((i18n.tr("tooltips.send_single_to_timeline") + "##tr_send_one").c_str())) {
        if (callbacks.on_send_single_clip_to_editor) {
            callbacks.on_send_single_clip_to_editor(clip);
        }
    }
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, pal.negative);
    ImGui::PushStyleColor(ImGuiCol_Text, pal.accent_text);
    if (ImGui::SmallButton((i18n.tr("tooltips.delete_clip") + "###tr_del_clip").c_str())) {
        const std::string del_label = clip.label;
        if (clip_manager.deleteClip(clip.id).ok() && callbacks.on_toast) {
            callbacks.on_toast(i18n.tr("toasts.clip_deleted") + ": " + del_label, true);
        }
        ImGui::PopStyleColor(2);
        return;
    }
    ImGui::PopStyleColor(2);

    // Expandable inline Notes & Custom Tags editor.
    meta_expanded_ = ImGui::TreeNodeEx(
        (i18n.tr("tagging.notes_label") + "##tr_notes_tree").c_str(),
        meta_expanded_ ? ImGuiTreeNodeFlags_DefaultOpen : ImGuiTreeNodeFlags_None
    );
    if (meta_expanded_) {
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputText("##tr_notes_input", notes_buf_, sizeof(notes_buf_));
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint(
            "##tr_tags_input",
            i18n.tr("tagging.tags_label").c_str(),
            tags_buf_,
            sizeof(tags_buf_)
        );
        if (ImGui::SmallButton((i18n.tr("tagging.apply_meta") + "##tr_apply_meta").c_str())) {
            ClipMetaPatch patch;
            patch.notes = std::string(notes_buf_);
            patch.custom_tags = splitTags(tags_buf_);
            if (clip_manager.updateClipMeta(clip.id, patch).ok() && callbacks.on_toast) {
                callbacks.on_toast(i18n.tr("toasts.clip_meta_saved"), false);
            }
        }
        ImGui::TreePop();
    }
}

} // namespace replaylark
