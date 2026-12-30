# Headless boxes

A box set's characters run as headless processes that load no render assets, and one display client keeps a
read-only copy of the game state of the box it is attached to, and of the one it was attached to last, built from
those boxes' packets. Of every other box it has only the box's own state (vitals, position, target). The display
can attach to any box: it builds that box's copy from the box's catch-up if it has none, loads its zone if needed,
draws from the copy and sends the box commands. The box stays the record of source.
In the end every character is a box, the one being played too, and the display has no connection or game state of
its own (step 7). Until then the display is a box set's launcher window, which plays no character itself.

A mostly working version by another contributor may exist; see "Prior work".

## Today

- A box set (docs/layout.md, `core/box_sets.h`, `app/box_launcher.h`) starts a full client per character, or, for an
  entry flagged `box`, a headless box (`hailstone_box`): no window, GPU or render assets, only the zone's collision
  and regions, and the plugins, HSMono and scripts (step 1). Releases do not install `hailstone_box` yet.
- Boxes report to the launching window through status files (`core/box_status.h`) and take commands from command
  files. A box's status also says where its stream link listens (step 2d).
- Each box streams to the display over a link of its own (ZeroMQ PUB/SUB over loopback, "Transport"): its own state
  always, and, when the display asks, its catch-up and the filtered stream from which the display keeps a copy (steps
  2a-2e). The launching window is the display while one of its set's boxes runs; nothing draws a copy yet (step 3).
- Clients on one machine also talk through the actors' mesh (`net/actor_mesh.h`), for scripts, and share immutable
  asset bytes through the shared cache (docs/research/shared-asset-memory.md).
- The UI state E3 needs works without drawing: a box makes UiApi over its own UiHost with no Lua UI or renderer
  (step 1a-4).

## Design taken

Status: steps 1 and 2 are built (the box, and the display's copy kept on request); step 3 (attach) is next. "Steps"
below gives the order of the work, and each step's state is noted there as it moves.

In short:

- Each box is its own process and the record of source: it holds the connection and the game state, and runs the
  plugins, HSMono and scripts. It loads collision, the navmesh and game data, nothing to draw.
- An unattached box sends the display only its own state (vitals, position, target), as it changes.
- Attaching builds the display's read-only copy of that box: the box sends its catch-up log, then streams its packets
  and the state it sets itself. The display decodes them with its own decoders, off the frame's thread.
- The copy of the box last attached stays live after a detach (the filtered stream: presentation-only packets left
  out, positions coalesced), so switching back costs no catch-up. Every other box's copy is dropped.
- Attaching to a box (from the display, or by `/foreground` in the box) loads its zone if needed, shows the box's
  recent chat lines and then its new ones, and draws from its copy. The display then sends that box commands (step 4),
  never game packets.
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
| Game state | authoritative | none of its own; a read-only copy of the attached box and the one last attached |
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
| Spell table (`game::SpellTable`) | `unordered_map<uint32_t, SpellData>`; `SpellData` holds eight `std::string`s and its numeric columns; indexes by name (`unordered_map<std::string, std::vector<uint32_t>>`), by group and by CRC. Lazarus's `spells_us.txt`: 28 MB, 41,410 spells | fixed-size numeric columns, strings as offsets into one pool, an id index and sorted name and group indexes; keyed by the source file's hash. `SpellTable::get` hands out `const SpellData*` whose strings are read across the client: their text fields become views into the pool, or the flat form is read through accessors | fully, by every box whatever its zone |
| String tables (eqstr, dbstr; `game::EqStrings`) | two `unordered_map`s of `std::string` (Lazarus: dbstr 6.3 MB, eqstr 0.4 MB) | as the spell table's strings | fully |
| SkillCaps, BaseData (`GameTables`); race heights, property sets | heap tables, parsed (SkillCaps 0.85 MB of text) | not checked | likely, once flat |

- Collision: the queries keep their behaviour; only the storage under them changes. It is already the next candidate
  in docs/research/shared-asset-memory.md.
- Navmesh: not shared for now. The build is already shared through the cache file, and the mesh files are small,
  so each box keeping its own copy of the tiles costs little. Mapping it would also be awkward: Detour writes into
  its tile data (`poly->firstLink`, the links array) and `NavMesh::mark_areas` writes area ids, so only a
  copy-on-write mapping would do, sharing part of it.
- Spell and string tables: the blob is derived from the player's game folder, so it lives in the cache under
  Hailstone's own folder like the rest. Nothing is written to the game folder or committed.

Order: measure a box first (step 1a) to see which of these is large per process; then collision and the spell table,
which share fully once flat.

Measured in 2f: a `GameConnection`'s game files (the last four rows together) keep about 62 MB resident with
Project Lazarus's folder, and ask for 129 MB while parsing, in every box's process. Within one process they are
shared already (`net::GameFiles`, step 2e/2f: the display's own connection and its copies); across processes they
need the flat form. Not yet measured: the share of each table (the spell table is likely most of it).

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

### A window that plays shows a box (step 7)

Discussed 2026-12-20. Playing in a window stays the ordinary way, and a box must feel first class: attaching to one
looks as if you tabbed to its window. A window that plays its own character should show a box and come back to its
own character without logging out. The own character is paused for the screen (nothing of it drawn) but keeps
running: its connection, timers, scripts and plugins, `/follow` and `/nav`. This is not "Several sessions in one
process" (Appendix): the window's character is still the process's one game with plugins; a box shown has none
(they run in the box's process).

How display mode works today. There is no display object: a window showing a box is the same `ClientApp` with its
one `conn_` swapped for the box copy's `GameConnection` (`ClientApp::show_box`, `update_box_shown`:
`conn_ = shown`), which every renderer, the zone's load and the Lua UI read as they read a server's. Hiding it lets
go of the connection (`let_go_of_box_connection`) and of the character (`leave_character`), back to the login screen.
Display mode is about 40 `showing_box()` branches in the window's code and about 60 `box_*` members. A window that
plays its own character refuses to show a box (`cannot_show_box`).

The split proposed: by session, not by display. The window keeps what draws and what the process owns; the
character's state moves to a session the window shows, of which there are two kinds:

```
ClientApp (the window)      renderer, zone shown, camera, UI, audio, login and launcher
   shows one session:
     LocalSession           a server connection; the body stepped here; plugins; hot buttons; chat
     BoxViewSession         the box copy's connection; input sent to the box; the body followed
```

Normal play is the window and a LocalSession; display mode the window and a BoxViewSession; step 7 parks the
LocalSession (ticking, not drawn) while the window shows a BoxViewSession, and swaps it back.

`ClientApp`'s state (2026-12-20: about 20,000 lines in 26 files, about 600 member declarations, references into
`PlayerStep` among them), sorted:

| Group | Members (the main ones) | Goes to |
|---|---|---|
| Process | `opts_`, `config_`, `game_`, `window_`, `vk_`, `workers_`, `login_`, `servers_`, the login, server, character select and creation views, `addons_*`, `updater_`, `tools_`, crash and bug reports, `pictures_`, `browser_`, `web_service_` | window |
| Box set and launcher | `box_launcher_`, `box_clients_`, `box_launch_*`, `box_pick_*`, `box_self_*`, `box_child_*` (this window as a member of a set) | window |
| Renderer and the zone shown | `zone_`, `zone_renderer_`, sky, `spawn_renderer_`, `actor_renderer_`, world geometry and decals, particles, fire, flora, weather renderer, shadows, cover and water maps, nameplates (`plate_*`), chat bubbles, target ring, `world_epoch_` | window |
| Camera and view | `cameras_`, `camera_`, `iso_*`, `pick_camera_`, `view_area_`, `viewport_`, `mouse_look_`, the display options (`lighting_mode_`, `grass_`, `ring_*` and the like), pre-game screens | window |
| UI | `ui_` (ImGui), `lua_ui_`, `ui_api_`, `ui_host_`, `ui_textures_`, packs, HUD caching (`hud_*`), `perf_ui_` | window (`ui_host_` pointed at the shown session, as now) |
| Audio | `audio_`, `sound_events_`, music flags | window |
| The character | `conn_`; `player_step_` (body, movement, `/follow`, vehicles, door riders, NPC bodies) and the references into it (`feet_`, `movement_`, `yaw_` ...); `nav_`, `guide_`; `target_manager_`, `frame_target_`; `actions_ui_` (key map, hot buttons, timers); `stats_ui_` (the character sheet); spell, item, group, social, progress and market window state; `recent_spells_`; `mount_answers_`; `drop_confirm_`; `zone_settle_`, `link_death_since_`; the character's files and UI settings (`ui_character_dir_`, `layout_for_`, `files_profile_`); `server_links_`, `forced_keys_` | LocalSession; a BoxViewSession has a view of each (read-only actions, the copy's state) |
| Plugins | `automation_` | LocalSession (one per process) |
| Display mode | the `box_*` members of the shown box: `box_copies_`, `box_shown_*`, `box_remote_draw_`, `box_input_`, `box_options_feed_`, `box_drive_*`, `box_motion_*`, `box_local_chat_`, `box_frame_cost_` | BoxViewSession |
| Both sides | `collision_`, `world_objects_`, `animated_objects_`, `zone_ladders_` (the camera and picking of the zone shown; the body's movement and door clicks); `game_view_` (`InGameView`: chat history beside view state); `weather_`, `sky_clock_`, `missiles_` (from the connection, drawn by the window) | split: the zone shown's in the window, a parked session's own headless copy (as `BoxBody`'s); `game_view_`'s chat to the session |

What helps:

- `BoxBody` (app/box_app.h) is most of a parked LocalSession already: `PlayerStep`, `ActionsUi`, `StatsUi`, a
  `Navigator`, the zone's collision, regions and door objects, stepped without a renderer, as the box's executable
  runs it.
- `PlayerStep` is already out of `ClientApp`; the members that look like the body's are references into it.
- The window classes take the connection per call (`SpellUi::draw(conn)`, `ItemUi`, `GroupUi`, `SocialUi`,
  `StatsUi::update(conn)`): they keep window state and caches, not the connection. `SpellUi` and `ItemUi` hold GPU
  icon caches (window) beside window state (the book's page, open bags: session).

What is hard:

- `collision_` and `world_objects_` serve the zone shown and the body. A parked character in another zone needs its
  own, headless (`BoxBody`'s).
- Chat: `game_view_` holds the chat history with view state; a parked character's chat has to keep collecting
  (today hiding a box clears the lines).
- Plugins keep pulsing against the parked character, their ImGui windows run hidden (as a box's with no display) and
  come back with it.
- Coming back to a character in another zone than the box shown loads its zone's visuals again (seconds); the same
  zone keeps them (`reuse_zone_for_box` today).
- The connection's hooks the window sets (`set_line_of_sight`, `set_door_riders`, `set_teleport_handler` and the
  rest, cleared by `let_go_of_box_connection`) are the session's: set by whichever steps the body.

Steps, each usable on its own:

1. `BoxViewSession`: the `box_*` members and the `showing_box()` branches move out of `ClientApp`. No change in
   behaviour; display mode in one place, and a first look at where the session's edge falls.
2. `LocalSession`: the character's state out of `ClientApp`, the mixed classes split (window caches from the
   character's state). The large step.
3. Parking: a LocalSession not shown keeps ticking (its connection, its body through `BoxBody`'s code, plugins with
   their windows hidden) while the window shows a BoxViewSession.
4. Coming back: the window shows the LocalSession again (its zone's visuals loaded again when the zones differ).

### The stream (box to display)

The display builds each copy with the decoders it already has, so no state format is invented.

What a box sends depends on what the display asked of it:

| Display's request | The box sends |
|---|---|
| none (the default) | its own state message only |
| a kept copy (the box last attached) | the filtered stream: what the table below forwards unattached, positions coalesced |
| attached | everything forwarded attached |

A copy starts with a resync: the catch-up log, then the live stream. The stream's content:

- Inbound zone packets, from `ConnectionOptions::zone_packet_tap` (called with every zone packet before it is
  handled; used for captures today).
- State the box sets itself and the server does not echo, as messages of their own: the box's own state (the
  previous work's fields, "Prior work"; `net::box::OwnState`) and its possessions (items and coin), sent as they
  change. The nav path is not sent yet: the display needs it only to draw it (step 3 or later).
- The world session's state packets, which the server sends once at login: `OP_GuildsList`, `OP_ExpansionInfo`,
  `OP_LogServer`, `OP_MOTD`, `OP_SendMembership`, `OP_SendMembershipDetails`, `OP_SetChatServer2`, and Hailstone's
  server handshake (the server's rules). Not the login or world authentication exchange, nor character select. One
  machine, one user, so leaving those out is for a simpler stream, not for protection.

#### What is forwarded

Classified per opcode by what the packet does, not by its kind (a chat or combat packet can carry state):

"Unattached" here is a kept copy's stream; a box with no copy sends no packets at all.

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
  largest part of a busy zone's traffic; coalescing is cheap, so it is built without measuring that first.

#### Catch-up log

What the box sends to build a copy from nothing: on every attach to a box without a kept copy, after a gap, after a
crash on either side. One path for all of them. Since attaching depends on it, the box keeps its log from its first
zone-in, whether a display is listening or not, and a copy built from it must match one kept live: whatever the log
cannot replay faithfully is made from live state.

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

The stream has a link of its own (`net/box_link.h`, step 2d): ZeroMQ PUB/SUB over loopback
(`platform/zmq_pubsub.h`), apart from the actors' mesh, which scripts may turn off and whose post office reads
envelopes, not box messages. Presence is the box files the box sets already keep (`core/box_status.h`,
`cache/box/<server>/`): a box holds `<account>.lock` while it runs and writes its stream port and epoch in its
`<account>.status`; the display holds `display.lock` and writes its port in `display.stream`. A crashed process's
lock is let go at once, so either end sees the other gone at its next read. Each end binds a publisher on a free
port, and its subscriber connects to the other's:

- a box publishes its messages on the topic `s`, which only the display reads; the display tells the boxes apart
  by the epoch in each message's header, and drops one from a box it has not added;
- the display publishes to a box on `b<epoch>`, the one topic that box subscribes to.

The sockets run on a thread of their own at each end (`LinkSocket`), which wakes the box's loop when a message comes.
A box reads `display.stream` with its commands, every half second; a display gone or replaced makes its watch none.

PUB/SUB loses messages silently:

- before a subscription is established (slow joiner);
- past the high water mark, which a catch-up burst or a display loading a zone can reach;
- across a reconnect: nothing is resent.

So the state stream carries:

- an epoch per box run (16 random bytes, in its status file): a new epoch is a new copy, and messages of an old one
  are dropped;
- a sequence number per message: a gap marks the copy invalid and the display asks for a resync;
- a resync request, answered with the catch-up log.

The display also sends each box's watch again every second (`DisplayLink::kWatchRepeat`), and the box answers every
watch with its own state: a lost watch is mended, and a display that has just come hears each box at once.

A dedicated socket pair (DEALER/ROUTER) is the alternative if sequence numbers over PUB/SUB prove awkward. The first
version is PUB/SUB with sequence numbers.

### Messages

Every message, in both directions, is written with `ByteWriter` and read with `ByteReader` (`core/byte_io.h`), never
a struct cast; each decoder joins the fuzz lists. A decoder rejects a message that is truncated or past its limits,
and the display treats a rejected stream message as a gap.

The header, in every message:

| Field | Size | Note |
|---|---|---|
| format version | u16 | a message of another version is refused; attaching also checks the build (step 3) |
| kind | u16 | below |
| epoch | 16 bytes | the box run's, random, in its status file |
| sequence | u64 | per box and epoch; stream messages only, commands have their own |
| zone generation | u32 | as `xtargets_.zone`; anything of an older one is dropped (Prior work) |

Box to display:

- **Packets**: a batch of one box tick's forwarded packets: per packet the session (world or zone), the opcode as
  received, the body's length and the body. One message per tick, not per packet, keeps a busy zone well under the
  link's high water mark.
- **Own state**: the box's own state ("Prior work"), the whole record each time it changes. It is small, so a lost
  one is mended by the next. Since 4c it also holds the cast in progress (spell, gem, target, bar length, its end)
  and the gems' and the recovery's timers, which the client sets itself when it casts and no packet carries. Times go
  as what is left of each, so the two processes' clocks need not agree; the copy's cast bar and gems show them.
- **Own possessions**: the box's items (as an `OP_CharInventory`) and its carried, cursor and bank coins, the whole
  record each time they change, while the display keeps a copy. The box moves its items and coin itself, so the
  stream's packets do not carry those changes.
- **Catch-up begin, part, end**: the catch-up log in parts of at most 1 MiB. The end carries the sequence the live
  stream goes on from.
- **Chat lines** (3c, `Kind::ChatLines`): the box's chat lines while attached, numbered by the box, in the stream's
  order with its packets; on attach (and after a catch-up while attached) its ring of recent lines first
  ("Attaching").
- **Attach request** (step 3): the box asks the display to attach to it (`/foreground`).
- **Frame reply** (step 4): the result of a lockstep frame while attached.
- **Remote window frame** (step 5): ImGui draw data, and textures in bands (Prior work's limits).

Display to box: resync (epoch and the last good sequence), watch (none, a kept copy, attached: what the stream
carries; attach and detach are watches), lockstep frame (input and `dt`), gameplay command, management command,
remote window input. Each carries the zone generation it was made in.

Limits, from the previous work until measured: a message at most 8 MiB, a command 2,048 bytes, a chat line 4,096.

### Starting a box

The box executable (`hailstone_box`, `app/box_app.h`) takes the arguments a box window takes today: `--server`,
`--account` (the password from the system keyring), `--character`, `--world`, `--no-enter`, `--box-child`,
`--game-dir` and `--classic-dir`; it takes `--minimized` and `--background-fps` and ignores them. On Windows, Release
builds link against the Windows subsystem so boxes open no console window by default; pass `--console` (or enable
**Show a console window for each headless box** in the Box Set UI, saved as `show_console`) to open one with
`platform::open_own_console()`, while `--help` and argument errors attach to the parent terminal with
`platform::attach_parent_console()`. Its loop's rate is
`box.fps` in hailstone.ini (144 unset, at least 30). Without
`--game-dir` or `EQ_GAME_DIR` it reads the asset folder the client saved, as the viewers do. It writes the same
status files and reads the same command files, so `BoxLauncher` starts boxes unchanged except for which executable it
runs. The world and character it picks are the window's for a box login, from the same functions
(`app/login_launch.h`: `auto_play_world`, `box_login_character`). Where a window would ask the player, a box answers
for itself: a character still in the world (the kick question) is removed, since the box was started to play that
account, and a character not on the account stays at character select with the reason in its status. Each status
change is logged too, so the box's console shows what the launcher's panel shows. `quit` in the world is an /exit
(step 4b's note); anywhere else it ends at once.

The console shows more than the status (asked for 2026-12-19): its title names the character ("Gennro - Hailstone
box"; the account until one is in the world), and the chat lines worth a glance are printed there too (the console
alone, `log::console_line`: other players' words never go in the log files), one a line with their kind first (`[tell] Fippy tells you, 'hi'`, an item link as its name): the kinds `box.console_chat` in
hailstone.ini names (`app/box_console.h`; unset, tells, group, raid, guild, shouts and system lines such as the camp's
countdown; `none` for none). The plugins' and scripts' own output is left out unless the list has `scripts`. Found live on Windows: the console stayed black, status
lines too, because the launcher starts every program with its output sent to NUL (`platform/child_processes.cpp`, so
a window started from Explorer can start others); the box now sends its output to its own console window when it has
one and its output goes nowhere (`platform::use_own_console_for_output`).

The console's last three rows are status lines (asked for 2026-12-21, `app/box_console_stats.h`), refreshed once a
second while the log and the chat scroll above them, labelled and coloured (a round trip green, yellow or red, a
resend or a resync this second red, a slow pass yellow or red) for a 120-column console:

- **display connection**: the stream link's messages and KB per second out (to the display, with the remote
  windows' share) and in (from it);
- **eq/zone connection**: the zone session's datagrams and KB per second out and in, its round trip and resends
  (`net::SessionStats`);
- **box**: whether the display shows it and its windows' frames per second, the resyncs sent (catch-ups: each a sign
  of lost messages), and its pass time, average and worst.

VT sequences keep them there (`log::console_status`: the scrolling region is every row above them; colour codes
kept, other control characters left out), with VT switched on for the box's console on Windows
(`platform::console_size`: through a handle of its own, as the box's stdout is a write-only one when the launcher
started it). Seen live: about 2 KB a UI frame, 300 KB/s at 144 frames a second. `box.console_stats = false` in hailstone.ini turns it off; a box whose
output is not a console (a file, a pipe) has none.

Management commands move to the stream's link in step 4. A box set's entry says whether it starts as a box or a window, so the
two can be mixed while this is built. As in the previous work, every password is checked in the keyring before any
box starts.

### The display's copies

Built on attach, not kept for every box (decided 2026-12-18). A copy is a whole `GameConnection` and `WorldState`:
spawns, the parsed inventory and bank, the AA table, group, tasks and timers. Measured in 2f: under a megabyte and a
few milliseconds for a 300-spawn zone, once the game files are shared (they are, within the display: `GameFiles`).
Every box's live stream would still cost the display a decode it rarely shows; building on attach costs nothing for
an unattached box, and reuses the catch-up and resync path of step 1e.

- An observer `GameConnection` with no socket: `start_observe` gives it mirror sessions (`net/mirror_session.h`) fed
  from the stream (Prior work), so `update()` and every handler run as with a server. Whatever it would send is
  dropped; it saves no files (`own_files()` is empty) and starts no connection.
- The copy learns of a zone change from the messages' zone generation (the box's hand-off is `local`, not
  forwarded) and resets as the hand-off would; the next zone-in burst completes it.
- The box's own state message is applied over the copy: the box's position, target and stand state are its own, not
  the server's.
- The catch-up is decoded off the frame's thread; the copy is shown once it is valid. Meanwhile the display shows the
  character as loading.
- The attached copy is read by the UI and renderer every frame: the frame owns it while attached and applies its
  stream itself (step 3, "Attaching").
- A kept copy (the box last attached) is not drawn: it applies its stream, bumps no UI revision and does no
  per-frame work that only drawing needs (`WorldState::smooth`, grounding).
- The display keeps the own state message of every box: enough for a box list with vitals, zone and target.
- Built in 2e as `app/box_copies.h`: `BoxCopy` and the display's set `BoxCopies`, on a worker thread of their own.
- Measured (2f): a copy builds from a 300-spawn zone's catch-up in about 2 ms and holds under a megabyte beside the
  shared game files; the box's log for it is 119 KB. One kept copy is enough.

### Attaching

Step 3. Attaching is view only: the display draws a box's copy as if it were its own game, and its input acts on
nothing until step 4 routes commands to the box. Proposed, to agree before it is built, are the four choices marked
"(proposed)".

**Which window is the display (proposed).** A box set's launcher window (`BoxSet::launcher`: it plays no character
and stays at the login screen while its set runs). A window that plays a character of its own would hold two game
states at once, its own and the copy, and every system that reads `conn_` would have to choose between them; step 7
removes that case by making the played character a box too. Until then a window in the world does not attach.

Such a window (a normal login, `ClientApp::plays_own_character`) does not hold the display lock either, so that
another window, a display login, can take it and show the boxes.

**Running boxes are a shared view** (`app/box_view.h`, decided 2026-12-22). Every window sees a set's windows the same
way, whichever window started them: its own launch's first (`BoxLauncher`: what it started, its start queue and its
crash restarts, the only things that need the processes' handles), then the set's other accounts that run, found by
their status files and locks (`box_view_rows`). The set is the window's launch's, else its Box Set window's in the
world, else the login screen's (`ClientApp::box_view_set`); its accounts' status files are read every few seconds.
Listing, attaching, camping, entering the world and closing need nothing more than that: the status says the state,
the lock that it runs, and the stream link or the command file (`BoxLogin::launcher_command`: `quit`, `camp`,
`enter <character>`) takes the commands. A window that did not start a box lists it only while it runs, and cannot
start it again after a crash (its process is not its own). The launch panel, the Box Set window's Logged in
characters, `/hsbox`, the display's boxes and the attachable list all read the view. A normal login's Attach is
greyed out.

**Who owns the attached copy (proposed): the frame.** The copy is built and kept on the `BoxCopies` worker (2e). On
attach, once it is valid, the worker hands it to the frame, which then applies that box's stream itself, between frames,
as it applies its own connection's packets today; on detach it goes back to the worker as the kept copy. No lock is held
per frame, and nothing the renderer or UI reads changes under it. The cost is small: in 2f a copy took about 1.4 us per
forwarded packet, 35 KB/s attached, so a busy zone's stream is some tens of microseconds a frame. The catch-up (about 2
ms for 300 spawns) stays on the worker; a resync after a gap while attached (a lost message on loopback, rare) is
applied on the frame: the frame's copy asks for it and builds its connection again from the catch-up
(`BoxCopies::Update::rebuilt`), which the window then puts in `conn_` again. The alternatives were a lock the frame and
the worker share (every reader of the world would run under it) or the worker applying batches only between frames (the
frame waits on the worker).

**How the window shows it: `conn_` becomes the copy.** The window reads its connection through `conn_` in about 1,050
places in 24 files; rather than change them, `conn_` is shared (`std::shared_ptr`, 3d-1) and holds the attached copy's
`GameConnection` (`BoxCopies::shown`) while attached, the frame's `BoxCopy` feeding it through its mirror sessions. The
window lets go of it before detaching; a copy it still holds then is dropped rather than given back (the worker would
change it under the window's reads) and the kept copy is built again. Then:

- the zone loads through the usual path, as after a login: on the hand-over from the copy's own zone (the catch-up was
  applied on the worker, not drawn, which let its zone to load go), and on a zone change in the box (a new zone
  generation, applied drawn) from `take_zone_to_load`;
- the server's asset overlay is the set's server's (`set_overlay_links`), as a login sets it;
- the copy's presentation is on (`set_presentation(true)`) and it is not muted, so sounds, effects and the HUD's
  revisions work as for a window's own connection; every revision is bumped on the switch, so no cached window keeps
  the last character;
- what depends on assets runs once, as after a zone load: `reground()`, the height tables, the model lookup,
  smoothing;
- the character's sheet (`StatsUi`) and the UiHost are built again from the copy (`stats_ui_->forget()`, as a login
  does);
- the window's own body is not stepped and sends nothing: the player's position, heading and stand state are the
  box's own state; the camera follows the copy's player;
- the paths that end a login (a camp, a lost link, a kick) detach instead of tearing `conn_` down.

The display never writes a box character's game files (the box owns its chat log, hot buttons, socials, bank and sell
lists: the copy's `own_files()` is empty already). The UI's layout files are the display's and stay the display's.

**Chat (proposed): the box's lines, not the copy's.** The copy would make chat from the packets it decodes, but much of
what a player reads is written in the box and never travels as a packet: its scripts' and plugins' echoes, E3's
messages, the replies to its commands. So the box sends its own chat lines (the `ChatEvent`s it drains each pass
today and drops), and the copy's own lines are dropped:

1. The box keeps its last lines of each kind (`ChatEvent::Kind`: say, tell, combat, ...) in a ring, 100 a kind,
   whether a display listens or not. Each line is numbered as the box makes it.
2. On the pass it switches to attached: the ring, then every new line in the stream after that pass's packets. After a
   catch-up while attached (a resync) the ring goes again. The ring's lines carry no bubble speech.
3. The display gives each line to its chat windows once, by its number (`BoxCopies::take_chat`), as the window's own
   connection's lines (`poll_chat`); a line it had already (the ring again) is skipped. Its chat starts empty for each
   showing (`hide_box` clears it), so a new attach forgets the numbers given (2026-12-21: before, a hide and show left
   the chat empty until new lines came). The box's chat layout comes after the ring: the lines held then are routed
   again by it (`take_chat_layout`), so each is in the box's own tab (a plugin output tab among them).
4. A detached box's lines go nowhere, but stay in its ring for the next attach.

The alternative is the copy's decoded chat plus a snapshot of the box's: simpler, but it misses every line the box's
scripts write.

**Input (proposed): none until step 4.** While attached, the window's input does not move the body or act; the UI's
windows show the copy but their actions, which call `conn_`, would act on the copy alone (its sends go nowhere) and
are refused with one line in chat ("This character is played by its box."). Step 4 routes them to the box.

**The attach, in order:**

1. The display checks the box's build in its status (`build`, written by the box; a box of another build is refused:
   both sides decode the same packets).
2. It sets the box's watch to `Attached` and keeps the copy the worker builds or has; meanwhile it shows the
   character as loading.
3. Once the copy is valid the worker hands it over; the window puts it in `conn_`, loads its zone when it differs from
   the one shown, and switches the UI.
4. Detaching: the watch goes back to `Copy`, the copy goes back to the worker (presentation off, muted again), and the
   window returns to the login screen or attaches to another box.

**Still open:** a box that crashes while attached (dropped as today, or kept frozen until its new run's copy is
built); the nav path drawn for an attached box; `${Hailstone.Headless}`.

### Switching with /hsbox

`/hsbox attach <character>`, `detach`, `camp <character>`, `camp-all`, `close <character>` and `close-all` (docs/commands.md;
`app/hsbox_command.h`) do from the chat line what the Box Set window's buttons do, on this window's launch (a box
another window started included, once a display login has taken it in). `/hsbox` is one of the display's words
(`kDisplayWords`): typed while a box is shown, it stays the window's. The window answers in its chat, or in its log at
the login screen.

The group and raid windows do the same for a member a box plays: a double click attaches to it, and the member's menu
(the group's role menu, `open_member_roles`, and the raid's member menu; `box_attach_menu_row`) has Attach to at the
top. Both go through the display's `box_attachable` option (`ClientApp::option_value`): its choices name each launch
row's character when `ui::box_attach_row` finds it attachable now (a running headless box in the world, not shown,
from a display login), "" for the other rows, and setting it to a row attaches to that row, checked again and run at
the next frame. While a box is shown its group and raid windows are the box's, so they read and set that option
through the display's options (app/box_options.h), as the Options window does: the box watches it from the attach,
and the display checks the row again, since a box's list can be up to two seconds old.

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
  quit) go to any box over the stream's link, attached or not, as box windows take commands from their command files
  today.

### Where a key acts

While a window shows a box, two things share one keyboard: the character, which is the box's (its connection, its
actions, its scripts), and the view, which is the display's (its windows, its camera, what it draws). A key goes to
the one whose state it changes. Sending everything to the box would lose the display's windows and camera (the box
has neither); acting on everything at the display would change the copy, which the box's stream overwrites, and the
server would never hear of it. So every key command has one category, in one table
(`app/box_view_input.h` `box_key_home`, tested to give every command one home):

| Category | Keys | Where and why |
|---|---|---|
| Display | windows shown or hidden, the chat input and its keys, the cameras, the hot bars' pages, a screenshot | The display: they change only what it draws. |
| Character | spell gems, auto attack, sit, consider, hail, targeting yourself or a group member, the extended target keys, combat abilities, the potion belt's slots, stop casting or an action, /who, invite, disband, camp, run / walk, clear target, the aggro lock | The box, as the key command: it runs the same code a window does (`app/character_keys.h` `character_key_command`, which the window's `key_command` calls too), so the two cannot drift apart. |
| Target | the target cycle keys (Tab and the others) | Picked on the display, the spawn sent: the cycle depends on the view (what is on screen, line of sight from the camera, the cycle's remembered order), which only the display has. |
| Hot button | a hot button's key or click | The box presses bar, page, button, and the button itself goes with the press: the page is the display's and a button may have been made there (a gem or an ability dragged to the bar), so the one pressed is the one the player sees. The box keeps it in that slot first and saves it (the display writes no file of the box's character). A social runs in the box, its lines and pauses the box's. |
| Movement | moving and turning, mouse look, duck | The display: its player's first move takes the body, which the display then steps and the box reports ("Who moves the body", step 4d). Duck goes with the body: the display ducks while it moves it (the stand state goes with its motion), else the box ducks (its own jump check and room to stand). |
| Refused | use (the window's world objects), the spell book (it sits the player), and the rest | Refused with "This character is played by its box." until each has a home. |

A command that acts on the character carries the zone generation it was given in; the box drops one of another
zone (a target picked from the last zone's spawns would name what is gone), and runs one only while attached.

### Character select and switching characters

When a box camps to character select its zone session ends. The display marks that box's copy invalid, as after a
crash, and shows the character select state the box reports in its status (`characterSelect`, as box sets do). When
the box enters a character, its zone-in burst builds a fresh copy by the same path as any zone change or resync.

Choosing the character is a management command, so no box has to be attached:

- One box: "camp and enter character X". The box camps, waits at character select and enters the world itself. A box
  set entry already names its character (`hs.LoginDo("boxEntrySet", i, "character", name)`; `""` stops at character
  select).
- Many boxes: in the box set's launch view (BoxLaunchWnd), set each entry's character and switch them all at once.
  Each box switches in parallel and reports through its status. Dropped (2026-12-19, step 4b): an entry's character
  is changed in the set; Camp and Enter world switch a box to it.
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
  display, a packet from the server, or the next pass's deadline. Built (1b) as `core::LoopWake`, a condition
  variable the session, the actors' mesh and the stream's link notify from their own threads when they queue
  something, rather than one `zmq_poll` over every socket: none of those sockets is the loop's. The box reacts at
  once and uses no CPU between events, and Windows' coarse timer does not come into it.
- **The display moves the body while its player does** (decided 2026-12-20, step 4d, in place of the lockstep first
  proposed): "Who moves the body" below. The display never waits on the box, so a stalled box never stalls it.

To check when it is built:

- Wake-up time under the scheduler: boxes may run under `nice` or Windows' background priority; the attached box may
  need normal priority while attached.
- Stalls: an E3 `OnPulse` that blocks the box's thread delays its taking of the display's motion (the display's own
  drawing is not held).

### Who moves the body

Decided 2026-12-20 (step 4d), in place of lockstep (each display frame's input sent, the box stepping, the display
waiting for its reply): the display has the zone's collision, its doors and moving objects, the movement rules and
the copy's state (a snare, a levitation), so it steps the body itself while its player moves it, with no wait, and
the box takes the result as its own and tells the server. One of them moves the body at a time:

- **The display**, by default while a box is shown (decided 2026-12-21, `app/box_view_input.h display_moves_body`;
  until then only from its player's first movement key or mouse look, given back after 300 ms at rest, which dropped
  a body resting on a ladder): from the box's last place and heading (`ClientApp::begin_box_drive`). Its steps are
  the window's own (`update_player`); each step's result goes to the box (`Kind::Motion`: the place, heading, speed,
  wetness, the vehicle stood on, the switch touched, the air supply, CollidingType). A motion goes out only when it
  differs from the last one sent or carries events, and otherwise every 100 ms to keep the hold (and the loopback
  link warm: Windows' TCP loopback is said to slow after about 150 ms idle, not measured here). Not while the copy has
  no body to step (zoning, before the player is in) or the character is dead. Only the player's own key, mouse look
  or click says it moved the body (`Motion::player_moved`): a take by default leaves the box's movers alone.
- **The box** while it has a reason: its own movers (/nav, /stick, /moveto, /afollow, /follow, and a movement key a
  script or plugin holds with `/keypress`, as E3's `/rtz` holds forward: `BoxBody::keys_held`), the server's
  placements (a summon, a #goto, a respawn, a motion correction: `BoxBody::place_by_server`), a `/face` (a script's or
  a plugin's, as E3's: `BoxBody::face`, so the display starts again from the new heading), a zone change from its
  request until the body stands in the next zone (`box_moves` says so meanwhile, and the display lets go when its copy
  loads the zone: it went on from where it was in the last zone and put the box there), and whenever the display
  detaches or goes quiet for 250 ms (`BoxBody::kDisplayQuiet`). The player's own keys end the box's movers
  (`Motion::player_moved`), as a window's keys end its own, and let go of the keys a script holds (a window's player
and scripts share one set of keys; a box's display steps with its own); a mover a script starts again takes the body
back. The
  own state says which (`box_moves`, `body_resets`): when `body_resets` changes, the display gives the body up, and
  takes it again from the box's place once no mover runs (`GameConnection::set_display_moves` puts the copy at the
  box's last place). A body the display left on a ladder (its last motion's CollidingType 6) is held there by the box
  until a mover or the server moves it or the display takes it again (`BoxBody::ladder_hold`).
- **Ladders**: a click on one while a box is shown is climbed by the display, as the window's `click_world` climbs it
  (the zone's ladders, a scene's, a ground object's; not with an item on the cursor).

What a step does beyond moving, the display's copy cannot tell the server; the box does, from the motion's events in
the step's order (`MotionEventKind`): a jump (its endurance), a mount's jump, fall, drowning and region damage, a
safe fall, a fling's landing, the position history's samples, the stand state the step set (auto stand, the jump's
crouch), the loot window's close, /follow's end, a switch walked into, and the melee attacks the controls asked for.
The copy's report (`PlayerStep::motion_only`) moves only the copy; the box's report of the same motion sends the
position updates and runs the zone lines and the underworld recovery. While the display moves the body, the own
state's place does not overwrite the copy's (`GameConnection::set_display_moves`).

### Script and plugin windows

E3's windows, Lua ImGui scripts' windows and plugins' windows are built by code running in the box, which has no
window. For the character being played, losing them (E3's above all) is not acceptable.

Decided 2026-12-20: the game's own windows where the player acts on the character's things go the same way, which
replaces most of 4e's per-action forwarding ("Which windows are the box's" below).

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

#### Which windows are the box's (decided 2026-12-20)

In place of forwarding each window action to the box (4e as first planned: a typed call per connection method the
windows use, measured at about 60 Lua UI binding files, several with over 250 connection calls each), the windows
where the player acts on the character's things run in the box and are drawn on the display:

- **In the box, drawn remotely:** the inventory, bags and equipment, the bank, merchant, loot, trade, tradeskill,
  the spell book, the Actions and AA windows, tasks, and every script's and plugin's window (E3's). Their clicks
  run against the box's own state, so selections, a merchant's row, a quantity typed and the client's own
  confirmations stay consistent with no forwarding. Dragging between them (an item between bags, equipping from a
  bag, the cursor item between windows) stays inside the box's one ImGui.
- **Not the box's, though the character's (changed 2026-12-20, after reviewing netImgui):** windows that change on
  their own every frame or with every line. netImgui sends a window's draw data as a delta against its last frame,
  word for word; that suits a window that stands still and fails one that scrolls or counts down (every vertex moves),
  and each change would cost the box a UI frame and a round trip for every scroll or hover. So:
  - **Chat** stays the display's, fed by the box's own lines (3c/3d, `Kind::ChatLines`): an append each, the box the
    one source of their order, its MQ and E3 lines among the server's.
  - **The hot bars** stay the display's (their cooldown sweeps and refresh timers): their presses already go to the
    box (4c, HotButton). Open: dragging an item, a gem or a spell from a box window onto a hot bar crosses the
    boundary, a typed action as the 3D world's do.
  - Likewise the buff windows and the cast bar (timers), with the HUD gauges below.
- **On the display:** views of the world that read what its copy already has, changing every frame: the minimap
  and the map, the compass, the nameplates and the 3D picking (the HUD gauges such as target, group and buffs may
  stay too: they are reads). Their few actions go to the box as small commands: a click on the map targets (4c's
  Target), a walk there is a /nav to a point. Map overlays a script in the box registers (`hs.MapOverlayRegister`)
  come to the display as data (points, labels), not as draw lists. The display's own settings windows (graphics,
  sound, camera), the box launch panel and the login screen stay its own.
- **What crosses** is the line between the box's windows and what only the display has: the 3D world under the
  cursor (the cursor item dropped on the ground, given to a spawn by clicking it, a door, object or corpse clicked
  with an item held, a spawn's left and right click: the display picks and sends a typed action, as 4c's Target),
  and the keyboard's focus (while a box window has it, keys go to the box as text, not as key commands).
- **The box keeps its Lua UI alive** from its login, with the windows' and the stock windows' state, and runs UI
  frames only while a display is attached and watching: unattached it costs memory (to be measured, about 50 MB
  thought acceptable against today's about 200 MB a box, which step 6 lowers) and close to no CPU; an attach shows
  everything as it was (bags open, a merchant's row selected).
- **Bandwidth is not a concern** (loopback ZeroMQ: well over a million small messages a second).

Still to settle in the spike:

- **Textures:** the box draws with ids the display resolves. The UI skin, item and spell icons map to the
  display's own; custom-drawn content in a box window needs its own handling.
- The box lays out for the display's viewport and font scale, which it must be told; the remote windows' places
  are saved with the character in the box, the display's local windows with the display.
- The Gamepad interface's navigation across local and remote windows.
- The cached HUD does not apply to remote windows (they follow the rules above instead).

The spike (pulled ahead of 4e): the box keeps its Lua UI pack alive and runs frames only while attached; the
inventory and bag windows drawn on the display from the box's draw data, with item icons; mouse and keyboard input
back; measured: memory per box, a click's latency, a frame's size, on the mock server.

netImgui (github.com/sammyfreg/netImgui, MIT, reviewed 2026-12-20 at 264e5f4ad1230384adbdec44d9604c9ad673f823,
v1.13) is used as code (decided 2026-12-20): its commands are packed structs put on the wire as they are
(`alignas(8)` headers and offset pointers), which the portability rules otherwise forbid; AGENTS.md notes the
exception (both ends are this client's own build on one machine; netImgui handles the 32/64-bit layout itself).
How its commands reach the display (its own sockets, or its encoded frames over the box's link) and how the display
draws a client's frame among its own windows (netImgui's server draws a client's whole frame as one picture) are
settled in piece 2. What it gives:

- **Per window, by a stable id** (its `ImguiDrawGroup`): each ImGui draw list goes as a group keyed by its window;
  a group unchanged since the last frame is not sent again, only named (its delta compression).
- **Compact vertices:** positions as 16-bit offsets from the group's first vertex, UVs in 0..1 as 16 bits, the
  colour as 32 (its `ImguiVert`).
- **ImGui's managed textures (1.92+) streamed:** the font atlas is created on the display from its pixels and then
  only the regions ImGui rasterized since (`ImTextureStatus_WantCreate` / `WantUpdates`); the box plays the
  renderer's part for its context and marks them done, with no GPU.
- **Input as ImGui's own keys** (its key enum copied so both ends agree), the mouse and the text, applied to the
  box's ImGui IO before its frame.

Different here (built first, 2026-12-20): the game's pictures are not sent. A box window's texture id names what it shows (a UI file, an item
or spell icon cell, a game file), which the display loads from its own game folder (`ui::UiTextures`, by the same
name); only ImGui's own textures (the fonts) carry pixels.

The spike's pieces, in order:
1. The box runs the Lua UI pack (`ui::lua::LuaUi` over its `UiApi`, which it has) in its own ImGui context, frames
   only while a display is attached, the textures named rather than loaded (a `ui::UiTextures` that names: no
   renderer). Measured: memory per box with it.
2. The draw data to the display: the groups above as a new message kind over the link, the managed textures, the
   texture names.
3. The display draws the box's groups with its own ImGui renderer (between the 3D view and its own windows to
   start), resolving the named textures.
4. Input back: over a box window's rectangle (sent with its group) the display's mouse and keys go to the box;
   elsewhere they stay the display's.
5. Measured on the mock: a click's latency, a frame's size, with the inventory and a bag open.

Piece 1 as written (2026-12-20): the display hands the box its UI (`app::BoxUi`: the pack's id, folders and
settings file, its fonts as `ui::UiFontSetup`, its screen size; one build on one machine, so paths serve as they
are); `BoxLogin::set_ui` makes a `ui::lua::LuaUi` over the box's `UiApi` in the box's ImGui context, builds the same
fonts there (`ui::build_ui_fonts`, split out of `ImGuiLayer`) and draws only the box's windows
(`app/box_windows.h`, `LuaUi::set_window_filter`): the modern pack's character windows by their `ui.window` names,
and every add-on folder's. A frame runs only when the display asks (`request_ui_frame`) and is attached. The box
plays the renderer's part for ImGui's own textures (each given `TextureNames::font_id`, its pixels kept for the
display); its pictures are named. Window places and UI settings are the character's, loaded as a window loads them.
Measured on the mock (unit test, Linux, no game files): with the inventory open, one draw list of 6,174 vertices
and 13,983 indices a frame, and the Lua state at about 14 MB after three frames (0.4 MB before the first).
Piece 2 as written (2026-12-20): netImgui's draw frames go over the box's own link, not its sockets (only its
`NetImgui_CmdPackets_DrawFrame.cpp` is built: conversion and delta compression). New stream kinds
(`net/box_stream.h`): the display sends `UiSetup` (its UI as `BoxUi`, on attach) and `UiFrameRequest` (one at a
time; `have`: the frame it holds, so the next is a change from it, else whole); the box answers each, attached, with
`UiNames` (new picture names; all of them to a display that holds none), `UiTexture` (ImGui's own textures made,
changed or let go, rows in parts of at most 1 MiB) and then `UiFrame` (the windows' names and places, and the netImgui
frame). They travel in the stream's numbering, after the receiver's checks. The display reads a frame with
`ui::RemoteFrameDecoder`, bounds-checked (netImgui's decompressor trusts its input), and keeps it with the textures'
pixels and the names in `app::BoxRemoteUi` for piece 3 to draw. A detach, a new display or a frame it cannot read
starts whole again. A frame with nothing drawn goes as an empty command, not netImgui's: its empty-stream write
(`SetAndIncreaseDataPointer` with no data) overwrites the frame header's group pointer when there is no group.
Measured on the mock (unit test, Linux, no game files): the inventory's frame 104,752 bytes whole, about 1 KB as a
change; ImGui's font atlas goes once per attach.
Piece 3 as written (2026-12-20): `BoxCopies` sends the display's UI (`set_ui_setup`, built by
`ClientApp::box_ui_setup` from its pack, `ImGuiLayer::font_setup` and its screen, again when one changes) once the
attached copy is the frame's, then asks for one frame at a time (the next once the last came or was refused, or
after 500 ms). `BoxCopy` feeds the stream's UI messages to its `BoxRemoteUi` while drawn (forgotten at a catch-up or
when not drawn). `app::BoxRemoteDraw` makes the box's ImGui textures as ImGui user textures (`RegisterUserTexture`:
the renderer makes, changes and, at shutdown or a lost device, destroys them as its own atlas; a change repaints the
HUD) and draws the last frame into the display's world list each frame (over the name plates, under its own windows;
live while the HUD is cached, whose overlay draw now lists the user textures, as the draw guard requires). Named
pictures are the display's own (`UiTextures::resolve`). While the box's frames come, the display's own windows of the
same names are hidden (`LuaUi::set_window_filter` with `box_window`).
Piece 4 as written (2026-12-20): the display's input for the box goes as ImGui's own events (`UiInput`, a new
display-to-box kind: the mouse's place, a button, the wheel, a key as its `ImGuiKey`, a character, the window's
focus), which the box adds to its ImGui's input as a backend would (`app::apply_box_input`, each checked against
ImGui's numbering) for its next frame; a detach lets go of everything held there. Each frame says whether its windows
take the keys (`UiFrame::keyboard`, `ui::keyboard_for_ui` in the box), and each window whether it takes the mouse (a
tooltip does not). On the display `app::BoxInputRouter` takes what is the box's from the display's ImGui input, before
the HUD decides on a repaint and before the game reads input (`ImGuiLayer::set_box_input` counts it in `wants_mouse` and
`wants_keyboard`):
- The mouse's place goes to the box over one of its windows that none of the display's covers (they are drawn over
  it; `ui::window_under`), or while a press the box took is held (a drag); else the box is told it is nowhere, once.
- A button goes to both: the box gets it on its window, or nowhere (its focus let go); the display gets a press on
  nothing of its own (its focus let go) that the game ignores, since the box has the mouse. So a click on one side
  ends typing on the other.
- The wheel goes to whichever has the mouse. Keys and characters go to the box while its last frame took the keys, a
  release where its press went, Ctrl, Shift, Alt and Super to both. Keys and characters are taken from the window's
  SDL events before the display's ImGui has them (`ImGuiLayer::set_key_takers`), not from its queue: ImGui's queue
  drops a release whose press it never had, so a press taken from the queue would leave its release unseen. While a
  box field has the keys the display keeps SDL's text input on.
- Mouse look, a modal of the display's own and the hidden UI keep everything the display's, and what the box holds
  is let go.
- The keys that open and close the box's windows (the inventory, the bags and bank bags, the Actions window and its
  pages, the AA and task windows: `box_window_key`, app/box_view_input.h) stay display keys in "Where a key acts",
  but while the display draws the box's windows they go to the box as a Key command, which runs them on its own
  windows (the display's of those names are hidden). Open: the display's own buttons and menu entries that open
  those windows (the EQ menu, a HUD button) still open the display's hidden ones; Esc (close the top window) does not
  close a box window.
- What the box wears shows on the display's model: the zone-in's own spawn carries it, and since a server tells no
  client of its own gear, the copy changes its model's look from each possessions record the box sends
  (`GameConnection::apply_own_possessions`), as the box does after its own moves.
- Every window is the box's by default (changed 2026-12-20, after a live test found the item display missing):
  `app/box_windows.h` lists the display's instead (`kDisplayPackWindows`: its views of the world and the HUD, the
  hot bars, buffs and chat, and its own settings and screens; a name stands for its numbered copies, "Chat 3"), and
  the windows both draw (`kBoxAlsoWindows`: the item and spell displays, the quantity, confirmation and text dialogs,
  which the box's windows open in the box and the display's on the display). The lists are the modern pack's; with
  another pack no box windows are drawn remotely.
- A window only works in the box if the box's `UiHost` gives what it calls: `BoxLogin::set_ui_host_hooks` gives the
  item displays (and the server's item replies, a link's), the hot buttons, the key commands (`run_command`), a
  line's submit, a walk to a point. Left unset: the options (a box window reads its defaults), the chat view, the
  spell book's open state, the drop confirmation and the screens before the world. The box says on its console when
  one of its windows opens or closes.
- The chat settings are the box's (decided 2026-12-20): the character's chat windows' layout (tabs, which channels
  each takes, their formatting, the hit modes; `[ChatManager]` of its UI ini) is kept and saved by the box, which
  sends it whole to the attached display (`ChatLayout`, when it changes and to a display that holds none). The
  display's chat windows take it in place of their own (`UiApi::take_chat_layout`, kept apart and never saved) and
  route the box's lines by it; they stay dumb views. The Chat Window Manager is a box window; a chat tab's
  right-click menu opens in the box (`CommandKind::ChatMenu`, drawn by its Game Menus window, which both sides
  draw), and a chat link that asks the server (an item's, an achievement's: `ChatLink`) goes through the box, whose
  item display shows the answer. A name link (a tell's start in the chat input) and a chat group's fold stay the
  display's. Open: a change the display's chat windows make themselves (a tab dragged, a tab's own close button)
  is not sent to the box and is undone by its next layout; the chat windows' places are the display's.
  The box's UI host has a chat view that holds no lines (`max_lines` 0: the lines are the display's), so the chat
  code counts the box's chat windows as live and the Chat Window Manager lists them; without it the manager drew
  nothing. The box saves no chat history, so the empty view writes nothing.
- The box's menus, popups and tooltips are drawn over the display's own windows (2026-12-20: a chat tab's menu,
  opened in the box over the display's chat window, was drawn under it). The frame marks them
  (`UiWindow::top`: ImGui's popup, menu and tooltip windows, and the modern pack's `##gamemenu<n>` context menus,
  `box_top_window`); the display draws them on its foreground list after the rest. Over one the box has the mouse
  even where a display window lies beneath, and the display's ImGui is told the mouse is nowhere (its queued places
  rewritten, or one added under a still pointer) until the pointer leaves it, so the window beneath neither hovers
  nor takes the click. The box's other windows stay under the display's.
- The box owns everything (decided 2026-12-20, to make the split simple): every window is the box's but the map and
  minimap with their parts, the compass and zone guide, chat, the EQ menu (a launcher), the display's settings windows
  (until the box's Options edits them for it), the windows that need the display's renderer or screen, and the
  screens before the world (`kDisplayPackWindows`). The HUD is the box's: player, target, group, pet, raid, buffs,
  songs, the cast bar, spell gems, the hot bars, and the EQ menu. A window key goes to the box unless it toggles one
  of the display's windows (`kDisplayScreens`). The box's windows reach the display's few by asking it
  (`DisplayRequest`, kind 14, box to display in the stream: a display key run, one of its windows shown by stock
  screen; the display runs only its own keys and screens): the box counts those screens as drawn, so its EQ menu
  offers Map and Box Set, and `UiApi::show`, `hs.ShowWindow` and its `run_command` send them; the hot bars' page keys turn the box's pages, and a hot key presses the box's own page's
  button (`HotButton` page -1, the display's copy of the button not sent). Measured on the mock (unit test, the box
  and display on one thread): the HUD's whole frame 85 KB, a change about 600 bytes, the box's step with its frame
  1.6 to 1.8 ms on average over two runs, under 4 ms at most. Not measured: a click's latency live.
- The box's Options window edits the display's settings (2026-12-20; app/box_options.h). The character's options
  (the game options, the boxes of its own state, the pet window's pop-up) are the box's, from its own connection. The
  machine's (video, display, sound, nameplates, quality of life: everything the display keeps in hailstone.ini) are
  the display's: the box asks the display to watch the names its windows read, a frame's together
  (`DisplayRequest` WatchOption, a name a line: an Options page reads about a hundred at once; a request each lost
  most of the Game page to the display's queue of 64, 2026-12-21, now 4096), the display sends its value, and its choices when asked, at once and whenever they change (`DisplayOptions`, kind 23,
  display to box; choices looked at every 2 s), and a change goes back (`DisplayRequest` SetOption: applied and saved
  by the display, which refuses a character's option). The Individual Sounds' test plays on the display
  (SoundTest), the Chat Window Manager's fonts are the display's chat (ChatFaces). Options, Individual Sounds and the
  Nameplate Manager are the box's windows now; Video Modes and Load Skin stay the display's (C++ windows over its
  screen modes and interfaces), opened by the box's request.
- The box's own UiHost hooks its windows read (2026-12-20): its Lua UI's settings (`layout_setting`), the spell
  book's state and toggle (the connection's rules), its plugins' bridge (`plugin_ui`), the pack's trust as the
  display's setup says (`UiSetup::trusted`), and Escape: CLOSE_TOP_WINDOW goes to the box while its windows are
  drawn (`box_window_key`), which sets `close_top_window` for its next UI frame. Still the display's or open: the
  3D previews, Lua Social's web, `/finditem`'s search, the drop confirmation, forced modifier keys (docs/todo.md).
- The slash commands a window's app runs (2026-12-21): `/bodytint`, `/facepick`, `/stopsocial` and `/doability`
  run on the box's ActionsUi and stock windows (`BoxLogin::app_command`, the window's `set_app_commands`); without
  them a box answered "not supported by this client yet". `/xtarget` and `/hotbutton` moved into the windows'
  commands (app/window_commands.h), the window's and the box's one code.
- Set Appearance and Body Tint are the display's (2026-12-21, decided: they try a change on the character's model,
  which only the display loads; a box loading models would cost each box its archives). `/facepick`, `/bodytint` and
  the inventory's Face and Tint buttons in the box ask the display to show them (kDisplayScreens); there they work on
  the copy, so the features and colours show on the box's character as drawn, and their Accept and Save go to the
  box as a call (app/box_ui_call.h `FaceChange`, `DyeArmor`), which sends OP_FaceChange or the dye from its
  connection. The box checks `/facepick`'s expansions; the model's check (12377) is the display's window's own. `/petitionqueue` (staff) is a C++ window of the display's: a box says it is
  not available. The window's world hooks are the box's connection's too (BoxBody::update): the sight line (a cast's
  and a social's sight checks) and Shadow Step's world on its zone, doors and boats (no animated objects), and the
  trader stall probe (`/trader`). `/report` reads the box's chat windows: its UI host's view keeps the last 1000
  lines, routed as the window's (`chat_visible_text`), less what `/filter` hides.
- A right click on a spawn (2026-12-21): picked on the display, sent with its mouse options (consider, corpse
  consider, the player menu) as WorldClick 5; the box does the window's right click (a merchant, banker or trainer,
  a corpse's loot, a consider, Hailstone's player menu at the display's mouse). Not yet: placed items, a real estate
  NPC's item menu, click to move's walk first. The box's ImGui windows (the plugins' and scripts': E3's) keep their
  places in the character's hailstone-windows.ini, as the window's; a box never shown writes nothing there.
- The chat server (2026-12-21): the character's one UCS session is the box's. The display's copy is an observer and
  connects nowhere: it took the chat server's address from the forwarded OP_SetChatServer2 and logged in too, and the
  server, which allows one session a character, dropped one and then the other every five seconds.
- The cursor is the display's (2026-12-21): it draws the item or money held (its copy's cursor), and what the box's
  windows put on the box's cursor that the copy never has (a hot button: `/hotbutton`'s social, a drag from the
  Actions window; a book spell) from the box's frame (`net::box::UiFrame::cursor`: its icon by number and its label),
  at the display's own mouse. Drawn by the box it trailed the pointer by its round trip (two or three of the
  display's frames); clicks still go to the box as before, so a drop on a hot bar or a click away works there. What the box's hot buttons and abilities say (ActionsUi's messages) goes to its chat, as the
  window's, so the display shows it; it went to the box's log alone.
- Every line runs in the box (2026-12-20): a line typed on the display goes to the box (`Line`), which runs it as
  the window runs a typed line. The windows' own commands (`/finditem` and `/advi` with their search, `/chatmanager`,
  `/layoutprofiles`, `/abilitybook`, `/filter`, `/note`, `/copylayout`, `/chattabs`) run on the box's windows
  (app/window_commands.h, the window's and the box's one code), and so do MacroQuest's player commands (`/removebuff`,
  `/memspell`, `/itemnotify`, `/notify`, `/nomodkey`, `/click`, the popups ...) and `/luasocial`
  (app/player_commands.h, 2026-12-21: before, the window registered them alone, and a box answered E3's /removebuff
  "That is not a valid command"). `tools/check_box_commands.py` fails when the window registers a client command the
  box does not, unless it is the display's or a gap listed in `tools/data/box_commands.txt` (`/servermanagement`). A
  plain `/popup` on a box shows nowhere yet: its centre-screen text is not sent to the display. A line that is the display's (the map, the camera,
  video, sound and mouse settings, the chat windows' look, the skin, `/screenshot`, `/perf`, `/debug_*`:
  `box_line_home`) goes back (`DisplayRequest` RunLine); one the box's connection meets from a script (its client
  handler, `display_client_handler`) goes as ClientCommand. The display runs only its own of either. A display-only
  line typed on the display makes a trip to the box and back; box scripts can run display commands.
- World clicks while a box is shown (4e, 2026-12-20): the display picks a left click from its view, as the window's
  `update_combat_input` does (a mount's rider for its mount), and sends `WorldClick` (command kind 11): a spawn's
  (the box's `left_click_spawn`, app/world_click.h, the window's own code: targeted, its lines, or the cursor's
  item or coin given) or the ground's with an item on the cursor (the box's `request_drop_cursor`: a no-drop item
  refused, /fastdrop dropping at once, else its confirmation window, drawn on the display, whose yes drops it). The
  ground drop has no place to send: RoF2's is an empty OP_GroundSpawn, the server putting the item at the
  character's feet. A door's (kind 3, with the point the pick met as text, its reach measured from there) and a
  ground object's (kind 4) run in the box through the window's own code (`left_click_door`, `left_click_object`):
  a key or lockpick on the cursor is used on the door, another item goes to the ground (asked first), an empty
  cursor uses the door or picks the object up (2026-12-20). The mock places doors with `--door MODEL` and opens and
  closes them (tests/mock_server/README.md). Placed items and ladders are not sent yet; nor is a placeable item on
  the cursor asked to be placed rather than dropped.
- The scripts' and plugins' own ImGui windows (2026-12-20): the box's UI frame runs `Automation::imgui` after its
  pack's windows, as the window does (mq.imgui windows, plugins' OnUpdateImGui: E3's through HSMono, the ImGui
  hooks), so they are in its frames and the display draws and works them as any box window (they are not Lua UI
  windows, so no window list applies). The box's plugins get the chat windows' fonts (`ui_font`), the stock icons
  and a script's pictures as names the display loads (`ui_icon`, `script_texture`). Those callbacks run only while a
  display asks for frames: a script that does more than draw in one does it only then, as in a hidden window.
- Settings that cross (2026-12-20): the connection's own switches (`emu_stacking`, `cast_put_down` and the rest of
  `app/connection_settings.h`) are applied to the box's connection from hailstone.ini as it is made, as the window
  does, and again as the display reports one its Options window set (the box keeps it for the run with
  `Config::set_run_override`: the display owns the file). A pack-wide setting a box window sets goes to the display,
  which saves it in the pack's file (`DisplayRequestKind::SetPackSetting`, `LuaUi::send_shared_settings`); with no
  display, the box keeps it for the run. The EQ menu's plugin entries are the box's plugins' (`UiHost::plugin_ui`).
  A hot button picked up from a display window is no longer a case: every window that has hot buttons is the box's.
- The mock server answers a ground drop as EQEmu does (the cursor's item at the character's feet, from the items it
  follows by OP_MoveItem) and a click on it (back on the cursor), so a box's drop and object clicks are tested.
- Keeping the split right while windows change without the box in mind: docs/dev-ui.md "Windows and headless boxes".
  `tests/box_windows_test.cpp` checks every name on the display's lists is a window of the pack (it found the network
  bar listed by its title, "Network Bar"); `tools/check_box_ui.py` (CI) checks every UiHost field the window sets is
  set on the box or listed; the box says on its console when one of its windows sets a pack-wide setting it cannot
  keep. The gaps found are in docs/todo.md.
- One rule for the display's own windows (decided 2026-12-20): they are views, and whatever they do to the character
  goes to the box. The EQ menu stays the display's, and its commands go as keys do (`route_box_key`: the box's windows
  and the character's commands to the box, the display's windows here). The calls the display's windows make that
  act on the character (a click, list click or combo choice in the target, group, player, pet, raid, extended target,
  buff, song, potion belt, aura, spell gem or tracking window; a gem's click; a spell set or book spell memorized)
  go to the box as the call and its arguments (`CommandKind::UiCall`, `app/box_ui_call.h`), which runs them on its
  own windows with its mouse where the display's was, so a menu they open (a target's, a group member's) opens there
  and its Game Menus draws it. The map's and the find window's target and walk are worked out on the display (its
  map, its find list) and go as a target (`Target`) or a walk (`WalkTo`, `WalkToPoint`, the box's navigator).
  The display's chat tab menu (ui.ChatTabMenu) hands itself to the box likewise. The box's manager windows (the Chat
  Window Manager, the Hotbar Manager) count as drawn on the display while a box is shown, so its EQ menu and
  /chatmanager offer them and open the box's (`ShowWindow`). The Unit Frame and Buff & Song Bar managers are the
  box's too; the Nameplate Manager stays the display's (its settings are the client's options, the machine's).
- The character's UI settings are the box's (decided 2026-12-20): the keys `ui::lua::LuaUi::character_setting` names
  (the window layout `hud.*`, unit frames, buff bars, item marks, tracked tasks...), saved by the box to the
  character's file. The box sends them to the attached display (`UiSettings`: all of them to a display that holds
  none, then what changed); while the box's windows are shown the display's Lua UI is fed them
  (`LuaUi::feed_character_settings` / `take_character_settings`): it never reads or writes the character's file, and
  what its own windows set of them (a HUD window it moved) goes to the box (`SetSetting`), which saves it and sends
  it back. The pack's shared settings file is the display's: a box reads it but never writes it
  (`LuaUi::keep_shared_settings_unsaved`). Key bindings are the character's config, which the display loads for the
  shown box; the box takes commands, not keys, so it needs none.
  Open: a hot button's right-click menu (refused), a change to a hot button or a hot bar's page made on the display,
  and the Options window's character pages (game options, the chat filters), which are still applied to the copy.
Open: the pack's settings file is the display's, so both may write it; the Gamepad pack's window names, and the pad's
pointer and keys across the display's and the box's windows (not routed); the MQ scripts' ImGui windows (drawn during
the automation's frame, outside a UI frame in a box); the box's mouse cursor shape (a text beam over its field) is not
shown; a key typed in the round trip after a click into a box field, before its frame says it takes the keys, is the
display's (a game key); the mouse outside the window while a box drag is held (ImGui's SDL backend adds it in the
display's NewFrame) is the display's.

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

Built (step 1a-2, stage 3): the window's own `WorldObjects`, run without a renderer, does all three. It reads a
door's model as geometry only when the door first appears. Until it does, the box keeps every object mesh of the zone
and the zone's archives, since any of them may be a door's: more than the least above. Keeping only the doors'
shapes once the zone-in's doors are known is the next saving, after 1a-5's measurement.

### Server plugins: not supported

Box sets on a server whose plugin decodes the server's own packets (the NMS and Triune plugins, through
`ConnectionOptions::plugins`) run as full clients, not as boxes with a display. The plugin runs in the box and
decodes those packets there; the display's copy has no plugin to decode them, so the state they carry would be
missing from what the display shows. Running the plugin's extension once per copy in the display hits the plugin
ABI's one game per process (one `host` per DLL, callbacks with no session); having the box forward what the plugin
decoded needs a format for each plugin's state. Either is a change to the plugin ABI or to those plugins, left for
later.

### A box crash

1. The box's `<account>.lock` is released; at its next read of the status files (every half second) the display
   finds no running box for that account.
2. The copy is dropped (2e: `BoxCopies` forgets a box gone). Keeping it frozen and greyed as "last known" until the
   new one is built is the alternative for an attached box (step 3). It is never patched with the new session's
   packets.
3. The launcher relaunches the box (`BoxLauncher` relaunch); it logs in and zones in.
4. The new box has a new epoch; the display asks for a resync and builds a fresh copy from its catch-up log.

The crashed process's packets are not needed: the server's login and zone-in burst rebuilds the box's own state, and
the same packets rebuild the copy. Meanwhile the character shows "relogging" from its box status. If it was the
attached one, the display either stays in the zone on the frozen copy or shows a placeholder.

## Open

- The once-per-login list ("Catch-up log") comes from the client's world handlers and the previous work; a capture
  of a login should confirm that nothing else on the zone session is sent only once.
- Timers in a catch-up: the discipline, linked reuse, item recast and tribute timers are made from live state (2c);
  the spell gems' and the combat abilities' reuse timers are not checked yet.
- Nothing is tested live in either design: a box set of boxes and a display against a server, attach and control,
  zoning, a long soak.
- Remote windows: the draw data's size per frame with E3's windows open, textures (fonts, icons) sent once and kept,
  and how input focus is shared between the display's UI and a box's windows.
- Character creation through a box: name approval and the creation packets would have to cross too.
- A box's own memory (`smaps` in a zone, 1a-5): deferred until box sets run boxes live (the user's call). The
  copy's and the log's were measured in 2f.

## Steps

Each step's state: not started, in progress or done. Each piece lands with its tests and docs; a later step starts
once the one before it is done, except where noted.

Measurements are made in the step whose decision they inform, not before any code.

1. **The box.** Done, but for 1a-5's `smaps` measurement (deferred until box sets run boxes live).
   - **1a. The box executable.** Done but for that measurement, in five pieces:
     - 1a-1, login and play: the target, its arguments, the login from the saved account to the world, the account's
       lock, status and `quit` command, a 30-a-second loop for now. Tested against the mock server. Done.
     - 1a-2, zone and movement, in stages: the player's per-step rules move out of `ClientApp::update_player` into
       `app/player_step.h` (`PlayerStep`), which the window and the box both run, so a box moves, falls and zones
       by the window's rules. `ClientApp`'s body members (`movement_`, `feet_`, `yaw_` ...) are references into it.
       - Stage 1, done: the body's state, the zone-in placement, `/nav`'s frame and steering, fitting the body to
         the spawn, the step's report to the connection, underworld recovery, zone lines and DoTeleport /
         DoTeleportB. The box (`BoxBody`) loads only the zone's collision and regions, places the body at zone-in
         and steps it at the game clock's 60 a second. Tested against the mock server (placement, position reports,
         a server move to another zone), and with `EQ_GAME_DIR` a body standing on a real zone's floor.
       - Stage 2, done: melee and `/follow`. The step's melee (`melee_before`, `melee_after`) and `/follow`
         (`follow`, with its state) moved into `PlayerStep`. The window's `ActionsUi` (the skill and swing timers)
         and `StatsUi` (the character sheet) need nothing drawn, so the box runs its own of each: once a pass the
         sheet and the skill timers, each step the swing timers and the attacks. `/follow` in a box follows by the
         original's straight line until it has a navigator (1a-3). Tested with `EQ_GAME_DIR`: a box swings at an NPC
         in front of it, and a quit camps and stays camping.
       - Stage 3, in parts:
         - Done: riding and NPC bodies. `PlayerStep` tracks the ridden mount (`update_riding`) and the NPCs near
           enough to be walls (`update_npc_bodies`), and `BodyMountAnswers` answers the connection's mount questions
           (do_stand's room test, SPA 113's ceiling and floor). The window keeps only the mount point (a bone of the
           drawn models), and counts an NPC as a wall when it drew it. A box has no models: it answers the mount
           point yes (as the window before its renderer is up) and counts an NPC when the game's own rule
           (`spawn_invisible`) lets the player see it. Tested: a box's NPC walls within reach.
         - Done: the doors' collision. `WorldObjects` runs without a renderer (its second constructor): the
           models are read as geometry only, nothing is uploaded, and the drawing calls do nothing. The box keeps
           what it reads of the zone (the object meshes, their collision hulls and the archives; the terrain,
           placements, lights, particles and baked textures go) and sweeps the body against the doors and ground
           objects as the window does. The switch touches (a trap, a touch-activated door or portal) and the door
           riders (a lift carries the body) moved into `PlayerStep`. Tested with `EQ_GAME_DIR`: a door wearing one
           of the zone's object models gets its collision shape and reach in a box.
         - Done: boats. The hulls' keeping and placing moved out of `ClientApp` into `app/vehicle_hulls.h`
           (`VehicleHulls`), and the boat rules (the helm, the deck hold after a zone-in, climbing aboard) into
           `PlayerStep`. Only where a hull comes from differs. The window takes it from the model it drew, every
           200 ms, so the model's own animation moves its collision. A box has no renderer: it opens the character
           library when a boat first comes within reach and takes each boat's hull once from its model at rest
           (`rest_pose_hull`: the race's model, its undressed mesh skinned in the rest pose, at the spawn's scale and
           the model's height offset). A boat whose idle animation moves its deck is where the window and a box can
           differ; the renderer's posing moved out (sharing it) would close that. Tested: a hull placed at a boat's
           pose; with `EQ_GAME_DIR`, the SHI ship's hull at rest (2,530 triangles, 248 long).
       - `/nav` in the box comes with the plugins and scripts (1a-3), which are what ask for it.
       - Not moved: the Eye of Zomm's own body (the window's `local_body_movement_`), the camera, sounds and the
         renderer's animation hooks (the jump's crouch window, the duck clip).
     - 1a-3, automation. Done:
       - The box makes, before its connection, a CPU-only ImGui context (a plugin that keeps the context from its
         start keeps this one; no frame runs in it until the display draws the box's windows, step 5), the
         `Navigator`, and `Automation` with what the window gives it that a box has: the folders, the settings, the
         connection, `${EverQuest.Server}` (the world as the login server lists it), the account and saved server,
         the character's folders, `/face` and `/look` on the body, the hot buttons (`ActionsUi`), line of sight.
         The connection takes the plugins' hooks and server extensions. Each pass runs the automation's frame; each
         zone-in sets the character's autorun file.
       - The navigator's environment, and the window's door click, door reach and melee range, moved into
         `app/navigator_env.h`: the window and the box build their navigators the same way. Each zone's collision
         goes to it with its cached mesh; `/nav`, `/moveto`, `/stick`, `/afollow` and `/follow`'s mesh help steer
         the box's body through `PlayerStep::apply_nav`.
       - Left unset, so their commands and TLOs answer "unavailable": the stock windows' state, the cursor, the
         Ability Book (all the UiHost's, done in 1a-4), the camera, the UI's icons, fonts and textures (the remote windows,
         step 5), `/keypress` (a box has no key map yet: done 2026-12-26, below), the browser.
       - A box is never in the foreground (`${EverQuest.Foreground}` false); `/foreground` comes with attaching.
       - Tested: a box's script runs, sees `${EverQuest.Server}` and acts in the world (against the mock); with
         `EQ_GAME_DIR`, `/moveto` walks the body 15 units through the navigator.
     - 1a-4, the UiHost without the Lua UI. Done:
       - The box keeps a `UiHost` and makes `UiApi` over it with the automation, without a Lua UI or renderer (the
         stock windows are state alone). Each pass, in the box's ImGui context, it fills the parts of the window's
         `update_ui_host` it has (the connection, in game or at character select, the character, the hot buttons
         and `ActionsUi`, the zone, the body's feet and heading), then runs `UiApi::begin_frame` with no UI frame, so
         the cursor's mouse handling never runs.
       - The automation gets the window's `window_open`, `window_child`, `window_act`, `cursor_attachment`,
         `ability`, `use_ability`, `ability_bulk`, `autoskill_list` and `spell_description`. The cursor read moved
         to `app::cursor_hold(const UiHost&)` for both. UiHost's hot button, autoskill and melee hooks run on the
         body's `ActionsUi`.
       - The box's ImGui context is made current around its automation and windows each pass and put back after,
         so boxes in one process (the tests) keep apart.
       - Still not in a box: `/notify` typed as a command (it is the window's command handler; a script's window
         methods do work), `/keypress`. Both done since: `/notify` with the player commands (`app/player_commands.h`),
         `/keypress` on 2026-12-26 (`BoxLogin::script_keypress`: a movement key on the body's controls, "Who moves
         the body"; any other on its press, as a key from the display).
       - Tested: against the mock, a box's UiHost is in game with a character, the profile's cursor coins read as money, DoOpen
         opens the inventory, and a script's `Window['InventoryWindow'].Open` sees it.
     - 1a-5, a box set's entry started as a box; the `smaps` measurement. Done so far:
       - `BoxEntry::headless` (flag `box` in `boxsets.ini`) starts the entry as `hailstone_box` instead of a window.
         `box_start_args` (`app/box_launcher.h`) builds either command line, the same arguments for both; the
         window's `start_box_window` uses it. The box writes the same status files and reads the same command files,
         so the launch panel follows it unchanged.
       - Both packs toggle it per entry (Modern's right click, the Gamepad pack's entry menu), and `hs.LoginDo`'s
         `boxEntrySet` / `boxEntriesSet` take `headless`. An entry the launching window plays itself (a set that is
         not `launcher`) is played by that window whatever its flag says.
       - Releases do not install `hailstone_box` yet (only the dev tree has it): such an entry there fails to start,
         with the reason in its row.
       - Tested: the flag survives the file; `box_start_args` gives a window and a box the same arguments, and
         `parse_box_args` takes the box's.
       - Left: the `smaps` measurement in a zone.

     The whole of it: its own target linking `hailstone_engine`; no window, GPU or render assets; only the
     zone's collision and regions; `Automation` behind an `AutomationEnv` and a CPU-only ImGui context (Prior work);
     the UiHost without the Lua UI (docs/todo.md "A headless client's UiHost"); the arguments, status and command
     files of "Starting a box"; a box set's entry may start as a box. Tested: a box logs in to the mock server, zones
     in, runs a script and zones again. Measured: a box's `smaps` in a zone, the base for step 6.
   - **1b. The event-driven loop.** Planned as a wait in `src/platform/` on the UDP socket, the mesh's sockets and a
     deadline. Built differently, because neither socket is the loop's: the session (`net/session.cpp`) and the mesh
     (`net/actor_mesh.cpp`) each read their socket on a thread of their own and queue what came for the loop to read.
     Done:
     - `core::LoopWake` (`core/loop_wake.h`): any thread notifies, the loop waits until notified or a deadline; a
       notify before the wait is kept, so nothing queued between the loop's last read and its wait is slept through.
       Standard C++ alone, so it needs no `src/platform/` code.
     - The session notifies it (`SessionOptions::wake`) when a received packet is queued and none was waiting (one
       wake a batch: the connection drains its queue each update); the mesh (`MeshOptions::wake`, through
       `AutomationEnv::wake`) when it queues messages; the stream's link (2d) when the display's messages come. The
       box gives it to its login, world and zone sessions, its mesh and its link. The window gives none, so nothing
       in it changes.
     - The box's loop waits on it instead of sleeping: a pass `box.fps` times a second (hailstone.ini, 144 unset, as
       a window rendering at 144 fps; never fewer than 30, OnPulse's floor, the rate a minimized window keeps), or
       at the next command look, and at once when a packet or message is queued. While the body moves it passes at
       least at the game clock's 60 steps a second, so each step's position goes out on its own. E3 keeps its own
       timer inside HSMono, so the extra passes cost it nothing; Lua scripts resume each pass, as in a window at
       that frame rate. Packets, the actors' messages and later the display's link are handled as they come,
       whatever the rate.
     - The box's sessions are event driven (`SessionOptions::event_driven`). The original's service thread
       (UdpManagerThread) sleeps 20 ms between passes, so a datagram could sit up to 20 ms in the socket and a
       reliable send waited for the next pass. In a box the thread waits on its socket instead
       (`platform::wait_socket_readable`, the lock let go meanwhile): a datagram is read and the loop woken as it
       arrives, and `send()` hands a reliable packet to the channel at once. The 20 ms is then only the timers' step
       (resends, the multi-buffer's 150 ms hold, the keepalive, the link timeout), as in the original; the hold itself
       stays, being the protocol's. A stop ends the wait with a datagram to the session's own socket. The window keeps
       the original's timing.
     - The stop's position update (`game.send_stop_at_once`, docs/mechanics.md) skips the multi-buffer's hold too
       (`Session::flush_held`), in the window and the box; the box reads that setting as the window does.
     - Left for when attaching needs it: the timers' own due times as the session's wait, instead of its 20 ms step;
       the attached box passing with the display's frames (lockstep, step 3).
     - Tested: a notify before the wait is kept, another thread's notify ends it, a passed deadline returns at once;
       the mesh notifies when a message arrives; a box's zone session notifies when a server packet is queued; an
       event-driven session with a 60 s service interval reads a datagram and sends a reliable packet at once, and
       ends without waiting the interval out. The
       deadline is not timed with `tests/manual_clock.h`: the wait is a standard condition variable on the steady
       clock, and the tests use only deadlines already passed.
   - **1c. The forwarding table.** Generated beside the opcode list (`tools/gen_opcodes.py`): per opcode the class
     (state, presentation, unknown), the catch-up log's scope (login, zone) and its compaction (`KeepAll`, `Latest`
     with its key, `Drop`), starting from the previous work's lists. Tested: every opcode has a decision. Done:
     - `tools/data/forwarding_rof2.txt` holds one line per RoF2 opcode with a wire value: its class, scope and log.
       `tools/gen_forwarding.py` writes `src/net/forwarding_rof2.inc` in the opcode table's order and refuses an
       opcode with no line, a line for no opcode, a bad value, or two names sharing a wire value that disagree;
       `tools/checks.sh` (core-names) runs it with `--check`.
     - Two classes beyond the plan: `local` (the world's login and character select, the zone hand-off and zone
       changes, which the box handles itself and the display learns from the box's own state) and `sent` (only the
       client sends it; one that arrives anyway goes as unknown). Two log policies beyond it: `drop` (forwarded live,
       not logged: transactions and window replies a replay would apply twice) and `live` (made again from live
       state at the catch-up: buffs, the AA table and its timers, the time of day, and the other packets that carry
       time left: discipline, linked and item recast, tribute, mercenary and task timers).
     - `net/forwarding.h`: `forward_rule(Op)`, `forward_rule_for_wire` (a value the table does not know, a server
       extension's or a plugin's, is unknown), `forwarded(rule, attached)`.
     - First pass: 172 state, 32 presentation, 22 local, 75 sent, 288 unknown. Presentation is only what is text,
       sound or effect alone; window replies that change money or items (merchant, trade, loot) are state with `drop`,
       not presentation, and so are the offers waiting for an answer (`RezzRequest`, `Translocate`,
       `SharedTaskInvite`): the display gets them unattached too, so one attached a moment later still shows the
       offer, and a stale one is never replayed. `DeleteSpawn` is kept: a copy built from the log must see the spawn
       go, and the compaction (1e) drops a spawn's entries by it. A copy built from the log misses money and items
       changed by a `drop` transaction after the zone-in's profile and inventory, until the next update of them;
       1e can make those from live state as it does for `live`. Checking the unknown ones is a todo item (docs/todo.md); being forwarded and kept, they cost
       bandwidth, not correctness.
     - Tested: every opcode with a wire value has a decision that fits its class; presentation goes only attached,
       local never; a value the table does not know goes as unknown.
   - **1d. The stream.** The "Messages" codec; the tap through the filter to the link, one batch a tick; the own
     state message; positions coalesced while unattached. Tested: codec round trips and bounds, fuzzing, the filter
     per class.
     Done:
     - `net/box_stream.h`: the header (format version, kind, epoch, sequence, zone generation) and two kinds,
       `Packets` (per packet its session, the opcode as received and the body) and `OwnState`. `parse_box_message`
       refuses a short message, bytes left over, another version or kind, a count the bytes cannot hold, a name past
       64 bytes and anything past 8 MiB.
     - `OwnState` holds the previous work's fields that need nothing more from the client: the character, position,
       heading, velocity, moving, target, stand state, owner status, dead, auto attack and fire, running, and HP,
       mana and endurance with their maximums. The position report's sequence counters, the extended target slots,
       the inventory's revision and open dialogs come with control (steps 3 and 4).
     - `app/box_streamer.h`: the connection's taps (`zone_packet_tap`, and a new `world_packet_tap`) give it every
       received packet with its zone generation; the forwarding table filters it; each loop pass sends the batch,
       split under 8 MiB, then the own state if it changed, numbered in one sequence. Unattached, position updates
       (`ClientUpdate`, `MobUpdate`, `NPCMoveUpdate`) are the latest per spawn, sent at most every 100 ms; a
       `DeleteSpawn` drops its spawn's held update, and a new zone generation sends the old batch first and drops
       the held positions. Attaching sends the held positions at once.
     - The transport waits for the display (step 2): `BoxLogin::set_stream_sink` takes where the messages go, and a
       box with none builds nothing. The epoch is the stream link's (2d: 16 random bytes, one per box run).
     - Tested: round trips, every truncation, a byte too many and the limits refused; 4,000 mangled and random
       messages parsed without fault; the filter per class attached and not; coalescing, its interval, a despawn
       and attaching; one sequence, the own state only on change, zone generations apart; a box against the mock
       streams the world's and the zone's packets and its own state, and not its zone hand-off.
   - **1e. The catch-up log and resync.** The log's scopes and compaction; timers made from live state; epochs, gaps
     and the resync request. Tested: a dropped message is followed by a resync and a copy equal to a fresh one.
     Checked against a live login: a copy built from the catch-up log after a zone change matches one kept live,
     which settles the once-per-login list ("Open").
     Done:
     - `net/box_catchup.h` (`CatchupLog`): what the forwarding table logs (`keep`, or `latest` by key), in the order
       received. A new zone generation drops the zone's entries; a `DeleteSpawn` drops the entries keyed by its spawn
       (position, hit points, appearance, wear, death) and stays itself, since the spawn may have come in a
       `ZoneSpawns` batch; a new connection clears it all. A key that cannot be read keeps the packet. Erased entries
       are compacted once they are most of the list.
     - `live_catchup_packets` (`app/box_streamer.h`) makes from the box's state, at the catch-up: the time of day,
       the AA table, the abilities owned, AA experience, the AA timers started (as `AltAdvState::set_timer` reads
       them back), and every buff slot (time left now, or removed when empty, since the copy's profile may hold
       buffs that have faded). Not yet: the target's and pet's buffs and the discipline, linked, item recast,
       tribute, mercenary and task timers, which the copy lacks until their next live packet.
     - Messages: `CatchupBegin` (parts), `CatchupPart` (packets, at most 1 MiB, numbered from 0), `CatchupEnd`
       (parts again, and the live sequence it goes on from), and the display's `Resync` (its epoch and last good
       sequence). The box answers a resync at its next pass: what it gathered goes first, then the catch-up, then
       its own state again.
     - `net/box_receiver.h` (`StreamReceiver`), the display's end: a gap, an unreadable message or a new epoch makes
       the copy invalid and asks for a resync (once, again after 1 s unanswered); live messages wait until the
       catch-up's end; a part missing or out of order is refused; old and repeated messages are dropped.
     - Since 2b the box keeps its log from the login, a display or not. Its memory in a busy zone was measured in 2f
       (119 KB for 300 spawns).
     - Tested: the log's keeping, keys, scopes and despawns, and 20,000 updates compacted to one per spawn; the
       catch-up's parts round trip; the receiver's new display, gaps, bad bytes, retries, a restarted box and a
       missing part; against the mock, a display that came after the box builds its copy from the catch-up, and
       after a lost message asks again and rebuilds a copy whose spawns match the box's, a despawn included.
     - Not checked live: the once-per-login list ("Open") and a copy built after a zone change against one kept live.
2. **The display's copy, built on request.** Done (2a to 2f below). A mirror `Session` and `start_observe` (Prior work); the copy's zone
   change from the zone generation; the own state applied; the box sends own state only until a copy is asked for,
   and keeps its catch-up log from its start; the catch-up's gaps made from live state (target and pet buffs, the
   remaining timers, money and inventory changed after the zone-in); the stream and resyncs over the link; the copy
   built off the frame's thread; view only. Tested: a box and a display against the mock server, the copy's
   `WorldState` equal to the box's, built after a zone change, through a zone change and a resync. Measured: the time
   to build a copy from a busy zone's catch-up, one copy's memory, a box's log memory ("The display's copies").
   Done:
   - 2a, the observer connection. Done:
     - `net::MirrorSession` (`net/mirror_session.h`): always connected; `receive()` gives what its feed queued, in
       order; `send()` drops and counts.
     - `GameConnection::start_observe(world, zone, character)`: the copy waits in the zone-in, as after
       `OP_ZoneEntry`, and the catch-up's zone-in burst completes it through the usual handlers (its replies
       dropped). It takes the box's character because the zone-in finds the player's spawn by name, and the box's
       own state comes only after the catch-up. An observer's `own_files()` is empty, so it writes none of the
       character's files (the chat log, the barter log, bank.dat, the sell and kept lists).
     - `observe_zone_change()`: the hand-off's reset of the old zone, moved out of the `OP_ZoneServerInfo` handler
       into `reset_for_zone_change` (the hand-off alone also ends the world link), then the zone-in again.
     - `apply_own_state(OwnState)`: target, stand state (the player's spawn too), owner status, dead, vitals, auto
       attack and fire, running and, unless dead, the position, heading, velocity and moving, over the copy. The
       box's own state now carries the position its connection reports (`player_position()`, the feet raised by the
       floor offset), not the body's feet, so the two agree.
     - `core::ui_revision::Mute`: bumps on the thread holding one do nothing, for a copy the display is not drawing
       (used by its owner, 2e).
     - Tested: the mirror session; own state applies only to an observer; against the mock, a copy built by the
       catch-up equals the box's world (zone, player and target ids, every spawn's name, level, race, HP and
       position, the player's status and position), rebuilt after a lost message, followed live through a zone
       change, and built after a zone change from the second zone's catch-up alone; mutes nest and hold on their
       thread only.
     - The cue queues (sounds, effects, the zone to load), which fill with no one to take them, were left to the
       copy's owner: 2e's presentation switch and `BoxCopy`'s draining.
   - 2b, what the box sends. Done:
     - `Kind::Watch` (display to box) carries `net::box::Watch`: `None` (the default), `Copy` or `Attached`; a
       level past attached is refused. The display's receiver takes a watch, as a resync, as a gap.
     - `BoxStreamer::set_watch` replaces `set_attached`. With no watch the streamer drops every packet and sends the
       own state alone, still in its zone generation; `Copy` is the filtered stream of 1d; `Attached` everything,
       the held positions first. Unattached, a changed own state goes at most every 100 ms (`own_interval`): it
       changes on every pass while the body moves, and a box list or a copy not drawn needs no more. Attached it goes
       at once, and after a catch-up at once whatever the interval.
     - The box (`BoxLogin::stream_request`): a watch from none to a copy or attached is answered with the catch-up
       at the next pass, without the display asking; a resync with no watch also starts the kept copy's stream. Its
       catch-up log is kept from the login, a display or not.
     - `StreamReceiver::Result::zone_changed`: a live message's zone generation went up, so the copy's owner calls
       `observe_zone_change` without comparing generations itself.
     - Tested: the watch round trips and a bad level is refused; with no watch the streamer sends the own state
       alone, at most every interval, in its zone generation; attached it goes at once; back to no watch what was
       gathered is dropped; the receiver says a zone changed once and takes a watch as a gap; against the mock, a box
       nobody watches sends only its own state while logging its zone-in, and a watch then brings the catch-up and a
       copy equal to the box's without a resync asked; a watch before the start brings the catch-up unasked, then the
       live messages in one sequence from its end.
   - 2c, the catch-up's gaps. Done:
     - `live_catchup_packets` also makes the target's and the pet's buff windows (`OP_TargetBuffs`,
       `OP_PetBuffWindow`: the whole list, each buff's time left now) and the discipline, linked reuse, item recast
       type and tribute timers (their time left now; an item recast with `ignore_casting`, so the copy takes it with
       no item cast). New server-direction encoders for `OP_DisciplineTimer`, `OP_LinkedReuse`, `OP_ItemRecastDelay`
       and `OP_TributeTimer`.
     - Not made, because the client keeps nothing from them: the mercenary timer (no handler) and the task timers
       (only sent, as a request).
     - Items and coin go further than the catch-up: the box moves them itself (a move the client applies, its
       inventory reconcile), so a copy kept live would miss them too. A message of their own, `OwnPossessions`
       (`net::box::Possessions`): the inventory as an `OP_CharInventory` body, which re-encodes a decoded item to the
       same bytes, and the carried, cursor and bank coins. The box builds it again only when the inventory's revision
       or a coin pile changes; the streamer sends it while the display keeps a copy, at the own state's rate
       unattached, at once attached and after every catch-up. The copy applies it (`apply_own_possessions`) through
       its `OP_CharInventory` handler; each item's own recast time is in its inventory header.
     - Tested: the four encoders round trip; the possessions round trip and a short one or one whose inventory
       passes its bytes is refused; the streamer sends them only for a copy, on change, at most every interval,
       after a catch-up and at once attached; a catch-up gives a fresh copy the box's discipline, linked, item recast
       and tribute timers and its target's and pet's buffs; against the mock, every copy now also equals the box's
       inventory and coins, and platinum the box moves from its cursor into its inventory reaches a copy kept live.
   - 2d, the transport. Done ("Transport"):
     - `net/box_link.{h,cpp}`: `LinkSocket` (a ZeroMQ publisher and subscriber on a thread of their own, waking the
       owner's loop), `DisplayLink` (the display's end: the boxes added by epoch and port, their watches repeated
       every second, their messages told apart by the header's epoch), the topics, `new_epoch` and `message_epoch`.
     - `app/box_stream_link.{h,cpp}`: `BoxStreamLink`, the box's end: the stream sink under its epoch, the display's
       messages to `BoxLogin::stream_request`, the display's port followed (`BoxLogin::display_changed` when it goes
       or another takes its place). `run_box` opens it, writes its port and epoch in the status file and reads
       `display.stream` with the commands.
     - `core/box_status`: the status's `stream_port` and `epoch`; `display.lock` and `display.stream`.
     - A box answers every watch with its own state (`BoxStreamer::resend_own`).
     - The display's own end in the window (holding `display.lock`, adding the boxes from their status files) came
       with 2e.
     - Tested: the status's port and epoch round trip and a bad port is none; the display's port is read only while
       its lock is held; the display reaches a box on its topic and hears only the boxes it added; against the mock,
       a box and a display in one process over the link: the own state heard with no watch, a watch building a copy
       equal to the box's, a lost message mended by a resync, the stream under a new epoch built again from nothing,
       and the display gone making the watch none.
   - 2e, the display's copies. Done ("The display's copies"):
     - `app/box_copies.{h,cpp}`: `BoxCopy`, one box's copy (the receiver, the mirror sessions and the observer
       connection, built from the box's character), which applies the stream under a `Mute`, keeps no presentation
       cues (below) and lets go of what the window's UI would take (the chat, the journal's lines, the server's window
       requests, links and tips, the zone to load). `BoxCopies`, the display's set, on a worker thread with the
       display's link: every box's latest own state; one copy, the box kept (`keep`), watched as a copy and built from
       its catch-up on the worker; every other box watched as none and its copy dropped. The frame reads the own
       states and the copy's state, and the copy itself under `with_copy`'s lock, which the worker holds while it
       applies a batch.
     - The window (`ClientApp::update_box_display`): while the set it launched has a headless box running, it holds
       `display.lock`, writes `display.stream` and gives `BoxCopies` the boxes from the status files it already reads.
       Nothing keeps a copy yet: the attach does (step 3).
     - `GameConnection::Presentation`: the cues only a drawn client takes (sounds, spell and level effects, effect
       packets, weather messages, environment emitters, animation offers, blood, missiles) in one member, and
       `ConnectionOptions::presentation` with `set_presentation`. Off (the box, the copies), they go at the end of
       every `update()`, with the doors' sound states; a copy drawn (step 3) turns it on. The zone's music,
       post-effects and weather state are the zone's, not cues, and stay. Before, a box that stayed in a zone kept
       every sound and missile the server sent (some only a zone change cleared, some nothing did).
     - The server's web links are kept at most 64 between two takes, as its window requests are: a box takes none.
     - Allocations: the display's receiver moves a message's packets and possessions out instead of copying them (a
       catch-up's parts and a whole inventory were copied once more); the cues let go are cleared, keeping their
       capacity, not freed every update; the coalesced positions are a flat list with each spawn's place in it, not
       a map whose nodes went and came every interval, and a newer update reuses the held one's buffer; the box
       builds its own state once a pass; a message of 256 bytes or more is handed to ZeroMQ, which frees it once
       sent (`ZmqPubSub::publish` taking the vector), instead of copied into its buffer. Left for 2f to measure with
       the tests' allocation count: the copy out of ZeroMQ at the display, the catch-up's copies of the log, the
       cues the connection still builds before letting them go, and the possessions' item copies.
     - The copies share the window's `GameDir` and build their connections on the worker; a new asset folder chosen
       while a set's boxes run is not guarded against.
     - Tested: a copy not drawn bumps no UI revision; against the mock and over the link, the worker gathers the box's
       own state with no copy, builds and keeps a copy equal to the box's and follows it live, and dropping it ends
       the box's stream (its watch back to none); a box gone is forgotten; a connection with presentation off keeps
       no cue past its update, and one switched on keeps them for the take; a box keeps no weather or sound cue and
       still loads its zone.
   - 2f, the measurements. Done. A synthetic busy zone through a box's
     log and into a copy, on one thread against the mock (the link left out: its cost is ZeroMQ's): `run_busy_zone`
     in tests/box_app_test.cpp, run in full with
     `EQ_GAME_DIR=<game folder> HAILSTONE_BOX_BENCH=1 build/hailstone_tests -tc='box: step 2f*'`, which prints
     `BOX_BENCH` lines; a small run checks the same path on every test run.
     - The zone: 300 spawns; each 100 ms tick, 100 of them move (a position update each), 30 health updates
       (`OP_MobHealth`) and 5 stand-state changes (`OP_SpawnAppearance`); 50 ticks a phase, each a real 100 ms (the
       stream's intervals are real time). The shape is chosen, not taken from a real zone.
     - Phases: the box alone (no watch), the catch-up (a watch for a copy), the kept copy followed live, attached.
       The box's cost is its own passes only, not the mock server's; the copy's is its `BoxCopy::receive`.
     - Results (2026-12-19, Linux, RelWithDebInfo, the Project Lazarus game folder; two runs agreed within a few
       percent):

       | What | Measured |
       |---|---|
       | A `GameConnection` made (its game files: string tables, spells, race data, stat tables) | about 330-350 ms; 129 MB asked for; about 62 MB more resident |
       | A copy built from the catch-up, game files included | about 327 ms wall; about 79 MB more resident |
       | The zone's part of that (the same with an empty game folder) | about 2 ms; 0.66 MB more resident, 0.93 MB asked for |
       | The catch-up log of the 300-spawn zone | 942 entries, 119 KB |
       | The catch-up sent | 5 messages, 128 KB; 0.3 ms to make at the box |
       | The box alone, per server packet | 3.1 allocations, 566 bytes asked for; about 3.4 us |
       | The box with a kept copy, per server packet | 4.1 allocations, 711 bytes (one allocation and 145 bytes for the stream); the same time |
       | The box attached, per server packet | 4.2 allocations, 586 bytes |
       | The copy, per forwarded packet | 1.2 allocations, 96 bytes; about 1.4 us |
       | Packets forwarded to a kept copy | 6000-6300 of 6800: a spawn updated once a tick has little to coalesce |
       | The stream's bytes | about 31 KB/s kept, 35 KB/s attached |

     - What they say: a copy's cost is the game files every `GameConnection` loads for itself, not the zone. The
       zone's state is under a megabyte and builds in a few milliseconds; the files take about a third of a second
       and some 60-80 MB (129 MB asked for while parsing), for every copy and for every box. Zoning reloads none of
       it (a connection keeps its files; a copy follows with `observe_zone_change`); a copy pays it when it is made,
       and so on a watch and on every resync, which builds its connection again.
     - Decided (2026-12-19): the memory, not the third of a second, is what matters. Within one process the files are
       shared now (`net::GameFiles` in `net/game_connection.h`, below); across the boxes' processes they need a flat form, which is step 6's.
     - `net::GameFiles` (`net/game_connection.h`): the string tables, the spell table as the file has it, SkillCaps and BaseData, the race
       heights, the property sets, npct's tint count and UseLuclinElementals, loaded once and read-only. A connection
       given one (`ConnectionOptions::files`) reads it; one given none loads its own, as before;
       `reload_game_files` always reads the folder again, for that connection alone. A server's spell definitions go
       into the connection's own copy of the spell table, as they did. The display's copies all read the window's
       connection's, or one load made on the worker when the window has no connection.
     - Found by it: the copy worked out the player's own spawn's HP percent from the own state's HP each time, which
       the box never does (its 1 s and 6 s ticks change the HP without it); with the real game files the two then
       differed (87 for 86). The copy now leaves the percent to what sets it in the box: the forwarded server HP
       packets and the worn items' HP, which the own state now carries (`hp_items`, `max_hp_items`).
     - Not measured: the link (ZeroMQ), a second box's or display's process, a real zone's traffic, Windows.
3. **Attach:** view only ("Attaching"). Done but for 3e's live numbers (Show to the world drawn): 3a to 3d below,
   3d-2 checked live on Windows (2026-12-19). Pieces, each with its tests:
   - 3a, the build check and the attach request. Done:
     - The box's status gains `build` (`build_version()`, written with its port and epoch); the display adds a box
       only when its status names a link and runs the display's own build (`BoxCopies::box_from_status`), and says
       once per box run why it refused one.
     - `Kind::AttachRequest` (box to display, the header alone, outside the stream's numbering:
       `BoxStreamer::request_attach` spends no sequence); a receiver leaves it alone (`box_request`), no gap.
     - `/foreground` in a box (its automation's command, as the window registers its own) asks the display through
       the streamer; with no display running (`BoxLogin::set_display_present`, from the link) it says so once in the
       log. `${EverQuest.Foreground}` in a box is whether the display's watch is `Attached`.
     - The display's worker keeps the latest request from a box it added, dropped with its box
       (`BoxCopies::take_attach_request`); the window says it in the log until its attach (3d) carries it out.
     - Tested: the request round trips, a short or long one is refused, and a receiver following the stream takes
       it as nothing; the streamer spends no sequence on it; the status's build round trips and a box of another
       build or none is refused with a reason; against the mock and over the link, `/foreground` with no display
       does nothing, one from another run's epoch is dropped, one from the box is taken once, and the TLO follows
       the watch.
   - 3b, the frame-owned copy. Done, not yet used by the window (3d):
     - `BoxCopies::attach(epoch)` (none: detach): the box is watched as attached and kept, its copy built on the
       worker; once valid the worker hands it over, and `BoxCopies::update` (the frame's, once a pass) takes it,
       applies the box's messages the worker passed on unapplied, asks its resyncs and says when the copy arrived or
       a resync built its connection again. `attached()` is the frame's copy.
     - Detaching or attaching another gives it back to the worker, not drawn, as the kept copy; the messages the
       frame had not taken are applied first, in order. A copy handed over but never taken (the frame attached
       elsewhere first) goes back the same way. A box gone from `set_boxes` detaches, its copy dropped. `keep` is
       ignored while a box is attached (the attached box is the one kept).
     - `BoxCopy::set_drawn`: presentation on and revisions bumped (every game revision once on the switch), and
       what the window takes kept; off, as before.
     - A new copy expects the catch-up its watch brings (`StreamReceiver::expect_catchup`): the box's own state,
       which answers the watch and can arrive first, no longer asks for a second catch-up (a copy was built twice).
     - Tested against the mock over the link: attached, the frame's copy equals the box's, is drawn, built once and
       bumps revisions as the stream applies; detached, the worker's copy equals the box's, is not drawn and is not
       built again; attached again, the same copy; a gap (a forged message from ahead) is mended on the frame by a
       resync that builds it again, drawn; the box gone drops it; a copy never taken goes back to the worker with
       what the frame did not apply; a change to the boxes while attached builds no second copy on the worker. A receiver
       expecting a catch-up asks for none until kResyncRetry passes. A kept copy bumping nothing is 2e's test.
   - 3c, chat. Done, the window's chat windows not yet fed (3d):
     - `ChatEvent` in its own header (`net/chat_event.h`); `Kind::ChatLines` (a list of `ChatLine`: the box's
       number and the line, every field; strings cut at 64 KiB), part of the numbered stream.
     - `BoxStreamer::chat`: the box's drained lines (`BoxLogin` no longer drops them) into a ring of 100 per kind and,
       attached, to the display after the pass's packets; the ring goes on attaching and after a catch-up while
       attached, without speech.
     - The copy drains its own chat always; it holds the box's lines (at most 2000) and `BoxCopies::update` gives the
       frame each once per box run (`take_chat`), by number.
     - Tested: round trip of every field, short, mangled and oversized lines; the ring's bounds per kind; nothing
       unattached; attached the ring then live lines after their packets, the ring again after a catch-up's end;
       the receiver's gap; against the mock over the link, an `/echo` before the attach comes in the ring, one after
       it live, one while detached with the next attach, none twice, and a server's message makes as many lines on the
       display as in the box.
   - 3d, the window shows the copy, in two parts. The window (`ClientApp`) needs a real window and GPU, so no test
     drives it: what can be tested is split out first, and the window's wiring is checked live, against
     `hailstone_mock_server` (tests/mock_server/README.md, "The program") or a real server.
   - 3d-1, the groundwork. Done:
     - `ClientApp::conn_` is a `std::shared_ptr`; `BoxCopy::shared_connection`, and `BoxCopies::shown` for the window.
     - `GameConnection::observe_show` (observer only, in a zone): the zone to load again, which the worker's undrawn
       catch-up let go; `BoxCopy::set_drawn(true)` calls it.
     - Detaching with the connection still held: the copy is dropped, the worker builds the kept copy again
       (asking the resync at its first message, the box's watch not being none).
     - `BoxCopies::Update::box_gone` (the attached box left `set_boxes`) and `connection_changed()`.
     - Tested against the mock over the link: the shown connection is the copy's, with its zone to load once; let go
       of, the copy goes back unbuilt; held, it is dropped, the held connection is fed no more, and the kept copy is
       built again equal to the box's; the box gone is said once.
   - 3d-2, the window (client_app_box.cpp `show_box` / `hide_box` / `update_box_shown`). Checked live on Windows
     against `hailstone_mock_server` (2026-12-19): a launcher window shows a box (Plane of Knowledge, the NPCs moving,
     the chat lines), opens its windows, turns the camera, and attaches and detaches again and again; moving and
     commands are refused (step 4):
     - A launcher window (`cannot_show_box`: no character of its own) shows a box from its row's Attach (the launch
       panel's Focus on a headless row, greyed out and refused while the box is not in the world; Detach stops;
       named Show and Hide until 2026-12-19) and on its `/foreground`, which raises the window too. Another
       box shown first lets go of the last.
     - The launcher's set applies its server's profile (the asset overlay) before the copies read the game files.
     - The box's status gains `world`; `BoxCopies::Box` its `world` and the set's `account`. The character's folder
       is found as for a login (the set's server's profile, the box's world).
     - Once a frame (`update_box_shown`, before `update_connection`): the copy into `conn_` when it comes or is built
       again (the zone loaded again then), the box gone said and left. From there the usual path loads the zone,
       enters it and builds the UI.
     - The chat windows take the box's lines (`BoxCopies::take_chat`), the copy's own let go of.
     - `follow_box_player`: the body is the box's (its spawn's position and heading), never stepped. The camera and
       mouse look are the window's: it turns with the box, and the mouse turns it further round (`place_camera`,
       split out of `update_player`, draws the body at the box's heading). The keys that touch only the window act
       (`app/box_view_input.h` `box_view_command`: its windows, the chat input, the cameras, hot bar pages, a
       screenshot; not the spell book, which sits the player); any other press, the pad's and scripts' too, is
       refused. A key that acts bumps the UI revision, as `update_player` does, so a cached HUD draws the window
       it toggled (found live: the inventory came up late, or a second press hid it unseen).
     - Typed lines refused ("This character is played by its box.", once a second at most).
     - Nothing of the character written: the log stays the window's, no autorun scripts, hot buttons and socials read
       only (`ActionsUi::set_read_only`). The window's layout is its own and saved.
     - Leaving (Hide, another box, the box gone, a camp or a return to the login screen, the window closed): the
       connection let go of before the copy goes back, with every callback the window gave it cleared (the worker
       would otherwise run them on its thread) and what the window keeps per spawn of it; the login screen.
     - The zone stays loaded on leaving (the next box shown is most likely in it): a box shown in the zone loaded is
       entered without a load (`reuse_zone_for_box`: its door particles, its spawns on the floor, the world scene),
       any other zone loads as usual, and the zone goes when the set's boxes do (`close_box_display`) or a login
       loads its own. Found live: showing a box again after Hide waited for the whole zone's load.
     - Not refused yet: the UI windows' own actions (a click in the inventory acts on the copy alone, until the box's
       possessions next change), clicks in the world (a target the box's own state replaces).
     - A set's entries are marked as boxes by a Box checkbox on each row (Modern; All as boxes / All as windows for
       the set, and As boxes / As windows for a selection), kept per entry in boxsets.ini as before.
     - Back at the login screen (Detach, the box gone) while a box set plays, the screen opens on the launch (Modern:
       the Box sets panel's Playing tab; Gamepad: its launch page), not the login. A character whose account a
       running box plays is attached to there (Attach to, its row's "Box" pill), never logged in: a login would take
       the account from its box (asked for 2026-12-19).
     - To streamline (the user, after the live check): setting up a launcher set of boxes and finding Show takes
       too many steps.
   - 3e, measured: the wait from attach to the first frame drawn, in the same zone and in another; the frame time with
     the attached copy's stream applied on the frame. The timers are in; the bench's numbers are taken, the window's
     (Show to the world drawn, in the zone kept and in another) are still to take live:
     - The window (live): Show to the loading screen gone (the world drawn whole) is logged as `box: <name> drawn <n>
       ms after Show (copy handed over at ..., zone <zone> kept|loaded at ..., zone-in done at ...)`, beside the usual
       `zone-in:` line. Each frame's `BoxCopies::update` while a box is shown is the performance window's "box stream
       applied" section (timed before the update's laps, so not counted twice), and `box: <name>'s stream applied on
       the frame: ...` is logged when it is hidden (`app/box_frame_cost.h`: the frames that applied a message
       averaged, the idle ones counted apart, the most).
     - The bench (`run_attached_busy_zone` in tests/box_app_test.cpp): 2f's busy zone through the link into
       `BoxCopies`, attached, `update` timed once a frame at 60 a second; Show to the hand-over with no copy kept and
       with one kept. Run with `EQ_GAME_DIR=<game folder> HAILSTONE_BOX_BENCH=1 build/hailstone_tests -tc='box: step
       3e*'`; a small run checks the same path on every test run.
     - Results (2026-12-19, Linux, RelWithDebInfo, the Project Lazarus game folder, 2f's 300-spawn zone; two runs):

       | What | Measured |
       |---|---|
       | Show to the hand-over, no copy kept (the worker's first copy: its game files loaded, the catch-up built) | about 373 ms |
       | Show to the hand-over, the copy kept | 2-13 ms (the link's and the worker's wake) |
       | A frame that applied the stream (one message a 100 ms tick, about 136 packets) | 0.20-0.23 ms on average, 0.28-0.45 ms at most |
       | A frame with nothing to apply | about 1 us |
       | Frames that applied a message | 50 of about 287 (one in six at 60 a second) |

     - What they say: the stream costs the frame a fifth of a millisecond in one frame of six, nothing to move off it.
       Show's own wait is the copy's first build (the game files, as 2f found); with a copy kept it is a few
       milliseconds, so what a player waits for after Show is the zone: none when it is kept (3d-2), its load when not.
4. **Commands:** management commands (switch character, camp, quit) to any box over the mesh; slash commands and
   keys; then lockstep movement, input and UI actions. In progress. Pieces, each with its tests:
   - 4a, the command message and typed lines. Built, not yet checked live:
     - `Kind::Command` (display to box, on the box's topic; `net::box::Command`, `encode_command`): the display's own
       sequence per box (`BoxCopies::send_command`; the box runs a command once, and drops one no newer than the
       last; a new display counts from 1 again, `display_changed`), the zone generation of the attached copy (the box
       drops a command of another zone), a kind (`Line`) and up to 2,048 bytes of text (cut there).
     - The box runs a command only while attached (`BoxLogin::run_display_command`), a line as a window runs a typed
       one (`GameConnection::send_command`: the plugins' and scripts' commands first, then the game's). What it says
       comes back as its chat lines (3c).
     - The window: every line through its `submit_chat` (the chat input, the Lua windows' lines) while a box is shown
       goes to the box (since 2026-12-20; it used to be split here by `box_line_home`, which the box now applies and
       sends the display's lines back: "Every line runs in the box" above); a display line runs on the shown copy (the window's
       hooks, then `client_command`, which the copy is given while shown), its replies kept apart for the chat
       windows (the copy's own chat is let go of); a box line is sent, or refused until the copy is the frame's.
     - Hot buttons and socials run their lines on the actions window's own path (pauses, Lua socials): with 4c.
   - 4b, management commands over the link, attached or not. The first part built, not yet checked live:
     - `CommandKind` Quit, Camp (to character select, and it stays), EnterCharacter (the text names it: entered at
       character select, or camped out first when another plays; nothing when it plays that one). The box runs them
       attached or not and in any zone (`BoxLogin::run_management_command`), each once by the same sequence as lines;
       the display sends them to any box it added (`BoxCopies::send_management`; a line stays `send_command`'s).
     - A camp to character select ends in a new connection on the same ticket, as the window's `camp_finished`
       (`BoxLogin::start_connection`); it enters only a character waiting from EnterCharacter, so a typed /camp
       stays at character select. What was built over the last connection goes with it: the body's hooks and player
       (`BoxBody::reset`), the session's dialogs, and the stock windows' state, made anew (found live: entering again
       after a camp crashed in the stock windows' frame; the test now runs with the box's automation). The stream's zone generation goes on rising across it (`generation_base_`), so a
       display's copy never takes the new connection's for old ones.
     - The box's status says `camping` while it camps (a window's too), counted as in the world by the launch.
     - The launch (Modern): Close and Close all reach a linked box at once over the link (the command file stays for
       one the window does not reach); a linked box in the world has Camp, one at character select whose entry names
       a character has Enter world (`hs.BoxLaunchDo("camp" | "enter", i)`; the rows' `linked` and `setCharacter`). The
       Gamepad pack's launch (the Box Set window and the login screen's launch page) has both on RT, for the row
       focused, named in its hints.
     - A shown box that leaves the world, or whose status names another character, is let go of by the window.
     - Dropped (the user, 2026-12-19): choosing another character per entry in the launch, and switching many at
       once. A box enters its entry's character; to play another, the entry is changed in the set (its Characters
       tab), then Camp and Enter world. Left: character select drawn from a box.
   - 4b as proposed: quit (in the world, /exit), camp to
     character select, enter character X. The launcher's Quit for a headless row goes over the link (the command file
     stays for a box the display has not added). Then switching characters ("Character select and switching
     characters").
     - Found live (2026-12-19): Close in the launcher took about half a minute to end a box: a box asked to quit in
       the world camped to the desktop (as a box window's close does), saying In the world meanwhile. Decided: a box
       asked to quit in the world does /exit (`BoxLogin::quit`), and ends once its connection is closed; only where
       /exit is refused (the interface locked) it camps. A box now also ends on /quit or /exit typed in it (a script's,
       or a line from the display), as a window does. A box window's close still camps.
   - 4c, the keys that act (target, attack, sit, a hot button's line, social, ability or spell gem) as typed actions, the zone
     generation checked; the display shows one as pending until the stream confirms it. Built, not yet checked live
     ("Where a key acts"):
     - `CommandKind` Key {command}, Target {spawn}, HotButton {bar, page, button} (`Command::values`); gameplay
       commands, as a line: attached, in their zone, once.
     - `app/character_keys.h`: the character keys, the window's `key_command` and the box alike (the window keeps
       auto attack's red con tip and its turn to the target; a box toggles).
     - The display: `follow_box_player` sends each press by its category; the hot bars' clicks go as HotButton
       (a right click is refused). The mouse wheel zooms its camera, as in play.
     - A cast shows on the display: the own state carries the box's cast and spell timers (Messages, "Own state").
       A spell gem's left click (the Lua window's `hs.SpellGemClick`, the ImGui bar) goes to the box as the gem's key
       (`UiHost::box_key`); forgetting or memorizing from the gems is refused until 4e.
     - A box loads its character's hot buttons (hotbuttons.ini: bars, socials, the Actions window's buttons) at each
       zone-in, as a window does, and saves their changes; before, its bars were empty. A HotButton command carries
       the button as the display shows it (`ActionsUi::hot_button_spec`), which the box keeps there before pressing.
       Not yet: a change made in the box (a script's `/hotbutton`) reaches the display's bars only at its next attach.
     - The mock server program (tests/mock_server/README.md) supports what this step is checked with: Tab-cyclable
       NPCs, a `/who` answer, a cast's end (OP_ManaChange after the spell's cast time), and a cleric (`--class`) whose first gem casts.
     - Not yet: a pending mark until the stream confirms; the box turning to its target on auto attack; duck, use,
       clicks in the world; the Actions window's buttons (`run_button`).
   - 4d, the display moves the body while its player does ("Who moves the body"; decided 2026-12-20 in place of
     lockstep). Built, not yet checked live:
     - `Kind::Motion` (display to box, its own count, the copy's zone generation) with `MotionEvent`s; the own state's
       `box_moves` and `body_resets`.
     - The display: `begin_box_drive` on a movement key or mouse look, `update_player`'s own steps with the copy
       (`capture_motion` around the movement update keeps what it would send), `send_box_motion` (only on a change,
       else a 100 ms keep-alive), `end_box_drive` at rest or when the box takes the body.
     - The box: `BoxBody::apply_motion` (events, then `PlayerStep::report`), its own steps skipped meanwhile; the
       server's placements (respawn, motion correction), which the box did not take before.
     - Not checked: the box's movers keeping the body (the mock has no group to /follow), mounts and boats while the
       display moves the body.
   - 4e, the UI windows' actions. In part: spawn clicks and the ground's drop are built (`WorldClick`, "World
     clicks while a box is shown" above), and doors and ground objects; placed items and ladders are not.
     Decided 2026-12-20: most of it goes to step 5 instead (the windows where the
     player acts on the character's things run in the box and are drawn remotely: "Which windows are the box's").
     What stays in 4e is what crosses from the display's world to the box: the cursor item dropped or given, clicks
     on spawns, doors, objects and corpses, and the map's target and walk commands, as typed actions.
   - A typed line's home (decided 2026-12-19): the display's own commands (its windows, the display, sound and mouse
     settings, camera, UI skin, the `/debug_*` ones: what `ClientApp::client_command` and the window's handlers
     answer) run on the display; every other line (chat, the game's commands, plugin and script commands) goes to the
     box. Of the window's handlers, those that change what the box acts on go to the box too: `/xtarget` (its slots
     and their packets) and `/hotbutton` (the character's hot buttons).
   - Settings the box acts on (proposed): the box is the record of its character's settings, as of its state. The
     display-only ones (graphics, sound, fonts, chat windows, camera, mouse, the map, the layout, the buff timers'
     look) stay the display's. The game options the box decides with (`game::ClientOption`'s auto stand and duck,
     loot no-drop, fast drop, trade with, anonymous and roleplay, guild invites, kick requests, the confirmations;
     target group buff, inspect others; hot buttons and socials) are never written by the display: it sends the box
     a set-option command, the box applies it (with any packet it sends) and saves it in its own files, and the
     display's copy hears the new value back. Two processes writing the same file would also lose each other's
     changes. Settled 2026-12-20 another way: the Options window is the box's (step 5), the character's options set
     there on its own connection, the machine's mirrored from the display (app/box_options.h); the slash commands
     that set them (`/lootnodrop`, `/fastdrop`, `/anon`) are the game's and run in the box with every line.
5. **Remote windows** (script and plugin windows, and the game's windows where the player acts: "Which windows are
   the box's"). Pulled ahead of 4e (2026-12-20). Largely done: the spike's pieces 1 to 4 (the box's UI, its frames
   over netImgui, drawn and worked on the display), then the box owning every window but the map, chat and the
   display's own (the HUD, the EQ menu and Options too), the box's requests of its display (`DisplayRequest`), the
   options mirror, the box's own UiHost hooks, and the checks that keep the split right (the bullets under "Which
   windows are the box's", from "Piece 3 as written"). Open: piece 5's live measure of a click's latency; the 3D
   previews and Lua Social's web (a named picture the display renders); E3's windows tried live (the scripts' and
   plugins' ImGui windows are in the box's frames since 2026-12-20, checked with a script's mq.imgui window); the
   gamepad pack's windows; a pack-wide setting a box window sets kept; the gaps in docs/todo.md.
6. **Data shared between boxes:** flat collision, and the game files (the spell table first) in the shared cache:
   about 62 MB per box process today (2f). First measure each table's share; needs 1a's `smaps` for collision.
   Independent of step 7. Not started.
7. **The display as launcher,** the played character a box, character select drawn from a box. Not started. It is
   what lets a window that played its own character show a box and come back to it: today such a window refuses to
   show one (`ClientApp::cannot_show_box`), and hiding a box returns to the login screen. Discussed 2026-12-20: the
   window's own character parked (not drawn, still running) while a box is shown, by splitting `ClientApp` into the
   window and the sessions it shows ("A window that plays shows a box (step 7)", with the inventory of its state and
   the steps). Last, as a project of its own: the rest of the box work is finished, tested on a live server and
   merged to `main` first, then verified there; the split starts from `main` after that.

## Prior work

Another contributor's mostly working version, in a repository of its own, may be available. It is a guide, not a
source: each piece is reviewed against this design and built here, from scratch if need be, with their approach
taken, changed or avoided on its merits. Record each piece reviewed here.

Reviewed: their design pages (the design reference, the operator guide, the drive plan and the crew review) and
their code: the `headless` branch of andude2/hailstone-client at 96aec9da, and again at 9d80b664 after it merged
this repository's `main` (its box does no melee and stops `/follow` instead of running it). It shares this
repository's first commit (3fdabc8a); the headless work is about 24,000 added lines over `main`. The pieces worth
taking are below; the rest (parking the played character, the frozen control lease, the separate crew supervisor,
drive files for discovery, their plugin ABI table) does not fit this design. Nothing is merged or cherry-picked
from their branch: a piece is ported by applying its diff to a new branch (AGENTS.md).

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
