#include "render/actor_animate.h"

#include "core/log.h"
#include "game/anim_layers.h"
#include "game/animation_types.h"
#include "game/appearance.h"
#include "game/coords.h"
#include "game/eq_names.h"
#include "game/race_models.h"
#include "game/world_state.h"
#include "render/actor_packs.h"
#include "render/corpse_pose.h"

namespace hailstone::render {
namespace {

// OP_Animation's speed byte is in tenths (HandleWorldMessage's case 0x7177): the packet's 10 is a rate of 1.
constexpr float kActionSpeedTenths = 10.0f;

} // namespace

ActorDraw animate_spawn(SpawnAnimation& st, const SpawnAnimationStep& step) {
    const game::Spawn& s = *step.spawn;
    const game::WorldState& world = *step.world;
    const PlayerMotion& player = *step.player;
    const assets::CharacterModel* model = step.model;
    std::minstd_rand& rng = *step.rng;
    const std::uint32_t id = step.id;
    const glm::vec3 pos = step.position;
    const float heading = step.heading;
    const float scale = s.heights.model_scale; // the actor's scale: SetHeights' +0x31c (game/spawn_heights.h)
    const bool fresh = step.fresh, was_alive = step.was_alive;
    const bool dead = spawn_dead(s.is_corpse, s.stand_state);
    const float dt = step.dt, skipped = step.skipped;
    const auto* rm = game::find_race_model(s.race, s.gender);
    const bool new_style = model->eqg && rm && (rm->flags & game::kNewStyleModel);
    // A tunic-point model plays its holding variants while the spawn holds anything (CharacterModel::clip).
    const bool holding = game::holds_item(s.appearance);
    // An animation pack's rules choose a slot's clip by what the spawn holds and whether it is aggressive.
    assets::PackState pack = spawn_pack_state(s);
    if (!model->pack_sets.empty()) {
        if (!st.pack_plays) st.pack_plays = std::make_shared<SpawnPackPlays>(rng);
        st.pack_plays->set_play(s.action_seq);
        pack.chooser = st.pack_plays.get();
    }
    auto find_clip = [&](std::string_view c) { return model->clip(c, holding, pack); };
    auto has_clip = [&](std::string_view c) { return find_clip(c) != nullptr; };
    auto rand_int = [&rng] { return static_cast<int>(rng() & 0x7fff); }; // the C rand()'s range
    const game::Spawn* mount = nullptr;
    if (auto m = s.mount_id ? world.spawns.find(s.mount_id) : world.spawns.end(); m != world.spawns.end())
        mount = &m->second;
    const bool is_player = id == world.player_id;
    // PlayerBase::HasProperty(1): the humanoid body type.
    const bool humanoid = s.has_property(1);
    ActorLayers& layers = st.layers;
    if (skipped > 0.0f) layers.advance_skipped(skipped);
    GroupTrack& lower = layers.group[game::kLowerBones];
    // Keep one-shot actions and their classic follow-up queue in control during a correction.
    const bool allow_correction = !is_player && !layers.action &&
                                  (!st.action_seq_known || s.action_seq == st.action_seq);
    const auto motion_input = is_player && player.valid
                                  ? game::Spawn::AnimationMotion{player.velocity, player.speed_run}
                                  : s.animation_motion(allow_correction);

    // The movement / posture clip as the original chooses it (game/spawn_animation.h).
    game::SpawnAnimInput in;
    in.velocity = motion_input.velocity;
    in.speed_run = motion_input.speed_run;
    in.mounted = mount != nullptr;
    if (mount && new_style) {
        in.velocity = mount->stalled ? glm::vec3(0.0f) : mount->velocity;
        in.speed_run = mount->stalled ? 0.0f : mount->speed_run;
    }
    in.feet_wet = is_player && player.valid ? player.feet_wet : s.feet_wet;
    in.body_wet = is_player && player.valid ? player.body_wet : s.body_wet;
    in.walk_speed = s.walk_speed;
    in.run_speed = s.run_speed;
    in.stand_state = s.stand_state;
    in.npc = s.is_npc;
    in.race = s.race;
    in.gender = s.gender;
    in.new_style = new_style;
    st.new_style = new_style;
    in.new_style_race = rm && (rm->flags & game::kNewStyleModel);
    in.model_scale = scale;
    in.local_player = is_player;
    in.now_ms = step.now_ms;
    in.player_state = s.player_state;
    in.speed_heading = is_player && player.valid ? player.speed_heading : s.speed_heading;
    in.turning = in.speed_heading != 0.0f;
    // 0x4b01dd reads the global auto-attack switch (0xe635aa) without a local-player check, and 0x509340
    // updates every spawn: the fidget is suppressed for all actors while the player's auto attack is on.
    in.attacking = player.attacking;
    in.owner_id = s.pet_owner_id;
    in.first_person = is_player && player.first_person;
    in.suppress_fidgets = s.suppress_fidgets;
    in.weapon_animation_column = s.weapon_animation_columns[0];
    if (!new_style) in.follow_up = layers.follow_up;
    in.colliding_type = is_player && player.valid ? player.colliding_type : s.colliding_type;
    // 0x4afc90's flags: +0x129 (UseLuclinElementals) and the animation set's +0x34, which
    // InitAnimationTracks @0x407800 sets for a model with a TUNIC_POINT dag.
    in.luclin_elementals = world.luclin_elementals;
    in.tunic_point = model->tunic_point;
    const bool done = st.motion_clip && lower.clip == st.motion_clip && !lower.loop &&
                      lower.time >= st.motion_clip->duration_seconds();
    // The animation playing (+0x10c0) before the movement choice: 0x4b15b0's stand path reads it, not what
    // the movement choice starts this frame.
    const std::uint8_t playing_before = st.anim.anim;
    game::SpawnAnimChoice choice = game::choose_spawn_animation(
        st.anim, in, find_clip, done, [&rng] { return 1 + static_cast<int>(rng() % 100); }, rand_int);
    if (choice.restart && !s.is_npc) // players only: NPCs would flood the log
        log::debug("animation: {} ({}) plays {} (rate {:.3f}{}{})", s.name, id, choice.clip, choice.rate,
                   choice.reverse ? ", reversed" : "", choice.loop ? "" : ", once");
    const assets::AnimationClip* motion = choice.clip.empty() ? nullptr : find_clip(choice.clip);
    if (!motion) motion = &model->first_clip({"P01", "O01", "L01"}, holding);
    st.motion_clip = motion;
    // A stand request that played P08 from +0x10c4 leaves 0x20 or 0x47 there (0x4b15b0's idle path).
    if (!new_style && layers.follow_up == static_cast<std::uint8_t>(AnimationType::StandAfter))
        layers.follow_up = choice.follow_up;

    // What both bone groups play without an action.
    LayerRequest req;
    req.new_style = new_style;
    req.mounted = mount != nullptr;
    req.humanoid = humanoid;
    req.speed_run = motion_input.speed_run;
    req.follow_up_after = choice.follow_up;
    req.base_column = choice.column;
    if (dead) {
        corpse_request(req, model->first_clip({"D05", "D04", "P01"}, holding),
                       corpse_starts_at_end(fresh, was_alive, dead));
    } else if (mount && !new_style) {
        // 0x4b15b0 on a rider: its movement and idle animations become the mount race's rider animation
        // (racedata.txt's last field, empty in the shipped file: 0x4a, P09), or 0x4e (L10) while the mount runs
        // at its run speed or faster. Hailstone provides a seated fallback for classic player models without
        // a mounted animation. The rider animation is queued on the legs: an action plays on the upper body.
        const bool full_run = !mount->stalled && mount->run_speed <= mount->speed_run;
        req.base = &model->riding_clip(full_run, holding);
        req.base_anim = full_run ? 0x4e : 0x4a;
    } else {
        req.base = motion;
        req.base_anim = choice.anim;
        req.rate = choice.rate;
        // An M2 creature's walk or run keeps to the ground at the spawn's speed (game::own_stride_rate).
        if (choice.loop)
            if (const auto own = game::own_stride_rate(motion->move_speed, in.velocity, scale)) req.rate = *own;
        req.loop = choice.loop;
        req.reverse = choice.reverse;
        // 0x4b15b0's stand path plays the follow-up +0x10c4 when the movement choice asked for a stand.
        req.stand_request = choice.anim == static_cast<std::uint8_t>(AnimationType::Stand) ||
                            choice.anim == static_cast<std::uint8_t>(AnimationType::StandAfter);
        req.blend_ms = choice.blend_ms;
        req.restart = choice.restart && lower.clip == motion;
    }

    // /debug_anipack_play: the clip asked for on the whole body, looping, and no action over it.
    const bool debug = step.debug_clip && !dead;
    if (debug) {
        req.base = step.debug_clip;
        req.rate = step.debug_clip->pack_speed;
        req.loop = true;
        req.reverse = false;
        req.stand_request = false;
        req.restart = step.debug_restart && lower.clip == req.base;
        layers.action = nullptr;
        layers.action_on_legs = false;
        layers.follow_clip = nullptr;
    }

    // A new OP_Animation action starts its one-shot clip (game/spawn_animation.h action_clip: a classic model's
    // replacement for a clip it lacks, a new-style model's sequence track), at the packet's speed / 10
    // (HandleWorldMessage's case 0x7177); it becomes the animation playing (+0x10c0), on the upper body alone
    // or on the whole body (render/actor_layers.h).
    if (!st.action_seq_known) {
        st.action_seq = s.action_seq; // an action from before we drew it is not replayed
        st.action_seq_known = true;
    } else if (debug) {
        st.action_seq = s.action_seq; // not played over the debug clip, nor afterwards
    } else if (s.action_seq != st.action_seq) {
        st.action_seq = s.action_seq;
        game::ActionGate gate{static_cast<std::uint8_t>(game::rules_class(s.class_id)), in.stand_state, game::holds_instrument(s)};
        game::NewStyleTrackInput track_in{s.player_state, st.anim.anim, in.weapon_animation_column, mount != nullptr};
        std::uint8_t playing = s.action;
        std::uint8_t normalized = s.action;
        bool stand_request = false;
        std::string code = game::action_clip(s.action, has_clip, new_style, track_in, rand_int, &playing,
                                             &stand_request, &normalized, &gate);
        req.action_column = game::new_style_clip_column(code);
        // A pack's slot asked again while its clip plays and the game would let it go on: the same clip, with
        // no draw from the slot's set (ActorLayers::keeps_action; a Hailstone extension, look-only).
        const bool kept = !code.empty() && model->pack_rules.contains(code) &&
                          layers.keeps_action(s.action, playing, req.action_column, new_style);
        const assets::AnimationClip* c =
            kept ? layers.action : code.empty() ? nullptr : model->clip(code, holding, pack);
        // 0x4b15b0 runs the action's rate through 0x4afc90 too (the packet's speed / 10 is its input), so a
        // Luclin elemental's action and a styled model's D05 play at twice the rate. New-style models do not
        // (0x58afa0 has no such call).
        // An animation pack's clip setting (AnimationClip::pack_speed) scales the action's rate too, as it does
        // a movement's (game::choose_spawn_animation), and a pack's clip skips the styled female's doubled
        // attacks (game::pack_action_rate) unless it is the game's own at a pack's settings (pack_game); a
        // Hailstone extension, look-only.
        const auto classic_rate =
            (c && c->from_pack && !c->pack_game) ? game::pack_action_rate : game::classic_action_rate;
        const float rate =
            (new_style ? s.action_speed / kActionSpeedTenths
                       : classic_rate(playing, s.action_speed / kActionSpeedTenths, s.race, s.gender,
                                      in.tunic_point, in.luclin_elementals)) *
            (c ? c->pack_speed : 1.0f);
        const bool started = c && layers.start_action(c, s.action, playing, rate, req, kept);
        log::debug("animation: {} ({}) action {} speed {} -> {}{}", s.name, id, s.action, s.action_speed,
                   code.empty() ? "nothing" : code,
                   started ? (layers.action_on_legs ? "" : " (upper body)") : (c ? " (not played)" : ""));
        if (started) st.anim.anim = playing;
        // 0x4b15b0's stand path (a P01 request, or a clip and 0x4b1210 replacement both missing): P01 / P08
        // on the base, looping and forward, or the follow-up +0x10c4 as an action. A corpse, a posture change
        // and an unfinished action the stand may not interrupt keep what plays; the same clip keeps its phase.
        else if (stand_request && !st.anim.posture) {
            const game::ClassicStand stand =
                game::classic_stand_request(normalized, playing_before, in.stand_state, has_clip,
                                            {s.action, s.race, in.local_player && in.first_person});
            if (!stand.clip.empty()) {
                const assets::AnimationClip* stand_clip = model->clip(stand.clip, holding, pack);
                // The sit clip keeps the packet's speed; the stand fallback is 1.0 (0x4b1a70).
                const float speed = stand.sit ? s.action_speed / kActionSpeedTenths : 1.0f;
                const float stand_rate = game::classic_action_rate(stand.anim, speed, s.race, s.gender,
                                                                  in.tunic_point, in.luclin_elementals) *
                                         (stand_clip ? stand_clip->pack_speed : 1.0f);
                // 0x4b1a6a: the chosen P07 goes past the stand fallback as the packet's action (one-shot,
                // packet speed), without consuming the stand queue.
                const bool played = stand.sit
                                        ? layers.start_action(stand_clip, s.action, stand.anim, stand_rate, req)
                                        : layers.start_stand(stand_clip, s.action, stand.anim, stand_rate, req);
                if (played) {
                    st.anim.anim = stand.anim;
                    // 0x4b1a7e: after the follow-up plays, +0x10c4 becomes P01 or P08 from the animation
                    // playing before the movement choice, never the action just played.
                    if (!stand.sit) req.follow_up_after = game::classic_follow_up_after(playing_before);
                }
            }
        }
    }
    layers.step(req, dt);
    // Classic models: 0x4b15b0 sets +0x10c0 only for a request it starts, so while the layers keep an
    // action the action is the animation playing that the next stand and idle requests look at
    // (game::classic_plain_stand_after); a walk or run the legs took under it is.
    if (!new_style && layers.action && !layers.legs_took_motion) st.anim.anim = layers.action_anim;

    ActorDraw a;
    a.model = model;
    a.mesh = step.mesh;
    a.position = pos + glm::vec3(0.0f, 0.0f, actor_model_z_offset(*model, scale, world.height_tables.get()) +
                                                s.debug_model_rise);
    a.yaw = game::heading_to_yaw(heading);
    a.scale = scale;
    a.clip = lower.clip;
    a.holding = holding;
    a.pack = pack;
    a.pack_plays = st.pack_plays;
    a.time = lower.shown_time();
    a.loop = lower.loop;
    a.previous_clip = lower.blend < 1.0f ? lower.previous : nullptr;
    a.previous_time = lower.shown_previous_time();
    a.previous_loop = lower.previous_loop;
    a.blend = lower.weight();
    if (layers.split()) {
        const GroupTrack& upper = layers.group[game::kUpperBones];
        a.upper_clip = upper.clip;
        a.upper_time = upper.shown_time();
        a.upper_loop = upper.loop;
        a.upper_previous_clip = upper.blend < 1.0f ? upper.previous : nullptr;
        a.upper_previous_time = upper.shown_previous_time();
        a.upper_previous_loop = upper.previous_loop;
        a.upper_blend = upper.weight();
        a.bone_groups = step.bone_groups;
    }
    // Seated on the mount's dag 0xe as it is drawn this frame (a mount without the dag, or not drawn, leaves the rider
    // where its spawn is).
    if (mount && step.mount) actor_seat_rider(*step.mount, a, world.height_tables.get());
    a.global_ms = step.global_ms;
    a.camera_view = step.camera_view;
    a.motion_key = std::uint64_t{id} + 1;

    // Hailstone's head tracking (render/head_look.h, look-only): the neck and head turn toward whom the spawn looks
    // at, from the head's joint as the model is placed (a rider's on its mount). Not in first person (the camera is
    // the eyes), nor over /debug_anipack_play's clip. Actions keep it: it turns on top of the clip's own head motion,
    // and a repeated attack would otherwise flick it in and out. An NPC that looks at nobody else looks at the player
    // close in front of it. A spawn with nobody to look at and its head at rest, nearly all of them, does nothing here.
    const HeadLookTargets* look_targets = step.look_targets;
    std::uint32_t at = 0;
    if (look_targets && look_targets->enabled && !in.first_person && !debug) {
        at = head_look_at(id, world, *look_targets);
        if (!at) at = head_near_at(id, world, *look_targets);
    }
    if (at || !head_look_idle(st.look)) {
        std::optional<glm::vec3> aim;
        if (prepare_head_look(st.look, *model) && at) {
            const glm::mat4 placed = actor_draw_matrix(a);
            // From the head as drawn to the other's head as drawn (HeadLookTargets::head_at; a dead one's body on the
            // ground, head_look_eye), so the spawns' sizes as seen count, not their races' heights.
            const glm::vec3 eye(placed * glm::vec4(st.look.head_rest, 1.0f));
            const game::Spawn& other = world.spawns.at(at);
            glm::vec3 their_eye = head_look_eye(other);
            if (look_targets->head_at && !spawn_dead(other.is_corpse, other.stand_state))
                if (const auto head = look_targets->head_at(at)) their_eye = *head;
            const glm::vec3 to = their_eye - eye;
            // A target fighting the player and the player looking back at it heed no distance (head_look_unlimited).
            if (glm::dot(to, to) <= head_look_limits::kRange * head_look_limits::kRange ||
                head_look_unlimited(id, at, world, *look_targets)) {
                const glm::vec3 toward = glm::inverse(glm::mat3(placed)) * to;
                // Not through a wall: the sight line runs head to head. Only for one in front: the cone, which costs
                // nothing beside it, first.
                if (!head_look_in_cone(st.look, toward)) st.look.sight_wait -= dt;
                else if (head_look_in_sight(st.look, at, eye, their_eye, dt, *look_targets, head_look_first_wait(id)))
                    aim = toward;
            }
        }
        step_head_look(st.look, aim, dt);
        a.look = head_look_pose(st.look);
    }
    return a;
}

} // namespace hailstone::render
