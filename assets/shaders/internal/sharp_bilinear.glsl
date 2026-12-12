vec2 sharp_bilinear_coord(vec2 pixel, vec4 source, float factor)
{
    // Match nearest integer enlargement followed by bilinear filtering.
    vec2 texel = pixel - .5;
    vec2 fraction = clamp(fract(texel) * factor - .5 * (factor - 1), 0, 1);
    return clamp(floor(texel) + fraction + .5, source.xy + .5, source.xy + source.zw - .5);
}
