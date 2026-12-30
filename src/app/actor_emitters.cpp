#include "render/scene_services.h"
#include "app/actor_emitters.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <optional>

#include "assets/character.h"
#include "assets/model_points.h"
#include "assets/object_animation.h"
#include "core/game_dir.h"
#include "core/ini_file.h"
#include "core/log.h"
#include "core/worker_pool.h"
#include "game/breath.h"
#include "game/mechanics/anim_select.h"
#include "render/particle_renderer.h"

namespace hailstone::app {

ActorEmitters::~ActorEmitters() = default;

namespace {
// eqgame's animation table (0xaae3d8): the standing and idle animations.
constexpr std::int32_t kStnd = 31, kIdle = 32;

// The clip an entry's animation (a row of that table) plays: the row's old-style code.
std::string_view triggered_clip(std::int32_t animation) {
    if (animation < 1 || animation > 0xb6 - 0x4f) return {};
    namespace m = game::mechanics;
    return m::old_anim_clip(m::new_to_old_anim(static_cast<std::uint8_t>(0x4f + animation)));
}
} // namespace

ActorEmitters::ActorEmitters(std::vector<assets::EmitterDefinition> definitions, game::HeightTables heights,
                             bool async)
    : particles_(std::move(definitions)), heights_(std::move(heights)), async_(async) {
    add_breath();
}

ActorEmitters::ActorEmitters(const GameDir& game, bool scene)
    : game_(&game), scene_(scene), async_(scene) {
    try {
        if (auto data = game.read("actoremittersnew.edd")) particles_ = game::ParticleSystem(assets::parse_edd(*data));
    } catch (const std::exception& e) {
        log::warn("actor emitters: {}", e.what());
    }
    add_breath();
    const auto& ini = game.client_defaults();
    auto value = [&](std::string_view key) -> std::optional<float> {
        auto v = ini.get("Defaults", key);
        if (!v || v->empty()) return std::nullopt;
        return std::strtof(v->c_str(), nullptr);
    };
    settings_ = game::spell_particle_settings(value("ActorParticleDensity"), value("ActorParticleOpacity"));
    initial_density_ = settings_.density;
    if (auto moddat = game.read("Resources/moddat.ini"))
        heights_ = game::parse_height_tables({}, std::string_view(reinterpret_cast<const char*>(moddat->data()), moddat->size()));
}

ActorEmitters::ActorEmitters(render::VkContext& vk, const GameDir& game, const std::filesystem::path& shader_dir,
                             bool scene)
    : ActorEmitters(game, scene) {
    vk_ = &vk;
    shader_dir_ = shader_dir;
    // The scene's renderer is made now, so the first emitter in the world costs no hitch; an item preview's only when
    // its item has an emitter: each renderer maps its own vertex ring (about 17 MB), and most items have none.
    if (!particles_.empty() && scene) renderer_ = render::make_scene_resource<render::ParticleRenderer>(vk, game, shader_dir, scene);
}

ActorEmitters::ActorEmitters(render::Renderer& renderer, const GameDir& game) : ActorEmitters(game, true) {
    portable_renderer_ = &renderer;
    if (!particles_.empty()) portable_ = std::make_unique<render::PortableParticles>(renderer, game);
}

void ActorEmitters::set_texture_reader(TextureReader reader, bool any_thread) {
    texture_reader_ = std::move(reader);
    texture_reader_any_thread_ = any_thread;
    if (cloud_renderer_) cloud_renderer_->set_texture_reader(texture_reader_, texture_reader_any_thread_);
    // Made again with the new reader at the next prepare; its loader runs on its own thread, so any reader is fine.
    cloud_portable_.reset();
}

std::optional<glm::vec3> ActorEmitters::texture_color(const std::string& name, bool cloud) const {
    if (const auto* portable = cloud ? cloud_portable_.get() : portable_.get()) return portable->texture_color(name);
    const auto* renderer = cloud ? cloud_renderer_.get() : renderer_.get();
    return renderer ? renderer->texture_color(name) : std::nullopt;
}

glm::mat4 ActorEmitters::local_matrix(Live& live, const assets::MeshEmitter& me) {
    if (!me.cloud_animation) return me.local;
    const auto& animation = *me.cloud_animation;
    auto [it, added] = live.cloud_poses.try_emplace(&animation);
    auto& posed = it->second;
    if (added) posed.start = live.elapsed;
    const auto ms = animation.period_ms > 0
                        ? static_cast<std::uint64_t>(std::fmod((live.elapsed - posed.start) * 1000.0, animation.period_ms))
                        : std::uint64_t{0};
    if (posed.ms != ms) {
        animation.pose(ms, posed.motion);
        posed.ms = ms;
    }
    return me.cloud_animation_node < posed.motion.size() ? posed.motion[me.cloud_animation_node] * me.local
                                                         : me.local;
}

std::optional<game::EmitterAttachment> ActorEmitters::attach(std::uint32_t id, std::int32_t i,
                                                             const BoneWorld& bone_world) {
    if (i >= kEffectPointBase) {
        // A level-up effect's emitter: its spell point on the spawn as drawn.
        glm::mat4 m;
        if (!point_matrix(id, i - kEffectPointBase, m)) return std::nullopt;
        game::EmitterAttachment at;
        at.position = glm::vec3(m[3]);
        at.axes = glm::mat3(m);
        return at;
    }
    auto it = live_.find(id);
    if (it == live_.end() || !it->second.mesh || i < 0 ||
        static_cast<std::size_t>(i) >= it->second.mesh->emitters.size())
        return std::nullopt;
    const auto& me = it->second.mesh->emitters[static_cast<std::size_t>(i)];
    glm::mat4 bone;
    if (!bone_world(id, me.bone, bone)) return std::nullopt;
    glm::mat4 m = bone * local_matrix(it->second, me);
    game::EmitterAttachment at;
    at.position = glm::vec3(m[3]);
    at.axes = glm::mat3(m);
    at.alpha = it->second.alpha * it->second.fade.effect(me.head, me.held_item, me.secondary);
    at.particle_scale = me.cloud ? 1.0f : heights_.pes_factor(me.model_code);
    return at;
}

void ActorEmitters::gather_attachments(const BoneWorld& bone_world) {
    // Every attached emitter's place, from the poses as drawn this frame, read here: the actors, the bones and the
    // objects belong to this thread. The step itself runs on a worker over the two systems and this table alone.
    attachments_.clear();
    auto keep = [&](const game::ParticleSystem& system) {
        const auto& definitions = system.definitions();
        for (const auto& e : system.emitters()) {
            if (e.actor == 0 || e.held) continue; // held (out of view): stays where it was, its pose not asked for
            const std::uint64_t key = attachment_key(e.actor, e.point);
            auto [it, inserted] = attachments_.try_emplace(key, std::nullopt);
            if (inserted) it->second = attach(e.actor, e.point, bone_world);
            // Hailstone (not in the original): the floor a falling emitter's particles stop on, looked up on this
            // thread; the worker's particle step only compares against it. Emitters sharing a point share the entry,
            // so fill the floor in for a falling one even when another (not falling) made it.
            if (it->second && it->second->position && !it->second->floor && e.definition < definitions.size() &&
                definitions[e.definition].gravity > 0.0f)
                it->second->floor = floor_at(key, *it->second->position);
        }
    };
    keep(particles_);
    keep(clouds_);
}

game::AttachmentFn ActorEmitters::attachment_lookup() {
    return [this](std::uint32_t id, std::int32_t i) -> std::optional<game::EmitterAttachment> {
        auto it = attachments_.find(attachment_key(id, i));
        return it == attachments_.end() ? std::nullopt : it->second;
    };
}

std::optional<float> ActorEmitters::floor_at(std::uint64_t key, const glm::vec3& p) {
    if (!floor_) return std::nullopt;
    if (auto it = floor_cache_.find(key); it != floor_cache_.end()) {
        const FloorSample& s = it->second;
        const float dx = p.x - s.at.x, dy = p.y - s.at.y;
        if (dx * dx + dy * dy <= kFloorCacheAcross * kFloorCacheAcross && std::abs(p.z - s.at.z) <= kFloorCacheUp)
            return s.z;
    }
    const auto z = floor_(p);
    if (z) {
        if (floor_cache_.size() > kFloorCacheMax) floor_cache_.clear();
        floor_cache_[key] = {p, *z};
    }
    return z;
}

float ActorEmitters::shape_scale(std::int32_t emitter, float radius) const {
    const auto& definitions = particles_.definitions();
    if (radius < 0.0f || emitter <= 0 || static_cast<std::size_t>(emitter) >= definitions.size()) return 1.0f;
    const float authored_radius = definitions[emitter].shape_size.x;
    // Bound particle growth from a server radius so an actor stays within the effect budget.
    constexpr float max_shape_scale = 16.0f;
    return std::isfinite(radius) && std::isfinite(authored_radius) && authored_radius > 0.0f
               ? std::min(radius / authored_radius, max_shape_scale)
               : 1.0f;
}

bool ActorEmitters::start_effect(const Effect& effect) {
    finish();
    if (effect.slot >= assets::kSpellPointNames.size() || !point_world_) return false;
    glm::mat4 point;
    if (!point_world_(effect.actor, static_cast<int>(effect.slot), point)) return false;
    game::SpellEmitterRequest r;
    r.emitter = static_cast<std::int32_t>(effect.effect);
    r.shape_scale = shape_scale(r.emitter, effect.emitter_radius);
    const auto key = next_key_++;
    r.key = key;
    // vf126 gives an actor's emitter 5,000,000 ms like the always-on ones; this one is not persistent, so it ends
    // with the definition's own duration.
    r.duration_ms = game::kActorEmitterDurationMs;
    r.density = settings_.density;
    r.opacity = settings_.opacity;
    r.position = glm::vec3(point[3]);
    if (effect.flag) {
        const float scale = glm::length(glm::vec3(point[0]));
        r.scale = std::isfinite(scale) && scale > 0.0f ? scale : 1.0f;
        // vf126 casts the point 1000 units straight down (0x1013681c) and raises the hit by 0.05 (0x10132e6c).
        if (floor_)
            if (auto z = floor_(r.position); z && r.position.z - *z <= 1000.0f) r.position.z = *z + 0.05f;
    } else {
        r.actor = effect.actor;
        r.bone_point = kEffectPointBase + static_cast<std::int32_t>(effect.slot);
        r.point_only = true;
    }
    r.server_effect = true;
    // create() adds the emitter even when its particles last 0 ms, so whether one was made is told by the list.
    const std::size_t before = particles_.emitters().size();
    particles_.create(r);
    if (particles_.emitters().size() == before) return false; // an effect not in the file, or density 0
    while (effects_.size() >= kMaxEffects) {
        const std::uint32_t oldest = effects_.front().key;
        particles_.stop_keys(std::span(&oldest, 1));
        effects_.erase(effects_.begin());
    }
    effects_.push_back({key, effect.actor});
    return true;
}

void ActorEmitters::prune_effects(const std::function<bool(std::uint32_t id)>& alive) {
    if (effects_.empty() && puffs_.empty()) return;
    finish();
    std::vector<std::uint32_t> gone;
    auto prune = [&](const RunningEffect& e) {
        const bool running = particles_.has(e.key);
        if (!running) return true; // ended on its own
        if (alive && alive(e.actor)) return false;
        gone.push_back(e.key);
        return true;
    };
    std::erase_if(effects_, prune);
    std::erase_if(puffs_, prune);
    std::sort(gone.begin(), gone.end());
    particles_.stop_keys(gone);
}

void ActorEmitters::add_breath() {
    const auto& definitions = particles_.definitions();
    if (const auto mist = game::find_breath_mist(definitions))
        breath_ = particles_.add_definition(game::breath_definition(definitions[*mist]));
}

bool ActorEmitters::point_matrix(std::uint32_t id, int point, glm::mat4& world) const {
    if (point == kBreathPoint) {
        if (breath_mouth_) return breath_mouth_(id, world);
        point = kMouthPoint;
    }
    return point_world_ && point_world_(id, point, world);
}

std::optional<glm::vec3> ActorEmitters::point_position(std::uint32_t id, int point) const {
    glm::mat4 m;
    if (!point_matrix(id, point, m)) return std::nullopt;
    return glm::vec3(m[3]);
}

bool ActorEmitters::start_breath(std::uint32_t actor, float strength) {
    if (!breath_) return false;
    finish();
    glm::mat4 point;
    if (!point_matrix(actor, kBreathPoint, point)) return false;
    game::SpellEmitterRequest r;
    r.emitter = static_cast<std::int32_t>(*breath_);
    const auto key = next_key_++;
    r.key = key;
    r.duration_ms = game::kActorEmitterDurationMs; // the definition's own 0.45 s wins (a negative duration)
    const float k = std::isfinite(strength) ? std::clamp(strength, 0.0f, 2.0f) : 1.0f;
    r.density = settings_.density * k;
    r.opacity = std::min(settings_.opacity * k, 1.0f);
    r.position = glm::vec3(point[3]);
    r.actor = actor;
    r.bone_point = kEffectPointBase + kBreathPoint;
    r.point_only = true;
    r.server_effect = true; // not one of the mesh's emitters: a new mesh leaves it running
    const std::size_t before = particles_.emitters().size();
    particles_.create(r);
    if (particles_.emitters().size() == before) return false; // density 0
    while (puffs_.size() >= kMaxPuffs) {
        const std::uint32_t oldest = puffs_.front().key;
        particles_.stop_keys(std::span(&oldest, 1));
        puffs_.erase(puffs_.begin());
    }
    puffs_.push_back({key, actor});
    return true;
}

void ActorEmitters::replace_mesh(Live& live, const Actor& actor, bool reset_edd) {
    // A hand can move in the list when a helm or the other hand changes. Match its authored entries once
    // each, including the item, attachment bone, local transform, trigger and cloud definition. Never read
    // the old mesh: the owner can already have released it.
    const bool same_spawn = live.incarnation == actor.incarnation;
    auto previous = std::move(live.keys);
    auto hands = std::move(live.hands);
    auto triggered = std::move(live.triggered);
    auto poses = std::move(live.cloud_poses);
    live.keys.assign(actor.mesh->emitters.size(), 0);
    live.hands.clear();
    live.triggered.clear();
    live.cloud_poses.clear();
    if (!same_spawn) live.elapsed = 0.0;
    for (std::size_t i = 0; i < actor.mesh->emitters.size(); ++i) {
        const auto& entry = actor.mesh->emitters[i];
        if (!entry.held_item) continue;
        live.hands.push_back({i, entry});
        if (!same_spawn || (reset_edd && !entry.cloud)) continue;
        auto old = std::find_if(hands.begin(), hands.end(), [&](const Live::Hand& h) { return h.source == entry; });
        if (old == hands.end()) continue;
        old->source.held_item = 0; // consumed, even for duplicate entries
        const auto j = old->index;
        const auto rebind = [&](std::uint32_t key) {
            if (key && i != j) rebound_[key] = static_cast<std::int32_t>(i);
        };
        live.keys[i] = std::exchange(previous[j], 0);
        rebind(live.keys[i]);
        if (auto t = triggered.find(j); t != triggered.end()) {
            rebind(t->second.key);
            live.triggered.emplace(i, t->second);
            triggered.erase(t);
        }
        if (entry.cloud_animation) {
            auto node = poses.extract(entry.cloud_animation.get());
            if (!node.empty()) live.cloud_poses.insert(std::move(node));
        }
    }
    for (auto key : previous)
        if (key) stop_keys_.push_back(key);
    for (const auto& [index, t] : triggered)
        if (t.key) stop_keys_.push_back(t.key);
    live.mesh_serial = actor.mesh->serial.value();
    live.incarnation = actor.incarnation;
}

void ActorEmitters::update(float dt, std::span<const Actor> actors, const BoneWorld& bone_world,
                           const glm::vec3& viewer, const Playing& playing) {
    finish();
    for (auto& [id, live] : live_) live.seen = false;
    // One persistent emitter for a mesh's entry `i` on the actor.
    auto start = [&](const Actor& a, std::size_t i, std::int32_t duration_ms = -1) -> std::optional<std::uint32_t> {
        const auto& me = a.mesh->emitters[i];
        glm::mat4 bone;
        if (!bone_world(a.id, me.bone, bone)) return std::nullopt;
        game::SpellEmitterRequest r;
        r.emitter = static_cast<std::int32_t>(me.emitter.emitter);
        const auto key = next_key_++;
        r.key = key;
        // CActor::vf126 @0x1003a950 creates an actor's emitter for 5,000,000 ms (past 4,000 s the DLL keeps it
        // going), at the actor density and opacity, scale 1; the entry's own +0x58 is not passed. It sets the
        // particle capacity and what a lifetime below 0 lasts; the emitter itself lasts as long as the actor.
        r.duration_ms = duration_ms >= 0 ? duration_ms : game::kActorEmitterDurationMs;
        r.density = settings_.density;
        r.opacity = settings_.opacity;
        r.position = glm::vec3((bone * local_matrix(live_.at(a.id), me))[3]);
        r.actor = a.id;
        r.bone_point = static_cast<std::int32_t>(i);
        r.point_only = true;
        r.persistent = duration_ms < 0;
        if (me.cloud) {
            auto [index, added] = cloud_indexes_.try_emplace(me.cloud.get(), 0);
            if (added) {
                index->second = clouds_.add_definition(*me.cloud);
                cloud_definitions_.push_back(me.cloud);
            }
            r.emitter = static_cast<std::int32_t>(index->second);
            // WLD actor creation (0x100523b0 / 0x1006adc0) takes opacity from descriptor +0x170 and a separate
            // manager density (+0xa8), not ActorParticleDensity (+0xac). The constructor (0x10070230) sets 1;
            // external configuration overrides remain untraced.
            r.duration_ms = game::kFixtureDurationMs;
            r.density = 1.0f;
            r.opacity = me.cloud->scale2;
            clouds_.create(r);
            return key;
        }
        r.shape_scale = shape_scale(r.emitter, a.emitter_radius);
        if (r.shape_scale == 0.0f) return std::nullopt;
        particles_.create(r);
        return key;
    };
    // Whole actors and density changes stop before starting replacements. Redressed actors retire only
    // unmatched keys, so a surviving hand can keep emitting while other entries restart.
    const bool edd_on = settings_.density > 0.0f; // ActorParticleDensity 0 makes no EDD emitter: none is tried
    stop_keys_.clear();
    rebound_.clear();
    stop_actors_.clear();
    stop_cloud_actors_.clear();
    lives_.assign(actors.size(), nullptr);
    for (std::size_t ai = 0; ai < actors.size(); ++ai) {
        const Actor& a = actors[ai];
        if (!a.mesh || a.mesh->emitters.empty()) continue;
        Live& live = live_[a.id];
        lives_[ai] = &live;
        live.seen = true;
        live.alpha = a.alpha;
        live.fade = a.fade;
        live.held = !a.in_view;
        live.mesh = a.mesh; // (the same mesh, or one at the same address: the attachments below read this one)
        const bool changed = live.incarnation != a.incarnation || live.mesh_serial != a.mesh->serial.value();
        if (std::isfinite(dt) && dt > 0.0f) live.elapsed += dt;
        const bool reset_edd = live.restart_edd || live.emitter_radius != a.emitter_radius;
        if (changed || reset_edd) {
            if (changed) replace_mesh(live, a, reset_edd);
            else {
                stop_actors_.push_back(a.id);
                for (std::size_t i = 0; i < live.keys.size(); ++i)
                    if (!a.mesh->emitters[i].cloud) live.keys[i] = 0;
                live.triggered.clear();
            }
            live.emitter_radius = a.emitter_radius;
            live.restart_edd = true;
        }
    }
    for (auto it = live_.begin(); it != live_.end();) {
        if (it->second.seen) {
            ++it;
            continue;
        }
        stop_actors_.push_back(it->first);
        stop_cloud_actors_.push_back(it->first);
        it = live_.erase(it); // (the other entries, and lives_' pointers to them, stay where they are)
    }
    std::sort(stop_actors_.begin(), stop_actors_.end());
    std::sort(stop_cloud_actors_.begin(), stop_cloud_actors_.end());
    particles_.stop_actors(stop_actors_);
    clouds_.stop_actors(stop_cloud_actors_);
    particles_.rebind_points(rebound_);
    clouds_.rebind_points(rebound_);
    for (std::size_t ai = 0; ai < actors.size(); ++ai) {
        if (!lives_[ai]) continue;
        const Actor& a = actors[ai];
        Live& live = *lives_[ai];
        // Keep a hand's keys, particles and emission clocks across camera changes. Body and helm entries
        // disappear immediately in first person. Entering or leaving a standing clip affects only STND/IDLE.
        if (live.restart_edd || live.hands_only != a.hands_only || live.standing != a.standing) {
            for (std::size_t i = 0; i < a.mesh->emitters.size(); ++i) {
                const auto& me = a.mesh->emitters[i];
                const auto& e = me.emitter;
                const bool visible = !a.hands_only || me.held_item;
                const bool standing = e.trigger == 1 && (e.animation == kStnd || e.animation == kIdle);
                const bool active = edd_on && e.variant < 1 && (e.trigger == 0 || (standing && a.standing));
                const bool wanted = visible && (me.cloud || active);
                auto& key = live.keys[i];
                if (wanted && !key) key = start(a, i).value_or(0u);
                if (!wanted && key) {
                    stop_keys_.push_back(key);
                    key = 0;
                }
                if (!visible) {
                    if (auto t = live.triggered.find(i); t != live.triggered.end()) {
                        if (t->second.key) stop_keys_.push_back(t->second.key);
                        live.triggered.erase(t);
                    }
                }
            }
            live.restart_edd = false;
            live.hands_only = a.hands_only;
            live.standing = a.standing;
        }
        // The other animation-started entries: each start (or loop) of the animation starts one after its delay.
        if (playing && edd_on)
            for (std::size_t i = 0; i < a.mesh->emitters.size(); ++i) {
                const auto& e = a.mesh->emitters[i].emitter;
                if (a.mesh->emitters[i].cloud || (a.hands_only && !a.mesh->emitters[i].held_item)) continue;
                if (e.trigger != 1 || e.variant >= 1 || e.animation == kStnd || e.animation == kIdle) continue;
                const std::string_view code = triggered_clip(e.animation);
                if (code.empty()) continue;
                auto& t = live.triggered[i];
                float time = 0.0f;
                const bool on = playing(a.id, code, time);
                if (on && (t.last < 0.0f || time + 1e-4f < t.last)) {
                    t.pending = static_cast<float>(std::max(e.delay_ms, 0)) * 0.001f;
                    t.length = 0.0f;
                }
                if (on) t.length = std::max(t.length, time);
                t.last = on ? time : -1.0f;
                if (t.pending >= 0.0f) {
                    t.pending -= dt;
                    if (t.pending < 0.0f) {
                        if (t.key) stop_keys_.push_back(t.key);
                        t.key = 0;
                        // Hailstone: an actor out of view starts none (a footfall or a swing nobody sees); one
                        // that comes back into view starts them again with its next step or swing.
                        if (live.held) continue;
                        // Emitting for about one play of the animation (a swing, a step), at most the entry's own.
                        std::int32_t ms = e.duration_ms > 0 ? std::min(e.duration_ms, 1500) : 1000;
                        t.key = start(a, i, ms).value_or(0u);
                        log::debug("actor emitters: {} starts entry {} (emitter {}, clip {}): key {}", a.id, i,
                                   e.emitter, code, t.key);
                    }
                }
            }
    }
    // The emitters replaced above, in one pass (their replacements have keys of their own).
    std::sort(stop_keys_.begin(), stop_keys_.end());
    particles_.stop_keys(stop_keys_);
    clouds_.stop_keys(stop_keys_); // both systems allocate from next_key_
    auto held = [this](std::uint32_t id) {
        auto it = live_.find(id);
        return it != live_.end() && it->second.held;
    };
    particles_.set_held(held);
    clouds_.set_held(held);
    particles_.set_viewer(viewer);
    clouds_.set_viewer(viewer);
    if (!async_) {
        gather_attachments(bone_world);
        const auto attachment = attachment_lookup();
        particles_.update(dt, attachment);
        clouds_.update(dt, attachment);
    }
    if (renderer_) renderer_->request_textures(particles_);
    if (cloud_renderer_) cloud_renderer_->request_textures(clouds_);
    if (portable_) portable_->request_textures(particles_);
    if (cloud_portable_) cloud_portable_->request_textures(clouds_);
    if (!async_) prepare();
}

void ActorEmitters::prepare() {
    finish();
    if (renderer_) renderer_->upload_textures();
    else if (!particles_.emitters().empty() && vk_ && game_) {
        renderer_ = render::make_scene_resource<render::ParticleRenderer>(*vk_, *game_, shader_dir_, scene_);
        renderer_->request_textures(particles_);
    }
    if (cloud_renderer_) cloud_renderer_->upload_textures();
    else if (!clouds_.emitters().empty() && vk_ && game_) {
        cloud_renderer_ = render::make_scene_resource<render::ParticleRenderer>(*vk_, *game_, shader_dir_, scene_);
        cloud_renderer_->set_texture_reader(texture_reader_, texture_reader_any_thread_);
        cloud_renderer_->request_textures(clouds_);
    }
    if (portable_) portable_->upload_textures();
    else if (!particles_.emitters().empty() && portable_renderer_ && game_) {
        portable_ = std::make_unique<render::PortableParticles>(*portable_renderer_, *game_);
        portable_->request_textures(particles_);
    }
    if (cloud_portable_) cloud_portable_->upload_textures();
    else if (!clouds_.emitters().empty() && portable_renderer_ && game_) {
        cloud_portable_ = std::make_unique<render::PortableParticles>(*portable_renderer_, *game_, texture_reader_);
        cloud_portable_->request_textures(clouds_);
    }
}

void ActorEmitters::simulate_async(float dt, const BoneWorld& bone_world) {
    finish();
    if (!async_) return;
    gather_attachments(bone_world);
    const auto attachment = attachment_lookup();
    auto step = [this, dt, attachment] {
        particles_.update(dt, attachment);
        clouds_.update(dt, attachment);
    };
    if (core::WorkerPool* pool = core::workers()) step_ = pool->run(step);
    else step();
}

void ActorEmitters::finish() const {
    if (step_.valid()) step_.wait();
}

void ActorEmitters::draw(const render::FrameInfo& frame, const glm::mat4& view_proj, const glm::mat4& view,
                         float glow, const render::SceneLighting* modern) {
    finish();
    if (renderer_) renderer_->draw(frame, view_proj, view, particles_, glow, {}, modern);
    if (cloud_renderer_) cloud_renderer_->draw(frame, view_proj, view, clouds_, glow, {}, modern);
}

bool ActorEmitters::in_view(const glm::mat4& view_proj) const {
    finish();
    return (renderer_ && render::particles_in_view(particles_, view_proj)) ||
           (cloud_renderer_ && render::particles_in_view(clouds_, view_proj));
}

void ActorEmitters::append(std::vector<render::rhi::Draw>& draws, const glm::mat4& view_proj, const glm::mat4& view,
                           bool modern, render::PortableParticleFrame* frame) {
    finish();
    if (portable_) portable_->append(draws, view_proj, view, particles_, modern, {}, frame);
    if (cloud_portable_) cloud_portable_->append(draws, view_proj, view, clouds_, modern, {}, frame);
}

void ActorEmitters::wait_idle() {
    if (portable_) portable_->wait_idle();
    if (cloud_portable_) cloud_portable_->wait_idle();
}

void ActorEmitters::set_density(float density) {
    density = std::clamp(density, 0.0f, 1.0f);
    if (density == settings_.density) return;
    const bool switched = (density > 0.0f) != (settings_.density > 0.0f);
    settings_.density = density;
    if (switched) {
        // Off, or on again: the EDD entries are made again (or not at all) at the next update.
        for (auto& [id, live] : live_) live.restart_edd = true;
        return;
    }
    // The always-on and standing emitters keep their particles and emit at the new density from now on (the
    // effect manager's +0xac setter, ParticleSystem::set_persistent_density); an animation-started one keeps its
    // own until it ends. They were all made again before, which dropped every particle at once.
    finish();
    particles_.set_persistent_density(density);
}

void ActorEmitters::clear() {
    finish();
    particles_.clear();
    clouds_ = game::ParticleSystem({assets::EmitterDefinition{}});
    cloud_indexes_.clear();
    cloud_definitions_.clear();
    effects_.clear();
    puffs_.clear();
    live_.clear();
    floor_cache_.clear();
}

} // namespace hailstone::app
