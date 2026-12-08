#include "boxart.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cmath>
#include <fstream>
#include <cctype>
#include <cstdio>
#include <csetjmp>
#include <jpeglib.h>
#include <jxl/decode.h>
#include <jxl/encode.h>
#include <png.h>
#include <stdexcept>

namespace
{
using Image = std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)>;
constexpr int stored_side = 1024;
constexpr std::size_t texture_cache_capacity = 64;
constexpr std::size_t texture_cache_budget = 24 * 1024 * 1024;
constexpr JxlPixelFormat rgba_format{4, JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 4};

void check_size(std::uint32_t width, std::uint32_t height)
{
    constexpr std::uint32_t maximum_side = 8192;
    constexpr std::uint32_t maximum_pixels = 16 * 1024 * 1024;
    if (!width || !height || width > maximum_side || height > maximum_side || width * height > maximum_pixels)
    {
        throw std::runtime_error("Box art must fit within 8192 pixels per side and 16 megapixels");
    }
}

struct PngImage
{
    png_image header{};
    ~PngImage()
    {
        png_image_free(&header);
    }
};

Image load_png(const std::filesystem::path& path, const std::string* data = nullptr)
{
    PngImage png;
    png.header.version = PNG_IMAGE_VERSION;
    if (!(data ? png_image_begin_read_from_memory(&png.header, data->data(), data->size())
               : png_image_begin_read_from_file(&png.header, path.c_str())))
    {
        throw std::runtime_error(std::string("Could not read PNG: ") + png.header.message);
    }
    check_size(png.header.width, png.header.height);
    png.header.format = PNG_FORMAT_RGBA;
    Image image(SDL_CreateSurface(png.header.width, png.header.height, SDL_PIXELFORMAT_RGBA32), SDL_DestroySurface);
    if (!image)
    {
        throw std::runtime_error(SDL_GetError());
    }
    if (!png_image_finish_read(&png.header, nullptr, image->pixels, image->pitch, nullptr))
    {
        throw std::runtime_error(std::string("Could not read PNG: ") + png.header.message);
    }
    return image;
}

void save_jxl(SDL_Surface* source, const std::filesystem::path& path)
{
    Image image(SDL_ConvertSurfaceAndColorspace(source, SDL_PIXELFORMAT_RGBA32, nullptr, SDL_COLORSPACE_SRGB, 0),
                SDL_DestroySurface);
    std::unique_ptr<JxlEncoder, decltype(&JxlEncoderDestroy)> encoder(JxlEncoderCreate(nullptr), JxlEncoderDestroy);
    if (!image || !encoder)
    {
        throw std::runtime_error("Could not initialize JPEG XL encoding");
    }
    JxlBasicInfo info;
    JxlEncoderInitBasicInfo(&info);
    info.xsize = image->w;
    info.ysize = image->h;
    info.bits_per_sample = 8;
    info.num_extra_channels = 1;
    info.alpha_bits = 8;
    JxlColorEncoding color;
    JxlColorEncodingSetToSRGB(&color, JXL_FALSE);
    auto* frame = JxlEncoderFrameSettingsCreate(encoder.get(), nullptr);
    if (!frame || JxlEncoderSetBasicInfo(encoder.get(), &info) != JXL_ENC_SUCCESS ||
        JxlEncoderSetColorEncoding(encoder.get(), &color) != JXL_ENC_SUCCESS ||
        JxlEncoderFrameSettingsSetOption(frame, JXL_ENC_FRAME_SETTING_EFFORT, 4) != JXL_ENC_SUCCESS ||
        JxlEncoderSetFrameDistance(frame, 1.0f) != JXL_ENC_SUCCESS ||
        JxlEncoderSetExtraChannelDistance(frame, 0, 0.0f) != JXL_ENC_SUCCESS ||
        JxlEncoderAddImageFrame(frame, &rgba_format, image->pixels, static_cast<std::size_t>(image->pitch) * image->h) !=
            JXL_ENC_SUCCESS)
    {
        throw std::runtime_error("Could not encode JPEG XL box art");
    }
    JxlEncoderCloseInput(encoder.get());
    std::ofstream output(path, std::ios::binary);
    output.exceptions(std::ios::failbit | std::ios::badbit);
    std::array<std::uint8_t, 16384> buffer;
    JxlEncoderStatus status;
    do
    {
        auto* next = buffer.data();
        auto remaining = buffer.size();
        status = JxlEncoderProcessOutput(encoder.get(), &next, &remaining);
        if (status != JXL_ENC_SUCCESS && status != JXL_ENC_NEED_MORE_OUTPUT)
        {
            throw std::runtime_error("Could not write JPEG XL box art");
        }
        output.write(reinterpret_cast<const char*>(buffer.data()), buffer.size() - remaining);
    }
    while (status == JXL_ENC_NEED_MORE_OUTPUT);
    output.close();
}

Image load_jxl(const std::filesystem::path& path)
{
    Image image(nullptr, SDL_DestroySurface);
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (size <= 0 || size > 8 * 1024 * 1024)
    {
        return image;
    }
    std::string bytes(static_cast<std::size_t>(size), '\0');
    input.seekg(0);
    if (!input.read(bytes.data(), bytes.size()))
    {
        return image;
    }
    std::unique_ptr<JxlDecoder, decltype(&JxlDecoderDestroy)> decoder(JxlDecoderCreate(nullptr), JxlDecoderDestroy);
    JxlBasicInfo info{};
    if (!decoder || JxlDecoderSubscribeEvents(decoder.get(), JXL_DEC_BASIC_INFO | JXL_DEC_FULL_IMAGE) != JXL_DEC_SUCCESS ||
        JxlDecoderSetInput(decoder.get(), reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()) != JXL_DEC_SUCCESS)
    {
        return image;
    }
    JxlDecoderCloseInput(decoder.get());
    if (JxlDecoderProcessInput(decoder.get()) != JXL_DEC_BASIC_INFO ||
        JxlDecoderGetBasicInfo(decoder.get(), &info) != JXL_DEC_SUCCESS ||
        !info.xsize || !info.ysize || info.xsize > stored_side || info.ysize > stored_side ||
        info.have_animation || info.preview.xsize || info.preview.ysize ||
        JxlDecoderProcessInput(decoder.get()) != JXL_DEC_NEED_IMAGE_OUT_BUFFER)
    {
        return image;
    }
    image.reset(SDL_CreateSurface(info.xsize, info.ysize, SDL_PIXELFORMAT_RGBA32));
    if (!image || JxlDecoderSetImageOutBuffer(decoder.get(), &rgba_format, image->pixels,
                                              static_cast<std::size_t>(image->pitch) * image->h) != JXL_DEC_SUCCESS ||
        JxlDecoderProcessInput(decoder.get()) != JXL_DEC_FULL_IMAGE ||
        JxlDecoderProcessInput(decoder.get()) != JXL_DEC_SUCCESS)
    {
        image.reset();
    }
    return image;
}


Image fit_image(Image image, int width, int height)
{
    const float scale = std::min({1.0f, static_cast<float>(width) / image->w,
                                 static_cast<float>(height) / image->h});
    if (scale >= 1)
    {
        return image;
    }
    Image resized(SDL_CreateSurface(std::max(1, static_cast<int>(image->w * scale)),
                                    std::max(1, static_cast<int>(image->h * scale)), SDL_PIXELFORMAT_RGBA32),
                  SDL_DestroySurface);
    SDL_SetSurfaceBlendMode(image.get(), SDL_BLENDMODE_NONE);
    if (!resized || !SDL_BlitSurfaceScaled(image.get(), nullptr, resized.get(), nullptr, SDL_SCALEMODE_LINEAR))
    {
        throw std::runtime_error(SDL_GetError());
    }
    return resized;
}

struct JpegFailure
{
    jpeg_error_mgr manager{};
    std::jmp_buf failure;
    char message[JMSG_LENGTH_MAX]{};
};

struct JpegImage
{
    jpeg_decompress_struct decoder{};
    JpegFailure errors;
    FILE* input = nullptr;
    SDL_Surface* surface = nullptr;
    ~JpegImage()
    {
        jpeg_destroy_decompress(&decoder);
        if (input)
        {
            std::fclose(input);
        }
        SDL_DestroySurface(surface);
    }
};

SDL_Surface* load_jpeg(const std::filesystem::path& path, const std::string* data = nullptr)
{
    // Decoder state lives on the heap so libjpeg's longjmp cannot invalidate it.
    auto image = std::make_unique<JpegImage>();
    image->decoder.err = jpeg_std_error(&image->errors.manager);
    image->errors.manager.error_exit = [](j_common_ptr decoder)
    {
        auto* error = reinterpret_cast<JpegFailure*>(decoder->err);
        decoder->err->format_message(decoder, error->message);
        std::longjmp(error->failure, 1);
    };
    if (setjmp(image->errors.failure))
    {
        throw std::runtime_error(std::string("Could not read JPEG: ") + image->errors.message);
    }
    jpeg_create_decompress(&image->decoder);
    if (data)
    {
        jpeg_mem_src(&image->decoder, reinterpret_cast<const unsigned char*>(data->data()), data->size());
    }
    else
    {
        image->input = std::fopen(path.c_str(), "rb");
        if (!image->input)
        {
            throw std::runtime_error("Could not open box-art image");
        }
        jpeg_stdio_src(&image->decoder, image->input);
    }
    jpeg_read_header(&image->decoder, TRUE);
    check_size(image->decoder.image_width, image->decoder.image_height);
    image->decoder.out_color_space = JCS_RGB;
    jpeg_start_decompress(&image->decoder);
    image->surface = SDL_CreateSurface(image->decoder.output_width, image->decoder.output_height, SDL_PIXELFORMAT_RGB24);
    if (!image->surface)
    {
        throw std::runtime_error(SDL_GetError());
    }
    while (image->decoder.output_scanline < image->decoder.output_height)
    {
        auto* row = static_cast<JSAMPLE*>(image->surface->pixels) +
                    image->decoder.output_scanline * image->surface->pitch;
        jpeg_read_scanlines(&image->decoder, &row, 1);
    }
    jpeg_finish_decompress(&image->decoder);
    auto* surface = image->surface;
    image->surface = nullptr;
    return surface;
}

std::string extension(const std::filesystem::path& path)
{
    auto result = path.extension().string();
    std::transform(result.begin(), result.end(), result.begin(), [](unsigned char c)
                   {
                       return static_cast<char>(std::tolower(c));
                   });
    return result;
}
}

bool boxart_image(const std::filesystem::path& path)
{
    const auto suffix = extension(path);
    return suffix == ".png" || suffix == ".jpg" || suffix == ".jpeg" || suffix == ".bmp";
}

BoxArt::BoxArt(SDL_Renderer* renderer, const std::filesystem::path& data)
    : renderer(renderer), directory(data / "boxart")
{
}

void BoxArt::set_renderer(SDL_Renderer* value)
{
    preview_texture.reset();
    textures.clear();
    cached_bytes = 0;
    renderer = value;
}

std::filesystem::path BoxArt::file(const std::string& game_id) const
{
    if (game_id.empty() || !std::all_of(game_id.begin(), game_id.end(), [](unsigned char c)
                                    {
                                        return std::isalnum(c) || c == '-' || c == '_';
                                    }))
    {
        throw std::runtime_error("Invalid game identity for box art");
    }
    return directory / (game_id + ".jxl");
}

void BoxArt::select(const std::filesystem::path& source)
{
    if (!boxart_image(source))
    {
        throw std::runtime_error("Choose a PNG, JPEG, or BMP image");
    }
    const auto suffix = extension(source);
    Surface image = suffix == ".png" ? load_png(source) :
        Surface(suffix == ".bmp" ? SDL_LoadBMP(source.c_str()) : load_jpeg(source), SDL_DestroySurface);
    stage(image.release());
}

void BoxArt::select_data(const std::string& data)
{
    const bool jpeg = data.size() >= 2 && static_cast<unsigned char>(data[0]) == 0xff &&
                      static_cast<unsigned char>(data[1]) == 0xd8;
    stage(jpeg ? load_jpeg({}, &data) : load_png({}, &data).release());
}

void BoxArt::stage(SDL_Surface* surface)
{
    Surface image(surface, SDL_DestroySurface);
    if (!image)
    {
        throw std::runtime_error(std::string("Could not read box-art image: ") + SDL_GetError());
    }
    check_size(image->w, image->h);
    image = fit_image(std::move(image), stored_side, stored_side);
    auto texture = make_texture(image.get());
    if (renderer && !texture)
    {
        throw std::runtime_error(SDL_GetError());
    }
    selected = std::move(image);
    preview_texture = std::move(texture);
}

BoxArt::Texture BoxArt::make_texture(SDL_Surface* image) const
{
    Texture texture((renderer && image) ? SDL_CreateTextureFromSurface(renderer, image) : nullptr, SDL_DestroyTexture);
    if (texture)
    {
        SDL_SetTextureScaleMode(texture.get(), SDL_SCALEMODE_LINEAR);
    }
    return texture;
}

void BoxArt::save(const std::string& game_id)
{
    if (!selected)
    {
        return;
    }
    const auto destination = file(game_id);
    const auto temporary = std::filesystem::path(destination.string() + ".tmp");
    std::filesystem::create_directories(directory);
    try
    {
        save_jxl(selected.get(), temporary);
        std::filesystem::rename(temporary, destination);
    }
    catch (...)
    {
        std::error_code error;
        std::filesystem::remove(temporary, error);
        throw;
    }
    std::erase_if(textures, [&](const auto& entry)
                  {
                      if (std::get<0>(entry.first) != game_id)
                      {
                          return false;
                      }
                      cached_bytes -= entry.second.bytes;
                      return true;
                  });
    reset();
}

void BoxArt::reset()
{
    selected.reset();
    preview_texture.reset();
}

bool BoxArt::pending() const
{
    return selected != nullptr;
}

SDL_Texture* BoxArt::texture_for(const std::string& game_id, int width, int height, bool preview)
{
    if (preview && selected && !preview_texture)
    {
        preview_texture = make_texture(selected.get());
    }
    SDL_Texture* texture = preview ? preview_texture.get() : nullptr;
    if (!texture && !game_id.empty())
    {
        const auto key = std::make_tuple(game_id, width, height);
        auto found = textures.find(key);
        if (found == textures.end())
        {
            auto path = file(game_id);
            auto image = load_jxl(path);
            if (!image)
            {
                try
                {
                    image = load_png(path.replace_extension(".png"));
                }
                catch (const std::runtime_error&)
                {
                    // Missing or invalid cached artwork uses the placeholder.
                }
            }
            if (image)
            {
                image = fit_image(std::move(image), width, height);
            }
            const std::size_t bytes = image ? static_cast<std::size_t>(image->w) * image->h * 4 : 0;
            while (!textures.empty() &&
                   (cached_bytes + bytes > texture_cache_budget || textures.size() >= texture_cache_capacity))
            {
                const auto oldest = std::ranges::min_element(textures, {}, [](const auto& entry)
                                                             {
                                                                 return entry.second.last_used;
                                                             });
                cached_bytes -= oldest->second.bytes;
                textures.erase(oldest);
            }
            auto loaded = make_texture(image.get());
            const auto loaded_bytes = loaded ? bytes : 0;
            found = textures.emplace(key, CacheEntry{std::move(loaded), loaded_bytes, 0}).first;
            cached_bytes += loaded_bytes;
        }
        found->second.last_used = ++access_count;
        texture = found->second.texture.get();
    }
    return texture;
}

bool BoxArt::draw(const std::string& game_id, const SDL_FRect& area, bool preview)
{
    if (!renderer || area.w <= 0 || area.h <= 0)
    {
        return false;
    }
    float scale_x = 1, scale_y = 1;
    SDL_GetRenderScale(renderer, &scale_x, &scale_y);
    int logical_width = 0, logical_height = 0;
    SDL_RendererLogicalPresentation mode;
    SDL_GetRenderLogicalPresentation(renderer, &logical_width, &logical_height, &mode);
    if (mode != SDL_LOGICAL_PRESENTATION_DISABLED && logical_width > 0 && logical_height > 0)
    {
        SDL_FRect output;
        if (SDL_GetRenderLogicalPresentationRect(renderer, &output))
        {
            scale_x *= output.w / logical_width;
            scale_y *= output.h / logical_height;
        }
    }
    const int width = static_cast<int>(std::clamp(std::ceil(area.w * scale_x), 1.0f,
                                                 static_cast<float>(stored_side)));
    const int height = static_cast<int>(std::clamp(std::ceil(area.h * scale_y), 1.0f,
                                                  static_cast<float>(stored_side)));
    auto* texture = texture_for(game_id, width, height, preview);
    if (!texture)
    {
        return false;
    }
    const float scale = std::min(area.w / texture->w, area.h / texture->h);
    const SDL_FRect destination{area.x + (area.w - texture->w * scale) / 2,
                               area.y + (area.h - texture->h * scale) / 2,
                               texture->w * scale, texture->h * scale};
    SDL_RenderTexture(renderer, texture, nullptr, &destination);
    return true;
}
