#pragma once

#include "core/Types.hpp"
#include "data/ProjectDatabase.hpp"
#include "report/ReportDataAggregator.hpp"
#include "report/ReportSnapshotter.hpp"

#include <filesystem>
#include <string>

namespace replaylark::report {

enum class StoryboardLayout : int {
    TwoPerPage = 0,
    FourPerPage = 1
};

struct PdfRgb {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
};

struct PdfTemplateTheme {
    std::string id = "minimalist_light";
    std::string name = "Minimalist Light";
    PdfRgb page_bg{1.0f, 1.0f, 1.0f};
    PdfRgb card_bg{0.973f, 0.980f, 0.988f};
    PdfRgb ink_primary{0.059f, 0.090f, 0.165f};
    PdfRgb ink_muted{0.278f, 0.333f, 0.412f};
    PdfRgb accent{0.200f, 0.114f, 0.541f};
    PdfRgb accent_secondary{0.357f, 0.298f, 0.902f};
    PdfRgb accent_text{1.0f, 1.0f, 1.0f};
    PdfRgb border{0.886f, 0.910f, 0.941f};
    PdfRgb positive{0.086f, 0.639f, 0.290f};
    PdfRgb negative{0.863f, 0.149f, 0.149f};
    PdfRgb neutral{0.392f, 0.455f, 0.545f};
    PdfRgb qr_fg{0.059f, 0.090f, 0.165f};
    PdfRgb qr_bg{1.0f, 1.0f, 1.0f};

    static PdfTemplateTheme loadFromFile(const std::filesystem::path& json_path);
    static PdfTemplateTheme createMinimalistLight();
    static PdfTemplateTheme createDarkBrief();
};

struct PdfReportConfig {
    std::string report_id = "report_1";
    std::string title_override;
    std::string output_language = "en"; // Independent of active UI language
    std::string template_id = "minimalist_light"; // "minimalist_light" | "dark_brief"
    StoryboardLayout layout = StoryboardLayout::TwoPerPage;
    bool include_summary_charts = true;
    bool include_timestamps = true;
    bool include_qr = true;

    std::filesystem::path assets_dir;
    std::filesystem::path locales_dir;
    std::filesystem::path project_dir;
    std::filesystem::path club_logo_path;

    SnapshotOptions snapshot_options;
};

struct PdfExportResult {
    std::filesystem::path output_path;
    int page_count = 0;
    size_t file_size_bytes = 0;
};

class PdfReportWriter {
public:
    // Generates a multi-page A4 tactical PDF report atomically (checks free disk space,
    // streams to .tmp, atomically renames via MoveFileExW, and optionally persists
    // the report metadata in ProjectDatabase::pdf_reports).
    static Result<PdfExportResult> generatePdf(
        const ReportDataModel& model,
        const PdfReportConfig& config,
        const std::filesystem::path& out_path,
        ProjectDatabase* db = nullptr
    );
};

} // namespace replaylark::report
