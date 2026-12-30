#pragma once

// The actors' own particle emitters (assets/model_points.h ModelEmitter): an
// EQG model's `<model>.prt`, a held EQG item's, and WLD skeleton particle
// clouds, e.g. a glowing weapon or a
// creature's flames. 0x1006b130 / 0x1006b290 make one through
// CParticleSystem vtable +0x20 (0x10070640, ActorEmittersNew.edd) for each
// always-on entry (trigger 0, variant below 1) whose model point exists, when
// the actor is made; it stays with the actor. Here the dressed mesh carries the
// entries (assets::MeshEmitter) and each drawn actor keeps a persistent emitter
// per entry on its point, placed each frame from the pose for that frame.
// Density and opacity: hailstone.ini initial.Defaults.ActorParticleDensity /
// ActorParticleOpacity. Of the animation-started entries (trigger 1; their
// animation is an index into eqgame's animation table at 0xaae3d8), those of
// STND (31) and IDLE (32) run while the actor stands: the rune circles'
// (#TPTrigger*, T05) blue lights. The others (footfalls, swings, casts) start
// each time their animation starts (or loops round) on the actor, after the
// entry's delay (+0x54), and emit while the animation plays, at most the
// entry's duration: the animation's clip is the table row's old-style code
// (new_to_old_anim, old_anim_clip). How the original times them is not
// traced; this is the client's own reading.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

#include "assets/character.h"
#include "core/worker_pool.h"
#include "game/particles.h"
#include "game/spawn_heights.h"
#include "render/portable_particles.h"
#include "render/camera_fade.h"

namespace hailstone { class GameDir; }
namespace hailstone::render {
class VkContext; class ParticleRenderer; class Renderer; struct FrameInfo; struct SceneLighting;
}
namespace hailstone::assets { struct ObjectAnimation; }

namespace hailstone::app {

class ActorEmitters {
public:
    ActorEmitters(render::VkContext& vk, const GameDir& game, const std::filesystem::path& shader_dir,
                  bool scene = true);
    // Portable renderers consume the same simulations and load their own textures.
    explicit ActorEmitters(const GameDir& game, bool scene = true);
    // Drawn by the renderer module (Direct3D 12): append adds the particles to its draw list.
    ActorEmitters(render::Renderer& renderer, const GameDir& game);
    // Without a renderer (the tests). `async`: stepped by simulate_async as the scene's are, not by update.
    explicit ActorEmitters(std::vector<assets::EmitterDefinition> definitions, game::HeightTables heights = {},
                           bool async = false);
    ~ActorEmitters();
    // The simulations as of the last step (waiting for a step still running on a worker).
    const game::ParticleSystem& simulation() const { finish(); return particles_; }
    const game::ParticleSystem& cloud_simulation() const { finish(); return clouds_; }
    // The loaded character/equipment archives supply WLD cloud sprites (outside the EDD effect folders).
    // `any_thread`: render::ParticleRenderer::set_texture_reader.
    using TextureReader = render::PortableParticles::TextureReader;
    void set_texture_reader(TextureReader reader, bool any_thread = false);
    std::optional<glm::vec3> texture_color(const std::string& name, bool cloud = false) const;

    // An actor drawn this frame and the mesh it was drawn with.
    struct Actor {
        std::uint32_t id = 0;
        const assets::CharacterMesh* mesh = nullptr;
        bool standing = false; // in its stand or idle animation (render::ActorRenderer::standing)
        float alpha = 1.0f;
        // Hailstone (not in the original): false when no particle of its could show (outside the camera's view, or
        // past the classic lighting's 500 units). Its emitters then emit nothing and are not placed (no pose is
        // asked for), its animation-started entries start none, and what it emitted already lives on.
        bool in_view = true;
        float emitter_radius = -1.0f;
        std::uint64_t incarnation = 0; // a different spawn can reuse both an id and a shared dressed mesh
        bool hands_only = false; // the hidden local body in first person
        render::CameraFade fade{};
    };
    // A bone's world matrix on an actor as drawn (false: not drawn).
    using BoneWorld = std::function<bool(std::uint32_t id, int bone, glm::mat4& world)>;
    // Whether the prepared actor pose plays `code`, and how far in (render::ActorRenderer::drawn_playing).
    using Playing = std::function<bool(std::uint32_t id, std::string_view code, float& time)>;

    // Starts the emitters of actors that came or changed their mesh, stops those of actors gone, and queues textures
    // for existing renderers. Previews also advance the particles and prepare textures here, outside a frame.
    void update(float dt, std::span<const Actor> actors, const BoneWorld& bone_world, const glm::vec3& viewer,
                const Playing& playing = {});
    // Outside a frame, create the renderers as needed and upload completed particle textures.
    void prepare();
    // Advances scene particles using this frame's poses. The step runs on a worker when one is available. Reading
    // the simulation or drawing waits for the step so both use the current pose.
    void simulate_async(float dt, const BoneWorld& bone_world);
    // `modern`: render::ParticleRenderer::draw's.
    void draw(const render::FrameInfo& frame, const glm::mat4& view_proj, const glm::mat4& view, float glow = 1.0f,
              const render::SceneLighting* modern = nullptr);
    // Whether any particle shows in the modern stream (render::particles_in_view).
    bool in_view(const glm::mat4& view_proj) const;
    // The renderer module's: the particles as draws (render::PortableParticles::append). Submit them before the next.
    void append(std::vector<render::rhi::Draw>& draws, const glm::mat4& view_proj, const glm::mat4& view, bool modern,
                render::PortableParticleFrame* frame = nullptr);
    void wait_idle(); // Tests only: the renderer module's texture loads.
    void clear();

    // A model's spell point on a spawn as drawn: its world matrix (assets::SpellPoints; false: not drawn or no such
    // point). Set by the app each frame; start_effect and the placing of its emitters read it.
    using PointWorld = std::function<bool(std::uint32_t id, int point, glm::mat4& world)>;
    // The floor below a point (the zone's collision), when it is loaded.
    using FloorFn = std::function<std::optional<float>(const glm::vec3&)>;
    void set_point_world(PointWorld point_world) { point_world_ = std::move(point_world); }
    void set_floor(FloorFn floor) { floor_ = std::move(floor); floor_cache_.clear(); }
    // An effect the server plays on a spawn by number (OP_LevelAppearance): the actor file's emitter `effect` on one
    // of the spawn's ten spell points, as CActor vf126 @0x1003a950 makes it. Without `flag` the emitter is attached
    // to the point and follows it. With it the original places the emitter once, from the point's position cast
    // down onto the floor and raised by 0.05, with the point's scale and the actor's turn, instead of attaching it;
    // here the same with the world's axes for the turn (docs/unknowns.md), and the point's own z without a floor. Like every emitter of the actor file it is made at the actor
    // density and opacity and ends with its definition's own duration. Returns false, starting nothing, for an effect
    // not in the file, a slot the model has no point for, or a spawn not drawn.
    struct Effect {
        std::uint32_t actor = 0;
        std::uint32_t effect = 0;
        std::uint32_t slot = 0;
        bool flag = false;
        float emitter_radius = -1.0f;
    };
    bool start_effect(const Effect& effect);
    // Drops the effects of spawns `alive` no longer knows, and the records of those that ended. At most
    // kMaxEffects run: a newer one stops the oldest.
    void prune_effects(const std::function<bool(std::uint32_t id)>& alive);
    static constexpr std::size_t kMaxEffects = 64;
    std::size_t effect_count() const { return effects_.size(); }
    // Hailstone (not in the original): a breath puff (game/breath.h) on the spawn's mouth spell point, made from the
    // actor file's mist. Like an effect it outlives the actor's mesh changes and ends on its own, at the actor
    // density and opacity; prune_effects drops those of spawns gone. At most kMaxPuffs run (a newer one stops the
    // oldest), apart from the effects. Returns false, starting nothing, without the mist in the file, for a model
    // without a mouth point, a spawn not drawn, or at density 0. `strength` (game::Breath) scales the puff's
    // opacity and particle count.
    bool start_breath(std::uint32_t actor, float strength = 1.0f);
    bool has_breath() const { return breath_.has_value(); }
    static constexpr std::size_t kMaxPuffs = 48;
    std::size_t puff_count() const { return puffs_.size(); }
    // Where a spawn's breath starts (its world matrix; false: not drawn or no mouth): SpellParticles::breath_mouth_world.
    // Unset, the mouth spell point.
    using MouthWorld = std::function<bool(std::uint32_t id, glm::mat4& world)>;
    void set_breath_mouth(MouthWorld mouth) { breath_mouth_ = std::move(mouth); }
    // kBreathPoint: point_position's breath start, beside the ten spell points.
    static constexpr int kMouthPoint = 9, kBreathPoint = 10;
    // A spell point's place on a spawn as drawn (set_point_world's), or nullopt.
    std::optional<glm::vec3> point_position(std::uint32_t id, int point) const;
    std::size_t emitters() const {
        finish();
        return particles_.emitters().size() + clouds_.emitters().size();
    }
    // ActorParticleDensity (the Options window's combo; the effect manager's +0xac): the actors' running emitters
    // emit at it from now on, keeping their particles; at 0 the EDD entries are stopped and none is tried, and from 0
    // they are made again. initial_density() is the ini's, read at the start.
    void set_density(float density);
    float density() const { return settings_.density; }
    float initial_density() const { return initial_density_; }

private:
    struct Live;
    static glm::mat4 local_matrix(Live& live, const assets::MeshEmitter& me);
    std::optional<game::EmitterAttachment> attach(std::uint32_t id, std::int32_t i, const BoneWorld& bone_world);
    void gather_attachments(const BoneWorld& bone_world);
    game::AttachmentFn attachment_lookup();
    std::optional<float> floor_at(std::uint64_t key, const glm::vec3& p);
    static std::uint64_t attachment_key(std::uint32_t actor, std::int32_t point) {
        return std::uint64_t{actor} << 32 | static_cast<std::uint32_t>(point);
    }
    void finish() const; // waits for simulate_async's step
    float shape_scale(std::int32_t emitter, float radius) const;
    // An effect's attached emitter uses point numbers from here up: kEffectPointBase + the spell point (an ordinary
    // actor emitter's point is its index in the mesh's emitter list).
    static constexpr std::int32_t kEffectPointBase = 0x1000;

    struct Live {
        // The previous mesh may already have been released when a new one arrives at the same address.
        const assets::CharacterMesh* mesh = nullptr;
        std::uint64_t mesh_serial = 0;
        std::uint64_t incarnation = 0;
        // Persistent and standing effects by mesh entry. Camera changes can stop just the body's entries.
        std::vector<std::uint32_t> keys;
        struct Hand {
            std::size_t index;
            assets::MeshEmitter source;
        };
        std::vector<Hand> hands;
        bool hands_only = false;
        bool standing = false;
        double elapsed = 0.0;
        struct CloudPose {
            double start = 0.0;
            std::uint64_t ms = ~std::uint64_t{0};
            std::vector<glm::mat4> motion;
        };
        std::unordered_map<const assets::ObjectAnimation*, CloudPose> cloud_poses;
        bool restart_edd = false; // ActorParticleDensity off or on: the separate WLD list keeps running
        float alpha = 1.0f;
        render::CameraFade fade{};
        float emitter_radius = -1.0f;
        bool held = false; // Actor::in_view false this frame
        // The other animation-started entries, by entry: the time into their animation last frame (negative: not
        // playing), a start waiting for the entry's delay (seconds left, negative none) and the emitter running.
        struct Triggered {
            float last = -1.0f, pending = -1.0f, length = 0.0f;
            std::uint32_t key = 0;
        };
        std::unordered_map<std::size_t, Triggered> triggered;
        bool seen = false;
    };
    game::ParticleSystem particles_;
    game::ParticleSystem clouds_{std::vector<assets::EmitterDefinition>{assets::EmitterDefinition{}}};
    // Own the definitions as long as their registered indexes can be used. Cleared with the zone/preview subject.
    std::unordered_map<const assets::EmitterDefinition*, std::size_t> cloud_indexes_;
    std::vector<std::shared_ptr<const assets::EmitterDefinition>> cloud_definitions_;
    game::HeightTables heights_;
    game::SpellParticleSettings settings_;
    float initial_density_ = 1.0f;
    std::unique_ptr<render::ParticleRenderer> renderer_;
    std::unique_ptr<render::ParticleRenderer> cloud_renderer_;
    // The renderer module's (Direct3D 12) in place of the two above. The clouds' is made again when the texture
    // reader changes: PortableParticles takes its reader when it is made.
    render::Renderer* portable_renderer_ = nullptr;
    std::unique_ptr<render::PortableParticles> portable_;
    std::unique_ptr<render::PortableParticles> cloud_portable_;
    TextureReader texture_reader_;
    bool texture_reader_any_thread_ = false;
    render::VkContext* vk_ = nullptr;
    const GameDir* game_ = nullptr;
    std::filesystem::path shader_dir_;
    bool scene_ = true;
    std::unordered_map<std::uint32_t, Live> live_;
    // update's scratch, kept so its memory is reused frame to frame: the emitters to stop in one pass each (by key,
    // by actor in each system) and each actor's Live (nullptr: no emitters).
    std::vector<std::uint32_t> stop_keys_, stop_actors_, stop_cloud_actors_;
    void replace_mesh(Live& live, const Actor& actor, bool reset_edd);
    std::vector<Live*> lives_;
    std::unordered_map<std::uint32_t, std::int32_t> rebound_;
    std::uint32_t next_key_ = 1;
    PointWorld point_world_;
    FloorFn floor_;
    // Hailstone (not in the original): the floor under each attached emitter (attachment_key), looked up on the
    // calling thread. A point within these steps of the last one reuses its answer; a failed lookup is not kept
    // (the collision can still be loading).
    struct FloorSample {
        glm::vec3 at{0.0f};
        float z = 0.0f;
    };
    static constexpr float kFloorCacheAcross = 1.0f, kFloorCacheUp = 0.5f;
    static constexpr std::size_t kFloorCacheMax = 4096;
    std::unordered_map<std::uint64_t, FloorSample> floor_cache_;
    struct RunningEffect {
        std::uint32_t key = 0, actor = 0;
    };
    std::vector<RunningEffect> effects_; // oldest first
    std::vector<RunningEffect> puffs_;   // start_breath's, oldest first
    std::optional<std::size_t> breath_;  // the puff's definition (game::breath_definition), when the file has the mist
    void add_breath();
    MouthWorld breath_mouth_;
    bool point_matrix(std::uint32_t id, int point, glm::mat4& world) const; // kBreathPoint too
    bool async_ = false; // the scene's: simulate_async steps the systems
    // simulate_async's table of the attached emitters' places, by attachment_key; the step reads it alone.
    std::unordered_map<std::uint64_t, std::optional<game::EmitterAttachment>> attachments_;
    mutable core::WorkerPool::Task step_; // last: destroyed first, so a running step ends before what it uses goes
};

} // namespace hailstone::app
