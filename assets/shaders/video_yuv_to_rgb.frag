#version 330 core

in vec2 vTexCoord;
out vec4 FragColor;

uniform sampler2D uTexY;
uniform sampler2D uTexU;
uniform sampler2D uTexV;

// 0 = NV12 (uTexY = GL_R8, uTexU = GL_RG8 interleaved UV)
// 1 = YUV420P (uTexY = GL_R8, uTexU = GL_R8 U, uTexV = GL_R8 V)
uniform int uPixelFormat;

// 0 = BT.601, 1 = BT.709
uniform int uColorSpace;

// 0 = limited (studio swing 16..235 / 16..240), 1 = full (0..255)
uniform int uFullRange;

// Phase E5: Zero-VRAM stabilization UV warp (identity when disabled).
uniform int uStabEnabled;
uniform mat3 u_stab_uv_matrix;

void main() {
    vec2 uvSample = vTexCoord;
    if (uStabEnabled != 0) {
        uvSample = clamp((u_stab_uv_matrix * vec3(vTexCoord, 1.0)).xy, vec2(0.0), vec2(1.0));
    }

    float y = texture(uTexY, uvSample).r;
    float u = 0.5;
    float v = 0.5;

    if (uPixelFormat == 0) {
        vec2 uv = texture(uTexU, uvSample).rg;
        u = uv.r;
        v = uv.g;
    } else {
        u = texture(uTexU, uvSample).r;
        v = texture(uTexV, uvSample).r;
    }

    if (uFullRange == 0) {
        y = (y - (16.0 / 255.0)) * (255.0 / 219.0);
        u = (u - (128.0 / 255.0)) * (255.0 / 224.0);
        v = (v - (128.0 / 255.0)) * (255.0 / 224.0);
    } else {
        u = u - 0.5;
        v = v - 0.5;
    }

    vec3 rgb;
    if (uColorSpace == 1) {
        // ITU-R BT.709
        rgb.r = y + 1.5748 * v;
        rgb.g = y - 0.187324 * u - 0.468124 * v;
        rgb.b = y + 1.8556 * u;
    } else {
        // ITU-R BT.601
        rgb.r = y + 1.402 * v;
        rgb.g = y - 0.344136 * u - 0.714136 * v;
        rgb.b = y + 1.772 * u;
    }

    FragColor = vec4(clamp(rgb, 0.0, 1.0), 1.0);
}
