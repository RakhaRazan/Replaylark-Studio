#include "ui/StudioSettingsModal.hpp"
#include "ui/IconsLucide.hpp"
#include "render/DualScreenPresenter.hpp"
#include "data/CodingBoardSerializer.hpp"

#include <windows.h>
#include <commdlg.h>
#include <psapi.h>
#include <shobjidl.h>
#include <shellapi.h>

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <string>

namespace replaylark {

namespace {

struct AccentOption {
    const char* id;
    const char* tr_key;
    const char* hex;
};

constexpr std::array<AccentOption, 5> kAccentOptions = {{
    {"indigo", "settings.appearance.accent_indigo", "#5B4CE6"},
    {"orange", "settings.appearance.accent_orange", "#E59A3C"},
    {"green",  "settings.appearance.accent_green",  "#16A34A"},
    {"red",    "settings.appearance.accent_red",    "#E11D48"},
    {"blue",   "settings.appearance.accent_blue",   "#3B82F6"}
}};

struct LangOption {
    const char* code;
    const char* name;
};

constexpr std::array<LangOption, 13> kLanguages = {{
    {"id", "Bahasa Indonesia (id)"},
    {"en", "English (en)"},
    {"es", "Español (es)"},
    {"fr", "Français (fr)"},
    {"de", "Deutsch (de)"},
    {"it", "Italiano (it)"},
    {"pt", "Português (pt)"},
    {"nl", "Nederlands (nl)"},
    {"ru", "Русский (ru)"},
    {"vi", "Tiếng Việt (vi)"},
    {"ja", "日本語 (ja)"},
    {"ko", "한국어 (ko)"},
    {"zh", "简体中文 (zh)"}
}};

void pushAccentButtonStyle(const ThemePalette& pal) {
    ImGui::PushStyleColor(ImGuiCol_Button, pal.accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.accent_hover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.accent_active);
    ImGui::PushStyleColor(ImGuiCol_Text, pal.accent_text);
}

void popAccentButtonStyle() {
    ImGui::PopStyleColor(4);
}

bool isIndonesianUi(const LocalizationManager& i18n) {
    return i18n.tr("settings.tabs.hardware") == "Perangkat Keras";
}

void drawStatusBadge(
    ImDrawList* dl,
    ImVec2 pos,
    const char* text,
    const ImVec4& tint_col,
    const ImVec4& text_col,
    ImFont* font,
    float font_px
) {
    if (dl == nullptr || text == nullptr || font == nullptr) {
        return;
    }
    const ImVec2 tsz = font->CalcTextSizeA(font_px, FLT_MAX, 0.0f, text);
    const float pad_x = 9.0f;
    const float pad_y = 3.5f;
    const ImVec2 p1(pos.x + tsz.x + pad_x * 2.0f, pos.y + tsz.y + pad_y * 2.0f);
    const ImVec4 fill(tint_col.x, tint_col.y, tint_col.z, 0.16f);
    const ImVec4 border(tint_col.x, tint_col.y, tint_col.z, 0.45f);
    dl->AddRectFilled(pos, p1, ThemePalette::toU32(fill), 10.0f);
    dl->AddRect(pos, p1, ThemePalette::toU32(border), 10.0f, 0, 1.0f);
    dl->AddText(font, font_px, ImVec2(pos.x + pad_x, pos.y + pad_y), ThemePalette::toU32(text_col), text);
}

void openFolderInExplorer(const std::filesystem::path& dir) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    ::ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

std::string shortenMiddlePath(const std::string& p, size_t max_chars) {
    if (p.size() <= max_chars || max_chars < 12) {
        return p;
    }
    const size_t head = (max_chars - 3) / 2;
    const size_t tail = max_chars - 3 - head;
    return p.substr(0, head) + "..." + p.substr(p.size() - tail);
}

// Win32 COM IFileOpenDialog for selecting a local .onnx model file.
std::filesystem::path browseLocalOnnxFile() {
    std::filesystem::path result;
    const HRESULT co_hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool need_uninit = SUCCEEDED(co_hr);

    IFileOpenDialog* pDialog = nullptr;
    if (SUCCEEDED(::CoCreateInstance(
            CLSID_FileOpenDialog,
            nullptr,
            CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&pDialog))) &&
        pDialog != nullptr) {
        static constexpr COMDLG_FILTERSPEC kFilters[] = {
            {L"ONNX Models (*.onnx)", L"*.onnx"},
            {L"All Files (*.*)", L"*.*"}
        };
        (void)pDialog->SetFileTypes(2, kFilters);
        (void)pDialog->SetTitle(L"Import Local ONNX Model");
        DWORD opts = 0;
        if (SUCCEEDED(pDialog->GetOptions(&opts))) {
            (void)pDialog->SetOptions(opts | FOS_FILEMUSTEXIST | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR);
        }

        if (SUCCEEDED(pDialog->Show(nullptr))) {
            IShellItem* pItem = nullptr;
            if (SUCCEEDED(pDialog->GetResult(&pItem)) && pItem != nullptr) {
                PWSTR pszPath = nullptr;
                if (SUCCEEDED(pItem->GetDisplayName(SIGDN_FILESYSPATH, &pszPath)) && pszPath != nullptr) {
                    result = std::filesystem::path(pszPath);
                    ::CoTaskMemFree(pszPath);
                }
                pItem->Release();
            }
        }
        pDialog->Release();
    }

    if (need_uninit) {
        ::CoUninitialize();
    }
    return result;
}

Result<std::filesystem::path> importOnnxModelAtomically(
    const std::filesystem::path& src_path,
    const std::filesystem::path& models_dir
) {
    std::error_code ec;
    std::filesystem::create_directories(models_dir, ec);
    if (ec) {
        return Result<std::filesystem::path>::failure(
            ErrorCode::IoError,
            "Failed to create models directory"
        );
    }

    const std::wstring safe_name = PortablePaths::sanitizeNtfsFilename(src_path.filename().wstring());
    if (safe_name.empty()) {
        return Result<std::filesystem::path>::failure(ErrorCode::InvalidArgument, "Invalid model filename");
    }

    const std::filesystem::path dst_path = models_dir / safe_name;
    const std::filesystem::path tmp_path =
        models_dir / (safe_name + L".tmp." + std::to_wstring(::GetCurrentProcessId()));

    std::filesystem::copy_file(
        src_path,
        tmp_path,
        std::filesystem::copy_options::overwrite_existing,
        ec
    );
    if (ec) {
        std::filesystem::remove(tmp_path, ec);
        return Result<std::filesystem::path>::failure(
            ErrorCode::IoError,
            "Failed to copy ONNX file to staging path"
        );
    }

    const auto mv_res = PortablePaths::atomicMoveFile(tmp_path, dst_path);
    if (!mv_res.ok()) {
        std::filesystem::remove(tmp_path, ec);
        return Result<std::filesystem::path>::failure(mv_res.error().code, mv_res.error().message);
    }

    return Result<std::filesystem::path>::success(dst_path);
}

} // namespace

void StudioSettingsModal::open() {
    is_open_ = true;
    open_popup_requested_ = true;
    cache_size_dirty_ = true;
    cache_status_note_.clear();
}

void StudioSettingsModal::close() {
    is_open_ = false;
    open_popup_requested_ = false;
    rebinding_button_id_.clear();
}

void StudioSettingsModal::resetCurrentTab(
    ThemeManager& theme,
    StudioSettings& s,
    LocalizationManager& i18n
) {
    StudioSettings def;
    switch (active_tab_) {
        case 0:
            s.theme = def.theme;
            s.accent = def.accent;
            s.ui_scale = def.ui_scale;
            theme.setThemeMode(s.theme);
            theme.setAccent(s.accent);
            theme.setDensity(UiDensity::Comfortable);
            theme.setFontScale(static_cast<float>(s.ui_scale));
            break;
        case 1:
            s.ui_language = def.ui_language;
            s.report_language = def.report_language;
            s.unit_system = def.unit_system;
            (void)i18n.setLanguage(s.ui_language);
            theme.setLanguage(s.ui_language);
            break;
        case 2:
            s.tier_override = def.tier_override;
            s.decode_backend = def.decode_backend;
            s.encode_backend = def.encode_backend;
            s.ring_buffer_frames = def.ring_buffer_frames;
            s.auto_proxy_enabled = def.auto_proxy_enabled;
            s.auto_proxy_policy = def.auto_proxy_policy;
            break;
        case 3:
            s.default_backend = def.default_backend;
            s.default_tracker_algo = def.default_tracker_algo;
            s.default_pitch_blueprint = def.default_pitch_blueprint;
            s.default_turf_keying = def.default_turf_keying;
            s.enable_directml_onnx = def.enable_directml_onnx;
            s.onnx_execution_provider = def.onnx_execution_provider;
            s.custom_yolo_model_path = def.custom_yolo_model_path;
            break;
        case 4:
            s.active_coding_board = def.active_coding_board;
            s.bindings = def.bindings;
            break;
        case 5:
            s.single_instance = def.single_instance;
            s.dual_screen_monitor_index = def.dual_screen_monitor_index;
            s.max_cache_gb = def.max_cache_gb;
            break;
        default:
            break;
    }
}

void StudioSettingsModal::renderTab01Appearance(
    ThemeManager& theme,
    StudioSettings& s,
    const LocalizationManager& i18n
) {
    const ThemePalette& pal = theme.palette();
    const UiMetrics& m = theme.metrics();
    const bool is_id = isIndonesianUi(i18n);

    ImGui::PushFont(theme.fontPanelTitle());
    ImGui::TextUnformatted(i18n.tr("settings.appearance.theme").c_str());
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0.0f, 2.0f));

    // 3 Mini Theme Preview Cards: Dark / Light / System
    struct ThemeCard {
        const char* id;
        const char* title_key;
        const char* subtitle_key;
        const char* bg_hex;
        const char* panel_hex;
        const char* card_hex;
    };
    static constexpr std::array<ThemeCard, 3> kCards = {{
        {"dark",   "settings.appearance.theme_dark",         "settings.appearance.theme_dark_sub",   "#0D0F12", "#14171C", "#1E222A"},
        {"light",  "settings.appearance.theme_light",        "settings.appearance.theme_light_sub",  "#EEF1F5", "#FFFFFF", "#F2F4F8"},
        {"system", "settings.appearance.theme_system_title", "settings.appearance.theme_system_sub", "#14171C", "#E9EEF5", "#282E3A"}
    }};

    const float card_w = std::max(140.0f, (ImGui::GetContentRegionAvail().x - 2.0f * m.sp_12) / 3.0f);
    const float line_h = ImGui::GetTextLineHeightWithSpacing();
    const float card_h = std::max(122.0f, 54.0f + line_h * 2.0f + m.sp_24);

    for (int i = 0; i < 3; ++i) {
        if (i > 0) {
            ImGui::SameLine(0.0f, m.sp_12);
        }
        const auto& card = kCards[static_cast<size_t>(i)];
        const bool selected = (s.theme == card.id);
        ImGui::PushID(card.id);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, selected ? pal.bg_elevated : pal.bg_card);
        ImGui::PushStyleColor(ImGuiCol_Border, selected ? pal.accent : pal.border);
        ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, selected ? 2.0f : 1.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.sp_12, m.sp_12));

        if (ImGui::BeginChild(
                "##ThemeCard",
                ImVec2(card_w, card_h),
                ImGuiChildFlags_Border,
                ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 p0 = ImGui::GetCursorScreenPos();
            const float preview_w = std::max(60.0f, ImGui::GetContentRegionAvail().x);
            const float preview_h = 48.0f;
            const ImVec4 preview_bg = ThemeManager::parseHexColor(card.bg_hex, pal.bg_app);
            const ImVec4 preview_panel = ThemeManager::parseHexColor(card.panel_hex, pal.bg_panel);
            const ImVec4 preview_card = ThemeManager::parseHexColor(card.card_hex, pal.bg_card);

            dl->AddRectFilled(p0, ImVec2(p0.x + preview_w, p0.y + preview_h), ThemePalette::toU32(preview_bg), m.radius_control);
            // Top bar mockup
            dl->AddRectFilled(p0, ImVec2(p0.x + preview_w, p0.y + 11.0f), ThemePalette::toU32(preview_panel), m.radius_control);
            // Left mini sidebar + right canvas card mockup
            dl->AddRectFilled(ImVec2(p0.x + 5.0f, p0.y + 15.0f), ImVec2(p0.x + preview_w * 0.30f, p0.y + preview_h - 5.0f), ThemePalette::toU32(preview_panel), 3.0f);
            dl->AddRectFilled(ImVec2(p0.x + preview_w * 0.34f, p0.y + 15.0f), ImVec2(p0.x + preview_w - 5.0f, p0.y + preview_h - 5.0f), ThemePalette::toU32(preview_card), 3.0f);
            dl->AddCircleFilled(ImVec2(p0.x + 12.0f, p0.y + 23.0f), 3.5f, ThemePalette::toU32(pal.accent));
            dl->AddRect(p0, ImVec2(p0.x + preview_w, p0.y + preview_h), ThemePalette::toU32(pal.border), m.radius_control);

            if (selected) {
                const float badge_r = 8.0f;
                const ImVec2 bc(p0.x + preview_w - 13.0f, p0.y + 13.0f);
                dl->AddCircleFilled(bc, badge_r, ThemePalette::toU32(pal.accent));
                dl->AddCircle(bc, badge_r, ThemePalette::toU32(pal.accent_text), 16, 1.2f);
            }

            ImGui::Dummy(ImVec2(preview_w, preview_h + 6.0f));
            ImGui::PushFont(theme.fontPanelTitle());
            ImGui::TextColored(pal.text_primary, "%s", i18n.tr(card.title_key).c_str());
            ImGui::PopFont();
            ImGui::PushFont(theme.fontCaption());
            ImGui::TextColored(pal.text_secondary, "%s", i18n.tr(card.subtitle_key).c_str());
            ImGui::PopFont();

            if (ImGui::IsWindowHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                s.theme = card.id;
                theme.setThemeMode(s.theme);
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(2);
        ImGui::PopID();
    }

    ImGui::Dummy(ImVec2(0.0f, m.sp_8));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0.0f, m.sp_8));

    // 5 Equal-Width Rounded Accent Swatch Cards
    ImGui::PushFont(theme.fontPanelTitle());
    ImGui::TextUnformatted(i18n.tr("settings.appearance.accent").c_str());
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0.0f, 2.0f));

    const float first_btn_x = ImGui::GetCursorPosX();
    const float accent_btn_w = std::max(76.0f, (ImGui::GetContentRegionAvail().x - 4.0f * m.sp_8) / 5.0f);
    const float accent_btn_h = std::max(38.0f, m.control_h + 4.0f);
    for (size_t i = 0; i < kAccentOptions.size(); ++i) {
        if (i > 0) {
            ImGui::SameLine(0.0f, m.sp_8);
        }
        const auto& opt = kAccentOptions[i];
        const bool selected = (s.accent == opt.id);
        const ImVec4 sw_col = ThemeManager::parseHexColor(opt.hex, pal.accent);

        ImGui::PushID(opt.id);
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        ImGui::PushStyleColor(ImGuiCol_Button, selected ? pal.bg_elevated : pal.bg_card);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.bg_control_hover);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.accent_subtle);
        ImGui::PushStyleColor(ImGuiCol_Border, selected ? sw_col : pal.border);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, selected ? 2.0f : 1.0f);
        if (ImGui::Button("##acc_swatch", ImVec2(accent_btn_w, accent_btn_h))) {
            s.accent = opt.id;
            theme.setAccent(s.accent);
        }
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(4);

        // Draw crisp color dot + centered label inside swatch card
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const std::string lbl = i18n.tr(opt.tr_key);
        const ImVec2 tsz = ImGui::CalcTextSize(lbl.c_str());
        const float dot_r = 5.5f;
        const float content_w = dot_r * 2.0f + 7.0f + tsz.x;
        const float start_x = p0.x + std::max(8.0f, (accent_btn_w - content_w) * 0.5f);
        const float mid_y = p0.y + accent_btn_h * 0.5f;
        dl->AddCircleFilled(ImVec2(start_x + dot_r, mid_y), dot_r, ThemePalette::toU32(sw_col));
        if (selected) {
            dl->AddCircle(ImVec2(start_x + dot_r, mid_y), dot_r + 2.0f, ThemePalette::toU32(sw_col), 16, 1.2f);
        }
        dl->AddText(
            ImVec2(start_x + dot_r * 2.0f + 7.0f, mid_y - tsz.y * 0.5f),
            ThemePalette::toU32(selected ? pal.text_primary : pal.text_secondary),
            lbl.c_str()
        );
        ImGui::PopID();
    }

    ImGui::PushFont(theme.fontCaption());
    const std::string default_caption = i18n.tr("settings.appearance.accent_brand_default");
    const float cap_w = ImGui::CalcTextSize(default_caption.c_str()).x;
    ImGui::SetCursorPosX(first_btn_x + std::max(0.0f, (accent_btn_w - cap_w) * 0.5f));
    ImGui::TextColored(pal.text_secondary, "%s", default_caption.c_str());
    ImGui::PopFont();

    ImGui::Dummy(ImVec2(0.0f, m.sp_8));

    // Density & Font Scale wrapped in a clean rounded card
    ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_card);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.sp_16, m.sp_12));
    const float density_card_h = std::max(106.0f, line_h * 3.0f + m.sp_32 + 12.0f);
    if (ImGui::BeginChild(
            "##DensityScaleCard",
            ImVec2(0.0f, density_card_h),
            ImGuiChildFlags_Border,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        ImGui::PushFont(theme.fontPanelTitle());
        ImGui::TextUnformatted(i18n.tr("settings.appearance.density_scale").c_str());
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0.0f, 2.0f));

        int density_idx = (theme.density() == UiDensity::Compact) ? 0 : 1;
        if (ImGui::RadioButton((i18n.tr("settings.appearance.density_compact") + "##density").c_str(), &density_idx, 0)) {
            theme.setDensity(UiDensity::Compact);
        }
        ImGui::SameLine(0.0f, m.sp_24);
        if (ImGui::RadioButton((i18n.tr("settings.appearance.density_comfortable") + "##density").c_str(), &density_idx, 1)) {
            theme.setDensity(UiDensity::Comfortable);
        }
        ImGui::SameLine(0.0f, m.sp_16);
        ImGui::PushFont(theme.fontCaption());
        ImGui::TextColored(
            pal.text_secondary,
            "%s",
            is_id ? "(Nyaman direkomendasikan untuk ruang kerja lapang)" : "(Comfortable recommended for studio spacing)"
        );
        ImGui::PopFont();

        ImGui::Dummy(ImVec2(0.0f, 4.0f));
        int scale_pct = static_cast<int>(s.ui_scale * 100.0 + 0.5);
        ImGui::SetNextItemWidth(260.0f);
        if (ImGui::SliderInt((i18n.tr("settings.appearance.ui_scale") + "##fontscale").c_str(), &scale_pct, 90, 120, "%d%%")) {
            s.ui_scale = static_cast<double>(scale_pct) / 100.0;
            theme.setFontScale(static_cast<float>(s.ui_scale));
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

void StudioSettingsModal::renderTab02Language(
    ThemeManager& theme,
    StudioSettings& s,
    LocalizationManager& i18n
) {
    const ThemePalette& pal = theme.palette();

    ImGui::PushFont(theme.fontBold());
    ImGui::TextUnformatted(i18n.tr("settings.general.ui_language").c_str());
    ImGui::PopFont();
    ImGui::Spacing();

    // Quick live ID / EN toggle buttons
    const bool is_id = (s.ui_language == "id");
    const bool is_en = (s.ui_language == "en");

    if (is_id) pushAccentButtonStyle(pal);
    if (ImGui::Button("Bahasa Indonesia (id)##lang_id", ImVec2(200.0f, 34.0f))) {
        s.ui_language = "id";
        (void)i18n.setLanguage("id");
        theme.setLanguage("id");
    }
    if (is_id) popAccentButtonStyle();

    ImGui::SameLine(0.0f, 10.0f);

    if (is_en) pushAccentButtonStyle(pal);
    if (ImGui::Button("English (en)##lang_en", ImVec2(160.0f, 34.0f))) {
        s.ui_language = "en";
        (void)i18n.setLanguage("en");
        theme.setLanguage("en");
    }
    if (is_en) popAccentButtonStyle();

    ImGui::Spacing();

    // Full 13-language dropdown
    int current_lang_idx = 0;
    for (size_t i = 0; i < kLanguages.size(); ++i) {
        if (s.ui_language == kLanguages[i].code) {
            current_lang_idx = static_cast<int>(i);
            break;
        }
    }
    ImGui::SetNextItemWidth(280.0f);
    if (ImGui::BeginCombo(
            (i18n.tr("settings.general.all_languages") + "##all_langs").c_str(),
            kLanguages[static_cast<size_t>(current_lang_idx)].name)) {
        for (size_t i = 0; i < kLanguages.size(); ++i) {
            const bool sel = (static_cast<int>(i) == current_lang_idx);
            if (ImGui::Selectable(kLanguages[i].name, sel)) {
                s.ui_language = kLanguages[i].code;
                (void)i18n.setLanguage(s.ui_language);
                theme.setLanguage(s.ui_language);
            }
            if (sel) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // Independent Report Language
    int rep_idx = 1;
    for (size_t i = 0; i < kLanguages.size(); ++i) {
        if (s.report_language == kLanguages[i].code) {
            rep_idx = static_cast<int>(i);
            break;
        }
    }
    ImGui::SetNextItemWidth(280.0f);
    if (ImGui::BeginCombo(i18n.tr("settings.general.report_language").c_str(), kLanguages[static_cast<size_t>(rep_idx)].name)) {
        for (size_t i = 0; i < kLanguages.size(); ++i) {
            const bool sel = (static_cast<int>(i) == rep_idx);
            if (ImGui::Selectable(kLanguages[i].name, sel)) {
                s.report_language = kLanguages[i].code;
            }
            if (sel) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // Measurement Units (Metric vs Imperial)
    ImGui::PushFont(theme.fontBold());
    ImGui::TextUnformatted(i18n.tr("settings.general.measurement_units").c_str());
    ImGui::PopFont();
    ImGui::Spacing();

    int unit_idx = (s.unit_system == "imperial") ? 1 : 0;
    if (ImGui::RadioButton((i18n.tr("settings.general.unit_metric") + "##unit_metric").c_str(), &unit_idx, 0)) {
        s.unit_system = "metric";
    }
    ImGui::SameLine(0.0f, 16.0f);
    if (ImGui::RadioButton((i18n.tr("settings.general.unit_imperial") + "##unit_imperial").c_str(), &unit_idx, 1)) {
        s.unit_system = "imperial";
    }
    ImGui::TextColored(
        pal.muted,
        "%s: %s | %s",
        i18n.tr("settings.general.units_preview").c_str(),
        LocalizationManager::formatDistance(18.3, s.unitSystemEnum()).c_str(),
        LocalizationManager::formatSpeed(31.5, s.unitSystemEnum()).c_str()
    );
}

void StudioSettingsModal::renderTab03Hardware(
    const ThemeManager& theme,
    StudioSettings& s,
    const LocalizationManager& i18n,
    const HardwareCapabilities& hw,
    const std::function<void()>& on_hardware_settings_changed
) {
    const ThemePalette& pal = theme.palette();
    const UiMetrics& m = theme.metrics();
    const bool is_id = isIndonesianUi(i18n);
    bool changed = false;

    const bool has_gpu_accel = (hw.tier != HardwareTier::Tier0_LegacyCpu && !hw.selected_gpu.is_software);
    const ImVec4 badge_col = has_gpu_accel ? pal.semantic_positive : pal.semantic_transition;
    const std::string gpu_label = hw.selected_gpu.name.empty() ? "CPU Fallback" : hw.selected_gpu.name;
    const bool is_auto_mode =
        (s.tier_override == "auto" && s.decode_backend == "auto" && s.encode_backend == "auto");

    // 1. Beginner-Friendly Top Summary Card ("Status Ringkas Perangkat")
    ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_card);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.sp_16, m.sp_12));
    const float line_h = ImGui::GetTextLineHeightWithSpacing();
    const float summary_h = std::max(114.0f, line_h * 4.0f + m.sp_24 + 10.0f);
    if (ImGui::BeginChild(
            "##HwSummaryCard",
            ImVec2(0.0f, summary_h),
            ImGuiChildFlags_Border,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 win_pos = ImGui::GetWindowPos();
        const ImVec2 win_sz = ImGui::GetWindowSize();
        // Subtle left semantic accent strip
        dl->AddRectFilled(
            ImVec2(win_pos.x, win_pos.y + 8.0f),
            ImVec2(win_pos.x + 4.0f, win_pos.y + win_sz.y - 8.0f),
            ThemePalette::toU32(badge_col),
            2.0f
        );

        const float top_y = ImGui::GetCursorPosY();
        ImGui::PushFont(theme.fontPanelTitle());
        ImGui::TextUnformatted(is_id ? "Status Ringkas Perangkat" : "Device Hardware Summary");
        ImGui::PopFont();

        // Top-right green/amber status pill
        const char* pill_txt = has_gpu_accel
            ? (is_id ? "GPU Akselerasi Aktif" : "GPU Acceleration Ready")
            : (is_id ? "Mode Kompatibilitas CPU" : "CPU Compatibility Mode");
        const float badge_font_px = theme.fontCaption()->FontSize;
        const ImVec2 bsz = theme.fontCaption()->CalcTextSizeA(badge_font_px, FLT_MAX, 0.0f, pill_txt);
        const float pill_w = bsz.x + 18.0f;
        drawStatusBadge(
            dl,
            ImVec2(win_pos.x + win_sz.x - m.sp_16 - pill_w, win_pos.y + top_y - 2.0f),
            pill_txt,
            badge_col,
            badge_col,
            theme.fontCaption(),
            badge_font_px
        );

        ImGui::Dummy(ImVec2(0.0f, 3.0f));
        std::string headline;
        if (has_gpu_accel) {
            if (is_id) {
                headline = std::string(is_auto_mode ? "Mode Otomatis Aktif - " : "Mode Kustom Aktif - ") +
                    "Akselerasi GPU " + gpu_label + " terdeteksi";
            } else {
                headline = std::string(is_auto_mode ? "Automatic Mode Active - " : "Custom Mode Active - ") +
                    "GPU acceleration (" + gpu_label + ") detected";
            }
        } else {
            headline = is_id
                ? "Mode Otomatis Aktif - Dekoder perangkat lunak aman digunakan untuk perangkat ini"
                : "Automatic Mode Active - Safe software pipeline selected for this device";
        }
        ImGui::TextWrapped("%s", headline.c_str());

        ImGui::PushFont(theme.fontCaption());
        ImGui::TextColored(
            pal.text_secondary,
            "%s",
            is_id
                ? "Replaylark secara otomatis memilih dekoder, enkoder, dan proxy video paling stabil agar pemutaran tetap mulus."
                : "Replaylark automatically selects the most stable decoder, encoder, and video proxy settings for smooth playback."
        );
        ImGui::PopFont();
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    ImGui::Dummy(ImVec2(0.0f, m.sp_8));

    // 2. Clean 3-Column Active Profile Summary Row (at-a-glance, non-intimidating)
    const float chip_gap = m.sp_8;
    const float chip_w = std::max(110.0f, (ImGui::GetContentRegionAvail().x - chip_gap * 2.0f) / 3.0f);
    const float chip_h = std::max(60.0f, line_h * 2.0f + m.sp_24);

    auto renderMiniStat = [&](const char* id, const char* label, const std::string& val, const ImVec4& accent_c) {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_card);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.sp_12, m.sp_8));
        if (ImGui::BeginChild(
                id,
                ImVec2(chip_w, chip_h),
                ImGuiChildFlags_Border,
                ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
            ImGui::PushFont(theme.fontCaption());
            ImGui::TextColored(pal.text_secondary, "%s", label);
            ImGui::PopFont();
            ImGui::PushFont(theme.fontPanelTitle());
            ImGui::TextColored(accent_c, "%s", val.c_str());
            ImGui::PopFont();
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    };

    const std::string dec_disp = (s.decode_backend == "auto")
        ? (std::string(is_id ? "Otomatis (" : "Auto (") + hw.defaults.decoder_mode + ")")
        : s.decode_backend;
    const std::string enc_disp = (s.encode_backend == "auto")
        ? (std::string(is_id ? "Otomatis (" : "Auto (") + hw.defaults.encoder_mode + ")")
        : s.encode_backend;
    const std::string proxy_disp = (s.auto_proxy_policy == "never")
        ? (is_id ? "Nonaktif" : "Off")
        : (s.auto_proxy_policy == "always" ? (is_id ? "Selalu 720p" : "Always 720p") : (is_id ? "Otomatis (>1080p)" : "Auto (>1080p)"));

    renderMiniStat("##HwStatDec", is_id ? "Dekode Video" : "Video Decode", dec_disp, pal.text_primary);
    ImGui::SameLine(0.0f, chip_gap);
    renderMiniStat("##HwStatEnc", is_id ? "Enkode Ekspor" : "Export Encode", enc_disp, pal.text_primary);
    ImGui::SameLine(0.0f, chip_gap);
    renderMiniStat("##HwStatProxy", "Auto-Proxy 720p", proxy_disp, pal.accent);

    ImGui::Dummy(ImVec2(0.0f, m.sp_12));

    // 3. Collapsible Advanced Engineering Section (COLLAPSED BY DEFAULT)
    const std::string adv_hdr =
        std::string(icons::kSlidersHorizontal) + "  " +
        (is_id ? "Pengaturan Lanjutan (Untuk Pengguna Mahir)" : "Advanced Settings (Power Users)") +
        "##hw_adv";
    ImGui::PushStyleColor(ImGuiCol_Header, pal.bg_card);
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, pal.bg_elevated);
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, pal.accent_subtle);
    const bool adv_open = ImGui::CollapsingHeader(adv_hdr.c_str());
    ImGui::PopStyleColor(3);

    if (adv_open) {
        ImGui::Dummy(ImVec2(0.0f, m.sp_4));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_card);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.sp_16, m.sp_12));
        if (ImGui::BeginChild(
                "##HwAdvancedBox",
                ImVec2(0.0f, 232.0f),
                ImGuiChildFlags_Border,
                ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
            static constexpr const char* kTiers[] = {"auto", "tier0", "tier1", "tier2"};
            const std::string t0 = i18n.tr("settings.hardware.tier_auto");
            const std::string t1 = i18n.tr("settings.hardware.tier_0");
            const std::string t2 = i18n.tr("settings.hardware.tier_1");
            const std::string t3 = i18n.tr("settings.hardware.tier_2");
            const char* tier_labels[4] = {t0.c_str(), t1.c_str(), t2.c_str(), t3.c_str()};
            int tier_idx = 0;
            for (int i = 0; i < 4; ++i) {
                if (s.tier_override == kTiers[i]) tier_idx = i;
            }
            ImGui::SetNextItemWidth(280.0f);
            if (ImGui::Combo((i18n.tr("settings.hardware.tier_override") + "##tier").c_str(), &tier_idx, tier_labels, 4)) {
                s.tier_override = kTiers[tier_idx];
                changed = true;
            }

            static constexpr const char* kDecoderVals[] = {"auto", "d3d11va", "dxva2", "sw"};
            const std::string d0 = i18n.tr("settings.hardware.dec_auto");
            const std::string d3 = i18n.tr("settings.hardware.dec_sw");
            const char* dec_labels[4] = {d0.c_str(), "D3D11VA", "DXVA2", d3.c_str()};
            int dec_idx = 0;
            for (int i = 0; i < 4; ++i) {
                if (s.decode_backend == kDecoderVals[i]) dec_idx = i;
            }
            ImGui::SetNextItemWidth(280.0f);
            if (ImGui::Combo((i18n.tr("settings.hardware.decode_backend") + "##dec").c_str(), &dec_idx, dec_labels, 4)) {
                s.decode_backend = kDecoderVals[dec_idx];
                changed = true;
            }

            // Strictly LGPL encoders only (no GPL libx264).
            static constexpr const char* kEncoderVals[] = {"auto", "nvenc", "amf", "qsv", "openh264"};
            const std::string e0 = i18n.tr("settings.hardware.enc_auto");
            const std::string e4 = i18n.tr("settings.hardware.enc_sw");
            const char* enc_labels[5] = {e0.c_str(), "NVENC (NVIDIA)", "AMF (AMD)", "QSV (Intel)", e4.c_str()};
            int enc_idx = 0;
            for (int i = 0; i < 5; ++i) {
                if (s.encode_backend == kEncoderVals[i]) enc_idx = i;
            }
            ImGui::SetNextItemWidth(280.0f);
            if (ImGui::Combo((i18n.tr("settings.hardware.encode_backend") + "##enc").c_str(), &enc_idx, enc_labels, 5)) {
                s.encode_backend = kEncoderVals[enc_idx];
                changed = true;
            }

            ImGui::SetNextItemWidth(280.0f);
            if (ImGui::SliderInt((i18n.tr("settings.hardware.ring_buffer_frames") + "##ring").c_str(), &s.ring_buffer_frames, 12, 32)) {
                changed = true;
            }
            const double est_1080p_mb = static_cast<double>(s.ring_buffer_frames) * 3.11;
            ImGui::SameLine(0.0f, m.sp_8);
            ImGui::PushFont(theme.fontCaption());
            ImGui::TextColored(pal.text_secondary, "~%.0f MB (1080p)", est_1080p_mb);
            ImGui::PopFont();

            static constexpr const char* kProxyVals[] = {"never", "gt_1080p_or_hevc", "always"};
            const std::string p0 = i18n.tr("settings.hardware.proxy_never");
            const std::string p1 = i18n.tr("settings.hardware.proxy_recommended");
            const std::string p2 = i18n.tr("settings.hardware.proxy_always");
            const char* proxy_labels[3] = {p0.c_str(), p1.c_str(), p2.c_str()};
            int proxy_idx = 1;
            for (int i = 0; i < 3; ++i) {
                if (s.auto_proxy_policy == kProxyVals[i]) proxy_idx = i;
            }
            ImGui::SetNextItemWidth(280.0f);
            if (ImGui::Combo((i18n.tr("settings.hardware.proxy_policy") + "##proxypol").c_str(), &proxy_idx, proxy_labels, 3)) {
                s.auto_proxy_policy = kProxyVals[proxy_idx];
                s.auto_proxy_enabled = (proxy_idx != 0);
                changed = true;
            }

            ImGui::PushFont(theme.fontCaption());
            ImGui::TextColored(
                pal.text_secondary,
                "%s %d: %s, %d %s",
                i18n.tr("settings.hardware.recommended_note").c_str(),
                static_cast<int>(hw.tier),
                hw.defaults.decoder_mode.c_str(),
                hw.defaults.ring_buffer_frames,
                i18n.tr("settings.hardware.frames_unit").c_str()
            );
            ImGui::PopFont();
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    }

    if (changed && on_hardware_settings_changed) {
        on_hardware_settings_changed();
    }
}

void StudioSettingsModal::renderTab04Vision(
    const ThemeManager& theme,
    StudioSettings& s,
    const LocalizationManager& i18n,
    const HardwareCapabilities& hw,
    const PortablePaths& paths,
    const std::function<void()>& on_vision_settings_changed,
    const std::function<void()>& on_unload_ai_models
) {
    const ThemePalette& pal = theme.palette();
    const UiMetrics& m = theme.metrics();
    const bool is_id = isIndonesianUi(i18n);
    bool vision_changed = false;

    ImGui::PushFont(theme.fontPanelTitle());
    ImGui::TextUnformatted(i18n.tr("settings.tracking.title").c_str());
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0.0f, 2.0f));

    // 1. Default Player Tracker
    const std::string lbl_csrt = i18n.tr("settings.tracking.tracker_csrt");
    const std::string lbl_kcf = i18n.tr("settings.tracking.tracker_kcf");
    const std::string lbl_onnx = i18n.tr("settings.tracking.tracker_onnx_phase7");
    const char* tracker_labels[3] = {lbl_csrt.c_str(), lbl_kcf.c_str(), lbl_onnx.c_str()};
    static constexpr const char* kTrackerVals[3] = {"classical_csrt", "classical_kcf", "directml_onnx"};

    int tracker_idx = 1;
    for (int i = 0; i < 3; ++i) {
        if (s.default_tracker_algo == kTrackerVals[i]) {
            tracker_idx = i;
        }
    }
    ImGui::SetNextItemWidth(340.0f);
    if (ImGui::Combo(
            (i18n.tr("settings.tracking.default_tracker") + "##DefTracker").c_str(),
            &tracker_idx,
            tracker_labels,
            3)) {
        s.default_tracker_algo = kTrackerVals[tracker_idx];
        s.default_backend = (tracker_idx == 2) ? "directml_onnx" : "classical_opencv";
        s.enable_directml_onnx = (tracker_idx == 2);
        vision_changed = true;
    }

    ImGui::PushFont(theme.fontCaption());
    if (tracker_idx == 2) {
        ImGui::TextColored(pal.warning, "%s", i18n.tr("settings.tracking.active_onnx_note").c_str());
    } else {
        ImGui::TextColored(pal.positive, "%s", i18n.tr("settings.tracking.active_classical_note").c_str());
    }
    ImGui::PopFont();

    ImGui::Dummy(ImVec2(0.0f, m.sp_4));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0.0f, m.sp_4));

    // 2. Optional ONNX AI Model Manager (generous height, zero stray scrollbars, crisp status pills)
    ImGui::PushFont(theme.fontPanelTitle());
    ImGui::TextUnformatted(i18n.tr("settings.tracking.model_manager_title").c_str());
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0.0f, 2.0f));

    const std::filesystem::path models_dir = paths.modelsDir();
    const float line_h = ImGui::GetTextLineHeightWithSpacing();
    const float model_card_h = std::max(84.0f, line_h * 3.0f + m.sp_24);

    auto renderModelStatusCard = [&](
        const char* card_id,
        const std::string& title,
        const char* filename,
        const std::string& purpose,
        const std::filesystem::path& path
    ) {
        std::error_code ec;
        const bool exists = std::filesystem::exists(path, ec) && !ec &&
                            std::filesystem::is_regular_file(path, ec) && !ec;
        const uintmax_t bytes = exists ? std::filesystem::file_size(path, ec) : 0;
        const bool valid = exists && bytes >= 64;

        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_card);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.sp_16, m.sp_12));
        if (ImGui::BeginChild(
                card_id,
                ImVec2(0.0f, model_card_h),
                ImGuiChildFlags_Border,
                ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 wpos = ImGui::GetWindowPos();
            const ImVec2 wsz = ImGui::GetWindowSize();
            const float row_y = ImGui::GetCursorPosY();

            ImGui::PushFont(theme.fontPanelTitle());
            ImGui::TextColored(pal.text_primary, "%s", title.c_str());
            ImGui::PopFont();

            const char* pill_lbl = valid
                ? (is_id ? "Siap" : "Ready")
                : (is_id ? "Belum Terpasang" : "Not Installed");
            const ImVec4 pill_tint = valid ? pal.semantic_positive : pal.text_secondary;
            const float cap_px = theme.fontCaption()->FontSize;
            const ImVec2 tsz = theme.fontCaption()->CalcTextSizeA(cap_px, FLT_MAX, 0.0f, pill_lbl);
            drawStatusBadge(
                dl,
                ImVec2(wpos.x + wsz.x - m.sp_16 - (tsz.x + 18.0f), wpos.y + row_y - 2.0f),
                pill_lbl,
                pill_tint,
                valid ? pal.semantic_positive : pal.text_secondary,
                theme.fontCaption(),
                cap_px
            );

            // Subtle filename + file size subtitle
            char sub_buf[160] = {};
            if (valid) {
                std::snprintf(
                    sub_buf,
                    sizeof(sub_buf),
                    "%s - %.1f MB",
                    filename,
                    static_cast<double>(bytes) / (1024.0 * 1024.0)
                );
            } else {
                std::snprintf(
                    sub_buf,
                    sizeof(sub_buf),
                    "%s - %s",
                    filename,
                    is_id ? "Opsional (mode pelacakan klasik tetap aktif)" : "Optional (classical tracking remains active)"
                );
            }
            ImGui::PushFont(theme.fontCaption());
            ImGui::TextColored(pal.accent, "%s", sub_buf);
            ImGui::TextColored(pal.text_secondary, "%s", purpose.c_str());
            ImGui::PopFont();
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    };

    const std::filesystem::path yolo_path = !s.custom_yolo_model_path.empty()
        ? std::filesystem::path(PortablePaths::utf8ToWide(s.custom_yolo_model_path))
        : (models_dir / L"yolo11n_football.onnx");
    const std::filesystem::path pitch_kp_path = models_dir / L"pitch_keypoints_lite.onnx";

    renderModelStatusCard(
        "##ModelCardYolo",
        is_id ? "Pelacak Pemain & Bola AI" : "AI Player & Ball Tracker",
        "yolo11n_football.onnx",
        i18n.tr("settings.tracking.model_yolo_desc"),
        yolo_path
    );
    ImGui::Dummy(ImVec2(0.0f, m.sp_4));
    renderModelStatusCard(
        "##ModelCardPitchKp",
        is_id ? "Deteksi Garis Lapangan AI" : "AI Pitch Line Detector",
        "pitch_keypoints_lite.onnx",
        i18n.tr("settings.tracking.model_pitch_desc"),
        pitch_kp_path
    );

    ImGui::Dummy(ImVec2(0.0f, m.sp_4));
    // Aligned single-row action buttons
    const float act_w = std::max(120.0f, (ImGui::GetContentRegionAvail().x - 2.0f * m.sp_8) / 3.0f);
    if (ImGui::Button((std::string(icons::kUpload) + "  " + i18n.tr("settings.tracking.import_onnx_btn") + "##ImpOnnx").c_str(), ImVec2(act_w, m.control_h))) {
        const std::filesystem::path chosen = browseLocalOnnxFile();
        if (!chosen.empty()) {
            const auto imp_res = importOnnxModelAtomically(chosen, models_dir);
            if (imp_res.ok()) {
                const std::string fname = PortablePaths::wideToUtf8(imp_res.value().filename().wstring());
                if (fname != "yolo11n_football.onnx" && fname != "pitch_keypoints_lite.onnx") {
                    s.custom_yolo_model_path = PortablePaths::wideToUtf8(imp_res.value().wstring());
                }
                vision_status_note_ = i18n.tr("settings.tracking.import_onnx_success") + " (" + fname + ")";
                vision_changed = true;
            } else {
                vision_status_note_ = i18n.tr("settings.tracking.import_onnx_failed") + ": " + imp_res.error().message;
            }
        }
    }
    ImGui::SameLine(0.0f, m.sp_8);
    if (ImGui::Button((std::string(icons::kFolderOpen) + "  " + i18n.tr("settings.tracking.open_models_folder") + "##OpenModDir").c_str(), ImVec2(act_w, m.control_h))) {
        openFolderInExplorer(models_dir);
    }
    ImGui::SameLine(0.0f, m.sp_8);
    if (ImGui::Button((std::string(icons::kTrash2) + "  " + i18n.tr("settings.tracking.unload_ai_models") + "##UnloadAi").c_str(), ImVec2(act_w, m.control_h))) {
        if (on_unload_ai_models) {
            on_unload_ai_models();
        }
        vision_status_note_ = i18n.tr("settings.tracking.unload_ai_done");
    }

    ImGui::Dummy(ImVec2(0.0f, m.sp_4));
    const std::string ep_auto = i18n.tr("settings.tracking.provider_auto_dml");
    const std::string ep_cpu = i18n.tr("settings.tracking.provider_cpu_only");
    const char* ep_labels[2] = {ep_auto.c_str(), ep_cpu.c_str()};
    int ep_idx = (s.onnx_execution_provider == "cpu_only") ? 1 : 0;
    ImGui::SetNextItemWidth(280.0f);
    if (ImGui::Combo(
            (i18n.tr("settings.tracking.execution_provider") + "##OnnxEp").c_str(),
            &ep_idx,
            ep_labels,
            2)) {
        s.onnx_execution_provider = (ep_idx == 1) ? "cpu_only" : "auto_dml";
        vision_changed = true;
    }

    if (!vision_status_note_.empty()) {
        ImGui::TextColored(pal.positive, "%s", vision_status_note_.c_str());
    }

    ImGui::Dummy(ImVec2(0.0f, m.sp_4));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0.0f, m.sp_4));

    // 3. Default Pitch Blueprint & Turf Keying
    const std::string lbl_fifa = i18n.tr("telestration.pitch_fifa");
    const std::string lbl_futsal = i18n.tr("telestration.pitch_futsal");
    const char* pitch_labels[2] = {lbl_fifa.c_str(), lbl_futsal.c_str()};
    static constexpr const char* kPitchVals[2] = {"fifa_105x68", "futsal_40x20"};

    int pitch_idx = (s.default_pitch_blueprint == "futsal_40x20") ? 1 : 0;
    ImGui::SetNextItemWidth(280.0f);
    if (ImGui::Combo(
            (i18n.tr("settings.tracking.default_pitch_blueprint") + "##DefPitch").c_str(),
            &pitch_idx,
            pitch_labels,
            2)) {
        s.default_pitch_blueprint = kPitchVals[pitch_idx];
    }

    ImGui::Checkbox(
        (i18n.tr("settings.tracking.default_turf_keying") + "##DefTurfKey").c_str(),
        &s.default_turf_keying
    );
    ImGui::PushFont(theme.fontCaption());
    ImGui::TextColored(
        (hw.tier == HardwareTier::Tier0_LegacyCpu && s.default_turf_keying) ? pal.warning : pal.muted,
        "%s (%s %d)",
        i18n.tr("settings.tracking.turf_tier0_note").c_str(),
        i18n.tr("settings.tracking.detected_tier_label").c_str(),
        static_cast<int>(hw.tier)
    );
    ImGui::TextColored(pal.muted, "%s: %s", i18n.tr("settings.tracking.models_path").c_str(), s.models_dir_rel.c_str());
    ImGui::PopFont();

    if (vision_changed && on_vision_settings_changed) {
        on_vision_settings_changed();
    }
}

void StudioSettingsModal::renderTab05Shortcuts(
    const ThemeManager& theme,
    SettingsManager& settings_mgr,
    const LocalizationManager& i18n,
    const PortablePaths& paths,
    CodingBoardModel* coding_board,
    HotkeyRouter* hotkey_router,
    ProjectDatabase* project_db
) {
    const ThemePalette& pal = theme.palette();
    StudioSettings& s = settings_mgr.mutableSettings();

    // Board template import/export & Reset Default Hotkeys toolbar.
    if (ImGui::Button((i18n.tr("tagging.shortcuts_import_board") + "##s05_imp").c_str(), ImVec2(0.0f, 26.0f))) {
        wchar_t file_buf[1024] = {};
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.lpstrFilter = L"Coding Board JSON (*.json)\0*.json\0All Files (*.*)\0*.*\0";
        ofn.lpstrFile = file_buf;
        ofn.nMaxFile = static_cast<DWORD>(std::size(file_buf));
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (::GetOpenFileNameW(&ofn) != FALSE && coding_board != nullptr) {
            const auto res = coding_board->loadTemplateFromFile(std::filesystem::path(file_buf));
            if (res.ok()) {
                if (project_db != nullptr && project_db->isOpen()) {
                    (void)coding_board->saveToDatabase(*project_db, true);
                }
                shortcuts_status_note_ = coding_board->name() + " " + i18n.tr("settings.shortcuts.board_loaded_suffix");
            } else {
                shortcuts_status_note_ = res.error().message;
            }
        }
    }
    ImGui::SameLine(0.0f, 8.0f);
    if (ImGui::Button((i18n.tr("tagging.shortcuts_export_board") + "##s05_exp").c_str(), ImVec2(0.0f, 26.0f))) {
        if (coding_board != nullptr) {
            const std::wstring default_name = PortablePaths::sanitizeNtfsFilename(
                PortablePaths::utf8ToWide(
                    (coding_board->name().empty() ? "Coding_Board" : coding_board->name()) + ".json"
                )
            );
            wchar_t file_buf[1024] = {};
            const size_t n = std::min(default_name.size(), std::size(file_buf) - 1);
            std::wmemcpy(file_buf, default_name.data(), n);
            file_buf[n] = L'\0';

            OPENFILENAMEW ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.lpstrFilter = L"Coding Board JSON (*.json)\0*.json\0All Files (*.*)\0*.*\0";
            ofn.lpstrFile = file_buf;
            ofn.nMaxFile = static_cast<DWORD>(std::size(file_buf));
            ofn.lpstrDefExt = L"json";
            ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            if (::GetSaveFileNameW(&ofn) != FALSE) {
                const auto res = CodingBoardSerializer::exportToFile(
                    coding_board->toBoardData(true),
                    std::filesystem::path(file_buf)
                );
                shortcuts_status_note_ = res.ok()
                    ? i18n.tr("tagging.export_success")
                    : res.error().message;
            }
        }
    }
    ImGui::SameLine(0.0f, 8.0f);
    if (ImGui::Button((i18n.tr("tagging.shortcuts_reset_hotkeys") + "##s05_rst").c_str(), ImVec2(0.0f, 26.0f))) {
        StudioSettings def;
        s.bindings = def.bindings;
        if (hotkey_router != nullptr) {
            hotkey_router->loadOverridesFromSettings(settings_mgr);
        }
        rebinding_button_id_.clear();
        shortcuts_status_note_ = i18n.tr("settings.shortcuts.hotkeys_reset_done");
    }

    if (!shortcuts_status_note_.empty()) {
        ImGui::TextColored(pal.positive, "%s", shortcuts_status_note_.c_str());
    }

    ImGui::Spacing();

    // 1. Transport & Global Shortcuts (reserved core keys).
    ImGui::PushFont(theme.fontBold());
    ImGui::TextUnformatted(i18n.tr("tagging.shortcuts_transport_header").c_str());
    ImGui::PopFont();
    ImGui::Spacing();

    struct CoreShortcut {
        const char* tr_key;
        const char* key;
    };
    static constexpr std::array<CoreShortcut, 8> kCoreShortcuts = {{
        {"toolbar.play_pause",      "Space"},
        {"transport.step_back",     "Left"},
        {"transport.step_forward",  "Right"},
        {"transport.jump_back_5s",  "J"},
        {"transport.jump_forward_5s","L"},
        {"menus.edit_undo",         "Ctrl+Z"},
        {"menus.edit_redo",         "Ctrl+Y"},
        {"menus.file_save_project", "Ctrl+S"}
    }};

    if (ImGui::BeginTable("##CoreShortcutsTable", 2, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn(i18n.tr("settings.shortcuts.col_action").c_str(), ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn(i18n.tr("settings.shortcuts.col_key").c_str(), ImGuiTableColumnFlags_WidthFixed, 120.0f);
        ImGui::TableHeadersRow();
        for (const auto& cs : kCoreShortcuts) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(i18n.tr(cs.tr_key).c_str());
            ImGui::TableNextColumn();
            ImGui::PushFont(theme.fontMono());
            ImGui::TextColored(pal.accent, "%s", cs.key);
            ImGui::PopFont();
        }
        ImGui::EndTable();
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // 2. Active Coding Board Buttons (click-to-rebind + live HotkeyRouter conflict warnings).
    ImGui::PushFont(theme.fontBold());
    ImGui::TextUnformatted(i18n.tr("tagging.shortcuts_board_header").c_str());
    ImGui::PopFont();
    ImGui::Spacing();

    if (coding_board == nullptr || hotkey_router == nullptr) {
        ImGui::TextColored(pal.muted, "%s", paths.assetsDir().empty() ? "" : i18n.tr("settings.shortcuts.board_unavailable").c_str());
        return;
    }

    // Listen for next key press when click-to-rebind is active.
    if (!rebinding_button_id_.empty()) {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            rebinding_button_id_.clear();
        } else {
            std::string captured;
            if (ImGui::IsKeyPressed(ImGuiKey_Space, false)) captured = "Space";
            else if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, false)) captured = "Left";
            else if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, false)) captured = "Right";
            for (int k = 0; k < 26 && captured.empty(); ++k) {
                if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(ImGuiKey_A + k), false)) {
                    captured = std::string(1, static_cast<char>('A' + k));
                }
            }
            for (int d = 0; d < 10 && captured.empty(); ++d) {
                if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(ImGuiKey_0 + d), false)) {
                    captured = std::string(1, static_cast<char>('0' + d));
                }
            }
            if (!captured.empty()) {
                hotkey_router->setButtonHotkeyOverride(rebinding_button_id_, captured);
                hotkey_router->saveOverridesToSettings(settings_mgr);
                rebinding_button_id_.clear();
            }
        }
    }

    // Live conflict banner.
    const auto conflicts = hotkey_router->validateBoardBindings(*coding_board);
    for (const auto& c : conflicts) {
        ImGui::TextColored(pal.warning, "%s: %s", i18n.tr("tagging.hotkey_conflict").c_str(), c.message.c_str());
    }

    if (ImGui::BeginTable("##BoardShortcutsTable", 4,
                          ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                          ImVec2(0.0f, 180.0f))) {
        ImGui::TableSetupColumn(i18n.tr("settings.shortcuts.col_event").c_str(), ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn(i18n.tr("settings.shortcuts.col_phase").c_str(), ImGuiTableColumnFlags_WidthFixed, 100.0f);
        ImGui::TableSetupColumn(i18n.tr("settings.shortcuts.col_hotkey").c_str(), ImGuiTableColumnFlags_WidthFixed, 72.0f);
        ImGui::TableSetupColumn(i18n.tr("settings.shortcuts.col_bind").c_str(), ImGuiTableColumnFlags_WidthFixed, 96.0f);
        ImGui::TableHeadersRow();

        for (const auto& btn : coding_board->buttons()) {
            ImGui::PushID(btn.id.c_str());
            const std::string eff = hotkey_router->effectiveHotkeyForButton(btn);
            const auto conf = hotkey_router->checkBindingConflict(*coding_board, eff, btn.id);

            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(btn.label.c_str());

            ImGui::TableNextColumn();
            ImGui::TextColored(pal.muted, "%s", btn.group_name.c_str());

            ImGui::TableNextColumn();
            ImGui::PushFont(theme.fontMono());
            ImGui::TextColored(conf.has_value() ? pal.warning : pal.accent, "%s",
                               eff.empty() ? "-" : eff.c_str());
            ImGui::PopFont();

            ImGui::TableNextColumn();
            const bool listening = (rebinding_button_id_ == btn.id);
            if (listening) pushAccentButtonStyle(pal);
            const std::string btn_lbl =
                (listening ? i18n.tr("tagging.shortcuts_press_key")
                           : i18n.tr("tagging.shortcuts_click_rebind")) + "##rebind";
            if (ImGui::SmallButton(btn_lbl.c_str())) {
                rebinding_button_id_ = listening ? "" : btn.id;
            }
            if (listening) popAccentButtonStyle();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

void StudioSettingsModal::renderTab06Storage(
    const ThemeManager& theme,
    StudioSettings& s,
    const LocalizationManager& i18n,
    const PortablePaths& paths,
    const std::filesystem::path& active_proxy_path,
    const std::function<void()>& on_test_dual_screen,
    bool is_dual_screen_open,
    const std::string& dual_screen_status,
    const std::function<void(const std::string&)>& on_toast
) {
    const ThemePalette& pal = theme.palette();
    const UiMetrics& m = theme.metrics();
    const bool is_id = isIndonesianUi(i18n);

    if (cache_size_dirty_) {
        cached_disk_bytes_ = PortablePaths::computeDirectorySizeBytes(paths.cacheDir());
        cache_size_dirty_ = false;
    }

    const double used_mb = static_cast<double>(cached_disk_bytes_) / (1024.0 * 1024.0);
    const double max_mb = std::max(1024.0, s.max_cache_gb * 1024.0);
    const float fill_frac = static_cast<float>(std::clamp(used_mb / max_mb, 0.0, 1.0));

    // 1. Storage & Disk Cache Card
    ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_card);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.sp_16, m.sp_12));
    if (ImGui::BeginChild(
            "##StorageOverviewCard",
            ImVec2(0.0f, 242.0f),
            ImGuiChildFlags_Border,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 wpos = ImGui::GetWindowPos();
        const ImVec2 wsz = ImGui::GetWindowSize();
        const float top_y = ImGui::GetCursorPosY();

        ImGui::PushFont(theme.fontPanelTitle());
        ImGui::TextUnformatted(i18n.tr("settings.media.storage_section_title").c_str());
        ImGui::PopFont();

        const char* mode_badge = paths.isPortable()
            ? (is_id ? "Mode Portabel" : "Portable Mode")
            : (is_id ? "Mode AppData" : "AppData Mode");
        const float cap_px = theme.fontCaption()->FontSize;
        const ImVec2 bsz = theme.fontCaption()->CalcTextSizeA(cap_px, FLT_MAX, 0.0f, mode_badge);
        drawStatusBadge(
            dl,
            ImVec2(wpos.x + wsz.x - m.sp_16 - (bsz.x + 18.0f), wpos.y + top_y - 2.0f),
            mode_badge,
            pal.accent,
            pal.accent,
            theme.fontCaption(),
            cap_px
        );

        ImGui::Dummy(ImVec2(0.0f, 2.0f));
        ImGui::PushFont(theme.fontCaption());
        ImGui::TextColored(pal.text_secondary, "%s: %s", i18n.tr("settings.media.data_dir").c_str(),
                           shortenMiddlePath(PortablePaths::wideToUtf8(paths.dataDir().wstring()), 64).c_str());
        ImGui::TextColored(pal.text_secondary, "%s: %s", i18n.tr("settings.media.cache_dir").c_str(),
                           shortenMiddlePath(PortablePaths::wideToUtf8(paths.cacheDir().wstring()), 64).c_str());
        ImGui::TextColored(pal.text_secondary, "%s: %s", i18n.tr("settings.media.logs_dir").c_str(),
                           shortenMiddlePath(PortablePaths::wideToUtf8(paths.logsDir().wstring()), 64).c_str());
        ImGui::PopFont();

        ImGui::Dummy(ImVec2(0.0f, m.sp_8));

        // Disk cache usage readout + rounded vector progress bar
        char usage_buf[128] = {};
        std::snprintf(
            usage_buf,
            sizeof(usage_buf),
            "%s: %.1f MB / %.0f GB (%.1f%%)",
            i18n.tr("settings.media.disk_cache_usage").c_str(),
            used_mb,
            s.max_cache_gb,
            fill_frac * 100.0f
        );
        ImGui::TextColored(pal.text_primary, "%s", usage_buf);

        const float bar_w = std::max(120.0f, ImGui::GetContentRegionAvail().x);
        const float bar_h = 10.0f;
        const ImVec2 bp0 = ImGui::GetCursorScreenPos();
        const ImVec2 bp1(bp0.x + bar_w, bp0.y + bar_h);
        dl->AddRectFilled(bp0, bp1, ThemePalette::toU32(pal.bg_app), 5.0f);
        const float active_w = (used_mb > 0.05) ? std::max(8.0f, bar_w * fill_frac) : 0.0f;
        if (active_w > 0.0f) {
            const ImVec4 bar_col = (fill_frac > 0.85f) ? pal.semantic_negative
                : (fill_frac > 0.65f ? pal.semantic_transition : pal.accent);
            dl->AddRectFilled(bp0, ImVec2(bp0.x + active_w, bp1.y), ThemePalette::toU32(bar_col), 5.0f);
        }
        dl->AddRect(bp0, bp1, ThemePalette::toU32(pal.border), 5.0f, 0, 1.0f);
        ImGui::Dummy(ImVec2(bar_w, bar_h + 6.0f));

        float max_gb = static_cast<float>(s.max_cache_gb);
        ImGui::SetNextItemWidth(220.0f);
        if (ImGui::SliderFloat((i18n.tr("settings.media.max_cache_budget") + "##max_cache").c_str(), &max_gb, 1.0f, 100.0f, "%.0f GB")) {
            s.max_cache_gb = static_cast<double>(max_gb);
        }

        ImGui::Dummy(ImVec2(0.0f, 2.0f));
        if (ImGui::Button((std::string(icons::kTrash2) + "  " + i18n.tr("settings.media.clear_proxy_cache") + "##ClearProxyCacheBtn").c_str(), ImVec2(0.0f, m.control_h))) {
            const uint64_t freed = PortablePaths::clearCacheDirectory(paths.cacheDir(), active_proxy_path);
            cached_disk_bytes_ = PortablePaths::computeDirectorySizeBytes(paths.cacheDir());
            const double freed_mb = static_cast<double>(freed) / (1024.0 * 1024.0);
            char msg[160] = {};
            if (is_id) {
                std::snprintf(msg, sizeof(msg), "Cache berhasil dibersihkan - %.1f MB dilepas", freed_mb);
            } else {
                std::snprintf(msg, sizeof(msg), "Cache cleared - %.1f MB freed", freed_mb);
            }
            cache_status_note_ = msg;
            if (on_toast) {
                on_toast(msg);
            }
        }
        if (!cache_status_note_.empty()) {
            ImGui::SameLine(0.0f, m.sp_12);
            ImGui::TextColored(pal.positive, "%s", cache_status_note_.c_str());
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    ImGui::Dummy(ImVec2(0.0f, m.sp_12));

    // 2. Dual-Screen & App Instance Card
    ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_card);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.sp_16, m.sp_12));
    if (ImGui::BeginChild(
            "##DualScreenCard",
            ImVec2(0.0f, 186.0f),
            ImGuiChildFlags_Border,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        ImGui::PushFont(theme.fontPanelTitle());
        ImGui::TextUnformatted(i18n.tr("dual_screen.section_title").c_str());
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0.0f, 2.0f));

        ImGui::Checkbox((i18n.tr("settings.general.single_instance") + "##single_inst").c_str(), &s.single_instance);

        const auto monitors = render::DualScreenPresenter::enumerateMonitors();
        if (!monitors.empty()) {
            if (s.dual_screen_monitor_index < 0 ||
                s.dual_screen_monitor_index >= static_cast<int>(monitors.size())) {
                s.dual_screen_monitor_index = (monitors.size() >= 2) ? 1 : 0;
            }
            std::vector<std::string> mon_labels;
            mon_labels.reserve(monitors.size());
            for (const auto& mon : monitors) {
                std::string lbl = "Monitor " + std::to_string(mon.index + 1) + ": " + mon.name +
                    " (" + std::to_string(mon.width) + "x" + std::to_string(mon.height) + ")";
                if (mon.is_primary) {
                    lbl += " [Primary]";
                }
                mon_labels.push_back(std::move(lbl));
            }
            ImGui::SetNextItemWidth(380.0f);
            const std::string combo_lbl = i18n.tr("dual_screen.target_monitor") + "##dual_mon_combo";
            if (ImGui::BeginCombo(
                    combo_lbl.c_str(),
                    mon_labels[static_cast<size_t>(s.dual_screen_monitor_index)].c_str())) {
                for (int i = 0; i < static_cast<int>(mon_labels.size()); ++i) {
                    const bool sel = (s.dual_screen_monitor_index == i);
                    if (ImGui::Selectable(mon_labels[static_cast<size_t>(i)].c_str(), sel)) {
                        s.dual_screen_monitor_index = i;
                    }
                    if (sel) {
                        ImGui::SetItemDefaultFocus();
                    }
                }
                ImGui::EndCombo();
            }
        } else {
            ImGui::SetNextItemWidth(160.0f);
            ImGui::InputInt((i18n.tr("dual_screen.monitor_index_label") + "##dual_idx").c_str(), &s.dual_screen_monitor_index);
            if (s.dual_screen_monitor_index < 0) {
                s.dual_screen_monitor_index = 0;
            }
        }

        ImGui::Checkbox(
            (i18n.tr("dual_screen.borderless_fullscreen") + "##dual_borderless").c_str(),
            &s.dual_screen_borderless
        );

        if (is_dual_screen_open) {
            pushAccentButtonStyle(pal);
        }
        const std::string test_lbl = is_dual_screen_open
            ? (std::string(icons::kMonitor) + "  " + i18n.tr("dual_screen.close_window") + "##dual_test_btn")
            : (std::string(icons::kMonitor) + "  " + i18n.tr("dual_screen.test_window") + "##dual_test_btn");
        if (ImGui::Button(test_lbl.c_str(), ImVec2(0.0f, m.control_h))) {
            if (on_test_dual_screen) {
                on_test_dual_screen();
            }
        }
        if (is_dual_screen_open) {
            popAccentButtonStyle();
        }
        if (is_dual_screen_open && !dual_screen_status.empty()) {
            ImGui::SameLine(0.0f, m.sp_12);
            ImGui::TextColored(
                pal.positive,
                "%s: %s (%s)",
                i18n.tr("dual_screen.active_badge").c_str(),
                dual_screen_status.c_str(),
                i18n.tr("dual_screen.esc_hint").c_str()
            );
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

void StudioSettingsModal::renderTab07Diagnostics(
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    const HardwareCapabilities& hw,
    const PortablePaths& paths,
    float current_fps,
    const std::string& active_decoder,
    const std::function<void(const std::string&)>& on_toast
) {
    const ThemePalette& pal = theme.palette();
    const UiMetrics& m = theme.metrics();
    const bool is_id = isIndonesianUi(i18n);

    static bool s_test_has_run = false;
    static bool s_test_passed = true;
    static std::string s_test_banner;

    ImGui::PushFont(theme.fontPanelTitle());
    ImGui::TextUnformatted(i18n.tr("settings.diagnostics.title").c_str());
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0.0f, 2.0f));

    uint64_t proc_ram_mb = 0;
    PROCESS_MEMORY_COUNTERS pmc{};
    pmc.cb = sizeof(pmc);
    if (::GetProcessMemoryInfo(::GetCurrentProcess(), &pmc, sizeof(pmc))) {
        proc_ram_mb = static_cast<uint64_t>(pmc.WorkingSetSize) / (1024ull * 1024ull);
    }

    const float safe_fps = (current_fps > 0.5f) ? current_fps : 60.0f;
    const float frame_ms = 1000.0f / safe_fps;
    const std::string dec_label = active_decoder.empty() ? hw.defaults.decoder_mode : active_decoder;

    char fps_val[32] = {};
    std::snprintf(fps_val, sizeof(fps_val), "%.0f FPS", static_cast<double>(current_fps));
    char frame_sub[48] = {};
    std::snprintf(frame_sub, sizeof(frame_sub), "%.1f ms / frame", static_cast<double>(frame_ms));

    char tier_buf[64] = {};
    std::snprintf(tier_buf, sizeof(tier_buf), "Tier %d (%s)", static_cast<int>(hw.tier), hardwareTierToString(hw.tier));

    char vram_sub[80] = {};
    std::snprintf(
        vram_sub,
        sizeof(vram_sub),
        "%llu MB VRAM - Tier %d",
        static_cast<unsigned long long>(hw.selected_gpu.dedicated_vram_mb),
        static_cast<int>(hw.tier)
    );

    char ram_val[48] = {};
    std::snprintf(ram_val, sizeof(ram_val), "%llu MB", static_cast<unsigned long long>(proc_ram_mb));
    char ram_sub[80] = {};
    std::snprintf(
        ram_sub,
        sizeof(ram_sub),
        "%s: %llu MB",
        is_id ? "Total RAM Sistem" : "System RAM",
        static_cast<unsigned long long>(hw.total_ram_mb)
    );

    char dec_sub[96] = {};
    std::snprintf(
        dec_sub,
        sizeof(dec_sub),
        "%s: %s - %d frame",
        is_id ? "Enkode" : "Encode",
        hw.defaults.encoder_mode.c_str(),
        hw.defaults.ring_buffer_frames
    );

    const std::string mode_str = paths.isPortable()
        ? i18n.tr("settings.diagnostics.portable")
        : i18n.tr("settings.diagnostics.appdata");
    const std::string data_short = shortenMiddlePath(PortablePaths::wideToUtf8(paths.dataDir().wstring()), 36);

    // Check optional ONNX AI model readiness live
    std::error_code ec;
    const auto models_dir = paths.modelsDir();
    const bool has_yolo = std::filesystem::is_regular_file(models_dir / L"yolo11n_football.onnx", ec);
    const bool has_pitch = std::filesystem::is_regular_file(models_dir / L"pitch_keypoints_lite.onnx", ec);
    const int ai_ready_count = (has_yolo ? 1 : 0) + (has_pitch ? 1 : 0);
    std::string ai_val;
    std::string ai_sub;
    if (ai_ready_count == 2) {
        ai_val = is_id ? "2/2 Model Siap" : "2/2 Models Ready";
        ai_sub = "YOLO + Pitch Keypoints (ONNX)";
    } else if (ai_ready_count == 1) {
        ai_val = is_id ? "1/2 Model Siap" : "1/2 Models Ready";
        ai_sub = has_yolo ? "YOLO aktif - Pitch opsional" : "Pitch aktif - YOLO opsional";
    } else {
        ai_val = is_id ? "Mode Klasik (0/2)" : "Classical Mode (0/2)";
        ai_sub = is_id ? "Model ONNX opsional belum dipasang" : "Optional ONNX models not installed";
    }

    // 2-Column KPI Card Grid (6 cards = 3 rows x 2 cols, zero scrollbars)
    const float col_gap = m.sp_12;
    const float row_gap = m.sp_8;
    const float kpi_w = std::max(180.0f, (ImGui::GetContentRegionAvail().x - col_gap) * 0.5f);
    const float kpi_h = 74.0f;

    auto renderKpiCard = [&](
        const char* id,
        const char* icon,
        const char* title,
        const std::string& primary_val,
        const std::string& subtitle,
        const ImVec4& accent_col
    ) {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_card);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.sp_12, m.sp_12));
        if (ImGui::BeginChild(
                id,
                ImVec2(kpi_w, kpi_h),
                ImGuiChildFlags_Border,
                ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 wpos = ImGui::GetWindowPos();
            // Subtle top-left accent dot
            dl->AddCircleFilled(
                ImVec2(wpos.x + kpi_w - 14.0f, wpos.y + 15.0f),
                3.5f,
                ThemePalette::toU32(accent_col)
            );

            ImGui::PushFont(theme.fontCaption());
            ImGui::TextColored(pal.text_secondary, "%s  %s", icon, title);
            ImGui::PopFont();

            ImGui::PushFont(theme.fontPanelTitle());
            ImGui::TextColored(pal.text_primary, "%s", primary_val.c_str());
            ImGui::PopFont();

            ImGui::PushFont(theme.fontCaption());
            ImGui::TextColored(pal.text_secondary, "%s", subtitle.c_str());
            ImGui::PopFont();
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    };

    // Row 1
    renderKpiCard(
        "##DiagFps",
        icons::kActivity,
        is_id ? "FPS & Waktu Frame" : "FPS & Frame Time",
        fps_val,
        frame_sub,
        (current_fps >= 45.0f) ? pal.semantic_positive : pal.semantic_transition
    );
    ImGui::SameLine(0.0f, col_gap);
    renderKpiCard(
        "##DiagGpu",
        icons::kCpu,
        "GPU & VRAM",
        hw.selected_gpu.name.empty() ? "CPU Fallback" : hw.selected_gpu.name,
        vram_sub,
        (hw.tier != HardwareTier::Tier0_LegacyCpu) ? pal.semantic_positive : pal.semantic_transition
    );

    ImGui::Dummy(ImVec2(0.0f, row_gap - ImGui::GetStyle().ItemSpacing.y));

    // Row 2
    renderKpiCard(
        "##DiagRam",
        icons::kHardDrive,
        is_id ? "Memori Proses & RAM Sistem" : "Process & System RAM",
        ram_val,
        ram_sub,
        pal.accent
    );
    ImGui::SameLine(0.0f, col_gap);
    renderKpiCard(
        "##DiagDec",
        icons::kFilm,
        is_id ? "Dekoder Aktif" : "Active Decoder",
        dec_label,
        dec_sub,
        pal.accent
    );

    ImGui::Dummy(ImVec2(0.0f, row_gap - ImGui::GetStyle().ItemSpacing.y));

    // Row 3
    renderKpiCard(
        "##DiagStore",
        icons::kFolderOpen,
        is_id ? "Mode Penyimpanan" : "Storage Mode",
        mode_str,
        data_short,
        pal.accent
    );
    ImGui::SameLine(0.0f, col_gap);
    renderKpiCard(
        "##DiagAi",
        icons::kScan,
        is_id ? "Status Model AI" : "AI Model Status",
        ai_val,
        ai_sub,
        (ai_ready_count > 0) ? pal.semantic_positive : pal.text_secondary
    );

    ImGui::Dummy(ImVec2(0.0f, m.sp_12));

    // 4 Real Working Action Buttons (2x2 clean grid)
    const float btn_w = std::max(180.0f, (ImGui::GetContentRegionAvail().x - col_gap) * 0.5f);
    const float btn_h = m.control_h;

    const std::string copy_lbl = std::string(icons::kCopy) + "  " +
        (is_id ? "Salin Info Sistem" : "Copy System Info") + "##CopyDiagBtn";
    if (ImGui::Button(copy_lbl.c_str(), ImVec2(btn_w, btn_h))) {
        const std::string diag =
            std::string("Replaylark v1.0.0 Diagnostics\n") +
            "FPS: " + fps_val + " (" + frame_sub + ")\n" +
            "Hardware Tier: " + tier_buf + "\n" +
            "GPU: " + hw.selected_gpu.name + " (" + vram_sub + ")\n" +
            "Process RAM: " + ram_val + " | " + ram_sub + "\n" +
            "Active Decoder: " + dec_label + " (" + dec_sub + ")\n" +
            "Runtime Mode: " + mode_str + "\n" +
            "AI Models: " + ai_val + "\n" +
            "Data Dir: " + PortablePaths::wideToUtf8(paths.dataDir().wstring()) + "\n" +
            "Logs Dir: " + PortablePaths::wideToUtf8(paths.logsDir().wstring()) + "\n";
        ImGui::SetClipboardText(diag.c_str());
        if (on_toast) {
            on_toast(is_id ? "Info sistem disalin ke clipboard" : i18n.tr("settings.diagnostics.copied_toast"));
        }
    }

    ImGui::SameLine(0.0f, col_gap);
    const std::string log_lbl = std::string(icons::kFileText) + "  " +
        (is_id ? "Buka Folder Log" : "Open Logs Folder") + "##OpenLogsDirBtn";
    if (ImGui::Button(log_lbl.c_str(), ImVec2(btn_w, btn_h))) {
        openFolderInExplorer(paths.logsDir());
    }

    const std::string data_lbl = std::string(icons::kFolderOpen) + "  " +
        (is_id ? "Buka Folder Data" : "Open Data Folder") + "##OpenDataDirBtn";
    if (ImGui::Button(data_lbl.c_str(), ImVec2(btn_w, btn_h))) {
        openFolderInExplorer(paths.dataDir());
    }

    ImGui::SameLine(0.0f, col_gap);
    pushAccentButtonStyle(pal);
    const std::string test_lbl = std::string(icons::kPlay) + "  " +
        (is_id ? "Jalankan Tes Sistem Cepat" : "Run Quick System Test") + "##QuickSysTestBtn";
    if (ImGui::Button(test_lbl.c_str(), ImVec2(btn_w, btn_h))) {
        std::error_code tec;
        std::filesystem::create_directories(paths.logsDir(), tec);
        const bool logs_ok = !tec && std::filesystem::exists(paths.logsDir(), tec);
        std::filesystem::create_directories(paths.dataDir(), tec);
        const bool data_ok = !tec && std::filesystem::exists(paths.dataDir(), tec);
        const auto disk_res = PortablePaths::checkFreeDiskBytes(paths.cacheDir(), 256ull * 1024ull * 1024ull);
        const bool disk_ok = !disk_res.ok() || disk_res.value();
        const bool hw_ok = !hw.defaults.decoder_mode.empty() && hw.total_ram_mb >= 2048;

        const int passed_cnt = (logs_ok ? 1 : 0) + (data_ok ? 1 : 0) + (disk_ok ? 1 : 0) + (hw_ok ? 1 : 0);
        s_test_has_run = true;
        s_test_passed = (passed_cnt == 4);

        char res_buf[220] = {};
        if (s_test_passed) {
            if (is_id) {
                std::snprintf(
                    res_buf,
                    sizeof(res_buf),
                    "PASS (4/4) - GPU/Tier %d, Dekoder %s, Direktori Data/Log & Ruang Disk siap",
                    static_cast<int>(hw.tier),
                    dec_label.c_str()
                );
            } else {
                std::snprintf(
                    res_buf,
                    sizeof(res_buf),
                    "PASS (4/4) - Tier %d GPU, %s decoder, Data/Log directories & free disk healthy",
                    static_cast<int>(hw.tier),
                    dec_label.c_str()
                );
            }
        } else {
            if (is_id) {
                std::snprintf(
                    res_buf,
                    sizeof(res_buf),
                    "PERINGATAN (%d/4) - Periksa ruang disk kosong atau izin tulis folder data/log",
                    passed_cnt
                );
            } else {
                std::snprintf(
                    res_buf,
                    sizeof(res_buf),
                    "WARN (%d/4) - Check free disk space or Data/Log folder permissions",
                    passed_cnt
                );
            }
        }
        s_test_banner = res_buf;
        if (on_toast) {
            on_toast(s_test_banner);
        }
    }
    popAccentButtonStyle();

    if (s_test_has_run && !s_test_banner.empty()) {
        ImGui::Dummy(ImVec2(0.0f, m.sp_4));
        const ImVec4 res_col = s_test_passed ? pal.semantic_positive : pal.semantic_transition;
        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_card);
        ImGui::PushStyleColor(ImGuiCol_Border, res_col);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.sp_12, m.sp_8));
        if (ImGui::BeginChild(
                "##QuickTestResult",
                ImVec2(0.0f, 40.0f),
                ImGuiChildFlags_Border,
                ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
            ImGui::TextColored(res_col, "%s", s_test_banner.c_str());
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(2);
    }
}

void StudioSettingsModal::render(
    ThemeManager& theme,
    SettingsManager& settings_mgr,
    LocalizationManager& i18n,
    const HardwareCapabilities& hw,
    const PortablePaths& paths,
    const std::filesystem::path& active_proxy_path,
    const std::function<void()>& on_hardware_settings_changed,
    CodingBoardModel* coding_board,
    HotkeyRouter* hotkey_router,
    ProjectDatabase* project_db,
    const std::function<void()>& on_test_dual_screen,
    const std::function<void()>& on_vision_settings_changed,
    const std::function<void()>& on_unload_ai_models,
    float current_fps,
    const std::string& active_decoder,
    bool is_dual_screen_open,
    const std::string& dual_screen_status,
    const std::function<void(const std::string&)>& on_toast
) {
    if (!is_open_) {
        return;
    }

    const ThemePalette& pal = theme.palette();
    const std::string popup_id = "STUDIO SETTINGS##StudioSettingsModal";
    if (open_popup_requested_) {
        ImGui::OpenPopup(popup_id.c_str());
        open_popup_requested_ = false;
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const ImVec2 modal_size(
        std::min(940.0f, vp->Size.x - 40.0f),
        std::min(640.0f, vp->Size.y - 40.0f)
    );
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(modal_size, ImGuiCond_Always);

    ImGui::PushStyleColor(ImGuiCol_PopupBg, pal.bg_panel);
    ImGui::PushStyleColor(ImGuiCol_Border, pal.border);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.0f, 16.0f));

    constexpr ImGuiWindowFlags kModalFlags =
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse;

    bool open_flag = is_open_;
    if (ImGui::BeginPopupModal(popup_id.c_str(), &open_flag, kModalFlags)) {
        // Header
        const UiMetrics& m = theme.metrics();
        const float hdr_y = ImGui::GetCursorPosY();
        const float hdr_h = m.control_h;
        ImGui::PushFont(theme.fontPanelTitle());
        ImGui::SetCursorPosY(hdr_y + (hdr_h - ImGui::GetTextLineHeight()) * 0.5f);
        ImGui::TextUnformatted(i18n.tr("settings.title").c_str());
        ImGui::PopFont();
        ImGui::SetCursorPos(ImVec2(ImGui::GetWindowContentRegionMax().x - hdr_h, hdr_y));
        if (Ui::IconButton((std::string(icons::kX) + "##CloseSettingsX").c_str(), theme, hdr_h)) {
            ImGui::CloseCurrentPopup();
            is_open_ = false;
        }
        ImGui::Separator();
        ImGui::Dummy(ImVec2(0.0f, 2.0f));

        const float body_h = std::max(280.0f, modal_size.y - 126.0f);
        const float sidebar_w = 204.0f;

        // Left icon sidebar
        ImGui::BeginChild(
            "##SettingsSidebar",
            ImVec2(sidebar_w, body_h),
            ImGuiChildFlags_None,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse
        );
        {
            struct NavItem {
                const char* icon;
                const char* key;
            };
            static constexpr std::array<NavItem, 7> kNavItems = {{
                {icons::kPalette,   "settings.tabs.appearance"},
                {icons::kGlobe,     "settings.tabs.language"},
                {icons::kCpu,       "settings.tabs.hardware"},
                {icons::kScan,      "settings.tabs.tracking"},
                {icons::kKeyboard,  "settings.tabs.shortcuts"},
                {icons::kHardDrive, "settings.tabs.storage"},
                {icons::kActivity,  "settings.tabs.diagnostics"}
            }};

            ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(m.sp_12, 0.0f));
            for (int i = 0; i < 7; ++i) {
                const bool active = (active_tab_ == i);
                ImGui::PushID(i);
                if (active) {
                    pushAccentButtonStyle(pal);
                } else {
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.bg_control_hover);
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.bg_control);
                    ImGui::PushStyleColor(ImGuiCol_Text, pal.text_secondary);
                    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                }
                const std::string nav_lbl =
                    std::string(kNavItems[static_cast<size_t>(i)].icon) + "   " +
                    i18n.tr(kNavItems[static_cast<size_t>(i)].key);
                if (ImGui::Button(nav_lbl.c_str(), ImVec2(sidebar_w - m.sp_4, m.control_h + 2.0f))) {
                    active_tab_ = i;
                }
                if (active) {
                    popAccentButtonStyle();
                } else {
                    ImGui::PopStyleColor(5);
                }
                ImGui::PopID();
            }
            ImGui::PopStyleVar(2);
        }
        ImGui::EndChild();

        ImGui::SameLine(0.0f, m.sp_16);

        // Right content pane with generous breathable padding
        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_app);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.sp_16, m.sp_16));
        ImGui::BeginChild("##SettingsContent", ImVec2(0.0f, body_h), ImGuiChildFlags_Border);
        {
            StudioSettings& s = settings_mgr.mutableSettings();
            switch (active_tab_) {
                case 0: renderTab01Appearance(theme, s, i18n); break;
                case 1: renderTab02Language(theme, s, i18n); break;
                case 2: renderTab03Hardware(theme, s, i18n, hw, on_hardware_settings_changed); break;
                case 3:
                    renderTab04Vision(
                        theme,
                        s,
                        i18n,
                        hw,
                        paths,
                        on_vision_settings_changed,
                        on_unload_ai_models
                    );
                    break;
                case 4:
                    renderTab05Shortcuts(
                        theme,
                        settings_mgr,
                        i18n,
                        paths,
                        coding_board,
                        hotkey_router,
                        project_db
                    );
                    break;
                case 5:
                    renderTab06Storage(
                        theme,
                        s,
                        i18n,
                        paths,
                        active_proxy_path,
                        on_test_dual_screen,
                        is_dual_screen_open,
                        dual_screen_status,
                        on_toast
                    );
                    break;
                case 6:
                    renderTab07Diagnostics(
                        theme,
                        i18n,
                        hw,
                        paths,
                        current_fps,
                        active_decoder,
                        on_toast
                    );
                    break;
                default: break;
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        ImGui::Dummy(ImVec2(0.0f, 2.0f));
        ImGui::Separator();
        ImGui::Dummy(ImVec2(0.0f, 2.0f));

        // Footer: Reset Tab | Close | Save Settings
        const std::string reset_lbl = i18n.tr("settings.footer_reset_tab");
        const std::string close_lbl = i18n.tr("common.close");
        const std::string save_lbl = i18n.tr("settings.footer_save");
        const float close_w = std::max(100.0f, ImGui::CalcTextSize(close_lbl.c_str()).x + 28.0f);
        const float save_w = std::max(128.0f, ImGui::CalcTextSize(save_lbl.c_str()).x + 28.0f);

        if (ImGui::Button((reset_lbl + "##ResetTab").c_str(), ImVec2(0.0f, m.control_h))) {
            resetCurrentTab(theme, settings_mgr.mutableSettings(), i18n);
        }

        ImGui::SameLine(std::max(160.0f, ImGui::GetWindowContentRegionMax().x - close_w - save_w - m.sp_12));
        if (ImGui::Button((close_lbl + "##CloseSettings").c_str(), ImVec2(close_w, m.control_h))) {
            ImGui::CloseCurrentPopup();
            is_open_ = false;
        }

        ImGui::SameLine(0.0f, m.sp_12);
        pushAccentButtonStyle(pal);
        if (ImGui::Button((save_lbl + "##SaveSettings").c_str(), ImVec2(save_w, m.control_h))) {
            (void)settings_mgr.save(paths.settingsPath());
            ImGui::CloseCurrentPopup();
            is_open_ = false;
        }
        popAccentButtonStyle();

        ImGui::EndPopup();
    } else {
        is_open_ = false;
    }

    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
}

} // namespace replaylark
