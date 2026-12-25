# Loading and hitches

What has been measured about loading screens and about single frames that take too long, called hitches: how to find
the cause, what made it better, and what is left. The graphics card's work a frame is in [GPU
performance](gpu-performance.md).

Unless a line says otherwise, the figures come from **one machine**: Ryzen 7 7800X3D, Radeon RX 7900 GRE, NVMe disk,
Linux, Vulkan, in December 2026. An **estimate** or a **guess** is called that.

**TL;DR**

1. **Find out who waits for whom** before you make anything faster. In most cases below the work itself was not slow.
2. **The main thread only hands over.** It never waits for a disk, reads a file or makes smaller versions of a texture.
3. **Look at the other threads.** One busy thread and six idle ones is a common sight behind a loading screen.
4. **Do not wait for an answer that may never come.** Ask something else that is always answered, and look at the order.
5. **A job that is dropped gives back at once what it had claimed.** Else the next one does without, or does it twice.
6. **Look at the add-ons too.** The longest hitches that were left in play came from a script.

## How to find the cause

| Tool | Gives |
|---|---|
| **Log hitches** (Options, or `ui.perf_log_hitches=1`) | each long frame in the log, with the phases and sections it spent its time in |
| the log's `zone-in: loading screen up` line | how long the screen stood, when the zone was ready, and how many characters it waited for |
| the [performance window](../dev-ui.md#the-performance-window) | each section's average and slowest frame, live |
| a [Tracy build](#one-stutter-followed-with-tracy) | all threads side by side: the jobs, the waits for locks, disk and server, the steps of a load, each packet by its kind |

The log says **which** part was long. For **why**, use the Tracy build: in the frame that was long, look at what the
main thread waits for, and then at the thread that has it.

### Traps

**A long frame is not always a hitch.** At a frame cap the interface is painted again some 30 times a second, and that
frame takes 10 to 12 ms at 144 fps while the next one is shorter. In one live session 11 % of the frames took 8 to 12
ms. The log counts from 1.5 times the usual time, so at 144 fps with many windows open it can write hundreds of lines
that nobody feels. Look at those over 16 ms first.

**Exactly 33.3 ms, many times in a row, is no fault.** The window was in the background, where `display.background_fps`
holds it at 30.

**The server is part of the wait.** Of 17 s for a login straight into Jaggedpine, 10.8 were the server's, before it gave
the zone's address. Take the server's part off before you compare two logins.

**One login proves little.** The number of characters, and what the disk still has in memory, change between two.
Compare the parts, not the whole.

**A profiler takes memory.** With Tracy's sampling on and its viewer connected, the client held about 0.9 GB more after
a minute in a zone, and it kept growing slowly.

## One stutter, followed with Tracy

[Tracy](https://github.com/wolfpld/tracy) is a free profiler. A client built with it records what our marks name, on
all threads, while a recorder is connected. How to build it, and what each name means, is in dev-ui.md under "A Tracy
build". This is how one stutter was found with it.

**The performance window or Tracy?** The window tells you *that* something is slow, Tracy tells you *why*.

| Question | Performance window (`/perf`) | Tracy |
|---|---|---|
| How fast is it now? | yes, in the game, in every build | only in a build of your own |
| What does each part cost? | its average and its slowest frame | every single time |
| What happened in that one long frame? | which part was long | each step in it, and what it waited for |
| What did the other threads do meanwhile? | no | yes |
| Where does a loading screen go? | no | each step, and the waits for the server |
| How many pixels does each pass draw? | no | yes, with Vulkan |
| What fills the video memory? | the total | each kind, with Vulkan |
| The same session again tomorrow, or beside another | no | yes, it is a file |

**1. Record.** Let the client wait for the recorder, so that the start is in it too. In one terminal:

```sh
tracy-capture -a 127.0.0.1 -o stutter.tracy -s 300
```

and in another:

```sh
HAILSTONE_TRACY_WAIT=20 build/hailstone/hailstone
```

Play until it stutters. The recording stops after 300 seconds, or sooner with Ctrl+C. Five minutes made a file of about
90 MB.

**2. Find the frame.** Open the file in Tracy's viewer. The bars at the top are the frames, and a high bar is a long
frame. Click it. In our case, at a spell, one bar was 106 ms high where the others were 7.

**3. Read the main thread from the top down.** Each block lies on the one that called it. Follow the widest one down
until it has no wide block under it. Ours went from the frame to `particles`, to six times `upload texture`, and in each
of them to `mip levels`: 99 of the 106 ms.

**4. Ask why it is there.** Making the smaller versions of a texture is work, not a wait. So the question was: why on
this thread? Characters' and objects' textures had theirs made by the thread that loads them. Those of spells did not.

**5. Is it often?** "Find zone" in the viewer, or `tracy-csvexport`, gives the count, the mean and the longest of a
name. It was not this one spell: others took 9 to 15 ms each, the first time they were seen.

**6. Repair, and record again.** The loader's thread makes them now (#534). In the next recording no spell stood
out.

If the widest block is a **wait**, go to the thread that it waits for, at the same moment. That is how the long loading
screen of the Bazaar was understood: `wait for the character library` on four threads, and on a fifth the
models that were built with the lock held.

**Before you share a recording:** it holds the log's lines and the names of the user and the computer. Share it only
where you would share your log. And never give away a client that was built with Tracy: any program on the computer can
read what it does.

A script can read a recording too: Tracy 0.15.1 has Python bindings, and in `extra/mcp` a server that answers questions
about a file. Handy for "in which frames over 16 ms did a script's window take more than 5".

## What worked

| What you saw | The cause | What was done | Before → after | PR |
|---|---|---|---|---|
| Large old-format zones load slowly | each triangle of the smoothed ground wrote its own corners, and the renderer joined them again; much of it on one thread | each corner once, normals and edges on up to four threads | Jaggedpine 9.2 → 6.7 s, peak memory 4364 → 2858 MiB | #532 |
| The same | the ground was cut into twice the triangles its curve needs | fewer, better placed | Jaggedpine 6.6 → 4.7 s, peak 2852 → 1840 MiB | #532 |
| A zone's textures hold the main thread | their mip levels (the smaller versions) were made there, one by one | made while the zone loads, on up to four threads | Umbral Plains 324 ms of main thread gone, load 0.21 s less | #532 |
| Five seconds of nothing at each login to a server without Hailstone's own script | the client waited for the files that only this script sends | it also asks something every server answers; that answer coming alone means there is no script | 5.0 → 0.6 s | #533 |
| The loading screen of a crowded zone stays long | one thread made all characters' looks, one after the other; it also waited for the character library's lock while models were built | textures read without the lock; up to four threads take looks from one queue, behind the loading screen only | about 360 characters 4.4 → 2.9 s | #533 |
| A long frame when somebody changes equipment | a look that was replaced half-way gave its textures back too late, so the main thread read them all | given back at once; a look that still misses some goes back to the background | longest step 31.4 → 0.5 ms (test) | #533 |
| A long frame at the first cast of a spell | six textures' mip levels on the main thread: 99 of the 106 ms | made by the loader's thread | six textures 30.5 → 0.3 ms (test) | #534 |
| A long frame after each fight | an add-on saved its data, and the call waited until the disk had it | the file thread does it; reading it back at once still works | 5.1 → 0.13 ms (test); in play such frames had taken 21 to 25 ms | #534 |
| 30 to 43 ms about once a minute | an add-on's window put a fresh table in a file-level local on every draw; Lua's small collections never free those | a field of one table instead: [Lua UI performance](../dev-ui.md#lua-ui-performance) | 400 of 400 old tables stayed, now 1 (test) | the add-on's own |

With all of these but the last in one build, a live session of four and a half minutes had six frames over 16 ms in
play. Five were Lua's collections, and three of those the big ones of that add-on. The sixth was a script being started.

An older suspicion, a hitch some seconds after the server's weather message, was not seen in the recorded sessions. The
textures of a new effect fit those hitches better (guess).

## Where the time goes now

| Bazaar, live, 4.3 s | s |
|---|---:|
| the server | 1.6 |
| the zone | 0.3 |
| the characters' looks (213) | 1.9 |
| the rest | 0.5 |

Jaggedpine's zone takes 3.7 to 4.2 s in the client, most of it the smoothed ground, the land round the zone and the
zone's meshes. Making pipelines takes under a millisecond once they are in the cache.

## Still open

Gains are **estimates**.

| Idea | Expected gain | What is known |
|---|---|---|
| **Character models built without the library's lock** | 0.6 to 0.9 s of the Bazaar's 4.3 | Two models of 0.47 and 0.39 s are built with the lock held. The four threads that make looks wait meanwhile: 71 % of all their waiting (measured) |
| **Keep the looks of the last two zones** | up to 2 s when you come back to a crowd | Today only what was drawn in the last zone is kept: of 262 looks taken along, 10 came back (measured). It needs up to 0.8 GB of video memory (estimate), so it must watch the driver's budget and stay off with many clients on one card |
| **Characters' mip levels kept on disk** | 0.6 to 1.0 s at the first visit to a crowd | They are about half of a look's own time (measured) |
| **Few frames behind the loading screen** | 0.1 to 0.3 s (guess) | The hidden scene takes 3.4 ms of the card and up to 7 ms of thread time a frame (measured) |
| **Memory handed back once more after a load** | 116 to 294 MiB, in 5 to 8 ms (measured in the viewer, Linux) | For many clients on one computer |
| **The plants' ground and cover grids** | not known | They hold 709 MiB in Jaggedpine (measured) |
| **Lua's small collections at a chosen moment** | frames of 14 to 16 ms, about every 4 s in the Bazaar | One takes 3 to 6 ms, more with a larger heap. Between two paints of the interface nobody would see it |
| **A shorter wait at the end of the frame cap's sleep** | 0.35 ms of processor time a frame, no smoother picture | On Linux the sleep was late by more than 0.2 ms once in 2,500 times (measured) |
