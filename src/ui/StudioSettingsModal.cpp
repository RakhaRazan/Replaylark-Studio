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

    ImGui::PushFont(theme.fontBold());
    ImGui::TextUnformatted(i18n.tr("settings.appearance.theme").c_str());
    ImGui::PopFont();
    ImGui::Spacing();

    // 3 Mini Theme Preview Cards: Dark / Light / System
    struct ThemeCard {
        const char* id;
        const char* title_key;
        const char* subtitle_key;
        const char* bg_hex;
        const char* bar_hex;
    };
    static constexpr std::array<ThemeCard, 3> kCards = {{
        {"dark",   "settings.appearance.theme_dark",         "settings.appearance.theme_dark_sub",   "#0F1012", "#181A1D"},
        {"light",  "settings.appearance.theme_light",        "settings.appearance.theme_light_sub",  "#F7F7F5", "#FFFFFF"},
        {"system", "settings.appearance.theme_system_title", "settings.appearance.theme_system_sub", "#181A1D", "#E2E8F0"}
    }};

    const UiMetrics& m = theme.metrics();
    const float card_w = std::max(140.0f, (ImGui::GetContentRegionAvail().x - 2.0f * m.sp_12) / 3.0f);
    const float line_h = ImGui::GetTextLineHeightWithSpacing();
    const float card_h = std::max(106.0f, 42.0f + line_h * 2.0f + m.sp_24);

    for (int i = 0; i < 3; ++i) {
        if (i > 0) {
            ImGui::SameLine(0.0f, m.sp_12);
        }
        const auto& card = kCards[static_cast<size_t>(i)];
        const bool selected = (s.theme == card.id);
        ImGui::PushID(card.id);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_control);
        ImGui::PushStyleColor(ImGuiCol_Border, selected ? pal.accent : pal.border);
        ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, selected ? 2.0f : 1.0f);

        if (ImGui::BeginChild(
                "##ThemeCard",
                ImVec2(card_w, card_h),
                ImGuiChildFlags_Border,
                ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 p0 = ImGui::GetCursorScreenPos();
            const float preview_w = std::max(60.0f, ImGui::GetContentRegionAvail().x);
            const ImVec4 preview_bg = ThemeManager::parseHexColor(card.bg_hex, pal.bg_app);
            const ImVec4 preview_bar = ThemeManager::parseHexColor(card.bar_hex, pal.bg_panel);
            dl->AddRectFilled(p0, ImVec2(p0.x + preview_w, p0.y + 36.0f), ThemePalette::toU32(preview_bg), m.radius_control);
            dl->AddRectFilled(p0, ImVec2(p0.x + preview_w, p0.y + 10.0f), ThemePalette::toU32(preview_bar), m.radius_control);
            dl->AddCircleFilled(ImVec2(p0.x + 14.0f, p0.y + 23.0f), 4.0f, ThemePalette::toU32(pal.accent));
            dl->AddRect(p0, ImVec2(p0.x + preview_w, p0.y + 36.0f), ThemePalette::toU32(pal.border), m.radius_control);

            ImGui::Dummy(ImVec2(preview_w, 40.0f));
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
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(2);
        ImGui::PopID();
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // 5 Equal-Width Accent Swatches
    ImGui::PushFont(theme.fontPanelTitle());
    ImGui::TextUnformatted(i18n.tr("settings.appearance.accent").c_str());
    ImGui::PopFont();
    ImGui::Spacing();

    const float first_btn_x = ImGui::GetCursorPosX();
    const float accent_btn_w = std::max(72.0f, (ImGui::GetContentRegionAvail().x - 4.0f * m.sp_8) / 5.0f);
    for (size_t i = 0; i < kAccentOptions.size(); ++i) {
        if (i > 0) {
            ImGui::SameLine(0.0f, m.sp_8);
        }
        const auto& opt = kAccentOptions[i];
        const bool selected = (s.accent == opt.id);
        const ImVec4 sw_col = ThemeManager::parseHexColor(opt.hex, pal.accent);

        ImGui::PushID(opt.id);
        ImGui::PushStyleColor(ImGuiCol_Button, selected ? sw_col : pal.bg_control);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, sw_col);
        ImGui::PushStyleColor(ImGuiCol_Text, selected ? pal.accent_text : pal.text_primary);
        ImGui::PushStyleColor(ImGuiCol_Border, selected ? pal.accent : pal.border);
        if (ImGui::Button((i18n.tr(opt.tr_key) + "##acc").c_str(), ImVec2(accent_btn_w, m.control_h))) {
            s.accent = opt.id;
            theme.setAccent(s.accent);
        }
        ImGui::PopStyleColor(4);
        ImGui::PopID();
    }

    // Small 11 px muted secondary caption centered directly underneath Indigo
    ImGui::PushFont(theme.fontCaption());
    const std::string default_caption = i18n.tr("settings.appearance.accent_brand_default");
    const float cap_w = ImGui::CalcTextSize(default_caption.c_str()).x;
    ImGui::SetCursorPosX(first_btn_x + std::max(0.0f, (accent_btn_w - cap_w) * 0.5f));
    ImGui::TextColored(pal.text_secondary, "%s", default_caption.c_str());
    ImGui::PopFont();

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // UI Density & Font Scale (90% - 120%)
    ImGui::PushFont(theme.fontBold());
    ImGui::TextUnformatted(i18n.tr("settings.appearance.density_scale").c_str());
    ImGui::PopFont();
    ImGui::Spacing();

    int density_idx = (theme.density() == UiDensity::Compact) ? 0 : 1;
    if (ImGui::RadioButton((i18n.tr("settings.appearance.density_compact") + "##density").c_str(), &density_idx, 0)) {
        theme.setDensity(UiDensity::Compact);
    }
    ImGui::SameLine(0.0f, 16.0f);
    if (ImGui::RadioButton((i18n.tr("settings.appearance.density_comfortable") + "##density").c_str(), &density_idx, 1)) {
        theme.setDensity(UiDensity::Comfortable);
    }

    ImGui::Spacing();
    int scale_pct = static_cast<int>(s.ui_scale * 100.0 + 0.5);
    ImGui::SetNextItemWidth(240.0f);
    if (ImGui::SliderInt((i18n.tr("settings.appearance.ui_scale") + "##fontscale").c_str(), &scale_pct, 90, 120, "%d%%")) {
        s.ui_scale = static_cast<double>(scale_pct) / 100.0;
        theme.setFontScale(static_cast<float>(s.ui_scale));
    }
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
    bool changed = false;

    ImGui::PushFont(theme.fontBold());
    ImGui::TextUnformatted(i18n.tr("settings.hardware.proxy_section_title").c_str());
    ImGui::PopFont();
    ImGui::Spacing();

    static constexpr const char* kProxyVals[] = {"never", "gt_1080p_or_hevc", "always"};
    const std::string p0 = i18n.tr("settings.hardware.proxy_never");
    const std::string p1 = i18n.tr("settings.hardware.proxy_recommended");
    const std::string p2 = i18n.tr("settings.hardware.proxy_always");
    const char* proxy_labels[3] = {p0.c_str(), p1.c_str(), p2.c_str()};
    int proxy_idx = 1;
    for (int i = 0; i < 3; ++i) {
        if (s.auto_proxy_policy == kProxyVals[i]) proxy_idx = i;
    }
    ImGui::SetNextItemWidth(320.0f);
    if (ImGui::Combo((i18n.tr("settings.hardware.proxy_policy") + "##proxypol").c_str(), &proxy_idx, proxy_labels, 3)) {
        s.auto_proxy_policy = kProxyVals[proxy_idx];
        s.auto_proxy_enabled = (proxy_idx != 0);
        changed = true;
    }

    ImGui::Spacing();
    ImGui::TextColored(
        pal.muted,
        "%s %d: %s, %d %s",
        i18n.tr("settings.hardware.recommended_note").c_str(),
        static_cast<int>(hw.tier),
        hw.defaults.decoder_mode.c_str(),
        hw.defaults.ring_buffer_frames,
        i18n.tr("settings.hardware.frames_unit").c_str()
    );

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // Collapsible technical hardware overrides (default open for power users, fully localized).
    if (ImGui::CollapsingHeader((i18n.tr("settings.hardware.advanced_section") + "##hw_adv").c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Spacing();
        ImGui::PushFont(theme.fontBold());
        ImGui::TextUnformatted(i18n.tr("settings.hardware.section_title").c_str());
        ImGui::PopFont();
        ImGui::Spacing();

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
        ImGui::SetNextItemWidth(260.0f);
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
        ImGui::SetNextItemWidth(260.0f);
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
        ImGui::SetNextItemWidth(260.0f);
        if (ImGui::Combo((i18n.tr("settings.hardware.encode_backend") + "##enc").c_str(), &enc_idx, enc_labels, 5)) {
            s.encode_backend = kEncoderVals[enc_idx];
            changed = true;
        }

        ImGui::SetNextItemWidth(260.0f);
        if (ImGui::SliderInt((i18n.tr("settings.hardware.ring_buffer_frames") + "##ring").c_str(), &s.ring_buffer_frames, 12, 32)) {
            changed = true;
        }
        const double est_1080p_mb = static_cast<double>(s.ring_buffer_frames) * 3.11;
        ImGui::SameLine();
        ImGui::PushFont(theme.fontMono());
        ImGui::TextColored(pal.muted, "~%.0f MB (1080p)", est_1080p_mb);
        ImGui::PopFont();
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
    bool vision_changed = false;

    ImGui::PushFont(theme.fontBold());
    ImGui::TextUnformatted(i18n.tr("settings.tracking.title").c_str());
    ImGui::PopFont();
    ImGui::Spacing();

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
    ImGui::SetNextItemWidth(320.0f);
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

    if (tracker_idx == 2) {
        ImGui::TextColored(pal.warning, "%s", i18n.tr("settings.tracking.active_onnx_note").c_str());
    } else {
        ImGui::TextColored(pal.positive, "%s", i18n.tr("settings.tracking.active_classical_note").c_str());
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // 2. Optional ONNX AI Model Manager
    ImGui::PushFont(theme.fontBold());
    ImGui::TextUnformatted(i18n.tr("settings.tracking.model_manager_title").c_str());
    ImGui::PopFont();
    ImGui::Spacing();

    const std::filesystem::path models_dir = paths.modelsDir();
    auto renderModelStatusCard = [&](const char* card_id, const std::string& title, const char* filename, const std::string& purpose, const std::filesystem::path& path) {
        std::error_code ec;
        const bool exists = std::filesystem::exists(path, ec) && !ec &&
                            std::filesystem::is_regular_file(path, ec) && !ec;
        const uintmax_t bytes = exists ? std::filesystem::file_size(path, ec) : 0;
        const bool valid = exists && bytes >= 64;

        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.card);
        if (ImGui::BeginChild(
                card_id,
                ImVec2(0.0f, 64.0f),
                ImGuiChildFlags_Border,
                ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse
            )) {
            ImGui::PushFont(theme.fontBold());
            ImGui::TextUnformatted(title.c_str());
            ImGui::PopFont();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("%s", filename);
            }
            ImGui::SameLine(270.0f);
            if (valid) {
                char sz_buf[64] = {};
                std::snprintf(
                    sz_buf,
                    sizeof(sz_buf),
                    "%s (%.1f MB)",
                    i18n.tr("settings.tracking.model_ready").c_str(),
                    static_cast<double>(bytes) / (1024.0 * 1024.0)
                );
                ImGui::TextColored(pal.positive, "%s", sz_buf);
            } else {
                ImGui::TextColored(pal.muted, "%s", i18n.tr("settings.tracking.model_not_installed").c_str());
            }
            ImGui::TextColored(pal.muted, "%s", purpose.c_str());
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
    };

    const std::filesystem::path yolo_path = !s.custom_yolo_model_path.empty()
        ? std::filesystem::path(PortablePaths::utf8ToWide(s.custom_yolo_model_path))
        : (models_dir / L"yolo11n_football.onnx");
    const std::filesystem::path pitch_kp_path = models_dir / L"pitch_keypoints_lite.onnx";

    renderModelStatusCard(
        "##ModelCardYolo",
        i18n.tr("settings.tracking.model_yolo_title"),
        "yolo11n_football.onnx",
        i18n.tr("settings.tracking.model_yolo_desc"),
        yolo_path
    );
    ImGui::Spacing();
    renderModelStatusCard(
        "##ModelCardPitchKp",
        i18n.tr("settings.tracking.model_pitch_title"),
        "pitch_keypoints_lite.onnx",
        i18n.tr("settings.tracking.model_pitch_desc"),
        pitch_kp_path
    );

    ImGui::Spacing();
    if (ImGui::Button((i18n.tr("settings.tracking.import_onnx_btn") + "##ImpOnnx").c_str(), ImVec2(0.0f, 26.0f))) {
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
    ImGui::SameLine(0.0f, 8.0f);
    if (ImGui::Button((i18n.tr("settings.tracking.open_models_folder") + "##OpenModDir").c_str(), ImVec2(0.0f, 26.0f))) {
        std::error_code ec;
        std::filesystem::create_directories(models_dir, ec);
        ::ShellExecuteW(nullptr, L"open", models_dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    ImGui::Spacing();
    if (ImGui::Button((i18n.tr("settings.tracking.unload_ai_models") + "##UnloadAi").c_str(), ImVec2(0.0f, 26.0f))) {
        if (on_unload_ai_models) {
            on_unload_ai_models();
        }
        vision_status_note_ = i18n.tr("settings.tracking.unload_ai_done");
    }

    ImGui::Spacing();
    const std::string ep_auto = i18n.tr("settings.tracking.provider_auto_dml");
    const std::string ep_cpu = i18n.tr("settings.tracking.provider_cpu_only");
    const char* ep_labels[2] = {ep_auto.c_str(), ep_cpu.c_str()};
    int ep_idx = (s.onnx_execution_provider == "cpu_only") ? 1 : 0;
    ImGui::SetNextItemWidth(260.0f);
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

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // 3. Default Pitch Blueprint & Turf Keying
    const std::string lbl_fifa = i18n.tr("telestration.pitch_fifa");
    const std::string lbl_futsal = i18n.tr("telestration.pitch_futsal");
    const char* pitch_labels[2] = {lbl_fifa.c_str(), lbl_futsal.c_str()};
    static constexpr const char* kPitchVals[2] = {"fifa_105x68", "futsal_40x20"};

    int pitch_idx = (s.default_pitch_blueprint == "futsal_40x20") ? 1 : 0;
    ImGui::SetNextItemWidth(260.0f);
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
    ImGui::TextColored(
        (hw.tier == HardwareTier::Tier0_LegacyCpu && s.default_turf_keying) ? pal.warning : pal.muted,
        "%s (%s %d)",
        i18n.tr("settings.tracking.turf_tier0_note").c_str(),
        i18n.tr("settings.tracking.detected_tier_label").c_str(),
        static_cast<int>(hw.tier)
    );

    ImGui::TextColored(pal.muted, "%s: %s", i18n.tr("settings.tracking.models_path").c_str(), s.models_dir_rel.c_str());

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

    if (cache_size_dirty_) {
        cached_disk_bytes_ = PortablePaths::computeDirectorySizeBytes(paths.cacheDir());
        cache_size_dirty_ = false;
    }

    ImGui::PushFont(theme.fontBold());
    ImGui::TextUnformatted(i18n.tr("settings.media.storage_section_title").c_str());
    ImGui::PopFont();
    ImGui::Spacing();

    ImGui::TextUnformatted(
        i18n.tr(paths.isPortable() ? "settings.media.storage_mode_portable" : "settings.media.storage_mode_appdata").c_str()
    );
    ImGui::TextColored(pal.muted, "%s: %s", i18n.tr("settings.media.data_dir").c_str(), PortablePaths::wideToUtf8(paths.dataDir().wstring()).c_str());
    ImGui::TextColored(pal.muted, "%s: %s", i18n.tr("settings.media.cache_dir").c_str(), PortablePaths::wideToUtf8(paths.cacheDir().wstring()).c_str());
    ImGui::TextColored(pal.muted, "%s: %s", i18n.tr("settings.media.logs_dir").c_str(), PortablePaths::wideToUtf8(paths.logsDir().wstring()).c_str());

    ImGui::Spacing();
    const double used_mb = static_cast<double>(cached_disk_bytes_) / (1024.0 * 1024.0);
    ImGui::PushFont(theme.fontMono());
    ImGui::Text("%s: %.1f MB / %.1f GB", i18n.tr("settings.media.disk_cache_usage").c_str(), used_mb, s.max_cache_gb);
    ImGui::PopFont();

    float max_gb = static_cast<float>(s.max_cache_gb);
    ImGui::SetNextItemWidth(220.0f);
    if (ImGui::SliderFloat((i18n.tr("settings.media.max_cache_budget") + "##max_cache").c_str(), &max_gb, 1.0f, 100.0f, "%.0f GB")) {
        s.max_cache_gb = static_cast<double>(max_gb);
    }

    ImGui::Spacing();
    if (ImGui::Button((i18n.tr("settings.media.clear_proxy_cache") + "##ClearProxyCacheBtn").c_str(), ImVec2(0.0f, 30.0f))) {
        const uint64_t freed = PortablePaths::clearCacheDirectory(paths.cacheDir(), active_proxy_path);
        cached_disk_bytes_ = PortablePaths::computeDirectorySizeBytes(paths.cacheDir());
        char msg[160] = {};
        std::snprintf(
            msg,
            sizeof(msg),
            "%s %.1f %s",
            i18n.tr("settings.media.cleared_cache_prefix").c_str(),
            static_cast<double>(freed) / (1024.0 * 1024.0),
            i18n.tr("settings.media.cleared_cache_suffix").c_str()
        );
        cache_status_note_ = msg;
        if (on_toast) {
            on_toast(msg);
        }
    }
    if (!cache_status_note_.empty()) {
        ImGui::SameLine(0.0f, 10.0f);
        ImGui::TextColored(pal.positive, "%s", cache_status_note_.c_str());
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::PushFont(theme.fontBold());
    ImGui::TextUnformatted(i18n.tr("dual_screen.section_title").c_str());
    ImGui::PopFont();
    ImGui::Spacing();

    ImGui::Checkbox((i18n.tr("settings.general.single_instance") + "##single_inst").c_str(), &s.single_instance);

    const auto monitors = render::DualScreenPresenter::enumerateMonitors();
    if (!monitors.empty()) {
        if (s.dual_screen_monitor_index < 0 ||
            s.dual_screen_monitor_index >= static_cast<int>(monitors.size())) {
            s.dual_screen_monitor_index = (monitors.size() >= 2) ? 1 : 0;
        }
        std::vector<std::string> mon_labels;
        mon_labels.reserve(monitors.size());
        for (const auto& m : monitors) {
            std::string lbl = "Monitor " + std::to_string(m.index + 1) + ": " + m.name +
                " (" + std::to_string(m.width) + "x" + std::to_string(m.height) + ")";
            if (m.is_primary) {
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
        ? (i18n.tr("dual_screen.close_window") + "##dual_test_btn")
        : (i18n.tr("dual_screen.test_window") + "##dual_test_btn");
    if (ImGui::Button(test_lbl.c_str())) {
        if (on_test_dual_screen) {
            on_test_dual_screen();
        }
    }
    if (is_dual_screen_open) {
        popAccentButtonStyle();
    }
    if (is_dual_screen_open && !dual_screen_status.empty()) {
        ImGui::SameLine(0.0f, 10.0f);
        ImGui::TextColored(
            pal.positive,
            "%s: %s (%s)",
            i18n.tr("dual_screen.active_badge").c_str(),
            dual_screen_status.c_str(),
            i18n.tr("dual_screen.esc_hint").c_str()
        );
    }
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

    ImGui::PushFont(theme.fontPanelTitle());
    ImGui::TextUnformatted(i18n.tr("settings.diagnostics.title").c_str());
    ImGui::PopFont();
    ImGui::Spacing();

    uint64_t proc_ram_mb = 0;
    PROCESS_MEMORY_COUNTERS pmc{};
    pmc.cb = sizeof(pmc);
    if (::GetProcessMemoryInfo(::GetCurrentProcess(), &pmc, sizeof(pmc))) {
        proc_ram_mb = static_cast<uint64_t>(pmc.WorkingSetSize) / (1024ull * 1024ull);
    }

    const std::string dec_label = active_decoder.empty()
        ? hw.defaults.decoder_mode
        : active_decoder;

    char fps_buf[32] = {};
    std::snprintf(fps_buf, sizeof(fps_buf), "%.0f FPS", static_cast<double>(current_fps));

    char tier_buf[64] = {};
    std::snprintf(tier_buf, sizeof(tier_buf), "Tier %d (%s)", static_cast<int>(hw.tier), hardwareTierToString(hw.tier));

    char vram_buf[48] = {};
    std::snprintf(vram_buf, sizeof(vram_buf), "%llu MB", static_cast<unsigned long long>(hw.selected_gpu.dedicated_vram_mb));

    char sys_ram_buf[48] = {};
    std::snprintf(sys_ram_buf, sizeof(sys_ram_buf), "%llu MB", static_cast<unsigned long long>(hw.total_ram_mb));

    char proc_ram_buf[48] = {};
    std::snprintf(proc_ram_buf, sizeof(proc_ram_buf), "%llu MB", static_cast<unsigned long long>(proc_ram_mb));

    const std::string mode_str = paths.isPortable()
        ? i18n.tr("settings.diagnostics.portable")
        : i18n.tr("settings.diagnostics.appdata");

    if (ImGui::BeginTable("##DiagnosticsTable", 2, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn(i18n.tr("settings.diagnostics.col_metric").c_str(), ImGuiTableColumnFlags_WidthFixed, 180.0f);
        ImGui::TableSetupColumn(i18n.tr("settings.diagnostics.col_value").c_str(), ImGuiTableColumnFlags_WidthStretch);

        auto row = [&](const char* key, const char* val) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextColored(pal.text_secondary, "%s", i18n.tr(key).c_str());
            ImGui::TableNextColumn();
            ImGui::TextColored(pal.text_primary, "%s", val);
        };

        row("settings.diagnostics.fps", fps_buf);
        row("settings.diagnostics.hardware_tier", tier_buf);
        row("settings.diagnostics.gpu_name", hw.selected_gpu.name.c_str());
        row("settings.diagnostics.vram", vram_buf);
        row("settings.diagnostics.system_ram", sys_ram_buf);
        row("settings.diagnostics.process_ram", proc_ram_buf);
        row("settings.diagnostics.active_decoder", dec_label.c_str());
        row("settings.diagnostics.runtime_mode", mode_str.c_str());

        ImGui::EndTable();
    }

    ImGui::Spacing();
    if (ImGui::Button((i18n.tr("settings.diagnostics.copy_diagnostics") + "##CopyDiagBtn").c_str(), ImVec2(0.0f, 28.0f))) {
        const std::string diag =
            std::string("Replaylark v1.0.0 Diagnostics\n") +
            "FPS: " + fps_buf + "\n" +
            "Hardware Tier: " + tier_buf + "\n" +
            "GPU: " + hw.selected_gpu.name + "\n" +
            "VRAM: " + vram_buf + "\n" +
            "System RAM: " + sys_ram_buf + "\n" +
            "Process RAM: " + proc_ram_buf + "\n" +
            "Active Decoder: " + dec_label + "\n" +
            "Runtime Mode: " + mode_str + "\n";
        ImGui::SetClipboardText(diag.c_str());
        if (on_toast) {
            on_toast(i18n.tr("settings.diagnostics.copied_toast"));
        }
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
        std::min(880.0f, vp->Size.x - 40.0f),
        std::min(600.0f, vp->Size.y - 40.0f)
    );
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(modal_size, ImGuiCond_Always);

    ImGui::PushStyleColor(ImGuiCol_PopupBg, pal.bg_panel);
    ImGui::PushStyleColor(ImGuiCol_Border, pal.border);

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
        const float hdr_h = m.control_h_sm;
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

        const float body_h = std::max(260.0f, modal_size.y - 110.0f);
        const float sidebar_w = 196.0f;

        // Left icon sidebar (no 01-06 numbers; clean 16 px Lucide icons + concise labels)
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
                    ImGui::PushStyleColor(ImGuiCol_Button, pal.bg_panel);
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.bg_control_hover);
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.bg_control);
                    ImGui::PushStyleColor(ImGuiCol_Text, pal.text_secondary);
                    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                }
                const std::string nav_lbl =
                    std::string(kNavItems[static_cast<size_t>(i)].icon) + "   " +
                    i18n.tr(kNavItems[static_cast<size_t>(i)].key);
                if (ImGui::Button(nav_lbl.c_str(), ImVec2(sidebar_w - m.sp_4, m.control_h))) {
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

        ImGui::SameLine(0.0f, m.sp_12);

        // Right content pane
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

        ImGui::Separator();

        // Footer: Reset Tab | Close | Save Settings (auto-sized so long German/Russian labels never clip)
        const std::string reset_lbl = i18n.tr("settings.footer_reset_tab");
        const std::string close_lbl = i18n.tr("common.close");
        const std::string save_lbl = i18n.tr("settings.footer_save");
        const float close_w = std::max(96.0f, ImGui::CalcTextSize(close_lbl.c_str()).x + 28.0f);
        const float save_w = std::max(120.0f, ImGui::CalcTextSize(save_lbl.c_str()).x + 28.0f);

        if (ImGui::Button((reset_lbl + "##ResetTab").c_str(), ImVec2(0.0f, 30.0f))) {
            resetCurrentTab(theme, settings_mgr.mutableSettings(), i18n);
        }

        ImGui::SameLine(std::max(160.0f, modal_size.x - close_w - save_w - 28.0f));
        if (ImGui::Button((close_lbl + "##CloseSettings").c_str(), ImVec2(close_w, 30.0f))) {
            ImGui::CloseCurrentPopup();
            is_open_ = false;
        }

        ImGui::SameLine(0.0f, 10.0f);
        pushAccentButtonStyle(pal);
        if (ImGui::Button((save_lbl + "##SaveSettings").c_str(), ImVec2(save_w, 30.0f))) {
            (void)settings_mgr.save(paths.settingsPath());
            ImGui::CloseCurrentPopup();
            is_open_ = false;
        }
        popAccentButtonStyle();

        ImGui::EndPopup();
    } else {
        is_open_ = false;
    }

    ImGui::PopStyleColor(2);
}

} // namespace replaylark
