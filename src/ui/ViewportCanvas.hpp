#pragma once

#include "core/HardwareCapabilities.hpp"
#include "core/LocalizationManager.hpp"
#include "core/SettingsManager.hpp"
#include "core/Types.hpp"
#include "media/AudioEngine.hpp"
#include "media/ProxyGenerator.hpp"
#include "media/ThumbnailStripGen.hpp"
#include "media/VideoDecoder.hpp"
#include "render/FrameCompositor.hpp"
#include "render/GlContextManager.hpp"
#include "render/ShaderLibrary.hpp"
#include "telestration/SceneGraph.hpp"
#include "telestration/SnappingGuides.hpp"
#include "ui/DrawingToolbar.hpp"
#include "ui/ThemeManager.hpp"
#include "vision/ByteTracker.hpp"
#include "vision/HomographySolver.hpp"
#include "vision/PitchModel.hpp"

#include <glad/glad.h>

#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

namespace replaylark {

struct TelestrationOverlayState {
    telestration::SceneGraph* scene_graph = nullptr;
    DrawingTool active_tool = DrawingTool::Select;
    std::string* selected_object_id = nullptr;
    UnitSystem unit_system = UnitSystem::Metric;

    // Calibration state
    bool* is_calibrating = nullptr;
    vision::PitchModel* pitch_model = nullptr;
    std::vector<vision::PointCorrespondence>* calib_points = nullptr;
    bool* has_homography = nullptr;
    Mat3x3* H_img_to_pitch = nullptr;
    Mat3x3* H_pitch_to_img = nullptr;
    std::function<std::optional<Vec2>(const std::string&)> entity_foot_resolver;

    // Callbacks (for CommandStack undo/redo + ProjectDatabase persistence)
    std::function<void(telestration::GraphicObjectType, Vec2, Vec2)> on_create_object;
    std::function<void(telestration::GraphicObjectType, const std::vector<Vec2>&)> on_create_poly_object;
    std::function<void(const std::string&, Vec2)> on_move_object_delta;
    std::function<void(const std::string&, const nlohmann::json&, const nlohmann::json&)> on_commit_object_edit;
    std::function<void()> on_scene_committed;
    std::function<void(const std::string&)> on_duplicate_object;
    std::function<void(const std::string&)> on_delete_object;
    std::function<void(const std::string&)> on_correct_position;
    std::function<void(const std::string&, bool)> on_toggle_manual_mode;
    std::function<void(const std::string&)> on_save_as_state;
    std::function<void()> on_auto_detect_pitch;
    std::function<void()> on_calibration_changed;
    std::function<void(const std::string&)> on_switch_pitch_blueprint;

    // Optional AI multi-player detected boxes for 1-click tool attachment.
    const std::vector<vision::TrackedObject>* detected_players = nullptr;
    std::function<void(const vision::TrackedObject&)> on_click_detected_player;

    // Interactive "Correct Position" click-to-reanchor mode.
    bool* is_correcting_position = nullptr;
    std::function<void(Vec2)> on_correct_position_click;
};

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
        bool* show_lineup_overlay = nullptr,
        TelestrationOverlayState* telestration = nullptr
    );

    // Playback controls.
    void togglePlayPause();
    void play();
    void pause();
    void stepFrame(int64_t delta);
    void jumpSeconds(double delta_sec);
    void seekToTimeMs(TimecodeMs ms);
    void setPlaybackRate(double rate);
    bool isLooping() const noexcept { return loop_playback_; }
    void setLooping(bool loop) noexcept { loop_playback_ = loop; }
    bool isDraftingMultiPoint() const noexcept { return is_drafting_poly_; }
    void cancelDraft() noexcept {
        is_drafting_poly_ = false;
        draft_points_video_px_.clear();
    }

    // Optional live RGBA frame override (used by Workspace 2 when playhead enters a board2d strip).
    void setOverrideFrameRgba(const uint8_t* rgba, int width, int height);
    void clearOverrideFrame() noexcept;
    bool hasOverrideFrame() const noexcept { return has_override_frame_ && override_tex_.valid(); }

    bool hasVideo() const noexcept { return video_decoder_.isOpen(); }
    bool isPlaying() const noexcept { return audio_engine_.isPlaying(); }
    bool isShaderAndFboReady() const noexcept {
        return yuv_shader_ != nullptr && yuv_shader_->valid() && fbo_ != 0 && rgba_tex_ != 0;
    }
    bool isCompositorReady() const noexcept { return compositor_.isInitialized(); }
    GLuint outputTextureId() const noexcept {
        if (has_override_frame_ && override_tex_.valid()) {
            return override_tex_.id();
        }
        return compositor_.outputTextureId() != 0 ? compositor_.outputTextureId() : rgba_tex_;
    }
    int videoFrameWidth() const noexcept {
        return (has_override_frame_ && override_tex_.valid()) ? override_tex_.width() : fbo_w_;
    }
    int videoFrameHeight() const noexcept {
        return (has_override_frame_ && override_tex_.valid()) ? override_tex_.height() : fbo_h_;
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
    void renderTelestrationOverlay(
        const ThemeManager& theme,
        const LocalizationManager& i18n,
        const ImVec2& img_min,
        const ImVec2& img_size,
        TelestrationOverlayState& tele
    );

    const GlShaderProgram* yuv_shader_ = nullptr;
    FrameCompositor compositor_;
    GLuint quad_vao_ = 0;

    // Interactive canvas drag & calibration state
    bool is_dragging_object_ = false;
    bool is_dragging_handle_ = false;
    int active_handle_index_ = -1;
    nlohmann::json pre_drag_obj_json_;
    bool is_creating_drag_ = false;
    Vec2 drag_start_video_px_{};
    Vec2 drag_last_video_px_{};
    bool is_drafting_poly_ = false;
    DrawingTool draft_tool_ = DrawingTool::Select;
    std::vector<Vec2> draft_points_video_px_;
    std::vector<telestration::SnapGuideLine> active_snap_guides_;
    bool pending_calib_video_pt_ = false;
    Vec2 pending_calib_px_{};
    std::string context_menu_obj_id_;
    bool mini_text_edit_open_ = false;
    bool mini_text_edit_focus_req_ = false;
    std::string mini_text_edit_obj_id_;
    char mini_text_edit_buf_[256] = "";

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

    // Optional RGBA override texture (e.g. Workspace 2 preview of an inserted 2D board strip).
    GlTexture override_tex_;
    bool has_override_frame_ = false;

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
    bool loop_playback_ = false;
    bool is_scrubbing_ = false;
    bool was_playing_before_scrub_ = false;
    bool initialized_ = false;
};

} // namespace replaylark
