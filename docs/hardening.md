# Parser hardening

The client parses untrusted bytes from the network (session, login, world and zone packets) and from game files
(PFS/S3D/EQG archives, WLD, TER/MOD/ZON, heightmap DAT, DDS/BMP/TGA, XMI, sound and effect tables, ini). This page
lists what is checked, with synthetic inputs only, and what was found.

## Sanitizer build

```sh
cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DHAILSTONE_SANITIZE=ON
cmake --build build-asan --target hailstone_tests
ASAN_OPTIONS=detect_leaks=1 ctest --test-dir build-asan --output-on-failure
```

`HAILSTONE_SANITIZE` adds `-fsanitize=address,undefined -fno-sanitize-recover=undefined` to every target (GCC or
Clang), so a finding aborts the test with a stack trace. UBSan's `vptr` check is off (`-fno-sanitize=vptr`): it makes
every caller name a class's typeinfo, and the renderers' classes have theirs only in the renderer module, which the
client loads at run time and does not link. The findings below came from the fuzz tests; the rest of the
suite ran clean.

The lookup collector's per-thread pointer is `constinit thread_local` (null in every new thread, no dynamic
initialization wrapper). Keep it so: it avoids a GCC 13.3/ELF TLS-relaxation bug where an optimized sanitizer null
check reused flags from an ADD the linker had replaced with LEA.

## Fuzz-style tests (always on, a few seconds)

The tests are `tests/fuzz_net_test.cpp`, `tests/fuzz_assets_test.cpp` and `tests/fuzz_server_cfg_test.cpp`, with
helpers in `tests/fuzz_support.h`. Inputs are deterministic (SplitMix64, fixed seeds):

1. known-good synthetic fixtures cut at every length up to 700 bytes (sparser beyond);
2. seeded mutations: bit flips, boundary bytes, 32-bit fields overwritten with `0xffffffff`/`0x80000000`/small
   counts, deleted/duplicated runs, appended tails;
3. random data behind a valid magic.

`tests/fuzz_alloc_guard.cpp` replaces `operator new` so a single request over 64 MB (a parser trusting a bogus
length) fails the test, as does a call over 2 s.

| Area | What is run | Must |
|---|---|---|
| 338 typed decoders `decode_*(const AppPacket&)`, and the game-side decoders of server data (`tests/fuzz_decoders.inc`; a test checks the list covers every such declaration in `src/net/*.h` and `src/game/*.h`) | 5 patterns (zeros, 0xff, counting, random, text) of 24 KB cut at ~900 lengths each, 300 mutations, and an opcode sweep for the decoders that look at the opcode | never throw, never over-allocate |
| Session codec | `decode_datagram` for all pass/CRC combinations (also mutated plain packets re-encoded with a valid CRC), `decompress_body` (including a zlib bomb), `split_combined`/`split_app_combined`, `decode_app`, `parse_session_response`, `InboundStream` (fragments, out-of-order, wraparound, 20 000 random packets) | never throw |
| Live `Session` | a real session over loopback UDP receiving 3 000 corrupt datagrams | keep running |
| Login replies | `parse_handshake_reply`, `parse_login_reply`, `parse_server_list`, `parse_play_reply`, `parse_kick_reply`, `reply_body`, with compressed/bomb seeds (a test checks every `parse_*` of raw bytes in `src/net/*.h` is fuzzed here or in the session codec's test) | error by exception only (the caller catches `std::exception`) |
| Server configuration | `plugin::parse_server_cfg`, with enabled/disabled policies, malformed headers/lines, identity lists, embedded NULs, binary input, truncations and seeded mutations, up to 16 KiB per input (`tests/fuzz_server_cfg.h`) | never throw or over-allocate; every add-on identity kept is a normalized owner/repo; disabled add-on rules remain inactive, invalid enabled policies refuse installed add-ons' files but never the server's own, explicit blocks win |
| Character looks | `parse_look`, with valid looks cut at every length, seeded mutations and random bytes up to 1100 (`tests/character_look_test.cpp`) | never throw; an accepted look comes back the same through `look_text` and `parse_look` |
| Shared GPU textures | the transport's frame header (`gpu_ipc_wire::decode_header`), the broker's request parser (`gpu_cache::decode_request`, with the texture recipe it carries) and the recipe decoder (`gpu_cache::decode_texture`) | errors by `std::exception` |
| Assets | PFS (multi-block), WLD (mesh fixtures plus every fragment type 0x03-0x37, `build_mesh` with its parts checked against its indices and vertices, `build_skeleton_pose`), EQG TER/MOD, ZON, heightmap ZON/DAT, ECO, TOG, water, EQGS/EQGM meshes, animations, EQGL layers, PTS/PRT points and emitters, texture animation lists, radial flora (ECO flora layers, RFD definitions), `Resources/OnDemandResources.txt`, DDS/BMP (all depths, RLE)/TGA, DDS cube maps made octahedral, WLD detail palette maps, JPEG, XMI, `_sounds.eff`, spellsnew, the old `spells.eff` (switch particles), EDD, sound-bank/asset/emt/race text, ini, zone-line tags | no crash/hang/huge allocation; errors by `std::exception` |
| M2 models extension | MPQ archives (header versions 1 and 2, every way of storing a file), BLP, DBC, M2 models (posed, their emitters and ribbons run, the static mesh and posed batches; the chunked kind too), skins, `.anim` files (chunked too), and its text files (override blocks, `eq_item_model_overrides.txt`, `item_visuals.txt`, `spell_visuals.txt`, `eqspell_overrides.txt`, `.m2ref`, `placements.txt`, `assets.txt`); built with the extension only | no crash/hang/huge allocation; errors by `std::exception` |

#### libFuzzer targets

Optional libFuzzer targets (`-DHAILSTONE_LIBFUZZER=ON`, Clang) come from `tests/fuzz_libfuzzer.cpp`:

- `fuzz_pfs`, `fuzz_wld`, `fuzz_soe`, `fuzz_packets`;
- `fuzz_texture`, which also runs the cube map, palette map and JPEG decoders;
- `fuzz_decoders`: every typed decoder of `tests/fuzz_decoders.inc`, byte 0 choosing it;
- `fuzz_zip`: the updater's package zip and manifest;
- `fuzz_server_cfg`: server configuration and opt-in policy invariants, up to 16 KiB of text;
- `fuzz_gpucache`: the shared GPU texture transport's frame header, broker requests and texture recipes;
- `fuzz_models`: EQGL layers, PTS, PRT, texture animations, ECO flora, RFD and the old `spells.eff`, byte 0
  choosing;
- `fuzz_m2` (with the M2 models extension): MPQ archives, BLP, DBC, M2 models (posed, their emitters run), skins,
  `.anim` files and the extension's text files, byte 0 choosing.

They were first built with Clang on 2026-11-26 (`fuzz_decoders` lacked four decoders' headers until then), and the
nightly run (docs/ci.md "Nightly run") builds and runs them all on corpora kept between nights. A first two-minute run
of each found nothing. The deterministic tests stay the always-on part.

## Findings and fixes

| Where | Problem | Fix |
|---|---|---|
| `sdk/hailstone_byte_io.h` (`core/byte_io.h`) `ByteReader::strnlen_bounded` | `memchr(nullptr, 0, 0)` on an empty buffer (UB), via `fixed_string`/`cstring` | return 0 for a zero length |
| `src/assets/pfs.cpp` `inflate_entry` | the directory's file size sized a `std::vector` unchecked: a 12-byte entry could request 4 GB | reject a size above 1032 x the archive size (zlib's maximum expansion) |
| `src/assets/pfs.cpp` `inflate_entry` | within that ratio, ~4 MB of junk could still declare 4 GB, zero-filled up front | the output grows with what zlib writes (64 KB, then doubling) |
| `src/assets/eqg_character.cpp` `build_model` | EQGA key times 0 and 0xFFFFFFFF resampled to 21 million poses per bone | a clip is cut at 4096 frames (13.6 minutes at 200 ms) |
| `src/app/lua_ui.cpp` `UiApi` frame, the code editor's, chat tab bar's and windows' frame marks, `ui.GetFrameCount` | frame numbers held in `int` (UiApi's own `++frame`, ImGui's `FrameCount`): undefined past `INT_MAX`, 2^31 frames (about 25 days at 1000 fps); `UiApi::replaces` subtracts them | one 64-bit frame number (`ui/imgui_frame.h`: ImGui's count widened, wrap-aware) and `std::uint64_t` UiApi frames; sentinels as `std::optional`. ImGui's own `int` stays inside ImGui |
| `src/assets/eqg_character.cpp` `EqgCharacterStore::part_mesh` | a long Resources/Layers chain recursed once per link (stack overflow) | a layered part follows at most 8 rows to its base |
| `src/assets/zone_fires.cpp` `merge_fires` | a non-finite or absurdly scaled flame cast NaN to int64 or walked (1e14)^2 grid cells | drop non-finite flames and those over 1000 units; grid cells saturate |
| `src/assets/eqg.cpp` `light_definition_color` | `*COLOR 1e400` in a light .def cast inf to int64 (UB) | `saturate_cast`; a non-finite `*INTENSITY` is 1 |
| `src/assets/texture.cpp` `decode_bmp` | `biClrUsed` over what the bit depth indexes wrote past the palette (heap overflow) | clamp the entry count to `1 << bits` |
| `src/assets/eqg.cpp` `parse_heightmap` | tile longitude/latitude `i32 - 100000` overflowed near `INT_MIN` | subtract as `uint32_t` and wrap |
| `src/assets/eqg.cpp` `HeightmapTile::height_at` | a non-finite position reached float-to-unsigned casts | treat non-finite coordinates as 0 |
| `src/net/movement_packets.cpp` `decode_find_person_reply`, `src/game/player_path.cpp` `handle_reply` | an all-NaN reply left the path empty, then read its last point (UB) | non-finite points are dropped in the decoder; a reply that leaves no point is a failed find |
| `src/game/player_path.cpp` `load_path_settings`, `trim`, `walk` | a `SegmentLength` or `ControlSegmentLength` of 0 or less, a negative or tiny `LODFactor`, or a NaN `MergeDistance` in Path.ini looped forever or grew without end | such values take the defaults; trim adds at most the reply's 10000 points, and a drawn segment at most 256 |
| `src/game/collision.cpp` `CollisionMesh::build`, `object_collision.cpp` `ObjectShape::from_mesh`, `zone_ladders.cpp` | a mesh part reaching past the index list read out of bounds | the part ends at the list's end |
| `src/assets/zone_flora.cpp` `CoverGrid` | ~256 zone-sized roof triangles wrapped the 32-bit cell totals: the index was under-allocated and overrun | a triangle over 1,024 cells goes to a list tested at every point (at most 256); the cells hold at most 2^24 references; the rest are no cover |
| `src/assets/zone_flora.cpp` `ZoneFloraGrower`, `CoverGrid` | a non-finite vertex reached float-to-int casts; a 1e9-unit triangle split into 4^10 pieces over millions of tiles | triangles with a non-finite vertex or one past 100,000 units are left out; at most 2^21 pieces; the cell lookup clamps as a float |
| `src/assets/wld.cpp` `string_at`, `src/assets/eqg.cpp` `string_at`, `src/assets/eqg_character.cpp` `name_at` | each reference into a long run without a NUL copied all of it (terabytes for a 5 MB run and a million fragments) | a name ends after 256 bytes (the longest in the RoF2 files is 59); the EQGS/EQGA reader, which refuses an unterminated name, refuses a longer one |
| `src/assets/eqg.cpp` `parse_heightmap` | tiles were reserved at 12 bytes per tile for a ~160-byte record: 3.4 GB for a 256 MB DAT | reserved by the smallest record a tile can have (its vertices, flags and seven words) |
| `src/assets/eqg.cpp` `nearest_painted_tile` | `lng + dx` overflowed near the int32 limits | in 64 bits; a neighbour past the limits is none |
| `src/assets/png_read.cpp` `decode_png` | the whole stream was inflated, then unfiltered into a second copy: 1.3 GB peak from 500 KB | inflated a row at a time into two row buffers, written straight into the image; the stream must still end where the image does |
| `src/assets/texture.cpp` `decode_bmp` (RLE) | a 130 KB RLE8 could declare 8192 x 8192, decoded via a 64 MB index buffer into a 256 MB image | refused when the size is over 128 pixels per byte of data (+512 bytes), what runs can fill; decoded straight into the image |
| `src/assets/character_dress.cpp` `layered_texture` | layers were composited at the widest width by the tallest height: 16384 x 1 plus 1 x 16384 made 1 GiB | composited at the size of the layer with the most texels |
| `src/assets/wld_zone.cpp`, `src/assets/eqg_zone.cpp` (lights) | a non-finite light position, colour or radius (`lights.wld`, EQG DAT or ZON) reached the light grid | left out at load (`finite_light`) |
| `src/assets/wld.cpp` header and 0x03 | the fragment count and a bitmap's name count were checked only against the bytes left, at 8 and 2 bytes each, while a parsed fragment is well over 100 bytes and a name a `std::string`: a small archive whose member inflates to its 256 MB limit asked for gigabytes | absolute caps far above the RoF2 files (`wld::kMaxFragments` 524288 against 55572; 4096 names against 12) |
| `src/nav/nav_mesh.cpp` `InputGeometry::finish` | the tile grid was sized from the raw vertex bounds: one vertex at 1e30 asked for billions of tiles, and one past `int`'s range made the tile cast undefined | triangles past 100000 units are left out (as ground_refine and zone_flora take them), and geometry needing more than 2^20 tiles builds no mesh |

Valid input behaves as before. The packet decoders, session layer, login parsers and the WLD, ZON, model, DDS, TGA,
XMI and table parsers had no findings.

## Not covered

- Real game files: the synthetic fixtures reach the parsers' normal paths but cannot reproduce every real-world quirk.
- Packet decoders get structure only from the patterns above; deep fields behind several valid prefixes (e.g. the
  later parts of the player profile) are reached only with all-zero or counting data.
- `ReliableChannel` (timing logic, no parser) and the game-connection state machines beyond the `Session`.
- Windows/macOS: the sanitizer build was run on Linux with GCC only.

## Mapped game archives

`PfsArchive::open` can map an archive read-only (`platform::MappedFile`). Callers going through `GameDir` map files
in the asset folder or the classic folder (`PfsArchive::storage_for`), which Hailstone never writes.

A file in a server's overlay (`servers/<id>/assets`) is read into the heap: the server files sync replaces overlay
files while the client runs, and Windows refuses a rename over a mapped file. A file that cannot be mapped (no
address space, a file system that cannot map, an empty file) is also read into the heap.

#### A file changed under the mapping

A game file that another program truncates or rewrites in place while it is mapped (a patcher, launcher or sync
tool writing into the game folder alongside the client) is handled as a malformed archive, not a crash:

- A read of a page past a truncated file's new end faults: SIGBUS on Linux and macOS. On Windows the truncation is
  refused while a view of it is mapped (`SetEndOfFile` fails with `ERROR_USER_MAPPED_FILE`, per Microsoft's
  documentation), and the fault (`EXCEPTION_IN_PAGE_ERROR`) comes only from a read error of the disk or share the
  file is on.
- `PfsArchive` never parses the mapping itself. It copies what it reads (the header, the directory, each member's
  compressed blocks) out through `platform::MappedFile::read`, and parses and inflates the copy. The copy is a
  `memcpy` inside a guard: `__try`/`__except` for `EXCEPTION_IN_PAGE_ERROR` on Windows, and on POSIX a SIGBUS handler
  that jumps back to the copy when the faulting thread is inside one. The read then throws, and the caller treats it
  as it treats any archive it cannot read. Since only the `memcpy` runs inside the guard, no parser is left half-way.
- Every other SIGBUS is handed to the action that was there before (the crash handler, or the default). A handler
  installed later replaces the guard's; each read checks this (one `sigaction` query) and puts the guard back, with
  that handler as its predecessor.
- An edit in place, without a truncation, hands the parsers bytes that change between reads. The parsers bound every
  read against the archive's length, so such bytes are treated like any malformed file.

The private copy is one member's compressed bytes at a time; each thread keeps a buffer of up to 4 MiB for it between
reads. Opening six archives of the NMS folder mapped (Greater Faydark's three, `global_chr`, `potranquility`,
`dulak_obj`) and inflating every member (63 MB) took 118 ms before and 124 ms with the copies and the guard, best of
seven on one core; the rest of a zone load (parsing, textures, uploads) is not affected.

Mapping stays because:

- Hailstone never writes the game folder (docs/layout.md), and nothing else is expected to while the client runs;
- a patcher that does is expected to replace files by rename (which leaves the old mapping intact on POSIX) rather
  than truncate them;
- the gain is the archives' size in private memory: character archives stay open for the whole session.

A file replaced by rename is picked up the next time the archive is opened (another zone,
`CharacterArchiveCache::clear()` after an asset-folder or overlay change).

## Crash reports from release builds

A crash writes `logs/<log's name>-crash.txt`, and on Windows `<log's name>-crash.dmp` beside it (docs/layout.md
"Crash reports"). Release and nightly builds ship no debug information, yet their reports can still name functions and
source lines: the debug information is made at build time and kept aside, never shipped.

### What the build keeps

`-DHAILSTONE_SEPARATE_SYMBOLS=ON` (`cmake/SeparateSymbols.cmake`; off by default, on in every release and nightly
package build through `tools/docker/release_options.sh`) changes only Release and MinSizeRel builds:

- GCC and Clang compile with line tables only (`-g1`, Clang's `-gline-tables-only`): function names, inlining and
  source lines, without types or variables. After each link the shipped binaries' debug sections go to
  `build/symbols/<binary>.debug` (`objcopy --only-keep-debug`, compressed), and the binary keeps a
  `.gnu_debuglink` to it. The binaries are `hailstone` and `browser/hailstone-web`. A fetched `libSDL3.so` is split
  the same way when installed, since CMake cannot add a step to another folder's target. The CEF libraries are
  stripped at install, as before.
- MSVC compiles with `/Z7` and links with `/DEBUG /OPT:REF /OPT:ICF /INCREMENTAL:NO`: the linker's defaults
  without `/DEBUG`, so the code is a plain Release's. The PDBs (SDL3's too, when fetched) go to `build/symbols/`
  with a copy of `hailstone.exe` and `hailstone-web.exe`. The binary names its PDB by file name alone
  (`/PDBALTPATH:%_PDB%`), not by the build machine's path.
- Debug information does not change the code GCC, Clang or MSVC generate. The shipped binary differs from a Release
  without the setting only in its build ID, its debug link (Linux) and its debug directory (Windows). Checked on
  Linux with GCC 16: the client's `.text` and `.rodata` are byte for byte the same; `hailstone.debug` is about 40 MB
  (114 MB before compression).
- Every ELF link has `-Wl,--build-id`, whatever the setting, so every Linux report names its build.
- `cmake --install` and so the downloads (`tools/make_update.py` zips the install) hold none of the symbol files.
- macOS: not yet (the setting does nothing there).

`tools/docker/build.sh` copies `build-<platform>/symbols/` to `release-symbols/<version>/<platform>/` after the
install (`SYMBOLS_DIR` names another folder; `release-symbols/` is ignored by git). The nightly run keeps its own in
`~/.cache/hailstone-nightly/symbols/` for 90 days. Neither is uploaded. Keep a release's folder for as long as
players may run that version: without it, its reports name no functions.

### Reading a Linux report

On Linux the report has a `build-id:` line, the program's GNU build ID (`platform::crash_build_id`, read with
`dl_iterate_phdr` when the handler is installed, so the signal path still only copies a fixed buffer), and a
`stack:` of glibc's frames (`/opt/hailstone/hailstone(+0x1a2b3) [0x5555...]`).

```sh
tools/symbolize_crash.py logs/20261126-101500-4242-hailstone-crash.txt --symbols release-symbols/
tools/symbolize_crash.py hailstone-crash-20261126-101503.zip --symbols ~/.cache/hailstone-nightly/symbols/
tools/symbolize_crash.py crash.txt --debug-file build/symbols/hailstone.debug   # no build-id line, or a local build
```

It finds the `.debug` file whose build ID is the report's (searching the folder through), and names each frame of the
client's binary with `llvm-symbolizer` (preferred: binutils' `addr2line` names an inlined function after its caller)
or `addr2line`, the functions inlined into it beneath. Frames of other modules (libc, SDL, the driver, a plugin) are
printed as they are. A bug report's zip is read as it is (its `crash/*-crash.txt`). A frame's address is a return
address, so the line looked up is the call's; the frame the signal interrupted (two after the handler's own) is
looked up at the faulting instruction itself. The tool is tested by `tests/test_symbolize_crash.py` (CI's `ui-api`
job), which also splits and symbolizes a small program when a C compiler and binutils are installed.

A report from a build without the setting (a self-built Release) has a build ID too, but no symbol file: rebuild
the same commit with the setting and the same compiler, or use a RelWithDebInfo build's binary as `--debug-file`
when it is the one that crashed.

### Reading a Windows minidump

The minidump names each module with its PDB's GUID and age, so a debugger matches the archived `hailstone.pdb` by
itself. Point its symbol path at the version's folder (`release-symbols/<version>/windows-x64`, which holds
`hailstone.exe` and `hailstone.pdb`):

- WinDbg: File > Open Crash Dump, then `.sympath+ <folder>`, `.reload`, `!analyze -v` and `k` for the stack.
- cdb: `cdb -z <log's name>-crash.dmp -y <folder> -c "!analyze -v; k; q"`.
- Visual Studio: open the `.dmp`, then Debug with Native Only and give the folder when it asks for symbols.

The dump holds no heap and only the pointers of the stacks (docs/layout.md "Crash reports"), so locals' values
are not in it; the stack, registers and modules are. Nothing here reads one automatically; on Linux, Mozilla's
`minidump-stackwalk` (rust-minidump) could, with symbol files made from the PDB by `dump_syms`, but neither is among
the build machine's tools.

## Windows allocation profiling

The memory checkpoints split resident memory, Windows private commit, GPU allocations and estimated character
payloads. When private commit has no measured owner, record allocation stacks with WPR (its Heap and
VirtualAllocation profiles) rather than assuming a leak. `wpr -profiles` and `wpr -help heap` show what the installed
recorder supports.

See Microsoft's [Recording for Heap Analysis](https://learn.microsoft.com/en-us/windows-hardware/test/wpt/recording-for-heap-analysis)
and [WPR command-line options](https://learn.microsoft.com/en-us/windows-hardware/test/wpt/wpr-command-line-options).

#### Preparing the run

Record one client from before login to after the repeated zoning route. Build with symbols
(`cmake --build build-msvc --config RelWithDebInfo --target hailstone` for a Visual Studio build) and keep the
matching `hailstone.exe` and `hailstone.pdb`: without the PDB, stacks do not resolve to functions. Put traces under
the ignored `build-msvc/` folder.

In an **elevated PowerShell** at the repository root, with Hailstone closed:

```powershell
wpr -status
wpr -HeapTracingConfig hailstone.exe
```

Do not cancel someone else's active recording. Note the heap-tracing configuration to restore it afterwards. When it
was disabled:

```powershell
New-Item -ItemType Directory -Force .\build-msvc\memory-profile | Out-Null
$trace = Join-Path (Resolve-Path .\build-msvc\memory-profile) ("route-{0:yyyyMMdd-HHmmss}.etl" -f (Get-Date))
wpr -HeapTracingConfig hailstone.exe enable
wpr -start Heap -start VirtualAllocation -filemode
```

#### Recording the route

Check each command succeeds. Launch `build-msvc/hailstone/hailstone.exe`, log in, run the route and return to the
first zone. Stop **while the client is still in that zone**, before shutdown frees the outstanding allocations:

```powershell
wpr -stop $trace
wpr -HeapTracingConfig hailstone.exe disable
```

Always restore the initial configuration afterwards (leave it enabled if it was). It affects only newly launched
clients. Tracing adds overhead, so compare normal memory from the client logs too.

#### Reading the trace

1. Open the ETL in Windows Performance Analyzer and load the matching executable/PDB symbols.
2. Filter to the Hailstone PID.
3. In Heap Allocations, compare outstanding allocations at first settled Kael and return-to-Kael, grouped by
   allocation stack.
4. Inspect VirtualAlloc Commit LifeTimes for large committed regions outside those heap allocations.

Keep the route's log (`logs/<start>-<pid>_<character>_<server>.log`). Native heap allocations, allocator-retained commit and graphics-driver regions are
distinct categories: do not count the same bytes twice. The trace alone does not say which one explains a gap.
