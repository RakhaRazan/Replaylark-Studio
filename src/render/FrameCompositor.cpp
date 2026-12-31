#include "render/FrameCompositor.hpp"

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <array>
#include <cmath>

namespace replaylark {

namespace {

inline void setLoc1i(GLint loc, int v) noexcept {
    if (loc >= 0) glUniform1i(loc, v);
}

inline void setLoc1f(GLint loc, float v) noexcept {
    if (loc >= 0) glUniform1f(loc, v);
}

inline void setLoc2f(GLint loc, float x, float y) noexcept {
    if (loc >= 0) glUniform2f(loc, x, y);
}

inline void setLoc3f(GLint loc, float x, float y, float z) noexcept {
    if (loc >= 0) glUniform3f(loc, x, y, z);
}

inline void setLoc4f(GLint loc, float r, float g, float b, float a) noexcept {
    if (loc >= 0) glUniform4f(loc, r, g, b, a);
}

inline void setLocMat3RowMajor(GLint loc, const Mat3x3& mat) noexcept {
    if (loc >= 0) {
        // GL_TRUE transposes row-major Mat3x3::m into OpenGL column-major mat3.
        glUniformMatrix3fv(loc, 1, GL_TRUE, mat.m.data());
    }
}

} // namespace

bool GlFramebuffer::ensureSize(
    int width,
    int height,
    GLenum internal_format,
    GLenum format,
    GLenum type
) {
    if (width <= 0 || height <= 0) {
        return false;
    }
    if (valid() &&
        color_tex_.width() == width &&
        color_tex_.height() == height &&
        internal_format_ == internal_format) {
        return true;
    }

    reset();

    GLuint tex_id = 0;
    glGenTextures(1, &tex_id);
    glBindTexture(GL_TEXTURE_2D, tex_id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(internal_format), width, height, 0, format, type, nullptr);
    glBindTexture(GL_TEXTURE_2D, 0);

    color_tex_.assign(tex_id, width, height);
    internal_format_ = internal_format;

    glGenFramebuffers(1, &fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color_tex_.id(), 0);
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    if (status != GL_FRAMEBUFFER_COMPLETE) {
        reset();
        return false;
    }
    return true;
}

void GlFramebuffer::reset() noexcept {
    if (fbo_ != 0) {
        glDeleteFramebuffers(1, &fbo_);
        fbo_ = 0;
    }
    color_tex_.reset();
    internal_format_ = 0;
}

Result<void> FrameCompositor::initialize(ShaderLibrary& shaders) {
    shutdown();

    auto p_yuv = shaders.getOrLoad("video_yuv_to_rgb", "video_yuv_to_rgb.vert", "video_yuv_to_rgb.frag");
    if (!p_yuv.ok()) {
        return Result<void>::failure(p_yuv.error().code, p_yuv.error().message);
    }
    auto p_turf = shaders.getOrLoad("pitch_turf_key", "video_yuv_to_rgb.vert", "pitch_turf_key.frag");
    if (!p_turf.ok()) {
        return Result<void>::failure(p_turf.error().code, p_turf.error().message);
    }
    auto p_tele = shaders.getOrLoad("telestration_3d", "telestration_3d.vert", "telestration_3d.frag");
    if (!p_tele.ok()) {
        return Result<void>::failure(p_tele.error().code, p_tele.error().message);
    }
    auto p_offside = shaders.getOrLoad("offside_plane", "telestration_3d.vert", "offside_plane.frag");
    if (!p_offside.ok()) {
        return Result<void>::failure(p_offside.error().code, p_offside.error().message);
    }
    auto p_blend = shaders.getOrLoad("compositor_blend", "video_yuv_to_rgb.vert", "compositor_blend.frag");
    if (!p_blend.ok()) {
        return Result<void>::failure(p_blend.error().code, p_blend.error().message);
    }
    auto p_xform = shaders.getOrLoad("transform_2d", "video_yuv_to_rgb.vert", "transform_2d.frag");
    if (!p_xform.ok()) {
        return Result<void>::failure(p_xform.error().code, p_xform.error().message);
    }
    auto p_grade = shaders.getOrLoad("color_grade_uber", "video_yuv_to_rgb.vert", "color_grade_uber.frag");
    if (!p_grade.ok()) {
        return Result<void>::failure(p_grade.error().code, p_grade.error().message);
    }
    auto p_cas = shaders.getOrLoad("cas_sharpen", "video_yuv_to_rgb.vert", "cas_sharpen.frag");
    if (!p_cas.ok()) {
        return Result<void>::failure(p_cas.error().code, p_cas.error().message);
    }
    auto p_blur = shaders.getOrLoad("gaussian_blur_sep", "video_yuv_to_rgb.vert", "gaussian_blur_sep.frag");
    if (!p_blur.ok()) {
        return Result<void>::failure(p_blur.error().code, p_blur.error().message);
    }
    auto p_trans = shaders.getOrLoad("transition_suite", "video_yuv_to_rgb.vert", "transition_suite.frag");
    if (!p_trans.ok()) {
        return Result<void>::failure(p_trans.error().code, p_trans.error().message);
    }
    auto p_gizmo = shaders.getOrLoad("gizmo_2d", "gizmo_2d.vert", "gizmo_2d.frag");
    if (!p_gizmo.ok()) {
        return Result<void>::failure(p_gizmo.error().code, p_gizmo.error().message);
    }

    prog_yuv_ = p_yuv.value();
    prog_turf_key_ = p_turf.value();
    prog_telestration_3d_ = p_tele.value();
    prog_offside_plane_ = p_offside.value();
    prog_compositor_blend_ = p_blend.value();
    prog_transform_2d_ = p_xform.value();
    prog_color_grade_ = p_grade.value();
    prog_cas_sharpen_ = p_cas.value();
    prog_gaussian_blur_ = p_blur.value();
    prog_transition_suite_ = p_trans.value();
    prog_gizmo_2d_ = p_gizmo.value();
    cacheAllUniformLocations();

    // Pre-allocate hot-loop scratch buffers once (zero per-frame heap alloc).
    render_cmds_scratch_.reserve(64);
    text_cmds_scratch_.reserve(16);
    cutouts_scratch_.reserve(8);
    mags_scratch_.reserve(4);
    gizmo_line_verts_.reserve(96);
    gizmo_tri_verts_.reserve(648);
    frames_rendered_ = 0;
    neutral_fast_path_frames_ = 0;

    glGenVertexArrays(1, &fullscreen_vao_);

    glGenVertexArrays(1, &mesh_vao_);
    glGenBuffers(1, &mesh_vbo_);
    glBindVertexArray(mesh_vao_);
    glBindBuffer(GL_ARRAY_BUFFER, mesh_vbo_);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(
        0, 2, GL_FLOAT, GL_FALSE,
        sizeof(telestration::RenderMeshVertex),
        reinterpret_cast<const void*>(0)
    );
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(
        1, 2, GL_FLOAT, GL_FALSE,
        sizeof(telestration::RenderMeshVertex),
        reinterpret_cast<const void*>(sizeof(float) * 2)
    );
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindVertexArray(0);

    // Lightweight 2D Gizmo overlay VAO/VBO (pos_ndc: vec2, color_rgba: vec4)
    glGenVertexArrays(1, &gizmo_vao_);
    glGenBuffers(1, &gizmo_vbo_);
    glBindVertexArray(gizmo_vao_);
    glBindBuffer(GL_ARRAY_BUFFER, gizmo_vbo_);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(float) * 6, reinterpret_cast<const void*>(0));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(float) * 6, reinterpret_cast<const void*>(sizeof(float) * 2));
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindVertexArray(0);

    // Create 1x1 white fallback texture for when turf keying is bypassed.
    GLuint white_id = 0;
    glGenTextures(1, &white_id);
    glBindTexture(GL_TEXTURE_2D, white_id);
    const uint8_t white_px[4] = {255, 255, 255, 255};
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, 1, 1, 0, GL_RED, GL_UNSIGNED_BYTE, white_px);
    glBindTexture(GL_TEXTURE_2D, 0);
    white_1x1_tex_.assign(white_id, 1, 1);

    initialized_ = true;
    ++frames_rendered_;
    return Result<void>::success();
}

void FrameCompositor::cacheAllUniformLocations() noexcept {
    auto loc = [](const GlShaderProgram* p, const char* name) noexcept -> GLint {
        return (p && p->valid()) ? glGetUniformLocation(p->id(), name) : -1;
    };

    u_yuv_.uPixelFormat = loc(prog_yuv_, "uPixelFormat");
    u_yuv_.uColorSpace = loc(prog_yuv_, "uColorSpace");
    u_yuv_.uFullRange = loc(prog_yuv_, "uFullRange");
    u_yuv_.uStabEnabled = loc(prog_yuv_, "uStabEnabled");
    u_yuv_.u_stab_uv_matrix = loc(prog_yuv_, "u_stab_uv_matrix");
    u_yuv_.uTexY = loc(prog_yuv_, "uTexY");
    u_yuv_.uTexU = loc(prog_yuv_, "uTexU");
    u_yuv_.uTexV = loc(prog_yuv_, "uTexV");

    u_turf_.uVideoTex = loc(prog_turf_key_, "uVideoTex");
    u_turf_.uHsvMin = loc(prog_turf_key_, "uHsvMin");
    u_turf_.uHsvMax = loc(prog_turf_key_, "uHsvMax");
    u_turf_.uSoftness = loc(prog_turf_key_, "uSoftness");
    u_turf_.uKeyStrength = loc(prog_turf_key_, "uKeyStrength");

    auto cacheTele = [&](UniformsTelestration& u, const GlShaderProgram* p) noexcept {
        u.uHomographyInv = loc(p, "uHomographyInv");
        u.uVideoResolution = loc(p, "uVideoResolution");
        u.uUseHomography = loc(p, "uUseHomography");
        u.uTurfMaskTex = loc(p, "uTurfMaskTex");
        u.uUseTurfKey = loc(p, "uUseTurfKey");
        u.uPrimaryColor = loc(p, "uPrimaryColor");
        u.uFillColor = loc(p, "uFillColor");
        u.uOpacity = loc(p, "uOpacity");
        u.uAnimProgress = loc(p, "uAnimProgress");
        u.uShapeType = loc(p, "uShapeType");
        u.uCutoff = loc(p, "uCutoff");
        u.uStrokeRatio = loc(p, "uStrokeRatio");
        u.uDashed = loc(p, "uDashed");
    };
    cacheTele(u_tele_, prog_telestration_3d_);
    cacheTele(u_offside_, prog_offside_plane_);

    u_comp_.uStabApplyInComposite = loc(prog_compositor_blend_, "uStabApplyInComposite");
    u_comp_.u_stab_uv_matrix = loc(prog_compositor_blend_, "u_stab_uv_matrix");
    u_comp_.uVideoTex = loc(prog_compositor_blend_, "uVideoTex");
    u_comp_.uTelestrationTex = loc(prog_compositor_blend_, "uTelestrationTex");
    u_comp_.uOverlayTex = loc(prog_compositor_blend_, "uOverlayTex");
    u_comp_.uBurnoutTex = loc(prog_compositor_blend_, "uBurnoutTex");
    u_comp_.uTransitionVideoTex = loc(prog_compositor_blend_, "uTransitionVideoTex");
    u_comp_.uLowerThirdTex = loc(prog_compositor_blend_, "uLowerThirdTex");
    u_comp_.uWatermarkTex = loc(prog_compositor_blend_, "uWatermarkTex");
    u_comp_.uVideoResolution = loc(prog_compositor_blend_, "uVideoResolution");
    u_comp_.uCameraCropRect = loc(prog_compositor_blend_, "uCameraCropRect");
    u_comp_.uColorMatte = loc(prog_compositor_blend_, "uColorMatte");
    u_comp_.uHasOverlayTex = loc(prog_compositor_blend_, "uHasOverlayTex");
    u_comp_.uHasBurnoutTex = loc(prog_compositor_blend_, "uHasBurnoutTex");
    u_comp_.uTransitionMode = loc(prog_compositor_blend_, "uTransitionMode");
    u_comp_.uTransitionBlend = loc(prog_compositor_blend_, "uTransitionBlend");
    u_comp_.uDimmingEnabled = loc(prog_compositor_blend_, "uDimmingEnabled");
    u_comp_.uDimmingOpacity = loc(prog_compositor_blend_, "uDimmingOpacity");
    u_comp_.uDimmingFeatherPx = loc(prog_compositor_blend_, "uDimmingFeatherPx");
    u_comp_.uDimmingCutoutCount = loc(prog_compositor_blend_, "uDimmingCutoutCount");
    u_comp_.uDimmingCutouts = loc(prog_compositor_blend_, "uDimmingCutouts");
    u_comp_.uMagnifierCount = loc(prog_compositor_blend_, "uMagnifierCount");
    u_comp_.uMagPos = loc(prog_compositor_blend_, "uMagPos");
    u_comp_.uMagParams = loc(prog_compositor_blend_, "uMagParams");
    u_comp_.uMagBorderColor = loc(prog_compositor_blend_, "uMagBorderColor");
    u_comp_.uHasLowerThirdTex = loc(prog_compositor_blend_, "uHasLowerThirdTex");
    u_comp_.uLowerThirdRect = loc(prog_compositor_blend_, "uLowerThirdRect");
    u_comp_.uLowerThirdOpacity = loc(prog_compositor_blend_, "uLowerThirdOpacity");
    u_comp_.uHasWatermarkTex = loc(prog_compositor_blend_, "uHasWatermarkTex");
    u_comp_.uWatermarkRect = loc(prog_compositor_blend_, "uWatermarkRect");
    u_comp_.uWatermarkOpacity = loc(prog_compositor_blend_, "uWatermarkOpacity");

    u_xform_.u_tex = loc(prog_transform_2d_, "u_tex");
    u_xform_.u_invAffineRow0 = loc(prog_transform_2d_, "u_invAffineRow0");
    u_xform_.u_invAffineRow1 = loc(prog_transform_2d_, "u_invAffineRow1");
    u_xform_.u_inSize = loc(prog_transform_2d_, "u_inSize");
    u_xform_.u_outSize = loc(prog_transform_2d_, "u_outSize");
    u_xform_.u_cropBounds = loc(prog_transform_2d_, "u_cropBounds");
    u_xform_.u_opacity = loc(prog_transform_2d_, "u_opacity");

    u_grade_.u_tex = loc(prog_color_grade_, "u_tex");
    u_grade_.u_exposure = loc(prog_color_grade_, "u_exposure");
    u_grade_.u_brightness = loc(prog_color_grade_, "u_brightness");
    u_grade_.u_contrast = loc(prog_color_grade_, "u_contrast");
    u_grade_.u_saturation = loc(prog_color_grade_, "u_saturation");
    u_grade_.u_gamma = loc(prog_color_grade_, "u_gamma");
    u_grade_.u_temperature = loc(prog_color_grade_, "u_temperature");
    u_grade_.u_tint = loc(prog_color_grade_, "u_tint");

    u_cas_.u_tex = loc(prog_cas_sharpen_, "u_tex");
    u_cas_.u_texelSize = loc(prog_cas_sharpen_, "u_texelSize");
    u_cas_.u_strength = loc(prog_cas_sharpen_, "u_strength");

    u_blur_.u_tex = loc(prog_gaussian_blur_, "u_tex");
    u_blur_.u_texelSize = loc(prog_gaussian_blur_, "u_texelSize");
    u_blur_.u_direction = loc(prog_gaussian_blur_, "u_direction");
    u_blur_.u_radius = loc(prog_gaussian_blur_, "u_radius");

    u_trans_.u_from = loc(prog_transition_suite_, "u_from");
    u_trans_.u_to = loc(prog_transition_suite_, "u_to");
    u_trans_.u_progress = loc(prog_transition_suite_, "u_progress");
    u_trans_.u_type = loc(prog_transition_suite_, "u_type");
    u_trans_.u_params = loc(prog_transition_suite_, "u_params");
}

void FrameCompositor::shutdown() noexcept {
    video_fbo_.reset();
    turf_mask_fbo_.reset();
    telestration_fbo_.reset();
    effect_ping_fbo_.reset();
    final_output_fbo_.reset();

    tex_y_.reset();
    tex_u_.reset();
    tex_v_.reset();
    tex_u_internal_fmt_ = 0;
    white_1x1_tex_.reset();
    text_overlay_tex_.reset();
    text_overlay_w_ = 0;
    text_overlay_h_ = 0;
    text_overlay_cache_key_.clear();
    text_overlay_has_content_ = false;
    text_overlay_canvas_.release();

    if (gizmo_vbo_ != 0) {
        glDeleteBuffers(1, &gizmo_vbo_);
        gizmo_vbo_ = 0;
    }
    if (gizmo_vao_ != 0) {
        glDeleteVertexArrays(1, &gizmo_vao_);
        gizmo_vao_ = 0;
    }

    if (mesh_vbo_ != 0) {
        glDeleteBuffers(1, &mesh_vbo_);
        mesh_vbo_ = 0;
    }
    if (mesh_vao_ != 0) {
        glDeleteVertexArrays(1, &mesh_vao_);
        mesh_vao_ = 0;
    }
    if (fullscreen_vao_ != 0) {
        glDeleteVertexArrays(1, &fullscreen_vao_);
        fullscreen_vao_ = 0;
    }

    mesh_vbo_capacity_bytes_ = 0;
    width_ = 0;
    height_ = 0;
    initialized_ = false;
}

bool FrameCompositor::ensureResources(int width, int height) {
    if (width <= 0 || height <= 0) {
        return false;
    }
    const bool ok_vid = video_fbo_.ensureSize(width, height, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
    const bool ok_turf = turf_mask_fbo_.ensureSize(width, height, GL_R8, GL_RED, GL_UNSIGNED_BYTE);
    const bool ok_tele = telestration_fbo_.ensureSize(width, height, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
    const bool ok_ping = effect_ping_fbo_.ensureSize(width, height, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
    const bool ok_out = final_output_fbo_.ensureSize(width, height, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
    if (!ok_vid || !ok_turf || !ok_tele || !ok_ping || !ok_out) {
        return false;
    }
    width_ = width;
    height_ = height;
    return true;
}

void FrameCompositor::uploadYuvPlanes(const CompositorVideoInput& video) {
    auto ensurePlaneTex = [](GlTexture& tex, GLenum* tracked_fmt, int w, int h, GLenum internal_fmt, GLenum fmt, const uint8_t* data, int stride) {
        if (data == nullptr || w <= 0 || h <= 0) {
            return;
        }
        const bool fmt_changed = (tracked_fmt != nullptr && *tracked_fmt != internal_fmt);
        if (!tex.valid() || tex.width() != w || tex.height() != h || fmt_changed) {
            GLuint id = 0;
            glGenTextures(1, &id);
            glBindTexture(GL_TEXTURE_2D, id);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, stride > 0 ? stride : 0);
            glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(internal_fmt), w, h, 0, fmt, GL_UNSIGNED_BYTE, data);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            tex.assign(id, w, h);
            if (tracked_fmt != nullptr) {
                *tracked_fmt = internal_fmt;
            }
        } else {
            glBindTexture(GL_TEXTURE_2D, tex.id());
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, stride > 0 ? stride : 0);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, fmt, GL_UNSIGNED_BYTE, data);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        }
    };

    const int cw = std::max(1, video.width / 2);
    const int ch = std::max(1, video.height / 2);

    ensurePlaneTex(tex_y_, nullptr, video.width, video.height, GL_R8, GL_RED, video.plane_y, video.stride_y);
    if (video.pixel_format == 0) {
        // NV12 interleaved UV
        ensurePlaneTex(tex_u_, &tex_u_internal_fmt_, cw, ch, GL_RG8, GL_RG, video.plane_u, video.stride_u / 2);
    } else {
        // YUV420P planar U and V
        ensurePlaneTex(tex_u_, &tex_u_internal_fmt_, cw, ch, GL_R8, GL_RED, video.plane_u, video.stride_u);
        ensurePlaneTex(tex_v_, nullptr, cw, ch, GL_R8, GL_RED, video.plane_v, video.stride_v);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
}

void FrameCompositor::runPass1YuvToRgb(const CompositorVideoInput& video, const CompositorOptions& options) {
    uploadYuvPlanes(video);

    glBindFramebuffer(GL_FRAMEBUFFER, video_fbo_.fboId());
    glViewport(0, 0, width_, height_);
    glDisable(GL_BLEND);

    prog_yuv_->use();
    setLoc1i(u_yuv_.uPixelFormat, video.pixel_format);
    setLoc1i(u_yuv_.uColorSpace, video.color_space);
    setLoc1i(u_yuv_.uFullRange, video.full_range);
    setLoc1i(u_yuv_.uStabEnabled, options.stab_enabled ? 1 : 0);
    setLocMat3RowMajor(u_yuv_.u_stab_uv_matrix, options.stab_uv_matrix);
    setLoc1i(u_yuv_.uTexY, 0);
    setLoc1i(u_yuv_.uTexU, 1);
    setLoc1i(u_yuv_.uTexV, 2);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex_y_.id());
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, tex_u_.id());
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, (video.pixel_format == 1) ? tex_v_.id() : tex_u_.id());

    glBindVertexArray(fullscreen_vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
}

void FrameCompositor::runPass2TurfKey(
    GLuint video_rgb_tex,
    const vision::TurfHsvParams& params
) {
    glBindFramebuffer(GL_FRAMEBUFFER, turf_mask_fbo_.fboId());
    glViewport(0, 0, width_, height_);
    glDisable(GL_BLEND);

    prog_turf_key_->use();
    setLoc1i(u_turf_.uVideoTex, 0);
    setLoc3f(
        u_turf_.uHsvMin,
        params.h_min / 180.0f,
        params.s_min / 255.0f,
        params.v_min / 255.0f
    );
    setLoc3f(
        u_turf_.uHsvMax,
        params.h_max / 180.0f,
        params.s_max / 255.0f,
        params.v_max / 255.0f
    );
    setLoc1f(u_turf_.uSoftness, params.feather);
    setLoc1f(u_turf_.uKeyStrength, params.key_strength);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, video_rgb_tex);

    glBindVertexArray(fullscreen_vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
}

void FrameCompositor::runPass3Telestration(
    const std::vector<telestration::RenderCommand>& cmds,
    const telestration::EvaluationContext& eval_ctx,
    bool turf_key_active
) {
    glBindFramebuffer(GL_FRAMEBUFFER, telestration_fbo_.fboId());
    glViewport(0, 0, width_, height_);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    if (cmds.empty()) {
        return;
    }

    glEnable(GL_BLEND);
    // Output premultiplied RGBA into telestration_fbo_ (zero dark halos during Porter-Duff Over composite).
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

    const Mat3x3 H_inv = (eval_ctx.H_pitch_to_img != nullptr)
        ? *eval_ctx.H_pitch_to_img
        : Mat3x3::identity();

    const GLuint turf_tex = turf_key_active ? turf_mask_fbo_.textureId() : white_1x1_tex_.id();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, turf_tex);

    glBindVertexArray(mesh_vao_);
    glBindBuffer(GL_ARRAY_BUFFER, mesh_vbo_);

    const float coord_w = static_cast<float>(eval_ctx.video_width > 0 ? eval_ctx.video_width : width_);
    const float coord_h = static_cast<float>(eval_ctx.video_height > 0 ? eval_ctx.video_height : height_);

    for (const auto& cmd : cmds) {
        if (cmd.vertices.empty()) {
            continue;
        }

        const size_t bytes = cmd.vertices.size() * sizeof(telestration::RenderMeshVertex);
        if (bytes > mesh_vbo_capacity_bytes_) {
            mesh_vbo_capacity_bytes_ = std::max(bytes, size_t{4096});
            glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(mesh_vbo_capacity_bytes_), nullptr, GL_DYNAMIC_DRAW);
        }
        glBufferSubData(GL_ARRAY_BUFFER, 0, static_cast<GLsizeiptr>(bytes), cmd.vertices.data());

        const GlShaderProgram* prog = cmd.is_offside_plane ? prog_offside_plane_ : prog_telestration_3d_;
        const UniformsTelestration& u = cmd.is_offside_plane ? u_offside_ : u_tele_;
        prog->use();
        setLocMat3RowMajor(u.uHomographyInv, H_inv);
        setLoc2f(u.uVideoResolution, coord_w, coord_h);
        setLoc1i(u.uUseHomography, cmd.use_homography ? 1 : 0);
        setLoc1i(u.uTurfMaskTex, 0);
        setLoc1i(u.uUseTurfKey, (turf_key_active && cmd.use_turf_key) ? 1 : 0);
        setLoc4f(
            u.uPrimaryColor,
            cmd.primary_color.r,
            cmd.primary_color.g,
            cmd.primary_color.b,
            cmd.primary_color.a
        );
        setLoc4f(
            u.uFillColor,
            cmd.fill_color.r,
            cmd.fill_color.g,
            cmd.fill_color.b,
            cmd.fill_color.a
        );
        setLoc1f(u.uOpacity, cmd.opacity);
        setLoc1f(u.uAnimProgress, cmd.anim_progress);

        if (cmd.is_offside_plane) {
            setLoc1i(u.uDashed, cmd.dashed ? 1 : 0);
        } else {
            setLoc1i(u.uShapeType, cmd.shape_type);
            setLoc1f(u.uCutoff, cmd.cutoff);
            setLoc1f(u.uStrokeRatio, cmd.stroke_ratio);
        }

        glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(cmd.vertices.size()));
    }

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindVertexArray(0);
    glDisable(GL_BLEND);
}

void FrameCompositor::runPass4Composite(
    GLuint target_fbo,
    GLuint video_rgb_tex,
    const telestration::SceneGraph* scene,
    int64_t scene_time_ms,
    const telestration::EvaluationContext& eval_ctx,
    const CompositorOptions& options,
    bool include_top_overlays,
    bool apply_stab_in_composite
) {
    glBindFramebuffer(GL_FRAMEBUFFER, target_fbo);
    glViewport(0, 0, width_, height_);
    glDisable(GL_BLEND);

    prog_compositor_blend_->use();
    setLoc1i(u_comp_.uStabApplyInComposite, apply_stab_in_composite ? 1 : 0);
    setLocMat3RowMajor(u_comp_.u_stab_uv_matrix, options.stab_uv_matrix);
    setLoc1i(u_comp_.uVideoTex, 0);
    setLoc1i(u_comp_.uTelestrationTex, 1);
    setLoc1i(u_comp_.uOverlayTex, 2);
    setLoc1i(u_comp_.uBurnoutTex, 3);
    setLoc1i(u_comp_.uTransitionVideoTex, 4);
    setLoc1i(u_comp_.uLowerThirdTex, 5);
    setLoc1i(u_comp_.uWatermarkTex, 6);
    setLoc2f(
        u_comp_.uVideoResolution,
        static_cast<float>(width_),
        static_cast<float>(height_)
    );
    setLoc4f(
        u_comp_.uCameraCropRect,
        options.camera_crop_rect.x,
        options.camera_crop_rect.y,
        options.camera_crop_rect.w,
        options.camera_crop_rect.h
    );
    setLoc4f(
        u_comp_.uColorMatte,
        options.color_matte.r,
        options.color_matte.g,
        options.color_matte.b,
        options.color_matte.a
    );
    setLoc1i(u_comp_.uHasOverlayTex, (include_top_overlays && options.overlay_tex != 0) ? 1 : 0);
    setLoc1i(u_comp_.uHasBurnoutTex, (include_top_overlays && options.burnout_tex != 0) ? 1 : 0);

    // Clip transition uniforms
    const int trans_mode = (options.transition_mode == 1 && options.transition_video_tex == 0)
        ? 0
        : options.transition_mode;
    setLoc1i(u_comp_.uTransitionMode, trans_mode);
    setLoc1f(u_comp_.uTransitionBlend, std::clamp(options.transition_blend, 0.0f, 1.0f));

    // Scene Dimming uniforms (auto-populated from SceneGraph unless overridden; reuses scratch buffer)
    telestration::SceneDimmingParams dim_params;
    cutouts_scratch_.clear();
    if (options.override_dimming) {
        dim_params = options.dimming;
        cutouts_scratch_.assign(options.dimming_cutouts.begin(), options.dimming_cutouts.end());
    } else if (scene != nullptr) {
        dim_params = scene->scene().dimming;
        if (dim_params.enabled) {
            auto collected = scene->collectDimmingCutouts(scene_time_ms, eval_ctx, 8);
            cutouts_scratch_.assign(collected.begin(), collected.end());
        }
    }
    dim_params.clamp();
    setLoc1i(u_comp_.uDimmingEnabled, dim_params.enabled ? 1 : 0);
    setLoc1f(u_comp_.uDimmingOpacity, dim_params.opacity);
    setLoc1f(u_comp_.uDimmingFeatherPx, dim_params.feather_px);
    const int cutout_count = std::min(static_cast<int>(cutouts_scratch_.size()), 8);
    setLoc1i(u_comp_.uDimmingCutoutCount, cutout_count);
    if (cutout_count > 0 && u_comp_.uDimmingCutouts >= 0) {
        std::array<float, 8 * 4> cutout_data{};
        for (int i = 0; i < cutout_count; ++i) {
            cutout_data[static_cast<size_t>(i * 4 + 0)] = cutouts_scratch_[static_cast<size_t>(i)].cx;
            cutout_data[static_cast<size_t>(i * 4 + 1)] = cutouts_scratch_[static_cast<size_t>(i)].cy;
            cutout_data[static_cast<size_t>(i * 4 + 2)] = cutouts_scratch_[static_cast<size_t>(i)].rx;
            cutout_data[static_cast<size_t>(i * 4 + 3)] = cutouts_scratch_[static_cast<size_t>(i)].ry;
        }
        glUniform4fv(u_comp_.uDimmingCutouts, cutout_count, cutout_data.data());
    }

    // Magnifier / Zoom Loupes uniforms (up to 4 active loupes; reuses scratch buffer)
    mags_scratch_.assign(options.magnifiers.begin(), options.magnifiers.end());
    if (scene != nullptr && mags_scratch_.size() < 4) {
        auto scene_mags = scene->collectMagnifiers(scene_time_ms, 4 - static_cast<int>(mags_scratch_.size()));
        for (auto& m : scene_mags) {
            mags_scratch_.push_back(m);
        }
    }
    const int mag_count = std::min(static_cast<int>(mags_scratch_.size()), 4);
    setLoc1i(u_comp_.uMagnifierCount, mag_count);
    if (mag_count > 0) {
        std::array<float, 4 * 4> pos_data{};
        std::array<float, 4 * 4> param_data{};
        std::array<float, 4 * 4> border_data{};
        for (int i = 0; i < mag_count; ++i) {
            const auto& m = mags_scratch_[static_cast<size_t>(i)];
            pos_data[static_cast<size_t>(i * 4 + 0)] = m.source_pos.x;
            pos_data[static_cast<size_t>(i * 4 + 1)] = m.source_pos.y;
            pos_data[static_cast<size_t>(i * 4 + 2)] = m.display_pos.x;
            pos_data[static_cast<size_t>(i * 4 + 3)] = m.display_pos.y;

            param_data[static_cast<size_t>(i * 4 + 0)] = m.radius_norm;
            param_data[static_cast<size_t>(i * 4 + 1)] = m.zoom_factor;
            param_data[static_cast<size_t>(i * 4 + 2)] = m.border_width_px;
            param_data[static_cast<size_t>(i * 4 + 3)] = m.show_crosshair ? 1.0f : 0.0f;

            border_data[static_cast<size_t>(i * 4 + 0)] = m.border_color.r;
            border_data[static_cast<size_t>(i * 4 + 1)] = m.border_color.g;
            border_data[static_cast<size_t>(i * 4 + 2)] = m.border_color.b;
            border_data[static_cast<size_t>(i * 4 + 3)] = m.opacity;
        }
        if (u_comp_.uMagPos >= 0) {
            glUniform4fv(u_comp_.uMagPos, mag_count, pos_data.data());
        }
        if (u_comp_.uMagParams >= 0) {
            glUniform4fv(u_comp_.uMagParams, mag_count, param_data.data());
        }
        if (u_comp_.uMagBorderColor >= 0) {
            glUniform4fv(u_comp_.uMagBorderColor, mag_count, border_data.data());
        }
    }

    // Cached Broadcast Lower-Third uniforms
    setLoc1i(u_comp_.uHasLowerThirdTex, (include_top_overlays && options.lower_third_tex != 0) ? 1 : 0);
    setLoc4f(
        u_comp_.uLowerThirdRect,
        options.lower_third_rect.x,
        options.lower_third_rect.y,
        options.lower_third_rect.w,
        options.lower_third_rect.h
    );
    setLoc1f(u_comp_.uLowerThirdOpacity, std::clamp(options.lower_third_opacity, 0.0f, 1.0f));

    // Cached Club Watermark uniforms
    setLoc1i(u_comp_.uHasWatermarkTex, (include_top_overlays && options.watermark_tex != 0) ? 1 : 0);
    setLoc4f(
        u_comp_.uWatermarkRect,
        options.watermark_rect.x,
        options.watermark_rect.y,
        options.watermark_rect.w,
        options.watermark_rect.h
    );
    setLoc1f(u_comp_.uWatermarkOpacity, std::clamp(options.watermark_opacity, 0.0f, 1.0f));

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, video_rgb_tex);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, telestration_fbo_.textureId());
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, options.overlay_tex != 0 ? options.overlay_tex : white_1x1_tex_.id());
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, options.burnout_tex != 0 ? options.burnout_tex : white_1x1_tex_.id());
    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_2D, options.transition_video_tex != 0 ? options.transition_video_tex : white_1x1_tex_.id());
    glActiveTexture(GL_TEXTURE5);
    glBindTexture(GL_TEXTURE_2D, options.lower_third_tex != 0 ? options.lower_third_tex : white_1x1_tex_.id());
    glActiveTexture(GL_TEXTURE6);
    glBindTexture(GL_TEXTURE_2D, options.watermark_tex != 0 ? options.watermark_tex : white_1x1_tex_.id());

    glBindVertexArray(fullscreen_vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
}

void FrameCompositor::populateEffectsFromStack(
    CompositorOptions& opts,
    const effects::EffectStack& stack,
    effects::Ticks90k clip_local_ticks,
    int out_w,
    int out_h
) noexcept {
    if (render::Transform2DParams::hasActiveTransform(stack, clip_local_ticks)) {
        opts.transform_2d = render::Transform2DParams::fromEffectStack(stack, clip_local_ticks, out_w, out_h);
        opts.transform_2d_enabled = true;
    }

    for (const auto& inst : stack.instances()) {
        if (!inst.isActiveAt(clip_local_ticks)) {
            continue;
        }
        if (inst.effect_id == "color_grade_uber") {
            opts.color_grade.active = true;
            opts.color_grade.exposure = static_cast<float>(effects::EffectStack::evaluateParam(inst, "exposure", clip_local_ticks));
            opts.color_grade.brightness = static_cast<float>(effects::EffectStack::evaluateParam(inst, "brightness", clip_local_ticks));
            opts.color_grade.contrast = static_cast<float>(effects::EffectStack::evaluateParam(inst, "contrast", clip_local_ticks));
            opts.color_grade.saturation = static_cast<float>(effects::EffectStack::evaluateParam(inst, "saturation", clip_local_ticks));
            opts.color_grade.gamma = static_cast<float>(effects::EffectStack::evaluateParam(inst, "gamma", clip_local_ticks));
            opts.color_grade.temperature = static_cast<float>(effects::EffectStack::evaluateParam(inst, "temperature", clip_local_ticks));
            opts.color_grade.tint = static_cast<float>(effects::EffectStack::evaluateParam(inst, "tint", clip_local_ticks));
        } else if (inst.effect_id == "cas_sharpen") {
            opts.cas_sharpen_strength = std::clamp(
                static_cast<float>(effects::EffectStack::evaluateParam(inst, "strength", clip_local_ticks)),
                0.0f,
                1.0f
            );
        } else if (inst.effect_id == "gaussian_blur") {
            opts.gaussian_blur_radius = std::clamp(
                static_cast<float>(effects::EffectStack::evaluateParam(inst, "radius", clip_local_ticks)),
                0.0f,
                25.0f
            );
        }
    }
}

void FrameCompositor::applyCpuEffectsFallback(
    cv::Mat& rgba_in_out,
    const CompositorOptions& options,
    const cv::Mat* transition_to_rgba
) {
    if (rgba_in_out.empty() || rgba_in_out.type() != CV_8UC4) {
        return;
    }
    const int w = rgba_in_out.cols;
    const int h = rgba_in_out.rows;

    // 0. Phase E5: Sideline Stabilization warp FIRST (before Transform2D & Color Grade!)
    if (options.stab_enabled) {
        const auto& m = options.stab_uv_matrix.m;
        const double dw = static_cast<double>(w);
        const double dh = static_cast<double>(h);
        cv::Mat Mstab = (cv::Mat_<double>(2, 3) <<
            static_cast<double>(m[0]), static_cast<double>(m[1]) * (dw / dh), static_cast<double>(m[2]) * dw,
            static_cast<double>(m[3]) * (dh / dw), static_cast<double>(m[4]), static_cast<double>(m[5]) * dh);
        cv::Mat stabOut(h, w, CV_8UC4);
        cv::warpAffine(
            rgba_in_out,
            stabOut,
            Mstab,
            cv::Size(w, h),
            cv::INTER_CUBIC | cv::WARP_INVERSE_MAP,
            cv::BORDER_REPLICATE
        );
        rgba_in_out = std::move(stabOut);
    }

    // 1. Transform2D via cv::warpAffine (using exact inverse 2x3 affine matrix)
    if (options.transform_2d_enabled && !options.transform_2d.isIdentity(w, h, w, h)) {
        render::Transform2DParams clean = options.transform_2d;
        clean.sanitizeCrops();
        const render::Affine2x3 inv = clean.calcInverseAffine2x3(w, h, w, h);
        cv::Mat M = (cv::Mat_<double>(2, 3) <<
            inv.m00, inv.m01, inv.m02,
            inv.m10, inv.m11, inv.m12);
        cv::Mat warped(h, w, CV_8UC4, cv::Scalar(0, 0, 0, 0));
        cv::warpAffine(
            rgba_in_out,
            warped,
            M,
            cv::Size(w, h),
            cv::INTER_LINEAR | cv::WARP_INVERSE_MAP,
            cv::BORDER_CONSTANT,
            cv::Scalar(0, 0, 0, 0)
        );
        const float op = std::clamp(clean.opacity, 0.0f, 1.0f);
        if (op < 0.999f) {
            for (int y = 0; y < h; ++y) {
                uint8_t* row = warped.ptr<uint8_t>(y);
                for (int x = 0; x < w * 4; ++x) {
                    row[x] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(row[x] * op)), 0, 255));
                }
            }
        }
        rgba_in_out = std::move(warped);
    }

    // 2. Single-pass Uber Color Grade
    if (!options.color_grade.isNeutral()) {
        const auto& g = options.color_grade;
        const float expMul = std::exp2(g.exposure);
        const float invGamma = 1.0f / std::max(g.gamma, 0.05f);
        const float rWb = 1.0f + g.temperature * 0.18f + g.tint * 0.06f;
        const float gWb = 1.0f - g.tint * 0.14f;
        const float bWb = 1.0f - g.temperature * 0.18f + g.tint * 0.06f;
        for (int y = 0; y < h; ++y) {
            uint8_t* row = rgba_in_out.ptr<uint8_t>(y);
            for (int x = 0; x < w; ++x) {
                float r = (row[x * 4 + 0] / 255.0f) * expMul * rWb;
                float gr = (row[x * 4 + 1] / 255.0f) * expMul * gWb;
                float b = (row[x * 4 + 2] / 255.0f) * expMul * bWb;
                r = (r + g.brightness - 0.5f) * g.contrast + 0.5f;
                gr = (gr + g.brightness - 0.5f) * g.contrast + 0.5f;
                b = (b + g.brightness - 0.5f) * g.contrast + 0.5f;
                const float luma = 0.2126f * r + 0.7152f * gr + 0.0722f * b;
                r = luma + (r - luma) * g.saturation;
                gr = luma + (gr - luma) * g.saturation;
                b = luma + (b - luma) * g.saturation;
                r = std::pow(std::max(0.0f, r), invGamma);
                gr = std::pow(std::max(0.0f, gr), invGamma);
                b = std::pow(std::max(0.0f, b), invGamma);
                row[x * 4 + 0] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(r * 255.0f)), 0, 255));
                row[x * 4 + 1] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(gr * 255.0f)), 0, 255));
                row[x * 4 + 2] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(b * 255.0f)), 0, 255));
            }
        }
    }

    // 3. Lightweight CAS-equivalent unsharp mask
    if (options.cas_sharpen_strength > 1.0e-3f) {
        cv::Mat blurred;
        cv::GaussianBlur(rgba_in_out, blurred, cv::Size(3, 3), 0.8);
        cv::addWeighted(rgba_in_out, 1.0 + 0.6 * options.cas_sharpen_strength, blurred, -0.6 * options.cas_sharpen_strength, 0.0, rgba_in_out);
    }

    // 4. Separable Gaussian Blur
    if (options.gaussian_blur_radius > 0.1f) {
        const int k = std::max(3, static_cast<int>(std::ceil(options.gaussian_blur_radius)) * 2 + 1);
        cv::GaussianBlur(rgba_in_out, rgba_in_out, cv::Size(k, k), options.gaussian_blur_radius * 0.45);
    }

    // 5. 5-Transition Suite CPU fallback
    if (options.transition_suite.active) {
        const float p = std::clamp(options.transition_suite.progress, 0.0f, 1.0f);
        const int type = options.transition_suite.type;
        const int dir = static_cast<int>(std::lround(options.transition_suite.param0));
        if (type == 1) {
            const float k = (p < 0.5f) ? (1.0f - p * 2.0f) : ((p - 0.5f) * 2.0f);
            const cv::Mat& src = (p >= 0.5f && transition_to_rgba && transition_to_rgba->size() == rgba_in_out.size())
                ? *transition_to_rgba
                : rgba_in_out;
            src.convertTo(rgba_in_out, CV_8UC4, k);
        } else if (transition_to_rgba && transition_to_rgba->size() == rgba_in_out.size()) {
            if (type == 0) {
                cv::addWeighted(rgba_in_out, 1.0 - p, *transition_to_rgba, p, 0.0, rgba_in_out);
            } else if (type == 2) {
                cv::Mat out = rgba_in_out.clone();
                const int splitX = static_cast<int>(std::lround(p * w));
                const int splitY = static_cast<int>(std::lround(p * h));
                if (dir == 0 && splitX > 0) {
                    (*transition_to_rgba)(cv::Rect(0, 0, std::min(w, splitX), h)).copyTo(out(cv::Rect(0, 0, std::min(w, splitX), h)));
                } else if (dir == 1 && splitX > 0) {
                    const int sx = std::max(0, w - splitX);
                    (*transition_to_rgba)(cv::Rect(sx, 0, w - sx, h)).copyTo(out(cv::Rect(sx, 0, w - sx, h)));
                } else if (dir == 2 && splitY > 0) {
                    (*transition_to_rgba)(cv::Rect(0, 0, w, std::min(h, splitY))).copyTo(out(cv::Rect(0, 0, w, std::min(h, splitY))));
                } else if (dir == 3 && splitY > 0) {
                    const int sy = std::max(0, h - splitY);
                    (*transition_to_rgba)(cv::Rect(0, sy, w, h - sy)).copyTo(out(cv::Rect(0, sy, w, h - sy)));
                }
                rgba_in_out = std::move(out);
            } else if (type == 3 || type == 4) {
                // Slide / Push horizontal or vertical
                cv::Mat out = rgba_in_out.clone();
                const int dx = static_cast<int>(std::lround(p * w));
                if (dx > 0 && dx <= w) {
                    if (type == 4 && dx < w) {
                        rgba_in_out(cv::Rect(0, 0, w - dx, h)).copyTo(out(cv::Rect(dx, 0, w - dx, h)));
                    }
                    (*transition_to_rgba)(cv::Rect(w - dx, 0, dx, h)).copyTo(out(cv::Rect(0, 0, dx, h)));
                }
                rgba_in_out = std::move(out);
            }
        }
    }
}

void FrameCompositor::runPassTransform2D(
    GLuint src_tex,
    GLuint dst_fbo,
    const render::Transform2DParams& params
) {
    render::Transform2DParams clean = params;
    clean.sanitizeCrops();
    const render::Affine2x3 inv = clean.calcInverseAffine2x3(width_, height_, width_, height_);

    glBindFramebuffer(GL_FRAMEBUFFER, dst_fbo);
    glViewport(0, 0, width_, height_);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_BLEND);

    prog_transform_2d_->use();
    setLoc1i(u_xform_.u_tex, 0);
    setLoc3f(u_xform_.u_invAffineRow0, inv.m00, inv.m01, inv.m02);
    setLoc3f(u_xform_.u_invAffineRow1, inv.m10, inv.m11, inv.m12);
    setLoc2f(u_xform_.u_inSize, static_cast<float>(width_), static_cast<float>(height_));
    setLoc2f(u_xform_.u_outSize, static_cast<float>(width_), static_cast<float>(height_));
    setLoc4f(
        u_xform_.u_cropBounds,
        clean.cropL * static_cast<float>(width_),
        clean.cropT * static_cast<float>(height_),
        (1.0f - clean.cropR) * static_cast<float>(width_),
        (1.0f - clean.cropB) * static_cast<float>(height_)
    );
    setLoc1f(u_xform_.u_opacity, std::clamp(clean.opacity, 0.0f, 1.0f));

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, src_tex);
    glBindVertexArray(fullscreen_vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
}

void FrameCompositor::runPassColorGrade(
    GLuint src_tex,
    GLuint dst_fbo,
    const UberColorGradeParams& grade
) {
    glBindFramebuffer(GL_FRAMEBUFFER, dst_fbo);
    glViewport(0, 0, width_, height_);
    glDisable(GL_BLEND);

    prog_color_grade_->use();
    setLoc1i(u_grade_.u_tex, 0);
    setLoc1f(u_grade_.u_exposure, grade.exposure);
    setLoc1f(u_grade_.u_brightness, grade.brightness);
    setLoc1f(u_grade_.u_contrast, grade.contrast);
    setLoc1f(u_grade_.u_saturation, grade.saturation);
    setLoc1f(u_grade_.u_gamma, grade.gamma);
    setLoc1f(u_grade_.u_temperature, grade.temperature);
    setLoc1f(u_grade_.u_tint, grade.tint);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, src_tex);
    glBindVertexArray(fullscreen_vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
}

void FrameCompositor::runPassCasSharpen(
    GLuint src_tex,
    GLuint dst_fbo,
    float strength
) {
    glBindFramebuffer(GL_FRAMEBUFFER, dst_fbo);
    glViewport(0, 0, width_, height_);
    glDisable(GL_BLEND);

    prog_cas_sharpen_->use();
    setLoc1i(u_cas_.u_tex, 0);
    setLoc2f(
        u_cas_.u_texelSize,
        1.0f / static_cast<float>(std::max(1, width_)),
        1.0f / static_cast<float>(std::max(1, height_))
    );
    setLoc1f(u_cas_.u_strength, std::clamp(strength, 0.0f, 1.0f));

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, src_tex);
    glBindVertexArray(fullscreen_vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
}

void FrameCompositor::runPassGaussianBlur(
    GLuint src_tex,
    GLuint ping_fbo,
    GLuint ping_tex,
    GLuint dst_fbo,
    float radius
) {
    const float tx = 1.0f / static_cast<float>(std::max(1, width_));
    const float ty = 1.0f / static_cast<float>(std::max(1, height_));

    // Pass A: Horizontal
    glBindFramebuffer(GL_FRAMEBUFFER, ping_fbo);
    glViewport(0, 0, width_, height_);
    glDisable(GL_BLEND);

    prog_gaussian_blur_->use();
    setLoc1i(u_blur_.u_tex, 0);
    setLoc2f(u_blur_.u_texelSize, tx, ty);
    setLoc2f(u_blur_.u_direction, 1.0f, 0.0f);
    setLoc1f(u_blur_.u_radius, radius);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, src_tex);
    glBindVertexArray(fullscreen_vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    // Pass B: Vertical
    glBindFramebuffer(GL_FRAMEBUFFER, dst_fbo);
    setLoc2f(u_blur_.u_direction, 0.0f, 1.0f);
    glBindTexture(GL_TEXTURE_2D, ping_tex);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
}

void FrameCompositor::runPassTransitionSuite(
    GLuint from_tex,
    GLuint dst_fbo,
    const TransitionSuiteParams& trans
) {
    glBindFramebuffer(GL_FRAMEBUFFER, dst_fbo);
    glViewport(0, 0, width_, height_);
    glDisable(GL_BLEND);

    prog_transition_suite_->use();
    setLoc1i(u_trans_.u_from, 0);
    setLoc1i(u_trans_.u_to, 1);
    setLoc1f(u_trans_.u_progress, std::clamp(trans.progress, 0.0f, 1.0f));
    setLoc1i(u_trans_.u_type, trans.type);
    setLoc4f(u_trans_.u_params, trans.param0, trans.param1, 0.0f, 0.0f);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, from_tex);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, trans.to_tex != 0 ? trans.to_tex : from_tex);
    glBindVertexArray(fullscreen_vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    glActiveTexture(GL_TEXTURE0);
}

void FrameCompositor::runPassTopOverlays(
    GLuint src_tex,
    GLuint dst_fbo,
    const CompositorOptions& options
) {
    glBindFramebuffer(GL_FRAMEBUFFER, dst_fbo);
    glViewport(0, 0, width_, height_);
    glDisable(GL_BLEND);

    // Reuse compositor_blend with identity crop, no dimming/telestration/magnifiers,
    // compositing ONLY top overlays (overlay_tex, lower_third, watermark, burnout) onto src_tex.
    prog_compositor_blend_->use();
    setLoc1i(u_comp_.uStabApplyInComposite, 0);
    setLocMat3RowMajor(u_comp_.u_stab_uv_matrix, Mat3x3::identity());
    setLoc1i(u_comp_.uVideoTex, 0);
    setLoc1i(u_comp_.uTelestrationTex, 1);
    setLoc1i(u_comp_.uOverlayTex, 2);
    setLoc1i(u_comp_.uBurnoutTex, 3);
    setLoc1i(u_comp_.uTransitionVideoTex, 4);
    setLoc1i(u_comp_.uLowerThirdTex, 5);
    setLoc1i(u_comp_.uWatermarkTex, 6);
    setLoc2f(u_comp_.uVideoResolution, static_cast<float>(width_), static_cast<float>(height_));
    setLoc4f(u_comp_.uCameraCropRect, 0.0f, 0.0f, 1.0f, 1.0f);
    setLoc4f(u_comp_.uColorMatte, 0.0f, 0.0f, 0.0f, 0.0f);
    setLoc1i(u_comp_.uTransitionMode, 0);
    setLoc1f(u_comp_.uTransitionBlend, 0.0f);
    setLoc1i(u_comp_.uDimmingEnabled, 0);
    setLoc1i(u_comp_.uDimmingCutoutCount, 0);
    setLoc1i(u_comp_.uMagnifierCount, 0);
    setLoc1i(u_comp_.uHasOverlayTex, options.overlay_tex != 0 ? 1 : 0);
    setLoc1i(u_comp_.uHasBurnoutTex, options.burnout_tex != 0 ? 1 : 0);
    setLoc1i(u_comp_.uHasLowerThirdTex, options.lower_third_tex != 0 ? 1 : 0);
    setLoc4f(u_comp_.uLowerThirdRect, options.lower_third_rect.x, options.lower_third_rect.y, options.lower_third_rect.w, options.lower_third_rect.h);
    setLoc1f(u_comp_.uLowerThirdOpacity, std::clamp(options.lower_third_opacity, 0.0f, 1.0f));
    setLoc1i(u_comp_.uHasWatermarkTex, options.watermark_tex != 0 ? 1 : 0);
    setLoc4f(u_comp_.uWatermarkRect, options.watermark_rect.x, options.watermark_rect.y, options.watermark_rect.w, options.watermark_rect.h);
    setLoc1f(u_comp_.uWatermarkOpacity, std::clamp(options.watermark_opacity, 0.0f, 1.0f));

    // Clear telestration_fbo_ to transparent so it contributes 0 on top of src_tex
    glBindFramebuffer(GL_FRAMEBUFFER, telestration_fbo_.fboId());
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_FRAMEBUFFER, dst_fbo);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, src_tex);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, telestration_fbo_.textureId());
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, options.overlay_tex != 0 ? options.overlay_tex : white_1x1_tex_.id());
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, options.burnout_tex != 0 ? options.burnout_tex : white_1x1_tex_.id());
    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_2D, white_1x1_tex_.id());
    glActiveTexture(GL_TEXTURE5);
    glBindTexture(GL_TEXTURE_2D, options.lower_third_tex != 0 ? options.lower_third_tex : white_1x1_tex_.id());
    glActiveTexture(GL_TEXTURE6);
    glBindTexture(GL_TEXTURE_2D, options.watermark_tex != 0 ? options.watermark_tex : white_1x1_tex_.id());

    glBindVertexArray(fullscreen_vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
}

void FrameCompositor::runPassGizmoOverlay(
    GLuint target_fbo,
    const render::TransformGizmoGeometry& geom
) {
    if (!prog_gizmo_2d_ || gizmo_vao_ == 0 || gizmo_vbo_ == 0) {
        return;
    }
    const float fw = static_cast<float>(std::max(1, width_));
    const float fh = static_cast<float>(std::max(1, height_));
    auto toNdc = [fw, fh](Vec2 p) -> Vec2 {
        return Vec2{(p.x / fw) * 2.0f - 1.0f, (p.y / fh) * 2.0f - 1.0f};
    };

    gizmo_line_verts_.clear();
    gizmo_tri_verts_.clear();
    auto& lineVerts = gizmo_line_verts_;
    auto& triVerts = gizmo_tri_verts_;
    auto pushV = [](std::vector<float>& dst, Vec2 ndc, float r, float g, float b, float a) {
        dst.push_back(ndc.x);
        dst.push_back(ndc.y);
        dst.push_back(r);
        dst.push_back(g);
        dst.push_back(b);
        dst.push_back(a);
    };
    auto addLine = [&](Vec2 aPx, Vec2 bPx, float r, float g, float b, float a) {
        pushV(lineVerts, toNdc(aPx), r, g, b, a);
        pushV(lineVerts, toNdc(bPx), r, g, b, a);
    };
    auto addSquare = [&](Vec2 cPx, float halfPx, float r, float g, float b, float a) {
        const Vec2 tl = toNdc(Vec2{cPx.x - halfPx, cPx.y - halfPx});
        const Vec2 tr = toNdc(Vec2{cPx.x + halfPx, cPx.y - halfPx});
        const Vec2 br = toNdc(Vec2{cPx.x + halfPx, cPx.y + halfPx});
        const Vec2 bl = toNdc(Vec2{cPx.x - halfPx, cPx.y + halfPx});
        pushV(triVerts, tl, r, g, b, a);
        pushV(triVerts, tr, r, g, b, a);
        pushV(triVerts, br, r, g, b, a);
        pushV(triVerts, tl, r, g, b, a);
        pushV(triVerts, br, r, g, b, a);
        pushV(triVerts, bl, r, g, b, a);
    };

    // Accent bounding box (4 edges) + rotation stalk tether
    for (size_t i = 0; i < 4; ++i) {
        addLine(geom.corners[i], geom.corners[(i + 1) % 4], 0.357f, 0.298f, 0.902f, 0.95f);
    }
    addLine(geom.rotStalkBase, geom.rotHandle, 0.973f, 0.706f, 0.796f, 0.95f);

    // 4 Corner scale squares (white fill + accent border)
    for (const auto& c : geom.corners) {
        addSquare(c, 7.0f, 0.357f, 0.298f, 0.902f, 1.0f);
        addSquare(c, 5.0f, 1.0f, 1.0f, 1.0f, 1.0f);
    }
    // 4 Edge crop handles (amber/accent)
    for (const auto& h : geom.cropHandles) {
        addSquare(h, 5.5f, 0.984f, 0.749f, 0.141f, 1.0f);
        addSquare(h, 3.5f, 0.08f, 0.09f, 0.11f, 1.0f);
    }
    // Top-stalk rotation handle
    addSquare(geom.rotHandle, 6.5f, 0.973f, 0.706f, 0.796f, 1.0f);
    addSquare(geom.rotHandle, 4.0f, 1.0f, 1.0f, 1.0f, 1.0f);

    glBindFramebuffer(GL_FRAMEBUFFER, target_fbo);
    glViewport(0, 0, width_, height_);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

    prog_gizmo_2d_->use();
    glBindVertexArray(gizmo_vao_);
    glBindBuffer(GL_ARRAY_BUFFER, gizmo_vbo_);

    if (!lineVerts.empty()) {
        glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(lineVerts.size() * sizeof(float)), lineVerts.data(), GL_DYNAMIC_DRAW);
        glLineWidth(1.0f);
        glDrawArrays(GL_LINES, 0, static_cast<GLsizei>(lineVerts.size() / 6));
    }
    if (!triVerts.empty()) {
        glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(triVerts.size() * sizeof(float)), triVerts.data(), GL_DYNAMIC_DRAW);
        glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(triVerts.size() / 6));
    }

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindVertexArray(0);
    glDisable(GL_BLEND);
}

Result<void> FrameCompositor::renderFrame(
    const CompositorVideoInput& video,
    const telestration::SceneGraph* scene,
    int64_t scene_time_ms,
    const telestration::EvaluationContext& eval_ctx,
    const CompositorOptions& options
) {
    if (!initialized_) {
        return Result<void>::failure(ErrorCode::InternalError, "FrameCompositor is not initialized");
    }
    if (video.width <= 0 || video.height <= 0) {
        return Result<void>::failure(ErrorCode::InvalidArgument, "Invalid video frame dimensions");
    }
    if (!ensureResources(video.width, video.height)) {
        return Result<void>::failure(ErrorCode::HardwareError, "Failed to allocate compositor FBOs");
    }

    // Save previous GL viewport & FBO state so caller is unaffected.
    GLint prev_fbo = 0;
    GLint prev_viewport[4] = {0, 0, 0, 0};
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_VIEWPORT, prev_viewport);

    // Pass 1: YUV -> RGB with Phase E5 Zero-VRAM Stabilization UV warp (or use pre-uploaded RGB texture).
    GLuint active_video_tex = video.existing_rgb_tex;
    const bool apply_stab_in_composite = (active_video_tex != 0 && options.stab_enabled);
    if (active_video_tex == 0) {
        runPass1YuvToRgb(video, options);
        active_video_tex = video_fbo_.textureId();
    }

    // Pass 2: Turf Keying (bypassed cleanly with 0 ms cost when disabled).
    const bool use_turf_key = options.turf_keying_enabled &&
                              (scene == nullptr || scene->scene().turf_key_enabled);
    if (use_turf_key) {
        runPass2TurfKey(active_video_tex, options.turf_params);
    }

    // Build SceneGraph render command list ONCE per frame into reusable scratch buffer.
    render_cmds_scratch_.clear();
    if (scene != nullptr) {
        auto built = scene->buildRenderList(scene_time_ms, eval_ctx);
        render_cmds_scratch_.assign(
            std::make_move_iterator(built.begin()),
            std::make_move_iterator(built.end())
        );
    }

    // Pass 3A & 3B: 3D Pitch Homography + Telestration + Offside Plane (premultiplied RGBA).
    runPass3Telestration(render_cmds_scratch_, eval_ctx, use_turf_key);

    // Live viewport FreeType UTF-8 text overlay (TextCallout, RulerMeasure, PlayerRing badges).
    // When caller didn't supply a pre-composited overlay_tex (live viewport), rasterize & cache here.
    CompositorOptions effective_opts = options;
    if (effective_opts.overlay_tex == 0 && !render_cmds_scratch_.empty()) {
        const float sx = (eval_ctx.video_width > 0 && eval_ctx.video_width != width_)
            ? (static_cast<float>(width_) / static_cast<float>(eval_ctx.video_width))
            : 1.0f;
        const float sy = (eval_ctx.video_height > 0 && eval_ctx.video_height != height_)
            ? (static_cast<float>(height_) / static_cast<float>(eval_ctx.video_height))
            : 1.0f;
        text_cmds_scratch_.clear();
        for (const auto& c : render_cmds_scratch_) {
            if (!c.overlay_text.empty() && c.opacity > 0.02f) {
                auto copy = c;
                copy.overlay_anchor_px.x *= sx;
                copy.overlay_anchor_px.y *= sy;
                text_cmds_scratch_.push_back(std::move(copy));
            }
        }
        if (!text_cmds_scratch_.empty()) {
            const std::string key = render::TelestrationTextRasterizer::computeCacheKey(width_, height_, text_cmds_scratch_);
            if (key != text_overlay_cache_key_ || text_overlay_w_ != width_ || text_overlay_h_ != height_ || !text_overlay_tex_.valid()) {
                if (text_overlay_canvas_.cols != width_ || text_overlay_canvas_.rows != height_ || text_overlay_canvas_.type() != CV_8UC4) {
                    text_overlay_canvas_.create(height_, width_, CV_8UC4);
                }
                text_overlay_canvas_.setTo(cv::Scalar(0, 0, 0, 0));
                text_rasterizer_.renderCommands(text_overlay_canvas_, text_cmds_scratch_);
                const bool need_alloc = !text_overlay_tex_.valid() ||
                    text_overlay_tex_.width() != width_ ||
                    text_overlay_tex_.height() != height_;
                if (need_alloc) {
                    GLuint id = 0;
                    glGenTextures(1, &id);
                    glBindTexture(GL_TEXTURE_2D, id);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width_, height_, 0, GL_RGBA, GL_UNSIGNED_BYTE, text_overlay_canvas_.data);
                    text_overlay_tex_.assign(id, width_, height_);
                } else {
                    glBindTexture(GL_TEXTURE_2D, text_overlay_tex_.id());
                    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width_, height_, GL_RGBA, GL_UNSIGNED_BYTE, text_overlay_canvas_.data);
                }
                glBindTexture(GL_TEXTURE_2D, 0);
                text_overlay_w_ = width_;
                text_overlay_h_ = height_;
                text_overlay_cache_key_ = key;
                text_overlay_has_content_ = true;
            }
            if (text_overlay_has_content_ && text_overlay_tex_.valid()) {
                effective_opts.overlay_tex = text_overlay_tex_.id();
            }
        } else {
            text_overlay_has_content_ = false;
            text_overlay_cache_key_.clear();
        }
    }

    // Determine whether any Phase E4 post-scene passes are active.
    const bool run_xform = effective_opts.transform_2d_enabled &&
                           !effective_opts.transform_2d.isIdentity(width_, height_, width_, height_);
    const bool run_grade = !effective_opts.color_grade.isNeutral();
    const bool run_cas = effective_opts.cas_sharpen_strength > 1.0e-4f;
    const bool run_blur = effective_opts.gaussian_blur_radius > 0.05f;
    const bool run_trans = effective_opts.transition_suite.active &&
                           (effective_opts.transition_suite.type == 1 || effective_opts.transition_suite.to_tex != 0);
    const bool any_e4_pass = run_xform || run_grade || run_cas || run_blur || run_trans;

    if (!any_e4_pass) {
        // Fast path: 0 extra FBO draws when no E4 transform/FX/transition is active.
        ++neutral_fast_path_frames_;
        runPass4Composite(final_output_fbo_.fboId(), active_video_tex, scene, scene_time_ms, eval_ctx, effective_opts, true, apply_stab_in_composite);
    } else {
        // LOCKED PIPELINE ORDER:
        // Source Video -> E5 Stabilization Warp -> 3D Pitch Homography + Turf Keying + Telestration -> Transform2D ->
        // Uber Color Grade / CAS Sharpen / Separable Blur / Overlap Transitions -> Lower-Third / Watermark
        // Ping-pong strictly between <= 2 RGBA8 FBOs (effect_ping_fbo_ and final_output_fbo_).
        runPass4Composite(effect_ping_fbo_.fboId(), active_video_tex, scene, scene_time_ms, eval_ctx, effective_opts, false, apply_stab_in_composite);

        GlFramebuffer* cur_src = &effect_ping_fbo_;
        GlFramebuffer* cur_dst = &final_output_fbo_;
        auto swapPingPong = [&]() {
            std::swap(cur_src, cur_dst);
        };

        if (run_xform) {
            runPassTransform2D(cur_src->textureId(), cur_dst->fboId(), effective_opts.transform_2d);
            swapPingPong();
        }
        if (run_grade) {
            runPassColorGrade(cur_src->textureId(), cur_dst->fboId(), effective_opts.color_grade);
            swapPingPong();
        }
        if (run_cas) {
            runPassCasSharpen(cur_src->textureId(), cur_dst->fboId(), effective_opts.cas_sharpen_strength);
            swapPingPong();
        }
        if (run_blur) {
            // 2-pass separable blur: cur_src -> cur_dst (H) -> cur_src (V); result stays in cur_src!
            runPassGaussianBlur(cur_src->textureId(), cur_dst->fboId(), cur_dst->textureId(), cur_src->fboId(), effective_opts.gaussian_blur_radius);
        }
        if (run_trans) {
            runPassTransitionSuite(cur_src->textureId(), cur_dst->fboId(), effective_opts.transition_suite);
            swapPingPong();
        }

        const bool has_top_overlays = (effective_opts.overlay_tex != 0) ||
                                      (effective_opts.lower_third_tex != 0) ||
                                      (effective_opts.watermark_tex != 0) ||
                                      (effective_opts.burnout_tex != 0);
        if (has_top_overlays || cur_src != &final_output_fbo_) {
            // Ensure final result lands in final_output_fbo_ with top overlays composited on top.
            if (cur_src == &final_output_fbo_) {
                // Copy final_output_fbo_ -> effect_ping_fbo_ via neutral top-overlay pass or blit
                glBindFramebuffer(GL_READ_FRAMEBUFFER, final_output_fbo_.fboId());
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, effect_ping_fbo_.fboId());
                glBlitFramebuffer(0, 0, width_, height_, 0, 0, width_, height_, GL_COLOR_BUFFER_BIT, GL_NEAREST);
                cur_src = &effect_ping_fbo_;
            }
            runPassTopOverlays(cur_src->textureId(), final_output_fbo_.fboId(), effective_opts);
        }
    }

    // Optional child_hwnd_fallback Gizmo 2D overlay pass directly inside gl_hwnd_
    if (options.draw_gizmo_overlay) {
        runPassGizmoOverlay(final_output_fbo_.fboId(), options.gizmo_geom);
    }

    // Restore caller GL state.
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo));
    glViewport(prev_viewport[0], prev_viewport[1], prev_viewport[2], prev_viewport[3]);

    const GLenum err = glGetError();
    if (err != GL_NO_ERROR) {
        return Result<void>::failure(
            ErrorCode::HardwareError,
            "OpenGL error during FrameCompositor::renderFrame: " + std::to_string(err)
        );
    }

    ++frames_rendered_;
    return Result<void>::success();
}

} // namespace replaylark
