#include "render/scene_services.h"
#include "app/spell_particles.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>

#include <glm/gtc/matrix_transform.hpp>

#include "assets/character.h"
#include "assets/pfs.h"
#include "assets/wld_particles.h"
#include "core/game_dir.h"
#include "core/ini_file.h"
#include "core/log.h"
#include "game/collision.h"
#include "game/breath.h"
#include "game/coords.h"
#include "game/effect_hooks.h"
#include "game/path_trail.h"
#include "game/spell_projectiles.h"
#include "game/spells.h"
#include "game/missiles.h"
#include "game/targeting.h"
#include "net/game_connection.h"
#include "render/actor_renderer.h"
#include "render/particle_renderer.h"
#include "render/portable_actors.h"

namespace hailstone::app {

SpellParticles::~SpellParticles() = default;

namespace {
// This is a separate named actor role, not one of the ten spell points.
constexpr int kBloodPoint = 10;
constexpr std::uint32_t kMissileActorBit = 0x80000000u; // app/world_objects.h's actor namespace

// The blood cloud's definition and its texture's bytes, the archive itself not kept.
struct BloodSprite {
    assets::EmitterDefinition definition;
    std::string texture; // GameDir::normalize'd
    std::shared_ptr<const std::vector<std::byte>> bytes;
};

std::optional<BloodSprite> read_blood_sprite(const GameDir& game, const std::filesystem::path& path) {
    auto archive = assets::PfsArchive::open(path, assets::PfsArchive::storage_for(game, path), game.shared_file_cache());
    auto wld_bytes = archive.read("gequip.wld");
    if (!wld_bytes) return std::nullopt;
    auto wld = assets::wld::WldFile::parse(*wld_bytes, "gequip.s3d:gequip.wld");
    const auto* sprite = wld.find("I_BLOODSPRITE");
    if (!sprite) return std::nullopt;
    const auto ref = static_cast<assets::wld::Ref>(sprite - wld.fragments().data() + 1);
    auto tex = assets::particle_texture(wld, ref);
    if (!tex || tex->frames != 1) return std::nullopt;
    auto material = tex->material & 0x80000000u ? assets::particle_material_alias(tex->material)
                                               : std::optional(tex->material);
    if (!material || !(*material & 0x1000000u)) return std::nullopt;
    auto bytes = archive.read(tex->file);
    if (!bytes) return std::nullopt;
    BloodSprite out;
    out.definition = game::blood_spurt_definition(tex->file);
    out.definition.additive = (*material >> 20) & 1u;
    out.texture = GameDir::normalize(tex->file);
    out.bytes = std::make_shared<const std::vector<std::byte>>(std::move(*bytes));
    return out;
}

// gequip.s3d's sprite, read again only when the file found is another or has changed: reload_server_files makes
// SpellParticles again for every change of the server's files, and this parses the whole of gequip.wld.
std::optional<BloodSprite> load_blood_sprite(const GameDir& game) {
    struct Cached {
        std::filesystem::path path;
        std::uintmax_t size = 0;
        std::filesystem::file_time_type time{};
        std::optional<BloodSprite> sprite;
    };
    static std::optional<Cached> cache;
    auto path = game.find("gequip.s3d");
    if (!path) return std::nullopt;
    std::error_code size_error, time_error;
    const auto size = std::filesystem::file_size(*path, size_error);
    const auto time = std::filesystem::last_write_time(*path, time_error);
    if (cache && !size_error && !time_error && cache->path == *path && cache->size == size && cache->time == time)
        return cache->sprite;
    std::optional<BloodSprite> sprite;
    try {
        sprite = read_blood_sprite(game, *path);
    } catch (const std::exception& e) {
        log::warn("blood particles: {}", e.what());
    }
    if (!size_error && !time_error) cache = Cached{*path, size, time, sprite};
    return sprite;
}
} // namespace

SpellParticles::SpellParticles(std::vector<assets::EmitterDefinition> definitions,
                               std::vector<assets::SpellEffect> effects, CollisionSource collision)
    : effects_(std::move(effects)), particles_(std::move(definitions)) {
    bind_collision(std::move(collision));
}

SpellParticles::SpellParticles(render::VkContext& vk, const GameDir& game, const std::filesystem::path& shader_dir,
                               CollisionSource collision, bool scene) {
    bind_collision(std::move(collision));
    auto reader = load_effects(game, scene);
    if (particles_.empty()) return;
    renderer_ = render::make_scene_resource<render::ParticleRenderer>(vk, game, shader_dir, scene);
    if (reader) renderer_->set_texture_reader(std::move(reader), true);
}

SpellParticles::SpellParticles(render::Renderer& renderer, const GameDir& game, const std::filesystem::path&,
                               CollisionSource collision) {
    bind_collision(std::move(collision));
    auto reader = load_effects(game, true);
    if (!particles_.empty()) portable_ = std::make_unique<render::PortableParticles>(renderer, game, std::move(reader));
}

render::PortableParticles::TextureReader SpellParticles::load_effects(const GameDir& game, bool scene) {
    try {
        if (auto data = game.read("spellsnew.edd")) particles_ = game::ParticleSystem(assets::parse_edd(*data));
        if (auto data = game.read("spellsnew.eff")) effects_ = assets::parse_spell_effects(*data);
    } catch (const std::exception& e) {
        log::warn("spell particles: {}", e.what());
    }
    const auto& ini = game.client_defaults();
    auto value = [&](std::string_view key) -> std::optional<float> {
        auto v = ini.get("Defaults", key);
        if (!v || v->empty()) return std::nullopt;
        return std::strtof(v->c_str(), nullptr);
    };
    settings_ = game::spell_particle_settings(value("SpellParticleDensity"), value("SpellParticleOpacity"));
    initial_density_ = settings_.density;
    if (auto path = game.find("Resources/SPOffsets.ini")) sp_offsets_.load(*path);
    if (auto moddat = game.read("Resources/moddat.ini"))
        heights_ = game::parse_height_tables({}, std::string_view(reinterpret_cast<const char*>(moddat->data()),
                                                                  moddat->size()));
    spell_points_ = assets::SpellPoints([this](std::string_view section, std::string_view key) {
        std::optional<float> v;
        if (auto text = sp_offsets_.get(section, key)) v = std::strtof(text->c_str(), nullptr);
        return v;
    });
    if (!scene) return {};
    // The original resolves I_BLOODSPRITE from the global equipment resources; without a supported sprite chain
    // there is no blood.
    std::optional<BloodSprite> blood = load_blood_sprite(game);
    if (blood) set_blood_sprite(blood->definition);
    if (particles_.empty()) return {};
    log::info("spell particles: {} emitter definitions, {} effects, density {:.2f}, opacity {:.2f}",
              particles_.definitions().size(), effects_.size(), settings_.density, settings_.opacity);
    // The extensions' readers are safe on the loader thread, as is this immutable blood sprite.
    std::string blood_name = blood ? blood->texture : std::string();
    auto blood_bytes = blood ? blood->bytes : nullptr;
    return [blood_name, blood_bytes](const std::string& wanted) -> std::optional<std::vector<std::byte>> {
        if (game::effect_source_count() != 0)
            if (auto bytes = game::read_extra_effect_texture(wanted)) return bytes;
        if (blood_bytes && GameDir::normalize(wanted) == blood_name) return *blood_bytes;
        return std::nullopt;
    };
}

void SpellParticles::bind_collision(CollisionSource collision) {
    if (!collision) return;
    floor_ = [source = collision](const glm::vec3& p) -> std::optional<float> {
        const auto* mesh = source();
        return mesh ? mesh->floor_below(p, 0.0f) : std::nullopt;
    };
    trail_floor_ = [source = std::move(collision)](const glm::vec3& p) -> std::optional<float> {
        const auto* mesh = source();
        return mesh ? mesh->ground_below(p) : std::nullopt;
    };
}

void SpellParticles::set_blood_sprite(assets::EmitterDefinition definition) {
    if (definition.texture.empty() || blood_definition_) return;
    if (particles_.empty()) particles_.add_definition({}); // definition zero is the sentinel
    blood_definition_ = particles_.add_definition(std::move(definition));
}

std::optional<glm::mat4> SpellParticles::blood_point_world(const render::ActorRenderer* actors,
                                                         std::uint32_t id) const {
    if (blood_point_) return blood_point_(id);
    const auto* model = model_for(actors, id, true);
    if (!model || model->blood_bone < 0) return std::nullopt;
    glm::mat4 point;
    return bone_for(actors, id, model->blood_bone, point) ? std::optional(point) : std::nullopt;
}

void SpellParticles::update_blood(net::GameConnection& conn, const render::ActorRenderer* actors) {
    const auto& spawns = conn.world().spawns;
    for (auto id : conn.take_blood_spurts()) {
        if (!blood_definition_ || !spawns.contains(id)) continue;
        auto point = blood_point_world(actors, id);
        if (!point) continue;
        game::SpellEmitterRequest r;
        r.emitter = static_cast<std::int32_t>(*blood_definition_);
        r.actor = id;
        r.bone_point = kBloodPoint;
        r.point_only = true;
        r.position = glm::vec3((*point)[3]);
        particles_.create(r);
    }
}

void SpellParticles::stop_gone_actors(const net::GameConnection& conn) {
    const auto& spawns = conn.world().spawns;
    auto gone = [&](std::uint32_t id) {
        if (id == 0 || (id & kMissileActorBit) != 0) return false; // no actor, or a missile's (end_missile's)
        auto it = spawns.find(id);
        if (it == spawns.end()) return true;
        auto seen = attached_.find(id);
        return seen != attached_.end() && seen->second != it->second.incarnation;
    };
    gone_.clear();
    for (const auto& e : particles_.emitters())
        if (gone(e.actor)) gone_.push_back(e.actor);
    std::sort(gone_.begin(), gone_.end());
    gone_.erase(std::unique(gone_.begin(), gone_.end()), gone_.end());
    particles_.stop_actors(gone_);
    timers_.drop_spawns(gone);
}

void SpellParticles::note_attached(const net::GameConnection& conn) {
    const auto& spawns = conn.world().spawns;
    attached_.clear();
    auto note = [&](std::uint32_t id) {
        if (id == 0 || (id & kMissileActorBit) != 0) return;
        if (auto it = spawns.find(id); it != spawns.end()) attached_[id] = it->second.incarnation;
    };
    for (const auto& e : particles_.emitters()) note(e.actor);
    timers_.for_each_spawn(note);
}

namespace {

// Local keys of the extensions' effects: 16 a run, from here up (below the path's keys).
constexpr std::uint32_t kExtraKeyBase = 0xffe00000u;
constexpr std::uint32_t kExtraKeysPerRun = 16;
constexpr std::uint32_t kExtraRuns = 4096;

// A pose without its scale: its place and its axes, normalised.
glm::mat4 unscaled(glm::mat4 m) {
    for (int c = 0; c < 3; ++c) {
        const float l = glm::length(glm::vec3(m[c]));
        if (l > 1e-6f) m[c] /= l;
    }
    return m;
}

// Where an extension's missile look is on a projectile at `now`: on the straight line from where it left to where it
// lands, as far along as the projectile's flight (Hailstone's bolt bows in an arc; the reference client's missile flies
// straight), x along that line, z as near up as that allows. A comet already falls straight.
glm::mat4 projectile_frame(const game::Projectile& p, double now) {
    const glm::vec3 from = game::SpellProjectiles::path_point(p, 0.0f);
    const glm::vec3 to = game::SpellProjectiles::path_point(p, 1.0f);
    const float s = p.phase == game::Projectile::Phase::Flying ? game::SpellProjectiles::flight(p, now) : 1.0f;
    const glm::vec3 at = p.style.form == game::ProjectileForm::Bolt ? glm::mix(from, to, s)
                                                                      : game::SpellProjectiles::path_point(p, s);
    glm::vec3 x = to - from;
    if (glm::length(x) < 1e-4f) x = {1, 0, 0};
    x = glm::normalize(x);
    glm::vec3 up(0, 0, 1);
    if (std::abs(glm::dot(x, up)) > 0.999f) up = {0, 1, 0}; // straight down (a comet): any side will do
    const glm::vec3 y = glm::normalize(glm::cross(up, x));
    const glm::vec3 z = glm::cross(x, y);
    glm::mat4 m(1.0f);
    m[0] = glm::vec4(x, 0);
    m[1] = glm::vec4(y, 0);
    m[2] = glm::vec4(z, 0);
    m[3] = glm::vec4(at, 1);
    return m;
}

bool in_flight(const game::Projectile& p) {
    return p.phase == game::Projectile::Phase::Flying || p.phase == game::Projectile::Phase::Holding;
}

} // namespace

void SpellParticles::missile_effect(const net::GameConnection& conn, const game::Missile& missile, int stage,
                                     const render::ActorRenderer* actors) {
    const auto* spell = conn.spell_table().get(missile.packet.spell);
    // Hailstone: an extension's missile stage flies on the missile, in place of its emitters or beside them.
    if (stage == 1 && spell && source_density_for(conn, missile.packet.source_id, 0) > 0.0f) {
        std::vector<ExtraEffect> runs;
        if (const auto replaces = start_missile_extra(conn, missile.packet.spell, runs, true)) {
            for (ExtraEffect& e : runs) {
                e.missile = missile.serial;
                e.world = glm::translate(glm::mat4(1.0f), missile.actor_position);
                if (missile_pose_)
                    if (auto pose = missile_pose_(missile.serial)) e.world = unscaled(*pose);
                extra_.push_back(std::move(e));
            }
            if (*replaces) {
                replaced_missiles_.insert(missile.serial);
                return;
            }
        }
    }
    if (!spell || spell->spell_anim < 1 || static_cast<std::size_t>(spell->spell_anim) >= effects_.size()) return;
    auto caster = stage_actor(conn, missile.packet.source_id, actors);
    game::StageActor at;
    // Without its actor (spell 54's destruction impact, played as the missile goes) the location 2 slots stay at
    // the missile's last place rather than on an actor end_missile removes.
    at.id = missile.has_actor ? kMissileActorBit | missile.serial : 0u;
    at.position = missile.actor_position;
    at.points = 0; // no fabricated eyes, mouth or spell bones on a missile actor
    game::SpellParticleSettings settings = settings_;
    settings.density *= source_density_for(conn, missile.packet.source_id, 0);
    const bool own_pet = game::is_own_pet(conn.world(), missile.packet.source_id);
    for (auto r : game::spawn_stage_emitters(effects_[static_cast<std::size_t>(spell->spell_anim)], stage,
                                             spell->id, caster ? &*caster : nullptr, nullptr, at.position, 0, settings,
                                             false, &at)) {
        r.own_pet = own_pet;
        particles_.create(r);
    }
}

void SpellParticles::end_missile(std::uint32_t serial) {
    particles_.stop_actor(kMissileActorBit | serial);
    for (ExtraEffect& e : extra_)
        if (e.missile == serial && !e.finished) {
            e.run->finish();
            e.finished = true;
        }
    replaced_missiles_.erase(serial);
}

std::optional<bool> SpellParticles::start_missile_extra(const net::GameConnection& conn, std::uint32_t spell,
                                                        std::vector<ExtraEffect>& out, bool with_sound) {
    if (game::effect_source_count() == 0) return std::nullopt;
    const game::SpellData* sp = conn.spell_table().get(spell);
    game::SpellStageRequest request;
    request.spell = spell;
    request.effect = sp && sp->spell_anim >= 1 ? static_cast<std::uint32_t>(sp->spell_anim) : 0;
    request.stage = game::EffectStage::Missile;
    bool replaces = false;
    std::vector<game::StageEffect> runs;
    if (!game::start_extra_spell_effect(request, runs, replaces)) return std::nullopt;
    const std::size_t first = out.size();
    for (game::StageEffect& r : runs) {
        if (!r.run) continue;
        ExtraEffect e;
        e.run = std::move(r.run);
        e.key = kExtraKeyBase + (extra_serial_++ % kExtraRuns) * kExtraKeysPerRun;
        out.push_back(std::move(e));
    }
    if (with_sound && out.size() > first) {
        std::vector<game::StageSound> sounds;
        bool sound_replaces = false;
        if (game::start_extra_spell_sound(request, sounds, sound_replaces) && !sounds.empty())
            out[first].sound = std::move(sounds.front());
    }
    log::debug("spell {}: an extension's missile effects ({}){}", spell, runs.size(),
               replaces ? ", in place of the game's" : "");
    return replaces;
}

std::vector<game::PlacedStageSound> SpellParticles::flying_sounds() const {
    std::vector<game::PlacedStageSound> out;
    for (const ExtraEffect& e : extra_)
        if (e.sound && !e.finished) out.push_back({e.key, *e.sound, glm::vec3(e.world[3])});
    return out;
}

bool SpellParticles::has_missile_look(const net::GameConnection& conn, std::uint32_t spell) {
    std::vector<ExtraEffect> runs;
    const auto replaces = start_missile_extra(conn, spell, runs);
    return replaces && !runs.empty(); // the runs made to see are dropped (their models stay read for the pack)
}

std::vector<std::uint32_t> SpellParticles::update_projectiles(const net::GameConnection& conn,
                                                              const game::SpellProjectiles& projectiles, double now,
                                                              float dt) {
    std::vector<std::uint32_t> hide;
    const auto& list = projectiles.projectiles();
    auto find = [&](std::uint32_t id) -> const game::Projectile* {
        for (const game::Projectile& p : list)
            if (p.id == id) return &p;
        return nullptr;
    };
    // The projectiles gone: forgotten.
    std::erase_if(asked_projectiles_, [&](std::uint32_t id) { return !find(id); });
    for (const game::Projectile& p : list) {
        if (!in_flight(p) || p.hidden || asked_projectiles_.contains(p.id)) continue;
        asked_projectiles_.insert(p.id);
        // One following a server missile is the missile's own (missile_effect).
        if (p.missile != 0) {
            if (replaced_missiles_.contains(p.missile)) hide.push_back(p.id);
            continue;
        }
        // A projectile the server does not throw is there for a look alone: never drawn as Hailstone's bolt.
        const bool own = p.style.server_missile;
        if (source_density_for(conn, p.caster, p.target) <= 0.0f) {
            if (!own) hide.push_back(p.id);
            continue;
        }
        std::vector<ExtraEffect> runs;
        const auto replaces = start_missile_extra(conn, p.spell, runs, true);
        for (ExtraEffect& e : runs) {
            e.projectile = p.id;
            e.world = projectile_frame(p, now);
            extra_.push_back(std::move(e));
        }
        if (!own || (replaces && *replaces)) hide.push_back(p.id);
    }
    for (std::size_t i = 0; i < extra_.size();) {
        ExtraEffect& e = extra_[i];
        if (e.projectile == 0) {
            ++i;
            continue;
        }
        const game::Projectile* p = find(e.projectile);
        if (p && in_flight(*p)) e.world = projectile_frame(*p, now);
        else if (!e.finished) {
            e.run->finish(); // landed, burst or gone
            e.finished = true;
        }
        if (!step_extra(e, dt)) {
            extra_.erase(extra_.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        ++i;
    }
    return hide;
}

const assets::CharacterModel* SpellParticles::model_for(const render::ActorRenderer* actors, std::uint32_t id,
                                                         bool drawn) const {
    if (actors) return drawn ? actors->drawn_model(id) : actors->spawn_model(id);
    return portable_actors_ ? portable_actors_->drawn_model(id) : nullptr;
}

bool SpellParticles::bone_for(const render::ActorRenderer* actors, std::uint32_t id, int bone, glm::mat4& pose) const {
    if (actors) return actors->drawn_bone(id, bone, pose);
    return portable_actors_ && portable_actors_->drawn_bone(id, bone, pose);
}

std::optional<glm::mat4> SpellParticles::point_world(const render::ActorRenderer* actors, std::uint32_t id, int point) {
    const assets::CharacterModel* model = model_for(actors, id, true);
    if (!model || point < 0 || point >= 10) return std::nullopt;
    const assets::SpellPoints::Model& sp = spell_points_.of(*model);
    if (!((sp.mask >> point) & 1u)) return std::nullopt;
    glm::mat4 bone(1.0f);
    if (!bone_for(actors, id, sp.bone[static_cast<std::size_t>(point)], bone)) return std::nullopt;
    return bone * sp.local[static_cast<std::size_t>(point)];
}

std::optional<glm::mat4> SpellParticles::breath_mouth_world(const render::ActorRenderer* actors, std::uint32_t id) {
    constexpr int kMouth = 9;
    const auto point = point_world(actors, id, kMouth);
    if (!point) return std::nullopt;
    const assets::CharacterModel* model = model_for(actors, id, true);
    const auto bone = model ? spell_points_.of(*model).bone[kMouth] : -1;
    if (bone < 0 || static_cast<std::size_t>(bone) >= model->bone_names.size()) return point;
    const std::string& name = model->bone_names[static_cast<std::size_t>(bone)];
    const bool ini_z = name.size() >= 3 && sp_offsets_.get(name.substr(0, 3), "ZOffset").has_value();
    const float drop = game::breath_mouth_drop(name, ini_z);
    return drop == 0.0f ? *point : *point * glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, drop));
}

std::optional<glm::mat4> SpellParticles::preview_point(const render::ActorDraw& draw, int point) {
    if (!draw.model || point < 0 || point >= 10) return std::nullopt;
    const auto& points = spell_points_.of(*draw.model);
    const auto n = static_cast<std::size_t>(point);
    if (((points.mask >> n) & 1u) == 0) return std::nullopt;
    glm::mat4 bone(1.0f);
    if (!render::ActorRenderer::bone_world(draw, points.bone[n], bone)) return std::nullopt;
    return bone * points.local[n];
}

void SpellParticles::play_preview(std::uint32_t effect, const render::ActorDraw& draw, float height) {
    if (!draw.model || particles_.empty() || effect == 0 || effect >= effects_.size()) return;
    game::StageActor actor;
    actor.id = 1;
    actor.position = draw.position;
    actor.height = height;
    actor.points = spell_points_.of(*draw.model).mask;
    actor.particle_scale = particle_scale(*draw.model);
    if (const auto chest = preview_point(draw, 1)) actor.chest = glm::vec3((*chest)[3]);
    for (const auto& request : game::spawn_stage_emitters(effects_[effect], 2, effect, &actor, &actor,
                                                          actor.position, 0, settings_))
        particles_.create(request);
}

void SpellParticles::step_preview(const render::ActorDraw& draw, float dt) {
    if (!draw.model) return;
    particles_.update(dt, [&](std::uint32_t id, std::int32_t point) -> std::optional<game::EmitterAttachment> {
        if (id != 1) return std::nullopt;
        game::EmitterAttachment attachment;
        attachment.actor_scale = draw.scale;
        attachment.particle_scale = particle_scale(*draw.model);
        if (const auto transform = preview_point(draw, point)) {
            attachment.position = glm::vec3((*transform)[3]);
            attachment.axes = glm::mat3(*transform);
        } else {
            attachment.position = draw.position;
        }
        return attachment;
    });
    request_textures();
    prepare();
}

void SpellParticles::update(net::GameConnection& conn, std::span<const net::SpellEffectCue> cues,
                            std::span<const net::EffectPacketCue> effect_packets, const render::ActorRenderer* actors,
                            float dt) {
    clock_ += dt;
    // Before anything is played this frame: what is made now hangs from the spawns as they are.
    stop_gone_actors(conn);
    update_blood(conn, actors);
    for (const auto& cue : cues) {
        if (cue.spawn_visual_incarnation) {
            const auto at = conn.world().spawns.find(cue.target);
            if (at == conn.world().spawns.end() || at->second.incarnation != cue.spawn_visual_incarnation) continue;
        }
        Held h{clock_ + cue.delay, cue.stage, cue.caster, cue.target, cue.spell, cue.source, cue.duration_ms};
        if (cue.delay > 0.0) held_.push_back(h);
        else play(conn, h, actors);
    }
    const auto now_ms = static_cast<std::uint64_t>(clock_ * 1000.0);
    using Kind = net::EffectPacketCue::Kind;
    for (const auto& e : effect_packets) {
        log::debug("effect packet {}: effect {} caster {} target {} ({} / {} / {} ms, full {})", static_cast<int>(e.kind),
                  e.effect, e.caster, e.target, e.stage1_ms, e.stage1_length_ms, e.stage2_length_ms, e.full);
        switch (e.kind) {
        case Kind::Add:
            timers_.add(e.caster, e.target, e.effect, e.stage1_ms, e.stage1_length_ms, e.stage2_length_ms, e.full,
                        now_ms);
            break;
        case Kind::Remove:
            // SpellEffectTimers_Remove: the emitters stop only when an entry was dropped. A nimbus (EQEmu sends
            // it as an OP_SpellEffect add) outlives its entry, so its removal is OP_RemoveNimbusEffect's.
            if (timers_.remove(e.caster, e.target, e.effect)) {
                particles_.stop(game::EmitterKey::spell(e.caster, e.effect));
                if (e.target != 0xffffffffu) particles_.stop(game::EmitterKey::spell(e.target, e.effect));
            }
            break;
        case Kind::AddNimbus:
            // Handle_OP_AddNimbusEffect @0x4bce70: the impact stage, the spawn as caster and target, duration 0.
            play_effect(conn, {e.caster, e.caster, e.effect, 2, 0, false}, actors);
            break;
        case Kind::RemoveNimbus:
            // Handle_OP_RemoveNimbusEffect @0x4b7a10.
            particles_.stop(game::EmitterKey::spell(e.caster, e.effect));
            break;
        }
    }
    timers_.update(now_ms);
    for (const auto& play : timers_.take()) play_effect(conn, play, actors);
    for (std::size_t i = 0; i < held_.size();) {
        if (held_[i].at > clock_) {
            ++i;
            continue;
        }
        Held h = held_[i];
        held_.erase(held_.begin() + static_cast<std::ptrdiff_t>(i));
        play(conn, h, actors);
    }
    update_path(conn);
    update_states(conn);
    update_extra(conn, actors, dt);
    const auto& world = conn.world();
    auto position = [&](std::uint32_t id) -> std::optional<glm::vec3> {
        auto it = world.spawns.find(id);
        if (it == world.spawns.end()) return std::nullopt;
        const auto& s = it->second;
        return s.display_valid ? s.display_position : s.position;
    };
    particles_.update(dt, [&](std::uint32_t id, std::int32_t pt) -> std::optional<game::EmitterAttachment> {
        if ((id & kMissileActorBit) != 0) {
            auto pose = missile_pose_ ? missile_pose_(id & ~kMissileActorBit) : std::nullopt;
            if (!pose) return std::nullopt;
            game::EmitterAttachment a;
            a.position = glm::vec3((*pose)[3]);
            a.actor_axes = glm::mat3(*pose);
            a.actor_scale = glm::length((*pose)[0]);
            return a;
        }
        auto it = world.spawns.find(id);
        if (it == world.spawns.end()) return std::nullopt;
        game::EmitterAttachment a;
        // The actor's root GetScaleFactor (its model scale) and GetParticleScaleFactor (moddat.ini PESFactor).
        if (it->second.heights.model_scale > 0.0f) a.actor_scale = it->second.heights.model_scale;
        if (actors || portable_actors_) {
            if (const assets::CharacterModel* model = model_for(actors, id, false)) a.particle_scale = particle_scale(*model);
            if (pt >= 0 && pt < kBloodPoint)
                if (auto m = point_world(actors, id, pt)) {
                    a.position = glm::vec3((*m)[3]);
                    a.axes = glm::mat3(*m);
                }
            glm::mat4 t;
            if (actors ? actors->drawn_transform(id, t) : portable_actors_->drawn_transform(id, t)) {
                a.actor_axes = glm::mat3(t);
                if (actors) a.alpha = actors->drawn_alpha(id);
            }
        }
        if (pt == kBloodPoint)
            if (auto m = blood_point_world(actors, id)) {
                a.position = glm::vec3((*m)[3]);
                a.axes = glm::mat3(*m);
            }
        // A point the model turned out not to have (asked for before it loaded): point 0, as the slot's own fallback
        // would have chosen. Without its model drawn, a pointed emitter keeps to the spawn's place.
        if (pt > 0 && pt < kBloodPoint && !a.position && (actors || portable_actors_))
            if (auto m = point_world(actors, id, 0)) {
                a.position = glm::vec3((*m)[3]);
                a.axes = glm::mat3(*m);
            }
        if (pt >= 0 && pt < kBloodPoint && !a.position) a.position = position(id);
        return a;
    });
    note_attached(conn);
}

float SpellParticles::particle_scale(const assets::CharacterModel& model) const {
    return heights_.pes_factor(model.code);
}

namespace {
// Local keys of the path's emitters.
constexpr std::uint32_t kPathLineKey = 0xfff00000u;
constexpr std::uint32_t kPathFinishKey = 0xfff00001u;
constexpr std::uint32_t kGuideLineKey = 0xfff00002u;
} // namespace

void SpellParticles::draw_trail(std::uint32_t key, std::span<const glm::vec3> line, float far, bool direction_only) {
    game::TrailStyle st;
    st.far_end = far;
    st.far_start = far * 0.7f;
    if (!direction_only && find_trail_style_ == game::FindTrailStyle::Navigation) {
        if (!navigation_definition_) {
            assets::EmitterDefinition d;
            d.name = "FindNavigationLine";
            d.no_zwrite = 1;
            d.billboard = game::kWorldBasisBillboard;
            d.frames = 1;
            navigation_definition_ = particles_.add_definition(std::move(d));
        }
        std::vector<game::Particle>& quads = trail_quads_;
        quads.clear();
        const auto ribbon = game::build_navigation_trail(line, st, clock_, trail_floor_);
        for (const auto& piece : ribbon) {
            game::Particle q;
            q.position = piece.position;
            q.axes[0] = piece.across;
            q.axes[1] = piece.forward;
            q.width = piece.width;
            q.height = piece.length;
            q.color = glm::vec4(piece.color, piece.alpha);
            quads.push_back(q);
        }
        if (quads.empty()) particles_.stop(key);
        else particles_.set_still(key, *navigation_definition_, std::span<const game::Particle>(quads));
        return;
    }
    if (!path_definition_) {
        // Solid, thin segments: their width faces the camera while their endpoints follow the hovering strands.
        assets::EmitterDefinition d;
        d.name = "FindRainbowStrands";
        d.additive = 1;
        d.no_zwrite = 1;
        d.billboard = game::kTrailStrandBillboard;
        d.frames = 1;
        path_definition_ = particles_.add_definition(std::move(d));
    }
    std::vector<game::Particle>& quads = trail_quads_;
    quads.clear();
    if (direction_only) {
        const glm::vec3 delta = line.size() == 2 ? line.back() - line.front() : glm::vec3(0.0f);
        const float distance = glm::length(delta);
        if (distance > 0.0f && std::isfinite(distance)) {
            // Dashes point to the actor even where the ground trail cannot be drawn.
            const glm::vec3 tangent = delta / distance;
            const float end = std::min(distance, far);
            for (float at = 0.0f; at < end; at += 4.0f) {
                game::Particle dash;
                dash.height = std::min(2.0f, end - at);
                dash.position = line.front() + (at + dash.height * 0.5f) * tangent + glm::vec3(0, 0, 1.0f);
                dash.axes[1] = tangent;
                dash.width = 0.28f;
                dash.color = glm::vec4(1.0f, 0.65f, 0.20f, 0.85f * glm::clamp((far - at) / (far * 0.3f), 0.0f, 1.0f));
                dash.lifetime = 1.0f;
                quads.push_back(dash);
            }
        }
        if (quads.empty()) particles_.stop(key);
        else particles_.set_still(key, *path_definition_, std::span<const game::Particle>(quads));
        return;
    }
    const auto trail = game::build_rainbow_strands(line, st, clock_, trail_floor_);
    for (const auto& t : trail) {
        game::Particle q;
        q.position = t.position;
        q.axes[0] = t.across;
        q.axes[1] = t.forward;
        q.width = t.width;
        q.height = t.length;
        q.color = glm::vec4(t.color, t.alpha);
        q.lifetime = 1.0f;
        quads.push_back(q);
    }
    if (quads.empty()) particles_.stop(key);
    else particles_.set_still(key, *path_definition_, std::span<const game::Particle>(quads));
}

void SpellParticles::update_path(net::GameConnection& conn) {
    if (!paths_visible_) {
        particles_.stop(kPathLineKey);
        particles_.stop(kGuideLineKey);
        particles_.stop(kPathFinishKey);
        (void)conn.take_path_finish(); // a hidden arrival must not play its old completion effect on reveal
        return;
    }
    if (particles_.empty()) return;
    const game::PlayerPath& path = conn.player_path();
    const game::PathSettings& ps = path.settings();
    // Both styles follow PlayerPath's route and fade at Path.ini's range. This client's look replaces the original
    // textured tube (ThickLineSystem with Path.ini's Texture and ShapeSet).
    {
        std::vector<glm::vec3>& line = trail_line_;
        line.clear();
        if (path.active()) {
            const auto& pts = path.points(); // the destination first: the trail runs from the player
            line.assign(pts.rbegin(), pts.rend());
            // PlayerPath stores its grounded points at FloorOffset * AvatarHeight, rather than at the feet.
            // Undo that presentation offset before following terrain; large races can be more than six above it.
            if (const auto* me = conn.world().player(); me && !me->gm)
                for (auto& p : line) p.z -= path.floor_offset();
        }
        draw_trail(kPathLineKey, line, std::max(ps.fade_end, 40.0f));
    }
    // The Find window's guide path (app/guide_path.h): the same selected style.
    draw_trail(kGuideLineKey, guide_line_, 170.0f, guide_direction_only_);
    // The selected trail replaces Path.ini's travelling clouds: those follow elevated, sine-displaced points and
    // would obscure the strands or float above the ground. PlayerPath's timing, sounds and route stay unchanged.
    // PlayerPath_OnDestinationReached: the FinishEmitterN at the destination for their LifeSpan.
    if (auto at = conn.take_path_finish(); at && trail_floor_) {
        auto ground = trail_floor_(*at + glm::vec3(0, 0, 0.5f));
        if (!ground || !std::isfinite(*ground) || *ground > at->z + 0.5f || *ground < at->z - 6.0f) return;
        for (const auto& es : ps.finish_emitters) {
            if (es.definition < 1) continue;
            game::SpellEmitterRequest r;
            r.emitter = es.definition;
            r.key = kPathFinishKey;
            r.duration_ms = es.life_span;
            r.density = es.density * settings_.density;
            r.opacity = es.opacity * settings_.opacity;
            r.position = {at->x, at->y, *ground + 0.35f};
            particles_.create(r);
        }
    }
}

std::optional<game::StageActor> SpellParticles::stage_actor(const net::GameConnection& conn, std::uint32_t id,
                                                            const render::ActorRenderer* actors) {
    const auto& world = conn.world();
    auto it = world.spawns.find(id);
    if (it == world.spawns.end()) return std::nullopt;
    const auto& s = it->second;
    game::StageActor a;
    a.id = id;
    a.position = s.display_valid ? s.display_position : s.position;
    a.level = s.level > 0 ? s.level : 1;
    a.height = s.heights.height; // Height (+0x13c): the size, or racedata's default
    // The points are the model's, drawn or not: a spawn not drawn this frame (the player in first person, one out of
    // view) still has them in the original, and an emitter made without a point would stay where it was made.
    a.model_known = false;
    if (const assets::CharacterModel* model = model_for(actors, id, false)) {
        a.model_known = true;
        a.points = spell_points_.of(*model).mask;
        if (auto chest = point_world(actors, id, 1)) a.chest = glm::vec3((*chest)[3]);
        a.particle_scale = particle_scale(*model);
    }
    if (floor_) {
        // Attach 12's z: GetPlayerFloorHeight at the chest's x and y (the spawn's without a chest), from 0.1 above
        // the spawn.
        const glm::vec3 at = a.points & 2u ? glm::vec3(a.chest.x, a.chest.y, a.position.z) : a.position;
        a.floor = floor_(at + glm::vec3(0.0f, 0.0f, 0.1f));
    }
    return a;
}

float SpellParticles::source_density_for(const net::GameConnection& conn, std::uint32_t cast_by,
                                         std::uint32_t struck) const {
    const auto& world = conn.world();
    auto is_npc = [&](std::uint32_t id) -> std::optional<bool> {
        auto it = world.spawns.find(id);
        if (id == 0 || it == world.spawns.end()) return std::nullopt;
        return it->second.is_npc;
    };
    return source_density(game::spell_fx_source(cast_by, struck, world.player_id, is_npc(cast_by), is_npc(struck)));
}

void SpellParticles::play(net::GameConnection& conn, const Held& cue, const render::ActorRenderer* actors) {
    if (particles_.empty()) return;
    const game::SpellData* sp = conn.spell_table().get(cue.spell);
    // An extension may give a spell the client's spell file lacks, or an effect number past the game's, a look.
    const std::uint32_t effect = sp && sp->spell_anim >= 1 ? static_cast<std::uint32_t>(sp->spell_anim) : 0;
    if (game::effect_source_count() == 0 && (effect == 0 || effect >= effects_.size())) return;
    // Hailstone: the Options window's density for whose spell it is (the impact stage's caster is the cue's source).
    const std::uint32_t cast_by = cue.stage == 2 ? cue.source : cue.caster;
    game::SpellParticleSettings settings = settings_;
    settings.density *= source_density_for(conn, cast_by, cue.target != 0 ? cue.target : cue.caster);
    if (settings.density <= 0.0f) return;
    // The impact stage's caster is the packet's source: EQPlayer::TriggerSpellEffect (@0x593eb0) passes it to
    // DoSpellEffect as the caster, the struck spawn as the target. With a source of 0 or one not in the zone
    // DoSpellEffect (@0x522500) plays nothing: no caster, no stage.
    auto caster = stage_actor(conn, cast_by, actors);
    if (!caster && cue.stage == 2) return;
    auto target = stage_actor(conn, cue.target, actors);
    // An extension's effects for this stage (game/effect_hooks.h): on the struck spawn at impact, else the caster.
    if (start_extra(conn, cue.spell, effect, cue.stage, caster ? caster->id : 0, target ? target->id : 0)) return;
    if (effect == 0 || effect >= effects_.size()) return;
    glm::vec3 point = caster ? caster->position : target ? target->position : glm::vec3(0.0f);
    std::int32_t longest = 0;
    const bool own_pet = game::is_own_pet(conn.world(), cast_by);
    for (auto r : game::spawn_stage_emitters(effects_[static_cast<std::size_t>(sp->spell_anim)], cue.stage, cue.spell,
                                             caster ? &*caster : nullptr, target ? &*target : nullptr, point,
                                             cue.duration_ms, settings)) {
        r.own_pet = own_pet;
        longest = std::max(longest, particles_.create(r));
    }
    log::debug("spell {} stage {}: effect {} ({} ms)", cue.spell, cue.stage, sp->spell_anim, longest);
}

void SpellParticles::play_effect(net::GameConnection& conn, const game::SpellEffectStagePlay& play,
                                 const render::ActorRenderer* actors) {
    // SpellEffectTimers_PlayStage / Handle_OP_AddNimbusEffect: an effect in 1..count-1 on a caster that exists, at
    // the caster's position; the target may be missing.
    if (particles_.empty() || play.effect < 1) return;
    auto caster = stage_actor(conn, play.caster, actors);
    if (!caster) return;
    auto target = stage_actor(conn, play.target, actors);
    // Hailstone: an extension's effects come first, so an effect number past the game's may have one.
    if (start_extra(conn, 0, play.effect, play.stage, caster->id, target ? target->id : 0)) return;
    if (play.effect >= effects_.size()) return;
    // The packet's flag puts the emitters at density and opacity 1 (SpawnStageEmitters' `full`), past
    // SpellParticleDensity. Hailstone: the Options window's per-source density still scales them, and Off hides them.
    game::SpellParticleSettings settings = settings_;
    const float source = source_density_for(conn, play.caster, play.target != 0 ? play.target : play.caster);
    if (play.full) settings = {source, 1.0f};
    else settings.density *= source;
    if (settings.density <= 0.0f) return;
    std::int32_t longest = 0;
    const bool own_pet = game::is_own_pet(conn.world(), play.caster);
    for (auto r : game::spawn_stage_emitters(effects_[play.effect], play.stage, play.effect, &*caster,
                                             target ? &*target : nullptr, caster->position, play.duration_ms, settings)) {
        r.own_pet = own_pet;
        longest = std::max(longest, particles_.create(r));
    }
    log::debug("effect {} stage {} on {}: {} ms", play.effect, play.stage, play.caster, longest);
}

bool SpellParticles::start_extra(const net::GameConnection& conn, std::uint32_t spell, std::uint32_t effect,
                                 int stage, std::uint32_t caster, std::uint32_t target) {
    if (stage != 0 && stage != 2) return false;
    if (game::effect_source_count() == 0) return false;
    const std::uint32_t struck = stage == 2 && target != 0 ? target : caster;
    if (struck == 0) return false;
    game::SpellStageRequest request;
    request.spell = spell;
    request.effect = effect;
    request.stage = stage == 2 ? game::EffectStage::Impact : game::EffectStage::Cast;
    bool replaces = false;
    std::vector<game::StageEffect> runs;
    if (!game::start_extra_spell_effect(request, runs, replaces)) return false;
    const auto& spawns = conn.world().spawns;
    for (game::StageEffect& r : runs) {
        const std::uint32_t actor = r.on_caster || stage == 0 ? caster : struck;
        if (actor == 0 || !r.run) continue;
        ExtraEffect e;
        e.run = std::move(r.run);
        e.actor = actor;
        e.key = kExtraKeyBase + (extra_serial_++ % kExtraRuns) * kExtraKeysPerRun;
        if (auto it = spawns.find(actor); it != spawns.end()) {
            const auto& s = it->second;
            e.world = glm::rotate(glm::translate(glm::mat4(1.0f), s.display_valid ? s.display_position : s.position),
                                  game::heading_to_yaw(s.heading), glm::vec3(0, 0, 1));
        }
        extra_.push_back(std::move(e));
    }
    log::debug("spell {} effect {} stage {}: an extension's effects ({}){}", spell, effect, stage, runs.size(),
               replaces ? ", in place of the game's" : "");
    return replaces;
}

void SpellParticles::stop_extra(ExtraEffect& e, std::size_t from_layer) {
    game::EffectStills::stop(particles_, e.key, from_layer, e.layers);
    e.layers = std::min(e.layers, from_layer);
}

void SpellParticles::update_extra(const net::GameConnection& conn, const render::ActorRenderer* actors, float dt) {
    const auto& spawns = conn.world().spawns;
    for (std::size_t i = 0; i < extra_.size();) {
        ExtraEffect& e = extra_[i];
        if (e.projectile != 0) { // update_projectiles moves it
            ++i;
            continue;
        }
        if (e.missile != 0) {
            std::optional<glm::mat4> pose = missile_pose_ && !e.finished ? missile_pose_(e.missile) : std::nullopt;
            if (pose) e.world = unscaled(*pose);
            else if (!e.finished) {
                e.run->finish();
                e.finished = true;
            }
            if (!step_extra(e, dt)) {
                extra_.erase(extra_.begin() + static_cast<std::ptrdiff_t>(i));
                continue;
            }
            ++i;
            continue;
        }
        game::EffectPoints points{};
        if (auto it = spawns.find(e.actor); it != spawns.end()) {
            const auto& s = it->second;
            e.world = glm::rotate(glm::translate(glm::mat4(1.0f), s.display_valid ? s.display_position : s.position),
                                  game::heading_to_yaw(s.heading), glm::vec3(0, 0, 1));
            if (actors || portable_actors_)
                for (std::size_t p = 0; p < points.size(); ++p)
                    if (auto m = point_world(actors, e.actor, static_cast<int>(p))) points[p] = glm::vec3((*m)[3]);
        }
        e.run->set_points(points);
        if (!step_extra(e, dt)) {
            extra_.erase(extra_.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        ++i;
    }
}

void SpellParticles::update_states(const net::GameConnection& conn) {
    if (game::effect_source_count() == 0) return;
    // The buffs the client knows: the player's own, its focused pet's, and its target's (OP_TargetBuffs); of those,
    // the player's own casts (by its id, as OP_Buff gives it, or its name, as the buff windows do), and on the player
    // any detrimental spell, whoever cast it (a mob's debuff on you). Another's buff, or another's debuff on another
    // spawn, shows none. A spawn's buff is (spawn, spell); the same spell twice on one spawn is one look.
    const auto& world = conn.world();
    const game::SpellState& spells = conn.spell_state();
    const std::string& my_name = conn.character_name();
    auto mine = [&](const game::BuffSlot& b) { return game::buff_is_mine(b, world.player_id, my_name); };
    std::set<std::pair<std::uint32_t, std::uint32_t>> want;
    // The Options window's density for the player's spells on that spawn: none at 0.
    auto debuff = [&](const game::BuffSlot& b) {
        const game::SpellData* sp = conn.spell_table().get(b.spell);
        return sp && !sp->beneficial();
    };
    auto add = [&](std::uint32_t spawn, const game::BuffSlot& b) {
        if (spawn == 0 || b.empty() || !world.spawns.contains(spawn)) return;
        if (!mine(b) && !(spawn == world.player_id && debuff(b))) return;
        if (source_density_for(conn, world.player_id, spawn) <= 0.0f) return;
        want.insert({spawn, b.spell});
    };
    for (const game::BuffSlot& b : spells.buffs) add(world.player_id, b);
    for (const auto& [slot, b] : spells.target_buffs) add(spells.target_buffs_entity, b);
    for (const auto& [slot, b] : conn.pet_buffs()) add(conn.pets().focused, b);
    // Gone (faded, or no longer known: the target changed): their looks finish.
    for (ExtraEffect& e : extra_)
        if (e.state_spell != 0 && !e.finished && !want.contains({e.actor, e.state_spell})) {
            e.run->finish();
            e.finished = true;
        }
    std::erase_if(states_, [&](const auto& s) { return !want.contains(s); });
    for (const auto& [spawn, spell] : want) {
        if (!states_.insert({spawn, spell}).second) continue; // already asked
        const game::SpellData* sp = conn.spell_table().get(spell);
        game::SpellStageRequest request;
        request.spell = spell;
        request.effect = sp && sp->spell_anim >= 1 ? static_cast<std::uint32_t>(sp->spell_anim) : 0;
        request.stage = game::EffectStage::State;
        bool replaces = false;
        std::vector<game::StageEffect> runs;
        if (!game::start_extra_spell_effect(request, runs, replaces)) continue;
        const auto it = world.spawns.find(spawn);
        for (game::StageEffect& r : runs) {
            if (!r.run) continue;
            ExtraEffect e;
            e.run = std::move(r.run);
            e.actor = spawn;
            e.state_spell = spell;
            e.key = kExtraKeyBase + (extra_serial_++ % kExtraRuns) * kExtraKeysPerRun;
            const auto& s = it->second;
            e.world = glm::rotate(glm::translate(glm::mat4(1.0f), s.display_valid ? s.display_position : s.position),
                                  game::heading_to_yaw(s.heading), glm::vec3(0, 0, 1));
            extra_.push_back(std::move(e));
        }
        log::debug("spell {} on {}: an extension's state look ({})", spell, spawn, runs.size());
    }
}

bool SpellParticles::step_extra(ExtraEffect& e, float dt) {
    if (view_) e.run->set_view(*view_);
    if (!e.run->update(dt, e.world)) {
        stop_extra(e);
        return false;
    }
    extra_layers_.clear();
    e.run->layers(extra_layers_);
    e.layers = extra_stills_.show(particles_, e.key, extra_layers_, e.layers, kExtraKeysPerRun);
    return true;
}

void SpellParticles::prepare() {
    if (renderer_) renderer_->upload_textures();
    if (portable_) portable_->upload_textures();
}

void SpellParticles::request_textures() {
    if (renderer_) renderer_->request_textures(particles_);
    if (portable_) portable_->request_textures(particles_);
}

void SpellParticles::draw(const render::FrameInfo& frame, const glm::mat4& view_proj, const glm::mat4& view,
                          float glow, const render::SceneLighting* modern) {
    if (renderer_) {
        render::SpellFill fill = spell_fill_;
        fill.seconds = clock_;
        renderer_->draw(frame, view_proj, view, particles_, glow, {}, modern, false, fill);
    }
}

bool SpellParticles::in_view(const glm::mat4& view_proj) const {
    return renderer_ && render::particles_in_view(particles_, view_proj);
}

void SpellParticles::update_viewer(int effect, const glm::vec3& position, double seconds, float dt) {
    if (effect <= 0 || particles_.empty() || static_cast<std::size_t>(effect) >= effects_.size()) return;
    if (seconds >= viewer_next_) {
        viewer_next_ = seconds + 4.0;
        const game::StageActor at{1, position, 100, 6.0f};
        const auto& fx = effects_[static_cast<std::size_t>(effect)];
        for (int stage : {0, 2})
            for (const auto& request : game::spawn_stage_emitters(fx, stage, 1, &at, &at, position, 3000, settings_))
                particles_.create(request);
        log::info("spell effect {} ({}): {} emitters", effect, fx.name, particles_.emitters().size());
    }
    particles_.update(dt, {});
    prepare();
    request_textures();
}

void SpellParticles::append(std::vector<render::rhi::Draw>& draws, const glm::mat4& view_proj,
                            const glm::mat4& view, bool modern, render::PortableParticleFrame* frame) {
    if (portable_) {
        render::SpellFill fill = spell_fill_;
        fill.seconds = clock_;
        portable_->append(draws, view_proj, view, particles_, modern, {}, frame, false, fill);
    }
}

void SpellParticles::clear() {
    portable_actors_ = nullptr;
    viewer_next_ = 0.0;
    particles_.clear();
    extra_.clear();
    asked_projectiles_.clear();
    replaced_missiles_.clear();
    states_.clear();
    held_.clear();
    timers_.clear();
    attached_.clear();
}

std::vector<game::LightSource> SpellParticles::lights(std::size_t max, const glm::vec3& camera) const {
    return game::particle_lights(
        particles_, [this](const std::string& t) {
            if (portable_) return portable_->texture_color(t);
            return renderer_ ? renderer_->texture_color(t) : std::nullopt;
        },
        max, camera);
}

} // namespace hailstone::app
