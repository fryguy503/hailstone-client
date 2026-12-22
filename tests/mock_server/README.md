# Mock EQEmu server (offline integration tests)

An in-process EQEmu stand-in for tests that drive a real `LoginClient`, `GameConnection` or `Session`. Loopback only: no game files, no server, no network beyond `127.0.0.1`. It runs in the normal `hailstone_tests` binary (`tests/mock_*_test.cpp`, about 4 s together).

| File | What it is |
|---|---|
| `soe_endpoint.{h,cpp}` | The server end of one UDP session, built on the client's own codec (`net/session_codec.h`). See below. |
| `mock_eqemu.{h,cpp}` | The scripts for login, world and zone, plus triggers for gameplay traffic. See below. |
| `profile_builder.{h,cpp}` | OP_PlayerProfile bytes (the client has no encoder for it). Shared with `net_packets_test.cpp`. |
| `harness.h` | `Rig`: a `GameConnection` and a `MockEqServer` driven from one loop, and `pump()`. |

`soe_endpoint` covers:

- the session handshake, CRC and the compression/XOR passes;
- acks as EQEmu sends them: cumulative, out of order, and again for a duplicate;
- OP_Packet/OP_Fragment/OP_Combined in both directions, unreliable packets, keepalive and disconnect.

It does nothing by itself; `poll()` receives.

`mock_eqemu` scripts:

- login: handshake, DES login, server list, play;
- world: auth, guild list, character list, enter world, zone server info, zoning re-auth;
- zone: profile, own spawn, spawns, time, inventory, weather, new zone; then zone points, AA stats, the zone-in echoes;
- triggers for gameplay traffic: chat, spawn add/remove/move, HP, items, zone requests.

Packets are made with the client's own `encode()` where it has one ("server direction, for tests"), so a layout bug shared with the encoder would not show here; `net_packets_test.cpp` pins those layouts byte for byte. The rest are built from `docs/protocol/rof2-packets.md`.

## The program

`hailstone_mock_server` (`mock_server_main.cpp`, built beside `hailstone_tests`, never released) runs the mock on its
own, to check a box set and the display by hand without a real server or account:

```sh
build/hailstone_mock_server --zone poknowledge --character Mockbox,Mockalt
```

- Add a server at `127.0.0.1:15998` (`--port`) on the login screen; every account and password is let in, and each
  lists the `--character` names.
- The character stands in `--zone` at `--at X,Y,Z` (the server's x, y, z; `/loc` prints y, x, z). Without it, at a floor
  near the zone's middle found in the game folder's collision (`--game-dir`, else `EQ_GAME_DIR`): the highest one
  inside the world (the zone's own in-world test, which a roof or a wall's top is not) with room to stand and out of
  water, lava and zone lines; or at 0, 0, 0. The
  safe point a real server sends is its database's (EQEmu's zone table); no client file has it.
- A few NPCs wander near it (`--npcs`), and a chat line comes every `--chat-every` seconds: say, ooc, shout, auction,
  a tell and group in turn. The NPCs are targetable by hotkey, as EQEmu sends ordinary NPCs, so Tab cycles them.
- The characters are of `--class` (default 2, a cleric: the profile memorizes Minor Healing in the first gem and has it
  in the book). A cast is answered after the spell's cast time from the game folder's spells_us.txt (3 s without one;
  `MockConfig::cast_reply`, which the tests leave unset: no answer) as EQEmu answers it: the spell lands (two
  OP_Actions from the caster to its target, flag 0 then 4: the first plays the casting animation), then
  OP_ManaChange ends the cast. Minor Healing wants a target: F1 first. Gem 2 holds Strike (14), a nuke: unlike a
  heal it needs its target in sight, so a cast at an NPC behind a wall is refused ("You cannot see your target").
  `--spell ID` adds more to the book and the next gems (`MockCharacter::spells`; the tests' default is Minor Healing
  alone).
- Every character carries the same made-up things: leather starter gear and a short sword worn (its model shows them:
  the own spawn's equipment is filled from the worn items, as a server fills it), a backpack and a small bag with a
  few things in each (stacks among them, to split), and rations and water in the general slots, each with the stock item's icon and model. Item moves are not
  answered, as EQEmu does not answer one that works, but followed: a drop (the empty OP_GroundSpawn) puts the
  cursor's item on the ground at the character's feet (EQEmu's `Client::DropItem`), and a click on it
  (OP_ClickObject) takes it away and back onto the cursor (`Object::HandleClick`: an item packet of type 0x67).
- Item previews: Alt + right click on an item (OP_ItemPreviewRequest) is answered on the same opcode with the item, as
  EQEmu's `Client::Handle_OP_ItemPreview`, so the object preview window shows it. EQEmu looks the id up in its item
  table; the mock has none and answers only for an item the character holds (or one on the ground). Other preview
  windows need nothing from the server: `/bodytint` (the armour dye preview), and `/facepick` (Set Appearance: the
  profile's expansions include Luclin and Planes of Power, and the race needs a Luclin model in the game folder).
- Doors: `--door MODEL`, once per door, places a door of that model of the zone's own objects in a row 12 north of the
  character (North Qeynos has DOOR1 and DOOR2: `--zone qeynos2 --door DOOR1 --door DOOR2`; PoK has none). Each is a
  plain door (no lock, key or script): a click (OP_ClickDoor) opens it, the next closes it (OP_MoveDoor 2 / 3, as
  EQEmu's `Doors::HandleClick` answers a plain door). `MockZone::doors` is the tests' way to the same.
- A zone `/who` (OP_WhoAllRequest) is answered with the character alone.
- The extended target window has five slots (`MockConfig::xtarget_slots`: an empty list sent at zone-in). A slot set to a
  player or NPC by name (`/xtarget set 1 Mock_Guard1`, the window's "set current target") takes that spawn; any
  other request, a role or a name not in the zone, comes back empty. The mock picks no haters: auto hater slots stay
  empty.
- `/report` (OP_Report) is kept (`MockEqServer::reports`) and printed on the console: `mock: report: player|reporter|`
  then the chat windows' last lines.
- An OP_Animation (an emote's, /wave) is echoed back to the client, as EQEmu's `Mob::DoAnim` sends it to the clients
  close by, the sender too: a client plays its own emotes from the echo.
- Its console takes `goto X Y Z` (a move in the zone, as a GM's `#goto`: OP_RequestClientZoneChange for the zone the
  character is in), `zone NAME [X Y Z]`, `where`, `say`/`tell`/`ooc TEXT`, `chat S` and `quit`.
- One client at a time (each server holds one session), and one mock per machine: the client always looks for the
  world server at port 9000 (`net::kWorldPort`, as RoF2 does), so the mock's world listens there, and a real server's
  world on the same machine is in its way. So one box at a time for now.
- What the tests' scripts do not answer, it does not either ("Not scripted" below): no merchants, locked or scripted
  doors, combat or chat server. The NPCs move in steps (positions alone, no velocity).

## Faults are scripted, not random

- `script_outgoing({Fate::Drop, Fate::Duplicate, Fate::Hold, ...})` decides what happens to the next datagrams the server sends.
- `release_held(reverse)` delivers the held ones.
- `script_incoming(...)` does the same for the client's datagrams that carry a reliable packet.
- `drop_next_acks(n)` loses the server's acks.

The server's own resends are explicit (`resend_unacked()`), as is every wait. Tests pump until a condition holds; a 10 s deadline only catches a hang. Where something must *not* happen, a test sends a marker packet behind the one under test, because reliable delivery is in order.

## Timers

`GameConnection` reads `std::chrono::steady_clock` directly for most timers; a few, and `Session`, follow `SessionOptions::clock` when it is set.

`tests/manual_clock.h`'s `ManualClock` follows the steady clock until `hold()`, then moves only by `advance()`. The idle-timeout tests use it so a descheduled test thread cannot let the link die.

`ConnectionOptions::session` (`SessionOptions`) shortens the session timers (multi-buffer hold, service pass, resend adjust, idle and connect timeouts); `harness.h`'s `quick_options()` does this, and one test keeps the defaults.

Still wall clock:

- the 280 ms position interval (the cadence test runs ~1 s);
- the 500 ms zone-change retry.

Not covered offline:

- the camp's 30 s timer and its OP_Logout;
- the 180 s zone-change wait;
- the 30 s stat request;
- the default 180 s idle timeout at its real length (a held `ManualClock` covers it in `mock_session_test.cpp`; the GameConnection tests use a shortened limit).

## Not scripted

OP_SendMembership(+Details), tributes, OP_XTargetResponse at zone-in, tradeskill containers and other ground objects, character creation, mail, and the chat server's own protocol (the `ucs` socket only records what arrives).
