#include "ui/ViewportCanvas.hpp"
#include "ui/IconsLucide.hpp"

#include "core/Logger.hpp"
#include "core/PortablePaths.hpp"
#include "telestration/objects/ArrowPathObject.hpp"
#include "telestration/objects/TextCalloutObject.hpp"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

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

void configureLinearClampTexture(GLuint tex_id) {
    glBindTexture(GL_TEXTURE_2D, tex_id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

} // namespace

ViewportCanvas::~ViewportCanvas() {
    shutdown();
}

Result<void> ViewportCanvas::initialize(ShaderLibrary& shaders) {
    shutdown();

    auto shader_res = shaders.getOrLoad(
        "video_yuv_to_rgb",
        "video_yuv_to_rgb.vert",
        "video_yuv_to_rgb.frag"
    );
    if (!shader_res.ok()) {
        return Result<void>::failure(shader_res.error().code, shader_res.error().message);
    }
    yuv_shader_ = shader_res.value();

    glGenVertexArrays(1, &quad_vao_);
    glGenBuffers(2, pbo_y_.data());
    glGenBuffers(2, pbo_u_.data());
    glGenBuffers(2, pbo_v_.data());

    // Initialize a minimal default RGBA FBO immediately so startup & --smoke-ui validate FBO health.
    auto fbo_res = ensureRgbaFbo(64, 64);
    if (!fbo_res.ok()) {
        shutdown();
        return fbo_res;
    }

    const auto comp_res = compositor_.initialize(shaders);
    if (!comp_res.ok()) {
        Logger::warn("ViewportCanvas: FrameCompositor init warning: {}", comp_res.error().message);
    }

    (void)audio_engine_.initialize();
    initialized_ = true;
    return Result<void>::success();
}

void ViewportCanvas::releaseVideoGlResources() noexcept {
    if (tex_y_ != 0) {
        glDeleteTextures(1, &tex_y_);
        tex_y_ = 0;
    }
    if (tex_u_ != 0) {
        glDeleteTextures(1, &tex_u_);
        tex_u_ = 0;
    }
    if (tex_v_ != 0) {
        glDeleteTextures(1, &tex_v_);
        tex_v_ = 0;
    }
    yuv_tex_w_ = 0;
    yuv_tex_h_ = 0;
    uploaded_frame_index_ = -1;
}

void ViewportCanvas::shutdown() noexcept {
    closeVideo();
    audio_engine_.shutdown();
    compositor_.shutdown();

    releaseVideoGlResources();

    if (rgba_tex_ != 0) {
        glDeleteTextures(1, &rgba_tex_);
        rgba_tex_ = 0;
    }
    if (fbo_ != 0) {
        glDeleteFramebuffers(1, &fbo_);
        fbo_ = 0;
    }
    fbo_w_ = 0;
    fbo_h_ = 0;

    if (pbo_y_[0] != 0 || pbo_y_[1] != 0) {
        glDeleteBuffers(2, pbo_y_.data());
        pbo_y_ = {0, 0};
    }
    if (pbo_u_[0] != 0 || pbo_u_[1] != 0) {
        glDeleteBuffers(2, pbo_u_.data());
        pbo_u_ = {0, 0};
    }
    if (pbo_v_[0] != 0 || pbo_v_[1] != 0) {
        glDeleteBuffers(2, pbo_v_.data());
        pbo_v_ = {0, 0};
    }
    if (quad_vao_ != 0) {
        glDeleteVertexArrays(1, &quad_vao_);
        quad_vao_ = 0;
    }

    override_tex_.reset();
    has_override_frame_ = false;
    yuv_shader_ = nullptr;
    initialized_ = false;
}

Result<void> ViewportCanvas::ensureRgbaFbo(int width, int height) {
    if (width <= 0 || height <= 0) {
        return Result<void>::failure(ErrorCode::InvalidArgument, "Invalid FBO dimensions");
    }
    if (fbo_ != 0 && rgba_tex_ != 0 && fbo_w_ == width && fbo_h_ == height) {
        return Result<void>::success();
    }

    if (rgba_tex_ == 0) {
        glGenTextures(1, &rgba_tex_);
    }
    configureLinearClampTexture(rgba_tex_);
    glTexImage2D(
        GL_TEXTURE_2D,
        0,
        GL_RGBA8,
        width,
        height,
        0,
        GL_RGBA,
        GL_UNSIGNED_BYTE,
        nullptr
    );
    glBindTexture(GL_TEXTURE_2D, 0);

    if (fbo_ == 0) {
        glGenFramebuffers(1, &fbo_);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, rgba_tex_, 0);

    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    if (status != GL_FRAMEBUFFER_COMPLETE) {
        Logger::error("ViewportCanvas: RGBA FBO incomplete (status=0x{:x})", static_cast<unsigned int>(status));
        return Result<void>::failure(ErrorCode::HardwareError, "RGBA FBO is incomplete");
    }

    fbo_w_ = width;
    fbo_h_ = height;
    return Result<void>::success();
}

void ViewportCanvas::ensureYuvTextures(int width, int height, media::VideoPixelFormat fmt) {
    if (tex_y_ != 0 && yuv_tex_w_ == width && yuv_tex_h_ == height && yuv_tex_fmt_ == fmt) {
        return;
    }

    const int chroma_w = (width + 1) / 2;
    const int chroma_h = (height + 1) / 2;

    if (tex_y_ == 0) glGenTextures(1, &tex_y_);
    if (tex_u_ == 0) glGenTextures(1, &tex_u_);
    if (tex_v_ == 0) glGenTextures(1, &tex_v_);

    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

    configureLinearClampTexture(tex_y_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, width, height, 0, GL_RED, GL_UNSIGNED_BYTE, nullptr);

    configureLinearClampTexture(tex_u_);
    if (fmt == media::VideoPixelFormat::NV12) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RG8, chroma_w, chroma_h, 0, GL_RG, GL_UNSIGNED_BYTE, nullptr);
    } else {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, chroma_w, chroma_h, 0, GL_RED, GL_UNSIGNED_BYTE, nullptr);
    }

    configureLinearClampTexture(tex_v_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, chroma_w, chroma_h, 0, GL_RED, GL_UNSIGNED_BYTE, nullptr);

    glBindTexture(GL_TEXTURE_2D, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);

    yuv_tex_w_ = width;
    yuv_tex_h_ = height;
    yuv_tex_fmt_ = fmt;
}

void ViewportCanvas::uploadPlaneWithPbo(
    GLuint tex_id,
    GLuint pbo_id,
    int width,
    int height,
    GLenum format,
    const uint8_t* data,
    size_t byte_size
) {
    if (data == nullptr || byte_size == 0 || width <= 0 || height <= 0) {
        return;
    }

    glBindTexture(GL_TEXTURE_2D, tex_id);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo_id);
    // Orphan previous buffer storage to prevent driver pipeline stalls.
    glBufferData(GL_PIXEL_UNPACK_BUFFER, static_cast<GLsizeiptr>(byte_size), nullptr, GL_STREAM_DRAW);
    glBufferSubData(GL_PIXEL_UNPACK_BUFFER, 0, static_cast<GLsizeiptr>(byte_size), data);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, format, GL_UNSIGNED_BYTE, nullptr);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
}

void ViewportCanvas::uploadAndConvertFrame(const media::DecodedVideoFrame& frame) {
    if (!initialized_ || yuv_shader_ == nullptr || !yuv_shader_->valid()) {
        return;
    }
    if (frame.width <= 0 || frame.height <= 0 || frame.plane_y.empty()) {
        return;
    }
    if (uploaded_frame_index_ == frame.frame_index &&
        fbo_w_ == frame.width &&
        fbo_h_ == frame.height) {
        return;
    }

    if (!ensureRgbaFbo(frame.width, frame.height).ok()) {
        return;
    }
    ensureYuvTextures(frame.width, frame.height, frame.pixel_format);

    const int chroma_w = (frame.width + 1) / 2;
    const int chroma_h = (frame.height + 1) / 2;
    const size_t slot = pbo_index_;
    pbo_index_ = (pbo_index_ + 1) % 2;

    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

    uploadPlaneWithPbo(
        tex_y_,
        pbo_y_[slot],
        frame.width,
        frame.height,
        GL_RED,
        frame.plane_y.data(),
        frame.plane_y.size()
    );

    if (frame.pixel_format == media::VideoPixelFormat::NV12) {
        uploadPlaneWithPbo(
            tex_u_,
            pbo_u_[slot],
            chroma_w,
            chroma_h,
            GL_RG,
            frame.plane_u.data(),
            frame.plane_u.size()
        );
    } else {
        uploadPlaneWithPbo(
            tex_u_,
            pbo_u_[slot],
            chroma_w,
            chroma_h,
            GL_RED,
            frame.plane_u.data(),
            frame.plane_u.size()
        );
        uploadPlaneWithPbo(
            tex_v_,
            pbo_v_[slot],
            chroma_w,
            chroma_h,
            GL_RED,
            frame.plane_v.data(),
            frame.plane_v.size()
        );
    }

    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);

    // Save previous viewport / FBO state and render YUV -> RGBA into offscreen FBO.
    GLint prev_viewport[4] = {};
    glGetIntegerv(GL_VIEWPORT, prev_viewport);

    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glViewport(0, 0, frame.width, frame.height);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);

    yuv_shader_->use();
    yuv_shader_->setInt("uTexY", 0);
    yuv_shader_->setInt("uTexU", 1);
    yuv_shader_->setInt("uTexV", 2);
    yuv_shader_->setInt(
        "uPixelFormat",
        (frame.pixel_format == media::VideoPixelFormat::NV12) ? 0 : 1
    );
    yuv_shader_->setInt("uColorSpace", frame.bt709 ? 1 : 0);
    yuv_shader_->setInt("uFullRange", frame.full_range ? 1 : 0);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex_y_);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, tex_u_);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, tex_v_);

    glBindVertexArray(quad_vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);

    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glUseProgram(0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(prev_viewport[0], prev_viewport[1], prev_viewport[2], prev_viewport[3]);

    uploaded_frame_index_ = frame.frame_index;
}

Result<void> ViewportCanvas::openVideo(
    const std::filesystem::path& path,
    const HardwareCapabilities& hw,
    const StudioSettings& settings,
    const std::filesystem::path& cache_root
) {
    closeVideo();
    last_error_.clear();

    const size_t ring_frames = static_cast<size_t>(
        std::clamp(settings.ring_buffer_frames, 12, 32)
    );
    auto v_res = video_decoder_.open(path, hw, settings.decode_backend, ring_frames);
    if (!v_res.ok()) {
        last_error_ = v_res.error().message;
        Logger::error("ViewportCanvas::openVideo failed: {}", last_error_);
        return v_res;
    }

    auto a_res = audio_engine_.openMedia(path);
    if (!a_res.ok()) {
        Logger::warn("ViewportCanvas: audio open warning: {}", a_res.error().message);
    }

    original_source_path_ = path;
    loaded_path_ = path;
    using_proxy_ = false;
    duration_ms_ = std::max<TimecodeMs>(
        video_decoder_.mediaInfo().duration_ms,
        video_decoder_.packetIndex().durationMs()
    );
    current_time_ms_ = 0;
    playback_rate_ = 1.0;
    audio_engine_.setRate(1.0);
    audio_engine_.seekToTimeMs(0);

    auto f0 = video_decoder_.seekToFrame(0);
    if (f0.ok() && f0.value()) {
        current_frame_ = f0.value();
        current_time_ms_ = current_frame_->time_ms;
        uploadAndConvertFrame(*current_frame_);
    }

    // Trigger background 720p Smart Proxy and 160x90 thumbnail strip when cache_root is provided.
    if (!cache_root.empty()) {
        const std::string policy = settings.auto_proxy_enabled
            ? settings.auto_proxy_policy
            : std::string("never");
        if (media::ProxyGenerator::shouldAutoProxy(video_decoder_.mediaInfo(), hw, policy)) {
            (void)proxy_gen_.startProxyBuild(
                original_source_path_,
                cache_root,
                hw,
                settings.encode_backend,
                settings.max_cache_gb
            );
        }

        std::vector<TimecodeMs> thumb_times = {0};
        if (duration_ms_ > 500) {
            thumb_times.push_back(duration_ms_ / 2);
            thumb_times.push_back(std::max<TimecodeMs>(0, duration_ms_ - 100));
        }
        thumb_gen_.requestThumbnails(original_source_path_, cache_root, thumb_times);
    }

    Logger::info(
        "ViewportCanvas: opened '{}' ({}x{}, {}, backend={}, audio={})",
        PortablePaths::wideToUtf8(path.filename().wstring()),
        video_decoder_.mediaInfo().width,
        video_decoder_.mediaInfo().height,
        video_decoder_.mediaInfo().video_codec,
        video_decoder_.activeDecoderLabel(),
        audio_engine_.hasAudio() ? "yes" : "no"
    );
    return Result<void>::success();
}

void ViewportCanvas::setOverrideFrameRgba(const uint8_t* rgba, int width, int height) {
    if (rgba == nullptr || width <= 0 || height <= 0) {
        clearOverrideFrame();
        return;
    }
    if (!override_tex_.valid() || override_tex_.width() != width || override_tex_.height() != height) {
        GLuint id = 0;
        glGenTextures(1, &id);
        override_tex_.assign(id, width, height);
        configureLinearClampTexture(override_tex_.id());
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    } else {
        glBindTexture(GL_TEXTURE_2D, override_tex_.id());
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    has_override_frame_ = true;
}

void ViewportCanvas::clearOverrideFrame() noexcept {
    has_override_frame_ = false;
}

void ViewportCanvas::closeVideo() {
    clearOverrideFrame();
    proxy_gen_.reset();
    thumb_gen_.cancel();
    strip_thumb_textures_.clear();
    audio_engine_.closeMedia();
    video_decoder_.close();
    current_frame_.reset();
    original_source_path_.clear();
    loaded_path_.clear();
    using_proxy_ = false;
    current_time_ms_ = 0;
    duration_ms_ = 0;
    uploaded_frame_index_ = -1;
    is_scrubbing_ = false;
    was_playing_before_scrub_ = false;
}

Result<void> ViewportCanvas::toggleProxyPlayback(
    const HardwareCapabilities& hw,
    const StudioSettings& settings
) {
    if (!hasVideo() || original_source_path_.empty()) {
        return Result<void>::failure(ErrorCode::InvalidArgument, "No active video to toggle proxy");
    }

    const media::ProxyProgress st = proxy_gen_.status();
    const std::filesystem::path target_path = using_proxy_
        ? original_source_path_
        : st.proxy_path;

    if (!using_proxy_ && (st.status != media::ProxyStatus::Ready || target_path.empty())) {
        return Result<void>::failure(ErrorCode::NotFound, "720p proxy is not ready yet");
    }

    const bool was_playing = isPlaying();
    const TimecodeMs preserve_ms = current_time_ms_;
    if (was_playing) {
        pause();
    }

    const size_t ring_frames = static_cast<size_t>(
        std::clamp(settings.ring_buffer_frames, 12, 32)
    );
    auto open_res = video_decoder_.open(target_path, hw, settings.decode_backend, ring_frames);
    if (!open_res.ok()) {
        // Recover cleanly back to previous source if switch fails.
        (void)video_decoder_.open(loaded_path_, hw, settings.decode_backend, ring_frames);
        return open_res;
    }

    loaded_path_ = target_path;
    using_proxy_ = !using_proxy_;
    uploaded_frame_index_ = -1;

    auto seek_res = video_decoder_.seekToTimeMs(preserve_ms);
    if (seek_res.ok() && seek_res.value()) {
        current_frame_ = seek_res.value();
        current_time_ms_ = preserve_ms;
        uploadAndConvertFrame(*current_frame_);
    }

    audio_engine_.seekToTimeMs(preserve_ms);
    if (was_playing) {
        play();
    }

    Logger::info("ViewportCanvas: switched playback to {} at {} ms",
                 using_proxy_ ? "Proxy 720p" : "Original Source",
                 preserve_ms);
    return Result<void>::success();
}

void ViewportCanvas::applyHardwareSettings(const StudioSettings& settings) {
    video_decoder_.setRingBufferFrames(
        static_cast<size_t>(std::clamp(settings.ring_buffer_frames, 12, 32))
    );
}

std::string ViewportCanvas::proxyStatusText() const {
    const media::ProxyProgress st = proxy_gen_.status();
    switch (st.status) {
        case media::ProxyStatus::None:
            return "Proxy: Idle";
        case media::ProxyStatus::Queued:
            return "Proxy: Queued";
        case media::ProxyStatus::Building: {
            char buf[48] = {};
            std::snprintf(buf, sizeof(buf), "Proxy: %d%%", static_cast<int>(st.progress * 100.0f));
            return std::string(buf);
        }
        case media::ProxyStatus::Ready:
            return using_proxy_ ? "Proxy 720p (Active)" : "Use Proxy (720p)";
        case media::ProxyStatus::Failed:
            return "Proxy: Failed";
    }
    return "Proxy: Idle";
}

bool ViewportCanvas::canToggleProxy() const {
    return hasVideo() && proxy_gen_.status().status == media::ProxyStatus::Ready;
}

std::filesystem::path ViewportCanvas::activeProxyPath() const {
    const media::ProxyProgress st = proxy_gen_.status();
    return (st.status == media::ProxyStatus::Ready || st.status == media::ProxyStatus::Building)
        ? st.proxy_path
        : std::filesystem::path{};
}

void ViewportCanvas::togglePlayPause() {
    if (!hasVideo() && !hasOverrideFrame()) {
        return;
    }
    if (isPlaying()) {
        pause();
    } else {
        play();
    }
}

void ViewportCanvas::play() {
    if (!hasVideo() && !hasOverrideFrame()) {
        return;
    }
    if (duration_ms_ > 0 && current_time_ms_ >= duration_ms_ - 20) {
        seekToTimeMs(0);
    }
    audio_engine_.setRate(playback_rate_);
    audio_engine_.play();
}

void ViewportCanvas::pause() {
    audio_engine_.pause();
    if (hasVideo()) {
        current_time_ms_ = std::clamp<TimecodeMs>(audio_engine_.currentAudioTimeMs(), 0, duration_ms_);
    }
}

void ViewportCanvas::stepFrame(int64_t delta) {
    if (!hasVideo() && !hasOverrideFrame()) {
        return;
    }
    pause();
    auto res = video_decoder_.stepFrame(delta);
    if (res.ok() && res.value()) {
        current_frame_ = res.value();
        current_time_ms_ = current_frame_->time_ms;
        audio_engine_.seekToTimeMs(current_time_ms_);
        uploadAndConvertFrame(*current_frame_);
    }
}

void ViewportCanvas::jumpSeconds(double delta_sec) {
    if (!hasVideo() && !hasOverrideFrame()) {
        return;
    }
    const TimecodeMs target = std::clamp<TimecodeMs>(
        current_time_ms_ + static_cast<TimecodeMs>(delta_sec * 1000.0),
        0,
        duration_ms_
    );
    seekToTimeMs(target);
}

void ViewportCanvas::seekToTimeMs(TimecodeMs ms) {
    if (!hasVideo() && !hasOverrideFrame()) {
        return;
    }
    const TimecodeMs clamped = std::clamp<TimecodeMs>(ms, 0, duration_ms_);
    current_time_ms_ = clamped;
    audio_engine_.seekToTimeMs(clamped);
    auto res = video_decoder_.seekToTimeMs(clamped);
    if (res.ok() && res.value()) {
        current_frame_ = res.value();
        current_time_ms_ = current_frame_->time_ms;
        uploadAndConvertFrame(*current_frame_);
    }
}

void ViewportCanvas::setPlaybackRate(double rate) {
    playback_rate_ = std::clamp(rate, 0.25, 2.0);
    audio_engine_.setRate(playback_rate_);
}

void ViewportCanvas::handleKeyboardShortcuts() {
    if (!hasVideo() || ImGui::GetIO().WantTextInput) {
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Space, false)) {
        togglePlayPause();
    } else if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, true)) {
        stepFrame(-1);
    } else if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, true)) {
        stepFrame(1);
    } else if (ImGui::IsKeyPressed(ImGuiKey_J, false)) {
        jumpSeconds(-5.0);
    } else if (ImGui::IsKeyPressed(ImGuiKey_L, false)) {
        jumpSeconds(5.0);
    }
}

void ViewportCanvas::update(bool handle_shortcuts) {
    // Upload any newly extracted background thumbnails to OpenGL textures on the UI thread.
    auto ready_thumbs = thumb_gen_.popReadyThumbnails();
    for (const auto& t : ready_thumbs) {
        if (t.width > 0 && t.height > 0 && !t.rgba_pixels.empty()) {
            GLuint tid = 0;
            glGenTextures(1, &tid);
            if (tid != 0) {
                configureLinearClampTexture(tid);
                glTexImage2D(
                    GL_TEXTURE_2D,
                    0,
                    GL_RGBA8,
                    t.width,
                    t.height,
                    0,
                    GL_RGBA,
                    GL_UNSIGNED_BYTE,
                    t.rgba_pixels.data()
                );
                glBindTexture(GL_TEXTURE_2D, 0);
                GlTexture wrapped;
                wrapped.assign(tid, t.width, t.height);
                strip_thumb_textures_.push_back(std::move(wrapped));
            }
        }
    }

    if (!hasVideo() && !hasOverrideFrame()) {
        return;
    }

    if (handle_shortcuts) {
        handleKeyboardShortcuts();
    }

    if (isPlaying() && !is_scrubbing_) {
        const TimecodeMs master_ms = audio_engine_.currentAudioTimeMs();
        if (duration_ms_ > 0 && master_ms >= duration_ms_) {
            if (loop_playback_) {
                seekToTimeMs(0);
                audio_engine_.setRate(playback_rate_);
                audio_engine_.play();
                return;
            }
            pause();
            const int64_t last_idx = std::max<int64_t>(0, video_decoder_.totalFrames() - 1);
            auto last_f = video_decoder_.seekToFrame(last_idx);
            if (last_f.ok() && last_f.value()) {
                current_frame_ = last_f.value();
                current_time_ms_ = duration_ms_;
                uploadAndConvertFrame(*current_frame_);
            }
            return;
        }

        current_time_ms_ = std::clamp<TimecodeMs>(master_ms, 0, duration_ms_);
        const int64_t target_idx = video_decoder_.packetIndex().frameForTimeMs(current_time_ms_);
        if (target_idx >= 0 &&
            (!current_frame_ || target_idx != current_frame_->frame_index)) {
            auto f_res = video_decoder_.seekToFrame(target_idx);
            if (f_res.ok() && f_res.value()) {
                current_frame_ = f_res.value();
                uploadAndConvertFrame(*current_frame_);
            }
        }
    }
}

std::string ViewportCanvas::formatTimecodeFf(TimecodeMs ms, double fps) {
    if (ms < 0) {
        ms = 0;
    }
    const double safe_fps = (fps > 1.0 && fps <= 240.0) ? fps : 30.0;
    const int64_t total_sec = ms / 1000;
    const int64_t hours = total_sec / 3600;
    const int64_t minutes = (total_sec % 3600) / 60;
    const int64_t seconds = total_sec % 60;
    const int64_t rem_ms = ms % 1000;
    const int frames = static_cast<int>(std::floor((static_cast<double>(rem_ms) * safe_fps) / 1000.0));

    char buf[32] = {};
    std::snprintf(
        buf,
        sizeof(buf),
        "%02lld:%02lld:%02lld.%02d",
        static_cast<long long>(hours),
        static_cast<long long>(minutes),
        static_cast<long long>(seconds),
        frames
    );
    return std::string(buf);
}

std::string ViewportCanvas::formattedTimecode() const {
    const double fps = hasVideo() ? video_decoder_.mediaInfo().fps() : 30.0;
    if (duration_ms_ < 3600000) {
        // Compact MM:SS.ff / MM:SS.ff for clips and standard halves under 1 hour.
        auto fmtShort = [fps](TimecodeMs ms) -> std::string {
            if (ms < 0) ms = 0;
            const double safe_fps = (fps > 1.0 && fps <= 240.0) ? fps : 30.0;
            const int64_t total_sec = ms / 1000;
            const int64_t minutes = total_sec / 60;
            const int64_t seconds = total_sec % 60;
            const int64_t rem_ms = ms % 1000;
            const int frames = static_cast<int>(std::floor((static_cast<double>(rem_ms) * safe_fps) / 1000.0));
            char buf[32] = {};
            std::snprintf(
                buf,
                sizeof(buf),
                "%02lld:%02lld.%02d",
                static_cast<long long>(minutes),
                static_cast<long long>(seconds),
                frames
            );
            return std::string(buf);
        };
        return fmtShort(current_time_ms_) + " / " + fmtShort(duration_ms_);
    }
    return formatTimecodeFf(current_time_ms_, fps) + " / " + formatTimecodeFf(duration_ms_, fps);
}

std::string ViewportCanvas::activeDecoderLabel(const HardwareCapabilities& hw) const {
    if (hasVideo()) {
        return video_decoder_.activeDecoderLabel();
    }
    return hw.defaults.decoder_mode;
}

Result<bool> ViewportCanvas::captureCurrentFrameRgba(
    std::vector<uint8_t>& out_rgba,
    int& out_w,
    int& out_h
) const {
    if (!hasVideo() || fbo_ == 0 || fbo_w_ <= 0 || fbo_h_ <= 0) {
        return Result<bool>::success(false);
    }

    GLint prev_read_fbo = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prev_read_fbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo_);

    const size_t row_bytes = static_cast<size_t>(fbo_w_) * 4u;
    std::vector<uint8_t> raw(row_bytes * static_cast<size_t>(fbo_h_));
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, fbo_w_, fbo_h_, GL_RGBA, GL_UNSIGNED_BYTE, raw.data());
    glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(prev_read_fbo));

    // GL FBO matches the textured quad orientation (top-down from shader uv.y).
    out_rgba = std::move(raw);
    out_w = fbo_w_;
    out_h = fbo_h_;
    return Result<bool>::success(true);
}

void ViewportCanvas::render(
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    const std::function<void()>& on_open_video_requested,
    bool* show_lineup_overlay,
    TelestrationOverlayState* telestration
) {
    const ThemePalette& pal = theme.palette();
    const ImVec2 avail = ImGui::GetContentRegionAvail();

    if (!hasVideo() && !hasOverrideFrame()) {
        // Clean centered guidance card (Lucide film icon + 20 px SemiBold title + 13 px muted hint + 1-click CTA).
        const UiMetrics& m = theme.metrics();
        const ImVec2 cur = ImGui::GetCursorPos();
        const std::string title = i18n.tr("viewport.empty_title");
        const char* hint_key = (telestration != nullptr)
            ? "viewport.empty_hint_editor"
            : "viewport.empty_hint_tagging";
        const std::string hint = i18n.tr(hint_key);

        const float card_w = std::min(440.0f * theme.dpiScale(), std::max(260.0f, avail.x - m.sp_32 * 2.0f));
        const float err_h = last_error_.empty() ? 0.0f : (ImGui::GetTextLineHeight() + m.sp_12);
        const float card_h = std::round(210.0f * theme.dpiScale()) + err_h;
        const float card_x = cur.x + std::max(0.0f, (avail.x - card_w) * 0.5f);
        const float card_y = cur.y + std::max(m.sp_16, (avail.y - card_h) * 0.5f);

        ImGui::SetCursorPos(ImVec2(card_x, card_y));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_card);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.sp_24, m.sp_24));
        if (ImGui::BeginChild(
                "##ViewportEmptyCard",
                ImVec2(card_w, card_h),
                ImGuiChildFlags_Border,
                ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
            const float inner_w = ImGui::GetContentRegionAvail().x;
            const ImVec2 icon_sz = ImGui::CalcTextSize(icons::kFilm);
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (inner_w - icon_sz.x) * 0.5f));
            ImGui::TextColored(pal.accent, "%s", icons::kFilm);

            ImGui::Dummy(ImVec2(0.0f, m.sp_4));
            ImGui::PushFont(theme.fontEmptyTitle());
            const ImVec2 title_sz = ImGui::CalcTextSize(title.c_str());
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (inner_w - title_sz.x) * 0.5f));
            ImGui::TextColored(pal.text_primary, "%s", title.c_str());
            ImGui::PopFont();

            ImGui::Dummy(ImVec2(0.0f, m.sp_4));
            const ImVec2 hint_sz = ImGui::CalcTextSize(hint.c_str(), nullptr, false, inner_w);
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (inner_w - std::min(inner_w, hint_sz.x)) * 0.5f));
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner_w);
            ImGui::TextColored(pal.text_secondary, "%s", hint.c_str());
            ImGui::PopTextWrapPos();

            if (!last_error_.empty()) {
                ImGui::Dummy(ImVec2(0.0f, m.sp_8));
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextColored(pal.semantic_negative, "%s", last_error_.c_str());
                ImGui::PopTextWrapPos();
            }

            ImGui::Dummy(ImVec2(0.0f, m.sp_16));
            const float cta_w = std::min(std::round(240.0f * theme.dpiScale()), inner_w);
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (inner_w - cta_w) * 0.5f));
            const std::string open_btn = std::string(icons::kUpload) + "  " + i18n.tr("menus.file_import_video") + "##OpenMatchVideoBtn";
            if (Ui::PrimaryButton(open_btn.c_str(), theme, cta_w, m.cta_h)) {
                if (on_open_video_requested) {
                    on_open_video_requested();
                }
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("%s", i18n.tr("tooltips.viewport_import_video").c_str());
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
        return;
    }

    const float transport_h = std::max(
        std::round(76.0f * theme.dpiScale()),
        std::ceil(ImGui::GetFrameHeight() * 2.0f + 24.0f)
    );
    const float video_area_h = std::max(80.0f, avail.y - transport_h - 4.0f);

    // 1. Letterboxed 60 FPS GPU Video Canvas (95% neutral, zero color cast).
    ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.canvas);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    if (ImGui::BeginChild("##VideoFrameArea", ImVec2(avail.x, video_area_h), ImGuiChildFlags_None)) {
        const bool use_override = hasOverrideFrame();
        const int active_w = use_override ? override_tex_.width() : fbo_w_;
        const int active_h = use_override ? override_tex_.height() : fbo_h_;
        const ImVec2 area = ImGui::GetContentRegionAvail();
        const float src_w = static_cast<float>(std::max(1, active_w));
        const float src_h = static_cast<float>(std::max(1, active_h));
        const float src_aspect = src_w / src_h;
        const float area_aspect = area.x / std::max(1.0f, area.y);

        float draw_w = area.x;
        float draw_h = area.y;
        if (area_aspect > src_aspect) {
            draw_h = area.y;
            draw_w = draw_h * src_aspect;
        } else {
            draw_w = area.x;
            draw_h = draw_w / src_aspect;
        }

        const float pad_x = std::max(0.0f, (area.x - draw_w) * 0.5f);
        const float pad_y = std::max(0.0f, (area.y - draw_h) * 0.5f);
        ImGui::SetCursorPos(ImVec2(pad_x, pad_y));
        const ImVec2 img_screen_min = ImGui::GetCursorScreenPos();

        GLuint display_tex = use_override ? override_tex_.id() : rgba_tex_;
        if (!use_override &&
            telestration != nullptr &&
            telestration->scene_graph != nullptr &&
            compositor_.isInitialized() &&
            rgba_tex_ != 0 && fbo_w_ > 0 && fbo_h_ > 0) {
            CompositorVideoInput vid_in;
            vid_in.width = fbo_w_;
            vid_in.height = fbo_h_;
            vid_in.existing_rgb_tex = rgba_tex_;

            telestration::EvaluationContext eval_ctx;
            eval_ctx.scene_mode = telestration->scene_graph->scene().mode;
            eval_ctx.video_width = fbo_w_;
            eval_ctx.video_height = fbo_h_;
            const bool has_h = (telestration->has_homography != nullptr && *telestration->has_homography);
            eval_ctx.H_img_to_pitch = has_h ? telestration->H_img_to_pitch : nullptr;
            eval_ctx.H_pitch_to_img = has_h ? telestration->H_pitch_to_img : nullptr;
            eval_ctx.pitch = telestration->pitch_model;
            eval_ctx.unit_system = telestration->unit_system;
            eval_ctx.entity_foot_resolver = telestration->entity_foot_resolver;

            CompositorOptions opts;
            opts.turf_keying_enabled = telestration->scene_graph->scene().turf_key_enabled;
            opts.turf_params = telestration->scene_graph->scene().turf_params;

            const auto comp_res = compositor_.renderFrame(
                vid_in,
                telestration->scene_graph,
                current_time_ms_,
                eval_ctx,
                opts
            );
            if (comp_res.ok() && compositor_.outputTextureId() != 0) {
                display_tex = compositor_.outputTextureId();
            }
        }

        const ImTextureID tex_id = static_cast<ImTextureID>(static_cast<uintptr_t>(display_tex));
        ImGui::Image(tex_id, ImVec2(draw_w, draw_h), ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f));

        if (telestration != nullptr) {
            renderTelestrationOverlay(
                theme,
                i18n,
                img_screen_min,
                ImVec2(draw_w, draw_h),
                *telestration
            );
        } else if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
            togglePlayPause();
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    // 2. Transport Controls & Scrub Timeline Bar.
    ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.panel);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 6.0f));
    if (ImGui::BeginChild(
            "##TransportBar",
            ImVec2(avail.x, transport_h),
            ImGuiChildFlags_Border,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        const float bar_inner_w = ImGui::GetContentRegionAvail().x;

        // Row 1: Responsive scrub timeline bar.
        float scrub_val = (duration_ms_ > 0)
            ? static_cast<float>(current_time_ms_) / static_cast<float>(duration_ms_)
            : 0.0f;
        scrub_val = std::clamp(scrub_val, 0.0f, 1.0f);

        ImGui::PushItemWidth(bar_inner_w);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, pal.card);
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, pal.card_hover);
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, pal.card_hover);
        ImGui::PushStyleColor(ImGuiCol_SliderGrab, pal.accent);
        ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, pal.accent_active);

        const bool changed = ImGui::SliderFloat("##ScrubTimeline", &scrub_val, 0.0f, 1.0f, "");
        if (ImGui::IsItemActivated()) {
            is_scrubbing_ = true;
            was_playing_before_scrub_ = isPlaying();
            audio_engine_.setScrubbing(true);
            if (was_playing_before_scrub_) {
                pause();
            }
        }
        if (changed && duration_ms_ > 0) {
            const TimecodeMs target_ms = static_cast<TimecodeMs>(
                static_cast<double>(scrub_val) * static_cast<double>(duration_ms_)
            );
            seekToTimeMs(target_ms);
        }
        if (ImGui::IsItemDeactivated()) {
            is_scrubbing_ = false;
            audio_engine_.setScrubbing(false);
            if (was_playing_before_scrub_) {
                play();
            }
        }

        ImGui::PopStyleColor(5);
        ImGui::PopItemWidth();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("%s", i18n.tr("tooltips.viewport_scrub").c_str());
        }

        ImGui::Spacing();

        // Row 2: Transport Buttons | Speed | Mute + Volume | Tabular Timecode.
        const UiMetrics& tm = theme.metrics();
        const float tr_h = tm.control_h_sm;
        const std::string back5_lbl = "-5s##JumpBack5";
        if (ImGui::Button(back5_lbl.c_str(), ImVec2(40.0f, tr_h))) {
            jumpSeconds(-5.0);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s (J)", i18n.tr("transport.jump_back_5s").c_str());
        }

        ImGui::SameLine(0.0f, 4.0f);
        if (Ui::IconButton((std::string(icons::kSkipBack) + "##StepBack").c_str(), theme, tr_h)) {
            stepFrame(-1);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s (Left)", i18n.tr("transport.step_back").c_str());
        }

        ImGui::SameLine(0.0f, 4.0f);
        const bool playing = isPlaying();
        if (playing) {
            pushAccentButton(pal);
        }
        const std::string play_lbl =
            std::string(playing ? icons::kPause : icons::kPlay) + "  " +
            (playing ? i18n.tr("transport.pause") : i18n.tr("transport.play")) + "##PlayPauseBtn";
        if (ImGui::Button(play_lbl.c_str(), ImVec2(82.0f, tr_h))) {
            togglePlayPause();
        }
        if (playing) {
            popAccentButton();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("%s (Space)", i18n.tr("toolbar.play_pause").c_str());
        }

        ImGui::SameLine(0.0f, 4.0f);
        if (Ui::IconButton((std::string(icons::kSkipForward) + "##StepFwd").c_str(), theme, tr_h)) {
            stepFrame(1);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s (Right)", i18n.tr("transport.step_forward").c_str());
        }

        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::Button("+5s##JumpFwd5", ImVec2(40.0f, tr_h))) {
            jumpSeconds(5.0);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s (L)", i18n.tr("transport.jump_forward_5s").c_str());
        }

        // Speed selector: 0.25x, 0.5x, 1.0x, 1.5x, 2.0x.
        ImGui::SameLine(0.0f, 12.0f);
        static constexpr std::array<double, 5> kSpeeds = {0.25, 0.5, 1.0, 1.5, 2.0};
        static constexpr std::array<const char*, 5> kSpeedLabels = {"0.25x", "0.5x", "1.0x", "1.5x", "2.0x"};
        int current_speed_idx = 2;
        for (int i = 0; i < 5; ++i) {
            if (std::abs(playback_rate_ - kSpeeds[static_cast<size_t>(i)]) < 0.05) {
                current_speed_idx = i;
                break;
            }
        }
        ImGui::PushItemWidth(66.0f);
        Ui::PushPopupStyle(theme);
        if (ImGui::BeginCombo("##PlaybackSpeed", kSpeedLabels[static_cast<size_t>(current_speed_idx)])) {
            for (int i = 0; i < 5; ++i) {
                const bool selected = (i == current_speed_idx);
                if (ImGui::Selectable(kSpeedLabels[static_cast<size_t>(i)], selected)) {
                    setPlaybackRate(kSpeeds[static_cast<size_t>(i)]);
                }
                if (selected) {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }
        Ui::PopPopupStyle();
        ImGui::PopItemWidth();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("%s", i18n.tr("tooltips.viewport_speed").c_str());
        }

        // Loop playback toggle.
        ImGui::SameLine(0.0f, 6.0f);
        if (loop_playback_) {
            pushAccentButton(pal);
        }
        if (ImGui::Button((std::string(icons::kRefreshCw) + "##LoopToggleBtn").c_str(), ImVec2(tr_h, tr_h))) {
            loop_playback_ = !loop_playback_;
        }
        if (loop_playback_) {
            popAccentButton();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", i18n.tr(loop_playback_ ? "tooltips.loop_on" : "tooltips.loop_off").c_str());
        }

        // Mute toggle + Volume slider (0% - 100%).
        ImGui::SameLine(0.0f, 8.0f);
        const bool has_audio = audio_engine_.hasAudio();
        const bool muted = audio_engine_.isMuted() || !has_audio;
        const std::string mute_lbl =
            std::string(muted ? icons::kVolumeX : icons::kVolume2) + "##MuteBtn";
        ImGui::BeginDisabled(!has_audio);
        if (Ui::IconButton(mute_lbl.c_str(), theme, tr_h)) {
            audio_engine_.setMuted(!audio_engine_.isMuted());
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            if (!has_audio) {
                ImGui::SetTooltip("%s", i18n.tr("tooltips.no_audio_track").c_str());
            } else {
                ImGui::SetTooltip("%s", (muted ? i18n.tr("transport.muted") : i18n.tr("transport.audio")).c_str());
            }
        }

        ImGui::SameLine(0.0f, 6.0f);
        float vol_pct = audio_engine_.volume() * 100.0f;
        ImGui::BeginDisabled(!has_audio);
        ImGui::PushItemWidth(72.0f);
        if (ImGui::SliderFloat("##VolumeSlider", &vol_pct, 0.0f, 100.0f, "%.0f%%")) {
            audio_engine_.setVolume(vol_pct / 100.0f);
            if (vol_pct > 0.0f && audio_engine_.isMuted()) {
                audio_engine_.setMuted(false);
            }
        }
        ImGui::PopItemWidth();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("%s", i18n.tr("tooltips.viewport_volume").c_str());
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !has_audio) {
            ImGui::SetTooltip("%s", i18n.tr("tooltips.no_audio_track").c_str());
        }

        // Optional Lineup Overlay toggle button in transport bar (Workspace 1).
        if (show_lineup_overlay != nullptr) {
            ImGui::SameLine(0.0f, 8.0f);
            const bool active = *show_lineup_overlay;
            if (active) {
                pushAccentButton(pal);
            }
            const std::string lineup_lbl = i18n.tr("tagging.lineup_button") + "##LineupToggleBtn";
            if (ImGui::Button(lineup_lbl.c_str(), ImVec2(0.0f, 26.0f))) {
                *show_lineup_overlay = !active;
            }
            if (active) {
                popAccentButton();
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("%s", i18n.tr("tooltips.viewport_lineup").c_str());
            }
        }

        // Right-aligned tabular-mono timecode (HH:MM:SS.ff / HH:MM:SS.ff).
        ImGui::PushFont(theme.fontMono());
        const std::string tc = formattedTimecode();
        const float tc_w = ImGui::CalcTextSize(tc.c_str()).x;
        const float right_x = bar_inner_w - tc_w + 8.0f;
        if (right_x > ImGui::GetCursorPosX() + 12.0f) {
            ImGui::SameLine(right_x);
        } else {
            ImGui::SameLine(0.0f, 12.0f);
        }
        ImGui::TextColored(pal.ink, "%s", tc.c_str());
        ImGui::PopFont();
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

void ViewportCanvas::renderTelestrationOverlay(
    const ThemeManager& theme,
    const LocalizationManager& i18n,
    const ImVec2& img_min,
    const ImVec2& img_size,
    TelestrationOverlayState& tele
) {
    if (tele.scene_graph == nullptr || img_size.x <= 1.0f || img_size.y <= 1.0f) {
        return;
    }

    const ThemePalette& pal = theme.palette();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float vid_w = static_cast<float>(std::max(1, fbo_w_));
    const float vid_h = static_cast<float>(std::max(1, fbo_h_));

    auto videoToScreen = [&](Vec2 vpx) -> ImVec2 {
        return ImVec2(
            img_min.x + (vpx.x / vid_w) * img_size.x,
            img_min.y + (vpx.y / vid_h) * img_size.y
        );
    };
    auto screenToVideo = [&](const ImVec2& spx) -> Vec2 {
        return Vec2{
            ((spx.x - img_min.x) / img_size.x) * vid_w,
            ((spx.y - img_min.y) / img_size.y) * vid_h
        };
    };

    const bool has_h = (tele.has_homography != nullptr && *tele.has_homography &&
                        tele.H_img_to_pitch != nullptr && tele.H_pitch_to_img != nullptr);
    const bool calibrating = (tele.is_calibrating != nullptr && *tele.is_calibrating);

    telestration::EvaluationContext eval_ctx;
    eval_ctx.scene_mode = tele.scene_graph->scene().mode;
    eval_ctx.video_width = static_cast<int>(vid_w);
    eval_ctx.video_height = static_cast<int>(vid_h);
    eval_ctx.H_img_to_pitch = has_h ? tele.H_img_to_pitch : nullptr;
    eval_ctx.H_pitch_to_img = has_h ? tele.H_pitch_to_img : nullptr;
    eval_ctx.pitch = tele.pitch_model;
    eval_ctx.unit_system = tele.unit_system;
    eval_ctx.entity_foot_resolver = tele.entity_foot_resolver;

    auto drawDashedLine = [&](const ImVec2& a, const ImVec2& b, ImU32 col, float thickness, float dash_px = 8.0f, float gap_px = 5.0f) {
        const float dx = b.x - a.x;
        const float dy = b.y - a.y;
        const float dist = std::hypot(dx, dy);
        if (dist < 1.0f) {
            return;
        }
        const float ux = dx / dist;
        const float uy = dy / dist;
        float pos = 0.0f;
        while (pos < dist) {
            const float seg_end = std::min(dist, pos + dash_px);
            dl->AddLine(
                ImVec2(a.x + ux * pos, a.y + uy * pos),
                ImVec2(a.x + ux * seg_end, a.y + uy * seg_end),
                col,
                thickness
            );
            pos += dash_px + gap_px;
        }
    };

    auto isMultiPointTool = [](DrawingTool t) noexcept -> bool {
        return t == DrawingTool::ZonePolygon || t == DrawingTool::ConnectedLine;
    };

    if (is_drafting_poly_ && (calibrating || tele.active_tool != draft_tool_)) {
        cancelDraft();
    }

    // 1. Draw crisp screen-space vector text labels (Ruler distances, PlayerRing badges, TextCallouts).
    const auto render_cmds = tele.scene_graph->buildRenderList(current_time_ms_, eval_ctx);
    for (const auto& cmd : render_cmds) {
        if (cmd.overlay_text.empty()) {
            continue;
        }
        const ImVec2 pos = videoToScreen(cmd.overlay_anchor_px);
        const ImVec2 txt_sz = ImGui::CalcTextSize(cmd.overlay_text.c_str());
        const ImVec2 box_min(pos.x - txt_sz.x * 0.5f - 6.0f, pos.y - txt_sz.y * 0.5f - 3.0f);
        const ImVec2 box_max(pos.x + txt_sz.x * 0.5f + 6.0f, pos.y + txt_sz.y * 0.5f + 3.0f);
        ImVec4 bg_col = pal.panel;
        bg_col.w = 0.85f * cmd.opacity;
        ImVec4 txt_col = pal.ink;
        txt_col.w = cmd.opacity;
        dl->AddRectFilled(box_min, box_max, ThemePalette::toU32(bg_col), 4.0f);
        dl->AddRect(box_min, box_max, ThemePalette::toU32(pal.hairline), 4.0f, 0, 1.0f);
        dl->AddText(ImVec2(box_min.x + 6.0f, box_min.y + 3.0f), ThemePalette::toU32(txt_col), cmd.overlay_text.c_str());
    }

    const ImVec2 mouse_pos = ImGui::GetIO().MousePos;
    const bool mouse_in_img =
        mouse_pos.x >= img_min.x && mouse_pos.x <= img_min.x + img_size.x &&
        mouse_pos.y >= img_min.y && mouse_pos.y <= img_min.y + img_size.y;
    const Vec2 mouse_video_px = screenToVideo(mouse_pos);

    // 1b. Interactive "Correct Position" click-to-reanchor mode.
    if (!calibrating && tele.is_correcting_position != nullptr && *tele.is_correcting_position) {
        if (mouse_in_img) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_None);
            const ImU32 xhair_col = ThemePalette::toU32(pal.accent);
            const ImU32 xhair_shadow = ThemePalette::toU32(ImVec4(0.0f, 0.0f, 0.0f, 0.75f));
            constexpr float kArm = 12.0f;
            dl->AddLine(ImVec2(mouse_pos.x - kArm, mouse_pos.y), ImVec2(mouse_pos.x + kArm, mouse_pos.y), xhair_shadow, 3.0f);
            dl->AddLine(ImVec2(mouse_pos.x, mouse_pos.y - kArm), ImVec2(mouse_pos.x, mouse_pos.y + kArm), xhair_shadow, 3.0f);
            dl->AddLine(ImVec2(mouse_pos.x - kArm, mouse_pos.y), ImVec2(mouse_pos.x + kArm, mouse_pos.y), xhair_col, 1.6f);
            dl->AddLine(ImVec2(mouse_pos.x, mouse_pos.y - kArm), ImVec2(mouse_pos.x, mouse_pos.y + kArm), xhair_col, 1.6f);
            dl->AddCircle(mouse_pos, 5.0f, xhair_col, 16, 1.5f);
        }

        const std::string prompt = i18n.tr("telestration.correct_position_hint");
        const ImVec2 prompt_sz = ImGui::CalcTextSize(prompt.c_str());
        const float pad_x = 12.0f;
        const float pad_y = 6.0f;
        const ImVec2 pill_min(
            img_min.x + (img_size.x - prompt_sz.x) * 0.5f - pad_x,
            img_min.y + img_size.y - prompt_sz.y - pad_y * 2.0f - 12.0f
        );
        const ImVec2 pill_max(
            pill_min.x + prompt_sz.x + pad_x * 2.0f,
            pill_min.y + prompt_sz.y + pad_y * 2.0f
        );
        ImVec4 pill_bg = pal.panel;
        pill_bg.w = 0.90f;
        dl->AddRectFilled(pill_min, pill_max, ThemePalette::toU32(pill_bg), 6.0f);
        dl->AddRect(pill_min, pill_max, ThemePalette::toU32(pal.accent), 6.0f, 0, 1.4f);
        dl->AddText(ImVec2(pill_min.x + pad_x, pill_min.y + pad_y), ThemePalette::toU32(pal.ink), prompt.c_str());

        if (mouse_in_img && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            if (tele.on_correct_position_click) {
                tele.on_correct_position_click(mouse_video_px);
            }
        }
        return;
    }

    // 2. Highlight selected object bounding box + interactive 6 px control handles.
    int hovered_handle_idx = -1;
    bool hovered_midpoint_promo = false;
    telestration::GraphicObject* selected_obj = nullptr;
    if (!calibrating && !is_drafting_poly_ &&
        tele.selected_object_id != nullptr && !tele.selected_object_id->empty()) {
        selected_obj = tele.scene_graph->findObject(*tele.selected_object_id);
        if (selected_obj != nullptr) {
            const RectF b = selected_obj->screenBounds(eval_ctx);
            const ImVec2 p0 = videoToScreen(Vec2{b.x, b.y});
            const ImVec2 p1 = videoToScreen(Vec2{b.x + b.w, b.y + b.h});
            ImVec4 bbox_col = pal.accent;
            bbox_col.w = 0.55f;
            dl->AddRect(p0, p1, ThemePalette::toU32(bbox_col), 2.0f, 0, 1.2f);

            const auto handles = selected_obj->getControlHandles(eval_ctx);
            const auto midpoint_promo = selected_obj->getMidpointPromoHandle(eval_ctx);
            const bool screen_space = selected_obj->usesScreenSpaceHandles();
            auto handleToScreen = [&](Vec2 h) -> ImVec2 {
                return screen_space ? videoToScreen(h) : videoToScreen(eval_ctx.toScreenPx(h));
            };

            // Prioritize handle hit-testing (10 px radius; 12 px for straight-arrow midpoint Bezier promo).
            if (tele.active_tool == DrawingTool::Select && !is_dragging_object_) {
                float best_dist = 10.0f;
                for (size_t i = 0; i < handles.size(); ++i) {
                    const ImVec2 hs = handleToScreen(handles[i]);
                    const float d = std::hypot(mouse_pos.x - hs.x, mouse_pos.y - hs.y);
                    if (d <= best_dist) {
                        best_dist = d;
                        hovered_handle_idx = static_cast<int>(i);
                    }
                }
                if (hovered_handle_idx < 0 && midpoint_promo.has_value()) {
                    const ImVec2 ms = handleToScreen(*midpoint_promo);
                    if (std::hypot(mouse_pos.x - ms.x, mouse_pos.y - ms.y) <= 12.0f) {
                        hovered_midpoint_promo = true;
                    }
                }
            }

            if (hovered_handle_idx >= 0 || hovered_midpoint_promo || is_dragging_handle_) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            }

            // Draw subtle Bezier tangent guides when an ArrowPath has an active curve control point.
            if (selected_obj->object_type == telestration::GraphicObjectType::ArrowPath && handles.size() == 3) {
                ImVec4 tan_col = pal.accent;
                tan_col.w = 0.45f;
                const ImVec2 s0 = handleToScreen(handles[0]);
                const ImVec2 s1 = handleToScreen(handles[1]);
                const ImVec2 sc = handleToScreen(handles[2]);
                drawDashedLine(s0, sc, ThemePalette::toU32(tan_col), 1.2f, 5.0f, 4.0f);
                drawDashedLine(sc, s1, ThemePalette::toU32(tan_col), 1.2f, 5.0f, 4.0f);
            }

            // Render crisp 6 px circular control handles (7.5 px on hover/active).
            const ImVec4 fill_dark(0.08f, 0.09f, 0.11f, 0.95f);
            const ImU32 fill_u32 = ThemePalette::toU32(fill_dark);
            const ImU32 border_u32 = ThemePalette::toU32(pal.accent);
            const ImU32 active_border_u32 = ThemePalette::toU32(pal.ink);
            for (size_t i = 0; i < handles.size(); ++i) {
                const ImVec2 hs = handleToScreen(handles[i]);
                const bool is_active =
                    (is_dragging_handle_ && active_handle_index_ == static_cast<int>(i)) ||
                    (hovered_handle_idx == static_cast<int>(i));
                const float rad = is_active ? 7.5f : 6.0f;
                dl->AddCircleFilled(hs, rad, fill_u32, 20);
                dl->AddCircle(hs, rad, is_active ? active_border_u32 : border_u32, 20, is_active ? 2.2f : 1.8f);
            }

            // Render subtle ghost midpoint diamond for straight ArrowPath (grab to bend into Bezier curve).
            if (midpoint_promo.has_value()) {
                const ImVec2 ms = handleToScreen(*midpoint_promo);
                const float r = hovered_midpoint_promo ? 7.0f : 5.5f;
                ImVec4 ghost_fill = pal.panel;
                ghost_fill.w = hovered_midpoint_promo ? 0.92f : 0.72f;
                ImVec4 ghost_border = pal.accent;
                ghost_border.w = hovered_midpoint_promo ? 1.0f : 0.75f;
                const ImVec2 pts[4] = {
                    ImVec2(ms.x, ms.y - r),
                    ImVec2(ms.x + r, ms.y),
                    ImVec2(ms.x, ms.y + r),
                    ImVec2(ms.x - r, ms.y)
                };
                dl->AddConvexPolyFilled(pts, 4, ThemePalette::toU32(ghost_fill));
                dl->AddPolyline(pts, 4, ThemePalette::toU32(ghost_border), ImDrawFlags_Closed, hovered_midpoint_promo ? 2.0f : 1.5f);
            }
        }
    }

    // 2b. Optional AI multi-player detected bounding boxes (click any box to attach active tool).
    if (!calibrating && tele.detected_players != nullptr && !tele.detected_players->empty()) {
        const bool clicked_box = mouse_in_img && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
        bool handled_click = false;

        for (const auto& det : *tele.detected_players) {
            const ImVec2 b0 = videoToScreen(Vec2{det.box.x, det.box.y});
            const ImVec2 b1 = videoToScreen(Vec2{det.box.x + det.box.w, det.box.y + det.box.h});
            const ImVec2 foot_s = videoToScreen(det.foot_px);
            const bool hovered =
                mouse_in_img &&
                mouse_pos.x >= b0.x && mouse_pos.x <= b1.x &&
                mouse_pos.y >= b0.y && mouse_pos.y <= b1.y;

            ImVec4 col = hovered ? pal.accent : pal.positive;
            col.w = hovered ? 0.95f : 0.70f;
            dl->AddRect(b0, b1, ThemePalette::toU32(col), 3.0f, 0, hovered ? 2.2f : 1.4f);
            dl->AddCircleFilled(foot_s, 3.5f, ThemePalette::toU32(col));

            char id_lbl[24] = {};
            std::snprintf(id_lbl, sizeof(id_lbl), "#%d", det.track_id);
            const ImVec2 lbl_sz = ImGui::CalcTextSize(id_lbl);
            ImVec4 badge_bg = pal.panel;
            badge_bg.w = 0.82f;
            dl->AddRectFilled(
                ImVec2(b0.x, b0.y - lbl_sz.y - 4.0f),
                ImVec2(b0.x + lbl_sz.x + 8.0f, b0.y),
                ThemePalette::toU32(badge_bg),
                3.0f
            );
            dl->AddText(ImVec2(b0.x + 4.0f, b0.y - lbl_sz.y - 2.0f), ThemePalette::toU32(col), id_lbl);

            if (hovered && clicked_box && !handled_click && tele.on_click_detected_player) {
                tele.on_click_detected_player(det);
                handled_click = true;
            }
        }
    }

    // 2c. Live Ghost Preview while dragging to create a single-gesture object.
    Vec2 snapped_create_end_px = mouse_video_px;
    if (!calibrating && is_creating_drag_) {
        const auto siblings = tele.scene_graph->collectSiblingSnapBoxes("", eval_ctx);
        const auto snap = telestration::SnappingGuides::snapPoint(mouse_video_px, vid_w, vid_h, siblings, 8.0f);
        active_snap_guides_ = snap.guides;
        snapped_create_end_px = snap.snapped_px;

        const ImVec2 s0 = videoToScreen(drag_start_video_px_);
        const ImVec2 s1 = videoToScreen(snapped_create_end_px);
        ImVec4 accent_ghost = pal.accent;
        accent_ghost.w = 0.88f;
        const ImU32 accent_u32 = ThemePalette::toU32(accent_ghost);
        ImVec4 fill_ghost = pal.accent;
        fill_ghost.w = 0.18f;
        const ImU32 fill_u32 = ThemePalette::toU32(fill_ghost);

        switch (tele.active_tool) {
            case DrawingTool::ArrowPath: {
                drawDashedLine(s0, s1, accent_u32, 2.4f, 9.0f, 5.0f);
                dl->AddCircleFilled(s0, 4.0f, accent_u32);
                const float dx = s1.x - s0.x;
                const float dy = s1.y - s0.y;
                const float len = std::hypot(dx, dy);
                if (len > 4.0f) {
                    const float ux = dx / len;
                    const float uy = dy / len;
                    const float head_len = std::clamp(len * 0.22f, 12.0f, 22.0f);
                    const float head_hw = head_len * 0.55f;
                    const ImVec2 base(s1.x - ux * head_len, s1.y - uy * head_len);
                    const ImVec2 p_left(base.x - uy * head_hw, base.y + ux * head_hw);
                    const ImVec2 p_right(base.x + uy * head_hw, base.y - ux * head_hw);
                    dl->AddTriangleFilled(s1, p_left, p_right, accent_u32);
                }
                break;
            }
            case DrawingTool::RulerMeasure: {
                dl->AddLine(s0, s1, accent_u32, 2.0f);
                const float dx = s1.x - s0.x;
                const float dy = s1.y - s0.y;
                const float len = std::hypot(dx, dy);
                if (len > 2.0f) {
                    const float nx = -dy / len;
                    const float ny = dx / len;
                    constexpr float kTick = 7.0f;
                    dl->AddLine(ImVec2(s0.x - nx * kTick, s0.y - ny * kTick), ImVec2(s0.x + nx * kTick, s0.y + ny * kTick), accent_u32, 2.0f);
                    dl->AddLine(ImVec2(s1.x - nx * kTick, s1.y - ny * kTick), ImVec2(s1.x + nx * kTick, s1.y + ny * kTick), accent_u32, 2.0f);

                    std::string dist_lbl;
                    if (eval_ctx.has3DHomography()) {
                        const auto p0 = eval_ctx.screenToPitch(drag_start_video_px_);
                        const auto p1 = eval_ctx.screenToPitch(snapped_create_end_px);
                        if (p0 && p1) {
                            const double dist_m = static_cast<double>(vision::PitchModel::distanceMeters(*p0, *p1));
                            dist_lbl = LocalizationManager::formatDistance(dist_m, eval_ctx.unit_system);
                        }
                    }
                    if (dist_lbl.empty()) {
                        const float vdx = snapped_create_end_px.x - drag_start_video_px_.x;
                        const float vdy = snapped_create_end_px.y - drag_start_video_px_.y;
                        const float dist_px = std::hypot(vdx, vdy);
                        const float pct = (dist_px / std::max(1.0f, vid_w)) * 100.0f;
                        char buf[48] = {};
                        std::snprintf(buf, sizeof(buf), "%.0f px (%.1f%%)", dist_px, pct);
                        dist_lbl = buf;
                    }
                    const ImVec2 mid((s0.x + s1.x) * 0.5f, (s0.y + s1.y) * 0.5f);
                    const ImVec2 txt_sz = ImGui::CalcTextSize(dist_lbl.c_str());
                    const ImVec2 bmin(mid.x - txt_sz.x * 0.5f - 7.0f, mid.y - txt_sz.y * 0.5f - 4.0f);
                    const ImVec2 bmax(mid.x + txt_sz.x * 0.5f + 7.0f, mid.y + txt_sz.y * 0.5f + 4.0f);
                    ImVec4 pill_bg = pal.panel;
                    pill_bg.w = 0.90f;
                    dl->AddRectFilled(bmin, bmax, ThemePalette::toU32(pill_bg), 5.0f);
                    dl->AddRect(bmin, bmax, accent_u32, 5.0f, 0, 1.2f);
                    dl->AddText(ImVec2(bmin.x + 7.0f, bmin.y + 4.0f), ThemePalette::toU32(pal.ink), dist_lbl.c_str());
                }
                break;
            }
            case DrawingTool::PlayerRing: {
                const float drag_r = std::hypot(s1.x - s0.x, s1.y - s0.y);
                const float rx = (drag_r <= 6.0f) ? 28.0f : drag_r;
                const float ry = has_h ? (rx * 0.52f) : rx;
                constexpr int kSegs = 36;
                std::vector<ImVec2> ring_pts;
                ring_pts.reserve(kSegs);
                for (int i = 0; i < kSegs; ++i) {
                    const float ang = (static_cast<float>(i) / static_cast<float>(kSegs)) * 6.2831853f;
                    ring_pts.emplace_back(s0.x + std::cos(ang) * rx, s0.y + std::sin(ang) * ry);
                }
                dl->AddConvexPolyFilled(ring_pts.data(), kSegs, fill_u32);
                dl->AddPolyline(ring_pts.data(), kSegs, accent_u32, ImDrawFlags_Closed, 2.2f);
                dl->AddCircleFilled(s0, 3.5f, accent_u32);
                break;
            }
            case DrawingTool::Spotlight: {
                const float drag_r = std::hypot(s1.x - s0.x, s1.y - s0.y);
                const float half_w = (drag_r <= 6.0f) ? 28.0f : drag_r;
                const float top_hw = half_w * 0.55f;
                const float cone_h = std::clamp(half_w * 2.6f, 56.0f, img_size.y * 0.65f);
                const ImVec2 cone[4] = {
                    ImVec2(s0.x - top_hw, s0.y - cone_h),
                    ImVec2(s0.x + top_hw, s0.y - cone_h),
                    ImVec2(s0.x + half_w, s0.y),
                    ImVec2(s0.x - half_w, s0.y)
                };
                ImVec4 warm_fill = pal.warning;
                warm_fill.w = 0.22f;
                dl->AddConvexPolyFilled(cone, 4, ThemePalette::toU32(warm_fill));
                dl->AddPolyline(cone, 4, accent_u32, ImDrawFlags_Closed, 1.8f);
                dl->AddCircleFilled(s0, 3.5f, accent_u32);
                break;
            }
            case DrawingTool::OffsideLine: {
                if (eval_ctx.has3DHomography()) {
                    const auto p = eval_ctx.screenToPitch(snapped_create_end_px);
                    if (p.has_value()) {
                        const float pitch_w = (eval_ctx.pitch != nullptr) ? eval_ctx.pitch->widthMeters() : 68.0f;
                        const ImVec2 a = videoToScreen(eval_ctx.toScreenPx(Vec2{p->x, 0.0f}));
                        const ImVec2 b = videoToScreen(eval_ctx.toScreenPx(Vec2{p->x, pitch_w}));
                        drawDashedLine(a, b, accent_u32, 2.2f, 10.0f, 6.0f);
                    }
                } else {
                    drawDashedLine(ImVec2(s1.x, img_min.y), ImVec2(s1.x, img_min.y + img_size.y), accent_u32, 2.2f, 10.0f, 6.0f);
                }
                break;
            }
            case DrawingTool::TextCallout: {
                const float scale_x = img_size.x / vid_w;
                const float scale_y = img_size.y / vid_h;
                const float hw = 110.0f * scale_x;
                const float hh = 22.0f * scale_y;
                const ImVec2 b0(s1.x - hw, s1.y - hh);
                const ImVec2 b1(s1.x + hw, s1.y + hh);
                ImVec4 box_bg = pal.panel;
                box_bg.w = 0.65f;
                dl->AddRectFilled(b0, b1, ThemePalette::toU32(box_bg), 5.0f);
                dl->AddRect(b0, b1, accent_u32, 5.0f, 0, 1.6f);
                dl->AddCircleFilled(s1, 3.0f, accent_u32);
                break;
            }
            default:
                break;
        }
    }

    // 2d. Live Multi-Click Rubber-Band Ghost Preview for ZonePolygon & ConnectedLine.
    if (!calibrating && is_drafting_poly_ && !draft_points_video_px_.empty()) {
        ImVec4 accent_col = pal.accent;
        accent_col.w = 0.92f;
        const ImU32 accent_u32 = ThemePalette::toU32(accent_col);
        ImVec4 fill_col = pal.accent;
        fill_col.w = 0.16f;
        const ImU32 fill_u32 = ThemePalette::toU32(fill_col);
        const ImVec4 dot_dark(0.08f, 0.09f, 0.11f, 0.95f);

        std::vector<ImVec2> screen_pts;
        screen_pts.reserve(draft_points_video_px_.size() + 1);
        for (const auto& vp : draft_points_video_px_) {
            screen_pts.push_back(videoToScreen(vp));
        }

        const bool close_to_first =
            (draft_tool_ == DrawingTool::ZonePolygon) &&
            (screen_pts.size() >= 3) &&
            (std::hypot(mouse_pos.x - screen_pts[0].x, mouse_pos.y - screen_pts[0].y) <= 12.0f);

        const ImVec2 live_cursor = close_to_first ? screen_pts[0] : mouse_pos;

        if (draft_tool_ == DrawingTool::ZonePolygon && screen_pts.size() >= 2) {
            std::vector<ImVec2> preview_poly = screen_pts;
            if (!close_to_first) {
                preview_poly.push_back(live_cursor);
            }
            if (preview_poly.size() >= 3) {
                dl->AddConvexPolyFilled(preview_poly.data(), static_cast<int>(preview_poly.size()), fill_u32);
            }
        }

        for (size_t i = 0; i + 1 < screen_pts.size(); ++i) {
            dl->AddLine(screen_pts[i], screen_pts[i + 1], accent_u32, 2.2f);
        }

        // Rubber-band segment from last placed vertex to current cursor.
        drawDashedLine(screen_pts.back(), live_cursor, accent_u32, 2.0f, 8.0f, 5.0f);

        // Closing preview edge back to vertex 0 for ZonePolygon.
        if (draft_tool_ == DrawingTool::ZonePolygon && screen_pts.size() >= 2 && !close_to_first) {
            ImVec4 close_col = pal.accent;
            close_col.w = 0.40f;
            drawDashedLine(live_cursor, screen_pts[0], ThemePalette::toU32(close_col), 1.4f, 6.0f, 5.0f);
        }

        // Crisp placed vertex dots.
        for (size_t i = 0; i < screen_pts.size(); ++i) {
            const bool highlight_start = (i == 0 && close_to_first);
            const float rad = highlight_start ? 8.0f : 4.8f;
            dl->AddCircleFilled(screen_pts[i], rad, ThemePalette::toU32(dot_dark), 16);
            dl->AddCircle(screen_pts[i], rad, accent_u32, 16, highlight_start ? 2.4f : 1.8f);
        }

        // Subtle non-intrusive bottom-center hint pill inside the viewport.
        const std::string hint = i18n.tr("telestration.draft_poly_hint");
        const ImVec2 hint_sz = ImGui::CalcTextSize(hint.c_str());
        const float pad_x = 12.0f;
        const float pad_y = 6.0f;
        const ImVec2 pill_min(
            img_min.x + (img_size.x - hint_sz.x) * 0.5f - pad_x,
            img_min.y + img_size.y - hint_sz.y - pad_y * 2.0f - 12.0f
        );
        const ImVec2 pill_max(
            pill_min.x + hint_sz.x + pad_x * 2.0f,
            pill_min.y + hint_sz.y + pad_y * 2.0f
        );
        ImVec4 pill_bg = pal.panel;
        pill_bg.w = 0.88f;
        dl->AddRectFilled(pill_min, pill_max, ThemePalette::toU32(pill_bg), 6.0f);
        dl->AddRect(pill_min, pill_max, ThemePalette::toU32(pal.hairline), 6.0f, 0, 1.0f);
        dl->AddText(ImVec2(pill_min.x + pad_x, pill_min.y + pad_y), ThemePalette::toU32(pal.ink), hint.c_str());
    }

    // 3. Draw active SnappingGuides hairlines while dragging.
    for (const auto& g : active_snap_guides_) {
        if (g.vertical) {
            const float sx = videoToScreen(Vec2{g.coord_px, 0.0f}).x;
            dl->AddLine(ImVec2(sx, img_min.y), ImVec2(sx, img_min.y + img_size.y), ThemePalette::toU32(pal.accent), 1.2f);
        } else {
            const float sy = videoToScreen(Vec2{0.0f, g.coord_px}).y;
            dl->AddLine(ImVec2(img_min.x, sy), ImVec2(img_min.x + img_size.x, sy), ThemePalette::toU32(pal.accent), 1.2f);
        }
    }

    // 4. Interactive Pitch Calibration Mode: verification grid + mini pitch blueprint corner card.
    if (calibrating && tele.pitch_model != nullptr && tele.calib_points != nullptr) {
        // Draw faint perspective verification grid over the grass when H is valid.
        if (has_h) {
            ImVec4 grid_col = pal.pitch_lines;
            grid_col.w = 0.35f;
            const ImU32 grid_u32 = ThemePalette::toU32(grid_col);
            const float L = tele.pitch_model->lengthMeters();
            const float W = tele.pitch_model->widthMeters();
            auto drawGridLine = [&](float x0, float y0, float x1, float y1) {
                const auto a = vision::HomographySolver::pitchToImage(*tele.H_pitch_to_img, Vec2{x0, y0});
                const auto b = vision::HomographySolver::pitchToImage(*tele.H_pitch_to_img, Vec2{x1, y1});
                if (a && b) {
                    dl->AddLine(videoToScreen(*a), videoToScreen(*b), grid_u32, 1.2f);
                }
            };
            drawGridLine(0.0f, 0.0f, L, 0.0f);
            drawGridLine(L, 0.0f, L, W);
            drawGridLine(L, W, 0.0f, W);
            drawGridLine(0.0f, W, 0.0f, 0.0f);
            drawGridLine(L * 0.5f, 0.0f, L * 0.5f, W);
            for (int gx = 1; gx < 6; ++gx) {
                const float x = (L * static_cast<float>(gx)) / 6.0f;
                drawGridLine(x, 0.0f, x, W);
            }
            for (int gy = 1; gy < 4; ++gy) {
                const float y = (W * static_cast<float>(gy)) / 4.0f;
                drawGridLine(0.0f, y, L, y);
            }
        }

        // Draw placed calibration markers on the video canvas.
        for (size_t i = 0; i < tele.calib_points->size(); ++i) {
            const ImVec2 sp = videoToScreen((*tele.calib_points)[i].image_px);
            dl->AddCircleFilled(sp, 5.5f, ThemePalette::toU32(pal.positive));
            dl->AddCircle(sp, 7.5f, ThemePalette::toU32(pal.ink), 16, 1.4f);
        }
        if (pending_calib_video_pt_) {
            const ImVec2 sp = videoToScreen(pending_calib_px_);
            dl->AddCircleFilled(sp, 6.0f, ThemePalette::toU32(pal.warning));
        }

        // Semi-transparent mini pitch blueprint in top-right corner of the video rect.
        const float mini_w = std::min(250.0f, img_size.x * 0.36f);
        const float mini_h = 195.0f;
        const ImVec2 card_pos(
            img_min.x + img_size.x - mini_w - 10.0f,
            img_min.y + 10.0f
        );
        ImGui::SetCursorScreenPos(card_pos);
        ImVec4 card_bg = pal.panel;
        card_bg.w = 0.90f;
        ImGui::PushStyleColor(ImGuiCol_ChildBg, card_bg);
        if (ImGui::BeginChild("##PitchCalibMini", ImVec2(mini_w, mini_h), ImGuiChildFlags_Border)) {
            ImGui::PushFont(theme.fontBold());
            ImGui::TextUnformatted(i18n.tr("telestration.calibration_title").c_str());
            ImGui::PopFont();
            ImGui::TextColored(pal.muted, "%s (%zu/4)", i18n.tr("telestration.click_4_points").c_str(), tele.calib_points->size());

            // Blueprint switcher (FIFA / Futsal)
            const bool is_fifa = (tele.pitch_model->id() == "fifa_105x68");
            if (is_fifa) pushAccentButton(pal);
            if (ImGui::Button("FIFA##CalFifa", ImVec2(64.0f, 20.0f)) && tele.on_switch_pitch_blueprint) {
                tele.on_switch_pitch_blueprint("fifa_105x68");
            }
            if (is_fifa) popAccentButton();
            ImGui::SameLine(0.0f, 4.0f);
            if (!is_fifa) pushAccentButton(pal);
            if (ImGui::Button("Futsal##CalFutsal", ImVec2(64.0f, 20.0f)) && tele.on_switch_pitch_blueprint) {
                tele.on_switch_pitch_blueprint("futsal_40x20");
            }
            if (!is_fifa) popAccentButton();

            // Interactive mini pitch rectangle
            const ImVec2 pitch_pos = ImGui::GetCursorScreenPos();
            const float pw = mini_w - 20.0f;
            const float ph = 78.0f;
            ImDrawList* mdl = ImGui::GetWindowDrawList();
            mdl->AddRectFilled(pitch_pos, ImVec2(pitch_pos.x + pw, pitch_pos.y + ph), ThemePalette::toU32(pal.pitch_grass), 3.0f);
            mdl->AddRect(pitch_pos, ImVec2(pitch_pos.x + pw, pitch_pos.y + ph), ThemePalette::toU32(pal.pitch_lines), 3.0f, 0, 1.4f);
            mdl->AddLine(ImVec2(pitch_pos.x + pw * 0.5f, pitch_pos.y), ImVec2(pitch_pos.x + pw * 0.5f, pitch_pos.y + ph), ThemePalette::toU32(pal.pitch_lines), 1.2f);
            mdl->AddCircle(ImVec2(pitch_pos.x + pw * 0.5f, pitch_pos.y + ph * 0.5f), ph * 0.14f, ThemePalette::toU32(pal.pitch_lines), 24, 1.2f);

            ImGui::InvisibleButton("##MiniPitchClick", ImVec2(pw, ph));
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && pending_calib_video_pt_) {
                const ImVec2 mp = ImGui::GetIO().MousePos;
                const float mx = std::clamp((mp.x - pitch_pos.x) / pw, 0.0f, 1.0f) * tele.pitch_model->lengthMeters();
                const float my = std::clamp((mp.y - pitch_pos.y) / ph, 0.0f, 1.0f) * tele.pitch_model->widthMeters();
                tele.calib_points->push_back(vision::PointCorrespondence{pending_calib_px_, Vec2{mx, my}});
                pending_calib_video_pt_ = false;
                if (tele.on_calibration_changed) {
                    tele.on_calibration_changed();
                }
            }

            // Plot mapped points on mini pitch
            for (const auto& c : *tele.calib_points) {
                const float rx = (c.pitch_m.x / std::max(1.0f, tele.pitch_model->lengthMeters())) * pw;
                const float ry = (c.pitch_m.y / std::max(1.0f, tele.pitch_model->widthMeters())) * ph;
                mdl->AddCircleFilled(ImVec2(pitch_pos.x + rx, pitch_pos.y + ry), 3.5f, ThemePalette::toU32(pal.positive));
            }

            // Action buttons: Auto Detect | Remove Mapping | Done
            if (ImGui::Button((i18n.tr("telestration.auto_detect") + "##CalAuto").c_str(), ImVec2(82.0f, 22.0f))) {
                if (tele.on_auto_detect_pitch) {
                    tele.on_auto_detect_pitch();
                }
            }
            ImGui::SameLine(0.0f, 4.0f);
            const bool has_mapping = !tele.calib_points->empty() || has_h;
            ImGui::BeginDisabled(!has_mapping);
            if (ImGui::Button((i18n.tr("telestration.remove_mapping") + "##CalRem").c_str(), ImVec2(78.0f, 22.0f))) {
                tele.calib_points->clear();
                pending_calib_video_pt_ = false;
                if (tele.has_homography != nullptr) {
                    *tele.has_homography = false;
                }
                if (tele.on_calibration_changed) {
                    tele.on_calibration_changed();
                }
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !has_mapping) {
                ImGui::SetTooltip("%s", i18n.tr("tooltips.no_calib_points").c_str());
            }
            ImGui::SameLine(0.0f, 4.0f);
            pushAccentButton(pal);
            if (ImGui::Button((i18n.tr("telestration.done") + "##CalDone").c_str(), ImVec2(56.0f, 22.0f))) {
                *tele.is_calibrating = false;
                pending_calib_video_pt_ = false;
            }
            popAccentButton();
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();

        // Capture video point clicks outside the mini pitch card.
        const ImVec2 mp = ImGui::GetIO().MousePos;
        const bool in_img = mp.x >= img_min.x && mp.x <= img_min.x + img_size.x &&
                            mp.y >= img_min.y && mp.y <= img_min.y + img_size.y;
        const bool in_card = mp.x >= card_pos.x && mp.x <= card_pos.x + mini_w &&
                             mp.y >= card_pos.y && mp.y <= card_pos.y + mini_h;
        if (in_img && !in_card && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            pending_calib_px_ = screenToVideo(mp);
            pending_calib_video_pt_ = true;
        }
        return;
    }

    // 4b. Floating Canvas Mini-Toolbar near selected object (when not dragging/drafting/calibrating).
    bool mini_toolbar_blocks_canvas = false;
    const bool show_mini_toolbar =
        !calibrating &&
        !is_drafting_poly_ &&
        !is_dragging_object_ &&
        !is_dragging_handle_ &&
        !is_creating_drag_ &&
        selected_obj != nullptr;

    if (!show_mini_toolbar || selected_obj->id != mini_text_edit_obj_id_) {
        mini_text_edit_open_ = false;
        mini_text_edit_focus_req_ = false;
    }

    if (show_mini_toolbar) {
        const float s = theme.dpiScale();
        const UiMetrics& m = theme.metrics();
        const RectF sb = selected_obj->screenBounds(eval_ctx);
        const ImVec2 sp0 = videoToScreen(Vec2{sb.x, sb.y});
        const ImVec2 sp1 = videoToScreen(Vec2{sb.x + sb.w, sb.y + sb.h});

        static constexpr std::array<const char*, 6> kTurfSwatches = {{
            "#FFFFFF", "#FACC15", "#38BDF8", "#F97316", "#EF4444", "#A855F7"
        }};

        auto eqHexIgnoreCase = [](const std::string& a, const char* b) noexcept -> bool {
            if (b == nullptr) return false;
            size_t i = 0;
            for (; i < a.size() && b[i] != '\0'; ++i) {
                if (std::toupper(static_cast<unsigned char>(a[i])) !=
                    std::toupper(static_cast<unsigned char>(b[i]))) {
                    return false;
                }
            }
            return i == a.size() && b[i] == '\0';
        };

        auto commitStyleOrGeomEdit = [&](const std::function<void(telestration::GraphicObject&)>& mutator) {
            const nlohmann::json before_j = selected_obj->toJson();
            mutator(*selected_obj);
            const nlohmann::json after_j = selected_obj->toJson();
            if (after_j != before_j) {
                if (tele.on_commit_object_edit) {
                    tele.on_commit_object_edit(selected_obj->id, before_j, after_j);
                } else if (tele.on_scene_committed) {
                    tele.on_scene_committed();
                }
            }
        };

        const float pad_x = std::round(8.0f * s);
        const float pad_y = std::round(5.0f * s);
        const float gap = std::round(4.0f * s);
        const float div_w = std::round(9.0f * s);
        const float swatch_sz = std::round(18.0f * s);
        const float btn_h = std::round(24.0f * s);
        const float icon_btn_w = btn_h;
        const float pill_h = btn_h + pad_y * 2.0f;

        // Precompute context toggle labels and widths so the floating pill fits tightly with zero clipping.
        std::string ctx_lbl_1;
        std::string ctx_lbl_2;
        float ctx_w_1 = 0.0f;
        float ctx_w_2 = 0.0f;
        const float btn_pad_x = std::round(7.0f * s);

        if (selected_obj->object_type == telestration::GraphicObjectType::ArrowPath) {
            const auto* ar = static_cast<const telestration::ArrowPathObject*>(selected_obj);
            ctx_lbl_1 = i18n.tr(selected_obj->style.dashed ? "mini_toolbar.dashed" : "mini_toolbar.solid");
            ctx_lbl_2 = i18n.tr(ar->control_pt.has_value() ? "mini_toolbar.curved" : "mini_toolbar.straight");
            ctx_w_1 = ImGui::CalcTextSize(ctx_lbl_1.c_str()).x + btn_pad_x * 2.0f;
            ctx_w_2 = ImGui::CalcTextSize(ctx_lbl_2.c_str()).x + btn_pad_x * 2.0f;
        } else if (selected_obj->object_type == telestration::GraphicObjectType::PlayerRing ||
                   selected_obj->object_type == telestration::GraphicObjectType::Spotlight) {
            ctx_lbl_1 = "-";
            ctx_lbl_2 = "+";
            ctx_w_1 = btn_h;
            ctx_w_2 = btn_h;
        } else if (selected_obj->object_type == telestration::GraphicObjectType::ZonePolygon ||
                   selected_obj->object_type == telestration::GraphicObjectType::ConnectedLine) {
            const int cur_pct = static_cast<int>(std::lround(selected_obj->style.opacity * 100.0f));
            ctx_lbl_1 = std::to_string(cur_pct) + "%";
            ctx_w_1 = std::max(std::round(40.0f * s), ImGui::CalcTextSize(ctx_lbl_1.c_str()).x + btn_pad_x * 2.0f);
            if (selected_obj->object_type == telestration::GraphicObjectType::ZonePolygon) {
                ctx_lbl_2 = i18n.tr(selected_obj->style.fill_enabled ? "mini_toolbar.fill_on" : "mini_toolbar.outline_only");
                ctx_w_2 = ImGui::CalcTextSize(ctx_lbl_2.c_str()).x + btn_pad_x * 2.0f;
            }
        } else if (selected_obj->object_type == telestration::GraphicObjectType::TextCallout) {
            ctx_lbl_1 = std::string(icons::kType) + " " + i18n.tr("mini_toolbar.edit_text");
            ctx_w_1 = ImGui::CalcTextSize(ctx_lbl_1.c_str()).x + btn_pad_x * 2.0f;
        }

        const float swatches_w = static_cast<float>(kTurfSwatches.size()) * swatch_sz +
                                 static_cast<float>(kTurfSwatches.size() - 1) * gap;
        float ctx_total_w = 0.0f;
        if (ctx_w_1 > 0.0f) {
            ctx_total_w += div_w + ctx_w_1;
            if (ctx_w_2 > 0.0f) {
                ctx_total_w += gap + ctx_w_2;
            }
        }
        const float actions_w = div_w + icon_btn_w + gap + icon_btn_w;
        const float pill_w = std::min(
            std::max(120.0f, img_size.x - 16.0f),
            pad_x * 2.0f + swatches_w + ctx_total_w + actions_w
        );

        const float center_x = (sp0.x + sp1.x) * 0.5f;
        const float min_px = img_min.x + 8.0f;
        const float max_px = std::max(min_px, img_min.x + img_size.x - pill_w - 8.0f);
        const float pill_x = std::clamp(center_x - pill_w * 0.5f, min_px, max_px);

        float pill_y = sp0.y - pill_h - std::round(10.0f * s);
        if (pill_y < img_min.y + 8.0f) {
            pill_y = sp1.y + std::round(10.0f * s);
        }
        const float min_py = img_min.y + 8.0f;
        const float max_py = std::max(min_py, img_min.y + img_size.y - pill_h - 8.0f);
        pill_y = std::clamp(pill_y, min_py, max_py);

        const ImVec2 pill_min(pill_x, pill_y);
        const ImVec2 pill_max(pill_x + pill_w, pill_y + pill_h);
        if (mouse_pos.x >= pill_min.x && mouse_pos.x <= pill_max.x &&
            mouse_pos.y >= pill_min.y && mouse_pos.y <= pill_max.y) {
            mini_toolbar_blocks_canvas = true;
        }

        ImGui::SetCursorScreenPos(pill_min);
        ImVec4 pill_bg = pal.bg_elevated;
        pill_bg.w = 0.96f;
        ImGui::PushStyleColor(ImGuiCol_ChildBg, pill_bg);
        ImGui::PushStyleColor(ImGuiCol_Border, pal.border);
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, std::round(8.0f * s));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad_x, pad_y));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(gap, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, m.radius_control);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(btn_pad_x, std::max(1.0f, (btn_h - ImGui::GetTextLineHeight()) * 0.5f)));

        bool trigger_duplicate = false;
        bool trigger_delete = false;
        const std::string target_obj_id = selected_obj->id;

        if (ImGui::BeginChild(
                "##CanvasMiniToolbar",
                ImVec2(pill_w, pill_h),
                ImGuiChildFlags_Border,
                ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
            if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
                mini_toolbar_blocks_canvas = true;
            }
            ImDrawList* tdl = ImGui::GetWindowDrawList();
            const float row_y = ImGui::GetCursorPosY();
            const float sw_offset_y = std::floor((btn_h - swatch_sz) * 0.5f);

            // 1. 6 Curated Turf-Readable Color Swatches
            for (size_t i = 0; i < kTurfSwatches.size(); ++i) {
                if (i > 0) {
                    ImGui::SameLine(0.0f, gap);
                }
                ImGui::SetCursorPosY(row_y + sw_offset_y);
                ImGui::PushID(static_cast<int>(700 + i));
                const ImVec2 spos = ImGui::GetCursorScreenPos();
                const bool clicked = ImGui::InvisibleButton("##Swatch", ImVec2(swatch_sz, swatch_sz));
                const bool hovered = ImGui::IsItemHovered();
                const ImVec4 sw_col = ThemeManager::parseHexColor(kTurfSwatches[i], pal.accent);
                const bool is_active = eqHexIgnoreCase(selected_obj->style.primary_color, kTurfSwatches[i]);
                const ImVec2 center(spos.x + swatch_sz * 0.5f, spos.y + swatch_sz * 0.5f);
                const float r = swatch_sz * 0.42f;

                tdl->AddCircleFilled(center, r, ThemePalette::toU32(sw_col), 20);
                if (is_active) {
                    tdl->AddCircle(center, r + 2.0f, ThemePalette::toU32(pal.accent), 20, 2.0f);
                } else if (hovered) {
                    tdl->AddCircle(center, r + 1.5f, ThemePalette::toU32(pal.text_primary), 20, 1.4f);
                } else {
                    tdl->AddCircle(center, r, ThemePalette::toU32(ImVec4(0.0f, 0.0f, 0.0f, 0.35f)), 20, 1.0f);
                }

                if (clicked) {
                    mini_toolbar_blocks_canvas = true;
                    const std::string chosen_hex(kTurfSwatches[i]);
                    commitStyleOrGeomEdit([&](telestration::GraphicObject& obj) {
                        obj.style.primary_color = chosen_hex;
                        if (obj.object_type == telestration::GraphicObjectType::ZonePolygon) {
                            obj.style.fill_color = chosen_hex;
                        }
                    });
                }
                if (hovered) {
                    ImGui::SetTooltip("%s (%s)", i18n.tr("mini_toolbar.color_tip").c_str(), kTurfSwatches[i]);
                }
                ImGui::PopID();
            }

            auto drawMiniDivider = [&]() {
                ImGui::SameLine(0.0f, 0.0f);
                ImGui::SetCursorPosY(row_y);
                const ImVec2 dpos = ImGui::GetCursorScreenPos();
                ImGui::Dummy(ImVec2(div_w, btn_h));
                const float dx = dpos.x + div_w * 0.5f;
                tdl->AddLine(
                    ImVec2(dx, dpos.y + 3.0f),
                    ImVec2(dx, dpos.y + btn_h - 3.0f),
                    ThemePalette::toU32(pal.border),
                    1.0f
                );
            };

            // 2. Context Toggle(s) by Object Type
            if (ctx_w_1 > 0.0f) {
                drawMiniDivider();
                ImGui::SameLine(0.0f, 0.0f);
                ImGui::SetCursorPosY(row_y);

                if (selected_obj->object_type == telestration::GraphicObjectType::ArrowPath) {
                    const bool is_dashed = selected_obj->style.dashed;
                    if (is_dashed) {
                        pushAccentButton(pal);
                    }
                    if (ImGui::Button((ctx_lbl_1 + "##MiniDash").c_str(), ImVec2(ctx_w_1, btn_h))) {
                        mini_toolbar_blocks_canvas = true;
                        commitStyleOrGeomEdit([](telestration::GraphicObject& obj) {
                            obj.style.dashed = !obj.style.dashed;
                        });
                    }
                    if (is_dashed) {
                        popAccentButton();
                    }

                    ImGui::SameLine(0.0f, gap);
                    ImGui::SetCursorPosY(row_y);
                    const auto* ar_ro = static_cast<const telestration::ArrowPathObject*>(selected_obj);
                    const bool is_curved = ar_ro->control_pt.has_value();
                    if (is_curved) {
                        pushAccentButton(pal);
                    }
                    if (ImGui::Button((ctx_lbl_2 + "##MiniCurve").c_str(), ImVec2(ctx_w_2, btn_h))) {
                        mini_toolbar_blocks_canvas = true;
                        commitStyleOrGeomEdit([](telestration::GraphicObject& obj) {
                            auto& ar = static_cast<telestration::ArrowPathObject&>(obj);
                            if (ar.control_pt.has_value()) {
                                ar.control_pt.reset();
                            } else {
                                const Vec2 mid{
                                    (ar.start_pt.x + ar.end_pt.x) * 0.5f,
                                    (ar.start_pt.y + ar.end_pt.y) * 0.5f
                                };
                                const float dx = ar.end_pt.x - ar.start_pt.x;
                                const float dy = ar.end_pt.y - ar.start_pt.y;
                                const float len = std::max(1.0f, std::hypot(dx, dy));
                                const float bend = len * 0.22f;
                                ar.control_pt = Vec2{
                                    mid.x - (dy / len) * bend,
                                    mid.y + (dx / len) * bend
                                };
                            }
                        });
                    }
                    if (is_curved) {
                        popAccentButton();
                    }
                } else if (selected_obj->object_type == telestration::GraphicObjectType::PlayerRing ||
                           selected_obj->object_type == telestration::GraphicObjectType::Spotlight) {
                    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));
                    if (ImGui::Button("-##MiniSizeDown", ImVec2(ctx_w_1, btn_h))) {
                        mini_toolbar_blocks_canvas = true;
                        commitStyleOrGeomEdit([](telestration::GraphicObject& obj) {
                            obj.style.diameter_m = std::clamp(obj.style.diameter_m - 0.5f, 0.5f, 25.0f);
                        });
                    }
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                        ImGui::SetTooltip("%s", i18n.tr("mini_toolbar.size_down").c_str());
                    }
                    ImGui::SameLine(0.0f, gap);
                    ImGui::SetCursorPosY(row_y);
                    if (ImGui::Button("+##MiniSizeUp", ImVec2(ctx_w_2, btn_h))) {
                        mini_toolbar_blocks_canvas = true;
                        commitStyleOrGeomEdit([](telestration::GraphicObject& obj) {
                            obj.style.diameter_m = std::clamp(obj.style.diameter_m + 0.5f, 0.5f, 25.0f);
                        });
                    }
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                        ImGui::SetTooltip("%s", i18n.tr("mini_toolbar.size_up").c_str());
                    }
                    ImGui::PopStyleVar();
                } else if (selected_obj->object_type == telestration::GraphicObjectType::ZonePolygon ||
                           selected_obj->object_type == telestration::GraphicObjectType::ConnectedLine) {
                    if (ImGui::Button((ctx_lbl_1 + "##MiniOpacity").c_str(), ImVec2(ctx_w_1, btn_h))) {
                        mini_toolbar_blocks_canvas = true;
                        commitStyleOrGeomEdit([](telestration::GraphicObject& obj) {
                            if (obj.style.opacity < 0.35f) {
                                obj.style.opacity = 0.45f;
                            } else if (obj.style.opacity < 0.55f) {
                                obj.style.opacity = 0.65f;
                            } else {
                                obj.style.opacity = 0.25f;
                            }
                        });
                    }
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                        ImGui::SetTooltip("%s", i18n.tr("mini_toolbar.opacity_cycle").c_str());
                    }
                    if (ctx_w_2 > 0.0f) {
                        ImGui::SameLine(0.0f, gap);
                        ImGui::SetCursorPosY(row_y);
                        const bool fill_on = selected_obj->style.fill_enabled;
                        if (fill_on) {
                            pushAccentButton(pal);
                        }
                        if (ImGui::Button((ctx_lbl_2 + "##MiniFill").c_str(), ImVec2(ctx_w_2, btn_h))) {
                            mini_toolbar_blocks_canvas = true;
                            commitStyleOrGeomEdit([](telestration::GraphicObject& obj) {
                                obj.style.fill_enabled = !obj.style.fill_enabled;
                            });
                        }
                        if (fill_on) {
                            popAccentButton();
                        }
                    }
                } else if (selected_obj->object_type == telestration::GraphicObjectType::TextCallout) {
                    if (mini_text_edit_open_) {
                        pushAccentButton(pal);
                    }
                    if (ImGui::Button((ctx_lbl_1 + "##MiniEditText").c_str(), ImVec2(ctx_w_1, btn_h))) {
                        mini_toolbar_blocks_canvas = true;
                        mini_text_edit_open_ = !mini_text_edit_open_;
                        if (mini_text_edit_open_) {
                            const auto* tc = static_cast<const telestration::TextCalloutObject*>(selected_obj);
                            std::snprintf(mini_text_edit_buf_, sizeof(mini_text_edit_buf_), "%s", tc->text.c_str());
                            mini_text_edit_obj_id_ = selected_obj->id;
                            mini_text_edit_focus_req_ = true;
                        }
                    }
                    if (mini_text_edit_open_) {
                        popAccentButton();
                    }
                }
            }

            // 3. Duplicate (Ctrl+D) & Delete (Del)
            drawMiniDivider();
            ImGui::SameLine(0.0f, 0.0f);
            ImGui::SetCursorPosY(row_y);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));
            if (ImGui::Button((std::string(icons::kLayers) + "##MiniDup").c_str(), ImVec2(icon_btn_w, btn_h))) {
                mini_toolbar_blocks_canvas = true;
                trigger_duplicate = true;
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("%s (Ctrl+D)", i18n.tr("mini_toolbar.duplicate_tip").c_str());
            }

            ImGui::SameLine(0.0f, gap);
            ImGui::SetCursorPosY(row_y);
            const ImVec4 del_bg(pal.semantic_negative.x, pal.semantic_negative.y, pal.semantic_negative.z, 0.18f);
            const ImVec4 del_hov(pal.semantic_negative.x, pal.semantic_negative.y, pal.semantic_negative.z, 0.34f);
            ImGui::PushStyleColor(ImGuiCol_Button, del_bg);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, del_hov);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.semantic_negative);
            ImGui::PushStyleColor(ImGuiCol_Text, pal.semantic_negative);
            if (ImGui::Button((std::string(icons::kX) + "##MiniDel").c_str(), ImVec2(icon_btn_w, btn_h))) {
                mini_toolbar_blocks_canvas = true;
                trigger_delete = true;
            }
            ImGui::PopStyleColor(4);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("%s (Del)", i18n.tr("mini_toolbar.delete_tip").c_str());
            }
            ImGui::PopStyleVar();
        }
        ImGui::EndChild();
        ImGui::PopStyleVar(5);
        ImGui::PopStyleColor(2);

        // Inline TextCallout quick-edit strip directly beneath/above the mini-toolbar when active.
        if (mini_text_edit_open_ &&
            !trigger_delete &&
            selected_obj->object_type == telestration::GraphicObjectType::TextCallout) {
            const float edit_w = std::min(std::round(280.0f * s), std::max(160.0f, img_size.x - 16.0f));
            const float edit_h = btn_h + pad_y * 2.0f;
            const float ex = std::clamp(pill_x, min_px, std::max(min_px, img_min.x + img_size.x - edit_w - 8.0f));
            float ey = pill_max.y + std::round(4.0f * s);
            if (ey + edit_h > img_min.y + img_size.y - 8.0f) {
                ey = std::max(img_min.y + 8.0f, pill_min.y - edit_h - std::round(4.0f * s));
            }
            if (mouse_pos.x >= ex && mouse_pos.x <= ex + edit_w &&
                mouse_pos.y >= ey && mouse_pos.y <= ey + edit_h) {
                mini_toolbar_blocks_canvas = true;
            }

            ImGui::SetCursorScreenPos(ImVec2(ex, ey));
            ImGui::PushStyleColor(ImGuiCol_ChildBg, pill_bg);
            ImGui::PushStyleColor(ImGuiCol_Border, pal.accent);
            ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, std::round(8.0f * s));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad_x, pad_y));
            if (ImGui::BeginChild(
                    "##MiniTextCalloutEdit",
                    ImVec2(edit_w, edit_h),
                    ImGuiChildFlags_Border,
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
                if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
                    mini_toolbar_blocks_canvas = true;
                }
                const float ok_w = std::round(56.0f * s);
                ImGui::SetNextItemWidth(std::max(60.0f, edit_w - pad_x * 2.0f - ok_w - gap));
                if (mini_text_edit_focus_req_) {
                    ImGui::SetKeyboardFocusHere();
                    mini_text_edit_focus_req_ = false;
                }
                const bool enter_pressed = ImGui::InputText(
                    "##MiniCalloutInput",
                    mini_text_edit_buf_,
                    sizeof(mini_text_edit_buf_),
                    ImGuiInputTextFlags_EnterReturnsTrue
                );
                ImGui::SameLine(0.0f, gap);
                pushAccentButton(pal);
                const bool ok_clicked = ImGui::Button(
                    (i18n.tr("mini_toolbar.apply_text") + "##MiniTextOk").c_str(),
                    ImVec2(ok_w, btn_h)
                );
                popAccentButton();

                if (enter_pressed || ok_clicked) {
                    mini_toolbar_blocks_canvas = true;
                    const std::string new_txt(mini_text_edit_buf_);
                    commitStyleOrGeomEdit([&](telestration::GraphicObject& obj) {
                        static_cast<telestration::TextCalloutObject&>(obj).text = new_txt;
                    });
                    mini_text_edit_open_ = false;
                } else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                    mini_text_edit_open_ = false;
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor(2);
        }

        if (trigger_duplicate && tele.on_duplicate_object) {
            tele.on_duplicate_object(target_obj_id);
        } else if (trigger_delete && tele.on_delete_object) {
            tele.on_delete_object(target_obj_id);
            selected_obj = nullptr;
        }
    }

    // 5. Direct Canvas Manipulation (Handles / Select / Move / Multi-Click / Create / Context Menu).
    if (mouse_in_img && !mini_toolbar_blocks_canvas && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        if (is_drafting_poly_) {
            cancelDraft();
        } else if (auto* hit = tele.scene_graph->hitTest(mouse_video_px, eval_ctx, current_time_ms_)) {
            context_menu_obj_id_ = hit->id;
            if (tele.selected_object_id != nullptr) {
                *tele.selected_object_id = hit->id;
            }
            ImGui::OpenPopup("##CanvasObjCtxMenu");
        }
    }

    ImGui::SetNextWindowSizeConstraints(ImVec2(std::round(180.0f * theme.dpiScale()), 0.0f), ImVec2(FLT_MAX, FLT_MAX));
    Ui::PushPopupStyle(theme);
    if (ImGui::BeginPopup("##CanvasObjCtxMenu")) {
        if (ImGui::MenuItem(i18n.tr("telestration.duplicate").c_str()) && tele.on_duplicate_object) {
            tele.on_duplicate_object(context_menu_obj_id_);
        }
        if (ImGui::MenuItem(i18n.tr("telestration.correct_position").c_str()) && tele.on_correct_position) {
            tele.on_correct_position(context_menu_obj_id_);
        }
        if (ImGui::MenuItem(i18n.tr("telestration.manual_mode").c_str()) && tele.on_toggle_manual_mode) {
            tele.on_toggle_manual_mode(context_menu_obj_id_, true);
        }
        if (ImGui::MenuItem(i18n.tr("telestration.save_as_state").c_str()) && tele.on_save_as_state) {
            tele.on_save_as_state(context_menu_obj_id_);
        }
        ImGui::Separator();
        if (ImGui::MenuItem(i18n.tr("telestration.delete_object").c_str()) && tele.on_delete_object) {
            tele.on_delete_object(context_menu_obj_id_);
        }
        ImGui::EndPopup();
    }
    Ui::PopPopupStyle();

    auto commitDraftPoly = [&]() {
        const size_t min_pts = (draft_tool_ == DrawingTool::ZonePolygon) ? 3u : 2u;
        if (draft_points_video_px_.size() >= min_pts && tele.on_create_poly_object) {
            const telestration::GraphicObjectType obj_type = (draft_tool_ == DrawingTool::ZonePolygon)
                ? telestration::GraphicObjectType::ZonePolygon
                : telestration::GraphicObjectType::ConnectedLine;
            tele.on_create_poly_object(obj_type, draft_points_video_px_);
        }
        cancelDraft();
    };

    if (is_drafting_poly_ && !ImGui::GetIO().WantTextInput) {
        if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) {
            commitDraftPoly();
        } else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            cancelDraft();
        }
    }

    if (mouse_in_img && !mini_toolbar_blocks_canvas && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsPopupOpen("##CanvasObjCtxMenu")) {
        if (tele.active_tool == DrawingTool::Select) {
            if (selected_obj != nullptr && hovered_handle_idx >= 0) {
                pre_drag_obj_json_ = selected_obj->toJson();
                is_dragging_handle_ = true;
                active_handle_index_ = hovered_handle_idx;
                drag_start_video_px_ = mouse_video_px;
                drag_last_video_px_ = mouse_video_px;
            } else if (selected_obj != nullptr && hovered_midpoint_promo) {
                pre_drag_obj_json_ = selected_obj->toJson();
                Vec2 native_pos = mouse_video_px;
                if (!selected_obj->usesScreenSpaceHandles() && eval_ctx.has3DHomography()) {
                    if (const auto p = eval_ctx.screenToPitch(mouse_video_px); p.has_value()) {
                        native_pos = *p;
                    }
                }
                const int promoted_idx = selected_obj->promoteMidpointHandle(native_pos, eval_ctx);
                if (promoted_idx >= 0) {
                    is_dragging_handle_ = true;
                    active_handle_index_ = promoted_idx;
                    drag_start_video_px_ = mouse_video_px;
                    drag_last_video_px_ = mouse_video_px;
                }
            } else {
                auto* hit = tele.scene_graph->hitTest(mouse_video_px, eval_ctx, current_time_ms_);
                if (tele.selected_object_id != nullptr) {
                    *tele.selected_object_id = (hit != nullptr) ? hit->id : std::string{};
                }
                if (hit != nullptr) {
                    pre_drag_obj_json_ = hit->toJson();
                    is_dragging_object_ = true;
                    drag_start_video_px_ = mouse_video_px;
                    drag_last_video_px_ = mouse_video_px;
                }
            }
        } else if (isMultiPointTool(tele.active_tool)) {
            if (is_drafting_poly_ && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                commitDraftPoly();
            } else {
                const bool close_poly =
                    is_drafting_poly_ &&
                    (draft_tool_ == DrawingTool::ZonePolygon) &&
                    (draft_points_video_px_.size() >= 3) &&
                    (std::hypot(mouse_pos.x - videoToScreen(draft_points_video_px_[0]).x,
                                mouse_pos.y - videoToScreen(draft_points_video_px_[0]).y) <= 12.0f);
                if (close_poly) {
                    commitDraftPoly();
                } else {
                    if (!is_drafting_poly_) {
                        is_drafting_poly_ = true;
                        draft_tool_ = tele.active_tool;
                        draft_points_video_px_.clear();
                    }
                    const bool dup_click =
                        !draft_points_video_px_.empty() &&
                        std::hypot(mouse_pos.x - videoToScreen(draft_points_video_px_.back()).x,
                                   mouse_pos.y - videoToScreen(draft_points_video_px_.back()).y) <= 4.0f;
                    if (!dup_click) {
                        draft_points_video_px_.push_back(mouse_video_px);
                    }
                }
            }
        } else {
            is_creating_drag_ = true;
            drag_start_video_px_ = mouse_video_px;
            drag_last_video_px_ = mouse_video_px;
        }
    }

    if (is_dragging_handle_ && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        active_snap_guides_.clear();
        if (selected_obj != nullptr && active_handle_index_ >= 0) {
            const auto siblings = tele.scene_graph->collectSiblingSnapBoxes(selected_obj->id, eval_ctx);
            const auto snap = telestration::SnappingGuides::snapPoint(mouse_video_px, vid_w, vid_h, siblings, 8.0f);
            active_snap_guides_ = snap.guides;
            const Vec2 target_px = snap.snapped_px;

            Vec2 native_pos = target_px;
            if (!selected_obj->usesScreenSpaceHandles() && eval_ctx.has3DHomography()) {
                if (const auto p = eval_ctx.screenToPitch(target_px); p.has_value()) {
                    native_pos = *p;
                }
            }
            selected_obj->setControlHandle(active_handle_index_, native_pos, eval_ctx);
            drag_last_video_px_ = target_px;
        }
    }

    if (is_dragging_handle_ && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        is_dragging_handle_ = false;
        active_handle_index_ = -1;
        active_snap_guides_.clear();
        if (selected_obj != nullptr && !pre_drag_obj_json_.is_null()) {
            const nlohmann::json after_json = selected_obj->toJson();
            if (after_json != pre_drag_obj_json_ && tele.on_commit_object_edit) {
                tele.on_commit_object_edit(selected_obj->id, pre_drag_obj_json_, after_json);
            } else if (tele.on_scene_committed) {
                tele.on_scene_committed();
            }
        }
        pre_drag_obj_json_ = nlohmann::json{};
    }

    if (is_dragging_object_ && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        active_snap_guides_.clear();
        if (tele.selected_object_id != nullptr && !tele.selected_object_id->empty()) {
            const auto siblings = tele.scene_graph->collectSiblingSnapBoxes(*tele.selected_object_id, eval_ctx);
            const auto snap = telestration::SnappingGuides::snapPoint(mouse_video_px, vid_w, vid_h, siblings, 8.0f);
            active_snap_guides_ = snap.guides;
            const Vec2 target_px = snap.snapped_px;

            const auto* obj_ptr = tele.scene_graph->findObject(*tele.selected_object_id);
            const bool screen_space = (obj_ptr != nullptr && obj_ptr->usesScreenSpaceHandles());
            Vec2 delta_coord{target_px.x - drag_last_video_px_.x, target_px.y - drag_last_video_px_.y};
            if (!screen_space && eval_ctx.has3DHomography()) {
                const auto p0 = eval_ctx.screenToPitch(drag_last_video_px_);
                const auto p1 = eval_ctx.screenToPitch(target_px);
                if (p0 && p1) {
                    delta_coord = Vec2{p1->x - p0->x, p1->y - p0->y};
                }
            }
            if (tele.on_move_object_delta && (std::abs(delta_coord.x) > 1e-4f || std::abs(delta_coord.y) > 1e-4f)) {
                tele.on_move_object_delta(*tele.selected_object_id, delta_coord);
            }
            drag_last_video_px_ = target_px;
        }
    }

    if (is_dragging_object_ && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        is_dragging_object_ = false;
        active_snap_guides_.clear();
        if (selected_obj != nullptr && !pre_drag_obj_json_.is_null()) {
            const nlohmann::json after_json = selected_obj->toJson();
            if (after_json != pre_drag_obj_json_ && tele.on_commit_object_edit) {
                tele.on_commit_object_edit(selected_obj->id, pre_drag_obj_json_, after_json);
            } else if (tele.on_scene_committed) {
                tele.on_scene_committed();
            }
        } else if (tele.on_scene_committed) {
            tele.on_scene_committed();
        }
        pre_drag_obj_json_ = nlohmann::json{};
    }

    if (is_creating_drag_ && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        is_creating_drag_ = false;
        active_snap_guides_.clear();
        const Vec2 end_px = snapped_create_end_px;
        if (tele.on_create_object) {
            telestration::GraphicObjectType obj_type = telestration::GraphicObjectType::PlayerRing;
            switch (tele.active_tool) {
                case DrawingTool::PlayerRing: obj_type = telestration::GraphicObjectType::PlayerRing; break;
                case DrawingTool::Spotlight: obj_type = telestration::GraphicObjectType::Spotlight; break;
                case DrawingTool::ArrowPath: obj_type = telestration::GraphicObjectType::ArrowPath; break;
                case DrawingTool::ZonePolygon: obj_type = telestration::GraphicObjectType::ZonePolygon; break;
                case DrawingTool::RulerMeasure: obj_type = telestration::GraphicObjectType::RulerMeasure; break;
                case DrawingTool::OffsideLine: obj_type = telestration::GraphicObjectType::OffsideLine; break;
                case DrawingTool::ConnectedLine: obj_type = telestration::GraphicObjectType::ConnectedLine; break;
                case DrawingTool::TextCallout: obj_type = telestration::GraphicObjectType::TextCallout; break;
                default: break;
            }
            tele.on_create_object(obj_type, drag_start_video_px_, end_px);
        }
    }
}

} // namespace replaylark
