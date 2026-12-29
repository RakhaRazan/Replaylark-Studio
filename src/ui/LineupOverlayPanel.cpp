#include "ui/LineupOverlayPanel.hpp"

#include "core/PortablePaths.hpp"

#include <windows.h>
#include <commdlg.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <glad/glad.h>
#include <imgui.h>

#include <algorithm>
#include <cstring>

namespace replaylark {

namespace {

using Microsoft::WRL::ComPtr;

// RAII guard for Win32 OpenClipboard/CloseClipboard (Audit Gate A1).
class ClipboardGuard {
public:
    explicit ClipboardGuard(HWND owner = nullptr) noexcept
        : open_(::OpenClipboard(owner) != FALSE) {}
    ~ClipboardGuard() noexcept {
        if (open_) {
            ::CloseClipboard();
        }
    }
    ClipboardGuard(const ClipboardGuard&) = delete;
    ClipboardGuard& operator=(const ClipboardGuard&) = delete;

    bool isOpen() const noexcept { return open_; }

private:
    bool open_ = false;
};

// RAII guard for Win32 GlobalLock/GlobalUnlock (Audit Gate A1).
class GlobalLockGuard {
public:
    explicit GlobalLockGuard(HGLOBAL hmem) noexcept : hmem_(hmem) {
        if (hmem_ != nullptr) {
            ptr_ = ::GlobalLock(hmem_);
        }
    }
    ~GlobalLockGuard() noexcept {
        if (ptr_ != nullptr && hmem_ != nullptr) {
            ::GlobalUnlock(hmem_);
        }
    }
    GlobalLockGuard(const GlobalLockGuard&) = delete;
    GlobalLockGuard& operator=(const GlobalLockGuard&) = delete;

    const void* data() const noexcept { return ptr_; }

private:
    HGLOBAL hmem_ = nullptr;
    void* ptr_ = nullptr;
};

// RAII guard for screen HDC (Audit Gate A1).
class ScreenDcGuard {
public:
    ScreenDcGuard() noexcept : hdc_(::GetDC(nullptr)) {}
    ~ScreenDcGuard() noexcept {
        if (hdc_ != nullptr) {
            ::ReleaseDC(nullptr, hdc_);
        }
    }
    ScreenDcGuard(const ScreenDcGuard&) = delete;
    ScreenDcGuard& operator=(const ScreenDcGuard&) = delete;

    HDC get() const noexcept { return hdc_; }

private:
    HDC hdc_ = nullptr;
};

// Converts a Win32 DIB (BITMAPINFOHEADER + pixels) into top-down RGBA8888.
bool decodeDibToRgba(const BITMAPINFOHEADER* bih, std::vector<uint8_t>& out_rgba, int& out_w, int& out_h) {
    if (bih == nullptr || bih->biWidth <= 0 || bih->biHeight == 0) {
        return false;
    }
    if (bih->biBitCount != 24 && bih->biBitCount != 32) {
        return false;
    }

    const int width = bih->biWidth;
    const bool top_down = (bih->biHeight < 0);
    const int height = top_down ? -bih->biHeight : bih->biHeight;
    if (width > 8192 || height > 8192) {
        return false;
    }

    size_t palette_bytes = 0;
    if (bih->biCompression == BI_BITFIELDS && bih->biSize == sizeof(BITMAPINFOHEADER)) {
        palette_bytes = 12;
    } else if (bih->biClrUsed > 0) {
        palette_bytes = static_cast<size_t>(bih->biClrUsed) * sizeof(RGBQUAD);
    }

    const uint8_t* src_bits =
        reinterpret_cast<const uint8_t*>(bih) + bih->biSize + palette_bytes;
    const size_t bpp = static_cast<size_t>(bih->biBitCount / 8);
    const size_t src_stride = ((static_cast<size_t>(width) * bpp) + 3u) & ~static_cast<size_t>(3u);

    out_rgba.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u);
    for (int y = 0; y < height; ++y) {
        const int src_y = top_down ? y : (height - 1 - y);
        const uint8_t* row = src_bits + static_cast<size_t>(src_y) * src_stride;
        uint8_t* dst = out_rgba.data() + static_cast<size_t>(y) * static_cast<size_t>(width) * 4u;
        for (int x = 0; x < width; ++x) {
            const uint8_t* px = row + static_cast<size_t>(x) * bpp;
            dst[x * 4 + 0] = px[2]; // R
            dst[x * 4 + 1] = px[1]; // G
            dst[x * 4 + 2] = px[0]; // B
            dst[x * 4 + 3] = 255;   // Force opaque alpha for clipboard screenshots
        }
    }

    out_w = width;
    out_h = height;
    return true;
}

} // namespace

LineupOverlayPanel::~LineupOverlayPanel() {
    shutdown();
}

void LineupOverlayPanel::shutdown() noexcept {
    texture_ = GlTexture{};
    img_width_ = 0;
    img_height_ = 0;
}

void LineupOverlayPanel::clearImage() noexcept {
    texture_ = GlTexture{};
    img_width_ = 0;
    img_height_ = 0;
    status_message_.clear();
}

void LineupOverlayPanel::uploadRgbaImage(int width, int height, const uint8_t* rgba) {
    if (width <= 0 || height <= 0 || rgba == nullptr) {
        return;
    }
    GLuint tid = 0;
    glGenTextures(1, &tid);
    if (tid == 0) {
        return;
    }
    glBindTexture(GL_TEXTURE_2D, tid);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(
        GL_TEXTURE_2D,
        0,
        GL_RGBA8,
        width,
        height,
        0,
        GL_RGBA,
        GL_UNSIGNED_BYTE,
        rgba
    );
    glBindTexture(GL_TEXTURE_2D, 0);

    GlTexture tex;
    tex.assign(tid, width, height);
    texture_ = std::move(tex);
    img_width_ = width;
    img_height_ = height;
    status_message_.clear();
}

Result<void> LineupOverlayPanel::loadImageFromFile(const std::filesystem::path& path) {
    if (path.empty()) {
        return Result<void>::failure(ErrorCode::InvalidArgument, "Empty image path");
    }

    ComPtr<IWICImagingFactory> factory;
    HRESULT hr = ::CoCreateInstance(
        CLSID_WICImagingFactory,
        nullptr,
        CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&factory)
    );
    if (FAILED(hr) || !factory) {
        return Result<void>::failure(ErrorCode::HardwareError, "Failed to create WIC factory");
    }

    const std::wstring long_path = PortablePaths::toWin32LongPath(path);
    ComPtr<IWICBitmapDecoder> decoder;
    hr = factory->CreateDecoderFromFilename(
        long_path.c_str(),
        nullptr,
        GENERIC_READ,
        WICDecodeMetadataCacheOnDemand,
        &decoder
    );
    if (FAILED(hr) || !decoder) {
        return Result<void>::failure(ErrorCode::ParseError, "Failed to decode image file");
    }

    ComPtr<IWICBitmapFrameDecode> frame;
    hr = decoder->GetFrame(0, &frame);
    if (FAILED(hr) || !frame) {
        return Result<void>::failure(ErrorCode::ParseError, "Failed to read image frame");
    }

    UINT w = 0;
    UINT h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0 || w > 8192 || h > 8192) {
        return Result<void>::failure(ErrorCode::ParseError, "Invalid image dimensions");
    }

    ComPtr<IWICFormatConverter> converter;
    hr = factory->CreateFormatConverter(&converter);
    if (FAILED(hr) || !converter) {
        return Result<void>::failure(ErrorCode::InternalError, "Failed to create WIC converter");
    }

    hr = converter->Initialize(
        frame.Get(),
        GUID_WICPixelFormat32bppRGBA,
        WICBitmapDitherTypeNone,
        nullptr,
        0.0,
        WICBitmapPaletteTypeCustom
    );
    if (FAILED(hr)) {
        return Result<void>::failure(ErrorCode::ParseError, "Failed to convert image to RGBA");
    }

    const UINT stride = w * 4u;
    std::vector<uint8_t> rgba(static_cast<size_t>(stride) * static_cast<size_t>(h));
    hr = converter->CopyPixels(
        nullptr,
        stride,
        static_cast<UINT>(rgba.size()),
        rgba.data()
    );
    if (FAILED(hr)) {
        return Result<void>::failure(ErrorCode::IoError, "Failed to copy image pixels");
    }

    uploadRgbaImage(static_cast<int>(w), static_cast<int>(h), rgba.data());
    return Result<void>::success();
}

Result<void> LineupOverlayPanel::pasteFromClipboard() {
    ClipboardGuard clip;
    if (!clip.isOpen()) {
        return Result<void>::failure(ErrorCode::AccessDenied, "Could not open Windows clipboard");
    }

    std::vector<uint8_t> rgba;
    int width = 0;
    int height = 0;

    if (::IsClipboardFormatAvailable(CF_DIB) != FALSE) {
        HGLOBAL hdata = ::GetClipboardData(CF_DIB);
        GlobalLockGuard lock(hdata);
        const auto* bih = static_cast<const BITMAPINFOHEADER*>(lock.data());
        if (decodeDibToRgba(bih, rgba, width, height)) {
            uploadRgbaImage(width, height, rgba.data());
            return Result<void>::success();
        }
    }

    if (::IsClipboardFormatAvailable(CF_BITMAP) != FALSE) {
        HBITMAP hbmp = static_cast<HBITMAP>(::GetClipboardData(CF_BITMAP));
        BITMAP bm{};
        if (hbmp != nullptr && ::GetObjectW(hbmp, sizeof(bm), &bm) != 0 &&
            bm.bmWidth > 0 && bm.bmHeight > 0 && bm.bmWidth <= 8192 && bm.bmHeight <= 8192) {
            ScreenDcGuard dc;
            if (dc.get() != nullptr) {
                BITMAPINFO bmi{};
                bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                bmi.bmiHeader.biWidth = bm.bmWidth;
                bmi.bmiHeader.biHeight = -bm.bmHeight; // Top-down
                bmi.bmiHeader.biPlanes = 1;
                bmi.bmiHeader.biBitCount = 32;
                bmi.bmiHeader.biCompression = BI_RGB;

                std::vector<uint8_t> bgra(
                    static_cast<size_t>(bm.bmWidth) * static_cast<size_t>(bm.bmHeight) * 4u
                );
                const int scanlines = ::GetDIBits(
                    dc.get(),
                    hbmp,
                    0,
                    static_cast<UINT>(bm.bmHeight),
                    bgra.data(),
                    &bmi,
                    DIB_RGB_COLORS
                );
                if (scanlines > 0) {
                    rgba.resize(bgra.size());
                    for (size_t i = 0; i < bgra.size(); i += 4) {
                        rgba[i + 0] = bgra[i + 2];
                        rgba[i + 1] = bgra[i + 1];
                        rgba[i + 2] = bgra[i + 0];
                        rgba[i + 3] = 255;
                    }
                    uploadRgbaImage(bm.bmWidth, bm.bmHeight, rgba.data());
                    return Result<void>::success();
                }
            }
        }
    }

    return Result<void>::failure(ErrorCode::NotFound, "Clipboard does not contain an image");
}

Result<void> LineupOverlayPanel::captureFromViewport(const ViewportCanvas& viewport) {
    std::vector<uint8_t> rgba;
    int w = 0;
    int h = 0;
    const auto res = viewport.captureCurrentFrameRgba(rgba, w, h);
    if (!res.ok() || !res.value() || w <= 0 || h <= 0 || rgba.empty()) {
        return Result<void>::failure(
            ErrorCode::NotFound,
            "No decoded video frame available to capture"
        );
    }
    uploadRgbaImage(w, h, rgba.data());
    return Result<void>::success();
}

void LineupOverlayPanel::promptOpenImageDialog() {
    wchar_t file_buf[1024] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = L"Image Files (*.png;*.jpg;*.jpeg;*.webp;*.bmp)\0*.png;*.jpg;*.jpeg;*.webp;*.bmp\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = static_cast<DWORD>(std::size(file_buf));
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

    if (::GetOpenFileNameW(&ofn) != FALSE) {
        const auto res = loadImageFromFile(std::filesystem::path(file_buf));
        if (!res.ok()) {
            status_message_ = res.error().message;
        }
    }
}

void LineupOverlayPanel::render(
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    const ViewportCanvas& viewport
) {
    if (!visible_) {
        return;
    }

    const auto& pal = theme.palette();

    // Support Ctrl+V quick paste while overlay is open and user is not typing in a text field.
    const ImGuiIO& io = ImGui::GetIO();
    if (!io.WantTextInput && io.KeyCtrl && !io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_V, false)) {
        const auto paste_res = pasteFromClipboard();
        if (!paste_res.ok()) {
            status_message_ = i18n.tr("tagging.lineup_clipboard_empty");
        }
    }

    ImGui::SetNextWindowSize(ImVec2(420.0f, 340.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(280.0f, 200.0f), ImVec2(1280.0f, 960.0f));

    ImVec4 win_bg = pal.panel;
    win_bg.w = std::clamp(opacity_, 0.40f, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, win_bg);
    ImGui::PushStyleColor(ImGuiCol_Border, pal.hairline);

    const std::string title = i18n.tr("tagging.lineup_title") + "###lineup_overlay_win";
    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoFocusOnAppearing;

    if (ImGui::Begin(title.c_str(), &visible_, flags)) {
        // Action row: Open Image, Paste (Ctrl+V), Capture Frame, Clear.
        if (ImGui::SmallButton((i18n.tr("tagging.lineup_open_image") + "##lo_open").c_str())) {
            promptOpenImageDialog();
        }
        ImGui::SameLine();
        if (ImGui::SmallButton((i18n.tr("tagging.lineup_paste_clipboard") + "##lo_paste").c_str())) {
            const auto res = pasteFromClipboard();
            if (!res.ok()) {
                status_message_ = i18n.tr("tagging.lineup_clipboard_empty");
            }
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(!viewport.hasVideo());
        if (ImGui::SmallButton((i18n.tr("tagging.lineup_capture_frame") + "##lo_cap").c_str())) {
            const auto res = captureFromViewport(viewport);
            if (!res.ok()) {
                status_message_ = i18n.tr("tagging.lineup_no_video_frame");
            }
        }
        ImGui::EndDisabled();
        if (hasImage()) {
            ImGui::SameLine();
            if (ImGui::SmallButton((i18n.tr("tagging.lineup_clear") + "##lo_clr").c_str())) {
                clearImage();
            }
        }

        // Opacity slider (40%-100%) + Zoom Fit/100% + Flip H.
        int opacity_pct = std::clamp(static_cast<int>(opacity_ * 100.0f + 0.5f), 40, 100);
        ImGui::SetNextItemWidth(110.0f);
        if (ImGui::SliderInt(
                (i18n.tr("tagging.lineup_opacity") + "##lo_op").c_str(),
                &opacity_pct,
                40,
                100,
                "%d%%"
            )) {
            opacity_ = static_cast<float>(opacity_pct) / 100.0f;
        }
        ImGui::SameLine();
        const std::string zoom_lbl =
            (zoom_100_ ? i18n.tr("tagging.lineup_zoom_100") : i18n.tr("tagging.lineup_zoom_fit")) +
            "##lo_zoom";
        if (ImGui::SmallButton(zoom_lbl.c_str())) {
            zoom_100_ = !zoom_100_;
        }
        ImGui::SameLine();
        ImGui::Checkbox((i18n.tr("tagging.lineup_flip") + "##lo_flip").c_str(), &flip_h_);

        if (!status_message_.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, pal.warning);
            ImGui::TextWrapped("%s", status_message_.c_str());
            ImGui::PopStyleColor();
        }

        ImGui::Separator();

        if (ImGui::BeginChild("##lo_img_area", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None,
                              zoom_100_ ? ImGuiWindowFlags_HorizontalScrollbar : ImGuiWindowFlags_None)) {
            if (!hasImage()) {
                ImGui::PushStyleColor(ImGuiCol_Text, pal.muted);
                ImGui::TextWrapped("%s", i18n.tr("tagging.lineup_empty").c_str());
                ImGui::PopStyleColor();
            } else {
                const ImVec2 avail = ImGui::GetContentRegionAvail();
                ImVec2 draw_sz(static_cast<float>(img_width_), static_cast<float>(img_height_));
                if (!zoom_100_ && avail.x > 1.0f && avail.y > 1.0f) {
                    const float scale = std::min(avail.x / draw_sz.x, avail.y / draw_sz.y);
                    draw_sz.x *= scale;
                    draw_sz.y *= scale;
                }
                const ImVec2 uv0(flip_h_ ? 1.0f : 0.0f, 0.0f);
                const ImVec2 uv1(flip_h_ ? 0.0f : 1.0f, 1.0f);
                ImGui::PushStyleVar(ImGuiStyleVar_Alpha, std::clamp(opacity_, 0.40f, 1.0f));
                ImGui::Image(
                    static_cast<ImTextureID>(static_cast<uintptr_t>(texture_.id())),
                    draw_sz,
                    uv0,
                    uv1
                );
                ImGui::PopStyleVar();
            }
        }
        ImGui::EndChild();
    }
    ImGui::End();

    ImGui::PopStyleColor(2);
}

} // namespace replaylark
