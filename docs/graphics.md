# Graphics

The client's mechanics follow the RoF2 client; its graphics do not (`docs/plan.md`, section 1). The classic renderer is
a DirectX 9 design from 2003: per-vertex lighting, a hard fog wall, no antialiasing, no shadows.

This client keeps the game's assets and world data (zones, models, the day clock, weather, the zone's fog values as
hints) and draws them with a modern renderer. The procedural sky's colour maps, the EQG material classes and the
multi-pass light details are not planned unless a feature needs them. The classic path stays as the `classic` look.

## Windows overlays and capture tools

Before the first frame, Hailstone checks its own process for known 64-bit DLLs from AMD Radeon, Discord,
OBS-compatible capture tools, RivaTuner Statistics Server and Steam Overlay. It logs the names it recognizes.
A loaded component can be idle. The check cannot tell whether an overlay is drawing, whether a capture is
running or what caused a crash. It misses tools that attach later and tools with unrecognized DLL names.

When Vulkan selects an AMD GPU, a normal interactive launch also shows the list. **Continue** leaves the
warning on. **Don't warn again for this list** remembers the latest dismissed combination in
`display.dismissed_overlays` in `hailstone.ini`. Remove that line with the client closed to reset it.
Minimized, automated and box child launches skip the popup. If Vulkan initialization throws an error before
the GPU is known, the existing error dialog can still list components that remain loaded on any GPU.

If you see flicker, freezes or crashes, disable one overlay or capture feature at a time in its own application,
restart Hailstone and repeat the same steps. Include the log and which change helped when reporting the issue.
Hailstone does not disable overlays or change driver settings.

## Streamer Mode (Vulkan only)

Streamer Mode is off by default. It opens a second window called **Hailstone Stream Output**. You keep the normal
game window, including names, tells and controls. Hailstone neither detects a live broadcast nor starts one.

1. Run the main client with Vulkan and turn off Frame Generation. In Modern, open **Options → Graphics & Display →
   Streamer Mode (Vulkan only)** and check **Open Stream Output**. Gamepad has the switch on **Options → Display**.
   You can also open the output from **Settings** at login (**More** with Gamepad).
2. In OBS, add a [Window Capture](https://obsproject.com/kb/window-capture-sources) source for **Hailstone Stream
   Output**. On Windows set *Window Match Priority* to *Window title must match*. Capturing the main game window or
   desktop exposes your private UI. Remove those sources from the scene and preview it before going live.
   Leave the output window open behind the game. Minimizing it pauses stream copies and OBS may hold the last frame.
3. Check that opening chat and your inventory changes only your own view. At login, character selection, loading,
   zoning and while the game is minimized, expect a black picture. If you close the output, the option switches off.
   Check your capture again after changing sources or restarting the client.

The stream gets the 3D world before Hailstone draws the UI. This leaves out account and server screens, the entire
HUD, all chat including tells, nameplates, maps, tooltips and add-on windows. **Show Vitals on Stream** adds three
unlabelled bars for health, mana and endurance when available (on by default). Character appearance, equipment,
landmarks, effects and any geometry an add-on draws in the world are still visible. These can identify a player or
location. Streamer Mode has no effect on audio, logs, ordinary screenshots or other applications.

**Stream Resolution** controls how many pixels the GPU copies. The output window follows that size. Resizing the
window by hand changes how the picture is displayed and keeps its proportions. It leaves the copy limit unchanged.

| Resolution | What viewers get | Maximum bytes read per frame |
| --- | --- | --- |
| 720p (default) | Fits inside 1280 × 720 | 3,686,400 |
| 1080p | Fits inside 1920 × 1080 | 8,294,400 |
| Native | The game's full pixel dimensions | 33,177,600 at 3840 × 2160 |

Start with 720p at 30 FPS. Neither capped setting enlarges a smaller game image. Vulkan scales larger images
before readback. Native costs the most at high resolutions. **Stream Frame Limit** offers 15, 30 or 60 FPS.
Output follows game rendering and may freeze if background drawing is paused. Disable Frame Generation first.
The Vulkan surface must be copyable 8-bit RGBA or BGRA and support a blit when scaling is needed. If a copy
cannot be made, the output stops. It never falls back to a frame containing the UI.

The renderer reads a completed picture when its frame slot comes around again, normally two game frames later.
It copies those pixels into one reusable buffer. A dedicated thread fits the image to the window, adds enabled
bars and, on Windows, presents it there. On other SDL video drivers the final surface update runs on the window
thread. If the output is still busy the client skips stream frames. A clear or close waits for the outstanding
picture so that an old frame cannot reappear over black.

## Renderer modules

The client loads a renderer module before it opens its window. The default is `renderers/hailstone_vulkan`.
The client itself links no Vulkan code. Three more libraries go with it: `hailstone_runtime` (the asset readers and other
services both sides use, so there is one copy of their state) and `imgui`, beside the program, and SDL3.

- **One build.** The client and the module share C++ classes, so they must come from the same build. Each carries the
  version line it was compiled with (`cmake/BuildInfo.cmake`: the version, the commit and `-dirty`), and
  `render::load_renderer` refuses a module, or a runtime library, whose line differs. Two builds of one commit with
  different uncommitted changes have the same line; a build always makes both, so mix nothing by hand.
- **Choosing.** `--renderer NAME`, else `display.renderer` in `hailstone.ini` (shared by all characters), else `vulkan`.
  The setting is under Settings on the login screen (More options on the gamepad pack) and in the display options, and
  applies at the next start. It lists the modules that are installed, and is hidden while that is Vulkan alone. In
  the world, Options then offers **Restart** (the gamepad pack's "Change the renderer" row), which warns first, in a
  modal, then starts Hailstone again and closes this one (`app/client_restart.h`). The new one logs in again with the
  saved server, account and the password saved in the system keyring, and enters the world as the same character,
  as a box set's windows start; with no saved password, or after a launcher ticket, it stops at the login screen. A
  box set's window does not offer it (its launcher starts it again).
- **Falling back.** When another renderer is asked for and its module is missing or refused, or its window or device cannot start
  (`render::RendererStartError`), the client uses Vulkan, logs why and says so on the login screen. The setting is left
  as it is. When the Vulkan module cannot be used, the start
  fails with a message that says to unpack the whole download again.
- **Staying loaded.** An accepted module is never unloaded: an exception it threw can still be on its way to `main`.

Two kinds of renderer:

| | Exports | Draws |
| --- | --- | --- |
| `vulkan` (default) | `hailstone_scene`, `src/render/scene_abi.h` | The whole scene: its passes are C++ classes the client shares |
| `metal` (Apple Silicon, experimental) | `hailstone_scene` | The same scene and passes, encoded with Metal |
| `dx12` (Windows, experimental) | `hailstone_draws`, `src/render/rhi.h` | One list of draws a frame, behind a C interface |
| `opengl` (experimental) | the same | The same list |

The parts:

- `src/render/scene_abi.h`: the table the module exports as `hailstone_scene`. Raise `kSceneVersion` when it changes.
- `src/render/renderer_module.*` and `renderer_choice.*`: loading, the checks and the fallback.
- `src/render/scene_services.h` and `src/ui/scene_services.h`: the module's factories. The client makes GPU objects with
  `render::make_scene_resource<T>` or `Display::make_resource<T>`, never with `new` or `make_unique`: their constructors
  are in the module, and the client does not link without the factory.
- `src/render/display.*`: the device for the window's lifetime, and each frame's acquire, record and submit.
- `src/app/*_vulkan.cpp`: what the client and the viewers record each frame, as jobs. `src/render/vulkan/module.cpp` runs
  them in order: the sky, the depth pre-pass, colour, water's copy of the scene, blended draws.
- `HAILSTONE_VULKAN_SOURCES` in `CMakeLists.txt`: what goes in the module. A new `.cpp` that calls Vulkan goes there. A
  CPU source that both sides need goes in `hailstone_runtime`.

The tests and the GPU lab link the Vulkan module directly. The renderer loader tests also open the installed modules.

### Direct3D 12

`renderers/hailstone_dx12.dll` is for Windows machines whose Vulkan driver is bad or missing. It is experimental, and
Vulkan is what to compare it with. It never starts a Vulkan device.

The module's C interface is `rhi` (render hardware interface). The client builds the frame as a list of `rhi::Draw`
(`src/app/client_app_portable.cpp` and `src/render/portable_*`):
textured zones and props, particles, weather, the horizon and the UI; the characters go beside it (`rhi::Actors`). What
the client
reads of the characters as drawn (a model, a bone, where a name hangs, a rider's seat, the effects' meshes and clips) it
asks through `app/drawn_actors.h`, which either renderer's actors answer: the portable actors or the Vulkan actor
renderer. Nameplates, missiles, the camera on a mount or sitting, `/facepick`, the ring's size and the effects on
characters work the same with both. The characters' animation (`render/actor_animate.h`), their bone palette
(`render/actor_palette.h`), their parts' animated looks (`render/actor_surface_table.h`), their meshes' vertices, parts,
textures and push blocks (`render/actor_parts.h`), Character Lamp Light's records (`render/actor_lamps.h`) and the zone's
light grid (`render/light_grid.h`) are the same code with both renderers too. Each dressed mesh goes up once, and the
module skins it on the GPU and draws it with Vulkan's actor shaders (below). With modern
lighting, `portable_effects.cpp` puts the shadow and reflection draws first and fills in `rhi::Effects`. The module
(`src/render/d3d12/`) owns the device, the targets, the passes and presenting. It has sun shadows in four cascades,
planar reflections, water that refracts the scene, the Vulkan renderer's sky (its atmosphere read from the scattering
table worked out each frame, `shaders/sky_lut.comp`, as Vulkan's; with the depth pre-pass drawn after the zone's depth,
only where it leaves the far plane, as Vulkan's is), volumetric clouds (marched over the whole image), ambient occlusion, bloom, SMAA (without its calm distance), FSR 1 and a
temporal resolve that follows the camera, and hardware MSAA. Its ambient occlusion applies the same share from the
scene's alpha as Vulkan's, but draws no ground shade under characters.

What it leaves out or does more simply:

| Area | With Direct3D 12 |
| --- | --- |
| Light | Every zone lamp on the zone, the characters and the world's objects and doors, through the light grid, as with Vulkan. The zone's lights, the carried light and the spells' cast the zone's, the characters' and the doors' and objects' shadows, and the grass and plants take them, as with Vulkan ("Light shadows: a renderer module's"). No probe grid, no ray-traced light. The depth pre-pass and Coarse Lamp Light as with Vulkan ("Depth pre-pass", "The zone's light pass") |
| Sky | The atmosphere from Vulkan's scattering table (64 x 128, worked out each frame before the scene, "sky prepare (clouds)"; its two images at t3 and t4 of the shared root signature while the sky draws). The clouds marched only where sky shows over the zone's depth pre-pass, as Vulkan's ("Volumetric clouds: cost and compositing"). |
| Surfaces | The zone and the characters have Vulkan's: its materials, texture packs' maps and relief, water and lava, the zone's reflection; characters' armour maps, dye, Dye Boost and Armor Minimum Brightness; the world's objects and doors Vulkan's object.frag with the same build and plan (their texture packs' maps, wetness, the baked local light). Old-format ground reads its detail layers itself in both lightings, as Vulkan's (`render/ground_layers.h`, "Detail layers in the ground's own pixel") |
| Edge fog | None past the zone's edge ("Zone edge fog"): the module is given it (`rhi::Effects::zone_fog`) but does not draw it |
| Motion | TAA follows the camera, not each character. FSR 3 becomes TAA at the same scale. No frame generation |
| Effects | No marks on the ground (footprints, ripples: the client writes them, the module draws none) or add-on geometry. In first person, the player's own items show no particles or glows (no hand pose is kept) |
| UI | No 3D item previews. Nameplates are hidden by the scene's depth pixel by pixel, with Vulkan's own `plate_depth` shaders (`rhi::kDepthTestsPlates`, "Name plates: hidden by geometry"). Chat bubbles over heads are hidden by the cached line of sight: a ray to each head, cast again when the camera or the head moves a quarter of a unit or a tenth of a second passes, at most 24 a frame (`app/overlay_sight.h`, frame section "nameplate line of sight") so a crowd's rays do not all fall in one frame. A ray passes over the zone's and the objects' triangles whose boxes miss it (the frame sections "line of sight: zone", "objects and doors", "moving parts"). The HUD is kept between repaints as with Vulkan (`rhi::kCachesHud`) |
| Cost | Textures (BC as they are), the zone's geometry and each character mesh's vertices are kept in memory for a lost device. The module places its textures in shared 8 MiB heaps, each in the smallest free range that holds it (`render/heap_ranges.h`; a texture over half a heap committed on its own, as Vulkan's 8 MiB memory blocks, so that heaps empty once a crowd's textures go) and writes uploads into 32 MiB staging pages it reuses (as Vulkan's memory blocks), so a character's look, 10 to 30 textures, makes no allocation of its own for each (out of memory, the idle pages are let go before an allocation is tried again); the hitch log's "module uploads" is the time the module spends on them. The zone is culled on the CPU alone, without Vulkan's GPU visibility culling, and without texture streaming (every texture whole); characters animate at full rate however far (no animation detail by distance), and those wholly behind a wall are drawn (no depth tiles, `render/depth_tiles.h`). Back faces are culled per draw as with Vulkan (the zone's runs, the characters' and objects' parts) |

A lost device is replaced between frames: `render::Renderer` keeps every buffer and texture and uploads them again
(docs/research/device-loss.md). The exceptions are each frame's own buffers (`rhi::BufferKind::FrameVertex` and
`FrameIndex`: particles, spell effects, weather and the UI, from `Renderer::frame_vertices` /
`frame_indices`). The client keeps no copy of their vertices, and a new device gets zeros in their place until the
next frame makes them again. The module draws them straight from the upload memory it writes them to, with no copy
to GPU memory.

`/perf`'s frame sections split the client's half the way the Vulkan renderer's are split, under the same names where
the work is the same: "actors animate_spawns" (the animation), "actors prepare_spawns" (posing the bones), "actors
draw", "attached particles step", "particles", "world finish" (Direct3D 12's own: the flora's plants, the
characters', zone's and objects' parts and the particle layers' streams for the frame, planned at once on the worker
threads as Vulkan's lanes record and build them, each reading the lighting, cascades and mirror and writing only its
own state; what goes through the host's `Renderer`, the flora's pushers, the objects' light grid and each particle
layer's texture table, is done on the frame's thread before), "scene other". Handing the frame over
is timed in parts too (`rhi::Frame::timings`): "renderer checks" (the host's checks of the frame and the translation of
its handles), then the module's "module wait for GPU" (for the frame three back, whose resources this one reuses: the
GPU's lag, asleep on a fence event), "module prepare", "module record" and "module execute and present" (with
vsync, the wait for the display). While the GPU passes are timed (the performance window, `/debug_perfdump`), "module
record" is split by pass too: "module record: <pass>" is the module's thread's time between the same marks as the GPU
pass of that name (`rhi::GpuPasses::cpu_ms`), the time it waits for the workers' lists included; and "module
prepare" by its parts, "module prepare: <part>" (`rhi::PrepareSteps`: the targets, the sky, each of the scene's
blocks, the list, the uploads), as the log's slow-prepare line names them. Two more say how frames reach the screen: "module GPU frame" (the GPU's time for
the last frame it finished, from timestamps at its first and last command) and "module refreshes per shown frame
(count)" (DXGI's frame statistics: 1 when every refresh showed a new frame, more when frames stayed up for extra
refreshes, the stutter an overlay's 1% low counts while the main loop runs steadily). While the performance window is
open the module also times each of its passes (`rhi::GpuPasses`: a timestamp after each, `Renderer::gpu_mark`, read
back with the frame's), shown in the window's "GPU passes" as Vulkan's are, under the same names where the work is the
same (docs/dev-ui.md). Its "zone translucent" is split once more where its runs are recorded on one list: "zone water"
for the water's runs, "zone translucent" for the zone's other blended and additive ones.
With vsync the Direct3D 12 module waits for the display as Vulkan does: its swap chain is frame-latency waitable
with at most two frames queued (Vulkan's frames in flight; DXGI's default is three), and the host waits on it when it
acquires the frame (`rhi::Device::wait_frame`), before building it, so that wait is in the **Begin frame** phase and `Present` does
not block. Before, with three queued and the wait inside `Present`, frame-rate overlays showed a 1% low near 100 at
144 Hz once the CPU had time to spare (the HUD kept between refreshes), while the main loop and the presents ran
steadily.
Recording the commands happens later in Direct3D 12 (in the module's submit), so the Vulkan sections that record
("scene record", "translucent, weather, particles") have no Direct3D 12 twin. The module records on the host's
worker threads as Vulkan's lanes do: `rhi::Frame::parallel` lends it the frame's `core::WorkerPool`, and the module
cuts its command list where a large piece can be recorded apart (`record_parallel`), records each piece into a list of
its own on the workers and runs the lists in order. The sun's casters go that way (the draws', each zone cascade's,
the objects' and the characters' a list each: depth alone, in any order), and so do the zone's runs and the objects'
and characters' parts in the scene when a range is large (chunks of a few hundred draws, in their order). The host
finds a handle by its slot (a handle is its slot and the slot's generation, so a released one is never found again):
the checks and the translation before the module's submit look up every run, part and draw.

**Building it.** `HAILSTONE_RENDER_DX12` (on for Windows when `fxc` is found; `tools/docker/msvc_build.sh` insists on it). `cmake/D3D12Shaders.cmake` translates the compiled GLSL to HLSL
with SPIRV-Cross (built for the host when `HAILSTONE_SPIRV_CROSS` names none, with one fault mended:
`cmake/SpirvCrossArrayLoad.cmake`; with a SPIRV-Cross of your own, compile the GLSL with `glslc`) and compiles that with the Windows SDK's
`fxc` (`HAILSTONE_FXC`; `tools/docker/fxc.sh` runs it under Wine). Where DXC is found (`HAILSTONE_DXC`: the
Windows SDK's, or a native Linux build for the Wine build, which signs its output as the SDK's does), the zone's
shaders are translated at shader model 6.0 and compiled to DXIL instead, all of the zone's pipelines together
(Direct3D 12 takes no pipeline that mixes DXBC and DXIL). The module then needs shader model 6.0 and signed DXIL, and
refuses the device without them, so the host falls back to Vulkan; the log says "DX12: the zone's shaders are DXIL".
The shaders end up inside the module. FXC takes less than
glslang does, so a change to a shared shader can pass on Linux and fail there: build the module after one. Each
translation starts with a pragma that turns off FXC's X3557 and X3570 (`cmake/D3D12Warnings.cmake`): SPIRV-Cross's
one-pass `do { } while (false)` blocks set them off in every shader. A pixel shader must take every output its
vertex shader writes, in the same registers: Direct3D 12 refuses the pipeline otherwise (E_INVALIDARG), where Vulkan
takes a fragment shader that reads fewer. SPIRV-Cross keeps only the inputs a shader reads, so one that reads fewer
than its pair (`zone_depth.frag` and the light pass's `zone.frag`, built with `HAILSTONE_ALL_ZONE_INPUTS`) reads the
rest where it changes nothing: into an output nothing writes, or after the light pass has returned.
The module makes each pipeline at its first draw, so such a fault shows only in a scene that draws with it. FXC
compiles some GLSL far worse than glslang and the drivers' SPIR-V compilers: a local array it keeps in indexable
memory, and a loop over one. The zone's shaders are built for it with `HAILSTONE_FXC`, which writes those spots
another way for the same picture (the isometric cut's dither from its bits, the terrain detail's three corners
without a loop) and leaves their texture slots unmarked as non-uniform where they are the same across a draw: all but
the ground's detail layers, whose slot comes from each triangle and keeps the mark (`NonUniformResourceIndex`). The register
layout in `src/render/d3d12/post_pipelines.inc` follows the GLSL bindings. The target ring is drawn the same way, from
`shaders/target_ring.vert` and `target_ring.frag` (built again with `HAILSTONE_CONVENTIONAL_DEPTH`, since the module's
depth is conventional, 1 far): the client hands the module the rings with the frame (`rhi::Rings`) and two places in the
draw list, and the module copies the world's depth before the first character (with `rhi_reverse.frag`, as reverse Z from
sample zero) and draws the rings after the opaque characters (`src/render/d3d12/ring_passes.inc`). The flora and the lawn are drawn the same
way, from `shaders/flora.*` and `lawn.*` at shader model 5.1 (`HAILSTONE_FLORA_TEXTURES` gives the pictures a fixed
array and one sampler, `HAILSTONE_DISPLAY_CLASSIC` writes the classic scene's display values): the client chooses the
plants with the Vulkan renderer's own code (`render::FloraSelection`, `render/portable_flora.h`) and hands the module
the instances, the frame's `SceneLighting` and the pictures (`rhi::Flora`); the module draws them after the rings. Its
shadow atlas (16-bit depth where the device can filter its comparisons, as Vulkan's shadow maps, else 32-bit float;
`sun_depth_formats`; each cascade `display.shadows` a side as Vulkan's, up to half the module's largest atlas,
`rhi::Device::shadow_atlas_max`: 8192 with Direct3D 12, so 4096 a cascade, and 4096 for a module that does not say)
is read as a one-slice array, the cascade matrices the client gives landing in its quarters
(`PortableEffects::atlas_shadows`), so `blade_shadow` needs no change (`src/render/d3d12/flora_passes.inc`). The
characters are drawn the same way, from `shaders/actor.vert` / `actor.frag`, `actor_shadow.*` and `actor_mirror.*` at
shader model 5.1 (`HAILSTONE_ACTOR_IMAGES` gives their textures a fixed array of `rhi::Actors::kMaxTextures` images and
one sampler, `HAILSTONE_DISPLAY_CLASSIC` the classic scene's display values; actor.frag's specialisation constants are
FXC defines, one bytecode per pass, sample count and Character Lamp Light mode). The client uploads each dressed mesh
once (`rhi::BufferKind::Raw`, `render::ActorVertex`), and each frame hands the module the bones, the lighting with the
surface table, the lamp records, the views and the parts, each with its push block (`rhi::Actors`): the opaque parts
after the world's solid draws, the blended and additive ones after the flora, the casters into each sun cascade's
quarter of the atlas with its scissor (`PortableEffects::shadow_views`) and the reflection
(`src/render/d3d12/actor_passes.inc`, registers in `actor_pipelines.inc`). The zone's light grid is the Vulkan zone renderer's
(`light_grid_lights`); its lamp constants, which Vulkan works out on the GPU (`zone_lamps.comp`), are worked out on the
CPU (`actor_lamp_constants`). `HAILSTONE_SHADOW_LEVEL_ZERO` takes actor.frag's shadow comparisons at level zero
(`GL_EXT_texture_shadow_lod`): FXC refuses one with derivatives in the lamps' loops, and the maps have one level. A
module says it draws `rhi::Actors` with `rhi::kDrawsActors` (`rhi::Backend::features`); one without it
is given the characters as draws, skinned on the CPU (`PortableActors::draws`). The textures' range needs resource binding tier 2; on tier 1 the characters are not drawn
(logged once). Their textures go up as the Vulkan renderer prepares them (`render/texture_prepare.h`: the colour key
out, the mip chain built on the CPU) through `Renderer::image`, a texture pack's BC images in their own format
(`rhi::Device::image`, `rhi::TextureFormat`); a module without that call, or a BC image whose top level is not whole
4 x 4 blocks, gets it decoded to RGBA8. The zone is on its way to the same: its CPU build (`render/zone_build.h`) and each
frame's plan (`render/zone_draw_plan.h`: the phases' draws, the runs in view, the blended chunks back to front, the
push blocks, the shadow layers and the reflection) are the Vulkan renderer's own, `cmake/D3D12Shaders.cmake`
translates zone.vert / zone.frag (`HAILSTONE_ZONE_IMAGES`), and `rhi::Zone` (with `rhi::kDrawsZone`) carries the
geometry and the runs, checked by the host. The Direct3D 12 module draws it (`d3d12/zone_pipelines.inc`,
`zone_passes.inc`, `rhi::kDrawsZone`): the opaque runs before the characters, the copies of the opaque scene where the
translucent runs begin (its depth as `1 - d`, which for a perspective projection is the reversed depth zone.frag reads),
the translucent runs after the translucent characters as Vulkan orders them, the casters into the sun's cascades and the
reflection. The client builds the zone for it (`PortableZone` given its options, `render/portable_zone_gpu.cpp`),
uploads it once and each frame hands it the runs (`PortableZone::finish`); `PortableEffects::compose` then has none
of the zone's draws, the cascades' and the reflection's included. The Scene block is filled as `ZoneRenderer` fills
it (the classic light, the wind's clock a frame ago, the scene options' switches), with a second one for the
cascades' runs, whose matrices place the casters in their quarters of the atlas while the first holds its lookups.
The reflection goes into a slot of the zone's textures the module fills with its mirror (`rhi::Zone::mirror_slot`).
The land round the zone, its moving scenery and its trees are the
build's too, planned as `ZoneRenderer` plans them (`PortableZone::set_distant`), and the sky's two far ranges come from
the same build (`PortableZone::horizon_build`); a module without `rhi::kDrawsZone` still draws the land through
`render::PortableHorizon`. The lamp constants are worked out on the CPU
(`actor_lamp_constants`, its `zone` half with `lamp_flicker`). The zone viewer gives it
to the module as the client does; the model viewer keeps the shared path for the scenery round its models. The world's objects (doors, ground objects) are on their way too: each model's build
(`render/object_build.h`: the packed vertices, the textures it needs and their slots, the parts by pass) and each
frame's plan (`render/object_plan.h`: the instances kept past the limit and their motion, those in view and the
blended ones back to front, the push blocks, the casters of a shadow layer or the reflection) are `ObjectRenderer`'s
own, `cmake/D3D12Shaders.cmake` translates object.vert / object.frag (`HAILSTONE_OBJECT_IMAGES`), and `rhi::Objects`
(with `rhi::kDrawsObjects`) carries each part's model buffers and push block, the frame's matrices, lighting, light
grid and textures, checked by the host (the instance and texture slots a push block names among the frame's too). The
Direct3D 12 module draws it (`d3d12/object_pipelines.inc`, `object_passes.inc`, `rhi::kDrawsObjects`): the opaque
parts after the zone's opaque runs and before the characters', the blended (back to front) and additive ones after the
flora and before the translucent characters, as Vulkan orders them, the casters into the sun's cascades and the
reflection; the scene's parts take the frame's jitter in their push block's view. The client builds each model for it
(`PortableObjects` with a module that has the flag, `render/portable_objects_gpu.cpp`): read and decoded on the file
thread, the most urgent first, the textures uploaded with their slots, and each frame's parts planned as
`ObjectRenderer` plans its passes, the casters by each cascade's own volume, with the zone's light grid for the lamps
and their shadow entries. `append` then adds none of their draws; it still streams them and collects their flames. The
particles likewise (`rhi::Particles`, with `rhi::kDrawsParticles`): each layer (the zone's, the switches', the
characters' emitters and clouds, their glows, the spells') defers its stream when it is appended
(`render/portable_particle_frame.h`), and once the frame's lighting is known the client builds every layer's with the
Vulkan renderer's `ParticleStreamBuilder` (light and haze per particle, the zone's lamp grid, on the worker threads),
each layer's textures at their own base in the frame's table. The module draws each stream in one draw (a run each for
the classic quads' blended and additive emitters) with `particle.vert` and `particle.frag` (built with
`HAILSTONE_PARTICLE_IMAGES`, `HAILSTONE_DISPLAY_CLASSIC` and `HAILSTONE_CONVENTIONAL_DEPTH`;
`d3d12/particle_pipelines.inc`, `particle_passes.inc`), where its draws would have gone, the modern stream soft against
the same reverse-Z copy of the opaque depth the zone's water reads (made at the first that needs it). Before, every
texture change in a layer's back-to-front order was a draw of its own, shaded by the surface shader. The scene's own shaders are in
`src/render/d3d12/surface.hlsl`, which includes the shared `shaders/rhi_*.glsl`. Nothing is compiled on the player's
machine but the driver's own pipelines.

**Testing it.** `HAILSTONE_TEST_RENDERER=dx12 hailstone_tests -tc="Portable renderer GPU*"` draws in a hidden window and
checks pixels, depth, clipping, blending, the effects, resizing and a new device; it is skipped when the variable is
unset. `HAILSTONE_TEST_RENDERER_VALIDATE=1` adds Direct3D's debug layer. `tools/renderer_parity.py` draws the same
scenes with two clients or renderers and reports the differences and frame times. Its pictures hold game art: keep them
private.

What the module holds on the card (`rhi::Device::memory`, `rhi::Memory`) shows in the performance window's Memory section and in `/debug_perfdump`, named as Vulkan's parts where they are the same (docs/dev-ui.md).

Behind the loading screen the host names what the zone may draw later (`rhi::Effects::warm`, `render::module_warm`): the reflection where it has water, the sun's atlas where it needs one, the lamps' shadows and Coarse Lamp Light. The module makes their targets and pipelines then (`DX12: made ahead behind the loading screen`), not on their first frame in play, where each took 2 to 3 ms. A prepare of 2 ms or more (the module's own frame section "module prepare") is logged with its parts and the GPU waits in it, at most once a second: `DX12: prepare 3.09 ms, GPU waits 1 (2.80 ms): actors 2.85 ...`. A wait for the whole queue costs about a GPU frame, so it is the first thing to look for.

A new `rhi` field or call raises `rhi::kVersion`.

### OpenGL

OpenGL supplies empty shadow accessors for programs that never call them, so Mesa and WebGL can link the shared shaders.
The classic OpenGL target ring allows one 24-bit depth step on the sampled surface so that rounding cannot hide it behind the ground.

`renderers/hailstone_opengl` (Windows and Linux) needs OpenGL 3.3 Core only, so it is the one to try on an old graphics
card with neither a usable Vulkan nor Direct3D 12 driver. It is experimental. It draws the same list as Direct3D 12, so
everything in that table holds, except for these:

| Area | With OpenGL |
| --- | --- |
| Edges | MSAA, 2x or 4x, and SMAA. SMAA also stands in for TAA, and for MSAA the driver refuses, at its High preset; it mixes display values, not linear light, and has no calm distance. Cut-out edges use GL's own alpha-to-coverage, as neither GLSL has sample masks |
| Scale | FSR 1 below a render scale of 100, as with Vulkan (`shaders/fsr_*.frag`). No temporal upscaler |
| Zone | Drawn by the module with the Vulkan renderer's zone shaders (`rhi::kDrawsZone`, `opengl/zone_passes.inc`), as Direct3D 12 draws it, the lights' shadow cubes and the shadow cascades kept between frames included, but without the light pass. The ground's detail layers are draws of their own (no `rhi::kReadsGroundLayers`) |
| Objects | Doors and ground objects are drawn by the module with the Vulkan renderer's object shaders (`rhi::kDrawsObjects`, `opengl/object_passes.inc`), their shadows from the sun and the lamps and their reflections included |
| Particles | Drawn by the module with the Vulkan renderer's particle shaders (`rhi::kDrawsParticles`, `opengl/particle_passes.inc`), soft where they meet the scene. A stream is one draw for each eight textures it uses in turn |
| Characters | Skinned and drawn by the module with the Vulkan renderer's actor shaders (`rhi::kDrawsActors`, `opengl/actor_passes.inc`), their shadows from the sun and the lamps and their reflections included |
| Edge fog | The fog bank past the zone's edge, with Vulkan's two passes (`draw_zone_fog`, "Zone edge fog: drawing") |
| HUD | Kept as an image between its repaints (`rhi::kCachesHud`), as with Direct3D 12 |

The module (`src/render/opengl/backend.cpp`) draws in a buffer of its own and copies that to the window. It links no
OpenGL library: `src/platform/opengl.h` makes the context on the host's window and looks every function up. That window
has to be opened for OpenGL (`rhi::Surface`), so `RendererChoice::open` makes it, and a machine without OpenGL gets
Vulkan. The shared shaders are compiled by the player's driver: `cmake/OpenGLShaders.cmake` puts their text in the module.
Every target holds its top row first, as with the other renderers: the vertex shaders draw upside down for OpenGL, and the
copy to the window turns the picture over.
The grass, the lawn, the target ring, the sky, its clouds, ambient occlusion, bloom, the final pass and SMAA use the Vulkan
renderer's own shaders. Its ambient occlusion applies the same share from the scene's alpha as Vulkan's, but draws no
ground shade; with MSAA the colour's alpha is coverage (`kAlphaToCoverage`), so there an opaque pixel keeps about 1
and the AO still darkens all light as before. That CMake file rewrites their text for
GLSL 3.30 and WebGL's GLSL ES 3.00: storage buffers and push constants become uniform blocks (`SceneLighting` is about
13 KB of the 16 KB every driver allows). `HAILSTONE_OPENGL` marks what differs in a shader. One such difference is that a
draw has one picture, so the module sorts the plants by picture and draws each picture's in turn. Another is that there are
no compute shaders, so the clouds' noise and march are drawn as images.
Where the driver can report a reset, a lost context is replaced as a lost Direct3D device is.

The portable modules' depth is conventional (0 near, 1 far). Taken from a view-projection matrix as it is, its z and w are
two sums of the zone's coordinates that differ by about one unit, each rounded by itself. At West Karana's (-5000, -2000),
40 units from the camera, that was enough to show a character's skin through its helm and tunic in spots that came and went
from frame to frame. So the vertex shaders of what is seen take the difference of the matrix's two rows first
(`shaders/scene_clip.glsl`, with `HAILSTONE_CONVENTIONAL_DEPTH`; the same lines in `surface.hlsl` and the OpenGL module's own
vertex shader). A new vertex shader for the scene uses `scene_clip` too. Vulkan's reverse Z does not need it.

The zone's shaders need what OpenGL 3.3 and WebGL 2 lack, so their `HAILSTONE_OPENGL` parts and `zone_passes.inc` stand
in for it. The light grid, the lamp constants and the motion rows are integer textures (`light_grid.glsl`). Each run's
textures are bound to nine samplers and a read picks one by its slot (`zone_textures.glsl`, the `ZONE_*` macros).
Those nine, the grid and frame, two shadow maps, scene colour and depth and cloud shade use all 16 fragment texture
units on some WebGL 2 devices. The shader leaves out the unused light pass sampler so it can link there.

The zone viewer uses the client's lamp shadow plan for modules that draw the zone and lamp shadows.
With Modern lighting, `--light-shadows 0` turns them off. The Bazaar crowd regression compares that setting
with eight lights in the same view. Set `HAILSTONE_TEST_CLIENT` to the executable and `EQ_GAME_DIR` to the game
folder, then run `python3 -m unittest discover -s tests -p test_renderer_parity.py` with a display.

The module queries uniform block size and alignment once per context.
Each range of zone, object or character draws sets its own culling, depth writes and blending on the first draw,
then changes only what differs. This also saves calls from WebAssembly into JavaScript on WebGL 2. Depth, shadow
and reflection runs only look up the first zone texture. The three frame textures keep their storage until the
lamp or motion data needs more rows, as the character bone texture does.
The push blocks are ranges of one uniform buffer. A shader's `out` and the next one's `in` meet by name, not by number, and
a wrong name is only a warning: the pixels then read garbage. The sun's shadow map is an array of one layer.
An object's textures have a sampler for each role instead (`object_textures.glsl`), and its matrix is a uniform block
beside its push block. A particle's vertex names its texture, so a stream is cut where a ninth is needed, which keeps
the order back to front. A character's bones are a floating-point texture (`actor_bones.glsl`), its textures have a
sampler for each role (`actor_textures.glsl`), and its material and lamp record are a uniform block. Neither GLSL 3.30 nor GLSL ES 3.00 has sample masks: the build takes the shaders' writes out.

**Building it.** `HAILSTONE_RENDER_OPENGL`, on except on macOS. **Testing it.** As above, with
`HAILSTONE_TEST_RENDERER=opengl`; it runs on Linux as well.

### Metal

On Apple Silicon with macOS 14 or later, choose **Metal (experimental)** and restart, or use `--renderer metal`.
Look for `Renderer: metal` and `Metal presentation` in the log. The usual fallback to Vulkan applies if the module,
window or device fails to start.

The native module builds the same list of scene sources as Vulkan. The client, viewers and UI use the same
factories, draw order and frame lifecycle. The passes still describe resources and commands with Vulkan types.
Inside `hailstone_metal.dylib`, those handles refer to Metal objects and a private table sends the operations
directly to Metal render, compute and blit encoders. A single Metal queue submits work and presents SDL's
`CAMetalLayer` drawables. Hidden captures use offscreen Metal textures. On macOS only the Vulkan renderer
uses MoltenVK.

`cmake/MetalShaders.cmake` takes the scene's compiled SPIR-V, including the motion, preview, lighting, SMAA and
FSR variants, and ImGui's embedded shader arrays. At build time `tools/metal/shaders.cpp` uses SPIRV-Cross to
generate Metal source and a table of resource indices, threadgroup sizes and shader fingerprints. Xcode compiles
the library. Vertex functions cover both signs of viewport height. The module looks up each shader by the exact
bytecode the pass supplied. Keep the SPIR-V files and `shaders/hailstone.metallib` from the same build.

A pixel shader's output has four components in the Metal source, whatever the GLSL declares. Metal refuses a pipeline
whose output has fewer than its target ("does not have enough components for the pixel format"), where Vulkan leaves the
rest undefined: the motion is a `vec2` in a target of four. The build stops at a narrower output.

The device must support the Apple 7 GPU family and tier 2 argument buffers for the scene's texture arrays.
The module uses the existing inline recording and fixed-count indirect draw paths. Secondary command
recording, compact indirect counts, ray queries, variable rate shading, upscaler add-ons (they take Vulkan's
handles) and cross-process GPU sharing are unavailable. The scene uses raster lighting, and the built-in
upscalers with Apple's beside them ([MetalFX](#metalfx)). Image quality and performance relative to Vulkan still need measurements on a Mac.

**Modern lighting.** The client enables the Depth Pre-pass by default on Metal as on Vulkan. An explicit choice in
Options takes precedence. In crowded or built-up areas the GPU can skip lighting for surfaces hidden by nearer
geometry. See [Depth pre-pass](#depth-pre-pass) for the coverage rules and the trade-off at coplanar surfaces.
Coarse Lamp Light requires variable rate shading. Metal lights the zone at full rate even when the option is set.

The shared shaders index the selected sun cascade and lamp shadow entry directly. Passing
the entire arrays into a shader function made the Metal translation copy them into per-thread storage. Both AO
filters consume four gathers directly and skip the depth weights when all sixteen terms are fully open. The client
and zone viewer check water visibility before drawing. When only opaque depth is needed, they keep the MSAA colour
samples and resolve colour at the end of the scene. Visible water still gets the intermediate colour resolve too.

Metal delays opening a depth-only pass that would just load and store the same shadow layer until a draw needs it.
Empty faces keep their cached depth. Clears and resolves still run.

A run of compute dispatches stays in one encoder, with a memory barrier where Vulkan has its pipeline barrier (bloom,
FSR 3.1's passes, the cloud mask). While the passes are timed, each pass label still starts its own.

**Compiled pipelines.** `render/metal/pipeline_store.h` keeps them between runs in `MTLBinaryArchive` files,
`cache/metal-<key>-<n>.pipelines`. The key is a hash of the GPU's name, the macOS version and the library's Metal source
(`metal::library_hash`); the files of other keys are deleted at the start. A pipeline that is in none of them is
compiled, and put into this run's own archive on a queue of low priority, which writes the next file at most every ten
seconds and when the device goes. The log tells how much was read and added. A damaged file is made again.

An archive that was read from a file is not added to: on an M4 Max Metal could not write such a one again ("expecting
'fragment' stage in pipeline no. '150'"), and nothing new was kept from then on. After 32 files the next run starts with
none. Where a file cannot be written, the pipelines at fault are looked for by halves and left out
(`metal::writable`), and the log says how many.

A pipeline has up to four states: as made or for one sample (`early_resolve`), each for either sense of the viewport's
height. One is made at once, so a pipeline that cannot be made is told then. The others a frame will want are compiled
by Metal's own threads meanwhile. A state that a frame needs and is not ready is waited for, and the log says so: `Metal:
a frame waited 12.3 ms for the pipeline of hs_zone_vert and hs_zone_frag`.

**The display's images** (`render/metal/drawable.h`) can only be drawn into (`framebufferOnly`), so they stay compressed
on the way to the display. The frame a screenshot is taken in asks for one that can be copied; a screenshot asked for
in the middle of a frame is taken in the next.

**Without vertical sync** a thread requests the next display image ahead of the frame
(`render/metal/fetch_ahead.h`). In visible interactive play the renderer gives it up to one refresh (at most
25 ms). If none arrives the game continues updating and skips recording the scene for that frame. This avoids
competing for the GPU with other windows to draw a picture the player cannot see. Frame generation keeps its own
pacing. Hidden windows and screenshots can still draw offscreen. Benchmarks and `/debug_perf_gather` retain
the throughput path, which can draw offscreen when the preceding drawable is less than a refresh old.

`/debug_perfdump` reports the share of rendered frames that acquired a drawable and counts skipped draws
separately. While timing is on, Metal's `presentedTime` callbacks measure display cadence and count displayed
and dropped drawables. A callback can arrive several frames later. The displayed rate can be lower than the
render rate, especially in a throughput test.

**GPU times.** `/perf` shows elapsed GPU time for the scene command buffer separately from the span between
the first and last sampled stages (`render/metal/pass_times.h`). Metal's paired CPU and GPU timestamps calibrate
the stage counters. Simultaneous stages count once, first for pixels, compute or copies, then vertices. Uncovered
intervals appear as **unattributed between encoders** or **unattributed around MetalFX**. Either can include
scheduling. A GPU without stage counters gives one **Metal frame** row, the elapsed command buffer time.
Compare these with **Frame fence** and **Acquire image** under **Frame sections** and the named encoders in
Xcode. Timing is opt-in and adds no queue submission or wait.

Each completed GPU sample enters the last 60 samples once, even if the HUD is cached. Closing `/perf`, zoning
or changing the upscaler, resolution, focus or frame caps clears Metal's GPU history. Late readbacks from
the previous setup are discarded. `/debug_perfdump` gives the sample count, age of the last readback in updates,
CPU update IDs and Metal frame IDs.
It also counts which frames interrupted the scene for depth reads, copied depth or colour, or omitted the
translucent snapshot. Percentages use the sampled frames. Each reason counts the full scene area in pixels once
per affected frame, regardless of how many pixels the shader touched. Several readers can share one snapshot,
so their totals overlap.

#### 16-bit maths

Apple's GPUs work faster in 16 bits than in 32, and hold twice as many values in the same registers. Metal's library
therefore takes a build of the colour-heavy shaders with their colour maths in 16 bits (`HAILSTONE_HALF_STAGES` in
`cmake/Shaders.cmake`, `HAILSTONE_HALF`): the final pass from the encoding on, the bloom's filters, the textures'
conversion to linear light (`to_linear`), and FSR 1, whose own 16-bit path (`A_HALF`) does it. Positions, distances,
texture coordinates and the AgX curve stay in 32. `real` in `shaders/half.glsl` is 16 bits in those builds, a float in
all others.

The installed SPIR-V stays in 32 bits, and every other renderer uses that. `hailstone_msl` translates the 16-bit file of
the same name (`build/shaders_half/`) and records it under the installed file's hash, by which the renderer finds it.
On a Radeon RX 9070 XT the pictures differ by one step on a fifth of the pixels, and by more on 1 in 1,000 (an edge that
SMAA takes the other way); with FSR 1, by 2 to 4 steps on 2 to 4 % of them.

#### Tile memory

Apple's GPUs draw a rendering tile by tile in memory on the chip. Three things follow that a desktop GPU does not have:
samples cost memory traffic only when a rendering stores or loads them, a solid surface hides what is behind it before
anything is shaded (but only with a pixel shader that neither discards nor writes a sample mask), and every rendering has
a price of its own. `DeviceCaps::tile_memory` (Metal's module; any GPU with `HAILSTONE_GPU_FALLBACKS=tile-memory`, but
for the first part) draws for that, in eight parts (`render/scene_options.h` `tile_part`):

| Part | What it does |
| --- | --- |
| `early_resolve` | With MSAA, the scene's last split (`begin_translucent`) resolves the samples and goes on with one: water, glass, particles and the haze draw into the resolved picture. The samples are then never stored, 400 MB each way at 4K with 4x. What is drawn after the split has unsmoothed edges of its own; what it is drawn over is smooth. The grass is drawn before the split, so its blades stay smooth, and so the water's copies of the scene hold it. Metal alone (`single_sample` in `render/metal/pipelines.mm` makes a multisampled pipeline's one-sample twin). |
| `solid_shaders` | Characters' parts without an alpha test use builds of their shaders without discard and sample mask (`actor_solid.frag`), and none at all into the shadow maps, on every GPU in the scene's renderer (`solid_shaders` switches it for objects on a tile GPU and, with scene motion, for the zone's solid pipeline). They are drawn first, then the parts with an alpha test. The motion builds also write the previous position and reactive mask. Objects under the isometric camera's cut keep the regular shader. In the Vulkan and Metal scene renderer a character skips a lamp out of reach before the carried lamp's evenness (`actor.frag` `kLampFirst`, specialization constant 7); previews, OpenGL and Direct3D 12 leave it off. |
| `cutout_prepass` | With MSAA, the depth pre-pass is left to the zone's cut-outs (`zone_cutout_prepass`): their depth, the solid ground, then their colour. The depth comes first because a discard has the GPU shade the ground waiting under it, hidden or not. With one sample the whole pre-pass stays. |
| `layered_cubes` | The faces of the lamps' shadow cubes drawn in a frame are one rendering with a layer a face (`VkContext::begin_point_shadow_layers`, `*_point_shadow_layer.vert`), not one each. The live cubes' copies of their caches all come before it. |
| `merged_passes` | Fewer renderings, for each one stores and loads the whole screen (a split of the scene at 4K costs 200 to 260 MB with one sample). The zone's edge fog is laid over the scene inside the final pass (`post_fused.frag`), not in one of its own. The bloom's six small steps are compute (`render/bloom_compute.h`), without renderings. The target ring is painted by the ground's own shaders, and the scene's last split is left out where nobody reads what it copies (both below). |
| `plain_surfaces` | The zone's plain opaque surfaces (`zone_plain_surface`: the classic effect with no water, lava, EQG or texture pack maps, height map or classic relief, and no weather) use builds without the code for the rest (`kPlainSurface`, a specialization constant): `tile_zone.frag` and `tile_zone_light.frag` on a tile GPU (on a Radeon RX 9070 XT at 4K the zone's colour pass takes half the time), and on a desktop GPU without scene motion `plain_zone.frag`, `steady_plain_zone.frag` and `plain_zone_light.frag` (`HAILSTONE_ZONE_PLAIN`, `render/zone_plain_build.h`, without the tile builds' ground rings) for opaque draws and the light pass where `zone_plain_wanted` holds, and `classic_zone.frag` (`HAILSTONE_ZONE_CLASSIC`, `zone_classic_wanted`) for Classic's opaque pipeline. Most of a zone is plain; the full build holds registers for everything it could be asked for. The motion builds use the same specialization for eligible surfaces. |
| `near_cutouts` | The depth pre-pass draws the zone's cut-outs (leaves, fences) nearest first, in four bands of distance (`zone_band_runs`): a leaf behind one that is drawn already fails the depth test before its texture is read. A desktop GPU tests such a pixel after its shader, as the shader decides its depth, so neither its times nor its pixel counts change; the gain on Apple's is not measured yet. |
| `clouds` | The volumetric clouds behind the world are marched a quarter as often, by the last frame's depth, with MSAA too; and their image has no more texels than a 4K screen's ("Volumetric clouds: cost and compositing"). |

The temporal uniform block has one mapped buffer per completed frame slot on tile GPUs. The shadow set follows
that slot, including the first frame without rings.

Metal subdivides a 64-unit cell above four static lamps. The original subdivisions above 24 still get the first
claim on the budget. Up to 512 more cells can split without ranking or changing the order of contributing lamps.
`HAILSTONE_METAL_LAMP_GRID=8` and `=24` select the intermediate and original thresholds at zone load.

At eight or more dynamic lights the main view uses conservative 16 by 16 pixel tile lists. The CPU writes separate
128-bit row and column masks after the frame's lamp shadow entries. The fragment intersects them before visiting
the surviving lights in order. A light crossing the camera plane covers every tile. For broad coverage or no
projection the renderer tries three wrapping world-space slab masks instead. When those are broad too, the original
loop runs. Overlaps, light facing and shadows are still evaluated at the pixel. `HAILSTONE_METAL_NO_LIGHT_MASKS=1`
selects the original loop.

Two comparisons are opt-in on Metal. Both keep the ordinary encoder path where unavailable.

- `HAILSTONE_METAL_ICB=1` lets a GPU kernel turn the fixed zone visibility list into indirect indexed commands.
  The renderer executes each eligible material range in order. Check the log for `Metal zone ICB active`.
- `HAILSTONE_METAL_RESIDENCY=1` uses macOS 15 residency sets for large sampled material arrays after their first
  completed use. Writable textures, an array change and the first upload keep explicit resource declarations.

Whatever the parts, a multisampled rendering that is split decides what it stores at its end (`render/metal/sample_pass.h`):
the samples only if the next rendering loads them, a colour resolve only if someone reads it.

The scene is split where a later draw reads its depth or colour, which `merged_passes` avoids as far as it can:

- The target ring needs the ground's depth without the characters (`begin_depth_projectors`: "world before
  projectors"). Instead the zone's and objects' opaque shaders paint it on the pixel at hand
  (`shaders/ground_rings.glsl`, `VkContext::set_ground_rings`; the builds `tile_zone.frag` and `tile_object.frag`). The
  client asks first whether all of the ring lies on drawn ground near the feet (`ring_on_ground`). Over a ledge, in the
  air or in deep water, with **Target Ring Through Models**, with a plugin's decals in the world, or with classic
  lighting it stays the decal, with its split. With temporal upscaling the integrated ring contributes its own
  opacity to the reactive mask and leaves the ground's motion intact.
- Water, flames, particles and spells' bolts read the copies of `begin_translucent`. With none of them in view
  (`FrameInfo::snapshot_unread`) a one-sample frame without tile memory skips the split, and with `merged_passes`
  the split is skipped on a tile GPU too and MSAA then stays on for what is see-through too.

`/debug_tile_memory` switches the parts off and on in play, and `/debug_perf_gather` measures the frame without each
(docs/dev-ui.md); the zone viewer's `--tile-off "<part> ..."` leaves them out of a run. `tests/renderer_module_test.cpp` draws a room without them and with each and compares the pictures;
`HAILSTONE_TEST_PICTURES=<folder>` keeps them.

**Building and checking.** The macOS build enables `HAILSTONE_RENDER_METAL` by default for arm64 only.
Use `-DHAILSTONE_RENDER_METAL=OFF` to leave it out. Building the module needs Xcode's Metal toolchain.
Check with `xcrun --sdk macosx metal --version`. If it is missing on Xcode 26, install it with
`xcodebuild -downloadComponent MetalToolchain`. To check that Metal runs without a bundled Vulkan driver, configure a clean build with
`-DHAILSTONE_MOLTENVK=OFF`, then pass `--renderer metal`. For comparisons, keep both renderers available.
From the repository root, with `EQ_GAME_DIR` set for the comparison only, run

```sh
MTL_DEBUG_LAYER=1 HAILSTONE_TEST_SHADER_DIR="$PWD/build/shaders" build/hailstone_tests -tc="Metal renderer:*"
python3 tools/renderer_parity.py --reference build/hailstone/hailstone --candidate build/hailstone/hailstone \
  --renderer metal --game-dir "$EQ_GAME_DIR" --out build/metal-comparison --bench 300 --repeat 3
```

The first command checks module selection, MSAA, TAA, FSR 3 history on supported devices, HUD composition,
pixel readback and textured geometry after simulated device loss in a hidden window without game data. It also
compares Modern frames with and without an intermediate colour resolve and exercises both AO sizes.
The comparison alternates renderers and checks the active renderer, resolution and quality settings.
Add `--scene pok --scene pok_1x --scene pok_depth --scene pok_smooth` for a fixed daytime view in Plane of
Knowledge with dithering off. The first uses Modern lighting with 4× MSAA.
The middle two use Modern with MSAA and both kinds of shadows off, first without and then with the depth pre-pass.
The last uses Smooth with MSAA off. The viewer draws flora only in Modern, so also compare the same view in the client.
Keep the captures private. Also check a visible window, resizing, Retina scaling and presentation with vertical
sync on and off.

## Experimental rendering options

Both UI packs offer a rendering preset and individual overrides in Display. Restart to apply changes.
The original preset keeps the experiments off. Presets leave the existing lighting mode, MSAA, depth prepass,
ambient occlusion, clouds and upscaler choices alone.

| Preset | Character detail | Modern lighting additions |
| --- | --- | --- |
| Original | Full | None |
| Economy | Stream textures, reduce distant animation rate | None |
| Balanced | As Economy | Horizon AO and surface detail |
| Cinematic | Stream textures, full animation rate | All except ray lighting |

In the configuration, `display.render_preset` accepts 0 through 3 in that order. No preset changes GPU culling:
`display.gpu_culling` takes 1 for CPU, 2 for Adaptive (the default; 0 also means it) and 3 for GPU. It needs modern
lighting, the depth prepass and single-sample depth; without one of them the CPU path runs. The other `display.` keys take 0 for preset, 1 for off
and 2 for on. They are `actor_stream`, `animation_lod`, `horizon_ao`, `indirect_light`, `planar_water`,
`light_shafts` (including cloud shadows), `surface_detail` (including plants and characters), `world_light`
and `world_fx`. Only Cinematic enables the last two by default.
The broker requires a separate process and session credentials. No preset starts it.

Environment settings override those choices. The standalone viewer takes none of them from the configuration, only
from the environment; without `HAILSTONE_GPU_CULL` it culls as the game does by default, Adaptive (`0` CPU, `1` GPU,
`auto` Adaptive). Set `0` to repeat the measurements below that name CPU culling.
For a comparison on Linux with a local game folder, use the same camera and time for each run.

```sh
HAILSTONE_GPU_CULL=1 HAILSTONE_LIGHTING_PLUS=1 HAILSTONE_ACTOR_STREAM=1 \
  build/hailstone/hailstone --zone qeytoqrg --pos 0 0 300 --stand --look 35 -8 \
  --time 12 --lighting modern --msaa 1 --depth-prepass --verbose
```

### GPU visibility

`HAILSTONE_GPU_CULL=1` moves opaque zone colour draw selection to compute. It needs modern lighting, the depth
prepass, a depth that proves what is hidden at every sample, multi-draw indirect and indirect first instances. With
one sample that is the depth itself; with MSAA the farthest sample of each pixel is resolved after the pre-pass, into
a depth image of its own, which needs a device whose depth resolve offers `VK_RESOLVE_MODE_MIN_BIT` (reverse Z: the
least depth is the farthest). Other configurations keep CPU draws. Transparent surfaces, water and shadows still use
the CPU path.

**Two rounds** (with indirect draw counts). The pre-pass draws first only the blocks the last read result showed, or
one at most 8 frames before it (`early_block`). The selection tests every block against that depth; what shows goes
to the light and colour passes, and what shows and was not drawn also into a late list, which `draw_depth_late`
draws into the depth right after ("zone depth late"). The first round's depth is never nearer than the final one,
so it hides nothing that shows: a wrong first list (a turn, a jump) costs time, not pixels. The selection's result
is 2 frames old. Without a result of the last 3 frames (a zone's or a try's first frames), without GPU culling, with
classic lighting or with MSAA on a device without that resolve, the pre-pass draws everything at once as before.
`HAILSTONE_EARLY_CULL=off` turns the first round off; `stale` keeps the first result for ever, to test a wrong list.

The pre-pass supplies this frame's depth, including cutouts. The two reductions store the minimum reverse depth in
8 by 8 and 64 by 64 pixel tiles. A clear pixel prevents that tile from hiding geometry. Each chunk tests the view
planes, its placement's distance band including the fade, and the tiles under its projected bounds. Near-plane
intersections and very large rectangles skip occlusion. With indirect draw counts, the renderer splits each material into
consecutive runs of at most 256 chunks or the device's indirect draw limit, whichever is smaller. One workgroup
packs each run in order. Submitting the runs in that order preserves depth ties. Without indirect counts or with
more than 65,535 runs, rejected draws have zero instances and calls split at the device's limit. The CPU skips materials that drew nothing in the prepass.

**Adaptive** (`HAILSTONE_GPU_CULL=auto`, `render/cull_choice.h`) picks the CPU or the GPU each frame from triangle
counts, not frame times, so it works at a frame cap and with VSync. The selection's cost, in triangles of one pass, is
`0.018 x pixels + 5.8 x chunks`, from Umbral at 4K on an RX 7900 GRE (0.122 ms with 40,803 chunks, 0.32 ns a hidden
triangle; on other cards the constants are a guess). The triangles saved are the hidden ones times the passes that draw
them: 2 where the zone's light pass ran, else 1. With two rounds the pre-pass saves them too, weighed 0.6 of a pass,
and the second round adds `3.1 x chunks` to the cost. Whether the GPU earns its place is decided by how much of what
was sent it hid, and by the saving still reaching three quarters of the cost:

- While off, nothing is tried until the pre-pass's triangles times the passes reach 1.5 times the cost.
- A try uses the GPU until its first counts arrive, about 3 frames. It stays on if it hid at least half of what it sent
  and what it hid weighs at least 0.75 times the cost. A try with no counts after 8 frames has failed.
- After a failed try or turning off, the next try waits 2 seconds, or 0.25 seconds once the load is 1.25 times that of the failed one.
- While on, 30 results in a row turn it off where it hid under 40 % of what it sent, or what it hid weighs under
  0.75 times the cost.
- A zone too small to ever pay (its whole pre-pass at 1280 x 720) makes no visibility buffers.

The hidden share is the figure that picks right where the hidden triangles alone did not: in the table below the view
that gains almost nothing (`long`) hides 16 % of the triangles sent, while the views that gain hide 62 % or more. The
start and stay thresholds (50 % and 40 %) keep it from flickering near that edge, and the cost floor still keeps it off
where there is too little to hide. The Bazaar never starts a try: its load is under 1.5 times the cost.

Measured in the zone viewer at 3840x2053 on an RX 7900 GRE, 600 frames each, one run per row [M]. `off` forces the CPU,
`on` the GPU. Hidden share is `(sent - kept) / sent` from the GPU's counts, except the Bazaar's, which is the last
frame's drawn zone triangles of `off` against `on` (56,032 and 38,456) because it never tries on the GPU. The last
column is the new rule's choice from those figures, not another run.

| View | off (ms) | on (ms) | Hidden share | Adaptive |
| --- | ---: | ---: | ---: | --- |
| Jaggedpine live | 4.107 | 3.571 | 0.67 | on |
| Jaggedpine entry | 4.318 | 3.430 | 0.78 | on |
| Jaggedpine forest | 4.034 | 3.202 | 0.76 | on |
| Jaggedpine long | 3.214 | 3.187 | 0.16 | off |
| Umbral | 3.441 | 3.217 | 0.63 | on |
| Bazaar, empty | 1.556 | 1.652 | 0.31 | off |
| Bazaar, 40 characters | 2.249 | 2.352 | 0.31 | off |
| Jaggedpine live, turning | 3.469 | 3.270 | 0.67 when on | on |
| Umbral, turning | 2.274 | 2.249 | 0.62 when on | on |

Switching changes no pixel. The log names each change at info level, with the triangles sent and kept.
The triangle counter comes from the previous use of the same frame slot, so it lags a moving camera.

### Character detail

`HAILSTONE_ACTOR_STREAM=1` streams eligible HD character colours and matching normal and roughness maps on BC-capable devices using private textures.
The small mip chain remains available while one full chain at a time is read on the file thread. Every 12 frames
the nearest wearer determines priority. A texture can enter at 120 units and stay through 150, within 64 MiB
and the available heap budget. The zone and character renderers plan against the same local heap allowance,
reserving up to a quarter for characters while both are active. Render targets and other allocations count
against headroom. A result for a recycled slot is ignored. Masked and layered colours and previews keep
their usual paths. The model viewer can exercise this with `--model HUM --luclin`.
Without an eligible pack image there is nothing to stream.

`HAILSTONE_ANIMATION_LOD=1` lets small, distant characters reuse a local pose for 33 ms from 90 units and
66 ms from 220. Their positions and orientations still update every frame. Focus characters, non-looping actions,
transitions and newly visible models get a fresh pose.

The animation workers reuse the preceding model-space pose for synchronized copies of the same mesh and clip.
Layered actions, live bones and posed attachments retain independent poses. Each instance keeps its transform
and motion history. Previous matrices go directly into the current frame slot's mapped motion buffer.

### Enhanced modern lighting

`HAILSTONE_LIGHTING_PLUS=1` enables the following effects together in modern lighting.

- Ambient occlusion integrates the visible horizons in three slices with four depth samples on each side.
  The existing AO switch, close and far fades and bilateral filter still apply. With temporal upscaling, horizon sampling
  and indirect light rotate through eight phases at scene resolution. The resolve filters the lit colour using
  motion and history rejection. Without a temporal resolve the patterns stay fixed.
- Over grass that occlusion lets thin occluders through. A blade a pixel wide used to hide as much sky as a wall, so
  the lawn shimmered in the wind. Where the depth turns back between a pixel's samples (`ao_turns`, `ao_thin_share` in
  `shaders/ao_kernel.glsl`), an occluder standing in front of the surface fades out sooner. Walls and corners keep
  their shading. With every preset, a blade's end narrower than about three pixels also loses its bright tip
  (`shaders/lawn.frag`). In Qeynos Hills (qeytoqrg, 1280 x 720, OpenGL, SMAA) the frame-to-frame change beyond that of a
  4 x 4 supersampled picture fell from 3.6 to 2.3 of 255 for near grass, and from 2.4 to 1.8 far off. 4x MSAA steadies it
  further.
- One screen-space diffuse bounce gathers nearby scene colour. Short contact shadows trace towards the sun or moon
  itself, from its view-space direction (`render/contact_sun.h`), not the sun shafts' projected sun: they no longer
  need the sun in view and stay while turning. They take away only direct light, at most 25 %, less where ambient
  light fills the pixel (in full sun as before, never more); they need Indirect Light and a sky with sun or moon
  light. Both have limited range and lack geometry outside the image.
- Water rejects screen-space hits across depth discontinuities. One visible, nearly horizontal water height
  also gets a 512 by 512 mirrored view of static opaque classic-material scenery, including scenery outside the
  main view. Prepared characters and moving objects contribute opaque and cutout parts above the water, and the
  fires their flames ("Fire"). Particles are not in it.
  The capture uses simplified lighting and resident textures. Other heights use screen and sky reflections.
- Six samples of shadowed air along the view ray add light shafts behind gaps in scenery. The cloud pass projects
  its density and wind along the sun into a 128 by 128 shadow map for nearby scenery. It omits fine cloud detail.
- Terrain blends rotated detail at a second scale and softens distant mips. Distant plants shrink before removal.
  Only a native specular material or a pack roughness map adds sky reflections to characters.
  The reflection fades with roughness. An authored environment map takes precedence.
  Cutout vegetation gets backlighting and a more stable distant
  normal, and grass uses fractional sample coverage with MSAA. Mapped surfaces broaden highlights when normals
  vary within a pixel and reflect the sky and ground according to viewing angle and roughness.

### Local lighting and soft shadows

Set `HAILSTONE_WORLD_LIGHT=1` or choose **Local lighting and soft shadows**. This works independently
of `HAILSTONE_LIGHTING_PLUS`. The following effects require modern lighting.

- Nearby characters and doors sample a 7 by 7 by 3 grid built from the zone's baked colours and sky
  visibility. Each cell spans 24 world units. Moving one cell sideways replaces 21 samples. At the edges
  and in gaps the shaders fall back to the player's eased ambient probe. Floors and walls can leak light
  between nearby rooms. Glossy equipment uses the authored specular mask with a GGX highlight. Rough
  surfaces pick up the local colour where no environment map is available.
- The first two sunlight cascades estimate how far the casting surface is from the receiver with four
  depth samples. The filter radius ranges from 0.72 to 2.3 texels. The far cascades keep their old filter.
- Stock terrain retains its preset's sampling and original texture gradients.
  On native heightmaps modern lighting blends three rotated, offset samples at every preset.
  Adjacent triangles share the same samples along their edge. Quarter turns preserve whole texture repeats
  across tiles and turn the filtering gradients with the grain. Two broader scales of colour variation cross
  tile boundaries without changing the coverage masks. Mapped scenery reduces normal contrast in the distance.
- With colour grading enabled, the grade picks up more of the zone's fog tint. Dark interiors can gain
  up to 25% before tone mapping. The exposure follows the local probe, so a spell flash cannot drive it.
- Water glints and transparent edges adjust the temporal history weight. When indirect light is enabled,
  a midpoint depth check reduces colour bleeding through foreground objects.

### Mist and world interactions

Set `HAILSTONE_WORLD_FX=1` or choose **Mist and world interactions**. The client adds drifting
mist to outdoor haze, dust motes to the zone particle pass and a softer depth fade to smoke. Sunlit
patches dry sooner after rain. The client keeps up to 32 nearby tracks and eight recent marks for up
to four seconds. Alternating steps press down grass, make ripples and leave temporary impressions on
snow or wet ground. Spell impact cues can produce a brief ring near the target's feet. These effects
use movement and proximity to a surface, so they can miss a contact or appear on an adjacent surface.
They have no collision or gameplay effect. The standalone zone viewer has no live character tracks.

In modern lighting this switch also changes grass, ground and character shading.

- Grass blades vary in height, width, lean and colour. Their roots stay inside the same ground patch.
  The current and previous animation frames use the same placement. Light through the tips is warmer
  in the sun and fades in shadow. The number of tufts follows the grass densities.
- World-space noise changes the proportions of adjacent terrain layers only where both are present.
  Single-texture natural ground gets a subtle colour variation on upward-facing surfaces.
- Named cloth, leather, metal, skin and fur materials scatter sunlight differently. Classic bear and
  human textures have a few additional visual presets. Explicit highlights and texture pack maps
  take precedence. Unrecognized materials retain their usual shading.

### Fixed camera comparison

Linux, Radeon RX 9060 XT, RADV, HD pack, 2560 by 1440, offscreen. The viewer used `--pos 0 0 300
--stand --look 35 -8 --time 16 --lighting modern --msaa 1 --depth-prepass --no-vsync --bench 600
--bench-settle 1`. Both runs used CPU culling and `HAILSTONE_LIGHTING_PLUS=1`. Each number averages
two runs in alternating order, in milliseconds per frame. Reported GPU memory was unchanged at 0.1 MiB
precision. The fixed views include nearby walls and exclude crowds, movement and the player's upscaler.

| Zone | Both off | Both on | GPU MiB |
| --- | ---: | ---: | ---: |
| Qeynos Hills | 3.635 | 3.863 | 411.2 |
| Plane of Knowledge | 4.905 | 5.115 | 483.6 |
| Greater Faydark | 4.800 | 4.996 | 457.9 |
| East Freeport | 3.327 | 3.468 | 455.1 |
| Lavastorm | 3.030 | 3.173 | 347.3 |
| Unrest | 3.663 | 3.850 | 380.7 |

In a separate Qeynos Hills run with the FSR 4 provider at native 1440p, 4096 shadows and rain at
intensity 6, the same comparison went from 8.65 to 8.80 ms. Reported GPU memory stayed at 840.7 MiB.
All six original fixed views matched the baseline pixel for pixel when both new switches were disabled.

### Experimental ray lighting

**Ray-traced indirect lighting** starts off in every preset, including Cinematic. To try it, open
**Options → Graphics & Display → Advanced rendering** in Modern or **Options → Display** in Gamepad. Enable the switch
and press **Apply** (or restart the client). To turn it off, clear the switch and Apply or restart. Changing presets leaves the
switch alone. The choice is shared across characters in `hailstone.ini` as `display.ray_light`
(0 off, 1 on). Modern's **Restore Default Graphics** clears it.

Ray lighting requires modern lighting and Vulkan support for ray queries, acceleration structures
and buffer device addresses. On unsupported devices the client keeps raster lighting.
`HAILSTONE_RAY_LIGHT=1` or `HAILSTONE_RAY_LIGHT=0` overrides the saved setting for one launch.
The standalone zone viewer uses only the environment setting.

At zone load the renderer builds acceleration structures for up to 1.2 million static opaque triangles.
Moving models, foliage that sways, cutouts and distance-dependent models do not participate. The
renderer skips ray lighting if the zone exceeds the limit or the build fails. Colour comes from
the smallest texture mip when a single texel is available, otherwise neutral grey.

Each frame 75 probes sample a 5 by 5 by 3 grid around the camera, spaced 12 world units apart.
Each traces 32 directions and checks sun and local light visibility from the first hit. Diffuse
light changes with the sky, the sun or moon and up to eight nearby lights. Characters and moving
objects receive indirect light but do not block these rays. Direct shadows still use the shadow maps.

The next use of each frame slot reads its completed grid after the usual fence. Samples accumulate
while the grid stays in place. The shaders interpolate nearby probes, reduce light through walls
using directional hit distances and fade to the usual lighting at the grid boundary. Thin walls,
overlapping floors and rapid movement can still cause leaks or changes in brightness. Ray lighting
adds zone load time, GPU memory and per-frame work.

#### Ray lighting measurements

Fixed outdoor views on Linux with a Radeon RX 9060 XT, RADV, HD textures, native 2560 by 1440
FSR 4.1.1 and 4096 shadows. The viewer used CPU culling, modern lighting, both world switches and
enhanced lighting. The camera used `--pos 0 0 300 --stand --look 35 -14 --time 8` with a single
sample, depth prepass and no frame cap. Each entry gives the median of three 600-frame runs after
a one-second settle. Run order rotated each round.

| Zone | Shaders | Mean ms | 95th percentile ms | GPU MiB |
| --- | --- | ---: | ---: | ---: |
| Western Karana | Previous | 7.646 | 8.241 | 856.3 |
| Western Karana | New surfaces | 7.663 | 8.239 | 856.3 |
| Western Karana | New surfaces and ray lighting | 7.768 | 8.414 | 874.7 |
| Qeynos Hills | Previous | 8.842 | 9.403 | 837.5 |
| Qeynos Hills | New surfaces | 8.848 | 9.489 | 837.5 |
| Qeynos Hills | New surfaces and ray lighting | 8.912 | 9.513 | 851.3 |

All runs used the same executable. The previous shaders were rebuilt for the new lighting buffer
layout and reproduced the four saved reference views exactly. With world effects disabled and ray
lighting off, the new shaders matched the previous shaders in Western Karana, Qeynos Hills, Greater
Faydark and Unrest. These measurements exclude loading, camera motion and live crowds.

### GPU experiments

The renderer tests include an optional compute experiment. Use a Vulkan device supporting buffer
device addresses, ray queries and acceleration structures. From the repository root on Linux run

```sh
SDL_VIDEO_DRIVER=offscreen HAILSTONE_TEST_SHADER_DIR=build/shaders HAILSTONE_TEST_RAY_QUERY=1 \
  build/hailstone_tests -tc='*ray query lighting*'
```

Two probes fire 64 rays apiece for two updates, recording diffuse light and two distance moments above
and below a synthetic ceiling. The same dispatch checks HDR10 and linear scRGB encodings for a 203 nit
reference white, plus sphere culling on meshoptimizer clusters. The test grid has 8192 triangles in 87
clusters. The GPU retained 53 against the test plane and agreed with the CPU for every cluster.
The test also traces a red floor with the zone lighting pipeline, checks light on either side and
switches off the sun to check that the bounce fades. The client still draws indexed geometry and presents SDR. The X11 surface tested
here advertised neither HDR10 nor linear scRGB. Wayland had no display available to the probe. Larger probe volumes,
dynamic geometry, GPU draw submission from meshlets and an HDR display path need separate evaluation.
For the test-only tiled neural texture decoder see [Texture formats](formats/textures.md#intel-tsnc-experiment).

### Viewer measurements before splitting long material runs

Linux, Radeon RX 9060 XT (RADV), HD pack, 1920 by 1080, modern lighting, single-sample depth prepass,
offscreen, VSync off. The same camera as above in each zone, with `--bench 900 --bench-settle 1`.
Each entry is the median of three runs' mean frame times in milliseconds, rotating the order of the three
configurations. Lower is faster. These are fixed views, including near walls in the last three zones.

The GPU columns force compute culling. Enhanced lighting uses the single-frame path with temporal upscaling off.
The benchmark repeats any run that overlaps compilation or the test suite.

| Zone | CPU (ms) | GPU (ms) | GPU and enhanced lighting (ms) | GPU culling buffers (MiB added) | Lighting (MiB added) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Qeynos Hills | 1.941 | 2.049 | 2.262 | 2.6 | 2.2 |
| Plane of Knowledge | 2.854 | 2.888 | 3.083 | 2.1 | 2.1 |
| Greater Faydark | 2.972 | 3.080 | 3.276 | 6.5 | 0.1 |
| East Freeport | 1.742 | 1.848 | 2.011 | 1.2 | 2.1 |

GPU culling reduced draw calls and took longer in all four views. Adaptive selection can return to CPU,
though it retains the GPU buffers for the next trial. Memory figures are differences in median reported GPU usage.

### Profiling long material runs

In Greater Faydark one material had 21,645 chunks. A single 64-lane workgroup needed 339 iterations.
Each material is now split at 256 chunks, four 64-lane passes. An earlier measurement with a
1,024-chunk limit brought the longest loop down to 16 iterations and raised the workgroup count from
169 to 225. With `--gpu-timing --frames 750`, visibility selection fell from 0.240 to 0.033 ms then.
Depth reduction stayed at 0.022 ms. That measurement found smaller limits (128, 256 and 512) added
draw calls without improving frame time.

Repeating the viewer benchmark above with three runs per path gave 2.963 ms for CPU and 2.892 ms for
the split GPU path. The 2.4% gain falls below the adaptive threshold. With enhanced lighting on, CPU
and split GPU screenshots matched byte for byte in all four views at frame 120 with a fixed time step.

### Live Plane of Knowledge

One run per configuration on a test server with the same GPU, HD pack, resolution and depth settings,
`--bench 3000 --bench-settle 10 --no-vsync`. Each averaged 401 zone spawns, 22 actor instances supplied
to the renderer and 346 actor draw calls. There were no hitches. This view covered a fraction of the zone
population and did not exercise a dense group of players.

| Selection | Mean (ms) | p95 (ms) | p99 (ms) | GPU allocations (MiB) |
| --- | ---: | ---: | ---: | ---: |
| CPU | 3.298 | 3.721 | 5.310 | 751.0 |
| GPU, one group per material | 3.398 | 3.766 | 5.529 | 753.1 |
| GPU, split runs | 3.375 | 3.746 | 5.560 | 753.1 |
| GPU, split runs with animation LOD and character streaming | 3.383 | 3.762 | 5.615 | 757.3 |

Splitting the work cut the selection pass from 0.080 to 0.033 ms. CPU culling still gave the lowest
mean frame time and GPU allocation here, so it was the default until Adaptive took its place.

## Shared GPU textures (experimental, Windows and Linux)

Clients on one machine can share immutable textures for zones, characters, objects, flora, sky, weather and
particles. Each client keeps its own Vulkan device, renderer, UI and window. Sharing stays off unless a
separately started broker is configured; not in the release package. Design and limits:
[Shared GPU memory](research/shared-gpu-memory.md).

- **The broker** (`hailstone_gpu_cache_broker`, `tools/gpu_lab/`) owns one copy of each texture and hands clients an
  Win32 handle over a local named pipe or an opaque file descriptor over a Linux abstract Unix socket.
  Both transports require local peers with the same user account. A random
  endpoint and 256-bit token go in `HAILSTONE_GPU_IPC_ENDPOINT` and `HAILSTONE_GPU_IPC_TOKEN`, never in arguments or
  logs.
- **Same GPU:** clients and broker must use the same GPU model, driver and memory layout (checked in the handshake).
  `HAILSTONE_GPU_NAME` picks the GPU by its exact model name.
- **The client** (`render/gpu_shared_cache.h`) asks for a texture by its final content, after colour preparation and
  mip building (`render::prepare_immutable_texture_image`), and imports the handle (`platform/gpu_external_memory.h`).
  A texture the broker declines is uploaded privately; sharing carries on.
- **Frames:** Vulkan lets one instance own an external image at a time, so a frame that samples imports takes a
  machine-wide lease, acquires every live import from `VK_QUEUE_FAMILY_EXTERNAL`, submits, waits for its fence and
  releases them. Shared-texture GPU work is thus serialized across clients: memory is saved at a cost in frame overlap.
- **A slow frame keeps its lease.** If a shared frame takes more than two seconds the client logs the wait.
  It returns the lease only after GPU completion. A device loss goes through renderer recovery.
- **Leaving sharing.** Losing the broker, an unusable reply or a five-second wait without a lease closes the
  connection. A frame denied a lease consumes its swapchain acquire signals without submitting the imported work.
  With imports still live, the client rebuilds the renderer from source assets and uses private textures for the
  rest of the session. This can briefly interrupt rendering.
- **Idle:** the broker closes a connection idle for 5 minutes; clients ping well within that.

#### Shared GPU textures: tools and trying it

Also only in the build tree:

- `hailstone_gpu_share_probe` reports each adapter's external memory capabilities (`--smoke --device-index N` checks
  buffer aliases on one device).
- `hailstone_gpu_asset_probe` renders a real zone's static assets in several offscreen views, sharing on and off, and
  compares the pixels.

To try it, start `hailstone_gpu_cache_broker --serve` with the session variables, and each client with the same
variables (`HAILSTONE_GPU_IPC_SERVER_PID` set to the broker's process id pins it). `--status` and `--stop-if-idle`
query and stop the broker. Without the variables every texture is private. `HAILSTONE_GPU_BENCHMARK=1` logs presented
frames and the time spent waiting for the lease and for shared frames' fences.

## Transient plugin geometry

The world geometry service (`sdk/hailstone_world_geometry.h`) accepts complete, transient batches of coloured triangles
or one-pixel lines; thick lines, outlines and glyphs are authored triangles. The producer supplies final world
positions and compositing order: `render/WorldGeometryRenderer` never invents terrain heights.

It depth-tests against the scene with reverse Z, blends premultiplied linear-light colour without writing depth, and
writes the temporal reactive mask like the target ring. Budget: at most 256 batches and 98,304 vertices a frame.
Invalid inputs and repeated owner/tag pairs cannot consume unbounded validation work.

#### Transient plugin geometry: scene and floor queries

A scene frame is offered only when the connection, zone, instance and scene epoch match the loaded collision scene.
Retiring the connection, zoning, a skipped render or renderer failure withdraws the service; changed scenery transforms
or animation time advance its collision revision.

Effect floor queries pick the highest upward-facing drawn opaque/masked surface at or below the caller's ceiling;
missing surfaces stay missing. These are visual surfaces, separate from movement's floor.

- **Included:** terrain, static props (passable parts included), animated scenery, doors, placed scenery.
- **Excluded:** invisible collision, transparent materials, undersides, movement-only ladder slabs, NPC/player/pet
  meshes, dropped items, loose coins, missiles, placement ghosts. Moving a preview, drop or coin leaves the scene
  revision unchanged. Moving a placed prop changes it even when the prop is passable.
- **Visual mesh:** the renderer's (smoothed terrain, replacement objects), not movement's. Unavailable during a scene
  rebuild or failed upload.
- **Masked surfaces** use their mesh footprint: texture alpha is not sampled.
- **Animated surfaces** use the renderer's clock, not the fixed-step movement pose.

Actor anchors use the model transform prepared for this render attempt (displayed position, model origin, mount seat),
with a plausibility-checked floor sample when available. A prepared pose is not evidence of visibility.

The optional surface-patch query clips upward scene faces against a producer triangle and proves coplanar coverage by
polygon subtraction; on a mismatch it returns an interior witness and its highest source face. Coverage holes,
incomplete enumeration, numeric uncertainty or exhausted work never produce a planar certificate.

#### Transient plugin geometry: receipts

| Receipt | Means |
|---|---|
| recorded | All admitted vertices reached `vkCmdDraw` for the exact batch identity. |
| submitted | Also, the real frame reached a successful queue submission. |
| presented | `vkQueuePresentKHR` accepted that real frame (`VK_SUCCESS` or `VK_SUBOPTIMAL_KHR`); an optional generated frame cannot confer one. |

None proves visible pixels, lack of occlusion or physical display. `world_geometry_probe` checks recording,
submission/presentation and PNG readback (winding, blending, depth occlusion, lines) without game assets.

#### Transient plugin geometry: depth-projected markings

When `HAILSTONE_WORLD_DECALS` is available, a plugin can submit a circle, donut, cone, box or cross with a horizontal
footprint and a world Z range. The renderer snapshots opaque world depth, reconstructs the nearest surface at each
pixel and shades it inside the footprint. Steep surfaces, empty depth, and surfaces outside that height range receive
no marking. The caller chooses the height range for the intended floor from the current zone or anchor. With stacked
floors, the range has to exclude the other layer. A covered surface cannot receive pixels through an overhang.

Opaque actors draw over the markings. The regular translucent pass then draws water and other effects over the scene.
The marking writes no depth and uses the reactive mask where temporal rendering provides one. The client skips the
depth snapshot on frames without admitted markings. The limit is 128 marking descriptors per frame.

The submitted descriptor uses the same frame identity and receipt ordering as triangle batches, with a zero vertex
count. Receipts report command recording and frame submission/presentation. Ground coverage, occlusion, and visibility
to the player require separate checks. A plugin can choose another warning path when it lacks a usable world scene or
when the receiver surface cannot be trusted.

Run `world_geometry_probe <shader-directory> <capture.png> 1 fsr1 --decals` for Vulkan readback on asset-free
flat and sloped ground. The probe also checks an empty floor hole, a steep wall, a second floor outside the Z range,
a foreground actor and inside/outside samples for each footprint. Repeat with `4 fsr1`, `1 taa`, `1 fsr3` or
`1 taa-fg` for alternate render paths. Live encounter placement and timing are separate from this fixture.

## The frame

Opaque world objects write depth before characters. The water copy contains the opaque world and sky.
Glass and additive object glows blend after opaque actors and grass and before translucent actors and water.
For ordinary alpha blending, the renderer sorts visible objects from far to near by the projected depth of each
object's bounding centre. Its motion key breaks ties, then input order. Opaque parts, cutouts and additive glows
keep their original order. Parts within a single mesh still draw in authored order within each pass.

The zone renderer sorts visible glass and other ordinary alpha surfaces by the projected depth of each
culling box, far to near, breaking ties by the prepared chunk order. Separate placements stay sortable even
when they use the same material. The triangles within a chunk keep their original order, so intersecting
surfaces can still show an approximation. Water, terrain detail and additive effects keep their own passes.

The object renderer has room for 8,192 instance transforms. If the list is longer, it gives priority to visible
placement previews and projectiles, then other visible objects, then offscreen shadow casters and finally the
remaining objects. An unloaded model consumes no transform. Input order decides within each group and the
previous transform follows the object's motion key when its slot changes. The performance window's Objects
row reports prepared instances and the total over the limit, including how many of those were in view.
A copy that lost its slot is excluded from mouse picking, nearest-door selection and attached effects.
Physical collision and camera sweeps still use the full set.

`render::VkContext` (`src/render/vk_context.h`):

1. `begin_frame_commands` starts the frame; the shadow cascades are drawn (`begin_shadow_cascade` ..
   `end_shadow_cascade`, depth only); `begin_scene` begins the scene target. Colour is RGBA16F, multisampled when
   `display.msaa` > 1. Depth has the same sample count: D32_SFLOAT, else D32_SFLOAT_S8_UINT or D24_UNORM_S8_UINT
   (`separateDepthStencilLayouts` is required; "Forcing the GPU fallbacks" below). `begin_frame` is the two together, for callers without shadows.
2. `begin_overlay` resolves what no split resolved: the colour (see "Modern lighting: the translucent split" below;
   with MSAA that is the modern lighting without water in view) and, with MSAA, the depth (sample 0) when there was no
   split or the split expected depth to be written after it (the grass). Then it draws:
   - the ambient occlusion (`shaders/ao.frag`, R32_UINT: the term and its depth, `shaders/ao_pack.glsl`) when the
     frame gave `set_ao_view`, after its depth mips (`shaders/ao_depth_mips.frag`, R16F); at half the scene's width
     with `display.ao_half` ("Modern lighting: ambient occlusion", Half size), and before it the ground shade under
     characters when any is in view;
   - the calm distance's history (`shaders/far_history.frag`), where SMAA runs with it (SMAA, below);
   - the bloom (`draw_bloom`): six half-size RGBA16F levels, 13-tap `shaders/bloom_down.frag` down (Karis-weighted on
     the first), `shaders/bloom_up.frag`'s 3 x 3 tent back up;
   - the sun shafts, when the frame has them ("Sky: god rays and the cloud layer" below);
   - `shaders/post.frag` over the swapchain image: AO, bloom (at `display.bloom` x 8 %), shafts, exposure, tonemap,
     sRGB encode, grade, dither; with SMAA into a picture of its own first, which SMAA's passes then smooth into the
     swapchain (SMAA, below).

   Rendering stays open on the swapchain image for the UI (`ui::ImGuiLayer::render`).
3. `end_frame` presents (and calls `begin_overlay` if nothing did).

#### The frame: forcing the GPU fallbacks

Some paths run only on a GPU that lacks something: a depth format with stencil, host memory that is not coherent, no
BC textures. `HAILSTONE_GPU_FALLBACKS` (a developer setting, unset for players; `render/gpu_fallbacks.h`) makes
`VkContext` take them on any GPU. It changes only what the context reports or chooses, so the renderers run the code
a weaker GPU would run. Its words, separated by commas or spaces:

| Word | What is forced | What it cannot show |
| --- | --- | --- |
| `depth-stencil` | The depth format a GPU without a sampleable D32_SFLOAT attachment takes: D32_SFLOAT_S8_UINT, else D24_UNORM_S8_UINT. | |
| `depth-d24` | D24_UNORM_S8_UINT alone. | AMD's desktop GPUs have none: the log says it cannot be forced, and the normal choice (or `depth-stencil`'s, when also given) stands. |
| `non-coherent` | VMA is shown every memory type without HOST_COHERENT, so it aligns host-visible allocations to `nonCoherentAtomSize` and every `vmaFlushAllocation` and `vmaInvalidateAllocation` calls the driver. | The memory stays coherent: a missing flush draws no wrong pixel, and the validation layers check the flush calls, not whether one is missing. |
| `shadow-d32` | Shadow maps in D32_SFLOAT, as on a GPU without linearly filtered D16_UNORM. | |
| `no-bc` | `DeviceCaps::bc_textures` off: BC textures are decoded to RGBA8 on the CPU. | |
| `no-mip-blit` | `DeviceCaps::srgb_mip_blit` off: colour mip chains are built on the CPU. | |
| `no-update-after-bind` | `DeviceCaps::update_after_bind` off: the texture arrays' plain sets and their lower limits. | |
| `no-independent-blend` | `DeviceCaps::independent_blend` off: no scene motion or reactive mask beside the colour. | |
| `no-shading-rate` | `DeviceCaps::shading_rate` off: `VK_KHR_fragment_shading_rate` is not enabled, so the zone's light stays in its colour pass. | |
| `tile-memory` | `DeviceCaps::tile_memory` on: the scene is drawn as for Apple's GPUs ("Tile memory"), to compare its picture. | The early resolve is Metal's alone, and a GPU without tile memory shows no gain. |
| `all` | Every word above but `depth-d24` and `tile-memory` (another way to draw, not something missing). | |

The log names what is forced (`GPU fallbacks forced: ...`) and the depth format taken. Draw them under the validation
layers with the zone viewer, for example:

```sh
HAILSTONE_GPU_FALLBACKS=depth-stencil SDL_VIDEO_DRIVER=offscreen \
  build/hailstone/hailstone --zone qeytoqrg --frames 300 --validation --game-dir "$EQ_GAME_DIR"
```

The nightly run does this for each word (docs/ci.md "Nightly GPU fallbacks").

#### The frame: viewport rectangle

The 3D view can take a rectangle of the window (/viewport, `VkContext::set_scene_rect`). The scene targets are made at
its size (`FrameInfo::extent`, placed by `FrameInfo::offset`); the post pass draws into the rectangle and clears the
rest to black. The UI covers the whole window; nameplates and picking are mapped onto the rectangle.

A move applies at once. A new size remakes the scene targets (a device wait), so it waits until the size has held for
4 frames, or at most 30 frames after it first changed (`render::SceneResizeDebounce`, render/swapchain_size.h); the old
rectangle is drawn meanwhile. Picking and labels use that active rectangle in logical window units.
The Render Scale slider waits for four unchanged ticks before rebuilding targets. Quality presets apply immediately.

#### The frame: render scale and FSR 1

The scene can be drawn below the view's size and upscaled (`display.render_scale`, 33 .. 100 %,
`render::kMinRenderScalePercent`). The scene targets and `FrameInfo::extent` are the view's size times the scale
(`render::scaled_extent`): projection, AO, SSR and bloom all work at it. Picking and nameplates are unchanged.

Below 100 % `begin_overlay` runs AMD FidelityFX FSR 1 (`third_party/fsr1`, MIT; spatial, no motion vectors):

1. `post.frag` draws into a 10-bit image at the scene's size, tonemapped and sRGB-encoded, without the dither.
2. `shaders/fsr_easu.frag` (EASU, edge-adaptive) brings it up to the view's size.
3. `shaders/fsr_rcas.frag` (RCAS) sharpens it by `display.sharpness` into the swapchain and adds the dither.

The UI is drawn after, at window size. Textures keep their LOD bias (none yet). With `display.upscaler = taa` the
temporal upscaler replaces FSR 1 (Temporal upscaling, below).

With `display.upscaler = fast` (Vulkan only, below 100 %) FSR 1's EASU is left out: `shaders/fsr_rcas.frag` sharpens
the post pass's picture at the scene's size when `display.sharpness` is above 0, and `shaders/upscale_bilinear.frag`
brings it (or the post pass's picture when sharpness is 0) bilinearly to the swapchain, with the dither and the encode.
It switches with Off and FSR 1 at once; at 100 % it draws as FSR 1 does.

#### SMAA

The default (`app/anti_aliasing_option.h` `kDefaultAntiAliasing`): a hailstone.ini with neither `display.msaa` nor
`display.smaa` gets one sample and SMAA. It was 4x MSAA before. The zone viewer still starts with 4x MSAA.

`display.smaa` (the Options window's Anti-aliasing choice SMAA; `--smaa [preset]`) smooths edges in the finished
picture with SMAA 1x (`third_party/smaa`, the reference of Jimenez et al., MIT; `render/smaa.h`). Its three passes
need nothing but the picture, so they work on any shading rate; with the modern lighting on Vulkan a history of the far
ground and buildings comes before them (The calm distance, below). It runs only with one sample and no temporal upscaler
(`render::smaa_running`): MSAA, TAA, FSR 3.1 and upscaler providers anti-alias themselves, and a request beside them
draws as if SMAA were off. Switching it applies at the next frame, without a restart (the sample count still needs
one, or Apply). In `begin_overlay`:

1. `post.frag` draws into an 8-bit picture at the scene's size (`smaa_color_`, RGBA8 with a UNORM and an sRGB view),
   display-encoded as for a UNORM swapchain, with the dither unless FSR 1 follows.
2. `shaders/smaa_edges.frag`: luma edges, read through the UNORM view (gamma space, as the reference asks), into an
   RG8 target cleared each frame (the pass discards pixels without an edge).
3. `shaders/smaa_weights.frag`: the blending weights from the edges and the reference's area (160 x 560) and search
   (64 x 16) textures, uploaded once as RGBA8.
4. `shaders/smaa_blend.frag`: each pixel mixed with the neighbour its weights name, reading the sRGB view (so the mix
   is in linear light) into the swapchain under the UI; below a render scale of 100 into FSR 1's source instead, so
   SMAA runs at the render size before EASU and RCAS dithers at the end.

The three passes share `shaders/smaa_common.glsl`, which works out the reference's vertex-shader offsets per pixel
from `gl_FragCoord` (the swapchain pass's viewport is flipped). The targets exist only while SMAA runs. The edge and
weight shaders are compiled once per preset (`smaa_<pass>_<preset>.frag.spv`): `low`, `medium`, `high` (the default,
also `on`) and `ultra` are the reference's SMAA_PRESET_* (edge threshold 0.15, 0.1, 0.1, 0.05; line searches of 4,
8, 16, 32 steps; diagonals and corners from `high` on). The GPU timing row and capture label are `smaa`.

Measured at 3840 x 2053 on an RX 7900 GRE (viewer, modern lighting, depth pre-pass; the Bazaar with 120 characters, 40
carrying lights, and Misty Thicket at noon), the three passes alone, before the calm distance: `high` costs 0.19 to 0.22 ms, `low` 0.16 to 0.17, `ultra` 0.24 to 0.31,
against 1.7 to 1.9 ms more for 4x MSAA and about 0.8 ms for TAA at 100 %. Board power at a 144 fps cap rose by 6,
26 and 9 W with `high` (report camera, stall lane, forest; from 218, 179 and 113 W), by 1, 12 and 4 W with `low`,
against 52 to 92 W with 4x MSAA and 36 to 51 W with TAA; near a clock step of the GPU's governor a little work can
cost many watts, as in the lane. `high` is the default: `low` and `medium` save 0.02 to
0.06 ms and leave diagonals stair-stepped, while `ultra`'s lower threshold changes nearly twice as many pixels
(texture detail inside surfaces, not only edges) for little visible gain. As the presets differ so little in time the
Options window offers SMAA alone; `display.smaa` and `--smaa` take the preset (`low` where every watt counts).

**The calm distance.** Far stairs, sills and roof edges are thinner than a pixel, so they flicker as the camera moves,
and SMAA's passes cannot mend that: each frame shows other pieces of them. So with the modern lighting on Vulkan, SMAA
comes with a short history of the zone's far ground and buildings (`render::far_steady_wanted`). It has no setting of
its own. The other pictures are as they were: MSAA, the temporal upscalers, the classic lighting, Direct3D 12,
OpenGL and Metal (every GPU with tile memory) do without it, and it costs no frame time or graphics memory there. The zone viewer's `--no-far-steady` leaves
it out, to compare pictures and time. If its shaders or its pictures cannot be had, SMAA goes on without it, with one
warning in the log; the `scene:` line says ", calm distance" where it runs.

- **What takes part:** the zone's own still ground and buildings, with the small props merged into its batches, from
  120 units from the eye on, whole at 160 (`kFarStart`, `kFarFull` in `shaders/far_steady.glsl`). Models drawn
  instanced (such as placed trees), moving parts, the land round the zone, parts with levels of detail, liquids and
  whatever sways do not, nor do characters, doors and the sky.
- **The reach:** a vertex takes the jitter only as far as every triangle at its place lies past those distances as a
  whole. The longest edge of those triangles is worked out last when the zone is prepared (`render/far_reach.h`), on
  the loading thread, and kept in the vertex's own `light_or_sway.w` as -(4 + reach), so it takes no memory. Only with
  one sample and no temporal upscaler, where SMAA can be switched on without a new zone.
- **The jitter:** `zone.vert` moves those vertices by up to half a pixel, another way each frame, 8 in turn. The depth
  pre-pass and the light pass use the same vertex shader, so the depths agree.
- **The mark:** `zone.frag` writes the pixel's AO share negative, in whole steps of 1/64, at least one. The size stays
  the share. A blend over the pixel multiplies it, so it falls between the steps and is no mark any more: a
  character's glow or smoke before a far wall is not averaged. An additive particle would leave the alpha as it was,
  so here it takes 1/300 off (`kParticleMarkCover`).
- **The history** (`shaders/far_history.frag`, before the bloom; GPU timing row `far history`): each marked pixel,
  with its AO, is averaged over about 16 frames. The last result is found by the camera's motion, used only where it
  holds the same depth, and clipped to the colours of the 3 x 3 pixels round this one. A pixel beside a far edge, with
  a marked neighbour in front of it, takes part too. A pixel with a neighbour under a blend does not: by chance about
  one blended pixel in 30 falls on a step again, and its neighbours give it away. Every other pixel keeps its own
  colour.
- **Gaps:** where a triangle that takes the jitter meets one that does not without sharing its corners, they move
  apart by up to half a pixel. A pixel that shows what lies behind, between a marked and an unmarked neighbour that
  are both in front of it, takes the marked one's colour.
- **The edge fog** (Zone edge fog, below) leaves the alpha alone in these frames, as it would take every mark. The
  history and the post pass lower the share by what the fog lets through themselves.
- **The post pass** is a build of its own that reads the history's picture. `zone.vert`, `zone.frag` and `post.frag`
  are built a second time with `HAILSTONE_FAR_STEADY` (`steady_*.spv`); the ordinary builds hold none of it. Switching
  SMAA makes the zone's pipelines again at the next frame.
- **Skipping the near pixels:** the history pass leaves out pixels too near for it (`render/far_skip.h`). The pass has
  the depth as a read-only attachment beside its shader's own reads, and draws with the depth test GREATER_OR_EQUAL at
  the reverse-Z depth of 0.99 x `kFarStart` x the cosine at the screen's corners, nearer than any marked pixel. Its
  target is cleared to 0 first. Where the history's alpha is 0, `steady_post.frag` takes the colour from the scene's
  own texel (`kFarSkipped`): a skipped history texel is all 0, where without the skip it would hold the scene's colour
  with alpha 0, and the scene has the same RGBA16F format. The distance blur's taps sample the history as before when
  none of their four texels has alpha 0, sample the scene when all four have, and rebuild a mixed tap from the four
  texels fetched one by one (the scene where the history's alpha is 0, clamped to the edge) with the sampler's
  weights, rounded to 1/256 texel (`shaders/far_skip_tap.glsl`). It does not run while the zone's edge blur does
  (`zone_effects.y`), as that reads the history's neighbours by plain sampling for every pixel, near ones too; then
  the old path runs and the history keeps every pixel. The picture is virtually the same: a blur tap that falls half
  on a skipped texel is filtered in the shader and can differ by a colour step, which SMAA can magnify on isolated
  pixels.
- **At rest** (`render::camera_rests`) the jitter stops after 8 frames, and the picture stands still. The history
  starts again after a camera cut, in a new zone, with new targets, after a frame without the pass and when a graphics
  setting changes.

Measured on an RX 7900 GRE with the zone viewer, one run each, December 2026. With the camera moving through the Bazaar's
arena at 60 fps (1408 x 752), 276 pixels a frame jumped by more than 10 of 255 against the frames round them, 626
without it. At 144 fps the whole picture gained nothing (319 against 302), but the far stairs did: the 99th percentile
of their jumps fell from 6.4 to 4.9 (at 60 fps from 8.8 to 4.6). In Jaggedpine at 3840 x 2053 it was 0.78 million
pixels against 1.81 over the forest, and 1.11 against 1.73 in the village.

| 3840 x 2053 | The pass, ms | The whole frame, ms |
|---|---:|---:|
| Bazaar, hall | 0.18 | +0.21 |
| Bazaar, arena | 0.32 | +0.30 |
| Jaggedpine, village | 0.29 | +0.26 |
| Jaggedpine, open view over the zone | 0.38 | +0.32 |

It holds two RGBA16F pictures at the scene's size: 127 MiB at 3840 x 2160, 56 MiB at 2560 x 1440, 32 MiB at 1920 x 1080.
Working out the reach took 1.7 ms in the Bazaar and 85 ms in Jaggedpine (6 million vertices).

Its limits: far textures and leaves are a little softer while the camera moves, and sharp again at rest. After a stop
the picture settles within about a second; in Jaggedpine about 1,000 of 7.9 million pixels still blinked now and then in
that second. A far wall behind a glow or smoke shows without it. Decals on far ground are averaged with the ground, so a
moving one may leave a short trail (not looked at). Changes of light and shadow in the distance come in over about 16
frames.

What SMAA cannot do: its three passes see only the final picture, so a line thinner than a pixel that breaks into
dashes stays broken (MSAA or a temporal upscaler fills it in, and the calm distance does for the far ground and
buildings), nearer than the calm distance edges still crawl in motion, and alpha-tested leaves, whose edges are
already soft where their texture is magnified, change little. Its 8-bit picture is the swapchain's depth; a 10-bit
swapchain would lose its extra precision while SMAA runs.

### Vulkan resources and presentation

The device needs dynamic and non-uniform indexing of sampled image arrays and a queue that can draw,
dispatch compute work and present. The shader build checks the compiled indexing capabilities. Texture arrays
are sized against the limits for the full descriptor layout and the available update-after-bind pool budget.
Previews start with smaller buffers, grow on demand and use the same sampled-image binding after a resize.

A swapchain replacement keeps the current format whenever possible. Where swapchain maintenance is supported,
each image has a presentation fence. Without swapchain maintenance, the old presentation semaphores survive
until a replacement image has been presented, acquired again and its acquire wait completed. Consecutive
resizes carry that obligation forward. When a cached fence is reused before it has signalled, the wait is
bounded to one second: a timeout, or an OUT_OF_DATE fence that has not signalled, gives that present a fresh
fence and the old one stays with the chain until it signals. An OUT_OF_DATE present can leave its fence
unsignalled on some drivers,
so a retired chain with such a fence, or with an unsignalled older fence, is quarantined and polled without
blocking replacements until all its fences signal; other retired chains wait until every fence signals. At
final teardown, after `VkContext::destroy()` has waited for the device to be idle or lost, ordinary pending
presentation fences, including ordinary older fences replaced on reuse, are awaited without limit, logging
once after two seconds. Only OUT_OF_DATE fences (also replaced ones) are not waited for: their handles, the
semaphores and the swapchain are destroyed explicitly before the device and surface, since all device objects
must be gone before `vkDestroyDevice`. That is a deliberate exception to the Vulkan rule against destroying an
in-use fence, made only because some drivers never signal an OUT_OF_DATE fence; during play nothing is
destroyed while a fence is unsignalled. A new format or a lost surface rebuilds all consumers together.
If an external upscaler fails, the current scene still supplies the picture. History is reset and that frame
skips generation.

The performance window distinguishes driver-reported memory budgets from allocator estimates. Shadow maps
use the supported image limits and available budget, with smaller sizes tried on allocation failure. A working
map stays in place until its replacement is ready. The renderer remembers the request so a reduced map does
not trigger a new allocation each frame. Point shadows reserve a static copy only for lights that use one.

Set `HAILSTONE_PIPELINE_TIMING=1` to log creation time by pipeline family. Driver timings and application
cache hits are reported only with valid Vulkan creation feedback. These are pipeline creation costs, separate
from the GPU pass timestamps recorded by `--gpu-timing`.

### GPU captures

A frame captured with RenderDoc, or traced for the Radeon GPU Profiler, carries `VK_EXT_debug_utils` labels and names
(`render/debug_labels.h`). The client enables the instance extension wherever the Vulkan loader offers it; without it,
every label and name call does nothing.

- Each pass the GPU timer measures (`--gpu-timing`, the performance window's "GPU passes") is a label of the same
  name, so a capture's groups match the `bench-gpu` rows: `VkContext::gpu_pass` opens it where the pass begins, its
  `gpu_mark` closes it.
- Inside them: one label per sun cascade and for the cover and water maps, one per light cube (cached, moving or
  live) round its six faces, and `scene copies` for the opaque scene's copies.
- With `display.parallel_record`, the scene's draws are in secondary command buffers. A label cannot span them, so
  each job's buffer carries the label of its pass (`SceneRecorder::label`), and the primary buffer has none inside the
  scene's rendering.
- Names: each pipeline by its family (as `HAILSTONE_PIPELINE_TIMING` logs it), each shader module by its file, the
  scene's render targets, the shadow maps and the zone's vertex, index, instance and light grid buffers.

The labels are on whenever the extension is. They are constant strings, so recording them formats and allocates
nothing; a frame records a few dozen, or one per job when recorded on the workers. They change neither the picture
nor what the validation layer reports.

### Zone viewer: a tour of many stops

`--tour FILE` draws many stops in one zone viewer run, so the zone is loaded once for all of them. It needs `--zone`,
`--frame-dt` and the Vulkan renderer. One stop a line, `#` starts a comment:

```
TAG  X Y Z  YAW PITCH  HOUR  FRAMES  MODE  [stand] [pan=D] [fly=X,Y,Z] [shots=20,40,80]
```

- `MODE` `time` logs the stop as `--frames FRAMES` does (add `--gpu-timing` for the passes), between `tour: TAG begins`
  and `tour: TAG ends`.
- `MODE` `shot` saves `TAG.png` at the last frame, or `TAG-n.png` for each `n` in `shots=`, without dither. It is the
  picture `--frames n` saves.
- `stand`, `pan` and `fly` work as `--stand`, `--pan` and `--fly`. Everything else (size, shadows, upscaler) is one
  choice for the run.

Each stop starts as a new run does: the viewer makes the sky, particle and flora renderers again, drops the kept
shadows and every history, and holds the clock until the temporal jitter and the 8-frame patterns are at their start.
Plants still grow on worker threads, so a picture with grass can differ by whole plants from run to run, a still one
too among trees at 40 frames; a tour and a single run do not reach the same plants (compare with `--no-grass`). Adaptive
GPU culling and the zone's light pass choose anew at each stop. Two things carry from stop to stop or are missing: a
texture pack's streamed detail mips stay, and `HAILSTONE_FSR3_TIMING` logs no FSR 3.1 passes. Time and picture such
stops one a run. Ray lighting is refused.

### Zone viewer: a crowd

`--crowd N` (with `--lighting modern`; at most 1000) stands N NPCs in front of the zone viewer's camera, to measure
what a busy zone costs, for example 125 in the Bazaar:

```sh
build/hailstone/hailstone --zone bazaar --pos X Y Z --stand --look YAW 0 --lighting modern --shadows 4096 --msaa 4 \
  --view-distance 4 --no-vsync --frame-dt 0.0166667 --frames 600 --gpu-timing --crowd 125
```

- **What it draws** (`app/viewer_crowd.h`): rows 4 units apart, the first 12 units ahead, widening across the view, each
  NPC on the ground under its place. The races come from a fixed list (the player races, male and female, then some
  NPC races), each in turn; a race whose model does not load is left out. Most stand, a third walk in place (moving,
  but not stepped), a few sit. The same N gives the same scene on every run.
- **How:** through the client's own spawn path, so its CPU and GPU cost is the client's. A `game::WorldState` is built
  as character select builds one (racedata.txt and moddat.ini heights, `make_actors`), and an `render::ActorRenderer`
  draws it with the client's calls in its order: `animate_spawns`, the pose once the point shadows' reach is known,
  the lighting with the ambient probe, the sun cascades and the light cubes, the opaque parts after the zone, the
  blended ones after the flora.
- **With OpenGL and Direct3D 12** (`render::PortableActors`) the viewer starts the client's worker threads, which pose
  the characters. Measured with OpenGL, when it still skinned them on the CPU, in North Qeynos (`qeynos2`, 142 characters, 1280x720, RX 7900 GRE): 17.4 ms a
  frame and 19138 draws before the batches and without the workers, 6.5 ms and 4022 draws with both; Vulkan 2.2 ms.
- **Carried lights:** `--crowd-lights N` gives the first N NPCs (the nearest rows) a light, the carried light types
  1 to 15 (`game::carried_light`) in turn, so the dynamic-light loops have work as in a busy zone (about 40 in a live
  Bazaar frame). They are made and ordered as the client makes another carrier's light
  (`game::spawn_carried_light`, then `game::select_carried_lights` ahead of the effects and the zone's lights, the
  default Carried Light Stacking), without a player's light. The log adds `crowd: K carry a light`.
- **Waiting:** `--frames` and `--bench` count from when the crowd is dressed (every model and look in), at most 60
  seconds. With Vulkan it is dressed as behind the client's loading screen; `--worker-threads N` gives the viewer the
  client's worker threads (`display.worker_threads`; default 0, none), which then help with it as they do there.
- **Exact comparisons:** give `--no-dither` too. The dither pattern moves with a frame counter the dressing wait also
  advances, so without it two runs differ by the pattern alone.
- **Log lines:** `crowd: N NPCs placed of M (...), K of L races skipped (no model)` at the start, `crowd: dressed after
  F frames (S s)`, and at the end `crowd cpu: X ms mean (animate A, pose P)` (the lighting upload is in X) with the last
  frame's instances and draws. `--gpu-timing` adds the rows `actors` (the opaque parts) and `depth copy, actors
  translucent`; then `depth copy, translucent` holds the zone's translucent parts alone. The actors' shadows are in
  `sun shadows` and `light shadows`.

### Object pipelines across zones

Doors, ground objects and missiles use the same three scene pipelines and two shadow pipelines across zones.
Between zones, `WorldObjects` waits for outstanding GPU work, releases the old models and textures, and clears
prepared draws and motion history. Each frame's texture array keeps the white fallback at slot zero and fills
the other slots from the new zone. A new Vulkan device gets a new renderer and all five pipelines.

Collision, camera sweeps and grass cover use the mesh immediately. Mouse picking, nearest-door use and
attached emitters start when the visual becomes drawable. Up to four ordinary jobs read textures from
retained archives and prepare meshes, materials and mipmaps. One extra slot shares the same geometry
budget and is reserved for visible missiles and placement previews. Smaller pools with two to four
workers leave one available for that work. A single worker runs in order. Missiles and previews
go first, then other visible models, then off-camera casters. Each frame collects at most two ready
models or texture chunks. Independent jobs can finish out of order. A model using a reserved texture
waits for its producer, which inherits the highest waiting priority every frame even after it leaves
the scene. Removed models stop entering the worker queue. If all outstanding models are
inactive, uploads pause until there is demand again. The waiting queue retains at most 16 MiB of vertex
and index storage for world models. Beyond that, preparation looks up geometry again on admission.
Large animations resume on workers after each 16 MiB chunk (a single image can exceed it). Texture keys
distinguish providers so a missing member cannot mask another archive's file. Zone-in waits for the visible
models to finish, subject to the existing 15-second timeout. Off-camera work can continue in play. The renderer
joins outstanding jobs on teardown. Tools without workers keep synchronous first use.
The renderer builds a camera-visible list separately from the shadow casters. Point-light faces reuse
the visibility masks. The sky can reuse cloud noise and pipelines while clearing the last view's history.

### UI upload failures

If a Vulkan map or flush fails during an ImGui upload, the backend releases the mappings it acquired and skips
the draw. An unfinished font texture stays pending and a failed HUD capture is invalidated so it can be repainted
on the next frame. A mapping error alone does not trigger device recovery.

### Device loss

A lost GPU device (a Windows TDR, a Linux GPU recovery, a driver crash or update) does not end the game. The frame
that finds it is skipped; at the top of the next frame everything holding the device's objects is torn down,
`VkContext` is made again in place (tried for up to 10 seconds while the driver restarts), the renderers are made
again and the zone is loaded again behind the loading screen. The connection, the game and the UI's windows carry
on. A reset during zone loading retries the requested zone. A second loss within 30 seconds or during the rebuild
switches to one sample per pixel and FSR 1, disables frame generation and limits shadow sizes and light counts
for this session. A third ends the client with the error box. `/debug_gpulost` simulates a loss. Details, and what new GPU code
must do to take part: [Device loss recovery](research/device-loss.md).

### Applying restart-only settings

The settings the renderer takes only when it is made (the MSAA sample count, the upscaler, the Advanced rendering
quality set and ray-traced indirect lighting) are saved at once when changed. They show at the next start, or at
once with **Apply** (Modern's Options footer, Gamepad's **Apply graphics changes** row), which makes the renderer
again as after a lost device, behind the loading screen, with every such change made since the start or the last
Apply (`app/graphics_apply.h`). With a renderer module (Direct3D 12, OpenGL) Apply restarts the module, which puts
back what it holds, without loading the zone again; a module takes neither ray-traced lighting nor an upscaler
add-on, so a change in those alone offers no Apply there. An Apply on a healthy device is not a loss: it counts toward neither give-up limit.
A loss during its rebuild, or within 20 seconds after, puts the settings back as they were before it (in
`hailstone.ini` too, so the next start does not lose the device the same way) and is then counted as usual.
Where the renderer cannot be made with them at all (a pipeline the driver refuses), they go back the same way, the
renderer is made again with the ones before, and a line in the chat says so.
An upscaler add-on is unloaded with the old device and loaded again for the new one, from its first call, so Apply
can switch to, from or between add-ons. Apply checks the proposed upscaler against the current server rules first.
The Advanced rendering quality set is the character's own (the sample count, the upscaler and ray-traced lighting are
shared). The renderer is made at the login screen with `hailstone.ini`'s, so entering the world as a character whose
set differs makes it again with the character's, as an Apply, behind the world entry's loading screen; leaving for
the login screen makes it again with `hailstone.ini`'s. Apply is then left for the player's own changes.
If creating the device exhausts its retries, the client retries with the previous settings. A driver reset on its
own uses the last applied provider, even if the player has selected another one for later. The safe settings after
a second lost device still wait for a restart. The texture pack, UI scale and shared memory are not the renderer's and
always need a restart. On devices supporting `VK_EXT_device_fault`,
look for `GPU fault at frame` in the client log after a real device loss.

### Worker threads

The frame hands some loops to a worker pool (`core/worker_pool.h`): one fewer than the hardware threads, at most 6
(`core::default_worker_count`), or `display.worker_threads` (0: none, every loop on the main thread).

`core::parallel_for` splits a loop into chunks that the workers and the main thread take in turn; without a pool or
inside a worker it runs inline. `core::parallel_for_nested` also splits from inside a worker (the particle loops use
it).

The client's own threads have names (`platform/thread_name.h`: `worker 1`, `flora growth`, `flora helper`, `network`, `file writer`), which
a debugger, `top -H` and `perf` show. The main thread keeps the process's.

#### Worker threads: characters and particles

- **Posing and skinning** (`render::ActorRenderer::prepare`): bone slices are given out on the main thread in order;
  instances are posed and skinned on the workers, each into its slice.
- **Actor transforms**: the frame-scoped geometry query uses the final draw pose for prepared actors. Hidden or
  clipped actors with a model keep their separate transform for the same render attempt.
- **Drawn bones** (effects, name plate, spells on a character): its skeleton is posed at most once a frame and kept
  until the spawn is drawn again; poses of spawns no longer drawn are dropped once a second.
- **Particle quads** (`render::ParticleRenderer::draw`): modern gathers particles in view on the workers and sorts on
  the calling thread; classic counts per emitter on the workers, gives out places in order, then builds quads on the
  workers. A particle that turns out to show nothing is written as six vertices at one point.

- **A look's CPU half** (`render/actor_looks.h`, `render::ActorLooks`), apart from any GPU: on the queue's jobs a look's
  mesh is dressed and planned as the shaders take it (vertices, parts, equipment and bone boxes) and the textures its
  parts name are read and prepared, each by one job; the queue, its helpers, the claims and what a finished look does
  about a texture it still misses (below) are there too. The renderer says which textures it has up and installs a
  finished look's plan. Both renderers use it: Vulkan's `render::ActorRenderer`, and `render::PortableActors` for a
  module that draws `rhi::Actors` (Direct3D 12, OpenGL), which turns a finished plan into its geometry and uploads it, keeping
  the textures up by key (weak: one goes, and is given back to the claims, when no geometry names it) and builds every
  mip level on the worker (`ActorLooks::set_gpu_mips(false)`). The CPU-skinned path and the model viewers
  keep `PortableActors`' own loader.
- **Appearances behind the loading screen** (Vulkan, `render::ActorDressQueue`): half of the workers, at most 3, take jobs
  beside the queue's own thread (`render::dress_helper_count`: none with one worker). Dressing itself stays one at a
  time (the character library's mutex); reading, decoding and the mips run side by side. In play there are no
  helpers, so no worker is missing from a frame. They are put up in the spawns' order, whichever finishes first.
  Direct3D 12 and OpenGL (`render::PortableActors`) do the same, with the same budgets
  (`render::kLoadingLookBuildBudgetMs`); a CPU-skinned path keeps its one thread.
- **A look's textures in play** (Vulkan, `render::dress_step`): each texture is read by the job that claimed it first
  (`render::TextureClaims`). A look replaced or dropped while it is made gives its claims back before that
  thread's next job starts. A finished look that still misses a texture waits up to 30 frames for the job that has it. When nobody has
  it, or the wait is over, it goes back to the worker, which reads what is missing, and the character stays as it was
  shown. Only after three such rounds does the render thread read the rest.

#### Scene particle timing

The scene prepares character poses and world object and missile transforms before it steps the actor and spell
particles. In both lighting modes, this gives attached particles the current frame's transforms before lighting and
shadow planning and before drawing. A loop without a drawable frame still steps the particles once, using the latest
available transforms. Particle textures are prepared outside the frame, by one registry and loader both renderers
share (`render::ParticleTextures`, `render/particle_textures.h`): it asks for each live definition's textures once,
its loader thread reads, decodes and prepares them, and it gives each one that comes up the next slot, to the
texture limit (one missing, undecodable or past the limit is not drawn), with its colour and the definitions' looks
for the stream builder. The renderer only puts a finished image up at its slot. Vulkan's loader builds the mip levels
the GPU does not make itself (`render::ParticleLevels::GpuBuilds`), so the main thread builds none; Direct3D 12 and OpenGL, which
draw the particles themselves (`rhi::Particles`), get the full chain (`ParticleLevels::All`).

First person keeps a pose for effects on the local player's two hands. The body and held geometry stay out of
drawing, picking and shadow passes. Only the hands' effect entries keep running when the camera changes, so
particle lights use the same emission clocks and hand positions. Market-hidden or invisible actors, corpses and
a remote view actor do not get this pose. Reusing a spawn id starts fresh actor effects even when both spawns
share one dressed mesh.

When equipment changes, each hand keeps its matching effects. The item number, hand, attachment and effect
definition must still agree. A different helm or offhand can move these entries in the dressed mesh, so the
particle systems update their attachment indices before the next simulation step. EDD clocks, WLD clouds
and extension glows stay with the unchanged hand. While first person waits for a new appearance, it keeps
effects only on items still in the same slots. Changes to the hidden body leave the hand request alone.
When one hand changes while the other is still loading, the worker can finish the unchanged hand first.
Returning to third person requests the current full outfit.

`game::ParticleSystem::update` distributes particle work across the workers. Attachments and emission are processed
in emitter order, so a seed draws the same particles however the work is split.

#### Worker threads: scene recording

Metal records inline into the open render encoder. It still uses workers for CPU preparation, including animation
and particle quads.

On Vulkan with `display.parallel_record`, `render::SceneRecorder` makes each scene draw a job in a lane. A renderer's draws share
its lane (the characters, spawn boxes, target ring and isometric markers share one, as they read each other's data).
At `begin_translucent` and before the name plates the lanes record at once, each in order on one thread into secondary
command buffers, executed in job order, so draws and their order are unchanged. Each frame slot keeps a command pool
per lane.

Off (or without workers), jobs run at once into the frame's command buffer. A queued draw runs at the flush, so what
it reads must not change between its `add` and the flush (the frame sets the zone renderer's `set_distant` before
queuing).

The shadow layers (the sun's cascades, then the cover and water maps) use a second `render::SceneRecorder` under the
same setting, one lane per renderer (zone, characters, doors and objects). The point-light cubes are still drawn
inline.

#### Worker threads: movement and zone load

- **Other spawns' movement** (`game::WorldState::smooth`): vehicles' riders step first on the main thread, then every
  other spawn on the workers, each wholly on one thread, so the result does not depend on which. Probes only read the
  zone and its doors.
- **A classic zone's files** (`assets::load_classic_zone`) are unpacked and read on up to 4 threads (at most half the
  hardware's), in a pool of the load's own that ends with it. An archive member is a run of 8 KB zlib streams, so each
  thread takes blocks and writes its own range (`PfsArchive::read` with a pool). `wld::WldFile::parse` walks the
  fragments on one thread and has the meshes decoded on all; the region meshes are then built the same way, each in
  its place in the file's order. What is loaded does not depend on the threads.
- **Zone load** (`ClientApp::load_zone`) has two halves. `app::prepare_zone` (`app/zone_prepare.h`) needs no graphics
  device and runs on any thread: the zone's files, the smoothed ground, the flames' lights and
  `ZoneRenderer::prepare`, with the movement mesh and walking routes, visual mesh, moving parts, ladders and ambient
  probe as background tasks beside it. Then the main thread makes the GPU objects from what it built. What the load
  depends on goes in by value (`app::ZoneInputs`). The zone viewer loads the same way. The visual mesh uses the same refined
  terrain and replacements as the renderer. It omits the movement ground index and ambient light samples. The
  client waits for both meshes and the upload before publishing the scene.

### Temporal upscaling

`display.upscaler = taa` (read at start-up, as `display.msaa`; the viewer's `--upscaler taa`) draws the scene jittered
and resolves it over the frames at the view's size: anti-aliasing at a render scale of 100, upscaling below. It is also
the groundwork for FSR 3.1 (Roadmap 6). `render/temporal.h` holds the maths, `VkContext::begin_overlay` the passes:

1. **One sample.** Scene targets are single-sampled whatever `display.msaa` says. Alpha-tested cut-outs lose MSAA's
   alpha-to-coverage.
2. **Jitter.** Each frame the scene's projection moves by a sub-pixel offset (`render::jittered`): Halton (2, 3) from
   its second point, in a cycle of 8 x (view / scene)^2 frames (8 at a render scale of 100, 32 at 50; FSR 2's count).
   - Only scene draws take it. Picking, name plates, the map overlay, the sun's place for the shafts and spawn culling
     keep the plain projection.
   - The app gives the plain camera to `VkContext::set_temporal_view`. A frame that does not (no 3D scene) skips the
     temporal path and drops the history.
3. **Prep** (`shaders/temporal_prep.frag`, scene size):
   - The scene with its AO applied, by the share from the scene's alpha (AO is lighting, so it is resolved too; the
     post pass does not apply it again). The reactive mask (step 6) goes in the colour's alpha.
   - Each pixel's motion in UV to where it was a frame ago (RG16F): a draw's own motion (step 6) where written, else
     rebuilt from depth with `render::reprojection`, in double so zone coordinates in the tens of thousands keep
     sub-pixel precision.
4. **Resolve** (`shaders/taa_resolve.frag`, view size). Each view pixel gathers the 3 x 3 scene samples round it
   (Gaussian fit of Blackman-Harris), takes the nearest surface's motion among them, reads last frame's history there
   through a 5-tap Catmull-Rom, clips it in YCoCg to the samples' mean +- 1.25 standard deviations, and blends.
   - Colours are compressed by exposed luma while mixed, so one bright pixel cannot dominate.
   - The history's weight is at most 12 (`kHistoryMaxWeight`), less the further the clip pulled it, and at most 4 once
     motion passes 32 view pixels a frame.
   - A new, dropped or off-screen history takes the frame as is. Two histories (RGBA16F) alternate.
5. **Post** at view size reads the history in the scene's place. The bloom is still made from the scene at its own
   size. With `display.sharpness` above 0 RCAS sharpens into the swapchain, as under FSR 1.

6. **The draws' own motion and the reactive mask.** Under a temporal upscaler (with `independentBlend`; without it the
   camera's motion is all there is) the scene has three colour attachments: colour, object motion (RGBA16F: motion in
   red and green, cleared to `kMotionUnset`; blue below) and the reactive mask (R8, cleared to 0). Every scene
   pipeline is made for them through `VkContext::scene_rendering` and `scene_blends`. Stages that write motion or
   the reactive mask use the `motion_*.spv` variants in this mode. FSR 1, devices without independent blending
   and item previews use colour alone. Their shaders omit both the extra outputs and the previous-frame varyings.

#### Temporal upscaling: per-draw motion

The scene shaders read the temporal block (scene set binding 5, `shaders/motion.glsl`: this and last frame's plain
view-projection) and write each vertex's place now and a frame ago as `o_motion`:

- **Zone:** plants' sway at last frame's wind clock. The rest stands still, so its motion is the camera's.
- **Characters:** bones a frame ago, kept per spawn (`ActorDraw::motion_key`), written after this frame's at
  `kMaxBones`. A spawn new this frame, or with a different bone count, moves with the camera. Both halves are built on
  the CPU (`render::BoneHistory`), so the write-only buffer is never read back.
- **Doors, objects, placed items, the placement ghost, missiles:** transforms a frame ago, written after this frame's
  at `kMaxInstances`.
- **Flora and the lawn:** sway and wind at last frame's clock; the pushing spawns' bend as it is now.

Opaque passes write the motion; so do the characters' see-through parts:

- **Blended** (a see-through shield, hair: `MotionReactive`): motion over what shows through, with their depth in blue.
  Frame generation takes the nearer of it and the depth buffer; otherwise a glass shield follows the background and
  breaks up.
- **Additive** (an ice shield's rim, a glow: `MotionReactiveWhereSeen`): the same, only where they add something to see
  (over 0.02 in a channel), so a faint glow leaves the background alone while the rim no longer trails behind in the
  generated frame.

#### Temporal upscaling: reactive mask

Blended and additive draws write the reactive mask (`shaders/reactive.glsl`): the zone's water, glass and glows, the
characters' additive glows, the objects' blended parts, particles, fire, spell bolts, rain and snow, the target ring
and the isometric silhouette. The value is the larger of alpha and brightness, at most 0.9, max-blended; water writes a
third of that, or its waves would keep no history. The resolve keeps that much less history. The sky and the spawns'
stand-in boxes write neither.

Heightmap terrain overlays contribute brightness in proportion to their coverage. Clear parts of a tile therefore
leave temporal history alone. When the generated tile has no visible texels, zone preparation skips its draw and
textures unless the active pack overrides its colour map. The underlying terrain and flora stay in the zone.

Under FSR 1 the same shaders run with the colour alone; the validation layer's one-time warning that locations 1 and 2
are not drawn into is harmless.

#### Temporal upscaling: history resets

The history is dropped when:

- the scene targets are remade (a resize, a new render scale);
- on zone-in (`VkContext::reset_history`);
- a frame lacks the temporal path;
- the camera jumps (`render::camera_cut`: over 200 units, or a turn over 0.5 radians). The chase camera pushed in by a
  tree (tens of units a frame) is not a cut.

Open (docs/todo.md): a negative texture LOD bias below a render scale of 100; the bloom from the resolved picture;
held items and other attachments drawn as characters without a motion key.

### AMD FSR 3.1

`display.upscaler = fsr3` (the viewer's `--upscaler fsr3`) runs AMD FidelityFX FSR 3.1's upscaler in the resolve's
place, on the same groundwork: one sample, the jitter, `temporal_prep.frag`'s colour (with AO) and motion, the same
history drops. The post pass reads its output at view size. FSR's own sharpening stays off: with `display.sharpness`
above 0 the client's RCAS sharpens after the post pass, as under `taa` (`render::temporal_sharpening`).

- **Vendored:** only the upscaler's GLSL (`third_party/fidelityfx`, FidelityFX SDK tag v1.1.4, upscaler 3.1.4, MIT;
  its README lists the source paths and two local changes). SDK 2.x ships the Vulkan upscaler only as signed prebuilt
  DLLs under a binary-only licence, so it is not used.
- **Host side:** not the SDK's runtime or Vulkan backend. `render::Fsr3Upscaler` (`src/render/fsr3_upscaler.cpp`) is
  Hailstone's own, following the SDK's `ffx_fsr3upscaler.cpp` for internal images, constants, clears and dispatch
  order.
- **Shaders:** `cmake/Shaders.cmake` (`hailstone_add_fsr3_shaders`) compiles each pass as compute with glslc or
  glslangValidator: HDR colour, reverse depth, motion vectors at render size without jitter, 32-bit maths, FSR's
  Lanczos table (the reference Lanczos computes a sin() per tap, doubling the accumulate pass on an Intel Iris Xe).
  Accumulate is built with and without sharpening (`fsr3_*.spv`); the client dispatches it without.
- **Sharpening:** FSR's RCAS works on two RGBA16F images at view size (about 0.20 ms at 4K on an RX 7900 GRE at any
  render scale); the client's RCAS on its 10-bit images does the same job for about 0.08 ms. So `VkContext` passes
  FSR a sharpness of 0 and sharpens the tonemapped picture instead: about 0.07 ms less at 4K. `Fsr3Upscaler` keeps
  its own path (`Params::sharpness`) for any caller that wants it.
- **Inputs:** our jitter is FSR's `jitterOffset` as is; its cycle length is FSR's count rounded up. Motion goes in with
  a scale of 1; near, far and field of view come from the plain projection; exposure is FSR's automatic one.
- **Device:** storage images in R8, R16F, RG16F (`shaderStorageImageExtendedFormats`) and quad subgroup operations in
  compute (`DeviceCaps::fsr3`). Without them `fsr3` falls back to `taa` with a log line.
- **Why 32-bit:** the vendored 3.1.4 gains nothing from the 16-bit permutation (`FFX_HALF=1`): the accumulate pass,
  most of the cost, has no 16-bit code, and the pyramids' 16-bit SPD callbacks are stubs (`SpdLoadSourceImageH` and
  `SpdLoadH` return 0, `SpdStoreH` stores nothing), so built that way the picture comes out darker and softer. Writing
  those callbacks would save at most about 0.3 ms on an integrated GPU.
- **Timing:** with `HAILSTONE_FSR3_TIMING` set, GPU timestamps round each pass; the viewer's `--frames` logs their
  means ("FSR 3.1 GPU time"). Roughly 4 ms on an Intel Iris Xe at 720p output, a quarter millisecond on a mid-range
  discrete GPU.
- **Motion and reactive mask:** as the resolve's (Temporal upscaling 6); no reactive mask without `independentBlend`.

### Upscaler providers

`display.upscaler = <name>` (the viewer's `--upscaler <name>`), where `<name>` is an upscaler add-on in
`upscalers/<name>/` (docs/addons.md "Upscalers"), runs that add-on's temporal upscaler in FSR 3.1's place
(`render::Upscaler::External`).

This brings in upscalers the client cannot ship. Intel XeSS and AMD FSR 4 run on vendor binaries or on code under
other licences, so each is an add-on in its own repository, built against `sdk/hailstone_upscaler.h` (MIT;
docs/plugins.md "Upscaler providers" has the interface) and NOTICE.md's add-on exception. The client never names, links
or ships any of them.

- **Loading** (`render/upscaler_provider.*`): at start, before the Vulkan instance, from a copy of its folder in
  `cache/upscalers/<name>-<key>/`, so the add-on manager can replace the folder while the copy is loaded. No server
  sends one; a server's opted-in add-on policy can require, allow or block one, checked as the character enters
  (docs/plugins.md "Opt-in add-on policies").
- **Device:** the provider names the instance and device extensions and Vulkan 1.0 to 1.3 features it needs, and may
  chain feature structs of its own extensions (`gather_extra_features`). `VkContext` enables them when the loader and
  GPU have them, otherwise goes on without the provider, which also says no for another vendor's GPU.
- **Frame inputs:** as FSR 3.1's (colour with AO, depth, motion and reactive mask at scene size,
  `SHADER_READ_ONLY_OPTIMAL`), the jitter in FSR's convention, the camera's planes and field of view, exposure, frame
  time and a reset on a cut.
- **Frame output:** RGBA16F at view size in `GENERAL`, read by the post pass. Barriers before and after the call make
  inputs readable by any stage and the output by the post pass. The colour also carries `TRANSFER_SRC` and the output
  `TRANSFER_DST`, for a provider that copies.
- **Frame generation** follows the same motion as under the other temporal upscalers.
- **Sharpening:** a provider that sharpens (`HAILSTONE_UPSCALER_SHARPENS`) gets `display.sharpness`; for any other the
  client's RCAS runs after it, including at native resolution. Both Options interfaces show the active selection
  when it differs from the saved setting (`active_upscaler`, read-only, same choices as `upscaler`).
- **Falling back:** a provider not installed, not loading, saying no or lacking something on this GPU is dropped with a
  log line; the client runs FSR 3.1, or `taa` where the GPU cannot. One that fails a frame is dropped at the next frame
  and `taa` runs from then on, including after unrelated Options edits. A provider that cannot resize also stays on TAA.
- **The example** (`plugins/example/upscaler/example.c`, built into `build/hailstone/upscalers/example/`) stretches the
  colour with a linear blit: only the plumbing. `--upscaler example` runs it.

### MetalFX

`display.upscaler = metalfx` (the viewer's `--upscaler metalfx`), with the Metal renderer, runs the temporal upscaler
that is part of macOS in FSR 3.1's place (`src/render/metal/metalfx.mm`). Options lists it as "Apple MetalFX" where the
Mac's GPU has it.

It is built into the Metal renderer but takes the way of an upscaler add-on: `UpscalerProvider` is its base class
(`built_in()`), so its inputs, resizing, sharpening (the client's RCAS) and falling back are those of
[Upscaler providers](#upscaler-providers). It is no add-on: a server's add-on policy does not see it, and a renderer
without it runs FSR 3.1 or `taa` with a log line, keeping the saved choice.

- The scene keeps motion and depth together. Temporal prep writes XY directly into RG16F for MetalFX. Frame generation
  keeps the four-channel prepared image for the client's interpolator and converts XY for Apple. A provider usage
  mismatch also takes the conversion path. Jitter, motion scale, exposure, reactive mask and RCAS are unchanged.
- A change to render scale alone, with frame generation off, can reuse exact-size Metal targets on the same queue.
  Each submitted command buffer retains its resources. The cache keeps up to 32 spare images within the smaller of
  256 MiB and 1/32 of the recommended working set. It drops the spares under memory pressure. One alternate scaler
  can be reused at the same output size. Each switch resets history. A window resize, provider change or change of
  attachments still rebuilds normally. Set `HAILSTONE_METAL_NO_TARGET_CACHE=1` to compare with a full rebuild.
  Render scale stays at the player's choice.
- **Limit:** it enlarges each side at most as far as the GPU says (the log's "MetalFX: enlarges up to"). Where the
  render scale asks for more, as 33 % (Ultra Performance) does of a limit of 3, the scene is drawn just large enough
  (`render::at_most_upscaled`).
- **Frame generation:** on macOS 26 its frame interpolator makes the frame between, from the two pictures and the
  frame's depth and motion (`UpscalerProvider::interpolate`), in place of the client's steps 2 to 4 below. Pictures,
  the UI and presenting stay the client's. The client is built without macOS 26's SDK, so the class and each call are
  looked up when it runs. Where one is missing or refused, the client's own frame generation goes on, with a log line.
- MetalFX opens its own encoders. The uncovered time around them includes any scheduling gap. Use Xcode to
  separate the cost of MetalFX itself.
  `/debug_perf_gather` measures it at 100, 67 and 50 % beside FSR 3.1. On an M4 Max at 3840x2160, held to 120 FPS by
  vertical sync, it took about 3 ms of a frame at 67 and 50 % and 5.4 ms at 100 %. The whole frame then took the GPU
  5.9, 5.8 and 11.1 ms, against 4.9 to 5.7 ms at full size with SMAA: it saved nothing in that view.
- **Not verified:** the picture in motion, and Frame Generation with it (docs/unknowns.md "Metal"). The Metal
  renderer's test draws with it where the GPU has it, and warns where it has not, as a virtual machine's may not.

### Frame generation

`display.frame_gen = true` (Options > Frame Generation, shown with a temporal upscaler; the viewer's `--frame-gen`)
presents a frame made between each two real ones, from the motion and depth of the temporal upscaler that runs; under
`fsr1` it stays off with a log line. With `metalfx` on macOS 26 Apple's interpolator makes it ([MetalFX](#metalfx)).

It is Hailstone's own, fed by the engine, not a layer guessing motion from finished images. What to show where the
frames disagree follows kettle-framegen (the same author's BSD-3 Vulkan layer; no code taken).
`render/frame_gen_logic.h` holds the decisions (unit tested), `render::FrameGen` (`src/render/frame_gen.cpp`) the GPU
side. The steps:

1. **Pictures without the UI** (below).
2. **Motion at the in-between time** (`fg_scatter.comp`, two runs).
3. **Holes** (`fg_fill.comp`).
4. **The in-between frame** (`fg_synth.frag`, the view's size).
5. **Presenting.**

#### Frame generation: pictures and motion

The post pass draws into one of two pictures (the view's size), not the swapchain, and the UI into its own image
(cleared transparent, premultiplied). The in-between frame uses pictures alone, so text and windows never warp. Each
presented image is a picture with the UI over it (`fg_composite.frag`).

Each pixel moves along its motion to where it stood at t = 0.5 (`kFrameGenTime`). The nearest depth landing on a place
wins (reverse Z, atomic max) and writes its motion there. The first run also marks each pixel's place a frame ago, with
its depth, so step 4 can tell a last-frame sample that was hidden behind something nearer.

#### Frame generation: holes and cracks

A place nothing landed on is being covered. A small search in eight directions out to 32 pixels finds the farthest
mark bordering it, only to choose the hole's depth (the background's, not whatever covers it). The hole's motion is
worked out analytically from the camera's turn between the two frames (`render::reprojection`, the same matrix the
temporal upscaler's motion comes from) at that depth, by fixed-point steps back from the hole's midpoint to the
current-frame source point the synthesis samples (`uc = uv - 0.5 * motion(uc, d)`); a camera turn moves nearly every
depth alike, where copying a border pixel's constant motion across the hole stretched it. The hole is flagged so the synthesis takes it from the last frame alone. With no mark near, it
uses far depth 0 (sky) and the same analytic motion, flagged separately from a marked hole so depth 0 stays a real
depth rather than "no mark". If that analytic reprojection fails there (the point lands behind the previous camera
or is non-finite), the no-mark hole is flagged on its own (z = 3, no analytic motion) and the synthesis uses the
neutral previous-picture-at-`uv` fallback directly, skipping the hidden check and search.

A crack is not a hole: same-surface marks (depths within 5 %) up to four pixels away on two opposite sides mean a
surface whose pixels spread apart (a character turning or nearing the camera). A crack takes the nearer side's motion
and is blended as usual, unless this frame shows something nearer along that motion: then it is background behind a
thin figure, a hole after all. Treating cracks as holes sprinkles characters with specks of the background.

#### Frame generation: synthesis

Each pixel samples this frame (back along the motion) and the last one (forward). Of the 3 x 3 motion texels round the
pixel it takes the one along which the frames agree best, nearer ones favoured (the background's motion would cut out
a thin figure such as a sword). Each neighbour's crack flag is checked against this frame's depth before its motion is
used, so a neighbour that is really background behind a thin figure is treated as a hole and skipped. Then:

- **Frames agree:** blend by the time.
- **Flagged hole:** the last frame; where the last frame had something nearer there, this frame along the motion when
  nothing nearer covers it. Depth 0 is sky or far, a real depth; the previous frame's keys alone say whether there was
  anything there.
- **In neither frame** (background between a character's legs; behind a thin sword): the nearest background sample of
  either frame, searched in eight directions out to a radius scaled by the full motion length (next power of two from
  64 up to 512 pixels). A "clear" sample must have no nearer current-depth neighbour in its 3 x 3 texels, so an
  upscaled character's outline is not taken as background. If no clear sample is found, the last picture at the
  output pixel is used, never a sample known to be hidden or a known coverer. A smaller, one-frame search draws a
  second leg.
- **Seen through a glass shield:** counts as covered, or a second shield appears beside it.
- **Came out from behind:** a last-frame sample landing where something nearer was then takes this frame, however
  alike the colours.
- **At an edge:** a this-frame sample at the edge of something nearer (including in the 3 x 3 current depth round
  it) takes the last frame, or the anti-aliased outline draws a second one beside it.
- **Other disagreement** was uncovered: this frame.
- **Off screen:** the other frame.
- **Reactive mask** (particles, spells, rain: no motion of their own): this frame along the motion, not two copies. The
  mask is read at the current frame's source point (`uc`, where this frame is sampled), and its pull is left out in a
  hole, where this frame shows what covers the place.

#### Frame generation: presenting

A second swapchain image is acquired (`Frame::generated_available`) and both are submitted together, the in-between
frame first. FIFO is forced whatever `display.vsync` says, and the swapchain gets one image more (min + 2), so presents
alternate evenly at half the refresh. With fewer images (a surface's maximum) the second is taken only when one is
free.

`frame_gen_ready` makes no frame across:

- a cut, reset or resize, or the first frame after one;
- a camera snap over 8 units (`kFrameGenMaxStep`: the chase camera pushed in by a tree, or zoomed); running moves it a
  unit or two a frame;
- a camera turn over 12 degrees a frame (`kFrameGenMaxTurn`): fast normal pans (about 5 degrees a frame) still
  generate; this backstops extreme spins where a generated frame's holes and edges are not worth showing.

The real frame is then shown twice (`frame_gen_repeat`), keeping two images a frame, so the cut adds no hitch.

#### Frame generation: cost and limits

Per real frame: two small compute passes at the scene's size, two full-screen draws at the view's, one more composite.
The game reacts up to one real frame later.

- A moving thing the depth does not hold (glass, water's surface) follows what is behind it.
- Thin edges can leave a pixel-wide trace where they were about to cover the background.
- A thin, fast-swinging part (a sword) can break up as the camera turns.

#### Frame generation: measuring it

In the model viewer an animated character stands in a zone. `--orbit D` circles the camera round it at D degrees a
second; `--spin D` turns the models on the spot. With `--frame-dt` both viewers' clocks step exactly and a timed run
(`--frames`) takes no input, so runs agree to the pixel. A run at half the step renders the truth the in-between frame
stands for. Against it, the mean error round the character is about 1.0 .. 1.4 (a plain blend or the nearer real frame
scores 4.8 .. 6; two runs of the same frame about 1.0).

- `--screenshot-generated` saves the in-between frame with the real one after it (`FILE_real`): in the viewer its
  last frame (the one before as `FILE_prev`), in the client every screenshot, the input script's `shot` too.
- The viewer's `--frames` log counts in-between frames presented.
- The performance window shows rates, skips, pacing and GPU time (`VkContext::frame_gen_stats`, docs/dev-ui.md).
  Generated GPU time counts only frames that synthesised one.

#### Swapchain: screenshots and recreation

Screenshots copy the presented swapchain image, so the swapchain asks for `TRANSFER_SRC` when the surface offers it.
If not, a screenshot is refused with a log line (and a chat line for the screenshot key).

Ordinary PNG and JPEG screenshots finish encoding and saving on the file thread after GPU readback, retaining
the capture's timestamp and comment metadata. A `request_frame` callback uses capture mode and runs synchronously
once that real frame's pixels are ready; frame generation does not replace its pixels with a generated frame.

`FrameOutcome` counts a successful real-frame submission separately from images accepted for presentation.
A generated image can increase the accepted-image count; it does not make an unaccepted real frame presented.

The readback is 4 bytes a pixel, so a screenshot is also refused unless the swapchain is 8-bit RGBA or BGRA
(`render::screenshot_format_supported`). A surface offering no such format with sRGB colour space gets its first
format, maybe FP16 or 10-bit HDR; one reporting no format fails the swapchain's creation.

The swapchain is remade when the window's framebuffer size changes from the size it was made for.
Before the old one is let go, the surface is asked for its size: while it has a zero side (Windows reports 0x0 for a
minimised window, sometimes before SDL's window state says so) the frame is skipped, nothing is destroyed, and the
swapchain is made on a later frame once the surface has a size (`render::surface_extent_empty`).

#### Uploads: no waiting for the GPU

`render::UploadBatch::submit` records its copies (and mip blits) into its own command buffer, submitted on the frame's
queue with its own fence (`VkContext::submit_upload`); its closing barriers make the results visible to every later
submission. So a model, texture or icon sheet put up while a frame is recorded is drawn by that frame.

Staging buffers go once the fence signals. Past 256 MB of staging in flight, the oldest uploads are waited for. A
zone's vertex and index buffers are staged in pieces (`UploadBatch::buffer_pieces`), so a long build holds at most a
32 MB budget of staging. `VkContext::immediate_submit` stays synchronous, for the context's own one-off work.

#### Uploads: retiring resources

What a frame in flight (or an upload) may still use goes to `VkContext::retire`, not destroyed after
`vkDeviceWaitIdle`. It is freed once the frame being recorded, every earlier upload and any `frames_ahead` more are
done (`render/retire_queue.h`); the UI's textures take one more frame. A `ZoneRenderer` is let go this way, so freeing
it does not stall the frame.

A replacement uses the same framebuffer size checked before handing off `oldSwapchain`. Before rebuilding it
waits only for the frame fences of the two frames in flight, at most a second each: a timeout skips the frame
with the old swapchain still in place, and uploads in flight are not waited for. Retired chains wait for
presentation fences, including any older fence replaced on reuse, or for a replacement's presented image to be
acquired again and its submission completed. A retired chain with an unsignalled older fence is quarantined too.
An OUT_OF_DATE presentation fence is only polled, and its chain is quarantined instead of holding up others.
After three pending replacements the window size and presentation options must hold for four polls before another
rebuild. More than twelve quarantined chains, or twelve chains waiting to retire, restart the renderer through
the surface recovery path. A graphics queue wait alone cannot prove presentation has finished.

The ImGui textures (`src/ui/imgui_vk_textures.h`: UI art, icon sheets, browser tabs) come from the client's own
descriptor pools, a new one made when they fill (a full one is not asked again) and one left empty destroyed unless
it is the newest (`ui::DescriptorPoolBook`). `ui::UiTextures` keeps at most 1024 files (`kMaxFiles`), retiring the
least recently asked for.

#### Modern lighting: the translucent split

In the modern lighting the scene is split for the water:

1. The zone's opaque draws (`render::ZonePhase::Opaque`, water held back), placed objects and characters' opaque and
   alpha-tested parts (`render::ActorPhase::Opaque`).
2. `begin_translucent` snapshots the resolved colour and depth (sample 0) into images `shadow_set()` binds as 1 and 2:
   copies at one sample, except that at one sample without tile memory the depth is read in place where nothing drawn
   after the split writes depth (no grass), or the split is skipped where nothing reads the copies
   (`render/depth_snapshot.h`); with MSAA the colour is a copy and the depth is the resolved image itself, with no
   second copy.
   With MSAA and modern lighting the colour is resolved at the split only when water in view reads that copy;
   otherwise it is resolved once, at the scene's end, so places without water in view cost less GPU time. In the
   Bazaar at hour 23, 3840 x 2053 with SMAA off, total GPU time fell from 3.675 to 3.404 ms a frame at 4x MSAA (split
   row 0.797 to 0.596 ms) and from 3.222 to 2.923 ms at 2x. The depth is always resolved at the split, and again at
   the scene's end only when depth is written after it (the grass); without that the split's depth is the final one.
   The multisampled depth also stays in a compression the resolve can read, so the driver need not unpack it first.
   Together with the farthest depth ("GPU visibility" above) this made a frame cheaper on the GPU (3840 x 2053, SMAA
   off, one run each): in the Bazaar at hour 23 from 3.662 to 2.950 ms at 4x MSAA and from 3.186 to 2.661 ms at 2x;
   outdoors, in the village of The Jaggedpine Forest at hour 14.1 with grass on, from 5.370 to 4.786 ms at 4x and
   from 4.719 to 3.961 ms at 2x. Video memory stays even: one depth image more (the farthest depth), one less (the
   copy).
   With Metal's `early_resolve`, a depth-only split that resumes the samples stores them and resolves only depth.
   The last split resolves both attachments for single-sample drawing, so there the depth snapshot is a copy too
   (`VkContext::kDepthResolvedOnDemand`). When the snapshots have no readers, `merged_passes` can skip that split and
   keep MSAA through the end of the scene.
3. Drawing continues into the same targets (the resolved ones after Metal's early resolve):
   - grass, which can cover the ring drawn on the ground beneath it,
   - characters' blended and additive parts (`ActorPhase::Translucent`, in every lighting): they write no depth, so
     grass drawn after them would cover a glass shield or a glow;
   - `ZonePhase::Translucent`: water, then blended and additive draws.

Being after the copies, a character's blended parts are missing from what the water shows through it.

The characters' opaque and alpha-tested parts are drawn nearest character first (`ActorRenderer::opaque_order`: by
the distance from the camera to each instance's place, the model origin its view culling tests, ties by spawn id), in
every lighting and in the viewers, so a character behind another is not shaded where it is covered. A character's own
parts, the blended and additive passes, the poses and the shadows keep their order. The picture is the same: the
opaque pass writes depth without blending, and only two characters' surfaces at exactly the same depth in one sample
could tell the orders apart.

That pass is swept once per rasteriser state, each sweep nearest character first (`ActorRenderer::opaque_state_group`):
the one-sided parts of EQ-wound meshes, the one-sided parts of EQG (mirrored) meshes, then all two-sided parts. So
the cull mode and front face change at most a few times a pass instead of part by part; on AMD each change rolls the
GPU context, and in a Bazaar crowd 390 rolls a frame stalled half the pass. A two-sided part keeps whatever front face
is set, in every pass: without culling nothing reads it (the actor shaders read no `gl_FrontFacing`, the pipelines
have no stencil or depth bias). Here too only surfaces at exactly the same depth in one sample, one part of each
group, could tell the orders apart.

A character draw pushes 32 bytes (`render::ActorPush`: texture slots, bone offset, tint, alpha reference, opacity,
surface token, whether the part takes the fog), which AMD keeps in registers. What a whole view shares (its
view-projection, fog colour and range, camera; a light's place and radius; the mirror's daylight) is a record
(`render::ActorView`) in a per-frame table, set 3, bound at the record's offset once per view (`bind_view`); the same
view twice in a row (opaque then translucent, a light's six faces) reuses its record. The shaders read both through
`shaders/actor_view.glsl`. The values are the ones pushed before, so the picture is the same.

#### Depth pre-pass

`display.depth_prepass` is on by default in the client (off before 2026-12; with Direct3D 12 it saved about 150 W of
the graphics card's power in a busy view of Freeport's temple, measured with `/debug_perf_gather`). The Options
window's Depth Pre-pass (either UI pack) switches it from the next frame. The viewers leave it off unless given
`--depth-prepass`. The zone's opaque and alpha-tested geometry is then drawn depth-only (`ZoneRenderer::draw_depth`,
`shaders/zone_depth.frag`), then coloured with depth test equal and no depth write, so a pixel is shaded once.

- The pre-pass uses the colour pass's alpha test and discards every pixel `zone.frag` does (the isometric cut-away
  included); `zone.vert`'s position is `invariant`. Otherwise depths and edges would disagree between passes.
- A draw for which that shader would decide nothing (no alpha test, no fading level of detail, no isometric cut this
  frame; `ZoneRenderer::depth_is_solid`) is drawn with no pixel shader, and all such draws go first.
- In Modern, with or without the pre-pass, the same solid surfaces can use the build of `zone.frag` without
  discards or sample mask writes (`zone_light.frag.spv`). Both light specializations are off, so it draws the full
  colour. Motion targets, cutouts, fades, isometric cuts and the separate coarse light pass retain their own pipelines.
- On a GPU with tile memory and MSAA only the cut-outs are drawn twice ("Tile memory").
- Zone geometry only: water stays out; objects, flora and characters keep their single pass.
- The colour pass comes after the opaque objects, characters and spawn boxes (`ZoneRenderer::colour_after_opaque`):
  where they cover the zone, its equal test fails and the zone is not shaded there. Not where WLD details blend over
  the background, nor with the world decals or the isometric silhouette, which draw on the zone's colour before the
  characters; then the zone is coloured first, as without the pre-pass. One difference remains: a sample where an
  object's or character's depth equals the zone's exactly (coplanar surfaces) went to the object, drawn later with
  greater-or-equal; it now goes to the zone, whose equal test passes there too, and to a blended overlay on it.
- A zone builds both pipelines either way, so the switch needs no reload. Without the optional shader the zone draws
  the single pass, with a log warning.
- The Direct3D 12 module draws it the same way, under the same switch (`PortableZoneScene::depth_prepass`): the client
  plans the pre-pass's runs with the Vulkan renderer's rules (`render/zone_draw_plan.h` `zone_in_prepass_round`,
  `zone_colour_after_opaque`) into `rhi::Zone::depth` (the solid ones first, `rhi::kZonePassDepthSolid` with no
  pixel shader, then `kZonePassDepth` with `zone_depth.frag`), and marks the opaque runs it covers
  `kZonePassEqual`. The module draws the depth where the zone's opaque runs went, and their colour after the opaque
  objects and characters when `rhi::Zone::colour_after_opaque` (`d3d12/ring_passes.inc`), else right after the depth.
  It has no GPU culling, world decals or isometric silhouette, so neither the pre-pass's two rounds nor the late
  colour's exceptions for those apply. The performance window's "GPU passes" show it as "zone depth prepass".

#### The zone's light pass

`display.zone_light` is `2x2` by default in the client; the zone viewer's own default is `off`, and a saved value,
`off` too, is kept. Over the depth pre-pass, the zone's own light (its lamps, torches, carried and spell lights, sky,
ambient and baked light: all but the sun's or moon's direct light) can be worked out in a pass of its own, at a
coarser shading rate: once per 2 x 1 (`2x1`) or 2 x 2 (`2x2`) pixels. The Options window's Coarse Lamp Light (either
UI pack) offers Off, Automatic, fine (2 x 1) and Automatic (2 x 2). The Automatic rates run the pass only where
enough lamp light is in view to pay for it (below); a choice in Options applies at once (the scene targets are made
again). The viewer and client have `--zone-light RATE`. `1x1`, the split at full rate, is for comparing and not in the
Options window.

- The light pass (`ZoneRenderer::draw_light`, `VkContext::zone_light_pass`) draws into a float target (RGBA16F at
  the scene's size, about 63 MB at 4K) at the pipeline's own fragment shading rate (`VK_KHR_fragment_shading_rate`,
  set as dynamic state). The zone's colour pass then reads that light at its pixel (`texelFetch`) and adds the sun's
  direct light with its shadow and the textures at full rate. Depth is tested per pixel, so light never leaks across
  an edge.
- One `zone.frag`, two specialisation constants: `kLightOnly` for the light pass (no discards, the sun's direct term
  left out) and `kLightFetched` for the colour pass. The light pass's pipeline is built from `zone_light.frag`,
  `zone.frag` compiled with `HAILSTONE_ZONE_LIGHT`, which leaves out the `gl_SampleMask` write: on RADV a shader that
  writes a sample mask anywhere, even after its early return, is shaded at 1 x 1 whatever the rate. The colour pass
  reads the target through its own descriptor set (set 3 binding 1 in `light_shade_sets_`; every other draw has a
  stand-in there), so no image is bound as target and sampler at once. The zone builds both pipelines where the
  device can run the pass; an install without `zone_light.frag.spv` draws one pass, with a log warning.
- It runs only where it can (`render/zone_light_pass.h`): the device has `VK_KHR_fragment_shading_rate` with
  `pipelineFragmentShadingRate` (`DeviceCaps::shading_rate`; as a rule AMD RX 6000 and later, NVIDIA GTX 16 and RTX,
  Intel Xe), one sample (MSAA off), the depth pre-pass on, the modern lighting, and enough lamp light in view to pay
  for the pass. Otherwise the colour pass works the light out as before, in one pass.
  `HAILSTONE_GPU_FALLBACKS=no-shading-rate` forces it off. The target is made with the scene targets only when the
  pass can run.
- Enough lamp light (`zone_light_pays`, weighed once a frame in `ZoneRenderer::light_pass_ready`): each zone lamp and
  dynamic light whose sphere reaches the view counts with the share of the screen its sphere can cover
  (`sphere_screen_share`, the rectangle its points can project to), a dynamic light at 0.15 of a lamp
  (`zone_light_work`): in the single pass a lamp costs the zone row 0.05 to 0.08 ms for each screen it covers (the
  light grid's loop and its shadow look-ups), a carried or spell light 0.005 to 0.01 ms. The sum is about the lamps an
  average pixel loops over (the Direct3D 12 module weighs it at twice that, below). The pass draws the zone's lit triangles once more (about 0.25 ns each), so the sum it
  needs grows with them: 2.5 plus 60 for each triangle a pixel, the triangles being what the GPU kept where it chose
  the frame's chunks, else the pre-pass's. Running, it stays down to three quarters of that; between the two it keeps
  the last frame's choice, so a view on the edge does not switch back and forth, and a choice holds for at least a
  second (the sum can jump by a whole lamp when a lamp's sphere reaches the camera's plane). A zone's first frame,
  before any pre-pass, leaves it off. Where it is skipped the light is exactly the single
  pass's; the frame it switches, the picture steps by what the coarse rate changes (below). The log says when it
  switches, with the sum, and the viewer's `--frames` run ends with how many timed frames ran it. Coarse Lamp Light's
  Automatic rates are the switch for the whole of it: there is no setting of its own.
- The thresholds come from these viewer scenes (4K, `2x2`, the zone light and zone rows with the pass against without
  it, RX 7900 GRE): Umbral Plains' forest weighs 0.56 (1.16 with 4 carried lights) and the pass costs 0.51 to 0.55 ms
  more than it saves; West Commonlands 5.6, 0.03 ms more; the Bazaar without its crowd 3.5, 0.20 ms less, with 40
  carried lights 9.5, 0.43 ms less; East Freeport at night 10, 0.37 ms less (with a crowd of 60, 0.19 ms); the Plane
  of Knowledge at night 17.6, 0.05 ms less; Greater Faydark at night 25.9, 0.21 ms less. What the pass costs grows with
  the zone's triangles (0.09 ms in the Bazaar, 0.55 ms in the forest): in Jaggedpine's village, 8.6 lamps a pixel over
  3.3 million triangles, it loses 0.71 ms, and there the sum it needs is 27.5.
- The upscaler does not matter. Under FSR 1, TAA, FSR 3.1 or an add-on upscaler the pass runs at the render size
  (the target is made again with the scene targets when the render scale or the window changes), with the frame's
  jittered projection, so the colour pass reads light shaded under its own jitter. The motion vectors and the reactive
  mask stay the colour pass's: its light-reading pipeline is the equal one's, with the same attachments, and the
  light pass's `zone_light.frag` (built without `HAILSTONE_SCENE_MOTION`) writes only the light target and leaves the
  motion vertex shader's outputs unread. Upscaler add-ons and frame generation read only the scene's colour, depth,
  motion and masks, never the light target.
- The GPU timer and captures have a "zone light" row and label, before "zone".
- The Direct3D 12 module draws it the same way (rhi 29, `rhi::Zone::light`). The client decides it as Vulkan's
  `ZoneRenderer::light_pass_ready` does, with the same rules and thresholds (`render/zone_light_pass.h`
  `ZoneLightSwitch`, `render/zone_draw_plan.h` `zone_light_in_view`, shared with Vulkan), in
  `render/portable_zone_gpu.cpp`: where the module's device sets a draw's shading rate (variable-rate shading
  tier 1, `rhi::kShadesCoarse`), with one sample, the pre-pass and the modern lighting, it hands over the lit opaque
  runs over the pre-pass once more as light runs (`rhi::kZonePassLight`, drawn with `zone_light1`, `zone.frag` built
  with `HAILSTONE_ZONE_LIGHT` and `kLightOnly`) and marks the runs themselves `rhi::kZonePassFetched`
  (`zone_fetched1`, `kLightFetched`). The triangles a pixel it would draw are the pre-pass's over the scene's pixels, and the lamp light weighs twice what it does with Vulkan (`kZoneLightModuleWeight`): the module's zone shader spends 1.4 to 1.7 times Vulkan's cycles on a pixel's light, so the pass pays with less in view. In Freeport's temple at 2 lamps a pixel, below the shared threshold, it took the card from 185 to 103 W. Vulkan keeps the unweighed thresholds: the same weight saved power there too on Windows (one card, RX 7900 XT, at a frame cap), but it is not yet checked with RADV or another card (docs/todo.md).
  The module draws the light runs into an RGBA16F target of the scene's size (`ZoneLight`, made the first frame that
  needs it, about 30 MB at 2560 x 1440), testing the scene's depth equal, at `RSSetShadingRate`'s 2 x 1 or 2 x 2,
  right before the zone's colour (`d3d12/ring_passes.inc`); the colour pass reads it through the zone's shade table
  (t1 space3). A frame where the module cannot draw it (more samples than one, its target not made) draws the readers
  as the equal pass, working their light out themselves. The performance window shows it as "zone light".
- At `1x1` the picture differs from the single pass only by the target's half floats: 1.5 % of the pixels by 1/255 in
  the Bazaar crowd scene, none by more. A 32-bit target gives the single pass's picture exactly, but costs 0.165 ms
  more in the colour pass at 4K, so the target stays RGBA16F.
- Measured in the viewer (4K, MSAA 1, RX 7900 GRE, RADV) at `2x2`: the Bazaar's night crowd scene 4.13 -> 3.26 ms of
  GPU time (the zone 1.38 -> 0.32 + 0.19 ms), without carried lights 2.91 -> 2.47 ms, by day 5.23 -> 4.36 ms; 9 to
  48 W less at a 144 fps cap. 0.01 to 0.29 % of the pixels differ by more than 2/255, at most 0.01 % by more than
  8/255 (thin poles and beams, the soft edges of lamp shadows); a turning camera the same. Where a lamp is in view but
  far off, as in West Commonlands, the pass costs about 0.05 ms more than it saves.
- Under the temporal upscalers, same viewer and scenes at `2x2`: TAA 100 % 0.20 to 0.78 ms less, TAA 67 % and
  FSR 3.1 67 % 0.08 to 0.38 ms, FSR 3.1 50 % 0.05 to 0.20 ms; 37 to 47 W less at the 144 fps cap with TAA 100 %, 10
  to 27 W with FSR 3.1 67 % (at the smaller sizes the card already sits at its lowest clock). A still camera is as
  steady as without the pass; turning, 0.01 to 0.1 % of the pixels flicker by more than 2/255 against the 1 x 1
  picture, at most 0.002 % by more than 8/255. FSR 3.1's own pass takes 0.02 to 0.06 ms longer with `2x2`, for a
  reason not known.

On a desktop GPU without scene motion the zone also builds plain-surface builds of its opaque colour and light
pipelines (`HAILSTONE_ZONE_PLAIN`, `render/zone_plain_build.h`): `plain_zone.frag`, `steady_plain_zone.frag` with the
calm distance, and `plain_zone_light.frag`. Classic lighting has `classic_zone.frag` (`HAILSTONE_ZONE_CLASSIC`) for its
plain opaque pipeline. They are made only where the `.spv` exists; a missing module leaves that pipeline on its base
build.

#### Character lamp light

`display.actor_lamps` is `fast` by default: a lamp far from a character, which lights it almost evenly, is worked
out once per character and frame on the CPU (`render/actor_lamps.h`). With `exact` every zone lamp a character's
pixel can reach is worked out at that pixel (`light_grid.glsl` `local_lamps`), as before. The viewer keeps `exact`
unless `--actor-lamps fast` is given. The Options window's
Character Lamp Light (either UI pack) switches it at once; the viewer and client have `--actor-lamps exact|fast`.
Modern lighting only.

- Per character and frame (`ActorRenderer::write_lamp_records`, `ActorLampSum::build`) the CPU takes the zone's lamps
  that reach the character and are within `local_lamps`' reach of the camera. Distances are measured in the
  character's radius (its posed draw radius: every pixel of it, wings and weapons included, lies within it of the
  root). A lamp without a shadow cube at least 4 radii from the root goes into a sum: order-2 spherical harmonics, nine
  values a colour, of the light it gives each direction at the root with `local_lamps`' colour, falloff and wrapped
  facing. The pixel reads the sum by its normal (never below 0). For one lamp the harmonics are within 3 % of its
  light on average and 8.5 % at worst of what the pixel would work out; a six-direction ambient cube was off by 10 %
  on average and 27 % at the 99th percentile, and changed 1.3 % of the character pixels by more than 2/255.
- A lamp nearer than 3 radii stays on a short per-pixel list (at most 16, the nearest first; one past that goes into
  the sum whole). Between 3 and 4 radii its share moves linearly from the list to the sum, so nothing pops as a
  character walks. A lamp with a shadow cube this frame always stays on the list, ahead of the rest. The carried and
  other dynamic lights (the scene's light list) never enter the sum: they stay per pixel.
- A carried light sits just over its carrier's head (`game::carried_light_lift`: the eye's height above the spawn's
  place, plus 3 units) and lights it by facing, with `render::kCarriedLightEven` (15 %) of the way to even for the
  carrier's pixels near it (`shaders/carried_even.glsl`, characters only): whole within 8 units of the light, gone
  by 14. The facing lights the hair from above; the share keeps the face out of shadow. It used to sit 4 units over
  the place, inside the body, where a pixel's facing flipped with every sway of the head over it: white hair
  flickered on the trailing side as the character ran. The falloff, colour and shadow are unchanged.
  `/debug_light_carriedlight` compares: `above [0-100]` with another share, `even` inside the body and wholly even,
  `old` inside the body by facing (`SceneLighting::carried.w` is the share).
- Texture capacity reserves three storage descriptors per actor set for bones, lighting and lamp records.
  The world and up to three previews share a quarter of the global update-after-bind descriptor budget.
- The records go in a per-frame buffer (actor set binding 2, `shaders/actor_lamps.glsl`): a table by bone offset,
  then the records; the actors' textures moved to binding 3. The scene's actor renderer draws with pipelines
  specialised with `actor.frag`'s `kLampSum` (`actor_lamps_summed`), built next to the usual ones, so the switch needs
  no reload. A record names the bone offset it was made for; a draw whose offset has none this frame takes
  `local_lamps`. The listed lamps go through `actor_listed_lamp`, a copy rather than a function shared with
  `local_lamps`, which cost the Exact pipelines 14 instructions.
- No records are written, and the frame draws with the Exact pipelines, with `exact`, in the classic lighting, in a
  zone without a lamp grid, or when the lamps are off (`vision.w` 0). A character gets no record, and every lamp per
  pixel, when its shadowed lamps do not fit the list, its radius is not a positive finite number, or past 2048
  characters in a frame. `exact` is the old path, the same picture to the bit.
- The viewer logs the records' CPU time (`crowd cpu: ... lamp records X`) and, with `fast`, the lamps per character
  (`crowd lamps:` summed, fading, near, shadowed, and the characters left to every lamp per pixel).
- Measured (viewer, 3840 x 2053, MSAA 1, depth pre-pass, RX 7900 GRE): in the Bazaar with 120 NPCs, 40 of them
  carrying a light, each character summed 10.2 lamps and kept 0.4 near and 5.0 shadowed ones per pixel; the actors
  row went from 1.60 to 1.16 ms and the GPU's frame from 4.34 to 3.91 ms (with Coarse Lamp Light at 2 x 2 3.48 to
  3.07 ms); at the 144 fps cap 195 to 168 W, with 2 x 2 135 to 114 W. East Freeport at night: actors 1.16 to 0.87 ms;
  a lane with only shadowed lamps 1.91 to 1.83 ms. The records cost 0.05 ms of CPU for 120 characters. Picture: 0.10 %
  of the Bazaar's character pixels changed by more than 2/255, none by more than 8 (East Freeport 0.001 %); a crowd
  moved past the lamps in ten steps showed no jump.

The scene target holds linear colour. The classic lighting computes in display (sRGB) values as the classic renderer
does, converting at the end of each shader; the modern lighting computes in linear HDR.

### Smooth classic lighting

The lighting has three levels (`render::LightingMode`, the Options window's Lighting choices): Classic, the original's
look; Smooth Classic (`display.lighting = smooth`, `/lighting smooth`, the viewer's `--lighting smooth`); and Modern.
Smooth Classic is Hailstone's own: classic values, two worked out differently (`shaders/classic_light.glsl`).

**The region light per pixel.** The original runs the region effects' light (`classic_region_light`: vertex colour,
ambient, special ambient and the sun weighed by the vertex alpha, saturated) per vertex; `zone.frag` runs it per
pixel, then adds the lights.wld term (`v_point`).

The sun shades by the pixel's normal, and a face's middle no longer dims between saturated corners. A mesh without
normals takes no sun.

**Soft highlights** (`render::Tonemap::Soft`, Smooth Classic's automatic tone curve). The original's frame buffer
clips, so what is drawn past white turns flat (mostly night flames in the cities). Display values to 0.8 stay exact;
above, each channel rolls off towards white (`soft_highlight`: display 1 to about 0.93, 1.5 to 0.99). That keeps colour
in a flame's core and cuts clipped pixels by about 40 %; full whites are about 7 % dimmer.

Fog stays per vertex: per pixel changed almost nothing.

The cost is a few instructions per pixel. Only the zone renderer distinguishes it (`SceneLighting::ambient.w`);
everything else treats Smooth Classic as Classic.

#### Classic lighting: characters

The classic lighting lights characters with the zone's scene light (`render::classic_actor_light`, mirrored in
`shaders/actor.frag`): the region shaders' vertex formula. The vertex colour is the zone's baked light where the
player stands (the ambient probe, `render/ambient_probe.h`), its alpha the sky's share; with none, black with the full
share. The result stays between `kClassicActorFloor` (0.25) and 1; a soft key light from above shapes the body
(0.7 .. 1). This is the client's own: how the original lights skinned models is not traced. Doors and ground objects
keep a fixed key light dimmed by the hour (down to 0.3 at night).

In the modern lighting, things that give off light are drawn past white so they bloom: additive particles (spells,
fires) x `render::kParticleGlow` (2.5), lava's own light x 2.5 (`shaders/zone.frag` `emit`), the sun and moon x 4.

#### Textures: colour mip chains

World textures (zone, objects, characters, sky, particles) upload as `render::TextureUse::Color`, with mip chains
built on the CPU by `assets::build_color_mips`:

- filtered in linear light, colour weighted by alpha;
- transparent texels take opaque neighbours' colour, so palette index 0 does not fringe leaves;
- cut-outs keep level 0's coverage on every level, so trees stay full at a distance;
- DDS files shipped without mips get a chain too.

A fully opaque image with power-of-two sides needs none of that: its chain is a plain average, so the GPU builds it
(`render::gpu_builds_mips`, `render::prepare_texture_image`), blitting an `R8G8B8A8_SRGB` image
(`VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT`) level by level in linear light. The shaders sample an `R8G8B8A8_UNORM` view;
the result agrees with a CPU chain within a rounding step per level (tests/texture_test.cpp). These keep the CPU chain:

- a device that cannot blit that format with linear filtering (`DeviceCaps::srgb_mip_blit`);
- an image of another size: a 2:1 linear blit of an odd level reads other texels than the CPU's 2x2 box;
- an image with a cut-out: the GPU's levels would blend the colour key back into the edges.

A texture shared through the broker ("Shared GPU textures" above) gets its colour chain on the CPU
(`render::prepare_immutable_texture_image`), since the broker's image is UNORM. Data images keep their ordinary mip
recipe; BC formats the device lacks are decoded first.

At a zone's load, `ZoneRenderer::prepare` calls `render::prepare_zone_texture_levels` once: the CPU chains are built
there in groups of a few images on up to four worker threads (`core::WorkerPool`, as the opaque triangle order),
before the main thread uploads them in slot order. An image whose levels are final goes up as `TextureUse::Data`.
Opaque power-of-two colour images on a device that can blit an sRGB view, with no shared cache active, still leave
their chain to the GPU.

#### Textures: alpha and colour keys

A material that never reads its texture's alpha (opaque, no alpha test: EQG `Opaque_*` classes and the classic opaque
methods, `MaterialState::alpha_unused`) uploads it as `TextureUse::OpaqueColor`, made opaque first so the colour under
alpha 0 is drawn as the classic renderer does. A DDS's alpha is not a colour key: the hero's forge plates
(`genericplate*.eqg`, `generic_plate_blue_c.dds`) keep all but their cloth under alpha 0, drawn by
`Opaque_MaxCBSGE1.fx`; `Chroma_MaxCBSGE1.fx` draws the cloth from the same texture.

Some DDS textures were painted on a colour key anyway, their soft edges blended into it (potranquility's trees,
`dstree308/312/317/319.dds`, hold cyan under alpha 0), which blending and filtering draw as a coloured rim.

`assets::remove_color_key` finds such a key: one saturated colour under at least 90% of the alpha 0 texels, not black
or grey, not a normal map's flat blue (about 300 textures in an install). Edge texels get the leaves' own colour:

- mostly clear: their opaque neighbours';
- mostly opaque: their own with the key's share taken out (`(c - (1 - a) key) / a`).

It runs on every `TextureUse::Color` texture before its mips (a DDS's own chain is rebuilt).

#### Textures: animated

Animated textures (a classic SIMPLESPRITEDEF with more than one frame and a delay, `docs/formats/wld.md` 0x04) show
frame `(t / delay) mod count` (`render::texture_frame`) on the zone renderer's effects clock (seconds since client
start), in the zone, on doors and ground objects, and on characters and their equipment. Every frame is uploaded and
stays referenced through texture eviction and zone handoff; shadow alpha tests select the same frame as the colour
pass.

The classic flames are this: `FIRE1_SPRITE` is fire1..fire4 at 200 ms in every campfire, torch and brazier, whether
the zone places it or the server does as a door.

## Fire

In the modern lighting `render::FireRenderer` draws every flame the zone burns, instead of the animated texture or
particle cloud (the classic lighting keeps those; `/lighting` switches at once).

The flame is procedural (`shaders/fire.frag`), bright enough to bloom; a magic flame (blue, green, violet, red) keeps
the brightness in its own hue.

Each flame is one camera-facing quad turning about the vertical, drawn additively after
`VkContext::begin_translucent`, fading where it meets the scene (the depth copy) and into the haze. A wide fire
(2 units across or more, and wider than half its height) burns as a middle flame with three smaller tongues round it
(`render::add_fire_sources`).

The water's planar reflection takes the flames too (`FireRenderer::draw_reflection`, last in
`ZoneRenderer::prepare_reflection`'s pass): those whose quad reaches above the water, turned towards the mirrored eye,
cut at the surface, tested against the reflection's depth, at the mirror's quarter scale, with no soft edge (the
reflection has no depth copy). Hailstone's own: the original's water reflects nothing.

The Direct3D 12 module does the same where it draws the zone (`rhi::kDrawsZone`): `PortableEffects::compose` adds a
copy of `PortableFx`'s flame draw to the reflection, from the mirrored view, as surface 27, and the module draws those
after its own mirror passes with the fire pipeline, whose `firePixel` cuts them at the water and writes a quarter of
their light. The fire pipeline keeps the target's alpha, as Vulkan's, so the mirror's open air stays open round a
flame. That draw holds the fires in the camera's view and those the reflection takes, chosen as Vulkan's
(`fire_reflected` and `fire_in_view` from the mirrored view, `PortableFx::append_fires`'s `Mirror`): a torch above
the water stays in its reflection while the camera looks down at it, out of view itself. The GPU clips each copy's
extras. A zone given as draws (the other modules) reflects no flames.

#### Fire: where flames come from

The flames are found in the zone's data (`assets/zone_fires.h`), in three forms by the zone's era.

**Flame meshes on placed objects and doors** (the old world and Velious): materials `FIRE1`, `BFIRE1`, `BLUEFLAME01`,
`GFIRE1`, `RFIRE1` and `PFLAME01`.

- A mesh's flame triangles whose boxes touch are one flame, taking the box's foot, 0.7 of its width and 1.1 of its
  height.
- The zone and object renderers then leave those meshes out (`set_hide_flames`).

**Particle clouds on placed objects** (Luclin onwards): definitions whose sprite is `GENG*.DDS` or `GENPOP*.DDS`.

- Each kind of cloud is measured once (`app::measure_flame_cloud`) after one particle lifetime (1 to 8 s), so stacked
  clouds merge into one column. The flame takes the bright particles' reach, 0.75 of its width and 0.85 of its height.
- Flame clouds are drawn only in the classic lighting; the smoke stays.

**An EQG zone's environment emitters**: `<zone>_EnvironmentEmitters.txt` (`Name^EmitterDefIdx^X^Y^Z^[AlwaysVisible^]
Lifespan`, positions in the zone's own frame) over `environmentemittersnew.edd`.

- `assets::load_zone` adds them to the zone's particle fixtures, so both lightings draw them.
- A revamped zone loaded from its RoF2 `.s3d` (`assets::is_revamped_zone_name`: nektulos, arena...) takes none: the
  file beside it belongs to the live `.eqg`.
- Flames are definitions with a flame sprite (`FlameD.dds`, `new_flame.dds`, `new_fire.dds`, `fire01.dds`,
  `fire01_gray.dds`, `flamegray.dds`) and no "lava" in the name (nor an `mml_instance_flame` one).
- Hue comes from the definition's start colour, or for a grey one from its name (cob_brazier_green).

Not flames, though named like them: logs, coals and holders (`FIREWOOD`, `COALS`, `TORCHTOP`), fireplace stones,
Takish's red crystal torches (`TAKTORCH01`), `YKFLAME01` (black; its fireplace's flame is the cloud on it), smoke, and
`GENE01` sparkles.

#### Fire: merging and lights

- Flames from the different forms are merged, keeping the bigger where one stands in another's flame.
- Mesh fires on doors and ground objects use the current frame's transforms for the flame and its light.
  Up to eight nearby fires within Lamp Light Distance can light the scene. They share lamps within 30 units
  with the zone or each other. These lights follow Dynamic Lights and Baked Lamp Light. They use the moving
  shadow budget and leave the zone's cached lamps alone. A removed object leaves no lamp behind.
  Mesh fires stay lit with environment particles off. Red flames use the procedural fire's red tint.
- Named environment fixtures keep their sprites on a server update. Their generated light moves with the fixture
  and ends when it stops emitting. Setting environment particle density to zero leaves mesh fires and authored
  lights. The client rebuilds the generated lamps together to preserve shared sources, updates the grid once
  per changed frame and rebinds each frame slot after its fence. A refresh builds the grid, shadow entries
  and lamp constants together before retiring the old buffers. A failed upload frees only the partial replacement.
  Device recovery restores the changes.
- A flame with no zone light within 30 units gets one of its own, in its hue (EQG zones such as argath have flames and
  no lights).
- A flame with a non-finite place or size, or over 1000 units wide or tall (a broken zone file), is dropped before the
  merge.

Held torches and equipment-backed server objects keep their authored animated materials or WLD particle clouds, drawn
by `ActorEmitters`. Server doors resolved only from the zone's flattened object meshes still lack per-actor cloud
metadata.

## Particles

`render::ParticleRenderer` draws spell particles, actors' emitters and the zone's clouds as quads built on the CPU
from `game::ParticleSystem`. The emitters behave the same in both lightings, as the graphics DLL's update does
(docs/formats/particles.md).

- **Classic lighting**, as the DLL: emitter by emitter, additive or alpha-blended, none writing depth, nothing nearer
  than 2 units or beyond 500 along the view.
- **Modern lighting**: past 500 units too (Hailstone's: its view reaches further). A renderer's particles go in one
  stream, sorted back to front (the nearest kept when there are too many), without depth writes; premultiplied
  blending mixes additive and blended ones. Drawn after `VkContext::begin_translucent`, a particle fades where it
  meets the scene over a quarter of its size, and as it nears the eye.

Alpha-blended particles (smoke, dust) are lit per particle as objects are (0.3 of the sun or moon) and fade into the
haze.

Additive particles are light: unlit, `render::kParticleGlow` bright, and the haze takes their light away instead of
adding its colour. Additive smoke (a texture with "smoke" in its name, such as `CSMOKE.DDS`) is lit as smoke, so it
does not glow at night.

Each renderer sorts only its own particles; the clouds', actors' and spells' renderers draw one after another.

The stream itself (gathering what is in view, the order, each particle's light and haze, the quads) is built without
the GPU by `render::ParticleStreamBuilder` (`render/particle_build.h`), on the worker threads; `ParticleRenderer`
looks up its own texture slots for it and draws what it writes.

#### Particles: billboard modes

The EDD's billboard mode (+0x70; `render::particle_corners`, as the DLL's quad builder places the corners):

- **0** faces the camera, turned clockwise on screen by the particle's rotation.
- **1** is a streak along the particle's axis, as long as its height, widened on the screen's x only.
- **2** lies flat on the horizontal plane, turned by the rotation; in the modern lighting it fades into what it lies
  on over a quarter unit.

The depth offset (+0xd0) brings a quad that much nearer along the view.

An EQG model's emitters started by an animation (`.prt` trigger 1; docs/formats/particles.md) start each time it
starts or loops on the actor, after the entry's delay, and emit for about one play (at most 1.5 s): run dust, swings,
casts.

#### Particles: actors out of view

Hailstone (not in the original): an actor none of whose particles could show emits none
(`app::ActorEmitters::Actor::in_view`, `display.particle_offscreen_hold`).

- **Test**: its model's bounds, widened by 30 units for drifting particles (a guess: no effect's reach was measured),
  against last frame's view. In the classic lighting, past 500 units along the view is out too.
- **Out of view**, its emitters run but emit nothing (no burst on return), are not placed and start no animation
  entries. What they emitted already ages and fades as before.
- An emitter made out of view keeps its initial burst for when the actor first comes into view; after zoning every
  actor counts as in view until the first frame. Turning towards it, its effects fill in over their particles'
  lifetime.

`display.particle_offscreen_hold = 0` makes every actor emit wherever it is, as the original.

The Actor Particle Density setting changes running emitters' counts in place, keeping their particles. Off stops them
until turned on again, when they are made afresh.

#### Particles: the floor

Hailstone (not in the original: its particle step has no floor test): a particle of an actor emitter or a WLD cloud
whose definition falls (`gravity > 0`) vanishes when its drawn lower edge passes the floor below its point, instead of
sinking through it (`game::ParticleSystem`, `app::ActorEmitters::floor_at`). Spell particles, and anything without a
floor, keep falling as before. Only a particle moving down is stopped: one born below the floor keeps falling, and
one rising through it is not stopped. The floor is the zone collision's `floor_below`, which ignores passable and transparent
triangles (water, glass, effects); lifts and boats are not part of it. A particle keeps the floor it was born over,
unless its emitter follows its attachment and then it follows the floor of the moment. The floor is asked at most once
per visible emitter with falling particles each frame, on the main thread, and the answer is cached per attachment
until its point moves more than a unit across or half a unit up or down.

#### Particles: spell stages and range

A spell's stages play for every caster, players and NPCs alike: the cast stage on OP_BeginCast, the impact stage when
OP_Action 231 lands the spell.

Stock EQEmu sends the landing only to players within `Range:SpellMessages` (75 units) of the struck spawn, but the
begin cast within `Range:BeginCast` (200). Between the two, a bystander sees the cast stage and no impact, as on the
original client. A server owner raises that rule to show the impact further away.

#### Particles: effects the server plays

The server can play an effect by its spellsnew.eff number on a spawn (OP_SpellEffect, OP_AddNimbusEffect;
`game/spell_effect_timers.h`). A nimbus (an item's or buff's aura of orbs or flames) is one.

- Its emitters ask for a forced 5,000 s: it stays until OP_RemoveNimbusEffect, the zone changes or its spawn leaves.
- A spawn that leaves (despawns, or its id comes back as another spawn in the same frame) takes its spell, effect and
  nimbus emitters and its timed entries with it, so none stays frozen or moves to the new spawn (docs/unknowns.md).
- An effect arriving before its spawn's model has loaded sits at the spawn's place until the model is drawn.
- EQEmu sends a nimbus only to those in the zone when it is cast: a player zoning in later does not see it, on the
  original client either.
- A timed entry's elapsed time stops at 2^32 − 1 ms and the entry is dropped (a deliberate change: the original's
  32-bit sum wraps, so an entry whose last stage starts near 2^32 stays for good).

#### Particles: breath in the cold

Hailstone's own (the original has nothing like it; `game/breath.h`, `ActorEmitters::start_breath`). While snow falls
(the weather look's precipitation mostly snow) or lies on the ground (the look's lying snow at half or more), and in
the cold zones in any weather, spawns near the camera breathe out a puff of mist from their mouth spell point
(SPELLPOINT_MOUTH).

- The cold zones (`game::kColdZones`), by the short name OP_NewZone gives, so the zones a server adds past the RoF2
  table count too: everfrost, permafrost, crystal, iceclad, eastwastes, greatdivide, westwastes, cobaltscar, kael,
  frozenshadow, velketor, icefall, valdeholm and frostcrypt, and Torment of Velious's eastwastestwo, greatdividetwo,
  kaeltwo, frozenshadowtwo, velketortwo, crystaltwoa and crystaltwob.

- The puff is the actor file's own cold mist, ActorEmittersNew.edd `cool_ice10` (else `cool_ice02`: the mist an ice
  blade such as IT12316 gives off), copied and made into a 0.45 s burst. It blows out along the point's axis, rises a
  little, spreads and fades over 1.6 s, and stays in the air where it was breathed out. Without either record in the
  file there is no breath; nothing is shipped.
- The nearest 16 within 80 units breathe, each with a rhythm of its own: each breath lasts anywhere from 3 to 5 s,
  or 2.5 to 3.5 s while the spawn moves at 20 units a second or more, so none comes sooner than 2.5 s after the
  last. Each breath has a strength
  of its own, 0.55 to 1.35 and most near the middle, that scales its puff's opacity and particle count: now and then a
  faint one or a deep one. A rhythm starts part way through a breath (by the spawn's id), so a crowd does not breathe
  in step.
- The puff starts at the mouth point, except on the classic human models: SPOffsets.ini lowers most human-sized
  races' mouths (ERM -0.5, HIM -0.4, BAM -1) but has no [HUM] or [HUF], which leaves theirs at the head point's
  height, too high for breath. Breath starts 0.45 (HUM) and 0.4 (HUF) lower on those, unless the ini sets their
  ZOffset (`game::breath_mouth_drop`). Spell effects keep the point as it is. The Luclin models' mouths (on HEHEAD)
  need nothing.
- Humanoids (players too), giants, animals, monsters and dragons breathe (body types 1, 2, 4, 9, 10, 20, 21, 23, 26,
  29 and 30); undead, constructs, elementals, summoned pets, plants and objects do not. Corpses, a spawn lying down
  as in feign death (stand state 115, so a feigned death does not give itself away), a mouth under water,
  a model without a mouth point and the player's own body in first person do not either.
- The puffs are made at the actor particle density and opacity (none at density 0), keep a room of their own
  (`ActorEmitters::kMaxPuffs`, 48) apart from the server's effects, and go with their spawn.
- `display.breath` (Options, Breath in the Cold) turns it off. The model viewer's `--breath` makes its models breathe
  as in the cold.

#### Particles: procs get a cast stage

Hailstone's own: a spell landing with no OP_BeginCast before it gets the cast stage at its source on its first
OP_Action, so an item, weapon or augment proc looks like a cast. Stock EQEmu sends no OP_BeginCast for those
(`Mob::TryWeaponProc`); the original plays only the impact for them.

- An OP_Action counts as a cast's landing for 3 s after its OP_BeginCast's cast time.
- A bard song's pulses get no cast stage.
- The source plays the spell's casting animation, or without one the heal or nuke cast (docs/mechanics.md, option
  `cast_animation_fallback`).
- In the modern lighting a proc with an M2 missile look throws its projectile at the landing.

Checked: `EQPlayer::TriggerSpellEffect`.

#### Particles: spell density by caster

Hailstone's own (the original has one spell density and an "On For" filter, SpellParticleCastFilter, which this
client does not read): the Options window's Particles section has three Off / Low / Medium / High choices, scaling
spell particle density for stages played from then on (`display.spell_particles_self`, `_players`, `_npcs`; High when
unset).

Yours are those you cast or that land on you; others go by the caster's kind (pets and mercenaries included), or the
struck spawn's when the caster is unknown.

#### Shared graphics settings

Under Options > Graphics & Display > Advanced rendering, choose **New Models** or **Old Models** for players and
elementals independently. **New Models** lets you choose by race and sex. Switching to **Old Models** keeps those
choices for later. Gamepad puts these choices under Models and the lighting and opacity settings under Display.
Multi-pass lighting, model choices and spell and actor particle opacity apply to all characters after a restart.
Opacity ranges from 0 to 100 percent and is independent of the particle density sets below.

#### Particles: particle sets

Hailstone's own (the original has one value for each setting): the six particle settings (spell, environment and actor
density, and the three spell densities by caster) can differ by the player's grouping, so a raid can run with fewer
particles than a group (`game/particle_sets.h`).

- **The sets.** Solo is the normal settings (`display.spell_particle_density` and the rest). The Group and Raid sets
  hold an entry per setting, `display.group.<setting>` and `display.raid.<setting>`, a choice 0..3 (Off, Low, Medium,
  High). A setting with no entry ("Same as solo") follows the solo value, so a player who sets no entries sees no
  change.
- **Which set is in use.** In a raid, the Raid set; else in a group (a mercenary counts), the Group set; else Solo. The
  client checks each frame in the world and applies a set only when it changes (logged as `particles: the raid set`);
  out of the world it is Solo. Densities scale what is emitted from then on, so a group that disbands just before
  joining a raid passes through Solo harmlessly.
- **Editing.** Modern's Options window (Graphics, Advanced rendering, Particles) shows a Solo, Group and Raid choice
  per setting, with the set in use marked. The Gamepad pack's Display page has a "Particle set to edit" row, opening on
  the set in use, above the six rows it governs. A change to the set in use applies at once.
- **`/particledensity`** changes the environment density of the set in use, so in a raid it leaves the solo value.
- **For UI packs** (`hs.Option` / `hs.SetOption`): the plain names (`spell_particle_density`, ...) are the solo
  choices 0..3; `group.<setting>` and `raid.<setting>` are 0 for "Same as solo" (the key removed) and 1..4 for Off ..
  High; `particle_set` (read only) is the set in use, 0 Solo, 1 Group, 2 Raid.
- Like the other `display.*` keys, the sets are the character's own once it enters the world
  ([layout.md](layout.md#a-characters-settings)).

#### Particles: crowded spell effects

Hailstone's own: when spell effects cover much of the screen at once, as in a raid, they are thinned so the screen
does not turn white or black (`display.spell_crowd_limit`, on by default). Each effect is one caster and one spell;
its fill is the share of the screen its particles' quads cover, clipped to the screen. Up to 150 screens' worth
nothing is cut. Between 150 and 300 the effects other than yours and your pets' are held to a falling budget,
down to 40 screens at 300 and beyond. Spells you or your pets cast stay whole, and the other effects get at least
a quarter of the budget. A pet is yours by its owner id, or, for a temporary pet whose server sends none, by its
name beginning with ``<your name>`s_``; other players' pets and mercenaries are not yours. The largest effects lose
the most: particles are dropped by a fixed rank and the edge fades. Shares move gradually over time. The option
works in both lighting modes and with Vulkan, Direct3D 12, OpenGL and the browser renderer; a renderer module that
builds its own quads (no `kDrawsParticles`, such as Metal) does not apply it.

## Radial flora

The EQG heightmap zones' grass, flowers and ferns (`assets/flora.h`, placed at load as docs/formats/eqg.md says) are
drawn by `render::FloraRenderer` while ShowGrass is on (/showgrass, the Options window's Radial Flora): the plants
within `kFloraReach` (400 units) of the camera. Each is one quad or two crossed ones (instanced, built in
`shaders/flora.vert`), cut out at half alpha, its top swaying by its definition's sway.

- **Modern lighting**, as the zone around them, shadows included.
- **Classic lighting**: the scene's ambient and half its sun.

Direct3D 12 draws the same plants with the same shaders ("Direct3D 12" above). With no motion target there, the
plants give the temporal resolve no motion of their own.

They take the terrain's colour with `*INHERITVERTEXCOLOR`, write depth in the scene's opaque part, shrink into the
ground over the reach's last fifth, and cast no shadows. With inline recording (in the viewer, on Metal, or on
Vulkan without `display.parallel_record`), the work is timed as frame sections. Vulkan and Metal time grass tiles, grass plants,
grass upload and grass draw. Direct3D 12 and OpenGL time grass tiles and grass plants. Their renderer modules handle
upload and drawing. With `display.parallel_record` the client records Vulkan grass on a worker and adds no grass
sections.

**Bending** (Hailstone's own): a plant's top bends out and down from the feet of spawns in it, more the nearer: the
eight spawns nearest the camera within 150 units, each round itself by 0.7 of its size, 3 to 12 units. A spawn more
than 10 units above or below a plant does not bend it.

#### Radial flora: distance and density

These are Hailstone's, on the Options window's sliders and in the gamepad pack, in four groups: **Grass - All**, with the
Grass Preset at its top, **Grass - Close**, **Grass - Far** and **Grass - Above** (the camera zoomed out over the player).
Close and Far name their sliders alike and in the same order. Here Close Grass Density is the Grass Density under Grass -
Close, Far Start Distance the Start Distance under Grass - Far, and so on.

- **Flora Distance** (`display.flora_distance`), the reach of the pictured plants, from the camera: 400 to 2,400 units, 400 by default. The lawn has its own, Far End Distance. Past 400 units a
  share of plants is kept by the square of the distance (`render::flora_keep`: a quarter at 800, a ninth at 1,200),
  the same ones each frame, so the far ring costs about what the near circle does.
- **Close Grass Density** (`display.grass_density`) and **Far Grass Density** (`display.grass_density_far`): 25 to 300 %
  and 0 to 300 %, 114 and 87 by default. They scale the tufts the lawn's three levels give a patch (`render::LawnDensity`, `lawn_lod_blades`;
  at least one, but none at 0 %): the first the 49 that stand within Close Grass Distance, the second the 16 and 9 it thins to further
  out. The far levels never hold more than the first, so the lawn only thins with distance, as gradually at any two
  densities. Blades keep their width near the player: less is sparser and cheaper, more thicker and dearer. Further out
  they widen as fewer stand, by the distance alone (`lawn_widening`: 1.75 times at the 16, 2.3 at the 9), so a low far
  density is sparser and not coarser. At 0 % the lawn ends at Far Start Distance, and the squares past that are not drawn. Other plants are not changed.
- **Close Grass Distance** (`display.grass_full_distance`): 40 to 200 units, 40 by default. The lawn stands whole that far
  from the player.
- **Far Start Distance** (`display.grass_far_start`): 50 to 600 units, 90 by default and at least 10 past the full
  distance. Where the lawn has thinned to the first far level; it reaches the second at 2.8 times as far
  (`FloraSelection::past`; "the lawn's distance levels").
- **Far End Distance** (`display.grass_far_end`): 50 to 2,400 units, 647 by default,
  and 400 where the graphics tier is Low or Medium (`render/graphics_tier.cpp`). Where the lawn stops, from the player, shrinking away by Fade Out Amount and Length.
- **Close Grass Length** (`display.grass_length`) and **Far Grass Length** (`display.grass_length_far`): 25 to 200 % of
  the height the zone's rules give the lawn, 109 and 147 by default. The first holds to Close Grass Distance, the second from Far
  Start Distance, evenly between (`render::lawn_length`). Moss Grass Height comes on top.

The numbers behind those (`app::kGrassFineFields`, `render::LawnTuning`), for testing. All act at once:

- **Wide Squares** (`display.grass_wide_squares`, off) and **Wide Squares Start** (`display.grass_wide_start`, 50 to
  1,100 units, 280): whether and where the far lawn draws fewer, wider squares (`lawn_patch_fade`, `lawn_patch_side`). Past 1,200 units it does either way.
- **Flat Blades** (`display.grass_far_plain`, off) and **Flat Blades Distance** (`display.grass_plain_distance`, 60 to
  1,700 units, 497): whether and by where the lawn thins to its last level, single
  flat triangles.
- **Blade Width** (`display.grass_blade_width`, 25 to 300 %) and **Blade Widening** (`display.grass_far_widening`, 0 to
  200 % of `lawn_widening`'s, 101).
- **Slope Start Angle** (`display.grass_slope_start`, 0 to 80 degrees, 45): where Slope Thickness and Slope Lean begin.
- **Slope Fade Length** (`display.grass_slope_fade_length`, 0 to 500 units, 120), past Slope Fade Distance.
- **Fill Size** (`display.grass_fill_size`, 25 to 400 % of 1.5 times the zoom) and **Fill Full Zoom**
  (`display.grass_fill_zoom`, 1 to 60 units, 16).

**Grass Preset** (display option `grass_tweaks`; `app/grass_tweaks.h`) sets the grass sliders together, all but Flora
Distance. It shows the first preset they match, or Custom. A preset chosen over custom sliders keeps those in
`display.grass_custom`, and choosing Custom brings them back.
Default is what a slider that is not saved has, and choosing it takes the saved ones away rather than saving its numbers
(`app::follow_default_grass`). So a later version's Default reaches everyone on it, and the sliders a Custom player never
moved. Saved numbers that are all Default's count as Default. Low and Medium save their own densities, full distance,
far end, slope limit, slope thickness and fill (`render::complete_tier_grass` adds the later ones for a computer found
before they existed).

Flora Distance was the lawn's reach too before Far End Distance. A character's saved one beyond Default's far end, up to
2,400 units, becomes its Far End Distance, once (`app::keep_grass_reach`; `display.grass_reach_kept` marks it done).

| | Default | Old |
|---|---|---|
| Close Grass Density | 114 % | 100 % |
| Far Grass Density | 87 % | 100 % |
| Close Grass Distance | 40 | 40 |
| Far Start Distance | 90 | 90 |
| Far End Distance | 647 | 400 |
| Wide Squares, Flat Blades | off, off | on, on |
| Flat Blades Distance | 497 | 250 |
| Blade Widening | 101 % | 100 % |
| Slope Start Angle | 45 degrees | 20 degrees |
| the other finer ones | as listed above | the same |
| Close Grass Length, Far Grass Length | 109 %, 147 % | 100 %, 100 % |
| Slope Limit | 70 degrees | 45 degrees |
| Slope Thickness | 1,000 % | 0 % |
| Slope Fade Distance | 106 | 130 |
| Slope Lean | -69 % | 0 % |
| Fill Amount | 74 % | 0 % |
| Fill Start Angle | 22 degrees | 45 degrees |
| Face Camera | 100 % | 0 % |
| Moss Grass Height | 100 % | 100 % |
| Fade Out Amount, Length | 100 %, 0 % | 100 %, 20 % |

Old is as much grass as there was before the sliders, not the old picture: the blended colours, the filled gaps, the
whole edges at walls and the thinning from the player stay. The presets differ in Slope Limit, so a change between them
needs Apply for that part. Low and Medium computers are given a Close Grass Distance of 40
and Old's Slope Limit, Slope Thickness and Fill Amount ("Detected settings"), and so do those whose tier was found before that was part of it.

Blades are made in the vertex shader: memory is the same at any density; GPU time roughly doubles from 100 to 300 %.

Tiles fill nearest first, so when a frame reaches `FloraRenderer::kMaxPlants` (262,144) far plants are left out. A
plant is 40 bytes to the GPU a frame.

## Zone flora

Native Hailstone tiles supply PNG colour maps. Stock S3D and EQG zones keep their original
grass tint, edge profile and terrain sampling. To compare two Linux Vulkan
builds on the same GPU, set `EQ_GAME_DIR` and run
`tools/check_stock_flora.sh <baseline-build> <candidate-build>`. It compares lossless screenshots and
positive plant counts in Qeynos Hills and Blightfire Moors at frame 900 with the same clock and camera.
It uses temporary settings and deletes the captures afterwards.

Hailstone's own: classic zones get grass without changing their files (`assets/zone_flora.h`, `display.zone_flora`).
The plants join `Zone::flora` with the EQG zones' radial flora (/showgrass hides them, Flora Distance sets their
reach): a lawn the client builds itself, no game asset, with donor EQG archives' plants scattered over it.

#### Zone flora: rules files

A zone takes `flora/<zone>.txt` from the install folder (shipped) when there is one, else `flora/default.txt` when the
server calls it outdoor (OP_NewZone's time type 1, 2 or 5; PEQ marks some dungeons so, which the cover test below
keeps bare). Lines are read in order; the first matching ground line wins.

- `donor <archive>`: an EQG archive in the player's game folder whose `RadialFloraDefs.rfd` and textures give the
  scattered plants' shapes and pictures. Donor lines add up. Nothing is shipped: a kind whose donor (or picture) is
  missing is left out. The lawn needs none.
- `ground <glob> <density> [+green|+greenish] [lawn] [<kind>[:<weight>]...]`: on ground textures the glob matches,
  the lawn if the line says `lawn`, and `<density>` plants per 100 square units of the kinds by weight (the first
  donor's definition that has it, or one donor's as `<archive stem>/<name>`). Density 0 and no lawn keeps a texture
  bare.
- `+green`: classic ground textures blend grass into cliff, sand or path in one picture, so this keeps a plant only
  where the texel under it is clearly green (`is_green_texel`: not water's teal, mud's olive or near-black).
  `+greenish` also takes dry and dark grass, for textures named as grass.
- `+dark`: with either, takes darker green too (down to `kDarkGreen`, 8 of 255, from 32 and 24). For one zone's ground
  known to be grass: nearly black stone elsewhere can be a shade green.
- `+map`: also grows wherever the zone's own ground map lays moss or grass, whatever the colour there. Four EQG zones
  have such a map (`e_TexturePalette0` of the `C1DTP` ground shaders: Dranik, the Bloodfields, the Causeway and the
  Wall of Slaughter): an 8-bit picture over the ground's colour picture, whose pixels number the detail pictures
  (`e_TextureDetail0` to `9`). The loader keeps where the numbered picture's name says moss or grass
  (`Material::grass_map`). Without a map it is `+green`. `flora/default.txt` asks for it, so all four zones
  grow by their maps. Moss is told from grass there (the Wall of Slaughter's map lays grass, the others' moss), and
  **Moss Grass Height** (`display.grass_moss_height`, 60 %) is how tall the lawn stands on it (`FloraInstance::moss`),
  evened out over three squares as the colour is.
  A speck of rock in the grass, of up to eight texels (`fill_rock_specks`; some 12 units each in Dranik), grows it too,
  in the colour of the grass round it: it would leave a hole and thin the lawn about it. Paths, pits and larger rocks
  stay bare.
- `max_slope` (degrees; the Slope Limit option above 45 takes its place); `scale <min> <max>` (scattered plants' sizes); `lawn_height <min> <max>` (lawn blades, 1.8
  to 3 units by default; the grasslands' grow 2.4 to 4).
- `fireflies <swarms> [<rrggbb>]`, `wisps <swarms> [<rrggbb>]`: what gathers over the grass at night ("Fireflies and
  wisps"): how many swarms on 128 x 128 units of grass, on average (0 to 16, 0 by default), and their colour. The last
  line of each counts, so a zone's own goes after its include.
- `include <name>`: another file's lines in place. A zone file puts its `ground` exceptions first, then `include default`;
  East Commonlands adds desert plants from `commonlands.eqg` on its sand that way. Includes nest four deep at most,
  and one file's reading takes 64 at most, nested ones counted.

The shared files go in this order:

1. Turn down built and wet surfaces by name (`bare.txt`: roofs, walls, cobbles, tiles, bridges, hedges, ship decks,
   water, lava).
2. Take grass-named textures with `+greenish +whole`.
3. Turn down floors, rock, stone and cliffs (`stone.txt`; after the grass lines, so a grass and rock blend still grows
   on its grass).
4. Take anything else with `+green`. A `+green` texture with next to no green texels (`kMinGreenShare`) grows nothing.

#### Zone flora: families

Most zones take the lawn alone (`default.txt`). A zone whose climate has plants of its own includes a family file:
the same lines, plus donor kinds scattered sparsely over the lawn (about 0.4 to 1 plant per 100 square units).

| Family | Zones | Added, from |
|---|---|---|
| `forest` | the Faydarks, Kithicor, Nektulos, the Rathe Mountains, Misty Thicket, the Qeynos Hills, Jaggedpine, Toxxulia, Butcherblock, the Wakening Land, the Wakening's woods | ferns and small pines, `oldkithicor.eqg` |
| `swamp` | Innothule, the Swamp of No Hope | ferns, `innothuleb.eqg`; cattails and swamp grass, `moors.eqg` |
| `leafwoods` | the Feerrott | leafy bushes and ferns, `feerrott2.eqg` |
| `jungle` | the Emerald Jungle, Trakanon's Teeth, Firiona Vie, Stonebrunt, the Burning Woods | jungle ferns, `arcstone.eqg`; bushes, `feerrott2.eqg` |
| `plains` | the Karanas, the Commonlands, Lake Rathetear | flowering grass and wheat, `moors.eqg` |
| `kunark` | the Field of Bone, the Overthere, the Frontier Mountains, the Dreadlands, Lake of Ill Omen | flowers and shrubs, `oldfieldofboneb.eqg` |
| `luclin` | the Twilight Sea, the Grimling Forest, Tenebrous, Shadeweaver's, Hollowshade, Dawnshroud, the Maiden's Eye, Shar Vahl, Katta Castellum, Sanctus Seru | shrubs, plants and shade grass, `mistythicket.eqg` |
| `growth` | the Plane of Growth | tall flowering grass and ferns, `arcstone.eqg`; flowering grass, `moors.eqg` |

#### Zone flora: the lawn's patches

The lawn is an even carpet. The ground is cut into world-aligned squares of `kLawnCell` (3.2 units, 40 to a tile).
Each square whose centre lies over lawn-growing ground holds one patch of blades at the ground's height and slope
there.

- A square that `+green` turns down grows grass too where the same ground's grass stands on three of its four sides and
  three of its four corners, in their mean colour (`fill_lone_squares`; not on a ground map): a few specks of earth in a
  grass texture leave no hole one or two squares wide. A path a single square wide loses its last square at most.
- `+whole` (the rules for textures named grass): where at least 85 % of the texture passes the colour test
  (`kWholeGreenShare`), the lawn grows all over it, its odd brown specks too. Not where the name says other ground is
  blended in (`names_other_ground`: dirt, rock, stone, sand, path, road, dead); those, and the less green ones, keep the
  test square by square. Of the 152 grass-named ground textures the zones use, about half are nearly all green already;
  over the rest a rule by name alone would bury painted dirt and rock (`deadgrass`, `overgrass01a`, `pgrass`).
- `+green` goes by the majority of five texels round the centre (no speckle); each square goes to exactly one ground
  triangle.
- A patch takes the mean colour, in linear light, of the grass texels on a 5 x 5 grid of spots three squares apart
  round its centre (`grass_colour`), evened out again with the patches within three squares (`blend_lawn_colours`).
  With its centre's texel alone, one odd texel several squares wide stood out as a block: on Dranik's ground maps
  neighbours differed by up to 99 of 255 as drawn, and by at most 9 blended. In a native world a patch takes the ground
  colour at its centre instead, on native tiles blended from the four nearest texels, clamping at the tile edge
  (`lawn_tint`). Its height wanders slowly over the zone between
  `lawn_height`'s two values (value noise on a 48-unit lattice, `assets::lawn_height_noise`).
- Beside bare ground (a path, a texture `+green` turns down) stock grass tapers over three squares.
  The outer row has 55% height and keeps 25% to 85% of its blades. Native grass tapers over five squares.
  The outer row has 22% height and keeps 4% to 46% of its blades. Smooth noise varies how quickly the grass
  thickens along the verge (`lawn_edge_factor`, `lawn_edge_cover`). Sparse native patches widen less at a distance.
  The squares are counted along the slope.
- Only open ground of another kind does this, in stock zones and native worlds: some within a step or two of the lawn's height there, not steeper than 80
  degrees, nothing over it. Against a wall, a platform or an object, and where the ground ends, the lawn stands whole.
- A patch with fewer than three of its eight neighbours grown (a lone tuft) is dropped.
- A square under the terrain stays bare only if a spot moved off its centre by smooth noise, up to three squares
  (`lawn_cover_offset`), is under it too: grass reaches in unevenly, and open ground beside a ramp keeps its own. So the
  bare ground under a platform does not trace its outline. On a slope the terrain has to lie further over that spot,
  so the next rise of steep, uneven ground does not count as a roof.

#### Zone flora: the lawn on slopes

`render::LawnLook`, its parts Hailstone's own:

- **Lean.** Blades lean with the slope (`lawn_slope_angle` in `shaders/lawn_shape.glsl`): upright up to Slope Start
  Angle (45 degrees by default, 20 in these examples). Over 0 % they lean uphill, and the steeper the ground, the closer
  they lie to it. At a Slope Lean of 100 % a blade
  goes as much of the way from upright to lying along the ground as the ground has gone from 20 degrees to 90: 9
  degrees on a slope of 30, 16 on 45 and 14 on 70, which leaves 51, 29 and 6 degrees between blade and ground. 300 %
  lies along anything over 43 degrees. Under 0 % they turn downhill by that share of 90 degrees instead, at most 50
  degrees past square to the ground: at the default -69 %, 21 degrees on a slope of 60 and 35 on 70. The root stays upright.
  A blade that leans uphill and would bend into the ground lies on it (`lawn_slope_rest`). Upright blades on a steep
  slope show an eye over it only their tips and the ground between them.
- **Thickness.** A square seen from above holds more ground the steeper it is. A steep patch is drawn up to seven times
  more, each layer with blades of its own (`lawn_slope_layers`, bits 8 to 10 of `FloraPlant::flags`). They
  start at Slope Start Angle and grow with the ground's area, so a hillside shows no line where it gets steeper: with the
  default 1,000 % from 45 degrees, 1.4 layers at 50, 5.9 at 60 and all seven from 62; with 145 % from 20 degrees, 0.1 at
  30, 0.5 at 45 and 1.4 at 60. Until 2026-12-27 they started at 45 and
  were whole by 50, which showed. A layer takes a whole draw of its patch however few of its blades stand, so slopes of
  20 to 45 degrees cost more with a start of 20. They multiply what the grass densities grow there. They shrink away over the 120 units past **Slope Fade Distance**
  (`display.grass_slope_fade`, 106 units from the player; `lawn_layer_fade`), whatever Close Grass Distance is. Beside a path these layers fray a quarter as much as the first.
- **Facing.** On any ground a blade turns about its own length, as far as Face Camera says (all the way by default), to show the camera its flat side
  (`lawn_face_turn`), so fewer stand edge-on; its root and tip stay put and its light stays that of the blade as it
  grew. Not from right above, nor in the classic lighting. It does not help an eye looking along a blade: the lean and the next do.
- **Filling in.** From above, blades leave the ground between them bare. As the camera zooms out, patches round the player
  are drawn again with new blades, by Fill Amount up to seven times (`lawn_fill_layers`, bit 11 of `FloraPlant::flags`): none in first
  person, then in a circle that widens to 1.5 times the zoom and thins over its outer half, all of it from 16 units out.
  It also goes by how far the camera looks down (`lawn_fill_view`): none to
  **Fill Start Angle** (`display.grass_fill_angle`, 22 degrees), all of it at 85.
  They splay any way, flat side up, and grow out of the ground one after another (`lawn_fill_growth`), so nothing that
  stood there moves. The zoom is the one asked for, so a wall behind the player does not change the grass
  (`ClientApp::flora_zoom`). Until 2026-12-26 it went by how steeply the camera looked down on each blade.

#### Zone flora: the lawn's blades

The vertex shader (`shaders/lawn.vert`) builds each nearby tuft from five triangles. Three form a curved,
slightly twisted central blade. The other two form shorter shoots that fan out at different angles from roots
just beside it. This keeps the tufts visible even at 25% density. They sway with the scene's wind
(`SceneLighting::wind`) and bend away from spawns. Their roots follow the patch's slope.
In native worlds modern lighting uses the ground's red-to-green ratio to bring out straw tones over drier soil.
Blade height and shade vary in swaths fixed to the roots, so they stay in place as the wind blows.

`shaders/lawn.frag` gives the blades the ground's hue within a brightness band. Modern lighting picks out a central
rib and lights the two sides of the fold differently. The rib and fold fade as the blade narrows on screen.
Light comes through the blade against the sun. Blades cast no shadow.

The lawn and the pictured plants take the shadows of the lamps and fires that have one (Light shadows), so a character
by a campfire has its shadow on the grass as on the ground. The vertex shaders look the shadow up once a blade or
plant, half a unit over its root (`plant_shadowed_light` in `shaders/lighting.glsl`), only for a light that has a
shadow and reaches the plant. It fades out between 60 and 90 units from the camera, so no line shows where it ends.
Direct3D 12 builds the same shaders with the lookup (the lamp map at t4 space1 of the flora's views), and Metal
and OpenGL read it in the vertex shader too.

Only the isometric camera's cut throws blade pixels away, so the lawn has two pipelines (`render::lawn_needs_cut`):
without the cut its shader has no `discard`, and the card can hide blades behind blades before shading them. The
Direct3D 12 renderer keeps the one with the `discard`.

A tuft's five triangles have 11 different corners of 15. The tufts are drawn by an index list that names each corner
once (`render::lawn_tuft_corners`), so the vertex shader runs at most a quarter less often. The indices are the shader's
own corner numbers, so the picture is the same.

Direct3D 12 and Vulkan leave out the squares that walls, buildings and hills hide. Grass is drawn after everything else opaque, so a compute step first tests each square
against that same frame's depth (`shaders/lawn_cull.comp`, `render/lawn_cull.h`), and nothing appears late as the camera
moves:

- The depth is reduced to the farthest of each 8 x 8 pixels, and of each 8 x 8 of those. Multisampled, a pixel counts
  by its farthest sample.
- A square's box is the one the CPU tests against the view (`render::lawn_patch_bounds`). It is hidden when its nearest
  point is behind the farthest depth of every tile it touches. One round the camera, or over 512 pixels across, is
  always drawn.
- The squares left are packed into a buffer of their own, and each draw takes its count from the GPU.

The pictured plants of EQG zones are not tested. OpenGL and Metal draw every square, as does Vulkan where the
multisampled depth cannot give its farthest sample. The performance window's Rendering section counts the grass drawn,
hidden and off screen; the test's own time is "flora hidden test" in its GPU passes.

Tried and taken out again (2026-12-27): fewer, wider single triangles for the grass further from the player, with the
ground under them in the grass's colour. They saved little, and the change from one kind of grass to the other showed.
So were giving up hidden blades early in the vertex shader, working out the lamps' light once a square, shaded ground
under the blades and the Direct3D 12 pixel shader without its `discard`, which saved nothing that could be measured in
Dranik (2026-12-26, Direct3D 12). What sets the cost is Close Grass Distance and the grass densities.

#### Zone flora: the lawn's distance levels

No lawn change happens at a line as the camera moves (`render::kLawnLods`, `lawn_blades`).

- A patch's tufts come in a fixed low-discrepancy order, so any first few cover its square evenly. At 100% density
  all 49 stand within 40 units, thinning to 16 at 90 units and 9 at 250. The survivors widen to keep the cover.
  These distances, the steps below and the slopes' and filling layers' fade count from the player's
  feet (`FloraSelection::set_player`; from the camera outside the game): zooming out changes nothing round the player.
  Counting them from the camera less its zoom kept the grass whole round the camera too, and cost power even in first
  person, where the height of the eyes counted (taken out 2026-12-26).
- The shader reads the three blade counts one by one (`lawn_standing` in `shaders/lawn_shape.glsl`). Read together as
  `pc.counts.xyz` they left a bare circle round the player, as wide as Close Grass Distance, with Vulkan on Windows
  (RX 7900 XT, 2026-12-28): the frame dump had the right counts going in, and pixels as if the first were 0. Linux
  (RADV), Direct3D 12 and OpenGL drew the old form right. That it is the driver's fault is inferred, not proven.
- **Close Grass Distance** is the 40 and **Far Start Distance** the 90, and the 250 stretches with that. **Far End Distance** is how far the grass is drawn at all, not how thick.
- The patches are drawn in nine steps by distance (`render::kLawnSteps`: ends at 40, 52, 64, 76, 90, 130, 180 and
  250 units, and beyond). A step draws only the tufts that can stand at its near end (`lawn_step_blades`), so far less
  vertex work goes to tufts that have already shrunk away. Under classic lighting with Vulkan the shader does not have
  the camera for its distance, so each step draws all of its level's tufts.
- The draw and the shader use the same distance to the patch centre. Only the last tuft shrinks as the count
  falls between whole numbers. At each switch the surviving tufts stand at full height, subject to the usual
  thinning at a path or the edge of the view.
- From 90 to 250 units the shorter shoots shrink away. The central blade straightens, untwists and widens at the
  base until it matches the single triangle used beyond 250 units. Colour and light contrast soften with distance.
- By 400 units from the player every second patch each way has faded out, over 120 units, the kept patches widening to
  take their squares; by 800, every fourth (`lawn_patch_fade`, `lawn_patch_side`; Wide Squares Start). By 1,200 every
  fourth is all that is left whatever Wide Squares says, and between 1,200 and 1,400 the lawn fades to every eighth.
  A tile grown more than 1,200 units from the player discards the finer two sets of patches after measuring the edges,
  and the worker restores them as the player comes within 1,056 units. With Wide Squares off or starting late, where they
  are seen further out, those are up to 1,584 and 1,456 units (`FloraSelection::grow_tiles`).
- It shrinks into the ground over the last fifth of Far End Distance, as the other plants do at their reach (`render::flora_edge_fade`). **Fade Out
  Amount** (`display.grass_fade_amount`) is how much of the height goes, and **Fade Out Length**
  (`display.grass_fade_length`) how much of that distance it takes. At an amount of 0 everything stands whole to the
  edge, the tufts' layers on slopes past Slope Fade Distance too, and new grass pops up there.

The lawn costs about 0.4 ms a frame at the default reach (South Karana, a mid-range AMD card), measured with what is now
the Old preset. Default is dearer: it reaches further, with tufts and full squares all the way, and is much thicker on slopes.

#### Zone flora: where it grows

**Large zones.** A grower keeps at most `kMaxFloraPieces` (2 million) triangles or parts of them, and holds up to
`kLandFloraPieces` of those for the land past the edge. Smooth Ground can make more than that of a zone's grass
textures, so the pieces are then taken from the finest of its coarser levels that fits (`Zone::draw_terrain_levels`;
the log says the level). Every plant still stands on the full ground (level 0): on a coarser level it takes the height
and slope of the level 0 ground under it, no farther up or down than the level's measured error there. A plant that
finds no ground within that is dropped (counted at debug). Far ground may be drawn up to about a rendered pixel off
level 0 ("Far Smooth Ground is drawn coarser"). Where even the coarsest level is too large, every mesh gives its
share of triangles and the log warns: the grass is thinner all over rather than missing from part of the zone.

It grows on level ground (45 degrees by default) of a drawn, opaque or cut-out surface, not in or on water or lava.

- It does grow in a zone line's region (a zone line can be a box over a whole field).
- Not where the zone's own drawn terrain lies more than a quarter unit overhead (a ceiling, a roof, a bridge, path
  tiles laid over the grass). Outdoor zones' invisible collision ceiling and cloud layers do not count.

In a zone the server calls outdoor, terrain covers only within 20 units overhead (`assets::kOutdoorTerrainCover`): a
hut's roof keeps the ground bare, Kelethin's platforms do not.

Known cost: grass grows unseen inside hollow town walls over 20 units tall and under raised floors 20 to 40 units up.

A lawn square also tests terrain at its centre for a floor lower than its blades are tall (`lawn_max`), so a floor laid
a unit over the grass shows no blades through it.

#### Zone flora: objects keep it off

Doors, ground objects, placed real estate items (`WorldObjects::flora_cover`) and campfire spawns (race 567) keep grass
off the ground under them.

- An object covers a spot with its opaque surfaces 0.25 to 16 units over it (`assets::kObjectCoverClearance`,
  `kObjectCoverReach`): grass grows up to a boulder's base and under a tree's crown.
- A plant (`assets::is_plant`: cut-out leaves and a plant's name) covers nothing.
- A small, low fire (`assets::is_fire_object`; within 12 units of its middle and 16 tall) covers a disc over its whole
  footprint plus half a lawn square, so the middle of a ring of logs is bare too. A campfire spawn covers a disc of its
  size (3 to 10 units, plus the half square).
- A lawn square tests objects at its centre, not the spot off it.
- Tiles round a server object that came, went or moved grow again (`FloraRenderer::regrow`; a door swinging is not
  counted).

Each plant takes the colour of the ground texel it stands on (classic outdoor vertices carry none).

#### Zone flora: past the zone's edge

In the modern lighting the land round an outdoor zone (Horizon hills) grows the zone's flora too, out to 300 units
past the zone's terrain (`render::horizon_lawn_ground`: its ground there, not rock, sand or the sea), so the lawn does
not stop in a line at the zone's edge; the fog past it takes over.

During zone load, `assets::ZoneFloraTask` bins both surfaces in one pass on a worker thread. It starts when the zone
renderer's build says the land is final (`ZoneRenderOptions::land_ready`; with Direct3D 12 and OpenGL that is the
module's build, made on the main thread after the zone is prepared), runs beside the rest of it, and its result is put into the zone before the
load ends. Without worker threads the plants are made there, after the build has given its memory back. This keeps
rules, donor archives and terrain setup off the first frame. The extra ground extends only a zone that already grows
plants by Hailstone's rules. An EQG zone keeps its own flora.
Changing Horizon hills or lighting regrows just the tiles touching the land on the background thread.

#### Zone flora: growing tiles

The zone keeps the ground triangles that may grow plants, binned by 128-unit tile (`assets::ZoneFloraGrower`). The
renderer grows tiles as they come within reach, nearest first, on a background thread (`render::FloraGrowth`), and
lets go of those well past it. Behind the loading screen (while the zone settles) extra `flora helper` threads (half
the hardware threads less one, at most three; none on a PC with three or fewer) take tiles from the same queue. A
helper thread that cannot start is logged once and not tried again; the tiles grow on the threads that did start. During
play one low-priority `flora helper` takes tiles too while a large backlog catches up (24 tiles waiting or stale start
it, it stays until fewer than 9 remain), on a PC with eight or more hardware threads; otherwise only the growth
thread grows tiles. A tile keeps its old plants while it grows again; one whose growing fails is logged once and not
retried until the cover there changes or it leaves reach. Behind the loading screen the settle waits for the tiles
nearest the player (`kFloraCloseReach`, 256 units) as described under "Loading screen: settling behind it". Once the
first select runs, the log says `flora: nearby grass ready after S s (N close tiles)` and
`flora: all N tiles in reach grown after S s`, each once.

Plants are seeded per piece, so a tile grows the same plants every time and memory scales with the reach, not the
zone. Tiles grow in every direction so turning the camera can reveal them immediately. Before submitting a lawn
patch, the renderer tests its bounds against the view. The bounds allow for the ground slope, the spread of the
roots, the widest blades and their full bend in the wind or under a foot. Patches entirely outside the view use
no draw instances.

A grown tile whose lawn can draw nothing in view is skipped in one step on the CPU (`render::lawn_tile_bounds`); with
the performance window open, every patch is still tested so its off-screen counts stay complete.

A damaged mesh is bounded:

- A triangle with a non-finite vertex or one over 100,000 units out neither grows plants nor covers any.
- The ground is cut into at most 2 million pieces.
- The cover test holds at most 16 million cell references; a triangle over more than 1,024 of its 64-unit cells (at
  most 256 such) is tested at every point instead. A triangle past those bounds is no cover.
- A piece whose bounds touch more than 1,024 tiles grows nothing, and tiles hold at most 16 million piece references
  in all.

Plants are looks only: collision, line of sight, the navigation mesh and picking ignore them.

`tools/florascan GAME_DIR flora ZONE...` lists per zone the rules it takes and the plants on each ground texture: the
way to check a rules change over every zone. `--masks DIR` writes each texture with what `+green` turns down darkened;
`--sample N` writes some plants' feet for the viewer's `--pos`.

## Fireflies and wisps

Hailstone's own, in the modern lighting alone: on clear nights outdoors, fireflies and will-o-wisps gather in small groups
over the grass. They are looks only.

**Where** (`assets/night_swarms.h`). A zone's rules file says how many swarms its grass has ("Zone flora: rules files").
The ground is cut into squares, sized so that one swarm in every other square is the rules' number. A swarm's spot is
somewhere in the middle three fifths of its square (`kNightSwarmStray`), so swarms stand apart and not in clumps, and it
hangs over the plant nearest that spot, within 8 units. So a swarm is always over grass, never over a path's frayed edge
(`kNightSwarmCover`), and is in the same place at every visit. The shipped rules give a zone one kind or the other: wisps
alone in the swamps, Kithicor, Nektulos, Luclin and the Plane of Growth, fireflies elsewhere. The swarms are placed as a tile grows,
on the tile's growing thread. A zone with flora of its own (an EQG zone) takes the two lines of its rules file, or
`default.txt`'s, and nothing else from it; its tiles are placed as they first come near.

**When** (`render::night_life_strength`). From a little after sunset to a little before sunrise, not in rain or a storm,
over lying snow, with the camera under water or with the grass off. Each swarm also comes and goes over three to seven
minutes, about three fifths of the time there (`night_swarm_presence`).

**How they move** (`render/night_life.h`). Everything follows from the swarm's seed and the clock, and nothing is
simulated or kept.

- Fireflies: 10 to 24 a swarm within some 9 units, most among the tips of the blades. Each flashes on its own turn of 2.4
  to 5 seconds, dark for half of it. They show whole to 90 units from the player and are gone at 150, so
  zooming out or the isometric view leaves those round the character.
- Wisps: 3 to 6, larger and pale blue, a core in a faint halo, drifting together. They pulse and never go dark. Whole
  to 170 units, gone at 260.

**How they are drawn.** Each glow is a quad in the modern particle stream, the soft round dot of the air's motes
(`kParticleMoteBit`), additive and bright enough to bloom. There is no shader or pipeline of their own, so Vulkan, Metal, Direct3D 12 and
OpenGL draw the same ones. The blades hide them by depth. Their layer is apart from the zone's particles
(`app/night_life.h`), as a zone without torches has no renderer for those. A renderer module without
`rhi::kDrawsParticles` draws none. A glow is never drawn narrower than `kNightGlowPixels` (4), and is dimmed by as much as
it was widened: narrower, it would flicker between pixels.

**Their light** (`render::night_lights`). The four nearest swarms within 90 units of the player light the ground, the grass and the
characters faintly, 18 units round (a wisps' group 24), without shadows. Each is as strong as it is ahead of the
fifth, so none jumps as another takes its place. They take four of the scene's dynamic lights, and Dynamic Lights off at the
zone-in leaves them out.

**Fireflies and Wisps** (`display.night_life`, 0 to 200 %) scales both how many swarms there are and how many are in each,
so 200 % is some four times the glows; 0 none. Swarms are placed for 200 % as the grass grows, each with the amount it shows
from (`NightSwarm::from`), so moving the slider only adds swarms or takes them away, and those that stay keep their places.

The colours, sizes and times are choices, not yet judged in play. The standalone zone viewer draws none.

## Spell bolts and comets

In the modern lighting a bolt spell the server throws is drawn as a **bolt** of its element, in place of its missile's
model (`game/spell_projectiles.h`, `render/spell_fx_renderer.h`, `app/spell_bolts.h`). Which spells, by the spell
file: detrimental, instant direct damage (a current-HP effect below zero, no duration) of target type 1, the
magician's bolt line, which the server flies as a missile (Mob::TrySpellProjectile).

Other instant damage has no projectile, as in the original, unless an M2 texture pack gives the spell a missile look
([m2-models.md](m2-models.md) "Spell effects", the missile stage). Then a projectile is thrown for the look to fly on,
drawn only as the look: on one target (target types 5, 9, 10, 11) from the caster's hands, or falling out of the sky
when its name says so (comet, meteor, star, hail...); on an area round a target (type 8) as a rain, onto each target it
hits and two places round it. Heals, buffs, damage over time, lifetaps and point-blank areas have none.

#### Spell bolts: elements and looks

Its **element** is its resist type: fire, cold, magic, poison, disease, chromatic or prismatic, physical (earth),
corruption. A name with lightning, thunder, static, spark and the like is lightning, whatever the resist. Each element
has its own colours and motion.

It ends in a burst (a comet's with a shockwave), all additive light as fire is. Each projectile lights what it passes,
and its burst flashes (up to 6 lights).

An M2 texture pack can fly a spell look's missile model in a projectile's place ([m2-models.md](m2-models.md) "Spell
effects", the missile stage): that projectile is then not drawn, lit or sparked; its flight and timing are as above.

#### Spell bolts: timing

**The timing stays the server's.** The damage, the messages and the landing (OP_Action 231) come when the server sends
them.

- A bolt spell's bolt follows the server's missile (an item type 20 missile, `game/missiles.h`) as it flies, and
  bursts at its last observed position. If the missile disappears before its first position update, the bolt
  ends without a flash or a light. The spark clock starts at launch. Replacing a projectile's look also
  removes its sparks, including those emitted during the same frame.
- A projectile thrown for a missile look: the player's own cast is known from its start, with its target, so it
  leaves in time to arrive as the cast ends (160 units a second, 0.18 to 0.55 s; a fall takes 0.7 s), and waits at
  the target up to 0.7 s for the landing; an interrupted cast's does not leave. Another's cast names no target until
  it lands, so its projectile leaves then, and the spell's impact particles wait for it to arrive
  (`SpellEffectCue::delay`). A spell without a look gets none, and its impact plays at once.

Cast and impact particles still play. Viewer: `--spell-bolt ID` throws a spell's bolt or comet across the view every
2.5 s (`--lighting modern`), drawn as Hailstone's own.

## The target ring

The ring at the current target's feet (`render/target_ring_renderer.h`, `shaders/target_ring.frag`; rules in
`game/target_indicator.h`). Which ring shows, its colour and alpha (the default UI's TargetIndicator.ini section for
the target's con) and its radius (unless Max Size caps it, below) follow the original. How it is drawn and moves are
Hailstone's own (the original turns four UV-animated circles).

#### Target ring: drawing on the ground

The ring shares the world decals' depth snapshot (`VkContext::begin_depth_projectors`), taken after the zone
depth and opaque objects, before characters and spawn boxes. Direct3D 12 takes its own copy at the same place and
draws the ring with the same shaders ("Direct3D 12" above); there it goes after every solid draw, before anything
blended. With Metal the ground mostly paints the ring itself, without the snapshot ("Tile memory" above); the look is
one file for both (`shaders/ring_look.glsl`). A surface less than 60 degrees from level within
1 + 0.6 radii above or below the feet takes the ring, so it follows slopes and steps.

After opaque characters and spawn boxes, the ring tests its projected depth against the live depth buffer.
A character hides the ground beneath it even from directly overhead. Only **Target Ring Through Models** adds
a second draw with the opposite depth test for the hidden part. Modern lighting then refreshes the copies for
water and particles (`begin_translucent`). Grass and translucent surfaces draw over the ring.

Elsewhere the ring is level at the feet, shown where it lies in front of the scene (a target swimming or in the air,
the part reaching over a ledge). Behind the scene it shows only with **Target Ring Through Models**
(`display.target_ring_xray`, off by default), at a fifth of its strength.

#### Target ring: look and options

- **Band**: soft (half width 6 % of the radius, 0.15 to 0.5 units), with a wider halo. Its core goes past 1 by the
  **Glow** (`display.target_ring_glow`, 0 .. 100, default 50: up to 1.4 past, 0.7 by default) so the bloom finds it.
- **Dashes** on an inner track, about one per unit and a half of radius (12 to 48), turning slowly.
- **Chevron** outside the band where the target faces.
- **Target Ring Cues** (`display.target_ring_cues`, on by default): a second ring sweeps in from 1.6 radii over
  0.35 s when the target changes; while auto attack is on, the dashes turn about four times as fast and the band
  pulses at 1.25 Hz.
- The haze fades it with distance, as it does the spell bolts.

Options > Interface > Target Ring also sets each con's colour, Gray to Red, in the colour picker
(`display.target_ring_color.<Section>`, RRGGBB, the ini's section names; Default Colors erases them and the ini's
colours return). The free-target sections are not the player's to colour. **Opacity** is 25 .. 200 % of the section's
alpha (`display.target_ring_opacity`, at most opaque).

Options > Accessibility > Color Vision can use the active preset's con colors on the personal ring. The color
pickers still show and edit the player's own colors, which return when the option is off. Opacity and Glow still
apply. A separate pattern option marks the band by difficulty, even when the player keeps their own colors.
From Trivial to Deadly the marks are dots, short dashes, long dashes, alternating dots and dashes, a solid band,
a double band and eight pointed segments. They stay aligned with the facing chevron while the inner track turns.
Neither option affects raid assists or movement markers.

**Max Size** (`display.target_ring_max_size`, 4 .. 40 units, 0 off, the default) is a deliberate difference. It caps
the radius so a giant's or dragon's ring (AvatarHeight times the model's scale) does not fill the screen; band, dashes
and chevron follow the capped radius (`game::cap_ring_radius`). Off, the personal ring keeps the original radius.

#### Raid main assist rings

While **Show 3D Target Ring** is on, a steady cyan ring follows each distinct raid main assist target in view, even
when you have no target selected. If you select the same target, its con ring surrounds the cyan ring. The raid rings
share the ground projection, Max Size, Glow, and Through Models settings with the personal ring.

RoF2's marker uses the nearest cached group or raid assist target. Hailstone shows the distinct targets from the
three raid assist slots so the group assist or another raid assist cannot hide the target you are following. A slot
changes with the server's assist-target update and clears when the target leaves the zone, the assignment ends, or
you leave the raid or zone. The ring moves with that spawn while it remains the slot's target.

## Head tracking

Hailstone's own, look-only (`render/head_look.h`): a model whose head hangs from a neck (the Luclin player
models, the old-world ones, the EQG ones and most creatures) turns its neck and head toward whom it looks at. The original turns no heads; no game rule, packet or timer changes. Option `head_tracking` (**Head Tracking**,
Options' Animations section; `display.head_tracking`, default on). Off, every head eases back to its clip's own.

Who looks at whom is limited to what the client knows (`render::head_look_at`):

- The player looks at their target.
- The player's target, an NPC or a player character, looks at the player while it is not in combat, whatever its
  own target. In combat (aggressive, `Spawn::player_state` 0x4 / 0x8) it looks at its own target when the target's
  target is known (OP_TargetHoTT), else ahead. The server sends the target's target when the player targets a spawn
  and again whenever that spawn changes its own target (EQEmu's `Mob::SetTarget`, `EntityList::UpdateHoTT`), so in
  combat it is whom the target fights. A new target's comes a round trip after the target changes, and till then
  the client holds the last target's: it counts only once it came for the target selected now
  (`GameConnection::target_of_target_known`), so a new target in combat looks ahead meanwhile rather than toward the
  last target's target.
- The player's pet looks at its target (OP_PetHoTT).
- Nobody else follows anyone: the server does not say whom other spawns target. A dead spawn turns for nobody, and
  nobody turns for someone further than `head_look_limits::kRange` (150 units, eye to eye), except the player and
  their target while it fights them (aggressive, its own target the player): they look at each other however far
  apart (`render::head_look_unlimited`).
- **NPCs look at the player near them** (`render::HeadLookNear`, `render::head_near_at`; option `npc_looks`, **NPCs
  Look at You**, `display.npc_looks`, default on, only with Head Tracking on). An NPC that follows nobody else, is
  alive and is not aggressive looks at the player within `kNearRange` (15 units, eye to eye) and within the cone, with
  the same turn as a target's, and keeps looking while they stay within `kNearKeep` (18 units), so a player at the
  edge does not flick it. It does not look at other player characters: the search runs from the player's side (Cost,
  below).
- **In combat an NPC looks only at its target.** The player's target looks at its own target, the one it fights
  (a giant fighting the player looks down at them), else ahead; any other NPC in combat (`Spawn::player_state`
  0x4 / 0x8) looks ahead, since the server does not say whom it fights. Neither looks at the player near it.
- **Not at the invisible.** No NPC looks at a spawn the client knows is invisible or hidden, as the name plates mark
  it with "(Name)" (`HeadLookTargets::invisible`, `GameConnection::name_invisibility`: the spawn's HideMode, the
  player's own invisibility or Hide). The player still looks at their target.
- **Not through walls** (`render::head_look_in_sight`). Nobody looks at someone the world hides: a sight line from
  the looker's head as drawn to the other's (as the aim, above) against the zone, its placed objects
  and its doors (`ClientApp::world_line_of_sight`, as the name plates use). It is cast again every 0.1 s
  (`kSightEvery`), and at once for someone new; between casts the last answer holds. The second cast for someone
  new comes sooner by an amount that differs from spawn to spawn (`head_look_first_wait`), so a crowd that took up the
  player in one frame does not cast in step, and none is cast for someone outside the cone. Hidden, the head eases back
  ahead.

The turn:

- **Bones** (`render::find_head_look_bones`). The head is `<code>HEHEAD_TRACK` (the Luclin player models, and the
  creatures that share their names, the skeleton's), `<code>_HEHEAD_TRACK` (an underscore after the code: Terris
  Thule's TRT, DPM, EPF, HPM, KAR, OPF, OPM, TBF) or else `<code>HE_TRACK` (the old-world models), and its parent
  must be a neck bone (`NE*`: `NENECK` on every Luclin race, the froglok's second `NENECK02`; `NE`, `NE2`, `NE20` on
  the old-world rigs). Of the 212 models `chrdump` lists from the game folder (2026-12-25), 131 have `HE` under
  `NE*` and 21 `HEHEAD` under `NENECK*`. A head on the chest or the pelvis (a spider's, a fish's, some humanoid
  creatures') is its body's front and does not turn, nor does a model without the head bone.
  On an EQG model (no model code in its bone names) the head is `HEAD_HEAD`, `HEAD_HEAD01` (HYC, KNG, MKG) or `HEAD`
  (GBM, MBE, PGM), and its parent must start with `NECK` (`NECK_NECK`, `NECK_NECK01`, `NECK01`) or `HEAD_NECK`:
  the last of a `HEAD_NECK` chain on the chest, one to five bones long (19 models: BAT, BTN, FRD, FRY, MUR, TGO, TLN
  with one, the clavicles under it; CLV, RTN, SNK with two; DDM, GRN, LDR, WYR with three; DRG, DRL, MDR, SDR, SHD
  with five). Of the 320 EQG models `chrdump` builds from the game folder (2026-12-25), 215 turn. Those that do not
  have no head bone (76) or one on something else: on the pelvis or the root.
- **A neck chain** (`render::head_look_neck_chain`, `HeadLook::neck_chain`). On a `HEAD_NECK` chain the neck's 30 %
  is spread evenly over the chain's bones (a dragon's five take 6 % of the turn each), each about its own
  joint, base first, so a long neck curves rather than bending just behind the head. Every other rig has one neck
  bone (the froglok's second, `NENECK02`, alone).
  An M2 creature's bones (`CHEST_M2_<n>`) name nothing; its key bones give them instead
  (`assets::m2_head_look_bones`, `CharacterModel::key_neck` / `key_head`): the head is key bone 6 (the wowdev wiki's
  M2 key-bone list, checked against real files: at the front of the head, with the jaw's key bone 7 under it), the
  neck its parent. A head on the body does not turn, as on the WLD and EQG rigs: its parent a root, the root, lower
  spine or waist (key bones 26, 4, 5) or hanging from one of them or from a root. Of eight creatures checked (wolf, horse, raptor,
  kobold, Amani troll, dragon, spider, murloc), the spider's and the murloc's heads are on the body. An M2 bone's
  matrix moves vertices where they lie, so its joint is its pivot under that matrix, not the matrix's origin
  (near the feet): the turns are about the neck's and head's pivots (`CharacterModel::key_neck_at` / `key_head_at`,
  `HeadLook::neck_at` / `head_at`), and the aim starts at the head's.
- **Applied after the clips** (`render::apply_head_look`, from `pose_actor`), on the model-space bone matrices, so it
  adds to the clip's own head motion and goes into every pass that poses the actor (the draw, shadows, picking,
  held items, both renderers). The neck bone alone turns by 30 % of it about its joint, and the head with every bone
  under it by the rest about its own. The neck's other children, a Luclin model's clavicles, keep their place, so
  the shoulders do not turn; a jaw hung from the neck (`JA*`, the global6 wolf's) or an EQG `HEAD_*` bone there
  (HRS's `HEAD_PTAIL_TOP`, KNG's `HEAD_HAIR01`) turns with the head.
- **Aim.** From the head joint as the model stands (its P01, else O01, else its rest pose; `prepare_head_look`), placed
  as the model is, to the other's head as it was drawn last (its head joint as it stands, placed with its size and
  position as seen: `HeadLookTargets::head_at`, from the renderer), so a pet drawn small is looked at where its head
  is; to its eye (`head_look_eye`, ViewHeight above the feet) for one without a head bone; to a dead spawn's body lying on
  the ground instead (`kLyingEye`, 15 % of its ViewHeight above its feet), since a corpse's z stays the standing one's
  and its eye height would turn a look at it up rather than down. Not the rest pose: an EQG model's need not stand (AHF's lies on its side, sunk
  to its middle, until its clips stand it up), and a head placed by it aims steeply up.
- **Cone.** Yaw up to 55° either side of the body's front, pitch 40° up and 30° down. Once following, an aim keeps
  being followed until it is 70° round, so one at the edge does not flick in and out; beyond that the head eases back
  ahead.
- **Easing.** A critically damped spring of about 0.25 s per angle, no faster than 300° a second. Back ahead it stops
  at exactly zero, so the pose is the clip's own again.
- **Not turned:** in first person (the camera is the eyes) and over `/debug_anipack_play`'s clip. Actions (attacks,
  casting, socials) keep the turn: it adds to them, and a repeated attack would otherwise flick it in and out.

Cost:

- **The distance first, from the player's side** (`render::HeadLookNear`, `ClientApp::update_head_look`). Every 0.1 s
  (`kNearEvery`) one walk of the spawns compares their squared distance to the player and keeps the NPCs near them; the
  player's own invisibility, which reads their buffs, is asked once, and only when an NPC is near. Between walks the
  list holds, so an NPC may take up the player, or let go of them, up to 0.1 s late; one that turns aggressive or dies
  lets go at once. The time is the frame section "head look near NPCs", the sight lines' "head look line of sight".
- **Everybody else does nothing.** The player, their target and their pet are found by their ids. A spawn with nobody to
  look at and its head at rest (`head_look_idle`) is not stepped, nor its model looked into; one let go in mid-turn is
  stepped until its head is back ahead.
- **Per model, once** (`render::HeadLookRig`, `head_look_rig`): the neck and head bones, the bones that turn with the
  head and the head joint as the model stands, shared by the spawns that use it and freed with the last of them. It is
  kept by the model's serial, and made again when a pack reload changes the model's clips
  (`CharacterModel::clip_revision`) or `/debug_anipack` switches the packs, either of which can change the clip it stands
  in. The turned pose is not kept: the clip under it moves every frame.

The model viewer shows it with `--look-at-camera`: each model turns its head toward the camera within the cone.
The log gives each model's neck and head bones, and on its first and last frames how far round and up the camera is
and how far the head has turned (`look: HUM: neck 6 head 7 (HUMHEHEAD_TRACK), camera 11 deg round, -3 up; turned 11,
-3`). With `--heading` turning the row away from the camera, the models past 55° keep looking ahead.

In game, `/debug_model <code>` draws your own character as another model (an EQG one: `AHM`, `APX`), whose head then
follows your target, and `/debug_model <code> target` your target, which then looks at you; `/debug_animinfo` names
your target's model. A zone's `<zone>_chr.txt` lists the models it loads:
Plane of Knowledge's include 13 EQG models that turn, Crescent Reach's 7, Nektulos Forest's and the Feerrott's 6 to 8
(which of them spawn is the server's).

## Loading screen

As the classic client, the loading screen stays until what it shows is built. The zone, objects, doors, sky and flora
are built before the zone-in ends (`load_zone`); some things only as the world is first drawn:

- spawns' appearances, built on a worker thread, behind the loading screen with some of the frame's workers beside it
  (Vulkan and Metal, see Worker threads), and put up a few milliseconds' worth a frame (`ActorRenderer::kBuildBudgetMs`; up to
  `kLoadingBuildBudgetMs` behind the loading screen). A new visible spawn can use the placeholder box until its first appearance
  is installed. If two changes supersede the first outfit, a shared unarmed body finishes under the
  same budget while the latest equipment loads. This fallback never runs in the hands-only view.
  A change keeps the previous mesh while the replacement loads. Even a failed appearance's
  default body is prepared off the frame thread and shares the same installation budget;
- the light shadow cubes, one a frame;
- the UI pack's in-game windows, and the zone-in's data (buffs, stats, chat).

Models and appearances share the character library's mutex, but a texture's file is unpacked without it
(`CharacterLibrary::read_file` holds it only to find a file outside the library's own archives), so an appearance's
textures go on while a model is built. A pack's normal and roughness maps are looked for only when there is a pack.

The model worker prioritizes the player and target, then spawns within the actor clip that are not hidden. An
existing request moves up when it becomes important, even if a different spawn asked for the same model. Hidden
and distant actors still get models for geometry queries. After eight priority jobs the oldest queued request
gets a turn. The appearance worker and installation budget prioritize the player and target, then actors
in the view or within reach of the sun's or point lights' shadows. The last view guides priority only.
Spawns with the same model and effective look share one pending job and one installation, even when joining
after preparation. An appearance change or despawn cancels only that spawn's interest. The renderer and
character library drop unsupported hand slots from the visual key. The spawn keeps its equipment and
the same holding animations.

A replacement spawn with a reused id starts with fresh animation, appearance and motion history. A death on the
same spawn still plays the fall even if its model changes.

A look no spawn has worn for five minutes is freed, with the GPU buffers and texture slots no surviving model
references (`render/look_eviction.h`), so a hub's comings and goings do not keep every look until the zone changes.

#### Loading screen: the next zone ahead

When the server agrees to a zone change it still takes about two seconds to move the player, with the last zone gone.
The next zone is prepared then (`zone.load_ahead`, on by default; `app::ZoneAhead`, `app/zone_ahead.h`):

- once the last zone is unloaded (at a login, beside character select's small scene), one thread runs
  `app::prepare_zone` (Worker threads: movement and zone load) on copies of all it reads. It makes no GPU object;
- when OP_NewZone is here, `ClientApp::load_zone` takes the result, waiting for what is left of it, and makes the GPU
  objects. The plants need the zone's time type from OP_NewZone, so they start there;
- it is dropped, and the zone loaded as without it, when the server names another zone or anything it was made from
  has changed since: a setting, the texture pack, the device's limits, the game's files. A refused zone change, a camp
  or a lost link drops it too. Nobody waits for a dropped one. While it ends, no other is begun.

At a login it begins when world names the zone server, with the character's zone from the character list, beside
character select's scene. It does not for Return Home, which goes to another zone that nothing has named yet, nor when
files of the server's own are already here: they are checked first and may be replaced. When the server's first files
arrive during the login, what was prepared before them is dropped.

Not begun: for arena, bazaar, highpasshold, lavastorm and nektulos where a live game folder has the
revamped `.eqg`, as the server's safe point picks between their files (`assets::zone_needs_safe_point`); for a box
shown in the window. With Direct3D 12 and OpenGL the renderer's own build stays on the main thread.

The log says `zone ahead: <zone> built in N ms, M ms of them waited for`, or why it was dropped. The zone viewer's
`--zone-ahead MS` loads a zone this way, with MS milliseconds of loading screen in the server's place.

#### Loading screen: models ahead

A zone's character models are built one at a time, and an appearance waits for its model. When the server agrees to a
zone change it still takes about two seconds to move the player, with the last zone gone and the processor idle.
The models are built then (`display.models_ahead`, on by default; `assets/models_ahead.h`):

- which ones: those worn at the last visits, from `cache/models/<server>/<zone>.txt`. It holds model codes (`HUM`) and
  how many visits ago each was worn, nothing about who wore them. A code not worn for three visits leaves the list.
  Without a list (the first visit, or a damaged file) nothing is built ahead;
- once the last zone is unloaded, the next zone's character library is made
  (`CharacterArchiveCache::prepare`) and one thread builds the list. It stops when the zone's renderer is made: from
  there the spawns ask for what is missing. At a login this begins when world names the zone server, beside character
  select's scene, unless the server has files of its own, which are checked first and may replace the zone's;
- when the loading screen goes, the zone's library lets go of the models nobody wore and the list is written again.
  An EQG model built new for this zone stays in the shared EQG store through the next zone change and is dropped at
  the one after; one the last zone had already goes at the next change (unless asked for or still held). The log says
  `models ahead: N of M were there, K not worn`.

OP_NewZone may name another zone: the library made ahead is then dropped and the load is the usual one. The models and
appearances are the same as without it.

#### Login screen scene

With `login.show_character` on (Options, Interface: **Character on Login Screen**; Settings on Modern's login screen),
that screen shows character select's scene ("Character select scene" below) with the picked saved character beside the
card. The camera (`game/login_scene_camera.h`) frames the whole model within the area the script leaves free
(`hs.LoginSet("sceneArea", ...)`, ui-api.md "Login screen scene").

- The width it frames is the dressed model's in its standing poses, weapons and shield included, over eight moments of
  each standing clip the drawing can play (`app/login_scene_reach.h`): P01 and O01 in the spawn's holding state and
  animation pack (the model's held variants when it holds an item), or the rest clip when it has neither. It is worked
  out again only when the character, its look or the model changes. Without it, the T-pose bounds count. The height is
  always the model's bounds.
- The middle of the body (the model's position) stands at the middle of the window by default (`LS.LOOK centre =
  "window"`); unless the window is wide compared with the card, Lua shifts it a little to the right so it never comes
  closer to the card than `placeLeast` (0.32 of the free place), moving smoothly instead of jumping. With
  `centre = "free"` it stands in the middle of the free
  place between the card's right edge and the window's right edge by `place`, or where the script's `middleX` puts it
  (kept 5% of the area's width in from each side, so near either end the character stands a little further in and
  looks smaller). The box is sideways symmetric around it, so a weapon on one side makes the camera go further away
  without moving the body; the model with its weapons fits the free place, in every scene. Open panels do not move it.
- With the scene card at the left, the sign-in card stands in the middle of the window's height by default
  (`LS.LOOK cardHeight = "middle"`), as in character select, but never over the top bar and with its bottom inside the
  window; `"top"` keeps it at the top as before. Panels beside it stay at the top, and the characters list keeps the
  same number of rows. With the option off and in the first-start setup the card stays where it was.
- The zone's flames and smoke are kept out of the camera's way. The emitters (`ZoneParticles`' flames, smoke and other
  clouds, and a client scene's flame meshes) are spheres at their places with half their largest particle size for a
  radius, collected once when the scene loads. When the computed camera would be too close to one, or one stands
  between it and the body within the free space around the sight line, or its sphere reaches within 8 units in front of
  the lens and overlaps the image even beside that line, `max_distance` is limited to just before that emitter and the
  camera is worked out again; the field of view then grows to fit the model, as it does at a wall.
  Emitters at or behind the body do not count, and the model's place and weapons stay as they are. Should the field of
  view reach its limit, fitting the model wins.
- The settings of that look are in one table, `LS.LOOK`, at the top of `ui/modern/lib/login_scene.lua`: where the
  character stands (the window's middle or the free place) and the least place with the window's middle, the
  character's place in the free place, the gaps round the free place, the air around the
  character, the camera's closest distance, pitch and free space around a flame or smoke emitter, the wide card's
  width and share, the card's fonts and row space, where the sign-in card at the left stands vertically, and the
  crest's size and margins. Changing them needs no C++ build: a
  build copies changed scripts beside the client (`cmake/SyncUiPacks.cmake`, the `hailstone_ui_sync` target; or run
  that script with `SRC` and `DST`), and a running client reloads a changed script. The numbers without a look (field
  of view cap, bisection steps, collision probe, the 0.25 s wait for a later change, and the login cover's timings
  (1 s before the text, a 2 s wait and the fades) stay named constants in the C++ (`app/login_cover.h`).
- What reads the disk is prepared on worker threads: the zone (`app/zone_ahead.h`), and before it, on a thread of the
  scene's own (`app/login_scene.h`), the picked server's folder, links and rules, then the height tables, the object
  index, the character archives, and the picked character's model with its look. Archives the client has open are
  shared with that thread, not read again. A row picked later on the same server is built and dressed on the main
  thread, as on character select. The global and zone character archives are opened and indexed in one parallel
  batch, with their tables still inserted in load order. On a normal start with a saved asset folder, the login
  settings and saved look are read and this preparation is started before the window, display and fonts are made, so
  it overlaps that start-up work; the launch's first preparation needs no free area and skips the 0.25 s wait, while
  a later server, scene or option change keeps it.
- A normal start with the option on and a saved look shows the login cover until the scene is ready: the window is
  visible at once and Hailstone draws an even, nearly black picture (#07090d) over it, with "Loading..." fading in
  after 1 s. The times count from the first black frame presented (`login screen: black screen after <n> ms`). The
  input is swallowed while it waits (keys, mouse buttons, the wheel, text and pad buttons; a click, key or pad
  button skips the wait and ends the cover like the timeout). The cover ends with a 0.2 s fade when the first complete
  login frame has the scene (the one after the scene is first drawn, whose interface was painted with the scene
  shown, so the login screen and the character appear together), or after 2 s at most; after a timeout or a skipped
  wait the login screen shows and, once the scene is ready, the login picture fades out over it in 0.4 s
  (`ui::draw_screen_picture`). A failed scene or a lost device ends the cover at once with the login screen; the
  option off, no saved look, the first-start setup, a test/box start or leaving the login screen never shows it. An
  interface pack that gives no free area for the scene (the Gamepad pack, or Modern in a window too small for it) has
  no scene and shows no cover: the login screen comes up at once, as with the option off. A free area that only appears
  later does not bring the cover back; one that goes away while it waits ends the cover at once. It works the same on
  Windows, X11 and Wayland; test runs with `--frames` or `--screenshot` do not show the cover. The log
  gives the archive split (`character archives: open ...`, `index ...`, `appearance data`), the preparation start and
  done lines, `login screen: showing (<reason>) after <x> s`, and `login screen: first frame presented after <n> ms
  (character scene: yes|no)`.
- The GPU objects are made on the main thread, in four frames: the zone with its renderers, the character renderer, the
  sky, then the model player and its camera. The picture stays until the last one. A drop or a lost device in between
  lets go of what is there. The log gives the total and the longest frame's share: `login scene: <n> ms on the main
  thread, <m> ms of them in one frame at most`; the hitch log has the parts (`login scene: zone`, `actors`, `sky`,
  `character`). With an empty pipeline cache (the first run, a new driver) the first two also compile their pipelines.
- The scene follows `display.select_scene` and the picked server's files. A change of either unloads it and prepares it
  again. A scene that fails on the worker thread gives way to the next one there, in character select's order.
- The login picture stays while the option is off (nothing is read or loaded then), without a saved look or a free
  area, with missing game files, and when the scene fails. A failed server and scene are not tried again until the
  option is toggled or another server or scene is picked.
- While boxes of a set start or run from this window (`login_view_.box_launching`), the scene stays away and leaves
  the GPU to them.
- After a lost device the scene is prepared again; with a renderer that puts its objects back itself (OpenGL, Direct3D
  12, Metal) it stays loaded. A second loss, or one during the load, counts as a failure, and the scene is unloaded.
- Leaving the login screen always unloads it: neither character select nor a zone takes it over.

#### Loading screen: settling behind it

So after the zone-in (`OP_ClientReady` sent) the game runs and draws as usual behind the loading screen
(`app/zone_settle.h`, `ui::loading_overlay`: an opaque backdrop and the loading panel over every window) until all of
these hold, or at most 15 s, so a model that never comes cannot keep the player out:

- at least 3 frames drawn with the UI pack's frame;
- no spawn in view waiting for its appearance (100 ms of them a frame meanwhile);
- no shadow cube built that frame;
- and, once the three above first hold, no grass tile within `kFloraCloseReach` of the player without a grown result
  (a stale one counts as grown: it is drawn), for at most 1 s (`ZoneSettle::kGrassWait`). Later spawns, objects or
  shadows arriving do not hold it up again after that point; the overall 15 s timeout still applies.

Meanwhile input reaches neither world nor windows; the zone-in clocks (input script, test drivers) start when it ends.
The bar runs over the network steps to the zone loaded (half), then over the
settle. Each zone-in logs `zone-in: loading screen up N ms (...)`, ending with `; grass off`, `; no grass here`,
`; grass nearby ready`, or `; waited M ms for the grass nearby` (with `, N tiles still to grow` when the wait ended
with tiles left: the 1 s limit or the 15 s timeout).

#### Loading screen: plugin consent question

While the server plugins' consent question waits, the loading screen is a window of its own and the question's windows
(the client's prompt, or the pack's that asked `hs.PluginConsent`) are raised above it; it takes the mouse presses of
everything beneath.

During zone settling the windows get the mouse again for that question, unless `/safelock` is on; the world gets none
either way. Whether the question waits is read once as the frame's UI begins, so the answer leaves no frame without
the loading screen.

#### Loading screen: measured

Settling adds well under a second to a zone-in (dev server, zone connect to first frame: poknowledge 2.2 to about
3.2 s, qeynos2 1.6 to 2.0 s, commonlands 4.6 to 4.9 s), plus at most the 1 s wait for the nearby grass, and the first
frame shown then matches those a few seconds later: no undressed spawns, missing objects or empty HUD, and, unless
the 1 s limit ended the wait, the grass nearby.

#### Loading screen: zone build log

The zone build logs its cost as it goes, so a heavy zone shows in the log.

- **Debug level**: `memory checkpoint: zone load: <phase>: resident <N> MiB` (plus private commit on Windows, and the
  GPU heaps) after the zone is prepared, the zone renderer, the collision, the navigation, the ambient probe, the flora and
  the flora renderer; and `zone build: <phase>: <N> MB resident (+<T>s)` through the zone renderer's own build.
- **Info level**, once per zone: `zone renderer prepared: N textures (X MB), N vertices (X MB), N indices (X MB)`,
  and the settled zone-in's `memory checkpoint: zone-in: settled appearances` lines.

The numbers are the log's only; nothing is kept of them.

## Culling

`render::ZoneRenderer` merges the zone into one vertex and index buffer, one draw per material. While preparing a
mesh part it reuses the material batch until the liquid class changes. A single part can cross dry ground, water
and lava. Only valid triangles enter a batch, in their original order. Each draw is then cut into chunks with a
bounding box.

- **Opaque draws:** triangles sorted by the 128-unit XY cell of their centre, one chunk a cell (the depth test settles
  order).
- **Blended or additive draws** keep their triangles' order, which shows where they cross. Chunks are runs of
  neighbouring triangles, restarted when the box would pass 128 units across; a run is mostly one object.
- **Plants:** vertices count with the room the wind can take them (`sway_reach`: at most 2.5 x the bend plus 1.5 x the
  flutter).
- **Repeated static props** can use one mesh with a transform per placement when every placement has identical
  baked vertex colors. The renderer builds the tangents in that model's space. It groups consecutive copies whose
  combined box fits in 128 units along each axis. Animation, plants, translucent surfaces, changes of detail,
  reflections of the model across an axis and uneven scaling keep their existing paths. Collision and picking
  still read the original zone.

The renderer builds a single packed vertex array for the scene and shadow passes
(`render/zone_geometry.cpp`). Each vertex takes 60 bytes. Normals use two signed 16-bit octahedral coordinates.
Plants keep the foot, bend and flutter in the same four floats that other vertices use for point lighting, a
detail batch's bounds or an animation node. Negative w marks the latter uses. Positions, both UVs and these
shared values stay full precision.

On the GPU the array is split over two buffers of the same size together: the position, the texture coordinates and the
four floats (`ZonePlaceVertex`, 36 bytes), and the normal, tangent, colours and second coordinates (`ZoneShadeVertex`,
24 bytes). The shadow maps read the first alone. The depth pre-pass shares the colour pass's vertex shader, so that
their depths are the same, and binds both. Tile-based GPUs gain the most, as they fetch a vertex's place to sort the
triangles into tiles before they shade; on a Radeon RX 9070 XT the times did not change.

Meshoptimizer reorders triangles for vertex cache reuse within each opaque chunk of at least 32 triangles, or once
per opaque instanced draw, the ranges spread over up to 4 threads. It leaves blended and additive triangles in
order. After the merged shadow indices are appended, one remap puts vertices in first-use order and drops unused
vertices. The zone's source meshes, collision and picking are unchanged.

The chunks are cut a draw at a time on up to 4 threads (`ZoneRenderOptions::threads`), the largest draws first: sorting
a draw's triangles by cell reads nothing of another draw. Smooth Ground's coarser levels go behind the draws' indices, at
places counted beforehand, and the draws' chunks are joined in the draws' order, so the zone does not depend on the
threads.

Before the chunks are built, vertices with the same 60 bytes become one (`first_equal_vertex`, on up to 4 threads
split by the bytes' hash): Smooth Ground shares corners within a mesh only, so two meshes that meet hold the same
ones, and other geometry repeats some too. Sorted alpha draws keep theirs, as their chunks are cut by vertex number.
The zone log gives the count before and after.

Sharing adds draws per material. The batching estimate keeps the original 80-byte vertex weight so the smaller
GPU layout does not expand previously shared meshes. To keep small props in the merged batches, a model needs at least four copies
and an estimated saving of at least 128 KiB overall and 8 KiB per placement and part. This estimate counts the
vertices, triangle indices and placement transforms before any savings in the shadow indices. The zone log names
the number of placements and models shared. `ZoneRenderOptions::instance_static_props` disables it for comparisons.

Heightmap zones sometimes repeat a static prop at exactly the same transform. Both renderer paths draw one copy
when the actor and transform match and the whole mesh is opaque and still. Per-placement colours, replacement
models, animated objects, wind, cutouts and blended materials keep their separate copies. Collision, picking and
effects still see every placement.

Each pass draws only chunks whose box can reach its view (`render/culling.h`); a run of kept chunks is one
`vkCmdDrawIndexed`. Draw order and push constants are unchanged.

- **The scene:** the camera's frustum. A classic region's detail layer is also left out past its reach
  (`render/detail_reach.h`): `zone.vert` gives it alpha 0 at every vertex once the camera is 600 units, or
  `FogEnd x 1.414` where that is less, outside its batch's box (x plus y). The CPU makes the same test on the box
  round a chunk's batches, with 1 unit of margin.
- **The sun's cascades:** each cascade's clip volume, cut down to its scissor ("Modern lighting: shadows"). Its box
  already reaches `kShadowCasterReach` towards the light, and there is no depth clamp, so the volume is exactly what
  can land in the scissor.
- **The cover and water maps**: their square of the zone round the camera, through their depth range.
- **The lights' cubes:** the opaque chunks in the light's sphere, on the face's side of it.

#### Leaf sheets: empty triangles

A leaf sheet cut into small triangles has some whose piece of the texture is wholly clear. The alpha test throws away
all their pixels, but only after the depth pre-pass, the colour pass and every shadow map have drawn them.
`render/leaf_sheets.h` takes them out while the zone is prepared, before the vertices are welded, so the chunks and the
shadow lists never hold them.

- **Only without MSAA:** with several samples a pixel, a sample on a triangle's edge reads the texture at the pixel's
  middle, just past the triangle, and can show a leaf from there. With one sample the middle is always inside.
- **Both renderers:** the Direct3D 12 module's zone is built with the same code and leaves them out too, when the
  client asks it for one sample (`render::Renderer::msaa`, `render/portable_zone_gpu.cpp` `make_gpu`).
- **Which draws:** opaque with an alpha test, one still texture that repeats with power-of-two sides, no moving
  texture coordinates or animated part, and at least 16384 triangles (`kLeafListMin`).
- **What counts as leaf:** the levels the card gets, 0 to 6, on a grid of at most 512 cells a side. A cell is marked
  where the filtered alpha comes within 0.05 of the reference anywhere in it. Where it does so at the cell's middle, or
  at a texel of a level as fine as the grid, the cells round it are marked too. A triangle goes only when it meets no
  marked cell. At the smaller levels the whole sheet is a few pixels, so they are not looked at.
- **In doubt it stays:** a triangle larger than the tile, a texture of another size or with a level missing.
- **Cost:** a sample of 256 triangles against level 0 comes first. A list with fewer than 16 empty ones among them is
  left alone, which is nearly every list there is. The rest is split over up to 4 threads.

Jaggedpine's trees lose 393,457 of 1,399,076 triangles. The zone log names the number and the time. Collision, picking
and what plugins read come from the source meshes and keep every triangle.

#### Far Smooth Ground is drawn coarser

`render/ground_levels.h`. Vulkan, Metal, Direct3D 12 and OpenGL use these levels. Each
128-unit block with refined ground carries its indices three times: Smooth Ground's full mesh (level 0) and two
coarser levels of it (`assets::Zone::draw_terrain_levels`). Each frame a block takes the coarsest level that lies off
level 0 by at most one rendered pixel (`HAILSTONE_GROUND_PIXELS`; 0 draws level 0 everywhere), going coarser only at
0.9 of that. With the eye in the block's box it is level 0, and a block under a detail layer stays at level 0 as long
as the layer can show (by the distance over the ground, as the layer fades), as the layer repeats level 0's triangles.

The pre-pass, light, colour and mirror passes and the sun's cascades take the block's level, on the CPU
(`draw_chunks`) and in the GPU culling (`zone_visibility.comp`, a level a block in binding 5). The cover map and the
lights' cubes take level 0, as they outlive the frame. A far cascade kept from earlier frames can hold a level up to
4 frames old. Water, cut-outs, detail layers and placed models have no levels.

The Direct3D 12 module's zone (`render/portable_zone_gpu.cpp`) chooses the levels the same way, with the same
`choose_ground_levels`, from the frame's view, the scene's height in rendered pixels (`PortableZoneScene::height`)
and `HAILSTONE_GROUND_PIXELS`. Its scene, mirror and sun cascades' runs take the block's level; it has no pre-pass,
light pass, cover map or lights' cubes. The zone viewer draws the zone as the client
does, levels included.

#### Detail layers in the ground's own pixel

`render/ground_layers.h`, `zone.frag` `ground_layers`. A classic region's detail layers (docs/formats/wld.md, "Detail
textures") used to be drawn over the ground, which worked out the light, the shadows and the haze of those pixels
twice. With Vulkan and Metal the ground's pixel now reads its layers itself, in both lightings. In modern lighting it
mixes their textures into its own and lights the result once; light and haze scale and add the same for both, so the
picture is the same but for rounding. In classic lighting (`classic_ground_layers`) each layer is lit and fogged as
mode 6 lit it (`zone.vert` hands the ground's pixel that light in `v_point`) and blended over the finished ground,
footprints staying under it. Direct3D 12 does the same with the same build and shader (`rhi::Zone::ground_layers`, at
t2 space3; zone.frag's three layers written out for FXC, `HAILSTONE_FXC`); its classic scene holds display values
(`HAILSTONE_DISPLAY_CLASSIC`), so there the classic layers blend in display values, as its drawn layers did.

- **Table:** an entry for each batch of a layer (its box, texture and scale), a storage buffer in set 3, binding 2.
- **Vertices:** a corner names up to three entries in `uv2`, two whole numbers a float holds exactly, and their weights
  in `color2`. A corner between triangles with other layers is stored once for each. The coarser ground levels keep
  plain vertices, as they show only where no layer does.
- **Still drawn as layers:** on ground that is not solid, that has surface maps (its own or a texture pack's), that
  holds water in the same material, or past the 65,535th batch; and everywhere with OpenGL. The layers a ground
  shows are no longer built as draws (their textures keep their slots, and texture streaming asks for them at the
  ground's distance), as both lightings read them.
- **Upscalers:** a drawn layer marks the ground as reactive. Ground that shows its layers itself keeps that mark, by
  pipelines of its own (`SceneOutput::MotionMark`), as FSR's moving picture was a little better with it. Direct3D 12
  has no reactive mask, so it needs none.

#### Culling: cover and water map redraws

Their layers keep their depths between frames, so each map is redrawn only when one of these changes
(`cover_map_stale`):

- its view: x and y snap to its texels, its top to `kCoverStep` (32 units), the depth range that much longer so it
  still reaches `kCoverAbove` over the camera and `kCoverBelow` under it;
- the zone or the shadow map;
- the doors and objects in its box and where they stand (cover map only);
- the map was off last frame.

Plants with swaying solid parts in its box force a redraw every frame.
Only solid parts of doors and objects count towards rain cover. Cutouts still cast shadows. Moving a
housing preview leaves the cover map and the lights' shadow cubes unchanged. Its flame is visible but
only placed fires contribute lamps. The cover map tracks solid models and their transforms independent
of submission order or additions to the model catalog.

#### Culling: kept sun cascades

With `display.shadow_keep` (on by default; the Options window's Keep Sun Shadows in either UI pack switches it from the
next frame, and the viewer's `--no-shadow-keep` turns it off), a sun cascade is drawn only when its picture changes
(`render::SunShadows`, render/sun_shadow_pass.h; `render::ShadowCascadeCache`, render/shadows.h). In between it keeps its
map and the view it was drawn with, and the shaders read it with that view. A map is drawn again:

- When what the camera now reads of it falls outside the scissor its map was drawn in (less the read margin, "Modern
  lighting: shadows"). Cascades 2 and 3 have views 8 % wider than their slices (`kShadowCascadePadding`) and scissors as
  much wider; their texels are that much larger. Cascades 0 and 1 keep their texels and get the room in the scissor
  alone (`kShadowKeepRoom`, 3.7 % of the map at each edge) while they are not busy, swaying plants included.
- When the zone, the shadow map or its size changed, after a frame that was recorded and never run, or when an animated
  cut-out of the zone shows its next frame (all four). A frame without shadows draws them all next time.
- When what stands in it changes: the placed objects in the view the map was drawn with (their models, places and
  cut-out frames). From a change on, the cascade counts as busy for 60 frames (`kShadowSettleFrames`).
- While something busy moves in it (a character where they are not drawn apart, an object that changed, a part of an
  animated object, a crowd that did not fit): cascades 0 and 1 every frame, cascade 2 every second and cascade 3 every
  fourth, never both far ones on their turn in one frame; and once more when it has stopped or left. A busy cascade 0
  or 1 has no room in its scissor.
- While only plants sway in it (`render::ShadowMotion::Sway`), the same turns use `kShadowSwayInterval` (cascades 0
  to 3 every 2, 4, 8 and 16 frames) in calm air, or `kShadowStormInterval` (1, 2, 4 and 8) from `kShadowStrongWind`
  (0.5) on, still with cascade c's turn when `frame + c` is a multiple of its interval. Cascades 2 and 3 do not share
  a turn frame while cascade 2's interval is above 1: when their scaled turns meet, cascade 2 waits a frame. (When
  cascade 2 is drawn every frame, in a storm at low frame rates, cascade 3 shares its turn.) The interval counts
  seconds, not frames: it is scaled by the frame rate, averaged over about 30 frames
  (`max(1, round(interval * fps / 144))`), and held between 1 and its list's value, so at 60 frames a second the calm
  intervals are 1, 2, 3 and 7. A swaying cascade keeps the room, view, contents and sun-step rules of a kept one, and
  its map shows the swaying plants at the time it was drawn. A cascade that stops swaying keeps its map until
  something is due. Characters keep their own pace in all cascades (below). Moving casters far off so move in steps.
- When the light has turned more than about a quarter of a degree (all of them, as when the moon takes over).
- Cascade 3, whenever the light has turned at all, at its busy or swaying interval: its texels are so coarse that a
  redraw after a longer wait changes many shadow edges at once, which shows as a pulse.
- Cascades 0 to 2 otherwise when the light has turned far enough to move the shadow of a 100 unit caster by a quarter
  texel (`shadow_sun_step`; with the sun 45 degrees high and 144 frames a second, every 5th, 10th and 26th frame). Only
  the map that is most over its limit is drawn in a frame, so a shadow's edge lags the sun by about a quarter texel,
  more when several wait. It waits a frame more while cascade 3 is drawn for the sun.
- Any cascade after `kShadowKeepFrames` (240), in that same one-a-frame turn.
- The Direct3D 12 and OpenGL modules keep them the same way (`PortableEffects::keep_shadows`, with a module that has
  `rhi::kKeepsShadows`): a kept cascade gets no casters from the zone, objects, characters or draws, and
  `rhi::Effects::shadow_keep` names it, so the module neither clears nor draws its quarter of the atlas. The host's
  `Renderer::shadow_epoch` changes when a device is made again or a frame is not drawn, which draws them all afresh;
  so does a classic frame, and an atlas the module had to make again is cleared whole.
- What stands in a kept view is asked as the Vulkan renderer asks it (`PortableEffects::CasterQuery`, given by the
  client): a character posed within the shadow clip makes it busy (`PortableActors::casts_in`), so does a moving
  caster of the zone, while one where only plants sway in the wind is a swaying cascade, drawn at the wind's pace as
  with Vulkan (`render::ZoneMovingCasters::motion`, shared with `ZoneRenderer`; the scene clock's step is the frame's
  seconds for that pace), and the placed
  objects give its signature (`render::object_shadow_signature`; `PortableObjects::shadow_signature` reads the frame's
  placements before they are planned). An animated cut-out's next frame draws them all afresh
  (`PortableZone::set_shadow_time`). There are no characters drawn over the kept maps, so a cascade a character
  stands in is busy. Without a query, and on a frame whose draws hold a posed instance (`compose`'s draws past
  `first_instance`, whose bounds it does not know), every cascade counts as busy: drawn every
  `kShadowCascadeInterval` frames.

The viewer logs at its end how often each cascade was drawn and why ("sun shadows: cascade ..."), and what the
characters cost: passes a frame by kind and texels saved and put back.

#### Culling: characters over the kept maps

A character moves every frame, so it would keep its cascade busy. Instead the world is kept in the map and the
characters are drawn over it (`render::ShadowMovers`, render/shadows.h):

- Each character's sphere (the one it is culled by, `kPointShadowOccluderPad` added) gives a rectangle of the map on a
  16 texel grid (`shadow_touch_rect`). Its draws are scissored to it, so nothing is written that is not saved. Where
  only plants sway, the world under them is drawn at a swaying cascade's pace too (every 2, 4, 8 and 16 frames in
  calm air), while the characters' mover passes keep their own pace.
- Under each rectangle the world's depth is saved in one more layer of the shadow map (`kUnderLayer`, a quarter a
  cascade) and put back before the characters are drawn again: every frame in cascades 0 and 1, every second in cascade
  2, every fourth in cascade 3, and after each drawing of the world. Characters that stand still are not saved again.
- A frame's order: put back, draw the worlds that are due (without characters), save, draw the characters over them.
- When the rectangles of a cascade do not fit its quarter or cover more than a sixteenth of the map (a crowd at the
  camera), it counts as busy and is drawn whole, for 30 frames on. Maps under 512 texels a side always do.

`HAILSTONE_SHADOW_MOVERS` in the environment, to compare pictures against: `0` makes characters busy again; `redraw`
draws the world again on each turn instead of putting it back, so a still camera must give the same picture.

#### Culling: merged shadow chunks

The shadow passes need a texture only for alpha-tested materials (leaves, fences). So opaque draws that are neither
alpha-tested nor flames and have no instances (`zone_casts_untextured`) are merged again at build time, one chunk a cell
whatever the material (`render/shadow_chunks.h`), their indices copied to the end of the index buffer.

The cascades, the cover map and the lights' cubes draw these first, a run of neighbouring cells per call.
The cover map also draws the opaque parts of instanced static props with their placement transforms.
Stationary replacement roofs use their finest level of detail so the cached weather cover stays the same as
the camera moves. Plants, swaying replacements and cutouts stay out of that pass. The cascades
and light cubes also draw alpha-tested materials. The water map is unchanged.

- **Gain:** a cascade costs about one call per column of cells in view, not one per material and column (roughly 8x
  fewer shadow calls in a dense zone).
- **Cost:** a cell's box is the union of its materials', so a few more triangles reach the GPU to be clipped, and the
  opaque indices are stored twice.

#### Culling: spawns, objects and particles

Other casters are culled by their bounding spheres (as boxes) with the same tests.

- **Spawns** (`ActorRenderer::draw_shadow`): each cascade's clip volume, within the shadow reach; for the lights' cubes,
  the sphere round the model's origin. For both scene and shadow culling, held items can extend the body's
  radius. Dressing bounds the attached vertices and emitter points across the rig's clips, reusing the bone
  limits for later outfits. Under bone pressure, visible bodies take priority over actors whose equipment
  alone might reach the view, ahead of shadow-only work. The scene and shadow passes refine the radius
  with each held part's box transformed by its posed bones. The body radius is the floor, and a missing
  palette keeps the full animation bound. The point light inside test still uses the body alone.
- **Spawn draws:** in the cascades and the lights' cubes a character's opaque parts that read no texture there
  (no alpha test) and follow on in its index buffer are one draw (`ActorRenderer::shadow_draws_of`, made once per
  mesh): about one draw a character instead of one a part. Alpha-tested parts keep their own, and so does every
  part of a mesh with an animated material (an M2 creature's), whose surface table can hide a part in a frame. Same
  triangles in the same order: the maps are the same.
- **Doors and ground objects** (`ObjectRenderer::draw_shadow`): each cascade's clip volume, the cover map's box.
- **Spawns in the scene pass** are drawn only when the sphere can reach the frustum. One is posed at all only when it
  can show: in the view, or within the shadow reach while the sun's or a light's shadows can take it
  (`actor_needs_pose`). Its animation runs either way, as the mechanics read it.
  Behind the zone: "Hidden characters" below.
- **Particles** (`ParticleRenderer::draw`) are lit, sorted and built only when the sphere a quad may turn in can reach
  the frustum.

The tests are conservative, so frames with and without culling are identical to the pixel (the viewer's `--frame-dt` holds the clock to the frame count, so wind,
water and sky match). The viewer's `--no-vsync` with `--frames N` logs the mean frame time and the last frame's zone
triangles and draw calls.

#### Hidden characters

A character has about 25 draws, and one wholly behind a wall costs the GPU all of them. While the view stands still,
Vulkan and Metal skip those draws in Modern lighting with the depth pre-pass on and a depth that proves every sample
("GPU visibility" above; with Metal only MSAA off). A temporal upscaler disables this optimization because its jitter
moves the view each frame. Direct3D 12 and OpenGL draw them all, with or without MSAA.

- **The depth** (`render/depth_tiles.h`, `depth_tiles_pass.h`, `shaders/depth_tiles.comp`): while the view stands
  still, the pre-pass writes the same depth every frame. After 4 such frames, with at least 400 character draws and
  at most 4 times a second, the farthest depth of each 8 by 8 pixels is read back once, 2 frames later. Doors and
  objects are not in it, so they hide nobody.
- **The box** (`render/bone_boxes.h`): per bone a box round the vertices it moves, held items too, put through the
  frame's own bones and grown by 0.25 units. A mesh with a negative weight, or a vertex without one, is always drawn.
- **The test** (`ActorRenderer::find_seen`): hidden when every tile under the box, one pixel wider, is nearer than the
  box's nearest point. The box is this frame's and the depth is exact, so a character who steps out is drawn in the
  same frame.
- **Dropped at once** (`StillDepth`), with everything drawn as before, when anything the depth depends on changes: the
  view, the eye, the size, Tree Detail, the land round the zone, the flames, a texture's finer mips, a ground block's
  level. The isometric camera's cut never counts as standing still.
- **What moves by itself** (`ZoneRenderer::list_unsteady_chunks`): swaying plants, animated objects, levels of detail,
  cut-outs with an animated texture, the land's sails and boats. The tiles they can reach hide nothing, unless a wall
  stands wholly in front. With more than 4,096 such blocks (a forest) the zone has no test.
- Shadows, names, targets, clicks, sounds and particles do not read the result.

For developers, `HAILSTONE_HIDDEN_ACTORS=0` disables the test. With `count` the client counts hidden actors and
draws everyone. With `check` it draws hidden actors first inside an occlusion query, logs an error if one of their
samples shows and reports every 500 frames. Metal has no occlusion queries in this module and uses `count` for
`check`. The count is in the performance window (Actors), the client's `bench-crowd:` line and the viewer's
`crowd hidden:` line. The viewer's `--hold N` starts `--fly` and `--pan` after N frames, to look at a view that leaves
its stop.

## Sky

The sky stack and the underwater/haze backdrop test equal against the scene's reverse-Z clear depth (0) without writing
depth, against the multisampled depth, so a cut-out or geometry edge keeps the sky in every uncovered sample.

Where the stack is drawn:

- **Modern zone viewer:** after the opaque zone and flora, before the water copy and all translucent draws.
- **Client:** after the opaque zone (including the distant land), before the objects (whose single call includes
  blended parts), so later opaque draws do not yet save sky shading.
- **Classic lighting** and **zones with WLD detail layers:** background first (the zone draws opaque and blended parts
  together; detail layers blend in the opaque group).
- **Zones with WLD detail layers over the depth pre-pass** (`ZoneRenderer::background_after_prepass`), client and
  viewer: right after the pre-pass, before the zone's colour. The pre-pass depth holds the opaque zone but not the
  detail layers, so the sky is shaded only where the zone leaves samples open and still lies under the details.
- Painted skies keep their internal layer order. The model viewer has no sky.

#### Sky: atmosphere

In the modern lighting the plain skies (sky 1 normal, 2 desert, 4 cottony; `SkyRenderer::has_atmosphere`) draw an
atmosphere instead of their painted dome (`shaders/atmosphere.frag`):

- single Rayleigh and Mie scattering, 16 steps along the view ray and 6 towards the sun; more haze in the desert
  (`shaders/sky_scatter.glsl`);
- ozone absorption (`kOzone`), without which a green-yellow band shows at the horizon and in twilight;
- by night a dark blue floor and twinkling stars turning about the sky's pole.

**The table** (`render/sky_lut.h`, `shaders/sky_lut.comp`; after Hillaire 2020): the march is not run at every pixel.
Each frame 64 x 128 texels are worked out for the sun where it stands, and the sky reads them once a pixel.

- Across is the cosine of the view's bearing from the sun's, down the square root of its height (more rows near the
  horizon).
- It keeps the Rayleigh and Mie sums apart, without their phase functions, which are applied at each pixel: the glow
  round the sun stays as sharp as before.
- The light left along the sun's and the moon's directions is the same for the whole screen (`atmosphere.vert`).
- Against the march at each pixel the table is within 0.6 % by day (`tests/sky_lut_test.cpp`, on the CPU).
- Without the table (it could not be made) the sky marches at each pixel; the viewer's `--sky-march` forces that, to
  compare.

**The sky's path** (this client's own; the original's is not traced): sun, moon and stars turn about a pole 35 degrees
over the northern horizon (`render::sky_pole`, world +X is north, -Y east; `game/coords.h`). The sun rises due east at
6:00, stands `render::kSkyNoonElevation` (55 degrees) over the south at noon and sets due west at 18:00. Day and night
keep the classic hours, but noon's shadows fall north, not straight down. The moon keeps its place relative to the sun
(below), a little poleward.

**The sky's light** (`render/atmosphere.h` `sky_light`): the same model on the CPU (48 directions, cached while the sun
barely moves) feeds the modern sky ambient (`Daylight::sky`: cosine-weighted hemisphere, a quarter desaturated) and the
haze's colour (the sky a few degrees over the horizon).

The modern cloud layer and patches thin out towards the horizon (the layer from 0.3 down to 0.03 of the sky's height),
so the atmosphere's horizon shows there.

#### Sky: sun and moon

The atmosphere draws its own sun and moon instead of the sky's sprites:

- **Sun:** a 0.9-degree disc, as bright as the sunlight through the air.
- **Moon:** a 1.6-degree grey disc with darker seas, phased by the server's calendar (`game::SkyClock::moon_phase`:
  twelve months of 28 days, one lunar month a calendar month, new on the 1st, full on the 15th).
  - It stands where the sun stood phase x 24 hours earlier (`render::moon_direction`): a waxing moon is in the evening
    sky, the full moon rises at sunset. The shader lights its sunward side, so the phase follows; the dark side has
    faint earthshine.
  - The viewer and the client take `--moon P` (0 new, 0.5 full) instead of the calendar.
- **Blood moon:** the full moon of every third month (3, 6, 9, 12; `game::SkyClock::blood_moon`).
  - Deep red with a wider red halo; the night floor turns purple-red and the moonlight red (`render::kBloodMoon`).
  - Wholly red for the day and a half about full, fading over the half day either side.
  - It follows `OP_TimeOfDay`'s month, so everyone on a server sees it on the same nights (a game month is 33.6
    real hours: one about every four real days).
  - When it comes the chat says "The moon turns the color of blood." `--blood-moon B` (0..1) sets it instead.

#### Sky: northern lights and shooting stars

- **Northern lights:** on some nights (`game::SkyClock::aurora`: each calendar night, noon to noon, draws its strength
  from its day and month; none on three nights in five, else 0.3..1).
  - Green curtains, violet at the top, over the northern sky; by night only, behind the cloud layer, fading under a
    storm.
  - `--aurora A` sets them. The push block is full, so the value rides in the atmosphere's haze `a` (0 off, else
    1 + aurora).
- **Shooting stars:** every 3.5 s a 55 % chance of one in the upper night sky, streaking about 12 degrees in 0.7 s,
  hidden by the moon and the clouds.

#### Sky: god rays and the cloud layer

God rays: with `VkContext::set_sun_shafts` (`rhi::Effects`' post parameters in a renderer module), two passes at a quarter of the scene's size on each side run before
post, and only in frames whose shafts have some strength (GPU row "sun shafts"). `shaders/sky_cover.frag` keeps the
share of sky in each 4 x 4 block of the depth; `shaders/sun_shafts.frag` marches 40 steps over that from each texel
toward the sun, and `shaders/post.frag` adds the result in the sun's colour. They fade over half a screen past the
screen's edge and go with a storm.

OpenGL, the browser build and Direct3D 12 run the same two passes, over their reverse-Z copy of the depth. Until 0.7
they marched the full-size depth in `post.frag` from a start jittered by new noise every frame, which sparkled over
everything the rays crossed. Facing the sun (1280 x 720, OpenGL, Cinematic, SMAA, a still camera) the frame-to-frame
change was 1.85 on West Karana's trees and 3.05 on a wall in Qeynos Hills (levels of 255, rms); with the passes it is
1.10 and 0.44, about what it is with no rays.

Marching in post.frag over the full-size depth cost 0.7 to 0.96 ms at 3840 x 2053 on an RX 7900 GRE with the sun in
view (scattered reads that miss the cache); the two passes' own row is 0.06 to 0.08 ms there.

The painted cloud layer, keyed by its red channel, and the cloud patches are lit by `render::cloud_light`; the sun and
moon sprites stay. The other skies (the planes', Luclin's, red, grey) keep their painted layers.

### Volumetric clouds

Over the atmosphere (the plain skies in the modern lighting) the clouds are a layer of air 1.5 to 4 km up over a round
planet, ray-marched (`render/cloud_renderer.h`, `shaders/clouds.comp`), replacing the painted cloud layer and the
`weather.ini` cloud patches. This is Hailstone's own look; the original has only painted clouds.

`display.volumetric_clouds` (Options, Volumetric Clouds; off on the Low tier) turns them off; the viewer takes
`--no-clouds`. The patches keep moving while hidden.

- **Shape** (after Schneider, "The Real-time Volumetric Cloudscapes of Horizon: Zero Dawn", SIGGRAPH 2015):
  - a weather map (30 km across) sets where cloud grows and its type; a height profile keeps flat clouds low and lets
    towering ones fill the layer;
  - Perlin-Worley noise (7 km) gives the billows, finer Worley noise (0.9 km) wears the edges;
  - the noise is generated on the GPU when the clouds are first shown (`shaders/cloud_noise.comp`: 128³ shape, 32³
    detail, 512² weather map, all tiling). No noise file ships.
- **Cover** (`render::cloud_cover`): 0.36 of the map over the normal sky, 0.18 over the desert, 0.55 over the cottony
  sky. A storm (`WeatherLook::storm`) eases every sky to overcast (2.2 times thicker, flatter, dark at its base) as it
  gathers and clears (about 36 s in, 75 s out).
- **Wind** (`render::cloud_wind_step`): from the west-south-west at 12 m/s, twice that in a full storm; summed frame by
  frame and wrapped every 600 km (a whole number of every texture's tiles).
- **Light** (after Hillaire, "Physically Based Sky, Atmosphere and Cloud Rendering in Frostbite", SIGGRAPH 2016): the
  sun by day, the moon by night, six steps towards the light; multiple scattering as three octaves of a dimmer, wider
  lobe (Wrenninge et al. 2013); sky ambient, less at the base; the march stops once under 1 % of the sky shows.

#### Volumetric clouds: cost and compositing

- **Cost:** marched at half the scene's size on each side (`render::cloud_extent`).
  - Each frame marches one pixel of every 2x2 block at 40 steps overhead to 64 near the horizon; the other three are
    reprojected from last frame. A fresh pixel blends in at a fifth (jitter averages out over about a second).
  - A workgroup covers 16x8 texels, those marched this frame first (`cloud_group_texel`), so the lanes of a GPU that run
    in step wait for each other's marches and not for one in four. On a virtual Mac's GPU at 4K the clouds then take 30
    to 40 % less time; on a Radeon RX 9070 XT, from 12 % less to 10 % more by the view. The picture is the same.
  - The history is thrown away (`render::cloud_history_stale`) when the sun or moon jumps more than 0.02 radians, the
    storm by more than 0.1, or the wind by more than 0.5 km.
- **Only where sky shows** (after Schneider, "The Real-time Volumetric Superstorms of Horizon Forbidden West", GDC
  2022): the march waits for the zone's depth pre-pass, and `shaders/cloud_mask.comp` marks the 8x8 tiles of the cloud
  image (16x16 scene pixels) under which any pixel is still sky, and the tiles round them. The others are not marched,
  and a history read that would weigh a texel of a tile unmarked last frame is marched anew. Not with MSAA on a device
  without the farthest depth ("GPU visibility" above), without the pre-pass, in the isometric camera or with the
  clouds' ground shadow (`RenderQuality::atmosphere`): there every tile is marched, before the scene, as
  `render::cloud_mask_usable` says.
  Where it would not pay it is left out too (`render::CloudMaskChoice`): the mask pass counts its marked tiles, read
  back two frames later without a wait, and above 45 % of them the march goes back before the scene until a count under
  40 %, masking every 32nd frame to count again.
  The Direct3D 12 module does the same where it draws the zone, but only with one sample: the host says when the
  mask is usable (`rhi::CloudParams` extent's w, from `cloud_mask_usable` and the camera), the module asks that this
  frame's zone has a pre-pass, and marches `clouds.comp` as it is over `cloud_mask.comp`'s tiles (built for its
  conventional depth) right after the pre-pass, before the late sky; the same choice (`render/cloud_mask_choice.h`),
  its count read back when the frame's slot comes round again. Its passes: the masked march is "sky prepare
  (clouds)" after "zone depth prepass", as Vulkan's.
- **On a GPU with tile memory** (`tile_part::kClouds`, "Tile memory") waiting for the pre-pass would store and load the
  whole screen. The mask is made before the scene from the last frame's depth
  (`VkContext::last_scene_depth`), one pixel in sixteen, as a hint:
  - The tiles it leaves unmarked still carry their history over, and their texels are marched once in 16 frames, not in
    4 (`cloud_hidden_turn` in `shaders/cloud_mask.glsl`), blended in at 0.59: as much as four marches at a fifth. Sky
    that comes out from behind something so has its clouds at once, with a little more noise along their edges
    (`tests/renderer_module_test.cpp`, "clouds the world hid").
  - The image has at most the texels of a 4K screen's (`render::kCloudTexels4K`). At 5120x2764 that is 41 % fewer; the
    picture differs by 11 steps of 255 at the most, by more than 4 on 0.02 % of the pixels.
  - Not in the isometric camera, which has no history: there the pre-pass's mask is used, as on other GPUs.
- **Into the sky:** `shaders/atmosphere.frag` puts the clouds in front of the sky, stars, sun and moon. Far clouds
  thin out (exp(-distance / 45 km)); lightning lights them twice as much as clear air.
- **Measured:** about 0.5 ms a frame over the painted clouds at 1280x720 on a mid-range GPU. The viewer's `--pan D`
  turns the camera D degrees a second, to watch the history.
- **Not yet:** the clouds cast no shadows on the ground and the god rays do not see them. The isometric camera's
  orthographic view has no history, so every pixel is marched each frame.

## Weather

`OP_Weather` {kind: 0 rain, 1 snow, 0xff stop; intensity} plays out as in the classic client (`game::Weather` over
`game/weather_state.h`):

1. Each frame, in the open (time types 1, 2, 5) with the weather on, the weather start runs, then the update starts a
   pending message, so a message waits for the end of its frame.
2. The amount moves toward intensity x 0.01 at 0.25 a second; a different kind replaces the current one at once.
3. `ApplyWeatherState` fades the weather in over 64 frames (4 a frame to 0x100) or out over 43 (6 a frame).
4. The next frame shows the start message (rain 0x21d, 0x21c in zone 0x48; snow 0x21e) and turns the rain or wind
   sound on, or off.
5. Once faded in, rain strikes lightning at once, then every 10 to 20 seconds, with a 30 % chance of a second strike
   within a second. Snow turns the wind on at those times instead.

Each strike plays thunder1 or thunder2 (sounds 0x8f, 0x90) at random with the flash, a second strike the other one.
The fades count game updates and continue when the window skips drawing.

`/debug_weather_show` (docs/commands.md) feeds a weather of its own through the same path (`game::Weather::force`),
holding the server's messages back until `off` plays the latest one again.

The fog band (classic lighting; `game::SceneFog::set_weather_fog`), as `ApplyWeatherState` @0x5a9700 moves it:

- Its first fade-in step takes a 64th of the way from CDisplay's stored fog start and end (+0x134, +0x138) to 100
  and 1000; each step moves them in by that much, no closer than 100 and 1000. A fog already inside them stays.
- The fade out moves them back by the same step, 43 times. When it ends bRain (+0x158) is cleared, and the next
  frame's `CDisplay_ApplyWeatherFog` puts the zone's own fog back.
- While bRain is set the per-frame fog keeps the stored distances, and SetFog does not pull the far end in by the
  fade margin.
- A lightning strike's frame lights the scene white, its fog colour no darker than the player's light level
  (`CDisplay_UpdateSkyWeatherAndFog`).
- The modern lighting keeps the zone's fog and has its own storm haze and lightning (Haze, Lightning).

bRainScreen (+0x159) is set once a weather has faded in, and cleared when its fade out ends. While it is set, the
legacy particle switches of day/night mode 2 are on as at night (`CDisplay_UpdateDayNightSwitch` @0x488030).
A zero-intensity packet clears the current weather, so a generic EQEmu clear also fades out snow.

This is a deliberate change to RoF2 (a fixed bug), in `game::Weather::update`. Weather_StartEffect @0x5a9cf0 fades
out with the packet's kind, not the current one. EQEmu's all-zero clear (`Zone::weatherSend` when the weather ends,
`#weather 0`) during snow therefore turns the weather into fading rain. At the end of that fade `ApplyWeatherState`
stops only the rain emitter, and the wind loop keeps playing until the zone is left. In RoF2 a repeated clear also
turns the fade count around again, and the same kind arriving while it fades out changes nothing: the fade ends with
the sound off while the drops come back. In Hailstone a repeated clear leaves the fade alone, and the same kind
arriving reverses the fade from its progress (the start message shows again when it is complete). There is no switch:
it changes only sound and presentation, not a game rule.

#### Weather: precipitation

Falling rain and snow are the classic precipitation manager (`game/precipitation.h`), driven by `game::Weather` every
frame, in every zone type, with or without a sky.

- **Definitions:** `Resources/Precipitation/default.ini` (`<name>.ini` with `[Settings] Valid=1`, else default):
  - `[Settings] <Kind>Falling<n>` / `<Kind>Splashing<n>` (n = 1..3; kinds Rain, Snow, Hail, Ice, Blood, Slime, Fire,
    OP_Weather's kind indexing them) name `[Falling<i>]` (MaxSpeed, Acceleration, Width, Height, Rate, Frames,
    Orientation, File) and `[Splashing<i>]` (Life, Chance, Width, Height, Rate, Frames, Orientation, File).
  - The default file: snow falls at 8.04 units a second (accelerating at 32.15) as 0.15-unit `snowflake02` flakes
    tumbling through 16 frames at 16 a second, facing the camera; rain at 64.3 as 1-unit `rain_drop02` streaks. A tenth
    of the drops leave a flat splash (`snow_hit` 0.12 units, `Rain_Hit` 1 unit) for a second.
- **The particles:** a pool of 7500. Each update adds round(7500 x seconds x p): at most 10 new, the rest restarting
  from landed ones' columns (40 to 140 units above their own ground, at their first speed).
  - A new one starts 40 + 100 r1 r3 above the camera and 200 r1 away along the camera's heading turned by up to
    128/512 (three quarters of them) or 128 to 256/512 (the rest), at (1 - r1)^2 of MaxSpeed.
  - p is the server's intensity x 0.01 (1..10 gives 0.01..0.10), moving at 0.25 a second, so intensity 5 is 375 drops
    a second.
  - Landed columns over 200 units from the camera are let go.
- **Where a drop lands:** the first surface a line from 1200 units above it to 500 below meets
  (`CollisionMesh::first_hit`: transparent surfaces ignored, passable ones hit), so drops stop on roofs and tree tops.
  - Unlike the classic client, back faces below the drop are hit too, or a roof with nothing over it would let rain
    through to the floor.
  - Only below it: a zone ceiling over the sky would otherwise be every drop's ground and no rain would show.
  - A drop that lands on ground whose normal z is at most 0.8 never splashes again.
- **Colour:** each particle a random blend of the sky's two precipitation colours for its kind (the current colour
  map's rows 4 + 2 kind and 5 + 2 kind, column 31, alpha included; `game::SkyState` from `Resources/Sky`), so snow is
  white by day and grey by night.

Checked: precipitation update @0x10081860, CSky +0x38.

#### Weather: drawing the precipitation

- **Classic** (`render/weather_renderer.h`, `shaders/precipitation.vert`), as the classic renderer does:
  - only beyond 2.5 units in front of the camera, at least a pixel wide;
  - orientation 0 facing the camera, 1 an upright streak, 2 flat;
  - 16 frames a 4 x 4 atlas, 4 a 2 x 2, frame trunc(Rate x age);
  - texture x colour, alpha blended, depth tested, no depth write. The lightning's flash brightens them.
- **Modern** (`render::kModernPrecipitation`, not the original's look, which is hard to see at today's resolutions;
  classic lighting keeps the original's):
  - stretches each streak over the distance its drop falls in 0.08 s (about 5 units at full speed) and draws it at
    least 1.5 pixels wide;
  - starts three times as many drops (the 7500 pool and column reuse are the original's);
  - draws a facing particle at least 2.5 pixels across, and below 8 pixels of its own size fades it into a soft dot
    (fully at 4), so snow shows as specks instead of mip-averaged outlines;
  - keeps the drops off the characters (`render/rain_bodies.h`, `app::collect_rain_bodies`): their ground is the
    zone's alone, so they fell through a character, and a streak across its body for a frame or two read as a sparkle.
    Each of the 32 nearest within 80 units is an upright cylinder: a drop ends at its top, and one seen in front of it
    shows at 15 %. Falling drops fade in from 4 to 14 units in front of the camera, where a streak is a wide bright
    bar. All three are drawing only: the particles move and land as before.

#### Weather: the world (modern)

The modern lighting's `WeatherLook`:

- **Transitions:** the original's precipitation reaches the server's intensity within a second; the look eases it.
  - The storm (`WeatherLook::storm`, about 36 s to gather, 75 s to clear) dims the sun by up to 70 %, greys the sky
    light and the atmosphere, spreads the cloud layer and brings in the weather's fog band (Haze, below).
  - Drawn drops thicken and thin over about 18 s (`WeatherLook::precipitation`; classic lighting keeps the
    original's).
  - Viewer: `--weather-age S` shows the weather S seconds after it began, `--weather-stopped S` S seconds after it
    stopped.
- **Wet:** the ground wets over 30 s of rain and dries over 2 minutes: darker, with a Fresnel sky reflection, most on
  level surfaces. Doors and objects wet the same way; characters get a lighter sheen.
- **Snow** lies on level surfaces (ground, doors, objects) in noisy drifts, covering over 2 minutes and melting over 5.
  Not on characters: world-fixed drifts would slide over them.
- **Cut-outs:** an alpha-tested zone surface (leaves, grates) gets no puddles or snow and a third of the wet look; its
  normals mostly face up and would turn a tree crown white or mirror-like.
- **Shaders:** `shaders/weather.glsl` (`weather_surface`, and `puddle_surface` on the zone's ground), fed by
  `render::set_weather`.
- **Per zone:** entering another zone restarts the look dry with a clear sky; a storm does not follow the player.
- **Lightning:** a strike (`render::lightning_flash`) flickers three times over a faint half-second afterglow, lighting
  the sky, clouds, ambient and haze. Screen Effects (docs/dev-ui.md "Accessibility") scales the flash; 0 % leaves the
  thunder and no light.
- **Viewer:** `--weather rain|snow N` shows it already settled, the particles falling for the last 30 s.

#### Weather: puddles

Puddles fill the flat ground's low spots over 90 s of rain and dry over 4 minutes; a long storm covers up to about a
quarter of the flat ground. With shadows enabled the cover map stays active until the last puddles dry,
so a sheltered floor stays dry even after exposed ground loses its wet sheen.

- **Flat only:** both the smoothed normal and the triangle's own normal must be within about 11 degrees of level, full
  puddles within about 6.
- **Surface:** shallow water shows the soaked ground; further in, the sky reflection takes over by Schlick's Fresnel
  term (2 %), dark from above and a mirror at a low angle.
- **Rim and glints:** a damp darker rim, and shadowed sun or moon glints (`puddle_surface`; the cover is
  `shaders/puddle_cover.glsl`, which `tests/lighting_test.cpp` also compiles as C++).
- **Ripples:** while it rains, drops ring them (`rain_ripples`), fading where a pixel spans more than a tenth of a unit.

Known gaps (wet ground, snow, puddles):

- Without shadows (`--shadows 0`) there is no cover map, and the ground under roofs gets wet and snowy.
- The cover map reaches 256 units round the camera. Beyond it all is open sky, so ground under a farther roof gets wet
  and snowy, and that edge moves with the camera.
- Trees give the ground no shelter (the falling drops do stop on them).

## Wind

In the modern lighting placed plants move in the wind (`render::wind_at`, `SceneLighting::wind`): a breeze veering
slowly about the south-west in fair weather, harder and gustier with the storm.

`ZoneRenderer::build` marks a placed object as a plant when it has a masked material and its name, or a material's or
texture's, says so (tree, pine, palm, bush, fern, grass and the like). Each vertex gets a sway: how far it bends (the
square of its height above the plant's foot, up to 4 % of the plant's height) and how much its leaves flutter.

`wind_offset` in `shaders/lighting.glsl` leans, rocks and shivers the plant; the zone and shadow vertex shaders both
apply it, so shadows move with the leaves. An object with its own animation (below) gets no sway.

**Flags** on a pole ripple in the same wind: the Plane of Knowledge's rooftops, and flags in the Qeynos area,
Butcherblock, the Ocean of Tears, South Karana and some other zones. The look is this client's. The game's own animation
of the Plane of Knowledge's (docs/formats/wld.md, "0x2F and 0x37 mesh animation") moves the cloth by about a hundredth of
its length, and is not played.

- **Which:** an object named a flag whose cloth is known (`assets::Mesh::cloth`): the vertices its file animates, or as a
  banner's below. `render::flag_cloth` takes it when the cloth stands out sideways from an upright pole at one
  end. One placed on its side stands still.
- **The mesh:** each cloth triangle is cut in 16, with vertices of its own for each side of the cloth and the resting
  sheet's normal on them (also in the classic lighting). A Plane of Knowledge flag's cloth is 2,304 triangles.
- **The ripple:** `flag_wave` in `shaders/lighting.glsl`, two waves running from the pole to the free edge. Their height
  is 5 to 12 % of the cloth's length by the wind's strength and gusts; a large flag's are slower. `wind_normal` turns the
  normals with them, and the cloth draws back towards the pole so that it does not stretch.
- **Their pace** follows the wind too: about 2.2 times a fair day's in a full storm, and up to a third faster or slower
  with the gusts. It is added up frame by frame (`render::WeatherLook::cloth_run`), as a clock multiplied by a changing
  wind or setting would make the waves jump.
- **Limits:** a flag keeps the direction the file gives it and does not turn with the wind. As with the plants, the
  lights' shadow cubes and collision hold it at rest, and the wind knows nothing of roofs.

**Banners** and flags that hang from a bar sway in it from their top edge, among them the Plane of Knowledge's 128:

- **Which:** an object named a flag, banner, pennant or tapestry whose cloth is known, when something still runs along the
  cloth's top over most of its width. A pennant on a pole ripples as a flag does.
- **Its cloth** is what the file animates. Where it animates nothing, it is the thin upright sheet among the object's
  materials (`assets::cloth_sheet`): 28 more objects, among them Karnor's Castle's flags, the Halls of Honor's banners and
  Taelosia's tapestries. Every EQG zone goes by this rule, as in Dranik, Erillion and the rebuilt East Freeport.
- **Several sheets:** the one hanging lowest is the cloth, with those as wide and thin as it (a second half, the other side,
  an emblem). Carved boards, chains and feathers stay with the bar.
- **Built into the walls:** 75 of Dranik's banners and 48 of Sanctum Somnium's are part of the zone's own mesh
  (`assets::built_in_cloth`). They are known by their texture's name, and only a texture whose every piece is a thin sheet
  counts: East Freeport's and Bertoxxulous' temple's are on drapes too. The build draws them like placed ones and leaves
  their triangles out of the terrain (`render::built_in_cloths`). Collision keeps them where the file has them.
- **Still:** the banners held at their top and bottom (the Planes of Thunder, Fire and Torment, the Gulf of Gunthak), those
  whose cloth and bar share one material (Takish-Hiz, Crescent Reach, Thundercrest), and solid ones such as skulls on a
  wall.
- **The sway:** `banner_wave` in `shaders/lighting.glsl`, a slow swing and ripples running down the cloth. Each triangle is
  cut in 4, or in up to 64 where the cloth is only a cell or two high.
- **Its room:** most hang a unit or two before a wall or pole. `render::ClothSurroundings` (`src/render/cloth_room.h`)
  measures at load how far each may swing to either side, at most 18 % of its height, and it keeps to that.
- **Its shelter:** the same class casts 33 rays level and upwards from the cloth's middle. With a quarter of them free for
  200 units it has the whole wind, under an eave too; with none it moves about a quarter as far, and a storm changes that
  little. Doors are not counted, open or shut.

**Settings** (Options, Advanced rendering; the gamepad interface's options): Flag Movement and Flag Speed, Banner Movement
and Banner Speed (`display.flag_sway`, `flag_sway_speed`, `banner_sway`, `banner_sway_speed`; `render::ClothSway`), each 0
to 200 % of the normal, applied at once. A banner keeps to its room at any setting. The plants are not affected.

## Animated zone objects

A placed object whose skeleton plays its own animation (docs/formats/wld.md, "Placed-object animation") is drawn where
the animation has it. `ZoneRenderer::build` draws its still triangles per placement like any object's, and keeps its
moving triangles as one instanced model per definition (the instancing of "Model overrides"):

- Each vertex names its node in `ZoneGpuVertex::light_or_sway.x` (its index among the definition's moving nodes + 1; 0
  still), unused otherwise on a placed object.
- Each placement's instance names the definition's first motion in `GpuInstance::normal_row[1].w`.

Each frame each definition is posed once on the zone's animation clock (milliseconds since the zone loaded, the clock
the collision uses), and every moving node's matrix, now and a frame ago, goes into the motion buffer (set 1,
binding 4). `zone.vert` and `zone_shadow.vert` apply it before the placement, so the temporal upscaler and frame
generation see the parts move.

- **Cost:** a few matrices however many placements.
- **Bounds:** the instances' boxes reach as far as the animation takes the parts.
- **Light:** vertices carry the first placement's baked light; another placement tints them by its own over that one's,
  channel by channel.
- **Shadows:** the point lights' cubes and the cover map keep the parts in their first pose.

## Zone lights

In the modern lighting the zone's lights (lights.wld) light zone geometry per pixel (`shaders/zone.frag`
`zone_point_lights`). `render::build_light_grid` sorts them into a grid of 64-unit XY cells (at most 24 lights a cell,
with a 4 by 4 subdivision and eight vertical slices where the list would overflow). Within a slice it favors strong
lights reaching the cell and close to its center. A fixed extra cell budget bounds memory. At that limit the flat
cell keeps the nearest lights. Each light gives two terms:

- **MPL term:** half the MPL vertex term (`game::point_light_term`, colour x 0.5, each light saturating), added to the
  baked vertex colour in display values. Interiors keep their builders' balance (scaled with the baked colour's lamp
  share by night, see Modern lighting).
- **Pool:** in linear light, colour x 3 x facing x `light_pool` (`shaders/lighting.glsl`): inverse square past a core
  of a fifth of the radius (8 to 16 units), windowed to zero at the radius, so a big city light (70 to 200 units)
  pools round its lamp instead of lighting a whole square evenly.

Characters and objects take the zone's lights with the same falloff, and the nearest from the scene's light list. Warm
lights (torches, fires) flicker by up to 12 %.

What depends only on the light and the frame is worked out once a frame per light on the GPU, with the same shader
expressions so the picture stays the same to the bit: `shaders/zone_lamps.comp` writes each light's linear colour
(`baked_to_linear`) and flicker (`lamp_flicker`), its linear colour at the pools' strength and its radius squared for
characters and objects (`light_grid.glsl` `local_lamps`), and each of the scene's lights its linear colour for the
dynamic light loops (`modern_light_linear`; characters and objects take it where the zone's grid is bound), before the
zone passes (`ZoneRenderer::share_light_grid`).
The scene's light list (the dynamic lights, and for characters and objects without a grid the nearest lamps) is
tested first against each light's radius squared, filled in on the CPU (`SceneLighting::light_reach`; a float product
rounds the same there), so a light out of reach costs a distance and one compare; its shadow is looked up only where
the surface faces it (`shaders/lighting.glsl` `add_modern_scene_light`).

## Light shadows

**Point Light Shadows** in both Options interfaces controls `display.light_shadows` independently of the sun
and moon. Modern's Low, Medium, High and Ultra presets choose 0, 4, 8 and 8 slots respectively. Undo Preset
restores the earlier value. Both Classic modes retain the saved settings and bind minimal shadow maps.
Switching back to Modern restores the chosen budgets.

Classic modes also use small placeholder targets for the water colour copy, edge fog, ambient occlusion and
bloom. Modern does the same for disabled AO or bloom. The depth copy stays full size for rings and particles.
A zone bloom effect can grow the chain before drawing and keep it until the next target rebuild.

Modern scene lighting keeps the player's light first. Other carriers must reach the lamp viewing distance. They
take the nearest available slots after reserving space for effects and up to eight local lamps (`game::carrier_light_value`):

- **The player's** comes from inventory. EQEmu ranks equipped items through the power source by light level,
  skipping ammo. The last top-level common item with light type 9 through 13 in the general slots replaces the
  worn winner only if brighter. Equal levels keep the first worn item. Unknown types contribute nothing.
  The light stays on the player's body when driving an Eye. Stock EQEmu sets a client's
  spawn light only when building the spawn packet, ignores the client's own SpawnAppearance type 5, and sends type 5
  only for NPCs, corpses, bots and mercenaries.
- **Every other carrier** uses its spawn record's light, changed by SpawnAppearance type 5. It follows the displayed
  body position and joins the nearby point-light list.

- The carried-light palette sets colour and radius; dynamic lights remain switchable. The local player's carried light
  keeps its dedicated shadow slot.

For viewer comparisons, `--stand` sets the camera six units above the highest visible, upward-facing ground
below the supplied position. A ceiling between floors can otherwise put the light inside solid geometry.

The zone's lights, the player's carried light and the spells cast shadows in the modern lighting
(`render/point_shadows.h`), so a torch does not light the far side of a wall. The classic renderer has no shadows.

- **Which lights:** each frame the lights within 360 units of the camera that light most round it are picked, by
  brightness x reach over distance: up to `display.light_shadows` (8), less the slots kept for moving lights (below).
  A light keeps its slot unless another scores half again better. The shadow fades in over a quarter second and out
  over the last quarter of the range.
- **The cubes:** each slot has a cube of six depth faces, `display.light_shadow_size` texels a side, holding each
  caster's distance from the light over its radius.
  - The face mapping is this client's own (+x, -x, +y, -y, +z, -z), a little over 90 degrees so the filter's taps stay
    on the face (`point_shadow_face` in `shaders/lighting.glsl`).
  - Casters within 3 units of the light (its lantern, the torch's head) are left out.
  - A character beside a zone light casts from half a unit on (`render::actor_shadow_near`), so whoever stands close to
    a campfire has a whole shadow (a human from about 2 units on; nearer, the distance slides back to 3 units). One
    that stands in the light keeps the 3 units, or its body would black out all round it; so do the lights that move,
    whose carrier holds things beside them.

#### Light shadows: static cubes and placed objects

- **Cached zone shadows.** A light gets a zone cube when it gets a slot. Animated cutouts such as the gears in
  Ak'Anon use the same texture frame for color, depth, sun and point shadows. A frame change refreshes the sun
  cascades. Each cached cube tracks just the cutouts in its reach. After new lights have taken their turns, stale
  cubes refresh in rotation within the usual budget. A waiting cube keeps its previous silhouette and fade.
  Single-level RGBA8 and small BC1 animations keep their cache when every frame has the same alpha. Preparing
  the zone decodes at most 512 × 512 texels per BC1 image for this check. Moving lights already draw every frame.
  - Two faces a frame (`kPointShadowFacesPerFrame`), one cube at a time: a cube is six passes over the zone, which in one
    frame was that frame's longest part. A new lamp's cube takes three frames, and its shadow fades in after the last
    face; the last of a group of new lights waits for those before it. Behind the loading screen a cube is drawn whole
    in one frame. A cube that is refreshed stays in use meanwhile, so for a frame or two its faces can show two moments
    of an animated cutout. A cube starts again at its first face when its slot goes to another light, and after a reset
    or a frame that was recorded but never run.
  - It draws the opaque chunks ("Culling" above) in the light's sphere, plants at rest. Each chunk's box is
    checked once against the six projected faces, including the overlap for filtering along an edge or corner.
  - The brightest score among lights sharing a shadow key competes for one slot. Each retains its own colour
    contribution. Keeping the slot preserves its original cube and fade when another member scores higher.
  - With characters, placed objects or animated scenery in a light's reach, they are drawn over the cache in the
    slot's live cube when its sphere can light the view. Outside the view, the live overlay and its copy can wait.
    Cache builds and refreshes continue. The next visible frame restores the previously touched rectangles or the
    entire cube if the cache changed. With no live casters the shaders read the cache.
  - **Copying back only what changed.** Each caster drawn into the live cube marks the texels its bounds can
    reach on that face, one texel more each way (`render::point_shadow_face_rect`, a rectangle a face). Outside
    those the live cube still holds the cache, so the next frame copies back only those rectangles before drawing
    (`PointShadowTouched`), and nothing when they are empty. The whole cube is copied when the cache was just drawn,
    when the slot is new, and after a frame was recorded but never run (`VkContext::abandoned_frames`).
  - **The cache as an occluder.** Once a cache is drawn it is read back to the host, one cube a frame, and cut
    into 32 x 32 cells a face, each keeping its farthest depth (`render::point_shadow_occluder`, on the frame's
    thread with either renderer, its time the frame section "light shadow occluder"; a 16-bit map's rows are compared
    as integers, about 0.4 ms for a cube of 512 texels a side, five times the texel-at-a-time loop's). A character
    whose padded bounding sphere lies behind that depth in every cell its box can reach, one cell more each way,
    would fail the depth test on every texel: it is left out of the live cube, and a slot left with no character
    (nor object or animated scenery) reads its cache, which is what the live cube would hold. The picture is the
    same to the bit. Until its read arrives, while a cutout in its reach waits to be redrawn, and while it is
    being refreshed, a cache hides nothing. Placed objects are not tested.
  - For animated scenery such as Ssraeshza Temple's turning rings, the cache contains only still geometry. The
    lamp keeps a list of moving chunks and their cube faces from the full motion bounds. They draw once over the
    live copy at the current pose. Carried and spell lights draw both kinds together. All three paths use the same
    motion rows as the scene and sun (`shaders/zone_motion.glsl`). Wind alone does not put plants in this list.
- **Placed objects:** doors and ground objects swing and come and go, so they are drawn like characters: when one's
  bounding sphere (`render/caster_bounds.h`) reaches a shadowed light's sphere, the slot goes live and the opaque and
  alpha-tested parts in reach are drawn over the cache.
- **Characters.** The client advances animations and evaluates attachment bones on demand for the particle lights
  before choosing GPU poses. Without directional shadows an offscreen character needs a GPU pose only within the
  shadow clip and the reach of a built zone cube or a moving light casting this frame. Both directional and light
  shadows sample animated cutouts at the same texture coordinates as the colour pass (`shaders/actor_surface.glsl`).

#### Light shadows: reading the cubes

The shaders find a light's shadow without searching (`point_shadow_at` in `shaders/lighting.glsl`):

- Each scene light carries its entry among the shadowed lights in `color.w` (`render::tag_shadowed_lights`, matching on
  position and reach).
- Each zone light carries a shadow key (`render::point_shadow_keys`: 1 + the first light in the same place, so stacked
  lights share a cube). Only the current zone's renderer stores keys.
- Each frame the CPU writes every zone light's entry, the first whose key is the light's (`render::LampShadowEntries`,
  a buffer per frame in flight beside the light grid), so no pixel searches the entries.
- The shadow is looked up only where the light reaches and faces the pixel.
- The lookup uses a slope-scaled normal offset and 3 x 3 filtered comparisons (see Shadows under Modern lighting).
- In the zone a blocked light loses its pool and MPL share. The baked vertex colour counts every light as unblocked,
  so it gives back what the light would have added, never below a third of it.

#### Light shadows: lights that move

The player's carried light and the spells' brightest have slots of their own (`render::dynamic_shadow_slots`):

- one for the carried light from 3 slots up, one for spells from 5, two from 7. The default 8 leaves 5 for the zone's
  lights; fewer slots all go to the zone.
- They are kept even when nothing shines, so a spell coming and going does not evict a zone light's cache.
- They match the scene's light list exactly (the shaders match by position): the carried light at chest height, then
  the spells in range scored as the zone's lights are.

With no cache, their live cube is drawn whole (zone chunks in reach and characters) every frame the light's sphere
touches the view, so they cost the most. Outside the view it is not drawn (`render::point_shadow_in_view`, with the
image's own camera shake and jitter): only the main view reads the cubes, and no pixel of it is in the light's reach.
The cube is drawn again in the first frame the sphere touches the view, before the scene reads it, so the picture is
the same.

The player is left out of its own light's cube. A spell's caster is unknown where the light is made, so a spell's cube
leaves out every character whose bounds hold the light. Characters and objects read them like any shadowed light.

Known gaps: plants' shadows from the lights stand still. Steady cost is about a quarter millisecond a frame with eight
lights at 1280 x 720.

#### Light shadows: a renderer module's

The Direct3D 12 module (`rhi::kDrawsLampShadows`) draws the zone's lights' shadows as Vulkan does, planned by the same
`PointShadows` (`render/lamp_shadow_plan.h`): which lights get a slot, a light's cube of the zone drawn once when it
gets one (the same chunks and pushes, `render::zone_point_reach` and `zone_point_face_runs` in
`render/zone_draw_plan.h`), redrawn when a cutout in its reach changes frame, the fade, and each zone light's entry.

- **The map:** the module keeps it between frames (`rhi::Effects::lamp_size`, `lamp_cubes`): 16-bit depth, a layer a
  face, the same count of cubes as Vulkan's. It is made again only for another size or count; a new device, or a
  frame that was not drawn, changes the renderer's shadow epoch (`Renderer::shadow_epoch`), and every cube is drawn
  again. A map there is no memory for is not asked for again at that size and count; the scene then reads a stand-in
  of one face at depth 1, so the lamps cast no shadows (as the log says) rather than a null view's 0, which reads as
  shadowed everywhere.
- **The caches:** `PortableZone` plans each new cache's faces (`rhi::Zone::lamp_faces`, cleared), the still
  casters alone, two a frame as with Vulkan (`PointShadows::next_cube_faces`, `LampCube::first_face`, `face_count`):
  a cube takes three frames and is read once its sixth face is drawn; behind the loading screen all six a frame, and
  the cover waits for the cube under way (`ZoneSettleFrame::shadow_builds`). The module draws them before the sun's cascades with Vulkan's `zone_point_shadow` shaders, its vertex
  shader built with clip y turned up (`HAILSTONE_CLIP_Y_UP`) so a face's rows lie as Vulkan's.
- **The live cubes:** a lamp with a character, a door or object, or an animated object's moving parts in its reach goes
  live, as Vulkan decides it (`PointShadows::set_live`; the characters asked after they are posed, the objects as
  placed this frame). Each frame its cache is copied whole into its live cube (`rhi::Effects::lamp_copies`, a depth
  image's whole subresources), then the zone's moving parts, the objects and the characters in reach are drawn over
  it face by face (`rhi::Zone::lamp_faces` without `clear`, `rhi::Objects::lamp_faces`, `rhi::Actors::lamp_faces`)
  with Vulkan's `actor_point_shadow` and `object_point_shadow` shaders, a character from its near distance
  (`render::actor_shadow_near`). A character out of view in a drawn cache's reach and the shadow clip is posed for it.
- **The lights that move:** the carried light and the spells' brightest take their own slots as with Vulkan
  (`PointShadows::set_dynamic`, from the lights the frame's light list holds). Each frame its sphere touches the
  module's view (`render::point_shadow_in_view`), the light's cube is drawn whole: the zone round it, cleared first, its
  animated parts at this frame's pose, then the objects and the characters, from `kPointShadowNear`, but its carrier or
  (a spell's) whoever it lies within.
- **The cache as an occluder:** once drawn, each cache is read back to the host, one at a time, as with Vulkan
  (`Renderer::ask_lamp_read`, `rhi::LampRead`): the module copies its six faces after the frame's drawing into a
  read-back buffer and gives them back in a later submit, once the GPU has finished that frame. The host makes them
  the occluder (`render::point_shadow_occluder`); a character behind it is left out of the live cube, and a lamp left
  with nothing else reads its cache. Placed objects are not tested.
- **The fires' lights:** when they change (`assets::refresh_fire_lights`), the slots of the lights changed are emptied
  (`PointShadows::refresh_lamps`) and the zone's light grid is built and uploaded again
  (`PortableZone::refresh_lights`, as Vulkan's `ZoneRenderer::refresh_light_grid`), the particles' lamps with it; the
  characters' and the objects' grids follow the lights each frame.
- **The readers:** the zone, the characters and the world's objects read the map where Vulkan's read it (t4 of their
  shadow views), with each zone light's entry in their light grid's table, a live lamp's naming its live cube; the
  grass and plants in their vertex shaders (t4 space1 of the flora's views; the map is in both shader-resource states
  while the scene reads it).

Unlike Vulkan, the whole cache is copied into a live cube each frame, not only what the last frame's casters touched:
Direct3D 12 copies a depth image's whole layers only, so a part would take a pass that writes depth, and a whole cube
at the default 512 texels is 3 MB (15 MB a frame with five lamps live).

## Water and lava

The modern water (`shaders/zone.frag` `modern_water`) draws on every water surface:

- **Classic zones:** a level, passable triangle (WLD 0x10, as every classic water and lava surface is) with a water
  region (WT, SL, VW, W2, W3) just under it and not just over it. Sand or a dock just under the water's top is solid
  and stays ground.
- **Classic, cut by a dry region:** the same material at the same height where a dry region cuts into the water (a
  zone line over the sea, as North Ro's to Oasis; the strip by a zone's edge; `render::classic_liquid_triangles`).
- **EQG zones:** the Water effect.

The renderer blends both EQG tile overlays and classic ground detail before copying the opaque scene for
refraction. Water keeps its dedicated depth map and casts no sun, point or shelter shadow, even when a
classic surface has an opaque source material. Lava keeps its authored shadow behavior. A custom water
environment takes precedence over the screen sky on both sheets and falls.

#### Water: the surface

- **Colour:** the texture's average (with 30 % of the texture itself), or the EQG effect's two colours (both black:
  the diffuse map's average).
- **Through the water:** the floor shows through, each colour absorbed with depth, bent by the waves.
- **Reflection:** a screen-space march over the depth copy (40 steps, 5-step refine), fading at the screen's edges,
  tinted by the EQG reflection colour and mixed in by Fresnel (0.02 at normal incidence). Where it hits nothing:
  - the sky as the frame drew it in the reflected direction, if on screen (`screen_sky`);
  - else the haze's horizon colour deepening overhead to the sky light's hue, with the sun's glow (`sky_reflection`);
  - an EQG water whose environment map is a "noswap" cube (kept by the original instead of its sky cube; about 100
    zones) reflects that map, converted at load to an octahedral 2D map (`assets::decode_cube_as_octahedral`; the
    game's cubes stand +Y up).
- **Waves:** twelve waves from 18 units down to half a unit, spread up to about 70 degrees either side of the wind (a
  light breeze without one; the wind's strength raises them), a few across it, each with its own phase.
  Slow noise bends the crests; ripples gather in drifting gust patches; each wave fades once under four pixels long,
  so the sun's glint breaks into glitter rather than a grid.
- **Foam:** drifting patches appear where the floor rises towards the surface. The depth band widens from 4 to 10
  units with the pixel footprint and fades out between 1500 and 3000 units from the eye. The slope calculation
  ignores depth changes across foreground silhouettes so a character in front of a flat pool stays clear of foam.
- **Falls:** an EQG water surface steeper than about 53 degrees is a thin sheet running down (`falling_water`):
  rippled by the effect's two scrolling normal samples, streaked by its diffuse map, Fresnel-reflecting.
- **Edges and below:** a soft edge over the last half unit of depth. From below, the sky and sun show through Snell's
  window (a cone about 97 degrees across); outside it the surface mirrors the water.

#### Water: under the surface

Modern, with shadows on:

- **Water map:** for a zone with water, `render/cover_map.h` draws the water surfaces from straight above into the
  shadow map's sixth layer (`kWaterLayer`) whenever the cover map's view changes ("Culling"). Shaders read it
  (`water_depth` in `shaders/lighting.glsl`) to know how deep any point lies.
- **Caustics:** the sun's light is absorbed with depth and gathered into a drifting web of bright lines
  (`underwater_light`): 0.3 between the lines, up to about 4 times on them. The sky's light fades with depth too.
  Covers zone geometry, characters and objects.
- **The water round the camera:** in a water region the haze becomes the water (`render::set_underwater`): a
  blue-green medium as thick at every height, reaching 220 units, absorbing red first, then green, then blue. The
  open water behind everything is filled by `ZoneRenderer::draw_backdrop` (`shaders/underwater.frag`).
- **Shafts:** `underwater_shafts` marches 8 jittered steps along the view, lit through a slow pattern on the surface.
  Past the water map's reach the surface is taken as level.

#### Lava and waterfalls

Lava (`modern_lava`) draws on:

- the classic LA surfaces;
- EQG RegionLava (and Lava2) whose texture is fire-coloured or whose name says lava, magma or molten (the class also
  draws energy, slime and mist, which keep their own colours and glow);
- harbingers' RegionLavaH walls (its Fresnel bias of 1 makes the original opaque; the diffuse map is molten rock).

Heat comes from the texture's brightness, churned by slow noise drifting with the flow; molten parts glow red to
yellow, past white so they bloom, and the crust is lit as rock. A RegionLava class's crust mask (Diffuse0's alpha) still marks its molten
layer.

Waterfalls (RegionWaterFall, modern): the class reads colour and alpha at two scroll rates, so its colour often fell
where the texture is clear; it is taken where the texture shows (weighted by its own alpha, else the texture's
average), with a faint sky sheen at grazing angles.

EQG textures with a `<texture>.txt` sidecar (frame count, ms a frame, the frames) animate on the zone's clock
(`eqg::parse_texture_animation`). A heightmap tile with no DAT layers (scorchedwoods has one) takes the base
ecosystem of the nearest painted tile; the original leaves a hole there.

## EQG surface maps

Held and dropped EQG equipment share the normal, specular and environment calculations in
`shaders/equipment_surface.glsl`. The object renderer reads ordinary opaque, Alpha and Chroma materials from the
model's texture source. A missing native normal falls back to the texture pack or the mesh normal. A missing
environment map removes only the reflection. Packed maps keep their blue glow in both lighting modes and use
alpha for gloss in modern lighting. The object renderer packs shininess and gloss as half floats and the clamped
reflection weight as eight bits. Classic objects retain their time-of-day brightness. `AddAlpha` actor and object
materials keep their authored unlit, unfogged state in both lighting modes.

#### EQG surface maps: zone materials

EQG zone materials of the opaque, Alpha and Chroma classes name a tangent-space normal map (`e_TextureNormal0`,
uncompressed A8R8G8B8 `_n.dds` files) and, by their shader, a specular or reflective term. The classic renderer uses
the normal map only with bump mapping on, for its multi-pass lights. Modern lighting always uses them
(`shaders/zone.frag` `mapped_normal`, `surface_shine`):

- **Normal map:** uploaded as data (not colour). The frame is the mesh's own tangents ("Mesh tangents"), or the
  screen derivatives' where a triangle has none. Green runs along +v, as in Direct3D's maps.
- **Specular** (shader names holding `CBS`, `SB`, `GB` or `Full`, and the packed `CBGG1` class when its map loads): a
  Blinn-Phong sun highlight at `e_fShininess0` (40 when unset), as strong as `e_fGloss0` (0.2), in the vertex's share
  of the open sky.
- **Reflection** (`CE1`, `CBSGE1` with `e_fEnvMapStrength0` > 0, read doubled): the sky (`sky_reflection`) in place
  of the material's environment map, weighted by Fresnel.

#### EQG surface maps: packed maps

The `CBGG1` / `CBSG1` classes use a packed surface map; `CBSGE1` adds environment reflection. Channels (confirmed by
the player's compiled `SkinMeshCBSG1` and `SkinMeshCBSGE1` shaders):

| Channel | Use |
|---|---|
| RG | tangent normal's direction, Z fixed at 0.9 before normalization |
| B | added to ambient illumination (glow mask) |
| A | replaces `e_fGloss0` for the specular term |

- The diffuse colour times the glow mask is added after the weather, independent of baked light, sky share and
  shadows: HDR headroom 2.5 in modern lighting (`render::kParticleGlow`), 1 in classic.
- A missing surface map supplies no packed normal, glow or gloss.
- Native `CB1` and `CBS1` shaders keep full RGB normals, even where an item shares one map across packed and ordinary
  materials.
- The legacy `CBGGE1`, `CBE1` and `CBSE1` names select `CBSGE1`'s render class; the material metadata keeps the
  original name.

#### EQG surface maps: equipment environment maps

Equipment environment maps, cubemaps or 2D sphere maps (the cleric epic shield's pearl map), become octahedral
textures for the actor renderer. Sphere-map coordinates follow the native `SkinMeshCBSGE1` vertex shader. A malformed
cubemap is rejected, not read as a sphere map.

#### EQG surface maps: actor MPL, waterfall and lava materials

- **MPL:** keep their separately scaled coverage texture and modulate diffuse RGB per component
  (`saturate(2 * diffuse * coverage)`); alpha stays separate. A missing optional coverage texture keeps the diffuse
  colour.
- **WaterFall:** colour and alpha scroll independently.
- **Lava:** keeps both scrolling diffuse layers and the shared normal map sampled at both coordinates; the primary
  alpha blends its lit colour against the bump-lit secondary.
- **Lava2** on actors, including NPC bodies, samples the rock colour, its alpha mask and its normal at the
  original mesh UV. The lava colour scrolls by Slide1 and its separate normal scrolls by Slide2. The rock alpha
  weights the lit rock and its inverse weights the bump-lit lava. Tirranun and the Lava Spider Queen use this material.
- Over an MPL coverage map a lava material keeps its second layer, the two sharing one slot
  (`render::actor_lava_surface`).

In classic lighting the native surface map is read for glowing parts and the lava effects. These effects use
the display clock, wrapped at 100 seconds.

#### EQG scenery detail and water maps

Zone surfaces with MPL coverage use the actor color rule on scaled base UVs, keeping diffuse alpha, normal maps
and the depth pass independent. A missing map or full-bright inspection keeps the original diffuse. RegionTerrain
and heightmap blends retain their own rules. Water uses the sky unless it has a dedicated noswap cube. Only that
cube and the water normal need the zone's loose-file and WaterSwap fallback. Water and RegionLavaH sample
their wave normals as linear data. Authored mip levels stay intact. Without a separate diffuse texture the
normal occupies one shared slot.

Heightmap tiles with identical final images share a texture slot. The renderer checks after tile borders and
texture pack overrides, comparing dimensions, format, use and every mip byte. Color and linear blend weights
keep separate slots. A matching tile can reuse a slot even when the descriptor array is full.

#### EQG surface maps: additive zone surfaces

- Modern lighting multiplies every EQG `AddAlpha` zone surface by 2.5 for bloom (Forgotten Halls' crystal beam and
  rays are such surfaces; its geode particles are only the motes); classic keeps their texture-direct intensity.
- The full-bright view (`--lighting none`) skips the gain.
- Opaque EQG materials and WLD additive materials are not brightened.

Apart from the packed glow mask, classic lighting keeps its diffuse-by-lit-colour surface path.

#### EQG surface maps: Hero's Forge and attachments

Hero's Forge and held attachments carry their own EQG surface properties, supplied layer overrides included, into the
actor renderer.

- Native maps use the RGB or packed tangent reading their material class selects, with EQG zones' +v convention.
- Texture-pack normals keep their BC5 RG reading and remain the fallback when a native map is absent.
- Reflection uses the material's environment DDS (cube or sphere); an absent or invalid map supplies none.
- Held EQG items qualify texture slots by the equipment archive, including reflection maps and the diffuse
  frames shared with dropped items. Texture packs still match the original file name. Reversing the order
  that archives open keeps the same authored reflection when each archive supplies its own map.
- The base shader's known specular/reflective classes select the effect; a layer's parameters do not invent a new
  shader class.
- Surface records go in one bounded table per frame in the actor's lighting buffer. Push constants stay 128 bytes; no
  descriptor bindings are added.
- Ordinary WLD and Luclin surfaces keep their diffuse path, animated texture frames and attached WLD clouds.

#### EQG surface maps: alpha-to-coverage

Alpha-tested materials (trees, grass, fences, Chroma/Masked) draw in the opaque pass with alpha-to-coverage when the
scene is multisampled (`shaders/coverage.glsl` `kAlphaToCoverage`). The alpha test becomes a ramp about one pixel
wide, capped at 0.05 of alpha so far minified textures leave no specks against the sky.

- **Zone colour and depth shaders** turn the ramp into a sample mask, intersected with the LOD fade's mask, and leave
  fixed-function alpha-to-coverage off: combined with shader sample-mask output and discard it made terrain vanish on
  a Radeon RX 9070 XT. Both passes share the coverage helper, so cut-out edges match with the depth pre-pass on.
- **Actor and object shaders** write the ramp as a sample mask too (`actor.frag`, `object.frag`), with
  fixed-function alpha-to-coverage off, for the same reason: their shaders discard, the other half of what failed on
  the RX 9070 XT. No pipeline turns the fixed-function state on (`tests/depth_prepass_test.cpp`).
- **Item previews** use a separate actor shader with the same mask, and store alpha 1 in the covered samples (no
  squared coverage on resolve). Switching or clearing a subject removes its mesh from the preview renderer
  before the address can be reused. The GPU keeps the old buffers until submitted frames finish. Armor Dye
  keeps the camera orbit when only the colours change.

## Modern lighting

`render/scene_lighting.h` (`daylight`, `make_scene_lighting`) and `shaders/zone.frag`, `actor.frag`, `object.frag`:

- **Daylight**: the sun follows the sky's path (Sky: up at 6:00 in the east, 55 degrees over the south at noon, down
  at 18:00 in the west), its colour from the elevation through an air-mass model (white overhead, orange to red
  low), up to 3.2 at noon.
  - By night the moon (`render::moon_direction`) gives `render::kFullMoon` (0.2-0.36) when full and up, falling
    with the phase (0.125 + 0.875 x the lit part squared), red under the blood moon. It lights the night ambient by as
    much.
  - With the moon down: no direct light, more starlight.
  - A sky/ground hemisphere ambient: by day the sky model's own light (Sky), by night a dark blue floor.
  - Indoor zones (time types other than 1, 2, 5): no sun, a dim neutral ambient.

#### Experimental daylight fill

Set `display.daylight_fill=1` in hailstone.ini before loading a zone or use
`--daylight-fill` in the viewer. Compare the shaded timber and paving with
`--zone qeynos2 --pos 0 0 300 --stand --look 35 3 --time 12 --lighting modern`.

Outdoors in modern lighting, this warms direct sunlight and adds a cool sky contribution
and a warmer ground reflection to the existing hemisphere lighting. It estimates reflected
light from the sun's colour and elevation. It does not sample nearby materials. The effect
fades at the horizon and as storms strengthen. It skips indoor zones, underwater cameras and
nighttime. Sheltered areas within an outdoor zone still follow the mesh's existing sky weights.

Four extra shadow comparisons soften the two nearest sunlight cascades. They fade before
the third cascade and contribute less where Local lighting and soft shadows already uses
a wide filter. The option also works with shadows off, with only the lighting changes.

#### Modern lighting: zone geometry and characters

- **Zone geometry**: the WLD vertex colour, the special ambient and the per-vertex lights.wld sum (the classic MPL
  term) add in display values, converted after the sum, so interiors keep their builders' brightness. The vertex
  alpha (the classic region shader's sky share) weighs the hemisphere ambient and the sun.
- **EQG terrain sidecars:** binary EQG terrain also takes its mesh's `.lit` sidecar, alpha included; without it older
  TER meshes were opaque white (no indoor light, full sun). This loader fix applies in both lighting modes; zones
  without sidecars keep their terrain colours.
- **Also:** plants wrap the sun's light; dynamic lights are added per pixel, shadowed (Light shadows).
- **Characters and placed objects**: the hemisphere ambient, the sun (wrapped for bodies), the special ambient and
  the zone's lights near the camera per pixel, never below a small floor, plus the ambient probe (below).
- **Character select and creation**: modern lighting adds a key light (`game::char_select_key_light`): a warm,
  unshadowed point light on the camera's side, above the head and to the left, as far out as the race's camera.
  Without it the model in clz's tree shade read nearly black. Not the original's (the sun alone). A scene of
  Hailstone's own scales its colour (`key`, below).

#### Modern lighting: baked colour in linear light

- **Tinted baked light** (`baked_to_linear` in `shaders/lighting.glsl`): the zone's baked colours were tinted on a
  display; converted channel by channel they grow far too saturated in linear light, so 70 % of the conversion scales
  the colour by its grey's and 30 % converts it as is.
- **Uncoloured meshes**: a zone mesh whose vertices are all the loader's opaque white (an EQG placement without
  lighting data) takes no baked light in modern lighting, only the sky, the sun and the lights, as doors do.

#### Modern lighting: night and the baked colour

The vertex colour holds the builders' ambient, sun and lamps; left whole (as classic does) it lights every surface
evenly at any hour. The modern light splits it per pixel:

- **Lamps' part:** what the zone's lights give the pixel as `game::point_light_term` weighs them (less what their
  shadows block).
- **The rest:** the remainder, never below a third of it.

`Daylight::baked` and `baked_lamps` (the scene block's `sky.w` and `ground.w`) scale the two:

| When | Rest (`baked`) | Lamps (`baked_lamps`) |
|---|---|---|
| Day | 1 | 1 (the day looks as baked) |
| Night (falling from the sun 15 degrees up to 6 below the horizon) | 0.3 (0.45 under a high full moon) | 0.35 |
| Indoors (the baked colour is the only light), any hour | 0.5 | 0.7 (moody, still playable) |

The half MPL term falls with the lamps' part, so no lamp counts three times (baked, MPL, pool). A storm takes up to
a quarter more off the rest.

#### Modern lighting: ambient and baked lamp light

Two sliders (Options; Hailstone's own, percent, 100 by default and as above) darken the night and the dungeons
(`render::daylight`'s `ambient` and `baked_lamps`, `render::haze_ambient_scale`, `ClientApp::scene_lighting`):

- **Ambient Light** (`display.ambient_light`): the fill light that keeps the dark readable.
  - Indoors: the hemisphere ambient and the baked colour's rest (0.5).
  - Outdoors by night: the starlight floor and the baked colour's rest (0.3, 0.45 under the full moon).
  - Everywhere: the special ambient (the zone's global ambient, the vision floor's grey) and the floor under
    characters and objects.
  - The haze's colour, indoors and by night: the haze is lit air, and left whole it turns the dark distance grey.
- **Baked Lamp Light** (`display.baked_lamp_light`, 0 to 300 %): how strong the zone's lamps are.
  - The baked colour's lamps' part indoors (0.7) and by night (0.35), and the half MPL term with it.
  - The same lamps as real lights, at any hour (`Daylight::lamp_light`): their light on characters and objects (the
    zone lights in the scene's light list, after the dynamic ones) and their pools on the zone (`vision.w`), so a
    character under a lamp matches the wall beside it. Carried lights and spells are left as they are.
  - Above 100 % the lamps light their rooms more than the builders baked (`render::kMaxBakedLamps`).
  - The special ambient is scaled before `ZoneRenderer::set_scene_light`, which the zone shader takes it from.
- **Carried Light** and **Carried Light Reach** (`display.carried_light`, 0 to 300 %; `display.carried_light_reach`,
  25 to 200 %; `game::scaled_carried_light`): the colour and the radius of every carried light, the player's and other
  carriers' alike (a torch reaches 65 units, the brightest light values 125 and 135). At 0 % strength none is made;
  the player's light's shadow cube follows its scaled radius.
- **Carried Light Stacking** (`display.carried_light_stacking`, 0 to 100 %, 0): lights add where they overlap, so a
  crowd of torch carriers lit a spot as brightly as all their torches together; by default only the brightest counts. The carried lights go first in the
  scene's list (chosen apart from the other lights) and `SceneLighting::carried` says how many; each pixel takes the
  brightest of them plus this share of what the others add (`add_scene_light`, `carried_light_total` in
  `shaders/lighting.glsl`). The same rule applies to smoke and dust lit on the CPU (`ParticleLight`). Lamps and spells
  still add independently.
- **Lamp Light Distance** (`display.lamp_light_distance`, 100 to 1500 units, default 600) measures the distance
  from the camera to each lamp's sphere. Characters and objects use the zone's light grid at the shaded pixel
  within that range, with the same shadow keys as the terrain. They take only dynamic lights from the scene list
  when the grid is present. Lit particles use the same cells at their centres, with no shadow sampling.
  Plants and views without a grid retain the 128-light scene list. At zero Baked Lamp Light the list skips static
  lamps, leaving room for effects and carriers. The zone's own surfaces still use the grid at any distance to
  separate baked lamps from the rest of the vertex colour.

At 0 both, only the sun, the moon and the sky it lights, the lamps' pools, carried lights, spells and the lightning
light the scene (infravision and ultravision have strengths of their own, below); a moonless night without a light
is black. The day is the same at any setting. Classic and smooth classic lighting ignore both.

#### Light tweaks

The Lighting page's **Light Tweaks** dropdown (above Ambient Light; `app/light_tweaks.h`) sets the light sliders
together: Ambient Light, Baked Lamp Light, Lamp Light Distance, Carried Light, Carried Light Reach, Carried Light
Stacking, Infravision Strength and Ultravision Strength. It saves nothing of its own: it shows the first preset the
sliders match (display option `light_tweaks`), or Custom once one is moved off them.

| Preset | Ambient | Baked lamps | Lamp distance | Carried | Reach | Stacking | Infravision | Ultravision |
|---|---|---|---|---|---|---|---|---|
| Default | 100 % | 100 % | 600 | 100 % | 100 % | 0 % | 100 % | 100 % |
| True Dark | 40 % | 300 % | 700 | 90 % | 80 % | 0 % | 10 % | 10 % |

A new preset is a row of `kLightTweakPresets`; the dropdown's names come from it (`option_choices("light_tweaks")`).

#### Infravision and ultravision strength

The original raises the ambient (and the special ambient's floor) to infravision's (65, 50, 50)/255 or ultravision's
(80, 80, 120)/255 in place of the plain 0.08 grey (`game::update_sky_weather_and_fog`). `display.infravision_strength`
and `display.ultravision_strength` (Options, Infravision Strength and Ultravision Strength; Hailstone's own, percent)
ease that floor from the plain one (0 %, as without the vision) to the original's (100 %, the default, computed
exactly as before). Every lighting mode takes it: classic through the ambient and special ambient, modern through
the raise (`SceneLighting::vision`) and the special ambient.

#### Modern lighting: the ambient probe

`render/ambient_probe.h` averages the zone's vertex colours round the player (24-unit cells, two cells each way,
eased over half a second; `SceneLighting::probe`). Characters and objects take the baked light as the zone keeps it
(`Daylight::baked`), their sky light scaled by its share there (at least a quarter), so a character indoors does not
stand out bright against the walls.

One probe serves every character and door in view (the player's place). At character select and creation it is the
model's place.

#### Modern lighting: armor minimum brightness and dye boost

Hailstone's own, both off by default (Options → Graphics, Lighting: Armor Minimum Brightness, Dye
Boost).

- **Why:** the original lit characters with their own ambient, sun and up to three lights, clamped to 1, without the
  zone's vertex colours (`RenderEffects/SPL/SkinMesh*.fxo`). The source of the ambient is unknown. Hailstone lights
  them with the baked light where they stand (the ambient probe, above), a quarter of full light in the Bazaar's
  market hall. In linear light that leaves bright skin readable, but a dark dye (50, 25, 25) falls nearly to black,
  and the haze's faint grey then outweighs it.
- **Armor Minimum Brightness** (`display.armor_min_brightness`, 0 .. 50 % of white): how dark worn armour may be
  shown. The shader blurs the armour's colour (a mip three levels above the smallest, 4 x 4 texels across the texture,
  times the dye) and multiplies it by the light; where that is darker in luminance than the level, the light grows
  just enough to reach it (`armor_brightness_gain` in `shaders/actor.frag`, `render::armor_brightness_gain`), at most
  32 times. The blur keeps the piece's pattern and lets its darkest lines stay darker; a dark piece next to a light one
  gets more help. Modern lighting compares in linear light, before haze and tone mapping, the level converted from
  sRGB; classic in its own sRGB values. Where light already shows the armour brighter, as in daylight, nothing
  changes; in shade under the level the armour sits at it, so its shading flattens there.
  `assets::Material::armor` marks the pieces: a classic model's armour-slot material with an armour variant on, its
  helm and robe. On a Luclin model (`assets::luclin_armor_piece`, set as each material is swapped in): a piece with an
  armour variant on, whole when it has no tint layer (plate and Velious armour on a Luclin body are one texture), a
  helm included; and a variant-00 body piece with a tint layer, whose alpha says how much of each texel is clothing.
  At partially transparent edges only the clothing contributes extra light, in proportion to its coverage.
  Attached armour models are marked whole (`assets::armor_attachment`: the `IT<number>` pieces, such as a Luclin body's
  plate and chain breastplate, shoulder pads and bracers, and helms; hero's forge pieces too), and so is a classic
  model's helm item. The classic Luclin hair and beards are `IT<number>` models too, but come through
  `game::ActorEnv::attach_feature`, which never marks armour. Bare skin, faces, hair, beards, facial attachments and
  held weapons are left as they are. EQG body models' own materials are not marked.
- **Dye Boost** (`display.dye_boost`, `render::boosted_dye`): an armour tint darker than this share of mid grey
  (128) in luminance is scaled up to it, its hue kept, at most four times and no channel past 255.
- The push block's `material.w` carries the part's flags (`render::actor_part_flags`): bit 0 the fog range, bit 1
  armour. The level travels in `SceneLighting::to_light.w`. The model viewer takes both options in its default
  classic lighting and with `--lighting modern`.

#### Modern lighting: indoor follow-up

Open, from the Forgotten Halls comparison:

- The restored EQG terrain sidecar removes broad sunlit bands and restores lamp pools, but the hall is darker overall;
  shade in `draniksscar` darkens too (`qeynos2` unchanged). The indoor baked-light balance still needs visual tuning
  before this is a finished lighting pass.
- A reference player's carried light and vision can brighten the floor too; a comparison needs the same position,
  hour, lighting options and player-light state before those formulas change.

#### Modern lighting: spell light

`game::particle_lights` picks up to eight spell lights. Projectiles can add six more. The camera's position,
the brightness and the reach of each light decide which ones stay. Turning in place does not change that choice.
A light outside the view can still reach the scene. Equivalent bursts keep their separate colours and share a
single shadow cube, leaving the next cube for another target. Lamps need no shadow cubes when both their direct
and baked strengths are zero. This leaves the zone's baked colour calculation and moving shadows in place.

- **Which emitters glow:** additive ones, unless the texture is smoke, dust, rock, cloud, water or darkness;
  alpha-blended ones whose texture is fire or energy (flame, fire, flare, explosion, electric, spark, glow and the
  like).
- **Position and weight:** one light per emitter at its particles' centre, weighted by opacity and size. Emitters
  within 12 units merge. When 24 groups have formed, a spatial index tracks their moving centres. The first
  group in reach still wins when several overlap.
- **Visibility:** hidden particles, fully faded or collapsed sprites and textures that have yet to upload or
  failed to load contribute nothing to the centre, spread or light budget. Particles outside the view can
  still light nearby surfaces.
- **Colour:** each particle's tint times the texture's average colour, weighted with the same opacity and size
  as its position. WLD animations use the current bitmap of each particle. EDD flipbooks share one atlas colour.
  A black or fully transparent bitmap gives off no light.
- **Strength and reach:** follows how much of the effect is alive; 40 to 100 units as the particles spread.
- **Actor effects** use the same calculation, with up to **Character Effect Lights** (`display.character_effect_lights`,
  0 to 32, 32) EDD lights and as many WLD cloud lights before the shared scene budget is selected. They follow the
  posed model or item and obey `/dynamiclights`. A crowd's weapons can give more, so `game::EffectLightPicker` keeps
  the set steady from frame to frame: a light picked last frame keeps its place over a newcomer up to 1.5 times as
  strong, and a light that joins or leaves fades over a quarter second (up to eight that leave are drawn while they
  fade, beside the picked ones). Without that a weapon's glow at the edge of the set flickered in and out as the
  scores jittered. The cap was four until a busy Bazaar showed a red weapon's glow lit only from a step away; 32 with
  the fading lights, the spells', bolts' and moving fires' stays inside the 128 scene lights.

#### Modern lighting: shadows

`render/shadows.h`, `render/vk_context.h`: four cascades out to 1200 units (mostly logarithmic splits), each an
orthographic view of its slice's bounding sphere snapped to whole texels, in a D16 depth array (D32 where the GPU
cannot filter D16). Drawn by
`ZoneRenderer`, `ActorRenderer` and `ObjectRenderer` `draw_shadow` (opaque and alpha-tested parts, no face culling;
the zone with slope-scaled bias).

With Vulkan the array is held only where something is drawn into it: in the outdoor zone types (1, 2 and 5) and in
zones with water, whose layer it also carries. Elsewhere a 1-texel placeholder is bound, as with Shadows off
(`render/sun_shadow_need.h`, `VkContext::need_sun_shadow_map`). It is let go only behind the loading screen, and made
again before the first frame of a zone that needs it. A `scene:` log line written meanwhile says
`(not needed now)`.

A renderer module does the same through `rhi::Effects::let_go` (`render/sun_shadow_need.h` `module_let_go`): while
the loading screen covers a zone change, the host names its sun atlas where the zone needs none, and its copy of the
opaque colour where the modern lighting has no water to read it (Vulkan's `VkContext::set_water_copy`). The Direct3D
12 module lets each go once, after the GPU is done with it, unless that frame still uses it, and logs `let go in this
zone`; a frame that needs either makes it again. Where the module draws the zone as draws (no `PortableZone::has_water`),
both are kept. Its atlas is 16-bit depth where the device can filter it, as Vulkan's array.

Sampled with a 1.5-texel normal offset and a 3 x 3 filtered comparison (taken as four bilinear lookups,
`shaders/shadow_filter.glsl`, after Castaño 2013), fading over the last 15 %, it multiplies the sun term. The light
cubes use the same filter.

A zone caster without an alpha test (`ZoneRenderer::shadow_is_solid`) is drawn into the cascades, the cover map and the
water map with no pixel shader: `zone_shadow.frag` would keep every texel, and without it the card writes depth without
launching a wave. The lights' cubes keep one pipeline, as their shader writes the depth.

Each cascade's casters are drawn only inside a scissor (`ShadowCascades::scissor`, `VkContext::set_shadow_scissors`):
the rectangle of the cascade's map that the view can read. It is the rectangle round the slice's eight corners (the
view's edges widened by the temporal upscaler's jitter; the first cascade also from the camera on, for the air's
light in `zone.frag` and the isometric camera's view short of the player), grown by the read margin
`kShadowReadMargin`: the 1.5-texel normal offset, the filter's lookups up to one soft-edge step (at most 2.3 texels)
away, and the 1.5 texels a bilinear lookup reaches. The map round the slice's bounding sphere is square and the slice
is not, so the scissor holds about half of the texels (in a forest the casters' shader runs fall to 48 %); the rest
keep the clear value, and no shader reads them: only the zone, characters, objects, plants and lawn look the sun's
shadow up, each at a point of the view (the water's mirror reads no shadow). The fit, the texel snapping and the
views are unchanged, so the texels read hold the same depths. The casters are also culled by the view cut down to
that rectangle (`shadow_rect_view`), so a chunk, character or object whose texels would all be thrown away is not
drawn. The cover and water maps take their whole layers.

#### Modern lighting: ambient occlusion

`shaders/ao.frag`, `shaders/ao_kernel.glsl` (the curves, fades and `ao_normal_left`), `shaders/ao_share.glsl`,
`render/ao_view.h` AoView: after McGuire et al.'s scalable AO, on the resolved depth.

- 12 samples on a spiral within 4 world units (more smears the ground under characters; at most a tenth of the
  screen height), turned by a 4 x 4 ordered pattern. A sample's weight falls off towards the edge of the radius as
  1 - a^8 (`ao_tone_weight`), and it takes its horizon above the surface; an angular bias of 0.1 keeps almost
  coplanar samples from shadowing themselves.
- Close up, the kernel's radius shrinks to the pixel cap's world size, so near samples cannot over-darken. Within 12
  units of the camera the AO fades out, to none at 4 (`ao_close_fade`): up close the kernel finds each fold of a
  low-poly face that its smoothed normals hide and draws dark lines. The cost: no contact shading on surfaces that
  close.
- Normals come from two pixels on each side of the pixel (`ao_normal_left`, after Wu's two-pixel comparison): on a
  plane the depths on each side fall on a line through the pixel, and the side that fits is taken. It leaves fewer
  light or dark specks along depth edges than one neighbour on each side.
- The spiral's samples outside the picture do not count as open sky. Their weight is left out of the sum and the rest is
  scaled up by `ao_edge_fill`, at most three times (`kAoEdgeMaxFill = 3`), so a few samples inside the picture cannot
  decide the whole term.
- A far fade tied to the haze (`ao_far_fade`): it ends at the haze's length, or at the far plane with no haze, never
  past 1200 units (`kAoFadeMaxEnd` in `render/ao_view.h`), and starts at half of that, on top of the close fade.
- Soft corners (`ao_tone_spiral`): a turn's mean occlusion per sample goes through `ao_tone_curve` (slope
  `kAoToneSlope = 3` at no occlusion, much gentler than the earlier intensity of 12; a steeper one would show the 8-bit
  steps and the pattern) and a bounce
  term (`ao_tone_bounce`, one grey for every surface, `kAoBounceAlbedo = 0.3`, after Jimenez et al. 2016) for light
  bounced between the surfaces round a crease; the result is scaled by `kAoDarkness = 1.3`. An open corner of floor
  and tall wall gets a soft grey shade at the foot (the spiral's calculated visibility at 0.1, 0.5, 1 and 2 units from
  the wall: 0.46, 0.58, 0.69 and 0.86).
- AO darkens ambient light only, plus a fixed share of direct light (`kAoDirectShare = 0.6`). The share of the light a
  pixel may have darkened travels in the scene image's alpha (`shaders/ao_share.glsl`): 1 the whole pixel, 0 none of
  it. An opaque pixel of the lit scene shaders (`zone`, `actor`, `object`, `flora`, `lawn`, through
  `ao_light_share`) writes `(0.6 + 0.4 x ambient / total) x haze transmittance x lit luminance / shown luminance`:
  the share of ambient light in the total, direct light's 0.6 on top, what haze and the water's absorption let
  through, and less where highlights or glow make the shown pixel brighter than the lit surface. A surface that
  gives its own light (unlit, lava, the water that copies the floor) writes 0. Blended and additive draws lower the
  alpha by their cover (alpha blend with `ZERO / INV_SRC_ALPHA`): a blended draw by its own alpha, an additive one
  (`fire`, `spell_fx` and the additive passes of the lit shaders) by `ao_added_cover` of its colour (luminance /
  (luminance + 0.15)); ground overlays keep it (`ZERO / ONE`). The shaders know their pass from the specialization
  constant `kScenePass` (a uniform with OpenGL): 0 opaque, 1 blended, 2 additive. The zone fog multiplies it by what it
  lets through (`ZERO / SRC_ALPHA`). With SMAA's calm distance on, the share of the zone's far ground and buildings is
  negative, in steps of 1/64, as its mark: the size is the share, and the fog leaves the alpha alone (SMAA, "The calm
  distance"). The post pass, and `temporal_prep.frag` under a temporal upscaler, averages the
  4 x 4 block weighted by depth and does `c *= mix(1.0, ao, alpha)` before exposure. The post pass uses `depth.z`
  for the start of fused zone fog when enabled, and in the calm distance's build for where the edge's fog begins. The
  fog dims the AO share just as the separate pass does.
- Each AO texel is one 32-bit word (`shaders/ao_pack.glsl`): the term in the low 8 bits, as an R8 target would hold
  it, and the depth under it in the upper 24 (the float's exponent and 16 mantissa bits, rounded; 0 no surface). The
  4 x 4 average (`shaders/ao_blur.glsl`) reads the block with four `textureGather` calls from that one image, aimed
  at the corners the 2 x 2 texels share; clamp-to-edge addressing repeats the border texels. The depth keeps its
  value to 0.0008 %, far inside the weight's 2 % falloff. The image is an integer one, so a 1 x 1 float target stands
  in where the post set or frame generation binds a float texture that is not made.

Horizon AO uses the same packed output and half-size filter as spiral AO. Its horizon search samples full-resolution depth directly, so it skips the depth mip pass. Its visibility goes through the same bounce and darkness (`ao_tone_horizon`, 1.3) without the old gain of three (it multiplied by the intensity times 0.25), which turned ordinary corners black: at a corner of floor and tall wall the calculated visibility at 0.1, 0.5, 1 and 2 units from the wall is 0.51, 0.62, 0.77 and 0.96, where it was 0.15, 0.37, 0.52 and 0.94. Its solid falloff starts at half of the squared radius instead of a fifth (the grass falloff stays at a fifth). Temporal upscaling applies AO before indirect light and keeps reactive edge dilation independent of AO resolution.

**Ground shade** (`shaders/ground_shade.vert`, `ground_shade.frag`, `ground_shade.glsl`, `ground_shade_hull.glsl`, `render/ground_shade*`): with
AO on, Vulkan and Metal draw a soft shade on the ground under characters. They draw into a map the size of the AO
image. The AO pass reads the map at binding 2 and multiplies it into the term. The model is two spheres in the body over level
ground, sized from the body's rest box and posture: it reaches four sphere radii from the feet, fading from 60 % of that
reach, and lies only on surfaces near the feet's height. Its strength is fixed at 1, and the AO's close and far fades do
not apply to it, so characters also stand on the ground indoors and up close. At most the 128 nearest shades in view are
drawn, fading out from 120 to 150 units. There is none for the dead or for riders (their mount has one). It is drawn
only when AO is on and at least one shade is in view; without its shader files a log line says so and no shade is drawn.
Each shade is drawn over the octagonal prism its reach lies in (`shaders/ground_shade_hull.glsl`): 84 corners, 16 side
triangles and two caps of six. Every face of the prism lies half an AO texel, taken at its far end, beyond what the shade
can reach. Only the faces seen from inside are drawn, so a shade covers each pixel once, also with the eye inside the prism.

**Other renderers and limits.** Direct3D 12 and OpenGL apply the same share from the scene's alpha (all of this except
the ground shade). OpenGL with MSAA uses the colour's alpha as coverage (`kAlphaToCoverage`): there an opaque pixel
keeps about 1, so its AO still darkens all light as before. Contact shadows take their share of direct light from the
same alpha, so there the module negates the packed sun and they take the full shade x 0.25, as before the share.
Metal uses Vulkan's AO share and ground shade. Target rings painted by the surface reduce the share by their
coverage, just like rings drawn as decals. Most additive
particles do not hide the AO behind them: the modern ones use one premultiplied pipeline with alpha 0, which cannot
lower the share (with SMAA's calm distance on, they lower it by 1/300, to take its mark). A character just outside the
picture still shades the ground in it, as far as its shade reaches. Cost (3840 x 2053, Radeon RX 7900 GRE, the Bazaar
with 60 characters near, half-size AO, zone viewer, mean of two runs, Dec 2026; before the prism): 2.57 ms of GPU
time a frame against 2.32 before. The ground shade takes 0.11 of it, the share 0.09 in the characters' pass and 0.03
in the zone's, the AO pass 0.03. With the AO off the share is still worked out: 0.09 ms (one run each).

**Depth mips** (`shaders/ao_depth_mips.glsl`, after McGuire, Mara and Luebke, "Scalable Ambient Obscurance", HPG
2012): at high resolutions the samples of neighbouring pixels land far apart in the full-size depth and nearly every
fetch misses the texture cache, so a far sample reads a smaller copy of the depth instead.

- Two levels below the full size (1/2 and 1/4; at the default bias every sample from 64 pixels out reads level 2, and
  the kernel's reach, a tenth of the height, passes that from 640 lines), side by side in one R16F image as wide as
  the levels together and as tall as level 1. One pass (`shaders/ao_depth_mips.frag`, `VkContext::begin_overlay`)
  writes every level straight from the resolved depth, one fetch per texel, in frames that draw the AO, right before
  it.
- A texel holds the view depth (the distance along the view axis, as `ao.frag`'s `view_pos` works it out) of one
  full-size pixel, never an average: McGuire's rotated grid, texel (x, y) of level L taking texel (2x + ((y & 1) ^ 1),
  2y + ((x & 1) ^ 1)) of level L - 1, down to the full size, kept inside the image. No surface (the sky) is stored as
  0.
- The mips hold half floats: off by at most 2^-11 of the depth, a quarter of what the kernel's bias (0.002 x the
  depth) allows. Only samples read them; a normal from half floats one pixel apart would be mostly rounding, so the
  pixel and its neighbours stay on the full-size depth. With the earlier kernel, at bias 7 the AO pass took 0.76 to 0.80 ms with them and 0.87
  to 0.91 with 32-bit mips, looking the same; at bias 6 their rounding showed (block means up to 1.6 times the old
  error, 1.3 with 32-bit). The default bias 5 was judged on the finished picture with the 16-bit mips only. A depth
  past 65504 (a half float's largest) is stored as 65504, never as infinity; the modern view reaches no further than
  12000 units (`render::kMaxViewDistance`) unless the zone's own far plane is further.
- The pixel and its four neighbours for the normal read the full-size depth. A sample `r` pixels out (`r_px x a` on
  the spiral) reads level 0 below 2^bias pixels and one level up each time `r` doubles, up to the last level (bias 5:
  level 1 from 32 pixels, level 2 from 64). From a mip it takes the texel over the pixel the spiral asked for and is
  placed at the pixel that texel holds, at its stored depth: a real point of the surface a few pixels aside, never a
  made-up one. A sample off the screen (the pixel asked for) or on the sky is skipped, as before.
- **Why bias 5** (3840 x 2053, Radeon RX 7900 GRE, zone viewer, 16-bit mips, Dec 2026; measured with the earlier
  kernel; the half-size figures are of the earlier layout with one texel per 2 x 2 block). The AO pass in ms at bias 7 /
  6 / 5, half size: open forest (Umbral Plains) 0.32 / 0.29 / 0.20, the Bazaar 0.31 / - / 0.12, indoors (Befallen)
  0.38 / 0.22 / 0.16; full size: forest 0.65 / 0.63 / 0.58, Bazaar 0.65 / - / 0.43, indoors 0.77 / 0.61 / 0.63. The
  finished picture (`--no-dither`) changed in at most 0.01 % of the pixels by more than 2/255 and in at most 0.004 %
  by more than 8/255 in still views (single pixels and short streaks on leaf and stone edges, probably where SMAA's
  edge test tips), and in 0.005 % per frame while turning (`--pan 30`), where the AO term's change from frame to frame
  grew by 0.5 %: no added shimmer. Against the converged kernel the AO term's RMSE grew by 1 to 9 % at half size and
  by up to 22 % at full size, its 8 to 32 pixel block means up to 5 times at full size, all under half an 8-bit step.
  Bias 4 saved another 0.03 to 0.04 ms for four times the changed pixels.
- **Dense grass up close** changes more than the views above. In Dawnshroud (`--pos 10 20 500 --stand --look 30 -3
  --time 14 --lighting modern --depth-prepass --msaa 1 --no-dither --frame-dt 0.0166667 --frames 240`, measured with the earlier kernel, half-size AO in
  the earlier layout with one texel per 2 x 2 block),
  2.62 % of pixels at 1920 x 1080 and 5.11 % at 3840 x 2160 changed by more than 2/255 in at least one RGB channel
  between biases 7 and 5. Against `--ao-reference`, the finished picture's RGB RMSE in 8-bit steps rose from 1.82
  to 1.84 at 1080p and from 1.59 to 1.62 at 4K. The 4K AO pass fell from 0.59 to 0.31 ms on a Radeon RX 9060 XT.
  Match the final plant counts before comparing frames because the grass loads asynchronously.
- **The earlier choice, bias 7** (same card, indoors with walls near, full-size AO, measured with the earlier
  kernel): the AO pass
  took 1.13 to 1.18 ms without mips, 0.76 to 0.80 at bias 7, 0.57 at 6, 0.62 at 5, 0.68 at 4 and 0.75 at 3; the mip
  pass adds 0.03 to 0.04. Below 6 the mip path's own work per sample outweighs what the cache gains. Against the
  converged kernel (`--ao-reference`) bias 7 keeps the error as it was (RMSE within 0.2 %, 8 to 32 pixel block means
  within 8 %); at 6 the block means are up to 60 % worse (30 % with 32-bit mips), at 5 nearly three times, and at 3
  flat surfaces near a crease show dark blotches a mip texel wide: neighbouring pixels share their far samples, which
  the 4 x 4 filter cannot average away. With the mips off the picture is the old one but for a few dozen pixels of 7.9
  million, one 8-bit step apart (the compiler orders the float maths differently).
- The performance window (and `--gpu-timing`) shows the pass as "ambient occlusion depth", before "ambient occlusion".
- An install without `ao_depth_mips.frag.spv` logs one warning and reads every sample from the full-size depth.
- Where the AO is off or the lighting is classic the image is a 1 x 1 placeholder.

**Half size** (`display.ao_half`, on by default; `shaders/ao_half.glsl`, tested in `tests/ao_half_test.cpp`): the
AO image is `(w + 1) / 2` by `h`, a texel for every row and every other column of scene pixels. Switched off
(Options > Graphics > Half-Size Ambient Occlusion, the gamepad pack's Options > Display, or `--no-ao-half`), the
AO is the sharper full-size one. A `display.ao_half = 0` already in hailstone.ini keeps it off.

- Texel `t` stands for scene pixel `(2 * t.x + (t.y & 1), t.y)`, odd rows one pixel to the right, each axis kept
  inside the scene with `min(size - 1)`: at an odd width the last texel of an odd row would lie past the edge and
  clamps onto the edge pixel. `ao.frag` works out that pixel's AO as at full size: the full-size depth, its normal,
  the mips, the pixel cap in scene pixels. Its packed depth is that pixel's.
- Why this layout: with one texel per 2 x 2 block every other row was never worked out, so a crease one row high
  (under a stair) came and went as the camera moved.
- The spiral is turned by the texel's cell of the 4 x 4 pattern, `(t.x & 3) + (t.y & 3) * 4`, so every 4 x 4 block
  of texels holds all 16 turns once. The reference (`--ao-reference`) works at half size too.
- The filter (`blurred_ao_half` in `shaders/ao_blur.glsl`, for `post.frag` and `temporal_prep.frag`) reads for
  scene pixel `p` the 4 x 4 texels from `(((p.x + 1) >> 1) - 2, p.y - 2)`: rows at -2, -1, 0, +1 pixels, and columns
  by the parity of `p.x` and of the texel's row: on an even texel row -4, -2, 0, +2 for an even `p.x` and -3, -1,
  +1, +3 for an odd one; on an odd texel row -3, -1, +1, +3 for an even `p.x` and -2, 0, +2, +4 for an odd one. It
  reads them with four gathers, clamp-to-edge, as the full-size filter does.
- Each texel counts by how alike its depth is to the pixel's own view depth, from the full-size depth (the same
  falloff as the full-size filter), and by nothing else: a box. The 16 turns cancel only when they count alike, so
  there are no bilinear weights.
- "No occlusion" (a term of 1) takes part with a small fixed weight, 1e-4. A pixel none of the 16 texels is near,
  such as a thin near thing in front of a far wall whose own pixels were not among the texels, then takes no
  occlusion rather than the wall's. Next to a texel at the pixel's depth the weight is too small to see: at most
  0.026 of an 8-bit step with one such texel, under 0.002 with sixteen. Without any surface texel the term is 1,
  never a division by zero.
- What gets softer: the average spans 8 x 4 scene pixels instead of 4 x 4, so it is softer across and as sharp as
  full size in height; contact shadows lose some of their finest detail and spread a little further at edges.
- Known limit: creases that run up the screen are still caught by half the columns only on each row, so they gain
  less when moving sideways.
- Cost: the AO pass took 0.30 ms against 0.15 with one texel per 2 x 2 block (Bazaar stairs, 3840 x 2053, Radeon RX
  7900 GRE, zone viewer, one run each, Dec 2026; measured with the earlier kernel); the filter pass stayed the same.
- Steadiness: the AO term (`--ao-term`) over 24 frames of a slow walk at the Bazaar's stairs, two views, against
  `--ao-reference`; standard deviation over time of 32 x 4 pixel block means, in 8-bit steps, 3840 x 2053 / 2573 x
  1376: full size 0.54 / 0.55, one texel per 2 x 2 block 1.06 / 1.21, the checkerboard 0.54 / 0.57 (measured with
  the earlier kernel).
- With the option off, the AO pass and its filter are the full-size ones, pixel for pixel. Switching it makes the
  scene targets again.

**The zone viewer's AO test switches** (`render::AoTestOptions`; not display settings, the client never sets them):

- `--ao-mip-bias N`: the bias above (default 5). 16 or more: no mips, every sample at full size, the AO as it was
  before them.
- `--ao-mip-levels N`: the highest level a sample may read (default all, 2; 0 none, as no mips), so a lower bias
  can be measured with the first level alone.
- `--ao-reference`: every pixel takes all 16 turns of the 4 x 4 pattern (16 x 12 samples) from the full-size depth
  and averages their visibility: the converged kernel the pattern and its filter approximate. Slow; for comparisons.
  The post pass's 4 x 4 filter still runs over it.
- `--ao-term`: the picture is the filtered AO term alone (`blurred_ao`, or `blurred_ao_half` at half size, before it
  is applied to the scene), white where nothing
  occludes and over the sky, with no exposure, tonemap, grade, dither, bloom, distance blur or shafts; written so
  that an 8-bit screenshot holds round(255 x term) on a UNORM or an SRGB swapchain. Without a temporal upscaler
  only: under one it logs a warning and shows the normal picture.

Hidden zero-height lawn blades stay collapsed at their root with finite motion positions (`shaders/lawn.vert`), so no
NaN reaches the AO's depth reads. AO, distance blur and shafts use the final depth.

With MSAA and AO active, `VkContext::begin_overlay` adds a global memory barrier after the last depth resolve's own
image barrier (`VkContext::resolve_scene`). By the Vulkan spec it does nothing: an unconfirmed workaround, kept
because the grass AO flicker on a Radeon RX 9070 XT was reported gone with it. See [World
rendering](unknowns.md#world-rendering) for what would settle it.

#### Modern lighting: view distance and haze

`render::modern_view`, `render::zone_haze_length`, `set_haze_linear`, `apply_haze` in `shaders/lighting.glsl`:

- **Far plane:** the classic far plane x `display.view_distance`, the fog distances moving with it, so characters
  are drawn out to it. Where the sky flag is off (no sky, under water, in lava or a thick-fog region) the classic
  one stays. Mouse picking keeps the classic yon.
- **Haze instead of the exp2 fog wall:** optical depth 3.5 (d / length)^2, thinner above the camera (scale 600 units),
  towards the zone's fog colour with a glow around the sun. The sky blends into it within about 7 degrees of the horizon.
- **Distance blur:** up to 1.75 pixels from a quarter of the way out to the far plane.

#### Modern lighting: haze details

- **As thick as the zone's fog**: the haze is half clear where the original's fog,
  exp(-(10 density (d - start) / (end - start))^2), is: at start + sqrt(ln 2) (end - start) / (10 density), the
  length sqrt(3.5 / ln 2) times that.
  - Never longer than the far plane. With the fog off (no density): the far plane, or the fog's end where the view is
    not drawn further.
  - The longer view only lets what lies past the original's far plane fade, not cut off.
  - Density 0.1 (innothule, the commons) is a light fog, a third clear at its end; 0.33 (most zones) is nearly opaque
    by about 60 % of the way.
- **The glow** is sunlight the haze scatters, so no brighter than the haze's own colour allows
  (`render::haze_glow`): full in a day's fog (linear luminance 0.05 and up), less in a darker one (the classic hour
  tables darken the fog ahead of this sun).
- **Its colour outdoors** (`render::haze_target`, `haze_sky_color`): the zone's fog colour drawn towards the sky's
  colour a few degrees over the horizon.
  - 70 % under a drawn sky and 35 % without one (gfaydark, toxxulia), less as the fog thickens (none with the fog
    ending at 400 units, all at 1200), so nektulos's murk stays its builders'.
  - Never more than 2.5 times the fog's brightness, so a dim fog by day gets no glare.
- **Between places** (`render::HazeBlend`): the haze's colour, length and reach (`extend`: the original's far plane or
  the extended one) ease over about 1.5 s, so lava, a thick-fog region or a weather change does not pop. A zone-in
  starts afresh, and leaving the water snaps back at once.
  - The original's area fog (AFG region boxes over `weather.ini` `[AreaFog-<zone>-<name>]`, `game::area_fog_blend`)
    is not applied: neither the RoF2 nor the live install has an `[AreaFogSettings]` entry.
- **The weather's fog band** (`render::weather_haze`): the storm pulls the haze in by up to half (more for snow), greys
  it (cooler and a quarter darker under rain, whiter under snow), and the lightning lights it.
- **Where no sky is drawn** (sky 0, as nektulos, or SetFog's sky flag off, and indoors), the haze also fills the
  background (`ZoneRenderer::draw_backdrop`, `shaders/underwater.frag`) with its colour and glow at infinite
  distance.

Textures are decoded from sRGB in the shaders (after filtering, a small error accepted for now).

## Character select scene

A change: the original draws `clz` from the game folder behind character select and creation. Hailstone draws a scene of
its own, `scenes/select/` beside the binary: a terrace on a mountain ledge at dusk, across a gorge from Hailstone Keep.
The model, its height over the floor and the camera are the original's in either (`app/client_app_pregame.cpp`).
**Character select scene** in Options (`display.select_scene`) picks another: `original` for `clz`, or a folder of
`select-scenes/`, which scene add-ons fill (docs/addons.md "Character select scenes"). A scene that is missing or does
not load gives way to Hailstone's, and that to `clz`. A change on the character select screen shows at once.
The login screen shows the same scene with `login.show_character` on ("Login screen scene" above).

- **Loading.** `assets::load_zone("hailstone_select")` reads the folder as a zone (`assets/client_scene.h`), so every
  renderer, the collision and a lost device's recovery treat it as one. `hailstone_select_<name>` is one of
  `select-scenes/`. `scene.txt` lists the `.glb` models, what their
  materials are, the placed models, flames and lights, and the hour, sky and fog; the header describes each line. The
  land round the zone (Horizon hills) is not made for it.
- **Making it.** `tools/gen_select_scene.py --materials DIR --fetch` makes all of the folder: the geometry from its own
  code, the surfaces from Poly Haven photos (CC0, THIRD_PARTY.md). Change the script, not its output.
- **Normal maps** have three channels (BC1): the shader reads an EQG normal map's blue as stored, so a two-channel one
  turns the surface inside out.
- **The paving** one sees lies 0.1 over the solid floor: the original's height rule holds the model a little above it.
- **The classic lighting** has no dusk of its own for unbaked surfaces: it draws the scene at full light under its sky.
- **Looking at it**: `--zone hailstone_select --lighting modern --time 17.95 --pos 14 0 4 --look 180 0` is about the
  character select camera's view.

## Colour grade

The post pass grades the modern lighting's frame (`render::color_grade`, `VkContext::set_color_grade`,
`shaders/post.frag` `mood`): a tint of the linear scene before the tonemap (luminance kept at 1, so the exposure does
not move) and a saturation after it. Subtle by design:

- outdoors, warm (1.07, 1, 0.9) round sunrise and sunset, cool (0.9, 0.97, 1.1) and a fifth less colourful by night,
  5 % more colourful by day;
- indoors, a little less colour;
- a touch (7 %) of the zone's fog hue: unrest's purple, feerrott's green, lavastorm's red;
- a storm greyer (up to 22 % less colour) and a little cooler.

`display.color_grade` (the modern Options window's Lighting section, Colour Grade) turns it off; the viewer takes
`--no-grade`. The classic lighting is never graded.

## Horizon hills

In the modern lighting, outdoors, land stands round the zone out to about the view's reach, so the world does not
end in a blank haze; not round a zone floating in the sky (Sky zones, below). Hailstone's own: the classic client drew
nothing past a zone's geometry.

The hills are real geometry (`render::horizon_mesh`, `render/horizon.h`), built from the current zone and drawn
with its materials, light, sun and haze through `zone.frag`. The sky draws two more ranges behind them. All of it
is scenery. Nothing collides with it. Adjacent zones supply only a direction and a destination for the skyline
where known. Drawing their geometry showed seams no general rule fixed.

#### Horizon hills: what the zone says

`render::horizon_land` reads the terrain's opaque triangles and its water and lava surfaces. The level ones (normal's
z at least 0.8, either way up) give:

- the level ground's extent (2 % of its area cut each side);
- its median height (the land's base);
- its spread from the 10th to the 90th percentile, 40 to 1200 units (the relief, which makes rugged zones' land
  taller).

A zone with less than 250,000 square units of level ground gets none. The renderer also needs a plain,
non-scrolling ground material to draw the hills. When none qualifies, as in zones made entirely of heightmap
tiles, it retains the measurements and skips the grid, erosion, cache access and distant mesh.

The terrain is measured as the file has it, also where it is drawn smoothed: the land is the same with Smooth Ground on
or off, and does not change with the way smoothed ground is cut.

A large zone has hundreds of thousands of triangles to measure, so this, the grid below and the land's materials run on
up to 4 threads (`render::horizon_threads`, at most half the hardware's), each on a run of the triangles, joined in
order: the same bits on any number. The renderer frees the triangles as soon as the land stands.

#### Horizon hills: the grid

The terrain (less geometry more than 4000 units past the level ground) is laid on 64-unit squares. Terrain in a square
covers it, with its lowest and highest point; a water surface marks it wet.

Each empty square takes its distance to the nearest covered square and the zone's edge height there, smoothed: the
highest terrain, or the water's surface where water reaches the edge. The edge is a shore where water lies straight in from it within 192 units, averaged over 1024 units
of edge, so a river's mouth is no shore.

#### Horizon hills: the land

A grid of vertices covers the zone's squares and 2500 units past them, 64 units apart (a multiple of 64 for a big
zone, so that part is at most 256 squares across), then wider by 12 % a step out to 10000 units. Vertices are tucked
down so the land meets the zone's edge without a gap and stays under its ground:

- below the lowest terrain of every covered square a mesh quad overlaps, with 40 units of clearance, so the mesh
  stays under the zone where the ground drops sharply;
- in the empty square beside one, 5 units under the lowest terrain beside it (a wall's foot), or 40 under the zone's
  water where only water is beside it.

Past the edge the land starts at the edge's height and rises gently, the steep ground far off behind the edge fog:

- over 2500 units it turns into rolling hills, 200 to 650 units high with the relief, growing from 300 to 3000 units
  out;
- from 2500 to 8000 units out, ridged mountains, 900 to 2250 units high, up to half again where a broad mass lifts
  them.

The hills are warped noise (coordinates pushed up to 900 units by a noise of their own first), so their lines bend
and branch. All of it is seeded by the zone's short name (`render::horizon_seed`): the same every visit. A pocket the
zone's terrain closes round (a gap between its walls, a hole in it) is a flat lid just under its rim.

#### Horizon hills: the sea

Where the edge is a shore, the floor falls to 250 units under the zone's water level (the median of its water
surfaces) within 800 units and stays there: open sea with no coast, since nothing says where the next coast is
(docs/unknowns.md). Where a shore ends, the coast wanders in headlands, bays and the odd island (the shore's share
pushed by a noise 700 units across).

The surface is drawn at the water level with the zone's water material over every land square the sea reaches at a
corner, so the coast follows the land, not the squares. Not over the zone's own terrain or water, nor a square whose
corners' seas stand at different levels. Where straight water edges stop part way through the last wet
square, `render::join_horizon_water` moves vertices on the generated sea to meet the original water. This only
runs beside open sea, within half a grid cell and within one unit of the sea level. It leaves the bed alone.

#### Horizon hills: wear

`render::horizon_terrain` (Hailstone's own) wears the hills into ranges with valleys:

1. A grid over the land (64-unit nodes, at most 512 a side) takes the land's heights.
2. As many drops of water as it has nodes run downhill, taking ground up where they speed and dropping it where they
   slow: Hans Theobald Beyer's particle erosion ("Implementation of a method for hydraulic erosion", 2015), inertia
   0.08, at most 48 nodes each.
3. Six passes of slumping move ground off slopes steeper than it holds.

A node is worn only as far as it is free: not on the zone's squares, by its edge or under the sea; fully 1500 units
past the edge; at most 384 units down and 192 up. Where the most water ran the woods gather and the ground is darker.
It is deterministic (generator seeded by the zone, layers quantized), however many threads share it.

**Cached** per zone and server (`cache/terrain/<server>/<zone>.bin`, docs/layout.md), keyed by the zone's grid and
heights and the generator's version, so changing any of them wears it again. Wearing takes about 200 ms of a large
zone's build, the cache 1 to 2 ms; a file is under 1 MB.

Under the sea the land darkens with depth, to 0.3 of its light 150 units down.

#### Horizon hills: the look

Of the zone's plain materials (no shader effect, no scrolling), the one covering the most level ground draws the
land, the one on the most slopes its rock, and the most used water material the sea.

Ground and rock are counted by the edge of the zone's box (within 400 units, or 12% of the box across), where the land
meets the zone, if anything plain lies there, else over the whole zone. Not counted:

- level ground under water;
- a slope more than 40 units over the lowest surface of its 16-unit square (a roof, an overhang);
- for rock or sand, a texture named as building material (roof, brick, wall, tile, floor, plank, wood, shingle).

Each is mapped at its own texture scale (the zone's UV area over area). The land is one draw (`zone.frag` `kLandSplat`): each vertex says how much rock (slopes under 0.8 up, the mountains' upper
half) and sand (a few units over the sea) cover it, the edges broken up by the textures' own light and dark.

The rock is mapped from all three axes at half the zone's scale, twice (turned and rescaled, blended by a slow
pattern), and pulled half way to its average colour, so a banded texture does not stripe every slope.

The sand is the zone's level texture named so (`sand`, `beach`), else its ground made sandy (grey, then warmed). The
ground's repeat is broken up by itself at a fifteenth of its scale.

The sea is drawn from both faces (a classic water surface does not say which way is up).

The vertex colour is the level ground's median baked light, darker in woods, valleys and broad patches that hide the
texture's repeat. The log says which textures it used.

#### Horizon hills: when it shows

Outdoors (time types 1, 2, 5), under an open sky (1, 2, 4) or none (gfaydark, everfrost); not under the planes' and
Luclin's painted skies. A thick fog, lava, a thick-fog region, a storm and the night hide it by the same haze that
hides the zone.

#### Horizon hills: distant ranges

Under the modern atmosphere (sky 1, 2 or 4), `render::horizon_skyline` samples two independent ridges at 768
bearings around the terrain grid. Their centre is at the median ground height. The first radius is the grid's
half diagonal plus 13,000 units, the second twice that. Both taper away over shores. The zone seed fixes their
shapes. Selected zones have landscape profiles, including lower ridges on the plains, flat-topped mesas in the
desert and snow on high peaks in cold regions. Other zones use the measured relief.

Once the map has grouped zone exits, `render::horizon_destination` uses the bearing from the grid centre to
each group's midpoint. It changes the silhouette near known destinations, for example raising mountains toward
Butcherblock or adding a wall and towers toward Freeport. Smoke drifts above a few rooftops and windows
flicker at night. The shapes are Hailstone scenery. They do not locate buildings in another zone. Unknown
destinations and exits within 256 units of the centre leave the local skyline alone. The offline viewer has
no server zone points and shows the local profiles.

`shaders/atmosphere.frag` intersects the view ray with each cylinder so the nearer range shifts faster as the
player moves. The silhouettes fade into the haze at their feet, with the existing drifting fog bank in front.
The further range has less contrast. The nearer one is worked out first, and where it hides the further one that
one's rock is not: at 4K with the ranges over half the sky, the sky pass takes a third less on a Radeon RX 9070 XT.
Visibility fades out with storms, thick haze and a camera approaching the
inner ring. The sky's per-frame uniform buffer carries 12 KiB of samples when visible. No extra draws, change
to the far plane or neighbouring zone loads. Horizon Hills controls both ranges. Zone Edge Fog still controls
the fog bank independently.

#### Scenery beyond the zone

Two regions share landmarks across zone transitions. The Commonlands and Karanas each have a pair of northern
peaks. The direction and apparent height change with the zone. These viewpoints are artistic choices. The
ranges also take moving patches of shade. A small flock crosses the daylight sky. Storms bring a distant
cloud bank and rain shafts, with a bolt timed to the existing weather flash. The atmosphere shader draws
these effects with the ranges, using the same 1024-second clock as the clouds.

At zone load, `render::horizon_scenery` works on the generated mesh after erosion. It follows the steepest
downhill triangle edges and counts how many vertices drain through each one. Up to 24 separated valleys
keep their longest channel. The terrain shader blends the streams into the ground and animates white water
and drifting spray on steep drops. These cascades follow the slope. They have no separate water surface.
Deserts and volcanic zones stay dry. Snow gathers above the local snowline on gentler slopes. Loose rock
colours steep banks near the edge. All four weights share a spare vertex colour.

Clusters of up to 360 rocks in total break up the edge. Selected plains, forests and cities get up to six
clearings on level ground. Towers alternate with windmills on the plains, where cottages can stand nearby.
Up to three ships sail offshore. Placement samples the depth along each course, including the ends where
the hull turns back. The sails on the mills rotate and the ships move in the zone vertex shader, with the
same animation in the depth pass, previous positions for motion vectors and expanded bounds for culling.
These small meshes share the land's rendering switch. They have no collision, picking or effect on zoning.

#### Horizon hills: cost

- About 100,000 triangles for a large zone, in 256-unit chunks culled with the zone's.
- No shadows: neither cast nor drawn into the sun's cascades or the cover and water maps.
- Looking out over it costs a few thousand triangles and tens of draw calls; the splatted look adds about 0.1 ms a
  frame over plain land. Rock and sand are sampled only where a vertex has some.

#### Horizon hills: trees

The zone's own trees stand on the land's woods (`render::horizon_trees`, `render/tree_impostor.h`).

**Which:** the zone's commonest placed plants at least 20 units tall (`render::kLandTreeMinHeight`), at most three
kinds, each placed at least a quarter as often as the commonest and at most twice its height (so a few giant edge
pines do not wall the land).

**How drawn:** each kind is rendered once at load, on the CPU, into two crossed cut-out cards, normals up so they take
the land's light; drawn instanced, tinted by the zone's median light on that tree's placements.

**Where:**

- from 256 units past the zone's edge out to 7000;
- as far apart as the zone's own trees stand over its level ground: a third of that in the land's woods (the darker
  patches its shade paints), one and a half times it elsewhere;
- smaller trees fill gaps within 520 units of the edge. Streams and the 185 units around each tower or mill stay clear
- fewer past 2500 (as 2500 over the distance);
- on the land's surface as its mesh draws it, 2 units sunk;
- not on the sea, the mountains' rock, slopes steeper than 0.85 or in the zone's pockets;
- at most 40,000, the nearest kept.

They cast no shadows and go with the land (`set_distant`). Placing takes tens of ms of the build; drawing them, under
0.1 ms a frame.

#### Horizon hills: grass and switches

Out to 300 units past the zone's terrain it grows the zone's grass (Zone flora, "Past the zone's edge").

`display.horizon_hills` (Options, Horizon Hills) turns it off, its trees with it; the viewer takes `--no-horizon`, and
`--no-land-trees` for the land without its trees.

## Sky zones

A zone that floats in the sky, with open sky under its ground (`render::horizon_open_below`: Plane of Sky `airplane`,
Plane of Air `poair`), gets in the modern lighting:

- **No land round it and no fog past its edge.**
- **Its own painted sky dome**, not the atmosphere. The dome and its cloud layers are drawn again mirrored under the
  horizon (`SkyFrame::mirror_below`), so the sky reaches the nadir; past that the background is the open sky's colour
  straight up (`render::open_sky_below`), not the zone's fog.
- **The haze in the sky's own colour** at the horizon (`render::haze_target`, `in_the_sky`), whatever the zone's fog
  (PEQ gives Plane of Sky a black fog).

They are listed by name (docs/unknowns.md, World rendering): their sky is the plain one (sky 1 in PEQ's zone table),
so the server sends nothing that marks them, and their shape does not either (the share of open air between ground
pieces overlaps with ordinary outdoor zones).

## Zone edge fog

In the modern lighting, outdoors and out of the water, a fog bank lies on the ground past the zone's terrain: at a
zone line the world fades into mist, and only the horizon hills' taller peaks rise out of it far off.

Hailstone's own: the original drew nothing past a zone's geometry and hid that in its fog wall.

#### Zone edge fog: where

`render::zone_fog_field` (`render/zone_fog.h`) works on the land's 64-unit squares (`render::HorizonField`):

- each open square's distance to the zone's terrain;
- as the bank's floor, the zone's lowest ground by its edge: the nearest covered square's lowest terrain, or its
  water's surface over that, smoothed, and never over the edge's height the land starts from.

Not the edge's highest terrain, which would lift the bank over walls and cliffs into the sky; walls and cliff tops
stand out of it. None on the zone's own squares or in a pocket its terrain closes round. Packed into an RGBA8 texture
with distance in steps of 16 units, floor over the zone's range of floors and sea fraction in blue.
Past the grid the distance goes on growing.

#### Zone edge fog: thickness

Density 0.0025 a unit (1000 units leave 8 % of the light), times:

- a smooth ramp from 0 at the zone's terrain to 1 at 1400 units past it;
- a top 250 units over its floor, thinning out over 100 either side of it.

Across a land boundary it thickens until nothing shows. The sky stays clear (30 degrees up, under 10 % hidden).
The bank thins with the sea fraction, down to 2% of its usual density over open water. Transparent water
can leave the sky in the depth buffer, so a full land bank would hide the sea all the way to the horizon.

#### Zone edge fog: never round the player

The camera is always in the zone, whatever the field says: no fog within 300 units of it, full by 900. Where the
field puts the camera past the zone's terrain (it is made from the terrain mesh alone, and some ground is placed
objects), the fog is pushed out by that much and its floor kept under the camera's feet.

#### Zone edge fog: broken up

Only in `shaders/zone_fog.frag` (the CPU functions give the mean).

The top rises and falls by up to 100 units over swells about 900 units across, and the thickness varies in patches
(0.45 to 1.55 times, about 360 across). Both drift slowly (6 and 2.5 units a second); the clock wraps every 4096 s,
when the mist shifts once.

#### Zone edge fog: drawing

`VkContext::set_zone_fog_field` and `set_zone_fog` drive a full-screen pass right after the scene, before the AO,
bloom and upscalers, so they all see the fogged picture.

- The march runs at half the scene's size (`fog_half_`, RGBA16F: the fog's light, and what shows through), one texel
  per 2 x 2 block of scene pixels, along the line of sight of the block's top-left pixel (`zone_fog_half_size`).
- Each line of sight is marched from the camera to the depth (the sky's to 16000 units, at most the far
  plane) in 40 steps, closer together near the camera (step i at reach x s^2, s = i / 40), with a 4 x 4 ordered dither.
  It stops where under 0.1 % shows through.
- `shaders/zone_fog_up.frag` then blends it over the scene at full size. Each pixel takes its four nearest texels by
  their bilinear weights over (0.02 + the depth difference as a share of its own depth)^2 (`zone_fog_up_weights`,
  `kZoneFogUpTolerance`). A near trunk's edge therefore keeps its own fog, not the far land's behind it. A pixel of a
  thin near shape past the clear distance that none of the four texels landed on, such as a leaf tip against the sky,
  takes the fog of the nearest of them. Against a full-size march (same build, 1600 x 900), a few hundred pixels per
  frame like that differed by more than 24 / 255; 99 % differed by at most 1.
- Each line of sight is marched only over the stretch that can hold fog (`shaders/zone_fog_span.glsl`): past
  `kZoneFogClear` (300 units), which is never fogged; past the clear distance across the ground, how far round the
  camera the field has no fog (`ZoneFogClear`, worked out once per zone by a distance transform); and under the bank's
  highest top (the highest floor + 450). The steps' places stay, so the picture does not change. The blend skips pixels
  nearer than the clear distance; there the one difference is a thin near shape none of its texels landed on, which
  took the far land's fog before and takes none now.
- The blend also lowers the alpha, the AO's share, by what shows through, except with SMAA's calm distance on (SMAA,
  above).
- The colour is the haze's 1.35 times as bright (`kZoneFogLift`), with its sun glow (as `apply_haze`).
- The field is uploaded with each new zone's land.
- For a renderer module, `PortableEffects::set_land` makes the field from the same land and `compose` hands it over
  with the same push blocks (`render::zone_fog_pushes`) in `rhi::Effects::zone_fog`. OpenGL draws it so
  (`Renderer::draw_zone_fog`, after the scene's resolve); Direct3D 12 does not draw it yet.
  Metal draws it as Vulkan does.

At 2560 x 1440 (RX 9060 XT, zone viewer, 2026-12, before the march was limited to where the fog can be) the march costs 0.25 ms in qeytoqrg and 0.39 ms in qeynos2, and the blend over the scene 0.05 to 0.07 ms. The full-size march it replaced cost 0.97 and 1.54 ms. The performance window shows them as "zone fog (half size)" and "zone fog (over the scene)".

`display.zone_fog` (Options, Zone Edge Fog) turns it off; the viewer takes `--no-zone-fog`, and logs the field and the
distance past the zone's terrain at the camera.

## Smoothed ground

A classic zone's ground is drawn with smooth normals and curved, subdivided triangles instead of the file's flat
facets (`assets/ground_refine.h`): a deliberate difference from the original, the look only, in both lightings.

`Zone::terrain` stays as loaded for collision and everything else that must agree with the server's geometry. The
refined copy goes into `Zone::draw_terrain` (with
`draw_terrain_source`, the terrain triangle each drawn one was cut from), used by the zone renderer, the visual
collision mesh and the zone flora. Each keeps copies of its own, so the load frees the refined copy once they have
read it (`release_drawn_ground`); a later reader fails rather than use the coarse ground.

- **Ground:** the solid, opaque triangles of the classic (WLD) terrain meshes. Not cut-outs, translucent or invisible
  surfaces, passable ones (water), heightmap tiles or EQG meshes.
- **Normals:** corners are welded by position (to 1/128 unit) across meshes and materials; each corner takes the
  angle-weighted average of the faces round it within 45 degrees of its own face. Hills turn smooth; a wall's foot, a
  cliff's edge or a building's corner stays sharp.
- **Shape:** each triangle becomes a cubic PN triangle over its corner normals (Vlachos, Peters, Boyd and Mitchell,
  "Curved PN Triangles", 2001); see below.
- **Offset:** an edge's control points are held within 1 unit of the flat triangle, so the curve stays within 1 unit
  of the ground that collision, feet and the server's spawn heights are measured on. Outlines change little; the
  shading changes most.
- **Attributes:** UVs, vertex colours and detail passes are interpolated over the original triangle.
- **Vertices:** triangles round a corner share its vertex where all of it agrees; of the file's own vertices only those
  that a triangle left alone uses are taken over.
- **Threads:** the normals, the edges and the cutting run on up to 4 threads (at most half the hardware's). The result
  is the same bit for bit on any number.
- **Cost:** in Jaggedpine Forest, the largest measured, 1.6 s more on the load (4.7 for 3.1 s), and 0.4 s in Umbral
  Plains (2.4 for 2.1 s). 0.04 to 0.08 ms of GPU time a frame in both (Vulkan, an RX 7900 GRE at 3840x2053).

`display.smooth_ground` (on by default, read as each zone loads) turns it off; the viewer takes
`--no-smooth-ground`. The log says how many triangles were refined into how many.

#### Classic zone improvements

While the Options window's settings are its Ultra preset's (`render::kUltraPreset`), the seven settings below
default to on: `display.classic_detail`, `classic_relief`, `classic_ground`, `classic_canopy`, `round_trunks`,
`wall_bevels` and `daylight_fill`. Otherwise they default to off. A line in hailstone.ini wins either way. They are
read as a zone loads, so a preset change shows at the next zone. They show with Vulkan, Metal,
Direct3D 12 and OpenGL, the browser build included.

#### Experimental classic texture detail

Set `display.classic_detail=1` in hailstone.ini before loading a classic zone, or pass
`--classic-detail` to the viewer. Use modern lighting and turn texture packs off. The setting
works independently of wall bevels. For a close comparison, try
`--zone qeynos2 --pos 35 31 5 --look -15 0 --lighting modern --time 16 --textures off`.

The renderer uses texture names to choose a grain for opaque surfaces. Timber and bark get
long fibres, masonry gets a rougher finish and mixed walls and ground get finer grain.
These are heuristics. A name can miss a material, and the direction follows the texture's
axes even if its painted grain runs another way. Unknown names get no extra detail.
The shader anchors the pattern in texture coordinates, fades fine frequencies with the
pixel footprint and limits local contrast at painted edges. The effect changes only
diffuse colour. It skips liquids, cutouts, animated textures and EQG zones, and a loaded
texture pack disables it for the whole zone.

Close brick, stone and cobbles use four neighbouring samples of the original texture
to sharpen the transition between blocks and mortar. The filter limits its correction
to the local brightness range, backs off at strong painted edges and reduces the extra
grain up close. It fades with distance. The same filter runs with classic relief alone
on these materials. Some brick textures contain painted windows or trim, which receive
the same treatment. For a dungeon view try
`--zone najena --pos 228.066 270.562 1.138 --look 44 0 --lighting modern --textures off --classic-detail --exposure 3`.
The extra exposure is for inspection only.

Close timber also picks up fine light and dark variation from a smaller repeat of the
same texture. The shader removes the local average, limits contrast at painted edges
and fades this layer as the texels shrink. This cannot recover missing artwork.

With classic detail or classic relief enabled, the zone loader checks non-instanced
timber for collapsed texture coordinates, as on the sides of Kelethin's handrails.
It projects the original wood across the affected sides and bevels using height and
the dominant horizontal axis. Each repaired triangle gets separate render vertices
so the deck and adjacent faces keep their own mapping. The direction and scale are
estimates. Classic lighting still reads the original coordinates. Collision is unchanged.

#### Experimental classic surface relief

Set `display.classic_relief=1` before loading a zone or pass `--classic-relief` to the viewer.
Use modern lighting, Ground Relief and the original textures. Try the paving in North Qeynos
with `--zone qeynos2 --pos 0 0 300 --stand --look 45 -38 --lighting modern --textures off --time 16`.

This adds grain and depth to the timber and stone identified above. Mixed surfaces only
get grain and only with classic detail enabled. The same texture pack and material exclusions
apply. Turning off Ground Relief (`--no-relief`) removes the depth and keeps the grain.

The shader traces a short ray through the wood fibres or an estimate of the stone height,
then shades the local slope and darkens recesses. It treats pale lines on cobbled paving
as joints and dark lines on other masonry as joints. Painted highlights and shadows can
mislead it. Relief fades with distance, at grazing angles and as the detail becomes too
small to resolve. Silhouettes, depth buffer values and collision stay unchanged.

#### Experimental classic ground

Set `display.classic_ground=1` before loading a zone or pass `--classic-ground` to the viewer.
See "Classic zone improvements" above for its default. Try the trail in Greater Faydark with
`--zone gfaydark --pos -2228 -1838 35 --look 45 -62 --lighting modern --textures off`.
Use `--no-grass` to inspect the ground under the vegetation.

In modern lighting the renderer varies the colour and scale of grass across the world and
adds fine detail from the original texture near the camera. On painted paths and grass mixed
with dirt or mud it softens the colour change at the verge. It leaves the trail in its original
location. It uses texture names and colour to recognise these surfaces, so it can miss a path.
It skips steep faces, placed models, liquids, animated and transparent materials, EQG zones and
zones with a loaded texture pack. The ground mesh, collision and vegetation placement stay intact.

An optional grid darkens and warms the ground near placed trunks and rocks. It estimates the
footprint from low bark vertices or a rock model's width and uses the placement origin as the
base. Each 16-unit cell keeps the largest reach, up to 7.9 units. The shader checks the nearest
four cells and fades contacts with height difference and distance. Off-centre models can leave
a misplaced patch. Animated or replaced objects and very large bases are skipped. The grid uses
one spare data texture after the zone's own textures, at most 1024 by 1024 RGBA8 texels. Without
a free slot or with zone extents beyond 16384 by 16384 by 2048 units only the surface effects run.

#### Experimental layered tree crowns

Set `display.classic_canopy=1` before loading a classic zone, or use `--classic-canopy` in the
viewer. For a pine in Qeynos Hills, try
`--zone qeytoqrg --pos 150 572 12 --look 38 11 --lighting modern --textures off --time 16`.

On small original tree meshes with a separate bark part and a single masked leaf part, the
renderer adds one smaller layer of leaves rotated 45 degrees around the crown. Its tips hang
lower. Large crowns get a proportionately smaller layer to limit the cost of drawing overlapping
leaves and their shadows. Normals point out and up so light follows the shape of the crown.
The original texture and per-placement colours carry over. Both layers use the usual plant
sway, depth and shadow passes. The leaves are still textured planes and can look flat up close.

The renderer prepares the shape once per model when loading a zone. It leaves the original
model intact for collision and picking. A loaded texture pack disables the effect. Animated
objects, replacement models, EQG zones and trees built into terrain are unaffected.

#### Experimental rounded trunks

With smoothed ground on, set `display.round_trunks=1` before loading a classic zone or use
`--round-trunks` in the viewer. Try `--zone gfaydark --pos -496 -158 1 --look 90 8 --lighting modern --time 8`.
The option applies to steep, solid, opaque terrain faces whose single texture name
contains `bark`. This catches Greater Faydark's large trees built into the zone. Placed tree models
and their replacements keep their own shapes.

Between those faces the smoothing angle increases from 45 to 78 degrees so five- and six-sided
trunks can curve. The usual shared-edge and displacement limits still apply. Caps and platforms
keep the ordinary crease threshold. Collision and movement use the original triangles.

#### Experimental wall bevels

Set `display.wall_bevels=1` in hailstone.ini before loading a zone, or use `--wall-bevels` in the viewer.
The option requires smoothed ground. In North Qeynos, try
`--zone qeynos2 --pos 0 0 300 --stand --look 35 3 --lighting modern --time 16`.

On classic zone geometry the two flat, opaque, solid faces at an exposed vertical corner can share a
narrow rounded edge. Both must fit the cut. The strip reaches up to 0.18 units along each wall and tapers to
the original endpoints. Its width is limited to 9% of the narrower face, so Kelethin's railing posts
get a smaller bevel. The inset scales with the width up to 0.065 units. This preserves the surrounding triangles
and each side's own texture coordinates and baked light. Each eligible pair becomes fourteen triangles.
Inside corners, strips below 0.05 units wide, short edges, curved terrain, placed models and EQG geometry keep their existing
shape. Movement and line of sight still use the original geometry.

#### Smoothed ground: curved edges

- An edge is curved only where exactly two ground triangles meet on it and agree on both corners' normals.
- A crease, the ground's border and a seam with a wall or a cut-out stay the file's straight edge, uncut, so the
  refined ground meets the rest of the zone exactly.
- A curved edge is cut into 2, 3, 4, 6 or 8 segments, the fewest with which a segment cuts through the edge's curve by
  at most about 0.1 units (`GroundRefineOptions::tolerance`). With the 1 unit offset 4 is the most in use.
- A triangle takes the most of its edges' counts (or what its own bulge needs), S. Points whose weights are all at
  least 1/S form a regular inner grid (for S = 2 and 3 the centre alone). Each edge's segments are stitched to the
  nearest point of the grid's side along it, and at a corner the cut runs between the two edges' first samples where
  that is the shorter way. Where all three edges have two segments there is no centre: four triangles between the
  corners and the edges' middles.
- How far the drawn ground lies off its curve, over one in a hundred of the zone's meshes: in Jaggedpine Forest at most
  0.10 units for half of the cut triangles, 0.17 for 99 % and 0.25 for all; in Umbral Plains 0.12, 0.19 and 0.22.
- An edge's samples are counted and evaluated from its lower welded corner, so both triangles on it make the same
  points bit for bit and no crack opens.

#### Smoothed ground: levels

The same ground is also kept in two coarser index lists over the same vertices (`Zone::draw_terrain_levels`), for
drawing it far away ("Far Smooth Ground is drawn coarser" above).

| Level | What |
|---|---|
| 0 | as above |
| 1 | every edge in half as many segments (3 make 2) |
| 2 | the file's own triangles |

- A source triangle belongs to the 128-unit cell of its flat centroid, from its corners as the file has them
  (`assets/zone_cell.h`); a cell is drawn at one level.
- An edge between two cells keeps level 0's segments at every level, so neighbours fit whatever their levels.
- Vertex attributes are linear over the source triangle, so a coarser level moves the shape, not the shading.
- `Zone::draw_terrain_error` holds how far level 0 lies off each level over each terrain triangle, measured as the
  zone loads: the largest distance from a level 0 vertex to the level's surface there.

## Mesh tangents

A normal map says which way each texel tilts relative to the texture's u and v; to light it, the renderer needs the
way u and v run across the surface, the tangent frame. The game's meshes store none. The renderers worked the frame out
per pixel from the screen derivatives (Schüler, "Normal Mapping Without Precomputed Tangents"; `lighting.glsl`
`pack_normal`), which is flat over each triangle (the triangles show through the bumps), shimmers at grazing angles,
and only knows the triangle it is on.

Hailstone computes the tangents itself (`assets/mesh_tangents.h`). It is Hailstone's own; the original's bump mapping
is not followed.

- **When:** as the mesh is built, in the work that already loads it: the zone's geometry in `ZoneRenderer::prepare`
  (the zone's own triangles in the world, welded across its meshes; the instanced models in their own space), a placed
  object's (doors, ground items) in `ObjectRenderer::add_model`, a character's as it is dressed
  (`CharacterLibrary::dress`, off the render thread; a model's undressed mesh in `ActorRenderer::default_mesh`). No
  mesh waits for tangents after its first draw. M2 and glTF models come in as zone models or held
  items and take them there; a glTF file's own `TANGENT` attribute is not read.
- **Zone preparation** skips tangents for geometry with no normal maps. Where only some materials name a
  normal map, the renderer builds frames for the vertices those materials use. All matching corners still
  contribute to the frame across material boundaries. An active texture pack with material maps keeps the
  full calculation since its maps resolve later, while decoding the textures.
- **Characters:** a WLD character's vertices are stored in their bones' spaces, so a triangle across two bones cannot be
  measured as stored. `assets::add_character_tangents` skins the mesh into the model's rest pose (as `dressed_bounds`
  does), works the tangents out there, and turns each back into its vertex's skin space with its handedness;
  `actor.vert` skins it as it skins the normal and turns the handedness by the skin's determinant. An animated pose
  bends the tangent with the bones, as it does the normal.
- **How:** each triangle's tangent and bitangent from its positions and texture coordinates (Lengyel), counted at each
  corner by the corner's angle. Corners at the same place with the same texture coordinates are welded, within a mesh
  and across the zone's meshes, so a surface drawn as several meshes shades as one. Each vertex's tangent is made
  square to its own normal; its w (+1 or -1) is the handedness, the bitangent `cross(n, t) * w`.
- **None:** a vertex whose triangles' texture coordinates collapse, or whose triangles disagree on the handedness (the
  seam of a mirrored texture), has no tangent (all 0). No vertex is split, so the meshes' indices and every table built
  over them stay as they are. A triangle touching such a vertex interpolates an |w| under 1, and the shaders
  (`tangent_frame`) take the per-pixel frame there, as before.
- **GPU:** four signed bytes a vertex (`R8G8B8A8_SNORM`). `zone.vert` turns an instanced model's tangent by the
  placement's own rows (not the normal's matrix) and an animated object's by its motion, and turns the handedness where
  a placement mirrors; `object.vert` the same by the object's matrix.
- **Used by:** the EQG zone materials' normal maps (`zone.frag` `mapped_normal`) and a texture pack's normal maps on
  zones, placed objects and characters (`PACK_NORMAL_T`), and characters' native armour and held-item maps
  (`actor.frag` `armor_normal_vector`). Plain EQG creature bodies draw no normal map at all (their materials keep the
  plain path), so they gain nothing. Not changed: the relief's parallax (it needs the texture coordinates' gradients, which the screen derivatives give),
  and the water's ripples (on a flat surface, already smooth).
- `display.mesh_tangents` (on by default) and the viewer's `--no-mesh-tangents`: off, every vertex has none and the
  maps take the per-pixel frame everywhere. Taken by meshes built after the change (the next zone).

## Texture overrides

Replacement textures, such as upscaled packs, go in a pack folder under `textures/` of the Hailstone folder
(`docs/layout.md`): `textures/default/` when `display.texture_folder` is empty, else the pack it names, or any folder by
absolute path (`off` for none; the viewer's `--textures DIR`). `assets/texture_overrides.h` indexes it at start.

The zone renderer skips pack material maps for an empty or disabled pack and when a native normal map or
specular highlight takes precedence. For other surfaces it reuses the diffuse lookup's content hash and row
orientation for the normal, roughness and height lookups. The zone log counts absent files, decoding failures
and exhausted texture slots separately. An absent optional pack map keeps the underlying surface.

A file stands in for the game texture of the same name whatever the extension or case (`KBARKD.BMP` <-
`kbarkd.png`). Which file wins:

- a file in a subfolder named after a zone (`textures/gfaydark/kbarkd.png`) is used in that zone first;
- elsewhere a file at the top of the folder wins over one in a subfolder;
- between files at the same depth, the first by path wins.

Any size works (the UVs are fractions of the texture).

- **Formats:** PNG (`assets/png_read.h`: every colour type and bit depth, tRNS, interlaced; at most 16384 on a side
  and 8192 x 8192 pixels in all, and refused when the header asks more than 1032 times the compressed data, so a
  forged header cannot make it allocate gigabytes), DDS, BMP and TGA.
- **Where:** zone geometry and placed objects, characters (including the layered textures), doors and ground items,
  the sky and spell particles. Not icons or the UI.
- **Orientation:** an override is taken as upright, as in an image viewer (`texdump` writes them so).
  `decode_game_texture` turns it the way the game's rows go: a BMP's bottom-origin rows for the WLD meshes, a DDS's
  top-origin rows. The EQG models and zones use DDS only, whatever the name.
- **Cut-outs:** a masked material's override keeps its own alpha. A fully opaque one takes the game's transparent
  texels instead, scaled up.
- **Mips:** built from the override as for the game's textures.

An upscale costs video memory by its area: 4x on each side is 16 times the texels, uncompressed. The zone renderer
logs how many textures it replaced.

### Adaptive texture streaming

On a device with BC textures and no shared GPU texture broker, the zone renderer streams built packs for
opaque scenery. The regular upload path stays in use for the game's own files, animated and cut-out
textures, water, special effects, single-level overrides and characters. A slot used by both a cut-out
and an opaque material stays full size.

- **At zone load** the renderer checks which materials share each texture variant before decoding.
  For eligible DDS files it reads a 148-byte prefix, checks the mip sizes against the length of the file
  and seeks to the first level at most 256 texels across. Only that level and the smaller ones are
  loaded for the initial upload. This applies to
  BC7 colour, BC5 normal and BC4 roughness or height maps over 256 and up to 4096 texels on the longest
  side. Generated terrain tiles keep their full images for comparison when sharing slots.
  The small chain stays on the GPU. A missing or changed pack file leaves it usable.
- **Every 12 frames** the nearest chunk using each image sets its priority. At 1080p the renderer requests
  full detail within 240 world units and keeps it out to 300. The request distance scales with scene
  height, clamped to 160–480 units. The horizon alone does not request full detail.
- **Budget** for extra full chains is at most one eighth of the largest device-local heap's reported budget,
  leaving 10% free for other work. VMA estimates usage when driver budgets are unavailable. Nearer images
  win when space runs low. The estimate counts compressed payloads, excluding allocation padding and
  images awaiting GPU retirement. Nearby textures cost the full chain plus their permanent small chain.
- **Transitions** use one outstanding file-thread read per zone and at most one new upload per frame.
  When detail is needed the reader loads the complete chain from the original path. It checks the
  file size, modification time and fingerprints of the header and small levels. An edit confined to
  skipped blocks that preserves the timestamp and file size can go undetected. A sampler changes the
  finest available mip by a quarter level per frame. Each frame slot has its own descriptors, updated before
  recording the shadows and scene. Old views retire through `VkContext`.
- **Comparison** set `HAILSTONE_TEXTURE_STREAM_MIB=0` before launching to load everything at full size.
  A positive whole number caps the extra detail in MiB. Unset uses the automatic budget. The viewer
  logs the initial and full payload sizes and the number of bytes skipped by seeking. Filesystem
  buffering and read-ahead can affect physical I/O. With `--verbose` it also logs promotions, evictions and
  remaining detail bytes when the zone is released.

### Built packs (tools/texpack)

`texpack` and `tools/texpack/upscale.py` build an HD pack of every texture in the player's own asset folder. The
pack derives from the game's files, so it is built on each machine and never shipped.

Hailstone Texture Studio (projecthailstone/hailstone-texstudio, a tool add-on: docs/addons.md "Tools") does the same
in one windowed program, on any GPU through ncnn's Vulkan compute, with no Python. `src/texpack` is shared by both
(the scan, the upscale rules behind `texpack::Model`, the three-stage build and the pack's files).

The three-stage build (`texpack::PackJob`: a reader, the GPU worker, a pool of encoders) bounds the textures between
its reader and its encoders by their estimated bytes as well as their count: their sources and pack images may hold
`JobOptions::memory_budget` at once (4 GiB by default; one texture always goes, however large). By count alone, 30
of the largest textures held 10 to 30 GiB.

1. `texpack export ASSETDIR WORK` writes each distinct texture once, keyed by `texture_content_hash` of its file
   (about 61,000 in the RoF2 install, in about a minute).
   - A member named `.bmp`, `.dds` or `.tga` is read whole; any other only when its first four bytes are a DDS or BMP
     magic.
   - Output: `WORK/src/<hash>.png` upright, with `<hash>.m.png` (the masked variant of an 8-bit BMP whose palette
     index 0 is used) and `<hash>.k.png` (the variant without its colour key, `remove_color_key`).
   - `WORK/manifest.jsonl` holds the names, archives, size, stored format and alpha kind.
   - Exporting into an existing work folder again adds missing variants; then run `upscale.py` (it makes only what is
     missing) and `texpack build`.
2. `upscale.py WORK MODELS` (PyTorch through spandrel, on ROCm or CUDA) produces `WORK/up/`:
   - the colour at 2x: PBRify's 4x SPAN upscaler (CC0, made for 2000s game textures; it also removes DXT1 blocks
     and dithering), Lanczos-filtered down to 2x;
   - `<hash>.n.png` (PBRify NormalV3) and `<hash>.r.png` (PBRify RoughnessV2) from that colour.

   Details:
   - Tiling textures are wrapped by 16 texels before every model and cropped after, so no seam shows; character
     skins (`_chr` archives) are reflected instead.
   - The masked and keyed variants' transparent texels get their neighbours' colour first. A DDS's colour under
     alpha 0 is upscaled as stored, since opaque materials draw it. Cut-out alpha is Lanczos-scaled and thresholded.
   - Textures of 16 texels or less, the game's own normal maps and EQG data maps (coverage, palettes, masks) are
     only Lanczos-scaled and get no maps.
   - The built-in upscaler (`texpack::upscale_texture`) refuses a texture whose output, or its colour model's padded
     output, would pass 8192 x 8192 texels (`kMaxUpscaleTexels`); the job notes the error and goes on.
   - A stopped run resumes.
   - `--redo-alpha STAMP` remakes the textures with an alpha channel whose outputs are older than the file STAMP (for
     work folders upscaled while a DDS's colour under alpha 0 was still overwritten, which shows the hero's forge
     plates as flat dark colour). Touch STAMP once, run, then `texpack build` again; it re-encodes only changed files.
   - The whole set takes about 7 to 11 hours on a mid-range GPU (the DAT upscaler, a little sharper, is ten times
     slower).
3. `texpack build WORK PACK` writes `PACK/by-hash/<hash>[.m|.n|.r].dds` as DX10 DDS files with full mip chains
   (bc7enc_rdo):
   - the colour as BC7, its mips from `build_color_mips`. `decode_game_texture` takes the keyed variant
     (`<hash>.k.dds`) for a material that reads the texture's alpha (`TextureOptions::reads_alpha`), the plain file
     for an opaque one;
   - normals as BC5, the mips averaged and renormalised;
   - roughness as BC4;
   - a photo material tile's height map (`.h`, "Photo materials") as BC4.

   Each file is stored in the rows the WLD meshes read: a BMP source's are flipped, and its normal map's green
   inverted with them, so every pack normal map has green toward +v (PBRify's normals are DirectX's way).

   Every pack file, the studio's scan cache and the PNGs of `texpack export` are checked after their last write and
   flush, the first two through a temporary file renamed into place (`core/atomic_file.h`). A failed write counts
   as a failure and leaves no short file a resumed build would take as made; a folder named like a pack file is not
   one.

Set up once (Linux, AMD):

    uv venv -p 3.12 venv && uv pip install -p venv/bin/python --index-url https://download.pytorch.org/whl/rocm7.2 torch torchvision
    uv pip install -p venv/bin/python spandrel pillow numpy

The models come from github.com/Kim2091/PBRify_Remix: `4x-PBRify_UpscalerSPANV4.pth`, `1x-PBRify_NormalV3.pth` and
`1x-PBRify_RoughnessV2.pth`, from its ComfyUI release zip.

At run time:
- A pack file with its own mips is used as stored, keeping its compression on the GPU.
- `by-hash/` files win over names: `w1` is a different image in each city. A server's changed file misses its
  hash, so it keeps its own look.
- A masked material takes `.m`.
- The maps (`decode_texture_map`) shade zones, placed objects and characters in the modern lighting: the normal map
  on the mesh's tangents ("Mesh tangents"; triangles without them on a cotangent frame from screen derivatives;
  shadows keep the surface's own normal),
  and the sun's and moon's GGX highlight from the roughness map, its 0..1 mapped onto a roughness of 0.5..1 (the
  game's surfaces are never polished).
- A height map draws the zone's opaque classic surfaces in relief ("Relief").
- `display.material_maps` (on by default) and the viewer's `--no-material-maps` turn the maps off.
- `display.mesh_tangents` (on by default) and the viewer's `--no-mesh-tangents` put the maps back on the per-pixel
  frame, to compare ("Mesh tangents").
- Every viewer, the model viewer too, takes `--textures`.

### Photo materials

A built pack can rebuild a classic zone's hand-painted ground from tiling photo textures (Poly Haven's, CC0) instead
of upscaling it (`texpack/materials.h`; Hailstone Texture Studio's "Photo ground materials"). The rules are data the
studio ships:

- `materials.txt` names each material: Poly Haven asset, metres one repeat shows, magnification, detail strength,
  how much of the original's painted shading it keeps, and its colour in the art.
- A file per zone (`qeytoqrg.txt`) gives each of the zone's textures one material or two
  (`hhdrockgrass1 = grass greyrock`; `sharp` for small shapes such as a path's flagstones). Its name is the zone's
  short name (letters, digits and `_`): any other `.txt` file beside `materials.txt` (`...txt`, zone `..`, would
  put its trees in the pack folder itself) stops the rules from loading, and `write_tree` refuses such a zone too.
- A zone file may set a material's colour in that zone's art (`colour grass = 0.30 0.27 0.12`), for its own tiles
  only, so one material (its photos loaded once) serves zones whose art differs.

- **Scale:** each texture's world units per repeat are measured on the zone's ground (the area-weighted median over
  its triangles). A material repeats a power of two times across a tile, so a tile and its transitions show it at one
  scale. An EQ unit is taken as a foot.
- **Two materials:** the original is split by a 2-means on its blurred chromaticity, seeded with the two materials'
  colours (brightness barely counts, so painted shadows are not taken for grass). The photos are blended along that
  split, the edge moved by their displacement maps.
- **Detail transfer:** the result keeps the original's colour above about 6 of its texels (1.5 for `sharp`) and takes
  only the photos' luminance detail below that, with part of the original's painted shading, so a rebuilt tile keeps
  the zone's palette and meets the tiles round it.
- **Height:** with the maps, a tile also gets a height map (`.h`): the materials' displacement maps (each brought to a
  mean of 0 and a deviation of 1) blended as the photos are, times each material's `relief` (1 unless
  `materials.txt` sets it, 0..4; grass lower than rock), 0.18 of the map's range a deviation, about its middle. A
  pack made before height maps gains only them on its next build; a texture given back to the upscaler loses its
  height map.
- **Files:** colour, normal, roughness and height maps go through the pack's encoder (BC7, BC5, BC4 with mips), at 512 x the
  pack's scale on a side. A texture with alpha or a variant, or not square, is upscaled.
- **Resuming:** `PACK/materials.txt` records the rules each tile was made by; a build remakes a tile when its rules
  change, and gives a texture back to the upscaler when the rules drop it.
- **Fetching:** the 1K JPEG diffuse, `nor_dx`, rough and disp maps of each asset from Poly Haven's download host,
  once, into the studio's cache.

The studio has rules for the original game's 34 outdoor zones (not the expansions', not the revamped ones; in cities
the ground only). A texture also drawn with a cut-out somewhere stays with the upscaler. Seen in the zone viewer, not
in a live session: the layout and seams hold; the photos' repeat still shows on large flat areas.

### Relief

A pack's height map (`.h`) draws a zone's surface in relief: parallax occlusion mapping in `shaders/zone.frag`
(`relief`). It is Hailstone's own; the original draws flat textures. `display.relief` (Options > Graphics & Display, Ground
Relief; on by default, off on the Low tier) switches it at once; the viewer takes `--no-relief`.

- **Where:** the classic effect's opaque surfaces with a pack's normal or roughness map, in the modern lighting
  (`ZoneRenderer::Draw::height_slot`, sent in `params.w`). Not alpha-tested or blended ones: the depth pre-pass
  (`zone_depth.frag`) tests the alpha at the unmoved texture coordinates. Not water or lava, placed objects or
  characters.
- **How:** the view ray is marched down through the height field (8 to 24 steps, more at grazing angles, refined
  between the last two), and the colour, normal and roughness are read where it meets it. The frame is the texture
  coordinates' gradients along the surface, from the screen derivatives (the meshes have no tangents).
- **Depth:** 0.6 world units from the map's 0 to its 1, faded out between 120 and 260 units away and at grazing
  angles (where the steps would show).
- **Shadow:** a second march toward the sun or moon from where the ray met the field shadows the relief itself
  (the sun's term only). It is soft (what rises over the ray further from the hit counts for less) and takes at
  most 0.8 of the sun: hard and full, a small stone's shadow read as a hole in the ground.
- **What stays flat:** the depth buffer and the silhouettes (writing a depth would turn off the early depth test and
  move what the temporal passes rely on), and the sun's shadow map.
- **Cost:** in Qeynos Hills at 1280 x 720 on an RX 9060 XT, the zone pass took 0.1 to 0.2 ms more with relief and
  pack maps than with the colour alone (zone viewer, `--gpu-timing`).

### Model overrides

A texture pack can replace a zone's placed objects: `PACK/models/<zone>/<object>.glb`, a binary glTF 2.0 file named
after the object (`TREE1_ACTORDEF` or `TREE1`, any case), is drawn in its place (`assets/model_overrides.h`, read
with cgltf). The pack folder is the one `display.texture_folder` (the viewer's `--textures`) chooses; files are read
as each zone loads. An extension may read other kinds of model file there: its `register_model_loader` names the file
extension, and `<object>.<extension>` then stands in as a `.glb` does ([extensions.md](extensions.md) "Hooks").

A deliberate difference from the original, and the look only: collision, picking, ladders and the ambient probe keep
the game's mesh, so where a player can walk does not change.

- **Frame:** glTF's own, Y up, in EQ units; glTF (x, y, z) is the zone's (x, -z, y). Front faces are
  counter-clockwise. Node transforms are applied.
- **Materials:** a base colour texture is named by its image's URI, looked up as a replacement texture is (the zone's
  subfolder first), any extension, with its `.n` and `.r` maps. `MASK` is drawn as a cut-out, `BLEND` at 50 %,
  `doubleSided` without culling. Images inside the file and buffers outside it are refused.
- **Made for a mesh:** a file whose `asset.extras.hailstone_source` holds the hash of the game mesh it was made for
  (`object_mesh_hash`, 16 hex digits) is used only on that mesh, so a game update that changes the object turns it
  off. One without (made by hand) is used on any object of that name in the zone.
- **Instanced:** each replacement mesh is kept once and drawn at every placement with a per-instance transform
  (`GpuInstance`); neighbouring placements in view go in one call. With generated trees this cuts GPU geometry by
  about 70x against a copy per placement.
- **Light:** a placement's baked light is averaged into the instance's tint, which multiplies the replacement's own
  vertex colours.
- **Plants:** a replacement sways in the wind as the game's object would (`is_plant`): its cut-out parts flutter.
  One with levels of detail (a generated tree) does not flutter; its branches sway whole (`render::plant_sway`,
  `assets::Mesh::sway_heights`).
  - The generator stores each vertex's sway height in the second UV set (glTF TEXCOORD_1, asset extras
    `hailstone_sway`): a branch and its sprays take its root's height, so its crossing cards move together (a
    per-vertex sway or flutter makes leaves seem to flip).
  - A generated tree from a pack built before sway heights were stored (no `hailstone_sway`) stands still.
- **Levels of detail:** a node's extras `{"hailstone_lod": [near, far]}` draw its meshes only from `near` to `far`
  world units from the camera. Bands are chosen by the camera's distance to the placement (`render/lod_bands.h`), so a
  whole tree changes level together.
  - The scene and the depth pre-pass fade one level into the next across 20 % of the distance where they meet: both
    are drawn, each sample shows exactly one (`coverage.glsl lod_fade_samples`), so the tree dissolves instead of
    jumping. Nine steps a pixel with 8x MSAA; without MSAA, a dither.
  - Shadows need less detail: the sun's two nearest cascades draw at least the second level (the camera's where
    coarser), the two further ones the last; a light's shadow cube always the second. Shadows do not fade and take
    the camera's position of the frame before. A banded draw is not merged into the untextured shadow casters.
  - `display.tree_detail` (Options, Tree Detail Distance, 50 to 200 %) scales every band's distances.

In classic West Karana, three TREE72 willows stop above the terrain. The renderer extends their bottom rings
below the ground on the original mesh and on generated trees at every detail level. These three share a separate
generated model so the other willows keep their shape. Collision and picking still use the original placements.

### Distant EQG trees

Vulkan shares a mesh among repeated upright EQG trees. It checks the bounds of whole stands before testing individual trees. At a distance of 26 times the model height
(at least 1,500 world units at normal detail), it fades to two crossed cards made from the tree's own
textures. The transition spans 20% of that distance. Nearby trees retain their wind motion and the
nearest sun cascades retain the branches. The cards use four triangles per tree and stay still.

This applies to up to 16 dense plant models with at least 128 placements each and no individual
vertex lighting. Animated models, replacements and zones with texture packs keep their existing
rendering. If an image is unavailable or texture slots run out, the full model stays in use.
The transition affects drawing only. Collision, navigation and tree placement stay the same.

### Generated trees

Hailstone Texture Studio's "Generated trees" regrows a classic zone's trees (`texpack/trees.h`) as model overrides
with their textures (BC7 with mips; the bark's normal and roughness maps as `.n` and `.r`). The game's trees are a
trunk of a few solid prisms under crossed cut-out cards. Each new tree is fitted to the game's:

- **Trunk:** the prisms' rings make the skeleton; a limb that is a prism of its own hangs from the ring nearest its
  root. The bark is a tube at 0.8 x the prism corners' distance, so a player stopped by the collision stands at the
  bark. A model with a trunk or leaf point that is not a number or lies more than 20,000 units out is not regrown.
- **Leaves:** points spread over the cards, kept where the texture is opaque, give the crown's shape. Colours are
  picked from the texture's opaque texels, then scaled to its mean, so an autumn tree keeps its yellows.
- **Styles:**
  - A pine (a single upright trunk up into leaves widest low down) grows whorls of drooping branches with two
    crossed needle sprays up a leader: whorls three units apart or more (9 to 18), four to six branches each. No
    clump of crossed cards at a branch's end: its upright card showed as a flat slab and flickered in the sway.
  - A broadleaf tree grows branches into the crown by space colonisation (Runions, Lane and Prusinkiewicz 2007),
    with leaf clusters at their tips.
  - A willow hangs strands from its upper branches.
  - A dead tree (`dead`) grows a few long limbs from its upper trunk, forking once, with drawn bare twigs.
  - A palm (`palm`) carries its trunk up to near the top of the game's leaves, then springs two dozen arching fronds.
  - The rules may name the style (`tree tree71 = willow bark`); `auto` takes pine or broadleaf by shape.
- **Bark:** a Poly Haven photo material scaled to the game bark's mean colour, or a drawn one.
- **Levels of detail:**
  - Near: the tree, to twice its height (at least 200 units).
  - Middle: the same leaf cards, each one straight quad; about half the sides, no thin branches. The leaves stay the
    same where levels meet (fewer, bigger cards flicker over a forest).
  - Far, from eight times its height (at least 600 units): three crossed cards and a level one, with a picture of
    the near tree from the side and from above, rendered by the generator.
  - The near and middle levels are built together, so they have one shape.
- **Cards cut to their leaves:** each quad of a leaf card strip is clipped, in texture space, to its texture's
  outline (`card_outline`: the convex hull of the non-transparent texels, cut to six corners). It costs triangles and
  saves pixels the alpha test would discard (a pine's card keeps under half its area).

#### Generated trees: leaf shimmer

Each fix stops something that shimmered as the camera moved or a spray swayed:

- Gaps up to a few dozen texels inside a spray or cluster (3.5 % of the picture's side for needles, 3 % for leaves)
  are filled with a shadowed base, so a spray is cut out along its outer edge only.
- A needle spray's two layers are close in shade; its twigs a darker shade of the needles, not brown.
- Each needle's shade goes only 0.4 of the way from the spray's mean towards its palette colour; gaps are filled at
  0.8 of the mean. Stark light and dark needles a few texels wide flicker.

Together these about halve the changing pixels in a flight over a forest, close to the game's own trees.

#### Generated trees: cost

Triangles a tree: about 1,600 to 7,200 at the near level (12,000 to 20,000 for the few biggest broadleaf trees),
1,000 to 3,000 at the middle, 8 at the far. Each kind of tree is stored once (instanced), so the triangles cost no
memory per tree. A forest view costs roughly 10-15 % more frame time than the game's own trees.

#### Generated trees: rules

Rules are lines of the studio's zone files: `tree <object> = <style> [<bark material>]`, the object a name of
letters, digits, `_` and `-` (it names the tree's files). The 34 zones with ground rules have them (129 trees in
the 30 that have trees). A tree comes out the same on every build (its seed is its zone and name).

Seen in the zone viewer, not in a live session. Open: leaves thin out in the smaller mips of a cut-out.

## Camera obstruction fading

In Modern, open Options > Graphics & Display > Camera Obstruction Fading. In Gamepad, open Options > Camera.
In third person, your character and gear fade together by default when the camera gets too close.
Turn on **Your Equipment** to let a sword, shield or separately attached helmet fade on its own
when it gets between the camera and your head or upper body.
Armour built into the character mesh stays with the body. First person already hides the view actor.
It checks a short distance ahead for opted-in allies and companions. Isometric, character previews and
remote views keep their own visibility rules.

| Setting in hailstone.ini | Default | What it changes |
|---|---|---|
| `camera.fade_enabled` | on | Enable camera obstruction fading |
| `camera.fade_equipment` | off | Separate primary, secondary and head attachments, including their effects |
| `camera.fade_self` | on | Your body and what it wears when the camera is close |
| `camera.fade_allies` | off | Players on your group or raid roster |
| `camera.fade_pets` | off | Your pets, group or raid members' pets and identified allied mercenaries |
| `camera.fade_minimum` | 15 | Minimum opacity in percent (5 to 80). Your body keeps 5 points more, allies and pets 10 more. |

Mounts and the current target stay solid. Unidentified NPCs, duel opponents and PvP players stay solid too. The two
optional ally settings do nothing under PvP server rules or while you are flagged for PvP. A faded ally
can still take a click. The camera never changes targeting, line of sight, spell visibility or collision.

`app::camera_obstruction` uses the final camera after collision and the last drawn poses. It clips narrow
segments against oriented body bounds and the rest boxes of attachments in the moving bones' frames.
The bounds approximate a silhouette, so gaps between limbs and an item's own animation can differ from
the test. No mesh is skinned for camera rays. Fading takes 0.15 seconds and returning takes 0.30 seconds.
The renderer applies the opacity to the main view, leaving the seat pose, shadow and reflection intact.

## The isometric camera's cut

In the isometric camera (`docs/isometric.md`), `zone.frag`, `object.frag` and `flora.frag` drop the pixels of what
stands between camera and player (`reveal_discard` in `shaders/lighting.glsl`, from `game/iso_occlusion.h`). Off, as
in every other camera, when `reveal_origin.w` and `reveal_roof.w` are 0.

Against a 4x4 ordered dither, it cuts either:

- a cone round the camera-to-player line, above the player's feet and nearer than them; or
- (`reveal_roof`) everything over a height within a flat radius of the player.

The shadow passes do not. That camera's click marker and hover ring are extra `TargetRingRenderer`s. The player's
silhouette is a further actor pipeline (`shaders/actor_silhouette.frag`: depth test LESS, no depth write,
premultiplied blend, opaque parts only), drawn before the actors.

## Name plates

#### Name plates: colours

- **NPCs:** the spawn's consider colour (`game::con_rgb` of `game::con_level`, as Hailstone's target plate), not
  this client's yellow (255, 220, 120). Set **Con-Coloured NPC Names** under Nameplate Manager > Standard Names
  in Modern or Options > Interface in Gamepad (`con_name_colour` in the UI API).
  It is saved as `display.con_name_colour` in `hailstone.ini`. Turn it off for yellow names.
- **Mercenaries:** the original's amber (`#e1b511`, `game::mercenary_name_colour`).
- **Corpses:** grey. **Other players:** light blue.
- **Target:** its consider colour in both settings.
- **GMs:** green (`#1da64b`) as the original draws them (`game::gm_name_colour`), with no option: a spawn with the gm
  flag that is not a live NPC (type 1) and is neither anonymous nor roleplaying (Anon field 0; `/anon` and `/roleplay`
  both drop it), the player's own GM character included.
  - A corpse is never green, a deliberate difference: the original keeps the green on a corpse that carries the
    flag. Stock EQEmu sends corpses without it.
  - A targeted GM keeps the green, this client's choice; the original fades the target's tint toward white.

An NPC's plate ends with its level and class, `" [12 WAR]"`, while the QoL tab's NPC Level and NPC Class are on (both
by default; Hailstone's, the original's name sprites show neither; docs/dev-ui.md "QoL tab").

The other colours are not the original's: it gives every NPC but a mercenary one fixed teal tint (`#17b8ad`) and only
flashes the target's toward white. The con-coloured target plate is Hailstone's look too (`draw_nameplates`).
Checked: PlayerClient::SetNameSpriteTint @0x58bf00.

#### Name plates: the tint's byte order

SetNameSpriteTint hands three bytes to the actor's `SetStringSpriteTint(const RGB*)` in the order blue, green, red:

- eqlib declares the slot with its `RGB` type, whose bytes are Blue, Green, Red, Alpha (a little-endian 0xAARRGGBB,
  the D3D colour).
- MacroQuest2's caption colours call the same slot with 0xAARRGGBB con colours, and those names show in their con
  colours.
- The original's own tints agree: PvP names, bytes 14 14 a6, come out red; the evil races' PvP-team names orange-red
  (00 80 ff), the elves' yellow (00 ff ff).

So the bytes 4b a6 1d are the green `#1da64b`, a mercenary's 11 b5 e1 are amber `#e1b511`, and the NPC tint ad b8 17
is teal `#17b8ad`. The rof2decomp rewrite's `set(r, g, b)` names the bytes in memory order, not red first. Which name
sprites are drawn, and their parts: docs/mechanics.md "Name sprites".
Checked: CActorInterface vtable +0x190, CHierarchicalActor::vf100 @0x10040f00 (EQGraphicsDX9.dll).

#### Name plates: hidden by geometry

The plates are a 2D overlay. Each name goes through a pipeline of ours (`app/nameplate_layer.h`,
`shaders/plate_depth.*`) that tests its pixels against the frame's scene depth (`VkContext::overlay_depth_view`):
text behind a surface more than 3 units nearer than the plate's head is not drawn. This depth test is Hailstone's own
rendering rule.

The Direct3D 12 module runs the same shaders (`rhi::kDepthTestsPlates`, `app/nameplate_module.h`). A draw callback
marks each name's text with its depth terms (`ui::plate_depth_callback`, `rhi::kPlateSurface`, whose light is the
shader's `Plate` block). The module draws that text with `plate_depth.vert` and `plate_depth.frag`, translated by
SPIRV-Cross, against its scene depth after the post pass:

- the fragment shader is built for the module's conventional depth (`HAILSTONE_CONVENTIONAL_DEPTH`), and with MSAA for
  its multisampled depth (`HAILSTONE_MSAA_DEPTH`, sample zero);
- Vulkan's descriptor sets become register spaces, which the module's root signature gives the plates beside its own,
  so no other root signature is bound among the overlays.

A renderer module without it (Metal, OpenGL) hides a whole name by the cached line of sight to its head
(`app/overlay_sight.h`), as the chat bubbles are with every renderer. A frame casts 24 rays at most, the names and
bubbles cast longest ago first, so in a crowd each keeps its turn while the camera moves.

- Walls, objects, doors and characters can occlude a name; a pole or wall edge hides only the covered pixels.
- **Target Name Through Walls** (`display.target_plate_through_walls`, off by default) allows the target's name to
  show through geometry.
- **Show plates through walls** in the Nameplate Manager's shared Visibility settings lets all custom plates
  drawn by the Manager show through scene geometry, including closed doors.
- An add-on's [nameplate overlay](plugins.md#decorating-a-visible-caption) follows the caption's depth and
  fading settings. It sits above the standard or custom nameplate and leaves the clickable area unchanged.
- Hidden pixels are dropped. The viewer's `--plate-test-ghost A` can still draw the test names behind the scene with
  an alpha A.

#### Name plates: position

Standard names appear within 250 units of the camera. The Nameplate Manager can set a shorter range for custom
plates. Your current target's plate ignores both distances while its head is on screen. The usual visibility and
occlusion rules still apply.

The plate's bottom edge sits 1.5 units above the model's top. A larger name or more lines grow upward.
The top normally comes from the rest pose. For classic models whose entire body stands above that pose,
such as Drixies, the client uses the top of the first standing frame (`P01`, falling back to `O01`).
The name stays steady as the wings move. A rider's head is its model's rest top in its mount's seat bone frame
(`ActorRenderer::rider_top`). There is no stacking, distance fade, height timer or runtime tuning command in this
version.

`CharacterModel::measure_wld_bounds` measures this once when loading the model. For these hovering bodies it
also bounds the vertices across the skeleton's native clips, using the same bone limits as held items. The view,
shadow and mouse tests use this reach before posing the actor. Neither the spawn position nor the target
ring moves.

#### Name plates: text style

Set the text style in Modern under **EQ → UI Managers → Nameplate Manager → Standard Names**, or in Gamepad under
**Options → Interface**. The settings are kept per character (hailstone.ini keys `display.plate_*`).

| Option | Key | Default | What it does |
|---|---|---|---|
| `plate_font_face` | `display.plate_font_face` | empty | A font family as /fontface lists them (the system's and Hailstone's own `fonts/`); empty or not found: the UI's font. |
| `plate_font_size` | `display.plate_font_size` | 15 | Points at 100 % UI scale, 8 to 48. |
| `plate_font_bold` | `display.plate_font_bold` | 0 | The face's bold file; a face with none is struck twice, a pixel apart. |
| `plate_edge` | `display.plate_edge` | 0 | 0 drop shadow one pixel down and right, 1 dark outline all round, 2 none. |
| `plate_far_scale` | `display.plate_far_scale` | 100 | A name's size at 250 units and beyond, in %, 25 to 100. |
| `plate_tag_scale` | `display.plate_tag_scale` | 100 | The lines under the name (a guild, an NPC's owner line) in % of the name's size, 50 to 100. |
| `plate_full_names` | `display.plate_full_names` | 0 | Widen built-in custom nameplates to display the complete name and its guild or owner line. |

- `plate_font_size`: the names get a font of their own in the atlas at this size, so a large name is not an enlarged
  small one.
- `plate_edge` 1: the outline is thicker for larger names.
- `plate_far_scale`: a name's size falls evenly with the head's distance (`game::plate_distance_factor`); 100 keeps
  every name one size.
- A change rebuilds the font atlas at the next frame, as /fontface does.

#### Name plates: overlap

Overlapping names are drawn farthest first, so the nearer lies over the farther (a deliberate difference; the
original's name sprites sort by depth alone).

- A covered name fades to `game::kPlateCoveredAlpha` (0.1), by the largest share of its box one nearer box covers:
  nothing under `game::kPlateFadeFrom` (10 %), all of it from `game::kPlateFadeTo` (20 %), smoothstep between
  (`game/nameplate_overlap.h`). The alpha follows its goal smoothly (tau 0.3 s).
- Overlap never dims the target.
- Spread-out names use a grid to find overlaps. When a tight crowd would need more than twelve grid entries
  per name on average, the client checks covers in reverse draw order instead. It stops at the first equal or
  greater depth, or as soon as a cover reaches the full fade. The target counts as nearer at any depth.
- Option `plate_overlap_fade` (**Fade Overlapping Names**, `display.plate_overlap_fade`, default on).
  Off, overlapping names retain their own opacity, still nearer over farther.

Standard names and custom nameplates, including Classic, can [fade while idle](dev-ui.md#transparency-and-fading).
In Nameplate Manager choose **Standard Names → Idle fading** or **Design → Shared defaults → Visibility**,
then **Apply draft**. Each spawn has its own timer. Turning the camera away and back
doesn't restart it. The client retains off-screen timers for up to a minute, trimming them earlier in a crowded
zone. A new spawn that reuses an ID gets a fresh timer. Hover uses the current pointer and the plate's
rectangle after overlap separation, even at zero opacity.
Idle fading multiplies the plate's existing opacity after overlap handling. It includes the target highlight,
guild or owner line and any attached overlay. An add-on that replaces the entire plate controls its own opacity.

The target's highlight (dark plate, edge in its colour, bobbing marker) is set by **Highlight Target Name**
(`display.target_plate_highlight`, default on). If the depth pipeline cannot be made
(a missing shader), the log says so and the names are drawn over the scene.

#### Name plates: offline check

This uses the zone viewer, no server. It needs a GPU, a display and the game folder, so it is not in
`hailstone_tests`. `tools/probe_test.py --hailstone build/hailstone/hailstone --game-dir DIR` runs the viewer twice
in the Bazaar:

1. `--plate-test` draws test names (magenta) through the client's `NameplateLayer`, each placed by CPU rays into the
   zone (`app/plate_test.h`): in front of everything it covers, behind it all, or in between.
2. `--plate-test-no-depth` draws the same names with no depth test.

The script counts each name's magenta pixels in both screenshots: a front name must keep 95 %, a behind name lose
all but 2 %, a partial one lose some. The CPU side is in `tests/plate_test_test.cpp`.

## Detected settings

The first start fits the graphics to the computer (`render/graphics_tier.h`). Before the settings are first read, the
GPU in use and the CPU are sorted into a tier:

| | Tier |
|---|---|
| Discrete GPU, 6 GiB of its own memory or more (its largest device-local heap) | High |
| Discrete GPU, 3 to 6 GiB | Medium |
| Discrete GPU under 3 GiB | Low |
| Integrated GPU: Apple's | Medium |
| Integrated GPU: any other (Intel, AMD); a software renderer or a virtual GPU | Low |
| Then the CPU: under 4 threads | Low at most |
| Under 6 threads | Medium at most |

Low and Medium are the Options window's presets of those names under Graphics & Display plus a few costlier settings. High
leaves all at default, so never picks Ultra.

Low also sets classic lighting and no radial flora, and turns upscaling and frame generation off (their default), so
Detect turns off an FSR 3.1 the player picked: each costs a fixed share of the frame at output size, and on integrated
GPUs FSR 3.1 is far slower than FSR 1. Medium and High keep the player's choice for those four. On a Low computer,
Options > Graphics & Display notes that FSR 3.1 and frame generation are slow.

| Key | Low | Medium |
|---|---|---|
| `display.shadows` | 0 | 1024 |
| `display.msaa` | 1 | (default) |
| `display.smaa` | off | (default: SMAA) |
| `display.ao` | 0 | 0 |
| `display.distance_blur` | 0 | (default) |
| `display.view_distance` | 1.5 | 2.0 |
| `display.light_shadows` | 0 | 4 |
| `display.render_scale` | (default) | (default) |
| `display.horizon_hills` | 0 | (default) |
| `display.volumetric_clouds` | 0 | (default) |
| `display.grass_density` | 50 | 75 |
| `display.grass_density_far` | 50 | 75 |
| `display.grass_full_distance` | 40 | 40 |
| `display.grass_far_end` | 400 | 400 |
| `display.grass_slope_thickness` | 0 | 0 |
| `display.grass_slope_limit` | 45 | 45 |
| `display.grass_fill` | 0 | 0 |
| `display.tree_detail` | 50 | (default) |
| `display.upscaler` | off | (kept) |
| `display.frame_gen` | 0 | (kept) |
| `display.lighting` | classic | (kept) |
| `display.grass` | 0 (Radial Flora off) | (kept) |
| `display.relief` | 0 | (default) |

The tier is written only to a new install's `hailstone.ini` (one with no `display.` key yet). An existing install
keeps its settings. Either way the tier is saved as `display.gpu_tier`, and detection does not run again while that
key exists. The log names the GPU, its memory, the CPU's threads and the tier. A character's settings file starts as
a copy of `hailstone.ini`'s keys, so later characters start at the tier too.

Detect under Options > Graphics & Display (Gamepad: Display > Graphics for this computer) detects again and applies the tier,
erasing each key it leaves at default. Anti-aliasing and the upscaler change at the next start.

The thresholds are a guess, not a measurement: a GPU's memory stands in for its speed, and an integrated GPU's heap
(the system's memory) says nothing, so every integrated GPU but Apple's is Low.

## Settings

Settings live in `hailstone.ini` and in Modern's Graphics & Display category (`ui/modern/options.lua`). The client's
options by name are in `app/client_app_options.cpp`, the graphics ones in `display_option`.

- **Viewer flags** (`--zone`, `--model`): `--msaa`, `--tonemap`, `--exposure`, `--render-scale`, `--sharpness`,
  `--upscaler`, `--frame-gen`, `--screenshot-generated`, `--smaa`, `--no-far-steady` (SMAA without its calm distance).
- **Client flags:** `--lighting` (`classic`, `smooth`, `modern`; `none` is the viewer's alone), `--msaa`, `--smaa`, `--tonemap`,
  `--exposure`, `--shadows`, `--light-shadows`, `--no-ao`, `--ao-half`, `--no-ao-half`, `--depth-prepass`,
  `--zone-light`, `--actor-lamps`, `--bloom`, `--render-scale`, `--sharpness`, `--upscaler`, `--frame-gen`,
  `--view-distance`. Each sets its `display.*` key (`app/display_flags.h`) for that run only, over hailstone.ini's and
  the character's values, never saved (`Config::set_run_override`). A change in the Options window takes over and is
  saved as usual.

"Start-up": read at start-up; "zone load": read as each zone loads. Bracketed names are doc sections or Options
labels.

| Key | Values | Default | |
|---|---|---|---|
| `display.smaa` | off, low, medium, high, ultra | high; off where only `display.msaa` is saved | SMAA on the finished picture, with the modern lighting on Vulkan also a history of the far ground and buildings ("SMAA"); one sample and no temporal upscaler only |
| `display.msaa` | 1, 2, 4 | 1 | samples per pixel, at most 4 (`render::kMaxMsaa`; 8 and up drawn at 4), cut to what the GPU supports; off under `display.upscaler = taa`; start-up |
| `display.render_scale` | 33 .. 100 | 100 | % of the 3D view's size the scene is drawn at (note 1) |
| `display.upscaler` | off, fsr1, fast, taa, fsr3, metalfx or an add-on's name | off | note 2; start-up (off, fsr1 and fast switch at once) |
| `display.frame_gen` | true, false | false | a frame made between each two real ones (Frame generation); only with a temporal `display.upscaler`; forces vertical sync, holds the game to half the refresh; applied at once |
| `display.sharpness` | 0 .. 1 | 0.5 | RCAS sharpening: FSR 1's and Fast's below a render scale of 100, after the temporal upscaler or FSR 3.1 at every scale; 0 none |
| `display.tonemap` | auto, none, agx, aces, soft | auto | auto: AgX (a little extra saturation) for modern, soft for smooth classic (Smooth classic lighting), none for classic |
| `display.exposure` | EV | 0 | scene scaled by 2^EV before the tonemap |
| `display.shadows` | 0, 256 .. 8192 | 2048 | texels per side of each shadow cascade; 0 off; modern only |
| `display.light_shadows` | 0 .. 8 | 8 | lights that cast shadows (Light shadows: the zone's, the carried light, spells); 0 off; modern only |
| `display.light_shadow_size` | 128 .. 1024 | 512 | texels per side of each face of a light's shadow cube |
| `display.view_distance` | multiplier | 2.5 | modern draws this many times further than the classic client (at most 12000 units), into haze; picking keeps the classic distance |
| `display.clip_plane` | 0 .. 20 | 15 | the original's ClipPlane: classic view distance (`game::compute_view_distance`), applied at once; `display.view_distance` multiplies it |
| `display.actor_clip_plane` | 0 and up | 50 | the original's ActorClipPlane: spawns past min((n x 5 + 25) x 2, the far plane) not drawn (`game::actor_clip_distance`) |
| `display.shadow_clip_plane` | 0 .. 100 | 50 | the original's ShadowClipPlane (`/shadows on <n>`) |
| `display.spell_effects` | 0, 1 | 1 | spell particles (`/showspelleffects`) |
| `display.dynamic_lights` | 0, 1 | 1 | spawns' own lights (`/dynamiclights`); zone load |
| `display.ao` | 0, 1 | 1 | screen-space ambient occlusion; modern only; viewer `--no-ao` |
| `display.ao_half` | 0, 1 | 1 | that AO worked out for every other pixel of each row and brought up to the scene's size by depth (Half-Size Ambient Occlusion): faster at high resolutions, a little softer; 0 the sharper full-size AO; with `display.ao` on; modern only; viewer `--no-ao-half` (`--ao-half` sets it on) |
| `display.depth_prepass` | 0, 1 | 1 | zone's opaque geometry depth-only first, then coloured with depth test equal (Depth Pre-pass); from the next frame; modern only; viewer `--depth-prepass` |
| `display.zone_light` | off, 1x1, 2x1, 2x2 | 2x2 | zone's own light in a pass of its own at this shading rate, the sun and textures at full rate (Coarse Lamp Light: Off, Automatic, fine (2 x 1), Automatic (2 x 2); client 2x2 by default, viewer off, a saved value kept; automatic rates run it only where it pays; 1x1 for comparing, not offered); applied at once; needs the depth pre-pass, MSAA off and a GPU with fragment shading rate; any upscaler; modern only; viewer `--zone-light` |
| `display.actor_lamps` | exact, fast | fast | zone lamps on characters: every lamp at every pixel, or the far lamps without a shadow summed once per character and frame, the near and shadowed ones per pixel (Character Lamp Light); applied at once; modern only; viewer `--actor-lamps` |
| `display.shadow_keep` | 0, 1 | 1 | the sun cascades kept between frames, drawn when their picture changes ("Culling: kept sun cascades"; Keep Sun Shadows); from the next frame; viewer `--no-shadow-keep` |
| `display.distance_blur` | 0, 1 | 1 | far distance's slight blur; modern only |
| `display.select_scene` | hailstone, original, a folder of `select-scenes/` | hailstone | the scene behind character select; at once |
| `display.horizon_hills` | 0, 1 | 1 | land round an outdoor zone past its edges (Horizon hills); modern only; viewer `--no-horizon` |
| `display.relief` | 0, 1 | 1 | a texture pack's height maps drawn in relief (Ground Relief, "Relief"); modern only; switched at once; viewer `--no-relief` |
| `display.zone_fog` | 0, 1 | 1 | fog bank on the ground past an outdoor zone's edge (Zone edge fog, Zone Edge Fog); modern only; viewer `--no-zone-fog` |
| `display.volumetric_clouds` | 0, 1 | 1 | clouds marched through the air over plain skies, replacing the painted cloud layer and patches (Volumetric Clouds); modern only; viewer `--no-clouds` |
| `display.breath` | 0, 1 | 1 | spawns near the camera breathe out puffs of mist while snow falls or lies ("Particles: breath in the cold"; Breath in the Cold); every lighting mode |
| `display.spell_crowd_limit` | 0, 1 | 1 | crowded spell effects are thinned so the screen does not turn white or black ("Particles: crowded spell effects"; Thin Crowded Spell Effects); both lighting modes; Vulkan, Direct3D 12, OpenGL and the browser, not the Metal module |
| `display.infravision_strength` | 0 .. 100 | 100 | how far infravision raises the dark, percent of the original's (Infravision Strength); 0 as without it; every lighting mode |
| `display.ultravision_strength` | 0 .. 100 | 100 | the same for ultravision (Ultravision Strength) |
| `display.ambient_light` | 0 .. 100 | 100 | the fill light in the dark, percent (Ambient Light): the indoor and starlight ambient, the baked colour's rest indoors and by night, the special ambient, the characters' floor and the haze's colour in the dark (Modern lighting: ambient and baked lamp light); modern only |
| `display.carried_light` | 0 .. 300 | 100 | how bright carried lights are, the player's and every carrier's, percent (Carried Light); 0 none; modern only |
| `display.carried_light_reach` | 25 .. 200 | 100 | how far carried lights reach, percent of their radius (Carried Light Reach); modern only |
| `display.carried_light_stacking` | 0 .. 100 | 0 | where carried lights overlap, how much the others add to the brightest, percent (Carried Light Stacking); 0 the brightest alone, 100 they all add; modern only |
| `display.armor_min_brightness` | 0 .. 50 | 0 | how dark worn armour may be shown, percent of white: its blurred colour times its light (Armor Minimum Brightness; Modern lighting: armor minimum brightness and dye boost); skin and faces as they are; 0 off; every lighting mode; viewer `--armor-min-brightness` |
| `display.dye_boost` | 0 .. 100 | 0 | the darkest armour tints raised to this percent of mid grey in luminance, hue kept (Dye Boost); 0 off; viewer `--dye-boost` |
| `display.character_effect_lights` | 0 .. 32 | 32 | how many lights the effects on characters and their held items give, each of the EDD's and the WLD clouds', the strongest near the camera (Character Effect Lights); 0 none; modern only |
| `display.lamp_light_distance` | 100 .. 1500 | 600 | Lamp Light Distance in units from the camera to a light's sphere for characters, objects and plants. Modern terrain uses the grid at any distance. |
| `display.baked_lamp_light` | 0 .. 300 | 100 | how strong the zone's lamps are, percent (Baked Lamp Light): the baked colour's lamps' part indoors and by night, and their real light on characters and in their pools; modern only |
| `display.worker_threads` | -1, 0 .. 16 | -1 | frame's worker threads (Worker threads); -1 one fewer than hardware threads, at most 6; 0 none; start-up |
| `display.particle_offscreen_hold` | 0, 1 | 1 | an actor out of view (or past 500 units in classic lighting) emits no particles of its own (Particles; a deliberate difference); 0 emits everywhere, as the original; start-up |
| `display.parallel_record` | 0, 1 | 1 | Vulkan scene and shadow layer recording on workers in secondary command buffers (Worker threads). 0 records on the main thread. Metal always records inline. Read at start-up |
| `display.daylight_fill` | 0, 1 | 1 on Ultra, else 0 | outdoor diffuse light and softer daylight shadows in modern lighting, zone load, viewer `--daylight-fill` |
| `display.classic_ground` | 0, 1 | 1 on Ultra, else 0 | grass variation, painted trail edges and ground contacts in modern lighting, zone load, viewer `--classic-ground` |
| `display.classic_canopy` | 0, 1 | 1 on Ultra, else 0 | layered foliage on original classic trees, zone load, viewer `--classic-canopy` |
| `display.classic_relief` | 0, 1 | 1 on Ultra, else 0 | inferred relief on classic timber and stone in modern lighting, zone load, viewer `--classic-relief` |
| `display.classic_detail` | 0, 1 | 1 on Ultra, else 0 | extra grain on original classic textures in modern lighting, zone load, viewer `--classic-detail` |
| `display.round_trunks` | 0, 1 | 1 on Ultra, else 0 | experimental rounding of classic bark geometry with smoothed ground, zone load, viewer `--round-trunks` |
| `display.wall_bevels` | 0, 1 | 1 on Ultra, else 0 | experimental vertical corner bevels with smoothed ground, applied on zone load, viewer `--wall-bevels` |
| `zone.load_ahead` | 0, 1 | 1 | the next zone prepared while the server moves the player (The next zone ahead); next zone change; viewer `--zone-ahead MS` |
| `display.models_ahead` | 0, 1 | 1 | a zone's character models of the last visits built while the server moves the player (Models ahead); next zone change |
| `display.smooth_ground` | 0, 1 | 1 | classic zone's ground drawn smooth and curved (Smoothed ground); zone load; viewer `--no-smooth-ground` |
| `display.tree_detail` | 50 to 200 | 100 | how far replacement models (generated trees) keep nearer levels of detail, % of their own distances (Tree Detail Distance); viewer `--tree-detail` |
| `display.flag_sway` | 0 .. 200 | 100 | how far flags on poles ripple in the wind, percent (Flag Movement; "Wind"); 0 still; modern only |
| `display.flag_sway_speed` | 0 .. 200 | 100 | how fast they ripple, percent (Flag Speed); modern only |
| `display.banner_sway` | 0 .. 200 | 100 | how far hanging banners sway, percent (Banner Movement), never past the wall behind them; 0 still; modern only |
| `display.banner_sway_speed` | 0 .. 200 | 100 | how fast they sway, percent (Banner Speed); modern only |
| `display.target_ring_cues` | 0, 1 | 1 | target ring's sweep on a new target, pulse while attacking (Target Ring Cues; The target ring) |
| `display.find_trail_style` | 0, 1 | 0 | Find paths: 0 gold ground line, 1 rainbow strands; Options > Interface, per character, immediate; docs/navigation.md "The trail" |
| `display.target_ring_xray` | 0, 1 | 0 | target ring's hidden part faintly through what stands in front (Target Ring Through Models) |
| `display.target_ring_color.<Section>` | RRGGBB | (TargetIndicator.ini's) | target ring's colour for a con, Trivial .. Deadly (Target Ring) |
| `display.target_ring_opacity` | 25 .. 200 | 100 | target ring's alpha, % of its con's |
| `display.target_ring_glow` | 0 .. 100 | 50 | how bright the target ring's core shines |
| `display.target_ring_max_size` | 0, 4 .. 40 | 0 | target ring's largest radius in world units, 0 off (Max Size; a deliberate difference) |
| `display.bloom` | 0 .. 1 | 0.5 | bright light spreading into its surroundings; modern only; viewer `--bloom N` |
| `display.brightness` | -0.2 .. 0.2 | 0 | added after the tonemap, in display values (the UI is not graded) |
| `display.contrast` | 0.5 .. 1.5 | 1 | around mid grey, after the tonemap |
| `display.gamma` | 0.5 .. 1.5 | 1 | after the tonemap; above 1 lifts the shadows |
| `display.color_grade` | 0, 1 | 1 | modern lighting's colour grade by time of day, weather and zone (Colour grade); viewer `--no-grade` |
| `display.lighting` | classic, smooth, modern | modern | low to high (Smooth classic lighting); `render/scene_lighting.h`; `/lighting` switches; `enhanced` read as modern |
| `display.window_mode` | windowed, borderless, fullscreen | windowed | borderless: a window over the whole display at the desktop's mode; fullscreen: exclusive at `display.resolution` |
| `display.resolution` | WxH | the desktop's | fullscreen mode (the display's closest; with none chosen, or a scaled Wayland desktop's own pixels, the desktop's mode as borderless); in a window, the Options window's Resolution sets the window's size |
| `display.vsync` | off, on, adaptive | on | present mode: immediate (else mailbox), FIFO, FIFO relaxed; FIFO when the surface lacks one |
| `display.max_fps` | -1, 0, 10 .. 1000 | 0 | frame cap; 0 none, -1 Auto (note 3) |
| `display.background_fps` | -1, 0, 1 .. 1000 | 30 | frame cap while another window has the focus (note 4) |
| `display.flora_distance` | units, 400 .. 2400 | 400 | how far the plants but the lawn are drawn (Radial flora) |
| `display.night_life` | percent, 0 .. 200 | 100 | how many groups of fireflies and wisps gather over the grass at night, and how many are in each (Fireflies and Wisps); 0 none; modern only |
| `display.grass_density` | percent, 25 .. 300 | 114 | how thick Hailstone's lawn grows near the player (`render::lawn_lod_blades`) |
| `display.grass_density_far` | percent, 0 .. 300 | 87 | how thick it is where it has thinned out (Far Grass Density) |
| `display.grass_full_distance` | units, 40 .. 200 | 40 | how far the lawn stands whole before it thins (`FloraSelection::set_full_distance`) |
| `display.grass_slope_limit` | degrees, 45 .. 90 | 70 | the steepest ground that grows grass (Slope Limit): 45 each rules file's own `max_slope`, more in its place; taken when the zone loads, or by Apply |
| `display.grass_lean` | percent, -300 .. 300 | -69 | how far the lawn's blades lean uphill with the slope, under 0 downhill (Slope Lean; `render::LawnLook`) |
| `display.grass_slope_thickness` | percent, 0 .. 1000 | 1000 | how much more lawn slopes get, from Slope Start Angle up (Slope Thickness) |
| `display.grass_fade_amount` | percent, 0 .. 100 | 100 | how much of their height the grass and plants have lost at the edge of Flora Distance, 0 no fade (Fade Out Amount; `render::GrassFade`) |
| `display.grass_fade_length` | percent, 0 .. 100 | 0 | how much of Far End Distance (Flora Distance for other plants) the fade takes (Fade Out Length) |
| `display.grass_slope_fade` | units, 0 .. 1000 | 106 | how far from the player the grass Slope Thickness adds stands whole, gone 120 units past it (Slope Fade Distance; `render::lawn_layer_fade`) |
| `display.grass_moss_height` | percent, 25 .. 100 | 100 | how tall the lawn stands on mapped moss (Moss Grass Height; `FloraInstance::moss`) |
| `display.grass_far_start` | units, 50 .. 600 | 90 | where the lawn has thinned to its far density (Far Start Distance) |
| `display.grass_far_end` | units, 50 .. 2400 | 647 (Low and Medium save 400; a longer saved Flora Distance carries over once) | how far from the player the lawn is drawn (Far End Distance) |
| `display.grass_wide_squares` .. `display.grass_fill_zoom` | see there | see there | the ten finer grass numbers (Radial flora: distance and density) |
| `display.grass_length` | percent, 25 .. 200 | 109 | how tall the lawn stands near the player (Close Grass Length) |
| `display.grass_length_far` | percent, 25 .. 200 | 147 | the same from Far Start Distance on (Far Grass Length) |
| `display.grass_custom` | twenty-seven numbers | | the player's own grass sliders while a preset is on (`app/grass_tweaks.h`) |
| `display.grass_face` | percent, 0 .. 100 | 100 | how far the blades turn their flat side to the camera (Face Camera) |
| `display.grass_fill` | percent, 0 .. 700 | 74 | how much lawn grows in round the player as the camera zooms out and looks down (Fill Amount; `render::lawn_fill_layers`, `lawn_fill_view`) |
| `display.grass_fill_angle` | degrees, 0 .. 80 | 22 | how far down the camera looks before that grass starts to grow in (Fill Start Angle; `render::lawn_fill_view`) |
| `display.zone_flora` | on, off | on | Hailstone's flora for zones with a rules file (Zone flora); zone load |
| `display.texture_folder` | pack name, absolute folder, off | `textures/default` | replacement textures (Texture overrides; note 5) |
| `display.fov` | fov units | none | field of view in 512ths of a circle (none: the classic 90, 63.3 degrees across below an aspect of 2); Options shows degrees, 45 .. 120 |
| `display.gpu_tier` | low, medium, high | (detected) | tier the first start found (Detected settings); while present, detection does not run; kept in `hailstone.ini` with a character's settings |
| `ui.scale` | percent, 0 | 0 | UI scale (0: the display's); start-up; `--ui-scale` takes precedence |
| `ui.refresh_fps` | 0, 15 .. 120 | 30 | routine HUD refresh cap, independent of the game frame rate; 0 Uncapped; docs/dev-ui.md "UI refresh rate" |
| `ui.skip_unchanged_refreshes` | 0, 1 | 0 | 1: a routine HUD refresh that would show nothing new is not painted (kept windows work either way); docs/dev-ui.md "Kept windows" |

#### Settings: notes

1. `display.render_scale`: below 100 the upscaler (`display.upscaler`) brings it up (The frame); the UI stays sharp.
   Options > Upscale Quality's presets (`render::UpscaleQuality`): Native AA 100, Quality 67, Balanced 59,
   Performance 50, Ultra Performance 33 (FSR's ratios, 1.5x .. 3x); any other value shows as Custom.
2. `display.upscaler`:
   - off (the default on every computer): no upscaling or frame generation; the view is drawn at full size whatever
     `display.render_scale` and `display.frame_gen` say (both kept for later). Applied at once; a temporal upscaler
     already running stays as anti-aliasing until the next start.
   - fsr1: FSR 1 below a render scale of 100.
   - fast (Vulkan only): FSR 1 with a bilinear upscale in place of EASU below a render scale of 100, sharpened by RCAS
     when `display.sharpness` is above 0; off, fsr1 and fast switch among each other at once, from or to a temporal
     upscaler it waits for Apply or the next start. Other renderers draw it as fsr1.
   - taa: temporal anti-aliasing and upscaling at every render scale, MSAA off (Temporal upscaling).
   - fsr3: the same with AMD FSR 3.1's upscaler (AMD FSR 3.1); taa where the GPU lacks what it needs.
   - metalfx: the same with Apple's (MetalFX), with the Metal renderer; fsr3, then taa, elsewhere.
   - an upscaler add-on's name: the same with that (Upscaler providers); fsr3, then taa, without it.
3. `display.max_fps`:
   - On the login, server select, character select/creation and loading screens (the end of a zone-in too), an
     unlimited cap, or Auto with no refresh rate, counts as 240. A set cap is followed exactly.
   - `--max-fps` takes precedence (`--max-fps auto` for -1, `--max-fps 0` for no cap).
   - -1 (Hailstone's own, the Options window's Auto) caps just under the refresh rate of the window's current display
     (read each frame): refresh - refresh² / 3600, rounded down (`app::auto_frame_cap`: 59 at 60 Hz, 116 at 120, 138
     at 144, 224 at 240). This keeps a variable-refresh display's frames inside its range, so vsync's queue never
     fills. No cap when the system gives no refresh rate.
   - Each frame starts one period after the last one's deadline, or at once when a long frame has passed it
     (`app::next_frame_deadline`); a late frame is not made up by running the next ones back to back.
   - The wait is `platform::precise_sleep_until`: the system's sleep (on Windows a high-resolution waitable timer) to
     1 ms before the deadline (0.5 ms on POSIX; 16 ms on Windows without such timers, before 10 1803), then a spin
     that yields between looks at the clock.
4. `display.background_fps`: 0 as `display.max_fps`; -1 nothing drawn (the Options window's "0"). Below 30 the loop
   runs on at 30 a second (the game clock catches up at most 250 ms a frame) and draws only that many frames, or none
   (`app/frame_pace.h`); a frame not drawn is run as a minimised window's is. A minimised window runs at 30 a second
   or at a lower explicit maximum cap. The loop's rate is how often plugins' `OnPulse` and the scripts run, so a
   box set's background windows run theirs at least 30 times a second unless a lower maximum cap applies.
   The draw deadline is checked after the update wait. It carries partial ticks across frames, so 24 FPS on a
   30 Hz loop alternates one and two ticks as needed. A missed acquire leaves the draw due. Weather continues
   to age on updates. Actors advance existing animation tracks by the skipped time (up to 1.25 seconds) before
   selecting new actions, with no pose work on skipped updates. After a gap over 250 ms the next frame starts
   fresh temporal history, including for frame generation, even if the camera stayed still.
5. `display.texture_folder`: indexed at start, its files read as each zone loads. Set by the Options window's
   Textures section, the login screen's Settings (Modern) or More options (Gamepad; both from the next start) and
   Hailstone Texture Studio.

## Roadmap

1. **Frame foundation** (done): HDR scene target, MSAA with alpha-to-coverage, post pass with tonemap and dither.
2. **Lighting**:
   - done: linear scene, the modern lighting, AgX by default; cascaded sun and moon shadows from zone geometry and
     characters; screen-space ambient occlusion;
   - done: the zone's lights per pixel from a light grid, warm ones flickering; spells' light; shadows from the zone's
     lights; placed objects (doors) as casters; world textures' mips built in linear light with cut-out coverage kept;
   - later maybe sRGB formats (filtering between texels in linear).
3. **Sky and atmosphere** (done): haze instead of the fog wall, a slight distance blur, a physically based sky with
   stars and lit clouds; weather (OP_Weather): rain, snow, lightning, wet ground and lying snow, kept off covered
   ground; the moon's phases, thunder; the haze eased between places and weathers.
4. **Water and lava** (done):
   - screen-space reflections, refraction, depth colour, shore foam, waves; lava glowing and pulsing;
   - under water: caustics, colour and absorption, light shafts, Snell's window;
   - EQG "noswap" environment cubes, falls as sheets, molten lava with crust;
   - next maybe planar reflections for what the screen does not hold.
5. **Post and content** (done): bloom; foliage wind; a texture override folder; built HD packs with normal and
   roughness maps (tools/texpack); colour grading; TAA (item 6).
6. **Upscaling**:
   - done: a render scale with FSR 1 (EASU + RCAS);
   - done: jitter, motion vectors and history resets, and a TAA/TAAU of our own (`display.upscaler = taa`, Temporal
     upscaling);
   - done: per-draw motion and a reactive mask; FSR 3.1 (MIT) as a second temporal upscaler (`display.upscaler =
     fsr3`, AMD FSR 3.1); frame generation of our own on the engine's motion and depth (`display.frame_gen`, Frame
     generation);
   - MSAA is off while a temporal upscaler runs, so cut-outs lose alpha-to-coverage; particles, spells, water and lava
     need a reactive mask rather than motion vectors;
   - next a negative texture LOD bias; maybe a choice of more than one in-between frame for very high refresh rates,
     or AMD FSR 3.1's frame generation should ours fall short;
   - XeSS and FSR 4 are add-ons ("Upscaler providers"); DLSS is not planned.
