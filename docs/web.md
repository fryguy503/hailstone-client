# Browser build

This is an experiment. It logs in and plays in Chromium on Linux, against a stock EQEmu server. Firefox 162 has been
tried with the zone viewer alone, Safari not at all, and no browser on Windows or macOS. Tested with Emscripten 7.0.5. The whole client compiles to 32-bit WebAssembly with at most 4 GB of memory.

Not there: the in-game browser window, headless boxes, updates (the site serves the version it has), and saved
passwords (there is no system keyring).

## What works

- Login, world and character select, entering the world, zoning, chat, the keyboard and the mouse (turning the camera
  with the right button, the wheel), through [the gateway](#the-gateway).
- Sound. A browser plays none until the player has clicked or pressed a key on the page.
- The zone viewer, classic and modern lighting, with its test characters (`--crowd`) and keyboard movement. It
  renders through WebGL 2 on an `OffscreenCanvas` in a worker thread. 142 characters in view of North Qeynos ran at
  116 fps in a 5120x1440 window (RX 7900 GRE). A headless browser reads every frame back and showed 36 there.
- Fonts. A page cannot see the system's, so `web/fonts/` brings ten families for the font lists of Options, the name
  plates and the chat tabs, beside Roboto. They are packed as `/hailstone/fonts/more`, in this build only. Another
  family is its unchanged static Regular and Bold `.ttf` there with its licence, and a row in THIRD_PARTY.md. The
  default stays ImGui's built-in font.
- The program uses WebAssembly's SIMD instructions, so a browser without them cannot load it.
- Game files are read in slices on demand from the folder the player picks. They are never uploaded or written
  back.
- The page remembers the folder in Chromium: the next visit takes a click on "Play with ...", and the browser may ask
  again whether the page may read it. Other browsers get the older folder question each time.
- Full screen, by the tick on the start page or the client's display setting. The page then asks for every key, so
  Ctrl+W and Esc are the game's; hold Esc to leave. Outside it the browser keeps Ctrl+W, and the page asks before it
  is closed while the client runs.
- Copy, and paste with Ctrl+V. A script or a menu that pastes gets the last text pasted with Ctrl+V or copied here:
  a page may not read the clipboard by itself.
- Gamepads the browser gives its standard layout. It shows one only after a button was pressed. Checked with a made-up
  one in `drive.mjs`, not a real one.
- With another tab in front the client keeps running and stays in the world, but draws nothing the page would show.
- Settings and logs go to the browser's private storage (OPFS) mounted at `/data`. In a private window the browser
  gives no OPFS, so the folder is in memory and gone with the page. One tab at a time runs the client, since the
  storage takes one writer.

## Building

Activate the Emscripten SDK first (`emsdk activate`). Then configure, build, serve, and open:

```sh
emcmake cmake -S . -B build-web -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DHAILSTONE_BUILD_TESTS=OFF \
  -DHAILSTONE_BROWSER=OFF \
  -DHAILSTONE_ACTORS_ZMQ=OFF \
  -DSDL_SHARED=OFF \
  -DSDL_STATIC=ON

cmake --build build-web --target hailstone
python3 web/serve.py build-web/web
# open http://127.0.0.1:8767/ for the login screen
```

The build produces `hailstone-client.mjs` and copies the page files into `build-web/web`. The CMake step checks
that Emscripten has `system/lib/wasmfs/backend.h`; without it the configure fails.

## Plugins

The client loads compiled plugins as WebAssembly side modules: `plugins/<name>/<name>.wasm` in its data folder, which
is the browser's private storage. Consent, capabilities and server rules are the desktop's (docs/plugins.md). A player
gets them from **Add-ons** on the login screen ([Downloads](#downloads)). The page has no upload; `drive.mjs --plugin`
puts a folder there for tests.

The build makes the example and any plugin cloned into `plugins/` (`ninja -C build-web MQ2Example nms`). By hand:

```sh
em++ -std=c++20 -O2 -fPIC -fvisibility=hidden -pthread -fwasm-exceptions -msimd128 -Isdk \
  -sSIDE_MODULE=1 my_plugin.cpp -o my_plugin.wasm
```

A plugin in a repository of its own needs only the client's toolchain file, with Emscripten's `emsdk_env.sh` read:

```sh
cmake -S . -B build-web -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE=../hailstone-client/cmake/toolchains/web-plugin.cmake
```

It sets the flags below, names the library `<name>.wasm` and stops when the SDK is not the client's version
(`cmake/Emscripten.version`). `tools/make_addon.py --platform web-wasm32=<folder>` packs the result beside the other
platforms' (docs/addons.md). In a server's files a plugin for the browser goes in `plugins/web-wasm32/`.

- **The same Emscripten.** A plugin has no C or C++ library of its own; it uses the client's. `HAILSTONE_PLUGIN` exports
  the version it was built with, and the client refuses any version but its own.
- **`-pthread` and `-fwasm-exceptions`** are the client's too. Without the first the plugin does not load.
- **`-fvisibility=hidden`.** Emscripten has one table for the exported data of all loaded modules, and the first
  definition of a name stays in it, even after its plugin is unloaded. Two plugins that export a variable of the same
  name would share one. The SDK hides `host` itself.
- **Unloading** frees nothing: the browser keeps the module, and the same file loaded again keeps the values its
  variables had. Set them in `InitializePlugin`. A changed file is a new module.
- A crash in a plugin (a bad address, a call through a wrong function type) ends the client, as on the desktop.
- .NET (HSMono) and upscalers do not work here.

How it is built: the client links with `-sMAIN_MODULE=1`, which keeps all of the C and C++ libraries in for plugins not
known at the build. Emscripten calls this experimental together with threads. `src/platform/web/plugin_loading.js`
replaces two of its functions; read it before moving to another Emscripten. Then change `cmake/Emscripten.version`,
release the plugins again (a client of the new version refuses the old packages) and run:

```sh
web/tests/plugins.sh build-web --gpu --game <game folder> --arg --host --arg <test server> ...
```

It loads two good plugins and three bad ones (an undefined symbol, no threads, another Emscripten) and checks what
the client says of each.

## The launcher

For players: a small program (`web/launcher`, Go) in a folder like the desktop client's (docs/layout.md). It serves the
page to a browser on the same computer, does [the gateway](#the-gateway)'s work and keeps the player's files on the
disk. It needs no installation, Python or web server.

```sh
tools/package_web.py                  # dist-web/: linux-x64, linux-arm64, windows-x64, macos (both processors)
```

It needs the browser build in `build-web` and Go 1.25 or newer, and makes every system's package on one computer.

- **Start.** It listens on `127.0.0.1` port 8768 (or a free one) and opens a window of Chrome, Edge, Brave, Chromium or
  Vivaldi without tabs (`--app`), or else the default browser. `browser=` in `launcher.ini` chooses: `auto`,
  `default` or a program's path. Started again, it opens the page again; one launcher runs for a folder.
- **End.** A minute after its last page has closed, or ten minutes after a start no page came to.
- **The game folder** is chosen in the system's folder dialog or typed. `launcher.ini` keeps it (`game_dir=`), so the browser asks
  nothing. The folder must have `eqgame.exe` or `.s3d` files, and is only read.
- **The Hailstone folder** is the launcher's own, at `/data` for the client: `hailstone.ini`, `servers/`, `logs/` and the rest are plain
  files. The interface, icons, flora and fonts are read from it too, not from the page's data package, so a UI
  pack can be edited there while the client runs. A file another program changed shows after a second.
- **On macOS** it is `Hailstone.app`, with the page's files inside. The folder that holds the app is the Hailstone folder when the
  package's `ui/` is there and it can be written; else `~/Library/Application Support/Hailstone`. macOS runs a
  downloaded app from a hidden copy until its quarantine is cleared (`xattr`, the package's README.txt). The app is
  not signed with a Developer ID.
- **Options:** `--data`, `--program`, `--port`, `--no-browser` (prints the address), `--verbose` (every request).
  `HAILSTONE_DATA_DIR` works as for the desktop client.

What was run: the Linux package with Chromium, to the world of a stock server; its page in Firefox, the zone viewer; the
Windows program under Wine with Chromium on Linux, to the world. The macOS app has only been built.

### Updates

The launcher looks for a newer release at its start, and the start page says what it found. **Update now** installs it;
nothing is downloaded before that. The desktop client's updater (docs/updater.md) stays off in the browser build: its login
screen refers to the start page. Code: `web/launcher/manifest.go` (the manifest), `update.go` (check, download), `install.go`.

- **The feed** is the desktop client's: the same signed `hailstone-update.txt`, the same release key (compiled in from
  `update-key.pub`), with packages of its own (`web-linux-x64`, `web-linux-arm64`, `web-windows-x64`, `web-macos`). Desktop
  clients skip those. A manifest without one for this system is shown with its release notes only. A feed that went back is
  reported, as there.
- **Before anything changes** the download's size and SHA-256 are checked, it is unpacked into `launcher.update/`, its files are
  compared with its own list (`program/files.txt`), and the new program is run once with `--version`. One that does not
  start here, or is another version, goes no further.
- **The install** writes its whole plan to `launcher.update/journal.json`, moves each old file into `launcher.update/previous/`
  and the new one into its place, the program itself last. A file only the old version had goes. Files that are not in
  either version's list are never touched; a changed file of the package (an edited UI pack) is replaced. When a move
  fails, all is put back. An install that was cut off is put back at the next start.
- **The restart.** The old launcher starts the new one, which takes the same port and lets the page in with the cookie it has; the page
  loads again by itself. When another program took the port in between, the new one takes a free one and opens a new page.
  The old one waits for its answer, at the address in `launcher.run`. If it ends or says nothing for 30 seconds, the old version is
  put back and started, and the page says why. A new launcher that works with a page that does not is not noticed: the
  page's update button is there before the client starts, for the release that repairs it.
- **Two moments stay open.** On Windows a power cut between moving the old program away and the new one in leaves
  none: move `launcher.update/previous/Hailstone.exe` back by hand, and the next start undoes the rest (docs/updater.md has the
  same limit). And while the port changes hands, for some milliseconds, another user of the same computer could take it and
  show the waiting page something else.
- **Not while playing:** with another page open the update is refused.
- **On macOS** `launcher.update/` is inside the app. An app outside its Hailstone folder updates itself alone.
- `launcher.ini`: `update_check=0` looks for nothing; `update_feed=` names another manifest, for trying a release.

What was run: 0.7.8 to a made-up 0.7.9 from a local feed and with a test key, the Linux package and the Windows one under
Wine, each through its page in Chromium and on into the client; and the real feed's signature. Not run: macOS, Windows itself.

**Who may use it.** The launcher can write files, so it answers its own page alone:

- The browser gets in with a key that works once, and has a cookie from then on (`HttpOnly`, `SameSite=Strict`). Other
  users and programs of the computer, which can reach the port too, have neither.
- Requests for files carry the header `X-Hailstone-Fetch: 1`, WebSockets their `Origin`, and all the exact host name:
  no other site, on this computer or by a name pointed at it, can ask.
- `/data` reaches the Hailstone folder alone, also through links (Go's `os.Root`). In it the page cannot change the
  launcher, `program/`, `launcher.update/` or `launcher.ini`, nor make a program at its top.
- `/game` reads the chosen folder and has no way to write. Links in it are followed.

**The file layer** (`src/platform/web/launcher_folder.cpp`) is a wasmfs backend. Each file call is one request
(`POST /data?op=stat|list|read|write|create|resize|sync|mkdir|remove|rename`), waited for on the calling worker. It takes
about half a millisecond. The answer is always `200`, with an error's name in `X-Hailstone-Error`. The start loads the
shared UI scripts over a thousand times each, so a small file's bytes stay in memory until it changes, and what is
known of a file is good for a second. The launcher keeps no file open.

The gateway is written twice, here and in `web/serve.py`, which stays for development and for a page on a server of its
own. Change both, and both tests (`go test` in `web/launcher`, `tests/test_web_gateway.py`).

## The page's address

`?zone=<name>` (letters, digits and underscores) opens the zone viewer in that zone. Without it the page starts at the
login screen. No other option is taken from the address: a link could otherwise name another login server.

## The gateway

A browser has no UDP, and an EQEmu server speaks nothing else. `web/serve.py` serves the page and relays: the page
opens a WebSocket to `/udp` for each `platform::UdpSocket` (`src/platform/web/web_udp.cpp`), and the gateway opens the
real UDP socket. The server sees the gateway's address as the player's. The game's packets go through unchanged, so the
server needs nothing for it.

One binary message is one datagram or one name lookup, integers big endian:

| First byte | Page to gateway | Gateway to page |
|---|---|---|
| 1 | A datagram: family (`4` or `6`, a byte), address (4 or 16 bytes), port (2 bytes), payload | The same, with the sender's address |
| 2 | A lookup: the host name | Its addresses: family and address, repeated, IPv4 first |
| 3 | | A lookup's error, as text |

Who may use it, and for what:

- It listens on this computer alone (`127.0.0.1`) unless `--bind` names another address. Then `--allow` is required:
  the login, world and zone servers UDP may go to, as `HOST` or `NETWORK`, with `:PORT` or `:LOW-HIGH` when wanted.
  Without it, anyone who reaches the port could send UDP anywhere through this computer.
- Only the page it served itself may open the WebSocket (the `Origin` header), and only under a host name it knows
  (`--host-name` adds one). Another site the player visits cannot use it.
- Only an address the page has sent to may answer.
- A page on another computer needs HTTPS (the browser starts the client only in a secure context), so put a proxy that
  has a certificate in front of it. The login packet's encryption is the protocol's own and is weak.

**A lost connection.** The game server knows a player by the address the gateway sends from. So the page gives each
WebSocket a random name (the subprotocol `hailstone-<32 hex digits>`), and the gateway keeps that name's UDP sockets
for 60 seconds after a connection ends without a WebSocket close. The page connects again every half second under the
same name and carries on. A closed page or socket is let go at once. When the gateway itself was restarted the sockets
are new, the server answers that it does not know the session, and the client says it was disconnected. Whoever knew
the name could take the connection over, so it is never logged.

## Downloads

**Add-ons** and **Find servers** work as on the desktop (docs/addons.md): the same index, cards, checks and installs,
into the browser's private storage. An add-on needs a package for `any` system (most scripts and interfaces) or for
`web-wasm32` (a compiled plugin). Clearing the site's data in the browser removes them.

A page may read another site's files only where that site allows it, and GitHub's release files do not. So
`platform::http_get` (`src/platform/web/web_http.cpp`) asks the gateway: `GET /fetch?url=<address>`.

- **GitHub alone.** The gateway fetches `https` addresses on the hosts `addon_download_allowed` names
  (`src/core/addon_source.cpp`; a test holds the two lists together), without a port or user name, and checks each
  redirect before it follows it. `--allow` is for the game's UDP and changes nothing here.
- **For its own page alone.** The request carries the header `X-Hailstone-Fetch: 1`, which no link and no other site can
  send. The answer is never a page: `application/octet-stream` with `nosniff`.
- **The answer** has the body with `200` when GitHub gave one. Otherwise it is `502`. `X-Hailstone-Status` is GitHub's
  status (`0`: none, and the body says why), and `X-Hailstone-Url` the address the redirects ended on. The client checks
  that address again.
- **Limits:** 8 downloads at once, 1 GB each, 30 seconds without a byte.
- **What is trusted.** The client checks the signatures of the index and the manifest, and each package's size and
  SHA-256, as for a direct download. So a faulty gateway cannot change a signed add-on. The page and the client come
  from the same gateway, though: whoever runs it is trusted as a whole.
- GitHub sees the gateway's address, not the player's.
- Another web server in place of `web/serve.py` has no `/fetch`: the client then says that this page's server does not
  fetch add-ons.

## How it fits together

**Threads.** The program runs in a worker whose main loop never returns (`PROXY_TO_PTHREAD`). The worker draws into
an `OffscreenCanvas` (WebGL 2). Each finished frame is transferred to the page via `postMessage`; the page shows it
at the next `requestAnimationFrame`. A shared atomic counter tracks how many frames are in flight. The worker waits
up to 50 ms when two or more frames are pending, then proceeds regardless so a hidden page does not stall the
client. While two are pending it sends no more: with another tab in front, or one of the browser's dialogs open,
each would hold its graphics memory until the page came back. After each frame the worker lets the browser run its waiting tasks (JSPI, `-sJSPI`): that is how a shown
frame's graphics memory comes back, and without it every frame stays there until the computer has none left. The
program's own memory does not show such a leak, so watch the graphics card's when this part changes.

**No waiting for the graphics process.** WebGL calls are queued for another process. A call that returns something
(`glGetError`, `glReadPixels`, a `glGet`) waits until that process has drawn all it was given, a whole frame's time at
a large window. So the renderer reads GL's errors every 600 frames there, not in every one, and none of these calls
belongs in a frame. `trace:` below shows them as `WaitForCmd` on the worker's thread.

**`picked_folder`.** The player picks a folder on the page. The browser's `File` objects stay on the main thread.
On the worker side they become read-only files in a custom wasmfs backend (`PickedFolder`). Reads are proxied back
to the main thread via `ProxyingQueue`; small reads fetch a block of 256 KB from the `File` object
(`slice().arrayBuffer()`) and are served from it, larger ones fetch what they ask for. Writes return `-EROFS`.
Nothing is ever uploaded or written back.

**Browser storage.** `mount_browser_storage` tries OPFS first (the browser's private origin-scoped storage). If
that fails (private window), it falls back to a plain in-memory directory.

**OpenGL backend differences.** On the native build, `OpenGLContext` wraps an SDL window and calls
`SDL_GL_CreateContext`. On Emscripten it creates a WebGL 2 context on an `OffscreenCanvas` via `GL.createContext`,
needs `EXT_color_buffer_float` for float render targets, and presents frames through `present_web_frame` instead of
`SDL_GL_SwapWindow`. The SDL window is only used to query the size. The shaders are the desktop's with GLSL ES 3.00
headers. WebGL has no base vertex, so the vertex attributes are bound at an offset instead, and it keeps index
buffers apart from vertex buffers.

**Mapped files.** `platform::MappedFile` cannot map a file here without copying all of it into memory. It keeps the
file open instead and `read()` reads the part asked for; `view()` gives no bytes. So a zone's archives take no
memory of their own.

**Data package.** `ui`, `icons`, `pictures`, `flora`, `fonts` and `web/fonts` are packed at build time (`--preload-file`,
`cmake/WebClient.cmake`) and appear under `/hailstone/`.

## Checking it

The launcher: `go test ./...` in `web/launcher` (`tools/checks.sh ui-api` runs it), and `web/tests/launcher_folder.sh` for its
folder as the program's file system in a browser. `drive.mjs --launcher PROGRAM --data FOLDER` runs the client with it.

`web/tests/drive.mjs` drives the browser build in headless Chromium via CDP. It starts `web/serve.py`,
launches Chromium, navigates to the page, sets the file input, waits for frames, measures FPS, optionally sends key
events and takes a screenshot, then prints a JSON summary.

Options:

| Option | Default | Meaning |
|--------|---------|---------|
| `--site <dir>` | `.` | Directory to serve (the built web output). |
| `--game <dir>` | `.` | Game folder to pick on the page. |
| `--launcher <program>`, `--data <dir>` | (none) | The launcher in place of `web/serve.py`, and its Hailstone folder. Without `--game`, `launcher.ini` has the game folder. `--verbose` prints its requests. |
| `--zone <name>` | (none) | The zone viewer's zone; without it, the login screen. |
| `--seconds <n>` | `25` | Maximum seconds to wait for frames before timing out. |
| `--shot <path>` | (none) | Write a PNG screenshot to this path. |
| `--arg <word>` (repeated) | (none) | Extra command-line words for the client. |
| `--keys <string>` | (none) | Characters; each is pressed and released with a 2 s gap. |
| `--do <step>` (repeated) | (none) | After the frame rate: `wait:<seconds>`, `fps:<seconds>` (the frame rate meanwhile, in `stepRates`), `sound:<seconds>` (the loudest sample meanwhile, in `sound`), `gateway:stop` (ends the gateway), `gateway:start` (starts it again), `hide:<seconds>` (another tab in front; the frame rate meanwhile, in `evals`), `trace:<seconds>,<path>` (what Chromium's processes do, for ui.perfetto.dev), `resize:<w>,<h>`, `reload:<seconds>`, `args:<words>` (the client's from the next reload on, a space between them), `pick:` (the game folder again, after a reload), `button:<selector>` (on the page), `clipboard:<text>` (without one: its text, in `evals`), `eval:<JavaScript>` (its value, in `evals`), `click:<x>,<y>`, `rclick:<x>,<y>`, `drag:<x>,<y>,<x>,<y>` (right button), `wheel:<pixels>`, `text:<characters>`, `key:<name>`, `hold:<name>,<seconds>`, `ctrl:<letter>`, `shot:<path>`. |
| `--plugin <dir>` (repeated) | (none) | Copies the folder into the client's `plugins/` before it starts. |
| `--github <dir>` | (none) | Folders in GitHub's place: `github.com/OWNER/REPO`'s newest release is `<dir>/OWNER/REPO/`, and every other address answers 404 (`web/tests/local_github.py`). |
| `--handle` | off | Pick the folder as Chromium's folder dialog does, not through the file input. Headless Chromium cannot show the permission question that comes after a reload. |
| `--dialog <n>` | `0` | Seconds the "leave the page?" question stays open before it is agreed to. |
| `--gateway-port <n>` | a free one | The gateway's port. |
| `--through <n>` | (none) | Open the page through this port instead: a proxy that can cut the connection. |
| `--log <n>` | `25` | How many of the client's last log lines to print. |
| `--chromium <path>` | `/usr/bin/chromium` | Path to the Chromium binary. |
| `--size <w>,<h>` | `1280,720` | The browser window's size. |
| `--window` | off | A window on the desktop with Chromium's own graphics settings, not headless. |
| `--gpu` | off | Use ANGLE/Vulkan instead of SwiftShader. |

Headless Chromium copies every frame back from the graphics card, which a window does not: about 17 ms a frame at
5120 x 1440. Frame rates measured headless at a large size are lower than a player's.

The script prints a JSON object. `"ok": true` means at least one frame was rendered and no uncaught exceptions
occurred. The exit code is 0 when ok, 1 otherwise.

## Serving it

The page requires cross-origin isolation: `window.crossOriginIsolated` must be true for the client to start. This
needs two response headers on every document and resource:

- `Cross-Origin-Opener-Policy: same-origin`
- `Cross-Origin-Embedder-Policy: require-corp`

The page also needs a secure context (HTTPS or localhost). The included `web/serve.py` sets both headers and serves
on `127.0.0.1:8767` by default.
