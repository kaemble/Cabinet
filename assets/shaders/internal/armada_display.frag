#version 450
#extension GL_GOOGLE_include_directive : require
#include "sharp_bilinear.glsl"

layout(binding=0) uniform sampler2D frame;
layout(push_constant) uniform Parameters { vec4 destination; vec4 source; vec4 options; vec4 panel; vec4 encoding; } p;
layout(location=0) in vec2 uv;
layout(location=0) out vec4 color;
void main() {
    float factor = p.options.w;
    vec2 coord = factor > 1
        ? sharp_bilinear_coord(uv * p.panel.zw, p.source * p.panel.zwzw, factor) / p.panel.zw
        : clamp(uv, p.source.xy + .5 / p.panel.zw, p.source.xy + p.source.zw - .5 / p.panel.zw);
    vec3 rgb = texture(frame, coord).rgb;
    if (p.encoding.x > 0.5)
    {
        if (p.encoding.y < 0.5)
            rgb = mix(rgb / 12.92, pow((rgb + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), rgb));
        // Convert linear Rec.709 (80 nits per unit) to Rec.2020 and encode ST 2084.
        rgb = mat3(0.627404, 0.069097, 0.016391,
                   0.329283, 0.919540, 0.088013,
                   0.043313, 0.011362, 0.895595) * rgb;
        vec3 level = pow(clamp(rgb * (0.008 * p.options.y), 0.0, 1.0), vec3(2610.0 / 16384.0));
        rgb = pow((0.8359375 + 18.8515625 * level) / (1.0 + 18.6875 * level), vec3(2523.0 / 32.0));
    }
    else
    {
        if (p.encoding.y > 0.5)
            rgb = mix(12.92 * rgb, 1.055 * pow(max(rgb, vec3(0.0)), vec3(1.0 / 2.4)) - 0.055,
                      step(vec3(0.0031308), rgb));
        rgb *= p.options.y;
    }
    color = vec4(rgb, 1);
}
