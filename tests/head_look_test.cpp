// Hailstone's head tracking (render/head_look.h): who looks at whom, the cone and its easing, the bones a Luclin model
// turns, and the turn itself on a pose, alone and through animate_spawn.
#include <doctest/doctest.h>

#include <cmath>
#include <random>
#include <set>

#include <glm/gtc/quaternion.hpp>

#include "game/spell_book.h"
#include "game/world_state.h"
#include "render/actor_animate.h"
#include "render/actor_layers.h"
#include "render/head_look.h"

using namespace hailstone;
using namespace hailstone::render;

namespace {

namespace lim = head_look_limits;

constexpr float kDeg = lim::kDegrees;

// A Luclin-like skeleton: root, chest, neck, head; a clavicle under the neck (as every Luclin race has it) and a nose
// under the head. The bones stand along +Z, the nose in front (+X).
assets::CharacterModel luclin_model() {
    assets::CharacterModel m;
    m.code = "HUM";
    m.luclin = true;
    m.bone_names = {"HUM_TRACK",        "HUMCHCHEST_TRACK", "HUMNENECK_TRACK",
                    "HUMHEHEAD_TRACK",  "HUMBICLAVL_TRACK", "HUMFANOSE_TRACK"};
    m.parents = {-1, 0, 1, 2, 2, 3};
    m.order = {0, 1, 2, 3, 4, 5};
    const glm::vec3 at[] = {{0, 0, 0}, {0, 0, 2}, {0, 0, 1}, {0, 0, 0.5f}, {0, 0.5f, 0}, {0.3f, 0, 0}};
    for (const char* code : {"", "P01"}) {
        auto& clip = m.clips[code];
        clip.frame_count = 1;
        clip.tracks.resize(6);
        for (std::size_t b = 0; b < 6; ++b) {
            assets::BonePose p;
            p.translation = at[b];
            clip.tracks[b].push_back(p);
        }
    }
    return m;
}

std::vector<glm::mat4> rest_pose(const assets::CharacterModel& m) {
    std::vector<assets::BonePose> local;
    std::vector<glm::mat4> world;
    m.sample_local(*m.clip(""), 0.0f, true, local);
    m.compose(local, world);
    return world;
}

glm::vec3 origin_of(const glm::mat4& m) { return glm::vec3(m[3]); }

void check_near(const glm::vec3& a, const glm::vec3& b) {
    CHECK(a.x == doctest::Approx(b.x).epsilon(1e-4));
    CHECK(a.y == doctest::Approx(b.y).epsilon(1e-4));
    CHECK(a.z == doctest::Approx(b.z).epsilon(1e-4));
}

game::Spawn& add_spawn(game::WorldState& w, std::uint32_t id, glm::vec3 at) {
    auto& s = w.spawns[id];
    s.id = id;
    s.position = at;
    s.heights.avatar_height = 3.0f;
    s.heights.view_height = 5.0f;
    s.heights.model_scale = 1.0f;
    return s;
}

// Runs `state` toward `aim` for `seconds` in 60 Hz frames.
void run(HeadLookState& state, const std::optional<glm::vec3>& aim, float seconds) {
    for (float t = 0.0f; t < seconds; t += 1.0f / 60.0f) step_head_look(state, aim, 1.0f / 60.0f);
}

glm::vec3 at_yaw(float degrees) { return {std::cos(degrees * kDeg), std::sin(degrees * kDeg), 0.0f}; }

} // namespace

TEST_CASE("Head tracking: the player looks at their target, the target at the player or in combat its own, the pet at its") {
    game::WorldState w;
    w.player_id = 1;
    add_spawn(w, 1, {0, 0, 0});
    add_spawn(w, 2, {10, 0, 0});
    add_spawn(w, 3, {0, 10, 0});
    add_spawn(w, 4, {5, 5, 0});
    HeadLookTargets t;
    t.enabled = true;

    CHECK(head_look_at(1, w, t) == 0); // no target
    w.target_id = 2;
    CHECK(head_look_at(1, w, t) == 2);
    // The target out of combat: the player, its own target known or not, an NPC or a player character alike.
    CHECK(head_look_at(2, w, t) == 1);
    t.target_of_target = 3;
    CHECK(head_look_at(2, w, t) == 1);
    w.spawns.at(2).is_npc = true;
    CHECK(head_look_at(2, w, t) == 1);
    w.spawns.at(2).is_npc = false;
    t.target_of_target = 0;
    // In combat, with nothing known of its target: ahead.
    w.spawns.at(2).player_state = 0x4;
    CHECK(head_look_at(2, w, t) == 0);
    // In combat, its target known: that one.
    t.target_of_target = 3;
    CHECK(head_look_at(2, w, t) == 3);
    // Nobody else turns.
    CHECK(head_look_at(3, w, t) == 0);
    // The pet at its target.
    t.pet = 4;
    t.pet_target = 3;
    CHECK(head_look_at(4, w, t) == 3);
    // Nobody looks at itself, at someone gone, or while dead.
    t.target_of_target = 2;
    CHECK(head_look_at(2, w, t) == 0);
    w.target_id = 1;
    CHECK(head_look_at(1, w, t) == 0);
    w.target_id = 9;
    CHECK(head_look_at(1, w, t) == 0);
    w.target_id = 2;
    w.spawns.at(1).is_corpse = true;
    CHECK(head_look_at(1, w, t) == 0);
}

TEST_CASE("Head tracking: no distance limits the player and their target while it fights them") {
    game::WorldState w;
    w.player_id = 1;
    add_spawn(w, 1, {0, 0, 0});
    auto& foe = add_spawn(w, 2, {500, 0, 0});
    add_spawn(w, 3, {0, 500, 0});
    w.target_id = 2;
    HeadLookTargets t;
    t.enabled = true;
    // Not fighting, or fighting someone else: the distance holds.
    CHECK_FALSE(head_look_unlimited(2, 1, w, t));
    foe.player_state = 0x4;
    t.target_of_target = 3;
    CHECK_FALSE(head_look_unlimited(2, 3, w, t));
    CHECK_FALSE(head_look_unlimited(1, 2, w, t));
    // Fighting the player: neither the target's look at them nor theirs back.
    t.target_of_target = 1;
    CHECK(head_look_unlimited(2, 1, w, t));
    CHECK(head_look_unlimited(1, 2, w, t));
    // Nobody else's.
    CHECK_FALSE(head_look_unlimited(3, 1, w, t));
    CHECK_FALSE(head_look_unlimited(2, 3, w, t));
    // Its target the player, but not in combat: the distance holds.
    foe.player_state = 0;
    CHECK_FALSE(head_look_unlimited(2, 1, w, t));
}

TEST_CASE("Head tracking: a spawn's eye is ViewHeight above its feet, where it is drawn") {
    game::WorldState w;
    auto& s = add_spawn(w, 1, {1, 2, 10});
    check_near(head_look_eye(s), {1, 2, 12}); // 10 - 3 (AvatarHeight) + 5 (ViewHeight)
    s.display_valid = true;
    s.display_position = {4, 5, 20};
    check_near(head_look_eye(s), {4, 5, 22});
    // A /debug_model spawn's look is raised, its eye with it.
    s.debug_model_rise = 1.5f;
    check_near(head_look_eye(s), {4, 5, 23.5f});
    s.debug_model_rise = 0.0f;
    // A corpse lies on the ground: its body, kLyingEye of its ViewHeight above its feet, not its standing eye.
    s.is_corpse = true;
    check_near(head_look_eye(s), {4, 5, 20.0f - 3.0f + lim::kLyingEye * 5.0f});
    s.is_corpse = false;
    s.stand_state = game::kStandDead;
    check_near(head_look_eye(s), {4, 5, 20.0f - 3.0f + lim::kLyingEye * 5.0f});
}

TEST_CASE("Head tracking: the turn eases to an aim within the cone and back ahead") {
    HeadLookState st;
    // Straight ahead: nothing to turn.
    run(st, glm::vec3(1, 0, 0), 1.0f);
    CHECK(st.yaw == 0.0f);
    CHECK(st.pitch == 0.0f);
    CHECK_FALSE(head_look_pose(st).active());

    // 45 degrees to the left: eased, not at once, and there in two seconds.
    step_head_look(st, at_yaw(45.0f), 1.0f / 60.0f);
    CHECK(st.yaw > 0.0f);
    CHECK(st.yaw < 45.0f * kDeg);
    run(st, at_yaw(45.0f), 2.0f);
    CHECK(st.yaw == doctest::Approx(45.0f * kDeg).epsilon(1e-3));
    CHECK(st.engaged);

    // No faster than kMaxSpeed.
    const float before = st.yaw;
    step_head_look(st, at_yaw(-45.0f), 0.1f);
    CHECK(before - st.yaw <= lim::kMaxSpeed * 0.1f + 1e-5f);

    // No aim: back ahead, and exactly so once settled.
    run(st, std::nullopt, 2.0f);
    CHECK(st.yaw == 0.0f);
    CHECK(st.yaw_speed == 0.0f);
    CHECK_FALSE(st.engaged);
}

TEST_CASE("Head tracking: the cone clamps the turn, lets go past its release and takes up again inside it") {
    HeadLookState st;
    // Behind: not followed.
    run(st, at_yaw(120.0f), 1.0f);
    CHECK_FALSE(st.engaged);
    CHECK(st.yaw == 0.0f);
    // Past the cone's edge but not yet engaged: not followed either.
    run(st, at_yaw(62.0f), 1.0f);
    CHECK_FALSE(st.engaged);
    CHECK(st.yaw == 0.0f);
    // Inside: followed.
    run(st, at_yaw(45.0f), 2.0f);
    CHECK(st.engaged);
    CHECK(st.yaw == doctest::Approx(45.0f * kDeg).epsilon(1e-3));
    // Then a little past the edge: still followed, held at the edge.
    run(st, at_yaw(62.0f), 2.0f);
    CHECK(st.engaged);
    CHECK(st.yaw == doctest::Approx(lim::kMaxYaw).epsilon(1e-3));
    // Past the release: let go, back ahead.
    run(st, at_yaw(-95.0f), 2.0f);
    CHECK_FALSE(st.engaged);
    CHECK(st.yaw == 0.0f);

    // Pitch is held within its limits, up and down.
    HeadLookState up;
    run(up, glm::vec3(1, 0, 3), 2.0f);
    CHECK(up.pitch == doctest::Approx(lim::kMaxPitchUp).epsilon(1e-3));
    HeadLookState down;
    run(down, glm::vec3(1, 0, -3), 2.0f);
    CHECK(down.pitch == doctest::Approx(-lim::kMaxPitchDown).epsilon(1e-3));
}

TEST_CASE("Head tracking: a WLD model turns its <code>HEHEAD_TRACK or <code>HE_TRACK and the neck bone above it") {
    auto m = luclin_model();
    std::int32_t neck = -1, head = -1;
    CHECK(find_head_look_bones(m, neck, head));
    CHECK(neck == 2);
    CHECK(head == 3);

    // The froglok's head hangs from its second neck bone.
    m.bone_names[2] = "HUMNENECK02_TRACK";
    CHECK(find_head_look_bones(m, neck, head));
    CHECK(neck == 2);
    // A head straight on the chest (or the pelvis) is the body's front: nothing turns.
    m.parents[3] = 1;
    CHECK_FALSE(find_head_look_bones(m, neck, head));

    // A creature with Luclin's names that is not a Luclin player model (the skeleton's) turns the same.
    auto ske = luclin_model();
    ske.luclin = false;
    CHECK(find_head_look_bones(ske, neck, head));
    CHECK(neck == 2);
    CHECK(head == 3);

    // An underscore after the code (Terris Thule's TRT_NENECK_TRACK, TRT_HEHEAD_TRACK): the same bones.
    auto trt = luclin_model();
    trt.luclin = false;
    trt.code = "TRT";
    trt.bone_names = {"TRT_TRACK",        "TRT_CHCHEST03_TRACK", "TRT_NENECK_TRACK",
                      "TRT_HEHEAD_TRACK", "TRT_BICLAVL_TRACK",   "TRTHEAD_POINT_TRACK"};
    CHECK(find_head_look_bones(trt, neck, head));
    CHECK(neck == 2);
    CHECK(head == 3);

    // The old world's names: <code>HE_TRACK under <code>NE_TRACK, NE2 or NE20 (the wolf's, the dragons').
    auto old = luclin_model();
    old.luclin = false;
    old.bone_names = {"HUM_TRACK", "HUMCH_TRACK", "HUMNE_TRACK", "HUMHE_TRACK", "HUMBI_L_TRACK", "HUMHEAD_POINT_TRACK"};
    CHECK(find_head_look_bones(old, neck, head));
    CHECK(neck == 2);
    CHECK(head == 3);
    old.bone_names[2] = "HUMNE20_TRACK";
    CHECK(find_head_look_bones(old, neck, head));
    CHECK(neck == 2);
    old.bone_names[2] = "HUMPE_TRACK";
    CHECK_FALSE(find_head_look_bones(old, neck, head));

    // No head bone: nothing turns.
    auto headless = luclin_model();
    headless.bone_names[3] = "HUMHEHAIR1_TRACK";
    CHECK_FALSE(find_head_look_bones(headless, neck, head));

    // EQG: HEAD_HEAD under NECK_NECK, with no model code; WLD names on an EQG model are not looked for.
    auto eqg = luclin_model();
    eqg.eqg = true;
    CHECK_FALSE(find_head_look_bones(eqg, neck, head));
    eqg.bone_names = {"ROOT_BONE", "CHEST_CHEST01", "NECK_NECK", "HEAD_HEAD", "ARML_CLAV", "HEAD_NAME"};
    CHECK(find_head_look_bones(eqg, neck, head));
    CHECK(neck == 2);
    CHECK(head == 3);
    // NECK_NECK01 and HEAD_HEAD01, NECK01 and HEAD alone, any case.
    eqg.bone_names[2] = "NECK_NECK01";
    eqg.bone_names[3] = "head_head01";
    CHECK(find_head_look_bones(eqg, neck, head));
    CHECK(head == 3);
    eqg.bone_names[2] = "NECK01";
    eqg.bone_names[3] = "HEAD";
    CHECK(find_head_look_bones(eqg, neck, head));
    CHECK(neck == 2);
    // A HEAD_NECK bone is not a head, and a head straight on the chest does not turn.
    eqg.bone_names[3] = "HEAD_NECK01";
    CHECK_FALSE(find_head_look_bones(eqg, neck, head));
    eqg.bone_names[2] = "CHEST_CHEST02";
    eqg.bone_names[3] = "HEAD_HEAD";
    CHECK_FALSE(find_head_look_bones(eqg, neck, head));
    // An M2 creature's bones name no head: its key bones gave them (CharacterModel::key_neck, key_head).
    auto m2 = eqg;
    m2.bone_names = {"CHEST_M2_0", "CHEST_M2_1", "CHEST_M2_2", "CHEST_M2_3", "CHEST_M2_4", "CHEST_M2_5"};
    CHECK_FALSE(find_head_look_bones(m2, neck, head));
    m2.key_neck = 2;
    m2.key_head = 3;
    m2.live_bones.resize(1); // a global sequence or a billboard: posed apart, turned all the same
    CHECK(find_head_look_bones(m2, neck, head));
    CHECK(neck == 2);
    CHECK(head == 3);
    m2.key_head = 9; // past its bones
    CHECK_FALSE(find_head_look_bones(m2, neck, head));

    // prepare_head_look keeps the head joint at rest.
    HeadLookState st;
    const auto model = luclin_model();
    CHECK(prepare_head_look(st, model));
    CHECK(st.neck == 2);
    CHECK(st.head == 3);
    check_near(st.head_rest, {0, 0, 3.5f});

    // ...as the model stands (P01), not as its rest pose lies: an EQG model's rest pose may lie on its side.
    auto lying = luclin_model();
    lying.clips[""].tracks[0][0].translation = {0, 0, -3};
    lying.clips[""].tracks[0][0].rotation = glm::angleAxis(90.0f * kDeg, glm::vec3(1, 0, 0));
    HeadLookState stood;
    CHECK(prepare_head_look(stood, lying));
    check_near(stood.head_rest, {0, 0, 3.5f});
}

TEST_CASE("Head tracking: an EQG HEAD_NECK chain (a dragon's) spreads the neck's share along it") {
    // The chest, three HEAD_NECK bones up +Z a unit apart, the head, a nose in front of the head and a clavicle under
    // the chain's base.
    assets::CharacterModel m;
    m.code = "DRG";
    m.eqg = true;
    m.bone_names = {"ROOT_BONE",   "CHEST_CHEST04", "HEAD_NECK01", "HEAD_NECK02",
                    "HEAD_NECK03", "HEAD_HEAD",     "HEAD_JAW",    "ARML_CLAV"};
    m.parents = {-1, 0, 1, 2, 3, 4, 5, 2};
    m.order = {0, 1, 2, 3, 4, 5, 6, 7};
    const glm::vec3 at[] = {{0, 0, 0}, {0, 0, 2}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0.3f, 0, 0}, {0, 1, 0}};
    auto& clip = m.clips[""];
    clip.frame_count = 1;
    clip.tracks.resize(8);
    for (std::size_t b = 0; b < 8; ++b) {
        assets::BonePose p;
        p.translation = at[b];
        clip.tracks[b].push_back(p);
    }
    std::int32_t neck = -1, head = -1;
    REQUIRE(find_head_look_bones(m, neck, head));
    CHECK(neck == 4); // the chain's last, the head's parent
    CHECK(head == 5);
    CHECK(head_look_neck_chain(m, neck) == 3);
    HeadLookState st;
    REQUIRE(prepare_head_look(st, m));
    CHECK(st.neck_chain == 3);

    // A quarter turn left: each neck bone a third of the neck's share (9 degrees), the head the rest; the nose ends
    // to the left, the clavicle stays.
    const auto rest = rest_pose(m);
    auto world = rest;
    st.yaw = 90.0f * kDeg;
    HeadLook look = head_look_pose(st);
    apply_head_look(m, look, world);
    for (int i = 0; i < 3; ++i) {
        const float a = 9.0f * static_cast<float>(i + 1) * kDeg;
        check_near(glm::vec3(world[static_cast<std::size_t>(2 + i)][0]), {std::cos(a), std::sin(a), 0.0f});
        check_near(origin_of(world[static_cast<std::size_t>(2 + i)]), origin_of(rest[static_cast<std::size_t>(2 + i)]));
    }
    check_near(origin_of(world[6]), {0.0f, 0.3f, 6.0f});
    CHECK(world[7] == rest[7]);

    // Looking up 30 degrees: the chain curves back, the nose points up 30 all the same.
    world = rest;
    st.yaw = 0.0f;
    st.pitch = 30.0f * kDeg;
    look = head_look_pose(st);
    apply_head_look(m, look, world);
    const glm::vec3 nose = origin_of(world[6]) - origin_of(world[5]);
    check_near(nose, 0.3f * glm::vec3(std::cos(30.0f * kDeg), 0.0f, std::sin(30.0f * kDeg)));
    CHECK(origin_of(world[5]).x < 0.0f); // the head tipped back with the neck

    // One HEAD_NECK bone with the clavicles under it (the bat's): a chain of one, the clavicles staying.
    m.bone_names[2] = "CHEST_CHEST05";
    m.bone_names[3] = "SPINE_SPINE01";
    CHECK(head_look_neck_chain(m, 4) == 1);
    m.parents[7] = 4;
    HeadLookState bat;
    REQUIRE(prepare_head_look(bat, m));
    CHECK(bat.neck == 4);
    CHECK(bat.neck_chain == 1);
    world = rest_pose(m);
    const auto bat_rest = world;
    bat.yaw = 90.0f * kDeg;
    apply_head_look(m, head_look_pose(bat), world);
    CHECK(world[7] == bat_rest[7]);
}

TEST_CASE("Head tracking: the turn moves the head and what hangs from it, not the shoulders") {
    const auto m = luclin_model();
    const auto rest = rest_pose(m);

    // None: the pose is untouched.
    auto none = rest;
    apply_head_look(m, HeadLook{}, none);
    HeadLook zero{2, 3, 0.0f, 0.0f};
    apply_head_look(m, zero, none);
    CHECK(none == rest);

    // A quarter turn to the left: the nose goes from in front to the left, about the head's joint.
    auto world = rest;
    apply_head_look(m, HeadLook{2, 3, 90.0f * kDeg, 0.0f}, world);
    check_near(origin_of(world[5]), {0.0f, 0.3f, 3.5f});
    check_near(origin_of(world[3]), {0.0f, 0.0f, 3.5f});
    // The neck turns its share about its own joint, staying where it is.
    check_near(origin_of(world[2]), {0.0f, 0.0f, 3.0f});
    check_near(glm::vec3(world[2][0]), {std::cos(27.0f * kDeg), std::sin(27.0f * kDeg), 0.0f});
    // The head the whole turn.
    check_near(glm::vec3(world[3][0]), {0.0f, 1.0f, 0.0f});
    // The chest and the clavicle under the neck stay.
    CHECK(world[0] == rest[0]);
    CHECK(world[1] == rest[1]);
    CHECK(world[4] == rest[4]);

    // Looking up 30 degrees: the neck's share tips the head's joint back a little, and the nose points up 30.
    world = rest;
    apply_head_look(m, HeadLook{2, 3, 0.0f, 30.0f * kDeg}, world);
    const float neck_pitch = 9.0f * kDeg; // 30 % of 30
    const glm::vec3 head_at(-0.5f * std::sin(neck_pitch), 0.0f, 3.0f + 0.5f * std::cos(neck_pitch));
    check_near(origin_of(world[3]), head_at);
    check_near(origin_of(world[5]), head_at + 0.3f * glm::vec3(std::cos(30.0f * kDeg), 0.0f, std::sin(30.0f * kDeg)));
    CHECK(world[4] == rest[4]);

    // A jaw hung from the neck (the wolf's) turns with the head: the whole quarter turn, about the head's axis.
    auto jawed = luclin_model();
    jawed.bone_names[4] = "HUMJA_TRACK";
    world = rest_pose(jawed);
    apply_head_look(jawed, HeadLook{2, 3, 90.0f * kDeg, 0.0f}, world);
    check_near(origin_of(world[4]), {-0.5f, 0.0f, 3.0f});

    // On EQG the neck's HEAD_* children (HRS's HEAD_PTAIL_TOP) turn with the head, its clavicles stay.
    auto maned = luclin_model();
    maned.eqg = true;
    maned.bone_names = {"ROOT_BONE", "CHEST_CHEST01", "NECK_NECK", "HEAD_HEAD", "HEAD_PTAIL_TOP", "HEAD_NAME"};
    world = rest_pose(maned);
    apply_head_look(maned, HeadLook{2, 3, 90.0f * kDeg, 0.0f}, world);
    check_near(origin_of(world[4]), {-0.5f, 0.0f, 3.0f});
    maned.bone_names[4] = "ARML_CLAV";
    world = rest_pose(maned);
    apply_head_look(maned, HeadLook{2, 3, 90.0f * kDeg, 0.0f}, world);
    CHECK(world[4] == rest[4]);

    // pose_actor applies the PoseInput's look after the clip.
    PoseInput in;
    in.clip = m.clip("P01");
    in.look = HeadLook{2, 3, 90.0f * kDeg, 0.0f};
    std::vector<assets::BonePose> local, previous;
    std::vector<glm::mat4> posed;
    pose_actor(m, in, local, previous, posed);
    check_near(origin_of(posed[5]), {0.0f, 0.3f, 3.5f});
}

TEST_CASE("Head tracking: an M2 creature's neck and head turn about their pivots, not their matrices' origins") {
    // An M2 rig: every bone's matrix is the identity at rest (it moves vertices where they lie), the joints are
    // pivots: the neck at (0, 0, 3), the head at (0, 0, 3.5), a nose vertex in front of the head at (0.3, 0, 3.5).
    auto m = luclin_model();
    m.eqg = true;
    m.bone_names = {"CHEST_M2_0", "CHEST_M2_1", "CHEST_M2_2", "CHEST_M2_3", "CHEST_M2_4", "CHEST_M2_5"};
    for (auto& [code, clip] : m.clips) {
        clip.tracks.clear();
        clip.tracks.resize(6);
        for (auto& track : clip.tracks) track.push_back(assets::BonePose{});
    }
    m.key_neck = 2;
    m.key_head = 3;
    m.key_neck_at = {0, 0, 3};
    m.key_head_at = {0, 0, 3.5f};
    const glm::vec4 nose(0.3f, 0.0f, 3.5f, 1.0f);

    HeadLookState st;
    REQUIRE(prepare_head_look(st, m));
    check_near(st.head_rest, {0, 0, 3.5f}); // the head's pivot, not its matrix's origin (the feet)

    // A quarter turn left: the nose goes round the head's pivot, the head stays on the neck.
    st.yaw = 90.0f * kDeg;
    auto world = rest_pose(m);
    apply_head_look(m, head_look_pose(st), world);
    check_near(glm::vec3(world[3] * nose), {0.0f, 0.3f, 3.5f});
    check_near(glm::vec3(world[3] * glm::vec4(m.key_head_at, 1.0f)), {0, 0, 3.5f});
    check_near(glm::vec3(world[5] * nose), {0.0f, 0.3f, 3.5f}); // a bone under the head with it
    CHECK(world[4] == glm::mat4(1.0f));                          // the neck's other child stays
    // Looking up 30 degrees: the neck's share tips the head's pivot back about the neck's, not about the feet.
    st.yaw = 0.0f;
    st.pitch = 30.0f * kDeg;
    world = rest_pose(m);
    apply_head_look(m, head_look_pose(st), world);
    const float neck_pitch = 9.0f * kDeg;
    const glm::vec3 head_at(-0.5f * std::sin(neck_pitch), 0.0f, 3.0f + 0.5f * std::cos(neck_pitch));
    check_near(glm::vec3(world[3] * glm::vec4(m.key_head_at, 1.0f)), head_at);
    check_near(glm::vec3(world[3] * nose), head_at + 0.3f * glm::vec3(std::cos(30.0f * kDeg), 0.0f,
                                                                       std::sin(30.0f * kDeg)));
}

TEST_CASE("Head tracking: animate_spawn turns the player's head toward their target, and not when it is off") {
    const auto model = luclin_model();
    game::WorldState world;
    world.player_id = 1;
    auto& me = add_spawn(world, 1, {0, 0, 0});
    me.race = 1;
    add_spawn(world, 2, {0, 0, 0});
    world.target_id = 2;
    PlayerMotion player;
    std::minstd_rand rng{1};
    HeadLookTargets targets;
    targets.enabled = true;

    auto step = [&](SpawnAnimation& state, bool fresh) {
        SpawnAnimationStep in;
        in.id = 1;
        in.spawn = &world.spawns.at(1);
        in.world = &world;
        in.player = &player;
        in.model = &model;
        in.position = in.spawn->position;
        in.heading = in.spawn->heading;
        in.fresh = fresh;
        in.dt = 1.0f / 60.0f;
        in.now_ms = 1000;
        in.rng = &rng;
        in.look_targets = &targets;
        return animate_spawn(state, in);
    };
    auto frames = [&](SpawnAnimation& state, ActorDraw& a) {
        for (int i = 0; i < 120; ++i) a = step(state, false);
    };

    SpawnAnimation state;
    ActorDraw a = step(state, true);
    // The body's front and left in the world, as it is placed.
    const glm::mat3 placed(actor_draw_matrix(a));
    const glm::vec3 front = glm::normalize(placed * glm::vec3(1, 0, 0));
    const glm::vec3 left = glm::normalize(placed * glm::vec3(0, 1, 0));

    // Behind: not followed.
    world.spawns.at(2).position = -20.0f * front;
    frames(state, a);
    CHECK_FALSE(a.look.active());

    // Ahead and to the left: followed, by the angle round from the body's front.
    world.spawns.at(2).position = 20.0f * front + 10.0f * left;
    frames(state, a);
    CHECK(a.look.active());
    CHECK(a.look.head == 3);
    CHECK(a.look.neck == 2);
    CHECK(a.look.yaw == doctest::Approx(std::atan2(10.0f, 20.0f)).epsilon(1e-2));
    CHECK(actor_pose_input(a).look.yaw == a.look.yaw);

    // Out of range: back ahead.
    world.spawns.at(2).position = 200.0f * front;
    frames(state, a);
    CHECK_FALSE(a.look.active());
    // ...unless the target fights the player: then no distance limits the look.
    world.spawns.at(2).position = 200.0f * front + 100.0f * left;
    frames(state, a);
    CHECK_FALSE(a.look.active());
    world.spawns.at(2).player_state = 0x8;
    targets.target_of_target = 1;
    frames(state, a);
    CHECK(a.look.active());
    CHECK(a.look.yaw == doctest::Approx(std::atan2(100.0f, 200.0f)).epsilon(1e-2));
    world.spawns.at(2).player_state = 0;
    targets.target_of_target = 0;
    world.spawns.at(2).position = 20.0f * front + 10.0f * left;
    frames(state, a);
    CHECK(a.look.active());

    // The other's head as drawn (the renderer's HeadLookTargets::head_at: a pet drawn small, say) is aimed at, not
    // its race's eye height: here drawn to the right of where it stands.
    targets.head_at = [&](std::uint32_t at) -> std::optional<glm::vec3> {
        if (at != 2) return std::nullopt;
        return world.spawns.at(2).position - 20.0f * left + glm::vec3(0, 0, 2);
    };
    frames(state, a);
    CHECK(a.look.yaw == doctest::Approx(-std::atan2(10.0f, 20.0f)).epsilon(1e-2));
    targets.head_at = nullptr;
    frames(state, a);

    // A corpse targeted: the head goes down to it, not up to where its eyes stood.
    world.spawns.at(2).position = 8.0f * front + 4.0f * left;
    frames(state, a);
    const float standing = a.look.pitch;
    world.spawns.at(2).is_corpse = true;
    frames(state, a);
    CHECK(a.look.pitch < standing - 5.0f * kDeg);
    world.spawns.at(2).is_corpse = false;
    world.spawns.at(2).position = 20.0f * front + 10.0f * left;
    frames(state, a);

    // In first person the head does not turn.
    player.first_person = true;
    frames(state, a);
    CHECK_FALSE(a.look.active());
    player.first_person = false;
    frames(state, a);
    CHECK(a.look.active());

    // A wall between: back ahead; the sight line runs eye to eye and is cast about kSightEvery apart.
    bool wall = true;
    int casts = 0;
    glm::vec3 cast_from{0.0f}, cast_to{0.0f};
    targets.in_sight = [&](const glm::vec3& from, const glm::vec3& to) {
        ++casts;
        cast_from = from;
        cast_to = to;
        return !wall;
    };
    frames(state, a); // two seconds
    CHECK_FALSE(a.look.active());
    CHECK(casts >= 15);
    CHECK(casts <= 22);
    // Head to head: from the looker's head joint as drawn, to the other's eye (no drawn head given here).
    check_near(cast_from, glm::vec3(actor_draw_matrix(a) * glm::vec4(state.look.head_rest, 1.0f)));
    check_near(cast_to, head_look_eye(world.spawns.at(2)));
    // The wall gone: it looks again.
    wall = false;
    frames(state, a);
    CHECK(a.look.active());
    targets.in_sight = nullptr;

    // Switched off: it eases back ahead.
    targets.enabled = false;
    frames(state, a);
    CHECK_FALSE(a.look.active());
}

TEST_CASE("Head tracking: the sight line is cast again for someone new at once, else every kSightEvery") {
    HeadLookTargets targets;
    HeadLookState st;
    CHECK(head_look_in_sight(st, 5, {}, {}, 0.01f, targets)); // no sight test: always in sight
    int casts = 0;
    bool clear = false;
    targets.in_sight = [&](const glm::vec3&, const glm::vec3&) {
        ++casts;
        return clear;
    };
    CHECK_FALSE(head_look_in_sight(st, 5, {}, {}, 0.01f, targets));
    CHECK(casts == 1);
    clear = true;
    // Its last answer until kSightEvery has passed...
    CHECK_FALSE(head_look_in_sight(st, 5, {}, {}, 0.05f, targets));
    CHECK(casts == 1);
    CHECK(head_look_in_sight(st, 5, {}, {}, 0.06f, targets));
    CHECK(casts == 2);
    // ...but someone new is cast for at once.
    clear = false;
    CHECK_FALSE(head_look_in_sight(st, 6, {}, {}, 0.01f, targets));
    CHECK(casts == 3);
}

TEST_CASE("Head tracking: an NPC looks at the nearest player character close in front of it, and keeps them") {
    game::WorldState w;
    w.player_id = 1;
    auto& npc = add_spawn(w, 10, {0, 0, 0});
    npc.is_npc = true;
    add_spawn(w, 1, {10, 0, 0});              // a player character in front, near
    add_spawn(w, 2, {12, 2, 0});              // another, a little further
    add_spawn(w, 3, {5, 1, 0}).is_npc = true; // an NPC: never looked at
    const glm::vec3 front(1, 0, 0);
    auto turned = [](float degrees, float d) { return d * at_yaw(degrees); };

    HeadLookState st;
    CHECK(head_near_at(st, 10, w, front) == 1);
    CHECK(st.near_at == 1);
    // Past kNearRange but within kNearKeep: still the one it looks at, though another is nearer now.
    w.spawns.at(1).position = {16, 0, 0};
    CHECK(head_near_at(st, 10, w, front) == 1);
    // Past kNearKeep: the nearest within reach instead.
    w.spawns.at(1).position = {20, 0, 0};
    CHECK(head_near_at(st, 10, w, front) == 2);
    // Round past kMaxYaw but within kReleaseYaw: kept; past kReleaseYaw: let go.
    w.spawns.at(2).position = turned(62.0f, 10.0f);
    CHECK(head_near_at(st, 10, w, front) == 2);
    w.spawns.at(2).position = turned(75.0f, 10.0f);
    CHECK(head_near_at(st, 10, w, front) == 0);
    // Not taken up past kMaxYaw.
    w.spawns.at(2).position = turned(62.0f, 10.0f);
    CHECK(head_near_at(st, 10, w, front) == 0);
    w.spawns.at(2).position = turned(45.0f, 10.0f);
    CHECK(head_near_at(st, 10, w, front) == 2);
    // Dead: let go.
    w.spawns.at(2).is_corpse = true;
    CHECK(head_near_at(st, 10, w, front) == 0);
    w.spawns.at(2).is_corpse = false;

    auto looks = [&](std::uint32_t id, const glm::vec3& facing) {
        HeadLookState s;
        return head_near_at(s, id, w, facing);
    };
    CHECK(looks(10, front) == 2);
    // Facing away from everyone: nobody.
    CHECK(looks(10, {-1, 0, 0}) == 0);
    // Aggressive, or not an NPC: nobody.
    npc.player_state = 0x8;
    CHECK(looks(10, front) == 0);
    npc.player_state = 0;
    npc.is_npc = false;
    CHECK(looks(10, front) == 0);
    npc.is_npc = true;
    // Nobody within kNearRange.
    w.spawns.at(2).position = {16, 0, 0};
    CHECK(looks(10, front) == 0);
    // A state that was looking lets go once the NPC turns aggressive.
    w.spawns.at(2).position = {10, 0, 0};
    HeadLookState s;
    CHECK(head_near_at(s, 10, w, front) == 2);
    npc.player_state = 0x4;
    CHECK(head_near_at(s, 10, w, front) == 0);
    CHECK(s.near_at == 0);
}

TEST_CASE("Head tracking: an NPC looking at another player character turns to the player who comes near, and back") {
    game::WorldState w;
    w.player_id = 1;
    auto& npc = add_spawn(w, 10, {0, 0, 0});
    npc.is_npc = true;
    add_spawn(w, 2, {6, 0, 0});  // another player character, near
    add_spawn(w, 1, {40, 0, 0}); // the player, far off
    const glm::vec3 front(1, 0, 0);

    HeadLookState st;
    CHECK(head_near_at(st, 10, w, front) == 2);
    // The player comes within reach, further than the other: the NPC turns to them.
    w.spawns.at(1).position = {12, 3, 0};
    CHECK(head_near_at(st, 10, w, front) == 1);
    // Kept past kNearRange while within kNearKeep, though the other is nearer.
    w.spawns.at(1).position = {17, 0, 0};
    CHECK(head_near_at(st, 10, w, front) == 1);
    // Gone past kNearKeep: back to the other.
    w.spawns.at(1).position = {25, 0, 0};
    CHECK(head_near_at(st, 10, w, front) == 2);
    // Within kNearKeep but not kNearRange: not taken up again.
    w.spawns.at(1).position = {17, 0, 0};
    CHECK(head_near_at(st, 10, w, front) == 2);
    // Round past kMaxYaw: not taken up either, though near.
    w.spawns.at(1).position = 10.0f * at_yaw(62.0f);
    CHECK(head_near_at(st, 10, w, front) == 2);
}

TEST_CASE("Head tracking: no NPC looks at someone invisible") {
    game::WorldState w;
    w.player_id = 1;
    add_spawn(w, 1, {8, 0, 0});  // the player
    add_spawn(w, 2, {10, 1, 0}); // another player character, a little further
    auto& npc = add_spawn(w, 10, {0, 0, 0});
    npc.is_npc = true;
    auto& pet = add_spawn(w, 20, {0, -5, 0});
    pet.is_npc = true;
    pet.pet_owner_id = 1;
    auto& rat = add_spawn(w, 30, {20, 20, 0});
    rat.is_npc = true;
    std::set<std::uint32_t> unseen;
    HeadLookTargets targets;
    targets.enabled = true;
    targets.npcs = true;
    targets.pet = 20;
    targets.pet_target = 30;
    targets.invisible = [&](std::uint32_t id) { return unseen.contains(id); };
    const glm::vec3 front(1, 0, 0);

    // Seen: the target looks back at the player, an NPC near them at them.
    w.target_id = 10;
    CHECK(head_look_at(10, w, targets) == 1);
    HeadLookState st;
    CHECK(head_near_at(st, 10, w, front, targets) == 1);

    // The player invisible: the target does not look back, and the NPC near them looks at the other instead.
    unseen = {1};
    CHECK(head_look_at(10, w, targets) == 0);
    CHECK(head_near_at(st, 10, w, front, targets) == 2);
    // Both invisible: nobody.
    unseen = {1, 2};
    CHECK(head_near_at(st, 10, w, front, targets) == 0);
    // Seen again: the player, first.
    unseen.clear();
    CHECK(head_near_at(st, 10, w, front, targets) == 1);

    // The pet (an NPC) does not look at an invisible target; the player still looks at theirs.
    unseen = {30};
    CHECK(head_look_at(20, w, targets) == 0);
    w.target_id = 30;
    CHECK(head_look_at(1, w, targets) == 30);
    unseen.clear();
    CHECK(head_look_at(20, w, targets) == 30);
}

TEST_CASE("Head tracking: an NPC in combat looks only at its own target") {
    game::WorldState w;
    w.player_id = 1;
    add_spawn(w, 1, {8, 0, 0});           // the player, near and in front of both NPCs
    add_spawn(w, 5, {0, 20, 0});          // another player character, the target's target
    auto& foe = add_spawn(w, 10, {0, 0, 0});
    foe.is_npc = true;
    foe.player_state = 0x8;               // aggressive
    auto& other = add_spawn(w, 11, {0, 1, 0});
    other.is_npc = true;
    other.player_state = 0x4;
    w.target_id = 10;
    HeadLookTargets targets;
    targets.enabled = true;
    targets.npcs = true;
    const glm::vec3 front(1, 0, 0);

    // The player's target: its own target when the server says whom (OP_TargetHoTT), the player when that is them
    // (a giant looks down at them)...
    targets.target_of_target = 5;
    CHECK(head_look_at(10, w, targets) == 5);
    targets.target_of_target = 1;
    CHECK(head_look_at(10, w, targets) == 1);
    // ...else nobody: not the player, and not the nearest player character either.
    targets.target_of_target = 0;
    CHECK(head_look_at(10, w, targets) == 0);
    HeadLookState st;
    CHECK(head_near_at(st, 10, w, front) == 0);
    // Another NPC in combat: whom it fights is not known, so it looks at nobody, though the player is near.
    CHECK(head_look_at(11, w, targets) == 0);
    HeadLookState st2;
    CHECK(head_near_at(st2, 11, w, front) == 0);
    // Out of combat, with its target not known, the target looks at the player; the other NPC at the player near it.
    foe.player_state = 0;
    CHECK(head_look_at(10, w, targets) == 1);
    other.player_state = 0;
    CHECK(head_near_at(st2, 11, w, front) == 1);
}

TEST_CASE("Head tracking: animate_spawn turns an NPC's head toward a player close to it, as far as a target's") {
    const auto model = luclin_model();
    game::WorldState world;
    world.player_id = 1;
    auto& npc = add_spawn(world, 10, {0, 0, 0});
    npc.race = 1;
    npc.is_npc = true;
    add_spawn(world, 1, {0, 0, 0});
    PlayerMotion player;
    std::minstd_rand rng{1};
    HeadLookTargets targets;
    targets.enabled = true;
    targets.npcs = true;

    auto step = [&](SpawnAnimation& state, bool fresh) {
        SpawnAnimationStep in;
        in.id = 10;
        in.spawn = &world.spawns.at(10);
        in.world = &world;
        in.player = &player;
        in.model = &model;
        in.position = in.spawn->position;
        in.heading = in.spawn->heading;
        in.fresh = fresh;
        in.dt = 1.0f / 60.0f;
        in.now_ms = 1000;
        in.rng = &rng;
        in.look_targets = &targets;
        return animate_spawn(state, in);
    };
    auto frames = [&](SpawnAnimation& state, ActorDraw& a) {
        for (int i = 0; i < 120; ++i) a = step(state, false);
    };
    SpawnAnimation state;
    ActorDraw a = step(state, true);
    const glm::mat3 placed(actor_draw_matrix(a));
    const glm::vec3 front = glm::normalize(placed * glm::vec3(1, 0, 0));
    const glm::vec3 left = glm::normalize(placed * glm::vec3(0, 1, 0));
    auto put = [&](float degrees, float d) {
        world.spawns.at(1).position = d * (std::cos(degrees * kDeg) * front + std::sin(degrees * kDeg) * left);
    };

    // 40 degrees round, 10 units off: the whole turn, as a target's.
    put(40.0f, 10.0f);
    frames(state, a);
    CHECK(a.look.active());
    CHECK(a.look.yaw == doctest::Approx(40.0f * kDeg).epsilon(1e-2));
    // Walked off past kNearKeep: back ahead.
    put(40.0f, 20.0f);
    frames(state, a);
    CHECK_FALSE(a.look.active());
    // Off: nobody looked at.
    put(40.0f, 10.0f);
    targets.npcs = false;
    frames(state, a);
    CHECK_FALSE(a.look.active());
}

TEST_CASE("Head tracking: an NPC searches the gathered player characters, and finds whom a search of the zone does") {
    game::WorldState w;
    w.player_id = 1;
    add_spawn(w, 10, {0, 0, 0}).is_npc = true;
    add_spawn(w, 1, {40, 0, 0});              // the player, far off
    add_spawn(w, 2, {12, 0, 0});
    add_spawn(w, 3, {8, 0, 0});
    add_spawn(w, 4, {5, 0, 0}).is_npc = true; // an NPC
    add_spawn(w, 5, {6, 0, 0}).is_corpse = true;
    const glm::vec3 front(1, 0, 0);

    auto ids = head_look_players(w);
    CHECK(std::set<std::uint32_t>(ids.begin(), ids.end()) == std::set<std::uint32_t>{1, 2, 3});

    HeadLookTargets targets;
    HeadLookState zone, listed;
    CHECK(head_near_at(zone, 10, w, front, targets) == 3);
    targets.players = ids;
    CHECK(head_near_at(listed, 10, w, front, targets) == 3);
    // Only those gathered are searched; one gone from the zone since is passed over.
    targets.players = std::vector<std::uint32_t>{2, 99};
    HeadLookState only;
    CHECK(head_near_at(only, 10, w, front, targets) == 2);
}
