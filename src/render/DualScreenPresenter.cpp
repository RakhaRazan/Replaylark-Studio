#include "render/DualScreenPresenter.hpp"
#include "core/PortablePaths.hpp"

#ifndef GLFW_EXPOSE_NATIVE_WIN32
#define GLFW_EXPOSE_NATIVE_WIN32
#endif
#include <GLFW/glfw3native.h>

#include <windows.h>

#include <algorithm>
#include <cmath>

namespace replaylark::render {

std::atomic<DualScreenPresenter*> DualScreenPresenter::active_instance_{nullptr};

namespace {

constexpr const char* kBlitVertSrc = R"(#version 330 core
out vec2 vUv;
void main() {
    const vec2 pos[3] = vec2[3](
        vec2(-1.0, -1.0),
        vec2( 3.0, -1.0),
        vec2(-1.0,  3.0)
    );
    const vec2 uv[3] = vec2[3](
        vec2(0.0, 0.0),
        vec2(2.0, 0.0),
        vec2(0.0, 2.0)
    );
    gl_Position = vec4(pos[gl_VertexID], 0.0, 1.0);
    vUv = uv[gl_VertexID];
}
)";

// Supports both zero-copy texture presentation (uHasTex == 1) and a crisp standby
// tactical pitch test pattern (uHasTex == 0) so the presenter window is visibly live
// even before a match video is loaded.
constexpr const char* kBlitFragSrc = R"(#version 330 core
in vec2 vUv;
out vec4 fragColor;
uniform sampler2D uTex;
uniform int uHasTex;
uniform vec2 uResolution;

void main() {
    if (uHasTex != 0) {
        fragColor = texture(uTex, vUv);
        return;
    }

    vec2 uv = clamp(vUv, 0.0, 1.0);
    vec2 centered = uv - vec2(0.5);
    float dist = length(centered * vec2(1.4, 1.0));
    vec3 bg = mix(vec3(0.09, 0.11, 0.16), vec3(0.04, 0.05, 0.08), smoothstep(0.0, 0.85, dist));

    // Subtle Replaylark indigo radial glow
    float glow = exp(-dist * dist * 5.0);
    bg += vec3(0.14, 0.10, 0.34) * glow * 0.45;

    // Minimalist tactical pitch outline in standby mode
    vec2 margin = vec2(0.10, 0.12);
    vec2 pMin = margin;
    vec2 pMax = vec2(1.0) - margin;
    vec2 px = vec2(1.5) / max(uResolution, vec2(1.0));
    bool inPitch = uv.x >= pMin.x && uv.x <= pMax.x && uv.y >= pMin.y && uv.y <= pMax.y;
    if (inPitch) {
        // Subtle mowed turf tint inside standby pitch box
        float stripe = step(0.5, fract((uv.x - pMin.x) / (pMax.x - pMin.x) * 8.0));
        vec3 pitchTint = mix(vec3(0.07, 0.13, 0.11), vec3(0.08, 0.15, 0.12), stripe);
        bg = mix(bg, pitchTint, 0.55);

        float borderX = min(abs(uv.x - pMin.x), abs(uv.x - pMax.x));
        float borderY = min(abs(uv.y - pMin.y), abs(uv.y - pMax.y));
        float midX = abs(uv.x - 0.5);

        float aspect = uResolution.x / max(uResolution.y, 1.0);
        vec2 cDelta = (uv - vec2(0.5)) * vec2(aspect, 1.0);
        float cRing = abs(length(cDelta) - 0.13);

        float lineMask = 0.0;
        if (borderX < px.x || borderY < px.y || midX < px.x * 0.85 || cRing < px.y * 1.1) {
            lineMask = 1.0;
        }
        bg = mix(bg, vec3(0.45, 0.42, 0.88), lineMask * 0.65);
    }

    fragColor = vec4(bg, 1.0);
}
)";

GLuint compileShader(GLenum type, const char* src) {
    GLuint shader = glCreateShader(type);
    if (shader == 0) {
        return 0;
    }
    glShaderSource(shader, 1, &src, nullptr);
    glCompileShader(shader);
    GLint ok = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok != GL_TRUE) {
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

BOOL CALLBACK enumDisplayMonitorsProc(
    HMONITOR hmon,
    HDC /*hdc*/,
    LPRECT /*lprc*/,
    LPARAM dwData
) {
    auto* out = reinterpret_cast<std::vector<DisplayMonitorInfo>*>(dwData);
    if (out == nullptr) {
        return FALSE;
    }

    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (::GetMonitorInfoW(hmon, &mi) == FALSE) {
        return TRUE;
    }

    DisplayMonitorInfo info;
    info.device_name = PortablePaths::wideToUtf8(mi.szDevice);
    info.x = static_cast<int>(mi.rcMonitor.left);
    info.y = static_cast<int>(mi.rcMonitor.top);
    info.width = static_cast<int>(mi.rcMonitor.right - mi.rcMonitor.left);
    info.height = static_cast<int>(mi.rcMonitor.bottom - mi.rcMonitor.top);
    info.is_primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;

    // Resolve friendly monitor display name when available.
    DISPLAY_DEVICEW dd{};
    dd.cb = sizeof(dd);
    if (::EnumDisplayDevicesW(mi.szDevice, 0, &dd, 0) != FALSE && dd.DeviceString[0] != L'\0') {
        info.name = PortablePaths::wideToUtf8(dd.DeviceString);
    } else if (!info.device_name.empty()) {
        info.name = info.device_name;
    }

    if (info.width > 0 && info.height > 0) {
        out->push_back(std::move(info));
    }
    return TRUE;
}

GLFWmonitor* findMatchingGlfwMonitor(const DisplayMonitorInfo& target) {
    int count = 0;
    GLFWmonitor** monitors = glfwGetMonitors(&count);
    if (monitors == nullptr || count <= 0) {
        return nullptr;
    }
    for (int i = 0; i < count; ++i) {
        int gx = 0, gy = 0;
        glfwGetMonitorPos(monitors[i], &gx, &gy);
        const GLFWvidmode* vm = glfwGetVideoMode(monitors[i]);
        if (vm != nullptr && gx == target.x && gy == target.y &&
            vm->width == target.width && vm->height == target.height) {
            return monitors[i];
        }
    }
    for (int i = 0; i < count; ++i) {
        int gx = 0, gy = 0;
        glfwGetMonitorPos(monitors[i], &gx, &gy);
        if (std::abs(gx - target.x) <= 4 && std::abs(gy - target.y) <= 4) {
            return monitors[i];
        }
    }
    return nullptr;
}

} // namespace

std::vector<DisplayMonitorInfo> DualScreenPresenter::enumerateMonitors() {
    std::vector<DisplayMonitorInfo> result;
    (void)::EnumDisplayMonitors(
        nullptr,
        nullptr,
        &enumDisplayMonitorsProc,
        reinterpret_cast<LPARAM>(&result)
    );

    if (result.empty()) {
        // Fallback to GLFW monitor enumeration if Win32 EnumDisplayMonitors returned none.
        int count = 0;
        GLFWmonitor** monitors = glfwGetMonitors(&count);
        GLFWmonitor* primary = glfwGetPrimaryMonitor();
        if (monitors != nullptr && count > 0) {
            result.reserve(static_cast<size_t>(count));
            for (int i = 0; i < count; ++i) {
                DisplayMonitorInfo info;
                const char* name = glfwGetMonitorName(monitors[i]);
                info.name = name != nullptr ? name : ("Display " + std::to_string(i + 1));
                info.device_name = info.name;
                glfwGetMonitorPos(monitors[i], &info.x, &info.y);
                const GLFWvidmode* mode = glfwGetVideoMode(monitors[i]);
                if (mode != nullptr) {
                    info.width = mode->width;
                    info.height = mode->height;
                }
                info.is_primary = (monitors[i] == primary);
                result.push_back(std::move(info));
            }
        }
    }

    // Place Primary display at index 0 so default target_monitor_index=1 reliably picks Monitor 2.
    std::stable_sort(
        result.begin(),
        result.end(),
        [](const DisplayMonitorInfo& a, const DisplayMonitorInfo& b) {
            return a.is_primary && !b.is_primary;
        }
    );

    for (size_t i = 0; i < result.size(); ++i) {
        result[i].index = static_cast<int>(i);
        if (result[i].name.empty()) {
            result[i].name = "Display " + std::to_string(i + 1);
        }
    }
    return result;
}

void DualScreenPresenter::onMonitorEvent(GLFWmonitor* monitor, int event) {
    if (event != GLFW_DISCONNECTED) {
        return;
    }
    DualScreenPresenter* inst = active_instance_.load(std::memory_order_acquire);
    if (inst != nullptr &&
        (inst->target_monitor_ == monitor || inst->borderless_extend_mode_)) {
        inst->hot_unplugged_.store(true, std::memory_order_release);
    }
}

Result<void> DualScreenPresenter::open(
    GLFWwindow* shared_main_window,
    int target_monitor_index,
    bool borderless_fullscreen,
    const std::string& preferred_device_name
) {
    if (shared_main_window == nullptr) {
        return Result<void>::failure(
            ErrorCode::InvalidArgument,
            "DualScreenPresenter requires a valid shared main GLFWwindow"
        );
    }

    close();
    shared_main_window_ = shared_main_window;
    hot_unplugged_.store(false, std::memory_order_release);

    const std::vector<DisplayMonitorInfo> monitors = enumerateMonitors();
    opened_monitor_count_ = monitors.size();

    int win_x = 120;
    int win_y = 100;
    int win_w = 960;
    int win_h = 540;
    bool use_borderless_extend = false;
    bool is_single_preview = false;
    std::string window_title = "Replaylark Presenter";
    DisplayMonitorInfo chosen_info{};
    bool has_chosen = false;

    if (monitors.size() >= 2) {
        int chosen_idx = -1;
        if (!preferred_device_name.empty()) {
            for (size_t i = 0; i < monitors.size(); ++i) {
                if (monitors[i].device_name == preferred_device_name) {
                    chosen_idx = static_cast<int>(i);
                    break;
                }
            }
        }
        if (chosen_idx < 0) {
            if (target_monitor_index >= 0 &&
                target_monitor_index < static_cast<int>(monitors.size())) {
                chosen_idx = target_monitor_index;
            } else {
                // Saved index drifted: safely pick the first non-primary monitor.
                for (size_t i = 0; i < monitors.size(); ++i) {
                    if (!monitors[i].is_primary) {
                        chosen_idx = static_cast<int>(i);
                        break;
                    }
                }
                if (chosen_idx < 0) {
                    chosen_idx = 0;
                }
            }
        }

        chosen_info = monitors[static_cast<size_t>(chosen_idx)];
        has_chosen = true;
        active_monitor_index_ = chosen_idx;
        active_monitor_label_ =
            "Monitor " + std::to_string(chosen_idx + 1) + " (" +
            std::to_string(chosen_info.width) + "x" +
            std::to_string(chosen_info.height) + ")";

        if (borderless_fullscreen) {
            win_x = chosen_info.x;
            win_y = chosen_info.y;
            win_w = chosen_info.width;
            win_h = chosen_info.height;
            use_borderless_extend = true;
        } else {
            win_w = std::max(800, (chosen_info.width * 82) / 100);
            win_h = std::max(450, (chosen_info.height * 82) / 100);
            win_x = chosen_info.x + (chosen_info.width - win_w) / 2;
            win_y = chosen_info.y + (chosen_info.height - win_h) / 2;
            use_borderless_extend = false;
        }
        window_title = "Replaylark Presenter - " + active_monitor_label_;
    } else if (monitors.size() == 1) {
        chosen_info = monitors[0];
        has_chosen = true;
        is_single_preview = true;
        active_monitor_index_ = 0;
        active_monitor_label_ = "Preview Presenter (1 Monitor)";

        win_w = std::min(960, std::max(640, chosen_info.width - 180));
        win_h = std::min(540, std::max(360, chosen_info.height - 180));
        win_x = chosen_info.x + (chosen_info.width - win_w) / 2;
        win_y = chosen_info.y + (chosen_info.height - win_h) / 2;
        use_borderless_extend = false;
        window_title = "Replaylark Presenter (Preview - ESC to close)";
    } else {
        is_single_preview = true;
        active_monitor_index_ = 0;
        active_monitor_label_ = "Preview Presenter";
        window_title = "Replaylark Presenter (Preview - ESC to close)";
    }

    // Preserve headless/hidden behavior during automated --smoke-ui verification.
    const bool main_visible = (glfwGetWindowAttrib(shared_main_window, GLFW_VISIBLE) != GLFW_FALSE);

    glfwDefaultWindowHints();
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_VISIBLE, main_visible ? GLFW_TRUE : GLFW_FALSE);
    glfwWindowHint(GLFW_DECORATED, use_borderless_extend ? GLFW_FALSE : GLFW_TRUE);
    glfwWindowHint(GLFW_RESIZABLE, use_borderless_extend ? GLFW_FALSE : GLFW_TRUE);
    glfwWindowHint(GLFW_AUTO_ICONIFY, GLFW_FALSE);
    glfwWindowHint(GLFW_FLOATING, (use_borderless_extend || is_single_preview) ? GLFW_TRUE : GLFW_FALSE);
    glfwWindowHint(GLFW_FOCUSED, is_single_preview ? GLFW_TRUE : GLFW_FALSE);

    presenter_window_ = glfwCreateWindow(
        win_w,
        win_h,
        window_title.c_str(),
        nullptr,
        shared_main_window
    );
    glfwDefaultWindowHints();

    if (presenter_window_ == nullptr) {
        return Result<void>::failure(
            ErrorCode::HardwareError,
            "Failed to create shared-context Dual-Screen Presenter window"
        );
    }

    target_monitor_ = has_chosen ? findMatchingGlfwMonitor(chosen_info) : nullptr;
    borderless_extend_mode_ = use_borderless_extend;
    single_monitor_preview_ = is_single_preview;
    frame_counter_ = 0;

    // Position and raise explicitly via Win32 SetWindowPos so mixed-DPI monitors and
    // borderless fullscreen spanning Monitor 2 always appear reliably above the taskbar.
    if (main_visible) {
        HWND hwnd = glfwGetWin32Window(presenter_window_);
        if (hwnd != nullptr) {
            if (use_borderless_extend) {
                LONG_PTR style = ::GetWindowLongPtrW(hwnd, GWL_STYLE);
                style &= ~(WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU);
                style |= WS_POPUP;
                ::SetWindowLongPtrW(hwnd, GWL_STYLE, style);
                ::SetWindowPos(
                    hwnd,
                    HWND_TOPMOST,
                    win_x,
                    win_y,
                    win_w,
                    win_h,
                    SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_NOACTIVATE
                );
            } else {
                ::SetWindowPos(
                    hwnd,
                    is_single_preview ? HWND_TOPMOST : HWND_TOP,
                    win_x,
                    win_y,
                    win_w,
                    win_h,
                    SWP_SHOWWINDOW | (is_single_preview ? 0u : SWP_NOACTIVATE)
                );
            }
        } else {
            glfwSetWindowPos(presenter_window_, win_x, win_y);
            glfwShowWindow(presenter_window_);
        }
    } else {
        glfwSetWindowPos(presenter_window_, win_x, win_y);
    }

    GLFWwindow* prev_ctx = glfwGetCurrentContext();
    glfwMakeContextCurrent(presenter_window_);
    glfwSwapInterval(0); // Avoid double-vsync stalling the main editor frame loop.

    const bool pipe_ok = initBlitPipeline();
    glfwMakeContextCurrent(prev_ctx);

    if (!pipe_ok) {
        close();
        return Result<void>::failure(
            ErrorCode::HardwareError,
            "Failed to initialize Dual-Screen Presenter blit shader"
        );
    }

    active_instance_.store(this, std::memory_order_release);
    glfwSetMonitorCallback(&DualScreenPresenter::onMonitorEvent);
    return Result<void>::success();
}

bool DualScreenPresenter::initBlitPipeline() {
    GLuint vs = compileShader(GL_VERTEX_SHADER, kBlitVertSrc);
    GLuint fs = compileShader(GL_FRAGMENT_SHADER, kBlitFragSrc);
    if (vs == 0 || fs == 0) {
        if (vs != 0) glDeleteShader(vs);
        if (fs != 0) glDeleteShader(fs);
        return false;
    }

    blit_program_ = glCreateProgram();
    glAttachShader(blit_program_, vs);
    glAttachShader(blit_program_, fs);
    glLinkProgram(blit_program_);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint linked = GL_FALSE;
    glGetProgramiv(blit_program_, GL_LINK_STATUS, &linked);
    if (linked != GL_TRUE) {
        glDeleteProgram(blit_program_);
        blit_program_ = 0;
        return false;
    }

    loc_tex_ = glGetUniformLocation(blit_program_, "uTex");
    loc_has_tex_ = glGetUniformLocation(blit_program_, "uHasTex");
    loc_resolution_ = glGetUniformLocation(blit_program_, "uResolution");
    glGenVertexArrays(1, &blit_vao_);
    return blit_vao_ != 0;
}

void DualScreenPresenter::releaseBlitPipeline() noexcept {
    if (blit_vao_ != 0) {
        glDeleteVertexArrays(1, &blit_vao_);
        blit_vao_ = 0;
    }
    if (blit_program_ != 0) {
        glDeleteProgram(blit_program_);
        blit_program_ = 0;
    }
    loc_tex_ = -1;
    loc_has_tex_ = -1;
    loc_resolution_ = -1;
}

void DualScreenPresenter::presentFrame(GLuint compositor_output_tex, int tex_width, int tex_height) {
    if (presenter_window_ == nullptr) {
        return;
    }

    // Periodically check for monitor disconnect on extend mode if callback was missed.
    ++frame_counter_;
    if (borderless_extend_mode_ && (frame_counter_ % 60 == 0)) {
        const auto cur_monitors = enumerateMonitors();
        if (cur_monitors.size() < opened_monitor_count_ && cur_monitors.size() < 2) {
            hot_unplugged_.store(true, std::memory_order_release);
        }
    }

    // Cleanly close on HDMI/DP monitor hot-unplug, ESC key in presenter window, or user close request.
    if (hot_unplugged_.load(std::memory_order_acquire) ||
        glfwWindowShouldClose(presenter_window_) != 0 ||
        glfwGetKey(presenter_window_, GLFW_KEY_ESCAPE) == GLFW_PRESS) {
        close();
        return;
    }

    GLFWwindow* prev_ctx = glfwGetCurrentContext();
    glfwMakeContextCurrent(presenter_window_);

    int fb_w = 0;
    int fb_h = 0;
    glfwGetFramebufferSize(presenter_window_, &fb_w, &fb_h);
    if (fb_w <= 0 || fb_h <= 0) {
        glfwMakeContextCurrent(prev_ctx);
        return;
    }

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glViewport(0, 0, fb_w, fb_h);
    glClearColor(0.03f, 0.04f, 0.06f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    if (blit_program_ != 0 && blit_vao_ != 0) {
        const bool has_valid_tex = (compositor_output_tex != 0 && tex_width > 0 && tex_height > 0);
        if (has_valid_tex) {
            const float src_aspect = static_cast<float>(tex_width) / static_cast<float>(tex_height);
            const float dst_aspect = static_cast<float>(fb_w) / static_cast<float>(fb_h);

            int vp_w = fb_w;
            int vp_h = fb_h;
            if (dst_aspect > src_aspect) {
                vp_w = static_cast<int>(std::lround(static_cast<float>(fb_h) * src_aspect));
            } else {
                vp_h = static_cast<int>(std::lround(static_cast<float>(fb_w) / src_aspect));
            }
            const int vp_x = (fb_w - vp_w) / 2;
            const int vp_y = (fb_h - vp_h) / 2;
            glViewport(vp_x, vp_y, vp_w, vp_h);
        }

        glUseProgram(blit_program_);
        if (loc_has_tex_ >= 0) {
            glUniform1i(loc_has_tex_, has_valid_tex ? 1 : 0);
        }
        if (loc_resolution_ >= 0) {
            glUniform2f(loc_resolution_, static_cast<float>(fb_w), static_cast<float>(fb_h));
        }
        if (has_valid_tex) {
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, compositor_output_tex);
            if (loc_tex_ >= 0) {
                glUniform1i(loc_tex_, 0);
            }
        }
        glBindVertexArray(blit_vao_);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glBindVertexArray(0);
        if (has_valid_tex) {
            glBindTexture(GL_TEXTURE_2D, 0);
        }
        glUseProgram(0);
    }

    glfwSwapBuffers(presenter_window_);
    glfwMakeContextCurrent(prev_ctx);
}

void DualScreenPresenter::close() noexcept {
    DualScreenPresenter* expected = this;
    if (active_instance_.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel)) {
        glfwSetMonitorCallback(nullptr);
    }

    if (presenter_window_ != nullptr) {
        GLFWwindow* prev_ctx = glfwGetCurrentContext();
        glfwMakeContextCurrent(presenter_window_);
        releaseBlitPipeline();
        glfwMakeContextCurrent(prev_ctx == presenter_window_ ? shared_main_window_ : prev_ctx);
        glfwDestroyWindow(presenter_window_);
        presenter_window_ = nullptr;
    }

    target_monitor_ = nullptr;
    borderless_extend_mode_ = false;
    single_monitor_preview_ = false;
    active_monitor_index_ = -1;
    active_monitor_label_.clear();
    opened_monitor_count_ = 0;
}

} // namespace replaylark::render
