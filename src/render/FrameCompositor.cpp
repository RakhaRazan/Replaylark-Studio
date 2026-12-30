#include "render/FrameCompositor.hpp"

#include <algorithm>
#include <array>

namespace replaylark {

namespace {

void setUniformVec2(const GlShaderProgram* prog, const std::string& name, float x, float y) {
    const GLint loc = prog->uniformLocation(name);
    if (loc >= 0) {
        glUniform2f(loc, x, y);
    }
}

void setUniformVec3(const GlShaderProgram* prog, const std::string& name, float x, float y, float z) {
    const GLint loc = prog->uniformLocation(name);
    if (loc >= 0) {
        glUniform3f(loc, x, y, z);
    }
}

void setUniformVec4(
    const GlShaderProgram* prog,
    const std::string& name,
    float r,
    float g,
    float b,
    float a
) {
    const GLint loc = prog->uniformLocation(name);
    if (loc >= 0) {
        glUniform4f(loc, r, g, b, a);
    }
}

void setUniformMat3RowMajor(
    const GlShaderProgram* prog,
    const std::string& name,
    const Mat3x3& mat
) {
    const GLint loc = prog->uniformLocation(name);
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

    prog_yuv_ = p_yuv.value();
    prog_turf_key_ = p_turf.value();
    prog_telestration_3d_ = p_tele.value();
    prog_offside_plane_ = p_offside.value();
    prog_compositor_blend_ = p_blend.value();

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
    return Result<void>::success();
}

void FrameCompositor::shutdown() noexcept {
    video_fbo_.reset();
    turf_mask_fbo_.reset();
    telestration_fbo_.reset();
    final_output_fbo_.reset();

    tex_y_.reset();
    tex_u_.reset();
    tex_v_.reset();
    white_1x1_tex_.reset();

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
    const bool ok_out = final_output_fbo_.ensureSize(width, height, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
    if (!ok_vid || !ok_turf || !ok_tele || !ok_out) {
        return false;
    }
    width_ = width;
    height_ = height;
    return true;
}

void FrameCompositor::uploadYuvPlanes(const CompositorVideoInput& video) {
    auto ensurePlaneTex = [](GlTexture& tex, int w, int h, GLenum internal_fmt, GLenum fmt, const uint8_t* data, int stride) {
        if (data == nullptr || w <= 0 || h <= 0) {
            return;
        }
        if (!tex.valid() || tex.width() != w || tex.height() != h) {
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

    ensurePlaneTex(tex_y_, video.width, video.height, GL_R8, GL_RED, video.plane_y, video.stride_y);
    if (video.pixel_format == 0) {
        // NV12 interleaved UV
        ensurePlaneTex(tex_u_, cw, ch, GL_RG8, GL_RG, video.plane_u, video.stride_u / 2);
    } else {
        // YUV420P planar U and V
        ensurePlaneTex(tex_u_, cw, ch, GL_R8, GL_RED, video.plane_u, video.stride_u);
        ensurePlaneTex(tex_v_, cw, ch, GL_R8, GL_RED, video.plane_v, video.stride_v);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
}

void FrameCompositor::runPass1YuvToRgb(const CompositorVideoInput& video) {
    uploadYuvPlanes(video);

    glBindFramebuffer(GL_FRAMEBUFFER, video_fbo_.fboId());
    glViewport(0, 0, width_, height_);
    glDisable(GL_BLEND);

    prog_yuv_->use();
    prog_yuv_->setInt("uPixelFormat", video.pixel_format);
    prog_yuv_->setInt("uColorSpace", video.color_space);
    prog_yuv_->setInt("uFullRange", video.full_range);
    prog_yuv_->setInt("uTexY", 0);
    prog_yuv_->setInt("uTexU", 1);
    prog_yuv_->setInt("uTexV", 2);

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
    prog_turf_key_->setInt("uVideoTex", 0);
    setUniformVec3(
        prog_turf_key_,
        "uHsvMin",
        params.h_min / 180.0f,
        params.s_min / 255.0f,
        params.v_min / 255.0f
    );
    setUniformVec3(
        prog_turf_key_,
        "uHsvMax",
        params.h_max / 180.0f,
        params.s_max / 255.0f,
        params.v_max / 255.0f
    );
    prog_turf_key_->setFloat("uSoftness", params.feather);
    prog_turf_key_->setFloat("uKeyStrength", params.key_strength);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, video_rgb_tex);

    glBindVertexArray(fullscreen_vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
}

void FrameCompositor::runPass3Telestration(
    const telestration::SceneGraph* scene,
    int64_t scene_time_ms,
    const telestration::EvaluationContext& eval_ctx,
    bool turf_key_active
) {
    glBindFramebuffer(GL_FRAMEBUFFER, telestration_fbo_.fboId());
    glViewport(0, 0, width_, height_);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    if (scene == nullptr) {
        return;
    }

    const auto cmds = scene->buildRenderList(scene_time_ms, eval_ctx);
    if (cmds.empty()) {
        return;
    }

    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    const Mat3x3 H_inv = (eval_ctx.H_pitch_to_img != nullptr)
        ? *eval_ctx.H_pitch_to_img
        : Mat3x3::identity();

    const GLuint turf_tex = turf_key_active ? turf_mask_fbo_.textureId() : white_1x1_tex_.id();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, turf_tex);

    glBindVertexArray(mesh_vao_);
    glBindBuffer(GL_ARRAY_BUFFER, mesh_vbo_);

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
        prog->use();
        setUniformMat3RowMajor(prog, "uHomographyInv", H_inv);
        setUniformVec2(prog, "uVideoResolution", static_cast<float>(width_), static_cast<float>(height_));
        prog->setInt("uUseHomography", cmd.use_homography ? 1 : 0);
        prog->setInt("uTurfMaskTex", 0);
        prog->setInt("uUseTurfKey", (turf_key_active && cmd.use_turf_key) ? 1 : 0);
        setUniformVec4(
            prog,
            "uPrimaryColor",
            cmd.primary_color.r,
            cmd.primary_color.g,
            cmd.primary_color.b,
            cmd.primary_color.a
        );
        setUniformVec4(
            prog,
            "uFillColor",
            cmd.fill_color.r,
            cmd.fill_color.g,
            cmd.fill_color.b,
            cmd.fill_color.a
        );
        prog->setFloat("uOpacity", cmd.opacity);
        prog->setFloat("uAnimProgress", cmd.anim_progress);

        if (cmd.is_offside_plane) {
            prog->setInt("uDashed", cmd.dashed ? 1 : 0);
        } else {
            prog->setInt("uShapeType", cmd.shape_type);
            prog->setFloat("uCutoff", cmd.cutoff);
            prog->setFloat("uStrokeRatio", cmd.stroke_ratio);
        }

        glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(cmd.vertices.size()));
    }

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindVertexArray(0);
    glDisable(GL_BLEND);
}

void FrameCompositor::runPass4Composite(
    GLuint video_rgb_tex,
    const telestration::SceneGraph* scene,
    int64_t scene_time_ms,
    const telestration::EvaluationContext& eval_ctx,
    const CompositorOptions& options
) {
    glBindFramebuffer(GL_FRAMEBUFFER, final_output_fbo_.fboId());
    glViewport(0, 0, width_, height_);
    glDisable(GL_BLEND);

    prog_compositor_blend_->use();
    prog_compositor_blend_->setInt("uVideoTex", 0);
    prog_compositor_blend_->setInt("uTelestrationTex", 1);
    prog_compositor_blend_->setInt("uOverlayTex", 2);
    prog_compositor_blend_->setInt("uBurnoutTex", 3);
    prog_compositor_blend_->setInt("uTransitionVideoTex", 4);
    prog_compositor_blend_->setInt("uLowerThirdTex", 5);
    prog_compositor_blend_->setInt("uWatermarkTex", 6);
    setUniformVec2(
        prog_compositor_blend_,
        "uVideoResolution",
        static_cast<float>(width_),
        static_cast<float>(height_)
    );
    setUniformVec4(
        prog_compositor_blend_,
        "uCameraCropRect",
        options.camera_crop_rect.x,
        options.camera_crop_rect.y,
        options.camera_crop_rect.w,
        options.camera_crop_rect.h
    );
    setUniformVec4(
        prog_compositor_blend_,
        "uColorMatte",
        options.color_matte.r,
        options.color_matte.g,
        options.color_matte.b,
        options.color_matte.a
    );
    prog_compositor_blend_->setInt("uHasOverlayTex", options.overlay_tex != 0 ? 1 : 0);
    prog_compositor_blend_->setInt("uHasBurnoutTex", options.burnout_tex != 0 ? 1 : 0);

    // Clip transition uniforms
    const int trans_mode = (options.transition_mode == 1 && options.transition_video_tex == 0)
        ? 0
        : options.transition_mode;
    prog_compositor_blend_->setInt("uTransitionMode", trans_mode);
    prog_compositor_blend_->setFloat("uTransitionBlend", std::clamp(options.transition_blend, 0.0f, 1.0f));

    // Scene Dimming uniforms (auto-populated from SceneGraph unless overridden)
    telestration::SceneDimmingParams dim_params;
    std::vector<telestration::DimmingCutout> cutouts;
    if (options.override_dimming) {
        dim_params = options.dimming;
        cutouts = options.dimming_cutouts;
    } else if (scene != nullptr) {
        dim_params = scene->scene().dimming;
        if (dim_params.enabled) {
            cutouts = scene->collectDimmingCutouts(scene_time_ms, eval_ctx, 8);
        }
    }
    dim_params.clamp();
    prog_compositor_blend_->setInt("uDimmingEnabled", dim_params.enabled ? 1 : 0);
    prog_compositor_blend_->setFloat("uDimmingOpacity", dim_params.opacity);
    prog_compositor_blend_->setFloat("uDimmingFeatherPx", dim_params.feather_px);
    const int cutout_count = std::min(static_cast<int>(cutouts.size()), 8);
    prog_compositor_blend_->setInt("uDimmingCutoutCount", cutout_count);
    if (cutout_count > 0) {
        std::array<float, 8 * 4> cutout_data{};
        for (int i = 0; i < cutout_count; ++i) {
            cutout_data[static_cast<size_t>(i * 4 + 0)] = cutouts[static_cast<size_t>(i)].cx;
            cutout_data[static_cast<size_t>(i * 4 + 1)] = cutouts[static_cast<size_t>(i)].cy;
            cutout_data[static_cast<size_t>(i * 4 + 2)] = cutouts[static_cast<size_t>(i)].rx;
            cutout_data[static_cast<size_t>(i * 4 + 3)] = cutouts[static_cast<size_t>(i)].ry;
        }
        const GLint loc = prog_compositor_blend_->uniformLocation("uDimmingCutouts");
        if (loc >= 0) {
            glUniform4fv(loc, cutout_count, cutout_data.data());
        }
    }

    // Magnifier / Zoom Loupes uniforms (up to 4 active loupes)
    std::vector<telestration::MagnifierRenderParams> mags = options.magnifiers;
    if (scene != nullptr && mags.size() < 4) {
        auto scene_mags = scene->collectMagnifiers(scene_time_ms, 4 - static_cast<int>(mags.size()));
        for (auto& m : scene_mags) {
            mags.push_back(m);
        }
    }
    const int mag_count = std::min(static_cast<int>(mags.size()), 4);
    prog_compositor_blend_->setInt("uMagnifierCount", mag_count);
    if (mag_count > 0) {
        std::array<float, 4 * 4> pos_data{};
        std::array<float, 4 * 4> param_data{};
        std::array<float, 4 * 4> border_data{};
        for (int i = 0; i < mag_count; ++i) {
            const auto& m = mags[static_cast<size_t>(i)];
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
        if (const GLint loc = prog_compositor_blend_->uniformLocation("uMagPos"); loc >= 0) {
            glUniform4fv(loc, mag_count, pos_data.data());
        }
        if (const GLint loc = prog_compositor_blend_->uniformLocation("uMagParams"); loc >= 0) {
            glUniform4fv(loc, mag_count, param_data.data());
        }
        if (const GLint loc = prog_compositor_blend_->uniformLocation("uMagBorderColor"); loc >= 0) {
            glUniform4fv(loc, mag_count, border_data.data());
        }
    }

    // Cached Broadcast Lower-Third uniforms
    prog_compositor_blend_->setInt("uHasLowerThirdTex", options.lower_third_tex != 0 ? 1 : 0);
    setUniformVec4(
        prog_compositor_blend_,
        "uLowerThirdRect",
        options.lower_third_rect.x,
        options.lower_third_rect.y,
        options.lower_third_rect.w,
        options.lower_third_rect.h
    );
    prog_compositor_blend_->setFloat("uLowerThirdOpacity", std::clamp(options.lower_third_opacity, 0.0f, 1.0f));

    // Cached Club Watermark uniforms
    prog_compositor_blend_->setInt("uHasWatermarkTex", options.watermark_tex != 0 ? 1 : 0);
    setUniformVec4(
        prog_compositor_blend_,
        "uWatermarkRect",
        options.watermark_rect.x,
        options.watermark_rect.y,
        options.watermark_rect.w,
        options.watermark_rect.h
    );
    prog_compositor_blend_->setFloat("uWatermarkOpacity", std::clamp(options.watermark_opacity, 0.0f, 1.0f));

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

    // Save previous GL viewport & FBO state so caller (ImGui/GLFW) is unaffected.
    GLint prev_fbo = 0;
    GLint prev_viewport[4] = {0, 0, 0, 0};
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_VIEWPORT, prev_viewport);

    // Pass 1: YUV -> RGB (or use pre-uploaded RGB texture).
    GLuint active_video_tex = video.existing_rgb_tex;
    if (active_video_tex == 0) {
        runPass1YuvToRgb(video);
        active_video_tex = video_fbo_.textureId();
    }

    // Pass 2: Turf Keying (bypassed cleanly with 0 ms cost when disabled).
    const bool use_turf_key = options.turf_keying_enabled &&
                              (scene == nullptr || scene->scene().turf_key_enabled);
    if (use_turf_key) {
        runPass2TurfKey(active_video_tex, options.turf_params);
    }

    // Pass 3A & 3B: Telestration 3D / 2D + Offside Plane.
    runPass3Telestration(scene, scene_time_ms, eval_ctx, use_turf_key);

    // Pass 4: Final Z-order Composite.
    runPass4Composite(active_video_tex, scene, scene_time_ms, eval_ctx, options);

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

    return Result<void>::success();
}

} // namespace replaylark
