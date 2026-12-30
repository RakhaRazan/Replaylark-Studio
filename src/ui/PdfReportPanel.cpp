#include "ui/PdfReportPanel.hpp"
#include "ui/IconsLucide.hpp"
#include "core/PortablePaths.hpp"

#include <glad/glad.h>
#include <imgui.h>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <windows.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <unordered_map>
#include <unordered_set>

namespace replaylark {

namespace {

void pushAccentButton(const ThemePalette& pal) {
    ImGui::PushStyleColor(ImGuiCol_Button, pal.accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.accent_hover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.accent_active);
    ImGui::PushStyleColor(ImGuiCol_Text, pal.accent_text);
}

void popAccentButton() {
    ImGui::PopStyleColor(4);
}

void copyStrToBuf(const std::string& s, char* buf, size_t buf_sz) noexcept {
    if (buf == nullptr || buf_sz == 0) {
        return;
    }
    const size_t n = std::min(s.size(), buf_sz - 1);
    if (n > 0) {
        std::memcpy(buf, s.data(), n);
    }
    buf[n] = '\0';
}

std::string toLowerCopy(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

std::string ellipsizeImGuiText(const std::string& text, float max_width_px, ImFont* font = nullptr, float font_px = 0.0f) {
    if (text.empty() || max_width_px <= 14.0f) {
        return {};
    }
    ImFont* use_font = (font != nullptr) ? font : ImGui::GetFont();
    const float use_px = (font_px > 0.0f) ? font_px : ImGui::GetFontSize();
    if (use_font->CalcTextSizeA(use_px, FLT_MAX, 0.0f, text.c_str()).x <= max_width_px) {
        return text;
    }
    const char* ellipsis = "...";
    const float ell_w = use_font->CalcTextSizeA(use_px, FLT_MAX, 0.0f, ellipsis).x;
    if (ell_w >= max_width_px) {
        return ellipsis;
    }
    size_t len = text.size();
    while (len > 0) {
        --len;
        while (len > 0 && (static_cast<unsigned char>(text[len]) & 0xC0u) == 0x80u) {
            --len;
        }
        std::string trimmed = text.substr(0, len);
        while (!trimmed.empty() && trimmed.back() == ' ') {
            trimmed.pop_back();
        }
        const std::string cand = trimmed + ellipsis;
        if (use_font->CalcTextSizeA(use_px, FLT_MAX, 0.0f, cand.c_str()).x <= max_width_px) {
            return cand;
        }
    }
    return ellipsis;
}

std::string currentIsoDatePanel() {
    const std::time_t now = std::time(nullptr);
    std::tm tm_now{};
    ::localtime_s(&tm_now, &now);
    char buf[32] = {};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday);
    return std::string(buf);
}

GlTexture uploadRgbaToGlTexture(const uint8_t* rgba, int w, int h) {
    GlTexture tex;
    if (rgba == nullptr || w <= 0 || h <= 0) {
        return tex;
    }
    GLuint id = 0;
    glGenTextures(1, &id);
    if (id == 0) {
        return tex;
    }
    tex.assign(id, w, h);
    glBindTexture(GL_TEXTURE_2D, id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    glBindTexture(GL_TEXTURE_2D, 0);
    return tex;
}

std::string nativeLanguageDisplayLabel(const std::string& code) {
    struct Entry { const char* code; const char* label; };
    static constexpr Entry kMap[] = {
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
    };
    for (const auto& e : kMap) {
        if (code == e.code) {
            return e.label;
        }
    }
    return code;
}

} // namespace

ImU32 PdfReportPanel::rgbToU32(report::PdfRgb c, float alpha) noexcept {
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, alpha));
}

bool PdfReportPanel::isLikelyValidUrl(const std::string& url) noexcept {
    if (url.empty()) {
        return true;
    }
    return url.rfind("https://", 0) == 0 || url.rfind("http://", 0) == 0;
}

std::filesystem::path PdfReportPanel::showOpenLogoDialog() {
    using Microsoft::WRL::ComPtr;
    ComPtr<IFileOpenDialog> dialog;
    HRESULT hr = ::CoCreateInstance(
        CLSID_FileOpenDialog,
        nullptr,
        CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&dialog)
    );
    if (FAILED(hr) || !dialog) {
        return {};
    }

    const COMDLG_FILTERSPEC filters[] = {
        {L"Images (*.png;*.jpg;*.jpeg)", L"*.png;*.jpg;*.jpeg"}
    };
    (void)dialog->SetFileTypes(1, filters);
    hr = dialog->Show(nullptr);
    if (FAILED(hr)) {
        return {};
    }

    ComPtr<IShellItem> item;
    if (FAILED(dialog->GetResult(&item)) || !item) {
        return {};
    }
    PWSTR raw_path = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw_path)) || raw_path == nullptr) {
        return {};
    }
    std::filesystem::path res(raw_path);
    ::CoTaskMemFree(raw_path);
    return res;
}

void PdfReportPanel::openPathInShell(const std::filesystem::path& path) {
    if (path.empty()) {
        return;
    }
    const std::wstring w = path.wstring();
    ::ShellExecuteW(nullptr, L"open", w.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void PdfReportPanel::initialize(
    const std::filesystem::path& assets_dir,
    const std::filesystem::path& locales_dir,
    const std::string& default_report_lang
) {
    assets_dir_ = assets_dir;
    locales_dir_ = locales_dir;
    config_.assets_dir = assets_dir;
    config_.locales_dir = locales_dir;
    config_.output_language = default_report_lang.empty() ? "en" : default_report_lang;

    light_theme_ = report::PdfTemplateTheme::loadFromFile(
        assets_dir / L"templates" / L"pdf_templates" / L"Minimalist_Light.json"
    );
    dark_theme_ = report::PdfTemplateTheme::loadFromFile(
        assets_dir / L"templates" / L"pdf_templates" / L"Dark_Brief.json"
    );

    available_locales_.clear();
    std::error_code ec;
    if (std::filesystem::exists(locales_dir, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(locales_dir, ec)) {
            if (entry.is_regular_file() && entry.path().extension() == L".json") {
                available_locales_.push_back(PortablePaths::wideToUtf8(entry.path().stem().wstring()));
            }
        }
    }
    if (available_locales_.empty()) {
        available_locales_ = {"en", "id"};
    }
    std::sort(available_locales_.begin(), available_locales_.end());

    copyStrToBuf(model_.match.title, title_buf_, sizeof(title_buf_));
    copyStrToBuf(model_.match.home_team == "Home" ? std::string{} : model_.match.home_team, home_buf_, sizeof(home_buf_));
    copyStrToBuf(model_.match.away_team == "Away" ? std::string{} : model_.match.away_team, away_buf_, sizeof(away_buf_));
    copyStrToBuf(model_.match.match_date, date_buf_, sizeof(date_buf_));

    ensurePreviewLanguageLoaded();
}

void PdfReportPanel::shutdown() noexcept {
    logo_tex_.reset();
    thumb_cache_.clear();
}

void PdfReportPanel::clearThumbnailCache() noexcept {
    thumb_cache_.clear();
}

void PdfReportPanel::invalidateThumbnail(const std::string& item_id) {
    thumb_cache_.erase(item_id);
}

void PdfReportPanel::setLastExportedPdfPath(const std::filesystem::path& path) {
    last_exported_pdf_path_ = path;
}

void PdfReportPanel::setOutputLanguage(const std::string& lang_code) {
    if (lang_code.empty() || lang_code == config_.output_language) {
        return;
    }
    config_.output_language = lang_code;
    ensurePreviewLanguageLoaded();
}

void PdfReportPanel::ensurePreviewLanguageLoaded() {
    const std::string target = config_.output_language.empty() ? "en" : config_.output_language;
    if (loaded_preview_lang_ == target) {
        return;
    }
    (void)preview_i18n_.initialize(locales_dir_, target);
    loaded_preview_lang_ = target;
}

void PdfReportPanel::loadClubLogoTexture(const std::filesystem::path& path) {
    logo_tex_.reset();
    config_.club_logo_path = path;
    if (path.empty() || !std::filesystem::exists(path)) {
        return;
    }
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        return;
    }
    std::vector<uint8_t> raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    if (raw.empty()) {
        return;
    }
    cv::Mat img = cv::imdecode(raw, cv::IMREAD_UNCHANGED);
    if (img.empty()) {
        return;
    }
    cv::Mat rgba;
    if (img.channels() == 4) {
        cv::cvtColor(img, rgba, cv::COLOR_BGRA2RGBA);
    } else if (img.channels() == 3) {
        cv::cvtColor(img, rgba, cv::COLOR_BGR2RGBA);
    } else {
        cv::cvtColor(img, rgba, cv::COLOR_GRAY2RGBA);
    }
    logo_tex_ = uploadRgbaToGlTexture(rgba.data, rgba.cols, rgba.rows);
}

void PdfReportPanel::refreshFromProject(
    const ProjectDatabase* db,
    const std::vector<board2d::BoardDocument>& board2d_docs,
    const std::filesystem::path& project_dir,
    bool preserve_edits
) {
    project_dir_ = project_dir;
    config_.project_dir = project_dir;

    // Snapshot existing user edits by item id so Refresh never wipes analyst notes or QR links.
    struct SavedItemEdit {
        std::string title;
        std::string notes;
        std::string qr_url;
        bool included = true;
    };
    std::unordered_map<std::string, SavedItemEdit> saved_edits;
    std::vector<std::string> prev_order;
    if (preserve_edits) {
        for (const auto& it : model_.items) {
            saved_edits[it.id] = SavedItemEdit{it.title, it.notes, it.optional_qr_url, it.included};
            prev_order.push_back(it.id);
        }
    }

    const report::ReportMatchMetadata prev_match = model_.match;

    report::ReportDataModel fresh;
    if (db != nullptr && db->isOpen()) {
        const auto agg_res = report::ReportDataAggregator::aggregateFromDatabase(*db);
        if (agg_res.ok()) {
            fresh = std::move(agg_res.value());
        }
    }

    // Merge in-memory Workspace 3 2D board documents if not already present from SQLite.
    for (const auto& bdoc : board2d_docs) {
        if (fresh.board2d_docs.find(bdoc.id) == fresh.board2d_docs.end()) {
            fresh.board2d_docs.emplace(bdoc.id, bdoc);
            for (size_t i = 0; i < bdoc.keyframes.size(); ++i) {
                report::ReportItem item;
                item.id = "board2d_" + bdoc.id + "_step_" + std::to_string(i + 1);
                item.kind = report::ReportItemKind::Board2dKeyframe;
                item.title = bdoc.name + " - Step " + std::to_string(i + 1);
                item.category = "2D Tactical Board";
                item.sentiment_flag = SentimentFlag::Neutral;
                item.timestamp_label = report::ReportDataAggregator::formatTimestamp(bdoc.keyframeStartMs(i));
                item.notes = bdoc.keyframes[i].caption;
                item.board2d_doc_id = bdoc.id;
                item.board2d_step_index = i;
                item.included = true;
                fresh.items.push_back(std::move(item));
            }
        }
    }

    if (preserve_edits) {
        for (auto& item : fresh.items) {
            const auto it = saved_edits.find(item.id);
            if (it != saved_edits.end()) {
                if (!it->second.title.empty()) item.title = it->second.title;
                if (!it->second.notes.empty()) item.notes = it->second.notes;
                item.optional_qr_url = it->second.qr_url;
                item.included = it->second.included;
            }
        }
        if (cover_edited_) {
            fresh.match.title = prev_match.title;
            fresh.match.home_team = prev_match.home_team;
            fresh.match.away_team = prev_match.away_team;
            fresh.match.match_date = prev_match.match_date;
        }
    } else {
        cover_edited_ = false;
    }

    model_ = std::move(fresh);
    copyStrToBuf(model_.match.title, title_buf_, sizeof(title_buf_));
    copyStrToBuf(model_.match.home_team == "Home" ? std::string{} : model_.match.home_team, home_buf_, sizeof(home_buf_));
    copyStrToBuf(model_.match.away_team == "Away" ? std::string{} : model_.match.away_team, away_buf_, sizeof(away_buf_));
    copyStrToBuf(model_.match.match_date, date_buf_, sizeof(date_buf_));

    if (selected_item_id_.empty() && !model_.items.empty()) {
        selected_item_id_ = model_.items.front().id;
    }
    synced_item_id_.clear();
}

std::vector<size_t> PdfReportPanel::includedItemIndices() const {
    std::vector<size_t> out;
    for (size_t i = 0; i < model_.items.size(); ++i) {
        if (model_.items[i].included) {
            out.push_back(i);
        }
    }
    return out;
}

int PdfReportPanel::computeTotalPages() const noexcept {
    int pages = 1; // Cover
    if (config_.include_summary_charts) {
        ++pages; // Summary charts
    }
    size_t included_count = 0;
    for (const auto& it : model_.items) {
        if (it.included) {
            ++included_count;
        }
    }
    if (included_count > 0) {
        const size_t per_page = (config_.layout == report::StoryboardLayout::FourPerPage) ? 4u : 2u;
        pages += static_cast<int>((included_count + per_page - 1u) / per_page);
    }
    return std::max(1, pages);
}

report::PdfTemplateTheme PdfReportPanel::activeTemplateTheme() const {
    return (config_.template_id == "dark_brief") ? dark_theme_ : light_theme_;
}

const GlTexture* PdfReportPanel::getOrCapturePreviewThumbnail(
    const report::ReportItem& item,
    const PdfReportPanelCallbacks& cb
) {
    const auto it = thumb_cache_.find(item.id);
    if (it != thumb_cache_.end() && it->second.valid()) {
        return &it->second;
    }

    report::SnapshotOptions opts;
    opts.width = 480;
    opts.height = 270;
    opts.jpeg_quality = 82;
    opts.offline_placeholder_text = preview_i18n_.tr("report.offline_placeholder");
    opts.video_frame_provider = cb.video_frame_provider;

    const auto snap = report::ReportSnapshotter::captureItemSnapshot(item, model_, opts);
    if (!snap.ok() || snap.value().jpeg_bytes.empty()) {
        return nullptr;
    }

    cv::Mat bgr = cv::imdecode(snap.value().jpeg_bytes, cv::IMREAD_COLOR);
    if (bgr.empty()) {
        return nullptr;
    }
    cv::Mat rgba;
    cv::cvtColor(bgr, rgba, cv::COLOR_BGR2RGBA);
    GlTexture tex = uploadRgbaToGlTexture(rgba.data, rgba.cols, rgba.rows);
    if (!tex.valid()) {
        return nullptr;
    }
    auto [inserted_it, _] = thumb_cache_.emplace(item.id, std::move(tex));
    return &inserted_it->second;
}

void PdfReportPanel::render(
    const ProjectDatabase* db,
    const std::vector<board2d::BoardDocument>& board2d_docs,
    const std::filesystem::path& project_dir,
    const ThemeManager& theme,
    const LocalizationManager& ui_i18n,
    float w,
    float h,
    const PdfReportPanelCallbacks& cb
) {
    project_dir_ = project_dir;
    config_.project_dir = project_dir;
    ensurePreviewLanguageLoaded();

    const int total_pages = computeTotalPages();
    current_page_ = std::clamp(current_page_, 1, total_pages);

    const ThemePalette& pal = theme.palette();
    const UiMetrics& m = theme.metrics();
    (void)w;
    (void)h;
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float kGap = m.panel_gap;
    const float inner_h = std::max(200.0f, avail.y);
    const float left_w = m.left_panel_w;
    const float right_w = m.right_panel_w;
    const float center_w = std::max(260.0f, avail.x - left_w - right_w - kGap * 2.0f);

    // 1. Left 280 px Report Builder & Clip Picker
    ImGui::BeginChild("##ReportBuilderPanel", ImVec2(left_w, inner_h), ImGuiChildFlags_Border);
    renderLeftBuilderPanel(db, board2d_docs, project_dir, theme, ui_i18n, cb);
    ImGui::EndChild();

    ImGui::SameLine(0.0f, kGap);

    // 2. Center Dominant Live A4 Page Preview
    ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.canvas);
    ImGui::BeginChild("##ReportA4PreviewPanel", ImVec2(center_w, inner_h), ImGuiChildFlags_Border);
    renderCenterA4Preview(theme, ui_i18n, cb);
    ImGui::EndChild();
    ImGui::PopStyleColor();

    ImGui::SameLine(0.0f, kGap);

    // 3. Right 300 px Tactical Notes & Export Panel
    ImGui::BeginChild("##ReportNotesExportPanel", ImVec2(right_w, inner_h), ImGuiChildFlags_Border);
    renderRightNotesAndExportPanel(theme, ui_i18n, cb);
    ImGui::EndChild();
}

void PdfReportPanel::renderLeftBuilderPanel(
    const ProjectDatabase* db,
    const std::vector<board2d::BoardDocument>& board2d_docs,
    const std::filesystem::path& project_dir,
    const ThemeManager& theme,
    const LocalizationManager& ui_i18n,
    const PdfReportPanelCallbacks& cb
) {
    const ThemePalette& pal = theme.palette();
    const UiMetrics& m = theme.metrics();

    {
        const float hdr_y = ImGui::GetCursorPosY();
        const float hdr_h = m.control_h_sm;
        ImGui::PushFont(theme.fontPanelTitle());
        ImGui::SetCursorPosY(hdr_y + (hdr_h - ImGui::GetTextLineHeight()) * 0.5f);
        ImGui::TextUnformatted(ui_i18n.tr("report.builder_title").c_str());
        ImGui::PopFont();
        ImGui::SetCursorPosY(hdr_y + hdr_h);
    }
    ImGui::Separator();

    // Compact Cover Form
    ImGui::TextColored(pal.muted, "%s", ui_i18n.tr("report.cover_section").c_str());
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::InputTextWithHint("##RepTitle", ui_i18n.tr("report.report_title").c_str(), title_buf_, sizeof(title_buf_))) {
        model_.match.title = title_buf_;
        config_.title_override = title_buf_;
        cover_edited_ = true;
    }

    const float half_w = (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f;
    ImGui::SetNextItemWidth(half_w);
    if (ImGui::InputTextWithHint("##RepHome", ui_i18n.tr("report.home_team").c_str(), home_buf_, sizeof(home_buf_))) {
        model_.match.home_team = home_buf_;
        cover_edited_ = true;
    }
    ImGui::SameLine(0.0f, 4.0f);
    ImGui::SetNextItemWidth(half_w);
    if (ImGui::InputTextWithHint("##RepAway", ui_i18n.tr("report.away_team").c_str(), away_buf_, sizeof(away_buf_))) {
        model_.match.away_team = away_buf_;
        cover_edited_ = true;
    }

    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::InputTextWithHint("##RepDate", ui_i18n.tr("report.match_date").c_str(), date_buf_, sizeof(date_buf_))) {
        model_.match.match_date = date_buf_;
        cover_edited_ = true;
    }

    // Club Logo Picker + Thumbnail + Clear
    if (ImGui::Button((ui_i18n.tr("report.pick_logo") + "##PickClubLogo").c_str(), ImVec2(half_w + 26.0f, 0.0f))) {
        const auto picked = showOpenLogoDialog();
        if (!picked.empty()) {
            loadClubLogoTexture(picked);
            if (cb.on_toast) {
                cb.on_toast(ui_i18n.tr("toasts.report_logo_loaded"));
            }
        }
    }
    ImGui::SameLine(0.0f, 4.0f);
    const bool no_logo = config_.club_logo_path.empty();
    ImGui::BeginDisabled(no_logo);
    if (ImGui::Button((ui_i18n.tr("report.clear_logo") + "##ClearClubLogo").c_str(), ImVec2(-1.0f, 0.0f))) {
        loadClubLogoTexture({});
        if (cb.on_toast) {
            cb.on_toast(ui_i18n.tr("toasts.report_logo_removed"));
        }
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && no_logo) {
        ImGui::SetTooltip("%s", ui_i18n.tr("tooltips.no_logo_selected").c_str());
    }

    if (logo_tex_.valid()) {
        const float aspect = static_cast<float>(logo_tex_.width()) / static_cast<float>(std::max(1, logo_tex_.height()));
        const float lh = 34.0f;
        const float lw = std::min(120.0f, lh * aspect);
        ImGui::Image(static_cast<ImTextureID>(static_cast<uintptr_t>(logo_tex_.id())), ImVec2(lw, lh));
    }

    ImGui::Spacing();
    ImGui::Separator();

    // Automatic Elements Toggles
    ImGui::TextColored(pal.muted, "%s", ui_i18n.tr("report.elements_section").c_str());
    ImGui::Checkbox((ui_i18n.tr("report.include_summary_charts") + "##IncCharts").c_str(), &config_.include_summary_charts);
    ImGui::Checkbox((ui_i18n.tr("report.include_timestamps") + "##IncTs").c_str(), &config_.include_timestamps);
    ImGui::Checkbox((ui_i18n.tr("report.include_qr_links") + "##IncQr").c_str(), &config_.include_qr);

    ImGui::TextColored(pal.muted, "%s", ui_i18n.tr("report.storyboard_layout").c_str());
    int layout_int = (config_.layout == report::StoryboardLayout::FourPerPage) ? 1 : 0;
    ImGui::RadioButton((ui_i18n.tr("report.layout_2_per_page") + "##Lay2").c_str(), &layout_int, 0);
    ImGui::SameLine();
    ImGui::RadioButton((ui_i18n.tr("report.layout_4_per_page") + "##Lay4").c_str(), &layout_int, 1);
    config_.layout = (layout_int == 1) ? report::StoryboardLayout::FourPerPage : report::StoryboardLayout::TwoPerPage;

    ImGui::Spacing();
    ImGui::Separator();

    // Clip & Board Snapshot Picker
    ImGui::TextColored(pal.muted, "%s", ui_i18n.tr("report.picker_section").c_str());
    if (ImGui::Button((ui_i18n.tr("report.refresh_from_project") + "##RefreshRepProj").c_str(), ImVec2(-1.0f, 0.0f))) {
        refreshFromProject(db, board2d_docs, project_dir, true);
        clearThumbnailCache();
        if (cb.on_toast) {
            cb.on_toast(ui_i18n.tr("report.refreshed_toast"));
        }
    }

    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##FilterRepItems", ui_i18n.tr("report.filter_items").c_str(), filter_buf_, sizeof(filter_buf_));

    const bool no_items = model_.items.empty();
    ImGui::BeginDisabled(no_items);
    if (ImGui::SmallButton((ui_i18n.tr("report.select_all") + "##SelAllRep").c_str())) {
        for (auto& it : model_.items) it.included = true;
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && no_items) {
        ImGui::SetTooltip("%s", ui_i18n.tr("tooltips.no_report_items").c_str());
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::SmallButton((ui_i18n.tr("report.annotated_only") + "##SelAnnRep").c_str())) {
        for (auto& it : model_.items) {
            it.included = (it.kind == report::ReportItemKind::Board2dKeyframe ||
                           !it.drawing_scene_id.empty() || !it.notes.empty());
        }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && no_items) {
        ImGui::SetTooltip("%s", ui_i18n.tr("tooltips.no_report_items").c_str());
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::SmallButton((ui_i18n.tr("report.clear_selection") + "##ClrRep").c_str())) {
        for (auto& it : model_.items) it.included = false;
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && no_items) {
        ImGui::SetTooltip("%s", ui_i18n.tr("tooltips.no_report_items").c_str());
    }
    ImGui::EndDisabled();

    ImGui::Spacing();

    const std::string filter_lc = toLowerCopy(filter_buf_);
    ImGui::BeginChild("##ReportItemPickerList", ImVec2(-1.0f, -1.0f), ImGuiChildFlags_Border);
    if (model_.items.empty()) {
        ImGui::Dummy(ImVec2(0.0f, m.sp_8));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_card);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.sp_12, m.sp_12));
        if (ImGui::BeginChild(
                "##ReportEmptyPickerCard",
                ImVec2(-1.0f, 140.0f),
                ImGuiChildFlags_Border,
                ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
            ImGui::PushFont(theme.fontPanelTitle());
            ImGui::TextColored(pal.text_primary, "%s  %s", icons::kFileText, ui_i18n.tr("hints.report_empty_title").c_str());
            ImGui::PopFont();
            ImGui::Dummy(ImVec2(0.0f, 4.0f));
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(pal.text_secondary, "%s", ui_i18n.tr("report.no_items_hint").c_str());
            ImGui::PopTextWrapPos();
            ImGui::Dummy(ImVec2(0.0f, m.sp_8));
            if (Ui::PrimaryButton((ui_i18n.tr("report.refresh_from_project") + "##EmptyRefBtn").c_str(), theme, -FLT_MIN, m.control_h_sm)) {
                refreshFromProject(db, board2d_docs, project_dir, true);
                clearThumbnailCache();
                if (cb.on_toast) {
                    cb.on_toast(ui_i18n.tr("report.refreshed_toast"));
                }
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    } else {
        int move_from = -1;
        int move_to = -1;
        for (size_t i = 0; i < model_.items.size(); ++i) {
            auto& item = model_.items[i];
            if (!filter_lc.empty()) {
                const std::string hay = toLowerCopy(item.title + " " + item.category + " " + item.notes);
                if (hay.find(filter_lc) == std::string::npos) {
                    continue;
                }
            }

            ImGui::PushID(static_cast<int>(i));
            ImGui::Checkbox("##IncItem", &item.included);
            ImGui::SameLine(0.0f, 6.0f);

            const bool is_sel = (item.id == selected_item_id_);
            const float row_avail_w = std::max(40.0f, ImGui::GetContentRegionAvail().x - 8.0f);
            const ImVec4 sent_col = (item.sentiment_flag == SentimentFlag::Positive)
                ? pal.semantic_positive
                : (item.sentiment_flag == SentimentFlag::Negative ? pal.semantic_negative : pal.text_secondary);

            const ImVec2 row_pos = ImGui::GetCursorScreenPos();
            const float row_h = ImGui::GetTextLineHeightWithSpacing() + 4.0f;
            const std::string fit_title = ellipsizeImGuiText(item.title, std::max(32.0f, row_avail_w - 18.0f));
            const std::string row_label = "   " + fit_title + "##ItemRow";
            if (ImGui::Selectable(row_label.c_str(), is_sel, ImGuiSelectableFlags_None, ImVec2(row_avail_w, row_h))) {
                selected_item_id_ = item.id;
            }
            // Subtle sentiment indicator dot inside the row
            ImGui::GetWindowDrawList()->AddCircleFilled(
                ImVec2(row_pos.x + 5.0f, row_pos.y + row_h * 0.5f),
                3.2f,
                ThemePalette::toU32(sent_col)
            );

            // Full clip title, timestamp, and category on hover tooltip
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::BeginTooltip();
                ImGui::PushTextWrapPos(320.0f);
                ImGui::PushFont(theme.fontPanelTitle());
                ImGui::TextColored(pal.text_primary, "%s", item.title.c_str());
                ImGui::PopFont();
                ImGui::PushFont(theme.fontCaption());
                ImGui::TextColored(pal.accent, "%s  |  %s", item.category.c_str(), item.timestamp_label.c_str());
                if (!item.notes.empty()) {
                    ImGui::Spacing();
                    ImGui::TextColored(pal.text_secondary, "%s", item.notes.c_str());
                }
                ImGui::PopFont();
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }

            if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_None)) {
                const int src_idx = static_cast<int>(i);
                ImGui::SetDragDropPayload("REPLAYLARK_REPORT_ITEM", &src_idx, sizeof(int));
                ImGui::TextUnformatted(item.title.c_str());
                ImGui::EndDragDropSource();
            }
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("REPLAYLARK_REPORT_ITEM")) {
                    if (payload->DataSize == sizeof(int)) {
                        move_from = *static_cast<const int*>(payload->Data);
                        move_to = static_cast<int>(i);
                    }
                }
                ImGui::EndDragDropTarget();
            }
            ImGui::PopID();
        }

        if (move_from >= 0 && move_to >= 0 && move_from != move_to &&
            static_cast<size_t>(move_from) < model_.items.size() &&
            static_cast<size_t>(move_to) < model_.items.size()) {
            report::ReportItem moved = std::move(model_.items[static_cast<size_t>(move_from)]);
            model_.items.erase(model_.items.begin() + move_from);
            model_.items.insert(model_.items.begin() + move_to, std::move(moved));
        }
    }
    ImGui::EndChild();
}

void PdfReportPanel::renderCenterA4Preview(
    const ThemeManager& theme,
    const LocalizationManager& ui_i18n,
    const PdfReportPanelCallbacks& cb
) {
    const ThemePalette& pal = theme.palette();
    const report::PdfTemplateTheme pt = activeTemplateTheme();
    const int total_pages = computeTotalPages();
    current_page_ = std::clamp(current_page_, 1, total_pages);

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float bar_h = 34.0f;
    const float view_h = std::max(120.0f, avail.y - bar_h - 6.0f);

    // Scrollable A4 Sheet Viewport
    ImGui::BeginChild("##A4SheetScroll", ImVec2(-1.0f, view_h), ImGuiChildFlags_None);
    {
        const ImVec2 s_avail = ImGui::GetContentRegionAvail();
        constexpr float kA4Aspect = 210.0f / 297.0f;
        float sheet_w = 0.0f;
        float sheet_h = 0.0f;
        if (fit_width_mode_) {
            sheet_w = std::max(260.0f, s_avail.x - 28.0f);
            sheet_h = sheet_w / kA4Aspect;
        } else {
            sheet_h = std::max(260.0f, s_avail.y - 16.0f);
            sheet_w = sheet_h * kA4Aspect;
            if (sheet_w > s_avail.x - 20.0f) {
                sheet_w = std::max(220.0f, s_avail.x - 20.0f);
                sheet_h = sheet_w / kA4Aspect;
            }
        }

        const float pad_x = std::max(6.0f, (s_avail.x - sheet_w) * 0.5f);
        ImGui::SetCursorPos(ImVec2(pad_x, 8.0f));
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const ImVec2 p1(p0.x + sheet_w, p0.y + sheet_h);
        const float sx = sheet_w / 595.28f;
        const float sy = sheet_h / 841.89f;

        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p0, p1, rgbToU32(pt.page_bg), 3.0f);
        dl->AddRect(p0, p1, ThemePalette::toU32(pal.hairline), 3.0f, 0, 1.0f);

        const float m = 32.0f * sx;
        const float cw = sheet_w - m * 2.0f;

        // Footer bar on every page
        const float foot_y = p1.y - 22.0f * sy;
        dl->AddLine(ImVec2(p0.x + m, foot_y - 4.0f), ImVec2(p1.x - m, foot_y - 4.0f), rgbToU32(pt.border), 1.0f);
        dl->AddText(ImVec2(p0.x + m, foot_y), rgbToU32(pt.ink_muted), preview_i18n_.tr("report.footer_brand").c_str());
        const std::string pg_str = preview_i18n_.tr("report.page_label") + " " + std::to_string(current_page_);
        const ImVec2 pg_sz = ImGui::CalcTextSize(pg_str.c_str());
        dl->AddText(ImVec2(p1.x - m - pg_sz.x, foot_y), rgbToU32(pt.ink_muted), pg_str.c_str());

        if (current_page_ == 1) {
            // PAGE 1: EDITORIAL COVER PREVIEW (Live 1:1 mirror of PdfReportWriter.cpp)
            const std::string out_lang = toLowerCopy(config_.output_language);
            const bool is_id_out = (out_lang == "id" || out_lang.rfind("id-", 0) == 0);
            const std::string export_date = currentIsoDatePanel();
            const auto inc_indices = includedItemIndices();

            // 1. Top Indigo Editorial Header Band
            const float band_h = 122.0f * sy;
            dl->AddRectFilled(p0, ImVec2(p1.x, p0.y + band_h), rgbToU32(pt.accent));
            dl->AddRectFilled(ImVec2(p0.x, p0.y + band_h), ImVec2(p1.x, p0.y + band_h + 3.5f * sy), rgbToU32(pt.accent_secondary));

            float hdr_tx = p0.x + m;
            const ImTextureID cover_logo_id = logo_tex_.valid()
                ? static_cast<ImTextureID>(static_cast<uintptr_t>(logo_tex_.id()))
                : theme.activeLogoTextureId();
            if (cover_logo_id != 0) {
                const float aspect = logo_tex_.valid()
                    ? (static_cast<float>(logo_tex_.width()) / static_cast<float>(std::max(1, logo_tex_.height())))
                    : 1.0f;
                const float lh = 52.0f * sy;
                const float lw = std::min(74.0f * sx, lh * aspect);
                const float ly = p0.y + (band_h - lh) * 0.5f;
                dl->AddImage(cover_logo_id, ImVec2(p0.x + m, ly), ImVec2(p0.x + m + lw, ly + lh));
                hdr_tx = p0.x + m + lw + 14.0f * sx;
            }

            const float hdr_max_w = std::max(60.0f, (p1.x - m) - hdr_tx);
            const float kicker_px = std::clamp(8.5f * sy, 7.0f, 11.0f);
            const float title_px = std::clamp(19.0f * sy, 12.0f, 22.0f);
            const float sub_px = std::clamp(9.5f * sy, 7.5f, 12.0f);

            dl->AddText(
                theme.fontPanelTitle(),
                kicker_px,
                ImVec2(hdr_tx, p0.y + 22.0f * sy),
                rgbToU32(pt.accent_secondary),
                is_id_out ? "LAPORAN ANALISIS TAKTIKAL" : "TACTICAL MATCH BRIEFING"
            );

            const std::string title = model_.match.title.empty()
                ? preview_i18n_.tr("report.default_title")
                : model_.match.title;
            const std::string title_fit = ellipsizeImGuiText(title, hdr_max_w, theme.fontEmptyTitle(), title_px);
            dl->AddText(
                theme.fontEmptyTitle(),
                title_px,
                ImVec2(hdr_tx, p0.y + 44.0f * sy),
                rgbToU32(pt.accent_text),
                title_fit.c_str()
            );

            const std::string date_disp = model_.match.match_date.empty() ? export_date : model_.match.match_date;
            const std::string hdr_sub =
                (is_id_out ? "Ringkasan Eksekutif Pertandingan  |  " : "Executive Match Briefing  |  ") + date_disp;
            dl->AddText(
                theme.fontCaption(),
                sub_px,
                ImVec2(hdr_tx, p0.y + band_h - 24.0f * sy),
                rgbToU32(pt.accent_text),
                ellipsizeImGuiText(hdr_sub, hdr_max_w, theme.fontCaption(), sub_px).c_str()
            );

            // 2. Home vs Away Matchup Banner Box
            float cy = p0.y + band_h + 18.0f * sy;
            const float matchup_h = 46.0f * sy;
            dl->AddRectFilled(ImVec2(p0.x + m, cy), ImVec2(p0.x + m + cw, cy + matchup_h), rgbToU32(pt.card_bg), 3.0f);
            dl->AddRect(ImVec2(p0.x + m, cy), ImVec2(p0.x + m + cw, cy + matchup_h), rgbToU32(pt.border), 3.0f);
            dl->AddRectFilled(ImVec2(p0.x + m, cy), ImVec2(p0.x + m + 4.0f * sx, cy + matchup_h), rgbToU32(pt.accent));
            dl->AddRectFilled(ImVec2(p0.x + m + cw - 4.0f * sx, cy), ImVec2(p0.x + m + cw, cy + matchup_h), rgbToU32(pt.negative));

            const std::string home_disp = (model_.match.home_team.empty() || model_.match.home_team == "Home")
                ? preview_i18n_.tr("report.home_team")
                : model_.match.home_team;
            const std::string away_disp = (model_.match.away_team.empty() || model_.match.away_team == "Away")
                ? preview_i18n_.tr("report.away_team")
                : model_.match.away_team;

            const float mid_x = p0.x + m + cw * 0.5f;
            const float vs_w = 32.0f * sx;
            const float vs_h = 20.0f * sy;
            dl->AddRectFilled(
                ImVec2(mid_x - vs_w * 0.5f, cy + (matchup_h - vs_h) * 0.5f),
                ImVec2(mid_x + vs_w * 0.5f, cy + (matchup_h + vs_h) * 0.5f),
                rgbToU32(pt.accent),
                3.0f
            );
            const float vs_px = std::clamp(9.0f * sy, 7.5f, 11.0f);
            const ImVec2 vs_sz = theme.fontPanelTitle()->CalcTextSizeA(vs_px, FLT_MAX, 0.0f, "VS");
            dl->AddText(
                theme.fontPanelTitle(),
                vs_px,
                ImVec2(mid_x - vs_sz.x * 0.5f, cy + (matchup_h - vs_sz.y) * 0.5f),
                rgbToU32(pt.accent_text),
                "VS"
            );

            const float team_px = std::clamp(13.0f * sy, 9.5f, 15.0f);
            const float cap_px = std::clamp(8.0f * sy, 7.0f, 10.0f);
            const float side_w = std::max(30.0f, (cw - vs_w) * 0.5f - 20.0f * sx);
            dl->AddText(theme.fontCaption(), cap_px, ImVec2(p0.x + m + 12.0f * sx, cy + 7.0f * sy), rgbToU32(pt.ink_muted), is_id_out ? "TIM TUAN RUMAH" : "HOME TEAM");
            dl->AddText(theme.fontPanelTitle(), team_px, ImVec2(p0.x + m + 12.0f * sx, cy + 20.0f * sy), rgbToU32(pt.ink_primary), ellipsizeImGuiText(home_disp, side_w, theme.fontPanelTitle(), team_px).c_str());

            const char* away_cap = is_id_out ? "TIM TAMU" : "AWAY TEAM";
            const ImVec2 ac_sz = theme.fontCaption()->CalcTextSizeA(cap_px, FLT_MAX, 0.0f, away_cap);
            const std::string away_fit = ellipsizeImGuiText(away_disp, side_w, theme.fontPanelTitle(), team_px);
            const ImVec2 af_sz = theme.fontPanelTitle()->CalcTextSizeA(team_px, FLT_MAX, 0.0f, away_fit.c_str());
            dl->AddText(theme.fontCaption(), cap_px, ImVec2(p0.x + m + cw - 12.0f * sx - ac_sz.x, cy + 7.0f * sy), rgbToU32(pt.ink_muted), away_cap);
            dl->AddText(theme.fontPanelTitle(), team_px, ImVec2(p0.x + m + cw - 12.0f * sx - af_sz.x, cy + 20.0f * sy), rgbToU32(pt.ink_primary), away_fit.c_str());
            cy += matchup_h + 14.0f * sy;

            // 3. 4 Executive Metric Cards
            const float gap = 10.0f * sx;
            const float card_w = (cw - gap * 3.0f) * 0.25f;
            const float card_h = 68.0f * sy;
            struct MCard { std::string lbl; size_t val; report::PdfRgb col; };
            const MCard cards[4] = {
                {preview_i18n_.tr("report.total_clips"), model_.match.total_clips, pt.accent},
                {preview_i18n_.tr("report.positive"),    model_.positive_count,    pt.positive},
                {preview_i18n_.tr("report.negative"),    model_.negative_count,    pt.negative},
                {preview_i18n_.tr("report.set_pieces"),  model_.set_piece_count,   pt.accent_secondary}
            };
            const float num_font_px = std::clamp(22.0f * sy, 13.0f, 26.0f);
            const float lbl_font_px = std::clamp(9.5f * sy, 7.5f, 11.5f);
            for (int i = 0; i < 4; ++i) {
                const float cx = p0.x + m + static_cast<float>(i) * (card_w + gap);
                dl->AddRectFilled(ImVec2(cx, cy), ImVec2(cx + card_w, cy + card_h), rgbToU32(pt.card_bg), 3.0f);
                dl->AddRect(ImVec2(cx, cy), ImVec2(cx + card_w, cy + card_h), rgbToU32(pt.border), 3.0f);
                dl->AddRectFilled(ImVec2(cx, cy), ImVec2(cx + card_w, cy + 3.0f), rgbToU32(cards[i].col));
                dl->AddText(
                    theme.fontEmptyTitle(),
                    num_font_px,
                    ImVec2(cx + 10.0f * sx, cy + 11.0f * sy),
                    rgbToU32(pt.ink_primary),
                    std::to_string(cards[i].val).c_str()
                );
                dl->AddText(
                    theme.fontCaption(),
                    lbl_font_px,
                    ImVec2(cx + 10.0f * sx, cy + 44.0f * sy),
                    rgbToU32(pt.ink_muted),
                    ellipsizeImGuiText(cards[i].lbl, card_w - 16.0f * sx, theme.fontCaption(), lbl_font_px).c_str()
                );
            }
            cy += card_h + 14.0f * sy;

            // 4. Phase Distribution Mini-Chart & Key Takeaways
            const float mid_h = 142.0f * sy;
            const float mid_gap = 10.0f * sx;
            const float left_bw = cw * 0.54f - mid_gap * 0.5f;
            const float right_bw = cw - left_bw - mid_gap;
            const float right_bx = p0.x + m + left_bw + mid_gap;
            const float sec_px = std::clamp(10.0f * sy, 8.0f, 12.0f);
            const float item_px = std::clamp(8.5f * sy, 7.0f, 10.5f);

            dl->AddRectFilled(ImVec2(p0.x + m, cy), ImVec2(p0.x + m + left_bw, cy + mid_h), rgbToU32(pt.card_bg), 3.0f);
            dl->AddRect(ImVec2(p0.x + m, cy), ImVec2(p0.x + m + left_bw, cy + mid_h), rgbToU32(pt.border), 3.0f);
            dl->AddText(theme.fontPanelTitle(), sec_px, ImVec2(p0.x + m + 10.0f * sx, cy + 10.0f * sy), rgbToU32(pt.ink_primary), is_id_out ? "Ringkasan Distribusi Fase" : "Phase Distribution");

            std::vector<std::pair<std::string, size_t>> cphases(model_.phase_counts.begin(), model_.phase_counts.end());
            std::sort(cphases.begin(), cphases.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
            size_t cmax = 1;
            for (const auto& [_, v] : cphases) cmax = std::max(cmax, v);

            float py = cy + 32.0f * sy;
            const float plw = 88.0f * sx;
            const float pbw = std::max(24.0f, left_bw - plw - 36.0f * sx);
            for (size_t i = 0; i < std::min<size_t>(cphases.size(), 4); ++i) {
                dl->AddText(theme.fontCaption(), item_px, ImVec2(p0.x + m + 10.0f * sx, py), rgbToU32(pt.ink_primary), ellipsizeImGuiText(cphases[i].first, plw - 4.0f, theme.fontCaption(), item_px).c_str());
                const float bx = p0.x + m + 10.0f * sx + plw;
                dl->AddRectFilled(ImVec2(bx, py + 2.0f), ImVec2(bx + pbw, py + 10.0f * sy), rgbToU32(pt.page_bg));
                const float fw = pbw * (static_cast<float>(cphases[i].second) / static_cast<float>(cmax));
                dl->AddRectFilled(ImVec2(bx, py + 2.0f), ImVec2(bx + std::max(3.0f, fw), py + 10.0f * sy), rgbToU32(pt.accent));
                dl->AddText(theme.fontCaption(), item_px, ImVec2(bx + pbw + 5.0f * sx, py), rgbToU32(pt.ink_primary), std::to_string(cphases[i].second).c_str());
                py += 18.0f * sy;
            }
            const float sb_y = cy + mid_h - 24.0f * sy;
            const float sb_w = left_bw - 20.0f * sx;
            dl->AddRectFilled(ImVec2(p0.x + m + 10.0f * sx, sb_y), ImVec2(p0.x + m + 10.0f * sx + sb_w, sb_y + 7.0f * sy), rgbToU32(pt.page_bg));
            const size_t sent_tot = model_.positive_count + model_.negative_count + model_.neutral_count;
            if (sent_tot > 0) {
                const float wp = sb_w * (static_cast<float>(model_.positive_count) / static_cast<float>(sent_tot));
                const float wn = sb_w * (static_cast<float>(model_.negative_count) / static_cast<float>(sent_tot));
                if (wp > 0.5f) dl->AddRectFilled(ImVec2(p0.x + m + 10.0f * sx, sb_y), ImVec2(p0.x + m + 10.0f * sx + wp, sb_y + 7.0f * sy), rgbToU32(pt.positive));
                if (wn > 0.5f) dl->AddRectFilled(ImVec2(p0.x + m + 10.0f * sx + wp, sb_y), ImVec2(p0.x + m + 10.0f * sx + wp + wn, sb_y + 7.0f * sy), rgbToU32(pt.negative));
                if (sb_w - wp - wn > 0.5f) dl->AddRectFilled(ImVec2(p0.x + m + 10.0f * sx + wp + wn, sb_y), ImVec2(p0.x + m + 10.0f * sx + sb_w, sb_y + 7.0f * sy), rgbToU32(pt.neutral));
            }

            // Right Box: Key Takeaways
            dl->AddRectFilled(ImVec2(right_bx, cy), ImVec2(right_bx + right_bw, cy + mid_h), rgbToU32(pt.card_bg), 3.0f);
            dl->AddRect(ImVec2(right_bx, cy), ImVec2(right_bx + right_bw, cy + mid_h), rgbToU32(pt.border), 3.0f);
            dl->AddText(theme.fontPanelTitle(), sec_px, ImVec2(right_bx + 10.0f * sx, cy + 10.0f * sy), rgbToU32(pt.ink_primary), is_id_out ? "Catatan Utama" : "Key Takeaways");
            float ky = cy + 32.0f * sy;
            for (size_t ti = 0; ti < std::min<size_t>(inc_indices.size(), 3); ++ti) {
                const auto& it = model_.items[inc_indices[ti]];
                const report::PdfRgb dcol = (it.sentiment_flag == SentimentFlag::Positive) ? pt.positive
                    : (it.sentiment_flag == SentimentFlag::Negative ? pt.negative : pt.accent);
                dl->AddRectFilled(ImVec2(right_bx + 10.0f * sx, ky + 3.0f * sy), ImVec2(right_bx + 15.0f * sx, ky + 8.0f * sy), rgbToU32(dcol));
                dl->AddText(theme.fontPanelTitle(), item_px, ImVec2(right_bx + 20.0f * sx, ky), rgbToU32(pt.ink_primary), ellipsizeImGuiText(it.title, right_bw - 28.0f * sx, theme.fontPanelTitle(), item_px).c_str());
                ky += 12.0f * sy;
                const std::string sub = !it.notes.empty() ? it.notes : (it.category + " - " + it.timestamp_label);
                dl->AddText(theme.fontCaption(), cap_px, ImVec2(right_bx + 20.0f * sx, ky), rgbToU32(pt.ink_muted), ellipsizeImGuiText(sub, right_bw - 28.0f * sx, theme.fontCaption(), cap_px).c_str());
                ky += 19.0f * sy;
            }
            cy += mid_h + 14.0f * sy;

            // 5. Featured 1- or 2-Frame Hero Preview Strip
            const float hero_h = 206.0f * sy;
            dl->AddRectFilled(ImVec2(p0.x + m, cy), ImVec2(p0.x + m + cw, cy + hero_h), rgbToU32(pt.card_bg), 3.0f);
            dl->AddRect(ImVec2(p0.x + m, cy), ImVec2(p0.x + m + cw, cy + hero_h), rgbToU32(pt.border), 3.0f);
            dl->AddText(theme.fontPanelTitle(), sec_px, ImVec2(p0.x + m + 10.0f * sx, cy + 10.0f * sy), rgbToU32(pt.ink_primary), is_id_out ? "Sorotan Visual Utama" : "Featured Tactical Frames");

            std::vector<size_t> hero_idx;
            std::optional<size_t> first_v;
            std::optional<size_t> first_b;
            for (size_t idx_i : inc_indices) {
                if (model_.items[idx_i].kind == report::ReportItemKind::VideoFrame && !first_v) first_v = idx_i;
                if (model_.items[idx_i].kind == report::ReportItemKind::Board2dKeyframe && !first_b) first_b = idx_i;
            }
            if (first_v && first_b) {
                hero_idx = {*first_v, *first_b};
            } else {
                for (size_t i = 0; i < std::min<size_t>(inc_indices.size(), 2); ++i) {
                    hero_idx.push_back(inc_indices[i]);
                }
            }

            if (hero_idx.empty()) {
                const std::string empty_hint = preview_i18n_.tr("report.no_items_hint");
                dl->AddText(
                    theme.fontCaption(),
                    item_px,
                    ImVec2(p0.x + m + 12.0f * sx, cy + hero_h * 0.48f),
                    rgbToU32(pt.ink_muted),
                    empty_hint.c_str(),
                    nullptr,
                    cw - 24.0f * sx
                );
            } else {
                const float hgap = 10.0f * sx;
                const float img_w = (hero_idx.size() == 1) ? std::min(cw * 0.56f, cw - 24.0f * sx) : ((cw - 20.0f * sx - hgap) * 0.5f);
                const float img_h = img_w * (9.0f / 16.0f);
                const float iy = cy + 30.0f * sy;
                for (size_t hi = 0; hi < hero_idx.size(); ++hi) {
                    const auto& it = model_.items[hero_idx[hi]];
                    const float ix = p0.x + m + 10.0f * sx + static_cast<float>(hi) * (img_w + hgap);
                    const GlTexture* thumb = getOrCapturePreviewThumbnail(it, cb);
                    if (thumb != nullptr && thumb->valid()) {
                        dl->AddImage(
                            static_cast<ImTextureID>(static_cast<uintptr_t>(thumb->id())),
                            ImVec2(ix, iy),
                            ImVec2(ix + img_w, iy + img_h)
                        );
                    } else {
                        dl->AddRectFilled(ImVec2(ix, iy), ImVec2(ix + img_w, iy + img_h), rgbToU32(pt.page_bg));
                    }
                    dl->AddRect(ImVec2(ix, iy), ImVec2(ix + img_w, iy + img_h), rgbToU32(pt.border));
                    dl->AddText(theme.fontPanelTitle(), item_px, ImVec2(ix, iy + img_h + 6.0f * sy), rgbToU32(pt.ink_primary), ellipsizeImGuiText(it.title, img_w, theme.fontPanelTitle(), item_px).c_str());
                    dl->AddText(theme.fontCaption(), cap_px, ImVec2(ix, iy + img_h + 19.0f * sy), rgbToU32(pt.ink_muted), (it.category + " | " + it.timestamp_label).c_str());
                }
            }
            cy += hero_h + 14.0f * sy;

            // 6. Structured Metadata Box above Footer
            const float meta_h = std::max(54.0f * sy, (foot_y - 16.0f * sy) - cy);
            if (meta_h > 36.0f * sy) {
                dl->AddRectFilled(ImVec2(p0.x + m, cy), ImVec2(p0.x + m + cw, cy + meta_h), rgbToU32(pt.card_bg), 3.0f);
                dl->AddRect(ImVec2(p0.x + m, cy), ImVec2(p0.x + m + cw, cy + meta_h), rgbToU32(pt.border), 3.0f);
                dl->AddRectFilled(ImVec2(p0.x + m, cy), ImVec2(p0.x + m + cw, cy + 2.5f * sy), rgbToU32(pt.accent));
                dl->AddText(theme.fontPanelTitle(), sec_px, ImVec2(p0.x + m + 10.0f * sx, cy + 8.0f * sy), rgbToU32(pt.ink_primary), is_id_out ? "Metadata Laporan" : "Report Metadata");

                size_t v_cnt = 0;
                std::unordered_set<std::string> b_ids;
                for (const auto& [bid, _] : model_.board2d_docs) b_ids.insert(bid);
                for (size_t idx_i : inc_indices) {
                    if (model_.items[idx_i].kind == report::ReportItemKind::VideoFrame) ++v_cnt;
                    else if (!model_.items[idx_i].board2d_doc_id.empty()) b_ids.insert(model_.items[idx_i].board2d_doc_id);
                }
                if (v_cnt == 0) v_cnt = model_.match.total_clips;

                struct MC { const char* lid; const char* len; std::string val; };
                const MC mcs[4] = {
                    {"Analis",              "Analyst",         "Replaylark Studio"},
                    {"Tanggal Ekspor",      "Export Date",     export_date},
                    {"Jumlah Adegan",       "Video Scenes",    std::to_string(v_cnt)},
                    {"Jumlah Papan Taktik", "Tactical Boards", std::to_string(b_ids.size())}
                };
                const float mcw = (cw - 20.0f * sx) * 0.25f;
                for (int ci = 0; ci < 4; ++ci) {
                    const float mx = p0.x + m + 10.0f * sx + static_cast<float>(ci) * mcw;
                    dl->AddText(theme.fontCaption(), cap_px, ImVec2(mx, cy + 28.0f * sy), rgbToU32(pt.ink_muted), is_id_out ? mcs[ci].lid : mcs[ci].len);
                    dl->AddText(theme.fontPanelTitle(), item_px, ImVec2(mx, cy + 41.0f * sy), rgbToU32(pt.ink_primary), ellipsizeImGuiText(mcs[ci].val, mcw - 6.0f, theme.fontPanelTitle(), item_px).c_str());
                }
            }
        } else if (config_.include_summary_charts && current_page_ == 2) {
            // PAGE 2: VECTOR SUMMARY CHARTS PREVIEW
            float cy = p0.y + 34.0f * sy;
            ImGui::PushFont(theme.fontBold());
            dl->AddText(ImVec2(p0.x + m, cy), rgbToU32(pt.ink_primary), preview_i18n_.tr("report.summary_title").c_str());
            ImGui::PopFont();
            cy += 20.0f * sy;
            dl->AddRectFilled(ImVec2(p0.x + m, cy), ImVec2(p1.x - m, cy + 2.0f), rgbToU32(pt.accent));
            cy += 18.0f * sy;

            dl->AddText(ImVec2(p0.x + m, cy), rgbToU32(pt.ink_primary), preview_i18n_.tr("report.phase_breakdown").c_str());
            cy += 18.0f * sy;

            std::vector<std::pair<std::string, size_t>> phases(model_.phase_counts.begin(), model_.phase_counts.end());
            std::sort(phases.begin(), phases.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
            size_t max_v = 1;
            for (const auto& [_, v] : phases) max_v = std::max(max_v, v);

            const float lbl_w = 110.0f * sx;
            const float bar_max = std::max(40.0f, cw - lbl_w - 34.0f * sx);
            for (size_t i = 0; i < std::min<size_t>(phases.size(), 7); ++i) {
                dl->AddText(ImVec2(p0.x + m, cy), rgbToU32(pt.ink_primary), phases[i].first.c_str());
                const float bx = p0.x + m + lbl_w;
                dl->AddRectFilled(ImVec2(bx, cy + 2.0f), ImVec2(bx + bar_max, cy + 12.0f * sy), rgbToU32(pt.card_bg));
                const float bw = bar_max * (static_cast<float>(phases[i].second) / static_cast<float>(max_v));
                dl->AddRectFilled(ImVec2(bx, cy + 2.0f), ImVec2(bx + std::max(3.0f, bw), cy + 12.0f * sy), rgbToU32(pt.accent));
                dl->AddText(ImVec2(bx + bar_max + 6.0f, cy), rgbToU32(pt.ink_primary), std::to_string(phases[i].second).c_str());
                cy += 20.0f * sy;
            }

            cy += 14.0f * sy;
            dl->AddText(ImVec2(p0.x + m, cy), rgbToU32(pt.ink_primary), preview_i18n_.tr("report.sentiment_distribution").c_str());
            cy += 18.0f * sy;
            const size_t sent_tot = model_.positive_count + model_.negative_count + model_.neutral_count;
            const float bh = 16.0f * sy;
            dl->AddRectFilled(ImVec2(p0.x + m, cy), ImVec2(p0.x + m + cw, cy + bh), rgbToU32(pt.card_bg));
            if (sent_tot > 0) {
                const float wp = cw * (static_cast<float>(model_.positive_count) / static_cast<float>(sent_tot));
                const float wn = cw * (static_cast<float>(model_.negative_count) / static_cast<float>(sent_tot));
                const float wu = std::max(0.0f, cw - wp - wn);
                if (wp > 1.0f) dl->AddRectFilled(ImVec2(p0.x + m, cy), ImVec2(p0.x + m + wp, cy + bh), rgbToU32(pt.positive));
                if (wn > 1.0f) dl->AddRectFilled(ImVec2(p0.x + m + wp, cy), ImVec2(p0.x + m + wp + wn, cy + bh), rgbToU32(pt.negative));
                if (wu > 1.0f) dl->AddRectFilled(ImVec2(p0.x + m + wp + wn, cy), ImVec2(p0.x + m + cw, cy + bh), rgbToU32(pt.neutral));
            }
            dl->AddRect(ImVec2(p0.x + m, cy), ImVec2(p0.x + m + cw, cy + bh), rgbToU32(pt.border));
        } else {
            // PAGE 3+: CLICKABLE STORYBOARD SHEET PREVIEW
            const int first_sb_page = config_.include_summary_charts ? 3 : 2;
            const size_t per_page = (config_.layout == report::StoryboardLayout::FourPerPage) ? 4u : 2u;
            const size_t start_idx = static_cast<size_t>(std::max(0, current_page_ - first_sb_page)) * per_page;
            const auto inc = includedItemIndices();

            float top_y = p0.y + 30.0f * sy;
            ImGui::PushFont(theme.fontBold());
            dl->AddText(ImVec2(p0.x + m, top_y), rgbToU32(pt.ink_primary), preview_i18n_.tr("report.storyboard_title").c_str());
            ImGui::PopFont();
            top_y += 20.0f * sy;
            dl->AddRectFilled(ImVec2(p0.x + m, top_y), ImVec2(p1.x - m, top_y + 1.5f), rgbToU32(pt.accent));
            top_y += 12.0f * sy;

            const float area_h = std::max(80.0f, (foot_y - 12.0f) - top_y);
            for (size_t slot = 0; slot < per_page && (start_idx + slot) < inc.size(); ++slot) {
                const auto& item = model_.items[inc[start_idx + slot]];
                const bool is_sel = (item.id == selected_item_id_);

                ImVec2 c0, c1;
                if (config_.layout == report::StoryboardLayout::TwoPerPage) {
                    const float gap = 10.0f * sy;
                    const float ch = (area_h - gap) * 0.5f;
                    c0 = ImVec2(p0.x + m, top_y + static_cast<float>(slot) * (ch + gap));
                    c1 = ImVec2(p0.x + m + cw, c0.y + ch);
                } else {
                    const float gap = 8.0f * sx;
                    const float card_w = (cw - gap) * 0.5f;
                    const float card_h = (area_h - gap) * 0.5f;
                    const size_t col = slot % 2;
                    const size_t row = slot / 2;
                    c0 = ImVec2(p0.x + m + static_cast<float>(col) * (card_w + gap),
                                top_y + static_cast<float>(row) * (card_h + gap));
                    c1 = ImVec2(c0.x + card_w, c0.y + card_h);
                }

                dl->AddRectFilled(c0, c1, rgbToU32(pt.card_bg), 2.0f);
                dl->AddRect(
                    c0,
                    c1,
                    is_sel ? ThemePalette::toU32(pal.accent) : rgbToU32(pt.border),
                    2.0f,
                    0,
                    is_sel ? 2.2f : 1.0f
                );

                // Header text
                const std::string hdr = config_.include_timestamps
                    ? (item.title + "  (" + item.timestamp_label + ")")
                    : item.title;
                dl->AddText(ImVec2(c0.x + 8.0f, c0.y + 6.0f), rgbToU32(pt.ink_primary), hdr.c_str());

                // Lazy-cached thumbnail image
                const GlTexture* thumb = getOrCapturePreviewThumbnail(item, cb);
                const float img_w = (config_.layout == report::StoryboardLayout::TwoPerPage)
                    ? (cw * 0.52f)
                    : ((c1.x - c0.x) - 16.0f);
                const float img_h = img_w * (9.0f / 16.0f);
                const ImVec2 img0(c0.x + 8.0f, c0.y + 24.0f);
                const ImVec2 img1(img0.x + img_w, std::min(c1.y - 8.0f, img0.y + img_h));
                if (thumb != nullptr && thumb->valid()) {
                    dl->AddImage(
                        static_cast<ImTextureID>(static_cast<uintptr_t>(thumb->id())),
                        img0,
                        img1
                    );
                } else {
                    dl->AddRectFilled(img0, img1, rgbToU32(pt.page_bg));
                }
                dl->AddRect(img0, img1, rgbToU32(pt.border));

                // Notes preview snippet + QR badge indicator
                if (config_.layout == report::StoryboardLayout::TwoPerPage) {
                    const float nx = img1.x + 10.0f;
                    const float nw = std::max(40.0f, c1.x - nx - 8.0f);
                    dl->AddText(ImGui::GetFont(), ImGui::GetFontSize() * 0.88f, ImVec2(nx, img0.y), rgbToU32(pt.ink_primary),
                                item.notes.empty() ? "-" : item.notes.c_str(), nullptr, nw);
                    if (config_.include_qr && !item.optional_qr_url.empty()) {
                        const float qsz = 34.0f * sx;
                        const ImVec2 q0(c1.x - 8.0f - qsz, c1.y - 8.0f - qsz);
                        const ImVec2 q1(c1.x - 8.0f, c1.y - 8.0f);
                        dl->AddRectFilled(q0, q1, rgbToU32(pt.qr_bg));
                        dl->AddRect(q0, q1, rgbToU32(pt.qr_fg), 0.0f, 0, 1.2f);
                        dl->AddText(ImVec2(q0.x + 4.0f, q0.y + qsz * 0.28f), rgbToU32(pt.qr_fg), "QR");
                    }
                }

                // Clickable hitbox on card to select for editing in right panel
                ImGui::SetCursorScreenPos(c0);
                if (ImGui::InvisibleButton(("##A4CardHit" + std::to_string(slot)).c_str(), ImVec2(c1.x - c0.x, c1.y - c0.y))) {
                    selected_item_id_ = item.id;
                }
            }
        }

        // Reserve scroll area height
        ImGui::SetCursorScreenPos(ImVec2(p0.x, p1.y + 8.0f));
        ImGui::Dummy(ImVec2(sheet_w, 4.0f));
    }
    ImGui::EndChild();

    // Bottom Centered Preview Pagination & Zoom Controls
    const UiMetrics& um = theme.metrics();
    ImGui::Separator();
    const std::string prev_txt = ui_i18n.tr("report.prev_page");
    const std::string next_txt = ui_i18n.tr("report.next_page");
    const std::string fitp_txt = ui_i18n.tr("report.fit_page");
    const std::string fitw_txt = ui_i18n.tr("report.fit_width");
    char page_buf[48] = {};
    std::snprintf(page_buf, sizeof(page_buf), "%s %d / %d", ui_i18n.tr("report.page_label").c_str(), current_page_, total_pages);

    const float pad_btn = um.sp_16;
    const float w_prev = ImGui::CalcTextSize(prev_txt.c_str()).x + pad_btn;
    const float w_page = ImGui::CalcTextSize(page_buf).x;
    const float w_next = ImGui::CalcTextSize(next_txt.c_str()).x + pad_btn;
    const float w_fitp = ImGui::CalcTextSize(fitp_txt.c_str()).x + pad_btn;
    const float w_fitw = ImGui::CalcTextSize(fitw_txt.c_str()).x + pad_btn;
    const float group_w = w_prev + um.sp_8 + w_page + um.sp_8 + w_next + um.sp_16 + w_fitp + um.sp_4 + w_fitw;

    const float bar_avail_w = ImGui::GetContentRegionAvail().x;
    const float start_x = ImGui::GetCursorPosX() + std::max(0.0f, (bar_avail_w - group_w) * 0.5f);
    const float bar_y = ImGui::GetCursorPosY();
    const float btn_h = um.control_h_sm;

    ImGui::SetCursorPos(ImVec2(start_x, bar_y));
    ImGui::BeginDisabled(current_page_ <= 1);
    if (ImGui::Button((prev_txt + "##PrevPg").c_str(), ImVec2(w_prev, btn_h))) {
        --current_page_;
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && current_page_ <= 1) {
        ImGui::SetTooltip("%s", ui_i18n.tr("tooltips.first_page").c_str());
    }

    ImGui::SameLine(0.0f, um.sp_8);
    ImGui::SetCursorPosY(bar_y + (btn_h - ImGui::GetTextLineHeight()) * 0.5f);
    ImGui::TextColored(pal.text_secondary, "%s", page_buf);

    ImGui::SameLine(0.0f, um.sp_8);
    ImGui::SetCursorPosY(bar_y);
    ImGui::BeginDisabled(current_page_ >= total_pages);
    if (ImGui::Button((next_txt + "##NextPg").c_str(), ImVec2(w_next, btn_h))) {
        ++current_page_;
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && current_page_ >= total_pages) {
        ImGui::SetTooltip("%s", ui_i18n.tr("tooltips.last_page").c_str());
    }

    ImGui::SameLine(0.0f, um.sp_16);
    ImGui::SetCursorPosY(bar_y);
    if (!fit_width_mode_) pushAccentButton(pal);
    if (ImGui::Button((fitp_txt + "##FitPg").c_str(), ImVec2(w_fitp, btn_h))) {
        fit_width_mode_ = false;
    }
    if (!fit_width_mode_) popAccentButton();

    ImGui::SameLine(0.0f, um.sp_4);
    ImGui::SetCursorPosY(bar_y);
    if (fit_width_mode_) pushAccentButton(pal);
    if (ImGui::Button((fitw_txt + "##FitWd").c_str(), ImVec2(w_fitw, btn_h))) {
        fit_width_mode_ = true;
    }
    if (fit_width_mode_) popAccentButton();
}

void PdfReportPanel::renderRightNotesAndExportPanel(
    const ThemeManager& theme,
    const LocalizationManager& ui_i18n,
    const PdfReportPanelCallbacks& cb
) {
    const ThemePalette& pal = theme.palette();
    const UiMetrics& m = theme.metrics();

    {
        const float hdr_y = ImGui::GetCursorPosY();
        const float hdr_h = m.control_h_sm;
        ImGui::PushFont(theme.fontPanelTitle());
        ImGui::SetCursorPosY(hdr_y + (hdr_h - ImGui::GetTextLineHeight()) * 0.5f);
        ImGui::TextUnformatted(ui_i18n.tr("report.notes_export_title").c_str());
        ImGui::PopFont();
        ImGui::SetCursorPosY(hdr_y + hdr_h);
    }
    ImGui::Separator();

    // 1. Selected Storyboard Item Editor
    report::ReportItem* sel_item = nullptr;
    for (auto& it : model_.items) {
        if (it.id == selected_item_id_) {
            sel_item = &it;
            break;
        }
    }

    if (sel_item == nullptr) {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_card);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.sp_12, m.sp_12));
        if (ImGui::BeginChild(
                "##ReportNoSelCard",
                ImVec2(-1.0f, 92.0f),
                ImGuiChildFlags_Border,
                ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
            ImGui::PushFont(theme.fontPanelTitle());
            ImGui::TextColored(pal.text_primary, "%s", ui_i18n.tr("hints.report_no_sel_title").c_str());
            ImGui::PopFont();
            ImGui::Dummy(ImVec2(0.0f, 4.0f));
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(pal.text_secondary, "%s", ui_i18n.tr("report.no_item_selected").c_str());
            ImGui::PopTextWrapPos();
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    } else {
        if (synced_item_id_ != sel_item->id) {
            copyStrToBuf(sel_item->title, item_title_buf_, sizeof(item_title_buf_));
            copyStrToBuf(sel_item->notes, item_notes_buf_, sizeof(item_notes_buf_));
            copyStrToBuf(sel_item->optional_qr_url, item_qr_buf_, sizeof(item_qr_buf_));
            synced_item_id_ = sel_item->id;
        }

        ImGui::TextColored(pal.muted, "%s", ui_i18n.tr("report.card_heading").c_str());
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputText("##SelItemTitle", item_title_buf_, sizeof(item_title_buf_))) {
            sel_item->title = item_title_buf_;
        }

        ImGui::TextColored(pal.muted, "%s", ui_i18n.tr("report.tactical_notes").c_str());
        if (ImGui::InputTextMultiline("##SelItemNotes", item_notes_buf_, sizeof(item_notes_buf_), ImVec2(-1.0f, 110.0f))) {
            sel_item->notes = item_notes_buf_;
        }

        ImGui::TextColored(pal.muted, "%s", ui_i18n.tr("report.qr_link_url").c_str());
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputTextWithHint("##SelItemQr", "https://...", item_qr_buf_, sizeof(item_qr_buf_))) {
            sel_item->optional_qr_url = item_qr_buf_;
        }
        if (!isLikelyValidUrl(sel_item->optional_qr_url)) {
            ImGui::TextColored(pal.warning, "%s", ui_i18n.tr("report.qr_url_hint").c_str());
        }

        if (ImGui::Button((ui_i18n.tr("report.recapture_snapshot") + "##RecapSnap").c_str(), ImVec2(-1.0f, 0.0f))) {
            invalidateThumbnail(sel_item->id);
            if (cb.on_toast) {
                cb.on_toast(ui_i18n.tr("toasts.report_snapshot_updated"));
            }
        }
    }

    ImGui::Spacing();
    ImGui::Separator();

    // 2. Template & Independent PDF Output Language Section
    ImGui::TextColored(pal.muted, "%s", ui_i18n.tr("report.template_language_section").c_str());
    const bool is_light = (config_.template_id != "dark_brief");
    if (is_light) pushAccentButton(pal);
    if (ImGui::Button((ui_i18n.tr("report.template_light") + "##TplLight").c_str(), ImVec2(-1.0f, 0.0f))) {
        config_.template_id = "minimalist_light";
    }
    if (is_light) popAccentButton();

    if (!is_light) pushAccentButton(pal);
    if (ImGui::Button((ui_i18n.tr("report.template_dark") + "##TplDark").c_str(), ImVec2(-1.0f, 0.0f))) {
        config_.template_id = "dark_brief";
    }
    if (!is_light) popAccentButton();

    ImGui::Spacing();
    ImGui::TextColored(pal.muted, "%s", ui_i18n.tr("report.pdf_output_language").c_str());
    ImGui::SetNextItemWidth(-1.0f);
    const std::string cur_lang_label = nativeLanguageDisplayLabel(config_.output_language);
    Ui::PushPopupStyle(theme);
    if (ImGui::BeginCombo("##PdfOutLangCombo", cur_lang_label.c_str())) {
        for (const auto& code : available_locales_) {
            const bool sel = (code == config_.output_language);
            const std::string item_lbl = nativeLanguageDisplayLabel(code) + "##PdfLang_" + code;
            if (ImGui::Selectable(item_lbl.c_str(), sel)) {
                config_.output_language = code;
                ensurePreviewLanguageLoaded();
            }
            if (sel) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }
    Ui::PopPopupStyle();

    ImGui::Spacing();
    ImGui::Separator();

    // 3. Primary Accent Export PDF CTA + Post-Export Open PDF / Open Folder
    pushAccentButton(pal);
    if (ImGui::Button((ui_i18n.tr("report.export_pdf_cta") + "##ExportPdfCta").c_str(), ImVec2(-1.0f, 36.0f))) {
        if (cb.on_export_pdf_requested) {
            cb.on_export_pdf_requested(model_, config_);
        }
    }
    popAccentButton();

    if (!last_exported_pdf_path_.empty() && std::filesystem::exists(last_exported_pdf_path_)) {
        ImGui::Spacing();
        const float bw = (ImGui::GetContentRegionAvail().x - 4.0f) * 0.5f;
        if (ImGui::Button((ui_i18n.tr("report.open_pdf") + "##OpenExportedPdf").c_str(), ImVec2(bw, 0.0f))) {
            openPathInShell(last_exported_pdf_path_);
        }
        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::Button((ui_i18n.tr("report.open_folder") + "##OpenExportedDir").c_str(), ImVec2(bw, 0.0f))) {
            openPathInShell(last_exported_pdf_path_.parent_path());
        }
    }
}

std::string nativeLanguageDisplayLabel(const std::string& code) {
    struct Entry { const char* code; const char* label; };
    static constexpr Entry kMap[] = {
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
    };
    for (const auto& e : kMap) {
        if (code == e.code) {
            return e.label;
        }
    }
    return code;
}

} // namespace replaylark
