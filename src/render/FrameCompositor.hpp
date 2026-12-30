#pragma once

#include "core/Types.hpp"
#include "render/GlContextManager.hpp"
#include "render/ShaderLibrary.hpp"
#include "telestration/SceneGraph.hpp"
#include "vision/TurfSegmentation.hpp"

#include <glad/glad.h>

#include <cstdint>
#include <vector>

namespace replaylark {

// RAII OpenGL Framebuffer Object + color texture attachment (Audit Gate A1).
class GlFramebuffer {
public:
    GlFramebuffer() noexcept = default;
    ~GlFramebuffer() noexcept { reset(); }

    GlFramebuffer(const GlFramebuffer&) = delete;
    GlFramebuffer& operator=(const GlFramebuffer&) = delete;

    GlFramebuffer(GlFramebuffer&& other) noexcept
        : fbo_(other.fbo_),
          color_tex_(std::move(other.color_tex_)),
          internal_format_(other.internal_format_) {
        other.fbo_ = 0;
        other.internal_format_ = 0;
    }

    GlFramebuffer& operator=(GlFramebuffer&& other) noexcept {
        if (this != &other) {
            reset();
            fbo_ = other.fbo_;
            color_tex_ = std::move(other.color_tex_);
            internal_format_ = other.internal_format_;
            other.fbo_ = 0;
            other.internal_format_ = 0;
        }
        return *this;
    }

    // Lazily allocates or resizes only when (width, height, internal_format) changes.
    bool ensureSize(int width, int height, GLenum internal_format, GLenum format, GLenum type);
    void reset() noexcept;

    GLuint fboId() const noexcept { return fbo_; }
    GLuint textureId() const noexcept { return color_tex_.id(); }
    int width() const noexcept { return color_tex_.width(); }
    int height() const noexcept { return color_tex_.height(); }
    bool valid() const noexcept { return fbo_ != 0 && color_tex_.valid(); }

private:
    GLuint fbo_ = 0;
    GlTexture color_tex_;
    GLenum internal_format_ = 0;
};

struct CompositorVideoInput {
    int width = 0;
    int height = 0;
    int pixel_format = 1; // 0 = NV12, 1 = YUV420P
    int color_space = 1;  // 0 = BT.601, 1 = BT.709
    int full_range = 0;   // 0 = limited, 1 = full

    const uint8_t* plane_y = nullptr;
    const uint8_t* plane_u = nullptr;
    const uint8_t* plane_v = nullptr;
    int stride_y = 0;
    int stride_u = 0;
    int stride_v = 0;

    // Optional pre-uploaded RGBA8 texture (bypasses Pass 1 YUV upload if non-zero).
    GLuint existing_rgb_tex = 0;
};

struct CompositorOptions {
    bool turf_keying_enabled = true;
    vision::TurfHsvParams turf_params;
    telestration::ColorRgba color_matte{0.0f, 0.0f, 0.0f, 0.0f};
    GLuint overlay_tex = 0;
    GLuint burnout_tex = 0;

    // Clip transition (0 = None, 1 = Crossfade, 2 = DipToBlack).
    GLuint transition_video_tex = 0;
    int transition_mode = 0;
    float transition_blend = 0.0f;

    // Optional explicit dimming override (if enabled, overrides scene->scene().dimming).
    bool override_dimming = false;
    telestration::SceneDimmingParams dimming;
    std::vector<telestration::DimmingCutout> dimming_cutouts;

    // Optional explicit magnifiers override (if non-empty, appended/used alongside scene magnifiers).
    std::vector<telestration::MagnifierRenderParams> magnifiers;

    // Cached Broadcast Lower-Third texture & normalized destination rect (x, y, w, h).
    GLuint lower_third_tex = 0;
    RectF lower_third_rect{0.0f, 0.0f, 0.0f, 0.0f};
    float lower_third_opacity = 1.0f;

    // Cached Club / Channel Watermark texture & normalized destination rect (x, y, w, h).
    GLuint watermark_tex = 0;
    RectF watermark_rect{0.0f, 0.0f, 0.0f, 0.0f};
    float watermark_opacity = 0.65f;

    // Keyframed Tactical Camera Zoom/Pan normalized crop rect (default = full frame).
    RectF camera_crop_rect{0.0f, 0.0f, 1.0f, 1.0f};
};

// 4-Pass OpenGL 3.3 Core Frame Compositor:
// Pass 1: YUV -> RGB (videoFbo)
// Pass 2: RGB -> R8 Turf Mask (turfMaskFbo; bypassed with 0 ms cost when disabled)
// Pass 3A/3B: 3D/2D Telestration & Offside Plane (telestrationFbo)
// Pass 4: Final Z-order Composite (finalOutputFbo)
class FrameCompositor {
public:
    FrameCompositor() = default;
    ~FrameCompositor() noexcept { shutdown(); }

    FrameCompositor(const FrameCompositor&) = delete;
    FrameCompositor& operator=(const FrameCompositor&) = delete;

    Result<void> initialize(ShaderLibrary& shaders);
    void shutdown() noexcept;

    bool isInitialized() const noexcept { return initialized_; }

    Result<void> renderFrame(
        const CompositorVideoInput& video,
        const telestration::SceneGraph* scene,
        int64_t scene_time_ms,
        const telestration::EvaluationContext& eval_ctx,
        const CompositorOptions& options = {}
    );

    GLuint outputTextureId() const noexcept { return final_output_fbo_.textureId(); }
    GLuint turfMaskTextureId() const noexcept { return turf_mask_fbo_.textureId(); }
    GLuint videoRgbTextureId() const noexcept { return video_fbo_.textureId(); }
    int width() const noexcept { return width_; }
    int height() const noexcept { return height_; }

private:
    bool ensureResources(int width, int height);
    void uploadYuvPlanes(const CompositorVideoInput& video);
    void runPass1YuvToRgb(const CompositorVideoInput& video);
    void runPass2TurfKey(GLuint video_rgb_tex, const vision::TurfHsvParams& params);
    void runPass3Telestration(
        const telestration::SceneGraph* scene,
        int64_t scene_time_ms,
        const telestration::EvaluationContext& eval_ctx,
        bool turf_key_active
    );
    void runPass4Composite(
        GLuint video_rgb_tex,
        const telestration::SceneGraph* scene,
        int64_t scene_time_ms,
        const telestration::EvaluationContext& eval_ctx,
        const CompositorOptions& options
    );

    bool initialized_ = false;
    int width_ = 0;
    int height_ = 0;

    // Non-owning cached shader program pointers owned by ShaderLibrary.
    const GlShaderProgram* prog_yuv_ = nullptr;
    const GlShaderProgram* prog_turf_key_ = nullptr;
    const GlShaderProgram* prog_telestration_3d_ = nullptr;
    const GlShaderProgram* prog_offside_plane_ = nullptr;
    const GlShaderProgram* prog_compositor_blend_ = nullptr;

    // RAII FBOs (lazily resized only on resolution change).
    GlFramebuffer video_fbo_;
    GlFramebuffer turf_mask_fbo_;
    GlFramebuffer telestration_fbo_;
    GlFramebuffer final_output_fbo_;

    // RAII YUV plane textures & 1x1 white fallback mask texture.
    GlTexture tex_y_;
    GlTexture tex_u_;
    GlTexture tex_v_;
    GlTexture white_1x1_tex_;

    // RAII VAO/VBO handles.
    GLuint fullscreen_vao_ = 0;
    GLuint mesh_vao_ = 0;
    GLuint mesh_vbo_ = 0;
    size_t mesh_vbo_capacity_bytes_ = 0;
};

} // namespace replaylark
