// app/spawn_pick.h: a spawn's actor in the world click and in the nameplate's scene depth, a body-less skeleton
// (race 127's IVM) among them.
#include <doctest/doctest.h>

#include <algorithm>
#include <vector>

#include "app/nameplate_input.h"
#include "app/spawn_pick.h"
#include "game/cameras.h"
#include "game/clicks.h"
#include "game/swept_sphere.h"
#include "game/world_state.h"
#include "render/actor_renderer.h"
#include "render/camera.h"
#include "render/culling.h"
#include "game_files.h"

using namespace hailstone;

TEST_CASE("ground placement: closest visible solid floor, with walls and props blocking farther ground") {
    const game::PickSegment ray{{0, 0, 6}, {8, 0, -8}};
    const game::PickTriangle floor{{0, -5, 0}, {12, -5, 0}, {6, 5, 0}, {0, 0, 1}, 0};
    game::PickTriangle upper{{0, -5, 2}, {12, -5, 2}, {6, 5, 2}, {0, 0, 1}, 0};
    game::PickTriangle wall{{3, -5, -2}, {3, 5, -2}, {3, 0, 10}, {-1, 0, 0}, 0};
    game::PickScene scene;
    scene.world = [&](const auto&, const auto& sink) { sink(floor); sink(upper); };

    auto hit = game::pick_ground_placement(ray, scene);
    REQUIRE(hit);
    CHECK(hit->z == doctest::Approx(2));
    upper.flags = game::kTrianglePassable;
    CHECK_FALSE(game::pick_ground_placement(ray, scene));
    upper.flags = game::kTriangleInvisible;
    hit = game::pick_ground_placement(ray, scene);
    REQUIRE(hit);
    CHECK(hit->z == doctest::Approx(0));
    scene.world = [&](const auto&, const auto& sink) { sink(floor); sink(wall); };
    CHECK_FALSE(game::pick_ground_placement(ray, scene));
    wall.flags = game::kTriangleTransparent;
    CHECK(game::pick_ground_placement(ray, scene).has_value());
    wall.flags = 0;
    wall.normal = {1, 0, 0};
    CHECK(game::pick_ground_placement(ray, scene).has_value());
    wall.visual_two_sided = true;
    CHECK_FALSE(game::pick_ground_placement(ray, scene));
}

namespace {

// A size-6 spawn standing 2.5 units beside a click segment along +X: inside the sphere a spawn without a model
// gets (half its size), but farther than the reach a drawn model of radius 0 is posed within.
constexpr float kSpawnSize = 6.0f;
constexpr float kOldSphereRadius = 3.0f;
constexpr float kClickOffset = 2.5f;
constexpr float kSpawnAhead = 10.0f;
constexpr float kSegmentLength = 100.0f;

const game::PickSegment kSegment{{0.0f, 0.0f, 0.0f}, {kSegmentLength, 0.0f, 0.0f}};
const glm::vec3 kSpawnAt{kSpawnAhead, kClickOffset, 0.0f};

// A spawn the actor renderer drew (with a model of `radius` about its feet) or not, posed or not; its pose has no
// triangles, as a bare IVM's dressed mesh has none.
app::SpawnPickSource source(bool bodiless, bool drawn, bool posed, float drawn_radius = 0.0f) {
    app::SpawnPickSource s;
    s.position = kSpawnAt;
    s.size = kSpawnSize;
    s.bodiless = bodiless;
    s.bounds = [drawn, drawn_radius](glm::vec3& origin, float& radius) {
        origin = kSpawnAt;
        radius = drawn_radius;
        return drawn;
    };
    s.posed = [posed](game::PickActor& actor, const glm::vec3& origin) {
        if (!posed) return false;
        actor.position = origin;
        actor.triangles = [](const game::PickTriangleSink&) {};
        return true;
    };
    return s;
}

int clicked(const std::vector<game::PickActor>& actors, int exclude = -1) {
    game::PickScene scene;
    scene.actors = actors;
    scene.exclude_a = exclude;
    return game::pick_actor(kSegment, scene, game::kClickRequired, game::kClickSkip).actor;
}

game::PickActor clickable() {
    game::PickActor a;
    a.mask = game::kClickRequired;
    return a;
}

} // namespace

TEST_CASE("spawn pick: a hovering body is visible and clickable above its origin, with a stable nameplate") {
    using namespace assets;
    using render::ActorRenderer;
    CharacterModel model;
    model.parents = {-1};
    model.order = {0};
    model.vertices.resize(3);
    model.vertices[0].position = {0, -1, -1};
    model.vertices[1].position = {0, 1, -1};
    model.vertices[2].position = {0, 0, 1};
    model.indices = {0, 1, 2};
    model.clips[""].tracks = {AnimationTrack{BonePose{}}};
    BonePose low, high;
    low.translation.z = 16;
    high.translation.z = 18;
    auto& stand = model.clips["P01"];
    stand.frame_count = 2;
    stand.tracks = {AnimationTrack{low, high}};
    model.measure_wld_bounds();

    render::ActorDraw draw;
    draw.model = &model;
    draw.clip = &stand;
    draw.scale = 0.5f;
    draw.position = {kSpawnAhead, 0, -9};
    draw.time = 0.1f; // second key, body centred on kSegment
    const float radius = ActorRenderer::draw_radius(draw);
    CHECK(model.bounds_max.z == 1);
    CHECK(model.standing_top() == 17);
    const auto head = app::nameplate_head(draw.position, model.standing_top() * draw.scale, 0, {});
    CHECK(head.z == doctest::Approx(1.0f));
    CHECK(radius >= 9.5f);
    CHECK(ActorRenderer::inside_radius(draw) < 1.0f); // light in the gap
    render::FlyCamera camera;
    const auto view = render::frustum_from(camera.projection(1280, 720, 2000) * camera.view());
    CHECK(render::actor_needs_pose(&view, draw.position, radius, false, {}, 0));

    app::SpawnPickSource s;
    s.bounds = [&](glm::vec3& origin, float& r) {
        origin = draw.position;
        r = radius;
        return true;
    };
    s.posed = [&](game::PickActor& actor, const glm::vec3& origin) {
        glm::mat4 bone;
        if (!ActorRenderer::bone_world(draw, 0, bone)) return false;
        actor.position = origin;
        actor.bound_center = glm::vec3(bone[3]);
        actor.bound_radius = 1;
        actor.triangles = [&, bone](const game::PickTriangleSink& sink) {
            const auto vertex = [&](std::size_t i) { return glm::vec3(bone * glm::vec4(model.vertices[i].position, 1)); };
            sink({vertex(0), vertex(1), vertex(2), {-1, 0, 0}, 0});
        };
        return true;
    };
    std::vector<game::PickActor> actors;
    int exclude = -1;
    REQUIRE(app::add_world_click_spawn(actors, exclude, clickable(), s, kSegment, false));
    CHECK(clicked(actors) == 0);
    game::PickScene scene;
    scene.actors = actors;
    const game::PickSegment below{{0, 0, draw.position.z}, kSegment.dir};
    CHECK(game::pick_actor(below, scene, game::kClickRequired, game::kClickSkip).actor == -1);
    scene.world = [](const auto&, const auto& sink) { sink({{5, -2, -2}, {5, 2, -2}, {5, 0, 2}, {-1, 0, 0}, 0}); };
    CHECK(game::pick_actor(kSegment, scene, game::kClickRequired, game::kClickSkip).actor == -1);

    actors.clear();
    REQUIRE(app::add_nameplate_depth_spawn(actors, s, kSegment));
    scene = {};
    scene.actors = actors;
    const auto depth = app::nameplate_scene_depth(kSegment, scene, {1, 0, 0});
    REQUIRE(depth);
    CHECK(*depth == doctest::Approx(kSpawnAhead));

    // A normal stance overlaps the rest box. A later jump must not move the plate or inflate every pick.
    stand.tracks[0] = AnimationTrack{BonePose{}, high};
    model.measure_wld_bounds();
    CHECK(model.standing_top() == model.bounds_max.z);
    CHECK(ActorRenderer::draw_radius(draw) == ActorRenderer::inside_radius(draw));

    // Without a stand clip the idle supplies the stance.
    model.clips.erase("P01");
    model.clips["O01"].tracks = {AnimationTrack{high}};
    model.measure_wld_bounds();
    CHECK(model.standing_top() == 19);
}

TEST_CASE("spawn pick: Plane of Knowledge Drixie idle frames fit inside the pick radius and below the plate" *
          doctest::skip(!test::game_dir())) {
    if (!test::game_file("poknowledge_chr.s3d")) return;
    const auto archives = assets::CharacterLibrary::open_archives(*test::game_dir(), {"poknowledge_chr.s3d"});
    assets::CharacterLibrary library(archives);
    const auto model = library.model("DRI");
    REQUIRE(model);
    render::ActorDraw draw;
    draw.model = model.get();
    draw.scale = 0.2f; // classic size 1
    const float radius = render::ActorRenderer::draw_radius(draw);
    const auto head = app::nameplate_head(draw.position, model->standing_top() * draw.scale, 0, {});
    for (const auto* code : {"P01", "O01"}) {
        const auto* clip = model->clip(code);
        REQUIRE(clip);
        for (std::uint32_t frame = 0; frame < clip->frame_count; ++frame) {
            CAPTURE(code);
            CAPTURE(frame);
            std::vector<glm::mat4> bones;
            model->sample(*clip, static_cast<float>(frame * clip->frame_ms) / 1000.0f, true, bones);
            float farthest = 0.0f, top = 0.0f;
            for (const auto& v : model->vertices) {
                const glm::vec3 p = glm::vec3(bones[v.bones[0]] * glm::vec4(v.position, 1)) * draw.scale;
                farthest = std::max(farthest, glm::length(p));
                top = std::max(top, p.z);
            }
            CHECK(radius >= farthest);
            CHECK(head.z > top);
        }
    }
}

TEST_CASE("spawn pick: a bare IVM keeps the old click sphere, drawn or past the actor clip") {
    for (bool drawn : {true, false}) {
        CAPTURE(drawn);
        std::vector<game::PickActor> actors;
        int exclude = -1;
        REQUIRE(app::add_world_click_spawn(actors, exclude, clickable(), source(true, drawn, true), kSegment, false));
        REQUIRE(actors.size() == 1);
        CHECK(actors.front().sphere_radius == doctest::Approx(kOldSphereRadius));
        CHECK(actors.front().mask == game::kClickRequired); // the caller's mask is kept
        CHECK(exclude == -1);
        CHECK(clicked(actors) == 0);
    }
    // A drawn model with a body is posed instead, and one of radius 0 is out of reach 2.5 away.
    std::vector<game::PickActor> actors;
    int exclude = -1;
    CHECK_FALSE(app::add_world_click_spawn(actors, exclude, clickable(), source(false, true, true), kSegment, false));
    CHECK(actors.empty());
}

TEST_CASE("spawn pick: exclude_view still leaves out the player's own IVM") {
    std::vector<game::PickActor> actors;
    int exclude = -1;
    // Another spawn first, so the index is not trivially 0.
    REQUIRE(app::add_world_click_spawn(actors, exclude, clickable(), source(false, false, false), kSegment, false));
    REQUIRE(app::add_world_click_spawn(actors, exclude, clickable(), source(true, true, true), kSegment, true));
    REQUIRE(actors.size() == 2);
    CHECK(exclude == 1);
    CHECK(clicked(actors) == 0);
    CHECK(clicked(actors, exclude) == 0); // the other spawn, not the excluded one
    std::vector<game::PickActor> alone(actors.begin() + 1, actors.end());
    CHECK(clicked(alone) == 0);
    CHECK(clicked(alone, 0) == -1);
}

TEST_CASE("spawn pick: first person and clickthrough bit 0 exclude the local rider and mount together") {
    game::WorldState world;
    world.player_id = 10;
    world.spawns[10].mount_id = 20;
    world.spawns[20].rider_id = 10;
    game::PickCallInput input;
    input.camera_type = game::kCameraWheelFollow;
    input.click_through = 6; // pets and mercenaries only
    auto call = app::world_pick_call(world, input);
    CHECK_FALSE(call.exclude_view);
    CHECK_FALSE(call.exclude_mount);

    input.click_through = 1;
    call = app::world_pick_call(world, input);
    CHECK(call.exclude_view);
    CHECK(call.exclude_mount);
    input.camera_type = game::kCameraFirstPerson;
    input.click_through = 0;
    call = app::world_pick_call(world, input);
    CHECK(call.exclude_view);
    CHECK(call.exclude_mount);

    // Looking through another actor still excludes it, but leaves the player's mount pickable.
    world.view_id = 30;
    world.spawns[30].id = 30;
    call = app::world_pick_call(world, input);
    CHECK(call.exclude_view);
    CHECK_FALSE(call.exclude_mount);
    world.view_id = 0;
    world.spawns.erase(20);
    call = app::world_pick_call(world, input);
    CHECK(call.exclude_view);
    CHECK_FALSE(call.exclude_mount);
}

TEST_CASE("spawn pick: a bare or clipped IVM never hides a nameplate behind it") {
    const glm::vec3 forward(1.0f, 0.0f, 0.0f);
    const auto depth = [&](const app::SpawnPickSource& s, bool added) {
        std::vector<game::PickActor> actors;
        CHECK(app::add_nameplate_depth_spawn(actors, s, kSegment) == added);
        game::PickScene scene;
        scene.actors = actors;
        return app::nameplate_scene_depth(kSegment, scene, forward);
    };
    // Bare and drawn: only its posed items count, and it holds none.
    CHECK_FALSE(depth(source(true, true, true, kOldSphereRadius), true));
    // Past the actor clip, or not posed yet: nothing of it is drawn.
    CHECK_FALSE(depth(source(true, false, false), false));
    CHECK_FALSE(depth(source(true, true, false, kOldSphereRadius), false));
    // A spawn with a body keeps its conservative sphere in both cases, as before.
    CHECK(depth(source(false, false, false), true));
    CHECK(depth(source(false, true, false, kOldSphereRadius), true));
}
