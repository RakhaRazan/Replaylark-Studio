#include "ui/ThemeManager.hpp"
#include "ui/IconsLucide.hpp"
#include "core/Logger.hpp"
#include "core/PortablePaths.hpp"

#include <windows.h>

#include <imgui_freetype.h>
#include <imgui_impl_opengl3.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <string_view>

namespace replaylark {

namespace {

ImVec4 hexCol(uint32_t rgb, float alpha = 1.0f) noexcept {
    const float r = static_cast<float>((rgb >> 16) & 0xFFu) / 255.0f;
    const float g = static_cast<float>((rgb >> 8) & 0xFFu) / 255.0f;
    const float b = static_cast<float>(rgb & 0xFFu) / 255.0f;
    return ImVec4(r, g, b, alpha);
}

ImVec4 scaleCol(const ImVec4& c, float factor, float alpha = -1.0f) noexcept {
    return ImVec4(
        std::clamp(c.x * factor, 0.0f, 1.0f),
        std::clamp(c.y * factor, 0.0f, 1.0f),
        std::clamp(c.z * factor, 0.0f, 1.0f),
        alpha >= 0.0f ? alpha : c.w
    );
}

std::string scriptBucketForLanguage(const std::string& lang) {
    if (lang == "ja") return "ja";
    if (lang == "ko") return "ko";
    if (lang == "zh") return "zh";
    if (lang == "ru") return "ru";
    if (lang == "vi") return "vi";
    return "latin";
}

std::filesystem::path windowsFontsDir() {
    wchar_t win_dir[MAX_PATH] = {};
    const UINT len = ::GetWindowsDirectoryW(win_dir, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        return std::filesystem::path(win_dir) / L"Fonts";
    }
    return std::filesystem::path(L"C:\\Windows\\Fonts");
}

} // namespace

bool ThemeManager::queryWindowsSystemDarkMode() noexcept {
    DWORD value = 0;
    DWORD size = sizeof(value);
    const LSTATUS status = ::RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme",
        RRF_RT_REG_DWORD,
        nullptr,
        &value,
        &size
    );
    if (status == ERROR_SUCCESS) {
        return value == 0;
    }
    return true; // Default to dark if key unavailable.
}

ImVec4 ThemeManager::parseHexColor(const std::string& hex, const ImVec4& fallback) noexcept {
    std::string_view sv(hex);
    if (!sv.empty() && sv.front() == '#') {
        sv.remove_prefix(1);
    }
    if (sv.size() != 6) {
        return fallback;
    }
    uint32_t rgb = 0;
    auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), rgb, 16);
    if (ec != std::errc{} || ptr != sv.data() + sv.size()) {
        return fallback;
    }
    return hexCol(rgb, 1.0f);
}

Result<void> ThemeManager::initialize(
    const std::filesystem::path& assets_dir,
    float dpi_scale,
    const std::string& theme_mode,
    const std::string& accent,
    const std::string& ui_language,
    float font_scale,
    UiDensity density
) {
    assets_dir_ = assets_dir;
    dpi_scale_ = std::clamp(dpi_scale, 1.0f, 2.5f);
    theme_mode_ = theme_mode.empty() ? "dark" : theme_mode;
    accent_name_ = accent.empty() ? "indigo" : accent;
    active_language_ = ui_language.empty() ? "id" : ui_language;
    font_scale_ = std::clamp(font_scale, 0.90f, 1.20f);
    density_ = density;

    // Load crisp pre-rasterized top-bar logo marks (pink lives strictly inside the logo mark).
    auto dark_res = GlContextManager::loadPngTexture(assets_dir_ / L"icons" / L"logo_dark_64.png");
    if (dark_res.ok()) {
        logo_dark_ = std::move(dark_res.value());
    }
    auto light_res = GlContextManager::loadPngTexture(assets_dir_ / L"icons" / L"logo_light_64.png");
    if (light_res.ok()) {
        logo_light_ = std::move(light_res.value());
    }

    recomputeMetrics();
    recomputePalette();
    fonts_dirty_ = true;
    buildFontsNow();

    return Result<void>::success();
}

void ThemeManager::shutdown() noexcept {
    logo_dark_.reset();
    logo_light_.reset();
}

void ThemeManager::setThemeMode(const std::string& mode) {
    theme_mode_ = mode;
    recomputePalette();
}

void ThemeManager::setAccent(const std::string& accent) {
    accent_name_ = accent;
    recomputePalette();
}

void ThemeManager::setDensity(UiDensity density) {
    density_ = density;
    recomputeMetrics();
}

void ThemeManager::setFontScale(float scale) {
    const float clamped = std::clamp(scale, 0.90f, 1.20f);
    if (std::fabs(clamped - font_scale_) > 0.005f) {
        font_scale_ = clamped;
        fonts_dirty_ = true;
    }
}

void ThemeManager::setLanguage(const std::string& lang_code) {
    active_language_ = lang_code;
    const std::string needed_script = scriptBucketForLanguage(lang_code);
    if (needed_script != loaded_font_script_) {
        fonts_dirty_ = true;
    }
}

void ThemeManager::recomputeMetrics() {
    const float s = dpi_scale_;
    const bool compact = (density_ == UiDensity::Compact);
    auto sc = [&](float px) -> float { return std::round(px * s); };

    metrics_.sp_4 = sc(4.0f);
    metrics_.sp_8 = sc(8.0f);
    metrics_.sp_12 = sc(12.0f);
    metrics_.sp_16 = sc(16.0f);
    metrics_.sp_24 = sc(24.0f);
    metrics_.sp_32 = sc(32.0f);

    metrics_.control_h = sc(compact ? 30.0f : 34.0f);
    metrics_.control_h_sm = sc(compact ? 26.0f : 30.0f);
    metrics_.cta_h = sc(compact ? 36.0f : 40.0f);

    metrics_.radius_control = sc(8.0f);
    metrics_.radius_panel = sc(10.0f);

    metrics_.header_h = sc(compact ? 46.0f : 48.0f);
    metrics_.status_bar_h = sc(compact ? 26.0f : 28.0f);
    metrics_.left_panel_w = sc(272.0f);
    metrics_.right_panel_w = sc(312.0f);
    metrics_.tool_rail_w = sc(58.0f);

    metrics_.outer_margin = sc(compact ? 14.0f : 16.0f);
    metrics_.panel_gap = sc(compact ? 10.0f : 12.0f);
    metrics_.panel_padding = sc(compact ? 12.0f : 14.0f);
    metrics_.topbar_inset_x = sc(compact ? 16.0f : 20.0f);
}

void ThemeManager::recomputePalette() {
    bool dark = true;
    if (theme_mode_ == "light") {
        dark = false;
    } else if (theme_mode_ == "system") {
        dark = queryWindowsSystemDarkMode();
    } else {
        dark = true;
    }

    palette_.is_dark = dark;

    if (dark) {
        // Sumi Graphite Dark Theme: crisp layered surface hierarchy
        // app_bg -> panel_bg -> card_bg -> elevated_bg
        palette_.bg_app = hexCol(0x0D0F12);
        palette_.bg_panel = hexCol(0x14171C);
        palette_.bg_card = hexCol(0x1B1F26);
        palette_.bg_elevated = hexCol(0x232833);
        palette_.bg_control = hexCol(0x1E222A);
        palette_.bg_control_hover = hexCol(0x282E3A);
        palette_.border = hexCol(0x2B303B);
        palette_.text_primary = hexCol(0xEFF1F5);
        palette_.text_secondary = hexCol(0x9CA3B2);
        palette_.pitch_grass = hexCol(0x1A3828);
        palette_.pitch_lines = hexCol(0xE8F5EE, 0.85f);
    } else {
        // Daylight Paper Light Theme: soft backdrop with elevated pure-white studio panels
        palette_.bg_app = hexCol(0xEEF1F5);
        palette_.bg_panel = hexCol(0xFFFFFF);
        palette_.bg_card = hexCol(0xF6F8FB);
        palette_.bg_elevated = hexCol(0xE9EEF5);
        palette_.bg_control = hexCol(0xF2F4F8);
        palette_.bg_control_hover = hexCol(0xE4E9F1);
        palette_.border = hexCol(0xD5DCE6);
        palette_.text_primary = hexCol(0x151820);
        palette_.text_secondary = hexCol(0x5A6272);
        palette_.pitch_grass = hexCol(0x25593C);
        palette_.pitch_lines = hexCol(0xFFFFFF, 0.90f);
    }

    // 5 Accents mapped cleanly to single `accent` token
    if (accent_name_ == "orange") {
        palette_.accent = hexCol(0xD08A2E);
    } else if (accent_name_ == "green") {
        palette_.accent = hexCol(0x2FA36B);
    } else if (accent_name_ == "red") {
        palette_.accent = hexCol(0xD9525A);
    } else if (accent_name_ == "blue") {
        palette_.accent = hexCol(0x3B82F6);
    } else {
        // Brand Default Indigo
        palette_.accent = hexCol(0x5B4BE0);
    }

    palette_.accent_hover = dark ? scaleCol(palette_.accent, 1.10f) : scaleCol(palette_.accent, 0.92f);
    palette_.accent_active = scaleCol(palette_.accent, 0.86f);
    palette_.accent_subtle = ImVec4(palette_.accent.x, palette_.accent.y, palette_.accent.z, dark ? 0.22f : 0.13f);
    palette_.accent_text = hexCol(0xFFFFFF);

    // Semantic colors
    palette_.semantic_positive = hexCol(0x2FA36B);
    palette_.semantic_negative = hexCol(0xD9525A);
    palette_.semantic_transition = hexCol(0xD08A2E);

    // 1:1 compatibility aliases
    palette_.canvas = palette_.bg_app;
    palette_.panel = palette_.bg_panel;
    palette_.card = palette_.bg_card;
    palette_.card_hover = palette_.bg_elevated;
    palette_.hairline = palette_.border;
    palette_.ink = palette_.text_primary;
    palette_.muted = palette_.text_secondary;
    palette_.positive = palette_.semantic_positive;
    palette_.negative = palette_.semantic_negative;
    palette_.warning = palette_.semantic_transition;

    palette_.paper_bg = hexCol(0xFFFFFF);
    palette_.paper_ink = hexCol(0x14161A);
    palette_.paper_muted = hexCol(0x5A606E);
}

void ThemeManager::applyTabularDigits(ImFont* font) noexcept {
    if (font == nullptr || !font->IsLoaded()) {
        return;
    }
    float max_adv = 0.0f;
    for (ImWchar ch = '0'; ch <= '9'; ++ch) {
        if (const ImFontGlyph* g = font->FindGlyphNoFallback(ch)) {
            max_adv = std::max(max_adv, g->AdvanceX);
        }
    }
    if (max_adv <= 0.0f) {
        return;
    }
    for (ImWchar ch = '0'; ch <= '9'; ++ch) {
        // Equalize glyph advance and center horizontally for jitter-free tabular timecodes in Inter.
        if (ImFontGlyph* g = const_cast<ImFontGlyph*>(font->FindGlyphNoFallback(ch))) {
            const float delta = (max_adv - g->AdvanceX) * 0.5f;
            g->X0 += delta;
            g->X1 += delta;
            g->AdvanceX = max_adv;
        }
        if (ch < font->IndexAdvanceX.Size) {
            font->IndexAdvanceX[ch] = max_adv;
        }
    }
}

void ThemeManager::buildFontsNow() {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();
    io.Fonts->FontBuilderIO = ImGuiFreeType::GetBuilderForFreeType();
    io.Fonts->FontBuilderFlags = ImGuiFreeTypeBuilderFlags_LightHinting;

    const float scale = dpi_scale_ * font_scale_;
    const float body_px = std::round(13.0f * scale);
    const float caption_px = std::round(11.0f * scale);
    const float panel_title_px = std::round(14.0f * scale);
    const float empty_title_px = std::round(20.0f * scale);
    const float icon_px = std::round(16.0f * scale);

    const std::filesystem::path win_fonts = windowsFontsDir();
    const std::filesystem::path app_fonts = assets_dir_ / L"fonts";
    const std::string script = scriptBucketForLanguage(active_language_);

    auto tryFile = [](const std::filesystem::path& p) -> std::string {
        std::error_code ec;
        if (std::filesystem::exists(p, ec)) {
            return PortablePaths::wideToUtf8(p.wstring());
        }
        return {};
    };

    std::string inter_reg = tryFile(app_fonts / L"Inter-Regular.ttf");
    std::string inter_semi = tryFile(app_fonts / L"Inter-SemiBold.ttf");
    const std::string lucide_ttf = tryFile(app_fonts / L"lucide.ttf");

    const std::string segoe_reg = tryFile(win_fonts / L"segoeui.ttf");
    const std::string segoe_bold = tryFile(win_fonts / L"segoeuib.ttf");
    if (inter_reg.empty()) {
        inter_reg = segoe_reg;
    }
    if (inter_semi.empty()) {
        inter_semi = !segoe_bold.empty() ? segoe_bold : inter_reg;
    }

    std::string loaded_ranges_log = "Inter";
    auto mergeSystemScripts = [&](float px, bool record_log) {
        ImFontConfig merge_cfg;
        merge_cfg.MergeMode = true;
        merge_cfg.PixelSnapH = true;

        if (!segoe_reg.empty()) {
            io.Fonts->AddFontFromFileTTF(segoe_reg.c_str(), px, &merge_cfg, io.Fonts->GetGlyphRangesCyrillic());
            io.Fonts->AddFontFromFileTTF(segoe_reg.c_str(), px, &merge_cfg, io.Fonts->GetGlyphRangesVietnamese());
            if (record_log) {
                loaded_ranges_log += "+Cyrillic+Vietnamese";
            }
        }

        if (script == "ja") {
            std::string jp = tryFile(win_fonts / L"YuGothM.ttc");
            if (jp.empty()) jp = tryFile(win_fonts / L"meiryo.ttc");
            if (!jp.empty()) {
                io.Fonts->AddFontFromFileTTF(jp.c_str(), px, &merge_cfg, io.Fonts->GetGlyphRangesJapanese());
                if (record_log) loaded_ranges_log += "+Japanese";
            }
        } else if (script == "ko") {
            const std::string kr = tryFile(win_fonts / L"malgun.ttf");
            if (!kr.empty()) {
                io.Fonts->AddFontFromFileTTF(kr.c_str(), px, &merge_cfg, io.Fonts->GetGlyphRangesKorean());
                if (record_log) loaded_ranges_log += "+Korean";
            }
        } else if (script == "zh") {
            std::string zh = tryFile(win_fonts / L"msyh.ttc");
            if (zh.empty()) zh = tryFile(win_fonts / L"simhei.ttf");
            if (!zh.empty()) {
                io.Fonts->AddFontFromFileTTF(zh.c_str(), px, &merge_cfg, io.Fonts->GetGlyphRangesChineseSimplifiedCommon());
                if (record_log) loaded_ranges_log += "+ChineseSimplified";
            }
        }
    };

    static const ImWchar kLucideRanges[] = {icons::kIconMin, icons::kIconMax, 0};
    auto mergeLucideIcons = [&](float px, float y_offset) {
        if (lucide_ttf.empty()) {
            return;
        }
        ImFontConfig icon_cfg;
        icon_cfg.MergeMode = true;
        icon_cfg.PixelSnapH = true;
        icon_cfg.GlyphMinAdvanceX = px;
        icon_cfg.GlyphOffset = ImVec2(0.0f, y_offset);
        io.Fonts->AddFontFromFileTTF(lucide_ttf.c_str(), px, &icon_cfg, kLucideRanges);
    };

    // 1. font_body: Inter Regular 13 px + system scripts + Lucide 16 px
    if (!inter_reg.empty()) {
        ImFontConfig cfg;
        cfg.PixelSnapH = true;
        font_body_ = io.Fonts->AddFontFromFileTTF(
            inter_reg.c_str(), body_px, &cfg, io.Fonts->GetGlyphRangesDefault()
        );
        mergeSystemScripts(body_px, true);
        // Calibrate vertical alignment so 16 px Lucide icons sit dead-center with 13 px Inter text.
        mergeLucideIcons(icon_px, std::round(2.5f * scale));
        if (!lucide_ttf.empty()) {
            loaded_ranges_log += "+Lucide16";
        }
    } else {
        font_body_ = io.Fonts->AddFontDefault();
    }

    // 2. font_caption: Inter Regular 11 px + system scripts
    if (!inter_reg.empty()) {
        ImFontConfig cfg;
        cfg.PixelSnapH = true;
        font_caption_ = io.Fonts->AddFontFromFileTTF(
            inter_reg.c_str(), caption_px, &cfg, io.Fonts->GetGlyphRangesDefault()
        );
        mergeSystemScripts(caption_px, false);
    } else {
        font_caption_ = font_body_;
    }

    // 3. font_panel_title: Inter SemiBold 14 px + system scripts
    if (!inter_semi.empty()) {
        ImFontConfig cfg;
        cfg.PixelSnapH = true;
        font_panel_title_ = io.Fonts->AddFontFromFileTTF(
            inter_semi.c_str(), panel_title_px, &cfg, io.Fonts->GetGlyphRangesDefault()
        );
        mergeSystemScripts(panel_title_px, false);
    } else {
        font_panel_title_ = font_body_;
    }

    // 4. font_empty_title: Inter SemiBold 20 px + system scripts
    if (!inter_semi.empty()) {
        ImFontConfig cfg;
        cfg.PixelSnapH = true;
        font_empty_title_ = io.Fonts->AddFontFromFileTTF(
            inter_semi.c_str(), empty_title_px, &cfg, io.Fonts->GetGlyphRangesDefault()
        );
        mergeSystemScripts(empty_title_px, false);
    } else {
        font_empty_title_ = font_panel_title_;
    }

    io.FontDefault = font_body_;
    io.Fonts->Build();

    // Equalize digit advances ('0'..'9') on Inter body & caption for jitter-free tabular figures.
    applyTabularDigits(font_body_);
    applyTabularDigits(font_caption_);

    loaded_font_script_ = script;
    loaded_font_px_ = body_px;
    fonts_dirty_ = false;

    Logger::info(
        "Font atlas ready (body={:.0f}px, lang='{}'): [{}]",
        body_px,
        active_language_,
        loaded_ranges_log
    );
}

bool ThemeManager::rebuildFontsIfNeeded() {
    if (!fonts_dirty_) {
        return false;
    }
    ImGui_ImplOpenGL3_DestroyFontsTexture();
    buildFontsNow();
    ImGui_ImplOpenGL3_CreateFontsTexture();
    return true;
}

void ThemeManager::applyToFrame(const GlContextManager& gl_ctx) {
    if (theme_mode_ == "system") {
        const bool sys_dark = queryWindowsSystemDarkMode();
        if (sys_dark != palette_.is_dark) {
            recomputePalette();
        }
    }

    gl_ctx.applyTitlebarDarkMode(palette_.is_dark);
    glClearColor(palette_.bg_app.x, palette_.bg_app.y, palette_.bg_app.z, 1.0f);

    ImGuiStyle& st = ImGui::GetStyle();
    const bool compact = (density_ == UiDensity::Compact);
    const UiMetrics& m = metrics_;
    const float s = dpi_scale_;
    auto sc = [&](float px) -> float { return std::round(px * s); };

    // Breathable internal panel padding (12 px Compact, 14 px Comfortable)
    st.WindowPadding = ImVec2(m.panel_padding, m.panel_padding);
    // Clean, tactile control padding with centered button text
    st.FramePadding = ImVec2(compact ? sc(9.0f) : sc(11.0f), compact ? sc(4.0f) : sc(5.0f));
    st.ItemSpacing = ImVec2(compact ? m.sp_8 : sc(10.0f), compact ? sc(6.0f) : sc(9.0f));
    st.ItemInnerSpacing = ImVec2(sc(6.0f), sc(5.0f));
    st.ButtonTextAlign = ImVec2(0.5f, 0.5f);

    // Consistent modern rounding: 8 px controls, 10 px panels/cards/popups
    st.WindowRounding = m.radius_panel;
    st.ChildRounding = m.radius_panel;
    st.PopupRounding = m.radius_panel;
    st.FrameRounding = m.radius_control;
    st.GrabRounding = m.radius_control;
    st.TabRounding = m.radius_control;
    st.ScrollbarRounding = m.radius_control;

    st.WindowBorderSize = 1.0f;
    st.ChildBorderSize = 1.0f;
    st.FrameBorderSize = 1.0f;
    st.PopupBorderSize = 1.0f;
    st.ScrollbarSize = sc(9.0f);

    ImVec4* c = st.Colors;
    c[ImGuiCol_Text] = palette_.text_primary;
    c[ImGuiCol_TextDisabled] = palette_.text_secondary;
    c[ImGuiCol_WindowBg] = palette_.bg_app;
    c[ImGuiCol_ChildBg] = palette_.bg_panel;
    c[ImGuiCol_PopupBg] = palette_.bg_elevated;
    c[ImGuiCol_Border] = palette_.border;
    c[ImGuiCol_BorderShadow] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    c[ImGuiCol_FrameBg] = palette_.bg_control;
    c[ImGuiCol_FrameBgHovered] = palette_.bg_control_hover;
    c[ImGuiCol_FrameBgActive] = palette_.accent_subtle;
    c[ImGuiCol_TitleBg] = palette_.bg_panel;
    c[ImGuiCol_TitleBgActive] = palette_.bg_panel;
    c[ImGuiCol_TitleBgCollapsed] = palette_.bg_panel;
    c[ImGuiCol_MenuBarBg] = palette_.bg_panel;
    c[ImGuiCol_ScrollbarBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    c[ImGuiCol_ScrollbarGrab] = palette_.border;
    c[ImGuiCol_ScrollbarGrabHovered] = palette_.text_secondary;
    c[ImGuiCol_ScrollbarGrabActive] = palette_.accent;
    c[ImGuiCol_CheckMark] = palette_.accent;
    c[ImGuiCol_SliderGrab] = palette_.accent;
    c[ImGuiCol_SliderGrabActive] = palette_.accent_active;
    c[ImGuiCol_Button] = palette_.bg_control;
    c[ImGuiCol_ButtonHovered] = palette_.bg_control_hover;
    c[ImGuiCol_ButtonActive] = palette_.accent_subtle;
    c[ImGuiCol_Header] = palette_.bg_card;
    c[ImGuiCol_HeaderHovered] = palette_.bg_elevated;
    c[ImGuiCol_HeaderActive] = palette_.accent_subtle;
    c[ImGuiCol_Separator] = palette_.border;
    c[ImGuiCol_SeparatorHovered] = palette_.accent;
    c[ImGuiCol_SeparatorActive] = palette_.accent;
    c[ImGuiCol_ResizeGrip] = palette_.border;
    c[ImGuiCol_ResizeGripHovered] = palette_.accent;
    c[ImGuiCol_ResizeGripActive] = palette_.accent;
    c[ImGuiCol_Tab] = palette_.bg_panel;
    c[ImGuiCol_TabHovered] = palette_.bg_control_hover;
    c[ImGuiCol_TabSelected] = palette_.accent;
    c[ImGuiCol_NavHighlight] = palette_.accent;
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0.0f, 0.0f, 0.0f, palette_.is_dark ? 0.62f : 0.32f);
}

ImTextureID ThemeManager::activeLogoTextureId() const noexcept {
    const GlTexture& tex = palette_.is_dark ? logo_dark_ : logo_light_;
    return static_cast<ImTextureID>(static_cast<uintptr_t>(tex.id()));
}

} // namespace replaylark
