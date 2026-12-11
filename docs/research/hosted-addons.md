# Hosted add-ons (design draft)

Status: the install side is implemented (docs/addons.md "Hosted add-ons" is the behaviour): the manifest records,
the managed-assembly check, the unpack, install, update and removal rules, the card's host check and warning, and
`tools/make_addon.py`, and the SDK's `hosted_addon_status` / `hosted_addon_running` with the Enabled switch
(Running, below; HSMono asks before each load), and the card offering the host first. HSMono loads scripts from `apps/<name>/` and keeps their per-character copies in
`characters/<character>/`, and E3Next finds its `libs/` beside its originals. The first user is E3Next on HSMono.

A hosted add-on is an add-on that runs inside another add-on, its host, and is installed into a folder the host
offers. The first case is a .NET script for HSMono (E3Next), which HSMono loads from
`plugins/hsmono/apps/<name>/`. No existing kind (docs/addons.md) can do this:

- each kind installs into a fixed root of its own (`scripts/lua/`, `plugins/`, `tools/`, `upscalers/`, `ui-addons/`),
  never into another add-on's folder;
- every kind refuses `.dll` files, except a plugin's single library at its top (`net::server_file_destination`,
  `unpack_addon`), and a .NET script is mostly `.dll` files;
- a file put inside another add-on's folder by hand counts as the player's, so the host's updates and removal would
  ignore it.

The name `extension` is already taken (docs/extensions.md: compiled-in engine parts), so the kind is `hosted`.

## The example

| | |
|---|---|
| host | `hsmono`, a plugin add-on: `plugins/hsmono/HSMono.{dll,so}`, `hsmono.ini` |
| hosted | `e3`, a hosted add-on: `plugins/hsmono/apps/e3/` (E3.dll, its managed libraries, `.config` and data files; `libs/64bit/sqlite3.dll` on Windows) |
| E3's settings | `<data dir>/scripts/config/e3/` (`${MacroQuest.Path[config]}` plus `e3`), which E3 creates at its first start, except `doors.ini` (below) |

## Manifests

### The host offers a slot

The host's own manifest names each folder it accepts hosted add-ons into, and what they may hold:

```
hailstone-addon 1
name hsmono
kind plugin
...
hosts apps managed,native
```

| Record | |
|---|---|
| `hosts <slot> <what>` | optional, at most 4: hosted add-ons go in `plugins/<host>/<slot>/<name>/`. `<slot>` follows the add-on name rules. `<what>` is a comma list from `managed` (.NET assemblies, `.dll`) and `native` (libraries for this platform, in `libs/` only) |

Only a plugin may have `hosts`. The client never names HSMono: any plugin can be a host by offering a slot.

### The hosted add-on names its host

```
hailstone-addon 1
name e3
kind hosted
host hsmono 10.2.0 projecthailstone/hailstone-hsmono
slot apps
version 4.1.0
min_client 0.9.0
caps none
package windows-x64 ... e3-4.1.0-windows-x64.zip
package any ... e3-4.1.0-any.zip
key ...
signature ...
```

| Record | |
|---|---|
| `kind hosted` | an older Hailstone refuses it ("the kind is script, plugin, tool, upscaler or ui"), which is the safe answer |
| `host <name> [<version>] [<source>]` | required, once. It works like `requires` (docs/addons.md "Dependencies"): the install card offers the host first, the index's entry before the source. It also counts as a `requires`, so the add-on waits while the host does not run |
| `slot <slot>` | required: one of the host's `hosts` slots |
| `caps none` | required. A hosted add-on runs with its host's ceiling (below) |
| `package` | a platform's own package when there is one, else `any`. This is new: today a kind takes either `any` or per-platform packages. E3 needs `windows-x64` for `sqlite3.dll` and `any` elsewhere, where Mono maps `sqlite3` to the system's `libsqlite3.so.0` |

`requires` and `wants` work as they do for scripts and plugins, and a hosted add-on counts as a running add-on for
another's `requires` while its host has it loaded (below).

## What a hosted package may hold

Everything is checked before anything is written, as for the other kinds (docs/addons.md "What is checked").

| File | Allowed when |
|---|---|
| `*.{dll,so,dylib}` | each one is sorted by its header (new check in `core/binary_header`), not by its folder: |
| ... managed | a PE image with a CLI header (COM descriptor data directory, entry 14) that is IL only. The slot must allow `managed`. Any package (`any` too), anywhere in it |
| ... native | anything else (`sqlite3.dll`, a C++/CLI mixed-mode assembly). The slot must allow `native`, the package must be this platform's (never `any`), and the header must be a shared library for this platform's system and architecture, as for a plugin's library. Anywhere in the package (E3 keeps its own in `libs/<bits>/`) |
| `.exe`, scripts, Lua and the rest of `kRefused` | never. E3's Windows helpers (E3Discord, E3NextUI, E3NextConfigEditor, E3NextProxy, the systray) stay out of the Hailstone package. E3 already skips the systray under Hailstone |
| anything else | as data (`.config`, `.pdb`, `.png`, `.xml`, `.zip` ...), under the usual zip and name checks |

Limits are a plugin's (4096 files, 512 MiB unpacked). Nothing is loaded or run at the install.

## Where files go, and who owns them

- **Installed to** `plugins/<host>/<slot>/<name>/`, with a record of its own in `installed.txt` (kind `hosted`, host,
  slot, files and hashes, key) and a row of its own in My add-ons.
- **The host's updates** already replace only the files the host shipped. Two additions:
  - a host update must not ship files under a slot folder that a hosted add-on owns;
  - a host update that drops a `hosts` slot still in use waits, and its row says which hosted add-ons use it.
- **Removing the host** waits until its hosted add-ons are removed, and says which (implemented this way rather than
  removing them with it, so nothing goes that the player did not pick). Leaving them without their host would leave
  files nothing loads.
- **The player's files** in the folder stay, as for every kind: what the host writes there (HSMono's per-character
  copies), logs, and
  anything a hand install left (moved to `addons/kept-<time>/<name>/` if the package ships a file of that name).
- **A hand-installed copy** (`plugins/hsmono/apps/e3/` holding `E3.dll` that no add-on installed) blocks the name
  the way a hand-installed plugin does, so the player decides. It shows under In your folders.
- **Servers** cannot send hosted add-ons: `server_file_destination` refuses `.dll` below a plugin folder already, and
  this design does not change that.

## Trust and capabilities

- A hosted add-on's code runs inside its host: its permissions are the host's ceiling (the server's `player_caps` ∩
  what the host's manifest declared). The card says so, and lists the host's permissions, not `none`:
  "Runs inside HSMono, with what HSMono may do: read the game state, cast spells ...".
- The card also carries the plugin warning: managed and native code inside a host can call the system directly, so
  its permissions limit what it does through Hailstone, not what it can do on the computer.
- Signatures, pinned keys, removal requests and auto-update work as for every add-on.
- Server policies (docs/plugins.md "Opt-in add-on policies") match a hosted add-on by its repository, like any other.

## Running

The client does not load a hosted add-on; the host does (`/mono load e3`). So the host asks the client before it
loads one, through a new host function:

```c
/* ABI 4 addition: test HAILSTONE_HOST_HAS(host, hosted_addon_status) first.
 * The state of the hosted add-on `name` in this plugin's `slot`: 0 not installed by the manager (a hand install:
 * the host decides, as today), 1 may load, 2 must not load (its record is unreadable, a requires is unmet, the
 * player switched it off, or the server's policy refuses it). why gets the reason for 2. */
int (*hosted_addon_status)(void* host, const char* slot, const char* name, char* why, size_t why_size);
/* The host reports a hosted add-on loaded (1) or unloaded (0), so it counts as running for requires and
 * addon_version, and its dependants start or stop. */
void (*hosted_addon_running)(void* host, const char* slot, const char* name, int running);
```

- `app/addon_hosted` keeps what each host reported through `hosted_addon_running`, and Automation counts it as
  running while that host is loaded. When the host unloads, every hosted add-on it reported is no longer running.
  `app/addon_dependency_gate` takes hosted records for their `requires` and version, and answers the host's question
  without putting it among the waiting (`unmet_now`): the host asks again at each load.
- A hosted add-on whose dependency stops while it runs cannot be stopped by the client: it says so once.
- **Enabled** in My add-ons applies to a hosted add-on, and `hosted_addon_status` honours it.
- A hand-installed copy (status 0) loads as it does today, so a developer's build folder keeps working.

## HSMono changes

1. **Offer the slot:** load scripts from `apps/<name>/` (done; MQ2Mono's `macros/`) and say `hosts apps managed,native` in its manifest, and a release as a plugin add-on
   (`HSMono` library at the top, `hsmono.ini`). Its `libs/` folder (E3's `sqlite3.dll`, which HSMono never used) is
   removed and the library moves into E3's package, so the existing plugin check accepts HSMono unchanged.
2. **Per-character copies go to `<script>/characters/<character>/`**, not `<script>/<character>/`
   (`app_domains.cpp`, `LoadScript` and the `ShadowCopy` comment). Today a character named `libs` (or any name a
   package ships as a folder) would collide with the script's own folders. ShadowCopy copies files only, never
   subfolders, so `libs/` is not copied: the script finds it beside its originals (E3 change below).
   - Old `<script>/<character>/` copies are left alone, since they are the player's files. A log line can say they
     can be deleted.
   - `characters` is HSMono's own convention: the client neither reserves nor checks it.
3. **Ask before loading:** call `hosted_addon_status("apps", name)` in `LoadScript` when the host has it, and
   report load and unload through `hosted_addon_running`.

## E3Next changes

1. **`SetupLibPaths()`** (E3.cs, done): under Hailstone, E3's folder is two up from a copy in
   `characters/<character>/`, else the loaded assembly's own folder, and the native libraries are in its
   `libs/<64bit|32bit>/`. It names no parent folder (not `apps`, not MQ2Mono's `macros`), so HSMono can rename the
   folder it keeps scripts in without E3. No fallback to `<hsmono>/libs/`: HSMono never uses sqlite, a plugin add-on
   cannot ship a `libs/` folder, and that folder is removed.
2. **`doors.ini`** (done): `DoorDataFile.LoadData()` read it with no existence check, from `Movement_Init` at
   startup. It is now written from an embedded default when missing, as `Spell Aliases.ini` is. Everything else in `scripts/config/e3/` E3 already creates with its defaults, so
   the add-on needs no "default config" mechanism.
3. **A Hailstone release:** `hailstone-addon.txt` with `kind hosted`, `host hsmono`, `slot apps`. A `windows-x64`
   zip holds the managed files plus `libs/64bit/sqlite3.dll`; an `any` zip holds the managed files only. Neither holds
   the `.exe` helpers. Built with `tools/make_addon.py --kind hosted --host hsmono --slot apps`.

Mono.Data.Sqlite is not shipped. It comes with Mono's own class libraries: on Arch's `mono`, and Debian/Ubuntu's
`mono-complete` (in `libmono-sqlite4.0-cil`, which a bare `mono-runtime` lacks), and the Windows Mono install. Its
native side, `libsqlite3.so.0`, is a separate system package on Linux. Nearly every desktop has it, but it is not
guaranteed, so E3's sqlite error message should name both.

## Client changes, in order

1. `core/addon_manifest`: `kind hosted`, the `host`, `slot` and `hosts` records, the platform package falling back
   to `any`; fuzz list and manifest tests.
2. `core/binary_header`: recognise a managed (IL only) PE image; tests with small hand-made headers.
3. `app/addon_install`: `unpack_hosted` (the table above), the destination `plugins/<host>/<slot>/<name>/`, the
   host-update and host-removal rules, `installed.txt` fields; install tests.
4. `app/addon_manager`, `app/client_app_addons.cpp`, `app/lua_ui_pregame.cpp`, both packs' login panels and
   `dev_screens.cpp`: the card's host line and inherited permissions, the row, Remove's list.
5. SDK: `hosted_addon_status`, `hosted_addon_running`; docs/plugins.md; `app/addon_dependency_gate`.
6. `tools/make_addon.py --kind hosted --host --slot`, with its tests.
7. Docs: docs/addons.md (a Hosted add-ons section, the manifest table, What is checked, Files), docs/layout.md,
   CHANGELOG.md.

## Open questions

- **Slot naming.** HSMono keeps its scripts in `apps/` (MQ2Mono's was `macros/`; HSMono's load error points a script
  left there to `apps/`). A host could also offer more than one slot; is 4 enough?
- **Should a hosted add-on have its own `autoload`**, so the host loads it at zone-in without a `.cfg` line? It would
  be the host's job, through `hosted_addon_status` returning "load at start".
- **Pre-releases** apply here as for every add-on: there is no channel (docs/addons.md, "Where the client looks").
- **Windows file locks.** The host loads a native library (`sqlite3.dll`) from the installed folder, not from a
  per-character copy, and it stays loaded until the process exits. Installs happen only at the login screen, and
  Windows allows renaming a loaded DLL (not deleting it), so the journaled move should work, but this has not been
  tried. An alternative is to copy `libs/` into `characters/<character>/libs/` too.
