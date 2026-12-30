# The Hailstone folder

Hailstone keeps everything in one folder, the one that holds the binary. It is portable: copy the folder and the
settings, servers and characters' files go with it.

The game install the player picks (RoF2 or a current one) is read-only. On the first start with an asset folder,
Hailstone copies supported settings from the base folder's `eqclient.ini` into its own `hailstone.ini`.
The shared keys use `initial.<section>.<key>`. The marker `initial.complete=1` is saved even if the file is absent.
Changing the game folder, selecting a different server or creating a character never imports these settings again.

A new profile also takes supported key bindings, audio, display and mouse preferences using the mappings below.
An upgrade keeps existing bindings and preferences and captures the defaults older versions read on demand.
The character's `options.ini`, `chat.ini` and display settings still take precedence. To import supported character
settings from the game folder again, use [character settings import](#character-settings-import).

```
hailstone/
  hailstone(.exe)            the binary
  hailstone_runtime, imgui   shipped: the shared libraries the program and its renderer both use (.dll, or lib*.so and
                             lib*.dylib), with SDL3's; replaced by an update
  renderers/                 hailstone_vulkan, hailstone_metal (Apple Silicon), hailstone_opengl (Linux and Windows)
                             and hailstone_dx12 (Windows). The modules require the program from the same build
                             (docs/graphics.md "Renderer modules").
  shaders/                   shipped SPIR-V and, for Metal, hailstone.metallib. An update replaces both folders.
  icons/                     shipped: hailstone.png, the window and taskbar icon (hailstone-crest.png, the full crest;
                             on Windows the icon is built into hailstone.exe instead, cmake/windows/hailstone.ico)
  pictures/                  shipped: the default picture behind the pre-game and loading screens, shown when
                             neither the server nor ui/loadingbackgrounds/ (below) has any
  fonts/                     shipped: fonts for plugins and scripts that name MacroQuest's (docs/plugins.md "Fonts"):
                             Roboto-Regular.ttf and Roboto-Bold.ttf (Roboto 3.016) and fontawesome-webfont.ttf
                             (FontAwesome 4.7), each with its SIL Open Font License text, and
                             MaterialIcons-Regular.ttf (Google's Material Icons) with its Apache-2.0 text
                             (MaterialIcons-Apache-2.0.txt); Roboto is also in the UI, name plate and chat tab font
                             lists; replaced by an update. The browser build also has more/, fonts to choose from
                             (web/fonts/, docs/web.md)
  m2/db2/dbdef/               shipped with the M2 models extension: WoWDBDefs' table definitions (.dbd files and
                             manifest.json, CC BY-SA 4.0, with their LICENSE.md), unchanged: the columns of a CASC
                             install's DB2 tables (docs/m2-models.md "A CASC install"); replaced by an update
  flora/                     shipped: Hailstone's flora rules for zones without flora of their own (docs/graphics.md
                             "Zone flora"): default.txt for every outdoor classic zone, <zone>.txt for one, the
                             shared parts and climate families they include; replaced
                             by an update
  scenes/select/             shipped: the scene behind character select and creation (docs/graphics.md "Character
                             select scene"), made by tools/gen_select_scene.py; replaced by an update
  CHANGELOG.md               shipped: the release notes; the login screen's What's new shows this version's part
  ui/<pack>/                 UI packs (modern, gamepad), replaced by an update
  ui-addons/<addon>/ui/<pack>/  UI add-ons' interfaces (docs/addons.md "UI packs"), the add-on manager's; an update
                             never writes here
  ui-data/<pack-id>/         player-owned shared presentation Lua modules; LoadData reads only the selected ID and
                             approved base IDs. Updates and add-on removal leave these files for later reinstalls
  ui/settings/<pack>.txt     the player's, made at start (not shipped): each UI pack's script settings shared by
                             every character, and the window layout a character starts from (no ui.ini, so not a
                             pack: a build or update leaves it alone; ui-settings/ before 2026-11, moved here at
                             start-up by move_old_ui_settings)
  ui/loadingbackgrounds/     the player's, made empty at start (not shipped): pictures (PNG, JPEG, BMP, TGA, DDS) for
                             the pre-game and loading screens, used unless the server's
                             servers/<profile>/assets/loadingbackgrounds/ has any (src/ui/screen_pictures.h); made beside
                             the UI packs, so under HAILSTONE_DATA_DIR it stays in the install's ui/
  Hailstone(.exe, .app), program/, launcher.ini, launcher.run,
  launcher.update/
                             only in the package for a web browser (docs/web.md "The launcher"), in place of the binary and
                             its libraries: the launcher, the page's files, its settings (the browser, the game folder),
                             the running one's address, and an update while it is installed
  browser/                   the in-game browser's helper and CEF's files (docs/browser.md); replaced by an update
  hailstone.ini              the client's settings (core/config.h); a character in the world has its own (below)
  hailstone-windows.ini      Dear ImGui's own window positions outside the world (the login and character select
                             screens); a character in the world has its own (below)
  plugins/                   compiled plugins: plugins/<name>.so, or plugins/<name>/ with the binary and its settings;
                             plugins/<name>/ui/<pack>/ holds its Lua windows for each UI pack (docs/plugins.md)
  scripts/                   MacroQuest Lua scripts (docs/plugins.md): lua/ the scripts (lua/<name>.lua, or
                             lua/<name>/init.lua), the only place they run from; lua_modules/ the modules they share
                             (require finds them, /lua run does not); config/<script>/ each script's mq.configDir,
                             made as it starts
  cfg/                       MacroQuest's .cfg command files for every server (AutoExec.cfg, InGame.cfg, zoned.cfg ...;
                             an autoexec/ subfolder first; docs/autoexec.md)
  textures/<pack>/           texture packs; display.texture_folder names one (empty: textures/default/). A pack built
                             by Hailstone Texture Studio or tools/texpack holds by-hash/<hash>[.m|.k|.n|.r].dds and
                             pack.ini (what it was built with)
  animations/<pack>/         animation packs (docs/research/animation-packs.md): <MODEL>.glb, the model's clips, and an
                             optional <MODEL>.ini manifest; display.animation_packs lists the packs in order. An
                             installed add-on's may hold sealed <MODEL>.hsglb instead, opened with the key its
                             record in addons/installed.txt keeps (docs/addons.md "Animation packs")
  select-scenes/<name>/      scenes behind character select (docs/addons.md "Character select scenes"): scene.txt, its
                             .glb models and .dds textures, from an add-on or the player's own; display.select_scene
                             names one
  plugins/<host>/<slot>/<name>/  hosted add-ons, in a folder their host plugin offers (docs/addons.md "Hosted
                             add-ons"), the add-on manager's; what the host writes there (HSMono's per-character
                             copies) is the player's
  tools/<name>/              tool add-ons, each a program of its own with its files (docs/addons.md "Tools"): the
                             add-on manager's alone, as nothing else is put there
  upscalers/<name>/          upscaler add-ons, each a temporal upscaler (docs/addons.md "Upscalers"): <name>.so (.dll,
                             .dylib) and the runtime it loads; display.upscaler = <name> loads it at the start, from
                             a copy in cache/upscalers/. A build from source puts the example provider in
                             upscalers/example/
  maps/                      the player's in-game maps for every server, maps/<dir>/ a maps directory (below)
  servers/<profile>/         one folder per saved server (core/server_profile.h); servers/.deleted/ the deleted ones
    server.ini               [Server] name, host, port, username, remember; index, the server index's id for a server
                             added from Find servers (docs/server-index.md). [Account:<name>] keeps the account's
                             characters: char:<name>@<world>, and look:<name>@<world>, how it looked at the last
                             character list (core/character_look.h), for the login screen's scene
    assets/                  the server's own client files, over the asset folder (downloaded, or added by hand)
    hailstone.cfg            the server's rules for plugins, scripts and assets (downloaded; docs/plugins.md)
    cfg/                     the player's .cfg command files for this server, over <data>/cfg/ (docs/autoexec.md;
                             never downloaded)
    scripts/, plugins/       the server's own Lua scripts and compiled plugins (downloaded; docs/plugins.md)
    plugin-config/<plugin>/  a plugin's own files for this server (server_config_dir; the NMS plugin's nms.ini)
    plugin_approvals.txt     the player's answers to the server's compiled plugins, by SHA-256 (plugin/consent.h;
                             docs/plugins.md "The server's compiled plugins ask first"); never the server's to write
    server_files.txt         the files downloaded from the server: SHA-256, size, path (net/server_files.h)
    boxsets.ini              the server's box sets, their options and characters (core/box_sets.h; "Box sets" below)
    copy-backups/<stamp>/    what each copy of a character's settings replaced, for its Undo (core/character_copy.h)
    .download/               a download that has not finished; moved into place when every file has come
    maps/                    map edits made on this server, for all its worlds; maps added by hand for it
    content/feed.bin         what a server with the content feed last sent: its content set, version and rows
                             (net/content_feed.h; docs/protocol/content-feed.md). Safe to delete: it comes again
    zone_links.txt           how the zones connect, for the map's zone finder: "s <from> <to>" from the server's
                             list, "l <from> <to>" learned from zone points (game/zone_routes.h)
    worlds.ini               [<world>] name, listed: the worlds the login server listed last
    characters/<world>/<character>/
                             UI.ini, hotbuttons.ini, BZR.ini, BART.ini (buy lines), btrlog.txt (barter
                             log), AddressBook.txt, IgnoreList.txt, GuildNotes.txt, recent_teammates.ini,
                             chat.ini, options.ini,
                             scripts.ini (the Lua scripts started for this character: the Scripts window's Autorun);
                             chat_history.txt (the chat windows' last lines, each its last 1000, put back at the
                             next entry into the world; the new lines are appended every 10 seconds in the world,
                             and the file is written whole, its last 32000 lines, at a camp or the end).
                             Leaving a character detaches this file even if the chat view is empty. A later
                             login that fails before loading a character layout cannot rewrite it.
                             hailstone.ini, the client's settings for this character ("A character's settings" below);
                             cfg/, the character's .cfg command files, over the server's and the global ones
                             (docs/autoexec.md);
                             kept_items.txt (the items marked Keep in the Advanced Inventory window, one
                             "<item id> <name>" a line; game/kept_items.h);
                             sell_items.txt (the items marked Sell, which a merchant's Sell marked sells, in
                             kept_items.txt's format, the name optional; net/sell_items.h; both UI packs share it);
                             housing.dat (named layouts and the last restore's Undo, shared by both UI packs for
                             this character, in the client's versioned format in game/housing_layout.cpp);
                             bank.dat (the bank and shared bank as last seen, which the Advanced Inventory lists
                             while the server has not sent the bank; game/bank_snapshot.h);
                             ui-<pack>.txt, the UI's window layout for this character (places, sizes, scales,
                             opacity, locks: the `hud.*` settings; the chat windows' tab sizes,
                             `chat.tabFont.*`);
                             eqlog_<character>_<server>.txt (or /log on <name>: <name>_<character>_<server>.txt),
                             the chat log; plugin-config/<plugin>/ a
                             plugin's files for the character (character_config_dir; the NMS plugin's itemrules.ini);
                             /outputfile's dumps (the original writes them in the game folder), under any name
                             but those of the settings files above (any case; a chat log's name is allowed, as in
                             the original; is_kept_character_file)
  notes.txt                  the notes window's text (/note)
  web/                       the in-game browser's data: web/<profile>/ one server's cookies and cache, cef.log
                             CEF's log (docs/browser.md)
  logs/<start>-<pid>-hailstone.log
                             a run's log until its character first enters the world (login, character select), and
                             the whole of one that never enters it; also on stdout. <start> is when the run started,
                             YYYYMMDD-HHMMSS in the player's time zone, and <pid> its process id, so a run's files
                             sit together (this one first: '-' sorts before '_') and the runs come in the order they
                             started. Two runs of one process id in the same second are not told apart. The viewers
                             write <start>-<pid>-viewer.log, and a headless box (hailstone_box) starts in
                             <start>-<pid>-box.log and moves to its character's file below, as a window does
  logs/<start>-<pid>_<character>_<server>.log
                             the run's log from its character's first zone-in on: the character's name and the
                             server's short name as the chat log's (eqlog_<character>_<server>.txt), made safe for a
                             file name (sanitize_file_name), so each window of a box set is easy to find. The lines
                             of the start-up file are copied in, so it holds the whole run; the start-up file gets
                             a last line naming it. A second character or server in the same run gets a file of its
                             own (nothing copied: each file names the other); back to the first, its file is
                             written on. Of each name (hailstone, viewer, box, each character's) a start keeps the newest
                             5 and any written in the last day, and removes the rest. Cleanup and reports only
                             match the run prefix with -hailstone, -viewer, -box or _<character>_<server> before .log.
                             Each file stops at 100 MiB with a last line saying so. Switching back preserves that
                             limit, including the lines naming the other files. The console still gets every line. Each line
                             starts with its time in the player's time zone, to the millisecond, then the level:
                             "[2026-12-09 14:03:22.123] [info] ...". It holds technical lines only (loading,
                             connection, zoning, assets, GPU, settings, plugins, problems). Chat and the player's
                             own actions in play (an item used, a spell cast, a door clicked, a trade, nav's walking)
                             are not in it: the player's chat log (/log, eqlog_*.txt) keeps what the game said, and
                             --verbose adds the actions as debug lines. Earlier versions' hailstone.log,
                             hailstone.1.log to .3.log, hailstone.<pid>.log, viewer.log and hailstone.lock are no
                             longer written or removed; they can be deleted
  logs/<log's name>-crash.txt
                             a crash's report, beside the run's log and named after it (..._Bob_server-crash.txt);
                             <log's name>-crash.reported.txt once bundled into bug-reports/. Versions up to 0.7.8
                             wrote crash-<time>.txt, still bundled
  bug-reports/               the bug and crash reports to post (hailstone-bug-<time>.zip, hailstone-crash-<time>.zip;
                             the newest 30 kept)
  screenshots/               the screenshot key's pictures, and where a relative --screenshot FILE goes
  actors/                    <uuid>.peer and <uuid>.lock, one pair per running client: the scripts' actors find
                             each other by them (docs/plugins.md "Actors"). The .lock is held while the client
                             runs; a pair whose lock no one holds (a crash) is removed by the next client to see it
  addon-settings.ini         settings declared by add-ons, separated by kind and owner and, for server-supplied
                             add-ons, by server profile (docs/ui-api.md "Declarative add-on settings")
  addons/                    the add-on manager's (docs/addons.md): installed.txt (each add-on installed from GitHub,
                             its source, version, accepted capabilities, key, files and any declined removal reason's hash) and its copy
                             installed.bak.txt, its downloads, an
                             install's journal and the add-on index (index.txt); the add-ons themselves go in
                             scripts/lua/<name>/ and plugins/<name>/
  server-index.txt           the server index Find servers lists (docs/server-index.md), as last fetched;
                             server-index-checked.txt, when it was last checked
  update/                    the updater's downloads, the installed components' file lists, the files the last
                             update replaced (until the new version has started) and its journal (docs/updater.md);
                             feed-seen.txt, the newest release each update feed showed (docs/updater.md "A feed
                             that went back")
  cache/                     safe to delete while no client runs: cache/plugins/ holds the loaded plugins' copies
                             (and publish.lock, held while one is written),
                             cache/upscalers/<name>-<key>/ the loaded upscaler's copy of its folder, cache/pipelines.bin
                             the compiled Vulkan pipelines, cache/metal-<key>-<n>.pipelines the compiled Metal ones,
                             cache/navmesh/<server>/<zone>.navmesh the zones'
                             navigation meshes (docs/navigation.md), cache/terrain/<server>/<zone>.bin the land's
                             worn terrain round a zone (docs/graphics.md "Horizon hills"; the viewer's under
                             cache/terrain/viewer/), cache/models/<server>/<zone>.txt the
                             character models worn there last (docs/graphics.md "Models ahead"),
                             cache/box/<server>/ a running box set's status and command files
                             ("Box sets" below), cache/asset_folder_hashes.txt the asset folder's file hashes for every
                             server ("Server files" below). Up to 0.7 the neighbour zones, the world atlas and the distant
                             copies kept cache/horizon/, cache/atlas/ and cache/proxies/ here; nothing reads them
                             now, and they are not removed (delete them by hand, or the whole cache/)
    assets/v1/pfs/           the shared asset cache, when on ("Shared archive memory" below)
```

The paths come from `src/platform/paths.h`:

- `install_dir()` is the binary's folder; the shipped parts are read from it (`shaders_dir()`, `ui_packs_dir()`).
- `data_dir()` is where everything written goes: `install_dir()` itself.
- `HAILSTONE_DATA_DIR`, when set, names another folder. An EverQuest folder named there (or given to
  `platform::use_data_dir`) is refused at start as below (`platform::given_data_dir_problem`).

Hailstone's settings live in this folder. The configured game data folder supplies legacy defaults and is the source of explicit `/import` migrations.

#### When the folder cannot hold the settings

`platform::choose_data_dir` decides, and the log's first lines say what it chose. Rather than write anywhere else, the
client stops at start with a message box asking for the folder to be moved somewhere the player owns
(`data_dir_problem()`) when:

- the folder is not writable (under Program Files or /usr);
- the folder is a game install (it holds `eqgame.exe`, `spells_us.txt` or `eqclient.ini`), which Hailstone must only
  read.

For the same reason the asset picker refuses an asset folder that holds the Hailstone folder (`data_folder_conflict`).

#### Inside the asset folder (HAILSTONE_ALLOW_IN_EQ_FOLDER)

A build with the CMake option `HAILSTONE_ALLOW_IN_EQ_FOLDER=ON` (off by default) accepts one place inside the asset
folder: `<EverQuest>/hailstone/` (any case), where a server's patcher may install Hailstone. Writing there changes none
of the install's files, and that top-level folder is never indexed as game files (`GameDir::kOwnFolder`).

- Anywhere else inside the asset folder (`maps/`, `uifiles/`, `Resources/`, a deeper `hailstone`, another name), and
  the asset folder itself, stays refused in every build.
- Such a build also starts on `../` when it is an EverQuest install and no saved folder works. That default is never
  saved.

#### macOS bundles and dev builds

A macOS app bundle (`.app/Contents/`) keeps its data in `~/Library/Application Support/hailstone`: replacing the app
would delete it, and writing there breaks the signature.

A dev build's `build/hailstone/` is portable too, so deleting the build folder deletes its servers and settings. Set
`HAILSTONE_DATA_DIR` to keep them elsewhere.

#### Safe saves

`hailstone.ini`, `server.ini` and the characters' files are written to a temporary file that is synced and renamed
over the old one (`core/atomic_file.h`, `platform/durable_file.h`), so a crash or power cut leaves the old file or the
new one. Each save waits for the disk, so nothing saves every frame: the UI's and hot buttons' settings save on a
change, at most every few seconds. The Options window's settings apply at once and reach `hailstone.ini` half a
second after the last change (three seconds at most while a slider keeps moving), and at once on quit or when a
character's settings take over (`app/config_save_debounce.h`).

- A failed save is logged (on Windows, where an open file refuses the replace, after a few retries).
- Two clients may share `hailstone.ini`. Each queued save checks the file against the settings it started from,
  so it keeps changes another client made even when an earlier queued save has already merged them. If a write
  fails, the next save retries those edits, including erased keys. Saving to a new path replaces the whole file
  until the first successful write there. The same rules apply to character files (`core/config.h`).

Names from a server (a world's or character's name, kept as a `char:<name>@<world>` key in `server.ini`) cannot add
lines (`core/ini_file.h`): in a key, a line break or `=` becomes `_` (also a leading `;`, `#` or `[`); in a section
name, a line break or `]` does. The saved list is compared in that form.

A `char:<name>@<world>` key's value is the character's level and classes (`12 WAR`). A character typed in on the box
set screen's New account, not yet seen at character select, is `0` with no classes (`SavedCharacter::unchecked`). The
account's next character select replaces that world's characters with the server's list, so a real one gets its level
and classes and a mistyped one goes.

### Writing files

The client writes its files on one thread of their own (`core/file_writer.h`), never on the frame: the settings
(`hailstone.ini`, the UI's ini files, the Lua UI's settings, `hotbuttons.ini`), the character's lists (the bank
snapshot, kept items, notes, address books, map layers and zone links), the box status files and the logs (`/log`,
the barter log, the chat history). A file is saved whole through a new file renamed over the old one, and not at
all when it already holds that text; a save that fails is tried again a few times (a script's `mq.pickle` until it is
saved), but not once another client or program has changed the file since. Appended lines go out in a batch
at most once a second. The writer combines queued saves of a file until an append, a close or a posted job
comes between them.

The listings of the Lua UI's folders, the Scripts window's and the dev plugin list's, each
plugin's UI folder and the box status reads run every second or so on a second, reader thread, so a slow disk or
network folder under a scan never holds up a save or the frame's wait for one; the frame loads only the files that
changed. A read of a file with a save on its way takes the queued text, or waits for the save when the text is not
known yet (lines still to append, a job of its own). Only an editor's explicit save and the exit wait for the
thread, and a save waits only for its own file's jobs (and those handed over before them), not for later ones or
other files' lines; the saves made while playing (hot buttons and their sets, chat filters and colours, autosplit,
the account notes at character select, a script's `mq.pickle`) are handed over and a failure is logged and tried again
(for `mq.pickle` the player is told in the chat too). `/debug_hudstats`
shows the threads' counts and any save still made on the frame's thread.

Modern saves **Full right-click menus** in the character's `UI.ini` under `[ChatManager]`. With
`FullContextMenus=1`, chat tabs and output offer the full menu. A missing key or `0` gives the short menu.

### Shared archive memory

Clients started from the same data folder can share the bytes of some immutable assets in RAM. It is off by default.
To turn it on, use Share Asset Memory and Cache Size under **Files & Cache** in Modern Options or **Advanced** in
Gamepad Options. You can also add these lines to the main `hailstone.ini`. Restart each client to apply the change.

```ini
assets.shared_memory=auto
assets.shared_memory_cache_mb=1024
```

The budget is the cache's disk space, 1 to 16384 MiB (default 1024); 0 turns the cache off. Both apply to every
character and are read at start. The cache is `data_dir()/cache/assets/v1/pfs`, so each data folder has its own.

What it shares:
- A server's own archives (its assets folder), otherwise read onto each client's heap, are copied into the cache and
  mapped. The game folder's archives are always mapped read-only, so the page cache shares them without it.
- Inflated character WLDs, whose animation keys are read from the mapping when sampled.

Model geometry, collision, other inflated members, textures and game state stay per client.

Cache files are named by their content's SHA-256, written once (0400 on POSIX) and never changed. A client checks a
file it did not write once before trusting it, asks for a character WLD it decodes again by its key, without inflating
and hashing it once more, and loads privately (as with the cache off) when the cache cannot
serve: unavailable, unsafe permissions or links, a damaged file, a full budget, or another client publishing for more
than 250 ms.

A client trims the cache to the budget (finished and abandoned temporary files) on first use and before an insertion
would pass it, least recently used first, skipping files it maps. On Windows a file another client maps stays; on
Linux and macOS its space returns when the readers let go. The cache can be deleted while no client runs.

The Advanced tab also shows the space the cache's files take now, and **Clear Cache at Next Start** sets
`assets.shared_memory_clear=1`. At the next start, before the cache is used and whether it is on or not, the client
deletes the cache's files (finished and temporary) and removes the key, whatever the outcome, so a clear runs once. A file
another running client maps stays on Windows; on Linux and macOS only its name goes, as with a trim. The log says
whether all of it went (`app/shared_memory_options.h`, `SharedFileCache::clear`).

The performance window (Ctrl+Shift+P) shows the mapped backing and the cache's hit, build, fallback, eviction
and hash counts (mapped bytes are address space, not resident memory). Design and measurements:
[Shared asset memory](research/shared-asset-memory.md). The Windows experiment that shares GPU textures is in
[graphics.md](graphics.md#shared-gpu-textures-experimental-windows-and-linux).

### A character's settings

From entering the world until leaving it (camp, logout, a lost connection), a character plays with its own
`servers/<profile>/characters/<world>/<character>/hailstone.ini` (`Config::attach_character`).

Click casting saves `click_cast.enabled` (off by default), `click_cast.group` and `click_cast.raid`
(both on by default) in that file. `click_cast.bindings` lists comma-separated `button:modifiers:spellID`
entries. The numbers match the [spell UI API](ui-api.md#click-casting). Empty or malformed entries and
reserved shortcuts are ignored. The first binding for a shortcut wins.

- Its first entry makes that file from `hailstone.ini`'s keys as they are then.
- After that it is the character's: changes to `hailstone.ini` do not reach it. The exception is a key the file
  does not have yet (one added to `hailstone.ini` since, such as `display.animation_packs`). It is copied in at the
  character's next entry, as a new character would get it, and is the character's own from then on. A key the
  character cleared (back to its default) is not copied back: the file lists those under `settings.cleared`.
- Settings changed while it plays go to its file, so clients run at once can use different graphics, frame caps,
  sound, keys and so on.
- On leaving, the client applies `hailstone.ini`'s settings again.

#### Shared keys

Some keys stay in `hailstone.ini` whoever plays (`Config::is_shared_key`):

- the client's own: `assets.*`, `addons.*`, `update.*`, `news.*`, `browser.*`, `plugins.*`, `scripts.*`, `mapfilter.*`, `chatfilter.*`;
- the login screen's: `login.*`, `audio.pregame_music`, and character select's scene, `display.select_scene`
  (the login screen's too, with `login.show_character` on);
- the window's place and mode: `window.*`, `display.window_mode`, `display.resolution` (one window, so it does not
  jump when a character enters). A box set's other windows (`--box-child`) are the exception: they keep these per
  character (below);
- the computer's graphics tier: `display.gpu_tier`;
- [Streamer Mode](graphics.md#streamer-mode-vulkan-only) uses `streamer.enabled` (off), `streamer.vitals` (on),
  `streamer.fps` (15, 30 or 60, default 30) and `streamer.resolution` (720 by default, 1080 or 0 for Native)
  across characters.
- the HUD refresh rate: `ui.refresh_fps`, applied immediately in Options (docs/dev-ui.md "UI refresh rate"), and
  `ui.skip_unchanged_refreshes`;
- the Font Size: `ui.font_size`, the text's size as a percent (100 when 0 or absent, held to 75 to 200), applied at once
  (docs/dev-ui.md "Font size");
- the player's accessibility options: `accessibility.*` (color vision, chat and ring colors, patterns, symbols, con labels, minimum text size, screen effects, Find My Cursor and its hotkey;
  docs/dev-ui.md "Accessibility"). Chat speech uses `accessibility.speech_*` for the off-by-default switch,
  voice, rate, volume, announcements, repeat suppression and active preset. `accessibility.speech.4.*` holds
  the custom rules. Up to eight named presets, including player and channel names, use
  `accessibility.speech.saved.<name>.*`. The name in the key uses the hex bytes of the ASCII-folded preset
  name so two clients adding different presets can share the file. The reader also accepts numbered
  presets in slots 5 through 12. Each client saves only the speech settings it changed.
  Incoming messages and the repeat history are never saved by the speech reader.
- what is taken only at start: `display.renderer`, `display.msaa`, `display.upscaler`, `display.ray_light`, `ui.name`, `ui.scale`, `ui.cpp_windows`,
  `ui.dev_windows`, `ui.perf_*`, `game.fixed_step`, `audio.enabled`, `audio.soundfont`, `audio.mix_ahead`,
  `nav.threads`, `nav.prebuild`.

A box set's other windows keep `window.*`, `display.window_mode` and `display.resolution` in the character's file and
never write them to `hailstone.ini` (`Config::set_display_per_character`):

- they open as `hailstone.ini` says, and once the character enters the window takes the character's own mode, size,
  place and maximized state, when its file has them;
- the window's state is kept for the character when it leaves the world and at quit; changes made at the login screen,
  before a character, go to the character that enters next;
- a key the character's file lacks is read from `hailstone.ini`. The first window, where the box set was logged in,
  keeps them in `hailstone.ini` as always.

A shared key still in a character's file moves into `hailstone.ini` when the character enters, if that has none. The
UI packs' script settings (`ui/settings/<pack>.txt`) are shared too; the window layout is per character
(`ui-<pack>.txt`).

#### Settings profiles

Open **Settings Profiles** with `/settingsprofiles`, **Options → Interface** in Modern or **More** in Gamepad.
The window shows the active character and compares saved values with that character's current values.

1. On the first character, choose **New profile**. Expand a category to choose individual settings, enter a
   name and choose **Save profile**. Names can have up to 48 letters, digits, spaces, underscores or hyphens.
2. On another character using the same interface, select the saved profile, check the differences and choose
   **Apply selected**. To copy without saving first, select another character in the same world under
   **Copy from** and choose **Copy selected**. A quick group remembers which fields to select on this
   character. A profile remembers their values.
3. For another client, choose **Share → Create code → Copy code**. In Settings Profiles on the receiving
   client, choose **Import → Paste code → Preview import**. Check the settings, name the local copy and
   save it. Applying it is a separate step. Use the same interface pack on both clients.

Codes contain the profile name and selected portable values. Anyone with a code can read it. Choose a
name you are comfortable sharing. No server or online lookup is involved. A code can carry layout,
chat routing and filters, selected key bindings, game options, graphics, audio and alerts. Hotbar assignments,
plain socials, other key bindings and supported add-on window positions stay local. Socials start unchecked.
Hover to inspect their command lines. A slot occupied by a Lua social cannot be overwritten. Profiles exclude
scripts, add-on activation, credentials, private chat text and shared client settings. Some graphics changes
take effect with the usual graphics Apply or the next start.

Under **Triggers**, choose a saved profile and a selection for login, joining or leaving a group, or joining
or leaving a raid. Each character has one rule per event. Choose **Disabled**, **Ask before applying** or
**Apply automatically**. Only audio and a limited set of visual options qualify for automatic use.
**Test saved trigger** opens a preview. Replacing a profile with different settings requires reviewing and
saving its trigger again. Neither quick groups nor triggers travel in a code. Zoning alone does not replay login,
and the group and raid the server sends again after each zone-in do not count as joining. Leaving either during a
zone change is noticed about ten seconds after you arrive.

The library lives under `settings-profiles/<pack>/` in the Hailstone data folder. Each character keeps
`settings-profiles-<pack>.hsgrp` and the last apply's backup in `settings-profile-backups/<pack>/`.
**Undo** restores the affected files if they still match the result of that apply. This backup is separate
from the ones for `/import` and Layout Profiles.

#### Named layout profiles

Open **Layout Profiles** from the Modern EQ menu, **More** or **All Windows** in the Gamepad main menu, or with
`/layoutprofiles`. Modern also offers it under **Options → Interface**. Save the current setup under a
name such as Desktop, Handheld or Raid.
Select a saved profile and choose **Visual Preview** to see where its visible windows sat at the saved screen
size. You can close the diagram and keep playing with the current layout.

If your current layout differs from every saved profile, **Apply Profile** lets you name it and choose
**Save & Apply**, choose **Apply Without Saving**, or cancel. The save prompt uses the same replacement
confirmation as regular saves.
**Undo Apply** restores the setup in use immediately before the last apply, once per apply and during the
same character and interface session.

Profiles live in `layout-profiles/<pack>/` under the Hailstone data folder. The active interface determines
which profiles are offered, and characters using that interface can share them. Applying a profile writes
to the active character. A profile includes stock and pack window placement, chat tabs and routing,
filters and colors. Modern chat
timestamps and Gamepad hotbar orientations follow the character, with old shared settings as defaults.
The game window keeps its current size when a profile is applied. A chat window other than the main one keeps a font
size of 8 to 10 through a profile switch, a Hailstone extension past RoF2's 0 to 7; as in RoF2, the next start
resets it to 3. Names use up to 48 ASCII letters, numbers,
spaces, hyphens or underscores and match without regard to case.

#### Modern Hotbar Manager

Open **Hotbar Manager** from **EQ → UI Managers** in Modern or from a hotbar's frame menu. Drag its title bar to move the manager.
The manager remembers its position per character. Selecting a visible bar in the sidebar outlines and labels
it on the HUD. The preview explains why a selected bar is hidden, and **Visibility settings** takes you to its rules.
**Place bars** gives each enabled bar and the selected bar a handle, including bars hidden by a condition.
Drag a bar or its handle and hold Shift to bypass grid snapping. Select a bar in the panel to enter its screen X and Y
coordinates or use **Nudge** to move it one pixel in each direction. **Done** keeps the placement in the
manager's draft. **Alignment** also accepts signed offsets from a screen anchor, with center and reset controls.

Select **Spell Bar** to try **Classic**, **Compact**, **Spell list** or **Large print**. **More presets**
adds **Raid grid**, **Labeled gems** and **Side strip**. Switching presets keeps the width anchor, position lock
and favorites. **Restore custom draft** returns to your last custom appearance. Switch between **Current** and
**Draft** to compare them. Choose **Fit** for the entire bar or **100%** to check text at HUD size.
**Test cooldowns** only animates the preview. **Apply changes** saves the draft
and updates the bar. **Revert** drops pending edits throughout the manager.

- For a single column with full names, start with **Spell list**. Under **Customize → Names**, set **Bar width**,
  **Fill available width** and **Word wrap**. You can also limit names to one, two or three lines, move them to
  any side of an icon and choose their size and alignment.
- Under **Layout**, **Bar anchor** keeps the left edge, center or right edge in place as width changes.
  **Align gems** places the tiles inside any spare space. The book can follow the gems or dock on either side.
- **Style** changes the palette, opacity and gem shape. **Colors** uses the original target tints, spell effects
  or an icon-based palette. Apply color independently to the gem border, the outline around the whole tile,
  the name or its background. **Numbers** positions slot numbers on the icon. **Cooldowns** sets the shade,
  sweep, countdown and ready flash.
- Under **Spells**, search the character's spell book and select the stars beside your choices. Enable
  **Show Favorite spells first** and apply. Right-click an empty gem to find **Favorite spells** above the
  usual categories. A quick right-click on a filled gem still forgets it. Turning off the shortcut keeps the stars.
  Favorites stay with the character when copying a layout.

**Lock all positions** and **Lock all buttons** apply to every bar. The selected bar also has **Lock bar position**
and **Lock bar buttons**, which are shared with its right-click menu. **Place bars** temporarily bypasses the
manager's global position lock and respects individual frame locks and the legacy **Lock layout** hard lock.
In **Global settings**, set **Button lock override** to Shift, Ctrl, or Alt and hold that key while picking up
or dropping a hotbutton. The override defaults to Off. Hard locks and editing commands such as Clear remain
protected. Locked and conditionally hidden bars can still be activated with their bound keys.

With the manager open, drop a hotbutton from another game window onto a visible, unlocked bar to place it
immediately. Moves between hotbar slots are staged for **Apply changes**. To drop onto a slot involved in a
staged move, apply or revert the move first.

In **Key bindings**, hover or focus a button and press a chord. The selected bar and its corresponding visible
slot are outlined on the HUD. Other bars keep their positions and visibility.
The page picker shows the action at that location. Each slot has a Primary and an Alternate assignment shared
by all ten pages. If a key is already assigned, move it, keep both assignments or cancel. **Clear assignment**
removes the selected binding. Escape cancels the pending assignment or exits binding mode.

**General Settings**, **Visibility** and **Text Style** control the frame, buttons and labels, including when the
bar appears or fades. Slot borders and square slot backgrounds have their own toggles. **Live preview** adapts to
the bar's rows, columns and order, and its combat, pet, and target buttons let you try visibility conditions. In
**Paging**, the first matching temporary rule wins in the order Shift, Ctrl, Alt, combat and pet. Release the
modifier or leave the state to return to the latest manually selected page. A Shift, Ctrl or Alt page applies to a
key press only when that chord (Shift+1, say) is itself bound to the slot. Reducing the visible button count
preserves the actions and keys of every slot.

**Options → Interface → Idle fading** sets the character's managed HUD defaults (`hud.idleFade.*`).
The Network Bar and minimap keep their overrides in `hud.idleFade.NetworkBarWindow` and
`hud.idleFade.Minimap`. Like chat, each stores custom values by frame, such as `hud.fadeOpacity.Minimap`.
Each chat window saves **Ignore background tabs** separately (`hud.fadeVisibleOnly.Chat1` for the first
window, off by default), even when it inherits the global fade settings.

In the Hotbar Manager, **Global settings → All hotbars** can override them for all numbered bars.
**Fade numbered bars together** (`hud.hotbar.global.fadeTogether`, off by default) gives bars that
follow those settings a shared fade timer.
Each bar's **Visibility** page lets it follow those settings, use its own or opt out. Existing
hover-only bars keep that behavior. In the same manager,
**Spell Bar → Customize → Fading**, **Discipline Window → Fading** and **Actions → Fading** each have their
own settings and inherit directly from Options. See [Transparency and fading](dev-ui.md#transparency-and-fading) for the triggers.

**Discipline Window** and **Actions** have their own entries and live sample previews. Choose a per-window
palette or inherit the Modern palette, adjust opacity and tile spacing and height, or lock its position.
Discipline Window (formerly Combat Abilities) keeps all eight slots, with Auto and fixed grids. Its
**Show cooldown overlay** and **Show cooldown timers** switches independently control slot shading and
countdowns. The active discipline still shows its remaining time. Actions keeps its Main, Abilities,
Combat and Socials tabs. Adjust its minimum button width to change how the grid fits, and switch preview
tabs to inspect each layout. **Reset window** stages the window's default appearance and layout, including
its position and size. Assigned abilities, skills and socials stay in their slots.

The paging rules are a Hailstone extension: RoF2 bars change page only by hand. They are saved per character in the
bar's UI.ini section (`HotbarStartPage`, `HotbarShiftPage`, `HotbarCtrlPage`, `HotbarAltPage`, `HotbarCombatPage`,
`HotbarPetPage`), so they apply in every interface pack, the Gamepad pack included. The Modern manager edits them,
and so does the Gamepad pack's Options > Hot Bars (each change saved at once). The Gamepad pack shows a bar's page in the accent colour while a rule holds, with the reason on hover,
and a line above the cross hotbar names each of its bars a rule has turned, since the pad's page keys and the arrows
change the page picked by hand, not the one shown. A bar with no rules behaves as RoF2's.

**Apply changes** saves the draft to this character. **Revert** restores the last applied values. Hotbar layout
copies in this manager store the bars' appearance, visibility, paging and positions, separate from full interface
Layout Profiles, Hotbutton Sets and key assignments. Loading a layout keeps the current locks. Copies are kept
in the character's `ui-modern.txt` file.

#### Quest and achievement preferences

The modern UI's quest state (tracked IDs, tracker visibility, collapsed quests, journal category and section:
`tasks.tracked.*`, `tasks.tracker.*`, `tasks.category`, `tasks.section.*`) is per character in `ui-modern.txt`, with
no shared fallback; Copy layout does not copy it. The tracker's position, size and lock are ordinary `hud.*` layout
keys.

Achievement pins (`achievements.tracked`, an ordered list of stable IDs) are also per character and per UI pack.
Modern's `achievements.collapsed.*` settings remember which titles are folded. Neither setting falls back to
the shared layout or gets copied with it. **Show all** lasts only for the current session and resets when
the achievement is untracked.

#### Scripts and plugins in the install

When the data folder is elsewhere (a macOS app bundle, `HAILSTONE_DATA_DIR`), scripts and plugins are also looked for
in the install's own `scripts/` and `plugins/`, so an install can ship some.

## The asset folder

The client asks for the game install (RoF2, or a current one) at the first start (`src/ui/asset_picker.h`).

#### The picker

The picker shows when `hailstone.ini` has no `assets.path` that passes the check, or when `assets.pick=1` asks again
with **Change Asset Folder** under Options > Files & Cache in Modern.

- It has a folder field, "Choose folder..." (`SDL_ShowOpenFolderDialog`) and the folders used before
  (`assets.recent`, newest first, at most 8).
- With an enabled controller connected, **Browse folders with controller** opens an in-client directory list.
  Choose a starting folder, move with the D-pad and open folders with A. **Use this folder** checks the
  current folder. B or **Cancel** returns to the picker and keeps its previous choice.
- Continue needs the check to pass. The choice is saved as `assets.path`, absolute, so a typed relative folder means
  the same from any start directory.
- Closing the window in the picker keeps the request for the next start.

`--game-dir DIR` or `EQ_GAME_DIR` override all this and skip the picker (`core/asset_folder_choice.h`). The zone and
model viewers have no picker: they use those or the saved `assets.path`.

#### Changing the folder

"Change Asset Folder" shows the picker once the player is back on the login screen (at once when used there); Cancel
keeps the folder.

The login screen's Game files row lists the folder in use and `assets.recent`'s, each marked RoF2, Live or Not usable.
Picking one switches at once (`ClientApp::switch_asset_folder`), rereading the files loaded before the login as for a
server's `assets/` (`ClientApp::reload_server_files`); Browse... opens the picker. With `--game-dir` or `EQ_GAME_DIR`
the row only shows the folder. Server files has the row below.

#### The check

The check (`core/asset_folder.h`) names what is missing.

- **Required:** `spells_us.txt`, `eqstr_us.txt`, `dbstr_us.txt`, `eqlsstr_us.txt`, `racedata.txt`,
  `soundassets.txt`, `global_chr.s3d`, `sky.s3d`, at least one `snd*.pfs`, `Resources/SkillCaps.txt`,
  `Resources/BaseData.txt`, `Resources/GlobalLoad.txt` and `uifiles/default/EQUI_Animations.xml`.
- **Only RoF2 has** `Resources/OnDemandResources.txt`, `Resources/SpellRequirementAssociations.txt`,
  `Resources/PlayerCustomization.txt` and `spellsnew.edd`. Without them the folder is an older client or incomplete.
- **A missing game executable is only a warning.** It is only read, for the login checksum and the per-zone sound room
  table (docs/formats/audio.md, Room); without it every zone uses the default rooms.

A current install passes the same check.

### RoF2 or live

Either way the files are EverQuest's, Daybreak Game Company's work, which Hailstone does not ship. We highly
encourage anyone who plays on them to subscribe to [EverQuest](https://www.everquest.com) and support the game.

The asset folder may be a RoF2 install or a current live one, so a player needs no RoF2 files.
`is_live_asset_folder` tells them apart by `spells_us_str.txt`, which only live ships. The archive formats are the
same versions (PFS, WLD v15500, EQGM/EQGT/EQGL/EQGA/EQGS); live's BC7 textures under a DX10 header are read too.

What the live files change:

- **Files the server must match.** `spells_us.txt`, `eqstr_us.txt`, `dbstr_us.txt`, `Resources/SkillCaps.txt`,
  `Resources/BaseData.txt` and `Resources/GlobalLoad.txt` should always come from the server's `assets/`
  (`server_matched_files`). Live's follow the live game:
  - `eqstr_us.txt` lacks 1185 ids a RoF2 server sends and rewords 598 others;
  - spell values, skill caps and base stats changed;
  - `GlobalLoad.txt` loads other archives, and a server's own lists its custom ones.

  Without them the game files' own are read, and logging in warns (`missing_server_files`). Live's spell file is
  converted ([Live spells](#live-spells)).
- **The EQ menu.** Live's `uifiles/default/CascadeMenu.txt` groups the windows differently from RoF2's, so the game
  folder's file is not read. The menu is Hailstone's own layout (`CascadeMenu::hailstone_layout`) with either folder: a
  deliberate difference from the original, which reads the file.
  - Submenus first, then the other rows, then Help, Report a Bug and Camp & Quit at the bottom; each alphabetical
    (Mercenaries is under Players).
  - A server that sends its own `uifiles/default/CascadeMenu.txt` (in its `assets/`) gets the menu in the file's
    order.
- **Zones live replaced**, which a classic folder fills in ([below](#zones-live-replaced-detail)).
- **`racedata.txt`.** Live has a line per race and gender: race, gender (0, 1, or 2 for both), the 44 sound ids in
  index order, the male and female heights, then the model code at field 50. `parse_race_sounds` and
  `parse_height_tables` read both layouts.
- **Models**, renamed and moved to per-model archives ([Live models](#live-models)).
- **Hero's forge colours.** Live ships each colour of a piece as a base mesh and a texture layer, not its own `.mod`
  (`genericchainblue.eqg` holds only textures and a `.lay`). A `Resources/Layers/*.txt` row
  `IT27104^IT19814^GENERIC_CHAIN_BLUE_V1` makes RoF2's IT27104 the mesh IT19814 with that layer's diffuse texture;
  `EqgCharacterStore::part_mesh` builds such a piece when no `.mod` of its name is found. Live lacks about 3,300 of
  RoF2's pieces altogether, nearly all of the `mayhem*` sets.

#### Live spells

Live's `spells_us.txt` has 166 fields a line instead of 237. Its five texts are in `spells_us_str.txt` and its effects
in the last field (`slot|spa|base|base2|formula|max`, joined by `$`). `spells_text_from_live` turns it into RoF2's
layout (the column map in `game/spells.cpp`).

The map was fitted on the 34420 spells both files share by id and name: cast time, mana, target, icon, class levels
and texts agree for 96 to 99 %, the effects for 93 %, the rest being live's changes. Live has no book or gem icon,
`player_1`, activated, global group or deletable columns (0; deletable 1, as every RoF2 spell).

#### Zones live replaced (detail)

Live has only the revamped commons, ecommons, misty, sro, oasis, highpass, tox, oot, lavastorm, bazaar, highpasshold,
barter and freeporttemple, and changed everfrost; a RoF2 server places its spawns, paths and doors on the old
geometry. A **classic folder** fills them in: another install with the old files, such as a classic-era client
(`GameDir::set_classic`, below the base; `assets.classic` in `hailstone.ini`, or `--classic-dir`).

- A classic-era client's commons, misty, sro, oasis, highpass, tox, oot and everfrost match RoF2's (geometry,
  collision, regions, objects). ecommons and lavastorm do too, except zone lines that name the destination where
  RoF2's name a server zone point (and one ecommons support moved 2 units).
- With a live base, everfrost's and lavastorm's files come from the classic folder first (`classic_preferred_file`).
- bazaar.s3d, highpasshold.s3d, barter.eqg and freeporttemple.eqg are RoF2's alone, so a server's `assets/` brings
  them.

Live also has new `.eqg` zones under the RoF2 names arena, bazaar, highpasshold, lavastorm and nektulos. In a live
folder those load as `.s3d` when there is one. A RoF2 folder keeps the original's rule, the `.eqg` first: RoF2's own
lavastorm.eqg is the Dragons of Norrath revamp, and a server that adds the classic lavastorm.s3d beside it (Project
Lazarus) runs the revamp, which RoF2 loads there. Only a `.s3d` the server's assets or the classic folder bring wins
over a RoF2 folder's `.eqg` (`is_eqg_zone`). With a live base and no `.s3d`, the `.eqg` loads only when the server's
own files bring it or the safe point sent at zone-in (OP_NewZone) has its floor at most 10 units under it (`is_revamped_zone_name`,
`game/revamped_zone.h`); otherwise the zone is refused rather than loaded as the revamp. With both files (arena and
nektulos in a live folder), the same test picks: the `.eqg` when the safe point stands on its floor, the `.s3d` when it
does not or when no safe point has come (`Zone::from_eqg` records which). A file the server's own assets bring decides
without the test.

Why: a stock server can run either geometry under one name and the zone-in packets do not say which (PEQ's Bazaar
version 0, expansions 3 to 8, is the old zone; version 1, expansion 9 on, the revamp). The original loads the `.eqg` by
name alone, so this test is a deliberate difference. On PEQ's rows the revamps pass and version 0's safe points have
no floor under them. Checked: `CDisplay::StartWorldDisplay` (tries `.EQG` first).

Still open:

- Whether a RoF2 folder's own arena.s3d and nektulos.s3d are the live folder's (docs/unknowns.md).
- Live's chapterhouse, clz, crescent, relic, tutoriala and tutorialb differ from RoF2's too (the classic-era client's
  clz and tutorials as well) and may not match the server's maps.

#### Live models

- Live dropped the zones' own `<zone>_chr.s3d`; its `<zone>_chr.txt` names each model's own archive (`kob,kob_chr` for
  `kob_chr.s3d`). RoF2's rule would take such a line for an EQG; `chr_txt_entry_is_s3d` takes it for an S3D when that
  file exists.
- Live renamed models (Kael's frost giants are `FSG`, `GAM` in RoF2). If the RoF2 table has no row or the model
  is missing, `ActorRenderer::choose_model` tries the live `racedata.txt` code for the spawn's gender, then 2
  (both), 0 and 1. A race without a row keeps its number even if it must be drawn as a human.
- A model no global, zone or EQG archive has is read from `<code>_chr.s3d` on first use (`ModelArchiveStore`), since
  live's `GlobalLoad.txt` loads few of them. That archive shares the global animation donors, equipment and
  appearance settings. The active zone's own model still takes precedence over a remembered standalone model.
  Standalone libraries share an immutable equipment mesh only when their own archive leaves its source names
  unchanged. They release local equipment and dressed meshes at zone changes. An unused shared item expires
  after the next idle zone. Actors without a matching attachment point skip loading the item.
- With live and a classic folder, only these race codes have no model: HSN (race 216, RoF2's `ponightmare_chr`), MCR
  (race 656, `mcr_chr`) and race 72's PRE (live's boats are SHIP in `ship1`-`ship3_chr`). A server ships those
  archives.

#### Layers

All files are read through `GameDir` (`core/game_dir.h`), in layers: the active server's `servers/<profile>/assets/`
first, then the asset folder.

- A server file replaces the asset folder's file of the same name whole, so an archive (`.s3d`, `.eqg`, `.pfs`)
  replaces the whole archive.
- A file only the server layer has, such as a new zone, is found as well.
- Texture packs (`textures/<pack>/`) and the server's `maps/` are Hailstone's own files on top.

### Maps

The in-game map's files (`<zone>.hsmap` or `<zone>.txt`, `<zone>_1.txt` .. `_3.txt`, docs/dev-ui.md) are looked for in four places
(`game/map_files.h`). The first that has any of a zone's layers gives all four:

1. `servers/<profile>/maps/`: the player's edits on this server (the map toolbar saves here), or maps put there by hand
   for this server only.
2. `servers/<profile>/assets/maps/`: the server's maps, sent with its client files (`client_files/maps/` or
   `client_files/assets/maps/`) or added by hand. Under `[assets] player = off` only the ones the server sent count.
3. `maps/` in the Hailstone folder: the player's maps for every server.
4. The asset folder's `maps/`.

For native worlds only, within a source and map pack, a Hailstone `<zone>.hsmap` takes precedence over text layers.
A server can ship it in `client_files/maps/` alongside zone data in `client_files/` (`.hszone`, `.glb`,
`.hsaudio` and `.wav`). The toolbar saves edits to a native map in the same format in the player's
server maps folder. A corrupt native file disables editing for that load.

HSMAP v1 starts with the five ASCII bytes `HSMAP`, a version byte (1), then unsigned 32-bit counts of lines
(up to 500,000) and labels (up to 4,096). All multibyte fields are little-endian. Lines precede labels,
oldest first in each group. Each record starts with four bytes for layer (0–3), red, green and blue.
A line gives two world points, a label one. Each point is three 32-bit floats in Hailstone world X, Y, Z
order, finite and within ±1,000,000. A label ends with a size byte (1–3), an unsigned 16-bit byte length
(1–1,024), and that many UTF-8 bytes without NUL. Spaces and underscores are literal.

So a server's map replaces the player's global one, and an edit made on a server replaces both. Layers never mix
places: a server that sends only `<zone>.txt` shows no labels from a global `<zone>_1.txt` drawn for other geometry.
RoF2 reads one maps folder file by file; this is a deliberate difference.

#### Map packs

A map pack is a subfolder of `maps/` in any of the four locations above.

Choose **Map Pack** on the Map window's **Zone** tab in Modern. The **Map → Zone** shortcut in **Options → Interface**
opens that tab. In Gamepad, use the D-pad to focus the dropdown and A to open it. Gamepad also offers the setting
under **Options → Interface**.
The selection uses the per-character `[Main] MapSkin` setting in `UI.ini`.

The map looks in the chosen subfolder in all four locations first, then in the plain folders. **Default** uses
the plain folders. The list holds the subfolders of all four. It is read again each time you open the map or
view the Gamepad Options control, so a pack dropped in shows up without a restart. The last complete list stays
visible while the file reader scans the folders. Selecting a different pack saves edits to the previous pack first.
The reader waits for queued edits in both the chosen pack and Default before deciding which files to show.

#### Zone names

The layer files are named from the zone's short name, which the server sends (OP_NewZone). Stock short names are
lower case alphanumerics and `_`. A name that is not letters, digits and `_`, or is a Windows device name, is not used
(`core/zone_name.h`):

- the connection drops it at OP_NewZone (the zone then loads without scenery);
- the map reads and writes no file for it.

So a hostile server's `../` or absolute name cannot reach files outside these folders.

## Servers

The login screen lists the saved servers (`core/server_profile.h`, `src/ui/dev_screens.h`), with the last one used
(`login.profile`) picked; New, Save and Delete edit the list (the Modern pack's Servers card, the Gamepad pack's
Server settings). Find servers adds one from Hailstone's list of servers (docs/server-index.md).

- A server has a name, an address and port, and its accounts when "Remember me" is ticked. A password is never in a
  file: with "Save my password" it goes to the system keyring.
- `login.first_login_done` (hailstone.ini) is set by the first login that goes through; until then, and while no
  saved server keeps an account, the login screen opens on its first-start setup.
- `login.show_character` (hailstone.ini, on by default; the option `login_character`) shows the picked character in 3D
  behind the login card ([Login screen scene](graphics.md#login-screen-scene)). Its look (race, gender, face, hair,
  gear, weapons, tints and shroud) is saved with every character list, whatever the option says. A new character or a
  damaged line has no look yet; a deleted character's look goes with it.
- The folder id is made once from the name, so renaming keeps the folder.
- **Add-on UCS** sets one [shared add-on send limit](plugins.md#add-on-channels) for this server profile.
  In `server.ini` under `[Server]`, omit `addon_ucs_per_minute` to use the default of 3 sends per rolling
  minute. A server extension can replace that default while active unless `addon_ucs_locked=1`.
  Set `addon_ucs_per_minute` to 0 for Off or 1–1000 for a fixed limit. Any saved number, including 3,
  takes priority. Invalid entries fix the limit at 3. This choice applies to all accounts on the profile.
- The Assets row opens the server's `assets/` folder, where the player may add files beside the downloaded ones.

### Server files

A server owner puts the files the server needs in `client_files/`, beside `eqemu_config.json`, at the top or under
`assets/`. Both land in `servers/<profile>/assets/`:

- `spells_us.txt`, `eqstr_us.txt`, `dbstr_us.txt`, `Resources/SkillCaps.txt`, `Resources/BaseData.txt` and
  `Resources/GlobalLoad.txt`;
- changed or new zones (`.s3d`, `.eqg`, `.zon`, `.emt`), models, sounds, anything under the paths the client reads.

Beside them go `hailstone.cfg` and the folders `scripts/` and `plugins/` (docs/plugins.md), which land in
`servers/<profile>/` under the same names. Hailstone's server script (server/README.md) sends them; no web server is
needed.

#### The download

At a login's first zone-in the client asks the zone for the list (path, size, SHA-256) and, before asking for spawns
(`OP_ReqClientSpawn`), downloads what `servers/<profile>/` lacks (`net/server_files.h`). The loading screen shows
**Downloading server files** with progress and speed.

A file of `assets/` that the asset folder already has, the same size and SHA-256, is not downloaded:

- The asset folder's file of the name is hashed when its size matches, on the file thread. The file it would replace
  is compared: the asset folder's, or the classic folder's where that one comes first.
- Its hash is kept in `cache/asset_folder_hashes.txt` (path, size, modification time), shared by every server, so a
  file is hashed once whichever server lists it, and one that differs from a server's is not hashed again at each
  login.
- A match is recorded in `servers/<profile>/asset_folder_files.txt` (hash, size, the file's modification time, its
  place, and the asset folder's file) and is read from the asset folder as the server's file
  (`GameDir::set_overlay_links`). It counts as the server's everywhere the client asks (`GameDir::from_overlay`:
  revamped zones, the EQ menu, the files a live folder must match, maps, `[assets] player = off`).
- A copy of it in `servers/<profile>/assets/` is deleted, since GameDir would read it first: one added by hand, and
  one an earlier download left, whose space comes back.
- At the next login a file whose size and modification time are unchanged is not hashed again. One that changed (the
  asset folder was patched, or another folder picked) is no longer read as the server's, and is hashed again or
  downloaded.
- Not for the loading screen's pictures (`loadingbackgrounds/`), which are read from `servers/<profile>/assets/`
  itself.

1. The files come into `.download/` in pieces (32 KB, 32 asked ahead), each checked against its hash.
2. Only when all have come are they moved into place, and files the server no longer lists are deleted.
   If deleting a file fails, the sync reports the path and keeps the download record so the next login retries it.
3. When something in `assets/` changed, the client rereads its files before the zone loads (`GameDir::rescan`).

A broken-off download keeps the complete files for the next try and leaves the folder as it was.

A server without the script does not answer. The client finds that out from the order of the zone's other answers
(`GameConnection::probe_server_script`): after the list it asks for the script's settings, then for the tributes, which
EQEmu itself answers. A tribute answer with no list and no settings before it means no script, and the zone-in goes on
at once. Otherwise it goes on after 5 s, with what is there: a server without tributes, or one whose world sent
Hailstone's handshake. A server that sent files before always gets 30 s, since its zone may be hashing new ones. A list
that comes after the wait has ended is not used, but the next login waits the 30 s for it.

A login without a saved server (a `--user` test login, or a launcher's login) downloads nothing but the server's
`hailstone.cfg`, at most 1 MB, into `servers/<profile>/.admission/`, only to read `[client] deny` (docs/plugins.md). It
waits for the list as above. `hailstone.cfg`
is hashed again at every login, so a copy edited by hand is replaced by the server's.

#### What it trusts

Paths must be relative. Refused:

- `..`, and parts starting with `.` or ending in `.` or a space (Windows drops those, so `evil.exe.` would land as
  `evil.exe`);
- Windows device names, on every platform: `CON`, `PRN`, `AUX`, `NUL`, `CONIN$`, `CONOUT$`, `COM1`-`COM9`,
  `LPT1`-`LPT9` and `COM`/`LPT` with a superscript 1 to 3, in any case and with any extension
  (`core/windows_names.h`, which the zip reader of updates and add-ons applies too);
- programs and scripts (`.exe`, `.dll`, `.so`, `.lua` ...), except Lua and data in `scripts/` and this platform's
  libraries and data in `plugins/` (other platforms' are skipped). What those may do is up to the server's
  `hailstone.cfg` (docs/plugins.md).

How much it may write is bounded too, since a size in the list is the server's word (up to 4 GB a file, 65536 files):

| Setting (hailstone.ini) | Default | Past it |
|---|---|---|
| `assets.server_files_max_file_mb` | 2048 | the file is refused like an unsafe name |
| `assets.server_files_max_total_mb` | 16384 | the sync fails before anything is written, leaving the old files |

These are Hailstone's bounds (`ServerFileSync::Limits`), far above the largest server measured (below).

Files the player added by hand stay unless the server lists the same name; one that matches the server's hash is kept.
`server_files.txt` records each file with its modification time: one whose time changed (edited by hand) is hashed
again, and downloaded again when it no longer matches. A record from an older client, without times, is taken as it is
once. Files are hashed on the file thread (`core/file_writer.h`), never on the frame. The loading screen shows
**Checking server files** with the MB hashed.

#### On a live asset folder

On a live asset folder a RoF2 server's `client_files/` needs the RoF2 files live lacks or changed (above):

- the five files the server must match;
- the classic zones live replaced, and the zones whose geometry differs;
- RoF2's per-zone `_chr.s3d` model archives.

Measured against a dev server: 612 files, 1.1 GB, about 70 s at 16 MB/s.

#### Speed

Packets are already compressed (EQEmu's `Network:CompressZoneStream`, on by default) and so are the archives, so
compressing the files again would gain about 5 %. Speed comes from asking ahead:

- During the download the zone session sends acks and requests at once instead of holding them 150 ms
  (`Session::set_no_hold`; 2.6 MB/s with the hold, 8.4 MB/s without).
- 32 pieces are asked ahead, into a 2 MiB socket receive buffer.

A missing piece is asked for again (`ServerFileSync::kChunkRetry`, `kChunkRetries`) at once when a later one has come
(the script answers in order), or after 3 s with nothing.

- A piece skipped again after 5 requests fails the sync.
- A server that just goes quiet fails it once 30 s pass with nothing from it (`kChunkTimeout`).

Either way the zone-in goes on with the old files.

When the server's files change during a download (its list id moves on), the script answers with a stale error and
the download restarts on the new list; more than three restarts in one sync fail it.

#### Window title

The OS window's title is the picked server's name ("Hailstone" before one is picked), and in the world
`<server> - <character>` (`client_window_title`). A character with several classes (multiclass, a server extension)
shows them: `<server> - <character> [War/Clr]`.

#### Reloading at login

Logging in applies the server's layer to the `GameDir`. When the layers change, what was loaded before the login is
read again (`ClientApp::reload_server_files`): login strings, stat tables, UI art, the audio system (`snd*.pfs`,
soundassets, mp3index, racedata) and sound events, global model and object archives and the on-demand index, spell and
item icons, the game menu and spell particles. Zones read their files as they load.

#### The world list

The server list shows each world's name and whether it can be joined, never its player count: no UI pack is given the
count (`hs.ServerSelect`). A test login's transient profile keeps a `worlds.ini` too, but no `server.ini`, so it stays
out of the list.

#### Box sets

A server keeps any number of box sets in `servers/<profile>/boxsets.ini` (`core/box_sets.h`): `[Boxsets] last=` the
set the screen shows, and a `[Set:<name>]` section per set with `pacing` (`ready` or `delay`), `delay` (seconds, at most
600), `max_loading` (1 to 64), `launcher`, `background_fps` (0 the window's own setting, -1 paused) and
`relaunch`, then `entryN=account|world|character|tag|flags` in order (`flags` holds `off`, `min` and `box`, the last
starting the entry as a headless box, `hailstone_box`, instead of a window). A set has at
most 512 entries. No password is ever in the file or in an export: each account's password stays in the system
keyring. Until the file is first written, the accounts ticked for the old single box set (each account's `box` in `server.ini`) show
as one set called "Box set".

A MacroQuest AutoLogin database (`config/login.db` in the MacroQuest folder) imports as box sets (`ui/mq_import.h`). It
is only read; while MacroQuest runs, SQLite may keep its usual `-shm` file beside it.

- A profile group becomes a set, its characters in MacroQuest's order, on or off as there. A set name already taken gets
  `-imported` after it, and a later import replaces that `-imported` set whole.
- MacroQuest knows a world by its short name. The one whose long name the login server lists is matched; for any other
  the player picks the world, or leaves its characters out. MacroQuest does not say which login server an account is
  on: everything goes to the server picked on the login screen.
- An account is in a set once: of several characters on one account the first that is on goes in.
- The accounts' passwords go to the system keyring. With a master password (an Argon2id hash in the file) they are read
  only once it is typed; it is not kept. An account whose password came from an import has `password_imported=1` in
  `server.ini`, and only such a password, or a missing one, is replaced by the next import. Typing and saving another
  password removes the mark.
- Hotkeys, game folders, client ini files and launch arguments are not imported.

While a set plays, the window that started it and each window it started talk through files in
`cache/box/<server>/`:

- `<account>.lock`: held by the window that plays the account for as long as it runs (an exclusive lock, which the
  system lets go when the process ends, a crash included, as the actor mesh's presence does). A status whose lock no
  process holds counts as gone; a hung window still holds it and counts as running.
- `<account>.status`: `[Box] state, character, note, beat`, written by the started window when its state changes, and
  only then (`core/box_status.h`). The starting window writes its own too while it plays a character of the set, so
  another window's Box Set counts that character as online.
  A headless box (`hailstone_box`) adds `stream_port`, `epoch` and `build`: where its stream link to the display
  publishes, its run's 32 hexadecimal digits (`net/box_link.h`), and the build it runs (a display attaches only to a
  box of its own build).
- `display.lock` and `display.stream`: held and written by the display, the window that keeps the headless boxes'
  copies; `display.stream` is `[Display] port`, where its stream link publishes. A box reads it only while the lock
  is held.
- `<account>.cmd` holds the latest `focus` or `quit` from the starting window. The child renames it to
  `<account>.cmd.reading` before reading it, so a new command can arrive while it handles the first.
  A failed read is retried. A fresh launch clears both files.

The windows write these files on the file thread and read them on its reader thread (`core/file_writer.h`), not on the frame.

A copy of a character's settings (the Box set's Copy settings) backs up every file it replaces or adds first, under
`servers/<profile>/copy-backups/<date>-<time>/`, with a `manifest.txt` naming the characters written and their files.
Undo puts the last copy's files back and removes the ones it added. The parts and their files are:

| Part | Files |
|---|---|
| Window layout | `UI.ini`, `hailstone-windows.ini`, `ui-<pack>.txt` |
| Hot buttons and socials | `hotbuttons.ini`, `HB_<n>.ini` |
| Chat | `chat.ini` |
| Options | `options.ini` |
| Client settings and keys | the character's `hailstone.ini` |
| Lua scripts' autorun | `scripts.ini` |
| Window and frame rate | only `window.*`, `display.window_mode`, `display.resolution`, `display.max_fps` and `display.background_fps` of the character's `hailstone.ini`, set in the target's own file (nothing more with Client settings and keys) |

Window and frame rate merges keys rather than replacing a file: the target's other settings and keys stay. A target
that has no `hailstone.ini` yet (a character that has never logged in) gets one that starts with `hailstone.ini`'s
keys that are not shared, as its first login would, then the copied keys. The window's place is copied too, so the
target's window opens where the source's does until it is moved. `window.*`, the mode and the resolution are read from
a character's file only in a box set's windows.

#### Deleting a server

Delete moves the server's folder to `servers/.deleted/<id>-<date>-<time>/` in one rename, so nothing is half deleted
when a file is held open, and moving it back restores it.

#### Command line

- `--server <id or name>` picks a saved server. With `--host`/`--port` as well, those give the address for this run
  (a test login saves nothing).
- `--user` with `--host` and `--port` logs in to a transient server that is never saved. Its characters' files go to
  the folder made from the world's name (`profile_id_for_world`), or to `servers/_transient-<id>/` when a saved
  profile has that id for another address (`transient_profile_id`).
- The `--ui-demo login` screen works on copies of the saved servers in a scratch folder and saves nothing.

#### Characters' files

One login server can list several worlds, and a character's name is unique only on its world, so each character's
files are in `servers/<profile>/characters/<world>/<name>/` (`core/character_files.h`).

`<world>` is the listed world name with characters other than letters, digits, space, `-`, `_` and `.` made `_`
(`world_folder_name`). Maps stay per server. The files keep the RoF2 client's formats:

| File | What |
|---|---|
| `UI.ini` | window places, chat windows, and the class color palette shared by the interface packs |
| `hailstone-windows.ini` | Hailstone: Dear ImGui's own window places, sizes and tables while the character is in the world: the plugins' and scripts' windows (E3's under HSMono). A character's first entry starts from the shared file's places; the shared file is used again at character select. Each box window's character keeps its own |
| `hotbuttons.ini` | the original's character ini (`<name>_<server>.ini`): hot buttons and socials, and the blocked buff lists (see below) |
| `BZR.ini` | trader prices |
| `BART.ini` | barter buy lines and welcome text |
| `HB_<n>.ini` | saved hotbar sets |
| `AddressBook.txt` | the mail address book |
| `IgnoreList.txt` | the mail ignore list (the address book's Ignore button), the same format |
| `GuildNotes.txt` | the guild window's personal notes ("%08X %s %s" lines) |
| `recent_teammates.ini` | Recent Teammates keeps up to 40 group rosters and private notes for the players still in them. Each character has its own history on each server. |
| `chat.ini` | chat filters and user colours |
| `nameplates.txt` | Applied nameplate layout, shared idle fade override and named profiles. A fresh character has Classic configured with custom plates off. Idle fading also applies to standard names. If this file is absent, Hailstone checks the character's Crest settings. |
| `options.ini` | the game options (Options window, /hidecorpses, /lootnodrop, /trackplayers, /log ...) |
| `<name>_<character>_<server>.txt` | the chat log (/log; `eqlog` unless named), named as the original names it so log parsers read the player and the server from the name. `<server>` is the server's short name (`__ServerName`), from the world's OP_LogServer before a character is chosen, so a session writes one file; Hailstone uses the login's server name when the server sent none. Hailstone: written by a thread of its own, not the frame; a line after a quiet second goes out at once, the lines after it together a second later, so a parser reading the file is at most a second behind (the original writes and flushes each line). A plugin's or a script's own lines (`print`, `/echo`, `WriteChatf`) are not in it. Kept open while logging; `/log off` closes it once its lines are out |

The blocked buff lists in `hotbuttons.ini` are `[BlockedSpells]` `BlockedSpellID0..29` and `[BlockedPetSpells]`
`BlockedPetSpellID0..29`, -1 for an empty slot, sent to the server at each zone-in.

The asset folder's `defaults.ini` and `UI_<name>_<server>.ini` are read as defaults under these files
and never written; so are its `userdata/AddressBook.txt` and `userdata/IgnoreList.txt`, the books a character starts
from when it has none.

For nameplates the first existing store takes precedence. Hailstone checks `nameplates.txt`, then the same
character's `plugin-config/crest/crest-settings.txt`, then the archived Lua Crest file under
`scripts/config/crest/crest/characters/` in the client data folder. The archived filename and parent directory
encode the exact character name and login world's host and name as hex. Hailstone reads the Lua file as saved table
data. Applying or editing named profiles saves `nameplates.txt` and leaves both Crest files intact.

Copy Layout's **Nameplates** option uses the same source order. It can look up an archived Lua Crest file for another
character on the current world. A successful copy replaces the destination's `nameplates.txt` and applies the
layout immediately. A missing or invalid source leaves the destination's saved nameplates intact.

#### Character settings import

Use `/import` while playing the character that should receive the settings. Select the source character and world
from the configured game data folder. **Import all** selects every setting. **Preview import** starts with the same
selection and lets you clear a setting or an entire file.

| Source INI | Active character files |
|---|---|
| `<name>_<server>.ini` | `hotbuttons.ini` for socials, hotbars, abilities, loadouts, blocked buffs and other character data |
| `UI_<name>_<server>.ini` | `UI.ini` for the compatible window and chat layout |
| `BZR_<name>_<server>.ini` and `userdata/BART_<name>_<server>.ini` | `BZR.ini` and `BART.ini` for trader prices and barter settings |
| `userdata/HB_<n>_<name>_<server>.ini` | `HB_<n>.ini` for saved hotbar sets |
| `eqclient.ini` | `chat.ini`, `options.ini`, and the character's `hailstone.ini` for supported filters, colors, game, display, audio and mouse preferences, and key bindings |

Trader prices from `[ItemToSell]` refresh for the active character as soon as they are imported or restored, including
when an add-on has prepared and hidden the stock Trader window. Finish starting or end an active Trader session before
replacing those prices.
Add-ons can set an individual copy's price in `[ItemInstanceToSell]` in the character's `BZR.ini`. The key
identifies the item and its server serial. Clearing one copy saves a zero for it. Stock `[ItemToSell]` imports
update the default price for copies without a specific override. Setting a group price in the stock Trader
window replaces the overrides of matching copies currently in the satchels.

Character and layout INIs also supply their relevant game options. Original values without a Hailstone mapping,
including legacy interface defaults, are retained in `imported-settings/` or in the corresponding character INI.
Modern and Gamepad use their own window placement for pack-specific windows. Blocked buff settings are read on zone-in.
Social commands and hotbar values are copied as written, including unfamiliar commands and unresolved references.
Social commands run when you activate their buttons in play; a command line keeps its trailing spaces, while button
codes, labels and names are read without them, so a blank-only value is an empty slot. Under **Import all** an empty
slot in the source is copied too and clears the button in that slot. The original's sensitivity slider
(`MouseSensitivity`, 1..8) is not Hailstone's mouse sensitivity scale and the anonymous / roleplay state is the
server's, so those two are kept in `imported-settings/` rather than applied. The source files are read-only.

Both import paths show the existing and incoming values for selected replacements. **Confirm overwrite and import**
authorizes those replacements, including any scripted social occupying an imported slot. Hailstone backs up affected
files under `import-backups/` before writing. **Restore backup** brings back the files the import wrote while those
still match the imported revision; a later change to a file it only checked (the window layout saving itself, a Lua
social added to an imported slot) does not stop it. Changes made after the preview require a new review.

## Builds and installs

A build makes the same folder at `build/hailstone/`: the binary, `renderers/`, `shaders/`, `ui/`, `icons/`, `pictures/`,
`fonts/`, `CHANGELOG.md`, `browser/` (with `HAILSTONE_BROWSER`), the runtime DLLs on Windows, `libMoltenVK.dylib` on macOS, and
the example plugin in `plugins/`. Run it as `build/hailstone/hailstone`; it keeps its `hailstone.ini`, logs and
servers beside the binary. `hailstone_box` (a character played without a window; docs/research/headless-boxes.md, in
progress) is built beside it and shares that folder. The tools (`pfsdump`, `hailstone_check` ...) and the tests stay
in `build/`.

The server plugins (projecthailstone/hailstone-nms; Project Triune's, private) are add-ons (docs/addons.md). Cloned
into `plugins/nms/` or `plugins/projecttriune/`, each builds into `build/hailstone/plugins/` and its tests join
`hailstone_tests`.

#### cmake --install

`cmake --install build --prefix <dir>` writes the shipped parts only:

- `<dir>/hailstone(.exe)`, `renderers/`, `shaders/`, `ui/`, `icons/`, `pictures/`, `fonts/`, `CHANGELOG.md`;
- `browser/` (about 390 MB on Linux with `libcef.so` stripped);
- the shared libraries the build made (`hailstone_runtime`, `imgui`, and SDL3 when fetched), found through an rpath of the binary's folder;
- on macOS, `libMoltenVK.dylib` and its `MoltenVK-LICENSE.txt`, loaded from beside the binary
  (`platform::bundled_vulkan_library`).

The example plugin is a separate component (`--component examples`), and so are the server plugins when checked out
(`--component nms`, `--component projecttriune`). A release includes no server plugin.

An install over the same folder replaces only the shipped parts. The updater (docs/updater.md) does the same and
refuses any package that would write one of the player's files or folders (`app::is_player_path`: `hailstone.ini`, `servers/`, `logs/`,
`maps/`, `scripts/`, `textures/`, `ui-data/`, `ui-addons/`, `ui/settings/`, `ui/loadingbackgrounds/` ...). A folder
with a CMakeCache.txt beside it (a dev build's `build/hailstone/`) never updates itself.

CI builds nothing but macOS (docs/ci.md). A release's folder is installed and packed locally, the macOS one from the
macOS workflow's artifact (docs/updater.md "Making a release"), without the server plugins.

## The first start

Every start makes the data folder and these folders when missing (`platform::create_data_dirs()`): `ui/settings/`,
`plugins/`, `scripts/config/`, `scripts/lua/`, `scripts/lua_modules/`, `textures/default/`, `maps/`, `servers/`, `logs/`, `screenshots/`, `bug-reports/` and
`cache/`, so the player can see where plugins, scripts, texture packs and maps go.

Existing ones are left alone; one that cannot be made is logged and the start goes on. Each writer also makes its own
folder before writing, so deleting one while Hailstone runs is harmless.

A new install's graphics settings are fitted to the computer's GPU and CPU tier before first use (docs/graphics.md
"Detected settings").

#### Older builds' files

Older builds' per-user folder (`~/.config/hailstone`, earlier `~/.config/nms-client`) is no longer read or copied
from; it can be deleted.

Files in the older `servers/<profile>/characters/<name>/` are copied once, atomically, to
`characters/<world>/<name>/` for the first world a character of that name enters while no `characters/*/<name>/`
exists (`adopt_unsorted_character_files`); the older folder is left as it was.

Chat filters and colours are read from the character's `chat.ini` over the shared defaults saved at first start.

## Screenshots, the pipeline cache, crash and bug reports

#### Screenshots

The screenshot key saves the next frame as `screenshots/hailstone-<YYYYMMDD>-<HHMMSS>.png` (local time; `-2`, `-3`
... for more in the same second).

- It is the key map's Screen Capture command (`SCREENCAP`), unbound by default except in the third set (NPAD -).
- Print Screen takes one too, on every screen, unless the player gave that key to another command.
- `/screenshot` does the same.
- For an ordinary screenshot the frame slot owns the readback until its fence signals. The file thread converts
  the pixels, chooses a free filename and writes the PNG. A capture needed immediately by another operation waits
  for the frame.
- `--screenshot FILE` (the test runs) writes FILE, a relative one under `screenshots/`.

#### The pipeline cache

The Vulkan pipeline cache is read from `cache/pipelines.bin` when the device is made and written back (through a
temporary file) at close (`render/pipeline_cache.h`). The file is used only when it is whole (size and hash match) and
the same GPU and driver made it (vendor, device, driver version and the driver's cache UUID); otherwise the cache
starts empty and the file is replaced at the end of a clean run. Compatible data survives client updates. If the
driver rejects valid saved data, the renderer retries with an empty cache. If that also fails, it can build
pipelines without a cache. A device loss skips the save. The driver's own cache is left alone.

The Metal renderer keeps its own in `cache/metal-<key>-<n>.pipelines`: a key per GPU, macOS version and set of shaders,
and a file for each run that compiled new ones, written while playing on a background queue (docs/graphics.md "Metal").
The others' files are deleted at the start.

#### Crash reports

A crash (a fatal signal on Linux and macOS, an unhandled exception on Windows, or an unhandled C++ exception) writes
`logs/<log's name>-crash.txt`, named after the log the run writes at that moment (`20261226-112715-45204_Bob_server.log`
gives `20261226-112715-45204_Bob_server-crash.txt`; before a character is in the world, the start-up log's
`...-hailstone-crash.txt` or `...-box-crash.txt`). The time in the name is the run's start; the crash's is in the
report. Without a log file it is `<YYYYMMDD>-<HHMMSS>-<pid>-crash.txt`, the crash's time in UTC. It holds:

- the build (`core/build_info.h`: version and commit), the time and what happened;
- the log's path and its last 16 lines;
- on Linux the program's GNU build ID (`build-id:`) and the stack where glibc has one; `tools/symbolize_crash.py`
  names a release's frames from the symbol files kept when it was built (docs/hardening.md "Crash reports from
  release builds").

On Windows a minidump, `<log's name>-crash.dmp`, goes beside it (`platform/crash_log.h`): call stacks, registers and the
module list. It goes into bug reports unchanged, so it holds no heap (not the password field, the session key or a
plugin's `auth_key`) and, of the stacks, only the pointers a trace needs (`MiniDumpFilterMemory`). The password is
also overwritten once the login server has taken it.

A stack overflow is reported on the main thread and on threads that make a `CrashStack` (`core/latest_jobs.h`).

After the report the previous handler runs (a core dump, a sanitizer's report, or on Windows the C++ runtime's).

#### Start-up errors

An error that ends the run without a crash (no Vulkan driver, no qualifying GPU, no window, missing shaders) is logged
and shown in a dialog (`app/startup_error.h`) with the kind of problem, the usual fix, the error and the log's path.
When no GPU qualifies, it names each GPU and what it lacks (`render/gpu_requirements.h`). The test runs (`--frames`,
`--bench`, `--screenshot`) show no dialog.

#### Bug reports

Bug reports are zips in `bug-reports/` for the player to post in the bug report forum (`app/bug_report.h`).

The bug report window (`/bugreport`) hides for the frame it opens on, so its screenshot shows what the player saw.
Send gives the server its copy (`OP_Bug`, as the original) and saves `hailstone-bug-<YYYYMMDD>-<HHMMSS>.zip` (local
time) in the background, then offers Open Folder and Copy Summary.

The start after a crash bundles the crash report and the crashed run's logs (the file its `log:` line names and the
others of that run, by their `<start>-<pid>` prefix) into `hailstone-crash-<...>.zip`, and shows the crash report
window for a note.

A zip holds:

- `report.txt`: the player's words, the build, system, GPU and driver, display, UI, server, world, character, zone,
  place and target;
- `summary.md`: a forum post under Discord's 2000 characters (Copy Summary);
- the crash report;
- the logs: this run's (the character's file, with the start copied in, the start-up file and any other
  character's file this run wrote), then the character's last run's;
- `hailstone.ini` and the UI's settings, with keys naming a password, token, secret or session blanked;
- the window's screenshot (at most 1920 wide) and the player's own from the 15 minutes before.

It stays under 9.5 MB, below Discord's 10 MiB upload limit. What does not fit (the screenshots first, then a log cut
to its end) is named in `report.txt`.

The report is posted in public, so every text in it is scrubbed:

- every saved or played login account name becomes `<account>` (a whole word, any case);
- the home folder (`platform::home_dir()`) becomes `~`, and its name (on Linux the system account name) `<user>`
  where it is a folder name elsewhere (`/run/media/<user>/`);
- every saved server's address, and this login's, becomes `<server>` (the whole name, any case); `report.txt` names
  the server by its saved name, not its address;
- every LAN address (10/8, 172.16/12, 192.168/16, 100.64/10, 169.254/16) becomes `<lan>`, a zone or chat server's too;
- the client no longer writes chat to its log; in a log from an earlier version (`hailstone.1.log` to `.3.log`) and
  the crash report, the words of every chat line (`[info] chat: ...`, with or without the time before it) are taken
  out; the line stays.

A Windows `.dmp` goes in unchanged (see above); screenshots are not touched.

#### UTF-8 on Windows

On Windows the programs carry a manifest that makes UTF-8 their ANSI code page (Windows 10 1903 and later; MSVC-style
linkers, `cmake/utf8.manifest`), so a data or install folder with any characters in its name works. The folder choice
itself reads the environment and the binary's folder as wide or UTF-8 text, so it works on older Windows too.

## Hailstone world packages

A server can supply `<shortname>.hszone` at the root of its asset overlay. The same layout works in a
standalone viewer folder. If the asset index contains a same-name S3D or EQG anywhere, the existing stock
selection rules apply, including the safe-point test for revamped zones. The native reader runs only when
both are absent. It reads ZIP members in memory. The stock grass rules and DDS path remain in place.
Only native terrain treats a PNG colour tile as a continuous grass mask. Models from a native zone stay out
of the shared character cache. Companion files are described in [characters](formats/characters.md),
[sky](formats/sky.md), [audio](formats/audio.md) and the map section above.

### HSZN version 1

Use an ordinary stored or deflated ZIP with unique lowercase paths. The reader limits the archive to 32,768
entries, 32 MiB per expanded entry, 512 MiB expanded in total and 128 megapixels of PNGs (at most 4096 per
dimension). No ZIP64 or encryption. Number fields below are little-endian unsigned 32-bit integers unless
marked byte or float (IEEE binary32). Strings are zero-terminated ASCII. Coordinates are right-handed,
north +X, west +Y, up +Z. A vector is three floats. The root `world.bin` contains, in order,

1. Four ASCII bytes `HSZN`, version 1, short name string matching the requested zone.
2. Tile counts X and Y, quads per side Q, origin X and Y, grid spacing and water height (last four floats).
3. Four bytes for sky (0 indoors, 1 outdoors) and RGB fog, three floats for fog near, far and density,
   then the water normal PNG name or the empty string.
4. Model count, then for each model its stem string, primitive count and a solid byte (0 or 1) per primitive.
   Each `<stem>.glb` uses glTF 2.0 Y-up triangles, PNG base colours stored in the ZIP root and optional
   MASK cutouts. Vertex RGB encodes grayscale exposure. The reader converts Y-up to world Z-up.
5. Instance count, then zero-based model index, absolute position vector, yaw in degrees about +Z and
   uniform scale (both floats) for each instance.
6. Volume count, then destination point number (multiples of ten, zero for water), centre vector and
   full size vector per axis-aligned box. Light count, then position vector, RGB vector and float radius
   per light. No trailing bytes.

Each `tiles/N.bin` uses N = row * tile count X + column. Store (Q+1)² triples of floats for height and
its X and Y derivatives, X changing fastest, followed by the same number of RGB byte triples for tint.
Shared edge samples repeat. Split each quad from its low-X low-Y corner to its high-X high-Y corner.
A byte gives the number of layers (1–4). Each has a detail count byte (1–3), a float repeat count,
then one PNG filename string per detail. Layer L starts at zero. Supply a 64×64 colour image named
`__terrain_N_L_c.png`, with alpha for overlays, and a matching `_m.png` with RGB weights for multiple
details. Only the base layer is solid. Water is a horizontal surface on tiles dipping below the waterline.
