#include "render/particle_renderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <stdexcept>

#include "assets/texture.h"
#include "assets/texture_overrides.h"
#include "core/game_dir.h"
#include "core/gpu_memory.h"
#include "core/log.h"
#include "core/worker_pool.h"
#include "game/particles.h"
#include "render/culling.h"
#include "render/gpu_shared_cache.h"
#include "render/light_grid.h"
#include "render/scene_lighting.h"
#include "render/pipeline_objects.h"
#include "render/scene_shader.h"

namespace hailstone::render {

namespace {

// particle.vert / particle.frag's push block (render/particle_build.h ParticlePush).
constexpr VkShaderStageFlags kPushStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

} // namespace

ParticleRenderer::ParticleRenderer(VkContext& vk, const GameDir& game, const std::filesystem::path& shader_dir, bool scene)
    : ParticleRenderer(vk, game) {
    const core::profile::GpuMemoryScope memory(core::profile::GpuMemory::Effects);
    scene_ = scene;
    vk_.check_device("ParticleRenderer construction");
    VkDevice d = vk_.device();
    max_textures_ = std::min(kMaxTextures, vk_.caps().max_sampled_images);
    names_.set_max_slots(max_textures_);
    {
        UploadBatch upload(vk_);
        assets::Image white;
        white.width = white.height = 1;
        white.mips.push_back(std::vector<std::byte>(4, std::byte{0xff}));
        textures_.push_back(upload.immutable_texture(white));
        upload.submit();
        vk_.check_device("ParticleRenderer upload");
    }
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = VK_FILTER_LINEAR;
    si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.maxLod = VK_LOD_CLAMP_NONE;
    check_created(vkCreateSampler(d, &si, nullptr, &sampler_), sampler_, "vkCreateSampler");

    VkDescriptorSetLayoutBinding binding{};
    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    binding.descriptorCount = max_textures_;
    binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorBindingFlags flags = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | vk_.texture_array_binding_flags();
    VkDescriptorSetLayoutBindingFlagsCreateInfo bf{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    bf.bindingCount = 1;
    bf.pBindingFlags = &flags;
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.pNext = &bf;
    li.flags = vk_.texture_array_layout_flags();
    li.bindingCount = 1;
    li.pBindings = &binding;
    check_created(vkCreateDescriptorSetLayout(d, &li, nullptr, &set_layout_), set_layout_, "vkCreateDescriptorSetLayout (particles)");
    constexpr auto kSets = static_cast<std::uint32_t>(VkContext::kFramesInFlight);
    VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, max_textures_ * kSets};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.flags = vk_.texture_array_pool_flags();
    pi.maxSets = kSets;
    pi.poolSizeCount = 1;
    pi.pPoolSizes = &size;
    check_created(vkCreateDescriptorPool(d, &pi, nullptr, &pool_), pool_, "vkCreateDescriptorPool (particles)");
    std::array<VkDescriptorSetLayout, VkContext::kFramesInFlight> layouts;
    layouts.fill(set_layout_);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = pool_;
    ai.descriptorSetCount = kSets;
    ai.pSetLayouts = layouts.data();
    vk_check(vkAllocateDescriptorSets(d, &ai, sets_.data()), "vkAllocateDescriptorSets (particles)");

    create_pipelines(shader_dir);
}

ParticleRenderer::ParticleRenderer(VkContext& vk, const GameDir& game) : vk_(vk), names_(game) {}

ParticleRenderer::~ParticleRenderer() {
    VkDevice d = vk_.device();
    vk_.wait_idle();
    for (VkPipeline p : pipelines_)
        if (p) vkDestroyPipeline(d, p, nullptr);
    if (modern_pipeline_) vkDestroyPipeline(d, modern_pipeline_, nullptr);
    if (layout_) vkDestroyPipelineLayout(d, layout_, nullptr);
    if (pool_) vkDestroyDescriptorPool(d, pool_, nullptr);
    if (set_layout_) vkDestroyDescriptorSetLayout(d, set_layout_, nullptr);
    if (sampler_) vkDestroySampler(d, sampler_, nullptr);
    for (auto& t : textures_) t.destroy(d, vk_.allocator());
    for (auto& b : vertices_) b.destroy(vk_.allocator());
    for (auto& b : outgrown_) b.destroy(vk_.allocator());
}

void ParticleRenderer::set_texture_reader(TextureReader reader, bool any_thread) {
    // The same filename (including a cached miss) may resolve differently in the next zone.
    names_.set_reader(std::move(reader), any_thread);
    if (textures_.size() > 1) {
        std::vector<Texture> old(textures_.begin() + 1, textures_.end());
        vk_.retire([d = vk_.device(), allocator = vk_.allocator(), old = std::move(old)]() mutable {
            for (auto& texture : old) texture.destroy(d, allocator);
        });
        textures_.resize(1); // permanent white texture
        ++version_;
    }
}

std::optional<glm::vec3> ParticleRenderer::texture_color(const std::string& name) const {
    return names_.color(name);
}

void ParticleRenderer::prepare(const game::ParticleSystem& particles) {
    upload_textures();
    request_textures(particles);
}

void ParticleRenderer::request_textures(const game::ParticleSystem& particles) {
    // The shared cache takes finished levels only (UploadBatch::immutable_texture).
    const auto* cache = vk_.gpu_shared_cache();
    const bool gpu_mips = vk_.caps().srgb_mip_blit && !(cache && cache->active());
    names_.set_levels(gpu_mips ? ParticleLevels::GpuBuilds : ParticleLevels::All);
    names_.request(particles);
}

void ParticleRenderer::upload_textures() {
    const core::profile::GpuMemoryScope memory(core::profile::GpuMemory::Effects);
    // Main thread, outside a frame: the buffers draw() replaced can go once the card is done with them.
    for (Buffer& b : outgrown_) {
        Buffer old = b;
        vk_.retire([a = vk_.allocator(), old]() mutable { old.destroy(a); });
    }
    outgrown_.clear();
    std::optional<UploadBatch> upload;
    const bool finished = names_.install([&](std::uint32_t, const std::string&, LoadedParticleTexture& t) {
        if (!upload) upload.emplace(vk_);
        const TextureUse use = t.levels_final ? TextureUse::Data : TextureUse::Color;
        textures_.push_back(upload->immutable_texture(*t.image, use)); // at its slot: they come up in slot order
    });
    if (!finished) return;
    if (upload) upload->submit();
    ++version_;
}

ParticleVertex* ParticleRenderer::room(std::uint32_t slot, std::uint32_t vertices) {
    if (capacity_[slot] >= vertices) return static_cast<ParticleVertex*>(mapped_[slot]);
    const core::profile::GpuMemoryScope memory(core::profile::GpuMemory::Effects);
    const std::uint32_t grown = grown_particle_vertices(capacity_[slot], vertices);
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = sizeof(ParticleVertex) * grown;
    bi.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO;
    aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo out{};
    Buffer made;
    if (vmaCreateBuffer(vk_.allocator(), &bi, &aci, &made.buffer, &made.allocation, &out) != VK_SUCCESS) {
        if (!grow_failed_) {
            log::warn("particle vertex buffer of {} vertices could not be made; the stream is not drawn", grown);
            grow_failed_ = true;
        }
        return nullptr;
    }
    made.size = bi.size;
    // The old buffer goes on living until the card is done with it: upload_textures hands it to retire.
    if (capacity_[slot] > 0) outgrown_.push_back(vertices_[slot]);
    vertices_[slot] = made;
    mapped_[slot] = out.pMappedData;
    capacity_[slot] = grown;
    return static_cast<ParticleVertex*>(mapped_[slot]);
}

void ParticleRenderer::draw(const FrameInfo& frame, const glm::mat4& view_proj, const glm::mat4& view,
                            const game::ParticleSystem& particles, float glow, std::span<const std::uint8_t> hidden,
                            const SceneLighting* modern, bool zone_air, const SpellFill& spell_fill,
                            std::span<const NightGlow> glows) {
    const bool motes = scene_ && zone_air && modern && modern->detail.y > 0.5f &&
                       modern->haze.z < 1.5f && modern->weather.z < 0.1f;
    if (!scene_ || !modern) glows = {};
    if (!motes && glows.empty() && particles.emitters().empty()) return;
    if (!scene_) modern = nullptr; // a preview has no scene-depth copy for the soft-particle shader
    const std::uint32_t slot = frame.frame_slot;
    if (set_version_[slot] != version_) {
        std::vector<VkDescriptorImageInfo> infos;
        for (const auto& t : textures_) infos.push_back({sampler_, t.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = sets_[slot];
        w.dstBinding = 0;
        w.descriptorCount = static_cast<std::uint32_t>(infos.size());
        w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w.pImageInfo = infos.data();
        vkUpdateDescriptorSets(vk_.device(), 1, &w, 0, nullptr);
        set_version_[slot] = version_;
    }
    // The definitions' texture slots and flipbook grids, looked up once a frame rather than once a particle (the
    // builder asks on this thread, before its workers read them).
    names_.begin_looks(particles);
    auto look = [this](std::size_t definition) -> const ParticleDefinitionLook& { return names_.look(definition); };
    ParticleStreamScene scene;
    scene.view_proj = view_proj;
    scene.view = view;
    scene.glow = glow;
    scene.hidden = hidden;
    scene.modern = modern;
    scene.motes = motes;
    scene.glows = glows;
    scene.scene = scene_;
    scene.lamps = frame.particle_lamps;
    scene.spell_fill = spell_fill;
    std::vector<ParticleBatch>& batches = batches_;
    const std::uint32_t count =
        builder_.build(scene, particles, look, [&](std::uint32_t n) { return room(slot, n); }, batches);
    if (batches.empty()) return;
    // Only what was written this frame (within the buffer's capacity); a no-op on coherent memory.
    vk_check(vmaFlushAllocation(vk_.allocator(), vertices_[slot].allocation, 0,
                                static_cast<VkDeviceSize>(count) * sizeof(ParticleVertex)),
             "flush particle vertices");
    VkCommandBuffer cmd = frame.cmd;
    VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertices_[slot].buffer, &offset);
    // Set 1: the depth copy (modern only; the classic shader path does not read it).
    VkDescriptorSet sets[2] = {sets_[slot], vk_.shadow_set()};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 2, sets, 0, nullptr);
    const float mark_cover = modern && vk_.far_steady() ? kParticleMarkCover : 0.0f;
    ParticlePush pc{view_proj, modern ? modern->screen : glm::vec4(0.0f),
                    glm::vec4(modern ? 1.0f : 0.0f, scene_ ? 0.0f : 1.0f, modern ? modern->detail.y : 0.0f, mark_cover)};
    vkCmdPushConstants(cmd, layout_, kPushStages, 0, sizeof(pc), &pc);
    int bound = -2;
    for (const auto& b : batches) {
        if (b.pipeline != bound) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, b.pipeline < 0 ? modern_pipeline_ : pipelines_[b.pipeline]);
            bound = b.pipeline;
        }
        vkCmdDraw(cmd, b.count, 1, b.first, 0);
    }
}

void ParticleRenderer::create_pipelines(const std::filesystem::path& shader_dir) {
    VkDevice d = vk_.device();
    VkPushConstantRange pc{kPushStages, 0, sizeof(ParticlePush)};
    VkDescriptorSetLayout set_layouts[2] = {set_layout_, vk_.shadow_set_layout()};
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.setLayoutCount = 2;
    li.pSetLayouts = set_layouts;
    li.pushConstantRangeCount = 1;
    li.pPushConstantRanges = &pc;
    check_created(vkCreatePipelineLayout(d, &li, nullptr, &layout_), layout_, "vkCreatePipelineLayout (particles)");
    PipelineShader vs(d, shader_dir / "particle.vert.spv");
    PipelineShader fs(d, scene_shader(vk_, shader_dir, "particle.frag.spv", scene_));
    VkPipelineShaderStageCreateInfo stages[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr},
    };
    VkVertexInputBindingDescription binding{0, sizeof(ParticleVertex), VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attrs[] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(ParticleVertex, position)},
        {1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(ParticleVertex, uv)},
        {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(ParticleVertex, color)},
        {3, 0, VK_FORMAT_R32_UINT, offsetof(ParticleVertex, texture)},
        {4, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(ParticleVertex, shade)},
        {5, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(ParticleVertex, haze)},
    };
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &binding;
    vi.vertexAttributeDescriptionCount = 6;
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
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2;
    ds.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo ri = vk_.scene_rendering(scene_);
    // Variants 0..1 classic (1 additive); 2 the modern stream: premultiplied (an additive particle gives alpha 0, or
    // kParticleMarkCover with the calm distance on).
    // None writes depth.
    for (int variant = 0; variant < 3; ++variant) {
        const bool modern = variant == 2;
        VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        dss.depthTestEnable = VK_TRUE;
        dss.depthWriteEnable = VK_FALSE;
        dss.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;
        VkPipelineColorBlendAttachmentState ba{};
        ba.colorWriteMask = 0xf;
        ba.blendEnable = VK_TRUE;
        ba.srcColorBlendFactor = modern ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_SRC_ALPHA;
        ba.dstColorBlendFactor = (!modern && (variant & 1)) ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        ba.colorBlendOp = VK_BLEND_OP_ADD;
        // The scene's alpha is the AO's share (shaders/ao_share.glsl): alpha blended and premultiplied particles hide
        // that much of the AO behind them. Additive ones keep it: classic, its alpha is not what it covers; modern,
        // they share the one premultiplied pipeline with an alpha of 0, so they do not lower it (with the calm distance
        // on, by kParticleMarkCover alone, to take the mark). An offscreen preview
        // needs particle coverage in its transparent background so that ImGui composites the glow outside the item's
        // mesh too.
        ba.srcAlphaBlendFactor = scene_ ? VK_BLEND_FACTOR_ZERO : VK_BLEND_FACTOR_ONE;
        ba.dstAlphaBlendFactor = scene_ && variant == 1 ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        ba.alphaBlendOp = VK_BLEND_OP_ADD;
        const SceneBlends blends = vk_.scene_blends(ba, SceneOutput::Reactive, scene_);
        const VkPipelineColorBlendStateCreateInfo cb = blends.info();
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
        vk_check(make_pipeline(d, vk_.pipeline_cache(), info, modern ? &modern_pipeline_ : &pipelines_[variant], "particle"),
                 "vkCreateGraphicsPipelines (particles)");
    }
}

} // namespace hailstone::render
