# To do

What is left before the client is feature complete, in working order. Each gap's details are in `docs/unknowns.md`; this list only orders them.

Tick an item when it is done and tested, and remove its row from `docs/unknowns.md` at the same time. Add new gaps to both.

Written 2026-10-28 from `docs/unknowns.md` and `docs/plan.md`.

## Road to 1.0

The steps are in `docs/plan.md` "Road to 1.0". This section maps items to steps; most are written out in the sections below. Tick them in both places.

### 0.8, freeze the surfaces

- [x] Lua 5.4.7 to 5.5.1: packs and add-on repositories fixed, the break in the changelog (8b43300, in 0.7.2-beta).
- [x] Check compatibility of the versioned UI names, public `mq` module members and C declarations against the
  current baseline (docs/ci.md). Keep additions possible.
- [x] Review `hs.*` across both packs and the `mq` module. Keep existing names and add checked calls in
  UI API 1.27. See [UI compatibility](ui-api.md#compatibility), [plugins](plugins.md) and the
  [script reference](scripting-reference.md) for the published surfaces and their limits.
- [x] **Plugin ABI: declare `HAILSTONE_PLUGIN_ABI` stable.**
  - Make the last breaking change, if any, first.
  - Write down how it grows after 1.0: new functions at the end of the tables, no changed layouts.
- [ ] **Remove the `nmsc` compatibility layer.**
  - [x] Remove the old plugin headers, exports and loader fallback (docs/plugins.md).
  - The `NMSC_*` environment variables (`core/env.h`) and CMake settings.
  - The saved window names renamed at start (`core/old_ui_settings`).
  - The rule about them in AGENTS.md.
- [x] Remove the client UI's old `eq` global. [Migrate existing files to `hs`](ui-api.md#data-and-actions).
- [ ] **Remove the older builds' fallbacks.**
  - [x] Capture chat filters and colours once and read `chat.ini` over Hailstone's saved defaults.
  - Unsorted character folders adopted per world (docs/layout.md).
- [x] **Add-on safety** ("Add-ons" and "Code health").
  - Wrap the plugin functions and tables passed to pack functions.
  - The arming delay on the client's own consent prompt.
  - The pack's consent window guarded from before its first draw.
  - `server_file_destination` refusing `.so.N` as `make_addon.py` does.
- [ ] Layer order: `net` and `assets` stop including `game/` headers ("Code health").
- [ ] Local-time calls outside `src/platform/` go through `platform::local_time` ("UI").

### 0.9, platforms and releases

- [ ] **Windows** ("Updates", "Add-ons", "Code health").
  - The updater run (WinHTTP, renaming the running `hailstone.exe`).
  - [x] Windows WebSocket and plugin loopback tests, including a ping during a large upload.
  - WebSocket connections through WinHTTP's asynchronous mode (`WINHTTP_FLAG_ASYNC`), so that a close ends the upgrade and a stuck send or receive at once, by the documented means.
  - Add-ons run.
  - The Lua review fixes built with MSVC under Wine.
  - The `path::string()` sweep, or the manifest recorded as required.
- [ ] A scripted release (packages, manifest, signature, upload), local or in CI ("Updates").
- [ ] Resumable downloads; the rollback's `kept-<time>/` folders cleaned up.
- [ ] Add-ons against the real GitHub (XeSS and FSR 4 are in the add-on index already).
- macOS is on hold until someone can test and maintain its releases; it stays a test build and does not block 1.0.

### 0.10, live play on stock EQEmu

- [x] **Write the checklist.** See [Stock client acceptance and soak](stock-acceptance.md).
  - Its own doc, played on the stock PEQ test server, both packs, a physical controller.
  - What a GM character can script goes in `tests/live/*.quest`, run by `tools/live_smoke.sh` (docs/ci.md "Live smoke
    tests"), which the nightly run plays: zoning, items, NPCs, combat and spells so far (spells with
    `HAILSTONE_LIVE_CASTER` set). Loot All, merchants, trades with players and the UCS reconnect need new
    `tools/quest_probe.h` steps first.
  - Built from the live items of "Combat and spells", "Movement", "Items and commerce", "Social and friends", "Navigation", "Item comparison", "Isometric camera" and "Check live".
- [ ] Play it and fix what it finds.
- [x] Live smoke scripts for combat and casting: spawn a mob, melee it, loot it; memorize, cast, buff and fade
  (`tests/live/combat.quest`, `spells.quest`; the `melee`, `memorize`, `cast`, `expect-buff`, `fade` and `click-off`
  steps of `tools/quest_probe.h`).
- [ ] Check directional shadow step (SPA 379) on moving platforms and near zone lines in live play ("Combat and spells").
- [ ] The collision radius, too wide for doorways ("Movement").
- [ ] Verify leave and follow-up requests in live play ("Adventures").
- [ ] UCS reconnection and a wrong chat key ("Items and commerce").

### 0.11, real estate

- [x] Placement modes, surface fit, item preview status, and placed NPC preview binding.
- [x] Item filters, Locate, storage from the cursor, placement from storage, item-specific context actions, and alternate-currency escrow.
- [x] Neighborhood voting and trophy windows when the server supplies their state.
- [x] Named housing layouts, restore of matching placed objects and undo through ordinary placement requests.
- [ ] Verify the original single-request bulk restore and its results with a housing server.
- [ ] Verify housing interactions live and complete the remaining permission and item-move checks in `docs/unknowns.md`.

### 0.12, memory and soak

- [ ] Character archives and the base cost ("Memory").
- [ ] Session-long caches evicting ("Code health"); freed appearances' texture slots are freed already ("Check live").
- [x] Minute-by-minute client sampling and a report for overlapping sessions (docs/stock-acceptance.md).
- [ ] An hour in a busy hub with zoning, and several clients on the shared asset cache.
- [ ] Golden-image tests for a few zones (docs/plan.md section 5).
- [x] Nightly performance scenes: a Release client's `--bench` in four zones in the viewer and logged in, each night's
  frame times and memory compared with the last seven (`tools/perf_track.py`, docs/ci.md "Nightly performance").
  - Open: a busy scene for the logged-in client (a hub with many spawns; it is timed wherever the character stands),
    and the history read once a few weeks of nights have built up, to tune the thresholds.

### 1.0 RC

- [ ] Bug fixes only; a known-issues page from what is left in `docs/unknowns.md` (its `player` rows: each entry
  there is tagged `player`, `server` or `trace`); the wiki and changelog.

### After 1.0

Not blocking 1.0:

- `/travel`, waypoints and the mesh editor.
- Levitation paths.
- Tactical queries for bots.
- Frame generation's pacing and 3x/4x.
- FSR's water mask.
- Zone flora rules.
- Shared GPU textures on Linux and past 16 clients.
- The MacroQuest alert lists and `/target next`.
- The "trace the original" rows that change nothing a player sees.

Server-dependent systems stock EQEmu never sends keep their live checks open past 1.0: shrouds and missions, LDoN, fellowships, guild banners, achievements, reward selection, evolving items.

## Spirit Shrouds and Monster Missions

- [x] Server-supplied form catalogs, stats and detail requests, character and observer form updates, shared-task template rows, shroud progress and Shroud Bank item recovery in both UI packs.
- [ ] Live acceptance on a RoF2 server with shroud forms and missions configured: zoning or relogging in a form, mission completion, withdrawing stored possessions.

## Server add-on policy

- [x] **Optional required/allow/block lists by GitHub repository.**
  - Named as owner/repo; bare names refused. Covers every kind the add-on manager installs.
  - Intact package identities, required autostart the player cannot stop, consent gates, active upscaler checks.
  - Off unless `[addons] enforce = on`.
- [x] Server add-ons warning with Retry for a required plugin or script that failed in the world (Modern, Gamepad, the client's own window; closable, no emergency stop). From fryguy503's PR #93.
- [ ] **Letting a required add-on run above `player_caps`** (asked for in PR #93).
  - Needs a load-time check that its files are the ones a signed manifest named.
  - The client keeps neither the signed manifest nor per-file signed hashes, so naming a repository grants no capabilities for now.
- [x] An add-on can ask for `InGame.cfg` lines, with the player's yes and choice of place (docs/addons.md "InGame.cfg lines").
  - [x] Live on Windows (MSVC, 2026-12-27): E3 installed, the login screen asked where its line goes, and adding it for every character and for one character both worked. E3 started in HSMono at world entry, from a server's own `InGame.cfg` that ran instead.
  - [ ] Not tried live: E3 seen starting from a line added this way, a line for one server, an update that changes the line, and Remove taking it out.
- [x] Minimum versions on required add-ons (`required = owner/repo:1.0.0-preview.4`, SemVer order, highest minimum wins, malformed = invalid policy). From fryguy503's PR #93.
- [x] **Decided at the zone-in by its own rules.**
  - The cached copy only informs the login screen.
  - Before the world shows, a problem refuses entry; once in, a failure warns once in chat and never disconnects.
  - Readiness and approvals cached by rules, approvals and running set; package hashes remembered by size and time.
- [x] Native plugin permission requests kept above the loading screen, tested in Modern and Gamepad.
- [ ] **Live acceptance.**
  - A first visit and a return visit; a policy fixed by the server.
  - Missing/refused/failed requirements at the zone-in and mid-session.
  - Both UI packs and controller input.
  - An upscaler allowed/blocked/updated, then restart.

## Launcher login

- [x] **One-use token authentication.**
  - Explicit tokens, native-style `patchme /ticket:`, environment/argument transports, endpoint selection.
  - Optional world/character entry and memory-only returned-token session sign-in.
- [ ] **Live launcher/server acceptance.**
  - Fresh, expired, consumed and refused tickets.
  - World restrictions; character entry.
  - Return to login and obtain a fresh ticket.
  - Patcher executable selection stays separate.

## 1. Gameplay a player will hit

### Legacy environmental particles

- [x] Explicit-position legacy particle switches drawn from server door records and the player's `spells.eff`/global sprites, waterfall cascades included.
- [x] **Live waterfall rendering acceptance.** Seen live in the Stonebrunt Mountains (effect-142 switches, doors 41 and 44). Open: the level gates of the second and third slots (tested with a level-69 character).
- [x] Connect the native day/night switch mode-2 rain-screen override (bRainScreen from the weather's fade).
- [ ] The legacy particle switches' one-second shutdown tail (unknowns.md).

### Server map ownership

- [x] Optional exclusive spawn-marker ownership, stock NPC overlay/Find suppression, shared UI metadata and native Find lifecycle guards.
- [ ] Live acceptance across tracking-class changes, GM state, zoning, policy retirement and real server Find replies in both UI packs.

### Modular interfaces

- [x] **Client-owned map overlays** (`hs.UI.map.RegisterOverlay`, docs/ui-api.md "Map overlays"): an add-on draws on
  the zone map and the minimap whichever copy of `map.lua`/`minimap.lua` draws the view, by priority and registration
  order, retired with its source.
- [ ] Live acceptance in both packs, and moving qol's target line onto the overlay API, after which qol keeps no
  `map.lua` copy of its own.
- [x] Generic owner-scoped method hooks with explicit exposure policies and protected callbacks.

- [x] Generic owner-scoped world nameplate canvas, bounded drawing and measurements, whole-caption claims, guarded physical clicks, automatic Lua addon activation and color widgets.
- [x] Native SDK registration for the shared world-caption canvas (scoped measurements, drawing, observed concealment fields).
- [x] Compiled add-ons can draw an overlay above a visible caption while preserving its layout and click area.
- [ ] Live acceptance of custom nameplate callbacks, scene depth, dense layouts, click/drag/focus handling, reloads and zoning.
- [x] Nameplate canvas exposes observed concealment for already visible actors and identifies regular or undead invisibility when spell data supports it.

- [x] Shared versioned UI data/action API, module discovery, preserved guarded closures and a central method/capability catalog; Modern and Gamepad call the same contract.
- [x] Declared UI base chains, window/helper overrides, per-interface settings, sandboxed inherited resources and a starter interface.
- [x] **Managed interface addons register in the native selector without script startup.** Options shows selected
  and loaded interface metadata, fallback state and loading diagnostics through the shared interface API.
- [x] Packaged interface raster artwork through a discoverable, owner-scoped API, approved base inheritance,
  confined paths and a bounded cache that refreshes replaced files.
- [ ] **Live acceptance of both migrated interfaces and a derived interface**, with zoning, switching, input focus and controller workflows.

### Adventures (LDoN)
- [x] **Alt+V and recruiter request/offer windows in both UI packs.**
  - Entry/completion timers and progress, profile point balances.
  - Seven-column theme stats and native leaderboard categories, risk choices and tied ranks.
- [ ] **Complete an adventure live.**
  - Request, accept/decline, zone in, objective updates, finish, leave and cross-zone refresh.
  - Confirm stats, leaderboard standings and physical controller operation.
  - Remaining protocol ambiguity is in unknowns.md.
- [x] **Clear completed and abandoned assignments.**
  - Mock coverage includes finished-instance snapshots, leave acknowledgements, denial, and retry after a missing reply.

### Fellowships

- [x] **Native fellowship membership and actions.**
  - Invitations, leader actions, MOTD, personal/leader XP toggles, vitality, camp requests, `/fsay`, window key and MQ fellowship search.
  - Both UI packs take up to 64 server-supplied members.
- [ ] **Live acceptance on a fellowship server.**
  - Cross-zone invitations/roster updates, XP sharing, camp creation/destruction.
  - Stock EQEmu sends no fellowship packets; EQEmu PR #5134 (unmerged) serializes twelve slots, so larger rosters need matching server support.
- [x] **Native vitality gauges and inventory bars in both packs.**
  - Campsite categories from the player's resources; DBString type-0 kit descriptions, gamepad leader markers, a server-expiry countdown.
  - Category masks and description lookup checked against the original handlers.

### Social and friends

- [x] **`/who friends` sends OP_FriendsWho** with RoF2's zone/all scope and saved names, and shows the server's normal who results. Native serialization checked.
- [x] **Recent Teammates** in Friends and the Players menu (`/recent`). Browse recent groups by group, player or guild, keep private notes and invite teammates back in both UI packs.
- [ ] **Compare `/who friends` and `/who all friends` live with RoF2.**
  - Seen live 2026-11-18: both list an online friend in another zone and nothing once it camps; no logon/logoff notice.
  - Open: anonymous and roleplaying friends, a comparison with RoF2.

### Combat and spells (do first)
- [ ] **Right-click consider: remaining interactions** (docs/mechanics.md "Right click on an NPC"): consider a non-trader player before inspecting, fall through to consider when a merchant, banker or guildmaster interaction fails, and consider within 20 with the USE key.
- [x] **Target and pet window buff slot limit.** The target window takes slots below 42 for a player or mercenary target and below 55 for an NPC (CTargetWnd::RefreshTargetBuffs 0x76a1b0); the pet window below 97 (0x7101b0). `net::target_buff_slots`, `net::kPetBuffWindowSlots`.
- [x] **Cure counters over multiple effect slots of one buff.**
  - A cure spends against that buff's whole local counter pool and caps it at zero, leaving removal to the server's fade.
  - Surplus is not carried to later buffs, as in RoF2. Tests: `tests/cure_counters_test.cpp`.
- [x] **Single-type counters at zone-in and split cure messages.** Restore the profile total across matching lists and pair the fade with the landing across frames. Tests in `tests/game_connection_buff_test.cpp`.
- [ ] **Mixed counter types and unpaired cures.** See "Combat, abilities and spells" in docs/unknowns.md.
- [x] **Directional shadow step (SPA 379).** Zone collision, IsValidTeleport, floor snap and final position update.
  - Tests in `tests/hit_by_spell_vectors_test.cpp` and `tests/feign_death_spell_test.cpp`. Check moving actors and zone boundaries live (docs/unknowns.md).
- [x] **Chat links** in both packs use separate item and achievement colors in drafts and history. Backspace and Delete remove whole links ([Chat link colors](dev-ui.md#chat-link-colors)).
- [x] **Modern Chat Window Manager** with drag and drop, click-to-choose, routing grid, batch assignment, visibility, Undo and optional full right-click menus ([Modern chat tabs](dev-ui.md#modern-chat-tabs)).
- [x] Optional idle fading in Modern's UI Managers, with independent hotbar settings and hover, content, combat, target and pet triggers ([Transparency and fading](dev-ui.md#transparency-and-fading)).
- [x] **Spell Hit Modes: Normal, Abbreviated and Number Only** for direct damage, DoTs, heals and HoTs; full log lines and incoming-chat hooks kept (docs/mechanics.md "Spell hit modes"). Seen live 2026-11-18 with direct damage and heals; DoTs and HoTs not tried.
- [x] **Personal and guild tribute.**
  - Received bonus items feed local stats/effects; they retire on deactivation, selection changes, opt-out and context changes.
  - Guild benefit controls enforce received permissions; guild platinum donations wait for matching replies.
  - The full tribute workflow not checked live.
  - Donate is not refused for an item worth no favour or a bag that holds anything, as the original's
    CheckItemDonatable @0x785de0 and UpdateDonateButton @0x785f40 do (eqstr 3382, 3462).
- [x] **Raid leadership controls and leadership hotkey creation in both UI packs.**
  - Correct trainable ability identities, delegate/mark sync, lifecycle cleanup.
  - Active leadership bonuses in local stats; raid invitations from expedition/shared-task rosters.
- [x] **Leadership window colours in both packs:** native green for a supplied leader rank, gold for personal purchases, white/grey training availability.
- [ ] **Raid leadership live acceptance.**
  - Member context menus with a mouse and controller.
  - Assign/remove multiple assists and markers; mark/clear NPCs.
  - Zone/rejoin; leadership hotkeys.
  - Accept expedition/shared-task roster invitations with real players and a controller.
- [x] Extended chat channels 57..107 and user colours 355..408 for servers that send a later client's chat colours (a Hailstone extension; stock routing and colours unchanged; docs/mechanics.md "Extended chat routing").
- [x] Missiles: a despawned source or target handled as DeleteMyMissiles; flying through walls with a target is the original's behaviour (60b1934). Not tested live (no archer).
- [x] Archery's held models: the bow in the left hand from the shot until the next melee swing, with OP_WearChange (DoAttack @0x5a5000, DoRangedAttack @0x5a4920, SetHeldModel @0x5923f0). Not checked live.
- [x] moddat.ini's held-model switches (DisAtt, DisPriAtt, DisSecAtt, DisShlAtt; CHierarchicalActor vf77 @0x10042c60): dragons and SPT hold nothing (`game::HeldItemSwitches`, docs/formats/characters.md "Held items"). Not checked live.
- [x] SetHeldModel @0x5923f0 returns at once for a spawn of race 14 (GetRace, vtable +0x88), so a werewolf, an illusion's included, shows no held model on any point (`game::drawn_appearance`, `Appearance::held_models`). Not checked live.
- [ ] SetHeldModel's local special cases are not ported on any path: a range item named IT159*, IT10758* or IT10742* shown in an empty hand (sent as 0x9f, 0x2a06, 0x29f6), and IT36 shown as IT13 while spawn +0xa2 is set.
- [x] **Valid spell missiles.**
  - Spell lifetime, launch and ending stages, stationary area contact, source physics clock, spell 859 local presentation. Not checked live.
  - Invalid or absent spell ids still end immediately.
- [x] Environmental hits 0xf3 to 0xfd: animations, chat lines, sounds; our own fall, drowning and lava damage reported like ApplyDamage (eb42f20; falls tested live).
- [x] ReportSuccessfulHit's shared tail: the spell book closes and a sitting or mounted player stands when damage lands; a spell heal from OP_Damage (ff39361; the stand checked live).
- [x] **Blood spurts on supported WLD actors:** landed local sharp-weapon hits, exact authored blood attachment, the player's single-frame blood sprite. Missing attachments or unsupported sprite data omit the effect.
- [x] **Spell particles: the impact stage's caster is the packet's source;** nothing when the source is unknown, as DoSpellEffect. The actor's opacity and the point model's PESFactor on actor emitters. Checked: EQPlayer::TriggerSpellEffect @0x593eb0.
- [ ] **Spell particles: two open questions** (unknowns.md).
  - Whether an actor's world matrix rows carry its scale (normalised here).
  - What makes a floor-flag actor emitter again as the actor moves (kept on the actor here).
- [x] Read spell IDs beyond RoF2's ceiling and show generated item spell descriptions when authored text is absent. The stock and extended zone-entry paths have mock-server coverage.
- [x] Linked spell timers and discipline timers from the player profile.
- [x] Combat Abilities: active discipline duration gauge 26 and seconds display in both UIs, icon cancellation (live acceptance open).
- [x] **Combat Abilities: red reuse overlays and seconds in both UIs.** Shared timer groups stay marked even when the wait exceeds an ability's own recast, discipline hot buttons included. Live acceptance open.
- [x] Item recast on cast items (789134d).
- [x] The distance modifier of effect values, and the extra long-buff slots from level 72 and 75.
- [x] Buff tick timers held by SPA 0x1b4 and suspendable spells.
- [x] **Buff countdowns held in zones that suspend buffs** (OP_NewZone +876, 0xddfc5c). Zone flag and SPA 0x1b4 exception order checked at @0x4dcf20. Seen live in poknowledge.
- [ ] `get_pet_buff_data_bulk`: hold a suspendable pet buff in a zone that suspends buffs, as the pet windows do (unknowns.md; the method's author).
- [x] **DoPassageOfTime's 6 s tick runs whole in the client, plus its 1 s endurance upkeep:** ProcessAffects' buff HP, mana and endurance, local expiry at 0, the mesmerize break; HP, endurance and mana regen. Not tried live.
- [x] **Passage-of-time extras:** owner status/bleeding, live running endurance penalty, flag-1 cast interruption, drunkenness decay/sway/camera, Eye summon control. Live acceptance open.
- [x] Combat line filters 13 to 16.
- [x] Temporary-pet combat lines keep the spawn flag and use native focused-pet or temporary-pet-plus-owner classification.
- [ ] **Check owned-pet line filters and colour live** with a permanent pet and several temporary pets, on a server that supplies the temporary flag and owner. Stock EQEmu's RoF2 swarm records omit it (unknowns.md).
- [x] Hand-to-hand delay and fist damage from the profile (EQEmu sends 0); the player's own BodyWet in the attack checks.
- [x] `AltAttack` and the attack lock match the original; the rank swap's limit and GM check ported (never swaps on EQEmu's gold membership).
- [x] Ranged attacks do not turn the player in the original either.
- [x] Held buffs seen live (a SPA 436 buff freezes Courage's countdown). Melee checked by hand.
- [ ] Distance-scaled spell effects live (needs a spell with a distance modifier cast at range). Check same-spell recasts from absent casters against packet recordings (buff caster ids in unknowns.md).
- [x] Commands: `/discipline`, `/doability`, `/stopdisc`, `/memspellset`, `/spellscribe`, `/targetgroupbuff` / `/tgb`, `/autofire`, `/melody`, `/dismount`, `/aggrometer`, `/buyer`, `/claim` (f3c5c5d).
- [x] Leave `/gems` to the optional Gemfall plugin.
- [x] **`/discipline` after `/stopdisc`** (358bf04, checked live).
  - A second `/discipline` right after `/stopdisc` is not refused by the client (NMS disc timer map or a missing server timer packet).
  - The reuse list is empty after zone-in until the server sends timers.

- [x] **Struck down by the gods (OP_GMKill):** the named player's client sets its HP to -10000 after the line and the wave, as the original's case at 0x4c8a23 does (docs/mechanics.md). Unit-tested; not seen live.
- [ ] OP_GMKill on a player already hovering dead: the original clears the RespawnTimer, which stops the respawn window's auto-select and lets transactions through; Hailstone's hover state has no separate RespawnTimer (docs/mechanics.md).

- [ ] **The target keys' distance and the PC / corpse cycles' sight test** (game/targeting.h). The original's scene query (CSceneGraph +0x98 @0x100690f0) compares the squared horizontal distance with the squared range and orders by it, and drops hidden spawns in all three modes; the client uses 3D distance and tests sight for the NPC cycle only.

### Movement
- [x] **Server flymodes.** The local player takes the spawn record's flymode and `SpawnAppearance` 19 (all six modes) and keeps them until the effect cache is rebuilt, when `UpdateLevitationState`'s rules apply again (docs/mechanics.md "fly mode"). Seen live 2026-11-18.
- [x] **Levitation refresh.** Keep levitating when a recast replaces the same buff between movement steps. Covered by the mock connection in `tests/fly_mode_test.cpp`.
- [x] **The game rules on a 60 Hz game clock** (`game.fixed_step`, docs/mechanics.md "Frame rate"): movement, other spawns, missiles, weather and fog steps, the frame-gated timers; the camera drawn between steps.
- [ ] **Collision radius too wide for doorways.**
  - The static reading gives the model's bounding radius (6.2 for a human); the stand-in stays until settled.
  - Settle with a run-time read of the actor's vf44 in the real client: rof2re's radius_log, which needs a new rof2re.dll in the game folder and a user-run session.
- [ ] Other spawns: bodies never block in the original (no per-bone meshes); only bone attachments such as held weapons could, and that test is not ported.
- [ ] **Crouched stop**: a classic ducking spawn that stops plays the crouch now (its legs kept walking before), but
  the original's write of +0x360 that triggers it is not traced (docs/unknowns.md "Crouched stop").
- [ ] **A piercing attack names the weapon**: an animation pack's `weapon=` rules take another spawn's C02 attack as a
  one-handed piercer; the skills that reach C02 on a stock server are not checked (docs/unknowns.md).
- [x] **NPC collision** (Hailstone's own, switchable by the server's hailstone.cfg `[movement] npc_collision`): live NPCs stop the player; players, pets, mercenaries, corpses and mounts do not. game/npc_collision.h.
- [x] The jump's crouch window from the duck clip's length (453db92); the ceiling query and auto-duck match the original apart from the radius.
- [x] **New-style models' duck clip and the jump animation.** Duck clip: CRCH_BA_1, 0x406740's row 0x7a - 0x4f. The jump animation comes from the playing animation (+0x10c0, vf24), not 500 ms after a jump.
- [x] **Placed objects that play their own animation** (Ssraeshza Temple's turning rings, swaying tree branches in 75 zones).
  - One instanced model per definition, a few matrices a frame.
  - Without an authored volume, solid where the animation has them, so the rings let a player into the water shaft and out at the top. Seen live 2026-11-18.
  - Authored skeleton volumes keep the trunks solid and the branches passable in Warsliks Woods and other classic zones.
  - The verified jungle leaf cards are passable in Trakanon's Teeth and other zones that reuse the models, matching
    their server collision maps (docs/formats/wld.md, "Placed-object animation").
- [ ] **Animated zone objects, open** (docs/unknowns.md).
  - The phase against the original's clock.
  - D3DX's key compression.
  - The other spawns' probes, sight, picking and /nav not meeting the moving parts.
- [x] Lifts carry riders (checked live on the Paineel lift).
- [x] Teleport doors (a Bazaar IT78 door, the PoK books' type, checked live).
- [x] Touch-activated switches: PlayerClient::TouchingSwitch ported, traps checked live (f500930).
- [ ] **Switch clicks while riding.** `EQSwitch::UseSwitch` (0x511d70) puts `pinstControlledPlayer` in place of the
  local player whenever they differ: the mount while riding as well as an Eye. It measures the reach from that
  spawn with its Height and sends its spawn ID in OP_ClickDoor. Hailstone does this for an Eye only and still
  measures from the rider on a mount.
- [x] **Boats, as our own design** (docs/mechanics.md "Boats"): hull floors and walls, smoothed boat motion, other riders, zone-in onto a deck, climbing aboard, sailing a small boat at the helm. Checked live in Butcherblock and OOT.
- [x] **Boats with a live asset folder: not the client's job.** The classic boat models (LAUNCH etc.) are only in RoF2's per-zone `_chr` archives, which live dropped; a server that wants them supplies them in its `client_files/` (user's decision, 2026-10-29).
- [x] **Boats: decks, animation, helm and rails** (tests/boats_test.cpp).
  - Overlapping decks: the nearest, the one stood on in a tie.
  - The boat's own animation in its collision: triangles taken again every 200 ms.
  - The helm against docks and other boats: hull probes refuse the step and the boat stops; the turn alone may still swing it.
  - Rails on a moving deck, the LAUNCH skiff's flat one included.
- [ ] **Boats, check live.**
  - Seen live 2026-10-31 (qeytoqrg's row boat): zone-in onto the deck, taking the helm (OP_ControlBoat) and sailing, walking off a still boat.
  - Where a boat script puts the player (the Timorous shuttle sent the character to the Bazaar) is the server's quest script, not the client.
  - Still open: the helm's stop against a dock or another boat; boarding a moving boat from a dock; the LAUNCH skiff's rails (Butcherblock's Captains_Skiff, grids 232 / 233).
- [x] Zone points that request a teleport by index: the player is held while waiting (untested, EQEmu never sets them).
- [x] **Reachable zone lines in toxxulia, mistythicket and oldbloodfield.** A client fallback fires buried EQG zone-line boxes from the ground over them (81d4a59; 39 boxes across the EQG zones). All 7 lines checked live. oldbloodfield's ATP_3 has no zone point 30 in the server's table.
- [x] Position history (PositionTracker, OP_FloatListThing), the retried and the 30-minute saves, closing on loading screens (60069a0). Missing samples are in unknowns.md.
- [x] **The live folder's revamped bazaar, lavastorm and highpasshold load** when the server's safe point (OP_NewZone) stands on their floor (game/revamped_zone.h).
  - Covers PEQ's Bazaar and Lava Storm version 1 (expansion 9 on) and its only High Pass Hold row.
  - Version 0's safe points have no floor there, so those stay refused.
- [x] **Arena and Nektulos with a live folder** (unknowns.md, Movement and collision). Its arena.s3d and nektulos.s3d won over the revamped .eqg, but PEQ's Arena (its only row) and Nektulos version 1 (expansion 10 on) run the revamp. The server's safe point now picks between the two files, as it does for the revamps with no .s3d.
- [x] **IVM's animation** (race 127/600, the enchanter pet; game::animation_source). It has no named clips; GetAlternateAnimTag @0x406a60 maps its wood-elf prefix group to ELM, so it plays ELM's clips and holds its weapons as an elf does.
- [ ] IVM's click volume: whether the original's click meets its masked body mesh, a sphere or only its held items (unknowns.md, Characters and models).
- [x] WLD 0x2C meshes (docs/formats/wld.md "0x2C mesh"): read into a MeshDef, centre added, so the Fiery Avenger (IT62) shows its blade, not only its flames, and Erud's Crossing's ghost ship its hull; a 0x2C body that can draw nothing (IVM's) is dropped.
- [ ] The 0x2C loader in EQGraphicsDX9.dll: the fields read past and the polygon flags word (unknowns.md, World rendering).

### Items and commerce
- [ ] Confirm the pending item completion owners and the remaining zone report and client verification contracts in [Unknowns](unknowns.md#items-inventory-and-commerce).
- [ ] Verify instance selection and PvP leaderboard details against a server that produces complete replies.
- [ ] Investigate the 11 deferred entries in [Future commerce packet investigation](unknowns.md#future-commerce-packet-investigation) using server senders or packet captures. Reproduce merchant recovery and pending item completion end to end before enabling their actions.
- [ ] **Merchant Recover (buy back) page.** Neither pack shows a buy back list and the stock `MW_Recover_Button` stays disabled (`app/lua_ui_items.cpp`): the client keeps no recover list. Stock EQEmu never offers the page (its `OP_ShopRequest` tabs are buy / sell and, for RoF2, parcels; the Recover bit is never set) and keeps sold items in the merchant's own Buy list instead. Needed before building it: a server that sets the Recover tab, a capture of the list it sends, the row removal (`0x1409`) and the recovery request and reply (`0x6292`) (unknowns.md "Future commerce packet investigation").
- [x] Keep Destroy, Attune, stack, loot and raid answers tied to what the player saw. Respect No Destroy for a single item and let canceled merchant or trader requests be retried. Tests in `tests/action_confirmation_test.cpp`.
- [x] **No OP_MoveItem from an inventory or bag slot while casting** (EQEmu kicks for it; docs/mechanics.md "Item moves while casting"). Tests: `tests/bag_windows_test.cpp`.
- [x] **The original's item moves while casting, read**: RoF2's slot click does nothing, silently, during a cast that is not a bard song (CInvSlot::HandleLButtonUp @0x695670). Hailstone refuses only a pickup, with a line of its own: a deliberate difference (docs/mechanics.md "Item moves while casting").
- [x] **A window per bag slot (Pack<n>, BankPack<n>, SharedBankPack<n>); a swapped bag closes its window** (docs/dev-ui.md "Pack1..10"). Tests: `tests/bag_windows_test.cpp`, `tests/inventory_bags_key_test.cpp`.
- [ ] **Check the original's tradeskill window when its bag leaves its slot** (docs/unknowns.md "A tradeskill window whose bag left its slot").
- [ ] **Autosplit across installations.** Read an authoritative server value when the server can distinguish it from the stock RoF2 placeholder (docs/unknowns.md).
- [x] **Alt. Currency Reclaim takes every carried item of the selected currency**, not only one on the cursor (OP_AltCurrencyReclaim flag 1). Tests: `tests/alt_currency_reclaim_test.cpp` (mock server), `tests/ui_pack_windows2_test.cpp`.
- [x] **The original's Alt. Currency Reclaim enabling, read**: CInventoryWnd @0x690100 (0x6903a2-0x690402) enables Reclaim whenever the selected currency's point table entry has an item id (FUN_007f7ef0 returns its +0xc, tested >= 1), whether any is carried or not; Create Item also needs a nonzero amount. Send_OP_AltCurrencyReclaim_00690820 sends {the entry's two words, 0, 1}, Create (_006905f0) {the two words, count, 0}. Tests: `tests/alt_currency_reclaim_test.cpp`, `tests/commerce_test.cpp`.
- [x] **Alt. Currency Create Item enables as the original's**: CInventoryWnd @0x690100 (0x6903a2-0x6903f3) turns Create Item off when the selected currency's entry has no item id and otherwise on while any is held (GetAltCurrency 0x7d5350 not 0); its press (0x6905f0) tests only that the button is enabled, again for the quantity dialog's answer. Neither looks at the cursor, so an item on the cursor no longer turns it off, and a currency with no item no longer turns it on. Tests: `tests/alt_currency_reclaim_test.cpp`.
- [x] **Alt. Currency Create Item's press as the original's**: _006905f0 called with -1 (CInventoryWnd::WndNotification 0x693748) always opens CQuantityWnd::Open (0x725b00) at the button's centre with max = start = min(GetAltCurrency, the entry's +0x14 max stack), compared signed, no floor, min 0, Shift / Ctrl on. Open closes at once with no answer when max equals min (a max stack of 0), and answers at once when max - min is below 2 or with Shift (max) / Ctrl (1). The answer (WndNotification 0x693a03, while +0x234 is set) calls _006905f0 again with the count, which tests the button again and sends 0x339 for a count above 0. The client no longer sends 1 for a max stack of 0 and places the dialog at the button. Tests: `tests/alt_currency_reclaim_test.cpp`.
- [ ] **A bag sub-slot past the bag's own BagSlots.** Settle what the original does with an item placed there (docs/unknowns.md "Items, inventory and commerce"); `game::Inventory` keeps it for now.
- [x] Evolving-item Final Result inspection: native action-4 request, ordinary read-only item reply, received progress updates and a focusable gamepad action.
- [ ] **Evolving-item live acceptance.**
  - Inspect Final Result from owned and linked items.
  - Receive progress through 100%; confirm the server's replacement level/template.
  - Use the gamepad action with a physical controller.
- [x] **Stock achievements:** bounded compressed catalog, primary state and counters, categories/search/status filters, linked details, nearby-player comparisons, reward views and refresh, both UI packs. Live use reported generally working (2026-11-12); targeted acceptance below.
- [x] **Achievement browser usability:** collapsible categories with deduplicated totals, compact rows, inline objectives and reward actions, responsive layouts in both packs. No request runs from filtering or drawing.
- [x] **Achievement tracking:** pin your own achievements in the floating Objectives panel in both packs. Preview unfinished objectives, expand each pin to see all steps and retire pins on confirmed completion.
- [x] **Catalog reloads keep the decoding schema of in-flight comparison/link requests.** Valid retired replies drain without updating newer views; malformed replies and timeouts keep their guards.
- [x] Reward-window presentation: numbered choices with measured long-name captions, full item details and tile/name inspection, prominent claim/confirmation controls, separate maintenance actions in both packs.
- [x] **Stock XML category badges:** base/hover/selected variants, native aspect, right-aligned counts; missing art keeps the category name. Reward selection uses full-card choices, grant summaries and a fixed claim/confirmation footer in both packs.
- [ ] Achievements: live catalog refresh, earned/guild messages, local/nonlocal links, comparison and reward delivery; native completion timing, icon resource selection and legacy achievement gauges (docs/unknowns.md).
- [x] **Stock pending reward selection and task reward previews** (`0x6411` / `0x6471`) in both UI packs, explicit claims and item inspection. Live use reported generally working (2026-11-12); targeted acceptance below.
- [x] **Task offers: native-confirmed Preview Reward in both UI packs and the starting-zone description hint** (eqstr 6029, not reward amounts).
- [ ] Reward selection: live offered-task previews, claims/delivery and item inspection on a RoF2 server (docs/unknowns.md).
- [x] NPC service distance closure and dependent quantity/confirmation cleanup in both UI packs; every container closes with the bank (docs/mechanics.md "Leaving an NPC interaction").
- [x] **World tradeskill station distance closure** in recipe, Experiment and hidden modes, with out-of-reach and busy replies and world-only quantity/mold/batch cleanup. Carried tradeskill bags stay when only the station closes.
- [x] **The service windows' ranges and timers checked against the original** (docs/mechanics.md "Leaving an NPC interaction"). Open: the mercenary liaison's check cadence (docs/unknowns.md) and walking away from each service live.
- [x] **Trades with players cancel out of range:** beyond the partner's avatar height + 20, on the same 500 ms check as hand-ins; outstanding items and coin return through the server. Checked: CTradeWnd::OnProcessFrame @0x780b50.
- [x] **Trades with players: answers nobody asked for are cancelled** (EQEmu re-points the trade to whoever answers; docs/mechanics.md "Trade answers nobody asked for"). Mock-server tests only.
- [x] Keep merchant quantity answers with the selected item and confirm augmented NPC hand-ins against the full offer.
- [ ] Check the original NPC Give warning text and hidden augment sockets (docs/unknowns.md).
- [ ] **Trades with players: a click on an empty trade slot** puts the cursor item in that slot, as CInvSlot::HandleLButtonUp @0x695670 does for player trades and NPC hand-ins alike. Hailstone does that for NPC Give slots only; player trades still merge into a matching stack or take the first free slot (docs/protocol/rof2-packets.md, TradeRequestAck).
- [ ] **Trades with players: the merchant page-handler-2 exception** (docs/mechanics.md "Leaving an NPC interaction"). Live separation checked 2026-11-18: walking or teleporting out of reach cancels, items and coin intact.
- [x] Partial-stack looting asks the quantity (EQEmu ignores it); Link All; the loot music (entry 5 has no asset).
- [x] **Loot All keeps an active queue on repeated activation.** An individual request in flight does not block it; it keeps the first NO DROP question when a later confirmation aborts the queue (docs/mechanics.md "Loot All").
- [x] Loot All: a second click while its "are you sure" question is up or queued asks nothing more.
- [ ] **Loot All: live activation with delayed replies** (only LAN latency tried). Several NO DROP items and rapid clicks checked live 2026-11-18.
- [ ] Loot All: trace native auto-close timing when an accepted NO DROP question overlaps the last automatic request (docs/unknowns.md).
- [x] Ctrl + right-click bag swapping; Ctrl+click bag contents' slot order and refusal text (game/bag_move).
- [x] The tradeskill window: favourites, request waits, combine checks, trivial colours.
- [x] **Hailstone's tradeskill window:** each component's carried count (green / red), how many can be made, Combine / Combine N / Combine All with each result put away and a stop when the inventory is full (docs/mechanics.md). Not seen live.
- [x] Trades: the item request counter in IsOkToTransact; a busy answer cancels the trade.
- [x] Bazaar purchases keep the chosen listing through both questions and allow a retry after a cancelled send.
- [ ] Verify the Bazaar delivery reply layout and the quoted parcel fee against a live purchase (docs/unknowns.md).
- [x] Bazaar purchase: EQEmu's TradeRequestFailed reads as a failure (5cf3f63; mock test only).
- [x] **Seen live (5ba3a3b and before):** partial-stack corpse loot, Link All and Loot All; a two-client trade with coin and busy refusals; Ctrl bag moves and the bag swap; tradeskill search and favourites; the bandolier's Make Hot Button and Auto Swap; the merchant's Qty and Lvl.
- [x] **The item display's icon links its item into the active chat window's input** (CItemDisplayWnd::WndNotification, IconButton), both packs; X in the gamepad one. Seen live 2026-11-18.
- [x] **Evolving-item experience transfer:** both packs pick owned source/destination items, ask the server for compatibility and projected results, show max-transfer level and confirm the approved pair. Live acceptance pending.
- [x] Link All in the gamepad loot window; the inventory doll drop in the modern pack (checked live); the bandolier's Activate swapping weapons (seen live 2026-11-18).
- [x] Bazaar: Find Trader, Hide Traders, the result row's Buy button, the stall check, the price load of a selected slot (f7401f3; Hide Traders by unit tests only).
- [x] Barter: the feature check, offline mode, Hide Buyers (f7401f3; Hide Buyers and the feature check by unit tests only).
- [x] Mail: the ignore list (kept and edited only, as in the original); the composition window's From (351d492).
- [x] Empty Trash confirms the mailbox and all trash IDs, including messages hidden by search.
- [x] Guild Bank keeps the selected item visible across filters and invalidates questions on slot replacement.
- [x] **UCS authentication gates chat/mail commands and login-time events:** bounded queues, denial (an explicit refusal or the stock UCS closing the link before replying), timeout and backed-off reconnect.
- [x] **UCS: a silent chat link ends and is retried.** It ends after 60 s with nothing received; a socket closed under it ends it at once.
- [x] Keep manually joined channels and their numbers when world rotates the UCS key during zoning. Use the new key if the link drops (mock server).
- [ ] UCS: check reconnection after a lost chat link, and a wrong chat key, against a live stock EQEmu server (the 60 s silence limit not yet seen live).
- [x] Mail's From seen live after a mail login: "SOE.EQ.nmsdev.Nmscmistwo" (2026-10-29).
- [x] **Bazaar: the PC and NPC target keys skip hidden traders and buyers.** The NMS bazaar's porch stalls (type 153) lie outside the zone geometry, so only the FRUGS302 rugs work as stalls (server data).
- [x] **Bazaar: a right click on a trader or buyer the server sends as an NPC opens its shop or barter window** (e.g. Project Triune's offline traders). RightClickedOnPlayer tests the trader / buyer flag after the service classes for any spawn. Not retried live.
- [x] Bandolier: Make Hot Button, Auto Swap saved, the slots' held right button (the original has no slot drag handler).
- [x] Merchant: the Qty and Lvl columns (checked live).
- [ ] **Merchant: Usable only listed too few tomes.** Reported: only the Resistant and Fearless tomes listed with Usable only ticked and no discipline learned; not reproduced. Compare the class and race masks of a shown and a missing tome with the character's on that server.
- [x] **The marketplace window (CMarketplaceWnd) in the modern and gamepad packs.**
  - The original's store packets: catalog, states, wallet, purchase and its answer, preview.
  - Category tree, find, sort, landing page and item of the week, quantity, the zip and confirmation pages; `/marketplace`, its key and the EQ button.
  - Seen live on Project Triune 2026-11-01 (523 catalog rows). Open: buying, and the rows docs/unknowns.md lists.
- [x] **Merchant: the inventory money buttons' hook on the Parcels page** (0x698290; page 5a71bbc / dd8f339). The bag item let go, the coin outlined, the quantity answer picks the money to send. Seen live 2026-10-31 (sent, stored in `character_parcels`, claimed), including the gamepad send page. playprobe `--parcel-money`, `--parcel-claim`.

### Network and session
- [x] Declining a group invite: the client handles 0x2a50; stock EQEmu maps it to nothing, so the server script relays it (`group_declines`, 5cf3f63).
- [x] **The updated server script deployed on the NMS test server** (`install.py`, `#reload quest global`). Group decline seen live 2026-10-29.
- [ ] **The server script's limits, check live on an EQEmu server.**
  - The limits: files_rescan, files_chunks_per_second and files_chunks_per_second_zone (requests over them held on a timer); eight files kept open; a file changed since its hashing; 5 group declines a sender in 10 s.
  - Tested so far against a stand-in for EQEmu's API (tests/server_script_test.cpp).
  - Check a first download of a large client_files/ with two and three players at once (each served in turn under files_chunks_per_second_zone), and with a low files_chunks_per_second.
  - Check whether 768 pieces a second a player and 1024 a zone slow honest first downloads.
- [x] **Server files: a missing piece is asked for again** at once when a later one comes, after 3 s of silence otherwise; 5 tries.
- [x] A refused duel is reported to the challenger (EQEmu's 12-byte OP_DuelDecline; checked live).
- [x] The duel partner leaving or dying keeps the original's 8-byte OP_DuelDecline: EQEmu's handler would dereference the departed partner's missing entity, and ends the duel itself.
- [x] **Strings the client sends fit stock EQEmu's fields.**
  - A tell's recipient (63) and text (2047), as SendNewText cuts them; EQEmu's DECODE strcpy's names into `char[64]` on its stack.
  - The bandolier name (31), our own name in the world and zone requests, the name-change answer, the barter lines' names. The audit's list is in the commit.
- [x] /guildstatus sends the original's 140-byte GuildStatus_Struct, which EQEmu accepts (it dropped the 128-byte one).
- [x] The trade partner leaving the zone cancels and closes the trade, as msgEQRmPlayer does.
- [x] Keep-alive packets: `00 06` after 15 s idle (14.8 s login, 44 s chat) (515e7ef; checked live; EQEmu drops an idle client at 60 s without them).
- [x] Login: remove an existing session after confirmation. Handle the kick reply and the offline Trader or Buyer cancellation flow through the final play result.
- [ ] Login: the reply's two leading bytes and pushes 0x25 to 0x2d.
- [x] **The world and zone link-death timeout is the original's 180 s of silence** (Params 0x12, UdpConnection +0x15c), not 15 s.
  - 15 s is the keepalive delay (Params 0xe) and /offlinemode's exit window (0x3a98 @0x53ddc3).
  - Login (14.8 s) and chat (44 s) keep the client's limits (docs/unknowns.md). Checked live 2026-10-31.
- [x] The Network Bar warns during zone silence, counts down to the idle timeout and recovers on receipt.
- [x] Bound stalled world and zone admission on an active link. Mock tests cover missing replies, slow progress,
  character selection, add-on consent and server file sync.
- [ ] Check the original's response to a missing admission reply while keepalives continue (docs/unknowns.md).
- [x] **Session limits against a hostile or broken server.**
  - Early packets bounded in bytes (4 MiB) as well as count; the delivered-but-unread queue bounded (64 MiB, then the session ends).
  - An ack for a packet not yet sent ignored.
  - A too-short first fragment ends the session.
  - Datagrams failing the CRC do not keep the link alive; oversized datagrams dropped on every platform.
- [ ] **What the original checks in OP_OutOfSession** (unknowns.md), and whether its last-receive time is set before its CRC check. Until then a forged `00 1d` from the server's address ends a session.
- [ ] Whether the original checks the address a SessionResponse comes from (the client takes any with its connect code, as multi-homed EQEmu hosts need; unknowns.md).
- [ ] eqhost.txt: the port the original uses for a `Host` without one, and reading the `Host1`.. fallback entries eqmain's `LoginClient::ReadHosts` reads (unknowns.md).
- [ ] The original CRT's atol on a number out of range: wrap or saturate (`/split`, `game::cmd_atol`; unknowns.md).
- [x] What OP_MobRename's handler sends after a rename, and when (0x4c9a6b): 0x2b8e alone, for the own spawn, while the server list window is up. Hailstone has no such window and sends nothing.
- [x] The player's own rename: the character name change (0x4d5a10). The connection's character name and the profile's take the new name, so every reader follows it.
- [ ] OP_LevelAppearance's flag-on emitter takes the actor's turn (vf126 @0x1003a950; unknowns.md). It takes the world's axes.

- [x] **A login right after camping out:** not a camp problem. Ten back-to-back `--bench` logins of one GM character on the
  stock PEQ test server (2026-11-27, 0-2 s apart) all camped out and zoned in cleanly. The closed zone-ins of
  2026-11-26 were the zone kicking a session in play ("Dropped by world CLE subsystem") when the same account logged
  in again from a second process: EQEmu's world drops an account's older session on each EnterWorld
  (`ServerOP_ZoneIncClient` / `ServerOP_DropClient`). The client then did what RoF2 does after a link death (3 s, 16 s,
  character select; connection-and-network notes §6.4). `tools/perf_track.py` no longer waits between runs.
  Only a GM's instant camp was run back to back; a player's 30 s camp (OP_Logout) was not.

### Real estate (player housing, guild halls)
- [x] The packets, the manager (catalog, records, access, item rows, owned lists, areas, placed objects, occupancy), result messages, upkeep time left.
- [x] Buy / sell / transfer checks, the offer dialog, escrow deposit from and withdrawal to the cursor, /realestate, /leaverealestate, the windows' keys.
- [x] The guild bank in every guild hall zone; an instanced hall only for the guild whose plot holds it.
- [x] The plot, manage, items, neighborhood and plot search windows and the item context menu, in both packs.
- [x] Placed objects drawn in the world (collision, right-click menu), placement mode with its keys, the area check and the 0x711a confirm.
- [x] Placement controls, surface fit and preview feedback in all four modes, including placed NPC previews.
- [x] Housing item list filters, placement, location, storage, item-specific menu actions, and housing item exports.
- [x] Alternate-currency escrow, neighborhood voting, and trophy windows.
- [ ] Native bulk layout exchange, remaining client-side permission checks, and live housing validation. See the real estate section in unknowns.md.

## 2. Looks and sound

- [x] Standalone character archives use global animations and equipment. Races without a RoF2 model row can use a live model ([Live models](layout.md#live-models)).
- [x] Zone MSAA coverage on Radeon RX 9070 XT: alpha and LOD sample masks combined consistently in the colour and depth shaders. [Qualification limits](unknowns.md#world-rendering).
- [x] **Vulkan renderer recovery and resource ownership.** Check compiled texture indexing, preserve pending
  upload and presentation resources, cap recovery settings and handle a failed external upscaler in the same frame.
- [ ] Validate texture broker interruption on Windows with multiple clients and GPU validation enabled
  ([remaining cases](unknowns.md#shared-gpu-textures)).
- [x] **Grass AO with MSAA on Radeon RX 9070 XT.** Zero-height lawn blades no longer send NaN. A global resolve-write to AO-read barrier (spec-redundant, an unconfirmed driver workaround) is kept. [Qualification limits](unknowns.md#world-rendering).
- [ ] **Re-test the RX 9070 XT grass AO flicker with the lawn NaN fix alone**; remove the AO memory barrier in `VkContext::begin_overlay` if it stays clear ([unknowns](unknowns.md#world-rendering)).
- [x] **Shared actor visibility, texture slots, EQG armour and carried lights:** shared actor/nameplate/pick/target visibility, idle texture-slot reclamation and capacity retry, four-weight EQG armor bindings, server-selected carried lights. Live GPU acceptance pending.
- [x] **Held-item effects and textures:** WLD clouds and separate bitmap animation frames, animated actor textures, EQG surface maps and authored additive lighting, character selection/item previews, instance cleanup.
- [ ] Compare ordinary EQG MPL coverage on Crescent Reach terrain and props against reference images (docs/unknowns.md).
- [ ] **Held-item effects, open** (unknowns.md).
  - Native WLD density setting and small-node suppression.
  - Animation-trigger timing.
  - Live comparison across equipment changes, zoning and supported model families.
- [ ] **Spell emitters of a spawn that leaves.** The client stops them and drops their effect timers; trace what the original does with a deleted actor's spell emitters (docs/unknowns.md).
- [ ] **Actor particle hold.** Measure how far the actors' own effects' particles reach from their point and set the 30-unit view margin from it (docs/unknowns.md).
- [x] **Remote swimmers between updates.** A swimming player is stepped with the water's acceleration and friction (it ran on about 8.5 times too fast with the ground's), an NPC with the ground's, as GetEnvCoefficients does for another spawn (docs/mechanics.md "Stopping").
- [ ] **Floating spawns (fly mode 4).** Trace what the physics manager's floor query (+0x14) answers in GetEnvCoefficients' mode-4 path, and draw another floating spawn at that height (docs/unknowns.md).
- [ ] **Other players' carried lights after an equipment change.** Stock EQEmu sends nothing for them (docs/unknowns.md); trace how the original updates a remote player's light.
- [x] **Hovering Drixies.** Mouse picking and culling reach the animated body, and the name sits above its standing pose.
- [x] **Name plates: occlusion, draw order and fading.**
  - Same-frame per-pixel occlusion against the scene's depth: a hidden name is dropped, no ghost.
  - Nearer over farther with overlap fading: 10 %-20 % coverage to 10 % alpha, tau 0.3 s; the Fade Overlapping Names option.
  - The target always full at its projected head; a Highlight Target Name option.
- [x] **Name plate text options** (**Nameplate Manager → Standard Names** in Modern): font face, size, bold, shadow / outline / no edge, shrink with distance, guild and owner line size.
- [x] Invisibility markers on nameplates and HUD captions, with optional brackets for known invisibility versus undead.
- [x] **Animation layering:** the original's upper/lower bone groups, actions over the legs, per-group cross-fades and SyncToBoneGroup; rider actions on the arms, other spawns' water (d8c9fc2). Live split not seen in a screenshot.
- [x] Animation: a busy upper body queues (classic, +0x10c4) or drops an action as the original does; the same action never replays over itself (84046fb).
- [x] **Animation: classic P08 / O02 and the ladder climb.**
  - Classic P08 / O02 after an animation 0x4b0860 does not name (the run, jumps, socials), not after an action, which keeps P01. The follow-up's +0x10c4 = 0x47.
  - The local player's climbing animation on a ladder.
  - Seen live 2026-10-31 on another player's Luclin human (P01 after a walk stop or zoning, P08 after a run stop or `/wave`).
  - Open: the local player's own stand from the front; the ladder climb (that server has no LADDER* ground object; its OBJ_LADDER doors, xorbb door 8 and pillarsalra door 7, are switches here; docs/unknowns.md).
- [ ] **Movement collision: replay the reworked sphere sweep against the recorded vectors.**
  - The sweep: `game/sphere_sweep.cpp` (capsule candidate order, tangent and zero-length edges, parallel edge-region refusal). Only synthetic unit tests so far.
  - Run: `HAILSTONE_VECTORS_DIR=... build/hailstone_tests -tc="*movement*"` (tests/movement_vectors_test.cpp).
  - Update docs/mechanics.md's vector counts.
- [x] **Remote ladder collision state reaches animation.** New-style riders use column-5 sequences; sequence identity includes the style column. Live ladder/rider acceptance open.
- [x] **Animation speed and pre-processing.**
  - 0x4afc90's flags reach the classic movement and action rates: UseLuclinElementals for races 209..212, a TUNIC_POINT model's D05 and gender-1 animations 2 / 4.
  - 0x4b15b0's pre-processing before it: big races, race 42 / 120, race 330, a styled model's stand / social.
  - The interrupt test uses the requested number; the queue and state use the chosen one.
  - A pet's idle needs a roll above 99 (+0x38c); a classic model turns on the spot (P03); the global auto attack suppresses every actor's fidget; a missing clip and replacement is the stand path.
  - An EQG clip keeps its real key times, with the missile delay from its own period.
  - Seen live 2026-11-19.
- [ ] **Animation: 0x4b15b0's posture rules for OP_Animation actions that have a clip.** Only the stand path has them; the layers play those clips as given.
  - A sitting actor's P08 request becomes P07, and O01 / O02 become 0x49 (0x4b191a; race 0x3c and the local player in first person play nothing).
  - 0x27..0x29 play nothing while sitting.
  - An actor not standing plays nothing for P03, P08, O01, O02 or 0xc..0xf (0x4b1b97).
- [ ] **Animation fields not traced** (docs/unknowns.md "Characters and models"). At their defaults until their readers are traced: the mount fields beyond GetMount's motion, +0x1229, the spell book's slot 0x94, +0x1198, and the jump / fall fields (+0x10, +0x163, +0x180).
- [x] **Riding while illusioned** (Hailstone's own, switchable: `game.illusion_mounts`, on by default). The rider's model no longer refuses the mount; the mount's seat dag must still exist (docs/mechanics.md "Riding with classic models and illusions"). Seen live 2026-11-18.
- [x] Mounted form changes unseat before rebuilding the actor and re-seat against the saved mount identity; departure and id-reuse covered.
- [x] **Ladders placed in the zone** (objects.wld LADDER* actors, type 6). Walking into one climbs it (CollidingType 6 from the sweep's hit); a click from the top mounts it. Seen live 2026-11-18.
- [x] **Passable ladders** (Cabilis's LADDERCB101, every polygon passable). Clickable from the top as in the original; climbed by walking or swimming into them by Hailstone's own rule, switched by `hailstone.cfg` `[movement] passable_ladders`. Seen live 2026-11-18.
- [x] **Solid ladders** (Hailstone's own, switched by `hailstone.cfg` `[movement] solid_ladders`). The movement meets a ladder as one slab, so every race climbs the rung ladders small races fell through. Seen live 2026-11-18.
- [x] Complete five-word armor records across spawn/wear/save/preview paths, Hero's Forge category and membership filters, Drakkin illusion feature updates.
- [x] Resolve ornaments on both preview hands and preserve each EQG item's archive when sharing geometry and binding textures.
- [ ] Verify missing item points, models without materials and the selection of alternate actor emitter indices against matching game data (see unknowns.md).
- [x] **Modern Hero's Forge aliases resolved in an armor-only cache**, carrying their native surface maps and layer parameters into modern actor lighting.
- [x] **Hero's Forge body visibility** keeps Luclin neck skin when a Forge chest hides the torso and keeps base body meshes when the replacement armor fails to load.
- [ ] **Compare modern Hero's Forge fits against the original client** across races/genders, animations, previews and illusion/equipment transitions.
- [x] Luclin eye colours and `SwapFace` (e7a5849). Open: one-texture Luclin materials' tint (female dwarf faces 2 and 3).
- [x] **Elementals: UseLuclinElementals** (default on). On, race 75 is drawn as the typed Luclin elementals 209–212 by texture; off draws those as race 75 (CreatePlayerActor's swap). Not seen live.
- [x] **UseLuclinElementals off skips the implicit Global5_chr load** ("Global NPC Models", @0x492780). Hailstone loads neither Global5_chr2 nor frog_mount_chr implicitly.
- [ ] UseLuclinElementals off: whether the original also skips those archives when `GlobalLoad.txt` names them (docs/unknowns.md); they still load here.
- [ ] **Hero's forge pieces without bones on Luclin models.** Bracers' UVs land on the mail fill; gloves beside the hands. Needs the DLL's rigid attach traced (ChangeBoneAttachment @0x10042c60).
- [x] Head items: the head's armour colour on helms (110650f); "keep head" has no effect in the original; the Velious helms beyond the table don't exist in the RoF2 files.
- [ ] **Head tracking** (Hailstone's own, look-only, `display.head_tracking`; docs/graphics.md "Head tracking"). First cut built: Luclin player models turn neck and head, within a cone, toward the player's target, the target's target (or the player) and the pet's target; unit tests and the model viewer's `--look-at-camera`. Seen live (2026-12-25). NPCs look at the player within 15 units in front of them (`display.npc_looks`), found by a walk from the player's side every 0.1 s; not yet seen live, nor its cost measured in a crowd. Old-world WLD heads (`<code>HE` under `<code>NE*`) and the creatures with Luclin's names turn too (viewer-checked); no look through walls. Seen live (2026-12-25). EQG heads (`HEAD_HEAD` under `NECK*`, 196 of 320 models) turn too (viewer-checked); not yet seen live. M2 creature heads from their key bones (head 6, its parent the neck), turned about their pivots; seen live (2026-12-25). EQG `HEAD_NECK` chains (19 models: DRG, BAT ...) turn, the neck's share spread along the chain; seen live (2026-12-25).
- [ ] **Animation packs** (docs/research/animation-packs.md): pack-supplied clips replacing a model's own or borrowed ones, stacked with precedence; the Luclin Dark Elf's model-only archives (globaldam/globaldaf_chr hold no clips; their whole set is borrowed from the wood-elf donor, and gating that donor off leaves a T-pose) are the first case. The export side is built (`chrdump --gltf`: a model, its skeleton and every clip as a skinned, animated .glb for Blender); the pack reader, the stack and the weapon styles (a pack clip per held style, `L01_2H`) are not.
Fog, weather, sky, EQG surfaces, lighting and spell particles are a look-and-feel pass, not ports (user, 2026-10-29: "make it look good"). Branches: `look-atmosphere` and `look-surfaces`.

- [x] Fog and haze: eased between places, the sky's colour, a storm band, lightning (e069ae2). The original's area fog has no data in either install.
- [x] Weather transitions over tens of seconds (e069ae2).
- [x] Visual floor and patch queries use the EQG heightmap renderer's packed heights. The visual index builds alongside zone upload.
- [x] **Sky: a tilted sun path, ozone, ambient from the sky model, a colour grade** (09624d4). Rough: dense forest shade, red dusk haze in lopingplains/commons, everfrost flat, befallen blue.
- [x] **Volumetric clouds over the atmosphere** (`display.volumetric_clouds`). Marched at half size, a quarter a frame; the weather's storm closes them over. Seen live 2026-11-18.
  - Open: matching ground shadows to the sky density field and measuring the cost on an integrated GPU.
- [x] **EQG surfaces** (look-surfaces): water reflects the drawn sky and noswap environment maps; modern lava (crust, LavaH walls), blood/coloured falls, foam only on rising floors; animated texture sidecars; the one unpainted heightmap tile (scorchedwoods).
- [x] Avoid reloading the diffuse file for each pack map. Distinguish missing, invalid and capacity-limited textures.
- [x] Move the Vulkan renderer into a module the client loads at start, with a build check and a fallback to it
  (docs/graphics.md "Renderer modules").
- [x] An experimental Direct3D 12 renderer for Windows, chosen in the settings, with a fallback to Vulkan when its device
  cannot start (docs/graphics.md "Direct3D 12").
- [ ] Direct3D 12: parity with Vulkan (docs/graphics.md "Direct3D 12", its table of gaps; docs/unknowns.md
  "Experimental rendering"). Measure each with `/debug_perf_gather` on both renderers in the same place. Done so far:
  the depth pre-pass, the late sky, pass timings, Coarse Lamp Light, the sky's scattering table, kept sun cascades,
  coarser far ground, empty leaf triangles left out.
  - Performance, what Vulkan does to save GPU time that Direct3D 12 does not:
    - [ ] Vulkan's memory and frame-time changes of 2026-12-24 (`/debug_perfdump`'s memory lines measure each; the
      baseline is the Temple of Marr with both renderers, uncapped):
      - [ ] The sun's shadow atlas in 16-bit depth (Vulkan's `63f3ca84`): 65.1 MiB at 2 x 2 tiles of 2048.
        Ported (`sun_depth_formats`): 33.1 MiB in the temple at noon, the sun pass 0.100 ms (was 0.108).
      - [ ] Texture heaps that empty more often (Vulkan's 8 MiB VMA blocks, `f8cfba9d`): 64 MiB heaps kept 232 MiB unused
        in Befallen after the temple. Ported (8 MiB heaps, half a heap committed on its own): 98.7 MiB unused
        there with first fit, twice Vulkan's 49.2, and 98.2 with best fit over every heap
        (`render/heap_ranges.h`): what is left is not placement but the old zone's heaps held by the textures that
        outlive it (the player's, effects'), interleaved with the zone's. Vulkan's zone textures share VMA's blocks
        too, so why it keeps half as much is not known yet (VMA's own placement, or what each renderer keeps of the
        old zone). Heaps of their own for the zone's textures would need an rhi hint.
      - [x] The opaque colour copy let go in a zone without water (`b022af02`): 28.8 MiB at 2560 x 1440.
        Ported (`rhi::Effects::let_go`, `render::module_let_go`): 0 in Befallen after the temple.
      - [ ] Particle vertex copies grown by `grown_particle_vertices`, the host's through `ParticleStreamBuilder::Room`
        (`1fad062e`). Ported (`rhi::grown_vertices`, one rule for both); to measure.
      - [x] The sun's shadow atlas let go in a zone without a sun or water (`74814803`, `render/sun_shadow_need.h`).
        Ported with the colour copy's (`rhi::Effects::let_go`): 0 in Befallen after the temple.
      - [x] A lamp's cached cube drawn over three frames (`ab42314b`, `PointShadows::next_cube_faces`). Ported
        (`LampShadowPlan` hands out the faces, `LampCube::first_face`, no rhi change). A walk through the temple's
        torches (2026-12-24, uncapped): 3 presents of 8,103 at 10 ms or more, none in the module's recording of the
        faces; the two hitches logged were the host's "plan point shadows" (4.6 ms) and a 17 ms wait for the GPU.
        No walk on the old build to compare with.
    - [x] The sun's cascades at High (4096 a side) as Vulkan's: the module drew 2048 at most (`PortableEffects::atlas_tile`,
      `rhi::Device::shadow_atlas_max`). A settings file's 8192 still draws 4096 with Direct3D 12 (a 512 MiB atlas).
    - [ ] The main thread's frame: recording and presenting took 2.78 ms a frame with Direct3D 12 against 2.34 ms
      with Vulkan (Temple of Marr, uncapped, 2026-12-24). The "Present" phase (0.76 against 0.08 ms) holds the
      module's own recording (0.49 ms, "module record") and prepare (0.14), which Vulkan does in its Record phase on
      its lanes; the host's frame for the module built the particles (0.37 ms) on the main thread after the world's
      finish (0.27, the grass's plants the longest of its jobs, 0.26).
      - [x] The particles built beside the world finish's other jobs, as Vulkan's lanes build them: 2.28 ms against
        Vulkan's 2.16 (2026-12-25, 216 spawns), "world finish" with them 0.35 ms where the two took 0.63.
      - [x] "module record" by pass (`rhi::GpuPasses::cpu_ms`, "module record: <pass>"): of its 0.43 ms, the lamps'
        cubes 0.14 (Vulkan's "draw point shadows" 0.11), the reflection 0.09, the sun's cascades 0.07 (Vulkan's 0.07),
        the characters 0.04; the rest under 0.01 each. No pass long enough to record on lanes of its own.
      - [x] "module prepare" by part (`rhi::PrepareSteps`, "module prepare: <part>"): 0.10 ms, half of it the
        characters' bones copied into upload memory, which Vulkan's ActorRenderer copies too (under "actors
        prepare_spawns": 0.40 ms with Vulkan against 0.17 + 0.05 here). The post chain's plan and targets, timed
        nowhere before, counted in it.
      - [ ] What is left, 0.1 to 0.17 ms (recording and presenting 2.27 to 2.33 ms over three dumps against Vulkan's
        2.16): "lighting and effects" (0.09 ms, PortableEffects::compose), and a "particles" lap that took 0.15 ms in
        one dump and 0.007 in the next. Not the fires' or the spell bolts' draws ("particles: fires" 0.004,
        "particles: spell bolts" 0.000 there); what made the 0.15 is not known yet. In this view Direct3D 12 waits
        for the GPU (its frame 3.5 ms against the main thread's 2.8): the GPU item below is the larger one now.
    - [ ] The characters' pass: 0.55 ms against Vulkan's 0.27 ms in the same view (211 spawns), and the zone's light
      pass 0.32 against 0.16 ms (the FXC item above may be part of both).
    - [ ] The GPU's frame in the same view (Temple of Marr at noon, 221 spawns, the camera level at 799.5, -2.4, the
      dumps' "view:" lines alike, 2026-12-25, the zone through DXC): 3.09 ms against Vulkan's 2.57. The water 0.85
      against 0.63 ("zone water", both renderers); the clouds' prepare 0.12 against 0.02 (the clouds' mask, below);
      the zone's light pass 0.27 against 0.17; the sun's cascades 0.29 against 0.22; the characters 0.25 against
      about 0.15; the sky 0.05. Less than Vulkan: the zone with its reflection (0.32 against 0.38), the lamps' cubes
      (0.15 against 0.22). Earlier dumps put the water at twice Vulkan's: their views were not the same (one camera
      pitched 12 degrees down at the water). FXC's unrolled wave loop and a 1x build without the sample mask were
      tried on the water and changed nothing beyond the dumps' spread.
    - [ ] The zone's shaders through DXC at shader model 6: FXC's build of zone.frag still takes about 1.4 times
      Vulkan's GPU cycles (after `HAILSTONE_FXC`). Built so where DXC is found (`HAILSTONE_DXC`, the native Linux one
      too, which signs): the zone's light pass 0.34 -> 0.26 ms (Vulkan's 0.16), its opaque pass the same (0.25), the
      water the same (1.16 ms); the zone's pipelines take about 0.8 s more to make the first time, behind the loading
      screen. Next: the rest of the module's shaders, if the characters' and objects' passes gain as the light did.
    - [x] Ground that reads its own detail layers (`render/ground_layers.h`, `zone.frag` `kGroundLayers`): the
      layers are no longer drawn over it (Jaggedpine's zone pass 0.94 -> 0.49 ms with Vulkan).
    - [x] Swaying plants' sun cascades drawn every few frames (`ShadowMotion::Sway`), at the wind's pace.
    - [ ] Characters wholly behind a wall not drawn while the view stands still (`render/depth_tiles.h`).
    - [x] The clouds' mask of the tiles that show sky: Vulkan's clouds.comp and cloud_mask.comp after the zone's
      pre-pass, the same choice (render/cloud_mask_choice.h). The clouds' prepare 0.124 -> 0.033 ms (Vulkan's 0.024),
      the GPU's frame 3.09 -> 2.98 ms (Temple of Marr at noon, the same view).
    - [x] The sun shafts in passes of their own (`shaders/sky_cover.frag`, `shaders/sun_shafts.frag`).
    - [ ] GPU visibility culling of the zone, and texture streaming.
    - [ ] Animation detail by distance (`animation_lod`).
    - [ ] Coarse Lamp Light's lamp light weighed at twice its work with Vulkan too, as with Direct3D 12
      (`kZoneLightModuleWeight`). On Windows (RX 7900 XT, at a frame cap) it saved power in Freeport's temple with
      Vulkan; it needs figures from RADV or another card, and West Commonlands rechecked on Linux, before Vulkan
      takes it.
  - Shared code, not GPU work, that each renderer still does its own way:
    - [x] What each renderer holds on the card, in the performance window and `/debug_perfdump`, under the same
      names (`rhi::Memory`, `VkContext::memory_report`), with the zone's outdoors, water and sun map need: the
      baseline for the memory items below.
    - [x] Characters' looks: the Vulkan renderer's appearance jobs (`render/actor_dress_queue.h`,
      `render/texture_claims.h`: up to four threads behind the loading screen, missing textures in the background,
      textures read without waiting for models) against `render/portable_actors.cpp`'s own single-thread loader.
      - [x] Step 1: the CPU half moved out of `ActorRenderer` into `render/actor_looks.h` (`render::ActorLooks`).
      - [x] Step 2: `PortableActors` takes its looks from `ActorLooks` and puts the plans up through the module
        (the GPU path; Metal's CPU-skinned path and the model viewers keep their own loader).
      - [x] Step 3: one particle texture registry and loader for both renderers (`render::ParticleTextures`).
    - [ ] Zone texture mip levels made during the zone build, on the workers; the module's zone prepares them as it
      uploads (`render/portable_zone_gpu.cpp` `make_gpu`).
    - [x] Particle textures: one registry and loader for both (`render/particle_textures.h`
      `render::ParticleTextures`); each renderer only puts the finished images up.
  - The picture, what Vulkan draws that Direct3D 12 does not:
    - [ ] Lamp shadows, with the characters' whole shadow by a fire and the grass and plants taking them
      (docs/graphics.md "Light shadows: a renderer module's"):
      - [x] The zone lights' cached cubes of the zone, read by the zone, the characters and the objects.
      - [x] Live cubes: the characters, the world's objects and an animated object's moving parts drawn over the
        cache copied into the live cube.
      - [x] The lights that move (the carried light, the spells') in their own slots.
      - [x] The occluder read back (characters hidden in a cache left out); the grass and plants taking the shadows.
      - [ ] Not planned unless measured: copying back only the touched rectangles. Direct3D 12 copies a depth
        image's whole layers only, so it takes a pass that writes depth; a whole cube at 512 texels is 3 MB.
      - [x] The moving fires' lights: the module's zone grid is made again when they change
        (`PortableZone::refresh_lights`, as Vulkan's `refresh_light_grid`).
    - [ ] The light probe grid and ray-traced light.
    - [ ] Motion for each character (TAA follows the camera alone), FSR 3 and frame generation.
    - [ ] The fog past the zone's edge (`rhi::Effects::zone_fog`), as OpenGL draws it.
    - [ ] Marks on the ground (footprints, ripples) and add-on geometry.
    - [x] The world's objects' and doors' full materials and wetness: they have had Vulkan's build, plan and
      object.frag, with the light grid, since `b0fcdf70` and `5295cdaf`; the gap table had not said so.
    - [ ] First-person items' particles and glows; 3D item previews.
    - [x] Nameplates hidden by depth, pixel by pixel, with Vulkan's `plate_depth` shaders (`rhi::kDepthTestsPlates`,
      docs/graphics.md "Name plates: hidden by geometry"). Checked in game.
    - [x] The fires in the water's planar reflection (Vulkan's `FireRenderer::draw_reflection`; the module's from
      `PortableEffects::compose`'s mirrored flame draws, docs/graphics.md "Fire").
- [x] An experimental OpenGL renderer for Windows and Linux, with the same fallback (docs/graphics.md "OpenGL").
- [x] OpenGL: draw the grass and the target ring (`rhi::Flora`, `rhi::Rings`), in the browser too.
- [x] A native Metal scene renderer for Apple Silicon, including grass, target rings and GPU skinning (docs/graphics.md "Metal").
- [x] Reduce Modern shadow, AO and MSAA work and separate GPU frame time from CPU waits on Metal.
- [x] Metal: draw for the GPU's tile memory, and time each pass (docs/graphics.md "Tile memory").
- [x] Metal: keep compiled pipelines between runs, and compile none in a frame where it can be helped (docs/graphics.md "Metal").
- [x] Metal: the target ring without splitting the scene (docs/graphics.md "Tile memory").
- [x] Metal: Apple's MetalFX as an upscaler, with macOS 26's frame interpolation (docs/graphics.md "MetalFX").
- [x] Metal temporal tile variants, two-channel MetalFX motion, scale reuse, shorter light lists and box-set pacing.
- [ ] Measure the Metal indirect and residency paths with API validation before considering them as defaults.
- [ ] Compare Metal output and frame times with Vulkan on a Mac, including Modern with one and three clients (docs/unknowns.md "Metal").
- [x] OpenGL: draw the zone, objects, particles and characters with Vulkan's shaders, lamp shadows included
  (docs/graphics.md "OpenGL").
- [ ] Compare the 21 recovered Dranik's Catacombs A banner placements and their lighting with a reference.
  - Open: heightmap lighting colour, glow maps in the classic look, moving-camera reflections with TAA.
- [x] Experimental GPU zone colour draws, hierarchical depth culling and distance bands on single-sample prepass depth.
- [x] Reuse synchronized character poses and stream nearby opaque HD character colours on demand.
- [x] Offer immutable object, flora, sky, weather and particle textures to the Windows GPU broker.
- [x] Experimental horizon AO, diffuse bounce, contact shadows, sun shafts, cloud shade, water reflections,
  terrain detail, foliage edges and mapped surface highlights (docs/graphics.md "Experimental rendering options").
- [x] Offer local lighting, contact-dependent shadow softness, terrain variation and world effects in both Display menus.
- [x] Check ray query lighting, meshlet culling and HDR encodings on a synthetic Vulkan scene.
- [x] Vary grass and terrain transitions and give named actor materials distinct sunlight responses.
- [x] Add an opt-in Vulkan ray query grid for indirect sunlight and nearby lights in real zones.
- [x] Offer ray lighting in both options menus, off by default and independent of presets.
- [ ] Check room transitions, wet tracks, grass recovery, material hints and spell impacts in live play.
  Check ray lighting on stairs and near thin walls, moving cameras and varying lamps. Measure zone loads
  and memory across GPUs. Evaluate meshlet draw cost and HDR presentation before enabling further options.
- [ ] Check moving cameras, dense crowds, recycled character slots and multiple water heights in a live session.
  Compare frame times, memory pressure and image stability on integrated and discrete GPUs.
- [x] Seek directly to the small mip levels of streamed zone DDS packs and defer full reads until needed.
- [x] Release streamed texture detail during zone preparation so CPU memory need only hold one full chain at a time for streamed images.
- [x] Stream HD pack mip levels for opaque zone scenery within the GPU budget (docs/graphics.md "Adaptive texture streaming").
- [x] Pack zone vertices and optimize opaque triangle and vertex fetch order with meshoptimizer (docs/graphics.md "Culling").
- [x] **Upscaling: a render scale** (`display.render_scale`, 50 .. 100 %) with AMD FSR 1 (EASU + RCAS, `display.sharpness`). Not seen in game or with /viewport.
- [x] **Hailstone Texture Studio: HD texture packs built from the player's files on their GPU** (ncnn Vulkan, the PBRify models).
  - A tool add-on in its own repository (projecthailstone/hailstone-texstudio), built on `src/texpack`; the add-on manager's tool kind (docs/addons.md "Tools") installs and starts it.
  - Options and the login screen's Settings (Modern) or More options (Gamepad) pick the pack (from the next start); Options starts the studio.
  - Open: an install from the real GitHub on Windows; measuring an integrated GPU (Intel Iris Xe), NVIDIA and Windows' drivers; the 17 live textures the decoder cannot read; a pack's settings changing without a new pack; a pack applied without a restart.
- [x] **Photo materials in built packs** (docs/graphics.md "Photo materials"). A classic zone's ground tiles rebuilt from Poly Haven's CC0 photo textures by the studio's rules, keeping the original's layout and colour; a zone file may set a material's colour in its art. The 34 classic outdoor zones built.
  - Open: the expansions' zones; the photos' repeat on large flat areas; a material tile preview in the studio; the studio's size estimate ignores the material tiles.
- [ ] **Relief on photo ground** (docs/graphics.md "Relief"). Built packs' photo material tiles get a height map from the materials' displacement (`relief` per material); the zones' opaque classic surfaces draw it with parallax occlusion mapping and its own sun shadow. Seen in the zone viewer (Qeynos Hills), not in a live session.
  - Ground Relief in Options (`display.relief`), off on the Low tier. The studio's rules set `relief` per material (hailstone-texstudio).
  - Open: the other 33 zones seen; the normal maps faded with distance (they show the photos' repeat); placed objects and EQG terrain; the upscaled textures (a height from their normal maps); the studio's size estimate leaves out the height maps.
- [x] Large repeated static props with matching lighting share geometry and keep their opaque cover-map casters.
- [x] **Model overrides** (docs/graphics.md "Model overrides"). Binary glTF models in a texture pack drawn in place of a zone's objects; collision stays on the game's mesh.
  - Open: doors and other moving objects (the object renderer); a scale or offset for hand-made models.
- [x] **Generated trees** (docs/graphics.md "Generated trees").
  - A classic zone's trees grown again as models fitted to the game's trunks and leaves, with photo bark, from the studio's rules. The 34 classic outdoor zones built (129 trees, dead trees and palms).
  - Near, middle and far levels (far as picture cards), about a tenth of the triangles; shadows draw coarser levels. Each kind stored once and drawn instanced; levels dither into each other; Options > Tree Detail Distance.
  - Pines thinned; the middle level keeps every card. Needles keep close to their spray's mean shade, to stop wind flicker and walking shimmer.
  - Open: the expansions' zones; palms' fronds hang less low than the game's; cut-out leaves thin out in smaller mips; EQG zones' trees; Greater Faydark draws about 1 ms slower than with the game's trees; the flicker not reproduced with a still camera; needles that still shimmer a little more than the game's trees, and broadleaf leaves.
- [x] **Scenery beyond the zone** (docs/graphics.md "Scenery beyond the zone"). Streams and cascades, high snow, rocks and young trees, rural landmarks, ships, moving flocks, weather and shared peaks in the Commonlands and Karanas.
- [x] **Distant ranges** (docs/graphics.md "Horizon hills: distant ranges"). Two layers of silhouettes under the modern atmosphere, shaped by the current zone and known exit directions, with lights at night toward selected cities.
- [x] **Horizon hills** (docs/graphics.md "Horizon hills"). Land past an outdoor zone's edges, built from the zone's own terrain and drawn with its ground, rock and water materials: rising into hills and mountains, the sea past a shore. Not yet in a session.
  - Trees on its woods: the zone's own, drawn far as pictures on crossed cards.
  - The land as generated terrain: warped hills worn by water drops and slumping, held off the zone's ground and the sea, cached per zone; coasts following the ground; rock, ground and sand splatted in one draw, the rock triplanar with its repeat broken up.
  - Open: no snow; the wear's gullies are finer than the 64-unit grid shows; one ground and one rock texture (the zone's most used); an EQG zone's terrain-tile materials unused (no land when the zone has no plain one); the lid over a pocket the zone closes round is flat.
- [x] **Zone edge fog** (docs/graphics.md "Zone edge fog"). A fog bank on the ground past an outdoor zone's terrain, marched per pixel through a field from the land's, with a soft swelling top and drifting patches. Not yet in a session.
  - Open: its colour is the haze's alone (no light on its top, no cloud shadow); it marches to sample 0's depth of an MSAA scene, so an edge against the fog keeps that sample's depth; tuned by eye, not against a reference.
- [x] **Neighbour zones, the world atlas and the distant copies removed.** They showed walls, filler and seams at the zone lines that no rule fixed across the game's zones. The land round a zone is its own (docs/graphics.md "Horizon hills"). The map's zone exits keep the zone-line grouping (`game/zone_exits.h`).
- [x] **Smoothed ground** (docs/graphics.md "Smoothed ground"). A classic zone's solid, opaque ground drawn with crease-aware smooth normals and curved PN triangles, up to 8 segments a side, within 1 unit of the flat ground, without cracks. Collision and everything the server measures keep the file's terrain; the zone flora stands on it. Not yet in a session.
  - Open: a larger offset would need feet and the server's spawns raised to the drawn ground; EQG zones drawn flat; no Options entry; the shadow cascades draw the refined triangles too.
- [x] **Zone flora for classic zones** (docs/graphics.md "Zone flora"): rules files of Hailstone's own, plants from a donor EQG archive, `+green` texel masks. Not yet in a session.
- [x] **Zone flora for every outdoor classic zone** (flora/default.txt). No plants under the zone's own roofs, ceilings and bridges, nor on water, built surfaces or rock; grown tile by tile round the camera. Checked over the 148 outdoor classic zones with tools/florascan; not yet in a session.
- [x] **Flora lit in the shaders:** the sun's shadow per pixel; sky, place light and lamps per vertex; bending round spawns standing in it; up to 262,144 plants a frame; climate families of donors. Not yet in a session.
- [x] **Zone flora's grass is a lawn built in the shaders** (no game asset): a patch per 3.2-unit square, blades at three levels of detail, wind, bending, tapered edges, the donors' kinds scattered over it. Not yet in a session, nor with the classic lighting.
- [x] **Fireflies and wisps over the grass at night** (docs/graphics.md "Fireflies and wisps"): swarms by the flora rules, drawn in the particle stream, faint lights, an amount slider.
- [ ] **Fireflies and wisps, open.** Look at them in a session: sizes, brightness and flash times, trails under the temporal upscalers and frame generation, each renderer. The zone viewer draws none.
- [ ] **Zone flora, open.**
  - A placed object's roof (a tent, a hut that is an object) still has grass under it.
  - Zones the default suits less well may want files of their own.
  - A dev-UI view to try rules in a zone and save them.
  - The Default grass preset (docs/graphics.md "Grass Preset"): the frame time on a steep, grassy view (Slope Thickness
    1,000 %, Far End Distance 647, tufts and full squares all the way out), and on a Low or Medium computer.
  - Moss Grass Height, and the Bloodfields, the Causeway and the Wall of Slaughter by their ground maps, in a session.
  - What skipping hidden grass costs in open ground, with Direct3D 12 and Vulkan.
  - The classic lighting and the bending in a session.
- [x] **Upscaling, temporal groundwork and TAA/TAAU** (docs/graphics.md "Temporal upscaling", `display.upscaler = taa`).
  - Projection jitter (Halton 2,3, FSR 2's phase count), kept off picking and the name plates.
  - Camera motion vectors rebuilt from depth; AO applied before the resolve.
  - Our own resolve at the view's size (proximity-weighted samples, YCoCg variance clip, Catmull-Rom history, luma-weighted); the post pass at the view's size, RCAS after it.
  - History reset on zone-in, camera cuts and resize. Not yet in a session.
- [x] **Upscaling, temporal: motion and reactive mask** (docs/graphics.md "Temporal upscaling" 6). The scene pipelines write motion (wind sway, bones, door and object transforms, flora and lawn); a reactive mask from blended and additive draws. Not yet in a session, so characters and doors are untested on screen.
- [ ] **Upscaling, temporal, open.**
  - A negative texture LOD bias below a render scale of 100.
  - The bloom from the resolved picture.
  - Held items and other attachments keyed for their motion.
- [x] **Upscaling: AMD FSR 3.1's upscaler** (`display.upscaler = fsr3`, docs/graphics.md "AMD FSR 3.1"). The SDK v1.1.4's GLSL passes vendored (MIT), compiled by our CMake, run by our own host side on the temporal upscaler's inputs; its own RCAS at display.sharpness; auto exposure. Not yet in a session, nor on a GPU other than the developer's.
- [ ] Upscaling, FSR 3.1: try a transparency-and-composition mask for the water.
- [x] **Upscaler providers** (`display.upscaler = <name>`, docs/graphics.md "Upscaler providers", docs/plugins.md, `sdk/hailstone_upscaler.h`).
  - Temporal upscalers from outside the client, as add-ons of the kind `upscaler` in `upscalers/<name>/`; loaded at start from a copy, their instance and device requirements checked and added.
  - Run in FSR 3.1's place; FSR 3.1 or taa when one is missing, refused or failing. The example provider is a linear blit.
  - Tested in the zone viewer on the developer's AMD GPU, under MSVC/Wine with the XeSS and FSR 4 add-ons, and on Windows on an Intel Iris Xe tablet (XeSS runs; FSR 4 refuses the Intel GPU for FSR 3.1).
  - Not yet in a session, with the camera moving, or on an NVIDIA GPU.
- [x] **Upscaler add-ons, each in its own repository** against `sdk/hailstone_upscaler.h`, released as 1.0.0 for clients from 0.7.2-beta.
  - Intel XeSS (projecthailstone/hailstone-xess): Windows only (the SDK ships no Linux build); any vendor's GPU.
  - AMD FSR 4 (projecthailstone/hailstone-fsr4): on Windows AMD's runtime, RX 7000 and 9000 only; from 1.1.0 on Linux x64 and arm64 Vela's fsr4vk provider (GPL-3.0, FSR 4.1.1 INT8) on any GPU with the Vulkan features it needs. Run on an RX 9060 XT (RADV) and an AYN Odin 3 (Adreno 830, Turnip).
  - NVIDIA DLSS is not planned: its licence forbids use under an open-source licence and puts logo and approval duties on the application.
- [ ] AMD FSR 4 add-on: the FidelityFX SDK's licence file lists its signed DLLs under MIT; confirm that with AMD.
- [x] Upscaler add-ons: XeSS and FSR 4 are listed in the add-on index (since 0.7.2-beta).
- [x] **Frame generation** (`display.frame_gen`, docs/graphics.md "Frame generation"). An in-between frame from the temporal upscaler's motion and depth (scatter at t = 0.5, holes from the last frame, reactive pixels from this one); the UI composited sharp over both; FIFO with one more swapchain image. Seen in a session with validation. Not on a GPU other than the developer's, nor on a variable refresh rate screen.
- [ ] **Frame generation: pace by the measured frame time** (kettle-framegen's) instead of FIFO alone, so a game that cannot hold half the refresh is not stuck at a third. Consider a 3x/4x mode for 240 Hz screens.
- [x] **Doors.** Orientation matches SetEulerRotation512 (655 of 665 hinged doors in 21 zones fit their doorways); invisible switches block movement as in the original; Harbingers' BCN loads from its .mds (c34ca9e, d59971c). Walked live.
  - Open: BCN's actordef name, piece and animation; the door-angle sign.
- [x] Lighting: characters and doors take the light of their place (ambient probe), tinted baked light balanced (192ec47).
- [x] EQG terrain: keep its baked RGB and sky-light alpha from a matching `<TER file basename>.lit` sidecar, without applying the terrain placement transform.
- [x] **EQG static `CBGG1` / `CBSG1` materials:** packed RG normals, blue glow and alpha gloss decoded; modern HDR glow for authored self-illumination and additive zone rays. The channel layout is not confirmed (docs/unknowns.md, EQG packed surface maps).
- [x] **EQG packed surface maps on characters** (ef55a2a; docs/graphics.md). The actor renderer takes `EffectParams::packed_normal` and `glow` (`render/actor_surface.h`), so an EQG character or Hero's Forge piece on `CBSG1` reads its packed map as RG normal, glow and gloss.
- [x] **Flags on poles ripple in the wind** (docs/graphics.md "Wind"): the Plane of Knowledge's rooftops and other zones' flags.
  - [ ] Look at them live with Vulkan, Direct3D 12 and OpenGL: the ripple's height and pace, both sides' light, the sun's shadow.
  - [x] Flags and banners hanging from a bar (the Plane of Knowledge's 128 banners): a gentler sway from the top edge, hardly any indoors.
  - [x] Those the files do not animate, where the cloth has a material of its own (28 objects).
  - [ ] Look at those live: the bar and pole keep still, and no stiff sign sways.
  - [x] EQG zones, by the same rule: about 1,960 placed in 53 zones of the binary format, and those of the other format.
  - [x] Those built into an EQG zone's own mesh: 75 in Dranik, 48 in Sanctum Somnium.
  - [ ] Look at EQG zones live: Dranik (a placed one sways), Sanctum Somnium, the Library (its carved boards keep still), Erillion.
  - [ ] Those with cloth and bar in one material (Takish-Hiz, Crescent Reach, Thundercrest, the rebuilt West Freeport): still.
- [ ] EQG `AddAlpha` HDR gain: decide whether the modern lighting's 2.5x applies to every EQG zone's additive surfaces or only where it was checked (Forgotten Halls).
- [ ] **Indoor lighting: tune Forgotten Halls' overall readability** (docs/graphics.md "Modern lighting"). Terrain lighting and packed material channels are restored: lamp pools back, sunlit bands gone, but the room is darker overall. Then check other indoor and outdoor zones.
- [x] Spell particles: the EDD billboard modes (flat and axis), animation-started actor emitters (look-surfaces; billboard meanings read from names, not traced).
- [x] **Spell particles traced from EQGraphicsDX9.dll:** CreateEmitter's counts and capacity, the update's emission, spawn shapes, motion and ramps, the quad builder's billboard modes. What the update reads from the actor and the creator's arguments are in unknowns.md.
- [x] Audio: the local player has no loop sound in the original; `/reversesound` has no effect in RoF2, here it swaps the whole output's channels (our choice) (f7b19af).

### Updates (docs/updater.md)
- [x] **The updater:** the signed manifest from the release feed; core, browser and installed plugins downloaded as their own packages, an unchanged one skipped; install at quit with Restart now; rollback of a cut-off install or a version that does not start; the notice in both packs' login screens and the client's own. Run for real on Linux against a local HTTP server (`hailstone_sign try`, packages from `make_update.py`).
- [x] **The login screen's corner:** this build, whether it is up to date, What's new (this version's part of the shipped CHANGELOG.md) and the GitHub page, in both packs and the client's own. Open: seen with a real update check.
- [x] **The login screen laid out again** (both packs): characters first, the account form a click away, a top bar (Modern) or pages (Gamepad) for the servers, settings, box set and add-ons, a first-start setup (`login.first_login_done`), and each error's fix beside it (`status.kind`). Unit and UI pack tests, screenshots in the dev client. Open: a live login and box set against the test server with the new screens; a first start from a truly fresh install; the client's own ImGui screen (`ui/dev_screens.cpp`) keeps its old layout.
- [x] **Gamepad box set tools** (docs/gamepad.md "The gamepad pack's pre-game screens"): tags, Start minimized, Several at once, Copy settings with Undo, export / import through the clipboard and one password for several accounts, through Modern's `hs.LoginDo` calls. UI pack test; not tried live.
- [x] **Box sets for big boxes** (both packs): named sets per server (`boxsets.ini`), start spacing (a fixed delay, or wait until fewer than N load), grid arranging, background frame rate, relaunch after a crash, retries on connect errors, a launch view (`hs.BoxLaunch`, BoxLaunchWnd), tags, bulk edits, export / import, one password for several accounts, and copying a character's settings to others with Undo (`core/character_copy.h`). Unit, Lua bridge and UI pack tests. Live on the stock PEQ test server: a three-account set with an 8-second delay and the grid (two characters reached the world, a characterless account stopped at character select, `quit` through the command file closed a window). Again live: Copy settings from Hailtest to Hsprobe (files, backup and Hsprobe's layout in the world) and Undo after a restart (Hsprobe's files back byte for byte); Wait until ready with one loading at a time; a window killed with SIGSEGV started again and re-entered the world; `focus` taken; Close all camping every window.
  - Open: a live launch of a big set (dozens of windows, Wait until ready under load), the Playing tab's buttons clicked by hand (Focus raising a window on KDE), the grid on two displays; only one launch runs at a time; the ImGui login screen (`ui/dev_screens.cpp`) only plays the picked set.
- [x] The repository (or a public one for releases) has to be public: GitHub answers 404 to the client for a private one's releases. Public from 0.5.0-beta (AGENTS.md "Git workflow").
- [x] A release key (`hailstone_sign keygen`, the public half in `update-key.pub`); builds without it have no updates.
- [ ] Complete a Windows update from a real feed with WinHTTP and the browser files.
  - [x] Run a Windows scratch install over the running executable and loaded DLLs, then test startup and rollback.
- [ ] Windows: a power cut between moving the running `hailstone.exe` into `previous/` and moving the new one in leaves no program (docs/updater.md "Limits and open points"). Linux and macOS keep the old file until the new one replaces it in one rename (hard link into `previous/`); Windows cannot replace a running program's file, so an order without that moment is still to find (a launcher stub, or a staged name the next start swaps in).
- [x] The box set's other windows (`--box-child`) have no updater and fetch no add-ons: only the first window downloads and installs (tests/updater_test.cpp).
- [x] **Box set New account** (both packs): an account and its character added to a set without a login (`ui::box_add_account`, `hs.LoginDo("boxAccountNew")`); the character unchecked until a character select lists it. Unit and Lua bridge tests; the login screens' card and page are not driven by a test. Not tried live.
- [x] **Box sets imported from MacroQuest's AutoLogin** (both packs; `ui/mq_import.h`, docs/layout.md "Box sets"): login.db's profile groups, accounts and passwords. Unit, Lua bridge and Gamepad pack tests on made-up files; an import of a real login.db on Windows (MSVC), and a login with an account from it.
- [x] **Box sets started from the world** (both packs): BoxLaunchWnd lists the server's sets, ticks for this run only, characters already online greyed out, and Start adds the ticked ones to this window's launch (`hs.BoxSets`, `BoxLauncher::add`). The window that started a set writes its own status file while it plays in it. Unit, Lua bridge and UI pack tests. Open: not built or run yet; not tried live (a solo login starting a set, a box window starting the rest, the grid in game).
- [ ] **Headless boxes with one display** (docs/research/headless-boxes.md): box processes with no window, GPU or render assets stream their packets to one display client, which keeps a read-only copy of each box's state, attaches to any of them and sends the box commands. Built: the box (`hailstone_box`, steps 1a and 1b) and the forwarding table (1c); the stream, the display's copies and attaching are not.
  - [ ] What a box window reads and the box does not set (`gap` rows of `tools/data/box_ui_host.txt`): the forced modifier keys of a
    script's clicks, Lua Social's web, the Find and Bazaar actor guide, the item and appearance 3D previews (the display's renderer); the Options
    window's interface page (`interface_list`, `interface_status`: the pack list's details).
  - [ ] World clicks while a box is shown on a placed item are not sent to the box yet (`ClientApp::box_world_click`:
    spawns, doors, ground objects and the ground's drop are, and a ladder is climbed by the display, which moves the
    body by default). A placeable item on the cursor dropped on the ground is asked to drop, not to be placed (the
    window's `re_place_cursor_item`). Ladders not tried live (the mock has none).
  - [x] The connection's own switches (`cast_put_down`, `emu_stacking`, `pack_stacks_first` and the rest,
    `app/connection_settings.h`) apply to the box's connection: from hailstone.ini as it is made, and as the display
    reports one its Options window set (kept for the run). The plugins' EQ menu entries in the box's menu are the box's
    plugins'. A pack-wide setting a box window sets goes to the display, which saves it (`SetPackSetting`). Box tests.
  - [ ] The forwarding table's opcodes still `unknown` (`tools/data/forwarding_rof2.txt`, 288 of 589): check each one's handler and make it `state`, `presentation`, `local` or `sent`. Unknown is forwarded and kept for the whole login, so each costs bandwidth and catch-up size, not correctness.
- [ ] A lock between Hailstone windows the client did not start (two copies opened by hand): each still has its own updater and add-on manager on the same `download/` and `addons/` files.
- [ ] A release job in CI (packages, manifest, signature, upload).
- [x] **Crash reports of release builds name functions:** release and nightly builds keep their debug information aside (`HAILSTONE_SEPARATE_SYMBOLS`, `release-symbols/<version>/<platform>/`), Linux reports carry the build ID, and `tools/symbolize_crash.py` names their frames (docs/hardening.md "Crash reports from release builds").
- [ ] Crash symbols, open: a Windows minidump is read by hand in a debugger (nothing automates it); macOS keeps no symbols; a plugin's or SDL's frames are not named by the tool.
- [x] **Release images pinned by digest.** `linux.Dockerfile` is pinned by digest with an apt snapshot date; MSVC 17.14 and SDK 10.0.26100 in `msvc_setup.sh` (docs/updater.md "Making a release").
- [x] **macOS arm64 releases:** a plain folder like Linux's with MoltenVK beside the binary; built, tested and signed ad hoc by the macOS workflow (docs/ci.md "macOS arm64"), packed and signed into the manifest locally. No Developer ID or notarization, by choice: players clear the quarantine (README.md).
- [ ] **macOS on a Mac.** Only the build and headless tests have run.
  - The client on Apple Silicon: MoltenVK's device features, the window, input, audio, the Keychain.
  - An update installed there.
- [ ] **macOS: the saved passwords use deprecated Keychain calls** (SecKeychain, deprecated since macOS 10.10; Apple Clang warns, `platform/credentials.cpp`). SecItem's calls replace them.
- [ ] **macOS: the startup error for a missing Vulkan** names the graphics card makers' drivers (app/startup_error.cpp); on macOS it would be the missing `libMoltenVK.dylib`.
- [ ] Resumable downloads (HTTP range requests) instead of starting over.
- [x] **A feed that went back:** a signed manifest older than the newest one the feed showed before (`update/feed-seen.txt`) is reported, not called up to date (tests/updater_test.cpp). A feed frozen on one manifest is not detected, by choice: no re-signing schedule (docs/updater.md "A feed that went back").

### Group and raid pings
- [x] Built-in Beacon wheel, automatic group and raid audiences, bindings, per-character options and ignore handling.
- [x] Use OP_HailstonePing for same-zone markers and keep readable chat calls on servers without the Lua relay.

### Add-ons (docs/addons.md)
- [x] Per-server add-on UCS controls in Modern and Gamepad. A server extension can suggest a shared default of up to 1,000 sends per rolling minute. Off, fixed limits and the player's override lock take priority.
- [x] UCS messaging between players for Lua scripts and compiled add-ons, with per-add-on channel choices, quiet automatic membership, topic filtering and bounded sends. Covered by the in-process UCS peer without a server configuration file.
- [x] The manifest and GitHub link parsers, the library header reader; `tools/make_addon.py`, and `hailstone_sign` for add-on manifests.
- [x] **Install and uninstall from a GitHub link on the login screen**, scripts and plugins: content rules, the Lua and library checks, `addons/installed.txt`, a journaled install undone when cut off. The server's own listed and not removable. The Modern pack's card, the Gamepad pack's page and the client's own window.
- [x] **The add-on store:** every add-on of the signed add-on index with its manifest (held to the index's name and key), Install through its card; the Modern pack's add-ons card beside the characters card.
  - Open: listing the real index live, and index lines for add-ons beyond Project Triune's.
- [x] **Find servers** (docs/server-index.md): the signed server index from projecthailstone/hailstone-server-index, on the Modern pack's Servers card, a Gamepad page, the client's own window and the first-start setup. Add saves a listing as a server and offers its required add-ons' cards one after another; a saved one is offered the list's new address.
  - Open: the list fetched live by a released client; a live login through a listed server; the listing policy.
- [x] **Lua Scripts window** (`ScriptsWnd`, both packs, the EQ menu's Lua Scripts row, Gamepad More > Lua Scripts).
  - Every script in the folders with its state; Run / Stop / Pause; the reason a script may not run.
  - A per-character Autorun list (`scripts.ini`), started at the login's zone-in, not again at a zone change.
  - Seen live in both packs 2026-11-18.
- [x] The manifest's `caps` as a ceiling on what an installed add-on gets (`plugin::Policy::set_ceilings`).
- [x] **Plugin and add-on windows confined in the UI's Lua state:** their own globals; `hs` / `ui` / the libraries read-only; their code and every `hs` function they took run under their capabilities; text-only loads; `dofile` kept to the plugin's and the pack's folders.
- [x] An update's approval holds only for the capabilities and version the player saw.
- [x] **The player's word wins over a check under way:** an add-on removed meanwhile is not installed again; auto-update switched off meanwhile is not overridden; an update keeps the switch as it is at install time.
- [x] Scripts started by a script or plugin get no more than their starter; `scripts/config/` never runs as code.
- [x] **Permanent actions asked by code other than a shipped pack's own** (a character's delete, a bulk destroy, from a script, a plugin window or an add-on interface) are asked in the client's own window (`UiHost::client_confirm`), which no Lua code sees or answers. A script's stock-window click, `/notify` or `Window[...].Child[...].LeftMouseUp` on ConfirmationDialogBox's Yes is refused while that box asks a destroy's question (an item's destroy, a guild's disband).
- [x] **A server's compiled plugins load only once the player allowed their bytes for that server** (`servers/<profile>/plugin_approvals.txt`). The prompt in both packs and the client's own; changed from the add-on list.
- [x] A module runs only in a script it may do as much as: an add-on's module is refused in a script that may do more.
- [x] **Binding a command needs 'commands'.** Scripts and plugins cannot shadow the game's or the client's own commands (`Hooks::new_guest`, `reserved_command`).
- [x] The clipboard (`ui.GetClipboardText` / `SetClipboardText`) only for scripts with every capability.
- [x] A script's or plugin's `/plugin <name> load` never shows the consent question; only the player's own asks again.
- [x] Values between Lua and plugins: cycles refused, a budget of values and bytes (`plugin/lua_value.h`).
- [x] Script and module names stay inside the script folders (no absolute names, no links out); the config check canonical and case-insensitive.
- [x] `mq.pickle`: a script without every capability gets `scripts/config/<script>/`.
- [x] **Scripts' tables cannot have `__gc`:** a finalizer at the close registered hooks as the client's own, keeping the freed script. Nothing is registered while a state closes.
- [x] A Lua social's dry run does nothing but note its commands and waits; `hs.LuaSocialDryRun` needs `commands` and `actions` from a plugin.
- [x] The Lua bridge checks its arguments before it makes C++ strings (an error longjmps past them: Lua is built as C).
- [x] `mq.imgui` windows held to the 5 s runaway limit, also after a hook ran; a window that destroys windows no longer reads past the list.
- [x] `mq.delay` and the hooks' number answers defined for NaN, infinities and huge numbers.
- [x] `${Int[...]}` and `float.Int` defined for NaN, infinities and huge numbers.
- [x] `mq.TLO` values' metatable locked, so a script cannot swap in a `__gc`.
- [x] **`require('lsqlite3')`, `require('lfs')` and `mq/PackageMan` built in** (docs/plugins.md "Databases and files"): SQLite in `mq.configDir`, held to the runaway limit, a size and a count, no ATTACH of a file; LuaFileSystem's API over `std::filesystem`; MQ's PackageMan installing nothing. Unit tests only; not built with MSVC, not tried with a real MQ script.
- [x] **lazbis's needs** (scripts/lazbis): `bit32`, `debug.getinfo`, `mq/icons`, `mq.CreateTexture`, MQ's chat link functions, the ImGui calls it uses, `${Window[window/child]}`, `${MacroQuest.Path[resources]}`, `${Plugin[mq2mono]}` for HSMono, the Expedition window's lockout columns in the original's order. Unit tests only; not tried in game.
- [ ] **lazbis, still open:** `/link <item>` (MQ2LinkDB, a plugin of its own).
- [x] **Script folders:** scripts run from `scripts/lua/` only, shared modules in `scripts/lua_modules/`, every script's settings in its own `scripts/config/<name>/` (made at start; `${MacroQuest.Path[config]}` gives it while a script asks). What is left in `scripts/` itself moves into `scripts/lua/` at start or at `/lua run`; settings are not moved.
- [ ] **HSMono programs' settings folders.** A host function giving `scripts/config/<program>/` (E3 in `scripts/config/e3/`), and HSMono answering `${MacroQuest.Path[config]}` with it for each program; the HSMono side is in its own repository.
- [ ] **lsqlite3's callbacks:** `create_function`, `create_aggregate`, `create_collation`, `busy_handler` and the hooks, each run inside a protected call of its own (as `exec`'s callback now is) and on the thread that runs the statement, then put back.
- [x] **MQ's `Math` TLO (its Calculate arithmetic), `If` and `Range`,** and the rest of MQ's int, float and string members with MQ's edge cases (`mq/calc.h`).
- [x] The TLO members E3 reads on `Me`, items, spells, `Target`, spawns and `Group` (aggro, AAs, disciplines, gem and cast timers, augments, item links, the client's own stacking rules for `StacksWith` / `WillLand`). Unit tests only; not tried with E3.
- [x] MQ's `FindItemBank`, `FindItemBankCount` (the bank and shared bank, bags included, by name or id) and the top-level `AltAbility` (any AA the table holds; a name's rank: docs/unknowns.md). Unit tests only.
- [x] `MoveUtils.Stuck` (MQ2MoveUtils' TLO), from the walk's own stall test. Unit tests only.
- [ ] `Spell.StacksWithDiscs` (its spell column is not decoded) and other MQ plugins' TLOs (`DanNet`, `NetBots`) and `Defined`, which E3 also reads.
- [x] **MQ's Lua actors** (`require('actors')`, docs/plugins.md "Actors"): dropboxes, sends, calls and their replies, in one client and between the clients on one machine over a ZeroMQ mesh with presence files (no hub). Unit tests, and two meshes in one test over loopback; not tried with real scripts (lazbis, buttonmaster) or with two running clients.
- [ ] **Actors over the LAN.** Clients on other machines: a peer list in `hailstone.ini`, a shared key, CURVE (libzmq's own tweetnacl), and the publisher bound beyond loopback only when it is set.
- [ ] **Actors for compiled plugins and HSMono.** SDK host functions over the same post office (MQ's `AddActor`, `SendToActor`, `ReplyToActor`), with an ABI bump.
- [x] `Window[name].Open` from the connection's state for the windows that mirror it (casting, spell book, loot, merchant, bank, trade, give, dialogs, `pack1`..`pack10`), with no UI needed. Unit tests only.
- [x] **E3's /notify, UI-independent.** `/notify` (leftmouseup, rightmouseup, listselect, tabselect, newvalue) with MQ's child names (game/window_notify.h). What E3 presses runs from the client's state, UI or none, and the stock windows read the same state: the confirmation's question (`answer_confirmation_question`), the task offer and respawn option picked (`TaskOffers::selected`, `respawn_selected_option`), the merchant's item and Show All (`MerchantSession::considered`, `merchant_show_all`), the Alt. Currency pick and Display Missing, the quantity dialog's slider and box (`UiHost::quantity_entry`). Unit tests only; not tried with E3 or in game.
- [x] **E3's window reads, UI-independent.** `Window.Child[name]` (`Text`, `Enabled`, `Value`, `List`, `Open`, `Name`) from the stock windows' own state (`UiApi::window_child`: the answers they draw with, nothing drawn needed), the methods `DoOpen`, `DoClose`, `LeftMouseUp` and `RightMouseUp` acting as they are read (a click as `/notify` sends it), and `/invoke`. Unit tests with no ImGui context or Lua; not tried with E3 or in game.
- [x] **A headless client's UiHost.** /notify's state and the scripts' Window reads live in UiHost and the stock windows (UiApi), which need no drawing: `update_ui_host` runs every frame whether or not a Lua UI is loaded, and the windows' key, mouse, frame and screen reads answer "none" without an ImGui context (app/ui_input.h). The headless box (`hailstone_box`) makes UiApi over its own UiHost with no Lua UI or renderer and runs `begin_frame` with no UI frame, so the cursor's mouse handling is skipped (docs/research/headless-boxes.md, 1a-4). Mock server only.
- [x] MQ's `Raid` and `Corpse` TLOs, and `Me.Invulnerable`, `Mount`, `CurrentFavor`, `TributeActive`, `SpellShieldBonus`, `SpellDamageBonus`, `PetBuff`, and the spells' `CounterType` and `CounterNumber`. Unit tests only.
- [x] **Spawn searches follow MacroQuest's words and matching rules** (`mq/spawn_search.h`): spawn types, pets, 3D radius, named test, group, raid, guild, xtarget, light, player state.
- [x] **The alerts key** (CMD_HISTORIC_ALERTS, __ExecuteCmd case 168) toggles AlertHistoryWnd in both packs; listed with its Shift+H default. Seen live in the Modern pack.
- [ ] **MacroQuest's alert lists:** `/alert`, and the spawn search's `alert`, `noalert`, `nearalert`, `notnearalert`. None kept yet, so those words act as with an empty list.
- [x] **The spawn search's `next` / `prev`** walk `/target`'s matches from the current target, nearest first; MQ measures from the old target and sorts by flat distance (docs/plugins.md).
- [x] **`mq.event` patterns match as MacroQuest's Lua events do (Blech)** (`mq/event_pattern.h`).
  - Case-insensitive; every `#...#` up to the first place the next literal is.
  - `#name#`, `|${...}|`, `##` / `||`; arguments by number with gaps.
  - Item links shown as their text unless `keepLinks`.
- [x] **Host functions only on the client's thread.** Off-thread calls do nothing (`MainOnly`); the caller has no capabilities there.
- [x] C++ exceptions out of a plugin caught at every entry point (`guarded`); a failed `InitializePlugin` leaves nothing registered.
- [x] `web_state` fills what a shorter `HailstoneWebState` holds; its `size_t` size kept for ABI 3.
- [ ] **The server plugins' prompt live.**
  - A first visit to a server that ships a plugin (NMS).
  - Allow mid-zone and Don't allow, in both packs and with a gamepad.
  - Whether a server extension allowed mid-zone needs the next zone-in.
- [x] **Plugin windows: the pack's global tables are views.** Plugin functions left in the pack's global tables (`GPSTATE`, `modern`, `ui_palette`) used to run as the player; the plugin now sees those tables through views that make what it writes run as the plugin (and stop when it unloads). The views refuse setmetatable, rawset and `__gc` (ui/lua/lua_host.cpp).
- [x] **Plugin windows: the pack's functions are wrapped.** What they return or raise reaches the plugin as a view; the pack's arguments to a plugin's callbacks are views; `getmetatable` gives a view of a metatable the plugin did not set (ui/lua/lua_host.cpp).
- [x] **A function or table a plugin passes to the pack is wrapped** (as an argument to a pack function, or returned or raised from a callback): it reaches the pack as what the plugin leaves in a shared table does (`push_export`: a table as an owned view, a function as the plugin's), so a pack function that keeps it and uses it later runs none of the plugin's code as the player (ui/lua/lua_host.cpp `call_pack`, `call_as`).
- [x] **Auto-update:** the check at start (`addons.check_hours`), locally modified files, files moved only at the login screen, approval when the caps grow.
- [x] **Pending add-on notices:** the startup check includes add-ons with auto-update off. The login notification opens the installed list for pending updates and repository removal requests.
- [x] Signatures: the key pinned at the first install, an update with another key (or unsigned) refused.
- [x] **Suggested add-ons:** the signed add-on index (projecthailstone/hailstone-addon-index) and a server's `[addons] suggest`. A line on the server select; Look at it / Not now / Don't ask again on the login screen, in both packs and the client's own. A suggestion's card held to the index's name and key.
- [ ] Suggested add-ons live: a first login to Project Triune from a fresh install, with the real index on GitHub.
- [ ] Add-ons against the real GitHub: a public repository's release and branch, through GitHub's redirects to its asset hosts (unit tests and an in-memory GitHub only).
- [ ] Add-ons on Windows (the WinHTTP final-address check compiles; not run) and a plugin add-on on macOS.
- [x] **Plugins' WebSocket connections** (`ws_*`, docs/plugins.md "WebSocket connections"): the system's libcurl on Linux and macOS, WinHTTP on Windows. Unit tests against an in-process `ws://` server.
  - The default Windows back end passed the loopback tests. Still open, a close while connecting waits for WinHTTP's timeouts there (asynchronous mode would end it at once); `wss://` (TLS) is not unit tested; macOS untried (its own libcurl is too old).
- [x] **A `core` package does not write over an add-on's plugin folder:** its files in such a folder are left out of the install (5df5960; docs/addons.md).
- [x] **Dependencies between add-ons** (`requires` / `wants`): each offered on its own card after the add-on (the index first, else the record's source), an add-on that waits until what it requires runs and stops with it, `mq.addon` and the host's `addon_version`, the rows' notes (docs/addons.md "Dependencies"). Unit tests, test hosts and an in-memory GitHub.
  - Open: a dependency's card from the real add-on index; an add-on with `requires` released and installed from GitHub; a plugin that requires a script, live.

### MacroQuest TLO gaps (docs/scripting-reference.md)

Measured against MacroQuest's emulator branch (`src/main/datatypes/`, `MQDataAPI.cpp`) for the RoF2 build: its member lists per type against `mq/tlo.cpp` and `mq/tlo_game.cpp`. Each item follows MQ's member names and NULL rules, with unit tests; check MQ's getter before guessing a value, and add a row to docs/unknowns.md where it cannot be confirmed.

Not wanted: what MQ's RoF2 build leaves out (`AdvLoot`, the keyring TLOs `Mount` / `Illusion` / `Familiar` / `TeleportationItem` / `ActivatedItem` / `EquipmentItem`, `TradeskillDepot`), members it answers NULL for in that build (leadership experience pieces, personas, subscription, most post-RoF2 alt currencies), and MQ's own internals (`MacroQuest.Parser` / `MQ2DataError` / `SyntaxError`).

Not ported, by decision:
- The macro engine's TLOs: `Macro`, `Defined`, `SubDefined`, `Alias`, `Type` (and MQ's `timer` type with them).
- `AutoLogin` and `FrameLimiter`.
- Probably not, unless a script gives a good reason: `Alert` (`alert`, `alertlist`), `LastSpawn`, `NamingSpawn`.

**First, in this order** (what rgmercs, a large MQ Lua script, reads and Hailstone lacks; calls / files in its tree):
1. [x] `MacroQuest.BuildName` (`Emu`), the `Lua` TLO (`Script[name]`, `Dir`; no process ids or kept return values), `Nav` (MQ2Nav registers both names). Unit tests only.
2. [x] Spell ranks and effects: `Rank`, `RankName`, `BaseName`, `Trigger`, `AutoCast`, `Stacks` / `NewStacks` / `StacksPet`, `HasSPA`, `NumEffects`, `Attrib`, `Base2`, `Max`, `Calc`, `Extra`, the reagents, `SpellGroup`. Unit tests only.
3. [x] `FindBuff` on `Me`, `Target`, `Pet` and spawns, with MQ's buff search (`mq/buff_search.h`). Unit tests only.
4. [x] Actions: `auratype.Remove`, `buff.Remove`, `Me.Stand` / `Sit` / `StopCast` / `Dismount`, `Spawn.DoTarget` / `DoFace`. Unit tests with a stand-in runner; not tried in game.
5. [x] State, done (unit tests only): `Me.HaveExpansion`, `Target.AggroHolder` (the target's current target, from the aggro meter), `Me.Haste`, `raid.MainAssist`, a song's `ID` numbered in the song window, `LocYXZ` / `MQLoc` / `EQLoc`, `PlayerState`, `Me.BlockedBuff` / `BlockedPetBuff`, `AbilityTimerTotal`, `GroupAssistTarget` / `RaidAssistTarget` / `GroupMarkNPC` / `RaidMarkNPC`, `xtarget.TargetType`, `Beneficial` and the buff shortcuts on `Me` and `Target`. What is left of it is in the lists below.
6. [x] `Me.Skill`, the `Skill` TLO, `CursorAttachment` (unit tests with a stand-in hook; not tried in game), and the common `item` stats (unit tests only). What is left of it is in the lists below.

The lists below name only what is still missing (checked against the registered members 2026-12-08).

**Open questions from the work above:**
- [ ] `Hovering`, `HeadWet`, `AARank`, `Animation`, `FloorZ`, `CanEngage`, `Fleeing`: their data is not decoded, or MQ's test is not read yet.
- [ ] `Me.SkillBase` and `Me.SkillCap`: which of the client's functions MQ's `GetBaseSkill` and `GetPcSkillLimit` are in RoF2 is not settled.
- [ ] `Me.XTarget[n]` is NULL for an empty slot, where MQ gives an xtarget, so its `TargetType` cannot be read there.
- [ ] `Me.Zoning`: MQ's read has a side effect.

**Small, self-contained members:**
- [ ] The spell counters on `buff`: `TotalCounters`, `CountersPoison` / `CountersDisease` / `CountersCurse` / `CountersCorruption` (`Me`'s are done).
- [ ] `class`: `CanCast`, `PureCaster`, `PetClass`, `HealerType`, `ClericType`, `DruidType`, `ShamanType`, `NecromancerType`, `MercType`.
- [ ] `time`: `Format`, `Hour12`, `Time12`, `Millisecond`, `MillisecondsSinceEpoch`, `MillisecondsSinceMidnight`; `timestamp`: `Days`, `TimeDHM`, `Float`.
- [ ] `altability`: `ShortName`, `ShortName2`, `Category`, `Index`, `NextIndex`, `CanTrain`, `PointsSpent`, `MyReuseTime`, `AARankRequired`, `RequiresAbility`, `RequiresAbilityPoints`, `Expansion`, `Flags`.
- [ ] `raid`: `MasterLooter`, `Looter`, `Looters`, `MarkNPC`, `Invited`.
- [ ] `mercenary`: `Stance`, `AAPoints`. `pet`: `Stance`, `Taunt`, `Hold`, `GHold`, `SpellHold`, `ProcHold`, `Stop`, `ReGroup`, `Resume`, `Focus`.
- [ ] `switch`: `Toggle`, `Use`, `LineOfSight`, `DefaultHeading`, `Target`. `zone.ZoneFlags`, `plugin.Version`, `bandolier.Activate`, `augtype.Infusable` / `Solvent`.
- [ ] `merchant`: `Buy`, `Sell`, `SelectItem`, `SelectedItem`, `OpenWindow`, `CloseWindow`, `Full`.

**Larger member sets on existing types:**
- [ ] **`item`:** `CanUse` (which of the client's CanUseItem variants MQ's `CanUseItem(item, false, false)` is, is not settled), `InvSlot` (MQ's comes from the UI's slot windows, so a closed bag's item has none), `Inspect`, `Evolving`, `LDoNTheme`, `DMGBonusType`, `PctPower` / `Power` / `MaxPower`, `LoreEquipped`. MQ's RoF2 build answers NULL for `Delay`, `Light`, `BaneDMG`, `DMGBonus`, `Summoned`, `Artifact`, `Combinable`, `LoreText` and `Level`, so they stay NULL.
- [ ] **`character` skills and state:** `SkillBase`, `SkillCap`, `BoundLocation` (MQ's `worldlocation` type), `Zoning`, `LastZoned`, `Running`, `XTHaterCount`, `XTAggroCount`, `BardSongPlaying`, `SpellInCooldown`, `SpellRankCap`, `CanMount`, `RangedReady`, `AltTimerReady`, `Invited`/`Inviter`, `NumBagSlots`, `LargestFreeInventory`, `Vitality` / `AAVitality` and their caps and percents, `PctExpToAA`, `GroupLeaderExp` / `RaidLeaderExp` and the `LA*` leadership abilities (MQ's RoF2 build gives 0 for the experience), `AltCurrency[name]` (needs the currency names from dbstr), the named currencies past `PiecesofEight` (38 on, after RoF2), `Shrouded`, `Downtime`, `GukEarned` and the other LDoN themes' points, `Dar`, `LCK`.
- [ ] **`character` methods:** `Spell` (a book spell), `Fellowship` (with `Campfire`).
- [ ] **`spawn` for any spawn:** `CurrentMana`, `MaxMana`, `CurrentEndurance`, `MaxEndurance` (where the server sends them), `Invis`, `SeeInvis`, `Sneaking`, `Stunned`, `State`, `Following`, `Fleeing`, `Holding`, `Binding`, `Blind`, `Hovering`, `Underwater`, `GroupLeader`, `GuildStatus`, `GMRank`, `AARank`, `AATitle`, `Mark`, `Assist`/`AssistName`, `MercID`, `ContractorID`, `TemporaryPet`, `IsSummoned`, `TimeBeenDead`, `Speed`, `Light`, `Animation`, `FloorZ`, `MaxRange`, `TargetOfTarget`, `EncounterLock*`, `CanSplashLand`.
- [ ] **`spawn` positions and walks:** `N`/`S`/`E`/`W`/`U`/`D`, `DistanceX`/`Y`/`N`/`W`/`U`, `DistancePredict`, `HeadingToLoc`, `Next`, `Prev`, `NearestSpawn[...]`.
- [ ] **`spawn` methods:** `DoAssist`, `LeftClick`, `RightClick`, `Look`.
- [ ] **`spawn` cached buffs:** MQ's `cachedbuff` type, `CachedBuff`, `CachedBuffCount`, `MyBuffCount`.
- [ ] **`spell`:** `MyDuration` (needs the client's duration focus, GetFocusDurationMod, not ported), `Link` (no spell link builder yet), `Inspect`, `CalcIndex` (not read from the spell file), `CanMGB`, `IsActiveAA`, `SongCap`, `IllusionOkWhenMounted`.
- [ ] **`window`:** `X`, `Y`, `Width`, `Height`, `Size`, `Minimized`, `MouseOver`, `Style`, `BGColor`, `Type`, `ScreenID`, `Tooltip`, `Checked`, `Highlighted`, `Items`, `Select`, `SelectedIndex`, `GetCurSel`, `Tab`, `TabCount`, `CurrentTab`, `CurrentTabIndex`, `SetCurrentTab`, `SetText`, `SetAlpha`, `SetFadeAlpha`, `SetBGColor`, `Move`, `Parent`, `FirstChild`, `Next`, `Children`, `Siblings`, the scroll members, `LeftMouseDown`/`Held`/`HeldUp` and the right-button ones, `HisTradeReady`, `MyTradeReady`, `InvSlot`, `HotButton` (MQ's `hotbuttonwindow` and `invslotwindow` types).
- [ ] **`everquest`:** `LastTell`, `LastCommand`, `MouseX`, `MouseY`, `LastMouseOver`, `LClickedObject`, the `Viewport*` members, `ScreenMode`, `Path`, `LoginName`, `CurrentUI`, `IsDefaultUILoaded`, `ChatChannel`/`ChatChannels`, `ConnectionStrength`, `CharSelectList` (MQ's `charselectlist`), `ValidLoc`, `Running`, `WinTitle`, `PID`, `MaxFPS`, `MaxBGFPS`.

**Missing TLOs and their types:**
- [ ] `Switch` and `SwitchTarget` (the `DoorTarget` type, by search or the targeted door), `SelectedItem`.
- [ ] `Ground`, `ItemTarget`, `GroundItemCount` and MQ's `ground` type (ground items by search, `DoTarget`, `Grab`, `DoFace`, `Next`/`Prev`).
- [ ] `Task` (`task`, `taskobjective`, `taskmember`), from the quest journal's state.
- [ ] `DynamicZone` (`dynamiczone`, `dzmember`, `dztimer`), from the expedition state.
- [ ] `Me.Fellowship` (`fellowship`, `fellowshipmember`), from the fellowship roster.
- [ ] `Friends`, `Social` (the social buttons), `Menu`, `Inventory` (`Inventory.Bank`: MQ's `bank` type), `PointMerchant` (`pointmerchantitem`), `Achievement` (the four achievement types).
- [ ] **Undecided: `Ini`** (MQ's `iniadv` types). Only with sandbox limits: reads held to the caller's own `scripts/config/<name>/` folder (as `mq.pickle` and lsqlite3 are), no paths outside it, and a size limit. Decide whether that is still worth having before starting.

## 3. UI

- [x] **Keybinding Diagnostics** in both packs. Remap shared shortcuts and repair broken hotbuttons from Options, Help or `/keydiagnostics`.

- [ ] Verify [Vulkan Streamer Mode](graphics.md#streamer-mode-vulkan-only) in OBS across login, zoning, resize,
  GPU recovery and closing the output. See docs/unknowns.md "Experimental rendering".
- [ ] Chat tab switch: the switch frame's scroll (docs/unknowns.md "Chat output"). Measure it on a built client before choosing a scroll model.
- [ ] The C++ spell windows' icons (`ui/spell_windows.cpp` `SpellIconCache`) read stock RoF2's 7 `spells01..07.tga`
  from `uifiles/default` only; the Lua packs' (`UiTextures::spell_icon`) take as many sheets as the UI's
  `A_SpellIcons` lists, so a server UI with more sheets shows its later icons in the packs only.
- [ ] Map legacy window placement to matching pack-specific windows where the Modern and Gamepad layouts can use it.
- [x] Keep Modern's cached settings and default HUD layout separate for the pack and each add-on, including covered windows.
- [ ] **Kept windows in the shipped packs** (docs/dev-ui.md "Kept windows"). Modern's HUD lib (`lib/hud.lua`,
  `lib/escape.lua`, `lib/theme.lua`) no longer stamps frames or reads the clock while settled. Left: the windows'
  own frame stamps (`chat.lua`, `target.lua`, `hotbuttons.lua`, `raid.lua`, `spellbook.lua`, `lib/bufftray.lua`,
  `lib/itemtools.lua`, ...), Gamepad's windows, and the Volatile reads `LuaUi::volatile_windows` names (`hs.BuffSlot`,
  `hs.GemInfo`, chat's `hs.UI.chat.Windows`) classified by what they actually read.
- [x] **Accessibility** (presentation, so Hailstone's own, not a RoF2 rule; docs/dev-ui.md "Accessibility").
  - [x] Colour Vision (deuteranopia, protanopia, tritanopia): the con colours everywhere `game::con_rgb` reaches, and
    the packs' health, good and bad colours. Con Labels for the target.
  - [x] A minimum text size: the UI and plate fonts, the Lua bridge's font calls and `ui.DrawText`.
  - [x] Screen Effects: the lightning flash, OP_CameraEffect's shake, the drunken field-of-view warp.
  - [x] Apply minimum text size to map labels and their on-screen measurements.
  - [x] Opt-in color presets for raid, group, tells, guild and the target ring. The player's own colors survive.
    Ring and meter patterns, status symbols and chat channel tags can be switched separately from the colors.
  - [x] Con Labels on nameplates and extended target rows in both packs.
  - [x] Find My Cursor at login and in game, with a dedicated Cursor tab under Accessibility in Modern, adjustable size, a high-contrast outline and a configurable locator shortcut.
  - [ ] The drunkenness first-person switch and the knockout overhead view under Screen Effects (left as the game has
    them: camera changes, not flashes).
  - [ ] Seen with a colour-blind player, and in a live session (checked with unit tests and login-screen screenshots
    of the minimum text size in both packs only).
  - [ ] The extended consider chat colours a server may send (user colours 390..396) keep the default con set until
    the chat colours load again after a Colour Vision change.
  - [x] Opt-in text-to-speech for chosen tells, raid instructions and chat channels, with sender and phrase
    filters, saved presets and local voices behind `platform/chat_speech.h` (docs/dev-ui.md "Chat text-to-speech").

- [x] Trace and fix the upstream gamepad all-pack smoke test's cursor-extent assertion with ImGui debug checks enabled (docs/unknowns.md "UI").

- [x] **Group role controls in both packs.** Right-click member names or the player's own name (Y on a gamepad Group window row); server-confirmed role icons in the Group and Player windows; leader-only Main Tank / Main Assist / Puller changes, mercenaries restricted to tank. Not checked live.
- [x] **Offscreen group indicators.** Optional per-character arrows for pinned members or the whole group in both packs. Choose edges, shape, size, labels, colours and distance fading. See [Offscreen group indicators](dev-ui.md#offscreen-group-indicators).
- [x] **Assist mismatch indicator.** Both packs name the server-confirmed assist target when it differs from yours. All Modern presets keep the [Unit Frame Manager](dev-ui.md#unit-frame-manager) source and visibility settings. Checked with simulated data.
- [ ] Check RoF2's `/assist group` and NPC assist brackets after a [group MA removal and target resend](unknowns.md#combat-abilities-and-spells).
- [ ] Check RoF2 group targeting after a member dies, including when several of their corpses are in the zone (docs/unknowns.md "UI").
- [x] **AA names missing from dbstr_us.txt** (a live folder's renumbered titles, gaps in a server's export). The windows show the spell's name, else "Ability <group>" (GameConnection::aa_display_name); plugins and /alternateadv keep the raw title. Seen live.
- [x] Modern AA window: aligned headers and rows at the dialog's scale, current-frame column bounds, saved column resizing, clipped cells and Reset columns (live acceptance pending).
- [x] **Hover respawn:** availability validated; same-zone player identity, placement and resources recovered; resurrection confirmation, server timeout and disconnect handled. Live acceptance open.
- [x] **Modern Quest Journal and independent Quest Tracker.**
  - Compact tracked-first Active and History pages, shared tasks in Active.
  - A Shared members popup for the native roster, member roles and permission-gated membership/leader actions.
  - Objectives/Description/Rewards sections, individual hidden objective rows with native group separators, per-character tracking flags.
  - The tracker reads authoritative active tasks while the journal is closed and uses the shared HUD move/resize/lock/roll-up behaviour.
  - Open: live quest updates across zoning, shared roster updates and membership actions, mouse interaction.
- [x] **Gamepad quest tracker, Track toggle and Shared page buttons; compass marks; target distance** (`hs.UI.session.TargetDistance`, UI API 1.21). UI pack tests only.
  - Open: a live session with a physical pad (tracking across zoning, shared task membership actions, the marks).
- [x] **Gamepad Extended Target window, Options > Hot Bars (paging rules, key bindings view), out-of-range tint on the cross hotbar and hot bars, raid member search.** UI pack tests only.
  - Open: a live session with a physical pad (the slot menu's actions, a paging rule saved and holding, the range tint).

- [x] **Labels: combat timer, breath, respawn gauge, aggro meter, title, ATK, regeneration, and more EQTypes**, in the modern and gamepad packs (90aa43f; checked live). ATK leaves out profile +0x3468. Untracked label and gauge types are in unknowns.md.
- [x] Buff icon fading below 19 s; gauge colours for special values (not seen live).
- [ ] **Buff & Song Bar Manager progress bars for another caster's buffs.** Their full length is the local player's duration formula at the buff's caster level (docs/unknowns.md "Buff tray nominal duration").
- [x] Hot buttons: the AA and gem right clicks, vertical bars (modern pack, checked live), the key-map text corner; the ranged attack.
- [x] Hot buttons: vertical bars in the gamepad pack (checked live). Open: the AA and gem right clicks seen live.
- [x] **Hot buttons from inventory slots.** An inventory or bag slot held (or dragged, modern pack; LB in the gamepad pack) gives an item link or inventory slot button; item links find their item, show its icon and use it. Open: seen live, the Krono slot's hold (type 13), the bank's slots.
- [x] **The login, server select and character select screens drawn by the modern and gamepad packs** (`app/lua_ui_pregame.cpp`, `ui/<pack>/login.lua`, `serverselect.lua`, `charselect.lua`). Login: Continue as, the server's settings and More options folded away. Server and character select seen live in both packs.
  - Open, played live from these screens: a world played, a character entered, created and deleted, a box login, a server saved, deleted and its interface switched.
- [x] **Return Home on the character select** (CLW_Home_Button), in the ImGui screen and both packs. Enabled by the list's go-home flag, asked first with eqstr 6137, then OP_EnterWorld with the home flag (`hs.CharacterSelectDo("home")`, `canGoHome`, `homeQuestion`).
  - Open: tried live against a server with `World:EnableReturnHomeButton` on; the tutorial button (CLW_Tutorial_Button, the same packet's tutorial flag).
- [x] **Pregame choices**. Bind Delete and Return Home to the confirmed roster and character, require a unique world for
  Quick Play, keep focus and selection together, and fill in creation options when they arrive.
- [x] **The character creation screen drawn by the modern and gamepad packs** (`hs.CharacterCreate`, `ui/<pack>/charcreate.lua`): name with a random one, gender, race, class, deity, start city, stats, the game's descriptions, Appearance. Open: played through live in both packs.
- [x] The spell book: memorize only into an empty gem; Mem. This Page does nothing in RoF2 either.
- [x] Native click casting on group and raid members, with per-character spell and mouse bindings in Modern and Gamepad.
- [x] The compass's heading error below Sense Heading 200, reset by a successful Sense Heading (checked live); sense heading's raw heading and the South band match the original.
- [x] The item display's placeable, collectible, No Destroy, No Storage and trophy lines (stock EQEmu sends none of this data).
- [x] **Context tips** for experience, invites, consent, red-con target, world containers and more. Tip table ids fixed (two missing entries had shifted every tip from 0x38); OP_ConsentResponse / OP_DenyResponse handled. Open: the tips listed in unknowns.md.
- [x] The chat server's per-window channel state is saved.
- [ ] **Popup STML tables: the rest of RoF2's table markup.** `<caption>`, `<colgroup>`, `<col>`, `rowspan` and `colspan` (and the WIDTH, HEIGHT and BGCOLOR attributes) are read by `CStmlWnd::ParseSTMLTable` @0x8826a0 but not by `lib/stml_blocks.lua`; a table that uses the tags is shown as text (docs/dev-ui.md "LargeDialogWindow").
- [ ] **The chat log (/log): match the original's file handling.** Trace `CEverQuest::OutputTextToLog` @0x5130c0: opened and closed per line, or held open. The client holds the file open while logging (docs/unknowns.md).
- [x] Tracking window: the controls run the /track commands, auto update saved (modern checked live).
- [x] Tracking death cleanup (WORLD-007): tracked-target deaths send the stop request and tracking message;
  known deaths remove the cached entry, local deaths included (live acceptance pending).
- [x] Tracking in the gamepad pack's More window for characters with the skill (checked live).
- [x] `/copylayout`, `/offlinemode`, `/bugreport` (f3c5c5d; `/offlinemode`'s yes path not seen live).
- [x] **Ability Book** (Hailstone's own, `game/ability_book.h`, `ui/modern/abilitybook.lua`).
  - Activated AAs, combat abilities and activated skills in one searchable, sortable list with descriptions and timer groups; double-click / drag to a bar / right-click menu.
  - The EQ menu row after Combat Abilities, and `/abilitybook`. A class filter shows that class's abilities and the shared ones.
  - Client-side autoskill: an ordered list; while fighting, any time, or out of combat for beneficial abilities; only when its buff has worn off; endurance, mana, own health and target health conditions; failure backoff; the switch kept per character; `hailstone.cfg` `[abilities] autoskill = off`. Checked live on a cleric.
  - Open: the gamepad pack's page; the class filter and sort with a multiclass character (NMS sends every AA as every class's, docs/unknowns.md); a key binding.
- [x] **Advanced Inventory** (Hailstone's own, `InventoryManagerWnd`, `ui/modern/inventorymanager.lua`, `app/lua_ui_inventory_manager.cpp`).
  - Everything worn, carried, banked and in the shared bank in one list or grid.
  - Search; place / kind / mark / flag / stat filters with counts (a stat filter adds its column); Clear filters. Column-heading sort (place grouped by bag, name, level, the stat, quantity, value, weight), a second click reverses; the grid has a Sort menu.
  - Multi-select in the list and the grid (click, Ctrl, Shift, Ctrl+A).
  - [x] Both packs show the exact bulk plan and skipped rows. Gamepad's LB uses the cursor-bound destroy question even with Fast Item Destroy.
  - Bulk actions (`GameConnection::start_bulk_job`, docs/mechanics.md "The Advanced Inventory's bulk actions"): Sell; Tribute (personal or guild master); Destroy (carried, or banked while the bank is open); Withdraw (from the open bank into the packs, never equipped). Each checked against the item's serial and quantity at confirmation and while the job runs.
  - `/finditem [text]` and `/advi`.
  - Each icon is the item's slot (pick up, drop, use, inspect, hot button); banked ones while the bank is open.
  - Keep and Sell marks per item (in bulk too); Sell marked at a merchant; Stack / Sort / Tidy.
  - The EQ menu row after Inventory, and a button in the inventory window, whose search, Stack / Sort and ... menu moved here.
  - Keep (`game/kept_items.h`, `kept_items.txt` per character) blocks destroying, dropping, trading, giving, selling, parcels, barter sales, bazaar offers, buyer compensation and tribute (docs/mechanics.md "Kept items"). Bulk Keep marks write kept_items.txt once.
  - The gamepad pack's window (`ui/gamepad/inventorymanager.lua`): the same filters, marks and bulk actions with the pad; marks, Stack / Sort and Sell marked in its inventory, bank and merchant.
  - Open: not checked live (bulk tribute, withdraw and destroy against a real EQEmu especially; the gamepad window with a physical pad); a key binding.
  - [x] Sell marks are the client's, as Keep marks are (`sell_items.txt`, `net/sell_items.h`, UI API 1.23), so both packs share them; each pack folds its old `items.<name>.junk` key in once.
- [x] **The bank as last seen** (`game/bank_snapshot.h`, `bank.dat` per character; docs/mechanics.md "The bank as last seen"). EQEmu's `Inventory:LazyLoadBank` sends the bank only near a banker, so the Advanced Inventory and `/finditem` list the last copy until then, marked stale and out of reach (`hs.BankSeen`). Seen live (playprobe `--bank-file`).
  - Open: a server with the rule off, the real client's window live (docs/unknowns.md); socketed augments are not listed or searched yet.
- [x] **Modern UI item marks are kept per server and character** (junk, locked slots, bag filters; `ui/modern/lib/itemtools.lua`). `items.` keys are the character's settings (`LuaUi::character_setting`), in `servers/<profile>/.../ui-modern.txt`. Marks from the shared file are read until the character changes them; a layout copy leaves them.
- [x] **The client's settings per character** (docs/layout.md "A character's settings"). The character's own `hailstone.ini` from the entry into the world, made from the shared one at its first entry; applied on entering and leaving: graphics, frame caps, sound, mouse, keys, gamepad, the game switches.
  - Open: not seen live with two clients; copying one character's settings to another or back to the shared ones; the window's place per character; the character's file in a bug report (it would share `settings/hailstone.ini` with the shared one).
- [ ] **The in-game browser** (docs/browser.md "Milestones").
  - Done: the messages, pipes, tab host, the Linux helper, the window in both packs and the scripts' and plugins' tabs.
  - Open: the helper on macOS (app bundles), and checked on Windows and Linux arm64 (CI).
  - Open: Chromium's sandbox on Windows and macOS.
- [x] **Scripts' and plugins' pages held tighter** (docs/browser.md "Rules", "Profiles", "Size limits"): a cookie store per add-on; frames and requests only on the allowed sites, never this computer or a private network; console lines and page messages bounded in bytes.
- [ ] **Scripts' and plugins' pages, open.**
  - A public host name whose DNS answer is a private address is not refused (it would need the helper to check the address it connects to).
  - Whether CEF hands WebSocket handshakes to `OnBeforeResourceLoad` was not checked.
- [ ] **The other local-time calls outside `src/platform/` go through `platform::local_time`.** Bug reports already do.
  - `localtime_r` / `localtime_s` in `net/game_connection_social.cpp` and `mq/tlo_game.cpp`.
  - `std::localtime`, which shares one buffer between threads, in several `app/lua_ui_*.cpp`, `market_ui.cpp`, `client_app_info.cpp` and `net/game_connection_market.cpp`.

## Navigation (docs/navigation.md)
- [x] Navigation meshes built from the zone's collision on worker threads, cached per server and zone; areas from the regions (water, lava, zone lines, PvP).
- [x] `/nav` (MQ2Nav's commands), `/moveto`, the `Navigation` TLO; the walk steers by the heading and the movement keys, gets unstuck, opens doors in its way, and asks the server's `/find` path while the mesh is building.
- [x] Tried live on NMS Dev (ecommons): long walks, /moveto, a door, the TLO, the overlay, pause, cancelling with a key, an unreachable point.
- [ ] Live: a moving spawn, a closed door clicked on the way, the server-path fallback, a stock EQEmu server.
- [ ] **Find replies can swap** (docs/unknowns.md). A quiet path request and a shown `/find` in flight together can still swap on stock EQEmu (an empty reply at once, a full path later). The 10 s cut-off for an unanswered request is a guess.
- [x] /follow helped by the mesh (round corners and walls, unstuck, a 400 leash), switchable with `nav.follow`.
- [ ] /follow's help live (following a player round corners and through a doorway).
- [ ] Lifts, jumps and safe drops as off-mesh links (drops checked against the fall-damage rules).
- [x] **Ladders and banks out of the water** (docs/navigation.md "Links: drops, swims and ladders", "Water"). Ladder links both ways from the zone's ladder placements, climbed by looking up or down them; a swimmer heads up at a shore along the path, not only at a corner; the climb out of the water limited to the measured 4. Walked offline over the zone's collision (Qeynos's well, Oggok, Blackburrow); not tried live.
- [ ] **Ladders, open** (docs/unknowns.md "Ladders on a walk"). Ladders found but not walked in Cabilis East's towers and some canal ladders, Ak'Anon, Lake Rathe, Permafrost and a few in the Guks; climbing a ladder out of the water is slow for a human-sized body; live tries.
- [ ] Walks across zones (`/travel <zone>`) over the zone lines and zone points.
- [x] **The map's World view and zone finder** (docs/navigation.md "Zone atlas"; modern pack). Atlas pages zoomed and panned; zones searched by name; another zone's map; routes over the server script's zone links or the zone points learned per server; the exits on the map and "Walk there" through the next zone line. Not tried live.
- [x] **The World view in the gamepad pack** (docs/gamepad.md "Map"): the atlas pages panned and zoomed with the pad, a cross picking regions and zones, a zone's map and its route, Find a zone on the keys. UI pack test with stand-in atlas pages; not tried live or with a real game folder's atlas.
- [ ] **Zone atlas, open.**
  - Live against a server with the script and a stock one.
  - The route going on by itself after each zone (with `/travel`).
  - While another zone's map is shown the minimap draws it too (they share the map state).
- [x] `/stick` (distance, behind, id; the `Stick` TLO), the `LineOfSight` TLO and `Spawn.LineOfSight` (the abilities' own check). Not tried live.
- [x] **The Find window** (Hailstone's, in place of FindLocationWnd; docs/navigation.md "Find"): the zone's merchants, bankers, guildmasters, other services and the findable list (OP_SendFindableNPCs), as the modern map's Find page and a gamepad window; search, kinds, target, the find path, NPC marks on the map. Not tried live.
- [x] **Find: the guide path over the client's own mesh** (`app/guide_path.h`), found again as the player strays or the NPC moves; shared terrain support for both trail styles (`game/path_trail.h`). Not tried live.
- [x] **Find: fourteen thin rainbow threads** winding a few feet above the terrain, following the route's floor in multilevel areas and omitting unsupported stretches. Live appearance still to check.
- [x] **Find: Options selects a gold ground line (default) or rainbow strands,** applied at once and saved per character in both UI packs. Live acceptance open.
- [x] Find: Walk there (the navigator to within 10, the guide path showing; gamepad X). Not tried live.
- [x] Find: the modern minimap marks the NPCs the map marks (the same kinds and search). Not tried live.
- [x] Optional breadcrumb trail on the map and minimap in both UI packs. The last 30 seconds of travel fade away. Off by default.
- [x] **MacroQuest `/mapfilter`** (`mq/map_filter.*`, `app/lua_ui_map.cpp`): the 34 useful MQ2Map options, shared settings, custom searches, spawn and ground marks, colours, markers, vectors, target overlays and TargetPath. The shared C++ map presenter applies them to the large map and minimap; no UI-pack controls were added. Unit and render tests pass; the core filters were tried live.
- [ ] `/mapfilter vanilla` live acceptance: both packs, mouse and controller, map window and minimap, in-map controls, Find and TargetPath still working, server lock on and off, zoning and restart persistence.
- [ ] `/mapfilter` live acceptance: a zone with players, NPCs, a pet, a corpse, a ground item and a target; colours, custom search, markers, vectors, circles, TargetPath and restart persistence.
- [x] **Find: quest givers from the server script** (0x1436 / 0x1437; `quest_npcs`): the NPCs whose own quest file takes hand-ins or talks, made once per zone process and kept. Not tried on a live server.
- [ ] Find: the gamepad minimap's marks; quest givers measured on a live server (the zone log's line) and the figure put in server/README.md.
- [ ] A key binding of the client's own (the key window holds only the original's commands): walk to the target; `/nav target` on a hot button meanwhile.
- [ ] Tactical queries for bots (a kite point; `/stick`'s pin, `!front`, `moveback`, `uw`, and following a changed target without `hold`).
- [ ] **Auto Combat** (a script with its own window, an add-on in a repository of its own).
  - Manual (full and partial), Hunter (roam and camp) and Assist modes; Spells and Abilities pages of rows with conditions.
  - Client side done: `Me.AbilityReady` / `CombatAbilityReady` / `AltAbilityReady` and timers, `Target.Buff` and the rest from OP_TargetBuffs, `/stick`, line of sight, `hailstone.server_rule`, `hailstone.hold_autoskill` and `autoskill_list`.
- [ ] **Auto AA** (an add-on of its own, projecthailstone/hailstone-autoaaspend).
  - Client side done: `hailstone.alt_abilities`, `hailstone.train_aa`, the Modern pack's `lib/aa.lua` with a part on each row, in the details and under the header.
  - Open: the Gamepad pack's AA window as a library a script can extend the same way; a purchase checked live against EQEmu.
- [ ] Waypoints and an in-client mesh editor (areas and links in a shareable per-zone file).
- [x] Swimming: water surfaces in the mesh, the look pitch steered while swimming (breath, diving, climbing out).
- [x] Zone lines marked exactly into the mesh; a walk stops before stepping into one (seen live at Oasis / North Ro).
- [ ] **Levitation paths.** Swimming checked live end to end 2026-11-18. The jump key under water needs a real keyboard's key repeat to judge.

## Item comparison (docs/item-compare.md)
- [x] **The item against what the player wears**, on a copy of the sheet through the stat rules (caps, recommended level, the shown AC and ATK).
  - The slot choice: pairs, two-handers, the secondary.
  - Effects gained and lost; why it cannot be used; the class-weighted verdict.
  - `hs.CompareItem` / `CompareSlotItem` / `CompareBagSlotItem`; both packs' tooltips, panels and item displays; Options.
- [ ] Live: inventory, bags, merchant, loot, a linked item, a two-hander, a ring pair; the gamepad pack.
- [ ] The Advanced Inventory's bank rows; focus effects by strength; the weights tuned with players.

## QoL tab (docs/dev-ui.md "QoL tab")
- [x] The tab in both packs; Spell Slot Details moved there; rows for /mapfilter's NPC consider colours and target line.
- [x] NPC level and class on name plates and in the target window, the level on map labels too (`qol_npc_level`,
  `qol_npc_class`); no level and no class tag for merchants, bankers and trainers.
- [x] A click on an NPC's map mark targets it; Shift + click walks there (`qol_map_click_target`, `qol_map_shift_nav`), on the
  map and the minimap; the minimap's closer zoom steps (40 to 100).
- [x] Spell Slot Details: damage per mana, the resist type, an item's proc rate and required level, the damage/delay
  ratio; the item window's generated effect slots follow the switch too.

## Browser build (docs/web.md)
- [x] The client compiled to WebAssembly, its zone viewer in Chromium on WebGL 2, reading the player's own folder.
- [x] A gateway between the browser and a server's UDP (`web/serve.py`), and `platform::UdpSocket` over it; login and play.
- [x] Resizing the page, full screen, a hidden tab, the clipboard, a lost gateway and 16 zones in a row in a browser.
- [x] Crowds: characters drawn in batches by texture, skinned on the worker threads.
- [ ] A real gamepad in a browser (only a made-up one was tried), and a session of several hours.
- [ ] The gateway in front of players on other computers (HTTPS through a proxy, `--allow`): not tried.
- [x] Remember the picked folder between visits where the browser can (Chromium's directory picker).
- [ ] Memory: `render::Renderer` keeps a copy of every texture for a lost device. Measure the largest zones and raids.
- [ ] Firefox, Safari and Windows: not tried.
- [x] Compiled plugins loaded as WebAssembly side modules (docs/web.md "Plugins").
- [x] Add-on packages for a browser: `web-wasm32` in the manifest, `make_addon.py`, the library's header check and a
  server's files.
- [x] Add-on and server list downloads in a browser, through the gateway (docs/web.md "Downloads").
- [x] A launcher for players (`web/launcher`, `tools/package_web.py`): the page in the player's own browser, with the settings
  and the game folder on the disk (docs/web.md "The launcher").
- [ ] The launcher on a Mac and on Windows itself: the start, the folder dialog, the browser's window. Only Linux and Wine were tried.
- [ ] The launcher in Firefox and Safari: login and play (Firefox: the zone viewer runs).
- [x] The launcher's own updates (docs/web.md "Updates"). Tried on Linux and under Wine; a real Mac and Windows are open.
- [ ] The first release with the web packages in its manifest (docs/updater.md "Making a release").
- [ ] An icon for `Hailstone.exe`, and a signed macOS app.
- [ ] The m2 table definitions (`m2/db2/dbdef/`) in the launcher's packages.
- [ ] `-DHAILSTONE_M2=OFF` does not link (any platform to be checked): `actor_draw.cpp` and `actor_layers.cpp` call M2 functions.

## Shoulder camera (docs/mechanics.md)
- [x] Right and left shoulder views on successive presses of Toggle camera view, with adjustable offset in both UI packs.

## Isometric camera (docs/isometric.md)
- [x] The camera (type 7): pitch, field of view, free turn, zoom, easing; fog, far plane, region and shadow cascades measured from the player; `/camera`.
- [x] WASD relative to the camera (or classic: `camera.iso_wasd`), the turn keys turning the camera, the gamepad's sticks.
- [x] Click to move and to interact, on the navigator: the ground (held, following the cursor), doors, ground items, ladders; a right click walking to an NPC or a corpse. Never an attack.
- [ ] Live: clicks across a zone, a merchant and a corpse walked to, a door on the way, the held button; the gamepad.
- [x] A mark where a click's walk ends.
- [x] Seeing the player through what is in front: a dithered cut round the player of what is nearer and above their feet (zone, objects, grass), clicks through it.
- [x] The circle only while something is in the way; the roof cut under cover; the silhouette; picks through the cut; a ring under the cursor.
- [x] **Options** (modern Display > Isometric Camera, the gamepad pack's Camera page; `iso_*` through `hs.Option`). The pad action `camera_iso`; `/camera` toggles. No key command of its own (the key table is the original's): `/camera toggle` on a hot button.
- [ ] Whole objects fading as one; tuning the cut, the roof and the silhouette against real zones.
- [ ] Live: the roof in buildings, caves and stacked dungeons; the silhouette; the hover ring; the options in both packs.

## M2 models (docs/m2-models.md)
- [x] Extension hooks (docs/extensions.md): texture decoders, model loaders, zone hooks; `cmake/extensions/<name>.cmake`.
- [x] MPQ archives: versions 1 to 4 with classic tables; zlib and bzip2; encryption; delete markers; a folder's search order; the pack's `m2/assets.txt` naming the folder; `mpqdump`.
- [x] Check against a real reference data folder: every listed file reads (`mpqdump check`, `HAILSTONE_MPQ_DIR`).
- [x] Check against patch archives made with MPQ tools: 69 archives, every file reads.
- [ ] Check archives of each tool's other settings (other compressions, versions 3 and 4).
- [x] BLP textures, as a texture decoder (BLP2: palettized, DXT1/3/5, BGRA; `mpqdump texture`).
- [x] Static M2 models (versions 264 and 272) as zone object replacements (`.m2`, `.m2ref`), and added objects with no collision (`placements.txt`); their textures from the archives or beside them; `mpqdump model`.
- [ ] M2: layers over the base layer, the modulate blends, texture and colour animation.
- [x] M2: the chunked kind (MD21, versions 272 and 274): the model, its skins, textures and `.anim` files by number (`fileid\<n>.<ext>`, archives' numbered files, loose `<n>.<ext>`), chunked `.anim` files (AFM2, AFSB); version 272's 492-byte emitters, compressed gravity and packed textures; `mpqdump model` reports it.
- [x] M2: a chunked model's shared skeleton (`.skel`: SKS1, SKB1, SKA1, AFID, its parent by SKPD merged in), for creatures, spell effects and `mpqdump`.
- [ ] M2: `BFID` bone files, and a listfile for loose files named by path.
- [x] A local CASC install (`casc` in `m2/assets.txt`, CascLib) searched after the archives: files by number, or by the name hashes it keeps; `--casc` for the tools.
- [x] CASC: the install's own data tables (DB2, WDC5; columns from WoWDBDefs' definitions in `m2/db2/dbdef/`) for creature, item and spell rows when the archive folder has none; `mpqdump db2`.
- [x] Ogg Vorbis sounds (a newer client's sound files, SoundKitEntry's by number): libvorbis (with libogg) beside dr_wav and dr_mp3, whole files up to 10 minutes (`audio::decode_ogg`).
- [x] Creature sounds: a race block's `sounds = creature` (its row's CreatureSoundData, DBC or DB2) and `sound_<kind>` keys in place of EQ's sound kinds; `m2races` lists each row's; `m2cache` keeps them.
- [x] Animation mappings (`m2/eq_race_model_mappings.txt`, written by `m2races`): EQ's animations by M2 animation id, so creatures from a CASC install (whose AnimationData has no names) animate; a CASC install's AnimationData fallbacks; ids in a race block's animation keys.
- [x] `/debug_m2_spell_change` (a spell's or effect's block tried in place of the file's; what each stage plays and why; the spells last cast) and `/debug_m2_spell_play` (a spell's cast and landing played locally).
- [ ] `/debug_m2_spell_play` flight and lasting: a local projectile from you to your target; a pretend buff with a timer for the state look.
- [ ] Creature sounds: a creature's loop sound looped; the M2 file's timed sound events (footsteps); a DB2 spell look's sounds (SoundKit); streaming long Ogg files (music).
- [ ] CASC: a DB2 spell look's other events and its sounds (Ogg, above); a creature row's geosets; sparse DB2 tables; encryption keys; an install's files not held locally (online, from the CDN: not planned without a decision on it).
- [ ] A race block's `model = <file>` (`fileid\4036647.m2`, or a path): a creature drawn from a model no CreatureDisplayInfo row names (a CASC install's, whose rows are DB2, not read), with `scale`, `skin1` to `skin3` and the rest of the block as now.
- [x] A pack's cache MPQ (`m2cache`, docs/m2-models.md "A pack's cache"): one MPQ of only what a texture pack's override files use (its race, item and spell blocks, the rows they name, `.m2ref` files) with each model's skins, textures, `.anim` files, shared skeletons and particle models, and the tables of those rows made anew in the DBC layout (from DBC or DB2 rows), so the pack plays from it without the install or the archive folder.
- [ ] m2cache: a row's skins its blocks leave unnamed (the listfile's files of the model's folder, as `m2races --listfile` lists them); `.bone` files (with the character models); a writer that streams to disk (the archive is made in memory, up to 4 GiB).
- [ ] WMO models: an extension of their own, beside `m2` (the MPQ and BLP readers shared).
- [x] Item models: weapons and shields from `m2/eq_item_model_overrides.txt` (`[model <n>]` blocks; an extension hook, `assets/item_model_hooks.h`), held, on the ground and in the item preview; `kind` for the shield point and the hit sounds; `roll`, `tilt`, `offset`; each model read once a pack (`has_item` no longer reads it).
- [x] Item looks by Item.dbc id (`itemdbc`; DBC tables, `docs/formats/dbc.md`), `m2/item_visuals.txt` and the `m2items` tool; glows (`effect<0-4>_m2model`, an item's ItemVisuals) on the M2's attachments, played on the hand that holds the item (`app::ActorGlows`).
- [ ] Item glows on a dropped item and in the item preview (only held items show them).
- [ ] `m2items`: item names in item_visuals.txt's comments from a list the player gives (a server's item table), as Item.dbc has none.
- [ ] Item models: check against a server, an item with `idfile` IT1000000000 on a stock RoF2 client and on Hailstone (docs/unknowns.md).
- [x] M2 animation: sequences, global sequences, bones and their tracks, `.anim` files; sampling and posing as the reference client does (`m2_pose`).
- [x] M2 billboard bones turn to the camera in effects (spell effects, glows, a held item's own parts).
- [ ] M2 animation: blending between sequences; the other tracks and billboards outside an effect.
- [x] M2 particle emitters and ribbons read; plane, sphere and point emitters run over time (`M2EmitterRun`).
- [x] M2 particles drawn as an EQ spell effect's cast or impact stage (the hook `game/effect_hooks.h`).
- [x] M2 spell looks: `m2/eqspell_overrides.txt` (`[spell <n>]`, `[effect <n>]`) and `m2/spell_visuals.txt` (`[spell_visual <n>]`), else the archive folder's spell tables; a look's kits at the spawn's spell points; `m2spells` (in place of `m2/spells.txt`).
- [x] M2 spell looks: the missile stage, on the server's spell missiles (bolt spells) and on projectiles thrown for it.
- [x] M2 spell looks: the kits' sounds at the cast and impact stages (`<kit>_sound`, picked by weight), in place of the game's stage sound.
- [x] M2 spell looks: the missile's sound, looping on it as it flies.
- [x] M2 spell looks: the state kit, on the player, its pet and its target while a buff or debuff lasts.
- [ ] M2 spell looks: weapon points on the held item (its M2's attachments), the special points, a kit's attached models' roll (docs/unknowns.md).
- [x] M2 spell effects draw the model's animated mesh too: bones, batch colours, transparencies and texture transforms.
- [ ] M2 spell effects: the modulating blends, the spell particle density and opacity settings.
- [x] M2 ribbons run and drawn (`M2RibbonRun`), in spell effects and on held items.
- [x] M2 particles drawn as models (an emitter's model): turned, tumbling, sized and tinted as the reference client's.
- [ ] M2 particles: child emitters, ground placement.
- [ ] M2 ribbons: modulating blends (5 and 6), the colour blended along a triangle, replaceable textures.
- [x] A held M2 item's own particles and ribbons play on the hand, as an effect.
- [x] A held M2 item drawn animated in the character renderer: each batch's colour, transparency and texture motion (the actor surface's tint and texture transform), its layers, its own texture's layers, blend 4 scaled by alpha.
- [ ] M2: environment-mapped batches; a batch's second texture and second texture coordinates; animated parts on dropped items.
- [x] Posed M2 items in the character renderer: a held item's moving bones join the character's palette (`CharacterMesh::PosedBones`), posed on the scene clock; items every part of which moves draw.
- [ ] M2 character models in the character renderer.
- [x] M2 creatures in place of EQ's models (docs/m2-models.md "Creature models"): `m2/eq_race_model_overrides.txt`, a race drawn as a `CreatureDisplayInfo` row (skins, geosets, scale), converted into a character model; the animation mapping with `AnimationData`'s fallbacks; new races (`like`, `name`); `m2races`; an extension hook, `assets/actor_model_hooks.h`.
- [x] M2 creatures: their own particles and ribbons, on the spawn's bones and its clip's M2 sequence (docs/m2-models.md "Particles and ribbons").
- [x] M2 creatures: walk and run at the spawn's speed over the sequence's `move_speed` (docs/m2-models.md "Walk and run speed").
- [x] M2 creatures: global sequences on the scene's clock and billboard bones turned to the camera, after the clip (docs/m2-models.md "Global sequences and billboards").
- [x] M2 creatures: grip keys for EQ's items in a creature's hands, a race's block's `grip`, `grip_right`, `grip_left`, `grip_shield` (docs/m2-models.md "Grips").
- [ ] M2 creatures: an attack over a run split at the spine (docs/unknowns.md).
- [x] M2 creatures: a part's alpha following each spawn's own animation (docs/m2-models.md "Parts seen only in another animation"): surface records of its own for a spawn whose clip changes it; parts under the cut not drawn.
- [x] M2 creatures: an opaque part fading drawn blended, an alpha key's cut times its alpha (docs/m2-models.md "Parts seen only in another animation").
- [x] M2 creatures: a part's colour and texture motion follow each spawn's own clip, as its alpha does (docs/m2-models.md "Parts seen only in another animation").
- [x] M2 creatures: the reference client's blend between clips: the sequence's blend time and curve, a quick change not restarting it, a walk's step carried into a run, the parts' looks and the emitters' tracks mixed track by track (docs/m2-models.md "Blends between clips").
- [ ] M2 characters in place of EQ's models (docs/research/m2-characters.md): 2 character models unarmoured; 3 armour by `ItemDisplayInfo`; 4 the rest.


## 4. Check live (implemented, not confirmed)

- [ ] **The content feed, check live on a Hailstorm server** (docs/protocol/content-feed.md).
  - Tested so far against a server in memory and the mock server (tests/content_feed_test.cpp); never against a real world or zone.
  - Check: a first login's whole copy (its size and time, the loading screen's text), a second login from the cache, `#content apply` while in a zone, a change applied during a zone change, and a login to a stock EQEmu server with the same build. playprobe's `expect-content-version`, `expect-spell-name`, `expect-dbstr`, `expect-zone-name`, `expect-base-hp` and `expect-skill-cap` steps are for this.
  - Not checked: whether a window keeps text made from a zone's name or a dbstr row past a live change (nothing was rekeyed on `zone_names_revision()`; the spell display window follows `content_revision()`).
- [ ] **The live AA table's reset, check live on a Hailstorm server** (docs/protocol/content-feed.md, "The live AA table").
  - Tested against the mock server only (tests/content_feed_test.cpp, "live tables: ..."). Check: an ability disabled with `#content apply` leaves the open AA window and comes back when enabled again (playprobe `expect-no-aa`, `expect-aa-cost`), a zone change straight after `#content apply` ends with the whole table in the new zone (the client asks it for OP_SendAATable again), and a login to a stock EQEmu server with the same build keeps its AA table as before.
- [ ] **Zone resume's capability bit 3 and its offers (CR1), check live on a Hailstorm server** (docs/protocol/rof2-packets.md, "Hailstone zone resume").
  - Tested against the mock server only (tests/resume_packets_test.cpp) and the server's shared fixtures. Check, with playprobe's `tests/live/step5/cr1_granted.quest` and `cr1_stock.quest` (docs/ci.md "Step 5 steps"): bit 3 granted without `--cap` by a world with `World:HailstoneResume` on and not with it off or with `--nocap resume`, an injected offer held only with the bit, the zone's own offers held once it sends them (Hailstorm's slice C5-3), and a stock EQEmu server unchanged.
  - The resync merge (CR2), the client-asked resync (CR5), the resume engine with its banner (CR3), the planned move (CR4) and a crash takeover's clean-up (CR6) are built: see the next items.
  - A build that asks for bit 3 must carry the CR slice that matches each server slice it is played against with the rule on: the resync bracket and the idle resync (Hailstorm's C5-2) need CR2, else every spawn record goes down the stock path and NPCs pop; the held link death (C5-4b) needs CR3; the planned `move` (C5-5) needs CR4, else the old host goes quiet and the player gets a stock link death. Do not ship or merge to `main` a build with CR1 but without CR2-CR4, and play such a build against those server slices only with `--nocap resume`.
- [ ] **Zone resume's resync merge (CR2), check live on a Hailstorm server** (docs/protocol/rof2-packets.md, "Hailstone zone resume", "The resync bracket").
  - Tested against the mock server only (tests/resync_merge_test.cpp: the same identity in place keeping incarnation, actor, target and cast; another identity replaced; an unknown added; the unsent spawn, door and ground object swept at the end; a delete inside; a mismatched count or hash only logged; a bracket open 30 s, a nested begin and a zone change end it without a sweep; no bracket without bit 3). Check with playprobe: `tests/live/step5/cr2_merge.quest` (rule on, a GM), Hailstorm's `resync.sh` with `CR2=1` (the untouched spawns keep their incarnation, the table's hash is end's), and `cr2_stock.quest` against the stock test server (docs/ci.md "Step 5 steps").

- [ ] **Zone resume's engine and banner (CR3), check live on a Hailstorm server** (docs/protocol/rof2-packets.md, "Hailstone zone resume", "The resume engine").
  - Tested against the mock server only (tests/resume_engine_test.cpp: the engine's order, backoff, answers and window; the session's end causes, last receive and KeepAlive; the connection resuming on silence and on OP_OutOfSession, the gap's chat queue, held /camp and refused actions, the switch with no zone load and spawns kept, the old session heard again with and without a hello out, the window into the stock link death, and nothing on a stock server or without an offer). Check with playprobe: Hailstorm's `utils/hailstone_resume/smoke/reconnect.sh` with `ENGINE=1` (rebind, silence 5, blackout 65 and 85 resumed as A1, A1, A2, A2; blackout 95 the stock link death), `tests/live/step5/cr3_resume.quest` and `cr3_replay.quest` (rule on), and `cr3_stock.quest` against the stock test server (docs/ci.md "Step 5 steps").
  - Check by hand at the client: the banner over the HUD after 2 s of a pulled cable or a Wi-Fi change, chat typed during the gap arriving after it, an item move refused with the line, /camp during the gap going ahead after it.
  - Not done: a gap's refused action is refused where it is sent (`GameConnection::send_zone`), after the window that asked for it may have changed its own view; `move_item` and auto attack refuse before (the client's view stays the zone's), the other paths (bank, merchant and trade moves, loot) do not. After accepted the resync (every scope for a same-host resume, inventory included) puts that right. After a gap that ends with the old session going on, the client asks for a resync (reason 3), but Hailstorm's client-asked scope (`ResyncScopeFor`: spawns, objects, extended target) has no inventory: a server change (inventory in reason 3's scope) would cover those paths too. Refusing in the windows themselves would be cleaner.
- [ ] **Zone resume's planned move (CR4), check live on a Hailstorm server** (docs/protocol/rof2-packets.md, "Hailstone zone resume", "The planned move").
  - Tested against the mock server only (tests/resume_engine_test.cpp: the engine's move, its target first and backup after, the move's token, the window from the move, a resume under way replaced, the old session's keepalives ignored; the connection fencing the old session as the last thing sent there, the hello with the move bit and id at the target, the banner at 1.5 s, the gap's chat to the target, the switch with no zone load and spawns kept, a silent target giving way to the backup, a refused move into the stock link death, a second move ignored, a target that holds the hello 2.9 s waited for with no second attempt, a move that comes while a silence resume's hello is out at the backup, and nothing on a stock server, without bit 3 or without an offer). Check with playprobe: `tests/live/step5/cr4_move.quest` against a world with `World:HailstoneResume` on (an injected move to the zone's own owner: the client's side alone, before Hailstorm's C5-5), `cr4_stock.quest` against the stock test server (docs/ci.md "Step 5 steps"), then Hailstorm's C5-5 `move.sh` with this build when the server's moves exist (wave 15).
  - Not done: the move's flags (hot patch, rebalance, maintenance) and deadline are logged, not shown; the old host's 3 s fence wait is the server's (the client waits 4 s for a move's hello answer; Hailstorm's client-resume.md 3.4 lists 2 s for every hello). A move that came while the old session's own resume had a hello out drops that attempt (the old host no longer owns the zone).
- [ ] **Zone resume's crash takeover clean-up (CR6), check live on a Hailstorm server** (docs/protocol/rof2-packets.md, "Hailstone zone resume", "A crash takeover").
  - Tested on Hailstorm with an interrupted cast and against the mock server (tests/resume_engine_test.cpp: on an accepted with the failover flag the cast ends with its gem and recovery locks lifted and nothing pending, the loot window closes keeping the target, the trade closes, a quantity window and a sort job are dropped, a merchant stays open with its buy and parcel requests let go, a combine, auto-combine, memorise, training request, bazaar purchases and guild bank deposit are let go, and nothing is sent for them; an instant cast's unanswered gem and recovery locks are lifted, a timer the server set since is kept; a bard's song ends with "Your song ends."; a takeover with nothing under way clears nothing; an accepted without the flag clears nothing; an accepted on the zone session, or from a stock server, is no takeover). Check with playprobe: `tests/live/step5/cr6_takeover.quest` with Hailstorm's C5-6 `kill -9` of the zone's primary while the probe's cast runs (wave 17), and `cr6_stock.quest` against the stock test server (docs/ci.md "Step 5 steps").
  - Case D takes the accepted player id and placement from the matching own spawn in the resync. The mock tests exercise reused and changed ids.
  - Not done: coin held on the cursor is left as it is (the resync's money brings the totals back). A memorise the dead host never answered is let go, but the gem keeps the spell it had: memorise it again.
- [ ] **Zone resume's client-asked resync (CR5), check live on a Hailstorm server** (docs/protocol/rof2-packets.md, "Hailstone zone resume", "The client-asked resync").
  - Tested against the mock server only (tests/resync_ask_test.cpp: the thresholds, reasons 1 and 2, the 5 s settle after the zone-in, a stall while minimized asked once back, every stall sent, nothing without bit 3 or out of a zone). Check with playprobe: `tests/live/step5/cr5_ask.quest` (rule on), Hailstorm's `afk_stall.sh` with `CR5=1 CR2=1`, and `cr5_stock.quest` against the stock test server (docs/ci.md "Step 5 steps"). The minimized trigger cannot be driven by the probe: check it by hand in the client (minimize 5 min, restore: the log's "asked the zone for a resync (reason 1").
- [ ] **The character select's message (capability bit 4, OP_HailstoneSelectMessage 0x1446), check live on a Hailstorm server** (docs/protocol/rof2-packets.md, "Hailstone character-select message").
  - Tested against the mock server only (tests/select_message_test.cpp: the wire as Hailstorm's encoder writes it, the reading rules, the text made safe, the sentence in place of OP_ZoneUnavail's line, nothing without bit 4). Check with playprobe: `tests/live/step5/w5_4nc_granted.quest` against a Hailstorm world, Hailstorm's `w5_4b_warm.sh` part `refuse` with `SELECT_MESSAGE=1` and this build's playprobe (the probe prints the sentence), part `hsrefuse` at the Hailstone client (the sentence at character select, and the next entry gets in), and `w5_4nc_stock.quest` against the stock test server (docs/ci.md "Step 5 steps").
- [ ] **The server policy (capability bit 1), check live on a Hailstorm server** (docs/protocol/content-feed.md, "The server policy").
  - Tested against the mock server only (tests/content_feed_test.cpp "server policy: ...", tests/session_packets_test.cpp). Check: a policy changed with `#content apply` while in a zone reaches the rules without a zone change (`expect-rule`), a GM keeps `expect-account-status 255` after 90 s idle, the server's `hailstone.cfg` decides with the feed off, and a login to a stock EQEmu server with the same build still asks for the settings (0x1432) and reads the `hailstone.cfg`.

- [ ] Check staff actions, petition checkout and follow-up, and Soulmark changes with Guide and GM roles on a server that supports them.

- [ ] **Weather fog band and lightning frame (classic lighting)**: rain started with the GM `#weather` command outdoors on the test server; the fog closes over about a second and returns once the rain fades; a mode-2 particle switch comes on once it is in (docs/graphics.md "Weather").
- [x] Shift-click / Ctrl-click quantity flags (checked live).
- [x] Modern quantity dialog: opened again for another request while its box has the keyboard, the box shows the new amount.
- [x] Equip slot availability (the profile's slot mask) and auto-inventory's use check, ported.
- [x] Auto-inventory topping up the stacks in the general slots and bags, read (PcZoneClient_AutoInventoryOrDropItem
  @0x586710). Hailstone does it before an empty worn slot, RoF2 after: a deliberate difference (docs/mechanics.md
  "Auto-inventory").
- [x] **Guilds tried live with a GM-made guild** (2026-10-29): invites across zones, chat, MOTD, ranks and permissions, notes, alts, leader change, the guild bank.
  - Open: a second member's view of the guild bank; /guildwar and /guildpeace are only logged by EQEmu.
- [x] **The guild window's Tribute page:** each member's tribute and trophy states, donations, last donation; the opt-out buttons (`guild_tribute_opt_out`, `guild_tribute_opt`). Seen live 2026-10-31 (playprobe `--tribute-opt-out`, `--tribute-cycle`).
- [x] Guild banners in both UI packs: server kit and status replies, filtered refresh, placement, removal and
  design edits with the modification item. Planted actors use the received patterns and colours.
- [ ] Guild banners: verify editing, planting, removal, benefits and Guild Hall portal travel on a banner-capable
  server (docs/unknowns.md).
- [x] **A raid of 18 and the raid MOTD button.** Seen live 2026-10-31 (playprobe `--raid-size`, `--raid-motd`, `--raid-accept`).
  - Open: zoning in, the leader printed "<name> joined the raid." for each of the 17 members (docs/unknowns.md).
- [x] **Gamepad pack: the window under a closed one takes the pad back.** Two windows asking for the pad in one frame kept only the last request; every request is kept now. Checked live 2026-10-31.
- [x] Melee sounds (the cues fire with the right waves; not listened to).
- [x] **A spawn's death sound** on OP_Death, for an NPC and the local player (beside the death music). The cue and the
  race's Death id are unit-tested; not listened to live.
- [ ] **The six RoF2 sound triggers added together:** an item moved by a click (0x92), bags and containers
  (0x85/0x86/0x91), an adventure's loss and win (0x8c/0x8d), a quest reward (0x8d), struck down by the gods (0x8f),
  water in and out (0x64/0x63). Each cue and its condition is unit-tested, the water path end to end through
  `app::PlayerMovement`; none listened to live.
- [ ] **The bank window's opening sound.** The Individual Sounds window has a volume for bags opened in a bank slot (`audio.open_bank`), not for the bank window itself, because no sound for that is known (docs/unknowns.md "The sound of the bank window opening").
  - Open: trace the original opening the bank window with sound on; if it plays one, give it that volume (`app::wave_cue_group`).
  - Until then a bag in a slot that is not a bank slot opens at the ordinary bag volume (`in_bank_slot`, app/lua_ui_items.cpp).
- [x] **Augment appearance-slot gating.** With game feature 0x15 on (the client's setting for EQEmu accounts) a type-21 ornament into a type-21 socket is not refused; seen live 2026-10-31 (stored in `inventory.augment_six`). The refusal with the feature off is unit-tested only (docs/unknowns.md).
- [ ] **New classes 17-19 in a live session** (`register_class`, docs/plugins.md "New classes"). Unit, mock-world, plugin and script tests only; stock EQEmu has no class past 16, so it needs a server changed to add one.
  - Creating a class-17 character in both UI packs from the server's combinations; the stock layout's character creation has no button for it.
  - The stats, inventory, group, raid and guild windows, `/who`, nameplates and chat colours with the new class's name and its stock class's colour.
  - Spell levels for the new class from the plugin's `spell_level_needed`; skills, HP and mana against the server's numbers.
  - Spell descriptions list only the 16 stock classes' levels (spell_description.cpp), and the party finder's class list stays the stock 16.
- [ ] **A server's class names in a live session** (`set_class_name`, docs/plugins.md "Class names"). Unit, plugin and script tests only.
  - A plugin that names classes on its server's hello, then every window that names a class (both UI packs).
  - `/who`; camping to character select and back.
  - Logging in to another server with the plugin still loaded (the names must go).
  - Open: the stock-layout windows' own class labels (the XML's "WAR" check box labels in the group search and looking-for-guild windows) keep the stock names.
- [ ] **Ground objects made only of passable triangles are clicked by them** (as the Plane of Fire orb door is).
  Unit-tested only; open: a live dropped item or ground spawn whose model has no solid triangle.
- [ ] OP_Weblink from a quest's `SendWebLink`, `/url` from a script, and the browser window (`/web`), in a live session (unit and window tests only).

- [ ] **Idle appearances freed during a zone** (render/look_eviction.h, five minutes unworn). The rule is unit-tested; the renderer side was only built.
  - Watch a busy hub for an hour: the log's "freed N idle appearances", the GPU memory.
  - A spawn coming back after its look went (dressed again on the worker).
- [x] Free the texture slots of freed appearances too: a freed look's shared textures go once no remaining model reads their slot (`ActorRenderer::evict_unused_textures`; PR #27, 53b346a).
- [ ] **Untested GPU paths** (neither run on such hardware).
  - A GPU without a sampleable D32_SFLOAT depth attachment (the D32_SFLOAT_S8_UINT / D24_UNORM_S8_UINT fallback, with `separateDepthStencilLayouts`) under the validation layers.
  - ObjectRenderer's instance flush on a driver with non-coherent host memory.
  - Forced on any GPU by `HAILSTONE_GPU_FALLBACKS` (docs/graphics.md "Forcing the GPU fallbacks"), drawn each night
    under the validation layers (docs/ci.md "Nightly GPU fallbacks"). Open: a GPU that really has them. On AMD the
    memory stays coherent under `non-coherent`, so a missing flush shows nothing there, and `depth-d24` cannot be
    forced.

- [ ] **The 60 Hz game clock in a live session.** Checked live 2026-11-18: jumps, falls and fall damage the same at 30, 60, 144 and uncapped; turning; a stalled zone load. Open: /follow and camera smoothness at each rate, strafing feel.
- [x] **Camera obstruction fading** (docs/graphics.md). Fade the player's body at close range and individual attachments in the way. Group, raid and companion fades are optional.
- [ ] **The cameras 1..5 in a live session** (docs/mechanics.md "Cameras"). Each one's place, the wall sweep and sitting (the tether's bone 0) checked live 2026-11-18. Open: mouse look and the camera keys in each, doors, riding.
- [x] **Knockout and drunkenness cameras.** Knockout selects overhead and restores the saved camera on recovery; drunkenness at 70 and above selects first person and widens the FOV.
  - Open: live acceptance, missile camera 8 and camera restore after zoning.

## Code health

- [x] **Name each client's log by character and server** (docs/layout.md "The Hailstone folder", `logs/`). Named
  `<YYYYMMDD-HHMMSS>-<pid>-hailstone.log` until the character first enters the world, then
  `<YYYYMMDD-HHMMSS>-<pid>_<character>_<server>.log` with the start copied in (`log::switch_run_log`), so a run's
  files sit together; a second character or server in one run gets its own file, each naming the other; no locks
  or rotation, the newest 5 of each name kept (and the last day's); names as the chat log's (`sanitize_file_name`);
  bug and crash reports bundle every file of the run.
- [x] **Shared asset cache** (`assets.shared_memory`, docs/layout.md "Shared archive memory"). Server-overlay archives and inflated character WLDs mapped from a content-addressed cache shared by clients; animation keys read from the mapping.
- [ ] **Shared asset cache, open** (docs/unknowns.md "Shared archive memory").
  - Live Windows and macOS sessions.
  - Sustained play with zoning and more than two clients.
  - Whether static collision or geometry are worth sharing too.
- [ ] **Shared GPU textures** (docs/graphics.md "Shared GPU textures", docs/research/shared-gpu-memory.md). Until these are done it stays a build-tree experiment with no client setting.
  - A live Windows and Linux test of the failure paths, every client playing on with private textures: broker killed, a client killed while holding the lease, a lease not free in time, a hung frame.
  - Frame-time measurements beside the memory ones.
  - Sustained play with zoning; Intel hardware.
- [x] Shared GPU textures on Linux with a Unix socket passing opaque file descriptors.
- [ ] Shared GPU textures with more than 16 clients (docs/research/shared-gpu-memory.md).
- [x] Graphics presets for adaptive indirect draws, distant animation, shared detail budgets, streamed character maps,
  temporal lighting, cloud shadows, moving reflections and smoother foliage and materials (docs/graphics.md).
- [x] Check TSNC v2 network arithmetic on Linux with Vulkan and a real Intel test bundle (docs/formats/textures.md).
- [x] Compare all TSNC mips with Intel's CPU kernels and measure source quality, input allocations and GPU
  conversion time against three BC7 maps (docs/formats/textures.md).
- [x] Verify bounded TSNC page dispatches and one-texel borders on two mips against the full decode.
- [ ] Before runtime TSNC support, measure quality and frame time with a bounded decode cache or direct sampling
  on representative Hailstone materials, including the normal and roughness channels actually used.
- [x] Profile GPU visibility, split long material runs and measure a populated live zone (docs/graphics.md).
- [ ] Check the experimental presets during live zoning, player crowds, disocclusion and device recovery (docs/unknowns.md).
- [x] **Device loss recovery** (docs/research/device-loss.md). A lost GPU device (Windows TDR, Linux GPU recovery) rebuilds the renderer and loads the zone again while the game keeps running; `/debug_gpulost` simulates one.
  - A reset during a zone load stops further renderer construction. A second reset during recovery retries in safe mode. The stage guards and retry policy have CPU tests. Hardware acceptance of this path remains open.
- [x] On a GPU that offers `VK_EXT_device_fault`, log its report on a real device loss (docs/research/device-loss.md).
- [ ] **Device loss recovery, open** (docs/research/device-loss.md "Open").
  - `/debug_gpulost` tried in the client: recovered. Still to do: a real TDR (`dxcap -forcetdr`) and an amdgpu reset, in game, at character select and with a box set.
  - Driver recovery during loading and repeated resets during a rebuild require hardware verification.
  - Driver restart times per vendor, and whether the external upscaler provider can be started again (its `create` is called once).

- [ ] **The layer order does not hold for `net`, `assets` and `platform`: they include headers from above.**
  - The documented order: `app` -> `game` / ... -> `assets` / `net` / `web` -> `core` / `platform` (docs/plan.md and AGENTS.md).
  - In `net`: every `game_connection*.cpp` (GameConnection keeps the game state); the packet codecs `zone_packets.cpp` (`game/mechanics/remote_spawns.h`: the bit-packed positions), `spell_packets.h` (`game::mechanics::cast::Packet`), `task_packets.h` (`game::Task`), `training_packets.h` (`game::kTrainSkills`, `kTrainLanguages`), `aa_packets.h` (`game/alt_adv.h`) and `ability_packets.h` (`game/mechanics/abilities.h`).
  - In `assets`: `wld_zone.cpp` (`game/zone_names.h`), `model_points.cpp` (`game/sine_table.h`); `eqg_character.cpp` (`game/mechanics/anim_select.h`, `game/race_models.h`); `character.cpp`, `character_parts.cpp` and `character_dress.cpp` (`game/appearance*.h`, `game/actor_look.h`, `game/race_models.h`).
  - `net` also includes `plugin/` (`plugin/hooks.h` in `game_connection.cpp` and `game_connection_social.cpp`, `plugin/policy.h` in `game_connection.h` and `server_files.*`), and `platform/window.cpp` includes `game/mouse_look.h`.
  - All of it builds into the one `hailstone_engine` library, so nothing fails to link.
  - [x] A check: `tools/check_layers.py` (CI's `layers` job) fails on any new upward include and on a listed one that is fixed. The 235 above are listed in `tools/data/layer_exceptions.txt`; remove each line as it is fixed.
  - Fix, one of:
    - move the shared pieces down: the position unpacking, race and appearance tables, zone names and the sine table into `core/` or the layer that reads them, and the packet structs out of `game::` types;
    - or write the real order into docs/plan.md and AGENTS.md: GameConnection above `game`; the tables `assets` reads as a lower part of `game`.
- [ ] Far shadow cascades are redrawn every frame; reusing them needs per-cascade tracking of moving casters first.
- [x] Queue first-seen world race models and sweep unused appearance meshes from the zone and shared caches together.
- [x] Prioritize player, target and in-range models. Retire stale appearances, poses and motion on spawn id reuse.
- [ ] Measure first-encounter frame times and settled memory in a busy zone with the race model worker and shared look sweep.
- [ ] Session-long model caches (`ModelArchiveStore` libraries' models, `EqgCharacterStore`) never evict.
- [ ] `tlo_index` makes a finalized userdata holding a `std::string` and a `Value` for every `.Member` step; it could keep the name as a Lua string.
- [ ] Other `hs.*` functions still build `std::string` temporaries inside push expressions; move them to `plugin/lua_keep.h` as they are touched.
- [x] Reserve the built-in packs' consent windows before their first draw.
- [x] The native prompt and both packs wait one second before accepting a plugin consent answer.
- [ ] Plugin windows' memory: plugin code may use 3/4 of the UI state's limit (a reserve for the pack), not a budget per folder.
- [ ] The Lua review fixes (vendored lstrlib match check, longjmp paths in lua_host/lua_imgui/lua_mq) have not been built with MSVC under Wine.
- [ ] Windows: 279 `path::string()` and `generic_string()` calls (in 65 files) rely on `cmake/utf8.manifest` making UTF-8 the ANSI code page. Sweep them to `core/path_utf8.h`, or record that the manifest is required. `tools/check_path_strings.py` (CI's `layers` job) keeps each file's count from growing (`tools/data/path_string_counts.txt`).
- [ ] Tests for /camera, /mousespeed and /copylayout through ClientApp itself (their helpers are tested), and for the gamepad pack's browser change.
- [x] Refuse versioned shared libraries (`.so.N`) as server data, as `tools/make_addon.py` does.
- [ ] Updates: `kept-<time>/` folders left by a rollback are never cleaned up; offer to remove them.
- [ ] Conversation journal texts over 0xffe characters still split on reload (the fgets limit), as in the original.

## Not planned

Voice macros and audio triggers; the commercial-service windows (the marketplace's funding pages among them); tribute trophies; Miles' reverb DSP and DLS synthesis; the client's own graphics settings.

## Memory

- [x] Share layered armour's EQG source geometry, report unique geometry bytes and release unused EQG models and parts on zone changes.
- [x] **A zone's textures and uploads** (docs/graphics.md). A fully opaque power-of-two image's mip chain is built by the GPU (on an sRGB view, in linear light, as the CPU chain); the zone's uploads are staged to the card in pieces. The PR author measured a peak commit about 115 MB lower in the zone viewer; a live session in a small classic zone showed no change. Not measured again since.
- [ ] **The character archives: the largest single term in the client's memory.**
  - The 135 global character archives cost about 926 MB (the log's `zone load: start: 345 MB`, then `zone load: start: 1271 MB` after them).
  - Archives in the game folder are mapped read-only, so only the index is private; overlay archives are still read into the heap (docs/hardening.md "Mapped game archives").
  - Character WLDs keep a compact resource index and decode on first use; a decoded WLD whose last reader is done stays in a retained set of 128 MiB, 160 MiB behind a loading screen (least recently released out first).
  - The archive-bytes / parsed split of that 926 MB is unmeasured.
  - Next:
    - measure fresh and repeated-zone memory and decode counts with the retained set, and pick its budget from that;
    - compare Windows private commit with resident checkpoints and model animation/geometry subtotals after shared/compacted animation keys;
    - attribute name tables and parsed EQG source data before further cache policies (allocator retention is
      small: see the allocator item below).
- [ ] **The base cost.**
  - About 492 MB before any zone is loaded: the sound library's index over the 17 `snd*.pfs` at 119 MB, the spell particle definitions, the sky colour maps, the hero's forge tags, the fonts.
  - About 200 MB of shadow maps at the defaults (six 2048² cascades and the point-light cubes).
  - The split has not been measured one by one; nor has the transient above the end-of-zone figure.
- [x] An allocator of the client's own: measured, not worth it. On 2026-11-26 a client linked with mimalloc v3.6.1 in
  place of glibc's allocator (Linux, the same source, the same live login to Qeynos Hills on the stock PEQ test server)
  was resident 25-135 MiB higher at every startup and zone-load checkpoint and 200-300 MiB higher once settled in the
  zone; with `MIMALLOC_PURGE_DELAY=0` still 50-100 MiB higher. Two runs with the system allocator differed by at most
  about 100 MiB, at the end. So glibc does not hold much the client freed: the character archives' cost above is data,
  not allocator retention. jemalloc was not tried.

### Server add-on host services

- [x] Append bounded movement profiles, map/Find eligibility, merchant click context, received raid/actor/item
  readers and transient world geometry services to the SDK, preserving stock fallback.
- [ ] Complete live acceptance for enhanced follow/mounts, controller input, private sales, raid actor selection,
  item metadata/loot prompts, instance labels and world overlay presentation; see unknowns.md.
