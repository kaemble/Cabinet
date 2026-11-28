// cabinet-shader-begin
// {
//   "id": "perceptual_hdr",
//   "name": "Perceptual HDR",
//   "entry": "perceptual_hdr",
//   "hdr": true,
//   "parameters": [
//     {
//       "symbol": "amplification",
//       "name": "Amplification",
//       "description": "Highlight amplification in perceptual color space",
//       "minimum": 100,
//       "maximum": 600,
//       "step": 25,
//       "initial": 250,
//       "scale": 0.01,
//       "display_scale": 0.01,
//       "decimals": 2,
//       "suffix": ""
//     }
//   ]
// }
// cabinet-shader-end

// Adapted from PerceptualHDR.glsl. The HLG transfer operates on LMS cone responses.
const float hlg_a = 0.17883277;
const float hlg_b = 1.0 - 4.0 * hlg_a;
const float hlg_c = 0.55991073;

float hlg(float x)
{
    if (x < 1.0 / 12.0)
    {
        return sqrt(3.0 * max(x, 0.0));
    }
    return hlg_a * log(12.0 * x - hlg_b) + hlg_c;
}

float inverse_hlg(float x)
{
    if (x < 0.5)
    {
        x = max(x, 0.0);
        return x * x / 3.0;
    }
    return (exp((x - hlg_c) / hlg_a) + hlg_b) / 12.0;
}

vec3 perceptual_hdr(vec3 color, float amplification)
{
    const mat3 rgb_to_lms = mat3(1688.0, 683.0, 99.0,
                                 2146.0, 2951.0, 309.0,
                                 262.0, 462.0, 3688.0) / 4096.0;
    const mat3 lms_to_ictcp = mat3(2048.0, 3625.0, 9500.0,
                                   2048.0, -7465.0, -9212.0,
                                   0.0, 3840.0, -288.0) / 4096.0;
    // Precomputed inverses keep the port compatible with the shared GLSL dialect.
    const mat3 ictcp_to_lms = mat3(1.0, 1.0, 1.0,
                                   0.015718580, -0.015718580, 1.021271080,
                                   0.209581068, -0.209581068, -0.605274491);
    const mat3 lms_to_rgb = mat3(3.436606694, -0.791329556, -0.025949900,
                                 -2.506452119, 1.983600452, -0.098913715,
                                 0.069845424, -0.192270896, 1.124863614);
    vec3 lms = rgb_to_lms * color;
    vec3 ictcp = lms_to_ictcp * vec3(hlg(lms.x), hlg(lms.y), hlg(lms.z));
    ictcp *= pow(hlg(amplification), length(ictcp));
    lms = ictcp_to_lms * ictcp;
    return lms_to_rgb * vec3(inverse_hlg(lms.x), inverse_hlg(lms.y), inverse_hlg(lms.z));
}
