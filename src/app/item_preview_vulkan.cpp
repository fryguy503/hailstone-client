#include "app/item_preview_view.h"

#include <array>

#include "core/log.h"
#include "render/pipeline_objects.h"
#include "render/vk_context.h"
#include "render/vk_util.h"
#include "ui/imgui_vk_textures.h"
#include "ui/scene_services.h"

namespace hailstone::app {

namespace {

constexpr VkFormat kOutFormat = VK_FORMAT_R8G8B8A8_SRGB;      // the resolve pass encodes straight linear colour
constexpr VkFormat kOutViewFormat = VK_FORMAT_R8G8B8A8_UNORM; // ImGui reads the encoded bytes as they are

VkImage make_image(VmaAllocator allocator, VkFormat format, VkImageUsageFlags usage, VkSampleCountFlagBits samples,
                   int width, int height, VmaAllocation& alloc, VkImageCreateFlags flags = 0) {
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.flags = flags;
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = format;
    ii.extent = {static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), 1};
    ii.mipLevels = 1;
    ii.arrayLayers = 1;
    ii.samples = samples;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = usage;
    VmaAllocationCreateInfo ai{};
    ai.usage = VMA_MEMORY_USAGE_AUTO;
    VkImage image = VK_NULL_HANDLE;
    render::vk_check(vmaCreateImage(allocator, &ii, &ai, &image, &alloc, nullptr), "item preview target");
    return image;
}

// All native handles, including the per-frame ImGui descriptor sets, stay
// with the device that created them.
class VulkanPreviewTargets final : public ItemPreviewTargets {
public:
    VulkanPreviewTargets(render::VkContext& vk, const std::filesystem::path& shader_dir);
    ~VulkanPreviewTargets() override;
    void* image(std::uint32_t slot, int width, int height) override;
    bool begin(const render::FrameInfo& frame, int& width, int& height) override;
    void resolve(const render::FrameInfo& frame) override;

private:
    struct Target {
        int width = 0, height = 0;
        VkImage msaa = VK_NULL_HANDLE, resolve = VK_NULL_HANDLE, depth = VK_NULL_HANDLE, out = VK_NULL_HANDLE;
        VmaAllocation msaa_alloc = VK_NULL_HANDLE, resolve_alloc = VK_NULL_HANDLE, depth_alloc = VK_NULL_HANDLE,
                      out_alloc = VK_NULL_HANDLE;
        VkImageView msaa_view = VK_NULL_HANDLE, resolve_view = VK_NULL_HANDLE, depth_view = VK_NULL_HANDLE,
                    out_view = VK_NULL_HANDLE, out_attachment_view = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE; // ImGui's
        VkDescriptorSet resolve_set = VK_NULL_HANDLE;
        bool drawn = false; // the out image has been through a frame (shader-read layout)
        std::uint64_t retry_frame = 0;
    };
    void make_target(Target& t, int width, int height);
    void create_target_images(Target& t, int width, int height);
    void destroy_images(Target& t);
    void create_resolve(const std::filesystem::path& shader_dir);
    void destroy_resolve();
    void begin_target(VkCommandBuffer cmd, const Target& t);
    void resolve_target(VkCommandBuffer cmd, Target& t);

    render::VkContext& vk_;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout resolve_set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool resolve_pool_ = VK_NULL_HANDLE;
    VkPipelineLayout resolve_layout_ = VK_NULL_HANDLE;
    VkPipeline resolve_pipeline_ = VK_NULL_HANDLE;
    std::array<Target, render::VkContext::kFramesInFlight> targets_{};
};

VulkanPreviewTargets::VulkanPreviewTargets(render::VkContext& vk, const std::filesystem::path& shader_dir)
    : vk_(vk) {
    try {
        create_resolve(shader_dir);
    } catch (...) {
        destroy_resolve();
        throw;
    }
}

VulkanPreviewTargets::~VulkanPreviewTargets() {
    vk_.wait_idle();
    for (auto& t : targets_) {
        if (t.set) ui::remove_imgui_texture(t.set);
        destroy_images(t);
    }
    destroy_resolve();
}

void VulkanPreviewTargets::make_target(Target& t, int width, int height) {
    if (vk_.frames_begun() < t.retry_frame) return;
    // A resize must keep the descriptor ImGui has already put on its draw list. Keep the old images usable
    // until all replacement views have been created, including the extra attachment view.
    Target next;
    next.set = t.set;
    next.resolve_set = t.resolve_set;
    try {
        create_target_images(next, width, height);
        if (!next.set) {
            next.set = ui::add_imgui_texture(next.out_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        } else {
            ui::update_imgui_texture(next.set, next.out_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        }
    } catch (const render::DeviceLost& e) {
        destroy_images(next);
        vk_.note_device_lost(e.what());
        return;
    } catch (const std::exception& e) {
        destroy_images(next);
        t.retry_frame = vk_.frames_begun() + 60;
        log::warn("3D preview resize deferred: {}", e.what());
        return;
    }
    destroy_images(t);
    t = next;
}

void* VulkanPreviewTargets::image(std::uint32_t slot, int width, int height) {
    Target& t = targets_[slot];
    // The descriptor set must exist now; it is drawn later. When add_imgui_texture found none (out of memory for a
    // pool), nothing is drawn (null) and the set is asked for again on the next call, not the images made again.
    if (!t.set) {
        if (!t.out) make_target(t, width, height);
        else t.set = ui::add_imgui_texture(t.out_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    return t.set;
}

bool VulkanPreviewTargets::begin(const render::FrameInfo& frame, int& width, int& height) {
    Target& t = targets_[frame.frame_slot];
    if (t.width != width || t.height != height || !t.out)
        make_target(t, width, height); // this slot's frame is done
    if (!t.out || !t.set || vk_.device_lost()) return false;
    width = t.width;
    height = t.height;
    begin_target(frame.cmd, t);
    return true;
}

void VulkanPreviewTargets::resolve(const render::FrameInfo& frame) {
    resolve_target(frame.cmd, targets_[frame.frame_slot]);
}

void VulkanPreviewTargets::create_resolve(const std::filesystem::path& shader_dir) {
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    render::check_created(vkCreateSampler(vk_.device(), &si, nullptr, &sampler_), sampler_, "item preview sampler");

    const VkDevice device = vk_.device();
    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                                                VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo set_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set_info.bindingCount = 1;
    set_info.pBindings = &binding;
    render::check_created(vkCreateDescriptorSetLayout(device, &set_info, nullptr, &resolve_set_layout_),
                          resolve_set_layout_, "preview resolve set layout");
    const VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, render::VkContext::kFramesInFlight};
    VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool_info.maxSets = render::VkContext::kFramesInFlight;
    pool_info.poolSizeCount = 1;
    pool_info.pPoolSizes = &pool_size;
    render::check_created(vkCreateDescriptorPool(device, &pool_info, nullptr, &resolve_pool_), resolve_pool_,
                          "preview resolve pool");
    std::array<VkDescriptorSetLayout, render::VkContext::kFramesInFlight> layouts;
    layouts.fill(resolve_set_layout_);
    std::array<VkDescriptorSet, render::VkContext::kFramesInFlight> sets{};
    VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocate.descriptorPool = resolve_pool_;
    allocate.descriptorSetCount = render::VkContext::kFramesInFlight;
    allocate.pSetLayouts = layouts.data();
    render::vk_check(vkAllocateDescriptorSets(device, &allocate, sets.data()), "preview resolve sets");
    for (std::size_t i = 0; i < targets_.size(); ++i) targets_[i].resolve_set = sets[i];
    VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout_info.setLayoutCount = 1;
    layout_info.pSetLayouts = &resolve_set_layout_;
    render::check_created(vkCreatePipelineLayout(device, &layout_info, nullptr, &resolve_layout_), resolve_layout_,
                          "preview resolve layout");
    const VkShaderModule vertex = render::create_shader_module(device, shader_dir / "post.vert.spv");
    VkShaderModule fragment = VK_NULL_HANDLE;
    try {
        fragment = render::create_shader_module(device, shader_dir / "item_preview.frag.spv");
        const VkPipelineShaderStageCreateInfo stages[] = {
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vertex, "main", nullptr},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fragment, "main", nullptr},
        };
        VkPipelineVertexInputStateCreateInfo vertices{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        viewport.viewportCount = viewport.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.cullMode = VK_CULL_MODE_NONE;
        raster.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState color{};
        color.colorWriteMask = 0xf;
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount = 1;
        blend.pAttachments = &color;
        const VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamic.dynamicStateCount = 2;
        dynamic.pDynamicStates = states;
        VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachmentFormats = &kOutFormat;
        VkGraphicsPipelineCreateInfo pipeline{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        pipeline.pNext = &rendering;
        pipeline.stageCount = 2;
        pipeline.pStages = stages;
        pipeline.pVertexInputState = &vertices;
        pipeline.pInputAssemblyState = &assembly;
        pipeline.pViewportState = &viewport;
        pipeline.pRasterizationState = &raster;
        pipeline.pMultisampleState = &samples;
        pipeline.pColorBlendState = &blend;
        pipeline.pDynamicState = &dynamic;
        pipeline.layout = resolve_layout_;
        render::vk_check(render::make_pipeline(device, vk_.pipeline_cache(), pipeline, &resolve_pipeline_, "item_preview_view"),
                         "preview resolve pipeline");
    } catch (...) {
        if (fragment) vkDestroyShaderModule(device, fragment, nullptr);
        vkDestroyShaderModule(device, vertex, nullptr);
        throw;
    }
    vkDestroyShaderModule(device, fragment, nullptr);
    vkDestroyShaderModule(device, vertex, nullptr);
}

void VulkanPreviewTargets::destroy_resolve() {
    const VkDevice device = vk_.device();
    if (resolve_pipeline_) vkDestroyPipeline(device, resolve_pipeline_, nullptr);
    if (resolve_layout_) vkDestroyPipelineLayout(device, resolve_layout_, nullptr);
    if (resolve_pool_) vkDestroyDescriptorPool(device, resolve_pool_, nullptr);
    if (resolve_set_layout_) vkDestroyDescriptorSetLayout(device, resolve_set_layout_, nullptr);
    if (sampler_) vkDestroySampler(device, sampler_, nullptr);
    sampler_ = VK_NULL_HANDLE;
    resolve_pipeline_ = VK_NULL_HANDLE;
    resolve_layout_ = VK_NULL_HANDLE;
    resolve_pool_ = VK_NULL_HANDLE;
    resolve_set_layout_ = VK_NULL_HANDLE;
}

void VulkanPreviewTargets::destroy_images(Target& t) {
    VkDevice d = vk_.device();
    VmaAllocator a = vk_.allocator();
    auto drop = [&](VkImage& image, VmaAllocation& alloc, VkImageView& view) {
        if (view) vkDestroyImageView(d, view, nullptr);
        if (image) vmaDestroyImage(a, image, alloc);
        image = VK_NULL_HANDLE;
        alloc = VK_NULL_HANDLE;
        view = VK_NULL_HANDLE;
    };
    drop(t.msaa, t.msaa_alloc, t.msaa_view);
    drop(t.resolve, t.resolve_alloc, t.resolve_view);
    drop(t.depth, t.depth_alloc, t.depth_view);
    if (t.out_attachment_view) vkDestroyImageView(d, t.out_attachment_view, nullptr);
    t.out_attachment_view = VK_NULL_HANDLE;
    drop(t.out, t.out_alloc, t.out_view);
    t.width = t.height = 0;
    t.drawn = false;
}

void VulkanPreviewTargets::create_target_images(Target& t, int width, int height) {
    VmaAllocator a = vk_.allocator();
    VkDevice d = vk_.device();
    const VkSampleCountFlagBits samples = vk_.scene_samples();
    if (samples != VK_SAMPLE_COUNT_1_BIT) {
        t.msaa = make_image(a, vk_.scene_format(), VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, samples, width, height, t.msaa_alloc);
        t.msaa_view = render::create_image_view(d, t.msaa, vk_.scene_format(), VK_IMAGE_ASPECT_COLOR_BIT, 1);
    }
    t.resolve = make_image(a, vk_.scene_format(), VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                           VK_SAMPLE_COUNT_1_BIT, width, height, t.resolve_alloc);
    t.resolve_view = render::create_image_view(d, t.resolve, vk_.scene_format(), VK_IMAGE_ASPECT_COLOR_BIT, 1);
    t.depth = make_image(a, vk_.depth_format(), VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, samples, width, height,
                         t.depth_alloc);
    t.depth_view = render::create_image_view(d, t.depth, vk_.depth_format(), VK_IMAGE_ASPECT_DEPTH_BIT, 1);
    t.out = make_image(a, kOutFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_SAMPLE_COUNT_1_BIT,
                       width, height, t.out_alloc, VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT);
    t.out_view = render::create_image_view(d, t.out, kOutViewFormat, VK_IMAGE_ASPECT_COLOR_BIT, 1);
    t.out_attachment_view = render::create_image_view(d, t.out, kOutFormat, VK_IMAGE_ASPECT_COLOR_BIT, 1);
    const VkDescriptorImageInfo source{sampler_, t.resolve_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet resolve_write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    resolve_write.dstSet = t.resolve_set;
    resolve_write.descriptorCount = 1;
    resolve_write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    resolve_write.pImageInfo = &source;
    vkUpdateDescriptorSets(d, 1, &resolve_write, 0, nullptr);
    t.width = width;
    t.height = height;
}

void VulkanPreviewTargets::begin_target(VkCommandBuffer cmd, const Target& t) {
    const int width = t.width, height = t.height;
    using render::image_barrier;
    const bool msaa = t.msaa != VK_NULL_HANDLE;
    if (msaa)
        image_barrier(cmd, t.msaa, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE,
                      VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    image_barrier(cmd, t.resolve, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    image_barrier(cmd, t.depth, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE,
                  VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                  VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);

    const VkExtent2D extent{static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height)};
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.clearValue.color = {{0.0f, 0.0f, 0.0f, 0.0f}}; // the window shows through
    if (msaa) {
        color.imageView = t.msaa_view;
        color.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
        color.resolveImageView = t.resolve_view;
        color.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    } else {
        color.imageView = t.resolve_view;
    }
    VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    depth.imageView = t.depth_view;
    depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depth.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depth.clearValue.depthStencil = {0.0f, 0}; // reverse Z
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = {{0, 0}, extent};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &color;
    rendering.pDepthAttachment = &depth;
    vkCmdBeginRendering(cmd, &rendering);
    VkViewport vp{0.0f, static_cast<float>(height), static_cast<float>(width), -static_cast<float>(height), 0.0f, 1.0f};
    VkRect2D scissor{{0, 0}, extent};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
}

void VulkanPreviewTargets::resolve_target(VkCommandBuffer cmd, Target& t) {
    using render::image_barrier;
    vkCmdEndRendering(cmd);

    image_barrier(cmd, t.resolve, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
    image_barrier(cmd, t.out, VK_IMAGE_ASPECT_COLOR_BIT,
                  t.drawn ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  t.drawn ? VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_2_NONE,
                  t.drawn ? VK_ACCESS_2_SHADER_READ_BIT : VK_ACCESS_2_NONE,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    // Unpremultiply before sRGB encoding: ImGui applies straight alpha when it draws this texture into the window.
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = t.out_attachment_view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = {{0, 0}, {static_cast<std::uint32_t>(t.width), static_cast<std::uint32_t>(t.height)}};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &color;
    vkCmdBeginRendering(cmd, &rendering);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, resolve_pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, resolve_layout_, 0, 1, &t.resolve_set, 0, nullptr);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRendering(cmd);
    image_barrier(cmd, t.out, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                  VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
    t.drawn = true;
}

} // namespace
} // namespace hailstone::app

namespace hailstone::ui {

std::unique_ptr<app::ItemPreviewTargets> make_preview_targets(render::VkContext& vk,
                                                            const std::filesystem::path& shader_dir) {
    return std::make_unique<app::VulkanPreviewTargets>(vk, shader_dir);
}

} // namespace hailstone::ui
