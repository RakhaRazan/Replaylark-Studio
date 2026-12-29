#include "ui/TimelinePanel.hpp"
#include "core/PortablePaths.hpp"
#include "timeline/TimeRemapper.hpp"
#include "timeline/TimelineOperations.hpp"
#include "timeline/TitleCardBuilder.hpp"

#include <imgui.h>
#include <windows.h>
#include <commdlg.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace replaylark {

namespace {

ImVec4 withAlpha(const ImVec4& c, float a) noexcept {
    return ImVec4(c.x, c.y, c.z, std::clamp(a, 0.0f, 1.0f));
}

ImVec4 blendColor(const ImVec4& a, const ImVec4& b, float t) noexcept {
    const float k = std::clamp(t, 0.0f, 1.0f);
    return ImVec4(
        a.x + (b.x - a.x) * k,
        a.y + (b.y - a.y) * k,
        a.z + (b.z - a.z) * k,
        a.w + (b.w - a.w) * k
    );
}

std::string rgbFloatToHex(const float rgb[3]) {
    const int r = std::clamp(static_cast<int>(std::lround(rgb[0] * 255.0f)), 0, 255);
    const int g = std::clamp(static_cast<int>(std::lround(rgb[1] * 255.0f)), 0, 255);
    const int b = std::clamp(static_cast<int>(std::lround(rgb[2] * 255.0f)), 0, 255);
    char buf[16] = {};
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X", r, g, b);
    return std::string(buf);
}

ImVec4 stripFillColor(timeline::StripType type, const ThemePalette& pal) noexcept {
    switch (type) {
        case timeline::StripType::Video:
        case timeline::StripType::Board2d:
            return blendColor(pal.card, pal.accent, 0.24f);
        case timeline::StripType::StopFrame:
            return blendColor(pal.card, pal.warning, 0.34f);
        case timeline::StripType::ColorMatte:
            return blendColor(pal.card, pal.accent_subtle, 0.55f);
        case timeline::StripType::Telestration:
            return blendColor(pal.card, pal.positive, 0.26f);
        case timeline::StripType::Text:
        case timeline::StripType::Image:
            return blendColor(pal.card, pal.lark_pink, 0.28f);
        case timeline::StripType::Audio:
            return blendColor(pal.card, pal.positive, 0.18f);
        case timeline::StripType::VoiceOver:
            return blendColor(pal.card, pal.negative, 0.24f);
    }
    return pal.card;
}

const char* trackLabelKey(int track_idx) noexcept {
    switch (track_idx) {
        case timeline::kTrackVideo: return "timeline.track_video";
        case timeline::kTrackStopFrame: return "timeline.track_stop_frame";
        case timeline::kTrackColorMatte: return "timeline.track_matte";
        case timeline::kTrackTelestration: return "timeline.track_telestration";
        case timeline::kTrackOverlay: return "timeline.track_overlay";
        case timeline::kTrackAudio: return "timeline.track_music";
        case timeline::kTrackVoiceOver: return "timeline.track_voice_over";
    }
    return "timeline.track_video";
}

} // namespace

std::string TimelinePanel::formatTimecodeShort(TimecodeMs ms) {
    const int64_t clamped = std::max<int64_t>(0, ms);
    const int64_t mins = (clamped / 60000);
    const int64_t secs = (clamped / 1000) % 60;
    const int64_t tenths = (clamped % 1000) / 100;
    char buf[32] = {};
    std::snprintf(
        buf,
        sizeof(buf),
        "%02lld:%02lld.%lld",
        static_cast<long long>(mins),
        static_cast<long long>(secs),
        static_cast<long long>(tenths)
    );
    return std::string(buf);
}

std::filesystem::path TimelinePanel::showFilePickerDialog(
    const wchar_t* filter,
    const wchar_t* title
) {
    wchar_t file_buf[4096] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = static_cast<DWORD>(std::size(file_buf));
    ofn.lpstrTitle = title;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (::GetOpenFileNameW(&ofn) != FALSE) {
        return std::filesystem::path(file_buf);
    }
    return {};
}

void TimelinePanel::renderActionBar(
    timeline::SequenceModel& sequence,
    CommandStack& command_stack,
    ProjectDatabase* project_db,
    const std::filesystem::path& project_dir,
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    const TimelinePanelCallbacks& callbacks
) {
    const ThemePalette& pal = theme.palette();
    timeline::TimelineOperations ops(sequence, command_stack, project_db);

    const auto selected_or_under_playhead = [&]() -> std::string {
        if (!selected_strip_id_.empty() && sequence.findStripById(selected_strip_id_) != nullptr) {
            return selected_strip_id_;
        }
        for (const auto* s : sequence.stripsAtTime(playhead_ms_)) {
            if (s->type == timeline::StripType::Video) {
                return s->id;
            }
        }
        return {};
    };

    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(7.0f, 3.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f, 4.0f));

    // Split (S)
    const std::string split_lbl = i18n.tr("timeline.split") + "##tl_split";
    if (ImGui::Button(split_lbl.c_str())) {
        const std::string target_id = selected_or_under_playhead();
        if (!target_id.empty()) {
            const auto res = ops.splitStripAt(target_id, playhead_ms_);
            if (res.ok()) {
                selected_strip_id_ = res.value().right_strip_id;
            } else if (callbacks.on_toast) {
                callbacks.on_toast(res.error().message);
            }
        }
    }

    ImGui::SameLine();

    // Add Stop-Frame + quick duration selector
    const TimecodeMs hold_ms = (stop_frame_preset_idx_ == 0) ? 500
        : (stop_frame_preset_idx_ == 1) ? 1000
        : (stop_frame_preset_idx_ == 2) ? 2000
        : static_cast<TimecodeMs>(std::llround(std::clamp(custom_stop_frame_sec_, 0.5f, 10.0f) * 1000.0f));

    const std::string sf_lbl = i18n.tr("timeline.add_stop_frame") + "##tl_add_sf";
    if (ImGui::Button(sf_lbl.c_str())) {
        const std::string target_id = selected_or_under_playhead();
        if (!target_id.empty()) {
            const auto res = ops.addStopFrame(target_id, playhead_ms_, hold_ms);
            if (!res.ok() && callbacks.on_toast) {
                callbacks.on_toast(res.error().message);
            }
        }
    }

    ImGui::SameLine();
    ImGui::SetNextItemWidth(74.0f);
    const char* sf_items[] = { "0.5s", "1.0s", "2.0s", "Custom" };
    ImGui::Combo("##tl_sf_dur", &stop_frame_preset_idx_, sf_items, 4);
    if (stop_frame_preset_idx_ == 3) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(56.0f);
        ImGui::DragFloat("##tl_sf_custom", &custom_stop_frame_sec_, 0.1f, 0.5f, 10.0f, "%.1fs");
    }

    ImGui::SameLine();
    const std::string dup_lbl = i18n.tr("timeline.duplicate_cut") + "##tl_dup";
    if (ImGui::Button(dup_lbl.c_str())) {
        const std::string target_id = selected_or_under_playhead();
        if (!target_id.empty()) {
            const auto res = ops.duplicateStrip(target_id);
            if (res.ok()) {
                selected_strip_id_ = res.value();
            }
        }
    }

    ImGui::SameLine();
    const std::string gap_lbl = i18n.tr("timeline.remove_gaps") + "##tl_gaps";
    if (ImGui::Button(gap_lbl.c_str())) {
        (void)ops.removeGapsBetweenStrips(timeline::kTrackVideo, true);
    }

    ImGui::SameLine();
    const std::string tc_lbl = i18n.tr("timeline.add_title_card") + "##tl_tc";
    if (ImGui::Button(tc_lbl.c_str())) {
        openTitleCardModal();
    }

    ImGui::SameLine();
    const std::string music_lbl = i18n.tr("timeline.add_music") + "##tl_music";
    if (ImGui::Button(music_lbl.c_str())) {
        const auto audio_path = showFilePickerDialog(
            L"Audio Files (*.wav;*.mp3;*.aac;*.m4a;*.flac)\0*.wav;*.mp3;*.aac;*.m4a;*.flac\0All Files\0*.*\0",
            L"Select Background Music"
        );
        if (!audio_path.empty()) {
            std::vector<timeline::TimelineStrip> before = sequence.strips();
            std::vector<timeline::TimelineStrip> after = before;

            timeline::TimelineStrip bg;
            bg.id = sequence.generateUniqueStripId("music");
            bg.sequence_id = sequence.metadata().id;
            bg.type = timeline::StripType::Audio;
            bg.track_index = timeline::kTrackAudio;
            bg.timeline_start_ms = playhead_ms_;
            bg.timeline_duration_ms = std::max<TimecodeMs>(5000, sequence.totalDurationMs() - playhead_ms_);
            bg.audio_clip.relative_path = PortablePaths::wideToUtf8(audio_path.wstring());
            bg.audio_clip.gain = 0.35f;
            after.push_back(std::move(bg));

            (void)timeline::TimelineOperations::commitSequenceMutation(
                sequence,
                command_stack,
                project_db,
                "Add background music",
                std::move(before),
                std::move(after)
            );
        }
    }

    ImGui::SameLine();
    // Voice-Over Recorder button + live pulsing indicator & peak meter
    const bool recording = vo_recorder_.isRecording();
    if (recording) {
        ImGui::PushStyleColor(ImGuiCol_Button, pal.negative);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, withAlpha(pal.negative, 0.85f));
        ImGui::PushStyleColor(ImGuiCol_Text, pal.accent_text);
    }
    const std::string vo_lbl = (recording ? i18n.tr("timeline.stop_vo") : i18n.tr("timeline.record_vo")) + "##tl_vo";
    if (ImGui::Button(vo_lbl.c_str())) {
        if (!recording) {
            const std::filesystem::path target_dir = project_dir.empty()
                ? std::filesystem::temp_directory_path()
                : project_dir;
            const auto vo_path = media::VoiceOverRecorder::buildDefaultOutputPath(target_dir);
            const auto start_res = vo_recorder_.startRecording(vo_path);
            if (start_res.ok()) {
                vo_start_timeline_ms_ = playhead_ms_;
            } else if (callbacks.on_toast) {
                callbacks.on_toast(i18n.tr("timeline.vo_no_mic") + ": " + start_res.error().message);
            }
        } else {
            const TimecodeMs dur_ms = std::max<TimecodeMs>(500, vo_recorder_.recordedDurationMs());
            const auto stop_res = vo_recorder_.stopRecording();
            if (stop_res.ok()) {
                std::vector<timeline::TimelineStrip> before = sequence.strips();
                std::vector<timeline::TimelineStrip> after = before;

                timeline::TimelineStrip vo;
                vo.id = sequence.generateUniqueStripId("vo");
                vo.sequence_id = sequence.metadata().id;
                vo.type = timeline::StripType::VoiceOver;
                vo.track_index = timeline::kTrackVoiceOver;
                vo.timeline_start_ms = vo_start_timeline_ms_;
                vo.timeline_duration_ms = dur_ms;
                vo.audio_clip.relative_path = PortablePaths::wideToUtf8(stop_res.value().wstring());
                vo.audio_clip.gain = 1.0f;
                after.push_back(std::move(vo));

                (void)timeline::TimelineOperations::commitSequenceMutation(
                    sequence,
                    command_stack,
                    project_db,
                    "Add voice-over recording",
                    std::move(before),
                    std::move(after)
                );
                if (callbacks.on_toast) {
                    callbacks.on_toast(i18n.tr("timeline.vo_saved_toast"));
                }
            }
        }
    }
    if (recording) {
        ImGui::PopStyleColor(3);
        ImGui::SameLine();
        const float pulse = 0.5f + 0.5f * std::sin(static_cast<float>(ImGui::GetTime()) * 6.0f);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        dl->AddCircleFilled(
            ImVec2(p.x + 5.0f, p.y + 10.0f),
            4.5f,
            ThemePalette::toU32(withAlpha(pal.negative, 0.45f + 0.55f * pulse))
        );
        ImGui::Dummy(ImVec2(12.0f, 18.0f));
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, pal.positive);
        ImGui::ProgressBar(vo_recorder_.peakLevel(), ImVec2(54.0f, 16.0f), "");
        ImGui::PopStyleColor();
        ImGui::SameLine();
        if (theme.fontMono() != nullptr) ImGui::PushFont(theme.fontMono());
        ImGui::TextUnformatted(formatTimecodeShort(vo_recorder_.recordedDurationMs()).c_str());
        if (theme.fontMono() != nullptr) ImGui::PopFont();
    }

    // Right-aligned zoom slider, tabular-mono playhead readout, and primary accent Render Video button.
    const std::string render_lbl = i18n.tr("timeline.render_video") + "##tl_render_btn";
    const float render_btn_w = ImGui::CalcTextSize(i18n.tr("timeline.render_video").c_str()).x + 22.0f;
    const float right_group_w = 88.0f + 74.0f + render_btn_w + 24.0f;
    const float avail_x = ImGui::GetContentRegionAvail().x;
    if (avail_x > right_group_w) {
        ImGui::SameLine(ImGui::GetCursorPosX() + (avail_x - right_group_w));
    } else {
        ImGui::SameLine();
    }

    ImGui::SetNextItemWidth(76.0f);
    ImGui::SliderFloat("##tl_zoom", &pixels_per_sec_, 12.0f, 220.0f, "%.0fpx/s");

    ImGui::SameLine();
    if (theme.fontMono() != nullptr) ImGui::PushFont(theme.fontMono());
    ImGui::TextColored(pal.ink, "%s", formatTimecodeShort(playhead_ms_).c_str());
    if (theme.fontMono() != nullptr) ImGui::PopFont();

    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, pal.accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.accent_hover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.accent_active);
    ImGui::PushStyleColor(ImGuiCol_Text, pal.accent_text);
    if (ImGui::Button(render_lbl.c_str())) {
        if (callbacks.on_open_render_dialog) {
            callbacks.on_open_render_dialog();
        }
    }
    ImGui::PopStyleColor(4);

    ImGui::PopStyleVar(2);
}

void TimelinePanel::renderTitleCardModal(
    timeline::SequenceModel& sequence,
    CommandStack& command_stack,
    ProjectDatabase* project_db,
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    const TimelinePanelCallbacks& callbacks
) {
    const std::string popup_id = i18n.tr("timeline.title_card_modal") + "##tl_tc_modal";
    if (tc_popup_req_) {
        ImGui::OpenPopup(popup_id.c_str());
        tc_popup_req_ = false;
    }
    if (!tc_modal_open_) {
        return;
    }

    const ThemePalette& pal = theme.palette();
    ImGui::SetNextWindowSize(ImVec2(460.0f, 360.0f), ImGuiCond_Appearing);
    bool open_flag = tc_modal_open_;
    if (ImGui::BeginPopupModal(popup_id.c_str(), &open_flag, ImGuiWindowFlags_NoResize)) {
        ImGui::InputText(
            (i18n.tr("timeline.tc_title") + "##tc_title").c_str(),
            tc_title_buf_,
            sizeof(tc_title_buf_)
        );
        ImGui::InputText(
            (i18n.tr("timeline.tc_subtitle") + "##tc_sub").c_str(),
            tc_subtitle_buf_,
            sizeof(tc_subtitle_buf_)
        );
        ImGui::SliderFloat(
            (i18n.tr("timeline.tc_duration") + "##tc_dur").c_str(),
            &tc_duration_sec_,
            1.0f,
            8.0f,
            "%.1f s"
        );

        const std::string bg_indigo = i18n.tr("timeline.tc_bg_indigo");
        const std::string bg_dark = i18n.tr("timeline.tc_bg_dark");
        const std::string bg_light = i18n.tr("timeline.tc_bg_light");
        const std::string bg_custom = i18n.tr("timeline.tc_bg_custom");
        const char* bg_items[] = { bg_indigo.c_str(), bg_dark.c_str(), bg_light.c_str(), bg_custom.c_str() };
        ImGui::Combo(
            (i18n.tr("timeline.tc_bg_preset") + "##tc_bg").c_str(),
            &tc_bg_preset_idx_,
            bg_items,
            4
        );
        if (tc_bg_preset_idx_ == 3) {
            ImGui::ColorEdit3("##tc_custom_col", tc_custom_rgb_);
        }

        ImGui::Checkbox(
            (i18n.tr("timeline.tc_bold_shadow") + "##tc_shadow").c_str(),
            &tc_drop_shadow_
        );

        ImGui::Separator();
        ImGui::TextUnformatted(i18n.tr("timeline.tc_club_logo").c_str());
        if (ImGui::Button((i18n.tr("export.browse") + "##tc_logo_browse").c_str())) {
            const auto picked = showFilePickerDialog(
                L"Images (*.png;*.jpg;*.jpeg)\0*.png;*.jpg;*.jpeg\0All Files\0*.*\0",
                L"Select Club Logo"
            );
            if (!picked.empty()) {
                tc_logo_path_ = picked;
                tc_error_msg_.clear();
            }
        }
        ImGui::SameLine();
        if (tc_logo_path_.empty()) {
            ImGui::TextColored(pal.muted, "-");
        } else {
            ImGui::TextUnformatted(PortablePaths::wideToUtf8(tc_logo_path_.filename().wstring()).c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("X##tc_logo_clear")) {
                tc_logo_path_.clear();
            }
        }

        if (!tc_error_msg_.empty()) {
            ImGui::TextColored(pal.negative, "%s", tc_error_msg_.c_str());
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        ImGui::PushStyleColor(ImGuiCol_Button, pal.accent);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.accent_hover);
        ImGui::PushStyleColor(ImGuiCol_Text, pal.accent_text);
        if (ImGui::Button((i18n.tr("timeline.tc_insert") + "##tc_commit").c_str())) {
            timeline::TitleCardSpec spec;
            spec.duration_ms = static_cast<TimecodeMs>(std::llround(tc_duration_sec_ * 1000.0f));
            spec.title_text = tc_title_buf_;
            spec.subtitle_text = tc_subtitle_buf_;
            spec.drop_shadow = tc_drop_shadow_;
            spec.logo_path = tc_logo_path_;

            if (tc_bg_preset_idx_ == 0) {
                spec.background_color_hex = timeline::kMatteReplaylarkIndigo;
                spec.title_color_hex = "#FFFFFF";
            } else if (tc_bg_preset_idx_ == 1) {
                spec.background_color_hex = timeline::kMatteClubDark;
                spec.title_color_hex = "#FFFFFF";
            } else if (tc_bg_preset_idx_ == 2) {
                spec.background_color_hex = timeline::kMatteCrispWhite;
                spec.title_color_hex = "#141518";
                spec.subtitle_color_hex = "#331D8A";
            } else {
                spec.background_color_hex = rgbFloatToHex(tc_custom_rgb_);
            }

            const auto res = timeline::TitleCardBuilder::insertIntroTitleCard(
                sequence,
                command_stack,
                spec,
                project_db
            );
            if (res.ok()) {
                playhead_ms_ = 0;
                if (callbacks.on_playhead_changed) {
                    callbacks.on_playhead_changed(0);
                }
                tc_error_msg_.clear();
                tc_modal_open_ = false;
                ImGui::CloseCurrentPopup();
            } else {
                tc_error_msg_ = res.error().message;
            }
        }
        ImGui::PopStyleColor(3);

        ImGui::SameLine();
        if (ImGui::Button((i18n.tr("common.cancel") + "##tc_cancel").c_str())) {
            tc_modal_open_ = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    tc_modal_open_ = open_flag;
}

void TimelinePanel::render(
    timeline::SequenceModel& sequence,
    CommandStack& command_stack,
    ProjectDatabase* project_db,
    const std::filesystem::path& project_dir,
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    const TimelinePanelCallbacks& callbacks,
    bool handle_shortcuts
) {
    const ThemePalette& pal = theme.palette();
    timeline::TimelineOperations ops(sequence, command_stack, project_db);

    // Keyboard shortcuts when not typing in an input field.
    if (handle_shortcuts && !ImGui::GetIO().WantTextInput) {
        if (ImGui::IsKeyPressed(ImGuiKey_S, false) && !ImGui::GetIO().KeyCtrl) {
            std::string target_id = selected_strip_id_;
            if (target_id.empty()) {
                for (const auto* s : sequence.stripsAtTime(playhead_ms_)) {
                    if (s->type == timeline::StripType::Video) {
                        target_id = s->id;
                        break;
                    }
                }
            }
            if (!target_id.empty()) {
                const auto res = ops.splitStripAt(target_id, playhead_ms_);
                if (res.ok()) {
                    selected_strip_id_ = res.value().right_strip_id;
                }
            }
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Backspace, false)) {
            (void)ops.removeGapsBetweenStrips(timeline::kTrackVideo, true);
        }
    }

    renderActionBar(sequence, command_stack, project_db, project_dir, theme, i18n, callbacks);
    ImGui::Separator();

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    if (avail.x < 40.0f || avail.y < 32.0f) {
        renderTitleCardModal(sequence, command_stack, project_db, theme, i18n, callbacks);
        return;
    }

    constexpr float kHeaderW = 104.0f;
    constexpr float kRulerH = 22.0f;
    const float lane_h = std::max(18.0f, (avail.y - kRulerH - 4.0f) / static_cast<float>(timeline::kTrackCount));
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float track_area_x = origin.x + kHeaderW;
    const float track_area_w = std::max(60.0f, avail.x - kHeaderW);

    // Interactive invisible canvas covering ruler + tracks.
    ImGui::InvisibleButton("##tl_canvas_interact", avail, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 mouse = ImGui::GetIO().MousePos;

    // Ctrl+Wheel horizontal zoom, plain Wheel horizontal scroll.
    if (hovered && ImGui::GetIO().MouseWheel != 0.0f) {
        if (ImGui::GetIO().KeyCtrl) {
            const float factor = ImGui::GetIO().MouseWheel > 0.0f ? 1.15f : 0.87f;
            pixels_per_sec_ = std::clamp(pixels_per_sec_ * factor, 12.0f, 220.0f);
        } else {
            scroll_x_px_ = std::max(0.0f, scroll_x_px_ - ImGui::GetIO().MouseWheel * 40.0f);
        }
    }

    auto msToX = [&](TimecodeMs ms) -> float {
        return track_area_x + (static_cast<float>(ms) / 1000.0f) * pixels_per_sec_ - scroll_x_px_;
    };
    auto xToMs = [&](float x) -> TimecodeMs {
        const float sec = std::max(0.0f, (x - track_area_x + scroll_x_px_) / pixels_per_sec_);
        return static_cast<TimecodeMs>(std::llround(sec * 1000.0f));
    };

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(origin, ImVec2(origin.x + avail.x, origin.y + avail.y), true);

    // Ruler background & tick marks.
    dl->AddRectFilled(origin, ImVec2(origin.x + avail.x, origin.y + kRulerH), ThemePalette::toU32(pal.panel));
    dl->AddLine(
        ImVec2(origin.x, origin.y + kRulerH),
        ImVec2(origin.x + avail.x, origin.y + kRulerH),
        ThemePalette::toU32(pal.hairline)
    );

    const TimecodeMs visible_start_ms = xToMs(track_area_x);
    const TimecodeMs visible_end_ms = xToMs(track_area_x + track_area_w);
    const TimecodeMs step_ms = (pixels_per_sec_ >= 80.0f) ? 1000
        : (pixels_per_sec_ >= 32.0f) ? 2000 : 5000;
    const TimecodeMs first_tick = (visible_start_ms / step_ms) * step_ms;

    for (TimecodeMs t = first_tick; t <= visible_end_ms + step_ms; t += step_ms) {
        const float tx = msToX(t);
        if (tx < track_area_x || tx > origin.x + avail.x) {
            continue;
        }
        dl->AddLine(
            ImVec2(tx, origin.y + kRulerH - 7.0f),
            ImVec2(tx, origin.y + kRulerH),
            ThemePalette::toU32(pal.muted)
        );
        const std::string lbl = formatTimecodeShort(t);
        dl->AddText(ImVec2(tx + 3.0f, origin.y + 3.0f), ThemePalette::toU32(pal.muted), lbl.c_str());
    }

    // Track lane backgrounds & headers.
    for (int track = 0; track < timeline::kTrackCount; ++track) {
        const float y0 = origin.y + kRulerH + static_cast<float>(track) * lane_h;
        const float y1 = y0 + lane_h;
        const ImVec4 row_bg = (track % 2 == 0) ? pal.canvas : pal.panel;
        dl->AddRectFilled(ImVec2(track_area_x, y0), ImVec2(origin.x + avail.x, y1), ThemePalette::toU32(row_bg));
        dl->AddRectFilled(ImVec2(origin.x, y0), ImVec2(track_area_x, y1), ThemePalette::toU32(pal.panel));
        dl->AddLine(ImVec2(origin.x, y1), ImVec2(origin.x + avail.x, y1), ThemePalette::toU32(pal.hairline));

        const std::string tr_name = i18n.tr(trackLabelKey(track));
        dl->AddText(
            ImVec2(origin.x + 8.0f, y0 + std::max(2.0f, (lane_h - 14.0f) * 0.5f)),
            ThemePalette::toU32(pal.muted),
            tr_name.c_str()
        );
    }
    dl->AddLine(
        ImVec2(track_area_x, origin.y),
        ImVec2(track_area_x, origin.y + avail.y),
        ThemePalette::toU32(pal.hairline)
    );

    // Empty hint if sequence has no strips yet.
    if (sequence.strips().empty()) {
        const std::string hint = i18n.tr("timeline.empty_hint");
        dl->AddText(
            ImVec2(track_area_x + 14.0f, origin.y + kRulerH + 10.0f),
            ThemePalette::toU32(pal.muted),
            hint.c_str()
        );
    }

    // Draw strips and hit-test for mouse interactions.
    std::string hovered_strip_id;
    bool hovered_left_edge = false;
    bool hovered_right_edge = false;

    for (const auto& strip : sequence.strips()) {
        if (strip.track_index < 0 || strip.track_index >= timeline::kTrackCount) {
            continue;
        }
        const float x0 = msToX(strip.timeline_start_ms);
        const float x1 = std::max(x0 + 6.0f, msToX(strip.timelineEndMs()));
        if (x1 < track_area_x || x0 > origin.x + avail.x) {
            continue;
        }

        const float y0 = origin.y + kRulerH + static_cast<float>(strip.track_index) * lane_h + 2.0f;
        const float y1 = y0 + lane_h - 4.0f;
        const float cx0 = std::max(x0, track_area_x);
        const float cx1 = std::min(x1, origin.x + avail.x);

        const bool is_selected = (strip.id == selected_strip_id_);
        const ImVec4 fill = stripFillColor(strip.type, pal);
        const ImVec4 border = is_selected ? pal.accent : pal.hairline;

        dl->AddRectFilled(ImVec2(cx0, y0), ImVec2(cx1, y1), ThemePalette::toU32(fill), 3.0f);

        // Visual diagonal pause stripes on Stop-Frame segments.
        if (strip.type == timeline::StripType::StopFrame) {
            const ImU32 stripe_col = ThemePalette::toU32(withAlpha(pal.lark_pink, 0.55f));
            for (float sx = cx0; sx < cx1; sx += 10.0f) {
                dl->AddLine(
                    ImVec2(sx, y1),
                    ImVec2(std::min(cx1, sx + 6.0f), y0),
                    stripe_col,
                    1.5f
                );
            }
        }

        dl->AddRect(
            ImVec2(cx0, y0),
            ImVec2(cx1, y1),
            ThemePalette::toU32(border),
            3.0f,
            0,
            is_selected ? 2.0f : 1.0f
        );

        // Strip caption clipped inside strip rect.
        std::string caption = strip.id;
        if (strip.type == timeline::StripType::Text && !strip.text_overlay.text.empty()) {
            caption = strip.text_overlay.text;
        } else if (strip.type == timeline::StripType::StopFrame) {
            caption = "HOLD " + formatTimecodeShort(strip.timeline_duration_ms);
        }
        if (cx1 - cx0 > 24.0f) {
            dl->PushClipRect(ImVec2(cx0 + 3.0f, y0), ImVec2(cx1 - 3.0f, y1), true);
            dl->AddText(
                ImVec2(cx0 + 5.0f, y0 + std::max(1.0f, (y1 - y0 - 14.0f) * 0.5f)),
                ThemePalette::toU32(pal.ink),
                caption.c_str()
            );
            dl->PopClipRect();
        }

        if (hovered && mouse.x >= cx0 && mouse.x <= cx1 && mouse.y >= y0 && mouse.y <= y1) {
            hovered_strip_id = strip.id;
            hovered_left_edge = (mouse.x - x0) <= 6.0f && strip.type != timeline::StripType::StopFrame;
            hovered_right_edge = (x1 - mouse.x) <= 6.0f && strip.type != timeline::StripType::StopFrame;
        }
    }

    // Mouse down: initiate ruler scrub, strip trim, or strip drag-move.
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (mouse.y <= origin.y + kRulerH && mouse.x >= track_area_x) {
            drag_mode_ = DragMode::ScrubPlayhead;
            playhead_ms_ = xToMs(mouse.x);
            if (callbacks.on_playhead_changed) {
                callbacks.on_playhead_changed(playhead_ms_);
            }
        } else if (!hovered_strip_id.empty()) {
            selected_strip_id_ = hovered_strip_id;
            if (callbacks.on_strip_selected) {
                callbacks.on_strip_selected(selected_strip_id_);
            }
            if (const auto* s = sequence.findStripById(hovered_strip_id)) {
                drag_strip_id_ = hovered_strip_id;
                drag_origin_start_ms_ = s->timeline_start_ms;
                drag_mouse_origin_x_ = mouse.x;
                if (hovered_left_edge) {
                    drag_mode_ = DragMode::TrimLeft;
                } else if (hovered_right_edge) {
                    drag_mode_ = DragMode::TrimRight;
                } else if (s->type != timeline::StripType::StopFrame) {
                    drag_mode_ = DragMode::MoveStrip;
                }
            }
        } else if (mouse.x >= track_area_x) {
            drag_mode_ = DragMode::ScrubPlayhead;
            playhead_ms_ = xToMs(mouse.x);
            if (callbacks.on_playhead_changed) {
                callbacks.on_playhead_changed(playhead_ms_);
            }
        }
    }

    // Right-click context menu on strip or track.
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && mouse.x >= track_area_x) {
        context_strip_id_ = hovered_strip_id;
        if (!context_strip_id_.empty()) {
            selected_strip_id_ = context_strip_id_;
        }
        const int clicked_track = static_cast<int>((mouse.y - (origin.y + kRulerH)) / lane_h);
        context_track_index_ = std::clamp(clicked_track, 0, timeline::kTrackCount - 1);
        ImGui::OpenPopup("##tl_ctx_menu");
    }

    // Active drag handling.
    if (drag_mode_ != DragMode::None) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            if (drag_mode_ == DragMode::ScrubPlayhead) {
                const TimecodeMs new_ms = xToMs(mouse.x);
                if (new_ms != playhead_ms_) {
                    playhead_ms_ = new_ms;
                    if (callbacks.on_playhead_changed) {
                        callbacks.on_playhead_changed(playhead_ms_);
                    }
                }
            }
        } else {
            // Commit strip move or trim on mouse release via CommandStack.
            if (!drag_strip_id_.empty()) {
                if (const auto* s = sequence.findStripById(drag_strip_id_)) {
                    if (drag_mode_ == DragMode::MoveStrip) {
                        const float dx_px = mouse.x - drag_mouse_origin_x_;
                        const TimecodeMs delta_ms = static_cast<TimecodeMs>(
                            std::llround((dx_px / pixels_per_sec_) * 1000.0f)
                        );
                        if (std::llabs(delta_ms) >= 10) {
                            (void)ops.moveStrip(
                                drag_strip_id_,
                                s->track_index,
                                std::max<TimecodeMs>(0, drag_origin_start_ms_ + delta_ms)
                            );
                        }
                    } else if (drag_mode_ == DragMode::TrimLeft) {
                        (void)ops.trimStripEdge(drag_strip_id_, true, xToMs(mouse.x));
                    } else if (drag_mode_ == DragMode::TrimRight) {
                        (void)ops.trimStripEdge(drag_strip_id_, false, xToMs(mouse.x));
                    }
                }
            }
            drag_mode_ = DragMode::None;
            drag_strip_id_.clear();
        }
    }

    // Draw accent-colored vertical playhead line across all tracks.
    const float ph_x = msToX(playhead_ms_);
    if (ph_x >= track_area_x && ph_x <= origin.x + avail.x) {
        dl->AddTriangleFilled(
            ImVec2(ph_x - 5.0f, origin.y + 2.0f),
            ImVec2(ph_x + 5.0f, origin.y + 2.0f),
            ImVec2(ph_x, origin.y + 12.0f),
            ThemePalette::toU32(pal.accent)
        );
        dl->AddLine(
            ImVec2(ph_x, origin.y + 10.0f),
            ImVec2(ph_x, origin.y + avail.y),
            ThemePalette::toU32(pal.accent),
            2.0f
        );
    }

    dl->PopClipRect();

    // Context menu popup.
    if (ImGui::BeginPopup("##tl_ctx_menu")) {
        const bool has_strip = !context_strip_id_.empty() &&
            sequence.findStripById(context_strip_id_) != nullptr;

        if (ImGui::MenuItem(i18n.tr("timeline.split_here").c_str(), nullptr, false, has_strip)) {
            const auto res = ops.splitStripAt(context_strip_id_, playhead_ms_);
            if (!res.ok() && callbacks.on_toast) {
                callbacks.on_toast(res.error().message);
            }
        }
        if (ImGui::MenuItem(i18n.tr("timeline.add_stop_frame").c_str(), nullptr, false, has_strip)) {
            const auto res = ops.addStopFrame(context_strip_id_, playhead_ms_, 500);
            if (!res.ok() && callbacks.on_toast) {
                callbacks.on_toast(res.error().message);
            }
        }
        if (ImGui::MenuItem(i18n.tr("timeline.duplicate_cut").c_str(), nullptr, false, has_strip)) {
            (void)ops.duplicateStrip(context_strip_id_);
        }
        if (ImGui::MenuItem(i18n.tr("timeline.export_single_clip").c_str(), nullptr, false, has_strip)) {
            if (callbacks.on_export_single_clip) {
                callbacks.on_export_single_clip(context_strip_id_);
            }
        }
        ImGui::Separator();
        if (ImGui::MenuItem(i18n.tr("timeline.delete_strip").c_str(), nullptr, false, has_strip)) {
            const auto* s = sequence.findStripById(context_strip_id_);
            if (s != nullptr && s->type == timeline::StripType::StopFrame) {
                (void)ops.removeStopFrame(context_strip_id_);
            } else {
                std::vector<timeline::TimelineStrip> before = sequence.strips();
                std::vector<timeline::TimelineStrip> after = before;
                after.erase(
                    std::remove_if(
                        after.begin(),
                        after.end(),
                        [&](const timeline::TimelineStrip& item) {
                            return item.id == context_strip_id_ || item.parent_strip_id == context_strip_id_;
                        }
                    ),
                    after.end()
                );
                (void)timeline::TimelineOperations::commitSequenceMutation(
                    sequence,
                    command_stack,
                    project_db,
                    "Delete strip",
                    std::move(before),
                    std::move(after)
                );
            }
            if (selected_strip_id_ == context_strip_id_) {
                selected_strip_id_.clear();
            }
        }
        if (ImGui::MenuItem(i18n.tr("timeline.remove_gaps").c_str())) {
            (void)ops.removeGapsBetweenStrips(context_track_index_, true);
        }
        ImGui::EndPopup();
    }

    renderTitleCardModal(sequence, command_stack, project_db, theme, i18n, callbacks);
}

} // namespace replaylark
