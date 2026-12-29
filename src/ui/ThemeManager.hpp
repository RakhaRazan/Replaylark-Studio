#pragma once

#include "core/Types.hpp"
#include "render/GlContextManager.hpp"

#include <imgui.h>

#include <filesystem>
#include <string>

namespace replaylark {

enum class UiDensity : int {
    Compact = 0,
    Comfortable = 1
};

struct ThemePalette {
    // 95% Neutral Vellum Studio Surfaces (Anti-Theme-Leak Rule)
    ImVec4 canvas{};
    ImVec4 panel{};
    ImVec4 card{};
    ImVec4 card_hover{};
    ImVec4 hairline{};
    ImVec4 ink{};
    ImVec4 muted{};

    // Active Accent (restricted to primary CTA, active indicators, focus rings)
    ImVec4 accent{};
    ImVec4 accent_hover{};
    ImVec4 accent_active{};
    ImVec4 accent_subtle{};
    ImVec4 accent_text{};

    // Brand highlight (Lark Pink for Indigo accent badges)
    ImVec4 lark_pink{};

    // Semantic status colors
    ImVec4 positive{};
    ImVec4 negative{};
    ImVec4 warning{};

    // Neutral video-safe pitch & A4 paper preview colors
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

    // Applies current palette to ImGuiStyle, glClearColor, and Win32 titlebar.
    void applyToFrame(const GlContextManager& gl_ctx);

    const ThemePalette& palette() const noexcept { return palette_; }
    const std::string& themeMode() const noexcept { return theme_mode_; }
    const std::string& accentName() const noexcept { return accent_name_; }
    UiDensity density() const noexcept { return density_; }
    float fontScale() const noexcept { return font_scale_; }
    bool isDarkResolved() const noexcept { return palette_.is_dark; }

    ImFont* fontRegular() const noexcept { return font_regular_; }
    ImFont* fontBold() const noexcept { return font_bold_; }
    ImFont* fontMono() const noexcept { return font_mono_; }

    ImTextureID activeLogoTextureId() const noexcept;

    // Reads HKCU AppsUseLightTheme live (returns true if Windows is in dark mode).
    static bool queryWindowsSystemDarkMode() noexcept;

    // Parses "#RRGGBB" into an ImVec4 for Coding Board category tags.
    static ImVec4 parseHexColor(const std::string& hex, const ImVec4& fallback) noexcept;

private:
    void recomputePalette();
    void buildFontsNow();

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
    GlTexture logo_dark_;
    GlTexture logo_light_;

    ImFont* font_regular_ = nullptr;
    ImFont* font_bold_ = nullptr;
    ImFont* font_mono_ = nullptr;
};

} // namespace replaylark
