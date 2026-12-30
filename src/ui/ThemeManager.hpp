#pragma once

#include "core/Types.hpp"
#include "render/GlContextManager.hpp"

#include <imgui.h>

#include <cmath>
#include <filesystem>
#include <string>

namespace replaylark {

enum class UiDensity : int {
    Compact = 0,
    Comfortable = 1
};

// Strict spacing, radius, control height, and chrome metrics (DPI-scaled).
struct UiMetrics {
    // Spacing tokens ONLY: 4, 8, 12, 16, 24, 32 px
    float sp_4 = 4.0f;
    float sp_8 = 8.0f;
    float sp_12 = 12.0f;
    float sp_16 = 16.0f;
    float sp_24 = 24.0f;
    float sp_32 = 32.0f;

    // Control heights
    float control_h = 32.0f;
    float control_h_sm = 28.0f;
    float cta_h = 40.0f;

    // Corner radii
    float radius_control = 6.0f;
    float radius_panel = 8.0f;

    // Studio chrome & standardized panel widths
    float header_h = 48.0f;
    float status_bar_h = 28.0f;
    float left_panel_w = 272.0f;
    float right_panel_w = 312.0f;
    float tool_rail_w = 58.0f;

    // Breathable studio layout margins & gaps (density-aware)
    float outer_margin = 16.0f;
    float panel_gap = 12.0f;
    float panel_padding = 14.0f;
    float topbar_inset_x = 18.0f;
};

struct ThemePalette {
    // Canonical Stage 2 Surface & Text Tokens (identical keys for Dark & Light)
    ImVec4 bg_app{};
    ImVec4 bg_panel{};
    ImVec4 bg_card{};
    ImVec4 bg_elevated{};
    ImVec4 bg_control{};
    ImVec4 bg_control_hover{};
    ImVec4 border{};
    ImVec4 text_primary{};
    ImVec4 text_secondary{};

    // Active Accent (strictly primary CTAs & active selected items/tabs)
    ImVec4 accent{};
    ImVec4 accent_hover{};
    ImVec4 accent_active{};
    ImVec4 accent_subtle{};
    ImVec4 accent_text{};

    // Semantic status colors
    ImVec4 semantic_positive{};
    ImVec4 semantic_negative{};
    ImVec4 semantic_transition{};

    // Compatibility aliases mapped 1:1 to canonical tokens above
    ImVec4 canvas{};
    ImVec4 panel{};
    ImVec4 card{};
    ImVec4 card_hover{};
    ImVec4 hairline{};
    ImVec4 ink{};
    ImVec4 muted{};
    ImVec4 positive{};
    ImVec4 negative{};
    ImVec4 warning{};

    // Domain pitch & A4 paper preview colors
    ImVec4 pitch_grass{};
    ImVec4 pitch_lines{};
    ImVec4 paper_bg{};
    ImVec4 paper_ink{};
    ImVec4 paper_muted{};

    bool is_dark = true;

    static ImU32 toU32(const ImVec4& c) noexcept {
        return ImGui::ColorConvertFloat4ToU32(c);
    }
};

class ThemeManager {
public:
    Result<void> initialize(
        const std::filesystem::path& assets_dir,
        float dpi_scale,
        const std::string& theme_mode,
        const std::string& accent,
        const std::string& ui_language,
        float font_scale = 1.0f,
        UiDensity density = UiDensity::Comfortable
    );
    void shutdown() noexcept;

    void setThemeMode(const std::string& mode);
    void setAccent(const std::string& accent);
    void setDensity(UiDensity density);
    void setFontScale(float scale);
    void setLanguage(const std::string& lang_code);

    // Call before ImGui::NewFrame() to rebuild FreeType font atlas if scale or script changed.
    bool rebuildFontsIfNeeded();

    // Applies current palette & UiMetrics to ImGuiStyle, glClearColor, and Win32 titlebar.
    void applyToFrame(const GlContextManager& gl_ctx);

    const ThemePalette& palette() const noexcept { return palette_; }
    const UiMetrics& metrics() const noexcept { return metrics_; }
    const std::string& themeMode() const noexcept { return theme_mode_; }
    const std::string& accentName() const noexcept { return accent_name_; }
    UiDensity density() const noexcept { return density_; }
    float fontScale() const noexcept { return font_scale_; }
    float dpiScale() const noexcept { return dpi_scale_; }
    bool isDarkResolved() const noexcept { return palette_.is_dark; }

    // 4 clean Inter font roles (with tabular digits on body & caption, Lucide 16px merged into body)
    ImFont* fontBody() const noexcept { return font_body_; }
    ImFont* fontCaption() const noexcept { return font_caption_; }
    ImFont* fontPanelTitle() const noexcept { return font_panel_title_; }
    ImFont* fontEmptyTitle() const noexcept { return font_empty_title_; }

    // Compatibility aliases (zero monospace font anywhere)
    ImFont* fontRegular() const noexcept { return font_body_; }
    ImFont* fontBold() const noexcept { return font_panel_title_; }
    ImFont* fontMono() const noexcept { return font_body_; }

    ImTextureID activeLogoTextureId() const noexcept;

    // Reads HKCU AppsUseLightTheme live (returns true if Windows is in dark mode).
    static bool queryWindowsSystemDarkMode() noexcept;

    // Parses "#RRGGBB" into an ImVec4 for Coding Board category tags.
    static ImVec4 parseHexColor(const std::string& hex, const ImVec4& fallback) noexcept;

private:
    void recomputePalette();
    void recomputeMetrics();
    void buildFontsNow();
    static void applyTabularDigits(ImFont* font) noexcept;

    std::filesystem::path assets_dir_;
    float dpi_scale_ = 1.0f;
    float font_scale_ = 1.0f;
    UiDensity density_ = UiDensity::Comfortable;
    std::string theme_mode_ = "dark";
    std::string accent_name_ = "indigo";
    std::string active_language_ = "id";
    std::string loaded_font_script_ = "latin";
    float loaded_font_px_ = 0.0f;
    bool fonts_dirty_ = true;

    ThemePalette palette_;
    UiMetrics metrics_;
    GlTexture logo_dark_;
    GlTexture logo_light_;

    ImFont* font_body_ = nullptr;
    ImFont* font_caption_ = nullptr;
    ImFont* font_panel_title_ = nullptr;
    ImFont* font_empty_title_ = nullptr;
};

// Clean UI button & typography helpers with calibrated vertical/horizontal centering.
namespace Ui {

inline bool Button(const char* label, const ThemeManager& theme, float width = 0.0f, float height = 0.0f) {
    const float h = (height > 0.0f) ? height : theme.metrics().control_h;
    return ImGui::Button(label, ImVec2(width, h));
}

inline bool CompactButton(const char* label, const ThemeManager& theme, float width = 0.0f) {
    return ImGui::Button(label, ImVec2(width, theme.metrics().control_h_sm));
}

inline bool PrimaryButton(const char* label, const ThemeManager& theme, float width = 0.0f, float height = 0.0f) {
    const ThemePalette& pal = theme.palette();
    const float h = (height > 0.0f) ? height : theme.metrics().cta_h;
    ImGui::PushStyleColor(ImGuiCol_Button, pal.accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.accent_hover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.accent_active);
    ImGui::PushStyleColor(ImGuiCol_Text, pal.accent_text);
    ImGui::PushStyleColor(ImGuiCol_Border, pal.accent);
    const bool pressed = ImGui::Button(label, ImVec2(width, h));
    ImGui::PopStyleColor(5);
    return pressed;
}

inline bool IconButton(const char* label, const ThemeManager& theme, float size = 0.0f) {
    const float s = (size > 0.0f) ? size : theme.metrics().control_h_sm;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));
    const bool pressed = ImGui::Button(label, ImVec2(s, s));
    ImGui::PopStyleVar();
    return pressed;
}

inline void TextTabular(const ThemeManager& theme, const ImVec4& col, const char* text) {
    ImGui::PushFont(theme.fontBody());
    ImGui::TextColored(col, "%s", text);
    ImGui::PopFont();
}

// Dynamic bar height helpers derived from active font metrics (never hardcoded cramped heights).
inline float MainMenuBarHeight() noexcept {
    return std::ceil(ImGui::GetTextLineHeight() + 16.0f);
}

inline float NavBarHeight() noexcept {
    return std::ceil(ImGui::GetTextLineHeight() + 26.0f);
}

inline float TopChromeHeight() noexcept {
    return MainMenuBarHeight() + NavBarHeight();
}

inline float StatusBarHeight(const ThemeManager& theme) noexcept {
    return std::max(theme.metrics().status_bar_h, std::ceil(ImGui::GetTextLineHeight() + 14.0f));
}

// Unified comfortable padding & rounding helper for ALL popups, dropdowns, submenus, combos, and context menus.
inline void PushPopupStyle(const ThemeManager& theme) {
    const float s = theme.dpiScale();
    auto sc = [&](float px) -> float { return std::round(px * s); };
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(sc(10.0f), sc(8.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(sc(10.0f), sc(6.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(sc(8.0f), sc(5.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, sc(8.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1.0f);
}

inline void PopPopupStyle() {
    ImGui::PopStyleVar(5);
}

} // namespace Ui

} // namespace replaylark
