# Headless boxes

A box set's characters run as headless processes that load no render assets, and one display client keeps a
read-only copy of each box's game state built from the box's packets. The display can attach to any box: it loads
that box's zone if needed, draws from the copy and sends the box commands. The box stays the record of source.
Every character is a box, the one being played too: the display has no connection or game state of its own.

A mostly working version by another contributor may exist; see "Prior work".

## Today

- A box set (docs/layout.md, `core/box_sets.h`, `app/box_launcher.h`) starts one full client per character. With
  `display.background_fps` -1 a window draws nothing, but each process still has its window, GPU device, renderers
  and every asset a zone needs.
- Boxes report to the launching window through status files (`core/box_status.h`) and take commands from command
  files.
- Clients on one machine already talk through the actors' mesh (`net/actor_mesh.h`, ZeroMQ PUB/SUB over loopback,
  presence by `.peer` files and a held `.lock`), and share immutable asset bytes through the shared cache
  (docs/research/shared-asset-memory.md).
- The UI state E3 needs works without drawing (docs/todo.md "A headless client's UiHost": UiApi without the Lua UI
  and renderer is still open).

## Design taken

Status: in design; nothing built. "Steps" below gives the order of the work, and each step's state is noted there as
it moves.

In short:

- Each box is its own process and the record of source: it holds the connection and the game state, and runs the
  plugins, HSMono and scripts. It loads collision, the navmesh and game data, nothing to draw.
- Each box streams its zone packets and the state it sets itself to one display client. Unattached, presentation-only
  packets are left out and positions coalesced.
- The display keeps a read-only copy of every box's state, built by its own decoders on worker threads.
- Attaching to a box (from the display, or by `/foreground` in the box) loads its zone if needed, takes a snapshot of
  its chat and draws from its copy. The display then sends that box commands, never game packets.
- A gap in a stream, a box crash or a display restart is mended the same way: the box sends its catch-up log and the
  copy is built again.
- The display has no connection or game state of its own: the character being played is a box like the others, so a
  display restart logs no one out. The full client stays as it is for a player without boxes.
- While attached, the box runs in lockstep with the display's frames and its loop wakes on events, not a timer, so
  movement feels as it does in one process.
- Windows a box's scripts and plugins draw (E3's, Lua ImGui scripts') are drawn remotely: the box sends ImGui's draw
  data, the display draws it and sends the input back.

### Roles

| | Box | Display |
|---|---|---|
| Owns | the connection, the game state, plugins, HSMono and Lua scripts, movement and nav | the window, GPU, UI, audio; the login screen as a launcher |
| Loads | collision, navmesh, spell data and string tables (logic and E3 read them); no models, textures, render geometry, animations, sounds | everything for the attached box's zone |
| Game state | authoritative | none of its own; one read-only copy per box |
| Sends | packets, its own state and its windows' draw data to the display | commands, lockstep steps and window input to a box |

A box that moves on its own (E3 follow, `/nav`) needs collision and the navmesh; every box needs the spell table and
string tables. See "Data shared between boxes".

### Data shared between boxes

The shared cache (docs/research/shared-asset-memory.md) maps content-addressed blobs on every platform: on Linux with
`mmap(PROT_READ, MAP_SHARED)` (`platform/shared_file.cpp`), where its measurements were taken. What stops these from
joining it is their form: each is heap objects built per process, so each needs a flat, byte-backed form first.

| Data | Today | Flat form | Shared |
|---|---|---|---|
| Collision (`game::CollisionMesh`) | `std::vector<CollisionTriangle>`, a per-triangle light array, grids as `unordered_map<int64_t, std::vector<uint32_t>>` and `unordered_map<int64_t, GroundSubgrid>` | the triangles as one array; each grid as sorted cell keys and offsets into one index array; read with `ByteReader` or checked views, as the animation keys are | fully, by every box in the zone |
| Navmesh (`nav::NavMesh`) | built once with Recast from the zone's collision and kept in `cache/navmesh/<server profile>/<zone>.navmesh` (docs/navigation.md "Cache"); each process reads the file onto its heap and copies each tile into Detour's own allocation | not planned | no: each box keeps its own copy (below) |
| Spell table (`game::SpellTable`) | `unordered_map<uint32_t, SpellData>`; `SpellData` holds several `std::string`s | fixed-size numeric columns, strings as offsets into one pool, an id index; keyed by the source file's hash | fully, by every box whatever its zone |
| String tables (eqstr, dbstr) | likely as the spell table (not checked) | as the spell table | fully |

- Collision: the queries keep their behaviour; only the storage under them changes. It is already the next candidate
  in docs/research/shared-asset-memory.md.
- Navmesh: not shared for now. The build is already shared through the cache file, and the mesh files are small,
  so each box keeping its own copy of the tiles costs little. Mapping it would also be awkward: Detour writes into
  its tile data (`poly->firstLink`, the links array) and `NavMesh::mark_areas` writes area ids, so only a
  copy-on-write mapping would do, sharing part of it.
- Spell and string tables: the blob is derived from the player's game folder, so it lives in the cache under
  Hailstone's own folder like the rest. Nothing is written to the game folder or committed.

Order: measure a box first (step 1) to see which of these is large per process; then collision and the spell table,
which share fully once flat.

### The played character is a box too

Once the display can attach to any box and drive it, it needs no character of its own:

- One code path: no main character as a special case.
- A display crash, a lost GPU that does not recover, or an update or restart of the display leaves every character
  in the world; the display reconnects and resyncs.
- The played character's E3 runs in its own process like the others', so its GC pauses never stall the display's
  frame.

What it needs:

- Before the world: the display stays the launcher (accounts, box sets, add-ons, the updater) and starts a box that
  logs itself in to a named character, as box sets do today (`--account`, the character). Character select is
  drawn by the display from the box's stream ("Character select and switching characters"); character creation
  stays in the full client.
- The full client stays: a player without boxes does not pay for two processes. Display and boxes are an opt-in mode
  for box sets, built from the same code.
- Movement as described in "The box's loop".
- Script and plugin windows as described in "Script and plugin windows".

### The stream (box to display)

The display builds each copy with the decoders it already has, so no state format is invented.

- Inbound zone packets, from `ConnectionOptions::zone_packet_tap` (called with every zone packet before it is
  handled; used for captures today).
- State the box sets itself and the server does not echo, as a message of its own: the fields the previous work
  found ("Prior work", the box's own state), sent as they change, plus the nav path.
- The world session's state packets, which the server sends once at login: `OP_GuildsList`, `OP_ExpansionInfo`,
  `OP_LogServer`, `OP_MOTD`, `OP_SendMembership`, `OP_SendMembershipDetails`, `OP_SetChatServer2`, and Hailstone's
  server handshake (the server's rules). Not the login or world authentication exchange, nor character select. One
  machine, one user, so leaving those out is for a simpler stream, not for protection.

#### What is forwarded

Classified per opcode by what the packet does, not by its kind (a chat or combat packet can carry state):

| Class | Unattached | Attached |
|---|---|---|
| Changes state the display shows (spawns, HP, buffs, deaths and corpses, inventory, target) | forwarded | forwarded |
| Presentation only (chat and combat text, hit reactions, emotes, sounds, spell particles, one-off animations) | not forwarded | forwarded |
| Unknown, unclassified, plugin and server extension opcodes | forwarded | forwarded |

- Unknown is forwarded: a missing state packet corrupts the copy until a resync; an extra one costs bandwidth.
- The classification is a table, generated alongside the opcode list, so a new opcode gets a decision, not a
  default.
- The box filters, so dropped packets cost neither the transfer nor the decode.
- Unattached, positions are coalesced: the latest per spawn, at a lower rate. Position updates are probably the
  largest part of a busy zone's traffic (to be measured from a capture).

#### Catch-up log

What the box sends to build a copy from nothing: on display start, box start, after a gap, after a crash on either
side. One path for all of them.

- Two scopes: packets the server sends once per login and packets per zone, cleared on zone change because the next
  zone-in burst replaces them. Once per login: the world session's state packets listed under "The stream", and on
  the zone session the AA table (`OP_SendAATable`, asked for only while the client's table is empty).
- Timers come from live state, not the log. A logged `OP_Buff` or AA timer carries the time left when it was sent;
  replayed later, it would restart from that. A copy kept live applies each packet as it arrives, so its timers are
  right; a copy built from the log (display started after its boxes, a gap) would not be. So the box leaves the
  logged buff, AA and time-of-day packets out of the catch-up and makes fresh ones from its live state, as the
  previous work does for the AA table and time of day.
- Compacted as it grows: the latest position, HP and similar per spawn; a spawn's entries dropped when it despawns;
  presentation packets never logged.
- Unknown opcodes are kept for the whole login (the same table, with a scope column).
- Sent in a few large messages, then the live stream, numbered after it.

### Transport

The actors' mesh gives presence and reconnection: a crashed box's `.lock` is released and the display sees it gone
at once. Its sockets are PUB/SUB, which loses messages silently:

- before a subscription is established (slow joiner);
- past the high water mark (`kHighWater`, 10000 messages), which a catch-up burst or a display loading a zone can
  reach;
- across a reconnect: nothing is resent.

So the state stream carries:

- an epoch per box run (the presence file's uuid): a new epoch is a new copy, and messages of an old one are dropped;
- a sequence number per message: a gap marks the copy invalid and the display asks for a resync;
- a resync request, answered with the catch-up log.

A dedicated socket pair (DEALER/ROUTER) for the state stream, keeping the mesh for presence and commands, is the
alternative if sequence numbers over PUB/SUB prove awkward.

### The display's copies

- One observer `GameConnection` per box with no socket, fed through `handle_zone` (exposed to tests as
  `receive_zone_packet_for_test`).
- Decoded on worker threads.
- Unattached, a copy only applies packets: no per-frame work (`WorldState::smooth`, timers, grounding), no side
  effects (zone loads, sounds, commands; `GameConnection`'s app hooks stay empty), nothing sent.
- The attached copy is read by the UI and renderer every frame while a worker writes it: a lock per frame, or the
  worker applies its batch between frames.
- Memory per copy and the decode cost of every stream are to be measured. If keeping every copy live costs too much,
  keep the most recent N live and build the rest on attach.

### Attaching

1. The display tells the box it is attached; the box switches to forwarding everything.
2. On the box's thread, in one step: full forwarding on, the chat snapshot taken, the snapshot then the stream sent
   in order. A line is then neither lost nor shown twice.
3. The display loads the box's zone when it differs from the one shown.
4. What depends on assets runs once: `reground()`, height tables, the model lookup, smoothing.
5. The UI and cached HUD are pointed at the copy and every revision invalidated, or windows keep the previous
   character.

The chat snapshot is the box's last N lines per channel (chat, combat, and the other logs a window shows: death
report, conversation journal). The display keeps no history for unattached boxes. A spell or animation already
playing at the moment of attaching is not shown.

Both sides decode the same packets, so the attach handshake checks the build.

### Switching with /foreground

In a full client `/foreground` raises the game's window with the focus (MQ's command; docs/commands.md). Scripts use
it to call a box's window up, usually as a broadcast the player sends from the window they play (an E3 broadcast
command, a Lua script over actors). A box has no window, so there it asks the display to attach to it:

1. The box sends an attach request (with its epoch) to the display. It does not change what it forwards: that
   follows from the display's attach.
2. The display detaches from the current box (which goes back to the filtered stream), attaches to the requesting
   one as in "Attaching", and raises its own window with the focus, as `/foreground` would.
3. A request from the box already attached only raises the window.
4. Requests that arrive while an attach is in progress are not queued one by one: only the latest is kept and
   carried out when the current attach finishes. A broadcast that reaches several boxes ends on the last request to
   arrive, and costs at most one extra zone load.
5. A request from a box whose copy is not built yet (starting, resyncing after a gap or a crash) detaches the current
   box at once and attaches when the copy is ready; meanwhile the display shows that character as loading.
6. A request with an epoch the display does not know (an old run's) is dropped.
7. With no display running, `/foreground` in a box does nothing but say so once in its log.

The broadcast's path: the player types it on the display, which sends it as a command to the attached box; that box's
E3 or script sends it over its own channels; the target box receives `/foreground` and asks. The display's own
`/foreground` therefore reaches the attached box and becomes a request for the box already attached.

`${EverQuest.Foreground}` in a box answers whether the display is attached to it, so scripts that check it behave as
they do with a window that has the focus. The TLO already reads a callback (`Context::foreground`), which a box sets
to its attach state.

### Commands (display to box)

- The display sends intents: input, slash commands, UI actions. What the client decides itself (inventory, target,
  casting, trades, doors) goes as typed actions, never game packets: the box's bookkeeping for pending actions
  (inventory reconcile, cursor) would not know of them. Requests the server decides (AA, tasks, bazaar, guild,
  mercenaries, tradeskills) may go as packets through a deny list, as the previous work does ("Prior work").
- The box acts; its stream shows the result.
- Camera and mouse look stay in the display; only the heading goes to the box. Movement input travels with the
  lockstep step ("The box's loop").
- The display shows an action as pending (a dimmed target ring) until the stream confirms it.
- The UI's actions call `conn_` directly today; routing them to the box is the largest refactor in this design.
  Forwarding the server-decided requests as packets leaves only the client-decided ones to turn into typed actions.
- Two kinds of command. Gameplay commands go to the attached box only. Management commands (switch character, camp,
  quit) go to any box over the mesh, attached or not, as box windows take commands from their command files today.

### Character select and switching characters

When a box camps to character select its zone session ends. The display marks that box's copy invalid, as after a
crash, and shows the character select state the box reports in its status (`characterSelect`, as box sets do). When
the box enters a character, its zone-in burst builds a fresh copy by the same path as any zone change or resync.

Choosing the character is a management command, so no box has to be attached:

- One box: "camp and enter character X". The box camps, waits at character select and enters the world itself. A box
  set entry already names its character (`hs.LoginDo("boxEntrySet", i, "character", name)`; `""` stops at character
  select).
- Many boxes: in the box set's launch view (BoxLaunchWnd), set each entry's character and switch them all at once.
  Each box switches in parallel and reports through its status.
- Another box set: boxes whose accounts are in the new set switch character; the others are camped or started.

To browse a box's characters with the 3D preview, the display attaches to it at character select:

- While a box sits at character select, it forwards that screen's world packets (the character list,
  `OP_SendCharInfo`, and those that come with it). Once in the world it stops; they carry nothing a copy needs there.
- The display draws character select from them with its own assets (models, equipment, the preview).
- Picking a character sends "enter character X" to the box.

Character creation (name approval, its packets, the preview of choices) stays in the full client.

A box at the login screen has nothing to mirror. A box asked to quit ends its process; the launcher starts one when a
set needs it.

### The box's loop

A box tick is one pass of the box's main loop: read the network, run the game logic, step movement, run the plugins'
`OnPulse` and the scripts. Without drawing, a pass is short. The delay is the wait between passes: today a window
that draws nothing still runs its loop 30 times a second (docs/graphics.md, `display.background_fps` note 4;
`app/frame_pace.h`), sleeping to the next deadline (`platform::precise_sleep_until` in `ClientApp`'s loop) with its
UDP socket non-blocking. Input arriving from the display would wait half a tick on average, up to a whole one
(about 33 ms), before the box acts on it. The loopback round trip itself is tens of microseconds.

Not taken: shortening the sleep to `Sleep(0)`. It only yields; with nothing else to run the thread loops again, so
each box would hold a whole core doing nothing.

Taken:

- **Events, not a timer.** The loop blocks in one wait that ends on whichever comes first: a message from the
  display, a packet from the server on the UDP socket, or the next deadline the game logic, a plugin or the pulse
  rate sets. `zmq_poll` takes ZeroMQ sockets and native sockets (file descriptors on POSIX, `SOCKET`s on Windows)
  together, with a timeout for the deadline. The box reacts within microseconds and uses no CPU between events, and
  Windows' coarse timer (a `Sleep(1)` can last 15.6 ms) does not come into it. Unattached boxes use the same wait,
  their deadline the pulse rate as today.
- **Lockstep while attached.** The attached box does not step movement on its own clock. Each display frame sends its
  input and `dt`; the box steps movement with them at once and replies with the result; the display waits for the
  reply before drawing, with a short timeout. The frame shows the result of its own input, with no frame of lag and
  no prediction.
- **A stalled box never stalls the display.** Past the timeout the display draws the last state it has and goes on.

To check when it is built:

- Wake-up time under the scheduler: boxes may run under `nice` or Windows' background priority; the attached box may
  need normal priority while attached.
- Stalls: an E3 `OnPulse` that blocks the box's thread delays the reply. Movement stepping must run where E3 does not
  hold it, or the timeout will be hit often.

### Script and plugin windows

E3's windows, Lua ImGui scripts' windows and plugins' windows are built by code running in the box, which has no
window. For the character being played, losing them (E3's above all) is not acceptable.

- The box builds its windows' ImGui frame as today and sends the draw data (vertices, indices, draw commands, the
  textures they use) to the display while attached.
- The display draws them over its own UI and sends mouse and keyboard input for them back to the box.
- netImgui (MIT) does this and is a reference; anything ported from it is credited in THIRD_PARTY.md.
- Unattached boxes send nothing: their windows are only built when someone looks.

The cached HUD's rules (docs/dev-ui.md "UI Refresh Rate", "Kept windows") carry over:

- **The display's UI rate, not the box's step.** While attached the box steps movement on every display frame
  (lockstep), but builds its ImGui frame only when the display refreshes its UI (`ui.refresh_fps`, 30 by default).
  The display asks for a frame on each refresh, so the box needs no timer of its own and one setting covers local
  and remote windows.
- **No change, no frame.** When the box's draw callbacks have opted in to skipped refreshes (`request_ui_refresh`)
  and nothing changed, the box neither builds nor sends a frame, and the display keeps compositing the last remote
  draw data as it keeps a local window. HSMono opts in for E3: its registered windows are kept with their draw
  lists while nothing about them changes, and it asks for a repaint when the earliest kept drawing is due
  (`RequestKeptRefresh`, `plugins/hsmono/src/hsmono_imgui.cpp`).
- **Unchanged frames are not sent.** A callback that has not opted in (a script's `mq.imgui` window, an older
  plugin) still runs on each refresh; the box compares its draw data with the last frame sent and sends nothing when
  they match.
- **Input at once.** A click or key on a remote window goes to the box at once and repaints, as local input does;
  only routine refreshes wait for the rate.

The previous work builds a remote frame up to about 30 times a second while a viewer is attached and only coalesces
queued frames. How often E3's windows are kept in play (skipping is off by default, `ui.skip_unchanged_refreshes`)
decides how much this saves; to be measured.

### Doors in a box

A box loads no door models, so a walk passes through a closed door and `Navigator`'s door-in-the-way clicks do not
fire. The previous work has the same gap. The full client collides with doors (and lifts and platforms) through
`game::ObjectShape` (`game/object_collision.h`): each model's solid triangles in model space, queried through the
door's current transform, so nothing is rebuilt when a door moves. `WorldObjects` builds one per door model
(`door_hull`), from the model's mesh or an authored collision volume (`object_collision_hulls`).

The least a box needs:

- one `ObjectShape` per door model the zone uses: the collision records, bounds and radius only, built when the zone
  loads from the same object archives and then the mesh dropped (no textures, no materials past the solid or
  passable test);
- the doors themselves from the stream it already has: `OP_SpawnDoor` (model, position, heading, door angle, open
  type, state; `game::Door`) and `OP_MoveDoor` (opening and closing);
- the door's motion over time (swing or slide), from the shared game code (`game/doors.cpp`), so a door half open
  collides where it is.

`player_movement` and `Navigator` then query the doors as in the full client. The cost is one shape per door model
in the zone; it is to be measured, and could join the shared cache with the collision mesh.

### Server plugins: not supported

Box sets on a server whose plugin decodes the server's own packets (the NMS and Triune plugins, through
`ConnectionOptions::plugins`) run as full clients, not as boxes with a display. The plugin runs in the box and
decodes those packets there; the display's copy has no plugin to decode them, so the state they carry would be
missing from what the display shows. Running the plugin's extension once per copy in the display hits the plugin
ABI's one game per process (one `host` per DLL, callbacks with no session); having the box forward what the plugin
decoded needs a format for each plugin's state. Either is a change to the plugin ABI or to those plugins, left for
later.

### A box crash

1. The box's `.lock` is released; the display sees the peer gone.
2. The copy is dropped, or kept frozen and greyed as "last known" until the new one is built. It is never patched
   with the new session's packets.
3. The launcher relaunches the box (`BoxLauncher` relaunch); it logs in and zones in.
4. The new box has a new epoch; the display asks for a resync and builds a fresh copy from its catch-up log.

The crashed process's packets are not needed: the server's login and zone-in burst rebuilds the box's own state, and
the same packets rebuild the copy. Meanwhile the character shows "relogging" from its box status. If it was the
attached one, the display either stays in the zone on the frozen copy or shows a placeholder.

## Open

- The once-per-login list ("Catch-up log") comes from the client's world handlers and the previous work; a capture
  of a login should confirm that nothing else on the zone session is sent only once.
- Other timers a copy shows (skill and spell reuse, disciplines) may need the same treatment as buffs in a
  catch-up; to be checked against what the reuse timers are built from.
- Nothing is tested live in either design: a box set of boxes and a display against a server, attach and control,
  zoning, a long soak.
- Remote windows: the draw data's size per frame with E3's windows open, textures (fonts, icons) sent once and kept,
  and how input focus is shared between the display's UI and a box's windows.
- Character creation through a box: name approval and the creation packets would have to cross too.
- The string tables' storage (assumed like the spell table's).
- Measurements: what a headless box process holds today (`smaps`), the memory of one copy, the decode cost of 20
  streams, the share of position updates in a busy zone's traffic.

## Steps

Each step's state: not started, in progress or done.

1. Measure a box process as it runs today. Not started.
2. The box: no window, GPU or render assets; the event-driven loop; the stream from the tap and its own state; the
   filter table; the catch-up log; epochs, sequence numbers and resync. Not started.
3. The display: observer copies on worker threads, view only. Not started.
4. Attach: the zone load, the chat snapshot, the UI's switch, `/foreground`. Not started.
5. Commands: management commands (switch character, camp, quit) to any box; slash commands and keys; then lockstep
   movement, input and UI actions. Not started.
6. Remote script and plugin windows. Not started.
7. The display as launcher, the played character a box, character select drawn from a box. Not started.
8. Data shared between boxes: flat collision and spell table in the shared cache. After step 1's measurements. Not
   started.

## Prior work

Another contributor's mostly working version, in a repository of its own, may be available. It is a guide, not a
source: each piece is reviewed against this design and built here, from scratch if need be, with their approach
taken, changed or avoided on its merits. Record each piece reviewed here.

Reviewed: their design pages (the design reference, the operator guide, the drive plan and the crew review) and
their code: the `headless` branch of andude2/hailstone-client at 96aec9da. It shares this repository's first commit
(3fdabc8a) and last merged this repository's `main` at 8a335307 (2026-12-14); the headless work is about 24,000
added lines over that. The pieces worth taking are below; the rest (parking the played character, the frozen
control lease, the separate crew supervisor, drive files for discovery, their plugin ABI table) does not fit this
design. Nothing is merged or cherry-picked from their branch: a piece is ported by applying its diff to a new branch
(AGENTS.md).

| Piece | Their approach | Here |
|---|---|---|
| Box executable | `hailstone_headless`, its own target linking `hailstone_engine`; not a mode of `ClientApp`. What it needs from the app layer is a named seam | take: the box is its own executable |
| Zone and movement | the zone loaded as `game::CollisionMesh` only (but see below: the whole `assets::Zone` stays loaded); the client's own `PlayerMovement`, `Navigator` and `Character` sheet (rebuilt each frame), stepped by a fixed `core::StepClock`; server moves (summon, `#goto`) through `do_teleport_b` as zone lines | take; keep only the collision and the zone's regions, not the whole `assets::Zone` |
| Automation in the box | the same `Automation` behind an `AutomationEnv`: callbacks with no UI answer "unavailable" and log it once, never a false success; consent never answered headless; `${EverQuest.Server}` must be filled (empty, it broke per-server plugin folders) | take |
| ImGui context in the box | a CPU-only Dear ImGui context made before `Automation`, so plugins that keep the context from init stay valid; one-shot `OnUpdateImGui` wrapped in a frame when no viewer is attached | take |
| The display's copy | a mirror `GameConnection` fed through a mirror `Session` (`start_observe(zone_session, world_session)`; `ConnectionOptions::session_factory` makes sessions in tests), so `update()` and every handler run as with a server; nothing it would send reaches the server; every window and renderer works unchanged | take: the observer copy is built this way, not by calling `handle_zone` directly |
| Catch-up log | a journal per zone; each opcode `KeepAll`, `Latest` (keyed per spawn or slot) or `Drop`; buffs keep the last full list and the single-slot changes after it; a packet that fails to decode is kept; compacted at 8 MiB, refused past 64 MiB (a truncated log is an error, never applied in part); applying it suppresses sends and clears leftover casts, loot, trade and dialogs | take, as the catch-up log's rules |
| Once-per-login packets | `OP_SendAATable` arrives once per login; the snapshot drops the journal's AA and time-of-day packets and makes fresh ones from live state | take; settles part of "Which packets the server sends once per login" |
| The box's own state | position, heading, velocity, moving; target; stand state, vitals, auto attack and fire, running; extended targets and `AutoAddHaters`; the `OP_ClientUpdate` sequence counters; inventory revisions; open dialogs. Sent at 10 Hz (observe) or 20 Hz (control), and at once after an inventory change or an action | take, as the field list; the rate is replaced by the stream (sent as they change) |
| Zone generations | every message carries `zone_generation`; anything of an older one is dropped; viewer input pending at a zone change is cleared on both sides; the viewer never answers a zone-change request (a second answer reaches the server) | take |
| Commands | typed actions (47 kinds) for what the client decides (inventory, target, casting, trades, doors, slash commands), each checked against the zone generation; requests the server decides (AA, tasks, bazaar, guild, mercenaries, tradeskills) forwarded as packets through a deny list (login and zoning, position, client-decided state); unknown opcodes pass | take: replaces "never game packets" for server-decided requests, and shrinks the UI refactor |
| Remote windows | draw lists with caps; the font atlas in bands; spell icons sent as ids the display resolves against its own textures; raw SDL input with key-ups made on focus loss; up to 4 `NewFrame` passes so a fast click completes in one tick; a newer queued frame replaces the older; a layout file per character, loaded once the real viewport size is known | take, as the remote windows' design |
| Chat | the box keeps the chat server (UCS) connection; outgoing chat and `/1`..`/10` travel as commands | take |
| TLOs | `${Hailstone.Headless}`, `${Hailstone.ViewerConnected}` | take, beside `${EverQuest.Foreground}` |
| Launch | every saved password proven in the keyring before any box starts; `--exec` and `--exec-zone` lines at zone-in; a log per character | take, through `BoxLauncher` |
| Tests | snapshot round trip; a viewer never answers a zoning request; a viewer that closes before its snapshot does not block the next; input coalescing; codec bounds | take as test cases |

Details from their code, for porting:

- Files: the box's host and loop `src/app/headless_app.{h,cpp}`, `headless_main.cpp`; the box's side of the stream
  `src/app/drive_observe.{h,cpp}`; the display's side `src/app/drive_client.{h,cpp}`; the snapshot, actions and
  forward filter `src/net/drive_snapshot.{h,cpp}`; the seams in `src/net/game_connection.{h,cpp}`; UI-less window
  actions `src/app/window_notify_run.cpp`; remote ImGui `src/ui/remote_imgui.h`, `ImGuiLayer`'s `RemoteState` in
  `src/ui/imgui_layer.cpp` and `HeadlessImGui` in `headless_app.cpp`; the transport `src/platform/local_pipe.*`;
  tests `tests/headless_app_test.cpp`, `tests/drive_*_test.cpp`, `tests/zone_change_request_test.cpp`.
- `GameConnection` seams: `capture_snapshot()` (journal plus local state), `capture_local_state()` (the local half
  alone, for the periodic message), `apply_snapshot()` (leaves the connection `InZone`, sends nothing),
  `apply_local_state(local, skip_motion)`, `start_observe()`, `apply_drive_action(action, full_control)`;
  `ConnectionOptions::snapshot_journal` (off by default: a normal client does not keep the journal);
  `zone_generation()` reads `xtargets_.zone`, which goes up on every `OP_ZoneServerInfo`, same-zone instance hops
  included.
- The box's own state (`DriveSnapshot`'s local fields): character name; possessions as an `OP_CharInventory`;
  position, heading, velocity, moving; target; stand state, owner status, dead, auto attack, auto fire, running; HP,
  mana and endurance with their maximums; the `OP_ClientUpdate` / `OP_FloatListThing` sequence and entry counters (so
  the server does not drop later updates as stale); extended target slots (type, status, spawn, name; at most 64), the
  auto-add-haters flag and their zone. Sent every 100 ms (observe) or 50 ms (control) and at once after an inventory
  change or an action.
- Journal policy (`journal_policy`):
  - `Drop`: `SpecialMesg`, `FormattedMessage`, `SimpleMessage`, `ChannelMessage`, `Emote`, `Action`, `Damage`,
    `Animation`, `SomeItemPacketMaybe`, `BeginCast`, `InterruptCast`, `SpellEffect`, `ColoredText`, `Sound`,
    `CashReward`, `Consider`, `RandomReply`, `WhoAllResponse`, `LootRequest`, `LootItem`, `LootComplete`,
    `MoneyOnCorpse`, `ShopRequest`, `ShopEnd`, `ShopEndConfirm`, `ShopPlayerBuy`, `ShopPlayerSell`, `ShopDelItem`,
    `TradeRequest`, `TradeRequestAck`, `TradeAcceptClick`, `TradeCoins`, `TradeBusy`, `CancelTrade`, `FinishTrade`,
    `FinishWindow`, `FinishWindow2`, `RezzRequest`, `Translocate`, `SharedTaskInvite`, `ItemLinkResponse`,
    `ItemVerifyReply`, `RequestClientZoneChange`, `ZoneChange`; and `OP_ItemPacket`s of the view-link, merchant,
    trade-view, loot and parcel types.
  - `Latest`, keyed per spawn: `ClientUpdate`, `NPCMoveUpdate`, `HPUpdate`, `Death`; per spawn and type:
    `SpawnAppearance`; per entity and slot: `Buff`; per slot: a single-slot `XTargetResponse` (a multi-slot one is
    kept whole); one per connection: `ManaChange`, `Stamina`, `TimeOfDay`, `Weather`, `ExpUpdate`, `AAExpUpdate`,
    `RespondAA`, `LevelAppearance`, `PlayerProfile`, `CharInventory`, `TargetCommand`, `TargetHoTT`, `PetHoTT`.
  - `BuffCreate`, `TargetBuffs`, `PetBuffWindow`: the latest full list per opcode and entity, then the single-slot
    changes after it.
  - Everything else, and anything that fails to decode: `KeepAll`.

  The same lists are a starting point for this design's forwarding table: `Drop` is close to "presentation only",
  though some of it (loot, shop, trade) is interaction state the attached display needs.
- Forward deny list (`drive_forward_allowed`, enforced on both sides; an unknown opcode passes). World session:
  `SendLoginInfo`, `EnterWorld`, `PostEnterWorld`, `WorldClientReady`, `WorldLogout`. Zone session, 35 (their design
  page says 33): `ZoneEntry`, `ReqClientSpawn`, `ClientReady`, `ZoneChange`, `Camp`, `Logout`, `DeleteSpawn`,
  `ClientUpdate`, `FloatListThing`, `MoveItem`, `MoveCoin`, `DeleteItem`, `AugmentItem`, `ItemVerifyRequest`,
  `TargetMouse`, `TargetCommand`, `AutoAttack`, `AutoAttack2`, `AutoFire`, `CastSpell`, `ChannelMessage`,
  `SpawnAppearance`, `LootRequest`, `LootItem`, `EndLootRequest`, `TradeRequest`, `TradeRequestAck`, `TradeBusy`,
  `TradeAcceptClick`, `CancelTrade`, `ShopRequest`, `ShopPlayerBuy`, `ShopPlayerSell`, `ShopEnd`, `Dye`.
- Typed actions (`DriveActionKind`, 47): inventory click, augment click and menu, answer, quantity and its cancel,
  command, target, auto attack, auto fire, stand state, sit toggle, right-click item, destroy cursor, move coin, cast
  gem, click door, click object, right-click player, give to, loot item, end loot, open and close merchant, merchant
  buy and sell, open, close and auto bank, trade accept, cancel and drop cursor, potion belt use, auto-add haters,
  hail, loot, loot all, auto inventory, drop on doll, AA train, train button, activate and set percent, destroy held,
  abandon task, send parcel money, dye armor. Each carries the zone generation, and in interact mode the inventory
  revision and dialog id it was taken against.
- Remote ImGui limits: 64 draw lists, 262,144 vertices, 524,288 indices, 8,192 commands a frame; textures up to
  4096x4096 and 6 MiB, sent in bands of at most 4 MiB; input coalesced to 64 mouse, 128 key and 128 text events,
  `dt` capped at 0.25 s; frames at up to about 30 a second, or at once on input. Spell icons go as texture ids
  `0x80000000 | sheet` (sheets 1..7) that the display resolves against its own textures.
- Other bounds: messages at most 8 MiB; the box's outgoing queue 32 MiB (overflow drops the viewer, never a packet);
  snapshots in 1 MiB chunks; commands 2,048 bytes, chat lines 4,096.
- Their SDK additions (their header says ABI 9; their design page says 10), each to be reviewed as its own addition
  here: `get_loot_data_bulk`, `loot_corpse`, `loot_item`, `loot_item_modifiers`, `loot_all`, `end_loot`,
  `can_loot_corpse`, `answer_confirmation`, `answer_loot_confirmation`, `free_inventory_slots`, `zone_long_name`,
  `inventory_rows`, `task_rows`, `spell_icon`. Mostly loot, inventory and task access that a full client's plugins
  could use too.
- Their box keeps the whole `assets::Zone` (terrain and object meshes, draw meshes, lights, placements) after
  building the collision, only to read `zone->regions` for zone lines and the in-world check. Keeping only the
  regions and the collision would drop the rest from every box.

## Appendix: designs not taken

Kept for the reasons they were set aside.

### Several sessions in one process

Each extra character as a session inside the display's process, sharing assets. Not taken:

- `ClientApp` mixes per-character state (`login_`, `conn_`, `zone_`, game state) with the window, GPU, UI and audio
  in about 500 members; a `Session` would have to be split out first.
- The plugin ABI is one game per process, as MQ's: one `host` global per DLL (`HAILSTONE_HOST_GLOBAL`) and callbacks
  with no session (`void OnPulse(void)`). Loading a library twice returns the same module. The NMS and Triune
  plugins would have to become session-aware before their servers' boxes could join.
- HSMono: Mono starts once per process (`mono_jit_init_version`); scripts are keyed by name (`monoAppDomains`), so
  two characters' `e3` collide. Every E3 would share one GC heap, and a stop-the-world collection pauses the
  visible client's thread whenever it is inside Mono.
- SQLite is fine per process, but its hard heap limit is process-wide (`push_lsqlite3_module`), and a second copy of
  SQLite in the process (a plugin's, a C# library's) opening the same file breaks POSIX locks.
- No crash isolation: one plugin fault, Mono abort or deadlock ends every character, including the one being played.

### Mapping a box's state

The display reading a box's state through shared memory. `game::WorldState` is heap objects (an
`unordered_map<uint32_t, Spawn>`, strings, a `shared_ptr`, `std::function` callbacks): its pointers mean nothing in
another process, and AGENTS.md forbids casting a struct onto a buffer outside the plugin bulk reads. A hand-written
snapshot (`ByteWriter` into a triple buffer) would work mechanically, but every field the UI reads (inventory, buffs,
gems, group, timers, the `hs.*` API) needs a serializer kept in step by hand; a missed field is a silently wrong view.
