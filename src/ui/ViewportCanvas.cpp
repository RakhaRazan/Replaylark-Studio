#include "ui/ViewportCanvas.hpp"

#include "core/Logger.hpp"
#include "core/PortablePaths.hpp"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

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

void ViewportCanvas::closeVideo() {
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
    if (!hasVideo()) {
        return;
    }
    if (isPlaying()) {
        pause();
    } else {
        play();
    }
}

void ViewportCanvas::play() {
    if (!hasVideo()) {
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
    if (!hasVideo()) {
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
    if (!hasVideo()) {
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
    if (!hasVideo()) {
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

    if (!hasVideo()) {
        return;
    }

    if (handle_shortcuts) {
        handleKeyboardShortcuts();
    }

    if (isPlaying() && !is_scrubbing_) {
        const TimecodeMs master_ms = audio_engine_.currentAudioTimeMs();
        if (duration_ms_ > 0 && master_ms >= duration_ms_) {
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
    bool* show_lineup_overlay
) {
    const ThemePalette& pal = theme.palette();
    const ImVec2 avail = ImGui::GetContentRegionAvail();

    if (!hasVideo()) {
        // Polished Empty State Card centered inside neutral video canvas.
        const ImVec2 card_sz(
            std::min(420.0f, std::max(260.0f, avail.x - 24.0f)),
            last_error_.empty() ? 195.0f : 235.0f
        );
        const ImVec2 cur = ImGui::GetCursorPos();
        ImGui::SetCursorPos(ImVec2(
            cur.x + std::max(0.0f, (avail.x - card_sz.x) * 0.5f),
            cur.y + std::max(8.0f, (avail.y - card_sz.y) * 0.5f)
        ));

        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.card);
        if (ImGui::BeginChild("##EmptyVideoCard", card_sz, ImGuiChildFlags_Border)) {
            ImGui::Dummy(ImVec2(1.0f, 8.0f));
            ImGui::PushFont(theme.fontBold());
            ImGui::TextUnformatted(i18n.tr("viewport.empty_title").c_str());
            ImGui::PopFont();
            ImGui::Spacing();

            ImGui::TextColored(
                pal.muted,
                "%s",
                i18n.tr("viewport.empty_hint").c_str()
            );

            if (!last_error_.empty()) {
                ImGui::Spacing();
                ImGui::TextColored(pal.negative, "%s", last_error_.c_str());
            }

            ImGui::Dummy(ImVec2(1.0f, 14.0f));
            pushAccentButton(pal);
            const std::string open_btn = i18n.tr("menus.file_import_video") + "##OpenMatchVideoBtn";
            if (ImGui::Button(open_btn.c_str(), ImVec2(card_sz.x - 24.0f, 36.0f))) {
                if (on_open_video_requested) {
                    on_open_video_requested();
                }
            }
            popAccentButton();
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
        return;
    }

    constexpr float kTransportHeight = 76.0f;
    const float video_area_h = std::max(80.0f, avail.y - kTransportHeight - 4.0f);

    // 1. Letterboxed 60 FPS GPU Video Canvas (95% neutral, zero color cast).
    ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.canvas);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    if (ImGui::BeginChild("##VideoFrameArea", ImVec2(avail.x, video_area_h), ImGuiChildFlags_None)) {
        const ImVec2 area = ImGui::GetContentRegionAvail();
        const float src_w = static_cast<float>(std::max(1, fbo_w_));
        const float src_h = static_cast<float>(std::max(1, fbo_h_));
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

        const ImTextureID tex_id = static_cast<ImTextureID>(static_cast<uintptr_t>(rgba_tex_));
        ImGui::Image(tex_id, ImVec2(draw_w, draw_h), ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f));
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
            togglePlayPause();
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    // 2. Transport Controls & Scrub Timeline Bar.
    ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.panel);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 6.0f));
    if (ImGui::BeginChild("##TransportBar", ImVec2(avail.x, kTransportHeight), ImGuiChildFlags_Border)) {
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

        ImGui::Spacing();

        // Row 2: Transport Buttons | Speed | Mute + Volume | Tabular-Mono Timecode.
        const std::string back5_lbl = "-5s##JumpBack5";
        if (ImGui::Button(back5_lbl.c_str(), ImVec2(38.0f, 26.0f))) {
            jumpSeconds(-5.0);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s (J)", i18n.tr("transport.jump_back_5s").c_str());
        }

        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::Button("<|##StepBack", ImVec2(32.0f, 26.0f))) {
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
            (playing ? i18n.tr("transport.pause") : i18n.tr("transport.play")) + "##PlayPauseBtn";
        if (ImGui::Button(play_lbl.c_str(), ImVec2(72.0f, 26.0f))) {
            togglePlayPause();
        }
        if (playing) {
            popAccentButton();
        }

        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::Button("|>##StepFwd", ImVec2(32.0f, 26.0f))) {
            stepFrame(1);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s (Right)", i18n.tr("transport.step_forward").c_str());
        }

        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::Button("+5s##JumpFwd5", ImVec2(38.0f, 26.0f))) {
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
        ImGui::PopItemWidth();

        // Mute toggle + Volume slider (0% - 100%).
        ImGui::SameLine(0.0f, 10.0f);
        const bool muted = audio_engine_.isMuted() || !audio_engine_.hasAudio();
        const std::string mute_lbl =
            (muted ? i18n.tr("transport.muted") : i18n.tr("transport.audio")) + "##MuteBtn";
        if (ImGui::Button(mute_lbl.c_str(), ImVec2(58.0f, 26.0f))) {
            if (audio_engine_.hasAudio()) {
                audio_engine_.setMuted(!audio_engine_.isMuted());
            }
        }

        ImGui::SameLine(0.0f, 6.0f);
        float vol_pct = audio_engine_.volume() * 100.0f;
        ImGui::PushItemWidth(76.0f);
        if (ImGui::SliderFloat("##VolumeSlider", &vol_pct, 0.0f, 100.0f, "%.0f%%")) {
            audio_engine_.setVolume(vol_pct / 100.0f);
            if (vol_pct > 0.0f && audio_engine_.isMuted()) {
                audio_engine_.setMuted(false);
            }
        }
        ImGui::PopItemWidth();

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

} // namespace replaylark
