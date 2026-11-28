#pragma once

#include <SDL3/SDL.h>

inline bool hdr_renderer(SDL_Renderer* renderer)
{
    return SDL_GetNumberProperty(SDL_GetRendererProperties(renderer), SDL_PROP_RENDERER_OUTPUT_COLORSPACE_NUMBER, 0) ==
           SDL_COLORSPACE_SRGB_LINEAR;
}

inline SDL_PixelFormat texture_pixel_format(SDL_Texture* texture)
{
    return static_cast<SDL_PixelFormat>(
        SDL_GetNumberProperty(SDL_GetTextureProperties(texture), SDL_PROP_TEXTURE_FORMAT_NUMBER, 0));
}
