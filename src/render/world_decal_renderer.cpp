#include "render/world_decal_renderer.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <stdexcept>

#include "core/gpu_memory.h"
#include "hailstone_world_geometry.h"
#include "render/vk_util.h"
#include "render/scene_shader.h"
#include "render/world_geometry_renderer.h"

namespace hailstone::render {

namespace {

struct Push {
    glm::mat4 view_projection;
    glm::mat4 inverse_view_projection;
};
static_assert(sizeof(Push) == 128);

struct GpuDecal {
    glm::vec4 bounds;
    glm::vec4 placement;
    glm::vec4 dimensions;
    glm::vec4 surface;
    glm::vec4 fill;
    glm::vec4 edge;
    glm::uvec2 style;
    float progress;
};

// The instance style values are also read in world_decal.frag.
static_assert(HAILSTONE_WORLD_DECAL_CIRCLE == 0 && HAILSTONE_WORLD_DECAL_DONUT == 1 &&
              HAILSTONE_WORLD_DECAL_CONE == 2 && HAILSTONE_WORLD_DECAL_BOX == 3 && HAILSTONE_WORLD_DECAL_CROSS == 4);
static_assert(HAILSTONE_WORLD_DECAL_FILL == 1 && HAILSTONE_WORLD_DECAL_OUTLINE == 2 &&
              HAILSTONE_WORLD_DECAL_STRIPED == 4);

struct ShaderModules {
    VkDevice device;
    VkShaderModule vertex = VK_NULL_HANDLE;
    VkShaderModule fragment = VK_NULL_HANDLE;
    ~ShaderModules() {
        if (fragment) vkDestroyShaderModule(device, fragment, nullptr);
        if (vertex) vkDestroyShaderModule(device, vertex, nullptr);
    }
};

std::optional<glm::vec4> screen_bounds(const HailstoneWorldDecal& decal, glm::vec2 forward,
                                      const glm::mat4& view_projection, VkExtent2D extent) {
    const glm::vec2 side(-forward.y, forward.x);
    glm::vec2 half_size(decal.radius);
    if (decal.shape >= HAILSTONE_WORLD_DECAL_BOX) {
        const glm::vec2 axes = glm::abs(forward) * decal.half_length + glm::abs(side) * decal.half_width;
        half_size = axes;
        if (decal.shape == HAILSTONE_WORLD_DECAL_CROSS)
            half_size = glm::max(axes, glm::abs(forward) * decal.half_width + glm::abs(side) * decal.half_length);
    }
    const glm::vec2 origin(decal.origin[0], decal.origin[1]);
    std::array<glm::vec4, 8> corners;
    for (std::size_t i = 0; i < corners.size(); ++i) {
        const glm::vec2 signs((i & 1u) ? 1.0f : -1.0f, (i & 2u) ? 1.0f : -1.0f);
        corners[i] = view_projection *
            glm::vec4(origin + half_size * signs, (i & 4u) ? decal.max_z : decal.min_z, 1.0f);
    }
    // Reversed depth still uses the usual [0, w] clip volume.
    const auto outside = [&](auto pred) { return std::ranges::all_of(corners, pred); };
    if (outside([](glm::vec4 p) { return p.x < -p.w; }) || outside([](glm::vec4 p) { return p.x > p.w; }) ||
        outside([](glm::vec4 p) { return p.y < -p.w; }) || outside([](glm::vec4 p) { return p.y > p.w; }) ||
        outside([](glm::vec4 p) { return p.z < 0.0f; }) || outside([](glm::vec4 p) { return p.z > p.w; }))
        return std::nullopt;
    // The camera plane crosses these bounds. A projected box made from only
    // its positive-W corners could cut away a visible part of the footprint.
    if (std::ranges::any_of(corners, [](glm::vec4 p) { return p.w <= 1e-4f; }))
        return glm::vec4(-1.0f, -1.0f, 1.0f, 1.0f);
    glm::vec2 low(1.0f), high(-1.0f);
    for (const auto& clip : corners) {
        const glm::vec2 ndc = glm::vec2(clip) / clip.w;
        low = glm::min(low, ndc);
        high = glm::max(high, ndc);
    }
    // Allow the analytic edge to taper over the neighboring pixel.
    const glm::vec2 padding = 4.0f / glm::vec2(extent.width, extent.height);
    return glm::vec4(glm::max(low - padding, glm::vec2(-1.0f)), glm::min(high + padding, glm::vec2(1.0f)));
}

} // namespace

WorldDecalRenderer::WorldDecalRenderer(VkContext& vk, const std::filesystem::path& shader_dir) : vk_(vk) {
    const core::profile::GpuMemoryScope memory(core::profile::GpuMemory::Effects);
    try {
        for (std::size_t i = 0; i < instances_.size(); ++i) {
            VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            info.size = sizeof(GpuDecal) * HAILSTONE_WORLD_MAX_DECALS;
            info.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
            VmaAllocationCreateInfo allocation{};
            allocation.usage = VMA_MEMORY_USAGE_AUTO;
            allocation.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                               VMA_ALLOCATION_CREATE_MAPPED_BIT;
            VmaAllocationInfo output{};
            vk_check(vmaCreateBuffer(vk_.allocator(), &info, &allocation, &instances_[i].buffer,
                                     &instances_[i].allocation, &output), "create world decal buffer");
            instances_[i].size = info.size;
            mapped_[i] = output.pMappedData;
            if (!mapped_[i]) throw std::runtime_error("world decal buffer is not mapped");
        }
        create_pipeline(shader_dir);
    } catch (...) {
        destroy();
        throw;
    }
}

WorldDecalRenderer::~WorldDecalRenderer() {
    vk_.wait_idle();
    destroy();
}

void WorldDecalRenderer::destroy() {
    if (pipeline_) vkDestroyPipeline(vk_.device(), pipeline_, nullptr);
    if (layout_) vkDestroyPipelineLayout(vk_.device(), layout_, nullptr);
    for (auto& buffer : instances_) buffer.destroy(vk_.allocator());
}

bool WorldDecalRenderer::draw(const FrameInfo& frame, const glm::mat4& view_projection,
                              const HailstoneWorldDecal& decal, std::size_t slot) {
    if (!pipeline_ || !frame.cmd || frame.frame_slot >= instances_.size() || !frame.extent.width ||
        !frame.extent.height || !vk_.frames_begun() || frame.frame_slot != vk_.next_frame_slot() ||
        slot >= HAILSTONE_WORLD_MAX_DECALS || !vk_.opaque_depth_snapshot_ready() ||
        !world_geometry_view_valid(view_projection)) return false;
    const auto forward = glm::normalize(glm::vec2(decal.forward[0], decal.forward[1]));
    const auto bounds = screen_bounds(decal, forward, view_projection, frame.extent);
    if (!bounds) return false;
    const float determinant = glm::determinant(view_projection);
    if (!std::isfinite(determinant) || determinant == 0.0f) return false;
    const Push push{view_projection, glm::inverse(view_projection)};
    if (!world_geometry_view_valid(push.inverse_view_projection)) return false;

    const GpuDecal instance{
        *bounds,
        {decal.origin[0], decal.origin[1], forward.x, forward.y},
        {decal.radius, decal.shape == HAILSTONE_WORLD_DECAL_CIRCLE ? 0.0f : decal.inner_radius,
         decal.half_length, decal.half_width},
        {decal.min_z, decal.max_z, decal.half_angle, decal.edge_width},
        {decal.fill[0], decal.fill[1], decal.fill[2], decal.fill[3]},
        {decal.edge[0], decal.edge[1], decal.edge[2], decal.edge[3]},
        {decal.shape, decal.flags},
        decal.progress,
    };
    const std::size_t offset = slot * sizeof(GpuDecal);
    std::memcpy(static_cast<std::byte*>(mapped_[frame.frame_slot]) + offset, &instance, sizeof(instance));
    const auto& buffer = instances_[frame.frame_slot];
    const VkResult flush = vmaFlushAllocation(vk_.allocator(), buffer.allocation, offset, sizeof(instance));
    if (flush == VK_ERROR_DEVICE_LOST) vk_check(flush, "flush world decal");
    if (flush != VK_SUCCESS) return false;

    vkCmdBindPipeline(frame.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    const VkDescriptorSet set = vk_.shadow_set();
    vkCmdBindDescriptorSets(frame.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 0, nullptr);
    constexpr VkDeviceSize base_offset = 0;
    vkCmdBindVertexBuffers(frame.cmd, 0, 1, &buffer.buffer, &base_offset);
    vkCmdPushConstants(frame.cmd, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    vkCmdDraw(frame.cmd, 6, 1, 0, static_cast<std::uint32_t>(slot));
    return true;
}

void WorldDecalRenderer::create_pipeline(const std::filesystem::path& shader_dir) {
    const VkDevice device = vk_.device();
    const VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
    const VkDescriptorSetLayout set_layout = vk_.shadow_set_layout();
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &set_layout;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &range;
    vk_check(vkCreatePipelineLayout(device, &layout, nullptr, &layout_), "vkCreatePipelineLayout (world decal)");

    ShaderModules modules{device};
    modules.vertex = create_shader_module(device, shader_dir / "world_decal.vert.spv");
    modules.fragment = create_shader_module(device, scene_shader(vk_, shader_dir, "world_decal.frag.spv"));
    const VkPipelineShaderStageCreateInfo stages[] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT,
         modules.vertex, "main", nullptr},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT,
         modules.fragment, "main", nullptr},
    };
    const VkVertexInputBindingDescription binding{0, sizeof(GpuDecal), VK_VERTEX_INPUT_RATE_INSTANCE};
    const VkVertexInputAttributeDescription attributes[] = {
        {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuDecal, bounds)},
        {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuDecal, placement)},
        {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuDecal, dimensions)},
        {3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuDecal, surface)},
        {4, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuDecal, fill)},
        {5, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuDecal, edge)},
        {6, 0, VK_FORMAT_R32G32_UINT, offsetof(GpuDecal, style)},
        {7, 0, VK_FORMAT_R32_SFLOAT, offsetof(GpuDecal, progress)},
    };
    VkPipelineVertexInputStateCreateInfo vertex{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vertex.vertexBindingDescriptionCount = 1;
    vertex.pVertexBindingDescriptions = &binding;
    vertex.vertexAttributeDescriptionCount = static_cast<std::uint32_t>(std::size(attributes));
    vertex.pVertexAttributeDescriptions = attributes;
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = vk_.scene_samples();
    // The fragment shader receives a copy of the opaque depth, leaving the
    // actual depth buffer available to later actor draws.
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState attachment{};
    attachment.colorWriteMask = 0xf;
    attachment.blendEnable = VK_TRUE;
    attachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    attachment.colorBlendOp = VK_BLEND_OP_ADD;
    attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    attachment.alphaBlendOp = VK_BLEND_OP_ADD;
    const SceneBlends blends = vk_.scene_blends(attachment, SceneOutput::Reactive);
    const VkPipelineColorBlendStateCreateInfo blend = blends.info();
    const VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = static_cast<std::uint32_t>(std::size(dynamic_states));
    dynamic.pDynamicStates = dynamic_states;
    VkPipelineRenderingCreateInfo rendering = vk_.scene_rendering();
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.pNext = &rendering;
    info.stageCount = static_cast<std::uint32_t>(std::size(stages));
    info.pStages = stages;
    info.pVertexInputState = &vertex;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = layout_;
    vk_check(make_pipeline(device, vk_.pipeline_cache(), info, &pipeline_, "world_decal"),
             "vkCreateGraphicsPipelines (world decal)");
}

} // namespace hailstone::render
