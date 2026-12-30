#include "v2/V2HostWindow.hpp"

#include <glad/glad.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>
#include <wrl/event.h>
#include <wrl/implements.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

namespace replaylark::v2 {

namespace {

constexpr UINT_PTR kRenderTimerId = 1001;
constexpr UINT kRenderIntervalMs = 16; // ~60 Hz
constexpr UINT kMsgSyncViewport = WM_APP + 101;
constexpr UINT kMsgSyncViewportVisibility = WM_APP + 102;
constexpr wchar_t kHostWindowClass[] = L"ReplaylarkV2HostWindowClass";
constexpr wchar_t kGlChildWindowClass[] = L"ReplaylarkV2GlChildClass";
constexpr wchar_t kPresenterWindowClass[] = L"ReplaylarkV2PresenterClass";

// Minimal WGL ARB constants for OpenGL 3.3 Core context creation without GLFW.
constexpr int WGL_CONTEXT_MAJOR_VERSION_ARB = 0x2091;
constexpr int WGL_CONTEXT_MINOR_VERSION_ARB = 0x2092;
constexpr int WGL_CONTEXT_PROFILE_MASK_ARB = 0x9126;
constexpr int WGL_CONTEXT_CORE_PROFILE_BIT_ARB = 0x00000001;

using PFNWGLCREATECONTEXTATTRIBSARBPROC = HGLRC(WINAPI*)(HDC, HGLRC, const int*);

// Fullscreen procedural GLSL 3.30 Core shader:
// Mode 0: Animated 60fps Tactical Pitch (turf stripes, pitch lines, moving player rings & ball)
// Mode 1: SMPTE-inspired Demo Video Test Pattern with sweeping timebar
const char* kPoCVertexShader = R"GLSL(
#version 330 core
out vec2 vUv;
void main() {
    vec2 pos = vec2((gl_VertexID == 1) ? 3.0 : -1.0, (gl_VertexID == 2) ? 3.0 : -1.0);
    vUv = pos * 0.5 + 0.5;
    gl_Position = vec4(pos, 0.0, 1.0);
}
)GLSL";

const char* kPoCFragmentShader = R"GLSL(
#version 330 core
in vec2 vUv;
out vec4 FragColor;

uniform float uTime;
uniform vec2 uResolution;
uniform int uPatternMode;

void main() {
    vec2 uv = vUv;
    float aspect = max(uResolution.x, 1.0) / max(uResolution.y, 1.0);

    if (uPatternMode == 1) {
        // Mode 1: Broadcast Test Pattern (SMPTE-style bars + 60fps sweep line)
        vec3 bars[7];
        bars[0] = vec3(0.75, 0.75, 0.75);
        bars[1] = vec3(0.75, 0.75, 0.08);
        bars[2] = vec3(0.08, 0.75, 0.75);
        bars[3] = vec3(0.08, 0.75, 0.08);
        bars[4] = vec3(0.75, 0.08, 0.75);
        bars[5] = vec3(0.75, 0.08, 0.08);
        bars[6] = vec3(0.12, 0.16, 0.72);
        int idx = clamp(int(floor(uv.x * 7.0)), 0, 6);
        vec3 col = bars[idx] * (uv.y > 0.22 ? 0.78 : 0.22);

        float sweepX = fract(uTime * 0.35);
        float sweep = smoothstep(0.012, 0.0, abs(uv.x - sweepX));
        col = mix(col, vec3(0.97, 0.71, 0.80), sweep * 0.9);
        FragColor = vec4(col, 1.0);
        return;
    }

    // Mode 0: Animated 60fps Tactical Football Pitch
    float stripe = step(0.5, fract(uv.x * 14.0));
    vec3 turfDark = vec3(0.09, 0.27, 0.14);
    vec3 turfLight = vec3(0.11, 0.32, 0.16);
    vec3 col = mix(turfDark, turfLight, stripe);

    // Subtle stadium vignette
    float vig = length((uv - 0.5) * vec2(1.15, 1.0));
    col *= (1.0 - smoothstep(0.35, 0.95, vig) * 0.35);

    // Pitch touchlines & halfway line
    vec2 pad = vec2(0.06, 0.09);
    vec2 p = (uv - pad) / (1.0 - 2.0 * pad);
    bool inPitch = (p.x >= 0.0 && p.x <= 1.0 && p.y >= 0.0 && p.y <= 1.0);
    float lw = 0.0035;
    float lineMask = 0.0;
    if (inPitch) {
        if (p.x < lw || p.x > 1.0 - lw || p.y < lw || p.y > 1.0 - lw) lineMask = 1.0;
        if (abs(p.x - 0.5) < lw * 0.8) lineMask = 1.0;

        // Center circle
        vec2 cDelta = (p - vec2(0.5, 0.5)) * vec2(aspect, 1.0);
        float cDist = abs(length(cDelta) - 0.16);
        lineMask = max(lineMask, smoothstep(0.006, 0.002, cDist));

        // Penalty boxes
        bool leftBox = (p.x < 0.16 && p.y > 0.22 && p.y < 0.78);
        bool rightBox = (p.x > 0.84 && p.y > 0.22 && p.y < 0.78);
        if (leftBox && (abs(p.x - 0.16) < lw || abs(p.y - 0.22) < lw || abs(p.y - 0.78) < lw)) lineMask = 1.0;
        if (rightBox && (abs(p.x - 0.84) < lw || abs(p.y - 0.22) < lw || abs(p.y - 0.78) < lw)) lineMask = 1.0;
    }
    col = mix(col, vec3(0.92, 0.96, 0.93), lineMask * 0.82);

    // Animated tactical player rings (Indigo & Lark Pink)
    vec2 homePos = vec2(0.45 + 0.18 * sin(uTime * 0.9), 0.50 + 0.16 * cos(uTime * 0.65));
    vec2 awayPos = vec2(0.55 + 0.16 * cos(uTime * 0.8), 0.50 - 0.18 * sin(uTime * 0.75));
    vec2 ballPos = mix(homePos, awayPos, 0.5 + 0.45 * sin(uTime * 2.1));

    float dHome = length((uv - homePos) * vec2(aspect, 1.0));
    float dAway = length((uv - awayPos) * vec2(aspect, 1.0));
    float dBall = length((uv - ballPos) * vec2(aspect, 1.0));

    float ringHome = smoothstep(0.007, 0.002, abs(dHome - 0.036));
    float ringAway = smoothstep(0.007, 0.002, abs(dAway - 0.036));
    float ballDot = smoothstep(0.014, 0.008, dBall);

    col = mix(col, vec3(0.36, 0.30, 0.90), ringHome);
    col = mix(col, vec3(0.97, 0.71, 0.80), ringAway);
    col = mix(col, vec3(1.0, 0.82, 0.40), ballDot);

    FragColor = vec4(col, 1.0);
}
)GLSL";

// Minimal WRL COM implementation of ICoreWebView2EnvironmentOptions to pass V8 heap limit cleanly.
class WebView2EnvOptions final
    : public Microsoft::WRL::RuntimeClass<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
          ICoreWebView2EnvironmentOptions> {
public:
    explicit WebView2EnvOptions(std::wstring browser_args)
        : browser_args_(std::move(browser_args)) {}

    HRESULT STDMETHODCALLTYPE get_AdditionalBrowserArguments(LPWSTR* out_value) override {
        if (!out_value) return E_POINTER;
        const size_t bytes = (browser_args_.size() + 1) * sizeof(wchar_t);
        *out_value = static_cast<LPWSTR>(CoTaskMemAlloc(bytes));
        if (!*out_value) return E_OUTOFMEMORY;
        std::memcpy(*out_value, browser_args_.c_str(), bytes);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE put_AdditionalBrowserArguments(LPCWSTR in_value) override {
        browser_args_ = in_value ? in_value : L"";
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_Language(LPWSTR* out_value) override {
        if (!out_value) return E_POINTER;
        *out_value = nullptr;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE put_Language(LPCWSTR) override { return S_OK; }

    HRESULT STDMETHODCALLTYPE get_TargetCompatibleBrowserVersion(LPWSTR* out_value) override {
        if (!out_value) return E_POINTER;
        *out_value = nullptr;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE put_TargetCompatibleBrowserVersion(LPCWSTR) override { return S_OK; }

    HRESULT STDMETHODCALLTYPE get_AllowSingleSignOnUsingOSPrimaryAccount(BOOL* allow) override {
        if (!allow) return E_POINTER;
        *allow = FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE put_AllowSingleSignOnUsingOSPrimaryAccount(BOOL) override { return S_OK; }

private:
    std::wstring browser_args_;
};

unsigned int compileShader(GLenum type, const char* src) {
    const GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, nullptr);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

} // namespace

V2HostWindow::V2HostWindow(
    const PortablePaths& paths,
    const HardwareCapabilities& hw_caps,
    const V2HostConfig& config
)
    : paths_(paths),
      hw_caps_(hw_caps),
      config_(config),
      composition_mode_(selectCompositionMode(hw_caps, config)),
      webview2_version_(detectWebView2Version()),
      start_time_(std::chrono::steady_clock::now()),
      last_frame_time_(start_time_) {
    bridge::V2HostCallbacks cb;
    cb.get_host_hwnd = [this]() { return host_hwnd_; };
    cb.get_viewport_mode = [this]() { return std::string(compositionModeToString(composition_mode_)); };
    cb.get_webview2_version = [this]() { return webview2_version_; };
    cb.get_live_fps = [this]() { return smoothed_fps_; };
    cb.is_force_cpu = [this]() { return config_.force_cpu; };
    cb.toggle_presenter = [this]() { return togglePresenterWindow(); };
    cb.get_presenter_state = [this]() { return presenterStateJson(); };

    session_bridge_ = std::make_unique<bridge::V2SessionBridge>(paths_, hw_caps_, std::move(cb));
    registerAllRpcMethods(dispatcher_);
}

V2HostWindow::~V2HostWindow() {
    shutdown();
}

std::string V2HostWindow::detectWebView2Version() {
    LPWSTR version_wide = nullptr;
    const HRESULT hr = GetAvailableCoreWebView2BrowserVersionString(nullptr, &version_wide);
    if (FAILED(hr) || !version_wide) {
        return {};
    }
    std::wstring ws(version_wide);
    CoTaskMemFree(version_wide);
    return PortablePaths::wideToUtf8(ws);
}

CompositionMode V2HostWindow::selectCompositionMode(
    const HardwareCapabilities& hw_caps,
    const V2HostConfig& config
) noexcept {
    if (config.force_child_hwnd || config.force_cpu) {
        return CompositionMode::ChildHwndFallback;
    }
    if (hw_caps.tier == HardwareTier::Tier0_LegacyCpu) {
        return CompositionMode::ChildHwndFallback;
    }
    return CompositionMode::DirectComposition;
}

void V2HostWindow::registerPhase0RpcMethods(bridge::RpcDispatcher& dispatcher) {
    dispatcher.registerMethod("system.ping", [](const nlohmann::json& params) {
        const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()
        ).count();
        const int64_t echo_ts = params.value("client_ts_ms", int64_t{0});
        return bridge::RpcResult::success({
            {"pong", true},
            {"server_ts_ms", now_ms},
            {"echo_client_ts_ms", echo_ts}
        });
    });

    dispatcher.registerMethod("system.getHardwareInfo", [this](const nlohmann::json&) {
        const int effective_tier = config_.force_cpu ? 0 : static_cast<int>(hw_caps_.tier);
        return bridge::RpcResult::success({
            {"hardware_tier", effective_tier},
            {"gpu_name", hw_caps_.selected_gpu.name},
            {"cpu_brand", hw_caps_.cpu_brand},
            {"total_ram_mb", hw_caps_.total_ram_mb},
            {"composition_mode", compositionModeToString(composition_mode_)},
            {"webview2_version", webview2_version_},
            {"force_cpu", config_.force_cpu},
            {"force_child_hwnd", config_.force_child_hwnd},
            {"reduced_effects_default", effective_tier == 0}
        });
    });

    dispatcher.registerMethod("viewport.setRect", [this](const nlohmann::json& params) {
        if (!params.contains("width") || !params.contains("height")) {
            return bridge::RpcResult::failure("INVALID_PARAMS", "viewport.setRect requires width and height");
        }
        ViewportRect r;
        r.x = params.value("x", 0);
        r.y = params.value("y", 0);
        r.width = std::max(1, params.value("width", 1));
        r.height = std::max(1, params.value("height", 1));
        r.dpr = std::clamp(params.value("dpr", 1.0), 0.5, 4.0);
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            viewport_rect_ = r;
        }
        if (host_hwnd_) {
            PostMessageW(host_hwnd_, kMsgSyncViewport, 0, 0);
        }
        return bridge::RpcResult::success({
            {"applied", true},
            {"x", r.x},
            {"y", r.y},
            {"width", r.width},
            {"height", r.height},
            {"dpr", r.dpr}
        });
    });

    dispatcher.registerMethod("viewport.toggleTestPattern", [this](const nlohmann::json&) {
        const int next = (pattern_mode_.load() == 0) ? 1 : 0;
        pattern_mode_.store(next);
        return bridge::RpcResult::success({
            {"pattern_mode", next == 0 ? "animated_pitch" : "demo_bars"},
            {"label", next == 0 ? "Animated 60fps Tactical Pitch" : "SMPTE Demo Video Test Pattern"}
        });
    });

    dispatcher.registerMethod("viewport.setVisible", [this](const nlohmann::json& params) {
        const bool vis = params.value("visible", true);
        setViewportVisible(vis);
        return bridge::RpcResult::success({
            {"visible", vis},
            {"composition_mode", compositionModeToString(composition_mode_)}
        });
    });
}

void V2HostWindow::registerAllRpcMethods(bridge::RpcDispatcher& dispatcher) {
    registerPhase0RpcMethods(dispatcher);
    if (session_bridge_) {
        session_bridge_->registerMethods(dispatcher);
    }
}

void V2HostWindow::setViewportVisible(bool visible) {
    viewport_visible_.store(visible);
    if (host_hwnd_) {
        PostMessageW(host_hwnd_, kMsgSyncViewportVisibility, visible ? 1 : 0, 0);
    }
}

nlohmann::json V2HostWindow::presenterStateJson() const {
    return {
        {"open", presenter_hwnd_ != nullptr && IsWindow(presenter_hwnd_) != FALSE},
        {"monitorLabel", presenter_monitor_label_},
        {"borderless", presenter_borderless_}
    };
}

bool V2HostWindow::togglePresenterWindow() {
    if (presenter_hwnd_ && IsWindow(presenter_hwnd_)) {
        DestroyWindow(presenter_hwnd_);
        presenter_hwnd_ = nullptr;
        postJsonToUi(bridge::RpcDispatcher::makePushEventJson("presenter.stateChanged", presenterStateJson()));
        return false;
    }

    if (!instance_) {
        return false;
    }

    WNDCLASSEXW pwc{};
    pwc.cbSize = sizeof(WNDCLASSEXW);
    pwc.style = CS_HREDRAW | CS_VREDRAW;
    pwc.lpfnWndProc = &V2HostWindow::presenterWndProc;
    pwc.hInstance = instance_;
    pwc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    pwc.hbrBackground = CreateSolidBrush(RGB(12, 24, 16));
    pwc.lpszClassName = kPresenterWindowClass;
    RegisterClassExW(&pwc);

    const auto displays = bridge::V2SessionBridge::enumerateDisplays();
    int target_x = 120;
    int target_y = 120;
    int target_w = 960;
    int target_h = 540;
    DWORD style = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
    presenter_borderless_ = false;
    presenter_monitor_label_ = "Preview Presenter (Single Display)";

    const int pref_idx = session_bridge_ ? session_bridge_->settings().dual_screen_monitor_index : 1;
    const bool pref_borderless = session_bridge_ ? session_bridge_->settings().dual_screen_borderless : true;

    if (displays.size() > 1) {
        const auto& d = (pref_idx >= 0 && static_cast<size_t>(pref_idx) < displays.size())
            ? displays[static_cast<size_t>(pref_idx)]
            : displays[1];
        target_x = d.x;
        target_y = d.y;
        target_w = d.width;
        target_h = d.height;
        presenter_monitor_label_ = d.name;
        if (pref_borderless) {
            style = WS_POPUP | WS_VISIBLE;
            presenter_borderless_ = true;
        }
    }

    presenter_hwnd_ = CreateWindowExW(
        WS_EX_APPWINDOW,
        kPresenterWindowClass,
        L"Replaylark v2.0 - Dual-Screen Clean Feed (ESC to close)",
        style,
        target_x,
        target_y,
        target_w,
        target_h,
        nullptr,
        nullptr,
        instance_,
        this
    );

    postJsonToUi(bridge::RpcDispatcher::makePushEventJson("presenter.stateChanged", presenterStateJson()));
    return presenter_hwnd_ != nullptr;
}

std::filesystem::path V2HostWindow::resolveUiDistDir() const {
    const auto dev_dist = paths_.masterRoot() / L"ui-web" / L"dist";
    if (std::filesystem::exists(dev_dist / L"index.html")) {
        return dev_dist;
    }
    const auto portable_dist = paths_.runtimeDir() / L"ui-web";
    if (std::filesystem::exists(portable_dist / L"index.html")) {
        return portable_dist;
    }
    return dev_dist;
}

bool V2HostWindow::create(HINSTANCE instance) {
    instance_ = instance;

    if (webview2_version_.empty()) {
        MessageBoxW(
            nullptr,
            L"Replaylark v2.0 requires the Microsoft Edge WebView2 Evergreen Runtime.\n\n"
            L"Please install the official Evergreen Standalone Installer from Microsoft:\n"
            L"https://go.microsoft.com/fwlink/p/?LinkId=2124703\n\n"
            L"On air-gapped Windows 10 LTSC systems, run the x64 Evergreen Standalone Installer once and relaunch ReplaylarkV2.",
            L"Replaylark v2.0 - WebView2 Runtime Required",
            MB_OK | MB_ICONWARNING
        );
        return false;
    }

    WNDCLASSEXW host_wc{};
    host_wc.cbSize = sizeof(WNDCLASSEXW);
    host_wc.style = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
    host_wc.lpfnWndProc = &V2HostWindow::hostWndProc;
    host_wc.hInstance = instance_;
    host_wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    host_wc.hbrBackground = CreateSolidBrush(RGB(15, 16, 18));
    host_wc.lpszClassName = kHostWindowClass;
    RegisterClassExW(&host_wc);

    WNDCLASSEXW child_wc{};
    child_wc.cbSize = sizeof(WNDCLASSEXW);
    child_wc.style = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
    child_wc.lpfnWndProc = &V2HostWindow::glChildWndProc;
    child_wc.hInstance = instance_;
    child_wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    child_wc.lpszClassName = kGlChildWindowClass;
    RegisterClassExW(&child_wc);

    host_hwnd_ = CreateWindowExW(
        0,
        kHostWindowClass,
        config_.window_title.c_str(),
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        config_.initial_width,
        config_.initial_height,
        nullptr,
        nullptr,
        instance_,
        this
    );

    if (!host_hwnd_) {
        return false;
    }

    // Apply dark titlebar on Win10 1809+ / Win11
    const BOOL dark_mode = TRUE;
    DwmSetWindowAttribute(host_hwnd_, 20, &dark_mode, sizeof(dark_mode));

    // Enable native Win32 drag-and-drop fallback
    DragAcceptFiles(host_hwnd_, TRUE);

    if (composition_mode_ == CompositionMode::DirectComposition) {
        if (!initDirectComposition()) {
            composition_mode_ = CompositionMode::ChildHwndFallback;
        }
    }

    if (!initOpenGlSurface()) {
        return false;
    }

    if (!initWebView2()) {
        return false;
    }

    ShowWindow(host_hwnd_, SW_SHOW);
    UpdateWindow(host_hwnd_);
    SetTimer(host_hwnd_, kRenderTimerId, kRenderIntervalMs, nullptr);
    return true;
}

bool V2HostWindow::initDirectComposition() {
    D3D_FEATURE_LEVEL level{};
    HRESULT hr = D3D11CreateDevice(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        nullptr,
        0,
        D3D11_SDK_VERSION,
        &d3d11_device_,
        &level,
        nullptr
    );
    if (FAILED(hr) || !d3d11_device_) {
        return false;
    }

    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_device;
    hr = d3d11_device_.As(&dxgi_device);
    if (FAILED(hr) || !dxgi_device) {
        return false;
    }

    hr = DCompositionCreateDevice(dxgi_device.Get(), IID_PPV_ARGS(&dcomp_device_));
    if (FAILED(hr) || !dcomp_device_) {
        return false;
    }

    hr = dcomp_device_->CreateTargetForHwnd(host_hwnd_, TRUE, &dcomp_target_);
    if (FAILED(hr) || !dcomp_target_) {
        return false;
    }

    hr = dcomp_device_->CreateVisual(&dcomp_root_visual_);
    if (FAILED(hr) || !dcomp_root_visual_) {
        return false;
    }

    hr = dcomp_target_->SetRoot(dcomp_root_visual_.Get());
    if (FAILED(hr)) {
        return false;
    }

    dcomp_device_->Commit();
    return true;
}

bool V2HostWindow::initOpenGlSurface() {
    if (composition_mode_ == CompositionMode::ChildHwndFallback) {
        RECT client{};
        GetClientRect(host_hwnd_, &client);
        gl_hwnd_ = CreateWindowExW(
            0,
            kGlChildWindowClass,
            L"",
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
            0,
            44,
            std::max<int>(1, client.right - client.left),
            std::max<int>(1, client.bottom - client.top - 44),
            host_hwnd_,
            nullptr,
            instance_,
            this
        );
        if (!gl_hwnd_) {
            return false;
        }
        gl_dc_ = GetDC(gl_hwnd_);
    } else {
        gl_dc_ = GetDC(host_hwnd_);
    }

    if (!gl_dc_) {
        return false;
    }

    PIXELFORMATDESCRIPTOR pfd{};
    pfd.nSize = sizeof(PIXELFORMATDESCRIPTOR);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cDepthBits = 24;
    pfd.iLayerType = PFD_MAIN_PLANE;

    const int pf = ChoosePixelFormat(gl_dc_, &pfd);
    if (pf == 0 || !SetPixelFormat(gl_dc_, pf, &pfd)) {
        return false;
    }

    HGLRC temp_rc = wglCreateContext(gl_dc_);
    if (!temp_rc || !wglMakeCurrent(gl_dc_, temp_rc)) {
        if (temp_rc) wglDeleteContext(temp_rc);
        return false;
    }

    const auto create_attribs = reinterpret_cast<PFNWGLCREATECONTEXTATTRIBSARBPROC>(
        wglGetProcAddress("wglCreateContextAttribsARB")
    );
    if (create_attribs) {
        const int attribs[] = {
            WGL_CONTEXT_MAJOR_VERSION_ARB, 3,
            WGL_CONTEXT_MINOR_VERSION_ARB, 3,
            WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_CORE_PROFILE_BIT_ARB,
            0
        };
        gl_rc_ = create_attribs(gl_dc_, nullptr, attribs);
    }

    if (gl_rc_) {
        wglMakeCurrent(nullptr, nullptr);
        wglDeleteContext(temp_rc);
        if (!wglMakeCurrent(gl_dc_, gl_rc_)) {
            return false;
        }
    } else {
        gl_rc_ = temp_rc;
    }

    if (!gladLoadGL()) {
        return false;
    }

    const GLuint vs = compileShader(GL_VERTEX_SHADER, kPoCVertexShader);
    const GLuint fs = compileShader(GL_FRAGMENT_SHADER, kPoCFragmentShader);
    if (vs == 0 || fs == 0) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return false;
    }

    gl_program_ = glCreateProgram();
    glAttachShader(gl_program_, vs);
    glAttachShader(gl_program_, fs);
    glLinkProgram(gl_program_);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint linked = 0;
    glGetProgramiv(gl_program_, GL_LINK_STATUS, &linked);
    if (!linked) {
        glDeleteProgram(gl_program_);
        gl_program_ = 0;
        return false;
    }

    glGenVertexArrays(1, &gl_vao_);
    gl_ready_ = true;
    return true;
}

void V2HostWindow::shutdownOpenGlSurface() noexcept {
    if (gl_dc_ && gl_rc_) {
        wglMakeCurrent(gl_dc_, gl_rc_);
        if (gl_vao_ != 0) {
            glDeleteVertexArrays(1, &gl_vao_);
            gl_vao_ = 0;
        }
        if (gl_program_ != 0) {
            glDeleteProgram(gl_program_);
            gl_program_ = 0;
        }
        wglMakeCurrent(nullptr, nullptr);
        wglDeleteContext(gl_rc_);
        gl_rc_ = nullptr;
    }
    if (gl_dc_) {
        ReleaseDC(gl_hwnd_ ? gl_hwnd_ : host_hwnd_, gl_dc_);
        gl_dc_ = nullptr;
    }
    if (gl_hwnd_) {
        DestroyWindow(gl_hwnd_);
        gl_hwnd_ = nullptr;
    }
    gl_ready_ = false;
}

void V2HostWindow::syncGlViewportBounds() {
    if (!host_hwnd_) return;

    ViewportRect rect;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        rect = viewport_rect_;
    }

    const int px_x = static_cast<int>(std::lround(rect.x * rect.dpr));
    const int px_y = static_cast<int>(std::lround(rect.y * rect.dpr));
    const int px_w = std::max(1, static_cast<int>(std::lround(rect.width * rect.dpr)));
    const int px_h = std::max(1, static_cast<int>(std::lround(rect.height * rect.dpr)));

    if (composition_mode_ == CompositionMode::ChildHwndFallback && gl_hwnd_) {
        const bool vis = viewport_visible_.load();
        ShowWindow(gl_hwnd_, vis ? SW_SHOWNA : SW_HIDE);
        if (vis) {
            SetWindowPos(
                gl_hwnd_,
                HWND_TOP,
                px_x,
                px_y,
                px_w,
                px_h,
                SWP_NOACTIVATE | SWP_SHOWWINDOW
            );
        }
    }
}

void V2HostWindow::renderOpenGlFrame() {
    if (!gl_ready_ || !gl_dc_ || !gl_rc_) return;

    const auto now = std::chrono::steady_clock::now();
    const double dt_sec = std::chrono::duration<double>(now - last_frame_time_).count();
    last_frame_time_ = now;
    if (dt_sec > 0.0005) {
        const double inst_fps = std::clamp(1.0 / dt_sec, 1.0, 240.0);
        smoothed_fps_ = smoothed_fps_ * 0.9 + inst_fps * 0.1;
    }
    const float elapsed_sec = static_cast<float>(
        std::chrono::duration<double>(now - start_time_).count()
    );

    wglMakeCurrent(gl_dc_, gl_rc_);

    RECT target_rc{};
    GetClientRect(gl_hwnd_ ? gl_hwnd_ : host_hwnd_, &target_rc);
    const int fb_w = std::max<int>(1, target_rc.right - target_rc.left);
    const int fb_h = std::max<int>(1, target_rc.bottom - target_rc.top);

    glViewport(0, 0, fb_w, fb_h);
    glClearColor(0.059f, 0.063f, 0.071f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    if (!viewport_visible_.load()) {
        SwapBuffers(gl_dc_);
        return;
    }

    if (composition_mode_ == CompositionMode::DirectComposition) {
        ViewportRect rect;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            rect = viewport_rect_;
        }
        const int vx = static_cast<int>(std::lround(rect.x * rect.dpr));
        const int vw = std::max(1, static_cast<int>(std::lround(rect.width * rect.dpr)));
        const int vh = std::max(1, static_cast<int>(std::lround(rect.height * rect.dpr)));
        const int vy = std::max(0, fb_h - static_cast<int>(std::lround((rect.y + rect.height) * rect.dpr)));
        glViewport(vx, vy, vw, vh);
    }

    glUseProgram(gl_program_);
    glUniform1f(glGetUniformLocation(gl_program_, "uTime"), playing_.load() ? elapsed_sec : 0.0f);
    glUniform2f(glGetUniformLocation(gl_program_, "uResolution"), static_cast<float>(fb_w), static_cast<float>(fb_h));
    glUniform1i(glGetUniformLocation(gl_program_, "uPatternMode"), pattern_mode_.load());

    glBindVertexArray(gl_vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    glUseProgram(0);

    SwapBuffers(gl_dc_);

    ++frame_counter_;
    if (webview_ && (frame_counter_ % 2 == 0)) {
        emitPlayheadTelemetry();
    }
}

void V2HostWindow::emitPlayheadTelemetry() {
    const auto now = std::chrono::steady_clock::now();
    const int64_t time_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        now - start_time_
    ).count();

    const std::string json = bridge::RpcDispatcher::makePushEventJson("telemetry.playhead", {
        {"time_ms", time_ms},
        {"fps", smoothed_fps_},
        {"playing", playing_.load()},
        {"composition_mode", compositionModeToString(composition_mode_)},
        {"pattern_mode", pattern_mode_.load() == 0 ? "animated_pitch" : "demo_bars"}
    });
    postJsonToUi(json);
}

bool V2HostWindow::initWebView2() {
    const auto user_data_dir = paths_.cacheDir() / L"webview2";
    std::error_code ec;
    std::filesystem::create_directories(user_data_dir, ec);

    auto options = Microsoft::WRL::Make<WebView2EnvOptions>(
        L"--js-flags=--max-old-space-size=1024"
    );

    auto env_handler = Microsoft::WRL::Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
        [this](HRESULT hr, ICoreWebView2Environment* env) -> HRESULT {
            onWebView2EnvironmentCreated(hr, env);
            return S_OK;
        }
    );

    const HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr,
        user_data_dir.c_str(),
        options.Get(),
        env_handler.Get()
    );
    return SUCCEEDED(hr);
}

void V2HostWindow::onWebView2EnvironmentCreated(HRESULT hr, ICoreWebView2Environment* env) {
    if (FAILED(hr) || !env || shut_down_) {
        return;
    }
    webview_env_ = env;

    if (composition_mode_ == CompositionMode::DirectComposition) {
        Microsoft::WRL::ComPtr<ICoreWebView2Environment3> env3;
        if (SUCCEEDED(env->QueryInterface(IID_PPV_ARGS(&env3))) && env3) {
            auto comp_handler = Microsoft::WRL::Callback<
                ICoreWebView2CreateCoreWebView2CompositionControllerCompletedHandler>(
                [this](HRESULT chr, ICoreWebView2CompositionController* comp_ctrl) -> HRESULT {
                    onWebView2CompositionControllerCreated(chr, comp_ctrl);
                    return S_OK;
                }
            );
            env3->CreateCoreWebView2CompositionController(host_hwnd_, comp_handler.Get());
            return;
        }
        composition_mode_ = CompositionMode::ChildHwndFallback;
    }

    auto ctrl_handler = Microsoft::WRL::Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
        [this](HRESULT chr, ICoreWebView2Controller* ctrl) -> HRESULT {
            onWebView2ControllerCreated(chr, ctrl);
            return S_OK;
        }
    );
    env->CreateCoreWebView2Controller(host_hwnd_, ctrl_handler.Get());
}

void V2HostWindow::onWebView2CompositionControllerCreated(
    HRESULT hr,
    ICoreWebView2CompositionController* comp_controller
) {
    if (FAILED(hr) || !comp_controller || shut_down_) {
        return;
    }
    webview_comp_controller_ = comp_controller;
    comp_controller->QueryInterface(IID_PPV_ARGS(&webview_controller_));
    if (dcomp_root_visual_) {
        webview_comp_controller_->put_RootVisualTarget(dcomp_root_visual_.Get());
        if (dcomp_device_) {
            dcomp_device_->Commit();
        }
    }
    finalizeWebView2Setup();
}

void V2HostWindow::onWebView2ControllerCreated(HRESULT hr, ICoreWebView2Controller* controller) {
    if (FAILED(hr) || !controller || shut_down_) {
        return;
    }
    webview_controller_ = controller;
    finalizeWebView2Setup();
}

void V2HostWindow::finalizeWebView2Setup() {
    if (!webview_controller_) return;

    webview_controller_->get_CoreWebView2(&webview_);
    if (!webview_) return;

    // Transparent WebView2 background for DirectComposition cutout
    Microsoft::WRL::ComPtr<ICoreWebView2Controller2> ctrl2;
    if (SUCCEEDED(webview_controller_.As(&ctrl2)) && ctrl2) {
        COREWEBVIEW2_COLOR transparent{0, 0, 0, 0};
        ctrl2->put_DefaultBackgroundColor(transparent);
    }

    // Map strict local virtual hosts (no file:// or open localhost ports)
    Microsoft::WRL::ComPtr<ICoreWebView2_3> webview3;
    if (SUCCEEDED(webview_.As(&webview3)) && webview3) {
        const auto ui_dist = resolveUiDistDir();
        webview3->SetVirtualHostNameToFolderMapping(
            L"app.replaylark.local",
            ui_dist.c_str(),
            COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW
        );
        webview3->SetVirtualHostNameToFolderMapping(
            L"assets.replaylark.local",
            paths_.assetsDir().c_str(),
            COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW
        );
    }

    // Wire incoming JSON-RPC messages + WebView2 native file drop AdditionalObjects (UI -> C++)
    EventRegistrationToken msg_token{};
    webview_->add_WebMessageReceived(
        Microsoft::WRL::Callback<ICoreWebView2WebMessageReceivedEventHandler>(
            [this](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                // Check for AdditionalObjects (real native file paths from drag-and-drop)
                Microsoft::WRL::ComPtr<ICoreWebView2WebMessageReceivedEventArgs2> args2;
                if (SUCCEEDED(args->QueryInterface(IID_PPV_ARGS(&args2))) && args2) {
                    Microsoft::WRL::ComPtr<ICoreWebView2ObjectCollectionView> objects;
                    if (SUCCEEDED(args2->get_AdditionalObjects(&objects)) && objects) {
                        UINT32 count = 0;
                        if (SUCCEEDED(objects->get_Count(&count)) && count > 0) {
                            std::vector<std::string> dropped;
                            for (UINT32 i = 0; i < count; ++i) {
                                Microsoft::WRL::ComPtr<IUnknown> unk;
                                if (SUCCEEDED(objects->GetValueAtIndex(i, &unk)) && unk) {
                                    Microsoft::WRL::ComPtr<ICoreWebView2File> file;
                                    if (SUCCEEDED(unk.As(&file)) && file) {
                                        LPWSTR fpath = nullptr;
                                        if (SUCCEEDED(file->get_Path(&fpath)) && fpath) {
                                            dropped.push_back(PortablePaths::wideToUtf8(fpath));
                                            CoTaskMemFree(fpath);
                                        }
                                    }
                                }
                            }
                            if (!dropped.empty()) {
                                pushDroppedFilesToUi(dropped);
                                return S_OK;
                            }
                        }
                    }
                }

                LPWSTR raw_wide = nullptr;
                if (SUCCEEDED(args->get_WebMessageAsJson(&raw_wide)) && raw_wide) {
                    const std::string req_utf8 = PortablePaths::wideToUtf8(raw_wide);
                    CoTaskMemFree(raw_wide);
                    const std::string resp_utf8 = dispatcher_.dispatchJson(req_utf8);
                    postJsonToUi(resp_utf8);
                }
                return S_OK;
            }
        ).Get(),
        &msg_token
    );

    resizeWebView2ToClient();
    webview_->Navigate(L"https://app.replaylark.local/index.html");
}

void V2HostWindow::resizeWebView2ToClient() {
    if (!webview_controller_ || !host_hwnd_) return;
    RECT bounds{};
    GetClientRect(host_hwnd_, &bounds);
    webview_controller_->put_Bounds(bounds);
}

void V2HostWindow::postJsonToUi(const std::string& utf8_json) {
    if (!webview_ || shut_down_) return;
    const std::wstring wide = PortablePaths::utf8ToWide(utf8_json);
    webview_->PostWebMessageAsJson(wide.c_str());
}

void V2HostWindow::handleForwardedShortcut(WPARAM vk) {
    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    if (vk == VK_SPACE) {
        playing_.store(!playing_.load());
    } else if (vk == VK_F11) {
        togglePresenterWindow();
    } else if (ctrl && vk == 'K') {
        postJsonToUi(bridge::RpcDispatcher::makePushEventJson("shortcut.triggered", {{"key", "Ctrl+K"}}));
    } else if (ctrl && vk == 'Z') {
        postJsonToUi(bridge::RpcDispatcher::makePushEventJson("shortcut.triggered", {{"key", "Ctrl+Z"}}));
    } else if (!ctrl && vk == 'S') {
        postJsonToUi(bridge::RpcDispatcher::makePushEventJson("shortcut.triggered", {{"key", "S"}}));
    }
}

void V2HostWindow::handleNativeFileDrop(HDROP hdrop) {
    const UINT count = DragQueryFileW(hdrop, 0xFFFFFFFF, nullptr, 0);
    std::vector<std::string> paths_utf8;
    for (UINT i = 0; i < count; ++i) {
        const UINT len = DragQueryFileW(hdrop, i, nullptr, 0);
        if (len > 0) {
            std::wstring buf(len + 1, L'\0');
            if (DragQueryFileW(hdrop, i, buf.data(), len + 1) > 0) {
                buf.resize(len);
                paths_utf8.push_back(PortablePaths::wideToUtf8(buf));
            }
        }
    }
    DragFinish(hdrop);
    if (!paths_utf8.empty()) {
        pushDroppedFilesToUi(paths_utf8);
    }
}

void V2HostWindow::pushDroppedFilesToUi(const std::vector<std::string>& paths_utf8) {
    if (paths_utf8.empty()) return;
    const std::string& primary = paths_utf8.front();
    std::string ext = PortablePaths::wideToUtf8(
        std::filesystem::path(PortablePaths::utf8ToWide(primary)).extension().wstring()
    );
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });

    std::string kind = "unknown";
    if (ext == ".db") {
        kind = "project";
    } else if (ext == ".mp4" || ext == ".mkv" || ext == ".mov" || ext == ".avi" ||
               ext == ".ts" || ext == ".m2ts" || ext == ".mxf" || ext == ".webm") {
        kind = "video";
    }

    postJsonToUi(bridge::RpcDispatcher::makePushEventJson("host.fileDropped", {
        {"paths", paths_utf8},
        {"primaryPath", primary},
        {"kind", kind}
    }));
}

int V2HostWindow::runMessageLoop() {
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

void V2HostWindow::shutdown() noexcept {
    if (shut_down_) return;
    shut_down_ = true;

    if (host_hwnd_) {
        KillTimer(host_hwnd_, kRenderTimerId);
    }

    if (presenter_hwnd_ && IsWindow(presenter_hwnd_)) {
        DestroyWindow(presenter_hwnd_);
        presenter_hwnd_ = nullptr;
    }

    shutdownOpenGlSurface();

    if (webview_controller_) {
        webview_controller_->Close();
    }
    webview_.Reset();
    webview_comp_controller_.Reset();
    webview_controller_.Reset();
    webview_env_.Reset();

    dcomp_root_visual_.Reset();
    dcomp_target_.Reset();
    dcomp_device_.Reset();
    d3d11_device_.Reset();
}

LRESULT CALLBACK V2HostWindow::hostWndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    V2HostWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        self = static_cast<V2HostWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<V2HostWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) {
        return self->handleMessage(hwnd, msg, wparam, lparam);
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

LRESULT CALLBACK V2HostWindow::glChildWndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg == WM_KEYDOWN) {
        HWND parent = GetParent(hwnd);
        if (parent) {
            SendMessageW(parent, WM_KEYDOWN, wparam, lparam);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

LRESULT CALLBACK V2HostWindow::presenterWndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    V2HostWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        self = static_cast<V2HostWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<V2HostWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (msg == WM_KEYDOWN && wparam == VK_ESCAPE) {
        DestroyWindow(hwnd);
        return 0;
    }
    if (msg == WM_DESTROY && self) {
        self->presenter_hwnd_ = nullptr;
        self->postJsonToUi(bridge::RpcDispatcher::makePushEventJson("presenter.stateChanged", self->presenterStateJson()));
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

LRESULT V2HostWindow::handleMessage(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
        case WM_SIZE:
            resizeWebView2ToClient();
            syncGlViewportBounds();
            return 0;

        case WM_DPICHANGED: {
            const auto* suggested = reinterpret_cast<const RECT*>(lparam);
            if (suggested) {
                SetWindowPos(
                    hwnd,
                    nullptr,
                    suggested->left,
                    suggested->top,
                    suggested->right - suggested->left,
                    suggested->bottom - suggested->top,
                    SWP_NOZORDER | SWP_NOACTIVATE
                );
            }
            resizeWebView2ToClient();
            syncGlViewportBounds();
            return 0;
        }

        case kMsgSyncViewport:
            syncGlViewportBounds();
            return 0;

        case kMsgSyncViewportVisibility:
            if (composition_mode_ == CompositionMode::ChildHwndFallback && gl_hwnd_) {
                ShowWindow(gl_hwnd_, (wparam != 0) ? SW_SHOWNA : SW_HIDE);
            }
            return 0;

        case WM_DROPFILES:
            handleNativeFileDrop(reinterpret_cast<HDROP>(wparam));
            return 0;

        case WM_TIMER:
            if (wparam == kRenderTimerId) {
                renderOpenGlFrame();
            }
            return 0;

        case WM_KEYDOWN:
            handleForwardedShortcut(wparam);
            return 0;

        case WM_MOUSEMOVE:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONUP:
        case WM_MOUSEWHEEL:
            if (webview_comp_controller_) {
                POINT pt{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
                if (msg == WM_MOUSEWHEEL) {
                    ScreenToClient(hwnd, &pt);
                }
                UINT mouse_data = (msg == WM_MOUSEWHEEL) ? GET_WHEEL_DELTA_WPARAM(wparam) : 0;
                webview_comp_controller_->SendMouseInput(
                    static_cast<COREWEBVIEW2_MOUSE_EVENT_KIND>(msg),
                    static_cast<COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS>(GET_KEYSTATE_WPARAM(wparam)),
                    mouse_data,
                    pt
                );
            }
            return 0;

        case WM_CLOSE:
            shutdown();
            DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            host_hwnd_ = nullptr;
            PostQuitMessage(0);
            return 0;

        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

} // namespace replaylark::v2
