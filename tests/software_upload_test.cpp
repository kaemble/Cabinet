#include "software_upload.h"

#include <SDL3/SDL_surface.h>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace
{
constexpr SDL_PixelFormat upload_formats[] = {SDL_PIXELFORMAT_ARGB8888, SDL_PIXELFORMAT_ABGR8888,
                                              SDL_PIXELFORMAT_XRGB8888, SDL_PIXELFORMAT_XBGR8888};

void require(bool ok, const char* message)
{
    if (!ok)
    {
        throw std::runtime_error(message);
    }
}

void test_formats()
{
    using software_upload::xrgb1555_format;
    for (const auto format : upload_formats)
    {
        const SDL_PixelFormat fallback[] = {format, SDL_PIXELFORMAT_UNKNOWN};
        const SDL_PixelFormat packed[] = {format, SDL_PIXELFORMAT_XRGB1555, SDL_PIXELFORMAT_UNKNOWN};
        const SDL_PixelFormat rgb565[] = {format, SDL_PIXELFORMAT_RGB565, SDL_PIXELFORMAT_UNKNOWN};
        require(xrgb1555_format(fallback) == format, "Missed native 32-bit fallback");
        require(xrgb1555_format(packed) == SDL_PIXELFORMAT_XRGB1555, "Replaced a native XRGB1555 format");
        require(xrgb1555_format(rgb565) == SDL_PIXELFORMAT_XRGB1555, "Replaced SDL's opaque 16-bit fallback");
    }
    constexpr SDL_PixelFormat other[] = {SDL_PIXELFORMAT_RGBA8888, SDL_PIXELFORMAT_UNKNOWN};
    require(xrgb1555_format(other) == SDL_PIXELFORMAT_XRGB1555 && xrgb1555_format(nullptr) == SDL_PIXELFORMAT_XRGB1555,
            "Replaced an unsupported fallback");
}

void test_bgra_upload()
{
    const std::uint16_t rgb565[][3] = {{0xf800, 0x07e0, 0}, {0x001f, 0xffff, 0}};
    const std::uint32_t xrgb8888[][3] = {{0x00ff0000, 0x4000ff00, 0}, {0x800000ff, 0xffffffff, 0}};
    const unsigned char expected[] = {0, 0, 255, 255, 0, 255, 0, 255, 255, 0, 0, 255, 255, 255, 255, 255};
    std::vector<std::byte> buffer;
    using software_upload::convert_to_bgra;
    require(convert_to_bgra(SDL_PIXELFORMAT_RGB565, 2, 2, rgb565, sizeof(rgb565[0]), buffer) == 8,
            "RGB565 upload did not produce a tightly packed image");
    require(std::memcmp(buffer.data(), expected, sizeof(expected)) == 0, "RGB565 upload changed colors");
    const auto* storage = buffer.data();
    const std::uint16_t xrgb1555[][3] = {{0xfc00, 0x03e0, 0}, {0x001f, 0x7fff, 0}};
    require(convert_to_bgra(SDL_PIXELFORMAT_XRGB1555, 2, 2, xrgb1555, sizeof(xrgb1555[0]), buffer) == 8,
            "XRGB1555 upload did not produce a tightly packed image");
    require(std::memcmp(buffer.data(), expected, sizeof(expected)) == 0, "XRGB1555 upload changed colors or opacity");
    require(convert_to_bgra(SDL_PIXELFORMAT_XRGB8888, 2, 2, xrgb8888, sizeof(xrgb8888[0]), buffer) == 8,
            "XRGB8888 upload did not produce a tightly packed image");
    require(buffer.data() == storage, "Upload did not reuse the conversion buffer");
    require(std::memcmp(buffer.data(), expected, sizeof(expected)) == 0, "XRGB8888 upload changed colors or opacity");
    require(!convert_to_bgra(SDL_PIXELFORMAT_RGB565, 2, 2, rgb565, 2, buffer), "Accepted a truncated source row");
}

template <typename Pixel>
void test_bgra_rows(SDL_PixelFormat format, int width, int height)
{
    const int row_bytes = width * sizeof(Pixel);
#if defined(__aarch64__) && defined(__ARM_NEON) && SDL_BYTEORDER == SDL_LIL_ENDIAN
    const int offset = 1, pitch = row_bytes + 3;
#else
    // SDL's fallback blitters can advance rows in whole pixels.
    const int offset = 0, pitch = row_bytes + sizeof(Pixel);
#endif
    const int target_pitch = width * 4;
    const std::byte padding{0x4b};
    std::vector<Pixel> input(width * height);
    std::vector<std::byte> src(offset + pitch * height, padding);
    std::vector<std::byte> expected(target_pitch * height + 16, padding);
    auto output = expected;
    for (std::size_t i = 0; i < input.size(); ++i)
    {
        input[i] = static_cast<Pixel>(i * 0x9e3779b1u);
    }
    for (int y = 0; y < height; ++y)
    {
        std::memcpy(src.data() + offset + y * pitch, input.data() + y * width, row_bytes);
    }
    require(SDL_ConvertPixels(width, height, format, input.data(), row_bytes, SDL_PIXELFORMAT_BGRA32,
                              expected.data(), target_pitch), SDL_GetError());
    require(software_upload::convert_to_bgra(format, width, height, src.data() + offset, pitch, output) == target_pitch,
            "Unexpected BGRA upload pitch");
    require(output == expected, "BGRA upload changed pixels or overwrote trailing padding");
}

void test_conversion(SDL_PixelFormat format, unsigned width, unsigned height)
{
    const auto src_bytes = width * sizeof(std::uint16_t), dst_bytes = width * sizeof(std::uint32_t);
    const auto src_pitch = src_bytes + 3, dst_pitch = dst_bytes + 5;
    const std::byte padding{0x4b};
    std::vector<std::uint16_t> input(width * height);
    std::vector<std::uint32_t> expected(width * height);
    std::vector<std::byte> src(src_pitch * height + 1, padding), dst(dst_pitch * height + 1, padding);
    for (unsigned y = 0; y < height; ++y)
    {
        for (unsigned x = 0; x < width; ++x)
        {
            input[y * width + x] = static_cast<std::uint16_t>(y * width + x);
        }
        std::memcpy(src.data() + 1 + y * src_pitch, input.data() + y * width, src_bytes);
    }
    require(SDL_ConvertPixels(width, height, SDL_PIXELFORMAT_XRGB1555, input.data(), static_cast<int>(src_bytes),
                              format, expected.data(), static_cast<int>(dst_bytes)), SDL_GetError());
    software_upload::convert_xrgb1555(format, width, height, src.data() + 1, src_pitch, dst.data() + 1, dst_pitch);
    require(dst.front() == padding, "Conversion wrote before the destination");
    for (unsigned y = 0; y < height; ++y)
    {
        const auto* row = dst.data() + 1 + y * dst_pitch;
        require(std::memcmp(row, expected.data() + y * width, dst_bytes) == 0, "Conversion disagrees with SDL");
        for (auto i = dst_bytes; i < dst_pitch; ++i)
        {
            require(row[i] == padding, "Conversion overwrote row padding");
        }
    }
}
}

int main()
{
    try
    {
        test_formats();
        test_bgra_upload();
        for (const int width : {3, 4, 15, 16, 17, 31, 257})
        {
            test_bgra_rows<std::uint16_t>(SDL_PIXELFORMAT_RGB565, width, 256);
            test_bgra_rows<std::uint32_t>(SDL_PIXELFORMAT_XRGB8888, width, 256);
        }
        for (const auto format : upload_formats)
        {
            test_conversion(format, 257, 256); // Cover every input word, including the unused high bit.
            test_conversion(format, 3, 7);
        }
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
