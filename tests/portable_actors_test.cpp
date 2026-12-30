#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <unordered_set>
#include <utility>
#include <vector>

#include <glm/gtc/constants.hpp>

#include "assets/character.h"
#include "game/appearance.h"
#include "game/world_state.h"
#include "game_files.h"
#include "app/drawn_actors.h"
#include "render/actor_constants.h"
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
    PortableActors actors(renderer, library());
    CHECK(trace.textures == 1); // the table's white slot
    const rhi::Actors* frame_actors = nullptr;
    auto frame = [&](double seconds, std::uint32_t hidden = 0) {
        actors.append(glm::mat4(1), glm::vec3(0), *world, hidden, seconds);
        frame_actors = finish(actors);
    };
    frame(0);
    CHECK_FALSE(actors.ready());
    CHECK_FALSE(frame_actors);
    actors.wait_idle();
    frame(0); // The model is available. Dressing runs separately.
    CHECK_FALSE(actors.ready());
    actors.wait_idle();
    frame(0);
    REQUIRE(actors.ready());
    REQUIRE(actors.instances() == 2);
    REQUIRE(frame_actors);
    // The dressed mesh goes up once (its vertices and indices) and is skinned on the GPU: nothing per frame.
    CHECK(trace.buffers == 2);
    CHECK(trace.raw == 1);
    CHECK(trace.textures == 1); // the fixture's bitmaps are absent: its parts draw slot 0
    REQUIRE(present(renderer, frame_actors));
    REQUIRE(trace.parts.size() >= 2);
    CHECK(trace.opaque.count == trace.parts.size()); // all opaque
    const auto& a = trace.parts.front();
    const auto& b = trace.parts.back();
    CHECK(a.vertices.id == b.vertices.id);
    CHECK(a.indices.id == b.indices.id);
    ActorPush first{}, last{};
    std::memcpy(&first, a.push, sizeof(first));
    std::memcpy(&last, b.push, sizeof(last));
    CHECK(first.bone_offset != last.bone_offset); // each instance its own slice of the frame's bones
    CHECK((first.texture & 0xffffu) == 0);
    REQUIRE(trace.bones.size() >= 2);

    auto& spawn = world->spawns.at(1);
    spawn.display_valid = true;
    spawn.display_position.x = 2;
    const std::unordered_set<std::uint32_t> invisible{2};
    actors.set_hidden_spawns(&invisible);
    const auto before = trace.bones;
    frame(0.2);
    REQUIRE(actors.instances() == 1);
    REQUIRE(frame_actors);
    REQUIRE(present(renderer, frame_actors));
    CHECK(trace.parts.front().indices.id == a.indices.id);
    CHECK(trace.buffers == 2);
    REQUIRE_FALSE(trace.bones.empty());
    // Its bones carry its place (actor.vert reads them placed in the world): moved 2 along x.
    bool moved = false;
    for (const auto& bone : before)
        moved = moved || std::abs(trace.bones.front()[3].x - (bone[3].x + 2.0f)) < 1e-4f;
    CHECK(moved);
    CHECK(actors.drawn_model(2) == nullptr);
    SpawnPose pose;
    REQUIRE(actors.spawn_pose(1, pose));
    REQUIRE_FALSE(pose.triangles.empty());
    std::vector<glm::vec3> triangles;
    REQUIRE(actors.spawn_local_triangles(1, triangles));
    REQUIRE(pose.triangles.size() == triangles.size());
    CHECK(pose.triangles.front().x == doctest::Approx(triangles.front().x + 2));

    actors.set_hidden_spawns(nullptr);
    spawn.display_position.x = 10000;
    frame(0.3, 2);
    CHECK(actors.instances() == 0);
    CHECK_FALSE(frame_actors);
    CHECK(trace.buffers == 2); // Offscreen keeps its geometry.
    glm::vec3 center{};
    float radius = 0;
    REQUIRE(actors.spawn_bounds(1, center, radius));
    CHECK(center.x == doctest::Approx(10000));
    CHECK(radius > 0);
    // Within the shadow clip, with the sun's shadows drawn, it is posed (not seen) for them.
    actors.set_shadow_reach(glm::vec3(0), 20000, true);
    frame(0.32, 2);
    CHECK(actors.instances() == 0);
    CHECK_FALSE(frame_actors); // no cascades given: nothing to draw it into
    actors.set_shadow_reach(glm::vec3(0), 0, false);
    actors.set_actor_clip(100);
    frame(0.35, 2);
    CHECK_FALSE(actors.spawn_bounds(1, center, radius));
    CHECK_FALSE(actors.spawn_local_triangles(1, triangles));
    world->spawns.clear();
    frame(0.4);
    CHECK(trace.buffers == 0);
    CHECK(trace.textures == 1);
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
        actors.append_models(glm::mat4(1), glm::vec3(0), subjects, 0);
        REQUIRE(actors.instances() == 2);
        REQUIRE(present(renderer, finish(actors)));
        // The faded one draws its opaque parts blended, at its opacity (ActorRenderer::record's pass_part_range).
        REQUIRE(trace.opaque.count > 0);
        REQUIRE(trace.translucent.count == trace.opaque.count);
        const auto& opaque = trace.parts[trace.opaque.first];
        const auto& faded = trace.parts[trace.translucent.first];
        CHECK(opaque.pass == 0);
        CHECK(faded.pass == 1);
        CHECK(opaque.indices.id == faded.indices.id);
        // The culling ActorRenderer's colour passes set: a WLD model's winding, the part's own sidedness.
        CHECK(opaque.front_ccw == 0);
        CHECK(opaque.two_sided == faded.two_sided);
        ActorPush a{}, b{};
        std::memcpy(&a, opaque.push, sizeof(a));
        std::memcpy(&b, faded.push, sizeof(b));
        CHECK(a.material.y == doctest::Approx(1.0f));
        CHECK(b.material.y == doctest::Approx(0.5f));
        REQUIRE(b.bone_offset < trace.bones.size());
        CHECK(trace.bones[b.bone_offset][3].x == doctest::Approx(trace.bones[a.bone_offset][3].x + 3.0f));
        CHECK(trace.buffers == 2);
        CHECK(trace.textures == 1);
        const auto indices = opaque.indices.id;
        subjects[1].mesh = nullptr; // the model's own mesh, made here
        actors.append_models(glm::mat4(1), glm::vec3(0), subjects, 0.2);
        REQUIRE(actors.instances() == 2);
        REQUIRE(present(renderer, finish(actors)));
        CHECK(trace.parts[trace.opaque.first].indices.id == indices);
        CHECK(trace.buffers == 4);
        CHECK(trace.textures == 1);
    }
    CHECK(trace.buffers == 0);
    CHECK(trace.textures == 0);
}

TEST_CASE("Camera fading changes the colour draws of a held item or its owner without changing the pose") {
    for (const bool gpu : {true, false}) {
        CAPTURE(gpu);
        Trace trace;
        auto renderer = trace.renderer(gpu);
        auto world = std::make_unique<game::WorldState>();
        human(*world, 1);
        auto& spawn = world->spawns.at(1);
        spawn.appearance.material[game::kSlotPrimary] = 9;
        PortableActors actors(renderer, library(true));
        const auto base = actors.model_for(spawn);
        REQUIRE(base);
        auto model = std::make_shared<assets::CharacterModel>(*base);
        model->bone_names = {"HUMR_POINT_TRACK"};
        actors.set_spawn_model(1, model);
        CameraFadeState fades;
        for (int i = 0; i < 3; ++i) {
            actors.append(glm::mat4(1), glm::vec3(0), *world, 0, 0.1 * i);
            actors.wait_idle();
        }
        const auto* mesh = actors.drawn_mesh(1);
        REQUIRE(mesh);
        REQUIRE(mesh->attachments[0].bone == 0);
        REQUIRE(mesh->attachments[0].first_index > 0);
        SpawnPose before;
        REQUIRE(actors.spawn_pose(1, before));
        for (auto fade : {CameraFade{1.0f, 0.5f}, CameraFade{0.5f}, CameraFade{}}) {
            fades.begin();
            fades.step(1, spawn.incarnation, fade, 1.0f);
            actors.set_camera_fade(fades.finish());
            actors.append(glm::mat4(1), glm::vec3(0), *world, 0, 1.0);
            CHECK(actors.drawn_alpha(1) == 1.0f);
            CHECK(actors.drawn_mesh(1) == mesh);
            SpawnPose after;
            REQUIRE(actors.spawn_pose(1, after));
            CHECK(after.triangles == before.triangles);
            const bool faded = fade != CameraFade{};
            if (gpu) {
                REQUIRE(present(renderer, finish(actors)));
                CHECK((trace.opaque.count != 0) == (fade.body == 1.0f));
                CHECK((trace.translucent.count != 0) == faded);
                for (const auto& part : trace.parts) {
                    const auto slot = mesh->attachment_slot(part.first_index);
                    ActorPush push{};
                    std::memcpy(&push, part.push, sizeof(push));
                    CHECK(push.material.y == fade.opacity(slot));
                    CHECK(part.pass == (fade.opacity(slot) < 1.0f ? 1u : 0u));
                }
            } else {
                std::vector<rhi::Draw> draws;
                actors.draws(draws, true);
                REQUIRE_FALSE(draws.empty());
                CHECK((draws.front().blend == rhi::Blend::Opaque) == (fade.body == 1.0f));
                CHECK((draws.back().blend == rhi::Blend::Alpha) == faded);
                const auto casters = actors.faded_casters();
                CHECK(casters.empty() == !faded);
                if (!faded) continue;
                REQUIRE_FALSE(casters.empty());
                const auto offset = static_cast<std::size_t>(casters.front().vertex_offset);
                REQUIRE(offset < trace.vertices.size());
                CHECK(trace.vertices.front().a == (fade.body == 1.0f ? 255 : 128));
                CHECK(trace.vertices.at(offset - 1).a == 128);
                CHECK(std::all_of(trace.vertices.begin() + casters.front().vertex_offset, trace.vertices.end(),
                                  [](const auto& v) { return v.a == 255; }));
            }
        }
    }
}

TEST_CASE("Portable actors tell the actors' effects their dressed mesh, pose and bones") {
    Trace trace;
    auto renderer = trace.renderer();
    auto world = std::make_unique<game::WorldState>();
    human(*world, 1);
    world->spawns.at(1).heights.model_scale = 2;
    PortableActors actors(renderer, library());
    const app::PortableDrawnActors effects(actors);
    app::DrawnActors::Drawn drawn;
    CHECK_FALSE(actors.drawn_mesh(1));
    CHECK_FALSE(effects.drawn(1, drawn));
    for (int i = 0; i < 3; ++i) {
        actors.append(glm::mat4(1), glm::vec3(0), *world, 0, 0.1 * i);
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
    CHECK(actors.drawn_alpha(1) == 1.0f);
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
    actors.append(glm::mat4(1), glm::vec3(0), *world, 0, 1);
    CHECK_FALSE(actors.drawn_mesh(1));
    CHECK_FALSE(actors.drawn_standing(1));
    CHECK_FALSE(effects.clip(1, clip, time, loop, scale, from));
}

TEST_CASE("Portable actors draw a spawn as a model swapped in for it, and as its own again") {
    // /debug_m2_creature_change and /debug_m2_creature_grip with Direct3D 12 and OpenGL (ActorRenderer's of the
    // same names with Vulkan).
    Trace trace;
    auto renderer = trace.renderer();
    auto world = std::make_unique<game::WorldState>();
    human(*world, 1);
    human(*world, 2);
    PortableActors actors(renderer, library());
    auto frames = [&](double from) {
        for (int i = 0; i < 3; ++i) {
            actors.append(glm::mat4(1), glm::vec3(0), *world, 0, from + 0.1 * i);
            actors.wait_idle();
        }
    };
    frames(0);
    const assets::CharacterModel* own = actors.drawn_model(1);
    REQUIRE(own);
    CHECK(actors.model_for(world->spawns.at(1)).get() == own);
    CHECK_FALSE(actors.describe_animation(1).empty()); // /debug_animinfo

    // Another model (a code of its own, as an M2 creature's: dressed meshes are cached by code).
    auto other = std::make_shared<assets::CharacterModel>(*own);
    other->code = "HUX";
    std::shared_ptr<const assets::CharacterModel> swapped = other;
    actors.set_spawn_model(1, swapped);
    CHECK(actors.model_for(world->spawns.at(1)) == swapped);
    frames(1);
    CHECK(actors.drawn_model(1) == swapped.get());
    CHECK(actors.drawn_model(2) == own); // the other spawn keeps its own

    actors.set_spawn_model(1, nullptr);
    frames(2);
    CHECK(actors.drawn_model(1) == own);
}

TEST_CASE("Portable actor jobs ignore cancelled spawns and settle missing models") {
    Trace trace;
    auto renderer = trace.renderer();
    auto world = std::make_unique<game::WorldState>();
    human(*world, 5);
    PortableActors actors(renderer, std::make_shared<assets::CharacterLibrary>());
    actors.append(glm::mat4(1), glm::vec3(0), *world, 0, 0);
    CHECK_FALSE(actors.ready());
    actors.wait_idle();
    actors.append(glm::mat4(1), glm::vec3(0), *world, 5, 0);
    CHECK(actors.ready());
    world->spawns.at(5).incarnation++;
    actors.append(glm::mat4(1), glm::vec3(0), *world, 0, 0);
    actors.wait_idle();
    actors.append(glm::mat4(1), glm::vec3(0), *world, 0, 0);
    CHECK(actors.ready());
    CHECK_FALSE(finish(actors));
    CHECK(trace.buffers == 0);
    CHECK(trace.textures == 1); // the white slot alone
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
        actors.append(glm::mat4(1), glm::vec3(0), *world, 0, 0);
        actors.wait_idle();
        actors.append(glm::mat4(1), glm::vec3(0), *world, 0, 0);
        REQUIRE(actors.instances() == 1);
        REQUIRE(present(renderer, finish(actors)));
        REQUIRE_FALSE(trace.parts.empty());
        CHECK(trace.texture_count > 1); // its textures have slots of their own
        const auto initial = trace.bones;
        actors.append(glm::mat4(1), glm::vec3(0), *world, 0, 0.15);
        REQUIRE(present(renderer, finish(actors)));
        REQUIRE(initial.size() == trace.bones.size());
        bool moved = false;
        for (std::size_t i = 0; i < initial.size(); ++i) moved = moved || initial[i] != trace.bones[i];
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

TEST_CASE("Portable actors skin on the CPU for a module that does not draw rhi::Actors") {
    Trace trace;
    auto renderer = trace.renderer(false); // as the OpenGL module
    REQUIRE_FALSE(renderer.draws_actors());
    auto world = std::make_unique<game::WorldState>();
    human(*world, 1);
    human(*world, 2);
    std::vector<rhi::Draw> draws;
    PortableActors actors(renderer, library());
    std::vector<assets::PointLight> lights(1);
    lights[0].radius = 10;
    actors.set_zone_lights(lights); // no grid for it: its draws carry their light in the vertex
    auto frame = [&](double seconds) {
        draws.clear();
        actors.append(glm::mat4(1), glm::vec3(0), *world, 0, seconds);
        actors.draws(draws, false);
        CHECK_FALSE(finish(actors)); // never an rhi::Actors for it
    };
    for (int i = 0; i < 3; ++i) {
        frame(0);
        actors.wait_idle();
    }
    frame(0);
    REQUIRE(actors.instances() == 2);
    REQUIRE_FALSE(draws.empty());
    CHECK(trace.raw == 0);
    CHECK(trace.buffers == 3); // the mesh's own indices, the frame's skinned vertices and the crowd's indices
    CHECK(trace.textures == 2); // the white fallbacks of the fixture's two absent bitmaps
    // Both wear the same picture: one draw, the second character's indices after the first's, on its own vertices.
    REQUIRE(draws.size() == 1);
    CHECK(draws.front().vertex_offset == 0);
    CHECK(draws.front().first_index == 0);
    REQUIRE(draws.front().index_count == trace.indices.size());
    REQUIRE(trace.indices.size() % 2 == 0);
    const auto each = trace.indices.size() / 2, body = trace.vertices.size() / 2;
    const bool ascending = trace.indices[0] < trace.indices[each];
    for (std::size_t i = 0; i < each; ++i) {
        const auto low = trace.indices[ascending ? i : each + i], high = trace.indices[ascending ? each + i : i];
        CHECK(low < body);
        CHECK(high == low + body);
    }
    const auto texture = draws.front().texture;
    const float clear[4]{};
    CHECK(renderer.present(16, 16, draws, clear));
    const auto vertex = trace.vertices.front();
    auto& spawn = world->spawns.at(1);
    spawn.display_valid = true;
    spawn.display_position.x = 2;
    const std::unordered_set<std::uint32_t> invisible{2};
    actors.set_hidden_spawns(&invisible);
    frame(0.2);
    REQUIRE(actors.instances() == 1);
    CHECK(trace.vertices.front().x == doctest::Approx(vertex.x + 2));
    REQUIRE(draws.size() == 1);
    CHECK(draws.front().index_count == each);
    CHECK(draws.front().texture.id != texture.id); // the picture's next frame
    CHECK(trace.buffers == 3);
    spawn.display_position.x = 10000;
    frame(0.3);
    CHECK(draws.empty());
    CHECK(trace.buffers == 1); // offscreen keeps its mesh's indices
    world->spawns.clear();
    frame(0.4);
    CHECK(draws.empty());
    CHECK(trace.buffers == 0);
    CHECK(trace.textures == 0);
}

TEST_CASE("Portable models on the CPU: a faded one is drawn blended from its own mesh's indices") {
    Trace trace;
    auto renderer = trace.renderer(false);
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
        std::array<ActorDraw, 2> subjects{first, first};
        subjects[1].attached = true;
        subjects[1].parent[3].x = 3.0f;
        subjects[1].alpha = 0.5f;
        std::vector<rhi::Draw> draws;
        actors.append_models(glm::mat4(1), glm::vec3(0), subjects, 0);
        actors.draws(draws, true);
        REQUIRE(actors.instances() == 2);
        REQUIRE(draws.size() >= 2);
        CHECK(draws.front().light[15] == 4.0f);
        CHECK(draws.front().indices.id != draws.back().indices.id);
        CHECK(draws.front().vertex_offset == 0);
        CHECK(draws.front().blend == rhi::Blend::Opaque);
        CHECK(draws.back().blend == rhi::Blend::Alpha);
        const auto offset = static_cast<std::size_t>(draws.back().vertex_offset);
        REQUIRE(offset > 0);
        REQUIRE(offset < trace.vertices.size());
        CHECK(trace.vertices[offset].x == doctest::Approx(trace.vertices.front().x + 3.0f));
        CHECK(trace.vertices[offset].a == 128);
        CHECK(trace.buffers == 3);
    }
    CHECK(trace.buffers == 0);
    CHECK(trace.textures == 0);
}
