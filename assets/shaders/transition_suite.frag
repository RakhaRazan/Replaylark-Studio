#version 330 core

in vec2 vTexCoord;
out vec4 FragColor;

uniform sampler2D u_from;
uniform sampler2D u_to;
uniform float u_progress; // [0.0, 1.0]
uniform int u_type;       // 0=Dissolve, 1=DipToBlack, 2=Wipe, 3=Slide, 4=Push
uniform vec4 u_params;    // x=dir(0..3) or lumaBurn(0/1), y=feather, z/w=reserved

void main() {
    float p = clamp(u_progress, 0.0, 1.0);
    vec2 uv = vTexCoord;

    if (u_type == 0) {
        // Dissolve (standard crossfade or optional luma-burn dissolve when u_params.x > 0.5)
        vec4 cFrom = texture(u_from, uv);
        vec4 cTo = texture(u_to, uv);
        if (u_params.x > 0.5) {
            float luma = 0.25 + 0.75 * dot(cFrom.rgb, vec3(0.299, 0.587, 0.114));
            float feather = max(0.04, u_params.y);
            float m = smoothstep(p - feather, p + feather, luma);
            FragColor = mix(cTo, cFrom, m);
        } else {
            FragColor = mix(cFrom, cTo, p);
        }
        return;
    }

    if (u_type == 1) {
        // DipToBlack: fade outgoing to black [0..0.5], fade incoming from black [0.5..1]
        if (p < 0.5) {
            float k = 1.0 - p * 2.0;
            vec4 cFrom = texture(u_from, uv);
            FragColor = vec4(cFrom.rgb * k, cFrom.a);
        } else {
            float k = (p - 0.5) * 2.0;
            vec4 cTo = texture(u_to, uv);
            FragColor = vec4(cTo.rgb * k, cTo.a);
        }
        return;
    }

    int dir = int(floor(u_params.x + 0.5)); // 0=Left->Right, 1=Right->Left, 2=Top->Bottom, 3=Bottom->Top

    if (u_type == 2) {
        // Wipe with anti-aliased smoothstep feather
        float s = uv.x;
        if (dir == 1) s = 1.0 - uv.x;
        else if (dir == 2) s = uv.y;
        else if (dir == 3) s = 1.0 - uv.y;

        float feather = clamp(u_params.y, 0.002, 0.25);
        float m = 1.0 - smoothstep(p - feather, p + feather, s);
        vec4 cFrom = texture(u_from, uv);
        vec4 cTo = texture(u_to, uv);
        FragColor = mix(cFrom, cTo, m);
        return;
    }

    if (u_type == 3) {
        // Slide: incoming slides over stationary outgoing
        vec2 toUv = uv;
        bool inIncoming = false;
        if (dir == 0) {
            inIncoming = (uv.x <= p);
            toUv.x = uv.x + (1.0 - p);
        } else if (dir == 1) {
            inIncoming = (uv.x >= 1.0 - p);
            toUv.x = uv.x - (1.0 - p);
        } else if (dir == 2) {
            inIncoming = (uv.y <= p);
            toUv.y = uv.y + (1.0 - p);
        } else {
            inIncoming = (uv.y >= 1.0 - p);
            toUv.y = uv.y - (1.0 - p);
        }
        FragColor = inIncoming ? texture(u_to, clamp(toUv, 0.0, 1.0)) : texture(u_from, uv);
        return;
    }

    if (u_type == 4) {
        // Push: incoming pushes outgoing off-screen
        vec2 fromUv = uv;
        vec2 toUv = uv;
        bool inIncoming = false;
        if (dir == 0) {
            inIncoming = (uv.x <= p);
            toUv.x = uv.x + (1.0 - p);
            fromUv.x = uv.x - p;
        } else if (dir == 1) {
            inIncoming = (uv.x >= 1.0 - p);
            toUv.x = uv.x - (1.0 - p);
            fromUv.x = uv.x + p;
        } else if (dir == 2) {
            inIncoming = (uv.y <= p);
            toUv.y = uv.y + (1.0 - p);
            fromUv.y = uv.y - p;
        } else {
            inIncoming = (uv.y >= 1.0 - p);
            toUv.y = uv.y - (1.0 - p);
            fromUv.y = uv.y + p;
        }
        FragColor = inIncoming
            ? texture(u_to, clamp(toUv, 0.0, 1.0))
            : texture(u_from, clamp(fromUv, 0.0, 1.0));
        return;
    }

    FragColor = texture(u_from, uv);
}
