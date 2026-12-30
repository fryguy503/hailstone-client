#pragma once

#include <algorithm>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include "app/ui_demo.h"
#include "game/iso_camera.h"
#include "game/scene_fog.h"
#include "render/fx_geometry.h"
#include "render/scene_lighting.h"
#include "render/scene_options.h"

namespace hailstone::render { class RendererChoice; }

namespace hailstone::app::viewer {

struct Options {
    bool validation = false;
    int frames = 0; // stop after this many frames; 0 runs until closed
    bool soak = false;
    int bench_frames = 0;       // --bench: frames timed once the scene settles, then logged (app/frame_bench.h)
    double bench_settle = -1.0; // --bench-settle: seconds ready before timing (< 0: the viewer 2, the client 10)
    std::string game_dir;
    std::string classic_dir;
    std::string zone;
    int clip_plane = 15;
    std::optional<glm::vec3> position;
    std::optional<float> yaw_deg;
    std::optional<float> pitch_deg;
    std::optional<float> fov_deg; // --fov: degrees across, clamped 45 .. 120 as the client's display.fov
    std::string screenshot; // save this frame's image and exit (with --frames)
    bool screenshot_generated = false; // viewer: the screenshot is frame generation's in-between frame
    std::optional<glm::vec2> fog; // override fog start/end (viewer only)
    std::optional<hailstone::game::ZoneFogInput> zone_fog; // viewer: OP_NewZone's fog values (--zone-fog)
    int sky = 1;                  // viewer sky index (0 = none, indoor)
    float time_hour = 12.0f;      // viewer sky time, hour 1..24
    float sky_timescale = 1.0f; // viewer: the sky's TimeScale (cloud motion)
    int spell_effect = 0;       // viewer: a spellsnew.eff effect to play in front of the camera
    int spell_bolt = 0;         // viewer: a spell whose bolt or comet to throw across the view (modern)
    bool plate_test = false;    // viewer: test name plates over the zone, for tools/probe_test.py (--plate-test)
    bool plate_plain = false;   // ... drawn with no depth test, the comparison's reference (--plate-test-no-depth)
    float plate_ghost = 0.0f;   // ... the alpha of what the scene hides, 0 drops it (--plate-test-ghost A)
    std::optional<std::pair<int, int>> weather; // viewer: OP_Weather {kind, intensity}, settled (--weather)
    float weather_age = -1.0f;     // --weather-age: seconds since it began (default settled, 600)
    float weather_stopped = -1.0f; // --weather-stopped: stopped this many seconds ago
    float moon_phase = -1.0f;   // --moon P: the moon's phase (0 new, 0.5 full); the viewer's default is full
    float blood_moon = -1.0f;   // --blood-moon B: the blood moon 0..1 (viewer default none)
    float aurora = -1.0f;       // --aurora A: the northern lights 0..1 (viewer default none)
    std::vector<hailstone::render::FireSource> fires; // --fire X Y Z H W: flames placed by hand (modern)
    bool no_fire = false;                         // --no-fire: the modern lighting without its flames (timing)
    bool no_grass = false;                        // --no-grass: the viewer without the zone's flora
    bool daylight_fill = false; // --daylight-fill, --classic-*, --round-trunks, --wall-bevels: experimental
    bool classic_ground = false;
    bool classic_canopy = false;
    bool classic_detail = false;
    bool classic_relief = false;
    bool round_trunks = false;
    bool wall_bevels = false;
    bool no_smooth_ground = false;                // --no-smooth-ground: the viewer draws the file's flat ground
    bool no_horizon = false;                      // --no-horizon: no land round the zone (render/horizon.h)
    bool no_land_trees = false;                   // --no-land-trees: the land round the zone without its trees
    bool gpu_timing = false; // --gpu-timing: each pass's mean GPU time over the timed frames (GPU timestamps)
    bool stand = false;           // --stand: the camera at eye height on the highest floor under --pos
    bool no_zone_fog = false; // --no-zone-fog: no fog past the zone's edge (render/zone_fog.h)
    bool no_clouds = false; // --no-clouds: the painted cloud layer, not the volumetric clouds (render/cloud_renderer.h)
    bool sky_march = false; // --sky-march: the atmosphere marched at each pixel (render::SkyFrame::march)
    float tree_detail = 1.0f;                     // --tree-detail PCT: display.tree_detail, as a scale
    float flora_distance = 400.0f;                // --flora-distance: how far the viewer draws the flora
    float grass_density = 100.0f;                 // --grass-density: how thick the lawn is, percent
    std::optional<glm::vec3> flora_push;          // --flora-push: a foot the viewer's flora bends away from
    std::optional<std::string> textures; // --textures DIR: replacement textures (assets/texture_overrides.h)
    bool no_relief = false;              // --no-relief: a pack's height maps not drawn in relief (display.relief)
    bool no_material_maps = false;       // --no-material-maps: a pack's colour without its normal and roughness maps
    bool no_mesh_tangents = false;       // --no-mesh-tangents: the normal maps on the per-pixel frame (assets/mesh_tangents.h)
    int time_type = -1;           // viewer OP_NewZone time_type; -1: 1 with a sky, 0 without
    int vision = 0;               // --vision: 1 infravision, 2 ultravision (the race's innate)
    hailstone::render::VertexLighting lighting = hailstone::render::VertexLighting::Classic;
    hailstone::render::SceneOptions scene; // --msaa, --tonemap, --exposure
    std::string upscaler_name;             // --upscaler as given: an upscaler provider's name loads it
    bool modern = false;              // --lighting modern (render/scene_lighting.h)
    bool tonemap_given = false;
    bool classic_smooth = false;      // --lighting smooth (render::LightingMode::SmoothClassic)
    float view_distance = 2.5f;       // --view-distance (render::modern_view)
    std::optional<hailstone::app::DemoScreen> ui_demo; // show the developer UI demo
    float ui_scale = 0.0f;                        // > 0 overrides the display scale
    int window_width = 1280, window_height = 720;  // the client window (--window-size)
    bool window_size_given = false;
    bool no_audio = false;
    bool no_vsync = false; // present as fast as the GPU draws (frame-time measurements)
    float frame_dt = 0.0f; // > 0: the clock moves this many seconds a frame, not with the wall clock
    glm::vec3 fly{0.0f};   // viewer: the camera moves this many units a second (--fly)
    float pan = 0.0f;      // viewer: the camera turns this many degrees a second to its left (--pan)
    int hold = 0;          // viewer: --fly and --pan wait this many frames (--hold)
    std::string tour;      // viewer: a file of stops, drawn one after the other (--tour, app/view_tour.h)
    int crowd = 0;         // viewer: --crowd N, N NPCs drawn by the client's spawn path (app/viewer_crowd.h); 0 none
    int crowd_lights = 0;  // viewer: --crowd-lights N, the first N of them carry a light; 0 none
    int zone_ahead_ms = -1; // viewer: --zone-ahead MS, the zone loaded as after a zone change (run_scene_viewer)
    int worker_threads = 0; // viewer: --worker-threads N, the frame's workers as display.worker_threads; 0 none
};

// The viewer's --fov: degrees across the width, clamped 45 .. 120 as the client's display.fov, to the camera's fov
// units (512ths of a circle, game::iso_fov_units).
inline float viewer_fov_units(float degrees) { return hailstone::game::iso_fov_units(std::clamp(degrees, 45.0f, 120.0f)); }

// The viewer's --lighting as the client's lighting mode (none, full-bright, counts as classic).
inline hailstone::render::LightingMode lighting_mode(const Options& o) {
    using hailstone::render::LightingMode;
    return o.modern ? LightingMode::Modern : o.classic_smooth ? LightingMode::SmoothClassic : LightingMode::Classic;
}

int run_zone(Options& opts, render::RendererChoice& choice);

} // namespace hailstone::app::viewer
