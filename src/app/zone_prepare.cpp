#include "app/zone_prepare.h"

#include <utility>

#include "assets/ground_refine.h"
#include "core/log.h"
#include "game/revamped_zone.h"

namespace hailstone::app {

void PreparedZone::start_flora(const GameDir& game, std::filesystem::path rules_dir, bool outdoor,
                               std::optional<float> max_slope) {
    std::shared_ptr<const assets::FloraExtraGround> lawn;
    if (land) lawn = {land, &land->lawn};
    flora.start(game, *loaded, std::move(rules_dir), outdoor, std::move(lawn), max_slope);
}

std::unique_ptr<PreparedZone> prepare_zone(const ZoneInputs& inputs, const GameDir& game,
                                           render::ZoneRenderer::Prepare build, core::WorkerPool* pool,
                                           const ZonePrepareHooks& hooks) {
    auto out = std::make_unique<PreparedZone>(pool);
    prepare_zone(*out, inputs, game, build, pool, hooks);
    return out;
}

void prepare_zone(PreparedZone& p, const ZoneInputs& inputs, const GameDir& game, render::ZoneRenderer::Prepare build,
                  core::WorkerPool* pool, const ZonePrepareHooks& hooks) {
    const auto check = [&] {
        if (hooks.cancelled && hooks.cancelled()) throw assets::ZoneLoadCancelled();
    };
    // A live folder's revamped .eqg loads when the server's safe point stands on its floor (game/revamped_zone.h). The
    // test's collision mesh is kept: nothing added to the zone after its files (flora, emitters) is collision geometry.
    std::optional<game::CollisionMesh> tested;
    assets::RevampedZoneTest revamped_test;
    if (hooks.safe_point) revamped_test = game::safe_point_test(*hooks.safe_point, tested);
    p.zone = std::make_unique<assets::Zone>(assets::load_zone(game, inputs.zone, hooks.cancelled, revamped_test));
    assets::Zone& zone = *p.zone;
    p.loaded = &zone;
    // A revamped zone with both files whose test failed loads its .s3d: the mesh the test built is the .eqg's.
    if (zone.from_eqg) p.collision = std::move(tested);
    check();
    // The classic ground smoothed for drawing (assets/ground_refine.h, display.smooth_ground); before the flora,
    // which stands on it.
    if (inputs.smooth_ground) {
        const auto r = assets::refine_ground(
            zone, {.wall_bevels = inputs.wall_bevels, .round_trunks = inputs.round_trunks});
        if (inputs.wall_bevels) log::info("wall bevels: {} edges", r.beveled_edges);
        log::info("smoothed ground: {} triangles drawn as {}, {} curved edges, at most {:.2f} units off",
                  r.ground_triangles, r.triangles, r.curved_edges, r.max_offset);
        check();
    }
    // The zone's flames for the modern lighting, and a light for those that have none (before the build takes the
    // lights).
    p.particles = std::make_unique<ZoneParticles>(zone);
    p.particles->set_density(inputs.particle_density);
    p.particles->restore(hooks.emitters);
    p.mesh_fires = assets::placement_fires(zone);
    p.authored_lights = zone.lights.size();
    p.fire_lights = assets::add_fire_lights(zone, p.particles->light_sources(p.mesh_fires));

    // The builds that read the finished zone and nothing else run on the workers beside the renderer's build below,
    // which only reads it too. Nothing changes the zone until they have been waited for.
    const assets::Zone& built_from = zone;
    const auto start = [pool](std::function<void()> work) {
        if (pool) return pool->run(std::move(work));
        work();
        return core::WorkerPool::Task{};
    };
    if (inputs.world || inputs.routes) {
        // The walking routes come from the collision, so the same task makes them after it.
        p.collision_task = start([&built_from, &p, routes = inputs.routes] {
            if (!p.collision) p.collision = game::CollisionMesh::build(built_from);
            if (routes) p.routes = Navigator::make_routes(*p.collision, &built_from.regions, *routes);
        });
    }
    if (inputs.world) {
        // Terrain refinement and replacement selection are final. Both builders read the same immutable mesh.
        p.visual_task = start([&built_from, &p] { p.visual = game::CollisionMesh::build_visual(built_from); });
        p.animated_task = start([&built_from, &p] { p.animated = game::AnimatedObjects::build(built_from); });
        p.ladders_task = start([&built_from, &p] { p.ladders = game::zone_ladders(built_from); });
    }
    if (inputs.ambient_probe) p.probe_task = start([&built_from, &p] { p.probe.emplace(built_from); });

    if (!inputs.device) {
        // A renderer module builds the land later (PortableZone), so whoever starts the plants waits for that.
        if (hooks.land_ready) hooks.land_ready(p);
        return;
    }
    auto options = inputs.options;
    options.cancelled = hooks.cancelled;
    options.land_ready = [&](const std::shared_ptr<const render::HorizonBuild>& land) {
        p.land = land;
        if (hooks.land_ready) hooks.land_ready(p);
    };
    p.build = build(built_from, options, *inputs.device);
    if (!p.build) throw assets::ZoneLoadCancelled();
}

} // namespace hailstone::app
