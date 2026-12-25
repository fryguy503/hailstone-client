# Profiling a frame

**TL;DR**

1. **Choose a view** you can repeat: start the client with `--zone`, `--pos` and `--look`.
2. **Time each step** of the frame: run the same command with `--frames 600 --gpu-timing` added.
3. **Pixels or triangles?** Time it again with a smaller `--window-size`. If a step gets much faster,
   its pixels are the cost.
4. **Look inside one frame.** RenderDoc shows what is drawn, and how often. On an AMD card, AMD's profiler (RGP) shows
   what the card is waiting for.
5. **Make one guess** about the cause, and write down how much time it should save.
6. **Test it:** time the old and the new build in turns, twice each. Then compare pictures with `magick compare`.

This guide shows each step in a real case. In the forest zone Umbral Plains, the client ran below 144 frames per
second by day. Part of the cause was a sky that almost nobody could see.

You need a graphics card, your own game folder and a Release build, which is the fast kind. You do not need a server,
or any experience with profiling. Look at [GPU performance](gpu-performance.md) before you start. It lists earlier
attempts and their results. Is it a loading screen that takes long, or a stutter now and then? Then go to
[Loading and hitches](loading-and-hitches.md).

## Which view do you measure?

You can only compare two measurements of the same view. So use the zone viewer: the client, started with `--zone`. It
needs no login, and the camera, clock and wind are the same in every run.

Run all commands from the repository's folder. This one saves your view as `view`, in bash or zsh:

```sh
export EQ_GAME_DIR=/path/to/your/game/folder
view=(build/hailstone/hailstone --zone gfaydark --pos 0 0 300 --stand --look 215 -8 --time 12
  --window-size 3840x2053 --lighting modern --msaa 1 --depth-prepass --shadows 4096
  --view-distance 4 --no-vsync --frame-dt 0.0069444)
```

You will see no output, and that is normal. Greater Faydark (`gfaydark`) is a safe zone to practise in.

For your own slow place, change `--zone`, `--pos` and `--look`. In the client, `/loc` prints your position. Give
`--pos` its three numbers in the same order. `--look` takes a direction and a tilt in degrees. Try a few values until
the view is right.

The command above is only for practice. Our real case was a hill in the forest of Umbral Plains, at eight in the
morning. Now find out where the time goes.

## Which pass is slow?

A frame is built in steps, called passes: the shadows, the sky, the zone, and so on. This draws 600 frames, then logs
the average time of each pass on the graphics card:

```sh
"${view[@]}" --frames 600 --gpu-timing
```

You should see a list of `gpu pass:` lines, with the total at the end. These were the largest in Umbral Plains:

```text
gpu pass: 1.899 ms sun shadows
gpu pass: 1.601 ms sky
gpu pass: 1.011 ms zone
gpu pass: 0.684 ms zone depth prepass
...
gpu pass: 7.206 ms in all
```

At 144 frames per second, a frame may take 6.9 ms. This one took 7.2 ms in all. The sky stands out, because this
forest view showed almost no sky. Look for that: a high cost for something you hardly see.

The "zone depth prepass" draws the zone once without colour, only to find out what is in front. It returns below.

The log also gives a frame time, which is often longer than all passes together. That does not mean you missed a pass.
Compare passes, not frame times.

Now you have a suspect. Next, find out what kind of work makes it slow.

## Is it the pixels or the triangles?

Make the window smaller. The triangles stay the same, but there are fewer pixels to colour. A pass that gets faster
was busy with pixels. The last `--window-size` counts, so you can add one:

```sh
"${view[@]}" --window-size 1920x1026 --frames 600 --gpu-timing
```

You should see some rows drop and others stay. Do it at 2880x1540 too. Umbral Plains gave this, in ms:

| Pass | 3840 wide | 2880 wide | 1920 wide | So the cost is |
|---|---:|---:|---:|---|
| Sky | 1.60 | 0.91 | 0.42 | pixels |
| Zone | 1.01 | 0.72 | 0.55 | both |
| Sun shadows | 1.90 | 1.89 | 1.91 | not tied to the window |

The smallest window has a quarter of the pixels, and its sky took a quarter of the time. So the sky's cost is pixels.

The sun shadows are your check. They are drawn into pictures of their own, which keep their size. So their time should
stay about the same. If it does not, measure again.

Do not go far below 1920 wide. The times may then stop dropping, because the card waits for the processor and slows
itself down.

You know now that the sky's pixels are the cost. To see how many there are, look inside the frame.

## What does the pass really draw?

[RenderDoc](https://renderdoc.org) is a free program that records one frame, so that you can step through it draw by
draw. A draw is one command that tells the graphics card to paint something. Install it, then pick one of these two
ways to record.

**With a window**, start `qrenderdoc` from the same terminal, and open **File → Launch Application**. The command
`echo "${view[@]}"` shows what to fill in: the first word is the program, the rest are its arguments. Use the
repository's folder as the working directory. Press F12 in the viewer to capture. Double-click the new capture in
RenderDoc to open it. Then use **File → Save Capture As**, with the name `zone_frame300.rdc` in the repository's
folder.

**Without a window**, save `capture.py` from the end of this page in the repository's folder, but do not commit it.
Open RenderDoc once by hand first: its first start asks a question that a script cannot answer. This records frame
300:

```sh
RDC_COMMAND="${view[*]} --frames 600" RDC_FRAME=300 RDC_OUT=zone \
  SDL_VIDEO_DRIVER=offscreen QT_QPA_PLATFORM=offscreen qrenderdoc --python capture.py
```

You should find `zone_frame300.rdc`, of about 440 MB. The script's messages are in `zone.txt`.

Now let `passes.py`, also from the end of the page, count the work in each pass:

```sh
RDC_FILE=zone_frame300.rdc QT_QPA_PLATFORM=offscreen qrenderdoc --python passes.py
```

You should find a table in `zone_frame300.rdc.txt`. Three rows from Umbral Plains:

```text
pass                              draws      vertex       pixel     samples
sky                                   1           3   7,883,520   7,883,520
zone depth prepass                  537   1,150,759  59,501,457  24,123,885
zone                                742   1,855,197  19,231,423   8,066,603
```

"Vertex" counts the corners of triangles. "Pixel" is how many times the card calculated a pixel. "Samples" is how many
of those results were kept, because nothing was in front of them at that moment.

The window had 7.9 million pixels, so the sky was worked out for every one. The finished picture showed sky in only
0.5 % of them. The forest was painted over the rest. That is called overdraw: work on a pixel that is covered later.

The order of the passes shows why. The sky was drawn first. Only after that came the depth pre-pass, which finds out
what is in front. So the card did not know yet which sky would be covered.

In RenderDoc's own window, look in this order:

1. **Event Browser:** the passes, their order and their draws. They have [the same names](../graphics.md#gpu-captures)
   as in the timing.
2. **Texture Viewer:** what a pass draws into. Its overlay "Quad Overdraw (Pass)" colours
   the places where pixels are done more than once.
3. **Pipeline State:** the settings of one draw, such as the depth test, which skips what is behind something else.

RenderDoc can show a time for each draw, but it measures its own replay of the frame, not the game. Take times from
`--gpu-timing`. Its counting can also add some pixel runs, so read "pixel" as "at most this many".

**A quick check: divide a pass's pixels by the window's.** More than 1 means that something is drawn over something
else. Later we found this in the forest zone Jaggedpine. The zone took 13.2 million pixels in a window of 7.8 million,
although the depth pre-pass was on. The detail textures on the ground were drawn over it, and each of those pixels
worked out all its light again. Lit once, the zone took 7.6 million. In the zone viewer that saved about
11 W at 144 frames per second.

For the sky, this was enough for a guess. If nothing stands out in your table, read the next section before you guess.

## What is the card waiting for? AMD's profiler (RGP)

You know what a pass draws, but not always why that takes long. The Radeon GPU Profiler, or RGP, shows how busy the
parts of an AMD card are during one frame. It is free: [download it from AMD](https://gpuopen.com/rgp/) for Windows or
Linux. Do you have a good guess already? Then you can skip this section.

> **Save your own work first.** One of our recordings hung the graphics card: a black screen, and only the power
> button helped (RX 7900 GRE, Mesa 26.3.2, Linux 7.3.9, December 2026). Others before it went well. It happened
> in the second in which the file was saved, in the part of the card that writes such recordings. We do not know why.
> So record only when you need the reason, with no other work open, and never on somebody else's computer without
> asking.

**On Linux,** Mesa, the usual graphics driver, can record the file by itself. This records one frame:

```sh
MESA_VK_TRACE=rgp MESA_VK_TRACE_FRAME=300 MESA_VK_TRACE_PER_SUBMIT=0 \
  "${view[@]}" --frames 400
```

You should see "RGP capture saved to" and a file in `/tmp`. Open that file in RGP.

**On Windows,** AMD's Radeon Developer Panel records it. Start the panel first, enable "Profiling" and tick
"Collect counters". Then start the viewer without `--frames`, and click "Capture profile". This comes from
[AMD's manual](https://gpuopen.com/manuals/rdp_manual/features/); we did not try it.

RGP shows a lot. Look at these four things, in this order:

1. **Wavefront occupancy,** on the Events tab, shows how full the card is over time. A wavefront is a group of pixels or
   vertices that the card handles together. The row "User events" shows our pass names, so you can find your pass.
2. **L0 cache hit,** one of the "Cache counters" in the same pane. A cache is a small, fast memory on the card. A hit
   means that the data was already there.
3. **Pipeline state** shows one draw and its shader, the small program that runs for each pixel. Right-click a draw in
   the first pane to go there.
4. **Context rolls,** on the Overview tab, counts the changes of drawing settings. Many of them can make the card wait.

Now compare your pass with the rest of the frame:

- **Many wavefronts, high cache hits:** the card is busy calculating. The shader does too much, or runs too often.
- **Many wavefronts, low cache hits:** the card is probably waiting for memory. The shader may be jumping around in a
  large picture.
- **Few wavefronts:** the card cannot start work fast enough. Look for many small draws, or many context rolls.

The sky was the first kind: many wavefronts, and 93 % cache hits. So the card was not waiting. It was calculating a
sky, as fast as it could, for pixels that the forest would cover.

RGP shows times too, but recording slows the frame down. Use it for the reason, and `--gpu-timing` for the time.

RGP works with AMD cards only. For an NVIDIA card, look at NVIDIA's own
[Nsight Graphics](https://developer.nvidia.com/nsight-graphics); we did not try it.

## What is your guess?

Write one sentence with a cause, a change and a number. For the sky: "It is drawn before we know what covers it. Drawn
after the depth pre-pass, it will cost about 1.6 ms less."

The number keeps you honest. If only 0.3 ms goes, your explanation is wrong, even though the client got faster. Go
back to the capture and make a new guess.

Now make the smallest change that tests the guess. For the sky, that was moving one draw to a later place.

## Did it work?

Before you build the change, keep a copy of the old program:

```sh
cp -r build/hailstone old-hailstone
```

Run these two lines twice, with nothing else using the card. Line 1 is the old program, line 2 is the new one:

```sh
old-hailstone/hailstone "${view[@]:1}" --frames 600 --gpu-timing
"${view[@]}" --frames 600 --gpu-timing
```

You should see the same rows in every run. If the two old runs differ as much as old and new do, you have not measured
a gain.

The sky went from 1.61 to 0.05 ms, and the whole frame from 7.23 to 5.67 ms. So the time was really gone, and had not
moved to another pass. In the Bazaar, an indoor zone where nothing should change, the sky stayed at 0.53 ms.

Then compare pictures. `--no-dither` turns off a fine noise that changes from frame to frame. ImageMagick counts the
pixels that differ:

```sh
old-hailstone/hailstone "${view[@]:1}" --frames 600 --no-dither --screenshot "$PWD/old.png"
"${view[@]}" --frames 600 --no-dither --screenshot "$PWD/new.png"
magick compare -metric AE old.png new.png null:
```

You should see 0 if they are equal, as they were for the sky. If not, look at both, also while the camera moves.

Write down the view, the card, the figures and the picture check. The sky became
[#483](https://github.com/projecthailstone/hailstone-client/pull/483), a good example to follow. Did your idea fail?
Add it to [What did not work](gpu-performance.md#what-did-not-work). Then nobody has to try it again.

## Before you share a capture

A capture holds everything in the frame: art from the original game, and from a live game also names, chat and perhaps
account data. Never put one in the repository or an issue. Share your steps and figures instead, and delete the file.

## When you need more

| Tool | Good for | It cannot tell you |
|---|---|---|
| `--gpu-timing` | the time of each pass | why a pass is slow |
| [Performance window](../dev-ui.md#the-performance-window) | the same, live in the client | the same moment twice |
| RenderDoc | what is drawn, and how often | real times |
| A [Tracy build](loading-and-hitches.md#one-stutter-followed-with-tracy) | a whole session: each frame, all threads, the waits, and with Vulkan each pass's time, triangles and pixels | why a pass is slow |
| RGP | what the card waits for | real times |
| `RADV_DEBUG=shaderstats` | the size of each compiled shader, on Linux with AMD | how often it runs |
| `power1_average` in the card's `hwmon` folder | power in microwatts, on Linux with AMD | which pass uses it |
| `/debug_perf_gather` in the client ([commands](../commands.md)) | the card's power, clock and frame against a list of settings and, with Direct3D 12, passes left out, all in one run (AMD's ADLX on Windows, `hwmon` on Linux) | why a setting costs what it does |

- **Another moment:** set `MESA_VK_TRACE_TRIGGER` to a file name, and RGP recording starts when that file appears.
- **No graphics card at hand:** in a script, `capture.GetStructuredData()` lists every recorded call without a replay.
- **Other readers:** [renderdoc-mcp](https://github.com/Linkingooo/renderdoc-mcp) (MIT) and
  [rgp-analyzer-cli](https://github.com/taowen/rgp-analyzer-cli) (GPL 2.0). We use both with changes of our own. One
  full decode in the second took 21 minutes and 10 GB of memory.

## The two scripts

They run inside RenderDoc's program, so you have nothing to build.

Tried on Linux with RenderDoc 1.47 and Mesa 26.3. Not tried for this page: the windows of RenderDoc and RGP, the smaller
window in `gfaydark`, `old-hailstone`, `--screenshot`, `RADV_DEBUG` and the trigger file.

`capture.py`:

```python
import os, shlex, sys, time
import renderdoc as rd

command = shlex.split(os.environ["RDC_COMMAND"])   # the program and its arguments
out = os.path.abspath(os.environ["RDC_OUT"])       # folder and first part of the file name
sys.stdout = open(out + ".txt", "w", buffering=1)  # qrenderdoc does not show what a script prints

run = rd.ExecuteAndInject(command[0], os.getcwd(), shlex.join(command[1:]), [], out, rd.CaptureOptions(), False)
if run.result != rd.ResultCode.Succeeded:
    print("not started:", run.result)
    sys.exit(1)
control = rd.CreateTargetControl("", run.ident, "capture.py", True)
if control is None:
    print("no connection to the program")
    sys.exit(1)
control.QueueCapture(int(os.environ.get("RDC_FRAME", "300")), 1)
deadline = time.time() + 180
while time.time() < deadline:
    message = control.ReceiveMessage(None)
    if message.type == rd.TargetControlMessageType.NewCapture:
        print("wrote", message.newCapture.path)
        break
    if message.type == rd.TargetControlMessageType.Disconnected:
        print("the program ended before the capture")
        break
control.Shutdown()
sys.exit(0)  # in qrenderdoc: do not open the main window
```

`passes.py`:

```python
import os, sys
import renderdoc as rd

path = os.environ["RDC_FILE"]
sys.stdout = open(path + ".txt", "w", buffering=1)
capture = rd.OpenCaptureFile()
capture.OpenFile(path, "", None)
status, replay = capture.OpenCapture(rd.ReplayOptions(), None)
if status != rd.ResultCode.Succeeded:
    print("cannot replay:", status)
    sys.exit(1)
names = replay.GetStructuredFile()
passes, pass_of = {}, {}  # name: [draws, vertex runs, pixel runs, samples passed]; event: name

def walk(actions, label):
    for action in actions:
        name, inside = action.GetName(names), label
        if action.flags & rd.ActionFlags.PushMarker and not label and not name.startswith("vkCmd"):
            inside = name
        if action.flags & rd.ActionFlags.Drawcall:
            pass_of[action.eventId] = label
            passes.setdefault(label, [0, 0, 0, 0])[0] += 1
        walk(action.children, inside)

walk(replay.GetRootActions(), "")
counters = [rd.GPUCounter.VSInvocations, rd.GPUCounter.PSInvocations, rd.GPUCounter.SamplesPassed]
for result in replay.FetchCounters(counters):
    if result.eventId in pass_of:
        passes[pass_of[result.eventId]][1 + counters.index(result.counter)] += result.value.u64
print(f"{'pass':32}{'draws':>7}{'vertex':>12}{'pixel':>12}{'samples':>12}")
for name, row in passes.items():
    print(f"{name:32}{row[0]:7}{row[1]:12,}{row[2]:12,}{row[3]:12,}")
sys.exit(0)
```
