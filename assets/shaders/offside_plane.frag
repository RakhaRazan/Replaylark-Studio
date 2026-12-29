#version 330 core

in vec2 vLocalUv;
in vec2 vScreenUv;
out vec4 FragColor;

uniform sampler2D uTurfMaskTex;
uniform int uUseTurfKey;
uniform vec4 uPrimaryColor;
uniform vec4 uFillColor;
uniform float uOpacity;
uniform float uAnimProgress;
uniform int uDashed;

void main() {
    // vLocalUv.x in [0..1] across plane thickness, vLocalUv.y in [0..1] along pitch width.
    float distCenter = abs(vLocalUv.x - 0.5) * 2.0;
    float aa = max(fwidth(distCenter), 0.04);

    // Crisp center core line + subtle translucent depth ribbon.
    float coreLine = 1.0 - smoothstep(0.28 - aa, 0.28 + aa, distCenter);
    float ribbon = (1.0 - smoothstep(0.85 - aa, 1.0, distCenter)) * 0.35;

    // Gentle fade near far touchline (vLocalUv.y near 0 or 1).
    float edgeFade = smoothstep(0.0, 0.06, vLocalUv.y) * smoothstep(1.0, 0.94, vLocalUv.y);

    float dashMask = 1.0;
    if (uDashed != 0) {
        float phase = fract(vLocalUv.y * 28.0);
        dashMask = mix(0.28, 1.0, 1.0 - smoothstep(0.55, 0.65, phase));
    }

    float shapeAlpha = clamp(max(coreLine * dashMask, ribbon), 0.0, 1.0) * edgeFade;
    float turfFactor = mix(1.0, texture(uTurfMaskTex, clamp(vScreenUv, 0.0, 1.0)).r, float(uUseTurfKey));

    vec3 color = mix(uFillColor.rgb, uPrimaryColor.rgb, coreLine);
    float finalAlpha = clamp(shapeAlpha * uOpacity * clamp(uAnimProgress, 0.0, 1.0) * turfFactor, 0.0, 1.0);
    if (finalAlpha <= 0.001) {
        discard;
    }

    FragColor = vec4(color, finalAlpha);
}
