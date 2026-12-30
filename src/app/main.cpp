#include <algorithm>
#include <chrono>
#include <charconv>
#include <cmath>
#include <cstdint>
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
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "app/addon_install.h"
#include "app/client_app.h"
#include "app/login_startup.h"
#include "app/display_flags.h"
#include "app/frame_pace.h"
#include "app/update_install.h"
#include "app/updater.h"
#include "app/viewer_crowd.h"
#include "mq/lua_mq.h"
#include "core/build_info.h"
#include "app/model_batch.h"
#include "app/model_viewer.h"
#include "app/startup_error.h"
#include "app/overlay_warning.h"
#include "app/ui_demo.h"
#include "game/spells.h"
#include "assets/mesh_tangents.h"
#include "assets/texture_overrides.h"
#include "core/ascii_case.h"
#include "core/asset_folder.h"
#include "core/path_utf8.h"
#include "core/config.h"
#include "core/file_writer.h"
#include "core/extensions.h"
#include "core/game_dir.h"
#include "core/log.h"
#include "core/profile.h"
#include "core/wipe.h"
#include "core/worker_pool.h"
#include "game/scene_fog.h"
#include "game/option_commands.h"
#if defined(__EMSCRIPTEN__)
#include "core/program_thread.h"
#include "platform/web/launcher_folder.h"
#include "platform/web/picked_folder.h"
#endif
#include "render/actor_surface.h"
#include "render/scene_lighting.h"
#include "core/old_ui_settings.h"
#include "platform/crash_log.h"
#include "platform/message_box.h"
#include "platform/paths.h"
#include "platform/shared_library.h"
#include "platform/process.h"
#include "platform/window.h"
#include "render/renderer_choice.h"
#include "core/ini_file.h"
#include "app/zone_viewer.h"
#include "render/temporal.h"

namespace {

struct Options : hailstone::app::viewer::Options {
    std::string renderer;
    int loss_frame = 0;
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
    hailstone::app::ModelViewerOptions model; // --model viewer; active when model.codes is not empty
    hailstone::app::ModelBatchOptions batch;  // --model-batch; active when batch.jobs is not empty
};

void usage() {
    std::printf(
        "usage: hailstone [options]\n"
        "Without --zone or --ui-demo, runs the client: log in, pick a server and a character, play.\n"
        "  --game-dir DIR     folder containing your game files (default: $EQ_GAME_DIR; the client:\n"
        "                     else the folder chosen in its asset-folder picker, hailstone.ini assets.path)\n"
        "  --classic-dir DIR  another game folder for classic zones missing from the current files\n"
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
        "  --msaa N           samples per pixel (1, 2, 4, 8; the viewer: 4)\n"
        "  --smaa [PRESET]    SMAA 1x on the final picture: low, medium, high (the default) or ultra, or off;\n"
        "                     only with --msaa 1 and no temporal upscaler (render/smaa.h); with --lighting modern on\n"
        "                     Vulkan it also averages the far ground and buildings over about 16 frames\n"
        "  --no-far-steady    viewer: SMAA without that average (its calm distance), to compare pictures and time\n"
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
        "  --tile-off PARTS   leave out parts of the drawing for tile memory (/debug_tile_memory's words, in quotes)\n"
        "  --actor-lamps MODE Character Lamp Light: exact (every zone lamp at every pixel; the viewer's\n"
        "                     default) or fast (the far lamps without a shadow once per character; the\n"
        "                     game's default; --lighting modern; render/actor_lamps.h)\n"
        "  --no-relief        a texture pack's height maps not drawn in relief (--lighting modern)\n"
        "  --gpu-timing       viewer, with --frames: log each pass's mean GPU time over the timed frames\n"
        "  --bloom N          bloom strength 0..1 (--lighting modern; default 0.5)\n"
        "  --render-scale P   draw the 3D view at P percent of its size (33..100) and upscale it (--upscaler)\n"
        "  --sharpness N      FSR 1's sharpening below a render scale of 100, 0..1 (default 0.5)\n"
        "  --upscaler NAME    fsr1 (spatial, below a render scale of 100), fast (Vulkan: fsr1 with a bilinear upscale),\n"
        "                     taa (temporal, MSAA off), fsr3 (AMD FSR 3.1)\n"
        "                     or an upscaler provider's name (an add-on in upscalers/<name>/, or with\n"
        "                     --renderer metal: metalfx)\n"
        "  --frame-gen        generate a frame between each two (needs a temporal --upscaler; vsync on)\n"
        "  --screenshot-generated  with frame generation: --screenshot FILE saves the last in-between frame,\n"
        "                     and the real frame after it as FILE_real (the viewer: the one before as FILE_prev;\n"
        "                     the client: every screenshot, the input script's too)\n"
        "  --fire X Y Z H W   viewer: a flame H high and W wide standing at X Y Z (modern; repeatable)\n"
        "  --no-fire          viewer: no flames at all in the modern lighting (to time them)\n"
        "  --no-grass         viewer: no flora (radial flora, and Hailstone's zone flora: flora/<zone>.txt); the\n"
        "                     viewer draws flora with --lighting modern only\n"
        "  --classic-relief   viewer: infer relief on classic timber and stone in modern lighting (experimental)\n"
        "  --classic-detail   viewer: add surface grain to original zone textures in modern lighting (experimental)\n"
        "  --daylight-fill    viewer: softer sun shadows and outdoor diffuse fill in modern lighting (experimental)\n"
        "  --classic-ground   viewer: vary classic grass and soften painted paths in modern lighting (experimental)\n"
        "  --classic-canopy   viewer: layer the foliage of original classic trees (experimental)\n"
        "  --round-trunks     viewer: curve classic bark surfaces with smoothed ground (experimental)\n"
        "  --wall-bevels      viewer: bevel exposed classic wall corners with smoothed ground (experimental)\n"
        "  --no-smooth-ground viewer: draw the zone's ground as the file's flat triangles (display.smooth_ground off)\n"
        "  --flora-distance U viewer: draw the flora U units round the camera (400 .. 2400; default 400)\n"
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
        "  --fov DEG          viewer: field of view across, in degrees (45 .. 120; default 63.3, the client's 90 units)\n"
        "  --stand            viewer: the camera at eye height on the highest floor under --pos's x y\n"
        "                     (no higher than its z)\n"
        "  --no-clouds        viewer: the painted clouds, not the volumetric ones (--lighting modern;\n"
        "                     display.volumetric_clouds)\n"
        "  --sky-march        viewer: the atmosphere marched at each pixel, not read from its table (--lighting\n"
        "                     modern)\n"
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
        "                     --look-at-camera: the models turn their heads toward the camera (head tracking);\n"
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
        "                     [spell N] looks);\n"
        "                     --breath: the models breathe out puffs as in the cold (display.breath)\n"
        "                     --armor-min-brightness P, --dye-boost P: display.armor_min_brightness (0..50)\n"
        "                     and display.dye_boost (0..100), percent, 0 off\n"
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
        "  --simulate-device-loss N  client test with --frames, lose the device on frame N (one-based)\n"
        "  --frames N         exit after N frames; the log then gives the mean frame time\n"
        "  --soak             client: log frame times and memory every minute of play without camping\n"
        "  --bench N          once the zone has settled, time N frames, log one \"bench:\" line (frame time\n"
        "                     percentiles, hitches, memory) and quit; viewer and client (tools/perf_track.py)\n"
        "  --bench-settle S   seconds the zone must be ready before --bench times (viewer 2, client 10)\n"
        "  --renderer NAME   vulkan (default), or the experimental dx12 (Windows), opengl (Windows,\n"
        "                    Linux) or metal (macOS, in a build that has it)\n"
        "  --no-vsync         present without waiting for the display (measuring frame times; the client: for\n"
        "                     this run, display.vsync off)\n"
        "  --frame-dt S       the viewer's clock moves S seconds each frame, not with the wall clock (screenshots\n"
        "                     that match from run to run: the wind, water and sky at the same moment)\n"
        "  --record DIR       model viewer: save each frame as DIR/frame_00000.png ... (--record-every N: every\n"
        "                     Nth; --record-width W: frames wider shrunk by a whole factor to fit, quicker to\n"
        "                     save); with --frame-dt and --frames, a clip to make a video of (ffmpeg)\n"
        "  --fly X Y Z        viewer: the camera flies X Y Z units a second (with --frame-dt, frame N of one run\n"
        "                     and N+1 of another are two frames of the flight: flicker in motion)\n"
        "  --tour FILE        zone viewer (Vulkan) with --frame-dt: many stops in one run, one a line (\"#\" comments):\n"
        "                     TAG X Y Z YAW PITCH HOUR FRAMES time|shot [stand] [pan=D] [fly=X,Y,Z]\n"
        "                     [shots=20,40]; a time stop logs as --frames (add --gpu-timing), a shot stop saves\n"
        "                     TAG.png (or TAG-N.png) without dither\n"
        "  --pan D            viewer: the camera turns D degrees a second (positive to the left; with --frame-dt,\n"
        "                     the sky's clouds carried over from frame to frame as the view turns)\n"
        "  --hold N           viewer: --fly and --pan start after N frames (a view that leaves its stop)\n"
        "  --crowd N          viewer, --lighting modern: N NPCs (at most 1000) in rows in front of the camera, drawn\n"
        "                     as the client draws its spawns (animation, shadows); --frames and --bench count\n"
        "                     from when they are dressed, and the log gives their CPU time (\"crowd cpu:\")\n"
        "  --crowd-lights N   viewer, with --crowd: its first N NPCs (the nearest rows) carry a light, the carried\n"
        "                     light types 1 to 15 in turn, lit as the client lights other carriers' lights\n"
        "  --zone-ahead MS    viewer: load the zone as a zone change does (zone.load_ahead): prepared on a thread while\n"
        "                     the loading screen shows for MS milliseconds, the rest after it; the log has the times\n"
        "  --worker-threads N viewer: the frame's worker threads, as display.worker_threads (-1 as many as the\n"
        "                     client takes); 0, the default: none\n"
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
        } else if (arg("--simulate-device-loss")) {
            need(1);
            o.loss_frame = std::max(0, std::atoi(argv[++i]));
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
        } else if (arg("--fov")) {
            need(1);
            const char* const text = argv[++i];
            char* end = nullptr;
            const float degrees = std::strtof(text, &end);
            if (end == text || *end != '\0' || !std::isfinite(degrees))
                throw std::runtime_error(std::string("--fov needs a number of degrees: ") + text);
            o.fov_deg = degrees;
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
        } else if (arg("--no-far-steady")) {
            o.scene.far_steady = false;
        } else if (arg("--tonemap")) {
            need(1);
            o.scene.tonemap = hailstone::render::parse_tonemap(argv[++i]);
            o.tonemap_given = true;
        } else if (arg("--view-distance")) {
            need(1);
            o.view_distance = std::strtof(argv[++i], nullptr);
        } else if (arg("--no-grass")) {
            o.no_grass = true;
        } else if (arg("--classic-relief")) {
            o.classic_relief = true;
        } else if (arg("--classic-detail")) {
            o.classic_detail = true;
        } else if (arg("--daylight-fill")) {
            o.daylight_fill = true;
        } else if (arg("--classic-ground")) {
            o.classic_ground = true;
        } else if (arg("--classic-canopy")) {
            o.classic_canopy = true;
        } else if (arg("--round-trunks")) {
            o.round_trunks = true;
        } else if (arg("--wall-bevels")) {
            o.wall_bevels = true;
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
        } else if (arg("--sky-march")) {
            o.sky_march = true;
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
            o.scene.fast_upscale = o.upscaler_name == hailstone::render::kUpscalerFast; // (Vulkan reads it)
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
            } else if (arg("--tile-off")) {
                need(1);
                std::string bad;
                o.scene.tile_parts_off = hailstone::render::tile_part::toggled(0, argv[++i], &bad);
                if (!bad.empty()) throw std::runtime_error("unknown --tile-off part: " + bad);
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
            } else if (arg("--look-at-camera")) {
                o.model.look_at_camera = true;
            } else if (arg("--fly")) {
                need(3);
                const float x = std::strtof(argv[++i], nullptr);
                const float y = std::strtof(argv[++i], nullptr);
                o.fly = glm::vec3(x, y, std::strtof(argv[++i], nullptr));
            } else if (arg("--pan")) {
                need(1);
                o.pan = std::strtof(argv[++i], nullptr);
            } else if (arg("--hold")) {
                need(1);
                o.hold = std::max(0, std::atoi(argv[++i]));
            } else if (arg("--tour")) {
                need(1);
                o.tour = argv[++i];
            } else if (arg("--crowd")) {
                need(1);
                o.crowd = std::clamp(std::atoi(argv[++i]), 0, hailstone::app::kMaxCrowd);
            } else if (arg("--crowd-lights")) {
                need(1);
                o.crowd_lights = std::clamp(std::atoi(argv[++i]), 0, hailstone::app::kMaxCrowd);
            } else if (arg("--zone-ahead")) {
                need(1);
                o.zone_ahead_ms = std::clamp(std::atoi(argv[++i]), 0, 60000);
            } else if (arg("--worker-threads")) {
                need(1);
                o.worker_threads = std::clamp(std::atoi(argv[++i]), -1, hailstone::core::kMaxWorkerThreads);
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
            } else if (arg("--breath")) {
                o.model.breath = true;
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
            } else if (arg("--armor-min-brightness")) {
                need(1);
                o.model.armor_min_brightness =
                    std::clamp(std::atoi(argv[++i]), 0, hailstone::render::kMaxArmorMinBrightness);
            } else if (arg("--dye-boost")) {
                need(1);
                o.model.dye_boost = std::clamp(std::atoi(argv[++i]), 0, 100);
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

} // namespace

int main(int argc, char** argv) {
    using namespace hailstone;
    // Windows: no DLL from the current folder or PATH for what is loaded by name (platform/shared_library.h).
    platform::restrict_dll_search();
#if defined(__EMSCRIPTEN__)
    core::set_program_thread();
    // The folder the player picked on the page (web/hailstone.js passes --game-dir /game).
    platform::mount_picked_folder("/game");
    if (platform::mount_launcher_folder("/data")) {
        platform::use_data_dir("/data", "the launcher's folder");
    } else {
        const bool kept = platform::mount_browser_storage("/data");
        platform::use_data_dir("/data", kept ? "the browser's storage" : "in memory: this browser keeps nothing");
    }
#endif
    // An error that ends the run is shown in a dialog too (app/startup_error.h), but not in the test drives that stop
    // after some frames, which nobody is there to close.
    bool error_dialog = true;
    std::filesystem::path log_written;
    try {
        Options opts = parse_args(argc, argv);
        error_dialog = opts.frames == 0 && opts.bench_frames == 0 && opts.screenshot.empty() && opts.batch.jobs.empty() &&
                       opts.tour.empty();
        if (!opts.tour.empty() && (opts.zone.empty() || !opts.model.codes.empty() || !opts.batch.jobs.empty()))
            throw std::runtime_error("--tour needs --zone and does not go with a model viewer.");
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
        core::profile::log_start();
        app::note_process_start(std::chrono::steady_clock::now());
        log::info("data folder {}: {}", platform::data_dir().string(), platform::data_dir_reason());
        // A crash leaves <log's name>-crash.txt beside the log with the last log lines (platform/crash_log.h).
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
            return app::run_model_batch(b, *viewer_renderer);
        }
        opts.scene.quality = render::viewer_quality();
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
            return app::run_model_viewer(m, *viewer_renderer);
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
            c.addons = c.updates;
#if defined(__EMSCRIPTEN__)
            c.updates = false; // its launcher or its site does (docs/web.md "Updates")
#endif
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
            } else if (c.updates && app::launcher_manages_updates()) {
                app::StartNote note = app::record_managed_start(platform::install_dir(), release_version());
                if (!note.running_claim) {
                    log::error("{}", note.message);
                    return 1;
                }
                running_claim = std::move(note.running_claim);
            } else if (c.updates || c.box_child) {
                running_claim = app::claim_running(platform::install_dir());
            }
            c.game_dir = opts.game_dir;
            c.classic_dir = opts.classic_dir;
            c.validation = opts.validation;
            c.frames = opts.frames;
            if (opts.frames > 0) c.loss_frame = opts.loss_frame;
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

        return app::viewer::run_zone(opts, *viewer_renderer);
    } catch (const std::exception& e) {
        log::error("{}", e.what());
        if (error_dialog) {
            const auto overlays = app::loaded_overlays(platform::loaded_dll);
            platform::show_error_box("Hailstone", app::startup_error_text(e.what(), log_written, overlays));
        }
        return 1;
    }
}
