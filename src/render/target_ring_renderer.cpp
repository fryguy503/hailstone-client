#include "render/target_ring_renderer.h"

#include <algorithm>
#include <cstddef>
#include <cstring>

#include "core/gpu_memory.h"
#include "render/vk_util.h"
#include "render/scene_shader.h"

namespace hailstone::render {

namespace {

constexpr VkShaderStageFlags kPushStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

// target_ring.vert / target_ring.frag's push block.
struct Push {
    glm::mat4 view_proj;
    glm::vec4 camera_msaa; // xyz the camera, w 1 with MSAA
    glm::vec4 screen;      // x, y the depth terms (render::set_screen), zw the texel size
    glm::vec4 haze;
    glm::vec4 forward;     // xyz the camera's forward, w 1 for the hidden pass
};
static_assert(sizeof(Push) <= 128);

// The ring as the shaders take it, one instance (render::ring_instance).
struct GpuRing {
    glm::vec4 feet;  // xyz the feet, w the radius
    glm::vec4 color; // linear-to-be display colour, alpha
    glm::vec4 shape; // x the half width, y spin + 8 * pattern, z the facing, w the height range round the feet
    glm::vec4 cues;  // x the pulse, y the sweep, z the x-ray, w the glow
};
static_assert(sizeof(GpuRing) == sizeof(rhi::Ring));

} // namespace

TargetRingRenderer::TargetRingRenderer(VkContext& vk, const std::filesystem::path& shader_dir) : TargetRingRenderer(vk) {
    const core::profile::GpuMemoryScope memory(core::profile::GpuMemory::Effects);
    for (std::size_t i = 0; i < instances_.size(); ++i) {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = sizeof(GpuRing) * TargetRingBatch::kCapacity;
        bi.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
        VmaAllocationCreateInfo aci{};
        aci.usage = VMA_MEMORY_USAGE_AUTO;
        aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo out{};
        vk_check(vmaCreateBuffer(vk_.allocator(), &bi, &aci, &instances_[i].buffer, &instances_[i].allocation, &out),
                 "create target ring buffer");
        instances_[i].size = bi.size;
        mapped_[i] = out.pMappedData;
    }
    create_pipeline(shader_dir);
}

TargetRingRenderer::~TargetRingRenderer() {
    VkDevice d = vk_.device();
    vk_.wait_idle();
    if (pipeline_) vkDestroyPipeline(d, pipeline_, nullptr);
    if (layout_) vkDestroyPipelineLayout(d, layout_, nullptr);
    for (auto& b : instances_) b.destroy(vk_.allocator());
}

void TargetRingRenderer::draw(const FrameInfo& frame, const TargetRingView& view, const TargetRingBatch& batch) {
    const auto rings = batch.view();
    if (!pipeline_ || rings.empty() || !vk_.opaque_depth_snapshot_ready()) return;
    auto* instances = static_cast<GpuRing*>(mapped_[frame.frame_slot]);
    bool xray = false;
    for (const auto& ring : rings) {
        xray |= ring.xray > 0.0f;
        const rhi::Ring packed = ring_instance(ring); // the same as the Direct3D 12 module's
        std::memcpy(instances++, &packed, sizeof(GpuRing));
    }
    vk_check(vmaFlushAllocation(vk_.allocator(), instances_[frame.frame_slot].allocation, 0, rings.size() * sizeof(GpuRing)),
             "flush target rings");
    const float range = std::max(view.far_plane - view.near_plane, 1e-3f);
    Push pc{view.view_proj,
            glm::vec4(view.camera, vk_.scene_samples() == VK_SAMPLE_COUNT_1_BIT ? 0.0f : 1.0f),
            glm::vec4(view.near_plane / range, view.far_plane * view.near_plane / range,
                      1.0f / static_cast<float>(std::max(frame.extent.width, 1u)),
                      1.0f / static_cast<float>(std::max(frame.extent.height, 1u))),
            view.haze, glm::vec4(view.forward, 0.0f)};
    VkCommandBuffer cmd = frame.cmd;
    VkDeviceSize offset = 0;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    VkDescriptorSet set = vk_.shadow_set();
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 0, nullptr);
    vkCmdBindVertexBuffers(cmd, 0, 1, &instances_[frame.frame_slot].buffer, &offset);
    const auto draw_pass = [&](VkCompareOp compare, float hidden) {
        pc.forward.w = hidden;
        vkCmdSetDepthCompareOp(cmd, compare);
        vkCmdPushConstants(cmd, layout_, kPushStages, 0, sizeof(pc), &pc);
        vkCmdDraw(cmd, 36, static_cast<std::uint32_t>(rings.size()), 0, 0);
    };
    // Reverse Z. Only the optional faint pass covers samples hidden by the live scene.
    draw_pass(VK_COMPARE_OP_GREATER_OR_EQUAL, 0.0f);
    if (xray) draw_pass(VK_COMPARE_OP_LESS, 1.0f);
}

void TargetRingRenderer::create_pipeline(const std::filesystem::path& shader_dir) {
    VkDevice d = vk_.device();
    VkPushConstantRange range{kPushStages, 0, sizeof(Push)};
    VkDescriptorSetLayout set_layout = vk_.shadow_set_layout();
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.setLayoutCount = 1;
    li.pSetLayouts = &set_layout;
    li.pushConstantRangeCount = 1;
    li.pPushConstantRanges = &range;
    VkPipelineLayout layout;
    vk_check(vkCreatePipelineLayout(d, &li, nullptr, &layout), "vkCreatePipelineLayout (target ring)");
    layout_ = layout;
    VkShaderModule vs = create_shader_module(d, shader_dir / "target_ring.vert.spv");
    VkShaderModule fs;
    try {
        fs = create_shader_module(d, scene_shader(vk_, shader_dir, "target_ring.frag.spv"));
    } catch (...) {
        vkDestroyShaderModule(d, vs, nullptr);
        throw;
    }
    VkPipelineShaderStageCreateInfo stages[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr},
    };
    VkVertexInputBindingDescription binding{0, sizeof(GpuRing), VK_VERTEX_INPUT_RATE_INSTANCE};
    VkVertexInputAttributeDescription attrs[] = {
        {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuRing, feet)},
        {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuRing, color)},
        {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuRing, shape)},
        {3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuRing, cues)},
    };
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &binding;
    vi.vertexAttributeDescriptionCount = 4;
    vi.pVertexAttributeDescriptions = attrs;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    // No culling: the fragment shader keeps the box's far faces (each pixel once, also with the
    // camera inside the box) and supplies the projected depth for the live depth test.
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = vk_.scene_samples();
    VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    dss.depthTestEnable = VK_TRUE;
    dss.depthWriteEnable = VK_FALSE;
    // Premultiplied alpha: the ring tints what it lies on, its core a little past 1 so the bloom finds it.
    VkPipelineColorBlendAttachmentState ba{};
    ba.colorWriteMask = 0xf;
    ba.blendEnable = VK_TRUE;
    ba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    ba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    ba.colorBlendOp = VK_BLEND_OP_ADD;
    // The scene's alpha is the AO's share (shaders/ao_share.glsl): this draw's alpha hides that much of the AO behind it.
    ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    ba.alphaBlendOp = VK_BLEND_OP_ADD;
    const SceneBlends blends = vk_.scene_blends(ba, SceneOutput::Reactive);
    const VkPipelineColorBlendStateCreateInfo cb = blends.info();
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 3;
    ds.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo ri = vk_.scene_rendering();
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
    VkPipeline pipeline;
    const VkResult result = make_pipeline(d, vk_.pipeline_cache(), info, &pipeline, "target_ring");
    vkDestroyShaderModule(d, vs, nullptr);
    vkDestroyShaderModule(d, fs, nullptr);
    vk_check(result, "vkCreateGraphicsPipelines (target ring)");
    pipeline_ = pipeline;
}

} // namespace hailstone::render
