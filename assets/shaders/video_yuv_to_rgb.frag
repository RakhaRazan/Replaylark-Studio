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

void main() {
    float y = texture(uTexY, vTexCoord).r;
    float u = 0.5;
    float v = 0.5;

    if (uPixelFormat == 0) {
        vec2 uv = texture(uTexU, vTexCoord).rg;
        u = uv.r;
        v = uv.g;
    } else {
        u = texture(uTexU, vTexCoord).r;
        v = texture(uTexV, vTexCoord).r;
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
