#include "ui/TimelinePanel.hpp"
#include "ui/IconsLucide.hpp"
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
            return blendColor(pal.card, pal.accent, 0.28f);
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
    const UiMetrics& m = theme.metrics();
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

    const auto delete_strip_by_id = [&](const std::string& strip_id) {
        if (strip_id.empty()) {
            return;
        }
        const auto* s = sequence.findStripById(strip_id);
        if (s == nullptr) {
            return;
        }
        if (s->type == timeline::StripType::StopFrame) {
            (void)ops.removeStopFrame(strip_id);
        } else {
            std::vector<timeline::TimelineStrip> before = sequence.strips();
            std::vector<timeline::TimelineStrip> after = before;
            after.erase(
                std::remove_if(
                    after.begin(),
                    after.end(),
                    [&](const timeline::TimelineStrip& item) {
                        return item.id == strip_id || item.parent_strip_id == strip_id;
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
        if (selected_strip_id_ == strip_id) {
            selected_strip_id_.clear();
        }
        if (callbacks.on_toast) {
            callbacks.on_toast("Klip dihapus dari timeline");
        }
    };

    const std::string active_target_id = selected_or_under_playhead();
    const bool has_target = !active_target_id.empty();
    const bool has_any_strips = !sequence.strips().empty();

    const float row_y = ImGui::GetCursorPosY();
    const float bar_h = m.control_h;
    const float btn_h = m.control_h_sm;
    const float btn_y = row_y + (bar_h - btn_h) * 0.5f;

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(m.sp_4, m.sp_4));

    // Undo / Redo quick buttons
    ImGui::SetCursorPosY(btn_y);
    ImGui::BeginDisabled(!command_stack.canUndo());
    if (Ui::CompactButton((i18n.tr("menus.edit_undo") + "##tl_undo").c_str(), theme)) {
        const std::string lbl = command_stack.undoLabel();
        if (command_stack.undo() && callbacks.on_toast) {
            callbacks.on_toast("Undo: " + lbl);
        }
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(
            "%s",
            command_stack.canUndo()
                ? (i18n.tr("menus.edit_undo") + " (Ctrl+Z)").c_str()
                : i18n.tr("tooltips.nothing_to_undo").c_str()
        );
    }

    ImGui::SameLine(0.0f, m.sp_4);
    ImGui::SetCursorPosY(btn_y);
    ImGui::BeginDisabled(!command_stack.canRedo());
    if (Ui::CompactButton((i18n.tr("menus.edit_redo") + "##tl_redo").c_str(), theme)) {
        const std::string lbl = command_stack.redoLabel();
        if (command_stack.redo() && callbacks.on_toast) {
            callbacks.on_toast("Redo: " + lbl);
        }
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(
            "%s",
            command_stack.canRedo()
                ? (i18n.tr("menus.edit_redo") + " (Ctrl+Y)").c_str()
                : i18n.tr("tooltips.nothing_to_redo").c_str()
        );
    }

    ImGui::SameLine(0.0f, m.sp_4);
    ImGui::SetCursorPosY(btn_y);

    // Split (S)
    ImGui::BeginDisabled(!has_target);
    const std::string split_lbl = std::string(icons::kScissors) + "  " + i18n.tr("timeline.split") + "##tl_split";
    if (Ui::CompactButton(split_lbl.c_str(), theme)) {
        const auto res = ops.splitStripAt(active_target_id, playhead_ms_);
        if (res.ok()) {
            selected_strip_id_ = res.value().right_strip_id;
            if (callbacks.on_toast) {
                callbacks.on_toast("Klip dipotong pada playhead");
            }
        } else if (callbacks.on_toast) {
            callbacks.on_toast(res.error().message);
        }
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !has_target) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.select_timeline_clip").c_str());
    }

    ImGui::SameLine(0.0f, m.sp_4);
    ImGui::SetCursorPosY(btn_y);

    // Add Stop-Frame + quick duration selector
    const TimecodeMs hold_ms = (stop_frame_preset_idx_ == 0) ? 500
        : (stop_frame_preset_idx_ == 1) ? 1000
        : (stop_frame_preset_idx_ == 2) ? 2000
        : static_cast<TimecodeMs>(std::llround(std::clamp(custom_stop_frame_sec_, 0.5f, 10.0f) * 1000.0f));

    ImGui::BeginDisabled(!has_target);
    const std::string sf_lbl = std::string(icons::kCirclePause) + "  " + i18n.tr("timeline.add_stop_frame") + "##tl_add_sf";
    if (Ui::CompactButton(sf_lbl.c_str(), theme)) {
        const auto res = ops.addStopFrame(active_target_id, playhead_ms_, hold_ms);
        if (res.ok()) {
            if (callbacks.on_toast) {
                callbacks.on_toast("Stop-frame ditambahkan (" + formatTimecodeShort(hold_ms) + ")");
            }
        } else if (callbacks.on_toast) {
            callbacks.on_toast(res.error().message);
        }
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !has_target) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.select_timeline_clip").c_str());
    }

    ImGui::SameLine(0.0f, m.sp_4);
    ImGui::SetCursorPosY(row_y + (bar_h - ImGui::GetFrameHeight()) * 0.5f);
    ImGui::SetNextItemWidth(62.0f);
    const std::string sf_custom_lbl = i18n.tr("timeline.tc_bg_custom");
    const char* sf_items[] = { "0.5s", "1.0s", "2.0s", sf_custom_lbl.c_str() };
    ImGui::Combo("##tl_sf_dur", &stop_frame_preset_idx_, sf_items, 4);
    if (stop_frame_preset_idx_ == 3) {
        ImGui::SameLine(0.0f, m.sp_4);
        ImGui::SetCursorPosY(row_y + (bar_h - ImGui::GetFrameHeight()) * 0.5f);
        ImGui::SetNextItemWidth(52.0f);
        ImGui::DragFloat("##tl_sf_custom", &custom_stop_frame_sec_, 0.1f, 0.5f, 10.0f, "%.1fs");
    }

    ImGui::SameLine(0.0f, m.sp_4);
    ImGui::SetCursorPosY(btn_y);
    ImGui::BeginDisabled(!has_target);
    const std::string dup_lbl = std::string(icons::kCopy) + "  " + i18n.tr("timeline.duplicate_cut") + "##tl_dup";
    if (Ui::CompactButton(dup_lbl.c_str(), theme)) {
        const auto res = ops.duplicateStrip(active_target_id);
        if (res.ok()) {
            selected_strip_id_ = res.value();
            if (callbacks.on_toast) {
                callbacks.on_toast("Klip diduplikasi di timeline");
            }
        } else if (callbacks.on_toast) {
            callbacks.on_toast(res.error().message);
        }
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !has_target) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.select_timeline_clip").c_str());
    }

    ImGui::SameLine(0.0f, m.sp_4);
    ImGui::SetCursorPosY(btn_y);
    ImGui::BeginDisabled(!has_target);
    if (Ui::IconButton((std::string(icons::kTrash2) + "##tl_del_sel").c_str(), theme, btn_h)) {
        delete_strip_by_id(active_target_id);
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(
            "%s",
            has_target
                ? i18n.tr("tooltips.delete_selected_strip").c_str()
                : i18n.tr("tooltips.select_timeline_clip").c_str()
        );
    }

    ImGui::SameLine(0.0f, m.sp_4);
    ImGui::SetCursorPosY(btn_y);
    ImGui::BeginDisabled(!has_any_strips);
    const std::string gap_lbl = std::string(icons::kMinimize2) + "  " + i18n.tr("timeline.remove_gaps") + "##tl_gaps";
    if (Ui::CompactButton(gap_lbl.c_str(), theme)) {
        const auto gres = ops.removeGapsBetweenStrips(timeline::kTrackVideo, true);
        if (callbacks.on_toast) {
            callbacks.on_toast(gres.ok() ? "Celah antar klip dirapikan" : gres.error().message);
        }
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !has_any_strips) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.timeline_empty").c_str());
    }

    ImGui::SameLine(0.0f, m.sp_4);
    ImGui::SetCursorPosY(btn_y);
    const std::string tc_lbl = std::string(icons::kType) + "  " + i18n.tr("timeline.add_title_card") + "##tl_tc";
    if (Ui::CompactButton(tc_lbl.c_str(), theme)) {
        openTitleCardModal();
    }

    ImGui::SameLine(0.0f, m.sp_4);
    ImGui::SetCursorPosY(btn_y);
    const std::string music_lbl = std::string(icons::kMusic) + "  " + i18n.tr("timeline.add_music") + "##tl_music";
    if (Ui::CompactButton(music_lbl.c_str(), theme)) {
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
            if (callbacks.on_toast) {
                callbacks.on_toast("Musik latar ditambahkan ke timeline");
            }
        }
    }

    ImGui::SameLine(0.0f, m.sp_4);
    ImGui::SetCursorPosY(btn_y);
    // Voice-Over Recorder button + live pulsing indicator & peak meter
    const bool recording = vo_recorder_.isRecording();
    if (recording) {
        ImGui::PushStyleColor(ImGuiCol_Button, pal.semantic_negative);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, withAlpha(pal.semantic_negative, 0.85f));
        ImGui::PushStyleColor(ImGuiCol_Text, pal.accent_text);
    }
    const std::string vo_lbl =
        std::string(icons::kMic) + "  " +
        (recording ? i18n.tr("timeline.stop_vo") : i18n.tr("timeline.record_vo")) + "##tl_vo";
    if (Ui::CompactButton(vo_lbl.c_str(), theme)) {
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
        ImGui::SameLine(0.0f, m.sp_4);
        const float pulse = 0.5f + 0.5f * std::sin(static_cast<float>(ImGui::GetTime()) * 6.0f);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        dl->AddCircleFilled(
            ImVec2(p.x + 5.0f, p.y + btn_h * 0.5f),
            4.5f,
            ThemePalette::toU32(withAlpha(pal.semantic_negative, 0.45f + 0.55f * pulse))
        );
        ImGui::Dummy(ImVec2(12.0f, btn_h));
        ImGui::SameLine(0.0f, m.sp_4);
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, pal.semantic_positive);
        ImGui::ProgressBar(vo_recorder_.peakLevel(), ImVec2(54.0f, 16.0f), "");
        ImGui::PopStyleColor();
        ImGui::SameLine(0.0f, m.sp_4);
        ImGui::TextUnformatted(formatTimecodeShort(vo_recorder_.recordedDurationMs()).c_str());
    }

    // Right-aligned zoom controls (- / slider / + / Fit) + tabular timecode + 32 px solid accent Render Video CTA
    const std::string render_txt = std::string(icons::kVideo) + "  " + i18n.tr("timeline.render_video");
    const float render_btn_w = ImGui::CalcTextSize(render_txt.c_str()).x + m.sp_24;
    const std::string tc_str = formatTimecodeShort(playhead_ms_);
    const float tc_readout_w = ImGui::CalcTextSize(tc_str.c_str()).x;
    const float zoom_slider_w = 64.0f;
    const float zoom_btn_w = 22.0f;
    const float fit_btn_w = 32.0f;
    const float right_group_w =
        zoom_btn_w + m.sp_4 + zoom_slider_w + m.sp_4 + zoom_btn_w + m.sp_4 + fit_btn_w +
        m.sp_8 + tc_readout_w + m.sp_8 + render_btn_w;
    const float content_max_x = ImGui::GetWindowContentRegionMax().x;
    const float target_right_x = std::max(ImGui::GetCursorPosX() + m.sp_8, content_max_x - right_group_w);

    float rx = target_right_x;
    ImGui::SetCursorPos(ImVec2(rx, btn_y));
    if (ImGui::Button("-##tl_zoom_out", ImVec2(zoom_btn_w, btn_h))) {
        pixels_per_sec_ = std::clamp(pixels_per_sec_ * 0.8f, 12.0f, 220.0f);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.zoom_out").c_str());
    }
    rx += zoom_btn_w + m.sp_4;

    ImGui::SetCursorPos(ImVec2(rx, row_y + (bar_h - ImGui::GetFrameHeight()) * 0.5f));
    ImGui::SetNextItemWidth(zoom_slider_w);
    ImGui::SliderFloat("##tl_zoom", &pixels_per_sec_, 12.0f, 220.0f, "");
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s (%.0f px/s)", i18n.tr("timeline.zoom").c_str(), pixels_per_sec_);
    }
    rx += zoom_slider_w + m.sp_4;

    ImGui::SetCursorPos(ImVec2(rx, btn_y));
    if (ImGui::Button("+##tl_zoom_in", ImVec2(zoom_btn_w, btn_h))) {
        pixels_per_sec_ = std::clamp(pixels_per_sec_ * 1.25f, 12.0f, 220.0f);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.zoom_in").c_str());
    }
    rx += zoom_btn_w + m.sp_4;

    ImGui::SetCursorPos(ImVec2(rx, btn_y));
    if (ImGui::Button("Fit##tl_zoom_fit", ImVec2(fit_btn_w, btn_h))) {
        const TimecodeMs total_ms = std::max<TimecodeMs>(1000, sequence.totalDurationMs());
        const float fit_pps = (std::max(120.0f, last_track_area_w_ - 24.0f) * 1000.0f) / static_cast<float>(total_ms);
        pixels_per_sec_ = std::clamp(fit_pps, 12.0f, 220.0f);
        scroll_x_px_ = 0.0f;
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.zoom_fit").c_str());
    }
    rx += fit_btn_w + m.sp_8;

    ImGui::SetCursorPos(ImVec2(rx, row_y + (bar_h - ImGui::GetTextLineHeight()) * 0.5f));
    ImGui::TextColored(pal.text_primary, "%s", tc_str.c_str());

    rx += tc_readout_w + m.sp_8;
    ImGui::SetCursorPos(ImVec2(rx, row_y));
    ImGui::BeginDisabled(!has_any_strips);
    if (Ui::PrimaryButton((render_txt + "##tl_render_btn").c_str(), theme, render_btn_w, bar_h)) {
        if (callbacks.on_open_render_dialog) {
            callbacks.on_open_render_dialog();
        }
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !has_any_strips) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.add_clip_to_timeline").c_str());
    }

    ImGui::PopStyleVar();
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
            if (Ui::IconButton((std::string(icons::kX) + "##tc_logo_clear").c_str(), theme, 22.0f)) {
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
                if (callbacks.on_toast) {
                    callbacks.on_toast("Title card ditambahkan ke awal timeline");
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
                    if (callbacks.on_toast) {
                        callbacks.on_toast("Klip dipotong pada playhead");
                    }
                } else if (callbacks.on_toast) {
                    callbacks.on_toast(res.error().message);
                }
            }
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Delete, false) && !selected_strip_id_.empty()) {
            const auto* s = sequence.findStripById(selected_strip_id_);
            if (s != nullptr) {
                if (s->type == timeline::StripType::StopFrame) {
                    (void)ops.removeStopFrame(selected_strip_id_);
                } else {
                    std::vector<timeline::TimelineStrip> before = sequence.strips();
                    std::vector<timeline::TimelineStrip> after = before;
                    after.erase(
                        std::remove_if(
                            after.begin(),
                            after.end(),
                            [&](const timeline::TimelineStrip& item) {
                                return item.id == selected_strip_id_ || item.parent_strip_id == selected_strip_id_;
                            }
                        ),
                        after.end()
                    );
                    (void)timeline::TimelineOperations::commitSequenceMutation(
                        sequence, command_stack, project_db, "Delete strip",
                        std::move(before), std::move(after)
                    );
                }
                selected_strip_id_.clear();
                if (callbacks.on_toast) {
                    callbacks.on_toast("Klip dihapus dari timeline");
                }
            }
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Backspace, false) && !sequence.strips().empty()) {
            (void)ops.removeGapsBetweenStrips(timeline::kTrackVideo, true);
            if (callbacks.on_toast) {
                callbacks.on_toast("Celah antar klip dirapikan");
            }
        }
    }

    renderActionBar(sequence, command_stack, project_db, project_dir, theme, i18n, callbacks);
    ImGui::Separator();

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    if (avail.x < 40.0f || avail.y < 32.0f) {
        renderTitleCardModal(sequence, command_stack, project_db, theme, i18n, callbacks);
        return;
    }

    const UiMetrics& tm = theme.metrics();
    const float kHeaderW = 112.0f;
    const float kRulerH = 22.0f;
    // Lock each track lane height to exactly 28 px (DPI-scaled) inside a scrollable track canvas.
    const float lane_h = tm.control_h_sm;
    const float canvas_h = kRulerH + lane_h * static_cast<float>(timeline::kTrackCount);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::BeginChild("##tl_tracks_scroll", ImVec2(avail.x, avail.y), ImGuiChildFlags_None);
    const ImVec2 scroll_avail = ImGui::GetContentRegionAvail();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float track_area_x = origin.x + kHeaderW;
    const float track_area_w = std::max(60.0f, scroll_avail.x - kHeaderW);
    last_track_area_w_ = track_area_w;

    // Interactive invisible canvas covering ruler + all 28 px tracks.
    ImGui::InvisibleButton(
        "##tl_canvas_interact",
        ImVec2(scroll_avail.x, std::max(scroll_avail.y, canvas_h)),
        ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight
    );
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
    const float draw_w = scroll_avail.x;
    const float draw_h = std::max(scroll_avail.y, canvas_h);
    dl->PushClipRect(origin, ImVec2(origin.x + draw_w, origin.y + draw_h), true);

    // Ruler background & tick marks.
    dl->AddRectFilled(origin, ImVec2(origin.x + draw_w, origin.y + kRulerH), ThemePalette::toU32(pal.bg_panel));
    dl->AddLine(
        ImVec2(origin.x, origin.y + kRulerH),
        ImVec2(origin.x + draw_w, origin.y + kRulerH),
        ThemePalette::toU32(pal.border)
    );

    const TimecodeMs visible_start_ms = xToMs(track_area_x);
    const TimecodeMs visible_end_ms = xToMs(track_area_x + track_area_w);
    const TimecodeMs step_ms = (pixels_per_sec_ >= 80.0f) ? 1000
        : (pixels_per_sec_ >= 32.0f) ? 2000 : 5000;
    const TimecodeMs first_tick = (visible_start_ms / step_ms) * step_ms;

    ImGui::PushFont(theme.fontCaption());
    for (TimecodeMs t = first_tick; t <= visible_end_ms + step_ms; t += step_ms) {
        const float tx = msToX(t);
        if (tx < track_area_x || tx > origin.x + draw_w) {
            continue;
        }
        dl->AddLine(
            ImVec2(tx, origin.y + kRulerH - 6.0f),
            ImVec2(tx, origin.y + kRulerH),
            ThemePalette::toU32(pal.text_secondary)
        );
        const std::string lbl = formatTimecodeShort(t);
        dl->AddText(ImVec2(tx + 3.0f, origin.y + (kRulerH - ImGui::GetTextLineHeight()) * 0.5f),
                    ThemePalette::toU32(pal.text_secondary), lbl.c_str());
    }
    ImGui::PopFont();

    // Track lane backgrounds & vertically centered 28 px track headers.
    const float label_h = ImGui::GetTextLineHeight();
    for (int track = 0; track < timeline::kTrackCount; ++track) {
        const float y0 = origin.y + kRulerH + static_cast<float>(track) * lane_h;
        const float y1 = y0 + lane_h;
        const ImVec4 row_bg = (track % 2 == 0) ? pal.bg_app : pal.bg_panel;
        dl->AddRectFilled(ImVec2(track_area_x, y0), ImVec2(origin.x + draw_w, y1), ThemePalette::toU32(row_bg));
        dl->AddRectFilled(ImVec2(origin.x, y0), ImVec2(track_area_x, y1), ThemePalette::toU32(pal.bg_panel));
        dl->AddLine(ImVec2(origin.x, y1), ImVec2(origin.x + draw_w, y1), ThemePalette::toU32(pal.border));

        const std::string tr_name = i18n.tr(trackLabelKey(track));
        dl->AddText(
            ImVec2(origin.x + tm.sp_8, y0 + (lane_h - label_h) * 0.5f),
            ThemePalette::toU32(pal.text_secondary),
            tr_name.c_str()
        );
    }
    dl->AddLine(
        ImVec2(track_area_x, origin.y),
        ImVec2(track_area_x, origin.y + draw_h),
        ThemePalette::toU32(pal.border)
    );

    // Center empty timeline hint both horizontally and vertically inside visible track area.
    if (sequence.strips().empty()) {
        const std::string hint = i18n.tr("timeline.empty_hint");
        const ImVec2 hsz = ImGui::CalcTextSize(hint.c_str());
        const float vis_tracks_h = std::max(lane_h, std::min(scroll_avail.y, canvas_h) - kRulerH);
        const float hx = track_area_x + std::max(tm.sp_12, (track_area_w - hsz.x) * 0.5f);
        const float hy = origin.y + kRulerH + std::max(tm.sp_8, (vis_tracks_h - hsz.y) * 0.5f);
        dl->AddText(
            ImVec2(hx, hy),
            ThemePalette::toU32(pal.text_secondary),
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
            const ImU32 stripe_col = ThemePalette::toU32(withAlpha(pal.semantic_transition, 0.55f));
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
                            if (ops.moveStrip(
                                    drag_strip_id_,
                                    s->track_index,
                                    std::max<TimecodeMs>(0, drag_origin_start_ms_ + delta_ms)
                                ).ok() && callbacks.on_toast) {
                                callbacks.on_toast("Posisi klip di timeline diperbarui");
                            }
                        }
                    } else if (drag_mode_ == DragMode::TrimLeft) {
                        if (ops.trimStripEdge(drag_strip_id_, true, xToMs(mouse.x)).ok() && callbacks.on_toast) {
                            callbacks.on_toast("Durasi awal klip disesuaikan");
                        }
                    } else if (drag_mode_ == DragMode::TrimRight) {
                        if (ops.trimStripEdge(drag_strip_id_, false, xToMs(mouse.x)).ok() && callbacks.on_toast) {
                            callbacks.on_toast("Durasi akhir klip disesuaikan");
                        }
                    }
                }
            }
            drag_mode_ = DragMode::None;
            drag_strip_id_.clear();
        }
    }

    // Draw accent-colored vertical playhead line across all tracks.
    const float ph_x = msToX(playhead_ms_);
    if (ph_x >= track_area_x && ph_x <= origin.x + draw_w) {
        dl->AddTriangleFilled(
            ImVec2(ph_x - 5.0f, origin.y + 2.0f),
            ImVec2(ph_x + 5.0f, origin.y + 2.0f),
            ImVec2(ph_x, origin.y + 12.0f),
            ThemePalette::toU32(pal.accent)
        );
        dl->AddLine(
            ImVec2(ph_x, origin.y + 10.0f),
            ImVec2(ph_x, origin.y + draw_h),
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
            if (res.ok()) {
                selected_strip_id_ = res.value().right_strip_id;
                if (callbacks.on_toast) callbacks.on_toast("Klip dipotong pada playhead");
            } else if (callbacks.on_toast) {
                callbacks.on_toast(res.error().message);
            }
        }
        if (ImGui::MenuItem(i18n.tr("timeline.add_stop_frame").c_str(), nullptr, false, has_strip)) {
            const auto res = ops.addStopFrame(context_strip_id_, playhead_ms_, 500);
            if (res.ok()) {
                if (callbacks.on_toast) callbacks.on_toast("Stop-frame ditambahkan");
            } else if (callbacks.on_toast) {
                callbacks.on_toast(res.error().message);
            }
        }
        if (ImGui::MenuItem(i18n.tr("timeline.duplicate_cut").c_str(), nullptr, false, has_strip)) {
            const auto res = ops.duplicateStrip(context_strip_id_);
            if (res.ok()) {
                selected_strip_id_ = res.value();
                if (callbacks.on_toast) callbacks.on_toast("Klip diduplikasi");
            }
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
            if (callbacks.on_toast) {
                callbacks.on_toast("Klip dihapus dari timeline");
            }
        }
        if (ImGui::MenuItem(i18n.tr("timeline.remove_gaps").c_str(), nullptr, false, !sequence.strips().empty())) {
            (void)ops.removeGapsBetweenStrips(context_track_index_, true);
            if (callbacks.on_toast) {
                callbacks.on_toast("Celah antar klip dirapikan");
            }
        }
        ImGui::EndPopup();
    }

    ImGui::EndChild();
    ImGui::PopStyleVar();

    renderTitleCardModal(sequence, command_stack, project_db, theme, i18n, callbacks);
}

} // namespace replaylark
