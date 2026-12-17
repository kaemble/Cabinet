#include "game_presentation.h"
#include "hdr_output.h"
#include "shader_pass.h"
#ifdef CABINET_ARMADA_DRM
#include "armada_drm.h"
#endif
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace
{
void check(bool success)
{
    if (!success)
    {
        throw std::runtime_error(SDL_GetError());
    }
}

bool matches_integer_extent(float origin, float extent, float expected)
{
    // Aspect fitting can round 5 * 160 to 800.00006 and shift the centered origin by half that error.
    const float extra = extent - expected;
    const float aligned = origin + extra * .5f;
    return extra >= 0 && extra <= expected * std::numeric_limits<float>::epsilon() && aligned == std::floor(aligned);
}

bool can_scale_in_pixels(SDL_Renderer* renderer, SDL_Texture* texture, const SDL_FRect& source)
{
    float sx, sy, width, height;
    SDL_RendererLogicalPresentation mode;
    return SDL_GetRenderScale(renderer, &sx, &sy) && sx == 1 && sy == 1 &&
           SDL_GetRenderLogicalPresentation(renderer, nullptr, nullptr, &mode) &&
           mode == SDL_LOGICAL_PRESENTATION_DISABLED && SDL_GetTextureSize(texture, &width, &height) &&
           source.x >= 0 && source.y >= 0 && source.w >= 1 && source.h >= 1 &&
           source.x + source.w <= width && source.y + source.h <= height &&
           source.x == std::floor(source.x) && source.y == std::floor(source.y) &&
           source.w == std::floor(source.w) && source.h == std::floor(source.h);
}

bool can_scale_with_vulkan(SDL_Renderer* renderer, SDL_Texture* texture, const SDL_FRect& source)
{
    const auto* name = SDL_GetRendererName(renderer);
    if (!name || std::string_view(name) != "vulkan" || hdr_renderer(renderer) || SDL_GetRenderTarget(renderer) ||
        !SDL_GetNumberProperty(SDL_GetTextureProperties(texture), SDL_PROP_TEXTURE_VULKAN_TEXTURE_NUMBER, 0))
    {
        return false;
    }
    const auto format = texture_pixel_format(texture);
    if (format != SDL_PIXELFORMAT_RGB565 && format != SDL_PIXELFORMAT_RGBA32 && format != SDL_PIXELFORMAT_BGRA32 &&
        format != SDL_PIXELFORMAT_RGBX32 && format != SDL_PIXELFORMAT_BGRX32)
    {
        return false;
    }
    return can_scale_in_pixels(renderer, texture, source);
}
}

GamePresentation::GamePresentation() = default;

GamePresentation::~GamePresentation()
{
    reset();
}

void GamePresentation::reset()
{
    sharp_scaler.reset();
    reset_shaders();
    reset_intermediate();
}

void GamePresentation::reset_shaders()
{
    shader_chain.reset();
}

void GamePresentation::reset_intermediate()
{
    if (intermediate)
    {
        SDL_DestroyTexture(intermediate);
    }
    intermediate = nullptr;
    intermediate_dimensions = {};
}

SDL_FRect GamePresentation::viewport(float width, float height, float aspect, int aspect_mode, unsigned frame_width,
                                     unsigned frame_height, int scaling)
{
    if (scaling == 3 && frame_width && frame_height)
    {
        const float fit = std::min(width / frame_width, height / frame_height);
        const float factor = (fit >= 1) ? std::floor(fit) : fit;
        const float draw_width = frame_width * factor, draw_height = frame_height * factor;
        return {std::floor((width - draw_width) / 2), std::floor((height - draw_height) / 2), draw_width, draw_height};
    }
    float draw_width = width, draw_height = height;
    aspect = aspect_ratio::value(aspect_mode, aspect);
    if (aspect_mode != aspect_ratio::Stretch)
    {
        draw_height = draw_width / aspect;
        if (draw_height > height)
        {
            draw_height = height;
            draw_width = draw_height * aspect;
        }
    }
    return {(width - draw_width) / 2, (height - draw_height) / 2, draw_width, draw_height};
}

SDL_FRect GamePresentation::screen_viewport(const Image& frame, const dual_screen::View& view)
{
    const auto source = dual_screen::pixels(view.source, frame.width, frame.height);
    auto destination = viewport(view.cell.w, view.cell.h, view.aspect, frame.aspect_mode,
                                static_cast<unsigned>(source.w), static_cast<unsigned>(source.h), frame.scaling);
    destination.x += view.cell.x;
    destination.y += view.cell.y;
    return destination;
}

void GamePresentation::draw(SDL_Renderer* renderer, const Image& frame, const SDL_FRect& destination,
                            const SDL_FRect* crop, Background background
#ifdef CABINET_ARMADA_DRM
                            ,
                            ArmadaDrm* scanout
#endif
)
{
    auto* texture = frame.texture;
    SDL_FRect source =
        crop ? *crop : SDL_FRect{0, 0, static_cast<float>(frame.width), static_cast<float>(frame.height)};
    SDL_FlipMode flip = frame.flipped ? SDL_FLIP_VERTICAL : SDL_FLIP_NONE;
    source = dual_screen::texture_source(source, frame.height, frame.flipped);
    float paper_white_nits = hdr_renderer(renderer)
        ? 80.f * SDL_GetFloatProperty(SDL_GetRendererProperties(renderer), SDL_PROP_RENDERER_SDR_WHITE_POINT_FLOAT, 1.f)
        : 0.f;
#ifdef CABINET_ARMADA_DRM
    if (scanout)
    {
        paper_white_nits = scanout->hdr_output() ? 80.f : 0.f;
    }
#endif
    if (frame.shaders && frame.shaders->active(paper_white_nits > 0))
    {
        const SDL_Point output_size{static_cast<int>(std::lround(destination.w)),
                                    static_cast<int>(std::lround(destination.h))};
        texture = shader_chain.draw(renderer, texture, frame.width, frame.height, *frame.shaders, &source,
                                    frame.flipped, output_size, paper_white_nits);
        source.x = source.y = 0;
        check(SDL_GetTextureSize(texture, &source.w, &source.h));
        flip = SDL_FLIP_NONE;
    }
    else
    {
        reset_shaders();
    }
    auto filter = (frame.scaling == 1 || frame.scaling == 2) ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST;
    int factor = 1;
    if (frame.scaling == 2)
    {
        const float fit = std::min(destination.w / source.w, destination.h / source.h);
        factor = std::max(1, static_cast<int>(std::floor(fit)));
        // At exact integer scale the bilinear pass samples only texel centers.
        if (factor > 1 && matches_integer_extent(destination.x, destination.w, source.w * factor) &&
            matches_integer_extent(destination.y, destination.h, source.h * factor) &&
            can_scale_in_pixels(renderer, texture, source))
        {
            filter = SDL_SCALEMODE_NEAREST;
            factor = 1;
        }
    }
#ifdef CABINET_ARMADA_DRM
    if (scanout && scanout->native_vulkan())
    {
        // Native Vulkan applies the integer enlargement in its shader, avoiding
        // SDL's synchronous render-target switches and an intermediate texture.
        check(SDL_SetTextureScaleMode(texture, filter));
        scanout->render_texture(texture, source, destination, flip, factor);
        return;
    }
#endif
    // Isolate a viewport before linear filtering so taps at its edges repeat its own pixels.
    const bool isolate_crop = crop && texture == frame.texture && filter == SDL_SCALEMODE_LINEAR;
    const bool needs_intermediate = isolate_crop || factor > 1;
    SDL_FRect output = destination;
    auto output_filter = filter;
    bool scaled = false;
    if (needs_intermediate
#ifdef CABINET_ARMADA_DRM
        && !scanout
#endif
        && can_scale_with_vulkan(renderer, texture, source))
    {
        if (!sharp_scaler)
        {
            sharp_scaler = create_vulkan_sharp_scaler(renderer);
        }
        if (auto* result = sharp_scaler->draw(texture, source, flip != SDL_FLIP_NONE, output, factor))
        {
            texture = result;
            source = {0, 0, output.w, output.h};
            flip = SDL_FLIP_NONE;
            output_filter = SDL_SCALEMODE_NEAREST;
            scaled = true;
        }
    }
    if (needs_intermediate && !scaled)
    {
        const int width = static_cast<int>(source.w) * factor, height = static_cast<int>(source.h) * factor;
        const bool floating = texture_pixel_format(texture) == SDL_PIXELFORMAT_RGBA64_FLOAT;
        const auto format = floating ? SDL_PIXELFORMAT_RGBA64_FLOAT : SDL_PIXELFORMAT_RGBA8888;
        if (!intermediate || texture_pixel_format(intermediate) != format ||
            intermediate_dimensions.x != width || intermediate_dimensions.y != height)
        {
            reset_intermediate();
            intermediate =
                SDL_CreateTexture(renderer, format, SDL_TEXTUREACCESS_TARGET, width, height);
            check(intermediate != nullptr);
            intermediate_dimensions = {width, height};
            check(SDL_SetTextureBlendMode(intermediate, SDL_BLENDMODE_NONE));
        }
        check(SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_NEAREST));
        auto* previous = SDL_GetRenderTarget(renderer);
        check(SDL_SetRenderTarget(renderer, intermediate));
        const bool rendered = SDL_RenderTextureRotated(renderer, texture, &source, nullptr, 0, nullptr, flip);
        check(SDL_SetRenderTarget(renderer, previous));
        check(rendered);
        texture = intermediate;
        source = {0, 0, static_cast<float>(width), static_cast<float>(height)};
        flip = SDL_FLIP_NONE;
    }
    else
    {
        reset_intermediate();
    }
    check(SDL_SetTextureScaleMode(texture, output_filter));
#ifdef CABINET_ARMADA_DRM
    if (scanout)
    {
        scanout->render_texture(texture, source, destination, flip);
        return;
    }
#endif
    // Keep the clear in the final SDL batch. Vulkan shader preparation and
    // render-target switches can submit and wait on pending SDL drawing.
    if (background == Background::Clear)
    {
        check(SDL_RenderClear(renderer));
    }
    check(SDL_RenderTextureRotated(renderer, texture, &source, &output, 0, nullptr, flip));
}
