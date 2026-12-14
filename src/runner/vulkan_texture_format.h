#pragma once

#include "hdr_output.h"
#include <vulkan/vulkan.h>
#include <stdexcept>
#include <string>

inline VkFormat sampled_texture_format(SDL_Texture* texture, bool srgb)
{
    const auto format = texture_pixel_format(texture);
    switch (format)
    {
    case SDL_PIXELFORMAT_RGB565:
        return VK_FORMAT_R5G6B5_UNORM_PACK16;
    case SDL_PIXELFORMAT_RGBA32:
    case SDL_PIXELFORMAT_RGBX32:
        return srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    case SDL_PIXELFORMAT_BGRA32:
    case SDL_PIXELFORMAT_BGRX32:
        return srgb ? VK_FORMAT_B8G8R8A8_SRGB : VK_FORMAT_B8G8R8A8_UNORM;
    case SDL_PIXELFORMAT_RGBA64_FLOAT:
        return VK_FORMAT_R16G16B16A16_SFLOAT;
    case SDL_PIXELFORMAT_ABGR2101010:
        return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    default:
        throw std::runtime_error("Unsupported Vulkan source texture format: " + std::string(SDL_GetPixelFormatName(format)));
    }
}

inline bool samples_linear_rgb(VkFormat format)
{
    return format == VK_FORMAT_R16G16B16A16_SFLOAT || format == VK_FORMAT_R8G8B8A8_SRGB ||
           format == VK_FORMAT_B8G8R8A8_SRGB;
}
