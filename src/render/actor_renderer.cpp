#include "render/actor_renderer.h"
#include "core/gpu_memory.h"
#include "render/actor_packs.h"
#include "render/actor_animate.h"
#include "render/actor_capacity.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <utility>

#include <glm/gtc/matrix_transform.hpp>

#include "assets/actor_model_hooks.h"
#include "assets/m2/m2.h"
#include "assets/mesh_tangents.h"
#include "assets/texture.h"
#include "core/frame_sections.h"
#include "core/file_writer.h"
#include "core/env.h"
#include "render/zone_texture_stream.h"
#include "core/log.h"
#include "core/profile.h"
#include "core/worker_pool.h"
#include "core/work_budget.h"
#include "game/anim_layers.h"
#include "game/appearance.h"
#include "game/appearance_data.h"
#include "game/combat.h"
#include "game/coords.h"
#include "game/eq_names.h"
#include "game/mechanics/anim_select.h"
#include "game/race_models.h"
#include "game/spawn_animation.h"
#include "game/sine_table.h"
#include "game/view_distance.h"
#include "game/world_state.h"
#include "render/corpse_pose.h"
#include "render/culling.h"
#include "render/look_eviction.h"
#include "render/material_state.h"
#include "render/pipeline_objects.h"
#include "render/scene_shader.h"

namespace hailstone::render {

namespace {

HiddenActors actor_visibility_mode() {
    return hidden_actor_mode(hidden_actors(), vkCreateQueryPool && vkCmdBeginQuery && vkCmdEndQuery);
}

// The actors' set (shaders/actor.frag): 0 the bones, 1 the lighting, 2 Character Lamp Light's records, 3 the textures.
constexpr std::uint32_t kLampRecordsBinding = 2;
constexpr std::uint32_t kTexturesBinding = 3;
constexpr std::uint32_t kActorSetBindings = kActorSetBuffers + 1;


// The push block and the view records: render/actor_constants.h, shaders/actor_view.glsl. AMD keeps a push block of
// 13 dwords or less in registers; a larger one is copied to memory for every draw that changes it.
constexpr std::size_t kMaxRegisterPushBytes = 13 * 4;
static_assert(sizeof(ActorPush) <= kMaxRegisterPushBytes);
static_assert(sizeof(SceneLighting) % 16 == 0);
// The per-view records' set (ActorView), after the actor set, the shadow set and the lamp grid.
constexpr std::uint32_t kViewSet = 3;

// Cross-fades: CBoneGroup::BlendToAnimation @0x1003fcc0 fades the new track
// in and the old one out linearly over (new.blendIn + current.blendOut) / 2
// ms (PlayerAnimation_SelectMovementAnim @0x5890d8, table 0xaae3d8): every
// record is 100/100 except STND and IDLE (blendIn 250), so 100 ms, or 175 ms
// into STND (P01) / IDLE (O01). The clip
// and rate come from game/spawn_animation.h.

} // namespace

// Once this delegating target has completed, a later allocation or pipeline failure runs the destructor.
ActorRenderer::ActorRenderer(VkContext& vk, std::shared_ptr<const assets::CharacterLibrary> library, bool scene)
    : vk_(vk), library_(std::move(library)), scene_(scene) {}

ActorRenderer::ActorRenderer(VkContext& vk, std::shared_ptr<const assets::CharacterLibrary> library,
                             const std::filesystem::path& shader_dir, std::unique_ptr<Kept> kept, bool scene)
    : ActorRenderer(vk, std::move(library), scene) {
    const core::profile::GpuMemoryScope memory(core::profile::GpuMemory::Characters);
    const core::profile::Zone timed("actor renderer");
    vk_.check_device("ActorRenderer construction");
    stream_actors_ = scene_ && vk_.scene_options().quality.streaming && vk_.caps().bc_textures &&
                     !vk_.gpu_shared_cache();
    VkDevice d = vk_.device();
    // A texture pack gives a material up to three slots (its colour, normal and roughness maps), and a busy zone (the
    // bazaar) has well over a thousand character materials; the slots go to the shaders in 16 bits (0xffff: none).
    max_textures_ = actor_texture_capacity(vk_.caps().max_sampled_images, vk_.caps().max_pool_descriptors,
                                           VkContext::kFramesInFlight, scene_);
    for (std::size_t slot = 0; slot < bones_.size(); ++slot) ensure_bones(slot, 1);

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

    // Binding 1 is the lighting (render/scene_lighting.h), 2 Character Lamp Light's records (the scene's renderer
    // only: partly bound), 3 the textures: a variable-count array must have the highest binding number.
    VkDescriptorSetLayoutBinding bindings[kActorSetBindings]{};
    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    bindings[1].binding = 1;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[2].binding = kLampRecordsBinding;
    bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[2].descriptorCount = 1;
    bindings[2].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[3].binding = kTexturesBinding;
    bindings[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[3].descriptorCount = max_textures_;
    bindings[3].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorBindingFlags flags[kActorSetBindings] = {0, 0, VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT,
                                                        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT |
                                                            VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT |
                                                            vk_.texture_array_binding_flags()};
    VkDescriptorSetLayoutBindingFlagsCreateInfo bf{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    bf.bindingCount = kActorSetBindings;
    bf.pBindingFlags = flags;
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.pNext = &bf;
    li.flags = vk_.texture_array_layout_flags();
    li.bindingCount = kActorSetBindings;
    li.pBindings = bindings;
    check_created(vkCreateDescriptorSetLayout(d, &li, nullptr, &set_layout_), set_layout_, "vkCreateDescriptorSetLayout");

    lighting_buffers_ = std::make_unique<FrameBuffers>(vk_, sizeof(SceneLighting) + sizeof(ActorSurface) * kMaxActorSurfaces,
                                                       VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    create_view_sets();
    if (scene_) create_lamp_buffers();
    if (kept) adopt(*kept);
    // Texture slot 0 is plain white, for anything that fails to load.
    if (textures_.empty()) {
        UploadBatch upload(vk_);
        assets::Image white;
        white.width = white.height = 1;
        white.mips.push_back(std::vector<std::byte>(4, std::byte{0xff}));
        textures_.push_back(upload.immutable_texture(white));
        upload.submit();
        vk_.check_device("ActorRenderer upload");
    }
    for (std::uint32_t slot = 0; slot < VkContext::kFramesInFlight; ++slot) rebuild_descriptors(slot); // none in flight yet
    create_pipelines(shader_dir);
}

ActorRenderer::~ActorRenderer() {
    stop_dresser();
    VkDevice d = vk_.device();
    vk_.wait_idle();
    for (VkPipeline p : pipelines_)
        if (p) vkDestroyPipeline(d, p, nullptr);
    for (VkPipeline p : lamp_pipelines_)
        if (p) vkDestroyPipeline(d, p, nullptr);
    if (mirror_pipeline_) vkDestroyPipeline(d, mirror_pipeline_, nullptr);
    if (shadow_pipeline_) vkDestroyPipeline(d, shadow_pipeline_, nullptr);
    if (silhouette_pipeline_) vkDestroyPipeline(d, silhouette_pipeline_, nullptr);
    if (point_shadow_pipeline_) vkDestroyPipeline(d, point_shadow_pipeline_, nullptr);
    if (layout_) vkDestroyPipelineLayout(d, layout_, nullptr);
    for (VkDescriptorPool pool : pools_)
        if (pool) vkDestroyDescriptorPool(d, pool, nullptr);
    if (set_layout_) vkDestroyDescriptorSetLayout(d, set_layout_, nullptr);
    if (view_pool_) vkDestroyDescriptorPool(d, view_pool_, nullptr);
    if (view_set_layout_) vkDestroyDescriptorSetLayout(d, view_set_layout_, nullptr);
    if (check_queries_) vkDestroyQueryPool(d, check_queries_, nullptr);
    if (sampler_) vkDestroySampler(d, sampler_, nullptr);
    if (!detail_.empty()) {
        const auto full = std::count_if(detail_.begin(), detail_.end(), [](const auto& pair) {
            return pair.second.image.image != VK_NULL_HANDLE;
        });
        log::debug("character texture streaming: {} of {} slots at full detail", full, detail_.size());
    }
    for (auto& kv : detail_) kv.second.image.destroy(d, vk_.allocator());
    for (auto& t : textures_) t.destroy(d, vk_.allocator());
    for (auto& [m, g] : models_) free_model(g);
    for (auto& b : bones_) b.destroy(vk_.allocator());
    for (auto& b : lamp_buffers_) b.destroy(vk_.allocator());
}

void ActorRenderer::free_model(GpuModel& g) {
    g.vertices.destroy(vk_.allocator());
    g.indices.destroy(vk_.allocator());
}

void ActorRenderer::retire_model(GpuModel& g) {
    Buffer vertices = std::exchange(g.vertices, Buffer{});
    Buffer indices = std::exchange(g.indices, Buffer{});
    vk_.retire([allocator = vk_.allocator(), vertices, indices]() mutable {
        vertices.destroy(allocator);
        indices.destroy(allocator);
    });
}

void ActorRenderer::forget_preview_mesh(const assets::CharacterMesh& mesh) {
    if (scene_) return;
    if (auto it = models_.find(&mesh); it != models_.end()) {
        retire_model(it->second);
        models_.erase(it);
        stats_.models = models_.size();
    }
}

ActorRenderer::Kept::~Kept() {
    if (!vk || (models.empty() && textures.empty())) return;
    vk->wait_idle();
    for (auto& t : textures) t.destroy(vk->device(), vk->allocator());
    for (auto& kv : models) {
        kv.second.vertices.destroy(vk->allocator());
        kv.second.indices.destroy(vk->allocator());
    }
}

namespace {

// The texture slots a mesh's parts draw with.
template <class Parts, class Fn>
void for_each_slot(const Parts& parts, Fn&& fn) {
    for (const auto& part : parts)
        for_each_part_texture_slot(part, fn);
}

} // namespace

std::unique_ptr<ActorRenderer::Kept> ActorRenderer::release_kept() {
    stop_dresser(); // before the next zone's library is made (CharacterArchiveCache::library_for_zone)
    vk_.wait_idle();
    for (auto& kv : detail_) kv.second.image.destroy(vk_.device(), vk_.allocator());
    detail_.clear();
    auto kept = std::make_unique<Kept>();
    kept->vk = &vk_;
    // Only what the libraries' shared cache holds can be handed out the same in another zone (a zone archive's model
    // or texture never is), and of it only what was drawn here: memory stays about one zone's worth.
    std::unordered_map<const assets::CharacterMesh*, const assets::CharacterModel*> default_of;
    for (const auto& kv : default_meshes_)
        if (kv.second) default_of.emplace(kv.second.get(), kv.first);
    std::unordered_set<std::uint32_t> slots{0};
    for (auto& kv : models_) {
        const assets::CharacterMesh* mesh = kv.first;
        GpuModel& g = kv.second;
        auto d = default_of.find(mesh);
        const bool shared = d != default_of.end() ? model_refs_.contains(d->second) && library_->shares(d->second)
                                                  : mesh_refs_.contains(mesh) && library_->shares(mesh);
        if (!g.used || !shared || g.capacity_blocked) {
            free_model(g);
            continue;
        }
        for_each_slot(g.parts, [&](std::uint32_t t) { slots.insert(t); });
        g.used = false;
        if (d != default_of.end()) {
            kept->default_meshes.emplace(d->second, default_meshes_[d->second]);
            kept->model_refs.emplace(d->second, model_refs_[d->second]);
        } else {
            kept->mesh_refs.emplace(mesh, mesh_refs_[mesh]);
        }
        kept->models.emplace(mesh, std::move(g));
    }
    for (std::uint32_t i = 1; i < textures_.size(); ++i)
        if (!slots.contains(i)) textures_[i].destroy(vk_.device(), vk_.allocator());
    // A texture that did not load (slot 0) is tried again in the next zone.
    for (auto& kv : texture_slots_)
        if (kv.second.slot != 0 && slots.contains(kv.second.slot)) kept->texture_slots.insert(kv);
    kept->textures = std::move(textures_);
    textures_.clear();
    texture_slots_.clear();
    free_textures_.clear();
    models_.clear();
    mesh_refs_.clear();
    default_meshes_.clear();
    model_refs_.clear();
    spawns_.clear();
    looks_.clear();
    claims_.reset();
    pending_transforms_.clear();
    by_spawn_.clear();
    item_swaps_.clear();
    prepared_.clear();
    prepared_ids_.clear();
    last_draws_.clear();
    hand_pose_.reset();
    undrawn_transforms_.clear();
    current_render_frame_ = 0;
    bone_cache_.clear();
    return kept;
}

void ActorRenderer::adopt(Kept& kept) {
    textures_ = std::move(kept.textures);
    texture_slots_ = std::move(kept.texture_slots);
    models_ = std::move(kept.models);
    mesh_refs_ = std::move(kept.mesh_refs);
    default_meshes_ = std::move(kept.default_meshes);
    model_refs_ = std::move(kept.model_refs);
    kept.textures.clear();
    kept.texture_slots.clear();
    kept.models.clear();
    kept.mesh_refs.clear();
    kept.default_meshes.clear();
    kept.model_refs.clear();
    // This zone's own archives may give a texture or a mesh another look: those are read and built again.
    std::unordered_set<std::uint32_t> stale;
    for (auto it = texture_slots_.begin(); it != texture_slots_.end();) {
        if (library_->unaffected(it->second.lookups)) {
            ++it;
            continue;
        }
        stale.insert(it->second.slot);
        it = texture_slots_.erase(it);
    }
    std::unordered_map<const assets::CharacterMesh*, const assets::CharacterModel*> default_of;
    for (const auto& kv : default_meshes_)
        if (kv.second) default_of.emplace(kv.second.get(), kv.first);
    std::unordered_set<std::uint32_t> slots{0};
    for (auto it = models_.begin(); it != models_.end();) {
        const assets::CharacterMesh* mesh = it->first;
        auto d = default_of.find(mesh);
        bool keep = d != default_of.end() ? library_->shares(d->second) : library_->shares(mesh);
        for_each_slot(it->second.parts, [&](std::uint32_t t) { keep = keep && !stale.contains(t); });
        if (keep) {
            for_each_slot(it->second.parts, [&](std::uint32_t t) { slots.insert(t); });
            ++it;
            continue;
        }
        free_model(it->second);
        if (d != default_of.end()) {
            default_meshes_.erase(d->second);
            model_refs_.erase(d->second);
        } else {
            mesh_refs_.erase(mesh);
        }
        it = models_.erase(it);
    }
    for (std::uint32_t i = 1; i < textures_.size(); ++i) {
        if (!slots.contains(i)) textures_[i].destroy(vk_.device(), vk_.allocator());
        if (!textures_[i].image) free_textures_.push_back(i);
    }
    std::erase_if(texture_slots_, [&](const auto& kv) { return !slots.contains(kv.second.slot); });
    for (const auto& [key, entry] : texture_slots_)
        if (entry.source) detail_[entry.slot].source = entry.source;
    // Lowest first: the array's end stays free for the descriptor writes.
    std::sort(free_textures_.rbegin(), free_textures_.rend());
    stats_.models = models_.size();
    log::info("character models kept from the last zone: {} meshes, {} textures", models_.size(),
              textures_.size() - 1 - free_textures_.size());
}

void ActorRenderer::create_view_sets() {
    const VkDevice d = vk_.device();
    VkDescriptorSetLayoutBinding binding{};
    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 1;
    li.pBindings = &binding;
    check_created(vkCreateDescriptorSetLayout(d, &li, nullptr, &view_set_layout_), view_set_layout_,
                  "vkCreateDescriptorSetLayout (actor views)");
    view_buffers_ = std::make_unique<FrameBuffers>(vk_, VkDeviceSize{kActorViewStride} * kMaxActorViews,
                                                   VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, VkContext::kFramesInFlight};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = VkContext::kFramesInFlight;
    pi.poolSizeCount = 1;
    pi.pPoolSizes = &size;
    check_created(vkCreateDescriptorPool(d, &pi, nullptr, &view_pool_), view_pool_,
                  "vkCreateDescriptorPool (actor views)");
    std::array<VkDescriptorSetLayout, VkContext::kFramesInFlight> layouts;
    layouts.fill(view_set_layout_);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = view_pool_;
    ai.descriptorSetCount = VkContext::kFramesInFlight;
    ai.pSetLayouts = layouts.data();
    vk_check(vkAllocateDescriptorSets(d, &ai, view_sets_.data()), "vkAllocateDescriptorSets (actor views)");
    for (std::uint32_t slot = 0; slot < VkContext::kFramesInFlight; ++slot) {
        // One record's range; bind_view's dynamic offset picks the record.
        VkDescriptorBufferInfo info{view_buffers_->buffer(slot), 0, sizeof(ActorView)};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = view_sets_[slot];
        w.dstBinding = 0;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        w.pBufferInfo = &info;
        vkUpdateDescriptorSets(d, 1, &w, 0, nullptr);
    }
}

bool ActorRenderer::bind_view(const FrameInfo& frame, const ActorView& view) {
    if (views_frame_ != vk_.frames_begun()) {
        views_frame_ = vk_.frames_begun();
        views_used_ = 0;
    }
    // Passes after each other with the same view (opaque then translucent, a light's six faces) share its record.
    const bool same = views_used_ > 0 && std::memcmp(&last_view_, &view, sizeof(ActorView)) == 0;
    if (!same) {
        if (views_used_ == kMaxActorViews) {
            if (!views_full_reported_) {
                log::warn("actor view table full ({} views this frame): further character passes are not drawn",
                          kMaxActorViews);
                views_full_reported_ = true;
            }
            return false;
        }
        // Written before the frame is submitted, into this frame slot's table, which no frame in flight reads.
        view_buffers_->write(frame.frame_slot, VkDeviceSize{views_used_} * kActorViewStride, &view, sizeof(ActorView));
        last_view_ = view;
        ++views_used_;
    }
    const std::uint32_t offset = (views_used_ - 1) * kActorViewStride;
    vkCmdBindDescriptorSets(frame.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, kViewSet, 1,
                            &view_sets_[frame.frame_slot], 1, &offset);
    return true;
}

void ActorRenderer::write_buffer(std::size_t slot, std::uint32_t binding, VkBuffer buffer) {
    VkDescriptorBufferInfo info{buffer, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = sets_[slot];
    w.dstBinding = binding;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    w.pBufferInfo = &info;
    vkUpdateDescriptorSets(vk_.device(), 1, &w, 0, nullptr);
}

void ActorRenderer::ensure_bones(std::size_t slot, std::uint32_t count) {
    const core::profile::GpuMemoryScope memory(core::profile::GpuMemory::Characters);
    // The scene shader's previous bone matrix is at kMaxBones. A preview only draws the current pose.
    const std::uint32_t matrices = scene_ ? kMaxBones * 2 : preview_capacity(count, kMaxBones, 256);
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = sizeof(glm::mat4) * matrices;
    if (bi.size <= bones_[slot].size) return;
    bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    VmaAllocationCreateInfo ai{};
    ai.usage = VMA_MEMORY_USAGE_AUTO;
    ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo out{};
    Buffer next;
    vk_check(vmaCreateBuffer(vk_.allocator(), &bi, &ai, &next.buffer, &next.allocation, &out), "create bone buffer");
    next.size = bi.size;
    // Before recording any draw of this slot and after its previous frame's fence.
    if (sets_[slot]) write_buffer(slot, 0, next.buffer);
    bones_[slot].destroy(vk_.allocator());
    bones_[slot] = next;
    bones_mapped_[slot] = out.pMappedData;
}

void ActorRenderer::ensure_descriptors(std::size_t slot) {
    // Each slot can grow without waiting for the other slot's commands to finish.
    const auto capacity = scene_ ? max_textures_ :
        preview_capacity(static_cast<std::uint32_t>(textures_.size()), max_textures_, 64);
    if (capacity <= descriptor_capacity_[slot]) return;
    const VkDescriptorPoolSize sizes[] = {
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kActorSetBuffers},
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, capacity},
    };
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.flags = vk_.texture_array_pool_flags();
    pi.maxSets = 1;
    pi.poolSizeCount = 2;
    pi.pPoolSizes = sizes;
    VkDescriptorPool next = VK_NULL_HANDLE;
    const VkDevice d = vk_.device();
    vk_check(vkCreateDescriptorPool(d, &pi, nullptr, &next), "vkCreateDescriptorPool");
    VkDescriptorSetVariableDescriptorCountAllocateInfo vc{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO};
    vc.descriptorSetCount = 1;
    vc.pDescriptorCounts = &capacity;
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.pNext = &vc;
    ai.descriptorPool = next;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &set_layout_;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (const auto result = vkAllocateDescriptorSets(d, &ai, &set); result != VK_SUCCESS) {
        vkDestroyDescriptorPool(d, next, nullptr);
        vk_check(result, "vkAllocateDescriptorSets");
    }
    if (pools_[slot]) vkDestroyDescriptorPool(d, pools_[slot], nullptr);
    pools_[slot] = next;
    sets_[slot] = set;
    descriptor_capacity_[slot] = capacity;
    descriptor_textures_[slot] = 0;
    write_buffer(slot, 0, bones_[slot].buffer);
    write_buffer(slot, 1, lighting_buffers_->buffer(slot));
    if (lamp_buffers_[slot].buffer) write_buffer(slot, kLampRecordsBinding, lamp_buffers_[slot].buffer);
}

void ActorRenderer::create_lamp_buffers() {
    const core::profile::GpuMemoryScope memory(core::profile::GpuMemory::Characters);
    for (std::size_t slot = 0; slot < lamp_buffers_.size(); ++slot) {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = kActorLampBufferBytes;
        bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        VmaAllocationCreateInfo ai{};
        ai.usage = VMA_MEMORY_USAGE_AUTO;
        ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo out{};
        Buffer& buffer = lamp_buffers_[slot];
        check_created(vmaCreateBuffer(vk_.allocator(), &bi, &ai, &buffer.buffer, &buffer.allocation, &out),
                      buffer.buffer, "create actor lamp records");
        buffer.size = bi.size;
        lamp_mapped_[slot] = static_cast<std::byte*>(out.pMappedData);
    }
}

bool ActorRenderer::write_lamp_records(const FrameInfo& frame) {
    static_assert(kActorLampSlots == kMaxBones, "the table holds a record for every bone offset");
    stats_.lamps = {};
    stats_.lamp_ms = 0.0;
    std::byte* mapped = lamp_mapped_[frame.frame_slot];
    if (!mapped || !actor_lamp_records_apply(vk_.scene_options().actor_lamps, frame.particle_lamps != nullptr, lighting_))
        return false;
    const auto t0 = std::chrono::steady_clock::now();
    const ParticleLampGrid& zone = *frame.particle_lamps;
    const ActorLampScene scene = actor_lamp_scene(zone.grid, zone.lights,
                                                  lamp_sum_.linear_colors(zone.lights, lighting_.vision.w),
                                                  frame.shadowed_lamps, lighting_);
    const std::uint32_t used = write_actor_lamp_records(
        lamp_sum_, scene, reinterpret_cast<std::uint32_t*>(mapped), mapped + kActorLampTableBytes, lamp_record_,
        stats_.lamps, [&](auto&& visit) {
            for (const Prepared& p : prepared_)
                if (p.gpu && p.bone_offset < kActorLampSlots) visit(p.center, p.radius, p.bone_offset);
        });
    vk_check(vmaFlushAllocation(vk_.allocator(), lamp_buffers_[frame.frame_slot].allocation, 0,
                                kActorLampTableBytes + sizeof(ActorLampRecord) * used),
             "flush actor lamp records");
    stats_.lamp_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return true;
}

void ActorRenderer::drop_detail(std::uint32_t slot, Detail& detail) {
    if (!detail.image.image) return;
    auto old = std::exchange(detail.image, Texture{});
    vk_.retire([d = vk_.device(), a = vk_.allocator(), old]() mutable { old.destroy(d, a); });
    for (auto& written : descriptor_textures_) written = std::min(written, slot);
}

void ActorRenderer::stream_detail(std::span<const ActorDraw> actors, UploadBatch& upload) {
    // Shared appearances request the nearest wearer's detail. Keep the small texture
    // in textures_ so a failed read or a newly distant crowd always has a valid view.
    if (vk_.frames_begun() >= next_detail_plan_) {
        next_detail_plan_ = vk_.frames_begun() + 12;
        std::vector<std::uint32_t> order;
        order.reserve(detail_.size());
        std::uint64_t resident = 0;
        for (auto& [slot, item] : detail_) {
            item.distance = std::numeric_limits<float>::max();
            if (item.image.image) resident += item.source->file_bytes;
            order.push_back(slot);
        }
        for (std::size_t i = 0; i < actors.size(); ++i) {
            const auto* g = prepared_[i].gpu;
            if (!g) continue;
            const float distance = glm::distance(stream_eye_, actors[i].position);
            for_each_slot(g->parts, [&](std::uint32_t slot) {
                if (auto it = detail_.find(slot); it != detail_.end())
                    it->second.distance = std::min(it->second.distance, distance);
            });
        }
        auto budget = vk_.texture_allowance(true, resident);
        auto priority = [&](unsigned slot) {
            const auto& item = detail_.at(slot);
            return actor_detail_priority(item.distance, item.image.image != VK_NULL_HANDLE);
        };
        std::sort(order.begin(), order.end(), [&](auto a, auto b) {
            return priority(a) == priority(b) ? a < b : priority(a) < priority(b);
        });
        for (auto slot : order) {
            auto& item = detail_.at(slot);
            item.wanted = !item.failed && actor_detail_fits(priority(slot), item.source->file_bytes, budget);
            if (item.wanted) budget -= item.source->file_bytes;
            else drop_detail(slot, item);
        }
    }
    if (detail_read_.valid()) {
        if (detail_read_.wait_for(std::chrono::seconds(0)) != std::future_status::ready ||
            vk_.upload_staging_in_flight() >= VkContext::kMaxStagingInFlight / 2) return;
        // A freed appearance slot may have been reassigned while the read was queued.
        auto found = detail_.find(pending_slot_);
        auto source = std::move(pending_source_);
        std::optional<assets::Image> image;
        try {
            image = detail_read_.get();
        } catch (const std::exception& e) {
            log::warn("character texture read: {}", e.what());
        }
        if (found != detail_.end() && found->second.source == source && found->second.wanted) {
            auto& item = found->second;
            if (!image) {
                item.failed = true;
            } else {
                try {
                    item.image = upload.texture(*image);
                    for (auto& written : descriptor_textures_) written = std::min(written, pending_slot_);
                } catch (const DeviceLost&) {
                    throw;
                } catch (const std::exception& e) {
                    item.failed = true;
                    log::warn("character texture slot {} kept its smaller mips: {}", pending_slot_, e.what());
                }
            }
        }
    }
    float nearest = std::numeric_limits<float>::max();
    for (const auto& [slot, item] : detail_) {
        if (!item.wanted || item.image.image || item.failed || item.distance >= nearest) continue;
        nearest = item.distance;
        pending_slot_ = slot;
        pending_source_ = item.source;
    }
    if (pending_source_)
        detail_read_ = core::file_writer().read([source = pending_source_] { return source->reload(); });
}

void ActorRenderer::rebuild_descriptors(std::uint32_t slot) {
    ensure_descriptors(slot);
    // Only the slot's own set: its last frame's fence has passed (VkContext::begin_frame), while the other slot's
    // frame may still be in flight. The other set takes the new textures when its frame comes round, so a new model
    // no longer waits for the GPU to go idle.
    auto& written = descriptor_textures_[slot];
    if (written == textures_.size()) return;
    std::vector<VkDescriptorImageInfo> infos;
    for (std::uint32_t i = written; i < textures_.size(); ++i) {
        auto view = textures_[i].view;
        if (auto it = detail_.find(i); it != detail_.end() && it->second.image.view) view = it->second.image.view;
        infos.push_back({sampler_, view ? view : textures_[0].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
    }
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = sets_[slot];
    w.dstBinding = kTexturesBinding;
    w.dstArrayElement = written;
    w.descriptorCount = static_cast<std::uint32_t>(infos.size());
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = infos.data();
    vkUpdateDescriptorSets(vk_.device(), 1, &w, 0, nullptr);
    written = static_cast<std::uint32_t>(textures_.size());
    stats_.textures = textures_.size() - free_textures_.size();
}

VkDescriptorSet ActorRenderer::frame_set(const FrameInfo& frame) {
    // Textures are added only by prepare, before the frame's first bind; this catches a frame drawn without one.
    rebuild_descriptors(frame.frame_slot);
    return sets_[frame.frame_slot];
}

std::optional<std::uint32_t> ActorRenderer::add_texture(UploadBatch& upload, const assets::Image& image,
                                                        TextureUse use) {
    const core::profile::GpuMemoryScope memory(core::profile::GpuMemory::Characters);
    if (!free_textures_.empty()) {
        const std::uint32_t slot = free_textures_.back();
        free_textures_.pop_back();
        textures_[slot] = upload.immutable_texture(image, use);
        // Each set takes it when its own frame comes round (rebuild_descriptors).
        for (auto& written : descriptor_textures_) written = std::min(written, slot);
        return slot;
    }
    if (textures_.size() >= max_textures_) return std::nullopt;
    textures_.push_back(upload.immutable_texture(image, use));
    return static_cast<std::uint32_t>(textures_.size() - 1);
}

ActorRenderer::ReadTexture ActorRenderer::read_texture(const assets::CharacterLibrary& library, const TextureRef& ref, bool stream) {
    ReadTexture t;
    {
        assets::CharacterLookups rec; // what the image depends on, for the next zone (adopt)
        const std::string_view archive = ref.item_archive ? *ref.item_archive : std::string_view{};
        if (ref.environment) {
            if (auto data = library.read_file(ref.name, archive)) t.image = assets::decode_environment_as_octahedral(*data);
            if (!t.image) t.error = "missing or invalid environment map";
        } else if (stream && ref.map && !ref.name.starts_with("layers:") && assets::texture_maps_possible()) {
            assets::PackMipSource source;
            t.image = assets::decode_texture_map(ref.name, library.read_file(ref.name, archive), *ref.map, true, {}, &source);
            if (source.drop) t.source = std::make_shared<assets::PackMipSource>(std::move(source));
        } else if (stream && !ref.map && ref.use == TextureUse::OpaqueColor && !ref.masked &&
                   !ref.name.starts_with("layers:")) {
            auto data = library.read_file(ref.name, archive);
            assets::PackMipSource source;
            t.image = assets::decode_game_texture(ref.name, data, {.wld_bmp_rows = true}, &t.error, {}, nullptr, &source);
            if (source.drop) t.source = std::make_shared<assets::PackMipSource>(std::move(source));
        } else {
            t.image = ref.map ? library.texture_map(ref.name, *ref.map, archive)
                              : library.texture(ref.name, ref.masked, &t.error, archive);
        }
        t.lookups = rec.names();
    }
    t.use = ref.map ? TextureUse::Data : ref.use;
    // UploadBatch::texture's CPU half, here: on the worker, the decoding and the mips stay off the main thread.
    if (t.image)
        if (auto prepared = prepare_texture_image(*t.image, t.use)) {
            t.image = std::move(prepared);
            t.use = TextureUse::Data;
        }
    return t;
}

std::uint32_t ActorRenderer::texture_slot(const std::string& name, bool masked, UploadBatch& upload, TextureUse use) {
    MeshPlan none;
    return slot_for({name, masked, use, std::nullopt}, none, upload);
}

std::uint32_t ActorRenderer::map_slot(const std::string& name, assets::TextureMap map, UploadBatch& upload) {
    MeshPlan none;
    return slot_for({name, false, TextureUse::Data, map}, none, upload);
}

std::uint32_t ActorRenderer::slot_for(const TextureRef& ref, MeshPlan& plan, UploadBatch& upload) {
    std::string key = ref.key();
    if (auto it = texture_slots_.find(key); it != texture_slots_.end()) return it->second.slot;
    ReadTexture t;
    if (auto it = plan.textures.find(key); it != plan.textures.end()) {
        t = std::move(it->second);
    } else {
        // Read here: a default mesh, the model viewer's draws, or a look that went back to the worker for its textures
        // kMaxDressFetches times and still misses one.
        const core::profile::Zone timed("character texture on the spot");
        t = read_texture(*library_, ref, stream_actors_);
    }
    if (claims_) claims_->installed(key); // has its slot from here on: no job reads it again
    std::uint32_t slot = 0;
    bool capacity_blocked = false;
    if (ref.map) {
        if (t.image) {
            if (auto added = add_texture(upload, *t.image, t.use)) slot = *added;
            else capacity_blocked = true;
        }
    } else {
        std::optional<std::uint32_t> added = t.image ? add_texture(upload, *t.image, t.use) : std::nullopt;
        if (added) {
            slot = *added;
        } else {
            capacity_blocked = t.image.has_value();
            // Drawn with slot 0 (plain white), which shows as an untextured grey model: say why, once per texture.
            ++stats_.missing_textures;
            log::warn("character texture {}: {}", key, t.image ? "texture array full" : t.error);
        }
    }
    if (slot && t.source) {
        detail_[slot].source = t.source;
        next_detail_plan_ = 0;
    }
    texture_slots_.emplace(std::move(key), TextureSlot{slot, std::move(t.lookups), capacity_blocked, std::move(t.source)});
    return slot;
}

const assets::CharacterMesh& ActorRenderer::default_mesh(const assets::CharacterModel& model) {
    auto& m = default_meshes_[&model];
    if (!m) {
        assets::CharacterMesh mesh = model.default_mesh();
        assets::add_character_tangents(model, mesh);
        m = std::make_shared<const assets::CharacterMesh>(std::move(mesh));
    }
    return *m;
}

ActorRenderer::MeshPlan ActorRenderer::plan_mesh(const assets::CharacterMesh& model) {
    MeshPlan plan;
    plan.equipment = equipment_boxes(model);
    plan.bones = bone_boxes(model.vertices);
    plan.vertices = actor_vertex_bytes(model);
    plan.parts = plan_actor_parts(model);
    return plan;
}

const ActorRenderer::GpuModel* ActorRenderer::gpu_model(const assets::CharacterMesh& model, UploadBatch& upload) {
    if (auto it = models_.find(&model); it != models_.end()) {
        it->second.used = true;
        it->second.last_frame = vk_.frames_begun();
        it->second.last_ms = now_ms_;
        return &it->second;
    }
    // A bare body-less skeleton (race 127's IVM holding nothing) has nothing to install: not planned every frame.
    if (model.parts.empty()) return nullptr;
    MeshPlan plan = plan_mesh(model);
    return install(model, plan, upload);
}

const ActorRenderer::GpuModel* ActorRenderer::install(const assets::CharacterMesh& model, MeshPlan& plan,
                                                      UploadBatch& upload) {
    const core::profile::GpuMemoryScope memory(core::profile::GpuMemory::Characters);
    if (auto it = models_.find(&model); it != models_.end()) {
        it->second.used = true;
        it->second.last_frame = vk_.frames_begun();
        it->second.last_ms = now_ms_;
        return &it->second;
    }
    // A skeletal actor with no mesh of its own (race 127's IVM) dresses to an empty mesh when it holds no item.
    // Nothing to put on the GPU: no buffers, no draw calls. Its spawn is still an actor's (drawn_ includes it). A mesh
    // whose parts all have invisible materials is still installed (with no draws), so it stays cached.
    if (model.parts.empty()) return nullptr;
    GpuModel g;
    g.equipment = std::move(plan.equipment);
    g.bones = std::move(plan.bones);
    const auto resolve = [&](const TextureRef& ref) {
        const auto slot = slot_for(ref, plan, upload);
        g.capacity_blocked = g.capacity_blocked || texture_slots_.at(ref.key()).capacity_blocked;
        return slot;
    };
    for (auto& pp : plan.parts) g.parts.push_back(resolve_actor_part(pp, resolve));
    std::stable_sort(g.parts.begin(), g.parts.end(), [](const Part& a, const Part& b) { return a.pass < b.pass; });
    g.pass_offsets = pass_offsets_of(g.parts);
    g.shadow_draws = actor_shadow_draws(g.parts);
    g.hides_parts = std::any_of(g.parts.begin(), g.parts.end(), [](const Part& part) { return part.animation != nullptr; });
    g.used = true;
    g.last_frame = vk_.frames_begun();
    g.last_ms = now_ms_;
    g.vertices = upload.buffer(plan.vertices, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    g.indices = upload.buffer(std::as_bytes(std::span(model.indices)), VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    stats_.models = models_.size() + 1;
    return &models_.emplace(&model, std::move(g)).first->second;
}

template <class Fn>
void ActorRenderer::for_each_texture(const MeshPlan& plan, Fn&& fn) {
    for (const auto& pp : plan.parts) {
        for (const auto& frame : pp.frames) fn(frame);
        if (pp.texture2) fn(*pp.texture2);
        fn(pp.normal);
        fn(pp.rough);
        if (pp.native_normal) fn(*pp.native_normal);
        if (pp.auxiliary_surface) fn(*pp.auxiliary_surface);
        if (pp.coverage) fn(*pp.coverage);
        if (pp.secondary) fn(*pp.secondary);
    }
}

ActorRenderer::MissingTextures ActorRenderer::missing_textures(const MeshPlan& plan) const {
    MissingTextures missing;
    std::unordered_set<std::string> seen;
    for_each_texture(plan, [&](const TextureRef& ref) {
        std::string key = ref.key();
        if (texture_slots_.contains(key) || plan.textures.contains(key)) return;
        const bool claimed = claims_ && claims_->pending(key);
        if (seen.insert(std::move(key)).second) (claimed ? missing.claimed : missing.unclaimed).push_back(ref);
    });
    return missing;
}

ActorRenderer::Dressing ActorRenderer::dress_off_thread(const assets::CharacterLibrary& library,
                                                        std::shared_ptr<const assets::CharacterModel> model,
                                                        const game::Appearance& appearance,
                                                        std::shared_ptr<TextureClaims> claims,
                                                        std::shared_ptr<const assets::CharacterMesh> cached, bool stream) {
    core::profile::Steps steps;
    steps.next("character dress");
    Dressing d;
    d.held = ClaimHold(std::move(claims));
    d.model = std::move(model);
    d.appearance = appearance;
    // Texture capacity recovery may have dropped only the GPU copy. Keep the exact mesh the look
    // already owns, including a fallback body that the library's dress cache does not hold.
    d.mesh = cached ? std::move(cached) : library.dress(*d.model, appearance);
    if (!d.mesh) {
        // A failed appearance still gets the model's default body. Preparing even that body can read a
        // full set of textures, so do it here, never as a side effect of posing an actor on the frame.
        auto body = d.model->default_mesh();
        assets::add_character_tangents(*d.model, body);
        d.mesh = std::make_shared<const assets::CharacterMesh>(std::move(body));
    }
    d.plan = plan_mesh(*d.mesh);
    steps.next("character textures");
    std::vector<const TextureRef*> refs;
    std::vector<std::string> keys;
    auto need = [&](const TextureRef& ref) {
        refs.push_back(&ref);
        keys.push_back(ref.key());
    };
    for_each_texture(*d.plan, need);
    // All claimed before the first is read (ClaimHold::claim_all): other jobs run beside this one.
    for (const std::size_t i : d.held.claim_all(keys))
        d.plan->textures.emplace(std::move(keys[i]), read_texture(library, *refs[i], stream));
    return d;
}

ActorRenderer::Dressing ActorRenderer::fetch_textures(const assets::CharacterLibrary& library, Dressing d,
                                                      const std::vector<TextureRef>& refs, bool stream) {
    const core::profile::Zone timed("character textures again");
    std::vector<std::string> keys;
    keys.reserve(refs.size());
    for (const auto& ref : refs) keys.push_back(ref.key());
    // Claimed where they can be, so later jobs leave them to this one. One claimed elsewhere is read all the same: this
    // look waited for it long enough, or it was free a moment ago. Whichever is installed first gets the slot.
    d.held.claim_all(keys);
    for (std::size_t i = 0; i < refs.size(); ++i)
        d.plan->textures.emplace(std::move(keys[i]), read_texture(library, refs[i], stream));
    return d;
}

bool ActorRenderer::textures_ready(std::uint32_t id, Dressing& d, core::JobPriority priority) {
    MissingTextures missing = missing_textures(*d.plan);
    switch (dress_step(!missing.unclaimed.empty(), !missing.claimed.empty(), d.deferred, d.fetches)) {
    case DressStep::Install: return true;
    case DressStep::Wait:
        ++d.deferred;
        ++stats_.awaiting_textures;
        d.deferred_frame = current_render_frame_;
        return false;
    case DressStep::Fetch: break;
    }
    ++d.fetches;
    auto refs = std::move(missing.unclaimed);
    if (d.deferred >= kMaxDressDefer)
        refs.insert(refs.end(), std::make_move_iterator(missing.claimed.begin()),
                    std::make_move_iterator(missing.claimed.end()));
    dresser_->redo(id, [library = library_, look = std::make_shared<Dressing>(std::move(d)), refs = std::move(refs),
                        stream = stream_actors_] {
        return fetch_textures(*library, std::move(*look), refs, stream);
    }, priority);
    return false;
}

void ActorRenderer::request_dress(std::uint32_t id, const std::shared_ptr<const assets::CharacterModel>& model,
                                  const game::Appearance& appearance, core::JobPriority priority,
                                  std::shared_ptr<const assets::CharacterMesh> cached) {
    if (!dresser_) {
        claims_ = std::make_shared<TextureClaims>();
        for (const auto& kv : texture_slots_) claims_->installed(kv.first); // the textures kept from the last zone
        dresser_ = std::make_unique<ActorDressQueue<Dressing>>(ready_);
        dresser_->set_helpers(dress_helpers_);
    }
    // The job holds its own references (the library, the model, the claims), never the renderer.
    dresser_->submit(id, model, appearance, [library = library_, model, appearance, claims = claims_, cached, stream = stream_actors_] {
        return dress_off_thread(*library, model, appearance, claims, cached, stream);
    }, priority);
}

void ActorRenderer::set_dress_helpers(bool loading) {
    const core::WorkerPool* pool = core::workers();
    dress_helpers_ = loading && pool ? dress_helper_count(pool->workers()) : 0;
    if (dresser_) dresser_->set_helpers(dress_helpers_);
}

void ActorRenderer::stop_dresser() {
    model_queue_.stop();
    dresser_.reset(); // joins its worker and waits for its helpers
    ready_.clear();
}

void ActorRenderer::evict_idle_looks() {
    if (static_cast<std::uint32_t>(now_ms_ - last_look_sweep_ms_) < kLookSweepMs) return;
    last_look_sweep_ms_ = now_ms_;
    // A look a spawn's state wears stays, a hidden spawn's too (worn_meshes).
    const auto worn = worn_meshes(spawns_);
    const std::uint64_t frame = vk_.frames_begun();
    std::size_t evicted = 0;
    for (auto it = looks_.begin(); it != looks_.end();) {
        std::erase_if(it->second.looks, [&](const auto& look) {
            const assets::CharacterMesh* mesh = look.second.get();
            if (!mesh || worn.contains(mesh)) return false; // a null look (the default geometry) costs nothing
            if (auto g = models_.find(mesh); g != models_.end()) {
                if (!look_idle(g->second.last_frame, g->second.last_ms, frame, now_ms_, VkContext::kFramesInFlight))
                    return false;
                // Clock age selects the cache entry; the GPU completion point,
                // rather than a count of begun frames, governs destruction.
                retire_model(g->second);
                models_.erase(g);
            }
            mesh_refs_.erase(mesh);
            ++evicted;
            return true;
        });
        it = it->second.looks.empty() ? looks_.erase(it) : std::next(it);
    }
    // Texture slots are reclaimed after an eviction; a capacity retry is tried every sweep while slots are free.
    if (evicted || !free_textures_.empty()) evict_unused_textures(evicted != 0);
    if (evicted) {
        stats_.models = models_.size();
        log::debug("freed {} idle appearances ({} meshes on the GPU)", evicted, models_.size());
    }
}

void ActorRenderer::evict_unused_textures(bool reclaim_first) {
    auto reclaim = [&] {
        const auto used = model_texture_slots(models_);
        for (auto it = texture_slots_.begin(); it != texture_slots_.end();) {
            if (it->second.slot == 0 || used.contains(it->second.slot)) {
                ++it;
                continue;
            }
            if (claims_) claims_->evicted(it->first);
            it = texture_slots_.erase(it);
        }
        for (std::uint32_t slot = 1; slot < textures_.size(); ++slot) {
            if (!textures_[slot].image || used.contains(slot)) continue;
            if (auto at = detail_.find(slot); at != detail_.end()) {
                drop_detail(slot, at->second);
                detail_.erase(at);
            }
            Texture old = std::exchange(textures_[slot], Texture{});
            // Each descriptor set is rewritten only after its frame fence. Older
            // frames keep the old image alive through this completion point, even
            // when a subsequent upload reuses the numeric slot immediately.
            vk_.retire([device = vk_.device(), allocator = vk_.allocator(), old]() mutable {
                old.destroy(device, allocator);
            });
            free_textures_.push_back(slot);
            for (auto& written : descriptor_textures_) written = std::min(written, slot);
        }
    };
    if (reclaim_first) reclaim();
    if (std::none_of(models_.begin(), models_.end(), [](const auto& kv) { return kv.second.capacity_blocked; })) {
        stats_.textures = textures_.size() - free_textures_.size();
        return;
    }
    // A worn model dropped here goes back through the worker and the install budget.
    const auto worn = worn_meshes(spawns_);
    if (retry_capacity_blocked_textures(models_, worn, kMaxWornRetries, texture_slots_, !free_textures_.empty(),
            [this](GpuModel& model) { retire_model(model); },
            [this](const std::string& key) { if (claims_) claims_->evicted(key); })) {
        // The invalidated models may have owned successful uploads too. They
        // are no longer referenced; make that capacity available for the retry.
        reclaim();
    }
    stats_.textures = textures_.size() - free_textures_.size();
}

const std::shared_ptr<const assets::CharacterMesh>* ActorRenderer::applied_look(const assets::CharacterModel& model,
                                                                                const game::Appearance& a) const {
    auto it = looks_.find(&model);
    if (it == looks_.end()) return nullptr;
    for (const auto& [look, mesh] : it->second.looks)
        if (look == a) return &mesh;
    return nullptr;
}

void ActorRenderer::set_spawn_model(std::uint32_t spawn_id, std::shared_ptr<const assets::CharacterModel> model) {
    if (!model) {
        by_spawn_.erase(spawn_id);
        return;
    }
    ModelChoice c;
    c.model = std::move(model);
    c.actor = true;
    by_spawn_.insert_or_assign(spawn_id, std::move(c));
}

void ActorRenderer::set_item_swap(std::uint32_t from, std::uint32_t to) {
    if (to == 0) item_swaps_.erase(from);
    else item_swaps_.insert_or_assign(from, to);
}

void ActorRenderer::swap_held_items(game::Appearance& look,
                                    const std::unordered_map<std::uint32_t, std::uint32_t>& swaps) {
    if (swaps.empty()) return;
    for (const std::size_t slot : {std::size_t{7}, std::size_t{8}}) // the primary and secondary item models
        if (const auto it = swaps.find(look.material[slot]); it != swaps.end()) look.material[slot] = it->second;
}

std::optional<ActorRenderer::ModelChoice> ActorRenderer::lookup_model(const game::Spawn& spawn, bool defer,
                                                                     core::JobPriority urgency) {
    if (!by_spawn_.empty())
        if (const auto it = by_spawn_.find(spawn.id); it != by_spawn_.end()) return it->second;
    return model_queue_.lookup_spawn(library_, height_tables_, spawn, defer, urgency);
}

void ActorRenderer::poll_models(const std::shared_ptr<const game::HeightTables>& tables) {
    height_tables_ = tables;
    model_queue_.poll();
}

void ActorRenderer::pose_bones(const ActorDraw& a, std::vector<assets::BonePose>& local,
                               std::vector<assets::BonePose>& previous, std::vector<glm::mat4>& world) {
    pose_actor(*a.model, pose_input(a), local, previous, world);
}

std::vector<std::string> ActorRenderer::describe_animation(std::uint32_t id) const {
    auto it = last_draws_.find(id);
    if (it == last_draws_.end() || !it->second.model) return {};
    return describe_pose(*it->second.model, pose_input(it->second));
}

std::string ActorRenderer::trace_animation(std::uint32_t id) const {
    auto it = last_draws_.find(id);
    if (it == last_draws_.end() || !it->second.model) return {};
    const ActorDraw& a = it->second;
    std::string line;
    for (const auto& part : describe_clips(*a.model, pose_input(a))) line += part + "; ";
    return line + std::format("at ({:.2f}, {:.2f}, {:.2f}) heading {:.3f}", a.position.x, a.position.y, a.position.z,
                              a.yaw);
}

static float rest_radius(const assets::CharacterModel& model) {
    return std::max(model.bounding_radius,
                    glm::length(glm::max(glm::abs(model.bounds_min), glm::abs(model.bounds_max))));
}

float ActorRenderer::bound_radius(const assets::CharacterModel& model, const assets::CharacterMesh* mesh) {
    float r = rest_radius(model);
    if (model.hover) r = std::max(r, model.hover->reach);
    return mesh ? std::max(r, mesh->held_reach) : r;
}

float ActorRenderer::inside_radius(const ActorDraw& a) {
    // A light in the empty space below a hovering actor is outside its body.
    return a.model ? rest_radius(*a.model) * a.scale : 0.0f;
}

bool ActorRenderer::casts_point_shadow(const glm::vec3& light, float light_radius, const glm::vec3& center,
                                       float radius, float inside, bool skip_around) {
    const float gap = glm::length(center - light);
    return gap < light_radius + radius && !(skip_around && gap < inside);
}

static float draw_scale(const ActorDraw& a) {
    float scale = a.scale;
    if (a.attached) {
        // A rider is drawn in its mount's seat bone frame (instance_matrix), which may turn under a non-uniformly
        // scaled parent (an EQG seat), so its columns need not be perpendicular: the Frobenius norm of the 3x3 part
        // bounds how far it stretches any length (its largest singular value) from above.
        const glm::mat3 frame(a.parent);
        scale = std::sqrt(glm::dot(frame[0], frame[0]) + glm::dot(frame[1], frame[1]) + glm::dot(frame[2], frame[2]));
    }
    return scale;
}

float ActorRenderer::draw_radius(const ActorDraw& a) {
    return a.model ? bound_radius(*a.model, a.mesh) * draw_scale(a) : 0.0f;
}

std::vector<ActorRenderer::EquipmentBox> ActorRenderer::equipment_boxes(const assets::CharacterMesh& mesh) {
    if (!(mesh.held_reach > 0.0f) || mesh.first_held_vertex >= mesh.vertices.size()) return {};
    // Empty where a vertex cannot be bounded: the full clip bound stays.
    return bone_boxes(std::span(mesh.vertices).subspan(mesh.first_held_vertex));
}

float ActorRenderer::posed_radius(std::span<const EquipmentBox> boxes, std::span<const glm::mat4> bones,
                                  glm::vec3 center, float body, float broad) {
    if (boxes.empty() || broad <= body) return broad;
    float squared = body * body;
    for (const auto& box : boxes) {
        if (box.bone >= bones.size()) return broad;
        // Use the final skin palette, including inverse binds, mounted frames and any moving item bones.
        const auto& m = bones[box.bone];
        const auto offset = glm::vec3(m * glm::vec4((box.hi + box.lo) * 0.5f, 1.0f)) - center;
        const auto half = (box.hi - box.lo) * 0.5f;
        const auto extent = glm::abs(glm::vec3(m[0])) * half.x + glm::abs(glm::vec3(m[1])) * half.y +
                            glm::abs(glm::vec3(m[2])) * half.z;
        const auto corner = glm::abs(offset) + extent;
        const float d = glm::dot(corner, corner);
        if (!std::isfinite(d)) return broad;
        squared = std::max(squared, d);
    }
    return std::min(broad, std::sqrt(squared));
}

bool ActorRenderer::spawn_bounds(std::uint32_t id, glm::vec3& origin, float& radius) const {
    auto it = last_draws_.find(id);
    if (it == last_draws_.end() || !it->second.model) return false;
    origin = it->second.position;
    radius = draw_radius(it->second);
    return true;
}

const assets::CharacterModel* ActorRenderer::drawn_model(std::uint32_t id) const {
    auto it = last_draws_.find(id);
    return it == last_draws_.end() ? nullptr : it->second.model;
}

float ActorRenderer::drawn_alpha(std::uint32_t id) const {
    auto it = last_draws_.find(id);
    if (it == last_draws_.end() || !it->second.model || !std::isfinite(it->second.alpha)) return 0.0f;
    return std::clamp(it->second.alpha, 0.0f, 1.0f);
}

void ActorRenderer::set_debug_clip(std::uint32_t id, std::shared_ptr<const assets::AnimationClip> clip,
                                   const assets::CharacterModel* model) {
    if (!clip) {
        debug_clips_.erase(id);
        return;
    }
    debug_clips_kept_.push_back(clip);
    debug_clips_[id] = DebugClip{std::move(clip), model, true};
}

const assets::CharacterModel* ActorRenderer::spawn_model(std::uint32_t id) const {
    if (const assets::CharacterModel* m = drawn_model(id)) return m;
    auto it = spawns_.find(id);
    return it == spawns_.end() ? nullptr : it->second.model.get();
}

const assets::CharacterMesh* ActorRenderer::drawn_mesh(std::uint32_t id) const {
    auto it = last_draws_.find(id);
    return it == last_draws_.end() ? nullptr : it->second.mesh;
}

bool ActorRenderer::drawn_standing(std::uint32_t id) const {
    auto it = last_draws_.find(id);
    return it != last_draws_.end() && standing(it->second);
}

bool ActorRenderer::drawn_playing(std::uint32_t id, std::string_view code, float& time) const {
    auto it = last_draws_.find(id);
    return it != last_draws_.end() && playing(it->second, code, time);
}

bool ActorRenderer::takes_clip_looks(const ActorDraw& a) { return actor_takes_clip_looks(a); }

bool ActorRenderer::clip_names_part(const ActorDraw& a, const assets::MaterialAnimation* animation) {
    return actor_clip_names_part(a, animation);
}

bool ActorRenderer::drawn_clip(std::uint32_t id, const assets::AnimationClip*& clip, float& time, bool& loop,
                               float& scale, std::optional<assets::SequenceBlend>& from) const {
    auto it = last_draws_.find(id);
    if (it == last_draws_.end() || !it->second.clip) return false;
    const ActorDraw& a = it->second;
    clip = a.clip;
    time = a.time;
    loop = a.loop;
    scale = a.scale;
    from = assets::clip_blend_from(a.previous_clip, a.previous_time, a.previous_loop, a.blend);
    return true;
}

bool ActorRenderer::effect_bone(std::uint32_t id, int bone, glm::mat4& world) const {
    if (auto* a = hand_pose(id))
        return cached_bone_world(*a, bone, bone_cache_[id], bone_local_, bone_previous_, world);
    return drawn_bone(id, bone, world);
}

bool ActorRenderer::drawn_bone(std::uint32_t id, int bone, glm::mat4& world) const {
    auto it = last_draws_.find(id);
    if (it == last_draws_.end()) return false;
    const ActorDraw& a = it->second;
    if (!a.model || !a.clip || bone < 0) return false;
    // Posed once until this spawn is drawn again.
    return cached_bone_world(a, bone, bone_cache_[id], bone_local_, bone_previous_, world);
}

bool ActorRenderer::cached_bone_world(const ActorDraw& a, int bone, BonePoseCache& c,
                                      std::vector<assets::BonePose>& local, std::vector<assets::BonePose>& previous,
                                      glm::mat4& world) {
    if (!a.model || !a.clip || bone < 0) return false;
    if (!c.valid) {
        pose_bones(a, local, previous, c.bones);
        c.instance = instance_matrix(a);
        c.valid = true;
    }
    if (static_cast<std::size_t>(bone) >= c.bones.size()) return false;
    world = c.instance * c.bones[static_cast<std::size_t>(bone)];
    return true;
}

bool ActorRenderer::drawn_transform(std::uint32_t id, glm::mat4& world) const {
    auto it = last_draws_.find(id);
    if (it == last_draws_.end() || !it->second.model) return false;
    world = instance_matrix(it->second);
    return true;
}

bool ActorRenderer::current_render_transform(std::uint32_t id, std::uint64_t frame, glm::mat4& world) const {
    return render_attempt_transform(last_draws_, undrawn_transforms_, current_render_frame_, vk_.frames_begun(), id,
                                    frame, world);
}

bool ActorRenderer::pending_render_transform(std::uint32_t id, std::uint64_t frame) const {
    return frame && frame == current_render_frame_ && frame == vk_.frames_begun() && pending_transforms_.contains(id);
}

bool ActorRenderer::render_attempt_transform(const std::unordered_map<std::uint32_t, ActorDraw>& drawn,
                                             const std::unordered_map<std::uint32_t, glm::mat4>& undrawn,
                                             std::uint64_t prepared_frame, std::uint64_t frames_begun,
                                             std::uint32_t id, std::uint64_t frame, glm::mat4& world) {
    if (!frame || frame != prepared_frame || frame != frames_begun) return false;
    if (const auto it = drawn.find(id); it != drawn.end() && it->second.model) {
        world = instance_matrix(it->second);
        return true;
    }
    const auto it = undrawn.find(id);
    if (it == undrawn.end()) return false;
    world = it->second;
    return true;
}

ActorDraw ActorRenderer::render_pose(const game::Spawn& spawn, const assets::CharacterModel& model,
                                    const game::HeightTables* tables) {
    return actor_spawn_draw(spawn, model, tables);
}

bool ActorRenderer::name_position(const ActorDraw& actor, glm::vec3& position) {
    glm::mat4 world;
    if (!actor.model || !bone_world(actor, actor.model->name_bone, world)) return false;
    position = glm::vec3(world[3]);
    return true;
}

bool ActorRenderer::drawn_name_position(std::uint32_t id, glm::vec3& position) const {
    // name_position's bone, through drawn_bone's pose kept for the frame.
    const assets::CharacterModel* model = drawn_model(id);
    glm::mat4 world;
    if (!model || !drawn_bone(id, model->name_bone, world)) return false;
    position = glm::vec3(world[3]);
    return true;
}

bool ActorRenderer::rider_top(const ActorDraw& a, glm::vec3& top) {
    if (!a.attached || !a.model) return false;
    top = glm::vec3(a.parent * glm::vec4(0.0f, 0.0f, a.model->bounds_max.z, 1.0f));
    return true;
}

bool ActorRenderer::drawn_rider_top(std::uint32_t id, glm::vec3& top) const {
    auto it = last_draws_.find(id);
    return it != last_draws_.end() && rider_top(it->second, top);
}

bool ActorRenderer::spawn_pose(std::uint32_t id, SpawnPose& out) const {
    out = {};
    auto it = last_draws_.find(id);
    if (it == last_draws_.end() || !it->second.model || !it->second.clip) return false;
    const ActorDraw& a = it->second;
    const auto& m = *a.model;
    const assets::CharacterMesh* mesh = a.mesh;
    if (!mesh) {
        auto d = default_meshes_.find(a.model);
        if (d == default_meshes_.end() || !d->second) return false;
        mesh = d->second.get();
    }
    return actor_spawn_pose(m, *mesh, pose_input(a), instance_matrix(a), out);
}

bool ActorRenderer::spawn_local_triangles(std::uint32_t id, std::vector<glm::vec3>& out) const {
    out.clear();
    auto at = last_spawn_poses_.find(id);
    SpawnPose pose;
    if (at == last_spawn_poses_.end() || !spawn_pose(id, pose)) return false;
    actor_local_triangles(pose, at->second.first, at->second.second, out);
    return true;
}

ActorPassRange actor_phase_passes(ActorPhase phase) {
    switch (phase) {
    case ActorPhase::Opaque: return {0, 1};
    case ActorPhase::Translucent: return {1, 3};
    case ActorPhase::All: break;
    }
    return {0, 3};
}

void ActorRenderer::draw(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera_pos,
                         const game::ViewDistance& view, std::span<const ActorDraw> actors) {
    stream_eye_ = camera_pos;
    prepare(frame, actors);
    record(frame, view_proj, camera_pos, view);
}

void ActorRenderer::prepare(const FrameInfo& frame, std::span<const ActorDraw> actors) {
    // The modern model viewer prepares shadow casters before draw_prepared receives the camera.
    if (lighting_.camera.w > 0.0f) stream_eye_ = glm::vec3(lighting_.camera);
    prepared_ids_.clear();
    UploadBatch upload(vk_);
    prepare(frame, actors, upload);
}

void ActorRenderer::prepare(const FrameInfo& frame, std::span<const ActorDraw> actors, UploadBatch& upload,
                            bool defer_lighting) {
    const core::profile::Zone zone("actors prepare");
    auto t0 = std::chrono::steady_clock::now();
    stats_.instances = 0;
    stats_.draws = 0;
    stats_.unposed = 0;
    stats_.own_surface_tables = 0;
    stats_.hidden = stats_.hidden_draws = 0;
    stats_.hidden_tested = false;
    last_scene_draws_ = std::exchange(scene_draws_, std::size_t{0});
    prepared_.assign(actors.size(), Prepared{});
    seen_view_.reset();
    zone_depth_ = nullptr;
    if (scene_ && actor_visibility_mode() == HiddenActors::Check) restart_checks(frame);
    // Upload new models first: that may add textures, and the descriptor
    // sets must be complete before they are bound.
    for (std::size_t i = 0; i < actors.size(); ++i)
        if (actors[i].model && actors[i].clip && std::isfinite(actors[i].alpha) && actors[i].alpha > 0.0f) {
            prepared_[i].alpha = std::min(1.0f, actors[i].alpha);
            // Explicit instances (the viewer) can ask for a default mesh. A world spawn may only use
            // an installed mesh: even a new default would bypass both the worker and the frame budget.
            const auto* mesh = actors[i].mesh;
            if (!prepared_ids_.empty() && (!mesh || (!mesh->parts.empty() && !models_.contains(mesh)))) {
                prepared_[i].fallback = !actors[i].model->parts.empty() &&
                    actor_needs_pose(pose_view_ ? &*pose_view_ : nullptr, actors[i].position,
                                     draw_radius(actors[i]), false, {}, 0.0f);
                if (!prepared_[i].fallback) ++stats_.unposed;
                continue;
            }
            prepared_[i].gpu = gpu_model(actors[i].mesh ? *actors[i].mesh : default_mesh(*actors[i].model), upload);
            prepared_[i].eqg = actors[i].model->eqg;
        }
    // One submission (and one fence wait) for all of the frame's new meshes and textures, done before any of this
    // frame's commands that draw them are submitted.
    if (!detail_.empty()) stream_detail(actors, upload);
    auto u0 = std::chrono::steady_clock::now();
    upload.submit();
    stats_.upload_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - u0).count();
    rebuild_descriptors(frame.frame_slot);

    // The frame's bones are built on the CPU and copied into the mapped buffer at once: it is write-only memory to the
    // CPU, and reading it back (the last frame's bones for the motion) is slow.
    // The temporal upscaler's motion: palette_ keeps the last frame's bones beside this frame's.
    const bool motion = scene_ && vk_.scene_motion();
    palette_.begin_frame(motion, vk_.frames_begun());
    // Planned here (the culling, the bone budget, each instance's slice of the frame's bones), posed and skinned on
    // the workers (render/actor_palette.h), each instance into its own slice, then the motion history, in order.
    // An instance whose skin bindings fail leaves its slice unused.
    for (std::size_t i = 0; i < actors.size(); ++i) {
        const auto& a = actors[i];
        if (!prepared_[i].gpu) continue;
        const auto& m = *a.model;
        prepared_[i].center = a.position;
        prepared_[i].radius = draw_radius(a);
        prepared_[i].inside_radius = inside_radius(a);
        prepared_[i].body_radius = a.attached || m.hover ? bound_radius(m, nullptr) * draw_scale(a)
                                                       : prepared_[i].inside_radius;
        // Posing (sampling, blending, composing every bone) was most of a busy zone's actor time; one that shows
        // nowhere is not posed, nor drawn.
        bool visible;
        if (!actor_needs_pose(pose_view_ ? &*pose_view_ : nullptr, prepared_[i].center, prepared_[i].radius,
                              pose_sun_, shadow_from_, shadow_reach_, pose_points_, &visible)) {
            prepared_[i].gpu = nullptr;
            ++stats_.unposed;
            continue;
        }
        const auto& mesh = a.mesh ? *a.mesh : default_mesh(m);
        const std::size_t count = m.parents.size() + mesh.skin_bindings.size();
        if (count == 0 || count > kMaxBones) {
            prepared_[i].gpu = nullptr;
            prepared_[i].fallback = visible;
            continue;
        }
        using Priority = ActorPalette::Priority;
        const auto id = i < prepared_ids_.size() ? prepared_ids_[i] : 0u;
        const bool focus = id && (id == player_id_ || id == target_id_);
        auto priority = !visible ? Priority::Shadow : focus ? Priority::Focus : Priority::Visible;
        if (priority == Priority::Visible && pose_view_ && prepared_[i].radius > prepared_[i].body_radius &&
            !box_in_frustum(*pose_view_, sphere_box(a.position, prepared_[i].body_radius)))
            priority = Priority::Equipment;
        palette_.add(i, &mesh, static_cast<std::uint32_t>(count), priority);
    }
    const auto unposed = [&](const ActorPalette::Job& job) {
        Prepared& p = prepared_[job.actor];
        p.gpu = nullptr;
        p.fallback = job.priority != ActorPalette::Priority::Shadow;
    };
    const std::uint32_t used = palette_.fit(unposed);
    for (const auto& job : palette_.jobs()) {
        prepared_[job.actor].bone_offset = job.first;
        prepared_[job.actor].bone_count = job.count;
    }
    if (scene_ && vk_.scene_options().quality.animation_lod)
        palette_.reuse_distant(actors, [&](const ActorPalette::Job& job) {
            const auto& a = actors[job.actor];
            const auto id = job.actor < prepared_ids_.size() ? prepared_ids_[job.actor] : 0u;
            const bool focus = id && (id == player_id_ || id == target_id_);
            return pose_interval_ms(glm::distance(a.position, stream_eye_), prepared_[job.actor].radius, focus);
        });
    palette_.pose(actors, [&](const ActorPalette::Job& job, std::span<const glm::mat4> posed) {
        // The broad sphere admits an item in any animation. Draw and shadow passes now have the actual pose.
        auto& p = prepared_[job.actor];
        p.radius = posed_radius(p.gpu->equipment, posed, p.center, p.body_radius, p.radius);
        ++stats_.instances;
    }, unposed);
    if (used) {
        // Built on the CPU and copied in at once: the buffer is write-only memory to the CPU, and reading it back (the
        // last frame's bones for the motion) is slow.
        ensure_bones(frame.frame_slot, used);
        auto* bones = static_cast<glm::mat4*>(bones_mapped_[frame.frame_slot]);
        std::memcpy(bones, palette_.bones().data(), sizeof(glm::mat4) * used);
        vk_check(vmaFlushAllocation(vk_.allocator(), bones_[frame.frame_slot].allocation, 0, sizeof(glm::mat4) * used),
                 "flush actor bones");
        if (motion) {
            std::memcpy(bones + kMaxBones, palette_.previous().data(), sizeof(glm::mat4) * used);
            vk_check(vmaFlushAllocation(vk_.allocator(), bones_[frame.frame_slot].allocation,
                                        sizeof(glm::mat4) * kMaxBones, sizeof(glm::mat4) * used),
                     "flush actor motion");
        }
    }
    // One table per unique visible mesh, shared by its instances (render/actor_surface_table.h). Slot zero keeps every
    // pre-existing material path unchanged. The table is in the existing lighting SSBO; no new sampled-image or buffer
    // descriptors are needed.
    surfaces_.begin();
    std::unordered_map<const GpuModel*, std::uint32_t>& surface_offsets = surface_offsets_; // kept, cleared each frame
    surface_offsets.clear();
    // A table of `gpu`'s parts at the end of the frame's, its animated parts sampled (a spawn playing `clip` draws the
    // parts the clip changes on the clip's M2 sequence: AnimationClip::part_looks). nullopt when it does not fit.
    auto add_table = [&](const GpuModel& gpu, const ActorDraw* clip_of) -> std::optional<std::uint32_t> {
        return surfaces_.add(gpu.parts.size(), [&](std::size_t k) {
            const Part& part = gpu.parts[k];
            return ActorSurfaceTable::Part{&part.surface, part.animation.get(), part.pass == Pass::Opaque};
        }, texture_time_ms_, clip_of);
    };
    for (std::size_t i = 0; i < prepared_.size(); ++i) {
        Prepared& prepared = prepared_[i];
        if (!prepared.gpu) continue;
        const bool any_surface = std::any_of(prepared.gpu->parts.begin(), prepared.gpu->parts.end(),
                                             [this](const Part& part) {
                                                 return part.native_surface ||
                                                        (lighting_.detail.y > 0.5f && (part.surface.slots.z >> 11) != 0);
                                             });
        if (!any_surface) continue;
        // A spawn whose clip changes its parts' look (an M2 creature dying, say), or the clip it blends out of did,
        // has a table of its own; the rest of a mesh's spawns share one.
        const ActorDraw& a = actors[i];
        if (actor_takes_clip_looks(a))
            if (const auto offset = add_table(*prepared.gpu, &a)) {
                prepared.surface_offset = *offset;
                ++stats_.own_surface_tables;
                continue;
            }
        auto [entry, fresh] = surface_offsets.try_emplace(prepared.gpu, 0u);
        if (fresh)
            if (const auto offset = add_table(*prepared.gpu, nullptr)) entry->second = *offset;
        prepared.surface_offset = entry->second;
    }
    const auto records = surfaces_.records();
    lighting_data_.resize(sizeof(SceneLighting) + records.size_bytes());
    std::memcpy(lighting_data_.data() + sizeof(SceneLighting), records.data(), records.size_bytes());
    if (!defer_lighting) upload_lighting(frame);
    stats_.cpu_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (stats_.cpu_ms > 8.0)
        log::debug("actor draw took {:.1f} ms ({} meshes, {} textures uploaded so far)", stats_.cpu_ms, models_.size(),
                   textures_.size());
}

void ActorRenderer::upload_lighting(const FrameInfo& frame) {
    if (lighting_data_.empty()) return;
    SceneLighting material_lighting = lighting_;
    material_lighting.bounce.w = vk_.scene_options().quality.materials ? 1.0f : 0.0f;
    material_lighting.time.w = static_cast<float>(texture_time_ms_ % 100000ull) * 0.001f;
    std::memcpy(lighting_data_.data(), &material_lighting, sizeof(material_lighting));
    lighting_buffers_->write(frame.frame_slot, lighting_data_.data(), lighting_data_.size());
    lamp_records_frame_ = write_lamp_records(frame) ? std::optional(vk_.frames_begun()) : std::nullopt;
}

void ActorRenderer::draw_shadow(const FrameInfo& frame, std::uint32_t cascade, bool apart) {
    draw_layer(frame, cascade, nullptr, 0, apart);
}

void ActorRenderer::draw_reflection(const FrameInfo& frame, const glm::mat4& vp, float height) {
    if (mirror_pipeline_) draw_layer(frame, 0, &vp, height);
}

void ActorRenderer::draw_layer(const FrameInfo& frame, std::uint32_t cascade, const glm::mat4* mirror, float height,
                               bool apart) {
    if (!shadow_pipeline_ || prepared_.empty()) return;
    VkCommandBuffer cmd = frame.cmd;
    VkDescriptorSet sets[2] = {frame_set(frame), vk_.shadow_set()};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 2, sets, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mirror ? mirror_pipeline_ : shadow_pipeline_);
    ActorView view;
    if (mirror) {
        view.view_proj = *mirror;
        view.fog_color = glm::vec4(glm::vec3(lighting_.sky + lighting_.light * 0.4f), height);
    } else {
        view.view_proj = lighting_.shadow_view_proj[cascade];
    }
    view.fog = glm::vec4(kNoFogStart, kNoFogEnd, kNoFogStart, kNoFogEnd);
    if (!bind_view(frame, view)) return;
    // Only the spawns that can reach the cascade (its clip volume cut down to its scissor, as the zone's chunks), with
    // the sphere the lights' cubes test them by.
    const Frustum frustum = frustum_from(
        mirror ? view.view_proj
               : shadow_rect_view(view.view_proj, vk_.shadow_scissor(cascade), vk_.shadow_size()));
    for (const auto& p : prepared_) {
        if (!p.gpu || (shadow_reach_ > 0.0f && glm::length(p.center - shadow_from_) - p.radius > shadow_reach_)) continue;
        if (!box_in_frustum(frustum, sphere_box(p.center, p.radius))) continue;
        if (apart) {
            // Nothing outside the rectangle that is saved under this instance: it could not be put back.
            const ShadowRect r = shadow_touch_rect(view.view_proj, p.center, p.radius + kPointShadowOccluderPad,
                                                   vk_.shadow_scissor(cascade), vk_.shadow_size());
            if (!r.width || !r.height) continue;
            const VkRect2D scissor{{static_cast<std::int32_t>(r.x), static_cast<std::int32_t>(r.y)},
                                   {r.width, r.height}};
            vkCmdSetScissor(cmd, 0, 1, &scissor);
        }
        bool bound = false;
        // A part's index range [first, first + count), pushed with its texture and alpha test.
        const auto draw_range = [&](std::size_t part_index, std::uint32_t first, std::uint32_t count) {
            const Part& part = p.gpu->parts[part_index];
            if (!bound) {
                VkDeviceSize offset = 0;
                vkCmdBindVertexBuffers(cmd, 0, 1, &p.gpu->vertices.buffer, &offset);
                vkCmdBindIndexBuffer(cmd, p.gpu->indices.buffer, 0, VK_INDEX_TYPE_UINT32);
                bound = true;
            }
            const auto surface = p.surface_offset ? p.surface_offset + static_cast<std::uint32_t>(part_index) : 0u;
            const ActorPush pc = actor_shadow_push(part, p.bone_offset, surface, texture_time_ms_);
            vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc),
                               &pc);
            vkCmdDrawIndexed(cmd, count, 1, first, 0, 0);
        };
        // The cascades take the mesh's shadow_draws (its untextured parts joined). The mirror's shader reads every
        // part's texture, and a part with an animated material can be hidden this frame (part_hidden, only with a
        // surface table): part by part.
        if (!mirror && !(p.surface_offset != 0 && p.gpu->hides_parts)) {
            for (const ShadowDraw& d : p.gpu->shadow_draws) draw_range(d.part, d.first_index, d.index_count);
            continue;
        }
        for (std::size_t part_index = 0; part_index < p.gpu->parts.size(); ++part_index) {
            const Part& part = p.gpu->parts[part_index];
            if (part.pass != Pass::Opaque || part_hidden(p, part_index)) continue;
            draw_range(part_index, part.first_index, part.index_count);
        }
    }
}

bool ActorRenderer::casts_in(const Frustum& view) const {
    return shadow_pipeline_ && std::any_of(prepared_.begin(), prepared_.end(), [&](const Prepared& p) {
        return p.gpu && (shadow_reach_ <= 0.0f || glm::length(p.center - shadow_from_) - p.radius <= shadow_reach_) &&
               box_in_frustum(view, sphere_box(p.center, p.radius));
    });
}

void ActorRenderer::list_casters(const Frustum& view, std::vector<glm::vec4>& out) const {
    if (!shadow_pipeline_) return;
    for (const Prepared& p : prepared_)
        if (p.gpu && (shadow_reach_ <= 0.0f || glm::length(p.center - shadow_from_) - p.radius <= shadow_reach_) &&
            box_in_frustum(view, sphere_box(p.center, p.radius)))
            out.emplace_back(p.center, p.radius + kPointShadowOccluderPad);
}

bool ActorRenderer::any_in_reach(const glm::vec3& light, float radius, std::span<const float> occluder) const {
    return std::any_of(prepared_.begin(), prepared_.end(), [&](const Prepared& p) {
        return p.gpu && glm::length(p.center - light) < radius + p.radius &&
               (shadow_reach_ <= 0.0f || glm::length(p.center - shadow_from_) - p.radius <= shadow_reach_) &&
               !point_shadow_hidden(occluder, light, radius, p.center, p.radius);
    });
}

void ActorRenderer::draw_point_shadow(const FrameInfo& frame, const glm::vec3& light, float radius,
                                      std::uint32_t face, std::uint32_t skip_spawn, bool skip_around,
                                      std::span<const float> occluder, PointShadowTouched* touched,
                                      bool zone_light) {
    if (!point_shadow_pipeline_ || prepared_.empty()) return;
    if (face == 0) {
        point_casters_.clear();
        // Only prepare_spawns has ids. The model viewer uses explicit instances.
        const bool ids = prepared_ids_.size() == prepared_.size();
        for (std::size_t i = 0; i < prepared_.size(); ++i) {
            const Prepared& p = prepared_[i];
            if (!p.gpu || (skip_spawn != 0 && ids && prepared_ids_[i] == skip_spawn)) continue;
            if (!casts_point_shadow(light, radius, p.center, p.radius, p.inside_radius, skip_around)) continue;
            if (shadow_reach_ > 0.0f && glm::length(p.center - shadow_from_) - p.radius > shadow_reach_) continue;
            if (point_shadow_hidden(occluder, light, radius, p.center, p.radius)) continue;
            point_casters_.add(i, point_shadow_faces(light, p.center, p.radius));
        }
    }
    if (point_casters_[face].empty()) return;
    VkCommandBuffer cmd = frame.cmd;
    VkDescriptorSet sets[2] = {frame_set(frame), vk_.shadow_set()};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 2, sets, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, point_shadow_pipeline_);
    // The light's view: its six faces share it (bind_view), the face goes with each draw.
    ActorView view;
    view.fog_color = glm::vec4(light, radius);
    view.camera_pos = glm::vec4(kPointShadowFaceScale, 0.0f, 0.0f, 0.0f);
    if (!bind_view(frame, view)) return;
    for (const std::size_t i : point_casters_[face]) {
        const Prepared& p = prepared_[i];
        // Its bounds, grown as point_shadow_hidden grows them for the shaders' rounding.
        if (touched) touched->add(face, p.center - light - (p.radius + kPointShadowOccluderPad),
                                  p.center - light + (p.radius + kPointShadowOccluderPad));
        const float shadow_near = zone_light ? actor_shadow_near(light, p.center, p.inside_radius) : kPointShadowNear;
        bool bound = false;
        // A part's index range [first, first + count), pushed with its texture and alpha test.
        const auto draw_range = [&](std::size_t part_index, std::uint32_t first, std::uint32_t count) {
            const Part& part = p.gpu->parts[part_index];
            if (!bound) {
                VkDeviceSize offset = 0;
                vkCmdBindVertexBuffers(cmd, 0, 1, &p.gpu->vertices.buffer, &offset);
                vkCmdBindIndexBuffer(cmd, p.gpu->indices.buffer, 0, VK_INDEX_TYPE_UINT32);
                bound = true;
            }
            const auto surface = p.surface_offset ? p.surface_offset + static_cast<std::uint32_t>(part_index) : 0u;
            ActorPush pc = actor_shadow_push(part, p.bone_offset, surface, texture_time_ms_);
            pc.tint = face;
            pc.material.y = shadow_near; // the near distance, in the opacity's slot (actor_point_shadow.frag)
            vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc),
                               &pc);
            vkCmdDrawIndexed(cmd, count, 1, first, 0, 0);
        };
        // The mesh's shadow_draws (its untextured parts joined), but part by part when a part with an animated
        // material can be hidden this frame (part_hidden, only with a surface table).
        if (!(p.surface_offset != 0 && p.gpu->hides_parts)) {
            for (const ShadowDraw& d : p.gpu->shadow_draws) draw_range(d.part, d.first_index, d.index_count);
            continue;
        }
        for (std::size_t part_index = 0; part_index < p.gpu->parts.size(); ++part_index) {
            const Part& part = p.gpu->parts[part_index];
            if (part.pass != Pass::Opaque || part_hidden(p, part_index)) continue;
            draw_range(part_index, part.first_index, part.index_count);
        }
    }
}

void ActorRenderer::record(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera_pos,
                           const game::ViewDistance& view, int first_pass, int end_pass) {
    static_assert(static_cast<int>(Pass::Opaque) == 0 && static_cast<int>(Pass::Blended) == 1 &&
                      static_cast<int>(Pass::Additive) == 2,
                  "actor_phase_passes counts the passes in this order");
    VkCommandBuffer cmd = frame.cmd;
    ActorView pass_view;
    pass_view.view_proj = view_proj;
    pass_view.fog_color = glm::vec4(view.fog_color, view.fog_density); // a: the exp2 fog's density
    // A part drawn with fog takes the view's range, one without the no-fog range (ActorPush::material.w).
    pass_view.fog = glm::vec4(view.fog_start, view.fog_end, kNoFogStart, kNoFogEnd);
    pass_view.camera_pos = glm::vec4(camera_pos, 0.0f);
    if (!bind_view(frame, pass_view)) return;
    bool bound_set = false;
    int bound_pipeline = -1;
    // Character Lamp Light, Fast: its pipelines in a frame whose records upload_lighting wrote.
    const bool lamp_sum = lamp_records_frame_ == vk_.frames_begun() && lamp_pipelines_[0] != VK_NULL_HANDLE;
    // Only what can show in this view (posed for a shadow is not seen), tested once for the passes.
    if (!seen_view_ || *seen_view_ != view_proj) {
        seen_view_ = view_proj;
        find_seen(view_proj);
    }
    // The opaque pass front to back (opaque_order): a character behind another is not shaded where it is covered.
    // Its pipeline writes depth without blending, so only depth ties between characters can tell the orders apart.
    if (first_pass == 0 && end_pass > 0) {
        opaque_centers_.resize(prepared_.size());
        for (std::size_t i = 0; i < prepared_.size(); ++i) opaque_centers_[i] = prepared_[i].center;
        const bool ids = prepared_ids_.size() == prepared_.size(); // prepare_spawns', not explicit instances
        opaque_order(opaque_centers_, ids ? std::span<const std::uint32_t>(prepared_ids_) : std::span<const std::uint32_t>{},
                     camera_pos, opaque_order_);
    }
    // The dynamic states set only when they change (unknown on entry: another renderer set them last). A two-sided
    // part leaves the front face as it is (nothing reads it without culling), once it has been set in this record.
    int cull = -1, front = -1;
    const auto draw_part = [&](int pass, const Prepared& p, std::size_t part_index) {
        const auto& part = p.gpu->parts[part_index];
        if (!bound_set) {
            VkDescriptorSet sets[3] = {frame_set(frame), vk_.shadow_set(), vk_.lamp_grid(frame)};
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 3, sets, 0, nullptr);
            bound_set = true;
        }
        if (bound_pipeline != pass) {
            VkPipeline pipeline = lamp_sum ? lamp_pipelines_[pass] : pipelines_[pass];
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            bound_pipeline = pass;
        }
        const VkCullModeFlags want_cull = part.two_sided ? VK_CULL_MODE_NONE : VK_CULL_MODE_BACK_BIT;
        if (cull != static_cast<int>(want_cull)) {
            vkCmdSetCullMode(cmd, want_cull);
            cull = static_cast<int>(want_cull);
        }
        const VkFrontFace want_front = p.eqg ? opposite(kEqFrontFace) : kEqFrontFace;
        if (front == -1 || (!part.two_sided && front != static_cast<int>(want_front))) {
            vkCmdSetFrontFace(cmd, want_front);
            front = static_cast<int>(want_front);
        }
        const auto surface = p.surface_offset != 0 ? p.surface_offset + static_cast<std::uint32_t>(part_index) : 0u;
        const ActorPush pc = actor_part_push(part, p.bone_offset, surface, p.alpha, texture_time_ms_, dye_boost_);
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc),
                           &pc);
        vkCmdDrawIndexed(cmd, part.index_count, 1, part.first_index, 0, 0);
        ++stats_.draws;
        ++scene_draws_;
    };
    const auto draw_passes = [&](Seen which) {
        for (int pass = first_pass; pass < end_pass; ++pass) {
            // The opaque pass once per state group (opaque_state_group), the others once, as before.
            const int groups = pass == 0 ? kOpaqueStateGroups : 1;
            for (int group = 0; group < groups; ++group) {
                for (std::size_t n = 0; n < prepared_.size(); ++n) {
                    const std::size_t i = pass == 0 ? opaque_order_[n] : n;
                    if (seen_[i] != which) continue;
                    const Prepared& p = prepared_[i];
                    static_assert(static_cast<int>(Pass::Opaque) == 0 && static_cast<int>(Pass::Blended) == 1);
                    const bool faded = p.alpha < 1.0f;
                    const auto [first_part, end_part] =
                        pass_part_range(p.gpu->pass_offsets, pass, faded, p.surface_offset != 0);
                    bool any = false;
                    for (std::size_t part_index = first_part; part_index < end_part; ++part_index) {
                        const auto& part = p.gpu->parts[part_index];
                        if (part_hidden(p, part_index)) continue;
                        if (!part_in_pass(pass, part.pass == Pass::Opaque, faded, part_faded(p, part_index))) continue;
                        if (pass == 0 && opaque_state_group(part.two_sided, p.eqg) != group) continue;
                        if (!any) {
                            VkDeviceSize offset = 0;
                            vkCmdBindVertexBuffers(cmd, 0, 1, &p.gpu->vertices.buffer, &offset);
                            vkCmdBindIndexBuffer(cmd, p.gpu->indices.buffer, 0, VK_INDEX_TYPE_UINT32);
                            any = true;
                        }
                        draw_part(pass, p, part_index);
                    }
                }
            }
        }
    };
    // The hidden ones first, while the depth holds the zone (and the objects) alone.
    const std::uint32_t query = frame.frame_slot * kCheckQueries + (first_pass == 0 ? 0u : 1u);
    if (check_queries_ && std::find(seen_.begin(), seen_.end(), Seen::Checked) != seen_.end()) {
        vkCmdBeginQuery(cmd, check_queries_, query, 0);
        draw_passes(Seen::Checked);
        vkCmdEndQuery(cmd, check_queries_, query);
        check_begun_[frame.frame_slot][query % kCheckQueries] = true;
    }
    draw_passes(Seen::Yes);
}

bool ActorRenderer::behind_zone(const Prepared& p) const {
    // Most that show do so at their feet: one point settles it before the box is made.
    if (!zone_depth_->hides(Box{p.center, p.center})) return false;
    // More than the vertex shader's rounding can move a vertex, far from the zone's middle too.
    constexpr float kMargin = 0.25f;
    const auto bones = palette_.bones().subspan(p.bone_offset, p.bone_count);
    const auto box = posed_box(p.gpu->bones, bones, kMargin);
    return box && zone_depth_->hides(*box);
}

void ActorRenderer::find_seen(const glm::mat4& view_proj) {
    const Frustum frustum = frustum_from(view_proj);
    const HiddenActors mode = actor_visibility_mode();
    const bool test = zone_depth_ && mode != HiddenActors::Off && zone_depth_->view_proj() == view_proj;
    stats_.hidden = stats_.hidden_draws = 0;
    stats_.hidden_tested = test;
    seen_.assign(prepared_.size(), Seen::No);
    for (std::size_t i = 0; i < prepared_.size(); ++i) {
        const Prepared& p = prepared_[i];
        if (!p.gpu || !box_in_frustum(frustum, sphere_box(p.center, p.radius))) continue;
        seen_[i] = Seen::Yes;
        if (!test || !behind_zone(p)) continue;
        std::size_t draws = 0;
        for (std::size_t part = 0; part < p.gpu->parts.size(); ++part) draws += !part_hidden(p, part);
        ++stats_.hidden;
        stats_.hidden_draws += draws;
        if (mode == HiddenActors::Check) seen_[i] = Seen::Checked;
        if (mode != HiddenActors::On) continue;
        seen_[i] = Seen::No;
        scene_draws_ += draws;
    }
}

void ActorRenderer::restart_checks(const FrameInfo& frame) {
    VkDevice d = vk_.device();
    if (!check_queries_) {
        VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qi.queryType = VK_QUERY_TYPE_OCCLUSION;
        qi.queryCount = kCheckQueries * VkContext::kFramesInFlight;
        check_created(vkCreateQueryPool(d, &qi, nullptr, &check_queries_), check_queries_, "hidden character queries");
    }
    // The slot's last frame is done (its fence), so its results are there if it ran.
    const std::uint32_t first = frame.frame_slot * kCheckQueries;
    auto& begun = check_begun_[frame.frame_slot];
    for (std::uint32_t i = 0; i < kCheckQueries; ++i) {
        std::uint64_t samples = 0;
        if (!begun[i] || vkGetQueryPoolResults(d, check_queries_, first + i, 1, sizeof(samples), &samples,
                                               sizeof(samples), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS)
            continue;
        if (i == 0 && ++checked_frames_ % kCheckReportFrames == 0)
            log::info("hidden characters: {} frames checked, {} with a sample that showed", checked_frames_,
                      failed_checks_);
        if (samples == 0) continue;
        ++failed_checks_;
        // Not a precise query: any count above zero says only that some show.
        log::error("hidden characters: samples of characters taken as hidden show ({})", i == 0 ? "opaque" : "blended");
    }
    begun = {};
    vkCmdResetQueryPool(frame.cmd, check_queries_, first, kCheckQueries);
}

void ActorRenderer::draw_silhouette(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera_pos,
                                    std::span<const std::uint32_t> ids, const glm::vec4& color) {
    // prepared_ids_ runs with prepared_ when prepare_spawns posed them (not the viewer's explicit instances).
    if (!silhouette_pipeline_ || ids.empty() || prepared_ids_.size() != prepared_.size()) return;
    VkCommandBuffer cmd = frame.cmd;
    ActorView view; // its fog unused: zero, and a push without the view's range
    view.view_proj = view_proj;
    view.fog_color = color;
    view.camera_pos = glm::vec4(camera_pos, 0.0f);
    ActorPush pc{};
    bool bound = false;
    int front = -1;
    for (std::size_t i = 0; i < prepared_.size(); ++i) {
        const Prepared& p = prepared_[i];
        if (!p.gpu || std::find(ids.begin(), ids.end(), prepared_ids_[i]) == ids.end()) continue;
        if (!bound) {
            if (!bind_view(frame, view)) return;
            VkDescriptorSet sets[3] = {frame_set(frame), vk_.shadow_set(), vk_.lamp_grid(frame)};
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 3, sets, 0, nullptr);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, silhouette_pipeline_);
            vkCmdSetCullMode(cmd, VK_CULL_MODE_BACK_BIT);
            bound = true;
        }
        VkDeviceSize offset = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &p.gpu->vertices.buffer, &offset);
        vkCmdBindIndexBuffer(cmd, p.gpu->indices.buffer, 0, VK_INDEX_TYPE_UINT32);
        const VkFrontFace want_front = p.eqg ? opposite(kEqFrontFace) : kEqFrontFace;
        if (front != static_cast<int>(want_front)) {
            vkCmdSetFrontFace(cmd, want_front);
            front = static_cast<int>(want_front);
        }
        pc.bone_offset = p.bone_offset;
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
        // The body's opaque parts only: blended and additive ones (hair cards, glows) would outline their quads.
        for (std::size_t part_index = 0; part_index < p.gpu->parts.size(); ++part_index) {
            const Part& part = p.gpu->parts[part_index];
            if (part.pass != Pass::Opaque || part_hidden(p, part_index)) continue;
            vkCmdDrawIndexed(cmd, part.index_count, 1, part.first_index, 0, 0);
            ++stats_.draws;
        }
    }
}

const std::unordered_set<std::uint32_t>& ActorRenderer::draw_spawns(const FrameInfo& frame, const glm::mat4& view_proj,
                                                                    const glm::vec3& camera_pos,
                                                                    const game::ViewDistance& view,
                                                                    const game::WorldState& world,
                                                                    std::uint32_t hide_id, float dt) {
    prepare_spawns(frame, camera_pos, world, hide_id, dt);
    return draw_prepared(frame, view_proj, camera_pos, view);
}

const std::unordered_set<std::uint32_t>& ActorRenderer::draw_prepared(const FrameInfo& frame,
                                                                      const glm::mat4& view_proj,
                                                                      const glm::vec3& camera_pos,
                                                                      const game::ViewDistance& view, ActorPhase phase) {
    const ActorPassRange passes = actor_phase_passes(phase);
    record(frame, view_proj, camera_pos, view, passes.first, passes.end);
    if (phase == ActorPhase::Translucent) return drawn_;
    drawn_.clear();
    for (std::size_t i = 0; i < prepared_ids_.size(); ++i)
        if (!prepared_[i].fallback) drawn_.insert(prepared_ids_[i]);
    for (auto id : empty_ids_) drawn_.insert(id);
    return drawn_;
}

bool ActorRenderer::undrawn_transform(const game::Spawn& spawn, const assets::CharacterModel* model,
                                      const std::unordered_map<std::uint32_t, ActorDraw>& drawn,
                                      const game::HeightTables* tables, glm::mat4& world) {
    if (!model) return false;
    ActorDraw pose = render_pose(spawn, *model, tables);
    if (const auto mount = spawn.mount_id ? drawn.find(spawn.mount_id) : drawn.end(); mount != drawn.end())
        seat_rider(mount->second, pose, tables);
    world = instance_matrix(pose);
    return true;
}

void ActorRenderer::skip_spawn_frame(float dt) {
    dt = std::clamp(dt, 0.0f, 0.25f);
    clock_ += dt;
    // Even at one draw per second retain the entire interval. After a long pause, let existing blends and
    // one-shots settle without replaying every missed tick or passing an unbounded delta to the tracks.
    skipped_seconds_ = std::min(1.25f, skipped_seconds_ + dt);
}

void ActorRenderer::prepare_spawns(const FrameInfo& frame, const glm::vec3& camera_pos,
                                   const game::WorldState& world, std::uint32_t hide_id, float dt,
                                   bool defer_lighting, const SpawnPreview* preview) {
    UploadBatch upload(vk_);
    animate_spawns(upload, camera_pos, world, hide_id, dt, preview);
    pose_spawns(frame, upload, defer_lighting);
}

assets::CharacterMesh ActorRenderer::pending_hand_effects(const assets::CharacterMesh& old, const game::Appearance& look) {
    assets::CharacterMesh result;
    const auto keep = [&](const auto& entry) {
        const auto slot = entry.secondary ? game::kSlotSecondary : game::kSlotPrimary;
        return entry.held_item && entry.held_item == look.material[slot];
    };
    for (const auto& entry : old.emitters)
        if (keep(entry)) result.emitters.push_back(entry);
    for (const auto& entry : old.glows)
        if (keep(entry)) result.glows.push_back(entry);
    return result;
}

bool ActorRenderer::keep_hand_pose(const game::WorldState& world, const game::Spawn& s, std::uint32_t hide_id,
                                   bool first_person, bool otherwise_hidden) {
    return first_person && hide_id && hide_id == s.id && s.id == world.player_id && s.id == world.view_spawn_id() &&
           !otherwise_hidden && !s.invis_rank && !spawn_dead(s.is_corpse, s.stand_state) && game::holds_item(s.appearance);
}

void ActorRenderer::animate_spawns(UploadBatch& upload, const glm::vec3& camera_pos,
                                   const game::WorldState& world, std::uint32_t hide_id, float dt,
                                   const SpawnPreview* preview) {
    stream_eye_ = camera_pos;
    drawn_.clear();
    last_draws_.clear();
    hand_pose_.reset();
    undrawn_transforms_.clear();
    pending_transforms_.clear();
    current_render_frame_ = vk_.frames_begun();
    last_spawn_poses_.clear();
    empty_ids_.clear();
    stats_.dressed = 0;
    stats_.undressed = 0;
    stats_.awaiting_textures = 0;
    stats_.dress_ms = 0.0;
    for (auto& [id, st] : spawns_) st.seen = false;
    height_tables_ = world.height_tables;
    player_id_ = world.player_id;
    target_id_ = world.target_id;
    // The appearances the worker finished since the last frame (request_dress); applied below within the budget.
    if (dresser_) dresser_->poll();
    core::WorkBudget budget(build_budget_ms_);
    using Ms = std::chrono::duration<double, std::milli>;
    spawn_draws_.clear();
    prepared_ids_.clear();
    dt = std::clamp(dt, 0.0f, 0.25f);
    clock_ += dt;
    const float skipped = std::exchange(skipped_seconds_, 0.0f);
    now_ms_ = static_cast<std::uint32_t>(clock_ * 1000.0) + 1;
    // Mounts before their riders: a rider is drawn on its mount's pose of this frame.
    spawn_order_.clear();
    rider_order_.clear();
    spawn_order_.reserve(world.spawns.size());
    for (const auto& entry : world.spawns) {
        auto& order = entry.second.mount_id ? rider_order_ : spawn_order_;
        order.push_back(&entry);
    }
    // Several looks can finish between frames. Give the budget to the player and target first, then
    // appearances that can show in the view or a shadow pass. Preserve mount-before-rider ordering.
    if (ready_.size() > 1) {
        const auto prioritize = [&](auto& order) {
            auto rest = std::stable_partition(order.begin(), order.end(), [&](const SpawnEntry* entry) {
                return entry->first == player_id_ || entry->first == target_id_;
            });
            if (!pose_view_) return;
            std::stable_partition(rest, order.end(), [&](const SpawnEntry* entry) {
                auto it = ready_.find(entry->first);
                if (it == ready_.end()) return false;
                const auto& d = *it->second;
                const auto& s = entry->second;
                const auto pos = s.display_valid ? s.display_position : s.position;
                const auto radius = bound_radius(*d.model, d.mesh.get()) * s.heights.model_scale;
                return actor_needs_pose(&*pose_view_, pos, radius, pose_sun_, shadow_from_, shadow_reach_, pose_points_);
            });
        };
        prioritize(spawn_order_);
        prioritize(rider_order_);
    }
    spawn_order_.insert(spawn_order_.end(), rider_order_.begin(), rider_order_.end());
    for (const auto* entry : spawn_order_) {
        const auto& [id, s] = *entry;
        // Request even a hidden or clipped actor: its geometry can still be queried for this frame.
        const bool previewing = preview && preview->id == id;
        const glm::vec3 pos = previewing ? preview->position : (s.display_valid ? s.display_position : s.position);
        const float distance = glm::distance(pos, camera_pos);
        const bool otherwise_hidden = hidden_ && hidden_->contains(id);
        const bool hidden = id == hide_id || otherwise_hidden;
        const auto urgency = ActorModelQueue::priority(world, id, hidden, distance, actor_clip_);
        const auto model_choice = request_model(s, urgency);
        if (!model_choice) pending_transforms_.insert(id);
        // Visible models already have their final pose in last_draws_. Keep a separate pose only
        // for modeled spawns whose draw is skipped, so the frame-scoped geometry query still sees them.
        const auto remember_undrawn = [&] {
            glm::mat4 kept;
            if (model_choice && undrawn_transform(s, model_choice->model.get(), last_draws_, world.height_tables.get(), kept))
                undrawn_transforms_[id] = kept;
        };
        // A spawn hidden on purpose (the player in first person, a market-hidden one) keeps its state, and so the
        // look it wears: evict_idle_looks frees only looks no state holds, so it is drawn again in that look at once.
        // Otherwise it is as if it were gone: its dressing is dropped and it comes back as a new state.
        auto keep = [&] {
            auto it = spawns_.find(id);
            if (it == spawns_.end() || !hide_spawn_state(it->second, s.incarnation)) return;
            if (dresser_) dresser_->cancel(id);
        };
        const bool hands_only = id == hide_id &&
                                keep_hand_pose(world, s, hide_id, player_motion_.first_person, otherwise_hidden);
        if (id == hide_id) {
            remember_undrawn();
            if (!hands_only) {
                keep();
                continue;
            }
        } else if (hidden) {
            remember_undrawn();
            keep();
            empty_ids_.push_back(id);
            continue;
        }
        if (!model_choice) {
            // A pending model is neither a missing actor (box) nor an empty one. Only in-range spawns
            // keep the loading screen waiting, just as for appearances.
            empty_ids_.push_back(id);
            if (game::spawn_draw(true, true, distance, actor_clip_) == game::SpawnDraw::Model)
                ++stats_.undressed;
            continue;
        }
        const auto& actor = *model_choice;
        // The camera's actor clip (game::actor_clip_distance): a spawn past it is not drawn, and is not handed to
        // the placeholder boxes either.
        const game::SpawnDraw what =
            game::spawn_draw(actor.actor, actor.model != nullptr, distance, actor_clip_);
        if (what == game::SpawnDraw::Empty || what == game::SpawnDraw::Clipped) empty_ids_.push_back(id);
        if (what != game::SpawnDraw::Model) {
            remember_undrawn();
            continue;
        }
        const auto& model = actor.model;
        const float heading = previewing ? preview->heading : (s.display_valid ? s.display_heading : s.heading);
        float scale = s.heights.model_scale; // the actor's scale: SetHeights' +0x31c (game/spawn_heights.h)

        auto& st = spawns_[id];
        // Drawn alive last frame: a visible living -> dead transition plays the fall, even when the model changes in
        // the same frame (a fresh state would otherwise show the end pose).
        const bool same_spawn = st.incarnation == s.incarnation;
        const bool was_alive = same_spawn && drawn_alive_last_frame(st.drawn_alive, st.hidden);
        // A state that starts here has no memory of the spawn's death: a corpse already dead is posed at the end of
        // its death clip (below) instead of falling again.
        const bool fresh = spawn_state_fresh(st, model, s.incarnation);
        if (fresh) {
            if (!same_spawn) palette_.forget(std::uint64_t{id} + 1);
            // A new state's first look drops the old ready result and supersedes or cancels pending work.
            st = SpawnState{{}, model, s.incarnation};
        }
        st.seen = true;
        const bool dead = spawn_dead(s.is_corpse, s.stand_state);
        st.drawn_alive = !dead && !hands_only;
        // Appearance: rebuilt when it changes (WearChange, Illusion), on the worker; until it is ready (and applied
        // within the frame's budget) the previous one stays. One applied before for the same model and look is
        // taken at once.
        // Races without per-slot armour show no armour colours (game::drawn_appearance).
        game::Appearance look = game::drawn_appearance(s.appearance, s.race);
        swap_held_items(look, item_swaps_);
        // Only what the active ActorNewArmorFilter makes of the spawn's kind and group/raid membership counts, so
        // a group join does not rebuild a look the filter draws the same.
        const game::AppearanceData* data = library_->appearance_data();
        game::resolve_new_armor_filter(look, data ? data->new_armor_filter() : 0u);
        if (game::holds_item(look)) {
            // Resolve the rig once for the crowd, before either queue or resident-look comparisons.
            auto& looks = looks_[model.get()];
            if (!looks.hands) {
                looks.model = model;
                looks.hands = assets::HandPoints::for_model(*model, data);
            }
            looks.hands->resolve(look, data);
        }
        if (hands_only && !game::holds_item(look)) {
            keep();
            continue;
        }
        const auto hands = hands_only && !fresh ? hand_dress(st.appearance, look, st.dressed) : HandDress::Replace;
        if (hands == HandDress::Keep) look = st.appearance;
        const auto resident = [&](const auto& mesh) {
            return mesh && (mesh->parts.empty() || models_.contains(mesh.get()));
        };
        const bool changed = fresh || !(st.appearance == look);
        std::optional<game::Appearance> interim;
        auto priority = urgency;
        if (changed || !st.dressed || !resident(st.mesh)) {
            // The previous pose view is only a hint. Off-screen actors still finish loading, and a
            // camera change, the sun or a light can promote an already queued look.
            if (priority == core::JobPriority::High &&
                !actor_needs_pose(pose_view_ ? &*pose_view_ : nullptr, pos, bound_radius(*model, st.mesh.get()) * scale,
                                  pose_sun_, shadow_from_, shadow_reach_, pose_points_))
                priority = core::JobPriority::Normal;
            // A stream of changes can cancel even a completed first mesh before it is installed. Let
            // an already resident outfit win immediately. Otherwise keep one body request through the
            // changes, using the normal shared worker and frame budget. Never give first person a body.
            if (hands == HandDress::Finish ||
                (!fresh && !hands_only && !st.mesh && st.initial.needs_body(st.appearance, look))) {
                const auto* known = applied_look(*model, look);
                if (!known || !resident(*known)) {
                    if (hands_only) interim = st.appearance;
                    else {
                        interim.emplace();
                        game::resolve_new_armor_filter(*interim, data ? data->new_armor_filter() : 0u);
                    }
                }
            }
            const auto& request = interim ? *interim : look;
            if (fresh || !(st.appearance == request) || !dresser_ || !dresser_->prioritize_pending(id, priority)) {
                st.appearance = request;
                const auto* known = applied_look(*model, request);
                st.dressed = known && resident(*known);
                if (st.dressed) {
                    if (dresser_) dresser_->cancel(id);
                    st.mesh = *known;
                } else request_dress(id, model, request, priority, known ? *known : nullptr);
            }
        }
        if (auto r = ready_.find(id); r != ready_.end()) {
            const auto result = r->second;
            auto& d = *result;
            // All subscribers share the plan, including the wait for its textures.
            if (!d.applied && budget.may_start() && d.deferred_frame != current_render_frame_ &&
                textures_ready(id, d, priority)) {
                const core::profile::Zone timed("new look");
                ++stats_.dressed;
                auto d0 = std::chrono::steady_clock::now();
                const auto& ap = s.appearance;
                log::debug("appearance {} ({}): tex {} helm {} face {} hair {}/{} beard {}/{} materials {} {} {} {} {} {} {} items {} {}",
                           s.name, model->code, ap.texture, ap.helm, ap.face, ap.hair_style, ap.hair_color, ap.beard,
                           ap.beard_color, ap.material[0], ap.material[1], ap.material[2], ap.material[3],
                           ap.material[4], ap.material[5], ap.material[6], ap.material[7], ap.material[8]);
                mesh_refs_.try_emplace(d.mesh.get(), d.mesh);
                install(*d.mesh, *d.plan, upload);
                if (!applied_look(*model, d.appearance)) {
                    auto& looks = looks_[model.get()];
                    looks.model = model;
                    looks.looks.emplace_back(d.appearance, d.mesh);
                }
                d.applied = true;
                d.plan.reset();
                d.held = {};
                const double ms = Ms(std::chrono::steady_clock::now() - d0).count();
                budget.done(ms);
                stats_.dress_ms += ms;
            }
            // Once installed, even a zero budget can give this mesh to every spawn wearing it this frame. (A look sent
            // back for its textures is not applied.)
            if (d.applied) {
                st.mesh = d.mesh;
                st.dressed = true;
                dresser_->cancel(id);
            }
        }
        // Keep this spawn in the loading count until the actual outfit arrives. Do not spend a
        // second installation here, even if another subscriber already has the next plan ready.
        if (interim && st.dressed && !(look == st.appearance)) {
            st.appearance = look;
            st.dressed = false;
            const auto* known = applied_look(*model, look);
            request_dress(id, model, look, priority, known ? *known : nullptr);
        }
        const auto dress_priority = urgency == core::JobPriority::Highest ? urgency : core::JobPriority::Normal;
        const bool pending = ready_.contains(id) || (dresser_ && dresser_->prioritize_pending(id, dress_priority));
        if (pending) {
            ++stats_.undressed;
        }
        if (!st.mesh && hands_only) continue; // the default body has no held effects
        // The animation (render/actor_animate.h), as the Direct3D 12 path's actors play it too.
        SpawnAnimationStep step;
        step.id = id;
        step.spawn = &s;
        step.world = &world;
        step.player = &player_motion_;
        step.model = model.get();
        step.mesh = st.mesh.get();
        step.position = pos;
        step.heading = heading;
        step.fresh = fresh;
        step.was_alive = was_alive;
        step.dt = dt;
        step.skipped = skipped;
        step.now_ms = now_ms_;
        step.global_ms = static_cast<std::uint32_t>(texture_time_ms_);
        step.camera_view = camera_view_;
        if (s.mount_id)
            if (auto md = last_draws_.find(s.mount_id); md != last_draws_.end()) step.mount = &md->second;
        step.bone_groups = &bone_groups(*model);
        if (auto dc = debug_clips_.find(id); dc != debug_clips_.end() && dc->second.model == model.get()) {
            step.debug_clip = dc->second.clip.get();
            step.debug_restart = dc->second.fresh;
            if (!dead) dc->second.fresh = false;
        }
        step.rng = &rng_;
        ActorDraw a = animate_spawn(st, step);
        if (auto cached = bone_cache_.find(id); cached != bone_cache_.end()) cached->second.valid = false;
        if (hands_only) {
            if (pending) {
                pending_hands_ = pending_hand_effects(*st.mesh, look);
                a.mesh = &*pending_hands_;
            } else pending_hands_.reset();
            hand_pose_ = a;
            continue;
        }
        spawn_draws_.push_back(a);
        prepared_ids_.push_back(id);
        last_draws_[id] = a;
        last_spawn_poses_[id] = {pos, heading};
    }
    spawn_order_.clear();
    rider_order_.clear();
    // drawn_bone's poses of spawns no longer drawn are dropped once every kBoneCacheSweepMs, not each frame: such an
    // entry is never read meanwhile (drawn_bone asks last_draws_ first, and drawing the spawn again marks it stale).
    if (static_cast<std::uint32_t>(now_ms_ - last_bone_sweep_ms_) >= kBoneCacheSweepMs) {
        last_bone_sweep_ms_ = now_ms_;
        std::erase_if(bone_cache_, [this](const auto& kv) { return !last_draws_.contains(kv.first); });
    }
    std::erase_if(spawns_, [this](const auto& kv) {
        if (kv.second.seen) return false;
        // Gone (or past the actor clip, hidden): its appearance, if it comes back, is asked for again.
        if (dresser_) dresser_->cancel(kv.first);
        return true;
    });
    core::profile::plot("looks waiting for a texture", static_cast<float>(stats_.awaiting_textures));
    evict_idle_looks();
    model_queue_.poll(); // also serves draw_spawns callers without a world update
    stats_.model_lookups = model_queue_.stats();
}

void ActorRenderer::pose_spawns(const FrameInfo& frame, UploadBatch& upload, bool defer_lighting) {
    prepare(frame, spawn_draws_, upload, defer_lighting);
    spawn_draws_.clear();
    if (stats_.dressed)
        log::debug("dressed {} spawns in {:.2f} ms, uploaded in {:.2f} ms ({} meshes on the GPU, {} waiting)",
                   stats_.dressed, stats_.dress_ms, stats_.upload_ms, models_.size(), stats_.undressed);
    // Inside "actors prepare_spawns": what of it was new appearances, and their upload.
    if (stats_.dress_ms > 0.0) core::frame_sections::add("actors new appearances", static_cast<float>(stats_.dress_ms));
    if (stats_.upload_ms > 0.0) core::frame_sections::add("actors upload", static_cast<float>(stats_.upload_ms));
}

std::optional<bool> ActorRenderer::jump_animation_playing(std::uint32_t id) const {
    if (hand_pose(id)) return std::nullopt;
    auto it = spawns_.find(id);
    if (it == spawns_.end() || it->second.hidden || !it->second.anim.started) return std::nullopt;
    return game::mechanics::is_jump_animation(it->second.anim.anim, it->second.new_style);
}

const std::vector<std::uint8_t>& ActorRenderer::bone_groups(const assets::CharacterModel& model) {
    auto [it, fresh] = bone_groups_.try_emplace(&model);
    if (fresh) {
        // 0x4090f0 / 0x409260 by the actor's HasNewStyleHierarchicalModel (vtable +0xbc): the EQG skeletons'
        // callback or the classic one, on each bone's tag.
        it->second.reserve(model.bone_names.size());
        for (const auto& name : model.bone_names)
            it->second.push_back(model.eqg ? game::new_style_bone_group(name) : game::classic_bone_group(name));
    }
    return it->second;
}

void ActorRenderer::create_pipelines(const std::filesystem::path& shader_dir) {
    VkDevice d = vk_.device();
    VkPushConstantRange pc{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(ActorPush)};
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkDescriptorSetLayout set_layouts[kViewSet + 1] = {set_layout_, vk_.shadow_set_layout(), vk_.zone_scene_layout(),
                                                       view_set_layout_};
    li.setLayoutCount = kViewSet + 1;
    li.pSetLayouts = set_layouts;
    li.pushConstantRangeCount = 1;
    li.pPushConstantRanges = &pc;
    check_created(vkCreatePipelineLayout(d, &li, nullptr, &layout_), layout_, "vkCreatePipelineLayout");

    PipelineShader vs(d, scene_shader(vk_, shader_dir, "actor.vert.spv", scene_));
    PipelineShader fs(d, scene_ ? scene_shader(vk_, shader_dir, "actor.frag.spv") : shader_dir / "actor_preview.frag.spv");
    VkPipelineShaderStageCreateInfo stages[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr},
    };
    VkVertexInputBindingDescription vb{0, sizeof(ActorVertex), VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attrs[] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(ActorVertex, position)},
        {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(ActorVertex, normal)},
        {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(ActorVertex, uv)},
        {3, 0, VK_FORMAT_R16G16B16A16_UINT, offsetof(ActorVertex, bones)},
        {4, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(ActorVertex, weights)},
        {5, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(ActorVertex, uv2)},
        {6, 0, VK_FORMAT_R8G8B8A8_SNORM, offsetof(ActorVertex, tangent)},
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
    VkPipelineRenderingCreateInfo ri = vk_.scene_rendering(scene_);

    // Multisampled, the opaque pass turns the alpha test into coverage: the fragment shader's constant_id 0 makes
    // its alpha the coverage and writes it as gl_SampleMask (shaders/actor.frag). Not fixed-function
    // alpha-to-coverage, which with discard lost zone geometry on Radeon RX 9070 XT (zone_renderer.cpp).
    const VkBool32 coverage = vk_.scene_samples() != VK_SAMPLE_COUNT_1_BIT ? VK_TRUE : VK_FALSE;
    // constant_id 2: the additive pass (actor.frag kAdditive); 4: Character Lamp Light, Fast (kLampSum).
    constexpr std::uint32_t kSpecCount = 5;
    const VkSpecializationMapEntry spec_entries[kSpecCount] = {
        {0, 0, sizeof(VkBool32)}, {2, sizeof(VkBool32), sizeof(VkBool32)},
        {3, 2 * sizeof(VkBool32), sizeof(VkBool32)}, {1, 3 * sizeof(VkBool32), sizeof(VkBool32)},
        {4, 4 * sizeof(VkBool32), sizeof(VkBool32)}};
    VkBool32 spec_values[kSpecCount] = {VK_FALSE, VK_FALSE, scene_ ? VK_FALSE : VK_TRUE,
                                        static_cast<VkBool32>(vk_.scene_samples()), VK_FALSE};
    VkSpecializationInfo spec{kSpecCount, spec_entries, sizeof(spec_values), spec_values};
    stages[1].pSpecializationInfo = &spec;

    // The scene's renderer makes each pass twice: as before, and with Character Lamp Light's records (kLampSum).
    const int variants = scene_ ? 2 : 1;
    for (int built = 0; built < 3 * variants; ++built) {
        const int pass = built % 3;
        const bool lamp_sum = built >= 3;
        spec_values[4] = lamp_sum ? VK_TRUE : VK_FALSE;
        spec_values[0] = pass == 0 ? (scene_ ? coverage : VK_TRUE) : VK_FALSE;
        spec_values[1] = pass == 2 ? VK_TRUE : VK_FALSE;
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
            // A preview exports straight alpha after resolving its coverage; keep that coverage bounded.
            ba.dstAlphaBlendFactor = scene_ ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            ba.alphaBlendOp = VK_BLEND_OP_ADD;
        }
        // The opaque pass draws the characters' own motion; the blended one (a see-through shield, hair) its motion
        // too, over what shows through it, and the reactive mask; the additive one (an ice shield's rim, a glow) the
        // reactive mask, and its motion only where it adds something to see (actor.frag kAdditive): left to the
        // background's motion, the rim stayed behind as the character turned, a second outline in the generated frame.
        const SceneOutput output = pass == 0   ? SceneOutput::Motion
                                   : pass == 1 ? SceneOutput::MotionReactive
                                               : SceneOutput::MotionReactiveWhereSeen;
        const SceneBlends blends = vk_.scene_blends(ba, output, scene_);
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
        VkPipeline* pipeline = lamp_sum ? &lamp_pipelines_[pass] : &pipelines_[pass];
        vk_check(make_pipeline(d, vk_.pipeline_cache(), info, pipeline, lamp_sum ? "actor lamp sum" : "actor"),
                 "vkCreateGraphicsPipelines (actors)");
    }

    if (!scene_) return; // Preview views only draw the colour passes.

    // The isometric camera's silhouette (draw_silhouette): the same skinning, a flat colour where the actor is behind
    // what is drawn already (reverse-Z: a smaller depth is farther), blended over it (premultiplied), no depth write.
    {
        PipelineShader xfs(d, scene_shader(vk_, shader_dir, "actor_silhouette.frag.spv"));
        VkPipelineShaderStageCreateInfo xstages[2] = {
            stages[0],
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, xfs, "main",
             nullptr},
        };
        xstages[0].pSpecializationInfo = nullptr;
        VkPipelineMultisampleStateCreateInfo xms = ms;
        xms.alphaToCoverageEnable = VK_FALSE;
        VkPipelineDepthStencilStateCreateInfo xdss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        xdss.depthTestEnable = VK_TRUE;
        xdss.depthWriteEnable = VK_FALSE;
        xdss.depthCompareOp = VK_COMPARE_OP_LESS;
        VkPipelineColorBlendAttachmentState xba{};
        xba.colorWriteMask = 0xf;
        xba.blendEnable = VK_TRUE;
        xba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        xba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        xba.colorBlendOp = VK_BLEND_OP_ADD;
        xba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        xba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        xba.alphaBlendOp = VK_BLEND_OP_ADD;
        const SceneBlends xblends = vk_.scene_blends(xba, SceneOutput::Reactive, scene_);
        const VkPipelineColorBlendStateCreateInfo xcb = xblends.info();
        VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        info.pNext = &ri;
        info.stageCount = 2;
        info.pStages = xstages;
        info.pVertexInputState = &vi;
        info.pInputAssemblyState = &ia;
        info.pViewportState = &vp;
        info.pRasterizationState = &rs;
        info.pMultisampleState = &xms;
        info.pDepthStencilState = &xdss;
        info.pColorBlendState = &xcb;
        info.pDynamicState = &ds;
        info.layout = layout_;
        vk_check(make_pipeline(d, vk_.pipeline_cache(), info, &silhouette_pipeline_, "actor silhouette"),
                 "vkCreateGraphicsPipelines (actor silhouette)");
    }

    // Shadow casters (draw_shadow): skinned with the cascade as view_proj, depth only, no culling.
    PipelineShader svs(d, shader_dir / "actor_shadow.vert.spv");
    PipelineShader sfs(d, shader_dir / "actor_shadow.frag.spv");
    VkPipelineShaderStageCreateInfo shadow_stages[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, svs, "main", nullptr},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, sfs, "main", nullptr},
    };
    VkPipelineRasterizationStateCreateInfo srs = rs;
    srs.cullMode = VK_CULL_MODE_NONE;
    srs.depthBiasEnable = VK_TRUE;
    VkPipelineMultisampleStateCreateInfo sms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    sms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo sdss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    sdss.depthTestEnable = VK_TRUE;
    sdss.depthWriteEnable = VK_TRUE;
    sdss.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    VkPipelineColorBlendStateCreateInfo scb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    VkDynamicState sdyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS};
    VkPipelineDynamicStateCreateInfo sds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    sds.dynamicStateCount = 3;
    sds.pDynamicStates = sdyn;
    VkPipelineRenderingCreateInfo sri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    sri.depthAttachmentFormat = vk_.shadow_format();
    VkGraphicsPipelineCreateInfo sinfo{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    sinfo.pNext = &sri;
    sinfo.stageCount = 2;
    sinfo.pStages = shadow_stages;
    VkVertexInputAttributeDescription shadow_attrs[] = {attrs[0], attrs[2], attrs[3], attrs[4]}; // no normal
    VkPipelineVertexInputStateCreateInfo svi = vi;
    svi.vertexAttributeDescriptionCount = 4;
    svi.pVertexAttributeDescriptions = shadow_attrs;
    sinfo.pVertexInputState = &svi;
    sinfo.pInputAssemblyState = &ia;
    sinfo.pViewportState = &vp;
    sinfo.pRasterizationState = &srs;
    sinfo.pMultisampleState = &sms;
    sinfo.pDepthStencilState = &sdss;
    sinfo.pColorBlendState = &scb;
    sinfo.pDynamicState = &sds;
    sinfo.layout = layout_;
    vk_check(make_pipeline(d, vk_.pipeline_cache(), sinfo, &shadow_pipeline_, "actor shadow"),
             "vkCreateGraphicsPipelines (actor shadows)");

    // The lights' shadow cubes (draw_point_shadow): the same, writing the distance, with no bias.
    PipelineShader pvs(d, shader_dir / "actor_point_shadow.vert.spv");
    PipelineShader pfs(d, shader_dir / "actor_point_shadow.frag.spv");
    shadow_stages[0].module = pvs;
    shadow_stages[1].module = pfs;
    srs.depthBiasEnable = VK_FALSE;
    sds.dynamicStateCount = 2;
    vk_check(make_pipeline(d, vk_.pipeline_cache(), sinfo, &point_shadow_pipeline_, "actor point shadow"),
             "vkCreateGraphicsPipelines (actor point shadows)");
    if (vk_.scene_options().quality.reflections) {
        PipelineShader mirror_vs(d, shader_dir / "actor_mirror.vert.spv");
        PipelineShader mirror_fs(d, shader_dir / "actor_mirror.frag.spv");
        shadow_stages[0].module = mirror_vs;
        shadow_stages[1].module = mirror_fs;
        const VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
        sri.depthAttachmentFormat = vk_.depth_format();
        sri.colorAttachmentCount = 1;
        sri.pColorAttachmentFormats = &format;
        sdss.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;
        VkPipelineColorBlendAttachmentState attachment{};
        attachment.colorWriteMask = 0xf;
        scb.attachmentCount = 1;
        scb.pAttachments = &attachment;
        vk_check(make_pipeline(d, vk_.pipeline_cache(), sinfo, &mirror_pipeline_, "actor mirror"),
                 "vkCreateGraphicsPipelines (actor mirror)");
    }
}

} // namespace hailstone::render
