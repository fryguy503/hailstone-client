# Known gaps

What the client does not implement yet, or implements with an approximation it cannot confirm. Entries are removed once settled.

Each entry starts with the gap's name in bold. Its sub-bullets use these labels where they apply:

- Unknown: what is not confirmed.
- Now: what the client does meanwhile.
- Settle: what would settle it.

Right after its bold name each entry has one tag:

- `player`: a player could notice the gap on a stock EQEmu RoF2 server (what they see, hear or can do, a message, a
  timing, a number in a window).
- `server`: it shows only on a server that sends what stock EQEmu does not (shrouds, LDoN, fellowships, real estate,
  achievements, server add-ons and the like), or affects only such a server.
- `trace`: it is only about matching the original's internals; nothing a player sees changes either way.

An entry that could be `player` or `trace` is `player`. The 1.0 known-issues page is the `player` rows (docs/todo.md,
"1.0 RC"). `tools/check_unknowns.py` (CI's `wiki` group) fails an entry without exactly one tag.

Short entries stay on one line.

## Chat output

- **Chat tab switch: the switch frame's scroll.** `player` Unknown: whether the text moves once on a switch. ImGui applies a scroll change at the end of the frame, so the frame that switches a tab draws at the scroll position of the tab before. Now: the scroll is set as it was. Settle: a probe on a built client that compares a line's screen position across the switch frame.

## Directed movement

- **Remote spell-driven movement.** `server` Local flight uses the movement sweep and reports floor contact. Remote actors use interpolation and floor contact. The exact secondary arc flag and physics-effect strength scaling still need a matching encounter capture.
- **Vehicle-relative corrections.** `server` Corrections use the current deck transform. Pitch and heading across a server-directed vehicle transfer still need an in-game check.

## Staff tools

- **Server acceptance for staff commands and support windows.** `server` Loopback fixtures cover eligibility, addressed responses and moderation updates. In-game acceptance still needs a server with petition and Soulmark support, an enabled Test Buff event, and staff approval and native world announcement handlers where those packets are used.

## Spirit Shrouds and Monster Missions

- **Live acceptance.** `server` Needs a server with Spirit Shrouds, Monster Mission roles and Shroud Bank storage enabled.
  - Check a real mission through role selection, zoning, rejoining, failure and success.
  - Confirm the normal profile and possessions arrive before the mission's rewards.
  - Confirm the shroudkeeper return path, and inspecting and withdrawing stored items near the banker in both interfaces.
- **Profile type zero in the EQEmu draft.** `server` The EQEmu server draft leaves the profile type zero in some snapshots.
  - Now: Hailstone uses the accepted catalog context for local transitions, and recognizes an alternate class or race
    from the character list on relog.
  - A same-class, same-race form needs a populated profile type to be identifiable after reconnecting.
- **Shroud Bank access.** `server` The RoF2 bank's Shroud Bank button sends `OP_AltStorage` action 0 to the current banker; the draft server accepts it only after it has authorized that NPC.
  - The shroudkeeper authorizes and opens storage in one interaction; ordinary bankers need server-side authorization
    for first-time access in the draft.
- **Draft decoder bugs.** `server`
  - The draft server's Spirit Shroud request decoders count two extra bytes (the application opcode stock RoF2 sends); a server using the draft must fix them before form requests work.
  - It must also resend the role offer when a player rejoins a mission before selecting a role.
- **`OP_ShroudRemove` (0x67e8).** `server`
  - Unknown: the RoF2 handler only shows eqstr 5191 (wait for the transformation) in a 45-second dialog, not which way the form changes.
  - Now: no dialog. The next `OP_Shroud` is treated as the return to the original form, as the EQEmu draft uses it.
  - Settle: a capture from a server with shrouds, or a trace of what the original does with the profile type on that `OP_Shroud`.
- **Draft-only paths.** `server` RoF2 does none of these (0x414320 keeps the field as the shroudkeeper's id):
  - a `ShroudSelectionWindow` whose spawn field names the active shared task opens the forms as Monster Mission roles;
  - a roster template id of 16 or less without a catalog is shown as a class name;
  - a character-list `ShroudClass`/`ShroudRace` unlike the base class/race marks the character as shrouded when the
    profile type is 0.
  - Stock EQEmu sends ShroudClass/ShroudRace equal to the base values and no shroud packets, so none fires there.

## Legacy environmental particles

- **Legacy particle switches** `player` (`app/switch_particles.*`, `assets/legacy_particles.*`).
  - Explicit-position stage-2 slots are drawn from the player's old `spells.eff`; actor-dependent old selectors are skipped.
  - Closing a switch removes its particles at once, not with the native one-second shutdown fade.
  - Waterfall seen live (Stonebrunt). Open: the unsupported selectors, the shutdown tail, the slot level gates (not tried with a low-level character).

## Server add-on policy

- **Required/allow/block policy.** `server` Unit-tested, not live.
  - Live acceptance needs: a first and a return visit; a server fixing its policy; installing missing
    requirements; native consent allowed/refused/closed; a required add-on failing in the world (the chat warning);
    both UI packs and a physical controller; an external upscaler allowed/blocked/updated, then restart.
  - The server does not send its policy until the zone-in.
  - It is a client extension, not a server-side attestation or anti-cheat mechanism.
- **Server add-ons warning and its Retry.** `server` Unit-tested, not live. Not tried: a required plugin that throws and
  is retried on a live server; a required script that fails and is retried; both packs with a physical controller; the
  client's own window (no test drives it).
- **Minimum versions on required add-ons.** `server` Unit-tested, not live. Not tried: an exact, older and newer
  installed version at the zone-in; an older client refused by a server using the versioned form.
- **Texture packs and required tools.** `server`
  - Texture packs (Texture Studio's output in `textures/`) are not add-ons and have no repository, so no list names them. A server can block the Texture Studio tool, not packs already built.
  - A required tool is met by its installation: the client does not start it and cannot tell whether it runs.

## Server map ownership

- **Ownership and NPC Find suppression.** `server` Synthetic tests only; live tracking-class/GM changes, zoning,
  retirement and real server replies still need acceptance in both UI packs. Find replies are matched to requests in
  order, as without a map policy (the Navigation row below).
- **Tracking on the player's own death.** `player`
  - Now: the client empties the tracking list and closes the window when the player dies (as for Find paths and walks); it can be opened again once alive.
  - Unknown: what RoF2's CTrackingWnd does on death. A death usually zones the player anyway, which empties the list in either case.
  - Settle: a capture of a death with the window open, then a same-zone respawn.

## Modular interfaces

- **World-nameplate canvas.** `player` Synthetic tests cover parsing, painting, ownership and input. Actual GPU depth,
  dense scenes, sustained zoning and physical mouse/controller acceptance remain open. Add-ons own their layouts
  and must validate them in a live session.
- **Invisibility versus undead on another spawn** `player` (Hailstone's optional `[Name]`).
  - Now: marked only while the spawn is the target and its OP_TargetBuffs list holds the effect.
  - EQEmu's spawn record and SpawnAppearance carry regular invisibility only, and the server decides whose buffs it sends; a server would have to send more to mark other spawns.
- **Native canvas providers.** `player` Same caption visibility and physical input checks.
  - Open: live interoperability with a compiled nameplate add-on, and dense-scene performance.
    Check overlays on standard and stacked custom plates while targeting, moving behind walls and changing zones.
  - Stock spawn appearance combines invisibility and Hide; exact invisibility types are known only from received self
    or current-target spell effects.

- **Shared `hs.UI` contract.** `player`
  - The migrated Modern/Gamepad presentations need live acceptance of mouse, keyboard and controller workflows, zoning and interface changes.
  - Declared base packs inherit presentations; exposing a new data/action method does not design its screen.
  - Host feature discovery is separate from server-provided data and the caller's permissions.

## Evolving items

- **Live acceptance.** `server` Checked against RoF2's handlers and EQEmu's serializer: Final Result (action 4),
  progress updates (action 0) and the transfer's actions (1 open, 2 details, 3 transfer). Not tried live: owned and
  linked item inspection, progress through an actual evolution, a transfer and refusal, replacement items across zoning,
  physical controller input.
- **Zero final-id hint.** `server` Sent as received. A stock server that uses only that hint may not answer; servers
  that resolve the family from the source can return the final form.
- **Transfer details reply.** `server`
  - Unknown: RoF2's reply names only the source and destination evolving IDs, with no request nonce, so an older reply for the same pair looks like a fresh one.
  - Now: Hailstone checks the current pair, the live original items and a local approval revision; the server recalculates on commit.
  - Settle: a server-provided nonce.
  - With no preview (EQEmu sends none when it cannot find either item), closing and reopening the window allows a
    fresh request. Hailstone never makes up compatibility or result items.
  - No success acknowledgment: a submitted transfer waits for inventory changes and server messages.

## Adventures (LDoN)

- **Live acceptance.** `server` Checked against the stock RoF2 executable: request, stats and leaderboard
  opcodes/offsets, native ten-second refresh guards, twenty-unit inclusive recruiter range, minute-ceiling timers, tied
  ranking. Stock EQEmu provides the fixed incoming layouts. Untested: live request/offer/entry/completion/leave,
  cross-zone sync, actual server standings, physical controller.
- **Leaderboard category.** `server`
  - Unknown: stock EQEmu zeroes the reply's category words. Requests are serialized, but after the thirty-second recovery timeout a very late reply cannot be tied to the selected category.
  - Settle: a server-provided request identifier.
  - Native disables selectors during its ten-second guard. Hailstone deliberately allows choosing a pending category
    and sends only the latest after the previous reply.
- **Request with no known group leader.** `trace` RoF2's leader test (`0x4209f0`) reads the group's leader without
  checking it exists, so a group with no leader does not happen there. Hailstone can hold a group before the leader
  is known. Now: refused with eqstr 5127, as for a member who is not the leader. Settle: a capture where the group
  list arrives without its leader.
- **Delayed offers.** `server` An offer carries no recruiter or request ID. After the eight-second wait expires and a
  new request is sent, a very late offer can be mistaken for the newer one.
- **Leave replies on other servers.** `server`
  - EQEmu reports a granted leave or expiry with an AdventureInfo notice. Hailstone also clears the assignment
    on an empty AdventureData snapshot.
  - A server that uses a different reply may require a zone change to refresh the client. Settle with a capture of
    the server's leave response.
  - RoF2's adventure dispatcher (`0x420610`) also resets the adventure state (`AdventureMgr_SetState(0)`) on opcode
    0x0dcb, which EQEmu's patch_RoF2.conf does not map and no stock server sends; whether a live server answered a
    leave with it is not established.
- **AdventureData's risk.** `server`
  - RoF2 sets the window's risk choice to risk - 1 (`0x618790`, the 1 normal / 2 high of its own request); stock EQEmu sends 0 normal / 1 high.
  - Now: nonzero shows as high. Right for EQEmu; a server sending RoF2's 1 for normal would show as high.
  - Settle: a capture from the original live servers.
- **Reserved words.** `server`
  - Unknown: the native meaning of AdventureData's leading/trailing reserved words and leaderboard header +4.
  - Hailstone uses the briefing and timers to distinguish an assignment from a finished-only snapshot and ignores
    the leaderboard reserved word.
  - Some native actor interaction predicates beyond recruiter class, corpse status and range are not reproduced.

## Fellowships

- **No server yet.** `server` Stock EQEmu does not send RoF2 fellowship packets, so nothing here has met a server.
  - Native requests and roster/vitality fields checked against the original handlers, and against EQEmu PR #5134
    "TOB: Fellowships" (open, unmerged) as a protocol reference.
  - Untested: live cross-zone sync, XP awards, camp gameplay.
- **64-member rosters.** `server`
  - The 64-member array layout and the 1080-byte invitation are extensions beyond RoF2, documented in `docs/protocol/rof2-packets.md`.
  - PR #5134 hard-caps its model and serializers at twelve, so its membership rule alone cannot enable 64.
  - Settle: a server that sends expanded rosters, and a live roster capture above twelve.
- **Declining an invitation.** `server`
  - Sends action 4, as RoF2 does (`Send_Opcode_0x7121` @0x668710), on no and on the dialog's 100-second timeout.
    PR #5134 reads action 4 as a legacy camp destruction; that is the server's to fix, since RoF2 sends the same.
  - Settle: a server that handles action 4 as a decline.

## Social and friends

- **`/who friends`.** `player`
  - Sends OP_FriendsWho built as Who_BuildAndSendRequest builds it (confirmed), and shows the server's ordinary who response.
  - Tested only against stock EQEmu's response as read from its source: online, anonymous and roleplaying friends shown, offline friends left out.
  - Settle: a live session against a stock server with friends in other zones, some going online and offline.

## Shared archive memory

- **`assets.shared_memory=auto`** `player` (docs/layout.md "Shared archive memory").
  - Measured on Linux only, one and two clients in one zone (docs/research/shared-asset-memory.md). Windows and macOS
    mapping, locking and eviction are unit-tested only. Not measured: sustained play with zoning, more clients.
  - A cache file is checked once per client, then trusted: damage on disk while a client runs is not noticed by that
    client (the parsers still bound what they read).

## Experimental rendering

- **Streamer Mode capture** `player`
  - The Vulkan output copies the world before the UI and blanks outside gameplay. Frame Generation uses another
    image and is unsupported. Verify the actual OBS recording on different window systems and GPUs. Include
    overlapping windows, resizing, losing the device, changing zones and closing the output. The source must
    never switch to the game window. Use a test account and synthetic chat.

- **GPU visibility, character streaming and enhanced lighting** `player`
  - The options in docs/graphics.md are off by default. Compare the same moving view with each option independently
    across indoor and outdoor zones. Check thin occluders, TAA jitter, water at multiple levels, foliage in motion,
    crowded character changes and GPU memory under pressure. The cloud shadow approximation needs a comparison
    with the actual sky cover. Repeat on integrated and discrete devices before choosing defaults.

- **Direct3D 12** `player`
  - Unknown: how the experimental renderer (docs/graphics.md "Direct3D 12") does on real Windows drivers. It has run
    under Wine with vkd3d-proton only, which translates it to Vulkan.
  - Settle: play on Windows with AMD, Intel and NVIDIA: login, zoning, crowds, resizing, full screen, a driver reset,
    and frame times beside Vulkan's.

- **Direct3D 12 faces culled** `player`
  - Unknown: none left for the winding. The module culls the back faces of the one-sided zone runs, object parts and
    character parts as Vulkan does, per run and part (`two_sided`, `front_ccw` in `rhi::ZoneRun`, `rhi::ObjectPart`,
    `rhi::ActorPart`; `d3d12/zone_pipelines.inc`, `object_pipelines.inc`, `actor_pipelines.inc`). Vulkan's scene
    viewport is flipped so that clip +Y is up, as the module's clip space is with Direct3D's viewport, so a triangle
    lands on the target the same way and both read its winding there: Vulkan's clockwise front is
    `FrontCounterClockwise` false. Seen on Windows for the zone (2026-12-22): drawn both sides, an armour shelf's chest
    plate showed dark, spiky patches moving with the camera; culled, it matches Vulkan. Shadows and reflections still
    draw both sides (Vulkan's reflections cull by the mirrored winding).
  - Settle: a translucent cloak and an EQG character seen from behind, beside Vulkan, then this row can go.

- **OpenGL** `player`
  - Unknown: how the experimental renderer (docs/graphics.md "OpenGL") does on the old graphics cards it is for, and on
    Windows drivers.
  - Settle: the same play as for Direct3D 12, on cards that stop at OpenGL 3.3 or 4.x. A driver reset matters most:
    only drivers that report one can recover from it.

- **Metal** `player`
  - Test 0, 8 and 32 moving lights and stacked rooms, with the tile lists on and off. Compare a rotating camera
    and changing targets. Check 67 %, 50 %, then 67 % again at 4K with frame generation off and on. Compare
    three-window presentation intervals when focus changes. The indirect draw and residency paths remain opt-in
    until device traces establish a benefit and API validation confirms the resource lifetimes.
  - Image quality and frame times compared with Vulkan remain unverified on Apple Silicon. What each part of the drawing
    for tile memory saves there is an estimate from the general rules of such GPUs and from a virtual machine's GPU. A
    `/debug_perf_gather` on an M4 Max with one sample showed no difference (5.7 ms of GPU time with all parts and with
    none), but vertical sync held it to 120 FPS, where such a GPU lowers its clock. One that is not held (the run sees
    to that itself now), with and without MSAA, settles it.
  - MetalFX (docs/graphics.md "MetalFX") is written from Apple's documentation. It runs on an M4 Max; open are whether
    its picture is steady (a wrong sign of the jitter or the motion would shake or smear it) and whether macOS 26's
    frame interpolator takes the pictures' 10-bit format. The client's own upscaler or frame generation goes on where
    MetalFX says no. A Mac settles each: a still and a moving view at 67 %, with and without Frame Generation, and the
    log's "MetalFX" lines.
  - Run the Metal GPU test with API validation, then compare the same views and settings with
    `tools/renderer_parity.py` (docs/graphics.md "Metal"). Check Retina resizing, full screen, zoning, water, shadows,
    crowds, temporal effects, cached UI and recovery with `/debug_gpulost`. In Modern, compare one and three clients
    and record the GPU time and both CPU waits in `/perf`.

## Experimental rendering presets

- **Local light and environmental marks** `player`
  - Baked probe samples can mix adjacent floors. Marks follow estimated foot positions and the impact cue's
    target position. Check stairs, overlapping rooms, swimming, crowded raids and moving targets in live play.
- **Ray queries, meshlets and HDR output** `player`
  - Optional indirect lighting traces static triangles only. Check visible leaks across walls and floors,
    changes when crossing grid cells, moving lights and zone load cost on different drivers. Meshlet bounds
    and HDR encoding are still synthetic tests. Verify drawing and SDR fallback on HDR displays.
- **Actor and terrain shading hints** `player`
  - Material names and a few classic texture families guide the modern visual presets. Check custom
    textures and mixed materials against their intended appearance. Unknown names retain ordinary shading.
- **Neural texture decoding** `player`
  - The test-only Vulkan decoder agrees closely with Intel's CPU kernels on one 4K bundle. Full RGBA8
    reconstruction costs more memory than directly sampled BC7. Measure a bounded cache or direct inference
    with actual Hailstone materials, including frame time, resident memory and quality on other drivers.
- **Adaptive culling and texture budgets** `player`
  - The live Plane of Knowledge measurement averaged 22 actor instances despite 401 zone spawns. Compare fixed
    and adaptive selection in dense player crowds and on more drivers. Adaptive GPU culling weighs the triangles it
    saves against two cost constants (`render/cull_choice.h`) measured on one card (RX 7900 GRE); other GPUs would
    settle them. Check the combined texture budget and distant poses while zoning.
- **Temporal lighting and reflections** `player`
  - Temporal lighting relies on the selected resolve. Check disocclusion, ghosting and reflected moving characters
    during play, including a renderer restart. The water view covers one height and only draws prepared actors.

## Shared GPU textures

The experimental texture broker (docs/graphics.md "Shared GPU textures", docs/research/shared-gpu-memory.md):

- **Failure paths** `player`
  - A client denied a lease skips the imported work and rebuilds privately from the original assets. A slow
    frame keeps its lease until GPU completion. A real device loss triggers renderer recovery.
  - Verify on Windows and Linux with two or more active clients and Vulkan validation. End the broker, end a client
    holding a lease, delay a lease beyond five seconds and stall a frame. Check the remaining clients, private
    reload, texture contents and lifetime during recovery. A peer disconnect during a stalled GPU submission
    still needs testing at the broker's idle limit.

## Network and session

- **Launcher tickets.** `server`
  - Checked against the RoF2 client: the token packet layout, the native switches (`/ticket:`, `/name:`, `/server:`;
    eqgame `InitGameInstance` @005fdec0) and returned-token replacement.
  - Not checked: live ticket issuance/redemption, expiration, returned-token lifetime and world restrictions against a production issuer.
  - Settle: a live launch against a token-issuing login server.
- **Return Home on the character select.** `trace`
  - Now: enabled for a character whose list entry has both `go_home` and `enabled` set.
  - The original checks `bCanGoHome` and `bUseable` (`CCharacterListWnd::EnableButtons` @0x42f4b0); that `bUseable`
    comes from the list's `enabled` byte is assumed. Stock EQEmu always sends `enabled = 1`.
  - Settle: tracing where OP_SendCharInfo's handler fills `CharSelectInfo` +0x15c.
- **World service endpoint slots.** `trace`
  - The world reply supplies 16 ordered strings, retained for the current world connection. Observed readers include commerce and activation-code services.
  - Settle: map the remaining slots against an active account-service integration.
- **Expedition Find Entrance (0x4fd0).** `server`
  - Now: the button shows when the compass names an entrance switch (stock EQEmu fills `dz_switch_id`), and a click
    replaces any shown path with the request. Stock EQEmu has no handler for 0x4fd0, so no path comes back there.
  - Settle: a server that answers the request, or the original's reply handling traced.
- **World entry refusal 0x69d4 with a nonzero value.** `trace`
  - Now: zero cancels the entry with eqstr 5118 (the race needs an expansion), as `DoCharacterSelection` does; a
    nonzero value keeps the entry waiting with a status line. The original's handling of a nonzero value was not read.
  - Settle: `HandleWorldMessage`'s case 0x69d4 and what `DoCharacterSelection` does with its flag for a nonzero payload.
- **Caps on server-keyed lists.** `trace` Lists the server fills by ids or names of its own choosing stop taking new
  entries at generous caps, against a flood of made-up keys.
  - Now: tributes and their descriptions, personal and guild, 4096 ids each (`net::kTributesKept`); bazaar traders and
    search rows, 4096 each (`game::kBazaarTradersKept`, `kBazaarResultsKept`); the shared task's members, 1024
    (`game::kSharedTaskMembersKept`); raid members, 1024 (`game::kRaidMembersKept`, an extension past RoF2's 72,
    CRaid::AddRaidMember); a task's elements, 256 activity ids (`game::kMaxTaskElements`, past the original's 20
    slots); joined chat channels, 64 (`net::kMaxChatChannels`, past /1../10); point merchant items, 4096
    (`net::kMaxPointMerchantItems`); OP_InterruptCast arguments, 9 (the formatter's %1..%9). Group mana and endurance,
    other casters' casts and augment solvent texts are kept only for a spawn the client knows or a window that asked.
  - Unknown: what the original holds of the tributes, bazaar traders and rows and shared task members.
  - Settle: the original's containers for them (CTributeManager, CBazaarSearchWnd, CTaskManager's member list).
- **OP_TaskDescription for a slot outside the table.** `server` A description whose type and slot are not in the
  original's task slots (types 0 and 1 slot 0, types 2 and 3 slots 0..28, `game::task_slot_valid`) is dropped.
  - Unknown: what CTaskManager_HandleTaskDescription @0x4812b0 does with such a slot (the completion handler reads a
    null slot and crashes). Stock EQEmu sends only valid slots.
  - Settle: reading how 0x4812b0 picks the entry it fills.
- **Undefined zone-in packets.** `trace` The client does not send the zone-in packets EQEmu's RoF2 table does not define
  (tribute, social post and similar). EQEmu servers do not need them.
- **Unnamed packets get no answer.** `player`
  - Packets with no name in EQEmu's RoF2 table are sent but get no answer: the opcodes behind `/shieldgroup`,
    `/decaycorpse`, `/uptime`, `/servertransfer`, `/acompare`, `/spellscribe`, `/offlinemode` and the veteran reward
    claim; the bazaar's and barter hall's Find (0x0e44); the duel refusal.
  - A plain duel refusal (declined or ignored) also goes as EQEmu's 12-byte OP_DuelDecline, which tells the challenger.
  - "Already dueling" and "considering another duel" (kinds 1 and 2) are not reported on EQEmu, which refuses such
    challenges before they reach the player.
- **Server files: unacknowledged pieces.** `server`
  - The server script cannot see what a client has acknowledged (EQEmu's Lua has no view of the resend queue).
  - Now: what a client that never acknowledges makes the zone hold is bounded only by the rates:
    `files_chunks_per_second_zone` x 32 KB for EQEmu's 30 s resend timeout, about 1 GB at the defaults.
  - Settle (what default is safe): a Lua call for a client's unacknowledged bytes, or a live measurement of the zone's memory under such a client.
- **Server files on a Windows server.** `server`
  - The script notices a file changed in place since its hashing by its size only (a PowerShell start per file to read its time would be too slow).
  - A file rewritten with the same size keeps its old hash until the next listing (`files_rescan`, `#reloadquest`); the client then finds it damaged and keeps its old files.
  - Settle: a cheap way to read a file's time from EQEmu's Lua on Windows.
- **Declining a group invite.** `player`
  - Sends `OP_CancelInvite`, which stock EQEmu does not handle; the inviter is told only on a server with the Hailstone server script (`server/`).
  - The relay was checked live once, on the NMS test server (docs/todo.md "Network and session"), not yet on a stock server.
  - The stock handler's other step, removing the decliner from its group, is not done.
- **Group pet targeting: which pet.** `player`
  - Unknown: RoF2's F1 (ExecuteCmd case TARGETME @0x4d8000) takes the first spawn whose MasterID is the player's and
    that is not a temporary pet; F2..F6 (case PARTY1..5 @0x4d80c0) take the member's PetID (+0x2b4). How RoF2 fills
    PetID, and whether a mercenary, an untargetable spawn or a corpse can be either one, is not traced.
  - Now: both keys and the Modern pet bar take the live, targetable spawn of pet type whose owner id is the member's,
    skipping temporary pets, mercenaries and corpses (`group_member_pet`, net/game_connection_group.cpp).
  - Settle: the writers of PetID in the spawn and charm handlers, or a live RoF2 session with a mercenary and a charm.
- **Login: already online and kick.** `server`
  - Mock tests cover both replies to a confirmed session removal. Live coverage is pending.
  - The login reply's two leading bytes (EQEmu sends 0, 0) are not copied by `LoginClient::OnPlayerLogin`; their use is unknown.
  - The handshake reply's extra string is read and unused, as in eqmain.
  - Server pushes 0x25–0x2d and 0x31 are logged and ignored. Handling the expansion offers sent on 0x31 remains open.
- **Server select: Play for every world.** `player`
  - Now: Play is offered for every world, whatever its status. eqmain's play handler
    (`ServerSelectWnd::WndNotification` @0x10038310) and its row builder (@0x10036750) check none; not every caller of the button was read.
  - Settle: the RoF2 client's server select with a locked world listed.
- **OP_Weblink.** `player`
  - The original opens the address in an in-game HTML window (`WebManager_CreateHtmlWnd`, Gecko).
  - Now: Hailstone opens it in its own browser window (the system's browser without the helper), http(s) only (docs/browser.md).
  - Unknown: what the original does with other schemes, and the window's size and controls (not in the export).
    Settle: tracing `WebManager_CreateHtmlWnd` and `CHtmlWnd`.
  - Unknown: whether it reuses one window for a second link, and whether it limits a flood. Hailstone limits
    server links (`app/server_links.h`, docs/browser.md). Settle: tracing `CHtmlWnd` creation in the OP_Weblink case (@0x4c5b5d).
  - The links' tabs are the player's. Hailstone does not open a link to this computer or the player's network, and
    keeps their cookies apart from the player's tabs.
  - Unknown: whether the original refuses any host, or shares the HTML window's cookies with the player's own pages.
- **The guild window's Go to URL** `player` (`CGuildMgmtWnd`, `GotoURL`).
  - Unknown: what the original does with the guild's URL.
  - Now: opened as `/url` would, only when http(s) (one without a scheme gets `http://`); otherwise a line in chat (docs/browser.md).
  - Settle: tracing `CGuildMgmtWnd::WndNotification`'s GotoURL case.
- **Login receive-idle timeout.** `player` A client choice of 14.8 s. The original login manager sets no receive-idle
  limit; what the original login owner does with a silent link is not traced.
- **World and zone admission progress.** `player` Hailstone gives each required step 180 seconds even on a live
  transport (docs/protocol/rof2-packets.md "Admission progress"). The original's response to a missing step
  while keepalives continue is unverified. Trace the world and zone entry waits with a delayed application reply.
- **Chat link (UCS) timeouts and retries.** `player`
  - Follows UniversalChatProxy_Connect @0x7f0040's Params (chat_server.cpp `ucs_session_options`) and the owner check in
    UniversalChatProxy_GiveTime @0x7efea0 (every 5 s, unacknowledged data over 30 s ends the link).
  - Hailstone's own choices, not the original's:
    - a 60 s receive limit on the chat link (the original sets none, so a link that stopped delivering is never noticed);
    - a 30 s deadline for the MailLogin reply (the original waits on the link alone);
    - DNS counted inside the 30 s connection deadline;
    - automatic retries after 5 s doubling to 60 s, at most 5 in a row. The original's ChatServerGiveTime @0x5382d0
      drops a lost proxy and waits for the next OP_SetChatServer2; `reconnect_delay` 0 does the same.
  - A link stock UCS closes before answering the login counts as a refusal and is not retried (EQEmu closes it on a bad key).
  - Settle (whether to keep the retries): how often a stock server drops the chat link mid-session.
  - Dropping a lost chat link prints nothing, as in the original (ChatServerGiveTime).
  - Channel text sent while the link is down goes through the zone and is lost at the chat server silently.
  - After a retry the client rejoins only ChannelAutoJoin's channels (with "Autojoining channels..."), not ones joined by hand.
- **SessionResponse from another address.** `player`
  - Now: a SessionResponse with the client's connect code is taken from any address and port, and the session moves there.
  - Why: EQEmu binds its UDP socket to 0.0.0.0 and replies without IP_PKTINFO, so a host reached on a secondary or
    failover address answers from the address its route picks; refusing it left such servers unable to connect.
  - Cost: the connect code goes out in clear, so an observer of the SessionRequest can answer first and take the
    session (and the login) to their own host. Such an observer can usually forge the server's address too, so
    pinning it would gain little.
  - Unknown: whether the original's UdpConnection checks the reply's address. Settle: tracing its SessionResponse case.
- **OP_OutOfSession (`00 1d`).** `player`
  - Now: ends the session when it is EQEmu's six-byte form with a connect code of zero or ours; any other length or
    code is dropped. EQEmu sends a zero code, so requiring ours alone would refuse a stock server's.
  - Unknown: whether the original's UdpConnection checks anything in it before ending the link, and with which reason.
  - Settle: reading the `00 1d` case of the original's UdpConnection packet handler.
  - Risk: nothing in it is authenticated; anyone who can forge the server's source address and guess the client's UDP
    port (a sweep of the ephemeral range) can still end a session by sending the zero-code form.
  - Honouring it only when the session is otherwise quiet would close that, but delay the end of a session a stock
    server has forgotten (it answers every datagram with `00 1d`). So the client keeps EQEmu's behaviour until the
    original's check is known.
- **Link-death timer.** `trace`
  - Now: counts from the last keepalive (`00 06`, taken before its CRC is checked, as EQEmu does) or datagram that
    passed the CRC and decode. EQEmu's own peer restarts it for any datagram from the address.
  - Unknown: whether the original's last-receive time (UdpConnection +0x1d0) is set before or after its CRC check.
  - Settle: reading where +0x1d0 is written in the receive path.
- **Cumulative Ack equal to the next sequence.** `trace`
  - Now: an Ack (`00 15`) whose 16 bits equal the next sequence to send widens to that sequence itself, not 65536
    back, so it acknowledges every packet in flight, including ones the server cannot have received yet. That is the
    original's AckAll (@0x8cdf50: `ack > next` moves it back, `ack == next` does not).
  - A stock server acknowledges only what it received, and with at most 400 packets in flight such an ack can only be
    one 65536 sequences old.
  - Settle (whether to treat it as one behind the oldest instead): whether the original meant it, or a live capture of
    an old ack arriving that late.
- **eqhost.txt.** `player`
  - Now: a `Host` line without a port gives the new server the login screen's default port (`ServerProfile::port`,
    5997). EQEmu's login server takes RoF2 on 5999 by default (docs/protocol/login.md).
  - Unknown: the original's missing-port default. `LoginClient::Host::Host` 0x10008390 passes the part after `:`
    through atoi; what it does with none is not read.
  - eqmain's `LoginClient::ReadHosts` (0x1000e1d0, rof2decomp notes/eqmain.md) reads `Host`, then `Host1`, `Host2`
    and so on until an empty value, moving to the next on a failed connect. Hailstone's application reads only
    `[LoginServer]`'s first `Host` (its network API accepts a host list).
- **Membership details.** `player` The feature ids' names and the refusal lines are decoded
  (`game/feature_restrictions.h`); the other uses of the 22 entries are not.
- **Spawn suffix in destructible form** `trace` (OtherData 0xe1).
  - Now: the client reads no suffix there. EQEmu writes one only when it is not empty.
  - Unknown: the original appears to read one whenever bit 0x20 is set (`EQPlayer::UnSerializeSpawn`), and to treat
    only bit 0x04 as interactive.
  - Settle: a capture of a destructible spawn with a suffix, or the original's register use at `UnSerializeSpawn`.
- **Plugins' WebSocket connections on Windows and over TLS.** `server`
  - Now: the WinHTTP back end (`platform/websocket.cpp`) is written from Microsoft's documentation and is on
    (`HAILSTONE_WINHTTP_WEBSOCKET=OFF` switches it off). The loopback tests run on Windows and under Wine.
    On Windows a ping during a large upload could change the bytes received without changing the message length.
    With 8 KiB fragments the receiver got the original message and matching pong. Wine differs (docs/ci.md).
    Still to check on Windows, including against a real service over TLS
    - Whether WinHTTP answers a ping while no `WinHttpWebSocketReceive` is pending: the reader stops receiving while
      the caller's receive buffer is full. Wine answers only inside a receive.
    - "An upgrade that is never answered" ending near its 1 s with `ERROR_WINHTTP_TIMEOUT`, and how long a close while
      connecting takes (expected: the rest of the handshake's 20 s, in WinHTTP's per-phase bounds). The wait for the
      answer has its receive timeout and `WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT` set to what is left once the
      request is out; whether Windows takes a change to them after `WinHttpSendRequest` is not documented (before it,
      both are the whole 20 s).
    - That closing a handle under a synchronous call does not crash or hang (`WsHandle::cancel`, as `http_get`'s
      `Request`), and that it ends that call. Microsoft documents closing a handle as the way to end a call for
      asynchronous requests only, says never to close a synchronous request's, and names `WinHttpWebSocketClose` as
      what cancels a pending receive; Wine's ends neither. On it hang: a peer that never answers our close frame
      (the reader's receive), and the caller closing while the sender is inside a `WinHttpWebSocketSend` to a peer
      that stopped reading (a watcher thread gives the sender 1 s, then cancels; "closing while a send is stuck" is
      only a WARN under Wine). Until a run shows it, such a worker may stay until the peer goes, outside the exit's
      1.5 s wait.
    - The timeouts after the upgrade: whether the WebSocket handle takes over the request's receive timeout (set to
      none before `WinHttpWebSocketCompleteUpgrade`) or its own (Wine: a 30 s socket timeout that sends an
      unsolicited pong and waits on), and whether a send to a peer that stopped reading ever times out.
    - An IPv6 address (cracked by `WinHttpCrackUrl` as `http_get` does), and whether WinHTTP checks the server's
      `Sec-WebSocket-Accept` (libcurl does not).
  - The real fix for the closes that wait is WinHTTP's asynchronous mode (`WINHTTP_FLAG_ASYNC`, docs/todo.md), where
    closing the handle and `WinHttpWebSocketClose` are documented to end the calls at once.
  - `wss://` is not unit tested on any platform (no certificates in the tests); on Linux a plugin's `wss://`
    connection has run against a real service, with libcurl 8.23.0 only.
    libcurl 8.14 to 8.22 were read in its source, not run. libcurl 8.16.0 alone cancels a running name lookup's
    thread when a transfer is taken away during the lookup (dropped again in 8.17.0, whose source says it caused
    hanging and resource leaks); with 8.16.0 a connection closed or timed out during a lookup meets that code, as
    `http_get`'s cancel does. 8.16.0 was not run, and it is not refused.
  - Settle: the unit tests run on Windows itself, and a plugin's `wss://` connection on Windows against a real
    service. For 8.16.0: a run of the tests and of a close during a slow name lookup with that libcurl. For the
    minimum: a run of the tests with libcurl 8.14.0.

## Updates

- **First update of a hand-extracted folder.** `player`
  - A hand-extracted Hailstone folder has no record of what was shipped (`update/installed.txt`), so its first update
    removes none of the files a release dropped; later updates do (docs/updater.md).
  - Settle: a file list in the first-install archives.
- **Windows paths of the updater.** `player` A scratch install exercises a running program and its loaded SDL library
  through install and rollback. Still open are the WinHTTP download and the browser files in a full release.
  Settle with a release installed and updated on Windows.
- **Other windows on the same folder.** `player` Hailstone windows on the same folder that the client did not start
  itself (not the box set's) are not seen when it installs an update at quit.

## Movement and collision

- **Floating spawns (fly mode 4).** `player`
  - Now (Hailstone's choice): another spawn in fly mode 4 is kept at the height its updates give, moving or at rest,
    and only kept out of the floor (`WorldState::smooth`), as a flying or levitating one is.
  - Known: GetEnvCoefficients @0x8d09d0, for a body not in fly mode 0, sets the position's z to the physics manager's
    +0x14 at (y, x, z - 10, or FloorHeight when that is lower) whenever it finds a floor, at every Step @0x8d11a0.
    The local player's reading (`get_env_coefficients`) takes that answer as the floor itself.
  - Unknown: what +0x14 answers relative to the spawn's z (a floor, or a height over it), so how high the original
    draws a floating spawn.
  - Settle: the analysis of the physics manager's +0x14, or a floating NPC (EQEmu's GravityBehavior 4) watched in
    the original client.
- **Collision radius.** `player`
  - Now: collision sweeps and the ceiling query use a stand-in radius (0.475 x avatar height, 1.78 for a human).
  - Static inspection of the native actor callback resolves an explicit volume override, or a model radius with stored
    scale factors; the runtime selection for player actors is not verified.
  - `CharacterModel::bounding_radius` is not a safe substitute: its provenance is mixed (authored WLD skeleton data,
    derived static-model bounds, or no EQG value).
  - The floor-probe lift and solid-ladder alternatives compensate meanwhile.
  - Settle: a read-only runtime probe of the native actor's selected volume, override, scale and COFactor.
- **Swept-sphere numerics** `player` (`game/sphere_sweep.*`).
  - An independent implementation; native FPU rounding is still approximate.
  - Settled by static inspection, with synthetic float/double regressions: capsule candidate ordering/counting,
    axial/tangent branches, parallel edge-region refusal.
  - The old mismatch counts (12 of 3000 triangle, 73 of 30000 random) are from the older implementation.
  - Settle: replaying the external vectors, and new targeted recordings.
- **Parallel edge region and capsule candidates.** `player`
  - The edge-region rule for a path parallel to the triangle's plane (refused: no hit, `sweep_triangle` when
    `toward == 0`), and the capsule's candidate order and count (cylinder, start cap, far cap; one usable root picks
    the first, even outside the move).
  - Source: a reading of the original's code, not its recordings; not yet replayed against the recorded vectors
    (docs/todo.md). Checked: SweptSphereTriangle's edge-region selector @0x7a63c0, SweptSphereEdge @0x7a9220.
  - Settle: running tests/movement_vectors_test.cpp with `HAILSTONE_VECTORS_DIR`, and recordings aimed at parallel
    moves and centres inside a capsule.
- **Collision against other spawns.** `player`
  - Omits the native bone-attachment geometry (held items); bodies themselves do not block, by the static reading.
  - Remote ladder-contact probes use zone and door geometry, not a full port of actor attachment collision.
  - Hailstone's NPC collision (docs/mechanics.md "NPC collision") is its own rule on top.
- **Vehicles** `player` (our own design, `docs/mechanics.md` "Boats").
  - Our numbers, unit-tested only, not against a real dock or the LAUNCH model: the helm's collision (16 probes of
    radius 1 at the hull's outline), the rails (a drop over 4 units), the hull's refresh (every 200 ms).
  - A probe already touching something where a step starts is not held by it (so a boat is never stuck); a hull
    resting on a dock can therefore be steered through it where only that probe would catch it.
  - Boats the server moves into each other are the server's; so is a boat a zone script moves riders off (PEQ drops
    them at the next zone's dock).
  - With live game files the classic launches and some ships (LAUNCH, race 72 PRE) have no model, so they are drawn
    as humans and are no boats. RoF2's zone `_chr` archives have them.
- **Jump crouch window.** `player`
  - Takes the duck clip's length (0x406740's virtual getter @0x1003d580: +0x2c). A Luclin human's 800 ms gives the
    500 cap either way.
  - The jump animation the still-collision test asks for is the renderer's last choice (a frame late at most).
  - A controlled spawn that is not drawn (first person) counts the 500 ms after a jump.
- **Frame rate.** `player`
  - The game rules run on a 60 Hz game clock (docs/mechanics.md "Frame rate"), as the original's would at 60 frames a
    second. Whether players ran the original at 60 is not known (it was chosen).
  - With `game.fixed_step = 0` the movement rules run once per drawn frame, as the original's code does:
    - a collision hold in the air keeps SpeedZ (a deliberate difference, docs/mechanics.md "Held in the air"; whether
      the original hung at a jump's top at high frame rates was not tried);
    - the air friction (0.99 a frame) makes a standing jump reach about 5.2 at 60 frames a second, 4.8 at 144 and 3.1 at 500.
  - Settle: timing jumps and falls in the original at known frame rates.
- **Mounts.** `player` The camera does not turn about the seat with the mount's pitch.
- **Cameras** `player` (game/cameras.h). Tracing these functions would settle each:
  - the user cameras' look-at pitch takes CMath's table arctangent (EQGraphicsDX9 0x100b9490); its rounding is not
    traced (truncated here);
  - the tether camera's start behind the player uses the interpolated table (CMath +0x00 / +0x04; not traced, the
    exact cosine is used here);
  - the tether camera's eye drops to bone 0 while sitting, or for the actor animations 0x21 / 0x24 (+0x10c0); not modelled;
  - the camera sweep's filter (0x476410) for actor types 9 and 1 is not resolved: spawns are left out of the sweep.
- **Placed objects** `player` are triangles of the zone mesh, not separate actors, so actor-only filters do not apply to them.
- **Passable triangles in the mouse pick.** `player`
  - Settled: the DLL's per-actor test (`CActorData::FindIntersectionLineSegment` 0x10046780) does not know what the
    actor is; eqgame's LMouseUp (0x5384d0) maps the actor `GetClickedActor` (0x48b6b0) returned to a ground item
    (`FUN_004dbba0`), a placed item or a switch only afterwards. A ground item's passable triangles therefore meet
    the same test as a door's.
  - Unknown: whether that test takes an actor's static collision mesh (0x100bebb0, no flag test, every pass) or its
    per-part mesh (0x100c66e0, passable triangles skipped in passes 3 and 4 unless bit 2), and which triangles each
    holds, for door and ground item models alike; so too what happens to the passable parts of a model that also has
    solid ones.
  - Now: a door or ground object whose model has no solid triangle is picked by its passable triangles in every
    pass; passable parts of models with solid ones, and every placed real estate object's, are not picked.
  - Settle: tracing which path an S3D or EQG actor model takes (vf4c / vf54 in 0x10046780), or clicking through a
    passable part in the original.
- **Classic door collision hulls.** `player` A mesh's referenced WLD polyhedron aligns with the visible gate after
  adding the mesh centre (checked with Nagafen's gate). Hailstone uses that shape for movement and sight when the door's
  entire render mesh is passable. Native precedence for models with both an authored hull and solid render faces
  needs a controlled comparison. Hailstone uses the existing solid faces in that case.
- **Touching switches.** `player`
  - The hit callback runs for each door hit in the doors' order, not the DLL's quad tree order.
  - A switch moving into a player who stands still does nothing until the player moves (as the original's
    standing-still shortcut skips the sweep; not checked against the original).
- **Teleport zone points.** `server` Zone points that request a teleport by index send 0xcadf and wait for the server's
  0xcadf; untested, as EQEmu never sets them. While waiting the player neither acts nor moves, but the window keeps
  drawing; the original blocks the whole client, with no time limit. Keys, `/keypress` and pad buttons let go during the
  wait still end their movement (presses are dropped), so nothing stays held after it; whether the original delivers the
  queued key messages after its wait is not checked.
- **Sense heading.** `trace`
  - The message reads the true heading, not the compass's; its bands are 64 units wide (225 to 288 is "South", 256
    due south); a negative heading gives an empty direction. Checked: UseSkill @0x45c85f.
  - The compass's own error is ported (`game/compass.h`, unit tests only).
  - That vtable entry 0x65bb80 is AboutToShow (slot +0xdc: the target is picked when the window shows) is inferred
    from other windows' tables.
- **Position history** `trace` (OP_FloatListThing).
  - Taken: at the last good position after a move, before each OP_ClientUpdate, at zone lines, in DoTeleportB and from spells.
  - Not taken: the teleport handlers' samples (OP_Translocate, the rez,
    HandleWorldMessage's reasons 5 and 7), the camera's (`CRender::LocalViewSetup`), the vehicle-relative sample.
  - The send when the local player is created goes nowhere (the samples are only forgotten).
- **Close request on a loading screen.** `player` Waits for the next screen (as the original's queued message would); a second one quits at once.
- **Give window closed by itself.** `player`
  - Seen once live (2026-11-18): a Give window to an NPC closed about 6 s after opening, nothing pressed; the item went back to the cursor.
  - Not the server's: stock EQEmu sends OP_CancelTrade only in answer to the client's cancel and at logout
    (`Client::SendLogoutPackets`), and has no trade timer.
  - The client closes the Give window at the 500 ms check when the NPC is out of reach (docs/mechanics.md,
    "Trades out of reach"), when the NPC dies or leaves, or when the Give window is hidden.
  - Settle: the log says which close it was (`trade with <name>: cancelled, ...`, `trade: the give window was closed`);
    the next occurrence settles it.
- **NPC hand-in warning.** `trace` The Give window asks before handing over an item with a filled,
  visible augment socket. The text is Hailstone's. Check CGiveWnd's warning in RoF2 with a socketed item
  to settle the exact wording and whether hidden sockets also prompt.
- **Trade answers nobody asked for.** `player` (docs/mechanics.md "Trade answers nobody asked for"). Hailstone cancels a
  TradeRequestAck that does not answer its own waiting request, closes an open trade with it, and refuses requests while
  its own waits. A deliberate change from the original, against EQEmu re-pointing the trade.
  - Not checked against the original's code: only the existing notes on Handle_OP_TradeRequestAck @0x4c2070
    (IsOkToTransact, then Activate or the busy reply). Whether it also compares the answer with the window's partner is
    not known.
  - Not seen live; mock-server tests only.
  - Settle: the analysis of 0x4c2070 and CTradeWnd::Activate for a partner change; a live two-client run with a third
    player's answer arriving during a trade.
- **Which zone version the server runs.** `player`
  - RoF2's zone-in packets do not say. With a live asset folder and no `.s3d`, the revamped `.eqg` of bazaar,
    highpasshold or lavastorm loads only when OP_NewZone's safe point stands on its floor (at most 10 units above it;
    game/revamped_zone.h).
  - Measured on PEQ's rows only: the revamp's safe points stand 2.0 to 4.2 units above its floor; the old versions'
    have no floor under them (bazaar, lavastorm) or one 15.9 units down (nektulos).
  - A server whose zone row has another safe point (an unset 0, 0, 0, a point in the air) gets the refusal or, by chance, the revamp.
  - No fallback on the spawns: they arrive after the load has started, so testing them would mean loading twice.
  - The offline viewers keep the refusal.
  - Settle: testing other servers' zone tables.
- **Arena and Nektulos with a live folder.** `player`
  - Now: the safe-point test picks between the two files, as for the zones with no `.s3d`; the `.s3d` loads when it
    fails or before any safe point has come. By name alone (`is_eqg_zone`) the `.s3d` still wins.
  - Yet PEQ runs the revamp there: its only Arena row's safe point stands 4.2 units above the live arena.eqg's floor
    and 51 above arena.s3d's (6 of 6 spawns on the `.eqg`, 1 of 6 on the `.s3d`); Nektulos version 1 (expansion 10
    on) has 400 of 404 spawns on nektulos.eqg and 39 of 404 on nektulos.s3d.
  - Open: whether a RoF2 folder's own arena.s3d and nektulos.s3d are the live folder's.
  - Settle: comparing the files with a RoF2 install.
- **The local player's fly mode** `player` (docs/mechanics.md "fly mode").
  - The original rebuilds its effect cache, recomputing levitation, whenever something clears the cache flag
    (+0x1a4): OP_Buff in every form, `HitBySpell`, `RemoveAffect`, the buff tick for tick-varying effects, possibly
    worn item changes.
  - Hailstone rebuilds on the player's OP_Buff packets, buff placements by `HitBySpell`, changes to the
    slots' spells (including replacements by OP_BuffCreate between steps) and changes to the SPA 57 values.
    A local tick or an item change alone still leaves a server-set mode in place.
  - A slot losing or gaining a levitate spell stands for `RemoveAffect`'s and `HitBySpell`'s SPA 57 cases, though
    OP_Buff's copy (bufffade 3) calls neither.
  - The "no levitation left" test reads the buff cache's SPA 57; `PlayerZoneClient::Levitating` also counts worn items and AAs.
  - At zone-in Hailstone applies the spawn record, then rebuilds. Whether the original's first rebuild comes after its
    own spawn exists (`UpdateLevitationState` does nothing without one) is not traced; it matters only when the record
    disagrees with the buffs (stock EQEmu sends 2 for a levitating player, else 0).
  - Settle: a live session with GM `#set flymode` and buffs, or a trace of the cache flag's writers.

- **Animated zone objects** `player` (docs/formats/wld.md "Placed-object animation", docs/mechanics.md "Animated zone objects").
  - The jungle leaf correction follows the server collision maps. An original-client traversal of the same foliage
    has yet to be recorded. The generic WLD polygon sweep reads the authored solid flags.
  - Phase: each definition's controller starts with the zone's load here; the original's starts when its first actor
    is made, also at the zone's load. The gap between the original's object creation and its first frame was not
    measured, so the phase may differ by that much.
  - Keys: D3DX compresses each animation set (lossiness 0.1) and the original samples the compressed keys; the authored
    keys are sampled here, so a long track (the rings' 121 keys) may move a little differently between keys.
  - Contact without an authored volume: only the player's sweep, floor test and the boats' hull probes meet the
    moving parts. The other spawns' probes, line of sight, picking and the navigation mesh use the static mesh, so
    /nav may plan through a ring.
  - A triangle across two moving nodes is carried whole by its first moving corner's node for collision.
  - Settle: a live session in Ssraeshza Temple with a non-GM player going through the rings, and a recording of the
    original's phase against its clock.

## Navigation (a Hailstone addition, docs/navigation.md)

- **Shift + click on a map: the walk's height.** `player` (the QoL tab, docs/dev-ui.md "QoL tab")
  - Unknown: the map is flat, so a click gives no height; in a zone with floors above one another the spot is ambiguous.
  - Now: the walk's goal is at the player's own height, so the navigator takes the floor nearest it, and arrival
    ignores height (`go_to_point`'s `flat`).
  - Settle: live tries in zones with stacked floors (Qeynos Catacombs, Plane of Knowledge's library); a map layer's
    height range, if one is shown, could choose the floor instead.

- **Find's navigation line and rainbow strands.** `player` Use the static zone collision. Need live acceptance:
  readability, winding stairs, moving platforms (not part of this ground query).
- **The navigation mesh's agent.** `player`
  - Height 6, radius 2, climb 4, slope 55 degrees: chosen, not the original's (it has no navigation). The sweep's own
    radius is itself a stand-in (above).
  - Paths keep wide of walls so the sweep does not catch; a passage the sweep fits through but the mesh does not is left out.
  - Settle: settling the sweep radius would let the agent match it.
- **Navigation links** `player` (docs/navigation.md "Links").
  - The safe drop (20) is ApplyFallDamage's for a character carrying nothing, falling from rest at the default gravity
    in continuous time. Weight shortens it, the zone's gravity can differ, and the physics' own steps were not simulated.
  - The climb of 4 is read from the sweep's lift, not measured per race (a gnome's lift is smaller).
  - The climb out of the water (4 over the surface) is measured with the movement rules over a test pool: every body
    (avatar heights 3 to 7, 8 ms frames) climbed out onto 4, none onto 5. Not checked against the original or live.
  - Ours: link spacing (5 along a ledge, 15 between swims); the steep swim pitch (80 degrees); a swimmer's aim ahead
    along the path (4); the strafe's ledge test (4 to the side, a drop over 5).
  - Jumps up onto ledges and lifts are not linked.
  - Walked offline in Old Sebilis (no monsters, no breath); not yet tried live.
- **Ladders on a walk** `player` (docs/navigation.md "Links: drops, swims and ladders"). A Hailstone addition: the
  original has no navigation.
  - Ours: where a ladder is stood at (1 past the agent's radius), how far past it its top floor is looked for (up to
    6) and how far under its top that floor may lie (6), the link's reach onto the mesh (4), the look pitch while
    climbing (1.2 radians), and when a walk counts as off the ladder (within 2 of the far end's floor).
  - Every side of a ladder is tried, since walking into any side of one climbs it and zones place them both ways
    against their ledges; a link is made where a foot and a top floor are found.
  - Walked offline over the zones' collision with the movement rules, up and down each link, a human-sized and a big
    body: 261 of 372 walks in 15 classic zones arrived. Not walked: Cabilis East's towers (ladders through holes in
    stacked floors) and some of its canal ladders, Ak'Anon (ladders up into a covering floor, onto ramps), Lake Rathe,
    Permafrost and a few in the Guks. A human-sized body climbs ladders out of the water slowly and sometimes not at
    all (Oggok); a bigger one climbs them. A ladder a walk gets stuck on is left out until the mesh is built again.
  - Settle: live walks up and down those ladders; why the small body's climb out of the water stalls.
- **Stacked floors** `player` (docs/navigation.md "Floors over floors"). A corner or the end counts as reached within 8
  in height; a goal's floor is chosen with height weighing four times distance across (our numbers). Floors closer than
  8 apart could still be confused. Not yet tried live.
- **Zone spline rider behavior.** `trace` Registry paths can move remote actors and draw the two diagnostics. The
  local, controlled, and driven spawns stay with their movement controllers. Rider interactions and the per-point
  pitch and roll channels still need in-game coverage.
- **Loose coin pickup.** `trace` Piles appear and disappear on zone messages. The pickup request and cursor-coin
  transfer await a complete send/receive capture. The removal message's recipient field is parsed for that follow-up.
- **A point straight over or under a walk.** `player` (docs/navigation.md "Getting unstuck"). The heading is held
  within a corner's reach across (2), forward for 1 past the point, and a levitating walk holds the move-down key
  from 12 over its path: our numbers. The swim jump out of the water under a ledge still turns about. Not yet tried
  live; which of these a player's reported spinning was is not known (a trace of one, `/afollow debug on`, would say).
- **Doors on a walk.** `player` A walk clicks a closed door it stalls in front of. RoF2's door record has no teleport
  destination (the server decides on the click), so a door that zones the player would be clicked too;
  `/nav option doors off` stops it. Not tried live.
- **Swimming** `player` (docs/navigation.md "Water"). The surface is meshed and the walk steers the look pitch. Our
  numbers: when to head for air (35%), how near a shore to climb out (12), the steepest pitch (63 degrees). Not seen
  live end to end. Levitation is not navigated.
- **/follow's mesh help** `player` (a deliberate change, `nav.follow`). Its 400 leash and 5 s rest after a stuck detour
  are our own numbers. Not yet tried live.
- **Matching `/find` replies.** `player`
  - Unknown: replies to `/find` and the navigation's quiet path request carry nothing to tell which request they answer.
  - Now: each goes to the oldest request waiting; one unanswered for 10 s (a client number) is taken as never answered.
  - Risk: stock EQEmu sends an empty or partial route at once, but a full path from a thread-pool task
    (`Client::SendPath`, `SendPathPacket`). A quiet request for a long path and a shown find that fails just after it
    can swap. A server that stalls longer than 10 s leaves every later reply one off. Not seen live.
  - Would narrow it: not sending a quiet request while a shown find waits (and the reverse), or checking a reply's end
    against the requested spawn.
- **Live coverage.** `player`
  - Seen live on NMS Dev (East Commonlands, 2026-11-01): build and cache, walks to points and a door, /moveto, the
    TLO, the overlay, pause, a key ending the walk, unreachable ground.
  - Not yet seen live: following a moving spawn, a closed door clicked on the way, the server's /find path while the mesh builds.

## Combat, abilities and spells

- **A cast the server never answers.** `player`
  - Unknown: whether RoF2 ever ends a cast, or takes off its pending request (IsItemPending), without the server's
    OP_ManaChange or a zone change. EQEmu answers nothing when a gem holds another spell on the server
    (Handle_OP_CastSpell) or for an InterruptSpell without a spell while it is not casting (`/stopcast` included).
  - Now: Hailstone's `cast_reply_timeout` (on by default) lets the cast go after its cast time and recovery (at least
    1.5 s); off, the client waits for the next zone, with every gem locked
    (`GameConnection::expire_cast_reply`).
  - Settle: the original's cast and pending paths traced past StopSpellCast, or the original client against a stock
    server given a gem that holds another spell there.
- **A melee push while riding.** `player`
  - Unknown: IWasHit (@0x5a07b0) adds a melee hit's force to the rider's own speeds, never the mount's; whether the
    rider's speeds move it while seated was not traced (getting off copies the mount's speeds over them, @0x590510).
  - Now: a mounted player is not pushed (`GameConnection::report_successful_hit`); on foot the push applies.
  - Settle: the rider's per-frame physics while mounted in DoMainLoop, or a mounted player hit with force on a stock
    server under the original client.
- **Directional shadow step around moving actors.** `player`
  - Unknown: exact mode 2 sweep actor selection, boundary rounding and the final position report timing on live RoF2.
  - Now: use Hailstone's zone mesh, switch and vehicle probes, animated obstacles and zone regions. Require a
    floor and send the final position immediately. See [Directional shadow step](mechanics.md#directional-shadow-step).
  - Settle: compare a cast on a moving platform and beside a zone line against the original's position updates.
- **Mixed counter types and unpaired cures.** `player`
  - Unknown: how a single profile total should display across several positive counter types. A success without
    its opening OP_Action also gives no way to identify the cause of a fade from an earlier update.
  - Now: restore single-type totals, keep mixed totals unknown and pair intervening fades with the matching
    success on the player across updates. A success alone uses only same-update fades. A new opening replaces
    the previous one, so nested spells on the player can lose the pairing.
  - Settle: per-effect server data or captures of mixed buffs and nested cures with the remaining counts.
    See [Cure counters](mechanics.md#cure-counters).
- **The combat flag across a zone change.** `player`
  - Now: OP_PlayerProfile's rest timer starts the downtime only (PcClient_ApplyPlayerProfileData @0x57a04a), as the
    original does, and the combat flag (+0x31bc) keeps its last OP_RestState value. A new login starts out of combat.
    Zoning while in combat leaves the crossed swords up until the next OP_RestState, if EQEmu sends none at zone-in.
  - Unknown: no named function but the OP_RestState handler (PcClient_HandleRestState @0x578530) writes +0x31bc; the
    PcClient constructor's memsets and unnamed functions were not checked.
  - Settle: whether the original clears +0x31bc in the constructor or the zone-in path, or a capture of zoning while in
    combat against stock EQEmu.
- **Group assist target after removing the main assist.** `player`
  - Unknown: whether RoF2 keeps the old target for `/assist group` or the NPC assist brackets when EQEmu
    sends `OP_GroupRoles` off followed by `OP_SetGroupTarget` with the previous target ID.
  - Now: Hailstone clears the target on removal or replacement and ignores group targets without an assigned
    main assist. A repeat confirmation of the same assignment keeps the target.
  - Settle: replay the removal and target resend on RoF2, inspect the brackets and capture the next
    `/assist group` request, then repeat with a new main assist.

- **Leadership purchase costs.** `player`
  - Now: RoF2's native progression (constructor `0x55d8e0`, next-cost getter `0x561750`): group Mark NPC costs 3/4/5,
    raid Delegate Main Assist (index 19) costs 6/7/8. Legacy EQEmu `zone/aa.h` charges 1/2/3 at index 0 and 6/6/6 at index 19.
  - The purchase packet carries only the index; the server decides the charge and returned points. No cost-table packet exists.
  - Settle (to match every server's displayed estimate and white/grey training colours): a server-provided cost table,
    or an explicitly selected compatibility policy.

- **Leadership stat display.** `player`
  - Now: follows the native effects: HP regeneration adds 1/2/3 per active group/raid rank; offense adds 7/15/22/30/37.
    Legacy EQEmu applies 4/6/8 and 10/19/28/34/40 server-side instead.
  - The protocol supplies ranks, not a bonus table. Received vitals and server combat stay authoritative.
  - Settle (to match arbitrary server tuning locally): a server-provided effects table.

- **Blood rendering.** `player` Resolves the exact WLD `<code>_BLD_DAG` and the player's `I_BLOODSPRITE` resource.
  Missing authored bones, multi-frame sprites or unsupported materials omit it; new-style actors have no blood
  attachment in the checked native setup. Not established: live appearance, native random-table parity.
- **Hover respawn.** `player` Follows EQEmu's RoF2 packet lifecycle.
  - Unknown: exact native death-camera transitions. Now: the current view stays while dead, with the existing
    unconscious-camera restoration, and death music stops on same-zone recovery.
  - Still to check against a server: live bind, ordinary/Divine resurrection, controller acceptance, and cancelling a
    pre-death isometric click-to-move at same-zone placement.
  - Resurrection answer: ConfirmationDialog_HandleResponse @0x52d540 case 0x67 holds a yes back from OP_RezzAnswer only
    when the offer's corpse name (+0xa0) also matches the local player's name. That name while hovering on EQEmu was
    not checked, so the client compares only the zone dword; a mismatched name would be held back here where the
    original answers at once.
  - Settle: reading the local spawn's name during a live hover with a resurrection offer.
- **Casting animation 0.** `player` A spell whose casting animation (spells_us.txt field 120) is 0, played by Hailstone's added proc cast stage.
  - Now: the option `cast_animation_fallback` (on by default) plays 43 for a beneficial spell and 44 for a detrimental one.
  - The original's EQPlayer::TriggerSpellEffect (@0x593d10) passes the spell's +0x274 to the source's animation as it is, 0 included.
  - Unknown: what action 0 shows on a model, and how many stock spells have it.
  - Settle: landing such a spell (a weapon proc) on the original client and watching its source.
- **Bard instrument songs on classic and Luclin models.** `player`
  - Now: the drum, lute or horn animation plays only when the spawn is not sitting and, for a bard, holds an instrument
    in the primary or secondary hand (PlayerState bit 0x10, item types 23..26).
  - The original sets that bit for the local player from the inventory (0x5923f0) and sends OP_PlayerStateAdd /
    OP_PlayerStateRemove on the transition; the server relays it (EQEmu: `entity_list.QueueClients`). A server that
    drops it leaves other players' songs unanimated, as in the original.
  - Here the local player's bit is set the same way, sent after OP_ClientReady (stock EQEmu ignores those packets before then).
  - A new-style (EQG) model has no such model block (0x58afa0). The original's landing path (0x593d10) still checks
    posture and, for a bard, the instrument modifier before the model routine; not traced for specific landings, so
    "no model block" is not a promise that every landing plays.
- **Spell missiles.** `player`
  - Valid lifetimes, stages, area contacts and special spell 54/859 endings are implemented from checked behaviour.
  - The large-source launch point uses only a real posed role-0/name anchor; without one the packet origin is kept (a
    deliberate safe difference from the native unchecked temporary).
  - Recorded vectors and live server acceptance are missing.
- **Spell particles: what the DLL's particle update reads from the actor and the creator.** `player` Settled by tracing
  those callers and run-time reads in the original client.
  - Axes: the actor's world matrix (vtable +0x2c4) gives a spell emitter's axes, normalised here; whether its rows carry
    the actor's scale was not read. The client applies that scale once, through the root actor's GetScaleFactor (taken
    as the spawn's model scale, +0x31c).
  - Opacity: the actor's GetAlpha (vtable +0x208, its point's +0xac / +0x80 getter) scales the particles' opacity; the
    actor's own alpha is 1 in play. Hailstone's [camera obstruction fading](graphics.md#camera-obstruction-fading)
    is a separate multiplier for models and their attached effects. It leaves spell particles alone.
  - An actor's own emitters (CActor::vf126 @0x1003a950, the DLL's own caller of the creator) take the moddat.ini
    PESFactor of the point's actor.
  - Some equipment files name absent points or emitter definitions outside the installed actor table. The
    client skips these effects. Whether the alternate index applies requires a matching file set and an
    observed selection by the original client. The model viewer reports these separately from items without
    drawable materials. Confirm whether the latter are intentional placeholders before substituting geometry.
  - Floor flag: an entry with the floor flag (.prt +0x5c) is made on the floor below its point (a sweep down, + 0.05)
    with the actor's matrix and no point, so it does not follow the actor. What makes it again as the actor moves was
    not traced, so the client keeps it on its point.
  - A negative emitter radius (spawn +0x1220) keeps authored shapes and counts. Exact particle-count parity for scaled spawn emitters remains unverified.
  - Not drawn: +0x178's orientation angle (a column of the attachment's matrix projected on the screen).
  - The DLL's random tables (filled at run time) are replaced by this client's generator.
  - Alpha test: whether particles pass it (ALPHAREF 1, compare function not set by the particle render state) is
    not known; none is done.
  - The animation-started entries' timing is an approximation (docs/formats/particles.md).
- **Spell, effect and nimbus emitters of a spawn that leaves** `player` (`app/spell_particles.cpp` stop_gone_actors).
  The client stops every emitter (but a missile's) hanging from a spawn that despawned, or whose id came back as another
  spawn, and drops its OP_SpellEffect timer entries, so nothing freezes in place or moves to the new spawn. What the
  original does with a deleted actor's spell emitters and timer entries was not traced; settle by reading
  the actor's teardown and SpellEffectTimers_Update's spawn lookup.
- **CalcTickHPChange's PvP scaling** `player` (75% / 70% of a loss).
  - The original asks that the caster spawn's +0x2cc be set and its type be 0.
  - Now: any player caster counts (as CacheBuffSlotEffects reads it, without +0x2cc). If +0x2cc is set only for the
    local player's spawn, another player's DoT is scaled here and not in the original.
  - Settle: tracing the writes of the spawn's +0x2cc.
- **Endurance upkeep** `player` (1 s, ApplyEnduranceUpkeep @0x448bb0). Tests endurance through the character base's
  untraced virtual +0x70.
  - Now: read as the stored endurance (Cur_Endurance would never be negative, and the discipline could never drop).
  - Settle: naming that vtable slot.
- **Eye control.** `player`
  - Refuses ambiguous partial-name matches, and names that go on with a letter after the player's name. The original
    takes the first partial match in its actor list; this client's unordered spawn map has no such order.
  - A held Eye is kept while its spawn lives, whatever other Eyes appear.
  - Need live acceptance: simultaneous same-prefix Eyes, passive-body mount placement, actor-height changes during remote control.
- **A buff's negative tick count** `player` (a permanent buff).
  - EQEmu sends -1 (duration formula 50), -4 (formula 51, an aura's buff out of the aura's range) and -1000 (its
    `PERMANENT_BUFF_DURATION`, a script's override). EQEmu notes the original's duration function returns -2 when an
    extra argument is set, without saying when.
  - Now: the count is kept signed and every negative one is permanent (`game::buff_is_permanent`).
  - The original's buff tick (ProcessAffects, game/mechanics/ticks.cpp) removes a -1 unless the spell's duration
    formula is 50, and keeps any other negative count without counting it down.
  - Settle (what -2 marks and how the buff window shows each): tracing the original's buff duration function and its callers.
- **Buff caster ids** `player` (DoT stacking, the distance modifier of effect values) are taken from the server's buff
  packets. The original keeps only the ones its own landing prediction wrote.
  - For the same spell in the same slot Hailstone discards conflicting caster fields. With no
    previous name and no matching player spawn, two other casters can be indistinguishable from
    a refresh. NPC display names can also differ from their spawn names. Keep the known field
    until contradictory evidence arrives. A recording of a recast and its packet order with
    the caster out of zone would help settle this.
- **`/pet attack <spawn id>`.** `player`
  - Unknown: whether RoF2's cmd_pet (0x4e2150) takes a spawn id after an attack word; it is only known to take a name.
  - Now: Hailstone's extension: words that are all digits and the id of a spawn in the zone, other than you, are
    that spawn (`game::ParsedPetCommand::target_id`); otherwise they are looked up as a name, as before.
  - Settle: cmd_pet's handling of the words after an attack word, or the same command typed in a RoF2 client.
- **Combat line filters and pets.** `player`
  - Keep bTempPet, and classify the focused pet or a temporary pet whose MasterID matches the local player, as
    ReportSuccessfulHit @0x52efd3 does. Permanent-plus-swarm live acceptance is open.
  - Stock EQEmu's RoF2 encoder writes the temporary-pet byte as zero, and swarm spawns omit petOwnerId, so their owner
    cannot be established from the wire. Names and target-cycling flags are not used to infer ownership. The one
    exception is crowded spell effects (docs/graphics.md), which use the name to keep a temporary pet's effect whole.
  - Settle: a live session on a server supplying both fields.
- **Packets EQEmu may drop.** `player` `/dismount`, buff removal by the client and the toggled pet commands send packets
  EQEmu may drop (a pet command targeting the pet itself is ignored by the server).
- **Hot buttons: small differences.** `player` Ranged attack, the AA window on right click and the key-map text placement differ slightly.
- **Hot buttons: dragging off an inventory slot.** `player`
  - The modern pack also makes an inventory slot's hotbutton when the left button drags off the slot, not only on the
    half-second hold (CInvSlotWnd::HandleLButtonHeld). The hold's length is taken as the right button's 500 ms.
  - The original's left button released off the slot (not held) is taken as the click on the slot pressed.
- **`/spellscribe`.** `trace` Sends opcode 0x51e5 only when the world's OP_LogServer +0x18 is non-zero. EQEmu sends 0
  (and has no handler), so it does nothing there. The two numbers it reads are unused in the original too.
- **`/offlinemode`.** `player`
  - Sends opcode 0x53d3, which EQEmu drops. The position history the original sends first (Send_OP_FloatListThing) is not kept.
  - A link death within 15 s of it exits the client after 3 s, but the screen shown is the disconnect one, not OfflineMode.bmp's.
  - The server's 0x5369 that cancels it is not in EQEmu's table.
- **`/targetgroupbuff`.** `trace` Keeps TargetGroupBuff in the character's options.ini (the original: eqclient.ini
  [Defaults]) and sends it at each zone-in.
- **AllowedToAttack's newbie-zone rule.** `trace` Reads the target's Zone (+0x210).
  - Now: filled for every spawn with the current zone's id and instance (`AttackCheckInput::zone`), as a spawn is only
    known in the player's own zone.
  - Unknown: where the original writes a spawn's +0x210 (the spawn packet or the zone-in). Settle: tracing those writes.

- **Buffs in a zone that suspends them** `player` (OP_NewZone +876, 0xddfc5c): what is still open.
  - The plugin bulk reads of the player's own buffs (`get_buff_data_bulk`, `get_buff_name_data_bulk`) take no zone
    flag; they stay right only because the held buff tick sets `received_ms` every 6 s. Without the game folder's
    BaseData.txt row for the character (the tick then waits) they count a held buff down by the time since it arrived.
  - `get_pet_buff_data_bulk` takes no zone flag either, so it counts a pet's suspendable buff down while the pet
    windows hold it. The method is its author's to change (its comment asks for that).
  - Pet and target buffs are not ticked by the client. When a quest clears the flag mid-zone (EQEmu's
    `set_zone_header("suspendbuffs", 0)` sends OP_NewZone again), earlier ones count down by all the time since they
    came, until the server resends them.
  - Settle (how far they drift): a live session with a pet in a suspendbuffs zone, and one where a script clears the flag.
- **Spell descriptions with a live game folder and no server `eqstr_us.txt`.** `player`
  - The spell and item displays wrap a description in RoF2's eqstr 8507 ("Spell Effect:  %1"). A live `eqstr_us.txt`
    has another sentence under that id ("Your %1 equipment set failed to load due to an error. (%2)"), so Courage's
    description reads "Your Provides your target with ... equipment set failed to load due to an error. ()".
  - The description itself (dbstr type 6, its `#` / `$` / `@` / `%` codes) is filled correctly; the wrapper id is RoF2's.
  - This is docs/layout.md's "Files the server must match": the stock PEQ test server's `client_files`
    (export_client_files) bring `dbstr_us.txt` and `spells_us.txt` but no `eqstr_us.txt`, so the live file is read and
    any reworded id can show such text.
  - Not worked around in the client (it would mean carrying RoF2's string table).
  - Settle: the server's assets bringing RoF2's `eqstr_us.txt`. Open: whether to refuse a live file's reworded ids instead.

## Items, inventory and commerce

- **Pending item completion variants (`0x1E3A`, `0x360F`, `0x69D0`).** `trace`
  - These incoming messages advance a shared pending queue and record a completion marker. A trace pairing each completion with its initiating action is needed to associate it with the correct pending operation.

- **Zone resource and timed reports (`0x3A02`, `0x40CF`).** `trace`
  - The resource report carries a renderer-specific memory mode. The timed status field still needs a verified meaning and source.

- **Client integrity reports and challenges (`0x0BFA`, `0x214A`, `0x259F`, `0x26C0`, `0x2AFF`, `0x475E`, `0x49E2`, `0x56FE`, `0x7D39`).** `server`
  - A server-defined verification contract is needed for measurements from this client's own build and runtime.

- **Instance picker and PvP leaderboard server data.** `server`
  - End-to-end acceptance needs a server that supplies selectable instances and processes their selection, and returns populated leaderboard details.

### Future commerce packet investigation

- **Merchant recovery row removal (`0x1409`).** `server`
  - The packet removes a Recover-tab row by its 64-bit key. A recover-list sender would establish how the client receives the key.
- **Point-merchant data (`0x3926`).** `trace`
  - A complete record is needed to establish the item list representation.
- **Lost-item recovery (`0x6292`).** `server`
  - Capture a successful request and response with the matching Recover-tab row to verify selection, cost and confirmation.
- **Trainer and corpse interaction state (`0x01D7`).** `server`
  - The packet carries an interaction-state record. The server's use of the record is unverified.
- **Coordinate record (`0x4714`).** `trace`
  - The packet carries two strings and position data. A gameplay trigger remains unverified.
- **Parcel coin notification (`0x2DE2`).** `server`
  - Confirming the parcel coin quantity with Send Money hidden sends an empty notification. The server action is unverified.
- **Pending request completion (`0x51EB`).** `trace`
  - Identify the action that adds a request and item operation to the queues this packet advances.
- **Pending item update (`0x7331`).** `trace`
  - Capture the starting item record and a matching reply to establish the identity fields and returned values.
- **Pending wait dialog (`0x7786`).** `trace`
  - Identify the workflow that opens the dialog and when client and server send the notification.
- **Pending action report (`0x57C6`).** `trace`
  - Establish the pending action IDs, reason codes and conditions that trigger the report.
- **Item definition refresh (`0x2C4E`).** `trace`
  - A complete record layout and sample would establish how to apply the counted stream of definitions while preserving instance state.

### Related implementation limits

- **Server-directed item removal (`0x084E`).** `server`
  - Local inventory reconciliation is supported. The server's expectations for an inventory-mutation reply remain unverified.
- **Ground coin pickup (`0x3DB3`).** `player`
  - The pickup reconciles the coin cursor and consumes the known pile ID. Rendering and pickup controls require the corresponding scene support.

- **A tradeskill window whose bag left its slot.** `player`
  - Now: a tradeskill window showing a bag closes once the slot no longer holds that bag (picked up or swapped), as
    the bag's own window does.
  - Unknown: what CTradeskillWnd does when its container is picked up or swapped.
  - Settle: CTradeskillWnd's container checks read in the RoF2 client, or the original seen with a sewing kit
    swapped out of its slot while the window shows it.

- **Click-item recast timers across a zone change and from the server.** `player` (docs/mechanics.md "Item recast
  timers").
  - Now: the profile's zero item timers (EQEmu writes zeros) keep a type timer the server sent this session until the
    zone-in item headers settle it; OP_ItemRecastDelay sets a type only for a matching cast item, with the ignore
    byte, or while leaving the zone, and also rewrites carried items of that type; an unlinked item's own timer
    takes its listed recast at the cast's end, without a recast focus.
  - Unknown: whether the original keeps any timer through a zone change (it copies the profile), how it handles a
    server update for an item it is not casting, and whether a focus shortens an unlinked item's timer client side.
  - Settle: the RoF2 client's zone-in handling of PcBase +0x6a5c and OP_ItemRecastDelay traced with a type the cast
    item lacks; a stock server capture of an unlinked focused clicky.
- **Autosplit set outside this installation.** `player` EQEmu saves the character's state but writes zero into the RoF2
  profile's Autosplit byte (`PlayerProfileData +0x52b0` in the native client). Hailstone shows the last choice saved
  locally. Reporting the server's actual state on a new installation or after a change elsewhere needs the server
  to send that state with a way to distinguish a real off value from the stock zero.
- **A bag's contents past its own BagSlots.** `trace`
  - Now: `game::Inventory::put` and `swap` accept any bag sub-slot below `net::kMaxBagContents` (1000), not only those
    below the bag's BagSlots, so an item the server puts at a sub-slot the bag lacks is kept (and shown nowhere).
  - Unknown: whether the original drops such an item, keeps it, or refuses the packet.
  - Settle: the RoF2 client's item placement for a bag (CharacterBase / ItemContainer's put), or such a packet from a
    test server.
- **Mercenary liaison window** `trace` (docs/mechanics.md "Leaving an NPC interaction").
  - Its range check is the window's observer 0x6eb560 (vftable 0x9f1ef8 slot 1): a liaison id set and the liaison
    missing or beyond 20 units, 3D, hides it.
  - Unknown: what calls the observer, and how often. Now: Hailstone checks every connection update.
  - Settle: tracing the callers of that slot in the mercenary manager's event dispatch.

- **Ctrl bag moves** `player` (game/bag_move.h).
  - ProcessMove's ValidateMove refusals (lore, equip, storage) are not run before OP_MoveMultipleItems goes (the server checks).
  - FindRoom's place trading (0x56f1c0) is left out; no list MoveItem builds was found where it adds room.
- **Looting: partial stacks and Link All.** `player`
  - The quantity asked for a partial stack goes in OP_LootItem's last field, which EQEmu ignores: it loots the whole stack.
  - Link All's chat input, and the item display icon's link, skip the IME check of CEditWnd::AddItemTag and count the
    input's links from its text.
  - Both add the link at the end of what is typed; AddItemTag goes through ReplaceSelection, so the original puts it at
    the caret or over the selection.
  - Settle: tracing where CEditWnd keeps the caret while the input does not have the focus, and putting the link there.
- **Loot All with several replies outstanding** `player` (a NO DROP question answered, or an individual loot sent alongside the queue).
  - Now: Hailstone waits for every reply before closing the window, in any order, and refuses a new Loot All until then.
  - Handle_OP_LootItem frees the list and checks bCloseOnComplete on the reply that exhausts it (@0x6bd414, @0x6bd64d),
    which suggests the original closes at once.
  - Settle: tracing what that close does to a request still in flight, or a live session with two requests outstanding.
- **Looting: questions open when the session ends.** `player`
  - When the loot session ends (OP_LootComplete, unk_CLootWnd_ResetLootSession) with a NO DROP or Loot All question
    open, the client drops the question unanswered and clears the window's popup flag (+0x398), so a later yes cannot
    loot that slot of the next corpse. Hailstone also clears the corpse's quantity slider on close.
  - Unknown: whether the original's ConfirmationDialog or quantity slider outlives the session.
  - Settle: reading what ResetLootSession does to an open dialog 100 / 0x65 and CQuantityWnd.
  - A zone change, and a disconnect, drop every open and waiting question the same way (their side state, such as an
    augment's pending request, taken back as a no would).
- **Shared bank slots** `player` are always usable; the server refuses when the feature is off.
- **The bank as last seen** `player` (`game/bank_snapshot.h`, docs/mechanics.md "The bank as last seen").
  - EQEmu's lazy bank load sends only the filled slots and no end marker.
  - Now: the bank counts as known from its first bank item packet in a zone (the server sends bank and shared bank in
    one pass), or from the bank window opening.
  - A bank emptied elsewhere (a GM command, a quest script, another character's shared bank) still lists its old items
    until the window opens or a bank item comes.
  - Seen live with `Inventory:LazyLoadBank` on (playprobe `--bank-file`). Not tried: a server with the rule off, the
    zone-change path live, the real client's window.
- **The bag keys** `player` (OPEN_INV_BAGS, CLOSE_INV_BAGS, TOGGLE_INV_BAGS; Shift+B toggles by default).
  - OpenAllBags' other test (CharacterBase_IsInvSlotAvailable, or a vtable call on the player) is left out: every general slot counts.
  - Settle: tracing that call in CInvSlotMgr_OpenAllBags @0x6987b0.
- **A purchase's cost** `player` (CMerchantWnd::PurchasePageHandler::RequestGetItem @0x6f5be0: price × quantity).
  - Now: computed in 64 bits, so a cost past 2^31 copper is refused with the can't-afford message.
  - Unknown: whether the original multiplies in 32 bits (wrapping negative, so the request goes out and the server refuses it).
  - Settle: reading the product in RequestGetItem.
- **Item requests** `player` (EverQuestinfo::IsItemPending, which IsOkToTransact reads for trades). The client counts
  its item clicks, casts, memorizing, augments and guild bank requests; loot, merchant, bank, book and combine requests
  are not counted.
- **Bazaar.** `player`
  - The parcel fee uses EQEmu's packed 14-byte delivery update or the 16-byte RoF2 layout, with the original
    estimate until one arrives. A live search and purchase with a known delivery rate would settle which layout
    is sent and whether the displayed fee matches the debit, including a fractional copper result.
  - A failed purchase is recognised by EQEmu's echo (trader id and already-sold 0xffffffff). Not tried live.
  - The trader stall check uses the movement's `pTouchingSwitch` (the floor switch under the player, `game/mechanics/touching_switch.h`).
    When a static floor or decorative mat stops that sweep first, Begin Trader also checks the live stall model's
    solid surface directly under the grounded player's feet. This fallback accepts only the two Trader switch types
    and a surface within 0.125 units below the feet. Bastion's overlapping Bazaar mats measured up to 0.099 units
    above the stall rug in the asset probe. Nearby platforms measured more than a unit higher.
  - The NMS server's `bazaar` porch stalls (open types 153 and 155) lie outside the zone's geometry; only its FRUGS302
    rugs (type 155) inside the hall work. Elsewhere Begin Trader refuses (6743), as the original would.
  - Hide Traders and Hide Buyers hide spawns from drawing, names, mouse picks and the PC / NPC target keys (0x5c58c0's
    IsInvisible test, unit tests only).
- **Mail ignore list.** `trace` Kept and edited only. No reader of it besides its window and loader was found in the
  original (MailMgr +0xa4), and EQEmu's UCS has no mail ignore.
- **Bandolier: action 3 and dragging.** `trace`
  - What the server does with OP_Bandolier action 3 (the right button held on a slot) is not known; EQEmu drops it for its size.
  - CBandolierWnd::WndNotification has no case for dragging a slot, so the slots are not dragged here.
- **Bandolier swap with full bags.** `player`
  - Now: a weapon going back may take a free general slot, or a free slot of a bag that fits it, never the cursor.
    Otherwise the swap is cancelled with 9342 (BandolierSwap prints it for ProcessMove's error 0x11). Cancelling
    cannot desync, since nothing is sent.
  - EQEmu's MoveItemToInventory also takes an empty cursor slot, and finally pushes onto the cursor queue.
  - Unknown: whether the original's auto-placement (the destination -1 entries BandolierSwap adds, resolved in
    MultipleItemMoveManager_CheckDestinations) can choose the cursor.
  - Settle: reading CheckDestinations' destination search, or a swap with full bags and an empty cursor in the original client.
- **Bandolier swap: which bag takes a returned weapon.** `player`
  - Now: EQEmu's test (`CanItemFitInContainer`: size, quivers arrows only, bandolier bags small throwing items only),
    not the original's `CanGoInBag` (`game::bag_fit`, which also refuses placeable and tradeskill bags).
  - Why: the server places the weapon without telling the client, and a different choice leaves the inventories apart
    until the next zone-in. A deliberate difference from the original if CheckDestinations uses CanGoInBag; reading it would say.
  - A swap the server refuses inside `Character:BandolierSwapDelay` (an EQEmu rule, 0 by default) also leaves the
    client's prediction in place, as it would the original's; EQEmu then resends only the occupied slots.
- **The item display's placeable and trophy lines.** `server`
  - The placeable line leaves out the "(of type: ...)" list the original adds from item instance fields EQEmu does not
    send, and the line before it: 0x6a06b0, for a real-estate item (ItemBase_IsOrContainsRealEstateItem), appends
    eqstr 5288 (no estate name) or 5289 (with it) and a number from the item summary's first virtual (not traced).
  - A trophy's benefit lines need the trophy tribute lists, which EQEmu does not send, so they never show.
  - Collectible, No Destroy and the trophy benefit id come from bytes EQEmu's RoF2 struct calls unknown (unknown37,
    unknown30), always 0 / -1 from a stock server.
- **Augment appearance-slot gating by game feature 0x15.** `player`
  - Now: the feature is treated as on for EQEmu accounts. The insert into a type-21 socket works live (2026-10-31).
  - Unknown: what the original reads for that feature on an EQEmu account (and so whether it would refuse with 5485).
- **Ladders.** `player`
  - The client climbs ground objects and the zone's placed objects whose actor tag starts with LADDER (EQObject_Construct's
    type 6; docs/mechanics.md "Ladders").
  - Not traced: the zone ladder's height (its actor's vtable +0x60, taken as the top of the mesh's bounds) and its pick
    mask (taken as the ground objects' 2).
  - The NMS dev server's OBJ_LADDER doors (xorbb door 8, type 58; pillarsalra door 7, type 156) are clicked as switches
    (an OP_ClickDoor, nothing else).
  - Unknown: whether the original gives a door's actor type 6 (Ladder_MountClickedLadder runs on a clicked switch of
    type 6). Settle: EQSwitch's actor setup.
  - Passable ladders (Cabilis's LADDERCB101): no code was found that sets the DLL's triangle bit 2 (a passable triangle
    that still reports its hit, 0x100c5af0), so the original is taken to walk through them without climbing; only a
    few instruction patterns were searched.
  - Now: Hailstone climbs them by its own rule (`[movement] passable_ladders`).
  - Settle: finding a writer of bit 2 to a model's triangle flags (the +0x84 array of CSimpleModelDefinitionBase), or a
    live check in the original client at a Cabilis canal ladder.
- **Tradeskill window.** `player`
  - Not done: the recipe list's header sort (CTradeSkillWnd_SortSearchResults), the component highlights
    (CTradeSkillWnd_RefreshIngredientHighlights), a double click's OP_TradeSkillRecipeInspect, the column widths in the UI ini.
  - OP_RecipeAutoCombine's last 12 bytes (the world container's serial and real estate ids, else 0, -1, -1) are sent as an invalid slot.
  - The packs' green / red component counts are Hailstone's own, not the original's highlights.
- **Tradeskill combine batch** `player` (Hailstone's, docs/mechanics.md). Settled by a live session against EQEmu with a
  multi-result recipe and a nearly full inventory:
  - the result is not known before the first combine, so the room check takes any empty bag place, which may be too
    small (the batch then stops with the result on the cursor);
  - a non-stackable component counts as one (EQEmu's HasItem counts its charges but deletes the whole item per unit);
  - the 400 ms wait for the result after the server's answer is a guess (a later result is put away before the next combine).
- **Marketplace** `server` (net/game_connection_marketplace.cpp; live on Project Triune):
  - **Catalog at zone-in.** Project Triune sends the catalog and its states at zone-in. The client drops them while the
    window is hidden, as the original does (0x1e9f to a hidden window sets +0x318, which 0x77a7 tests); the window's
    Ready brings both again.
    - The states' and categories' receivers (0x6d8030, 0x6d9490) also refuse while +0x318 is set.
    - One session showed an empty window and was not logged. The likeliest cause is the server not answering Ready
      (0x356f) with the states (0x77a7); not confirmed.
  - **State 1 rows.** Shown but cannot be bought.
    - The original re-checks one every 2 s through the local player (vfunc +0x38, 0x57d9d0, read as "owns this lore
      item" from a neighbouring function's name) and sets it to 0 when that fails.
    - Now: left to the server's next state feed.
    - Settle: a capture of a state-1 row and the item it names.
  - **Kind 3 Inspect's answer.** Inspect on a kind 3 entry sends 0x6411 action 8 with the entry's id
    (docs/protocol/rof2-packets.md "Reward selection"). PendingRewardMgr_HandleMessage (0x4656e0) has no case 8, so
    what a server answers, if anything, is not known. Now: sent; a reply with action 8 is refused by the reward decoder
    and logged. Settle: a capture from a server that sells kind 3 entries.
  - **Open work:** what the Results OK click's 0x88e060(1) does (it writes the byte at +0x1da of the control at
    wnd +0x678; that byte's reader is not traced); the tree's starting state of a new branch (only the toggle of "All
    Items" was read).
  - **Shelf on reset.** The original's ResetView and SyncShelfToSelection set the shelf to array[1] ("Player Studio")
    while they highlight "All Items". This client uses "All Items" (a deliberate difference, docs/mechanics.md).
- **Merchant sell price for a unit price outside int32** `trace` (a tiny, negative or NaN rate). `game::sell_value`
  gives 0x80000000, the x86 conversion's result. Settle: a capture with an odd merchant rate.

## Reward selection

- **Inspection reply identity.** `server`
  - Item inspection replies identify only the item id, so they cannot prove which of two otherwise identical generations produced them.
  - Now: the host avoids reusing an undrained id and ignores retired replies, with a 256-id bound per lane.
  - Settle (the remaining read-only ambiguity): a wire nonce.
  - Claim terminal replies echo pending/set/option ids but lack a collection nonce; local tab tokens stop an old reply
    deleting a newer tab.
  - The 10-second wait is Hailstone policy, not verified native timer parity.
- **Preview Reward and live acceptance.** `server`
  - Active-task and offered-task Preview Reward controls are wired. The offer notification was confirmed by static
    RoF2 tracing, not a live native click.
  - The Monster tab stays unavailable; trace its applicability before enabling it.
  - Live use reported generally working (2026-11-12). Still needed: a recorded acceptance pass for offered-task
    previews, claims, delivery and item inspection.

## Achievements

- **Traced in the original's receive dispatch (0x4c3250).** `server`
  - 0x618f (case 0x4d363a, handler 0x403b90) steps over its leading u32 unread, then reads the dense flag, count and
    states as decoded here.
  - 0x2b42 (case 0x4d3690, handler 0x403020) stores each 20-byte record by achievement, component, requirement id and
    type. A component shows the sum of its records over every requirement id and type (0x7c53b0).
  - It finds the component by id in buckets 0, 1 and 2, so the type never picks a bucket. A record whose component is
    in none of them, or whose achievement is unknown, is stored and shows nothing; Hailstone skips it and keeps the
    packet's other records.
  - RoF2 keeps those records on the player (+0x2d4c, beside a second table filled from the player profile) across a
    definitions reload, and recomputes counts from them (0x403200). Hailstone clears them with a new catalog and waits
    for the next progress packet, which EQEmu#5119 sends after definitions and primary.
  - 0x28e0 (case 0x4c6d30, handler 0x402cd0) reads a C string of at most 64 bytes, the achievement id, the state with
    counts and a u8, and hands them to the achievement window (0x611730). The u8 is settled (docs/protocol/rof2-packets.md
    "Achievement comparisons and links").
- **Category badges.** `server` Resolved from their received XML animation names and installed atlas rectangles. This
  covers category art only; the earned-toast/individual-achievement icon selection below is a separate question.
- **Live acceptance.** `server`
  - Live use reported generally working (2026-11-12); not a recorded acceptance pass for every flow.
  - Remaining checks: full initialization and refresh, hidden/class-specific indices, self/nearby/guild completion
    messages, link/share, comparison, zoning, reward delivery.
  - The host never runs criteria or grants locally.
- **Reply identity.** `server`
  - Comparison replies have no target id or catalog generation; link replies have no request nonce. No RoF2 reply
    carries one (0x059d's handler 0x4040e0 and 0x28e0's 0x402cd0 read none), so a wire nonce cannot settle this.
  - Now: local catalog epochs, spawn incarnations, one outstanding request and retired tombstones prevent reattributing
    a late reply. The 10-second timeout is host policy.
  - Settle: a recorded original/server exchange showing how the original treats a late or duplicate reply.
- **Completion toast.** `server`
  - Self completion uses Hailstone's overlay, with 500 ms fades and a 3-second hold.
  - Need a native comparison: exact toast layout/timing, the achievement icon resource mapping, and whether native
    sound is suppressed by the achievement chat filter.
  - Current policy filters chat and the self overlay; valid earned sound/events stay independent.
  - Catalog icon ids and names are kept; no proprietary art is bundled.
  - Legacy EQType achievement gauges are not implemented.

## Guilds

- **`#guild create` permissions.** `player`
  - EQEmu's GM command does not send the new leader the rank permissions (Client::SendGuildRanks runs at zone-in and after a change).
  - Until the leader zones, the client refuses `/guildinvite`, `/guildpromote` and the window's buttons ("You don't
    have the proper access rights."). The original's LocalPC_HasGuildPermission lets a GM through only with the GM
    flag on, so it would refuse the same way.
- **Promotion line.** `player` "%1 is now the rank of %2." (7656) for another member's promotion or demotion was not
  seen live. EQEmu sends that member's SpawnAppearance 23 to the member alone (a join's goes to the zone and prints it).
- **Guild bank.** `player`
  - Tried by one member only. Not seen: another member's view of Banker Only and Single Member items; withdrawals
    refused by permission.
  - After a deposit the selection follows EQEmu's failed flag, which sits where RoF2 reads the slot (deposit slot 0,
    or 1 after a refusal).
- **`/guildwar` and `/guildpeace`.** `server` Offers, confirmation replies and refusal or failure messages have packet
  tests. A server that implements diplomacy is needed to verify accepted offers and any subsequent war list or status updates.
- **Guild banners.** `server`
  - Packet routes, profile fields and actor appearance were recovered from RoF2; reserved fields are documented in the
    protocol notes.
  - A banner-capable server is needed to verify: modification-item consumption, portal travel, upgrade benefits, the
    order of kit and status replies.
  - The in-world cloth uses Hailstone lighting and its two received texture layers.
  - UpdateBannerPage checks bit `0x1000` of PcBase's virtual +0x5c (`0x681b6e`). The client takes it as the profile's
    expansion mask and gates Change, Plant and Remove on it (The Buried Sea in EQEmu's list). The getter behind +0x5c was not traced.
  - While the design editor is open, the original asks for the kit list and status again after every mode 2 status
    reply (`0x685670`); a server answering each status request with mode 2 repeats that until the editor closes. The
    client does the same; a banner server's traffic would show whether it does.
- **Guild window, Tribute page.** `player`
  - The opt-out request's command and master (stack bytes the original leaves unset) are sent as 0.
  - EQEmu echoes the command, so after an opt-out the member's states show yellow (flag 0) until the next roster; the
    original's (unknown) bytes probably show white. Seen live: every opt change came back with command 0.
  - The TributePool label (EQType 122) is the guild's favour, as the benefit window's.
- **Raids: join lines at zone-in.** `player`
  - Zoning in, EQEmu sends one OP_RaidUpdate add (action 0) per member. The client prints "%1 joined the raid."
    (5059) for each after the first, as CRaid::AddRaidMember is read to do for a member new to the list (seen live as
    17 lines for a raid of 18).
  - Unknown: whether the original prints them at zone-in too (a flag that marks the initial list, or EQEmu's packets
    differing from live's).
  - Settle: a capture from the original client zoning into a raid on EQEmu.

## Characters and models

- **First encounters and appearance churn in a live crowd.** `player` The renderer prioritizes the player, target and
  visible in-range models and drops unused looks from both caches. Measure time to first pose for a newly selected
  target, frame times, direct and worker model times, and settled memory across
  repeated visits. Check how much time first uploads still spend on default textures and the shared library lock.
- **The race change result's starting city.** `server` Handle_RaceChangeResult @0x4ba750 stores the reply's +8 at
  the character's +0x295c; the client decodes it but keeps it nowhere. Settle: what reads +0x295c in the original.
- **A material name in both the Luclin and the classic archives.** `trace` (docs/formats/characters.md "Tints").
  - Now: a Luclin body variant resolves to its Luclin definition, and only on a miss to a classic one of the same
    name (`CharacterTables::other_materials`).
  - Unknown: which definition the graphics DLL's single by-name table keeps when both exist (load order may decide).
  - Settle: the DLL's resource insert for a duplicate name, or a model whose Luclin and classic definitions differ.
- **Held-model tint index.** `trace` `PlayerClient::SetHeldModel`'s OP_WearChange carries `ItemBase_GetPaletteTintIndex`
  (item definition +0x570) of the primary (slot 7) or secondary (slot 8) item. Which serialised item field fills
  +0x570 is not traced, so Hailstone sends 0 (stock EQEmu also sends 0 for the spawn's tint indexes). Tracing the
  item unserialiser's write to +0x570 would settle it.

- **DoItemSlot's animation 9.** `player` `PlayerClient::DoItemSlot` @0x593680 sets no held model after a move through
  the primary or secondary slot while the local player's `Animation` (+0x10c0) is 9. Which animation 9 is (a sequence
  code, or a state the field also holds) is not traced, so Hailstone always sets both hands
  (`net::GameConnection::do_item_slot`). Tracing what writes 9 to +0x10c0 would settle it.

- **ActorTagInfo.txt beyond the shield flag** `player` (docs/formats/characters.md "ActorTagInfo.txt").
  - Unknown: what fields 3 to 10 and kind 2 mean. Their layout is known (the loader @0x7f4130 keeps field 3 as an
    integer, fields 5 to 7 when field 4 is non-zero, fields 8 to 10 when all are above 0); their use is not traced.
  - Now: only kind 1 is a shield; the other fields are not read.
  - Settle: trace the users of the record's +8, +0xc and +0x10 in the original.
- **How a current live client finds its shields** `player` (docs/formats/characters.md "ActorTagInfo.txt").
  - Unknown: a current live install's file has 9 values a line and lacks the kind field (its field 2 is the 10-value
    layout's field 3), so the live client must decide shields some other way.
  - Now: a 9-value line is skipped, so with such a file the original's fixed list decides, as with no file.
  - Settle: find the live client's shield check, or a 9-value file with a column that matches the 10-value kinds.
- **Whether a RoF2 install ships ActorTagInfo.txt** `trace` (docs/formats/characters.md "ActorTagInfo.txt").
  - Unknown: the only copies at hand come from later live clients' folders.
  - Now: the file is read when present; without it the original's fixed list applies (`game::is_stock_shield_model`),
    which is what the original does either way.
  - Settle: look in a genuine RoF2 install's `Resources` folder.
- **Held-item effects.** `player` Keep WLD cloud nodes, bitmap sequences and EQG surface maps.
  - The WLD creator's manager density configuration (`+0xa8`, separate from EDD actor density) is untraced; the native
    default 1 and descriptor opacity are verified and used.
  - Unresolved: small-node suppression below about 0.05; WLD material brightness/scaled-ambient formulas.
  - Authored default cloud-node tracks animate with the checked `ObjectAnimation` sampler; their clock starts per
    instance here, and the native controller's sharing and start phase are not traced.
  - The `.prt` animation-trigger timing also applies to held items (including cleric-shield animation 54); static-item
    trigger semantics need a native trace.
  - Need acceptance: live equipment changes, zoning, controller views, full visual parity.
- **IsInvisible for remote actors.** `player`
  - The shared rule uses the server's HP percentage for remote actors, as exact signed HP is unavailable.
  - The native visibility producer also consults internal actor proxies, activity timing and more hide flags that are
    not mapped. No speculative flags or partial-alpha fade are introduced.
  - Settle: a native frame-state capture.
- **Other players' carried lights** `player` (modern lighting only).
  - Come from their spawn record's light and SpawnAppearance type 5.
  - Stock EQEmu fills a client's light only when it builds the spawn packet, and never sends type 5 for a client, so
    another player who equips or puts away a torch keeps the light they zoned in with.
  - OP_WearChange (slots 7 and 8) is not used, since the item's light value is not in that packet.
  - Unknown: whether the original derives a remote player's light from anything else.
  - Settle: reading where the original writes a PlayerClient's light (the spawn record's field and Handle_OP_SpawnAppearance 5).
- **`UseLuclinElementals` off.** `player`
  - The original's "Global NPC Models" load (@0x492780) skips Global5_chr2, Global5_chr and frog_mount_chr;
    `global_character_archives` skips its implicit `global5_chr`.
  - Unknown: whether an entry naming one of them in the player's `GlobalLoad.txt` (CDisplay::InitWorld's loop
    @0x492000) is skipped too. Now: Hailstone still loads it.
  - Settle: tracing InitWorld's GlobalLoad loop for a check of the option.
- **Drakkin illusions.** `player`
  - Follow the decoded stock EQEmu RoF2 feature offsets; an inspected native form-change path reads a wider record.
  - Unverified: the conversion boundary and invalid-heritage normalization.
  - Settle: a packet capture at the native handler boundary.
- **The own model's ornaments after a gear change** `player` (`game::worn_look`). Follow PcClient_RefreshWornSlotVisual @0x4919b0.
  - Not traced: whether the original redraws its own model at zone-in from the spawn record or from its inventory.
  - The original's material override from ItemBase+0xf0 is not used: stock EQEmu always sends -1 there.
- **Armour colours under an illusion of a race without per-slot armour.** `player`
  - The RoF2 client draws a player under a skeleton illusion in dyed armour with undyed bones (seen by the user), so
    `game::drawn_appearance` drops slots 0-6's tints for every race outside `is_pc_model_race`.
  - The original's code path does not show where: DressSpawn and OP_WearChange pass the tint to RefreshEquipSlot, and
    SwapBodyMaterial has no race rule.
  - Unknown: whether the original drops only the tint or also the armour texture variant (SKE's chest has red, blue and
    grey bones as variants 01..04, which Hailstone still swaps in); whether it holds for every non-player race.
  - Settle: tracing SwapBodyMaterial's ReplaceMaterial calls (`ActorClient_SwapBodyMaterial.jsonl`) for an illusioned player.
- **Luclin faces.** `player`
  - A beard tint on a one-texture face material (female dwarf face variants 2 and 3 have no beard layer) colours the
    whole face here; how the original draws one-texture Luclin materials is not known.
  - The eye palette entries (ActorClient +0x140 / +0x144) of a model without L_EYE / R_EYE materials stay unset (-1);
    the constructor's value is not known.
- **Boneless Hero's Forge pieces.** `player`
  - Keep the initial rigid transform (bone world multiplied by the adjustment).
  - The old bracer UV symptom matches a flip the current parser avoids; current glove/bracer visuals still need native comparison.
  - Later changes to a child's own matrix are not traced. No extra inverse bind is invented for geometry without a skeleton.
- **Modern Hero's Forge.** `player`
  - Uses an armour-specific alias resolver and native normal/environment maps in modern lighting.
  - Need original-client comparison: fits across every race/gender, animation, preview and illusion/equipment transition.
  - Some matching Forge shoulders and bracers intersect in the supplied meshes or in bent-arm poses. Compare visible
    seams against the original client before changing the shared bone fitting or adding more set-specific corrections.
  - Unverified: EQGL v1/v2 scalar tails, and parameters supplied only by native shader defaults.
  - Layer overrides require matching properties in the base mesh.
  - A layer row whose base mesh is missing (a mixed install) is not followed: the piece keeps its direct model, plainly
    lit. What the live client shows then is not traced.
- **Incomplete layer catalogs.** `player`
  - Some installed layer catalogs are incomplete: a black robe mapping can request `GENERIC_CLOTH_ROBE_BLACK` while the
    available modern layer is `GENERIC_ROBE_BLACK`.
  - Now: the client keeps its direct legacy appearance when the mapped base exists but the layer is unavailable and
    their bone/piece/vertex/triangle counts agree.
  - A conservative Hailstone compatibility policy, not native armour classification; it infers no replacement layer
    name and does not modify the game files. Correct the source data to get the modern appearance for such a mapping.
- **Held MPL materials** `player` (docs/graphics.md).
  - Now: the coverage texture modulates the diffuse as `saturate(2 * diffuse * coverage)`, at `e_fCoverageScale0` times the UV.
  - The formula is this client's: the original's MPL shader was not read.
  - Settle: reading that shader, or comparing an MPL item (IT11707) beside the original.
- **Resource level** `player` of Luclin model archives and of some global archives is a best guess.
- **Long character tracks at half their frame time** `player` (docs/formats/characters.md, `assets::long_track_archives`).
  - The archives that halve were read from `CDisplay::InitWorld`'s load requests.
  - Unknown: whether GlobalLoad_chr.txt's S3D fallbacks (ChrTxt_Load) set the byte. Now: taken as not halving, as the
    zone `_chr` loads do.
  - The original halves each track by its own key count. A clip here has one frame time, so a track of 15 keys or fewer
    in a halved clip plays at the halved time too (none seen in a stock Luclin clip).
  - Settle: reading ChrTxt_Load's request, or comparing a Luclin swing's length with the original's.
- **Borrowed (donor) tracks.** `player`
  - A donor's tracks lend only when their WLD defines the donor with mostly the model's bones
    (`src/assets/character.cpp`); otherwise the model has no such clip and plays 0x4b1210's replacement. So a Luclin
    human has no C10, C11 or T07..T09 (global_chr's classic ELF has them, the Luclin ELF has not).
  - Unknown: how the original's ActorAnimation finds a borrowed track by name across the loaded WLDs, and whether it
    would lend the classic ELF's few shared bones. The "most bones" threshold is this client's.
  - Settle: tracing that lookup, or watching a Luclin human throw in the original.
- **A Luclin model whose donor's Luclin model is off.** `trace` (docs/research/animation-packs.md).
  - Now: only the Luclin archives eqclient.ini turns on load. With `UseLuclinDarkElfMale=TRUE` and
    `UseLuclinWoodElfMale=FALSE`, the Luclin dark elf male finds no clips from its donor (the Luclin ELM): 28
    one-frame clips, and a T-pose (seen 2026-12-07 with a Project Lazarus eqclient.ini). DAF, HIF and HAF the same.
  - Unknown: whether `ConfigureLuclinModels` loads a donor's `global<code>_chr` anyway, or the original shows the same
    T-pose.
  - Settle: `ConfigureLuclinModels` traced, or the original seen with that eqclient.ini.
- **Race 127's IVM** `player` (the enchanter pet, docs/formats/characters.md).
  - Now: a world click takes it through the spawn-size sphere a spawn without a model gets. In the nameplate depth test
    only its posed held items hide a plate.
  - Unknown: in the original its fully masked body mesh (0x2c) exists. The client reads 0x2c meshes but drops a body
    like this one, which can draw nothing, to keep that behaviour. Whether the original's click and line tests meet
    that mesh's triangles, a sphere, or only the held items was not traced.
  - Settle: tracing the original's actor pick for a hierarchical actor whose only material is masked, or clicking just
    beside an animation pet's weapon in the original client.
- **NPC head textures** `player` follow a simplified rule (texture-type variant, else head-type variant, else base).
- **Animation: classic base requests** `player` (bone groups, `docs/mechanics.md`).
  - Classic base requests (0x4afe60's, key 0 or 1) are not run through 0x4b0900 and the upper body's cycle test (slots
    0x1c / 0x24) as the original does.
  - Whether that delays a walk / stand change was not traced. A run does not cut an interruptible action such as a social here.
- **Animation fields not traced** `player` (`docs/mechanics.md` "Animations"). 0x4afe60 and 0x58af10 read more than
  Hailstone fills. Not passed to the classic choice:
  - the mount fields beyond GetMount's motion;
  - the spell book's slot 0x94 (the local player's open book; left 0);
  - +0x1198 (1: the ship / zone 84 branch; left 0);
  - the jump and fall fields (+0x10 the jump strength, left at 1.35; +0x163; +0x180).
  - Settle: tracing those fields' readers.
- **Crouched stop** `player` (`docs/mechanics.md` "Animations"). 0x4afe60 plays the crouch (L08 at 10000, held) for a
  crouched spawn when the display time equals +0x360, but where the original writes +0x360 as a spawn stops is not
  traced (moving clears it to 0 here). Hailstone counts a crouched classic spawn that is still, not turning, while its
  duck walk (L06) plays as "still since now", so the crouch plays once and the legs stop (game::choose_spawn_animation).
  - Settle: tracing the writes of +0x360 (the still-since time) in the movement update.
- **A piercing attack names the weapon** `player` (Hailstone's animation packs, docs/research/animation-packs.md "Weapon
  kinds"). The server never sends another player's item types, so a pack's `weapon=` rules learn a spawn's primary
  from its attacks: C02 is taken as a one-handed piercer, since the original's attack table (mech::attack_animation)
  gives C02 to the skills without an animation of their own, the piercers' among them. Which other skills reach C02
  on a stock server is not checked; a weapon of theirs would read as 1HP until its model changes.
  - Settle: listing the skills that fall to C02 (EQEmu's attack animation per skill) and checking them against
    1HP.
- **Eye height** `player` of new-style models uses the classic rule.
- **Height fix-up.** `player` The Half Elf, Troll, Ogre, Iksar and Froglok height fix-up is applied once per spawn when the model has a tunic point.
- **Forged numbers in asset text** `trace` (zone-line region tags, `_environmentemitters.txt`, weather.ini cloud counts).
  - Past an integer field's range they are clamped to it (`core/saturate.h`). The original converts with atoi / float
    casts whose overflow is undefined, so what it does is not known.
  - An ATP tag's zone point is clamped to 214748364 before it is multiplied by 10.
- **PFS archive limits.** `trace`
  - A member may declare at most 256 MiB (the largest stock one, theater.eqg's, is about 37 MB), and the name table
    16 MiB. Limits of ours; what the original does past them is not known.
  - A name the name table lists twice is one member (no stock archive does it).
- **Duplicate `.ter`.** `trace` A ZON that lists a `.ter` twice loads it once (no stock zone does it; what the original does is not known).
- **weather.ini clouds.** `trace` At most 256 patches per cloud (`kMaxCloudPatches`, a limit of ours; stock files ask
  for at most 80). The original's limit is not known.
- **JPEG UI art.** `trace` At most 16384 a side and 8192 x 8192 texels, as PNG and DDS (a limit of ours).
- **EQG model poses.** `trace` One model's clips together get at most 8M resampled bone poses (`kMaxModelPoses`, a limit
  of ours; the most a stock model has is about 400,000). A clip past it is left out.
- **A corpse's end pose after a clip change.** `player`
  - A corpse (or a spawn in stand state 115) that already lies keeps its death clip's end pose when the clip changes for
    a held variant (an item put in or taken from its hands), or when it was hidden on purpose (first person, a
    market-hidden spawn) and is drawn again.
  - The original rebuilds the actor, posing the end at once, on a new spawn and on OP_Illusion
    (BuildActorForSpawn @0x48f4b0, docs/mechanics.md).
  - Unknown: whether PlayerClient_UpdateHoldingAnimation or a hidden actor's return restarts D05.
  - Settle: reading those two paths for a call to the animation object's slot 3 with 0x10.
- **Borrowed tracks for a bone named with another model's code** `player` (South Karana's HLF: `HUFBI_L_TRACK`,
  `HUFL_POINT_TRACK`, `HLMHEAD_POINT_TRACK`).
  - Now: Hailstone replaces the bone name's first letters by position, as many as the model's code has, so HLF's left
    arm takes ELF's `<clip>ELFBI_L_TRACK` and hangs as the right one does (docs/formats/characters.md). Her own
    clips take such a bone's track only from her own WLD: with the Luclin models on, the Luclin human female's
    `<clip>HUFL_POINT_TRACK` gave her one-frame P08, P04 and A and B takes of that bone alone, and she idled in a
    T-pose.
  - Unknown: whether the original builds the borrowed name by position or by the model's code (which would leave that
    arm at its rest angle there too).
  - Settle: InitAnimationTracks @0x407800's track-name build, or watching a Halas citizen female idle in South Karana
    on the original client.

## World rendering

- **EQG zone MPL coverage.** `player` The client uses the actor RGB blend and scaled base UVs for ordinary
  zone materials. Compare a fixed Crescent Reach prop and terrain patch with reference images to settle
  whether any material class uses a different UV set or blend.

- **Device resets during scene loading.** `player` An interrupted build retains the zone and retries with a
  replacement device. CPU tests cover the renderer guards and repeated-loss policy.
  - Open: verify the same character resumes in the requested zone after a driver reset during upload or descriptor
    creation, including a second loss during recovery, under validation on dedicated test hardware.
- **Radeon MSAA qualification.** `player`
  - Recorded Windows Plane of Knowledge checks: RX 9070 XT at 1/2/4 samples, AO off, the depth pre-pass and classic
    lighting; RTX 3070 and integrated AMD at 4x; RX 9070 XT's single-sample Temporal/FSR 3.1 paths with and without
    frame generation. Live checks only on RX 9070 XT in Plane of Knowledge (an AO/4x MSAA A/B confirmed the global
    dependency clears grass flicker).
  - Unverified: generated-tree LOD transitions, other GPUs' live sessions, Linux/macOS GPU rendering. The
    driver-internal cause of the grass artifact is not established.
  - Actors and placed objects moved to the same shader sample mask (no fixed-function alpha-to-coverage) without a
    failure seen on them: their shaders discard with that state on, close to the zone's failing combination. Not yet
    checked on an RX 9070 XT: cut-out characters (Iksar skeletons, Chroma) and objects (fences, plants) at 2x and 4x.
  - The AO memory barrier in `VkContext::begin_overlay` repeats `resolve_scene`'s depth image barrier
    (`frame_sync.h`), so by the spec it does nothing. The same change stopped zero-height lawn blades sending NaN
    (`shaders/lawn.vert`), the more likely cure. The client keeps the barrier.
  - Settle: re-test the RX 9070 XT grass AO flicker (AO on, 4x MSAA) with the NaN fix alone and the barrier removed. If
    it stays clear, remove the barrier; if it returns, keep it and record the driver version.
- **Sky zones** `player` (docs/graphics.md, Sky zones).
  - The zones that float in the sky are listed by name (`render::horizon_open_below`: airplane, poair), since neither
    their sky value nor their shape says so. Others may belong (Bastion of Thunder, `bothunder`, other planes not checked).
  - The client gives such a zone sky under it; the original draws its painted dome over the zone's fog colour.
  - Settle: visiting each candidate and seeing whether the sky shows under its ground.
- **Sky.** `player` The classic sky layers are drawn, not a procedural sky. Approximations: cloud patch geometry, cloud
  colour sets, sun and moon colours, the bounce light. Sun and moon follow a simple full turn per day (the classic
  layers); the modern sky turns about a tilted pole of its own (docs/graphics.md, Sky).
- **Fog.** `player`
  - Not applied: the area fog distance blend.
  - The weather's fog band and the lightning frame are the classic lighting's only (docs/graphics.md, Weather). The
    weather band and the bRainScreen override are not yet seen live against a server's rain.
  - The area fog needs `weather.ini [AreaFogSettings]`, which neither the RoF2 nor the live install has, so it shows nowhere.
  - The modern lighting has its own: the haze eased between places, a storm fog band and the lightning in the haze
    (docs/graphics.md, Modern lighting).
- **Lighting.** `player`
  - Multi-pass point lights are summed per vertex.
  - Approximations: the player's light level; the lighting of EQG materials, doors and characters; placed objects without colours.
  - In the classic lighting characters take the region shaders' scene light, with the zone's baked light where the
    player stands as their vertex colour, never below 0.25 (docs/graphics.md).
  - Read: the skinned-model vertex shaders (`SkinMeshOld`, `SkinMeshLuclin`) compute `lit` as an ambient constant plus
    up to three point lights with a distance falloff and a two-sided directional light, clamped to 0..1; they take no
    vertex colour. Unknown: whether the ambient includes baked light and what `CRender` binds to
    those constants (the ambient's value indoors and out). Settle: tracing the constant uploads in EQGraphicsDX9.
  - Forgotten Halls' missing TER sidecar lighting is corrected separately.
  - Need controlled visual comparison: the modern indoor baked-light balance and additive crystal's HDR intensity,
    matching the reference player's carried light and vision.
- **EQG surfaces.** `player`
  - The RegionLava2 and RegionLavaH formulas are not settled (the modern lighting draws both as its own lava).
  - The sidecar's second line is taken as ms a frame, and its count wins over a longer list (chambers'
    ra_blood01_n_001.txt says 9 and lists 10).
  - Approximations: alpha-test references of water effects; normal/environment/glow map use in the classic look
    (including the packed `CBGG1`/`CBSG1` glow the classic lighting adds at intensity 1); the heightmap lighting colour.
  - A heightmap tile without ecosystem layers takes its nearest painted neighbour's base ecosystem (the original draws none).
- **Buried zone lines** `player` (toxxulia, mistythicket, oldbloodfield).
  - Their zone line boxes lie 200 to 600 below the ground, read as the original reads them (docs/mechanics.md,
    "Heightmap zones' ATP boxes"), so the original never crosses them. These files are newer than RoF2; how later
    clients place the boxes is not known.
  - Now: the client's own fallback (docs/mechanics.md, "Buried zone lines": a box with ground well over it and no floor
    at its depth fires from the ground over its footprint). Not the original's behaviour.
  - Server side: EQEmu's virtual zone points (`is_virtual`, not set on the test server) would make the lines usable.
- **EQG packed surface maps.** `player`
  - The player's `SkinMeshCBSG1` and `SkinMeshCBSGE1` shaders confirm RG normals with fixed tangent Z 0.9, B added to
    ambient illumination and A replacing material gloss. `CB1`/`CBS1` use full RGB normals.
  - Static-model effect selection for the `CBGG1` alias is untraced; it keeps the shared-class interpretation.
  - Modern HDR gain 2.5 and the weather treatment are Hailstone rendering choices.
- **Dranik's Catacombs A banners.** `player`
  - Unknown: the appearance and vertex lighting of the 21 placements with mismatched model names.
  - Now: after an exact miss, the two declarations use the corresponding passable underscore models in that archive.
    The stock folder has no matching placement lighting files, so the meshes keep their own colors.
  - Settle: compare the orientation, lighting and placement against a confirmed reference in the zone.
- **EQG winding.** `player` EQG triangles are treated as counter-clockwise front faces (found by testing).
- **WLD.** `player`
  - Placements with Z = -32768 are loaded as stored.
  - The placement tilt sign is negated (as EQEmu's azone does).
  - Bitmap names in both a zone archive and its object archive are read from each WLD's own archive.
  - User-defined render methods 0x8000001b–1d and 0x8000002a and up are not in the DLL's legacy table
    (CRender::InitLegacyRenderMethodTable @0x1009aa40 stores 0x00–0x29, skipping 0x1b–0x1d). What ResolveTransparency
    reads for them is not known.
  - Now: drawn opaque, except the untextured 0x8000004b and 0x80000053, which stay invisible. Only 0x80000031,
    gequip's PIPE-MOUTH, ships.
  - Settle: reading what lies at CRender +0x238c past the table, or the original drawing that pipe.
- **Flora and detail textures.** `player`
  - Partial: detail textures, radial flora exclusion areas, the flora's exact density rules.
  - The flora's bounds against damaged `.eco` files are Hailstone's: `*ITERATIONS` at most 10,000, `*DENSITY` at most
    100,000, 65,536 plants per tile and ecosystem (the game's files reach 500 and 2,800). How the original takes larger
    values is not traced.
- **WLD 0x2C meshes** `trace` (docs/formats/wld.md "0x2C mesh").
  - Now: the layout comes from libeq and the five shipped fragments. The centre's place is settled by the Fiery
    Avenger's blade matching IT2's and the ghost ship's symmetry. Read past, not used: the 12 bytes before the centre,
    the u16 after the mesh-op count, the polygons' flags word (0x4b in all five) and their four other u16, the mesh
    ops, the 0x200 block and the vertex material groups.
  - Unknown: the original's 0x2C loader in EQGraphicsDX9.dll was not found. If 0x4b meant something to it (a 0x2C on
    zone geometry, two-sided drawing), the client would not know: none of the five is zone geometry, and they draw
    with their materials' own culling.
  - Settle: finding the loader's fragment-type dispatch in EQGraphicsDX9.dll.
- **Top-down WLD palette map.** `trace` A WLD palette map (detail textures) stored top-down (negative BMP height; none
  ships) is flipped so v = 0 stays the picture's bottom row. Whether 0x10019780 reads such a file in storage order is
  not traced.
- **Mip filtering.** `player`
  - Now: Hailstone builds a mip chain in linear light for a world texture that ships without one
    (`assets::build_color_mips` on the CPU, or the GPU's blit on an sRGB view for an opaque power-of-two image, with
    the same result; docs/graphics.md).
  - Unknown: how the original made the chain for such a texture (by hand, D3DX, or hardware generation, and in which
    colour space). Settle: reading its texture setup.
  - A cut-out's chain is a client rule (alpha-weighted colour, level 0's coverage kept on every level); the original's
    cut-out mips are not traced.
- **Compressed textures.** `player`
  - A compressed texture (BC1/BC2/BC3) that ships with its own mips goes up compressed where the device supports BC.
  - One without mips, or a BC2/BC3 painted on a colour key, is expanded to RGBA8 for its chain (the colour key taken
    out) and uploaded uncompressed: four to eight times the texture memory. Vulkan's blit cannot filter a compressed
    format, and the client has no BC encoder.
  - The original kept its DXT textures compressed; how it handled a mipless one is not traced.
- **harbingers' BCN door** `player` (BCN.MDS, an EQGS model).
  - Drawn in its bind pose with its first piece (OBJ_beacon0200 of three).
  - The archive loader (0x10066230) hands every member to EQG_LoadFileByMagic @0x10065c00, which loads EQGS
    (0x100631e0) as it loads EQGM (0x100624e0), so it is taken to register `BCN_ACTORDEF` as the .mod models do.
  - Not traced: the name, the piece the actor shows, and whether it plays bcn_default.ani. Not seen live.
- **Zone bounds for the map** `player` use the collision mesh.
- **The land round a zone past a known shore** `player` (docs/graphics.md "Horizon hills").
  - Where the zone's edge is a shore, the land goes on as open sea with no coast, to the land's reach. Elsewhere it is
    made-up land: a generated terrain worn by water (with coasts, headlands and islands where a shore ends).
  - The two distant silhouettes use exit bearings as scenery hints where available. Their heights, towers and lights
    are invented and supply no travel distances or shore locations. The shared peaks in the Commonlands and Karanas
    are visual landmarks drawn from different angles. Streams, settlements and ship courses are local scenery.
  - Neither is the world's real shape: nothing in the client's files or a RoF2 server's packets says what lies between
    zones no zone line joins (Qeynos's harbour and Erudin are joined only by boat; the stock PEQ server gives South
    Qeynos no zone point to Erud's Crossing).
  - Settle: a hand-made layout of the continents. It would be Hailstone's own invention, not the original's.
- **Radial flora cap.** `player` The zone-wide cap (4,194,304 plants, about 16 times Moors) was set without measuring
  every stock EQG zone. A run over the game folder with `EQ_GAME_DIR` set would confirm the margin.

- **Particle hold out of view** `player` (docs/graphics.md "Particles", `display.particle_offscreen_hold`).
  - Widens a model's bounds by 30 units for what its particles drift. That reach is a guess: an effect that drifts
    further (a tall aura, a long trail) can stop emitting while some of it would still show at the screen's edge.
  - Settle: measuring the largest distance any actor emitter's particles reach from its point, over the stock EDD and WLD effects.

- **Animated zone objects: light and sway.** `player`
  - Drawn with the first placement's baked light per vertex; each other placement tints it by its own over that one's,
    channel by channel, keeping the first one's gradient (docs/graphics.md "Animated zone objects").
  - The point lights' shadow cubes and the cover map keep the parts in their first pose; a particle cloud on a moving
    node stays where the first pose puts it.
  - Hailstone's plant sway in the wind is not applied to an object that plays its own animation.
  - Settle: comparing a forest zone (Emerald Jungle) with the original side by side.
- **Mesh animations (WLD 0x2F/0x37).** `player`
  - Flags, banners, tents, plants and fountains of 117 zones carry their own vertex animation. The client does not play
    it: flags on a pole and banners on a bar move in the client's own wind instead (docs/graphics.md "Wind"), and the
    rest do not play theirs.
  - Unknown: whether RoF2 plays them, and on which clock.
  - Settle: watching a Plane of Knowledge banner in the original, or tracing the 0x37 reader in EQGraphicsDX9.dll.
- **Camera shake (OP_CameraEffect) and server marquee text (OP_Marquee).** `player`
  - Unknown: the visible size of the shake for a given intensity. The offset per axis is read from the disassembly
    (up to half the intensity each way, in the camera position's units), but no shake was seen in the game.
  - Unknown: whether the original adds the shake to every camera mode (first person, third person, isometric); here it
    is added to the drawn camera in all of them, and picking and line of sight keep the true camera.
  - Not done: the original's per-frame camera driver @0x796dd0 falls back to the unshaken position when its render
    camera refuses the shaken one (that camera's vtable slot 0x38 returning nonzero; what makes it refuse is not
    traced). Here the shaken camera is always drawn, so a strong shake may show the camera inside a wall for a frame.
  - Changed on purpose: the original's clicks likely use the shaken render camera too; here picking keeps the true
    camera so a click does not jitter.
  - Settle: a quest's camera effect and marquee against the original client, side by side, and tracing that slot.

## Audio

- **Reverb and music.** `player` Reverb is simplified (no Miles DSP). Music synthesis uses TinySoundFont rather than a
  DLS synthesiser, ignoring sysex and branch controllers.
- **The sound of the bank window opening.** `player` Hailstone's Individual Sounds volume "Bank bags" (`audio.open_bank`)
  - Unknown: whether the original plays a sound when the bank window itself opens; a quick search of the decompiled
    client found none.
  - Now: the volume covers the open and close waves of a bag in a bank or shared bank slot (`GameConnection::container_sound`).
  - Settle: a trace of the original opening the bank window with sound on.
- **Duplicate sound names** `player` across archives resolve to the highest-numbered archive.
- **Non-finite values.** `trace` A NaN or infinite volume, level, send or reverb parameter (an EMT gain of "nan" read
  with strtof) is 0, and a non-finite sample (an IEEE-float WAV's) is silence; otherwise it would stay in the reverb for
  the session. What Miles does with them is not known.
- **Wave cache.** `player` Decoded waves not asked for over two zone changes are freed (`SoundLibrary::drop_idle_waves`;
  the global waves stay). A freed wave's next play is skipped while it decodes again, as any wave's first play is. The
  original's wave cache policy is not traced.
- **The quest reward's coin lines.** `player` The wave plays for OP_Sound (EQEmu's `QuestReward`, the case at 0x4c7d39),
  not for OP_CashReward, which credits the coin without one (0x4c636d → 0x4bcef0). Hailstone credits both and plays the
  wave for OP_Sound, but prints none of the lines the original prints there: one per nonzero coin amount, built from
  the string table (1438, 1440, 1441, 1442: "You receive %1 copper %2." and so on, with 1439 "from %1" naming the
  giver when its spawn is known).
  - Unknown: which id goes with which of the four amounts in the code, and the lines' colour.
  - Settle: the arguments of the BuildStringFromEQSTR and dsp_chat calls between 0x4c7d39 and 0x4c7ff6.

## UI

- **The Expedition window's lockout time text.** `player` (DynamicZoneWnd's DZ_TimerList, first column).
  - Now: `1d 1h 0m`, `1h 0m`, `5m 10s` or `Expired` (app/lua_ui_adventure.cpp `dz_time_left`). Scripts read it as
    text (lazbis: `${Window[DynamicZoneWnd/DZ_TimerList].List[row,1]}`).
  - Settle: the original's format for that column (the DynamicZoneWnd's timer list fill).
- **Character INI duplicates and trailing spaces in `/import`.** `trace` (docs/layout.md "Character settings
  import").
  - Now: a key written twice in a section takes its last value (as Hailstone's `IniFile` does), and a social command
    line keeps its trailing spaces.
  - Unknown: the original's INI cache keeps a key's first value (IniFileCache_Load @0x80b7c0 skips one it has), and
    Win32's GetPrivateProfileString also returns the first, trimming trailing blanks; whether the original keeps a
    social line's trailing spaces when it reads the character INI is not confirmed.
  - Settle: trace how the character INI's [Socials] lines are read (the cache, or GetPrivateProfileString), and a
    file with a duplicate key imported against the original.
- **Buff tray nominal duration.** `player` (Modern's Buff & Song Bar Manager, a Hailstone extension.)
  - Unknown: a buff's full duration as it landed. A zone-in buff list and `OP_Buff` send the ticks left, not the
    duration the caster gave it, and another caster's focus effects and duration rules are not known.
  - Now: a progress bar's full length (`hs.BuffSlot`'s `nominalMs`) is the spell's duration at the buff's recorded
    caster level by the local player's own duration formula (`mechanics::Character::spell_duration`), never shorter than the
    ticks the server sent or the time left. Display only; nothing else reads it. Another caster's focused buff can
    start part-empty or fill past where the bar would sit with its real duration.
  - Settle: the server sending the applied duration (no RoF2 field carries it), or a rule from captures relating a
    landed buff's ticks to its caster's duration focus.
- **Legacy layout in custom UI packs.** `player`
  - Now: `/import` loads the compatible window and chat layout through `UI.ini`. Pack-specific windows use their own placement.
  - Settle: confirm the equivalent windows and placement rules in each pack.

- **Quest Journal and Quest Tracker** `player` (modern; the gamepad pack's HUD tracker and Shared page too).
  - Not checked live: quest updates across zoning, timed quest expiry, shared roster updates and membership actions,
    mouse move/resize.
  - The journal keeps the server's objective group boundaries as separators; a quest's groups are not labelled as numbered stages.
  - Settle: a live quest session with a packet capture.

- **The NPC target keys' sight test** `player` (game/targeting.h, app/client_app_input.cpp `prepare_target_cycle`).
  - Settled: the scene query (CSceneGraph vtable +0x98 @0x100690f0) drops a spawn that eqgame's 0x5c5860 finds
    hidden by the world. Unknown: whether that sweep (CDisplay 0x490f60 into s3dCollideSphereWithWorld @0x4767a0)
    also hits doors and placed objects.
  - Now: the zone, placed objects and doors as they stand all block, from the camera (a deliberate change; the
    original starts at the eye point) to any of three points on the spawn (the original: one point 2.5 over it).
  - Settle: read 0x4767a0's object callbacks, or press F8 in the original with an NPC behind a closed door.

- **Group targeting after a death.** `player`
  - Now: Hailstone targets the nearest matching player corpse when the member's living spawn is absent.
  - Settle: check whether RoF2 targets a corpse from the Group window and which it chooses when several are present.

- **Labels and gauges** `player` (`app/lua_ui_values.cpp`).
  - ATK leaves out the profile's `+0x3468` bonus.
  - Not tracked: the leadership experience gauges (23, 24), the loyalty velocity (146), the skill damage labels
    (228..236), the item bonus caps (277..295), the loyalty tokens (296), the trophy tribute labels (297..301), the
    leadership experience labels (130, 131), the mercenary label (72), the subscription time (334), the achievement gauges.
  - The HP gauges' `PlayerZoneClient +0x194` test (the pink band) is not known.
- **Vertical hot bars.** `player`
  - The modern pack's hot bars lay out vertically by their own "Buttons per row". The stock window's vertical page
    buttons (`HB_VerticalBarPageButtons`) stay hidden in the model.
  - The gamepad pack's bars turn vertical (a column left of the minimap, smaller buttons on a short screen) by a click
    on their page number, kept as `hotbar.vertical.<window>`. With Show Spinner off there is no page number to click.
- **Mem. This Page.** `trace` The spell book's buttons do nothing in RoF2: the window looks them up but never handles
  them, and its layout makes them 1 x 1. Neither pack shows them.
- **Zone Guide and Find locations.** `server` The alternate Find lists and Zone Guide feed have loopback fixtures.
  Live path requests to a server providing those lists remain unverified.
- **No data on EQEmu.** `server` The trophy tribute window has no data on EQEmu servers.
- **The Find window's quest givers** `server` (server/README.md).
  - The NPCs whose own quest file has a say or hand-in handler, by the file's text.
  - Missed: a handler a Perl plugin or an encounter adds at run time. Counted wrongly: a file that has the handler but does nothing in it.
  - Two NPC types with the same name in a zone, one scripted by id, both show as having quests.
  - Settle: asking EQEmu's own `HasQuestSub` from Lua (not exposed).
  - The tribute trophy list is empty.
- **Not implemented by choice.** `player` Voice macros and audio triggers, and a few commercial-service windows: the
  marketplace's funding and credit-card pages, polls, alerts and event calendar, trading cards, social sharing. The alert
  history window and its key stay; a stock server sends no alerts, so it is empty.
- **Menus.** `player` Context menus and the EQ menu use this client's own style; the cursor attachment's placement is approximate.
- **Scaling.** `player` Windows scale with the display scale; sizes are stored unscaled.
- **Escape and the UI pack's windows.** `player`
  - The modern pack's windows close on the close-top-window key only when "Close with Esc" is ticked in their
    right-click menu: on by default for windows opened to look at something (`lib/escape.lua` DEFAULT_ON), off for the
    rest. The frontmost goes first, by the order they were opened or clicked.
  - Unknown: which of the original's windows close on Escape, in which order, and whether it then also clears the target.
  - Settle: CLOSE_TOP_WINDOW in `__ExecuteCmd` and the window manager's escape handling.
- **File selection** `player` browses folders, not the OS shell namespace.
- **Context tips.** `player`
  - Hooked: experience, group and guild invitations, consent, red con on the attack key and on a target change while
    the Red-Con Attack Guard is on, world containers, interactive objects, the Actions window's page on show,
    player customization.
  - EQEmu never sends the experience tip's flag (the second dword 2).
  - Not hooked: the Actions window's page keys while it is already shown (0x614510's other callers) and its Abilities
    page function 0x613a20; the Options window's Display / Keyboard pages (COptionsWnd::WndNotification, 6 / 7); the hot
    bar help (CHotButtonWnd::WndNotification, 0x57 forced); the merchant tips 0x25 / 0x30 / 0x3f (0x4107d0, 0x5aa200,
    0x460b40: their callers not traced); the real estate overview key (0x51: the overview window is not built).
- **Small differences.** `player` `/report` text collection, `/outputfile` destination (the character's folder) and
  `/survey` (shows the address) differ in detail.
- **Slash-command numbers** `player` (`/split`, `game::cmd_atol`; and every other atoi of typed, server or text-file
  numbers in `game/`, `core::msvc_atoi`).
  - The original uses atol on its 32-bit long.
  - Now: the digits are accumulated in 32 bits and wrap, as the port's MSVC atoi does (`spell_description.cpp`);
    `/split` sums the four amounts with a 32-bit wrap.
  - Unknown: whether the CRT the original links wraps or saturates (LONG_MAX) a number out of range. Only `/split`
    amounts past 2147483647 differ.
  - Settle: reading the atol / strtol the original links.
- **The chat log** `player` (/log).
  - Now: the file stays open while logging, and each line is written through at once.
  - Unknown: whether `CEverQuest::OutputTextToLog` @0x5130c0 opens and closes the file per line, or holds it.
  - The difference shows only when the file is moved or deleted while logging: on Linux and macOS the lines then go to
    the removed file until `/log` names a file again or is turned off and on (on Windows the open file cannot be deleted).
  - Settle: reading OutputTextToLog's file handling.

- **`mq.event`** `player` (`mq/event_pattern.h`, MacroQuest's Blech read as the spec).
  - A `#n#` used twice in one pattern hands on its last.
  - LuaEvent sorts the values with `std::sort`, which MSVC runs as a stable insertion sort for up to 32 values; past 32
    `#...#`, the order MSVC's introsort leaves them in is not traced.
  - Patterns that share a literal's beginning are matched each on its own; Blech's shared tree can turn down a line one
    of them alone would match (a deliberate difference).
  - Settle (the first): running a script with such a pattern under MacroQuest.

## Chat

- **Spell Hit Modes** `player` (a Hailstone display extension). Not yet checked live.
  - Critical-heal messages 427/1039 and generic healing reports do not tell direct heals from HoT criticals or ticks,
    so both follow Healing.
  - Some servers disagree on the caster/spell argument order in DoT messages 12954/13327; abbreviations keep only the
    unambiguous amount and victim.
  - Recognised English generic/plain-text hit and heal reports follow the modes; unmatched or translated custom messages stay full.
  - The split into Damage Over Time and Healing by message type (376/377/399..401 as DoTs, 374/375/402..404 as heals)
    rests on the extended chat colours 355..408 below, themselves unconfirmed.
  - Stock EQEmu's caster-less "You have been healed for N points of damage." follows Healing: it reads the
    heal-over-time filter but names no spell, so a tick cannot be told from a direct heal.
  - Settle: live casts, DoT/HoT ticks and a log-parser session on a stock server, which would also identify any further
    structured message ids or plain-text forms needed.

- **Extended chat colours 355..408 and channels 57..107** `server` (docs/mechanics.md "Extended chat routing").
  - Their names, colour-to-channel mapping and defaults were worked out by the contributor from packet captures of a
    later client (ToB), not RoF2; nothing confirms them for RoF2 or a server that sends them. Stock EQEmu sends none.
  - RoF2 puts a colour above 354 (as the client still does for 355, 381 and 384..387) on channel 22 (Other), drawn in
    user colour 0's RGB (`GetUserDefinedColor` reads index 0 for an index past 98).
  - That list also gives channels 82, 83, 86, 87, 90..94 and 96 colours below 355 (2, 4, 13, 15, 274, 283, 285, 286,
    290, 348, 349). Those keep RoF2's channels here, and are in no menu.
  - Settle: a capture of an EQEmu server that sends these colours.

- **Chat code `%M` with a swarm pet out.** `player` (docs/mechanics.md "Chat codes") `%M` names the pet window's pet.
  The original takes the first spawn in its spawn list whose MasterID is the player, temporary pets included. A
  capture with a pet and a swarm pet out would settle which pet the original picks.

## Real estate

Real estate is built to the original (docs/protocol/rof2-packets.md "Real estate") and tested with unit tests and against the mock server, not yet live against a server with housing (Project Triune).

- **Not checked live.** `server` A live session settles the layouts the analysis could not pin down: the item row's
  counters and the record's f18, f28, f34 and f40, which Hailstone keeps but does not read. (The cost leaf's `sub` is
  the alternate currency's sub id: 0x5aa540 looks {currency, sub} up in the PC's point table, 0x7f7e70.)
- **Area test.** `server` The original tests the point at player +0x284 (eqlib's LastCollision, stored Y, X, Z), not
  the spawn's x, y, z. Hailstone tests the server-axis position (x, y, z); which axes the areas' matrices expect, and
  who writes +0x284, are not traced.
- **Areas across a zone change.** `server` The original's only `AreaManager::Clear` call is in the 0x49df handler, so
  it may keep the last zone's areas until new ones arrive. Hailstone drops them at the zone change, which is safe (the
  root is reset with them, so no stale area can match). Settle: a trace of the area manager's teardown between zones.
- **RealEstate_CanPurchasePlot's bypass** `server` (the PC's vt+0x90, 0x5ad900) is read as the GM flag. Its
  feature-restriction-10 refusal for guild plots (0x5b5b90, a line built by 0x7dbc50) is not built; the server refuses
  such accounts instead.
- **RealEstate_CanSellCurrentPlot.** `server` Only the owner (2), guild (8, 9) and guild permission 28 checks are built.
  Left to the server: 0x5b7fa0's other refusals (3, 5, 6, 7, 10..12), and the lines of code 83 (0x1228) and code 13
  (0x66bf), which 0x7dbd10 builds.
- **Transfer.** `server` 0x5b50b0's look-up in the PC's table at +0x64 (0x57bfb0) is read as "the plot is the player's";
  what that table holds is not traced.
- **Item-move checks.** `server` The item window checks row identity, location, item state and whether a request is
  pending. The server applies the remaining role, item property, and container checks before a transfer.
- **Placement fidelity.** `server` Collision movement uses a sphere sweep and a ground or ceiling probe. Confirm
  edge contacts, wall rotation and reset defaults, and placement bounds for NPC items in live multi-level housing.
  The preview starts in cursor mode or the next available mode.
- **Saved layouts.** `server` Hailstone saves a local layout and Undo snapshot. It restores matching free-mode
  objects in the current estate through ordinary placement requests. Verify the item serial, transform, area,
  permission and reply ordering on a housing server. The original sends one bulk operation after creating an undo
  snapshot. Its request and reply need a handler or fixtures for success, rejection and partial application.
- **Placement's area check and reply.** `server`
  - Uses the areas in the server's axis order, as occupancy does. The original asks with the actor's position and box;
    the axis order there is not confirmed.
  - The 0x626e reply's three u8s and three u32s after the item index are kept but not used. Read from BeginPlacement
    @0x558bb0 (only the first checked here): b1 goes to the session's +0x24 (0: no preview), b2 picks the preview's
    source (the NPC spawn d3 for an NPC item, else the existing object), b3 makes d1 / d2 the integer screen x / y.
  - The placement shares the manager's 5 s pending timeout; whether it has its own is not traced.
- **Placed objects.** `server`
  - The nearby NPC service click and housing-menu override need live checks for pets, merchants, and other services.
- **Housing exports.** `server` Files use the records and summaries that have reached the client. Verify the loaded
  roster and guild access groups on a live housing server, including guild rank rules for edit permissions.
- **Housing item text.** `server` The text-entry callback sends 352 bytes on 0x3c8b with action 2, the estate and item IDs at 8 and 12, a u32 value of 2 at 28 and text at 32. A server implementation is needed to confirm the action before connecting it to the Items window.
- **The windows.** `server`
  - "May manage" (0x4ff6c0 with 0xc) is read as "your own plot, or a GM". The opt-out and upkeep checks (0x5b09d0,
    0x5aee30) are left to the server.
- **Item menu (0x21ec).** `server`
  - The menu forwards action codes and parameters. Server-side behavior for individual items needs live confirmation.
  - The request includes the item definition ID at +0x2f8. Confirm what servers use from this field.
- **Wording.** `server` The access groups' and permissions' names are this client's labels.
- **The items window.** `server` Verify capacity counters and permission-based button states in a full yard,
  house, and crate, including when the estate contains items owned by different players.
- **Guild halls.** `server` An instanced guild hall is the one whose zone word has bit 15 set, as the original tests it.
  Whether EQEmu-based servers ever set that bit is not known; without it every guild hall zone allows the bank, as on
  stock EQEmu.

## Scripts (MacroQuest's TLOs)

- **`String.Replace` and `mq.doevents`.** `player`
  - `String.Replace` results are cut to 2047 bytes (MQ's MAX_STRING less one is assumed).
  - `mq.doevents` handles events queued while it runs in the same call, returning to Lua between them.
    A handler runs inline unless it needs a separate thread to restrict its capabilities or TLO access.
  - Neither is checked against MacroQuest. Settle: its `MQ2StringType` Replace and `LuaEventProcessor::RunEvents`.
- **`Math.Dec` past 32 bits** `player` (`${Math.Dec[123456789ab]}`).
  - Held at 0xFFFFFFFF (-1), as strtoul does. MQ reads it with MSVC's `sscanf("%x")`, whose result there is not checked.
  - A blank-only index (where MQ's sscanf returns EOF and MQ uses an unset value) is NULL here.
  - Settle: running those two in MacroQuest on Windows.
- **`String.Compare` and `CompareCS`** `player` give -1, 0 or 1. MQ returns `_stricmp` / `strcmp` as they are, whose
  size (beyond the sign) on MSVC is not checked. Settle: `${String[abc].Compare[abz]}` in MacroQuest.
- **`/target` at an equal distance.** `player` RoF2's GetNearestSpawnMaybe (0x5a04e0) keeps the first of equally near
  matches in its spawn list's order. Now: the lower spawn id. Settle: how the original orders its spawn list (insertion
  on OP_NewSpawn or otherwise), from PlayerManagerClient's list code.
- **`Spell.StacksWithDiscs` is not given** `player` (NULL). MQ reads the spell's StacksWithDiscs flag, which the
  client's spell record does not decode: which RoF2 spells_us.txt column holds it is not confirmed (MQ names only a
  later client's offset). Settle: the column in RoF2's EQ_Spell layout (the spell parser's write to that field).
- **`Spell.WillLandPet` past the pet's buffs.** `player` When the pet's buffs fill every slot from the first with no
  gap, the answer is the next slot + 1: the pet window's slot count (MQ's `GetMaxBuffs`) is not known, so a full pet bar
  is not noticed. Settle: the RoF2 pet window's buff count.
- **`AltAbility[name]`'s rank, and `Spell.RankName`'s AAs.** `player` MQ asks the game for the ability's "level appropriate" rank
  (AltAdvManager::GetAAById with the player's level), which is not decoded. Now: the player's owned rank when they have
  one (the rank they cast), else the first rank the AA table holds. Settle: GetAAById's use of the level argument.

- **`CursorAttachment` for the Actions window's attack and combat skill buttons, and an item's `Index`.** `player`
  (`mq/tlo_game.cpp`) Hot buttons of types 1 (Melee / Range Attack) and 2 (a combat skill) give `Type` `COMBAT`, the
  one attachment type no other button takes; the original's 0x54ee90, which turns an attachment type into a hot button
  type, is not read for them. A held item's and money's `Index` is -1, and a non-stackable item's `Quantity` 1, where
  MQ reads CCursorAttachment's own fields. Settle: 0x54ee90's table, and CCursorAttachment::AttachToCursor's index
  and count for an item and for money.
- **An item's spell blocks (`itemspell`) field by field.** `player` (`mq/tlo_game.cpp`) Each block's numbers are given
  in eqlib's ItemSpellData::SpellData order, which is the wire's (EQEmu's ClickEffectStruct): spell, required level
  (the second byte), effect type, caster level, charges, cast time, recast time (MQ's `TimerID`), recast type, the
  last dword as `ProcRate` for every block, then the name and its trailing dword (`OtherID`). That
  ItemClient_UnSerializeItem copies them in that order is not checked. Settle: the unserializer's spell-block reads.
- **A bag's `FirstFreeSlot`, `ContentSize` and `SlotsUsedByItem` for an item that is not a bag.** `player`
  (`mq/tlo_game.cpp`) MQ reads the item's held items, which for a common item may be its augment sockets; Hailstone
  answers as for no places (-1, 0, 0). Settle: what ItemBase::GetHeldItems holds for a common item in RoF2.
- **`Item.MerchQuantity`.** `player` (`mq/tlo_game.cpp`) The merchant's count is the item header's dword EQEmu calls
  merchant_slot (its merchant count, 1 otherwise), as the merchant window reads it; which of ItemBase's MerchantSlot
  and MerchantQuantity the original fills from it is not checked. Settle: the header's reads in the unserializer.
- **`Me.Skill[name]`'s names.** `player` (`mq/tlo_game.cpp`) MQ matches a skill's name against its own `szSkills`
  list; Hailstone against the game's names (eqstr, `GameConnection::skill_name`). Where the two spell a skill
  differently, a name MQ takes may find nothing here. Settle: comparing MQ's `szSkills` with RoF2's eqstr skill names.
- **`lfs.currentdir()` and lfs's file times** `player` (docs/plugins.md "Databases and files").
  - Unknown: what MacroQuest's `lfs.currentdir()` answers in a script (the process's working folder, which is not
    checked), and whether scripts rely on `access` and `change` differing from `modification`.
  - Now: `currentdir` is `mq.luaDir` (nothing else could be read from it); `access` and `change` are the modification
    time, as `std::filesystem` keeps only that.
  - Settle: `print(lfs.currentdir())` in a MacroQuest script, and the scripts that read the times.
- **The first zone-in's `.cfg` files against `InGame.cfg`.** `player` (docs/autoexec.md) At a world entry Hailstone
  runs `InGame`, `<server>_<character>` and `<Class>` before the first zone's `<zone>.cfg` and `zoned.cfg`. MacroQuest
  loads the first set when its game state turns to "in game" and the second at the end of a zone-in, only while in
  game; which of the two comes first at a login is not checked. Settle: the order PluginsSetGameState and
  PluginsEndZone run in at a login in MacroQuest's emulator build.
- **`Group.MarkNpc` and `MasterLooter`.** `player` MQ reads group role bits for Mark NPC and Master Looter that
  RoF2's group roles do not have (CGroupBase_SetMemberRole takes 1..3: tank, assist, puller). Now: `MarkNpc` is the
  member the leader delegated Mark NPC to (OP_DelegateAbility, the RoF2 client's group marker), and `MasterLooter` is
  never anyone. Settle: whether MQ's emulator build reads the delegated marker for IsMarkNPC, and whether RoF2's
  CGroupMember keeps any master looter state.
- **`Merchant.ItemsReceived` for a merchant with nothing to sell.** `player` MQ sets it once the merchant window's list
  has been filled (CMerchantWnd's PurchasePageHandler::UpdateList). Here it is TRUE once the merchant is open and an
  item of its stock has come, so a merchant with no stock stays FALSE. Settle: whether UpdateList runs for an empty
  stock.
- **`Item.Spell`'s order.** `player` (`mq/tlo_game.cpp`) Now: the first of the item's click, scroll, proc, focus and
  worn effects whose spell id the spell table has; an id the table lacks is skipped for the next effect. Neither the
  order nor the skipping is checked against MacroQuest. Settle: MQ's `ItemMembers::Spell` (the effects it reads, in
  which order, and what it returns for an id `GetSpellByID` does not find).
- **Actors: an actor message's odd table keys.** `player` (`mq/actor_value.cpp`)
  - Now: a key that is a negative or fractional number is left out.
  - MQ's `SerializeProto` takes any key sol2 calls a `uint32_t` (`k.is<uint32_t>()`, then `as<uint32_t>()`). Whether
    that is true of -1 or 2.5, and what number they become, depends on how MQ builds sol2 (`SOL_SAFE_NUMERICS`).
  - Settle: send `{[-1]='a', [2.5]='b'}` between two MQ scripts and print the keys that arrive.
- **Actors: a call to an address with no mailbox.** `player` (`net/actor_bus.cpp`)
  - Now: the call fails with `RoutingFailed`.
  - MQ's client hands such a message to its pipe client, which drops it, so the callback seems never to be called.
    A Lua send always has a mailbox, so only a compiled plugin could send one.
  - Settle: reading `ClientPostOffice::OnIncomingMessage` and the `pipe_client` mailbox with a call in flight.

## Server-specific extensions

- **Ability Book class filter on an NMS multiclass server.** `server`
  - The server sends every AA one of the character's classes may use with the class mask 0xFFFFFFF (zone/aa.cpp, the AA
    rank packet). The book counts all of them as Shared, so a class filter or the class sort cannot tell them apart.
  - Settle: the AA's real mask, from the server or the AA tables.
  - Skills get their classes from the skill cap table at the character's level; combat abilities from the spell's class levels.
- **Autoskill's "only when its buff has worn off".** `player`
  - Looks for the ability's own spell id among the player's buffs. An AA or combat ability whose spell only triggers
    another spell (the buff carries the other's id) is never seen as buffed, so it is used again whenever its reuse
    timer allows.
  - Settle (which id to look for): the spell's trigger effects (SPA 340, 374, 470 and similar).
  - Its "out of combat" trusts the server's OP_RestState flag, which EQEmu sends only while rest regen is on
    (`Character:RestRegenEnabled`). Without it, out of combat is only "auto attack off".

## Server add-on host services

- **Live acceptance.** `server`
  - Local tests cover generic follow, map/Find eligibility, raid actor selection, merchant click admission.
  - Need acceptance against an announcing server: live movement on slopes, underwater and mounted; controller
    cancellation; private merchant acknowledgments; raid changes across zones; instance labels; world overlay presentation.
- **Raid subgroups.** `server`
  - The generic raid service supports subgroup moves and removal to ungrouped.
  - There is no verified native direct subgroup-leader promotion here. An add-on must expose any separate server
    command explicitly rather than claiming the host performed it.

## Last names and the level-up effect

- **OP_LevelAppearance: what is still open** `player` (`net/rename_packets.h`, `app/actor_emitters.h` start_effect). The
  mapping is settled; the flag-on emitter's axes and one branch of the creator are open.
  - Known: 0x58fed0 calls the actor's vf126 (vtable +0x1f8, dxgfx `0x1003a950`) with the effect id, the spawn's
    spell point (`spawn + 0xfec + slot * 4`, no bounds check; `assets/model_points.h`) and the flag byte, skipping a
    group whose id is not above 0, a missing point or a spawn without an actor. vf126 passes the effect id to the
    actor-emitter creator (CParticleSystem vtable +0x20, 0x10070640) as an index into `actoremittersnew.edd`
    (EQEmu's 0x4d..0x51 = 77..81, Lvl_UpB_01..05 in the shipped file), for 5,000,000 ms, with the particle system's
    actor density and opacity: the same call as an actor's own emitters (docs/formats/particles.md "Actor
    emitters"), so ActorParticleDensity applies. Each call makes a new emitter.
  - Flag off: the emitter is attached to the point (it follows it), scale 1. Built.
  - Flag on: no point; the point's position is cast 1000 units straight down (0x1013681c = -1000) against the
    collision object (`0x10179114`, vtable +0x1c), raised by 0.05 (`0x10132e6c`), with the point matrix's scale and
    the actor's turn (actor vtable +0x2c4). Built, except the turn: the emitter takes the world's axes here. A
    point with no floor within 1000 below keeps its own z (what the original's cast gives then is not read).
  - Duration: a negative definition duration is its own length; a positive one runs for the asked time (the repo's
    reading of `CreateEmitter` @`0x1006c920`, through `0x10070440`). Lvl_UpB_01..05 all have a negative duration
    (0.5 to 1 s).
  - Not traced: the rest of `0x10070440` (it makes nothing when a definition's byte at `+4` is 0; the loaded
    definitions have no such flag here).
  - Hailstone: at most 64 effects run at once, a newer stopping the oldest (the original sets no limit here).

## MPQ archives (the M2 models extension, docs/m2-models.md)

- **Which case the patch sort folds to.** `trace` (`assets/mpq/mpq_archive_set.cpp` mpq_search_order)
  - Unknown: whether the reference client's case-insensitive comparison (PatchFiles::PatchFiles' CompareStrings,
    SStrCmpI) folds to upper or lower case. It changes the order only of patch names that differ first at `_` or another
    character between `Z` and `a`.
  - Now: upper case.
  - Settle: SStrCmpI's case table, or two such patches in the client.
- **The stock client's patch pattern.** `trace` (`assets/mpq/mpq_archive_set.cpp`)
  - Unknown: the reference reconstruction searches `patch-*.MPQ` and `patch-<locale>-*.MPQ`, and says the stock client
    took one character there.
  - Now: any name, as the reconstruction does. A stock folder has no other names, so its order is the same.
  - Settle: the stock binary's pattern strings.
- **Archives other tools make.** `trace` (`assets/mpq/mpq.h`)
  - Unknown: which of the refused storage kinds a model author's MPQ tool writes: PKWARE implode, Huffman, LZMA,
    sparse, HET/BET-only tables, a compressed hi-block table.
  - Now: each is refused with an error naming it. The reference client's own archives use none: every file of a full
    data folder reads, and so does every file of 69 patch archives made with MPQ tools (docs/m2-models.md "Checked
    against").
  - Settle: archives made with each tool's other settings (MPQ Editor's compressions, StormLib's version 3 and 4
    archives); add what they use.
- **A BGRA BLP of alpha depth 0.** `trace` (`assets/blp/blp.cpp` bgra_level)
  - Unknown: whether its stored alpha byte means anything.
  - Now: it is drawn opaque, as a palettized file of depth 0 is. The three BGRA files of a reference data folder have
    depths 1, 8 and 136, and keep their stored alpha.
  - Settle: a BGRA file of depth 0 whose alpha byte is not 255, and how the original draws it.
- **A file in smaller sectors than the header says.** `trace` (`assets/mpq/mpq.cpp` table_sector_size)
  - Unknown: what the reference client does with such a file. Its own enUS/backup-enUS.MPQ declares 16 KiB sectors and
    stores its files in 4 KiB ones; none of its game data is stored so.
  - Now: the sector size the file's own sector table fits (docs/formats/mpq.md "Sector size").
  - Settle: the client's sector read (SFile) for such a file, or StormLib's handling of that archive.

## M2 models (the M2 models extension, docs/m2-models.md)

- **A chunked M2's newer emitter fields.** `player` (`assets/m2/m2.cpp` read_particles, docs/formats/m2.md "Particles")
  - Unknown: what the 16 bytes after an emitter's first 476 do (from version 272); where a compressed gravity's
    sideways part should pull (flag 0x800000); and what the second and third textures of a packed texture field
    (flag 0x10000000) add. No reference client reads these.
  - Now: the 16 bytes are not read; the gravity is its pull down alone (the direction's z times its strength); the
    first texture is drawn. A modified client's loader of these models does the same with gravity and textures.
  - Settle: emitters of the newer kind compared, side by side, with a viewer that draws them as their own client does.
- **Where a creature without held-item hand points holds EQ's items.** `player` (`assets/m2/m2_creatures.cpp`
  m2_creature_model; docs/m2-models.md "Creature models")
  - Unknown: nothing to settle from the original: EQ's items in a creature's hands are Hailstone's own. Many
    creatures have no attachment 1 or 2 (the hand points the other client holds items at), only their spell hand
    points (21 left, 22 right), which may sit off the palm.
  - Now: a hand without its own point holds EQ's items at its spell hand point; a shield without point 0 goes to the
    left hand. A race block's grips move them where they sit wrong.
  - Settle: in game, against creatures that have both kinds of point, comparing where each sits.
- **A CASC install's geoset groups a row names nothing for.** `player` (`assets/m2/m2_creatures.cpp` geoset_ids_of,
  m2_creature_model; docs/m2-models.md "Creature models")
  - Unknown: what the newer client shows of a geoset group a row's `CreatureDisplayInfoGeosetData` rows leave out,
    and of a row that has none; and that a pair's index is its group less one.
  - Now: a pair (index, value) shows (index + 1) x 100 + value; a group with no pair is hidden; a row with no pairs
    shows every variant (as a 3.3.5 row's geosets 0). From the data alone: of `fileid\1339502.m2`'s 159 rows, all
    name 1xx (its legs), 110 name 2xx and 97 name 3xx (its shoulder pads); value 1 is named as often as any; none of
    the 69,285 pairs names 0.
  - Seen: drawn so, three rows of `fileid\1339502.m2` look whole by eye (2026-12-11): 86043 (103 203) with bare
    shoulders, 68635 (109 304) with one set of shoulder pads, 68925 (101 201 301) without armour; before, all four
    sets of shoulder pads overlapped.
  - Settle: a few rows drawn side by side with the newer client, a shoulder-padded and a bare one of the same model.
 `player` (`assets/m2/m2_creatures.cpp` eq_kind_sounds;
  docs/m2-models.md "Creature sounds")
  - Unknown: nothing to settle from the original: EQ's 44 kinds and a creature's CreatureSoundData sounds are two
    clients' lists, and the match between them is Hailstone's choice, opt-in by a race block's `sounds = creature`.
  - Now: loop, idle1 and idle2 (stand and fidgets), jump, hit1 to hit4 (injury), gasp1 and gasp2 (critical injury),
    death and attack1 to attack3 (exertion) take the creature's; every other kind, and any of these the creature has
    none of, is silent (a block's `sound_<kind> = eq` gives one back its EQ race's). A creature's loop sound is not
    looped (the race has none then); the M2 file's own timed sound events are not read.
  - Also: a CASC install's AnimationData rows give their fallbacks but not their flags (whether a fallback plays
    backwards or held): the bits of a newer client's two flag words are not checked against 3.3.5's 0x10 and 0x20.
  - Also taken without the original's code: a row's sounds are its CreatureDisplayInfo SoundID, else its
    CreatureModelData SoundID (the field names WoWDBDefs gives; 1,205 of a stock folder's 24,262 rows give one of
    their own).
  - Settle: by ear, in game, against creatures whose sounds are known; a block's `sound_<kind>` changes any one.
- **A CASC install's creature, item and spell looks from its DB2 tables.** `player` (`assets/m2/m2_creatures.cpp`
  look_db2, `assets/m2/m2_models.cpp` entry_db2, `assets/m2/m2_spells.cpp` visual_db2; docs/m2-models.md "The
  install's own tables")
  - Found by matching (not documented for the current client): a spell look's SpellVisualEvent start events 1, 3,
    6, 7 and 11 are its precast, cast, impact, state and channel kits. Of every stock 3.3.5 spell with a look, its
    retail look's kits that share a model with a 3.3.5 slot's put 1 in the precast slot 5,639 times, 3 in the cast
    slot 8,348, 6 in the impact slot 17,276, 7 in the state slot 4,937 and 11 in the channel slot 1,038, each far above
    any other slot (a modified client's 3.3.5 tables give nearly the same).
  - Unknown: the other start events (4 and 5, 8, 9 and 10, and rarer ones) and the TargetType values past 1 (the
    caster): an impact's kit goes on the impact slot whatever its target; how the client chooses among a spell's
    SpellXSpellVisual rows beyond the difficulty (priority, conditions) and among a missile set's rows; which of an
    item's appearances and of a model or material resource's files the client draws; how a creature row's geosets
    are given (CreatureGeosetDataID, CreatureDisplayInfoGeosetData); what a kit model's own scale does with its
    effect's.
  - Now: a spell look gives its precast, cast, impact, state and channel kits' models and its missile's model, no
    sounds (retail's are Ogg files, not played); a spell's row of difficulty 0, else its first; a missile set's
    first row; an item's appearance of modifier 0, else the first by order, and each resource's first file; a
    creature row with no geosets; a kit model's own scale left out (noted in spell_visuals.txt).
  - Settle: the other events and target types from a source that documents them, or more spells' kits compared
    with them (tools/match_spell_events.py makes the counts above); the geosets from rows whose models' parts are
    known.
- **A chunked M2's bone files and names by listfile.** `player` (`assets/m2/m2.cpp`, docs/formats/m2.md "Chunked")
  - Seen in a retail install: a player race's skeleton names them (`BFID` in the `.skel`, after `AFID`: the human
    male's 2138400.skel names 22). A `.bone` file is a version (1), then `BIDA` (16-bit bone indices, 31 in
    `humanmale_hd_03.bone`) and `BOMT` (that many 4x4 matrices). By the listfile's names they are per face (most of
    its 3,470 are `character\<race>\<sex>\..._<n>.bone`). The centaurs' models and skeletons name none. A modified
    client's loader does not read them.
  - Unknown: which face option chooses which file, and how a matrix applies (replacing the bone's pose, or over it).
  - Now: `BFID` bone files are not read; a loose folder's files named by their path are found only for skins
    (`<name>00.skin`), not textures.
  - Settle: with the character models: a face chosen in the reference data compared with its `.bone` file; then a
    listfile for loose files named by path.
- **How a shared skeleton merges its parent's.** `player` (`assets/m2/m2.cpp` merge_parent, docs/formats/m2.md
  "Shared skeletons")
  - Unknown: how the client merges a `.skel` file with its parent (`SKPD`): which sequence an inherited alias of a
    sequence the child has plays, and what a track whose child and parent keys differ in interpolation does.
  - Now: the child's sequences first, then the parent's it has not; an inherited alias of a sequence the child has
    plays the child's; keys of another interpolation than the child's are not taken (that track at rest there).
  - Settle: a child skeleton's inherited animations watched in the client, beside the same model here.
- **A version 274 sequence's blend-out time.** `player` (`assets/m2/m2.cpp` read_animation)
  - Unknown: how the out time (the high 16 bits of the old blend time) is used; 7 of 7,773 sequences checked have
    one.
  - Now: the in time is the blend time, used as version 264's is (the new sequence's, as it starts); the out time is
    not read.
  - Settle: a blend between two such sequences watched in a viewer that draws them as their own client does.

- **An M2's size in a zone.** `player` (`assets/m2/m2_models.h`)
  - Unknown: what scale makes a reference data folder's model the size of the zone's own objects. Its models are in
    yards; its trees at scale 3 stand well over qeynos2's.
  - Now: each `.m2ref` and `placements.txt` line gives its scale, 1 when it gives none.
  - Settle: a scale that fits for each kind of model, chosen by eye in a zone; then perhaps a default per folder.
- **What an M2 batch left out would draw.** `player` (`assets/m2/m2.cpp` m2_static_mesh)
  - Unknown: how the layers drawn over a base layer, the modulate blends (5, 6) and the replaceable textures should
    look here.
  - Now: those batches are left out and logged; a model with nothing left is not used.
  - Settle: the layers' texture coordinate and blend combos, a modulate pass in the renderers, and the tables that
    give replaceable textures.
- **Item model numbers from 1,000,000,000.** `player` (`assets/m2/m2_models.h` m2_item_model, docs/m2-models.md "Item
  models")
  - Unknown: that EQEmu sends an `idfile` of `IT1000000000` as that number in the spawn and wear-change packets
    (thought to go through a signed integer, so no higher than 2,147,483,647); and that a stock RoF2 client holds
    nothing, and does nothing worse, for a number it has no model for.
  - Now: the documented range is 1,000,000,000 to 2,147,483,647; Hailstone parses the number into 32 bits, and a
    number past them is no model.
  - Settle: an item of that `idfile` on a test server, seen by a stock RoF2 client and by Hailstone.
- **An M2 item's size in the hand.** `player` (`assets/m2/m2_models.h`)
  - Unknown: what scale fits a reference data folder's weapon or shield to a hand. Its one-handed sword is 1.6 yards
    long, the game's IT1 2.75 units; at scale 2 the sword looked right on a human in the model viewer.
  - Now: each `[model <n>]` block of `m2/eq_item_model_overrides.txt` gives its scale, 1 when it gives none.
  - Settle: a scale chosen by eye for each kind of item, on several races.
- **An M2 track's keys out of order.** `player` (`assets/m2/m2.cpp` read_keys)
  - Unknown: what the client draws for a track whose times are not in order. Its key search (CM2Model::FindKey
    @0x008284D0) walks on from the key it found the frame before, or searches by halves, so its result depends on
    what played before.
  - Now: only the keys from the last one out of order on are kept. In the patch archives checked, such tracks start
    with a few junk keys and then run in order; the base reference data folder has none.
  - Settle: such a model watched in the client, if the difference shows.
- **An M2 .anim file made for another model.** `player` (`assets/m2/m2.cpp` read_m2_anim, `m2.h` kM2MaxAnimKey)
  - Unknown: what the client does with an `.anim` file whose bone keys fit it but read as nonsense (1e38, NaN): one
    archive's model with an earlier archive's `.anim` files. 708 such files in one folder of 59 patch archives.
  - Now: a bone key that is not finite or past 1e16 refuses the file, leaving its sequence at rest. A reference data
    folder's `.anim` keys reach about 16 and its models' own 2.7e12; the mismatched files' smallest largest key is
    3.3e20. Keys in the model itself are not checked.
  - Settle: such a model watched in the client; a real `.anim` with keys past 1e16 would mean raising the limit.
- **An M2 sequence's bounds.** `player` (`assets/m2/m2.cpp` m2_pose)
  - Unknown: why about 2% of a reference data folder's poses (8,296 of 353,636) put a vertex outside the box the file
    gives their sequence. The worst stay out through the whole sequence, so they are likely props and geosets the
    sequence keeps hidden.
  - Now: posed as the client's bone code reads; the box is not used.
  - Settle: the geosets' visibility tracks, read with the colour and transparency tracks, then the check again.
- **An M2 plane or sphere particle's life seed.** `player` (`assets/m2/m2_particles.cpp` create)
  - Unknown: the client's plane and sphere emitters (CPlaneParticleEmitter::CreateParticle @0x009815C0,
    CSphereParticleEmitter::CreateParticle @0x00981950) do not set a new particle's life seed, so it keeps what the
    reused slot last held; whether that is intended, and how it shows, is not known.
  - Now: every particle gets its own random seed, so lives vary by the life variation as the base emitter's do.
  - Settle: an emitter with a life variation watched in the client.
- **M2 particle heads and tails.** `player` (`assets/m2/m2.h` M2ParticleFlags)
  - Unknown: the reference client's emitter setup, as reconstructed, takes flag 0x20000 as "draw a head" and 0x40000 as
    "draw a tail" (CM2Model's emitter setup, CParticleEmitter2::SetParticleStyle @0x00978D00). Another model viewer,
    given the same files, draws every particle as a head, so Holy_Precast_High_Base.m2's tail-only emitters show there
    as dots and a white cloud where they are tails here.
  - Now: as the reconstruction reads: 0x20000 heads, 0x40000 tails.
  - Settle: that spell's effect captured in the reference client itself.
- **An M2 model particle's tumble.** `player` (`assets/m2/m2_particles.cpp` create)
  - Unknown: the reconstruction of CParticleEmitter2::CreateParticle @0x009799C0 gives a particle drawn as a model a
    tumble about x from the tumble's least to its most, but about y and z (a random 0..1, plus 1) times the span, the
    least left out: up to twice as fast as the span. Whether that is the client or a misreading is not known.
  - Now: as the reconstruction reads. A reference data folder's model particles tumble about z alone (the ice wave's
    spans are a hundredth of a radian), so it decides only how fast a cone of cold's shards or a whirlwind turns.
  - Settle: the function's disassembly, or a whirlwind state watched in the client.
- **Where an M2 spell look's models stand.** `player` (`app/spell_particles.cpp` start_extra, `game/m2_effects.cpp`
  M2KitRun)
  - Unknown: where a reference look's kit's weapon and special points go on an EQ model, which has neither; whether a
    model should turn with its point's bone; what size a reference spell model should be for an EQ model.
  - Now: at EQ's spell points (head, chest, hands, mouth for breath), a weapon point at its hand, a special one at the
    chest, a point the model lacks at the feet; turned with the spawn's heading, not the bone (a pack tips a model
    that points down or up, as Cone of Cold's do, with `pitch`); at the SpellVisualEffectName row's scale times the
    stage's (1 when not given).
  - Settle: the looks watched on several races and sizes in the client.
- **When a spell kit's sound plays.** `player` (`app/sound_events.cpp` spell_cue, `game/m2_effects.cpp` m2_spell_sound)
  - Unknown: whether the reference client loops a precast kit's sound while the cast goes on, or plays it once; how
    loud and how far a kit's sound carries (SoundEntries' volume and distances).
  - Now: each kit's sound plays once, where the game's stage sound would, at a spawn's own sound's volume and reach;
    the precast kit's from the cast's start until it ends (its cast time, the landing, an interrupt or the next cast),
    then fades out over 0.2 s.
  - Settle: the client's kit sound playing traced (CSpellVisualKit's sound setup), or a cast heard in it.
- **Where a state look shows.** `player` (`app/spell_particles.cpp` update_states)
  - Unknown: which buffs of other spawns a stock server sends (only the target's, OP_TargetBuffs, is used), and
    whether the reference client's state kit restarts when a buff is refreshed.
  - Now: state looks on the player, its focused pet and its target only, for the player's own casts (by caster id
    or name), one a spell on a spawn, kept through a refresh; a look on the target ends when the target changes; a
    buff whose caster the server does not name shows none.
  - Settle: a server's buff packets for group members and other spawns traced.
- **A spell kit's extra models.** `player` (`assets/m2/m2_spells.cpp` SpellDbcTables::kit)
  - Unknown: where SpellVisualKitModelAttach's attachments other than a kit's slots (AttachSelectKit's 17, 19-25 and
    34) are on a spawn, and how its pitch and roll turn the model.
  - Now: such an attachment at the feet (m2spells' comment says so); the yaw used as the model's turn, the pitch and
    roll not used.
  - Settle: the client's kit setup for attached models traced (CGUnit_C's attachment ids for those numbers).
- **The alpha key's threshold.** `player` (`assets/m2/m2.cpp`)

  - Unknown: the alpha below which an M2's alpha-key texel (blend 1) is cut.
  - Now: Masked's, 0.5.
  - Settle: the original's alpha reference for that blend.
- **An M2 creature's size.** `player` (`assets/m2/m2_creatures.h` kM2ToEqScale)
  - Unknown: what scale makes a reference data folder's creature the size of EQ's model of the race.
  - Now: 3 times its size (an M2 human some 2 tall, an EQ one 6), times its rows' and the block's scales, then EQ's
    height rules for the spawn.
  - Settle: a few races side by side with their EQ models in the model viewer; then perhaps a scale a race.
- **M2 spell sizes.** `player` (`assets/m2/m2_models.h` kM2SpellToEqScale)
  - Unknown: what scale makes an archive folder's spell models the size EQ's own spell effects are on EQ's spawns.
  - Now: 10 times their size (the looks tried by eye needed it), and a kit's model offsets ten times as far, times
    the stage's `<stage>_scale`; a pack's `spell_scale` (m2/assets.txt) in place of the 10.
  - Settle: a few looks beside EQ's own effects of the same kind (a heal, a bolt, a nuke's landing) on the same
    spawn in the model viewer.
- **M2 item sizes.** `player` (`assets/m2/m2_models.h` kM2ItemToEqScale)
  - Unknown: what scale makes an archive folder's weapon or shield the size of EQ's items in EQ's hands.
  - Now: 2 times its size (every item tried by eye needed it), times the block's `scale`; a pack's `item_scale`
    (m2/assets.txt) in place of the 2.
  - Settle: a few of EQ's own weapons beside M2 ones of the same kind in the model viewer.
- **An M2 fallback held.** `player` (`assets/m2/m2_creatures.cpp` m2_choose_sequence)
  - Unknown: what `SequenceFallbackById` @0x00826350's modes 2 and 3 (a fallback reached through a row of flag 0x20)
    play: thought to hold the end or the start of the sequence.
  - Now: played forward; mode 1 (flag 0x10) plays it backwards.
  - Settle: what the reference client's callers do with the mode.
- **An M2 creature attacking while it moves.** `player` (`assets/m2/m2_creatures.cpp`)
  - Unknown: how the reference client splits an M2 body to attack over a run.
  - Now: every bone is in EQ's upper group, so a one-shot plays on the whole body and the legs stop under an attack.
  - Settle: the reference client's bone split; then the bones below the spine's key bone in the lower group.
- **An M2 creature's particles and ribbons.** `player` (`game/m2_effects.cpp` make_m2_spawn_effect,
  `app/actor_glows.cpp`)
  - Unknown: nothing; not done yet. The reference client animates an emitter's tracks on the sequence the model plays,
    the bone's own (an upper body's over the legs).
  - Now: they play the M2 sequence of the clip the spawn's whole body plays, at its time, blended from the clip it
    leaves; an upper-body clip over the legs is not followed. A creature out of view (as a held item's glow) emits
    nothing and its particles wait. Global sequences run on the effect's own clock.
  - Settle: with the bone split for attacks while moving (the row above), each emitter on its bone's group's clip.
- **An M2 creature's parts seen in one animation.** `player` (`assets/m2/m2_creatures.cpp`, `render/actor_renderer.cpp`
  prepare)
  - Unknown: nothing; not drawn yet. The reference client animates a batch's colour, alpha and texture motion on the
    root bone's sequence, blended into the next.
  - Now: each clip names the parts whose look it changes from the stand, and a spawn playing it, or blending out of
    it, gets surface records of its own, those parts sampled on the clip's sequence and mixed with the one it leaves
    (the rest share one set, on the stand's keys). Not followed yet:
    - an upper-body clip over the legs (the whole body's clip gives the look; `M2AnimateTrack` reads the root
      bone's);
    - a frame whose surface table (`kMaxActorSurfaces`) is full: a spawn past it shares its mesh's records, the
      stand's look.
  - Settle: measure the frame time of a crowd of walking creatures whose walk changes a part's look
    (`ActorRenderStats::own_surface_tables` counts the spawns with records of their own).
- **EQ's items in an M2 creature's hands.** `player` (`assets/m2/m2_creatures.cpp`)
  - Unknown: how an EQ item, made for EQ's grip bones, should turn in an M2 hand (attachments 1, 2 and 0 have a place
    and no turn).
  - Now: held in the model's own axes at the attachment, turned and moved by the race's grip keys
    (docs/m2-models.md "Grips"), which a pack chooses by eye; none given, not turned.
  - Settle: grips for common races in the docs' examples, once seen in game; a rule (a model's hand bone's axes, say)
    if one turns up that fits most models.
- **A new race on a server.** `player` (`game/race_models.h` rules_race, docs/m2-models.md "New races")
  - Unknown: whether every EQEmu path takes a race RoF2 has no row for (pets, `#race`, illusion spells; the spawn's
    `model` column and `#feature race` are checked), and what a stock RoF2 client names one (Hailstone: the pack's
    `name`, else "Race <n>").
  - Now: a new race is any number the race table has no row for; `like` gives it an EQ race's rules.
  - Settle: such an NPC on a test server, seen by a stock client and by Hailstone.
