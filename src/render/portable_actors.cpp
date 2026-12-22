#include "render/portable_actors.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

#include <glm/gtc/type_ptr.hpp>

#include "assets/character.h"
#include "assets/m2/m2.h"
#include "assets/texture.h"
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
#include "game/view_distance.h"
#include "render/actor_draw.h"
#include "render/actor_layers.h"
#include "render/actor_packs.h"
#include "render/actor_surface.h"
#include "render/corpse_pose.h"
#include "render/culling.h"
#include "render/material_state.h"
#include "render/renderer.h"

namespace hailstone::render {
namespace {

using Model = assets::CharacterModel;
using Library = assets::CharacterLibrary;

struct Look {
    std::uint16_t race;
    std::uint8_t gender, texture;
    game::Appearance appearance;

    bool operator==(const Look&) const = default;
};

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
};

struct VertexSource {
    std::uint32_t index;
    glm::vec3 tint;
    std::uint8_t alpha;
    bool lit;
};

struct Geometry {
    std::shared_ptr<const Model> model;
    std::shared_ptr<const assets::CharacterMesh> mesh;
    std::vector<std::uint8_t> groups;
    std::vector<VertexSource> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<Part> parts;
    bool animated = false; // a part has an animation
    float radius = 0;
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

// A material draw samples one texture. Composite the Luclin dye layer before upload so only
// the authored mask receives the dye. Base alpha still controls the silhouette.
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

// Each loader has a single thread. Once published, it passes on shared
// pointers without reading their contents. The render thread can then free uploaded
// pixel and index data. A weak entry never pins a previous outfit in GPU memory.
struct Loader {
    std::unordered_map<std::string, std::weak_ptr<Texture>> textures;
    std::unordered_map<std::uint64_t, std::weak_ptr<Geometry>> meshes;

    std::shared_ptr<Texture> read(const Library& library, const assets::Material& material,
                                  const MaterialState& state, const std::string& name, std::uint32_t tint) {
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
            // Chroma and Alpha author different cutoffs. Preserve those texels before
            // the module's fixed cutout test or straight-alpha blend.
            if (state.alpha_ref > 0.0f && state.alpha_ref != 0.5f) {
                auto& bytes = image.mips.front();
                for (std::size_t i = 3; i < bytes.size(); i += 4)
                    if (static_cast<float>(std::to_integer<int>(bytes[i])) < state.alpha_ref * 255.0f) bytes[i] = std::byte{};
            }
        }
        entry = texture;
        return texture;
    }

    std::shared_ptr<Geometry> prepare(const Library& library, const std::shared_ptr<const Model>& model, const Look& look) {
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
        return result;
    }

    std::shared_ptr<Geometry> build(const Library& library, const Model* model, const assets::CharacterMesh* mesh) {
        auto result = std::make_shared<Geometry>();
        result->radius = std::max({mesh->held_reach, model->bounding_radius,
                                   glm::length(glm::max(glm::abs(model->bounds_min), glm::abs(model->bounds_max)))});
        for (const auto& name : model->bone_names)
            result->groups.push_back(model->eqg ? game::new_style_bone_group(name) : game::classic_bone_group(name));

        // Split vertices shared by parts. The module carries tint, lighting and opacity in the vertex.
        result->vertices.reserve(mesh->vertices.size());
        result->indices.reserve(mesh->indices.size());
        std::vector<std::size_t> remap(mesh->vertices.size(), SIZE_MAX);
        for (const auto& part : mesh->parts) {
            if (part.material >= mesh->materials.size() || !part.index_count ||
                std::size_t{part.first_index} + part.index_count > mesh->indices.size()) continue;
            const auto& material = mesh->materials[part.material];
            const auto state = material_state(material);
            if (!state.draw || material.blend == assets::BlendMode::Invisible || material.frames.empty()) continue;

            const auto blend = state.pass == 2 ? rhi::Blend::Additive : state.pass == 1 ? rhi::Blend::Alpha :
                               state.alpha_ref > 0 ? rhi::Blend::Cutout : rhi::Blend::Opaque;
            const auto tint = part.material < mesh->tints.size() ? mesh->tints[part.material] : 0u;
            const auto rgb = tint_rgb(material.tint_layer.empty() ? tint : 0u);
            const auto alpha = static_cast<std::uint8_t>(std::lround(255.f * state.opacity));
            Part p{static_cast<std::uint32_t>(result->indices.size()), part.index_count,
                   material.frame_delay_ms, blend, {}, material.animation};
            for (const auto& frame : material.frames)
                p.frames.push_back(read(library, material, state, frame, tint));
            const auto base = result->vertices.size();
            for (std::size_t i = 0; i < part.index_count; ++i) {
                const auto index = mesh->indices[part.first_index + i];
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

struct Animation {
    ActorLayers layers;
    game::SpawnAnimState motion;
    std::minstd_rand random;
    // An animation pack's sets' plays (render/actor_packs.h), made when the model first has a set.
    std::shared_ptr<SpawnPackPlays> pack_plays;
    std::uint32_t action_seq = 0;
    bool new_style = false;
    // What the last step chose its clips by: the actors' effects ask by clip code (drawn_standing, drawn_playing).
    bool drawn_holding = false;
    assets::PackState drawn_pack;

    PoseInput step(const Geometry& geometry, const game::Spawn& s, const game::WorldState& world,
                   const PlayerMotion& player, float dt, std::uint32_t ms) {
        const auto& model = *geometry.model;
        const auto& lower = layers.group[game::kLowerBones];
        const bool fresh = !lower.clip;
        if (fresh) {
            random.seed(s.id);
            action_seq = s.action_seq; // Do not replay an action from before this actor was drawn.
        }
        const bool holding = game::holds_item(s.appearance);
        // An animation pack's rules choose a slot's clip by what the spawn holds and whether it is aggressive, as the
        // Vulkan renderer's (render/actor_packs.h).
        assets::PackState pack = spawn_pack_state(s);
        if (!model.pack_sets.empty()) {
            if (!pack_plays) pack_plays = std::make_shared<SpawnPackPlays>(s.id);
            pack_plays->set_play(s.action_seq);
            pack.chooser = pack_plays.get();
        }
        drawn_holding = holding;
        drawn_pack = pack;
        auto clip = [&](std::string_view code) { return model.clip(code, holding, pack); };
        auto has = [&](std::string_view code) { return clip(code) != nullptr; };
        auto rand_int = [&] { return static_cast<int>(random() & 0x7fff); };
        auto mount = s.mount_id ? world.spawns.find(s.mount_id) : world.spawns.end();
        const auto* row = game::find_race_model(s.race, s.gender);
        const bool controlled = s.id == world.player_id && player.valid;
        const auto movement = controlled ? game::Spawn::AnimationMotion{player.velocity, player.speed_run} :
            s.animation_motion(s.id != world.player_id && !layers.action && s.action_seq == action_seq);
        game::SpawnAnimInput in;
        in.local_player = s.id == world.player_id;
        in.race = s.race;
        in.gender = s.gender;
        in.npc = s.is_npc;
        in.model_scale = s.heights.model_scale;
        in.new_style_race = row && (row->flags & game::kNewStyleModel);
        in.new_style = in.new_style_race && model.eqg;
        new_style = in.new_style;
        in.velocity = movement.velocity;
        in.speed_run = movement.speed_run;
        in.mounted = mount != world.spawns.end();
        if (in.mounted && in.new_style) {
            const auto& m = mount->second;
            in.velocity = m.stalled ? glm::vec3(0.0f) : m.velocity;
            in.speed_run = m.stalled ? 0.0f : m.speed_run;
        }
        in.feet_wet = controlled ? player.feet_wet : s.feet_wet;
        in.body_wet = controlled ? player.body_wet : s.body_wet;
        in.walk_speed = s.walk_speed;
        in.run_speed = s.run_speed;
        in.stand_state = s.stand_state;
        in.now_ms = ms;
        in.player_state = s.player_state;
        in.speed_heading = controlled ? player.speed_heading : s.speed_heading;
        in.turning = in.speed_heading != 0;
        in.attacking = player.attacking;
        in.first_person = in.local_player && player.first_person;
        in.owner_id = s.pet_owner_id;
        in.suppress_fidgets = s.suppress_fidgets;
        in.weapon_animation_column = s.weapon_animation_columns[0];
        in.colliding_type = controlled ? player.colliding_type : s.colliding_type;
        in.luclin_elementals = world.luclin_elementals;
        in.tunic_point = model.tunic_point;
        if (!in.new_style) in.follow_up = layers.follow_up;
        const auto before = motion.anim;
        const auto choice = game::choose_spawn_animation(motion, in, clip,
            !fresh && !lower.loop && lower.completed(), [&] { return 1 + static_cast<int>(random() % 100); }, rand_int);

        LayerRequest request;
        request.new_style = in.new_style;
        request.mounted = in.mounted;
        request.humanoid = s.has_property(1);
        request.speed_run = movement.speed_run;
        request.follow_up_after = choice.follow_up;
        request.base_column = choice.column;
        if (spawn_dead(s.is_corpse, s.stand_state)) {
            corpse_request(request, model.first_clip({"D05", "D04", "P01"}, holding), fresh);
        } else if (in.mounted && !in.new_style) {
            const auto& m = mount->second;
            const bool run = !m.stalled && m.run_speed <= m.speed_run;
            request.base = &model.riding_clip(run, holding);
            request.base_anim = run ? 0x4e : 0x4a;
        } else {
            request.base = choice.clip.empty() ? nullptr : clip(choice.clip);
            if (!request.base) request.base = &model.first_clip({"P01", "O01", "L01"}, holding);
            request.base_anim = choice.anim;
            request.rate = choice.rate;
            if (choice.loop) {
                auto rate = game::own_stride_rate(request.base->move_speed, in.velocity, in.model_scale);
                if (rate) request.rate = *rate;
            }
            request.loop = choice.loop;
            request.reverse = choice.reverse;
            request.blend_ms = choice.blend_ms;
            request.restart = choice.restart && lower.clip == request.base;
            request.stand_request = choice.anim == static_cast<std::uint8_t>(AnimationType::Stand) ||
                                    choice.anim == static_cast<std::uint8_t>(AnimationType::StandAfter);
        }

        if (s.action_seq != action_seq && !request.corpse) {
            const game::ActionGate gate{static_cast<std::uint8_t>(game::rules_class(s.class_id)), s.stand_state,
                                        game::holds_instrument(s)};
            const game::NewStyleTrackInput track{s.player_state, motion.anim, in.weapon_animation_column, in.mounted};
            std::uint8_t chosen = s.action, normalized = s.action;
            bool stand = false;
            const auto code = game::action_clip(s.action, has, in.new_style, track, rand_int, &chosen, &stand,
                                                &normalized, &gate);
            request.action_column = game::new_style_clip_column(code);
            const auto* action = code.empty() ? nullptr : clip(code);
            float speed = s.action_speed / 10.0f;
            if (!in.new_style) {
                const auto rate = action && action->from_pack && !action->pack_game ?
                                  game::pack_action_rate : game::classic_action_rate;
                speed = rate(chosen, speed, s.race, s.gender, in.tunic_point, in.luclin_elementals);
            }
            if (action && layers.start_action(action, s.action, chosen, speed * action->pack_speed, request)) {
                motion.anim = chosen;
            } else if (stand && !motion.posture) {
                const auto fallback = game::classic_stand_request(normalized, before, s.stand_state, has,
                                                                   {s.action, s.race, in.first_person});
                const auto* base = fallback.clip.empty() ? nullptr : clip(fallback.clip);
                if (base) {
                    const bool started = fallback.sit ?
                        layers.start_action(base, s.action, fallback.anim, s.action_speed / 10.f, request) :
                        layers.start_stand(base, s.action, fallback.anim, base->pack_speed, request);
                    if (started) motion.anim = fallback.anim;
                }
            }
        }
        action_seq = s.action_seq;
        layers.step(request, dt);
        if (!in.new_style && layers.action && !layers.legs_took_motion) motion.anim = layers.action_anim;

        PoseInput pose;
        pose.global_ms = ms;
        pose.clip = lower.clip;
        pose.time = lower.shown_time();
        pose.loop = lower.loop;
        pose.previous = lower.previous;
        pose.previous_time = lower.shown_previous_time();
        pose.previous_loop = lower.previous_loop;
        pose.blend = lower.weight();
        if (layers.split()) {
            const auto& upper = layers.group[game::kUpperBones];
            pose.upper_clip = upper.clip;
            pose.upper_time = upper.shown_time();
            pose.upper_loop = upper.loop;
            pose.upper_previous = upper.previous;
            pose.upper_previous_time = upper.shown_previous_time();
            pose.upper_previous_loop = upper.previous_loop;
            pose.upper_blend = upper.weight();
            pose.bone_groups = &geometry.groups;
        }
        return pose;
    }
};

struct Actor {
    std::uint64_t incarnation = 0;
    Look look{};
    std::shared_ptr<Geometry> geometry, pending;
    Animation animation;
    bool loading = false;
    double last_time = 0;
    PoseInput pose;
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

float root_drop(const Model& model, const game::HeightTables* tables, float scale) {
    if (!model.eqg) return 0;
    return game::eqg_root_drop(tables, model.root_offset_code.empty() ? model.code : model.root_offset_code, scale);
}

glm::mat4 transform(const game::Spawn& spawn, const Model& model, const game::HeightTables* tables) {
    const auto heading = spawn.display_valid ? spawn.display_heading : spawn.heading;
    const float scale = spawn.heights.model_scale;
    const auto c = game::cmath_cos_interp(heading) * scale;
    const auto s = game::cmath_sin_interp(heading) * scale;
    auto position = origin(spawn);
    position.z -= root_drop(model, tables, scale);
    return {{c, s, 0, 0}, {-s, c, 0, 0}, {0, 0, scale, 0}, {position, 1}};
}

// An animated part's look this frame: its texels' colour and alpha, and its texture coordinates' transform.
struct PartLook {
    glm::vec4 color{1.0f};
    glm::mat3 uv{1.0f};
};

struct Instance {
    const Geometry* geometry;
    const Model* model;
    const assets::CharacterMesh* mesh;
    const PoseInput* pose;
    const glm::mat4* matrix;
    std::size_t order;
    std::size_t offset;
    float distance;
    float alpha = 1.0f;
    const glm::mat4* camera_view = nullptr;
    bool posed = false;
    PartLook* looks = nullptr; // one per part of an animated geometry (Geometry::animated), written by skin
};

// Whether the clip the pose plays (or blends out of) changes the part of `animation` (AnimationClip::part_looks), as
// ActorRenderer::clip_names_part: the part is then drawn on the clip's M2 sequence.
bool clip_names_part(const PoseInput& pose, const assets::MaterialAnimation* animation) {
    auto names = [&](const assets::AnimationClip* clip) {
        return clip && std::any_of(clip->part_looks.begin(), clip->part_looks.end(),
                                   [&](const assets::ClipPartLook& p) { return p.animation == animation; });
    };
    return names(pose.clip) || (pose.blend < 1.0f && names(pose.previous));
}

// Each animated part's look at the pose's time, as ActorRenderer samples its surface records: on the scene's clock,
// or on the clip's M2 sequence when the clip names the part.
void sample_looks(const Geometry& geometry, const PoseInput& pose, PartLook* looks) {
    for (std::size_t k = 0; k < geometry.parts.size(); ++k) {
        const auto& part = geometry.parts[k];
        auto& look = looks[k];
        look = {};
        if (!part.animation) continue;
        part.animation->sample(pose.global_ms, look.color, look.uv);
        if (pose.clip && pose.clip->source_sequence >= 0 && clip_names_part(pose, part.animation.get())) {
            const auto sequence = static_cast<std::size_t>(pose.clip->source_sequence);
            const auto sequence_ms = assets::clip_source_time_ms(*pose.clip, pose.time, pose.loop);
            const auto from = assets::clip_blend_from(pose.previous, pose.previous_time, pose.previous_loop, pose.blend);
            glm::vec4 color(1.0f);
            glm::mat3 uv(1.0f);
            if (part.animation->sample_in(sequence, sequence_ms, pose.global_ms, from ? &*from : nullptr, color, uv))
                look = {color, uv};
        }
    }
}

// The looks on the part's skinned vertices: the colour and alpha multiply the vertex's, the transform moves its
// texture coordinates (glm::vec2(uv * glm::vec3(u, v, 1)), as actor.frag reads ActorSurface::uv_u / uv_v).
void apply_looks(const Geometry& geometry, const PartLook* looks, rhi::Vertex* out) {
    auto scale = [](std::uint8_t value, float by) {
        return static_cast<std::uint8_t>(std::lround(std::clamp(static_cast<float>(value) * by, 0.0f, 255.0f)));
    };
    for (std::size_t k = 0; k < geometry.parts.size(); ++k) {
        const auto& part = geometry.parts[k];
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

// The same palettes and weights as actor.vert, including the equipment palette after
// the body. Produce disjoint ranges of one vertex upload for the entire crowd.
void skin(Instance& instance, rhi::Vertex* out, bool modern) {
    const auto& geometry = *instance.geometry;
    const auto& mesh = *instance.mesh;
    thread_local std::vector<assets::BonePose> local, previous;
    thread_local std::vector<glm::mat4> bones;
    pose_actor(*instance.model, *instance.pose, local, previous, bones);
    instance.model->skin(bones);
    const assets::CharacterMesh::PoseClock clock{instance.pose->global_ms, instance.camera_view, *instance.matrix};
    if (!mesh.append_skin_bones(bones, &clock)) return;
    for (auto& bone : bones) bone = *instance.matrix * bone;
    const auto key = glm::normalize(glm::vec3(0.4f, 0.3f, 0.85f));
    for (const auto& src : geometry.vertices) {
        const auto& v = mesh.vertices[src.index];
        if (v.bones[0] >= bones.size()) return;
        auto matrix = bones[v.bones[0]] * v.weights[0];
        for (int i = 1; i < 4; ++i) {
            if (v.weights[i] <= 0) continue;
            if (v.bones[i] >= bones.size()) return;
            matrix += bones[v.bones[i]] * v.weights[i];
        }
        const auto p = matrix * glm::vec4(v.position, 1.0f);
        auto color = src.tint;
        glm::vec3 normal(0.0f);
        if (src.lit) {
            normal = glm::mat3(matrix) * v.normal;
            const float len = glm::length(normal);
            normal = len > 1e-6f ? normal / len : glm::vec3(0, 0, 1);
            if (!modern) color *= 0.85f + 0.15f * glm::dot(normal, key);
        }
        const auto rgb = glm::u8vec3(glm::clamp(color + 0.5f, 0.0f, 255.0f));
        const auto alpha = instance.alpha >= 1.0f ? src.alpha :
                           static_cast<std::uint8_t>(std::lround(src.alpha * instance.alpha));
        *out++ = {p.x, p.y, p.z, v.uv.x, v.uv.y, rgb.r, rgb.g, rgb.b, alpha,
                  normal.x, normal.y, normal.z, src.lit ? 1.0f : 0.0f};
    }
    if (instance.looks) {
        sample_looks(geometry, *instance.pose, instance.looks);
        apply_looks(geometry, instance.looks, out - geometry.vertices.size());
    }
    instance.posed = true;
}

} // namespace

struct PortableActors::State {
    Renderer& renderer;
    std::shared_ptr<const Library> library;
    std::shared_ptr<const game::HeightTables> tables;
    ActorModelQueue models;
    PlayerMotion player;
    // The camera's view (set_camera_view): M2 billboards turn to it, an item's own bones and a creature's live ones.
    std::optional<glm::mat4> camera_view;
    float clip = 0;
    const std::unordered_set<std::uint32_t>* hidden_ids = nullptr;
    std::unordered_map<std::uint32_t, Actor> actors;
    std::vector<Instance> visible;
    std::vector<PartLook> looks; // the animated instances' parts this frame (Instance::looks)
    std::vector<rhi::Vertex> vertices;
    rhi::Buffer positions;
    std::size_t count = 0;
    bool ready = true;

    // The final CPU reference can disappear on the loader thread. Retire the corresponding
    // renderer handles here, on the frame thread, after the previous frame was submitted.
    struct Upload {
        std::weak_ptr<void> owner;
        rhi::Buffer indices;
        rhi::Texture texture;
    };
    std::vector<Upload> uploads;
    // Model viewers supply the poses themselves. Keep their texture cache separate from the
    // live world's worker and own only default meshes generated for draws without a mesh.
    struct Viewer {
        struct Pose {
            PoseInput input;
            glm::mat4 matrix;
        };
        Loader loader;
        std::unordered_map<std::uint64_t, std::shared_ptr<Geometry>> shapes;
        std::vector<Pose> poses;
    };
    std::unique_ptr<Viewer> viewer;
    Loader loader;
    core::LatestJobs<std::uint32_t, std::shared_ptr<Geometry>> jobs;

    State(Renderer& r, std::shared_ptr<const Library> lib) : renderer(r), library(std::move(lib)) {}

    ~State() {
        jobs.stop();
        renderer.release(positions);
        for (const auto& upload : uploads) release(upload);
    }

    void release(const Upload& upload) {
        renderer.release(upload.indices);
        renderer.release(upload.texture);
    }

    void upload(const std::shared_ptr<Geometry>& shape) {
        if (shape->handle.id) return;
        for (const auto& part : shape->parts) {
            for (const auto& t : part.frames) {
                if (t->handle.id) continue;
                uploads.push_back({t, {}, {}});
                const auto& pixels = t->pixels;
                uploads.back().texture = t->handle = renderer.material_texture(pixels.width, pixels.height, pixels.mips.front());
                t->pixels = {};
            }
        }
        uploads.push_back({shape, {}, {}});
        uploads.back().indices = shape->handle = renderer.indices(shape->indices);
        std::vector<std::uint32_t>().swap(shape->indices);
    }

    void prepare(const game::WorldState& world, std::uint32_t hidden, const glm::vec3& eye, double seconds,
                 std::uint32_t ms) {
        tables = world.height_tables;
        models.poll();
        auto skip = [&](std::uint32_t id) { return id == hidden || (hidden_ids && hidden_ids->contains(id)); };
        std::erase_if(actors, [&](const auto& entry) {
            if (!skip(entry.first) && world.spawns.contains(entry.first)) return false;
            jobs.cancel(entry.first);
            return true;
        });
        for (auto& [id, result] : jobs.take()) {
            auto& actor = actors.at(id);
            actor.loading = false;
            actor.pending = std::move(result);
            if (!actor.pending) actor.geometry.reset();
        }

        using Clock = std::chrono::steady_clock;
        const auto deadline = Clock::now() + std::chrono::milliseconds(4);
        bool installed = false;
        ready = true;
        const auto* data = library->appearance_data();
        for (const auto& [id, s] : world.spawns) {
            if (skip(id)) continue;
            const float distance = glm::distance(eye, origin(s));
            const auto priority = ActorModelQueue::priority(world, id, false, distance, clip);
            const auto choice = models.lookup_spawn(library, tables, s, true, priority);
            const bool clipped = clip > 0 && distance > clip;
            if (!choice || !choice->model || clipped) {
                if (!choice && !clipped) ready = false;
                if (actors.erase(id)) jobs.cancel(id);
                continue;
            }
            auto [it, added] = actors.try_emplace(id);
            auto& actor = it->second;
            const bool fresh = added || actor.incarnation != s.incarnation ||
                               actor.look.race != s.race || actor.look.gender != s.gender;
            Look look{s.race, s.gender, s.appearance.texture, game::drawn_appearance(s.appearance, s.race)};
            game::resolve_new_armor_filter(look.appearance, data ? data->new_armor_filter() : 0u);
            if (fresh || actor.look != look) {
                if (fresh) actor.geometry.reset();
                actor.pending.reset();
                actor.incarnation = s.incarnation;
                actor.look = look;
                actor.loading = true;
                jobs.submit(id, [this, look, model = choice->model]() -> std::shared_ptr<Geometry> {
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
            if (actor.pending && (!installed || actor.pending->handle.id || Clock::now() < deadline)) {
                upload(actor.pending);
                if (!actor.geometry || actor.geometry->model != actor.pending->model) {
                    actor.animation = Animation{};
                    actor.last_time = seconds;
                }
                actor.geometry = std::move(actor.pending);
                installed = true;
            }
            if (actor.loading || actor.pending) ready = false;
            if (!actor.geometry) continue;
            // Advance even off camera. Picking and a ship's deck query this pose when no GPU work is needed.
            const float dt = static_cast<float>(std::clamp(seconds - actor.last_time, 0.0, 0.25));
            actor.last_time = seconds;
            actor.pose = actor.animation.step(*actor.geometry, s, world, player, dt, ms);
            actor.attachment_bones.clear();
            actor.position = origin(s);
            actor.heading = s.display_valid ? s.display_heading : s.heading;
            actor.matrix = transform(s, *actor.geometry->model, tables.get());
            actor.scale = s.heights.model_scale;
            actor.seated = false;
            actor.radius = actor.geometry->radius * s.heights.model_scale;
        }
        std::erase_if(uploads, [&](const Upload& item) {
            if (!item.owner.expired()) return false;
            release(item);
            return true;
        });
    }

    void seat(Actor& rider, std::uint32_t mount_id) const {
        const auto it = actors.find(mount_id);
        if (it == actors.end() || !it->second.geometry || !it->second.pose.clip) return;
        const auto& mount = it->second;
        const auto& model = *mount.geometry->model;
        const auto& body = *rider.geometry->model;
        const int bone = model.mount_point_bone(body.code);
        if (bone < 0) return;
        thread_local std::vector<assets::BonePose> local, previous;
        thread_local std::vector<glm::mat4> bones;
        pose_actor(model, mount.pose, local, previous, bones);
        if (static_cast<std::size_t>(bone) >= bones.size()) return;
        // Attach to the mount's animated point before inverse bind. Its matrix includes scale.
        rider.matrix = mount.matrix * bones[static_cast<std::size_t>(bone)];
        rider.matrix[3] -= rider.matrix[2] * root_drop(body, tables.get(), 1.0f);
        rider.seated = true;
        rider.radius = rider.geometry->radius * std::max({glm::length(rider.matrix[0]),
            glm::length(rider.matrix[1]), glm::length(rider.matrix[2])});
    }

    void append(std::vector<rhi::Draw>& draws, const glm::mat4& vp, const glm::vec3& eye,
                const game::WorldState& world, std::uint32_t hidden, double seconds, bool modern) {
        renderer.release(std::exchange(positions, {}));
        count = 0;
        if (!library) return;
        const auto ms = static_cast<std::uint64_t>(std::max(seconds, 0.0) * 1000.0);
        prepare(world, hidden, eye, seconds, static_cast<std::uint32_t>(ms));
        const auto frustum = frustum_from(vp);
        visible.clear();
        std::size_t total = 0;
        for (auto& [id, actor] : actors) {
            if (!actor.geometry || !actor.pose.clip) continue;
            const auto& s = world.spawns.at(id);
            const auto& geometry = *actor.geometry;
            if (s.mount_id) seat(actor, s.mount_id);
            // As actor_pose_input: an M2 creature's billboards face the camera from where the actor is placed.
            if (camera_view && !geometry.model->live_bones.empty())
                actor.pose.view = assets::m2_camera_frame(*camera_view, actor.matrix);
            const glm::vec3 center(actor.matrix[3]);
            if (!box_in_frustum(frustum, sphere_box(center, actor.radius))) continue;
            if (total > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()))
                throw std::runtime_error("Actor vertex offset exceeds renderer limit");
            visible.push_back({&geometry, geometry.model.get(), geometry.mesh.get(), &actor.pose,
                               &actor.matrix, id, total, glm::distance(eye, center), 1.0f,
                               camera_view ? &*camera_view : nullptr});
            total += geometry.vertices.size();
        }
        emit(draws, vp, ms, total, modern);
    }

    void append_models(std::vector<rhi::Draw>& draws, const glm::mat4& vp, std::span<const ActorDraw> models_in,
                       double seconds, bool modern) {
        renderer.release(std::exchange(positions, {}));
        count = 0;
        visible.clear();
        if (!library || models_in.empty()) return;
        if (!viewer) viewer = std::make_unique<Viewer>();
        viewer->poses.resize(models_in.size());
        std::size_t total = 0;
        for (std::size_t i = 0; i < models_in.size(); ++i) {
            const auto& draw = models_in[i];
            if (!draw.model || !draw.clip || !(draw.alpha > 0.0f)) continue;
            const auto key = draw.mesh ? draw.mesh->serial.value() : draw.model->serial.value();
            auto [it, added] = viewer->shapes.try_emplace(key);
            auto& shape = it->second;
            if (added) {
                std::shared_ptr<const assets::CharacterMesh> fallback;
                if (!draw.mesh) fallback = std::make_shared<assets::CharacterMesh>(draw.model->default_mesh());
                shape = viewer->loader.build(*library, draw.model, draw.mesh ? draw.mesh : fallback.get());
                if (shape) shape->mesh = std::move(fallback);
            }
            if (!shape) continue;
            upload(shape);
            if (total > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()))
                throw std::runtime_error("Actor vertex offset exceeds renderer limit");
            auto& pose = viewer->poses[i];
            pose.input = actor_pose_input(draw);
            pose.matrix = actor_draw_matrix(draw);
            const auto center = vp * pose.matrix[3];
            visible.push_back({shape.get(), draw.model, draw.mesh ? draw.mesh : shape->mesh.get(),
                               &pose.input, &pose.matrix, i, total, center.w, draw.alpha,
                               draw.camera_view ? &*draw.camera_view : nullptr});
            total += shape->vertices.size();
        }
        emit(draws, vp, static_cast<std::uint64_t>(std::max(seconds, 0.0) * 1000.0), total, modern);
    }

    void emit(std::vector<rhi::Draw>& draws, const glm::mat4& vp, std::uint64_t ms, std::size_t total, bool modern) {
        if (visible.empty()) return;
        vertices.resize(total);
        std::size_t animated = 0;
        for (const auto& instance : visible)
            if (instance.geometry->animated) animated += instance.geometry->parts.size();
        looks.resize(animated);
        animated = 0;
        for (auto& instance : visible) {
            if (!instance.geometry->animated) continue;
            instance.looks = looks.data() + animated;
            animated += instance.geometry->parts.size();
        }
        core::parallel_for(visible.size(), 4, [&](std::size_t begin, std::size_t end) {
            for (auto i = begin; i < end; ++i)
                skin(visible[i], vertices.data() + visible[i].offset, modern);
        });
        positions = renderer.vertices(vertices);

        // Opaque and cutout write depth first. Composite translucent bodies back to front.
        std::sort(visible.begin(), visible.end(), [](const Instance& a, const Instance& b) {
            if (a.distance != b.distance) return a.distance > b.distance;
            return a.order < b.order;
        });
        rhi::Draw draw{};
        draw.vertices = positions;
        if (modern) draw.light[15] = 4.0f;
        std::memcpy(draw.transform, glm::value_ptr(vp), sizeof(draw.transform));
        for (int pass = 0; pass < 3; ++pass) {
            for (const auto& instance : visible) {
                if (!instance.posed) continue;
                if (!pass) ++count;
                const auto& shape = *instance.geometry;
                draw.indices = shape.handle;
                draw.vertex_offset = static_cast<std::int32_t>(instance.offset);
                for (std::size_t k = 0; k < shape.parts.size(); ++k) {
                    const auto& part = shape.parts[k];
                    auto blend = instance.alpha < 1.0f && part.blend != rhi::Blend::Additive
                                     ? rhi::Blend::Alpha : part.blend;
                    if (instance.looks && part.animation) {
                        // As ActorRenderer: an M2 batch faded out is not drawn (CM2Scene::Animate), and an opaque
                        // one fading is drawn blended.
                        const float alpha = instance.looks[k].color.a;
                        if (!(alpha >= kActorSurfaceUnseenAlpha)) continue;
                        if (alpha < kActorSurfaceFadedAlpha && blend != rhi::Blend::Additive) blend = rhi::Blend::Alpha;
                    }
                    const int layer = blend == rhi::Blend::Additive ? 2 : blend == rhi::Blend::Alpha ? 1 : 0;
                    if (pass != layer) continue;
                    draw.blend = blend;
                    draw.first_index = part.first;
                    draw.index_count = part.count;
                    draw.texture = part.frames[texture_frame(ms, part.delay_ms, part.frames.size())]->handle;
                    draws.push_back(draw);
                }
            }
        }
    }
};

PortableActors::PortableActors(Renderer& renderer, std::shared_ptr<const assets::CharacterLibrary> library)
    : state_(std::make_unique<State>(renderer, std::move(library))) {}
PortableActors::~PortableActors() = default;

void PortableActors::set_hidden_spawns(const std::unordered_set<std::uint32_t>* ids) {
    state_->hidden_ids = ids;
}

void PortableActors::set_actor_clip(float distance) { state_->clip = distance; }
void PortableActors::set_camera_view(const glm::mat4& view) { state_->camera_view = view; }
void PortableActors::set_player_motion(const PlayerMotion& motion) { state_->player = motion; }

void PortableActors::poll_models(const std::shared_ptr<const game::HeightTables>& tables) {
    state_->tables = tables;
    state_->models.poll();
}

std::optional<ActorModelQueue::Choice> PortableActors::request_model(const game::Spawn& s, core::JobPriority priority) {
    if (!state_->library) return ActorModelQueue::Choice{};
    return state_->models.lookup_spawn(state_->library, state_->tables, s, true, priority);
}

ActorModelQueue::Choice PortableActors::inspect(const game::Spawn& s) {
    if (!state_->library) return {};
    return *state_->models.lookup_spawn(state_->library, state_->tables, s, false);
}

const assets::CharacterModel* PortableActors::drawn_model(std::uint32_t id) const {
    auto it = state_->actors.find(id);
    if (it == state_->actors.end() || !it->second.geometry || !it->second.pose.clip) return nullptr;
    return it->second.geometry->model.get();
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
    return actor_standing(model, actor.pose.clip, actor.animation.drawn_holding, actor.animation.drawn_pack);
}

bool PortableActors::drawn_playing(std::uint32_t id, std::string_view code, float& time) const {
    const auto* model = drawn_model(id);
    if (!model) return false;
    const auto& actor = state_->actors.at(id);
    return actor_playing(model, actor.pose, actor.animation.drawn_holding, actor.animation.drawn_pack, code, time);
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
    if (!animation.motion.started) return std::nullopt;
    return game::mechanics::is_jump_animation(animation.motion.anim, animation.new_style);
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

void PortableActors::append(std::vector<rhi::Draw>& draws, const glm::mat4& view_proj, const glm::vec3& eye,
                            const game::WorldState& world, std::uint32_t hidden_id, double seconds, bool modern) {
    state_->append(draws, view_proj, eye, world, hidden_id, seconds, modern);
}
void PortableActors::append_models(std::vector<rhi::Draw>& draws, const glm::mat4& view_proj,
                                   std::span<const ActorDraw> models, double seconds, bool modern) {
    state_->append_models(draws, view_proj, models, seconds, modern);
}
bool PortableActors::ready() const { return state_->ready; }
std::size_t PortableActors::instances() const { return state_->count; }
void PortableActors::wait_idle() {
    state_->models.wait_idle();
    state_->jobs.wait_idle();
}

} // namespace hailstone::render
