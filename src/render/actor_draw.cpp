#include "render/actor_draw.h"

#include <algorithm>
#include <cmath>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "assets/m2/m2.h"
#include "game/coords.h"
#include "game/world_state.h"
#include "game/sine_table.h"
#include "game/spawn_heights.h"

namespace hailstone::render {

PoseInput actor_pose_input(const ActorDraw& a) {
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
        in.view = assets::m2_camera_frame(*a.camera_view, actor_draw_matrix(a));
    in.look = a.look;
    return in;
}

glm::mat4 actor_draw_matrix(const ActorDraw& a) {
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

bool actor_standing(const assets::CharacterModel* model, const assets::AnimationClip* clip, bool holding,
                    const assets::PackState& pack) {
    if (!model || !clip) return model != nullptr;
    return clip == model->clip("P01", holding, pack) || clip == model->clip("O01", holding, pack) ||
           clip == model->clip("");
}

bool actor_standing(const ActorDraw& a) { return actor_standing(a.model, a.clip, a.holding, a.pack); }

bool actor_playing(const assets::CharacterModel* model, const PoseInput& pose, bool holding,
                   const assets::PackState& pack, std::string_view code, float& time) {
    if (!model) return false;
    const assets::AnimationClip* clip = model->clip(code, holding, pack);
    if (!clip) return false;
    // The time into the clip's current play (a looping clip's time runs on past its length).
    auto into = [&](float t, bool loop) {
        const float length = clip->duration_seconds();
        return loop && length > 0.0f ? std::fmod(std::max(t, 0.0f), length) : t;
    };
    if (pose.clip == clip) {
        time = into(pose.time, pose.loop);
        return true;
    }
    if (pose.upper_clip == clip) {
        time = into(pose.upper_time, pose.upper_loop);
        return true;
    }
    return false;
}

bool actor_playing(const ActorDraw& a, std::string_view code, float& time) {
    PoseInput pose;
    pose.clip = a.clip;
    pose.time = a.time;
    pose.loop = a.loop;
    pose.upper_clip = a.upper_clip;
    pose.upper_time = a.upper_time;
    pose.upper_loop = a.upper_loop;
    return actor_playing(a.model, pose, a.holding, a.pack, code, time);
}

bool actor_bone_world(const ActorDraw& a, int bone, glm::mat4& world) {
    if (!a.model || !a.clip || bone < 0) return false;
    std::vector<assets::BonePose> local, previous;
    std::vector<glm::mat4> bones;
    pose_actor(*a.model, actor_pose_input(a), local, previous, bones);
    if (static_cast<std::size_t>(bone) >= bones.size()) return false;
    world = actor_draw_matrix(a) * bones[static_cast<std::size_t>(bone)];
    return true;
}

bool actor_seat_rider(const ActorDraw& mount, ActorDraw& rider, const game::HeightTables* tables) {
    if (!mount.model || !rider.model) return false;
    int bone = mount.model->mount_point_bone(rider.model->code);
    glm::mat4 at;
    if (bone < 0 || !actor_bone_world(mount, bone, at)) return false;
    // EQGraphicsDX9: the bone's attach (CEQBone vf4 -> the actor's vtable +0x270, CHierarchicalActor @0x10041680,
    // called from UpdateBoneMatrices at 0x10049dec with the bone's acc, bone + 0xa0) copies the bone's world matrix
    // into the rider's model as its world matrix (model vf+0x10 @0x1004a6a0: a plain matrix copy to +0xc) before
    // the rider's bones are composed from it. The rider is drawn in the mount bone's frame, the mount's scale
    // included; its own actor scale and location are not used.
    rider.parent = at;
    // An EQG rider's ROOT_BONE keys are lowered by its moddat.ini ROffset in its model units (the animation loader,
    // 0x1003cd55), so the drop is in the bone's frame too: actor_model_z_offset gives it in the world for a standing
    // actor.
    if (rider.model->eqg)
        rider.parent =
            at * glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, actor_model_z_offset(*rider.model, 1.0f, tables)));
    rider.attached = true;
    rider.position = glm::vec3(rider.parent[3]); // bounds and culling
    return true;
}

ActorDraw actor_spawn_draw(const game::Spawn& spawn, const assets::CharacterModel& model,
                           const game::HeightTables* tables) {
    ActorDraw actor;
    actor.model = &model;
    actor.scale = spawn.heights.model_scale;
    const auto position = spawn.display_valid ? spawn.display_position : spawn.position;
    actor.position = position + glm::vec3(0.0f, 0.0f, actor_model_z_offset(model, actor.scale, tables) +
                                                      spawn.debug_model_rise);
    actor.yaw = game::heading_to_yaw(spawn.display_valid ? spawn.display_heading : spawn.heading);
    return actor;
}

float actor_model_z_offset(const assets::CharacterModel& model, float scale, const game::HeightTables* tables) {
    // The actor's origin is the spawn's z. WLD models are authored with their origin there (ROffset x scale above
    // the feet). EQG models have it at the feet, and the animation loader lowers their ROOT_BONE by moddat.ini's
    // ROffset of the model code (model units): ROffset x scale in the world (game/spawn_heights.h eqg_root_drop).
    if (!model.eqg) return 0.0f;
    return -game::eqg_root_drop(tables, model.root_offset_code.empty() ? model.code : model.root_offset_code, scale);
}

} // namespace hailstone::render
