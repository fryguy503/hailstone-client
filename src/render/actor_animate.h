#pragma once

// A spawn's animation from frame to frame, as the original chooses it (game/spawn_animation.h) and the two bone groups
// play it (render/actor_layers.h): its movement or posture clip, an OP_Animation action over it, a corpse's fall, a
// rider's seat. The state is kept per spawn by whichever renderer draws it, and each frame's step makes the
// ActorDraw both renderers pose (render/actor_palette.h), so a character moves the same with Vulkan and Direct3D 12.

#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <vector>

#include <glm/glm.hpp>

#include "game/spawn_animation.h"
#include "render/actor_draw.h"
#include "render/actor_layers.h"
#include "render/actor_model.h"
#include "render/head_look.h"

namespace hailstone::game { struct Spawn; struct WorldState; }

namespace hailstone::render {

class SpawnPackPlays;

struct SpawnAnimation {
    game::SpawnAnimState anim; // the original's animation choice state
    const assets::AnimationClip* motion_clip = nullptr; // the movement clip last asked
    ActorLayers layers; // the two bone groups and the action playing (OP_Animation)
    bool new_style = false; // the new-style animation object drew it last
    std::shared_ptr<SpawnPackPlays> pack_plays; // made when the spawn first plays a pack's set
    std::uint32_t action_seq = 0;
    bool action_seq_known = false;
    HeadLookState look; // Hailstone's head tracking (render/head_look.h)
};

struct SpawnAnimationStep {
    std::uint32_t id = 0;
    const game::Spawn* spawn = nullptr;
    const game::WorldState* world = nullptr;
    const PlayerMotion* player = nullptr;
    const assets::CharacterModel* model = nullptr;
    const assets::CharacterMesh* mesh = nullptr; // the appearance drawn, or null for the model's own
    glm::vec3 position{0.0f}; // where the spawn stands (display_position, or a preview's)
    float heading = 0.0f;     // the spawn's (display_heading, or a preview's)
    // The state is new this frame (render/look_eviction.h spawn_state_fresh); the spawn was drawn alive the last.
    bool fresh = false, was_alive = false;
    float dt = 0.0f;      // since the last step, clamped by the caller
    float skipped = 0.0f; // frames not drawn since (ActorLayers::advance_skipped)
    std::uint32_t now_ms = 0;     // the animation clock (game::SpawnAnimInput::now_ms)
    std::uint32_t global_ms = 0;  // the scene's clock, for an M2 model's global sequences
    std::optional<glm::mat4> camera_view;
    const ActorDraw* mount = nullptr; // the mount as drawn this frame: the rider sits on it
    const std::vector<std::uint8_t>* bone_groups = nullptr; // the model's (game::classic_bone_group ...)
    // /debug_anipack_play: this clip on the whole body, looping, with no action over it; `debug_restart` from its start.
    const assets::AnimationClip* debug_clip = nullptr;
    bool debug_restart = false;
    std::minstd_rand* rng = nullptr; // the renderer's: fidgets, pack plays, action variants
    // Hailstone's head tracking: whom the player, their target and their pet look at (render/head_look.h); null or
    // not enabled: every head eases back to the clip's own.
    const HeadLookTargets* look_targets = nullptr;
};

// One frame of `step`'s spawn: advances `state` and returns the pose to draw.
ActorDraw animate_spawn(SpawnAnimation& state, const SpawnAnimationStep& step);

} // namespace hailstone::render
