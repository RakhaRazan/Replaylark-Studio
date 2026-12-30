#pragma once

#include "board2d/BoardDocument.hpp"
#include "core/LocalizationManager.hpp"
#include "core/Types.hpp"
#include "data/ProjectDatabase.hpp"
#include "render/GlContextManager.hpp"
#include "report/PdfReportWriter.hpp"
#include "report/ReportDataAggregator.hpp"
#include "report/ReportSnapshotter.hpp"
#include "ui/ThemeManager.hpp"

#include <filesystem>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace replaylark {

struct PdfReportPanelCallbacks {
    // Optional provider to capture a live video/telestration frame for preview or export.
    std::function<bool(
        const report::ReportItem& item,
        int width,
        int height,
        std::vector<uint8_t>& out_rgba
    )> video_frame_provider;

    // Triggered when user clicks primary accent "Export PDF Report" CTA.
    std::function<void(
        const report::ReportDataModel& model,
        const report::PdfReportConfig& config
    )> on_export_pdf_requested;

    std::function<void(const std::string&)> on_toast;
};

class PdfReportPanel {
public:
    PdfReportPanel() = default;
    ~PdfReportPanel() noexcept { shutdown(); }

    PdfReportPanel(const PdfReportPanel&) = delete;
    PdfReportPanel& operator=(const PdfReportPanel&) = delete;

    void initialize(
        const std::filesystem::path& assets_dir,
        const std::filesystem::path& locales_dir,
        const std::string& default_report_lang = "en"
    );
    void shutdown() noexcept;

    // Refreshes metrics and storyboard items from ProjectDatabase & Workspace 3 2D boards
    // while preserving user-written analyst notes, QR links, and cover edits.
    void refreshFromProject(
        const ProjectDatabase* db,
        const std::vector<board2d::BoardDocument>& board2d_docs,
        const std::filesystem::path& project_dir,
        bool preserve_edits = true
    );

    void setLastExportedPdfPath(const std::filesystem::path& path);
    void setOutputLanguage(const std::string& lang_code);
    void invalidateThumbnail(const std::string& item_id);
    void clearThumbnailCache() noexcept;

    // Renders the 3-column Workspace 4 UI inside the active ImGui window.
    void render(
        const ProjectDatabase* db,
        const std::vector<board2d::BoardDocument>& board2d_docs,
        const std::filesystem::path& project_dir,
        const ThemeManager& theme,
        const LocalizationManager& ui_i18n,
        float w,
        float h,
        const PdfReportPanelCallbacks& cb
    );

private:
    void renderLeftBuilderPanel(
        const ProjectDatabase* db,
        const std::vector<board2d::BoardDocument>& board2d_docs,
        const std::filesystem::path& project_dir,
        const ThemeManager& theme,
        const LocalizationManager& ui_i18n,
        const PdfReportPanelCallbacks& cb
    );

    void renderCenterA4Preview(
        const ThemeManager& theme,
        const LocalizationManager& ui_i18n,
        const PdfReportPanelCallbacks& cb
    );

    void renderRightNotesAndExportPanel(
        const ThemeManager& theme,
        const LocalizationManager& ui_i18n,
        const PdfReportPanelCallbacks& cb
    );

    void ensurePreviewLanguageLoaded();
    void loadClubLogoTexture(const std::filesystem::path& path);
    const GlTexture* getOrCapturePreviewThumbnail(
        const report::ReportItem& item,
        const PdfReportPanelCallbacks& cb
    );

    int computeTotalPages() const noexcept;
    std::vector<size_t> includedItemIndices() const;
    report::PdfTemplateTheme activeTemplateTheme() const;

    static ImU32 rgbToU32(report::PdfRgb c, float alpha = 1.0f) noexcept;
    static std::filesystem::path showOpenLogoDialog();
    static void openPathInShell(const std::filesystem::path& path);
    static bool isLikelyValidUrl(const std::string& url) noexcept;

    std::filesystem::path assets_dir_;
    std::filesystem::path locales_dir_;
    std::filesystem::path project_dir_;

    report::ReportDataModel model_;
    report::PdfReportConfig config_;
    report::PdfTemplateTheme light_theme_;
    report::PdfTemplateTheme dark_theme_;

    // Independent PDF output language localization for live A4 preview
    std::vector<std::string> available_locales_;
    LocalizationManager preview_i18n_;
    std::string loaded_preview_lang_;

    // Preview & selection state
    int current_page_ = 1;
    bool fit_width_mode_ = false;
    std::string selected_item_id_;
    std::filesystem::path last_exported_pdf_path_;
    bool cover_edited_ = false;

    // Lazy-cached OpenGL textures (strict RAII, cleared in shutdown())
    GlTexture logo_tex_;
    std::unordered_map<std::string, GlTexture> thumb_cache_;

    // Input text buffers
    char title_buf_[128] = {};
    char home_buf_[64] = {};
    char away_buf_[64] = {};
    char date_buf_[32] = {};
    char filter_buf_[64] = {};

    std::string synced_item_id_;
    char item_title_buf_[128] = {};
    char item_notes_buf_[1024] = {};
    char item_qr_buf_[256] = {};
};

} // namespace replaylark
