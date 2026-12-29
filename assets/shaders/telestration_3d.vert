#version 330 core

layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aLocalUv;

uniform mat3 uHomographyInv;
uniform vec2 uVideoResolution;
uniform int uUseHomography;

out vec2 vLocalUv;
out vec2 vScreenUv;

void main() {
    vec2 px = aPos;
    if (uUseHomography != 0) {
        vec3 projected = uHomographyInv * vec3(aPos, 1.0);
        float w = (abs(projected.z) > 1.0e-5) ? projected.z : 1.0;
        px = projected.xy / w;
    }

    vec2 safeRes = max(uVideoResolution, vec2(1.0, 1.0));
    vec2 uv = px / safeRes;
    // Matches video_yuv_to_rgb.vert convention: UV (0, 0) -> NDC (-1, -1).
    vec2 ndc = uv * 2.0 - 1.0;

    vLocalUv = aLocalUv;
    vScreenUv = uv;
    gl_Position = vec4(ndc, 0.0, 1.0);
}
