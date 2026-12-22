# GPU performance

What has been measured about the Vulkan renderer's GPU time and power: how to measure it, what made it faster, what
did not, and where time is still to be won. How each pass works is in [Graphics](../graphics.md).

Unless a line says otherwise, the figures come from **one machine**: Radeon RX 7900 GRE, RADV (Mesa 26.3), Linux, the
zone viewer at 3840 x 2053, modern lighting and the depth pre-pass on, MSAA off, in December 2026. NVIDIA and Intel
cards and the Windows drivers were not measured. Take the ideas from here and measure the gain on your own card.

- **Measured** figures are given plainly. An **estimate** or a **guess** is called that.
- Tables measured on different days or commits do not add up. Compare within a row only.
- "ms" is GPU time a frame, summed over the passes of `--gpu-timing`, unless a line says otherwise.
- Jaggedpine (14.2 million triangles) and Umbral Plains stand for heavy outdoor zones, the Bazaar for a crowded
  indoor one. "Village" and "forest" are two views in Jaggedpine.
- The Jaggedpine figures, "Merged together, December 2026" and the per-pass table were made with Coarse Lamp Light at 2 x 2
  (`--zone-light 2x2`), which is off by default. Without it there is no `zone light` pass. Where all eight changes are
  taken together, only the row "This page's" has it.

## How to measure

New to this? [Profiling a frame](gpu-profiling.md) goes through one real case, step by step.

Use a Release build and your own game folder. The zone viewer needs no server:

```sh
build/hailstone/hailstone --zone gfaydark --pos 0 0 300 --stand --look 215 -8 --time 12 \
  --window-size 3840x2053 --lighting modern --msaa 1 --smaa high --depth-prepass --shadows 4096 --view-distance 4 \
  --no-vsync --frame-dt 0.0069444 --frames 600 --gpu-timing
```

| Tool | Gives |
|---|---|
| `--gpu-timing --frames N` | the log's `gpu pass:` lines: each pass's mean over the timed frames, and all together |
| `--bench N` | one `bench:` line: frame time percentiles, hitches and memory; viewer and client |
| `--no-vsync` | no wait for the display; the client's own cap also needs `--max-fps 0` |
| `--frame-dt S` | the same moment of wind, water and sky in every run, so pictures can be compared |
| `--no-dither`, `--no-grass` | with `--screenshot FILE`: pictures that can match pixel for pixel |
| `--crowd N`, `--crowd-lights N` | characters, and how many of them carry a light |
| `SDL_VIDEO_DRIVER=offscreen` | no window, on a driver with headless surfaces |
| The performance window | the same passes live in the client, with the main thread's phases |
| RenderDoc, Radeon GPU Profiler | what a pass draws and what holds it up; labels carry the timer's pass names |

More in [Zone viewer: a crowd](../graphics.md#zone-viewer-a-crowd), [GPU captures](../graphics.md#gpu-captures),
[The performance window](../dev-ui.md#the-performance-window) and [Nightly performance](../ci.md#nightly-performance).

A comparison that holds:

1. Build both sides from the same base. Keep the old binary.
2. Run old, new, old, new. Nothing else uses the card, and nothing compiles.
3. Compare the pass you changed first, then the sum of the passes. A gain in one pass can come back in another.
4. Use several views: a heavy one, a light one, and the one where your idea should lose.
5. Compare pictures too: the share of pixels that differ by more than 2/255 and 8/255, still and moving. Compare the
   old build with itself first.
6. Change one thing at a time, and write down what did not work.

### Traps

**The viewer is not the game.** Its default lighting draws no shadows, so give `--lighting modern`. It has no UI,
network or scripts, and on main it culls on the CPU unless `HAILSTONE_GPU_CULL` is set. Set that the same on both
sides.

**Compare passes, not frame times.** The viewer's frame was 0.2 to 0.7 ms longer than its passes together, and that
gap changed by the hour. The cause is not known.

**Two runs are never equal.** In 96 repeated pairs the total differed by 0.007 ms at the median, 0.022 ms in nine of
ten, and 0.059 ms at most. One run of 600 frames shows a gain of 0.1 ms. For less, repeat it.

**Timing marks cost a little, a profiler costs a lot.** The marks took 0.07 ms of a 4.5 ms frame. Three marks in SMAA
instead of one changed its row by 0.002 ms. While the Radeon GPU Profiler recorded, a 4.0 ms frame took 5.74 ms: use
it to see what a pass waits for, not how long it takes.

**Watts do not follow milliseconds in a straight line.** The Bazaar held at 144 fps, one session:

| GPU work, ms | 1.43 | 2.00 | 2.45 | 2.88 | 3.20 | 4.04 | 5.23 |
|---|---:|---:|---:|---:|---:|---:|---:|
| Board power, W | 90 | 101 | 103 | 120 | 141 | 200 | 229 |
| Clock, GHz | 1.50 | 1.52 | 1.58 | 1.75 | 1.93 | 2.25 | 2.40 |

- Below about 2.5 ms the card is on its floor: less work saves little there.
- Up to 4 or 4.5 ms it is steep: 65 to 90 W per ms, because clock and voltage rise too. Above that, about 30 W per ms.
- The steep part moves with the scene. Another heavy zone gave 22 W per ms from 6.4 to 5.2 ms and 38 W from 5.2 to 4.3.

**Compare watts within one session only.** Two repeats usually differ by 1 to 3 W, but one series spread by up to
20 W. The same Bazaar scene drew 150 W in one session and 194 to 200 W in another, with the same power profile. One
build at one view of Jaggedpine drew 156 W in one session and 206 W later that day, both at a 144 fps cap. The cause
is not known. So run the old build in every session, and repeat a figure in a second session before you share it.

**A frame cap splits a win in two.** If the old side misses the cap, the first part of the win becomes frames, and only
the rest becomes watts. In Umbral Plains by day #483 took 1.57 ms off: the frame rate went from about 136 to 144 fps
and the power from 276 to 225 W. Always write down both. The viewer has no cap of its own; these runs used MangoHud's
`fps_limit`. On Linux, amdgpu gives the board power in `power1_average` under the card's `hwmon` folder.

**The display mode changes the watts.** The client at one spot in one session, at a 144 fps cap, 6 to 10 seconds each
for the last two:

| Window | Borderless | Fullscreen |
|---:|---:|---:|
| 209 W | 197 W | 158 W |

This is one Linux desktop. Its compositor draws the window onto the screen again, which is the likely cause but not
proven. Name the display mode with every power figure,
and say so when there was no window at all.

**Busy percent alone says nothing.** The driver changes the clock to keep the card about equally busy. Two views at
the same cap were 69 % and 70 % busy, at 1.96 GHz with 156 W and at 1.60 GHz with 121 W. Read the clock beside it.

**Plants grow on other threads.** How many stand at frame 40 is a race: three runs of plain main had 947, 111 and 111
plants, and the pictures differed. At frame 600 one view had 3,384 plants where it had 66 at frame 40. Use
`--no-grass` when plants are not the subject. When they are, use long runs.

**The viewer's crowd carries too many lights close by.** With `--crowd 120 --crowd-lights 40` in the Bazaar, 22.8 of
the 40 lights reach an average zone pixel. In a live frame it was 2.9 of 28. The same scene takes 4.04 ms with those
lights and 2.88 ms without; the live game is between the two, nearer the second. Crowd pictures made with an upscaler
also differed from run to run.

**The performance window's phases are wrong for now.** Since commit 1563b6ad most of the main thread's preparation is
counted as "Wait" instead of "Prepare". A long Wait is not proof that the GPU was slow.

## What worked

Most gains come from three causes: the same pixel shaded more than once, work for something that cannot be seen, and
light work repeated at every pixel.

### Merged

| Idea | Where it helps | Measured, ms a frame | PR |
|---|---|---|---|
| Ambient occlusion: far samples read smaller depth, the result packed in one texel, half size by default | everywhere, most indoors | indoors, whole frame 2.02 to 2.23 → 1.18 to 1.41 (half size) | #463 |
| Characters front to back, shadow draws joined | crowds | 125 characters 1.25 → 0.84; lamp shadows 0.26 → 0.13 | #466 |
| Lamp colours worked out once a frame; the zone coloured after characters, so what they cover is not shaded | lamp-lit crowds, MSAA 4 | zone pass 2.96 → 1.88 | #471 |
| Characters grouped by pipeline state, cheaper light tests | crowds | 5.94 → 4.26 | #474 |
| Coarse Lamp Light: the zone's lamp light once per 2 x 2 pixels, an option | lamp-lit zones | 4.13 → 3.26, and 151 → 114 W | #475 |
| SMAA, a cheaper choice than MSAA | everyone who used MSAA for edges | adds 0.19 to 0.23; 4x MSAA adds 1.67 to 1.92 | #476 |
| FSR 3.1 sharpened by the client's own filter | FSR 3.1 with sharpening | at 67 % 3.917 → 3.832 | #477 |
| Far lamps added up once per character | lamp-lit crowds | 4.337 → 3.914 | #482 |
| The sky drawn after the depth pre-pass, only where it shows | zones with blended ground details | Umbral Plains by day 7.234 → 5.667 | #483 |
| Sun shadow maps drawn only where the view can read them | outdoors | Umbral Plains by day 7.23 → 6.34 | #484 |
| The coarse light pass skipped where few lamps shine | outdoors with Coarse Lamp Light | Umbral Plains by day 7.24 → 6.74 | #485 |
| Ambient occlusion reads smaller depth from 32 pixels on | everywhere | the pass 0.315 → 0.117 (Bazaar) | #486 |
| `--bench` times from present to present; more images without a window | measuring only | p99 frame time 14.18 → 8.50: frames no longer wait for a repeated image | #487 |

### Merged together, December 2026

Each row is measured against its own "before", some of them on an older main. **Do not add them up.** In the rows
marked *, the viewer before the change culls on the CPU.

| Idea | Where it helps | Measured, ms a frame | PR |
|---|---|---|---|
| Many cameras and timings after one zone load | measuring only | none; four timing stops took 30 s instead of 57 s | #517 |
| Hide more of the zone, GPU culling chosen by triangle counts, each vertex stored once * | big old-format zones | Jaggedpine village 6.29 → 4.24; vertex memory 874 → 521 MB | #518 |
| Coarser far ground, cheaper lawn, missing grass back | forests and memory | forest 5.23 → 4.81; **village 4.26 → 4.56**, because the grass is back; also about 0.8 more on the CPU | #519 |
| Hidden scenery left out before the depth pre-pass, in two rounds | views with much hidden | village 4.57 → 4.32; forest 4.80 → 4.40 | #520 |
| Sky from small tables, clouds only where sky shows * | outdoors | village 6.32 → 6.08 | #521 |
| Sun shafts at a quarter of the size on each side, shorter fog marches * | sun in view, zone edges | shafts and post 0.96 → 0.36 | #522 |
| Sun shadow maps kept until they would look different | outdoors | village 4.25 → 3.81; forest 5.22 → 4.15 | #524 |
| No shadow map for a moving light out of view * | a carried or spell light behind the camera | 5.240 → 5.215: very little | #523 |

**All eight together**, against main b1a00de0, one run each. "Before" culls on the CPU, as main does by default:

| Settings | Village | Zone entrance | Forest | Long view |
|---|---:|---:|---:|---:|
| The game's defaults | 8.17 → 6.54 | 8.93 → 6.73 | 9.21 → 6.40 | 8.40 → 6.18 |
| This page's | 6.33 → 3.62 | 7.92 → 3.47 | 7.33 → 3.25 | 6.02 → 3.24 |
| Lighter | 4.34 → 2.66 | 5.43 → 2.54 | 5.72 → 2.28 | 4.29 → 2.69 |

- "Defaults": 4x MSAA, no SMAA, no depth pre-pass, sun shadows 2048, 8 lamp shadows, bloom at half strength, view
  distance 2.5, clip plane 15. "This page's": as in "How to measure", with 8 lamp shadows, bloom, clip plane 20 and
  Coarse Lamp Light 2 x 2. "Lighter": SMAA and the pre-pass, sun shadows 2048, view distance 3.5, clip plane 20, and no
  lamp shadows, bloom, ambient occlusion or Coarse Lamp Light.
- The defaults gain least: they use 4x MSAA and no depth pre-pass, and GPU culling needs the pre-pass and one sample.
- Power in the village at a 144 fps cap, with 40 characters and no window: 262 → 213 W with this page's settings (the
  old side missed the cap), 226 → 119 W with the lighter ones. One session.
- The cost: CPU time a frame in the village, for the whole process, 0.69 → 1.50 ms. Peak memory while loading is 170 to
  210 MiB higher. After loading Jaggedpine the process holds 1,278 MiB instead of 2,346.

**Where the time goes.** The Jaggedpine village by day in the same comparison, with this page's settings:

| Pass | Before | After |
|---|---:|---:|
| Zone colour | 1.98 | 0.97 |
| Zone lamp light (2 x 2) | 1.07 | 0.32 |
| Depth pre-pass | 0.94 | 0.29 |
| Sun shadows | 0.85 | 0.31 |
| Sky and clouds | 0.40 | 0.14 |
| Upscale and post | 0.29 | 0.29 |
| SMAA | 0.22 | 0.30 |
| Bloom | 0.21 | 0.25 |
| Ambient occlusion, with its depth | 0.19 | 0.20 |
| Zone fog | 0.10 | 0.06 |
| Culling on the GPU | none | 0.13 |
| Grass | none: it was missing | 0.30 |
| The rest | 0.07 | 0.07 |
| All passes | 6.33 | 3.62 |

## What did not work

Try one of these again only with a new reason. The last column says what that could be.

| Idea | What was measured | Why it failed | Worth another try when |
|---|---|---|---|
| Cheaper filter for ambient occlusion (simpler maths) | upscale and post: 0.00 ms in the village, 0.01 to 0.02 less in two high views, 0.02 **more** in Umbral Plains | probably not held up by its maths (guess) | a profile shows what it waits for |
| Bloom from quarter size | 0.04 to 0.06 ms less in all at native size, 0.03 to 0.05 with an upscaler at 75 %; 0.13 to 0.15 was expected | a quarter of the samples took only a quarter off the time; reading the full scene once probably costs the rest (guess) | the scene is stored smaller, or is already reduced for something else |
| FSR 3.1 with one write less | accumulate pass 0.009 ms less at 75 %, 0.030 at 50 % | the extra write probably was not what cost the time (guess) | video memory matters: about 63 MB less (estimate) |
| Sharper textures (a mip bias) for FSR 3.1 | similarity to a 4x supersampled picture 0.9672 → 0.9676 | most surfaces there probably read the largest texture already (guess) | a zone or pack with larger textures |
| FSR 3.1 to save time in a triangle-heavy zone | village: native 6.43 ms, FSR 3.1 at 75 % 6.75, at 100 % 9.11; FSR 1 at 75 % 5.34 | it adds 1.65 to 2.79 ms, and the triangles cost the same at any size | the pixels are the cost; in the Bazaar 67 % took 3.89 ms against 4.11 native |
| Positions alone in a vertex stream of 12 bytes | 0.055 to 0.091 ms **slower** in depth and sun shadows together | the shader still needed one field of the full 60-byte vertex, so it read both | already done: with that field in the stream it wins, see "Still open" |
| Dynamic lights listed per grid cell | no gain in three designs; no figures kept | a carried light reaches farther than a cell is wide, so the lists stay long | lists in screen and depth: 0.1 to 0.3 ms live, much less beside Coarse Lamp Light (estimate) |
| Finer cells for the zone's lamps | zone 0.03 ms less, characters 0.09 | the lists were close to the lamps that really reach | not expected |
| Six cube faces of a lamp shadow in one layered pass | no gain once only the changed parts were copied (#474); no figures kept | the copying had been the cost | many more lamps are redrawn each frame |
| `early_fragment_tests` in the zone's colour pass | no gain (#471); no figures kept | the driver already tests early there | for leaves alone: a trial is unfinished, with no result yet |
| Occlusion queries for the sun shadow maps | 0.08 ms **slower** (#471) | the queries cost more than they saved | not expected |
| Fewer characters in the near sun shadow maps | at most 0.03 ms GPU less, 0.04 to 0.06 ms CPU more (#466) | the test itself takes CPU time | the test moves to the GPU |
| Scene lights outside the view left out | 1 to 2 % of the zone pass (#474) | few lights fall away, and reflections and plants read the same list | not expected |

**RADV switches**, in the Bazaar with 120 characters (4.03 ms without a switch). They are for experiments; do not ask
players to set them.

| Switch | Result | Why |
|---|---|---|
| `RADV_PERFTEST=nggc` (cull triangles in the shader) | 4.03 ms: no change | probably too few triangles in that scene (guess); a heavy zone was not tried |
| `RADV_DEBUG=nodcc` (no colour compression) | 4.10 ms: slower | compression helps |
| `RADV_DEBUG=nohiz` | a day scene 5.19 → 6.54 ms | the coarse depth test saves much work |
| `RADV_PERFTEST=pswave32` | 4.80 to 4.83 ms | only ambient occlusion gained; characters 1.56 → 2.15 |
| `RADV_FORCE_VRS=2x2`, `2x1`, `1x2` | 4.01 to 4.03 ms | not applied on this card |

Coarse shading itself does work when the pipeline asks for it: that is how Coarse Lamp Light runs. One trap there: on
RADV a shader that writes a sample mask anywhere is shaded at full rate
([The zone's light pass](../graphics.md#the-zones-light-pass)).

## Still open

Gains are **estimates**, unless the row says measured. On this card a view already under 2.5 ms gains frames, not watts.

| Idea | Expected gain | What is known |
|---|---|---|
| **Leaf sheets** cut closer to the leaves | 0.02 to 0.04 ms in the village, 0.09 to 0.18 in the forest, 0.08 to 0.16 in Umbral Plains | In Jaggedpine 28 % of the leaf triangles hold no leaf at all (counted). A trial is unfinished |
| **SMAA on edge pixels only** | 0.04 to 0.06 ms in the village, 0.07 to 0.10 in woods | The weights pass is half of SMAA: 0.112 of 0.221 ms, and 0.192 in Umbral Plains (measured) |
| **Vertex streams**: depth and shadow passes read 28 bytes, not 60 | 0.08 ms in three views (measured, in a trial) | Only solid ground was tried. Probably less once hidden scenery is left out of the pre-pass |
| **Shadows of swaying plants** drawn in finer steps, not every frame | 0.4 to 0.55 ms in Umbral Plains, nothing in Jaggedpine | Needs the kept sun shadows (#524). The far shadows would move in small steps |
| **Smooth Ground's set-up** | 0.05 to 0.15 ms; about 4 s less of 6.2 s load work; about 350 MB less video memory | 4.32 million triangles come closer to the curve than today's 9.22 million: at worst 0.22 units off, not 0.41 (measured, on the CPU). The picture changes a little |
| **Grass on the CPU** | not known | The grass that is back costs about 0.8 ms of the main thread a frame (measured). Profile it first |
| **Depth pre-pass without `discard`** on solid ground | not known | The lawn did gain from this. Partly covered by #518 |
| **GPU culling in Umbral Plains** | 0.19 ms (measured) | With #518 and #520, but the automatic choice stays on the CPU there. Its cost constants fit other views |
| **FSR 3.1 in strips**, so its data stays in the cache | 0.1 to 0.25 ms, at most 0.39 | Only designed, never tried. Try one pass first |
| **Lamp shadows on grass** | none: it costs time, not known how much | A picture fault: grass takes a lamp's light without its shadow, so a shadow by a fire disappears in tall grass |
| **Hitches after a weather message** | one hitch of about 133 ms each time | Seen on four occasions, on old and new builds, 1 to 5 s after the server's weather message. That it is the cause is a guess |
| **"Prepare" counted as "Wait"** | none: it repairs the measuring | See "Traps". Do this before looking for hitches or CPU time |
| **Borderless as cheap as Fullscreen** | up to about 40 W on one desktop (measured, short) | At a fractional desktop scale the picture may be one pixel larger than the screen, so the compositor draws it again (guess) |

## Read more

- What each pass does: [Depth pre-pass](../graphics.md#depth-pre-pass),
  [The zone's light pass](../graphics.md#the-zones-light-pass),
  [Character lamp light](../graphics.md#character-lamp-light), [SMAA](../graphics.md#smaa),
  [AMD FSR 3.1](../graphics.md#amd-fsr-31), [Culling](../graphics.md#culling),
  [Kept sun cascades](../graphics.md#culling-kept-sun-cascades), [Light shadows](../graphics.md#light-shadows).
- GPU culling measured on another AMD card: [GPU visibility](../graphics.md#gpu-visibility) and
  [Viewer measurements](../graphics.md#viewer-measurements-before-splitting-long-material-runs).
- The CPU side: [Worker threads](../graphics.md#worker-threads) and
  [Lua UI performance](../dev-ui.md#lua-ui-performance).
