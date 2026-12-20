# The content feed (client side)

An extension past RoF2, for servers built for Hailstone. The server sends the game data its admin edits (database strings, spells, base data, skill caps, zone names) over the files of the player's game folder, at login and while playing. The contract between the two sides is the server's `docs/hailstorm/content-feed.md`; this page says what the client does with it. Code: `src/net/content_feed_packets.h` (the packets), `src/net/content_feed.h` (the transfer and the cache), `src/net/game_connection_content.cpp` (the connection's side).

## When it is on

Only when the world's OP_HailstoneHandshake carried capability bit 0, `kCapContentFeed` ([login](login.md), "The Hailstone handshake"). The client sets the bit in its own hello, always. It decides at a login's first handshake and keeps the decision through zone changes (`GameConnection::content_feed()`), because the handshake is asked again at every zone change and is empty meanwhile.

A stock EQEmu world sends no handshake. The client then never sends OP_HailstoneContentRequest, ignores OP_HailstoneContent as it does any unknown opcode, and reads its files alone. A world that answers the handshake without the bit is treated the same. A later handshake without the bit (the server turned the feed off) stops further requests; what was applied stays for the session.

## Packets

Both opcodes are used on the world stream and the zone stream. Numbers are little-endian.

| Packet | Bytes |
|---|---|
| OP_HailstoneContentRequest **0x1440**, client to server, 36 bytes | `u32` magic `HSCQ`, `u16` format 1, `u16` flags 0, `u64` the set held, `u32` the version held, `u32` the version wanted (0 on a transfer's first request, then the transfer's `to`), `u32` first piece, `u32` piece count 1-16, `u32` 0 |
| OP_HailstoneContent **0x1441**, server to client, 40 bytes and a piece | `u32` magic `HSCF`, `u16` format 1, `u16` kind (1 piece, 2 notice, 3 restart, 4 current, 5 reset), `u64` set, `u32` from, `u32` to, `u32` piece, `u32` pieces, `u32` total size, `u32` raw size, then a piece's bytes (kind 1 only) or a reset's `u32` tables (kind 5 only) |

A piece is 32,768 bytes, the last one the rest. The pieces joined are a zlib stream of `raw size` bytes: `u32` magic `HSCB`, `u16` format 1, `u16` 0, `u64` set, `u32` from, `u32` to, `u32` count, then the records `{u8 domain, u8 op (1 upsert, 2 delete), u16 key length, key, u32 payload length, payload}`, sorted by domain.

What the client refuses, each as a whole:

- a packet with a wrong magic, format or kind, bytes after a header that has none, a reset with other than its 4 bytes, or a piece whose length is not the one `total size` and `piece` give;
- a transfer of more than 128 MiB inflated (`raw size`), or whose stream does not inflate to exactly `raw size` using every byte. The inflater grows its buffer only by what the stream produces, so a forged size allocates nothing;
- a body with a wrong magic or format, a count the bytes cannot hold or over 2,000,000 records (the client's own bound), a key that is empty, over 64 bytes or not ASCII digits and `:`, a payload over 60,000 bytes, an unknown op, a delete with a payload, records out of domain order, or bytes left over;
- a body whose set, `from` and `to` are not its header's, or that does not continue what the client holds (`from` 0, or the same set with `from` <= the held version <= `to`).

A refused transfer changes nothing and is fetched again from version 0.

## A transfer

`ContentFeed` runs one transfer on the stream it is given.

1. The first request asks for pieces 0-15 with `want` 0. The first piece's header names the transfer.
2. Further requests name it in `want` and ask for 16 pieces each (the last may be shorter). At most 32 pieces are asked for and not yet received.
3. With every piece in hand the transfer is joined, inflated, checked and handed to the connection.

| Reply | The client |
|---|---|
| current | ends the transfer; nothing to apply |
| restart, with the set the client named | starts again with `want` 0 |
| restart, with another set | drops the rows it held, and starts again with set 0, version 0 |
| a restart while the first request's answer is awaited that the set does not explain | ignores it: it answers a request of the transfer just given up |

Lost replies do not hang a login:

| Wait | Then |
|---|---|
| 5 s without an answer to the first request | asked again; after 3 tries the transfer fails |
| 3 s without any piece of the transfer | the pieces outstanding are asked again, each at most 5 times |
| 30 s without any piece of the transfer | the transfer fails |
| 5 restarts in one transfer | the transfer fails |

A failed transfer is logged (`content feed: ...; continuing with version N`) and the game goes on with what the cache and the files have. In a zone, the next notice starts another.

## When the client syncs

- **At a login** (not a zone change), on the world stream, as soon as the handshake arrives. `enter_world()` holds OP_EnterWorld until the transfer ends; the loading screen says "Updating game data" with the piece count. Usually the transfer is over before the player picks a character.
- **In a zone**, when a notice names a set or version the client does not hold. The transfer runs on the zone stream and is applied when it is whole; nothing is held up and nothing is shown. A notice that arrives during a transfer is looked at when that transfer ends.
- **At a zone change** nothing is asked on the world stream. A transfer under way on the old zone's stream is dropped; the new zone's notice at the zone-in starts one if anything was missed.

The world login's hello carries the version the client holds (`ClientHello::content_version`), also at zone changes.

## The cache

`servers/<profile>/content/feed.bin` ([layout](../layout.md)) holds the set id, the version and every fed row. A login without a saved server profile, and `playprobe` without `--content-cache`, keep the rows in memory for the session.

- Layout: `u32` magic `HSCC`, `u16` format 1, `u16` 0, `u64` set, `u32` version, `u32` row count, `u64` bytes of rows, `u32` CRC-32 of the 32 bytes before it and of the rows, `u32` 0; then per row `{u8 domain, u8 0, u16 key length, key, u32 payload length, payload}`.
- Only its 40-byte header is read at the start of a login, for the version the hello says. The rows are read at the first feed-mode handshake, and only when the header names the server's set. A world that sends no handshake, or one without the bit, never has them read. A file that is cut short, has bytes left over, fails the CRC or has another format is no cache. (One that only fails the CRC still had its header's version said in the hello, which the world logs and nothing more; the request that follows says version 0.)
- It is written after each applied transfer, whole, through the file thread (a temporary file renamed over the old one). Several clients of a box set share the folder; the last write wins.
- At the first feed-mode handshake a cache of the server's set is applied; one of another set, or any cache when the server names no set, is dropped.
- With a stock server only the file's header is read, at the login's start, and it is never written.

## Applying rows

On the main thread, inside packet handling. The files stay the base; fed rows lie over them.

| Domain | Key | Applied to | A deleted row |
|---|---|---|---|
| 1 strings | `<type>:<id>` | `EqStrings::set_db`, a layer over `dbstr_us.txt`'s rows | the file's text, or none |
| 2 spells | `<id>` | a copy of the spell table (`SpellTable::set_feed_line`), swapped in once per transfer. The line is read as `spells_us.txt`'s are, so the CRC OP_CastSpell carries is the file's for that line | the file's record, or the Unknown Spell |
| 3 base data | `<level>:<class>` | the connection's `GameTables`, in place | `BaseData.txt`'s row, or none |
| 4 skill caps | `<class>:<skill>` | the same, in place; levels past the row's count get cap 0 | `SkillCaps.txt`'s row |
| 5 zones | `<zone id>` | `game::set_zone_name_override`: short name, long name and expansion, answered before the compiled zone table by every lookup in `game/zone_names.h`. The flags stay the table's | the table's names, or unknown |
| 6 policy | `1` | nothing at once: the store holds it, and with capability bit 1 it is the server's policy (below) | the server sets no policy |
| 7 kit categories | `<category id>`, 1 to 31 | `GameConnection::kit_categories()`: the Fellowship window's campsite categories, in place of `Resources/campsitecategories.txt` while there is at least one. The payload is the label, 1 to 64 bytes with no NUL or line end (the server's own rule, so a label it applied is never dropped); another is skipped, and any other control character (a tab) is shown as a space. `kit_categories_serial()` moves with every change, and the window reads them again then, open or not | the category is gone; with none left, the file's categories |

- A change (`from` > 0) upserts and deletes row by row. A whole copy (`from` 0) puts every store back to its files and applies all rows.
- A row this build cannot read (a spell line that is not a spell record or names another id, a key that is not decimal numbers) is skipped with a warning; the rest of the transfer is applied. A record of a domain this build does not know is kept in the cache and skipped.
- `GameConnection::reload_game_files()` reads the files again and lays the fed rows over them again. In feed mode the strings read before are cleared first (`EqStrings::clear_files()`), so a row the files no longer have does not stay. Without the feed a reload reads over what is held, as before.
- Leaving the server (`disconnect()`, a new `start()`) takes the rows back.
- `GameConnection::content_revision()` changes whenever the spell table, the strings, the stat tables or the zone names may have changed. `game::zone_names_revision()` does the same for zone names alone. Caches made from them key on these.

The stats window's player is built from the connection's own tables (`stat_tables()`), and its spell lookup keeps the table it was built from alive (`spell_table_ptr()`), so a table swapped by a packet is not freed under it.

## The server policy (domain 6, capability bit 1)

Only when the world's handshake carried capability bit 1, `kCapPolicy` (the client always sets it in its hello); decided with the feed's bit at the login's first handshake, as bit 2 is (`GameConnection::server_policy()`). The server's contract is its `docs/hailstorm/hailstone-native.md`, change C1.

- **The policy.** Domain 6 has one row, key `1`: the server's `hs_client_policy` in `hailstone.cfg`'s form, which `plugin::parse_server_cfg` reads as it reads the file. `update_server_rules` (at the zone-in, as before) then takes the rules from it instead of the `hailstone.cfg` among the server's files: the files still say which scripts and plugins are the server's own, a listed `hailstone.cfg` is not read, and the fed policy never refuses the client (`[client] deny` is the file's; Hailstorm turns an old build away at character select). A store without the row is a server that sets no policy, as one without a `hailstone.cfg`, only once this login's server has confirmed the store's version (its handshake or a zone notice named the version held, or a transfer applied or found it current): the store cannot tell a deleted row from one it never received, such as a cache written before the server fed domain 6. Until then (the first transfer failed, with or without a cache) a store without the row leaves the files to decide, with a warning in the log, rather than holding the player out; a row the store holds, even from the cache, is the policy. `GameConnection::server_policy_fed()` says which it was. `[assets] player` follows the same rules (`net::server_asset_only`).
- **Live.** After each transfer (applied, current or failed) and each confirmation of the store's version, the store's policy is compared with the one the rules were made from; when it differs (a change, a delete, the first transfer after a failed one, or a new content set whose transfer failed) the rules are made again and `server_rules_serial()` moves, so scripts, plugins, the map and the options follow without a zone change. Before the zone-in has made the rules, the zone-in reads the store itself.
- **The session.** OP_HailstoneSession ([RoF2 packets](rof2-packets.md), "Hailstone session") replaces the answer to OP_HailstoneSettingsRequest, which is never sent. The status it carries gates GM command rules and holds for the session (also through zone changes) until the next one; the settings reply's lapses after 60 s. A Server Management window paused for a zone change waits 10 s from the zone-in for the new zone's OP_HailstoneSession, as it waits for the settings reply. A later handshake without the bit (a world restarted with the feed off) turns the server policy off for the rest of the session: the rules are made again from the server's files at once, and the status is a stock server's again (dropped at the zone change, asked of the zone).
- **Not changed.** The rules before the zone-in (provisional, `net::cached_server_rules`) are still the last login's `hailstone.cfg`; a Hailstorm admin keeps that file current with `policy:export --client`, as it is also the policy of clients without the bit. The Server Management window (0x143a / 0x143b) is offered and used as before; its offer comes from OP_HailstoneSession's bit 1.

Without bit 1 (a stock EQEmu server, an older Hailstorm, or a world with the feed off) a domain-6 row is carried and ignored, the `hailstone.cfg` among the server's files is the policy, and the settings are asked for as before.

## The live AA table (reset, kind 5)

Only when the world's handshake carried capability bit 2, `kCapLiveTables` (the client always sets it in its hello). It is decided with the feed's bit at the login's first handshake, and a later handshake without it turns it off; it does not need bit 0. The server's contract is its `docs/hailstorm/content-registry.md`, section 10.

A Hailstorm zone sends a reset when an applied change disabled an AA or changed which classes see it: the 40-byte header with the server's `set` and version in `to` (the other fields 0), then `u32` tables. Bit 0 is the AA table; other bits are ignored. The client clears the AA table (`AltAdvState::table`, what OP_SendAATable fills) and takes the OP_SendAATable packets the zone sends after it, so a rank the server no longer has leaves the AA window at once instead of at the next login. The owned ranks, the points and the reuse timers are the character's and stay. The reset is not part of a transfer and asks for nothing.

The refill has no end marker, and the zone sends it over several ticks, so a zone change or a lost link can cut it short (the old zone's queue goes with its link). The client therefore marks the table after a reset (`GameConnection::aa_table_refill()`): the next zone-in drops what it holds and asks that zone for the whole table with OP_SendAATable, which RoF2 otherwise asks for only when the table is empty. A refill that did finish costs one more full table at the next zone-in. A logout or lost session with the mark set drops the table, so the next login asks for it whole too.

Without bit 2 (a stock EQEmu server, or a Hailstorm server that does not offer it) a reset is ignored, and the AA table is RoF2's: filled once, a known rank id replaced, nothing removed.

## Not done

- OP_ZoneEntry still sends the checksums of the game folder's `spells_us.txt`, and the world login the checksums of `SkillCaps.txt` and `BaseData.txt`. The server ignores them for a feed client.
- Fed spell ids are not limited to 45000 by the client; the server limits them.
- Not checked: whether any window keeps text made from a zone's name (the map's zone finder, a cached HUD window) past a change. Lookups go through `game/zone_names.h` and see the new name; nothing was rekeyed on `zone_names_revision()` by this change.

## Testing

- `tests/net_packets_test.cpp`: the layouts above, byte for byte.
- `tests/content_feed_test.cpp`: the transfer against a server in memory (whole copy, change, restart, current, set change, damaged transfer, lost and repeated pieces, no answer), the cache file, the rows over each store, and connections to the mock server with and without the capability bit; the AA table's reset with bit 2, with bit 2 alone, and ignored with the feed alone and with a stock world; a refill cut short by a zone change and made whole by the next zone, and the table dropped at a logout during a refill; the server policy with bit 1 (fed, changed live, deleted, kept through a zone change, the listed `hailstone.cfg` unread and its `[client] deny` not applied), without bit 1 (the file, a domain-6 row ignored), with bit 1 and nothing fed (the file, then the fed policy once a transfer comes), a cache without domain 6 whose first transfer failed (the file, not "no policy") and a current cache without it (no policy), and a later world without bit 1 (back to the file, the status asked for); Hailstorm's policy test vectors (`tests/data/policy/`) read by `parse_server_cfg` to the same rules as their `.cfg`.
- `tests/session_packets_test.cpp`: OP_HailstoneSession's layout and what is refused; with bit 1 the status from world and zone holds two minutes without OP_HailstoneSettingsRequest, and a new one replaces it; without bit 1 the opcode is ignored and the status lapses as before; with bit 1 a Server Management draft paused for a zone change survives until the new zone's OP_HailstoneSession and reopens.
- Live: `playprobe --quest` has `expect-policy`, `expect-no-policy`, `expect-rule` (which says where the rules came from) and `expect-account-status` for the policy and the session, `expect-aa-cost` and `expect-no-aa` for the AA table, `expect-content-version`, `expect-spell-name`, `expect-dbstr`, `expect-zone-name`, `expect-base-hp` and `expect-skill-cap` (`tools/quest_probe.h`).
