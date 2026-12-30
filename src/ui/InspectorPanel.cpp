#include "ui/InspectorPanel.hpp"

#include "telestration/objects/ArrowPathObject.hpp"
#include "telestration/objects/OffsideLineObject.hpp"
#include "telestration/objects/PlayerRingObject.hpp"
#include "telestration/objects/RulerMeasureObject.hpp"
#include "telestration/objects/TextCalloutObject.hpp"

#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <vector>

namespace replaylark {

namespace {

void pushAccentBtn(const ThemePalette& pal) {
    ImGui::PushStyleColor(ImGuiCol_Button, pal.accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.accent_hover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.accent_active);
    ImGui::PushStyleColor(ImGuiCol_Text, pal.accent_text);
}

void popAccentBtn() {
    ImGui::PopStyleColor(4);
}

std::string rgbaToHex(const float col[3]) {
    const int r = std::clamp(static_cast<int>(col[0] * 255.0f + 0.5f), 0, 255);
    const int g = std::clamp(static_cast<int>(col[1] * 255.0f + 0.5f), 0, 255);
    const int b = std::clamp(static_cast<int>(col[2] * 255.0f + 0.5f), 0, 255);
    char buf[16] = {};
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X", r, g, b);
    return std::string(buf);
}

} // namespace

bool InspectorPanel::renderHexColorEdit(const char* label, std::string& hex_color) {
    const telestration::ColorRgba c = telestration::ColorRgba::fromHex(hex_color, 1.0f);
    float rgb[3] = {c.r, c.g, c.b};
    if (ImGui::ColorEdit3(label, rgb, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_PickerHueWheel)) {
        hex_color = rgbaToHex(rgb);
        return true;
    }
    return false;
}

void InspectorPanel::render(
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    telestration::SceneGraph& scene_graph,
    StatePresetStore& state_store,
    const std::string& selected_object_id,
    const PlayerTrackingUiState& tracking_state,
    const InspectorCallbacks& callbacks
) {
    const ThemePalette& pal = theme.palette();
    const UiMetrics& m = theme.metrics();

    {
        const float hdr_y = ImGui::GetCursorPosY();
        const float hdr_h = m.control_h_sm;
        ImGui::PushFont(theme.fontPanelTitle());
        ImGui::SetCursorPosY(hdr_y + (hdr_h - ImGui::GetTextLineHeight()) * 0.5f);
        ImGui::TextUnformatted(i18n.tr("telestration.inspector_title").c_str());
        ImGui::PopFont();
        ImGui::SetCursorPosY(hdr_y + hdr_h);
    }
    ImGui::Separator();

    telestration::GraphicObject* obj = selected_object_id.empty()
        ? nullptr
        : scene_graph.findObject(selected_object_id);

    bool modified = false;

    if (obj != nullptr) {
        const std::string obj_type_str = telestration::objectTypeToString(obj->object_type);

        // 1. Saved States Bar (Top of Inspector)
        ImGui::TextColored(pal.muted, "%s", i18n.tr("telestration.saved_states").c_str());

        std::vector<const GraphicStatePreset*> matching_presets;
        for (const auto& p : state_store.listCustomPresets()) {
            if (p.object_type == obj_type_str) {
                matching_presets.push_back(&p);
            }
        }

        const char* preview = (selected_preset_idx_ >= 0 &&
                               selected_preset_idx_ < static_cast<int>(matching_presets.size()))
            ? matching_presets[static_cast<size_t>(selected_preset_idx_)]->name.c_str()
            : i18n.tr("telestration.load_state").c_str();

        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::BeginCombo("##SavedStateCombo", preview)) {
            for (size_t i = 0; i < matching_presets.size(); ++i) {
                const bool sel = (selected_preset_idx_ == static_cast<int>(i));
                if (ImGui::Selectable(matching_presets[i]->name.c_str(), sel)) {
                    selected_preset_idx_ = static_cast<int>(i);
                    obj->applyState(*matching_presets[i]);
                    modified = true;
                }
            }
            ImGui::EndCombo();
        }

        if (ImGui::Button((i18n.tr("telestration.save_state") + "##SaveStBtn").c_str(), ImVec2(0.0f, 24.0f))) {
            show_save_preset_input_ = !show_save_preset_input_;
        }
        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::Button((i18n.tr("telestration.set_default") + "##SetDefBtn").c_str(), ImVec2(0.0f, 24.0f))) {
            if (StatePresetStore::isValidObjectType(obj_type_str)) {
                (void)state_store.setDefaultState(obj_type_str, obj->style.toJson());
                if (callbacks.on_toast) {
                    callbacks.on_toast("Gaya disimpan sebagai default alat ini");
                }
            }
        }
        ImGui::SameLine(0.0f, 4.0f);
        const bool can_del_preset =
            selected_preset_idx_ >= 0 &&
            selected_preset_idx_ < static_cast<int>(matching_presets.size());
        ImGui::BeginDisabled(!can_del_preset);
        if (ImGui::Button((i18n.tr("telestration.delete_state") + "##DelStBtn").c_str(), ImVec2(0.0f, 24.0f))) {
            (void)state_store.deleteState(matching_presets[static_cast<size_t>(selected_preset_idx_)]->preset_id);
            selected_preset_idx_ = -1;
            if (callbacks.on_toast) {
                callbacks.on_toast("Preset gaya dihapus");
            }
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !can_del_preset) {
            ImGui::SetTooltip("%s", i18n.tr("tooltips.select_preset_first").c_str());
        }

        if (show_save_preset_input_) {
            ImGui::SetNextItemWidth(175.0f);
            ImGui::InputText("##SavePresetName", save_preset_name_buf_, sizeof(save_preset_name_buf_));
            ImGui::SameLine(0.0f, 4.0f);
            pushAccentBtn(pal);
            if (ImGui::Button((i18n.tr("common.save") + "##ConfirmSaveSt").c_str(), ImVec2(76.0f, 24.0f))) {
                GraphicStatePreset preset;
                preset.name = std::string(save_preset_name_buf_);
                if (preset.name.empty()) {
                    preset.name = "Preset";
                }
                preset.preset_id = obj_type_str + "_" + preset.name;
                preset.object_type = obj_type_str;
                preset.style = obj->style.toJson();
                (void)state_store.saveState(preset);
                show_save_preset_input_ = false;
                if (callbacks.on_toast) {
                    callbacks.on_toast("Preset gaya '" + preset.name + "' disimpan");
                }
            }
            popAccentBtn();
        }

        ImGui::Separator();

        // 2. Style & Geometry Controls
        ImGui::TextColored(pal.muted, "%s", i18n.tr("telestration.style_section").c_str());

        modified |= renderHexColorEdit((i18n.tr("telestration.primary_color") + "##ColPri").c_str(), obj->style.primary_color);
        ImGui::SameLine(0.0f, 12.0f);
        modified |= renderHexColorEdit((i18n.tr("telestration.fill_color") + "##ColFill").c_str(), obj->style.fill_color);

        if (obj->object_type == telestration::GraphicObjectType::TextCallout ||
            obj->object_type == telestration::GraphicObjectType::RulerMeasure ||
            obj->object_type == telestration::GraphicObjectType::PlayerRing) {
            modified |= renderHexColorEdit((i18n.tr("telestration.text_color") + "##ColTxt").c_str(), obj->style.text_color);
        }

        if (obj->object_type == telestration::GraphicObjectType::PlayerRing ||
            obj->object_type == telestration::GraphicObjectType::ZonePolygon) {
            modified |= ImGui::Checkbox((i18n.tr("telestration.fill_enabled") + "##FillEn").c_str(), &obj->style.fill_enabled);
        }

        ImGui::SetNextItemWidth(-1.0f);
        modified |= ImGui::SliderFloat((i18n.tr("telestration.opacity") + "##Opac").c_str(), &obj->style.opacity, 0.05f, 1.0f, "%.2f");
        ImGui::SetNextItemWidth(-1.0f);
        modified |= ImGui::SliderFloat((i18n.tr("telestration.stroke_width") + "##StrW").c_str(), &obj->style.stroke_width_m, 0.04f, 0.80f, "%.2f m");

        if (obj->object_type == telestration::GraphicObjectType::PlayerRing ||
            obj->object_type == telestration::GraphicObjectType::Spotlight) {
            ImGui::SetNextItemWidth(-1.0f);
            modified |= ImGui::SliderFloat((i18n.tr("telestration.diameter") + "##Diam").c_str(), &obj->style.diameter_m, 0.8f, 6.0f, "%.2f m");
        }

        if (obj->object_type == telestration::GraphicObjectType::Spotlight) {
            ImGui::SetNextItemWidth(-1.0f);
            modified |= ImGui::SliderFloat((i18n.tr("telestration.cutoff") + "##Cut").c_str(), &obj->style.cutoff, 0.05f, 0.90f, "%.2f");
            ImGui::SetNextItemWidth(-1.0f);
            modified |= ImGui::SliderFloat((i18n.tr("telestration.height") + "##Hgt").c_str(), &obj->style.height_m, 1.5f, 8.0f, "%.1f m");
        }

        if (obj->object_type == telestration::GraphicObjectType::ArrowPath) {
            auto* arrow = static_cast<telestration::ArrowPathObject*>(obj);
            modified |= ImGui::Checkbox((i18n.tr("telestration.dashed") + "##ArrDash").c_str(), &arrow->style.dashed);
            bool is_curved = arrow->control_pt.has_value();
            if (ImGui::Checkbox((i18n.tr("telestration.curved") + "##ArrCurv").c_str(), &is_curved)) {
                if (is_curved) {
                    arrow->control_pt = Vec2{
                        0.5f * (arrow->start_pt.x + arrow->end_pt.x),
                        0.5f * (arrow->start_pt.y + arrow->end_pt.y) - 4.0f
                    };
                } else {
                    arrow->control_pt.reset();
                }
                modified = true;
            }
        } else if (obj->object_type == telestration::GraphicObjectType::OffsideLine ||
                   obj->object_type == telestration::GraphicObjectType::ZonePolygon ||
                   obj->object_type == telestration::GraphicObjectType::ConnectedLine) {
            modified |= ImGui::Checkbox((i18n.tr("telestration.dashed") + "##ObjDash").c_str(), &obj->style.dashed);
        }

        if (obj->object_type == telestration::GraphicObjectType::PlayerRing) {
            auto* ring = static_cast<telestration::PlayerRingObject*>(obj);
            char j_buf[16] = {};
            std::snprintf(j_buf, sizeof(j_buf), "%s", ring->jersey_number.c_str());
            ImGui::SetNextItemWidth(80.0f);
            if (ImGui::InputText((i18n.tr("telestration.jersey_number") + "##Jrsy").c_str(), j_buf, sizeof(j_buf))) {
                ring->jersey_number = j_buf;
                modified = true;
            }
            char p_buf[32] = {};
            std::snprintf(p_buf, sizeof(p_buf), "%s", ring->position_label.c_str());
            ImGui::SetNextItemWidth(120.0f);
            if (ImGui::InputText((i18n.tr("telestration.position_label") + "##PosLbl").c_str(), p_buf, sizeof(p_buf))) {
                ring->position_label = p_buf;
                modified = true;
            }
        }

        if (obj->object_type == telestration::GraphicObjectType::RulerMeasure) {
            auto* ruler = static_cast<telestration::RulerMeasureObject*>(obj);
            char lbl_buf[64] = {};
            std::snprintf(lbl_buf, sizeof(lbl_buf), "%s", ruler->custom_text_override.c_str());
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::InputText((i18n.tr("telestration.custom_label") + "##RulLbl").c_str(), lbl_buf, sizeof(lbl_buf))) {
                ruler->custom_text_override = lbl_buf;
                modified = true;
            }
        }

        if (obj->object_type == telestration::GraphicObjectType::TextCallout) {
            auto* callout = static_cast<telestration::TextCalloutObject*>(obj);
            char txt_buf[128] = {};
            std::snprintf(txt_buf, sizeof(txt_buf), "%s", callout->text.c_str());
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::InputText((i18n.tr("telestration.custom_label") + "##CallTxt").c_str(), txt_buf, sizeof(txt_buf))) {
                callout->text = txt_buf;
                modified = true;
            }
            modified |= ImGui::Checkbox((i18n.tr("telestration.text_bg") + "##TxtBg").c_str(), &callout->style.text_bg_enabled);
            modified |= ImGui::Checkbox((i18n.tr("telestration.text_shadow") + "##TxtSh").c_str(), &callout->style.text_shadow);
        }

        ImGui::Separator();

        // 3. Animation & Timing Controls
        ImGui::TextColored(pal.muted, "%s", i18n.tr("telestration.animation_section").c_str());
        int anim_ms = static_cast<int>(obj->anim_in_ms);
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderInt((i18n.tr("telestration.anim_speed_ms") + "##AnimSpd").c_str(), &anim_ms, 0, 1500)) {
            obj->anim_in_ms = anim_ms;
            obj->anim_out_ms = anim_ms;
            modified = true;
        }

        static constexpr const char* kEasingLabels[] = {"Linear", "Ease Out Cubic", "Ease In-Out Cubic"};
        int easing_idx = static_cast<int>(obj->style.easing);
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::Combo((i18n.tr("telestration.easing") + "##Ease").c_str(), &easing_idx, kEasingLabels, 3)) {
            obj->style.easing = static_cast<telestration::EasingType>(easing_idx);
            modified = true;
        }

        int dur_ms = static_cast<int>(obj->duration_ms);
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputInt((i18n.tr("telestration.duration_ms") + "##DurMs").c_str(), &dur_ms, 250, 1000)) {
            obj->duration_ms = std::max(200, dur_ms);
            modified = true;
        }

        ImGui::Spacing();
        if (ImGui::Button((i18n.tr("telestration.duplicate") + "##DupObj").c_str(), ImVec2(124.0f, 26.0f))) {
            if (callbacks.on_duplicate_object) {
                callbacks.on_duplicate_object(obj->id);
            }
        }
        ImGui::SameLine(0.0f, 8.0f);
        if (ImGui::Button((i18n.tr("telestration.delete_object") + "##DelObj").c_str(), ImVec2(124.0f, 26.0f))) {
            if (callbacks.on_delete_object) {
                callbacks.on_delete_object(obj->id);
            }
            return;
        }

        // 4. Selected-Object Tracking Controls (Dynamic 3D mode)
        if (scene_graph.scene().mode == telestration::DrawMode::Dynamic3D) {
            ImGui::Separator();
            ImGui::TextColored(pal.muted, "%s", i18n.tr("telestration.tracking_section").c_str());

            if (!tracking_state.is_tracking_async) {
                ImGui::BeginDisabled(!tracking_state.has_video);
                pushAccentBtn(pal);
                if (ImGui::Button((i18n.tr("telestration.track_player") + "##TrackPlr").c_str(), ImVec2(-1.0f, 26.0f))) {
                    if (callbacks.on_start_player_tracking) {
                        callbacks.on_start_player_tracking(obj->id);
                    }
                }
                popAccentBtn();
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !tracking_state.has_video) {
                    ImGui::SetTooltip("%s", i18n.tr("tooltips.import_video_first").c_str());
                }
            }

            const bool has_track_link = !obj->linked_entity_id.empty();
            ImGui::BeginDisabled(!has_track_link);
            if (ImGui::Button((i18n.tr("telestration.correct_position") + "##CorrPos").c_str(), ImVec2(-1.0f, 24.0f))) {
                if (callbacks.on_correct_player_position) {
                    callbacks.on_correct_player_position(obj->id);
                }
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !has_track_link) {
                ImGui::SetTooltip("%s", i18n.tr("tooltips.enable_tracking_first").c_str());
            }

            bool manual_mode = obj->linked_entity_id.empty();
            if (obj->object_type == telestration::GraphicObjectType::OffsideLine) {
                manual_mode = static_cast<telestration::OffsideLineObject*>(obj)->manual_mode;
            }
            if (ImGui::Checkbox((i18n.tr("telestration.manual_mode") + "##ManMode").c_str(), &manual_mode)) {
                if (obj->object_type == telestration::GraphicObjectType::OffsideLine) {
                    static_cast<telestration::OffsideLineObject*>(obj)->manual_mode = manual_mode;
                } else if (manual_mode) {
                    obj->linked_entity_id.clear();
                }
                if (callbacks.on_toggle_manual_mode) {
                    callbacks.on_toggle_manual_mode(obj->id, manual_mode);
                }
                modified = true;
            }
        }
    } else {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(pal.muted, "%s", i18n.tr("telestration.no_selection").c_str());
        ImGui::PopTextWrapPos();
    }

    // 4b. Multi-Player AI Auto-Tracking (Dynamic 3D mode, available with or without selection)
    if (scene_graph.scene().mode == telestration::DrawMode::Dynamic3D) {
        if (obj == nullptr) {
            ImGui::Separator();
            ImGui::TextColored(pal.muted, "%s", i18n.tr("telestration.tracking_section").c_str());
        } else {
            ImGui::Spacing();
        }

        if (tracking_state.is_tracking_async) {
            char prog_overlay[32] = {};
            std::snprintf(prog_overlay, sizeof(prog_overlay), "%.0f%%", tracking_state.progress * 100.0f);
            ImGui::ProgressBar(tracking_state.progress, ImVec2(-1.0f, 18.0f), prog_overlay);
            if (!tracking_state.status_text.empty()) {
                ImGui::TextWrapped("%s", tracking_state.status_text.c_str());
            }
            if (ImGui::Button((i18n.tr("telestration.cancel_tracking") + "##CancelTrk").c_str(), ImVec2(-1.0f, 24.0f))) {
                if (callbacks.on_cancel_player_tracking) {
                    callbacks.on_cancel_player_tracking();
                }
            }
        } else {
            if (tracking_state.ai_model_ready) {
                pushAccentBtn(pal);
            }
            if (ImGui::Button((i18n.tr("telestration.auto_track_all_ai") + "##AutoTrackAllAI").c_str(), ImVec2(-1.0f, 26.0f))) {
                if (tracking_state.ai_model_ready) {
                    show_ai_missing_prompt_ = false;
                    if (callbacks.on_auto_track_all_players) {
                        callbacks.on_auto_track_all_players();
                    }
                } else {
                    show_ai_missing_prompt_ = true;
                }
            }
            if (tracking_state.ai_model_ready) {
                popAccentBtn();
            }

            if (tracking_state.ai_model_ready && tracking_state.detected_track_count > 0) {
                bool show_boxes = tracking_state.show_ai_boxes;
                if (ImGui::Checkbox((i18n.tr("telestration.show_ai_boxes") + "##ShowAiBoxes").c_str(), &show_boxes)) {
                    if (callbacks.on_toggle_ai_boxes) {
                        callbacks.on_toggle_ai_boxes(show_boxes);
                    }
                }
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextColored(pal.muted, "%s", i18n.tr("telestration.click_ai_box_hint").c_str());
                ImGui::PopTextWrapPos();
            } else if (!tracking_state.ai_model_ready && show_ai_missing_prompt_) {
                ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.card);
                if (ImGui::BeginChild("##AiMissingCard", ImVec2(-1.0f, 84.0f), ImGuiChildFlags_Border)) {
                    ImGui::TextWrapped("%s", i18n.tr("telestration.ai_model_missing_prompt").c_str());
                    ImGui::Spacing();
                    if (ImGui::Button((i18n.tr("telestration.open_vision_settings") + "##OpenVisSet").c_str(), ImVec2(-1.0f, 22.0f))) {
                        show_ai_missing_prompt_ = false;
                        if (callbacks.on_open_vision_settings) {
                            callbacks.on_open_vision_settings();
                        }
                    }
                }
                ImGui::EndChild();
                ImGui::PopStyleColor();
            }
        }
    }

    ImGui::Separator();

    // 5. Collapsible Turf Keying Fine-Tune Section (live GPU FrameCompositor updates)
    if (ImGui::CollapsingHeader((i18n.tr("telestration.turf_fine_tune") + "##TurfFineTune").c_str())) {
        auto& tp = scene_graph.scene().turf_params;
        ImGui::BeginDisabled(!tracking_state.has_video);
        if (ImGui::Button((i18n.tr("telestration.auto_sample_grass") + "##AutoSampleGrass").c_str(), ImVec2(-1.0f, 24.0f))) {
            if (callbacks.on_auto_sample_grass) {
                callbacks.on_auto_sample_grass();
            }
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !tracking_state.has_video) {
            ImGui::SetTooltip("%s", i18n.tr("tooltips.import_video_first").c_str());
        }
        ImGui::SetNextItemWidth(-1.0f);
        modified |= ImGui::SliderFloat((i18n.tr("telestration.turf_hue_min") + "##THMin").c_str(), &tp.h_min, 0.0f, 180.0f, "%.0f");
        ImGui::SetNextItemWidth(-1.0f);
        modified |= ImGui::SliderFloat((i18n.tr("telestration.turf_hue_max") + "##THMax").c_str(), &tp.h_max, 0.0f, 180.0f, "%.0f");
        ImGui::SetNextItemWidth(-1.0f);
        modified |= ImGui::SliderFloat((i18n.tr("telestration.turf_sat_min") + "##TSMin").c_str(), &tp.s_min, 0.0f, 255.0f, "%.0f");
        ImGui::SetNextItemWidth(-1.0f);
        modified |= ImGui::SliderFloat((i18n.tr("telestration.turf_val_min") + "##TVMin").c_str(), &tp.v_min, 0.0f, 255.0f, "%.0f");
        ImGui::SetNextItemWidth(-1.0f);
        modified |= ImGui::SliderFloat((i18n.tr("telestration.turf_softness") + "##TSoft").c_str(), &tp.feather, 0.005f, 0.20f, "%.3f");
        if (modified) {
            tp.clamp();
        }
    }

    if (modified && callbacks.on_scene_modified) {
        callbacks.on_scene_modified();
    }
}

} // namespace replaylark
