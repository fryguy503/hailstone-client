# Hailstone server support

Hailstone works on any EQEmu server as is. A server can add the following features:

- **sending the server's client files**: Hailstone downloads what the owner puts in `client_files/` at the first
  zone-in of a login, with no web server (below): spells, strings, zones, models, and the server's own plugins and
  Lua scripts with the `hailstone.cfg` that sets their rules;
- **guild invitations across zones**: EQEmu's `/guildinvite` only reaches a player in the inviter's zone (anyone
  else gets "Prospective guild member ... must be in zone"); with the script it reaches any zone;
- **declined group invitations reaching the inviter**: see [below](#declined-group-invitations);
- **quest givers in the Find window**: besides the merchants, bankers and trainers it lists on any server, the
  Find window lists the NPCs that have quests (below);
- **zone connections for the map's zone finder**: every zone point the server's expansion and content flags allow,
  so the World view can route between zones the player has not visited (below);
- **exact group and pet vitals** show current and maximum values for members and pets in the same zone (off by default).
- **Beacon pings** relay same-zone markers between group and raid members with pings enabled.

This folder uses a Lua quest script: no C++ changes, rebuild or opcode edits. It runs next to the
server's own quests (Perl or Lua) without replacing any. Tested on EQEmu 23.10.3 with the PEQ quests.

A server built for Hailstone (Hailstorm) feeds game data and its policy from its database instead; see
[Hailstorm servers](#hailstorm-servers). Nothing in that section applies to a stock EQEmu server.

#### Declined group invitations

A RoF2 client that declines sends OP_CancelInvite (0x2a50), which stock EQEmu maps to nothing, so the inviter is
never told. The script passes it on (`group_declines`):

- to an inviter in the same zone, the packet itself (the client prints "%1 rejects your offer to join the group."
  and the other refusals);
- otherwise, the same line as text.

It works for any RoF2 client. EQEmu's Lua cannot tell whether the named player really invited the sender, so at
most 5 declines a sender in 10 s are passed on.

## Install

```sh
python3 server/install.py <server dir>      # the folder with eqemu_config.json
```

Then restart the zones (or `#reloadquest`).

- The script copies `quests/` to `<server dir>/hailstone/quests` and adds it to `quest_paths` in
  `eqemu_config.json`, after the server's own quests.
- `install.py <server dir> --remove` undoes it.
- The edited `eqemu_config.json` keeps its permissions (it holds the database password) and, when the script runs as
  root, its owner.

**By hand**, or on servers too old for `quest_paths`: copy `quests/global/encounters/hailstone.lua` into the
server's `quests/global/encounters/`, and add this line to its `quests/global/script_init.lua` (create it if needed):

```lua
eq.load_encounter("hailstone")
```

Nothing else is needed.

## Plugins, scripts and the rules: `hailstone.cfg`

```
client_files/
  hailstone.cfg          the rules (example: hailstone.cfg.example in this folder)
  spells_us.txt ...      files the server makes (export_client_files), and zones, models ...
  assets/                more of those, if you prefer them in a folder
  scripts/               the server's Lua scripts (MacroQuest's mq module)
  plugins/<platform>/    the server's compiled plugins: windows-x64, linux-x64, macos-arm64 ...
```

- **With a `hailstone.cfg`** the server's own scripts and plugins always run on its players' clients, with every
  capability. Plugins load by themselves and players cannot unload them. `[scripts] run` starts scripts at each
  zone-in. The player's own scripts, plugins and asset files run only as far as the file allows.
- **Without one** (plain EQEmu, or this script without the file) the client sets no rules: players run what they like.

### Deny Hailstone access

Set the following in `client_files/hailstone.cfg`, and leave the script's `enabled` and `client_files` settings at 1
(the defaults; see Settings below): the client reads it from the files the script sends.

```ini
[client]
deny = on
```

When Hailstone receives this setting during the first zone-in, it disconnects before completing entry and shows
“This server does not allow Hailstone. Please contact the server owner.” The default is `deny = off`.
This check relies on successful policy delivery and an up-to-date, unmodified Hailstone client.

### Vanilla maps

Set `[map] vanilla = on` in `client_files/hailstone.cfg` to show only the map background: no labels, player or
group marks, pins, routes, paths, target overlays, plugin marks or add-on overlays. The minimap's ring, north marker,
zoom controls and clock stay visible, and Find, TargetPath and map panning keep working.

This is a client-side, advisory rule. A modified client can ignore it. It locks vanilla mode on without changing the
player's saved `/mapfilter vanilla` choice; without the rule, or with `vanilla = off`, that choice decides.

### Automation controls

Set these keys in `client_files/hailstone.cfg` to disable Ability Book autoskill and Lua socials.

```ini
[abilities]
autoskill = off

[socials]
mode = off
faces = off
```

`autoskill = off` stops automatic ability use from the Ability Book. Players can still use abilities manually.
`mode = off` blocks Lua social presses. Ordinary command socials still work, and the Lua Social editor can still
preview commands in a dry run without sending them. `faces = off` also disables Lua button faces, which can
otherwise read game state even with `mode = off`.

See the full policy settings in the [plugin and scripting guide](../docs/plugins.md) and the sample in
[`hailstone.cfg.example`](hailstone.cfg.example).

Run `hailstone_check client_files/` to see the policy, warnings about unknown settings, and any files a client
will refuse. The checker is built with the client. Players get changes at their next login.

### In-game Server Management

Server Management is off by default. To enable it, set `server_management = 1` in the encounter's settings or set
the `hailstone:server_management` data bucket to `1`. Client file delivery must be enabled. Eligible GMs can then open
**Server Management** from the built-in Modern menu or with `/servermanagement`. The encounter checks account
status on every read and save. The default is 200. Set `[management] min_status` in `client_files/hailstone.cfg`
to change it. A value outside 1–32767 disables management access until corrected on disk.

Search the **Stock (RoF2)**, **Extended**, and **Add-on** command lists by name or alias. A rule can inherit the
server's policy, allow the command, block it, or require a minimum EQEmu GM account status. The **Add-on** list
updates as plugins and Lua scripts register commands on the GM's client. Commands explicitly named in the policy
also appear while the add-on is unloaded. These are advisory rules for Hailstone commands. Enforce gameplay
restrictions on the server. Set the message players get for a blocked command in the Commands
page. The window also edits the server's add-on rules, script and plugin permissions, Lua socials, assets, web
hosts, Hailstone access, and gameplay settings. Review changes before saving. The server keeps custom sections and
untouched settings in the file. Command list edits preserve the spelling of retained entries. The editor warns
if your policy restricts `/camp`, `/quit`, `/exit`, or `/servermanagement`. Creating the first file through this
editor retains the server's pre-existing script, plugin, and Lua social defaults.

Under **Client & gameplay**, set **Client Fast Camp** to **Off** to require the normal countdown for the
client's own logout. This saves `[camping] client_fast_camp = off` in `client_files/hailstone.cfg`.
Server-controlled Fast Camp offers can still be handled by an add-on. The setting defaults to **On**.

Under **QoL**, turn off any of the features on players' QoL options tab (NPC level and class, spell slot details,
NPCs and the target line on the map, map clicks). Each saves a `[qol]` key in `client_files/hailstone.cfg` and
defaults to **On**. Players see "Off on this server" on that row, and keep their own choice for other servers.

Use **TLO access** to set which top-level objects can be looked up by name. The rules cover the player's own
`${...}` text, hotkeys and Lua socials as well as scripts and add-ons. A blocked lookup reads as `NULL` (`nil` in
Lua), and the client says once in chat, per script or plugin and root, that the server blocks it. These rules are
advisory, not access control: blocking a root does not block other routes to the same data, such as `${Me.Pet}`
with `Pet` blocked, `${Group.Member[...]}`, `mq.getAllSpawns()` or a plugin's bulk reads. Enforce real
restrictions on the server. Search built-in
objects or add-on objects registered on the GM's client. A configured add-on name remains editable after its
provider unloads or before it registers. Each rule can inherit the default, allow the root, or deny it.
The default allows all TLOs. Under **Add-ons**, use **Review TLOs** to check a release's required and suggested
roots against the draft policy. Use **Grant** on an individual root to let that managed add-on use it even when
the server denies it globally. Older manifests can show **Unknown** and remain eligible under the add-on policy.
The [TLO policy guide](../docs/plugins.md#tlo-access-policy) describes the file format and the limits of these rules.

The editor can stay open while you review. Writes compare the revision opened by the GM before modifying the file.
If the policy changes or the server loses its snapshot, choose **Reload policy** in the window. It keeps your draft
and asks you to resolve any settings that changed on the server before you save. During a zone transfer, the window
pauses and reloads the policy in the destination zone if that zone grants the same character access.
Successful saves carry a revision in the file's first comment and keep the previous bytes and editor metadata in
`client_files/.hailstone-admin-history/`. The dot-prefixed directory is server-only. All backups are kept by default.
Set `server_management_history` in the encounter or its data bucket to a positive number to keep that many recognized
backup pairs. Pruning runs after a successful save and checks the audit and config revision tags in each pair.
To restore a revision, copy the relevant previous file to `hailstone.cfg` and reload the encounter so zones relist it.
For a backup whose metadata says `previous_existed=false`, move the active
`hailstone.cfg` out of `client_files/` before reloading to restore the server's original defaults. Keep the
client files directory shared across zone processes if they run on separate hosts. The server account that runs the
zone process needs permission to write the file, create the lock and history directories, and replace the file.
The editor reports a save lock as stale after 15 minutes. If a stopped zone leaves
`client_files/.hailstone-admin-lock` behind, remove the directory and its `owner` marker after confirming that
no zone is writing policy. The editor supports configurations up to 16 KiB. Larger files can still be managed on disk.

Existing players receive the new policy on their next login. Setting `[client] deny = on` or raising the minimum
above your own status can require editing the file on disk to regain access. The client-side command policy is
described in the [plugin and scripting guide](../docs/plugins.md#command-policy).

## Settings

The settings are at the top of `hailstone.lua`. Any can be overridden live with a data bucket `hailstone:<name>`
(`#databuckets`). Each zone reads a bucket at most every 10 seconds (each read is a database query), and at once
after `#reloadquest`.

| Setting | Default | |
|---|---|---|
| `enabled` | 1 | answer at all (0: no request is answered, `client_files/` included, and the zone does not list or hash it at start) |
| `guild_invites_world` | 1 | `/guildinvite` reaches Hailstone players in other zones |
| `client_files` | 1 | send `client_files/` to Hailstone clients (0: they get an empty list) |
| `server_management` | 0 | enable the in-game policy editor for eligible GMs (set to 1 to enable) |
| `server_management_history` | 0 | number of recognized backup pairs to keep (0: keep all) |
| `group_declines` | 1 | tell the inviter when a RoF2 client declines a group invitation |
| `group_vitals` | 0 | send exact group and pet vitals in the same zone (set to 1 to enable) |
| `pings` | 1 | offer the same-zone Beacon relay (set to 0 for readable chat calls only) |
| `files_rescan` | 300 | seconds the `client_files/` list is kept before a player's request looks at the folder again (never under 30) |
| `files_chunks_per_second` | 768 | file pieces (32 KB each) one player is sent in a second; more wait their turn (0: no limit) |
| `files_chunks_per_second_zone` | 1024 | file pieces all of the zone's players together are sent in a second; more wait their turn (0: no limit) |
| `quest_npcs` | 1 | tell Hailstone's Find window which of the zone's NPCs have quests (0: say nothing) |
| `zone_links` | 1 | send how the zones connect, for the map's zone finder (0: never answered; see note) |

With `zone_links` 0, players' clients learn the zone lines of the zones they visit.

## Client files

Put the files players need in `client_files/` in the server folder (beside `eqemu_config.json`). Lay them out as in
a game install folder: `spells_us.txt`, `Resources/SkillCaps.txt`, `commons.s3d` ...

Run EQEmu's `export_client_files` for `spells_us.txt`, `dbstr_us.txt`, `SkillCaps.txt` and `BaseData.txt` (the last
two go in `Resources/`), so they match the database.

- Names starting with `.` are not sent.
- On a Windows server, names with characters outside ASCII are not sent (EQEmu's Lua cannot open them); the zone's
  log names each one.
- `client_files` may be a link to a folder elsewhere.
- When a zone lists no files at all (the folder is missing, empty or cannot be read), its log says so once, until
  files are listed again.
- The client refuses programs and scripts (`.exe`, `.dll`, `.lua` ...) outside `scripts/` (Lua) and `plugins/`
  (each platform's libraries). Versioned libraries such as `libdemo.so.1.2` are refused everywhere in server files.

#### Hashing and rescans

A zone hashes the folder (SHA-256) when it starts, keeping the hashes in `client_files/.hailstone-cache` by size and
time so only new or changed files are hashed again.

One zone hashes at a time:

- A zone with files to hash first makes the folder `client_files/.hailstone-lock` (its start time and name in
  `owner`).
- Another zone that finds it waits, a second at a time, then takes the hashes the first wrote to the cache and
  hashes only what is still missing, so a server starting all its zones at once hashes a new folder once.
- A zone that already has a list keeps it while another hashes, rather than wait in the middle of a player's request.
- A lock older than 15 minutes, or one with no owner after 10 seconds, is a stopped zone's: it is removed with a line
  in the log. After waiting five minutes a zone hashes anyway. Deleting `.hailstone-lock` by hand is safe.

When a client asks and the list is older than `files_rescan` (5 minutes), the zone looks again. Looking runs `find`
and `sha256sum` and holds the zone while they run, so it happens at most that often and never more than every 30 s.

Adding or changing files needs no restart: players who zone in get them within five minutes, or at once after
`#reloadquest`. The first start after adding a large folder takes a few seconds per gigabyte.

#### Files changed in place

A file changed in place within those five minutes is not sent with its old hash:

- The first time any player asks for a file's first piece, the zone looks at its size and modification time (one
  `find`; on Windows the size only, as a PowerShell start per file would be too slow).
- At every piece, it checks the size of the file it has open.
- That first look is made once per file, for all players, until the zone next makes the list (`files_rescan`), so a
  later rewrite that keeps the size goes unnoticed until then.

A change makes the zone hash the folder again (at most every 30 s) and tells the client, which lists the files again;
until then every request for that file is told the same.

A file changed on Windows without changing its size can still go with its old hash until the next listing. The client
then finds the hash wrong and keeps its old files until the next login.

#### Commands the hashing uses

The hashing uses `find`, `xargs` and `sha256sum` (GNU, as on any Linux server or the Docker images), and on Windows
PowerShell's `Get-FileHash`. The Windows commands are not tested yet. The script also removes and renames its
scratch files through them (EQEmu's Lua has no `os.remove` or `os.rename`).

#### Downloading

Hailstone asks at the first zone-in of each login and holds the zone-in ("Downloading server files" on the loading
screen) until what changed has come.

The zone they enter sends the files a 32 KB piece at a time as the client asks (`OP_HsFilesRequest` 0x1434,
`OP_HsFiles` 0x1435; layout in the client's `src/net/server_files_packets.h`). It keeps up to eight files open, so
players fetching different files do not make it reopen them at every piece. The script answers the list and the
settings request in the event itself, not later from a timer: a client that gets the zone's later answers without them
takes it that there is no script, and does not wait (`GameConnection::probe_server_script`).

Rate limits:

- One player may ask for `files_chunks_per_second` pieces a second (768, 24 MB/s), above the about 16 MB/s one
  download was measured at.
- All of a zone's players together may ask for `files_chunks_per_second_zone` (1024, 32 MB/s): two first downloads at
  once each get about the measured rate; three or more share it.
- A client asking faster than that has its requests wait, up to 64 of them.
- While any wait, players are served in turn, as requests come (while the zone's limit has room that second) and on
  a 100 ms timer (`eq.set_timer` on the script's encounter).
- What waits for a player who leaves the zone is dropped; the client asks again for a piece that does not come.

EQEmu keeps every piece it sent until the client acknowledges it, for up to 30 seconds, and a quest script cannot see
those acknowledgements. A modified client that never acknowledges makes the zone hold what the limits let through in
30 seconds: at the defaults at most about 1 GB however many characters it uses (about 0.7 GB for one). On a small
host, lower `files_chunks_per_second_zone` to hold less, at the cost of slower first downloads.

#### Request limits

Every Hailstone request is limited per character before the zone does any work for it:

| Request | Limit |
|---|---|
| whole file lists | eight a minute |
| guild packets | ten in 10 seconds (a malformed one counts too) |
| settings requests | five in 10 seconds (a malformed one counts too) |
| group declines | five in 10 seconds |
| Beacon pings | three sends in eight seconds per character, including malformed attempts. Changing subscriptions keeps this limit |
| file piece requests | twice what the two limits above let a player be sent in a second, plus the 64 that may wait (at least 2112 a second) |

Counting malformed requests keeps a flood of them out of the log. An honest client asks for each file piece once
(again for a lost one), for the file list once a login (again if it changes meanwhile, at most three times), and for
the guild hello and the settings once a zone-in; it sends invitations and declines only when the player acts. What is
over the limit is dropped, with one line in the zone's log.

A first download of a gigabyte took about 70 seconds in a test; a player who has the files only gets the list. Compressing
the files would not help: EQEmu already compresses the zone stream (`Network:CompressZoneStream`), and zone and model
archives are compressed inside.

## Quest givers in the Find window

The Find window asks once a zone, the first time a player opens it there (`OP_HsQuestNpcsRequest` 0x1436). The
script answers with the names of the zone's NPCs that have quests (`OP_HsQuestNpcs` 0x1437; layout in the client's
`src/net/quest_npc_packets.h`).

An NPC has quests when its own quest file handles `EVENT_ITEM` / `event_trade` (it takes hand-ins) or `EVENT_SAY` /
`event_say` (it talks). The file is found as EQEmu finds it:

- `quests/<zone>/v<version>/`, then `quests/<zone>/`, then `quests/global/`;
- by NPC id, name, or name_id;
- `.lua` or `.pl`;
- each folder of `quest_paths` in turn.

The `default` scripts and `global_npc` are left out, since they run for every NPC; so is a handler a Perl plugin or
an encounter adds at run time. The NPCs are those in the zone's spawn tables for its version (one query) and those
alive when the list is made (spawned by scripts).

The list is made once per zone process, at the first request, and kept (a few KB); the zone's log says how many NPCs
it looked at and how long it took. `#reloadquest` makes it again.

Each character may ask three times in 10 seconds; more are dropped. Set `quest_npcs` to 0 to keep which NPCs are
scripted to yourself.

## How it works

The client sends its requests on custom opcodes that no server's opcode table lists:

| Request | Opcode | Hailstone 0.7.0 and older |
|---|---|---|
| settings request | 0x1432 | 0x1424 |
| files (`OP_HsFilesRequest`) | 0x1434 | 0x1426 |
| guild invitation | 0x1430 | 0x1422 |
| quest NPCs | 0x1436 | |
| zone links | 0x1438 | |
| Server Management | 0x143a | |
| group and pet vitals | 0x143c | |
| Beacon pings | 0x1447 | |

So the zone passes them to the `event_unhandled_opcode` quest event, and the script replies with raw packets.
Server Management replies on 0x143b, with bit 1 of the settings reply advertising availability to an eligible
account. Bit 2 adds the receiving player's numeric account status for GM command rules.
The [client packet definitions](../src/net/server_management_packets.h) document bounded snapshots and typed edits.

Hailstone 0.7.0 and older send the same requests 0x0e lower (last column); the script answers those too, so
updating the script first leaves older clients working. (On Project Triune's server 0x1422 is its own opcode, so
those older clients get no cross-zone guild invitations there.)

The script registers that event through an encounter loaded from `global/script_init.lua`, which EQEmu runs from
every quest folder, so the server's own `global_player` scripts keep running.

## Hailstorm servers

Hailstorm is an EQEmu fork built for Hailstone. It answers most of the requests above in its own code, and it sends
some of what a stock server leaves to files from its database, while playing. None of this changes what happens on
a stock EQEmu server, with or without this script.

#### The handshake and its capability bits

Hailstone always puts a hello in OP_SendLoginInfo (bytes 128-175; [login](../docs/protocol/login.md), "The Hailstone
handshake"). A Hailstorm world answers with OP_HailstoneHandshake (0x143f) and its capability bits. A stock EQEmu
world, and this script, never answer it, so the client never sees a bit set.

| Bit | Feature | With it | Without it |
|---|---|---|---|
| 0 | content feed | game data from the server (table below) over OP_HailstoneContentRequest 0x1440 / OP_HailstoneContent 0x1441 | the game folder's files and `client_files/` alone |
| 1 | server policy | the client policy from the feed's domain 6, and the settings and account status pushed as OP_HailstoneSession (0x1442) | `client_files/hailstone.cfg`, and the settings asked for with 0x1432 as above |
| 2 | live AA table | a reset (OP_HailstoneContent kind 5) clears the AA window's table and the zone sends it again | RoF2's AA table: filled once, nothing removed |

The client sets all three in its hello. Each is on only when the world's answer sets it too. They are decided at
the login's first handshake. A later handshake without a bit (a world restarted with the feed off) turns that
feature off for the rest of the session. Without bit 0 the client sends no OP_HailstoneContentRequest; without bit
1 it ignores 0x1442 and asks for the settings as above.

#### What the feed carries (bit 0)

The fed rows lie over the files of the game folder and `client_files/`. Most deleted rows give the file's back;
the last column says what each domain does.

| Domain | Replaces | A deleted row |
|---|---|---|
| 1 strings | `dbstr_us.txt` rows | the file's text |
| 2 spells | `spells_us.txt` records | the file's record |
| 3 base data | `Resources/BaseData.txt` rows | the file's row |
| 4 skill caps | `Resources/SkillCaps.txt` rows | the file's row |
| 5 zones | the zone names and expansion of the client's zone table | the table's names |
| 6 policy | `client_files/hailstone.cfg` (only with bit 1, below) | the server sets no policy; `hailstone.cfg` does not take over (below) |
| 7 kit categories | the Fellowship window's campsite categories (`Resources/campsitecategories.txt`) | the category is gone; the file's categories return only when none are left |

The client syncs at login, before entering the world ("Updating game data" on the loading screen), and again in a
zone when the server says its content changed. With a saved server profile it keeps what it received in
`servers/<profile>/content/feed.bin`, so the next login fetches only what changed. A failed sync keeps what the
cache and the files have, and the game goes on. The layout and the rules are in
[content feed](../docs/protocol/content-feed.md).

#### The policy and the session (bit 1)

- The rules are taken from the fed policy (the server's `hs_client_policy`, in `hailstone.cfg`'s form) instead of
  a `hailstone.cfg` among the server's files, which is not read. A policy change reaches players' clients live,
  without a zone change.
- `[client] deny` is not applied from the fed policy; a Hailstorm world turns an old build away at character select
  instead.
- Before the first zone-in the rules are still the last login's `hailstone.cfg`, so keep a current copy in
  `client_files/` (Hailstorm's `policy:export --client`). It is also the policy of a Hailstone build without bit 1.
- When the first sync fails and the client holds no fed policy, the server's files decide, with a warning in the log.
- A server that stops feeding the policy (`hs_client_policy` cleared, so the row is deleted) sets no policy at all
  once this login's sync has confirmed it: the client runs as with a server without a `hailstone.cfg`, and the
  `hailstone.cfg` in `client_files/` does not take over. To keep the server's rules, keep a policy in
  `hs_client_policy`.
- OP_HailstoneSession replaces the settings answer: the client never sends 0x1432. The account status it carries
  holds until the next one, also through zone changes, instead of lapsing after 60 seconds.

#### What stays file-based

- The game folder's own files (models, zones, sounds, `eqstr_us.txt` ...), and the file's rows for any key of a fed
  domain the server sends no row for.
- `client_files/` and its download (0x1434 / 0x1435): zones, models, the server's own scripts and plugins. With bit
  1, the file list still says which scripts and plugins are the server's own.
- OP_ZoneEntry and the world login still carry the checksums of the game folder's `spells_us.txt`, `SkillCaps.txt`
  and `BaseData.txt`; Hailstorm ignores them for a feed client.
- The other features on this page need nothing new in the client. Quest NPCs, zone links, group vitals, Server
  Management (0x143a / 0x143b) and add-on messages use the same opcodes on both kinds of server. Hailstorm answers
  the guild hello (0x1430) without the cross-zone bit, so the client keeps to EQEmu's own guild packets, which
  Hailstorm carries across zones itself.

#### Stock EQEmu servers

A stock EQEmu world sends no handshake. The client then sends no feed request, ignores 0x1441 and 0x1442 as it does
any opcode it does not know, reads only the header of its content cache (never the rows) and never writes it, and
takes its policy, settings and data as the rest of this page describes.

## Beacon pings

The encounter offers the relay by default. Set `pings = 0` or the `hailstone:pings` data bucket to `0`
to stop offering it. Clients learn about support at zone-in. The relay needs no EQEmu core changes.
Clients with Beacon enabled subscribe automatically when grouped or raided and unsubscribe when solo.

The encounter checks sender identity and membership and relays a marker only to other subscribed players
in the same zone instance. Group pings within a raid stay in the sender's subgroup. Readable `[PING]`
lines still travel in ordinary group or raid chat. On zones without a relay only those lines are sent.
See the [packet format](../docs/protocol/session.md#beacon-group-and-raid-pings).

## Group and pet vitals

Set `group_vitals = 1` in the encounter or set the `hailstone:group_vitals` data bucket to `1`. Hailstone learns whether this feature is available when entering a zone. A client asks at most once per second while displaying an exact readout. The encounter accepts two requests per character per second to allow for delivery jitter.

Each reply covers other members of the requester's group in the same zone, their active pets, and the requester's active pet. The encounter uses the requester's raid subgroup when the raid Lua API exposes `GetGroupNumber`. It uses `GetPet()` for each owner and sends endurance values only for player characters. Stock percentages continue to work on any server. Servers with custom pet rosters can supply exact HP for additional pets in the same reply.

## Zone links

The map window's zone finder shows the way from one zone to another (docs/navigation.md "Zone atlas"). The client
asks once a session, the first time a player opens the map's World view (`OP_HsZoneLinksRequest` 0x1438), and gets
every pair of zones a zone point joins (`OP_HsZoneLinks` 0x1439; layout in the client's `src/net/zone_link_packets.h`).

The list is:

1. the `zone_points` rows of version 0 or -1 whose own row, source zone and target zone the server's expansion
   (`Expansion:CurrentExpansion`) and content flags allow, as EQEmu's `ContentFilterCriteria` filters them when a zone
   loads its zone points;
2. then the current expansion and the zones (version 0) the expansion and content flags allow.

The finder lists and routes through only those zones, so players see only the server's expansion.

It is built at the first request in each zone process (one query of the content database, one of `content_flags`)
and kept; `#reloadquest` builds it again. A character is answered at most twice a minute. A stock database gives
about 7 KB.

## Guild invitations across zones

The inviter's client sends `/guildinvite <name>` (or the guild window's Invite):

- as EQEmu's own `OP_GuildInvite` when the player is in its zone;
- otherwise as a custom guild packet (wire opcode 0x1430), once the zone has answered the client's hello after the
  zone-in.

The script then:

1. in the inviter's zone, makes EQEmu's checks with EQEmu's words: in a guild, the rank's invite permission
   (`guild_permissions`), the name is a character ("could not be found"), not in a guild, no invitation pending;
   then its own: an inviter invites at most five different players a minute (counted by the inviter's zone), since
   an invitation reaches any Hailstone player online as a prompt, and EQEmu's only reached the inviter's zone;
2. leaves the invitation in the data bucket `hailstone:guildinvite:<character id>` (20 s) and signals the
   character (`eq.cross_zone_signal_client_by_char_id`);
3. in the invitee's zone, sends the client the invitation (wire opcode 0x1431), which asks the usual
   question ("%1 is interested in having you join %2.", 10 s). A non-Hailstone invitee gets no invitation and the
   inviter gets EQEmu's "must be in zone". If no zone takes the invitation within 3 s the invitee is not online, and
   the inviter is told so;
4. on the answer (again the guild packet, in whatever zone the invitee is then), declines with EQEmu's words or puts
   the invitee in the guild with `eq.set_guild`, then sends the client the guild's rank permissions, rank names and
   roster as EQEmu does for a new member. (EQEmu forwards a join only to zones where world sees a guild member, so
   without this an invitee alone in its zone would not see guild chat until it zoned.)

Other clients, and Hailstone on a server without the script (or with `guild_invites_world` 0), keep EQEmu's
same-zone invitation. Both packets are 80 bytes: `{u32 magic; u16 version 1; u16 action; char name[64];
u32 guild id; u32 value}`; the actions are in `hailstone.lua` and `src/net/social_packets.h`.
