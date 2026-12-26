#pragma once

// Spell stage particles in the game: the cast stage at the caster
// (OP_BeginCast), the impact stage at the target (OP_Action 231) and the
// effects the server plays by number (OP_SpellEffect, the nimbus packets;
// game/spell_effect_timers.h), through
// game::spawn_stage_emitters / game::ParticleSystem, drawn by
// render::ParticleRenderer. The emitters hang from the actors' spell points
// (assets/model_points.h) as the actor renderer last posed them. Settings:
// hailstone.ini initial.Defaults.SpellParticleDensity and SpellParticleOpacity.

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <set>
#include <unordered_set>
#include <vector>

#include <glm/glm.hpp>

#include "assets/model_points.h"
#include "assets/spell_effects.h"
#include "core/ini_file.h"
#include "game/effect_hooks.h"
#include "game/light_list.h"
#include "game/particles.h"
#include "game/path_trail.h"
#include "game/spawn_heights.h"
#include "game/spell_effect_timers.h"
#include "render/portable_particles.h"

namespace hailstone { class GameDir; }
namespace hailstone::assets { struct CharacterModel; }
namespace hailstone::render { class ActorRenderer; class PortableActors; struct ActorDraw; }
namespace hailstone::render { class VkContext; class ParticleRenderer; struct FrameInfo; struct SceneLighting; }
namespace hailstone::game { class CollisionMesh; struct Missile; class SpellProjectiles; }
namespace hailstone::net { class GameConnection; struct SpellEffectCue; struct EffectPacketCue; }

namespace hailstone::app {

class SpellParticles {
public:
    // Resolve the current zone on each probe: construction precedes zone load, and zoning replaces the mesh.
    using CollisionSource = std::function<const game::CollisionMesh*()>;
    SpellParticles(render::VkContext& vk, const GameDir& game, const std::filesystem::path& shader_dir,
                   CollisionSource collision, bool scene = true);
    SpellParticles(render::Renderer& renderer, const GameDir& game, const std::filesystem::path& shader_dir,
                   CollisionSource collision = {});
    void set_portable_actors(const render::PortableActors* actors) { portable_actors_ = actors; }
    void update_viewer(int effect, const glm::vec3& position, double seconds, float dt);
    void append(std::vector<render::rhi::Draw>& draws, const glm::mat4& view_proj, const glm::mat4& view, bool modern,
                render::PortableParticleFrame* frame = nullptr);
    // The same gameplay-to-emitter runtime without a GPU; useful to offline tools and protocol integration tests.
    SpellParticles(std::vector<assets::EmitterDefinition> definitions, std::vector<assets::SpellEffect> effects,
                   CollisionSource collision = {});
    ~SpellParticles();
    const game::ParticleSystem& simulation() const { return particles_; }
    // Offline tools may supply the same named blood-point pose that the actor renderer normally resolves.
    using BloodPoint = std::function<std::optional<glm::mat4>(std::uint32_t)>;
    void set_blood_point(BloodPoint point) { blood_point_ = std::move(point); }
    // The sprite must come from the caller's game assets. No sprite: no blood emitter.
    void set_blood_sprite(assets::EmitterDefinition definition);
    using MissilePose = std::function<std::optional<glm::mat4>(std::uint32_t serial)>;
    void set_missile_pose(MissilePose pose) { missile_pose_ = std::move(pose); }
    void missile_effect(const net::GameConnection& conn, const game::Missile& missile, int stage,
                        const render::ActorRenderer* actors);
    void end_missile(std::uint32_t serial);
    // Hailstone's spell bolts and comets (app::SpellBolts, after its update): each new one in flight is offered to the
    // extensions as its spell's missile stage, whose effects then fly on it until it lands. Returns the projectiles
    // whose own drawing they take the place of (SpellBolts::hide). A projectile following a server missile is the
    // missile's (missile_effect). `now`: the projectiles' clock. A look flies straight from where its projectile
    // left to where it lands, on its timing, not along a bolt's arc.
    std::vector<std::uint32_t> update_projectiles(const net::GameConnection& conn,
                                                  const game::SpellProjectiles& projectiles, double now, float dt);
    // Whether an extension gives spell `spell` a missile look with something to fly (SpellBolts' set_wanted): a
    // projectile the server does not throw is made for that alone, and drawn only as the look.
    bool has_missile_look(const net::GameConnection& conn, std::uint32_t spell);
    // The missile looks' sounds as they fly, each where its look is now (app::SoundEvents loops them); one that has
    // landed is no longer given.
    std::vector<game::PlacedStageSound> flying_sounds() const;

    // Plays the frame's spell effect cues (those with a delay when it is up) and effect packets, and advances the
    // emitters; `actors` (may be null) gives the spawns' poses for their spell points.
    void update(net::GameConnection& conn, std::span<const net::SpellEffectCue> cues,
                std::span<const net::EffectPacketCue> effect_packets, const render::ActorRenderer* actors, float dt);
    // Before the frame: uploads the textures request_textures asked for that have finished loading.
    void prepare();
    // Queue reads and decoding after the scene step. Uploads happen in prepare, outside the frame.
    void request_textures();
    // `modern`: render::ParticleRenderer::draw's.
    void draw(const render::FrameInfo& frame, const glm::mat4& view_proj, const glm::mat4& view, float glow = 1.0f,
              const render::SceneLighting* modern = nullptr);
    // Whether any particle shows in the modern stream (render::particles_in_view).
    bool in_view(const glm::mat4& view_proj) const;
    void clear();
    // An indexed impact effect attached to the single actor in an offscreen preview.
    void play_preview(std::uint32_t effect, const render::ActorDraw& draw, float height);
    void step_preview(const render::ActorDraw& draw, float dt);
    // SpellParticleDensity (the Options window's combo): the emitters made from now on. initial_density() is the
    // ini's, read at the start.
    void set_density(float density) { settings_.density = std::clamp(density, 0.0f, 1.0f); }
    float density() const { return settings_.density; }
    float initial_density() const { return initial_density_; }
    // Hailstone: crowded spell effects are thinned (render/spell_fill.h); `player` is the player's spawn id.
    void set_spell_fill(bool limited, std::uint32_t player) {
        spell_fill_.limited = limited;
        spell_fill_.player = player;
    }
    // Hailstone: the Options window's per-source densities (game::spell_fx_source), each scaling the density above
    // for the stages played from now on; 1 (High) by default.
    void set_source_density(game::SpellFxSource source, float density) {
        source_density_[static_cast<std::size_t>(source)] = std::clamp(density, 0.0f, 1.0f);
    }
    float source_density(game::SpellFxSource source) const { return source_density_[static_cast<std::size_t>(source)]; }
    // The floor below a point (attach 12's GetPlayerFloorHeight): the zone's collision, when it is loaded.
    using FloorFn = std::function<std::optional<float>(const glm::vec3&)>;
    void set_floor(FloorFn floor) { floor_ = std::move(floor); }
    // Visible, upward-facing ground for Find trails; separate from spell attachment floors.
    void set_trail_floor(FloorFn floor) { trail_floor_ = std::move(floor); }
    // A spawn's spell point (0..9) in the world as last drawn; nullopt when it is not drawn or has no such point.
    std::optional<glm::mat4> spell_point_world(const render::ActorRenderer& actors, std::uint32_t id, int point) {
        return point_world(&actors, id, point);
    }
    // The same from the portable actors set_portable_actors gave (Direct3D 12).
    std::optional<glm::mat4> spell_point_world(std::uint32_t id, int point) { return point_world(nullptr, id, point); }
    // Hailstone: where breath starts (game/breath.h breath_mouth_drop): the mouth point, lowered on a classic HUM or HUF
    // whose SPOffsets.ini section sets no ZOffset. `actors` null: the portable actors'.
    std::optional<glm::mat4> breath_mouth_world(const render::ActorRenderer* actors, std::uint32_t id);
    // The strongest lights round the camera (game::particle_lights).
    std::vector<game::LightSource> lights(std::size_t max, const glm::vec3& camera) const;
    // The Find window's guide path (app/guide_path.h) to draw, the player first; empty: none.
    void set_guide_line(std::vector<glm::vec3> line, bool direction_only = false) {
        guide_line_ = std::move(line);
        guide_direction_only_ = direction_only;
    }
    // Transient UI visibility: hide only route trails and completion effects, retaining both route inputs.
    void set_paths_visible(bool visible) { paths_visible_ = visible; }
    void set_find_trail_style(game::FindTrailStyle style) { find_trail_style_ = style; }
    // The camera's view matrix, before update: an extension's effects turn their billboards to it.
    void set_view(const glm::mat4& view) { view_ = view; }
    game::FindTrailStyle find_trail_style() const { return find_trail_style_; }

private:
    render::PortableParticles::TextureReader load_effects(const GameDir& game, bool scene);
    void bind_collision(CollisionSource collision);
    // The find path's look in the world (game/player_path.h, PlayerPath_Update's drawing half): its line as glowing
    // still navigation ribbons or rainbow strands and the supported FinishEmitterN at the end.
    void update_path(net::GameConnection& conn);
    // The point's world matrix on a spawn as last drawn.
    std::optional<glm::mat4> point_world(const render::ActorRenderer* actors, std::uint32_t id, int point);
    const assets::CharacterModel* model_for(const render::ActorRenderer* actors, std::uint32_t id, bool drawn) const;
    bool bone_for(const render::ActorRenderer* actors, std::uint32_t id, int bone, glm::mat4& pose) const;
    std::optional<glm::mat4> preview_point(const render::ActorDraw& draw, int point);
    std::optional<glm::mat4> blood_point_world(const render::ActorRenderer* actors, std::uint32_t id) const;
    void update_blood(net::GameConnection& conn, const render::ActorRenderer* actors);
    // Stops the emitters (all but a missile's) on spawns gone since the last frame, or whose id came back as another
    // spawn, and drops their effect timers; note_attached records the spawns they hang from for the next frame.
    void stop_gone_actors(const net::GameConnection& conn);
    void note_attached(const net::GameConnection& conn);

    // GetParticleScaleFactor: the model's moddat.ini PESFactor.
    float particle_scale(const assets::CharacterModel& model) const;

    std::vector<assets::SpellEffect> effects_;
    game::HeightTables heights_; // moddat.ini's PESFactors
    FloorFn floor_;
    FloorFn trail_floor_;
    IniFile sp_offsets_; // Resources\SPOffsets.ini
    assets::SpellPoints spell_points_;
    game::ParticleSystem particles_;
    render::SpellFill spell_fill_;
    game::SpellParticleSettings settings_;
    float initial_density_ = 1.0f;
    std::array<float, game::kSpellFxSourceCount> source_density_{1.0f, 1.0f, 1.0f};
    std::unique_ptr<render::ParticleRenderer> renderer_;
    std::unique_ptr<render::PortableParticles> portable_;
    const render::PortableActors* portable_actors_ = nullptr;
    double viewer_next_ = 0.0;
    std::optional<std::size_t> path_definition_; // the thin rainbow segments' definition
    std::optional<std::size_t> navigation_definition_;
    game::FindTrailStyle find_trail_style_ = game::FindTrailStyle::Navigation;
    bool paths_visible_ = true;
    std::optional<std::size_t> blood_definition_;
    BloodPoint blood_point_;
    MissilePose missile_pose_;
    std::vector<glm::vec3> guide_line_;          // set_guide_line
    bool guide_direction_only_ = false;
    std::vector<glm::vec3> trail_line_;          // update_path's route, kept for its capacity
    std::vector<game::Particle> trail_quads_;    // draw_trail's quads, kept for its capacity
    // A trail (game/path_trail.h) as the still particles of `key`, or none.
    void draw_trail(std::uint32_t key, std::span<const glm::vec3> line, float far, bool direction_only = false);
    // A delayed cue and when it plays.
    struct Held {
        double at;
        int stage;
        std::uint32_t caster, target, spell;
        std::uint32_t source; // the impact stage's caster (the cue's source)
        std::int32_t duration_ms;
    };
    std::vector<Held> held_;
    double clock_ = 0.0;
    game::SpellEffectTimers timers_; // OP_SpellEffect's
    // The spawns the emitters and timers hung from at the end of the last frame, with their incarnation
    // (game::Spawn::incarnation): the server may despawn a spawn and spawn another under its id within one frame.
    std::unordered_map<std::uint32_t, std::uint64_t> attached_;
    std::vector<std::uint32_t> gone_; // stop_gone_actors', kept for its capacity
    void play(net::GameConnection& conn, const Held& cue, const render::ActorRenderer* actors);
    // A stage of an effect by number (SpellEffectTimers_PlayStage, Handle_OP_AddNimbusEffect).
    void play_effect(net::GameConnection& conn, const game::SpellEffectStagePlay& play,
                     const render::ActorRenderer* actors);
    std::optional<game::StageActor> stage_actor(const net::GameConnection& conn, std::uint32_t id,
                                                const render::ActorRenderer* actors);
    // The Options window's density for an effect cast by `cast_by` on `struck` (game::spell_fx_source).
    float source_density_for(const net::GameConnection& conn, std::uint32_t cast_by, std::uint32_t struck) const;

    // An extension's effects (game/effect_hooks.h): each runs on the spawn it was played on, following its place and
    // heading (staying where the spawn was last when it goes), or on a projectile or server missile in flight (until
    // it lands, then finish()ed), and is drawn as still emitters of keys of its own.
    struct ExtraEffect {
        std::unique_ptr<game::EffectRun> run;
        std::uint32_t actor = 0;
        std::uint32_t projectile = 0; // a spell bolt's or comet's id (update_projectiles moves it)
        std::uint32_t missile = 0;    // a server missile's serial (missile_pose_)
        bool finished = false;
        std::optional<game::StageSound> sound; // a missile look's loop, while it flies
        std::uint32_t state_spell = 0;         // a state look: the spell whose buff on `actor` it lasts for
        glm::mat4 world{1.0f};
        std::uint32_t key = 0;     // its first key; its layers take the keys after it
        std::size_t layers = 0;    // keys in use last frame
    };
    std::vector<ExtraEffect> extra_;
    std::optional<glm::mat4> view_;
    std::uint32_t extra_serial_ = 0;
    game::EffectStills extra_stills_;
    std::vector<game::EffectLayer> extra_layers_; // kept for its capacity
    std::unordered_set<std::uint32_t> asked_projectiles_; // the projectiles offered to the extensions
    std::unordered_set<std::uint32_t> replaced_missiles_; // server missiles an extension's effect flies in place of
    // The (spawn, spell) buffs offered to the extensions as their state stage, while they last.
    std::set<std::pair<std::uint32_t, std::uint32_t>> states_;
    // Starts a state look for each buff newly known (the player's, the focused pet's, the target's) and finishes
    // those whose buff is gone.
    void update_states(const net::GameConnection& conn);
    // Starts an extension's missile stage effects for spell `spell`; the runs' `missile` or `projectile` set by the
    // caller. Whether they take the game's (or the projectile's own) place; nullopt when no source answers.
    // `with_sound`: the first run also carries the stage's sound (its loop while it flies).
    std::optional<bool> start_missile_extra(const net::GameConnection& conn, std::uint32_t spell,
                                            std::vector<ExtraEffect>& out, bool with_sound = false);
    // Draws one extension effect's layers this frame; false when it has ended (its keys stopped).
    bool step_extra(ExtraEffect& e, float dt);
    // Starts an extension's effects for the stage of spell `spell` (0 for an effect packet's) with effect number
    // `effect` (0 when it has none): at cast on `caster`, at impact on `target` (else the caster) and, those a source
    // puts there, the caster. Whether they take the game's emitters' place.
    bool start_extra(const net::GameConnection& conn, std::uint32_t spell, std::uint32_t effect, int stage,
                     std::uint32_t caster, std::uint32_t target);
    // `actors` (may be null): the spawns' spell points the effects are given.
    void update_extra(const net::GameConnection& conn, const render::ActorRenderer* actors, float dt);
    void stop_extra(ExtraEffect& e, std::size_t from_layer = 0);
};

} // namespace hailstone::app
