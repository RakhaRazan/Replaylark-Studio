#include "ui/ThemeManager.hpp"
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

    // Load crisp pre-rasterized top-bar logo marks (Anti-Jagged Rule).
    auto dark_res = GlContextManager::loadPngTexture(assets_dir_ / L"icons" / L"logo_dark_64.png");
    if (dark_res.ok()) {
        logo_dark_ = std::move(dark_res.value());
    }
    auto light_res = GlContextManager::loadPngTexture(assets_dir_ / L"icons" / L"logo_light_64.png");
    if (light_res.ok()) {
        logo_light_ = std::move(light_res.value());
    }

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
        // Sumi Graphite (Dark Default)
        palette_.canvas = hexCol(0x0F1012);
        palette_.panel = hexCol(0x141518);
        palette_.card = hexCol(0x181A1D);
        palette_.card_hover = hexCol(0x21242A);
        palette_.hairline = hexCol(0x272A30);
        palette_.ink = hexCol(0xF3F4F6);
        palette_.muted = hexCol(0x9CA3AF);
        palette_.lark_pink = hexCol(0xF8B4CB);
        palette_.pitch_grass = hexCol(0x1A3828);
        palette_.pitch_lines = hexCol(0xE8F5EE, 0.85f);
    } else {
        // Daylight Paper (Light)
        palette_.canvas = hexCol(0xF7F7F5);
        palette_.panel = hexCol(0xFFFFFF);
        palette_.card = hexCol(0xFFFFFF);
        palette_.card_hover = hexCol(0xF1F5F9);
        palette_.hairline = hexCol(0xE2E8F0);
        palette_.ink = hexCol(0x0F172A);
        palette_.muted = hexCol(0x475569);
        palette_.lark_pink = hexCol(0xEC8AB0);
        palette_.pitch_grass = hexCol(0x25593C);
        palette_.pitch_lines = hexCol(0xFFFFFF, 0.90f);
    }

    // 5 Accents (Indigo brand default, Orange, Green, Red, Blue)
    if (accent_name_ == "orange") {
        palette_.accent = hexCol(0xE59A3C);
    } else if (accent_name_ == "green") {
        palette_.accent = hexCol(0x16A34A);
    } else if (accent_name_ == "red") {
        palette_.accent = hexCol(0xE11D48);
    } else if (accent_name_ == "blue") {
        palette_.accent = hexCol(0x3B82F6);
    } else {
        // Indigo brand default (#5B4CE6 dark / #331D8A light)
        palette_.accent = dark ? hexCol(0x5B4CE6) : hexCol(0x331D8A);
    }

    palette_.accent_hover = dark ? scaleCol(palette_.accent, 1.12f) : scaleCol(palette_.accent, 1.15f);
    palette_.accent_active = scaleCol(palette_.accent, 0.88f);
    palette_.accent_subtle = ImVec4(palette_.accent.x, palette_.accent.y, palette_.accent.z, dark ? 0.22f : 0.14f);
    palette_.accent_text = hexCol(0xFFFFFF);

    palette_.positive = hexCol(0x16A34A);
    palette_.negative = hexCol(0xE11D48);
    palette_.warning = hexCol(0xE59A3C);

    palette_.paper_bg = hexCol(0xFFFFFF);
    palette_.paper_ink = hexCol(0x0F172A);
    palette_.paper_muted = hexCol(0x64748B);
}

void ThemeManager::buildFontsNow() {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();
    io.Fonts->FontBuilderIO = ImGuiFreeType::GetBuilderForFreeType();
    io.Fonts->FontBuilderFlags = ImGuiFreeTypeBuilderFlags_LightHinting;

    const float base_px = std::round(15.0f * dpi_scale_ * font_scale_);
    const float mono_px = std::round(13.5f * dpi_scale_ * font_scale_);
    const std::filesystem::path fonts_dir = windowsFontsDir();
    const std::string script = scriptBucketForLanguage(active_language_);

    auto tryPath = [&](const wchar_t* filename) -> std::string {
        const auto p = fonts_dir / filename;
        std::error_code ec;
        if (std::filesystem::exists(p, ec)) {
            return PortablePaths::wideToUtf8(p.wstring());
        }
        return {};
    };

    const std::string segoe_reg = tryPath(L"segoeui.ttf");
    const std::string segoe_bold = tryPath(L"segoeuib.ttf");
    std::string mono_path = tryPath(L"CascadiaMono.ttf");
    if (mono_path.empty()) {
        mono_path = tryPath(L"consola.ttf");
    }

    std::string loaded_ranges_log = "Latin";
    auto mergeSystemScripts = [&](float px, bool record_log) {
        ImFontConfig merge_cfg;
        merge_cfg.MergeMode = true;
        merge_cfg.PixelSnapH = true;

        // Always merge Cyrillic + Vietnamese from Segoe UI so all 13 language labels
        // and European/Russian/Vietnamese UI strings render cleanly with zero '?' boxes.
        if (!segoe_reg.empty()) {
            io.Fonts->AddFontFromFileTTF(segoe_reg.c_str(), px, &merge_cfg, io.Fonts->GetGlyphRangesCyrillic());
            io.Fonts->AddFontFromFileTTF(segoe_reg.c_str(), px, &merge_cfg, io.Fonts->GetGlyphRangesVietnamese());
            if (record_log) {
                loaded_ranges_log += "+Cyrillic+Vietnamese(segoeui.ttf)";
            }
        }

        if (script == "ja") {
            std::string jp = tryPath(L"YuGothM.ttc");
            const char* jp_name = "YuGothM.ttc";
            if (jp.empty()) {
                jp = tryPath(L"meiryo.ttc");
                jp_name = "meiryo.ttc";
            }
            if (!jp.empty()) {
                io.Fonts->AddFontFromFileTTF(jp.c_str(), px, &merge_cfg, io.Fonts->GetGlyphRangesJapanese());
                if (record_log) {
                    loaded_ranges_log += std::string("+Japanese(") + jp_name + ")";
                }
            }
        } else if (script == "ko") {
            const std::string kr = tryPath(L"malgun.ttf");
            if (!kr.empty()) {
                io.Fonts->AddFontFromFileTTF(kr.c_str(), px, &merge_cfg, io.Fonts->GetGlyphRangesKorean());
                if (record_log) {
                    loaded_ranges_log += "+Korean(malgun.ttf)";
                }
            }
        } else if (script == "zh") {
            std::string zh = tryPath(L"msyh.ttc");
            const char* zh_name = "msyh.ttc";
            if (zh.empty()) {
                zh = tryPath(L"simhei.ttf");
                zh_name = "simhei.ttf";
            }
            if (!zh.empty()) {
                io.Fonts->AddFontFromFileTTF(zh.c_str(), px, &merge_cfg, io.Fonts->GetGlyphRangesChineseSimplifiedCommon());
                if (record_log) {
                    loaded_ranges_log += std::string("+ChineseSimplified(") + zh_name + ")";
                }
            }
        }
    };

    // 1. Primary UI font (Segoe UI)
    if (!segoe_reg.empty()) {
        ImFontConfig cfg;
        cfg.PixelSnapH = true;
        font_regular_ = io.Fonts->AddFontFromFileTTF(
            segoe_reg.c_str(), base_px, &cfg, io.Fonts->GetGlyphRangesDefault()
        );
        mergeSystemScripts(base_px, true);
    } else {
        font_regular_ = io.Fonts->AddFontDefault();
    }

    // 2. Bold heading font (Segoe UI Bold)
    if (!segoe_bold.empty()) {
        ImFontConfig cfg;
        cfg.PixelSnapH = true;
        font_bold_ = io.Fonts->AddFontFromFileTTF(
            segoe_bold.c_str(), base_px, &cfg, io.Fonts->GetGlyphRangesDefault()
        );
        mergeSystemScripts(base_px, false);
    } else {
        font_bold_ = font_regular_;
    }

    // 3. Monospace tabular numbers (Cascadia Mono / Consolas)
    if (!mono_path.empty()) {
        ImFontConfig cfg;
        cfg.PixelSnapH = true;
        font_mono_ = io.Fonts->AddFontFromFileTTF(
            mono_path.c_str(), mono_px, &cfg, io.Fonts->GetGlyphRangesDefault()
        );
    } else {
        font_mono_ = font_regular_;
    }

    io.FontDefault = font_regular_;
    io.Fonts->Build();
    loaded_font_script_ = script;
    loaded_font_px_ = base_px;
    fonts_dirty_ = false;

    Logger::info(
        "Font atlas ready ({:.0f}px, lang='{}'): system ranges=[{}]",
        base_px,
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
    glClearColor(palette_.canvas.x, palette_.canvas.y, palette_.canvas.z, 1.0f);

    ImGuiStyle& st = ImGui::GetStyle();
    const bool compact = (density_ == UiDensity::Compact);
    const float pad = compact ? 6.0f : 9.0f;
    const float item = compact ? 5.0f : 8.0f;

    st.WindowPadding = ImVec2(pad, pad);
    st.FramePadding = ImVec2(compact ? 7.0f : 10.0f, compact ? 4.0f : 6.0f);
    st.ItemSpacing = ImVec2(item, compact ? 4.0f : 6.0f);
    st.ItemInnerSpacing = ImVec2(5.0f, 4.0f);
    st.WindowRounding = 0.0f;
    st.ChildRounding = 6.0f;
    st.FrameRounding = 5.0f;
    st.PopupRounding = 6.0f;
    st.ScrollbarRounding = 6.0f;
    st.GrabRounding = 4.0f;
    st.TabRounding = 5.0f;
    st.WindowBorderSize = 1.0f;
    st.ChildBorderSize = 1.0f;
    st.FrameBorderSize = 1.0f;
    st.PopupBorderSize = 1.0f;
    st.ScrollbarSize = 11.0f;

    ImVec4* c = st.Colors;
    c[ImGuiCol_Text] = palette_.ink;
    c[ImGuiCol_TextDisabled] = palette_.muted;
    c[ImGuiCol_WindowBg] = palette_.canvas;
    c[ImGuiCol_ChildBg] = palette_.panel;
    c[ImGuiCol_PopupBg] = palette_.card;
    c[ImGuiCol_Border] = palette_.hairline;
    c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_FrameBg] = palette_.card;
    c[ImGuiCol_FrameBgHovered] = palette_.card_hover;
    c[ImGuiCol_FrameBgActive] = palette_.accent_subtle;
    c[ImGuiCol_TitleBg] = palette_.panel;
    c[ImGuiCol_TitleBgActive] = palette_.panel;
    c[ImGuiCol_TitleBgCollapsed] = palette_.panel;
    c[ImGuiCol_MenuBarBg] = palette_.panel;
    c[ImGuiCol_ScrollbarBg] = palette_.panel;
    c[ImGuiCol_ScrollbarGrab] = palette_.hairline;
    c[ImGuiCol_ScrollbarGrabHovered] = palette_.muted;
    c[ImGuiCol_ScrollbarGrabActive] = palette_.accent;
    c[ImGuiCol_CheckMark] = palette_.accent;
    c[ImGuiCol_SliderGrab] = palette_.accent;
    c[ImGuiCol_SliderGrabActive] = palette_.accent_active;
    c[ImGuiCol_Button] = palette_.card;
    c[ImGuiCol_ButtonHovered] = palette_.card_hover;
    c[ImGuiCol_ButtonActive] = palette_.accent_subtle;
    c[ImGuiCol_Header] = palette_.card_hover;
    c[ImGuiCol_HeaderHovered] = palette_.accent_subtle;
    c[ImGuiCol_HeaderActive] = palette_.accent;
    c[ImGuiCol_Separator] = palette_.hairline;
    c[ImGuiCol_SeparatorHovered] = palette_.accent;
    c[ImGuiCol_SeparatorActive] = palette_.accent;
    c[ImGuiCol_ResizeGrip] = palette_.hairline;
    c[ImGuiCol_ResizeGripHovered] = palette_.accent;
    c[ImGuiCol_ResizeGripActive] = palette_.accent;
    c[ImGuiCol_Tab] = palette_.panel;
    c[ImGuiCol_TabHovered] = palette_.card_hover;
    c[ImGuiCol_TabSelected] = palette_.accent;
    c[ImGuiCol_NavHighlight] = palette_.accent;
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0.0f, 0.0f, 0.0f, palette_.is_dark ? 0.62f : 0.35f);
}

ImTextureID ThemeManager::activeLogoTextureId() const noexcept {
    const GlTexture& tex = palette_.is_dark ? logo_dark_ : logo_light_;
    return static_cast<ImTextureID>(static_cast<uintptr_t>(tex.id()));
}

} // namespace replaylark
