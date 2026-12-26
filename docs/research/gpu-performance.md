# GPU performance

What has been measured about the Vulkan renderer's GPU time and power: how to measure it, what made it faster, what
did not, and where time is still to be won. How each pass works is in [Graphics](../graphics.md).

Unless a line says otherwise, the figures come from **one machine**: Radeon RX 7900 GRE, RADV (Mesa 26.3), Linux, the
zone viewer at 3840 x 2053, modern lighting and the depth pre-pass on, MSAA off, in December 2026. NVIDIA and Intel
cards and the Windows drivers were not measured. Take the ideas from here and measure the gain on your own card.

- **Measured** figures are given plainly. An **estimate** or a **guess** is called that.
- Tables measured on different days or commits do not add up. Compare within a row only.
- "ms" is GPU time a frame, summed over the passes of `--gpu-timing`, unless a line says otherwise.
- Jaggedpine (14.2 million triangles, 7.2 million after the second round) and Umbral Plains stand for heavy outdoor zones, the
  Bazaar for a crowded indoor one. "Village" and "forest" are two views in Jaggedpine.
- The Jaggedpine figures, "Merged together, December 2026", the second round and the per-pass tables were made with
  Coarse Lamp Light at 2 x 2 (`--zone-light 2x2`). The viewer has it off by default, the client on. Without it there is
  no `zone light` pass. Where all eight changes are taken together, only the row "This page's" has it.
- Loading times, stutters and the main thread have a page of their own: [Loading and hitches](loading-and-hitches.md).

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
| A [Tracy build](loading-and-hitches.md#one-stutter-followed-with-tracy) | each Vulkan pass's triangles and pixels, video memory by kind, and what the main thread and the workers do meanwhile |
| RenderDoc, Radeon GPU Profiler | what a pass draws and what holds it up; labels carry the timer's pass names |

More in [Zone viewer: a crowd](../graphics.md#zone-viewer-a-crowd), [GPU captures](../graphics.md#gpu-captures),
[The performance window](../dev-ui.md#the-performance-window) and [Nightly performance](../ci.md#nightly-performance).

**Start small.** 600 frames take two or three seconds. Measure once, at the view where your idea must win most. Too
little there? Stop, and write it down. Only then do the other views. After a later change to your code, measure again
only what that change can touch.

**Ask first what the most is that you could win.** Leave the whole thing out in a throwaway build and time that. The
detail textures on Jaggedpine's ground: left out, 0.50 ms less. A stand-in for the new way: 0.48. The finished change:
0.44. If the first figure is too small, you are done in ten minutes.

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
ten, and 0.059 ms at most. One run of 600 frames shows a gain of 0.1 ms. For less, repeat it. One pass's own row
repeats better: the zone's was within 0.001 ms in four pairs, run in one sitting.

**The viewer's clock must be your frame rate.** `--frame-dt 0.0166667` is 60 frames a second, `0.0069444` is 144. Some
work is done once per so much time: kept shadows, plants in the wind. The cheaper plant shadows of #536 save 0.26 ms
in Umbral Plains at 60 and 0.52 at 144.

**Counting can change the count.** A precise occlusion query beside a pipeline statistics query made the card run many
more pixels: 14.2 million instead of 11.1 in one view, 20.3 instead of 7.2 in another. All the extra ones were in draws
that test depth for equal. Count pixels without the other query.

**A recording can hang the card.** One RGP recording did, on this machine:
[What is the card waiting for?](gpu-profiling.md#what-is-the-card-waiting-for-amds-profiler-rgp).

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

**A lower cap saves more than any pass.** From 144 to 120 frames a second: 9 W less in the Bazaar and 28 W in
Jaggedpine. From 144 to 60: 31 and 61 W. In the viewer, without a window.

**The display mode changes the watts.** The client at one spot at night, at a 144 fps cap, 19 to 34 seconds each:

| Window | Borderless | Fullscreen |
|---:|---:|---:|
| 134 W | 116 W | 117 W |

This is one Linux desktop: KDE Plasma (KWin 6.8, Wayland). Its compositor draws a window onto the screen again.
Borderless and Fullscreen pictures go straight to the screen, but not while the desktop changes the colours: with KDE's
Night Light on, Borderless was drawn again too and cost as much as the window. Name the display mode with every power
figure, and say so when there was no window at all.

**Busy percent alone says nothing.** The driver changes the clock to keep the card about equally busy. Two views at
the same cap were 69 % and 70 % busy, at 1.96 GHz with 156 W and at 1.60 GHz with 121 W. Read the clock beside it.

**Plants grow on other threads.** How many stand at frame 40 is a race: three runs of plain main had 947, 111 and 111
plants, and the pictures differed. At frame 600 one view had 3,384 plants where it had 66 at frame 40. Use
`--no-grass` when plants are not the subject. When they are, use long runs.

**The viewer's crowd carries too many lights close by.** With `--crowd 120 --crowd-lights 40` in the Bazaar, 22.8 of
the 40 lights reach an average zone pixel. In a live frame it was 2.9 of 28. The same scene takes 4.04 ms with those
lights and 2.88 ms without; the live game is between the two, nearer the second. Crowd pictures made with an upscaler
also differed from run to run.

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
| SMAA, a cheaper choice than MSAA | everyone who used MSAA for edges | adds 0.19 to 0.23 (before its calm distance, below); 4x MSAA adds 1.67 to 1.92 | #476 |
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

**Where the time went.** The Jaggedpine village by day in the same comparison, with this page's settings:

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

### Second round, December 2026

Each row against its own "before". The figures are from before #531 and were not made again after it. **Do not add
them up.**

| Idea | Where it helps | Measured, ms a frame | PR |
|---|---|---|---|
| Old-format ground mixes its detail textures in first and is lit once; they were drawn over it and lit again | zones with detailed ground | Jaggedpine village 3.45 → 3.05, entrance 3.28 → 2.95, forest 3.06 → 2.90; village at 144 fps 123 → 111.5 W. **Loading 0.09 s longer, 37 MB more video memory** | #535 |
| Sun shadows of swaying plants drawn every few frames | woods in the wind | Umbral Plains by day 3.44 → 2.92, by night 3.59 → 2.94, at 144 fps | #536 |
| Adaptive GPU culling decides by the share it hides, not by a count | Umbral Plains | 3.43 → 3.20; eight other views within 0.05 | #535 |
| Coarse Lamp Light on by default | lamp-lit places | village 3.70 → 3.57; Bazaar at night with 40 characters 2.46 → 2.25 | #536 |
| Smooth Ground closer to its curve with half the triangles | large old-format zones | 0.07 to 0.18 less in five views; video memory 1980 → 1632 MiB. The picture changes a little | #532 |
| Characters wholly behind a wall not drawn while the view stands still | crowds | live Bazaar 2.77 → 2.64, main thread 3.97 → 3.49 | #535 |
| Leaf triangles that hold no leaf left out, without MSAA (28 % of them in Jaggedpine) | woods | forest 3.21 → 3.09, long view 3.21 → 3.12; Umbral Plains nothing | #535 |
| Grass and plants take the shadows of lamps and fires | the picture only | costs at most 0.010 | #536 |

**All of them together**, against main of 22 December, both with Coarse Lamp Light on, at this page's settings:

| Village | Zone entrance | Forest | Umbral Plains by day | by night | Bazaar, 300 characters |
|---:|---:|---:|---:|---:|---:|
| 3.60 → 3.05 | 3.45 → 2.95 | 3.22 → 2.90 | 3.46 → 2.67 | 3.60 → 2.69 | 2.86 → 2.74 |

The three Jaggedpine columns are at the viewer's clock of 60 frames a second, the others at 144. They also set two
sittings side by side: the ground's change was measured a day later.

**Where the time goes now.** The village again, 3.05 ms: zone colour 0.49, grass 0.31, SMAA 0.31, zone lamp light 0.28,
upscale and post 0.28, sun shadows 0.26, bloom 0.26, depth pre-pass 0.25, ambient occlusion with its depth 0.19, sky and
clouds 0.15, culling on the GPU 0.13, the rest 0.14.

**SMAA costs more since.** With the modern lighting it now also steadies the far ground and buildings (the
[calm distance](../graphics.md#smaa)), and no figure above has that. It adds 0.21 to 0.32 ms to the whole frame at
3840 x 2053: 0.26 in the village, 0.21 to 0.30 in the Bazaar, 0.32 in an open view over Jaggedpine. The pass is `far
history`; the viewer's `--no-far-steady` leaves it out, for a comparison with these figures. SMAA with it is still far
cheaper than 4x MSAA.

**What the second round taught**

- **Divide a pass's pixels by the screen's.** The zone shaded 13.2 million pixels on a screen of 7.8 million, in a live
  session, with the pre-pass on. So something was drawn over the ground. That one division found the largest gain.
- **Nothing beats not doing it twice.** Light, shadow and haze are the dear part of a pixel. If two layers get the same
  light, mix the layers first and light them once: the result is the same by the arithmetic.
- **A rule of thumb must be about shares.** Culling chose by a number of triangles that fitted one zone. The share that
  was hidden fits all of them.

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
| `early_fragment_tests` in the zone's colour pass | no gain (#471); no figures kept | the driver already tests early there | for leaves alone it was 0.02 ms slower in Jaggedpine and 0.01 in Umbral Plains |
| Occlusion queries for the sun shadow maps | 0.08 ms **slower** (#471) | the queries cost more than they saved | not expected |
| Fewer characters in the near sun shadow maps | at most 0.03 ms GPU less, 0.04 to 0.06 ms CPU more (#466) | the test itself takes CPU time | the test moves to the GPU |
| Scene lights outside the view left out | 1 to 2 % of the zone pass (#474) | few lights fall away, and reflections and plants read the same list | not expected |
| SMAA's last step on edge pixels only | village and Umbral Plains 0.06 to 0.07 ms less; an open view 0.05 **more**, the Bazaar 0.015 more | not known: in the open view the pre-pass and the zone got slower, not SMAA | that loss is explained |
| Leaf sheets cut closer to the leaves, on top of leaving out the empty ones | 0.02 to 0.17 ms in Jaggedpine, 0.03 in Umbral Plains | up to 0.05 % of the pixels changed by more than 2 of 255 | a way that changes nothing |
| No lamp light in full daylight | at most the 0.32 ms of its pass | it shows: on house fronts in the shade 0.6 % of the pixels changed at two in the afternoon, 9 % in the morning | not expected |
| No sun shadow for a character that stands in the shade already | not built; 0.2 to 0.3 ms was expected in the Bazaar | true in every picture (no character changed one texel), but the cheap test, a sphere round the character, could not prove it for 20 of 200 | a box round the posed bones instead of the sphere |
| Hidden characters not posed either | 0 to 0.09 ms, all threads together | nearly all of them still need their pose for a lamp's or the sun's shadow | not expected |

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
| **Vertex streams**: depth and shadow passes read 28 bytes, not 60 | 0.08 ms in three views (measured, in a trial) | Only solid ground was tried. Probably less once hidden scenery is left out of the pre-pass |
| **Grass on the CPU** | not known | The grass that is back costs about 0.8 ms of the main thread a frame in Jaggedpine (measured). In Umbral Plains, with little grass in view, 0.03 ms. Profile it first |
| **Characters without `discard`** where a part has no alpha test | about 0.17 ms in a live Bazaar at 144 fps | Without `discard` anywhere the characters' pass was 0.13 of 0.57 ms shorter at full clock (measured). A test that can never fail changes no pixel |
| **Carried lights on characters** | not known | The dearest part of that pass: 0.33 of 0.57 ms with 28 lights, nearly all in reach (measured). Lists per cell did not help, see above |
| **Lamp shadows of far lamps** every second frame, when only characters move in them | 0.08 to 0.12 ms in crowds | As the far sun cascades do already |
| **Classic lighting reads its ground layers itself** too | at most 0.11 ms in classic (measured); about 80 MB of video memory and most of 0.09 s of loading | The modern way is there (#535). Classic needs two light values in the pixel |
| **Smaller shadow maps in memory** | no time | They take 543 MiB of video memory in every zone (measured), more than anything but a large zone itself. It matters for many clients on one card |
| **Depth pre-pass without `discard`** on solid ground | not known | The lawn did gain from this. Partly covered by #518 |
| **FSR 3.1 in strips**, so its data stays in the cache | 0.1 to 0.25 ms, at most 0.39 | Only designed, never tried. Try one pass first |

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
