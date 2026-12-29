#version 330 core

in vec2 vLocalUv;
in vec2 vScreenUv;
out vec4 FragColor;

uniform sampler2D uTurfMaskTex;
uniform int uUseTurfKey;
uniform int uShapeType;       // 0 = SDF ring, 1 = solid/stroke, 2 = spotlight cone, 3 = dashed stroke
uniform vec4 uPrimaryColor;
uniform vec4 uFillColor;
uniform float uOpacity;
uniform float uAnimProgress;
uniform float uCutoff;
uniform float uStrokeRatio;

void main() {
    vec3 color = uPrimaryColor.rgb;
    float alpha = 0.0;

    if (uShapeType == 0) {
        // Crisp SDF anti-aliased ground ring with optional soft fill.
        float dist = length(vLocalUv);
        float aa = max(fwidth(dist), 0.015);
        float outerEdge = 1.0 - smoothstep(1.0 - aa, 1.0 + aa, dist);
        float innerR = clamp(1.0 - uStrokeRatio, 0.45, 0.94);
        float innerEdge = smoothstep(innerR - aa, innerR + aa, dist);
        float ringMask = outerEdge * innerEdge;
        float fillMask = (1.0 - smoothstep(innerR - aa, innerR + aa, dist)) * uFillColor.a;

        color = mix(uFillColor.rgb, uPrimaryColor.rgb, clamp(ringMask * 1.4, 0.0, 1.0));
        alpha = clamp(max(ringMask, fillMask), 0.0, 1.0);
    } else if (uShapeType == 2) {
        // Perspective vertical spotlight cone with smooth horizontal + vertical falloff.
        float horiz = 1.0 - smoothstep(clamp(1.0 - uCutoff, 0.1, 0.95), 1.0, abs(vLocalUv.x));
        float vert = smoothstep(1.0, 0.05, vLocalUv.y) * smoothstep(0.0, 0.08, vLocalUv.y + 0.04);
        color = mix(uFillColor.rgb, uPrimaryColor.rgb, 0.5);
        alpha = clamp(horiz * vert, 0.0, 1.0);
    } else if (uShapeType == 3) {
        // Dashed stroke along vLocalUv.x with crisp SDF edge across vLocalUv.y.
        float aa = max(fwidth(vLocalUv.y), 0.04);
        float edge = 1.0 - smoothstep(1.0 - aa, 1.0 + aa, abs(vLocalUv.y));
        float dashPhase = fract(vLocalUv.x * 0.45);
        float dashMask = 1.0 - smoothstep(0.58, 0.64, dashPhase);
        alpha = edge * dashMask;
    } else {
        // Solid fill or crisp anti-aliased stroke quad.
        float aa = max(fwidth(vLocalUv.y), 0.03);
        float edge = 1.0 - smoothstep(1.0 - aa, 1.0 + aa, abs(vLocalUv.y));
        alpha = (abs(vLocalUv.y) > 0.001) ? edge : 1.0;
    }

    float turfFactor = mix(1.0, texture(uTurfMaskTex, clamp(vScreenUv, 0.0, 1.0)).r, float(uUseTurfKey));
    float finalAlpha = clamp(alpha * uOpacity * clamp(uAnimProgress, 0.0, 1.0) * turfFactor, 0.0, 1.0);
    if (finalAlpha <= 0.001) {
        discard;
    }

    FragColor = vec4(color, finalAlpha);
}
