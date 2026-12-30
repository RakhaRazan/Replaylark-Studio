#include "ui/TimelinePanel.hpp"
#include "ui/IconsLucide.hpp"
#include "core/PortablePaths.hpp"
#include "telestration/objects/PlayerRingObject.hpp"
#include "telestration/objects/RulerMeasureObject.hpp"
#include "telestration/objects/TextCalloutObject.hpp"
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

std::string localizedGraphicTypeName(telestration::GraphicObjectType t, const LocalizationManager& i18n) {
    switch (t) {
        case telestration::GraphicObjectType::PlayerRing:    return i18n.tr("toolbar.tool_player_ring");
        case telestration::GraphicObjectType::Spotlight:     return i18n.tr("toolbar.tool_spotlight");
        case telestration::GraphicObjectType::ArrowPath:     return i18n.tr("toolbar.tool_arrow_path");
        case telestration::GraphicObjectType::ZonePolygon:   return i18n.tr("toolbar.tool_zone_polygon");
        case telestration::GraphicObjectType::RulerMeasure:  return i18n.tr("toolbar.tool_ruler_measure");
        case telestration::GraphicObjectType::OffsideLine:   return i18n.tr("toolbar.tool_offside_line");
        case telestration::GraphicObjectType::ConnectedLine: return i18n.tr("toolbar.tool_connected_line");
        case telestration::GraphicObjectType::TextCallout:   return i18n.tr("toolbar.tool_text_callout");
    }
    return telestration::objectTypeToString(t);
}

std::string graphicBlockCaption(const telestration::GraphicObject& obj, const LocalizationManager& i18n) {
    std::string cap = localizedGraphicTypeName(obj.object_type, i18n);
    if (obj.object_type == telestration::GraphicObjectType::PlayerRing) {
        const auto& ring = static_cast<const telestration::PlayerRingObject&>(obj);
        if (!ring.jersey_number.empty()) {
            cap += " #" + ring.jersey_number;
        }
    } else if (obj.object_type == telestration::GraphicObjectType::TextCallout) {
        const auto& tc = static_cast<const telestration::TextCalloutObject&>(obj);
        if (!tc.text.empty()) {
            cap = tc.text;
        }
    } else if (obj.object_type == telestration::GraphicObjectType::RulerMeasure) {
        const auto& rl = static_cast<const telestration::RulerMeasureObject&>(obj);
        if (!rl.custom_text_override.empty()) {
            cap += ": " + rl.custom_text_override;
        }
    }
    return cap;
}

TimecodeMs mapSourceToTimelineMs(const timeline::SequenceModel& sequence, TimecodeMs src_ms) noexcept {
    const timeline::TimelineStrip* fallback_vid = nullptr;
    for (const auto& s : sequence.strips()) {
        if (s.type != timeline::StripType::Video) {
            continue;
        }
        if (fallback_vid == nullptr) {
            fallback_vid = &s;
        }
        if (src_ms >= s.source_in_ms && src_ms <= s.source_out_ms) {
            TimecodeMs extra_hold = 0;
            for (const auto& sf : s.stop_frames) {
                if (sf.anchor_src_ms < src_ms) {
                    extra_hold += sf.hold_duration_ms;
                }
            }
            return s.timeline_start_ms + (src_ms - s.source_in_ms) + extra_hold;
        }
    }
    if (fallback_vid != nullptr) {
        return std::max<TimecodeMs>(0, fallback_vid->timeline_start_ms + (src_ms - fallback_vid->source_in_ms));
    }
    return std::max<TimecodeMs>(0, src_ms);
}

bool hasAnyVideoStrip(const timeline::SequenceModel& sequence) noexcept {
    for (const auto& s : sequence.strips()) {
        if (s.type == timeline::StripType::Video && s.track_index == timeline::kTrackVideo) {
            return true;
        }
    }
    return false;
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
    const TimelinePanelCallbacks& callbacks,
    TimecodeMs loaded_video_duration_ms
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
        if (!hasAnyVideoStrip(sequence) && callbacks.on_timeline_cleared_by_user) {
            callbacks.on_timeline_cleared_by_user();
        }
        if (callbacks.on_toast) {
            callbacks.on_toast(i18n.tr("toasts.timeline_clip_deleted"));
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
    if (Ui::CompactButton((i18n.tr("menus.edit_undo") + "###tl_undo").c_str(), theme)) {
        const std::string lbl = command_stack.undoLabel();
        if (command_stack.undo() && callbacks.on_toast) {
            callbacks.on_toast(i18n.tr("menus.edit_undo") + ": " + lbl);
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
    if (Ui::CompactButton((i18n.tr("menus.edit_redo") + "###tl_redo").c_str(), theme)) {
        const std::string lbl = command_stack.redoLabel();
        if (command_stack.redo() && callbacks.on_toast) {
            callbacks.on_toast(i18n.tr("menus.edit_redo") + ": " + lbl);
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
    const std::string split_lbl = std::string(icons::kScissors) + "  " + i18n.tr("timeline.split") + "###tl_split";
    if (Ui::CompactButton(split_lbl.c_str(), theme)) {
        const auto res = ops.splitStripAt(active_target_id, playhead_ms_);
        if (res.ok()) {
            selected_strip_id_ = res.value().right_strip_id;
            if (callbacks.on_toast) {
                callbacks.on_toast(i18n.tr("toasts.timeline_clip_split"));
            }
        } else if (callbacks.on_toast) {
            callbacks.on_toast(res.error().message);
        }
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip(
            "%s",
            has_target ? i18n.tr("tooltips.timeline_split_desc").c_str()
                       : i18n.tr("tooltips.select_timeline_clip").c_str()
        );
    }

    ImGui::SameLine(0.0f, m.sp_4);
    ImGui::SetCursorPosY(btn_y);

    // Add Stop-Frame + quick duration selector
    const TimecodeMs hold_ms = (stop_frame_preset_idx_ == 0) ? 500
        : (stop_frame_preset_idx_ == 1) ? 1000
        : (stop_frame_preset_idx_ == 2) ? 2000
        : static_cast<TimecodeMs>(std::llround(std::clamp(custom_stop_frame_sec_, 0.5f, 10.0f) * 1000.0f));

    ImGui::BeginDisabled(!has_target);
    const std::string sf_lbl = std::string(icons::kCirclePause) + "  " + i18n.tr("timeline.add_stop_frame") + "###tl_add_sf";
    if (Ui::CompactButton(sf_lbl.c_str(), theme)) {
        const auto res = ops.addStopFrame(active_target_id, playhead_ms_, hold_ms);
        if (res.ok()) {
            if (callbacks.on_toast) {
                callbacks.on_toast(i18n.tr("toasts.timeline_stop_frame_added") + " (" + formatTimecodeShort(hold_ms) + ")");
            }
        } else if (callbacks.on_toast) {
            callbacks.on_toast(res.error().message);
        }
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip(
            "%s",
            has_target ? i18n.tr("tooltips.timeline_stop_frame_desc").c_str()
                       : i18n.tr("tooltips.select_timeline_clip").c_str()
        );
    }

    ImGui::SameLine(0.0f, m.sp_4);
    ImGui::SetCursorPosY(row_y + (bar_h - ImGui::GetFrameHeight()) * 0.5f);
    ImGui::SetNextItemWidth(62.0f);
    const std::string sf_custom_lbl = i18n.tr("timeline.tc_bg_custom");
    const char* sf_items[] = { "0.5s", "1.0s", "2.0s", sf_custom_lbl.c_str() };
    Ui::PushPopupStyle(theme);
    ImGui::Combo("##tl_sf_dur", &stop_frame_preset_idx_, sf_items, 4);
    Ui::PopPopupStyle();
    if (stop_frame_preset_idx_ == 3) {
        ImGui::SameLine(0.0f, m.sp_4);
        ImGui::SetCursorPosY(row_y + (bar_h - ImGui::GetFrameHeight()) * 0.5f);
        ImGui::SetNextItemWidth(52.0f);
        ImGui::DragFloat("##tl_sf_custom", &custom_stop_frame_sec_, 0.1f, 0.5f, 10.0f, "%.1fs");
    }

    ImGui::SameLine(0.0f, m.sp_4);
    ImGui::SetCursorPosY(btn_y);
    ImGui::BeginDisabled(!has_target);
    const std::string dup_lbl = std::string(icons::kCopy) + "  " + i18n.tr("timeline.duplicate_cut") + "###tl_dup";
    if (Ui::CompactButton(dup_lbl.c_str(), theme)) {
        const auto res = ops.duplicateStrip(active_target_id);
        if (res.ok()) {
            selected_strip_id_ = res.value();
            if (callbacks.on_toast) {
                callbacks.on_toast(i18n.tr("toasts.timeline_clip_duplicated"));
            }
        } else if (callbacks.on_toast) {
            callbacks.on_toast(res.error().message);
        }
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip(
            "%s",
            has_target ? i18n.tr("tooltips.timeline_dup_desc").c_str()
                       : i18n.tr("tooltips.select_timeline_clip").c_str()
        );
    }

    ImGui::SameLine(0.0f, m.sp_4);
    ImGui::SetCursorPosY(btn_y);
    ImGui::BeginDisabled(!has_target);
    if (Ui::IconButton((std::string(icons::kTrash2) + "###tl_del_sel").c_str(), theme, btn_h)) {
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

    ImGui::SameLine(0.0f, m.sp_8);
    ImGui::SetCursorPosY(btn_y);
    // Group 3: Consolidated "+ Add v" popup button (Title Card, Music, Voice-Over, Remove Gaps)
    const bool recording = vo_recorder_.isRecording();
    const std::string add_lbl = std::string(icons::kPlus) + "  " + i18n.tr("timeline.add_menu") + "  " + std::string(icons::kChevronDown) + "###tl_add_menu";
    if (Ui::CompactButton(add_lbl.c_str(), theme)) {
        ImGui::OpenPopup("##tl_add_popup");
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.timeline_add_desc").c_str());
    }

    auto toggleVoiceOver = [&]() {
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
    };

    ImGui::SetNextWindowSizeConstraints(ImVec2(std::round(210.0f * theme.dpiScale()), 0.0f), ImVec2(FLT_MAX, FLT_MAX));
    Ui::PushPopupStyle(theme);
    if (ImGui::BeginPopup("##tl_add_popup")) {
        const std::string tc_item = std::string(icons::kType) + "  " + i18n.tr("timeline.add_title_card") + "...###tl_pop_tc";
        if (ImGui::MenuItem(tc_item.c_str())) {
            openTitleCardModal();
        }
        const std::string music_item = std::string(icons::kMusic) + "  " + i18n.tr("timeline.add_music") + "...###tl_pop_music";
        if (ImGui::MenuItem(music_item.c_str())) {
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
                    callbacks.on_toast(i18n.tr("toasts.timeline_music_added"));
                }
            }
        }
        const std::string vo_item =
            std::string(icons::kMic) + "  " +
            (recording ? i18n.tr("timeline.stop_vo") : i18n.tr("timeline.record_vo")) + "###tl_pop_vo";
        if (ImGui::MenuItem(vo_item.c_str())) {
            toggleVoiceOver();
        }
        ImGui::Separator();
        const std::string gap_item = std::string(icons::kMinimize2) + "  " + i18n.tr("timeline.remove_gaps") + "###tl_pop_gaps";
        if (ImGui::MenuItem(gap_item.c_str(), nullptr, false, has_any_strips)) {
            const auto gres = ops.removeGapsBetweenStrips(timeline::kTrackVideo, true);
            if (callbacks.on_toast) {
                callbacks.on_toast(gres.ok() ? i18n.tr("toasts.timeline_gaps_removed") : gres.error().message);
            }
        }
        ImGui::EndPopup();
    }
    Ui::PopPopupStyle();

    // Live pulsing Stop VO + peak meter only while actively recording voice-over
    if (recording) {
        ImGui::SameLine(0.0f, m.sp_4);
        ImGui::SetCursorPosY(btn_y);
        ImGui::PushStyleColor(ImGuiCol_Button, pal.semantic_negative);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, withAlpha(pal.semantic_negative, 0.85f));
        ImGui::PushStyleColor(ImGuiCol_Text, pal.accent_text);
        const std::string stop_lbl = std::string(icons::kMic) + "  " + i18n.tr("timeline.stop_vo") + "###tl_vo_stop";
        if (Ui::CompactButton(stop_lbl.c_str(), theme)) {
            toggleVoiceOver();
        }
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
    const std::string fit_txt = i18n.tr("timeline.fit");
    const float zoom_slider_w = 64.0f;
    const float zoom_btn_w = 22.0f;
    const float fit_btn_w = std::max(36.0f, ImGui::CalcTextSize(fit_txt.c_str()).x + m.sp_12);
    const float right_group_w =
        zoom_btn_w + m.sp_4 + zoom_slider_w + m.sp_4 + zoom_btn_w + m.sp_4 + fit_btn_w +
        m.sp_8 + tc_readout_w + m.sp_8 + render_btn_w;
    const float content_max_x = ImGui::GetWindowContentRegionMax().x;
    const float target_right_x = std::max(ImGui::GetCursorPosX() + m.sp_8, content_max_x - right_group_w);

    // Dynamic zoom bounds covering 10 s clips up to 3+ hour matches.
    const double seq_sec = static_cast<double>(sequence.totalDurationMs()) / 1000.0;
    const double vid_sec = static_cast<double>(loaded_video_duration_ms) / 1000.0;
    const double total_sec = std::max({seq_sec, vid_sec, 10.0});
    const float usable_w = std::max(120.0f, last_track_area_w_);
    const float fit_pps = (usable_w * 0.96f) / static_cast<float>(total_sec);
    const float min_pps = std::min(fit_pps, 0.05f);
    constexpr float kMaxPps = 240.0f;

    auto applyZoomAnchoredAtMs = [&](float new_pps, TimecodeMs anchor_ms) {
        const float clamped = std::clamp(new_pps, min_pps, kMaxPps);
        const float anchor_sec = static_cast<float>(anchor_ms) / 1000.0f;
        const float old_screen_off = anchor_sec * pixels_per_sec_ - scroll_x_px_;
        pixels_per_sec_ = clamped;
        const float max_scroll = std::max(0.0f, static_cast<float>(total_sec) * pixels_per_sec_ - usable_w + 24.0f);
        scroll_x_px_ = std::clamp(anchor_sec * pixels_per_sec_ - old_screen_off, 0.0f, max_scroll);
    };

    float rx = target_right_x;
    ImGui::SetCursorPos(ImVec2(rx, btn_y));
    if (ImGui::Button("-###tl_zoom_out", ImVec2(zoom_btn_w, btn_h))) {
        applyZoomAnchoredAtMs(pixels_per_sec_ * 0.8f, playhead_ms_);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.zoom_out").c_str());
    }
    rx += zoom_btn_w + m.sp_4;

    // Logarithmic zoom slider mapped cleanly across [min_pps, kMaxPps].
    const float log_min = std::log(std::max(1e-4f, min_pps));
    const float log_max = std::log(kMaxPps);
    const float log_span = std::max(1e-4f, log_max - log_min);
    float zoom_norm = std::clamp(
        (std::log(std::clamp(pixels_per_sec_, min_pps, kMaxPps)) - log_min) / log_span,
        0.0f,
        1.0f
    );
    ImGui::SetCursorPos(ImVec2(rx, row_y + (bar_h - ImGui::GetFrameHeight()) * 0.5f));
    ImGui::SetNextItemWidth(zoom_slider_w);
    if (ImGui::SliderFloat("##tl_zoom", &zoom_norm, 0.0f, 1.0f, "")) {
        const float target_pps = std::exp(log_min + zoom_norm * log_span);
        applyZoomAnchoredAtMs(target_pps, playhead_ms_);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s (%.2f px/s)", i18n.tr("timeline.zoom").c_str(), pixels_per_sec_);
    }
    rx += zoom_slider_w + m.sp_4;

    ImGui::SetCursorPos(ImVec2(rx, btn_y));
    if (ImGui::Button("+###tl_zoom_in", ImVec2(zoom_btn_w, btn_h))) {
        applyZoomAnchoredAtMs(pixels_per_sec_ * 1.25f, playhead_ms_);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", i18n.tr("tooltips.zoom_in").c_str());
    }
    rx += zoom_btn_w + m.sp_4;

    ImGui::SetCursorPos(ImVec2(rx, btn_y));
    if (ImGui::Button((fit_txt + "###tl_zoom_fit").c_str(), ImVec2(fit_btn_w, btn_h))) {
        pixels_per_sec_ = std::clamp(fit_pps, min_pps, kMaxPps);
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
    if (Ui::PrimaryButton((render_txt + "###tl_render_btn").c_str(), theme, render_btn_w, bar_h)) {
        if (callbacks.on_open_render_dialog) {
            callbacks.on_open_render_dialog();
        }
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip(
            "%s",
            has_any_strips ? i18n.tr("tooltips.timeline_render_desc").c_str()
                           : i18n.tr("tooltips.add_clip_to_timeline").c_str()
        );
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
    const std::string popup_id = i18n.tr("timeline.title_card_modal") + "###tl_tc_modal";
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
            (i18n.tr("timeline.tc_title") + "###tc_title").c_str(),
            tc_title_buf_,
            sizeof(tc_title_buf_)
        );
        ImGui::InputText(
            (i18n.tr("timeline.tc_subtitle") + "###tc_sub").c_str(),
            tc_subtitle_buf_,
            sizeof(tc_subtitle_buf_)
        );
        ImGui::SliderFloat(
            (i18n.tr("timeline.tc_duration") + "###tc_dur").c_str(),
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
        Ui::PushPopupStyle(theme);
        ImGui::Combo(
            (i18n.tr("timeline.tc_bg_preset") + "###tc_bg").c_str(),
            &tc_bg_preset_idx_,
            bg_items,
            4
        );
        Ui::PopPopupStyle();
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
                    callbacks.on_toast(i18n.tr("toasts.timeline_title_card_added"));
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
    bool handle_shortcuts,
    telestration::SceneGraph* scene_graph,
    std::string* selected_graphic_id,
    bool has_video,
    const MatchScanResult* scan_result,
    TimecodeMs loaded_video_duration_ms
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
                        callbacks.on_toast(i18n.tr("toasts.timeline_clip_split"));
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
                if (!hasAnyVideoStrip(sequence) && callbacks.on_timeline_cleared_by_user) {
                    callbacks.on_timeline_cleared_by_user();
                }
                if (callbacks.on_toast) {
                    callbacks.on_toast(i18n.tr("toasts.timeline_clip_deleted"));
                }
            }
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Backspace, false) && !sequence.strips().empty()) {
            (void)ops.removeGapsBetweenStrips(timeline::kTrackVideo, true);
            if (callbacks.on_toast) {
                callbacks.on_toast(i18n.tr("toasts.timeline_gaps_removed"));
            }
        }
    }

    renderActionBar(sequence, command_stack, project_db, project_dir, theme, i18n, callbacks, loaded_video_duration_ms);
    ImGui::Separator();

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    if (avail.x < 40.0f || avail.y < 32.0f) {
        renderTitleCardModal(sequence, command_stack, project_db, theme, i18n, callbacks);
        return;
    }

    const UiMetrics& tm = theme.metrics();
    const float kHeaderW = 112.0f;
    const float kRulerH = 22.0f;
    const float kHScrollBarH = 11.0f;
    // Lock each track lane height to exactly 28 px (DPI-scaled) inside a scrollable track canvas.
    const float lane_h = tm.control_h_sm;
    const float canvas_h = kRulerH + lane_h * static_cast<float>(timeline::kTrackCount);

    const double seq_sec = static_cast<double>(sequence.totalDurationMs()) / 1000.0;
    const double vid_sec = static_cast<double>(loaded_video_duration_ms) / 1000.0;
    const double total_sec = std::max({seq_sec, vid_sec, 10.0});
    const float est_track_w = std::max(60.0f, avail.x - kHeaderW);
    const float fit_pps = (est_track_w * 0.96f) / static_cast<float>(total_sec);
    const float min_pps = std::min(fit_pps, 0.05f);
    constexpr float kMaxPps = 240.0f;

    if (pending_fit_to_window_) {
        pixels_per_sec_ = std::clamp(fit_pps, min_pps, kMaxPps);
        scroll_x_px_ = 0.0f;
        pending_fit_to_window_ = false;
    } else {
        pixels_per_sec_ = std::clamp(pixels_per_sec_, min_pps, kMaxPps);
    }

    const float content_w_px = static_cast<float>(total_sec) * pixels_per_sec_;
    const float max_scroll_x_pre = std::max(0.0f, content_w_px - est_track_w + 24.0f);
    const bool show_hscroll = (max_scroll_x_pre > 1.0f);
    const float tracks_child_h = std::max(32.0f, avail.y - (show_hscroll ? (kHScrollBarH + 2.0f) : 0.0f));

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::BeginChild("##tl_tracks_scroll", ImVec2(avail.x, tracks_child_h), ImGuiChildFlags_None);
    const ImVec2 scroll_avail = ImGui::GetContentRegionAvail();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float track_area_x = origin.x + kHeaderW;
    const float track_area_w = std::max(60.0f, scroll_avail.x - kHeaderW);
    last_track_area_w_ = track_area_w;
    const float max_scroll_x = std::max(0.0f, static_cast<float>(total_sec) * pixels_per_sec_ - track_area_w + 24.0f);
    scroll_x_px_ = std::clamp(scroll_x_px_, 0.0f, max_scroll_x);

    // Interactive invisible canvas covering ruler + all 28 px tracks.
    ImGui::SetNextItemAllowOverlap();
    ImGui::InvisibleButton(
        "##tl_canvas_interact",
        ImVec2(scroll_avail.x, std::max(scroll_avail.y, canvas_h)),
        ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight
    );
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 mouse = ImGui::GetIO().MousePos;

    // Ctrl+Wheel horizontal zoom around mouse cursor, plain Wheel horizontal scroll.
    if (hovered && ImGui::GetIO().MouseWheel != 0.0f) {
        if (ImGui::GetIO().KeyCtrl) {
            const float factor = ImGui::GetIO().MouseWheel > 0.0f ? 1.25f : 0.8f;
            const float cursor_off = std::max(0.0f, mouse.x - track_area_x);
            const float anchor_sec = (cursor_off + scroll_x_px_) / std::max(1e-4f, pixels_per_sec_);
            pixels_per_sec_ = std::clamp(pixels_per_sec_ * factor, min_pps, kMaxPps);
            const float new_max_scroll = std::max(0.0f, static_cast<float>(total_sec) * pixels_per_sec_ - track_area_w + 24.0f);
            scroll_x_px_ = std::clamp(anchor_sec * pixels_per_sec_ - cursor_off, 0.0f, new_max_scroll);
        } else {
            scroll_x_px_ = std::clamp(scroll_x_px_ - ImGui::GetIO().MouseWheel * 48.0f, 0.0f, max_scroll_x);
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

    // Optional crowd-excitement curve & clickable suggestion diamonds on the ruler.
    if (scan_result != nullptr && !scan_result->excitement_curve.empty() && scan_result->bucket_ms > 0) {
        const ImVec4 ridge_fill(pal.accent.x, pal.accent.y, pal.accent.z, 0.22f);
        const ImVec4 ridge_line(pal.accent.x, pal.accent.y, pal.accent.z, 0.55f);
        const ImU32 fill_u32 = ThemePalette::toU32(ridge_fill);
        const ImU32 line_u32 = ThemePalette::toU32(ridge_line);
        const float base_y = origin.y + kRulerH - 1.0f;
        const float max_amp = kRulerH - 5.0f;

        const size_t n_b = scan_result->excitement_curve.size();
        const size_t first_b = static_cast<size_t>(std::max<TimecodeMs>(0, visible_start_ms) / scan_result->bucket_ms);
        const size_t last_b = std::min(n_b - 1u, static_cast<size_t>(std::max<TimecodeMs>(0, visible_end_ms) / scan_result->bucket_ms) + 1u);

        ImVec2 prev_pt{};
        bool has_prev = false;
        for (size_t b = first_b; b <= last_b && b < n_b; ++b) {
            const float bx = msToX(static_cast<TimecodeMs>(b) * scan_result->bucket_ms);
            const float val = std::clamp(scan_result->excitement_curve[b], 0.0f, 1.0f);
            const float by = base_y - val * max_amp;
            const ImVec2 cur_pt(bx, by);
            if (has_prev && bx >= track_area_x && prev_pt.x <= origin.x + draw_w) {
                const ImVec2 quad[4] = {
                    ImVec2(prev_pt.x, base_y),
                    prev_pt,
                    cur_pt,
                    ImVec2(cur_pt.x, base_y)
                };
                dl->AddConvexPolyFilled(quad, 4, fill_u32);
                dl->AddLine(prev_pt, cur_pt, line_u32, 1.2f);
            }
            prev_pt = cur_pt;
            has_prev = true;
        }

        // Clickable pending suggestion diamond markers
        for (const auto& sg : scan_result->suggestions) {
            if (sg.status != SuggestionStatus::Pending) {
                continue;
            }
            const float sx = msToX(sg.timestamp_ms);
            if (sx < track_area_x || sx > origin.x + draw_w) {
                continue;
            }
            const float sy = origin.y + kRulerH * 0.5f;
            const float r = 4.5f;
            const bool m_hov = hovered && std::hypot(mouse.x - sx, mouse.y - sy) <= 7.0f;
            const ImVec2 dpts[4] = {
                ImVec2(sx, sy - r),
                ImVec2(sx + r, sy),
                ImVec2(sx, sy + r),
                ImVec2(sx - r, sy)
            };
            const ImVec4 dcol = m_hov ? pal.semantic_positive : pal.accent;
            dl->AddConvexPolyFilled(dpts, 4, ThemePalette::toU32(dcol));
            dl->AddPolyline(dpts, 4, ThemePalette::toU32(pal.text_primary), ImDrawFlags_Closed, 1.0f);

            if (m_hov) {
                const int sec = static_cast<int>(sg.timestamp_ms / 1000);
                ImGui::BeginTooltip();
                ImGui::TextColored(pal.text_primary, "%02d:%02d - %s (%d%%)",
                                   sec / 60, sec % 60,
                                   sg.suggested_label.c_str(),
                                   static_cast<int>(std::lround(sg.confidence * 100.0f)));
                if (sg.reason_code == "crowd_wide_shot") {
                    ImGui::TextColored(pal.text_secondary, "%s +%.1f dB - %d %s",
                                       i18n.tr("auto_suggest.reason_crowd").c_str(),
                                       static_cast<double>(sg.crowd_peak_db),
                                       sg.active_players,
                                       i18n.tr("auto_suggest.reason_players_wide").c_str());
                } else {
                    ImGui::TextColored(pal.text_secondary, "%d %s",
                                       sg.active_players,
                                       i18n.tr("auto_suggest.reason_players_wide").c_str());
                }
                ImGui::EndTooltip();

                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                    playhead_ms_ = sg.start_ms;
                    if (callbacks.on_playhead_changed) {
                        callbacks.on_playhead_changed(playhead_ms_);
                    }
                }
            }
        }
    }

    // Adaptive ruler ticks (zero overlapping labels from 10s up to 3h+).
    static constexpr int kTickStepsSec[] = {1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1800, 3600};
    int chosen_step_sec = 3600;
    for (int s_step : kTickStepsSec) {
        if (static_cast<float>(s_step) * pixels_per_sec_ >= 75.0f) {
            chosen_step_sec = s_step;
            break;
        }
    }
    const TimecodeMs step_ms = static_cast<TimecodeMs>(chosen_step_sec) * 1000;
    const TimecodeMs first_tick = (visible_start_ms / step_ms) * step_ms;

    auto formatRulerTick = [&](TimecodeMs ms) -> std::string {
        if (ms < 0) ms = 0;
        const int64_t total_s = ms / 1000;
        const int64_t hrs = total_s / 3600;
        const int64_t mins = (total_s % 3600) / 60;
        const int64_t secs = total_s % 60;
        const int tenths = static_cast<int>((ms % 1000) / 100);
        char buf[32] = {};
        if (total_sec >= 3600.0) {
            std::snprintf(buf, sizeof(buf), "%lld:%02lld:%02lld",
                          static_cast<long long>(hrs),
                          static_cast<long long>(mins),
                          static_cast<long long>(secs));
        } else if (chosen_step_sec < 2 && pixels_per_sec_ >= 100.0f) {
            std::snprintf(buf, sizeof(buf), "%02lld:%02lld.%d",
                          static_cast<long long>(mins),
                          static_cast<long long>(secs),
                          tenths);
        } else {
            std::snprintf(buf, sizeof(buf), "%02lld:%02lld",
                          static_cast<long long>(mins),
                          static_cast<long long>(secs));
        }
        return std::string(buf);
    };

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
        const std::string lbl = formatRulerTick(t);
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

    // Draw strips (Tracks 0..6: Video, Stop-Frame, Matte/TitleCard/Board2d, Telestration, Text/Logo, Music, Voice-Over)
    // and hit-test for mouse interactions.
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
        // Distinct 2 px visual separation between adjacent clips on Track 0.
        const float sep_inset = (strip.type == timeline::StripType::Video && (x1 - x0) > 6.0f) ? 1.0f : 0.0f;
        const float cx0 = std::max(x0 + sep_inset, track_area_x);
        const float cx1 = std::min(x1 - sep_inset, origin.x + avail.x);
        if (cx1 <= cx0) {
            continue;
        }

        const bool is_selected = (strip.id == selected_strip_id_);
        const ImVec4 fill = stripFillColor(strip.type, pal);
        const bool has_tag_col = (strip.type == timeline::StripType::Video && !strip.tag_color_hex.empty());
        const ImVec4 tag_col = has_tag_col ? ThemeManager::parseHexColor(strip.tag_color_hex, pal.accent) : pal.accent;
        const ImVec4 border = is_selected ? pal.accent : (has_tag_col ? withAlpha(tag_col, 0.75f) : pal.hairline);

        dl->AddRectFilled(ImVec2(cx0, y0), ImVec2(cx1, y1), ThemePalette::toU32(fill), 3.0f);

        // Crisp top & left phase-color accent stripe on tagged clips.
        if (has_tag_col) {
            dl->AddRectFilled(ImVec2(cx0, y0), ImVec2(cx1, std::min(y1, y0 + 3.0f)), ThemePalette::toU32(tag_col), 2.0f);
            dl->AddRectFilled(ImVec2(cx0, y0), ImVec2(std::min(cx1, cx0 + 3.5f), y1), ThemePalette::toU32(tag_col), 2.0f);
        }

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

        // Subtle left/right trim handle grips on Video & Matte strips.
        if (strip.type != timeline::StripType::StopFrame && (cx1 - cx0) > 18.0f) {
            const ImU32 grip_col = ThemePalette::toU32(withAlpha(is_selected ? pal.accent : pal.text_secondary, 0.60f));
            dl->AddRectFilled(ImVec2(cx0 + (has_tag_col ? 4.0f : 1.0f), y0 + 4.0f), ImVec2(cx0 + (has_tag_col ? 6.0f : 3.5f), y1 - 3.0f), grip_col, 1.0f);
            dl->AddRectFilled(ImVec2(cx1 - 3.5f, y0 + 4.0f), ImVec2(cx1 - 1.0f, y1 - 3.0f), grip_col, 1.0f);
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
        if (strip.type == timeline::StripType::Video) {
            if (!strip.display_label.empty()) {
                char dur_buf[32] = {};
                if (strip.timeline_duration_ms < 60000) {
                    std::snprintf(dur_buf, sizeof(dur_buf), "%.1fs", static_cast<double>(strip.timeline_duration_ms) / 1000.0);
                    caption = strip.display_label + " (" + dur_buf + ")";
                } else {
                    caption = strip.display_label + " (" + formatTimecodeShort(strip.timeline_duration_ms) + ")";
                }
            } else {
                caption = i18n.tr("timeline.track_video") + " (" + formatTimecodeShort(strip.timeline_duration_ms) + ")";
            }
        } else if (strip.type == timeline::StripType::Text && !strip.text_overlay.text.empty()) {
            caption = strip.text_overlay.text;
        } else if (strip.type == timeline::StripType::ColorMatte) {
            caption = i18n.tr("timeline.track_matte") + " (" + formatTimecodeShort(strip.timeline_duration_ms) + ")";
        } else if (strip.type == timeline::StripType::Board2d) {
            caption = i18n.tr("workspaces.tab_tactics") + " (" + formatTimecodeShort(strip.timeline_duration_ms) + ")";
        } else if (strip.type == timeline::StripType::StopFrame) {
            caption = i18n.tr("timeline.hold_badge") + " " + formatTimecodeShort(strip.timeline_duration_ms);
        }
        if (cx1 - cx0 > 24.0f) {
            dl->PushClipRect(ImVec2(cx0 + 5.0f, y0), ImVec2(cx1 - 5.0f, y1), true);
            dl->AddText(
                ImVec2(cx0 + 6.0f, y0 + std::max(1.0f, (y1 - y0 - label_h) * 0.5f)),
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

    // Draw LIVE SceneGraph graphic object blocks across Track 3 (Telestration) and Track 4 (Text / Logo).
    std::string hovered_graphic_id;
    bool hovered_graphic_right_edge = false;
    TimecodeMs hovered_graphic_tl_start_ms = 0;

    if (scene_graph != nullptr) {
        for (const auto& obj_ptr : scene_graph->objects()) {
            if (!obj_ptr) {
                continue;
            }
            const auto& obj = *obj_ptr;
            const bool is_text_layer = (obj.object_type == telestration::GraphicObjectType::TextCallout);
            const int track_idx = is_text_layer ? timeline::kTrackOverlay : timeline::kTrackTelestration;
            const TimecodeMs tl_start = mapSourceToTimelineMs(sequence, obj.start_offset_ms);
            const TimecodeMs dur_ms = std::max<TimecodeMs>(200, obj.duration_ms);
            const float x0 = msToX(tl_start);
            const float x1 = std::max(x0 + 14.0f, msToX(tl_start + dur_ms));
            if (x1 < track_area_x || x0 > origin.x + avail.x) {
                continue;
            }

            const float y0 = origin.y + kRulerH + static_cast<float>(track_idx) * lane_h + 2.0f;
            const float y1 = y0 + lane_h - 4.0f;
            const float cx0 = std::max(x0, track_area_x);
            const float cx1 = std::min(x1, origin.x + avail.x);

            const bool is_selected = (selected_graphic_id != nullptr && *selected_graphic_id == obj.id);
            const bool is_hidden = (obj.style.opacity <= 0.001f);
            ImVec4 fill = stripFillColor(
                is_text_layer ? timeline::StripType::Text : timeline::StripType::Telestration,
                pal
            );
            if (is_hidden) {
                fill = withAlpha(pal.bg_card, 0.55f);
            }
            const ImVec4 border = is_selected ? pal.accent : pal.hairline;

            dl->AddRectFilled(ImVec2(cx0, y0), ImVec2(cx1, y1), ThemePalette::toU32(fill), 3.0f);
            if ((cx1 - cx0) > 16.0f) {
                const ImU32 grip_col = ThemePalette::toU32(withAlpha(is_selected ? pal.accent : pal.text_secondary, 0.60f));
                dl->AddRectFilled(ImVec2(cx1 - 3.5f, y0 + 3.0f), ImVec2(cx1 - 1.0f, y1 - 3.0f), grip_col, 1.0f);
            }
            dl->AddRect(
                ImVec2(cx0, y0),
                ImVec2(cx1, y1),
                ThemePalette::toU32(border),
                3.0f,
                0,
                is_selected ? 2.0f : 1.0f
            );

            const std::string cap = graphicBlockCaption(obj, i18n);
            if (cx1 - cx0 > 20.0f) {
                dl->PushClipRect(ImVec2(cx0 + 4.0f, y0), ImVec2(cx1 - 4.0f, y1), true);
                dl->AddText(
                    ImVec2(cx0 + 5.0f, y0 + std::max(1.0f, (y1 - y0 - label_h) * 0.5f)),
                    ThemePalette::toU32(is_hidden ? pal.text_secondary : pal.ink),
                    cap.c_str()
                );
                dl->PopClipRect();
            }

            if (hovered && mouse.x >= cx0 && mouse.x <= cx1 && mouse.y >= y0 && mouse.y <= y1) {
                hovered_graphic_id = obj.id;
                hovered_graphic_right_edge = (x1 - mouse.x) <= 6.0f;
                hovered_graphic_tl_start_ms = tl_start;
            }
        }
    }

    // Mouse down: initiate ruler scrub, graphic select/drag, strip trim, or strip drag-move.
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (mouse.y <= origin.y + kRulerH && mouse.x >= track_area_x) {
            drag_mode_ = DragMode::ScrubPlayhead;
            playhead_ms_ = xToMs(mouse.x);
            if (callbacks.on_playhead_changed) {
                callbacks.on_playhead_changed(playhead_ms_);
            }
        } else if (!hovered_graphic_id.empty() && scene_graph != nullptr) {
            selected_strip_id_.clear();
            if (selected_graphic_id != nullptr) {
                *selected_graphic_id = hovered_graphic_id;
            }
            playhead_ms_ = hovered_graphic_tl_start_ms;
            if (callbacks.on_graphic_selected) {
                callbacks.on_graphic_selected(hovered_graphic_id);
            }
            if (callbacks.on_playhead_changed) {
                callbacks.on_playhead_changed(playhead_ms_);
            }
            if (const auto* gobj = scene_graph->findObject(hovered_graphic_id)) {
                drag_graphic_id_ = hovered_graphic_id;
                drag_origin_start_ms_ = gobj->start_offset_ms;
                drag_origin_duration_ms_ = gobj->duration_ms;
                drag_mouse_origin_x_ = mouse.x;
                drag_mode_ = hovered_graphic_right_edge ? DragMode::TrimGraphicRight : DragMode::MoveGraphic;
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

    // Right-click context menu on strip, graphic block, or track.
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && mouse.x >= track_area_x) {
        context_strip_id_ = hovered_strip_id;
        context_graphic_id_ = hovered_graphic_id;
        if (!context_graphic_id_.empty() && selected_graphic_id != nullptr) {
            *selected_graphic_id = context_graphic_id_;
        } else if (!context_strip_id_.empty()) {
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
            } else if ((drag_mode_ == DragMode::MoveGraphic || drag_mode_ == DragMode::TrimGraphicRight) &&
                       scene_graph != nullptr && !drag_graphic_id_.empty()) {
                if (auto* gobj = scene_graph->findObject(drag_graphic_id_)) {
                    const float dx_px = mouse.x - drag_mouse_origin_x_;
                    const TimecodeMs delta_ms = static_cast<TimecodeMs>(
                        std::llround((dx_px / pixels_per_sec_) * 1000.0f)
                    );
                    if (drag_mode_ == DragMode::MoveGraphic) {
                        gobj->start_offset_ms = std::max<TimecodeMs>(0, drag_origin_start_ms_ + delta_ms);
                    } else {
                        gobj->duration_ms = std::max<TimecodeMs>(200, drag_origin_duration_ms_ + delta_ms);
                    }
                }
            }
        } else {
            // Commit strip or graphic move/trim on mouse release.
            if ((drag_mode_ == DragMode::MoveGraphic || drag_mode_ == DragMode::TrimGraphicRight) &&
                !drag_graphic_id_.empty()) {
                if (callbacks.on_scene_modified) {
                    callbacks.on_scene_modified();
                }
            } else if (!drag_strip_id_.empty()) {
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
                                callbacks.on_toast(i18n.tr("toasts.timeline_clip_moved"));
                            }
                        }
                    } else if (drag_mode_ == DragMode::TrimLeft) {
                        if (ops.trimStripEdge(drag_strip_id_, true, xToMs(mouse.x)).ok() && callbacks.on_toast) {
                            callbacks.on_toast(i18n.tr("toasts.timeline_clip_trimmed_in"));
                        }
                    } else if (drag_mode_ == DragMode::TrimRight) {
                        if (ops.trimStripEdge(drag_strip_id_, false, xToMs(mouse.x)).ok() && callbacks.on_toast) {
                            callbacks.on_toast(i18n.tr("toasts.timeline_clip_trimmed_out"));
                        }
                    }
                }
            }
            drag_mode_ = DragMode::None;
            drag_strip_id_.clear();
            drag_graphic_id_.clear();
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

    // Empty Timeline interactive 1-click actions overlaid cleanly in center of visible track area.
    if (sequence.strips().empty()) {
        const float vis_tracks_h = std::max(lane_h * 2.0f, std::min(scroll_avail.y, canvas_h) - kRulerH);
        const std::string hint = i18n.tr("timeline.empty_hint");
        const ImVec2 hsz = ImGui::CalcTextSize(hint.c_str());

        const std::string add_vid_lbl = std::string(icons::kPlus) + "  " + i18n.tr("timeline.add_full_video");
        const std::string add_tc_lbl = std::string(icons::kType) + "  " + i18n.tr("timeline.add_title_card");
        const std::string go_tag_lbl = std::string(icons::kTag) + "  " + i18n.tr("timeline.send_clips_from_tagging");

        const float btn_h = tm.control_h_sm;
        const float b_vid_w = has_video ? (ImGui::CalcTextSize(add_vid_lbl.c_str()).x + tm.sp_24) : 0.0f;
        const float b_tc_w = ImGui::CalcTextSize(add_tc_lbl.c_str()).x + tm.sp_24;
        const float b_tag_w = ImGui::CalcTextSize(go_tag_lbl.c_str()).x + tm.sp_24;
        const float gap = tm.sp_8;
        const float total_btn_w = (has_video ? (b_vid_w + gap) : 0.0f) + b_tc_w + gap + b_tag_w;

        const float block_h = hsz.y + tm.sp_8 + btn_h;
        const float top_y = origin.y + kRulerH + std::max(tm.sp_8, (vis_tracks_h - block_h) * 0.5f);
        const float hx = track_area_x + std::max(tm.sp_12, (track_area_w - hsz.x) * 0.5f);
        dl->AddText(ImVec2(hx, top_y), ThemePalette::toU32(pal.text_secondary), hint.c_str());

        float bx = track_area_x + std::max(tm.sp_12, (track_area_w - total_btn_w) * 0.5f);
        const float by = top_y + hsz.y + tm.sp_8;
        if (has_video) {
            ImGui::SetCursorScreenPos(ImVec2(bx, by));
            if (Ui::PrimaryButton((add_vid_lbl + "###tl_empty_add_vid").c_str(), theme, b_vid_w, btn_h)) {
                if (callbacks.on_add_full_video) {
                    callbacks.on_add_full_video();
                }
            }
            bx += b_vid_w + gap;
        }
        ImGui::SetCursorScreenPos(ImVec2(bx, by));
        if (ImGui::Button((add_tc_lbl + "###tl_empty_tc").c_str(), ImVec2(b_tc_w, btn_h))) {
            openTitleCardModal();
        }
        bx += b_tc_w + gap;
        ImGui::SetCursorScreenPos(ImVec2(bx, by));
        if (ImGui::Button((go_tag_lbl + "###tl_empty_tag").c_str(), ImVec2(b_tag_w, btn_h))) {
            if (callbacks.on_go_to_tagging) {
                callbacks.on_go_to_tagging();
            }
        }
    }

    // Context menu popup (wrapped with unified popup style so it never inherits ##tl_tracks_scroll's (0, 0) padding).
    ImGui::SetNextWindowSizeConstraints(ImVec2(std::round(185.0f * theme.dpiScale()), 0.0f), ImVec2(FLT_MAX, FLT_MAX));
    Ui::PushPopupStyle(theme);
    if (ImGui::BeginPopup("##tl_ctx_menu")) {
        const bool has_graphic = !context_graphic_id_.empty() &&
            scene_graph != nullptr &&
            scene_graph->findObject(context_graphic_id_) != nullptr;
        const bool has_strip = !context_strip_id_.empty() &&
            sequence.findStripById(context_strip_id_) != nullptr;

        if (has_graphic) {
            if (ImGui::MenuItem(i18n.tr("telestration.delete_object").c_str())) {
                if (callbacks.on_graphic_deleted) {
                    callbacks.on_graphic_deleted(context_graphic_id_);
                }
                context_graphic_id_.clear();
            }
            ImGui::Separator();
        }

        if (ImGui::MenuItem(i18n.tr("timeline.split_here").c_str(), nullptr, false, has_strip)) {
            const auto res = ops.splitStripAt(context_strip_id_, playhead_ms_);
            if (res.ok()) {
                selected_strip_id_ = res.value().right_strip_id;
                if (callbacks.on_toast) callbacks.on_toast(i18n.tr("toasts.timeline_clip_split"));
            } else if (callbacks.on_toast) {
                callbacks.on_toast(res.error().message);
            }
        }
        if (ImGui::MenuItem(i18n.tr("timeline.add_stop_frame").c_str(), nullptr, false, has_strip)) {
            const auto res = ops.addStopFrame(context_strip_id_, playhead_ms_, 500);
            if (res.ok()) {
                if (callbacks.on_toast) callbacks.on_toast(i18n.tr("toasts.timeline_stop_frame_added"));
            } else if (callbacks.on_toast) {
                callbacks.on_toast(res.error().message);
            }
        }
        if (ImGui::MenuItem(i18n.tr("timeline.duplicate_cut").c_str(), nullptr, false, has_strip)) {
            const auto res = ops.duplicateStrip(context_strip_id_);
            if (res.ok()) {
                selected_strip_id_ = res.value();
                if (callbacks.on_toast) callbacks.on_toast(i18n.tr("toasts.timeline_clip_duplicated"));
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
            if (!hasAnyVideoStrip(sequence) && callbacks.on_timeline_cleared_by_user) {
                callbacks.on_timeline_cleared_by_user();
            }
            if (callbacks.on_toast) {
                callbacks.on_toast(i18n.tr("toasts.timeline_clip_deleted"));
            }
        }
        if (ImGui::MenuItem(i18n.tr("timeline.remove_gaps").c_str(), nullptr, false, !sequence.strips().empty())) {
            (void)ops.removeGapsBetweenStrips(context_track_index_, true);
            if (callbacks.on_toast) {
                callbacks.on_toast(i18n.tr("toasts.timeline_gaps_removed"));
            }
        }
        ImGui::EndPopup();
    }
    Ui::PopPopupStyle();

    ImGui::EndChild();
    ImGui::PopStyleVar();

    // Full-span horizontal scrollbar covering [0 .. total_sec * pixels_per_sec_ - track_area_w].
    if (show_hscroll && max_scroll_x > 1.0f) {
        const ImVec2 sb_pos = ImGui::GetCursorScreenPos();
        const float bar_x0 = sb_pos.x + kHeaderW;
        const float bar_w = std::max(40.0f, avail.x - kHeaderW);
        const float total_px = std::max(bar_w + 1.0f, static_cast<float>(total_sec) * pixels_per_sec_ + 24.0f);
        const float thumb_w = std::clamp((bar_w / total_px) * bar_w, 28.0f, bar_w);
        const float thumb_travel = std::max(1.0f, bar_w - thumb_w);
        const float scroll_frac = std::clamp(scroll_x_px_ / max_scroll_x, 0.0f, 1.0f);
        const float thumb_x0 = bar_x0 + scroll_frac * thumb_travel;

        ImGui::SetCursorScreenPos(ImVec2(bar_x0, sb_pos.y));
        ImGui::InvisibleButton("##tl_hscroll_bar", ImVec2(bar_w, kHScrollBarH));
        const bool sb_hov = ImGui::IsItemHovered();
        const bool sb_active = ImGui::IsItemActive();
        const ImVec2 mp = ImGui::GetIO().MousePos;

        if (sb_hov && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            if (mp.x >= thumb_x0 && mp.x <= thumb_x0 + thumb_w) {
                is_dragging_hscroll_ = true;
                hscroll_drag_offset_x_ = mp.x - thumb_x0;
            } else {
                const float target_thumb = std::clamp(mp.x - bar_x0 - thumb_w * 0.5f, 0.0f, thumb_travel);
                scroll_x_px_ = (target_thumb / thumb_travel) * max_scroll_x;
                is_dragging_hscroll_ = true;
                hscroll_drag_offset_x_ = thumb_w * 0.5f;
            }
        }
        if (is_dragging_hscroll_) {
            if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                const float new_thumb = std::clamp(mp.x - bar_x0 - hscroll_drag_offset_x_, 0.0f, thumb_travel);
                scroll_x_px_ = (new_thumb / thumb_travel) * max_scroll_x;
            } else {
                is_dragging_hscroll_ = false;
            }
        }

        ImDrawList* sbdl = ImGui::GetWindowDrawList();
        sbdl->AddRectFilled(
            ImVec2(bar_x0, sb_pos.y + 1.0f),
            ImVec2(bar_x0 + bar_w, sb_pos.y + kHScrollBarH - 1.0f),
            ThemePalette::toU32(pal.bg_panel),
            4.0f
        );
        const ImVec4 thumb_col = (is_dragging_hscroll_ || sb_active)
            ? pal.accent
            : (sb_hov ? pal.text_secondary : pal.border);
        sbdl->AddRectFilled(
            ImVec2(thumb_x0, sb_pos.y + 2.0f),
            ImVec2(thumb_x0 + thumb_w, sb_pos.y + kHScrollBarH - 2.0f),
            ThemePalette::toU32(thumb_col),
            4.0f
        );
    }

    renderTitleCardModal(sequence, command_stack, project_db, theme, i18n, callbacks);
}

} // namespace replaylark
