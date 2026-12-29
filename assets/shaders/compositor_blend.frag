#version 330 core

in vec2 vTexCoord;
out vec4 FragColor;

uniform sampler2D uVideoTex;
uniform sampler2D uTelestrationTex;
uniform sampler2D uOverlayTex;
uniform sampler2D uBurnoutTex;

uniform vec4 uColorMatte; // Optional dim/tint matte over video (a = 0.0 when disabled).
uniform int uHasOverlayTex;
uniform int uHasBurnoutTex;

void main() {
    // Strict Z-order: Video -> ColorMatte -> Telestration3D -> Text/Logo Overlay -> BurnoutText.
    vec3 col = texture(uVideoTex, vTexCoord).rgb;

    // 1. ColorMatte
    col = mix(col, uColorMatte.rgb, clamp(uColorMatte.a, 0.0, 1.0));

    // 2. Telestration3D (pre-keyed against turf mask in Pass 3)
    vec4 tele = texture(uTelestrationTex, vTexCoord);
    col = mix(col, tele.rgb, clamp(tele.a, 0.0, 1.0));

    // 3. Text / Logo Overlay
    if (uHasOverlayTex != 0) {
        vec4 ov = texture(uOverlayTex, vTexCoord);
        col = mix(col, ov.rgb, clamp(ov.a, 0.0, 1.0));
    }

    // 4. BurnoutText (watermark / broadcast timestamp)
    if (uHasBurnoutTex != 0) {
        vec4 bt = texture(uBurnoutTex, vTexCoord);
        col = mix(col, bt.rgb, clamp(bt.a, 0.0, 1.0));
    }

    FragColor = vec4(clamp(col, 0.0, 1.0), 1.0);
}
