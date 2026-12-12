#version 450
#extension GL_GOOGLE_include_directive : require
#include "sharp_bilinear.glsl"

layout(binding=0) uniform sampler2D frame;
layout(push_constant) uniform Parameters { vec4 source; vec4 destination; vec2 options; } p;
layout(location=0) out vec4 color;

void main()
{
    vec2 position = (gl_FragCoord.xy + p.destination.xy) / p.destination.zw;
    if (p.options.y != 0)
        position.y = 1 - position.y;
    vec2 pixel = p.source.xy + position * p.source.zw;
    vec2 coord = sharp_bilinear_coord(pixel, p.source, p.options.x) / vec2(textureSize(frame, 0));
    color = vec4(texture(frame, coord).rgb, 1);
}
