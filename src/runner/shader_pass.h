#pragma once

#include "shader_settings.h"
#include <SDL3/SDL.h>
#include <array>
#include <memory>
#include <span>

// Source scale and half-texel bounds, followed by animation, native texture offset, and output/input dimensions.
inline std::array<float, 12> shader_source_values(SDL_Texture* input, const SDL_FRect& source, bool flipped,
                                                unsigned frame_count, unsigned output_width, unsigned output_height)
{
    float width, height;
    SDL_GetTextureSize(input, &width, &height);
    return {source.w / width, (flipped ? -source.h : source.h) / height, 0.5f / source.w, 0.5f / source.h,
            float(frame_count % 65536), source.x / width, (source.y + (flipped ? source.h : 0)) / height, 0,
            float(output_width), float(output_height), source.w, source.h};
}

struct ShaderInput
{
    SDL_Texture* texture;
    bool linear;
};

class ShaderPass
{
  public:
    explicit ShaderPass(shaders::Effect effect) : effect(effect)
    {
    }
    const shaders::Effect effect;
    float paper_white_nits = 80.f;
    virtual ~ShaderPass() = default;
    virtual SDL_Texture* draw(SDL_Texture* input, unsigned width, unsigned height, const shaders::Shader& settings,
                              unsigned frame_count, const SDL_FRect& source, bool flipped,
                              std::span<const ShaderInput> auxiliary = {}) = 0;
};

class VulkanSharpScaler
{
public:
    virtual ~VulkanSharpScaler() = default;
    virtual SDL_Texture* draw(SDL_Texture* input, const SDL_FRect& source, bool flipped,
                              SDL_FRect& destination, int factor) = 0;
};

std::unique_ptr<VulkanSharpScaler> create_vulkan_sharp_scaler(SDL_Renderer* renderer);

std::unique_ptr<ShaderPass> create_gl_shader_pass(SDL_Renderer* renderer, shaders::Effect effect, std::size_t stage);

class VulkanShaderBatch
{
  public:
    virtual ~VulkanShaderBatch() = default;
    virtual std::unique_ptr<ShaderPass> create_pass(shaders::Effect effect, std::size_t stage) = 0;
    virtual void retain_texture(SDL_Texture* texture) = 0;
    virtual void release_texture(SDL_Texture* texture) = 0;
    virtual void begin() = 0;
    virtual void submit() = 0;
};

std::unique_ptr<VulkanShaderBatch> create_vulkan_shader_batch(SDL_Renderer* renderer);
