// The next zone prepared on a thread while the server moves the player (app/zone_ahead.h): the same zone as in place,
// and every way it is not wanted after all.
#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

#include "app/zone_ahead.h"
#include "assets/zone.h"
#include "core/game_dir.h"
#include "core/worker_pool.h"
#include "scratch_dir.h"
#include "tiny_zone.h"

using namespace hailstone;
using render::ZoneRenderer;

namespace {

constexpr auto kPatience = std::chrono::seconds(30);

// Holds the thread inside the renderer's build until it is opened.
struct Gate {
    std::mutex mutex;
    std::condition_variable changed;
    bool closed = false;
    int inside = 0;
    int builds = 0;
    bool fails = false;

    void close() {
        std::lock_guard lock(mutex);
        closed = true;
    }
    void open() {
        std::lock_guard lock(mutex);
        closed = false;
        changed.notify_all();
    }
    bool wait_inside() {
        std::unique_lock lock(mutex);
        return changed.wait_for(lock, kPatience, [&] { return inside > 0; });
    }
    void pass() {
        std::unique_lock lock(mutex);
        ++builds;
        ++inside;
        changed.notify_all();
        changed.wait_for(lock, kPatience, [&] { return !closed; });
        --inside;
        if (fails) throw std::runtime_error("the build failed");
    }
};
Gate gate;

ZoneRenderer::PreparedPtr gated_build(const assets::Zone& zone, const render::ZoneRenderOptions& options,
                                      const ZoneRenderer::DeviceInputs& device) {
    auto inner = options;
    inner.land_ready = [&](const std::shared_ptr<const render::HorizonBuild>& land) {
        if (options.land_ready) options.land_ready(land);
        gate.pass(); // the land is told, the rest of the build is still to come
    };
    return ZoneRenderer::prepare(zone, inner, device);
}

struct Fixture {
    test::ScratchDir dir{"zone_ahead"};
    core::WorkerPool pool{2};
    GameDir game;
    Fixture() {
        test::write_tiny_zone(dir.path(), "tiny");
        test::write_tiny_zone(dir.path(), "other");
        game.set_base(dir.path());
        std::lock_guard lock(gate.mutex);
        gate.closed = gate.fails = false;
        gate.builds = 0;
    }
    app::ZoneInputs inputs(const std::string& zone = "tiny") const {
        app::ZoneInputs in;
        in.zone = zone;
        in.device = ZoneRenderer::DeviceInputs{.max_images = 1024};
        in.files = game.files_token();
        return in;
    }
    // Starts once the thread of a zone dropped before has ended.
    bool start_soon(app::ZoneAhead& ahead, const app::ZoneInputs& in) {
        const auto until = std::chrono::steady_clock::now() + kPatience;
        while (!ahead.start(in, game, gated_build, &pool)) {
            if (std::chrono::steady_clock::now() > until) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return true;
    }
    bool wait_ready(app::ZoneAhead& ahead) {
        const auto until = std::chrono::steady_clock::now() + kPatience;
        while (!ahead.ready()) {
            if (std::chrono::steady_clock::now() > until) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return true;
    }
};

} // namespace

TEST_CASE_FIXTURE(Fixture, "zone ahead: the zone taken is the one made in place") {
    app::ZoneAhead ahead;
    CHECK_FALSE(ahead.take(inputs(), {})); // nothing begun
    REQUIRE(ahead.start(inputs(), game, gated_build, &pool));
    CHECK(ahead.started());
    int lands = 0;
    const auto main_thread = std::this_thread::get_id();
    const auto p = ahead.take(inputs(), [&](app::PreparedZone& z) {
        ++lands;
        CHECK(std::this_thread::get_id() == main_thread);
        CHECK(z.zone);
    });
    REQUIRE(p);
    CHECK_FALSE(ahead.started());
    CHECK(lands == 1);
    const auto direct = app::prepare_zone(inputs(), game, gated_build, &pool);
    REQUIRE(p->build);
    const auto a = ZoneRenderer::prepared_ground(*p->build), b = ZoneRenderer::prepared_ground(*direct->build);
    CHECK(a.indices == b.indices);
    CHECK(a.positions == b.positions);
    p->collision_task.wait();
    direct->collision_task.wait();
    CHECK(p->collision->triangle_count() == direct->collision->triangle_count());
    // The next one begins at once: the thread has ended or is about to.
    CHECK(start_soon(ahead, inputs("other")));
}

TEST_CASE_FIXTURE(Fixture, "zone ahead: the plants begin while the rest is still being built") {
    app::ZoneAhead ahead;
    gate.close();
    REQUIRE(ahead.start(inputs(), game, gated_build, &pool));
    bool told = false;
    const auto p = ahead.take(inputs(), [&](app::PreparedZone& z) {
        told = gate.wait_inside(); // the build has not ended
        z.start_flora(game, dir.path(), true);
        gate.open();
    });
    REQUIRE(p);
    CHECK(told);
    CHECK(p->flora.started());
    CHECK(p->build);
}

TEST_CASE_FIXTURE(Fixture, "zone ahead: any input that changed drops it") {
    const auto differs = [&](auto change) {
        app::ZoneAhead ahead;
        REQUIRE(ahead.start(inputs(), game, gated_build, &pool));
        auto now = inputs();
        change(now);
        CHECK_FALSE(now == inputs());
        CHECK_FALSE(ahead.take(now, {}));
        CHECK_FALSE(ahead.started());
    };
    differs([](auto& in) { in.zone = "other"; });
    differs([](auto& in) { in.smooth_ground = false; });
    differs([](auto& in) { in.particle_density = 0.5f; });
    differs([](auto& in) { in.routes.emplace(); });
    differs([](auto& in) { in.world = false; });
    differs([](auto& in) { in.ambient_probe = false; });
    differs([](auto& in) { in.device.reset(); });
    differs([](auto& in) { in.device->max_images = 8; });
    differs([](auto& in) { in.device->limits.max_side = 256; });
    differs([](auto& in) { in.device->gpu_mips = false; });
    differs([](auto& in) { in.device->drop_empty_leaves = true; });
    differs([](auto& in) { in.options.multipass_lighting = true; });
    differs([](auto& in) { in.options.light_shadow_keys = true; });
    differs([](auto& in) { in.options.details = false; });
    differs([](auto& in) { in.options.material_maps = false; });
    differs([](auto& in) { in.options.ground_layers = true; });
    differs([](auto& in) { in.options.land_trees = false; });
    differs([](auto& in) { in.options.terrain_cache = "elsewhere.bin"; });
    differs([](auto& in) { in.options.instance_static_props = false; });
    differs([](auto& in) { ++in.texture_pack; });
    differs([](auto& in) { in.texture_pack_maps = false; });
    differs([](auto& in) { in.mesh_tangents = false; });
    // The game's files: read again, they may be others.
    app::ZoneAhead ahead;
    REQUIRE(ahead.start(inputs(), game, gated_build, &pool));
    game.rescan();
    CHECK_FALSE(ahead.take(inputs(), {}));
    // Callbacks are no input.
    auto called = inputs();
    called.options.cancelled = [] { return false; };
    CHECK(called == inputs());
}

TEST_CASE_FIXTURE(Fixture, "zone ahead: dropped while it runs, nobody waits, and two never run at once") {
    app::ZoneAhead ahead;
    gate.close();
    REQUIRE(ahead.start(inputs(), game, gated_build, &pool));
    REQUIRE(gate.wait_inside());
    ahead.drop("test"); // returns with the thread still held
    ahead.drop("test"); // nothing left
    CHECK_FALSE(ahead.started());
    CHECK_FALSE(ahead.start(inputs("other"), game, gated_build, &pool));
    CHECK_FALSE(ahead.take(inputs("other"), {}));
    gate.open();
    REQUIRE(start_soon(ahead, inputs("other")));
    const auto p = ahead.take(inputs("other"), {});
    REQUIRE(p);
    CHECK(p->zone->name == "other");
    // A zone nobody took goes for the next one, and what is left goes with the owner.
    REQUIRE(start_soon(ahead, inputs()));
    REQUIRE(start_soon(ahead, inputs("other")));
}

TEST_CASE_FIXTURE(Fixture, "zone ahead: what preparing it throws comes out of take") {
    app::ZoneAhead ahead;
    REQUIRE(ahead.start(inputs("absent"), game, gated_build, &pool));
    CHECK_THROWS_AS(ahead.take(inputs("absent"), {}), std::runtime_error);
    // After the land was told, while the taker still starts the plants on it.
    {
        std::lock_guard lock(gate.mutex);
        gate.fails = true;
        gate.closed = true;
    }
    REQUIRE(start_soon(ahead, inputs()));
    CHECK_THROWS_WITH(ahead.take(inputs(), [&](app::PreparedZone& z) {
        CHECK(gate.wait_inside());
        gate.open();
        z.start_flora(game, dir.path(), true);
    }), "the build failed");
    CHECK_FALSE(ahead.started());
}

TEST_CASE_FIXTURE(Fixture, "zone ahead: a taker that throws at the land lets the zone go") {
    app::ZoneAhead ahead;
    gate.close();
    REQUIRE(ahead.start(inputs(), game, gated_build, &pool));
    CHECK_THROWS_WITH(ahead.take(inputs(), [](app::PreparedZone&) { throw std::runtime_error("no plants"); }),
                      "no plants");
    CHECK_FALSE(ahead.started());
    CHECK_FALSE(ahead.start(inputs(), game, gated_build, &pool)); // still ending
    gate.open();
    CHECK(start_soon(ahead, inputs()));
}

TEST_CASE_FIXTURE(Fixture, "zone ahead: ready tells when the job is done, also with an error, and wait_ended joins") {
    app::ZoneAhead ahead;
    CHECK_FALSE(ahead.ready());
    gate.close();
    REQUIRE(ahead.start(inputs(), game, gated_build, &pool));
    REQUIRE(gate.wait_inside());
    CHECK_FALSE(ahead.ready());
    gate.open();
    REQUIRE(wait_ready(ahead));
    CHECK(ahead.ready());
    REQUIRE(ahead.take(inputs(), {}));
    CHECK_FALSE(ahead.ready());
    // A job that throws is done too.
    REQUIRE(ahead.start(inputs("absent"), game, gated_build, &pool));
    REQUIRE(wait_ready(ahead));
    CHECK(ahead.ready());
    CHECK_THROWS_AS(ahead.take(inputs("absent"), {}), std::runtime_error);
    // wait_ended lets the zone go and waits for the thread.
    gate.close();
    REQUIRE(start_soon(ahead, inputs()));
    REQUIRE(gate.wait_inside());
    std::atomic<bool> ended{false};
    std::thread waiter([&] {
        ahead.wait_ended();
        ended = true;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK_FALSE(ended.load());
    gate.open();
    waiter.join();
    CHECK(ended.load());
    CHECK_FALSE(ahead.started());
    CHECK_FALSE(ahead.ready());
    REQUIRE(start_soon(ahead, inputs()));
    REQUIRE(wait_ready(ahead));
    REQUIRE(ahead.take(inputs(), {}));
}

TEST_CASE_FIXTURE(Fixture, "zone ahead: failed is true only once the job ended with an error, and false after a drop") {
    app::ZoneAhead ahead;
    CHECK_FALSE(ahead.failed());
    gate.close();
    REQUIRE(ahead.start(inputs(), game, gated_build, &pool));
    CHECK_FALSE(ahead.failed()); // still building
    gate.open();
    REQUIRE(ahead.take(inputs(), {}));
    CHECK_FALSE(ahead.failed()); // succeeded and taken
    // A missing zone finishes with an error.
    REQUIRE(start_soon(ahead, inputs("absent")));
    REQUIRE(wait_ready(ahead));
    CHECK(ahead.failed());
    CHECK_THROWS_AS(ahead.take(inputs("absent"), {}), std::runtime_error);
    CHECK_FALSE(ahead.failed());
    // A job still building is not failed, and a dropped one is not either, error or not.
    gate.close();
    REQUIRE(start_soon(ahead, inputs()));
    REQUIRE(gate.wait_inside());
    CHECK_FALSE(ahead.failed());
    ahead.drop("test");
    CHECK_FALSE(ahead.failed());
    gate.open();
    REQUIRE(start_soon(ahead, inputs("absent")));
    REQUIRE(wait_ready(ahead));
    CHECK(ahead.failed());
    ahead.drop("test");
    CHECK_FALSE(ahead.failed());
}

TEST_CASE("zone ahead: begun at a zone change, and at a login to a server without files of its own") {
    using app::zone_ahead_may_start;
    CHECK(zone_ahead_may_start({.zoning = true}));
    CHECK(zone_ahead_may_start({.zoning = true, .server_files = true}));
    CHECK_FALSE(zone_ahead_may_start({.zoning = true, .zone_held = true}));
    CHECK(zone_ahead_may_start({}));
    CHECK(zone_ahead_may_start({.zone_held = true, .character_select = true}));
    CHECK_FALSE(zone_ahead_may_start({.zone_held = true, .character_select = true, .server_files = true}));
    CHECK_FALSE(zone_ahead_may_start({.zone_held = true}));
}

TEST_CASE("zone ahead: only a live folder's revamped zone with an .eqg waits for the server's safe point") {
    test::ScratchDir dir("zone_ahead_revamped");
    const auto touch = [&](const char* name) { std::ofstream(dir.path() / name) << "x"; };
    touch("nektulos.s3d");
    touch("nektulos.eqg");
    touch("arena.s3d");
    touch("bazaar.eqg");
    touch("tutoriala.s3d");
    touch("tutoriala.eqg");
    GameDir game(dir.path());
    CHECK_FALSE(assets::zone_needs_safe_point(game, "nektulos")); // a RoF2 folder: the name decides
    touch("spells_us_str.txt"); // a live folder
    game.rescan();
    CHECK(assets::zone_needs_safe_point(game, "Nektulos"));
    CHECK(assets::zone_needs_safe_point(game, "bazaar"));
    CHECK_FALSE(assets::zone_needs_safe_point(game, "arena")); // no .eqg
    CHECK_FALSE(assets::zone_needs_safe_point(game, "tutoriala"));
    CHECK_FALSE(assets::zone_needs_safe_point(game, "absent"));
    // The server's own .eqg decides alone.
    test::ScratchDir server("zone_ahead_server");
    std::ofstream(server.path() / "nektulos.eqg") << "x";
    game.set_overlay(server.path());
    CHECK_FALSE(assets::zone_needs_safe_point(game, "nektulos"));
}
