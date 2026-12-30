#include "render/flora_renderer.h"

#include <algorithm>
#include <chrono>
#include <span>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <limits>
#include <optional>
#include <stdexcept>

#include "assets/texture.h"
#include "assets/texture_overrides.h"
#include "assets/zone.h"
#include "assets/zone_flora.h"
#include "core/frame_sections.h"
#include "core/gpu_memory.h"
#include "core/log.h"
#include "core/profile.h"
#include "render/lawn_cull_pass.h"
#include "render/lighting_plus.h"
#include "render/scene_lighting.h"
#include "render/vk_util.h"
#include "render/scene_shader.h"

namespace hailstone::render {

namespace {

constexpr VkShaderStageFlags kPushStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

using Push = FloraPush; // flora_selection.h
using GpuPlant = FloraPlant;

} // namespace

namespace {

constexpr std::uint32_t kSets = VkContext::kFramesInFlight;

VkShaderModule load_shader(VkDevice device, const std::filesystem::path& path) {
    return create_shader_module(device, path);
}

} // namespace

void FloraRenderer::set_reach(float reach) { selection_.set_reach(reach); }

void FloraRenderer::set_density(LawnDensity density) { selection_.set_density(density); }

void FloraRenderer::set_pushers(std::span<const glm::vec4> pushers) { selection_.set_pushers(pushers); }

FloraRenderer::FloraRenderer(VkContext& vk, const assets::Zone& zone, const std::filesystem::path& shader_dir)
    : FloraRenderer(vk, zone) {
    const core::profile::GpuMemoryScope memory(core::profile::GpuMemory::Plants);
    vk_.check_device("FloraRenderer construction");
    VkDevice d = vk_.device();
    max_textures_ = std::min(kMaxTextures, vk_.caps().max_sampled_images);
    {
        UploadBatch upload(vk_);
        assets::Image white;
        white.width = white.height = 1;
        white.mips.push_back(std::vector<std::byte>(4, std::byte{0xff}));
        textures_.push_back(upload.immutable_texture(white));
        // Each definition's texture, once per name (FloraSelection::texture_slots).
        selection_.set_definition_slots(FloraSelection::texture_slots(zone_, max_textures_, [&](const assets::Image& image) {
            textures_.push_back(upload.immutable_texture(image, TextureUse::Color));
        }));
        corners_ = upload.buffer(std::as_bytes(lawn_tuft_corners()), VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        upload.submit();
        vk_.check_device("FloraRenderer upload");
    }
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = VK_FILTER_LINEAR;
    si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.maxLod = VK_LOD_CLAMP_NONE;
    vk_check(vkCreateSampler(d, &si, nullptr, &sampler_), "vkCreateSampler (flora)");

    // 0 the lighting (render/scene_lighting.h), 1 the frame's FloraFrame, 2 the textures; per frame in flight.
    VkDescriptorSetLayoutBinding bindings[3]{};
    for (std::uint32_t k = 0; k < 2; ++k) {
        bindings[k].binding = k;
        bindings[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[k].descriptorCount = 1;
        bindings[k].stageFlags = kPushStages;
    }
    bindings[2].binding = 2;
    bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[2].descriptorCount = max_textures_;
    bindings[2].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorBindingFlags flags[3] = {0, 0, VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | vk_.texture_array_binding_flags()};
    VkDescriptorSetLayoutBindingFlagsCreateInfo bf{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    bf.bindingCount = 3;
    bf.pBindingFlags = flags;
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.pNext = &bf;
    li.flags = vk_.texture_array_layout_flags();
    li.bindingCount = 3;
    li.pBindings = bindings;
    vk_check(vkCreateDescriptorSetLayout(d, &li, nullptr, &set_layout_), "vkCreateDescriptorSetLayout (flora)");
    VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 * kSets},
                                     {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, max_textures_ * kSets}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.flags = vk_.texture_array_pool_flags();
    pi.maxSets = kSets;
    pi.poolSizeCount = 2;
    pi.pPoolSizes = sizes;
    vk_check(vkCreateDescriptorPool(d, &pi, nullptr, &pool_), "vkCreateDescriptorPool (flora)");
    lighting_buffers_ = std::make_unique<FrameBuffers>(vk_, sizeof(SceneLighting), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    frame_buffers_ = std::make_unique<FrameBuffers>(vk_, sizeof(FloraFrame), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    std::vector<VkDescriptorImageInfo> infos;
    for (const auto& t : textures_) infos.push_back({sampler_, t.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
    for (std::uint32_t i = 0; i < kSets; ++i) {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = pool_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &set_layout_;
        vk_check(vkAllocateDescriptorSets(d, &ai, &sets_[i]), "vkAllocateDescriptorSets (flora)");
        VkDescriptorBufferInfo buffers[2] = {{lighting_buffers_->buffer(i), 0, VK_WHOLE_SIZE},
                                             {frame_buffers_->buffer(i), 0, VK_WHOLE_SIZE}};
        VkWriteDescriptorSet w[3]{};
        for (std::uint32_t k = 0; k < 3; ++k) {
            w[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w[k].dstSet = sets_[i];
            w[k].dstBinding = k;
        }
        for (std::uint32_t k = 0; k < 2; ++k) {
            w[k].descriptorCount = 1;
            w[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w[k].pBufferInfo = &buffers[k];
        }
        w[2].descriptorCount = static_cast<std::uint32_t>(infos.size());
        w[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w[2].pImageInfo = infos.data();
        vkUpdateDescriptorSets(d, 3, w, 0, nullptr);
    }

    for (std::size_t i = 0; i < instances_.size(); ++i) {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = sizeof(GpuPlant) * kMaxPlants;
        bi.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT; // lawn_cull.comp reads it
        VmaAllocationCreateInfo aci{};
        aci.usage = VMA_MEMORY_USAGE_AUTO;
        aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo out{};
        vk_check(vmaCreateBuffer(vk_.allocator(), &bi, &aci, &instances_[i].buffer, &instances_[i].allocation, &out),
                 "create flora instance buffer");
        instances_[i].size = bi.size;
        mapped_[i] = out.pMappedData;
    }
    create_pipelines(shader_dir);
}

FloraRenderer::FloraRenderer(VkContext& vk, const assets::Zone& zone) : vk_(vk), zone_(zone), selection_(zone) {}

FloraRenderer::~FloraRenderer() {
    VkDevice d = vk_.device();
    vk_.wait_idle();
    if (pipeline_) vkDestroyPipeline(d, pipeline_, nullptr);
    if (lawn_pipeline_) vkDestroyPipeline(d, lawn_pipeline_, nullptr);
    if (lawn_cut_pipeline_) vkDestroyPipeline(d, lawn_cut_pipeline_, nullptr);
    if (layout_) vkDestroyPipelineLayout(d, layout_, nullptr);
    if (pool_) vkDestroyDescriptorPool(d, pool_, nullptr);
    if (set_layout_) vkDestroyDescriptorSetLayout(d, set_layout_, nullptr);
    if (sampler_) vkDestroySampler(d, sampler_, nullptr);
    for (auto& t : textures_) t.destroy(d, vk_.allocator());
    for (auto& b : instances_) b.destroy(vk_.allocator());
    corners_.destroy(vk_.allocator());
}

void FloraRenderer::set_distant(bool show) { selection_.set_distant(show); }

void FloraRenderer::set_loading(bool loading) { selection_.set_loading(loading); }

std::size_t FloraRenderer::close_waiting() const { return selection_.close_waiting(); }

void FloraRenderer::regrow(glm::vec2 lo, glm::vec2 hi) { selection_.regrow(lo, hi); }

void FloraRenderer::prepare(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera,
                            double seconds, const SceneLighting& lighting, bool modern, bool sections) {
    prepared_ = true;
    culled_ = false;
    prepared_frame_ = vk_.frames_begun();
    picked_ = {};
    draw_count_ = 0;
    stats_ = {};
    if (zone_.flora.empty() || !pipeline_) return;
    if (seconds_frame_ != vk_.frames_begun()) {
        // The last frame's clock, if this was drawn then; this frame's otherwise (no motion of its own).
        seconds_before_ = seconds_frame_ + 1 == vk_.frames_begun() ? seconds_ : seconds;
        seconds_ = seconds;
        seconds_frame_ = vk_.frames_begun();
    }
    auto* out = static_cast<GpuPlant*>(mapped_[frame.frame_slot]);
    const bool materials = modern && vk_.scene_options().quality.materials;
    picked_ = selection_.select(view_proj, camera, materials, lawn_pipeline_ != VK_NULL_HANDLE,
                                std::span<GpuPlant>(out, kMaxPlants), sections);
    const std::uint32_t total = picked_.total;
    const bool same_eye = glm::vec3(lighting.camera) == camera;
    if (selection_.counting())
        stats_ = selection_.stats(picked_, same_eye, hides_covered() ? cull_->collect(frame) : rhi::FloraCounts{});
    if (total == 0) return;
    std::optional<core::frame_sections::Lap> lap;
    if (sections) lap.emplace("grass upload");
    vk_check(vmaFlushAllocation(vk_.allocator(), instances_[frame.frame_slot].allocation, 0, sizeof(GpuPlant) * total),
             "flush flora instances");
    lighting_buffers_->write(frame.frame_slot, &lighting, sizeof(SceneLighting));
    const FloraFrame ff = selection_.frame(lighting, modern, materials ? static_cast<std::uint32_t>(vk_.scene_samples()) : 0u);
    frame_buffers_->write(frame.frame_slot, &ff, sizeof(ff));
    static_assert(rhi::Flora::kMaxDraws >= 1 + kLawnStepCount);
    if (picked_.plants) {
        draws_[draw_count_] = {};
        draws_[draw_count_].vertices = 12;
        draws_[draw_count_++].count = picked_.plants;
    }
    for (std::size_t k = 0; k < kLawnStepCount; ++k) {
        if (!picked_.lawn_count[k]) continue;
        const LawnLod lod = selection_.lawn_draw_of(k, same_eye);
        const glm::vec4 push_lod = FloraSelection::lawn_push_lod(lod, selection_.blade_width());
        auto& d = draws_[draw_count_++];
        d = {};
        d.lawn = 1;
        d.vertices = lod.vertices();
        d.first = picked_.lawn_first[k];
        d.count = picked_.lawn_count[k];
        std::memcpy(d.lod, &push_lod, sizeof(d.lod));
        d.indexed = lod.shares_corners() ? 1u : 0u;
        d.wide = selection_.lawn_widest();
        d.number = static_cast<std::uint32_t>(k);
    }
    if (lap) lap->mark("grass upload");
}

void FloraRenderer::cull(const FrameInfo& frame, VkDescriptorImageInfo depth, const glm::mat4& view_proj) {
    culled_ = cull_due() && prepared_frame_ == vk_.frames_begun() &&
              cull_->record(frame, depth, view_proj, instances_[frame.frame_slot].buffer, picked_.total,
                            std::span(draws_).first(draw_count_));
}

std::uint32_t FloraRenderer::draw(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera,
                                  double seconds, const SceneLighting& lighting, bool modern, bool sections) {
    const core::profile::Zone zone("flora draw");
    if (!prepared_ || prepared_frame_ != vk_.frames_begun())
        prepare(frame, view_proj, camera, seconds, lighting, modern, sections);
    prepared_ = false; // a second draw in the frame (another view) chooses its own
    const std::uint32_t count = picked_.plants, total = picked_.total;
    if (total == 0) return 0;
    Push pc = selection_.push(view_proj, seconds, seconds_before_);
    std::optional<core::frame_sections::Lap> lap;
    if (sections) lap.emplace("grass draw");
    VulkanFrameDump& dump = vk_.frame_dump();
    if (dump.recording()) dump_draws(frame, pc, lighting, modern);
    VkCommandBuffer cmd = frame.cmd;
    VkDeviceSize offset = 0;
    VkDescriptorSet sets[2] = {sets_[frame.frame_slot], vk_.shadow_set()};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 2, sets, 0, nullptr);
    vkCmdBindVertexBuffers(cmd, 0, 1, &instances_[frame.frame_slot].buffer, &offset);
    if (count > 0) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
        vkCmdPushConstants(cmd, layout_, kPushStages, 0, sizeof(pc), &pc);
        const int counted = dump.recording() ? dump.begin_draw(cmd, "pictured plants") : -1;
        vkCmdDraw(cmd, 12, count, 0, 0);
        dump.end_draw(cmd, counted);
    }
    if (total > count) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                          lawn_needs_cut(lighting) ? lawn_cut_pipeline_ : lawn_pipeline_);
        vkCmdBindIndexBuffer(cmd, corners_.buffer, 0, VK_INDEX_TYPE_UINT16);
        for (std::uint32_t i = 0; i < draw_count_; ++i) {
            const auto& d = draws_[i];
            if (!d.lawn) continue;
            std::memcpy(&pc.lod, d.lod, sizeof(pc.lod));
            vkCmdPushConstants(cmd, layout_, kPushStages, 0, sizeof(pc), &pc);
            const int counted = dump.recording() ? dump.begin_draw(cmd, std::format("grass step {}", d.number)) : -1;
            if (culled_) cull_->draw(frame, i, d);
            else if (d.indexed) vkCmdDrawIndexed(cmd, d.vertices, d.count, 0, 0, d.first);
            else vkCmdDraw(cmd, d.vertices, d.count, 0, d.first);
            dump.end_draw(cmd, counted);
        }
    }
    if (lap) lap->mark("grass draw");
    return total;
}

void FloraRenderer::dump_draws(const FrameInfo& frame, const FloraPush& push, const SceneLighting& lighting, bool modern) {
    VulkanFrameDump& dump = vk_.frame_dump();
    const auto four = [](const glm::vec4& v) { return std::format("{} {} {} {}", v.x, v.y, v.z, v.w); };
    const FloraFrame ff = selection_.frame(lighting, modern, 0);
    std::string text = std::format("grass modern {} hidden test {} cut {} plants {} total {}\n", modern, culled_,
                                   lawn_needs_cut(lighting), picked_.plants, picked_.total);
    text += std::format("grass push time {} curve {} counts {}\n", four(push.time), four(push.curve), four(push.counts));
    for (int c = 0; c < 4; ++c) text += std::format("grass push view_proj {} {}\n", c, four(push.view_proj[c]));
    text += std::format("grass player {} pushers {}\n", four(ff.player), ff.params.x);
    text += std::format("grass wind {} detail {} camera {}", four(lighting.wind), four(lighting.detail), four(lighting.camera));
    // The instances as the GPU's buffer holds them. Slow to read back, and only here.
    const auto* plants = static_cast<const GpuPlant*>(mapped_[frame.frame_slot]);
    for (std::uint32_t i = 0; i < draw_count_; ++i) {
        const auto& d = draws_[i];
        constexpr float kNone = std::numeric_limits<float>::infinity();
        float nearest = kNone, farthest = 0.0f;
        glm::vec4 least(kNone), most(-kNone);
        std::uint32_t bad = 0, shares = 0;
        for (std::uint32_t k = d.first; k < d.first + d.count; ++k) {
            const GpuPlant p = plants[k];
            const float off = glm::distance(glm::vec3(p.position_turn), glm::vec3(ff.player));
            if (!std::isfinite(off + p.size.x + p.size.y + p.size.z + p.size.w)) {
                ++bad;
                continue;
            }
            nearest = std::min(nearest, off);
            farthest = std::max(farthest, off);
            least = glm::min(least, p.size);
            most = glm::max(most, p.size);
            if ((p.flags & 0xffu) != 0) ++shares;
        }
        text += std::format("\ngrass {} {} indexed {} vertices {} first {} count {} lod {} {} {} {} off {} to {} size {} to {} "
                            "with cover {} not finite {}",
                            d.lawn ? "step" : "plants", d.number, d.indexed, d.vertices, d.first, d.count, d.lod[0], d.lod[1],
                            d.lod[2], d.lod[3], nearest, farthest, four(least), four(most), shares, bad);
    }
    dump.line(text);
}

void FloraRenderer::create_pipelines(const std::filesystem::path& shader_dir) {
    VkDevice d = vk_.device();
    VkPushConstantRange range{kPushStages, 0, sizeof(Push)};
    VkDescriptorSetLayout set_layouts[2] = {set_layout_, vk_.shadow_set_layout()};
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.setLayoutCount = 2;
    li.pSetLayouts = set_layouts;
    li.pushConstantRangeCount = 1;
    li.pPushConstantRanges = &range;
    vk_check(vkCreatePipelineLayout(d, &li, nullptr, &layout_), "vkCreatePipelineLayout (flora)");
    pipeline_ = create_pipeline(scene_shader(vk_, shader_dir, "flora.vert.spv"),
                                scene_shader(vk_, shader_dir, "flora.frag.spv"));
    // The lawn only where the zone grows one (Hailstone's zone flora); without its shaders the lawn is left out.
    if (zone_.flora.grower) {
        try {
            const auto lawn = [&](VkBool32 cut) {
                return create_pipeline(scene_shader(vk_, shader_dir, "lawn.vert.spv"),
                                       scene_shader(vk_, shader_dir, "lawn.frag.spv"), &cut);
            };
            // The plain one last: it alone says whether there is a lawn.
            lawn_cut_pipeline_ = lawn(VK_TRUE);
            lawn_pipeline_ = lawn(VK_FALSE);
        } catch (const DeviceLost&) {
            throw;
        } catch (const std::exception& e) {
            log::warn("flora: no lawn: {}", e.what());
        }
#ifndef HAILSTONE_METAL_MODULE
        // Not where splitting the scene has a GPU with tile memory store and load the whole picture (Metal, phones).
        if (lawn_pipeline_ && !vk_.caps().tile_memory) {
            try {
                cull_ = std::make_unique<LawnCullPass>(vk_, shader_dir);
            } catch (const DeviceLost&) {
                throw;
            } catch (const std::exception& e) {
                log::warn("flora: hidden grass is drawn too: {}", e.what());
            }
        }
#endif
    }
}

VkPipeline FloraRenderer::create_pipeline(const std::filesystem::path& vert, const std::filesystem::path& frag,
                                          const VkBool32* cut) {
    VkDevice d = vk_.device();
    VkShaderModule vs = load_shader(d, vert);
    VkShaderModule fs = VK_NULL_HANDLE;
    try {
        fs = load_shader(d, frag);
    } catch (...) {
        vkDestroyShaderModule(d, vs, nullptr);
        throw;
    }
    VkPipelineShaderStageCreateInfo stages[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr},
    };
    const VkSpecializationMapEntry constant{0, 0, sizeof(VkBool32)};
    const VkSpecializationInfo specialization{1, &constant, sizeof(VkBool32), cut};
    if (cut) stages[1].pSpecializationInfo = &specialization;
    VkVertexInputBindingDescription binding{0, sizeof(GpuPlant), VK_VERTEX_INPUT_RATE_INSTANCE};
    VkVertexInputAttributeDescription attrs[] = {
        {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuPlant, position_turn)},
        {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuPlant, size)},
        {2, 0, VK_FORMAT_R32_UINT, offsetof(GpuPlant, color)},
        {3, 0, VK_FORMAT_R32_UINT, offsetof(GpuPlant, flags)},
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
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = vk_.scene_samples();
    VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    dss.depthTestEnable = VK_TRUE;
    dss.depthWriteEnable = VK_TRUE;
    dss.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL; // reverse Z
    VkPipelineColorBlendAttachmentState ba{};
    ba.colorWriteMask = 0xf;
    // The plants' own motion in the wind (shaders/motion.glsl).
    const SceneBlends blends = vk_.scene_blends(ba, SceneOutput::Motion);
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
    VkPipeline pipeline = VK_NULL_HANDLE;
    const VkResult r = make_pipeline(d, vk_.pipeline_cache(), info, &pipeline, "flora");
    vkDestroyShaderModule(d, vs, nullptr);
    vkDestroyShaderModule(d, fs, nullptr);
    vk_check(r, "vkCreateGraphicsPipelines (flora)");
    return pipeline;
}

} // namespace hailstone::render
