#include <algorithm>
#include <chrono>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <memory>
#include <numbers>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <system_error>

#include "app/addon_install.h"
#include "app/client_app.h"
#include "app/display_flags.h"
#include "app/frame_bench.h"
#include "app/frame_pace.h"
#include "app/light_tweaks.h"
#include "app/terrain_cache.h"
#include "app/update_install.h"
#include "app/updater.h"
#include "app/viewer_crowd.h"
#include "app/viewer_weather.h"
#include "mq/lua_mq.h"
#include "core/build_info.h"
#include "app/model_batch.h"
#include "app/model_viewer.h"
#include "app/spell_bolts.h"
#include "app/startup_error.h"
#include "app/overlay_warning.h"
#include "app/ui_demo.h"
#include "app/zone_particles.h"
#include "app/portable_effects.h"
#include "app/spell_particles.h"
#include "render/portable_foliage.h"
#include "render/portable_fx.h"
#include "render/portable_horizon.h"
#include "game/spells.h"
#include "assets/ground_refine.h"
#include "assets/mesh_tangents.h"
#include "assets/sky.h"
#include "assets/texture_overrides.h"
#include "assets/zone_flora.h"
#include "assets/zone.h"
#include "audio/audio_system.h"
#include "core/ascii_case.h"
#include "core/asset_folder.h"
#include "core/path_utf8.h"
#include "core/config.h"
#include "core/extensions.h"
#include "core/game_dir.h"
#include "core/log.h"
#include "core/wipe.h"
#include "game/scene_fog.h"
#include "game/light_list.h"
#include "game/option_commands.h"
#include "game/scene_light.h"
#include "render/actor_renderer.h"
#include "render/ambient_probe.h"
#include "render/cover_map.h"
#include "render/fire_renderer.h"
#include "render/spell_fx_renderer.h"
#include "render/point_shadow_pass.h"
#include "render/flora_renderer.h"
#include "render/scene_lighting.h"
#include "render/ambient_probe.h"
#include "game/view_distance.h"
#include "core/old_ui_settings.h"
#include "platform/crash_log.h"
#include "app/window_icon.h"
#include "platform/message_box.h"
#include "platform/paths.h"
#include "platform/shared_library.h"
#include "platform/process.h"
#include "platform/window.h"
#include "game/sky_clock.h"
#include "render/camera.h"
#include "core/file_writer.h"
#include "core/png_write.h"
#include "render/portable_zone.h"
#include "render/portable_actors.h"
#include "render/portable_sky.h"
#include "render/portable_weather.h"
#include "render/renderer_choice.h"
#include "render/debug_labels.h"
#include "render/vk_context.h"
#include "render/sky_renderer.h"
#include "render/zone_renderer.h"
#include "render/particle_renderer.h"
#include "render/atmosphere.h"
#include "render/weather_renderer.h"
#include "app/nameplate_layer.h"
#include "app/plate_test.h"
#include "game/collision.h"
#include "game/zone_names.h"
#include "game/sky_colours.h"
#include "game/particles.h"
#include "assets/spell_effects.h"
#include "core/ini_file.h"
#include "ui/imgui_layer.h"
#include "ui/item_windows.h"
#include "ui/ui_textures.h"

namespace {

struct Options {
    std::string renderer;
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
    bool no_smooth_ground = false;                // --no-smooth-ground: the viewer draws the file's flat ground
    bool no_horizon = false;                      // --no-horizon: no land round the zone (render/horizon.h)
    bool no_land_trees = false;                   // --no-land-trees: the land round the zone without its trees
    bool gpu_timing = false; // --gpu-timing: each pass's mean GPU time over the timed frames (VkContext::gpu_mark)
    bool stand = false;           // --stand: the camera at eye height on the highest floor under --pos
    bool no_zone_fog = false; // --no-zone-fog: no fog past the zone's edge (render/zone_fog.h)
    bool no_clouds = false; // --no-clouds: the painted cloud layer, not the volumetric clouds (render/cloud_renderer.h)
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
    std::optional<std::pair<int, int>> window_position; // --window-rect
    bool start_minimized = false;                       // --minimized
    std::vector<std::pair<std::string, std::string>> client_display; // the display flags as the client takes them
    std::string user, password, character;        // client auto-login (testing)
    hailstone::app::LoginLaunch login_launch;
    std::string host;                              // --host for the auto-login
    std::string server;                            // --server: a saved server (servers/<id>), by id or name
    std::string account;                           // --account: a saved account of that server
    bool box_child = false;                        // --box-child: a box set's other window (app/updater.h)
    bool no_enter = false;                         // --no-enter: with --account, stay at character select
    int port = 0;
    float auto_walk = 0.0f, camera_distance = 0.0f;
    std::string watch;
    bool auto_target = false;
    bool pick_test = false;
    int auto_cast = 0;
    bool auto_scribe = false;
    int show_items = 0;
    bool show_stats = false;
    std::string move_test;
    std::optional<int> max_fps; // --max-fps; 0 given lifts display.max_fps for the run
    int load_stall_ms = 0;
    int auto_door = 0;
    float watch_turn = 0.0f;
    std::string auto_commands;
    std::string auto_keys;
    std::string input_script;
    std::string abilities_test;
    int melee_test = 0;
    bool auto_accept_invite = false;
    bool no_audio = false;
    bool no_vsync = false; // present as fast as the GPU draws (frame-time measurements)
    float frame_dt = 0.0f; // > 0: the clock moves this many seconds a frame, not with the wall clock
    glm::vec3 fly{0.0f};   // viewer: the camera moves this many units a second (--fly)
    float pan = 0.0f;      // viewer: the camera turns this many degrees a second to its left (--pan)
    int crowd = 0;         // viewer: --crowd N, N NPCs drawn by the client's spawn path (app/viewer_crowd.h); 0 none
    int crowd_lights = 0;  // viewer: --crowd-lights N, the first N of them carry a light; 0 none
    hailstone::app::ModelViewerOptions model; // --model viewer; active when model.codes is not empty
    hailstone::app::ModelBatchOptions batch;  // --model-batch; active when batch.jobs is not empty
};

// The viewer's --lighting as the client's lighting mode (none, full-bright, counts as classic).
hailstone::render::LightingMode lighting_mode(const Options& o) {
    using hailstone::render::LightingMode;
    return o.modern ? LightingMode::Modern : o.classic_smooth ? LightingMode::SmoothClassic : LightingMode::Classic;
}

void usage() {
    std::printf(
        "usage: hailstone [options]\n"
        "Without --zone or --ui-demo, runs the client: log in, pick a server and a character, play.\n"
        "  --game-dir DIR     EverQuest installation, RoF2 or live (default: $EQ_GAME_DIR; the client:\n"
        "                     else the folder chosen in its asset-folder picker, hailstone.ini assets.path)\n"
        "  --classic-dir DIR  another install (EverQuest Legends) for the classic zones a live one lacks\n"
        "                     (the client: else hailstone.ini assets.classic)\n"
        "  --user U --password P --character C\n"
        "                     log in and enter the world without clicks (testing: the password shows in\n"
        "                     the process list to anyone on this computer; use a test account's)\n"
        "  --ticket T        authenticate once with a launcher ticket (also: patchme /ticket:T)\n"
        "  --ticket-env VAR  read the ticket from environment variable VAR (then removed from the\n"
        "                     environment) instead of arguments. The server: --server, --host/--port,\n"
        "                     or the eqhost.txt of the --game-dir / $EQ_GAME_DIR folder; never the\n"
        "                     remembered asset folder's\n"
        "  --world NAME|ID   play this exact world after login; without it a ticket stops at server\n"
        "                     select. --character (also: /name:C) optionally enters a character\n"
        "  --host H --port P  the login server for --user (default: the dev server; never the\n"
        "                     remembered one), as a transient server that is not saved\n"
        "  --server S         pick the saved server S (its id, the servers/<id> folder, or its name) on\n"
        "                     the login screen; with --user, log in to it with its asset overrides\n"
        "  --account A        log in to the saved server (--server, else the last used) with its saved\n"
        "                     account A and A's password from the system keyring, play the world played\n"
        "                     last there and enter A's character (or --character); the login screen's\n"
        "                     Log in box starts its other windows so, with --box-child (no updater\n"
        "                     or add-on downloads in those: the first window updates)\n"
        "  --no-enter         with --account, stop at character select (enter no character)\n"
        "  --auto-target      after zoning in, target and consider the nearest NPC (testing)\n"
        "  --pick-test        after zoning in, turn to the NPCs nearby and pick at the screen centre\n"
        "                     (logging which are hit and whether a wall is in the way), left click the\n"
        "                     first one hit, then turn to the nearest door in sight and click it (testing)\n"
        "  --abilities-test S put skills S (ids, comma-separated) on hot bar 1, open the hot bar, Actions and\n"
        "                     key windows, approach the target and press the hot buttons in turn (testing)\n"
        "  --auto-cast N      after zoning in, cast spell gem N, or with -1 open the spell book; with\n"
        "                     --screenshot and no --frames, save the screen during it and quit (testing)\n"
        "  --auto-scribe      before --auto-cast: sit, take the first spell scroll from the bags, scribe it,\n"
        "                     memorize it into gem 1 and wait for the gem (testing)\n"
        "  --watch door[:N]   point the camera at door N (default: the --auto-door door); --watch-turn D\n"
        "                     views it from D degrees around its heading (testing)\n"
        "  --auto-door N      after zoning in, walk to the nearest door and click it (2: hinged doors\n"
        "                     only; 3: also walk into it closed, then through it open; 4: drop an\n"
        "                     item on the ground and pick it up again; testing)\n"
        "  --auto-commands L  after zoning in, type the chat lines L (';'-separated), one every 3 s (testing)\n"
        "  --auto-keys L      after zoning in, press and release the key commands L (names, ','-separated,\n"
        "                     e.g. TOGGLETARGET,TARGETNPC,DUCK), one every 2 s; UI:<window>:<child> clicks a stock\n"
        "                     window's child (UI:<window>:<child>:<button> with another button, e.g. rightup),\n"
        "                     LIST:<window>:<list>:<row>[:<column>] a list row (DLIST:<window>:<list>:<row> a double\n"
        "                     click), COMBO:<window>:<child>:<index> picks a choice, TEXT:<window>:<edit>:<text> types\n"
        "                     into an edit box, RCLICK right-clicks the target, HOTBTN:<window>:<button> a hot bar\n"
        "                     button, INSPECT:<slot>[:<bag index>]\n"
        "                     (PREVIEW:<slot>[:<bag index>] the same with Alt: the item preview)\n"
        "                     right-clicks a possessions slot, CORPSE[:<name>] targets the nearest corpse (whose\n"
        "                     name starts with <name>), LOOT loots the target, OBJECT[:<name>] clicks the nearest\n"
        "                     ground object, PICK:<slot>[:<bag index>[:<keys>]] left-clicks a possessions slot\n"
        "                     (keys s Shift, c Ctrl; RPICK the same with the right button, a Alt),\n"
        "                     WORLDSLOT:<n> a world container's slot, WORLDCOMBINE its Combine, GIVE drops the\n"
        "                     cursor's item or coin on the target (testing)\n"
        "  --input-script S   after zoning in, play made-up input: ';'-separated \"<seconds> <step>\" (pad <button>,\n"
        "                     axis <stick> <value>, key <name>, text <text>, click <x> <y>, wheel <x> <y> <n>,\n"
        "                     shot <file>, state, close, droplink; app/input_script.h; a virtual pad is attached; testing)\n"
        "  --window-size WxH  the window's size in pixels (default: the client's window as it last closed, else\n"
        "                     1280x720; a --window-size run does not save its window)\n"
        "  --window-rect X,Y,W,H  the window's place and size; not saved either\n"
        "  --minimized        start the window minimized\n"
        "  --background-fps N display.background_fps for this run (-1: draw nothing while another window has the\n"
        "                     focus)\n"
        "  --auto-accept      accept group invitations (testing)\n"
        "  --max-fps N|auto   cap the frame rate (the original's MaxFPS; movement physics runs per frame); auto: just\n"
        "                     under the display's refresh rate; 0: no cap, whatever display.max_fps says (this run)\n"
        "  --load-stall MS    sleep MS milliseconds after loading each zone, as a slow disk would (testing)\n"
        "  --move-test T      after zoning in, drive and log the movement: speed, jump,\n"
        "                     fall:H (lift H units and drop) or swim (testing)\n"
        "  --stats            open the developer character / stats window\n"
        "  --show-items N     after zoning in: 1 open the inventory and bags, 2 pick up the first\n"
        "                     general item, 4 request the primary weapon's item info (bits; testing)\n"
        "  --watch NAME       point the camera at the nearest spawn whose name contains NAME, from\n"
        "                     --camera-distance (default 15) on the player's side (testing)\n"
        "  --zone NAME        zone viewer: fly through a zone (classic or EQG), e.g. qeynos2\n"
        "  --pos X Y Z        start position in EQ world coordinates\n"
        "  --look YAW PITCH   camera direction in degrees (yaw 0 = +X, 90 = +Y)\n"
        "  --clip-plane N     view distance setting 0..20 (default 15)\n"
        "  --screenshot FILE  save the last frame as PNG, or JPEG for a FILE ending in .jpg (use with --frames); a\n"
        "                     relative FILE goes to screenshots/\n"
        "  --fog START END    override fog distances (default: the client's no-server fallback)\n"
        "  --zone-fog ZTYPE R G B FOGMIN FOGMAX DENSITY MINCLIP MAXCLIP\n"
        "                     viewer: OP_NewZone's fog (ztype 0: fog off; colour bytes; the first fog clips)\n"
        "  --sky N            viewer sky from sky.s3d: 0 none (indoor), 1..17 (default 1)\n"
        "  --vision KIND      viewer: see as a race with infra (infravision) or ultra (ultravision)\n"
        "  --time HH          viewer time of day, hour 1..24 (default 12; fractions allowed)\n"
        "  --plate-test       viewer, with --frames 8 or more: test name plates over the zone, their boxes in the log\n"
        "                     (--plate-test-no-depth: with no depth test; --plate-test-ghost A: the alpha of what\n"
        "                     the scene hides); tools/probe_test.py compares the two\n"
        "  --spell-bolt ID    viewer, modern lighting: throw spell ID's bolt or comet (app/spell_bolts.h)\n"
        "                     across the view every 2.5 s\n"
        "  --spell-effect N   viewer: play spellsnew.eff effect N's cast and impact stages 25 units in\n"
        "                     front of the camera every 4 s (saved particle density and opacity)\n"
        "  --sky-timescale S  viewer: the procedural sky's TimeScale property (cloud motion; default 1)\n"
        "  --time-type N      viewer zone time type: 1, 2, 5 outdoor, 4 half lit, else dark (default 1 with a\n"
        "                     sky, 0 without)\n"
        "  --lighting MODE    classic (the original's vertex lighting, default), smooth (the classic, per pixel),\n"
        "                     modern (docs/graphics.md) or none (full-bright; the viewer only)\n"
        "                     The client takes --lighting, --msaa, --smaa, --tonemap, --exposure, --shadows,\n"
        "                     --light-shadows, --no-ao, --ao-half, --no-ao-half, --depth-prepass, --no-shadow-keep,\n"
        "                     --zone-light, --actor-lamps, --no-relief, --bloom, --render-scale,\n"
        "                     --sharpness, --upscaler,\n"
        "                     --frame-gen and --view-distance over its saved settings for that run, unsaved (display.*; a change\n"
        "                     in the Options window takes over and is saved); their defaults are the viewer's\n"
        "  --msaa N           samples per pixel (1, 2, 4, 8; default 4)\n"
        "  --smaa [PRESET]    SMAA 1x on the final picture: low, medium, high (the default) or ultra, or off;\n"
        "                     only with --msaa 1 and no temporal upscaler (render/smaa.h)\n"
        "  --tonemap NAME     none, agx, aces or soft (default: agx with --lighting modern, soft with smooth,\n"
        "                     else none)\n"
        "  --exposure EV      scene exposure in stops (default 0)\n"
        "  --shadows N        shadow map size per cascade (0 off; default 2048), with --lighting modern\n"
        "  --light-shadows N  how many lights cast shadows (0 off; default 8, at most 8), modern\n"
        "  --no-ao            no screen-space ambient occlusion (--lighting modern)\n"
        "  --ao-half          work out the ambient occlusion at half size (the default; --lighting modern)\n"
        "  --no-ao-half       work out the ambient occlusion at full size: sharper, slower (--lighting modern)\n"
        "  --ao-mip-bias N    viewer: an AO sample 2^N pixels or more from its pixel reads the depth mips\n"
        "                     (default 5; 16 or more: none, every sample reads the full-size depth)\n"
        "  --ao-mip-levels N  viewer: the highest depth mip level an AO sample may read (default: all, 2; 0: none)\n"
        "  --ao-reference     viewer: the AO takes every turn of its 4 x 4 pattern at every pixel, from the\n"
        "                     full-size depth (slow; the picture the pattern and its filter approximate)\n"
        "  --ao-term          viewer: the picture is the filtered AO term alone, white where nothing occludes\n"
        "                     (an 8-bit screenshot holds 255 x the term); not with a temporal upscaler\n"
        "  --depth-prepass    draw the opaque geometry depth-only first, then colour it (--lighting modern)\n"
        "  --no-shadow-keep   draw every sun cascade every frame (default: the far ones every few frames)\n"
        "  --zone-light RATE  the zone's light in a pass of its own: off (default), 1x1, 2x1 or 2x2 pixels a shade\n"
        "                     (--lighting modern, --depth-prepass, --msaa 1; render/zone_light_pass.h)\n"
        "  --actor-lamps MODE Character Lamp Light: exact (every zone lamp at every pixel; the viewer's\n"
        "                     default) or fast (the far lamps without a shadow once per character; the\n"
        "                     game's default; --lighting modern; render/actor_lamps.h)\n"
        "  --no-relief        a texture pack's height maps not drawn in relief (--lighting modern)\n"
        "  --gpu-timing       viewer, with --frames: log each pass's mean GPU time over the timed frames\n"
        "  --bloom N          bloom strength 0..1 (--lighting modern; default 0.5)\n"
        "  --render-scale P   draw the 3D view at P percent of its size (33..100) and upscale it (--upscaler)\n"
        "  --sharpness N      FSR 1's sharpening below a render scale of 100, 0..1 (default 0.5)\n"
        "  --upscaler NAME    fsr1 (spatial, below a render scale of 100), taa (temporal, MSAA off), fsr3 (AMD FSR 3.1)\n"
        "                     or an upscaler provider's name (an add-on in upscalers/<name>/)\n"
        "  --frame-gen        generate a frame between each two (needs --upscaler taa or fsr3; vsync on)\n"
        "  --screenshot-generated  with frame generation: --screenshot FILE saves the last in-between frame,\n"
        "                     and the real frame after it as FILE_real (the viewer: the one before as FILE_prev;\n"
        "                     the client: every screenshot, the input script's too)\n"
        "  --fire X Y Z H W   viewer: a flame H high and W wide standing at X Y Z (modern; repeatable)\n"
        "  --no-fire          viewer: no flames at all in the modern lighting (to time them)\n"
        "  --no-grass         viewer: no flora (radial flora, and Hailstone's zone flora: flora/<zone>.txt); the\n"
        "                     viewer draws flora with --lighting modern only\n"
        "  --no-smooth-ground viewer: draw the zone's ground as the file's flat triangles (display.smooth_ground off)\n"
        "  --flora-distance U viewer: draw the flora U units round the camera (400 .. 1200; default 400)\n"
        "  --grass-density P  viewer: the lawn's thickness in percent (25 .. 300; default 100)\n"
        "  --flora-push X Y Z viewer: the flora bends away from a foot standing there, as from a spawn (testing)\n"
        "  --moon P           the moon's phase, 0 new .. 0.5 full .. 1 (--lighting modern; client: instead of the calendar)\n"
        "  --blood-moon B     the blood moon, 0 none .. 1 (--lighting modern; client: instead of the calendar)\n"
        "  --aurora A         the northern lights by night, 0 none .. 1 (--lighting modern; client: instead of the\n"
        "                     calendar)\n"
        "  --textures DIR     viewer: replacement textures from DIR (a pack under textures/, or a path), or off\n"
        "                     (default: display.texture_folder)\n"
        "  --no-material-maps viewer: a texture pack's colour only, without its normal and roughness maps\n"
        "  --no-mesh-tangents viewer: normal maps on the per-pixel frame, not the meshes' tangents (to compare)\n"
        "  --weather W N      viewer: rain or snow at intensity N (1..10), already soaked in or lying\n"
        "  --weather-age S    viewer: S seconds after --weather began (its transition; default 600, settled)\n"
        "  --weather-stopped S  viewer: --weather stopped S seconds ago (the clearing)\n"
        "  --no-grade         viewer: no colour grade (--lighting modern; display.color_grade)\n"
        "  --no-dither        viewer: no dither in the final image (its pattern moves from frame to frame; for\n"
        "                     screenshots compared exactly)\n"
        "  --no-horizon       viewer: no land round the zone (--lighting modern; display.horizon_hills)\n"
        "  --no-land-trees    viewer: the land round the zone without its trees\n"
        "  --stand            viewer: the camera at eye height on the highest floor under --pos's x y\n"
        "                     (no higher than its z)\n"
        "  --no-clouds        viewer: the painted clouds, not the volumetric ones (--lighting modern;\n"
        "                     display.volumetric_clouds)\n"
        "  --no-zone-fog      viewer: no fog bank past the zone's edge (--lighting modern; display.zone_fog)\n"
        "  --tree-detail PCT  viewer: replacement models' levels of detail reach PCT %% as far (display.tree_detail)\n"
        "  --view-distance X  with --lighting modern: draw X times further than the original, into haze (2.5)\n"
        "  --model A,B,...    model viewer: classic character models by code (HUM) or race (r:RACE[:GENDER]);\n"
        "                     --anim CODE (default P01), --anim-time T, --size S, --heading H (0..512),\n"
        "                     --upper-anim CODE (played by the upper body's bone group over --anim),\n"
        "                     --model-at X Y Z (with --zone: the first model's origin in the zone);\n"
        "                     --orbit D: the camera circles the first model at D degrees a second (with\n"
        "                     --frame-dt and --frame-gen, a still character against a turning world);\n"
        "                     --spin D: the models turn on the spot at D degrees a second;\n"
        "                     appearance per model as CODE/key=value/..., or for all with --dress key=value/...:\n"
        "                     tex (NPC body texture), helm, face, hair, beard, armor (slots 1-6), head chest\n"
        "                     arms wrists"
        " hands legs feet, tint (RRGGBB, all armour), pri, sec (item numbers IT<n>),\n"
        "                     haircolor, beardcolor, eyes, heritage, tattoo, details, showhelm (0/1),\n"
        "                     npctint (npct.ini index), class, hf (hero's forge set: slot s gets N + s),\n"
        "                     hf0..hf6 (one slot's hero's forge id);\n"
        "                     --new-models: use the player models enabled in Hailstone;\n"
        "                     --ride: the models in pairs (mount,rider,...), each rider seated on its mount's\n"
        "                     dag 0xe; size=S in a model's look gives it its own spawn size;\n"
        "                     --spell-effect N [--spell-stage S]: replay spellsnew.eff effect N's stage S\n"
        "                     (0 cast, 2 impact) on every model every 3 s, on their spell points, at full\n"
        "                     density and opacity; --spell-id N plays it as EQ spell N (an M2 pack's\n"
        "                     [spell N] looks)\n"
        "  --model-batch FILE pictures of an extension's looks: each job of FILE (m2races --images writes\n"
        "                     race-images/jobs.txt, m2items item-images/, m2spells spell-images/: a spell\n"
        "                     look as a WebM video of its cast, missile and landing, and a still) drawn\n"
        "                     alone, the camera fitted to it, saved as a JPEG beside FILE with the job's\n"
        "                     comment;\n"
        "                     pictures already there are kept (--batch-redo draws them again);\n"
        "                     --batch-size PX (512), --heading H, --batch-fps N (a spell look's video's\n"
        "                     frames a second, 10); without --textures, the pack whose\n"
        "                     m2/race-images/, item-images/ or spell-images/ FILE is in; --batch-part K/N:\n"
        "                     the K-th of N shares of FILE, to run N at once (one CPU core each)\n"
        "  --ui-demo SCREEN   developer UI demo: login, servers, chars, nochars, loading, game, items,\n"
        "                     client-chat, client-chat-expanded, hotbar-manager, unit-frames,\n"
        "                     buff-song-manager, buff-song-presets, buff-song-positions, buff-song-overlay,\n"
        "                     or buff-song-hud\n"
        "  --ui-scale S       UI scale (default: the display's content scale)\n"
        "  --no-audio         never open an audio device (sound settings: audio.* in hailstone.ini)\n"
        "  --validation       enable Vulkan validation or the Direct3D 12 debug layer\n"
        "  --frames N         exit after N frames; the log then gives the mean frame time\n"
        "  --soak             client: log frame times and memory every minute of play without camping\n"
        "  --bench N          once the zone has settled, time N frames, log one \"bench:\" line (frame time\n"
        "                     percentiles, hitches, memory) and quit; viewer and client (tools/perf_track.py)\n"
        "  --bench-settle S   seconds the zone must be ready before --bench times (viewer 2, client 10)\n"
        "  --renderer NAME   vulkan (default), dx12 or opengl\n"
        "  --no-vsync         present without waiting for the display (measuring frame times; the client: for\n"
        "                     this run, display.vsync off)\n"
        "  --frame-dt S       the viewer's clock moves S seconds each frame, not with the wall clock (screenshots\n"
        "                     that match from run to run: the wind, water and sky at the same moment)\n"
        "  --record DIR       model viewer: save each frame as DIR/frame_00000.png ... (--record-every N: every\n"
        "                     Nth; --record-width W: frames wider shrunk by a whole factor to fit, quicker to\n"
        "                     save); with --frame-dt and --frames, a clip to make a video of (ffmpeg)\n"
        "  --fly X Y Z        viewer: the camera flies X Y Z units a second (with --frame-dt, frame N of one run\n"
        "                     and N+1 of another are two frames of the flight: flicker in motion)\n"
        "  --pan D            viewer: the camera turns D degrees a second (positive to the left; with --frame-dt,\n"
        "                     the sky's clouds carried over from frame to frame as the view turns)\n"
        "  --crowd N          viewer, --lighting modern: N NPCs (at most 1000) in rows in front of the camera, drawn\n"
        "                     as the client draws its spawns (animation, shadows); --frames and --bench count\n"
        "                     from when they are dressed, and the log gives their CPU time (\"crowd cpu:\")\n"
        "  --crowd-lights N   viewer, with --crowd: its first N NPCs (the nearest rows) carry a light, the carried\n"
        "                     light types 1 to 15 in turn, lit as the client lights other carriers' lights\n"
        "  --verbose          debug logging\n"
        "viewer controls: hold right mouse to look, WASD move, Space/Ctrl up/down, Shift faster, Esc quit\n");
}

Options parse_args(int argc, char** argv) {
    Options o;
    if (const char* env = std::getenv("EQ_GAME_DIR")) o.game_dir = env;
    std::vector<std::string_view> arguments;
    for (int i = 1; i < argc; ++i) arguments.emplace_back(argv[i]);
    std::vector<std::string> unknown; // logged after the loop: a ticket later in the line hides their values
    for (int i = 1; i < argc; ++i) {
        std::size_t launch_at = static_cast<std::size_t>(i - 1);
        if (hailstone::app::consume_login_launch_arg(o.login_launch, arguments, launch_at,
                                                    hailstone::platform::take_environment_variable)) {
            i = static_cast<int>(launch_at) + 1;
            continue;
        }
        const int flag_at = i;
        auto arg = [&](const char* name) { return std::strcmp(argv[i], name) == 0; };
        auto need = [&](int n) {
            if (i + n >= argc) throw std::runtime_error(std::string(argv[i]) + " needs " + std::to_string(n) + " value(s)");
        };
        bool matched = true;
        if (arg("--validation")) {
            o.validation = true;
        } else if (arg("--frames")) {
            need(1);
            o.frames = std::atoi(argv[++i]);
        } else if (arg("--soak")) {
            o.soak = true;
        } else if (arg("--bench")) {
            need(1);
            o.bench_frames = std::max(0, std::atoi(argv[++i]));
        } else if (arg("--bench-settle")) {
            need(1);
            o.bench_settle = std::max(0.0, std::atof(argv[++i]));
        } else if (arg("--game-dir")) {
            need(1);
            o.game_dir = argv[++i];
        } else if (arg("--classic-dir")) {
            need(1);
            o.classic_dir = argv[++i];
        } else if (arg("--zone")) {
            need(1);
            o.zone = argv[++i];
        } else if (arg("--clip-plane")) {
            need(1);
            o.clip_plane = std::atoi(argv[++i]);
        } else if (arg("--pos")) {
            need(3);
            float x = std::strtof(argv[i + 1], nullptr), y = std::strtof(argv[i + 2], nullptr),
                  z = std::strtof(argv[i + 3], nullptr);
            o.position = glm::vec3(x, y, z);
            i += 3;
        } else if (arg("--look")) {
            need(2);
            o.yaw_deg = std::strtof(argv[i + 1], nullptr);
            o.pitch_deg = std::strtof(argv[i + 2], nullptr);
            i += 2;
        } else if (arg("--screenshot")) {
            need(1);
            o.screenshot = hailstone::platform::screenshot_path(argv[++i]).string();
        } else if (arg("--fog")) {
            need(2);
            o.fog = glm::vec2(std::strtof(argv[i + 1], nullptr), std::strtof(argv[i + 2], nullptr));
            i += 2;
        } else if (arg("--zone-fog")) {
            need(9);
            hailstone::game::ZoneFogInput z;
            z.fog_enabled = std::atoi(argv[i + 1]) != 0;
            z.fog_color = glm::vec3(std::strtof(argv[i + 2], nullptr), std::strtof(argv[i + 3], nullptr),
                                    std::strtof(argv[i + 4], nullptr)) / 255.0f;
            z.fog_minclip = std::strtof(argv[i + 5], nullptr);
            z.fog_maxclip = std::strtof(argv[i + 6], nullptr);
            z.fog_density = std::strtof(argv[i + 7], nullptr);
            z.minclip = std::strtof(argv[i + 8], nullptr);
            z.maxclip = std::strtof(argv[i + 9], nullptr);
            o.zone_fog = z;
            i += 9;
        } else if (arg("--sky")) {
            need(1);
            o.sky = std::atoi(argv[++i]);
        } else if (arg("--vision")) {
            need(1);
            std::string_view v = argv[++i];
            o.vision = v == "infra" ? 1 : v == "ultra" ? 2 : 0;
        } else if (arg("--time")) {
            need(1);
            o.time_hour = std::strtof(argv[++i], nullptr);
        } else if (arg("--spell-effect")) {
            need(1);
            o.spell_effect = std::atoi(argv[++i]);
        } else if (arg("--plate-test")) {
            o.plate_test = true;
        } else if (arg("--plate-test-ghost")) {
            need(1);
            o.plate_test = true;
            o.plate_ghost = std::strtof(argv[++i], nullptr);
        } else if (arg("--plate-test-no-depth")) {
            o.plate_test = o.plate_plain = true;
        } else if (arg("--spell-bolt")) {
            need(1);
            o.spell_bolt = std::atoi(argv[++i]);
        } else if (arg("--sky-timescale")) {
            need(1);
            o.sky_timescale = std::strtof(argv[++i], nullptr);
        } else if (arg("--time-type")) {
            need(1);
            o.time_type = std::atoi(argv[++i]);
        } else if (arg("--lighting")) {
            need(1);
            std::string m = argv[++i];
            using hailstone::render::VertexLighting;
            o.lighting = m == "none" ? VertexLighting::None : VertexLighting::Classic;
            o.modern = m == "modern";
            o.classic_smooth = m == "smooth";
        } else if (arg("--msaa")) {
            need(1);
            o.scene.msaa = static_cast<std::uint32_t>(std::clamp(std::atoi(argv[++i]), 1, static_cast<int>(hailstone::render::kMaxMsaa)));
        } else if (arg("--smaa")) {
            // A preset may follow (render/smaa.h parse_smaa_preset); without one the default.
            o.scene.smaa = hailstone::render::kDefaultSmaaPreset;
            if (i + 1 < argc)
                if (const auto preset = hailstone::render::parse_smaa_preset(argv[i + 1])) {
                    o.scene.smaa = *preset;
                    ++i;
                }
        } else if (arg("--tonemap")) {
            need(1);
            o.scene.tonemap = hailstone::render::parse_tonemap(argv[++i]);
            o.tonemap_given = true;
        } else if (arg("--view-distance")) {
            need(1);
            o.view_distance = std::strtof(argv[++i], nullptr);
        } else if (arg("--no-grass")) {
            o.no_grass = true;
        } else if (arg("--no-smooth-ground")) {
            o.no_smooth_ground = true;
        } else if (arg("--flora-push")) {
            need(3);
            o.flora_push = glm::vec3(std::strtof(argv[i + 1], nullptr), std::strtof(argv[i + 2], nullptr),
                                     std::strtof(argv[i + 3], nullptr));
            i += 3;
        } else if (arg("--flora-distance")) {
            need(1);
            o.flora_distance = std::strtof(argv[++i], nullptr);
        } else if (arg("--grass-density")) {
            need(1);
            o.grass_density = std::strtof(argv[++i], nullptr);
        } else if (arg("--no-ao")) {
            o.scene.ambient_occlusion = false;
        } else if (arg("--ao-half")) {
            o.scene.ao_half = true;
        } else if (arg("--no-ao-half")) {
            o.scene.ao_half = false;
        } else if (arg("--no-relief")) {
            o.no_relief = true;
        } else if (arg("--gpu-timing")) {
            o.gpu_timing = true;
        } else if (arg("--depth-prepass")) {
            o.scene.depth_prepass = true;
        } else if (arg("--no-shadow-keep")) {
            o.scene.shadow_keep = false;
        } else if (arg("--weather-age")) {
            need(1);
            o.weather_age = std::strtof(argv[++i], nullptr);
        } else if (arg("--weather-stopped")) {
            need(1);
            o.weather_stopped = std::strtof(argv[++i], nullptr);
        } else if (arg("--no-grade")) {
            o.scene.color_grade = false;
        } else if (arg("--no-dither")) {
            o.scene.dither = false;
        } else if (arg("--no-horizon")) {
            o.no_horizon = true;
        } else if (arg("--no-land-trees")) {
            o.no_land_trees = true;
        } else if (arg("--stand")) {
            o.stand = true;
        } else if (arg("--no-clouds")) {
            o.no_clouds = true;
        } else if (arg("--no-zone-fog")) {
            o.no_zone_fog = true;
        } else if (arg("--tree-detail")) {
            need(1);
            o.tree_detail = std::strtof(argv[++i], nullptr) / 100.0f;
        } else if (arg("--weather")) {
            need(2);
            std::string kind = argv[++i];
            o.weather = std::pair(kind == "snow" ? 1 : 0, std::atoi(argv[++i]));
        } else if (arg("--textures")) {
            need(1);
            o.textures = argv[++i];
        } else if (arg("--no-material-maps")) {
            o.no_material_maps = true;
        } else if (arg("--no-mesh-tangents")) {
            o.no_mesh_tangents = true;
        } else if (arg("--no-fire")) {
            o.no_fire = true;
        } else if (arg("--fire")) {
            need(5);
            hailstone::render::FireSource f;
            f.base = glm::vec3(std::strtof(argv[i + 1], nullptr), std::strtof(argv[i + 2], nullptr),
                               std::strtof(argv[i + 3], nullptr));
            f.height = std::strtof(argv[i + 4], nullptr);
            f.width = std::strtof(argv[i + 5], nullptr);
            f.seed = static_cast<float>(o.fires.size()) * 1.37f;
            o.fires.push_back(f);
            i += 5;
        } else if (arg("--moon")) {
            need(1);
            o.moon_phase = std::clamp(std::strtof(argv[++i], nullptr), 0.0f, 1.0f);
        } else if (arg("--blood-moon")) {
            need(1);
            o.blood_moon = std::clamp(std::strtof(argv[++i], nullptr), 0.0f, 1.0f);
        } else if (arg("--aurora")) {
            need(1);
            o.aurora = std::clamp(std::strtof(argv[++i], nullptr), 0.0f, 1.0f);
        } else if (arg("--bloom")) {
            need(1);
            o.scene.bloom = std::clamp(std::strtof(argv[++i], nullptr), 0.0f, 1.0f);
        } else if (arg("--render-scale")) {
            need(1);
            o.scene.render_scale =
                static_cast<float>(std::clamp(std::atoi(argv[++i]), hailstone::render::kMinRenderScalePercent, 100)) / 100.0f;
        } else if (arg("--frame-gen")) {
            o.scene.frame_gen = true;
        } else if (arg("--screenshot-generated")) {
            o.screenshot_generated = true;
        } else if (arg("--upscaler")) {
            need(1);
            o.upscaler_name = argv[++i];
            o.scene.upscaler = hailstone::render::upscaler_from_setting(o.upscaler_name);
        } else if (arg("--sharpness")) {
            need(1);
            o.scene.sharpness = std::clamp(std::strtof(argv[++i], nullptr), 0.0f, 1.0f);
        } else if (arg("--shadows")) {
            need(1);
            o.scene.shadow_size = static_cast<std::uint32_t>(std::max(0, std::atoi(argv[++i])));
        } else if (arg("--light-shadows")) {
            need(1);
            o.scene.light_shadows = static_cast<std::uint32_t>(std::clamp(std::atoi(argv[++i]), 0, 8));
        } else if (arg("--exposure")) {
            need(1);
            o.scene.exposure = std::strtof(argv[++i], nullptr);
        } else {
            matched = false;
        }
        // Two chains, not one: MSVC counts each else-if as a nested block and stops at 128
        // (C1061, "blocks nested too deeply"). Add new flags to the shorter one.
        if (!matched) {
            matched = true;
            if (arg("--zone-light")) {
                need(1);
                const auto rate = hailstone::render::parse_zone_light_rate(argv[++i]);
                if (!rate) throw std::runtime_error(std::string("unknown --zone-light rate: ") + argv[i]);
                o.scene.zone_light = *rate;
            } else if (arg("--actor-lamps")) {
                need(1);
                const auto mode = hailstone::render::parse_actor_lamp_light(argv[++i]);
                if (!mode) throw std::runtime_error(std::string("unknown --actor-lamps mode: ") + argv[i]);
                o.scene.actor_lamps = *mode;
            } else if (arg("--ui-demo")) {
                need(1);
                hailstone::app::DemoScreen screen{};
                if (!hailstone::app::parse_demo_screen(argv[++i], screen))
                    throw std::runtime_error(std::string("unknown --ui-demo screen: ") + argv[i]);
                o.ui_demo = screen;
            } else if (arg("--window-size")) {
                need(1);
                std::sscanf(argv[++i], "%dx%d", &o.window_width, &o.window_height);
                o.window_size_given = true;
            } else if (arg("--window-rect")) {
                // X,Y,W,H: the window's place and size, not saved
                need(1);
                int x = 0, y = 0, w = 0, h = 0;
                if (std::sscanf(argv[++i], "%d,%d,%d,%d", &x, &y, &w, &h) == 4 && w >= 160 && h >= 120) {
                    o.window_position = {{x, y}};
                    o.window_width = w;
                    o.window_height = h;
                    o.window_size_given = true;
                }
            } else if (arg("--minimized")) {
                o.start_minimized = true;
            } else if (arg("--background-fps")) {
                need(1); // (display.background_fps for this run: app/display_flags.h)
                ++i;
            } else if (arg("--ui-scale")) {
                need(1);
                o.ui_scale = std::strtof(argv[++i], nullptr);
            } else if (arg("--host")) {
                need(1);
                o.host = argv[++i];
                if (o.host.empty()) throw std::runtime_error("--host needs a login server address.");
            } else if (arg("--server")) {
                need(1);
                o.server = argv[++i];
                if (o.server.empty()) throw std::runtime_error("--server needs a saved server id or name.");
            } else if (arg("--account")) {
                need(1);
                o.account = argv[++i];
            } else if (arg(hailstone::app::kBoxChildArg)) {
                o.box_child = true;
            } else if (arg("--no-enter")) {
                o.no_enter = true;
            } else if (arg("--port")) {
                need(1);
                const std::string_view text(argv[++i]);
                const auto result = std::from_chars(text.data(), text.data() + text.size(), o.port);
                if (result.ec != std::errc() || result.ptr != text.data() + text.size() || o.port < 1 || o.port > 65535)
                    throw std::runtime_error("--port must be an integer between 1 and 65535.");
            } else if (arg("--user")) {
                need(1);
                o.user = argv[++i];
            } else if (arg("--password")) {
                need(1);
                o.password = argv[++i];
            } else if (arg("--auto-walk")) {
                need(1);
                o.auto_walk = std::strtof(argv[++i], nullptr);
            } else if (arg("--watch")) {
                need(1);
                o.watch = argv[++i];
            } else if (arg("--auto-target")) {
                o.auto_target = true;
            } else if (arg("--pick-test")) {
                o.pick_test = true;
            } else if (arg("--auto-cast")) {
                need(1);
                o.auto_cast = std::atoi(argv[++i]);
            } else if (arg("--auto-scribe")) {
                o.auto_scribe = true;
            } else if (arg("--watch-turn")) {
                need(1);
                o.watch_turn = std::strtof(argv[++i], nullptr);
            } else if (arg("--auto-door")) {
                need(1);
                o.auto_door = std::atoi(argv[++i]);
            } else if (arg("--auto-commands")) {
                need(1);
                o.auto_commands = argv[++i];
            } else if (arg("--auto-keys")) {
                need(1);
                o.auto_keys = argv[++i];
            } else if (arg("--input-script")) {
                need(1);
                o.input_script = argv[++i];
            } else if (arg("--melee-test")) {
                need(1);
                o.melee_test = std::atoi(argv[++i]);
            } else if (arg("--abilities-test")) {
                need(1);
                o.abilities_test = argv[++i];
            } else if (arg("--no-audio")) {
                o.no_audio = true;
            } else if (arg("--renderer")) {
                need(1);
                o.renderer = argv[++i];
                if (o.renderer.empty()) throw std::runtime_error("Empty renderer name");
            } else if (arg("--no-vsync")) {
                o.no_vsync = true;
            } else if (arg("--frame-dt")) {
                need(1);
                o.frame_dt = std::strtof(argv[++i], nullptr);
            } else if (arg("--ao-mip-bias")) {
                need(1);
                o.scene.ao_test.mip_bias = std::max(0, std::atoi(argv[++i]));
            } else if (arg("--ao-mip-levels")) {
                need(1);
                o.scene.ao_test.mip_levels = std::max(0, std::atoi(argv[++i]));
            } else if (arg("--ao-reference")) {
                o.scene.ao_test.reference = true;
            } else if (arg("--ao-term")) {
                o.scene.ao_test.term = true;
            } else if (arg("--record")) {
                need(1);
                o.model.record = argv[++i];
            } else if (arg("--record-every")) {
                need(1);
                o.model.record_every = std::max(1, std::atoi(argv[++i]));
            } else if (arg("--record-width")) {
                need(1);
                o.model.record_width = std::max(0, std::atoi(argv[++i]));
            } else if (arg("--orbit")) {
                need(1);
                o.model.orbit = std::strtof(argv[++i], nullptr);
            } else if (arg("--spin")) {
                need(1);
                o.model.spin = std::strtof(argv[++i], nullptr);
            } else if (arg("--fly")) {
                need(3);
                const float x = std::strtof(argv[++i], nullptr);
                const float y = std::strtof(argv[++i], nullptr);
                o.fly = glm::vec3(x, y, std::strtof(argv[++i], nullptr));
            } else if (arg("--pan")) {
                need(1);
                o.pan = std::strtof(argv[++i], nullptr);
            } else if (arg("--crowd")) {
                need(1);
                o.crowd = std::clamp(std::atoi(argv[++i]), 0, hailstone::app::kMaxCrowd);
            } else if (arg("--crowd-lights")) {
                need(1);
                o.crowd_lights = std::clamp(std::atoi(argv[++i]), 0, hailstone::app::kMaxCrowd);
            } else if (arg("--auto-accept")) {
                o.auto_accept_invite = true;
            } else if (arg("--max-fps")) {
                need(1);
                o.max_fps = hailstone::app::parse_max_fps(argv[++i]);
                if (!o.max_fps) throw std::runtime_error("--max-fps must be auto or a nonnegative integer.");
            } else if (arg("--load-stall")) {
                need(1);
                o.load_stall_ms = std::atoi(argv[++i]);
            } else if (arg("--move-test")) {
                need(1);
                o.move_test = argv[++i];
            } else if (arg("--stats")) {
                o.show_stats = true;
            } else if (arg("--show-items")) {
                need(1);
                o.show_items = std::atoi(argv[++i]);
            } else if (arg("--camera-distance")) {
                need(1);
                o.camera_distance = std::strtof(argv[++i], nullptr);
            } else if (arg("--character")) {
                need(1);
                o.character = argv[++i];
            } else if (arg("--model-batch")) {
                need(1);
                o.batch.jobs = std::filesystem::path{std::u8string(
                    reinterpret_cast<const char8_t*>(argv[i + 1]),
                    reinterpret_cast<const char8_t*>(argv[i + 1]) + std::strlen(argv[i + 1]))};
                ++i;
            } else if (arg("--batch-size")) {
                need(1);
                o.batch.size = std::atoi(argv[++i]);
            } else if (arg("--batch-redo")) {
                o.batch.redo = true;
            } else if (arg("--batch-fps")) {
                need(1);
                o.batch.fps = std::clamp(std::atoi(argv[++i]), 5, 30);
            } else if (arg("--batch-part")) {
                need(1);
                const auto part = hailstone::app::parse_batch_part(argv[++i]);
                if (!part) throw std::runtime_error("--batch-part takes K/N, 1 <= K <= N <= 64 (2/4: the second of four)");
                o.batch.part = part->first;
                o.batch.parts = part->second;
            } else if (arg("--model")) {
                need(1);
                std::string list = argv[++i];
                for (std::size_t p = 0; p <= list.size();) {
                    std::size_t q = std::min(list.find(',', p), list.size());
                    if (q > p) o.model.codes.push_back(list.substr(p, q - p));
                    p = q + 1;
                }
            } else if (arg("--new-models") || arg("--luclin")) {
                o.model.luclin = true;
            } else if (arg("--ride")) {
                o.model.ride = true;
            } else if (arg("--dress")) {
                need(1);
                o.model.look = argv[++i];
            } else if (arg("--anim")) {
                need(1);
                o.model.anim = argv[++i];
            } else if (arg("--upper-anim")) {
                need(1);
                o.model.upper_anim = argv[++i];
            } else if (arg("--spell-stage")) {
                need(1);
                o.model.spell_stage = std::atoi(argv[++i]);
            } else if (arg("--spell-id")) {
                need(1);
                o.model.spell_id = std::atoi(argv[++i]);
            } else if (arg("--anim-time")) {
                need(1);
                o.model.anim_time = std::strtof(argv[++i], nullptr);
            } else if (arg("--size")) {
                need(1);
                o.model.size = std::strtof(argv[++i], nullptr);
            } else if (arg("--heading")) {
                need(1);
                o.model.heading = std::strtof(argv[++i], nullptr);
            } else if (arg("--model-at")) {
                need(3);
                o.model.at = glm::vec3(std::strtof(argv[i + 1], nullptr), std::strtof(argv[i + 2], nullptr),
                                       std::strtof(argv[i + 3], nullptr));
                i += 3;
            } else if (arg("--verbose")) {
                hailstone::log::set_level(hailstone::log::Level::Debug);
            } else if (arg("--help") || arg("-h")) {
                usage();
                std::exit(0);
            } else {
                unknown.emplace_back(argv[i]);
            }
        }
        // The display flags the client takes too, for this run only (app/display_flags.h).
        if (auto setting = hailstone::app::display_flag_setting(argv[flag_at], i > flag_at ? argv[i] : ""))
            o.client_display.push_back(std::move(*setting));
    }
    for (const auto& line : hailstone::app::unknown_argument_warnings(o.login_launch, unknown))
        hailstone::log::warn("{}", line);
    // RoF2's /name:<char> is --character (login_launch.cpp).
    if (!o.login_launch.character.empty()) {
        if (!o.character.empty() && o.character != o.login_launch.character)
            throw std::runtime_error("/name: and --character name different characters.");
        o.character = o.login_launch.character;
    }
    hailstone::app::resolve_login_launch(o.login_launch, o.user, o.password, o.account,
                                       !o.zone.empty() || o.ui_demo.has_value() || !o.model.codes.empty() ||
                                           !o.batch.jobs.empty());
    return o;
}

// mouse/keys are false while the UI has the mouse or keyboard focus.
void update_camera(hailstone::render::FlyCamera& cam, hailstone::platform::Window& window, float dt, bool mouse = true,
                   bool keys = true) {
    using hailstone::platform::Key;
    const auto& in = window.input();
    bool look = mouse && in.right_button;
    window.set_mouse_captured(look);
    if (look) cam.rotate(-in.mouse_dx * 0.0025f, -in.mouse_dy * 0.0025f);
    if (!keys) return;

    float speed = in.is_down(Key::LeftShift) ? 400.0f : 100.0f; // EQ units per second
    glm::vec3 move(0.0f);
    if (in.is_down(Key::W)) move += cam.forward();
    if (in.is_down(Key::S)) move -= cam.forward();
    if (in.is_down(Key::D)) move += cam.right();
    if (in.is_down(Key::A)) move -= cam.right();
    if (in.is_down(Key::Space)) move.z += 1.0f;
    if (in.is_down(Key::LeftCtrl)) move.z -= 1.0f;
    if (glm::dot(move, move) > 0.0f) cam.position += glm::normalize(move) * speed * dt;
}

// --crowd: how long the timing waits for the crowd to be dressed before it starts anyway (wall clock).
constexpr double kCrowdDressSeconds = 60.0;
// How far above the camera a crowd place's floor may be (a slope or a step up ahead): its floor is the highest ground
// below this.
constexpr float kCrowdFloorRise = 8.0f;

// --crowd N's NPCs (app/viewer_crowd.h), drawn as the client draws its spawns: a WorldState built as character select
// builds one, and an ActorRenderer fed from it with the client's calls in the client's order (ClientApp's frame).
// Made after the VkContext and gone before it.
struct CrowdScene {
    using Clock = std::chrono::steady_clock;
    using Ms = std::chrono::duration<double, std::milli>;

    hailstone::assets::CharacterArchiveCache characters{true}; // the Luclin models on, as the client's
    std::unique_ptr<hailstone::render::ActorRenderer> actors;
    std::unique_ptr<hailstone::render::PortableActors> portable;
    hailstone::game::WorldState world;
    hailstone::render::AmbientProbe probe; // the zone's baked light for the characters, as the client's
    hailstone::render::ProbeBlend probe_blend;
    std::vector<hailstone::game::LightSource> carried; // --crowd-lights (app::crowd_carried_lights)
    std::optional<hailstone::render::UploadBatch> upload; // a frame's, from animate to pose
    // Until dressed (app::crowd_dressed, or kCrowdDressSeconds), the viewer holds its frame count at 0: --frames,
    // --bench and the timing start once the crowd is drawn as it will be.
    bool dressing = true;
    Clock::time_point dress_start = Clock::now();
    int dress_frames = 0;
    // This frame's CPU time in the actor work, and the sums over the timed frames.
    double animate_ms = 0.0, pose_ms = 0.0, light_ms = 0.0;
    double animate_sum = 0.0, pose_sum = 0.0, total_sum = 0.0;
    // Character Lamp Light, Fast: the records' CPU time and counts summed over the timed frames.
    double lamp_sum = 0.0;
    hailstone::render::ActorLampCounts lamp_counts;
    int timed_frames = 0;

    // The client's calls before the lighting: the actor clip, the shadows' reach, the camera, then animate_spawns.
    void animate(hailstone::render::VkContext& vk, const hailstone::render::FlyCamera& camera,
                 const hailstone::game::ViewDistance& view, float dt) {
        using namespace hailstone;
        const auto t0 = Clock::now();
        upload.emplace(vk);
        // The original's Yon and the default clip planes (no eqclient.ini here), as the client's defaults.
        actors->set_actor_clip(game::actor_clip_distance(game::kDefaultActorClipPlane, view.far_plane));
        actors->set_shadow_reach(camera.position, game::shadow_clip_distance(game::kDefaultShadowClipPlane));
        actors->set_camera_view(camera.view());
        actors->animate_spawns(*upload, camera.position, world, 0, dt, nullptr);
        animate_ms = Ms(Clock::now() - t0).count();
    }
    // Posed once the point shadows' reach is known (`sun`: the sun casts shadows this frame); the frame's uploads go.
    void pose(const hailstone::render::FrameInfo& f, const glm::mat4& plain_vp, bool sun,
              const hailstone::render::PointShadowReach& reach) {
        const auto t0 = Clock::now();
        actors->set_pose_view(plain_vp, sun, reach);
        actors->pose_spawns(f, *upload, /*defer_lighting=*/true);
        upload.reset();
        pose_ms = Ms(Clock::now() - t0).count();
    }
    // The frame's lighting with the zone's baked light at `probe_at`, as the client lights its characters.
    void light(const hailstone::render::FrameInfo& f, hailstone::render::SceneLighting lighting,
               const glm::vec3& probe_at, float dt, double t) {
        const auto t0 = Clock::now();
        lighting.probe = probe_blend.update(probe.sample(probe_at), dt);
        actors->set_lighting(lighting);
        actors->set_time(t);
        actors->upload_lighting(f);
        light_ms = Ms(Clock::now() - t0).count();
    }
    // After the frame's actor work: whether the crowd is dressed now, and its time when the frame is `timed`.
    void end_frame(bool timed) {
        using namespace hailstone;
        if (dressing) {
            ++dress_frames;
            const auto& s = actors->stats();
            const double waited = std::chrono::duration<double>(Clock::now() - dress_start).count();
            if (app::crowd_dressed(s.instances, s.undressed, s.model_lookups.pending)) {
                dressing = false;
                log::info("crowd: dressed after {} frames ({:.1f} s)", dress_frames, waited);
            } else if (waited > kCrowdDressSeconds) {
                dressing = false;
                log::warn("crowd: after {:.0f} s, {} spawns still wait for their look and {} model lookups are pending; "
                          "timing starts anyway",
                          waited, s.undressed, s.model_lookups.pending);
            }
            return; // the frame that ends the wait is not timed
        }
        if (!timed) return;
        animate_sum += animate_ms;
        pose_sum += pose_ms;
        total_sum += animate_ms + pose_ms + light_ms;
        lamp_sum += actors->stats().lamp_ms;
        lamp_counts.add(actors->stats().lamps);
        ++timed_frames;
    }
    void log_time() const {
        using namespace hailstone;
        if (timed_frames == 0) return;
        const double n = static_cast<double>(timed_frames);
        log::info("crowd cpu: {:.3f} ms mean (animate {:.3f}, pose {:.3f}, lamp records {:.3f}) over {} frames",
                  total_sum / n, animate_sum / n, pose_sum / n, lamp_sum / n, timed_frames);
        // Per character with a record: the lamps in the cube whole, fading between, per pixel whole without and with
        // a shadow (--actor-lamps fast).
        if (const auto c = lamp_counts; c.characters) {
            const double k = static_cast<double>(c.characters);
            log::info("crowd lamps: {:.1f} characters a frame, each {:.2f} summed, {:.2f} fading, {:.2f} near, "
                      "{:.2f} shadowed; {:.1f} left to every lamp per pixel",
                      k / n, static_cast<double>(c.summed) / k, static_cast<double>(c.faded) / k,
                      static_cast<double>(c.nearby) / k, static_cast<double>(c.shadowed) / k,
                      static_cast<double>(c.refused) / n);
        }
        const auto& s = actors->stats();
        log::info("crowd: the last frame prepared {} instances ({} not posed) in {} draws, {} meshes on the GPU",
                  s.instances, s.unposed, s.draws, s.models);
    }
};

// The crowd for `zone` in front of `camera`: the races whose models load, the NPCs on the floor (a place without one
// is left out), their heights and actors made as character select makes them (ClientApp::switch_model_player).
std::unique_ptr<CrowdScene> make_crowd(hailstone::render::VkContext* vk, const Options& o,
                                       const hailstone::assets::Zone& zone, const hailstone::render::FlyCamera& camera,
                                       const std::filesystem::path& shader_dir,
                                       hailstone::render::Renderer* renderer = nullptr) {
    using namespace hailstone;
    auto crowd = std::make_unique<CrowdScene>();
    GameDir game_dir = open_game_dir(o.game_dir, o.classic_dir);
    auto library = crowd->characters.library_for_zone(game_dir, o.zone);
    if (renderer) crowd->portable = std::make_unique<render::PortableActors>(*renderer, library);
    else crowd->actors = std::make_unique<render::ActorRenderer>(*vk, library, shader_dir);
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
    if (crowd->portable) crowd->portable->poll_models(world.height_tables);
    std::vector<app::CrowdRace> races;
    std::size_t skipped = 0;
    for (const app::CrowdRace& r : app::crowd_races()) {
        game::Spawn probe;
        probe.race = r.race;
        probe.gender = r.gender;
        probe.is_npc = true;
        const auto choice = crowd->portable ? crowd->portable->inspect(probe) : crowd->actors->choose_model(probe);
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
    world.make_actors([&crowd](const game::Spawn& s) -> std::optional<game::WorldState::ActorModel> {
        const auto choice = crowd->portable ? crowd->portable->inspect(s) : crowd->actors->choose_model(s);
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

// Use the client's carried-light order and default stacking for every viewer.
hailstone::render::SceneLighting viewer_lighting(const hailstone::assets::Zone& zone, const CrowdScene* crowd,
                                                const hailstone::game::SceneLight& scene, const glm::vec3& eye,
                                                const std::vector<hailstone::game::LightSource>& glows,
                                                const hailstone::render::Daylight& sky, std::size_t budget) {
    using namespace hailstone;
    auto lights = game::select_lights(zone.lights, glows, eye, render::kLampLightDistance, budget);
    const auto held = crowd && !crowd->carried.empty()
        ? app::put_carried_first(lights, crowd->carried, glows.size(), eye, render::kLampLightDistance, budget) : 0;
    const float stacking = static_cast<float>(app::LightTweaks{}.carried_light_stacking) / 100.0f;
    return render::make_scene_lighting(scene, lights, held + glows.size(), render::LightingMode::Modern,
                                       sky, held, stacking);
}

void position_camera(hailstone::render::FlyCamera& camera, const hailstone::assets::Zone& zone, const Options& opts) {
    using namespace hailstone;
    camera.position = opts.position.value_or((zone.bounds_min + zone.bounds_max) * 0.5f);
    if (opts.stand && opts.position) {
        // As a player stands there: eye height over the floor (the comparison surveys).
        const auto collision = game::CollisionMesh::build(zone);
        // A ceiling's underside can be the highest collision plane below the survey point.
        if (auto floor = collision.ground_below(camera.position)) camera.position.z = *floor + 6.0f;
        else log::warn("--stand: no floor under ({:.0f} {:.0f})", camera.position.x, camera.position.y);
    }
}

// The same zone, camera, materials, characters and UI drive all modules.
hailstone::game::ZoneFogInput viewer_fog_input(const Options& opts) {
    using namespace hailstone;
    game::ZoneFogInput viewer_fog = opts.zone_fog.value_or(game::ZoneFogInput{});
    if (opts.fog) {
        viewer_fog.fog_minclip = opts.fog->x;
        viewer_fog.fog_maxclip = opts.fog->y;
    }
    viewer_fog.time_type = static_cast<std::uint8_t>(opts.time_type >= 0 ? opts.time_type : (opts.sky > 0 ? 1 : 0));
    return viewer_fog;
}

hailstone::game::SkyClock viewer_clock(const Options& opts) {
    hailstone::game::SkyClock sky_clock;
    float h = opts.time_hour <= 0.0f ? opts.time_hour + 24.0f : opts.time_hour;
    int hour = static_cast<int>(h);
    sky_clock.set(hour, static_cast<int>((h - static_cast<float>(hour)) * 60.0f), 0.0);
    return sky_clock;
}

hailstone::game::SceneFogFrame viewer_environment(hailstone::game::SceneFog& scene_fog, float sky_hour,
        const Options& opts, const std::optional<hailstone::assets::Zone>& zone,
        const hailstone::render::FlyCamera& camera, std::uint8_t& camera_region) {
    using namespace hailstone;
    game::SceneFogInput in;
    float h = std::fmod(sky_hour, 24.0f);
    if (h < 0.0f) h += 24.0f;
    int hour = static_cast<int>(std::floor(h));
    in.minute = std::clamp(static_cast<int>((h - static_cast<float>(hour)) * 60.0f), 0, 59);
    in.hour = hour < 1 ? hour + 24 : hour;
    // The region type at the camera (outside the world the last one stays).
    if (zone && !zone->regions.empty() && zone->regions.in_world(camera.position))
        camera_region = static_cast<std::uint8_t>(zone->regions.lookup(camera.position).flags & 0xff);
    in.camera_region = camera_region;
    in.clip_plane = opts.clip_plane; // no player actor: light level 1
    in.infravision_innate = opts.vision == 1;
    in.ultravision_innate = opts.vision == 2;
    return scene_fog.frame(in);
}

hailstone::game::SceneLight viewer_light(const hailstone::game::ZoneFogInput& viewer_fog, float sky_hour,
        const hailstone::assets::Zone& zone, const hailstone::game::SceneFogFrame& fog_frame) {
    using namespace hailstone;
    game::SceneLightInput light;
    light.time_type = viewer_fog.time_type;
    light.hour = sky_hour;
    light.global_ambient = zone.global_ambient;
    light.player_light = fog_frame.light_level;
    light.ambient_colour = fog_frame.ambient;
    light.special_colour = fog_frame.special_ambient;
    light.vision_lift = fog_frame.vision_lift;
    return game::compute_scene_light(light);
}

int run_portable_viewer(const Options& opts, hailstone::render::RendererChoice& choice,
                        std::optional<hailstone::assets::Zone>& zone, hailstone::platform::WindowDesc desc) {
    using namespace hailstone;
    using Clock = std::chrono::steady_clock;
    platform::Window window(choice.window(desc));
    app::apply_window_icon(window);
    auto renderer = choice.start(window, !opts.no_vsync, opts.validation);
    const auto viewer_fog = viewer_fog_input(opts);
    game::SceneFog scene_fog;
    scene_fog.set_zone(viewer_fog, opts.sky > 0);
    std::uint8_t camera_region = 0;
    auto sky_clock = viewer_clock(opts);
    auto scene_options = opts.scene;
    if (!opts.tonemap_given) scene_options.tonemap = render::automatic_tonemap(lighting_mode(opts));
    const auto tt = viewer_fog.time_type;
    const bool outdoor = tt == 1 || tt == 2 || tt == 5;
    render::HazeBlend haze_blend;
    app::PortableEffects effects;
    std::optional<GameDir> fx_game;
    std::unique_ptr<app::ZoneParticles> zone_particles;
    std::unique_ptr<app::SpellParticles> spells;
    std::unique_ptr<render::PortableFoliage> foliage;
    std::unique_ptr<render::PortableFx> flames;
    std::unique_ptr<app::SpellBolts> bolts;
    std::unique_ptr<render::PortableHorizon> horizon;
    auto fire_list = opts.fires;
    std::unique_ptr<render::PortableZone> scene;
    std::unique_ptr<render::PortableSky> sky;
    render::FlyCamera camera;
    if (zone) {
        fx_game.emplace(open_game_dir(opts.game_dir, opts.classic_dir));
        const std::filesystem::path shaders;
        zone_particles = std::make_unique<app::ZoneParticles>(*renderer, *fx_game, shaders, *zone);
        if (opts.spell_effect > 0) spells = std::make_unique<app::SpellParticles>(*renderer, *fx_game, shaders);
        const auto fires = assets::merge_fires(assets::placement_fires(*zone), zone_particles->fires());
        assets::add_fire_lights(*zone, fires);
        if (opts.modern && !opts.no_fire) {
            for (const auto& fire : fires) render::add_fire_sources(fire, fire_list);
            flames = std::make_unique<render::PortableFx>(*renderer);
        }
        if (opts.modern && opts.spell_bolt > 0) {
            bolts = std::make_unique<app::SpellBolts>(*renderer, shaders);
            if (!bolts->set_viewer_spell(*fx_game, opts.spell_bolt))
                log::warn("spell {} has no bolt or comet", opts.spell_bolt);
        }
        scene = std::make_unique<render::PortableZone>(*renderer, *zone);
        if (opts.modern && !opts.no_grass) {
            assets::add_zone_flora(*fx_game, *zone, platform::flora_dir(), outdoor, nullptr);
            if (!zone->flora.empty()) {
                foliage = std::make_unique<render::PortableFoliage>(*renderer, *zone);
                foliage->set_reach(opts.flora_distance);
                foliage->set_density(opts.grass_density / 100.0f);
            }
        }
        if (opts.modern && outdoor && !opts.no_horizon)
            horizon = std::make_unique<render::PortableHorizon>(*renderer, *zone, !opts.no_land_trees);
        if (opts.sky > 0) {
            auto sky_game = open_game_dir(opts.game_dir, opts.classic_dir);
            if (auto layers = assets::load_sky(sky_game, opts.sky)) {
                sky = std::make_unique<render::PortableSky>(*renderer, *layers, &sky_game, opts.zone);
                sky->set_time_scale(opts.sky_timescale);
            } else {
                log::warn("sky {} not found in sky.s3d", opts.sky);
            }
        }
        position_camera(camera, *zone, opts);
        if (opts.yaw_deg) camera.yaw = glm::radians(*opts.yaw_deg);
        if (opts.pitch_deg) camera.pitch = glm::radians(*opts.pitch_deg);
    }
    std::unique_ptr<CrowdScene> crowd;
    if (zone && opts.crowd > 0) crowd = make_crowd(nullptr, opts, *zone, camera, {}, renderer.get());
    app::ViewerWeather weather;
    std::unique_ptr<render::PortableWeather> weather_renderer;
    if (zone && opts.weather) {
        auto weather_game = open_game_dir(opts.game_dir, opts.classic_dir);
        weather_renderer = std::make_unique<render::PortableWeather>(*renderer);
        weather.load(*weather_renderer, weather_game, *zone, camera, *opts.weather, opts.weather_age,
                     opts.weather_stopped, opts.time_hour, opts.modern);
    }

    std::unique_ptr<ui::ImGuiLayer> layer;
    std::unique_ptr<GameDir> game;
    std::unique_ptr<ui::ItemIconCache> icons;
    std::unique_ptr<ui::UiTextures> textures;
    std::unique_ptr<app::UiDemo> demo;
    if (opts.ui_demo) {
        ui::ImGuiLayerDesc ui_desc;
        ui_desc.scale_override = opts.ui_scale;
        layer = std::make_unique<ui::ImGuiLayer>(window, *renderer, ui_desc);
        demo = std::make_unique<app::UiDemo>(*opts.ui_demo);
        if (!opts.game_dir.empty()) {
            game = std::make_unique<GameDir>(open_game_dir(opts.game_dir, opts.classic_dir));
            icons = std::make_unique<ui::ItemIconCache>(*renderer, *game);
            demo->set_item_icons(icons.get());
            if (demo->uses_modern_textures()) {
                textures = std::make_unique<ui::UiTextures>(*renderer, *game);
                demo->set_modern_textures(textures.get());
            }
        }
    }
    auto start = Clock::now(), previous = start;
    std::vector<render::rhi::Draw> draws;
    std::vector<std::uint8_t> pixels;
    int frame = 0;
    const int limit = opts.frames;
    const int timed_from = limit / 4;
    auto timed_start = start;
    app::FrameBench bench(opts.bench_frames, opts.bench_settle < 0.0 ? 2.0 : opts.bench_settle);
    app::PresentInterval bench_present;
    Clock::time_point presented{};
    while (window.poll_events() && (!limit || frame < limit)) {
        const auto now = Clock::now();
        const bool waiting = crowd && crowd->dressing;
        if (waiting) start = now;
        if (!waiting && frame == timed_from) timed_start = now;
        if (bench.add(frame > 0, std::chrono::duration<double>(now - start).count(),
                      bench_present.update(static_cast<std::uint64_t>(frame), presented))) {
            log::info("{}", app::bench_line(opts.zone, app::bench_stats(bench.times()), {}));
            break;
        }
        if (window.input().was_pressed(platform::Key::Escape) && (!layer || !layer->wants_keyboard())) break;
        const float dt = waiting ? 0.0f : opts.frame_dt > 0.0f ? opts.frame_dt :
                         std::min(0.1f, std::chrono::duration<float>(now - previous).count());
        previous = now;
        const double seconds = opts.frame_dt > 0.0f ? frame * static_cast<double>(opts.frame_dt) :
                               std::chrono::duration<double>(now - start).count();
        if (!limit && !opts.bench_frames)
            update_camera(camera, window, dt, !layer || !layer->wants_mouse(), !layer || !layer->wants_keyboard());
        camera.position += opts.fly * dt;
        camera.yaw += glm::radians(opts.pan) * dt;
        std::uint32_t width = 0, height = 0;
        window.framebuffer_size(width, height);
        if (!width || !height) continue;
        draws.clear();
        const float sky_hour = sky_clock.hour(seconds);
        const auto fog_frame = viewer_environment(scene_fog, sky_hour, opts, zone, camera, camera_region);
        const auto background = fog_frame.view.fog_color;
        const float clear[4]{background.x, background.y, background.z, 1.0f};
        const render::rhi::Effects* passes = nullptr;
        if (scene) {
            const auto scene_light = viewer_light(viewer_fog, sky_hour, *zone, fog_frame);
            scene->set_scene_light(scene_light);
            if (weather_renderer && !waiting) weather.update(seconds, dt, camera);
            const auto& look = weather.look();
            const auto w = static_cast<int>(width), h = static_cast<int>(height);
            const float phase = opts.moon_phase >= 0.0f ? opts.moon_phase : 0.5f;
            const float blood = std::max(opts.blood_moon, 0.0f);
            render::HazeTarget haze;
            float far_plane = fog_frame.view.far_plane;
            if (opts.modern) {
                const auto sun = render::daylight(sky_hour, true, phase, blood);
                haze = haze_blend.update(render::haze_target(fog_frame.view, opts.view_distance, fog_frame.sky,
                    outdoor, sky && fog_frame.sky, sun.to_sun, look.storm, look.snowing,
                    render::horizon_open_below(zone->name)), dt);
                far_plane = render::modern_view(fog_frame.view, opts.view_distance, haze.extend).view.far_plane;
            }
            const auto proj = render::scene_projection(camera, w, h, far_plane);
            const auto vp = proj * camera.view();
            if (sky && fog_frame.sky)
                sky->append(draws, proj, camera.view(), sky_hour, seconds, look.storm, opts.modern);
            scene->append(draws, vp, camera.position, static_cast<std::uint64_t>(seconds * 1000.0),
                          opts.modern ? render::ScenePass::Lit : render::ScenePass::Classic);
            if (horizon && !assets::is_water_type(camera_region)) {
                if (!waiting && frame + 1 == limit && !opts.screenshot.empty()) horizon->wait_idle();
                horizon->append(draws, vp, camera.position, haze.length, look.storm);
            }
            const auto instances = draws.size();
            if (foliage) {
                if (!waiting && frame + 1 == limit && !opts.screenshot.empty())
                    foliage->prewarm(vp, camera.position);
                foliage->append(draws, vp, camera.position);
            }
            if (crowd) {
                crowd->portable->append(draws, vp, camera.position, crowd->world, 0, seconds, opts.modern);
                if (waiting && crowd->portable->ready()) {
                    crowd->dressing = false;
                    log::info("Renderer crowd ready with {} instances", crowd->portable->instances());
                }
                if (waiting && std::chrono::duration<double>(now - crowd->dress_start).count() > kCrowdDressSeconds)
                    throw std::runtime_error("Timed out preparing renderer crowd");
            }
            zone_particles->update(dt, camera.position);
            zone_particles->append(draws, vp, camera.view(), opts.modern);
            if (flames) flames->append_fires(draws, vp, camera.position, fire_list, std::min(far_plane, 1500.0f));
            if (bolts) {
                bolts->update_viewer(camera.position, camera.forward(), seconds);
                bolts->append(draws, vp, camera.position);
            }
            if (spells) {
                spells->update_viewer(opts.spell_effect, camera.position + camera.forward() * 25.0f, seconds, dt);
                spells->append(draws, vp, camera.view(), opts.modern);
            }
            if (weather_renderer) {
                weather_renderer->append(draws, vp, camera.position, camera.forward(),
                                         2.0f / (static_cast<float>(width) * proj[0][0]), weather.particles(), 1.0f,
                                         opts.modern ? render::kModernPrecipitation : render::kClassicPrecipitation);
            }
            if (opts.modern) {
                auto day = render::daylight(sky_hour, outdoor, phase, blood);
                const auto grade = render::color_grade(day, outdoor, render::linear_color(background), look.storm);
                render::apply_storm(day, look.storm);
                std::vector<game::LightSource> dynamic;
                if (spells) dynamic = spells->lights(8, camera.position);
                if (bolts)
                    for (const auto& glow : bolts->lights(6, camera.position)) dynamic.push_back(glow);
                auto lighting = viewer_lighting(*zone, crowd.get(), scene_light, camera.position, dynamic, day, 13);
                if (assets::is_water_type(camera_region))
                    render::set_underwater(lighting, camera.position, render::underwater_color(day));
                else
                    render::set_haze_linear(lighting, camera.position, haze.length,
                                            render::lightning_haze(haze.color, look.flash, look.storm));
                render::set_weather(lighting, look);
                passes = effects.compose(draws, *scene, instances, camera, proj, w, h, seconds, scene_options,
                                         lighting, grade, day, look.storm);
            }
        }
        if (layer) {
            if (textures) textures->collect();
            layer->new_frame();
            demo->draw({dt, opts.zone, camera.position.x, camera.position.y, camera.position.z,
                        glm::degrees(camera.yaw), &window.input()});
            if (demo->quit_requested()) break;
            layer->render(draws);
        }
        const bool capture = !waiting && frame + 1 == limit && !opts.screenshot.empty();
        if (capture) pixels.resize(std::size_t(width) * height * 4);
        if (!renderer->present(width, height, draws, clear, pixels, passes) || waiting) continue;
        presented = Clock::now();
        ++frame;
        if (capture) {
            // The last frame is complete. Save through the file worker and report errors to the caller.
            const auto path = std::filesystem::path(std::u8string(opts.screenshot.begin(), opts.screenshot.end()));
            if (!core::file_writer().run([&] {
                    return write_png_rgba(path, std::as_bytes(std::span(pixels)), width, height);
                }).get()) throw std::runtime_error("Could not save renderer screenshot");
            log::info("screenshot saved to {}", opts.screenshot);
        }
    }
    if (limit && frame > timed_from && presented > timed_start) {
        const double ms = std::chrono::duration<double, std::milli>(presented - timed_start).count();
        log::info("frame time: {:.3f} ms mean over frames {}..{} ({:.0f} fps); the last submitted {} draws to {}",
                  ms / (frame - timed_from), timed_from, frame - 1, 1000.0 * (frame - timed_from) / ms,
                  draws.size(), renderer->name());
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    using namespace hailstone;
    // Windows: no DLL from the current folder or PATH for what is loaded by name (platform/shared_library.h).
    platform::restrict_dll_search();
    // An error that ends the run is shown in a dialog too (app/startup_error.h), but not in the test drives that stop
    // after some frames, which nobody is there to close.
    bool error_dialog = true;
    std::filesystem::path log_written;
    try {
        Options opts = parse_args(argc, argv);
        error_dialog = opts.frames == 0 && opts.bench_frames == 0 && opts.screenshot.empty() && opts.batch.jobs.empty();
        // The data folder (platform/paths.h) is the Hailstone folder itself. One that cannot hold the settings (a
        // read-only folder, an EverQuest folder) stops the start with a message: nothing is ever written elsewhere.
        if (std::string problem = platform::data_dir_problem(); !problem.empty()) {
            log::error("{}", problem);
            platform::show_error_box("Hailstone", problem);
            return 1;
        }
        // A shared runtime's static destructors can run after Windows has stopped its worker
        // threads. Drain the final screenshot, pipeline cache and settings while they can still run.
        struct FinishWrites {
            core::FileWriter& writer;
            ~FinishWrites() { writer.stop(); }
        } finish_writes{core::file_writer()};

        // The log goes to logs/<YYYYMMDD-HHMMSS>-<pid>-hailstone.log too (core/log.h), and from the character's
        // first zone-in to <...>_<character>_<server>.log (ClientApp); a viewer's to <...>-viewer.log.
        const bool viewer =
            !opts.zone.empty() || opts.ui_demo || !opts.model.codes.empty() || !opts.batch.jobs.empty();
        if (!log::open_run_log(platform::logs_dir(), viewer ? "viewer" : "hailstone"))
            log::warn("could not create a log file in {}", path_utf8(platform::logs_dir()));
        log_written = log::file_path();
        log::info("data folder {}: {}", platform::data_dir().string(), platform::data_dir_reason());
        // A crash leaves logs/crash-<time>.txt with the last log lines (platform/crash_log.h).
        platform::install_crash_handler(platform::logs_dir());
        move_old_ui_settings();
        rename_old_window_ids_in(platform::imgui_ini());
        // The folders a player drops plugins, scripts, textures and maps into exist from the first start.
        for (const auto& dir : platform::create_data_dirs()) log::warn("could not create {}", dir.string());
        // Scripts from before scripts/lua/ (add-ons installed into scripts/<name>/, the player's own) move into it before
        // the add-on manager or a script reads them, while no other Hailstone installs add-ons. One missed here (the
        // lock was busy) moves when it is run (mq::ScriptEnv::old_script_dirs).
        if (!viewer)
            if (const auto addons_lock = app::lock_addons(platform::data_dir())) {
                mq::move_old_scripts(platform::scripts_dir());
                std::error_code ec;
                const std::filesystem::path shipped = platform::install_dir() / "scripts";
                if (!std::filesystem::equivalent(shipped, platform::scripts_dir(), ec)) mq::move_old_scripts(shipped);
            }
        if (opts.game_dir.empty() && viewer) {
            // The viewers have no picker: without --game-dir or EQ_GAME_DIR they read the asset folder the client's
            // picker saved (hailstone.ini assets.path). The client itself chooses in ClientApp (the picker).
            Config config;
            config.load(default_config_path());
            std::error_code ec;
            if (std::string saved = config.get_string("assets.path"); !saved.empty() && std::filesystem::is_directory(saved, ec)) {
                opts.game_dir = saved;
                if (opts.classic_dir.empty()) opts.classic_dir = config.get_string("assets.classic", "");
            }
        }
        if (!opts.batch.jobs.empty() && !opts.textures) {
            // --model-batch without --textures: the pack whose m2/race-images/, item-images/ or spell-images/ holds
            // the job list (m2races, m2items or m2spells --images).
            std::error_code ec;
            const std::filesystem::path jobs = std::filesystem::absolute(opts.batch.jobs, ec).lexically_normal();
            const std::filesystem::path images = jobs.parent_path(), m2 = images.parent_path();
            const std::string folder = path_utf8(images.filename());
            if ((iequals(folder, "race-images") || iequals(folder, "item-images") ||
                 iequals(folder, "spell-images")) &&
                iequals(path_utf8(m2.filename()), "m2"))
                opts.textures = path_utf8(m2.parent_path());
        }
        std::optional<render::RendererChoice> viewer_renderer;
        if (viewer) {
            // The viewers' replacement textures: --textures, else hailstone.ini's (assets/texture_overrides.h).
            Config config;
            config.load(default_config_path());
            if (opts.renderer.empty()) opts.renderer = config.get_string("display.renderer", "vulkan");
            viewer_renderer.emplace(opts.renderer);
            if (viewer_renderer->portable() && (!opts.model.codes.empty() || !opts.batch.jobs.empty()))
                throw std::runtime_error("Model tools currently require --renderer vulkan");
            assets::texture_overrides().set_folder(assets::texture_folder_setting(
                opts.textures ? *opts.textures : config.get_string("display.texture_folder", ""),
                platform::textures_dir()));
            assets::texture_overrides().set_material_maps(!opts.no_material_maps &&
                                                          config.get_bool("display.material_maps", true));
            assets::set_mesh_tangents_enabled(!opts.no_mesh_tangents && config.get_bool("display.mesh_tangents", true));
            // The built-in extensions' settings (core/extensions.h), hailstone.ini's, before the viewer loads.
            extensions::configure(config);
        }
        if (!opts.batch.jobs.empty()) {
            auto b = opts.batch;
            b.game_dir = opts.game_dir;
            b.classic_dir = opts.classic_dir;
            b.validation = opts.validation;
            b.heading = opts.model.heading;
            return app::run_model_batch(b);
        }
        opts.scene.quality = render::quality_from_environment();
        if (!opts.model.codes.empty()) {
            auto m = opts.model;
            m.game_dir = opts.game_dir;
            m.classic_dir = opts.classic_dir;
            m.validation = opts.validation;
            m.frames = opts.frames;
            m.screenshot = opts.screenshot;
            m.scene = opts.scene;
            m.scene.modern_lighting = opts.modern;
            m.frame_dt = opts.frame_dt;
            m.screenshot_generated = opts.screenshot_generated;
            m.modern = opts.modern;
            m.hour = opts.time_hour;
            if (!opts.tonemap_given) m.scene.tonemap = render::automatic_tonemap(lighting_mode(opts));
            m.zone = opts.zone;
            m.camera_pos = opts.position;
            m.yaw_deg = opts.yaw_deg;
            m.pitch_deg = opts.pitch_deg;
            m.clip_plane = opts.clip_plane;
            m.spell_effect = opts.spell_effect;
            return app::run_model_viewer(m);
        }
        if (opts.zone.empty() && !opts.ui_demo) {
            app::ClientOptions c;
            c.renderer = opts.renderer;
            // The updater is for a player's own runs, not the test drives that stop after some frames. A ticket
            // launch keeps it, but is never restarted into another version before its one-use ticket is sent
            // (update_at_start_allowed); the next start without a ticket finishes what update_at_start would do.
            // A box set's other windows leave updates and add-ons to the first window, which waits for them to quit
            // before it installs (app/updater.h kBoxChildArg).
            c.updates =
                app::run_has_updates(opts.frames + opts.bench_frames, !opts.screenshot.empty(), opts.box_child);
            c.box_child = opts.box_child;
            c.no_enter = opts.no_enter;
            // While it runs, a player's run (a box set's window too) holds a claim on the folder: no other Hailstone
            // installs or rolls back an update under it (app/update_install.h claim_running).
            std::optional<platform::ScopedFileLock> running_claim;
            if (c.updates && app::update_at_start_allowed(opts.login_launch)) {
                // A cut-off install, or an update that never reached the login screen, is put back first; when the
                // folder then holds another version than this one, that one is started instead.
                app::StartNote note = app::update_at_start(platform::install_dir(), release_version());
                if (note.restart) {
                    note.running_claim.reset();
                    app::start_installed_client();
                    return 0;
                }
                c.update_note = note.message;
                running_claim = std::move(note.running_claim);
            } else if (c.updates || c.box_child) {
                running_claim = app::claim_running(platform::install_dir());
            }
            c.game_dir = opts.game_dir;
            c.classic_dir = opts.classic_dir;
            c.validation = opts.validation;
            c.frames = opts.frames;
            c.soak = opts.soak;
            c.bench_frames = opts.bench_frames;
            c.bench_settle = opts.bench_settle < 0.0 ? 10.0 : opts.bench_settle;
            c.screenshot = opts.screenshot;
            c.screenshot_generated = opts.screenshot_generated;
            c.ui_scale = opts.ui_scale;
            c.window_width = opts.window_width;
            c.window_height = opts.window_height;
            c.window_size_given = opts.window_size_given;
            c.window_position = opts.window_position;
            c.start_minimized = opts.start_minimized;
            c.display_settings = opts.client_display;
            if (opts.lighting == render::VertexLighting::None)
                log::warn("--lighting none (full-bright) is the viewer's alone; the client keeps its lighting setting");
            c.clip_plane = opts.clip_plane;
            c.auto_user = opts.user;
            c.auto_password = opts.password;
            core::wipe(opts.password); // run_client wipes c's copy once the client has it
            c.login_launch = opts.login_launch;
            core::wipe(opts.login_launch.ticket);
            c.auto_host = opts.host;
            c.auto_port = opts.port;
            c.server = opts.server;
            c.account = opts.account;
            c.auto_character = opts.character;
            c.auto_walk_seconds = opts.auto_walk;
            c.camera_distance = opts.camera_distance;
            c.watch = opts.watch;
            c.auto_target = opts.auto_target;
            c.pick_test = opts.pick_test;
            c.auto_cast = opts.auto_cast;
            c.auto_scribe = opts.auto_scribe;
            c.show_items = opts.show_items;
            c.show_stats = opts.show_stats;
            c.move_test = opts.move_test;
            c.max_fps = opts.max_fps.value_or(0);
            c.max_fps_given = opts.max_fps.has_value();
            c.load_stall_ms = opts.load_stall_ms;
            c.auto_door = opts.auto_door;
            c.watch_turn = opts.watch_turn;
            c.auto_commands = opts.auto_commands;
            c.auto_keys = opts.auto_keys;
            c.input_script = opts.input_script;
            c.abilities_test = opts.abilities_test;
            c.melee_test = opts.melee_test;
            c.auto_accept_invite = opts.auto_accept_invite;
            c.no_audio = opts.no_audio;
            c.moon_phase = opts.moon_phase;
            c.blood_moon = opts.blood_moon;
            c.aurora = opts.aurora;
            return app::run_client(c, std::move(running_claim));
        }

        std::optional<assets::Zone> zone;
        if (!opts.zone.empty()) {
            if (opts.game_dir.empty()) throw std::runtime_error("--zone needs --game-dir or EQ_GAME_DIR");
            GameDir game = open_game_dir(opts.game_dir, opts.classic_dir);
            auto t0 = std::chrono::steady_clock::now();
            zone = assets::load_zone(game, opts.zone);
            if (!opts.no_smooth_ground) {
                const auto r = assets::refine_ground(*zone);
                log::info("smoothed ground: {} triangles drawn as {}, {} curved edges, at most {:.2f} units off",
                          r.ground_triangles, r.triangles, r.curved_edges, r.max_offset);
            }
            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0);
            log::info("loaded {}: {} terrain meshes, {} objects, {} placements, {} lights in {} ms; bounds {:.0f} {:.0f} "
                      "{:.0f} to {:.0f} {:.0f} {:.0f}",
                      zone->name, zone->terrain.size(), zone->objects.size(), zone->placements.size(),
                      zone->lights.size(), ms.count(), zone->bounds_min.x, zone->bounds_min.y, zone->bounds_min.z,
                      zone->bounds_max.x, zone->bounds_max.y, zone->bounds_max.z);
        }

        platform::WindowDesc window_desc;
        if (opts.window_size_given) { // the UI demo, or a zone viewer run measured at a size (--bench, --gpu-timing)
            window_desc.width = opts.window_width;
            window_desc.height = opts.window_height;
        }
        auto& renderer = *viewer_renderer;
        if (renderer.portable()) return run_portable_viewer(opts, renderer, zone, window_desc);
        platform::Window window(window_desc);
        app::apply_window_icon(window);
        render::VkContext vk(window, opts.validation, render::load_upscaler_setting(opts.upscaler_name, platform::upscalers_dir(),
                                                                                 platform::cache_dir() / "upscalers"));
        std::filesystem::path shader_dir = platform::shaders_dir();
        if (!opts.tonemap_given) opts.scene.tonemap = render::automatic_tonemap(lighting_mode(opts));
        opts.scene.modern_lighting = opts.modern;
        vk.set_scene_options(opts.scene, shader_dir);
        if (opts.no_vsync) vk.set_vsync(render::VkContext::Vsync::Off);

        // The zone's torch and lantern flames (the placed objects' particle clouds), and the modern lighting's own
        // flames in their place and the flame meshes' (with a light for those that have none, before the zone
        // renderer takes the lights).
        GameDir zone_fx_game = open_game_dir(opts.game_dir, opts.classic_dir);
        std::unique_ptr<app::ZoneParticles> zone_particles;
        std::unique_ptr<render::FireRenderer> fire_renderer;
        if (zone) {
            zone_particles = std::make_unique<app::ZoneParticles>(vk, zone_fx_game, shader_dir, *zone);
            auto fires = assets::merge_fires(assets::placement_fires(*zone), zone_particles->fires());
            std::size_t lights = assets::add_fire_lights(*zone, fires);
            for (const auto& fire : fires) render::add_fire_sources(fire, opts.fires);
            log::info("zone fires: {} flames, {} lights added for them", fires.size(), lights);
            if (opts.modern && !opts.no_fire) fire_renderer = std::make_unique<render::FireRenderer>(vk, shader_dir);
        }

        std::unique_ptr<render::FloraRenderer> flora_renderer;
        std::uint32_t flora_drawn = 0;
        int light_pass_frames = 0; // --zone-light: the timed frames that ran the zone's light pass
        render::WorldDetail world_detail;
        render::ProbeBlend ambient_blend;
        render::AmbientProbe ambient;
        if (zone && opts.modern && opts.scene.quality.world_light) ambient = render::AmbientProbe(*zone);
        std::unique_ptr<render::ZoneRenderer> zone_renderer;
        std::shared_ptr<const render::HorizonBuild> zone_fog_build; // the land its fog field was made from
        render::ZoneFogField zone_fog_field;                        // that field
        render::PointShadows point_shadows;
        render::CoverMapState cover_state, water_state; // what the cover and water maps last showed
        render::ShadowCascadeCache shadow_cache;         // the far sun cascades kept between frames
        std::uint32_t shadow_cascades_drawn = 0;
        render::FlyCamera camera;
        if (zone) {
            const GameDir game = open_game_dir(opts.game_dir, opts.classic_dir);
            auto options = render::zone_render_options(game);
            options.land_trees = !opts.no_land_trees;
            options.terrain_cache = app::terrain_cache_path("viewer", zone->name);
            options.light_shadow_keys = true; // render::plan_point_shadows shadows this zone's lights
            zone_renderer = std::make_unique<render::ZoneRenderer>(vk, *zone, shader_dir, options);
            zone_renderer->set_hide_flames(opts.modern);
            zone_renderer->set_lod_scale(opts.tree_detail);
            zone_renderer->set_relief(!opts.no_relief);
            if (opts.modern && !opts.no_grass) {
                const int tt = opts.time_type >= 0 ? opts.time_type : (opts.sky > 0 ? 1 : 0); // as the fog below
                const auto& land = zone_renderer->horizon_build();
                assets::add_zone_flora(game, *zone, platform::flora_dir(), tt == 1 || tt == 2 || tt == 5,
                                       land ? &land->lawn : nullptr);
                if (!zone->flora.empty()) {
                    flora_renderer = std::make_unique<render::FloraRenderer>(vk, *zone, shader_dir);
                    flora_renderer->set_reach(opts.flora_distance);
                    flora_renderer->set_density(opts.grass_density / 100.0f);
                    if (opts.flora_push) {
                        const glm::vec4 push(*opts.flora_push, 6.0f);
                        flora_renderer->set_pushers(std::span<const glm::vec4>(&push, 1));
                    }
                }
            }
            const auto& s = zone_renderer->stats();
            log::info("zone renderer: {} triangles, {} draws in {} chunks, {} textures ({} missing)", s.triangles,
                      s.draws, s.chunks, s.textures, s.missing_textures);
            position_camera(camera, *zone, opts);
        }
        if (opts.yaw_deg) camera.yaw = glm::radians(*opts.yaw_deg);
        if (opts.pitch_deg) camera.pitch = glm::radians(*opts.pitch_deg);
        // --crowd: NPCs in front of the camera, drawn as the client draws its spawns. The modern lighting's frame
        // alone has the client's shadows and lighting calls to draw them with.
        std::unique_ptr<CrowdScene> crowd;
        if (zone && opts.crowd > 0) {
            if (opts.modern) crowd = make_crowd(&vk, opts, *zone, camera, shader_dir);
            else log::warn("--crowd needs --lighting modern; no crowd is drawn");
        }

        // Without a server: --zone-fog's OP_NewZone values, else the client's no-fog fallback (no fog clips:
        // 500/600 grey, density 0, so nothing fogs). The fog then runs per frame as in game (game::SceneFog).
        auto viewer_fog = viewer_fog_input(opts);
        game::SceneFog scene_fog;
        scene_fog.set_zone(viewer_fog, opts.sky > 0);
        game::ViewDistance view = game::compute_view_distance(viewer_fog, opts.clip_plane);
        std::uint8_t camera_region = 0;
        if (zone_renderer) {
            zone_renderer->set_vertex_lighting(opts.lighting);
            zone_renderer->set_classic_smooth(opts.classic_smooth);
        }

        // Sky and time of day (viewer: --sky, --time; sky 0 is an indoor zone).
        std::unique_ptr<render::SkyRenderer> sky_renderer;
        GameDir sky_game = open_game_dir(opts.game_dir, opts.classic_dir);
        auto sky_clock = viewer_clock(opts);
        if (zone && opts.sky > 0) {
            if (auto sky = assets::load_sky(open_game_dir(opts.game_dir, opts.classic_dir), opts.sky))
                sky_renderer = std::make_unique<render::SkyRenderer>(vk, *sky, shader_dir, &sky_game, opts.zone);
            if (sky_renderer) sky_renderer->set_time_scale(opts.sky_timescale);
            else
                log::warn("sky {} not found in sky.s3d", opts.sky);
        }
        app::ViewerWeather weather;
        const auto& weather_look = weather.look();
        render::HazeBlend haze_blend;
        std::unique_ptr<render::WeatherRenderer> weather_renderer;
        if (zone && opts.weather) {
            auto weather_game = open_game_dir(opts.game_dir, opts.classic_dir);
            weather_renderer = std::make_unique<render::WeatherRenderer>(vk, shader_dir);
            weather.load(*weather_renderer, weather_game, *zone, camera, *opts.weather, opts.weather_age,
                         opts.weather_stopped, opts.time_hour, opts.modern);
        }

        // --spell-effect: a spell effect's particle stages in front of the camera.
        GameDir fx_game = open_game_dir(opts.game_dir, opts.classic_dir);
        std::unique_ptr<game::ParticleSystem> fx_particles;
        std::unique_ptr<render::ParticleRenderer> fx_renderer;
        std::vector<assets::SpellEffect> fx_effects;
        game::SpellParticleSettings fx_settings;
        if (zone && opts.spell_effect > 0) {
            if (auto edd = fx_game.read("spellsnew.edd"))
                fx_particles = std::make_unique<game::ParticleSystem>(assets::parse_edd(*edd));
            if (auto eff = fx_game.read("spellsnew.eff")) fx_effects = assets::parse_spell_effects(*eff);
            const auto& ini = fx_game.client_defaults();
            auto value = [&](std::string_view key) -> std::optional<float> {
                auto v = ini.get("Defaults", key);
                if (!v || v->empty()) return std::nullopt;
                return std::strtof(v->c_str(), nullptr);
            };
            fx_settings = game::spell_particle_settings(value("SpellParticleDensity"), value("SpellParticleOpacity"));
            if (fx_particles && static_cast<std::size_t>(opts.spell_effect) < fx_effects.size())
                fx_renderer = std::make_unique<render::ParticleRenderer>(vk, fx_game, shader_dir);
            else
                log::warn("spell effect {} not available", opts.spell_effect);
        }
        double fx_next = 0.0;
        // --spell-bolt: a spell's bolt or comet from the lower left to the right of the view, every 2.5 s.
        game::SpellTable bolt_spells;
        std::unique_ptr<game::SpellProjectiles> bolts;
        std::unique_ptr<render::SpellFxRenderer> bolt_renderer;
        std::vector<render::SpellFxPiece> bolt_pieces;
        game::ProjectileStyle bolt_style;
        glm::vec3 bolt_from(0.0f), bolt_to(0.0f);
        double bolt_next = 0.0;
        if (zone && opts.spell_bolt > 0) {
            if (bolt_spells.load(fx_game))
                if (const game::SpellData* sp = bolt_spells.get(static_cast<std::uint32_t>(opts.spell_bolt)))
                    bolt_style = game::projectile_style(*sp);
            // No server here to fly a bolt spell's missile: the viewer throws the bolt itself.
            bolt_style.server_missile = false;
            if (bolt_style.form != game::ProjectileForm::None && opts.modern) {
                bolts = std::make_unique<game::SpellProjectiles>();
                bolt_renderer = std::make_unique<render::SpellFxRenderer>(vk, shader_dir);
                log::info("spell bolt {}: form {} element {}", opts.spell_bolt, static_cast<int>(bolt_style.form),
                          static_cast<int>(bolt_style.element));
            } else {
                log::warn("spell {} has no bolt or comet (or the lighting is not modern)", opts.spell_bolt);
            }
        }

        // --plate-test: name plates drawn as the client draws them (app/nameplate_layer.h) on ImGui's own layer, over
        // the zone, placed from the CPU's rays (app/plate_test.h) for the view the camera starts in (it must stand still).
        std::optional<game::CollisionMesh> plate_collision;
        std::unique_ptr<ui::ImGuiLayer> plate_ui;
        std::unique_ptr<app::NameplateLayer> plate_layer;
        std::vector<app::TestPlate> test_plates;
        if (zone && opts.plate_test) {
            plate_collision = game::CollisionMesh::build(*zone);
            plate_ui = std::make_unique<ui::ImGuiLayer>(window, vk, ui::ImGuiLayerDesc{});
            plate_layer = std::make_unique<app::NameplateLayer>(vk, shader_dir);
            plate_layer->set_depth_test(!opts.plate_plain);
            plate_layer->set_occluded_alpha(opts.plate_ghost);
        }

        // Developer UI demo (temporary until the stock UI engine, M5).
        std::unique_ptr<ui::ImGuiLayer> ui_layer;
        std::unique_ptr<app::UiDemo> ui_demo;
        if (opts.ui_demo) {
            ui::ImGuiLayerDesc desc;
            desc.scale_override = opts.ui_scale;
            ui_layer = std::make_unique<ui::ImGuiLayer>(window, vk, desc);
            ui_demo = std::make_unique<app::UiDemo>(*opts.ui_demo);
        }
        // Item icons for the demo's items screen; destroyed before the ImGui layer.
        std::unique_ptr<GameDir> icon_game;
        std::unique_ptr<ui::ItemIconCache> item_icons;
        std::unique_ptr<ui::UiTextures> modern_textures;
        if (ui_demo && !opts.game_dir.empty()) {
            icon_game = std::make_unique<GameDir>(open_game_dir(opts.game_dir, opts.classic_dir));
            item_icons = std::make_unique<ui::ItemIconCache>(vk, *icon_game);
            ui_demo->set_item_icons(item_icons.get());
            if (ui_demo->uses_modern_textures()) {
                modern_textures = std::make_unique<ui::UiTextures>(vk, *icon_game);
                ui_demo->set_modern_textures(modern_textures.get());
            }
        }

        // The zone's ambient sounds and music at the camera (audio/), the viewer's --time as the time of day.
        std::unique_ptr<GameDir> audio_game;
        std::unique_ptr<audio::AudioSystem> audio;
        if (zone) {
            Config config;
            config.load(default_config_path());
            audio_game = std::make_unique<GameDir>(open_game_dir(opts.game_dir, opts.classic_dir));
            audio = std::make_unique<audio::AudioSystem>(*audio_game, audio::load_audio_settings(config), !opts.no_audio);
            audio->set_zone(opts.zone);
            audio->set_hour(static_cast<int>(opts.time_hour <= 0.0f ? opts.time_hour + 24.0f : opts.time_hour));
        }

        auto start = std::chrono::steady_clock::now();
        auto last = start;
        double title_timer = 0.0;
        int frames_since_title = 0;
        // With --frames, the mean frame time over all but the first quarter of the frames (loading, the pipeline
        // cache and the swapchain settle in those).
        const int timed_from = opts.frames / 4;
        auto timed_start = start;
        render::ZoneDrawn drawn; // the last frame's
        int generated_frames = 0; // frame generation's in-between frames presented in the timed frames
        // --gpu-timing: each pass's GPU time summed over the timed frames read back, in the order first seen.
        std::vector<std::pair<const char*, double>> gpu_totals;
        std::uint64_t gpu_serial = vk.gpu_sections_serial(), gpu_frames = 0;
        app::FrameBench bench(opts.bench_frames, opts.bench_settle < 0.0 ? 2.0 : opts.bench_settle);
        app::PresentInterval bench_present;
        bool crowd_waited = false; // the last frame was one of --crowd's wait
        for (int frame = 0; window.poll_events(); ++frame) {
            // --crowd: the frames count from when it is dressed, so --frames, --bench and the timing see it whole.
            if (crowd && crowd->dressing) frame = 0;
            // While it dresses, the scene stands still too (the clock and dt held at 0, below), so the first timed
            // frame is the same moment in every run however long the wait took. What counts its own frames starts
            // over once the wait is done: the kept sun cascades, the clouds' history, the temporal upscaler's.
            const bool crowd_waiting = crowd && crowd->dressing;
            if (crowd_waited && !crowd_waiting) {
                shadow_cache = render::ShadowCascadeCache{};
                if (sky_renderer) sky_renderer->reset_cloud_history();
                vk.reset_history();
            }
            crowd_waited = crowd_waiting;
            if (opts.frames && frame == timed_from) timed_start = std::chrono::steady_clock::now();
            if (opts.frames && frame >= opts.frames) {
                double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - timed_start).count();
                if (frame > timed_from)
                    log::info("frame time: {:.3f} ms mean over frames {}..{} ({:.0f} fps); the last drew {} zone "
                              "triangles in {} calls, {} into shadows in {} calls",
                              ms / (frame - timed_from), timed_from, frame - 1, 1000.0 * (frame - timed_from) / ms,
                              drawn.triangles, drawn.calls, drawn.shadow_triangles, drawn.shadow_calls);
                if (const std::string fsr3 = vk.fsr3_timing(); !fsr3.empty()) log::info("FSR 3.1 GPU time: {}", fsr3);
                if (gpu_frames > 0) {
                    double total = 0.0;
                    for (const auto& [name, sum] : gpu_totals) {
                        log::info("gpu pass: {:.3f} ms {}", sum / static_cast<double>(gpu_frames), name);
                        total += sum;
                    }
                    log::info("gpu pass: {:.3f} ms in all, mean over {} frames", total / static_cast<double>(gpu_frames),
                              gpu_frames);
                } else if (opts.gpu_timing) {
                    log::info("gpu pass: no frames timed (the GPU cannot time, or too few frames)");
                }
                if (vk.frame_gen_active())
                    log::info("frame generation: {} in-between frames presented in frames {}..{}", generated_frames,
                              timed_from, frame - 1);
                if (flora_renderer) log::info("flora: the last frame drew {} plants", flora_drawn);
                if (zone_renderer && opts.scene.zone_light != render::ZoneLightRate::Off)
                    log::info("zone light pass: ran in {} of frames {}..{}; the last weighing {:.2f} lamps a pixel",
                              light_pass_frames, timed_from, frame - 1, zone_renderer->light_work_weighed());
                if (crowd) crowd->log_time();
                break;
            }
            if (opts.screenshot_generated && !opts.screenshot.empty() && opts.frames && frame == opts.frames - 2) {
                // The real frame before the in-between one (FILE_prev; the last frame saves FILE and FILE_real).
                std::filesystem::path prev = opts.screenshot;
                prev.replace_filename(prev.stem().string() + "_prev" + prev.extension().string());
                vk.request_screenshot(prev);
            }
            if (!opts.screenshot.empty() && opts.frames && frame == opts.frames - 1) {
                vk.screenshot_generated(opts.screenshot_generated);
                vk.request_screenshot(opts.screenshot);
            }
            bool ui_keys = ui_layer && ui_layer->wants_keyboard();
            bool ui_mouse = ui_layer && ui_layer->wants_mouse();
            if (window.input().was_pressed(platform::Key::Escape) && !ui_keys) break;

            auto now = std::chrono::steady_clock::now();
            float dt = std::chrono::duration<float>(now - last).count();
            last = now;
            if (crowd_waiting) start = now; // the viewer's clock starts when the wait ends
            double t = std::chrono::duration<double>(now - start).count();
            // The viewer's zone is loaded before the loop: ready from the first frame (whose time is the load's).
            const auto presented = vk.last_present();
            if (bench.add(frame > 0, t, bench_present.update(presented.count, presented.at))) {
                log::info("{}", app::bench_line(opts.zone, app::bench_stats(bench.times()), app::bench_memory(vk)));
                if (crowd) crowd->log_time();
                break;
            }
            if (opts.frame_dt > 0.0f) {
                dt = opts.frame_dt;
                t = frame * static_cast<double>(opts.frame_dt);
            }
            if (crowd_waiting) dt = 0.0f; // nothing animates, moves, fades or flies while the crowd dresses
            // While the camera is being dragged the UI must not take the mouse.
            // A timed run (--frames: a test, a screenshot) takes no input: what the person at the computer types or
            // moves while the window has the focus would move the camera.
            if (!opts.frames && !opts.bench_frames)
                update_camera(camera, window, dt, !ui_mouse || window.input().right_button, !ui_keys);
            camera.position += opts.fly * dt;
            camera.yaw += glm::radians(opts.pan) * dt;

            if (ui_layer) {
                ui_layer->new_frame();
                ui_demo->draw({dt, opts.zone, camera.position.x, camera.position.y, camera.position.z,
                               glm::degrees(camera.yaw), &window.input()});
                if (ui_demo->quit_requested()) break;
            }

            title_timer += dt;
            ++frames_since_title;
            if (title_timer >= 0.5) {
                window.set_title(std::format("Hailstone {}  {:.0f} fps  pos {:.0f} {:.0f} {:.0f}", opts.zone,
                                             frames_since_title / title_timer, camera.position.x, camera.position.y,
                                             camera.position.z));
                title_timer = 0.0;
                frames_since_title = 0;
            }

            if (audio) {
                audio->set_listener(camera.position, camera.yaw);
                audio->update(static_cast<std::uint32_t>(t * 1000.0) + 1);
            }
            if (zone_particles) zone_particles->update(dt, camera.position);
            if (fx_renderer) {
                if (t >= fx_next) {
                    fx_next = t + 4.0;
                    glm::vec3 fwd(std::cos(camera.yaw) * std::cos(camera.pitch), std::sin(camera.yaw) * std::cos(camera.pitch),
                                  std::sin(camera.pitch));
                    game::StageActor at{1, camera.position + fwd * 25.0f, 100, 6.0f};
                    const auto& fx = fx_effects[static_cast<std::size_t>(opts.spell_effect)];
                    for (int stage : {0, 2})
                        for (const auto& r : game::spawn_stage_emitters(fx, stage, 1, &at, &at, at.position, 3000, fx_settings))
                            fx_particles->create(r);
                    log::info("spell effect {} ({}): {} emitters", opts.spell_effect, fx.name, fx_particles->emitters().size());
                }
                fx_particles->update(dt, {});
                fx_renderer->prepare(*fx_particles);
            }
            if (bolts) {
                glm::vec3 fwd(std::cos(camera.yaw) * std::cos(camera.pitch), std::sin(camera.yaw) * std::cos(camera.pitch),
                              std::sin(camera.pitch));
                glm::vec3 right = glm::normalize(glm::cross(fwd, glm::vec3(0.0f, 0.0f, 1.0f)));
                if (t >= bolt_next) {
                    bolt_next = t + 2.5;
                    bolt_from = camera.position + fwd * 14.0f - right * 6.0f - glm::vec3(0.0f, 0.0f, 3.0f);
                    bolt_to = camera.position + fwd * 75.0f + right * 8.0f - glm::vec3(0.0f, 0.0f, 2.0f);
                    bolts->landed(static_cast<std::uint32_t>(opts.spell_bolt), bolt_style, 1, 2, t,
                                  glm::length(bolt_to - bolt_from));
                }
                game::ProjectileWorld bw;
                bw.hands = [&](std::uint32_t id, const glm::vec3&) -> std::optional<glm::vec3> {
                    return id == 1 ? std::optional<glm::vec3>(bolt_from) : std::nullopt;
                };
                bw.chest = [&](std::uint32_t id) -> std::optional<glm::vec3> {
                    return id == 2 ? std::optional<glm::vec3>(bolt_to) : std::nullopt;
                };
                bw.feet = [&](std::uint32_t id) -> std::optional<glm::vec3> {
                    return id == 2 ? std::optional<glm::vec3>(bolt_to - glm::vec3(0.0f, 0.0f, 3.0f)) : std::nullopt;
                };
                bolts->update(t, bw);
                bolt_pieces.clear();
                app::projectile_pieces(*bolts, t, bolt_pieces);
            }
            float sky_hour = sky_clock.hour(t);
            if (weather_renderer && !crowd_waiting) weather.update(t, dt, camera);
            const float moon_phase = opts.moon_phase >= 0.0f ? opts.moon_phase : 0.5f;
            const float blood_moon = std::max(opts.blood_moon, 0.0f);
            const auto fog_frame = viewer_environment(scene_fog, sky_hour, opts, zone, camera, camera_region);
            view = fog_frame.view;
            vk.set_gpu_timing(opts.gpu_timing);
            auto f = vk.begin_frame_commands();
            if (!f) {
                if (ui_layer) ui_layer->end_frame_without_render();
                continue;
            }
            int width = static_cast<int>(f->extent.width), height = static_cast<int>(f->extent.height);
            // The modern mode draws further, into its haze (render::modern_view).
            render::ModernView modern_view{view, 0.0f};
            const std::uint8_t time_type = viewer_fog.time_type;
            const bool outdoor = time_type == 1 || time_type == 2 || time_type == 5;
            render::HazeTarget haze; // as the client's (render/atmosphere.h)
            if (opts.modern) {
                const render::Daylight sun = render::daylight(sky_hour, true, moon_phase, blood_moon);
                haze = haze_blend.update(render::haze_target(view, opts.view_distance, fog_frame.sky, outdoor,
                                                             sky_renderer != nullptr && fog_frame.sky, sun.to_sun,
                                                             weather_look.storm, weather_look.snowing,
                                                             render::horizon_open_below(zone->name)),
                                         dt);
                modern_view = render::modern_view(view, opts.view_distance, haze.extend);
            }
            const game::ViewDistance& draw_view = modern_view.view;
            glm::vec4 horizon_haze(0.0f);
            render::SceneLighting frame_lighting{}; // the modern lighting as the zone took it, for the fire and particles
            render::CoverMap cover;
            bool covering = false;
            std::optional<glm::vec3> water_color; // under water (render::set_underwater)
            std::optional<render::ZoneFogView> zone_fog; // the fog past the zone's edge (render/zone_fog.h)
            if (zone_renderer) {
                // The lighting and the shadow cascades come before the scene.
                auto scene_light = viewer_light(viewer_fog, sky_hour, *zone, fog_frame);
                zone_renderer->set_scene_light(scene_light);
                zone_renderer->stream_textures(*f, camera.position);
                // The zone objects that play their own animation, on the viewer's clock (from its start).
                zone_renderer->set_animation_time(static_cast<std::uint64_t>(std::max(t, 0.0) * 1000.0));
                if (zone_renderer->set_shadow_time(t)) shadow_cache.invalidate();
                if (opts.modern) {
                    // The capture tools' label of each timed pass (VkContext::gpu_pass), closed by its mark.
                    vk.gpu_pass(*f, "frame start, uploads");
                    // --crowd, in the client's order: animated before the lighting, posed once the point shadows'
                    // reach is known, then lit.
                    if (crowd) crowd->animate(vk, camera, view, dt);
                    std::uint8_t tt = viewer_fog.time_type;
                    // --spell-effect: its glow lights the zone (game::particle_lights).
                    std::vector<game::LightSource> glows;
                    if (fx_particles && fx_renderer)
                        glows = game::particle_lights(
                            *fx_particles, [&](const std::string& texture) { return fx_renderer->texture_color(texture); },
                            8, camera.position);
                    if (bolts)
                        for (const auto& l : app::projectile_lights(*bolts, t, 6, camera.position)) glows.push_back(l);
                    render::Daylight sky = render::daylight(sky_hour, tt == 1 || tt == 2 || tt == 5, moon_phase, blood_moon);
                    render::apply_storm(sky, weather_look.storm);
                    auto lighting = viewer_lighting(*zone, crowd.get(), scene_light, camera.position, glows, sky,
                                                    render::kMaxSceneLights);
                    bool shadows = vk.shadows_enabled() && sky.light != glm::vec3(0.0f);
                    if (shadows) {
                        shadow_cache.set_enabled(vk.scene_options().shadow_keep);
                        render::ShadowCamera shadow_view = camera.shadow_camera(width, height);
                        shadow_view.jitter_ndc = vk.projection_jitter();
                        auto cascades = render::fit_shadow_cascades(shadow_view, sky.to_light,
                                                                    std::min(render::kShadowDistance, draw_view.far_plane),
                                                                    render::kShadowCasterReach, vk.shadow_size(),
                                                                    shadow_cache.padding());
                        shadow_cascades_drawn = shadow_cache.plan(
                            cascades, sky.to_light, vk.shadow_size(),
                            render::cover_contents(zone_renderer->id(), vk.shadow_generation(), 0));
                        render::set_shadows(lighting, cascades, vk.shadow_size(), camera.position, camera.forward());
                        vk.set_shadow_scissors(cascades.scissor);
                    }
                    if (assets::is_water_type(camera_region)) {
                        water_color = render::underwater_color(sky);
                        render::set_underwater(lighting, camera.position, *water_color);
                    } else {
                        render::set_haze_linear(lighting, camera.position, haze.length,
                                                render::lightning_haze(haze.color, weather_look.flash, weather_look.storm));
                        if (outdoor && !opts.no_zone_fog) {
                            const glm::mat4 v = camera.view();
                            render::ZoneFogView fog;
                            fog.camera = camera.position;
                            fog.right = glm::vec3(v[0][0], v[1][0], v[2][0]);
                            fog.up = glm::vec3(v[0][1], v[1][1], v[2][1]);
                            fog.forward = -glm::vec3(v[0][2], v[1][2], v[2][2]);
                            fog.color = glm::vec3(lighting.haze_color);
                            fog.glow = glm::vec3(lighting.light) * (lighting.haze.w * 0.25f);
                            fog.to_sun = glm::vec3(lighting.to_light);
                            fog.time = static_cast<float>(t);
                            fog.camera_past = zone_fog_field.distance_at(glm::vec2(camera.position));
                            zone_fog = fog;
                        }
                    }
                    render::set_screen(lighting, camera.ao_view(width, height, draw_view.far_plane).near_plane,
                                       draw_view.far_plane, f->extent.width, f->extent.height, t);
                    render::set_weather(lighting, weather_look);
                    if (opts.scene.quality.world_light)
                        lighting.probe = ambient_blend.update(ambient.sample(camera.position), dt);
                    world_detail.update(lighting, ambient, camera.position, opts.scene.quality, outdoor, dt);
                    lighting.wind = render::wind_at(t, weather_look.storm);
                    covering = vk.shadows_enabled() && weather_renderer != nullptr;
                    const bool watering = vk.shadows_enabled() && zone_renderer->has_water();
                    if (covering || watering) {
                        cover = render::fit_cover_map(camera.position, vk.shadow_size());
                        render::set_cover(lighting, cover, covering, watering);
                    }
                    if (!render::horizon_open_below(zone->name))
                        horizon_haze = glm::vec4(glm::vec3(lighting.haze_color), 1.0f);
                    std::vector<std::uint32_t> point_builds;
                    if (vk.point_shadow_slots() > 0) {
                        // --spell-effect's glow casts shadows as a spell's does in the client.
                        render::DynamicShadowLights moving;
                        moving.spells = glows;
                        render::sync_point_shadows(point_shadows, vk);
                        point_shadows.set_dynamic(moving, camera.position);
                    }
                    if (vk.point_shadow_slots() > 0)
                        point_builds = crowd ? point_shadows.update(zone->lights, camera.position, dt)
                                             : render::plan_point_shadows(point_shadows, vk, zone->lights,
                                                                          camera.position, dt, nullptr, lighting);
                    if (crowd) {
                        // plan_point_shadows in the client's two halves: the crowd is posed between them, so the
                        // lights with characters in reach take live cubes (render/point_shadow_pass.h).
                        const auto reach = vk.point_shadow_slots() > 0 && !shadows
                                               ? point_shadows.caster_reach(zone->lights)
                                               : render::PointShadowReach{};
                        crowd->pose(*f, camera.projection(width, height, draw_view.far_plane) * camera.view(), shadows,
                                    reach);
                        if (vk.point_shadow_slots() > 0)
                            render::apply_point_shadows(point_shadows, vk, zone->lights, camera.position,
                                                        crowd->actors.get(), lighting, nullptr,
                                                        zone_renderer->shadow_texture_ms());
                    }
                    zone_renderer->update_ray_light(*f, lighting);
                    zone_renderer->set_lighting(lighting);
                    zone_renderer->share_light_grid(*f);
                    frame_lighting = lighting;
                    if (crowd) {
                        crowd->light(*f, lighting, camera.position, dt, t);
                        crowd->end_frame(!opts.frames || frame >= timed_from);
                    }
                    vk.gpu_mark(*f, "frame start, uploads");
                    vk.gpu_pass(*f, "light shadows");
                    if (vk.point_shadow_slots() > 0)
                        render::draw_point_shadows(vk, *f, point_shadows, zone->lights, point_builds, *zone_renderer,
                                                   crowd ? crowd->actors.get() : nullptr);
                    vk.gpu_mark(*f, "light shadows");
                    vk.gpu_pass(*f, "sun shadows");
                    if (!shadows) shadow_cache.invalidate();
                    if (shadows)
                        for (std::uint32_t c = 0; c < render::kShadowCascades; ++c) {
                            if (!(shadow_cascades_drawn & (1u << c))) continue;
                            const render::DebugLabel label(f->cmd, render::shadow_layer_label(c));
                            vk.begin_shadow_cascade(*f, c);
                            zone_renderer->draw_shadow(*f, c);
                            if (crowd) crowd->actors->draw_shadow(*f, c);
                            vk.end_shadow_cascade(*f);
                        }
                    vk.gpu_mark(*f, "sun shadows");
                    vk.gpu_pass(*f, "cover and water maps");
                    // Each map only when what it shows has changed (render/cover_map.h).
                    const std::uint64_t contents =
                        render::cover_contents(zone_renderer->id(), vk.shadow_generation(), 0);
                    const bool draw_cover = render::cover_map_stale(
                        cover_state, covering, cover, contents,
                        covering && zone_renderer->map_moves(render::kCoverLayer));
                    const bool draw_water = render::cover_map_stale(
                        water_state, watering, cover, contents,
                        watering && zone_renderer->map_moves(render::kWaterLayer));
                    for (std::uint32_t layer : {render::kCoverLayer, render::kWaterLayer}) {
                        if (!(layer == render::kCoverLayer ? draw_cover : draw_water)) continue;
                        const render::DebugLabel label(f->cmd, render::shadow_layer_label(layer));
                        vk.begin_shadow_cascade(*f, layer);
                        zone_renderer->draw_shadow(*f, layer);
                        vk.end_shadow_cascade(*f);
                    }
                    vk.gpu_mark(*f, "cover and water maps");
                }
            }
            // The sky this frame; its volumetric clouds are marched before the scene begins (as the client).
            render::SkyFrame sky_frame{sky_hour, t, horizon_haze};
            vk.gpu_pass(*f, "sky prepare (clouds)");
            if (zone_renderer && opts.modern) {
                render::Daylight day = render::daylight(sky_hour, true, moon_phase, blood_moon);
                render::apply_storm(day, weather_look.storm);
                sky_frame.atmosphere = !render::horizon_open_below(zone->name);
                sky_frame.mirror_below = !sky_frame.atmosphere;
                if (outdoor && !opts.no_horizon && !water_color && zone_renderer->horizon_build()) {
                    sky_frame.skyline = &zone_renderer->horizon_build()->skyline;
                    sky_frame.eye = camera.position;
                    sky_frame.haze_length = haze.length;
                }
                sky_frame.to_sun = day.to_sun;
                sky_frame.to_moon = day.to_moon;
                sky_frame.blood_moon = day.blood_moon;
                sky_frame.aurora = std::max(opts.aurora, 0.0f);
                sky_frame.cloud_light = render::cloud_light(day);
                sky_frame.storm = weather_look.storm;
                sky_frame.flash = weather_look.flash;
                sky_frame.volumetric_clouds = !opts.no_clouds;
                sky_frame.to_light = day.to_light;
                sky_frame.light = day.light;
                sky_frame.sky_light = day.sky;
                if (sky_renderer && fog_frame.sky)
                    sky_renderer->prepare(*f, camera.projection(width, height, draw_view.far_plane), camera.view(),
                                          sky_frame);
            }
            vk.gpu_mark(*f, "sky prepare (clouds)");
            // The plain camera first: begin_scene hands it to the scene's shaders for their own motion.
            if (zone_renderer) vk.set_temporal_view(camera.view(), camera.projection(width, height, draw_view.far_plane));
            if (zone_renderer && opts.modern) {
                const auto projection = camera.projection(width, height, draw_view.far_plane);
                zone_renderer->prepare_reflection(*f, render::jittered(projection, vk.projection_jitter()) * camera.view(),
                                                  camera.position, sky_renderer && fog_frame.sky
                                                                       ? sky_renderer->cloud_shade() : VkDescriptorImageInfo{});
            }
            vk.begin_scene(*f, glm::vec4(water_color                                               ? *water_color
                                         : opts.modern && render::horizon_open_below(zone->name) ? render::open_sky_below(render::daylight(sky_hour, true, moon_phase, blood_moon).to_sun)
                                                                                                 : view.fog_color,
                                         1.0f));
            if (zone_renderer && opts.modern) {
                vk.set_ao_view(camera.ao_view(width, height, draw_view.far_plane));
                if (zone_renderer->horizon_build() != zone_fog_build) {
                    zone_fog_build = zone_renderer->horizon_build();
                    zone_fog_field =
                        zone_fog_build ? render::zone_fog_field(zone_fog_build->field) : render::ZoneFogField{};
                    const render::ZoneFogField& field = zone_fog_field;
                    if (field.valid())
                        log::info("the zone's fog: {} x {} squares from ({:.0f}, {:.0f}), floor {:.0f} to {:.0f}; at the "
                                  "camera {:.0f} past the zone's terrain, its floor {:.0f}",
                                  field.nx, field.ny, field.lo.x, field.lo.y, field.floor_lo,
                                  field.floor_lo + field.floor_range, field.distance_at(glm::vec2(camera.position)),
                                  field.floor_at(glm::vec2(camera.position)));
                    vk.set_zone_fog_field(field);
                }
                if (zone_fog) vk.set_zone_fog(*zone_fog);
                const render::Daylight day = render::daylight(sky_hour, outdoor, moon_phase, blood_moon);
                const auto g = render::color_grade(day, outdoor, render::linear_color(view.fog_color), weather_look.storm);
                vk.set_color_grade(world_detail.grade(glm::vec4(g.tint, g.saturation),
                                                       render::linear_color(view.fog_color)));
                if (fog_frame.sky) {
                    render::Daylight sun = render::daylight(sky_hour, true, moon_phase, blood_moon);
                    render::apply_storm(sun, weather_look.storm);
                    glm::mat4 vp = camera.projection(width, height, draw_view.far_plane) * camera.view();
                    render::SunShafts shafts = render::sun_shafts_for(vp, sun.to_sun, sun.light * 0.35f);
                    shafts.strength *= 1.0f - weather_look.storm;
                    vk.set_sun_shafts(shafts);
                }
            }
            if (zone_renderer) {
                // Drawn through the temporal upscaler's jitter (none without it), which follows the plain view.
                const glm::mat4 plain_proj = camera.projection(width, height, draw_view.far_plane);
                glm::mat4 proj = hailstone::render::jittered(plain_proj, vk.projection_jitter());
                glm::mat4 vp = proj * camera.view();
                const bool sky_drawn = sky_renderer && fog_frame.sky;
                const bool backdrop_drawn = water_color || (opts.modern && !sky_drawn);
                const auto draw_background = [&] {
                    if (sky_drawn) sky_renderer->draw(*f, proj, camera.view(), sky_frame);
                    // As the client: the modern haze where no sky is drawn; under water, the water.
                    if (backdrop_drawn) zone_renderer->draw_backdrop(*f, vp);
                };
                // Classic draws all zone parts together; WLD details can blend over uncovered samples. Under such
                // details the background follows the pre-pass where it ran, else comes first (as the client).
                const bool background_after_prepass = opts.modern && zone_renderer->background_after_prepass();
                const bool background_first =
                    !opts.modern || (zone_renderer->opaque_blends_background() && !background_after_prepass);
                if (opts.modern) vk.gpu_pass(*f, "sky");
                if (background_first) draw_background();
                // The land round an outdoor zone, under an open sky or none (not the planes' painted skies).
                const bool distant = opts.modern && outdoor && !opts.no_horizon &&
                                     (!sky_renderer || sky_renderer->has_atmosphere());
                zone_renderer->set_distant(distant);
                if (flora_renderer) flora_renderer->set_distant(distant);
                if (opts.modern) {
                    // The water reads the opaque world (VkContext::begin_translucent).
                    vk.gpu_mark(*f, "sky");
                    vk.gpu_pass(*f, "zone depth prepass");
                    zone_renderer->draw_depth(*f, vp, camera.position, draw_view, t);
                    vk.gpu_mark(*f, "zone depth prepass");
                    if (zone_renderer->gpu_visibility()) zone_renderer->cull_opaque(*f);
                    if (background_after_prepass) {
                        vk.gpu_pass(*f, "sky");
                        draw_background();
                        vk.gpu_mark(*f, "sky");
                    }
                    // As the client: over the pre-pass the zone is coloured after the characters
                    // (ZoneRenderer::colour_after_opaque).
                    const bool zone_late = zone_renderer->colour_after_opaque();
                    const auto draw_zone = [&] {
                        // The zone's light first where it has a pass of its own (--zone-light).
                        if (zone_renderer->draw_light(*f, vp, camera.position, draw_view, t) && frame >= timed_from)
                            ++light_pass_frames;
                        vk.gpu_pass(*f, "zone");
                        zone_renderer->draw(*f, vp, camera.position, draw_view, t, render::ZonePhase::Opaque);
                        vk.gpu_mark(*f, "zone");
                    };
                    if (!zone_late) draw_zone();
                    if (crowd) {
                        // Their blended and additive parts wait for the flora (ActorPhase), as in the client.
                        vk.gpu_pass(*f, "actors");
                        crowd->actors->draw_prepared(*f, vp, camera.position, draw_view, render::ActorPhase::Opaque);
                        vk.gpu_mark(*f, "actors");
                    }
                    if (zone_late) draw_zone();
                    vk.gpu_pass(*f, "flora");
                    if (flora_renderer) flora_drawn = flora_renderer->draw(*f, vp, camera.position, t, frame_lighting, true);
                    vk.gpu_mark(*f, "flora");
                    // Before the colour copy (water reflects the sky) and every translucent draw.
                    vk.gpu_pass(*f, "sky");
                    if (!background_first && !background_after_prepass) draw_background();
                    vk.gpu_mark(*f, "sky");
                    vk.begin_translucent(*f, zone_renderer->water_in_view(vp));
                    if (crowd) {
                        vk.gpu_pass(*f, "depth copy, actors translucent");
                        crowd->actors->draw_prepared(*f, vp, camera.position, draw_view,
                                                     render::ActorPhase::Translucent);
                        vk.gpu_mark(*f, "depth copy, actors translucent");
                    }
                    vk.gpu_pass(*f, "depth copy, translucent");
                    zone_renderer->draw(*f, vp, camera.position, draw_view, t, render::ZonePhase::Translucent);
                    vk.gpu_mark(*f, "depth copy, translucent");
                } else {
                    zone_renderer->draw(*f, vp, camera.position, draw_view, t);
                }
                vk.gpu_pass(*f, "particles, fire, weather");
                if (zone_particles)
                    zone_particles->draw(*f, vp, camera.view(), opts.modern ? render::kParticleGlow : 1.0f, !opts.modern,
                                         opts.modern ? &frame_lighting : nullptr);
                if (fire_renderer && opts.modern)
                    fire_renderer->draw(*f, vp, camera.position, t, opts.fires, frame_lighting, 1500.0f,
                                        render::kParticleGlow);
                if (bolt_renderer)
                    bolt_renderer->draw(*f, vp, camera.position, t, bolt_pieces, frame_lighting, render::kParticleGlow);
                if (fx_renderer)
                    fx_renderer->draw(*f, vp, camera.view(), *fx_particles, opts.modern ? render::kParticleGlow : 1.0f, {},
                                      opts.modern ? &frame_lighting : nullptr);
                if (weather_renderer)
                    weather_renderer->draw(*f, vp, camera.position, camera.forward(),
                                           2.0f / (static_cast<float>(std::max(1, width)) * proj[0][0]),
                                           weather.particles(), 1.0f,
                                           opts.modern ? render::kModernPrecipitation : render::kClassicPrecipitation);
                vk.gpu_mark(*f, "particles, fire, weather");
            }
            if (plate_ui && frame >= 3) {
                plate_ui->new_frame();
                const ImVec2 disp = ImGui::GetIO().DisplaySize;
                const glm::vec2 scale(disp.x / static_cast<float>(width), disp.y / static_cast<float>(height));
                const std::string name = "TEST PLATE 00", line = "(a second line)";
                if (test_plates.empty()) {
                    app::ViewRays rays;
                    const auto ao = camera.ao_view(width, height, draw_view.far_plane);
                    rays.position = camera.position;
                    rays.forward = camera.forward();
                    rays.right = camera.right();
                    rays.up = glm::cross(rays.right, rays.forward);
                    rays.tan_half_x = ao.tan_half_x;
                    rays.tan_half_y = ao.tan_half_y;
                    rays.width = width;
                    rays.height = height;
                    rays.far_plane = draw_view.far_plane;
                    const ImVec2 ns = ImGui::CalcTextSize(name.c_str()), ls = ImGui::CalcTextSize(line.c_str());
                    const float bw = std::max(ns.x, ls.x) / scale.x, bh = ns.y * 2.0f / scale.y;
                    test_plates = app::make_test_plates(*plate_collision, rays, 5, 3, bw, bh);
                    static constexpr const char* kinds[] = {"front", "behind", "partial"};
                    for (const auto& p : test_plates)
                        log::info("test plate {} {} {} {} {} {}", p.id, kinds[static_cast<int>(p.kind)],
                                  static_cast<int>(p.top_middle.x - bw * 0.5f), static_cast<int>(p.top_middle.y),
                                  static_cast<int>(p.top_middle.x + bw * 0.5f), static_cast<int>(p.top_middle.y + bh));
                }
                plate_layer->begin(*f, ImGui::GetBackgroundDrawList(), glm::vec4(0.0f, 0.0f, disp.x, disp.y), camera.near_plane,
                                   draw_view.far_plane, ImGui::GetTime());
                for (const auto& tp : test_plates) {
                    app::NameplateText plate;
                    plate.pos = tp.top_middle * scale;
                    plate.depth = tp.depth;
                    plate.name = name;
                    plate.lines = {line};
                    plate.color = IM_COL32(255, 0, 255, 255);
                    plate_layer->draw(plate);
                }
                plate_ui->render(*f);
            }
            if (ui_layer) ui_layer->render(*f);
            const auto outcome = vk.end_frame(*f);
            if (opts.frames && frame >= timed_from && outcome.generated) ++generated_frames;
            // The frames read back since (a frame or two behind), from the timed ones on.
            if (vk.gpu_sections_serial() != gpu_serial) {
                gpu_serial = vk.gpu_sections_serial();
                if (opts.frames && frame >= timed_from + 2) {
                    ++gpu_frames;
                    for (const auto& s : vk.gpu_sections()) {
                        auto it = std::find_if(gpu_totals.begin(), gpu_totals.end(),
                                               [&](const auto& e) { return e.first == s.name; });
                        if (it == gpu_totals.end()) gpu_totals.emplace_back(s.name, s.ms);
                        else it->second += s.ms;
                    }
                }
            }
            if (zone_renderer) drawn = zone_renderer->take_drawn();
        }
        return 0;
    } catch (const std::exception& e) {
        log::error("{}", e.what());
        if (error_dialog) {
            const auto overlays = app::loaded_overlays(platform::loaded_dll);
            platform::show_error_box("Hailstone", app::startup_error_text(e.what(), log_written, overlays));
        }
        return 1;
    }
}
