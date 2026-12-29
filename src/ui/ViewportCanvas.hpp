#pragma once

#include "core/HardwareCapabilities.hpp"
#include "core/LocalizationManager.hpp"
#include "core/SettingsManager.hpp"
#include "core/Types.hpp"
#include "media/AudioEngine.hpp"
#include "media/ProxyGenerator.hpp"
#include "media/ThumbnailStripGen.hpp"
#include "media/VideoDecoder.hpp"
#include "render/GlContextManager.hpp"
#include "render/ShaderLibrary.hpp"
#include "ui/ThemeManager.hpp"

#include <glad/glad.h>

#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

namespace replaylark {

// 60 FPS GPU-accelerated video viewport with rotating PBO uploads, YUV-to-RGB FBO pass,
// WASAPI audio sync, and localized transport controls.
// Shared between Workspace 1 (Tagging) and Workspace 2 (Video Editor).
class ViewportCanvas {
public:
    ViewportCanvas() = default;
    ~ViewportCanvas();

    ViewportCanvas(const ViewportCanvas&) = delete;
    ViewportCanvas& operator=(const ViewportCanvas&) = delete;

    // Compiles video_yuv_to_rgb shader, initializes default RGBA FBO, VAO, PBOs, and WASAPI audio.
    Result<void> initialize(ShaderLibrary& shaders);
    void shutdown() noexcept;

    // Opens a match video file (.mp4, .mov, .mkv, .avi, .ts, .m2ts, .mts, .mxf, .webm, etc.).
    Result<void> openVideo(
        const std::filesystem::path& path,
        const HardwareCapabilities& hw,
        const StudioSettings& settings,
        const std::filesystem::path& cache_root = {}
    );
    void closeVideo();

    // Seamlessly toggles playback between 720p proxy and original source without timecode drift.
    Result<void> toggleProxyPlayback(
        const HardwareCapabilities& hw,
        const StudioSettings& settings
    );

    // Live-applies Settings 03 ring buffer / hardware updates.
    void applyHardwareSettings(const StudioSettings& settings);

    // Advances playback clock, fetches next frame from VideoDecoder, and updates GPU FBO.
    void update(bool handle_shortcuts = true);

    // Renders the video canvas (or Empty State Card) + localized transport controls inside the current ImGui child.
    void render(
        const ThemeManager& theme,
        const LocalizationManager& i18n,
        const std::function<void()>& on_open_video_requested,
        bool* show_lineup_overlay = nullptr
    );

    // Playback controls.
    void togglePlayPause();
    void play();
    void pause();
    void stepFrame(int64_t delta);
    void jumpSeconds(double delta_sec);
    void seekToTimeMs(TimecodeMs ms);
    void setPlaybackRate(double rate);

    bool hasVideo() const noexcept { return video_decoder_.isOpen(); }
    bool isPlaying() const noexcept { return audio_engine_.isPlaying(); }
    bool isShaderAndFboReady() const noexcept {
        return yuv_shader_ != nullptr && yuv_shader_->valid() && fbo_ != 0 && rgba_tex_ != 0;
    }

    TimecodeMs currentTimeMs() const noexcept { return current_time_ms_; }
    TimecodeMs durationMs() const noexcept { return duration_ms_; }
    double videoFps() const noexcept { return video_decoder_.mediaInfo().fps(); }
    Result<bool> captureCurrentFrameRgba(
        std::vector<uint8_t>& out_rgba,
        int& out_w,
        int& out_h
    ) const;
    std::string formattedTimecode() const;
    std::string activeDecoderLabel(const HardwareCapabilities& hw) const;
    std::string proxyStatusText() const;
    bool canToggleProxy() const;
    bool isUsingProxy() const noexcept { return using_proxy_; }
    std::filesystem::path activeProxyPath() const;
    const std::filesystem::path& originalSourcePath() const noexcept { return original_source_path_; }
    const std::filesystem::path& loadedVideoPath() const noexcept { return loaded_path_; }
    const std::string& lastErrorMessage() const noexcept { return last_error_; }

    static std::string formatTimecodeFf(TimecodeMs ms, double fps);

private:
    Result<void> ensureRgbaFbo(int width, int height);
    void ensureYuvTextures(int width, int height, media::VideoPixelFormat fmt);
    void uploadAndConvertFrame(const media::DecodedVideoFrame& frame);
    void uploadPlaneWithPbo(
        GLuint tex_id,
        GLuint pbo_id,
        int width,
        int height,
        GLenum format,
        const uint8_t* data,
        size_t byte_size
    );
    void handleKeyboardShortcuts();
    void releaseVideoGlResources() noexcept;

    const GlShaderProgram* yuv_shader_ = nullptr;
    GLuint quad_vao_ = 0;

    // Pooled YUV textures.
    GLuint tex_y_ = 0;
    GLuint tex_u_ = 0;
    GLuint tex_v_ = 0;
    int yuv_tex_w_ = 0;
    int yuv_tex_h_ = 0;
    media::VideoPixelFormat yuv_tex_fmt_ = media::VideoPixelFormat::YUV420P;

    // Two rotating PBOs per plane for stall-free streaming uploads.
    std::array<GLuint, 2> pbo_y_{0, 0};
    std::array<GLuint, 2> pbo_u_{0, 0};
    std::array<GLuint, 2> pbo_v_{0, 0};
    size_t pbo_index_ = 0;

    // Output RGBA FBO texture rendered by video_yuv_to_rgb shader.
    GLuint fbo_ = 0;
    GLuint rgba_tex_ = 0;
    int fbo_w_ = 0;
    int fbo_h_ = 0;

    media::VideoDecoder video_decoder_;
    media::AudioEngine audio_engine_;
    media::ProxyGenerator proxy_gen_;
    media::ThumbnailStripGen thumb_gen_;
    std::vector<GlTexture> strip_thumb_textures_;

    std::filesystem::path original_source_path_;
    std::filesystem::path loaded_path_;
    bool using_proxy_ = false;
    std::string last_error_;
    std::shared_ptr<const media::DecodedVideoFrame> current_frame_;
    int64_t uploaded_frame_index_ = -1;
    TimecodeMs current_time_ms_ = 0;
    TimecodeMs duration_ms_ = 0;
    double playback_rate_ = 1.0;
    bool is_scrubbing_ = false;
    bool was_playing_before_scrub_ = false;
    bool initialized_ = false;
};

} // namespace replaylark
