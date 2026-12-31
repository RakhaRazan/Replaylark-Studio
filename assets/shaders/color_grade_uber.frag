#version 330 core

in vec2 vTexCoord;
out vec4 FragColor;

uniform sampler2D u_tex;
uniform float u_exposure;     // EV [-2, 2], default 0
uniform float u_brightness;   // [-0.5, 0.5], default 0
uniform float u_contrast;     // [0.5, 2.0], default 1
uniform float u_saturation;   // [0.0, 2.0], default 1
uniform float u_gamma;        // [0.5, 2.0], default 1
uniform float u_temperature;  // [-1.0, 1.0], default 0
uniform float u_tint;         // [-1.0, 1.0], default 0

void main() {
    vec4 src = texture(u_tex, vTexCoord);
    float a = clamp(src.a, 0.0, 1.0);
    if (a < 1.0e-4) {
        FragColor = vec4(0.0);
        return;
    }

    // Unpremultiply for straight-alpha color math, then re-premultiply on output.
    vec3 rgb = src.rgb / a;

    // 1. Exposure (stops)
    rgb *= exp2(u_exposure);

    // 2. White Balance (Temperature warm/cool + Tint green/magenta)
    rgb.r *= (1.0 + u_temperature * 0.18 + u_tint * 0.06);
    rgb.g *= (1.0 - u_tint * 0.14);
    rgb.b *= (1.0 - u_temperature * 0.18 + u_tint * 0.06);

    // 3. Brightness & Contrast around mid-gray 0.5
    rgb = (rgb + vec3(u_brightness) - vec3(0.5)) * u_contrast + vec3(0.5);

    // 4. Saturation (Rec.709 luma)
    float luma = dot(rgb, vec3(0.2126, 0.7152, 0.0722));
    rgb = mix(vec3(luma), rgb, u_saturation);

    // 5. Gamma
    float invGamma = 1.0 / max(u_gamma, 0.05);
    rgb = pow(max(rgb, vec3(0.0)), vec3(invGamma));

    rgb = clamp(rgb, 0.0, 1.0);
    FragColor = vec4(rgb * a, a);
}
