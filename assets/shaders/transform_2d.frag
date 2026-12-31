#version 330 core

in vec2 vTexCoord;
out vec4 FragColor;

uniform sampler2D u_tex;
uniform vec3 u_invAffineRow0; // (m00, m01, m02) mapping outPx -> inPx
uniform vec3 u_invAffineRow1; // (m10, m11, m12) mapping outPx -> inPx
uniform vec2 u_inSize;
uniform vec2 u_outSize;
uniform vec4 u_cropBounds;    // (minX_px, minY_px, maxX_px, maxY_px) in input pixels
uniform float u_opacity;

void main() {
    vec2 outPx = vTexCoord * u_outSize;
    vec2 inPx = vec2(
        u_invAffineRow0.x * outPx.x + u_invAffineRow0.y * outPx.y + u_invAffineRow0.z,
        u_invAffineRow1.x * outPx.x + u_invAffineRow1.y * outPx.y + u_invAffineRow1.z
    );

    // Anti-aliased 1-pixel edge feather against cropped source bounds
    float edgeL = smoothstep(u_cropBounds.x - 0.5, u_cropBounds.x + 0.5, inPx.x);
    float edgeR = 1.0 - smoothstep(u_cropBounds.z - 0.5, u_cropBounds.z + 0.5, inPx.x);
    float edgeT = smoothstep(u_cropBounds.y - 0.5, u_cropBounds.y + 0.5, inPx.y);
    float edgeB = 1.0 - smoothstep(u_cropBounds.w - 0.5, u_cropBounds.w + 0.5, inPx.y);
    float boundsMask = edgeL * edgeR * edgeT * edgeB;

    if (boundsMask <= 1.0e-4) {
        FragColor = vec4(0.0);
        return;
    }

    vec2 inUv = clamp(inPx / max(u_inSize, vec2(1.0)), vec2(0.0), vec2(1.0));
    vec4 src = texture(u_tex, inUv);
    float a = clamp(src.a * boundsMask * clamp(u_opacity, 0.0, 1.0), 0.0, 1.0);
    // Output premultiplied RGBA (zero dark edge halos under GL_ONE, GL_ONE_MINUS_SRC_ALPHA)
    vec3 straightRgb = (src.a > 1.0e-4) ? (src.rgb / src.a) : vec3(0.0);
    FragColor = vec4(clamp(straightRgb, 0.0, 1.0) * a, a);
}
