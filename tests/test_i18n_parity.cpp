#include "board2d/BoardDocument.hpp"
#include "core/LocalizationManager.hpp"
#include "report/PdfReportWriter.hpp"
#include "report/ReportDataAggregator.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <array>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace replaylark;
using json = nlohmann::json;

constexpr std::array<const char*, 13> kAllLocales = {{
    "en", "id", "es", "fr", "de", "it", "pt", "nl", "ru", "vi", "ja", "ko", "zh"
}};

void flattenKeys(
    const json& node,
    const std::string& prefix,
    std::map<std::string, std::string>& out
) {
    ASSERT_TRUE(node.is_object());
    for (const auto& [k, v] : node.items()) {
        const std::string key = prefix.empty() ? k : (prefix + "." + k);
        if (v.is_object()) {
            flattenKeys(v, key, out);
        } else {
            ASSERT_TRUE(v.is_string()) << "Non-string value at key: " << key;
            out[key] = v.get<std::string>();
        }
    }
}

std::string readRawFile(const std::filesystem::path& path) {
    std::ifstream ifs(path, std::ios::binary);
    EXPECT_TRUE(ifs.is_open()) << "Cannot open: " << path.string();
    std::ostringstream ss;
    ss << ifs.rdbuf();
    return ss.str();
}

TEST(I18nParityTest, All13LocalesHaveZeroMissingOrphanOrEmptyKeys) {
    const std::filesystem::path locales_dir = std::filesystem::path("assets") / "locales";
    ASSERT_TRUE(std::filesystem::exists(locales_dir / "en.json"));

    const std::string en_raw = readRawFile(locales_dir / "en.json");
    // Ensure no UTF-8 BOM.
    ASSERT_FALSE(en_raw.size() >= 3 &&
                 static_cast<unsigned char>(en_raw[0]) == 0xEF &&
                 static_cast<unsigned char>(en_raw[1]) == 0xBB &&
                 static_cast<unsigned char>(en_raw[2]) == 0xBF);

    const json en_json = json::parse(en_raw);
    std::map<std::string, std::string> en_keys;
    flattenKeys(en_json, "", en_keys);
    ASSERT_GT(en_keys.size(), 200u);

    for (const char* code : kAllLocales) {
        const std::filesystem::path p = locales_dir / (std::string(code) + ".json");
        ASSERT_TRUE(std::filesystem::exists(p)) << "Missing locale file: " << p.string();

        const std::string raw = readRawFile(p);
        ASSERT_FALSE(raw.size() >= 3 &&
                     static_cast<unsigned char>(raw[0]) == 0xEF &&
                     static_cast<unsigned char>(raw[1]) == 0xBB &&
                     static_cast<unsigned char>(raw[2]) == 0xBF)
            << "UTF-8 BOM detected in " << code << ".json";

        json doc;
        ASSERT_NO_THROW(doc = json::parse(raw)) << "Invalid JSON in " << code << ".json";

        ASSERT_TRUE(doc.contains("meta") && doc["meta"].is_object()) << code;
        EXPECT_EQ(doc["meta"].value("code", ""), std::string(code));
        EXPECT_EQ(doc["meta"].value("direction", ""), "ltr");
        EXPECT_FALSE(doc["meta"].value("native_name", "").empty()) << code;

        std::map<std::string, std::string> keys;
        flattenKeys(doc, "", keys);

        int missing_count = 0;
        int empty_count = 0;
        int orphan_count = 0;

        for (const auto& [k, _] : en_keys) {
            const auto it = keys.find(k);
            if (it == keys.end()) {
                ++missing_count;
                ADD_FAILURE() << code << ".json missing key: " << k;
            } else if (it->second.empty()) {
                ++empty_count;
                ADD_FAILURE() << code << ".json empty value for key: " << k;
            }
        }

        for (const auto& [k, _] : keys) {
            if (en_keys.find(k) == en_keys.end()) {
                ++orphan_count;
                ADD_FAILURE() << code << ".json orphan key not in en.json: " << k;
            }
        }

        EXPECT_EQ(missing_count, 0) << code;
        EXPECT_EQ(empty_count, 0) << code;
        EXPECT_EQ(orphan_count, 0) << code;
    }
}

TEST(I18nParityTest, AntiLeakGuardNeverRendersRawDottedKey) {
    const std::filesystem::path locales_dir = std::filesystem::path("assets") / "locales";
    LocalizationManager i18n;
    ASSERT_TRUE(i18n.initialize(locales_dir, "id").ok());

    const std::string fallback = i18n.tr("nonexistent.sample_key");
    EXPECT_EQ(fallback, "Sample Key");
    EXPECT_EQ(fallback.find('.'), std::string::npos);

    for (const char* code : kAllLocales) {
        ASSERT_TRUE(i18n.setLanguage(code).ok()) << "Failed to switch to " << code;
        EXPECT_EQ(i18n.activeKeyCount(), i18n.fallbackKeyCount()) << code;
        const std::string ready = i18n.tr("common.ready");
        EXPECT_FALSE(ready.empty()) << code;
        EXPECT_EQ(ready.find('.'), std::string::npos) << code;
    }
}

TEST(I18nParityTest, IndependentPdfOutputLanguageEnDeEsWhileUiIsId) {
    const std::filesystem::path assets_dir = std::filesystem::path("assets");
    const std::filesystem::path locales_dir = assets_dir / "locales";

    // UI stays in Bahasa Indonesia.
    LocalizationManager ui_i18n;
    ASSERT_TRUE(ui_i18n.initialize(locales_dir, "id").ok());
    EXPECT_EQ(ui_i18n.currentLanguage(), "id");

    report::ReportDataModel model;
    model.match.title = "Tactical Match Analysis";
    model.match.home_team = "Home FC";
    model.match.away_team = "Away United";
    model.match.match_date = "2026-05-12";
    model.match.total_clips = 4;
    model.positive_count = 2;
    model.negative_count = 1;
    model.neutral_count = 1;
    model.set_piece_count = 1;
    model.phase_counts["Attacking"] = 2;
    model.phase_counts["Defending"] = 2;

    const board2d::BoardDocument bdoc = board2d::BoardDocument::createDefault();
    model.board2d_docs.emplace(bdoc.id, bdoc);

    report::ReportItem item;
    item.id = "board_step_1";
    item.kind = report::ReportItemKind::Board2dKeyframe;
    item.title = "Build-up Progression";
    item.category = "Attacking";
    item.timestamp_label = "00:00:02";
    item.notes = "Breaking mid-block into final third.";
    item.board2d_doc_id = bdoc.id;
    item.board2d_step_index = 0;
    item.included = true;
    model.items.push_back(item);

    const std::filesystem::path tmp_dir =
        std::filesystem::temp_directory_path() / "replaylark_test_i18n_pdf";
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
    std::filesystem::create_directories(tmp_dir, ec);

    for (const char* pdf_lang : {"en", "de", "es"}) {
        report::PdfReportConfig cfg;
        cfg.assets_dir = assets_dir;
        cfg.locales_dir = locales_dir;
        cfg.project_dir = tmp_dir;
        cfg.output_language = pdf_lang;
        cfg.template_id = "minimalist_light";
        cfg.include_summary_charts = true;
        cfg.include_timestamps = true;
        cfg.include_qr = false;

        const std::filesystem::path out_pdf =
            tmp_dir / (std::string("report_") + pdf_lang + ".pdf");
        const auto res = report::PdfReportWriter::generatePdf(model, cfg, out_pdf);
        ASSERT_TRUE(res.ok()) << "PDF export failed for " << pdf_lang << ": " << res.error().message;
        EXPECT_GE(res.value().page_count, 3);
        ASSERT_TRUE(std::filesystem::exists(out_pdf));
        EXPECT_GT(std::filesystem::file_size(out_pdf), 4096u);

        std::ifstream ifs(out_pdf, std::ios::binary);
        char magic[5] = {};
        ASSERT_TRUE(ifs.read(magic, 5));
        EXPECT_EQ(std::string(magic, 5), "%PDF-");
    }

    // Confirm UI language remained untouched ("id").
    EXPECT_EQ(ui_i18n.currentLanguage(), "id");

    std::filesystem::remove_all(tmp_dir, ec);
}

} // namespace
