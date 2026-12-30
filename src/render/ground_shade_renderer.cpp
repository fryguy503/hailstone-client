#include "render/ground_shade_renderer.h"

#include <cstring>
#include <system_error>

#include "core/gpu_memory.h"
#include "core/log.h"
#include "render/pipeline_objects.h"
#include "render/vk_util.h"

namespace hailstone::render {

namespace {

// shaders/ground_shade_hull.glsl's kGroundShadeHullCorners: the prism's corners per character.
constexpr std::uint32_t kGroundShadeHullCorners = 84;

// ground_shade.vert's push block: ground_shade.frag's first two, then the AO image's size for the prism's margin.
struct Push {
    glm::vec4 projection;
    glm::vec4 up;
    glm::vec4 extent;
};

} // namespace

GroundShadeRenderer::GroundShadeRenderer(VkDevice device, VmaAllocator allocator, VkPipelineCache cache,
                                         VkDescriptorSetLayout depth_layout, const std::filesystem::path& shader_dir)
    : device_(device), allocator_(allocator) {
    const std::filesystem::path vertex = shader_dir / "ground_shade.vert.spv";
    const std::filesystem::path fragment = shader_dir / "ground_shade.frag.spv";
    std::error_code missing;
    if (!std::filesystem::exists(vertex, missing) || !std::filesystem::exists(fragment, missing)) {
        log::warn("ambient occlusion: no {}; no shade under characters", path_utf8(fragment));
        return;
    }
    const core::profile::GpuMemoryScope memory(core::profile::GpuMemory::Effects);
    for (std::size_t i = 0; i < buffers_.size(); ++i) {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = sizeof(GroundShadeInstance) * kGroundShadeMost;
        bi.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
        VmaAllocationCreateInfo aci{};
        aci.usage = VMA_MEMORY_USAGE_AUTO;
        aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo info{};
        vk_check(vmaCreateBuffer(allocator_, &bi, &aci, &buffers_[i].buffer, &buffers_[i].allocation, &info),
                 "create ground shade buffer");
        buffers_[i].size = bi.size;
        mapped_[i] = info.pMappedData;
    }

    VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.setLayoutCount = 1;
    li.pSetLayouts = &depth_layout;
    li.pushConstantRangeCount = 1;
    li.pPushConstantRanges = &range;
    vk_check(vkCreatePipelineLayout(device_, &li, nullptr, &layout_), "vkCreatePipelineLayout (ground shade)");

    const PipelineShader vs(device_, vertex);
    const PipelineShader fs(device_, fragment);
    VkPipelineShaderStageCreateInfo stages[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr},
    };
    VkVertexInputBindingDescription binding{0, sizeof(GroundShadeInstance), VK_VERTEX_INPUT_RATE_INSTANCE};
    VkVertexInputAttributeDescription attrs[] = {
        {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GroundShadeInstance, feet)},
        {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GroundShadeInstance, shape)},
    };
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &binding;
    vi.vertexAttributeDescriptionCount = 2;
    vi.pVertexAttributeDescriptions = attrs;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    // The corners run counter-clockwise seen from outside, which with the scene's flipped viewport is the
    // screen's counter-clockwise too: the faces toward the eye are front-facing and culling them keeps the faces
    // seen from inside, which still cover every pixel of the prism once when the eye is inside it.
    rs.cullMode = VK_CULL_MODE_FRONT_BIT;
    rs.frontFace = opposite(kEqFrontFace);
    rs.lineWidth = 1.0f;
    const VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, nullptr, 0,
                                                  VK_SAMPLE_COUNT_1_BIT};
    VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    // Multiplied into the image: overlapping shades darken as 1 - (1 - a)(1 - b).
    VkPipelineColorBlendAttachmentState ba{};
    ba.colorWriteMask = 0xf;
    ba.blendEnable = VK_TRUE;
    ba.srcColorBlendFactor = VK_BLEND_FACTOR_DST_COLOR;
    ba.dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
    ba.colorBlendOp = VK_BLEND_OP_ADD;
    ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    ba.alphaBlendOp = VK_BLEND_OP_ADD;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &ba;
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2;
    ds.pDynamicStates = dyn;
    const VkFormat format = kFormat;
    VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ri.colorAttachmentCount = 1;
    ri.pColorAttachmentFormats = &format;
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.pNext = &ri;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vi;
    info.pInputAssemblyState = &ia;
    info.pViewportState = &vp;
    info.pRasterizationState = &rs;
    info.pMultisampleState = &ms;
    info.pDepthStencilState = &dss;
    info.pColorBlendState = &cb;
    info.pDynamicState = &ds;
    info.layout = layout_;
    vk_check(make_pipeline(device_, cache, info, &pipeline_, "ground_shade"),
             "vkCreateGraphicsPipelines (ground shade)");
}

GroundShadeRenderer::~GroundShadeRenderer() {
    if (pipeline_) vkDestroyPipeline(device_, pipeline_, nullptr);
    if (layout_) vkDestroyPipelineLayout(device_, layout_, nullptr);
    for (auto& b : buffers_) b.destroy(allocator_);
}

void GroundShadeRenderer::set(const glm::mat4& view, std::span<const GroundShade> shades) {
    view_ = view;
    shades_.assign(shades.begin(), shades.end());
}

bool GroundShadeRenderer::prepare(float tan_half_x, float tan_half_y, float near_plane) {
    instances_.clear();
    if (pipeline_) ground_shade_instances({view_, tan_half_x, tan_half_y, near_plane}, shades_, instances_);
    shades_.clear();
    return !instances_.empty();
}

void GroundShadeRenderer::record(VkCommandBuffer cmd, const Frame& frame) {
    if (instances_.empty()) {
        image_barrier(cmd, frame.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                      VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        return;
    }
    const std::size_t bytes = instances_.size() * sizeof(GroundShadeInstance);
    std::memcpy(mapped_[frame.slot], instances_.data(), bytes);
    vk_check(vmaFlushAllocation(allocator_, buffers_[frame.slot].allocation, 0, bytes), "flush ground shades");
    image_barrier(cmd, frame.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    VkRenderingAttachmentInfo target{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    target.imageView = frame.image_view;
    target.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    target.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    target.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    target.clearValue.color = {{1.0f, 1.0f, 1.0f, 1.0f}};
    VkRenderingInfo r{VK_STRUCTURE_TYPE_RENDERING_INFO};
    r.renderArea = {{0, 0}, frame.extent};
    r.layerCount = 1;
    r.colorAttachmentCount = 1;
    r.pColorAttachments = &target;
    vkCmdBeginRendering(cmd, &r);
    // Flipped, as the scene is drawn: clip +y is the top row.
    VkViewport viewport{0.0f, static_cast<float>(frame.extent.height), static_cast<float>(frame.extent.width),
                        -static_cast<float>(frame.extent.height), 0.0f, 1.0f};
    VkRect2D scissor{{0, 0}, frame.extent};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    // The world's up in the view: the view matrix turns (0, 0, 1) into its third column.
    const Push push{glm::vec4(frame.tan_half_x, frame.tan_half_y, frame.depth_x, frame.depth_y),
                    glm::vec4(glm::vec3(view_[2]), frame.half_mode),
                    glm::vec4(static_cast<float>(frame.extent.width), static_cast<float>(frame.extent.height), 0.0f,
                              0.0f)};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &frame.depth_set, 0, nullptr);
    const VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &buffers_[frame.slot].buffer, &offset);
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    vkCmdDraw(cmd, kGroundShadeHullCorners, static_cast<std::uint32_t>(instances_.size()), 0, 0);
    vkCmdEndRendering(cmd);
    image_barrier(cmd, frame.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
}

} // namespace hailstone::render
