#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "assets/character.h"
#include "render/actor_layers.h"

namespace hailstone::game { struct HeightTables; struct Spawn; }

namespace hailstone::render {

// One model to draw.
struct ActorDraw {
    const assets::CharacterModel* model = nullptr;
    // Geometry to draw (an appearance from CharacterLibrary::dress), or
    // nullptr for the model's default geometry.
    const assets::CharacterMesh* mesh = nullptr;
    glm::vec3 position{0.0f}; // model origin, world coordinates
    float yaw = 0.0f;         // radians, counterclockwise from +X (the model's front)
    float scale = 1.0f;
    // Current clip and time; when blend < 1, the pose is mixed from
    // previous_clip at previous_time (weight 1 - blend).
    const assets::AnimationClip* clip = nullptr;
    float time = 0.0f;
    bool loop = true;
    bool holding = false; // game::holds_item: the clips are the model's holding variants (CharacterModel::clip)
    assets::PackState pack; // what an animation pack's rules read (style, combat): CharacterModel::clip
    std::shared_ptr<const assets::PackChooser> pack_plays; // keeps pack.chooser alive while the draw is kept
    const assets::AnimationClip* previous_clip = nullptr;
    float previous_time = 0.0f;
    bool previous_loop = true; // the previous clip's loop flag: a played-out one-shot holds its last frame
    float blend = 1.0f;
    // The upper body's own animation (render/actor_layers.h: an action over the legs): when `upper_clip` is set,
    // the bones `bone_groups` puts in game::kUpperBones are posed from it (blended the same way), the others from
    // `clip`. Unset: the whole body plays `clip`.
    const assets::AnimationClip* upper_clip = nullptr;
    float upper_time = 0.0f;
    bool upper_loop = true;
    const assets::AnimationClip* upper_previous_clip = nullptr;
    float upper_previous_time = 0.0f;
    bool upper_previous_loop = true;
    float upper_blend = 1.0f;
    const std::vector<std::uint8_t>* bone_groups = nullptr; // per bone of the model (game/anim_layers.h)
    // A rider hangs from its mount's dag 0xe (PlayerClient_AttachRiderToMount, the actor vtable +0x1b8): its
    // model's world matrix is the bone's world matrix (`parent`, the mount's scale included; actor_seat_rider);
    // its own scale, position and yaw are unused.
    bool attached = false;
    glm::mat4 parent{1.0f};
    float alpha = 1.0f; // actor visibility supplied by its owner, independent of material opacity
    // An M2 creature's live bones (assets::LiveBone): the scene's clock its global sequences keep, and the camera's
    // view (the world to the eye) its billboards face; unset, they are not turned.
    std::uint32_t global_ms = 0;
    std::optional<glm::mat4> camera_view;
    // Who this is from frame to frame (a spawn's id + 1), for its motion under the temporal upscaler: its bones a frame
    // ago are drawn beside this frame's (ActorRenderer::prepare). 0: none kept, it moves with the camera only.
    std::uint64_t motion_key = 0;
    // Hailstone's head tracking (render/head_look.h): the neck and head's turn toward whom it looks at; none: the
    // clip's own.
    HeadLook look;
};

// The viewer, emitters and both rendering paths must sample the same layered pose and attachment frames.
PoseInput actor_pose_input(const ActorDraw& a);
glm::mat4 actor_draw_matrix(const ActorDraw& a);
bool actor_standing(const ActorDraw& a);
bool actor_playing(const ActorDraw& a, std::string_view code, float& time);
// The same from a pose (render::PortableActors keeps no ActorDraw): `holding` and `pack` choose the model's clips as
// the pose's own did (CharacterModel::clip).
bool actor_standing(const assets::CharacterModel* model, const assets::AnimationClip* clip, bool holding,
                    const assets::PackState& pack);
bool actor_playing(const assets::CharacterModel* model, const PoseInput& pose, bool holding,
                   const assets::PackState& pack, std::string_view code, float& time);
bool actor_bone_world(const ActorDraw& a, int bone, glm::mat4& world);
bool actor_seat_rider(const ActorDraw& mount, ActorDraw& rider, const game::HeightTables* tables);
float actor_model_z_offset(const assets::CharacterModel& model, float scale, const game::HeightTables* tables);
// A spawn's model placed where the spawn stands, turned its way, at its scale, with no clip yet: the pose a caller
// fills in to sample one (ActorRenderer::render_pose; the first-person sitting camera with either renderer).
ActorDraw actor_spawn_draw(const game::Spawn& spawn, const assets::CharacterModel& model,
                           const game::HeightTables* tables);

} // namespace hailstone::render
