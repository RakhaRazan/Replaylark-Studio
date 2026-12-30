#include "report/PdfReportWriter.hpp"
#include "core/LocalizationManager.hpp"
#include "core/PortablePaths.hpp"
#include "third_party/qrcodegen/qrcodegen.hpp"

#include <hpdf.h>
#include <nlohmann/json.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace replaylark::report {

namespace {

constexpr float kA4WidthPt = 595.28f;
constexpr float kA4HeightPt = 841.89f;
constexpr float kMarginPt = 36.0f;

PdfRgb parseHexRgb(const std::string& hex, PdfRgb fallback) noexcept {
    if (hex.size() < 7 || hex[0] != '#') {
        return fallback;
    }
    auto hexVal = [](char ch) -> int {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
        if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
        return 0;
    };
    const int r = (hexVal(hex[1]) << 4) | hexVal(hex[2]);
    const int g = (hexVal(hex[3]) << 4) | hexVal(hex[4]);
    const int b = (hexVal(hex[5]) << 4) | hexVal(hex[6]);
    return PdfRgb{
        static_cast<float>(r) / 255.0f,
        static_cast<float>(g) / 255.0f,
        static_cast<float>(b) / 255.0f
    };
}

struct HpdfErrorState {
    HPDF_STATUS error_no = 0;
    HPDF_STATUS detail_no = 0;
};

void __stdcall hpdfErrorHandler(HPDF_STATUS error_no, HPDF_STATUS detail_no, void* user_data) {
    if (user_data != nullptr) {
        auto* st = static_cast<HpdfErrorState*>(user_data);
        st->error_no = error_no;
        st->detail_no = detail_no;
    }
}

// Strict RAII wrapper guaranteeing HPDF_Free on every exit path (Audit Gate A1).
class HpdfDocGuard {
public:
    HpdfDocGuard() {
        doc_ = HPDF_New(&hpdfErrorHandler, &err_);
    }
    ~HpdfDocGuard() noexcept {
        if (doc_ != nullptr) {
            HPDF_Free(doc_);
            doc_ = nullptr;
        }
    }

    HpdfDocGuard(const HpdfDocGuard&) = delete;
    HpdfDocGuard& operator=(const HpdfDocGuard&) = delete;

    HPDF_Doc raw() const noexcept { return doc_; }
    bool valid() const noexcept { return doc_ != nullptr; }
    const HpdfErrorState& lastError() const noexcept { return err_; }
    void clearError() noexcept {
        err_.error_no = 0;
        err_.detail_no = 0;
        if (doc_ != nullptr) {
            HPDF_ResetError(doc_);
        }
    }

private:
    HpdfErrorState err_{};
    HPDF_Doc doc_ = nullptr;
};

std::string sanitizeForFont(const std::string& text, bool utf8_supported) {
    if (utf8_supported) {
        return text;
    }
    std::string out;
    out.reserve(text.size());
    for (unsigned char ch : text) {
        if (ch >= 0x20 && ch <= 0x7E) {
            out.push_back(static_cast<char>(ch));
        } else if (ch == '\n' || ch == '\r' || ch == '\t') {
            out.push_back(' ');
        } else {
            out.push_back('?');
        }
    }
    return out;
}

void setFillRgb(HPDF_Page page, PdfRgb c) {
    HPDF_Page_SetRGBFill(page, c.r, c.g, c.b);
}

void setStrokeRgb(HPDF_Page page, PdfRgb c) {
    HPDF_Page_SetRGBStroke(page, c.r, c.g, c.b);
}

void fillRect(HPDF_Page page, float x, float y, float w, float h, PdfRgb c) {
    setFillRgb(page, c);
    HPDF_Page_Rectangle(page, x, y, w, h);
    HPDF_Page_Fill(page);
}

void strokeRect(HPDF_Page page, float x, float y, float w, float h, PdfRgb c, float lw = 0.75f) {
    HPDF_Page_SetLineWidth(page, lw);
    setStrokeRgb(page, c);
    HPDF_Page_Rectangle(page, x, y, w, h);
    HPDF_Page_Stroke(page);
}

void drawText(
    HPDF_Page page,
    HPDF_Font font,
    float size_pt,
    float x,
    float y,
    const std::string& text,
    PdfRgb color,
    bool utf8_supported
) {
    if (text.empty()) {
        return;
    }
    const std::string safe = sanitizeForFont(text, utf8_supported);
    HPDF_Page_BeginText(page);
    HPDF_Page_SetFontAndSize(page, font, size_pt);
    setFillRgb(page, color);
    HPDF_Page_TextOut(page, x, y, safe.c_str());
    HPDF_Page_EndText(page);
}

float measureTextWidth(HPDF_Page page, HPDF_Font font, float size_pt, const std::string& text, bool utf8_supported) {
    if (text.empty()) {
        return 0.0f;
    }
    const std::string safe = sanitizeForFont(text, utf8_supported);
    HPDF_Page_SetFontAndSize(page, font, size_pt);
    return HPDF_Page_TextWidth(page, safe.c_str());
}

std::vector<std::string> wrapTextLines(
    HPDF_Page page,
    HPDF_Font font,
    float size_pt,
    const std::string& text,
    float max_width_pt,
    bool utf8_supported
) {
    std::vector<std::string> lines;
    if (text.empty() || max_width_pt <= 12.0f) {
        return lines;
    }

    const std::string safe = sanitizeForFont(text, utf8_supported);
    std::istringstream para_stream(safe);
    std::string paragraph;
    while (std::getline(para_stream, paragraph)) {
        if (paragraph.empty()) {
            lines.emplace_back();
            continue;
        }
        std::istringstream word_stream(paragraph);
        std::string word;
        std::string current;
        while (word_stream >> word) {
            const std::string cand = current.empty() ? word : (current + " " + word);
            if (measureTextWidth(page, font, size_pt, cand, utf8_supported) <= max_width_pt) {
                current = cand;
            } else {
                if (!current.empty()) {
                    lines.push_back(current);
                    current.clear();
                }
                // Hard-split single overlong token if needed.
                if (measureTextWidth(page, font, size_pt, word, utf8_supported) <= max_width_pt) {
                    current = word;
                } else {
                    std::string chunk;
                    for (char ch : word) {
                        std::string next = chunk + ch;
                        if (measureTextWidth(page, font, size_pt, next, utf8_supported) > max_width_pt && !chunk.empty()) {
                            lines.push_back(chunk);
                            chunk.assign(1, ch);
                        } else {
                            chunk = std::move(next);
                        }
                    }
                    current = std::move(chunk);
                }
            }
        }
        if (!current.empty()) {
            lines.push_back(current);
        }
    }
    return lines;
}

std::string ellipsizeTextToWidth(
    HPDF_Page page,
    HPDF_Font font,
    float size_pt,
    const std::string& text,
    float max_width_pt,
    bool utf8_supported
) {
    if (text.empty() || max_width_pt <= 12.0f) {
        return {};
    }
    const std::string safe = sanitizeForFont(text, utf8_supported);
    if (measureTextWidth(page, font, size_pt, safe, utf8_supported) <= max_width_pt) {
        return safe;
    }
    const std::string ellipsis = "...";
    const float ellipsis_w = measureTextWidth(page, font, size_pt, ellipsis, utf8_supported);
    if (ellipsis_w >= max_width_pt) {
        return ellipsis;
    }

    size_t len = safe.size();
    while (len > 0) {
        // Step back one full UTF-8 codepoint.
        --len;
        while (len > 0 && (static_cast<unsigned char>(safe[len]) & 0xC0u) == 0x80u) {
            --len;
        }
        std::string trimmed = safe.substr(0, len);
        while (!trimmed.empty() && trimmed.back() == ' ') {
            trimmed.pop_back();
        }
        const std::string cand = trimmed + ellipsis;
        if (measureTextWidth(page, font, size_pt, cand, utf8_supported) <= max_width_pt) {
            return cand;
        }
    }
    return ellipsis;
}

std::string toLowerAsciiKey(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

std::string localizeTacticalLabel(
    const LocalizationManager& i18n,
    const std::string& raw_label,
    const std::string& output_lang
) {
    if (raw_label.empty()) {
        return raw_label;
    }
    // 1. Check active i18n dictionary first using canonical slug keys.
    std::string slug;
    slug.reserve(raw_label.size());
    for (unsigned char ch : raw_label) {
        if (std::isalnum(ch)) {
            slug.push_back(static_cast<char>(std::tolower(ch)));
        } else if (ch == ' ' || ch == '-' || ch == '_') {
            if (slug.empty() || slug.back() != '_') {
                slug.push_back('_');
            }
        }
    }
    while (!slug.empty() && slug.back() == '_') {
        slug.pop_back();
    }

    const std::string candidates[3] = {
        "report.phase_" + slug,
        "tag." + slug,
        "phase." + slug
    };
    for (const auto& key : candidates) {
        if (i18n.hasKey(key)) {
            return i18n.tr(key);
        }
    }

    // 2. Built-in localized mapping for standard Pro_Tactical phases and tags.
    const std::string lang = toLowerAsciiKey(output_lang);
    if (lang.empty() || lang == "en" || lang.rfind("en-", 0) == 0 || lang.rfind("en_", 0) == 0) {
        return raw_label;
    }

    struct StandardEntry {
        const char* slug;
        const char* id_str;
        const char* es_str;
        const char* fr_str;
        const char* de_str;
        const char* pt_str;
        const char* it_str;
    };
    static constexpr StandardEntry kTable[] = {
        {"attacking",   "Menyerang",          "Ataque",           "Attaque",          "Angriff",        "Ataque",           "Attacco"},
        {"defending",   "Bertahan",           "Defensa",          "Defense",          "Verteidigung",   "Defesa",           "Difesa"},
        {"transition",  "Transisi",           "Transicion",       "Transition",       "Umschaltspiel",  "Transicao",        "Transizione"},
        {"set_pieces",  "Bola Mati",          "Balon Parado",     "Coups de Pied",    "Standards",      "Bola Parada",      "Palle Inattive"},
        {"buildup",     "Membangun Serangan", "Salida de Balon",  "Construction",     "Spielaufbau",    "Construcao",       "Costruzione"},
        {"progression", "Progresi",           "Progresion",       "Progression",      "Spielvortrag",   "Progressao",       "Progressione"},
        {"final_third", "Sepertiga Akhir",    "Ultimo Tercio",    "Dernier Tiers",    "Letztes Drittel","Ultimo Terco",     "Ultimo Terzo"},
        {"mid_block",   "Blok Menengah",      "Bloque Medio",     "Bloc Median",      "Mittelfeldpress","Bloco Medio",      "Blocco Medio"},
        {"key_play",    "Permainan Kunci",    "Jugada Clave",     "Action Cle",       "Schlusselszene", "Jogada Chave",     "Azione Chiave"},
        {"shot",        "Tembakan",           "Disparo",          "Tir",              "Abschluss",      "Finalizacao",      "Tiro"}
    };

    for (const auto& entry : kTable) {
        if (slug == entry.slug) {
            if (lang == "id" || lang.rfind("id-", 0) == 0) return entry.id_str;
            if (lang == "es" || lang.rfind("es-", 0) == 0) return entry.es_str;
            if (lang == "fr" || lang.rfind("fr-", 0) == 0) return entry.fr_str;
            if (lang == "de" || lang.rfind("de-", 0) == 0) return entry.de_str;
            if (lang == "pt" || lang.rfind("pt-", 0) == 0) return entry.pt_str;
            if (lang == "it" || lang.rfind("it-", 0) == 0) return entry.it_str;
            break;
        }
    }
    return raw_label;
}

void drawVectorQrCode(
    HPDF_Page page,
    const std::string& url,
    float x,
    float y,
    float box_size_pt,
    const PdfTemplateTheme& theme
) {
    if (url.empty() || box_size_pt < 20.0f) {
        return;
    }
    const qrcodegen::QrCode qr = qrcodegen::QrCode::encodeText(url, qrcodegen::EccLevel::Medium);
    if (!qr.valid()) {
        return;
    }

    // Crisp white quiet zone around modules.
    fillRect(page, x, y, box_size_pt, box_size_pt, theme.qr_bg);
    strokeRect(page, x, y, box_size_pt, box_size_pt, theme.border, 0.5f);

    const int n = qr.size();
    const float quiet = 2.5f;
    const float inner = std::max(8.0f, box_size_pt - quiet * 2.0f);
    const float cell = inner / static_cast<float>(n);

    setFillRgb(page, theme.qr_fg);
    for (int row = 0; row < n; ++row) {
        for (int col = 0; col < n; ++col) {
            if (qr.getModule(col, row)) {
                const float mx = x + quiet + static_cast<float>(col) * cell;
                // PDF Y-axis grows upward, so row 0 sits at the top of the box.
                const float my = y + box_size_pt - quiet - static_cast<float>(row + 1) * cell;
                HPDF_Page_Rectangle(page, mx, my, cell + 0.08f, cell + 0.08f);
            }
        }
    }
    HPDF_Page_Fill(page);
}

HPDF_Page addStyledA4Page(
    HPDF_Doc pdf,
    const PdfTemplateTheme& theme,
    HPDF_Font font_reg,
    const LocalizationManager& i18n,
    int page_num,
    bool utf8_supported
) {
    HPDF_Page page = HPDF_AddPage(pdf);
    HPDF_Page_SetWidth(page, kA4WidthPt);
    HPDF_Page_SetHeight(page, kA4HeightPt);

    // Page background
    fillRect(page, 0.0f, 0.0f, kA4WidthPt, kA4HeightPt, theme.page_bg);

    // Subtle footer rule + Replaylark brand mark + page number
    const float fy = 26.0f;
    HPDF_Page_SetLineWidth(page, 0.5f);
    setStrokeRgb(page, theme.border);
    HPDF_Page_MoveTo(page, kMarginPt, fy + 10.0f);
    HPDF_Page_LineTo(page, kA4WidthPt - kMarginPt, fy + 10.0f);
    HPDF_Page_Stroke(page);

    drawText(page, font_reg, 8.0f, kMarginPt, fy - 2.0f, i18n.tr("report.footer_brand"), theme.ink_muted, utf8_supported);
    const std::string pg_txt = i18n.tr("report.page_label") + " " + std::to_string(page_num);
    const float pg_w = measureTextWidth(page, font_reg, 8.0f, pg_txt, utf8_supported);
    drawText(page, font_reg, 8.0f, kA4WidthPt - kMarginPt - pg_w, fy - 2.0f, pg_txt, theme.ink_muted, utf8_supported);

    return page;
}

HPDF_Image loadLogoImageToPdf(
    HPDF_Doc pdf,
    const std::filesystem::path& logo_path,
    PdfRgb page_bg_rgb
) {
    if (logo_path.empty()) {
        return nullptr;
    }

    // Prefer crisp 256px brand logo if a legacy 64px filename is supplied.
    std::filesystem::path resolved_path = logo_path;
    {
        const std::string fname_l = toLowerAsciiKey(resolved_path.filename().string());
        if (fname_l == "logo_dark.png" || fname_l == "logo_light.png") {
            const std::string hi_name = (fname_l == "logo_light.png")
                ? "logo_light_256.png"
                : "logo_dark_256.png";
            const std::filesystem::path hi_candidate = resolved_path.parent_path() / hi_name;
            std::error_code ec;
            if (std::filesystem::exists(hi_candidate, ec) && !ec) {
                resolved_path = hi_candidate;
            }
        }
    }
    if (!std::filesystem::exists(resolved_path)) {
        return nullptr;
    }

    // Load via OpenCV preserving RGBA alpha (handles UTF-16 Unicode paths safely).
    std::ifstream ifs(resolved_path, std::ios::binary);
    if (!ifs.is_open()) {
        return nullptr;
    }
    std::vector<uint8_t> raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    if (raw.empty()) {
        return nullptr;
    }
    cv::Mat img = cv::imdecode(raw, cv::IMREAD_UNCHANGED);
    if (img.empty()) {
        return nullptr;
    }

    // Composite transparent RGBA logos onto solid page_bg BGR canvas before JPEG encoding
    // so rounded brand icons have zero black square corners on Light or Dark covers.
    cv::Mat bgr;
    if (img.channels() == 4) {
        const float bg_b = std::clamp(page_bg_rgb.b, 0.0f, 1.0f) * 255.0f;
        const float bg_g = std::clamp(page_bg_rgb.g, 0.0f, 1.0f) * 255.0f;
        const float bg_r = std::clamp(page_bg_rgb.r, 0.0f, 1.0f) * 255.0f;
        bgr.create(img.rows, img.cols, CV_8UC3);
        for (int y = 0; y < img.rows; ++y) {
            const uint8_t* srow = img.ptr<uint8_t>(y);
            uint8_t* drow = bgr.ptr<uint8_t>(y);
            for (int x = 0; x < img.cols; ++x) {
                const int sx = x * 4;
                const int dx = x * 3;
                const float a = static_cast<float>(srow[sx + 3]) / 255.0f;
                const float inv_a = 1.0f - a;
                drow[dx + 0] = static_cast<uint8_t>(std::clamp(std::lround(static_cast<float>(srow[sx + 0]) * a + bg_b * inv_a), 0L, 255L));
                drow[dx + 1] = static_cast<uint8_t>(std::clamp(std::lround(static_cast<float>(srow[sx + 1]) * a + bg_g * inv_a), 0L, 255L));
                drow[dx + 2] = static_cast<uint8_t>(std::clamp(std::lround(static_cast<float>(srow[sx + 2]) * a + bg_r * inv_a), 0L, 255L));
            }
        }
    } else if (img.channels() == 3) {
        bgr = img;
    } else if (img.channels() == 1) {
        cv::cvtColor(img, bgr, cv::COLOR_GRAY2BGR);
    } else {
        return nullptr;
    }

    std::vector<uint8_t> jpg;
    if (!cv::imencode(".jpg", bgr, jpg, {cv::IMWRITE_JPEG_QUALITY, 95}) || jpg.empty()) {
        return nullptr;
    }
    return HPDF_LoadJpegImageFromMem(pdf, jpg.data(), static_cast<HPDF_UINT>(jpg.size()));
}

std::string formatCurrentIsoDate() {
    const std::time_t now = std::time(nullptr);
    std::tm tm_now{};
    ::localtime_s(&tm_now, &now);
    char buf[32] = {};
    std::snprintf(
        buf,
        sizeof(buf),
        "%04d-%02d-%02d",
        tm_now.tm_year + 1900,
        tm_now.tm_mon + 1,
        tm_now.tm_mday
    );
    return std::string(buf);
}

std::filesystem::path resolveCoverLogoPath(
    const PdfReportConfig& config,
    bool prefer_light_icon
) {
    std::error_code ec;
    if (!config.club_logo_path.empty() && std::filesystem::exists(config.club_logo_path, ec) && !ec) {
        return config.club_logo_path;
    }
    const std::wstring primary_name = prefer_light_icon ? L"logo_dark_256.png" : L"logo_light_256.png";
    const std::wstring fallback_name = prefer_light_icon ? L"logo_light_256.png" : L"logo_dark_256.png";
    std::vector<std::filesystem::path> candidates;
    if (!config.assets_dir.empty()) {
        candidates.push_back(config.assets_dir / L"icons" / primary_name);
        candidates.push_back(config.assets_dir / L"icons" / fallback_name);
    }
    candidates.emplace_back(std::filesystem::path(L"assets") / L"icons" / primary_name);
    candidates.emplace_back(std::filesystem::path(L"assets") / L"icons" / fallback_name);
    for (const auto& c : candidates) {
        if (std::filesystem::exists(c, ec) && !ec) {
            return c;
        }
    }
    return {};
}

} // namespace

PdfTemplateTheme PdfTemplateTheme::createMinimalistLight() {
    return PdfTemplateTheme{};
}

PdfTemplateTheme PdfTemplateTheme::createDarkBrief() {
    PdfTemplateTheme t;
    t.id = "dark_brief";
    t.name = "Dark Brief";
    t.page_bg = parseHexRgb("#0F1012", t.page_bg);
    t.card_bg = parseHexRgb("#181A1D", t.card_bg);
    t.ink_primary = parseHexRgb("#F3F4F6", t.ink_primary);
    t.ink_muted = parseHexRgb("#9CA3AF", t.ink_muted);
    t.accent = parseHexRgb("#5B4CE6", t.accent);
    t.accent_secondary = parseHexRgb("#F8B4CB", t.accent_secondary);
    t.accent_text = parseHexRgb("#FFFFFF", t.accent_text);
    t.border = parseHexRgb("#2A2D34", t.border);
    t.positive = parseHexRgb("#22C55E", t.positive);
    t.negative = parseHexRgb("#EF4444", t.negative);
    t.neutral = parseHexRgb("#94A3B8", t.neutral);
    t.qr_fg = parseHexRgb("#0F1012", t.qr_fg);
    t.qr_bg = parseHexRgb("#FFFFFF", t.qr_bg);
    return t;
}

PdfTemplateTheme PdfTemplateTheme::loadFromFile(const std::filesystem::path& json_path) {
    PdfTemplateTheme t = createMinimalistLight();
    if (json_path.empty() || !std::filesystem::exists(json_path)) {
        return t;
    }
    try {
        std::ifstream ifs(json_path);
        if (!ifs.is_open()) {
            return t;
        }
        const auto j = nlohmann::json::parse(ifs);
        if (!j.is_object()) {
            return t;
        }
        t.id = j.value("id", t.id);
        t.name = j.value("name", t.name);
        if (j.contains("colors") && j["colors"].is_object()) {
            const auto& c = j["colors"];
            t.page_bg = parseHexRgb(c.value("page_bg", ""), t.page_bg);
            t.card_bg = parseHexRgb(c.value("card_bg", ""), t.card_bg);
            t.ink_primary = parseHexRgb(c.value("ink_primary", ""), t.ink_primary);
            t.ink_muted = parseHexRgb(c.value("ink_muted", ""), t.ink_muted);
            t.accent = parseHexRgb(c.value("accent", ""), t.accent);
            t.accent_secondary = parseHexRgb(c.value("accent_secondary", ""), t.accent_secondary);
            t.accent_text = parseHexRgb(c.value("accent_text", ""), t.accent_text);
            t.border = parseHexRgb(c.value("border", ""), t.border);
            t.positive = parseHexRgb(c.value("positive", ""), t.positive);
            t.negative = parseHexRgb(c.value("negative", ""), t.negative);
            t.neutral = parseHexRgb(c.value("neutral", ""), t.neutral);
            t.qr_fg = parseHexRgb(c.value("qr_fg", ""), t.qr_fg);
            t.qr_bg = parseHexRgb(c.value("qr_bg", ""), t.qr_bg);
        }
    } catch (...) {
    }
    return t;
}

Result<PdfExportResult> PdfReportWriter::generatePdf(
    const ReportDataModel& model,
    const PdfReportConfig& config,
    const std::filesystem::path& out_path,
    ProjectDatabase* db
) {
    if (out_path.empty()) {
        return Result<PdfExportResult>::failure(ErrorCode::InvalidArgument, "PDF output path is empty");
    }

    // 1. Sanitize target filename & check free disk space (Audit Gate A4).
    const std::filesystem::path parent_dir = out_path.has_parent_path()
        ? out_path.parent_path()
        : std::filesystem::current_path();
    std::error_code ec;
    std::filesystem::create_directories(parent_dir, ec);

    const std::wstring safe_file = PortablePaths::sanitizeNtfsFilename(out_path.filename().wstring());
    const std::filesystem::path target_path = parent_dir / (safe_file.empty() ? L"report.pdf" : safe_file);

    const auto disk_ok = PortablePaths::checkFreeDiskBytes(parent_dir, 4ull * 1024ull * 1024ull);
    if (disk_ok.ok() && !disk_ok.value()) {
        return Result<PdfExportResult>::failure(
            ErrorCode::OutOfDiskSpace,
            "Insufficient free disk space to write PDF report"
        );
    }

    // 2. Load independent output language dictionary (decoupled from active UI language).
    LocalizationManager i18n;
    const std::filesystem::path loc_dir = !config.locales_dir.empty()
        ? config.locales_dir
        : (!config.assets_dir.empty() ? (config.assets_dir / L"locales") : std::filesystem::path(L"assets/locales"));
    (void)i18n.initialize(loc_dir, config.output_language.empty() ? "en" : config.output_language);

    // 3. Load PDF template style.
    PdfTemplateTheme theme = (config.template_id == "dark_brief")
        ? PdfTemplateTheme::createDarkBrief()
        : PdfTemplateTheme::createMinimalistLight();
    if (!config.assets_dir.empty()) {
        const std::filesystem::path tpl_path = config.assets_dir / L"templates" / L"pdf_templates" /
            (config.template_id == "dark_brief" ? L"Dark_Brief.json" : L"Minimalist_Light.json");
        if (std::filesystem::exists(tpl_path)) {
            theme = PdfTemplateTheme::loadFromFile(tpl_path);
        }
    }

    // 4. Create RAII libharu document and resolve Unicode TTF fonts cleanly.
    HpdfDocGuard pdf_guard;
    if (!pdf_guard.valid()) {
        return Result<PdfExportResult>::failure(ErrorCode::InternalError, "HPDF_New failed");
    }
    HPDF_Doc pdf = pdf_guard.raw();
    HPDF_SetCompressionMode(pdf, HPDF_COMP_ALL);

    bool utf8_supported = false;
    HPDF_Font font_reg = nullptr;
    HPDF_Font font_bold = nullptr;

    if (HPDF_UseUTFEncodings(pdf) == HPDF_OK && HPDF_SetCurrentEncoder(pdf, "UTF-8") == HPDF_OK) {
        const std::string lang_l = toLowerAsciiKey(config.output_language);
        const bool prefer_inter = (
            lang_l.empty() || lang_l == "en" || lang_l == "id" || lang_l == "es" ||
            lang_l == "fr" || lang_l == "de" || lang_l == "pt" || lang_l == "it" ||
            lang_l == "nl" || lang_l == "tr" || lang_l == "pl"
        );
        std::vector<std::filesystem::path> reg_candidates;
        std::vector<std::filesystem::path> bold_candidates;
        if (prefer_inter) {
            if (!config.assets_dir.empty()) {
                reg_candidates.push_back(config.assets_dir / L"fonts" / L"Inter-Regular.ttf");
                reg_candidates.push_back(config.assets_dir / L"fonts" / L"Inter-SemiBold.ttf");
                bold_candidates.push_back(config.assets_dir / L"fonts" / L"Inter-SemiBold.ttf");
            }
            reg_candidates.emplace_back(L"assets/fonts/Inter-Regular.ttf");
            reg_candidates.emplace_back(L"assets/fonts/Inter-SemiBold.ttf");
            bold_candidates.emplace_back(L"assets/fonts/Inter-SemiBold.ttf");
        }
        reg_candidates.emplace_back(L"C:\\Windows\\Fonts\\segoeui.ttf");
        reg_candidates.emplace_back(L"C:\\Windows\\Fonts\\arial.ttf");
        reg_candidates.emplace_back(L"C:\\Windows\\Fonts\\calibri.ttf");
        bold_candidates.emplace_back(L"C:\\Windows\\Fonts\\segoeuib.ttf");
        bold_candidates.emplace_back(L"C:\\Windows\\Fonts\\arialbd.ttf");
        bold_candidates.emplace_back(L"C:\\Windows\\Fonts\\calibrib.ttf");

        for (const auto& path : reg_candidates) {
            if (std::filesystem::exists(path)) {
                const std::string p_str = path.string();
                const char* fname = HPDF_LoadTTFontFromFile(pdf, p_str.c_str(), HPDF_TRUE);
                if (fname != nullptr) {
                    font_reg = HPDF_GetFont(pdf, fname, "UTF-8");
                    if (font_reg != nullptr) {
                        utf8_supported = true;
                        break;
                    }
                }
                pdf_guard.clearError();
            }
        }
        for (const auto& path : bold_candidates) {
            if (std::filesystem::exists(path)) {
                const std::string p_str = path.string();
                const char* fname = HPDF_LoadTTFontFromFile(pdf, p_str.c_str(), HPDF_TRUE);
                if (fname != nullptr) {
                    font_bold = HPDF_GetFont(pdf, fname, "UTF-8");
                    if (font_bold != nullptr) {
                        break;
                    }
                }
                pdf_guard.clearError();
            }
        }
    }

    if (font_reg == nullptr) {
        pdf_guard.clearError();
        font_reg = HPDF_GetFont(pdf, "Helvetica", nullptr);
        utf8_supported = false;
    }
    if (font_bold == nullptr) {
        pdf_guard.clearError();
        font_bold = utf8_supported ? font_reg : HPDF_GetFont(pdf, "Helvetica-Bold", nullptr);
    }

    int page_count = 0;

    // Gather included storyboard items & snapshot options upfront so Page 1 hero preview
    // and Page 3+ storyboard cards reuse identical embedded HPDF_Image handles.
    std::vector<const ReportItem*> included_items;
    for (const auto& item : model.items) {
        if (item.included) {
            included_items.push_back(&item);
        }
    }

    SnapshotOptions snap_opts = config.snapshot_options;
    if (snap_opts.snapshot_cache_dir.empty() && !config.project_dir.empty()) {
        snap_opts.snapshot_cache_dir = config.project_dir / L"report_snapshots";
    }
    if (snap_opts.offline_placeholder_text.empty()) {
        snap_opts.offline_placeholder_text = i18n.tr("report.offline_placeholder");
    }

    std::unordered_map<std::string, HPDF_Image> embedded_images;
    auto getOrEmbedItemImage = [&](const ReportItem& item) -> HPDF_Image {
        const auto it = embedded_images.find(item.id);
        if (it != embedded_images.end()) {
            return it->second;
        }
        HPDF_Image img = nullptr;
        const auto snap_res = ReportSnapshotter::captureItemSnapshot(item, model, snap_opts);
        if (snap_res.ok() && !snap_res.value().jpeg_bytes.empty()) {
            img = HPDF_LoadJpegImageFromMem(
                pdf,
                snap_res.value().jpeg_bytes.data(),
                static_cast<HPDF_UINT>(snap_res.value().jpeg_bytes.size())
            );
        }
        embedded_images[item.id] = img;
        return img;
    };

    const std::string out_lang_l = toLowerAsciiKey(config.output_language);
    const bool is_id_out = (out_lang_l == "id" || out_lang_l.rfind("id-", 0) == 0);

    // =========================================================================
    // PAGE 1: EDITORIAL CLUB / MEDIA BRIEFING COVER PAGE
    // =========================================================================
    {
        ++page_count;
        HPDF_Page page = addStyledA4Page(pdf, theme, font_reg, i18n, page_count, utf8_supported);
        const float avail_w = kA4WidthPt - kMarginPt * 2.0f;

        // ---------------------------------------------------------------------
        // 1. Top Indigo Editorial Header Band (y = 720 .. 841.89)
        // ---------------------------------------------------------------------
        const float band_bottom = 720.0f;
        const float band_h = kA4HeightPt - band_bottom;
        fillRect(page, 0.0f, band_bottom, kA4WidthPt, band_h, theme.accent);
        fillRect(page, 0.0f, band_bottom - 3.5f, kA4WidthPt, 3.5f, theme.accent_secondary);

        float text_left_x = kMarginPt;
        const std::filesystem::path cover_logo = resolveCoverLogoPath(config, true);
        if (!cover_logo.empty()) {
            HPDF_Image logo_img = loadLogoImageToPdf(pdf, cover_logo, theme.accent);
            if (logo_img != nullptr) {
                const float lw = static_cast<float>(std::max<HPDF_UINT>(1, HPDF_Image_GetWidth(logo_img)));
                const float lh = static_cast<float>(std::max<HPDF_UINT>(1, HPDF_Image_GetHeight(logo_img)));
                float draw_h = 56.0f;
                float draw_w = draw_h * (lw / lh);
                if (draw_w > 78.0f) {
                    draw_w = 78.0f;
                    draw_h = draw_w * (lh / lw);
                }
                const float ly = band_bottom + (band_h - draw_h) * 0.5f;
                HPDF_Page_DrawImage(page, logo_img, kMarginPt, ly, draw_w, draw_h);
                text_left_x = kMarginPt + draw_w + 16.0f;
            }
        }

        const float header_text_w = std::max(120.0f, (kA4WidthPt - kMarginPt) - text_left_x);
        const std::string kicker = is_id_out ? "LAPORAN ANALISIS TAKTIKAL" : "TACTICAL MATCH BRIEFING";
        drawText(page, font_bold, 8.5f, text_left_x, kA4HeightPt - 34.0f, kicker, theme.accent_secondary, utf8_supported);

        const std::string title = !config.title_override.empty()
            ? config.title_override
            : (model.match.title.empty() ? i18n.tr("report.default_title") : model.match.title);
        const auto title_lines = wrapTextLines(page, font_bold, 20.0f, title, header_text_w, utf8_supported);
        if (title_lines.size() <= 1) {
            const std::string t0 = title_lines.empty()
                ? title
                : ellipsizeTextToWidth(page, font_bold, 20.0f, title_lines[0], header_text_w, utf8_supported);
            drawText(page, font_bold, 20.0f, text_left_x, kA4HeightPt - 64.0f, t0, theme.accent_text, utf8_supported);
        } else {
            drawText(page, font_bold, 18.0f, text_left_x, kA4HeightPt - 58.0f, title_lines[0], theme.accent_text, utf8_supported);
            std::string rest = title_lines[1];
            for (size_t ti = 2; ti < title_lines.size(); ++ti) {
                rest += " " + title_lines[ti];
            }
            const std::string t1 = ellipsizeTextToWidth(page, font_bold, 18.0f, rest, header_text_w, utf8_supported);
            drawText(page, font_bold, 18.0f, text_left_x, kA4HeightPt - 79.0f, t1, theme.accent_text, utf8_supported);
        }

        const std::string export_date = formatCurrentIsoDate();
        const std::string date_disp = model.match.match_date.empty() ? export_date : model.match.match_date;
        const std::string header_sub =
            (is_id_out ? "Ringkasan Eksekutif Pertandingan  |  " : "Executive Match Briefing  |  ") +
            date_disp;
        drawText(page, font_reg, 9.5f, text_left_x, band_bottom + 14.0f, header_sub, theme.accent_text, utf8_supported);

        // ---------------------------------------------------------------------
        // 2. Home vs Away Matchup Banner Box (y = 654 .. 702)
        // ---------------------------------------------------------------------
        const float matchup_y = 654.0f;
        const float matchup_h = 48.0f;
        fillRect(page, kMarginPt, matchup_y, avail_w, matchup_h, theme.card_bg);
        strokeRect(page, kMarginPt, matchup_y, avail_w, matchup_h, theme.border, 0.8f);
        fillRect(page, kMarginPt, matchup_y, 4.0f, matchup_h, theme.accent);
        fillRect(page, kMarginPt + avail_w - 4.0f, matchup_y, 4.0f, matchup_h, theme.negative);

        const std::string home_lbl = (model.match.home_team.empty() || model.match.home_team == "Home")
            ? i18n.tr("report.home_team")
            : model.match.home_team;
        const std::string away_lbl = (model.match.away_team.empty() || model.match.away_team == "Away")
            ? i18n.tr("report.away_team")
            : model.match.away_team;

        const float center_x = kMarginPt + avail_w * 0.5f;
        const float vs_w = 34.0f;
        const float vs_h = 22.0f;
        fillRect(page, center_x - vs_w * 0.5f, matchup_y + (matchup_h - vs_h) * 0.5f, vs_w, vs_h, theme.accent);
        const float vs_tw = measureTextWidth(page, font_bold, 9.5f, "VS", utf8_supported);
        drawText(page, font_bold, 9.5f, center_x - vs_tw * 0.5f, matchup_y + 20.5f, "VS", theme.accent_text, utf8_supported);

        const float side_w = (avail_w - vs_w) * 0.5f - 24.0f;
        const std::string home_fit = ellipsizeTextToWidth(page, font_bold, 13.5f, home_lbl, side_w, utf8_supported);
        const std::string away_fit = ellipsizeTextToWidth(page, font_bold, 13.5f, away_lbl, side_w, utf8_supported);

        drawText(page, font_reg, 7.5f, kMarginPt + 14.0f, matchup_y + 32.0f, is_id_out ? "TIM TUAN RUMAH" : "HOME TEAM", theme.ink_muted, utf8_supported);
        drawText(page, font_bold, 13.5f, kMarginPt + 14.0f, matchup_y + 13.0f, home_fit, theme.ink_primary, utf8_supported);

        const std::string away_cap = is_id_out ? "TIM TAMU" : "AWAY TEAM";
        const float away_cap_w = measureTextWidth(page, font_reg, 7.5f, away_cap, utf8_supported);
        const float away_fit_w = measureTextWidth(page, font_bold, 13.5f, away_fit, utf8_supported);
        drawText(page, font_reg, 7.5f, kMarginPt + avail_w - 14.0f - away_cap_w, matchup_y + 32.0f, away_cap, theme.ink_muted, utf8_supported);
        drawText(page, font_bold, 13.5f, kMarginPt + avail_w - 14.0f - away_fit_w, matchup_y + 13.0f, away_fit, theme.ink_primary, utf8_supported);

        // ---------------------------------------------------------------------
        // 3. Executive 4-Card KPI Row (y = 568 .. 640)
        // ---------------------------------------------------------------------
        const float kpi_y = 568.0f;
        const float kpi_h = 72.0f;
        const float kpi_gap = 10.0f;
        const float kpi_w = (avail_w - kpi_gap * 3.0f) * 0.25f;

        struct MetricCard {
            std::string label;
            size_t value;
            PdfRgb accent_col;
        };
        const MetricCard cards[4] = {
            {i18n.tr("report.total_clips"), model.match.total_clips, theme.accent},
            {i18n.tr("report.positive"),    model.positive_count,    theme.positive},
            {i18n.tr("report.negative"),    model.negative_count,    theme.negative},
            {i18n.tr("report.set_pieces"),  model.set_piece_count,   theme.accent_secondary}
        };

        for (int i = 0; i < 4; ++i) {
            const float cx = kMarginPt + static_cast<float>(i) * (kpi_w + kpi_gap);
            fillRect(page, cx, kpi_y, kpi_w, kpi_h, theme.card_bg);
            strokeRect(page, cx, kpi_y, kpi_w, kpi_h, theme.border, 0.8f);
            fillRect(page, cx, kpi_y + kpi_h - 3.5f, kpi_w, 3.5f, cards[i].accent_col);

            drawText(page, font_bold, 22.0f, cx + 12.0f, kpi_y + 30.0f, std::to_string(cards[i].value), theme.ink_primary, utf8_supported);
            const std::string lbl_fit = ellipsizeTextToWidth(page, font_reg, 9.0f, cards[i].label, kpi_w - 24.0f, utf8_supported);
            drawText(page, font_reg, 9.0f, cx + 12.0f, kpi_y + 12.0f, lbl_fit, theme.ink_muted, utf8_supported);
        }

        // ---------------------------------------------------------------------
        // 4. Phase Distribution Mini-Chart & Key Takeaways (y = 408 .. 554)
        // ---------------------------------------------------------------------
        const float mid_y = 408.0f;
        const float mid_h = 146.0f;
        const float mid_gap = 12.0f;
        const float left_box_w = avail_w * 0.54f - mid_gap * 0.5f;
        const float right_box_w = avail_w - left_box_w - mid_gap;
        const float right_box_x = kMarginPt + left_box_w + mid_gap;

        // Left Card: Phase Distribution Vector Mini-Chart
        fillRect(page, kMarginPt, mid_y, left_box_w, mid_h, theme.card_bg);
        strokeRect(page, kMarginPt, mid_y, left_box_w, mid_h, theme.border, 0.8f);
        drawText(
            page,
            font_bold,
            10.0f,
            kMarginPt + 12.0f,
            mid_y + mid_h - 20.0f,
            is_id_out ? "Ringkasan Distribusi Fase" : "Phase Distribution Summary",
            theme.ink_primary,
            utf8_supported
        );

        std::vector<std::pair<std::string, size_t>> cover_phases(model.phase_counts.begin(), model.phase_counts.end());
        if (cover_phases.empty() && !included_items.empty()) {
            std::unordered_map<std::string, size_t> fallback_counts;
            for (const auto* it : included_items) {
                if (!it->category.empty()) {
                    ++fallback_counts[it->category];
                }
            }
            cover_phases.assign(fallback_counts.begin(), fallback_counts.end());
        }
        std::sort(cover_phases.begin(), cover_phases.end(), [](const auto& a, const auto& b) {
            return a.second > b.second;
        });

        size_t cover_max_p = 1;
        for (const auto& [_, v] : cover_phases) {
            cover_max_p = std::max(cover_max_p, v);
        }

        const float plbl_w = 96.0f;
        const float pbar_x = kMarginPt + 12.0f + plbl_w;
        const float pbar_max_w = std::max(40.0f, left_box_w - plbl_w - 46.0f);
        float py = mid_y + mid_h - 42.0f;
        const size_t shown_phases = std::min<size_t>(cover_phases.size(), 4);
        if (shown_phases == 0) {
            drawText(
                page,
                font_reg,
                8.5f,
                kMarginPt + 12.0f,
                py,
                is_id_out ? "Belum ada fase pertandingan ditandai." : "No match phases tagged yet.",
                theme.ink_muted,
                utf8_supported
            );
        } else {
            for (size_t i = 0; i < shown_phases; ++i) {
                const std::string loc_p = ellipsizeTextToWidth(
                    page,
                    font_reg,
                    8.5f,
                    localizeTacticalLabel(i18n, cover_phases[i].first, config.output_language),
                    plbl_w - 6.0f,
                    utf8_supported
                );
                drawText(page, font_reg, 8.5f, kMarginPt + 12.0f, py + 2.0f, loc_p, theme.ink_primary, utf8_supported);
                fillRect(page, pbar_x, py, pbar_max_w, 10.0f, theme.page_bg);
                const float bw = pbar_max_w * (static_cast<float>(cover_phases[i].second) / static_cast<float>(cover_max_p));
                fillRect(page, pbar_x, py, std::max(4.0f, bw), 10.0f, theme.accent);
                drawText(
                    page,
                    font_bold,
                    8.5f,
                    pbar_x + pbar_max_w + 8.0f,
                    py + 2.0f,
                    std::to_string(cover_phases[i].second),
                    theme.ink_primary,
                    utf8_supported
                );
                py -= 19.0f;
            }
        }

        // Sentiment proportion bar at bottom of Left Card
        const float sbar_y = mid_y + 24.0f;
        const float sbar_w = left_box_w - 24.0f;
        const size_t sent_sum = model.positive_count + model.negative_count + model.neutral_count;
        fillRect(page, kMarginPt + 12.0f, sbar_y, sbar_w, 7.0f, theme.page_bg);
        if (sent_sum > 0) {
            const float wp = sbar_w * (static_cast<float>(model.positive_count) / static_cast<float>(sent_sum));
            const float wn = sbar_w * (static_cast<float>(model.negative_count) / static_cast<float>(sent_sum));
            const float wu = std::max(0.0f, sbar_w - wp - wn);
            if (wp > 0.5f) fillRect(page, kMarginPt + 12.0f, sbar_y, wp, 7.0f, theme.positive);
            if (wn > 0.5f) fillRect(page, kMarginPt + 12.0f + wp, sbar_y, wn, 7.0f, theme.negative);
            if (wu > 0.5f) fillRect(page, kMarginPt + 12.0f + wp + wn, sbar_y, wu, 7.0f, theme.neutral);
        }
        strokeRect(page, kMarginPt + 12.0f, sbar_y, sbar_w, 7.0f, theme.border, 0.5f);
        const std::string sent_cap =
            i18n.tr("report.positive") + " " + std::to_string(model.positive_count) + "  |  " +
            i18n.tr("report.negative") + " " + std::to_string(model.negative_count) + "  |  " +
            i18n.tr("report.neutral") + " " + std::to_string(model.neutral_count);
        drawText(page, font_reg, 7.5f, kMarginPt + 12.0f, mid_y + 10.0f, sent_cap, theme.ink_muted, utf8_supported);

        // Right Card: Key Takeaways ("Catatan Utama")
        fillRect(page, right_box_x, mid_y, right_box_w, mid_h, theme.card_bg);
        strokeRect(page, right_box_x, mid_y, right_box_w, mid_h, theme.border, 0.8f);
        drawText(
            page,
            font_bold,
            10.0f,
            right_box_x + 12.0f,
            mid_y + mid_h - 20.0f,
            is_id_out ? "Catatan Utama" : "Key Takeaways",
            theme.ink_primary,
            utf8_supported
        );

        float ky = mid_y + mid_h - 40.0f;
        const float note_text_w = right_box_w - 32.0f;
        if (included_items.empty()) {
            const std::string empty_note = is_id_out
                ? "Tambahkan klip beranotasi atau papan taktik 2D di proyek untuk menampilkan poin analisis otomatis di sampul."
                : "Add annotated clips or 2D tactical boards to populate executive takeaways automatically on the cover.";
            const auto lines = wrapTextLines(page, font_reg, 8.5f, empty_note, right_box_w - 24.0f, utf8_supported);
            for (const auto& ln : lines) {
                if (ky < mid_y + 12.0f) break;
                drawText(page, font_reg, 8.5f, right_box_x + 12.0f, ky, ln, theme.ink_muted, utf8_supported);
                ky -= 12.0f;
            }
        } else {
            const size_t max_takeaways = std::min<size_t>(included_items.size(), 3);
            for (size_t ti = 0; ti < max_takeaways && ky > mid_y + 20.0f; ++ti) {
                const ReportItem& it = *included_items[ti];
                const PdfRgb dot_col = (it.sentiment_flag == SentimentFlag::Positive)
                    ? theme.positive
                    : (it.sentiment_flag == SentimentFlag::Negative ? theme.negative : theme.accent);
                fillRect(page, right_box_x + 12.0f, ky + 2.0f, 5.0f, 5.0f, dot_col);
                const std::string t_fit = ellipsizeTextToWidth(page, font_bold, 8.5f, it.title, note_text_w, utf8_supported);
                drawText(page, font_bold, 8.5f, right_box_x + 22.0f, ky, t_fit, theme.ink_primary, utf8_supported);
                ky -= 11.5f;
                const std::string detail = !it.notes.empty()
                    ? it.notes
                    : (localizeTacticalLabel(i18n, it.category, config.output_language) + " - " + it.timestamp_label);
                const std::string d_fit = ellipsizeTextToWidth(page, font_reg, 7.8f, detail, note_text_w, utf8_supported);
                drawText(page, font_reg, 7.8f, right_box_x + 22.0f, ky, d_fit, theme.ink_muted, utf8_supported);
                ky -= 19.0f;
            }
        }

        // ---------------------------------------------------------------------
        // 5. Featured 1- or 2-Frame Hero Preview Strip (y = 176 .. 394)
        // ---------------------------------------------------------------------
        const float hero_y = 176.0f;
        const float hero_h = 218.0f;
        fillRect(page, kMarginPt, hero_y, avail_w, hero_h, theme.card_bg);
        strokeRect(page, kMarginPt, hero_y, avail_w, hero_h, theme.border, 0.8f);

        drawText(
            page,
            font_bold,
            10.0f,
            kMarginPt + 12.0f,
            hero_y + hero_h - 20.0f,
            is_id_out ? "Sorotan Visual Utama" : "Featured Tactical Frames",
            theme.ink_primary,
            utf8_supported
        );

        std::vector<const ReportItem*> hero_items;
        const ReportItem* first_video = nullptr;
        const ReportItem* first_board = nullptr;
        for (const auto* it : included_items) {
            if (it->kind == ReportItemKind::VideoFrame && first_video == nullptr) {
                first_video = it;
            } else if (it->kind == ReportItemKind::Board2dKeyframe && first_board == nullptr) {
                first_board = it;
            }
        }
        if (first_video != nullptr && first_board != nullptr) {
            hero_items.push_back(first_video);
            hero_items.push_back(first_board);
        } else {
            for (size_t i = 0; i < std::min<size_t>(included_items.size(), 2); ++i) {
                hero_items.push_back(included_items[i]);
            }
        }

        const std::string hero_badge = std::to_string(hero_items.size()) +
            (is_id_out ? " pratinjau terpilih" : " featured previews");
        const float hb_w = measureTextWidth(page, font_reg, 8.0f, hero_badge, utf8_supported);
        drawText(page, font_reg, 8.0f, kMarginPt + avail_w - 12.0f - hb_w, hero_y + hero_h - 19.0f, hero_badge, theme.ink_muted, utf8_supported);

        if (hero_items.empty()) {
            const std::string ph = is_id_out
                ? "Pratinjau visual pertandingan & papan taktik akan muncul di area ini setelah adegan ditambahkan."
                : "Match telestration and 2D tactical board hero previews appear here once scenes are added.";
            const float ph_w = measureTextWidth(page, font_reg, 9.0f, ph, utf8_supported);
            drawText(
                page,
                font_reg,
                9.0f,
                kMarginPt + std::max(16.0f, (avail_w - ph_w) * 0.5f),
                hero_y + hero_h * 0.48f,
                ph,
                theme.ink_muted,
                utf8_supported
            );
        } else if (hero_items.size() == 1) {
            const ReportItem& it = *hero_items[0];
            HPDF_Image img = getOrEmbedItemImage(it);
            const float img_w = 272.0f;
            const float img_h = img_w * (9.0f / 16.0f);
            const float ix = kMarginPt + 12.0f;
            const float iy = hero_y + 24.0f;
            if (img != nullptr) {
                HPDF_Page_DrawImage(page, img, ix, iy, img_w, img_h);
            } else {
                fillRect(page, ix, iy, img_w, img_h, theme.page_bg);
            }
            strokeRect(page, ix, iy, img_w, img_h, theme.border, 0.6f);

            const float nx = ix + img_w + 14.0f;
            const float nw = (kMarginPt + avail_w - 12.0f) - nx;
            const std::string t_fit = ellipsizeTextToWidth(page, font_bold, 10.0f, it.title, nw, utf8_supported);
            drawText(page, font_bold, 10.0f, nx, iy + img_h - 14.0f, t_fit, theme.ink_primary, utf8_supported);
            const std::string meta = localizeTacticalLabel(i18n, it.category, config.output_language) + "  |  " + it.timestamp_label;
            drawText(page, font_reg, 8.0f, nx, iy + img_h - 28.0f, meta, theme.accent, utf8_supported);
            const auto nlines = wrapTextLines(page, font_reg, 8.5f, it.notes, nw, utf8_supported);
            float ny = iy + img_h - 46.0f;
            for (const auto& ln : nlines) {
                if (ny < iy + 8.0f) break;
                drawText(page, font_reg, 8.5f, nx, ny, ln, theme.ink_muted, utf8_supported);
                ny -= 12.0f;
            }
        } else {
            const float hgap = 12.0f;
            const float img_w = (avail_w - 24.0f - hgap) * 0.5f;
            const float img_h = img_w * (9.0f / 16.0f);
            const float iy = hero_y + 44.0f;
            for (size_t hi = 0; hi < 2; ++hi) {
                const ReportItem& it = *hero_items[hi];
                HPDF_Image img = getOrEmbedItemImage(it);
                const float ix = kMarginPt + 12.0f + static_cast<float>(hi) * (img_w + hgap);
                if (img != nullptr) {
                    HPDF_Page_DrawImage(page, img, ix, iy, img_w, img_h);
                } else {
                    fillRect(page, ix, iy, img_w, img_h, theme.page_bg);
                }
                strokeRect(page, ix, iy, img_w, img_h, theme.border, 0.6f);

                const std::string t_fit = ellipsizeTextToWidth(page, font_bold, 8.8f, it.title, img_w, utf8_supported);
                drawText(page, font_bold, 8.8f, ix, iy - 14.0f, t_fit, theme.ink_primary, utf8_supported);
                const std::string sub =
                    localizeTacticalLabel(i18n, it.category, config.output_language) + "  |  " + it.timestamp_label;
                drawText(page, font_reg, 7.8f, ix, iy - 27.0f, sub, theme.ink_muted, utf8_supported);
            }
        }

        // ---------------------------------------------------------------------
        // 6. Structured Metadata Box (y = 58 .. 162)
        // ---------------------------------------------------------------------
        const float meta_y = 58.0f;
        const float meta_h = 104.0f;
        fillRect(page, kMarginPt, meta_y, avail_w, meta_h, theme.card_bg);
        strokeRect(page, kMarginPt, meta_y, avail_w, meta_h, theme.border, 0.8f);
        fillRect(page, kMarginPt, meta_y + meta_h - 3.0f, avail_w, 3.0f, theme.accent);

        drawText(
            page,
            font_bold,
            9.5f,
            kMarginPt + 12.0f,
            meta_y + meta_h - 20.0f,
            is_id_out ? "Metadata Laporan" : "Report Metadata",
            theme.ink_primary,
            utf8_supported
        );

        size_t video_scene_count = 0;
        std::unordered_set<std::string> board_ids;
        for (const auto& [bid, _] : model.board2d_docs) {
            board_ids.insert(bid);
        }
        for (const auto* it : included_items) {
            if (it->kind == ReportItemKind::VideoFrame) {
                ++video_scene_count;
            } else if (it->kind == ReportItemKind::Board2dKeyframe && !it->board2d_doc_id.empty()) {
                board_ids.insert(it->board2d_doc_id);
            }
        }
        if (video_scene_count == 0) {
            video_scene_count = model.match.total_clips;
        }

        struct MetaCol {
            const char* label_id;
            const char* label_en;
            std::string value;
        };
        const MetaCol mcols[4] = {
            {"Analis",              "Analyst",         "Replaylark Studio"},
            {"Tanggal Ekspor",      "Export Date",     export_date},
            {"Jumlah Adegan",       "Video Scenes",    std::to_string(video_scene_count)},
            {"Jumlah Papan Taktik", "Tactical Boards", std::to_string(board_ids.size())}
        };
        const float mcol_w = (avail_w - 24.0f) * 0.25f;
        for (int ci = 0; ci < 4; ++ci) {
            const float mx = kMarginPt + 12.0f + static_cast<float>(ci) * mcol_w;
            drawText(
                page,
                font_reg,
                8.0f,
                mx,
                meta_y + 58.0f,
                is_id_out ? mcols[ci].label_id : mcols[ci].label_en,
                theme.ink_muted,
                utf8_supported
            );
            const std::string vfit = ellipsizeTextToWidth(page, font_bold, 11.0f, mcols[ci].value, mcol_w - 8.0f, utf8_supported);
            drawText(page, font_bold, 11.0f, mx, meta_y + 40.0f, vfit, theme.ink_primary, utf8_supported);
        }

        // Subtle divider + footer summary line inside metadata box
        HPDF_Page_SetLineWidth(page, 0.5f);
        setStrokeRgb(page, theme.border);
        HPDF_Page_MoveTo(page, kMarginPt + 12.0f, meta_y + 27.0f);
        HPDF_Page_LineTo(page, kMarginPt + avail_w - 12.0f, meta_y + 27.0f);
        HPDF_Page_Stroke(page);

        const std::string tpl_name = (config.template_id == "dark_brief") ? "Dark Brief" : "Minimalist Light";
        const std::string lang_disp = config.output_language.empty() ? "en" : config.output_language;
        const std::string meta_foot =
            (is_id_out ? "Templat: " : "Template: ") + tpl_name +
            "   |   " + (is_id_out ? "Bahasa: " : "Language: ") + lang_disp +
            "   |   " + (is_id_out ? "Total Item Storyboard: " : "Storyboard Items: ") + std::to_string(included_items.size());
        drawText(page, font_reg, 8.0f, kMarginPt + 12.0f, meta_y + 11.0f, meta_foot, theme.ink_muted, utf8_supported);
    }

    // =========================================================================
    // PAGE 2: TAGGING SUMMARY & NATIVE VECTOR CHARTS (Optional Toggle)
    // =========================================================================
    if (config.include_summary_charts) {
        ++page_count;
        HPDF_Page page = addStyledA4Page(pdf, theme, font_reg, i18n, page_count, utf8_supported);
        const float avail_w = kA4WidthPt - kMarginPt * 2.0f;

        float y = kA4HeightPt - 58.0f;
        drawText(page, font_bold, 18.0f, kMarginPt, y, i18n.tr("report.summary_title"), theme.ink_primary, utf8_supported);
        fillRect(page, kMarginPt, y - 10.0f, avail_w, 2.0f, theme.accent);
        y -= 36.0f;

        // 2A. Horizontal Bar Chart - Phase / Group Breakdown
        drawText(page, font_bold, 12.0f, kMarginPt, y, i18n.tr("report.phase_breakdown"), theme.ink_primary, utf8_supported);
        y -= 22.0f;

        std::vector<std::pair<std::string, size_t>> phases(model.phase_counts.begin(), model.phase_counts.end());
        std::sort(phases.begin(), phases.end(), [](const auto& a, const auto& b) {
            return a.second > b.second;
        });

        size_t max_phase = 1;
        for (const auto& [k, v] : phases) {
            max_phase = std::max(max_phase, v);
        }

        const float label_col_w = 140.0f;
        const float bar_max_w = avail_w - label_col_w - 52.0f;
        const size_t max_rows = std::min<size_t>(phases.size(), 8);
        for (size_t i = 0; i < max_rows; ++i) {
            const float row_y = y - static_cast<float>(i) * 24.0f;
            const std::string phase_lbl = ellipsizeTextToWidth(
                page,
                font_reg,
                9.5f,
                localizeTacticalLabel(i18n, phases[i].first, config.output_language),
                label_col_w - 8.0f,
                utf8_supported
            );
            drawText(page, font_reg, 9.5f, kMarginPt, row_y + 4.0f, phase_lbl, theme.ink_primary, utf8_supported);
            fillRect(page, kMarginPt + label_col_w, row_y, bar_max_w, 14.0f, theme.card_bg);
            const float bw = (static_cast<float>(phases[i].second) / static_cast<float>(max_phase)) * bar_max_w;
            fillRect(page, kMarginPt + label_col_w, row_y, std::max(4.0f, bw), 14.0f, theme.accent);
            drawText(
                page,
                font_bold,
                9.5f,
                kMarginPt + label_col_w + bar_max_w + 10.0f,
                row_y + 4.0f,
                std::to_string(phases[i].second),
                theme.ink_primary,
                utf8_supported
            );
        }
        y -= static_cast<float>(std::max<size_t>(1, max_rows)) * 24.0f + 26.0f;

        // 2B. Sentiment Distribution Stacked Bar
        drawText(page, font_bold, 12.0f, kMarginPt, y, i18n.tr("report.sentiment_distribution"), theme.ink_primary, utf8_supported);
        y -= 26.0f;

        const size_t sent_total = model.positive_count + model.negative_count + model.neutral_count;
        const float bar_h = 20.0f;
        fillRect(page, kMarginPt, y, avail_w, bar_h, theme.card_bg);
        if (sent_total > 0) {
            const float w_pos = avail_w * (static_cast<float>(model.positive_count) / static_cast<float>(sent_total));
            const float w_neg = avail_w * (static_cast<float>(model.negative_count) / static_cast<float>(sent_total));
            const float w_neu = std::max(0.0f, avail_w - w_pos - w_neg);
            if (w_pos > 0.5f) fillRect(page, kMarginPt, y, w_pos, bar_h, theme.positive);
            if (w_neg > 0.5f) fillRect(page, kMarginPt + w_pos, y, w_neg, bar_h, theme.negative);
            if (w_neu > 0.5f) fillRect(page, kMarginPt + w_pos + w_neg, y, w_neu, bar_h, theme.neutral);
        }
        strokeRect(page, kMarginPt, y, avail_w, bar_h, theme.border, 0.7f);
        y -= 18.0f;

        // Legend row
        auto drawLegend = [&](float lx, const std::string& lbl, size_t cnt, PdfRgb col) {
            fillRect(page, lx, y, 10.0f, 10.0f, col);
            drawText(page, font_reg, 9.0f, lx + 15.0f, y + 1.0f, lbl + ": " + std::to_string(cnt), theme.ink_muted, utf8_supported);
        };
        drawLegend(kMarginPt, i18n.tr("report.positive"), model.positive_count, theme.positive);
        drawLegend(kMarginPt + 160.0f, i18n.tr("report.negative"), model.negative_count, theme.negative);
        drawLegend(kMarginPt + 320.0f, i18n.tr("report.neutral"), model.neutral_count, theme.neutral);
        y -= 34.0f;

        // 2C. Top Event Labels Table
        drawText(page, font_bold, 12.0f, kMarginPt, y, i18n.tr("report.top_tags"), theme.ink_primary, utf8_supported);
        y -= 20.0f;

        std::vector<std::pair<std::string, size_t>> tags(model.tag_counts.begin(), model.tag_counts.end());
        std::sort(tags.begin(), tags.end(), [](const auto& a, const auto& b) {
            return a.second > b.second;
        });

        const size_t top_n = std::min<size_t>(tags.size(), 10);
        for (size_t i = 0; i < top_n; ++i) {
            const float row_y = y - static_cast<float>(i) * 22.0f;
            if (row_y < 60.0f) {
                break;
            }
            if (i % 2 == 0) {
                fillRect(page, kMarginPt, row_y - 4.0f, avail_w, 20.0f, theme.card_bg);
            }
            const std::string tag_lbl = localizeTacticalLabel(i18n, tags[i].first, config.output_language);
            drawText(page, font_reg, 9.5f, kMarginPt + 8.0f, row_y + 2.0f, tag_lbl, theme.ink_primary, utf8_supported);
            drawText(page, font_bold, 9.5f, kMarginPt + avail_w - 42.0f, row_y + 2.0f, std::to_string(tags[i].second), theme.accent, utf8_supported);
        }
    }

    // =========================================================================
    // PAGE 3+: ANNOTATED STORYBOARD SHEETS (2 per page or 4 per page)
    // =========================================================================
    const size_t per_page = (config.layout == StoryboardLayout::FourPerPage) ? 4u : 2u;
    const float avail_w = kA4WidthPt - kMarginPt * 2.0f;

    for (size_t idx = 0; idx < included_items.size(); idx += per_page) {
        ++page_count;
        HPDF_Page page = addStyledA4Page(pdf, theme, font_reg, i18n, page_count, utf8_supported);

        drawText(page, font_bold, 15.0f, kMarginPt, kA4HeightPt - 54.0f, i18n.tr("report.storyboard_title"), theme.ink_primary, utf8_supported);
        fillRect(page, kMarginPt, kA4HeightPt - 62.0f, avail_w, 1.5f, theme.accent);

        const float content_top = kA4HeightPt - 76.0f;
        const float content_bottom = 48.0f;
        const float content_h = content_top - content_bottom;

        for (size_t slot = 0; slot < per_page && (idx + slot) < included_items.size(); ++slot) {
            const ReportItem& item = *included_items[idx + slot];

            // Reuse cached snapshot if already embedded on Cover Page, otherwise capture now.
            HPDF_Image frame_img = getOrEmbedItemImage(item);

            const PdfRgb sent_col = (item.sentiment_flag == SentimentFlag::Positive)
                ? theme.positive
                : (item.sentiment_flag == SentimentFlag::Negative ? theme.negative : theme.neutral);

            if (config.layout == StoryboardLayout::TwoPerPage) {
                const float gap_y = 14.0f;
                const float card_h = (content_h - gap_y) * 0.5f;
                const float card_y = content_top - static_cast<float>(slot + 1) * card_h - static_cast<float>(slot) * gap_y;

                fillRect(page, kMarginPt, card_y, avail_w, card_h, theme.card_bg);
                strokeRect(page, kMarginPt, card_y, avail_w, card_h, theme.border, 0.8f);

                // Left 16:9 image area
                const float img_w = 300.0f;
                const float img_h = img_w * (9.0f / 16.0f);
                const float img_x = kMarginPt + 12.0f;
                const float img_y = card_y + card_h - img_h - 36.0f;

                // Top header inside card: Category badge + Title + Timestamp (width-clamped to avoid collision)
                fillRect(page, img_x, card_y + card_h - 24.0f, 8.0f, 12.0f, sent_col);
                float badge_w = 0.0f;
                if (config.include_timestamps) {
                    const std::string loc_cat = localizeTacticalLabel(i18n, item.category, config.output_language);
                    const std::string badge = loc_cat + "  |  " + item.timestamp_label;
                    badge_w = measureTextWidth(page, font_reg, 8.5f, badge, utf8_supported);
                    drawText(page, font_reg, 8.5f, kMarginPt + avail_w - badge_w - 12.0f, card_y + card_h - 21.0f, badge, theme.ink_muted, utf8_supported);
                }
                const float max_two_title_w = std::max(
                    60.0f,
                    avail_w - 24.0f - 14.0f - (config.include_timestamps ? (badge_w + 10.0f) : 0.0f)
                );
                const std::string safe_title = ellipsizeTextToWidth(page, font_bold, 11.0f, item.title, max_two_title_w, utf8_supported);
                drawText(page, font_bold, 11.0f, img_x + 14.0f, card_y + card_h - 22.0f, safe_title, theme.ink_primary, utf8_supported);

                if (frame_img != nullptr) {
                    HPDF_Page_DrawImage(page, frame_img, img_x, img_y, img_w, img_h);
                    strokeRect(page, img_x, img_y, img_w, img_h, theme.border, 0.5f);
                }

                // Right column: Analyst Notes + Optional Vector QR Code
                const float notes_x = img_x + img_w + 14.0f;
                const float notes_w = (kMarginPt + avail_w - 12.0f) - notes_x;
                float ny = card_y + card_h - 44.0f;

                drawText(page, font_bold, 9.0f, notes_x, ny, i18n.tr("report.notes_label"), theme.accent, utf8_supported);
                ny -= 14.0f;

                const bool draw_qr = config.include_qr && !item.optional_qr_url.empty();
                const float qr_size = draw_qr ? 64.0f : 0.0f;
                const float notes_min_y = card_y + 14.0f + (draw_qr ? (qr_size + 16.0f) : 0.0f);

                const auto lines = wrapTextLines(page, font_reg, 9.0f, item.notes, notes_w, utf8_supported);
                size_t line_i = 0;
                for (; line_i < lines.size() && ny >= notes_min_y; ++line_i) {
                    drawText(page, font_reg, 9.0f, notes_x, ny, lines[line_i], theme.ink_primary, utf8_supported);
                    ny -= 12.5f;
                }

                if (draw_qr) {
                    const float qr_x = kMarginPt + avail_w - 12.0f - qr_size;
                    const float qr_y = card_y + 12.0f;
                    drawVectorQrCode(page, item.optional_qr_url, qr_x, qr_y, qr_size, theme);
                    drawText(page, font_reg, 7.5f, notes_x, qr_y + 6.0f, i18n.tr("report.scan_clip_qr"), theme.ink_muted, utf8_supported);
                }

                // Overflow continuation page if analyst notes exceeded card height.
                if (line_i < lines.size()) {
                    ++page_count;
                    HPDF_Page cont = addStyledA4Page(pdf, theme, font_reg, i18n, page_count, utf8_supported);
                    float cy = kA4HeightPt - 64.0f;
                    drawText(cont, font_bold, 12.0f, kMarginPt, cy, item.title + " - " + i18n.tr("report.notes_label"), theme.ink_primary, utf8_supported);
                    cy -= 20.0f;
                    const auto cont_lines = wrapTextLines(cont, font_reg, 10.0f, item.notes, avail_w, utf8_supported);
                    for (size_t ci = line_i; ci < cont_lines.size() && cy > 54.0f; ++ci) {
                        drawText(cont, font_reg, 10.0f, kMarginPt, cy, cont_lines[ci], theme.ink_primary, utf8_supported);
                        cy -= 14.0f;
                    }
                }
            } else {
                // FourPerPage compact 2x2 grid
                const float gap = 12.0f;
                const float card_w = (avail_w - gap) * 0.5f;
                const float card_h = (content_h - gap) * 0.5f;
                const size_t col = slot % 2;
                const size_t row = slot / 2;
                const float card_x = kMarginPt + static_cast<float>(col) * (card_w + gap);
                const float card_y = content_top - static_cast<float>(row + 1) * card_h - static_cast<float>(row) * gap;

                fillRect(page, card_x, card_y, card_w, card_h, theme.card_bg);
                strokeRect(page, card_x, card_y, card_w, card_h, theme.border, 0.8f);

                const float pad = 10.0f;
                const float ts_width = config.include_timestamps
                    ? measureTextWidth(page, font_reg, 8.0f, item.timestamp_label, utf8_supported)
                    : 0.0f;
                const float max_title_w = std::max(
                    40.0f,
                    card_w - pad * 2.0f - 12.0f - (config.include_timestamps ? (ts_width + 8.0f) : 0.0f)
                );

                fillRect(page, card_x + pad, card_y + card_h - 20.0f, 6.0f, 10.0f, sent_col);
                if (config.include_timestamps) {
                    drawText(page, font_reg, 8.0f, card_x + card_w - pad - ts_width, card_y + card_h - 18.0f, item.timestamp_label, theme.ink_muted, utf8_supported);
                }

                // Wrap cleanly into up to 2 lines (ellipsizing line 2 if needed) so titles never
                // collide with timestamps or overflow card/page margins.
                const auto title_lines = wrapTextLines(page, font_bold, 9.5f, item.title, max_title_w, utf8_supported);
                float header_h = 28.0f;
                if (title_lines.size() <= 1) {
                    const std::string line0 = title_lines.empty()
                        ? std::string{}
                        : ellipsizeTextToWidth(page, font_bold, 9.5f, title_lines[0], max_title_w, utf8_supported);
                    drawText(page, font_bold, 9.5f, card_x + pad + 10.0f, card_y + card_h - 19.0f, line0, theme.ink_primary, utf8_supported);
                } else {
                    header_h = 39.0f;
                    drawText(page, font_bold, 9.5f, card_x + pad + 10.0f, card_y + card_h - 18.0f, title_lines[0], theme.ink_primary, utf8_supported);
                    std::string rest = title_lines[1];
                    for (size_t ti = 2; ti < title_lines.size(); ++ti) {
                        rest += " " + title_lines[ti];
                    }
                    const std::string line1 = ellipsizeTextToWidth(page, font_bold, 9.5f, rest, max_title_w, utf8_supported);
                    drawText(page, font_bold, 9.5f, card_x + pad + 10.0f, card_y + card_h - 29.0f, line1, theme.ink_primary, utf8_supported);
                }

                const float img_w = card_w - pad * 2.0f;
                const float img_h = img_w * (9.0f / 16.0f);
                const float img_y = card_y + card_h - header_h - img_h;
                if (frame_img != nullptr) {
                    HPDF_Page_DrawImage(page, frame_img, card_x + pad, img_y, img_w, img_h);
                    strokeRect(page, card_x + pad, img_y, img_w, img_h, theme.border, 0.5f);
                }

                const bool draw_qr = config.include_qr && !item.optional_qr_url.empty();
                const float qr_size = draw_qr ? 50.0f : 0.0f;
                const float notes_w = img_w - (draw_qr ? (qr_size + 8.0f) : 0.0f);
                float ny = img_y - 14.0f;
                const auto lines = wrapTextLines(page, font_reg, 8.5f, item.notes, notes_w, utf8_supported);
                for (size_t li = 0; li < lines.size() && ny > card_y + 10.0f; ++li) {
                    drawText(page, font_reg, 8.5f, card_x + pad, ny, lines[li], theme.ink_primary, utf8_supported);
                    ny -= 11.5f;
                }

                if (draw_qr) {
                    drawVectorQrCode(page, item.optional_qr_url, card_x + card_w - pad - qr_size, card_y + 10.0f, qr_size, theme);
                }
            }
        }
    }

    // 5. Stream PDF bytes to <target_path>.tmp and atomically rename (full Unicode/long-path safe).
    if (HPDF_SaveToStream(pdf) != HPDF_OK) {
        return Result<PdfExportResult>::failure(
            ErrorCode::IoError,
            "HPDF_SaveToStream failed (status=" + std::to_string(pdf_guard.lastError().error_no) + ")"
        );
    }

    const HPDF_UINT32 stream_size = HPDF_GetStreamSize(pdf);
    if (stream_size == 0) {
        return Result<PdfExportResult>::failure(ErrorCode::IoError, "Generated PDF stream is empty");
    }

    std::vector<uint8_t> pdf_bytes(stream_size);
    HPDF_ResetStream(pdf);
    HPDF_UINT32 read_size = stream_size;
    if (HPDF_ReadFromStream(pdf, pdf_bytes.data(), &read_size) != HPDF_OK || read_size == 0) {
        return Result<PdfExportResult>::failure(ErrorCode::IoError, "HPDF_ReadFromStream failed");
    }
    pdf_bytes.resize(read_size);

    const std::filesystem::path tmp_path = target_path.wstring() + L".tmp";
    {
        std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return Result<PdfExportResult>::failure(ErrorCode::IoError, "Failed to open temporary PDF file");
        }
        ofs.write(reinterpret_cast<const char*>(pdf_bytes.data()), static_cast<std::streamsize>(pdf_bytes.size()));
        ofs.flush();
        if (!ofs.good()) {
            ofs.close();
            std::filesystem::remove(tmp_path, ec);
            return Result<PdfExportResult>::failure(ErrorCode::IoError, "Failed to flush temporary PDF file");
        }
    }

    const auto move_res = PortablePaths::atomicMoveFile(tmp_path, target_path);
    if (!move_res.ok()) {
        std::filesystem::remove(tmp_path, ec);
        return Result<PdfExportResult>::failure(move_res.error().code, move_res.error().message);
    }

    // Clean up temporary snapshot cache after embedding into PDF.
    if (!snap_opts.snapshot_cache_dir.empty()) {
        ReportSnapshotter::cleanupSnapshots(snap_opts.snapshot_cache_dir);
    }

    // Persist report configuration into SQLite pdf_reports table when db is open.
    if (db != nullptr && db->isOpen()) {
        PdfReportRow row;
        row.id = config.report_id.empty() ? "report_1" : config.report_id;
        row.title = !config.title_override.empty() ? config.title_override : model.match.title;
        row.output_language = config.output_language.empty() ? "en" : config.output_language;
        row.template_id = config.template_id;
        row.include_stats = config.include_summary_charts;
        row.include_qr = config.include_qr;
        row.last_export_rel = PortablePaths::wideToUtf8(target_path.filename().wstring());
        (void)db->upsertPdfReport(row);
    }

    PdfExportResult res;
    res.output_path = target_path;
    res.page_count = page_count;
    res.file_size_bytes = pdf_bytes.size();
    return Result<PdfExportResult>::success(std::move(res));
}

std::string formatCurrentIsoDate() {
    const std::time_t now = std::time(nullptr);
    std::tm tm_now{};
    ::localtime_s(&tm_now, &now);
    char buf[32] = {};
    std::snprintf(
        buf,
        sizeof(buf),
        "%04d-%02d-%02d",
        tm_now.tm_year + 1900,
        tm_now.tm_mon + 1,
        tm_now.tm_mday
    );
    return std::string(buf);
}

std::filesystem::path resolveCoverLogoPath(
    const PdfReportConfig& config,
    bool prefer_light_icon
) {
    std::error_code ec;
    if (!config.club_logo_path.empty() && std::filesystem::exists(config.club_logo_path, ec) && !ec) {
        return config.club_logo_path;
    }
    const std::wstring primary_name = prefer_light_icon ? L"logo_dark_256.png" : L"logo_light_256.png";
    const std::wstring fallback_name = prefer_light_icon ? L"logo_light_256.png" : L"logo_dark_256.png";
    std::vector<std::filesystem::path> candidates;
    if (!config.assets_dir.empty()) {
        candidates.push_back(config.assets_dir / L"icons" / primary_name);
        candidates.push_back(config.assets_dir / L"icons" / fallback_name);
    }
    candidates.emplace_back(std::filesystem::path(L"assets") / L"icons" / primary_name);
    candidates.emplace_back(std::filesystem::path(L"assets") / L"icons" / fallback_name);
    for (const auto& c : candidates) {
        if (std::filesystem::exists(c, ec) && !ec) {
            return c;
        }
    }
    return {};
}

} // namespace replaylark::report
