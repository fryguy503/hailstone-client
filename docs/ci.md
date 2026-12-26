# Continuous integration and local builds

GitHub Actions runs checks only (`.github/workflows/ci.yml`), on every push to `main`, `cloud/**` or `claude/**` and
on pull requests to `main`. Each job runs one group of `tools/checks.sh` (`tools/checks.sh <group>`; with no group,
all of them), so the same checks run locally and in `tools/premerge.sh` ("Before a merge" below). A new check goes
into `tools/checks.sh`, not into the workflow alone.

- `core-names`: `tools/check_core_names.py` checks that the client's sources name no server outside comments. Lua
  long strings and C++ raw strings count as code, and Objective-C++ and the ini, JSON and text files under those
  folders are scanned too.
  - The old names pass only in their own spellings (`nmsc`, `NMSC_`,
    `nms-client`), so `NMSChat`, `kNmsCombatOp`, `HSNMS_OP` or `kHSNMSFlag` fails (tests/server_tools_test.cpp).
  - A digit separator (`1'000`) opens no character literal, so a comment after it is still one.
  - The build files and `tools/` are not scanned: `CMakeLists.txt` names the NMS plugin's clone on purpose
    (`plugins/nms`, `HAILSTONE_NMS_*`), to build and test it beside the client.
  - The one exception, let through by file and exact line shape: the updater's table of files old releases shipped
    under `plugins/nms/` (`retired_release_files()` in `src/app/update_install.cpp`).
  - `tools/gen_forwarding.py --check`: `src/net/forwarding_rof2.inc` is what `tools/data/forwarding_rof2.txt` gives,
    and that file decides every RoF2 opcode (a headless box's forwarding table, docs/research/headless-boxes.md).
- `layers`: four debt checks, each with its list, and their Python tests (`tests/test_debt_checks.py`,
  `tests/test_check_comment_paths.py`, `tests/test_check_unused_functions.py`).
  - `tools/check_layers.py`: no source under `src/` includes a header from a higher row of the layers
    (docs/plan.md "Architecture"). Comments do not count. The upward includes made before the check are listed in
    `tools/data/layer_exceptions.txt`, `<file> <header>` per line. An include not listed fails, and so does a listed
    one that is gone: a fix removes its line (`tools/check_layers.py --update` removes every such line and never adds
    one). A new folder under `src/` fails until it is given a row.
  - `tools/check_path_strings.py`: `path::string()` and `generic_string()` throw on Windows for a character the ANSI
    code page lacks (`core/path_utf8.h`). The calls already there are counted per file in
    `tools/data/path_string_counts.txt`. A file with more fails, and a file with fewer fails until its count is
    lowered (`--update` lowers counts and never raises one).
  - `tools/check_comment_paths.py`: a path with a folder and a known extension named in a comment under `src/`,
    `ui/` or `tests/` must exist; code and strings are not read. Files of other projects and example names are
    listed in `tools/data/external_paths.txt`, one per line (`folder/*` covers a folder). A line may be added only
    for a file of another project, never for one of ours: a dead reference of ours is fixed instead. A line that
    covers no dead reference fails, and so does a `folder/*` of a folder this repository has.
  - `tools/check_unused_functions.py`: a function declared in a header under `src/` whose name appears nowhere else
    in the code than its own declarations and definitions is unused. Unused functions are listed in
    `tools/data/unused_functions.txt`, `<name> <header>` per line. A function not listed fails, and so does a listed
    one that is used, gone or in another header: a line may be added only for a function kept on purpose (a rule of
    the original client with no caller, something not wired up yet, or a call from another repository that builds on
    this code). `--update` removes redundant lines and never adds one.
- `wiki`: the documents the wiki is built from.
  - `tools/sync_wiki.py --check`. Every document of `docs/`, `CONTRIBUTING.md` and `server/README.md` has a wiki
    page, and no link points at a missing file (docs/wiki.md).
  - `tools/check_doc_headings.py`: a quoted section name after a document mention (`docs/x.md "Heading"`, also
    across a line break and comment markers) must appear as whole words in a heading or a bold point of that
    document, and a markdown link's `#anchor` must be a heading of its `.md` target. Documents named that are not
    here (often another repository's) are skipped. `tests/test_check_doc_headings.py`, the script's tests.
  - `tools/check_unknowns.py`: every entry of `docs/unknowns.md` has exactly one of the tags `player`, `server` or
    `trace` right after its bold name (the file's header), and `tests/test_check_unknowns.py`, the script's tests.
- `ui-api`: the shared UI contract's generated files are fresh.
  - `tools/migrate_ui_api.py --check` (the shipped packs call `hs.UI`) and its `--mock-adapter --check`
    (`tests/lua_ui_api_mock.lua`).
  - `tools/gen_ui_api_docs.py --check` (`docs/ui-api-reference.md`; it links each binding's file, not a line, so
    unrelated edits do not make it stale).
  - `tools/check_public_api.py` compares the plugin SDK and UI catalog with `tools/data/public_api.json`.
    It checks the main and included SDK declarations, the upscaler, enum values, exports, packing,
    native loader callback names and signatures, widget registrations, UI aliases, constants, outer gates
    and hook policies. It records script module `hailstone` registrations, including their kinds, the
    mapping of raid flags to SDK constants and the `nameplates` table members and version.
    It checks the `mq` completion lists and versioned Lua service methods too.
    It also records documented call parameters and direct Lua stack operations as change signals. This check
    cannot prove compiler-specific offsets, callback behavior or all return paths. Keep the compiled older
    plugin fixtures, widget value checks and both pack tests. The MQ Lua test loads both `mq` and
    `hailstone` and checks member kinds.
  - Add new names and append table entries with a matching snapshot in the same change. Run
    `python3 tools/check_public_api.py --update` and review the diff. This accepts compatible additions
    only. CI fails on a stale snapshot so every addition gets checked from then on. Use
    `python3 tools/check_public_api.py --snapshot` to inspect the current declarations without writing.
    Review any incompatible change and its migration under the [plugin compatibility rules](plugins.md#compatibility-baseline).
  - The Python tests of those tools and of `tools/make_addon.py`'s UI, animation and autoload packages
    (`tests/test_public_api.py`, `test_migrate_ui_api.py`, `test_gen_ui_api_docs.py`, `test_make_addon_ui.py`,
    `test_make_animation_addon.py`, `test_make_addon_simple.py`, `test_make_addon_autoload.py`).
  - `tests/test_make_update.py`: `tools/make_update.py` keeps out of a package exactly the paths the client's
    `is_player_path` refuses, and refuses a binary without the release key; `release_options.sh` names that key.
  - `tests/test_release_tools.py`: the release packers' versions, names and contents (`tools/make_addon.py` and
    `tools/make_update.py`).
  - `tests/test_perf_track.py`: `tools/perf_track.py` reads the client's `bench:` line and flags a rise against the
    last nights only past both of its thresholds ("Nightly performance").
  - `tests/test_renderer_parity.py`: `tools/renderer_parity.py` compares two renderers' pictures and frame times
    correctly, with made-up clients (docs/graphics.md "Direct3D 12").

One workflow builds: `.github/workflows/macos.yml` ("macOS arm64" below), for the platform Linux cannot build,
started by hand or by a push to a `macos/**` branch.

Everything else is built and tested on the developer's machine, to save Actions minutes (the old build legs are in
the workflow's history), or on a maintainer's machine registered as a runner ("Self-hosted build" below).

## Add-on developer tools

### Look up an interface and check requirements

Run `tools/addon_api.py` with Python 3 from the client checkout. It reads the reviewed
`tools/data/public_api.json` offline, without running an add-on. Use `find` for a case-insensitive
substring of a name and `check` for exact names. To test an older client, save its snapshot and
give it to `--snapshot`. An optional `--against` compares the selected entries to a reference
snapshot, for example the release you built against.

```sh
python3 tools/addon_api.py find spawn
python3 tools/addon_api.py check mq.delay hailstone.service service.spawns.1.page
python3 tools/addon_api.py --json check sdk.PluginHostApi.get_service sdk.HailstoneSpawnsV1.page
python3 tools/addon_api.py --snapshot target.json check --against reference.json sdk.PluginHostApi.get_spawn
```

| Prefix | What to search |
|---|---|
| `sdk.` | C records, fields, callback signatures, exports and constants |
| `loader.` | Plugin entry points the client looks up |
| `mq.`, `hailstone.` | Lua module members |
| `service.` | Lua methods qualified by service name, version and method |
| `hs.UI.`, `ui.` | UI pack calls with documented parameter names when available, widgets and flags |

The exit code is 0 for a match, 1 for missing or changed entries, and 2 for an invalid command
or unreadable snapshot. `--json` returns `entries` and `errors` for add-on CI. A missing name may also
mean an older snapshot did not record that interface. The comparison uses recorded declarations.
Checking a whole C record includes all fields, so an appended optional function changes the result.
Check individual methods to allow unrelated additions. A field number identifies its declaration
order in the record. To check binary compatibility, still build and load the plugin.
Lua checks cover names and recorded metadata. Test permissions, callback results and argument
handling at runtime.

### Profile callbacks in the client

In the world, press **Ctrl+Shift+D** to show **Plugins & Lua**. Select **Profile callbacks**,
exercise the add-on, then clear the checkbox to hold the totals. Capture continues while the window
is hidden. **Reset timings** clears the samples for every loaded plugin and script. Each instance starts
fresh on reload. Sampling starts off and needs no timer reads while off.

Every row shows the count, average and peak in microseconds and total in milliseconds after the first
sample. Scripts also show current Lua allocator usage in KiB, even with capture off. The timer covers
an outermost native callback or a protected Lua call or resume. Time spent yielded between resumes
is excluded. Elapsed time includes synchronous work by the host and any other add-on called within
the sample. Nested calls to the same instance count once. Adding rows can double-count time.
Use the [performance window](dev-ui.md#the-performance-window) to separate pulse, drawing and plugin-defined frame sections.

## Before a merge

Run `tools/premerge.sh` in the branch's worktree with its changes committed. It runs `tools/checks.sh`, configures
the build directory if it is new (`--build-dir`, default `build`), builds with up to 20 jobs (`--jobs` or
`HAILSTONE_JOBS`), runs `hailstone_tests` through `ctest`, and ends with `premerge: passed on <commit>`. With
uncommitted changes it says so and exits 1, since the commit it names is not what was tested. It also says when
`EQ_GAME_DIR` or `HAILSTONE_VECTORS_DIR` is unset, as those tests then check nothing.

It covers the Linux row of the table below. The other rows, the sanitizer build and live sessions stay separate:

| Platform | How | When |
|---|---|---|
| Linux | `cmake --build build && build/hailstone_tests` (AGENTS.md "Build and test"), with `EQ_GAME_DIR` set when the change touches assets | every merge |
| macOS arm64 | the macOS workflow (below): Apple Clang, `hailstone_tests` on GitHub's Apple Silicon runner | on hold until someone can test and maintain macOS (docs/plan.md, 0.9): not part of a release or a merge for now; run it by hand for a change to `src/platform/` or the build files when convenient |
| Windows | MSVC, CI's old compiler, under Wine: `tools/docker/msvc_build.sh`, then `wine build-msvc/hailstone_tests.exe` ("MSVC under Wine" below) | a change to `src/platform/`, the build files, the Lua bridge (`app/lua_ui*`) or anything a compiler may treat differently; every release |

Releases are built the same way (docs/updater.md "Making a release"):

- Linux in the `hailstone-linux-build` container (Ubuntu 24.04, so the client runs on 24.04 and newer); arm64 in the
  same image built for arm64, natively on an arm64 machine (`tools/docker/remote_build.sh`, "Builds on another
  machine" below) or under QEMU (`tools/docker/build.sh linux-arm64`).
- Windows with MSVC under Wine.

Run the sanitizer build (`-DHAILSTONE_SANITIZE=ON`, docs/hardening.md) and clang-tidy (below) by hand too, and keep
the code building with Clang and Apple Clang (AGENTS.md's portability rules).

## The tests

- No window, Vulkan device or audio device is needed (Vulkan is reached through volk). The window, GPU and
  audio-device code (`platform/window.cpp`, `render/`, `platform/audio_device.cpp`) is compiled and linked, not run.
- `tests/mock_*_test.cpp` run `LoginClient`, `GameConnection` and `Session` against an in-process mock EQEmu on
  loopback (`tests/mock_server/README.md`): about 4 s, on `127.0.0.1` ephemeral ports, with no game files.
  - A test that asserts a timeout or a hold runs its sessions on `tests/manual_clock.h` (`SessionOptions::clock`)
    and advances the time itself, so a stalled thread cannot fire or skip a timer.
- Several `hailstone_tests` run at once on a shared machine, so a test writes files in `tests/scratch_dir.h`'s
  `ScratchDir` (or `unique_temp_path`), never a fixed name under the temp folder: one run's `remove_all` would empty
  another's folders mid-test.
- With `EQ_GAME_DIR` unset or empty, the tests that need an installed RoF2 game are skipped where they are marked
  `doctest::skip`, and elsewhere return early and pass without checking anything (`tests/game_files.h`,
  `hailstone::test::game_dir()`). Run them with it set.
  - Any game folder may be set, a live install too. A test whose file the folder lacks (a live install has no
    `bazaar.s3d` or `velketor_chr.s3d`) prints a `MESSAGE` and returns (`hailstone::test::game_file()`); it never
    fails or throws for that.
  - Some checks pin exact values (record counts, texture names, string wording) taken from one folder, the NMS
    server's client folder. They run only when `hailstone::test::reference_folder()` recognises it, by its
    `gequip_nms.s3d`; elsewhere a `MESSAGE` says what was not checked. Every folder gets the general checks
    (non-empty, well-formed, in range). The pinned checks are in `appearance_test.cpp` (GUS textures),
    `eq_strings_test.cpp`, `eqg_test.cpp` (Crescent Reach counts), `environment_presets_test.cpp`,
    `fellowship_categories_test.cpp`, `particles_test.cpp`, `spells_test.cpp`, `texture_test.cpp` (badge
    rectangles) and `ui_more_windows_test.cpp`.
- `ctest --test-dir build -j <n>` runs `hailstone_tests` as 8 parts at once (`HAILSTONE_TEST_SHARDS`, a CMake
  setting; 1 registers the single test it was before). Each part is the same executable with
  `HAILSTONE_TEST_SHARD=<k>/<n>` set: it shuffles doctest's list with a fixed seed, so the slow UI pack cases spread
  over the parts, and runs its range (`tests/test_shard.h`). A part's cases run in another order than a plain
  `build/hailstone_tests`, which runs everything in one process in file order. The slowest case takes about 30 s,
  so more parts than cores gains little.
- The log's lines stay off the console during a run (`log::set_console`, `tests/test_main.cpp`): a run writes
  thousands of expected warnings (stand-in game folders without `racedata.txt` or `spells_us.txt`, scripts refused
  on purpose), which buried a real one. `HAILSTONE_TEST_LOG` set puts them back. The crash report's recent lines and
  a log file a test opens get every line either way.
- With `HAILSTONE_TEST_TRACE` set, each case's name goes to stderr as it starts (`tests/test_main.cpp`), so the last
  `[test]` line names a case that crashed the process before doctest's report.
- To run the local hosted installation regression, build `hailstone_addon_install_local` and `MQ2Example` and set
  `HAILSTONE_TEST_ADDON_BIN` to the absolute build directory for `tools/checks.sh ui-api`. The test installs a
  host and a portable add-on into a temporary folder, then updates it with a platform-specific package.
- The browser test against the real CEF helper runs when the build has it (`HAILSTONE_BROWSER`). On Linux without
  a display it uses Chromium's headless platform.
- The server plugins live in repositories of their own (projecthailstone/hailstone-nms and the private
  projecthailstone/hailstone-projecttriune) and are released as add-ons by each one's `tools/release.sh`
  (docs/addons.md). Cloned into `plugins/nms` or `plugins/projecttriune`, each is built with the client and its tests
  join `hailstone_tests`. The Actions secrets `NMS_DEPLOY_KEY` and `TRIUNE_DEPLOY_KEY` are no longer used.

## Problems the first runs showed

Each fix left behaviour unchanged; they explain rules in AGENTS.md.

| Leg | Failure | Fix |
|---|---|---|
| Apple Clang (Xcode 15; GCC and recent Clang accept it) | `game_connection_market.cpp`: a lambda captured a structured binding (`serial`), which C++20 does not allow | capture a named reference |
| Apple Clang | `std::from_chars` for `double` is missing from Xcode 15's libc++ (`game/spell_record.cpp`, `assets/eqg.cpp`) | `core/float_chars.h`: `from_chars` where `__cpp_lib_to_chars` says it exists, else `strtod` with the same accepted syntax |
| MSVC | `__builtin_memset` and `__builtin_bit_cast` in `tests/cast_spell_vectors_test.cpp` | `std::memset`, `std::bit_cast` |
| MSVC | `hailstone_tests.exe` exits with 0xc0000135: `SDL3.dll` is not next to it (Windows has no rpath) | post-build copy of `$<TARGET_RUNTIME_DLLS:...>` for `hailstone_tests` and `hailstone` |
| MSVC under Wine (19.44, /O2) | Recorded vectors Social_Stop and GetFocusCastingTimeModifier: a wrapped 32-bit product divided by a constant, folded as if it had not wrapped (note 1) | `core/wrap_math.h` `wrapped_div`, and `wrapped_mul_div` (note 1) |
| MSVC under Wine | Recorded vectors CSpellBookWnd::GetSpellMemTicksLeft: `calc_dex() + calc_int()` called INT first | the calls as separate statements, in the original's order; the other query calls an operator or argument list ordered too |
| MSVC under Wine | "http_get: cancelled ends a transfer stalled waiting for the answer" takes about 21 s (note 2) | not a client fault (note 2) |
| MSVC under Wine | The build stops for good at `hailstone_engine.lib` (note 3) | `CMAKE_NINJA_FORCE_RESPONSE_FILE` when building for Windows on another host: the objects go in a response file |
| MSVC under Wine (the release containers) | Now and then a large build stops with an internal compiler error (C1001, in `p0io.c`) and LNK1104 on an object, at a different file each time; the same build carried on passes | The Windows nightly still saw these errors at 8 jobs. On December 13, 2026, Ninja ran `lib` directly even though the cache named the wrapper. The build now sets the archiver after compiler detection and checks the generated rules. See "MSVC under Wine" below. |
| MSVC under Wine | Now and then a compile stops with C1083, "Cannot open include file", on a header that is there (`game/swept_sphere.h`, `nav/nav_control.h`), a different one each time; the same build carried on passes | Wine bug [55200](https://bugs.winehq.org/show_bug.cgi?id=55200): cl.exe can miss a header in a folder named `-I/path` but not `-Iz:/path`. msvc-wine's wrapper writes `z:` into the command line only; `tools/docker/msvc_launcher.sh`, the compiler launcher `msvc_build.sh` sets, writes it into the response files too. It came again on an STL header (`format`, 2026-12-06), which cl.exe finds through `INCLUDE`, already `z:` paths, so `z:` is not the whole story: the launcher also runs a compile that stopped with C1083 up to 5 times in all |
| MSVC under Wine (the release containers) | Once, compiles hung for good: the 2026-12-02 nightly waited 40 hours on three cl.exe, and the next night's never started | not a client fault. `msvc_build.sh` stops a build still going after `BUILD_TIMEOUT` (default 2h; a clean build takes 10 to 25 minutes); its container goes with it, and the nightly tries once more |
| The release containers (`tools/docker/build.sh`) | The image build reinstalls Wine although nothing in its Dockerfiles changed, and fails when Ubuntu's snapshot server is down (502/503 on `snapshot.ubuntu.com`; the 2026-12-10 nightly, twice) | Docker's build cache had dropped the Wine layer, so the build had to fetch the packages again; the image itself was still there. A good image build stamps the image's ID and a hash of both Dockerfiles in `.docker/images/<service>`; `build.sh` builds an image only when it is missing or its stamp no longer matches (a Dockerfile changed; `REBUILD_IMAGES=1` builds anyway), so a night needs no packages from the network. When such a build fails, an image whose stamp still matches is used, and it says so |
| MSVC under Wine | 33 shared-cache, mapped-archive and animation tests: the cache never mapped (note 4) | `platform/shared_file.cpp` accepts a LocalSystem entry beside the user's (note 4) |
| MSVC and clang-cl under Wine | The WebSocket cases with a ping that carries a payload: data cut short, the connection closed, no pong (note 5) | not a client fault (note 5) |
| MSVC and clang-cl under Wine | "an upgrade that is never answered ends at the handshake timeout" took 21 s, not 1 s, and failed with WinHTTP error 10060; in "closing while connecting..." the closed connection's worker went on waiting for the answer until the case's server went away | the wait for the upgrade's answer is bounded by `WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT` as well (Wine's WinHTTP uses only that one there), and 10060 (`WSAETIMEDOUT`, which Wine passes on instead of `ERROR_WINHTTP_TIMEOUT`) reads as a timeout. A close while connecting takes effect only when that wait times out, on Windows too (docs/plugins.md), so on Windows the case uses a 2 s handshake timeout and waits past it |
| Windows and Wine | The loopback socket may take all 32 MiB even when the WebSocket receive queue is full | Check that the unread queue stays at its limit, then drain it and compare every byte in order |
| Linux, Windows | CI set-up only (SDL3 dev packages; the glslang asset name and executable name) | see the workflow |

Notes:

1. The pattern is `static_cast<std::int32_t>(a * b) / k`. Use `wrapped_div` at every such division,
   `wrapped_mul_div` where a helper (`mul`, `wrap_mul`) made the product: inlined, `mul(a, b) / k` is the same
   pattern.
2. Wine's WinHTTP does not end a synchronous call when another thread closes the request handle. Under Wine the
   test's time is a doctest WARN, not a failure; only a run on Windows checks that the close ends the call at once.
3. The archive command, with every engine object on it, passed a Windows command line's 32,767 characters, and
   `lib.exe` never started.
4. Wine adds a full-access LocalSystem (S-1-5-18) entry to every DACL it reports, so `prepare_private_cache_directory`
   saw its own user-only folder as shared. SYSTEM passes file ACLs anyway; a Windows case in `shared_file_test.cpp`
   checks that a leaf granting Everyone is still refused. Wine also reports a DACL set on an existing folder from
   its Unix mode, so a test that needs one sets it when it creates the folder.
5. Wine's WinHTTP (11.23, `dlls/winhttp/socket.c`, a synchronous WebSocket handle) answers a ping with an empty pong,
   not the ping's payload, and leaves that payload unread: the next frame header is read from it, and with printable
   text its reserved bits are set, so the receive fails with `ERROR_WINHTTP_INVALID_SERVER_RESPONSE` and the stream
   is lost. A ping without payload works. It also sends that pong from the receiving thread without the lock its
   asynchronous paths take, so a pong during a large send on another thread can cut into it. RFC 6455 5.5.3 asks
   for the payload; Microsoft's pages say WinHTTP answers pings itself but not with what. Under Wine the case with a
   ping between two messages sends an empty one, the idle-ping case checks only an empty one, and the cases with a
   ping in a large upload or between a download's fragments check nothing (and `tools/docker/build.sh` leaves them
   out). Only a run on Windows checks them there (docs/unknowns.md).

## Self-hosted build

`.github/workflows/build.yml` runs `tools/premerge.sh` on pushes to `main`, on pull requests to `main` and by hand,
on a self-hosted runner labelled `hailstone` (with `self-hosted`, `linux`, `x64`). It stays off until the repository
variable `HAILSTONE_SELF_HOSTED` is `true`, since a job with no runner waits in the queue for good.

- The runner runs whatever code it is handed, so the workflow takes pull requests only from this repository's own
  branches, which need write access. A fork's pull request skips the job, and nothing uses `pull_request_target`. Keep
  the repository's Actions setting that asks for approval of outside contributors' workflows.
- The build directory is `~/.cache/hailstone-ci/<runner name>/build`, outside the workspace that checkout cleans, so
  builds are incremental. `HAILSTONE_JOBS` in the runner's environment (its `.env` file) sets the job count, 20 by
  default.
- `EQ_GAME_DIR` and `HAILSTONE_VECTORS_DIR` can be set in the runner's `.env` too; without them those tests check
  nothing, as locally. The server plugins' clones (`plugins/nms`, `plugins/projecttriune`) are not checked out, so
  their tests do not run there.
- To set one up: in the repository's Settings, Actions, Runners, add a Linux x64 runner. Follow GitHub's commands as
  an unprivileged user with the build tools installed (the "Linux" row of the table above), give it the `hailstone`
  label, and run it as a service (`./svc.sh install`). Then set the variable under Settings, Secrets and variables,
  Actions, Variables.

## Live smoke tests

Use the [stock acceptance checklist](stock-acceptance.md) for the physical controller and manual two-client
checks. The client option `--soak` logs one minute of frame and memory statistics at a time during play.
`tools/soak_report.py` summarizes the logs and checks the overlap and logout of the clients.

`tools/live_smoke.sh HOST[:PORT] USER PASS CHARACTER [script ...]` plays each `tests/live/*.quest` with
`playprobe --quest` (`tools/quest_probe.h`, which lists the steps) against a test server, and prints a PASS or FAIL
line for each. It exits 1 when any fails. The scripts need a GM character (they use `#zone`, `#goto`, `#summonitem`,
`#damage`, `#spawn`, `#npcloot` and `#nukebuffs`) and a stock PEQ database. `EQ_GAME_DIR` must be set; `PLAYPROBE`
picks the binary (default `build/playprobe`) and `LIVE_SMOKE_LOGS` the log folder (default
`build/live-smoke/<time>`).

- `zoning.quest`: after each zone-in the client's possessions match the server's; `#goto` moves within a zone.
- `items.quest`: a summoned item reaches the inventory and stays after a zone-in.
- `npc.quest`: hail a guard, trade an item to an NPC `#spawn`ed for it (it hands the item back), kill that NPC. The
  trade is not with a guard: they patrol, playprobe sees a walking NPC only at its updates (about 50 units apart, as
  it does not step spawns between them), and the client cancels a trade whose partner walks out of reach.
- `combat.quest`: `#spawn` an NPC and give it an item to drop (`#npcloot add`), kill it with auto attack and loot
  the item. The melee step passes only when the server reports our hits (OP_Damage from us to it, or the killing
  blow in OP_Death) and it dies. An NPC flees at low HP faster than the runner's `#goto` can follow, so one that
  runs after our hits landed is finished with `#damage` beside it.
- `commerce.quest`: put on a summoned shirt and dye it twice with colours that share the blue byte, so EQEmu sends
  no OP_WearChange and only its OP_Dye reply confirms the dye; send 7 copper by parcel to ourselves at a parcel
  merchant (the purse drops at once and still reads the same after the server's answer), then claim it back; turn
  `#gm` off, `/camp`, dye once more during the countdown and `/camp` again to stay. EQEmu camps a GM at once, which
  is why `#gm` goes off for that part.
- `spells.quest`: clear the buffs (`#nukebuffs`), memorize Courage, cast it on ourselves, see the buff arrive and
  click it off (OP_BuffRemoveRequest, answered by the server); memorize Yaulp, cast it and wait for the server's fade
  (OP_Buff, about 24 s on); memorize Strike and cast it on a spawned NPC. A cast passes when the server lands the
  spell (OP_Action from us with its id) without an interrupt. A fizzle is the server's dice, not a fault (a low level
  caster fizzles often), so the step casts again, up to 5 casts in all.

`spells.quest` is played as a second character, `LIVE_SMOKE_CASTER`: a GM cleric of any level on the same account
(the script scribes its three level 1 spells with `#scribespell` when the book lacks them). Without it the script is
skipped, with a `SKIP` line, not a failure. Each memorize forgets the spell first where it is already memorized, so
the memorize always runs; gem 8 is used and keeps the last spell. Scripts are marked for the caster with a
`# live-smoke: caster` line.

`items.quest`, `npc.quest`, `combat.quest` and `commerce.quest` end with `#nukeitem` on the items they summon or loot, and check that
the client saw them go, so nightly runs do not fill the character's bags.

The runner waits 20 seconds between scripts (`LIVE_SMOKE_PAUSE`), so the last script's zone has shut down, and
gives each playprobe 480 seconds (`--seconds`); a run still going then camps out all the same. A script that ran no step never reached the world (the server refused the login, or answered "That zone is not available"
while the last script's zone shut down): it is played once more after 30 seconds, and its line says so.
`tests/test_live_smoke.py` checks the runner against a stand-in playprobe (CI's checks run it).
A script starts with `zone <name>`, which passes at once when the character is already there, so it does not
depend on where the last session ended. Scripts and the runner name no server, account or password: pass them on the
command line. A run camps out to the desktop when its steps are done, so the character is not left link-dead. The
nightly run plays them when a test server is set ("Nightly run" below); they are the scripted part of the 0.10 live
checklist (docs/todo.md).
A failure is a lead, not proof of a client bug: check the server's log and state too.

### Step 4 steps

`tests/live/step4/` holds scripts for a Hailstorm server's step 4 work (Hailstorm's `step4-plan.md`, slice N0), not
for stock servers, so the runner plays them only when named:
`tools/live_smoke.sh HOST USER PASS CHARACTER tests/live/step4/verbs.quest`. `verbs.quest` runs each step of
`tools/quest_probe_step4.inc` once against what a Hailstorm server answers before the step 4 slices land (settings,
quest NPCs, zone links, the kit catalog in a fellowship it makes and ends, the feed, items, NPC names, a money give). `group_a.quest` and
`group_b.quest` are played at once by two playprobes on two accounts, with the characters' names put in for
`ProbeA` and `ProbeB`. `logout_now.quest` ends its run with `logout-now`; a second probe's `expect-spawn NAME hold 10` checks
that the character stayed (a plain `expect-spawn` passes before a despawn reaches it). `kit_categories.quest` is `verbs.quest`'s kit category step alone, for a stock server as well: there the labels come from
`EQ_GAME_DIR`'s `Resources/campsitecategories.txt` (`kit_categories_file.quest` also requires that source). On a
Hailstorm server with feed domain 7, `verbs.quest`'s step requires the feed's labels (`fs-kit-categories feed`), and
`kit_categories_live.quest` with `kit_categories_relabel.sql` and `kit_categories_restore.sql` checks a relabel
applied with `#content apply` reaching the window without a relog (slice N7c; the steps are in its header). `aa_reset.quest` and
`aa_reset_back.quest` check that an AA disabled with `#content apply` leaves the client's AA table at once and comes
back when enabled (the live AA table, capability bit 2; played inside Hailstorm's `utils/content_registry/smoke/aa.sh`
flow, as their headers say), and `aa_reset_zone.quest` that a reset whose refill a zone change cuts short ends with the whole table in the new zone, and `aa_stock.quest` that a stock server's AA table is as before. `policy_live.quest` and `policy_live_restore.quest`
check that a client policy applied with `#content apply` reaches the rules the client plays by without zoning, and that
OP_HailstoneSession's account status holds past 90 s (capability bit 1; played inside Hailstorm's
`utils/hailstone_native/smoke/policy.sh` flow, as their headers say), and `policy_file.quest` that the `hailstone.cfg`
among the server's files is the policy without bit 1, on Hailstorm with its feed off and on a stock server alike.
playprobe's `--build TEXT` names another build in the world login's hello, for a server's minimum build, and
`--server-files DIR` fetches the server's files into DIR and reads its policy as a saved server profile does.

### Step 5 steps

`tests/live/step5/` holds scripts for Hailstorm's step 5 resume work (its `client-resume.md`, slices C5-0 and CR1-CR6), played only
when named, like step 4's. The steps (`tools/quest_probe_resume.inc`, listed in `tools/quest_probe.h`) report what the
probe knows of resume (`resume status`), put faults on the zone session through `GameConnection`'s testing calls
(`rebind`, `silence`, `blackout`, `stall`), send a raw resume hello on a session of their own (`hello`), and check the
outcome (`expect-link-death`, `expect-no-zone-load`, `spawn-dump`, `spawn-mark` and `expect-spawns-kept`). Without
an offer held (a stock server, the rule off, `--nocap resume`) the client's resume engine (CR3) never runs, so every
fault that outlasts a timer ends in the stock link death; with one it resumes instead (see CR3's checks below):
`verbs.quest` runs each step once with short faults (the probe stays in the zone; the hellos that need an offer report
"not offered", and a hello with a zero token gets no answer from the zone or the world), and `rebind_death.quest`,
`silence_death.quest` and `blackout_death.quest` end their run in the link death at the expected time (within 40 s
for a rebind, at about 180 s for `silence 200` and `blackout 200`). `not_granted.quest` checks that bit 3 is not
granted. playprobe's `--cap NAME` and `--nocap NAME` add a capability bit to the world login's hello or take one out.
A hello the zone attaches (case A2, or A1 through a zone host's resume endpoint) makes the hello's session the
player's, and the zone closes the probe's game session as it answers, so the close can arrive before the accept. When
the game session ends while a `hello` step waits for its answer, the probe says so ("the game session closed during
hello N") and keeps that step's own session going until the answer, or none, judges it (within the step's 70 s); a
following `expect-link-death` then measures to when the game session closed. Any other step still ends the run there.
Since CR1 the client asks for bit 3 (resume) itself, so against a world with `World:HailstoneResume` on
`not_granted.quest` and `verbs.quest` are played with `--nocap resume`, and `granted.quest` needs no `--cap`.
C5-0's check that `not_granted.quest` passes without `--cap` with the rule on holds only for a build before CR1
(`c621886fc`); a CR1 build asks for the bit and is granted. A build that asks for bit 3 must also carry the CR slice
that matches each server slice it meets with the rule on (CR2 for the resync of C5-2, CR3 for the held link death of
C5-4b, CR4 for the planned move of C5-5); against a newer server slice without it, play with `--nocap resume`
(docs/todo.md).

CR2's own checks (the resync merge): `resume status merged` waits for a resync bracket of the zone's that closed after
the last `spawn-mark`, `resume inject-resync` or `merged` step (an older or injected one is not judged) to close by
its end with the zone's record count and id hash equal to the client's (`resume status` prints the merge: records in
place, replaced, new, deleted, swept), and `resume inject-resync swept|ignored` hands the client an empty bracket as if
the zone sent it (swept with bit 3: every spawn but the own goes until the zone resends them; ignored without, the
table unchanged). `cr2_merge.quest` is played without `--cap` by a GM (status 100 or more, for Hailstorm's `#resync`)
against a world with `World:HailstoneResume` on: after a GM resync every spawn keeps its incarnation
(`expect-spawns-kept`). `cr2_stock.quest` is the stock check (a GM character: it zones with `#zone`), against the stock
test server and against a Hailstorm world with the rule off or with `--nocap resume`. Hailstorm's own
`utils/hailstone_resume/smoke/resync.sh`, run with `CR2=1` and this build's playprobe, is the full check (it adds
`expect-spawns-kept` to its resync).

```sh
build/playprobe HOST USER PASS --char GM --quest tests/live/step5/cr2_merge.quest
build/playprobe HOST USER PASS --char GM --quest tests/live/step5/cr2_stock.quest
```

For Hailstorm's character-select message (W5-4n, the client's W5-4nc), `select-message granted|not-granted` checks
capability bit 4 as the probe reads world's handshake and as the client holds it. `w5_4nc_granted.quest` is played
without `--cap` against a Hailstorm world (every Hailstorm world offers bit 4); `w5_4nc_stock.quest` against the
stock test server, or with `--nocap select-message` against a Hailstorm world. The refused login itself is Hailstorm's
`utils/world_ha/smoke/w5_4b_warm.sh` part `refuse`, run with `SELECT_MESSAGE=1` and `PLAYPROBE` set to this build's
playprobe: the second probe's output has `error: This character is still logged in elsewhere. Try again in a few
seconds.` at character select, and no "That zone is not available".

```sh
build/playprobe HOST USER PASS --char NAME --quest tests/live/step5/w5_4nc_granted.quest
build/playprobe HOST USER PASS --char NAME --quest tests/live/step5/w5_4nc_stock.quest
```

For Hailstorm's zone hosts (H5-5b), `find NAME [MIN_POINTS]` sends the `/find` path request (OP_FindPersonRequest)
for the nearest living spawn named NAME without moving, waits for the zone's OP_FindPersonReply and prints its points
(none: no path; two: the straight line of a zone without a path map or with `Pathing:Find` off); it passes on any
answer with at least MIN_POINTS points. playprobe's `--trader PRICE` walks onto the nearest bazaar trader stall first
(the client begins trader mode only on one, and the headless probe has no floor sweep to find it), and `--shop any`
considers the nearest merchants and goes to the nearest whose faction lets it deal (one that does not open is followed
by the next, three in all); both are used by Hailstorm's `utils/world_ha/w5_0_scenario.sh`.

CR5's own checks (the client-asked resync): `resume status asks N` checks the client sent exactly N resync requests
(OP_HailstoneResumeRequest kind 3) this connection, and `resume status` prints the count and the last reason. The
probe's `stall` drives the frame trigger (10 s or more, not in the first 5 s after the zone-in); the minimized trigger
cannot be driven by the probe. `cr5_ask.quest` is played without `--cap` against a world with `World:HailstoneResume`
on (a stall asks, the zone's reason-5 resync merges with every spawn kept, a second stall asks again, a 5 s one does
not); `cr5_stock.quest` against the stock test server (a GM character: it zones with `#zone`), and against a Hailstorm
world with the rule off or with `--nocap resume`: a 12 s stall asks nothing. Hailstorm's
`utils/hailstone_resume/smoke/afk_stall.sh`, run with `CR5=1 CR2=1` and this build's playprobe, is the full check.

```sh
build/playprobe HOST USER PASS --char GM --quest tests/live/step5/cr5_ask.quest
build/playprobe HOST USER PASS --char GM --quest tests/live/step5/cr5_stock.quest
```

CR3's own checks (the resume engine and its banner): `resume status resumed N` waits for the client's engine to have
been accepted exactly N times this connection, `resume status banner` checks its "Reconnecting to the zone..." banner
showed since the last fault step, and `resume status` prints the engine's state (armed, resuming, the attempt in
flight) and its last resume (how it ended, the silence, the attempts, the host that accepted and the accepted's
flags). `hello engine` sends the token of the engine's last hello again from a session of the probe's own. A
`blackout` also covers the engine's attempts. `cr3_resume.quest` and `cr3_replay.quest` are played without `--cap`
against a world with `World:HailstoneResume` on and Hailstorm's C5-4b built: 5 s of silence and a rebind are each
resumed with no zone load, the spawns kept, the silence with the banner (2 s after the zone was last heard; a rebind
usually resumes sooner and its banner is not checked); the engine's token replayed is refused 6 (superseded).
`cr3_stock.quest` is the stock check, against the stock test server and against a Hailstorm world with the rule off or
with `--nocap resume`: an injected offer is ignored, a 5 s silence is ridden out with no resume, and a rebind ends in the
stock link death (the run ends there). Hailstorm's `utils/hailstone_resume/smoke/reconnect.sh`, run with `ENGINE=1`
and this build's playprobe, is the full check (rebind, silence 5, blackouts of 65 and 85 s resumed in order A1, A1, A2,
A2 in a group; a 95 s blackout the stock link death). Since CR3, `rebind_death.quest`, `silence_death.quest` and
`blackout_death.quest` end in the link death only without an offer: against a world with the rule on play them with
`--nocap resume`.

```sh
build/playprobe HOST USER PASS --char NAME --quest tests/live/step5/cr3_resume.quest
build/playprobe HOST USER PASS --char NAME --quest tests/live/step5/cr3_replay.quest
build/playprobe HOST USER PASS --char NAME --quest tests/live/step5/cr3_stock.quest
```

CR4's own checks (the planned move): `resume inject-move followed|ignored` hands the client a move the zone never sent,
as if it came on the zone stream. With bit 3 and an offer held the move names the offer's own hosts and token, so a
world without planned moves (before Hailstorm's C5-5) takes the hello as a same-host resume: the client sends the fence
(the zone drops it and logs "a resume fence with no move under way") and resumes at once, without waiting for a
silence. `resume status` prints the engine as "moving" during it and counts the moves followed; the last resume reads
"... ms since move N". `cr4_move.quest` is played without `--cap` against a world with `World:HailstoneResume` on: the
injected move is followed and resumed with no zone load, the spawns kept, and the zone's fresh offer arrives.
`cr4_stock.quest` is the stock check, against the stock test server and against a Hailstorm world with the rule off or
with `--nocap resume`: the injected move is ignored (no fence, no resume), the client idles past 60 s, and a rebind ends
in the stock link death (the run ends there). The real move between two zone hosts is Hailstorm's C5-5 `move.sh`.

```sh
build/playprobe HOST USER PASS --char NAME --quest tests/live/step5/cr4_move.quest
build/playprobe HOST USER PASS --char NAME --quest tests/live/step5/cr4_stock.quest
```

CR6's own checks (a crash takeover's clean-up): `resume status takeovers N` waits for exactly N resumes this connection
accepted with the failover flag (up to 60 s: the crash is brought on from outside), `resume status cleared cast|nothing`
checks what the newest one cleared (a cast ended and none runs now, or nothing), and `resume status` prints the last
takeover's clean-up. `resume begin-cast GEM` casts gem GEM on the current target without waiting for it to land and
prints "RESUME: casting ... (cast time N ms)", the moment for the harness to kill the zone's host. `cr6_takeover.quest`
is played without `--cap` against a world with `World:HailstoneResume` on with Hailstorm's C5-6 (wave 17), gem 1
holding a spell of 5 s cast time or more: the harness kills the zone's primary host (`kill -9`) while the cast runs, and
the client is taken back by the backup with the failover flag, its cast cleared, the resync merged, no zone load.
Before C5-6 no server sends the failover flag, so only the unit tests cover the clean-up. `cr6_stock.quest` is the
stock check, against the stock test server and against a Hailstorm world with the rule off or with `--nocap resume`:
no takeover, no resume, and a rebind ends in the stock link death (the run ends there).

```sh
build/playprobe HOST USER PASS --char NAME --quest tests/live/step5/cr6_takeover.quest
build/playprobe HOST USER PASS --char NAME --quest tests/live/step5/cr6_stock.quest
```

CR1's own checks: `resume status granted` and `not-granted` also check the client's own reading
(`GameConnection::resume_granted()`, from the caps its hello left with), `offered` and `not-offered` the offer it holds,
and `resume inject-offer held|ignored` hands the client an offer the zone never sent (one owner at 192.0.2.1:7000).
`cr1_granted.quest` is played without `--cap` against a world with the rule on; `cr1_stock.quest` against the stock
test server (a GM character: it zones with `#zone`), and against a Hailstorm world with the rule off or with
`--nocap resume`:

```sh
build/playprobe HOST USER PASS --char NAME --quest tests/live/step5/cr1_granted.quest
build/playprobe HOST USER PASS --char NAME --quest tests/live/step5/cr1_stock.quest
build/playprobe HOST USER PASS --char NAME --nocap resume --quest tests/live/step5/not_granted.quest
```

`spawn-dump`'s id hash is the one resync end carries (`tools/resume_probe_checks.h`, `spawn_id_hash`): 32-bit FNV-1a
over the ids of every spawn in the client's table, the own spawn and corpses included, sorted ascending, each as its 4
little-endian bytes. `resume status max-gap` reads the zone session's own measure of the gap between the server's
datagrams (`SessionStats::rx_gap_since_mark_ms`), so a slow frame of the probe is not counted as one. The faults and that
measure are testing calls on `net::Session` and `GameConnection` (`src/net`); a session that is not tested runs the same
code as before but for the gap bookkeeping where a datagram of the server's is taken.

## Nightly run

`tools/nightly.sh` runs what a normal run leaves out, on `origin/main`, and is meant for a timer on a maintainer's
machine:

1. The sanitizer build (`HAILSTONE_SANITIZE`, docs/hardening.md) and every `hailstone_tests` case, with
   `EQ_GAME_DIR` and `HAILSTONE_VECTORS_DIR` set, so the tests that otherwise pass without checking anything check
   something.
2. The libFuzzer targets (`HAILSTONE_LIBFUZZER`, Clang; docs/hardening.md), all at once, one core each, for
   `--fuzz-seconds` (default 1800). Their corpora are kept between nights, and a crash's input is kept for the morning.
3. With a test server set, the live smoke tests ("Live smoke tests" above), played by the sanitizer build's
   `playprobe`. A sanitizer report in a script's log fails it too.
4. The performance scenes ("Nightly performance" below) must finish. Timing changes are advisory.
   Then the forced GPU fallbacks ("Nightly GPU fallbacks" below): a validation error fails the night.
   Optionally, the hidden-window renderer tests ("Vulkan validation runs" below).
5. With `--publish`, and only after a night with no failure, the nightly build ("Nightly builds" below).
6. A summary: printed, kept in the night's log folder, and posted to Discord when a webhook is set. The posted text
   names no local path; after a publish it ends with the release's link.

It exits 1 when a step fails. Options: `--fuzz-seconds N`, `--jobs N` (default 20, also the package containers' CPU
limit), `--no-fuzz`, `--no-live`, `--no-perf`, `--no-gpu-fallbacks`, `--no-post`, `--package` (step 5 without the
upload), `--publish`, `--ref REF`, `--vulkan`, `--gpu-assisted`.

- Settings go in `${XDG_CONFIG_HOME:-~/.config}/hailstone/nightly.env`, which it sources: `EQ_GAME_DIR`,
  `HAILSTONE_VECTORS_DIR` and, optionally, `HAILSTONE_NIGHTLY_WEBHOOK` (a Discord webhook URL) and the live smoke
  tests' server and GM character (`HAILSTONE_LIVE_SERVER=HOST[:PORT]`, `HAILSTONE_LIVE_USER`,
  `HAILSTONE_LIVE_PASSWORD`, `HAILSTONE_LIVE_CHARACTER`, and `HAILSTONE_LIVE_CASTER` for the caster), and
  `HAILSTONE_NIGHTLY_ARM64_HOST=user@address` for the Linux arm64 package ("Nightly builds" below). Never commit
  them. The summary names none of the server
  settings.
- Everything it writes is under `${XDG_CACHE_HOME:-~/.cache}/hailstone-nightly`: the checkout it tests (a detached
  worktree of the repository, reset to the ref each night and cleaned of all but its build folders and the
  containers' compiler caches in `.docker/`), the corpora (`corpus/<target>`), crash inputs (`crashes/<target>`),
  the performance history (`perf.csv`) and a log folder per night (`logs/<time>`, with `summary.txt`).
- The server plugins' clones join the build when the main checkout has them. A lock keeps two runs apart.
- A crash input replays with `build-fuzz/<target> <file>` in the checkout.

### Nightly performance

`tools/perf_track.py` runs a Release build of the client (`build-perf`, target `hailstone`) with `--bench`
(docs/dev-ui.md "The performance window") in fixed scenes and keeps one row per scene and night in `perf.csv`:

- `viewer:<zone>`: the zone viewer at the zone's start point, at noon, without sound, with the client's default
  lighting (`--lighting modern`: the viewer's own default draws no shadows and takes a tenth of the time), for each of
  `--zones` (default `qeytoqrg`, `qeynos2`, `gfaydark`, `poknowledge`). No server: the zone's renderers alone.
- `client:<zone>`: with a test server set, the client logged in as the live smoke tests' character, timed where the
  character stands once the zone has settled (after the live smoke tests, the zone their last script left). Its rows
  are named by the zone, so nights in different zones are not compared. Each run camps out to the desktop when done
  and the next starts once the recorded client exits cleanly. Each run needs a desktop camp confirmation
  after the timing line: the client's "camped out to the desktop", or, when the server drops the session at once as
  EQEmu does for a GM, `--bench`'s "out of the game after /camp desktop". Reserve the account for this job to avoid a second login interrupting a sample.

Each scene runs once uncounted (the first run after a build fills the pipeline and terrain caches and was a quarter
slower), then three times at 1920x1080 with `--no-vsync`, 600 frames each in the viewer and 3000 in the client, and
keeps each measure's median. The
window is SDL's offscreen video driver (Vulkan's `VK_EXT_headless_surface`): the timer's service has no display, and
a compositor's pacing would differ from night to night. Its settings are the build tree's own `hailstone.ini`
(docs/layout.md), not the player's. On that surface the swapchain has 12 images and frames are timed present to
present (docs/dev-ui.md "The performance window"); p99 and max from nights before that change carry a driver-made
wait on one frame in 31 and are not comparable with later nights.

Each scene's mean and p99 frame time, resident memory and GPU allocations are compared with the median of its last
seven nights (none before three). The client scene's frame times are only recorded: on one build they ran from 3 to 7
ms mean in four runs (spawns walking through the view), against about 10 % in the viewer and 1 % for memory, so the
client scene is flagged on memory alone. A rise past both a share and an amount (mean: 10 % and 0.25 ms; p99: 15 %
and 0.5 ms; resident: 5 % and 48 MiB; GPU: 5 % and 32 MiB) is a `REGRESSION` line in the summary. It does not fail
the night or hold back the packages: frame times are noisy, and a rise is a lead to look at. Every warmup and measured run
must exit successfully within its timeout, report the requested frames and include valid timing values. Measured
repeats must agree on the zone. An incomplete night returns 2 and leaves the history unchanged. A complete
night returns 1 for a regression or 0 otherwise. Compare frame times only on one machine with one driver.

Run it by hand with `tools/perf_track.py --hailstone build-perf/hailstone/hailstone --csv /tmp/perf.csv` (and
`--live HOST[:PORT]` with `HAILSTONE_LIVE_USER`, `_PASSWORD` and `_CHARACTER` in the environment). `--display` uses
the desktop instead of the offscreen driver; don't mix such rows with the nightly's.

### Nightly GPU fallbacks

The paths only a weaker GPU takes (docs/graphics.md "Forcing the GPU fallbacks") are drawn on the nightly machine's
GPU: the Release zone viewer (`build-perf`) in `qeytoqrg` at noon with modern lighting, 300 frames on the offscreen
driver with `--validation`, once with nothing forced and once with each word of `HAILSTONE_GPU_FALLBACKS` alone
(`all` is not run: each word's errors are named apart). Each run's log is `logs/<night>/fallbacks/<word>.log`.

- A validation error (`[error] vulkan:`) or a run that does not end by itself fails the night and names the word.
- Validation warnings (performance hints among them) are counted in the summary, not failed.
- A word this GPU cannot force (`depth-d24` on AMD) is named in the summary; its run still draws, with the normal
  choice.
- Without the validation layer installed the step is noted as not checked.

### Vulkan validation runs

On Linux, use a Vulkan 1.3 device, a working SDL Vulkan surface, GNU `timeout` and a recent Khronos validation
layer. Vulkan SDK 1.3.275 has known false positives for [depth resolves](https://github.com/KhronosGroup/Vulkan-ValidationLayers/pull/7476)
and [present transitions](https://github.com/KhronosGroup/Vulkan-ValidationLayers/pull/7480). Upgrade the layer if
those appear. The checks leave all errors visible.

```sh
cmake --build build --target hailstone_tests
tools/check_vulkan.sh build
tools/check_vulkan.sh --gpu-assisted --logs build/vulkan-logs --timeout 600 build
```

Each pass runs `hailstone_tests -tc='Vulkan renderer*'` with `HAILSTONE_TEST_LOG=1` and
`HAILSTONE_TEST_SHADER_DIR` set to the build's `shaders/` unless overridden. The hidden windows exercise rendering,
resize, screenshots, failed uploads and upscaling, and recovery without game data or a server. Use the desktop,
`xvfb-run -a` with X11, or `SDL_VIDEO_DRIVER=offscreen` on a driver supporting headless surfaces.

Core validation and synchronization validation run separately. `--gpu-assisted` adds a third pass with GPU
instrumentation on supported hardware. The script checks which modes the layer reports at startup. A test failure,
timeout (default 300 seconds per pass), validation error or unconfirmed mode fails the run. Warnings are counted.
A missing layer fails by default. `--skip-missing-layer` reports a skip and exits 77 only if the tests themselves
passed. Logs go in a fresh `vulkan-checks.*` directory under the build, or in `--logs DIR`, one file per pass
(`core.log`, `sync.log`, `gpu-assisted.log`).

`tools/nightly.sh --vulkan` builds the tests in `build-perf`, uses the offscreen driver unless `SDL_VIDEO_DRIVER`
is set and reports a missing layer as skipped. `--gpu-assisted` includes those runs and requires validation.
The night's `vulkan.log` holds the summary and `vulkan/` holds the pass logs. These runs are independent of the
zone viewer's forced fallbacks and `EQ_GAME_DIR`.

### Nightly builds

`--publish` builds the Linux x64 and Windows x64 packages as a release is built (docs/updater.md "Making a release":
`tools/docker/build.sh <platform> --no-test` with `-DHAILSTONE_BROWSER=ON`, then `tools/make_update.py`) and uploads
them to one rolling pre-release, tagged `nightly`, on GitHub. With `HAILSTONE_NIGHTLY_ARM64_HOST` set, the Linux
arm64 package joins them, built and tested on that machine ("Builds on another machine" below).

- The version is the release's number with the label `nightly.<date>` (`HAILSTONE_NIGHTLY_LABEL`, which
  `release_options.sh` resets for a release). SemVer ranks `0.7.3-nightly.20261126` above `0.7.3-beta` and below
  `0.7.4-beta`, so a nightly's updater offers the next release and never the beta it came after.
- The updater reads `releases/latest`, which is never a pre-release, so no player is offered a nightly. The upload
  has no `hailstone-update.txt` and nothing signs it: the downloads and a `SHA256SUMS` file only.
- The containers do not run the tests (the Linux one cannot run the browser tests, Windows' Wine fails some): the
  Linux package's `hailstone_tests` run on this machine before the upload, in 8 parts at once. They leave out the
  cases that start the real CEF helper (`browser host: the CEF helper*`, `browser host: CEF's other processes*`),
  which time out on some desktops with release builds too.
- The Linux arm64 package builds on the arm64 machine while the two above build here, with the same options and
  the same tests (8 parts, without the CEF helper's cases or the game folder), in the release image there. Its
  summary line gives the test count. Failed tests or a failed build fail the night; a machine that does not answer
  leaves arm64 out of the night's downloads, with a summary line saying so. Its test logs go to the night's
  `package-tests-linux-arm64/`, its symbol files beside the others.
- The Windows package is then started under Wine (a copy, with the night's log folder as its data folder): it logs
  in to the live smoke tests' server with their character, enters the world and stops after 3600 frames at 60 per
  second, with a screenshot (`windows.png`). Not reaching the world fails the night. It runs on a 1280x720 screen
  of its own (`kwin_wayland --virtual --xwayland`), not the desktop's: with the monitor switched off at night the
  desktop has no outputs and SDL under Wine finds no display. It needs Wine, `kwin_wayland` and the
  `HAILSTONE_LIVE_*` settings; without them the summary says it was not started. Its Wine prefix is kept in the
  cache folder.
- The tests run without the desktop's display (`DISPLAY` and `WAYLAND_DISPLAY` unset), so the browser tests use
  headless Chromium: CEF's helper can fail to draw on a busy desktop session's display.
- Each night moves the `nightly` tag to the commit built (a forced update of that one tag, never of a branch),
  uploads the new downloads, removes the previous night's and rewrites the notes. A plain `git fetch` leaves a clone's
  old copy of the tag alone; `git fetch --tags` refuses to move it, which is harmless.
- The Windows nightly caps both the container CPU limit and Ninja jobs at 4, or fewer with `--jobs`.
  This limits concurrent file access under Wine even if the host exports `JOBS`. A failed package build gets
  one more attempt, reported in the summary.
- It needs `gh` signed in with write access, Docker, and the MSVC install `tools/docker/build.sh windows-x64` uses.
- `--package` does all but the upload, leaving the zips in the checkout's `release-nightly/`.
- Each package's symbol files (docs/hardening.md "Crash reports from release builds") go to
  `~/.cache/hailstone-nightly/symbols/<version>/<platform>/`, not to `release-nightly/`, so they are never uploaded. A
  night's folder is removed after 90 days.

### The timer

A user timer runs it nightly. Put both files in `~/.config/systemd/user/`, then run
`systemctl --user enable --now hailstone-nightly.timer`. `Persistent=true` runs a night missed while logged out at the
next login. `loginctl enable-linger` lets it run while logged out, but the upload then needs a `gh` login that does not
live in the desktop keyring, which is locked until the user logs in (a `GH_TOKEN` in `nightly.env`, say).

The service has a shell's environment only as set here: add the build settings the maintainer's shell gives, such as
`Environment=CMAKE_CXX_COMPILER_LAUNCHER=ccache` and `Environment=CMAKE_C_COMPILER_LAUNCHER=ccache`.

```ini
# hailstone-nightly.service
[Service]
Type=oneshot
ExecStart=/path/to/hailstone-client/tools/nightly.sh --publish
Nice=10

# hailstone-nightly.timer
[Timer]
OnCalendar=*-*-* 03:00
Persistent=true

[Install]
WantedBy=timers.target
```

## Not covered

- A change merged without the builds above is not built anywhere, unless the self-hosted build is switched on.
- Linux arm64 is built by the nightly run on an arm64 machine (when one is set), and for a release by hand
  ("Builds on another machine" below, or under QEMU with `tools/docker/build.sh linux-arm64`). Its tests run there,
  headless; the package itself has been run on one device only: a Qualcomm Snapdragon 8
  Elite (AYN Odin 3 Max, Kettle Linux, Mesa Turnip). Windows arm64 is not built. macOS arm64 is built only when its
  workflow is started.
- No macOS build has been run on a Mac with a display; on the runner the window, MoltenVK and the rendering are
  compiled and linked only.
- Nothing runs against a real game install or a server unless run by hand, or by the nightly run (game install only).

## Windows builds from Linux

`cmake/toolchains/clang-cl-xwin.cmake` builds Windows x64 on Linux with clang-cl and lld-link against the MSVC C
runtime and the Windows SDK, which [xwin](https://github.com/Jake-Shadle/xwin) downloads from Microsoft (accepting
Microsoft's license).

```sh
xwin --accept-license --arch x86_64 splat --output ~/.xwin      # once, about 1 GB; HAILSTONE_XWIN_DIR names another folder
cmake -S . -B build-windows -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
      -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/clang-cl-xwin.cmake
cmake --build build-windows
cmake --install build-windows --prefix dist/hailstone            # the client's folder, as a release has it
```

- It needs clang-cl, lld-link, llvm-lib, llvm-rc and llvm-mt (an LLVM install has them) and the build machine's
  glslang for the shaders.
- RelWithDebInfo writes `hailstone.pdb`; beside `hailstone.exe` it lets a crash report name the function. A Release
  with `-DHAILSTONE_SEPARATE_SYMBOLS=ON` writes it to `build-windows/symbols/` (docs/hardening.md "Crash reports
  from release builds").
- The tests run under Wine (`wine build-windows/hailstone_tests.exe`, with a `WINEPREFIX` of its own).

The compiler wrapper `clang-cl-xwin.sh` puts the target and the SDK's headers on every compile (CEF's CMake files set
`CMAKE_CXX_FLAGS` themselves) and turns off three warnings CEF's `/WX` would make errors and MSVC does not give:
`/MP` unused, missing field initializers, an undefined variable template. `xwin-include/` forwards a header CEF names
in another case than the SDK.

This is not MSVC: the release and the Windows check use MSVC under Wine (below).

### MSVC under Wine

MSVC 19.44 (Visual Studio 2022, as on the old `windows-2022` runner) runs on Linux under Wine with
[msvc-wine](https://github.com/mstorsjo/msvc-wine), to find crashes and warnings only MSVC shows. The download means
accepting Microsoft's license. Everything runs in containers, so msvc-wine's scripts never run on the host:

```sh
docker build -t hailstone-linux-build:24.04 -f tools/docker/linux.Dockerfile tools/docker   # also the Linux release image
docker build -t hailstone-msvc-build:24.04 -f tools/docker/msvc.Dockerfile tools/docker
git clone https://github.com/mstorsjo/msvc-wine ~/opt/msvc-wine-src
mkdir -p ~/opt/msvc ~/opt/msvc-home
# once, about 3.3 GB: MSVC 2022 and the Windows SDK, then msvc-wine's wrappers (bin/x64/cl ...)
docker run --rm -v ~/opt:/opt/host hailstone-linux-build:24.04 bash -c "apt-get update -qq && apt-get install -y -qq msitools \
    && cd /opt/host/msvc-wine-src && git checkout -q 514f8ea34842cd6d831804d0e9658d3a32870ae1 \
    && python3 vsdownload.py --major 17 --msvc-version 17.14 --sdk-version 10.0.26100 --accept-license --architecture x64 \
       --with-asan no --with-atl no --dest /opt/host/msvc && chown -R $(id -u):$(id -g) /opt/host/msvc"
docker run --rm --user $(id -u):$(id -g) -e HOME=$HOME/opt/msvc-home -v $HOME/opt:$HOME/opt hailstone-msvc-build:24.04 \
    $HOME/opt/msvc-wine-src/install.sh $HOME/opt/msvc
# a build: Release, in build-msvc/ (the browser helper too: HAILSTONE_BROWSER is on by default)
docker run --rm --cpus 20 --user $(id -u):$(id -g) -e HOME=$HOME/opt/msvc-home -e MSVC_DIR=$HOME/opt/msvc \
    -v $HOME/opt:$HOME/opt -v "$PWD:$PWD" -w "$PWD" hailstone-msvc-build:24.04 tools/docker/msvc_build.sh . build-msvc
WINEDEBUG=-all EQ_GAME_DIR= HAILSTONE_TEST_TRACE=1 wine build-msvc/hailstone_tests.exe
```

- Wine refuses a home folder it does not own, hence `HOME` under `~/opt`.
- The folders the build reads must be mounted at the same path: a worktree's dependency sources through
  `FETCHCONTENT_SOURCE_DIR_*`, a symlinked plugin clone.
- Under Wine a fast fail shows as doctest's "test case CRASHED: SIGSEGV", with the case named.
- Under Wine a tool now and then fails to open a file that is there (C1083 on a header, LNK1104 on an object, C1001
  in `p0io.c`; "Problems the first runs showed" above). `msvc_launcher.sh` runs such a command again, up to
  `MSVC_LAUNCHER_TRIES` times in all (default 5). It waits 1, 2, 3 and 4 seconds between attempts and logs the
  earlier errors to stderr. Only the final attempt supplies include dependencies to Ninja. Other failures stop
  immediately.
- CMake reloads the saved archiver from its compiler files when reconfiguring an existing build directory.
  `msvc_build.sh` uses `CMAKE_PROJECT_hailstone_INCLUDE` to set `CMAKE_AR` to `msvc_lib.sh` after that step, then
  checks the Lua and engine static library commands in `CMakeFiles/rules.ninja`. The wrapper runs Microsoft's
  `lib` through the same retry logic. `tests/test_msvc_launcher.py` exercises the launcher and reconfiguration.

This is the build the Windows release is made from (docs/updater.md "Making a release").

### Builds in containers

`tools/docker/build.sh` builds, tests and installs a platform in one command (`compose.yaml`): a shortcut for the
commands above, with the same Dockerfiles, Release, and `msvc_build.sh`.

```sh
tools/docker/build.sh linux-x64      # build-linux-x64/, then dist/linux-x64/hailstone
tools/docker/build.sh windows-x64    # build-windows-x64/, then dist/windows-x64/hailstone
tools/docker/build.sh linux-arm64    # native on an arm64 machine, under QEMU elsewhere (slow, the tests most of all)
tools/docker/build.sh all            # the three; --no-test after the platform skips the tests
```

#### Settings

- `CPUS` is the containers' CPU limit (default 8). `JOBS`, ninja's `-j`, follows it unless set. Keep the sum of
  every build running on the machine within its cores.
- `CMAKE_ARGS` adds configure options, split at whitespace (an option cannot hold a space), also to an existing
  build folder.
- Every run configures the build folder again with the release's settings first (`tools/docker/release_options.sh`):
  Release, the key of `update-key.pub` as `HAILSTONE_UPDATE_KEY`, no sanitizer, `HAILSTONE_ALLOW_IN_EQ_FOLDER` off
  and the default feed, index and page addresses. `CMAKE_ARGS` comes after them, so it can change any of them, but
  an option it no longer names does not stay from an earlier run. The script stops when `update-key.pub` holds no
  key.

#### Images and containers

- The images are tagged `hailstone-compose-linux:24.04` (`-arm64`) and `hailstone-compose-msvc:24.04`, apart from
  the ones built by hand above.
- An image is built only when it is missing or a Dockerfile changed since it was built (its stamp,
  `.docker/images/<service>`), so a run needs nothing from Ubuntu's servers. `REBUILD_IMAGES=1` builds it anyway; a
  newer apt snapshot (`APT_SNAPSHOT` in `linux.Dockerfile`) is a Dockerfile change, so it rebuilds both.
- The Linux image has ccache, kept per platform in `.docker/ccache/<platform>` (ignored by git).
- The MSVC image adds `wine32`. Without it `wineboot` can stop before Wine has a `TEMP` folder, and `cl` fails with
  D8037.
- The containers run as the checkout's owner, so nothing ends up owned by root and Chromium (which refuses root)
  can run the browser tests.
- Only the checkout is mounted, at its own path, with git's folder read-only for the version line.
  - A plugin clone that is a symbolic link to another folder (a worktree's `plugins/nms`) is left out of the build.
  - A plugin cloned into `plugins/` is built and tested as usual. The install leaves it out, as a release does.
- Only the Linux test runs drop Docker's seccomp and AppArmor profiles. Chromium's sandbox makes user namespaces,
  which they refuse.

#### Builds on another machine

`tools/docker/remote_build.sh HOST linux-arm64` builds a Linux package natively on another machine over SSH: for
arm64, minutes on an arm64 machine rather than hours under QEMU. `HOST` is `user@address`, reached with a key; it
needs git, rsync and rootless podman, nothing else.

- It pushes the checkout's `HEAD` to `~/hailstone-remote/src` there (a clone kept between runs, with its build folder
  and ccache), so any commit builds, one GitHub lacks too.
- It builds the release image there from `tools/docker/linux.Dockerfile` and runs `linux_build.sh`,
  `hailstone_tests` (8 parts at once, without the game folder or the cases that start the real CEF helper; `--no-test`
  skips them) and the install in it, as `compose.yaml` runs them: the checkout at its own path, as its owner, the
  tests unconfined.
- The install comes back to `dist/<platform>/hailstone`, ready for `tools/make_update.py`, the symbol files to
  `SYMBOLS_DIR` and the test logs to `REMOTE_LOGS`. `CPUS` (default: the machine's cores, at most 20) and
  `CMAKE_ARGS` work as for `build.sh`.
- It exits 3 when the machine does not answer, 2 when tests fail and 1 for anything else.

#### Windows and other platforms

- Windows uses an existing msvc-wine install, read-only: `MSVC_DIR`. By default that is `~/opt/msvc` when it has
  `bin/x64/cl` (the install above), else `.docker/msvc`, or `~/opt/msvc` when the checkout cannot hold symlinks (a
  network share, such as a CIFS folder shared with Windows): MSVC's unpack is full of them.
  - With none there, `MSVC_ACCEPT_LICENSE=1` accepts Microsoft's license and downloads one into `MSVC_DIR`
    (`tools/docker/msvc_setup.sh`: msvc-wine pinned to a commit, MSVC to 17.14 and the SDK to 10.0.26100, as the
    release install has them). Without it the script stops.
  - Wine's home (`WINE_HOME`) is `.docker/wine-home`, one per checkout. When the checkout cannot hold symlinks it is
    a folder of that checkout's own under `~/.cache/hailstone/wine-home/`.
- The Windows tests run under Wine with Microsoft's runtime DLLs copied beside them. They leave out the cases that
  fail only under Wine:
  - the browser tests (Chromium does not run under Wine);
  - "cancelled ends a transfer stalled waiting for the answer" (above);
  - "allow_url refuses an empty..." (Wine's WinHTTP reports another address to the check);
  - the WebSocket cases with a ping in the middle of a large upload or between a download's fragments, which check
    nothing under Wine (its WinHTTP breaks the connection on a ping with a payload, "Problems the first runs showed"
    note 5).

  Run them on Windows by hand when a change touches the browser or `web/`, and for a release.
- A file's time is turned into calendar time without MSVC's `clock_cast` (`core/file_time.h`): it goes through
  `utc_clock`, whose leap second table loads `icu.dll`, and under the image's Wine 9, which has none, `lfs.attributes`,
  `lfs.touch`, bug reports and the story window's links threw "Module not found". The fixed offset from FILETIME's
  1601 epoch is what Windows' own conversions use.
- Under Wine, `create_symlink` reports success but makes something `is_symlink` does not take for a link, so the
  tests of links that escape a folder (shared files, UI packs, UI data, character import) skip their link checks
  there, as they do on a Windows that cannot make links (no Developer Mode). Only a run on Windows with links allowed
  checks them.
- The script does not register QEMU for linux-arm64, since that changes the host's kernel settings. It prints the
  pinned `tonistiigi/binfmt` command to run once per boot.
- macOS is not built here: Apple's compiler and SDK run only on a Mac ("macOS arm64" below).

## clang-tidy

Not in CI. By hand: configure the tree with Clang (no build needed) and run
`run-clang-tidy -p build -quiet -header-filter='.*/src/.*' '.*/src/.*\.cpp$'` with the root `.clang-tidy`.

## macOS arm64

On hold until someone can test and maintain macOS (docs/plan.md, 0.9): a release does not wait for it, and no macOS
build comes with one. The workflow is kept, so it can be started as below.

`.github/workflows/macos.yml` runs on GitHub's `macos-15` runner (Apple Silicon, Apple Clang):

1. a Release build;
2. `hailstone_tests` (without game files or vectors);
3. `cmake --install`;
4. an ad hoc signature on every Mach-O file of the install (Apple Silicon runs no unsigned code, and rpath edits can
   leave the linker's signature stale).

It fails when the binary or a renderer needs a library outside the system's and its own folder. The artifact,
`hailstone-macos-arm64`, is the installed folder as a tar (which keeps the executable bits a zip drops).

Start it from the Actions tab, with `gh workflow run macos.yml -f ref=<commit or tag>`, or by pushing a
`macos/<topic>` branch; then `gh run download <run> -n hailstone-macos-arm64` and `tar xf` it. The repository is
public, so its minutes are free.

The build:

- sets `CMAKE_OSX_DEPLOYMENT_TARGET` to 13.3 (the first macOS whose libc++ formats floating-point numbers);
- builds the native Metal module and its shader library using Xcode, checks their installation and checks the
  module's linked libraries for Vulkan dependencies (docs/graphics.md "Metal"). It runs the hidden-window
  GPU test with API validation when the runner exposes a compatible Metal device. Use `-f metal=false` to
  omit the Metal build. The general tests run independently with a physical temporary path because file
  locks reject symlinked ancestors. A failed drawing check or general suite blocks installation.
- fetches MoltenVK's prebuilt release for Vulkan (cmake/Dependencies.cmake);
- leaves the in-game browser out (CEF needs app bundles there).

There is no Developer ID signature or notarization, by choice. Players clear the download's quarantine (README.md
"Download").
