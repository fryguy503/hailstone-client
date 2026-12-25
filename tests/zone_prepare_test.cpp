// A zone's load without the graphics device (app/zone_prepare.h): the same zone as its steps by hand, with and without
// worker threads, and what stops it.
#include <doctest/doctest.h>

#include <algorithm>
#include <stdexcept>
#include <string>

#include "app/zone_prepare.h"
#include "assets/ground_refine.h"
#include "core/game_dir.h"
#include "core/worker_pool.h"
#include "game_files.h"
#include "scratch_dir.h"
#include "tiny_zone.h"

using namespace hailstone;

namespace {

constexpr render::ZoneRenderer::Prepare kBuild = &render::ZoneRenderer::prepare;

app::ZoneInputs inputs(const std::string& zone) {
    app::ZoneInputs in;
    in.zone = zone;
    in.device = render::ZoneRenderer::DeviceInputs{.max_images = 1024};
    in.options.light_shadow_keys = true;
    return in;
}

bool same_collision(const game::CollisionMesh& a, const game::CollisionMesh& b) {
    return std::ranges::equal(a.triangles(), b.triangles(), [](const auto& s, const auto& t) {
        return s.v0 == t.v0 && s.v1 == t.v1 && s.v2 == t.v2 && s.flags == t.flags;
    });
}

void check_same_as_by_hand(const GameDir& game, const std::string& name) {
    CAPTURE(name);
    const auto in = inputs(name);
    auto zone = assets::load_zone(game, name);
    assets::refine_ground(zone);
    const app::ZoneParticles particles(zone);
    const std::size_t authored = zone.lights.size();
    const auto fires = assets::placement_fires(zone);
    assets::add_fire_lights(zone, assets::merge_fires(fires, particles.fires()));
    const auto build = render::ZoneRenderer::prepare(zone, in.options, *in.device);
    REQUIRE(build);
    const auto ground = render::ZoneRenderer::prepared_ground(*build);
    const auto counts = render::ZoneRenderer::prepared_counts(*build);
    REQUIRE(counts.triangles > 0);
    const auto collision = game::CollisionMesh::build(zone), visual = game::CollisionMesh::build_visual(zone);
    const render::AmbientProbe probe(zone);

    core::WorkerPool two(2);
    for (core::WorkerPool* pool : {&two, static_cast<core::WorkerPool*>(nullptr)}) {
        const auto p = app::prepare_zone(in, game, kBuild, pool);
        CHECK(p->authored_lights == authored);
        CHECK(p->fire_lights == zone.lights.size() - authored);
        CHECK(p->mesh_fires.size() == fires.size());
        REQUIRE(p->zone->lights.size() == zone.lights.size());
        for (std::size_t i = 0; i < zone.lights.size(); ++i) {
            CHECK((p->zone->lights[i].position == zone.lights[i].position));
            CHECK(p->zone->lights[i].radius == zone.lights[i].radius);
        }
        REQUIRE(p->build);
        const auto made = render::ZoneRenderer::prepared_ground(*p->build);
        CHECK(made.block == ground.block);
        CHECK(made.indices == ground.indices);
        CHECK(made.positions == ground.positions);
        CHECK(render::ZoneRenderer::prepared_bytes(*p->build) == render::ZoneRenderer::prepared_bytes(*build));
        CHECK(render::ZoneRenderer::prepared_counts(*p->build).chunks == counts.chunks);
        CHECK(p->land == render::ZoneRenderer::prepared_land(*p->build).build);
        p->collision_task.wait();
        p->visual_task.wait();
        p->animated_task.wait();
        p->ladders_task.wait();
        p->probe_task.wait();
        REQUIRE(p->collision);
        CHECK(same_collision(*p->collision, collision));
        REQUIRE(p->visual);
        CHECK(same_collision(*p->visual, visual));
        REQUIRE(p->animated);
        CHECK(p->animated->part_count() == game::AnimatedObjects::build(zone).part_count());
        CHECK(p->ladders.size() == game::zone_ladders(zone).size());
        REQUIRE(p->probe);
        const glm::vec3 middle = (zone.bounds_min + zone.bounds_max) * 0.5f;
        CHECK((p->probe->sample(middle) == probe.sample(middle)));
        CHECK_FALSE(p->routes); // none asked for
    }
}

} // namespace

TEST_CASE("zone prepare: the same zone as its steps by hand") {
    test::ScratchDir dir("zone_prepare");
    test::write_tiny_zone(dir.path(), "tiny");
    check_same_as_by_hand(GameDir(dir.path()), "tiny");
    if (const auto* game = test::game_dir())
        for (const char* name : {"bazaar", "qeynos2"})
            if (test::game_file(std::string(name) + ".s3d")) check_same_as_by_hand(*game, name);
}

TEST_CASE("zone prepare: only what was asked for, and the plants from the moment the land is final") {
    test::ScratchDir dir("zone_prepare_parts");
    test::write_tiny_zone(dir.path(), "tiny");
    const GameDir game(dir.path());
    core::WorkerPool two(2);
    auto in = inputs("tiny");
    in.world = in.ambient_probe = false;
    int calls = 0;
    app::ZonePrepareHooks hooks;
    hooks.land_ready = [&](app::PreparedZone& p) {
        ++calls;
        CHECK_FALSE(p.build); // still being made
        p.start_flora(game, dir.path(), true);
    };
    auto p = app::prepare_zone(in, game, kBuild, &two, hooks);
    CHECK(calls == 1);
    CHECK(p->build);
    CHECK(p->flora.started());
    CHECK_FALSE(p->collision_task.valid());
    CHECK_FALSE(p->probe_task.valid());
    // A portable renderer builds the zone itself.
    in.device.reset();
    p = app::prepare_zone(in, game, nullptr, &two, hooks);
    CHECK(calls == 2);
    CHECK_FALSE(p->build);
    CHECK_FALSE(p->land);
    // The walking routes need the collision, whether or not the rest of the world was asked for.
    in.routes = app::Navigator::RouteOptions{.prebuild = true};
    p = app::prepare_zone(in, game, nullptr, &two);
    p->collision_task.wait();
    CHECK(p->collision);
    CHECK(p->routes);
    CHECK_FALSE(p->visual);
}

TEST_CASE("zone prepare: missing files and a cancelled load throw, with the workers done") {
    test::ScratchDir dir("zone_prepare_stop");
    test::write_tiny_zone(dir.path(), "tiny");
    const GameDir game(dir.path());
    core::WorkerPool two(2);
    CHECK_THROWS_AS(app::prepare_zone(inputs("absent"), game, kBuild, &two), std::runtime_error);
    // Stopped at each question it asks in turn, the last ones while the workers read the zone.
    for (int allowed = 0;; ++allowed) {
        int asked = 0;
        app::ZonePrepareHooks hooks;
        hooks.cancelled = [&] { return asked++ >= allowed; };
        try {
            app::prepare_zone(inputs("tiny"), game, kBuild, &two, hooks);
            CHECK(allowed > 3);
            break;
        } catch (const assets::ZoneLoadCancelled&) {
        }
        REQUIRE(allowed < 1000);
    }
}
