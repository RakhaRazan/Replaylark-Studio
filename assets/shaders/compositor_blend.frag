#version 330 core

in vec2 vTexCoord;
out vec4 FragColor;

uniform sampler2D uVideoTex;
uniform sampler2D uTelestrationTex;
uniform sampler2D uOverlayTex;
uniform sampler2D uBurnoutTex;
uniform sampler2D uTransitionVideoTex;
uniform sampler2D uLowerThirdTex;
uniform sampler2D uWatermarkTex;

uniform vec4 uColorMatte; // Optional dim/tint matte over video (a = 0.0 when disabled).
uniform int uHasOverlayTex;
uniform int uHasBurnoutTex;

// Resolution in pixels for anti-aliased pixel-space feathering and loupe rims.
uniform vec2 uVideoResolution;

// Keyframed Tactical Camera Zoom/Pan normalized crop rect (x, y, w, h).
// Default (0, 0, 1, 1) = identity; keeps 3D homography + turf keying + telestrations pixel-locked.
uniform vec4 uCameraCropRect;

// Phase E5: Zero-VRAM stabilization UV warp for pre-uploaded RGB path (identity when disabled).
uniform int uStabApplyInComposite;
uniform mat3 u_stab_uv_matrix;

// Clip Transition (0 = None, 1 = Crossfade, 2 = DipToBlack).
uniform int uTransitionMode;
uniform float uTransitionBlend;

// Real Scene Dimming & Spotlight Mask (up to 8 elliptical cutout regions).
uniform int uDimmingEnabled;
uniform float uDimmingOpacity;
uniform float uDimmingFeatherPx;
uniform int uDimmingCutoutCount;
uniform vec4 uDimmingCutouts[8]; // (cx_norm, cy_norm, rx_norm, ry_norm)

// Magnifier / Zoom Loupes (up to 4 active loupes sampling clean uVideoTex).
uniform int uMagnifierCount;
uniform vec4 uMagPos[4];         // (source_x, source_y, display_x, display_y)
uniform vec4 uMagParams[4];      // (radius_norm, zoom_factor, border_width_px, show_crosshair)
uniform vec4 uMagBorderColor[4]; // (r, g, b, opacity)

// Cached Broadcast Lower-Third card.
uniform int uHasLowerThirdTex;
uniform vec4 uLowerThirdRect;    // (x_norm, y_norm, w_norm, h_norm)
uniform float uLowerThirdOpacity;

// Cached Club / Channel Watermark.
uniform int uHasWatermarkTex;
uniform vec4 uWatermarkRect;     // (x_norm, y_norm, w_norm, h_norm)
uniform float uWatermarkOpacity;

float distToSegmentPx(vec2 p, vec2 a, vec2 b) {
    vec2 ab = b - a;
    float lenSq = dot(ab, ab);
    if (lenSq < 1.0e-4) {
        return length(p - a);
    }
    float t = clamp(dot(p - a, ab) / lenSq, 0.0, 1.0);
    return length(p - (a + ab * t));
}

void main() {
    // Strict Z-order:
    // Video -> Transition -> SceneDimming -> ColorMatte -> Telestration3D ->
    // Magnifiers -> Text/Logo Overlay -> LowerThird -> Watermark -> BurnoutText.
    vec2 cropW = max(uCameraCropRect.zw, vec2(1.0e-4, 1.0e-4));
    vec2 sceneUv = clamp(uCameraCropRect.xy + vTexCoord * cropW, vec2(0.0), vec2(1.0));
    vec2 videoUv = sceneUv;
    if (uStabApplyInComposite != 0) {
        videoUv = clamp((u_stab_uv_matrix * vec3(sceneUv, 1.0)).xy, vec2(0.0), vec2(1.0));
    }
    vec3 col = texture(uVideoTex, videoUv).rgb;

    // 0. Clip Transition
    if (uTransitionMode == 1) {
        vec3 otherCol = texture(uTransitionVideoTex, sceneUv).rgb;
        col = mix(col, otherCol, clamp(uTransitionBlend, 0.0, 1.0));
    } else if (uTransitionMode == 2) {
        col *= (1.0 - clamp(uTransitionBlend, 0.0, 1.0));
    }

    vec2 res = max(uVideoResolution, vec2(1.0, 1.0));

    // 0.5 Real Scene Dimming with soft elliptical spotlight/ring cutouts
    if (uDimmingEnabled != 0) {
        float keepBright = 0.0;
        float featherPx = max(uDimmingFeatherPx, 1.0);
        for (int i = 0; i < 8; ++i) {
            if (i >= uDimmingCutoutCount) {
                break;
            }
            vec4 c = uDimmingCutouts[i];
            vec2 deltaPx = (sceneUv - c.xy) * res;
            vec2 radPx = max(c.zw * res, vec2(2.0, 2.0));
            vec2 q = deltaPx / radPx;
            float d = length(q);
            vec2 dir = normalize(q + vec2(1.0e-5, 0.0));
            float avgRadPx = max(length(radPx * dir), 2.0);
            float featherNorm = featherPx / avgRadPx;
            float cutout = 1.0 - smoothstep(
                max(0.0, 1.0 - featherNorm * 0.5),
                1.0 + featherNorm * 0.5,
                d
            );
            keepBright = max(keepBright, cutout);
        }
        float dimAlpha = clamp(uDimmingOpacity, 0.0, 0.75) * (1.0 - keepBright);
        col *= (1.0 - dimAlpha);
    }

    // 1. ColorMatte
    col = mix(col, uColorMatte.rgb, clamp(uColorMatte.a, 0.0, 1.0));

    // 2. Telestration3D (pre-keyed against turf mask in Pass 3; premultiplied Porter-Duff Over)
    vec4 tele = texture(uTelestrationTex, sceneUv);
    col = tele.rgb + col * (1.0 - clamp(tele.a, 0.0, 1.0));

    // 2.5 Magnifier / Zoom Loupes (sampling high-res uVideoTex BEFORE telestration burn-in)
    if (uMagnifierCount > 0) {
        vec2 fragPx = sceneUv * res;
        float minDim = min(res.x, res.y);
        for (int i = 0; i < 4; ++i) {
            if (i >= uMagnifierCount) {
                break;
            }
            vec2 srcUv = uMagPos[i].xy;
            vec2 dispUv = uMagPos[i].zw;
            float radiusPx = max(8.0, uMagParams[i].x * minDim);
            float zoom = max(1.0, uMagParams[i].y);
            float borderW = clamp(uMagParams[i].z, 1.0, 12.0);
            bool showCrosshair = (uMagParams[i].w > 0.5);
            vec3 rimColor = uMagBorderColor[i].rgb;
            float magAlpha = clamp(uMagBorderColor[i].a, 0.0, 1.0);

            vec2 dispPx = dispUv * res;
            vec2 srcPx = srcUv * res;
            float distDisp = length(fragPx - dispPx);

            // Optional connecting leader line + target dot when loupe is offset from source
            float offsetDist = length(dispPx - srcPx);
            if (offsetDist > radiusPx + 4.0) {
                vec2 dir = (dispPx - srcPx) / offsetDist;
                vec2 edgePx = dispPx - dir * radiusPx;
                float lineD = distToSegmentPx(fragPx, srcPx, edgePx);
                float lineMask = (1.0 - smoothstep(1.0, 2.4, lineD)) * step(radiusPx, distDisp);
                float dotD = length(fragPx - srcPx);
                float dotMask = 1.0 - smoothstep(3.0, 4.5, dotD);
                float leaderAlpha = clamp(max(lineMask * 0.85, dotMask * 0.95), 0.0, 1.0) * magAlpha;
                col = mix(col, rimColor, leaderAlpha);
            }

            // Subtle circular drop shadow behind the loupe
            float shadowDist = length(fragPx - (dispPx + vec2(0.0, 4.0)));
            float shadowMask = (1.0 - smoothstep(radiusPx - 2.0, radiusPx + 12.0, shadowDist)) *
                               smoothstep(radiusPx - 1.5, radiusPx + 1.0, distDisp);
            col = mix(col, vec3(0.0), shadowMask * 0.42 * magAlpha);

            // Loupe interior + crisp anti-aliased rim
            float outerMask = 1.0 - smoothstep(radiusPx - 1.0, radiusPx + 0.8, distDisp);
            if (outerMask > 0.001) {
                vec2 zoomedUv = srcUv + (sceneUv - dispUv) / zoom;
                vec3 magCol = texture(uVideoTex, clamp(zoomedUv, vec2(0.0), vec2(1.0))).rgb;

                if (showCrosshair) {
                    vec2 rel = abs(fragPx - dispPx);
                    float crossArm = clamp(radiusPx * 0.16, 6.0, 18.0);
                    float crossGap = 3.0;
                    float hBar = (1.0 - smoothstep(0.6, 1.4, rel.y)) *
                                 step(crossGap, rel.x) * (1.0 - smoothstep(crossArm - 1.0, crossArm, rel.x));
                    float vBar = (1.0 - smoothstep(0.6, 1.4, rel.x)) *
                                 step(crossGap, rel.y) * (1.0 - smoothstep(crossArm - 1.0, crossArm, rel.y));
                    float crossMask = clamp(max(hBar, vBar), 0.0, 1.0);
                    magCol = mix(magCol, rimColor, crossMask * 0.72);
                }

                float rimMask = smoothstep(radiusPx - borderW - 1.0, radiusPx - borderW + 0.5, distDisp);
                vec3 finalMag = mix(magCol, rimColor, clamp(rimMask, 0.0, 1.0));
                col = mix(col, finalMag, outerMask * magAlpha);
            }
        }
    }

    // 3. Text / Logo Overlay
    if (uHasOverlayTex != 0) {
        vec4 ov = texture(uOverlayTex, vTexCoord);
        col = mix(col, ov.rgb, clamp(ov.a, 0.0, 1.0));
    }

    // 3.5 Cached Broadcast Lower-Third
    if (uHasLowerThirdTex != 0 && uLowerThirdRect.z > 0.0001 && uLowerThirdRect.w > 0.0001) {
        vec2 ltUv = (vTexCoord - uLowerThirdRect.xy) / uLowerThirdRect.zw;
        if (ltUv.x >= 0.0 && ltUv.x <= 1.0 && ltUv.y >= 0.0 && ltUv.y <= 1.0) {
            vec4 lt = texture(uLowerThirdTex, ltUv);
            col = mix(col, lt.rgb, clamp(lt.a * uLowerThirdOpacity, 0.0, 1.0));
        }
    }

    // 3.75 Cached Club / Channel Watermark
    if (uHasWatermarkTex != 0 && uWatermarkRect.z > 0.0001 && uWatermarkRect.w > 0.0001) {
        vec2 wmUv = (vTexCoord - uWatermarkRect.xy) / uWatermarkRect.zw;
        if (wmUv.x >= 0.0 && wmUv.x <= 1.0 && wmUv.y >= 0.0 && wmUv.y <= 1.0) {
            vec4 wm = texture(uWatermarkTex, wmUv);
            col = mix(col, wm.rgb, clamp(wm.a * uWatermarkOpacity, 0.0, 1.0));
        }
    }

    // 4. BurnoutText (watermark / broadcast timestamp)
    if (uHasBurnoutTex != 0) {
        vec4 bt = texture(uBurnoutTex, vTexCoord);
        col = mix(col, bt.rgb, clamp(bt.a, 0.0, 1.0));
    }

    FragColor = vec4(clamp(col, 0.0, 1.0), 1.0);
}
