#include "render/object_renderer.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <stdexcept>

#include "assets/mesh_tangents.h"
#include "assets/model.h"
#include "assets/zone_fires.h"
#include "assets/texture.h"
#include "assets/texture_overrides.h"
#include "core/log.h"
#include "core/worker_pool.h"
#include "game/view_distance.h"
#include "render/cover_map.h"
#include "render/culling.h"
#include "render/material_state.h"
#include "render/shadows.h"
#include "render/point_shadows.h"
#include "render/pipeline_objects.h"
#include "render/scene_shader.h"

namespace hailstone::render {

namespace {

struct GpuVertex {
    glm::vec3 position;
    glm::vec3 normal;
    glm::vec2 uv;
    std::uint32_t tangent = 0; // assets/mesh_tangents.h, packed (R8G8B8A8_SNORM); 0: none, the per-pixel frame
};

// Matches the push_constant block in object.vert / object.frag.
struct PushConstants {
    glm::mat4 view_proj;
    glm::vec4 fog_color;
    glm::vec4 fog; // start, end, alpha_ref, opacity
    glm::vec4 camera_pos; // w: classic brightness or the modern surface's shininess and gloss
    std::uint32_t texture;
    std::uint32_t instance;
    std::uint32_t maps; // a texture pack's normal map slot | roughness map slot << 16 (0 = none)
    std::uint32_t flags; // bit 0 unlit, bit 1 no fog, bits 2 and 3 placement preview, then ObjectSurface
};
static_assert(sizeof(PushConstants) <= 128);

std::string object_texture_key(const std::string& name, const MaterialState& state) {
    return name + (state.masked_texture ? "#m" : "") + (state.alpha_unused() ? "#o" : "");
}

} // namespace

// The frame thread owns the slot table and device. Workers get either a snapshot or their own reader, with
// shared archive ownership. Handles stay in insertion order even when visible models go first.
struct ObjectRenderer::PendingModel {
    struct Source {
        std::string name, key, normal_key, roughness_key;
        bool color = false, maps = false, masked = false, environment = false;
        TextureUse use = TextureUse::Color;
        std::optional<std::vector<std::byte>> bytes;
        std::optional<assets::Image> image, normal, roughness;
        std::string error;
        void decode(bool gpu_mips);
    };
    FileReader reader;
    ReloadMesh reload;
    std::optional<std::size_t> dependency;
    std::size_t decoded = 0, installed = 0;
    std::size_t index = 0, bytes = 0;
    assets::Mesh mesh;
    std::vector<Source> sources;
    std::vector<GpuVertex> vertices;
    BoundingSphere bounds;
    std::vector<assets::FlameBox> flames;
    std::atomic<bool> cancelled{false};
    core::WorkerPool::Task task;

    void build(bool gpu_mips);
    void decode_sources(bool gpu_mips);
    void forget_unfilled(std::unordered_map<std::string, std::uint32_t>& slots) const {
        // A file lookup or upload can fail after some keys were already reserved. Preserve successful
        // uploads, but let a later model request missing keys again. Rollback must not allocate.
        const auto erase = [&](const std::string& key) {
            auto it = slots.find(key);
            if (it != slots.end() && it->second == 0) slots.erase(it);
        };
        for (const auto& s : sources) {
            if (s.color) erase(s.key);
            if (s.maps) {
                erase(s.normal_key);
                erase(s.roughness_key);
            }
        }
    }
};

ObjectRenderer::ObjectRenderer(VkContext& vk) : vk_(vk), model_uploads_(vk) {}

ObjectRenderer::ObjectRenderer(VkContext& vk, const std::filesystem::path& shader_dir) : ObjectRenderer(vk) {
    vk_.check_device("ObjectRenderer construction");
    VkDevice d = vk_.device();
    // A material can have native maps as well as a texture pack. The shaders use 16-bit slots.
    max_textures_ = std::max(1u, std::min(16384u, vk_.caps().max_sampled_images));

    for (std::size_t i = 0; i < instances_.size(); ++i) {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = sizeof(glm::mat4) * kMaxInstances * 2;
        bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        VmaAllocationCreateInfo ai{};
        ai.usage = VMA_MEMORY_USAGE_AUTO;
        ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo out{};
        check_created(vmaCreateBuffer(vk_.allocator(), &bi, &ai, &instances_[i].buffer,
                                      &instances_[i].allocation, &out), instances_[i].buffer, "create instance buffer");
        instances_[i].size = bi.size;
        instances_mapped_[i] = out.pMappedData;
    }

    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = VK_FILTER_LINEAR;
    si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    si.maxLod = VK_LOD_CLAMP_NONE;
    if (vk_.caps().max_anisotropy > 0.0f) {
        si.anisotropyEnable = VK_TRUE;
        si.maxAnisotropy = std::min(8.0f, vk_.caps().max_anisotropy);
    }
    check_created(vkCreateSampler(d, &si, nullptr, &sampler_), sampler_, "vkCreateSampler");

    // Binding 1 is the lighting (render/scene_lighting.h), 2 the textures: a variable-count array must have the
    // highest binding number.
    VkDescriptorSetLayoutBinding bindings[3]{};
    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    bindings[1].binding = 1;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[2].binding = 2;
    bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[2].descriptorCount = max_textures_;
    bindings[2].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorBindingFlags flags[3] = {0, 0,
                                         VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT |
                                             VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT |
                                             vk_.texture_array_binding_flags()};
    VkDescriptorSetLayoutBindingFlagsCreateInfo bf{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    bf.bindingCount = 3;
    bf.pBindingFlags = flags;
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.pNext = &bf;
    li.flags = vk_.texture_array_layout_flags();
    li.bindingCount = 3;
    li.pBindings = bindings;
    check_created(vkCreateDescriptorSetLayout(d, &li, nullptr, &set_layout_), set_layout_, "vkCreateDescriptorSetLayout");

    VkDescriptorPoolSize sizes[2] = {
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 * VkContext::kFramesInFlight},
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, max_textures_ * VkContext::kFramesInFlight},
    };
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.flags = vk_.texture_array_pool_flags();
    pi.maxSets = VkContext::kFramesInFlight;
    pi.poolSizeCount = 2;
    pi.pPoolSizes = sizes;
    check_created(vkCreateDescriptorPool(d, &pi, nullptr, &pool_), pool_, "vkCreateDescriptorPool");
    for (auto& set : sets_) {
        VkDescriptorSetVariableDescriptorCountAllocateInfo vc{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO};
        vc.descriptorSetCount = 1;
        vc.pDescriptorCounts = &max_textures_;
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.pNext = &vc;
        ai.descriptorPool = pool_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &set_layout_;
        vk_check(vkAllocateDescriptorSets(d, &ai, &set), "vkAllocateDescriptorSets");
    }
    lighting_buffers_ = std::make_unique<FrameBuffers>(vk_, sizeof(SceneLighting), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    for (std::size_t i = 0; i < sets_.size(); ++i) {
        VkDescriptorBufferInfo infos[2] = {{instances_[i].buffer, 0, VK_WHOLE_SIZE},
                                           {lighting_buffers_->buffer(i), 0, VK_WHOLE_SIZE}};
        VkWriteDescriptorSet w[2]{};
        for (std::uint32_t k = 0; k < 2; ++k) {
            w[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w[k].dstSet = sets_[i];
            w[k].dstBinding = k;
            w[k].descriptorCount = 1;
            w[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w[k].pBufferInfo = &infos[k];
        }
        vkUpdateDescriptorSets(d, 2, w, 0, nullptr);
    }

    // Texture slot 0 is plain white, for anything that fails to load.
    UploadBatch upload(vk_);
    assets::Image white;
    white.width = white.height = 1;
    white.mips.push_back(std::vector<std::byte>(4, std::byte{0xff}));
    textures_.reserve(1);
    textures_.push_back(upload.immutable_texture(white));
    upload.submit();
    vk_.check_device("ObjectRenderer upload");
    for (std::uint32_t slot = 0; slot < VkContext::kFramesInFlight; ++slot) rebuild_descriptors(slot); // none in flight yet
    create_pipelines(shader_dir);
    create_shadow_pipelines(shader_dir);
}

ObjectRenderer::~ObjectRenderer() {
    VkDevice d = vk_.device();
    clear_models();
    vk_.wait_idle(); // the shared white texture and pipelines also outlive their last draw
    for (VkPipeline p : pipelines_)
        if (p) vkDestroyPipeline(d, p, nullptr);
    if (mirror_pipeline_) vkDestroyPipeline(d, mirror_pipeline_, nullptr);
    if (shadow_pipeline_) vkDestroyPipeline(d, shadow_pipeline_, nullptr);
    if (point_shadow_pipeline_) vkDestroyPipeline(d, point_shadow_pipeline_, nullptr);
    if (layout_) vkDestroyPipelineLayout(d, layout_, nullptr);
    if (pool_) vkDestroyDescriptorPool(d, pool_, nullptr);
    if (set_layout_) vkDestroyDescriptorSetLayout(d, set_layout_, nullptr);
    if (sampler_) vkDestroySampler(d, sampler_, nullptr);
    if (!textures_.empty()) textures_.front().destroy(d, vk_.allocator());
    for (auto& b : instances_) b.destroy(vk_.allocator());
}

void ObjectRenderer::clear_models() {
    for (auto& job : pending_models_) job->cancelled.store(true);
    for (auto& job : pending_models_) job->task = {}; // join before releasing any inputs, including on device loss
    if (models_.size() != pending_count() || textures_.size() > 1) vk_.wait_idle();
    waiting_.clear();
    waiting_bytes_ = 0;
    visible_pending_ = 0;
    pending_models_.clear();
    pending_bytes_ = 0;
    model_uploads_.discard();
    visible_.clear();
    blended_.clear();
    instance_ranks_.clear();
    stats_ = {};
    prepared_.clear(); // points into models_
    transforms_now_.clear();
    transforms_before_.clear();
    frame_transforms_ = 0;
    for (auto& g : models_) {
        g.vertices.destroy(vk_.allocator());
        g.indices.destroy(vk_.allocator());
    }
    models_.clear();
    texture_slots_.clear();
    while (textures_.size() > 1) {
        textures_.back().destroy(vk_.device(), vk_.allocator());
        textures_.pop_back();
    }
    // Binding 2 is partially bound. Only slot zero stays in use. Rewrite each frame's other slots as the
    // next zone fills them, even when both zones have the same number of textures.
    descriptor_textures_.fill(1);
}

std::uint32_t ObjectRenderer::frame_texture(const Part& part) const {
    return animated_texture_slot(part.frames, part.texture, time_ms_, part.frame_delay_ms);
}

void ObjectRenderer::rebuild_descriptors(std::uint32_t slot) {
    // Only the slot's own set: its last frame's fence has passed (VkContext::begin_frame), while the other slot's
    // frame may still be in flight. The other set takes the new textures when its frame comes round, so a new model
    // no longer waits for the GPU to go idle (render/actor_renderer.cpp does the same).
    auto& written = descriptor_textures_[slot];
    if (written == textures_.size()) return;
    std::vector<VkDescriptorImageInfo> infos;
    for (std::size_t i = written; i < textures_.size(); ++i)
        infos.push_back({sampler_, textures_[i].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = sets_[slot];
    w.dstBinding = 2;
    w.dstArrayElement = written;
    w.descriptorCount = static_cast<std::uint32_t>(infos.size());
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = infos.data();
    vkUpdateDescriptorSets(vk_.device(), 1, &w, 0, nullptr);
    written = static_cast<std::uint32_t>(textures_.size());
}

VkDescriptorSet ObjectRenderer::frame_set(const FrameInfo& frame) {
    // Model uploads finish before any pass binds the set.
    rebuild_descriptors(frame.frame_slot);
    return sets_[frame.frame_slot];
}

void ObjectRenderer::PendingModel::build(bool gpu_mips) {
    if (cancelled.load()) return;
    vertices.reserve(mesh.vertices.size());
    {
        std::vector<glm::vec3> positions, normals;
        std::vector<glm::vec2> uvs;
        positions.reserve(mesh.vertices.size());
        normals.reserve(mesh.vertices.size());
        uvs.reserve(mesh.vertices.size());
        for (const auto& v : mesh.vertices) {
            positions.push_back(v.position);
            normals.push_back(v.normal);
            uvs.push_back(v.uv);
        }
        bounds = bounding_sphere(positions);
        const auto tangents = assets::mesh_tangents(positions, normals, uvs, mesh.indices);
        for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
            const auto& v = mesh.vertices[i];
            vertices.push_back({v.position, v.normal, v.uv, assets::pack_tangent(tangents[i])});
        }
    }
    if (cancelled.load()) return;
    flames = assets::mesh_flames(mesh);
    std::vector<assets::Vertex>().swap(mesh.vertices); // only packed vertices are needed from here on
    decode_sources(gpu_mips);
}

void ObjectRenderer::PendingModel::decode_sources(bool gpu_mips) {
    // Even a short animation can expand into many large pack images. Stream large sets in chunks, allowing
    // one image to exceed the budget. Release its compressed bytes before reading the next file.
    std::size_t retained = 0;
    while (decoded < sources.size() && retained < 16u * 1024 * 1024 && !cancelled.load()) {
        auto& s = sources[decoded];
        if (reader) {
            try {
                s.bytes = reader(s.name);
            } catch (const std::exception& e) {
                log::warn("object texture {}: {}", s.name, e.what());
            }
        }
        s.decode(gpu_mips);
        ++decoded;
        for (const auto* img : {&s.image, &s.normal, &s.roughness})
            if (*img)
                for (const auto& mip : (*img)->mips) retained += mip.size();
    }
}

void ObjectRenderer::PendingModel::Source::decode(bool gpu_mips) {
    // Both WLD and equipment models expect a real BMP's bottom-origin rows exactly once.
    if (color) {
        if (environment) {
            if (bytes) image = assets::decode_environment_as_octahedral(*bytes);
            if (!image) error = "missing or invalid environment map";
        } else {
            // The alpha of a packed native map is its gloss, even on an opaque mesh.
            image = assets::decode_game_texture(
                name, bytes, {.palette_index0_transparent = masked, .wld_bmp_rows = true,
                              .reads_alpha = use != TextureUse::OpaqueColor}, &error);
        }
        if (image) {
            if (auto ready = prepare_texture_image(*image, use, gpu_mips)) {
                image = std::move(ready);
                use = TextureUse::Data;
            }
        }
    }
    if (maps && assets::texture_overrides().size()) {
        normal = assets::decode_texture_map(name, bytes, assets::TextureMap::Normal, true);
        roughness = assets::decode_texture_map(name, bytes, assets::TextureMap::Roughness, true);
    }
    bytes.reset();
}

int ObjectRenderer::add_model(assets::Mesh mesh, const FileReader& read) {
    if (vk_.device_lost()) throw DeviceLost("queue object model");
    auto job = std::make_unique<PendingModel>();
    job->index = models_.size();
    job->mesh = std::move(mesh);
    visible_.clear();
    prepared_.clear();
    models_.emplace_back();
    try {
        start_model(std::move(job), read);
    } catch (...) {
        models_.pop_back();
        throw;
    }
    return static_cast<int>(models_.size() - 1);
}

int ObjectRenderer::stream_model(assets::Mesh mesh, FileReader read, float radius, ReloadMesh reload) {
    if (vk_.device_lost()) throw DeviceLost("queue object model");
    if (!read || !core::workers() || !core::workers()->workers()) return add_model(std::move(mesh), read);
    auto job = std::make_unique<PendingModel>();
    job->index = models_.size();
    job->bytes = mesh.vertices.capacity() * sizeof(assets::Vertex) + mesh.indices.capacity() * sizeof(std::uint32_t);
    // Waiting has its own budget, independent of the in-flight window. Only the model identity and
    // reader survive a burst above it. A removed instance therefore costs no re-read.
    if (reload && waiting_bytes_ + job->bytes > 16u * 1024 * 1024) job->reload = std::move(reload);
    else job->mesh = std::move(mesh);
    job->reader = std::move(read);
    visible_.clear();
    prepared_.clear();
    waiting_.push_back(std::move(job));
    try {
        models_.emplace_back().bounds.radius = radius;
    } catch (...) {
        waiting_.pop_back();
        throw;
    }
    if (!waiting_.back()->reload) waiting_bytes_ += waiting_.back()->bytes;
    return static_cast<int>(models_.size() - 1);
}

void ObjectRenderer::advance_models(std::span<const Instance> instances, const glm::mat4* view_proj) {
    visible_pending_ = 0;
    if (!pending_count()) return;
    priority_.assign(models_.size(), 0);
    const auto frustum = frustum_from(view_proj ? *view_proj : glm::mat4(1.0f));
    for (const auto& instance : instances) {
        const auto id = static_cast<std::size_t>(instance.model);
        if (id >= models_.size()) continue;
        const bool urgent = instance.transient || instance.placement_preview != PlacementPreview::None;
        if (priority_[id] >= (urgent ? 3 : 2)) continue;
        const auto bounds = transform_sphere(instance.transform, models_[id].bounds);
        const bool visible = !view_proj || box_in_frustum(frustum, sphere_box(bounds.center, bounds.radius));
        if (visible) priority_[id] = urgent ? 3 : 2;
        else if (!priority_[id]) priority_[id] = 1;
    }
    // Rebuild inherited priority too. A consumer can still be waiting when its producer
    // leaves the scene. Each reservation points backwards, so one reverse pass covers chains.
    for (auto it = pending_models_.rbegin(); it != pending_models_.rend(); ++it) {
        const auto& job = **it;
        if (job.dependency) {
            auto& owner = priority_[*job.dependency];
            owner = std::max(owner, priority_[job.index]);
        }
    }
    const auto active = [&](const auto& job) { return priority_[job->index] != 0; };
    const bool demand = std::ranges::any_of(waiting_, active) || std::ranges::any_of(pending_models_, active);
    // The synchronous API promises availability on first prepare. For streams, consider ready jobs
    // independently. A queued texture dependency always points to an earlier producer.
    unsigned uploads = 0;
    while (!pending_models_.empty()) {
        const auto end = pending_models_.size();
        auto best = end;
        for (std::size_t i = 0; i < end; ++i) {
            auto& job = *pending_models_[i];
            if (!job.reader) {
                best = 0; // drain in order through this synchronous request
                break;
            }
            if (!demand || uploads >= 2 || !job.task.ready()) continue;
            if (job.dependency) {
                const auto owner = *job.dependency;
                if (std::ranges::any_of(pending_models_, [owner](const auto& p) { return p->index == owner; }))
                    continue;
                job.dependency.reset();
            }
            if (best == end || priority_[job.index] > priority_[pending_models_[best]->index]) best = i;
        }
        if (best == end) break;
        if (upload_next_model(best)) ++uploads;
    }
    // The zone-in cover waits for visible models only, including jobs still running or waiting to upload.
    for (const auto* queue : {&waiting_, &pending_models_})
        for (const auto& job : *queue)
            if (priority_[job->index] >= 2) ++visible_pending_;
    // Leave a worker for a newly visible missile or preview even when all ordinary reads stall.
    // Keep the single-worker FIFO useful for tools. No queue can preempt its running read.
    const unsigned workers = core::workers() ? core::workers()->workers() : 0;
    const unsigned ordinary = workers > 1 ? std::min(4u, workers - 1) : 4u;
    while (!waiting_.empty() && pending_models_.size() < ordinary + 1) {
        auto next = std::max_element(waiting_.begin(), waiting_.end(), [&](const auto& a, const auto& b) {
            return priority_[a->index] < priority_[b->index];
        });
        if (!active(*next)) break;
        if (pending_models_.size() >= ordinary && priority_[(*next)->index] != 3) break;
        if (!pending_models_.empty() && pending_bytes_ + (*next)->bytes > 16u * 1024 * 1024) break;
        if ((*next)->reload) {
            (*next)->mesh = (*next)->reload();
            (*next)->reload = {};
        } else {
            waiting_bytes_ -= (*next)->bytes;
        }
        auto job = std::move(*next);
        waiting_.erase(next);
        start_model(std::move(job), {});
    }
}

void ObjectRenderer::run_build(PendingModel& job) {
    const auto build = [&job, gpu_mips = vk_.caps().srgb_mip_blit] {
        if (job.installed) job.decode_sources(gpu_mips);
        else job.build(gpu_mips);
    };
    if (auto* pool = core::workers(); pool && pool->workers()) job.task = pool->run(build);
    else build();
}

void ObjectRenderer::start_model(std::unique_ptr<PendingModel> job, const FileReader& read) {
    constexpr std::size_t budget = 16u * 1024 * 1024;
    const auto& mesh = job->mesh;
    if (!job->reader) {
        job->bytes = mesh.vertices.size() * sizeof(assets::Vertex) + mesh.indices.size() * sizeof(std::uint32_t);
        while (!pending_models_.empty() && (pending_models_.size() >= 4 || pending_bytes_ + job->bytes > budget))
            upload_next_model();
    }
    // Reserve each key while its decode is in flight. Slot zero remains the fallback on a missing file.
    try {
        for (const auto& part : mesh.parts) {
            if (part.material >= mesh.materials.size()) continue;
            const auto& m = mesh.materials[part.material];
            if (m.blend == assets::BlendMode::Invisible || m.frames.empty()) continue;
            const auto state = material_state(m);
            for (std::size_t i = 0; i < m.frames.size(); ++i) {
                const auto& name = m.frames[i];
                const auto id = assets::texture_identity(name, m.item_archive);
                auto key = object_texture_key(id, state);
                const bool color = !texture_slots_.contains(key);
                const bool maps = i == 0 && !texture_slots_.contains(id + "#n");
                if (!color && !maps) continue;
                auto& s = job->sources.emplace_back();
                s.name = name;
                s.key = std::move(key);
                s.masked = state.masked_texture;
                s.use = state.alpha_unused() ? TextureUse::OpaqueColor : TextureUse::Color;
                if (maps) {
                    s.normal_key = id + "#n";
                    s.roughness_key = id + "#r";
                }
                s.color = color;
                s.maps = maps;
                if (read) s.bytes = read(name);
                if (s.bytes) job->bytes += s.bytes->size();
                if (color) texture_slots_.emplace(s.key, 0);
                if (maps) {
                    texture_slots_.emplace(s.normal_key, 0);
                    texture_slots_.emplace(s.roughness_key, 0);
                }
            }
        }
        // Reserve all diffuse frames before optional equipment maps. Slots are keyed by archive
        // and usage, but the reader and texture pack still receive the original member name.
        for (const auto& part : mesh.parts) {
            if (part.material >= mesh.materials.size() || !part.index_count) continue;
            const auto& m = mesh.materials[part.material];
            for (bool environment : {false, true}) {
                auto key = object_surface_key(m, environment);
                if (key.empty() || texture_slots_.contains(key)) continue;
                auto& s = job->sources.emplace_back();
                s.name = environment ? object_environment_name(m) : object_normal_name(m);
                s.key = std::move(key);
                s.color = true;
                s.environment = environment;
                s.use = environment ? TextureUse::Color : TextureUse::Data;
                if (read) s.bytes = read(s.name);
                if (s.bytes) job->bytes += s.bytes->size();
                texture_slots_.emplace(s.key, 0);
            }
        }
        while (!pending_models_.empty() && pending_bytes_ + job->bytes > budget) upload_next_model();
        pending_models_.emplace_back();
        run_build(*job);
    } catch (...) {
        if (!pending_models_.empty() && !pending_models_.back()) pending_models_.pop_back();
        job->forget_unfilled(texture_slots_);
        throw;
    }
    pending_bytes_ += job->bytes;
    pending_models_.back() = std::move(job);
}

void ObjectRenderer::submit_models() {
    model_uploads_.submit();
    // UploadBatch releases unsubmitted staging when the device is lost. Its targets cannot be drawn.
    if (vk_.device_lost()) throw DeviceLost("object model upload");
}

bool ObjectRenderer::upload_next_model(std::size_t position) {
    const auto it = pending_models_.begin() + static_cast<std::ptrdiff_t>(position);
    auto& job = *it;
    try {
        job->task.wait();
        const auto before = job->installed;
        upload_model(*job);
        if (job->dependency) {
            auto& owner = priority_[*job->dependency];
            owner = std::max(owner, priority_[job->index]);
            return before != job->installed;
        }
        if (job->reader && job->installed < job->sources.size()) {
            run_build(*job);
            return true;
        }
    } catch (...) {
        job->forget_unfilled(texture_slots_);
        pending_bytes_ -= job->bytes;
        pending_models_.erase(it);
        throw;
    }
    pending_bytes_ -= job->bytes;
    pending_models_.erase(it);
    return true;
}

void ObjectRenderer::upload_model(PendingModel& job) {
    auto& upload = model_uploads_;
    const auto install = [&](const std::string& key, const assets::Image& image, TextureUse use) {
        if (textures_.size() >= max_textures_) return false;
        const auto slot = static_cast<std::uint32_t>(textures_.size());
        if (textures_.size() == textures_.capacity()) textures_.reserve(textures_.size() * 2);
        textures_.push_back(upload.immutable_texture(image, use));
        texture_slots_.at(key) = slot;
        if (upload.staging_bytes() >= 16u * 1024 * 1024) submit_models();
        return true;
    };
    const auto stop = job.reader ? job.decoded : job.sources.size();
    for (std::size_t i = job.installed; i < stop; ++i) {
        auto& s = job.sources[i];
        if (i >= job.decoded) s.decode(vk_.caps().srgb_mip_blit);
        if (s.color && (!s.image || !install(s.key, *s.image, s.use)))
            log::warn("object texture {}: {}", s.name, s.image ? "texture array full" : (s.error.empty() ? "not found" : s.error));
        if (s.normal) install(s.normal_key, *s.normal, TextureUse::Data);
        if (s.roughness) install(s.roughness_key, *s.roughness, TextureUse::Data);
        s.image.reset();
        s.normal.reset();
        s.roughness.reset();
    }
    job.installed = stop;
    if (stop < job.sources.size()) return;
    // Resolve the actual material keys, including animated frames and pack maps. Slot zero is
    // final for missing files, but it may also be a reservation held by an unfinished producer.
    // Only the frame thread changes installed or writes the keys. Workers fill separate image fields.
    job.dependency.reset();
    const auto slot_for = [&](const std::string& key) {
        auto it = texture_slots_.find(key);
        if (it != texture_slots_.end() && !it->second && !job.dependency) {
            for (const auto& earlier : pending_models_) {
                if (earlier.get() == &job) break;
                for (auto i = earlier->installed; i < earlier->sources.size(); ++i) {
                    const auto& s = earlier->sources[i];
                    if ((s.color && key == s.key) || (s.maps && (key == s.normal_key || key == s.roughness_key))) {
                        job.dependency = earlier->index;
                        break;
                    }
                }
                if (job.dependency) break;
            }
        }
        return it == texture_slots_.end() ? 0u : it->second;
    };
    const auto& mesh = job.mesh;
    auto& g = models_[job.index];
    g.front_ccw = mesh.front_ccw;
    g.bounds = job.bounds;
    if (job.vertices.empty() || mesh.indices.empty()) return;
    std::vector<Part> parts;
    for (const auto& p : mesh.parts) {
        if (p.material >= mesh.materials.size()) continue;
        const auto& m = mesh.materials[p.material];
        if (m.blend == assets::BlendMode::Invisible || m.frames.empty()) continue;
        Part part;
        part.first_index = p.first_index;
        part.index_count = p.index_count;
        MaterialState st = material_state(m);
        // Every frame of an animated texture, not only the first: the doors and ground objects carry the classic
        // flames (ecommons' GRATE door, gequip's IT78 campfire), whose FIRE1_SPRITE steps fire1..fire4 at 200 ms.
        for (const auto& frame : m.frames)
            part.frames.push_back(slot_for(object_texture_key(assets::texture_identity(frame, m.item_archive), st)));
        part.texture = part.frames.front();
        const auto id = assets::texture_identity(m.frames.front(), m.item_archive);
        part.maps = slot_for(id + "#n") | (slot_for(id + "#r") << 16);
        if (st.lit && has_actor_surface(m.effect)) {
            const auto normal = slot_for(object_surface_key(m, false));
            const auto environment = slot_for(object_surface_key(m, true));
            part.surface = object_surface(m, normal, environment);
        }
        if (part.frames.size() > 1) part.frame_delay_ms = m.frame_delay_ms;
        part.two_sided = m.two_sided;
        part.pass = static_cast<Pass>(st.pass);
        part.alpha_ref = st.alpha_ref;
        part.opacity = st.opacity;
        part.fog = st.fog;
        part.lit = st.lit;
        part.flame = assets::flame_material_hue(m) != assets::FlameHue::None;
        parts.push_back(std::move(part));
    }
    if (job.dependency) return;
    g.flames = std::move(job.flames);
    // Publish drawable parts only after both allocations succeeded. A failed index upload may leave an
    // owned vertex buffer to retire, but no subsequent pass can bind the incomplete pair.
    if (!parts.empty()) {
        std::stable_sort(parts.begin(), parts.end(), [](const Part& a, const Part& b) { return a.pass < b.pass; });
        g.vertices = upload.buffer(std::as_bytes(std::span(job.vertices)), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        g.indices = upload.buffer(std::as_bytes(std::span(mesh.indices)), VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        g.casts = std::any_of(parts.begin(), parts.end(), [](const Part& p) {
            return p.pass == Pass::Opaque && !p.flame;
        });
        g.blends = std::any_of(parts.begin(), parts.end(), [](const Part& p) { return p.pass == Pass::Blended; });
        g.parts = std::move(parts);
        if (std::any_of(g.parts.begin(), g.parts.end(), [](const Part& p) { return p.casts(true); })) {
            // Model slots can be reused after clear_models, and vector growth moves their addresses.
            static std::atomic<std::uint64_t> next_cover_id{1};
            g.cover_id = next_cover_id.fetch_add(1, std::memory_order_relaxed);
        }
    }
    // All models needed this frame share a submission. Bound staging on a large zone load.
    if (upload.staging_bytes() >= 16u * 1024 * 1024) submit_models();
}

void ObjectRenderer::draw(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera_pos,
                          const game::ViewDistance& view, std::span<const Instance> instances) {
    prepare(frame, instances, &view_proj);
    draw_prepared(frame, view_proj, camera_pos, view);
}

void ObjectRenderer::prepare(const FrameInfo& frame, std::span<const Instance> instances, const glm::mat4* view_proj) {
    visible_.clear();
    prepared_.clear();
    if (vk_.device_lost()) throw DeviceLost("prepare object models");
    advance_models(instances, view_proj);
    submit_models();
    rebuild_descriptors(frame.frame_slot);
    auto* mats = static_cast<glm::mat4*>(instances_mapped_[frame.frame_slot]);
    stats_ = {};
    const auto model_for = [&](const Instance& instance) -> const GpuModel* {
        const auto index = static_cast<std::size_t>(instance.model);
        if (index >= models_.size() || models_[index].parts.empty()) return nullptr;
        return &models_[index];
    };
    // Only pay for the extra bounds pass under pressure. Count by priority first, then spend each
    // class's share in input order so opaque and additive draws keep their order across the limit.
    enum Rank : std::uint8_t { Interactive, InView, Caster, Other, Unloaded };
    std::array<std::size_t, Unloaded> keep{};
    const bool crowded = instances.size() > kMaxInstances;
    instance_ranks_.clear();
    if (crowded) {
        const auto frustum = view_proj ? frustum_from(*view_proj) : Frustum{};
        for (const Instance& instance : instances) {
            Rank rank = Unloaded;
            if (const auto* g = model_for(instance)) {
                const auto bounds = transform_sphere(instance.transform, g->bounds);
                const bool preview = instance.placement_preview != PlacementPreview::None;
                if (!view_proj || box_in_frustum(frustum, sphere_box(bounds.center, bounds.radius)))
                    rank = preview || instance.transient ? Interactive : InView;
                else
                    rank = g->casts && !preview ? Caster : Other;
                ++keep[rank];
            }
            instance_ranks_.push_back(rank);
        }
        std::size_t left = kMaxInstances;
        for (std::size_t rank = 0; rank < keep.size(); ++rank) {
            const auto take = std::min(left, keep[rank]);
            stats_.dropped += keep[rank] - take;
            if (rank <= InView) stats_.dropped_visible += keep[rank] - take;
            left -= take;
            keep[rank] = take;
        }
    }
    // The temporal upscaler's motion: a new frame makes this frame's transforms the last frame's.
    const bool motion = vk_.scene_motion();
    if (motion && frame_transforms_ != vk_.frames_begun()) {
        frame_transforms_ = vk_.frames_begun();
        std::swap(transforms_now_, transforms_before_);
        transforms_now_.clear();
    }
    for (std::size_t i = 0; i < instances.size(); ++i) {
        if (crowded) {
            const auto rank = instance_ranks_[i];
            if (rank == Unloaded) continue;
            if (keep[rank] == 0) {
                instance_ranks_[i] = kDropped;
                continue;
            }
            --keep[rank];
        }
        const auto& instance = instances[i];
        const auto* gpu = model_for(instance);
        if (!gpu) continue;
        const auto slot = static_cast<std::uint32_t>(prepared_.size());
        mats[slot] = instance.transform;
        if (motion) {
            glm::mat4 before = instance.transform;
            if (const std::uint64_t key = instance.motion_key) {
                if (auto it = transforms_before_.find(key); it != transforms_before_.end()) before = it->second;
                transforms_now_[key] = instance.transform;
            }
            mats[kMaxInstances + slot] = before;
        }
        prepared_.push_back({gpu, slot, transform_sphere(instance.transform, gpu->bounds), instance.transform,
                             instance.placement_preview, instance.motion_key});
    }
    const std::size_t count = prepared_.size();
    stats_.prepared = count;
    // VMA may place the buffer in host-visible memory that is not coherent; a no-op where it is.
    if (count) {
        const auto allocation = instances_[frame.frame_slot].allocation;
        vk_check(vmaFlushAllocation(vk_.allocator(), allocation, 0, sizeof(glm::mat4) * count), "flush objects");
        if (motion)
            vk_check(vmaFlushAllocation(vk_.allocator(), allocation, sizeof(glm::mat4) * kMaxInstances,
                                        sizeof(glm::mat4) * count), "flush previous objects");
    }
}

void ObjectRenderer::draw_prepared(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera_pos,
                                   const game::ViewDistance& view, ObjectPhase phase) {
    if (prepared_.empty()) return;
    // Leave prepared_ intact. Off-camera objects can still cast a visible shadow.
    const Frustum view_frustum = frustum_from(view_proj);
    visible_.clear();
    blended_.clear();
    for (const auto& p : prepared_) {
        if (!box_in_frustum(view_frustum, sphere_box(p.bounds.center, p.bounds.radius))) continue;
        visible_.push_back({&p, 0.0f});
        if (phase != ObjectPhase::Opaque && p.gpu->blends) {
            // Reversed Z: the smaller projected depth is farther away. A sphere overlapping the eye
            // can have its centre behind it, in which case draw it at the near end.
            const glm::vec4 clip = view_proj * glm::vec4(p.bounds.center, 1.0f);
            const float depth = clip.w > 0.0f ? clip.z / clip.w : 1.0f;
            blended_.push_back({&p, std::isfinite(depth) ? depth : 1.0f});
        }
    }
    if (visible_.empty()) return;
    // Stable identities settle equal depths even when a container changes iteration order.
    std::sort(blended_.begin(), blended_.end(), [](const Visible& a, const Visible& b) {
        if (a.depth != b.depth) return a.depth < b.depth;
        if (a.prepared->motion_key != b.prepared->motion_key)
            return a.prepared->motion_key < b.prepared->motion_key;
        return a.prepared->instance < b.prepared->instance;
    });
    if (phase != ObjectPhase::Translucent) lighting_buffers_->write(frame.frame_slot, &lighting_, sizeof(lighting_));
    VkCommandBuffer cmd = frame.cmd;
    PushConstants pc{};
    pc.view_proj = view_proj;
    pc.fog_color = glm::vec4(view.fog_color, view.fog_density); // a: the exp2 fog's density
    pc.camera_pos = glm::vec4(camera_pos, brightness_);
    VkDescriptorSet sets[3] = {frame_set(frame), vk_.shadow_set(), vk_.lamp_grid(frame)};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 3, sets, 0, nullptr);
    for (int pass = 0; pass < 3; ++pass) {
        if (!object_pass_in_phase(pass, phase)) continue;
        bool bound = false;
        const auto& order = pass == static_cast<int>(Pass::Blended) ? blended_ : visible_;
        for (const auto& instance : order) {
            const Prepared& p = *instance.prepared;
            const GpuModel& g = *p.gpu;
            bool buffers = false;
            for (const auto& part : g.parts) {
                if (static_cast<int>(part.pass) != pass || (part.flame && hide_flames_)) continue;
                if (!bound) {
                    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines_[pass]);
                    bound = true;
                }
                if (!buffers) {
                    VkDeviceSize offset = 0;
                    vkCmdBindVertexBuffers(cmd, 0, 1, &g.vertices.buffer, &offset);
                    vkCmdBindIndexBuffer(cmd, g.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
                    buffers = true;
                }
                vkCmdSetCullMode(cmd, part.two_sided ? VK_CULL_MODE_NONE : VK_CULL_MODE_BACK_BIT);
                vkCmdSetFrontFace(cmd, g.front_ccw ? opposite(kEqFrontFace) : kEqFrontFace);
                pc.texture = frame_texture(part) | (part.surface.normal << 16);
                pc.camera_pos.w = lighting_.params.x > 0.5f ? part.surface.shine : brightness_;
                pc.instance = p.instance;
                pc.maps = part.maps;
                pc.flags = part.surface.flags | (part.lit ? 0u : 1u) | (part.fog ? 0u : 2u) |
                           (static_cast<std::uint32_t>(p.placement_preview) << 2u);
                pc.fog = part.fog ? glm::vec4(view.fog_start, view.fog_end, part.alpha_ref, part.opacity)
                                  : glm::vec4(kNoFogStart, kNoFogEnd, part.alpha_ref, part.opacity);
                vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                   sizeof(pc), &pc);
                vkCmdDrawIndexed(cmd, part.index_count, 1, part.first_index, 0, 0);
            }
        }
    }
}

// The opaque pass's parts (alpha-tested ones discard by their texture) are the casters; the blended and additive
// ones (glass, glows) let the light through, as in the zone and the characters.
template <class Push> void ObjectRenderer::draw_casters(VkCommandBuffer cmd, const Prepared& p, Push& pc, bool solid) {
    bool bound = false;
    for (const auto& part : p.gpu->parts) {
        if (!part.casts(solid)) continue;
        if (!bound) {
            VkDeviceSize offset = 0;
            vkCmdBindVertexBuffers(cmd, 0, 1, &p.gpu->vertices.buffer, &offset);
            vkCmdBindIndexBuffer(cmd, p.gpu->indices.buffer, 0, VK_INDEX_TYPE_UINT32);
            bound = true;
        }
        pc.texture = frame_texture(part); // an alpha-tested animated texture casts the frame it shows
        pc.instance = p.instance;
        pc.fog.z = part.alpha_ref;
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
        vkCmdDrawIndexed(cmd, part.index_count, 1, part.first_index, 0, 0);
    }
}

void ObjectRenderer::draw_shadow(const FrameInfo& frame, std::uint32_t cascade) {
    draw_layer(frame, cascade, nullptr, 0);
}

void ObjectRenderer::draw_reflection(const FrameInfo& frame, const glm::mat4& vp, float height) {
    if (mirror_pipeline_) draw_layer(frame, 0, &vp, height);
}

void ObjectRenderer::draw_layer(const FrameInfo& frame, std::uint32_t cascade, const glm::mat4* mirror, float height) {
    if (!shadow_pipeline_ || prepared_.empty() || cascade == kWaterLayer) return;
    VkCommandBuffer cmd = frame.cmd;
    VkDescriptorSet sets[2] = {frame_set(frame), vk_.shadow_set()};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 2, sets, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mirror ? mirror_pipeline_ : shadow_pipeline_);
    const bool cover = cascade == kCoverLayer;
    PushConstants pc{};
    if (mirror) {
        pc.view_proj = *mirror;
        pc.fog_color = glm::vec4(glm::vec3(lighting_.sky + lighting_.light * 0.4f), height);
    } else {
        pc.view_proj = cover ? cover_view_proj(lighting_.cover, lighting_.cover_params) : lighting_.shadow_view_proj[cascade];
    }
    pc.fog = glm::vec4(kNoFogStart, kNoFogEnd, 0.0f, 1.0f);
    // Only the casters that can reach the layer, as the zone's chunks (ZoneRenderer::draw_shadow): the cascade's clip
    // volume cut down to its scissor, or the cover map's box.
    const Frustum frustum =
        cover ? Frustum{}
              : frustum_from(mirror ? pc.view_proj
                                    : shadow_rect_view(pc.view_proj, vk_.shadow_scissor(cascade), vk_.shadow_size()));
    const Box area = cover ? cover_box(lighting_.cover, lighting_.cover_params) : Box{};
    for (const Prepared& p : prepared_) {
        if (!p.casts(cover)) continue;
        const Box b = sphere_box(p.bounds.center, p.bounds.radius);
        if (cover ? !boxes_overlap(b, area) : !box_in_frustum(frustum, b)) continue;
        draw_casters(cmd, p, pc, cover);
    }
}

namespace {

// `seed` (what the instance is) with where it stands, mixed so that signatures can be added up: submission order is
// immaterial, but duplicates must still count and exchanging transforms between models must change the result.
std::uint64_t placement_hash(std::uint64_t seed, const glm::mat4& transform) {
    std::uint64_t h = seed;
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r) {
            std::uint32_t bits = 0;
            std::memcpy(&bits, &transform[c][r], sizeof(bits));
            h = (h ^ bits) * 1099511628211ull;
        }
    h = (h ^ (h >> 30)) * 0xbf58476d1ce4e5b9ull;
    h = (h ^ (h >> 27)) * 0x94d049bb133111ebull;
    return h ^ (h >> 31);
}

} // namespace

std::uint64_t ObjectRenderer::shadow_signature(const Frustum& view) const {
    std::uint64_t signature = 0;
    for (const Prepared& p : prepared_) {
        if (!p.casts() || !box_in_frustum(view, sphere_box(p.bounds.center, p.bounds.radius))) continue;
        std::uint64_t h = reinterpret_cast<std::uintptr_t>(p.gpu);
        for (const auto& part : p.gpu->parts)
            if (part.casts(false) && part.alpha_ref > 0.0f) h = (h ^ frame_texture(part)) * 1099511628211ull;
        signature += placement_hash(h, p.transform);
    }
    return signature;
}

std::uint64_t ObjectRenderer::cover_signature() const {
    const Box area = cover_box(lighting_.cover, lighting_.cover_params);
    std::uint64_t signature = 0;
    for (const Prepared& p : prepared_) {
        if (!p.casts(true) || !boxes_overlap(sphere_box(p.bounds.center, p.bounds.radius), area)) continue;
        signature += placement_hash(p.gpu->cover_id, p.transform);
    }
    return signature;
}

void ObjectRenderer::prepared_fires(std::vector<assets::ZoneFire>& out) const {
    for (const Prepared& p : prepared_)
        for (const auto& box : p.gpu->flames) {
            auto& fire = out.emplace_back(assets::place_flame(box, p.transform));
            fire.visual_only = p.placement_preview != PlacementPreview::None;
        }
}

bool ObjectRenderer::any_in_reach(const glm::vec3& light, float radius) const {
    return std::any_of(prepared_.begin(), prepared_.end(),
                       [&](const Prepared& p) { return p.casts() && sphere_in_reach(p.bounds, light, radius); });
}

void ObjectRenderer::draw_point_shadow(const FrameInfo& frame, const glm::vec3& light, float radius,
                                       std::uint32_t face, PointShadowTouched* touched) {
    if (!point_shadow_pipeline_ || prepared_.empty()) return;
    if (face == 0) {
        point_casters_.clear();
        for (std::size_t i = 0; i < prepared_.size(); ++i) {
            const auto& p = prepared_[i];
            if (!p.casts() || !sphere_in_reach(p.bounds, light, radius)) continue;
            point_casters_.add(i, point_shadow_faces(light, p.bounds.center, p.bounds.radius));
        }
    }
    if (point_casters_[face].empty()) return;
    VkCommandBuffer cmd = frame.cmd;
    VkDescriptorSet sets[2] = {frame_set(frame), vk_.shadow_set()};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 2, sets, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, point_shadow_pipeline_);
    PushConstants pc{};
    pc.fog_color = glm::vec4(light, radius);
    pc.camera_pos = glm::vec4(kPointShadowFaceScale, kPointShadowNear, static_cast<float>(face), 0.0f);
    for (const std::size_t i : point_casters_[face]) {
        const Prepared& p = prepared_[i];
        const float reach = p.bounds.radius + kPointShadowOccluderPad;
        if (touched) touched->add(face, p.bounds.center - light - reach, p.bounds.center - light + reach);
        draw_casters(cmd, p, pc);
    }
}

void ObjectRenderer::create_pipelines(const std::filesystem::path& shader_dir) {
    VkDevice d = vk_.device();
    VkPushConstantRange pcr{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PushConstants)};
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkDescriptorSetLayout set_layouts[3] = {set_layout_, vk_.shadow_set_layout(), vk_.zone_scene_layout()};
    li.setLayoutCount = 3;
    li.pSetLayouts = set_layouts;
    li.pushConstantRangeCount = 1;
    li.pPushConstantRanges = &pcr;
    check_created(vkCreatePipelineLayout(d, &li, nullptr, &layout_), layout_, "vkCreatePipelineLayout");

    PipelineShader vs(d, scene_shader(vk_, shader_dir, "object.vert.spv"));
    PipelineShader fs(d, scene_shader(vk_, shader_dir, "object.frag.spv"));
    VkPipelineShaderStageCreateInfo stages[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr},
    };
    VkVertexInputBindingDescription vb{0, sizeof(GpuVertex), VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attrs[] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(GpuVertex, position)},
        {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(GpuVertex, normal)},
        {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(GpuVertex, uv)},
        {4, 0, VK_FORMAT_R8G8B8A8_SNORM, offsetof(GpuVertex, tangent)},
    };
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &vb;
    vi.vertexAttributeDescriptionCount = static_cast<std::uint32_t>(std::size(attrs));
    vi.pVertexAttributeDescriptions = attrs;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_BACK_BIT; // dynamic (two-sided materials, EQG winding)
    rs.frontFace = kEqFrontFace;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = vk_.scene_samples();
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_CULL_MODE,
                            VK_DYNAMIC_STATE_FRONT_FACE};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 4;
    ds.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo ri = vk_.scene_rendering();

    // Multisampled, the opaque pass turns the alpha test into coverage: the fragment shader's constant_id 0 makes
    // its alpha the coverage and writes it as gl_SampleMask, shared out over constant_id 1's samples
    // (shaders/object.frag). Not fixed-function alpha-to-coverage, which with discard lost zone geometry on Radeon
    // RX 9070 XT (zone_renderer.cpp).
    const VkBool32 coverage = vk_.scene_samples() != VK_SAMPLE_COUNT_1_BIT ? VK_TRUE : VK_FALSE;
    struct Spec {
        VkBool32 coverage = VK_FALSE;
        std::int32_t samples = 1;
    } spec_value;
    spec_value.samples = static_cast<std::int32_t>(vk_.scene_samples());
    const VkSpecializationMapEntry spec_entries[] = {{0, offsetof(Spec, coverage), sizeof(VkBool32)},
                                                     {1, offsetof(Spec, samples), sizeof(std::int32_t)}};
    VkSpecializationInfo spec{2, spec_entries, sizeof(Spec), &spec_value};
    stages[1].pSpecializationInfo = &spec;

    for (int pass = 0; pass < 3; ++pass) {
        spec_value.coverage = pass == 0 ? coverage : VK_FALSE;
        ms.alphaToCoverageEnable = VK_FALSE;
        VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        dss.depthTestEnable = VK_TRUE;
        dss.depthWriteEnable = pass == 0 ? VK_TRUE : VK_FALSE;
        dss.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;
        VkPipelineColorBlendAttachmentState ba{};
        ba.colorWriteMask = 0xf;
        if (pass == 1) {
            ba.blendEnable = VK_TRUE;
            ba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            ba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            ba.colorBlendOp = VK_BLEND_OP_ADD;
            ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            ba.alphaBlendOp = VK_BLEND_OP_ADD;
        } else if (pass == 2) {
            ba.blendEnable = VK_TRUE;
            ba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            ba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
            ba.colorBlendOp = VK_BLEND_OP_ADD;
            ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            ba.alphaBlendOp = VK_BLEND_OP_ADD;
        }
        // The opaque pass draws the objects' own motion (a door swinging); the blended and additive ones the
        // reactive mask.
        const SceneBlends blends = vk_.scene_blends(ba, pass == 0 ? SceneOutput::Motion : SceneOutput::Reactive);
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
        vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &pipelines_[pass], "object"),
                 "vkCreateGraphicsPipelines (objects)");
    }
}

// Shadow casters: the model matrix with the cascade as view_proj (draw_shadow) or the light's face (draw_point_shadow),
// depth only, single-sampled, no culling (a door's back face shadows as well as its front); the cascades take the
// slope-scaled bias VkContext::begin_shadow_cascade sets, the cubes none.
void ObjectRenderer::create_shadow_pipelines(const std::filesystem::path& shader_dir) {
    VkDevice d = vk_.device();
    PipelineShader vs(d, shader_dir / "object_shadow.vert.spv");
    PipelineShader fs(d, shader_dir / "object_shadow.frag.spv");
    VkPipelineShaderStageCreateInfo stages[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr},
    };
    VkVertexInputBindingDescription vb{0, sizeof(GpuVertex), VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attrs[] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(GpuVertex, position)},
        {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(GpuVertex, uv)},
    };
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &vb;
    vi.vertexAttributeDescriptionCount = 2;
    vi.pVertexAttributeDescriptions = attrs;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = kEqFrontFace;
    rs.depthBiasEnable = VK_TRUE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    dss.depthTestEnable = VK_TRUE;
    dss.depthWriteEnable = VK_TRUE;
    dss.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 3;
    ds.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ri.depthAttachmentFormat = vk_.shadow_format();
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
    vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &shadow_pipeline_, "object shadow"),
             "vkCreateGraphicsPipelines (object shadows)");

    // The lights' shadow cubes: the same, writing the distance, with no bias.
    PipelineShader pvs(d, shader_dir / "object_point_shadow.vert.spv");
    PipelineShader pfs(d, shader_dir / "object_point_shadow.frag.spv");
    stages[0].module = pvs;
    stages[1].module = pfs;
    rs.depthBiasEnable = VK_FALSE;
    ds.dynamicStateCount = 2;
    vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &point_shadow_pipeline_, "object point shadow"),
             "vkCreateGraphicsPipelines (object point shadows)");
    if (vk_.scene_options().quality.reflections) {
        PipelineShader mirror_vs(d, shader_dir / "object_mirror.vert.spv");
        PipelineShader mirror_fs(d, shader_dir / "dynamic_mirror.frag.spv");
        stages[0].module = mirror_vs;
        stages[1].module = mirror_fs;
        const VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
        ri.depthAttachmentFormat = vk_.depth_format();
        ri.colorAttachmentCount = 1;
        ri.pColorAttachmentFormats = &format;
        dss.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;
        VkPipelineColorBlendAttachmentState attachment{};
        attachment.colorWriteMask = 0xf;
        cb.attachmentCount = 1;
        cb.pAttachments = &attachment;
        vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &mirror_pipeline_, "object mirror"),
                 "vkCreateGraphicsPipelines (object mirror)");
    }
}

} // namespace hailstone::render
