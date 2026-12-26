#include "render/fire_renderer.h"

#include <cmath>
#include <fstream>
#include <stdexcept>
#include <vector>

#include "core/gpu_memory.h"
#include "render/lighting_plus.h"
#include "render/scene_lighting.h"
#include "render/vk_util.h"
#include "render/scene_shader.h"

namespace hailstone::render {

namespace {

constexpr VkShaderStageFlags kPushStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

// fire.vert / fire.frag's push block.
struct Push {
    glm::mat4 view_proj;
    glm::vec4 camera_time; // xyz the camera, w seconds (wrapped)
    glm::vec4 screen;      // SceneLighting::screen: the depth terms, 1 / the target's size
    glm::vec4 haze;        // SceneLighting::haze, w: the glow scale
};
static_assert(sizeof(Push) <= 128);

// One flame as the vertex shader takes it, per instance.
struct GpuFire {
    glm::vec4 base_height; // xyz its foot, w its height
    glm::vec4 shape;       // x its width, y its seed, z its intensity
    glm::vec4 tint; // rgb the tint, w the recolour
};

VkShaderModule load_shader(VkDevice device, const std::filesystem::path& path) {
    return create_shader_module(device, path);
}

// The water mirror's target (ZoneRenderer::create_mirror) holds a quarter of the light, as zone_mirror.frag writes
// it, and zone.frag reads it back four times over.
constexpr VkFormat kMirrorFormat = VK_FORMAT_R8G8B8A8_UNORM;
constexpr float kMirrorScale = 0.25f;

} // namespace

FireRenderer::FireRenderer(VkContext& vk, const std::filesystem::path& shader_dir) : vk_(vk) {
    const core::profile::GpuMemoryScope memory(core::profile::GpuMemory::Effects);
    for (std::size_t i = 0; i < instances_.size(); ++i) {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = sizeof(GpuFire) * kMaxFires * 2;
        bi.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
        VmaAllocationCreateInfo aci{};
        aci.usage = VMA_MEMORY_USAGE_AUTO;
        aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo out{};
        vk_check(vmaCreateBuffer(vk_.allocator(), &bi, &aci, &instances_[i].buffer, &instances_[i].allocation, &out),
                 "create fire instance buffer");
        instances_[i].size = bi.size;
        mapped_[i] = out.pMappedData;
    }
    create_pipeline(shader_dir);
}

FireRenderer::~FireRenderer() {
    VkDevice d = vk_.device();
    vk_.wait_idle();
    if (pipeline_) vkDestroyPipeline(d, pipeline_, nullptr);
    if (mirror_pipeline_) vkDestroyPipeline(d, mirror_pipeline_, nullptr);
    if (layout_) vkDestroyPipelineLayout(d, layout_, nullptr);
    for (auto& b : instances_) b.destroy(vk_.allocator());
}

std::uint32_t FireRenderer::write_instances(const FrameInfo& frame, const glm::mat4& view_proj,
                                            const glm::vec3& camera, std::span<const FireSource> fires, float range,
                                            const float* mirror) {
    const std::size_t first = mirror ? kMaxFires : 0;
    auto* out = static_cast<GpuFire*>(mapped_[frame.frame_slot]) + first;
    std::uint32_t count = 0;
    for (const FireSource& f : fires) {
        if (count == kMaxFires) break;
        if (mirror && !fire_reflected(f, *mirror)) continue;
        if (!fire_in_view(f, view_proj, camera, range)) continue;
        out[count++] = GpuFire{glm::vec4(f.base, f.height), glm::vec4(f.width, f.seed, f.intensity, 0.0f),
                               glm::vec4(f.tint, f.recolor)};
    }
    if (count)
        vk_check(vmaFlushAllocation(vk_.allocator(), instances_[frame.frame_slot].allocation, sizeof(GpuFire) * first,
                                    sizeof(GpuFire) * count),
                 "flush fire instances");
    return count;
}

void FireRenderer::draw(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera, double seconds,
                        std::span<const FireSource> fires, const SceneLighting& lighting, float range, float glow) {
    if (fires.empty() || !pipeline_) return;
    const std::uint32_t count = write_instances(frame, view_proj, camera, fires, range, nullptr);
    if (count == 0) return;
    VkCommandBuffer cmd = frame.cmd;
    Push pc{view_proj, glm::vec4(camera, static_cast<float>(std::fmod(seconds, 4096.0))), lighting.screen,
            glm::vec4(glm::vec3(lighting.haze), glow)};
    VkDeviceSize offset = 0;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    VkDescriptorSet set = vk_.shadow_set();
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 0, nullptr);
    vkCmdBindVertexBuffers(cmd, 0, 1, &instances_[frame.frame_slot].buffer, &offset);
    vkCmdPushConstants(cmd, layout_, kPushStages, 0, sizeof(pc), &pc);
    vkCmdDraw(cmd, 6, count, 0, 0);
}

void FireRenderer::draw_reflection(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera,
                                   double seconds, std::span<const FireSource> fires, const SceneLighting& lighting,
                                   float height, float range, float glow) {
    if (fires.empty() || !mirror_pipeline_) return;
    // Seen from the eye under the water: fire.vert turns each quad towards it (the same way round as from the eye
    // above) and the haze is the reflected ray's.
    const glm::vec3 eye(water_reflection(height) * glm::vec4(camera, 1.0f));
    const std::uint32_t count = write_instances(frame, view_proj, camera, fires, range, &height);
    if (count == 0) return;
    VkCommandBuffer cmd = frame.cmd;
    Push pc{view_proj, glm::vec4(eye, static_cast<float>(std::fmod(seconds, 4096.0))),
            glm::vec4(height, 0.0f, 0.0f, 0.0f), glm::vec4(glm::vec3(lighting.haze), glow * kMirrorScale)};
    const VkDeviceSize offset = sizeof(GpuFire) * kMaxFires;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mirror_pipeline_);
    VkDescriptorSet set = vk_.shadow_set();
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 0, nullptr);
    vkCmdBindVertexBuffers(cmd, 0, 1, &instances_[frame.frame_slot].buffer, &offset);
    vkCmdPushConstants(cmd, layout_, kPushStages, 0, sizeof(pc), &pc);
    vkCmdDraw(cmd, 6, count, 0, 0);
}

void FireRenderer::create_pipeline(const std::filesystem::path& shader_dir) {
    VkDevice d = vk_.device();
    VkPushConstantRange range{kPushStages, 0, sizeof(Push)};
    VkDescriptorSetLayout set_layout = vk_.shadow_set_layout();
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.setLayoutCount = 1;
    li.pSetLayouts = &set_layout;
    li.pushConstantRangeCount = 1;
    li.pPushConstantRanges = &range;
    vk_check(vkCreatePipelineLayout(d, &li, nullptr, &layout_), "vkCreatePipelineLayout (fire)");
    VkShaderModule vs = load_shader(d, shader_dir / "fire.vert.spv");
    VkShaderModule fs = load_shader(d, scene_shader(vk_, shader_dir, "fire.frag.spv"));
    VkPipelineShaderStageCreateInfo stages[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr},
    };
    VkVertexInputBindingDescription binding{0, sizeof(GpuFire), VK_VERTEX_INPUT_RATE_INSTANCE};
    VkVertexInputAttributeDescription attrs[] = {
        {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuFire, base_height)},
        {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuFire, shape)},
        {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuFire, tint)},
    };
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &binding;
    vi.vertexAttributeDescriptionCount = 3;
    vi.pVertexAttributeDescriptions = attrs;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = vk_.scene_samples();
    VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    dss.depthTestEnable = VK_TRUE;
    dss.depthWriteEnable = VK_FALSE;
    dss.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL; // reverse Z
    // Light, added: the flame gives off what it shows (premultiplied by its own cover).
    VkPipelineColorBlendAttachmentState ba{};
    ba.colorWriteMask = 0xf;
    ba.blendEnable = VK_TRUE;
    ba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    ba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
    ba.colorBlendOp = VK_BLEND_OP_ADD;
    // The scene's alpha is the AO's share (shaders/ao_share.glsl): this draw's alpha hides that much of the AO behind it.
    ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    ba.alphaBlendOp = VK_BLEND_OP_ADD;
    const SceneBlends blends = vk_.scene_blends(ba, SceneOutput::Reactive);
    const VkPipelineColorBlendStateCreateInfo cb = blends.info();
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2;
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
    vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &pipeline_, "fire"),
             "vkCreateGraphicsPipelines (fire)");
    vkDestroyShaderModule(d, fs, nullptr);
    if (vk_.scene_options().quality.reflections) {
        // The water mirror's pass: one sample, its colour target alone (no motion or reactive outputs), its own depth,
        // the light added as in the scene, the mirror's cover (alpha) kept.
        fs = load_shader(d, shader_dir / "fire.frag.spv");
        stages[1].module = fs;
        const VkBool32 mirror = VK_TRUE;
        const VkSpecializationMapEntry entry{0, 0, sizeof(mirror)};
        const VkSpecializationInfo spec{1, &entry, sizeof(mirror), &mirror};
        stages[1].pSpecializationInfo = &spec;
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineRenderingCreateInfo mirror_ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        mirror_ri.colorAttachmentCount = 1;
        mirror_ri.pColorAttachmentFormats = &kMirrorFormat;
        mirror_ri.depthAttachmentFormat = vk_.depth_format();
        VkPipelineColorBlendStateCreateInfo mirror_cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        mirror_cb.attachmentCount = 1;
        ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE; // the mirror's cover, not the AO's share
        mirror_cb.pAttachments = &ba;
        info.pNext = &mirror_ri;
        info.pColorBlendState = &mirror_cb;
        vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &mirror_pipeline_, "fire mirror"),
                 "vkCreateGraphicsPipelines (fire mirror)");
        vkDestroyShaderModule(d, fs, nullptr);
    }
    vkDestroyShaderModule(d, vs, nullptr);
}

} // namespace hailstone::render
