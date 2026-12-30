#include "render/portable_actors.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <numeric>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <glm/gtc/type_ptr.hpp>

#include "assets/character.h"
#include "assets/m2/m2.h"
#include "assets/texture.h"
#include "core/frame_sections.h"
#include "core/latest_jobs.h"
#include "core/log.h"
#include "core/worker_pool.h"
#include "game/anim_layers.h"
#include "game/appearance.h"
#include "game/appearance_data.h"
#include "game/eq_names.h"
#include "game/mechanics/anim_select.h"
#include "game/race_models.h"
#include "game/sine_table.h"
#include "game/spawn_heights.h"
#include "render/actor_animate.h"
#include "render/actor_constants.h"
#include "render/actor_draw.h"
#include "render/actor_lamps.h"
#include "render/actor_looks.h"
#include "render/actor_palette.h"
#include "render/actor_parts.h"
#include "render/actor_layers.h"
#include "render/actor_packs.h"
#include "render/actor_surface.h"
#include "render/actor_surface_table.h"
#include "render/corpse_pose.h"
#include "render/culling.h"
#include "render/light_grid.h"
#include "render/material_state.h"
#include "render/point_shadows.h"
#include "render/renderer.h"
#include "render/scene_lighting.h"
#include "render/texture_prepare.h"

namespace hailstone::render {
namespace {

using Model = assets::CharacterModel;
using Library = assets::CharacterLibrary;

static_assert(sizeof(ActorVertex) == rhi::Actors::kVertexBytes && sizeof(ActorView) == rhi::Actors::kViewBytes &&
              sizeof(glm::mat4) == rhi::Actors::kBoneBytes && sizeof(ActorPush) == sizeof(rhi::ActorPart::push) &&
              ActorPalette::kMaxBones == rhi::Actors::kMaxBones && kActorLampSlots == rhi::Actors::kMaxBones);

struct Look {
    std::uint16_t race;
    std::uint8_t gender, texture;
    game::Appearance appearance;

    bool operator==(const Look&) const = default;
};

// One image a part reads (render::ActorTextureRef), shared by every mesh naming it: RGBA8, its first level, until it
// goes up; then its handle and its slot in the frame's texture table (rhi::Actors::textures).
struct Texture {
    assets::Image pixels; // prepared (render/texture_prepare.h): drawn as they are, RGBA8 or BC
    rhi::Texture handle;
    std::uint32_t slot = 0;
};

// The CPU path, for a module that does not draw rhi::Actors (rhi::kDrawsActors; Metal's): the characters as
// draws, as this client drew them before the GPU path. Each part samples one texture (a Luclin dye layer composited in
// before upload); the module carries tint, lighting and opacity in the vertex, and the vertices are skinned here each
// frame with the same palette (render/actor_palette.h).
namespace cpu {

struct Texture {
    assets::Image pixels;
    rhi::Texture handle;
};

struct Part {
    std::uint32_t first, count, delay_ms;
    rhi::Blend blend;
    std::vector<std::shared_ptr<Texture>> frames;
    // An M2 batch's colour, transparency and texture motion (assets::Material::animation), applied to its vertices,
    // which are its own: [vertex_first, vertex_first + vertex_count).
    std::shared_ptr<const assets::MaterialAnimation> animation{};
    std::uint32_t vertex_first = 0, vertex_count = 0;
    assets::AttachmentSlot slot = assets::AttachmentSlot::Body;
};

struct VertexSource {
    std::uint32_t index;
    glm::vec3 tint;
    std::uint8_t alpha;
    bool lit;
};

struct Mesh {
    std::vector<VertexSource> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<Part> parts;
    bool animated = false; // a part has an animation
    rhi::Buffer handle;
};

glm::vec3 tint_rgb(std::uint32_t argb) {
    if (!(argb >> 24)) return glm::vec3(255.0f);
    return glm::vec3((argb >> 16) & 255u, (argb >> 8) & 255u, argb & 255u);
}

assets::Image rgba(const Library& library, std::string_view name, std::string_view archive, bool masked) {
    auto image = library.texture(name, masked, nullptr, archive);
    if (!image) return {};
    if (image->format != assets::PixelFormat::RGBA8) *image = assets::to_rgba8(*image);
    if (image->mips.empty() || !image->width || !image->height ||
        image->mips.front().size() != std::size_t{image->width} * image->height * 4) return {};
    image->mips.resize(1);
    return std::move(*image);
}

// Composite the Luclin dye layer before upload so only the authored mask receives the dye. Base alpha still controls
// the silhouette.
void dye(assets::Image& base, const assets::Image& layer, std::uint32_t tint) {
    if (layer.mips.empty()) return;
    const auto rgb = tint_rgb(tint) / 255.0f;
    auto& dst = base.mips[0];
    const auto& src = layer.mips[0];
    for (std::size_t y = 0; y < base.height; ++y) {
        const auto row = (y * layer.height / base.height) * layer.width;
        for (std::size_t x = 0; x < base.width; ++x) {
            const auto d = (y * base.width + x) * 4;
            const auto s = (row + x * layer.width / base.width) * 4;
            const float a = static_cast<float>(std::to_integer<int>(src[s + 3])) / 255.0f;
            for (int c = 0; c < 3; ++c) {
                const float value = static_cast<float>(std::to_integer<int>(dst[d + c])) * (1.0f - a) +
                                    static_cast<float>(std::to_integer<int>(src[s + c])) * rgb[c] * a;
                dst[d + c] = static_cast<std::byte>(std::lround(value));
            }
        }
    }
}

// The loader thread's texture cache (weak: it never pins an outfit's pixels or handles).
struct Cache {
    std::unordered_map<std::string, std::weak_ptr<Texture>> textures;

    std::shared_ptr<Texture> read(const Library& library, const assets::Material& material, const MaterialState& state,
                                  const std::string& name, std::uint32_t tint) {
        const std::string_view archive = material.item_archive ? *material.item_archive : std::string_view{};
        std::string key(archive);
        key += '\0';
        key += name;
        key += '\0';
        key += static_cast<char>(material.eqg_shader);
        key += static_cast<char>(material.blend);
        if (!material.tint_layer.empty()) {
            key += material.tint_layer;
            key += '\0';
            key += std::to_string(tint);
        }
        auto& entry = textures[key];
        if (auto cached = entry.lock()) return cached;
        auto texture = std::make_shared<Texture>();
        auto& image = texture->pixels;
        image = rgba(library, name, archive, state.masked_texture);
        if (image.mips.empty()) {
            image.width = image.height = 1;
            image.mips.emplace_back(4, std::byte{255});
        } else {
            if (state.alpha_unused()) assets::make_opaque(image);
            else assets::remove_color_key(image);
            if (!material.tint_layer.empty()) dye(image, rgba(library, material.tint_layer, archive, false), tint);
            // Chroma and Alpha author different cutoffs. Preserve those texels before the module's fixed cutout test
            // or straight-alpha blend.
            if (state.alpha_ref > 0.0f && state.alpha_ref != 0.5f) {
                auto& bytes = image.mips.front();
                for (std::size_t i = 3; i < bytes.size(); i += 4)
                    if (static_cast<float>(std::to_integer<int>(bytes[i])) < state.alpha_ref * 255.0f)
                        bytes[i] = std::byte{};
            }
        }
        entry = texture;
        return texture;
    }

    std::shared_ptr<Mesh> build(const Library& library, const assets::CharacterMesh& mesh) {
        auto result = std::make_shared<Mesh>();
        // Split vertices shared by parts. The module carries tint, lighting and opacity in the vertex.
        result->vertices.reserve(mesh.vertices.size());
        result->indices.reserve(mesh.indices.size());
        std::vector<std::size_t> remap(mesh.vertices.size(), SIZE_MAX);
        for (const auto& part : mesh.parts) {
            if (part.material >= mesh.materials.size() || !part.index_count ||
                std::size_t{part.first_index} + part.index_count > mesh.indices.size()) continue;
            const auto& material = mesh.materials[part.material];
            const auto state = material_state(material);
            if (!state.draw || material.blend == assets::BlendMode::Invisible || material.frames.empty()) continue;
            const auto blend = state.pass == 2 ? rhi::Blend::Additive : state.pass == 1 ? rhi::Blend::Alpha :
                               state.alpha_ref > 0 ? rhi::Blend::Cutout : rhi::Blend::Opaque;
            const auto tint = part.material < mesh.tints.size() ? mesh.tints[part.material] : 0u;
            const auto rgb = tint_rgb(material.tint_layer.empty() ? tint : 0u);
            const auto alpha = static_cast<std::uint8_t>(std::lround(255.f * state.opacity));
            Part p{static_cast<std::uint32_t>(result->indices.size()), part.index_count,
                   material.frame_delay_ms, blend, {}, material.animation};
            p.slot = mesh.attachment_slot(part.first_index);
            for (const auto& frame : material.frames) p.frames.push_back(read(library, material, state, frame, tint));
            const auto base = result->vertices.size();
            for (std::size_t i = 0; i < part.index_count; ++i) {
                const auto index = mesh.indices[part.first_index + i];
                if (index >= remap.size()) return {};
                if (remap[index] == SIZE_MAX || remap[index] < base) {
                    remap[index] = result->vertices.size();
                    result->vertices.push_back({index, rgb, alpha, state.lit});
                }
                result->indices.push_back(static_cast<std::uint32_t>(remap[index]));
            }
            p.vertex_first = static_cast<std::uint32_t>(base);
            p.vertex_count = static_cast<std::uint32_t>(result->vertices.size() - base);
            result->animated = result->animated || p.animation;
            result->parts.push_back(std::move(p));
        }
        if (result->parts.empty()) return {};
        return result;
    }
};

// An animated part's look this frame: its texels' colour and alpha, and its texture coordinates' transform.
struct PartLook {
    glm::vec4 color{1.0f};
    glm::mat3 uv{1.0f};
};

// Each animated part's look at the draw's time, as ActorRenderer samples its surface records (actor_part_look).
void sample_looks(const Mesh& mesh, const ActorDraw& draw, PartLook* looks) {
    for (std::size_t k = 0; k < mesh.parts.size(); ++k) {
        const auto& part = mesh.parts[k];
        auto& look = looks[k];
        look = {};
        if (part.animation) actor_part_look(*part.animation, draw.global_ms, &draw, look.color, look.uv);
    }
}

// The looks on the part's skinned vertices: the colour and alpha multiply the vertex's, the transform moves its
// texture coordinates (glm::vec2(uv * glm::vec3(u, v, 1)), as actor.frag reads ActorSurface::uv_u / uv_v).
void apply_looks(const Mesh& mesh, const PartLook* looks, rhi::Vertex* out) {
    auto scale = [](std::uint8_t value, float by) {
        return static_cast<std::uint8_t>(std::lround(std::clamp(static_cast<float>(value) * by, 0.0f, 255.0f)));
    };
    for (std::size_t k = 0; k < mesh.parts.size(); ++k) {
        const auto& part = mesh.parts[k];
        if (!part.animation) continue;
        const auto& look = looks[k];
        for (auto* v = out + part.vertex_first, *end = v + part.vertex_count; v != end; ++v) {
            const auto uv = look.uv * glm::vec3(v->u, v->v, 1.0f);
            v->u = uv.x;
            v->v = uv.y;
            v->r = scale(v->r, look.color.r);
            v->g = scale(v->g, look.color.g);
            v->b = scale(v->b, look.color.b);
            v->a = scale(v->a, look.color.a);
        }
    }
}

// A part owns its vertices. In the CPU path even additive blending takes the vertex alpha (rhi::Blend).
void apply_fade(const Mesh& mesh, const CameraFade& fade, rhi::Vertex* out) {
    for (const auto& part : mesh.parts) {
        const float opacity = fade.opacity(part.slot);
        if (opacity >= 1.0f) continue;
        for (auto* v = out + part.vertex_first, *end = v + part.vertex_count; v != end; ++v)
            v->a = static_cast<std::uint8_t>(std::lround(v->a * opacity));
    }
}

// actor.vert's weights with the instance's slice of the frame's bones (placed in the world, as actor.vert reads
// them), into `out` (the mesh's vertices). False when a vertex names a bone past the slice: nothing to draw.
bool skin(const Mesh& mesh, const assets::CharacterMesh& source, std::span<const glm::mat4> bones, float opacity,
          bool modern, rhi::Vertex* out) {
    const auto key = glm::normalize(glm::vec3(0.4f, 0.3f, 0.85f));
    for (const auto& src : mesh.vertices) {
        const auto& v = source.vertices[src.index];
        if (v.bones[0] >= bones.size()) return false;
        // Most vertices follow one bone (every WLD model's do): its matrix as it is, with nothing to blend.
        const glm::mat4* matrix = &bones[v.bones[0]];
        glm::mat4 blended;
        if (v.weights[0] != 1.0f || v.weights[1] > 0 || v.weights[2] > 0 || v.weights[3] > 0) {
            float* const to = glm::value_ptr(blended);
            const float* from = glm::value_ptr(*matrix);
            for (int k = 0; k < 16; ++k) to[k] = from[k] * v.weights[0];
            for (int i = 1; i < 4; ++i) {
                const float weight = v.weights[i];
                if (weight <= 0) continue;
                if (v.bones[i] >= bones.size()) return false;
                from = glm::value_ptr(bones[v.bones[i]]);
                for (int k = 0; k < 16; ++k) to[k] += from[k] * weight;
            }
            matrix = &blended;
        }
        const auto& m = *matrix;
        const auto p = glm::vec3(m[0]) * v.position.x + glm::vec3(m[1]) * v.position.y +
                       glm::vec3(m[2]) * v.position.z + glm::vec3(m[3]);
        auto color = src.tint;
        glm::vec3 normal(0.0f);
        if (src.lit) {
            normal = glm::mat3(m) * v.normal;
            const float len = glm::length(normal);
            normal = len > 1e-6f ? normal / len : glm::vec3(0, 0, 1);
            if (!modern) color *= 0.85f + 0.15f * glm::dot(normal, key);
        }
        const auto rgb = glm::u8vec3(glm::clamp(color + 0.5f, 0.0f, 255.0f));
        const auto alpha = opacity >= 1.0f ? src.alpha : static_cast<std::uint8_t>(std::lround(src.alpha * opacity));
        *out++ = {p.x, p.y, p.z, v.uv.x, v.uv.y, rgb.r, rgb.g, rgb.b, alpha,
                  normal.x, normal.y, normal.z, src.lit ? 1.0f : 0.0f};
    }
    return true;
}

} // namespace cpu

// A dressed mesh as the module draws it: its vertices (render::ActorVertex) and indices until they go up, its parts as
// both renderers plan them (render/actor_parts.h) with the textures they name; once installed, the parts with their
// textures' slots, sorted by pass, and the buffers.
struct Geometry {
    std::shared_ptr<const Model> model;
    std::shared_ptr<const assets::CharacterMesh> mesh;
    std::vector<std::uint8_t> groups;
    float radius = 0;
    bool eqg = false;
    std::vector<std::byte> vertex_bytes;
    std::vector<std::uint32_t> indices;
    std::vector<ActorPartPlan> plans;
    std::unordered_map<std::string, std::shared_ptr<Texture>> textures; // by ActorTextureRef::key; absent or null: none
    // Installed (State::install), on the frame's thread.
    bool installed = false;
    std::vector<ActorPart> parts;
    std::array<std::size_t, 4> offsets{};
    std::vector<ActorShadowDraw> shadow_draws;
    bool hides_parts = false; // a part's animated alpha can hide it this frame: the shadows go part by part
    rhi::Buffer vertices, index_buffer;
    // The CPU path's mesh instead of all the above but the model, mesh, groups, radius and `installed`.
    std::shared_ptr<cpu::Mesh> cpu;
};

// What a texture reference reads, as ActorRenderer::read_texture reads and prepares it (render/texture_prepare.h, the
// chain built on the CPU): its stored levels where they are drawn as they are (a pack's BC), else RGBA8 with its colour
// key taken out (or made opaque) and its chain built; nullopt when it is not there.
std::optional<assets::Image> read_image(const Library& library, const ActorTextureRef& ref) {
    const std::string_view archive = ref.item_archive ? *ref.item_archive : std::string_view{};
    std::optional<assets::Image> image;
    if (ref.environment) {
        if (auto data = library.read_file(ref.name, archive)) image = assets::decode_environment_as_octahedral(*data);
    } else if (ref.map) {
        image = library.texture_map(ref.name, *ref.map, archive);
    } else {
        image = library.texture(ref.name, ref.masked, nullptr, archive);
    }
    if (!image || !texture_image_complete(*image)) return std::nullopt;
    if (auto prepared = prepare_texture_image(*image, ref.map ? TextureUse::Data : ref.use, false))
        image = std::move(prepared);
    return image;
}

// Each loader has a single thread. Once published, it passes on shared pointers without reading their contents. The
// render thread can then free uploaded pixel and index data. A weak entry never pins a previous outfit in GPU memory.
struct Loader {
    bool gpu = true; // the module draws rhi::Actors; else the CPU path's meshes (cpu::Mesh)
    cpu::Cache cpu_cache;
    std::unordered_map<std::string, std::weak_ptr<Texture>> textures;
    std::unordered_set<std::string> missing; // keys read and not found (most parts name pack maps they have none of)
    std::unordered_map<std::uint64_t, std::weak_ptr<Geometry>> meshes;

    std::shared_ptr<Texture> read(const Library& library, const ActorTextureRef& ref, const std::string& key) {
        if (missing.contains(key)) return {};
        auto& entry = textures[key];
        if (auto cached = entry.lock()) return cached;
        auto image = read_image(library, ref);
        if (!image) {
            missing.insert(key);
            if (!ref.map) log::warn("character texture {}: missing or unreadable", key);
            return {};
        }
        auto texture = std::make_shared<Texture>();
        texture->pixels = std::move(*image);
        entry = texture;
        return texture;
    }

    std::shared_ptr<Geometry> prepare(const Library& library, const std::shared_ptr<const Model>& model,
                                      const Look& look) {
        auto mesh = library.dress(*model, look.appearance);
        if (!mesh || mesh->indices.empty()) return {};
        if (auto cached = meshes[mesh->serial.value()].lock()) return cached;
        auto result = build(library, model.get(), mesh.get());
        if (!result) return {};
        result->model = model;
        result->mesh = mesh;
        meshes[mesh->serial.value()] = result;
        std::erase_if(meshes, [](const auto& e) { return e.second.expired(); });
        std::erase_if(textures, [](const auto& e) { return e.second.expired(); });
        std::erase_if(cpu_cache.textures, [](const auto& e) { return e.second.expired(); });
        return result;
    }

    std::shared_ptr<Geometry> build(const Library& library, const Model* model, const assets::CharacterMesh* mesh) {
        auto result = std::make_shared<Geometry>();
        result->radius = std::max({mesh->held_reach, model->bounding_radius,
                                   glm::length(glm::max(glm::abs(model->bounds_min), glm::abs(model->bounds_max)))});
        result->eqg = model->eqg;
        for (const auto& name : model->bone_names)
            result->groups.push_back(model->eqg ? game::new_style_bone_group(name) : game::classic_bone_group(name));
        // Every index within the vertices and every part within the indices: the host checks each part it is given
        // (Renderer::present), and a mesh that fails is not drawn at all.
        const auto vertex_count = mesh->vertices.size();
        const auto past = [&](std::uint32_t i) { return i >= vertex_count; };
        if (std::any_of(mesh->indices.begin(), mesh->indices.end(), past)) {
            log::warn("character mesh: an index past its {} vertices", vertex_count);
            return {};
        }
        if (!gpu) {
            result->cpu = cpu_cache.build(library, *mesh);
            return result->cpu ? result : nullptr;
        }
        result->plans = plan_actor_parts(*mesh);
        std::erase_if(result->plans, [&](const ActorPartPlan& plan) {
            return !plan.part.index_count ||
                   std::size_t{plan.part.first_index} + plan.part.index_count > mesh->indices.size();
        });
        if (result->plans.empty()) return {};
        result->vertex_bytes = actor_vertex_bytes(*mesh);
        result->indices = mesh->indices;
        const auto add = [&](const ActorTextureRef& ref) {
            auto key = ref.key();
            if (result->textures.contains(key)) return;
            auto texture = read(library, ref, key);
            result->textures.emplace(std::move(key), std::move(texture));
        };
        for (const auto& plan : result->plans) {
            for (const auto& frame : plan.frames) add(frame);
            add(plan.normal);
            add(plan.rough);
            for (const auto* ref : {&plan.texture2, &plan.native_normal, &plan.auxiliary_surface, &plan.coverage,
                                    &plan.secondary})
                if (*ref) add(**ref);
        }
        return result;
    }
};

struct Actor {
    std::uint64_t incarnation = 0;
    const assets::CharacterModel* chosen = nullptr; // the model its look was asked for (lookup's)
    Look look{};
    std::shared_ptr<Geometry> geometry, pending;
    // The animation as Vulkan's ActorRenderer plays it (render/actor_animate.h), and this frame's pose from it.
    SpawnAnimation animation;
    ActorDraw draw;
    bool animated = false;    // draw is this frame's
    bool fresh = true;        // the animation starts again (a new spawn or model)
    bool drawn_alive = false; // drawn alive the last frame: a death then plays the fall
    // Its look asked for and not yet taken (the GPU path: from request until take_look puts it up); look_failed: a
    // job for this look has thrown, logged once.
    bool loading = false, look_failed = false;
    double last_time = 0;
    PoseInput pose; // actor_pose_input(draw)
    std::vector<glm::mat4> attachment_bones;
    glm::mat4 matrix{1};
    glm::vec3 position{};
    float heading = 0;
    float radius = 0;
    float scale = 1; // the spawn's model scale
    bool seated = false; // on its mount's seat this frame (seat)
};

glm::vec3 origin(const game::Spawn& spawn) {
    return spawn.display_valid ? spawn.display_position : spawn.position;
}

// An instance this frame: posed (in the view, or within the shadows' reach), with its slice of the frame's bones and
// its record in the frame's surface table, as ActorRenderer's Prepared.
struct Instance {
    const Geometry* geometry;
    const assets::CharacterMesh* mesh;
    std::uint32_t id;  // the spawn's (0 for a model tool's instance)
    glm::vec3 center;
    float radius;
    float inside = 0.0f; // what of a light round it lies within its body (ActorRenderer::inside_radius)
    float alpha = 1.0f;
    bool visible = false;
    bool posed = false;
    std::uint32_t bone_offset = 0;
    std::uint32_t surface_offset = 0; // 0: the plain material
    std::uint32_t bone_count = 0;     // its slice's
    std::size_t vertex_offset = 0;    // the CPU path's: its first vertex in the frame's skinned vertices
    CameraFade fade{};
    std::size_t caster_offset = 0;    // CPU path only: the unfaded vertices for shadows and reflections
};

} // namespace

struct PortableActors::State {
    Renderer& renderer;
    core::frame_sections::Lap* lap = nullptr; // during append only
    std::shared_ptr<const Library> library;
    std::shared_ptr<const game::HeightTables> tables;
    ActorModelQueue models;
    PlayerMotion player;
    HeadLookTargets head_look; // set_head_look
    CameraFadeView camera_fade{};
    // The camera's view (set_camera_view): M2 billboards turn to it, an item's own bones and a creature's live ones.
    std::optional<glm::mat4> camera_view;
    float clip = 0;
    const std::unordered_set<std::uint32_t>* hidden_ids = nullptr;
    // set_shadow_reach: who is posed for the sun's shadows though out of view (actor_needs_pose).
    bool sun = false;
    glm::vec3 shadow_from{0.0f};
    float shadow_reach = 0.0f;
    PointShadowReach lamp_reach; // set_lamp_reach: the drawn lamp caches' lights, who out of view is posed for them
    PointCasterLists lamp_casters; // finish's: a live cube's characters by face, kept from frame to frame
    std::unordered_map<std::uint32_t, Actor> actors;
    // set_spawn_model's models by spawn id, and set_item_swap's IT<from> -> IT<to> (the M2 debug commands), as
    // ActorRenderer's; this zone's alone, as the actors are.
    std::unordered_map<std::uint32_t, ActorModelQueue::Choice> by_spawn;
    std::unordered_map<std::uint32_t, std::uint32_t> item_swaps;
    std::optional<ActorModelQueue::Choice> lookup(const game::Spawn& s, bool defer,
                                                  core::JobPriority urgency = core::JobPriority::Normal) {
        if (!by_spawn.empty())
            if (const auto it = by_spawn.find(s.id); it != by_spawn.end()) return it->second;
        return models.lookup_spawn(library, tables, s, defer, urgency);
    }
    std::vector<Instance> instances;
    std::vector<ActorDraw> frame_draws; // instances' draws, by index, for the palette
    ActorPalette palette;
    std::uint32_t bone_count = 0;
    std::uint64_t frames = 0;
    std::uint64_t time_ms = 0; // the scene's clock, for the animated textures and materials
    glm::mat4 view_proj{1.0f};
    glm::vec3 eye{0.0f};
    std::minstd_rand rng{0x5eed}; // as ActorRenderer's: fidgets, pack plays and action variants
    std::vector<std::uint32_t> mounts_first, riders; // prepare's: who to animate, every mount before its rider
    std::size_t count = 0;
    bool ready = true;

    // The module draws rhi::Actors (rhi::kDrawsActors); else the CPU path (cpu::Mesh): this frame's skinned vertices.
    bool gpu = true;
    std::vector<rhi::Vertex> cpu_vertices;
    std::vector<rhi::Draw> faded_casters;
    std::vector<cpu::PartLook> cpu_looks;
    rhi::Buffer positions;
    // The solid parts of the whole crowd, gathered by picture and blend: one draw each, however many characters wear
    // it, in the scene and again in every shadow cascade and reflection.
    struct Batch {
        rhi::Blend blend;
        rhi::Texture texture;
        std::uint32_t first = 0, count = 0; // in `solid`
    };
    struct Piece { // one part of one character: its indices and where they go
        const std::uint32_t* from;
        std::uint32_t count, base, batch, to;
    };
    std::vector<Batch> batches;
    std::unordered_map<std::uint64_t, std::uint32_t> batch_of; // by picture and blend, in `batches`
    std::vector<Piece> pieces;
    std::vector<std::uint32_t> solid;
    rhi::Buffer solid_indices;
    // The texture table (rhi::Actors::textures): slot 0 white, a freed slot white until it is used again.
    rhi::Texture white;
    std::vector<rhi::Texture> slots;
    std::vector<std::uint32_t> free_slots;
    bool slots_full_reported = false;

    // The frame's characters for the module (finish), kept until the next append.
    ActorSurfaceTable surfaces;
    std::unordered_map<const Geometry*, std::uint32_t> surface_offsets;
    std::vector<std::byte> lighting_bytes, lamp_bytes;
    std::vector<ActorView> views;
    std::vector<rhi::ActorPart> parts;
    std::vector<glm::vec3> centers;
    std::vector<std::uint32_t> ids;
    std::vector<std::size_t> order;
    rhi::Actors frame{};

    // The zone's lights for the lamps (set_zone_lights): the grid, its buffers, each light's shadow entry (none here).
    std::vector<assets::PointLight> zone_lights;
    LightGrid grid;
    std::array<rhi::Buffer, 3> grid_buffers{};
    std::vector<std::int32_t> lamp_shadows;
    std::vector<glm::vec4> lamp_constants;
    ActorLampSum lamp_sum;
    ActorLampRecord lamp_record{};
    ActorLampCounts lamp_counts;

    // The final CPU reference can disappear on the loader thread. Retire the corresponding renderer handles (and the
    // texture's slot) here, on the frame thread, after the previous frame was submitted.
    struct Upload {
        std::weak_ptr<void> owner;
        rhi::Buffer vertices, indices;
        rhi::Texture texture;
        std::uint32_t slot = 0;
        std::string key; // a look's texture's (ActorTextureRef::key): given back to the claims when it goes
    };
    std::vector<Upload> uploads;
    // Model viewers supply the poses themselves. Keep their texture cache separate from the
    // live world's worker and own only default meshes generated for draws without a mesh.
    struct Viewer {
        Loader loader;
        std::unordered_map<std::uint64_t, std::shared_ptr<Geometry>> shapes;
    };
    std::unique_ptr<Viewer> viewer;
    // The CPU path's own loader and jobs (the OpenGL module).
    Loader loader;
    core::LatestJobs<std::uint32_t, std::shared_ptr<Geometry>> jobs{"actor models"};
    // The GPU path's looks (render/actor_looks.h, the Vulkan renderer's own jobs, queue and texture claims): each
    // dressed, planned and its textures read and prepared on a worker, put up here within the frame's budget. The
    // textures up by key and the geometry by mesh, weak: one goes when the last geometry naming it does.
    ActorLooks look_jobs;
    std::unordered_map<std::string, std::weak_ptr<Texture>> resident;
    std::unordered_map<const assets::CharacterMesh*, std::weak_ptr<Geometry>> geometries;
    std::unordered_set<std::string> missing_reported; // textures said to be missing, once each
    double build_budget_ms = kLookBuildBudgetMs;
    std::uint64_t look_frame = 0; // prepare's count, for a look waiting for a texture (ActorDressing::deferred_frame)

    State(Renderer& r, std::shared_ptr<const Library> lib)
        : renderer(r), library(std::move(lib)), gpu(renderer.draws_actors()), look_jobs(library) {
        loader.gpu = gpu;
        // The module takes images as they are (rhi::Device::image): every level built on the worker.
        look_jobs.set_gpu_mips(false);
        if (!gpu) return;
        const std::array<std::byte, 4> pixel{std::byte{0xff}, std::byte{0xff}, std::byte{0xff}, std::byte{0xff}};
        white = renderer.texture(1, 1, pixel);
        slots.push_back(white);
    }

    ~State() {
        jobs.stop();
        look_jobs.stop();
        renderer.release(positions);
        renderer.release(solid_indices);
        for (const auto& upload : uploads) release(upload);
        for (const auto& buffer : grid_buffers) renderer.release(buffer);
        renderer.release(white);
    }

    void release(const Upload& upload) {
        renderer.release(upload.vertices);
        renderer.release(upload.indices);
        renderer.release(upload.texture);
        if (upload.slot) {
            slots[upload.slot] = white;
            free_slots.push_back(upload.slot);
        }
        if (!upload.key.empty()) {
            // Gone: a look that needs it again has a job read it (TextureClaims::evicted).
            if (auto* claims = look_jobs.claims()) claims->evicted(upload.key);
            if (auto it = resident.find(upload.key); it != resident.end() && it->second.expired()) resident.erase(it);
        }
    }

    std::uint32_t take_slot(rhi::Texture texture) {
        if (!free_slots.empty()) {
            const auto slot = free_slots.back();
            free_slots.pop_back();
            slots[slot] = texture;
            return slot;
        }
        if (slots.size() >= rhi::Actors::kMaxTextures) {
            if (!slots_full_reported)
                log::warn("character textures: the table's {} slots are full, further textures are drawn white",
                          rhi::Actors::kMaxTextures);
            slots_full_reported = true;
            return 0;
        }
        slots.push_back(texture);
        return static_cast<std::uint32_t>(slots.size() - 1);
    }

    // The geometry's textures and buffers up, and its parts with their slots (as ActorRenderer::install).
    // The CPU path's mesh: its textures and indices up (its vertices go up skinned, each frame).
    void install_cpu(Geometry& shape) {
        auto& mesh = *shape.cpu;
        for (const auto& part : mesh.parts) {
            for (const auto& t : part.frames) {
                if (t->handle.id) continue;
                const auto& pixels = t->pixels;
                t->handle = renderer.material_texture(pixels.width, pixels.height, pixels.mips.front());
                uploads.push_back({t, {}, {}, t->handle, 0});
                t->pixels = {};
            }
        }
        mesh.handle = renderer.indices(mesh.indices); // the blended parts' draws; append_solid reads mesh.indices
        uploads.push_back({shape.cpu, {}, mesh.handle, {}, 0});
        shape.installed = true;
    }

    void install(const std::shared_ptr<Geometry>& shape) {
        if (shape->installed) return;
        if (shape->cpu) return install_cpu(*shape);
        for (auto& [key, texture] : shape->textures) {
            if (!texture || texture->handle.id) continue;
            const auto handle = renderer.image(std::move(texture->pixels));
            texture->handle = handle;
            texture->slot = take_slot(handle);
            uploads.push_back({texture, {}, {}, handle, texture->slot, key});
            texture->pixels = {};
            if (auto* claims = look_jobs.claims()) claims->installed(key); // up from here on: no job reads it again
        }
        const auto slot = [&](const ActorTextureRef& ref) -> std::uint32_t {
            const auto it = shape->textures.find(ref.key());
            return it != shape->textures.end() && it->second ? it->second->slot : 0u;
        };
        for (const auto& plan : shape->plans) shape->parts.push_back(resolve_actor_part(plan, slot));
        std::stable_sort(shape->parts.begin(), shape->parts.end(),
                         [](const ActorPart& a, const ActorPart& b) { return a.pass < b.pass; });
        shape->offsets = actor_pass_offsets(shape->parts);
        shape->shadow_draws = actor_shadow_draws(shape->parts);
        shape->hides_parts = std::any_of(shape->parts.begin(), shape->parts.end(),
                                         [](const ActorPart& part) { return part.animation != nullptr; });
        shape->vertices = renderer.raw(shape->vertex_bytes);
        shape->index_buffer = renderer.indices(shape->indices);
        uploads.push_back({shape, shape->vertices, shape->index_buffer, {}, 0});
        std::vector<std::byte>().swap(shape->vertex_bytes);
        std::vector<std::uint32_t>().swap(shape->indices);
        shape->installed = true;
    }

    // A finished look's geometry (the GPU path), on the frame's thread: the plan's vertices and parts, and its textures,
    // each the one up already or the one its job read (one it still misses read here, as ActorRenderer::slot_for
    // does). Null when its mesh cannot be drawn. Shared by every spawn wearing the same mesh.
    std::shared_ptr<Geometry> geometry_from(ActorDressing& d) {
        if (auto known = geometries[d.mesh.get()].lock()) return known;
        const auto& model = *d.model;
        const auto& mesh = *d.mesh;
        if (!d.plan || mesh.indices.empty()) return {};
        auto result = std::make_shared<Geometry>();
        result->model = d.model;
        result->mesh = d.mesh;
        result->radius = std::max({mesh.held_reach, model.bounding_radius,
                                   glm::length(glm::max(glm::abs(model.bounds_min), glm::abs(model.bounds_max)))});
        result->eqg = model.eqg;
        for (const auto& name : model.bone_names)
            result->groups.push_back(model.eqg ? game::new_style_bone_group(name) : game::classic_bone_group(name));
        // Every index within the vertices and every part within the indices: the host checks each part it is given
        // (Renderer::present), and a mesh that fails is not drawn at all.
        const auto vertex_count = mesh.vertices.size();
        if (std::any_of(mesh.indices.begin(), mesh.indices.end(), [&](std::uint32_t i) { return i >= vertex_count; })) {
            log::warn("character mesh: an index past its {} vertices", vertex_count);
            return {};
        }
        result->plans = std::move(d.plan->parts);
        std::erase_if(result->plans, [&](const ActorPartPlan& plan) {
            return !plan.part.index_count ||
                   std::size_t{plan.part.first_index} + plan.part.index_count > mesh.indices.size();
        });
        if (result->plans.empty()) return {};
        result->vertex_bytes = std::move(d.plan->vertices);
        result->indices = mesh.indices;
        const auto add = [&](const ActorTextureRef& ref) {
            auto key = ref.key();
            if (result->textures.contains(key)) return;
            if (auto up = resident[key].lock()) {
                result->textures.emplace(std::move(key), std::move(up));
                return;
            }
            ActorReadTexture read;
            if (auto it = d.plan->textures.find(key); it != d.plan->textures.end()) read = std::move(it->second);
            else read = read_actor_texture(*library, ref, look_jobs.stream(), false);
            std::shared_ptr<Texture> texture;
            if (read.image && texture_image_complete(*read.image)) {
                texture = std::make_shared<Texture>();
                texture->pixels = std::move(*read.image);
                resident[key] = texture;
            } else if (!ref.map && missing_reported.insert(key).second) {
                log::warn("character texture {}: {}", key, read.error.empty() ? "missing or unreadable" : read.error);
            }
            result->textures.emplace(std::move(key), std::move(texture));
        };
        for (const auto& plan : result->plans) {
            for (const auto& frame_texture : plan.frames) add(frame_texture);
            add(plan.normal);
            add(plan.rough);
            for (const auto* ref : {&plan.texture2, &plan.native_normal, &plan.auxiliary_surface, &plan.coverage,
                                    &plan.secondary})
                if (*ref) add(**ref);
        }
        geometries[d.mesh.get()] = result;
        return result;
    }

    void set_zone_lights(std::span<const assets::PointLight> lights) {
        if (!gpu) return; // the CPU path's draws carry their light in the vertex
        const auto equal = [](const assets::PointLight& a, const assets::PointLight& b) {
            return a.position == b.position && a.color == b.color && a.radius == b.radius;
        };
        const bool same = lights.size() == zone_lights.size() &&
                          std::equal(lights.begin(), lights.end(), zone_lights.begin(), equal);
        if (same && (grid_buffers[0].id || lights.empty())) return;
        zone_lights.assign(lights.begin(), lights.end());
        for (auto& buffer : grid_buffers) renderer.release(std::exchange(buffer, {}));
        if (zone_lights.empty()) return;
        // As ZoneRenderer::prepare_light_grid, with no light's shadow key: the frame gives each light's shadow entry
        // by its number (render/lamp_shadow_plan.h).
        grid = build_light_grid(zone_lights);
        const std::vector<float> keys(zone_lights.size(), 0.0f);
        const auto header = light_grid_lights(grid, zone_lights, keys);
        pad_light_grid(grid);
        grid_buffers[0] = renderer.raw(header);
        grid_buffers[1] = renderer.raw(std::as_bytes(std::span(grid.cells)));
        grid_buffers[2] = renderer.raw(std::as_bytes(std::span(grid.indices)));
        lamp_shadows.assign(zone_lights.size(), kNoLampShadow);
    }

    // The GPU path: `id`'s finished look (ActorLooks::ready), if it has one, as Vulkan's ActorRenderer::prepare_spawns
    // takes it. The first subscriber puts it up when the budget allows (`may_start`) and its textures are there or are
    // being read (ActorLooks::textures_ready); every spawn wearing it then becomes its `pending` geometry, which the
    // caller makes current. `installed`, `dressing`: the frame's installs so far and their time.
    void take_look(std::uint32_t id, Actor& actor, core::JobPriority priority, bool may_start, bool& installed,
                   std::chrono::steady_clock::duration& dressing) {
        auto& ready_looks = look_jobs.ready();
        const auto r = ready_looks.find(id);
        if (r == ready_looks.end()) return;
        const auto result = r->second; // the queue's, shared with every subscriber
        auto& d = *result;
        std::shared_ptr<Geometry> shape; // held here: the geometry map's entry is weak
        if (!d.applied && may_start && d.deferred_frame != look_frame) {
            const auto installed_key = [this](const std::string& key) {
                const auto it = resident.find(key);
                return it != resident.end() && !it->second.expired();
            };
            if (look_jobs.textures_ready(id, d, priority, look_frame, installed_key) != ActorLooks::Step::Install) return;
            const auto installing = std::chrono::steady_clock::now();
            shape = geometry_from(d);
            if (shape) install(shape);
            d.applied = true;
            d.plan.reset();
            d.held = {};
            dressing += std::chrono::steady_clock::now() - installing;
            installed = true;
        }
        if (!d.applied) return;
        // Installed (or not drawable): every spawn wearing it takes it, even past the budget.
        if (!shape) shape = geometries[d.mesh.get()].lock();
        actor.loading = false;
        look_jobs.cancel(id);
        if (shape) actor.pending = std::move(shape);
        else actor.geometry.reset();
    }

    void prepare(const game::WorldState& world, std::uint32_t hidden, const glm::vec3& camera, double seconds,
                 std::uint32_t ms) {
        tables = world.height_tables;
        models.poll();
        auto skip = [&](std::uint32_t id) { return id == hidden || (hidden_ids && hidden_ids->contains(id)); };
        const auto cancel = [&](std::uint32_t id) {
            if (gpu) look_jobs.cancel(id);
            else jobs.cancel(id);
        };
        std::erase_if(actors, [&](const auto& entry) {
            if (!skip(entry.first) && world.spawns.contains(entry.first)) return false;
            cancel(entry.first);
            return true;
        });
        ++look_frame;
        if (gpu) {
            look_jobs.poll(); // the looks the workers finished: installed below within the budget
        } else {
            for (auto& [id, result] : jobs.take()) {
                auto& actor = actors.at(id);
                actor.loading = false;
                actor.pending = std::move(result);
                if (!actor.pending) actor.geometry.reset();
            }
        }

        using Clock = std::chrono::steady_clock;
        const auto deadline =
            Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(
                               gpu ? build_budget_ms : kLookBuildBudgetMs));
        bool installed = false;
        Clock::duration dressing{}; // the new appearances' uploads (install), as ActorRenderer's "actors new appearances"
        ready = true;
        mounts_first.clear();
        riders.clear();
        for (auto& entry : actors) entry.second.animated = false;
        const auto* data = library->appearance_data();
        for (const auto& [id, s] : world.spawns) {
            if (skip(id)) continue;
            const float distance = glm::distance(camera, origin(s));
            const auto priority = ActorModelQueue::priority(world, id, false, distance, clip);
            const auto choice = lookup(s, true, priority);
            const bool clipped = clip > 0 && distance > clip;
            if (!choice || !choice->model || clipped) {
                if (!choice && !clipped) ready = false;
                if (actors.erase(id)) cancel(id);
                continue;
            }
            auto [it, added] = actors.try_emplace(id);
            auto& actor = it->second;
            // A model swapped in (set_spawn_model) or taken back starts the actor anew, as a race change does.
            const bool fresh = added || actor.incarnation != s.incarnation ||
                               actor.look.race != s.race || actor.look.gender != s.gender ||
                               actor.chosen != choice->model.get();
            actor.chosen = choice->model.get();
            Look look{s.race, s.gender, s.appearance.texture, game::drawn_appearance(s.appearance, s.race)};
            // set_item_swap's held items: the primary and secondary item models (ActorRenderer::swap_held_items).
            if (!item_swaps.empty())
                for (const std::size_t slot : {std::size_t{7}, std::size_t{8}})
                    if (const auto swap = item_swaps.find(look.appearance.material[slot]); swap != item_swaps.end())
                        look.appearance.material[slot] = swap->second;
            game::resolve_new_armor_filter(look.appearance, data ? data->new_armor_filter() : 0u);
            if (fresh || actor.look != look) {
                if (fresh) actor.geometry.reset();
                actor.pending.reset();
                actor.incarnation = s.incarnation;
                actor.look = look;
                actor.loading = true;
                actor.look_failed = false;
                if (gpu) look_jobs.request(id, choice->model, look.appearance, priority, nullptr);
                else jobs.submit(id, [this, look, model = choice->model]() -> std::shared_ptr<Geometry> {
                    try {
                        return loader.prepare(*library, model, look);
                    } catch (const std::exception& e) {
                        log::warn("Actor model for race {} failed to load: {}", look.race, e.what());
                        return {};
                    } catch (...) {
                        log::warn("Actor model for race {} failed to load", look.race);
                        return {};
                    }
                }, priority);
            }
            if (gpu) take_look(id, actor, priority, !installed || Clock::now() < deadline, installed, dressing);
            if (actor.pending && (!installed || actor.pending->installed || Clock::now() < deadline)) {
                const auto installing = Clock::now();
                install(actor.pending);
                dressing += Clock::now() - installing;
                if (!actor.geometry || actor.geometry->model != actor.pending->model) {
                    actor.animation = SpawnAnimation{};
                    actor.fresh = true;
                    actor.last_time = seconds;
                }
                actor.geometry = std::move(actor.pending);
                installed = true;
            }
            if (gpu && actor.loading && !look_jobs.pending(id, priority)) {
                // Asked for, not taken, and no longer queued: its job threw (ActorDressQueue::prioritize_pending let
                // the request go). Asked for again, as Vulkan's ActorRenderer asks again for a look with no request;
                // logged once for this look.
                if (!actor.look_failed)
                    log::warn("character look for spawn {} (race {}, gender {}) failed to build; asking again", id,
                              look.race, look.gender);
                actor.look_failed = true;
                look_jobs.request(id, choice->model, look.appearance, priority, nullptr);
            }
            if (actor.loading || actor.pending) ready = false;
            if (!actor.geometry) continue;
            // Advance even off camera. Picking and a ship's deck query this pose when no GPU work is needed.
            (s.mount_id ? riders : mounts_first).push_back(id);
        }
        if (dressing.count())
            core::frame_sections::add("actors new appearances",
                                      std::chrono::duration<float, std::milli>(dressing).count());
        // Mounts before their riders: a rider sits on its mount's pose of this frame (as ActorRenderer orders them).
        mounts_first.insert(mounts_first.end(), riders.begin(), riders.end());
        for (const auto id : mounts_first) animate(actors.at(id), id, world.spawns.at(id), world, seconds, ms);
        std::erase_if(uploads, [&](const Upload& item) {
            if (!item.owner.expired()) return false;
            release(item);
            return true;
        });
        std::erase_if(geometries, [](const auto& entry) { return entry.second.expired(); });
    }

    void animate(Actor& actor, std::uint32_t id, const game::Spawn& s, const game::WorldState& world, double seconds,
                 std::uint32_t ms) {
        const auto& geometry = *actor.geometry;
        SpawnAnimationStep step;
        step.id = id;
        step.spawn = &s;
        step.world = &world;
        step.player = &player;
        step.model = geometry.model.get();
        step.mesh = geometry.mesh.get();
        step.position = origin(s);
        step.heading = s.display_valid ? s.display_heading : s.heading;
        step.fresh = actor.fresh;
        step.was_alive = !actor.fresh && actor.drawn_alive;
        step.dt = static_cast<float>(std::clamp(seconds - actor.last_time, 0.0, 0.25));
        actor.last_time = seconds;
        step.now_ms = ms;
        step.global_ms = ms;
        step.camera_view = camera_view;
        if (s.mount_id)
            if (auto m = actors.find(s.mount_id); m != actors.end() && m->second.animated) step.mount = &m->second.draw;
        step.bone_groups = &geometry.groups;
        step.rng = &rng;
        step.look_targets = &head_look;
        actor.draw = animate_spawn(actor.animation, step);
        actor.fresh = false;
        actor.drawn_alive = !spawn_dead(s.is_corpse, s.stand_state);
        actor.animated = true;
        actor.pose = actor_pose_input(actor.draw);
        actor.attachment_bones.clear();
        actor.position = step.position;
        actor.heading = step.heading;
        actor.matrix = actor_draw_matrix(actor.draw);
        actor.scale = s.heights.model_scale;
        actor.seated = actor.draw.attached;
        // A rider takes its mount's seat and scale (actor_seat_rider).
        actor.radius = geometry.radius * (actor.seated ? std::max({glm::length(actor.matrix[0]),
                                                                   glm::length(actor.matrix[1]),
                                                                   glm::length(actor.matrix[2])})
                                                       : s.heights.model_scale);
    }

    void begin(const glm::mat4& vp, const glm::vec3& camera, double seconds) {
        // The CPU path's last vertices and indices: drawn by the frame submitted since.
        renderer.release(std::exchange(positions, {}));
        renderer.release(std::exchange(solid_indices, {}));
        faded_casters.clear();
        count = 0;
        bone_count = 0;
        instances.clear();
        frame_draws.clear();
        frame = {};
        view_proj = vp;
        eye = camera;
        time_ms = static_cast<std::uint64_t>(std::max(seconds, 0.0) * 1000.0);
    }

    void append(const glm::mat4& vp, const glm::vec3& camera, const game::WorldState& world, std::uint32_t hidden,
                double seconds) {
        begin(vp, camera, seconds);
        if (!library) return;
        prepare(world, hidden, camera, seconds, static_cast<std::uint32_t>(time_ms));
        const auto frustum = frustum_from(vp);
        for (auto& [id, actor] : actors) {
            if (!actor.geometry || !actor.pose.clip || !actor.geometry->installed || !(actor.draw.alpha > 0.0f))
                continue;
            const auto& geometry = *actor.geometry;
            const glm::vec3 center(actor.matrix[3]);
            // In the view, or (the sun's shadows drawn) within the shadow clip (ActorRenderer's actor_needs_pose).
            bool visible = false;
            // The CPU path draws the shadows of the instances skinned for the view alone (they are its draws).
            if (!actor_needs_pose(&frustum, center, actor.radius, sun && gpu, shadow_from, shadow_reach,
                                  gpu ? lamp_reach : PointShadowReach{}, &visible))
                continue;
            instances.push_back({&geometry, geometry.mesh.get(), id, center, actor.radius});
            instances.back().visible = visible;
            if (actor.draw.model) instances.back().inside = actor_rest_radius(*actor.draw.model) * actor.draw.scale;
            instances.back().alpha = std::min(1.0f, actor.draw.alpha);
            if (visible) instances.back().fade = camera_fade.get(id);
            frame_draws.push_back(actor.draw);
            frame_draws.back().mesh = geometry.mesh.get();
        }
        if (lap) lap->mark("actors animate_spawns", "actors prepare_spawns");
        pose();
        if (lap) lap->mark("actors prepare_spawns");
    }

    void append_models(const glm::mat4& vp, const glm::vec3& camera, std::span<const ActorDraw> models_in,
                       double seconds) {
        begin(vp, camera, seconds);
        if (!library || models_in.empty()) return;
        if (!viewer) {
            viewer = std::make_unique<Viewer>();
            viewer->loader.gpu = gpu;
        }
        for (std::size_t i = 0; i < models_in.size(); ++i) {
            const auto& draw = models_in[i];
            if (!draw.model || !draw.clip || !(draw.alpha > 0.0f)) continue;
            const auto key = draw.mesh ? draw.mesh->serial.value() : draw.model->serial.value();
            auto [it, added] = viewer->shapes.try_emplace(key);
            auto& shape = it->second;
            if (added) {
                std::shared_ptr<assets::CharacterMesh> fallback;
                if (!draw.mesh) {
                    // As ActorRenderer::default_mesh: the model's own mesh with its tangents.
                    fallback = std::make_shared<assets::CharacterMesh>(draw.model->default_mesh());
                    assets::add_character_tangents(*draw.model, *fallback);
                }
                shape = viewer->loader.build(*library, draw.model, draw.mesh ? draw.mesh : fallback.get());
                if (shape) shape->mesh = std::move(fallback);
            }
            if (!shape) continue;
            install(shape);
            const auto matrix = actor_draw_matrix(draw);
            Instance instance{shape.get(), draw.mesh ? draw.mesh : shape->mesh.get(), 0, glm::vec3(matrix[3]),
                              shape->radius};
            instance.alpha = std::min(1.0f, draw.alpha);
            instance.visible = true;
            instances.push_back(instance);
            frame_draws.push_back(draw);
            frame_draws.back().mesh = instance.mesh;
        }
        pose();
    }

    // The frame's bones as Vulkan's ActorRenderer poses them (render/actor_palette.h), each instance its slice.
    void pose() {
        palette.begin_frame(false, ++frames);
        for (std::size_t i = 0; i < instances.size(); ++i) {
            const auto& instance = instances[i];
            const std::size_t bones = frame_draws[i].model->parents.size() + instance.mesh->skin_bindings.size();
            if (bones == 0 || bones > ActorPalette::kMaxBones) continue;
            palette.add(i, instance.mesh, static_cast<std::uint32_t>(bones),
                        instance.visible ? ActorPalette::Priority::Visible : ActorPalette::Priority::Shadow);
        }
        bone_count = palette.fit([](const ActorPalette::Job&) {});
        for (const auto& job : palette.jobs()) {
            instances[job.actor].bone_offset = job.first;
            instances[job.actor].bone_count = job.count;
        }
        palette.pose(frame_draws, [&](const ActorPalette::Job& job, std::span<const glm::mat4>) {
            instances[job.actor].posed = true;
        }, [](const ActorPalette::Job&) {});
        for (const auto& instance : instances) count += instance.posed && instance.visible ? 1 : 0;
    }

    bool part_hidden(const Instance& p, std::size_t part) const {
        return p.surface_offset != 0 && surfaces.hidden(p.surface_offset + part);
    }
    bool part_faded(const Instance& p, std::size_t part) const {
        return p.surface_offset != 0 && surfaces.faded(p.surface_offset + part);
    }

    std::uint32_t add_view(const ActorView& view) {
        views.push_back(view);
        return static_cast<std::uint32_t>(views.size() - 1);
    }

    void add_part(const Instance& p, std::size_t k, std::uint32_t view, std::uint32_t pass, const ActorPush& push) {
        const auto& part = p.geometry->parts[k];
        rhi::ActorPart out;
        out.vertices = p.geometry->vertices;
        out.indices = p.geometry->index_buffer;
        out.first_index = part.first_index;
        out.index_count = part.index_count;
        std::memcpy(out.push, &push, sizeof(push));
        out.view = view;
        out.pass = pass;
        // As ActorRenderer's colour passes cull it (vkCmdSetCullMode, vkCmdSetFrontFace).
        out.two_sided = part.two_sided ? 1u : 0u;
        out.front_ccw = p.geometry->eqg ? 1u : 0u;
        parts.push_back(out);
    }

    // A shadow pass's parts of an instance (ActorRenderer::draw_layer): the mesh's shadow draws, or part by part where
    // an animated part can be hidden this frame (always for the mirror, whose shader reads every part's texture).
    void add_shadow_parts(const Instance& p, std::uint32_t view, bool mirror) {
        const auto& g = *p.geometry;
        const auto push = [&](std::size_t k, std::uint32_t first, std::uint32_t indices) {
            const auto surface = p.surface_offset ? p.surface_offset + static_cast<std::uint32_t>(k) : 0u;
            add_part(p, k, view, 0, actor_shadow_push(g.parts[k], p.bone_offset, surface, time_ms));
            parts.back().first_index = first;
            parts.back().index_count = indices;
        };
        if (!mirror && !(p.surface_offset != 0 && g.hides_parts)) {
            for (const auto& d : g.shadow_draws) push(d.part, d.first_index, d.index_count);
            return;
        }
        for (std::size_t k = 0; k < g.parts.size(); ++k) {
            const auto& part = g.parts[k];
            if (part.pass != ActorPass::Opaque || part_hidden(p, k)) continue;
            push(k, part.first_index, part.index_count);
        }
    }

    // The CPU path's draws (cpu::Mesh), as this client drew its characters before the GPU path: the vertices skinned
    // here into one frame buffer, the opaque and cutout parts first (append_solid), then the blended and additive ones
    // back to front.
    void cpu_draws(std::vector<rhi::Draw>& draws, bool modern) {
        faded_casters.clear();
        if (gpu || !bone_count) return;
        std::size_t total = 0, animated = 0;
        for (auto& p : instances) {
            if (!p.posed || !p.visible || !p.geometry->cpu) continue;
            p.vertex_offset = total;
            p.caster_offset = 0;
            total += p.geometry->cpu->vertices.size();
            if (modern && (p.fade.body < 1.0f || actor_gear_fades(p.fade))) {
                p.caster_offset = total;
                total += p.geometry->cpu->vertices.size();
            }
            if (p.geometry->cpu->animated) animated += p.geometry->cpu->parts.size();
        }
        if (!total) return;
        if (total > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()))
            throw std::runtime_error("Actor vertex offset exceeds renderer limit");
        cpu_vertices.resize(total);
        cpu_looks.resize(animated);
        // Each instance's looks (an M2 batch's colour, fade and texture motion), at the frame's places.
        std::vector<cpu::PartLook*> looks(instances.size(), nullptr);
        animated = 0;
        for (std::size_t i = 0; i < instances.size(); ++i) {
            const auto& p = instances[i];
            if (!p.posed || !p.visible || !p.geometry->cpu || !p.geometry->cpu->animated) continue;
            looks[i] = cpu_looks.data() + animated;
            animated += p.geometry->cpu->parts.size();
        }
        std::vector<std::uint8_t> skinned(instances.size(), 0);
        const auto bones = palette.bones();
        core::parallel_for(instances.size(), 4, [&](std::size_t begin, std::size_t end) {
            for (auto i = begin; i < end; ++i) {
                const auto& p = instances[i];
                if (!p.posed || !p.visible || !p.geometry->cpu) continue;
                const auto& mesh = *p.geometry->cpu;
                auto* out = cpu_vertices.data() + p.vertex_offset;
                if (!cpu::skin(mesh, *p.mesh, bones.subspan(p.bone_offset, p.bone_count), p.alpha, modern, out))
                    continue;
                if (looks[i]) {
                    cpu::sample_looks(mesh, frame_draws[i], looks[i]);
                    cpu::apply_looks(mesh, looks[i], out);
                }
                if (p.caster_offset) std::copy_n(out, mesh.vertices.size(), cpu_vertices.data() + p.caster_offset);
                if (p.fade.body < 1.0f || actor_gear_fades(p.fade)) cpu::apply_fade(mesh, p.fade, out);
                skinned[i] = 1;
            }
        });
        positions = renderer.frame_vertices(cpu_vertices);
        order.resize(instances.size());
        std::iota(order.begin(), order.end(), std::size_t{0});
        std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
            const float da = glm::distance(instances[a].center, eye), db = glm::distance(instances[b].center, eye);
            if (da != db) return da > db;
            return a < b;
        });
        rhi::Draw draw{};
        draw.vertices = positions;
        if (modern) draw.light[15] = 4.0f;
        std::memcpy(draw.transform, glm::value_ptr(view_proj), sizeof(draw.transform));
        append_solid(draws, draw, looks, skinned);
        for (const auto layer : {rhi::Blend::Alpha, rhi::Blend::Additive}) {
            for (const auto i : order) {
                if (!skinned[i]) continue;
                const auto& p = instances[i];
                const auto& mesh = *p.geometry->cpu;
                draw.indices = mesh.handle;
                draw.vertex_offset = static_cast<std::int32_t>(p.vertex_offset);
                for (std::size_t k = 0; k < mesh.parts.size(); ++k) {
                    const auto& part = mesh.parts[k];
                    const auto blend = cpu_blend(p, looks[i], k);
                    const bool faded = (blend == rhi::Blend::Opaque || blend == rhi::Blend::Cutout) &&
                                       p.fade.opacity(part.slot) < 1.0f;
                    if (faded ? layer != rhi::Blend::Alpha : blend != layer) continue;
                    draw.blend = layer;
                    draw.first_index = part.first;
                    draw.index_count = part.count;
                    draw.texture = cpu_texture(part);
                    draws.push_back(draw);
                    if (faded && p.caster_offset) {
                        auto& caster = faded_casters.emplace_back(draw);
                        caster.blend = *blend;
                        caster.vertex_offset = static_cast<std::int32_t>(p.caster_offset);
                    }
                }
            }
        }
    }

    rhi::Texture cpu_texture(const cpu::Part& part) const {
        return part.frames[texture_frame(time_ms, part.delay_ms, part.frames.size())]->handle;
    }

    // How the part is drawn this frame, or nothing when it is not.
    static std::optional<rhi::Blend> cpu_blend(const Instance& p, const cpu::PartLook* looks, std::size_t k) {
        const auto& part = p.geometry->cpu->parts[k];
        const auto blend = p.alpha < 1.0f && part.blend != rhi::Blend::Additive ? rhi::Blend::Alpha : part.blend;
        if (looks && part.animation) {
            // As ActorRenderer: an M2 batch faded out is not drawn (CM2Scene::Animate), and an opaque one fading is
            // drawn blended.
            const float alpha = looks[k].color.a;
            if (!(alpha >= kActorSurfaceUnseenAlpha)) return std::nullopt;
            if (alpha < kActorSurfaceFadedAlpha && blend != rhi::Blend::Additive) return rhi::Blend::Alpha;
        }
        return blend;
    }

    // The opaque and cutout parts, which write depth, so that their order does not matter. The skinned vertices are in
    // the world's space already: a character's indices only need its first vertex added. The opaque batches come
    // first and next to each other, which lets a shadow pass join them (PortableEffects::compose).
    void append_solid(std::vector<rhi::Draw>& draws, rhi::Draw draw, const std::vector<cpu::PartLook*>& looks,
                      const std::vector<std::uint8_t>& skinned) {
        batches.clear();
        batch_of.clear();
        pieces.clear();
        std::uint64_t total = 0;
        // Nearest first: what stands behind fails the depth test instead of being shaded and drawn over.
        for (auto it = order.rbegin(); it != order.rend(); ++it) {
            const auto i = *it;
            if (!skinned[i]) continue;
            const auto& p = instances[i];
            const auto& mesh = *p.geometry->cpu;
            for (std::size_t k = 0; k < mesh.parts.size(); ++k) {
                const auto blend = cpu_blend(p, looks[i], k);
                if (blend != rhi::Blend::Opaque && blend != rhi::Blend::Cutout) continue;
                const auto& part = mesh.parts[k];
                if (p.fade.opacity(part.slot) < 1.0f) continue;
                if (!part.count) continue;
                const auto texture = cpu_texture(part);
                const auto [at, added] = batch_of.try_emplace(
                    texture.id * 2 + (blend == rhi::Blend::Cutout), static_cast<std::uint32_t>(batches.size()));
                if (added) batches.push_back({*blend, texture});
                batches[at->second].count += part.count;
                total += part.count;
                pieces.push_back({mesh.indices.data() + part.first, part.count,
                                  static_cast<std::uint32_t>(p.vertex_offset), at->second, 0});
            }
        }
        if (!total) return;
        if (total > std::numeric_limits<std::uint32_t>::max())
            throw std::runtime_error("Actor index count exceeds renderer limit");
        std::uint32_t at = 0;
        for (const auto blend : {rhi::Blend::Opaque, rhi::Blend::Cutout})
            for (auto& batch : batches)
                if (batch.blend == blend) batch.first = std::exchange(at, at + batch.count);
        for (auto& piece : pieces) {
            auto& batch = batches[piece.batch];
            piece.to = std::exchange(batch.first, batch.first + piece.count);
        }
        solid.resize(static_cast<std::size_t>(total));
        core::parallel_for(pieces.size(), 64, [&](std::size_t begin, std::size_t end) {
            for (auto i = begin; i < end; ++i) {
                const auto& piece = pieces[i];
                std::transform(piece.from, piece.from + piece.count, solid.data() + piece.to,
                               [base = piece.base](std::uint32_t index) { return base + index; });
            }
        });
        draw.indices = solid_indices = renderer.frame_indices(solid);
        draw.vertex_offset = 0;
        for (const auto blend : {rhi::Blend::Opaque, rhi::Blend::Cutout}) {
            for (const auto& batch : batches) {
                if (batch.blend != blend) continue;
                draw.blend = blend;
                draw.first_index = batch.first - batch.count; // the pieces moved it past the batch's end
                draw.index_count = batch.count;
                draw.texture = batch.texture;
                draws.push_back(draw);
            }
        }
    }

    const rhi::Actors* finish(const ActorScene& scene) {
        views.clear();
        parts.clear();
        if (!gpu || !scene.lighting || !bone_count) return nullptr;
        const SceneLighting& light = *scene.lighting;
        // The surface table (render/actor_surface_table.h), as ActorRenderer::prepare builds it: one per mesh with a
        // surface, shared by its instances; one of its own for a spawn whose clip changes its parts' look.
        surfaces.begin();
        surface_offsets.clear();
        const auto add_table = [&](const Geometry& g, const ActorDraw* clip_of) {
            return surfaces.add(g.parts.size(), [&](std::size_t k) {
                const auto& part = g.parts[k];
                return ActorSurfaceTable::Part{&part.surface, part.animation.get(), part.pass == ActorPass::Opaque};
            }, time_ms, clip_of);
        };
        for (std::size_t i = 0; i < instances.size(); ++i) {
            auto& p = instances[i];
            if (!p.posed) continue;
            const auto& g = *p.geometry;
            const bool any_surface = std::any_of(g.parts.begin(), g.parts.end(), [&](const ActorPart& part) {
                return part.native_surface || (light.detail.y > 0.5f && (part.surface.slots.z >> 11) != 0);
            });
            if (!any_surface) continue;
            if (actor_takes_clip_looks(frame_draws[i]))
                if (const auto offset = add_table(g, &frame_draws[i])) {
                    p.surface_offset = *offset;
                    continue;
                }
            auto [entry, fresh] = surface_offsets.try_emplace(&g, 0u);
            if (fresh)
                if (const auto offset = add_table(g, nullptr)) entry->second = *offset;
            p.surface_offset = entry->second;
        }
        // The lighting as ActorRenderer::upload_lighting writes it: the materials' switch and the scene's clock.
        SceneLighting lighting = light;
        lighting.bounce.w = scene.materials ? 1.0f : 0.0f;
        lighting.time.w = static_cast<float>(time_ms % 100000ull) * 0.001f;
        const auto records = surfaces.records();
        lighting_bytes.resize(sizeof(SceneLighting) + records.size_bytes());
        std::memcpy(lighting_bytes.data(), &lighting, sizeof(lighting));
        std::memcpy(lighting_bytes.data() + sizeof(SceneLighting), records.data(), records.size_bytes());

        // The scene's view (ActorRenderer::record), unjittered (the module jitters it with the scene's draws).
        ActorView scene_view;
        scene_view.view_proj = view_proj;
        scene_view.fog_color = glm::vec4(scene.view.fog_color, scene.view.fog_density);
        scene_view.fog = glm::vec4(scene.view.fog_start, scene.view.fog_end, kNoFogStart, kNoFogEnd);
        scene_view.camera_pos = glm::vec4(eye, 0.0f);
        const auto seen_view = add_view(scene_view);
        const auto frustum = frustum_from(view_proj);

        // The opaque pass: nearest first, once per state group (record's opaque_order, opaque_state_group).
        centers.clear();
        ids.clear();
        for (const auto& p : instances) {
            centers.push_back(p.center);
            ids.push_back(p.id);
        }
        actor_opaque_order(centers, ids, eye, order);
        const auto seen = [&](const Instance& p) {
            return p.posed && p.visible && box_in_frustum(frustum, sphere_box(p.center, p.radius));
        };
        const auto colour = [&](const Instance& p, std::size_t k, int pass, float opacity) {
            const auto surface = p.surface_offset ? p.surface_offset + static_cast<std::uint32_t>(k) : 0u;
            add_part(p, k, seen_view, static_cast<std::uint32_t>(pass),
                     actor_part_push(p.geometry->parts[k], p.bone_offset, surface, p.alpha, time_ms,
                                     scene.dye_boost, opacity));
        };
        const auto pass_parts = [&](const Instance& p, int pass, int group) {
            const auto& g = *p.geometry;
            const bool faded = p.alpha < 1.0f || p.fade.body < 1.0f;
            const bool gear = actor_gear_fades(p.fade);
            const auto [first, end] = actor_pass_part_range(g.offsets, pass, faded, p.surface_offset != 0 || gear);
            for (std::size_t k = first; k < end; ++k) {
                const auto& part = g.parts[k];
                if (part_hidden(p, k)) continue;
                const float opacity = gear ? p.fade.opacity(part.slot) : p.fade.body;
                if (!actor_part_in_pass(pass, part.pass == ActorPass::Opaque, faded,
                                        opacity < 1.0f || part_faded(p, k))) continue;
                if (pass == 0 && actor_opaque_state_group(part.two_sided, g.eqg) != group) continue;
                colour(p, k, pass, opacity);
            }
        };
        frame.opaque.first = 0;
        for (int group = 0; group < kActorOpaqueStateGroups; ++group)
            for (const auto i : order)
                if (seen(instances[i])) pass_parts(instances[i], 0, group);
        frame.opaque.count = static_cast<std::uint32_t>(parts.size());
        // The blended and additive passes, the instances back to front (Vulkan keeps its spawns' order).
        order.resize(instances.size());
        std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
            const float da = glm::distance(instances[a].center, eye), db = glm::distance(instances[b].center, eye);
            if (da != db) return da > db;
            return a < b;
        });
        frame.translucent.first = static_cast<std::uint32_t>(parts.size());
        for (int pass = 1; pass < 3; ++pass)
            for (const auto i : order)
                if (seen(instances[i])) pass_parts(instances[i], pass, 0);
        frame.translucent.count = static_cast<std::uint32_t>(parts.size()) - frame.translucent.first;

        // The sun's cascades (ActorRenderer::draw_shadow): those within the shadow clip that can reach each one.
        frame.cascade_count = 0;
        for (const auto& cascade : scene.cascades) {
            if (frame.cascade_count == rhi::Actors::kMaxCascades) break;
            ActorView v;
            v.view_proj = cascade.view_proj;
            v.fog = glm::vec4(kNoFogStart, kNoFogEnd, kNoFogStart, kNoFogEnd);
            const auto view = add_view(v);
            const Frustum reach = frustum_from(cascade.cull);
            auto& out = frame.cascades[frame.cascade_count++];
            out.parts.first = static_cast<std::uint32_t>(parts.size());
            for (const auto& p : instances) {
                if (!p.posed) continue;
                if (shadow_reach > 0.0f && glm::length(p.center - shadow_from) - p.radius > shadow_reach) continue;
                if (!box_in_frustum(reach, sphere_box(p.center, p.radius))) continue;
                add_shadow_parts(p, view, false);
            }
            out.parts.count = static_cast<std::uint32_t>(parts.size()) - out.parts.first;
            out.x = cascade.x;
            out.y = cascade.y;
            out.width = cascade.width;
            out.height = cascade.height;
        }
        // The reflection (ActorRenderer::draw_reflection): the daylight and the water's height in the view's record.
        frame.mirror = {};
        if (scene.mirror) {
            ActorView v;
            v.view_proj = scene.mirror->view_proj;
            v.fog_color = glm::vec4(glm::vec3(light.sky + light.light * 0.4f), scene.mirror->height);
            v.fog = glm::vec4(kNoFogStart, kNoFogEnd, kNoFogStart, kNoFogEnd);
            const auto view = add_view(v);
            const Frustum mirrored = frustum_from(v.view_proj);
            frame.mirror.first = static_cast<std::uint32_t>(parts.size());
            for (const auto& p : instances)
                if (p.posed && box_in_frustum(mirrored, sphere_box(p.center, p.radius)))
                    add_shadow_parts(p, view, true);
            frame.mirror.count = static_cast<std::uint32_t>(parts.size()) - frame.mirror.first;
        }
        // The lamps' live cubes and the moving lights' (ActorRenderer::draw_point_shadow): the light's view record,
        // then face by face the characters within the shadow clip whose bounds reach the light and that face, each
        // from its near distance (a zone light's actor_shadow_near, else kPointShadowNear), its untextured parts
        // joined as for the sun. A moving light leaves out its carrier, or (a spell's) whoever it lies within.
        frame.lamp_face_count = 0;
        for (const LampLive& live : scene.lamp_live) {
            lamp_casters.clear();
            for (std::size_t i = 0; i < instances.size(); ++i) {
                const auto& p = instances[i];
                const float gap = glm::length(p.center - live.light);
                if (!p.posed || gap >= live.radius + p.radius) continue;
                if (live.skip_spawn != 0 && p.id == live.skip_spawn) continue;
                if (live.skip_around && gap < p.inside) continue;
                if (shadow_reach > 0.0f && glm::length(p.center - shadow_from) - p.radius > shadow_reach) continue;
                // Behind the cache in every cell it can touch: drawing it would change nothing.
                if (point_shadow_hidden(live.occluder, live.light, live.radius, p.center, p.radius)) continue;
                lamp_casters.add(i, point_shadow_faces(live.light, p.center, p.radius));
            }
            ActorView v;
            v.fog_color = glm::vec4(live.light, live.radius);
            v.camera_pos = glm::vec4(kPointShadowFaceScale, 0.0f, 0.0f, 0.0f);
            std::uint32_t view = 0;
            bool viewed = false;
            for (std::uint32_t face = 0; face < kPointShadowFaces; ++face) {
                if (lamp_casters[face].empty() || frame.lamp_face_count == rhi::Actors::kMaxLampFaces) continue;
                if (!viewed) {
                    view = add_view(v);
                    viewed = true;
                }
                const auto first = parts.size();
                for (const std::size_t i : lamp_casters[face]) {
                    const auto& p = instances[i];
                    const auto from = parts.size();
                    add_shadow_parts(p, view, false);
                    const float shadow_near =
                        live.moving_light ? kPointShadowNear : actor_shadow_near(live.light, p.center, p.inside);
                    for (auto k = from; k < parts.size(); ++k) {
                        ActorPush push;
                        std::memcpy(&push, parts[k].push, sizeof(push));
                        push.tint = face;
                        push.material.y = shadow_near; // in the opacity's slot (actor_point_shadow.frag)
                        std::memcpy(parts[k].push, &push, sizeof(push));
                    }
                }
                if (parts.size() == first) continue;
                frame.lamp_faces[frame.lamp_face_count++] = {
                    {static_cast<std::uint32_t>(first), static_cast<std::uint32_t>(parts.size() - first)}, live.cube,
                    face};
            }
        }
        if (parts.empty()) return nullptr;

        // The zone's lamps (modern lighting only): the grid, and Character Lamp Light's records where Fast can run.
        const bool grid_bound = grid_buffers[0].id && lighting.params.x > 0.5f;
        frame.lamps = nullptr;
        frame.lamp_bytes = 0;
        if (grid_bound) {
            lamp_constants = actor_lamp_constants(zone_lights, lighting);
            frame.grid[0] = grid_buffers[0];
            frame.grid[1] = grid_buffers[1];
            frame.grid[2] = grid_buffers[2];
            // This frame's shadow entries (none past those given), as the zone's.
            std::fill(lamp_shadows.begin(), lamp_shadows.end(), kNoLampShadow);
            std::copy_n(scene.lamp_shadows.begin(), std::min(scene.lamp_shadows.size(), lamp_shadows.size()),
                        lamp_shadows.begin());
            frame.lamp_shadows = lamp_shadows.data();
            frame.lamp_shadow_bytes = static_cast<std::uint32_t>(lamp_shadows.size() * sizeof(std::int32_t));
            frame.lamp_constants = lamp_constants.data();
            frame.lamp_constant_bytes = static_cast<std::uint32_t>(lamp_constants.size() * sizeof(glm::vec4));
            if (actor_lamp_records_apply(scene.lamps, true, lighting)) {
                const ActorLampScene lamp_scene = actor_lamp_scene(
                    grid, zone_lights, lamp_sum.linear_colors(zone_lights, lighting.vision.w), scene.lamp_shadowed,
                    lighting);
                lamp_bytes.resize(kActorLampBufferBytes);
                lamp_counts = {};
                const auto used = write_actor_lamp_records(
                    lamp_sum, lamp_scene, reinterpret_cast<std::uint32_t*>(lamp_bytes.data()),
                    lamp_bytes.data() + kActorLampTableBytes, lamp_record, lamp_counts, [&](auto&& visit) {
                        for (const auto& p : instances)
                            if (p.posed && p.bone_offset < kActorLampSlots) visit(p.center, p.radius, p.bone_offset);
                    });
                frame.lamps = lamp_bytes.data();
                frame.lamp_bytes = static_cast<std::uint32_t>(kActorLampTableBytes + sizeof(ActorLampRecord) * used);
            }
        }
        frame.bones = palette.bones().data();
        frame.bone_bytes = static_cast<std::uint32_t>(sizeof(glm::mat4) * bone_count);
        frame.lighting = lighting_bytes.data();
        frame.lighting_bytes = static_cast<std::uint32_t>(lighting_bytes.size());
        frame.views = views.data();
        frame.view_count = static_cast<std::uint32_t>(views.size());
        frame.textures = slots.data();
        frame.texture_count = static_cast<std::uint32_t>(slots.size());
        frame.parts = parts.data();
        frame.part_count = static_cast<std::uint32_t>(parts.size());
        frame.opaque_at = scene.opaque_at;
        frame.translucent_at = std::max(scene.opaque_at, scene.translucent_at);
        return &frame;
    }
};

PortableActors::PortableActors(Renderer& renderer, std::shared_ptr<const assets::CharacterLibrary> library)
    : state_(std::make_unique<State>(renderer, std::move(library))) {}
PortableActors::~PortableActors() = default;

void PortableActors::set_hidden_spawns(const std::unordered_set<std::uint32_t>* ids) {
    state_->hidden_ids = ids;
}

void PortableActors::set_actor_clip(float distance) { state_->clip = distance; }
void PortableActors::set_camera_fade(CameraFadeView fade) { state_->camera_fade = fade; }
void PortableActors::set_camera_view(const glm::mat4& view) { state_->camera_view = view; }
void PortableActors::set_player_motion(const PlayerMotion& motion) { state_->player = motion; }
void PortableActors::set_head_look(const HeadLookTargets& targets) {
    state_->head_look = targets;
    // Where each spawn's head was drawn (HeadLookTargets::head_at), as ActorRenderer::set_head_look.
    state_->head_look.head_at = [state = state_.get()](std::uint32_t id) -> std::optional<glm::vec3> {
        const auto it = state->actors.find(id);
        // Its last draw's model may be gone when it wears another since: only while it is still the one it wears.
        if (it == state->actors.end() || !it->second.geometry || !it->second.draw.model ||
            it->second.geometry->model.get() != it->second.draw.model)
            return std::nullopt;
        // Prepared here too: one that looks at nobody itself has not been.
        HeadLookState& look = it->second.animation.look;
        if (!prepare_head_look(look, *it->second.draw.model)) return std::nullopt;
        return glm::vec3(actor_draw_matrix(it->second.draw) * glm::vec4(look.head_rest, 1.0f));
    };
}

void PortableActors::poll_models(const std::shared_ptr<const game::HeightTables>& tables) {
    state_->tables = tables;
    state_->models.poll();
}

std::optional<ActorModelQueue::Choice> PortableActors::request_model(const game::Spawn& s, core::JobPriority priority) {
    if (!state_->library) return ActorModelQueue::Choice{};
    return state_->lookup(s, true, priority);
}

ActorModelQueue::Choice PortableActors::inspect(const game::Spawn& s) {
    if (!state_->library) return {};
    return *state_->lookup(s, false);
}

void PortableActors::set_spawn_model(std::uint32_t spawn_id, std::shared_ptr<const assets::CharacterModel> model) {
    if (!model) {
        state_->by_spawn.erase(spawn_id);
        return;
    }
    ActorModelQueue::Choice c;
    c.model = std::move(model);
    c.actor = true;
    state_->by_spawn.insert_or_assign(spawn_id, std::move(c));
}

void PortableActors::set_item_swap(std::uint32_t from, std::uint32_t to) {
    if (to == 0) state_->item_swaps.erase(from);
    else state_->item_swaps.insert_or_assign(from, to);
}

void PortableActors::clear_item_swaps() { state_->item_swaps.clear(); }

const assets::CharacterModel* PortableActors::drawn_model(std::uint32_t id) const {
    auto it = state_->actors.find(id);
    if (it == state_->actors.end() || !it->second.geometry || !it->second.pose.clip) return nullptr;
    return it->second.geometry->model.get();
}

std::vector<std::string> PortableActors::describe_animation(std::uint32_t id) const {
    const assets::CharacterModel* model = drawn_model(id);
    if (!model) return {};
    return describe_pose(*model, state_->actors.at(id).pose);
}

HeadLook PortableActors::drawn_look(std::uint32_t id) const {
    if (!drawn_model(id)) return {};
    return state_->actors.at(id).draw.look;
}

std::string PortableActors::trace_animation(std::uint32_t id) const {
    if (!drawn_model(id)) return {};
    const Actor& actor = state_->actors.at(id);
    const ActorDraw& a = actor.draw;
    std::string line;
    for (const auto& part : describe_clips(*drawn_model(id), actor.pose)) line += part + "; ";
    return line + std::format("at ({:.2f}, {:.2f}, {:.2f}) heading {:.3f}", a.position.x, a.position.y, a.position.z,
                              a.yaw);
}

bool PortableActors::drawn_transform(std::uint32_t id, glm::mat4& world) const {
    if (!drawn_model(id)) return false;
    world = state_->actors.at(id).matrix;
    return true;
}

bool PortableActors::drawn_bone(std::uint32_t id, int bone, glm::mat4& world) const {
    const auto* model = drawn_model(id);
    if (!model || bone < 0) return false;
    auto& actor = state_->actors.at(id);
    // Spell points use the posed bone before the mesh's inverse bind matrix. Resolve only
    // actors with attachments, once per pose even when several spell stages use them.
    if (actor.attachment_bones.empty()) {
        thread_local std::vector<assets::BonePose> local, previous;
        pose_actor(*model, actor.pose, local, previous, actor.attachment_bones);
    }
    const auto index = static_cast<std::size_t>(bone);
    if (index >= actor.attachment_bones.size()) return false;
    world = actor.matrix * actor.attachment_bones[index];
    return true;
}

const assets::CharacterMesh* PortableActors::drawn_mesh(std::uint32_t id) const {
    if (!drawn_model(id)) return nullptr;
    return state_->actors.at(id).geometry->mesh.get();
}

float PortableActors::drawn_alpha(std::uint32_t id) const {
    if (!drawn_model(id)) return 0.0f;
    const float alpha = state_->actors.at(id).draw.alpha;
    return std::isfinite(alpha) ? std::clamp(alpha, 0.0f, 1.0f) : 0.0f;
}

bool PortableActors::drawn_name_position(std::uint32_t id, glm::vec3& position) const {
    const auto* model = drawn_model(id);
    glm::mat4 world;
    if (!model || !drawn_bone(id, model->name_bone, world)) return false;
    position = glm::vec3(world[3]);
    return true;
}

bool PortableActors::drawn_rider_top(std::uint32_t id, glm::vec3& top) const {
    const auto* model = drawn_model(id);
    if (!model) return false;
    const auto& actor = state_->actors.at(id);
    if (!actor.seated) return false;
    top = glm::vec3(actor.matrix * glm::vec4(0.0f, 0.0f, model->bounds_max.z, 1.0f));
    return true;
}

bool PortableActors::drawn_standing(std::uint32_t id) const {
    const auto* model = drawn_model(id);
    if (!model) return false;
    const auto& actor = state_->actors.at(id);
    return actor_standing(model, actor.pose.clip, actor.draw.holding, actor.draw.pack);
}

bool PortableActors::drawn_playing(std::uint32_t id, std::string_view code, float& time) const {
    const auto* model = drawn_model(id);
    if (!model) return false;
    const auto& actor = state_->actors.at(id);
    return actor_playing(model, actor.pose, actor.draw.holding, actor.draw.pack, code, time);
}

bool PortableActors::drawn_clip(std::uint32_t id, const assets::AnimationClip*& clip, float& time, bool& loop,
                                float& scale, std::optional<assets::SequenceBlend>& from) const {
    if (!drawn_model(id)) return false;
    const auto& actor = state_->actors.at(id);
    const auto& pose = actor.pose;
    clip = pose.clip;
    time = pose.time;
    loop = pose.loop;
    scale = actor.scale;
    from = assets::clip_blend_from(pose.previous, pose.previous_time, pose.previous_loop, pose.blend);
    return true;
}

std::optional<bool> PortableActors::jump_animation_playing(std::uint32_t id) const {
    if (!drawn_model(id)) return std::nullopt;
    const auto& animation = state_->actors.at(id).animation;
    if (!animation.anim.started) return std::nullopt;
    return game::mechanics::is_jump_animation(animation.anim.anim, animation.new_style);
}

bool PortableActors::spawn_bounds(std::uint32_t id, glm::vec3& center, float& radius) const {
    if (!drawn_model(id)) return false;
    const auto& actor = state_->actors.at(id);
    center = glm::vec3(actor.matrix[3]);
    radius = actor.radius;
    return true;
}

bool PortableActors::spawn_pose(std::uint32_t id, SpawnPose& out) const {
    out = {};
    const auto* model = drawn_model(id);
    if (!model) return false;
    const auto& actor = state_->actors.at(id);
    return actor_spawn_pose(*model, *actor.geometry->mesh, actor.pose, actor.matrix, out);
}

bool PortableActors::spawn_local_triangles(std::uint32_t id, std::vector<glm::vec3>& out) const {
    out.clear();
    SpawnPose pose;
    if (!spawn_pose(id, pose)) return false;
    const auto& actor = state_->actors.at(id);
    actor_local_triangles(pose, actor.position, actor.heading, out);
    return true;
}

void PortableActors::set_shadow_reach(const glm::vec3& from, float reach, bool sun) {
    state_->shadow_from = from;
    state_->shadow_reach = reach;
    state_->sun = sun;
}
bool PortableActors::casts_in(const Frustum& view) const {
    const auto& s = *state_;
    return std::any_of(s.instances.begin(), s.instances.end(), [&](const auto& p) {
        return p.posed && (s.shadow_reach <= 0.0f || glm::length(p.center - s.shadow_from) - p.radius <= s.shadow_reach) &&
               box_in_frustum(view, sphere_box(p.center, p.radius));
    });
}

void PortableActors::set_lamp_reach(const PointShadowReach& reach) { state_->lamp_reach = reach; }
bool PortableActors::in_lamp_reach(const glm::vec3& light, float radius, std::span<const float> occluder) const {
    const auto& s = *state_;
    return s.gpu && std::any_of(s.instances.begin(), s.instances.end(), [&](const auto& p) {
        return p.posed && glm::length(p.center - light) < radius + p.radius &&
               (s.shadow_reach <= 0.0f || glm::length(p.center - s.shadow_from) - p.radius <= s.shadow_reach) &&
               !point_shadow_hidden(occluder, light, radius, p.center, p.radius);
    });
}

void PortableActors::set_zone_lights(std::span<const assets::PointLight> lights) { state_->set_zone_lights(lights); }

void PortableActors::append(const glm::mat4& view_proj, const glm::vec3& eye, const game::WorldState& world,
                            std::uint32_t hidden_id, double seconds, core::frame_sections::Lap* lap) {
    state_->lap = lap;
    state_->append(view_proj, eye, world, hidden_id, seconds);
    state_->lap = nullptr;
}
void PortableActors::append_models(const glm::mat4& view_proj, const glm::vec3& eye, std::span<const ActorDraw> models,
                                   double seconds) {
    state_->append_models(view_proj, eye, models, seconds);
}
void PortableActors::draws(std::vector<rhi::Draw>& draws, bool modern) { state_->cpu_draws(draws, modern); }
std::span<const rhi::Draw> PortableActors::faded_casters() const { return state_->faded_casters; }
const rhi::Actors* PortableActors::finish(const ActorScene& scene) { return state_->finish(scene); }
bool PortableActors::ready() const { return state_->ready; }
std::size_t PortableActors::instances() const { return state_->count; }
void PortableActors::wait_idle() {
    state_->models.wait_idle();
    state_->jobs.wait_idle();
    state_->look_jobs.wait_idle();
}

void PortableActors::set_dressing_behind_loading_screen(bool behind) {
    state_->build_budget_ms = behind ? kLoadingLookBuildBudgetMs : kLookBuildBudgetMs;
    state_->look_jobs.set_helpers(behind);
}

} // namespace hailstone::render
