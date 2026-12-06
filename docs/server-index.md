# Find servers: the server index

The login screen's **Find servers** lists public EQEmu servers, so a player can add one without typing its address.
The list is the server index: a signed file in its own repository,
[projecthailstone/hailstone-server-index](https://github.com/projecthailstone/hailstone-server-index). The client names
no server. Every listing comes from that file.

Bastion builds verify the server index with the same upstream public key used for the add-on index. The launcher
uses the dedicated Bastion key for core updates.

This is a Hailstone feature with no counterpart in the original client. It changes nothing about how a login works.
A listed server is reached exactly as one typed by hand, over RoF2, and a stock EQEmu server needs nothing to be listed.

## What the player sees

**Where.** The list appears in three packs and in the first-start setup:

- **Modern pack:** the Servers card has two tabs, **My servers** (the saved servers, as before) and **Find servers**.
  **Find a server...** in the top bar's server list opens the second tab.
- **Gamepad pack:** **Find a server** at the end of the server list opens a page of its own.
- **The client's own ImGui screen:** **Find...** beside New and Delete opens a window.
- **First-start setup:** the server step shows the list above the address fields. The Modern pack shows it as rows to
  click. The Gamepad pack shows a button that opens the page. Picking a server adds it and goes on to the account
  step.

**Each listing** is a compact card: its name, a tag (in your servers, needs an add-on, moved) and its description.
In the Modern pack a click on the card's row opens the rest of it, and another click closes it. In the Gamepad pack a
press opens its actions. The rest shows:

- its address and port;
- its links: Discord and website, when it has them;
- its add-ons. Each one says whether it is **required** or **recommended**, and whether the player has it: installed,
  not installed (with **Install**), or not in the add-on store. Hovering one shows what it is, the description from
  its manifest (the Gamepad pack shows it under the add-on). Find servers fetches the add-on store's list for this,
  once a run, as the store does when it opens.
- **Install all**, when two or more of its add-ons are not installed: their install cards one after another,
  required ones first.

The list is in alphabetical order, with no featured places.

**Search.** A search box above the list (in the Gamepad pack, **Search servers**, or Y, with the on-screen keys)
keeps the listings whose name, description or address hold every word typed, in any case.

**Install cards stay on Find servers.** **Install**, **Install all** and **Add and install add-ons** show each install
card on the Find servers screen, in the list's place, and the list comes back once the card is answered. The player
does not leave the list to install a server's add-ons. In the client's own ImGui screen the card opens in the
Add-ons window beside it.

**Add** saves the listing as a server, the same as one typed in, and picks it as the server to play on. The saved
server keeps the listing's id (`index` in its `server.ini`).

- When the listing requires add-ons the player does not have, the button says **Add and install add-ons**. The first
  one's install card comes up, and the next card follows that one, as dependencies are offered (docs/addons.md
  "Dependencies"). The Modern pack goes to **My servers** once the cards are answered.
- Each card is held to the add-on index's name and key for it, as a suggestion's card is.
- Nothing is installed without the player pressing Install on its card, with the usual permission approvals.
- Recommended add-ons are not offered by Add. Their own **Install**, or **Install all**, opens their card. A
  recommended add-on's card says the server names it, not that it requires it.

**A listing already saved** (added from here, or typed in by hand with the same address and port) says it is in the
player's servers. Its button picks it.

**A server that moved.** When the index gives a listing a new address or port, a server added from it says **This
server moved**, with **Use the new address**.

- The saved server changes only when the player presses that. Its name, accounts and other settings stay.
- A server typed in by hand is matched by its address, so it never moves with the list.
- A wrong or tampered entry in the index can never point a saved server somewhere else without the player's word.

**What the list is not.** It is advisory. What a server enforces is still its own `hailstone.cfg` (docs/plugins.md
"Opt-in add-on policies"), read at login:

- A server that requires an add-on the list does not name still shows "Required to play on this server".
- An add-on the list calls required that the server does not require still lets the player in.

The list lets a player install add-ons before the first login instead of after it.

## How the list is fetched

- **Signed** with the add-on index key. An index that does not check is
  not used.
- **Fetched** by the add-on manager's worker at start, at most every `addons.check_hours`, from
  `https://raw.githubusercontent.com/projecthailstone/hailstone-server-index/HEAD/hailstone-server-index.txt` (CMake
  `HAILSTONE_SERVER_INDEX`).
  - Kept in `server-index.txt` in the data folder, with the time of the last check in `server-index-checked.txt`.
  - The kept copy is checked again when read.
  - **Refresh the list** fetches it at once.
- **Serial:** a fetched index with a lower serial than the kept one, or with none once the kept one has one, is
  refused, and the kept one stays (`addon_index_older`). An older signed index cannot bring back a server that a
  later one took out.
- **At most 256 KiB** and 1000 servers.
- **Privacy.** The client fetches from GitHub alone. It never contacts the listed servers to ask whether they are up
  or how many play, which would show the player's address to every one of them.
- **Not fetched** on test runs, in a box set's other windows, or without HTTPS. The list then says why.

## The file

`hailstone-server-index.txt` is plain text, one record per line (`core/server_index.h`):

```
hailstone-server-index 1
serial  <n>
server  <id> <host> <port>
name    <id> <text>
desc    <id> <text>
discord <id> <https url>
web     <id> <https url>
addon   <id> <add-on name> required|recommended
signature <128 hex digits>
```

| Record | Meaning |
|---|---|
| `serial` | Optional, once. `hailstone_sign sign` writes the time it signs. |
| `server` | A listing. `id` is 1 to 32 of `a`-`z`, `0`-`9` and `-`, starting with a letter or digit, and never changes. `host` is the login server's address (letters, digits, `-` and `.`). `port` is 1 to 65535. |
| `name` | What the list shows, 1 to 64 bytes. Once per server, required. |
| `desc` | A short description, 1 to 200 characters. Once per server, required. |
| `discord`, `web` | Optional, once each. Must be an `https://` link of at most 200 bytes. |
| `addon` | An add-on the server needs (`required`) or can use (`recommended`), by its name in the add-on index (docs/addons.md "The add-on index"), which supplies its repository and signing key. At most 16 per server. |
| `signature` | The index key's signature over every byte before it. |

- A record naming a server comes after that server's own line.
- Lines starting with `#` are comments.
- Records the client does not know are skipped, for later versions.
- A known record that does not parse refuses the whole index, as does a server with no name or description.
- An `addon` that the add-on index does not list shows as "not in the add-on store", with nothing to install.

The index's repository has the file, its README (how a server gets listed), `tools/check_index.py` (every rule above,
plus checks the client does not make: one listing per address and port, no private addresses, each add-on in the
add-on index) and `tools/sign.sh`, which runs the check, then `hailstone_sign sign` (it writes the serial) and
`hailstone_sign verify <key> hailstone-server-index.txt` (it lists the servers, its serial first).

## Settings (`hailstone.ini`)

| Key | Default | |
|---|---|---|
| `servers.index` | the build's (CMake `HAILSTONE_SERVER_INDEX`) | the server index's address on GitHub's hosts, signed with the add-on index key |

`addons.check_hours` also paces the server index.

For screenshots: `test.login=find` in `ui/settings/<pack>.txt` opens Find servers as the login screen first appears.

## Code

| | |
|---|---|
| `core/server_index.*` | the file |
| `core/server_profile.*` | `ServerProfile::index_id`, `index` in `server.ini` |
| `app/server_finder.*` | the listings against the saved servers and the add-ons the player has; the server Add saves |
| `app/addon_manager.*` | `refresh_server_index` (fetch, cache, serial); `inspect_for` (the required add-ons' cards, one after another) |
| `app/client_app_server_index.cpp` | the view and the actions |
| `ui/dev_screens.*` | `ServerIndexView`, `add_login_profile`, `move_login_profile`, the ImGui window |
| `app/lua_ui_pregame.cpp` | `view.serverIndex`, `hs.LoginDo("serverIndexAdd" \| "serverIndexMove" \| "serverIndexAddon" \| "serverIndexOpen" \| "serverIndexRefresh")` |
| `ui/modern/login.lua`, `ui/gamepad/login.lua` | the tab, the page and the setup's list |

## Tests and what is not checked

Tests: `tests/server_index_test.cpp` (the file, the finder, the manager's fetch, cache and serial against GitHub in
memory, the add-on cards one after another), `tests/dev_ui_test.cpp` (Add and the new address),
`tests/lua_ui_pregame_test.cpp` (the view and its actions), `tests/ui_pack_windows2_test.cpp` (each pack draws it).

Not checked yet:

- **The live list.** Not yet fetched from the real repository by a released client.
- **A live login through a listed server.** Not yet tried.
- **Listing policy.** Who can be listed, and what takes a server off, are still to be decided. Until then the
  maintainers decide case by case.
