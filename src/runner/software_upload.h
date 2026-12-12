#pragma once

#include <SDL3/SDL_pixels.h>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace software_upload
{
inline SDL_PixelFormat xrgb1555_format(const SDL_PixelFormat* formats)
{
    // Specialize the conversion only when SDL would fall back to this same 32-bit format.
    if (!formats || (*formats != SDL_PIXELFORMAT_ARGB8888 && *formats != SDL_PIXELFORMAT_ABGR8888))
    {
        return SDL_PIXELFORMAT_XRGB1555;
    }
    for (const auto* format = formats + 1; *format != SDL_PIXELFORMAT_UNKNOWN; ++format)
    {
        // Leave SDL's native or equally sized opaque formats alone.
        if (!SDL_ISPIXELFORMAT_FOURCC(*format) && !SDL_ISPIXELFORMAT_INDEXED(*format) &&
            !SDL_ISPIXELFORMAT_ALPHA(*format) && SDL_BYTESPERPIXEL(*format) == 2)
        {
            return SDL_PIXELFORMAT_XRGB1555;
        }
    }
    return *formats;
}

template <bool red_high>
void expand_xrgb1555(unsigned width, unsigned height, const void* pixels, std::size_t pitch,
                     void* target, std::size_t target_pitch)
{
    auto expand = [](unsigned channel) -> std::uint32_t
    {
        // SDL's 5-bit expansion repeats the most significant bits.
        return (channel << 3) | (channel >> 2);
    };
    for (unsigned y = 0; y < height; ++y)
    {
        const auto* src = static_cast<const std::byte*>(pixels) + y * pitch;
        auto* dst = static_cast<std::byte*>(target) + y * target_pitch;
        for (unsigned x = 0; x < width; ++x)
        {
            std::uint16_t pixel;
            std::memcpy(&pixel, src + x * sizeof(pixel), sizeof(pixel));
            const auto r = expand((pixel >> 10) & 31u);
            const auto g = expand((pixel >> 5) & 31u);
            const auto b = expand(pixel & 31u);
            const std::uint32_t color = 0xff000000u | (r << (red_high ? 16 : 0)) |
                                        (g << 8) | (b << (red_high ? 0 : 16));
            std::memcpy(dst + x * sizeof(color), &color, sizeof(color));
        }
    }
}

inline void convert_xrgb1555(SDL_PixelFormat format, unsigned width, unsigned height, const void* pixels,
                            std::size_t pitch, void* target, std::size_t target_pitch)
{
    if (format == SDL_PIXELFORMAT_ARGB8888)
    {
        expand_xrgb1555<true>(width, height, pixels, pitch, target, target_pitch);
    }
    else
    {
        expand_xrgb1555<false>(width, height, pixels, pitch, target, target_pitch);
    }
}
}
