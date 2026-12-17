#pragma once

#include <SDL3/SDL_endian.h>
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_surface.h>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <vector>

#if defined(__SSE2__)
#include <emmintrin.h>
#elif defined(__aarch64__) && defined(__ARM_NEON) && SDL_BYTEORDER == SDL_LIL_ENDIAN
#include <arm_neon.h>
#endif

namespace software_upload
{
inline SDL_PixelFormat xrgb1555_format(const SDL_PixelFormat* formats)
{
    // Specialize the conversion only when SDL would fall back to this same 32-bit format.
    if (!formats || (*formats != SDL_PIXELFORMAT_ARGB8888 && *formats != SDL_PIXELFORMAT_ABGR8888 &&
                     *formats != SDL_PIXELFORMAT_XRGB8888 && *formats != SDL_PIXELFORMAT_XBGR8888))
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
                     void* target, std::size_t target_pitch, bool has_alpha)
{
    // Match SDL's opaque alpha and zero-filled unused byte.
    const std::uint8_t alpha = has_alpha ? 255 : 0;
    auto expand = [](unsigned channel) -> std::uint32_t
    {
        // SDL's 5-bit expansion repeats the most significant bits.
        return (channel << 3) | (channel >> 2);
    };
    for (unsigned y = 0; y < height; ++y)
    {
        const auto* src = static_cast<const std::byte*>(pixels) + y * pitch;
        auto* dst = static_cast<std::byte*>(target) + y * target_pitch;
        unsigned x = 0;
#if defined(__SSE2__)
        constexpr unsigned lanes = 8;
        for (; width - x >= lanes; x += lanes)
        {
            __m128i pixel;
            std::memcpy(&pixel, src + x * sizeof(std::uint16_t), sizeof(pixel));
            // Expansion is (channel * 33) >> 2. Scale the multiplier so the high
            // half of the product also accounts for the channel's bit position.
            auto expand_lanes = [](__m128i channel, unsigned shift)
            {
                return _mm_mulhi_epu16(channel, _mm_set1_epi16(33 << (14 - shift)));
            };
            const auto r = expand_lanes(_mm_and_si128(pixel, _mm_set1_epi16(0x7c00)), 10);
            const auto g = expand_lanes(_mm_and_si128(pixel, _mm_set1_epi16(0x03e0)), 5);
            const auto b = expand_lanes(_mm_slli_epi16(pixel, 11), 11);
            // Pair the color bytes before interleaving them into 32-bit pixels.
            const auto low = _mm_or_si128(red_high ? b : r, _mm_slli_epi16(g, 8));
            const auto high = _mm_or_si128(red_high ? r : b, _mm_set1_epi16(has_alpha ? -256 : 0));
            const auto first = _mm_unpacklo_epi16(low, high);
            const auto last = _mm_unpackhi_epi16(low, high);
            std::memcpy(dst + x * sizeof(std::uint32_t), &first, sizeof(first));
            std::memcpy(dst + x * sizeof(std::uint32_t) + sizeof(first), &last, sizeof(last));
        }
#elif defined(__aarch64__) && defined(__ARM_NEON) && SDL_BYTEORDER == SDL_LIL_ENDIAN
        constexpr unsigned lanes = 16;
        for (; width - x >= lanes; x += lanes)
        {
            // Split the low and high bytes. Green spans both bytes.
            const auto pixel = vld2q_u8(reinterpret_cast<const std::uint8_t*>(src + x * sizeof(std::uint16_t)));
            const auto low = pixel.val[0];
            const auto high = pixel.val[1];
            auto expand_lanes = [](uint8x16_t channel)
            {
                return vsriq_n_u8(channel, channel, 5);
            };
            const auto r = expand_lanes(vshlq_n_u8(high, 1));
            const auto g = expand_lanes(vsriq_n_u8(vshlq_n_u8(high, 6), low, 2));
            const auto b = expand_lanes(vshlq_n_u8(low, 3));
            const uint8x16x4_t color{{red_high ? b : r, g, red_high ? r : b, vdupq_n_u8(alpha)}};
            vst4q_u8(reinterpret_cast<std::uint8_t*>(dst + x * sizeof(std::uint32_t)), color);
        }
#endif
        for (; x < width; ++x)
        {
            std::uint16_t pixel;
            std::memcpy(&pixel, src + x * sizeof(pixel), sizeof(pixel));
            const auto r = expand((pixel >> 10) & 31u);
            const auto g = expand((pixel >> 5) & 31u);
            const auto b = expand(pixel & 31u);
            const std::uint32_t color = (std::uint32_t{alpha} << 24) | (r << (red_high ? 16 : 0)) |
                                        (g << 8) | (b << (red_high ? 0 : 16));
            std::memcpy(dst + x * sizeof(color), &color, sizeof(color));
        }
    }
}

inline void convert_xrgb1555(SDL_PixelFormat format, unsigned width, unsigned height, const void* pixels,
                            std::size_t pitch, void* target, std::size_t target_pitch)
{
    if (format == SDL_PIXELFORMAT_ARGB8888 || format == SDL_PIXELFORMAT_XRGB8888)
    {
        expand_xrgb1555<true>(width, height, pixels, pitch, target, target_pitch, format == SDL_PIXELFORMAT_ARGB8888);
    }
    else
    {
        expand_xrgb1555<false>(width, height, pixels, pitch, target, target_pitch, format == SDL_PIXELFORMAT_ABGR8888);
    }
}

inline int convert_to_bgra(SDL_PixelFormat format, int width, int height, const void* pixels, int pitch,
                           std::vector<std::byte>& buffer)
{
    constexpr int bgra_bytes = SDL_BYTESPERPIXEL(SDL_PIXELFORMAT_BGRA32);
    const int source_bytes = SDL_BYTESPERPIXEL(format);
    if (width <= 0 || height <= 0 || width > std::numeric_limits<int>::max() / bgra_bytes ||
        !source_bytes || pitch / source_bytes < width)
    {
        SDL_SetError("Invalid video frame dimensions or pitch");
        return 0;
    }
    const int target_pitch = width * bgra_bytes;
    if (static_cast<std::size_t>(height) > buffer.max_size() / target_pitch)
    {
        SDL_SetError("Video frame is too large to convert");
        return 0;
    }
    const auto size = static_cast<std::size_t>(target_pitch) * height;
    if (buffer.size() < size)
    {
        try
        {
            buffer.resize(size);
        }
        catch (const std::bad_alloc&)
        {
            SDL_OutOfMemory();
            return 0;
        }
    }
    if (format == SDL_PIXELFORMAT_XRGB1555 && SDL_PIXELFORMAT_BGRA32 == SDL_PIXELFORMAT_ARGB8888)
    {
        expand_xrgb1555<true>(width, height, pixels, pitch, buffer.data(), target_pitch, true);
        return target_pitch;
    }
    return SDL_ConvertPixels(width, height, format, pixels, pitch, SDL_PIXELFORMAT_BGRA32, buffer.data(), target_pitch)
               ? target_pitch : 0;
}
}
