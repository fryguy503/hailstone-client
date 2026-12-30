# Third-party code and references

Hailstone itself is GPL-2.0-only (it includes MacroQuest code, below); its plugin SDK (`sdk/`) is MIT (NOTICE.md). Everything listed here keeps its own
licence. All of it is compatible with GPL version 2 except MoltenVK and Material Icons (both Apache-2.0) and
WoWDBDefs' table definitions (CC BY-SA 4.0). None of them is compiled in: MoltenVK is a separate library shipped
beside the macOS binary, Material Icons a font file the client reads from `fonts/` at run time, and the table
definitions data files it reads from `m2/db2/dbdef/` at run time, each unchanged and with its licence.

## Libraries

| Library | Licence | Use |
|---|---|---|
| SDL3 | zlib | window, input, audio device, Vulkan surface |
| Vulkan-Headers | Apache-2.0 / MIT | Vulkan API |
| volk | MIT | Vulkan loader |
| MoltenVK (github.com/KhronosGroup/MoltenVK, release v1.4.2, the prebuilt `MoltenVK-macos.tar`) | Apache-2.0 | Vulkan on Metal, macOS only: shipped beside the client as `libMoltenVK.dylib`, with `MoltenVK-LICENSE.txt` |
| Vulkan Memory Allocator | MIT | GPU memory |
| glm | MIT (Happy Bunny) | maths |
| zlib (the system's, else zlib-ng 2.2.4 built zlib-compatible: github.com/zlib-ng/zlib-ng) | zlib | PFS archives, the session layer's compression, PNG and zip reading and writing |
| doctest | MIT | tests only |
| Go's standard library and runtime (go.dev) | BSD-3-Clause ([license](licenses/go.txt)) | the browser build's launcher alone (`web/launcher`) |
| libzmq (github.com/zeromq/libzmq, v4.3.5), built static without CURVE, libsodium or drafts | MPL-2.0 | the scripts' actors between the clients on one machine (`src/platform/zmq_pubsub.cpp`); `-DHAILSTONE_ACTORS_ZMQ=OFF` builds without it |
| Dear ImGui (github.com/ocornut/imgui, v1.93.0, with its SDL3 and Vulkan backends) | MIT | the immediate-mode UI the Lua UI packs and the developer screens draw with |
| netImgui (github.com/sammyfreg/netImgui, v1.13 at 264e5f4a), copyright 2021 Sammy Fatnassi | MIT | its draw frame command (`NetImgui_CmdPackets_DrawFrame.cpp`, built from a patched build-local copy, cmake/Dependencies.cmake): a headless box's windows sent to the display; `src/ui/remote_frame.cpp` reads its packed frames after its `DecompressData` and its server's `ProcessCmdDrawFrame`, with bounds checks of its own |
| Crest nameplate presentation and settings code (Fryguy, 2026, revision `5eaf9e1`) | MIT ([license](licenses/nameplate-manager.txt)) | world-nameplate styles, layout, eye, dove and sleep icons, profile format and archived Lua profile migration |
| dr_wav, dr_mp3 (github.com/mackron/dr_libs, tag wav-0.14.6, with mp3-0.7.4) | public domain or MIT No Attribution (licenses/dr_libs.txt in the installed client) | WAV and MP3 decoding (`src/audio/pcm.cpp`) |
| Roboto 3.016 (github.com/googlefonts/roboto-3-classic, release v3.016, `unhinted/static/Roboto-Regular.ttf` and `Roboto-Bold.ttf`), copyright 2011 The Roboto Project Authors | SIL Open Font License 1.1 (`fonts/Roboto-OFL.txt`) | `fonts/Roboto-Regular.ttf` and `fonts/Roboto-Bold.ttf`, unchanged: MacroQuest's "RobotoRegular" fonts for plugins and scripts (`src/ui/imgui_layer.cpp`), and a face in the UI, name plate and chat tab font lists |
| Poly Haven textures (polyhaven.com): Rock Wall 08, Stone Tiles 02, Roof Slates 02, Snow 02, Rock Face, Pine Bark | CC0-1.0 | `scenes/select/*.dds` (masonry, flags, slates, snow, rock, bark): the photos graded, resized and block compressed by `tools/gen_select_scene.py`. The folder's other files are made by the script alone |
| Alegreya Sans (github.com/google/fonts, commit ba5b6e5, `ofl/alegreyasans`), copyright 2013 The Alegreya Sans Project Authors | SIL Open Font License 1.1 (`web/fonts/AlegreyaSans-OFL.txt`) | `web/fonts/AlegreyaSans-*.ttf`, unchanged: faces to choose from in the browser build (docs/web.md) |
| Atkinson Hyperlegible (github.com/google/fonts, commit ba5b6e5, `ofl/atkinsonhyperlegible`), copyright 2020 Braille Institute of America, Inc. | SIL Open Font License 1.1 (`web/fonts/AtkinsonHyperlegible-OFL.txt`) | `web/fonts/AtkinsonHyperlegible-*.ttf`, unchanged: faces to choose from in the browser build (docs/web.md) |
| Crimson Text (github.com/google/fonts, commit ba5b6e5, `ofl/crimsontext`), copyright 2010 The Crimson Text Project Authors | SIL Open Font License 1.1 (`web/fonts/CrimsonText-OFL.txt`) | `web/fonts/CrimsonText-*.ttf`, unchanged: faces to choose from in the browser build (docs/web.md) |
| Fira Sans (github.com/google/fonts, commit ba5b6e5, `ofl/firasans`), copyright 2012-2015 The Mozilla Foundation and Telefonica S.A. | SIL Open Font License 1.1 (`web/fonts/FiraSans-OFL.txt`) | `web/fonts/FiraSans-*.ttf`, unchanged: faces to choose from in the browser build (docs/web.md) |
| IBM Plex Mono (github.com/google/fonts, commit ba5b6e5, `ofl/ibmplexmono`), copyright 2017 IBM Corp. | SIL Open Font License 1.1 (`web/fonts/IBMPlexMono-OFL.txt`) | `web/fonts/IBMPlexMono-*.ttf`, unchanged: faces to choose from in the browser build (docs/web.md) |
| Lato (github.com/google/fonts, commit ba5b6e5, `ofl/lato`), copyright 2010-2014 tyPoland Lukasz Dziedzic | SIL Open Font License 1.1 (`web/fonts/Lato-OFL.txt`) | `web/fonts/Lato-*.ttf`, unchanged: faces to choose from in the browser build (docs/web.md) |
| MedievalSharp (github.com/google/fonts, commit ba5b6e5, `ofl/medievalsharp`), copyright 2011 wmk69 | SIL Open Font License 1.1 (`web/fonts/MedievalSharp-OFL.txt`) | `web/fonts/MedievalSharp-*.ttf`, unchanged: faces to choose from in the browser build (docs/web.md) |
| PT Sans (github.com/google/fonts, commit ba5b6e5, `ofl/ptsans`), copyright 2010 ParaType Ltd. | SIL Open Font License 1.1 (`web/fonts/PTSans-OFL.txt`) | `web/fonts/PTSans-*.ttf`, unchanged: faces to choose from in the browser build (docs/web.md) |
| Liberation Sans and Liberation Serif 2.1.5 (github.com/liberationfonts/liberation-fonts), copyright 2010 Google Corporation, 2012 Red Hat, Inc. | SIL Open Font License 1.1 (`web/fonts/Liberation-OFL.txt`) | `web/fonts/LiberationSans-*.ttf` and `web/fonts/LiberationSerif-*.ttf`, unchanged: faces to choose from in the browser build (docs/web.md) |
| Font Awesome 4.7.0 (github.com/FortAwesome/Font-Awesome, tag v4.7.0, `fonts/fontawesome-webfont.ttf`), Font Awesome by Dave Gandy - http://fontawesome.io | SIL Open Font License 1.1 (`fonts/FontAwesome-OFL.txt`) | `fonts/fontawesome-webfont.ttf`, unchanged: icons merged into the UI's own face and the "RobotoRegular" fonts |
| Material Icons (Google's material-design-icons 3.0, `iconfont/MaterialIcons-Regular.ttf`, version 1.011, 128180 bytes, sha256 b7f4a3ab562048f28dd1fa691601bc43363a61d0f876d16d8316c52e4f32d696; the file MacroQuest embeds), copyright 2015 Google, Inc. | Apache-2.0 (`fonts/MaterialIcons-Apache-2.0.txt`) | `fonts/MaterialIcons-Regular.ttf`, unchanged and separately licensed data, not compiled in: read at run time and merged into the same fonts as Font Awesome, for MacroQuest scripts' `icons.MD_*` |
| TinySoundFont (github.com/schellingb/TinySoundFont, commit 853a0a1) | MIT | SoundFont synthesis of the XMI music (`src/audio/xmi_player.cpp`) with a General MIDI SoundFont |
| stb_image (github.com/nothings/stb, commit 2c980bb) | public domain / MIT | JPEG pictures on the pre-game and loading screens (`src/assets/jpeg_read.cpp`) |
| libogg 1.3.6 and libvorbis 1.3.7 (github.com/xiph/ogg, github.com/xiph/vorbis), copyright Xiph.org Foundation | BSD-3-Clause (`licenses/libogg.txt`, `licenses/libvorbis.txt` in the installed client) | Ogg Vorbis sounds, a newer client's (`src/audio/pcm.cpp`: an M2 creature's sounds from a CASC install); their decoding sources only |
| Lua 5.5.1 (`third_party/lua`; two changes, see note) | MIT | the Lua UI's scripting (`src/ui/lua`) and the MQ-style scripts (`src/mq`) |
| SQLite 3.54.1 (sqlite.org, the amalgamation `sqlite-amalgamation-3540100.zip`) | public domain | the MQ-style scripts' databases (`require('lsqlite3')`, `src/mq/lua_mq_sqlite.cpp`); reading a MacroQuest login.db (`src/core/mq_login_db.cpp`) |
| lsqlite3 0.9.6 (`third_party/lsqlite3`, from lua.sqlite.org, check-in fc2c936; changed, see note), copyright 2002-2016 Tiago Dionizio, Doug Currie | MIT | the MQ-style scripts' `require('lsqlite3')` |
| meshoptimizer (github.com/zeux/meshoptimizer, tag v1.3) | MIT ([license](licenses/meshoptimizer.txt)) | vertex cache and fetch ordering for zone geometry |
| Tracy (github.com/wolfpld/tracy, tag v0.15.1), copyright 2017-2026 Bartosz Taudul | BSD-3-Clause ([license](licenses/tracy.txt)) | the profiler of a developer's `-DHAILSTONE_TRACY=ON` build (`src/core/profile.cpp`); in no release |
| Recast Navigation (github.com/recastnavigation/recastnavigation, tag v1.6.0) | zlib | navigation meshes and path queries (`src/nav`) |
| cgltf (github.com/jkuhlmann/cgltf, v1.15) | MIT | binary glTF reading for replacement models (`src/assets/gltf_mesh.cpp`) |
| bzip2 (sourceware.org/bzip2, 1.0.8) | bzip2 licence (BSD-style) | bzip2-compressed MPQ sectors (`src/assets/mpq/mpq.cpp`), with the M2 models extension only (`cmake/extensions/m2.cmake`) |
| WoWDBDefs table definitions (github.com/wowdev/WoWDBDefs, commit 7f300e6: `definitions/<table>.dbd` for the tables read, and `manifest.json`), by the WoWDBDefs contributors | CC BY-SA 4.0 (`m2/db2/dbdef/LICENSE.md`) | `m2/db2/dbdef/`, unchanged and separately licensed data, not compiled in: read at run time for the columns of a CASC install's DB2 tables (`src/assets/dbc/db2_defs.cpp`), with the M2 models extension only |
| CascLib (github.com/ladislav-zezula/CascLib, commit 6b889ec), copyright 2014 Ladislav Zezula | MIT (`licenses/casclib.txt` in the installed client) | reading a local CASC install of the newer clients (`src/platform/casc_storage.cpp`), with the M2 models extension only (`cmake/extensions/m2.cmake`); local installs only |
| bcdec (github.com/iOrange/bcdec, commit 80859ed) | MIT or Unlicense | BC7 block decoding for texture packs on devices without BC formats (`src/assets/texture.cpp`) |
| AMD FidelityFX FSR 1 (`third_party/fsr1`: `ffx_a.h`, `ffx_fsr1.h` from github.com/GPUOpen-Effects/FidelityFX-FSR, commit a21ffb8) | MIT | the render scale's upscale and sharpening (`shaders/fsr_easu.frag`, `fsr_rcas.frag`) |
| SMAA (`third_party/smaa`: `SMAA.hlsl`, `AreaTex.h`, `SearchTex.h` from github.com/iryoku/smaa, commit 71c806a), copyright 2013 Jorge Jimenez, Jose I. Echevarria, Belen Masia, Fernando Navarro, Diego Gutierrez | MIT | the SMAA anti-aliasing option's three passes and their two precomputed textures (`shaders/smaa_*.frag`, `src/render/smaa.cpp`) |
| AMD FidelityFX SDK v1.1.4, the FSR 3.1 upscaler's GLSL (`third_party/fidelityfx`, github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK, commit c6efa6b; see note) | MIT | the FSR 3.1 upscaler (`display.upscaler = fsr3`) |
| AMD ADLX SDK headers (`third_party/adlx`: `ADLX.h` and the six headers it and `IPerformanceMonitoring.h` include, from github.com/GPUOpen-LibrariesAndSDKs/ADLX, commit 58f816d), copyright Advanced Micro Devices, Inc. | MIT | reading a Radeon card's board power, clock and load on Windows for `/debug_perf_gather` (`src/platform/gpu_power.cpp`); `amdadlx64.dll` comes with AMD's driver and is loaded at run time |
| CEF, the Chromium Embedded Framework (cef-builds.spotifycdn.com, 156.0.14+g4fa4ab5+chromium-156.0.8078.48, minimal binary builds) | BSD-3-Clause; Chromium's own components under their licences (see note) | the in-game browser's helper (`tools/hailstone-web`, docs/browser.md) |
| Monocypher (github.com/LoupVaillant/Monocypher, tag 4.0.2) | BSD-2-Clause or CC0-1.0 | Ed25519 signatures of the update manifest (`src/core/ed25519.cpp`, docs/updater.md); Argon2id for a MacroQuest login.db's master password (`src/core/mq_login_db.cpp`) |
| libcurl (the system's own: `libcurl.so.4`, `/usr/lib/libcurl.4.dylib`) | curl (MIT/X-style) | the updater's HTTPS on Linux and macOS (`src/platform/http_get.cpp`), loaded at run time (see note) |
| WinHTTP (part of Windows) | system library | the updater's HTTPS on Windows (`src/platform/http_get.cpp`) |
| bc7enc_rdo (github.com/richgel999/bc7enc_rdo, commit b943862: `bc7enc`, `rgbcx`) | MIT or public domain | BC7/BC5/BC4 encoding in `src/texpack` (`tools/texpack`, and Hailstone Texture Studio, which builds against this repository), not the client |

Notes on the table:

- **Lua**: the two changes are marked "Hailstone".
  - `lstrlib.c`: a pattern match calls the function a state's registry holds under `hailstone.match_check` every 65536
    steps, so a match is held to the time limit of the code that runs it.
  - `lparser.c` (`forbody`): the name a `for` loop declares is a local of its own, copied from the hidden control
    variable at the start of each iteration, as in Lua 5.4 and LuaJIT. Lua 5.5 made it read-only; MacroQuest's scripts
    assign to it. An assignment never changes the iteration.
- **lsqlite3**: changed for the scripts' sandbox; the top of `lsqlite3.c` lists the changes, each marked "Hailstone:"
  where it is made (`sqlite3.open` through the host, `exec`'s callback in a protected call of its own, the functions
  that call Lua from inside SQLite removed). `lsqlite3_host.h` is Hailstone's.
- **LuaFileSystem**: `require('lfs')` (`src/mq/lua_mq_lfs.cpp`) is written for Hailstone over `std::filesystem`,
  following LuaFileSystem 1.8's documented API (MIT, keplerproject.github.io/luafilesystem); none of its code is used.
- **FidelityFX SDK**: the copied files are the `gpu/` headers and the Vulkan backend's `*_pass.glsl`. Two storage
  formats were changed; see its README. `src/render/fsr3_upscaler.cpp` ports the SDK's `ffx_fsr3upscaler.cpp` host
  logic (MIT).
- **CEF**: Chromium's components are listed in the shipped `browser/CREDITS.html`. The helper is a program of its own:
  the client never links it. `browser/CEF-LICENSE.txt` and `browser/CREDITS.html` are installed beside it.
- **libcurl**: not shipped. Only its API's names and constant values (from `curl/curl.h`) are in the source.

`tools/texpack/upscale.py` runs outside the build on the player's machine. It uses PyTorch (BSD-3-Clause) and spandrel (MIT)
from PyPI, and the PBRify models (github.com/Kim2091/PBRify_Remix, CC0-1.0), which the player downloads. None of
these is shipped, and neither are the packs they build.

## Build tools

- [SPIRV-Cross](https://github.com/KhronosGroup/SPIRV-Cross) (MIT or Apache-2.0) translates shaders to HLSL for
  Direct3D 12 (`cmake/D3D12Shaders.cmake`) and to Metal Shading Language for Metal (`cmake/MetalShaders.cmake`).
  Only the separate build tools use it. The client and its renderer modules ship without the compiler.

## Project art

| File | Made by | Use |
|---|---|---|
| `icons/hailstone.png`, `icons/hailstone-crest.png` | gennro, with Google Gemini (cut out and resized for the icon) | the window and taskbar icon |
| `pictures/hailstone.jpg` | gennro, with Google Gemini | the default picture behind the pre-game and loading screens |
| `ui/modern/assets/*.png` (the seventeen named in `ui/modern/lib/dollart.lua`) | Hailstone project art, generated with MiniMax's H3 image model; the class banners cut out with its background-removal tool | the Inventory window's paper doll: the plate behind the worn slots and the sixteen class banners |

All are the project's own, made for Hailstone, and ship under the repository's licence. None is taken from the
original game.

## Beacon pings

The client adapts the ping wheel, marker art, controls, message format and tests from
[Beacon 0.2.3](https://github.com/fryguy503/hailstone-beacon/tree/4cd6772) under the MIT License.

Copyright (c) 2026 Fryguy

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.

## References

- [Intel TSNC](https://github.com/intel/tsnc/tree/36d994ae983f498a7c32dc63e65a80ea7866103b) (MIT).
  The test-only Vulkan texture probe follows the layout in `docs/programming_guide/file_format.md` and
  the sampling conventions in `tools/tsnc_decoder/tsnc_decode.hlsl` and `tsnc_decoder.cpp`. The comparison
  used Intel's `tsnc_block.ispc` and `tsnc_decompress.ispc` as an external CPU reference. No Intel code
  or test data is bundled.

- Fellowship transport (`src/net/fellowship_packets.*`, `game_connection_fellowship.cpp`) uses EQEmu PR #5134 "TOB: Fellowships" (github.com/EQEmu/Server, open and unmerged, GPL-3.0). Its `common/fellowship.h`, `zone/fellowship.cpp` and RoF2 profile encoder are protocol references only; no server code is copied.
  - Stock EQEmu does not send RoF2 fellowship packets.
  - Native request fields and UI behavior were independently checked against the original client.
  - The 64-member array format and the 1080-byte invitation are documented extensions beyond RoF2.
- **hailstone-qol** (github.com/allhopeislost/hailstone-qol, MIT, © allhopeislost), a Lua add-on for this client: the ideas of the Options window's QoL tab (docs/dev-ui.md "QoL tab") and of its rules, such as no level or class tag for merchants, bankers and trainers. The client's code is its own; no add-on code is copied.
- **kettle-framegen** (the Hailstone author's own Vulkan frame generation layer, BSD-3-Clause). Frame generation follows it for the pacing and for what to show where two frames disagree: a place being covered from the last frame, one uncovered from this one, the other frame off the screen (`docs/graphics.md` "Frame generation"). No code is copied; Hailstone's passes take the engine's motion and depth instead of its motion search.
- **OpenEQ** (github.com/daeken/OpenEQ, © daeken), declared `MIT OR Apache-2.0` in its `Cargo.toml`. Its research docs are used as a spec for asset formats, rendering, the sky and audio. Any code here written after studying its implementation must say so in a comment and be listed below.
- **EQEmu** (github.com/EQEmu/Server, GPL-3.0). No EQEmu code is copied.
  - Its RoF2 packet structs and opcodes are used as a protocol reference.
  - Its session layer (`common/net/reliable_stream_connection.cpp`, `crc32.cpp`) and login server (`loginserver/client.cpp`, `login_types.h`, `world_server.cpp`, `login_opcodes_sod.conf`) are the spec for `src/net/session*.cpp` and `src/net/login.cpp` (`docs/protocol/`).
  - EQEmu zone-utilities (GPL-2.0) and the server's `zone/map.cpp` were read only for the WLD placement rotation order and signs (`docs/formats/wld.md`).
- **Housing and marketplace research headers** (`Housing.h`, `HousingNpc.h`, `Market.h` of NMS-Release-Extras, MacroQuest-derived, GPL-2.0): the real estate opcodes and layouts, used as a spec and checked against the original client (`docs/protocol/rof2-packets.md` "Real estate"). No code is copied.
- **TSC community release research** (The Second Calling's `research/client-research/findings/RoF2/`, CC0): its plain-text notes on the RoF2 client were used as leads for real estate, marketplace, achievements, fellowships, adventures, hot buttons and buff windows. Every fact taken was checked again in the original client before use, and several of its notes were found wrong and not used. No code is copied.
- **The MPQ format** (`src/assets/mpq/`, `docs/formats/mpq.md`): "The MoPaQ Archive Format" by Justin Olbrantz and Jean-Francois Roy, and StormLib's documentation and headers (github.com/ladislav-zezula/StormLib, MIT), used as a spec. No code is copied. The archive search order was checked against a reconstruction of the 3.3.5-era client that reads MPQ archives, as reference only (the functions and addresses the comments name); none of its code is copied.
- **The M2 and skin formats** (`src/assets/m2/`, `docs/formats/m2.md`): the community's documentation of M2 version 264 and its skin files (the wowdev wiki's M2 and M2/.skin pages), used as a spec and checked against real files. How animation tracks are sampled, bones posed, and particle emitters and ribbons laid out and run was checked against a reconstruction of the 3.3.5a client, as reference only (the functions and addresses the comments name). No code is copied.
- **The DBC format** (`src/assets/dbc/`, `docs/formats/dbc.md`): the community's documentation of the WDBC tables (the wowdev wiki's DBC page, wowdev.wiki/DBC), used as a spec and checked against real files. No code is copied.
- **The BLP format** (`src/assets/blp/`, `docs/formats/blp.md`): the community's documentation of BLP2 (the wowdev wiki's BLP page, wowdev.wiki/BLP), used as a spec and checked against real files. No code is copied.
- **The VP8 format** (`src/core/vp8_encode.cpp`, the viewer's spell videos): RFC 6386, "VP8 Data Format and Decoding Guide" (Bankoski et al., 2011), used as the spec. `src/core/vp8_tables.inc` holds its constant tables (the token, quantizer, mode and motion-vector probabilities and lookups), extracted by `tools/gen_vp8_tables.py` from the RFC's text; the boolean encoder follows its section 7.3 and the inverse transforms are its sections 14.3 and 14.4, as a decoder must match them. Those parts come from the RFC's reference decoder code, under this licence:

  > Copyright (c) 2010, 2011, Google Inc. All rights reserved.
  >
  > Redistribution and use in source and binary forms, with or without modification, are permitted provided that the following conditions are met:
  >
  > - Redistributions of source code must retain the above copyright notice, this list of conditions and the following disclaimer.
  > - Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the following disclaimer in the documentation and/or other materials provided with the distribution.
  > - Neither the name of Google nor the names of its contributors may be used to endorse or promote products derived from this software without specific prior written permission.
  >
  > THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

  The WebM container (`src/core/webm_write.cpp`) follows the Matroska and WebM specifications' element IDs, used as a spec. No code is copied.
- **libeq** (github.com/cjab/libeq, MIT) and **LanternExtractor** (github.com/LanternEQ/LanternExtractor, MIT): WLD fragment layouts and the render-method table, used as a spec (`docs/formats/wld.md`). No code is copied.
- **LanternExtractor** data: `tools/data/lantern_animationsources.txt` is an unchanged copy of `LanternExtractor/ClientData/animationsources.txt` (MIT, © 2024 LanternEQ), the table of which character models borrow animations; `tools/gen_race_models.py` turns it into `src/game/race_models.inc`.
- **Placed-object animation**: the playback rules of `src/assets/object_animation.cpp` (key times, the closing key, the shared period, the blend and the shared controller) follow OpenEQ's `docs/WLD_OBJECT_ANIMATION.md` (in its repository), used as a spec, with the interval rules checked again in RoF2's EQGraphicsDX9.dll; no OpenEQ animation code was studied or ported. See `docs/formats/wld.md`.
- **Volumetric clouds** (`shaders/clouds.comp`, `cloud_noise.comp`): techniques from published papers, used as a spec:
  - Schneider's cloud shape and noise (SIGGRAPH 2015, Horizon Zero Dawn);
  - Hillaire's energy-conserving integration (SIGGRAPH 2016, Frostbite);
  - Wrenninge et al.'s multiple-scattering octaves (2013);
  - Jarzynski and Olano's pcg3d hash (JCGT 2020);
  - Jimenez's interleaved gradient noise (2014).

  MMqd's godot-nishita-sky-with-volumetric-clouds
  (github.com/MMqd/godot-nishita-sky-with-volumetric-clouds, MIT) was read as an example of the same model. No code
  from it is ported, and nothing from its noise textures or its Shadertoy-derived hash is used.
- **Sky**: the sky draw state (no fog, no culling, no depth write) follows OpenEQ's `docs/SKY_DOME_DRAW_STATE.md` (in its repository), used as a spec only; no OpenEQ sky code is ported. See `docs/formats/sky.md`.
- **OpenEQ audio notes** (in OpenEQ's repository: `docs/AUDIO_PLAN.md`, `AUDIO_RUNTIME.md`, `CLASSIC_AMBIENT_LEVELS.md`, `CLASSIC_AMBIENT_COOLDOWNS.md`, `CLASSIC_AMBIENT_CLOCK_LIFECYCLE.md`, `XMI_NATIVE_SELECTION.md`): read as a second source for the EFF/EMT layouts, the classic emitter levels and cooldowns and the Miles XMI sequencer (note slots, loop controllers). The audio code was written independently (`docs/formats/audio.md`); no OpenEQ audio code was studied or ported.


### Code derived from OpenEQ

The `crates/...` and `docs/...` paths in this section are files in OpenEQ's repository (github.com/daeken/OpenEQ), not
this one.

- `src/assets/character.cpp`: the classic character clip assembly (clip codes found by bone-track name, donor clips used only when a model has no track of its own for a clip, rest-pose fallback per bone, 100 ms default frame time), rigid one-bone-per-vertex skinning and the bottom-up character BMP rows were written after studying `crates/openeq-assets/src/character.rs` and `docs/CHARACTER_RENDERING.md`.
- `src/assets/wld.cpp`, `src/assets/wld_zone.cpp`: the WLD fragment parser and the skeletal rest-pose assembly were written after studying `crates/openeq-assets/src/wld.rs` and `docs/WLD_*.md` (bounded fragment readers, the 0x30 texture-reference position, positional material slots, the unsigned packed track scale, rest-pose composition).
- `src/assets/regions.cpp`, `src/assets/wld.cpp` (0x21/0x29): the BSP region fragment layouts (0-based 0x29 indices vs 1-based BSP leaves, the tag in the payload or the name) and the walk were written after studying `crates/openeq-assets/src/{bsp_regions.rs,zone_lines.rs,liquid_regions.rs}` and `docs/ZONE_TRAVEL_PROTOCOL.md`.
- `src/net/login.cpp`, `src/net/session.cpp`: the login packet order and sequence numbers (play request sequence 5, an 80-byte encrypted login reply with the key at offset 12) follow `crates/openeq-net/src/login.rs`. Adopting a SessionResponse that arrives from another port follows `stream.rs`. The session layer itself was written from EQEmu's server code.
- `src/net/world_packets.cpp`, `src/net/zone_packets.cpp`: written from EQEmu's `rof2.cpp`/`rof2_structs.h`. `crates/openeq-net/src/world.rs` and `zone.rs` were studied to cross-check the 464-byte login record, the 274-byte character-select tail and the `OP_ClientUpdate` field offsets.
- `src/assets/eqg.cpp`, `src/assets/eqg_zone.cpp`, `src/assets/regions.cpp` (`from_boxes`) were written after studying `crates/openeq-assets/src/{zone.rs,terrain.rs,terrain/bake.rs,terrain/regions.rs,loader.rs,loader/eqg_collision.rs,loader/ter_uv.rs}` and `docs/{EQGZ_NATIVE_REGIONS,EQG_TER_UV_PACKING,EQG_MATERIAL_SURVEY,HEIGHTMAP_FORMAT}.md`. See `docs/formats/eqg.md`. They cover:
  - the EQG parsers: TER/MOD/ZON v1–2, the EQTZP heightmap DAT/ECO/TOG/water readers;
  - the zone assembly: terrain drawn untransformed, the first-same-name material rule, triangle flag bit 0 as passable and material -1 as invisible but solid, the light position swap, the SHORT2 terrain UV rule, the quad-diagonal flag, terrain-relative object Z, the tile texture bake by ecosystem layer and mask, the region box matrix.
- `src/net/item_packets.cpp`: written from EQEmu's `rof2.cpp` `SerializeItem` and `rof2_structs.h`. `crates/openeq-net/src/inventory.rs` was studied to cross-check the item block sizes (77-byte header, 255/74/76-byte bodies, 30-byte spell blocks, 171-byte tail) and the bag-content index rule.
- The drag-item icon grid in `src/ui/item_windows.cpp` (icon 500 = first cell of dragitem1.dds, vertical grid) agrees with `crates/openeq/src/gameplay_ui.rs` and `crates/openeq-ui/src/document.rs`.
- `src/assets/character_dress.cpp`, `src/assets/eqg_character.cpp`: character appearance and EQG character models were written after studying `crates/openeq-assets/src/character/{appearance.rs,luclin.rs,modern.rs,equipment.rs}` and `docs/CHARACTER_RENDERING.md`. They cover:
  - the classic texture naming: variant digits, the face as the head piece's tens digit, robes 10–16 → `<code>01` body mesh and CLK04–CLK10, helm meshes `<code>HE<nn>`;
  - item models on R_POINT/L_POINT/SHIELD_POINT (shield chosen by texture name);
  - the Luclin layered materials (`<code><part><selector><piece>_MDF`, layer compositing with clothing-only tint) and modular parts (part numbers, anchors and bone remapping);
  - the EQGS/EQGM/EQGA layouts: conjugated quaternions, four bone weights, inverse bind matrices;
  - the EQG body/head piece choice.
- `src/game/combat.cpp` `animation_code()`: the OP_Animation action → clip code table is ported from `crates/openeq-render/src/actors.rs` (`animation_code`).
- The respawn-window layout in `src/net/zone_packets.cpp` (including EQEmu's zero padding) follows OpenEQ's `docs/DEATH_RECOVERY_PLAN.md`, checked against the server's `SendRespawnBinds`.
- Held-P02 sitting in `src/render/actor_renderer.cpp` follows `docs/CHARACTER_RENDERING.md`.
- `src/net/game_connection_commerce.cpp`, `src/net/merchant_packets.cpp`, `src/net/trade_packets.cpp`: written from EQEmu's `rof2_structs.h`/`client_packet.cpp`. OpenEQ's `docs/COMMERCE_PROTOCOL.md`, `docs/TRADE_PROTOCOL.md` and `docs/QUEST_HANDIN_PLAN.md` were read to cross-check the packet sizes, the buy flow without OP_MoneyUpdate, the trade-view slot numbering and the cursor queue. No OpenEQ code was studied or ported.

### Code copied from MacroQuest

MacroQuest (github.com/macroquest/macroquest), Copyright (C) 2002-present MacroQuest Authors, GNU General Public
License version 2. The `src/eqlib/...`, `src/main/...` and `include/mq/...` paths in this and the next section are
files in MacroQuest's repository.

- `src/game/spa_ids.h`: the `eEQSPA` spell effect ids (0..526) and the `eEQSPELLCAT` spell categories (1..176) are
  copied from `src/eqlib/include/eqlib/game/Spells.h` (without its deprecated and alias names), and `SPA_NAMES` 0..520
  from `src/eqlib/include/eqdata/spelleffects.h`. The ids 527 and 528 and the names 521..528 were added in Hailstone.
- `src/game/world_state.h`: the race ids (`Race`) and the player race constants (`EQR_*`), the con colour, stand
  state and spawn kind macros, the body type names (`szBodyType`), `eSpawnType`, `CharacterProperty`, `PlayerClass`,
  and `Spawn::IsNamed`, `GetSpawnType`, `GetTypeDesc` and `GetRaceIDName` follow MacroQuest's eqlib constants and
  `src/main/MQ2Utilities.cpp` almost line for line. `IsNamed` was changed in Hailstone and mixes MacroQuest's older
  and newer tests.
- `src/game/mq_colors.h`, `mq_colors.cpp`: the chat colour codes (`\a` and a letter, its dark shade, `\a#rrggbb`,
  `\ax`), their colours and when a colour opens follow `MQToSTML` in `src/main/MQ2Utilities.cpp`. Hailstone gives the
  pieces to its own STML; an `\ax` with nothing open does nothing there, and colours left open are closed.
- `src/game/dbstr_types.h`: the dbstr_us.txt string types (`eDatabaseStringType`) are copied from
  `src/eqlib/include/eqlib/game/EQClasses.h`.
- `src/game/spell_effect_text.cpp`: a spell effect slot's text is ported from `src/main/MQ2Spells.cpp`:
  `ParseSpellEffect`, `CalcValue`, `CalcMinSpellLevel`, `CalcMaxSpellLevel`, `CalcValueRange`, `CalcExtendedRange`,
  `GetSpellRestrictions`, `GetClassesFromMask`, the `Format*` helpers and the compass words of `szHeadingNormal`
  (`src/main/MQ2Globals.cpp`), and the target and resist type names of `${Spell.TargetType}` and `${Spell.ResistType}`
  (`src/main/datatypes/MQ2SpellType.cpp`). Names MacroQuest reads from the live client's memory come from the client's own data
  instead (game/spell_effect_text.h).

- `src/mq/buff_search.h`, `buff_search.cpp`: the buff search FindBuff takes is ported from `src/main/MQ2Spells.cpp`
  (`InternalBuffEvaluate` and its terms, `HasSPA`, `GetPlayerClass` with `ClassInfo`'s names, `IsSpellUsableForClass`),
  `src/main/MQ2SpellSearch.h`, `include/mq/base/SimpleLexer.h` and `include/mq/base/String.h` (`tokenize_args`).
  `src/mq/spell_search_names.inc`, generated by `tools/gen_spell_search_names.py` from `src/game/spa_ids.h`, holds the
  names of MQ's `s_spaLookup` and `s_spellCatLookup`. The Lua TLO (`src/mq/tlo_game.cpp`) follows
  `src/plugins/lua/MQ2Lua.cpp`'s `MQ2LuaType` and `MQ2LuaInfoType`; the spell members `Rank`, `BaseName`, `RankName`,
  `Trigger`, `Stacks` and `StacksPet` follow `src/main/datatypes/MQ2SpellType.cpp` and `GetSpellRankByName`,
  `TruncateSpellRankName`, `GetTriggerSPA` and `GetHighestLearnedSpellByGroupID` there; the buff shortcuts
  (`Tashed`, `Aego`, ...) follow `MQ2TargetType.cpp` and `MQ2CharacterType.cpp`.
- `src/net/actor_bus.h`, `actor_bus.cpp`, `src/mq/lua_mq_actors.cpp`: the actors (docs/plugins.md "Actors") are
  ported from `src/routing/` (`ServerPostOffice::IsRecipient`, `PostOffice`'s call and reply bookkeeping,
  `ClientPostOffice::OnIncomingMessage`'s mailbox checks), `src/main/MQActorAPI.cpp` (`SendToActor`'s mailbox names)
  and `src/plugins/lua/LuaActor.cpp` (the Lua API, `ParseHeader`, `Sender`). `src/mq/actor_value.cpp` follows
  `SerializeProto` and `DeserializeProto` there for what a value carries. Hailstone has no launcher: the clients reach
  each other peer to peer (`src/net/actor_mesh.cpp`), and the wire formats are Hailstone's own, not MQ's protobuf.
- `src/mq/mq_icons.inc`: MacroQuest's icon names and characters, generated by `tools/gen_mq_icons.py` from
  `src/plugins/lua/lua/mq/Icons.lua` (the table `require('mq/icons')` gives).

### MacroQuest used as a specification

- `src/mq/lua_mq_links.cpp`: `mq.ExtractLinks`, `mq.ParseItemLink`, `mq.LinkTypes` and `mq.StripTextLinks` follow
  MacroQuest's `src/plugins/lua/bindings/lua_EQBindings.cpp` and eqlib's `ExtractLink`, `ExtractLinks` and
  `ParseItemLink` (`src/game/ItemLinks.cpp`, the emulator build): where each tag code's text starts, the at most 11
  links, the fields an item link gives. `bit32` and the MQ ImGui calls in `src/mq/lua_mq.cpp`'s prelude follow
  `lua_Bit32.cpp`, `lua_ImGuiCore.cpp` and `lua_ImGuiWidgets.cpp` for their names, arguments and results. The code was
  written for Hailstone; none is copied.

- `src/mq/spawn_search.cpp`: the spawn search words and matching rules follow MacroQuest's `ParseSearchSpawn`,
  `ParseSearchSpawnArgs`, `SpawnMatchesSearch`, `IsNamed`, `IsInGroup`, `IsInRaid`, `IsPCNear`, `CleanupName` and
  `NthNearestSpawn` (`src/main/MQ2Utilities.cpp`) and its light names (`szLights`). The code was written for
  Hailstone; none is copied.
- `src/mq/map_filter.cpp`: the `/mapfilter` option names, defaults, colours, dependencies, radius and marker rules
  follow MacroQuest's `src/plugins/map/MQ2Map.cpp`, `MQ2MapCommands.cpp`, `MQ2MapAPI.cpp` and `MapObject.cpp`. The
  emulator branch at `f4b77136` has the same option set and rendering; its colour command modifies a copy and only
  takes effect after reload. That bug is deliberately not reproduced. The implementation was written for Hailstone;
  none is copied.
- `src/mq/calc.cpp` (Calculate, FastCalculate, EvaluateRPN, GetArg, GetIntFromString in `MQ2Utilities.cpp` and
  `include/mq/base/String.h`), and the `Math`, `If` and `Range` TLOs and the int, float and string members in
  `src/mq/tlo.cpp` and `src/mq/tlo_game.cpp` (`MQ2MathType.cpp`, `MQ2Data.cpp`, `MQ2BasicTypes.cpp`): written for
  Hailstone from MQ's behaviour; none is copied.
- MacroQuest plugins' commands and TLOs that scripts such as E3 use, written for Hailstone from their behaviour, none
  copied: MQ2AdvPath (github.com/RedGuides/MQ2AdvPath; `/afollow` and `${AdvPath}`, `src/app/navigator.cpp` and
  `src/mq/nav_commands.cpp`), MQ2MoveUtils (`/stick`, `/moveto`, `${Stick}`, `${MoveTo}`) and MQ2Exchange
  (`/exchange`, `/unequip`, `src/game/exchange.h`).
