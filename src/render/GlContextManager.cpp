#include "render/GlContextManager.hpp"
#include "core/PortablePaths.hpp"
#include "core/Win32Raii.hpp"

#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>

#include <windows.h>
#include <dwmapi.h>
#include <shobjidl.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace replaylark {

namespace {

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

} // namespace

// ---------------------------------------------------------------------------
// GlTexture
// ---------------------------------------------------------------------------

void GlTexture::reset() noexcept {
    if (id_ != 0 && glfwGetCurrentContext() != nullptr) {
        glDeleteTextures(1, &id_);
    }
    id_ = 0;
    width_ = 0;
    height_ = 0;
}

void GlTexture::assign(GLuint id, int width, int height) noexcept {
    reset();
    id_ = id;
    width_ = width;
    height_ = height;
}

// ---------------------------------------------------------------------------
// GlContextManager
// ---------------------------------------------------------------------------

GlContextManager::~GlContextManager() {
    shutdown();
}

WindowRect GlContextManager::clampToActiveMonitors(const WindowRect& rect) noexcept {
    WindowRect out = rect;
    out.width = std::max(out.width, kMinWidthLogical);
    out.height = std::max(out.height, kMinHeightLogical);

    RECT query_rc{};
    query_rc.left = out.x;
    query_rc.top = out.y;
    query_rc.right = out.x + out.width;
    query_rc.bottom = out.y + out.height;

    HMONITOR mon = ::MonitorFromRect(&query_rc, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (mon != nullptr && ::GetMonitorInfoW(mon, &mi)) {
        const LONG work_w = mi.rcWork.right - mi.rcWork.left;
        const LONG work_h = mi.rcWork.bottom - mi.rcWork.top;

        if (out.width > work_w) {
            out.width = static_cast<int>(work_w);
        }
        if (out.height > work_h) {
            out.height = static_cast<int>(work_h);
        }

        // Ensure window is strictly within the active monitor work area.
        const LONG max_x = mi.rcWork.right - out.width;
        const LONG max_y = mi.rcWork.bottom - out.height;
        out.x = static_cast<int>(std::clamp<LONG>(out.x, mi.rcWork.left, std::max(mi.rcWork.left, max_x)));
        out.y = static_cast<int>(std::clamp<LONG>(out.y, mi.rcWork.top, std::max(mi.rcWork.top, max_y)));
    } else {
        out.x = 80;
        out.y = 60;
    }

    return out;
}

Result<void> GlContextManager::initialize(
    const WindowRect& saved_rect,
    const std::string& title,
    bool hidden_headless
) {
    shutdown();

    const HRESULT com_hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (SUCCEEDED(com_hr)) {
        com_initialized_ = true;
    }

    if (!glfwInit()) {
        return Result<void>::failure(ErrorCode::HardwareError, "glfwInit failed");
    }
    glfw_initialized_ = true;

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GL_TRUE);
    glfwWindowHint(GLFW_VISIBLE, hidden_headless ? GLFW_FALSE : GLFW_TRUE);
    glfwWindowHint(GLFW_MAXIMIZED, (!hidden_headless && saved_rect.maximized) ? GLFW_TRUE : GLFW_FALSE);

    const WindowRect clamped = clampToActiveMonitors(saved_rect);
    window_ = glfwCreateWindow(clamped.width, clamped.height, title.c_str(), nullptr, nullptr);
    if (window_ == nullptr) {
        shutdown();
        return Result<void>::failure(
            ErrorCode::HardwareError,
            "Failed to create OpenGL 3.3 Core GLFW window"
        );
    }

    if (!hidden_headless && !saved_rect.maximized) {
        glfwSetWindowPos(window_, clamped.x, clamped.y);
    }

    float xscale = 1.0f;
    float yscale = 1.0f;
    glfwGetWindowContentScale(window_, &xscale, &yscale);
    dpi_scale_ = std::clamp(xscale, 1.0f, 2.5f);

    const int min_w = static_cast<int>(std::lround(static_cast<float>(kMinWidthLogical) * dpi_scale_));
    const int min_h = static_cast<int>(std::lround(static_cast<float>(kMinHeightLogical) * dpi_scale_));
    glfwSetWindowSizeLimits(window_, min_w, min_h, GLFW_DONT_CARE, GLFW_DONT_CARE);

    glfwMakeContextCurrent(window_);
    glfwSwapInterval(hidden_headless ? 0 : 1);

    if (!gladLoadGLLoader(reinterpret_cast<GLADloadproc>(glfwGetProcAddress))) {
        shutdown();
        return Result<void>::failure(ErrorCode::HardwareError, "gladLoadGLLoader failed");
    }

    // Apply embedded app icon from Win32 resource to the GLFW window title bar / taskbar.
    if (HWND hwnd = glfwGetWin32Window(window_)) {
        HINSTANCE hinst = ::GetModuleHandleW(nullptr);
        HICON big_icon = static_cast<HICON>(::LoadImageW(
            hinst, MAKEINTRESOURCEW(101), IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR
        ));
        HICON small_icon = static_cast<HICON>(::LoadImageW(
            hinst, MAKEINTRESOURCEW(101), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR
        ));
        if (big_icon) {
            ::SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(big_icon));
        }
        if (small_icon) {
            ::SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(small_icon));
        }
    }

    return Result<void>::success();
}

void GlContextManager::shutdown() noexcept {
    if (window_ != nullptr) {
        glfwDestroyWindow(window_);
        window_ = nullptr;
    }
    if (glfw_initialized_) {
        glfwTerminate();
        glfw_initialized_ = false;
    }
    if (com_initialized_) {
        ::CoUninitialize();
        com_initialized_ = false;
    }
}

bool GlContextManager::shouldClose() const noexcept {
    return window_ == nullptr || glfwWindowShouldClose(window_) != 0;
}

void GlContextManager::pollEvents() const noexcept {
    glfwPollEvents();
}

void GlContextManager::swapBuffers() const noexcept {
    if (window_ != nullptr) {
        glfwSwapBuffers(window_);
    }
}

void GlContextManager::applyTitlebarDarkMode(bool dark) const noexcept {
    if (window_ == nullptr) {
        return;
    }
    HWND hwnd = glfwGetWin32Window(window_);
    if (hwnd == nullptr) {
        return;
    }
    const BOOL value = dark ? TRUE : FALSE;
    if (FAILED(::DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &value, sizeof(value)))) {
        // Fallback attribute ID 19 for earlier Windows 10 builds.
        constexpr DWORD kLegacyDarkAttr = 19;
        ::DwmSetWindowAttribute(hwnd, kLegacyDarkAttr, &value, sizeof(value));
    }
}

WindowRect GlContextManager::captureWindowRect() const noexcept {
    WindowRect r;
    if (window_ == nullptr) {
        return r;
    }
    r.maximized = (glfwGetWindowAttrib(window_, GLFW_MAXIMIZED) == GLFW_TRUE);
    if (!r.maximized) {
        glfwGetWindowPos(window_, &r.x, &r.y);
        glfwGetWindowSize(window_, &r.width, &r.height);
    }
    return r;
}

Result<GlTexture> GlContextManager::loadPngTexture(const std::filesystem::path& png_path) {
    ComPtr<IWICImagingFactory> factory;
    HRESULT hr = ::CoCreateInstance(
        CLSID_WICImagingFactory,
        nullptr,
        CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(factory.put())
    );
    if (FAILED(hr) || !factory) {
        return Result<GlTexture>::failure(ErrorCode::HardwareError, "Failed to create WIC factory");
    }

    const std::wstring long_path = PortablePaths::toWin32LongPath(png_path);
    ComPtr<IWICBitmapDecoder> decoder;
    hr = factory->CreateDecoderFromFilename(
        long_path.c_str(),
        nullptr,
        GENERIC_READ,
        WICDecodeMetadataCacheOnLoad,
        decoder.put()
    );
    if (FAILED(hr) || !decoder) {
        return Result<GlTexture>::failure(
            ErrorCode::NotFound,
            "Failed to decode PNG: " + PortablePaths::wideToUtf8(png_path.wstring())
        );
    }

    ComPtr<IWICBitmapFrameDecode> frame;
    hr = decoder->GetFrame(0, frame.put());
    if (FAILED(hr) || !frame) {
        return Result<GlTexture>::failure(ErrorCode::ParseError, "Failed to read PNG frame");
    }

    UINT width = 0;
    UINT height = 0;
    hr = frame->GetSize(&width, &height);
    if (FAILED(hr) || width == 0 || height == 0) {
        return Result<GlTexture>::failure(ErrorCode::ParseError, "Invalid PNG dimensions");
    }

    ComPtr<IWICFormatConverter> converter;
    hr = factory->CreateFormatConverter(converter.put());
    if (FAILED(hr) || !converter) {
        return Result<GlTexture>::failure(ErrorCode::HardwareError, "Failed to create WIC converter");
    }

    hr = converter->Initialize(
        frame.get(),
        GUID_WICPixelFormat32bppRGBA,
        WICBitmapDitherTypeNone,
        nullptr,
        0.0,
        WICBitmapPaletteTypeCustom
    );
    if (FAILED(hr)) {
        return Result<GlTexture>::failure(ErrorCode::ParseError, "Failed to convert PNG to RGBA");
    }

    const UINT stride = width * 4;
    std::vector<uint8_t> pixels(static_cast<size_t>(stride) * height);
    hr = converter->CopyPixels(nullptr, stride, static_cast<UINT>(pixels.size()), pixels.data());
    if (FAILED(hr)) {
        return Result<GlTexture>::failure(ErrorCode::IoError, "Failed to copy PNG pixels");
    }

    GLuint tex_id = 0;
    glGenTextures(1, &tex_id);
    glBindTexture(GL_TEXTURE_2D, tex_id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(
        GL_TEXTURE_2D,
        0,
        GL_RGBA8,
        static_cast<GLsizei>(width),
        static_cast<GLsizei>(height),
        0,
        GL_RGBA,
        GL_UNSIGNED_BYTE,
        pixels.data()
    );
    glGenerateMipmap(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, 0);

    GlTexture tex;
    tex.assign(tex_id, static_cast<int>(width), static_cast<int>(height));
    return Result<GlTexture>::success(std::move(tex));
}

std::filesystem::path GlContextManager::showOpenVideoDialog() const {
    ComPtr<IFileOpenDialog> dialog;
    HRESULT hr = ::CoCreateInstance(
        CLSID_FileOpenDialog,
        nullptr,
        CLSCTX_ALL,
        IID_PPV_ARGS(dialog.put())
    );
    if (FAILED(hr) || !dialog) {
        return {};
    }

    static constexpr COMDLG_FILTERSPEC kFilters[] = {
        {L"Match Video Files", L"*.mp4;*.mov;*.mkv;*.avi;*.ts;*.m2ts;*.mts;*.mxf;*.webm;*.m4v;*.wmv;*.flv"},
        {L"All Files", L"*.*"}
    };
    dialog->SetFileTypes(2, kFilters);
    dialog->SetTitle(L"Open Match Video - Replaylark");

    HWND owner = window_ ? glfwGetWin32Window(window_) : nullptr;
    hr = dialog->Show(owner);
    if (FAILED(hr)) {
        return {};
    }

    ComPtr<IShellItem> item;
    hr = dialog->GetResult(item.put());
    if (FAILED(hr) || !item) {
        return {};
    }

    UniqueCoTaskMem<wchar_t> file_path;
    hr = item->GetDisplayName(SIGDN_FILESYSPATH, file_path.put());
    if (FAILED(hr) || !file_path) {
        return {};
    }

    return std::filesystem::path(file_path.get());
}

} // namespace replaylark
