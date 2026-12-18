#include "render/actor_renderer.h"
#include "render/actor_capacity.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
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

// The actors' set (shaders/actor.frag): 0 the bones, 1 the lighting, 2 Character Lamp Light's records, 3 the textures.
constexpr std::uint32_t kLampRecordsBinding = 2;
constexpr std::uint32_t kTexturesBinding = 3;
constexpr std::uint32_t kActorSetBindings = kActorSetBuffers + 1;

// What an animation pack's `style=` and `combat` conditions read for a spawn (docs/research/animation-packs.md
// "Weapon styles"): a shield in the secondary is SH, something in both hands DW, an instrument or empty hands none.
// A primary alone is taken as two-handed, the proposal's guess before an attack tells; the attack that would correct
// it, the local player's own item types and the two-handed kinds are not read yet. Shields are the stock list's
// (game::is_shield_model without ActorTagInfo.txt's table, which the renderer does not hold).
assets::PackState pack_state(const game::Spawn& s) {
    assets::PackState st;
    st.class_id = s.class_id;
    // +0x14c's 0x4 / 0x8: aggressive, the flags the EQG ready stance reads (game/spawn_animation.h).
    st.combat = (s.player_state & 0xcu) != 0;
    const std::uint32_t primary = s.appearance.material[game::kSlotPrimary];
    const std::uint32_t secondary = s.appearance.material[game::kSlotSecondary];
    if (game::holds_instrument(s) || (!primary && !secondary)) st.style = assets::kPackStyleNone;
    else if (secondary && game::is_shield_model(secondary, nullptr)) st.style = assets::kPackStyleSH;
    else if (primary && secondary) st.style = assets::kPackStyleDW;
    else if (primary) st.style = assets::kPackStyle2H;
    else st.style = assets::kPackStyle1H;
    // `weapon=`: the hands' item types as known (game::held_types): the local player's exact, another spawn's from
    // its attacks; a weapon not known yet matches no weapon= rule.
    static_assert(game::kHeldNothing == assets::kPackHandNothing && game::kHeldUnknown == assets::kPackHandUnknown);
    const game::HeldTypes held = game::held_types(s, nullptr);
    assets::set_pack_weapons(st, held.primary, held.secondary);
    return st;
}

// Frames an appearance may wait for a texture another appearance job is reading (prepare_spawns), about half a second.
constexpr int kMaxDressDefer = 30;

// OP_Animation's speed byte is in tenths (HandleWorldMessage's case 0x7177): the packet's 10 is a rate of 1.
constexpr float kActionSpeedTenths = 10.0f;

struct GpuVertex {
    glm::vec3 position;
    glm::vec3 normal;
    glm::vec2 uv;
    std::array<std::uint16_t, 4> bones;
    glm::vec4 weights;
    glm::vec2 uv2;
    std::uint32_t tangent; // assets/mesh_tangents.h, packed (R8G8B8A8_SNORM), in the vertex's skin space; 0: none
};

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
    by_look_.clear();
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
    if (!mapped || vk_.scene_options().actor_lamps != ActorLampLight::Fast || !frame.particle_lamps ||
        lighting_.params.x < 0.5f || !(lighting_.vision.w > 0.0f))
        return false;
    const auto t0 = std::chrono::steady_clock::now();
    const ParticleLampGrid& zone = *frame.particle_lamps;
    const ActorLampScene scene = actor_lamp_scene(zone.grid, zone.lights,
                                                  lamp_sum_.linear_colors(zone.lights, lighting_.vision.w),
                                                  frame.shadowed_lamps, lighting_);
    // The table is read only at the bone offsets drawn this frame, each written here: a record, or none.
    auto* table = reinterpret_cast<std::uint32_t*>(mapped);
    auto* records = reinterpret_cast<ActorLampRecord*>(mapped + kActorLampTableBytes);
    std::uint32_t used = 0;
    for (const Prepared& p : prepared_) {
        if (!p.gpu || p.bone_offset >= kActorLampSlots) continue;
        std::uint32_t record = kNoActorLampRecord;
        if (used < kMaxActorLampRecords &&
            lamp_sum_.build(scene, p.center, p.radius, p.bone_offset, lamp_record_, stats_.lamps)) {
            std::memcpy(&records[used], &lamp_record_, sizeof(ActorLampRecord));
            record = used++;
        }
        table[p.bone_offset] = record;
    }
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

std::string ActorRenderer::TextureRef::key() const {
    auto id = assets::texture_identity(name, item_archive);
    if (map) id += *map == assets::TextureMap::Normal ? "#n" : "#r";
    else if (environment) id += "#env";
    else if (use == TextureUse::Data) id += "#data";
    else {
        if (masked) id += "#m";
        if (use == TextureUse::OpaqueColor) id += "#o";
    }
    return id;
}

ActorRenderer::ReadTexture ActorRenderer::read_texture(const assets::CharacterLibrary& library, const TextureRef& ref, bool stream) {
    ReadTexture t;
    {
        assets::CharacterLookups rec; // what the image depends on, for the next zone (adopt)
        const std::string_view archive = ref.item_archive ? *ref.item_archive : std::string_view{};
        if (ref.environment) {
            if (auto data = library.read_file(ref.name, archive)) t.image = assets::decode_environment_as_octahedral(*data);
            if (!t.image) t.error = "missing or invalid environment map";
        } else if (stream && ref.map && !ref.name.starts_with("layers:")) {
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
        // Read here: a default mesh, the model viewer's draws, or (after prepare_spawns waited its frames for it) a
        // texture another job claimed.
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
    std::vector<GpuVertex> vertices;
    vertices.reserve(model.vertices.size());
    for (const auto& v : model.vertices)
        vertices.push_back({v.position, v.normal, v.uv, v.bones, v.weights, v.uv2, assets::pack_tangent(v.tangent)});
    auto bytes = std::as_bytes(std::span(vertices));
    plan.vertices.assign(bytes.begin(), bytes.end());
    for (const auto& p : model.parts) {
        const auto& m = model.materials[p.material];
        if (m.blend == assets::BlendMode::Invisible || m.frames.empty()) continue;
        MeshPlan::PartPlan pp;
        Part& part = pp.part;
        part.first_index = p.first_index;
        part.index_count = p.index_count;
        part.tint = p.material < model.tints.size() ? model.tints[p.material] : 0;
        part.two_sided = m.two_sided;
        MaterialState st = material_state(m);
        for (const auto& frame : m.frames)
            pp.frames.push_back({frame, st.masked_texture,
                                 st.alpha_unused() ? TextureUse::OpaqueColor : TextureUse::Color, std::nullopt});
        part.frame_delay_ms = m.frame_delay_ms;
        if (!m.tint_layer.empty()) pp.texture2 = TextureRef{m.tint_layer, false, TextureUse::Color, std::nullopt};
        pp.normal = {m.frames.front(), false, TextureUse::Data, assets::TextureMap::Normal};
        pp.rough = {m.frames.front(), false, TextureUse::Data, assets::TextureMap::Roughness};
        const bool lava = actor_lava_surface(m.eqg_shader);
        const bool lava2 = m.eqg_shader == assets::EqgShader::Lava2;
        const bool banner = m.banner_base_tint != 0;
        auto kind = ActorMaterial::Plain;
        if (st.lit && m.blend == assets::BlendMode::Opaque && !banner && !lava &&
            m.eqg_shader != assets::EqgShader::WaterFall) {
            kind = actor_material(m.frames.front());
            if (kind == ActorMaterial::Plain) kind = actor_material(m.name);
        }
        part.native_surface = has_actor_surface(m.effect) || m.eqg_shader == assets::EqgShader::WaterFall || lava ||
                              banner || m.animation || m.additive_by_alpha;
        if (part.native_surface || kind != ActorMaterial::Plain) {
            part.surface = actor_surface(m.effect, 0, 0);
            part.surface.slots.z |= static_cast<unsigned>(kind) << 11;
            if (m.animation) {
                part.surface.slots.z |= kActorSurfaceAnimated;
                part.animation = m.animation;
            }
            if (m.additive_by_alpha) part.surface.slots.z |= kActorSurfaceAlphaAdd;
            pp.packed_normal = m.effect.packed_normal || lava2;
            pp.glow = m.effect.glow || lava2;
            if (!m.effect.normal_map.empty())
                pp.native_normal = TextureRef{m.effect.normal_map, false, TextureUse::Data, std::nullopt};
            if (!lava2 && m.effect.reflective && !m.effect.textures.empty() && !m.effect.textures[0].empty())
                pp.auxiliary_surface = TextureRef{m.effect.textures[0], false, TextureUse::Color, std::nullopt, true};
            if (banner) {
                part.surface.slots.z |= kActorSurfaceBanner;
                part.surface.slots.w = m.banner_base_tint;
            } else if (actor_takes_coverage(m)) {
                pp.coverage = TextureRef{m.effect.coverage_map, false, TextureUse::OpaqueColor, std::nullopt};
            }
            if (m.eqg_shader == assets::EqgShader::WaterFall) part.surface.slots.z |= kActorSurfaceWaterFall;
            if (lava) {
                part.surface.slots.z |= lava2 ? kActorSurfaceLava2 : kActorSurfaceLava;
                if (!m.effect.textures.empty() && !m.effect.textures[0].empty())
                    pp.secondary = TextureRef{m.effect.textures[0], false, TextureUse::OpaqueColor, std::nullopt};
                if (m.effect.textures.size() > 1 && !m.effect.textures[1].empty())
                    pp.native_normal = TextureRef{m.effect.textures[1], false, TextureUse::Data, std::nullopt};
                if (lava2 && m.effect.textures.size() > 2 && !m.effect.textures[2].empty())
                    pp.auxiliary_surface = TextureRef{m.effect.textures[2], false, TextureUse::Data, std::nullopt};
            }
        }
        if (m.item_archive) {
            for (auto& frame : pp.frames) frame.item_archive = m.item_archive;
            pp.normal.item_archive = pp.rough.item_archive = m.item_archive;
            for (auto* ref : {&pp.texture2, &pp.native_normal, &pp.auxiliary_surface, &pp.coverage, &pp.secondary})
                if (*ref) (*ref)->item_archive = m.item_archive;
        }
        part.pass = static_cast<Pass>(st.pass);
        part.alpha_ref = st.alpha_ref;
        part.opacity = st.opacity;
        part.fog = st.fog;
        part.lit = st.lit;
        plan.parts.push_back(std::move(pp));
    }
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
    const auto resolve = [&](const TextureRef& ref) {
        const auto slot = slot_for(ref, plan, upload);
        g.capacity_blocked = g.capacity_blocked || texture_slots_.at(ref.key()).capacity_blocked;
        return slot;
    };
    for (auto& pp : plan.parts) {
        Part part = pp.part;
        for (const auto& frame : pp.frames) part.frames.push_back(resolve(frame));
        part.texture = part.frames.front();
        if (pp.texture2) {
            const auto slot = resolve(*pp.texture2);
            if (slot != 0 || (part.surface.slots.z & kActorSurfaceBanner) == 0) part.texture2 = slot;
        }
        part.normal_map = resolve(pp.normal);
        part.rough_map = resolve(pp.rough);
        if (pp.native_normal) part.surface.slots.x = resolve(*pp.native_normal);
        if (pp.auxiliary_surface) part.surface.slots.y = resolve(*pp.auxiliary_surface);
        if (pp.coverage) {
            part.surface.slots.w = resolve(*pp.coverage);
            if (part.surface.slots.w != 0) part.surface.slots.z |= kActorSurfaceCoverage;
        }
        if (pp.secondary) part.surface.slots.w = resolve(*pp.secondary);
        if (part.surface.slots.x != 0) {
            if (pp.packed_normal) part.surface.slots.z |= kActorSurfacePackedNormal | kActorSurfaceSpecular;
            if (pp.glow) part.surface.slots.z |= kActorSurfaceGlow;
        }
        // A missing optional map keeps the pack normal / unreflected surface; slot zero is the white placeholder.
        if (pp.auxiliary_surface && pp.auxiliary_surface->environment && part.surface.slots.y != 0 &&
            part.surface.params.z > 0.0f)
            part.surface.slots.z |= kActorSurfaceReflective;
        g.parts.push_back(part);
    }
    std::stable_sort(g.parts.begin(), g.parts.end(), [](const Part& a, const Part& b) { return a.pass < b.pass; });
    g.pass_offsets = pass_offsets_of(g.parts);
    {
        std::vector<ShadowPart> shadow_parts;
        shadow_parts.reserve(g.parts.size());
        for (const Part& part : g.parts)
            shadow_parts.push_back({part.first_index, part.index_count, part.pass == Pass::Opaque, part.alpha_ref});
        g.shadow_draws = shadow_draws_of(shadow_parts);
        g.hides_parts =
            std::any_of(g.parts.begin(), g.parts.end(), [](const Part& part) { return part.animation != nullptr; });
    }
    g.used = true;
    g.last_frame = vk_.frames_begun();
    g.last_ms = now_ms_;
    g.vertices = upload.buffer(plan.vertices, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    g.indices = upload.buffer(std::as_bytes(std::span(model.indices)), VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    stats_.models = models_.size() + 1;
    return &models_.emplace(&model, std::move(g)).first->second;
}

bool ActorRenderer::waits_for_claimed(const MeshPlan& plan) const {
    if (!claims_) return false;
    auto waits = [&](const TextureRef& ref) {
        const std::string key = ref.key();
        return !texture_slots_.contains(key) && !plan.textures.contains(key) && claims_->pending(key);
    };
    for (const auto& pp : plan.parts) {
        if (std::any_of(pp.frames.begin(), pp.frames.end(), waits) ||
            (pp.texture2 && waits(*pp.texture2)) || waits(pp.normal) || waits(pp.rough) ||
            (pp.native_normal && waits(*pp.native_normal)) || (pp.auxiliary_surface && waits(*pp.auxiliary_surface)) ||
            (pp.coverage && waits(*pp.coverage)) || (pp.secondary && waits(*pp.secondary)))
            return true;
    }
    return false;
}

ActorRenderer::Dressing ActorRenderer::dress_off_thread(const assets::CharacterLibrary& library,
                                                        std::shared_ptr<const assets::CharacterModel> model,
                                                        const game::Appearance& appearance,
                                                        std::shared_ptr<TextureClaims> claims,
                                                        std::shared_ptr<const assets::CharacterMesh> cached, bool stream) {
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
    auto read = [&](const TextureRef& ref) {
        std::string key = ref.key();
        if (!d.plan->textures.contains(key) && d.held.claim(key)) d.plan->textures.emplace(key, read_texture(library, ref, stream));
    };
    for (const auto& pp : d.plan->parts) {
        for (const auto& frame : pp.frames) read(frame);
        if (pp.texture2) read(*pp.texture2);
        read(pp.normal);
        read(pp.rough);
        if (pp.native_normal) read(*pp.native_normal);
        if (pp.auxiliary_surface) read(*pp.auxiliary_surface);
        if (pp.coverage) read(*pp.coverage);
        if (pp.secondary) read(*pp.secondary);
    }
    return d;
}

void ActorRenderer::request_dress(std::uint32_t id, const std::shared_ptr<const assets::CharacterModel>& model,
                                  const game::Appearance& appearance, core::JobPriority priority,
                                  std::shared_ptr<const assets::CharacterMesh> cached) {
    if (!dresser_) {
        claims_ = std::make_shared<TextureClaims>();
        for (const auto& kv : texture_slots_) claims_->installed(kv.first); // the textures kept from the last zone
        dresser_ = std::make_unique<ActorDressQueue<Dressing>>(ready_);
    }
    // The job holds its own references (the library, the model, the claims), never the renderer.
    dresser_->submit(id, model, appearance, [library = library_, model, appearance, claims = claims_, cached, stream = stream_actors_] {
        return dress_off_thread(*library, model, appearance, claims, cached, stream);
    }, priority);
}

void ActorRenderer::stop_dresser() {
    model_queue_.stop();
    dresser_.reset(); // joins its worker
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
    // An extension's model for the race, gender and texture (assets/actor_model_hooks.h: an M2 creature, or a new
    // race's look) comes before the game's. Asked once a look; a look it has none for keeps the game's model.
    const std::uint32_t look = (std::uint32_t{spawn.race} << 16) | (std::uint32_t{spawn.gender} << 8) |
                               spawn.appearance.texture;
    auto [extra, fresh] = by_look_.try_emplace(look);
    if (fresh && assets::has_extra_actor_model(spawn.race)) {
        extra->second.model = assets::find_extra_actor_model(spawn.race, spawn.gender, spawn.appearance.texture,
                                                             game::height_model_code(spawn.race, spawn.gender));
        extra->second.actor = extra->second.model != nullptr;
        log::debug("race {} gender {} texture {}: {}", spawn.race, spawn.gender, spawn.appearance.texture,
                   extra->second.model ? "an extension's model " + extra->second.model->code
                                       : std::string("the extension has no model; the game's"));
    }
    if (extra->second.model) return extra->second;
    return model_queue_.lookup(library_, height_tables_, spawn.race, spawn.gender, defer, urgency);
}

void ActorRenderer::poll_models(const std::shared_ptr<const game::HeightTables>& tables) {
    height_tables_ = tables;
    model_queue_.poll();
}

core::JobPriority ActorModelQueue::priority(const game::WorldState& world, std::uint32_t id, bool hidden,
                                            float distance, float clip) {
    if (id && (id == world.player_id || id == world.target_id)) return core::JobPriority::Highest;
    if (!hidden && game::spawn_draw(true, true, distance, clip) == game::SpawnDraw::Model)
        return core::JobPriority::High;
    return core::JobPriority::Normal;
}

std::optional<ActorModelQueue::Choice> ActorModelQueue::lookup(
    const std::shared_ptr<const assets::CharacterLibrary>& library,
    const std::shared_ptr<const game::HeightTables>& tables, std::uint16_t race, std::uint8_t gender, bool defer,
    core::JobPriority urgency) {
    const std::uint32_t key = (std::uint32_t{race} << 8) | gender;
    if (auto it = choices_.find(key); it != choices_.end()) return it->second;
    if (defer && jobs_ && jobs_->prioritize_pending(key, urgency)) return std::nullopt;
    auto build = [library, tables, race, gender] {
        const auto start = std::chrono::steady_clock::now();
        const std::string_view human = gender == 1 ? "HUF" : "HUM";
        const auto* rm = game::find_race_model(race, gender);
        std::string code(rm ? rm->code : std::string_view{});
        // A live asset folder renamed many models (Kael's frost giants are FSG there, GAM in RoF2): when the
        // client's code has no model, the live racedata.txt's codes for the race are tried, the spawn's gender first
        // (race 233's male GSM has no model in live; its GSN, for both genders, has).
        if (tables && (code.empty() || !library->has_model(code))) {
            for (int g : {static_cast<int>(gender), 2, 0, 1}) {
                std::string_view live = tables->racedata_code(race, static_cast<std::uint8_t>(g));
                if (!live.empty() && library->has_model(live)) {
                    code = live;
                    break;
                }
            }
        }
        Choice c;
        if (!code.empty()) {
            c.model = library->model(code);
            c.actor = c.model || library->has_model(code);
        }
        if (!c.actor) {
            c.human_fallback = true;
            c.model = library->model(human);
            c.actor = c.model != nullptr;
        }
        log::debug("race {} gender {}: model {} {}", race, gender, code,
                   c.human_fallback ? (c.model ? "not loaded, drawn as " + std::string(human) : std::string("not loaded"))
                                    : (c.model ? "loaded" : "has nothing to draw"));
        using Ms = std::chrono::duration<double, std::milli>;
        return Result{std::move(c), Ms(std::chrono::steady_clock::now() - start).count()};
    };
    if (defer) {
        if (!jobs_) jobs_ = std::make_unique<core::LatestJobs<std::uint32_t, Result>>();
        jobs_->submit(key, std::move(build), urgency);
        return std::nullopt;
    }
    // An immediate request may overtake a queued one. The library serializes builds and caches the result.
    if (jobs_) jobs_->cancel(key);
    auto result = build();
    ++stats_.synchronous;
    stats_.synchronous_ms += result.ms;
    choices_.emplace(key, result.choice);
    return result.choice;
}

void ActorModelQueue::poll() {
    if (!jobs_) return;
    for (auto& [key, result] : jobs_->take()) {
        ++stats_.resolved;
        stats_.worker_ms += result.ms;
        choices_.emplace(key, std::move(result.choice));
    }
}

ActorModelQueue::Stats ActorModelQueue::stats() const {
    Stats out = stats_;
    if (jobs_) out.pending = jobs_->pending_count();
    return out;
}

void ActorModelQueue::stop() {
    jobs_.reset(); // discard queued work and join before the library changes
    choices_.clear();
    stats_ = {};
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

PoseInput ActorRenderer::pose_input(const ActorDraw& a) {
    PoseInput in;
    in.clip = a.clip;
    in.time = a.time;
    in.loop = a.loop;
    in.previous = a.previous_clip;
    in.previous_time = a.previous_time;
    in.previous_loop = a.previous_loop;
    in.blend = a.blend;
    in.upper_clip = a.upper_clip;
    in.upper_time = a.upper_time;
    in.upper_loop = a.upper_loop;
    in.upper_previous = a.upper_previous_clip;
    in.upper_previous_time = a.upper_previous_time;
    in.upper_previous_loop = a.upper_previous_loop;
    in.upper_blend = a.upper_blend;
    in.bone_groups = a.bone_groups;
    in.global_ms = a.global_ms;
    if (a.camera_view && a.model && !a.model->live_bones.empty())
        in.view = assets::m2_camera_frame(*a.camera_view, instance_matrix(a));
    return in;
}

glm::mat4 ActorRenderer::instance_matrix(const ActorDraw& a) {
    if (a.attached) return a.parent; // the mount's bone: its scale, not the rider's own (seat_rider)
    // The actor's turn about +Z as CActorData::SetEulerRotation512
    // @0x100c4200 builds it: the heading (512ths of a turn) through the
    // math object's interpolating sin/cos tables (game/sine_table.h).
    float heading = a.yaw * 256.0f / glm::pi<float>();
    float sh = game::cmath_sin_interp(heading), ch = game::cmath_cos_interp(heading);
    glm::mat4 turn(1.0f);
    turn[0][0] = ch;
    turn[0][1] = sh;
    turn[1][0] = -sh;
    turn[1][1] = ch;
    glm::mat4 instance = glm::translate(glm::mat4(1.0f), a.position) * turn;
    return glm::scale(instance, glm::vec3(a.scale));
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
    std::vector<EquipmentBox> boxes;
    if (!(mesh.held_reach > 0.0f) || mesh.first_held_vertex >= mesh.vertices.size()) return boxes;
    std::unordered_map<std::uint16_t, std::size_t> indices;
    for (const auto& v : std::span(mesh.vertices).subspan(mesh.first_held_vertex)) {
        // Positive weights in actor.vert put the result in the convex hull of the transformed boxes.
        // Retain the full clip bound if a vertex cannot be bounded that way.
        if (v.weights.x < 0.0f) return {};
        bool influenced = false;
        for (std::size_t k = 0; k < v.bones.size(); ++k) {
            if (!(v.weights[static_cast<glm::length_t>(k)] > 0.0f)) continue;
            influenced = true;
            const auto bone = v.bones[k];
            const auto [it, added] = indices.try_emplace(bone, boxes.size());
            if (added) boxes.push_back({bone, v.position, v.position});
            else {
                auto& box = boxes[it->second];
                box.lo = glm::min(box.lo, v.position);
                box.hi = glm::max(box.hi, v.position);
            }
        }
        if (!influenced) return {};
    }
    return boxes;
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

bool ActorRenderer::standing(const ActorDraw& a) {
    if (!a.model || !a.clip) return a.model != nullptr;
    return a.clip == a.model->clip("P01", a.holding, a.pack) || a.clip == a.model->clip("O01", a.holding, a.pack) ||
           a.clip == a.model->clip("");
}

bool ActorRenderer::drawn_standing(std::uint32_t id) const {
    auto it = last_draws_.find(id);
    return it != last_draws_.end() && standing(it->second);
}

bool ActorRenderer::drawn_playing(std::uint32_t id, std::string_view code, float& time) const {
    auto it = last_draws_.find(id);
    return it != last_draws_.end() && playing(it->second, code, time);
}

bool ActorRenderer::takes_clip_looks(const ActorDraw& a) {
    if (a.clip && !a.clip->part_looks.empty()) return true;
    return a.previous_clip && a.blend < 1.0f && !a.previous_clip->part_looks.empty();
}

bool ActorRenderer::clip_names_part(const ActorDraw& a, const assets::MaterialAnimation* animation) {
    auto names = [&](const assets::AnimationClip* clip) {
        return clip && std::any_of(clip->part_looks.begin(), clip->part_looks.end(),
                                   [&](const assets::ClipPartLook& p) { return p.animation == animation; });
    };
    return names(a.clip) || (a.blend < 1.0f && names(a.previous_clip));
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

bool ActorRenderer::playing(const ActorDraw& a, std::string_view code, float& time) {
    if (!a.model) return false;
    const assets::AnimationClip* clip = a.model->clip(code, a.holding, a.pack);
    if (!clip) return false;
    // The time into the clip's current play (a looping clip's time runs on past its length).
    auto into = [&](float t, bool loop) {
        const float length = clip->duration_seconds();
        return loop && length > 0.0f ? std::fmod(std::max(t, 0.0f), length) : t;
    };
    if (a.clip == clip) {
        time = into(a.time, a.loop);
        return true;
    }
    if (a.upper_clip == clip) {
        time = into(a.upper_time, a.upper_loop);
        return true;
    }
    return false;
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

void ActorRenderer::pose_instances(std::span<const ActorDraw> actors, std::span<PoseJob> jobs,
                                   std::span<glm::mat4> bones) {
    core::parallel_for(jobs.size(), kPoseGrain, [&](std::size_t begin, std::size_t end) {
        thread_local std::vector<assets::BonePose> local, previous;
        thread_local std::vector<glm::mat4> world;
        const ActorDraw* cached = nullptr;
        const assets::CharacterMesh* cached_mesh = nullptr;
        for (std::size_t j = begin; j < end; ++j) {
            PoseJob& job = jobs[j];
            job.posed = false;
            const ActorDraw& a = actors[job.actor];
            const glm::mat4 instance = instance_matrix(a);
            if (job.reuse && job.local_cache && std::size_t{job.first} + job.count <= bones.size()) {
                for (std::size_t b = 0; b < job.count; ++b)
                    bones[job.first + b] = instance * job.local_cache[b];
                job.posed = true;
                continue;
            }
            // The worker's immediately preceding model-space skin is reusable for synchronised
            // copies. Never share camera-driven bones, layered actions or moving equipment.
            const bool simple = !a.upper_clip && !a.upper_previous_clip && !a.previous_clip &&
                                a.model->live_bones.empty() && job.mesh->posed.empty();
            if (!(simple && cached && cached_mesh == job.mesh && cached->model == a.model &&
                  cached->clip == a.clip && cached->time == a.time && cached->loop == a.loop &&
                  cached->global_ms == a.global_ms)) {
                cached = nullptr;
                pose_bones(a, local, previous, world);
                a.model->skin(world);
                assets::CharacterMesh::PoseClock clock;
                clock.time_ms = a.global_ms;
                clock.camera_view = a.camera_view ? &*a.camera_view : nullptr;
                clock.instance = instance;
                if (!job.mesh->append_skin_bones(world, job.mesh->posed.empty() ? nullptr : &clock)) continue;
                if (simple) {
                    cached = &a;
                    cached_mesh = job.mesh;
                }
            }
            if (world.size() != job.count || std::size_t{job.first} + job.count > bones.size()) continue;
            if (job.local_cache) std::copy(world.begin(), world.end(), job.local_cache);
            glm::mat4* out = bones.data() + job.first;
            for (std::size_t b = 0; b < world.size(); ++b) out[b] = instance * world[b];
            job.posed = true;
        }
    });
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
    ActorDraw actor;
    actor.model = &model;
    actor.scale = spawn.heights.model_scale;
    const auto position = spawn.display_valid ? spawn.display_position : spawn.position;
    actor.position = position + glm::vec3(0.0f, 0.0f, model_z_offset(model, actor.scale, tables));
    actor.yaw = game::heading_to_yaw(spawn.display_valid ? spawn.display_heading : spawn.heading);
    return actor;
}

bool ActorRenderer::bone_world(const ActorDraw& a, int bone, glm::mat4& world) {
    if (!a.model || !a.clip || bone < 0) return false;
    std::vector<assets::BonePose> local, previous;
    std::vector<glm::mat4> bones;
    pose_bones(a, local, previous, bones);
    if (static_cast<std::size_t>(bone) >= bones.size()) return false;
    world = instance_matrix(a) * bones[static_cast<std::size_t>(bone)];
    return true;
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

bool ActorRenderer::seat_rider(const ActorDraw& mount, ActorDraw& rider, const game::HeightTables* tables) {
    if (!mount.model || !rider.model) return false;
    int bone = mount.model->mount_point_bone(rider.model->code);
    glm::mat4 at;
    if (bone < 0 || !bone_world(mount, bone, at)) return false;
    // EQGraphicsDX9: the bone's attach (CEQBone vf4 -> the actor's vtable +0x270, CHierarchicalActor @0x10041680,
    // called from UpdateBoneMatrices at 0x10049dec with the bone's acc, bone + 0xa0) copies the bone's world matrix
    // into the rider's model as its world matrix (model vf+0x10 @0x1004a6a0: a plain matrix copy to +0xc) before
    // the rider's bones are composed from it. The rider is drawn in the mount bone's frame, the mount's scale
    // included; its own actor scale and location are not used.
    rider.parent = at;
    // An EQG rider's ROOT_BONE keys are lowered by its moddat.ini ROffset in its model units (the animation loader,
    // 0x1003cd55), so the drop is in the bone's frame too: model_z_offset gives it in the world for a standing actor.
    if (rider.model->eqg)
        rider.parent =
            at * glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, model_z_offset(*rider.model, 1.0f, tables)));
    rider.attached = true;
    rider.position = glm::vec3(rider.parent[3]); // bounds and culling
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
    std::vector<assets::BonePose> local, previous;
    std::vector<glm::mat4> world;
    pose_bones(a, local, previous, world);
    glm::mat4 instance = instance_matrix(a);
    for (std::size_t b = 0; b < world.size() && b < m.parents.size(); ++b) {
        if (m.parents[b] < 0) continue;
        glm::vec3 child(instance * world[b][3]);
        glm::vec3 parent(instance * world[static_cast<std::size_t>(m.parents[b])][3]);
        out.bones.emplace_back(parent, child);
    }
    m.skin(world);
    if (!mesh->append_skin_bones(world)) return false;
    for (auto& w : world) w = instance * w;
    std::vector<glm::vec3> skinned(mesh->vertices.size());
    for (std::size_t v = 0; v < mesh->vertices.size(); ++v) {
        const auto& sv = mesh->vertices[v];
        glm::mat4 bone(0.0f);
        for (int k = 0; k < 4; ++k) {
            if (k > 0 && !(sv.weights[k] > 0.0f)) continue;
            std::size_t b = sv.bones[static_cast<std::size_t>(k)];
            if (b < world.size()) bone += world[b] * sv.weights[k];
        }
        skinned[v] = glm::vec3(bone * glm::vec4(sv.position, 1.0f));
    }
    glm::vec3 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
    out.triangles.reserve(mesh->indices.size());
    for (std::size_t i = 0; i + 2 < mesh->indices.size(); i += 3) {
        std::uint32_t ia = mesh->indices[i], ib = mesh->indices[i + 1], ic = mesh->indices[i + 2];
        if (ia >= skinned.size() || ib >= skinned.size() || ic >= skinned.size()) continue;
        // EQG models are drawn with the opposite front face (create_pipelines / draw).
        if (m.eqg) std::swap(ib, ic);
        for (auto k : {ia, ib, ic}) {
            out.triangles.push_back(skinned[k]);
            lo = glm::min(lo, skinned[k]);
            hi = glm::max(hi, skinned[k]);
        }
    }
    if (out.triangles.empty()) return false;
    out.center = (lo + hi) * 0.5f;
    for (const auto& p : out.triangles) out.radius = std::max(out.radius, glm::length(p - out.center));
    return true;
}

bool ActorRenderer::spawn_local_triangles(std::uint32_t id, std::vector<glm::vec3>& out) const {
    out.clear();
    auto at = last_spawn_poses_.find(id);
    SpawnPose pose;
    if (at == last_spawn_poses_.end() || !spawn_pose(id, pose)) return false;
    const auto [origin, heading] = at->second;
    const float sh = game::cmath_sin_interp(heading), ch = game::cmath_cos_interp(heading);
    out.reserve(pose.triangles.size());
    for (const auto& p : pose.triangles) {
        const glm::vec3 d = p - origin;
        out.emplace_back(ch * d.x + sh * d.y, -sh * d.x + ch * d.y, d.z);
    }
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

bool actor_needs_pose(const Frustum* view, const glm::vec3& center, float radius, bool sun,
                      const glm::vec3& shadow_from, float shadow_reach, const PointShadowReach& points,
                      bool* visible) {
    const bool seen = !view || box_in_frustum(*view, sphere_box(center, radius));
    if (visible) *visible = seen;
    return seen || ((sun || points.reaches(center, radius)) &&
                    (shadow_reach <= 0.0f || glm::length(center - shadow_from) - radius <= shadow_reach));
}

void ActorRenderer::draw(const FrameInfo& frame, const glm::mat4& view_proj, const glm::vec3& camera_pos,
                         const game::ViewDistance& view, std::span<const ActorDraw> actors) {
    stream_eye_ = camera_pos;
    prepare(frame, actors);
    record(frame, view_proj, camera_pos, view);
}

std::uint32_t ActorRenderer::fit_poses(std::span<PoseJob> jobs, std::uint32_t capacity) {
    std::uint32_t used = 0;
    // The ordinary case stays a single linear pass. Under pressure, assign only the slices in priority
    // order. Keep the instance order stable for mounts, translucency and history.
    for (auto& job : jobs) {
        if (job.count > capacity - used) {
            used = 0;
            for (auto priority : {PosePriority::Focus, PosePriority::Visible, PosePriority::Equipment, PosePriority::Shadow}) {
                for (auto& candidate : jobs) {
                    if (candidate.priority != priority) continue;
                    if (candidate.count > capacity - used) {
                        candidate.first = capacity;
                        continue;
                    }
                    candidate.first = used;
                    used += candidate.count;
                }
            }
            return used;
        }
        job.first = used;
        used += job.count;
    }
    return used;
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
    auto t0 = std::chrono::steady_clock::now();
    stats_.instances = 0;
    stats_.draws = 0;
    stats_.unposed = 0;
    stats_.own_surface_tables = 0;
    prepared_.assign(actors.size(), Prepared{});
    seen_view_.reset();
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
    staged_bones_.clear();
    // The temporal upscaler's motion: a new frame makes this frame's bones the last frame's.
    const bool motion = scene_ && vk_.scene_motion();
    if (motion)
        bone_history_.begin_frame(vk_.frames_begun());
    else if (bone_history_.size())
        bone_history_.clear();
    // Planned here (the culling, the bone budget, each instance's slice of the frame's bones), posed and skinned on
    // the workers (core::parallel_for), each instance into its own slice, then the motion history here, in order.
    // An instance whose skin bindings fail leaves its slice unused.
    pose_jobs_.clear();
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
        const auto id = i < prepared_ids_.size() ? prepared_ids_[i] : 0u;
        const bool focus = id && (id == player_id_ || id == target_id_);
        auto priority = !visible ? PosePriority::Shadow : focus ? PosePriority::Focus : PosePriority::Visible;
        if (priority == PosePriority::Visible && pose_view_ && prepared_[i].radius > prepared_[i].body_radius &&
            !box_in_frustum(*pose_view_, sphere_box(a.position, prepared_[i].body_radius)))
            priority = PosePriority::Equipment;
        pose_jobs_.push_back({i, &mesh, 0, static_cast<std::uint32_t>(count), false, priority});
    }
    const std::uint32_t used = fit_poses(pose_jobs_, kMaxBones);
    std::erase_if(pose_jobs_, [&](const PoseJob& job) {
        Prepared& p = prepared_[job.actor];
        if (job.first < kMaxBones) {
            p.bone_offset = job.first;
            return false;
        }
        p.gpu = nullptr;
        p.fallback = job.priority != PosePriority::Shadow;
        return true;
    });
    if (scene_ && vk_.scene_options().quality.animation_lod) {
        const auto serial = vk_.frames_begun();
        // A cache is valid only for a continuously visible looping action with unchanged bindings.
        std::erase_if(distant_poses_, [&](const auto& kv) { return kv.second.frame + 1 < serial; });
        for (auto& job : pose_jobs_) {
            const auto& a = actors[job.actor];
            if (!a.motion_key || !a.loop || a.attached || a.upper_clip || a.previous_clip || a.upper_previous_clip ||
                !a.model->live_bones.empty() || !job.mesh->posed.empty()) continue;
            const auto& p = prepared_[job.actor];
            const auto id = job.actor < prepared_ids_.size() ? prepared_ids_[job.actor] : 0u;
            const bool focus = id && (id == player_id_ || id == target_id_);
            const auto interval = pose_interval_ms(glm::distance(a.position, stream_eye_), p.radius, focus);
            if (!interval) continue;
            auto& cache = distant_poses_[a.motion_key];
            if (cache.frame == serial) continue; // a duplicate key never shares writable storage
            job.reuse = cache.frame + 1 == serial && cache.model == a.model && cache.mesh == job.mesh &&
                        cache.clip == a.clip && cache.bones.size() == job.count && a.global_ms - cache.sampled < interval;
            cache.frame = serial;
            if (!job.reuse) {
                cache.model = a.model;
                cache.mesh = job.mesh;
                cache.clip = a.clip;
                cache.sampled = a.global_ms;
                cache.bones.resize(job.count);
            }
            job.local_cache = cache.bones.data();
        }
    }
    staged_bones_.resize(used);
    pose_instances(actors, pose_jobs_, staged_bones_);
    if (used) ensure_bones(frame.frame_slot, used);
    auto* bones = static_cast<glm::mat4*>(bones_mapped_[frame.frame_slot]);
    for (const PoseJob& job : pose_jobs_) {
        if (!job.posed) {
            if (job.local_cache) distant_poses_.erase(actors[job.actor].motion_key);
            prepared_[job.actor].gpu = nullptr;
            prepared_[job.actor].fallback = job.priority != PosePriority::Shadow;
            continue;
        }
        // The broad sphere admits an item in any animation. Draw and shadow passes now have the actual pose.
        auto& p = prepared_[job.actor];
        p.radius = posed_radius(p.gpu->equipment, std::span(staged_bones_).subspan(job.first, job.count),
                                p.center, p.body_radius, p.radius);
        // A frame ago, beside them (the same bones, or this frame's for an instance new or changed since).
        if (motion) {
            const glm::mat4* now = staged_bones_.data() + job.first;
            const auto key = actors[job.actor].motion_key;
            const std::vector<glm::mat4>* before = key ? bone_history_.keep(key, now, job.count) : nullptr;
            glm::mat4* out = bones + kMaxBones + job.first;
            if (before && before->size() == job.count) std::copy(before->begin(), before->end(), out);
            else std::copy(now, now + job.count, out);
        }
        ++stats_.instances;
    }
    if (used) {
        std::memcpy(bones, staged_bones_.data(), sizeof(glm::mat4) * used);
        vk_check(vmaFlushAllocation(vk_.allocator(), bones_[frame.frame_slot].allocation, 0, sizeof(glm::mat4) * used),
                 "flush actor bones");
        if (motion)
            vk_check(vmaFlushAllocation(vk_.allocator(), bones_[frame.frame_slot].allocation,
                                        sizeof(glm::mat4) * kMaxBones, sizeof(glm::mat4) * used),
                     "flush actor motion");
    }
    // One table per unique visible mesh, shared by its instances. Slot zero keeps every pre-existing material path
    // unchanged. The table is in the existing lighting SSBO; no new sampled-image or buffer descriptors are needed.
    lighting_data_.resize(sizeof(SceneLighting) + sizeof(ActorSurface));
    const ActorSurface plain;
    std::memcpy(lighting_data_.data() + sizeof(SceneLighting), &plain, sizeof(plain));
    surface_hidden_.assign(1, 0);
    surface_faded_.assign(1, 0);
    std::unordered_map<const GpuModel*, std::uint32_t>& surface_offsets = surface_offsets_; // kept, cleared each frame
    surface_offsets.clear();
    std::size_t surfaces_used = 1;
    // A table of `gpu`'s parts at the end of the frame's, its animated parts sampled (a spawn playing `clip` draws the
    // parts the clip changes on the clip's M2 sequence: AnimationClip::part_looks). nullopt when it does not fit.
    auto add_table = [&](const GpuModel& gpu, const ActorDraw* clip_of) -> std::optional<std::uint32_t> {
        const auto offset = actor_surface_range(surfaces_used, gpu.parts.size());
        if (!offset) {
            if (!surface_capacity_reported_) {
                log::warn("actor armor surface table full; further meshes use their base material lighting");
                surface_capacity_reported_ = true;
            }
            return std::nullopt;
        }
        surfaces_used += gpu.parts.size();
        std::size_t at = lighting_data_.size();
        lighting_data_.resize(sizeof(SceneLighting) + surfaces_used * sizeof(ActorSurface));
        surface_hidden_.resize(surfaces_used, 0);
        surface_faded_.resize(surfaces_used, 0);
        for (std::size_t k = 0; k < gpu.parts.size(); ++k) {
            const Part& part = gpu.parts[k];
            ActorSurface now = part.surface;
            if (part.animation) {
                animate_actor_surface(now, *part.animation, texture_time_ms_);
                if (clip_of && clip_of->clip && clip_of->clip->source_sequence >= 0 &&
                    clip_names_part(*clip_of, part.animation.get())) {
                    glm::vec4 color(1.0f);
                    glm::mat3 uv(1.0f);
                    const auto sequence = static_cast<std::size_t>(clip_of->clip->source_sequence);
                    const std::uint32_t sequence_ms =
                        assets::clip_source_time_ms(*clip_of->clip, clip_of->time, clip_of->loop);
                    // Mixed with the clip it blends out of, track by track (CM2Model::AnimateMT's root bone blend).
                    const auto from = assets::clip_blend_from(clip_of->previous_clip, clip_of->previous_time,
                                                              clip_of->previous_loop, clip_of->blend);
                    if (part.animation->sample_in(sequence, sequence_ms, texture_time_ms_, from ? &*from : nullptr,
                                                  color, uv))
                        set_actor_surface_look(now, color, uv);
                }
                surface_hidden_[*offset + k] = now.tint.a < kActorSurfaceUnseenAlpha ? 1 : 0;
                surface_faded_[*offset + k] = part.pass == Pass::Opaque && now.tint.a < kActorSurfaceFadedAlpha ? 1 : 0;
            }
            std::memcpy(lighting_data_.data() + at, &now, sizeof(ActorSurface));
            at += sizeof(ActorSurface);
        }
        return offset;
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
        if (takes_clip_looks(a))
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

void ActorRenderer::draw_shadow(const FrameInfo& frame, std::uint32_t cascade) {
    draw_layer(frame, cascade, nullptr, 0);
}

void ActorRenderer::draw_reflection(const FrameInfo& frame, const glm::mat4& vp, float height) {
    if (mirror_pipeline_) draw_layer(frame, 0, &vp, height);
}

void ActorRenderer::draw_layer(const FrameInfo& frame, std::uint32_t cascade, const glm::mat4* mirror, float height) {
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
    ActorPush pc{};
    pc.material.y = 1.0f; // opacity
    // Only the spawns that can reach the cascade (its clip volume, as the zone's chunks), with the sphere the lights'
    // cubes test them by.
    const Frustum frustum = frustum_from(view.view_proj);
    for (const auto& p : prepared_) {
        if (!p.gpu || (shadow_reach_ > 0.0f && glm::length(p.center - shadow_from_) - p.radius > shadow_reach_)) continue;
        if (!box_in_frustum(frustum, sphere_box(p.center, p.radius))) continue;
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
            pc.texture = animated_texture_slot(part.frames, part.texture, texture_time_ms_, part.frame_delay_ms);
            pc.material.z = p.surface_offset ? static_cast<float>(p.surface_offset + part_index) : 0.0f;
            pc.bone_offset = p.bone_offset;
            pc.material.x = part.alpha_ref;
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

bool ActorRenderer::any_in_reach(const glm::vec3& light, float radius, std::span<const float> occluder) const {
    return std::any_of(prepared_.begin(), prepared_.end(), [&](const Prepared& p) {
        return p.gpu && glm::length(p.center - light) < radius + p.radius &&
               (shadow_reach_ <= 0.0f || glm::length(p.center - shadow_from_) - p.radius <= shadow_reach_) &&
               !point_shadow_hidden(occluder, light, radius, p.center, p.radius);
    });
}

void ActorRenderer::draw_point_shadow(const FrameInfo& frame, const glm::vec3& light, float radius,
                                      std::uint32_t face, std::uint32_t skip_spawn, bool skip_around,
                                      std::span<const float> occluder, PointShadowTouched* touched) {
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
    view.camera_pos = glm::vec4(kPointShadowFaceScale, kPointShadowNear, 0.0f, 0.0f);
    if (!bind_view(frame, view)) return;
    ActorPush pc{};
    pc.tint = face;
    for (const std::size_t i : point_casters_[face]) {
        const Prepared& p = prepared_[i];
        // Its bounds, grown as point_shadow_hidden grows them for the shaders' rounding.
        if (touched) touched->add(face, p.center - light - (p.radius + kPointShadowOccluderPad),
                                  p.center - light + (p.radius + kPointShadowOccluderPad));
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
            pc.texture = animated_texture_slot(part.frames, part.texture, texture_time_ms_, part.frame_delay_ms);
            pc.material.z = p.surface_offset ? static_cast<float>(p.surface_offset + part_index) : 0.0f;
            pc.bone_offset = p.bone_offset;
            pc.material.x = part.alpha_ref;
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

std::vector<ActorRenderer::ShadowDraw> ActorRenderer::shadow_draws_of(std::span<const ShadowPart> parts) {
    std::vector<ShadowDraw> out;
    bool joinable = false; // the last draw is untextured and may take the next part
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const ShadowPart& part = parts[i];
        if (!part.opaque) {
            joinable = false;
            continue;
        }
        // The shaders' own test (pc.material.x > 0.0): a negative or NaN alpha_ref reads no texture either.
        const bool textured = part.alpha_ref > 0.0f;
        if (joinable && !textured && out.back().first_index + out.back().index_count == part.first_index) {
            out.back().index_count += part.index_count;
            continue;
        }
        out.push_back({part.first_index, part.index_count, static_cast<std::uint32_t>(i)});
        joinable = !textured;
    }
    return out;
}

void ActorRenderer::opaque_order(std::span<const glm::vec3> centers, std::span<const std::uint32_t> ids,
                                 const glm::vec3& camera, std::vector<std::size_t>& order) {
    order.resize(centers.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    const bool by_id = ids.size() == centers.size();
    // A NaN would break the sort's ordering: such a centre counts as infinitely far.
    const auto distance2 = [&](std::size_t i) {
        const glm::vec3 d = centers[i] - camera;
        const float d2 = glm::dot(d, d);
        return std::isfinite(d2) ? d2 : std::numeric_limits<float>::infinity();
    };
    // A total order (distance, id, index), so std::sort needs no stable buffer and gives one answer.
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        const float da = distance2(a), db = distance2(b);
        if (da != db) return da < db;
        if (by_id && ids[a] != ids[b]) return ids[a] < ids[b];
        return a < b;
    });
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
    ActorPush pc{};
    bool bound_set = false;
    int bound_pipeline = -1;
    // Character Lamp Light, Fast: its pipelines in a frame whose records upload_lighting wrote.
    const bool lamp_sum = lamp_records_frame_ == vk_.frames_begun() && lamp_pipelines_[0] != VK_NULL_HANDLE;
    // Only what can show in this view (posed for a shadow is not seen), tested once for the passes.
    if (!seen_view_ || *seen_view_ != view_proj) {
        seen_view_ = view_proj;
        const Frustum frustum = frustum_from(view_proj);
        seen_.resize(prepared_.size());
        for (std::size_t i = 0; i < prepared_.size(); ++i)
            seen_[i] = prepared_[i].gpu && box_in_frustum(frustum, sphere_box(prepared_[i].center, prepared_[i].radius));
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
        pc.texture = animated_texture_slot(part.frames, part.texture, texture_time_ms_, part.frame_delay_ms) |
                     part.rough_map << 16;
        pc.tint = part.tint;
        pc.texture2 = (part.texture2 == 0xffffffffu ? 0xffffu : part.texture2) | part.normal_map << 16;
        const auto surface = p.surface_offset != 0 ? p.surface_offset + static_cast<std::uint32_t>(part_index) : 0u;
        pc.bone_offset = p.bone_offset;
        pc.material = glm::vec4(part.alpha_ref, part.opacity * p.alpha,
                                actor_surface_token(surface, part.lit, part.fog), part.fog ? 1.0f : 0.0f);
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc),
                           &pc);
        vkCmdDrawIndexed(cmd, part.index_count, 1, part.first_index, 0, 0);
        ++stats_.draws;
    };
    for (int pass = first_pass; pass < end_pass; ++pass) {
        // The opaque pass once per state group (opaque_state_group), the others once, as before.
        const int groups = pass == 0 ? kOpaqueStateGroups : 1;
        for (int group = 0; group < groups; ++group) {
            for (std::size_t n = 0; n < prepared_.size(); ++n) {
                const std::size_t i = pass == 0 ? opaque_order_[n] : n;
                if (!seen_[i]) continue;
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
            if (!same_spawn) bone_history_.forget(std::uint64_t{id} + 1);
            // A new state's first look drops the old ready result and supersedes or cancels pending work.
            st = SpawnState{model, s.incarnation};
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
            // All subscribers share the plan, including the wait for a texture another job claimed.
            if (!d.applied && budget.may_start() && d.deferred_frame != current_render_frame_ &&
                d.deferred < kMaxDressDefer && d.plan && waits_for_claimed(*d.plan)) {
                ++d.deferred;
                d.deferred_frame = current_render_frame_;
            }
            if (!d.applied && budget.may_start() && d.deferred_frame != current_render_frame_) {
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
            // Once installed, even a zero budget can give this mesh to every spawn wearing it this frame.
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
        const auto* rm = game::find_race_model(s.race, s.gender);
        const bool new_style = model->eqg && rm && (rm->flags & game::kNewStyleModel);
        // A tunic-point model plays its holding variants while the spawn holds anything (CharacterModel::clip).
        const bool holding = game::holds_item(s.appearance);
        // An animation pack's rules choose a slot's clip by what the spawn holds and whether it is aggressive.
        assets::PackState pack = pack_state(s);
        if (!model->pack_sets.empty()) {
            if (!st.pack_plays) st.pack_plays = std::make_shared<SpawnPackPlays>(rng_);
            st.pack_plays->set_play(s.action_seq);
            pack.chooser = st.pack_plays.get();
        }
        auto find_clip = [&](std::string_view c) { return model->clip(c, holding, pack); };
        auto has_clip = [&](std::string_view c) { return find_clip(c) != nullptr; };
        auto rand_int = [this] { return static_cast<int>(rng_() & 0x7fff); }; // the C rand()'s range
        const game::Spawn* mount = nullptr;
        if (auto m = s.mount_id ? world.spawns.find(s.mount_id) : world.spawns.end(); m != world.spawns.end())
            mount = &m->second;
        const bool is_player = id == world.player_id;
        // PlayerBase::HasProperty(1): the humanoid body type.
        const bool humanoid = s.has_property(1);
        ActorLayers& layers = st.layers;
        if (skipped > 0.0f) layers.advance_skipped(skipped);
        GroupTrack& lower = layers.group[game::kLowerBones];
        // Keep one-shot actions and their classic follow-up queue in control during a correction.
        const bool allow_correction = !is_player && !layers.action &&
                                      (!st.action_seq_known || s.action_seq == st.action_seq);
        const auto motion_input = is_player && player_motion_.valid
                                      ? game::Spawn::AnimationMotion{player_motion_.velocity, player_motion_.speed_run}
                                      : s.animation_motion(allow_correction);

        // The movement / posture clip as the original chooses it (game/spawn_animation.h).
        game::SpawnAnimInput in;
        in.velocity = motion_input.velocity;
        in.speed_run = motion_input.speed_run;
        in.mounted = mount != nullptr;
        if (mount && new_style) {
            in.velocity = mount->stalled ? glm::vec3(0.0f) : mount->velocity;
            in.speed_run = mount->stalled ? 0.0f : mount->speed_run;
        }
        in.feet_wet = is_player && player_motion_.valid ? player_motion_.feet_wet : s.feet_wet;
        in.body_wet = is_player && player_motion_.valid ? player_motion_.body_wet : s.body_wet;
        in.walk_speed = s.walk_speed;
        in.run_speed = s.run_speed;
        in.stand_state = s.stand_state;
        in.npc = s.is_npc;
        in.race = s.race;
        in.gender = s.gender;
        in.new_style = new_style;
        st.new_style = new_style;
        in.new_style_race = rm && (rm->flags & game::kNewStyleModel);
        in.model_scale = scale;
        in.local_player = is_player;
        in.now_ms = now_ms_;
        in.player_state = s.player_state;
        in.speed_heading = is_player && player_motion_.valid ? player_motion_.speed_heading : s.speed_heading;
        in.turning = in.speed_heading != 0.0f;
        // 0x4b01dd reads the global auto-attack switch (0xe635aa) without a local-player check, and 0x509340
        // updates every spawn: the fidget is suppressed for all actors while the player's auto attack is on.
        in.attacking = player_motion_.attacking;
        in.owner_id = s.pet_owner_id;
        in.first_person = is_player && player_motion_.first_person;
        in.suppress_fidgets = s.suppress_fidgets;
        in.weapon_animation_column = s.weapon_animation_columns[0];
        if (!new_style) in.follow_up = layers.follow_up;
        in.colliding_type = is_player && player_motion_.valid ? player_motion_.colliding_type : s.colliding_type;
        // 0x4afc90's flags: +0x129 (UseLuclinElementals) and the animation set's +0x34, which
        // InitAnimationTracks @0x407800 sets for a model with a TUNIC_POINT dag.
        in.luclin_elementals = world.luclin_elementals;
        in.tunic_point = model->tunic_point;
        const bool done = st.motion_clip && lower.clip == st.motion_clip && !lower.loop &&
                          lower.time >= st.motion_clip->duration_seconds();
        // The animation playing (+0x10c0) before the movement choice: 0x4b15b0's stand path reads it, not what
        // the movement choice starts this frame.
        const std::uint8_t playing_before = st.anim.anim;
        game::SpawnAnimChoice choice = game::choose_spawn_animation(
            st.anim, in, find_clip, done, [this] { return 1 + static_cast<int>(rng_() % 100); }, rand_int);
        if (choice.restart && !s.is_npc) // players only: NPCs would flood the log
            log::debug("animation: {} ({}) plays {} (rate {:.3f}{}{})", s.name, id, choice.clip, choice.rate,
                       choice.reverse ? ", reversed" : "", choice.loop ? "" : ", once");
        const assets::AnimationClip* motion = choice.clip.empty() ? nullptr : find_clip(choice.clip);
        if (!motion) motion = &model->first_clip({"P01", "O01", "L01"}, holding);
        st.motion_clip = motion;
        // A stand request that played P08 from +0x10c4 leaves 0x20 or 0x47 there (0x4b15b0's idle path).
        if (!new_style && layers.follow_up == static_cast<std::uint8_t>(AnimationType::StandAfter))
            layers.follow_up = choice.follow_up;

        // What both bone groups play without an action.
        LayerRequest req;
        req.new_style = new_style;
        req.mounted = mount != nullptr;
        req.humanoid = humanoid;
        req.speed_run = motion_input.speed_run;
        req.follow_up_after = choice.follow_up;
        req.base_column = choice.column;
        if (dead) {
            corpse_request(req, model->first_clip({"D05", "D04", "P01"}, holding),
                           corpse_starts_at_end(fresh, was_alive, dead));
        } else if (mount && !new_style) {
            // 0x4b15b0 on a rider: its movement and idle animations become the mount race's rider animation
            // (racedata.txt's last field, empty in the shipped file: 0x4a, P09), or 0x4e (L10) while the mount runs
            // at its run speed or faster. Hailstone provides a seated fallback for classic player models without
            // a mounted animation. The rider animation is queued on the legs: an action plays on the upper body.
            const bool full_run = !mount->stalled && mount->run_speed <= mount->speed_run;
            req.base = &model->riding_clip(full_run, holding);
            req.base_anim = full_run ? 0x4e : 0x4a;
        } else {
            req.base = motion;
            req.base_anim = choice.anim;
            req.rate = choice.rate;
            // An M2 creature's walk or run keeps to the ground at the spawn's speed (game::own_stride_rate).
            if (choice.loop)
                if (const auto own = game::own_stride_rate(motion->move_speed, in.velocity, scale)) req.rate = *own;
            req.loop = choice.loop;
            req.reverse = choice.reverse;
            // 0x4b15b0's stand path plays the follow-up +0x10c4 when the movement choice asked for a stand.
            req.stand_request = choice.anim == static_cast<std::uint8_t>(AnimationType::Stand) ||
                                choice.anim == static_cast<std::uint8_t>(AnimationType::StandAfter);
            req.blend_ms = choice.blend_ms;
            req.restart = choice.restart && lower.clip == motion;
        }

        // /debug_anipack_play: the clip asked for on the whole body, looping, and no action over it.
        DebugClip* debug = nullptr;
        if (auto dc = debug_clips_.find(id); dc != debug_clips_.end() && dc->second.model == model.get() && !dead) {
            debug = &dc->second;
            req.base = debug->clip.get();
            req.rate = debug->clip->pack_speed;
            req.loop = true;
            req.reverse = false;
            req.stand_request = false;
            req.restart = debug->fresh && lower.clip == req.base;
            debug->fresh = false;
            layers.action = nullptr;
            layers.action_on_legs = false;
            layers.follow_clip = nullptr;
        }

        // A new OP_Animation action starts its one-shot clip (game/spawn_animation.h action_clip: a classic model's
        // replacement for a clip it lacks, a new-style model's sequence track), at the packet's speed / 10
        // (HandleWorldMessage's case 0x7177); it becomes the animation playing (+0x10c0), on the upper body alone
        // or on the whole body (render/actor_layers.h).
        if (!st.action_seq_known) {
            st.action_seq = s.action_seq; // an action from before we drew it is not replayed
            st.action_seq_known = true;
        } else if (debug) {
            st.action_seq = s.action_seq; // not played over the debug clip, nor afterwards
        } else if (s.action_seq != st.action_seq) {
            st.action_seq = s.action_seq;
            game::ActionGate gate{static_cast<std::uint8_t>(game::rules_class(s.class_id)), in.stand_state, game::holds_instrument(s)};
            game::NewStyleTrackInput track_in{s.player_state, st.anim.anim, in.weapon_animation_column, mount != nullptr};
            std::uint8_t playing = s.action;
            std::uint8_t normalized = s.action;
            bool stand_request = false;
            std::string code = game::action_clip(s.action, has_clip, new_style, track_in, rand_int, &playing,
                                                 &stand_request, &normalized, &gate);
            req.action_column = game::new_style_clip_column(code);
            // A pack's slot asked again while its clip plays and the game would let it go on: the same clip, with
            // no draw from the slot's set (ActorLayers::keeps_action; a Hailstone extension, look-only).
            const bool kept = !code.empty() && model->pack_rules.contains(code) &&
                              layers.keeps_action(s.action, playing, req.action_column, new_style);
            const assets::AnimationClip* c =
                kept ? layers.action : code.empty() ? nullptr : model->clip(code, holding, pack);
            // 0x4b15b0 runs the action's rate through 0x4afc90 too (the packet's speed / 10 is its input), so a
            // Luclin elemental's action and a styled model's D05 play at twice the rate. New-style models do not
            // (0x58afa0 has no such call).
            // An animation pack's clip setting (AnimationClip::pack_speed) scales the action's rate too, as it does
            // a movement's (game::choose_spawn_animation), and a pack's clip skips the styled female's doubled
            // attacks (game::pack_action_rate) unless it is the game's own at a pack's settings (pack_game); a
            // Hailstone extension, look-only.
            const auto classic_rate =
                (c && c->from_pack && !c->pack_game) ? game::pack_action_rate : game::classic_action_rate;
            const float rate =
                (new_style ? s.action_speed / kActionSpeedTenths
                           : classic_rate(playing, s.action_speed / kActionSpeedTenths, s.race, s.gender,
                                          in.tunic_point, in.luclin_elementals)) *
                (c ? c->pack_speed : 1.0f);
            const bool started = c && layers.start_action(c, s.action, playing, rate, req, kept);
            log::debug("animation: {} ({}) action {} speed {} -> {}{}", s.name, id, s.action, s.action_speed,
                       code.empty() ? "nothing" : code,
                       started ? (layers.action_on_legs ? "" : " (upper body)") : (c ? " (not played)" : ""));
            if (started) st.anim.anim = playing;
            // 0x4b15b0's stand path (a P01 request, or a clip and 0x4b1210 replacement both missing): P01 / P08
            // on the base, looping and forward, or the follow-up +0x10c4 as an action. A corpse, a posture change
            // and an unfinished action the stand may not interrupt keep what plays; the same clip keeps its phase.
            else if (stand_request && !st.anim.posture) {
                const game::ClassicStand stand =
                    game::classic_stand_request(normalized, playing_before, in.stand_state, has_clip,
                                                {s.action, s.race, in.local_player && in.first_person});
                if (!stand.clip.empty()) {
                    const assets::AnimationClip* stand_clip = model->clip(stand.clip, holding, pack);
                    // The sit clip keeps the packet's speed; the stand fallback is 1.0 (0x4b1a70).
                    const float speed = stand.sit ? s.action_speed / kActionSpeedTenths : 1.0f;
                    const float stand_rate = game::classic_action_rate(stand.anim, speed, s.race, s.gender,
                                                                      in.tunic_point, in.luclin_elementals) *
                                             (stand_clip ? stand_clip->pack_speed : 1.0f);
                    // 0x4b1a6a: the chosen P07 goes past the stand fallback as the packet's action (one-shot,
                    // packet speed), without consuming the stand queue.
                    const bool played = stand.sit
                                            ? layers.start_action(stand_clip, s.action, stand.anim, stand_rate, req)
                                            : layers.start_stand(stand_clip, s.action, stand.anim, stand_rate, req);
                    if (played) {
                        st.anim.anim = stand.anim;
                        // 0x4b1a7e: after the follow-up plays, +0x10c4 becomes P01 or P08 from the animation
                        // playing before the movement choice, never the action just played.
                        if (!stand.sit) req.follow_up_after = game::classic_follow_up_after(playing_before);
                    }
                }
            }
        }
        layers.step(req, dt);
        // Classic models: 0x4b15b0 sets +0x10c0 only for a request it starts, so while the layers keep an
        // action the action is the animation playing that the next stand and idle requests look at
        // (game::classic_plain_stand_after); a walk or run the legs took under it is.
        if (!new_style && layers.action && !layers.legs_took_motion) st.anim.anim = layers.action_anim;

        ActorDraw a;
        a.model = model.get();
        a.mesh = st.mesh.get();
        a.position = pos + glm::vec3(0.0f, 0.0f, model_z_offset(*model, scale, world.height_tables.get()));
        a.yaw = game::heading_to_yaw(heading);
        a.scale = scale;
        a.clip = lower.clip;
        a.holding = holding;
        a.pack = pack;
        a.pack_plays = st.pack_plays;
        a.time = lower.shown_time();
        a.loop = lower.loop;
        a.previous_clip = lower.blend < 1.0f ? lower.previous : nullptr;
        a.previous_time = lower.shown_previous_time();
        a.previous_loop = lower.previous_loop;
        a.blend = lower.weight();
        if (layers.split()) {
            const GroupTrack& upper = layers.group[game::kUpperBones];
            a.upper_clip = upper.clip;
            a.upper_time = upper.shown_time();
            a.upper_loop = upper.loop;
            a.upper_previous_clip = upper.blend < 1.0f ? upper.previous : nullptr;
            a.upper_previous_time = upper.shown_previous_time();
            a.upper_previous_loop = upper.previous_loop;
            a.upper_blend = upper.weight();
            a.bone_groups = &bone_groups(*model);
        }
        if (mount) {
            // Seated on the mount's dag 0xe as it is drawn this frame (a mount without the dag, or not drawn,
            // leaves the rider where its spawn is).
            auto md = last_draws_.find(s.mount_id);
            if (md != last_draws_.end()) seat_rider(md->second, a, world.height_tables.get());
        }
        a.global_ms = static_cast<std::uint32_t>(texture_time_ms_);
        a.camera_view = camera_view_;
        a.motion_key = std::uint64_t{id} + 1;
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

float ActorRenderer::model_z_offset(const assets::CharacterModel& model, float scale, const game::HeightTables* tables) {
    // The actor's origin is the spawn's z. WLD models are authored with their origin there (ROffset x scale above
    // the feet). EQG models have it at the feet, and the animation loader lowers their ROOT_BONE by moddat.ini's
    // ROffset of the model code (model units): ROffset x scale in the world (game/spawn_heights.h eqg_root_drop).
    if (!model.eqg) return 0.0f;
    return -game::eqg_root_drop(tables, model.root_offset_code.empty() ? model.code : model.root_offset_code, scale);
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
    VkVertexInputBindingDescription vb{0, sizeof(GpuVertex), VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attrs[] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(GpuVertex, position)},
        {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(GpuVertex, normal)},
        {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(GpuVertex, uv)},
        {3, 0, VK_FORMAT_R16G16B16A16_UINT, offsetof(GpuVertex, bones)},
        {4, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuVertex, weights)},
        {5, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(GpuVertex, uv2)},
        {6, 0, VK_FORMAT_R8G8B8A8_SNORM, offsetof(GpuVertex, tangent)},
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

const std::string* ActorRenderer::SpawnPackPlays::choose(std::string_view slot, const assets::PackSet& set) const {
    if (set.single.empty()) return nullptr;
    auto it = slots_.find(slot);
    if (it == slots_.end()) it = slots_.emplace(std::string(slot), Slot{}).first;
    Slot& p = it->second;
    if (p.started && p.seq == seq_) return &p.chosen;
    p.started = true;
    p.seq = seq_;
    auto draw = [this](std::size_t n) { return n ? static_cast<std::size_t>((*rng_)() % n) : 0; };
    const bool combos = !set.combo.empty() && set.combo_every_min > 0;
    if (combos && p.next_combo == 0)
        p.next_combo = set.combo_every_min +
                       static_cast<std::uint32_t>(draw(set.combo_every_max - set.combo_every_min + 1));
    if (combos && p.singles >= p.next_combo) {
        // The combo plays whole on this play (combo_play = run).
        p.chosen = set.combo[set.combo_pick ? draw(set.combo.size()) : 0];
        p.singles = 0;
        p.next_combo = 0;
        return &p.chosen;
    }
    ++p.singles;
    switch (set.single_mode) {
    case assets::PackSet::Mode::Pick: p.chosen = set.single[draw(set.single.size())]; break;
    case assets::PackSet::Mode::Sequence: p.chosen = set.single[p.sequence++ % set.single.size()]; break;
    default: p.chosen = set.single.front(); break;
    }
    return &p.chosen;
}

} // namespace hailstone::render
