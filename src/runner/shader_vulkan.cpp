#include "shader_pass.h"
#include "hdr_output.h"
#include "vulkan_texture_format.h"
#include "shader_programs.h"
#include "effect_vertex_shaders.h"
#include "vulkan_sharp_bilinear_shader.h"
#include <vulkan/vulkan.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <string>
#include <unordered_map>

namespace
{
void check(VkResult result)
{
    if (result != VK_SUCCESS)
    {
        throw std::runtime_error("Vulkan shader operation failed: " + std::to_string(result));
    }
}

constexpr std::uint32_t slot_count = 3;
constexpr VkImageSubresourceRange color_range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

VkImage texture_image(SDL_Texture* texture)
{
    return reinterpret_cast<VkImage>(SDL_GetNumberProperty(SDL_GetTextureProperties(texture),
                                                          SDL_PROP_TEXTURE_VULKAN_TEXTURE_NUMBER, 0));
}

struct VulkanBatch : VulkanShaderBatch
{
    SDL_Renderer* renderer;
    VkDevice device = VK_NULL_HANDLE;
    VkPhysicalDevice gpu = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    std::uint32_t family = 0;
    VkCommandPool commands = VK_NULL_HANDLE;
    struct SampledView
    {
        VkImageView handle = VK_NULL_HANDLE;
        std::uint64_t id = 0;
    };
    struct View
    {
        VkImage image;
        VkFormat format;
        SampledView sampled{};
    };
    struct SampledImage
    {
        VkImage image;
        SampledView attachment{};
        VkFormat attachment_format = VK_FORMAT_UNDEFINED;
        std::vector<View> views{};
    };
    struct Slot
    {
        VkCommandBuffer command = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        bool pending = false;
        std::vector<View> views;
    };
    std::array<Slot, slot_count> slots{};
    std::size_t next_slot = 0, slot_index = 0;
    std::uint64_t next_view_id = 1;
    std::unordered_map<SDL_Texture*, SampledImage> owned;
    std::vector<VkImage> visible_sources;

    explicit VulkanBatch(SDL_Renderer* renderer) : renderer(renderer)
    {
        const auto props = SDL_GetRendererProperties(renderer);
        device = static_cast<VkDevice>(SDL_GetPointerProperty(props, SDL_PROP_RENDERER_VULKAN_DEVICE_POINTER, nullptr));
        gpu = static_cast<VkPhysicalDevice>(
            SDL_GetPointerProperty(props, SDL_PROP_RENDERER_VULKAN_PHYSICAL_DEVICE_POINTER, nullptr));
        family = static_cast<std::uint32_t>(
            SDL_GetNumberProperty(props, SDL_PROP_RENDERER_VULKAN_GRAPHICS_QUEUE_FAMILY_INDEX_NUMBER, 0));
        if (!device || !gpu)
        {
            throw std::runtime_error("Missing Vulkan shader device");
        }
        vkGetDeviceQueue(device, family, 0, &queue);
    }
    ~VulkanBatch() override
    {
        if (commands)
        {
            vkQueueWaitIdle(queue);
            vkDestroyCommandPool(device, commands, nullptr);
        }
        for (auto& slot : slots)
        {
            destroy_views(slot.views);
            if (slot.fence)
            {
                vkDestroyFence(device, slot.fence, nullptr);
            }
        }
    }
    std::unique_ptr<ShaderPass> create_pass(shaders::Effect effect, std::size_t stage) override;

    void destroy_views(std::vector<View>& views)
    {
        for (const auto& view : views)
        {
            vkDestroyImageView(device, view.sampled.handle, nullptr);
        }
        views.clear();
    }
    void retain_texture(SDL_Texture* texture) override
    {
        owned.try_emplace(texture, texture_image(texture));
    }
    void retain_target(SDL_Texture* texture, VkImage image, VkImageView view, VkFormat format)
    {
        owned.try_emplace(texture, image, SampledView{view, next_view_id++}, format);
    }
    void release_texture(SDL_Texture* texture) override
    {
        // SDL may still be sampling an outgoing image, outside the batch fence.
        SDL_FlushRenderer(renderer);
        vkQueueWaitIdle(queue);
        if (const auto found = owned.find(texture); found != owned.end())
        {
            destroy_views(found->second.views);
            owned.erase(found);
        }
    }
    SampledView sampled_view(std::vector<View>& views, VkImage image, VkFormat format)
    {
        for (const auto& view : views)
        {
            if (view.image == image && view.format == format)
            {
                return view.sampled;
            }
        }
        VkImageViewUsageCreateInfo usage{};
        usage.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO;
        usage.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        VkImageViewCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        info.pNext = &usage;
        info.image = image;
        info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        info.format = format;
        info.subresourceRange = color_range;
        auto& view = views.emplace_back(image, format);
        check(vkCreateImageView(device, &info, nullptr, &view.sampled.handle));
        view.sampled.id = next_view_id++;
        return view.sampled;
    }
    SampledView sample(SDL_Texture* texture, VkFormat format, VkImageMemoryBarrier* barriers,
                       std::uint32_t& barrier_count)
    {
        const auto found = owned.find(texture);
        auto* retained = found == owned.end() ? nullptr : &found->second;
        const auto image = retained ? retained->image : texture_image(texture);
        // A stage's outgoing render-pass dependency covers its output, including reinterpreted views.
        if ((!retained || !retained->attachment.handle) &&
            std::find(visible_sources.begin(), visible_sources.end(), image) == visible_sources.end())
        {
            visible_sources.push_back(image);
            auto& barrier = barriers[barrier_count++];
            barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            barrier.oldLayout = barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = image;
            barrier.subresourceRange = color_range;
        }
        if (retained && retained->attachment_format == format)
        {
            return retained->attachment;
        }
        return sampled_view(retained ? retained->views : slots[slot_index].views, image, format);
    }
    void begin() override
    {
        if (!commands)
        {
            VkCommandPoolCreateInfo pool{};
            pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
            pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
            pool.queueFamilyIndex = family;
            check(vkCreateCommandPool(device, &pool, nullptr, &commands));
        }
        slot_index = next_slot++ % slots.size();
        auto& slot = slots[slot_index];
        if (!slot.fence)
        {
            VkFenceCreateInfo fence{};
            fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
            check(vkCreateFence(device, &fence, nullptr, &slot.fence));
        }
        if (!slot.command)
        {
            VkCommandBufferAllocateInfo allocate{};
            allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
            allocate.commandPool = commands;
            allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            allocate.commandBufferCount = 1;
            check(vkAllocateCommandBuffers(device, &allocate, &slot.command));
        }
        if (slot.pending)
        {
            check(vkWaitForFences(device, 1, &slot.fence, VK_TRUE, UINT64_MAX));
            slot.pending = false;
        }
        check(vkResetCommandBuffer(slot.command, 0));
        destroy_views(slot.views);
        visible_sources.clear();
        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check(vkBeginCommandBuffer(slot.command, &begin));
    }
    void submit() override
    {
        // Submit SDL uploads and normalization before the recorded stages sample them.
        if (!SDL_FlushRenderer(renderer))
        {
            throw std::runtime_error(SDL_GetError());
        }
        auto& slot = slots[slot_index];
        check(vkEndCommandBuffer(slot.command));
        VkSubmitInfo submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &slot.command;
        check(vkResetFences(device, 1, &slot.fence));
        check(vkQueueSubmit(queue, 1, &submit, slot.fence));
        slot.pending = true;
    }
};

struct VulkanPass
{
    VulkanBatch& batch;
    VkDevice device;
    bool hdr_output;
    VkDescriptorPool descriptors = VK_NULL_HANDLE;
    VkDescriptorSetLayout bindings = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkRenderPass render_pass = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE, linear_sampler = VK_NULL_HANDLE;
    VkImage output = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView output_view = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    SDL_Texture* texture = nullptr;
    unsigned width = 0, height = 0;
    std::array<VkDescriptorSet, slot_count> sets{};
    struct Binding
    {
        std::uint64_t view_id;
        VkSampler sampler;
        bool operator==(const Binding&) const = default;
    };
    std::array<std::array<Binding, shaders::maximum_sampler_count>, slot_count> bound_sources{};

    VulkanPass(VulkanBatch& batch, bool hdr_output) : batch(batch), device(batch.device), hdr_output(hdr_output)
    {
    }
    VkFormat target_format() const
    {
        return hdr_output ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
    }
    void destroy_target()
    {
        if (texture)
        {
            batch.release_texture(texture);
            SDL_DestroyTexture(texture);
            texture = nullptr;
        }
        if (framebuffer)
        {
            vkDestroyFramebuffer(device, framebuffer, nullptr);
        }
        if (output_view)
        {
            vkDestroyImageView(device, output_view, nullptr);
        }
        if (output)
        {
            vkDestroyImage(device, output, nullptr);
        }
        if (memory)
        {
            vkFreeMemory(device, memory, nullptr);
        }
        framebuffer = VK_NULL_HANDLE;
        output_view = VK_NULL_HANDLE;
        output = VK_NULL_HANDLE;
        memory = VK_NULL_HANDLE;
    }
    ~VulkanPass()
    {
        destroy_target();
        if (pipeline)
        {
            vkDestroyPipeline(device, pipeline, nullptr);
        }
        if (layout)
        {
            vkDestroyPipelineLayout(device, layout, nullptr);
        }
        if (render_pass)
        {
            vkDestroyRenderPass(device, render_pass, nullptr);
        }
        if (sampler)
        {
            vkDestroySampler(device, sampler, nullptr);
        }
        if (linear_sampler)
        {
            vkDestroySampler(device, linear_sampler, nullptr);
        }
        if (descriptors)
        {
            vkDestroyDescriptorPool(device, descriptors, nullptr);
        }
        if (bindings)
        {
            vkDestroyDescriptorSetLayout(device, bindings, nullptr);
        }
    }
    void initialize(std::span<const std::uint32_t> fragment_code, std::uint32_t input_count,
                    std::uint32_t constant_size)
    {
        if (pipeline)
        {
            return;
        }
        std::vector<VkDescriptorSetLayoutBinding> binding(input_count);
        for (std::uint32_t i = 0; i < input_count; ++i)
        {
            binding[i] = {i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        }
        VkDescriptorSetLayoutCreateInfo set_info{};
        set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        set_info.bindingCount = input_count;
        set_info.pBindings = binding.data();
        check(vkCreateDescriptorSetLayout(device, &set_info, nullptr, &bindings));
        VkPushConstantRange constants{VK_SHADER_STAGE_FRAGMENT_BIT, 0, constant_size};
        VkPipelineLayoutCreateInfo layout_info{};
        layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        layout_info.setLayoutCount = 1;
        layout_info.pSetLayouts = &bindings;
        layout_info.pushConstantRangeCount = 1;
        layout_info.pPushConstantRanges = &constants;
        check(vkCreatePipelineLayout(device, &layout_info, nullptr, &layout));
        VkAttachmentDescription attachment{};
        attachment.format = target_format();
        attachment.samples = VK_SAMPLE_COUNT_1_BIT;
        attachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachment.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &color;
        const std::array<VkSubpassDependency, 2> dependencies{
            {{VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0},
             {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
              VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, 0}}};
        VkRenderPassCreateInfo pass_info{};
        pass_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        pass_info.attachmentCount = 1;
        pass_info.pAttachments = &attachment;
        pass_info.subpassCount = 1;
        pass_info.pSubpasses = &subpass;
        pass_info.dependencyCount = dependencies.size();
        pass_info.pDependencies = dependencies.data();
        check(vkCreateRenderPass(device, &pass_info, nullptr, &render_pass));
        auto module = [&](std::span<const std::uint32_t> code)
        {
            VkShaderModuleCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
            info.codeSize = code.size_bytes();
            info.pCode = code.data();
            VkShaderModule result;
            check(vkCreateShaderModule(device, &info, nullptr, &result));
            return result;
        };
        const auto vertex = module(shaders::fullscreen_vertex);
        VkShaderModule fragment = VK_NULL_HANDLE;
        try
        {
            fragment = module(fragment_code);
            std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
            for (auto& stage : stages)
            {
                stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            }
            stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
            stages[0].module = vertex;
            stages[0].pName = "main";
            stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
            stages[1].module = fragment;
            stages[1].pName = "main";
            VkPipelineVertexInputStateCreateInfo input{};
            input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
            VkPipelineInputAssemblyStateCreateInfo assembly{};
            assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
            assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            VkPipelineViewportStateCreateInfo viewport{};
            viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
            viewport.viewportCount = viewport.scissorCount = 1;
            VkPipelineRasterizationStateCreateInfo raster{};
            raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
            raster.polygonMode = VK_POLYGON_MODE_FILL;
            raster.cullMode = VK_CULL_MODE_NONE;
            raster.lineWidth = 1;
            VkPipelineMultisampleStateCreateInfo multisample{};
            multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
            multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
            VkPipelineColorBlendAttachmentState blend{};
            blend.colorWriteMask = 15;
            VkPipelineColorBlendStateCreateInfo blending{};
            blending.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
            blending.attachmentCount = 1;
            blending.pAttachments = &blend;
            const std::array<VkDynamicState, 2> dynamic_states{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
            VkPipelineDynamicStateCreateInfo dynamic{};
            dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
            dynamic.dynamicStateCount = dynamic_states.size();
            dynamic.pDynamicStates = dynamic_states.data();
            VkGraphicsPipelineCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
            info.stageCount = stages.size();
            info.pStages = stages.data();
            info.pVertexInputState = &input;
            info.pInputAssemblyState = &assembly;
            info.pViewportState = &viewport;
            info.pRasterizationState = &raster;
            info.pMultisampleState = &multisample;
            info.pColorBlendState = &blending;
            info.pDynamicState = &dynamic;
            info.layout = layout;
            info.renderPass = render_pass;
            check(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline));
        }
        catch (...)
        {
            vkDestroyShaderModule(device, vertex, nullptr);
            if (fragment)
            {
                vkDestroyShaderModule(device, fragment, nullptr);
            }
            throw;
        }
        vkDestroyShaderModule(device, vertex, nullptr);
        vkDestroyShaderModule(device, fragment, nullptr);
        VkSamplerCreateInfo sampler_info{};
        sampler_info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        sampler_info.magFilter = sampler_info.minFilter = VK_FILTER_NEAREST;
        sampler_info.addressModeU = sampler_info.addressModeV = sampler_info.addressModeW =
            VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        check(vkCreateSampler(device, &sampler_info, nullptr, &sampler));
        sampler_info.magFilter = sampler_info.minFilter = VK_FILTER_LINEAR;
        check(vkCreateSampler(device, &sampler_info, nullptr, &linear_sampler));
        VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, slot_count * input_count};
        VkDescriptorPoolCreateInfo descriptor_info{};
        descriptor_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        descriptor_info.maxSets = slot_count;
        descriptor_info.poolSizeCount = 1;
        descriptor_info.pPoolSizes = &size;
        check(vkCreateDescriptorPool(device, &descriptor_info, nullptr, &descriptors));
        std::array<VkDescriptorSetLayout, slot_count> layouts;
        layouts.fill(bindings);
        VkDescriptorSetAllocateInfo set{};
        set.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        set.descriptorPool = descriptors;
        set.descriptorSetCount = slot_count;
        set.pSetLayouts = layouts.data();
        check(vkAllocateDescriptorSets(device, &set, sets.data()));
    }
    void create_target(unsigned frame_width, unsigned frame_height)
    {
        if (texture && width == frame_width && height == frame_height)
        {
            return;
        }
        destroy_target();
        width = frame_width;
        height = frame_height;
        VkImageCreateInfo image{};
        image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        image.imageType = VK_IMAGE_TYPE_2D;
        image.format = target_format();
        image.flags = hdr_renderer(batch.renderer) && !hdr_output ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0;
        image.extent = {width, height, 1};
        image.mipLevels = image.arrayLayers = 1;
        image.samples = VK_SAMPLE_COUNT_1_BIT;
        image.tiling = VK_IMAGE_TILING_OPTIMAL;
        // SDL's view of the wrapped image includes both transfer usages.
        image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                      VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        check(vkCreateImage(device, &image, nullptr, &output));
        VkMemoryRequirements requirements;
        vkGetImageMemoryRequirements(device, output, &requirements);
        VkPhysicalDeviceMemoryProperties properties;
        vkGetPhysicalDeviceMemoryProperties(batch.gpu, &properties);
        std::uint32_t type = 0;
        while (type < properties.memoryTypeCount &&
               (!(requirements.memoryTypeBits & (1u << type)) ||
                !(properties.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)))
        {
            ++type;
        }
        if (type == properties.memoryTypeCount)
        {
            throw std::runtime_error("No shader image memory type");
        }
        VkMemoryAllocateInfo allocate{};
        allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocate.allocationSize = requirements.size;
        allocate.memoryTypeIndex = type;
        check(vkAllocateMemory(device, &allocate, nullptr, &memory));
        check(vkBindImageMemory(device, output, memory, 0));
        VkImageViewCreateInfo view{};
        view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view.image = output;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = image.format;
        view.subresourceRange = color_range;
        check(vkCreateImageView(device, &view, nullptr, &output_view));
        VkFramebufferCreateInfo fb{};
        fb.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fb.renderPass = render_pass;
        fb.attachmentCount = 1;
        fb.pAttachments = &output_view;
        fb.width = width;
        fb.height = height;
        fb.layers = 1;
        check(vkCreateFramebuffer(device, &fb, nullptr, &framebuffer));
        const auto props = SDL_CreateProperties();
        SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER,
                              hdr_output ? SDL_PIXELFORMAT_RGBA64_FLOAT : SDL_PIXELFORMAT_RGBA32);
        SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, width);
        SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, height);
        SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_VULKAN_TEXTURE_NUMBER,
                              reinterpret_cast<std::int64_t>(output));
        SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_VULKAN_LAYOUT_NUMBER,
                              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        texture = SDL_CreateTextureWithProperties(batch.renderer, props);
        SDL_DestroyProperties(props);
        if (!texture)
        {
            throw std::runtime_error(SDL_GetError());
        }
        SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_NONE);
        batch.retain_target(texture, output, output_view, image.format);
    }
    SDL_Texture* record(SDL_Texture* input, unsigned frame_width, unsigned frame_height,
                        std::span<const std::uint32_t> fragment_code, std::span<const float> parameters,
                        VkFormat input_format, bool linear_filter, std::span<const ShaderInput> auxiliary = {})
    {
        const auto input_count = static_cast<std::uint32_t>(auxiliary.size() + 1);
        const auto constant_size = static_cast<std::uint32_t>(parameters.size_bytes());
        initialize(fragment_code, input_count, constant_size);
        create_target(frame_width, frame_height);
        const auto slot = batch.slot_index;
        const auto command = batch.slots[slot].command;
        const auto descriptor = sets[slot];
        std::array<VkDescriptorImageInfo, shaders::maximum_sampler_count> sources{};
        std::array<VkWriteDescriptorSet, shaders::maximum_sampler_count> writes{};
        std::array<VkImageMemoryBarrier, shaders::maximum_sampler_count> barriers{};
        std::uint32_t barrier_count = 0, write_count = 0;
        for (std::uint32_t i = 0; i < input_count; ++i)
        {
            auto* sampled = i == 0 ? input : auxiliary[i - 1].texture;
            const auto format = i == 0 ? input_format : sampled_texture_format(sampled, false);
            const auto view = batch.sample(sampled, format, barriers.data(), barrier_count);
            const bool linear = i == 0 ? linear_filter : auxiliary[i - 1].linear;
            const Binding binding{view.id, linear ? linear_sampler : sampler};
            auto& bound = bound_sources[slot][i];
            // View IDs distinguish recreated targets even if Vulkan recycles their handles.
            if (bound == binding)
            {
                continue;
            }
            bound = binding;
            sources[write_count] = {binding.sampler, view.handle, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            auto& write = writes[write_count];
            write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            write.dstSet = descriptor;
            write.dstBinding = i;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            write.pImageInfo = &sources[write_count];
            ++write_count;
        }
        if (write_count)
        {
            vkUpdateDescriptorSets(device, write_count, writes.data(), 0, nullptr);
        }
        if (barrier_count)
        {
            vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                                 0, nullptr, 0, nullptr, barrier_count, barriers.data());
        }
        VkRenderPassBeginInfo pass{};
        pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        pass.renderPass = render_pass;
        pass.framebuffer = framebuffer;
        pass.renderArea.extent = {width, height};
        vkCmdBeginRenderPass(command, &pass, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &descriptor, 0, nullptr);
        VkViewport viewport{0, 0, float(width), float(height), 0, 1};
        VkRect2D scissor{{0, 0}, {width, height}};
        vkCmdSetViewport(command, 0, 1, &viewport);
        vkCmdSetScissor(command, 0, 1, &scissor);
        vkCmdPushConstants(command, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, constant_size, parameters.data());
        vkCmdDraw(command, 3, 1, 0, 0);
        vkCmdEndRenderPass(command);
        return texture;
    }
};

struct VulkanEffectPass : ShaderPass
{
    VulkanPass pass;
    std::size_t stage;

    VulkanEffectPass(VulkanBatch& batch, shaders::Effect effect, std::size_t stage)
        : ShaderPass(effect), pass(batch, shaders::definition(effect).hdr), stage(stage)
    {
    }

    SDL_Texture* draw(SDL_Texture* input, unsigned width, unsigned height, const shaders::Shader& settings,
                      unsigned frame_count, const SDL_FRect& crop, bool flipped,
                      std::span<const ShaderInput> auxiliary) override
    {
        auto values = shaders::uniform_values(settings);
        if (effect == shaders::Effect::AutoHdr)
        {
            // The reference expresses peak luminance as a multiple of diffuse white.
            values[0] = paper_white_nits > 0.f ? std::max(1.f, values[0] / paper_white_nits) : 1.f;
        }
        const auto size = shaders::parameter_vector_count(effect) * 4;
        std::array<float, (shaders::maximum_parameter_vectors + 3) * 4> parameters{};
        std::copy_n(values.begin(), size, parameters.begin());
        const auto source = shader_source_values(input, crop, flipped, frame_count, width, height);
        std::copy(source.begin(), source.end(), parameters.begin() + size);
        const auto input_format = sampled_texture_format(input, hdr_renderer(pass.batch.renderer));
        const bool linear_input = samples_linear_rgb(input_format);
        parameters[size + 7] = (pass.hdr_output == linear_input) ? 0.f : (pass.hdr_output ? 1.f : 2.f);
        return pass.record(input, width, height, shaders::program(effect).stages[stage].fragment,
                           std::span(parameters.data(), size + source.size()), input_format, false, auxiliary);
    }
};

std::unique_ptr<ShaderPass> VulkanBatch::create_pass(shaders::Effect effect, std::size_t stage)
{
    return std::make_unique<VulkanEffectPass>(*this, effect, stage);
}

struct SharpPass : VulkanSharpScaler
{
    VulkanBatch batch;
    VulkanPass pass;

    explicit SharpPass(SDL_Renderer* renderer) : batch(renderer), pass(batch, false)
    {
    }

    SDL_Texture* draw(SDL_Texture* input, const SDL_FRect& source, bool flipped, SDL_FRect& destination,
                      int factor) override
    {
        // Draw only covered pixel centers, even if aspect fitting gives a fractional viewport.
        const float x = std::ceil(destination.x - .5f), y = std::ceil(destination.y - .5f);
        const float width = std::ceil(destination.x + destination.w - .5f) - x;
        const float height = std::ceil(destination.y + destination.h - .5f) - y;
        if (width <= 0 || height <= 0)
        {
            return nullptr;
        }
        const std::array parameters{source.x, source.y, source.w, source.h,
                                    x - destination.x, y - destination.y, destination.w, destination.h,
                                    static_cast<float>(factor), flipped ? 1.f : 0.f};
        batch.begin();
        auto* output = pass.record(input, static_cast<unsigned>(width), static_cast<unsigned>(height),
                                   vulkan_sharp_bilinear_shader, parameters, sampled_texture_format(input, false), true);
        batch.submit();
        destination = {x, y, width, height};
        return output;
    }
};
} // namespace

std::unique_ptr<VulkanShaderBatch> create_vulkan_shader_batch(SDL_Renderer* renderer)
{
    return std::make_unique<VulkanBatch>(renderer);
}

std::unique_ptr<VulkanSharpScaler> create_vulkan_sharp_scaler(SDL_Renderer* renderer)
{
    return std::make_unique<SharpPass>(renderer);
}
