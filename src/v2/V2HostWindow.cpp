#include "v2/V2HostWindow.hpp"
#include "core/Logger.hpp"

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
constexpr UINT kMsgPostUiQueue = WM_APP + 103;
constexpr UINT kMsgWindowStartDrag = WM_APP + 104;
constexpr int kAppIconResourceId = 101;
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

// Blit shader for FrameCompositor RGBA output texture (FBO row 0 = video top row -> flip Y for screen)
// with optional GLSL 3.30 Core broadcast Safe-Area (90% Action / 80% Title) and Rule-of-Thirds overlays.
const char* kBlitFragmentShader = R"GLSL(
#version 330 core
in vec2 vUv;
out vec4 FragColor;
uniform sampler2D uTex;
uniform vec2 uDrawSize;
uniform int uSafeArea;
uniform int uRuleOfThirds;

void main() {
    vec2 uv = vec2(vUv.x, 1.0 - vUv.y);
    vec4 col = texture(uTex, uv);

    vec2 px = max(vec2(1.0), uDrawSize);
    vec2 lineW = vec2(1.25) / px;

    if (uRuleOfThirds != 0) {
        float gx = min(abs(uv.x - 0.333333), abs(uv.x - 0.666667));
        float gy = min(abs(uv.y - 0.333333), abs(uv.y - 0.666667));
        if (gx < lineW.x || gy < lineW.y) {
            col.rgb = mix(col.rgb, vec3(1.0, 1.0, 1.0), 0.32);
        }
    }

    if (uSafeArea != 0) {
        // 90% Action Safe (5% inset)
        bool inAction = (uv.x >= 0.05 && uv.x <= 0.95 && uv.y >= 0.05 && uv.y <= 0.95);
        bool onActionX = (abs(uv.x - 0.05) < lineW.x || abs(uv.x - 0.95) < lineW.x) && (uv.y >= 0.05 && uv.y <= 0.95);
        bool onActionY = (abs(uv.y - 0.05) < lineW.y || abs(uv.y - 0.95) < lineW.y) && (uv.x >= 0.05 && uv.x <= 0.95);
        if (inAction && (onActionX || onActionY)) {
            col.rgb = mix(col.rgb, vec3(0.38, 0.85, 0.98), 0.55);
        }

        // 80% Title Safe (10% inset)
        bool inTitle = (uv.x >= 0.10 && uv.x <= 0.90 && uv.y >= 0.10 && uv.y <= 0.90);
        bool onTitleX = (abs(uv.x - 0.10) < lineW.x || abs(uv.x - 0.90) < lineW.x) && (uv.y >= 0.10 && uv.y <= 0.90);
        bool onTitleY = (abs(uv.y - 0.10) < lineW.y || abs(uv.y - 0.90) < lineW.y) && (uv.x >= 0.10 && uv.x <= 0.90);
        if (inTitle && (onTitleX || onTitleY)) {
            col.rgb = mix(col.rgb, vec3(0.98, 0.75, 0.14), 0.55);
        }
    }

    FragColor = col;
}
)GLSL";

// Minimal WRL COM implementation of ICoreWebView2EnvironmentOptions to pass V8 heap limit cleanly.
// Note: WebView2LoaderStatic.lib requires a valid non-null TargetCompatibleBrowserVersion
// that is <= the installed Evergreen WebView2 Runtime version (e.g. "100.0.0.0").
class WebView2EnvOptions final
    : public Microsoft::WRL::RuntimeClass<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
          ICoreWebView2EnvironmentOptions> {
public:
    explicit WebView2EnvOptions(
        std::wstring browser_args,
        std::wstring target_version = L"100.0.0.0"
    )
        : browser_args_(std::move(browser_args)),
          target_version_(std::move(target_version)) {}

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
        const size_t bytes = (target_version_.size() + 1) * sizeof(wchar_t);
        *out_value = static_cast<LPWSTR>(CoTaskMemAlloc(bytes));
        if (!*out_value) return E_OUTOFMEMORY;
        std::memcpy(*out_value, target_version_.c_str(), bytes);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE put_TargetCompatibleBrowserVersion(LPCWSTR in_value) override {
        target_version_ = in_value ? in_value : L"100.0.0.0";
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_AllowSingleSignOnUsingOSPrimaryAccount(BOOL* allow) override {
        if (!allow) return E_POINTER;
        *allow = FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE put_AllowSingleSignOnUsingOSPrimaryAccount(BOOL) override { return S_OK; }

private:
    std::wstring browser_args_;
    std::wstring target_version_;
};

std::string formatHresultHex(HRESULT hr) {
    char buf[32] = {};
    std::snprintf(buf, sizeof(buf), "0x%08lX", static_cast<unsigned long>(hr));
    return std::string(buf);
}

std::wstring formatHresultHexWide(HRESULT hr) {
    wchar_t buf[32] = {};
    ::swprintf_s(buf, L"0x%08lX", static_cast<unsigned long>(hr));
    return std::wstring(buf);
}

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
      last_frame_time_(start_time_),
      last_telemetry_time_(start_time_) {
    bridge::V2HostCallbacks cb;
    cb.get_host_hwnd = [this]() { return host_hwnd_; };
    cb.get_viewport_mode = [this]() { return std::string(compositionModeToString(composition_mode_)); };
    cb.get_webview2_version = [this]() { return webview2_version_; };
    cb.get_live_fps = [this]() { return smoothed_fps_; };
    cb.is_force_cpu = [this]() { return config_.force_cpu; };
    cb.toggle_presenter = [this]() { return togglePresenterWindow(); };
    cb.get_presenter_state = [this]() { return presenterStateJson(); };
    cb.post_event_json = [this](const std::string& json) { enqueueJsonToUiThreadSafe(json); };
    cb.load_video = [this](const std::filesystem::path& p) { loadVideoForPlayback(p); };
    cb.unload_video = [this]() { unloadVideoForPlayback(); };
    cb.get_playhead_ms = [this]() { return currentPlayheadMs(); };
    cb.get_duration_ms = [this]() { return currentDurationMs(); };
    cb.seek_to_ms = [this](int64_t ms) { seekPlaybackToMs(ms); };
    cb.invalidate_render = [this]() { markRenderDirty(); };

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

PhysicalStageRect V2HostWindow::computePhysicalStageRect(
    int fb_w,
    int fb_h,
    const ViewportRect& rect
) noexcept {
    PhysicalStageRect out;
    const double safe_dpr = std::clamp(rect.dpr, 0.5, 4.0);
    // Prefer exact framebuffer-to-WebView2 CSS ratio when both are known so DPI / browser zoom
    // mismatches can never introduce a 1.25x/1.5x drift.
    out.scale_x = (rect.client_width > 1.0 && fb_w > 1)
        ? std::clamp(static_cast<double>(fb_w) / rect.client_width, 0.5, 4.0)
        : safe_dpr;
    out.scale_y = (rect.client_height > 1.0 && fb_h > 1)
        ? std::clamp(static_cast<double>(fb_h) / rect.client_height, 0.5, 4.0)
        : safe_dpr;

    out.x = static_cast<int>(std::lround(rect.x * out.scale_x));
    out.y_top = static_cast<int>(std::lround(rect.y * out.scale_y));
    out.width = std::max(1, static_cast<int>(std::lround(rect.width * out.scale_x)));
    out.height = std::max(1, static_cast<int>(std::lround(rect.height * out.scale_y)));
    const int bottom_phys = static_cast<int>(std::lround((rect.y + rect.height) * out.scale_y));
    out.y_gl = std::max(0, fb_h - bottom_phys);
    return out;
}

VideoContentLayout V2HostWindow::computeVideoContentLayout(
    int video_w,
    int video_h,
    double stage_phys_w,
    double stage_phys_h,
    const std::string& zoom_mode
) noexcept {
    VideoContentLayout out;
    const double safe_vw = std::max(1.0, stage_phys_w);
    const double safe_vh = std::max(1.0, stage_phys_h);
    const double safe_vid_w = std::max(1.0, static_cast<double>(video_w));
    const double safe_vid_h = std::max(1.0, static_cast<double>(video_h));
    const double video_aspect = safe_vid_w / safe_vid_h;
    const double view_aspect = safe_vw / safe_vh;

    double draw_w = safe_vw;
    double draw_h = safe_vh;
    if (zoom_mode == "50") {
        draw_w = std::max(1.0, safe_vid_w * 0.5);
        draw_h = std::max(1.0, safe_vid_h * 0.5);
    } else if (zoom_mode == "100") {
        draw_w = safe_vid_w;
        draw_h = safe_vid_h;
    } else if (zoom_mode == "200") {
        draw_w = safe_vid_w * 2.0;
        draw_h = safe_vid_h * 2.0;
    } else {
        if (view_aspect > video_aspect) {
            draw_w = std::max(1.0, safe_vh * video_aspect);
        } else {
            draw_h = std::max(1.0, safe_vw / video_aspect);
        }
    }

    out.phys_w = draw_w;
    out.phys_h = draw_h;
    out.phys_x = (safe_vw - draw_w) * 0.5;
    out.phys_y = (safe_vh - draw_h) * 0.5;
    out.norm_x = out.phys_x / safe_vw;
    out.norm_y = out.phys_y / safe_vh;
    out.norm_w = out.phys_w / safe_vw;
    out.norm_h = out.phys_h / safe_vh;
    return out;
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

    auto computeVideoContentRectJson = [this]() -> nlohmann::json {
        ViewportRect vr;
        std::string zoom_mode = "fit";
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            vr = viewport_rect_;
            zoom_mode = monitor_zoom_mode_;
        }
        int video_w = 1280;
        int video_h = 720;
        {
            std::lock_guard<std::mutex> lock(playback_mutex_);
            if (video_loaded_ && video_decoder_.isOpen()) {
                const auto& mi = video_decoder_.mediaInfo();
                if (mi.width > 0 && mi.height > 0) {
                    video_w = mi.width;
                    video_h = mi.height;
                }
            }
        }
        int fb_w = 0;
        int fb_h = 0;
        if (host_hwnd_) {
            RECT rc{};
            GetClientRect(host_hwnd_, &rc);
            fb_w = std::max<int>(0, rc.right - rc.left);
            fb_h = std::max<int>(0, rc.bottom - rc.top);
        }
        const PhysicalStageRect phys = computePhysicalStageRect(fb_w, fb_h, vr);
        const VideoContentLayout layout = computeVideoContentLayout(
            video_w,
            video_h,
            static_cast<double>(phys.width),
            static_cast<double>(phys.height),
            zoom_mode
        );
        return nlohmann::json{
            {"x", layout.norm_x * vr.width},
            {"y", layout.norm_y * vr.height},
            {"width", layout.norm_w * vr.width},
            {"height", layout.norm_h * vr.height},
            {"normX", layout.norm_x},
            {"normY", layout.norm_y},
            {"normW", layout.norm_w},
            {"normH", layout.norm_h},
            {"videoWidth", video_w},
            {"videoHeight", video_h}
        };
    };

    dispatcher.registerMethod("viewport.setRect", [this, computeVideoContentRectJson](const nlohmann::json& params) {
        if (!params.contains("width") || !params.contains("height")) {
            return bridge::RpcResult::failure("INVALID_PARAMS", "viewport.setRect requires width and height");
        }
        ViewportRect r;
        r.x = params.value("x", 0.0);
        r.y = params.value("y", 0.0);
        r.width = std::max(1.0, params.value("width", 1.0));
        r.height = std::max(1.0, params.value("height", 1.0));
        r.dpr = std::clamp(params.value("dpr", 1.0), 0.5, 4.0);
        r.client_width = std::max(0.0, params.value("clientWidth", 0.0));
        r.client_height = std::max(0.0, params.value("clientHeight", 0.0));
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            viewport_rect_ = r;
        }
        markRenderDirty();
        if (host_hwnd_) {
            PostMessageW(host_hwnd_, kMsgSyncViewport, 0, 0);
        }
        return bridge::RpcResult::success({
            {"applied", true},
            {"x", r.x},
            {"y", r.y},
            {"width", r.width},
            {"height", r.height},
            {"dpr", r.dpr},
            {"videoContentRect", computeVideoContentRectJson()}
        });
    });

    dispatcher.registerMethod("viewport.getContentRect", [computeVideoContentRectJson](const nlohmann::json&) {
        return bridge::RpcResult::success({
            {"videoContentRect", computeVideoContentRectJson()}
        });
    });

    dispatcher.registerMethod("viewport.toggleTestPattern", [this](const nlohmann::json&) {
        bool use_pattern = false;
        int next_mode = 0;
        {
            std::lock_guard<std::mutex> lock(playback_mutex_);
            if (video_loaded_) {
                force_test_pattern_ = !force_test_pattern_;
                use_pattern = force_test_pattern_;
            } else {
                next_mode = (pattern_mode_.load() == 0) ? 1 : 0;
                pattern_mode_.store(next_mode);
                use_pattern = true;
            }
            telemetry_dirty_ = true;
        }
        markRenderDirty();
        return bridge::RpcResult::success({
            {"pattern_mode", !use_pattern ? "video" : (pattern_mode_.load() == 0 ? "animated_pitch" : "demo_bars")},
            {"label", !use_pattern
                ? "Live Video Playback"
                : (pattern_mode_.load() == 0 ? "Animated 60fps Tactical Pitch" : "SMPTE Demo Video Test Pattern")}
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

    // Phase 3A playback.* (and media.* transport aliases)
    auto handle_play = [this](const nlohmann::json&) {
        setPlaying(true);
        return bridge::RpcResult::success(playbackStateJson());
    };
    auto handle_pause = [this](const nlohmann::json&) {
        setPlaying(false);
        return bridge::RpcResult::success(playbackStateJson());
    };
    auto handle_seek = [this](const nlohmann::json& params) {
        int64_t t_ms = 0;
        if (params.contains("timeMs")) {
            t_ms = params.value("timeMs", int64_t{0});
        } else if (params.contains("time_ms")) {
            t_ms = params.value("time_ms", int64_t{0});
        } else {
            return bridge::RpcResult::failure("INVALID_PARAMS", "playback.seek requires 'timeMs'");
        }
        seekPlaybackToMs(t_ms);
        return bridge::RpcResult::success(playbackStateJson());
    };
    auto handle_step = [this](const nlohmann::json& params) {
        const int64_t delta = params.value("delta", int64_t{1});
        stepPlaybackFrames(delta);
        return bridge::RpcResult::success(playbackStateJson());
    };

    dispatcher.registerMethod("playback.getState", [this](const nlohmann::json&) {
        return bridge::RpcResult::success(playbackStateJson());
    });
    dispatcher.registerMethod("playback.play", handle_play);
    dispatcher.registerMethod("media.play", handle_play);
    dispatcher.registerMethod("playback.pause", handle_pause);
    dispatcher.registerMethod("media.pause", handle_pause);
    dispatcher.registerMethod("playback.toggle", [this](const nlohmann::json&) {
        togglePlayback();
        return bridge::RpcResult::success(playbackStateJson());
    });
    dispatcher.registerMethod("playback.seek", handle_seek);
    dispatcher.registerMethod("media.seek", handle_seek);
    dispatcher.registerMethod("playback.stepFrame", handle_step);
    dispatcher.registerMethod("media.stepFrame", handle_step);
    dispatcher.registerMethod("playback.jump", [this](const nlohmann::json& params) {
        const int64_t delta_ms = params.contains("deltaMs")
            ? params.value("deltaMs", int64_t{0})
            : params.value("delta_ms", int64_t{0});
        jumpPlaybackMs(delta_ms);
        return bridge::RpcResult::success(playbackStateJson());
    });
    dispatcher.registerMethod("playback.setRate", [this](const nlohmann::json& params) {
        if (!params.contains("rate") || !params["rate"].is_number()) {
            return bridge::RpcResult::failure("INVALID_PARAMS", "playback.setRate requires numeric 'rate'");
        }
        setPlaybackRate(params["rate"].get<double>());
        return bridge::RpcResult::success(playbackStateJson());
    });
    dispatcher.registerMethod("playback.setLoop", [this](const nlohmann::json& params) {
        const bool enabled = params.value("enabled", false);
        std::optional<int64_t> in_ms;
        std::optional<int64_t> out_ms;
        if (params.contains("inMs") && params["inMs"].is_number()) {
            in_ms = params["inMs"].get<int64_t>();
        }
        if (params.contains("outMs") && params["outMs"].is_number()) {
            out_ms = params["outMs"].get<int64_t>();
        }
        setPlaybackLoop(enabled, in_ms, out_ms);
        return bridge::RpcResult::success(playbackStateJson());
    });
    dispatcher.registerMethod("playback.setVolume", [this](const nlohmann::json& params) {
        std::optional<float> vol;
        std::optional<bool> muted;
        if (params.contains("volume") && params["volume"].is_number()) {
            vol = params["volume"].get<float>();
        }
        if (params.contains("muted") && params["muted"].is_boolean()) {
            muted = params["muted"].get<bool>();
        }
        setPlaybackVolume(vol, muted);
        return bridge::RpcResult::success(playbackStateJson());
    });

    // Phase E1 Pro Playback Engine RPCs
    dispatcher.registerMethod("playback.scrubStart", [this](const nlohmann::json&) {
        scrubStartPlayback();
        return bridge::RpcResult::success(playbackStateJson());
    });
    dispatcher.registerMethod("playback.scrubTo", [this](const nlohmann::json& params) {
        const int64_t t_ms = params.contains("timeMs")
            ? params.value("timeMs", int64_t{0})
            : params.value("time_ms", int64_t{0});
        const bool audio_probe = params.value("audioProbe", true);
        scrubPlaybackToMs(t_ms, audio_probe);
        return bridge::RpcResult::success(playbackStateJson());
    });
    dispatcher.registerMethod("playback.scrubEnd", [this](const nlohmann::json&) {
        scrubEndPlayback();
        return bridge::RpcResult::success(playbackStateJson());
    });
    dispatcher.registerMethod("playback.setShuttle", [this](const nlohmann::json& params) {
        if (!params.contains("rate") || !params["rate"].is_number()) {
            return bridge::RpcResult::failure("INVALID_PARAMS", "playback.setShuttle requires numeric 'rate'");
        }
        setShuttleRate(params["rate"].get<double>());
        return bridge::RpcResult::success(playbackStateJson());
    });
    dispatcher.registerMethod("playback.resetAudioClipLatch", [this](const nlohmann::json&) {
        audio_engine_.resetClipLatch();
        return bridge::RpcResult::success({{"ok", true}});
    });
    dispatcher.registerMethod("viewport.setMonitorView", [this, computeVideoContentRectJson](const nlohmann::json& params) {
        const std::string zoom = params.value("zoomMode", std::string("fit"));
        const bool safe_area = params.value("safeArea", false);
        const bool rule_of_thirds = params.value("ruleOfThirds", false);
        setMonitorView(zoom, safe_area, rule_of_thirds);
        return bridge::RpcResult::success({
            {"zoomMode", zoom},
            {"safeArea", safe_area},
            {"ruleOfThirds", rule_of_thirds},
            {"videoContentRect", computeVideoContentRectJson()}
        });
    });

    // Frameless Studio Titlebar Window Control RPCs
    dispatcher.registerMethod("window.getState", [this](const nlohmann::json&) {
        const bool maximized = (host_hwnd_ != nullptr && IsZoomed(host_hwnd_) != FALSE);
        return bridge::RpcResult::success({
            {"maximized", maximized}
        });
    });

    dispatcher.registerMethod("window.startDrag", [this](const nlohmann::json&) {
        if (host_hwnd_) {
            PostMessageW(host_hwnd_, kMsgWindowStartDrag, 0, 0);
        }
        return bridge::RpcResult::success({{"ok", true}});
    });

    dispatcher.registerMethod("window.minimize", [this](const nlohmann::json&) {
        if (host_hwnd_) {
            ShowWindow(host_hwnd_, SW_MINIMIZE);
        }
        return bridge::RpcResult::success({{"ok", true}});
    });

    dispatcher.registerMethod("window.toggleMaximize", [this](const nlohmann::json&) {
        bool maximized = false;
        if (host_hwnd_) {
            if (IsZoomed(host_hwnd_)) {
                ShowWindow(host_hwnd_, SW_RESTORE);
                maximized = false;
            } else {
                ShowWindow(host_hwnd_, SW_MAXIMIZE);
                maximized = true;
            }
        }
        return bridge::RpcResult::success({
            {"maximized", maximized}
        });
    });

    dispatcher.registerMethod("window.close", [this](const nlohmann::json&) {
        if (host_hwnd_) {
            PostMessageW(host_hwnd_, WM_CLOSE, 0, 0);
        }
        return bridge::RpcResult::success({{"ok", true}});
    });

    dispatcher.registerMethod("window.setTheme", [this](const nlohmann::json& params) {
        const std::string theme = params.value("theme", std::string("dark"));
        applyDwmTheme(theme != "light");
        markRenderDirty();
        return bridge::RpcResult::success({{"ok", true}, {"theme", theme}});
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
    markRenderDirty();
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
        if (presenter_rc_) {
            wglMakeCurrent(nullptr, nullptr);
            wglDeleteContext(presenter_rc_);
            presenter_rc_ = nullptr;
        }
        if (presenter_dc_) {
            ReleaseDC(presenter_hwnd_, presenter_dc_);
            presenter_dc_ = nullptr;
        }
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
        L"Replaylark v1.5.0 - Dual-Screen Clean Feed (ESC to close)",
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

    // Create shared OpenGL context for zero-copy live clean-feed mirroring on secondary display
    if (presenter_hwnd_ && gl_ready_ && gl_rc_) {
        presenter_dc_ = GetDC(presenter_hwnd_);
        if (presenter_dc_) {
            PIXELFORMATDESCRIPTOR pfd{};
            pfd.nSize = sizeof(PIXELFORMATDESCRIPTOR);
            pfd.nVersion = 1;
            pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
            pfd.iPixelType = PFD_TYPE_RGBA;
            pfd.cColorBits = 32;
            pfd.cDepthBits = 24;
            pfd.iLayerType = PFD_MAIN_PLANE;
            const int pf = ChoosePixelFormat(presenter_dc_, &pfd);
            if (pf != 0 && SetPixelFormat(presenter_dc_, pf, &pfd)) {
                presenter_rc_ = wglCreateContext(presenter_dc_);
                if (presenter_rc_) {
                    wglMakeCurrent(nullptr, nullptr);
                    (void)wglShareLists(gl_rc_, presenter_rc_);
                    wglMakeCurrent(gl_dc_, gl_rc_);
                }
            }
        }
    }

    postJsonToUi(bridge::RpcDispatcher::makePushEventJson("presenter.stateChanged", presenterStateJson()));
    return presenter_hwnd_ != nullptr;
}

std::filesystem::path V2HostWindow::resolveUiDistDir() const {
    std::error_code ec;

    // Priority 1: <exe_dir>/web_ui (e.g. runtime/web_ui in portable layout)
    const auto exe_dir = paths_.executablePath().parent_path();
    if (!exe_dir.empty()) {
        const auto exe_web_ui = exe_dir / L"web_ui";
        if (std::filesystem::exists(exe_web_ui / L"index.html", ec)) {
            return exe_web_ui;
        }
    }

    // Priority 2: <app_root>/runtime/web_ui
    const auto runtime_web_ui = paths_.runtimeDir() / L"web_ui";
    if (std::filesystem::exists(runtime_web_ui / L"index.html", ec)) {
        return runtime_web_ui;
    }

    // Priority 3: <app_root>/ui-web/dist (dev tree fallback)
    const auto dev_dist = paths_.masterRoot() / L"ui-web" / L"dist";
    if (std::filesystem::exists(dev_dist / L"index.html", ec)) {
        return dev_dist;
    }

    return runtime_web_ui;
}

void V2HostWindow::showFatalStartupDialog(
    const std::wstring& title,
    const std::wstring& detail,
    HRESULT hr
) const {
    if (auto lg = Logger::get()) {
        lg->flush();
    }
    std::wstring body = detail;
    if (FAILED(hr)) {
        body += L"\n\nHRESULT: " + formatHresultHexWide(hr);
    }
    const auto log_path = paths_.logsDir() / L"replaylark.log";
    body += L"\n\nLog folder: " + paths_.logsDir().wstring();
    body += L"\nLog file: " + log_path.wstring();
    ::MessageBoxW(host_hwnd_, body.c_str(), title.c_str(), MB_OK | MB_ICONERROR);
}

bool V2HostWindow::create(HINSTANCE instance) {
    instance_ = instance;

    Logger::info(
        "[Startup] V2HostWindow::create begin (webview2_version='{}' mode='{}' force_cpu={} force_child_hwnd={})",
        webview2_version_.empty() ? "MISSING" : webview2_version_,
        compositionModeToString(composition_mode_),
        config_.force_cpu ? "true" : "false",
        config_.force_child_hwnd ? "true" : "false"
    );

    if (webview2_version_.empty()) {
        Logger::error("[Startup] Microsoft Edge WebView2 Evergreen Runtime not detected.");
        showFatalStartupDialog(
            L"Replaylark v1.5.0 - WebView2 Runtime Required",
            L"Replaylark v1.5.0 requires the Microsoft Edge WebView2 Evergreen Runtime.\n\n"
            L"Please download and install the Evergreen Standalone Installer from Microsoft:\n"
            L"https://developer.microsoft.com/microsoft-edge/webview2/\n\n"
            L"On air-gapped Windows 10 LTSC systems, run the x64 Evergreen Standalone Installer once and relaunch Replaylark.exe."
        );
        return false;
    }

    const auto ui_dist = resolveUiDistDir();
    std::error_code ui_ec;
    if (!std::filesystem::exists(ui_dist / L"index.html", ui_ec)) {
        Logger::error(
            "[Startup] Missing UI bundle index.html at '{}'",
            PortablePaths::wideToUtf8((ui_dist / L"index.html").wstring())
        );
        showFatalStartupDialog(
            L"Replaylark v1.5.0 - UI Bundle Missing",
            L"Replaylark could not locate its web UI bundle (runtime\\web_ui\\index.html).\n\n"
            L"Expected path:\n" + (ui_dist / L"index.html").wstring() + L"\n\n"
            L"Please re-extract the portable ZIP archive or rebuild with packaging\\build_release.ps1."
        );
        return false;
    }
    Logger::info(
        "[Startup] Stage 4: CreateWindow (web_ui='{}')",
        PortablePaths::wideToUtf8(ui_dist.wstring())
    );

    HICON icon_big = static_cast<HICON>(LoadImageW(
        instance_,
        MAKEINTRESOURCEW(kAppIconResourceId),
        IMAGE_ICON,
        GetSystemMetrics(SM_CXICON),
        GetSystemMetrics(SM_CYICON),
        LR_DEFAULTCOLOR
    ));
    HICON icon_small = static_cast<HICON>(LoadImageW(
        instance_,
        MAKEINTRESOURCEW(kAppIconResourceId),
        IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON),
        GetSystemMetrics(SM_CYSMICON),
        LR_DEFAULTCOLOR
    ));

    WNDCLASSEXW host_wc{};
    host_wc.cbSize = sizeof(WNDCLASSEXW);
    host_wc.style = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
    host_wc.lpfnWndProc = &V2HostWindow::hostWndProc;
    host_wc.hInstance = instance_;
    host_wc.hIcon = icon_big;
    host_wc.hIconSm = icon_small;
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
        const HRESULT hr = HRESULT_FROM_WIN32(::GetLastError());
        Logger::error("[Startup] CreateWindowExW failed (hr={})", formatHresultHex(hr));
        showFatalStartupDialog(
            L"Replaylark v1.5.0 - Window Creation Failed",
            L"Failed to create the main Win32 application window.",
            hr
        );
        return false;
    }

    if (icon_big) {
        SendMessageW(host_hwnd_, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon_big));
    }
    if (icon_small) {
        SendMessageW(host_hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon_small));
    }

    // Extend DWM shadow/rounded frame cleanly into client area for frameless StudioHeader titlebar
    const MARGINS dwm_margins{0, 0, 0, 1};
    DwmExtendFrameIntoClientArea(host_hwnd_, &dwm_margins);
    applyDwmTheme(true);
    SetWindowPos(
        host_hwnd_,
        nullptr,
        0,
        0,
        0,
        0,
        SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE
    );

    // Enable native Win32 drag-and-drop fallback
    DragAcceptFiles(host_hwnd_, TRUE);

    if (composition_mode_ == CompositionMode::DirectComposition) {
        if (!initDirectComposition()) {
            Logger::warn("[Startup] DirectComposition unavailable; falling back to child_hwnd_fallback.");
            composition_mode_ = CompositionMode::ChildHwndFallback;
        }
    }

    Logger::info("[Startup] Stage 5: InitGL (mode='{}')", compositionModeToString(composition_mode_));
    if (!initOpenGlSurface()) {
        Logger::error("[Startup] OpenGL 3.3 surface initialization failed.");
        showFatalStartupDialog(
            L"Replaylark v1.5.0 - OpenGL 3.3 Initialization Failed",
            L"Failed to initialize the OpenGL 3.3 Core rendering surface.\n"
            L"Please update your graphics driver or launch with --force-cpu."
        );
        return false;
    }

    Logger::info("[Startup] Stage 6: CreateWebView2Env");
    if (!initWebView2()) {
        Logger::error("[Startup] WebView2 environment creation failed.");
        return false;
    }

    ShowWindow(host_hwnd_, SW_SHOW);
    UpdateWindow(host_hwnd_);
    SetTimer(host_hwnd_, kRenderTimerId, kRenderIntervalMs, nullptr);
    Logger::info("[Startup] Host window visible; entering Win32 message loop.");
    return true;
}

bool V2HostWindow::fallbackToChildHwndSurface() {
    if (composition_mode_ == CompositionMode::ChildHwndFallback && gl_hwnd_ != nullptr) {
        return true;
    }
    Logger::warn("[Startup] Switching composition mode to child_hwnd_fallback.");
    dcomp_root_visual_.Reset();
    dcomp_target_.Reset();
    dcomp_device_.Reset();
    d3d11_device_.Reset();
    shutdownOpenGlSurface();
    composition_mode_ = CompositionMode::ChildHwndFallback;
    if (!initOpenGlSurface()) {
        Logger::error("[Startup] Fallback child_hwnd OpenGL surface init failed.");
        return false;
    }
    syncGlViewportBounds();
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
        Logger::warn("[Startup] D3D11CreateDevice failed (hr={})", formatHresultHex(hr));
        return false;
    }

    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_device;
    hr = d3d11_device_.As(&dxgi_device);
    if (FAILED(hr) || !dxgi_device) {
        Logger::warn("[Startup] QueryInterface(IDXGIDevice) failed (hr={})", formatHresultHex(hr));
        return false;
    }

    hr = DCompositionCreateDevice(dxgi_device.Get(), IID_PPV_ARGS(&dcomp_device_));
    if (FAILED(hr) || !dcomp_device_) {
        Logger::warn("[Startup] DCompositionCreateDevice failed (hr={})", formatHresultHex(hr));
        return false;
    }

    hr = dcomp_device_->CreateTargetForHwnd(host_hwnd_, TRUE, &dcomp_target_);
    if (FAILED(hr) || !dcomp_target_) {
        Logger::warn("[Startup] CreateTargetForHwnd failed (hr={})", formatHresultHex(hr));
        return false;
    }

    hr = dcomp_device_->CreateVisual(&dcomp_root_visual_);
    if (FAILED(hr) || !dcomp_root_visual_) {
        Logger::warn("[Startup] CreateVisual failed (hr={})", formatHresultHex(hr));
        return false;
    }

    hr = dcomp_target_->SetRoot(dcomp_root_visual_.Get());
    if (FAILED(hr)) {
        Logger::warn("[Startup] IDCompositionTarget::SetRoot failed (hr={})", formatHresultHex(hr));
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
    u_poc_time_ = glGetUniformLocation(gl_program_, "uTime");
    u_poc_resolution_ = glGetUniformLocation(gl_program_, "uResolution");
    u_poc_pattern_mode_ = glGetUniformLocation(gl_program_, "uPatternMode");

    // Compile fullscreen blit shader for FrameCompositor RGBA output
    {
        const GLuint bvs = compileShader(GL_VERTEX_SHADER, kPoCVertexShader);
        const GLuint bfs = compileShader(GL_FRAGMENT_SHADER, kBlitFragmentShader);
        if (bvs != 0 && bfs != 0) {
            gl_blit_program_ = glCreateProgram();
            glAttachShader(gl_blit_program_, bvs);
            glAttachShader(gl_blit_program_, bfs);
            glLinkProgram(gl_blit_program_);
            GLint blit_linked = 0;
            glGetProgramiv(gl_blit_program_, GL_LINK_STATUS, &blit_linked);
            if (!blit_linked) {
                glDeleteProgram(gl_blit_program_);
                gl_blit_program_ = 0;
            } else {
                u_blit_tex_ = glGetUniformLocation(gl_blit_program_, "uTex");
                u_blit_draw_size_ = glGetUniformLocation(gl_blit_program_, "uDrawSize");
                u_blit_safe_area_ = glGetUniformLocation(gl_blit_program_, "uSafeArea");
                u_blit_rule_of_thirds_ = glGetUniformLocation(gl_blit_program_, "uRuleOfThirds");
            }
        }
        if (bvs) glDeleteShader(bvs);
        if (bfs) glDeleteShader(bfs);
    }

    shaders_.initialize(paths_.assetsDir() / L"shaders");
    compositor_ready_ = compositor_.initialize(shaders_).ok();

    gl_ready_ = true;
    return true;
}

void V2HostWindow::shutdownOpenGlSurface() noexcept {
    if (gl_dc_ && gl_rc_) {
        wglMakeCurrent(gl_dc_, gl_rc_);
        compositor_.shutdown();
        compositor_ready_ = false;
        shaders_.clear();
        if (gl_vao_ != 0) {
            glDeleteVertexArrays(1, &gl_vao_);
            gl_vao_ = 0;
        }
        if (gl_blit_program_ != 0) {
            glDeleteProgram(gl_blit_program_);
            gl_blit_program_ = 0;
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

    RECT host_rc{};
    GetClientRect(host_hwnd_, &host_rc);
    const int fb_w = std::max<int>(1, host_rc.right - host_rc.left);
    const int fb_h = std::max<int>(1, host_rc.bottom - host_rc.top);
    const PhysicalStageRect phys = computePhysicalStageRect(fb_w, fb_h, rect);

    if (composition_mode_ == CompositionMode::ChildHwndFallback && gl_hwnd_) {
        const bool vis = viewport_visible_.load();
        ShowWindow(gl_hwnd_, vis ? SW_SHOWNA : SW_HIDE);
        if (vis) {
            SetWindowPos(
                gl_hwnd_,
                HWND_TOP,
                phys.x,
                phys.y_top,
                phys.width,
                phys.height,
                SWP_NOACTIVATE | SWP_SHOWWINDOW
            );
        }
    }
}

void V2HostWindow::loadVideoForPlayback(const std::filesystem::path& media_path) {
    unloadVideoForPlayback();
    if (media_path.empty()) return;

    std::error_code ec;
    if (!std::filesystem::exists(media_path, ec)) {
        return;
    }

    const auto probe_res = media::MediaProbe::probe(media_path);
    std::filesystem::path decode_path = media_path;

    std::string decode_mode = "auto";
    size_t ring_frames = 20;
    bool auto_proxy = true;
    std::string proxy_policy = "gt_1080p_or_hevc";
    std::string encode_pref = "auto";
    double max_cache_gb = 10.0;
    if (session_bridge_) {
        const auto& s = session_bridge_->settings();
        decode_mode = config_.force_cpu ? "sw" : s.decode_backend;
        ring_frames = static_cast<size_t>(std::clamp(s.ring_buffer_frames, 16, 24));
        auto_proxy = s.auto_proxy_enabled;
        proxy_policy = s.auto_proxy_policy;
        encode_pref = s.encode_backend;
        max_cache_gb = s.max_cache_gb;
    }

    if (probe_res.ok() && auto_proxy &&
        media::ProxyGenerator::shouldAutoProxy(probe_res.value(), hw_caps_, proxy_policy)) {
        const auto expected_proxy = media::ProxyGenerator::resolveProxyPath(paths_.cacheDir(), media_path);
        if (std::filesystem::exists(expected_proxy, ec)) {
            decode_path = expected_proxy;
        } else {
            (void)proxy_generator_.startProxyBuild(
                media_path,
                paths_.cacheDir(),
                hw_caps_,
                encode_pref,
                max_cache_gb
            );
        }
    }

    const auto open_res = video_decoder_.open(decode_path, hw_caps_, decode_mode, ring_frames);
    if (!open_res.ok()) {
        return;
    }

    if (!audio_initialized_) {
        audio_initialized_ = audio_engine_.initialize().ok();
    }
    (void)audio_engine_.openMedia(media_path);

    const auto first_frame_res = video_decoder_.seekToFrame(0);

    {
        std::lock_guard<std::mutex> lock(playback_mutex_);
        video_loaded_ = true;
        force_test_pattern_ = false;
        loaded_media_path_ = media_path;
        duration_ms_ = video_decoder_.mediaInfo().duration_ms;
        const double fps = video_decoder_.mediaInfo().fps();
        media_fps_ = (fps > 1.0 && fps <= 240.0) ? fps : 30.0;
        playhead_ms_ = 0;
        playhead_precise_ms_ = 0.0;
        current_frame_index_ = 0;
        last_decoded_source_ms_ = -1;
        in_stop_frame_ = false;
        stop_frame_remaining_ms_ = 0;
        stop_frame_duration_ms_ = 0;
        audio_paused_for_hold_ = false;
        loop_enabled_ = false;
        loop_in_ms_ = 0;
        loop_out_ms_ = duration_ms_;
        if (first_frame_res.ok()) {
            current_frame_ = first_frame_res.value();
            current_frame_index_ = current_frame_->frame_index;
            playhead_ms_ = current_frame_->time_ms;
            playhead_precise_ms_ = static_cast<double>(playhead_ms_);
            last_decoded_source_ms_ = current_frame_->time_ms;
        } else {
            current_frame_.reset();
        }
        audio_engine_.pause();
        audio_engine_.seekToTimeMs(playhead_ms_);
        audio_engine_.setRate(playback_rate_);
        audio_engine_.setVolume(volume_);
        audio_engine_.setMuted(muted_);
        playback_clock_.pause();
        playback_clock_.seek(playhead_ms_);
        playback_clock_.setRate(playback_rate_);
        playback_clock_.setInStopFrame(false);
        shuttle_rate_ = 0.0;
        playing_.store(false);
        telemetry_dirty_ = true;
    }

    video_decoder_.requestPrefetchFrom(1);
    markRenderDirty();
    emitPlayheadTelemetry();
}

void V2HostWindow::unloadVideoForPlayback() {
    proxy_generator_.cancel();
    pending_scrub_ms_.store(-1, std::memory_order_release);
    audio_engine_.pause();
    audio_engine_.closeMedia();
    video_decoder_.close();
    {
        std::lock_guard<std::mutex> lock(playback_mutex_);
        video_loaded_ = false;
        force_test_pattern_ = false;
        loaded_media_path_.clear();
        current_frame_.reset();
        playhead_ms_ = 0;
        playhead_precise_ms_ = 0.0;
        duration_ms_ = 0;
        current_frame_index_ = 0;
        last_decoded_source_ms_ = -1;
        in_stop_frame_ = false;
        stop_frame_remaining_ms_ = 0;
        stop_frame_duration_ms_ = 0;
        audio_paused_for_hold_ = false;
        loop_enabled_ = false;
        loop_in_ms_ = 0;
        loop_out_ms_ = 0;
        playing_.store(false);
        telemetry_dirty_ = true;
    }
    markRenderDirty();
}

void V2HostWindow::setPlaying(bool play) {
    {
        std::lock_guard<std::mutex> lock(playback_mutex_);
        const int64_t eff_dur = std::max(
            duration_ms_,
            session_bridge_ ? static_cast<int64_t>(session_bridge_->sequenceDurationMs()) : int64_t{0}
        );
        if (video_loaded_ && play && eff_dur > 0 && playhead_ms_ >= eff_dur - 20) {
            playhead_ms_ = (loop_enabled_ && loop_out_ms_ > loop_in_ms_) ? loop_in_ms_ : 0;
            playhead_precise_ms_ = static_cast<double>(playhead_ms_);
        }
        playing_.store(play);
        if (video_loaded_) {
            const auto remap = session_bridge_
                ? session_bridge_->mapTimelineToSource(playhead_ms_)
                : timeline::RemapSample{playhead_ms_, false, {}, 0, 0, 1.0f, true};
            in_stop_frame_ = remap.is_frozen;
            stop_frame_duration_ms_ = remap.is_frozen ? remap.freeze_duration_ms : 0;
            stop_frame_remaining_ms_ = remap.is_frozen
                ? std::max<int64_t>(0, remap.freeze_duration_ms - remap.freeze_elapsed_ms)
                : 0;
            if (play) {
                if (playback_rate_ <= 0.0) {
                    playback_rate_ = 1.0;
                }
                playback_clock_.seek(playhead_ms_);
                playback_clock_.setRate(playback_rate_);
                playback_clock_.setInStopFrame(remap.is_frozen);
                playback_clock_.play();
                shuttle_rate_ = playback_rate_;
                if (remap.is_frozen) {
                    audio_engine_.pause();
                    audio_paused_for_hold_ = true;
                } else {
                    audio_engine_.setRate(playback_rate_);
                    audio_engine_.seekToTimeMs(remap.source_ms);
                    audio_engine_.play();
                    audio_paused_for_hold_ = false;
                }
            } else {
                playback_clock_.pause();
                shuttle_rate_ = 0.0;
                audio_engine_.pause();
                audio_paused_for_hold_ = false;
            }
        }
        telemetry_dirty_ = true;
    }
    emitPlayheadTelemetry();
}

void V2HostWindow::togglePlayback() {
    setPlaying(!playing_.load());
}

void V2HostWindow::seekPlaybackToMs(int64_t time_ms) {
    {
        std::lock_guard<std::mutex> lock(playback_mutex_);
        const int64_t eff_dur = std::max(
            duration_ms_,
            session_bridge_ ? static_cast<int64_t>(session_bridge_->sequenceDurationMs()) : int64_t{0}
        );
        const int64_t clamped = (eff_dur > 0)
            ? std::clamp<int64_t>(time_ms, 0, eff_dur)
            : std::max<int64_t>(0, time_ms);
        playhead_ms_ = clamped;
        playhead_precise_ms_ = static_cast<double>(clamped);

        const auto remap = session_bridge_
            ? session_bridge_->mapTimelineToSource(clamped)
            : timeline::RemapSample{clamped, false, {}, 0, 0, 1.0f, true};
        in_stop_frame_ = remap.is_frozen;
        stop_frame_duration_ms_ = remap.is_frozen ? remap.freeze_duration_ms : 0;
        stop_frame_remaining_ms_ = remap.is_frozen
            ? std::max<int64_t>(0, remap.freeze_duration_ms - remap.freeze_elapsed_ms)
            : 0;

        if (video_loaded_ && video_decoder_.isOpen()) {
            const int64_t src_ms = std::clamp<int64_t>(
                remap.source_ms,
                0,
                duration_ms_ > 0 ? duration_ms_ : remap.source_ms
            );
            playback_clock_.seek(clamped);
            playback_clock_.setInStopFrame(remap.is_frozen);
            if (remap.is_frozen && playing_.load()) {
                audio_engine_.pause();
                audio_paused_for_hold_ = true;
            } else {
                audio_engine_.seekToTimeMs(src_ms);
                if (playing_.load() && audio_paused_for_hold_) {
                    audio_engine_.play();
                    audio_paused_for_hold_ = false;
                }
            }
            if (active_decode_task_) {
                (void)active_decode_task_->tryDrop();
            }
            active_decode_task_ = std::make_shared<media::DecodeTaskState>();
            video_decoder_.requestAsyncSeekToTimeMs(src_ms, active_decode_task_);
            if (auto cached = video_decoder_.getFrameForScrub(src_ms)) {
                current_frame_ = std::move(cached);
                current_frame_index_ = current_frame_->frame_index;
                last_decoded_source_ms_ = src_ms;
            }
        }
        telemetry_dirty_ = true;
    }
    markRenderDirty();
    emitPlayheadTelemetry();
}

void V2HostWindow::scrubStartPlayback() {
    pending_scrub_ms_.store(-1, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(playback_mutex_);
        was_playing_before_scrub_ = playing_.load();
        scrubbing_ = true;
        playing_.store(false);
        shuttle_rate_ = 0.0;
        playback_clock_.pause();
        playback_clock_.beginScrub(playhead_ms_);
        audio_engine_.pause();
        audio_engine_.setScrubbing(true);
        telemetry_dirty_ = true;
    }
    markRenderDirty();
    emitPlayheadTelemetry();
}

void V2HostWindow::scrubPlaybackToMs(int64_t time_ms, bool audio_probe) {
    // Coalesce rapid scrub requests into a single atomic slot so dragging rapidly
    // NEVER builds a multi-second seek backlog; renderOpenGlFrame() drains it at 60 Hz.
    int64_t clamped = std::max<int64_t>(0, time_ms);
    {
        std::lock_guard<std::mutex> lock(playback_mutex_);
        const int64_t eff_dur = std::max(
            duration_ms_,
            session_bridge_ ? static_cast<int64_t>(session_bridge_->sequenceDurationMs()) : int64_t{0}
        );
        clamped = (eff_dur > 0)
            ? std::clamp<int64_t>(time_ms, 0, eff_dur)
            : std::max<int64_t>(0, time_ms);
        playhead_ms_ = clamped;
        playhead_precise_ms_ = static_cast<double>(clamped);
        playback_clock_.updateScrubTarget(clamped);

        const auto remap = session_bridge_
            ? session_bridge_->mapTimelineToSource(clamped)
            : timeline::RemapSample{clamped, false, {}, 0, 0, 1.0f, true};
        in_stop_frame_ = remap.is_frozen;
        stop_frame_duration_ms_ = remap.is_frozen ? remap.freeze_duration_ms : 0;
        stop_frame_remaining_ms_ = remap.is_frozen
            ? std::max<int64_t>(0, remap.freeze_duration_ms - remap.freeze_elapsed_ms)
            : 0;

        if (video_loaded_ && video_decoder_.isOpen()) {
            const int64_t src_ms = std::clamp<int64_t>(
                remap.source_ms,
                0,
                duration_ms_ > 0 ? duration_ms_ : remap.source_ms
            );
            pending_scrub_audio_probe_.store(audio_probe && !remap.is_frozen, std::memory_order_release);
            pending_scrub_ms_.store(src_ms, std::memory_order_release);
            if (auto scrub_frame = video_decoder_.getFrameForScrub(src_ms)) {
                current_frame_ = std::move(scrub_frame);
                current_frame_index_ = current_frame_->frame_index;
            }
        }
        telemetry_dirty_ = true;
    }
    markRenderDirty();
    emitPlayheadTelemetry();
}

void V2HostWindow::scrubEndPlayback() {
    const int64_t final_scrub_ms = pending_scrub_ms_.exchange(-1, std::memory_order_acq_rel);
    {
        std::lock_guard<std::mutex> lock(playback_mutex_);
        if (final_scrub_ms >= 0 && video_loaded_ && video_decoder_.isOpen()) {
            if (active_decode_task_) {
                (void)active_decode_task_->tryDrop();
            }
            active_decode_task_ = std::make_shared<media::DecodeTaskState>();
            video_decoder_.requestAsyncSeekToTimeMs(final_scrub_ms, active_decode_task_);
            last_decoded_source_ms_ = final_scrub_ms;
        }
        scrubbing_ = false;
        playback_clock_.endScrub();
        audio_engine_.setScrubbing(false);
        if (was_playing_before_scrub_) {
            playing_.store(true);
            playback_clock_.play();
            if (!in_stop_frame_) {
                audio_engine_.seekToTimeMs(playhead_ms_);
                audio_engine_.play();
            }
        }
        telemetry_dirty_ = true;
    }
    markRenderDirty();
    emitPlayheadTelemetry();
}

void V2HostWindow::setShuttleRate(double rate) {
    const double clamped = std::clamp(rate, media::PlaybackClock::kMinShuttleRate, media::PlaybackClock::kMaxShuttleRate);
    {
        std::lock_guard<std::mutex> lock(playback_mutex_);
        shuttle_rate_ = clamped;
        if (std::abs(clamped) < 0.01) {
            playing_.store(false);
            playback_clock_.pause();
            audio_engine_.pause();
            audio_paused_for_hold_ = false;
        } else {
            playback_rate_ = clamped;
            playback_clock_.seek(playhead_ms_);
            playback_clock_.setRate(clamped);
            playback_clock_.play();
            playing_.store(true);
            if (clamped > 0.0 && clamped <= 2.0 && !in_stop_frame_) {
                audio_engine_.setRate(clamped);
                audio_engine_.seekToTimeMs(playhead_ms_);
                audio_engine_.play();
                audio_paused_for_hold_ = false;
            } else {
                audio_engine_.pause();
            }
        }
        telemetry_dirty_ = true;
    }
    emitPlayheadTelemetry();
}

void V2HostWindow::setMonitorView(const std::string& zoom_mode, bool safe_area, bool rule_of_thirds) {
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (zoom_mode == "fit" || zoom_mode == "50" || zoom_mode == "100" || zoom_mode == "200") {
            monitor_zoom_mode_ = zoom_mode;
        } else {
            monitor_zoom_mode_ = "fit";
        }
        monitor_safe_area_ = safe_area;
        monitor_rule_of_thirds_ = rule_of_thirds;
    }
    markRenderDirty();
}

void V2HostWindow::stepPlaybackFrames(int64_t delta) {
    {
        std::lock_guard<std::mutex> lock(playback_mutex_);
        playing_.store(false);
        if (video_loaded_ && video_decoder_.isOpen()) {
            audio_engine_.pause();
            const auto res = video_decoder_.stepFrame(delta);
            if (res.ok() && res.value()) {
                current_frame_ = res.value();
                current_frame_index_ = current_frame_->frame_index;
                playhead_ms_ = current_frame_->time_ms;
                audio_engine_.seekToTimeMs(playhead_ms_);
                video_decoder_.requestPrefetchFrom(current_frame_index_ + 1);
            }
        } else {
            const int64_t step_ms = static_cast<int64_t>(std::llround(1000.0 / std::max(1.0, media_fps_)));
            playhead_ms_ = std::max<int64_t>(0, playhead_ms_ + delta * step_ms);
            current_frame_index_ = std::max<int64_t>(0, current_frame_index_ + delta);
        }
        playhead_precise_ms_ = static_cast<double>(playhead_ms_);
        telemetry_dirty_ = true;
    }
    markRenderDirty();
    emitPlayheadTelemetry();
}

void V2HostWindow::jumpPlaybackMs(int64_t delta_ms) {
    const int64_t target = currentPlayheadMs() + delta_ms;
    seekPlaybackToMs(target);
}

void V2HostWindow::setPlaybackRate(double rate) {
    const double clamped = std::clamp(rate, 0.25, 4.0);
    {
        std::lock_guard<std::mutex> lock(playback_mutex_);
        playback_rate_ = clamped;
        playback_clock_.setRate(clamped);
        audio_engine_.setRate(clamped);
        telemetry_dirty_ = true;
    }
    emitPlayheadTelemetry();
}

void V2HostWindow::setPlaybackLoop(bool enabled, std::optional<int64_t> in_ms, std::optional<int64_t> out_ms) {
    {
        std::lock_guard<std::mutex> lock(playback_mutex_);
        loop_enabled_ = enabled;
        if (in_ms.has_value()) {
            loop_in_ms_ = std::max<int64_t>(0, *in_ms);
        }
        if (out_ms.has_value()) {
            loop_out_ms_ = std::max<int64_t>(loop_in_ms_, *out_ms);
        }
        telemetry_dirty_ = true;
    }
    emitPlayheadTelemetry();
}

void V2HostWindow::setPlaybackVolume(std::optional<float> volume, std::optional<bool> muted) {
    {
        std::lock_guard<std::mutex> lock(playback_mutex_);
        if (volume.has_value()) {
            volume_ = std::clamp(*volume, 0.0f, 1.0f);
            audio_engine_.setVolume(volume_);
        }
        if (muted.has_value()) {
            muted_ = *muted;
            audio_engine_.setMuted(muted_);
        }
        telemetry_dirty_ = true;
    }
    emitPlayheadTelemetry();
}

int64_t V2HostWindow::currentPlayheadMs() const {
    std::lock_guard<std::mutex> lock(playback_mutex_);
    return playhead_ms_;
}

int64_t V2HostWindow::currentDurationMs() const {
    std::lock_guard<std::mutex> lock(playback_mutex_);
    return duration_ms_;
}

nlohmann::json V2HostWindow::playbackStateJson() const {
    const int64_t seq_dur = session_bridge_
        ? static_cast<int64_t>(session_bridge_->sequenceDurationMs())
        : int64_t{0};
    std::lock_guard<std::mutex> lock(playback_mutex_);
    const int64_t eff_dur = std::max(duration_ms_, seq_dur);
    return {
        {"timeMs", playhead_ms_},
        {"durationMs", eff_dur},
        {"playing", playing_.load()},
        {"fps", smoothed_fps_},
        {"mediaFps", media_fps_},
        {"rate", playback_rate_},
        {"frameIndex", current_frame_index_},
        {"volume", volume_},
        {"muted", muted_},
        {"loopEnabled", loop_enabled_},
        {"loopInMs", loop_in_ms_},
        {"loopOutMs", loop_out_ms_},
        {"videoLoaded", video_loaded_},
        {"inStopFrame", in_stop_frame_},
        {"stopFrameRemainingMs", stop_frame_remaining_ms_},
        {"stopFrameDurationMs", stop_frame_duration_ms_},
        {"decoderBackend", video_loaded_ ? video_decoder_.activeDecoderLabel() : "none"}
    };
}

void V2HostWindow::renderBlitTexture(
    unsigned int tex_id,
    int video_w,
    int video_h,
    int vx,
    int vy,
    int vw,
    int vh,
    bool draw_monitor_overlays
) {
    if (tex_id == 0 || gl_blit_program_ == 0 || video_w <= 0 || video_h <= 0 || vw <= 0 || vh <= 0) {
        return;
    }

    std::string zoom_mode = "fit";
    bool safe_area = false;
    bool rule_of_thirds = false;
    if (draw_monitor_overlays) {
        std::lock_guard<std::mutex> lock(state_mutex_);
        zoom_mode = monitor_zoom_mode_;
        safe_area = monitor_safe_area_;
        rule_of_thirds = monitor_rule_of_thirds_;
    }

    // Aspect-fit letterbox or explicit monitor zoom ("50" | "100" | "200") via single source of truth
    const VideoContentLayout layout = computeVideoContentLayout(
        video_w,
        video_h,
        static_cast<double>(vw),
        static_cast<double>(vh),
        zoom_mode
    );
    const int draw_w = std::max(1, static_cast<int>(std::lround(layout.phys_w)));
    const int draw_h = std::max(1, static_cast<int>(std::lround(layout.phys_h)));
    const int draw_x = vx + static_cast<int>(std::lround(layout.phys_x));
    const int draw_y = vy + static_cast<int>(std::lround(layout.phys_y));

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glEnable(GL_SCISSOR_TEST);
    glScissor(vx, vy, vw, vh);
    glViewport(draw_x, draw_y, draw_w, draw_h);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);

    glUseProgram(gl_blit_program_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex_id);
    if (u_blit_tex_ >= 0) glUniform1i(u_blit_tex_, 0);
    if (u_blit_draw_size_ >= 0) glUniform2f(u_blit_draw_size_, static_cast<float>(draw_w), static_cast<float>(draw_h));
    if (u_blit_safe_area_ >= 0) glUniform1i(u_blit_safe_area_, safe_area ? 1 : 0);
    if (u_blit_rule_of_thirds_ >= 0) glUniform1i(u_blit_rule_of_thirds_, rule_of_thirds ? 1 : 0);

    glBindVertexArray(gl_vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glUseProgram(0);
    glDisable(GL_SCISSOR_TEST);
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

    // Advance real video playback clock through PlaybackClock + TimeRemapper (honoring Stop-Frame holds & J-K-L shuttle)
    std::shared_ptr<const media::DecodedVideoFrame> frame_to_draw;
    int64_t active_timeline_ms = 0;
    bool use_video = false;
    bool should_push_telemetry = false;
    bool should_push_audio_levels = false;
    {
        std::lock_guard<std::mutex> lock(playback_mutex_);
        if (video_loaded_ && !force_test_pattern_) {
            use_video = true;
            const int64_t eff_dur = std::max(
                duration_ms_,
                session_bridge_ ? static_cast<int64_t>(session_bridge_->sequenceDurationMs()) : int64_t{0}
            );

            // Feed monotonic hardware sample counter to Audio-Master PlaybackClock.
            playback_clock_.syncFromAudioHardware(
                audio_engine_.hardwareFramesPlayed(),
                audio_engine_.outputSampleRate(),
                audio_engine_.outputBufferLatencyMs(),
                audio_engine_.isAudioClockActive() && !muted_ && !in_stop_frame_
            );

            if (playing_.load() && video_decoder_.isOpen()) {
                if (!playback_clock_.isPlaying()) {
                    playback_clock_.seek(playhead_ms_);
                    playback_clock_.setRate(playback_rate_);
                    playback_clock_.play();
                }
                int64_t t_ms = playback_clock_.currentTimelineMs();

                if (playback_rate_ < 0.0 && t_ms <= 0) {
                    t_ms = 0;
                    playing_.store(false);
                    shuttle_rate_ = 0.0;
                    playback_clock_.pause();
                    playback_clock_.seek(0);
                    audio_engine_.pause();
                    telemetry_dirty_ = true;
                } else if (loop_enabled_ && loop_out_ms_ > loop_in_ms_ && t_ms >= loop_out_ms_) {
                    t_ms = loop_in_ms_;
                    playback_clock_.seek(t_ms);
                } else if (eff_dur > 0 && t_ms >= eff_dur) {
                    if (loop_enabled_) {
                        t_ms = 0;
                        playback_clock_.seek(0);
                    } else {
                        t_ms = eff_dur;
                        playing_.store(false);
                        shuttle_rate_ = 0.0;
                        playback_clock_.pause();
                        playback_clock_.seek(eff_dur);
                        audio_engine_.pause();
                        audio_paused_for_hold_ = false;
                        telemetry_dirty_ = true;
                    }
                }
                playhead_ms_ = t_ms;
                playhead_precise_ms_ = static_cast<double>(t_ms);

                const auto remap = session_bridge_
                    ? session_bridge_->mapTimelineToSource(t_ms)
                    : timeline::RemapSample{t_ms, false, {}, 0, 0, 1.0f, true};
                const int64_t target_src_ms = std::clamp<int64_t>(
                    remap.source_ms,
                    0,
                    duration_ms_ > 0 ? duration_ms_ : remap.source_ms
                );
                playback_clock_.setInStopFrame(remap.is_frozen);

                if (remap.is_frozen) {
                    in_stop_frame_ = true;
                    stop_frame_duration_ms_ = remap.freeze_duration_ms;
                    stop_frame_remaining_ms_ = std::max<int64_t>(
                        0,
                        remap.freeze_duration_ms - remap.freeze_elapsed_ms
                    );
                    if (!audio_paused_for_hold_) {
                        audio_engine_.pause();
                        audio_paused_for_hold_ = true;
                        telemetry_dirty_ = true;
                    }
                    if (!current_frame_ || last_decoded_source_ms_ != target_src_ms) {
                        video_decoder_.requestAsyncSeekToTimeMs(target_src_ms);
                        if (auto f = video_decoder_.getFrameForScrub(target_src_ms)) {
                            current_frame_ = std::move(f);
                            current_frame_index_ = current_frame_->frame_index;
                            last_decoded_source_ms_ = target_src_ms;
                        }
                    }
                } else {
                    if (in_stop_frame_) {
                        in_stop_frame_ = false;
                        stop_frame_duration_ms_ = 0;
                        stop_frame_remaining_ms_ = 0;
                        telemetry_dirty_ = true;
                    }
                    if (audio_paused_for_hold_ && playing_.load() && playback_rate_ > 0.0 && playback_rate_ <= 2.0) {
                        audio_engine_.seekToTimeMs(target_src_ms);
                        audio_engine_.play();
                        audio_paused_for_hold_ = false;
                    }

                    // For negative shuttle on long-GOP H.264, throttle decode requests cleanly
                    // (>= 100 ms steps at <= -2x) so 2015 CPUs never stall.
                    const int64_t min_step_ms = (playback_rate_ <= -2.0) ? 100 : 1;
                    const bool should_request =
                        !current_frame_ ||
                        std::abs(target_src_ms - last_decoded_source_ms_) >= min_step_ms;

                    if (should_request) {
                        if (active_decode_task_) {
                            (void)active_decode_task_->tryDrop();
                        }
                        active_decode_task_ = std::make_shared<media::DecodeTaskState>();
                        video_decoder_.requestAsyncSeekToTimeMs(target_src_ms, active_decode_task_);
                        last_decoded_source_ms_ = target_src_ms;
                    }
                    if (auto f = video_decoder_.getFrameForScrub(target_src_ms)) {
                        current_frame_ = std::move(f);
                        current_frame_index_ = current_frame_->frame_index;
                    }
                }
            } else if (scrubbing_ && video_decoder_.isOpen()) {
                // Drain coalesced scrub target at most once per 60 Hz frame tick.
                const int64_t coalesced_ms = pending_scrub_ms_.exchange(-1, std::memory_order_acq_rel);
                if (coalesced_ms >= 0) {
                    if (active_decode_task_) {
                        (void)active_decode_task_->tryDrop();
                    }
                    active_decode_task_ = std::make_shared<media::DecodeTaskState>();
                    video_decoder_.requestAsyncSeekToTimeMs(coalesced_ms, active_decode_task_);
                    last_decoded_source_ms_ = coalesced_ms;
                    if (pending_scrub_audio_probe_.exchange(false, std::memory_order_acq_rel)) {
                        audio_engine_.scrubProbeTo(coalesced_ms);
                    }
                }
                if (auto f = video_decoder_.getFrameForScrub(playhead_ms_)) {
                    current_frame_ = std::move(f);
                    current_frame_index_ = current_frame_->frame_index;
                }
            } else if (video_decoder_.isOpen()) {
                // Pick up newly completed async seek frame even while paused.
                if (auto f = video_decoder_.getFrameForScrub(playhead_ms_)) {
                    current_frame_ = std::move(f);
                    current_frame_index_ = current_frame_->frame_index;
                }
            }
            active_timeline_ms = playhead_ms_;
            frame_to_draw = current_frame_;
        }

        const auto since_telem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            now - last_telemetry_time_
        ).count();
        if (telemetry_dirty_ || (playing_.load() && since_telem_ms >= 15) || since_telem_ms >= 120) {
            should_push_telemetry = true;
            telemetry_dirty_ = false;
            last_telemetry_time_ = now;
        }

        const auto since_vu_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            now - last_audio_levels_time_
        ).count();
        if (since_vu_ms >= 33 && (playing_.load() || scrubbing_)) {
            should_push_audio_levels = true;
            last_audio_levels_time_ = now;
        }
    }

    RECT target_rc{};
    GetClientRect(gl_hwnd_ ? gl_hwnd_ : host_hwnd_, &target_rc);
    const int fb_w = std::max<int>(1, target_rc.right - target_rc.left);
    const int fb_h = std::max<int>(1, target_rc.bottom - target_rc.top);

    const uint64_t cur_frame_rev = frame_revision_.load(std::memory_order_acquire);
    const uint64_t cur_scene_rev = session_bridge_ ? session_bridge_->renderRevision() : 0;
    const int64_t cur_frame_pts = frame_to_draw ? frame_to_draw->time_ms : -1;
    const bool cur_vis = viewport_visible_.load(std::memory_order_acquire);
    const bool has_pending_scrub = pending_scrub_ms_.load(std::memory_order_acquire) >= 0;

    // Smart Dirty-Frame Idle Skip: when paused and nothing changed, skip YUV upload, FBO passes, and SwapBuffers!
    if (shouldSkipIdleRender(
            playing_.load(std::memory_order_acquire),
            scrubbing_,
            has_pending_scrub,
            cur_frame_rev,
            last_rendered_revision_,
            cur_scene_rev,
            last_rendered_scene_revision_,
            cur_frame_pts,
            last_rendered_frame_pts_,
            fb_w,
            fb_h,
            last_rendered_fb_w_,
            last_rendered_fb_h_,
            cur_vis,
            last_rendered_viewport_visible_)) {
        ++skipped_idle_frames_;
        if (webview_ && should_push_telemetry) {
            emitPlayheadTelemetry();
        }
        return;
    }

    last_rendered_revision_ = cur_frame_rev;
    last_rendered_scene_revision_ = cur_scene_rev;
    last_rendered_frame_pts_ = cur_frame_pts;
    last_rendered_fb_w_ = fb_w;
    last_rendered_fb_h_ = fb_h;
    last_rendered_viewport_visible_ = cur_vis;

    wglMakeCurrent(gl_dc_, gl_rc_);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, fb_w, fb_h);
    glClearColor(0.059f, 0.063f, 0.071f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    if (!cur_vis) {
        SwapBuffers(gl_dc_);
        if (webview_ && should_push_telemetry) {
            emitPlayheadTelemetry();
        }
        return;
    }

    int vx = 0;
    int vy = 0;
    int vw = fb_w;
    int vh = fb_h;
    if (composition_mode_ == CompositionMode::DirectComposition) {
        ViewportRect rect;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            rect = viewport_rect_;
        }
        const PhysicalStageRect phys = computePhysicalStageRect(fb_w, fb_h, rect);
        vx = phys.x;
        vw = phys.width;
        vh = phys.height;
        vy = phys.y_gl;
    }

    if (use_video && frame_to_draw && compositor_ready_) {
        CompositorVideoInput vin;
        vin.width = frame_to_draw->width;
        vin.height = frame_to_draw->height;
        // FrameCompositor: 0 = NV12, 1 = YUV420P
        vin.pixel_format = (frame_to_draw->pixel_format == media::VideoPixelFormat::NV12) ? 0 : 1;
        vin.color_space = frame_to_draw->bt709 ? 1 : 0;
        vin.full_range = frame_to_draw->full_range ? 1 : 0;
        vin.plane_y = frame_to_draw->plane_y.data();
        vin.plane_u = frame_to_draw->plane_u.data();
        vin.plane_v = frame_to_draw->plane_v.empty() ? nullptr : frame_to_draw->plane_v.data();
        vin.stride_y = frame_to_draw->stride_y;
        vin.stride_u = frame_to_draw->stride_u;
        vin.stride_v = frame_to_draw->stride_v;

        const bool rendered = session_bridge_
            ? session_bridge_->renderSceneWithCompositor(compositor_, vin, active_timeline_ms)
            : compositor_.renderFrame(vin, nullptr, active_timeline_ms, telestration::EvaluationContext{}, CompositorOptions{}).ok();

        if (rendered) {
            renderBlitTexture(
                compositor_.outputTextureId(),
                vin.width,
                vin.height,
                vx,
                vy,
                vw,
                vh
            );
            // Mirror clean composited feed to Dual-Screen Presenter window (F11) with 0 ms CPU copy
            if (presenter_hwnd_ && IsWindow(presenter_hwnd_) && presenter_dc_ && presenter_rc_) {
                RECT prc{};
                GetClientRect(presenter_hwnd_, &prc);
                const int pw = std::max<int>(1, prc.right - prc.left);
                const int ph = std::max<int>(1, prc.bottom - prc.top);
                if (wglMakeCurrent(presenter_dc_, presenter_rc_)) {
                    glBindFramebuffer(GL_FRAMEBUFFER, 0);
                    glViewport(0, 0, pw, ph);
                    glClearColor(0.03f, 0.04f, 0.05f, 1.0f);
                    glClear(GL_COLOR_BUFFER_BIT);
                    renderBlitTexture(compositor_.outputTextureId(), vin.width, vin.height, 0, 0, pw, ph, false);
                    SwapBuffers(presenter_dc_);
                    wglMakeCurrent(gl_dc_, gl_rc_);
                }
            }
        }
    } else {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(vx, vy, vw, vh);
        glUseProgram(gl_program_);
        if (u_poc_time_ >= 0) glUniform1f(u_poc_time_, playing_.load() ? elapsed_sec : 0.0f);
        if (u_poc_resolution_ >= 0) glUniform2f(u_poc_resolution_, static_cast<float>(vw), static_cast<float>(vh));
        if (u_poc_pattern_mode_ >= 0) glUniform1i(u_poc_pattern_mode_, pattern_mode_.load());

        glBindVertexArray(gl_vao_);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glBindVertexArray(0);
        glUseProgram(0);
    }

    SwapBuffers(gl_dc_);

    ++frame_counter_;
    if (webview_ && should_push_telemetry) {
        emitPlayheadTelemetry();
    }
    if (webview_ && should_push_audio_levels) {
        emitAudioLevelsTelemetry();
    }
}

void V2HostWindow::emitAudioLevelsTelemetry() {
    if (!webview_ || shut_down_) return;
    const auto lv = audio_engine_.stereoLevels();
    const nlohmann::json payload = {
        {"leftRmsDb", lv.left_rms_db},
        {"rightRmsDb", lv.right_rms_db},
        {"leftPeakDb", lv.left_peak_db},
        {"rightPeakDb", lv.right_peak_db},
        {"clipLeft", lv.clip_left},
        {"clipRight", lv.clip_right}
    };
    const std::string json = bridge::RpcDispatcher::makePushEventJson("telemetry.audioLevels", payload);
    enqueueJsonToUiThreadSafe(json);
}

void V2HostWindow::emitPlayheadTelemetry() {
    if (!webview_ || shut_down_) return;

    const int64_t seq_dur = session_bridge_
        ? static_cast<int64_t>(session_bridge_->sequenceDurationMs())
        : int64_t{0};

    nlohmann::json payload;
    {
        std::lock_guard<std::mutex> lock(playback_mutex_);
        const int64_t t_ms = video_loaded_
            ? playhead_ms_
            : std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - start_time_
              ).count();
        const int64_t eff_dur = std::max(duration_ms_, seq_dur);
        const auto pool_stats = decoder_pool_.stats();
        const size_t active_decoders =
            (video_loaded_ && video_decoder_.isOpen() ? size_t{1} : size_t{0}) +
            pool_stats.active_video_decoders +
            pool_stats.active_audio_decoders;
        const uint64_t dropped =
            video_decoder_.droppedFrameCount() + pool_stats.dropped_frames;

        payload = {
            {"timeMs", t_ms},
            {"durationMs", eff_dur},
            {"playing", playing_.load()},
            {"fps", smoothed_fps_},
            {"mediaFps", media_fps_},
            {"rate", playback_rate_},
            {"shuttleRate", playing_.load() ? playback_rate_ : 0.0},
            {"clockSource", media::clockSourceToString(playback_clock_.clockSource())},
            {"activeDecoders", active_decoders},
            {"droppedFrames", dropped},
            {"frameIndex", current_frame_index_},
            {"volume", volume_},
            {"muted", muted_},
            {"loopEnabled", loop_enabled_},
            {"loopInMs", loop_in_ms_},
            {"loopOutMs", loop_out_ms_},
            {"videoLoaded", video_loaded_},
            {"inStopFrame", in_stop_frame_},
            {"stopFrameRemainingMs", stop_frame_remaining_ms_},
            {"stopFrameDurationMs", stop_frame_duration_ms_},
            {"time_ms", t_ms},
            {"composition_mode", compositionModeToString(composition_mode_)},
            {"pattern_mode", (video_loaded_ && !force_test_pattern_)
                ? "video"
                : (pattern_mode_.load() == 0 ? "animated_pitch" : "demo_bars")}
        };
    }

    const std::string json = bridge::RpcDispatcher::makePushEventJson("telemetry.playhead", payload);
    enqueueJsonToUiThreadSafe(json);
}

bool V2HostWindow::initWebView2() {
    const auto user_data_dir = paths_.webView2CacheDir();
    std::error_code ec;
    std::filesystem::create_directories(user_data_dir, ec);
    if (ec) {
        Logger::error(
            "[Startup] Failed to create WebView2 userDataFolder '{}': {}",
            PortablePaths::wideToUtf8(user_data_dir.wstring()),
            ec.message()
        );
    }

    Logger::info(
        "[Startup] CreateCoreWebView2EnvironmentWithOptions (userDataFolder='{}')",
        PortablePaths::wideToUtf8(user_data_dir.wstring())
    );

    auto options = Microsoft::WRL::Make<WebView2EnvOptions>(
        L"--js-flags=--max-old-space-size=1024",
        L"100.0.0.0"
    );

    auto env_handler = Microsoft::WRL::Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
        [this](HRESULT hr, ICoreWebView2Environment* env) -> HRESULT {
            onWebView2EnvironmentCreated(hr, env);
            return S_OK;
        }
    );

    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr,
        user_data_dir.c_str(),
        options.Get(),
        env_handler.Get()
    );
    if (FAILED(hr)) {
        Logger::warn(
            "[Startup] CreateCoreWebView2EnvironmentWithOptions with custom options failed (hr={}); retrying with env var fallback.",
            formatHresultHex(hr)
        );
        ::SetEnvironmentVariableW(
            L"WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS",
            L"--js-flags=--max-old-space-size=1024"
        );
        hr = CreateCoreWebView2EnvironmentWithOptions(
            nullptr,
            user_data_dir.c_str(),
            nullptr,
            env_handler.Get()
        );
    }
    if (FAILED(hr)) {
        Logger::error(
            "[Startup] CreateCoreWebView2EnvironmentWithOptions failed (hr={})",
            formatHresultHex(hr)
        );
        showFatalStartupDialog(
            L"Replaylark v1.5.0 - WebView2 Initialization Failed",
            L"Failed to initialize the Microsoft Edge WebView2 environment.\n"
            L"Please ensure Microsoft Edge WebView2 Evergreen Runtime is installed and writable cache permissions are available.",
            hr
        );
        return false;
    }
    return true;
}

void V2HostWindow::onWebView2EnvironmentCreated(HRESULT hr, ICoreWebView2Environment* env) {
    if (shut_down_) {
        return;
    }
    if (FAILED(hr) || !env) {
        Logger::error(
            "[Startup] onWebView2EnvironmentCreated failed (hr={})",
            formatHresultHex(hr)
        );
        showFatalStartupDialog(
            L"Replaylark v1.5.0 - WebView2 Environment Error",
            L"WebView2 environment creation failed asynchronously.",
            hr
        );
        if (host_hwnd_) {
            PostMessageW(host_hwnd_, WM_CLOSE, 0, 0);
        }
        return;
    }
    webview_env_ = env;
    Logger::info(
        "[Startup] Stage 7: CreateController (mode='{}')",
        compositionModeToString(composition_mode_)
    );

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
            const HRESULT chr = env3->CreateCoreWebView2CompositionController(host_hwnd_, comp_handler.Get());
            if (SUCCEEDED(chr)) {
                return;
            }
            Logger::warn(
                "[Startup] CreateCoreWebView2CompositionController returned hr={}; falling back to child_hwnd_fallback.",
                formatHresultHex(chr)
            );
        } else {
            Logger::warn("[Startup] ICoreWebView2Environment3 unavailable; falling back to child_hwnd_fallback.");
        }
        (void)fallbackToChildHwndSurface();
    }

    auto ctrl_handler = Microsoft::WRL::Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
        [this](HRESULT chr, ICoreWebView2Controller* ctrl) -> HRESULT {
            onWebView2ControllerCreated(chr, ctrl);
            return S_OK;
        }
    );
    const HRESULT chr = env->CreateCoreWebView2Controller(host_hwnd_, ctrl_handler.Get());
    if (FAILED(chr)) {
        Logger::error("[Startup] CreateCoreWebView2Controller failed (hr={})", formatHresultHex(chr));
        showFatalStartupDialog(
            L"Replaylark v1.5.0 - WebView2 Controller Error",
            L"Failed to create the WebView2 controller.",
            chr
        );
        if (host_hwnd_) {
            PostMessageW(host_hwnd_, WM_CLOSE, 0, 0);
        }
    }
}

void V2HostWindow::onWebView2CompositionControllerCreated(
    HRESULT hr,
    ICoreWebView2CompositionController* comp_controller
) {
    if (shut_down_) {
        return;
    }
    if (FAILED(hr) || !comp_controller) {
        Logger::warn(
            "[Startup] onWebView2CompositionControllerCreated failed (hr={}); automatically falling back to child_hwnd_fallback.",
            formatHresultHex(hr)
        );
        (void)fallbackToChildHwndSurface();
        if (webview_env_) {
            auto ctrl_handler = Microsoft::WRL::Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                [this](HRESULT chr, ICoreWebView2Controller* ctrl) -> HRESULT {
                    onWebView2ControllerCreated(chr, ctrl);
                    return S_OK;
                }
            );
            (void)webview_env_->CreateCoreWebView2Controller(host_hwnd_, ctrl_handler.Get());
        }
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
    if (shut_down_) {
        return;
    }
    if (FAILED(hr) || !controller) {
        Logger::error(
            "[Startup] onWebView2ControllerCreated failed (hr={})",
            formatHresultHex(hr)
        );
        showFatalStartupDialog(
            L"Replaylark v1.5.0 - WebView2 Controller Error",
            L"WebView2 controller creation failed asynchronously.",
            hr
        );
        if (host_hwnd_) {
            PostMessageW(host_hwnd_, WM_CLOSE, 0, 0);
        }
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

    // Lock WebView2 BoundsMode to RAW PHYSICAL PIXELS so put_Bounds(GetClientRect) and
    // DirectComposition visual coordinates match OpenGL's physical framebuffer 1:1 at 100%-175% DPI.
    Microsoft::WRL::ComPtr<ICoreWebView2Controller3> ctrl3;
    if (SUCCEEDED(webview_controller_.As(&ctrl3)) && ctrl3) {
        ctrl3->put_BoundsMode(COREWEBVIEW2_BOUNDS_MODE_USE_RAW_PIXELS);
        ctrl3->put_ShouldDetectMonitorScaleChanges(TRUE);
        if (host_hwnd_) {
            const UINT dpi = GetDpiForWindow(host_hwnd_);
            if (dpi >= 48) {
                ctrl3->put_RasterizationScale(static_cast<double>(dpi) / 96.0);
            }
        }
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
        std::error_code ec;
        std::filesystem::create_directories(paths_.cacheDir(), ec);
        webview3->SetVirtualHostNameToFolderMapping(
            L"cache.replaylark.local",
            paths_.cacheDir().c_str(),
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
    Logger::info("[Startup] Stage 8: Navigate -> https://app.replaylark.local/index.html");
    webview_->Navigate(L"https://app.replaylark.local/index.html");
}

void V2HostWindow::resizeWebView2ToClient() {
    if (!webview_controller_ || !host_hwnd_) return;
    RECT bounds{};
    GetClientRect(host_hwnd_, &bounds);
    webview_controller_->put_Bounds(bounds);
}

void V2HostWindow::applyDwmTheme(bool is_dark) {
    if (!host_hwnd_) return;
    const BOOL dark_mode = is_dark ? TRUE : FALSE;
    DwmSetWindowAttribute(host_hwnd_, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark_mode, sizeof(dark_mode));
    const DWORD corner_pref = 2 /* DWMWCP_ROUND */;
    DwmSetWindowAttribute(host_hwnd_, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &corner_pref, sizeof(corner_pref));
    const COLORREF border_col = is_dark ? RGB(39, 41, 47) : RGB(214, 217, 224);
    DwmSetWindowAttribute(host_hwnd_, 34 /* DWMWA_BORDER_COLOR */, &border_col, sizeof(border_col));
}

void V2HostWindow::pushWindowStateToUi() {
    if (!host_hwnd_ || !webview_ || shut_down_) return;
    const bool maximized = (IsZoomed(host_hwnd_) != FALSE);
    if (maximized != last_maximized_state_) {
        last_maximized_state_ = maximized;
        enqueueJsonToUiThreadSafe(bridge::RpcDispatcher::makePushEventJson(
            "window.stateChanged",
            {{"maximized", maximized}}
        ));
    }
}

void V2HostWindow::postJsonToUi(const std::string& utf8_json) {
    if (!webview_ || shut_down_) return;
    const std::wstring wide = PortablePaths::utf8ToWide(utf8_json);
    webview_->PostWebMessageAsJson(wide.c_str());
}

void V2HostWindow::enqueueJsonToUiThreadSafe(const std::string& utf8_json) {
    if (shut_down_ || !host_hwnd_) return;
    {
        std::lock_guard<std::mutex> lock(ui_post_mutex_);
        if (pending_ui_posts_.size() > 256) {
            pending_ui_posts_.erase(pending_ui_posts_.begin());
        }
        pending_ui_posts_.push_back(utf8_json);
    }
    PostMessageW(host_hwnd_, kMsgPostUiQueue, 0, 0);
}

void V2HostWindow::drainUiPostQueue() {
    std::vector<std::string> batch;
    {
        std::lock_guard<std::mutex> lock(ui_post_mutex_);
        batch.swap(pending_ui_posts_);
    }
    for (const auto& msg : batch) {
        postJsonToUi(msg);
    }
}

void V2HostWindow::handleForwardedShortcut(WPARAM vk) {
    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    if (vk == VK_SPACE) {
        togglePlayback();
    } else if (vk == VK_LEFT) {
        stepPlaybackFrames(-1);
    } else if (vk == VK_RIGHT) {
        stepPlaybackFrames(1);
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

    proxy_generator_.cancel();
    audio_engine_.shutdown();
    video_decoder_.close();
    session_bridge_.reset();

    if (presenter_hwnd_ && IsWindow(presenter_hwnd_)) {
        if (presenter_rc_) {
            wglMakeCurrent(nullptr, nullptr);
            wglDeleteContext(presenter_rc_);
            presenter_rc_ = nullptr;
        }
        if (presenter_dc_) {
            ReleaseDC(presenter_hwnd_, presenter_dc_);
            presenter_dc_ = nullptr;
        }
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
    HWND parent = GetParent(hwnd);
    if (msg == WM_KEYDOWN) {
        if (parent) {
            SendMessageW(parent, WM_KEYDOWN, wparam, lparam);
            return 0;
        }
    }
    auto* self = parent
        ? reinterpret_cast<V2HostWindow*>(GetWindowLongPtrW(parent, GWLP_USERDATA))
        : nullptr;
    if (self && self->session_bridge_ && self->session_bridge_->isGizmoActive()) {
        if (msg == WM_LBUTTONDOWN || msg == WM_MOUSEMOVE || msg == WM_LBUTTONUP) {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            const float cw = static_cast<float>(std::max<LONG>(1, rc.right - rc.left));
            const float ch = static_cast<float>(std::max<LONG>(1, rc.bottom - rc.top));
            const float nx = std::clamp(static_cast<float>(GET_X_LPARAM(lparam)) / cw, 0.0f, 1.0f);
            const float ny = std::clamp(static_cast<float>(GET_Y_LPARAM(lparam)) / ch, 0.0f, 1.0f);
            const bool shift = (wparam & MK_SHIFT) != 0;

            if (msg == WM_LBUTTONDOWN) {
                SetCapture(hwnd);
                if (self->session_bridge_->handleChildHwndGizmoPointer(0, nx, ny, shift)) {
                    self->renderOpenGlFrame();
                    return 0;
                }
            } else if (msg == WM_MOUSEMOVE && (wparam & MK_LBUTTON)) {
                if (self->session_bridge_->handleChildHwndGizmoPointer(1, nx, ny, shift)) {
                    self->renderOpenGlFrame();
                    return 0;
                }
            } else if (msg == WM_LBUTTONUP) {
                ReleaseCapture();
                if (self->session_bridge_->handleChildHwndGizmoPointer(2, nx, ny, shift)) {
                    self->renderOpenGlFrame();
                    return 0;
                }
            }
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
        if (self->presenter_rc_) {
            wglMakeCurrent(nullptr, nullptr);
            wglDeleteContext(self->presenter_rc_);
            self->presenter_rc_ = nullptr;
        }
        if (self->presenter_dc_) {
            ReleaseDC(hwnd, self->presenter_dc_);
            self->presenter_dc_ = nullptr;
        }
        self->presenter_hwnd_ = nullptr;
        self->postJsonToUi(bridge::RpcDispatcher::makePushEventJson("presenter.stateChanged", self->presenterStateJson()));
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

LRESULT V2HostWindow::handleMessage(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
        case WM_NCCALCSIZE: {
            if (wparam == TRUE && lparam != 0) {
                if (IsZoomed(hwnd)) {
                    auto* ncp = reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam);
                    const UINT dpi = GetDpiForWindow(hwnd);
                    const UINT safe_dpi = (dpi >= 48) ? dpi : 96;
                    const int pad = GetSystemMetricsForDpi(SM_CXPADDEDBORDER, safe_dpi);
                    const int fx = GetSystemMetricsForDpi(SM_CXFRAME, safe_dpi) + pad;
                    const int fy = GetSystemMetricsForDpi(SM_CYFRAME, safe_dpi) + pad;
                    ncp->rgrc[0].left += fx;
                    ncp->rgrc[0].top += fy;
                    ncp->rgrc[0].right -= fx;
                    ncp->rgrc[0].bottom -= fy;
                }
                return 0;
            }
            break;
        }

        case WM_NCHITTEST: {
            if (!IsZoomed(hwnd)) {
                RECT wr{};
                GetWindowRect(hwnd, &wr);
                const int px = GET_X_LPARAM(lparam);
                const int py = GET_Y_LPARAM(lparam);
                const UINT dpi = GetDpiForWindow(hwnd);
                const int border = std::max(6, static_cast<int>(std::lround(6.0 * ((dpi >= 48) ? dpi : 96) / 96.0)));
                const bool left = (px >= wr.left && px < wr.left + border);
                const bool right = (px <= wr.right && px > wr.right - border);
                const bool top = (py >= wr.top && py < wr.top + border);
                const bool bottom = (py <= wr.bottom && py > wr.bottom - border);
                if (top && left) return HTTOPLEFT;
                if (top && right) return HTTOPRIGHT;
                if (bottom && left) return HTBOTTOMLEFT;
                if (bottom && right) return HTBOTTOMRIGHT;
                if (left) return HTLEFT;
                if (right) return HTRIGHT;
                if (top) return HTTOP;
                if (bottom) return HTBOTTOM;
            }
            return HTCLIENT;
        }

        case WM_SIZE:
            markRenderDirty();
            resizeWebView2ToClient();
            syncGlViewportBounds();
            pushWindowStateToUi();
            return 0;

        case WM_PAINT:
            markRenderDirty();
            break;

        case kMsgWindowStartDrag:
            ReleaseCapture();
            SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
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
            if (webview_controller_) {
                Microsoft::WRL::ComPtr<ICoreWebView2Controller3> ctrl3;
                if (SUCCEEDED(webview_controller_.As(&ctrl3)) && ctrl3) {
                    const UINT new_dpi = LOWORD(wparam);
                    if (new_dpi >= 48) {
                        ctrl3->put_RasterizationScale(static_cast<double>(new_dpi) / 96.0);
                    }
                }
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

        case kMsgPostUiQueue:
            drainUiPostQueue();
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
