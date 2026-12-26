#include "render/sky_renderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <numbers>
#include <stdexcept>
#include <unordered_map>

#include <glm/gtc/matrix_transform.hpp>

#include "assets/sky.h"
#include "assets/texture.h"
#include "assets/texture_overrides.h"
#include "core/game_dir.h"
#include "core/gpu_memory.h"
#include "core/log.h"
#include "core/profile.h"
#include "render/horizon.h"
#include "render/sky_lut.h"
#include "render/vk_util.h"

namespace hailstone::render {

namespace {

struct GpuVertex {
    glm::vec3 position;
    glm::vec2 uv;
    std::uint32_t entry; // sky colour table entry, 0..17
};

// Matches the push_constant block in sky.vert / sky.frag.
struct PushConstants {
    glm::mat4 view_proj;
    glm::vec4 tint;
    glm::vec2 uv_offset;
    std::uint32_t texture;
    std::uint32_t use_table;
    glm::vec4 haze; // SkyFrame::horizon_haze; a 0 for the sun and moon
    glm::vec4 light{0.0f}; // a > 0: the colour (linear) is scaled by rgb (SkyFrame::cloud_light); a 2..3: keyed
                           // clouds, the fraction the storm
};

// shaders/atmosphere.vert / .frag's push constants, in the same range.
struct AtmospherePush {
    glm::mat4 inverse_view_proj; // clip to the sky's directions (view rotation only)
    glm::vec4 to_sun;            // w: haze in the air (1 normal, more for the desert)
    glm::vec4 params;            // x: seconds, y: the stars' turn (radians, with the sun's path), z: storm, w: flash
    glm::vec4 haze;              // SkyFrame::horizon_haze, a: 0 off, else 1 + SkyFrame::aurora
    glm::vec4 to_moon;           // SkyFrame::to_moon, w: SkyFrame::blood_moon
};
static_assert(sizeof(AtmospherePush) <= sizeof(PushConstants));
static_assert(sizeof(PushConstants) <= 128);

struct ColorBlock {
    glm::vec4 colors[assets::kSkyColors];
    glm::vec4 activity{0.0f}; // flock bearing, storm bearing, visible storm strength
    glm::vec4 eye{0.0f}; // relative to the skyline centre in inner radii, w: visibility
};
// atmosphere.frag reads the skyline immediately after the colour table and eye.
constexpr auto kSkyBufferSize = sizeof(ColorBlock) + sizeof(HorizonSkyline::samples);
static_assert(sizeof(ColorBlock) == 20 * 16 && kSkyBufferSize <= 16384);


struct SkyModules {
    VkDevice device;
    VkShaderModule vs{}, fs{};
    ~SkyModules() {
        for (VkShaderModule m : {vs, fs})
            if (m) vkDestroyShaderModule(device, m, nullptr);
    }
};

} // namespace

// The set layout is identical for all skies. The scene colour and depth formats are fixed for the device.
struct SkyResources {
    SkyResources(VkContext& context, const std::filesystem::path& shaders)
        : vk(context), shader_dir(shaders), samples(context.scene_samples()), motion(context.scene_motion()) {}
    ~SkyResources() {
        for (VkPipeline p : pipelines)
            if (p) vkDestroyPipeline(vk.device(), p, nullptr);
        if (march) vkDestroyPipeline(vk.device(), march, nullptr);
        if (layout) vkDestroyPipelineLayout(vk.device(), layout, nullptr);
    }
    VkContext& vk;
    std::filesystem::path shader_dir;
    VkSampleCountFlagBits samples;
    bool motion;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipelines[4]{}; // opaque, alpha blended, additive, atmosphere
    VkPipeline march = VK_NULL_HANDLE; // the atmosphere without its table, made when first needed
    std::unique_ptr<SkyLut> table;
    bool table_failed = false;
    std::unique_ptr<CloudRenderer> clouds;
};

SkyRenderer::SkyRenderer(VkContext& vk, const assets::Sky& sky, const std::filesystem::path& shader_dir,
                         const GameDir* game, std::string_view zone, Cache* cache)
    : SkyRenderer(vk) {
    const core::profile::GpuMemoryScope memory(core::profile::GpuMemory::Sky);
    const core::profile::Zone timed("sky");
    vk_.check_device("SkyRenderer construction");
    index_ = sky.index;
    shader_dir_ = shader_dir;
    std::vector<GpuVertex> vertices;
    std::vector<std::uint32_t> indices;

    UploadBatch upload(vk_);
    {
        assets::Image white;
        white.width = white.height = 1;
        white.mips.push_back(std::vector<std::byte>(4, std::byte{0xff}));
        textures_.push_back(upload.immutable_texture(white));
        // No volumetric clouds: nothing of their light, all of the sky behind (shaders/atmosphere.frag).
        assets::Image clear;
        clear.width = clear.height = 1;
        clear.mips.push_back({std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0xff}});
        clear_clouds_ = upload.texture(clear);
    }
    std::unordered_map<std::string, std::uint32_t> slots;
    auto slot_for = [&](const assets::Material& m) -> std::uint32_t {
        if (m.frames.empty()) return 0;
        const std::string& name = m.frames.front();
        bool masked = m.blend == assets::BlendMode::Masked;
        std::string key = name + (masked ? "#m" : "");
        if (auto it = slots.find(key); it != slots.end()) return it->second;
        std::uint32_t slot = 0;
        std::string error;
        std::optional<assets::Image> image;
        image = assets::decode_game_texture(name, sky.read_file(name),
                                            {.palette_index0_transparent = masked, .wld_bmp_rows = true,
                                             .reads_alpha = m.blend != assets::BlendMode::Opaque},
                                            &error);
        if (image && textures_.size() < kMaxTextures) {
            slot = static_cast<std::uint32_t>(textures_.size());
            textures_.push_back(upload.immutable_texture(*image, TextureUse::Color));
        } else {
            log::warn("sky texture {}: {}", name, image ? "too many textures" : error);
        }
        slots.emplace(std::move(key), slot);
        return slot;
    };

    auto add = [&](const assets::Mesh& mesh, const std::vector<std::uint8_t>* entries, Kind kind) {
        auto base = static_cast<std::uint32_t>(vertices.size());
        for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
            const auto& v = mesh.vertices[i];
            std::uint32_t entry = entries && i < entries->size() ? (*entries)[i] : 16u;
            vertices.push_back({v.position, v.uv, entry});
        }
        for (const auto& part : mesh.parts) {
            if (part.material >= mesh.materials.size()) continue;
            const auto& m = mesh.materials[part.material];
            if (m.blend == assets::BlendMode::Invisible) continue;
            Draw d;
            d.kind = kind;
            d.first_index = static_cast<std::uint32_t>(indices.size());
            for (std::uint32_t i = 0; i < part.index_count; ++i) {
                std::uint32_t index = mesh.indices[part.first_index + i];
                if (index < mesh.vertices.size()) indices.push_back(base + index);
            }
            d.index_count = static_cast<std::uint32_t>(indices.size()) - d.first_index;
            d.texture = slot_for(m);
            // RoF2 itself draws the procedural CSky and never loads sky.s3d. For these
            // classic layers the DLL's legacy render-method table
            // (CRender::InitLegacyRenderMethodTable @0x1009aa40, read by
            // CMaterial::ResolveTransparency @0x100138d0) gives 0x8000000d opaque and
            // 0x8000000f translucent at alpha 0x80. Other methods keep the layer rule:
            // the sun and moon add light, clouds blend by their method.
            switch (m.raw_render_method) {
            case 0x8000000du: d.pipeline = 0; break;
            case 0x8000000fu: d.pipeline = 1; d.opacity = 128.0f / 255.0f; break;
            default:
                switch (kind) {
                case Kind::Dome: d.pipeline = 0; break;
                case Kind::Bodies: d.pipeline = 2; break;
                case Kind::Clouds:
                    switch (m.blend) {
                    case assets::BlendMode::Additive: d.pipeline = 2; break;
                    case assets::BlendMode::Transparent25: d.pipeline = 1; d.opacity = 0.25f; break;
                    case assets::BlendMode::Transparent75: d.pipeline = 1; d.opacity = 0.75f; break;
                    default: d.pipeline = 1; d.opacity = 0.5f; break;
                    }
                    break;
                }
                break;
            }
            log::debug("sky {} layer {}: render method {:#x} -> pipeline {}", sky.index, static_cast<int>(kind),
                       m.raw_render_method, d.pipeline);
            if (d.index_count) draws_.push_back(d);
        }
    };
    if (sky.dome) add(sky.dome->mesh, &sky.dome->color_entry, Kind::Dome);
    if (sky.bodies) add(*sky.bodies, nullptr, Kind::Bodies);
    if (sky.clouds) add(sky.clouds->mesh, &sky.clouds->color_entry, Kind::Clouds);

    // The procedural sky's cloud patches (Resources/Sky/Cloud-<Texture>.dds).
    if (game) {
        std::uint32_t seed = 1; // MSVC rand(): seed * 214013 + 2531011, bits 16..30
        auto rand = [seed]() mutable {
            seed = seed * 214013u + 2531011u;
            return static_cast<int>((seed >> 16) & 0x7fff);
        };
        for (auto& def : assets::load_zone_clouds(*game, zone)) {
            std::uint32_t slot = 0;
            std::string file = "Resources/Sky/Cloud-" + def.texture + ".dds";
            if (auto data = game->read(file))
                if (auto image = assets::decode_texture(*data); image && textures_.size() < kMaxTextures) {
                    slot = static_cast<std::uint32_t>(textures_.size());
                    textures_.push_back(upload.immutable_texture(*image, TextureUse::Color));
                }
            if (slot == 0) {
                log::warn("sky cloud texture {} not loaded", file);
                continue;
            }
            Clouds c{game::CloudLayer(def, rand), slot};
            c.layer.fill();
            clouds_.push_back(std::move(c));
        }
        if (!clouds_.empty()) log::info("sky: {} cloud layers for {}", clouds_.size(), zone);
    }

    if (vertices.empty() || indices.empty()) throw std::runtime_error("sky has no drawable layers");
    vertex_buffer_ = upload.buffer(std::as_bytes(std::span(vertices)), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    index_buffer_ = upload.buffer(std::as_bytes(std::span(indices)), VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    upload.submit();
    vk_.check_device("SkyRenderer upload");

    for (std::size_t i = 0; i < colors_.size(); ++i) {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = kSkyBufferSize;
        bi.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        VmaAllocationCreateInfo ai{};
        ai.usage = VMA_MEMORY_USAGE_AUTO;
        ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo out{};
        vk_check(vmaCreateBuffer(vk_.allocator(), &bi, &ai, &colors_[i].buffer, &colors_[i].allocation, &out),
                 "create sky colour buffer");
        colors_[i].size = bi.size;
        colors_mapped_[i] = out.pMappedData;
    }

    for (std::size_t i = 0; i < cloud_vertices_.size() && !clouds_.empty(); ++i) {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = sizeof(GpuVertex) * kMaxCloudVertices;
        bi.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
        VmaAllocationCreateInfo ai{};
        ai.usage = VMA_MEMORY_USAGE_AUTO;
        ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo out{};
        vk_check(vmaCreateBuffer(vk_.allocator(), &bi, &ai, &cloud_vertices_[i].buffer, &cloud_vertices_[i].allocation,
                                 &out),
                 "create cloud vertex buffer");
        cloud_vertices_[i].size = bi.size;
        cloud_mapped_[i] = out.pMappedData;
    }

    create_descriptors();
    if (cache && cache->use_count() == 1 && &(*cache)->vk == &vk && (*cache)->shader_dir == shader_dir &&
        (*cache)->samples == vk.scene_samples() && (*cache)->motion == vk.scene_motion()) {
        resources_ = *cache;
        if (resources_->clouds) resources_->clouds->reset_history();
    } else {
        resources_ = std::make_shared<SkyResources>(vk, shader_dir);
        create_pipelines(shader_dir);
        if (cache) *cache = resources_;
    }
    log::info("sky {}: {} draws, {} triangles, {} textures", index_, draws_.size(), indices.size() / 3,
              textures_.size());
}

SkyRenderer::~SkyRenderer() {
    VkDevice d = vk_.device();
    vk_.wait_idle();
    if (pool_) vkDestroyDescriptorPool(d, pool_, nullptr);
    if (set_layout_) vkDestroyDescriptorSetLayout(d, set_layout_, nullptr);
    if (sampler_) vkDestroySampler(d, sampler_, nullptr);
    for (auto& t : textures_) t.destroy(d, vk_.allocator());
    clear_clouds_.destroy(d, vk_.allocator());
    for (auto& b : colors_) b.destroy(vk_.allocator());
    for (auto& b : cloud_vertices_) b.destroy(vk_.allocator());
    vertex_buffer_.destroy(vk_.allocator());
    index_buffer_.destroy(vk_.allocator());
}

void SkyRenderer::create_descriptors() {
    VkDevice d = vk_.device();
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = VK_FILTER_LINEAR;
    si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    si.maxLod = VK_LOD_CLAMP_NONE;
    VkSampler sampler;
    vk_check(vkCreateSampler(d, &si, nullptr, &sampler), "vkCreateSampler");
    sampler_ = sampler;

    VkDescriptorSetLayoutBinding bindings[5]{};
    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[0].descriptorCount = kMaxTextures;
    bindings[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[1].binding = 1;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    // The volumetric clouds (shaders/atmosphere.frag), written each frame (draw).
    bindings[2].binding = 2;
    bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[2].descriptorCount = 1;
    bindings[2].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    // The atmosphere's table (render/sky_lut.h), Rayleigh and Mie, written each frame like the clouds.
    for (std::uint32_t b = 3; b < 5; ++b)
        bindings[b] = {b, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 5;
    li.pBindings = bindings;
    VkDescriptorSetLayout set_layout;
    vk_check(vkCreateDescriptorSetLayout(d, &li, nullptr, &set_layout), "vkCreateDescriptorSetLayout");
    set_layout_ = set_layout;

    constexpr auto kSets = static_cast<std::uint32_t>(VkContext::kFramesInFlight);
    VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, (kMaxTextures + 3) * kSets},
                                     {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kSets}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = kSets;
    pi.poolSizeCount = 2;
    pi.pPoolSizes = sizes;
    VkDescriptorPool pool;
    vk_check(vkCreateDescriptorPool(d, &pi, nullptr, &pool), "vkCreateDescriptorPool");
    pool_ = pool;

    std::array<VkDescriptorSetLayout, VkContext::kFramesInFlight> layouts;
    layouts.fill(set_layout_);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = pool_;
    ai.descriptorSetCount = kSets;
    ai.pSetLayouts = layouts.data();
    vk_check(vkAllocateDescriptorSets(d, &ai, sets_.data()), "vkAllocateDescriptorSets");

    std::vector<VkDescriptorImageInfo> images;
    for (std::uint32_t i = 0; i < kMaxTextures; ++i) {
        const Texture& t = textures_[i < textures_.size() ? i : 0];
        images.push_back({sampler_, t.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
    }
    for (std::uint32_t s = 0; s < kSets; ++s) {
        VkDescriptorBufferInfo buffer{colors_[s].buffer, 0, kSkyBufferSize};
        VkDescriptorImageInfo clear{sampler_, clear_clouds_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet w[5]{};
        w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w[0].dstSet = sets_[s];
        w[0].dstBinding = 0;
        w[0].descriptorCount = kMaxTextures;
        w[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w[0].pImageInfo = images.data();
        w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w[1].dstSet = sets_[s];
        w[1].dstBinding = 1;
        w[1].descriptorCount = 1;
        w[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        w[1].pBufferInfo = &buffer;
        w[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w[2].dstSet = sets_[s];
        w[2].dstBinding = 2;
        w[2].descriptorCount = 1;
        w[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w[2].pImageInfo = &clear;
        for (std::uint32_t i = 3; i < 5; ++i) {
            w[i] = w[2];
            w[i].dstBinding = i;
        }
        vkUpdateDescriptorSets(d, 5, w, 0, nullptr);
    }
}

void SkyRenderer::create_pipelines(const std::filesystem::path& shader_dir) {
    VkDevice d = vk_.device();
    VkPushConstantRange pc{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PushConstants)};
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.setLayoutCount = 1;
    li.pSetLayouts = &set_layout_;
    li.pushConstantRangeCount = 1;
    li.pPushConstantRanges = &pc;
    VkPipelineLayout layout;
    vk_check(vkCreatePipelineLayout(d, &li, nullptr, &layout), "vkCreatePipelineLayout");
    resources_->layout = layout;

    SkyModules modules{d};
    modules.vs = create_shader_module(d, shader_dir / "sky.vert.spv");
    modules.fs = create_shader_module(d, shader_dir / "sky.frag.spv");
    VkVertexInputBindingDescription vb{0, sizeof(GpuVertex), VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attrs[] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(GpuVertex, position)},
        {1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(GpuVertex, uv)},
        {2, 0, VK_FORMAT_R32_UINT, offsetof(GpuVertex, entry)},
    };
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &vb;
    vi.vertexAttributeDescriptionCount = 3;
    vi.pVertexAttributeDescriptions = attrs;
    for (int pass = 0; pass < 3; ++pass)
        resources_->pipelines[pass] = make_sky_pipeline(modules.vs, modules.fs, vi, pass, nullptr);
    create_atmosphere_pipeline(false, resources_->pipelines[3]);
}

// The atmosphere's triangle: reading its table, or marching at each pixel (atmosphere.frag kMarch).
void SkyRenderer::create_atmosphere_pipeline(bool march, VkPipeline& out) {
    VkDevice d = vk_.device();
    SkyModules modules{d};
    modules.vs = create_shader_module(d, resources_->shader_dir / "atmosphere.vert.spv");
    modules.fs = create_shader_module(d, resources_->shader_dir / "atmosphere.frag.spv");
    const VkBool32 constant = march ? VK_TRUE : VK_FALSE;
    const VkSpecializationMapEntry entry{0, 0, sizeof(constant)};
    const VkSpecializationInfo spec{1, &entry, sizeof(constant), &constant};
    const VkPipelineVertexInputStateCreateInfo no_vertices{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    out = make_sky_pipeline(modules.vs, modules.fs, no_vertices, 0, &spec);
}

// `blend`: 0 opaque, 1 alpha blended, 2 additive.
VkPipeline SkyRenderer::make_sky_pipeline(VkShaderModule vertex, VkShaderModule fragment,
                                          const VkPipelineVertexInputStateCreateInfo& input, int blend,
                                          const VkSpecializationInfo* fragment_constants) {
    VkDevice d = vk_.device();
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT,
                 vertex, "main", nullptr};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT,
                 fragment, "main", fragment_constants};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE; // the original's sky pass disables culling
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = vk_.scene_samples();
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2;
    ds.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo ri = vk_.scene_rendering();
    // Reverse Z: every sky vertex is pinned to the clear depth (0). Test each sample,
    // without writing it, so the whole sky stack can follow opaque geometry.
    VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    dss.depthTestEnable = VK_TRUE;
    dss.depthWriteEnable = VK_FALSE;
    dss.depthCompareOp = VK_COMPARE_OP_EQUAL;

    VkPipelineColorBlendAttachmentState ba{};
    ba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                        VK_COLOR_COMPONENT_A_BIT;
    if (blend == 1) {
        ba.blendEnable = VK_TRUE;
        ba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        ba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        ba.colorBlendOp = VK_BLEND_OP_ADD;
        ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        ba.alphaBlendOp = VK_BLEND_OP_ADD;
    } else if (blend == 2) {
        ba.blendEnable = VK_TRUE;
        ba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        ba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        ba.colorBlendOp = VK_BLEND_OP_ADD;
        ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        ba.alphaBlendOp = VK_BLEND_OP_ADD;
    }
    const SceneBlends blends = vk_.scene_blends(ba, SceneOutput::Nothing);
    const VkPipelineColorBlendStateCreateInfo cb = blends.info();

    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.pNext = &ri;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &ia;
    info.pViewportState = &vp;
    info.pRasterizationState = &rs;
    info.pMultisampleState = &ms;
    info.pDepthStencilState = &dss;
    info.pColorBlendState = &cb;
    info.pDynamicState = &ds;
    info.layout = resources_->layout;
    VkPipeline pipeline;
    vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &pipeline, "sky"), "vkCreateGraphicsPipelines");
    return pipeline;
}

VkDescriptorImageInfo SkyRenderer::cloud_shade() const {
    if (!volumetric_ready_ || !vk_.scene_options().quality.atmosphere) return {};
    return resources_->clouds->shade();
}

void SkyRenderer::reset_cloud_history() {
    if (resources_->clouds) resources_->clouds->reset_history();
}

void SkyRenderer::prepare(const FrameInfo& frame, const glm::mat4& projection, const glm::mat4& view,
                          const SkyFrame& sky, bool clouds_after_depth) {
    table_ready_ = false;
    volumetric_ready_ = false;
    pending_clouds_.reset();
    if (!(sky.atmosphere && has_atmosphere())) return;
    prepare_table(frame, sky);
    if (!sky.volumetric_clouds || volumetric_failed_) return;
    CloudFrame c;
    c.sky_view_proj = projection * glm::mat4(glm::mat3(view));
    c.cover = cloud_cover(index_, sky.storm);
    c.to_light = sky.to_light;
    c.light = sky.light;
    c.ambient = sky.sky_light;
    c.storm = sky.storm;
    c.seconds = sky.real_seconds;
    // Waiting for this frame's depth splits the scene, which has a GPU with tile memory store and load the whole screen:
    // there the last frame's tells where the world hides the sky. Not under a parallel projection (the isometric
    // camera), whose march finds no history to carry over.
    if (vk_.draws_tile_part(tile_part::kClouds) && projection[3][3] == 0.0f) {
        const auto last = vk_.last_scene_depth(frame);
        record_clouds(frame, c, last ? CloudRenderer::DepthOf::LastFrame : CloudRenderer::DepthOf::None,
                      last.value_or(VkDescriptorImageInfo{}));
    } else if (clouds_after_depth && (!resources_->clouds || resources_->clouds->wants_mask(frame.frame_slot))) {
        pending_clouds_ = c;
    } else {
        record_clouds(frame, c, CloudRenderer::DepthOf::None, {});
    }
}

void SkyRenderer::march_clouds(const FrameInfo& frame, VkDescriptorImageInfo depth) {
    if (!pending_clouds_) return;
    vk_.gpu_pass(frame, "sky prepare (clouds)");
    record_clouds(frame, *pending_clouds_, CloudRenderer::DepthOf::ThisFrame, depth);
    vk_.gpu_mark(frame, "sky prepare (clouds)");
    pending_clouds_.reset();
}

void SkyRenderer::record_clouds(const FrameInfo& frame, const CloudFrame& clouds, CloudRenderer::DepthOf of,
                                const VkDescriptorImageInfo& depth) {
    try {
        if (!resources_->clouds) resources_->clouds = std::make_unique<CloudRenderer>(vk_, shader_dir_);
        if (vk_.device_lost()) return;
        resources_->clouds->record(frame, clouds, of, depth);
        volumetric_ready_ = true;
    } catch (const DeviceLost&) {
        throw;
    } catch (const std::exception& e) {
        // Construction and a later resize can both fail. The sky can still use the painted layer.
        log::warn("volumetric clouds: {}", e.what());
        volumetric_failed_ = true;
        resources_->clouds.reset();
    }
}

void SkyRenderer::prepare_table(const FrameInfo& frame, const SkyFrame& sky) {
    if (!sky.march && !resources_->table_failed) {
        try {
            if (!resources_->table) resources_->table = std::make_unique<SkyLut>(vk_, shader_dir_);
            if (vk_.device_lost()) return;
            resources_->table->record(frame.cmd, sky.to_sun, mie_scale());
            table_ready_ = true;
            return;
        } catch (const DeviceLost&) {
            throw;
        } catch (const std::exception& e) {
            log::warn("sky table: {}; the sky is marched at each pixel", e.what());
            resources_->table_failed = true;
            resources_->table.reset();
        }
    }
    // Made here rather than in draw, which records the frame's rendering.
    if (!resources_->march) create_atmosphere_pipeline(true, resources_->march);
}

void SkyRenderer::draw(const FrameInfo& frame, const glm::mat4& projection, const glm::mat4& view,
                       const SkyFrame& sky) {
    if (draws_.empty()) return;
    // The volumetric clouds this frame, or none (the clear image): the frame slot's set is not in use now.
    const bool volumetric = volumetric_ready_ && sky.atmosphere && has_atmosphere();
    const bool table = table_ready_ && !sky.march;
    {
        const VkDescriptorImageInfo clear{sampler_, clear_clouds_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const VkDescriptorImageInfo images[3] = {
            volumetric ? VkDescriptorImageInfo{resources_->clouds->sampler(), resources_->clouds->view(),
                                               VK_IMAGE_LAYOUT_GENERAL}
                       : clear,
            table ? resources_->table->rayleigh() : clear,
            table ? resources_->table->mie() : clear};
        VkWriteDescriptorSet w[3]{};
        for (std::uint32_t b = 0; b < 3; ++b) {
            w[b] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w[b].dstSet = sets_[frame.frame_slot];
            w[b].dstBinding = 2 + b;
            w[b].descriptorCount = 1;
            w[b].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            w[b].pImageInfo = &images[b];
        }
        vkUpdateDescriptorSets(vk_.device(), 3, w, 0, nullptr);
    }
    table_ready_ = false;
    volumetric_ready_ = false;
    float level = assets::sky_level(sky.hour);
    ColorBlock block{};
    for (int e = 0; e < assets::kSkyColors; ++e) block.colors[e] = glm::vec4(assets::sky_color(level, e), 1.0f);
    auto* mapped = static_cast<std::byte*>(colors_mapped_[frame.frame_slot]);
    if (sky.skyline && sky.atmosphere && has_atmosphere()) {
        const auto& rings = *sky.skyline;
        const float visibility = horizon_visibility(rings, sky.eye, sky.haze_length, sky.storm);
        const float cycle = static_cast<float>(std::fmod(sky.real_seconds, 1024.0)) * (2.0f * std::numbers::pi_v<float> / 1024.0f);
        const float bearing = cycle * 8.0f;
        block.activity = {std::cos(bearing), std::sin(bearing), 0.28f * std::sin(cycle * 3.0f),
                          sky.storm * horizon_visibility(rings, sky.eye, sky.haze_length, 0.0f)};
        if (visibility > 0.0f) {
            block.eye = glm::vec4((sky.eye - rings.center) / rings.radius, visibility);
            std::memcpy(mapped + sizeof(block), rings.samples.data(), sizeof(rings.samples));
        }
    }
    std::memcpy(mapped, &block, sizeof(block));
    vk_check(vmaFlushAllocation(vk_.allocator(), colors_[frame.frame_slot].allocation, 0, VK_WHOLE_SIZE), "flush sky buffer");

    VkCommandBuffer cmd = frame.cmd;
    VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertex_buffer_.buffer, &offset);
    vkCmdBindIndexBuffer(cmd, index_buffer_.buffer, 0, VK_INDEX_TYPE_UINT32);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, resources_->layout, 0, 1, &sets_[frame.frame_slot], 0, nullptr);

    glm::mat4 rotation = glm::mat4(glm::mat3(view)); // camera at the centre of the sky
    glm::mat4 sky_vp = projection * rotation;
    // The sun and moon ride the day-cycle sweep (assets::sky_sweep_heading):
    // a turn is 512 and heading 0 is noon. The skeleton's rest pose has the
    // moon overhead and the sun below, so the rest pose is midnight (heading
    // 256). They turn about the north-south axis (world +X is north, heading
    // 0) so that the sun rises in the east (-Y) at 6:00 and sets in the west
    // at 18:00. The original's orientation is not traced (docs/unknowns.md).
    float heading = assets::sky_sweep_heading(sky.hour) + 256.0f;
    glm::mat4 bodies = glm::rotate(glm::mat4(1.0f), -heading * 2.0f * std::numbers::pi_v<float> / 512.0f,
                                   glm::vec3(1.0f, 0.0f, 0.0f));

    // The modern mode's atmosphere in place of the dome.
    const bool atmosphere = sky.atmosphere && has_atmosphere();
    if (atmosphere) {
        AtmospherePush ap{};
        ap.inverse_view_proj = glm::inverse(sky_vp);
        ap.to_sun = glm::vec4(sky.to_sun, mie_scale());
        ap.params = glm::vec4(static_cast<float>(std::fmod(sky.real_seconds, 1024.0)),
                              -heading * 2.0f * std::numbers::pi_v<float> / 512.0f, sky.storm, sky.flash);
        ap.haze = sky.horizon_haze;
        if (ap.haze.a > 0.0f) ap.haze.a = 1.0f + std::clamp(sky.aurora, 0.0f, 1.0f); // shaders/atmosphere.frag
        ap.to_moon = glm::vec4(sky.to_moon, sky.blood_moon);
        if (!table && !resources_->march) {
            if (vk_.device_lost()) return;
            log::warn("sky: drawn without prepare; marched at each pixel");
            create_atmosphere_pipeline(true, resources_->march);
        }
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, table ? resources_->pipelines[3] : resources_->march);
        vkCmdPushConstants(cmd, resources_->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(ap), &ap);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    }
    int bound = -1;
    // The dome mirrored under the horizon first, for a zone floating in the sky: the real one is drawn over it.
    if (sky.mirror_below && !atmosphere) {
        const glm::mat4 mirrored = sky_vp * glm::scale(glm::mat4(1.0f), glm::vec3(1.0f, 1.0f, -1.0f));
        for (const auto& d : draws_) {
            if (d.kind == Kind::Bodies) continue;
            if (d.pipeline != bound) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, resources_->pipelines[d.pipeline]);
                bound = d.pipeline;
            }
            PushConstants pc{};
            pc.view_proj = mirrored;
            pc.tint = glm::vec4(glm::vec3(1.0f), d.opacity);
            pc.texture = d.texture;
            pc.use_table = 1u;
            pc.haze = sky.horizon_haze;
            vkCmdPushConstants(cmd, resources_->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
            vkCmdDrawIndexed(cmd, d.index_count, 1, d.first_index, 0, 0);
        }
    }
    for (const auto& d : draws_) {
        // The atmosphere has its own sun and moon (shaders/atmosphere.frag) in place of the dome and the sprites.
        if (atmosphere && (d.kind == Kind::Dome || d.kind == Kind::Bodies)) continue;
        // The volumetric clouds stand in for the painted layer.
        if (volumetric && d.kind == Kind::Clouds) continue;
        // Over the atmosphere the cloud layer blends, its clouds keyed out of its painted sky.
        int pipeline = atmosphere && d.kind == Kind::Clouds ? 1 : d.pipeline;
        if (pipeline != bound) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, resources_->pipelines[pipeline]);
            bound = pipeline;
        }
        PushConstants pc{};
        pc.view_proj = d.kind == Kind::Bodies ? sky_vp * bodies : sky_vp;
        // The modern mode (haze given) lights the sun and moon past white, so they bloom.
        float glow = d.kind == Kind::Bodies && sky.horizon_haze.a > 0.0f ? 4.0f : 1.0f;
        pc.tint = glm::vec4(glm::vec3(glow), d.opacity);
        pc.texture = d.texture;
        pc.use_table = d.kind == Kind::Bodies ? 0u : 1u;
        if (atmosphere && d.kind == Kind::Clouds) {
            pc.use_table = 0u;
            pc.tint.a = 1.0f;
            pc.light = glm::vec4(sky.cloud_light, 2.0f + std::clamp(sky.storm, 0.0f, 0.99f));
        }
        if (d.kind != Kind::Bodies) pc.haze = sky.horizon_haze;
        // No UV scroll: RoF2's sky layers do not scroll (its clouds are the
        // moving patches below).
        vkCmdPushConstants(cmd, resources_->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
        vkCmdDrawIndexed(cmd, d.index_count, 1, d.first_index, 0, 0);
    }
    // ...and for the weather.ini patches; their motion is still kept up, so they are in place if the option goes off.
    draw_clouds(cmd, frame.frame_slot, sky_vp, sky, atmosphere, volumetric);
}

void SkyRenderer::draw_clouds(VkCommandBuffer cmd, std::uint32_t slot, const glm::mat4& sky_vp, const SkyFrame& sky,
                              bool atmosphere, bool hidden) {
    if (clouds_.empty()) return;
    // dt_ms = the tick delta x TimeScale 1.0; 1 on the first frame and when 0.
    double dt = last_seconds_ < 0.0 ? 0.001 : sky.real_seconds - last_seconds_;
    last_seconds_ = sky.real_seconds;
    float dt_ms = static_cast<float>(dt * 1000.0) * time_scale_;
    if (dt_ms <= 0.0f) dt_ms = 1.0f;
    for (auto& c : clouds_) c.layer.update(dt_ms);
    if (hidden) return;

    // Geometry (not traced; docs/unknowns.md): a patch is a grid of
    // SubdivisionX x SubdivisionY quads on the unit sky sphere, centred where
    // the zenith turned by -angle about +Y points, moved off the orbit by its
    // Offset (radians about the orbit's tangent), Size the half extents in
    // radians, Rotation spinning it in place.
    auto* out = static_cast<GpuVertex*>(cloud_mapped_[slot]);
    std::uint32_t count = 0;
    struct Batch { std::uint32_t first, count, texture; float opacity; };
    std::vector<Batch> batches;
    for (const auto& c : clouds_) {
        const auto& def = c.layer.definition();
        int sx = std::clamp(def.subdivision_x, 1, 16), sy = std::clamp(def.subdivision_y, 1, 16);
        for (const auto& p : c.layer.patches()) {
            std::uint32_t need = static_cast<std::uint32_t>(sx * sy * 6);
            if (count + need > kMaxCloudVertices) break;
            glm::mat4 orbit = glm::rotate(glm::mat4(1.0f), -p.angle, glm::vec3(0, 1, 0));
            glm::vec3 centre = glm::vec3(orbit * glm::vec4(0, 0, 1, 0));
            glm::vec3 tangent = glm::vec3(orbit * glm::vec4(1, 0, 0, 0));
            glm::vec3 side(0, 1, 0);
            centre = glm::normalize(centre * std::cos(p.offset) + side * std::sin(p.offset));
            side = glm::normalize(glm::cross(centre, tangent));
            float cr = std::cos(p.rotation), sr = std::sin(p.rotation);
            glm::vec3 ax = tangent * cr + side * sr, ay = -tangent * sr + side * cr;
            auto at = [&](int i, int j) {
                float u = static_cast<float>(i) / static_cast<float>(sx), v = static_cast<float>(j) / static_cast<float>(sy);
                glm::vec3 d = centre + ax * ((u * 2.0f - 1.0f) * p.size_x) + ay * ((v * 2.0f - 1.0f) * p.size_y);
                return GpuVertex{glm::normalize(d), glm::vec2(u, v), 16u};
            };
            std::uint32_t first = count;
            for (int j = 0; j < sy; ++j)
                for (int i = 0; i < sx; ++i)
                    for (auto [di, dj] : {std::pair{0, 0}, {1, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 1}}) out[count++] = at(i + di, j + dj);
            batches.push_back({first, count - first, c.texture, game::CloudLayer::opacity(p)});
        }
    }
    if (batches.empty()) return;
    vk_check(vmaFlushAllocation(vk_.allocator(), cloud_vertices_[slot].allocation, 0, VK_WHOLE_SIZE), "flush sky buffer");
    VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &cloud_vertices_[slot].buffer, &offset);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, resources_->pipelines[1]);
    // The cloud colour sets (weather.ini ColorSet -> colour maps) are not
    // decoded: white, dimmed with the outdoor light.
    float light = outdoor_brightness(sky.hour);
    for (const auto& b : batches) {
        PushConstants pc{};
        pc.view_proj = sky_vp;
        pc.tint = glm::vec4(glm::vec3(atmosphere ? 1.0f : light), b.opacity);
        pc.texture = b.texture;
        pc.use_table = 0;
        pc.haze = sky.horizon_haze;
        if (atmosphere) pc.light = glm::vec4(sky.cloud_light, 1.0f);
        vkCmdPushConstants(cmd, resources_->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
        vkCmdDraw(cmd, b.count, 1, b.first, 0);
    }
}

} // namespace hailstone::render
