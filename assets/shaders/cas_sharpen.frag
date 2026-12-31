#version 330 core

in vec2 vTexCoord;
out vec4 FragColor;

uniform sampler2D u_tex;
uniform vec2 u_texelSize;
uniform float u_strength; // [0.0, 1.0]

void main() {
    vec4 center = texture(u_tex, vTexCoord);
    float strength = clamp(u_strength, 0.0, 1.0);
    if (strength <= 1.0e-4) {
        FragColor = center;
        return;
    }

    // 3x3 neighborhood:
    // a b c
    // d e f
    // g h i
    vec3 a = texture(u_tex, vTexCoord + vec2(-u_texelSize.x, -u_texelSize.y)).rgb;
    vec3 b = texture(u_tex, vTexCoord + vec2( 0.0,          -u_texelSize.y)).rgb;
    vec3 c = texture(u_tex, vTexCoord + vec2( u_texelSize.x, -u_texelSize.y)).rgb;
    vec3 d = texture(u_tex, vTexCoord + vec2(-u_texelSize.x,  0.0)).rgb;
    vec3 e = center.rgb;
    vec3 f = texture(u_tex, vTexCoord + vec2( u_texelSize.x,  0.0)).rgb;
    vec3 g = texture(u_tex, vTexCoord + vec2(-u_texelSize.x,  u_texelSize.y)).rgb;
    vec3 h = texture(u_tex, vTexCoord + vec2( 0.0,           u_texelSize.y)).rgb;
    vec3 i = texture(u_tex, vTexCoord + vec2( u_texelSize.x,  u_texelSize.y)).rgb;

    // Soft min/max across cross + full 3x3
    vec3 mn = min(min(min(d, e), min(f, b)), h);
    vec3 mn2 = min(min(min(a, c), min(g, i)), mn);
    mn += mn2;

    vec3 mx = max(max(max(d, e), max(f, b)), h);
    vec3 mx2 = max(max(max(a, c), max(g, i)), mx);
    mx += mx2;

    vec3 rcpM = 1.0 / max(mx, vec3(1.0e-5));
    vec3 amp = sqrt(clamp(min(mn, 2.0 - mx) * rcpM, vec3(0.0), vec3(1.0)));

    // Contrast-adaptive negative sharpening weight
    float peak = -1.0 / mix(8.0, 5.0, strength);
    vec3 w = amp * peak;

    vec3 sharp = ((b + d + f + h) * w + e) / max(1.0 + 4.0 * w, vec3(1.0e-4));
    vec3 outRgb = clamp(mix(e, sharp, strength), 0.0, 1.0);
    FragColor = vec4(outRgb, center.a);
}
