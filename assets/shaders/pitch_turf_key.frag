#version 330 core

in vec2 vTexCoord;
out vec4 FragColor;

uniform sampler2D uVideoTex;
// Normalized [0..1] HSV bounds (H = OpenCV_H / 180.0, S = S / 255.0, V = V / 255.0).
uniform vec3 uHsvMin;
uniform vec3 uHsvMax;
uniform float uSoftness;
uniform float uKeyStrength;

vec3 rgbToHsv(vec3 c) {
    vec4 K = vec4(0.0, -1.0 / 3.0, 2.0 / 3.0, -1.0);
    vec4 p = mix(vec4(c.bg, K.wz), vec4(c.gb, K.xy), step(c.b, c.g));
    vec4 q = mix(vec4(p.xyw, c.r), vec4(c.r, p.yzx), step(p.x, c.r));
    float d = q.x - min(q.w, q.y);
    float e = 1.0e-5;
    return vec3(abs(q.z + (q.w - q.y) / (6.0 * d + e)), d / (q.x + e), q.x);
}

void main() {
    vec3 rgb = texture(uVideoTex, vTexCoord).rgb;
    vec3 hsv = rgbToHsv(rgb);

    float soft = max(0.005, uSoftness);
    float hIn = smoothstep(uHsvMin.x - soft, uHsvMin.x + soft, hsv.x) *
                (1.0 - smoothstep(uHsvMax.x - soft, uHsvMax.x + soft, hsv.x));
    float sIn = smoothstep(uHsvMin.y - soft, uHsvMin.y + soft, hsv.y) *
                (1.0 - smoothstep(uHsvMax.y - soft, uHsvMax.y + soft, hsv.y));
    float vIn = smoothstep(uHsvMin.z - soft, uHsvMin.z + soft, hsv.z) *
                (1.0 - smoothstep(uHsvMax.z - soft, uHsvMax.z + soft, hsv.z));

    // 1.0 = grass turf, 0.0 = player / foreground / bright pitch line.
    float rawMask = clamp(hIn * sIn * vIn, 0.0, 1.0);
    float finalMask = mix(1.0, rawMask, clamp(uKeyStrength, 0.0, 1.0));
    FragColor = vec4(finalMask, finalMask, finalMask, 1.0);
}
