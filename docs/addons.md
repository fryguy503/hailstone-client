# Add-ons: scripts, plugins and tools from GitHub

The add-on manager installs add-ons from a GitHub link pasted on the login screen and keeps them up to date, so the
player never opens the Hailstone folder. Seven kinds:

- a MacroQuest Lua script;
- a compiled plugin (docs/plugins.md);
- a tool: a program of its own (below);
- an upscaler: a temporal upscaler from outside the client (below);
- an interface (UI packs, below);
- a hosted add-on: code a plugin add-on runs, in a folder of that plugin's (below);
- an animation pack: replacement animations, data alone (below).
- a scene: another background for character select, data alone (Character select scenes, below).

It is a Hailstone feature with no counterpart in the original client, built on the updater's parts (docs/updater.md):
the HTTPS download (`platform/http_get`), the zip reader (`core/zip_read`), SHA-256 and Ed25519 (`core/ed25519`).

A script manifest may opt into managed startup with `autoload 1` (scripts only).

- Installation enables that script. **Enabled** in **My add-ons** controls whether it starts when the server permits
  it.
- Updates keep the management and the player's switch until removal or reinstallation, even if a later manifest drops
  `autoload`. An updated entry script is checked again when its content changes, even if the file size and
  modification time stay the same. Ordinary script autorun cannot bypass a disabled switch.
- An ordinary script that first opts in through an update waits for the player to enable it.
- Automatic updates remain a separate choice.

## What the player sees

**Add-ons** on the login screen opens a card in the Modern pack (from the top bar, whose button counts the
suggestions and updates waiting), a page under More in the Gamepad pack, or a window in the client's own ImGui screen.
All three draw `ui::LoginView::addons` (`view.addons` in Lua, app/lua_ui_pregame.cpp). The Modern card takes the
sign-in card's place, with **Close** near the top to return to login. The Modern cards scroll when their contents
exceed the available height. The Modern card (`ui/modern/lib/addons_screen.lua`, its details drawing in
`lib/addons_details.lua`) has three tabs; its Installed tab is what the other packs call **My add-ons**:

- **Installed** (the card opens here): the add-ons in this folder, in three groups, "Installed", "In your folders" (added
  by hand) and "From <server>" (the server's own, with a checkbox that the server decides). Each row has a switch. Turning
  off an add-on that the picked server requires asks first, and the question names that add-on.
- **Find**: the store (see below).
- **Updates**: newer versions and removal requests, in three groups: "Ready", "Asks for more, needs your OK" (its new
  version asks for permissions it did not have) and "Needs a look" (modified, blocked or failed, or a removal request).
  **Update all ready** installs only the ready rows, one after another: the next one goes when the card has no other
  action that frame and the client reports nothing busy (the add-on manager runs its jobs one at a time). A row that
  stays ready for a while is passed over. Leaving the card ends the queue.

The list is on the left, with a search box (title, name, description, author) and a kind filter above it, and on Updates
the **Update all ready** button under it. Each list row is a small bar with a strip of its kind's colour at the left,
its title (or, without one, its name), then its tag and version at the right;
a switched-off add-on's bar is dimmed and tagged **Off**. The group heads show how many add-ons they hold. On Find the
rows are grouped as **For <server>** (when a server is picked and the add-on is for it), **For any server** and **For
other servers**; an installed store row is tagged **Installed**, and hovering a row names its kind and, for one with a title, its short name. On Updates a row
is tagged **Asks more**, **Changed files**, **Failed**, **Blocked** or **Remove?** as its state calls for, and its
version shows old and new with an arrow. The details of the picked add-on are on the right, with its buttons under
them, below a hairline with equal room above and below. At the top a status label sits at the right, level with the
title: Installed, In your folders, Update: <version>, Not available or Not installed on Find, and Removal requested,
Failed, Blocked, <version> is out, Off, On or Always on on Installed and Updates; it takes the place of the old
"Installed: version" and "Version x is out." lines. Under the title one muted line names the kind and author, with
the short name behind it when there is a title: the author part is cut first (its full line is the tooltip), the short
name stays whole (on a line of its own when it no longer fits), and on a narrow pane the status label goes under that
line. The description is followed by notices, then a **facts box** in two columns (one below 300 design pixels) with
Version, Update by itself (a check box), Needs, Size, Needs Hailstone, Made for, On this server and the long Source
last; a value that does not fit half the box takes the full width, and an unsigned add-on says Not signed in gold
under its source. A **permissions box** follows: what it may do, with the far-reaching permissions under Pay
attention (only their "!" in gold, the text in C.text) and the others under Also, or just the list when there are no
strong ones; a kind's warning sits at its end, and for a kind with no permissions to show the box holds the warning
alone. Below about 620 design pixels the details go under the list. An install card (an add-on a link or a dependency
names, or a store offer that changed since the list showed it) takes the right pane on any tab with the same header
and boxes, and nothing is installed until its **Install** is pressed.

**Find** lists every add-on of the add-on index (see Finding add-ons). A link to an add-on from elsewhere goes in the
footer under **Install from link** (in the Modern pack) and works for any add-on.

**Install from a link.** The player pastes a link and presses Look:

- `https://github.com/owner/repo`, the newest release;
- `.../releases/tag/<tag>`, that release;
- `.../tree/<branch>`, that branch's files;
- `owner/repo`, `owner/repo@tag` or `owner/repo#branch`.

The client fetches the manifest and shows a card before it writes anything:

- the name, version, kind (script, plugin, tool, upscaler or ui), author, description and repository;
- what the add-on asks to do, in plain words ("read the game state", "cast spells, use abilities, items and AAs, attack, loot, order your pet");
- whether it is signed: an unsigned add-on says Not signed in gold, and a signed one says nothing;
- for a plugin, a warning: its permissions limit what it does through Hailstone, not what it can do on the computer;
- why it cannot be installed, when it cannot: it needs a newer Hailstone, has no build for this system, asks for a
  permission this Hailstone does not know, or its name is taken;
- when it is older than the installed version: a warning, and **Install the older version** in place of Install.
  `hs.LoginDo("addonInstall")` alone does not take it; `hs.LoginDo("addonInstall", "older")` does;
- **Install**, **Cancel** and **Repository**.

**The list.** Three groups:

| Group | What it shows | The player can |
|---|---|---|
| **Installed** (by the manager) | version, source, what it may do, its state | update, approve, switch auto-update, open its repository or folder, remove |
| **In your folders** (in `scripts/lua/`, `plugins/` or `upscalers/` by hand, or shipped with Hailstone) | name, kind | open its folder, switch it on or off, remove (deleted for good) |
| **From <server>** (the picked server's own, `servers/<profile>/scripts/` and `plugins/`) | name, kind; a script: "Provided by <server>: it always runs there, and cannot be removed or turned off"; a compiled plugin: whether you allowed it | open its folder; a plugin: **Don't allow it any more** (allowed) or **Ask me again** (refused) |

A hand-placed script, plugin or upscaler (the row above) can be removed too: Remove asks first, and then its file, or
the folder it is in, is deleted for good (on the add-on manager's own thread, however big). Nothing is copied or kept, so it cannot be undone. A link is removed itself;
what it points to stays. Refused: an add-on an installed one lives in (a hosted add-on's plugin), a file Hailstone
comes with, and anything whose folder is a link. Settings the player saved elsewhere stay.

The server's own are the files the picked server sent at its last login (`server_files.txt`), listed so the player
knows what runs there. Nothing in the list removes, stops or updates them; the server sends them again at each login
("is this server's own script: it keeps running", docs/plugins.md). A server's compiled plugin runs only once the
player allowed its bytes (docs/plugins.md "The server's compiled plugins ask first"); its row is where that answer
changes.

A row of the other two groups also says what the picked server does with it, from its `hailstone.cfg` as the last
login left it:

- this server runs only its own scripts (or plugins), so this one does not run there;
- this server allows only part of what it may do;
- this server has its own of that name, and that one runs there.

**States** of an installed add-on:

- up to date;
- a newer version is out (auto-update off);
- downloading;
- downloaded (it is installed at the login screen);
- it asks to do more (approve to update);
- you changed files of it (Update anyway replaces them);
- the repository requests removal (Keep add-on or Remove);
- not installed (another key, another add-on in the repository, a newer Hailstone needed);
- failed.

**When files change.** A download is checked and unpacked on a worker thread. Its files move into place only at the
login screen, with no login under way and no box set window running. Nothing runs at the login screen and plugins load
from copies in `cache/plugins/`, so an install never changes a file under a running script or plugin. The moves of an
install or a removal (one synced rename per file, twice) run on a thread of their own, so the screen keeps drawing:
meanwhile the card says what is being installed or removed, Remove and the switches wait, and a login or a box set
started then waits for the moves to finish before it goes on. Quitting waits for them too. One downloaded
in the world waits for the next login screen, or the next start; it is not downloaded twice.

The box set's other windows (started with `--box-child`) neither check, download nor install add-ons: the first
window does, once they have quit.

**Auto-update is off** for every add-on until the player switches it on in its row. The switch is written as
`autoupdate`; an old `auto 1` in `installed.txt` (clients up to 0.7.0-beta set it unasked) reads as off.

**Checks at start.** A worker thread looks for newer versions and removal requests for every managed add-on when the
startup check is due (`addons.check_hours`, six hours by default). A login notification shows how many updates await
the player and how many removal requests are new to them. **Review add-ons** opens the Updates tab of the Modern card (the installed list in the other packs), with its first pending row picked, and **Dismiss**
puts away those notifications for this run. The entries remain in **My add-ons**. A newer version is installed
automatically only when:

- the player switched on auto-update;
- it asks for nothing it was not granted (else it waits for **Approve and update**);
- the player changed none of its files (else it waits for **Update anyway**);
- it carries the same signing key (else it is refused: see Signatures).

**Check for updates** runs the same scan immediately. With auto-update off, a newer version waits for the player in
**My add-ons**.

**Removal requests.** An add-on's configured source can ask the player to remove it and give a reason. The request
can be on the installed version. **Keep add-on** remembers the choice for that reason and leaves the request on the
row for review. A different reason can notify the player again. **Remove** asks for confirmation and takes only
files owned by the add-on. The player's own files in its folder stay.

**The player's word wins over a check under way.** Each add-on is judged by `installed.txt` as it is when its turn
comes: one removed meanwhile is left alone; one whose auto-update was switched off is offered, not taken, also when
its download is already under way. An update keeps the auto-update switch as it is at install time.

## Switches

Every installed add-on has an **Enabled** switch in **My add-ons**. On means it may run. An update keeps the player's
choice; a removal and a fresh install start on. A manual add-on (one the player put in its own folder, below) has one too.

- **An autoload script and a hosted add-on** keep their switch as `enabled` in installed.txt, as before. Off, the script
  does not start by any route (autorun, `scripts.autoload`, `/lua run`, the Scripts window, the hs API), and says so:
  "it is switched off in Add-ons". An ordinary script that is on and becomes autoload in an update starts off, because
  its switch becomes `enabled`; the player switches it on again in My add-ons.
- **The Scripts window** does not list a script that is off, of either kind; its Autorun is kept.
- **A plugin** is not loaded by the rules or by `/plugin load` while it is off. Loaded when it is switched off, it is
  unloaded at once.
- **A tool** cannot be started while it is off: its Start is not offered, and the start itself refuses it, whichever
  button asks. The Texture Studio button in Options shows "Texture Studio is switched off in Add-ons" instead of its
  button.
- **An upscaler** is not offered in Options' Upscaler choices and is not loaded at start. A saved choice of it stays
  in hailstone.ini: while it is off the client uses the renderer's fallback for a missing upscaler (FSR 3.1, or TAA
  where the GPU lacks it), and switching it on again brings the choice back. An upscaler that is running stays loaded
  until the next start or Apply. When the switch of the chosen upscaler changes what is loaded, on or off, the status
  line says "It takes effect at the next start or on Apply."
- **A UI pack** is not in the interface list while it is off. A chosen one falls back to the default interface and the
  saved choice stays. Switching it off takes effect as choosing
  another does; a pack that is off at start is not loaded.
- **An animation pack** is not offered in Options' Animation pack choice and its clips are not used while it is off
  (its sealed files are not opened). A saved choice of it stays; switching it on again brings it back.
- **A scene** is not offered as the Character select scene while it is off, and Hailstone's own shows in its place. A
  saved choice of it stays; switching it on again brings it back.
- **A manual add-on** (a script, plugin or upscaler in the player's own folders) keeps its switch in
  `addons/switched-off.txt` in the data folder: a comment header, then one `<kind> <name>` line per add-on switched
  off. A missing or unreadable line means on. A line whose name an installed add-on of that kind has is ignored. A UI
  pack, animation pack or scene the player put in by hand is not listed there and has no switch. Removing a manual add-on
  deletes its switch line too.
- **A server's add-on** never has a switch.

In installed.txt an ordinary record has `off 1` only while it is switched off; a record without that line is on. So an
older `enabled 0` on a plugin, upscaler, tool, UI pack or animation pack does not switch it off. `enabled` stays the switch
of an autoload script and a hosted add-on alone. An ordinary script that an update makes autoload starts switched off
(its switch becomes `enabled`, which is off until the player switches it on).

An add-on that is off does not count as running for `requires`, nor for a server's required add-ons, whatever its kind.
The message names the switch ("needs buffcore, which is switched off in Add-ons"), and the add-ons that need it stop
with it. A plugin's windows go with it. A headless box takes the switches as they are when it starts.

## Tools

A tool is a program of its own that works beside Hailstone. The first is Hailstone Texture Studio
(projecthailstone/hailstone-texstudio), which builds HD texture packs from the player's game files on their graphics
card. It installs, updates and is removed as any add-on, into `tools/<name>/`. The client never loads or runs anything
of it itself.

#### Starting a tool

**Start** on its row (My add-ons; the gamepad pack's row menu; the client's own add-ons window) runs
`tools/<name>/<name>` (`<name>.exe` on Windows) with `--data-dir <the data folder>`, so the tool finds the player's
Hailstone folder (`hailstone.ini`, `textures/`, its own settings).

- It is left running when Hailstone quits.
- It starts with no standard input or output (`/dev/null`, or `NUL` on Windows), even when Hailstone runs from a
  terminal; a tool that wants a log writes its own file.
- A server whose opted-in add-on policy refuses the tool (docs/plugins.md "Opt-in add-on policies") refuses Start
  while that server is picked or played on. A tool already running goes on.

#### Texture Studio in Options

Options, Graphics, Textures has **Texture Studio...** once the add-on `texstudio` is installed; until then the row
says to install it from Add-ons.

- The button starts it only when it is installed from projecthailstone/hailstone-texstudio and signed with the
  project's add-on key (the one the add-on index lists for the project's add-ons; `ClientApp::kTextureStudioKey`).
- Another add-on that took the name, or an unsigned one, is not started from Options (the log says why). Its row's
  **Start** still starts it.
- A new key for the studio needs a client release.

#### A tool's card and package

**Its card** asks for no permissions; it says that a tool runs on the computer with the player's rights, outside
Hailstone. Its manifest says `caps none`, and one that asks for any is refused.

**What its package holds** (What is checked, below):

- its program at the top, named after it and a program for this platform by its header (never run at the install);
- this platform's shared libraries beside it (an SDL it was built with, `libSDL3.so.0`);
- data and Lua anywhere (the tool's own: the client runs none of it).

Nothing else that runs: no second program, no shell or system scripts, no libraries in folders or for another
platform. On Linux and macOS the program alone is made runnable. An older Hailstone refuses a tool's manifest ("the
kind is script or plugin").

## Upscalers

An upscaler is an upscaler provider (docs/plugins.md "Upscaler providers", `sdk/hailstone_upscaler.h`): a temporal
upscaler the client cannot ship itself, such as Intel XeSS or AMD FSR 4, with the vendor's runtime it loads.

It installs, updates and is removed as any add-on, into `upscalers/<name>/`. It appears in Options, Graphics,
Upscaler after the client's own (both packs; `option_choices("upscaler_providers")`). Picked there, it loads at the
next start (docs/graphics.md "Upscaler providers").

- **Its card** asks for no permissions (it sees only the frames it upscales), so its manifest says `caps none`; one
  that asks for any is refused. The card warns that it is still a program inside Hailstone with the player's rights.
- **Servers** do not send providers or receive a provider report. A server's opted-in add-on policy can require,
  allow or block one by its repository; one it refuses keeps the character out of that server until another is picked
  and the client restarted (docs/plugins.md "Opt-in add-on policies").
- **What its package holds:**
  - at its top, its provider: a library for this platform named after it (`xess.dll`, `xess.so`);
  - the libraries it loads, beside it (`libxess.dll`, `libxess.so`);
  - data anywhere (the vendor's licence and notices);
  - nothing else: no library in a folder or for another platform, nothing that runs on its own. Every library's
    header is checked for this platform; none is loaded at the install.
- **While it runs** the client has a copy loaded (`cache/upscalers/`), so an update or removal takes effect at the
  next start.
- **Hailstone's own updates** never write or remove anything in `upscalers/` (docs/updater.md "The install"), so a
  release cannot replace an upscaler add-on that shares a name with one it might ship.

An older Hailstone refuses an upscaler's manifest ("the kind is script, plugin or tool").

## Hosted add-ons

A hosted add-on is code a plugin add-on runs: the plugin is its host, and the client never loads anything of it
itself. The first host is HSMono, which runs .NET scripts such as E3Next from `plugins/hsmono/apps/<name>/`.

- **The host offers a folder.** A plugin's manifest names each folder of its own it takes hosted add-ons into, and
  what they may hold there: `hosts apps managed,native` (at most 4). The client names no host in its code: any
  plugin may offer a slot.
- **The hosted add-on names its host.** `kind hosted`, `host <name> [<version>] [<source>]` and `slot <slot>`. The
  host is a `requires` too, listed first ("Dependencies"). Its `caps` are `none`: it has its host's.
- **It installs into its host's folder,** `plugins/<host>/<slot>/<name>/`, with its own record in `installed.txt`
  (its host and slot) and its own row in My add-ons.
- **The host comes first.** A hosted add-on goes in only once its host is installed by the manager (or downloaded
  and waiting to be installed), at the version its `host` record names or later, and offers the slot. When it is not,
  and the host's card can be had (the add-on index, else the `host` record's source), the card's button is
  **Install hsmono first** and its line for the host says so: the host's own card comes up, on its own yes, and then
  the hosted add-on's card again, looked at afresh. Both are installed together, the host first.
  - The host is offered once in a chain. Declined or still not right (a version that does not offer the slot), the
    hosted add-on's card says why: "e3 runs inside hsmono: install hsmono from Add-ons first".
  - A host the card cannot find is not offered: the card says the same.
  - A folder of its name in the slot that no add-on put there blocks it, as a hand-installed plugin's does.
- **It stays where it is.** An update that names another host or slot is refused (remove it, then install again).
- **The host's updates leave it alone.** They replace only the host's own files. One that no longer offers a slot a
  hosted add-on is in waits: "hsmono 2.0.0 no longer takes add-ons in apps, where e3 is: remove e3 first".
- **The host is not removed while one is in it.** Remove says which to remove first. Files the add-on did not put
  there stay, as for every kind: what the host writes in the folder (HSMono's per-character copies), logs.
- **Trust.** Its code runs inside its host, with the host's ceiling (the server's `player_caps` and what the host
  declared). The card says so and carries a warning like a plugin's: its code can do anything on the computer the
  host can. A server's opted-in add-on policy requires or blocks it by its repository, as any add-on (Running, below).
- **Servers** never send hosted add-ons: what a server may send into a plugin's folder refuses `.dll` files below it.

**What its package holds** (What is checked, below):

- **libraries** (`.dll`, `.so`, `.dylib`, a versioned `.so.<n>`), each sorted by its header, not its name or folder:
  - a .NET assembly of IL alone (a PE DLL whose CLI header has `COMIMAGE_FLAGS_ILONLY`): where the slot takes
    `managed`, in any package and anywhere in it;
  - anything else is native code (`sqlite3.dll`, a mixed-mode assembly): where the slot takes `native`, in a package
    for this platform (never `any`), and a library for this platform by its header;
- data anywhere (`.config`, `.pdb`, `.png`, ...);
- nothing else that runs: no program, no shell or system script, no Lua (the client runs none of it).

How the host lays the folder out inside (HSMono's `characters/<character>/` copies) is the host's business: the
client neither reserves nor checks it.

**Packages.** A hosted add-on may have a package for `any` platform (.NET assemblies and data), packages for single
platforms (native libraries too), or both: its platform's is taken before `any`. E3Next has a `windows-x64` package
with `libs/64bit/sqlite3.dll` and an `any` package for the rest, where Mono uses the system's `libsqlite3`.

**Running.** The client never loads a hosted add-on: its host does (`/mono load e3`). The host asks first, with the
SDK's `hosted_addon_status` (docs/plugins.md, the compiled plugins' host functions), and says when it loaded or unloaded one, with
`hosted_addon_running` (`app/addon_hosted.*`).

- **Enabled.** Its row in My add-ons has an Enabled switch, on when it is installed; an update keeps the player's
  choice. Off, the host is told not to load it: "e3 is not loaded: it is switched off in Add-ons".
- **Not loaded either** when the server's opted-in add-on policy blocks its repository, when an add-on it `requires`
  does not run (its host does: it is loaded and asking), or when its record in `installed.txt` does not read.
- **A copy put in by hand** (no record, or one for another host or slot) is the host's to decide, as before.
- **Counts as running.** While its host has it loaded, it counts as running for another add-on's `requires` and for
  `addon_version` / `mq.addon`, with its installed version. Switched off, it does not count, even while its host has
  not yet asked again. When the host unloads, nothing it reported runs.
- **When a dependency stops** while it runs, the client cannot stop it: it says once that it should stop, and to
  unload it in its host. Nothing asks the host to.
- **The host asks at each load.** A switch turned off, or a server's block that arrives at a zone-in, stops the next
  load, not one that runs.

**Not done yet:**

- An older Hailstone reads a `hosted` record of `installed.txt` as an add-on of an unknown kind: it installs, updates
  and removes nothing until the newer Hailstone is back or the add-on is removed (A record that cannot be read).

An older Hailstone refuses a hosted add-on's manifest ("the kind is script, plugin, tool, upscaler or ui").

#### A plugin's own runtime

A plugin can bring code it loads itself besides its own library, as HSMono brings Mono on Windows, in folders of its
package its manifest names: `bundles runtime/mono managed,native` (at most 4).

- **The folder** is 1 to 3 names joined by `/`, inside `plugins/<name>/`. Not in `ui/` (its windows), not a slot it
  offers hosted add-ons (`hosts`), and no two overlap.
- **Its files** are checked as a hosted add-on's are, each library by its header: a .NET assembly of IL alone where the
  record says `managed`, any other library where it says `native`, a library for the package's platform. Data
  anywhere. No programs and no Lua.
- **Outside them** the package is checked as before: its one library at its top, Lua only in `ui/<pack>/`.
- **The client loads none of it.** Only the plugin's own library gets the permissions its manifest asks for; what the
  plugin does with the rest it does with its own rights.
- **The files are the plugin's**: an update replaces them, Remove takes them out, and a changed one is the player's, as
  any of its files.
- **The card** says so: "It brings code of its own, which it loads itself: runtime/mono (.NET assemblies and native
  libraries)."
- **An older Hailstone** skips the record (unknown records are skipped) and refuses the package for its libraries. Set
  `min_client` to the first Hailstone that reads it.

## InGame.cfg lines

An add-on may need a command run each time a character enters the world: E3 in HSMono needs `/mono e3`. Its manifest
asks for the line (`ingame /mono e3`), and the player decides. Nothing is written without a yes, and only for an
add-on the player installed: a server's own add-ons cannot ask.

**The question** comes on the login screen once the add-on is installed. It shows the whole line, since it runs with
the player's own rights, as if typed (docs/autoexec.md), and the places it can go:

| Place | File |
|---|---|
| **Every character** | `<data>/cfg/InGame.cfg` |
| **Every character on <server>** (the picked one) | `servers/<profile>/cfg/InGame.cfg` |
| one character with a folder on that server | `servers/<profile>/characters/<world>/<name>/cfg/InGame.cfg` |

- **Add it** puts the line at the end of that file. The rest of the file stays as it is.
- **Don't add it** writes nothing. The add-on is not asked about again.
- **Later** (Escape; B with a gamepad) puts the question away until the next start.
- The add-on's row in My add-ons has **Add to InGame.cfg...**, which asks again: after a no, or for another place.

**The line never runs twice.** A place where it runs already says "Already there" and cannot be picked. That is checked
in the file that runs there and in every file it loads with `/loadcfg`; case, extra blanks and commented-out lines do
not count. When it runs for every character already, nothing is asked.

**Only the most specific `InGame.cfg` runs**, so:

- a new file for a server or a character starts with a `/loadcfg` of the broader file it runs instead of;
- a broader place names the more specific files that would run instead of it without the line;
- adding the line to a broader file takes it out of a more specific one that loads that file, where Hailstone had
  added it.

**Updates** ask only when the add-on asks for another line. Adding the new line takes out the one Hailstone had added
for the earlier version, and the question says so.

**Remove** offers to take the line out of the files Hailstone added it to (a check box in the Modern interface, a
second Remove in the Gamepad one). A line the player wrote is never taken out. A file left empty is deleted.

`addons/installed.txt` keeps the lines asked for (`ingame`), those answered (`ingame_asked`) and where Hailstone added
one (`ingame_added <file><tab><line>`). An older Hailstone skips the manifest's record and installs the add-on without
asking; if it then rewrites `installed.txt` it drops these entries, so a newer one asks again and no longer knows which
lines it added.

## Finding add-ons

The store shows the whole add-on index (Suggested add-ons, below), whatever server each add-on is for. The first time
it is shown in a run, the manager publishes the manifests it kept from the last run at once, then fetches the missing
ones side by side on up to six threads. A kept list younger than `addons.check_hours` (the same age as the index) is
not fetched again: only add-ons new to the index, or whose kept manifest is gone or no longer passes its checks, are
fetched, and none at all when none are missing. An older list is all fetched again in the background, and **Refresh
the list** always fetches them all. With nothing reached (no network) the list keeps its age, so the next look tries
again. A manifest that could not be reached keeps the kept one; one that is gone (404),
does not parse, names another add-on or is signed with another key is dropped and its problem shown. An add-on no longer
in the index leaves the list and the kept file. **Install** fetches the manifest afresh and updates its store entry
with the version just seen.

For each add-on the store shows:

- its name, kind, version, author and description, from its manifest. A `title` (below) is shown with the short
  name, as "Auto AA Spend (autoaaspend)", because the short name is what the actions and the `requires` records use.
  The Modern pack's list shows the title alone, with the short name in the row's tooltip and in the details;
- what each pack shows of the rest. The Modern pack shows everything: what it asks to do (its caps), with the
  far-reaching ones (speaking for the player, raw packets, changing the client's rules, the login and the network) listed
  first under **Pay attention** and marked "!", and the others under **Also**; what it needs (`requires`, `wants`);
  whether it is signed (an unsigned add-on says Not signed in gold); and a **Release notes** button when it has
  `notes`. On Find it also shows the Hailstone version it needs (`min_client`) and its download size (in KB below
  1 MB). The gamepad pack shows the title, the far-reaching caps, what it needs and **Release notes** (in the
  item's menu). The ImGui window shows the title and the name only. The button opens the notes' link in the browser,
  only for an https or http address with no spaces. Whether it starts by itself (managed) is shown on its card;
- the worlds the index names it for ("for Project Triune"), or nothing when it is for any server;
- **Install**, or **Update to <version>**, or that it is installed, or that one of its name is in the player's folders
  already;
- instead of the button, why it cannot be installed:
  - no manifest;
  - a manifest of another name, or not signed with the index's key for it;
  - what a pasted link's card would refuse (a newer Hailstone needed, no build for this system, an unknown
    permission, unsigned with `addons.allow_unsigned` off).

**Install** and **Update to <version>** send `addonStoreLook`, held to the index's name and key as a suggestion's is.
When the looked-at manifest matches what the list showed (same source, name and kind, the same signature, no new
permissions and a version not older than the shown one, no blocked reason, host first, required-by, new needs, bundled
code or different start behaviour), and an update neither asks for more than the installed version nor replaces files
the player changed (`newCaps`, `modified`: the card names both), Hailstone installs it in the same press: `addonInstall` goes out once the card has
no other action that frame, and the player sees no install card. The card stays on its tab with its picked add-on and
list scroll; installing from a card here does the same. On Find the button stays a disabled **Installing...** from the
press through the look, download and moving of files until the item is installed, then becomes a disabled normal
**Installed** button in Install's place (state "manual" and "unavailable" keep no such button); a failed look or
install gives Install back. Otherwise the
install card opens as before: for caps, signature, name or kind changed it carries a gold line above its boxes,
"This changed since you looked: check it and press Install."; for a blocked offer, a host to install first, an older version or
added needs the card already explains itself. An add-on a manifest names, a hosted add-on's host, a pasted link and a
server's required add-on keep their own install card and its own **Install**.

Only the index's add-ons are in the store. An add-on reaches it by a pull request to the index's repository, as a
server does (below). An `addon` record with no `world` record is for any server: listed but never suggested.

## Suggested add-ons

A server can also require, allow or block add-ons by their GitHub repository (docs/plugins.md "Opt-in add-on
policies"). This is off unless its `hailstone.cfg` says `[addons] enforce = on`.

- A required add-on the player does not have shows on the login screen as "Required to play on this server", with
  one button, Review required add-on (no Not now or Don't ask again), and goes through the usual card and approvals.
  One that is installed but switched off shows Switch it on instead, which switches it on and nothing else.
- Missing at the zone-in, it keeps the character out, with the panel open on it.
- Suggestions stay optional. Under an enforced `default = deny` a suggested repository is also allowed (as if named in
  `allow`). A suggestion never installs, starts or grants a capability.

Some servers have an add-on of their own (a plugin with the server's windows and features, say Project Triune's). The
login screen tells a first-time player it exists. The client names no server in its code; it learns of them from:

- **The add-on index**, `hailstone-addon-index.txt` in its own repository (projecthailstone/hailstone-addon-index;
  `core/addon_index.h`). See below.
- **The server's own `hailstone.cfg`**: `[addons] suggest = owner/repo, ...` (docs/plugins.md). It comes with the
  server's files at the first zone-in, so it is suggested from the next login screen on.

#### The add-on index

- **What it lists:** each add-on (its manifest's name, its repository, the key its manifest is signed with) and the
  worlds it is for (the login server's host, `*` for any, and the world's name as the login server lists it).
- **Signed:** with the release key, as the update manifest. An index that does not check is not used.
- **Fetched:** at start, at most every `addons.check_hours`; kept in `addons/index.txt` and checked again when read.
  The server index (docs/server-index.md) names add-ons by their name here, for the servers that need them.
  Known before any login, it reaches a player on their first visit.
- **Serial:** a `serial <n>` record, once, after the first line. `hailstone_sign sign` writes the time it signs (seconds
  since 1970), always more than the previous serial. A fetched index with a lower serial than the kept one, or with none
  once the kept one has one, is refused and the kept one stays. An index without a serial is taken while the kept one
  has none.

#### What the player sees of suggestions

- **On the server select**, when a listed world has an add-on the player does not have, a line under the status says
  to go Back and open Add-ons before playing (add-ons install only at the login screen).
- **On the login screen**, for the picked server (the worlds its login server listed last, `worlds.ini`, and its
  cached `hailstone.cfg`), each suggestion's sentence with three buttons:
  - **Look at it** opens the add-on's install card, as a pasted link does.
  - **Not now** puts it away until Hailstone starts again.
  - **Don't ask again** puts it away for good on this server (`addons.suggest_never.<profile>` in `hailstone.ini`).

An add-on the player has is not suggested: one installed from the same repository (any tag or branch), a script or
plugin of the same name put in by hand, or the server's own.

**The index's word is held to.** A suggestion from the index opens a card held to the index's name and key.

- A manifest with another name, or not signed with that key (another key, or none), is blocked, whatever
  `addons.allow_unsigned` says.
- A server's own suggestion of an add-on the index lists is held the same way.
- Anyone can name a server "Project Triune", so a world's name proves nothing; the most it gets a stranger is a
  suggestion of the real add-on.
- A server's suggestion of an add-on the index does not list is a plain link, signed or not.

**Adding a server** is a pull request to the index's repository. A maintainer signs it with the release key (the
index repository's `tools/sign.sh`, `hailstone_sign sign`, with a `hailstone_sign` that writes the serial).
`hailstone_sign verify <key> hailstone-addon-index.txt` lists it, its serial first.

## Licence

An add-on may use any licence, closed ones included. The client is GPL-2.0-only, but its plugin SDK (`sdk/`) is
MIT. NOTICE.md's plugin and add-on exception covers plugins built against it, and scripts and UI packs that use the
documented Lua interfaces. An add-on that copies the client's own code (outside `sdk/`) is covered by the GPL.

## The manifest

An add-on is a GitHub repository with `hailstone-addon.txt`, as an asset of its newest release or in its default
branch (where the client looks is below). **A repository with neither is refused** ("it is not a Hailstone add-on").
The format is in `core/addon_manifest.h`:

```
hailstone-addon 1
name autoloot
kind script
version 1.3.0
min_client 0.2.0
title Loot Helper
author Some One
description Loots what you tell it to.
caps read,events,actions,ui
required_tlos Me,Target
suggested_tlos Spawn
notes https://github.com/owner/autoloot/releases/tag/v1.3.0
package any 41233 <sha256> autoloot-1.3.0.zip
key <Ed25519 public key, 64 hex digits>
signature <128 hex digits>
```

| Record | |
|---|---|
| `hailstone-addon 1` | the first line; another version needs a newer Hailstone |
| `name` | 1 to 32 letters, digits, `-` and `_`, starting with a letter or digit: its folder, `scripts/lua/<name>/` or `plugins/<name>/`; a plugin's library is named after it |
| `kind` | `script`, `plugin`, `tool`, `upscaler`, `ui` (UI packs, below), `hosted` (Hosted add-ons, above), `animation` (Animation packs, below) or `scene` (Character select scenes, below) |
| `version`, `min_client` | SemVer (`core/version.h`); `min_client` is optional |
| `title` | optional, once: one line of at most 60 bytes (UTF-8) that players see beside the short name, as "Loot Helper (autoloot)", or alone in the Modern pack's list. Refused when repeated, empty, too long, containing `##` (ImGui would hide the short name after it) or not well-formed UTF-8. The name stays the identity: the actions, `requires` and the folder use it |
| `author`, `description` | optional, one line each of at most 200 bytes |
| `caps` | what it needs (docs/plugins.md "Capabilities"); required, and the ceiling below; a tool's, an upscaler's and a hosted add-on's are `none` |
| `required_tlos` | TLO roots a script or native plugin needs for its main function, or `none` |
| `suggested_tlos` | TLO roots for features the add-on can turn off or work without, or `none` |
| `requires <name> [<version>] [<source>]` | optional, once for each: another add-on it needs ("Dependencies" below) |
| `wants <name> [<version>] [<source>]` | optional, once for each: another add-on it can use, and works without |
| `hosts <slot> <what>` | a plugin's, optional, at most 4: a folder `plugins/<name>/<slot>/` it takes hosted add-ons into; `<what>` is `managed`, `native` or both, comma-separated |
| `bundles <folder> <what>` | a plugin's, optional, at most 4: a folder of its package (1 to 3 names joined by `/`) that holds libraries besides its own, which it loads itself; `<what>` as for `hosts` ("A plugin's own runtime") |
| `host <name> [<version>] [<source>]` | a hosted add-on's, once: the plugin it runs inside, read as a `requires` |
| `slot <slot>` | a hosted add-on's, once: the host's slot it goes in |
| `pack_key <64 hex digits>` | an animation pack's, optional, once: the key its sealed files (`.hsglb`) open with |
| `ingame <command>` | a script's, plugin's or hosted add-on's, optional, at most 4: a line it asks the player to add to `InGame.cfg` ("InGame.cfg lines" below); one command that starts with `/`, printable ASCII, at most 200 bytes |
| `notes` | optional: its release notes |
| `removal_reason` | optional: a nonempty reason of at most 200 bytes asking the player to remove the installed add-on |
| `package <platform> <size> <sha256> <file>` | a script has one, for `any`; a plugin, a tool or an upscaler one per platform it is built for (`linux-x64`, `windows-x64`, `macos-arm64` ...; `web-wasm32`, the browser build, for a plugin alone); a hosted add-on either or both, its platform's taken first; see the note below |
| `key`, `signature` | optional, together: Ed25519 over every byte before the `signature` line, which ends the file |

A `package` file is a name beside the manifest's address (the same release's asset, or the same branch's file) or an
https address on GitHub. Unknown records are skipped; a known record that does not parse refuses the whole manifest.

For example, `removal_reason Addon integrated into client natively.` asks players who installed from that source to
review removal. Keep the manifest's ordinary package record so older clients can read it. Clients that recognize the
request stop offering that manifest for installation. A signed add-on's request must carry its pinned key. For an
unsigned install, requests from the configured source follow `addons.allow_unsigned`. If the reason depends on a
feature in a newer Hailstone, set `min_client` to that version. A saved branch or release tag uses its own manifest.

List the root name only. For `${Me.Name}` declare `Me`, and for `${Spawn[123].Name}` declare `Spawn`. Separate roots
with commas. Names are case-insensitive, and a root in both lists counts as required. Each list can use up to 8,192
bytes. Server Management displays these declarations when a GM reviews an add-on and when a declared root conflicts
with server policy. A declaration alone grants no access. If you sign the manifest, the signature covers both lists.
Older releases with omitted lists still install and show those dependencies as unknown. Use `none` to explicitly
declare an empty list.

**Where the client looks:**

- a repository: the newest release's asset (`.../releases/latest/download/hailstone-addon.txt`), then the default
  branch's file (`raw.githubusercontent.com/<owner>/<repo>/HEAD/hailstone-addon.txt`);
- a tag: that release's asset, then the tag's file;
- a branch: the branch's file.

These are plain downloads, not GitHub's REST API, so its limit of 60 requests an hour does not apply. A private
repository answers 404 and is reported as not an add-on.

**For authors:**

```sh
tools/make_addon.py --name autoloot --kind script --version 1.3.0 --caps read,events,actions,ui \
    --required-tlos Me,Target --suggested-tlos Spawn \
    --dir path/to/autoloot --title "Loot Helper" --author "Some One" --description "Loots what you tell it to." --out release/
tools/make_addon.py --name MQ2Hud --kind plugin --version 2.0.0 --caps read,ui \
    --required-tlos Me --suggested-tlos none --requires buffcore:1.2.0 --wants mapmarks@owner/mapmarks \
    --platform linux-x64=build-linux/MQ2Hud --platform windows-x64=build-win/MQ2Hud --out release/
build/hailstone_sign keygen <secret-key-file>                  # once; keep it off GitHub
build/hailstone_sign sign <secret-key-file> release/hailstone-addon.txt
```

`tools/make_addon_simple.py` does those steps in one go, as `make_animation_addon.py` does for animation packs
("Sealed packs" below). It takes every option `make_addon.py` takes and passes them on. It makes the release in
`hailstone-release/<name>` in the home folder unless `--out` names another, signs the manifest with
`~/hailstone-keys/author.key` (`--keys` for another folder, `--unsigned` for none) and checks the signature.
It never makes that key unasked: a missing `author.key` stops it, and `--new-key` makes one, only for an add-on never
released signed. With `--install <Hailstone folder>` it installs the result to try, and it prints where the release
and the signing key are. Keep input folders separate from the output and keys. Both helpers check the paths
before clearing `release/` and refuse an install root inside a folder they clear. For a hosted add-on, install
the host with its slot first. Local installation prefers the package for this platform and falls back to
`any` when available, just as the Add-ons screen does. Run from `tools/`:

```sh
python3 make_addon_simple.py --name autoloot --kind script --version 1.3.0 --caps read,events,actions,ui \
    --required-tlos Me,Target --suggested-tlos Spawn --dir path/to/autoloot
```

Clients accept only the key an add-on was first signed with: for an add-on already released, give `--keys` the
folder holding its key, and copy `author.key` to each machine that makes releases rather than make another there. `make_addon.py` itself does not sign, for release scripts that sign on their own.

- The script checks the client's rules for what a package may hold before it makes anything:
  - the names its zip reader takes (no `\`, `:` or control character, no part ending in `.` or a space, no Windows
    device name such as `aux.lua`);
  - the version as the client parses it (no leading zeros);
  - the TLO roots given in `--required-tlos` and `--suggested-tlos`. Both are optional. One that is left out prints
    a warning and writes no line, so Server Management shows that list as unknown; give `none` to declare an empty
    list;
  - for `web-wasm32`, a plugin whose library is a WebAssembly side module (docs/web.md "Plugins"); no tool and no
    upscaler runs in a browser;
  - one `--platform` a platform (a second would overwrite the first's zip and leave two package lines);
  - `--title "Loot Helper"` is the name players see beside the short name: at most 60 bytes of well-formed UTF-8, one
    line, no `##`, and left out when blank (the manifest's `title` record, above);
  - `--removal-reason "Addon integrated into client natively."` adds a removal request to the manifest;
  - each `--requires` and `--wants`, `NAME[:VERSION][@SOURCE]`, as the client reads the records ("Dependencies").
- It leaves out files and folders whose name starts with `.`, stores a link as what it points to only when that lies
  inside the package's folder, and refuses an `--out` inside a package's folder, where old zips would be packed.
- Its zips are reproducible (sorted, dated 1980-01-01), so an unchanged package keeps its hash.
- `hailstone_sign sign` writes the key's line into the manifest and signs it (refusing a manifest with lines after
  an old signature line, which it would otherwise drop); `verify` checks it.
- Upload everything in `release/` to a GitHub release.

The repository has to be public. A plugin whose source must stay private can be released from a second, public
repository that holds only a README and the releases (the manifest and the packages); players paste that one's link.
The Project Triune plugin is released that way (projecthailstone/hailstone-projecttriune-addon); the NMS plugin and
the Auto Combat script from their own repositories. Each has its own `tools/release.sh` that builds, packs, signs and
uploads (this repository has none).

A plugin cloned into `plugins/` is built for a release in the client's release containers, alone:
`BUILD_TARGETS=<target> tools/docker/build.sh linux-x64 --no-test` (and `windows-x64`) builds only that target, and
neither tests nor installs; its library is in `build-<platform>/hailstone/plugins/<name>/`. HSMono's `tools/release.sh`
works this way. `make_addon.py` takes the library's name in any case (`HSMono.dll` for `hsmono`), as the client does.

## Dependencies

A script or a plugin can name other add-ons in its manifest:

```text
requires buffcore                      it needs buffcore, any version
requires buffcore 1.2.0                ... that version or later
requires buffcore 1.2.0 owner/buffcore ... and where to get it when the add-on index does not list it
wants mapmarks owner/mapmarks          it can use mapmarks, and works without it
```

- **The record:** the name; a version (SemVer, as `version`) when an older one will not do; a source
  (`owner/repo`, `owner/repo@tag`, `owner/repo#branch` or a GitHub link) only for an add-on the index does not list.
  At most 16 records (a hosted add-on's `host` among them), each name once, never the add-on's own. Only a script, a
  plugin or a hosted add-on has them, and only a script, a plugin or a hosted add-on its host has loaded (Hosted
  add-ons) meets one: a tool, an upscaler or a UI pack neither needs nor counts as another add-on.
- **Older clients** skip the records (unknown records are skipped), so they install the add-on without the others.
  An add-on that cannot work without them sets `min_client` to the first Hailstone that reads them, or checks at run
  time (below).
- **The signature** covers them, like every record.

**Installing.** The install card lists them, each as installed (or being installed) and new enough, offered after
this one, or not to be found ("install it yourself"). After **Install**, each one not yet there is offered on a card
of its own, one after another:

- Its own card: what it asks to do, its own signature, its own **Install** or **Cancel**. Installing one never
  approves anything for another.
- From the add-on index first, held to the index's name and key as a suggestion is; else from the record's source,
  as a pasted link; else not offered.
- Each name once in a chain, at most 32 cards. One that cannot be fetched is skipped, and why is said at the end.
- Its own dependencies join the chain.
- **Cancel** goes on to the next card. The add-on stays installed, and waits (below). Looking at another link ends the
  chain.

An update the check finds (auto-update, **Update** on a row) opens no cards: the row says what is missing, and the
add-on's card (its link again) offers it.

**Running.** An add-on whose `requires` are not met does not start:

- A required add-on must be running (as a script or a compiled plugin, by name) and, when the record names a version,
  installed by the manager at that version or later. A copy put in by hand has no version: it meets a record without
  one.
- An add-on it requires that is switched off does not count as running: it waits, and the chat says it is "switched off
  in Add-ons".
- One refused waits. The chat says why once (`[Lua] app waits: it needs buffcore, which is not running`, or `[Plugin]
  ...`), and again whenever the player starts it by name. As soon as what it waits for runs, the server's and the
  player's rules are applied again, and it starts if they let it: the order in which the rules start things does not
  matter, nor whether a script needs a plugin or a plugin a script.
- One whose required add-on stops (unloaded, stopped, refused by a new rule) is stopped too (`[Add-ons] app stops: it
  needs buffcore, which is not running`), and the ones that need it in turn. One the server requires stays, as
  NativePlugins and the script host keep it.
- A `wants` never holds anything back. The add-on asks at run time: `mq.addon('mapmarks')` in a script, the host's
  `addon_version` in a plugin (docs/plugins.md). Each gives the version of the add-on of that name that runs now
  (`""` for one put in by hand), or nil / 0 when none runs.
- Nothing here grants anything: what the dependency may do is its own, and the rules still decide whether either may
  run on this server.

**My add-ons.** A row says what its add-on still needs ("It needs buffcore 1.2.0 or later, and does not start until
it is"; "installed, but switched off in Add-ons" for one that is off) and what needs it ("Needed by app: they stop without
it"), so the player sees it before a removal.

A loop of `requires` never starts: each waits for the other.

## UI packs

A `kind ui` addon installs interfaces under `ui-addons/<addon>/ui/<pack>/ui.ini` in the Hailstone data folder.

- They appear in **Interface** after installation; they do not use `/lua run`, Script Autorun or a script entrypoint.
- Each interface has the stable ID `addon.<addon>.<pack>`. Built-in IDs are unchanged.
- Addon and pack names use letters, digits, underscores or hyphens, beginning with a letter or digit.

**What an interface may do:** draw the game's windows and act in the game as the player does (casting, moving items,
speaking, targeting), as the built-in ones do. It does not get what only `ui/modern` and `ui/gamepad` get:

- The login and server select screens are drawn by the built-in interface under it (its base, else Modern), so it
  never sees the typed or saved password, nor the add-on manager's installs, removals and approvals.
- It cannot answer the server's compiled-plugin question, which the client draws itself.
- It is not the player in the in-game browser: its pages are public sites only, in tabs and a cookie folder of their
  own, and it cannot see or run code in the player's tabs (docs/browser.md "Who may open pages").

An interface put in `ui/` by hand is treated the same way; the install card says so. Same-kind updates keep it, and an
addon cannot change its kind in place.

#### What a UI package holds

A UI manifest uses `package any`. `caps` may be absent or `caps none`; it does not limit the full-interface trust.

- Archives contain one or more `ui/<pack>/ui.ini` entries, optional presentation Lua/assets below those folders, and
  optional top-level license/readme notices. No programs or root-level startup script.
- Lua is compiled as text during installation and runs only through the selected interface's presentation lifecycle.
- ZIP path, case-collision, CRC and Lua size checks apply. Nested directories must use consistent spelling and cannot
  also name a file, so a bundle behaves the same on case-sensitive and case-insensitive filesystems.
- UI bundles are limited to 4,096 files and 64 MiB unpacked.
- Updates and removal keep files the addon did not own, and use the transactional journal and pinned signing keys.

An interface can ship raster artwork under its UI folder, such as `ui/<pack>/assets/atlas.png`. API 1.7's
`hs.UI.assets.InterfaceImage("assets/atlas.png")` searches the selected interface and its approved bases. It
accepts DDS, TGA, PNG, BMP and JPEG. Use paths with the package's exact spelling and check
`hs.UI.Supports("assets", "InterfaceImage")` on older hosts. Cached images are specific to their resolved package
files. The lookup rejects paths to unapproved add-ons or links outside approved UI folders.

#### Local presentation data

Player-derived presentation modules live outside the managed files, under `ui-data/<stable-interface-id>/` in the
data folder.

- Interfaces import them with `hs.UI.interfaces.LoadData`; only selected and approved base IDs are searched.
- They are shared, non-secret styles/layouts, not credentials or private settings.
- Core and add-on updates keep them, and removing the add-on leaves them for a later reinstall.
- Portable UI packages contain the original presentation code and metadata. Local presentation data is managed separately.

Build a UI package with:

```sh
python tools/make_addon.py --name my-interface --kind ui --version 1.0.0 \
    --dir path/to/package --out release/
```

Use `base=builtin:modern` to inherit the built-in Modern interface, or an installed qualified interface ID for a
cross-addon base. A missing runtime or game source is reported separately from installation; installing metadata does
not supply missing game resources.

## Animation packs

A `kind animation` add-on installs an animation pack into `animations/<name>/` in the data folder, beside the packs a
player puts there by hand. It is then one of the choices of **Animation pack** in Options
(docs/research/animation-packs.md). Nothing of it runs: it is a model's clips and the rules that play them.

#### What an animation package holds

- At its top, and nowhere else: each model's clips, `<CODE>.glb` or sealed `<CODE>.hsglb`; each model's manifest,
  `<CODE>.ini`; the pack's `pack.ini`; and optional notices (`LICENSE`, `LICENSE.md`, `NOTICE`, `NOTICE.md`,
  `README.md`). At least one clip file. Model codes use uppercase ASCII letters, digits and underscores.
  Keep extensions lowercase so the names match the loader on case-sensitive filesystems.
- `package any`; `caps` absent or `none`.
- At most 4,096 files and 1 GiB unpacked (the 28 Luclin models' clips are about 170 MB).
- An update replaces the pack's files and keeps any the player added. The models already built read the packs
  again once it is in place, as a change of **Animation pack** does.

#### Sealed packs

A creator may seal a pack's clips so they cannot simply be copied out of the folder into other software. **It keeps
honest people honest, and no more**: Hailstone is open source and opens the files in memory, so anyone set on the
`.glb` files can have them. Say so to whoever the seal is for.

- `<CODE>.hsglb` is the model's `.glb`, compressed with zlib and then encrypted with XChaCha20-Poly1305 under the
  pack's key (`core/pack_seal.h`). The model's code is checked with it, so a file renamed to another model's does not
  open.
- The key is the manifest's `pack_key`. The install keeps it in the add-on's record in `addons/installed.txt`,
  never in the pack's folder, so a copy of the folder does not play elsewhere. A package that holds sealed clips
  without a `pack_key` in its manifest is refused.
- A sealed file without its key, with the wrong key or damaged is skipped and logged, and the model plays the
  game's clips (or the next pack's).
- A plain `<CODE>.glb` beside a sealed `<CODE>.hsglb` wins: a creator can lay the file they are working on over an
  installed pack and see it at once (`/debug_anipack reload`).
- The manifests (`.ini`) stay plain text, so players can still tune a pack's speeds and rules.

Making one: work with plain `.glb` files, then seal a copy for the release. `tools/make_animation_addon.py` does it
all in one go: it makes the pack's key the first time (in `~/hailstone-keys`; the signing key `author.key` only with
`--new-key`, as `make_addon_simple.py`), seals, packages, signs, checks the
signature, and with `--install <Hailstone folder>` installs the result to try (`hailstone_addon_install_local`).
Keep `--keys`, `--pack` and `--out` in separate folders, with none inside another. The tool clears old release
and sealed output directories. The name `author` is reserved for the signing key when sealing a pack.
Run from the repository's `tools` folder. The release is made in `hailstone-release/<name>` in the user's home folder
unless `--out` names another folder, and the script prints where it went. On
Windows (PowerShell, `C:\projects\EQ\hailstone-client`, a Visual Studio build):

```powershell
python .\make_animation_addon.py --pack C:\projects\EQ\hailstone-client\build\x64\hailstone\animations\mypack `
    --name mypack --version 1.0.0 --author "Your Name" --description "Combat and travel animations." `
    --install C:\projects\EQ\hailstone-client\build\x64\hailstone
```

On Linux (`~/projects/EQ/hailstone-client`, a Ninja build in `build/`, whose dev tree is `build/hailstone`):

```sh
python3 make_animation_addon.py --pack ~/projects/EQ/hailstone-client/build/hailstone/animations/mypack \
    --name mypack --version 1.0.0 --author "Your Name" --description "Combat and travel animations." \
    --install ~/projects/EQ/hailstone-client/build/hailstone
```

The script takes `hailstone_sign` and `hailstone_addon_install_local` from the checkout it is run from (`build/`, or
`build/x64/Release` and the like on Windows). If the build is in another folder, point `--bin` at it, for example
`--bin ~/other-checkout/build`.

`--author` and `--description` are optional (one line each, at most 200 bytes): the Add-ons screen shows them and
the install records them in `installed.txt`. The output folder gets `release/`, the zip and the manifest: upload both to the add-on's GitHub release. The sealed files are
made in a temporary folder and deleted once they are in the zip. Leave out
`--install` to make the release files alone.

The steps it runs, by hand:

```sh
build/hailstone_sign pack-key mypack.key                        # once a pack; keep it with the pack's sources
build/hailstone_sign seal-pack mypack.key animations/mypack sealed/mypack
python tools/make_addon.py --name mypack --kind animation --version 1.0.0 --pack-key mypack.key \
    --dir sealed/mypack --out release/
```

`seal-pack` seals each `.glb` into `<CODE>.hsglb` and copies the `.ini` files and notices; it prints the
`pack_key` line, which `make_addon.py --pack-key` writes into the manifest (sign it as any other). Each release of a
pack is sealed with the same key; a new key works too, since each version's manifest carries its own.

A pack with nothing to hide leaves out `--pack-key` and ships its `.glb` files as they are.

## Character select scenes

A `kind scene` add-on installs a scene for character select and creation into `select-scenes/<name>/` in the data
folder. It is then one of the choices of **Character select scene** in Options and under More options on the login
screen (`display.select_scene`). The picked one also shows on the login screen with `login.show_character` on. Nothing
of it runs. A Hailstone without this kind refuses the manifest, so give `min_client` the first release that has it.

#### What a scene package holds

- At its top, and nowhere else: `scene.txt`, the `.glb` models it names, their `.dds` textures, and optional notices
  (`LICENSE`, `LICENSE.md`, `NOTICE`, `NOTICE.md`, `README.md`). File names in lower case.
- `package any`; `caps` absent or `none`.
- At most 256 MiB unpacked, 64 MiB a file, and 8 million triangles drawn, each placed model's counted.
- The name is not `hailstone` or `original`, which the setting uses.
- The install loads the scene, as character select does: one with a missing, malformed or undecodable file is refused.

If a chosen scene is later missing or does not load, character select shows Hailstone's own.

#### Making one

Work in a folder of your own in `select-scenes/`: the client lists it without an install. `scenes/select/` beside the
binary, the scene that ships, is a complete example.

- **`scene.txt`** has a line an item: models, what their materials are, flames, lights, the hour, the sky and the fog.
  `src/assets/client_scene.h` describes each line. A minimal one:

  ```
  scene harbour.glb
  material planks bump planks_n.dds
  light 6 4 8 1 0.7 0.4 40
  hour 19
  sky 1
  fog 60 70 90 200 1500
  ```

- **The character** stands at 0, 0, and the camera is the original's: it does not move with the scene. Z is up and a
  character is about 6 units high. Put a solid floor at height 0 under the character.
- **Models** are binary glTF 2.0. A material's texture is named in the `.glb` and lies beside it as a `.dds`.
- **Normal maps** need three channels (BC1/DXT1). A two-channel one (BC5) turns the surface inside out.
- **Looking at it**: pick it in Options at character select, or run the viewer with
  `--zone hailstone_select_<name>` (docs/graphics.md "Character select scene").
- **Rights**: ship only models and textures you may share, never the game's.

```sh
python tools/make_addon.py --name harbour --kind scene --version 1.0.0 --dir select-scenes/harbour --out release/
```

`tools/make_addon_simple.py` packages, signs and tries it in one go (For authors, below).

## GitHub only

Only `github.com` links are taken. A download may end only on GitHub's own hosts, whatever redirects it took:

- `github.com`
- `raw.githubusercontent.com`
- `codeload.github.com`
- `objects.githubusercontent.com`
- `release-assets.githubusercontent.com`

The final address is checked before any of the body is used (libcurl's effective URL, WinHTTP's
`WINHTTP_OPTION_URL`, in a browser the address the gateway names: docs/web.md "Downloads"), and also when there is no body: an empty answer off those hosts is a failure. The hosts are in
one place, the link parser `core/addon_source.h`.

## Capabilities: the manifest's `caps` are a ceiling

The player's own scripts and plugins get every capability on a server without a `hailstone.cfg`, and the server's
`player_caps` under one (docs/plugins.md). An add-on the manager installed gets no more than its manifest declared
and the player accepted on its card:

> what the add-on gets = what the server allows ∩ what its manifest declared

| The server | A script declaring `read,ui` gets |
|---|---|
| no `hailstone.cfg` | `read,ui` (a script put in by hand: everything) |
| `player_caps = read,ui,actions` | `read,ui` |
| `player_caps = read` | `read` |

A script that goes past them gets the usual message (`[MQ] buffs: /tell needs the 'chat' permission`). One without
`login` does not run before the zone-in, whatever the server allows.

- **An update that asks for more** is not installed by itself: its row lists what it adds, and **Approve and update**
  takes it. One that asks for less lowers the ceiling.
- **The approval is for what the row showed.** The manifest is fetched again on the click; if it now asks for more or
  is another version, nothing is taken, the message says to review it again, and the row shows the new request.
- **Its windows** (a script's `ui/<pack>/`) run under the same ceiling (docs/plugins.md "Plugin windows"). `read,ui`
  lets them draw and read, not speak, act or start scripts, and never reach the login screen's password.
- **Its modules** serve only scripts that may do no more than they may: a full script's `require` refuses an add-on's
  module (docs/plugins.md "The `mq` module"), so naming a module after a common library gains nothing.
- **For scripts this is real protection:** everything a Lua script does goes through the client.
- **For compiled plugins it is a declaration,** not a sandbox: the ceiling limits the host table, but native code can
  call the system directly. The card says so.
- **The ceiling is on the files' hashes** (from `addons/installed.txt`, at start and after each change): a script's Lua
  files and a plugin's library. A file the player changes gets the rules of a file put in by hand.
- **A record that cannot be read fails closed.** See below.
- **The server's own** keep every capability, also when an add-on ships the same bytes.

#### A record that cannot be read

- `installed.txt` is written with a copy, `installed.bak.txt`. A record lost or unreadable in it is taken from the
  copy, and at the next start a lost or damaged `installed.txt` is rewritten from it.
- An add-on still named but whose record neither file has whole gets no capabilities: each Lua file of its folder and
  each library at its top gets a ceiling of nothing, and the log says so.
- A newer Hailstone's `installed.txt` (another `hailstone-addons <n>` header, after an update was rolled back) is read
  from its `addon <name> <kind>` lines the same way, and never written over.
- While any add-on does not read, nothing is installed, updated or removed (the message says why). The player puts
  the file right, or takes it out with those add-ons' folders.
- A registry lost with its copy cannot be told from none; its add-ons' files are then the player's own.

## What is checked

Everything is checked before anything is written; any failure refuses the whole install.

| Check | |
|---|---|
| The manifest | a strict parse within 64 KiB; the parser is in the libFuzzer zip target and the random-input tests |
| The capabilities | each word one this Hailstone knows, and at least one (`plugin::parse_caps_strict`); a tool, an upscaler or a hosted add-on none |
| The name | not another add-on's, not already in `scripts/lua/` or `plugins/`; see the note below |
| The client | `min_client` against `release_version()`; a plugin, a tool or an upscaler needs a package for `update_platform()` |
| The signature | unsigned add-ons are refused when `addons.allow_unsigned` is off |
| The package | its size and SHA-256 against the manifest (a larger download is cut off at once); the manifest's size at most what the kind may unpack to plus 16 MiB for the zip's headers, so a manifest cannot fill the disk |
| The zip | `core/zip_read`: names that stay in the folder, the zip-bomb cut-off, CRC-32; at most 4096 files and 64 MiB (a script) or 512 MiB (a plugin, a tool or an upscaler) unpacked; no two names that differ only in case |
| What it holds | what a server may send into the same folder; see the note below |
| The Lua | every `.lua` compiles as text (`luaL_loadbufferx(..., "t")`, not run): syntax errors and precompiled chunks are refused at the install |
| The library | its header (ELF, PE or Mach-O, a universal file too, or a WebAssembly side module; `core/binary_header.h`) is a shared library for this platform's system and architecture. Never loaded at the install; its ABI is checked at load |
| A hosted add-on's libraries | each sorted by its header: a .NET assembly of IL alone (`core/binary_header.h` `managed`) where the host's slot takes managed code; anything else where it takes native code, from this platform's own package, a library for this platform. Never loaded at the install |
| A plugin's bundled libraries | as a hosted add-on's, against its `bundles` record ("A plugin's own runtime") |
| A hosted add-on's host | installed by the manager, at least the version its `host` record names, offering its slot (`hosted_addon_problem`) |
| A tool's program | its header is a program for this platform (ELF `ET_EXEC` or `ET_DYN`; a PE executable image that is not a DLL; a Mach-O `MH_EXECUTE`). Never run at the install |

**The name.** Not another add-on's (any case), nor a folder or file already in `scripts/lua/` or `plugins/` (by hand or
with Hailstone), whichever kind the add-on is: a script never takes a plugin's name, nor a plugin a script's, since the
player would not tell their windows apart. A `plugins/<name>/` that holds no
library (only a plugin's leftover settings) is not taken: the install goes in beside those files, and any of them the
package replaces is kept aside (see Files).

**What it holds.** No programs but a plugin's library, Lua only in a script or in a plugin's `ui/`, no hidden or
device names.

- A script has `init.lua` at its top.
- A plugin has exactly one library at its top, named after it (`<name>.so`, `lib<name>.so` ...), and other libraries
  only in the folders its `bundles` records name.
- A tool: see Tools (names shaped as the server's files, `net::is_safe_file_path_shape`).
- An upscaler: see Upscalers (the same shape).

### Signatures

An add-on's manifest may carry its author's key and a signature. The key is pinned at the first install.

- An update not signed with the pinned key (another key, or none) is refused. The row says so, and neither
  auto-update nor Update gets past it. Installing again from a link is refused the same way.
- To trust a new key, the player removes the add-on and installs it again.
- An unsigned add-on that becomes signed takes the key from then on.

The signature proves each version comes from whoever holds the key, not merely whoever can push to the repository.

## Files (docs/layout.md)

```
addons/
  installed.txt   each add-on: name, kind, source, version, the caps accepted, its key, auto-update (`autoupdate 0|1`), author,
                  description, notes, its `InGame.cfg` lines and where they were added, its TLO lists, its `requires` and `wants` as the manifest gave them, an
                  animation pack's `pack_key`, and every file it put in with its size and SHA-256. `kept_removal` is the hash of a declined reason.
  installed.bak.txt installed.txt's copy, written with it (a lost or damaged record is read from it)
  checked.txt     when the latest completed startup or manual scan started (addons.check_hours)
  index.txt       the add-on index as last fetched (Suggested add-ons); index-checked.txt, when
  catalog.txt     the store's manifests as last fetched, raw so their signatures are checked again, and when the
                  last full fetch ended (Finding add-ons)
  download/       packages, by their SHA-256; each goes once it is installed
  new/<name>/     a package unpacked and checked, before anything moves; a hand-placed add-on being removed is moved
                  here as `.deleted-<n>` and deleted; what is left when a delete fails is emptied at the next start
  previous/<name>/ what an install or a removal is moving out, until it has finished
  journal.txt     an install's or a removal's moves, one a line, and a line once installed.txt is saved
  installed.prev.txt installed.txt as it was before an install or a removal rewrote it, until that has finished
  kept-<time>/    what an undo found in previous/ that the journal did not name, and in kept-<time>/<name>/ the
                  player's files an install replaced (never removed by the client)
  install.lock    held by the one Hailstone that unpacks, installs, removes or records add-ons in this folder
scripts/lua/<name>/ an installed script
plugins/<name>/   an installed plugin
tools/<name>/     an installed tool (its program, its libraries, its data)
upscalers/<name>/ an installed upscaler (its provider, the libraries it loads, their notices)
ui-addons/<addon>/ an installed interface add-on (its ui/<pack>/ folders, UI packs above)
plugins/<host>/<slot>/<name>/ an installed hosted add-on (Hosted add-ons above), in its host plugin's folder
animations/<name>/ an installed animation pack (Animation packs above), beside the player's own packs
select-scenes/<name>/ an installed scene (Character select scenes above), beside the player's own
```

- **An update replaces only the files the add-on shipped,** and takes out those the newer version no longer ships.
  The player's other files there stay (a plugin's settings beside it, `host->config_dir`; notes), as do empty folders
  other than those the update emptied or where a file now goes. A folder that still holds the player's files stops the
  update.
- **A file the add-on did not put there is never removed.** When an install or an update ships a file of the same
  name as one already in the folder that no earlier version of the add-on shipped (a hand install's `MQ2Foo.ini`, say),
  the add-on's file goes in and the player's is moved to `addons/kept-<time>/<name>/`, with a warning in the log.
- **A removal** takes out the add-on's files and record. The player's files stay; the folder goes once empty.
- **A cut-off install or removal** (the client died between moves) is undone at the next start from the journal.
- **One Hailstone at a time** unpacks, installs, removes or writes `installed.txt` in a folder: each takes
  `addons/install.lock` (`lock_addons`, released when the process ends). Two windows started on their own would
  otherwise undo each other's journal at start, empty each other's `new/`, or write `installed.txt` from an older read
  and lose a line (a lost line makes that add-on's files hand-installed ones, with every capability on a server
  without `hailstone.cfg`). The lock is also not given when a folder on its path is writable by other users (see
  Start and rollback in `docs/updater.md`). While another process holds it:
  - the start leaves the journal, `new/` and `previous/` alone (that install is under way, not cut off); a later
    start looks again;
  - what is downloaded stays staged, and the login screen installs it once the lock is free;
  - a download's unpacking, a removal and a change of the auto-update or enable switch fail with a message, to be
    tried again.

  Within one process the hold is shared: its add-on thread may unpack one add-on while the login screen installs
  another, as before.
- **The core updater** (docs/updater.md) never writes `addons/`. It skips its optional plugin package for a folder an
  add-on installed (checked at download and again at install). `scripts/`, `tools/`, `upscalers/` and `ui-addons/`
  are the player's to it already.
  Its `core` package's files in such a plugin folder are left out of the install, and those it shipped there before
  are not taken out.

#### Undoing a cut-off install

- `installed.txt` is saved as `installed.prev.txt` before it is rewritten and put back with the old files, so the list
  matches the disk. One that wrote `done` is left as it is.
- Each journal line is flushed before the move it names (write-ahead). The lines go in two batches of one synced
  write each, the old files' moves out and then the new files' moves in; every place a batch moves to is checked free
  before its lines are written, so a line for a move a cut-off install never made finds nothing there and the undo
  skips it.
- Each move is on the disk before the next, and
  each unpacked file is flushed before it moves: a power cut leaves no empty file and no moved file without its line.
- The first batch moves the player's own files straight to `kept-<time>/<name>/`. An unfinished install puts
  them back from there. A completed install leaves them in that backup.
- Older installs could leave the only copy in `previous/` even with a finished or missing journal. Startup and
  rollback move any remaining files aside under `kept-<time>/`. If that fails, the files stay in place and the
  next install or removal must preserve them before it can proceed.

## Settings (`hailstone.ini`)

| Key | Default | |
|---|---|---|
| `addons.check` | 1 | check every managed add-on at start for updates and removal requests |
| `addons.check_hours` | 6 | at most this often (0: every start) |
| `addons.allow_unsigned` | 1 | install add-ons whose manifest is not signed (the card says so) |
| `addons.suggest` | 1 | suggest the add-ons of the servers you log in to (Suggested add-ons); the index is still fetched, for the store |
| `addons.index` | the build's (CMake `HAILSTONE_ADDON_INDEX`) | the add-on index's address, on GitHub's hosts; signed with the release key all the same |
| `addons.suggest_never.<profile>` | | the suggestions put away for good on that server, `owner/repo` with `\|` between |

Nothing is fetched when the system has no HTTPS (Linux and macOS without libcurl) or on test runs (`--frames`,
`--bench`, `--screenshot`); the list still shows what is installed, a removal works, and the ceilings apply. The
client sends nothing but the `Hailstone/<version>` User-Agent (from a browser the gateway asks, as `Hailstone`).

For screenshots: `test.login=addons` in `ui/settings/<pack>.txt` (in the Hailstone folder) opens the panel as the
login screen first appears. In the Modern pack `test.addontab=store` (or `mine`) picks its tab.

## Code

| | |
|---|---|
| `core/addon_manifest.*` | the manifest |
| `core/addon_dependency.*` | `requires` and `wants`: the records, and what is unmet against what is installed |
| `app/addon_dependency_gate.*` | while the client runs: what waits for a dependency, what stops with one, `mq.addon` / `addon_version` |
| `app/addon_hosted.*` | while the client runs: whether a host may load a hosted add-on (`hosted_addon_status`), and which it says run (`hosted_addon_running`) |
| `core/addon_source.*` | GitHub links, the manifest's addresses, the hosts a download may end on |
| `core/binary_header.*` | a library's or a program's format and architecture, and whether it is a .NET assembly of IL alone |
| `core/addon_index.*` | the add-on index and which of its add-ons a login's worlds are for |
| `app/addon_suggest.*` | which suggestions the player sees, and the ones put away |
| `app/addon_manual_remove.*` | removing a hand-placed script, plugin or upscaler: what is refused, and the delete |
| `app/client_app_addons.cpp` | the login notification for pending updates and removal requests, with `addonReviewPending`, `addonDismissPending` and `addonKeep` actions |
| `app/addon_install.*` | what a package may hold, the Lua and library checks, `installed.txt`, the journaled install and removal, the ceilings |
| `app/addon_cfg.*` | the `InGame.cfg` lines: where one can go, whether it runs there, adding it and taking it out |
| `app/addon_manager.*` | the worker: fetch, check, download, unpack; `install_ready` on the main thread; the store's manifests (`browse`); the server's and the hand-installed lists |
| `app/addon_fetch.*` | fetching several manifests at once, on a few threads including the caller |
| `app/addon_catalog_cache.*` | the store's kept manifests and fetch time, as text (`addons/catalog.txt`) |
| `app/addon_requirements.*`, `app/addon_upscaler_policy.*` | the opted-in server add-on policy's entry check, and its check of the running upscaler (docs/plugins.md "Opt-in add-on policies") |
| `app/client_app_addons.cpp`, `app/client_app_addon_upscaler.cpp` | the client's part: the view, the actions, when files may move, starting a tool (`start_addon_tool`), whether the running upscaler meets the server's policy |
| `plugin/policy.*` | `Ceiling`, `parse_caps_strict`, `caps_described` |
| `app/lua_ui_pregame.cpp` | `view.addons`, `hs.LoginSet("addonLink" \| "addonsOpen")`, `hs.LoginDo("addonInspect" \| "addonInstall" \| "addonCancel" \| "addonUpdate" \| "addonRemove" \| "addonAuto" \| "addonFolder" \| "addonPage" \| "addonCheck" \| "addonRevoke" \| "addonAskAgain" \| "addonSuggestLook" \| "addonSuggestLater" \| "addonSuggestNever" \| "addonBrowse" \| "addonStoreLook" \| "addonStart" \| "addonEnabled" \| "addonCfgAsk" \| "addonCfgAdd" \| "addonCfgNo")`, `view.addons.cfgAsk`, `view.addons.suggestions`, `view.addons.store`; `hs.ServerSelect().addonHint` |
| `ui/modern/login.lua`, `ui/modern/lib/addons_screen.lua`, `ui/modern/lib/addons_details.lua`, `ui/gamepad/login.lua`, `src/ui/dev_screens.cpp` | the panel (the Modern card is `addons_screen.lua` with its details in `addons_details.lua`), and the suggestions under the login card |
| `ui/modern/serverselect.lua`, `ui/gamepad/serverselect.lua` | the server select's line about a suggested add-on |

A plugin's windows get none of this: `hs.LoginScreen` is nil for them, as for every pre-game screen, so a plugin
cannot install another.

## Tests and what is not checked

Tests: `tests/addon_*_test.cpp` (manifest, dependencies, install, manager against GitHub in memory, index and store,
upscaler, tool, hosted, requirements, upscaler policy), `tests/test_make_addon_*.py`, plus `tests/plugin_policy_test.cpp`, `tests/lua_ui_pregame_test.cpp`,
`tests/ui_pack_windows*_test.cpp` and `tests/dev_ui_test.cpp`.

Not checked yet:

- **The real GitHub.** Fetching from a real public repository, through GitHub's redirects to its asset hosts, has not
  been tried.
- **Windows.** The WinHTTP final-address check only compiles; it has not run.
- **The store live.** Checked against GitHub in memory and drawn in tests; it has not listed the real index.
- **Suggested add-ons live.** Checked in memory and drawn in tests; a first login to a real server that lists a
  suggested world has not been tried.
- **macOS.** No plugin add-on has been installed there.
- **Hosted add-ons live.** E3 was installed on Windows and ran in HSMono. Updating and removing a hosted add-on are
  checked on disk only, with made-up assemblies.
- **InGame.cfg lines live.** E3 was installed on Windows, the login screen asked where its line goes, and adding it
  for every character and for one character both worked. The world entry in the log ran a server's own `InGame.cfg`
  instead, so an added line has not been seen running. A line for one server, an update that changes the line, and Remove
  taking it out are checked on disk in tests only.
- **Dependencies live.** The records, the cards one after another and the waiting are checked in memory and with the
  test hosts; no add-on with a `requires` has been released or installed from GitHub yet.
