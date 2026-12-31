#version 330 core

in vec2 vTexCoord;
out vec4 FragColor;

uniform sampler2D u_tex;
uniform vec2 u_texelSize;
uniform vec2 u_direction; // (1, 0) for horizontal pass, (0, 1) for vertical pass
uniform float u_radius;   // [0.0, 25.0] px

void main() {
    float radius = clamp(u_radius, 0.0, 25.0);
    if (radius <= 0.05) {
        FragColor = texture(u_tex, vTexCoord);
        return;
    }

    // Separable Gaussian with bilinear tap-pairing (halves texture fetches).
    float sigma = max(0.5, radius * 0.45);
    float twoSigmaSq = 2.0 * sigma * sigma;
    int halfTaps = int(clamp(ceil(radius), 1.0, 24.0));

    vec4 accum = texture(u_tex, vTexCoord);
    float wSum = 1.0;

    vec2 stepUv = u_direction * u_texelSize;

    // Pair adjacent taps (2k-1, 2k) into a single bilinear sample
    for (int k = 1; k <= 24; k += 2) {
        if (k > halfTaps) {
            break;
        }
        float o1 = float(k);
        float w1 = exp(-(o1 * o1) / twoSigmaSq);
        if (k + 1 <= halfTaps) {
            float o2 = float(k + 1);
            float w2 = exp(-(o2 * o2) / twoSigmaSq);
            float wPair = w1 + w2;
            float offset = (o1 * w1 + o2 * w2) / max(wPair, 1.0e-6);
            vec2 duv = stepUv * offset;
            accum += (texture(u_tex, vTexCoord + duv) + texture(u_tex, vTexCoord - duv)) * wPair;
            wSum += 2.0 * wPair;
        } else {
            vec2 duv = stepUv * o1;
            accum += (texture(u_tex, vTexCoord + duv) + texture(u_tex, vTexCoord - duv)) * w1;
            wSum += 2.0 * w1;
        }
    }

    FragColor = accum / max(wSum, 1.0e-5);
}
