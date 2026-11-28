// cabinet-shader-begin
// {
//   "id": "auto_hdr",
//   "name": "Auto HDR",
//   "entry": "auto_hdr",
//   "hdr": true,
//   "parameters": [
//     {
//       "symbol": "max_nits",
//       "name": "Display peak",
//       "description": "Peak luminance of the display",
//       "minimum": 80,
//       "maximum": 2000,
//       "step": 1,
//       "initial": 400,
//       "scale": 1,
//       "display_scale": 1,
//       "decimals": 0,
//       "suffix": " nits"
//     },
//     {
//       "symbol": "shoulder",
//       "name": "Shoulder start",
//       "description": "Luminance at which highlight expansion begins",
//       "minimum": 0,
//       "maximum": 100,
//       "step": 1,
//       "initial": 0,
//       "scale": 0.01,
//       "display_scale": 0.01,
//       "decimals": 2,
//       "suffix": ""
//     },
//     {
//       "symbol": "power",
//       "name": "Shoulder power",
//       "description": "Controls the highlight expansion curve",
//       "minimum": 100,
//       "maximum": 1000,
//       "step": 5,
//       "initial": 250,
//       "scale": 0.01,
//       "display_scale": 0.01,
//       "decimals": 2,
//       "suffix": ""
//     }
//   ]
// }
// cabinet-shader-end

// Adapted from AutoHDR.glsl, based on Filoppi/PumboAutoHDR.
// The host converts the display peak in nits to a multiple of paper white.
vec3 auto_hdr(vec3 color, float peak_ratio, float shoulder, float power)
{
    float luminance = dot(color, vec3(0.2126, 0.7152, 0.0722));
    if (luminance > shoulder && shoulder < 1.0)
    {
        float ratio = 1.0 - max(1.0 - luminance, 0.0) / (1.0 - shoulder);
        color *= 1.0 + pow(ratio, power) * (peak_ratio - 1.0) / luminance;
    }
    return color;
}
