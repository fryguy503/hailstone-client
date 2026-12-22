#include <doctest/doctest.h>

#include <array>
#include <cstring>
#include <memory>
#include <unordered_set>
#include <utility>
#include <vector>

#include <glm/gtc/constants.hpp>

#include "assets/character.h"
#include "game/world_state.h"
#include "game_files.h"
#include "app/drawn_actors.h"
#include "render/actor_draw.h"
#include "render/portable_actors.h"
#include "portable_actor_fixtures.h"
#include "render/renderer.h"

using namespace hailstone;
using namespace hailstone::render;

using namespace hailstone::test::portable_actor_fixtures;

TEST_CASE("Portable actor jobs share a dressed mesh and retire resources on despawn") {
    Trace trace;
    auto renderer = trace.renderer();
    auto world = std::make_unique<game::WorldState>();
    human(*world, 1);
    human(*world, 2);
    std::vector<rhi::Draw> draws;
    PortableActors actors(renderer, library());
    auto frame = [&](double seconds, std::uint32_t hidden = 0) {
        draws.clear();
        actors.append(draws, glm::mat4(1), glm::vec3(0), *world, hidden, seconds);
    };
    frame(0);
    CHECK_FALSE(actors.ready());
    CHECK(draws.empty());
    actors.wait_idle();
    frame(0); // The model is available. Dressing runs separately.
    CHECK_FALSE(actors.ready());
    actors.wait_idle();
    frame(0);
    REQUIRE(actors.ready());
    REQUIRE(actors.instances() == 2);
    REQUIRE_FALSE(draws.empty());
    CHECK(trace.buffers == 2); // One shared index buffer, one skinned vertex buffer.
    CHECK(trace.textures == 2);
    CHECK(draws.front().vertices.id == draws.back().vertices.id);
    CHECK(draws.front().indices.id == draws.back().indices.id);
    CHECK(draws.front().vertex_offset != draws.back().vertex_offset);
    const auto texture = draws.front().texture;
    const auto indices = draws.front().indices;
    const auto vertex = trace.vertices.front();
    const float clear[4]{};
    CHECK(renderer.present(16, 16, draws, clear));

    auto& first = world->spawns.at(1);
    first.display_valid = true;
    first.display_position.x = 2;
    const std::unordered_set<std::uint32_t> invisible{2};
    actors.set_hidden_spawns(&invisible);
    frame(0.2);
    REQUIRE(actors.instances() == 1);
    REQUIRE_FALSE(draws.empty());
    CHECK(draws.front().indices.id == indices.id);
    CHECK(draws.front().texture.id != texture.id);
    CHECK(trace.vertices.front().x == doctest::Approx(vertex.x + 2));
    CHECK(trace.buffers == 2);
    CHECK(actors.drawn_model(2) == nullptr);
    SpawnPose pose;
    REQUIRE(actors.spawn_pose(1, pose));
    REQUIRE_FALSE(pose.triangles.empty());
    std::vector<glm::vec3> triangles;
    REQUIRE(actors.spawn_local_triangles(1, triangles));
    REQUIRE(pose.triangles.size() == triangles.size());
    CHECK(pose.triangles.front().x == doctest::Approx(triangles.front().x + 2));

    actors.set_hidden_spawns(nullptr);
    first.display_position.x = 10000;
    frame(0.3, 2);
    CHECK(actors.instances() == 0);
    CHECK(draws.empty());
    CHECK(trace.buffers == 1); // Offscreen keeps its geometry.
    glm::vec3 center{};
    float radius = 0;
    REQUIRE(actors.spawn_bounds(1, center, radius));
    CHECK(center.x == doctest::Approx(10000));
    CHECK(radius > 0);
    actors.set_actor_clip(100);
    frame(0.35, 2);
    CHECK_FALSE(actors.spawn_bounds(1, center, radius));
    CHECK_FALSE(actors.spawn_local_triangles(1, triangles));
    world->spawns.clear();
    frame(0.4);
    CHECK(trace.buffers == 0);
    CHECK(trace.textures == 0);
    CHECK_FALSE(renderer.has_texture(texture));
}

TEST_CASE("Portable model tools pose explicit meshes synchronously and share their uploads") {
    Trace trace;
    auto renderer = trace.renderer();
    auto world = std::make_unique<game::WorldState>();
    human(*world, 1);
    {
        PortableActors actors(renderer, library());
        const auto model = actors.inspect(world->spawns.at(1)).model;
        REQUIRE(model);
        const auto mesh = model->default_mesh();
        ActorDraw first;
        first.model = model.get();
        first.mesh = &mesh;
        first.clip = &model->first_clip({"P01", "O01"});
        std::array<ActorDraw, 3> subjects{first, first, {}};
        subjects[1].attached = true;
        subjects[1].parent[3].x = 3.0f;
        subjects[1].alpha = 0.5f;
        std::vector<rhi::Draw> draws;
        actors.append_models(draws, glm::mat4(1), subjects, 0, true);
        REQUIRE(actors.instances() == 2);
        REQUIRE(draws.size() >= 2);
        CHECK(draws.front().light[15] == 4.0f);
        CHECK(draws.front().indices.id == draws.back().indices.id);
        CHECK(draws.front().blend == rhi::Blend::Opaque);
        CHECK(draws.back().blend == rhi::Blend::Alpha);
        const auto offset = static_cast<std::size_t>(draws.back().vertex_offset);
        REQUIRE(offset > 0);
        REQUIRE(offset < trace.vertices.size());
        CHECK(trace.vertices[offset].x == doctest::Approx(trace.vertices.front().x + 3.0f));
        CHECK(trace.vertices[offset].a == 128);
        CHECK(trace.buffers == 2);
        CHECK(trace.textures == 2);
        const auto indices = draws.front().indices.id;
        const auto texture = draws.front().texture.id;
        const float clear[4]{};
        REQUIRE(renderer.present(16, 16, draws, clear));
        subjects[1].mesh = nullptr;
        draws.clear();
        actors.append_models(draws, glm::mat4(1), subjects, 0.2, false);
        REQUIRE(actors.instances() == 2);
        REQUIRE(draws.size() >= 2);
        CHECK(draws.front().indices.id == indices);
        CHECK(draws.front().texture.id != texture);
        CHECK(draws.front().light[15] == 0.0f);
        CHECK(trace.textures == 2);
        CHECK(trace.buffers == 3);
        REQUIRE(renderer.present(16, 16, draws, clear));
    }
    CHECK(trace.buffers == 0);
    CHECK(trace.textures == 0);
}

TEST_CASE("Portable actors tell the actors' effects their dressed mesh, pose and bones") {
    Trace trace;
    auto renderer = trace.renderer();
    auto world = std::make_unique<game::WorldState>();
    human(*world, 1);
    world->spawns.at(1).heights.model_scale = 2;
    std::vector<rhi::Draw> draws;
    PortableActors actors(renderer, library());
    const app::PortableDrawnActors effects(actors);
    app::DrawnActors::Drawn drawn;
    CHECK_FALSE(actors.drawn_mesh(1));
    CHECK_FALSE(effects.drawn(1, drawn));
    for (int i = 0; i < 3; ++i) {
        draws.clear();
        actors.append(draws, glm::mat4(1), glm::vec3(0), *world, 0, 0.1 * i);
        actors.wait_idle();
    }
    REQUIRE(actors.drawn_model(1));
    const auto* mesh = actors.drawn_mesh(1);
    REQUIRE(mesh);
    REQUIRE(effects.drawn(1, drawn));
    CHECK(drawn.mesh == mesh);
    CHECK(drawn.standing == actors.drawn_standing(1));
    CHECK(drawn.standing); // standing still, in its rest or stand clip
    CHECK(drawn.alpha == 1.0f);
    CHECK_FALSE(drawn.hands);

    const assets::AnimationClip* clip = nullptr;
    float time = -1, scale = 0;
    bool loop = false;
    std::optional<assets::SequenceBlend> from;
    REQUIRE(effects.clip(1, clip, time, loop, scale, from));
    CHECK(clip);
    CHECK(scale == 2.0f);
    glm::mat4 a(0), b(1);
    REQUIRE(effects.bone(1, 0, a));
    REQUIRE(actors.drawn_bone(1, 0, b));
    CHECK(a == b);
    glm::vec3 center{};
    float radius = 0;
    CHECK(effects.bounds(1, center, radius));
    float into = -1;
    CHECK_FALSE(effects.playing(1, "ZZZ", into));

    // What the rest of the client reads (DrawnActors): the model, now or when ready, the name's place and a rider's head.
    CHECK(effects.choose_model(world->spawns.at(1)).model.get() == actors.drawn_model(1));
    CHECK(effects.ready_model(world->spawns.at(1)).get() == actors.drawn_model(1));
    CHECK(effects.drawn_model(1) == actors.drawn_model(1));
    glm::vec3 name{};
    REQUIRE(actors.drawn_model(1)->name_bone < 0); // the fixture's mesh-only actor has no name bone
    CHECK_FALSE(effects.name_position(1, name));    // as Vulkan answers for such a model
    glm::vec3 top{};
    CHECK_FALSE(effects.rider_top(1, top)); // not riding

    // Gone from the world: nothing to hang effects on.
    world->spawns.clear();
    draws.clear();
    actors.append(draws, glm::mat4(1), glm::vec3(0), *world, 0, 1);
    CHECK_FALSE(actors.drawn_mesh(1));
    CHECK_FALSE(actors.drawn_standing(1));
    CHECK_FALSE(effects.clip(1, clip, time, loop, scale, from));
}

TEST_CASE("Portable actor jobs ignore cancelled spawns and settle missing models") {
    Trace trace;
    auto renderer = trace.renderer();
    auto world = std::make_unique<game::WorldState>();
    human(*world, 5);
    std::vector<rhi::Draw> draws;
    PortableActors actors(renderer, std::make_shared<assets::CharacterLibrary>());
    actors.append(draws, glm::mat4(1), glm::vec3(0), *world, 0, 0);
    CHECK_FALSE(actors.ready());
    actors.wait_idle();
    actors.append(draws, glm::mat4(1), glm::vec3(0), *world, 5, 0);
    CHECK(actors.ready());
    world->spawns.at(5).incarnation++;
    actors.append(draws, glm::mat4(1), glm::vec3(0), *world, 0, 0);
    actors.wait_idle();
    actors.append(draws, glm::mat4(1), glm::vec3(0), *world, 0, 0);
    CHECK(actors.ready());
    CHECK(draws.empty());
    CHECK(trace.buffers == 0);
    CHECK(trace.textures == 0);
}

TEST_CASE("Portable actors animate a dressed game character" * doctest::skip(!test::game_dir())) {
    Trace trace;
    auto renderer = trace.renderer();
    auto world = std::make_unique<game::WorldState>();
    human(*world, 7);
    auto& s = world->spawns.at(7);
    s.velocity.x = 0.3f;
    s.speed_run = 0.3f;
    s.walk_speed = 0.2f;
    s.run_speed = 0.5f;
    assets::CharacterArchiveCache cache(true);
    {
        PortableActors actors(renderer, cache.library_for_zone(*test::game_dir(), "qeynos2"));
        const auto choice = actors.inspect(s);
        REQUIRE(choice.model);
        CHECK_FALSE(choice.human_fallback);
        std::vector<rhi::Draw> draws;
        actors.append(draws, glm::mat4(1), glm::vec3(0), *world, 0, 0);
        actors.wait_idle();
        actors.append(draws, glm::mat4(1), glm::vec3(0), *world, 0, 0);
        REQUIRE(actors.instances() == 1);
        REQUIRE_FALSE(draws.empty());
        const auto initial = trace.vertices;
        draws.clear();
        actors.append(draws, glm::mat4(1), glm::vec3(0), *world, 0, 0.15);
        REQUIRE(initial.size() == trace.vertices.size());
        bool moved = false;
        for (std::size_t i = 0; i < initial.size(); ++i) {
            const auto& a = initial[i];
            const auto& b = trace.vertices[i];
            if (a.x != b.x || a.y != b.y || a.z != b.z) moved = true;
        }
        CHECK(moved);
    }
    CHECK(trace.buffers == 0);
    CHECK(trace.textures == 0);
}

TEST_CASE("A spawn's model is placed where it stands, turned its way, for a pose sampled from it") {
    auto world = std::make_unique<game::WorldState>();
    human(*world, 1);
    auto& spawn = world->spawns.at(1);
    spawn.position = {10, 20, 30};
    spawn.heading = 128; // a quarter turn
    spawn.heights.model_scale = 1.5f;
    Trace trace;
    auto renderer = trace.renderer();
    PortableActors actors(renderer, library());
    const auto model = actors.inspect(spawn).model;
    REQUIRE(model);
    auto draw = actor_spawn_draw(spawn, *model, nullptr);
    CHECK(draw.model == model.get());
    CHECK(draw.position == glm::vec3(10, 20, 30)); // a WLD model: its origin at the spawn's z
    CHECK(draw.scale == 1.5f);
    CHECK(draw.yaw == doctest::Approx(glm::half_pi<float>()));
    CHECK_FALSE(draw.clip);
    // Displayed elsewhere (smoothing): there.
    spawn.display_valid = true;
    spawn.display_position = {1, 2, 3};
    spawn.display_heading = 0;
    draw = actor_spawn_draw(spawn, *model, nullptr);
    CHECK(draw.position == glm::vec3(1, 2, 3));
    CHECK(draw.yaw == 0.0f);
}
