#pragma once

// A zone's load without the graphics device: its files, the smoothed ground, its flames' lights, the renderer's build
// of it and what the game asks of it (collision, walking routes, moving parts, ladders, baked light). prepare_zone runs
// on any thread; the renderers are made from its result on the main thread (ClientApp::load_zone).

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "app/navigator.h"
#include "app/zone_particles.h"
#include "assets/zone.h"
#include "assets/zone_fires.h"
#include "assets/zone_flora.h"
#include "core/worker_pool.h"
#include "game/animated_objects.h"
#include "game/collision.h"
#include "game/zone_ladders.h"
#include "render/ambient_probe.h"
#include "render/zone_renderer.h"

namespace hailstone { class GameDir; }

namespace hailstone::app {

// What a load is made from, by value: two loads with equal inputs give the same zone.
struct ZoneInputs {
    std::string zone; // short name
    bool smooth_ground = true;
    bool wall_bevels = false;  // experimental, with smooth_ground (assets::GroundRefineOptions)
    bool round_trunks = false; // the same
    float particle_density = 1.0f;                 // EnvironmentParticleDensity: at 0 the clouds give no light
    std::optional<Navigator::RouteOptions> routes; // none: no walking routes
    bool world = true;                             // collision, moving parts and ladders
    bool ambient_probe = true;
    // The Vulkan renderer's build. Without `device` the zone is left to a portable renderer, which builds it itself.
    std::optional<render::ZoneRenderer::DeviceInputs> device;
    render::ZoneRenderOptions options; // `cancelled` and `land_ready` are prepare_zone's own
    // What the build reads by itself, to tell whether it changed: the game's files (GameDir::files_token) and the
    // texture pack in use (assets::texture_overrides).
    std::shared_ptr<const void> files;
    std::uint64_t texture_pack = 0;
    bool texture_pack_maps = true;
    bool mesh_tangents = true; // assets::mesh_tangents_enabled

    bool operator==(const ZoneInputs& o) const {
        return zone == o.zone && smooth_ground == o.smooth_ground && wall_bevels == o.wall_bevels &&
               round_trunks == o.round_trunks && particle_density == o.particle_density &&
               routes == o.routes && world == o.world && ambient_probe == o.ambient_probe && device == o.device &&
               options.same_build(o.options) && files == o.files && texture_pack == o.texture_pack &&
               texture_pack_maps == o.texture_pack_maps && mesh_tangents == o.mesh_tangents;
    }
};

struct PreparedZone {
    explicit PreparedZone(core::WorkerPool* pool) : flora(pool) {}
    PreparedZone(const PreparedZone&) = delete;
    PreparedZone& operator=(const PreparedZone&) = delete;

    std::unique_ptr<assets::Zone> zone; // its address stays: particles, routes and the tasks below point into it
    const assets::Zone* loaded = nullptr; // `zone`'s, also after whoever keeps the zone took it
    std::unique_ptr<ZoneParticles> particles; // no renderer yet
    std::vector<assets::ZoneFire> mesh_fires; // assets::placement_fires
    std::size_t authored_lights = 0;          // zone->lights before the fires' own
    std::size_t fire_lights = 0;
    std::shared_ptr<const render::HorizonBuild> land; // null: none
    render::ZoneRenderer::PreparedPtr build;          // null without ZoneInputs::device
    // Made by the tasks: read each after wait().
    std::optional<game::CollisionMesh> collision, visual;
    std::optional<game::AnimatedObjects> animated;
    std::vector<game::ZoneLadder> ladders;
    std::optional<Navigator::Routes> routes;
    std::optional<render::AmbientProbe> probe;
    // The plants. Whoever knows whether the zone is outdoor starts them, on or after `land_ready`.
    // `max_slope`: in place of the rules files' (assets::flora_max_slope).
    void start_flora(const GameDir& game, std::filesystem::path rules_dir, bool outdoor,
                     std::optional<float> max_slope = std::nullopt);
    assets::ZoneFloraTask flora;

    // The tasks read the zone. Until each has been waited for, nothing may change it. Last: their destructors wait.
    core::WorkerPool::Task collision_task, visual_task, animated_task, ladders_task, probe_task;
};

struct ZonePrepareHooks {
    // The server's safe point in world space, which picks between a revamped zone's files (game/revamped_zone.h).
    std::optional<glm::vec3> safe_point;
    // Named emitters a script changed, for a reload of the same zone (ZoneParticles::replacements).
    ZoneParticles::Replacements emitters;
    // Asked between the steps: true ends the load with assets::ZoneLoadCancelled.
    std::function<bool()> cancelled;
    // Called once on the preparing thread, when the zone and `land` are final but for the plants.
    std::function<void(PreparedZone&)> land_ready;
};

// Into `out`, new and made with the same pool. Throws what assets::load_zone throws; `out` is then good for nothing.
// `build` (SceneServices::prepare_zone) may be null without ZoneInputs::device. `game` and `pool` (null: no workers)
// must outlive the result's tasks.
void prepare_zone(PreparedZone& out, const ZoneInputs& inputs, const GameDir& game,
                  render::ZoneRenderer::Prepare build, core::WorkerPool* pool, const ZonePrepareHooks& hooks = {});
std::unique_ptr<PreparedZone> prepare_zone(const ZoneInputs& inputs, const GameDir& game,
                                           render::ZoneRenderer::Prepare build, core::WorkerPool* pool,
                                           const ZonePrepareHooks& hooks = {});

} // namespace hailstone::app
