#include "shader_chain.h"
#include "hdr_output.h"
#include "shader_pass.h"
#include "shader_programs.h"
#include <cmath>
#include <stdexcept>
#include <string_view>

namespace
{
struct ShaderRenderer
{
    const char* texture_property = nullptr;
    bool vulkan = false;
};

ShaderRenderer shader_renderer(SDL_Renderer* renderer)
{
    const auto* name = SDL_GetRendererName(renderer);
    const std::string_view backend = name ? name : "";
    if (backend == "opengl")
    {
        return {SDL_PROP_TEXTURE_OPENGL_TEXTURE_NUMBER};
    }
    if (backend == "opengles2")
    {
        return {SDL_PROP_TEXTURE_OPENGLES2_TEXTURE_NUMBER};
    }
    if (backend == "vulkan")
    {
        return {SDL_PROP_TEXTURE_VULKAN_TEXTURE_NUMBER, true};
    }
    return {};
}

struct EffectPass : ShaderPass
{
    SDL_Renderer* renderer;
    VulkanShaderBatch* batch;
    std::vector<std::unique_ptr<ShaderPass>> stages;
    std::vector<SDL_Texture*> lookups;

    EffectPass(SDL_Renderer* renderer, shaders::Effect effect, VulkanShaderBatch* batch)
        : ShaderPass(effect), renderer(renderer), batch(batch)
    {
        const auto& program = shaders::program(effect);
        for (std::size_t stage = 0; stage < program.stages.size(); ++stage)
        {
            stages.push_back(batch ? batch->create_pass(effect, stage)
                                   : create_gl_shader_pass(renderer, effect, stage));
        }
    }
    ~EffectPass() override
    {
        stages.clear();
        for (auto* texture : lookups)
        {
            if (batch)
            {
                batch->release_texture(texture);
            }
            SDL_DestroyTexture(texture);
        }
    }
    SDL_Texture* draw(SDL_Texture* input, unsigned width, unsigned height, const shaders::Shader& settings,
                      unsigned frame_count, const SDL_FRect& source, bool flipped,
                      std::span<const ShaderInput> = {}) override
    {
        const auto& program = shaders::program(effect);
        while (lookups.size() < program.textures.size())
        {
            const auto& data = program.textures[lookups.size()];
            // Lookup tables contain weights, so use a non-sRGB format on a linear renderer.
            const auto format = hdr_renderer(renderer) ? SDL_PIXELFORMAT_ABGR2101010 : SDL_PIXELFORMAT_RGBA32;
            auto* texture = SDL_CreateTexture(renderer, format, SDL_TEXTUREACCESS_STATIC, data.width, data.height);
            if (!texture)
            {
                throw std::runtime_error(SDL_GetError());
            }
            std::vector<Uint32> converted;
            const void* pixels = data.pixels.data();
            if (format == SDL_PIXELFORMAT_ABGR2101010)
            {
                converted.resize(data.width * data.height);
                if (!SDL_ConvertPixels(data.width, data.height, SDL_PIXELFORMAT_RGBA32, pixels, data.width * 4,
                                       format, converted.data(), data.width * 4))
                {
                    SDL_DestroyTexture(texture);
                    throw std::runtime_error(SDL_GetError());
                }
                pixels = converted.data();
            }
            if (!SDL_UpdateTexture(texture, nullptr, pixels, data.width * 4))
            {
                SDL_DestroyTexture(texture);
                throw std::runtime_error(SDL_GetError());
            }
            SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_NONE);
            lookups.push_back(texture);
            if (batch)
            {
                batch->retain_texture(texture);
            }
        }
        stages.front()->paper_white_nits = paper_white_nits;
        if (stages.size() == 1 && lookups.empty())
        {
            return stages.front()->draw(input, width, height, settings, frame_count, source, flipped);
        }
        std::array<ShaderInput, shaders::maximum_sampler_count> inputs{};
        std::size_t previous = 0;
        SDL_Texture* result = input;
        for (auto& stage : stages)
        {
            for (std::size_t i = 0; i < lookups.size(); ++i)
            {
                inputs[previous + i] = {lookups[i], program.textures[i].linear};
            }
            result = stage->draw(input, width, height, settings, frame_count, source, flipped,
                                 std::span(inputs.data(), previous + lookups.size()));
            inputs[previous++] = {result, true};
        }
        return result;
    }
};
} // namespace

struct ShaderChain::Impl
{
    SDL_Renderer* renderer = nullptr;
    SDL_Texture* normalized = nullptr;
    unsigned width = 0, height = 0;
    std::unique_ptr<VulkanShaderBatch> batch;
    std::vector<std::unique_ptr<ShaderPass>> passes;
    unsigned frame_count = 0;
    void destroy_normalized()
    {
        if (batch && normalized)
        {
            batch->release_texture(normalized);
        }
        SDL_DestroyTexture(normalized);
        normalized = nullptr;
    }
    ~Impl()
    {
        passes.clear();
        destroy_normalized();
    }
};

ShaderChain::ShaderChain() = default;
ShaderChain::~ShaderChain() = default;

bool ShaderChain::supported(SDL_Renderer* renderer)
{
    return shader_renderer(renderer).texture_property != nullptr;
}

void ShaderChain::reset()
{
    impl.reset();
}

bool ShaderChain::allocated() const
{
    return impl != nullptr;
}

SDL_Texture* ShaderChain::draw(SDL_Renderer* renderer, SDL_Texture* input, unsigned width, unsigned height,
                               const shaders::Stack& settings, const SDL_FRect* crop, bool flipped, SDL_Point output_size, float paper_white_nits)
{
    const bool hdr = paper_white_nits > 0;
    if (!settings.active(hdr))
    {
        reset();
        return input;
    }
    const auto backend = shader_renderer(renderer);
    if (!backend.texture_property)
    {
        throw std::runtime_error("Shaders require an OpenGL, OpenGL ES, or Vulkan renderer");
    }
    if (impl && impl->renderer != renderer)
    {
        reset();
    }
    if (!impl)
    {
        impl = std::make_unique<Impl>();
        impl->renderer = renderer;
        if (backend.vulkan)
        {
            impl->batch = create_vulkan_shader_batch(renderer);
        }
    }
    SDL_FRect source = crop ? *crop : SDL_FRect{0, 0, float(width), float(height)};
    width = static_cast<unsigned>(std::lround(source.w));
    height = static_cast<unsigned>(std::lround(source.h));
    if (!width || !height)
    {
        throw std::runtime_error("Empty shader viewport");
    }
    auto& state = *impl;
    const auto input_props = SDL_GetTextureProperties(input);
    const auto format = SDL_GetNumberProperty(input_props, SDL_PROP_TEXTURE_FORMAT_NUMBER, 0);
    if (!SDL_GetNumberProperty(input_props, backend.texture_property, 0) ||
        (!backend.vulkan && format != SDL_PIXELFORMAT_RGBA32))
    {
        // SDL's CPU-format conversion wrappers hide their native textures.
        // Its GL copy shaders can also swizzle channels. Normalize both cases
        // on the GPU only when an effect is enabled.
        if (!state.normalized || state.width != width || state.height != height)
        {
            state.destroy_normalized();
            state.normalized =
                SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, width, height);
            if (!state.normalized)
            {
                throw std::runtime_error(SDL_GetError());
            }
            SDL_SetTextureBlendMode(state.normalized, SDL_BLENDMODE_NONE);
            if (state.batch)
            {
                state.batch->retain_texture(state.normalized);
            }
            state.width = width;
            state.height = height;
        }
        auto* previous = SDL_GetRenderTarget(renderer);
        SDL_ScaleMode filter;
        SDL_GetTextureScaleMode(input, &filter);
        SDL_SetTextureScaleMode(input, SDL_SCALEMODE_NEAREST);
        const bool target_set = SDL_SetRenderTarget(renderer, state.normalized);
        const bool copied = target_set && SDL_RenderTextureRotated(renderer, input, &source, nullptr, 0, nullptr,
                                                                   flipped ? SDL_FLIP_VERTICAL : SDL_FLIP_NONE);
        const bool restored = SDL_SetRenderTarget(renderer, previous);
        SDL_SetTextureScaleMode(input, filter);
        if (!copied || !restored)
        {
            throw std::runtime_error(SDL_GetError());
        }
        input = state.normalized;
        source = {0, 0, float(width), float(height)};
        flipped = false;
    }
    std::size_t pass = 0;
    const unsigned frame_count = state.frame_count++;
    if (state.batch)
    {
        state.batch->begin();
    }
    // Expand highlights after all SDR effects, preserving the user's order within each group.
    for (int hdr_stage = 0; hdr_stage <= int(hdr); ++hdr_stage)
    {
        for (const auto& shader : settings.effects)
        {
            if (!shader.enabled)
            {
                continue;
            }
            const auto& definition = shaders::definition(shader.effect);
            if (definition.hdr != hdr_stage)
            {
                continue;
            }
            if (pass == state.passes.size())
            {
                state.passes.push_back(nullptr);
            }
            if (!state.passes[pass] || state.passes[pass]->effect != shader.effect)
            {
                state.passes[pass] = std::make_unique<EffectPass>(renderer, shader.effect, state.batch.get());
            }
            if (definition.output_resolution && output_size.x > 0 && output_size.y > 0)
            {
                width = static_cast<unsigned>(output_size.x);
                height = static_cast<unsigned>(output_size.y);
            }
            state.passes[pass]->paper_white_nits = paper_white_nits;
            input = state.passes[pass++]->draw(input, width, height, shader, frame_count, source, flipped);
            source = {0, 0, float(width), float(height)};
            flipped = false;
        }
    }
    state.passes.resize(pass);
    if (state.batch)
    {
        state.batch->submit();
    }
    return input;
}
