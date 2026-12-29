#include "render/DualScreenPresenter.hpp"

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

constexpr const char* kBlitFragSrc = R"(#version 330 core
in vec2 vUv;
out vec4 fragColor;
uniform sampler2D uTex;
void main() {
    fragColor = texture(uTex, vUv);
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

} // namespace

std::vector<DisplayMonitorInfo> DualScreenPresenter::enumerateMonitors() {
    std::vector<DisplayMonitorInfo> result;
    int count = 0;
    GLFWmonitor** monitors = glfwGetMonitors(&count);
    GLFWmonitor* primary = glfwGetPrimaryMonitor();
    if (monitors == nullptr || count <= 0) {
        return result;
    }

    result.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
        DisplayMonitorInfo info;
        info.index = i;
        const char* name = glfwGetMonitorName(monitors[i]);
        info.name = name != nullptr ? name : ("Display " + std::to_string(i + 1));
        glfwGetMonitorPos(monitors[i], &info.x, &info.y);
        const GLFWvidmode* mode = glfwGetVideoMode(monitors[i]);
        if (mode != nullptr) {
            info.width = mode->width;
            info.height = mode->height;
        }
        info.is_primary = (monitors[i] == primary);
        result.push_back(std::move(info));
    }
    return result;
}

void DualScreenPresenter::onMonitorEvent(GLFWmonitor* monitor, int event) {
    if (event != GLFW_DISCONNECTED) {
        return;
    }
    DualScreenPresenter* inst = active_instance_.load(std::memory_order_acquire);
    if (inst != nullptr && inst->target_monitor_ != nullptr && inst->target_monitor_ == monitor) {
        inst->hot_unplugged_.store(true, std::memory_order_release);
    }
}

Result<void> DualScreenPresenter::open(GLFWwindow* shared_main_window, int target_monitor_index) {
    if (shared_main_window == nullptr) {
        return Result<void>::failure(
            ErrorCode::InvalidArgument,
            "DualScreenPresenter requires a valid shared main GLFWwindow"
        );
    }

    close();
    shared_main_window_ = shared_main_window;
    hot_unplugged_.store(false, std::memory_order_release);

    int monitor_count = 0;
    GLFWmonitor** monitors = glfwGetMonitors(&monitor_count);

    int win_x = 100;
    int win_y = 100;
    int win_w = 1280;
    int win_h = 720;
    bool use_borderless_extend = false;
    GLFWmonitor* chosen_monitor = nullptr;

    if (monitors != nullptr && monitor_count >= 2) {
        const int clamped_idx = std::clamp(target_monitor_index, 0, monitor_count - 1);
        chosen_monitor = monitors[clamped_idx];
        const GLFWvidmode* mode = glfwGetVideoMode(chosen_monitor);
        if (mode != nullptr) {
            glfwGetMonitorPos(chosen_monitor, &win_x, &win_y);
            win_w = mode->width;
            win_h = mode->height;
            use_borderless_extend = true;
        }
    } else if (monitors != nullptr && monitor_count == 1) {
        chosen_monitor = monitors[0];
        const GLFWvidmode* mode = glfwGetVideoMode(chosen_monitor);
        if (mode != nullptr) {
            int mx = 0, my = 0;
            glfwGetMonitorPos(chosen_monitor, &mx, &my);
            win_w = std::min(1280, std::max(640, mode->width - 160));
            win_h = std::min(720, std::max(360, mode->height - 160));
            win_x = mx + (mode->width - win_w) / 2;
            win_y = my + (mode->height - win_h) / 2;
        }
    }

    glfwDefaultWindowHints();
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_DECORATED, use_borderless_extend ? GLFW_FALSE : GLFW_TRUE);
    glfwWindowHint(GLFW_RESIZABLE, use_borderless_extend ? GLFW_FALSE : GLFW_TRUE);
    glfwWindowHint(GLFW_AUTO_ICONIFY, GLFW_FALSE);
    glfwWindowHint(GLFW_FOCUSED, GLFW_FALSE);

    presenter_window_ = glfwCreateWindow(
        win_w,
        win_h,
        "Replaylark Presenter",
        nullptr,
        shared_main_window
    );
    if (presenter_window_ == nullptr) {
        return Result<void>::failure(
            ErrorCode::HardwareError,
            "Failed to create shared-context Dual-Screen Presenter window"
        );
    }

    glfwSetWindowPos(presenter_window_, win_x, win_y);
    target_monitor_ = chosen_monitor;
    borderless_extend_mode_ = use_borderless_extend;

    GLFWwindow* prev_ctx = glfwGetCurrentContext();
    glfwMakeContextCurrent(presenter_window_);
    glfwSwapInterval(1);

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
}

void DualScreenPresenter::presentFrame(GLuint compositor_output_tex, int tex_width, int tex_height) {
    if (presenter_window_ == nullptr) {
        return;
    }

    // Audit Gate A5: Cleanly close on HDMI/DP monitor hot-unplug or user close request.
    if (hot_unplugged_.load(std::memory_order_acquire) ||
        glfwWindowShouldClose(presenter_window_) != 0) {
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
    glViewport(0, 0, fb_w, fb_h);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    if (compositor_output_tex != 0 && tex_width > 0 && tex_height > 0 && blit_program_ != 0) {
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
        glUseProgram(blit_program_);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, compositor_output_tex);
        if (loc_tex_ >= 0) {
            glUniform1i(loc_tex_, 0);
        }
        glBindVertexArray(blit_vao_);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glBindVertexArray(0);
        glBindTexture(GL_TEXTURE_2D, 0);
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
}

} // namespace replaylark::render
