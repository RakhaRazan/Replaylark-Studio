#pragma once

#include "board2d/BoardDocument.hpp"
#include "core/HardwareCapabilities.hpp"
#include "core/Types.hpp"
#include "render/FrameCompositor.hpp"
#include "render/GlContextManager.hpp"
#include "render/ShaderLibrary.hpp"
#include "telestration/SceneGraph.hpp"
#include "timeline/SequenceModel.hpp"
#include "vision/PitchModel.hpp"
#include "vision/VideoStabilizer.hpp"

#include <glad/glad.h>
#include <opencv2/core/mat.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace replaylark::media {
class VideoDecoder;
}

namespace replaylark::render {

struct OffscreenRenderContext {
    // Maps media_id -> original high-resolution media file path (never 720p proxy when original exists).
    std::unordered_map<std::string, std::filesystem::path> media_paths;

    // Maps drawing_scene_id (or strip_id) -> SceneGraph for telestration rendering.
    std::unordered_map<std::string, const telestration::SceneGraph*> scenes_by_id;

    // Maps board2d_doc_id -> BoardDocument for seamless on-the-fly 2D board strip rendering.
    std::unordered_map<std::string, const board2d::BoardDocument*> board2d_docs_by_id;

    // Maps drawing_scene_id (or strip_id) -> calibrated image-to-pitch homography at editing resolution.
    std::unordered_map<std::string, Mat3x3> homography_img_to_pitch;
    int homography_edit_width = 1280;
    int homography_edit_height = 720;

    const vision::PitchModel* pitch_model = nullptr;
    std::filesystem::path project_dir;
    std::filesystem::path assets_dir;
    HardwareCapabilities hw_caps;

    // Optional burnout overlay (timecode and/or analyst label).
    bool show_burnout_timecode = false;
    std::string burnout_label;

    // Phase E5: Optional map of strip_id -> precomputed 2-Pass Sideline Stabilization trajectory.
    std::unordered_map<std::string, vision::StabTrajectory> stab_trajectories;

    // Optional synthetic RGBA video frame generator for headless self-tests or procedural clips.
    std::function<bool(
        const timeline::TimelineStrip& strip,
        TimecodeMs source_ms,
        int target_w,
        int target_h,
        cv::Mat& out_rgba
    )> synthetic_video_provider;
};

// Full-resolution GPU offscreen renderer independent of UI viewport size or 720p proxy preview.
// Uses FrameCompositor 4-pass GPU pipeline, FreeType text rasterization, homography resolution
// scaling, and double-buffered OpenGL PBOs (GL_PIXEL_PACK_BUFFER) for stall-free RGBA readback.
class OffscreenRenderer {
public:
    OffscreenRenderer();
    ~OffscreenRenderer() noexcept;

    OffscreenRenderer(const OffscreenRenderer&) = delete;
    OffscreenRenderer& operator=(const OffscreenRenderer&) = delete;

    Result<void> initialize(ShaderLibrary& shaders, int target_width, int target_height);
    void shutdown() noexcept;

    bool isInitialized() const noexcept { return initialized_; }
    int targetWidth() const noexcept { return target_width_; }
    int targetHeight() const noexcept { return target_height_; }

    // Renders sequence at timeline_ms into a top-down RGBA8 buffer (target_width * target_height * 4).
    Result<void> renderFrameRgba(
        const timeline::SequenceModel& sequence,
        TimecodeMs timeline_ms,
        const OffscreenRenderContext& ctx,
        std::vector<uint8_t>& out_rgba
    );

    // Renders a single full-resolution frame and writes atomically to .png or .jpg.
    Result<void> renderSingleFrameToImage(
        const timeline::SequenceModel& sequence,
        TimecodeMs timeline_ms,
        const OffscreenRenderContext& ctx,
        const std::filesystem::path& out_path
    );

    GLuint lastOutputTextureId() const noexcept { return compositor_.outputTextureId(); }

private:
    struct FreeTypeImpl;

    bool ensurePboResources(int width, int height);
    void releasePboResources() noexcept;
    Result<void> readbackOutputRgba(std::vector<uint8_t>& out_rgba);

    void uploadRgbaTexture(GlTexture& tex, const uint8_t* rgba, int w, int h);
    bool decodeStripFrameToRgba(
        const timeline::TimelineStrip& strip,
        TimecodeMs timeline_ms,
        const OffscreenRenderContext& ctx,
        cv::Mat& out_rgba
    );
    void ensureLowerThirdTexture(const timeline::LowerThirdSpec& lt);
    bool ensureWatermarkTexture(
        const timeline::ProjectWatermark& wm,
        const OffscreenRenderContext& ctx
    );
    media::VideoDecoder* getOrOpenDecoder(
        const std::string& media_id,
        const std::filesystem::path& path,
        const HardwareCapabilities& hw_caps
    );
    const cv::Mat* getOrLoadLogoRgba(const std::filesystem::path& path);

    void renderTextOntoBuffer(
        cv::Mat& canvas_rgba,
        const std::string& text,
        float font_size_px,
        const std::string& color_hex,
        bool drop_shadow,
        const std::string& shadow_hex,
        Vec2 pos_norm,
        const std::string& horizontal_align
    );

    bool initialized_ = false;
    int target_width_ = 0;
    int target_height_ = 0;

    FrameCompositor compositor_;
    std::unique_ptr<FreeTypeImpl> ft_;

    // Double-buffered OpenGL PBOs and readback FBO (Audit Gate A1).
    GLuint pbo_ids_[2] = {0, 0};
    int pbo_index_ = 0;
    size_t pbo_byte_size_ = 0;
    GLuint readback_fbo_ = 0;

    // Reusable RGBA textures for synthetic/blank video, Track 4 overlays, burnout, transitions, lower-third & watermark.
    GlTexture blank_video_tex_;
    GlTexture synthetic_video_tex_;
    GlTexture transition_video_tex_;
    GlTexture overlay_tex_;
    GlTexture burnout_tex_;
    GlTexture lower_third_tex_;
    uint64_t cached_lower_third_hash_ = 0;
    GlTexture watermark_tex_;
    std::string cached_watermark_path_;
    int cached_watermark_w_ = 0;
    int cached_watermark_h_ = 0;

    // Cached original-resolution VideoDecoders and RGBA logos for the render session.
    std::unordered_map<std::string, std::unique_ptr<media::VideoDecoder>> decoders_;
    std::unordered_map<std::string, cv::Mat> logo_cache_;

    std::vector<uint8_t> flip_scratch_;
};

} // namespace replaylark::render
