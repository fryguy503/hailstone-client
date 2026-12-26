# Device loss recovery

How the client keeps the game running when the GPU is reset (a Windows TDR, a Linux GPU recovery, a driver crash or
update): the renderer is rebuilt on a new device and the zone is loaded again behind the loading screen, while the
connection, the game state, plugins, scripts and the UI's windows carry on.

- Code: `render/vk_context.{h,cpp}` (detection and the context's own rebuild), `app/client_app_device.cpp`
  (`ClientApp::recover_device`), `app/device_loss.h` (when to give up), `ui/imgui_layer.cpp` (the UI backend's
  release and attach), `render/vk_util.h` (`DeviceLost`).
- Tests: `tests/device_loss_test.cpp` (the give-up policy, the retry timing, `vk_check`, driver fault summaries). The recovery itself needs a
  GPU and is tried with `/debug_gpulost`.

Before this, every Vulkan result went through `vk_check`, which threw a plain `std::runtime_error`, so a lost device
ended the client with the error box.

## What a reset looks like

Windows (TDR, "Timeout Detection and Recovery"):

1. A submission does not finish. The main thread is usually waiting on the frame's fence at the top of
   `VkContext::begin_frame_commands`.
2. After `TdrDelay` (2 seconds by default) Windows resets the adapter and restarts the display driver. The screen
   blanks briefly.
3. Calls on the old device return `VK_ERROR_DEVICE_LOST`: fence waits and status, `vkQueueSubmit2`,
   `vkAcquireNextImageKHR`, `vkQueuePresentKHR`, `vkDeviceWaitIdle`, query results.
4. For a few seconds after, the driver may still be starting: `vkCreateDevice` can fail and
   `vkEnumeratePhysicalDevices` can return nothing or stale handles.

Linux is similar (amdgpu's `lockup_timeout`, NVIDIA's own watchdog), with the vendor's timeout in place of `TdrDelay`.

Two consequences shape the design:

- **The trigger is `VK_ERROR_DEVICE_LOST`, never a timeout.** A slow frame is only slow; a device rebuilt while the old
  one still works through a long submission wastes memory and recovers nothing.
- **A reset with no watchdog never comes.** With TDR switched off (`TdrLevel=0`) or a long Linux timeout, a wait on the
  GPU blocks for good.

A TDR resets the whole adapter, so every boxed client on that GPU loses its device at once.

What the specification allows after a loss (Vulkan spec, "Lost Device"):

- Destroying and freeing objects of the lost device is valid, and is how it is torn down.
- Memory mapped with `vkMapMemory` stays mapped and may be read and written; its contents are undefined.
- Commands that wait may return `VK_ERROR_DEVICE_LOST` instead of waiting.

## Detection: a latch in `VkContext`

`vk_check` throws `render::DeviceLost` (a `std::runtime_error`) for `VK_ERROR_DEVICE_LOST`. Every `VkContext` call that
can return it catches that and sets `device_lost()` instead, logging the call that found it:

- `begin_frame_commands` and `end_frame` (the frame's fence, acquire, submit, present, the screenshot's readback);
- `submit_upload`, `release_finished_uploads`, `immediate_submit` (the uploads' submits and waits), and
  `collect_retired` (upload fence status, checked from the frame and upload paths);
- `wait_idle`.

On a device offering `VK_EXT_device_fault` and its `deviceFault` feature, the client asks the driver for a fault
description once on the first real loss, before teardown. The log records the frame at detection and up to eight
GPU address records and four vendor entries. Binary dumps stay disabled. A driver can give no details or an
incomplete report. Neither the detection frame nor the call reporting a loss identifies which work hung.
The simulated loss skips the query because it requires a genuinely lost device.
The first report includes the CPU's last recorded pass label, frame number, scene and display sizes, active
sample count, upscaler, frame generation and shadow settings. A CPU label can be ahead of the GPU.

Once set:

- `begin_frame_commands` returns `std::nullopt`. The frame loop already handles that as a frame the GPU had no image
  for (a minimised window): the game steps, the UI ends its frame without drawing, automation is told the world is
  unavailable.
- `end_frame` submits nothing. `submit_upload` and `immediate_submit` record nothing. `wait_idle` and
  `collect_retired` wait for nothing. `recreate_swapchain` gives up.
- What waits on the GPU (uploads in flight, retired objects) stays queued and is let go when the context is destroyed,
  after the objects that hold the device's handles. Nothing that a frame being recorded still names goes first.

While staging an upload, a failed flush, image view or later piece can interrupt creation before the renderer
receives the handle. `UploadBatch` releases those allocations on failure. A target already being filled in pieces
waits for submitted work first. Staging already handed to the queue remains there until completion or teardown.

Renderer construction is a separate boundary. `build_for_device` checks the latch before and after a build and
catches a direct `DeviceLost` from a renderer's Vulkan calls, including descriptor creation. Constructors check
the latch between upload batches and before proceeding to descriptors or pipelines. Delegating constructors
ensure that already acquired renderer members are released on failure. A latched loss takes priority over a
later allocation error. An ordinary failure on a working device keeps the usual missing-scenery fallback.

When the connection has already handed off a zone, the client retains that destination even if unloading the
old scene discovers the reset. A partial scene never reaches rendering. Character select retries its own setup
on the next usable frame. The recovery loop keeps the original zone, UI art choice and sync setting until the
replacement device has survived rebuilding all the renderers and the scene.
A failed idle wait leaves pending resources alone. On a recoverable wait error the renderer waits on the
single graphics queue before releasing anything. A submitted upload owns its staging buffers until completion.
Even an immediate submission must finish before a failed fence wait can return control to its caller.

If a renderer or recording worker throws `DeviceLost`, the frame loop records the loss and drops the
interrupted frame. Errors during recovery itself propagate so that the retry limit still applies.
A lost surface, a changed presentation format or the loss of a shared texture lease can also require a full
renderer rebuild. These requests have a separate retry counter and leave the device-loss policy unchanged.
After a shared-texture lease fails, the client keeps sharing disabled for the rest of the session, including
later device recoveries, and rebuilds the textures privately from their CPU sources.

Fence waits are made in slices of a second. A wait still going after two seconds logs "GPU not responding" once, and a
line when the GPU answers again. A timeout alone never ends the wait. It does not give up on a timer
of its own: the work may still be running past any timeout, and the teardown that follows would destroy what it uses,
which can fault inside the driver. A hung GPU is ended by the driver's reset (above), which the wait then reports.

The swapchain's image is waited for at most a second (`vkAcquireNextImageKHR`). A present engine that keeps every
image (a hidden window on some drivers) skips the frame instead of stopping the client, so its window keeps answering.

A window that is minimised when the device is made (a box set's `--minimized`, or a recovery while minimised) has a
surface of size 0 on Windows, and no swapchain can be made for it: the context starts without one, its scene targets at
the window's size, and the first frame the window has a size makes it.

## Recovery: `ClientApp::recover_device`

The frame loop checks `display_.device_lost()` at the top of each turn, between frames, and recovers there. Recovery runs on
the main thread and blocks it for a few seconds, as a zone load does: the connection's session thread
(`net/session.cpp`) keeps the link alive meanwhile.

`render::Display` passes loss and restart requests on from the renderer module's `VkContext`. For an offline check, run
the client with `--simulate-device-loss 30 --frames 90 --screenshot after.png`, then look at the recovery log and the
picture. This exercises recovery at the login screen; in a zone, use `/debug_gpulost`.

What follows is the Vulkan renderer's recovery. With Direct3D 12, OpenGL or Metal (docs/graphics.md "Direct3D 12") nothing is
torn down: `render::Renderer` keeps the contents of every live buffer and texture, makes a new device and uploads them
again under the same handles.

### 1. Teardown

Everything holding an object of the old device goes, before the context:

| Holder | After recovery |
|---|---|
| `world_objects_` (including the object and shadow pipelines kept across zone changes) | Made again |
| The zone: `unload_zone(true)` takes the zone, flora, sky, decal and geometry renderers, the actor renderer, the zone's particles and the item previews | Loaded again (step 4) |
| `actor_kept_` (models kept across zone changes) | Dropped; built again on demand |
| `ui_textures_`, `retired_ui_textures_`, `spell_ui_`, `item_ui_` | Made again |
| `spell_particles_`, `spell_bolts_`, `actor_emitters_`, `actor_glows_` | Made again (`make_effect_renderers`) |
| `weather_renderer_` | Made again; its textures read again (`load_precipitation`) |
| `spawn_renderer_`, `scene_recorder_`, `shadow_recorder_` | Made again |
| `fire_renderer_`, the target rings, the name plate layer | Made again on first use |
| `web_textures_` | Made again when the browser runs; each tab's next frame fills it |
| `ui_` (`ui::ImGuiLayer`) | `release_device()`, then `attach_device()` on the new device. The ImGui context, its windows and settings stay; ImGui asks for its font atlas again by itself |

`unload_zone(true)` keeps what has nothing to do with the GPU and would have gone on had the device not been lost: the
weather, the missiles in flight and the zone's sounds. The rest of a zone change's clearing still happens: boats and
NPC walls, collision (built again from the same files), the navigation mesh (a `/nav` route in progress stops), iso
clicks.

### 2. The context, made again in place

The Vulkan module owns the context in `SceneDevice`. Several renderers hold it by reference, so it is destroyed and
constructed again in the same storage (placement new; the references then name the new object). The whole context goes,
instance and surface included, which also covers an instance a driver restart left stale.

- A failed constructor lets go of what it made (`VkContext::destroy`) and the storage gets an `Unusable` context (no
  instance, no device, lost from the start), so the object is always alive, even when the client then gives up.
- The GPU is picked with the same rule as at start (`choose_gpu`, `HAILSTONE_GPU_NAME`), never by its old handle. The
  client reads no device UUID or LUID (AGENTS.md: no real hardware identifiers).
- A try after a random wait of up to a second (the clients on one GPU do not all upload at once), then one a second for
  10 seconds (`DeviceLossPolicy`), window events pumped between tries. Options > Graphics' Apply on a healthy device
  is the one rebuild that skips the random wait (`recovery_waits` in `app/device_loss.h`); real losses, including one
  during the Apply, and other requested restarts still wait. A window closed meanwhile ends the client as a quit.
- The pipeline cache file is not written from a lost device (its data may be anything), and is read again by the new
  one, so pipelines build quickly.

The external upscaler (sdk/hailstone_upscaler.h) went with the old context: destroyed and unloaded. The new context
reloads the last applied provider and goes through its whole order of calls from `hailstone_upscaler`, as
at the start; one that says no or whose additions the driver refuses is left out, and the context is made without
it (`make_with_provider_fallback`). After a second loss (safe graphics) none is loaded.

### 3. Settings and renderers

The scene options (`apply_scene_options`, with the sample count and upscaler the client started with), the vertical
sync and the screenshot setting are given to the new context; the `/viewport` rectangle comes with the next frame. The
UI backend is attached and the holders above are made again, as at start.

### 4. The scene

A zone that was loaded is loaded again (`load_zone(name, true)`) and its spawns are dressed behind the loading screen
(`begin_zone_settle`), as after a zone change. Character select loads its own scene again on its next frame. The login
screen has none.

## For contributors: adding something that holds GPU objects

Anything that makes Vulkan objects has to take part in recovery, or it keeps handles of a dead device:

- **One device.** The client has one `VkDevice`, `VkContext`'s. Do not make another (the standalone Vulkan
  viewers have their own contexts and are not recovered).
- **Waits and submits go through `VkContext`.** Use `submit_upload`, `immediate_submit`, `wait_idle` and `retire`.
  They stop waiting once the device is lost. Check the result of `wait_idle` before creating replacements.
- **Hold `VkContext&`.** The context is rebuilt in the same storage, so a reference to it stays good. A copied
  `VkDevice`, `VkQueue`, `VmaAllocator` or pipeline cache does not.
- **Join `ClientApp::recover_device`.** A per-zone object (made in `load_zone`, reset in `unload_zone`) is covered by the
  zone's reload. Anything else is reset in the teardown, before `ui_.release_device()` if it holds ImGui textures, and
  made again after the context, with the settings and callbacks it got at start. Raw pointers to it kept elsewhere
  (`ui_host_`) are cleared and set again there too. A member made on first use only needs the reset.
- **Destructors and reset paths create nothing on the device.** Ordinary zone changes clear the object models
  and keep their pipelines. Recovery destroys `world_objects_` before `unload_zone` so its pipelines go too.
- **Check it** with `/debug_gpulost` under `--validation`, in game and at character select (docs/agents/recipes.md,
  "Add a renderer or other GPU-owning member").

## When to give up

`DeviceLossPolicy` counts losses up to 30 seconds apart. A loss while rebuilding the scene counts even after
a longer delay. The 10-second retry window for making the device remains separate.

- the first recovers;
- on the second, recovery uses FSR 1, one sample per pixel, no frame generation and at most 2048 for the sun
  and four 512-pixel point shadows. Lower settings stay lower. Saved preferences are unchanged.
- the third, or a device not made within the retry window, ends the client as before: the log line, the error box,
  exit 1, the Options change saved.

Options > Graphics' Apply (`app/graphics_apply.h`, docs/graphics.md "Applying restart-only settings") goes through
the same rebuild by `VkContext::request_renderer_restart`, but `recover_device` makes the renderer once outside both
policies: a healthy device drained on purpose is no loss, and its rebuild skips the random wait before making the device
again (`recovery_waits`, `app/device_loss.h`). If that rebuild loses the device, or a loss follows within
`GraphicsApplyGuard::kWindow` (20 seconds), the restart-only settings in `hailstone.ini` go back to the ones before
the Apply and the loss is counted as any other. The rollback snapshot is armed before teardown. If creation
exhausts its retries during Apply, the unusable context enters recovery with the previous settings. Any other error
of the rebuild (a pipeline the driver refuses) restores them too, tells the player in the chat and makes the renderer
again (`apply_graphics`); it ends the client only where there is nothing to go back to.

## Testing

- `tests/graphics_apply_test.cpp` covers what Apply can make in the game and the settings a loss after it goes back
  to.
- Unit tests (`tests/device_loss_test.cpp`) cover the give-up policy, a loss during a slow rebuild, a simulated
  failed upload, blocked follow-up allocations and distinguishing a descriptor loss from other failures.
- `/debug_gpulost` (the player's; scripts and plugins are refused): at the next frame the device is waited for, really,
  then taken as lost. The old device is still alive, so it tries teardown, the rebuild and the reload, not a driver
  restart. Run it under the validation layers (`--validation`): a leaked or reused object of the old device shows
  there.
- A real reset:
  - Windows: `dxcap -forcetdr` (Graphics Tools) forces a TDR.
  - Linux amdgpu: reading `/sys/kernel/debug/dri/<n>/amdgpu_gpu_recover` resets the GPU.
- Live: a session on a stock EQEmu server through a forced TDR, in game and at character select, and with several
  boxed clients.

## Open

- `/debug_gpulost` has been tried in the client and recovered. A real TDR or amdgpu reset has not been tried yet
  (docs/todo.md).
- Driver recovery during loading and repeated resets during a rebuild require hardware verification.
- Shared GPU textures still need hardware acceptance with multiple clients and interrupted broker leases
  (docs/research/shared-gpu-memory.md).
- A browser tab whose page does not repaint stays blank until it does.
- How long each vendor's driver takes to start again after a TDR, for NVIDIA, AMD and Intel on Windows and Linux. The
  retry window covers it until it is measured.
- Whether the Steam overlay, OBS or other Vulkan layers recover with the client.
