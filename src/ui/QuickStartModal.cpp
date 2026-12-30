#include "ui/QuickStartModal.hpp"
#include "ui/IconsLucide.hpp"
#include "core/PortablePaths.hpp"

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <windows.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <string>

namespace replaylark {

bool QuickStartModal::loadDismissedFlag(const std::filesystem::path& settings_path) noexcept {
    if (settings_path.empty()) {
        return false;
    }
    try {
        std::error_code ec;
        if (!std::filesystem::exists(settings_path, ec) || ec) {
            return false;
        }
        std::ifstream ifs(settings_path);
        if (!ifs.is_open()) {
            return false;
        }
        const auto j = nlohmann::json::parse(ifs, nullptr, false);
        if (!j.is_object()) {
            return false;
        }
        return j.value("hide_quick_start", false);
    } catch (...) {
        return false;
    }
}

void QuickStartModal::saveDismissedFlag(
    const std::filesystem::path& settings_path,
    bool dismissed
) noexcept {
    if (settings_path.empty()) {
        return;
    }
    try {
        std::error_code ec;
        if (settings_path.has_parent_path()) {
            std::filesystem::create_directories(settings_path.parent_path(), ec);
        }

        nlohmann::json j = nlohmann::json::object();
        if (std::filesystem::exists(settings_path, ec) && !ec) {
            std::ifstream ifs(settings_path);
            if (ifs.is_open()) {
                auto parsed = nlohmann::json::parse(ifs, nullptr, false);
                if (parsed.is_object()) {
                    j = std::move(parsed);
                }
            }
        }

        j["hide_quick_start"] = dismissed;
        const std::string payload = j.dump(2) + "\n";

        const std::filesystem::path tmp_path =
            settings_path.wstring() + L".qs." + std::to_wstring(::GetCurrentProcessId()) + L".tmp";
        {
            std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
            if (!ofs.is_open()) {
                return;
            }
            ofs.write(payload.data(), static_cast<std::streamsize>(payload.size()));
            ofs.flush();
            if (!ofs.good()) {
                ofs.close();
                std::filesystem::remove(tmp_path, ec);
                return;
            }
        }
        if (!PortablePaths::atomicMoveFile(tmp_path, settings_path).ok()) {
            std::filesystem::remove(tmp_path, ec);
        }
    } catch (...) {
    }
}

void QuickStartModal::open(bool current_dont_show_again) noexcept {
    dont_show_again_ = current_dont_show_again;
    is_open_ = true;
    open_popup_requested_ = true;
}

void QuickStartModal::close() noexcept {
    is_open_ = false;
    open_popup_requested_ = false;
}

void QuickStartModal::render(
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    const std::filesystem::path& settings_path,
    const QuickStartCallbacks& callbacks
) {
    if (!is_open_) {
        return;
    }

    const ThemePalette& pal = theme.palette();
    const UiMetrics& m = theme.metrics();
    const std::string popup_id = i18n.tr("quickstart.title") + "###QuickStartModal";
    if (open_popup_requested_) {
        ImGui::OpenPopup(popup_id.c_str());
        open_popup_requested_ = false;
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const ImVec2 modal_size(
        std::min(760.0f, vp->Size.x - 40.0f),
        std::min(510.0f, vp->Size.y - 40.0f)
    );
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(modal_size, ImGuiCond_Always);

    ImGui::PushStyleColor(ImGuiCol_PopupBg, pal.bg_panel);
    ImGui::PushStyleColor(ImGuiCol_Border, pal.border);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22.0f, 18.0f));

    constexpr ImGuiWindowFlags kModalFlags =
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse;

    bool open_flag = is_open_;
    if (ImGui::BeginPopupModal(popup_id.c_str(), &open_flag, kModalFlags)) {
        // Header row: Logo + Title + Subtitle + Close X
        const float hdr_y = ImGui::GetCursorPosY();
        const float hdr_h = m.control_h;
        float left_x = ImGui::GetCursorPosX();
        const ImTextureID logo_id = theme.activeLogoTextureId();
        if (logo_id != 0) {
            const float lsz = std::round(28.0f * theme.dpiScale());
            ImGui::SetCursorPos(ImVec2(left_x, hdr_y + 2.0f));
            ImGui::Image(logo_id, ImVec2(lsz, lsz));
            left_x += lsz + m.sp_12;
        }

        ImGui::SetCursorPos(ImVec2(left_x, hdr_y - 2.0f));
        ImGui::PushFont(theme.fontEmptyTitle());
        ImGui::TextColored(pal.text_primary, "%s", i18n.tr("quickstart.title").c_str());
        ImGui::PopFont();

        ImGui::SetCursorPos(ImVec2(left_x, hdr_y + 24.0f));
        ImGui::PushFont(theme.fontCaption());
        ImGui::TextColored(pal.text_secondary, "%s", i18n.tr("quickstart.subtitle").c_str());
        ImGui::PopFont();

        ImGui::SetCursorPos(ImVec2(ImGui::GetWindowContentRegionMax().x - hdr_h, hdr_y));
        if (Ui::IconButton((std::string(icons::kX) + "##CloseQsX").c_str(), theme, hdr_h)) {
            ImGui::CloseCurrentPopup();
            is_open_ = false;
        }

        ImGui::SetCursorPosY(hdr_y + 46.0f);
        ImGui::Separator();
        ImGui::Dummy(ImVec2(0.0f, m.sp_8));

        // 4-Step Visual Workflow Grid (2x2 clean cards, zero scrollbars)
        struct StepCardSpec {
            const char* num;
            const char* icon;
            const char* title_key;
            const char* desc_key;
        };
        static constexpr std::array<StepCardSpec, 4> kSteps = {{
            {"1", icons::kTag,          "quickstart.step1_title", "quickstart.step1_desc"},
            {"2", icons::kClapperboard, "quickstart.step2_title", "quickstart.step2_desc"},
            {"3", icons::kLayoutGrid,   "quickstart.step3_title", "quickstart.step3_desc"},
            {"4", icons::kFileText,     "quickstart.step4_title", "quickstart.step4_desc"}
        }};

        const float avail_w = ImGui::GetContentRegionAvail().x;
        const float gap = m.sp_12;
        const float card_w = (avail_w - gap) * 0.5f;
        const float card_h = 114.0f;

        for (size_t i = 0; i < kSteps.size(); ++i) {
            if (i % 2 == 1) {
                ImGui::SameLine(0.0f, gap);
            } else if (i == 2) {
                ImGui::Dummy(ImVec2(0.0f, gap - ImGui::GetStyle().ItemSpacing.y));
            }

            const auto& st = kSteps[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_card);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.sp_16, m.sp_12));
            if (ImGui::BeginChild(
                    "##QsStepCard",
                    ImVec2(card_w, card_h),
                    ImGuiChildFlags_Border,
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
                ImDrawList* dl = ImGui::GetWindowDrawList();
                const ImVec2 p0 = ImGui::GetCursorScreenPos();
                const float badge_sz = 24.0f;

                // Numbered accent pill
                dl->AddRectFilled(
                    p0,
                    ImVec2(p0.x + badge_sz, p0.y + badge_sz),
                    ThemePalette::toU32(pal.accent),
                    6.0f
                );
                const ImVec2 nsz = ImGui::CalcTextSize(st.num);
                dl->AddText(
                    ImVec2(p0.x + (badge_sz - nsz.x) * 0.5f, p0.y + (badge_sz - nsz.y) * 0.5f),
                    ThemePalette::toU32(pal.accent_text),
                    st.num
                );

                // Step icon + title aligned cleanly to the badge
                ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + badge_sz + m.sp_8, ImGui::GetCursorPosY() + 2.0f));
                ImGui::PushFont(theme.fontPanelTitle());
                ImGui::TextColored(pal.text_primary, "%s  %s", st.icon, i18n.tr(st.title_key).c_str());
                ImGui::PopFont();

                ImGui::Dummy(ImVec2(0.0f, m.sp_4));
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextColored(pal.text_secondary, "%s", i18n.tr(st.desc_key).c_str());
                ImGui::PopTextWrapPos();
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
            ImGui::PopID();
        }

        ImGui::Dummy(ImVec2(0.0f, m.sp_12));

        // 2 Clear Starter Action Buttons
        const float cta_gap = m.sp_12;
        const float cta_w = (avail_w - cta_gap) * 0.5f;
        const std::string imp_lbl = std::string(icons::kUpload) + "  " + i18n.tr("quickstart.btn_import_video") + "##QsImportVideo";
        if (Ui::PrimaryButton(imp_lbl.c_str(), theme, cta_w, m.cta_h)) {
            ImGui::CloseCurrentPopup();
            is_open_ = false;
            if (callbacks.on_import_video) {
                callbacks.on_import_video();
            }
        }
        ImGui::SameLine(0.0f, cta_gap);
        const std::string open_lbl = std::string(icons::kFolderOpen) + "  " + i18n.tr("quickstart.btn_open_project") + "##QsOpenProject";
        ImGui::PushStyleColor(ImGuiCol_Button, pal.bg_card);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.bg_control_hover);
        ImGui::PushStyleColor(ImGuiCol_Border, pal.border);
        if (ImGui::Button(open_lbl.c_str(), ImVec2(cta_w, m.cta_h))) {
            ImGui::CloseCurrentPopup();
            is_open_ = false;
            if (callbacks.on_open_project) {
                callbacks.on_open_project();
            }
        }
        ImGui::PopStyleColor(3);

        ImGui::Dummy(ImVec2(0.0f, m.sp_8));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(0.0f, m.sp_4));

        // Footer: "Jangan tampilkan lagi" checkbox + Close button
        if (ImGui::Checkbox((i18n.tr("quickstart.dont_show_again") + "##QsDontShow").c_str(), &dont_show_again_)) {
            saveDismissedFlag(settings_path, dont_show_again_);
            if (callbacks.on_dismissed_flag_changed) {
                callbacks.on_dismissed_flag_changed(dont_show_again_);
            }
        }

        const std::string close_lbl = i18n.tr("quickstart.btn_start_exploring");
        const float close_w = std::max(124.0f, ImGui::CalcTextSize(close_lbl.c_str()).x + 28.0f);
        ImGui::SameLine(std::max(220.0f, ImGui::GetWindowContentRegionMax().x - close_w));
        if (ImGui::Button((close_lbl + "##QsCloseBtn").c_str(), ImVec2(close_w, m.control_h))) {
            saveDismissedFlag(settings_path, dont_show_again_);
            ImGui::CloseCurrentPopup();
            is_open_ = false;
        }

        ImGui::EndPopup();
    } else {
        is_open_ = false;
    }

    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
}

} // namespace replaylark
