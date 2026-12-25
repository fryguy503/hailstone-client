#pragma once

// Held items' glows (assets::MeshGlow, an extension's: docs/m2-models.md "Item models"): each glow of a drawn actor's
// dressed mesh plays its model over and over (game::start_extra_model_effect), hanging from the bone the item is held
// by, and is drawn as still emitters (game::EffectStills) of a particle system of its own. Not the original's.
// An M2 creature's own emitters and ribbons are such a glow of its model (MeshGlow::spawn_bones, docs/m2-models.md
// "Particles and ribbons"): each on its own bone, its tracks on the clip the spawn plays.
//
// A glow follows its hand across a redress and stops when that item or actor goes away.
// One whose actor is outside the view this frame
// (ActorEmitters::Actor::in_view) shows nothing and does not advance.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include "app/actor_emitters.h"
#include "assets/character.h"
#include "game/effect_hooks.h"
#include "game/particles.h"

namespace hailstone { class GameDir; }
namespace hailstone::assets { struct AnimationClip; }

namespace hailstone::app {

class ActorGlows {
public:
    // Drawn: its renderer is made when the first glow shows.
    ActorGlows(render::VkContext& vk, const GameDir& game, const std::filesystem::path& shader_dir);
    // Drawn by the renderer module (Direct3D 12): append adds the glows to its draw list.
    ActorGlows(render::Renderer& renderer, const GameDir& game);
    // Without a renderer (the tests).
    ActorGlows();
    ~ActorGlows();

    // The clip an actor is drawn playing with its whole body, its time and loop, its drawn scale, and the M2 sequence
    // it blends out of (render::ActorRenderer::drawn_clip); false when not drawn.
    using DrawnClip = std::function<bool(std::uint32_t id, const assets::AnimationClip*& clip, float& time, bool& loop,
                                         float& scale, std::optional<assets::SequenceBlend>& from)>;

    // Starts the glows of actors drawn with a mesh that has some, stops those of actors gone or dressed again, and
    // advances and places the rest. `actors`: this frame's drawn actors (any; those without glows are skipped). A glow
    // of the spawn's own model (assets::MeshGlow::spawn_bones, an M2 creature's emitters) runs on its bones, its
    // tracks on the M2 sequence of the clip `drawn_clip` gives; without it, such a glow shows nothing.
    void update(float dt, std::span<const ActorEmitters::Actor> actors, const ActorEmitters::BoneWorld& bone_world,
                const DrawnClip& drawn_clip = {});
    // The camera's view matrix, before update: the glows' billboards face it (game::EffectRun::set_view).
    void set_view(const glm::mat4& view) { view_ = view; }
    // Before the frame: uploads the textures request_textures asked for that have finished loading.
    void prepare();
    // After update: queues the reading of the textures the glows show.
    void request_textures();
    void draw(const render::FrameInfo& frame, const glm::mat4& view_proj, const glm::mat4& view, float glow = 1.0f,
              const render::SceneLighting* modern = nullptr);
    // Whether any particle shows in the modern stream (render::particles_in_view).
    bool in_view(const glm::mat4& view_proj) const;
    // The renderer module's: the glows as draws (render::PortableParticles::append). Submit them before the next.
    void append(std::vector<render::rhi::Draw>& draws, const glm::mat4& view_proj, const glm::mat4& view, bool modern,
                render::PortableParticleFrame* frame = nullptr);
    void wait_idle(); // Tests only: the renderer module's texture loads.
    void clear();

    const game::ParticleSystem& simulation() const { return particles_; }
    // Glows running (each with its effect), for the tests.
    std::size_t running() const;

    // Each glow's still emitters: its first key and the next ones, up to this many layers (an item's own model can
    // have a layer for each texture, blend and kind of its batches and emitters).
    static constexpr std::uint32_t kKeysPerGlow = 32;

private:
    struct Glow {
        assets::MeshGlow source;
        std::unique_ptr<game::EffectRun> run; // null: its model gave none (not asked again)
        std::uint32_t key = 0;
        std::size_t layers = 0; // keys in use
    };
    struct Live {
        std::uint64_t mesh_serial = 0;
        std::uint64_t incarnation = 0;
        std::vector<Glow> glows;
        bool seen = false;
    };
    void stop(Live& live);
    std::uint32_t take_key();

    game::ParticleSystem particles_;
    game::EffectStills stills_;
    std::vector<game::EffectLayer> layers_; // kept for its capacity
    std::unordered_map<std::uint32_t, Live> live_;
    std::vector<std::uint32_t> free_keys_;
    std::uint32_t next_key_ = 1;
    std::optional<glm::mat4> view_;
    std::unique_ptr<render::ParticleRenderer> renderer_;
    render::Renderer* portable_renderer_ = nullptr;
    std::unique_ptr<render::PortableParticles> portable_; // the renderer module's, in place of renderer_
    render::VkContext* vk_ = nullptr;
    const GameDir* game_ = nullptr;
    std::filesystem::path shader_dir_;
};

} // namespace hailstone::app
