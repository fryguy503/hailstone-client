#pragma once

#include "app/view_tour.h"
#include "app/zone_viewer.h"
#include "app/viewer_crowd.h"
#include "assets/zone.h"
#include "assets/character.h"
#include "core/asset_folder.h"
#include "core/log.h"
#include "game/collision.h"
#include "game/sky_clock.h"
#include "game/world_state.h"
#include "render/ambient_probe.h"
#include "render/camera.h"
#include "render/renderer_choice.h"

namespace hailstone::app::viewer {

// --crowd: how long the timing waits for the crowd to be dressed before it starts anyway (wall clock).
constexpr double kCrowdDressSeconds = 60.0;
// How far above the camera a crowd place's floor may be (a slope or a step up ahead): its floor is the highest ground
// below this.
constexpr float kCrowdFloorRise = 8.0f;

struct CrowdScene {
    using Clock = std::chrono::steady_clock;
    using Ms = std::chrono::duration<double, std::milli>;

    hailstone::assets::CharacterArchiveCache characters{true}; // the Luclin models on, as the client's
    hailstone::game::WorldState world;
    hailstone::render::AmbientProbe probe; // the zone's baked light for the characters, as the client's
    hailstone::render::ProbeBlend probe_blend;
    std::vector<hailstone::game::LightSource> carried; // --crowd-lights (app::crowd_carried_lights)
    // Until dressed (app::crowd_dressed, or kCrowdDressSeconds), the viewer holds its frame count at 0: --frames,
    // --bench and the timing start once the crowd is drawn as it will be.
    bool dressing = true;
    Clock::time_point dress_start = Clock::now();
    int dress_frames = 0;
};

// The crowd for `zone` in front of `camera`: the races whose models load, the NPCs on the floor (a place without one
// is left out), their heights and actors made as character select makes them (ClientApp::switch_model_player).
template<class Crowd, class Create>
std::unique_ptr<Crowd> make_crowd(const Options& o, const assets::Zone& zone,
                                  const render::FlyCamera& camera, Create create) {
    auto crowd = std::make_unique<Crowd>();
    GameDir game_dir = open_game_dir(o.game_dir, o.classic_dir);
    crowd->actors = create(crowd->characters.library_for_zone(game_dir, o.zone));
    // SetHeights' data as the connection reads it (net/game_connection.cpp): racedata.txt and moddat.ini.
    auto text = [&](std::string_view file) {
        auto bytes = game_dir.read(file);
        return bytes ? std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size()) : std::string();
    };
    const std::string racedata = text("racedata.txt");
    if (racedata.empty()) log::warn("crowd: racedata.txt not found; spawn heights use the defaults");
    game::WorldState& world = crowd->world;
    world.height_tables =
        std::make_shared<const game::HeightTables>(game::parse_height_tables(racedata, text("Resources/moddat.ini")));
    world.old_model_scale = true; // 0xddfba4 stays 1 until an OP_NewZone, as at character select
    world.player_id = 0;          // no player: every spawn is another's
    const auto& ini = game_dir.client_defaults();
    world.luclin_elementals = game::eqclient_ini_bool(ini.get("Defaults", "UseLuclinElementals"), true);

    // A race whose model is missing would be drawn as a human: left out, so each race drawn is its own.
    if constexpr (requires { crowd->actors->poll_models(world.height_tables); })
        crowd->actors->poll_models(world.height_tables);
    const auto inspect = [&](const game::Spawn& spawn) {
        if constexpr (requires { crowd->actors->inspect(spawn); }) return crowd->actors->inspect(spawn);
        else return crowd->actors->choose_model(spawn);
    };
    std::vector<app::CrowdRace> races;
    std::size_t skipped = 0;
    for (const app::CrowdRace& r : app::crowd_races()) {
        game::Spawn probe;
        probe.race = r.race;
        probe.gender = r.gender;
        probe.is_npc = true;
        const auto choice = inspect(probe);
        if (choice.model && !choice.human_fallback) races.push_back(r);
        else ++skipped;
    }

    const auto collision = game::CollisionMesh::build(zone);
    std::size_t no_floor = 0;
    const auto members = app::plan_crowd(o.crowd, glm::vec2(camera.position), camera.yaw, races, o.crowd_lights);
    for (const app::CrowdMember& m : members) {
        const auto floor = collision.ground_below(glm::vec3(m.place, camera.position.z + kCrowdFloorRise));
        if (!floor) {
            ++no_floor;
            continue;
        }
        game::Spawn s = app::crowd_spawn(m, *floor);
        world.set_heights(s);
        world.spawns.emplace(s.id, std::move(s));
    }
    ++world.spawn_set_serial;
    world.make_actors([&inspect](const game::Spawn& s) -> std::optional<game::WorldState::ActorModel> {
        const auto choice = inspect(s);
        return game::WorldState::ActorModel{choice.model && choice.model->find_bone("TUNIC_POINT_TRACK") >= 0,
                                            choice.human_fallback};
    });
    // On the floor once the actor's height fix-up has run: the spawn's z is its feet plus AvatarHeight.
    for (auto& entry : world.spawns) {
        game::Spawn& s = entry.second;
        s.position.z += s.heights.avatar_height;
        s.display_position = s.position;
    }
    crowd->probe = render::AmbientProbe(zone);
    crowd->carried = app::crowd_carried_lights(world); // they stand still: their lights stay where they are
    log::info("crowd: {} NPCs placed of {} ({} places without a floor), {} of {} races skipped (no model)",
              world.spawns.size(), o.crowd, no_floor, skipped, app::crowd_races().size());
    if (o.crowd_lights > 0) log::info("crowd: {} carry a light", crowd->carried.size());
    crowd->dress_start = CrowdScene::Clock::now();
    crowd->dressing = !world.spawns.empty(); // nobody to dress: nothing to wait for
    return crowd;
}

void update_camera(hailstone::render::FlyCamera& cam, hailstone::platform::Window& window, float dt, bool mouse = true,
                   bool keys = true);
hailstone::render::SceneLighting viewer_lighting(const hailstone::assets::Zone& zone, const CrowdScene* crowd,
                                                const hailstone::game::SceneLight& scene, const glm::vec3& eye,
                                                const std::vector<hailstone::game::LightSource>& glows,
                                                const hailstone::render::Daylight& sky, std::size_t budget);
void position_camera(hailstone::render::FlyCamera& camera, const hailstone::assets::Zone& zone, const Options& opts);
bool viewer_sky(const Options& opts, const hailstone::assets::Zone* zone);
hailstone::game::ZoneFogInput viewer_fog_input(const Options& opts, const hailstone::assets::Zone* zone);
hailstone::game::SkyClock viewer_clock(const Options& opts);
hailstone::game::SceneFogFrame viewer_environment(hailstone::game::SceneFog& scene_fog, float sky_hour,
        const Options& opts, const std::unique_ptr<hailstone::assets::Zone>& zone,
        const hailstone::render::FlyCamera& camera, std::uint8_t& camera_region);
hailstone::game::SceneLight viewer_light(const hailstone::game::ZoneFogInput& viewer_fog, float sky_hour,
        const hailstone::assets::Zone& zone, const hailstone::game::SceneFogFrame& fog_frame);

void log_zone_loaded(const assets::Zone& zone, std::chrono::steady_clock::duration time);

// `tour`: --tour's stops, empty without it. Loads opts.zone into `zone`, which outlives what is drawn of it.
int run_scene_viewer(const render::SceneApi& pipeline, Options& opts, std::unique_ptr<assets::Zone>& zone,
                     platform::WindowDesc desc, const std::vector<app::TourStop>& tour);

} // namespace hailstone::app::viewer
