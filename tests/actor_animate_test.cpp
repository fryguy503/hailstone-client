// A spawn's animation step (render/actor_animate.h), shared by Vulkan's ActorRenderer and the Direct3D 12 path's
// PortableActors: the same spawn and state make the same pose with either.
#include <doctest/doctest.h>

#include <random>

#include "game/coords.h"
#include "game/world_state.h"
#include "render/actor_animate.h"

using namespace hailstone;
using namespace hailstone::render;

namespace {

struct Fixture {
    assets::CharacterModel model;
    game::WorldState world;
    PlayerMotion player;
    std::minstd_rand rng{0x5eed};

    Fixture() {
        model.parents = {-1};
        model.order = {0};
        model.inverse_bind.assign(1, glm::mat4(1.0f));
        for (const char* code : {"", "P01", "D05"}) {
            auto& clip = model.clips[code];
            clip.frame_count = 4;
            clip.tracks.resize(1);
            clip.tracks[0].push_back({});
        }
        auto& s = world.spawns[7];
        s.id = 7;
        s.race = 1;
        s.gender = 0;
        s.position = {10.0f, 20.0f, 3.0f};
        s.heading = 128.0f;
        world.player_id = 1;
    }

    ActorDraw step(SpawnAnimation& state, bool fresh, float dt = 0.1f) {
        SpawnAnimationStep in;
        in.id = 7;
        in.spawn = &world.spawns.at(7);
        in.world = &world;
        in.player = &player;
        in.model = &model;
        in.position = in.spawn->position;
        in.heading = in.spawn->heading;
        in.fresh = fresh;
        in.dt = dt;
        in.now_ms = 1000;
        in.global_ms = 1000;
        in.rng = &rng;
        return animate_spawn(state, in);
    }
};

} // namespace

TEST_CASE("Actor animation: a standing spawn plays its stand where it stands, turned its way") {
    Fixture f;
    SpawnAnimation state;
    const auto a = f.step(state, true);
    CHECK(a.model == &f.model);
    CHECK(a.clip == f.model.clip("P01"));
    CHECK(a.loop);
    CHECK(a.position == glm::vec3(10.0f, 20.0f, 3.0f)); // a WLD model's origin is the spawn's z
    CHECK(a.yaw == doctest::Approx(game::heading_to_yaw(128.0f)));
    CHECK(a.motion_key == 8);
    CHECK_FALSE(a.attached);
    // The same state goes on with it the next frame.
    const auto b = f.step(state, false);
    CHECK(b.clip == a.clip);
    CHECK(b.time > a.time);
}

TEST_CASE("Actor animation: a corpse first drawn dead lies at the end of its fall; one seen dying falls") {
    Fixture f;
    auto& s = f.world.spawns.at(7);
    s.is_corpse = true;
    SpawnAnimation first;
    const auto lying = f.step(first, true);
    REQUIRE(lying.clip == f.model.clip("D05"));
    CHECK_FALSE(lying.loop);
    CHECK(lying.time == doctest::Approx(f.model.clip("D05")->duration_seconds()));

    s.is_corpse = false;
    SpawnAnimation seen;
    f.step(seen, true);
    s.is_corpse = true;
    const auto falling = [&] {
        SpawnAnimationStep step;
        step.id = 7;
        step.spawn = &s;
        step.world = &f.world;
        step.player = &f.player;
        step.model = &f.model;
        step.position = s.position;
        step.was_alive = true;
        step.dt = 0.1f;
        step.rng = &f.rng;
        return animate_spawn(seen, step);
    }();
    REQUIRE(falling.clip == f.model.clip("D05"));
    CHECK(falling.time < f.model.clip("D05")->duration_seconds());
}

TEST_CASE("Actor animation: a rider sits on its mount as drawn this frame") {
    Fixture f;
    auto& s = f.world.spawns.at(7);
    s.mount_id = 9;
    auto& mount = f.world.spawns[9];
    mount.id = 9;
    SpawnAnimation state;
    // No mount drawn: the rider stays where its spawn is.
    auto a = f.step(state, true);
    CHECK_FALSE(a.attached);
    CHECK(a.position == s.position);
}
