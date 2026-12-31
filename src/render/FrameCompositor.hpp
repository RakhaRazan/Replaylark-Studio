#pragma once

#include "core/Types.hpp"
#include "effects/EffectStack.hpp"
#include "render/GlContextManager.hpp"
#include "render/ShaderLibrary.hpp"
#include "render/TelestrationTextOverlay.hpp"
#include "render/Transform2D.hpp"
#include "telestration/SceneGraph.hpp"
#include "vision/TurfSegmentation.hpp"

#include <glad/glad.h>
#include <opencv2/core/mat.hpp>

#include <cmath>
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

struct UberColorGradeParams {
    bool active = false;
    float exposure = 0.0f;
    float brightness = 0.0f;
    float contrast = 1.0f;
    float saturation = 1.0f;
    float gamma = 1.0f;
    float temperature = 0.0f;
    float tint = 0.0f;

    bool isNeutral() const noexcept {
        return !active || (
            std::abs(exposure) < 1.0e-4f &&
            std::abs(brightness) < 1.0e-4f &&
            std::abs(contrast - 1.0f) < 1.0e-4f &&
            std::abs(saturation - 1.0f) < 1.0e-4f &&
            std::abs(gamma - 1.0f) < 1.0e-4f &&
            std::abs(temperature) < 1.0e-4f &&
            std::abs(tint) < 1.0e-4f
        );
    }
};

struct TransitionSuiteParams {
    bool active = false;
    int type = 0; // 0=Dissolve, 1=DipToBlack, 2=Wipe, 3=Slide, 4=Push
    float progress = 0.0f;
    float param0 = 0.0f; // direction (0..3) or lumaBurn (0/1)
    float param1 = 0.02f; // smoothstep feather
    GLuint to_tex = 0;
};

struct CompositorOptions {
    bool turf_keying_enabled = true;
    vision::TurfHsvParams turf_params;
    telestration::ColorRgba color_matte{0.0f, 0.0f, 0.0f, 0.0f};
    GLuint overlay_tex = 0;
    GLuint burnout_tex = 0;

    // Legacy clip transition (0 = None, 1 = Crossfade, 2 = DipToBlack).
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

    // Phase E5: Zero-VRAM Sideline Stabilization UV warp (applied FIRST on Source Video!)
    bool stab_enabled = false;
    Mat3x3 stab_uv_matrix = Mat3x3::identity();

    // Phase E4: Transform2D (applied AFTER 3D Homography + Turf Keying + Telestration)
    bool transform_2d_enabled = false;
    render::Transform2DParams transform_2d;

    // Phase E4: GLSL 3.30 Core Shader Suite (applied AFTER Transform2D, BEFORE Lower-Third/Watermark)
    UberColorGradeParams color_grade;
    float cas_sharpen_strength = 0.0f;
    float gaussian_blur_radius = 0.0f;
    TransitionSuiteParams transition_suite;

    // Phase E4: Dual-mode Gizmo overlay (drawn in GL inside gl_hwnd_ for child_hwnd_fallback)
    bool draw_gizmo_overlay = false;
    render::TransformGizmoGeometry gizmo_geom;
};

// OpenGL 3.30 Core Frame Compositor enforcing the locked E4 pipeline order:
// Source Video -> [E5 Stabilization Slot (identity hook)] -> 3D Pitch Homography + Turf Keying + Telestration
// -> Transform2D -> Uber Color Grade / CAS Sharpen / Separable Blur / Overlap Transitions
// -> Lower-Third / Watermark -> [Optional child_hwnd_fallback Gizmo Overlay].
class FrameCompositor {
public:
    FrameCompositor() = default;
    ~FrameCompositor() noexcept { shutdown(); }

    FrameCompositor(const FrameCompositor&) = delete;
    FrameCompositor& operator=(const FrameCompositor&) = delete;

    Result<void> initialize(ShaderLibrary& shaders);
    void shutdown() noexcept;

    bool isInitialized() const noexcept { return initialized_; }

    // Populates Transform2D + Uber Color Grade + CAS Sharpen + Gaussian Blur from E3 EffectStack.
    static void populateEffectsFromStack(
        CompositorOptions& opts,
        const effects::EffectStack& stack,
        effects::Ticks90k clip_local_ticks,
        int out_w,
        int out_h
    ) noexcept;

    // CPU fallback equivalent (cv::warpAffine + color grade + GaussianBlur + 5-transition blend)
    // for --force-cpu export parity.
    static void applyCpuEffectsFallback(
        cv::Mat& rgba_in_out,
        const CompositorOptions& options,
        const cv::Mat* transition_to_rgba = nullptr
    );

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
    uint64_t framesRendered() const noexcept { return frames_rendered_; }
    uint64_t neutralFastPathFrames() const noexcept { return neutral_fast_path_frames_; }
    size_t spriteCacheSize() const noexcept { return text_rasterizer_.spriteCacheSize(); }

private:
    struct UniformsYuv {
        GLint uPixelFormat = -1;
        GLint uColorSpace = -1;
        GLint uFullRange = -1;
        GLint uStabEnabled = -1;
        GLint u_stab_uv_matrix = -1;
        GLint uTexY = -1;
        GLint uTexU = -1;
        GLint uTexV = -1;
    };
    struct UniformsTurfKey {
        GLint uVideoTex = -1;
        GLint uHsvMin = -1;
        GLint uHsvMax = -1;
        GLint uSoftness = -1;
        GLint uKeyStrength = -1;
    };
    struct UniformsTelestration {
        GLint uHomographyInv = -1;
        GLint uVideoResolution = -1;
        GLint uUseHomography = -1;
        GLint uTurfMaskTex = -1;
        GLint uUseTurfKey = -1;
        GLint uPrimaryColor = -1;
        GLint uFillColor = -1;
        GLint uOpacity = -1;
        GLint uAnimProgress = -1;
        GLint uShapeType = -1;
        GLint uCutoff = -1;
        GLint uStrokeRatio = -1;
        GLint uDashed = -1;
    };
    struct UniformsComposite {
        GLint uStabApplyInComposite = -1;
        GLint u_stab_uv_matrix = -1;
        GLint uVideoTex = -1;
        GLint uTelestrationTex = -1;
        GLint uOverlayTex = -1;
        GLint uBurnoutTex = -1;
        GLint uTransitionVideoTex = -1;
        GLint uLowerThirdTex = -1;
        GLint uWatermarkTex = -1;
        GLint uVideoResolution = -1;
        GLint uCameraCropRect = -1;
        GLint uColorMatte = -1;
        GLint uHasOverlayTex = -1;
        GLint uHasBurnoutTex = -1;
        GLint uTransitionMode = -1;
        GLint uTransitionBlend = -1;
        GLint uDimmingEnabled = -1;
        GLint uDimmingOpacity = -1;
        GLint uDimmingFeatherPx = -1;
        GLint uDimmingCutoutCount = -1;
        GLint uDimmingCutouts = -1;
        GLint uMagnifierCount = -1;
        GLint uMagPos = -1;
        GLint uMagParams = -1;
        GLint uMagBorderColor = -1;
        GLint uHasLowerThirdTex = -1;
        GLint uLowerThirdRect = -1;
        GLint uLowerThirdOpacity = -1;
        GLint uHasWatermarkTex = -1;
        GLint uWatermarkRect = -1;
        GLint uWatermarkOpacity = -1;
    };
    struct UniformsTransform2D {
        GLint u_tex = -1;
        GLint u_invAffineRow0 = -1;
        GLint u_invAffineRow1 = -1;
        GLint u_inSize = -1;
        GLint u_outSize = -1;
        GLint u_cropBounds = -1;
        GLint u_opacity = -1;
    };
    struct UniformsColorGrade {
        GLint u_tex = -1;
        GLint u_exposure = -1;
        GLint u_brightness = -1;
        GLint u_contrast = -1;
        GLint u_saturation = -1;
        GLint u_gamma = -1;
        GLint u_temperature = -1;
        GLint u_tint = -1;
    };
    struct UniformsCas {
        GLint u_tex = -1;
        GLint u_texelSize = -1;
        GLint u_strength = -1;
    };
    struct UniformsBlur {
        GLint u_tex = -1;
        GLint u_texelSize = -1;
        GLint u_direction = -1;
        GLint u_radius = -1;
    };
    struct UniformsTransition {
        GLint u_from = -1;
        GLint u_to = -1;
        GLint u_progress = -1;
        GLint u_type = -1;
        GLint u_params = -1;
    };

    void cacheAllUniformLocations() noexcept;
    bool ensureResources(int width, int height);
    void uploadYuvPlanes(const CompositorVideoInput& video);
    void runPass1YuvToRgb(const CompositorVideoInput& video, const CompositorOptions& options);
    void runPass2TurfKey(GLuint video_rgb_tex, const vision::TurfHsvParams& params);
    void runPass3Telestration(
        const std::vector<telestration::RenderCommand>& cmds,
        const telestration::EvaluationContext& eval_ctx,
        bool turf_key_active
    );
    void runPass4Composite(
        GLuint target_fbo,
        GLuint video_rgb_tex,
        const telestration::SceneGraph* scene,
        int64_t scene_time_ms,
        const telestration::EvaluationContext& eval_ctx,
        const CompositorOptions& options,
        bool include_top_overlays,
        bool apply_stab_in_composite = false
    );
    void runPassTransform2D(GLuint src_tex, GLuint dst_fbo, const render::Transform2DParams& params);
    void runPassColorGrade(GLuint src_tex, GLuint dst_fbo, const UberColorGradeParams& grade);
    void runPassCasSharpen(GLuint src_tex, GLuint dst_fbo, float strength);
    void runPassGaussianBlur(GLuint src_tex, GLuint ping_fbo, GLuint ping_tex, GLuint dst_fbo, float radius);
    void runPassTransitionSuite(GLuint from_tex, GLuint dst_fbo, const TransitionSuiteParams& trans);
    void runPassTopOverlays(GLuint src_tex, GLuint dst_fbo, const CompositorOptions& options);
    void runPassGizmoOverlay(GLuint target_fbo, const render::TransformGizmoGeometry& geom);

    bool initialized_ = false;
    int width_ = 0;
    int height_ = 0;

    // Non-owning cached shader program pointers owned by ShaderLibrary.
    const GlShaderProgram* prog_yuv_ = nullptr;
    const GlShaderProgram* prog_turf_key_ = nullptr;
    const GlShaderProgram* prog_telestration_3d_ = nullptr;
    const GlShaderProgram* prog_offside_plane_ = nullptr;
    const GlShaderProgram* prog_compositor_blend_ = nullptr;
    const GlShaderProgram* prog_transform_2d_ = nullptr;
    const GlShaderProgram* prog_color_grade_ = nullptr;
    const GlShaderProgram* prog_cas_sharpen_ = nullptr;
    const GlShaderProgram* prog_gaussian_blur_ = nullptr;
    const GlShaderProgram* prog_transition_suite_ = nullptr;
    const GlShaderProgram* prog_gizmo_2d_ = nullptr;

    // RAII FBOs (lazily resized only on resolution change; <= 2 ping-pong RGBA8 FBOs:
    // effect_ping_fbo_ + final_output_fbo_).
    GlFramebuffer video_fbo_;
    GlFramebuffer turf_mask_fbo_;
    GlFramebuffer telestration_fbo_;
    GlFramebuffer effect_ping_fbo_;
    GlFramebuffer final_output_fbo_;

    // RAII YUV plane textures & 1x1 white fallback mask texture.
    GlTexture tex_y_;
    GlTexture tex_u_;
    GlTexture tex_v_;
    GLenum tex_u_internal_fmt_ = 0;
    GlTexture white_1x1_tex_;

    // Link-time cached uniform locations (ZERO glGetUniformLocation or string map lookups per frame).
    UniformsYuv u_yuv_;
    UniformsTurfKey u_turf_;
    UniformsTelestration u_tele_;
    UniformsTelestration u_offside_;
    UniformsComposite u_comp_;
    UniformsTransform2D u_xform_;
    UniformsColorGrade u_grade_;
    UniformsCas u_cas_;
    UniformsBlur u_blur_;
    UniformsTransition u_trans_;

    // Cached FreeType UTF-8 text overlay texture for live viewport TextCallout & RulerMeasure badges.
    render::TelestrationTextRasterizer text_rasterizer_;
    GlTexture text_overlay_tex_;
    int text_overlay_w_ = 0;
    int text_overlay_h_ = 0;
    std::string text_overlay_cache_key_;
    bool text_overlay_has_content_ = false;
    cv::Mat text_overlay_canvas_;

    // Reusable per-frame scratch buffers (zero heap allocation in 60 Hz hot loop).
    std::vector<telestration::RenderCommand> render_cmds_scratch_;
    std::vector<telestration::RenderCommand> text_cmds_scratch_;
    std::vector<telestration::DimmingCutout> cutouts_scratch_;
    std::vector<telestration::MagnifierRenderParams> mags_scratch_;
    std::vector<float> gizmo_line_verts_;
    std::vector<float> gizmo_tri_verts_;
    uint64_t frames_rendered_ = 0;
    uint64_t neutral_fast_path_frames_ = 0;

    // RAII VAO/VBO handles.
    GLuint fullscreen_vao_ = 0;
    GLuint mesh_vao_ = 0;
    GLuint mesh_vbo_ = 0;
    size_t mesh_vbo_capacity_bytes_ = 0;
    GLuint gizmo_vao_ = 0;
    GLuint gizmo_vbo_ = 0;
};

} // namespace replaylark
