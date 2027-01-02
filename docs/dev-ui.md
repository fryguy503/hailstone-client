# Developer UI

Lua interfaces (Modern and Gamepad) use the versioned, modular `hs.UI` contract for game data and actions. See
[UI API](ui-api.md) for feature discovery, pack inheritance and the author workflow, and
[UI API Reference](ui-api-reference.md) for every canonical method. Flat host bindings are also under `hs`.

`ui.WindowFlags` exposes all 23 public window flags of the pinned Dear ImGui, including `HorizontalScrollbar`,
`AlwaysVerticalScrollbar` and `AlwaysHorizontalScrollbar`, with Dear ImGui's values in ordinary and child windows.
Internal and obsolete flags are not exported; use the window, popup or child functions for those scopes.

When a Lua table uses `ui.TableFlags.SizingStretchProp`, new columns start at ImGui's minimum width
until it measures their contents. Columns with existing width measurements keep them.

The client uses [Dear ImGui](https://github.com/ocornut/imgui) (v1.93.0, fetched by `cmake/Dependencies.cmake`) for a minimal developer UI: log in, pick a server and a character, see basic in-game information. The Lua windows below replace it for play.

## Pieces

- `src/ui/imgui_layer.{h,cpp}`: the ImGui context and the SDL3 and Vulkan backends (our volk loader, dynamic rendering, recorded inside the colour + depth rendering `VkContext::begin_frame` started). Fonts follow the display's content scale: Liberation Sans or another common system font, else ImGui's built-in one.
  The font atlas includes Latin and Unicode General Punctuation for both chat layouts. A face missing a curly quote
  draws the corresponding straight quote glyph. The displayed glyph choice leaves the original chat text intact for
  copying and logging.
- `src/ui/dev_screens.{h,cpp}`: the screens. Each takes a view model and returns the player's action; none does networking:
  - `login_screen`
  - `server_select_screen`
  - `character_select_screen`
  - `loading_screen`
  - `in_game_overlay`: info panel, chat and spawn list
- `src/ui/spell_windows.{h,cpp}`: the spell gem bar, cast bar, spell book, buff and song windows and the target's buffs, with icons from the game's `spells0N.tga` sheets (A_SpellIcons: 40 × 40 cells, 6 per row, 36 per sheet). `src/app/spell_ui.{h,cpp}` builds their view models from `net::GameConnection` each frame.
- `src/game/eq_names.{h,cpp}`: race and class names. Multiclass characters show as `SHD/CLR/WIZ`.
- `src/core/config.{h,cpp}` and `src/platform/paths.{h,cpp}`: the `key=value` settings file `hailstone.ini` in the Hailstone folder beside the binary (or `~/.config/hailstone`, `%APPDATA%\hailstone` or `~/Library/Application Support/hailstone` when that is not writable; `docs/layout.md`). It names the last server used (`login.profile`).
- `src/core/server_profile.{h,cpp}`: the saved servers, each a folder `servers/<id>/` with a `server.ini` (name, address, port, username).
  - New, Save and Delete edit them; Login saves the picked one.
  - The username is kept when "Remember username" is ticked. The password never is.
  - The Assets row shows the server's own files folder (`servers/<id>/assets`, Open folder button). Its files replace the asset folder's files of the same name for that server (`GameDir::set_overlay`, applied at Login).
  - The old `login.host`, `login.port` and `login.username` keys become the first saved server.
  - Test logins (`--user` with `--host`/`--port`) use a transient server that is never saved. `--password` is visible in the process list to every user of the computer: use it only for a test account. `--server <id or name>` picks a saved one.
- `src/app/ui_demo.{h,cpp}`: the demo below.

## Demo

```sh
build/hailstone/hailstone --ui-demo login           # start on the login screen
build/hailstone/hailstone --ui-demo game --zone qeynos2 # in-game overlay over the zone viewer
build/hailstone/hailstone --ui-demo hotbar-manager --zone qeynos2 # Modern manager and sample bars in an offline zone
build/hailstone/hailstone --ui-demo buff-song-manager --zone qeynos2 # Modern manager with sample effects
build/hailstone/hailstone --ui-demo buff-song-hud --zone qeynos2 # The same renderer on the zone HUD
build/hailstone/hailstone --ui-demo chars --frames 20 --screenshot chars.png   # to screenshots/chars.png
build/hailstone/hailstone --ui-demo login --ui-scale 1.5 # override the display scale
```

F1 to F7 switch between `login`, `servers`, `chars`, `nochars`, `loading`, `game` and `items` (a fake inventory and corpse). The buttons walk a fake flow (any username and password log in), and typed chat is echoed. `--ui-demo client-chat` and `--ui-demo client-chat-expanded` load the bundled Modern Lua chat window with a sample zone transfer and its notice group closed or open. Use `--zone skyfire --ui-scale 1` to see it over Skyfire.

While the UI has keyboard or mouse focus, the camera ignores that input; holding the right mouse button still turns it.

Text editing, modal dialogs, active keyboard or gamepad controls, and explicit requests (`ui.CaptureKeyboard`) can take the keyboard. A click or drag on a button, slider, title bar or window background leaves the keyboard with the game through mouse release (`ui::keyboard_for_ui`), so held movement keys stay held, as in the original.

## Using it from an app loop

```cpp
ui::ImGuiLayer ui(window, vk);           // after VkContext
while (window.poll_events()) {
    ui.new_frame();
    if (auto a = ui::login_screen(login_view); a == ui::LoginAction::Submit) { /* start login */ }
    auto f = vk.begin_frame(clear);
    if (!f) { ui.end_frame_without_render(); continue; }
    /* draw the world */
    ui.render(*f);                       // last, before end_frame
    vk.end_frame(*f);
}
```

### Modern chat tabs

Use the magnifying glass next to the fold button or right-click the chat output and choose **Search chat...**.
In **Chat Window Manager → Chat-wide settings**, clear **Show search button** to give the space back to
the tabs in every window. This setting starts on for each character. The right-click command and an open
search stay available when the button is hidden. **Undo** restores the previous setting.

The search field is separate from the draft. Type a word, phrase, or speaker name to see matching lines across
all open tabs, including detached windows, newest first. Results show the tab, time when available, and matching
text. Searching leaves unread indicators alone. **Ctrl+F** still opens Find.

Click a result or press Enter to select its tab and highlight the line in context. A hit in a collapsed group
opens it. Up and Down change the selection in the list and step between matches in context. The arrows beside
the count page through a long list. **Results** returns to the list. **Back to live** resumes following the
newest line. Closing the search bar while reading a match leaves **Back to live** available.

Search uses the character's retained lines, including restored history, up to 1,000 entries per tab. It skips
cleared lines and closed tabs and never scans log files. Matching is literal, ignoring ASCII case. The native
view keeps message identifiers and sends only the requested page to Lua. The chat frame resolves a jump against
the current tab and the wrapped row heights, so new messages do not change which line a result points to.

For a reproducible preview, use `--ui-demo client-chat-search` for the list, `--ui-demo client-chat-jump` for
a selected match or `--ui-demo client-chat-settings` to try the checkbox. All three use the Modern pack and
a sample conversation. Add `--zone skyfire --ui-scale 1` to see the window in a zone.

Open **EQ → UI Managers → Chat Window Manager**, choose it by right-clicking a chat tab or the chat output, or enter
`/chatmanager`. In the Gamepad pack `/chatmanager` opens its Chat Settings window, which edits the same settings
([gamepad.md, Gamepad windows](gamepad.md#gamepad-windows)).
**Filters** opens with a card for each tab, grouped by chat window. The **Filter library** shows the current
destination of each message type, including joined channels. Search by name or phrase such as “too far away”.
Drag a filter from the library or another card onto a tab, or click it and choose a destination. **+ Add filter**
starts with the destination. **+ more** lists the other filters in that tab. The × on a filter returns it to the
main tab. Each route has one destination. Changes take effect immediately. **Undo** can reverse moves while the
manager stays open.

Use the arrow beside **Filters** to switch between **Drag & drop**, **Routing grid** and **Batch assign**.
The grid lets you pick a tab for each row. In Batch assign, check filters or choose a quick pick, select a
destination and review the moves before confirming. A batch is one edit and one Undo.

Choose **Windows** or click a window name on the filter board. The selector lists each window by name and
slot. Set the **font face**, **font size**, timestamps, scrollbar and unread highlight or color for all tabs
currently in that window. **Mixed** means the tabs differ. Changing one setting leaves the others alone.
For example, changing the font size keeps each tab's face and timestamps. Font sizes include the style number
used by `/chatfontsize` and mark bold styles. As in RoF2, styles 8 through 10 reset to style 3 on tabs other
than Main Chat at login.

**Tab label size** changes the strip separately. Each window also has controls for its name, position lock,
collapse, scale, opacity and idle fading. **Reset size** clears the saved dimensions and scale.
**Reset position** returns the window to its default location.

Under **Individual tabs**, choose **Appearance** to override a single tab and preview the text, or open its
filters, formatting or tab settings. Editing a background tab leaves it unread. A moved tab keeps its settings.
On the filter board, select a tab name to see all its filters. Choose **Tab settings** there for formatting,
appearance and placement. **Visibility** controls which messages you see
and shares the settings in **Options → Chat & Social → Chat Filters**. **Text filters** edits the `/filter name`
list shared by all characters. **Chat-wide settings** includes **Use Tell Windows**, **Chat bubbles** and hit
reports. Set melee or spell reports in bulk, or expand **Individual hit modes…** to set each report type.

**Formatting** offers an opt-in player level, abbreviated or full class label, class-colored names, local name
mentions, channel labels, and timestamp formats and color. It starts with the existing chat format. The preview
uses sample messages and **Try compact format** applies its settings to the selected tab immediately. Player details
use the current local character, live player spawns, and available roster data. An unknown speaker keeps their
ordinary name and color. Reformatting uses the message's structured fields where available. Incoming routing and
shared text filters use the original message.

Class-colored names use the [Class Colors palette](#class-colors).

The editor's Lua window requests the native settings snapshot by revision only while shown. It reuses the native
records and refreshes its filter and preview lists only when their inputs change. The HUD can keep the editor
between updates. The actual chat rendering uses the standard path until a tab enables an optional format.

After changing zones, routine Lua and compiled plug-in lifecycle notices appear in a gold **Client System Messages [n]** row in the window that receives those system messages. Select the row to expand it, and select it again to collapse it. The initial entry after signing in shows the notices individually. Only stops that a restart cancels go in the row: a script or plug-in the new zone stops and nothing starts again shows its stop notice as a line of its own. Server messages, add-on errors, and manual command responses still appear individually. Add-ons can post groups with their own titles through the Lua module or compiled plug-in SDK.

Right-click any tab or the chat output for the shortcut menu when the interface draws the Chat Window Manager. It
offers the manager, the **Window** layout menu, **Always Chat Here**, reply and tell shortcuts, **Channel**,
**Language**, unread highlight and color, **Use Tell Windows**, and actions to clear or close chat. Use the manager
to create, rename, detach, move, reorder, and combine tabs and windows or change routing, hit modes, and appearance.
An overflow button lists all tabs when the strip fills. For the older menu with **Filters**, **Hit Modes** and
tab management, turn on **Full right-click menus** in the manager. It starts off for each character. Both menus
put **Chat Window Manager** in bright blue at the top. **Preview** opens the main tab's working menu. The …
on a card opens that tab's menu without selecting it.

Moving a tab keeps its filters, output and scroll position. Background tabs flash in their colour every half second
for five seconds, then stay highlighted until selected. Later messages to a tab that is already highlighted do
not start the flash again. The overflow button takes the highlight colour of a hidden
tab during its highlighted phase. **Highlight New Messages** defaults to on in red. Turning it off for a tab leaves
the strip and overflow button visually unchanged when that tab receives new messages. Each tab can hide its
scrollbar. Groups, names, order, selection and tab settings are saved per character. The native model is shared by
the Modern controls, [`hs.UI.chat`](ui-api.md#chat-tabs-and-windows) and [`/chattabs`](commands.md).

Any active UI pack replacement for `Chat1` through `Chat32` suppresses the built-in fallback chat. Chat works
in the remaining frames when moves or combines leave frame 1 empty. The fallback is available when the pack
provides no chat, and `ui.cpp_windows=1` can show it alongside the pack for debugging.

The full `hs.ChatMenu` and interfaces without the manager offer the original menu rows in their stock order, followed
by Hailstone's tab and appearance actions. **Tab label size** in the manager (the full menu's **Tab Font Size**) sets
the frame's tab names, or its name when it has one tab. It ranges from 10 to 30 px in the UI font's face, with 13 by
default. The frame saves the size per character with the Modern layout and in layout profiles (`chat.tabFont.<window>`).
A detached tab's new window starts with that setting. The strip grows to fit sizes above 16 px. Font Size and Font set
the chat text. Window and tab names each take 15 characters, as in CChatWindowManager::InitContextMenu @0x6513c0.

The output's text can be selected with the mouse and copied, a Hailstone addition (`ui/modern/lib/textselect.lua`):
drag to select, double-click for a word, triple-click for the line, Shift+click to extend. A plain click clears it;
a click on a link follows the link, and Alt+drag still moves the frame. Dragging above or below the output scrolls it.
**Ctrl+C** copies while the chat window has the focus and its input does not (the input copies its own text), and the
menu's last row, **Copy**, does the same. The text is what the lines show, timestamps and link names included, one
chat line to a line. The selection follows its lines as new ones arrive, and goes when the tab changes, the window
is cleared or its lines have all scrolled out of the buffer. While a selection exists, the window has the focus and
Ctrl is held, the keys are the UI's, so a Ctrl key bind does not also fire.

Tabs are kept in the character's `UI.ini` `[ChatManager]` beside the original's keys: `ChatWindow<n>_Group` (the
frame, 1..32), `_TabOrder`, `_Highlight` and `_HighlightColor` per chat window, and `ChatGroup<g>_Selected` and
`_Name` per frame. An older file (`ChatWindow<n>_Dock` and `_Up`) loads as it was: a docked window becomes a tab of
its host's frame, the tab that was up selected. Tell tabs are not saved, as in the original.

#### Chat bubbles

Open **Chat Window Manager → Chat-wide settings → Chat bubbles** in Modern. The character's setting starts off,
and the preview works while it is off. **Appearance** controls presets, size, width, background and text colors,
opacity, channel or class coloring, speaker names, level and class badges, and tails. When first enabled, bubbles
show Say from your character and nearby players. Use **Sources → NPC Say dialogue** to also show nearby NPC speech
sent as Say, including regular scripted dialogue. Pets have their own source toggle.

**Behavior** controls one-line truncation, wrapping, hover or click to expand, the maximum lines, height,
message duration, fade, and replacing or stacking two messages from one speaker. Long messages start on one line
with an ellipsis and expand to a maximum of four lines by default. The wrapped line limit ranges from two to six.
**Visibility** sets range, screen count, overlap handling, line of sight from the camera, and whether combat hides
bubbles. The screen limit starts at four, ranges from one to ten, and favors nearby speakers. First-person view
has no visible model for your own speech. Sample scenes in the settings can demonstrate long or busy chat, combat,
and an obstructed speaker. **Replay messages** previews the timing.

The character's `UI.ini` saves these settings in `[ChatBubbles]`. The world renderer takes live speech after
message hooks and shared text filters. It uses the current zone's spawn identity and discards speech on zone exit.
Nameplate switches remain independent. Named NPCs follow the same level and class policy as nameplates. Chat tabs,
logs, and message routing keep their existing behavior.

### Extended chat channels

Channels 57..107 and user colours 355..408 (docs/mechanics.md "Extended chat routing") are Hailstone's, used only
when a server sends those colours. The gamepad pack has no filter menu.

- `hs.ChatFilterGroups()` gives the Filters menu's submenus as `{id, parent, name}` (parent 0 is the Filters menu):
  Chat Channel, Melee and Spells, then Extended (server) and its submenus.
- `hs.ChatFilters(slot)` adds `menu` and `parent` to `id`, `group`, `name` and `on`.
- `hs.ChatSetFilter` takes a channel or a menu's name.
- Each filter menu ends in the original's **ALL** and Hailstone's **Hide All**, for that menu's own channels only.

Channel 108, **Plugins and Scripts** (after System Messages in the Filters menu), takes every line a plugin or Lua
script wrote while its code ran (`mq.print`, `/echo`, `WriteChatf`, the reply of a command it ran), whatever colour it
was written in. It starts on the main window like every channel. A line restored from the chat history goes by its
colour again: the history does not keep who wrote a line.

They are kept as `ChannelMap0..108` in the character's UI ini and `User_1..153` in its `chat.ini`. An older file
(ChannelMap0..56, User_1..99) loads with the new ones on the main window at their defaults.

## Beacon pings

In Modern and Gamepad, **Options → Pings** (or `/ping settings`) controls the character's pings. They are
off until **Enable pings** is ticked, since each call posts a chat line the whole audience sees. Once on, the
defaults show markers, sound and the movable quick bar in a group or raid. The wheel radius starts at 82 pixels
(range 64–120). Pings and the bar are inactive while solo. **Automatic** sends to the raid when raided
and otherwise to the group. Choose **Group** to prefer your subgroup in a raid. When only one audience
is available, the client uses it. Each call posts a readable `[PING]` line to that audience.
Settings Profiles keeps the audience choice per character. It groups the other four preferences under Alerts
and keeps the seven shortcuts local. A saved key takes precedence over a conflicting new default.

- Point at a nameplate, a body or visible ground. Tap **G** for Alert. Hold it for 180 ms to see the wheel, or
  flick immediately. Move more than 12 pixels from the press point and release in the desired direction.
  The wheel sits off to the side. The pointer never has to reach it. Returning to the centre after a flick,
  releasing a stationary hold, right-clicking or pressing Escape cancels. A gamepad binding and
  `/keypress PING_WHEEL` use the same gesture. Losing focus or disconnecting the pad cancels the hold.
- Clockwise from the top, **Ctrl+Shift+1** through **6** send Alert, Assist, Moving here, Low mana, Regroup
  and Camp. Low mana defaults to yourself. The initial pick stays locked during a flick. The current target is
  only a fallback when a world pick misses. Pinging never changes the combat target.
- Drag the quick bar's grip to move it. Click the audience to switch between group and raid when both
  are available. **Hide quick controls** leaves the keyboard shortcuts available.
  Click **Ping** to choose a call and then click its destination. The centre switches aiming modes.
  `/ping`, `/pings` and `/beacon` open the wheel. Follow the command with `alert`, `assist`, `move`, `mana`,
  `regroup` or `camp` and optionally `target`, `self`, `cursor` or `ground`. For example, `/ping assist target`
  uses your selection. Switch audiences with `/ping auto`, `/ping group` or `/ping raid`.
- Calls last seven seconds. A camp stays put until replaced, cleared by its sender with `/ping clear`, or lost
  on leaving the audience or zone. Ignoring a sender also retires their active markers and banner.
  Three calls are allowed in eight seconds per sender. Marker data uses the [zone relay](protocol/session.md)
  where offered. Without the relay, only the readable group or raid chat line goes out.

The live world pass positions markers with nameplates and draws ground rings in spare slots after target,
assist and movement indicators. The controls ask the cached HUD to refresh during a gesture and when a charge
returns. The two Options pages read the same client settings and key list.

## Quest Journal and Quest Tracker

#### The journal

The modern journal (`tasks.lua`) has Active and History pages. Active lists every current task, shared ones included, tracked quests first. The selected quest has Objectives, Description and Rewards:

- Objectives keep the native group/slot order, with every hidden `? ? ?` row and blank separator the task model supplies; no invented steps or dependencies.
- Completed quests keep the native history request.
- Description and reward links use the `TASK_Description` STML handler. Abandon keeps its native confirmation.
- Preview Reward opens the server-owned reward preview when the native task model enables it (read through `hs.ChildState` in both packs); otherwise it stays disabled.

#### Task offers

TaskSelectWnd has Preview Reward in both packs (`TSEL_PreviewRewardButton`, the offer's received preview flag).

- Opening or drawing offers requests no rewards. A preview leaves the offers open.
- Its Description has the native starting-zone hint from element slot 0 (eqstr 6029), not a reward summary.
- Selecting an offer without a preview hides one shown, as the native handler does. A replaced offer list starts at its first row.
- Accept and Preview Reward report disabled (`hs.ChildState`) until the offers are listed (`hs.ListInfo`).

#### Shared tasks

The header's Shared members control shows the roster count and opens a management popup over the native `STASK_MemberList` (Member, Role). Add target, Remove member, Make leader, Invite raid and Invite expedition use the native controls and their permission checks. Make leader asks first, naming the member (Hailstone).

#### The tracker

Track puts a quest in `questtracker.lua`, a `hud.Window` independent of `TaskWnd`. The same floating Objectives panel
also shows pinned achievements in their own section. Gamepad shows both groups in its HUD tracker below the buffs.
Tracking is local Hailstone presentation and sends no server requests.

- Each tracked quest shows up to three revealed, unfinished objectives in native order, with counts and locations.
- Its title and All objectives open that quest in the journal.
- In Achievements, **Track** / **Tracked** toggles your own Open or Locked achievement. Pins use stable achievement
  IDs and follow the character across catalog refreshes and logins. By default, each pin shows the first three
  unfinished objectives and their available counts. When the server marks an objective complete it leaves the
  preview and the next unfinished one takes its place. Only confirmed completion of the achievement clears the pin.
- **Show all** appears when the preview omits objectives. It expands that achievement in place, including finished
  steps marked with a check in Modern or **Done** in Gamepad. **Show fewer** returns to the unfinished preview.
  Each pin keeps its own choice across progress updates until untracked or logged out.
- In Modern, a tracked achievement's title opens its details. The arrow beside a quest or achievement folds its list.
- It has the ordinary HUD move, resize, lock, fade and roll-up.
- Hiding it keeps the tracking flags; the journal's Show tracker brings it back. With nothing tracked it starts hidden unless shown.

#### Shared state and settings

Both windows share `lib/task_journal.lua` and `hs.Tasks()`. Building that is not cheap, so the module reads it again only when `hs.TasksRevision()` changes, after a pick, and twice a second for countdowns. A hidden tracker reads nothing.

A quest that leaves the list forgets its tracking, collapsed state and section; a key back at its default is dropped. `hs.OpenTask(id)` opens and selects an active task. Character settings: `tasks.tracked.*`, `tasks.tracker.*` (visibility, collapsed quests), `tasks.category`, `tasks.section.*`. The frame's geometry and lock are ordinary `hud.*` settings; Copy layout copies placement, not tracked IDs or sections.

#### Journal tests

Covered by packet-driven bridge tests and headless Dear ImGui/Lua tests. Not covered: quest updates across zoning, shared roster updates and membership actions live, and an in-game mouse resize.

#### Syncing Lua-only edits

Every build syncs the UI packs beside the client (the `hailstone_ui_sync` target, which `hailstone` depends on, so a Lua-only edit needs only a build, in Ninja or Visual Studio, F5 included). To sync without building, run `cmake/SyncUiPacks.cmake` with absolute `SRC` (source UI folder) and `DST` (built client's UI folder). It copies changed scripts and leaves pack settings alone.

## The Lua windows

### UI packs

The windows are Lua scripts drawn with ImGui, grouped into user interfaces: every folder of `ui/` with a `ui.ini` (`src/ui/ui_packs.h`).

- The build copies only changed scripts next to the executable and deletes removed ones (`cmake/SyncUiPacks.cmake`); scripts reload when they change.
- Each saved server keeps its own (`servers/<id>/server.ini` `[Server] ui`), picked on the login screen's Interface list or in Options > Interface > User Interface, applied at once.
- `hailstone.ini` `ui.name` is the one for a new server or a test login (`modern` when missing).
- Script settings live in `ui/settings/<name>.txt` of the Hailstone folder, not in the pack, which an update replaces.

A pack's `ui.ini` holds:

- `name` and `description`, shown in Options;
- `input`: `mouse`, `gamepad` or `touch`;
- `game_art`: `icons` loads only the item, spell and gem icon sheets of the game's `uifiles/default` (`UiTextures::set_all_art`); `all` every file;
- `base`: a pack whose windows and helpers fill in what this one lacks (docs/ui-api.md).

Scripts `dofile` paths relative to their UI's folder (`"lib/theme.lua"`). A new UI is a folder with a `ui.ini` and window scripts over the same `ui.*` and `hs.*` API; it may copy `lib/` from modern or gamepad.

The pack's `dofile` and `hs.UI.interfaces.LoadBase` reuse compiled code for frequently loaded Modern libraries
(`kReusableLibraries` in `src/ui/lua/lua_host.cpp`). Each approved base has its own cache in the active Lua state.
Every import still runs the file with fresh local state and returns its own results. An
import checks the resolved path and file contents for edits. A plugin's `dofile` uses its own folder lookup and
globals as usual. The library is compiled once per edit inside a maker, `return function(_ENV) return function(...)
<file> end end`, with Lua's public API alone; each import calls the maker with the globals, which makes a new closure
of the shared code with an `_ENV` of its own. The wrapper adds no line, so errors name the file's own lines, but a
traceback shows the library as a function defined at line 1 rather than as a main chunk.

A server or `hailstone.ini` that names `classic` (the removed Classic UI) gets Modern (`ui::find_ui_pack`).

### UI refresh rate

**UI Refresh Rate** is under Options > Interface > HUD & Windows in Modern and Options > Interface in Gamepad. It
applies immediately and is shared across characters. The default is 30 FPS, with settings from 15 to 120 FPS
and an **Uncapped** endpoint. Gamepad changes the rate in 5 FPS steps. In `hailstone.ini`,
`ui.refresh_fps = 0` selects Uncapped.

The setting caps routine in-game HUD refreshes. Between refreshes, the client composites the existing HUD image at
full output resolution. Input and immediate interactions can refresh sooner. The scene, camera-relative nameplates,
and other live overlays continue at their usual cadence. Login, loading, and modal dialogs can redraw every frame.
The setting is independent of the game frame cap, VSync, and render scale.

With a frame cap, in play, a frame runs its update and UI work first and waits for its deadline before it records and
presents (`work_before_wait` in `app/frame_pace.h`). A frame that repaints the HUD takes longer than one that shows the
kept image, and that extra work fits before the deadline, so the frame presents on it like the others. The wait sits
just before `display_.frame`, so no image is held while the loop sleeps. Recording and submitting still run after the
deadline. The game clock takes the deadline as the frame's time on these frames (`frame_tick`), so game time stays on
the grid. The HUD's timed repaints (`RedrawIn`, a plugin's refresh request) are judged at the later of the deadline
and the real now.
Not in play (login and loading screens, a background or minimised window) and without a cap, the wait comes
first. `display.wait_first = 1` in `hailstone.ini` keeps the wait first in play too, to compare the two orders; it is
read every frame. A frame whose work runs past its deadline presents late, and the next deadline is not moved back to
make up for it.

The Direct3D 12 and OpenGL modules keep the HUD the same way (`rhi::Hud`, with `rhi::kCachesHud`): on a frame that repaints it,
the UI's draws (`ui::ImGuiLayer::render` with `cached`) come between the live overlays' (the world's under them, the
foreground over them), and the module draws them into an image of its own and lays it over the window with the Vulkan
renderer's `hud_cache.frag`; on the others only the live overlays come, and it lays the kept image over again. The host
(`render::Renderer::hud_cache_valid`) counts the image good from a repaint until a new device, a frame not drawn, a
change of size or an invalidate; a frame asking to reuse it then shows no HUD and the next repaints. Metal draws
the whole UI every frame.

If a window drew with an old font atlas page during an atlas repack, its draw list cannot be kept for the next
refresh. The Vulkan backend also skips individual draws whose texture has been retired or has an invalid handle,
while continuing to draw the rest of the HUD.

#### Kept windows

With the HUD cached, a routine refresh (the refresh rate's deadline, not an input, a resize, a drag or a game
request) draws only what may have changed:

- **Skipped refreshes** (only with `ui.skip_unchanged_refreshes = 1` in `hailstone.ini`, off by default while it is
  measured apart from kept windows; `/debug_hudstats skip on` or `skip off` switches it and saves it). Off, every
  refresh of the rate paints and keeps the windows below; on: when no Lua window's inputs changed and nothing else was drawn on the last refresh (a C++
  window, an MQ script's ImGui, anything on ImGui's foreground or background list), the refresh is skipped and the
  cached image stays (`LuaUi::paint_needed`, `hud_deadline_paints`). The HUD still repaints at least once a second
  (`kMaxHudIdle`), since `ClientApp::draw_ui` runs only on repaints; that repaint also draws the windows past their
  age, which does not by itself stop a skip (with the ages spread, one would come due on nearly every refresh), so
  with skipping on the safety redraw comes within about 6 s instead of 5 s. A routine refresh is not skipped:
  - after a repaint that kept nothing (an input, a resize, a game request): its follow-up draws every window, since
    what the input changed may reach a window that drew before the change. It stays owed until a repaint is made
    (`hud_follow_up_due`);
  - while an add-on draws through a callback that has not opted in to skipped refreshes: a compiled plugin's
    `OnUpdateImGui` until it calls `request_ui_refresh`, a script's `mq.imgui` window, an imgui hook
    (`Automation::draws_every_refresh`). Such a callback may open a window from one call to the next with nothing
    else changed;
  - while a text field has the keyboard: its caret blinks. An idle field repaints on these refreshes, not on every
    frame (`detail::idle_input_refresh`); a key typed in it repaints at once;
  - when a plugin's timed request is due (`request_ui_refresh`). The paint meets it before the draw callbacks run,
    so a request one makes for its next draw is kept.

  A game request (a window toggled by a command, a context tip, a link) draws every window live, also on a frame that
  was going to paint for the refresh rate.
- **Kept windows.** On a refresh that does draw, a Lua window whose inputs did not change is kept: its Lua does not
  run, and its ImGui windows are begun with ImGui's skip-refresh policy (`ImGuiWindowRefreshFlags_TryToAvoidRefresh`),
  which keeps their draw lists, children, scroll and layout as last drawn while they still take part in hovering,
  focus and z-order (`ui/lua/window_replay.h`). A quiet input's repaint keeps windows too: a mouse move over the HUD,
  a held button or slider, typing in a text field (`ui::detail::InputRefresh`). It changes only the windows that draw
  again anyway: the one hovered, holding the active item or moved, and the ones hovered or holding it on the last
  repaint, or gaining or losing focus (`can_replay`). A key no text field takes (a movement key) also draws the
  windows whose last draw read the keys (`ui.IsKeyPressed`, `ui.IsKeyDown`: the Keys class); a key that runs a
  command but movement bumps Ui as it does (`ClientApp::update_player`), so every window draws on that repaint. A
  left or right button's press or release over the world (no window under the mouse, no popup open, no item held:
  turning the camera, a click on a spawn) draws the windows that read that button (MouseLeft, MouseRight); what it
  does in the world comes through the revisions. Pack code reads a button only where it matters (`lib/hud.lua` asks
  about the right button on the hovered frame alone). A click on a window, another button, the wheel, a modifier,
  Enter, Escape or Tab in a field, the pad or a window change is a full input: that
  repaint and the one after it draw every window, so what it changed reaches them all (`hud_replay_allowed`).

What a window's inputs are is recorded while it draws (`ui/lua/paint_tracking.h`). The functions scripts call are
wrapped when they are registered, and each call adds its class to the drawing window:

| Class | What | The window |
|---|---|---|
| pure | ImGui's layout and draw calls, hover and click queries | is kept |
| Game | game and UI state that changes only through `core::ui_revision`'s sources (below) | draws when Ui or a game area it reads moved |
| Motion | also positions: the labels, the stock windows' contents | also when Motion moved |
| Frame | a frame-stamped protocol: `ui.GetFrameCount`, `ui.Foreground` | draws on every refresh that draws, but does not stop a skipped one |
| Keys | the keys' state: `ui.IsKeyPressed`, `ui.IsKeyDown` | also draws on a key's repaint |
| MouseLeft, MouseRight | that button's state: `ui.IsMouseDown`, `IsMouseClicked`, `IsMouseReleased`, `IsMouseDoubleClicked`, `IsMouseDragging` | also draws on a repaint for that button over the world |
| Volatile | time, input state, animation, a per-frame request taken, or not classified | draws on every refresh |
| Effect | an action (the `hs` functions outside `register_functions`' reads) | Volatile, and bumps Ui |

- The revisions (`core/ui_revision.h`): the game's state is split into areas, so that the packets a fight brings
  many times a second draw again only the windows that read their area:
  - **Chat**: a chat line. Read by `hs.ChatText`, `hs.ChatWindows`, `hs.ChatTimestamps`, `hs.ChatInfo`, `hs.ChatLinkColors` and the chat settings (`hs.ChatFontFace`, `hs.ChatFilters`, `hs.ChatFilterGroups`, `hs.ChatTextFilters`, `hs.ChatDefaultChannels`, `hs.ChatTellWindows`, `hs.ChatHitModes`) alone. `hs.ChatReplyNames` reads the chat and the other area (a tell's
    line, or another packet that changes the social state).
  - **Animation**: `OP_Animation`, and `OP_Damage` between two other spawns (the flinch). No read shows it.
  - **Vitals**: the player's own points (`OP_HPUpdate`, `OP_ManaUpdate`, `OP_EnduranceUpdate`).
  - **SpawnHp**: another spawn's hit points (`OP_MobHealth`, `OP_HPUpdate`).
  - By the spawn they are about: `OP_WearChange` (a model's gear) bumps nothing for another spawn and Game for the
    player; `OP_SpawnAppearance` (sitting, invisibility, linkdead, a guild) every area for the player, its target, its
    pet or a group member (`GameConnection::hud_shows_spawn`), and only SpawnMotion (the maps' marks, the lists) for
    anyone else. `OP_ManaChange` stays every area: the player's cast ending changes its points, gems and cast bar.
  - **Game**, the rest: every other packet, every packet sent and a plugin's packet bump every area
    (`bump_game`). The chat messages (`OP_FormattedMessage`, `OP_SimpleMessage`, `OP_ChannelMessage`, `OP_Emote`)
    bump only the chat their line adds; a context tip or a duel's decline among them bumps every area.

  A Game read names the areas it reads (`paint::kAreaChat` and the rest, `hs_read_classes`); one naming none reads
  Game, Vitals and SpawnHp. The windows' state, the inventory, the money, the options and the menus read Game alone,
  so a fight's hit point updates leave those windows kept. **Motion** with the player's own movement and turns and
  `OP_ClientUpdate` / `OP_NPCMoveUpdate` for the player or its target: the stock windows' labels, texts, states and
  hot buttons (a distance to the target, a spell's range) read it. **SpawnMotion** with any spawn's update: only the
  minimap (`hs.DrawMinimap`) and the stock windows' lists (`hs.ListInfo`, `hs.ListRow`, `hs.WindowList`: the Tracking
  list's distances) read it, so other spawns walking about leave the rest of the HUD kept; **Ui** with an Effect, a changed `ui.SetSetting`, the settings loaded, the managed frames' registrations, a
  managed frame's published rect that moved, and `ui.Invalidate`.
- A managed frame's rect (`ui.managed_frame_publish_rect`) is stamped again each frame the window that published it
  is kept, so it stays as fresh as if that window had drawn. The same holds for the stock windows it replaces
  (`hs.ReplaceWindow`, `hs.WindowShown`). Each live draw publishes both again: a rect or a screen it no longer asks
  for, an empty set included, is dropped and not renewed while the window is kept afterwards
  (`LuaUi::set_paint_listener`, `UiApi::window_painted`). A plugin folder's
  windows also draw after any of its callbacks ran.
- Some reads classify themselves by their answer: `hs.Item` and the slot readers are Volatile while a recast shades
  the slot, `hs.Gauge` for the gauges worked out from the clock (the cast bar, air, memorizing, scribing, a
  discipline, the respawn and combat timers), `ui.GetIO()` when its `fps` is read.
- A kept window draws again anyway when it is hovered, holds the active item, is being moved or holds the
  gamepad's navigation cursor; when a popup, menu or tooltip was up in it, or another window began the same ImGui
  window; when the display or the font atlas changed (`AtlasSignature`); when a texture id it drew was freed; and at
  least every 3 to 5 seconds (`kMaxReplayAge` plus a share of `kReplayAgeSpread` by the window's name, so the
  windows one repaint drew together do not all draw again on one later refresh), which bounds what no classification
  catches: Lua state another window or a
  callback changed, a C++ answer that moves with the clock and is not marked.
- The font bakes a kept window uses are marked used (`keep_font_bakes`), so a live window's new glyphs do not take
  their space. If the atlas changes under a kept window anyway, the next frame repaints at once with every window
  live (`LuaUi::replay_stale`).

To make a window keepable, read through the `hs` calls classified Game or Motion, avoid `ui.GetTime`,
`ui.GetFrameCount` and `GetIO().fps` unless it animates, and keep frame stamps out of state other windows read.
For checks between windows use `ui.WindowUp(name or id)` (ImGui's own: a kept window is still up), and key caches
on `ui.StateRevision()`, not the frame count. Lua state other windows read that changes outside an action (a shared
layout solved again) calls `ui.Invalidate()` so kept windows draw again. Modern's HUD frames do this
(`lib/hud.lua`: the default layout's `noteFrame` and the managed frames' anchors use `ui.WindowUp`, a solve or an
anchor that moved calls `ui.Invalidate`; fades read the clock only while a window fades or eases; `lib/theme.lua`'s
settings cache uses the caller and UI revision, and its bars read the clock only while they ease; `lib/escape.lua`
orders windows by a counter). The input reads are classified by what reaches them: the mouse buttons by button
(MouseLeft, MouseRight), the keys (Keys); hover and the item queries are pure (the hovered window draws);
`ui.GetMousePos` is Volatile. `LuaUi::volatile_windows` names each window drawn every time and the call that made it so. To see how well it works:
`/debug_hudstats` (chat and the log: refreshes skipped, why the rest painted, windows drawn and kept per paint, the
windows drawn every refresh and why, the plugins' and the client's windows drawn or kept), the performance window's
"HUD refresh" ([The performance window](#the-performance-window)), `--bench`'s `unchanged=` (refreshes skipped),
`lua_windows_kept=` and `lua_windows_drawn=`, and `/perf`'s frame sections' "Lua windows kept".

#### Writing a window a cached HUD can keep

Read this before adding or changing a Lua window, an `hs` read, a C++ view a window reads, or a packet handler. A
window that breaks one of these rules still draws correctly: it is drawn on every refresh, or draws again on every
packet, and costs the HUD its savings. One that misreports what it reads draws stale for up to 5 seconds. Check
the result with `/debug_hudstats` and the shipped-pack test (below).

A window's draw is recorded: every `ui` and `hs` call it makes adds its class, and what the classes say decides when
it is kept.

**In the window's Lua (packs, add-ons):**

- Read game and client state through `hs` (`hs.UI`), not through state your own script keeps from frame to frame
  for other windows. A read that is not classified makes the window draw on every refresh; `/debug_hudstats` names
  it ("Lua windows drawn every refresh (n): Window (the call)").
- Time: `ui.GetTime`, `ui.GetFrameCount`, `GetIO().fps`, `os.clock`, `os.time` and `math.random` draw the window on
  every refresh. Use `ui.Seconds()` for a count in whole seconds (it draws the window again at the next one).
  For anything else that changes with the clock, read `ui.Clock()` and say when what you drew from it next changes
  with `ui.RedrawIn(seconds)` (`0` for every refresh, while a fade or animation runs). Read a clock only while
  something actually moves.
- An add-on's window that calls its script (`hs.Plugin("<script>").<name>()`) draws on every refresh, unless the script
  registered the function with a `keep` (`hailstone.ui_function(name, fn, { keep = 0.25 })`): then the window may be kept
  that many seconds. Give the window a small function with only what it draws. A nil answer is never kept: answer
  `false`. Under the mouse the window draws live, so a click shows at once.
- A value several windows share within a frame (a list read once for all of them) goes through
  `ui.FrameShared(key, build)` (Modern: `lib/frame_shared.lua`): the reads `build` made are carried with the value
  to every window given it. The first successful build wins. Each new UI frame drops the previous results,
  recycling entries for one frame and then dropping unused keys, including numbers and strings. Source reload
  clears the cache. A cache filled by hand keyed on `ui.MemoFrame()` records the reads for the window that
  filled it alone; the others look as if they read nothing and are kept after the data changes. Use a key of the
  module's own (a local table), so another import of the module has its own value. A cache one window keeps for
  itself may key on `ui.MemoFrame()`, not `ui.GetFrameCount()` (which makes the window frame-stamped: never kept
  while others draw). Caches of settings or options key on `ui.StateRevision()`. For settings shared across
  scripts, `local revision, owner = ui.StateRevision(true)` also gives the current settings owner. Modern's
  `lib/theme.lua` keeps a cache in each folder and reads directly when a covered window runs as another owner.
  `lib/hud.lua` shares frame dimensions across the screen but keeps each owner's layout at its own HUD scale.
  Gamepad shares screen and palette reads in `lib/theme.lua` and service window test settings in `lib/markets.lua`
  this way. A closed service window need not redraw on each frame to check the same settings.
- Whether another window is up: `ui.WindowUp(name or id)`, not a frame number it stamps as it draws (a kept window
  is still up and stamps nothing).
- Lua state other windows read (a shared layout, a selection) that changes without an `hs` action: call
  `ui.Invalidate()` after changing it.
- A hook normally wakes the registering folder's windows. A `before` or `after` observer that only inspects
  data can register with `{passive=true}` to let the folder sleep. If it publishes shared Lua state, it must
  call `ui.Invalidate()`. The host still records the reads and actions made during the callback. A protected
  native getter alone leaves its caller's other windows eligible for replay.
- Input: ask about a mouse button or a key only where it matters (a hovered frame, a drag or a resize in progress, an
  open menu or dialog). A window whose draw reads the right button draws again whenever the player turns the camera;
  one that reads the keys, on every key the game takes. `lib/hud.lua` checks `ui.IsWindowHovered` before
  `ui.IsMouseClicked(ui.Mouse.Right)` for that reason.
- `ui.Foreground` draws outside the window's own list: such a window is never kept while others draw. Use it only
  while something is held or dragged.

**In C++ (an `hs` read or the view behind it):**

- Every registered method needs a paint class. Add separately registered reads and actions to
  `hs_read_classes` (`app/lua_ui.cpp`). Local functions in `register_functions` default to Effect unless
  included in its list of reads. Registration checks the whole catalog. Game state is `kGame` with
  the areas it reads: `kAreaChat` for the chat alone, `kAreaOther` for state no hit point update changes (windows, UI settings,
  inventory, money, options), none for the default (other, vitals, spawn hit points). Positions add `kMotion` (the player's or its target's); a read that shows other spawns' positions (a map, a list of spawns with distances) adds `kSpawnMotion` too.
- An answer that moves with the clock some of the time says so as it is read: `paint::note(paint::kVolatile, "what")`
  while it moves every frame (a cooldown's sweep, a fade), or `paint::note_redraw_in(delay)` when it next changes at a
  known time (a countdown's next second, a blink's next toggle).
  Exact group readings wake for the next permitted poll or the current reading's expiry, whichever is earlier.
  A passive reader waits for expiry alone. Stock servers without the extension require neither timer.
- A read that takes a one-time request (a menu asked for, an editor to open) notes `paint::kEffect` when it takes one.
- Client state a window reads that changes without a packet, a command or an `hs` action bumps a revision
  (`core::ui_revision::bump`: `Source::Ui`, or the game area it belongs to). A command bumps Ui itself
  (`plugin::Hooks::command`); so do the key commands but movement.
  Keep and Sell mark changes notify readers where the client applies the marks. The air window's visibility
  signals a change on both edges, including the first local tick below full air while the window is hidden.

**In a packet handler:** every packet bumps every game area unless the receive loop in `GameConnection` lists it
with the areas its handler changes. Add one there only when it is frequent, and only after checking what its
handler changes.

**Checking:**

- `/debug_hudstats` with the window open: it should not be in "drawn every refresh" unless it animates, and
  "per paint" should show it kept.
- The shipped-pack test (`tests/hud_window_replay_test.cpp`, "the shipped packs' kept windows match a live draw")
  requires a visible kept hotbar in Modern and a kept player panel in Gamepad. It compares every kept window's
  vertices and indices with a live draw of the same state, prints
  the windows drawn every time and why, and what each game area, the keys and each mouse button draw again. A window
  of a new kind (shown only in some state) can be opened there with `api.show`. It also checks that every Modern chat
  slot reads the chat, not only the one that filled the shared list.

### Lua UI performance

Lua windows draw on the frame's time budget, and what they allocate is work for the collector on later frames
([Lua garbage collection](#lua-garbage-collection)). Read this section before designing, editing or reviewing a Lua
window or its native draw or bridge path. It is the one place these rules are written down; AGENTS.md and
CONTRIBUTING.md link here. With the HUD cached, a window is kept between its inputs' changes: also follow
[Writing a window a cached HUD can keep](#writing-a-window-a-cached-hud-can-keep).

**Where the work goes.**

- Back new built-in Lua windows with a shared C++ view. Expose the view and its actions through the existing
  [`hs.UI` API](ui-api.md#adding-a-new-client-feature). Keep authoritative state and bulk filtering, sorting, formatting
  and expensive drawing in C++. Let Lua handle layout, styling and input for each pack. Both packs use
  `hs.UI.map.DrawMinimap` for the map drawing and supply their own controls.
- Refresh derived data when its inputs change. Reuse native buffers and Lua tables across frames. Use a revision-aware
  read when the API provides one, or pass retained storage to APIs such as [`hs.UI.chat.Windows(into)`](ui-api.md#chat-tabs-and-windows).
  Its next fill may overwrite the same records. Keep caches scoped to their owner and invalidate them when the owning
  window, character session or other source of the data changes.
- For inventory slots, Modern's `lib/items.lua` offers `DrawInvSlot` for painting and `InvSlot` for callers that
  need to keep the item they drew. The draw-only helper supplies its last record to
  `hs.UI.inventory.Item(slot, bagSlot, into)`; the host refreshes the item and its live recast on every read.
- When a window reads native data every frame, prefer native scalars, revision checks or caller-owned records. A native
  function that builds a fresh Lua table or pushes a long string on each call still adds collector work.
  Both Target HUDs pass the previous full name to [`AssistMismatch`](ui-api.md#assist-mismatch) so the host
  can reuse the string. Keep the shortened label separate and refit it when the name, width, scale or font changes.

**Steady-state frames.**

- Aim for zero avoidable allocations and minimal work on warmed frames with unchanged inputs, in Lua and C++, and for
  none at all in hidden callbacks. Keep visible idle draws close to their baseline.
- Check visibility before building view data, and skip draw-only preparation for hidden windows.
- A HUD whose size callback prepares only its own body can set `bodyOnlySize = true`. A derived UI that supplies
  both the body and its dimensions can skip that callback. Visibility, input, menus and placement still work
  independently of body preparation. An on-demand view of the original body calls its size callback first.
- Cache labels and formatted text until their displayed values change. Reuse Lua records and draw options, and update
  static layout data only when its settings, contents or dimensions change.
- Keep temporary tables, closures, repeated bridge calls and full-list copies out of per-frame loops. Clip long lists so
  work follows visible rows.
- On a cached HUD a window that reads nothing time- or frame-dependent is not run at all while its inputs stay the
  same ([Kept windows](#kept-windows)).
- Do not store a table made in this draw (an options table, a list, a plugin's state) in a file-level local from inside
  a function. The generational collector makes a value stored in a loaded script's upvalue old at once, with all it
  holds, so no minor collection frees it and it piles up until the next major one. Keep such values in a field of a
  table made once (`state.opts = opts`) or in a local of the function. A file-level local that is set only when
  something changed is fine.
- A library that every window imports runs again at each import. Load pure data it needs once, in a global of the
  folder, as `lib/theme.lua` does with `lib/palettes.lua` (`modern_palettes`).

**Measuring.**

- Measure after warm-up with the window closed, with the default HUD visible and with a representative active layout.
  Measure an open editor separately from the gameplay HUD it configures. Check Modern and Gamepad wherever both have the
  path, and compare the same inputs and settings before and after.
- Read the window's `KB/frame` and section time under **Frame sections** in [`/perf`](#the-performance-window), or sample
  `LuaUi::allocated_bytes()` over repeated draws in a headless UI test. `KB/frame` measures Lua allocation only: profile
  native allocations where the C++ path changes, and use `--bench` for p95 and p99 frame time when a change can affect
  FPS. Check `Lua GC step` and `Lua GC major` separately when looking into pauses.
- For especially hot windows, add a focused allocation regression test when the window can be drawn deterministically
  ([`tests/lua_gc_test.cpp`](../tests/lua_gc_test.cpp)). Draw the real window through its pack, warm it, clear the
  counters and sample a fixed number of frames. Confirm that the intended window drew and assert a Lua allocation budget.

**Review evidence.** A pull request that adds a window or changes a per-frame path gives:

- the C++ view's owner, the signals that refresh its derived data and the buffers or records it reuses;
- warmed per-window `KB/frame` and draw time for stable frames and representative updates, before and after (the
  absolute numbers for a window without a baseline), and any recurring allocation left with the work that needs it;
- any measurement that could not be made, the reason and the setup needed to make it.

Reviewers check these numbers before approving. A blocked measurement stays open for the maintainer to settle before
merge.

### Windows and headless boxes

While a headless box is shown (docs/research/headless-boxes.md, "Which windows are the box's"), the box owns every
window of the modern pack but the display's few: the map and minimap with their parts, the compass and the zone
guide, chat, Video Modes and Load Skin, the windows that need its renderer or screen, and the screens before the
world (`kDisplayPackWindows` in `src/app/box_windows.h`). A box window opens one of those by asking the display
(`net::box::DisplayRequest`: the box's EQ menu's Map or Box Set row): the box counts the display's windows
(`kDisplayScreens`) as drawn, so its menus offer them, and `UiApi::show`, `hs.ShowWindow` and a display key run from
the box go to the display. The box runs its windows against the character's real state with the same `hs.*` API, and
the display draws them from the box's frames. Most window work needs nothing for this: a new window is the box's and
just works. What does need a thought:

- **A new UiHost field.** The box fills its own UiHost (`BoxLogin::update_ui_host` and `set_ui_host_hooks` in
  `src/app/box_app.cpp`). A field the window sets is set there too, or listed in `tools/data/box_ui_host.txt`
  (`display`: only the display's own windows read it; `gap`: a box window reads it and the box lacks it, with a
  docs/todo.md item). A box window reading an unset field does nothing, without an error (the Chat Window Manager drew
  nothing for want of `chat`). `tools/check_box_ui.py` (CI) fails on an unlisted one.
- **A window that should be the display's** (rare: a view of the world, or one that needs the renderer): list its
  `ui.window` name, not its title, in `kDisplayPackWindows`, and its stock screen in `kDisplayScreens`. Every
  name listed must be a window of the pack (`tests/box_windows_test.cpp`: the network bar was once listed by its title
  and so ran in the box). An action of such a window on the character reaches the box through a UiHost hook the
  display sets while a box is shown (`run_command`, `submit_chat`, `box_target`, `walk_to`).
- **A menu built as a plain window.** ImGui's popups, menus and tooltips from a box window are drawn over the
  display's windows. A pack menu that is a plain window (Game Menus' `##gamemenu<n>`) is named in `box_top_window`, or
  it is drawn under the display's windows it opens over.
- **Options.** `hs.Option`, `hs.SetOption` and `hs.OptionChoices` work in a box window: the character's options
  are the box's, the machine's the display's, mirrored for the box (`app/box_options.h`). A new option needs nothing
  more; a new hook that plays, draws or saves something on the display (as the sound test does) is a request
  (`DisplayRequestKind`).
- **Settings.** The character's settings (`LuaUi::character_setting`: window places, item marks, tracked tasks) are
  the box's. A pack-wide setting a box window sets goes to the display, which owns the pack's file and saves it
  (`LuaUi::send_shared_settings`, `DisplayRequestKind::SetPackSetting`). With no display to send it to, it is kept
  for the run only, and the box says so once per key on its console (`box: a window set the pack-wide setting ...`).
- **Pictures and the renderer.** A box names the pictures it draws and the display loads them (`ui/texture_names.h`):
  game files, UI files and picture paths. A new kind of picture source needs a name the display can resolve.
- **Other packs.** The lists are the modern pack's. With another pack the display draws all of its own windows while
  a box is shown.

To try a window with a box: the mock server program (tests/mock_server/README.md) and a box set of one, the box shown
on the display; the box's console says which of its windows open and close.

### Modern look and palettes

`ui/modern` is a modern HUD over the same `hs.*` answers and clicks, with no game UI art (`game_art=icons`): translucent rounded panels, eased bars with a trail for lost health, icon tiles. Colours and drawing pieces are in `lib/theme.lua`; `lib/style.lua` restyles ImGui's own pieces through `ui.Col` / `ui.StyleVar`, skipping names the client lacks.

#### Colour palettes

The palette is Options > Interface > Colour Palette (`palette` in `ui/settings/modern.txt`), applied at once.

- `lib/palettes.lua`: Midnight (default), Charcoal, Daylight (light), High Contrast, and accents Ember, Verdant, Amethyst and Rose. Each is a set of named tokens (window, frame, frameBorder, text, muted, heading, accent, onAccent, ink, chat and bar text, coins, ...).
- `lib/theme.lua` fills `T.color` from it in place, so every window and `lib/style.lua` follows a change.
- Each palette passes the WCAG checks in the file (text 4.5:1, control outlines 3:1; `tests/lua_scripts_test.cpp`).
- Chat lines sit on the palette's `chatBg`, checked alone over a white or black world, since the chat panel fades while idle.
- Dialogs and Options outline fields, check boxes, combos and buttons in `frameBorder`; Options section headings use `heading`.
- Testing: `test.palette.cycle=<seconds>` shows each palette in turn.

### Modern frames and dialogs

#### Nameplate Manager

Open **EQ → UI Managers → Nameplate Manager** in Modern. **Design** edits a shared style or an independent
style for NPCs, group members, other players, pets, mercenaries, corpses, and your own plate. Each type can be
shown or hidden while it inherits the shared style. **Arrange** previews offsets and overlap separation against
sample world anchors. Name rules are evaluated in order and match literal names.
Under **Shared defaults → Visibility**, **Maximum distance** applies to all custom plates except your current
target. Standard names also keep your target's name beyond their usual 250 units. Other visibility settings still
apply. Enable **Show plates through walls** and apply the draft to show custom plates through walls and closed doors.
Under **Shared defaults → Indicators**, use **Indicator scale** to size badges from 0.5 to 2.5 times their normal
size. **Apply draft** saves the scale, including fractional values such as 1.25.

When an active add-on reports server support, **Design → Shared defaults → Indicators** shows **Server indicators**
at the top. **Sees your invis** adds an eye to NPCs that detect you. **Pacified and Mezzed** controls the dove
and sleep symbols together. A server that reports only one of those states shows just its name. Both switches start
on and keep the character's previous Crest choices. Try **Crowded pull** in the preview, enable custom nameplates
and choose **Apply draft**. The switches and sample badges disappear when the provider becomes unavailable.
**Concealment display** still describes the plate owner's own invisibility.

**Standard Names** contains the regular nameplate visibility, highlighting, font and sizing controls. These settings
apply immediately and use the character's existing preferences. Gamepad presents its nameplate controls in Options → Interface.

Under **Standard Names → Idle fading**, choose **Use global** to follow **Options → Interface → HUD & Windows → HUD & Windows - Idle Fading**,
**Custom** for nameplate settings or **Off** to disable idle fading. Choose **Apply draft** to save.
This works with **Enable custom nameplates** unchecked. **Design → Shared defaults → Visibility** edits the same
setting for standard names, Classic, Classic + Health, the other custom layouts and Personal Resources.
Each name fades independently. To keep names visible while you have a target, enable **Have a target**.

**Show full names** applies immediately across custom presets and layouts and is saved per character. It lifts the
character limit and widens the plate to fit the name and its guild or owner line. **Use short names** still selects
which NPC caption appears. The scene viewport still clips world drawing at its edges. Gamepad exposes the same
setting under **Options → Interface**.

**Presets & Copy** puts all 27 graphical presets in one searchable gallery. **Preset**, **Draft**, and **Saved**
show the same sample scene. Use **Load preset into draft** to stage all settings, only the appearance, or one
type's appearance. Name rules stay in the draft unless you choose to replace them. Use **Apply draft** to save
the character's layout or **Discard draft** to return to the saved layout. You can save, load, rename, and delete
named profiles. A fresh character starts with **Classic** configured and selected
in the gallery. **Enable custom nameplates** starts off, so the regular caption settings still control what appears
in the world.

When the character has no native nameplate file, Hailstone loads that character's compiled Crest settings, or the
archived Lua Crest settings if the compiled store is absent. The import keeps the layout, enabled state, named
profiles, and name-rule order. Saving an applied draft or a named profile creates the native file and leaves the
Crest source intact.

**Classic + Health** keeps the standard caption colors and target highlight and adds a thin, matching health bar
when health is known. The preset always displays full names. Spellwatch displays observed NPC casts.
Aftermath shows nearby corpse names and distances. Crowd Control displays
observed casts, stock group and raid marks, and known target effects. Warder Badge places pet health and a mint
nameplate badge side by side. Iron Vanguard gives NPCs a shield and segmented health, Beacon gives group members a
compass and their known health and mana, and Blackglass gives NPCs a faceted frame that highlights known aggro
and shows observed casts. Missing resources and effects are omitted. The preset tiles, sample previews and
world plates share the same native drawing code.
Optional server-specific signals remain the responsibility of that server's add-on. Visible custom nameplates use the
same scene depth and guarded click-to-target path as other world nameplates. Add-on canvas providers keep first claim.
The saved layout renders in both packs. The editor is in Modern. Use `--ui-demo nameplate-manager` or
`--ui-demo nameplate-presets` to inspect the editor against a zone backdrop with sample data.

#### Unit Frame Manager

In Modern, open **Unit Frame Manager** from **EQ → UI Managers** or a managed frame's right-click menu. Select a frame or click a bar in the preview to open its settings. Use **Arrange** to drag frames or set anchors and offsets. **Presets & Copy** can stage a preset for all eligible frames or the selected frame, and copy selected settings between frames. **Show saved layout** compares your edits with the current HUD. Use **Apply draft** to save or **Discard draft** to restore the saved settings. The draft is kept in memory only: changes not applied are lost when the manager is closed (it opens on a fresh draft of the saved layout), and a change of character starts a fresh draft from that character's frames.

When a managed HUD frame would extend past the screen, Modern keeps it on screen without changing its saved position.
Dragging it back starts at the visible edge. The frame keeps its anchor and the offset on any axis you leave alone,
even with grid snapping on. This applies to built-in frames and add-ons using the Modern HUD.

An add-on frame can provide controls inside **Design** or in a dedicated **Add-on Settings** view. Inline controls
appear under the component and tab selectors, with the selected frame in the preview. The layout draft remains
available in **Design**, **Arrange**, and **Presets & Copy**. The add-on owns its controls and when they save.

**Compact Vitals** shares a row between secondary resources and puts party, pet and extended target names inside health bars. Player keeps exact values when available, level, class, XP and AA. The Target keeps effects, Target of Target and threat, including values over 100%. The party keeps pet health and role markers. Cast reserves space for the remaining time alongside the spell name.

**Hailstone Default** restores the built-in appearance. Arrange offsets are saved separately from presets. The stock Player retains its level, class, XP, AA, and attached cast row. The stock Target retains its con, HP, Target of Target, available aggro, and effects. Under **Target → Aggro → Text slots**, **Top other threat** controls whether the customized Target shows that name when the server supplies it.

Player and Party can show exact values when available. Cast can stay attached to Player or use its own movable window. When a spell is interrupted, an always-visible cast bar returns to its empty state immediately. Extended Targets retains its server slot actions and add-on row hooks. Add-ons can [register their own managed windows](plugins.md#unit-frame-manager), including raid rosters. Use `--ui-demo unit-frames` to try the manager with sample data offline.

Select **Pet** to customize the Stock layout's health and target bars, command-button columns, and buff icons. **Frame → Visibility**
controls hiding the frame when you have no pet, showing additional pets, and clicking a pet's health to target it.
Use **Commands** to change the grid or hide it and **Effects** to dock, size, or filter buff icons. Exact pet HP
uses the values supplied by the server when available. **Hailstone Default** restores the stock Pet layout and
its saved Pet HP readout preference. Pet presets leave the frame's Arrange settings in place. To see these
design changes while using a dashboard, switch **Pet layout** back to **Stock**.

**Value Ledger** puts current / maximum values in a shared column. Target and Extended Targets use the percentages and threat values the client actually receives. Party resources fall back to percentages when the server sends them without a current or maximum value. **Twin Rails** uses textured side rails around health. **Glass** uses gradients and top and bottom resource strips.

**Class Tiles** stacks tall, class-colored cards with centered percentages. **Combat Strip** arranges compact party cards in a row that wraps on narrower displays. **Gilded Frames** combines a gold border, blue gradient, docked effects, and Target of Target HP beside the main target health bar.

The custom Player, Target and Party windows keep their bar geometry while values and captions change. They lay the bars out again when their settings, width, visible resources or caption slots change.

Every preset includes Target of Target HP when its data is available. Under **Target → Target of Target HP**, **Layout** controls the bar position and size, **Text slots** controls the percentage and name, and **Visibility** controls whether the bar appears.

**Target → Frame → Visibility** has **Assist mismatch** (on by default) and **Assist Source**. The amber
**Off assist** strip above Target names the main assist's target. **Auto (raid then group)** accepts any raid
MA target and uses the group MA when none is available. **Any raid MA**, **Raid MA 1** through **Raid MA 3**
and **Group MA** restrict the comparison. Switching presets keeps both choices, including with **Hailstone Default**.
Hover a shortened name to see it in full when tooltips are enabled. Gamepad shows the name in its Target HUD
using the automatic rule. Both packs reserve the row while the indicator is enabled so the health bar,
effects and click targets stay in place. During play, clicks through an empty row reach the world.

Under a bar's **Layout**, use **Top edge**, **Bottom edge**, **Left of health**, or **Right of health**. Readouts can sit left of the bar, follow its fill edge, or line up in the value column. Bars that share a row keep their readouts in their own slots. **Soft gradient**, **Diagonal stripes**, and **Pips** are available under **Appearance**.

#### Default layout

Frames (`lib/hud.lua` `hud.Window`) are borderless and show when the game shows the window they replace (`hs.ReplaceWindow`).

Until moved, a frame sits on the modern UI's default layout (`lib/layout.lua`), worked out again when the screen size, UI or HUD scale or the shown frames change (a frame shows, resizes, or has not been drawn for more than two frames):

- from the bottom middle up: hot bars, spell gems, player and target side by side, air bar;
- chat at the bottom left, as wide as the room beside them allows (the middle stack moves right on a narrow screen);
- compass at the top middle;
- minimap top right, buffs and songs to its left (wrapping up to the compass, under it where fewer than eight icons fit), auras and extended targets under them;
- group at the left, pet beside the player;
- menu button bottom right.

Each frame tries its preferred positions, then the nearest clear space beside another frame. A target, the first buff and a full group normally keep their room while hidden. A frame the layout does not know (a plugin's) keeps its `opts.place`.

If visible frames collide, the layout tries packing them without gaps or hidden reserves. It can reduce an automatically sized chat to its resize limits (240 by 120 design pixels). If individual frames still overlap, the layout tries whole columns with group and map on the left and player and buffs above the hot bars on the right. It only uses those columns if every frame fits clear of the others. This preserves the chosen scale, manually sized frames and rolled-up chat strips. On a very small screen the layout keeps the arrangement with the least overlap it found. A frame wider or taller than the screen starts at zero on that axis.

`tests/lua_scripts_test.cpp` checks all 357 combinations of 17 screens, seven scales and three sets of frames. The full HUD must fit without overlap at 1280 by 720 and 125%, 2560 by 1440 and 250%, 1280 by 800 and 125%, 1600 by 900 and 150%, and 1080 by 1920 and 175%, including when frame sizes round to whole pixels. On a portrait screen too narrow for the middle stack and its margins, an automatically wrapped buff tray uses up to ten columns under the compass.

#### Moving and sizing frames

- Drag any spot that is not a button, slot or bar, or anywhere with Alt held. A drag on a piece covering its frame (group card, menu button, minimap) moves the frame (`hud.DragItem`).
- Scale is in the right-click menu. The chat's right and bottom edges and bottom-right corner resize it.

The right-click menu (Alt+right-click where the game has its own menu): Lock this frame / Lock all frames; Layout mode (frames that hide while empty, outlined); each frame's scale, opacity, reset position and size; Roll up or Expand, and hide; All frames (HUD scale, minimap, reset every position); Snap to grid.

Places, sizes and scales (`hud.pos.<window>`, `hud.size.<window>`, `hud.scale.<window>`, every `hud.*` key) are per character, in `ui-modern.txt` in the character's folder. Missing keys come from the shared `ui/settings/modern.txt`, so a new character starts from that layout. The layout copy window copies another character's.

#### Modern dialogs

Dialogs (`hud.Dialog`) have a title bar and close box and are always movable. Their background is opaque; Opacity fades the whole window.

For resizable dialogs, `opts.fitContent` gives the body the actual content area when the display is smaller
than the resize limits. Inventory keeps its actions at the bottom and scrolls the pages and balances above.
Advanced Inventory folds the sidebar into **Filters** when space is tight and reserves room for its commands.
The pregame character list also scrolls above its actions. Character creation stacks the two cards into one
scrolling pane if they cannot sit side by side.

- **Scale** (`hud.scale.<window>`): the right-click menu's Scale slider or Ctrl+mouse wheel.
- **Resize**: a dialog with `opts.resizable` resizes from its right and bottom edges and corner, through its own handles (`ui.EdgeButton`); ImGui's resize is off, since its grip would take the corner. The size is kept in `hud.size.<window>` in design pixels, so Scale zooms the whole window. A dialog sized to its contents has no grip.
- **Window dock**: a closable dialog has a roll-up button beside the close box (`ui.Begin`'s `collapseRight`); a click, a title-bar double click or the menu's Send to dock puts it in the window dock (`dock.lua`) instead of leaving a title bar on the screen. Kept in `hud.rolled.<window>`: by default a docked window that is closed leaves the dock, and is back in it when opened again or after a camp. The dock is a HUD frame (`WindowDock`) with one button per docked window, in the order they were docked; a click brings that window back where it was, in front, and the small X at the button's right end closes that window (through the owner's `hud.Dialog`, as its own close box: `opts.onClose` or `hs.ShowWindow(screen, false)`; Reopened Windows applies here too). It shows only while something is docked, and in layout mode, and moves, scales, resizes and locks as the other frames do. The buttons are all one width (the widest title's, 80 to 180 design pixels) and fill a grid: as many columns as fit on screen until the player sizes the dock (`hud.size.WindowDock`), then as many columns as fit within both that width and the screen, and as many rows as the buttons need. The dock is drawn as large as its buttons (`opts.grow`, which also works out the columns once from the design width): the player's width is the most it takes, so one docked window makes a small dock. It is off by default: Options > Windows > Window Dock (`hud.dock` "1") switches it on. Off, the dock is empty and dialogs roll up to their title bars as before. Plugin dialogs follow the switch too: a plugin's `ui.GetSetting` falls back to the pack's key. A plugin's dialogs dock too: `lib/hud.lua` keeps the dock's list in the pack's shared table (`modern.dock`, strings and numbers only), and the dock's click is taken by the owner's own `hud.Dialog`, since a plugin's settings are its own. A docked dialog begins an empty stand-in window (`###hud.dock.<id>`) each time it is drawn, so the dock drops an entry whose script stopped drawing it (`ui.WindowUp`); while it has entries the dock looks again every second (`ui.RedrawIn(1)`). Out of the game (character creation's Set Appearance), and for a plugin dialog drawn before any of the pack's, there is no dock: the dialog rolls up to its title bar as before.

- **Roll up**: a closable dialog has a roll-up button beside the close box (`ui.Begin`'s `collapseRight`); a title-bar double click or the menu's Roll up does the same. Kept in `hud.rolled.<window>`, across closing and reopening, unless Options > Windows > Reopened Windows (`hud.reopen`) is Always unrolled (`unrolled`): then a dialog closed in the game forgets its roll-up and opens unrolled (a camp does not count as closing; the windows come back as they were left). The default, Keep rolled up (`rolled`, or no setting), keeps it. Plugin dialogs follow it too: a plugin's `ui.GetSetting` falls back to the pack's key. A dialog forgets its roll-up when `hud.Dialog` is asked for it while closed; for the pack's game windows whose scripts stop asking then (the map, the inventory, the bags), `hud.Dialog` notes each one drawn rolled up in `modern.reopenWatch` (its key -> its game screen, since `opts.key` can differ), and `reopen.lua` (`hud.ReopenSweep`) forgets the roll-up of each one the game has closed (`hs.PeekWindowShown`, which does not claim the window). A plugin's dialog whose script stops drawing it while closed keeps its roll-up.
- **No roll-up**: questions to answer (confirmation, quantity, text entry, bazaar purchase, the server plugins' question) say `rollup = false`, as does any dialog with `closable = false`.

HUD frames have no title bar and do not roll up, unless their script gives them one: `opts.rollup` folds into the title bar the frame draws itself (`opts.titleHeight`, design pixels), kept in `hud.rolled.<window>`.

#### Close boxes

Every window that can be put away has a close box, which goes through the window's own close (`hs.ShowWindow(name, false)`): the merchant, bank, loot, trade and tradeskill windows end their sessions with the server. A window only the server closes (respawn choices) has none (`closable = false`). Modern frames have one only when they can be put away (`hud.Window` `opts.onClose`); gamepad windows have a round X next to B. A modern dialog's right-click menu has scale, opacity, Fades, Snap to grid, reset position and size, Send to dock and Close.

#### Grid snapping

Grid snapping (`lib/snap.lua`, `hud.snap`) is off by default. Find it in a frame or dialog's right-click menu and in Options > Interface > HUD & Windows.

- The grid (`hud.snap.size`, 4 to 64, default 10) is in design pixels, times the UI scale; it is drawn faintly while dragging. Shift places freely.
- **Moving**: the dragged window's nearest left/right and top/bottom edges land on the nearest grid line, or flush with the screen edge when nearer (`snap.Axis`).
- **Resizing**: the dragged right or bottom edge lands on the nearest line or screen edge, never below the minimum size (`snap.Extent`); left and top edges stay.
- A frame that lays itself out from the drag (`opts.onResize`, the hot bars) is not snapped, since its own rounding would leave it off the lines.
- A frame's drag tracks the unsnapped place, since each frame's mouse move alone would never reach the next line.
- A dialog is snapped from where ImGui's title drag put it before its `Begin` (`ui.FindWindowRect(name)`) and held with `ImGuiCond_Always`.
- Turning the grid on moves nothing until the next drag.

#### Transparency and fading

A window's transparency is its own Opacity (right-click menu) times Options' Window Transparency (`[Main] GlobalAlpha`).

With Fades ticked (`hud.fades.<window>`, off by default; the original's per-window Fades), it fades as CXWnd::OnProcessFrame does: to the Fade-to Transparency (`GlobalFadeToAlpha`) once the mouse has been away for the Fade Delay (`GlobalFadeDelay`), back while the mouse is over it, each over the Fade Duration (`GlobalFadeDuration`).

In Modern, **Options → Interface** keeps the manager links, **Profiles** and **Appearance** (the interface, its colors,
font and scale) in view. The rest is in panels as on **Graphics & Display**: **HUD & Windows** (refresh rate,
dock, grid, right-click menus, transparency, idle fading, group arrows, the pet window), **Targeting** (NPC level and class, the Tab
key, right clicks, the target ring), **Items & Spells** and **Map & Navigation**. **Interface Details** shows
what is loaded (`API.interfaces.Status`), and a note under **User Interface** when the chosen one did not load. The bodies are
`interface.*` in `options.lua`. **Controls** has the key list, at a set height with its own scroll bar, then the
panels **Mouse** (with **Mouse - Clicking**) and **Isometric Camera** (`controls.*`); on every page what is always in
view comes before the panels. **Audio** has Volume and Sound, then the panel **Individual Sounds**. **Gameplay** has
Character and Combat, then **Casting & Buffs**, **Movement**, **Items & Loot** and **Confirmations** (`gameplay.*`). `cur.aliases` gives a section other words a search finds it by, such as its old name.

Turn on **Fade while idle** under **HUD & Windows → HUD & Windows - Idle Fading** to set defaults for
this character. The feature starts off. By default each element has its own timer.
A new buff reveals its tray. Changing a hotbar page reveals only that bar.

- **Hotbar Manager → Global settings → All hotbars** controls the numbered bars. Choose **Use UI global**
  to follow Options, **Custom** for a separate set of defaults or **Off** to disable fading on bars that follow it.
- Enable **Fade numbered bars together** there to share the timer across bars using those settings.
  Hovering one bar or changing its page or assignments wakes all linked bars when that trigger is enabled.
  They fade out together and keep their individual active opacity. Bars set to **Custom** or **Off** and
  bars using the frame menu's **Fades** stay independent.
- In **EQ → UI Managers**, each element starts on **Use global**. Numbered bars follow **All hotbars**.
  Everything else follows Options, including the Spell Bar, Discipline Window and Actions.
- The **Network Bar** and **minimap** also follow Options. Right-click the Network Bar or Alt+right-click
  the minimap and open **Idle fading** for an override. **Window Fades** keeps the original hover-only
  behavior from **Options → Interface → HUD & Windows → HUD & Windows - Transparency**. **Use global** returns to the managed defaults.
- Choose **Custom** to set an element's own fade or **Off** to restore its usual opacity immediately. Choose **Use global** again
  to resume following the parent. Existing enabled manager fades open as **Custom**. A window that used
  the frame menu's **Fades** keeps its hover behavior while inheriting. Untick **Fades** to follow the shared settings.

In Options, **Idle opacity** shows a percentage (0% makes the element completely transparent).
**Stay visible** and **Fade duration** show milliseconds. The defaults are 3000 ms before fading and
500 ms for each transition. The limits are 30 seconds and 3 seconds respectively. Set the duration to 0 for an instant change.
The frame keeps its mouse area at 0%, so you can still hover it. A bar hidden by a visibility rule stays hidden.

Choose any combination of **Show on hover**, **Show on change**, **In combat**, **Have a target** and
**Have a pet**. While any selected condition holds, the element stays visible. The countdown starts when the
last condition ends or the element finishes fading in. Another change restarts the countdown.
Holding a slider or scrollbar under the pointer counts as hovering. For fading, **In combat** means
the server reports combat, melee auto attack is on, or ranged autofire (`/autofire`) is on. Combat-only
visibility, hotbar paging and nameplate combat sizes still use the server flag alone.

| Manager | Where to look | What triggers Show on change |
| --- | --- | --- |
| Buff & Song Bar | Design → Visibility → Idle fading, separately for each tray | An effect appears, disappears or is replaced in a visible slot. Timers, cure counters, remaining hits, sorting and blinking icons do not count. |
| Hotbar | Visibility for each numbered bar | The effective page or a displayed assignment changes. Stack counts, cooldowns and their check marks do not count. |
| Hotbar | Spell Bar → Customize → Fading, or Fading on Discipline Window and Actions | Memorized spells, discipline assignments or the active discipline, action buttons, tabs and social pages. |
| Unit Frame | Design → Frame → Visibility for each built-in frame | Changes to units, displayed vitals, assist warnings, effects or casts. Attached casts fade with Player. A detached Cast has its own settings. |
| Chat Window | Select a window in Filters | A new message or a tab switch reveals the window. **Ignore background tabs** restricts message triggers to the selected tab. Typing and selecting text keep the window visible. |
| Nameplate | Standard Names → Idle fading or Design → Shared defaults → Visibility | Standard names respond to caption, guild or owner line, color and target changes. Custom plates and Personal Resources track health, resources, target, marks and casts. Movement and elapsed cast time do not count. |
| Network Bar (F11) | Right-click → Idle fading | The connection enters or leaves **No reply**. Ordinary ping, packet loss, FPS, history and countdown updates do not count. |
| Minimap | Alt+right-click → Idle fading | Moving, entering a zone, changing zoom or rotation mode, selecting a Find result or toggling Find marks. The countdown restarts with each step, so the minimap stays visible until you stop. Turning in place, other moving markers and the game clock do not count. |

By default, messages in any tab reveal its chat window and restart **Stay visible**. To limit that to the
selected tab, open **Chat Window Manager → Filters**, select the window name and check **Ignore background tabs**
under **Idle fading**. The checkbox appears when **Show on change** is enabled in **Use global** or **Custom**.
Background tabs still mark unread messages, and switching tabs still reveals the window.

To let a window fade even while messages arrive in the selected tab, choose **Custom**, clear **Show on change**
and leave **Show on hover** enabled. When you finish typing or release a text selection, the countdown resumes.

For example, choose **Custom** and enable **Show on change** and **Show on hover** for the Buff Bar.
Set **Stay visible** to 5000 ms and apply the draft. A newly gained buff brings the tray back for five
seconds. If another buff wears off during that time, the five seconds start again. **Hide when empty**
still hides the tray when the last effect is gone. Enable **In combat** to keep the tray visible throughout a fight.

#### Close with Esc

Close with Esc (`lib/escape.lua`, `hud.esc.<window>`) is ticked per window in its right-click menu: frames that can be put away, dialogs and Options.

- On by default for the windows in `DEFAULT_ON`: inventory, AA, ability and spell books, bags, map, item and spell displays, and the reference and social windows (inspect, skills, tasks, guild, friends, bank, scripts, help, books and notes, tribute, leadership, titles, tracking, mail, group, bazaar and barter search).
- Off for the rest, such as prompts and the merchant, loot, trade, give and tradeskill windows, whose closing ends or cancels something.

The CLOSE_TOP_WINDOW key (Escape unless rebound) closes one ticked window per press: the one shown that was opened or clicked last. The client's own key windows go first (`ActionsUi::close_top_window`); a press nothing took is the UI's for that frame (`hs.TakeCloseTopWindow()`, true once). The key's other default command, CLEAR_TARGET, still runs.

#### Controls

Controls (`lib/widgets.lua`): buttons, check boxes, button rows, edit and combo boxes, sliders, gauges, lists, STML text, item slots and grids, tabs and coins. A list is a virtual table over `hs.ListInfo` / `hs.ListRow`, sortable and filterable.

A button with `opts.ask` (a function giving the question) opens a Yes / Cancel question on a click, and only its Yes clicks the child. The question goes away when `ask` gives a different question (another member selected), or the child is disabled or hidden.

Each control is bound to a game window's child by its ScreenID (the layout's `id`, not `name`): it reads what the child shows and hands clicks to it (`hs.ClickChild`, `hs.ListClick`, `hs.SetWindowText`, `hs.ComboSelect`, `hs.SetSlider`, `hs.SetTabPage`, `hs.PickUp`), so the window's own handler runs.

ImGui bindings they add beyond the first set: `InputTextWithHint`, `PushTextWrapPos` / `PopTextWrapPos`, `SetCursorScreenPos`, `TableSetupScrollFreeze`, `TableGetSortSpecs` and the `Sortable`, `BordersInner*`, `Hideable`, `Reorderable` table flags.

### Redone windows

Each entry names the window and what is particular to it; the `hs.*` calls behind them are in [scripting-reference.md](scripting-reference.md) and [ui-api-reference.md](ui-api-reference.md).

#### HUD windows

- **PlayerWindow**: level badge, health / mana / endurance, experience and AA experience, and the spell being cast (the game's CastingWindow). While auto attack is on: a pulsing red ring (`T.Panel`'s `glowWidth`), a red wash and a red level badge.
  The player HUD shows a parcel icon when deliveries are waiting and a warning icon when the parcel limit is exceeded. Hover the icon to read its status. A text indicator appears when the icon art is unavailable.
  In the Modern frame's right-click menu, **Mana readout** and **Endurance readout** each offer **None** (the default), **Percentage**, **Value** (current / maximum), and **Both**. The choices are saved separately in the Modern pack settings (`player.manaReadout` and `player.enduranceReadout`). Hovering either bar still shows its current and maximum values.
  The Modern frame's right-click menu opens **Cast Frame Settings** in Unit Frame Manager. Under **Cast → Cast progress → Visibility**, **Show cast bar** set to **Always** keeps the empty bar visible between casts. **Show pulsing bard songs** keeps the song name and **Pulsing** visible after the initial cast and while the bard keeps singing. Both are Hailstone extensions: RoF2's CastingWindow shows only during the cast itself. These settings apply whether Cast is attached to Player or has its own window. The former Player menu's choices (`player.alwaysShowCastBar`, `player.showPulsingSongs`) are Cast's defaults: **Show cast bar** starts at **Always** while the first is on, and **Show pulsing bard songs** follows the second, until either is set under Cast. **Stock** shows the bar only while a spell is cast, as **Casting** does.

- **TargetWindow**: con colour, health, target's target, the aggro meter (AggroMeterWnd's gauge 149 and labels 302..307; `aggro.lua` keeps the game's window hidden, and the EQ menu has no Aggro Meter row), and buffs with Spell Info on a right click or Alt + left click.

- **GroupWindow** has member cards and the invite, disband, accept and decline buttons. A left click on `Gauge<n>` selects the member. A left click on `PetGauge<n>`, used by the Modern card's green pet bar, selects their pet. Solo the window shows only with an invitation or a player to invite.
  The Modern frame's right-click menu and Gamepad's **Options > Interface** let you choose **None**, **Percentage**, **Value** (current / maximum), or **Both** separately for member HP, mana, endurance (stamina), and group pet HP. Member HP defaults to Percentage. The other group readouts default to None.

- **PetInfoWindow** has a separate HP readout with the same four modes, defaulting to Percentage. Right-click the Modern Pet frame or use **Options > Interface** in Gamepad. That Gamepad setting also controls the pet HUD readout.
- **Options > Interface > Pet layout** (in Modern's **HUD & Windows - Pet Window** panel) switches the Pet window immediately. Modern also has **Pet layout**
  in the frame's right-click menu and the dashboard's **...** menu. The choice is saved for each UI pack.
  - **Stock** (default) keeps the original 14 button assignments and any Unit Frame Manager design.
  - **Commands** puts Attack and Back off above the movement buttons and Taunt, Hold and Focus switches.
    Choose **List** for effect names, then **Icons** to switch back.
  - **Compact** keeps Attack, Back off, Follow, Guard, Taunt and Hold in two rows.
  - **Pack view** adds clickable health bars for up to two additional pets if the server supplies them.
    Clicking a pet targets it. Commands still go to the focused pet.
  - On Modern the arrow folds the commands down to Attack and Back off. **...** includes the remaining
    commands and asks before dismissing a pet. Unavailable commands are dimmed. A command already assigned
    to a Stock button can be dragged onto a hotbar. Switch to Stock to change the assignments.
    The three Modern dashboards default to a smaller window with the pet's name and HP on one line.
    To restore the larger illustrated header, choose **Show banner** from the right-click or **...** menu,
    or enable **Options > Interface > Show pet banner**. All three dashboards share the setting.
    Right-click the frame to choose the dashboard HP readout (both values and percentage by default)
    or hide the icon timers. The dashboard pages through up to 97 effects.
    Click an effect for spell information or right-click for the usual pet buff menu.
  - Gamepad adapts the layouts to the controller dialog. See [Gamepad](gamepad.md) for button assignments.
  Exact values appear when the server [supplies them](../server/README.md#group-and-pet-vitals). A percentage-only server still shows percentages in Percentage and Both. An unavailable value leaves its text blank. Choices are saved separately in each UI pack's settings.

- **BuffWindow** and **ShortDurationBuffWindow**: the defaults are the compact horizontal icon trays with remaining time under each icon, a transparent background, and no title bar or drag resizing. Icons fill from right to left and pulse near expiry.
  - Right-click an effect for Spell Info, Add to Blocked Buffs, Remove, and **Window options**. Alt + left click an effect for Spell Info directly. Right-click the title bar or an empty spot to open the options directly, or Alt-right-click anywhere in the tray.
  - **Layout** chooses Horizontal or Vertical. Vertical fills down and continues in columns. **Show spell names**, **Show slot numbers**, and **Show remaining time** can be set independently. In a legacy layout, **Show empty slots** reserves gaps up to the last occupied slot. **Show slot numbers in tooltips** also works with the visible numbers off. Both kinds of numbering use the effect's one-based slot in its tray.
  - **Show window background** and **Show title bar** are independent. The frame menu's **Opacity** controls the whole tray.
  - Turn on **Allow window resizing** to drag the left edge and change the width. A horizontal tray wraps to fit. For vertical icons without names, drag the bottom edge to change how many icons fit in each column. The grip shows on hover. Turning resizing off keeps the size. **Reset size** restores automatic sizing. **Icons per row** also returns horizontal trays to fitting their contents.
  - The `hud.*` settings are saved per tray and character (`lib/bufftray.lua`).

- **CastSpellWnd** (Modern Spell Gems): gem tiles with refresh shading and a spell book button after the last gem. The default is a single row with the window background and the original icon size. The **Vertical** setting fills down first.
  - On the bar and in the spell book, a green check means you have the [listed reagents](mechanics.md#reagents-on-gems) and a red cross means you're short. The mark sits opposite the gem number. Hover for carried/required counts alongside any recast time.
  - **Hotbar Manager → Spell Bar** and the frame's **Spell Bar settings...** open the [preset and customization controls](layout.md#modern-hotbar-manager). The preview uses the HUD's layout and paint code with its own gem records, example spells for empty slots and a simulated recast. It cannot cast, memorize or forget a spell.
  - The HUD reads applied settings only. `lib/spell_bar_settings.lua` tracks the settings revision and stages changed keys for the manager's normal Apply and Revert paths. Old frame-menu values retain their keys and units. Additional appearance settings under `hud.spellBar.*` travel with layout profiles. The [favorite spell IDs](ui-api.md) and menu toggle belong only to the current character.
  - Alt-right-click the bar for **Show spell names**, **Show window background**, **Show resize bar**, and **Icon size**. Spell names appear beside their gems. Hover a gem for its full name.
  - With **Show resize bar** on, dragging an edge or corner wraps the tiles into rows and columns. On a customized bar, a horizontal drag adjusts the width around the selected anchor. Hiding the grip keeps the layout. **Reset size** clears the wrap and custom widths and restores the default icon size and frame scale.
  - The options are saved per character with the Modern layout. Gem clicks and drags keep their usual actions in every layout.
  - Hold **Alt** to label every memorized gem at once with its gem number and spell name (a Hailstone addition; the original has no such labels). A single column, or two, puts the labels beside the gems, on the side with more room; a row, or two, puts them above and below, stacked where neighbours would overlap. A wider grid's inner rows put them over their gems, cut to the cell. Hovering a gem shows its own label the same way, in place of a tooltip, with the time left to recast under the name while it cools down.
  - **Tooltip Font Size** in the same menu (right-click the bar between or around the gems, or Alt-right-click it) sets the size of the gems' labels, hovered and Alt, 10 to 30 px; 20 by default.

- **HotButtonWnd**..10, **CastingWindow**, **EQMainWnd**; **CompassWindow** (a heading band).

- **Chat windows**: tabs, the channel chip, the chat menu.
  - A button at the strip's right end folds the window into its tab strip.
  - Always Chat Here (`hs.ChatSetAlwaysHere`, `hs.ChatInfo`'s fifth value) picks the window Enter and '/' start a line in; the main window by default.
  - In the Chat Window Manager, select a tab and open **Appearance** to set its font face and text size. **UI default**
    uses the UI's font face. Other options come from the UI font list, including Hailstone's Roboto. Set the active
    tab's size with `/chatfontsize`. Bold sizes (5, 6 and 10) use the face's bold file when available. A saved font
    face (`ChatWindow<n>_FontFace` in the character's UI ini, `hs.ChatFontFace` / `hs.ChatSetFontFace`) that is missing
    from the system falls back to the UI's face.
  - Under **Formatting**, use **Timestamps** to choose **Off**, 12-hour with seconds (`[09:07:43 PM]`),
    24-hour without seconds (`[21:07]`), or 24-hour with seconds (`[21:07:43]`) for that tab. Each tab keeps its
    own (`ChatWindow<n>_Timestamps` in the character's UI ini, `hs.ChatTimestamps` / `hs.ChatSetTimestamps`), and it
    applies to the tab's existing lines too, using each line's local arrival time. Off is the default.
    A tab with no format of its own yet (a profile from before per-tab timestamps, or a new tab) follows the Modern
    pack's old shared setting (`chat.timestamps`, where a saved `1` is 24-hour with seconds) until one is picked.
  - Each window and tab keeps its own last 1000 lines (Hailstone's limit).
    The client routes pending lines before retiring the oldest line in the receiving tab. At 32 full tabs,
    a message in one tab leaves the others intact. Closed tabs yield space first when a new tab needs it.
    A chronological log preserves the chat history file order. Per-tab sequence indexes let incremental
    reads skip unrelated history. Unrouted messages are bounded separately at 32000 lines between reads.
  - A tell window flashes once when another player's tell comes in (`hs.ChatWindows`' `tellsIn`).
  - A window reads only the lines since its version (`hs.ChatText(slot, version, names, stamps, true)`), and everything again (`reset`) when its lines changed otherwise. Line wrap and height are cached until the width or font change, and a line's parse is kept by its text (a tab shown again is not parsed again; the cache is emptied past 3000 parses). A tab whose lines are not measured yet is drawn in one frame: `ui.TextRows` counts each line's rows as the wrap would, a line out of sight takes its rows times one row step as its height, and only the lines in sight are wrapped and drawn. The output's scroll bar is decided before its child begins, from the heights known so far (a line not measured counts one row: the row step once it is known for the key, else the caller's estimate). Known gaps: a switch's own frame still draws at the previous scroll position (ImGui applies a scroll change at the end of the frame), and a tab whose wrapped rows outnumber its lines can show its scroll bar a frame late. A word wider than the output (a long name or a run with no space) is broken where the row ends, at a character's start, as ImGui's own wrapped text breaks it.

- **InventoryWindow**: the worn grid, numbers by EQType, carried slots, coins. The **Change Appearance** icon beside the character header opens the appearance editor. **Dye** opens the Armor Dye window. Testing: `test.inv.page=character|stats|bandolier|currency`.
  - An item or coin dropped between the worn slots goes to `IW_CharacterView`: CInventoryWnd::HandleLButtonUp's auto-equip (eqstr 5290 when it stays), or the coin back to the purse.
  - The paper doll's art is Hailstone's own (`lib/dollart.lua`), not the stock window's animated class figure: a dark plate behind the whole worn grid and the character's class banner in the middle two columns of rows 2 to 5, with a glow, a turning halo and rising motes in the class colour. The pictures are packaged PNGs named by their content (`API.assets.InterfaceImageByHash`); a client without that read draws the plain slots. The art reads nothing that changes without its own redraw, which it asks for every 0.1 s (`ui.Clock`, `ui.RedrawIn`): a cached HUD keeps a window that draws only the art until then. Both worn and carried slots default to 36 px (`H = 552`), adjustable from 32 to 64 px via **Options > Interface > Inventory Slot Size** (`inventory.slot_size`); resizing the window scales the paper-doll slots up to 64 px. Tests: `tests/inventory_doll_art_test.cpp`. A headless box's Inventory shown on the display has this art too: the box names each picture by its verified file, which the display loads.
  - Stats page: every attribute and resist as total, base, heroic and cap, item bonuses, and `hs.CharacterStats`'s regeneration, unbuffed pools and defense (`app/lua_ui_stats.cpp`).
  - Bandolier page (Hailstone's: the stock window has none), drawn from `lib/bandolier.lua` over the hidden BandolierWnd.
  - Alt. Currency page: "Show all" (`AltCurr_DisplayMissingButton`), card click selects that row of `AltCurr_PointList`, Claim and Reclaim are `AltCurr_CreateItemButton` and `AltCurr_ReclaimButton`.

- **MapViewWnd** (`map.lua`, over `hs.DrawZoneMap`):
  - resizable; wheel zoom around the cursor (around the player while following); drag to pan;
  - the Zone and World views keep their zoom and centre when the map closes, until zoning or logging out;
  - Fit / Follow / Labels / Auto Z, and your own markers per zone in `map.markers.<zone>`;
  - **Layers**, beside Breadcrumb trail: a dropdown with a checkbox per layer (Base, 1, 2, 3; the original's Visible row, `MVW_Layer<n>Button`) and the layer new lines and labels go on (1, 2, 3; its Active row, `MVW_Layer<n>ActiveButton`). Picking a hidden layer to edit on shows it, as Gamepad does. The choice is the shared map view's, so the minimap follows it. NPC and other spawn marks show whichever layers are on. Hiding a layer keeps the view's centre and scale;
  - with Labels off, hovering an add-on dot shows its name if the marker opts in;
  - right click: Find a path here (`hs.FindMapLocation`), the cursor's /loc and distance; Edit opens the map toolbar;
  - the side panel's Find page is Hailstone's Find window (`app/lua_ui_find.cpp`, docs/navigation.md "Find"); its NPCs button marks the listed NPCs on the map.
  - `/mapfilter` draws MQ2Map-style spawn and ground marks directly in the shared C++ map view, on the large map and minimap; there are no pack-owned filter controls.
  - The places of mobs, corpses and ground objects on every map are looked up every 0.25 seconds (`kMapLook`, `app/lua_ui_map.cpp` `map_markers`), at once after a new target, filter, zone or server policy. In between the marks move with the map. You, your group and the target line's start move at every draw, and what the server hides goes at the next draw.

- **Pack1..10, BankPack1..24, SharedBankPack1..2** (`bags.lua`): one window per bag slot (Pack<n> is general slot 22 + n, BankPack<n> bank slot n - 1, SharedBankPack<n> shared bank slot n - 1), so a bag always opens in its slot's window, with the place, size and Esc setting it was left with; a larger bank needs only longer lists. A bag whose slot is picked up or swapped for another bag closes. Rows of up to five. Resizable (Hailstone's): a set size (`hud.size.Bag<n>`) fits as many slots to a row as its width holds.

- **ExtendedTargetWnd** (`lib/xtarget.lua`, which takes a plugin's part on each row, docs/plugins.md): filled / available slots, a row for every server slot (empty ones faint) with its role unless an auto hater, six rows tall until resized. Right-click adds Hailstone's Auto expand (`hud.expand.ExtendedTargetWnd`), which grows the frame down to the last filled slot.

- **PetInfoWindow**: right-click a buff for Spell Info or Add to Blocked Pet Spells, or Alt + left click it for Spell Info. Removable beneficial buffs also offer **Remove**. The icon clears when the server updates the pet's buffs.

- **SpellBookWnd** (`spellbook.lua`, over `hs.SpellBook`): search, sort, filters, categories, list or grid, spell display text.
  - Spell sets: load, edit, delete, New set or From gems. The twelve-slot editor takes drags, double-clicks or the spell's menu and saves without memorizing; a spell dropped on a set's card joins that set.
  - A gem strip takes drags; only an empty gem takes a spell, as StartSpellMemorization without replace (`hs.SpellBookMemorize` refuses a full one). The spell bar takes them too; its book button's right click lists the sets.

- **SpellDisplayWindow**: Modern and Gamepad share the Spell Info window. **Spell Slot Details**
  (`show_extended_spell_data`, a Hailstone extension: the original's window shows none of these lines) is on by default
  and saved per character. In Modern Options, search for **Spell Slot Details**. In Gamepad Options, open **QoL**.
  It adds recovery and recast times, range and area range, effect slots, and landing and
  wear-off messages when present. Spell details in the books use the same setting.
  The level, skill and mana lines follow the level the spell book shows (`GameConnection::spell_level_needed`), so on a
  multiclass server they also appear for a spell of another of the player's classes. A spell the player cannot use
  shows none of the three, as in the original.

- The **minimap** (`minimap.lua`): `hs.DrawMinimap`, zone name, clock, the Find window's NPC marks. A click opens the map,
  or with the QoL tab's switches targets the NPC whose mark it is on (Shift + click walks there). Its zoom steps are
  ranges of 40, 60, 80, 100, 150, 225, 300, 600, 1200 and 2400 map units, saved as the range (`minimap.range`); the
  older `minimap.zoom` (a place among 150 to 2400) is read once for a player who has no range yet.

#### Item slots

Slots act as classic's (`lib/items.lua`): the same button phases, and drags to hot buttons.

- A left click with Alt held shows the item's display instead of picking it up, as the right button held does (the original's, CInvSlot::HandleLButtonUp @0x695670; docs/mechanics.md "Right click and use"); the slot reports it as `"rightheld"`, and `hs.ClickSlot`, `hs.BagSlotClick` and `hs.ClickChild` check the modifier for callers that pass `"left"`. An inspected player's item and a bank slot past the open window's count take no Alt + left click.
- Inventory and bag slots take the left click on release (CInvSlot::HandleLButtonUp).
- Holding the left button half a second, or dragging off, puts a hotbutton for it on the cursor (`hs.ClickSlot(slot, bag, "leftheld")`, `hs.BagSlotClick(window, i, "leftheld")`; CInvSlotWnd::HandleLButtonHeld, `game::inventory_hot_button`).
- That hotbutton is an item link (type 12) that follows the item, found by serial, else item id (`game::hot_button_item_slot`). A link found by its id takes that item's serial and the hotbuttons are saved (on the file thread), as CHotButtonWnd_UpdateButtonStates @0x5516c0 does (FindItemByGUID, then FindItemByID; on the id match the record takes the item's GUID and SaveHotButtonsToIni runs; with neither the button shows eqstr 0x1952). Hailstone looks at every bar's current page (`ActionsUi::rebind_item_links`), the original at the open bar windows' pages. With Alt (the original's keyboard flags & 0xc), or on an empty slot, it is the slot itself (type 5, top-level slots only).

#### Click casting

**EQ → Character → Click Casting**, `/clickcast` and **Options → Controls** (Modern: **Mouse - Clicking**) all use the same
`ClickCastingWindow` in both packs. The editor in `click_casting.lua` and
its helper in `lib/click_casting.lua` reuse the [spell view](ui-api.md#click-casting). The view's owner
changes when the character settings reload so an unfinished edit cannot transfer to the next character.
The group and raid windows ask for a preview only on the hovered row. A consumed gesture suppresses the
frame's regular action. The preview can change with distance or recovery and marks the hovered window
volatile while click casting is active.

The C++ binding model lives in `app/click_casting.cpp`. The editor, save and cast check the same
primary and alternate keyboard assignments. The field registers every time it draws, including when
the pointer is elsewhere. The key map waits for the paint that receives a middle or side button
over the UI, including when ImGui queues a modifier and the pointer move for separate paints.
Unclaimed buttons reach the key map on the next update. Each UI frame checks the modifiers of a
held cast even when the pointer has left the member row.
`GameConnection::click_cast_member` resolves the member and checks the spawn identity again at release
and before sending. See [Click casting](mechanics.md#click-casting) for the player rules.

#### Group roles

In a group, right-click a member's name in the Group window, or your own in the Player window, for Main Tank, Main Assist and Puller toggles, in both packs (`hs.ClickChild("GroupWindow", "Gauge<n>", "right")` / `hs.ClickChild("PlayerWindow", "PlayerHP", "right")`, true when it took the click).

- Role icons beside the names, full names on hover. Icons and checks follow the server's replies.
- Only the leader may change them; a mercenary's Main Assist and Puller rows are greyed.
- The menu has no "Window" row. In the modern pack the layout menu is a right click elsewhere on the frame, Alt-right-click on the name, or a right click on the name when solo.
- In the gamepad pack, Y on a Group window row opens it (docs/gamepad.md).

Rules: docs/mechanics.md "Group roles". The controls use the GroupWindow / PlayerWindow models (`app/lua_ui_hud.cpp`) and the `OP_GroupRoles` sender `/grouproles` uses. `ui.StyleVar.WindowMinSize` is bound for windows under ImGui's 32 px default.

#### Offscreen group indicators

**Options > Interface > HUD & Windows > HUD & Windows - Group Arrows** (Gamepad: **Options > Interface**, offscreen group indicators) is a
Hailstone convenience, off by default. Enable
**Show Offscreen Arrows** and click the pin on a Modern group card, or right-click a member's name and choose
**Show offscreen arrow**. On Gamepad, press Y on the member in Group. Anyone can pin another member.
Selecting a pin leaves your target and group roles alone. A filled pin stays on the card while the member
is in view. The edge labels themselves take no clicks. **Show All Members** hides the pins and tracks
everyone eligible. Turn it off to use your previous selections again.

An arrow shows which way to turn from the camera. **Behind** means the member is behind the camera.
By default, blue with an up chevron means higher, amber with a down chevron means lower, and green with an equals sign
means level. Height compares the members' feet in world units. A small difference counts as level even
when the models are different sizes. This is a bearing, with no path or floor detection.

Use **Customize Indicators** in either pack to choose what you see.

- **Arrows** lets you pick a shape, change the inset, or remove the label background. Drag **Indicator Scale**
  to resize arrows and labels together from 60% to 180% of their normal size at your UI scale. Auto puts
  each arrow where the bearing meets the edge. Restricting the edges moves the arrows without changing
  where they point.
- **Labels** lets you combine a name or F-key, Behind, elevation, 3D distance between feet and HP
  percentage when known. Turn off all five for arrows alone. The arrow colour still shows elevation.
- **Opacity and Fade** can dim distant members. For example, start at 50 units with a fade distance of
  100 and a minimum of 25%. At 100 units an indicator retains 62.5% of its opacity. At 150 units and
  beyond it retains 25%. A minimum of zero hides it at the end of the fade.
- **Colors** opens the picker for each height cue, the main text and the background. **Default Colors**
  resets just these five colours.

The character's `hailstone.ini` stores the following display options. Colour values are decimal RGB
integers in the file, shown here in hexadecimal.

| Setting | Default | Effect |
| --- | --- | --- |
| `display.group_indicators` | 0 | Enable the overlay and its controls |
| `display.group_indicator_all` | 0 | Show all eligible members instead of individual pins |
| `display.group_indicator_placement` | 0 | Auto, sides, top/bottom, left, right, top or bottom (0–6) |
| `display.group_indicator_shape` | 0 | Arrow, chevron or triangle (0–2) |
| `display.group_indicator_size` | 100 | Scale arrows and text together (60–180%) |
| `display.group_indicator_height` | 4 | Count differences up to this many world units as level (0–30) |
| `display.group_indicator_inset` | 10 | Space from the 3D view's edge in scaled UI pixels (4–80) |
| `display.group_indicator_background` | 1 | Draw a panel behind each label |
| `display.group_indicator_name` | 1 | Identify members by name or key |
| `display.group_indicator_elevation` | 1 | Show the elevation symbol and text |
| `display.group_indicator_numbers` | 1 | Show the amount above or below |
| `display.group_indicator_compact` | 0 | Label by the member's F2–F6 key instead of name |
| `display.group_indicator_rear` | 1 | Label members behind the camera |
| `display.group_indicator_distance` | 0 | Show 3D distance in world units |
| `display.group_indicator_health` | 0 | Show known HP percentages |
| `display.group_indicator_opacity` | 100 | Base opacity (20–100%) |
| `display.group_indicator_fade` | 0 | Distance to start fading (0 off, up to 2000 units) |
| `display.group_indicator_fade_span` | 100 | Additional distance to reach the minimum (10–1000 units) |
| `display.group_indicator_fade_min` | 25 | Percentage of base opacity retained (0–100%) |
| `display.group_indicator_color_above` | `#82D2FF` | Higher members |
| `display.group_indicator_color_level` | `#B1EFD8` | Level members |
| `display.group_indicator_color_below` | `#FFBD85` | Lower members |
| `display.group_indicator_color_text` | `#F1F7FF` | Name, Behind, HP and distance |
| `display.group_indicator_color_panel` | `#0E121B` | Label background |

Pins follow names across row changes and zoning. While the new zone's roster is pending, pins stay
selected and arrows stay hidden. A refreshed roster drops pins for missing members. Leaving the group,
disbanding or switching characters clears the pins.
A missing, dead, offline, invisible or out-of-zone member has no arrow. The map's marker permission and vanilla
mode apply. A member inside the camera frame has no arrow even if a wall hides the nameplate. The overlay
moves labels around windows and other arrows, uses an F-key when a name is too wide, and skips a label if
there is no room. A headless box drawing its Group window remotely has no local overlay or pin controls.

The group window exposes `Hailstone_GroupPin1` through `Hailstone_GroupPin5`. Read the checked value with
`hs.UI.windows.ChildState` and toggle with `hs.UI.windows.ClickChild` using the left button. The native
overlay (`app/group_indicators.cpp`) uses the current unjittered view on each rendered frame, independently
of the cached Lua windows. It skips marker permission queries for members in view or fully faded out.
For offscreen candidates it reuses an owned spawn snapshot, checks permission on every frame and
rechecks the actor and bearing after callbacks.

#### Group invite, Auto-Inventory and unit frame children

- **Group invite** (`groupinvite.lua`, Hailstone): a popup in the upper middle while an invitation waits, showing the inviter (GroupWindow's `Hailstone_Inviter`) with Accept and Decline (FollowButton, DeclineButton). Its X dismisses that invitation.
- **Auto-Inventory** (Hailstone, not the original's): a button in the inventory and bank windows (`Hailstone_AutoInventory` on InventoryWindow, BankWnd / BigBankWnd), enabled while the cursor holds an item. It runs `/autoinventory`: a worn slot that takes it, a free general slot, else a bag; "no open slots" otherwise.
- **Unit frame children** (Hailstone, not the original's; the Unit Frame Manager's frames read them, `app/lua_ui_hud.cpp`, `app/lua_ui_player.cpp`):
  - GroupWindow `Hailstone_PartyMember1` .. `Hailstone_PartyMember5` (the n-th other member): text `class,level,flags,distance,owner`. Class and level are the visible spawn's (0 for an anonymous or unseen one); `flags` is a sum of 1 leader, 2 mercenary, 4 offline, 8 linkdead, 16 the current target; `distance` is in units with one decimal, -1 when the member is not in view; `owner` is a mercenary's owner, empty otherwise. No text with no such member.
  - CastingWindow `Hailstone_CastTimeRemaining`: the cast's time left in milliseconds as text, empty when not casting or with no cast time known.
  - ExtendedTargetWnd `ETW_UnitFrameAggroPct<n>` (slot n from 0): our share of the slot's hate as `"<pct>%"`, only once the server has sent it for that slot (`ETW_AggroPct<n>` shows the stock label).

The groups below are redone too, each window a resizable dialog (or frame) over its game window's children, with a helper library per group.

#### Items and trading

Helper: `lib/trade_common.lua`.

- **MerchantWnd**: sortable goods table with search, "Usable only" (MW_UsableButton) and "Affordable only"; coin prices dimmed when unaffordable; Buy or Sell and Inspect. Modern checks a clicked row against current stock and refreshes changed goods before accepting another click. Buy and Inspect for a merchant item are available only while its selection is visible through the filters. Inventory items can still be sold. Both packs show Parcels only where offered and omit the unsupported Recover tab. Right-click an incoming parcel to inspect its item before retrieving it. On MerchantWnd, ChildShown for MW_ParcelPage reports parcel availability. MW_Session text identifies the current opening and MW_SendStatus text gives the local item refusal, including after a quantity choice. A money submission does not confirm delivery. The server reports the result in chat.
- **TradeWnd**: both offers side by side (stacked when narrow); accepted sides framed, status from `hs.TradeState()`.
  Your offer shows exact coin counts with space between each denomination and its count. The coin buttons wrap
  into two columns or one when the offer is too narrow for all four across.
- **GiveWnd**. The native shortcut for offering the cursor item to the target is hidden for service NPCs that
  refuse direct hand-ins, including personal and guild tribute masters. Use Donate in the tribute master's window.
- **BankWnd** and **BigBankWnd** (`bank.lua`): rewrapping slots, a dimming search, shared bank, banked coin.
- **GuildBankWnd** shows the shared selection above the filtered lists. The bank session, selected slot and
  selection revision own quantity and member questions. A full refresh or an update to that slot clears the
  selection and invalidates the answer even if the player selects the same key again.
- **QuantityWnd**: number box, 1 / Half / All, where the game puts it.
- **ItemDisplayWindow**..#6: one scrolling card: flag chips (Collectible and No Destroy too), class / race / deity / slot lines, a stat grid that folds as it narrows, heroic bonuses, description.
  The deity line uses the item's RoF2 restriction mask. Bit 0 is Agnostic, and bits 1–16 correspond to deity IDs 201–216.
- **LootWnd**: filled slots as tiles, Loot All.
- **SkillsWindow**: sortable, searchable list.

Testing: `HAILSTONE_COMMERCE_TEST=merchant|bank|give:<item id>` near the NPC.

#### Dialog windows

Helper: `lib/dialogs_kit.lua`.

- **ConfirmationDialogBox**: Yes is primary; Enter does not accept.
- **LargeDialogWindow**: the server's STML text, scrolled. Both shipped interfaces display `<table>`, `<tr>` and
  `<td>` as aligned columns and rows. Cell text keeps its colours and wraps to fit the column.
  - The tables read (`lib/stml_blocks.lua`, an identical copy in each pack) are a subset of what RoF2's
    `CStmlWnd::ParseSTMLTable` @0x8826a0 reads: `<th>` is read as `<td>`, attributes on `<table>`, `<tr>` and the
    cells are ignored, and `<thead>`, `<tbody>` and `<tfoot>` are skipped (EQEmu's `#npcstats` sends `<tbody>`).
  - Not read yet: `<caption>`, `<colgroup>`, `<col>`, `rowspan` and `colspan` (docs/todo.md).
  - A table outside the subset, or malformed (an unclosed cell or row, text between cells, a nested table, more than
    64 cells in a row), stays in the surrounding text, so its contents still show. The text is read in one pass.
- **TextEntryWnd**, **EditLabelWnd**, **TipWindow** (earlier tips).
- **NoteWindow** and **BookWindow**: paper-toned pages, side by side or stacked.
- **AlarmWnd**, **BreathWindow** (a frame; the air bar pulses in its last quarter), **RespawnWnd**.
- **ColorPickerWnd**: preview, hex, red / green / blue, presets.
- **BodyTintWnd** opens with **Dye** in Inventory in both shipped UI packs. Choose a brush color and apply it to an equipped slot's **Dye** swatch. The preview renders the local character's equipped armor with the draft colors. Drag the model to turn it, or use the right stick in Gamepad. **Reset** and closing the window discard unsaved edits. **Save Dye** sends the selected changes to the server and requires one vial per changed slot. A slot counts as saved when its wear change comes back, or when the server's empty OP_Dye reply arrives (EQEmu sends it only after every slot was dyed, and can drop a wear change it thinks unchanged).
- **BugReportWindow**, **ClaimWnd**.

#### Progress windows

Helper: `lib/progress.lua`; `P.Rows` draws a list child as custom rows, reading `hs.ListRow` only for rows in view.

**AAWindow** (`lib/aa.lua`, which takes a script's part on each row, in the details and under the header; docs/plugins.md):

- One list of all four tabs' abilities (AAWindow's `ModernList`): a deliberate difference, the stock window shows one tab at a time.
- Search, and tab, category and owned filters.
- Columns: tab, era (expansion; sorts by `ModernList`'s eighth column), active or passive, rank, cost. Text is a font size up.
- Details pane from AAWindow's `Modern*` children (`app/lua_ui_progress.cpp`): rank, next cost, required level, prerequisites, reuse; Train / Train all / Hotkey.

The AA list's columns:

- Sorted by name at first; a header click sorts by it (again reverses), a header drag moves it.
- A header's right edge resizes against the next column, with minimum widths. The ability column takes what the others leave.
- Narrow windows shrink columns to fit without changing what is kept.
- Kept as `aa.columns`, `aa.sort` and `aa.widths` (design pixels, never the ability column's).
- **Reset columns** restores default widths, order and name sort.
- Headers and rows use the dialog's scale and the same row bounds (scroll bar and a script's reserved area included); each cell clips its text.

The other progress windows:

- **LeadershipWindow**, **TitleWnd**.
- **TrainWindow**: search, sort, value bars, prices.
- **TradeskillWnd**: recipe search, favourites, container, components with what you carry (green or red) and how many you can make, Combine / Combine N / Combine All / Stop (Hailstone's `Combine*`, `ComponentList` and `MakeableLabel` children), Auto-Inventory / Experiment.
- **TrackingWnd**: con toggles, search. Toggles and sort are a ranger's only. They run `/trackfilter`, `/tracksort`, `/trackplayers`, `/trackpets` and `/trackmercs` as CTrackingWnd::WndNotification does, so they print and save. Auto update is the option `track_auto_update` (`[Defaults] TrackAutoUpdate` in options.ini).
  Both packs enable `TRW_StopButton` while tracking a spawn, even before the list arrives. It runs `/stoptracking` and closes the window. `DoneButton` only closes it.
- **SkillsSelectWindow**, **CombatSkillSelectWnd** and **SpellDisplayWindow**..#6.
- **AchievementsWnd** and **AchievementWnd**: `achievements.lua` in both packs (see `lua_ui_achievements.cpp` below).

Testing: `test.open.<screen>=<seconds>`, `test.select.<window>.<list>=<row>`.

#### Social windows

Helper: `lib/social.lua`.

- **FriendsWindow** has Friends, Ignored and [Recent Teammates](mechanics.md#recent-teammates)
  tabs. The Players menu and `/recent` select the Recent tab directly.
- **RaidWindow**: twelve reflowing group cards, ungrouped players above, roles, search, the invitation banner. Leave and Make Leader ask first, Make Leader naming the selected member (Hailstone, as the gamepad pack).
  Both packs offer Invite Expedition and Invite Task before the first member joins. These use the native roster buttons and need no target.
  - A member dropped on a card, or "Move here", is selected in the game's list and that group's button pressed. The game enables those buttons only in a locked raid, so an unlocked raid's leader gets it locked first. A full group refuses the drop.
- **RaidOptionsWindow**, **LFGuildWnd**.
- **GuildManagementWnd**: roster, notes, message of the day, ranks. Promote, Demote, Make Leader and Remove ask first, naming the selected member; selecting another member puts the question away (Hailstone, as the gamepad pack).
  - Guild starts closed on a fresh layout. Each character's UI.ini saves whether the window was open when they camped. Modern also restores whether it was rolled up.
- **InspectWnd**: worn grid and gear by name.
- **MailWindow**, **MailAddressBookWindow** and **MailCompositionWindow**.
  - Empty Trash uses a client-owned confirmation with Cancel focused. It names the mailbox and includes every
    trash message, even when a search hides some rows. A changed set of IDs requires fresh confirmation.
- **GroupSearchWnd**: your post (as player or group) beside sortable, searchable results; a group's members and wanted classes under it.
- **GroupSearchFiltersWnd**, **GroupMentorWindow**.
- **FellowshipWnd**: members and campsite pages. Make Leader, Remove, Leave, End Fellowship and Destroy Camp ask first through the confirmation dialog (the shared model's question, naming the member); the packs add no question of their own. Its tab box is the script's own (the model keeps no page): `test.tab.FellowshipWnd.Subwindows=n`.
- **SocialEditWnd**:
  - button preview, colour swatches;
  - each line's command with a kind badge, a wait box for its `/pause`, move / empty buttons;
  - a cooldown box for the `/timer`, and a timeline of when each line runs;
  - examples, Revert / Cancel, Ctrl+Enter to accept, a Commands / Lua switch;
  - Tab completes the game's slash commands;
  - toolbar: Test, Put on bar (or drag the preview), Copy and Paste share text, "running" with Stop;
  - a pasted Lua social goes to the Lua editor unsaved (global `hailstone_social_draft`);
  - line parsing is `lib/social_lines.lua`; the gamepad pack's copy is kept the same by a test.
- The **Lua Social editor** (`luasocial.lua`, `hud.pos.LuaSocialWnd`). Its Commands / Lua switch turns `mq.cmd` and `mq.delay` lines back into command lines.
- **IconSelectionWnd**.
- **CombatAbilityWnd**: the active discipline and eight ability tiles with reuse shading; right-click menu; drag to a bar. `test.draw.CombatAbilityWnd=1` draws it for a class the game refuses it to.

Testing: `test.click.<window>=child,list:row,tabs=page,edit~text`, `test.lfguild.page`, `test.mail.tab`.

#### Quest windows

Helpers: `lib/quests_kit.lua`, `lib/quests_board.lua`, `lib/task_journal.lua`.

- **TaskWnd** and the **Quest Tracker** (see "Quest Journal and Quest Tracker" above).
- **TaskSelectWnd**: offers as cards, the description's `[n,text]` steps numbered.
- **DynamicZoneWnd** and its lockouts, **DynamicZoneSwitchListWnd**.
- Adventures: Alt+V opens the status without a recruiter. Request/offer controls, a confirmed Leave, seven-column theme stats, a category/risk leaderboard with tied ranks.
- PvP stats and leaderboard.
- **TributeBenefitWnd** and **TributeMasterWnd**.

Testing: `test.tab.TaskWnd.TaskSubwindows=2`, `test.tab.TributeBenefitWnd=guild`.

#### Market windows

Helpers: `lib/markets.lua` (coin chips; `M.Table`, a sortable, filterable table over a copy of a list child's rows) and `lib/markets_points.lua`.

- **BazaarSearchWnd**: filters in a side column; results sortable by item, quantity, price, trader or a picked stat; double-click buys, right-click inspects (Alt+right-click previews), Alt+left-click inspects.
- **BazaarWnd**: Ctrl+Shift+left-click an item icon to open Bazaar Search and look up its name with default filters
  (a Hailstone extension). The selection and draft remain in place. The shortcut waits for the current search to finish.
  When the Trader window has loaded its slots, `BZW_WaresList` can be read through `hs.ListInfo` and
  `hs.ListRow` while the window is visible or hidden. Each row's `texts` contains the zero-based `BZR_BazaarSlotN`
  suffix, item name, current quantity, configured price in copper, live flag (`"1"` or `"0"`), item ID,
  one-based Trader's Satchel ordinal, and the server serial (empty when unavailable).
  With eight columns, `hs.ListClick` selects the exact displayed copy by its zero-based list row index.
  The slot suffix can differ from the list row index, and a stale row whose slot no longer contains its serial won't
  select a replacement. The regular buttons save a price for the selected copy. While Trader is active, exact
  listing actions require a unique item ID among the Trader's Satchels to avoid stock EQEmu's grouped updates. The
  `BZW_RefreshWares_Button` child silently refreshes satchel contents when Trader is inactive and keeps the same
  item selected if it remains in a satchel. Check the eight-column capability before querying that child's state.
- **BazaarConfirmationWnd**, **BarterWnd**, **BarterMerchantWnd**, **BarterSearchWnd**.
- **PointMerchantWnd** and **NewPointMerchantWnd**: right-click inspects, Alt+right-click previews, and Alt+left-click inspects too.
- **MarketplaceWnd**: category tree, the shelf as grid, list or landing page, quantity, buy pages and 3D preview (`hs.ItemPreviewImage(w, h, "marketplace")`).
- Mercenary windows: MMTW_MerchantWnd, MMGW_ManageWnd, MIW_InfoWnd.

Testing: `test.open.<screen>=1`, `test.draw.<screen>=1`.

#### Information windows

- **JournalNPCWnd** and **JournalCatWnd** (`journal.lua`): NPCs beside their lines, category filter, search, keep a journal, Save; the category editor. Both lists multi-select with Shift / Ctrl and sort by header (`W.List` `opts.multi` / `opts.headerClick`).
- **HelpWindow** (`help.lua`): Back / Contents / Reset Tips / Customer Service; href links followed (`lib/stml.lua`).
- **StoryWnd**: stories beside the page, "show new stories"; links followed with no Back.
- **AlertHistoryWnd**: toggled by the alerts key (Shift+H by default).
- **ZonePathWnd** (`zoneguide.lua`). Find is the map's page.
- **TributeTrophyWnd**: personal or guild view, numbers as tiles, both benefit lists, Upgrade / Downgrade / Modify.

Testing: `test.open.<screen>=1` (JournalNPCWnd, JournalCatWnd, AlertHistoryWnd, TributeTrophyWnd); `test.draw.<screen>=1` (ZonePathWnd, which the game opens only with a zone guide path; TributeTrophyWnd).

#### HUD extras

Helpers: `lib/hudx_tiles.lua`, `lib/hudx_blocked.lua`.

- **Network Bar** (`NetworkBarWindow`): press F11 or choose **Network Bar** in the EQ menu. It starts hidden.
  **Compact** shows ping and FPS, **Signal** shows ping and incoming packet loss, and **History** shows ping and FPS
  with inline trends for the last 30 seconds. Right-click to choose a layout, select readings, or change the
  bar's scale. It follows the HUD scale, and each character keeps its own visibility, position, scale, layout and
  readings.
  Ping is a round trip to the zone server. Incoming loss uses the zone session's packet counters, and jitter is
  variation in round-trip time. FPS and frame time measure the cadence of real frames. A dash denotes a reading
  that is not available yet.
  After 10 seconds without a valid zone packet, the bar replaces ping, loss and jitter with **No reply** and
  the elapsed seconds. The warning turns red at 30 seconds. From 60 seconds it also counts down to the session's
  idle timeout (normally 180 seconds), unless disabled or a negotiated resume is underway.
  A valid packet, including a keepalive, clears the warning on the next half-second sample. Selected FPS and
  frame time readings stay visible. Hailstone uses these thresholds only for display. The
  [session](protocol/session.md) still decides when to disconnect.
- **ActionsWindow**: tabs, reflowing tiles; a tile dragged to a bar gives its hot button.
- **BandolierWnd**, **PotionBeltWnd** and **AuraWindow** (frames).
- **BlockedBuffWnd** and **BlockedPetBuffWnd**.
- **MapToolbarWnd**: the tools grouped.
- Modern hides the separate TargetOfTargetWindow. In Modern and Gamepad, left-click the target's target health bar
  in the target frame to select the spawn it shows. The click goes through `TargetOfTarget_HP` and waits for the
  server to accept the new target.

Testing: `test.tab.ActionsWindow.ACTW_ActionsSubwindows=n`, `test.show.MapToolbarWnd=1`.

#### Cursor and menus

`cursor.lua` and `menus.lua` redraw the cursor's item and the game's context menus in this UI's look.

The main button's cascade menu keeps the game's rows and commands, laid out by `menus.lua`: it opens from the menu button wherever it was moved (`game_menu.lua` keeps its rectangle in `modern.menuAnchor`), toward the screen's middle. Line icons are this UI's own (`lib/menuicons.lua`, by row text), covering every row the client can offer under other skins' and later clients' names too; the gamepad pack's All Windows list uses its copy.

#### The Options window

**Temporary Item Warning** is under **Gameplay → Items & Loot** in Modern and **Game** in Gamepad.
Both packs use `temporary_item_warning`, saved per character and on by default. The [camp question](mechanics.md#camp)
has the same setting under **Options**. The client draws it above the active pack, with the inventory icon,
stack count and location of each temporary item. Bank and shared bank entries from the saved snapshot
are marked **last seen**. The list refreshes only when inventory or bank data changes while the question
is up. No Lua window or inventory poll runs during ordinary play.

Choose **Graphics & Display → Camera → Camera - Obstruction Fading** in Modern or **Camera** in Gamepad to change which
models fade when they block your view. **Your Equipment** starts off. **Your Character** stays on by default
and fades your character and gear together when the camera gets very close.
Mounts stay solid. The switches for group and raid members and for friendly pets and mercenaries start off.
In first person, only those two switches affect which models can fade. The isometric camera keeps its
own controls. **Minimum Opacity** sets how visible a fully faded model remains (5–80%, initially 15%). Switching
fading off keeps these choices. Changes apply immediately and are saved per character. Settings Profiles lists
them under **Graphics**. See [camera fading options](ui-api.md#camera-fading-options) for the keys.

Modern's **Graphics & Display** and Gamepad's **Display** control [Streamer Mode](graphics.md#streamer-mode-vulkan-only).
The main Vulkan client reports `streamer_supported` as 1. Only then are `streamer_mode`, `streamer_vitals`,
`streamer_fps` and `streamer_resolution` available. The first two are switches. The last two use indices
0, 1 and 2 for 15, 30 and 60 FPS and for 720p, 1080p and Native respectively.
Only trusted UI pack code can set these options through Lua. The stream receives no Lua draw lists.

**Chat & Social** (Gamepad **Game**) offers chat keepalive and the default channel for new windows.
Changes to these two settings apply to all characters after a restart. Existing windows keep their channel.
Server filtering, swarm pet death messages and player inspection apply immediately to the current character.
[Shared graphics settings](graphics.md#shared-graphics-settings) also lists the model, lighting and particle
choices that take effect at the next start.

Modern's `options.lua` offers a category sidebar and searches across all categories. **Graphics & Display** puts quality
presets, window settings, the picture sliders and frame rates up front. Each other group is a panel of its own, closed
until it is clicked: Lighting, Camera, Graphics, Environment, Textures, Character & NPC and Streamer Mode. A part of a
group is a sub panel inside it, titled "<group> - <part>" (**Lighting - Shadows**, **Camera - Obstruction Fading**).
**Environment - Grass** has sub panels of its own, **Grass - All**, **Close**, **Far** and **Above**. In
`options.lua` both are `panel()`; a search looks inside closed panels too. **Graphics - Rendering Effects** holds the
rendering preset and the nine choices it makes, **Graphics - Performance** what trades frame time for little or no
change to the picture. **Graphics - Particles** has a Solo, Group and Raid choice per setting (graphics.md "Particles:
particle sets").
**Addons** lists settings from active add-ons by add-on and section. Options registered without a
section appear under **General**. The category remains available when there are no registered add-on settings.

- Search matches every query word against setting labels, tooltips and section titles. It also matches the names of key
  commands, chat filters, colours and add-ons. Results for settings owned by Options are editable there.
- Search for moved settings by their former labels. From **Interface**, open **Nameplate Manager → Standard Names**,
  **Buff & Song Bar Manager → Standard Overlays**, or **Map → Zone**. From **Chat & Social → Chat Filters**, open
  **Chat Window Manager → Chat-wide settings** for **Use Tell Windows** and the text filters.
- Key search covers all command categories. Leaving the search restores the chosen **Show** filter. Key and Alternate
  still bind through the same commands, and chat filters and colours use the same list entries and pickers.
- Use initials such as `fov` for Field of View, letters in order from a word's first letter (four letters or more), or
  one letter off (five letters or more). Clearing the search returns to the selected category.
- The window remembers its category across sessions and reads categories saved by earlier Modern versions.
  `/filter` opens **Chat & Social** on the chat filters.
- Controls use their existing setting keys and apply as you edit. Pending changes to anti-aliasing (MSAA), the texture
  pack, and switching to or from a temporal upscaler show a graphics restart reminder. **Undo Preset** can restore the
  graphics values just changed by a preset while they still match the chosen preset.
- Add-on notices and unavailable settings follow their existing window, section and setting IDs.

Gamepad Options uses its controller pages. On **Addons**, each editable row shows its add-on and section above the
option. Tests: `tests/lua_scripts_test.cpp`, `tests/ui_pack_windows4_test.cpp`.

#### Chat link colors

Choose **Options → Chat & Social → Colors** in Modern or **Options → Chat Colors** in Gamepad.
Select **Item Links** or **Achievement Links**, then **Change Selected Color** (A on Gamepad).
Item and say links share the stock **Item Tags** color (`User_71`, magenta). Achievement links use
**Achievement Tags** (`User_92`, orange). Existing settings apply to both packs, including unsent links and
earlier chat lines. **Reset Default Colors** resets the whole chat palette.

#### Class Colors

In Modern, open **Options → Chat & Social → Colors → Class Colors**. In Gamepad, open **Options → Colors → Class Colors**.
Choose a class to open the color picker. Use
**Reset Class Colors** to restore the original chat palette for all 16 classes. The selections are saved per
character. Guild and Raid rosters and other class displays use the shared palette. Chat tabs and overhead chat
bubbles use it when class coloring is enabled in their own settings.

Raid Options edits the same palette. Existing Raid Options overrides carry over. Older profiles used white for
unset classes, so those entries use the chat defaults.

#### QoL tab

Find Hailstone's display conveniences under **Interface → Nameplate, spell and map conveniences** in Modern Options
or on the **QoL** page in Gamepad.
Turn these switches off for the RoF2 display. The ideas come from the
hailstone-qol add-on (THIRD_PARTY.md); the code is the client's own, and the add-on's automation (pet chain, walking
to a spawn from a list) and server-specific parts (the named tracker, item versions) are not taken.

| Row | Option (`hs.Option`) | Kept in | What it does |
| --- | --- | --- | --- |
| NPC Level | `qol_npc_level` | `hailstone.ini` `qol.npc_level`, on by default | A living NPC's level after its name: name plates, the target window's caption and the map's labels (`" [12]"`). |
| NPC Class | `qol_npc_class` | `hailstone.ini` `qol.npc_class`, on by default | A living NPC's class short name after its name: name plates and the target window's caption (`" [12 WAR]"`, `" [WAR]"` with NPC Level off). |
| Spell Slot Details | `show_extended_spell_data` | the character's options (game/client_options.h), on by default | The Spell Info window's and the books' extra lines: recovery and recast times, range, the resist type, an instant spell's damage per mana, each effect slot, landing and wear-off messages. In the item window: each item and augment spell's effect slots (under its written description, or in its place), a proc's rate and required level, a weapon's damage/delay ratio (docs/mechanics.md). The lines are coloured (game/spell_slot_colors.h): teal labels (the original's "Effect:", "Recast Time:", "Spell Effect:", "Bane:" too, with the switch off as well), gold slot numbers, a green duration, pale yellow landing and wear-off messages; each colour is its own row below. It was on the Display tab before. |
| Buff Slot Details | `qol_buff_slot_details` | `hailstone.ini` `qol.buff_slot_details`, on by default | The modern pack's buff and song trays (lib/bufftray.lua) list a hovered buff's effect slots under its tooltip, coloured as Spell Info's, values at the player's level (`hs.UI.spells.SlotLines`, UI API 1.15). The text is built once per spell, level and colours (an 8-entry cache in C++), handed to Lua only when it changed and parsed once there, so a frame on the same buff builds and allocates nothing. The gamepad pack's Buffs window (ui/gamepad/buffs.lua) lists them under the focused buff's details, from the same call and the same kind of cache (its HUD icons have no tooltips). `[qol] buff_slot_details` turns it off. |
| NPCs in Consider Colours | `qol_map_npcs` | `/mapfilter`'s own `All`, `NPC` and `NPCConColor` (mq/map_filter.h `set_map_npcs_con`) | Living NPCs on the map and minimap, in their consider colours. Off turns NPC and NPCConColor off. |
| Click an NPC to Target It | `qol_map_click_target` | `hailstone.ini` `qol.map_click_target`, on by default | A click (not a drag) on a living NPC's mark on the zone map or minimap targets it (`hs.MapClickTarget`); elsewhere the minimap still opens the map. Needs `/target` allowed by the server's `[commands]`. |
| Shift-Click to Walk There | `qol_map_shift_nav` | `hailstone.ini` `qol.map_shift_nav`, on by default | Shift + click walks there with the navigator (`hs.MapWalkTo`): to the NPC whose mark it is on, as the Find window's Walk there, else to that spot at the player's height (docs/unknowns.md). Needs `/nav` allowed by the server's `[commands]`. |
| Label, Number, Duration, Message, Description, Recast, Effect and Slot Text Colour | `qol_color_label`, `_number`, `_duration`, `_message`, `_description`, `_recast`, `_effect`, `_slot_text` (0xRRGGBB; -1 restores the default) | `hailstone.ini` `qol.color_*` as RRGGBB, written only when not the default | The spell and item windows' colours (game/spell_slot_colors.h), with Spell Slot Details off too. Modern: ImGui's colour editor per row and Default Colors. Gamepad: A opens the pack's Color Picker (the Options window's `QolColorLabel` ... `QolColorSlotText` children, app/lua_ui_dialogs.cpp) and a Default colours row (`QolColorDefault`). |
| Line to Your Target | `qol_map_target_line` | `/mapfilter`'s own `All`, `Target` and `TargetLine` (`set_map_target_line`) | A line from you to your target on the map and minimap. Off turns only TargetLine off. |

The map rows read the saved filters, so `/mapfilter` and the tab always agree. While the filters draw nothing
(vanilla maps, or a server that does not allow `/mapfilter`), `qol_map_held` is 1 and the tab says so.

The NPC tag (`game::append_npc_tag`) follows the add-on's rule: the class only for the 16 playable classes (the
server's short name where it sets one), and neither level nor class for an NPC whose class id is past them
(guildmasters, bankers, merchants and the other service classes); an NPC with no class keeps its level. Players and
corpses never get one. The packs ask for the target's caption with `hs.Label(28, true)` / `hs.Gauge(6, true)`, the
flag that also gives the name plate's invisibility marks; the plain label (`hs.Label(28)`) stays the bare name, which
windows compare with other names.

A server's `[qol]` (docs/plugins.md "QoL features", `plugin::QolRules`) turns any row's feature off on that server:
`app/qol_policy.h` makes the option read 0 and refuse changes, keeping the saved choice, and `<option>_blocked` reads
1, which the packs show as "Off on this server". `map_npcs` and `map_target_line` also hold the NPC and TargetLine
map filters (`MapFilters::set_held`) so `/mapfilter` cannot draw them either.

The map clicks (`app/map_pick.h`): each time the zone map or the minimap draws, it keeps the screen place of every
living NPC's mark it drew (one the server's NPC map policy let through, or the target's) and its own mapping. A click
picks the nearest mark within 8 pixels (the pack's scale applied), the lower spawn id winning a tie; with none, the
mapping turns the click back into map units. Only the player's own zone's map, drawn this frame or the last, answers.
The packs tell a click from a pan (a press that moves more than 4 pixels).

Tests: `tests/qol_options_test.cpp`, `tests/qol_policy_test.cpp`, `tests/map_filter_test.cpp`,
`tests/map_pick_test.cpp`, and `tests/map_spawns_test.cpp` ("Map clicks").

#### Accessibility

Hailstone's own presentation options (not RoF2 rules), the player's and not a character's (`hailstone.ini`
`accessibility.*`, a shared key: docs/layout.md). The defaults change nothing. `game/accessibility.h` holds them;
the client puts them in force for the process (`game::set_accessibility`) and the UI layer when they load or change.
Modern groups them under Options > Accessibility. General has Con Labels, Minimum Text Size and Screen Effects.
Color Vision has the preset and its four independent cues. Cursor has Find My Cursor, Cursor Size, High-Contrast
Outline and Cursor Hotkey. Options remembers the last tab and searches all three. Gamepad keeps these settings
under Options > Interface. The client's own ImGui screens read the same settings.

| Option (`hs.Option`) | Key | Values | What it does |
| --- | --- | --- | --- |
| `colour_vision` | `accessibility.colour_vision` | 0 off, 1 deuteranopia, 2 protanopia, 3 tritanopia, 4 high contrast | Changes con colors wherever `game::con_rgb` is used, including targets, names, map spawns and consider messages. The UI packs also change their health, good and bad colors. |
| `vision_chat` | `accessibility.vision_chat` | 0 / 1 | Use the preset for raid, group, tell and guild lines, including scrollback. |
| `vision_ring` | `accessibility.vision_ring` | 0 / 1 | Use the con palette for the personal target ring. |
| `vision_patterns` | `accessibility.vision_patterns` | 0 / 1 | Mark [target difficulty](graphics.md#the-target-ring) on the outer band. Stripe target health diagonally and divide aggro into segments. |
| `vision_symbols` | `accessibility.vision_symbols` | 0 / 1 | Add chat channel tags, a low-health warning and high-aggro chevrons. |
| `con_labels` | `accessibility.con_labels` | 0 / 1 | The target's con color in words ("Red") beside its name: the host gives the target box (`A_TargetBoxStaticAnim*`) the name as its tooltip, which the packs' target windows read (`hs.ChildTooltip`); the ImGui target screen writes it too. Nameplates and extended targets also show the word. The extended target gauge tooltip supplies it without changing the name used for targeting. |
| `min_text_size` | `accessibility.min_text_size` | 0 off, else 10..24 points at 100 % display scale | No UI text smaller than this (`ui/text_floor.h`). |
| `screen_effects` | `accessibility.screen_effects` | 0..100 %, 100 default | Scales the lightning's flash (`WeatherLook::flash`), OP_CameraEffect's shake (`game::scaled_shake`) and drunkenness' field-of-view widening. |
| `find_cursor` | `accessibility.find_cursor` | 0 off (default), 1 on | Draw a custom pointer and enable the locator hotkey. |
| `cursor_size` | `accessibility.cursor_size` | 100..300 %, 150 default | Size relative to the display scale, while Find My Cursor is on. |
| `cursor_outline` | `accessibility.cursor_outline` | 0 / 1, 1 default | Give the enabled pointer a yellow fill with dark and white edges. |
| `cursor_hotkey` | `accessibility.cursor_hotkey` | KeyCombo integer, Ctrl+Shift+L by default | The physical key and modifiers for the locator, shared across all characters. |

**Find My Cursor** is also available before login under Settings in Modern and More options in Gamepad.
Turn it on and select **Change** beside **Cursor Hotkey** to record a new shortcut. Press a letter, digit,
F1 through F12, Insert, Delete, Backspace or Pause, optionally with Ctrl, Alt or Shift. Alt+F4 is reserved.
Escape cancels. **Reset** restores **Ctrl+Shift+L**. The hotkey takes priority over game bindings while
enabled. Typing in a text field and editing other key bindings keep their usual input.

Press the hotkey to draw rings around the pointer for 1.1 seconds. They follow the pointer and shrink
toward the click position. Screen Effects controls how far they travel. At zero they stay in place and fade.
The live foreground draws the pointer above the cached HUD, including the gamepad and accelerated mouse pointers.
Mouse look hides it. Switching the feature off restores the usual pointer and remembers the size and outline.

The built-in packs get the key label from `OptionChoices("cursor_hotkey")[1]` and reset it by setting
`cursor_hotkey` to 0. The transient `cursor_hotkey_capture` option reads 0 when idle, 1 while waiting or 2
after an unavailable key. The editing row sets it to 1 to start, 2 on each subsequent paint to keep listening
and 0 to cancel. A hidden editor or loss of focus ends capture. Only trusted pack code may start a capture
or change the binding through the settings API.

**Enable Color Vision** starts off. While off, the Modern preset buttons change only the sample. **Original**
and **Grayscale** affect only the preview. The four cue switches configure the chosen preset and stay inactive
while the mode is off. A new player gets all four when first enabling the mode. A player already using a
con palette keeps the previous behaviour until they select the extra cues. The same switches apply across presets.

Switching off restores the player's colors from Chat & Social > Colors and the Target Ring pickers. Chat tags
are drawn only in the UI. Messages, links, logs and chat routing keep their original contents.

Color sets:

- Deuteranopia and protanopia: Okabe and Ito's Color Universal Design set (Okabe & Ito 2008). The cons are grey,
  bluish green `#009E73`, sky blue `#56B4E9`, blue `#0072B2`, white, yellow `#F0E442` and vermillion `#D55E00`. The
  packs' health and bad colors are vermillion, low health reddish purple `#CC79A7`, good sky blue and pet / ready
  bluish green.
- Tritanopia: Paul Tol's "vibrant" scheme (Tol 2021, SRON/EPS/TN/09-002). The cons are grey `#BBBBBB`, teal
  `#009988`, cyan `#33BBEE`, blue `#0077BB`, white, orange `#EE7733` and red `#CC3311`. Health and bad are red, low
  health and good cyan. Under tritanopia the three cool cons differ mostly in lightness; Con Labels names them.
- High contrast uses bright text on dark chat backgrounds, with yellow and orange for the hardest cons.
- Every pack palette keeps its WCAG checks with each mode laid over it (`tests/lua_scripts_test.cpp`).

The minimum text size has no ImGui hook, so it is held where text gets its size. The UI and name plate fonts are
built no smaller. The Lua bridge's `ui.PushFont`, `ui.PushChatFont` and `ui.SetWindowFontScale` raise a size below
it, as do `ui.DrawText`'s explicit size and the chat tabs' font. Text can then be larger than a window's layout
planned for. The map measures and draws text at the minimum after applying the map scale. The saved label offsets stay in map units.

Left as they are: the switch to first person at drunkenness 70 and the overhead view while knocked out (camera
changes, not flashes), and the packs' small pulses (a trade's accept, a new tell). Tests: `tests/accessibility_test.cpp`.

##### Chat text-to-speech

Open **Options > Accessibility > Chat text-to-speech** in Modern or **Options > Interface > Chat text-to-speech**
in Gamepad. **Read chat aloud** starts off. **Test voice** speaks a sample without enabling automatic reading.
**Stop**, turning speech off or setting its volume to zero interrupts the current line and clears the queue.
Other edits apply to new messages and let queued lines finish.

Choose **Tells only**, **Raid focus**, **Group play** or **Social**. Raid focus reads tells from friends, raid
messages from the raid leader or a main assist, and messages containing “cure” or “heal” in the Healers channel.
Changing a rule copies the current preset to **Custom**. **Save as** keeps up to eight named presets.
Saving with the same name replaces that copy. Selecting a preset leaves the switch and voice settings alone.
Deleting a saved preset returns to **Custom** with its rules intact.

Set each channel to Off, Everyone, Friends only, Raid leader or main assist, or Named players. Separate player
names, joined channel names and phrases with commas. Names match whole names. A required phrase can occur
anywhere in the message. A skipped phrase always wins. Matching ignores ASCII case. An empty list of named
players or joined channels matches nobody. **Skip repeats** suppresses the same body from the same sender and
channel for 30 seconds, keeping up to 128 recent lines.

The game checks incoming player messages once after ignores, filters and chat hooks, before distributing
them to tabs. Local echoes, chat history, plugin lines and mirrored box chat do not enter the speech queue.
Nearby NPC dialogue stays silent even when several NPCs share the display name sent for Say or Shout.
The voice can announce the sender and channel before the text. Item links are read by name. Audio can
include private tells even when a stream hides the chat window.

Speech runs on a worker with at most eight waiting messages. If the queue fills, the oldest waiting line
makes room for the new one. Windows uses SAPI, macOS uses AVSpeechSynthesizer, Linux uses
`/usr/bin/espeak-ng` or `/usr/bin/espeak` when installed, and the browser uses voices marked local.
Without a voice the client keeps chat visible and the settings available.

Only the shipped UI packs can read or write the `speech_*` options. The sender and phrase lists are text
values through `hs.UI.settings.SpeechText` and `SetSpeechText`. The switches, channel rules and selections use numbers.
Tests cover rules, persistence, mock-server messages, the speech worker and both Options screens.

#### System windows

- **LoadskinWnd** (`/loadskin`): this client's user interfaces, Keep your layout.
- **LayoutCopyWindow** (`/copylayout`), **VideoModesWindow** (EQ menu; the modern Options' Resolution list does the same).
- **Settings Profiles** (`/settingsprofiles`) uses a shared native window in both packs. Its source lists and
  comparison rows are built on demand. The reader thread loads event rules and profile previews, and the file
  thread commits changes through the character import transaction. The UI receives field IDs, values and
  labels. Only the client resolves destinations. Codes use a bounded, versioned, compressed snapshot with a
  checksum and a separate allowlist for portable values. See [Settings profiles](layout.md#settings-profiles).
- **Import character settings** (`/import`) lists the source INIs, offers direct import or a preview with per-file and per-setting checkboxes, and requires confirmation before replacing existing values or restoring a backup. The preview and overwrite lists draw only the rows in view (`ui/clipped_rows.h`: one frame measures every wrapped row, later ones stand a spacer in for the rest until the width, font or list changes).
- **NameChangeWnd** / **NameChangePetWnd** / **NameChangeMercWnd** (`/changename`, `/changepetname`, `/changemercname`): one script, `namechange.lua`.

### Other shared windows

#### Gamepad panel bounds

Gamepad's `lib/window.lua` bounds each panel's size and position to the viewport, with a small margin, so titles and close controls stay reachable at narrow resolutions without changing the font or UI scale. Explicit positions and sizes that fit are kept; each window still scrolls its own body.

#### Item experience transfer

`ItemExpTransferWnd` (`itemexptransfer.lua`, both packs): an owned evolving item's display offers Transfer experience with that item as source. The selectors list evolving possessions (bags and cursor included) without moving them.

`hs.UI.evolving.State()` returns `shown`, `pending`, `submitted`, `hasDetails`, `compatible`, `compatibility` (percent), `maxTransferLevel`, `canTransfer`, `status`, string `source`/`destination` (empty when unselected), `revision` and `items`. Items and the optional `previewSource` / `previewDestination` have string `id`, `name`, `icon`, `level`, `maxLevel`, `progress`; previews are the server's resulting forms, never substituted for the selected originals.

1. `hs.UI.evolving.Select("source"|"destination", id)` selects an exact string ID (empty clears).
2. Transfer opens a review stage; Cancel sends nothing.
3. Confirm calls `hs.UI.evolving.Confirm(source, destination, revision)`, all strings. A changed pair, revision or original item invalidates it.

`hs.UI.evolving.CanTransferDisplayed(screen)` and `hs.UI.evolving.OpenFromDisplay(screen)` are the display entry. `hs.ShowWindow("ItemExpTransferWnd", false)` drops the selection. Gamepad Back cancels review first, then closes. Reads need no capability; selection, display entry and confirmation need Actions.

#### UI animations

`hs.UiAnimation(name)` resolves the first frame of a named `Ui2DAnimation` from the installed/default XML: `texture, u0, v0, u1, v1, width, height` (the authored frame size, not the atlas), or nil.

- It works in an icon-only pack without changing `hs.UiTexture`, `hs.ChildArt` or the art policy.
- Only a relative atlas filename and a contained positive crop are accepted.
- Resolve on each draw; handles do not survive texture-cache eviction.
- No game art or XML is bundled.

#### Spell sets

Spell sets (`game/spell_sets.h`, `connection/game_connection_spell_sets.cpp`) are the character ini's `[SpellLoadouts]` (`hotbuttons.ini`, via `ActionsUi`), memorized as `CSpellBookWnd::MemorizeSet` does; `/memspellset`.

- Scripts: `hs.SpellSets`, `SaveSpellSet`, `MemorizeSpellSet`, `DeleteSpellSet`.
- The books' set editors (Hailstone's own): `hs.SaveSpellSet(name, spells)` and `hs.EditSpellSet(n, name, spells)` save without memorizing. The ini is the same, so the stock client reads the sets.
- Code: `app/lua_ui_spellbook.cpp`, with the book's calls.
- Testing: `test.book.tab=details|sets`, `test.book.select=<spell id>` and `test.book.edit=<set number>|new|gems` in `ui/settings/modern.txt`; `test.book.view=book|sets|edit<set number>|editnew` in `ui/settings/gamepad.txt`.

### Host code

#### The script host

`src/ui/lua/` holds the script host and the `ui.*` ImGui bindings. The host (`lua_host`) does:

- script loading, hot reload and the `ui.window` registry;
- `ui.GetSetting` / `SetSetting` in `ui/settings/<name>.txt`;
- window layout keys (`LuaUi::character_setting`: `hud.*`, `tasks.listw`) in the character's `ui-<name>.txt` once in the world (`LuaUi::set_character_settings`), falling back to the shared file (`docs/layout.md`);
- the "UI errors" and "Lua UI" windows.

The bindings (`lua_imgui.cpp`) take only ImGui's public window flags, refuse calls ImGui would only assert on, and draw images only from live client textures (`src/ui/texture_ids.h`). Additions:

- `ui.CodeEditor` (`lua_code_editor.cpp`): a Lua editor with colours from `src/ui/code_syntax.h`, an error line and completion. An editor not drawn for about a minute, or any not drawn last frame once more than 256 exist, is forgotten.
- A hidden-label, single-line `ui.InputText` can take `options.colorSpans(editedText)` to color parts of the edited text. Return a sorted list of disjoint `{firstByte, lastByte, {r, g, b, a}}` ranges with inclusive, 1-based UTF-8 byte offsets. The field retains its native selection, cursor, and scrolling.
  With `options.atomicSpans(firstByte, removedBytes, insertedBytes)`, Backspace and Delete extend the deletion to
  include each touched range. The callback receives the edit's 1-based start and byte counts before the field
  requests the updated colors. History and Tab callbacks supply their own replacement text and ranges.
- `ui.SetClipboardText` / `GetClipboardText`; MQ scripts get them only with every capability (docs/plugins.md).
- `ui.EdgeButton(id, x0, y0, x1, y1)`: an invisible button reaching the window's outer edge.
- `ui.FindWindowRect(name)`: a window's place and size by name (nothing for one never drawn).
- `ui.Begin(title, open, flags, collapseRight)`: the collapse button beside the close box.
- `ui.SetNextWindowCollapsed(collapsed [, cond])` and `ui.IsWindowCollapsed()`.
- `ui.PushStyleColors(list)` / `ui.PushStyleVars(list)`: many pushes from flat lists `{ idx, r, g, b, a, ... }` / `{ idx, x, y or false, ... }`, returning the count pushed.
- A script's `PopStyleColor`, `PopStyleVar` and `PopFont` pop only what its own draw function pushed.

Also:

- A window registered after its script loaded that fails shows in "UI errors" on its own, with a retry button.
- Long string matches are held to the time limit by a check in the vendored Lua's pattern matching (`kMatchCheckKey`, THIRD_PARTY.md).
- `ui::lua::replaces(screen)` tells a C++ window whether a Lua window stands in for it.

#### Game art textures

`src/ui/ui_textures.{h,cpp}` makes the game's art into ImGui textures: any `uifiles/default` file, the first frame of any `<Ui2DAnimation>` in the EQUI_*.xml files, the icon grids, and the screens' `<Location>` / `<Size>`.

#### The hs table

`src/app/lua_ui.{h,cpp}` is the `hs` table; names, arguments and returns are in [scripting-reference.md](scripting-reference.md). Answers come from `GameConnection`, the character sheet and `UiHost` (filled by the client every frame).

- Windows are models keyed by XML screen name (`app/lua_ui_windows.h`).
- `hs.ReplaceWindow(name)` answers whether the game shows a window and where; `hs.WindowShown(name)` only the first (still counting as replaced). Use the latter for checks; a window the script draws calls `hs.ReplaceWindow`, which places it.
- A list (`hs.ListInfo`, `hs.ListRow`, `hs.ListRange`, `hs.WindowList`) is built once a frame per window and list, kept until an `hs` call that can change it.
- When a row acts on a specific object, implement `StockWindow::list_identity` with the same row mapping as the
  click handler. `hs.ListActivate` checks this identity again, along with the visible texts. An aura can be
  replaced under the same name. A barter line can keep the same displayed price while its compensation changes.
- Each child answers by its ScreenID with what the game's window class sets on it; a click runs the client action the game's handler does.

The models are split over the files below. `hs.CursorAttachment` (`cursor.lua`) is in `lua_ui.cpp`.

### The lua_ui files

One entry per file: the windows it models and what is not obvious from the [function tables](scripting-reference.md).

#### `lua_ui_values.cpp`

Labels and gauges by EQType (`hs.Label`, `hs.Gauge`): the combat timer (label 137 "mm:ss", gauge 29 for the last 30 s, initialized by OP_PlayerProfile and updated by OP_RestState); title (74), ATK (23), combat regeneration (212..214); target of target (135); group and extended target mana and endurance (139..148, 171..210); pet buffs (86..115); blocked buffs (550..579, 650..679); aggro names and percents (302..333).

- `hs.UI.session.TargetIdentity()` gives `token, meterMatches, context, incarnation` or nil without an in-zone
  actor. Compare the opaque strings directly. Reset a target's visual history when its token changes, including
  when the target is reselected or replaced under the same name or numeric ID. Both packs show the current
  target's aggro only when `meterMatches` is true. This requires aggro access and a player percentage for that
  actor, including a server-supplied zero. The server sends changed percentages only, so a lock on the same
  actor keeps the reading across target changes. These values are for display and confer no action authority.
- A second argument `true` to `hs.Label` (1, 28) or `hs.Gauge` (1, 6, 27) adds the name plate's invisibility marks to the name: Hailstone's, the original's captions are plain.
- `hs.Gauge` and `hs.ChildGauge` return a special value's fill tint as CGaugeWnd::Draw gives it (`gauge_fill`: -2 full in dark red, -110..-10 purple, -2000..-1000 pink); the group frames use it for a member out of zone.
- `hs.BuffSlot`'s fifth answer is the fade under 19 s (`game::buff_fade`, CBuffWindow::OnProcessFrame).
- Pass true as `hs.BuffSlot`'s fourth argument to append the pet entity ID and server slot for a removable pet buff. Other buffs append two nils. `hs.WindowButton("PetInfoWindow", child, 3)` requests removal for the current buff at that child.
- Pass true as `hs.BuffSlot`'s fifth argument to append the nominal duration in milliseconds and the displayed cure counter's type (`P`, `D`, `C` or `Co`). For the player's two trays this reads requested cure counters and hits from the selected slot independently of the stock overlay options. Unknown counters remain absent. The nominal duration is estimated from the spell and recorded level and is bounded by the server's reported remaining time.
- The modern player frame shows the combat state (PW_CombatStateAnim by `hs.ChildArt`) as a pip on the level badge and the combat timer as a ring.

#### `lua_ui_hud.cpp`

PlayerWindow, TargetWindow, GroupWindow, BuffWindow, ShortDurationBuffWindow, CastSpellWnd, CastingWindow, HotButtonWnd..HotButtonWnd10.

- **Hot button menu** (`game/hot_button_menu.h`): clicking an empty slot or holding the right button opens the menu via `UiHost::open_menu`, drawn by `menus.lua`. With Lock layout on, empty slots have no menu and filled slots offer gameplay actions such as Activate and Inspect. Call: `hs.ClickHotButton(window, child, "left"|"right"|"rightheld" [, x, y])`; test key `HOTBTN:<screen>:<child>:rightheld`.
- An empty gem's right click pops the spell select menu (CCastSpellWnd::MakeSpellSelectMenu), each spell in its target type's colour (`game::spell_target_color`); `menus.lua` lifts a colour too close to the panel's brightness. On a gem's button it is the gem's own right click (`UiApi::click_gem`, HandleSpellRightClick).
- A right click on an AA button (a social of 120 + group) opens the AA window on that ability (`AAWindow`'s `activate`, CAAWnd::ShowAbility).
- Bars: key map text top-right. Modern bars go vertical when "Buttons per row" makes them taller than wide; dragging an edge or corner changes it. Gamepad bars go vertical when their page number is clicked (`hotbar.vertical.<window>`).
- Stackable items show their quantity at the bottom of the hotkey, including the Gamepad crossbar. Item links total the carried stacks of that item, including those in bags. Inventory-slot shortcuts show the current stack in that slot. The cursor and bank are excluded.
- Hotbar and Gamepad crossbar cooldown labels show whole hours above two hours remaining, then minutes, then seconds, each rounded up, so a label never shows less time than is left (2h 29m shows `3h`; exactly two hours shows `120m`). The label hides in the last second.
- **Lock layout** in a Modern bar's menu saves `hud.lockLayout.<window>` per character. It prevents accidental frame moves and resizes, drag and drop in both directions, slot edits, loading or clearing hotbuttons, and changes to button size and bar shape. Buttons still activate and pages still switch. **Lock this frame** and **Lock all frames** govern frame dragging and resizing independently. The row is Hailstone's: RoF2's window lock only stops a move or resize, and its hotbuttons can still be dragged in and out and cleared, as they are here with Lock layout off.
- The bar menu, settings and icon selection are in `lua_ui_hotbar.cpp` (scripts `ui/modern/iconselection.lua`, `ui/gamepad/iconselection.lua`).
- `hs.HotButtonChecked` is true for a pet command button ("Pet <command>") while that toggle is on (`game/pet_buttons.h`). `hs.HotButtonState` follows CHotButtonWnd_UpdateButtonStates (`game/hot_button_state.h`, `app/lua_ui_button_state.cpp`).
- The bars and gems read each slot with one call a frame (`hs.HotButtonInfo`, `hs.GemInfo`, `into` refilled in place), since the separate calls each work the slot out again.
- `hs.UI.hotbars.PageInfo(bar, page, slot [, into])` reads a 1-based slot on a given page using the same record format. The read leaves the active page alone and skips Lua social face evaluation.
- `hs.UI.hotbars.Paging(bar)` reports the configured starting page and temporary rules together with the manual `basePage` and the `effectivePage` shared by drawing and activation. `SetPaging(bar, rules [, restoreBasePage])` takes `defaultPage`, `shiftPage`, `ctrlPage`, `altPage`, `combatPage`, and `petPage` in priority order for overrides. Use 0 to disable an override. The optional manual page restores the in-session page during rollback. The setter returns an error string on failure. The character's UI ini and named layout snapshots store the rules.
- The bundled Hotbar Manager uses `hs.UI.hotbars.FlushLayout()` and `ui.FlushSettings()` to confirm that the character's stock and pack settings reached disk. Both return success and keep pending changes on a write failure.
- [Keybinding Diagnostics](commands.md#keys) uses the same shared shortcuts as the Options list. The native review checks every hotbar page for empty spell gems, missing carried item links, empty socials and unassigned skill slots. Empty buttons, temporary cooldowns, inventory slot shortcuts and gems being memorized are skipped. Scanning never runs social commands or their Lua. Modern marks the selected button on its visible page and the linked gem. Gamepad steps through issues with the shoulder buttons.
- `app/key_diagnostics.cpp` retains each review until its binding, character or hotbutton inputs change. Pending edits freeze the list. Apply checks ownership, locks, replacement targets and saved files again, writes only edited key banks and hotbuttons, and tries to restore the keys if the hotbutton write fails. The two files are saved separately. Up to twelve alternatives of the same type are offered per button, plus Clear. Kept issues live in memory for the current character and can be recalled with Rescan.
- Both key columns in a conflict edit the same draft. The physical keyboard capture uses the Hotbar Manager's modifier handling. While waiting, the review polls each frame, including with a capped HUD refresh rate. Escape, loss of focus and closing the window end capture. A headless box receives UI events without the physical scan codes needed to assign a shortcut. New assignments check the draft for other owners and ask before moving or sharing a key.
- In Modern, open **Buff & Song Bar Manager** from **EQ → UI Managers** or either tray's frame menu. **Design** styles both trays independently, **Arrange** sets their screen anchors and offsets, and **Presets & Copy** loads either or both bars. **Apply draft** saves each bar in the character's Modern layout. A previously configured tray retains its legacy settings until you apply a draft. Every layout keeps RoF2's fade of an effect's icon under 19 s (CBuffWindow::OnProcessFrame; not a bard's own short song). Once a draft is applied, the tray reads its effects with `hs.BuffSlot`'s `presentationDetails` (a Hailstone extension, `BuffWindow::buff` in `lua_ui_hud.cpp`): each icon's cure counters and limited-use hits come from its own slot (CBuffWindow::PostDraw sums the counters over every effect of the spell), a slot whose counters the server has not sent shows none, and the manager's **Cure counters remaining** and **Limited-use hits remaining** decide whether they show in place of the stock ShowBuffCounters, ShowSongCounters and ShowBuffLimitUse options; a draft starts from those options. A duration bar's full length is `nominalMs`, an estimate for display only (docs/unknowns.md "Buff tray nominal duration"). The draft is kept in memory only, as the Unit Frame Manager's is: closing the manager with its X button while changes are not applied asks to apply or discard them first, but changes not applied are dropped without asking when the window is hidden any other way or the character leaves the world, and the manager opens on a fresh draft of the saved settings. The duration preview can scrub a sample effect without changing any live buff or song. `--ui-demo buff-song-presets` and `--ui-demo buff-song-positions` open the alternate manager screens. With the timer **On icon**, **Icon timer background opacity** (Element Positions, Timer; 50% by default; it was a fixed 94% before) sets how dark the box behind it is; at 0 the time is drawn alone, and under 50% it keeps its text shadow. **Hit badge background opacity** (Element Positions, Hit badge; 50% by default) does the same for the box behind a limited-use hit count. `--ui-demo buff-song-presets` and `--ui-demo buff-song-positions` open the alternate manager screens.
- In **Buff Bar → Layout → Order and slots**, **Maximum Visible Slots** sets how many cells to fill when **Show empty slots** is on and **Sort effects** is set to **Slot order**. Use **All effects** and turn off **Hide permanent effects** to show empty slots. Choose 10 to 42 (every Buff Bar slot), with 42 as the default for saved layouts without a value, so the bar shows as many cells as before until you lower it. The bar drops empty cells first and expands if it needs more room for active buffs. **Apply draft** saves the choice for the character's Buff Bar.
- **Standard Overlays** holds the six stock timer, cure counter and limited-use hit switches for buffs and songs.
  These save immediately. Stock timers control the stock overlays. Set a Modern tray's own timer under **Design →
  Element Positions → Timer** and a managed tray's counters under **Design → Counters**.
- Custom duration labels expand the case-sensitive `{slot}`, `{name}`, and `{time}` tokens. Other text is drawn literally. The Live preview and the visible trays share each effect's icon within a frame. Legacy and managed layouts retain their respective counters and hit counts when both presentations are visible.
- The live trays check visibility before collecting effects. A settings revision prompts a comparison of the relevant layout fields, and each tray keeps its slot records, fitted labels and drawing storage between frames. The manager's **Live effects** preview can request the same slot snapshot.
  In **Duration Bars → Fill and track**, set **Fill color source** to **Spell status** to use that tray's beneficial and detrimental colors, even when its icon highlights are off. **Use warning color at expiry** can temporarily override either fill source.
- `hs.UI.hotbars.Context()` reports the live modifier, combat, pet and target state used in layout and paging previews. `SetSetting(bar, key, value)` changes the stock `PercentSize`, `ShowKeyMap`, or `ShowSpinner` setting through the same owner as the hotbar's menu.
- `hs.UI.hotbars.ActionSpec(bar, page, slot)` returns the saved action identity at a 1-based coordinate. `SwapActions(moves [, validateOnly])` checks every move's `fromSpec` and `toSpec` against its original `from` and `to` coordinate arrays. It applies the validated sequence with one character file write.
- `hs.BuffSlot(window, child, true)` adds the counter and limit overlays, worked out only when asked. Item tables carry `cooldown` (CInvSlotWnd_Draw; colour `hs.CoolDownColor()`) and, for a live inventory item, `cooldownLeftMs` (the time left).
- **Item preview** (CObjectPreviewWnd, `lua_ui_itemdisplay.cpp`, `app/item_preview_view.h`): `hs.ItemPreview()`, `hs.ItemPreviewImage(w, h)`, `hs.ItemPreviewControl`; drawn by `ui/modern/objectpreview.lua` and the gamepad `appearance.lua`; test key `PREVIEW:<slot>[:<bag>]`.

#### `lua_ui_web.cpp`

BrowserWnd (`ui/modern/browser.lua`, `ui/gamepad/browser.lua`; docs/browser.md) over `hs.Web*`. `hs.WebOpen` adds `https://` to text without a scheme. `hs.WebView(tab, w, h)` draws the page and gives it the mouse, and the keyboard once clicked: game key binds stay off until a click elsewhere. In a plugin's window the calls act as that plugin ("plugin:<name>", its tabs, its `web` permission and the server's sites; docs/plugins.md "Web pages"); `hs.WebOpenExternal` is for the player's windows only.

#### `lua_ui_scripts.cpp`

ScriptsWnd (`ui/modern/scripts.lua`, `ui/gamepad/scripts.lua`; docs/plugins.md "The Scripts window") and the EQ menu's Lua Scripts row (`kMenuScripts`). `hs.Scripts([rescan])` reads the folders at most once a second, on the file writer's reader thread (`core/file_writer.h`); `rescan` reads them at once.

#### `lua_ui_luasocial.cpp`

Lua socials for `ui/modern/luasocial.lua` and `ui/gamepad/luasocial.lua` (`hs.LuaSocial` and the rest). `LuaComplete` completes mq.TLO paths (`mq::Registry::complete`), `mq.` and `button.`. `SetLuaSocial`'s `lines` turn a social plain again; `LuaSocialExport(n [, t])` shares a plain social or an editor's unsaved `t`.

#### `lua_ui_abilities.cpp`

`hs.Disciplines`, `hs.UsableSkills` and `hs.UseSkill(id)` (as the skill's hot button; the gamepad Tracking tile). CombatAbilityWnd's `CAW_CombatEffectTimeRemainingGauge` and `hs.Gauge(26)` give the active discipline's remaining fraction and seconds; both packs let the active icon end it. Ability entries show a red reuse fill and countdown from their shared timer, which may exceed that ability's own reuse.

#### `lua_ui_misc.cpp`

- **PetInfoWindow**: button layout is `UiHost::pet_buttons` (`game::PetButtonLayout`). The right button down on Pet<n>_Button (`hs.ClickChild(window, child, "rightdown")`) pops the commands CanUsePetCommand allows; the choice is saved as the UI ini's `PetButtonState`. `hs.ChildState`'s fifth result is bAction (a disabled button that still takes the right button).
- **ActionsWindow**, **SpellBookWnd**.
- **CompassWindow**: `hs.CompassStrips` / `CompassMarkers` over the shown heading: the true one plus CCompassWnd's error below Sense Heading 200 (`game/compass.h`), reset for 5 s by a successful Sense Heading.
- **RespawnWnd**: server destination names; the marker cell as Handle_OP_RespawnWindow fills it ("*" default, "r" for a row whose final byte is set); unavailable rows `texts.disabled`; accepted hover resurrection enables the reserved final row locally; resurrection text red/green; Select needs an available destination and the packet delay; timer gauge EQType 28.

The original Respawn window stays drawn beside confirmation dialogs; the packs put a resurrection offer in front once, as it appears. ConfirmationDialogBox's `ResurrectionOffer` child (not in the XML) shows while the question is that offer.
The offer's text is the original's (docs/protocol/rof2-packets.md, "Combat: resurrection while hovering"), which
names the spell and its percentage. The native confirmation draws only after the active pack has had a chance to
claim the dialog for that frame.

#### `lua_ui_tint.cpp`

BodyTintWnd and ColorPickerWnd. CColorPickerWnd serves the tint brush, map toolbar colours, label window and Options colours through `UiHost::pick_color(rgb, done)` (notification 0x25).
The Modern and Gamepad armor dye brush adds a hue wheel to the picker. It changes the same RGB values as the
sliders, and Accept uses the selected color as the brush.

#### `lua_ui_itemdisplay.cpp`

Modern and Gamepad load `lib/item_extensions.lua` from their item displays.
The [item add-on sections](ui-api.md#item-add-ons) combine custom controls from the UI registry
and owner-labelled text and commands from the plugin bridge. The packs share registration metadata
across open item displays for one frame. They read each displayed item separately when a section is in use.

ItemDisplayWindow (.. #6) over `game/item_display.h`, pieces placed where the game places them (`hs.ChildRect`, relative to the parent).

- **Show Item ID** adds the item's numeric ID to the end of its description. The option is on by default and updates
  open item windows as soon as it changes. Find it under **Options → Interface → Items & Spells** in Modern
  or **Options → Interface** in Gamepad. The choice is saved as `items.show_id` in the character's `hailstone.ini`.
  In Gamepad's Item Details, use the right stick or mouse wheel to scroll through long descriptions.
- The description has CreatePlaceableString's "This item is placeable in ..." line, the collection hint and a trophy's benefit lines. `net::Item::placeable_flags`, `collectible`, `no_destroy` and `trophy_benefit` read fields EQEmu's struct calls unknown; `ItemDisplayContext::trophy_benefit` gives the benefit.
- A left click on `IconButton` (`hs.ClickChild(window, "IconButton", "left")`) links the item into the active chat input (the Always Chat Here one when set), as Link All does (`request_chat_link_all`); not while `game::benefit_flag_max` is above 0.

#### `lua_ui_dialogs.cpp`

- **QuantityWnd**: stack splits and the windows' own dialogs.
- **OptionsWindow**: key bindings (a key bound to several commands in red, Hailstone's marking), chat filters and user colours for each pack's `options.lua`. Settings are client options by name (`hs.Option` / `hs.SetOption`, `app/client_app_options.cpp`).
- **SpellDisplayWindow** (.. #6) over `game/spell_display.h`. Unlike the original, the Modern spell bar keeps the display open when a held right click is released over it; released elsewhere it closes, and a quick right click still forgets the spell.

`hs.DisplaySpellId(n)` and `hs.DisplayItemData(n)` (`lua_ui_spellbook.cpp`; n 1..6) say what each display shows.

#### `lua_ui_social.cpp`

The Friends window's `Subwindows` pages are Friends (0), Ignored (1) and Recent (2).
Both packs read `RecentGroups`, `RecentPlayers` and `RecentGuilds` with
`hs.UI.windows.ListRange`. The same child names give counts through `Text`.
The native model in `app/recent_teammates_ui.cpp` keeps the ordered rows and
refreshes them when the history, roster, selection, invite eligibility or
displayed time changes. A header has its kind, title, count and open state
in columns 1–4. A player has kind, name, level, class name, class ID, portrait
animation, guild, zone, elapsed time, note, action and row key in columns 1–12.
Use `ListActivate` with the row token and zero-based action column 0 to fold a
header or edit a note, or 1 to invite or open Regroup. The latter's `RecentPicks`
list adds the selection flag in column 13. The native model checks available
places again when sending. Closing the window or switching tabs discards edits.

The GuildManagementWnd child `Hailstone_GuildRoster` returns `visible,online,revision` through
`hs.UI.windows.Text`. The counts apply the MemberList offline and alt filters. Compare the entire value
to detect changes, even when a roster refresh, rank name, presence, class colour or public note changes
without changing the counts. Selection remains the third answer of `ListInfo`. Reading counts or column
headers leaves the rows unformatted. The window caches requested rows across frames, and bulk reads
such as `WindowList` and `/outputfile guild` still return every filtered row.

FriendsWindow, GuildManagementWnd, RaidWindow. A raid roster's `hs.ListClick("RaidWindow", list, row, "right")` or `RAID_MemberActionsButton` opens the member's shared menu (`menus.lua`), which rechecks membership and permissions when activated.

#### `lua_ui_socialedit.cpp`

SocialEditWnd (CSocialEditWnd), opened on a social by a right click on its hot button or Actions button (`UiHost::open_social_editor`, `hs.OpenSocialEditor(index)`). Accept writes name, lines and colour to the character's socials (`hotbuttons.ini`). `hs.SlashCommands(prefix)` lists only the game's commands, in the order it tries them; `hs.PressSocial(n)` is `ActionsUi::press_social`; `hs.SocialLine(text)` splits as a press does (`game::split_social_line`). The Actions window shows each social's name in its colour (GetSocialTextColor).

#### `lua_ui_rewards.cpp`

RewardSelectionWnd, opened by the reward key. Both packs have Pending and Preview pages, common rewards, explicit choice confirmation, item inspection and manual Restore. TaskWnd's Preview uses the selected task id.

- Choices are numbered cards summarising their grants; long captions fit without splitting UTF-8, full text on hover or focus. The details pane lists the selected choice's items, quantities and lore flags.
- Clicking an item's tile, name or Inspect item requests its stats. A lone choice still needs selection and confirmation.
- Preview stays read-only; Restore never unlocks an uncertain claim.
- Reward item IDs are not icon IDs: with no known icon the UI shows a neutral tile, never guessing or querying while drawing.

**Reward-selection API.** `hs.RewardSelection([pendingRevision, previewRevision])` is nil outside a character session, else `{shown, pending, preview}`.

- Each lane: `revision`, `shown`, `claim_pending`, `claim_uncertain`, `inspect_pending`, `message`, `unchanged`, `tabs`. A matching revision omits only `tabs`.
- Revision and tab `token` values are opaque decimal strings, never Lua numbers.
- Tab: `title`, `pending_id`, `set_id`, `multiplier`, `blocked`, `options`. Option: `wire_id`, `common`, `flags`, `label`, `entries`. Entry: `type`, `entry_id`, `string_id`, `description`, four raw `values`, `flag`, presentation labels, item rows `{id, quantity, name, lore, lore_group}`. Server strings are plain text.

**Reward-selection actions.** `hs.RewardSelectionClaim(revision, tabToken, wireOption)` and `hs.RewardSelectionInspect(lane, revision, tabToken, wireOption, entryId, itemId)` return `(accepted, reason)`.

- Ids are exact unsigned 32-bit integers; lane is `"pending"` or `"preview"`. Acceptance means admission to transport, not delivery. Preview tokens cannot claim.
- `hs.RestorePendingRewards()` requests the server's pending view and never retries a claim; only an explicit native-window open can request Restore.
- `hs.RewardSelectionClose(lane)` closes one lane, `hs.ShowWindow("RewardSelectionWnd", false)` both.
- Actions need Actions; closing needs Commands; the getter is read-only.

The protocol page documents uncertain claims and nonce-less inspection replies.

#### `lua_ui_achievements.cpp`

AchievementsWnd and AchievementWnd (`achievements.lua`, both packs; `lib/achievement_browser.lua`).

- The browser: a collapsible category tree (parent/child order, local expansion), name/description search, All / Open / Completed / Locked filters, completion and points totals, explicit Refresh / Compare target / Clear comparison. Hidden and unknown states are left out, and category totals deduplicate descendant associations.
- Wide windows put list and detail side by side; small ones stack them. Objective bars show known counts only and never decide completion. Reward and Link are explicit actions.
- The detail window shows objectives and comparison columns, or a linked snapshot labelled with its player. Closing the browser hides its own detail; linked snapshots stay independent.
- Track / Tracked acts on your own progress in the selected detail, including during a comparison.
- Category badges: a category's `icon` is a stock XML animation name, drawn through `hs.UiAnimation` (base, Hover or Selected, falling back to base, then the name). They are wide badges with baked lettering: aspect kept, no name drawn over them, counts in a right-aligned column, full name in the tooltip.
- The gamepad pack adds its search keyboard and B-close.

**Achievement summary API.** `hs.Achievements([catalogToken, stateRevision])` is passive and nil outside a character session.

- Metadata: `shown`, `detail_shown`, optional zero-based `selected_index`, `detail_source` (`"own"` or `"link"`), `ready` (full state received), `progress_ready` (objective counts), `refresh_pending`, `message`, `points`, `total_points`, `completed`, `total` (known, non-hidden own states only), and `comparison = {pending, ready, name, message}`.
- `catalog_token` and `state_revision` are opaque unsigned 64-bit decimal strings: pass them back unchanged, never through `tonumber`. A matching first argument sets `catalog_unchanged=true` and omits `catalog`; a matching second sets `states_unchanged=true` and omits `states`. Clear both caches outside the session.
- Catalog `categories`: `id`, `parent_id` (`4294967295` for a root), `name`, `description`, `icon`, `display_order`, `child_ids`, `associations = {{achievement_id, text, display_order}, ...}`.
- Catalog `definitions`: `index`, `id`, `name`, `description`, `icon_id`, `points`, `has_reward`, `persistent`, `version`. Keep the zero-based index through sorting: it differs from the achievement ID.
- `states[index + 1]`: `known`, `status` (`"Completed"`, `"Open"`, `"Locked"`, `"Hidden"` or `"Unknown"`), optional `completion_time`.

**Selected detail API.** Passive `hs.Achievement()` is nil without a selection, else `shown`, `revision` (opaque string), `catalog_token`, `definition_index`, `id`, `name`, `description`, `icon_id`, `points`, `has_reward`, `source`, `player_name`, and `own`: the selected source's `known`, `status`, optional `completion_time` and `components` (own state, or the linked player's snapshot). An own detail may add `comparison` (same fields plus `name`).

**Components**: `id`, numeric `type`, `name`, `description`, `required_count`, `display_order`, `satisfied_known`, `satisfied`, `count_known`, optional `count` and `count_text`, in bucket order 0, 1, 2, 3.

- `count_text` is the exact unsigned decimal, beyond signed Lua integers too: display it rather than `count`.
- Missing counts stay unavailable; a known zero is real. Satisfaction never implies counts or completion. Type 3 is descriptive only.
- Comparison rows match by bucket and component ID. Received text is plain.

**Tracker API.** `hs.UI.achievements.Tracked(ids[, revision[, expanded]])` reads the player's own progress for the
Objectives HUD independently of the selected detail. Each pin can request a preview or the full list.
See [Achievement tracking](ui-api.md#achievement-tracking).

**Achievement actions** return `(accepted, reason)`; indices are unsigned 32-bit integers, tokens exact decimal strings, and the connection rechecks both.

- `hs.AchievementOpen(catalogToken, index)` selects locally and opens AchievementWnd (Commands; sends nothing).
- `hs.AchievementRefresh()`, `hs.AchievementCompare()` (the nearby player target) and `hs.AchievementReward(catalogToken, index)` (via RewardSelectionWnd, carrying the definition index, not the ID) need Actions.
- `hs.AchievementClearCompare()` clears locally (Commands).
- `hs.AchievementLink(catalogToken, index)` (Chat) adds the own snapshot to the chat composition without sending.

**Closing and ownership.** Close with `hs.ShowWindow("AchievementsWnd", false)` / `hs.ShowWindow("AchievementWnd", false)`. Only an explicit main-window open may request a refresh; drawing or reading never does. A reopened detail keeps its source. Catalog or connection replacement invalidates indices and detail ownership. Comparisons and linked snapshots never replace own state, and linked details have no reward/share buttons. Acceptance means local selection or request admission, not a server grant.

**Chat composition** (`lib/chatlinks.lua`, both packs) stores item, say, and achievement tags intact while the
editor shows their labels. The [chat link colors](#chat-link-colors) apply to drafts and history.
Backspace and Delete remove a whole link,
including when a selection covers only part of it. Gamepad's on-screen Delete also removes a trailing link in one press.
Typing inside a label turns it into plain text. The editor expands the highlighted spans for `hs.ChatTakeFocus` and Send. Malformed achievement envelopes show a generic label. A tagged line expanding past ten tags or 512 raw bytes (the gamepad channel prefix included) is rejected intact with a visible error, so the network never truncates through a tag. Untagged chat keeps its longer limit. The gamepad edit field holds the same 2048-byte buffer as Modern.

#### `lua_ui_map.cpp`

MapViewWnd, MapToolbarWnd and EditLabelWnd (`map.lua`, `maptoolbar.lua`, `editlabel.lua`) over `game/map_data.h`.

**Map files.** A native `maps/<zone>.hsmap` supplies all four layers in world coordinates (docs/layout.md "Maps"). The text format uses `maps/<zone>.txt` (layer 0) and `<zone>_1.txt`..`_3.txt`, with `L x1, y1, z1,  x2, y2, z2,  r, g, b` and `P x, y, z,  r, g, b,  size,  text_with_underscores` records, named by the zone's short name (EQG zones alike). Map coordinates are (−X, −Y, Z) of the game's spawn axes, i.e. (−world.y, −world.x, z) here.

The file reader finds and parses all four layers together on zone entry, even when the map window is closed, so
the minimap can use them. Browsing another zone keeps your layers and any pending read for the minimap.
Each atlas selection supersedes only the previous browsed map. Returning to your zone reuses its layers.
A new zone entry or map pack replaces both. The zone name and player marks are available while the layers load.
The frame measures label text with the current fonts,
publishes the lines and labels together and refreshes an open search. A late world box changes only the view bounds.
The editing tools and Save wait for a complete map. If a layer is listed but cannot be read, the other layers stay
visible. A chat message explains that reopening the map retries the load. A Clear question belongs to the map that
opened it. Opening the map through a failed Find scans the installed packs just like opening it by hand.

**Drawing**, as MapViewMap::Draw: the 472 × 360 fit; zoom (wheel ×1.5, buttons ×1.1, kept across zones, 1000 at first); pan; layer, label and height filters; label placement (24 places) and search; the maps directory combo (`Main` `MapSkin`); lines, labels, the line being walked, group members, the player's arrow (Sense Heading over 190, else a plus) along the compass heading, and "Range = n". Other players, NPCs and the target are not drawn; the modern map's Find marks are a Hailstone addition.

**The toolbar** needs the Planes of Power bit: hover, marks, Ctrl-drag lasso, start / end line, add point, remove line, join at intersect, automap, add / edit / move / remove label, save. Colour buttons use `UiHost::pick_color`; Clear Map / Clear Layer confirm.

**Selecting labels in Modern.** With the editing toolbar open, click a visible label's text or dot on your zone map.
The selected label is circled in yellow and becomes the target of **Edit Label**, **Move To Me**, and **Remove Label**.
Clicking empty map space clears the selection. Dragging still pans the map.

**Saving.** Native edits save together in `servers/<profile>/maps/[<dir>/]<zone>.hsmap`. Saved text layers go to `servers/<profile>/maps/[<dir>/]<zone>_<n>.txt`, read before the server's, global and game maps (docs/layout.md "Maps"). Window settings are the UI ini's `[MapViewWnd]` keys (CMapViewWnd::LoadIniInfo / StoreIniInfo).

**Auto Z** is a client extension beside the original's height filter (which hides).

- Lines, labels and marks more than `AutoZAbove` above or `AutoZBelow` below the feet (each 1..1000, default 30) fade to 15% at three times that range by default.
- **Hide outside range** hides them as soon as they leave the range, including their hover and click targets. Lines that touch or cross the range stay whole. Changing floors keeps the same map scale. A label edit or line colour change skips marks that became hidden while the dialog was open.
- It applies to MapViewWnd, `hs.DrawMinimap` and `hs.DrawZoneMap`.
- `on, above, below = hs.MapAutoZ([on [, above [, below]]])` (`above` alone sets both). Kept as `AutoZ` / `AutoZAbove` / `AutoZBelow` in `[MapViewWnd]`; an older single `AutoZRange` is read as both.
- `hide = hs.MapAutoZHide([hide])` saves the choice as `AutoZHide` in the same section. Turning Auto Z off shows every height allowed by the original filter and keeps the choice for next time.
- Modern has the checkbox and range sliders under the arrow beside Auto Z and in the minimap's Alt+right-click menu. Gamepad has the checkbox beside Map Pack. The stock layout has no Auto Z button.

**Breadcrumb trail** is a client extension, off by default. The Modern and Gamepad map toolbars toggle it for
both the map and minimap. `hs.UI.map.BreadcrumbTrail([on])` saves only the switch as `BreadcrumbTrail` under
`[MapViewWnd]` in the character's UI ini.

While enabled, the client samples your position even with the map closed. Blue dots fade over 30 seconds and
follow the map's height filter and Auto Z settings. They appear only on your current zone's map. Turning the
trail off, zoning, leaving the game or entering vanilla mode clears the history. The dots stay in memory and
are separate from lines recorded with Automap.

**Map overlays.** `hs.UI.map.RegisterOverlay` (`app/lua_ui_map_overlay.cpp`) is the client-owned drawing layer of
`hs.DrawZoneMap` and `hs.DrawMinimap`: the callbacks run at the end of each drawn view, after the client's own lines,
labels, marks and player and before the pack's own additions, so they draw in whichever add-on's window called the
method. The registry is kept per UI VM, as the named window extensions are; a view's geometry is one plain table
(screen rectangle or disc, scale, centre, player, zone). A callback runs as its registered source, under that source's
ceiling, and a failed one retires like a named extension's. The complete API is in `docs/ui-api.md` "Map overlays".

**Paths and the atlas.** The find path (`game/player_path.h`; `hs.FindMapLocation(x, y)` as the stock right click, `hs.FindPathShown()`, `hs.EndFind()`), the atlas page (`game/atlas.h`, `hs.DrawAtlas`), and `hs.DrawZoneMap` for another zone's map. The modern World view and zone finder (docs/navigation.md "Zone atlas"; `ui/modern/lib/atlas.lua`) use `hs.AtlasIndex()`, `hs.AtlasPageData(file)`, `hs.AtlasTexture(file)`, `hs.ZoneLinks()` (asks the server once a session), `hs.ZoneRoute(to [, from])`, `hs.ZoneExits()`, `hs.ZoneExitWalk(zone)` (a `/nav` walk to that zone's nearest line), `hs.ShowZoneMap([zone])` and `hs.MapZoneShown()`.

#### `lua_ui_player.cpp`

InspectWnd, ConfirmationDialogBox (the ground drop's, the connection's and windows' questions: `UiHost::confirm`), BookWindow (ProcessText's paging), NoteWindow, TextEntryWnd (`UiHost::text_entry`), BandolierWnd, LargeDialogWindow (server popups, OP_OnLevelMessage), TargetOfTargetWindow, ExtendedTargetWnd, PotionBeltWnd, the extended target menu, and the two CTipWnd windows on the TipWindow screen:

- **The context tips** (`TipWindow`, `UiApi::activate_tip`), from windows' OnShow (`context_tips_on_show` in `lua_ui.cpp`), the connection's events (`GameConnection::take_context_tips`: sitting, level 10, consider, faction, experience, group and guild invitations, consent, world containers, duel and death), the app (the red con tip on attacking, the interactive object click), and the Actions and player customization windows. The table keeps the original's 90 ids, voice macro and audio trigger entries included.
- **The tip of the day** (`TipWindow#2`): help\\tips\\totd.txt at each zone-in (`UiApi::activate_tip_of_day`).

#### `lua_ui_help.cpp`

HelpWindow (help\\help.html, href links with Back history (the last 64 pages), Contents, the Tips button's tip of the day, Customer Service's /petition) and `load_stml_page`, which collapses a page's whitespace as CStmlWnd @0x884340 does (a run is one blank, none at a row's start or after `<br>` / `<p>`; `&nbsp;` kept). An STML link goes to its window: `hs.StmlLink(window, child, message, data)`, `StockWindow::stml_link` (message -1 for an href; `lib/stml.lua`).

#### `lua_ui_login.cpp`

Models for the stock character creation page (EQUI_CharacterCreate.xml) and server select page (EQLSUI_ServerSelectWnd.xml). No pack draws them; the client's own screens show.

- Creation: race and class portraits of world's combinations, gender, deity and city, stats with points, Random Name (OP_RandomNameGenerator), the dbstr_us.txt help box, Create with the expansion and points checks; the name goes through `UiHost::char_create_submit`. It covers the screen over the pre-game model player (app/client_app_pregame.cpp, `UiHost::model_player`, `char_create_look`); Appearance opens PlayerCustomizationWnd. Testing: `HAILSTONE_CHAR_CREATE=1` opens it at character select.
- The ImGui fallback (`ui::character_create_screen`): name, race, class, gender, Deity (GetDeityDesc) and Start city (zone long names) as FillDeityCombo / FillStartCityCombo list them; each stat from its base up to base + 25 and at most 150, Create once every point is spent.
- Server select (`UiHost::server_select`, `UiHost::server_select_action`), with quick connect to the world played last on that login server (hailstone.ini `login.last_world.<profile>`). Testing: `HAILSTONE_SERVER_SELECT=1` keeps a test login (`--user`) on it.

A pre-world window answers `StockWindow::pre_game()`.

#### `lua_ui_pregame.cpp`

Hailstone's own login, server select, character select and creation screens, drawn by each pack (`ui/<pack>/login.lua`, `serverselect.lua`, `charselect.lua`, `charcreate.lua`) from `hs.LoginScreen()`, `hs.ServerSelect()`, `hs.CharacterSelect()` and `hs.CharacterCreate()` (`ui::LoginView`, `ServerSelectView`, `CharacterSelectView`, `CharacterCreateView`). Each is nil while another screen shows; creation's also while customization is up.

`hs.CharacterSelect().canCreate` reflects whether the roster has room under the server's advertised character limit.
`hs.CharacterSelectDo("create")` returns false when all slots are full.
If the world has yet to send its race and class options, the creation screen shows a waiting message and fills in
when they arrive. The player can type a name while waiting. Create requires 4 to 15 letters and all points spent.

- Quick Play selects the character's account when `hs.LoginSet("quick", i)` changes rows. Moving between characters
  on one account keeps any password just typed. Rows with no saved world are omitted. A specified world must match uniquely. A missing or ambiguous world
  leaves the player at world selection and cancels automatic character entry. Last Played changes on world admission.
- `hs.CharacterSelect().roster` changes on each character list, even when names stay the same. Both shipped packs
  pass the revision from the question to `hs.CharacterSelectDo("delete", revision)` or
  `hs.CharacterSelectDo("home", revision)`. A stale revision cancels the request. Dispatch also checks the confirmed
  world, roster, selected row and name. The forms without a revision remain available to existing callers.

- **Revisions**: the first three views carry `view.revision`. Passing it back gives `true` while nothing changed, so a window keeps its table; a script that writes into its held view must read the whole view next frame.
- **Actions** (`hs.LoginSet`, `hs.LoginDo`, `hs.ServerSelectDo`, `hs.CharacterSelectDo`, `hs.CharacterCreateDo`; lists 1-based; the file's comments list them) do what the ImGui screens do. The login view has `view.version` (`build_version()`, shown at the foot) and the updater's `view.update` with `"updateDownload"`, `"updateRestart"`, `"updateSkip"` and `"updateNotes"` (docs/updater.md).
- **Deleting a character** is the client's call to confirm. The shipped packs (Modern, Gamepad) ask first in their own look, naming the character, and their own code's `hs.CharacterSelectDo("delete", revision)` then queues deletion. From any other caller that call asks the client's question ("Delete <name> permanently? This cannot be undone.") and deletes only on Yes, and only while the same character is still picked. The client draws that question in an ImGui window of its own (`UiHost::client_confirm`, `draw_client_confirm`), under any pack, which no Lua code sees or answers: it appears even when an interface Hailstone does not ship draws no ConfirmationDialogBox, and a script cannot press its Yes as it could the box's. The Advanced Inventory's bulk destroy asks the same way (docs/mechanics.md).
- **A destroy's question in ConfirmationDialogBox** (an item's destroy, a guild's disband) is answered Yes only by the pack's own code, which passes on the player's click: `hs.ClickChild`, `hs.WindowButton` and `hs.ClickChildAt` on its `Yes_Button` from a script, a plugin window or another Lua state return false and log a warning (`destructive_confirmation_up`, `refuse_code_destroy_yes`), as do a script's or plugin's `/notify ConfirmationDialogBox Yes_Button leftmouseup` and `${Window[ConfirmationDialogBox].Child[Yes_Button].LeftMouseUp}` (FALSE). The player's own typed `/notify` still answers. Its No, and every other question (a rez, a trade's), stay open to scripts.
- Worlds are sorted favourites first, then by name ignoring case (`ui::server_list_order`), a Hailstone difference (the original keeps the login server's order). `"favorite", i` toggles one, kept as hailstone.ini `login.favorite_worlds.<profile>`, names joined by `|`.
- Creation's rules are shared with the ImGui screen (`ui::create_normalize`, `create_set_deity`, `create_stat_up` and the rest in `src/ui/dev_screens.h`). `hs.CharacterCreateDo("randomName")` asks OP_RandomNameGenerator. `hs.CharacterCreateHelp(kind, id)` gives dbstr_us.txt's description (types 8, 9, 14, 15 and 10) and name.
- Reading a view in a frame replaces the client's screen (`UiApi::replaces("LoginScreen" | "serverselect" | "CharacterListWnd" | "CharacterCreateScreen")`); actions return next frame via `UiHost::login_action`, `server_select_action`, `char_select_action` and `char_create_action`.
- Only the pack's own windows see these screens: a plugin's window gets nil and its actions do nothing, since the login view holds the password. A pack without these scripts (or `ui.cpp_windows=1`) gets the ImGui screens of `src/ui/dev_screens.cpp`.
- **The login screen's layout** (Hailstone's, not the original's) does one thing at a time.
  - **Modern**: a top bar holds the server picker (with Add a server and Manage servers), Box set, Add-ons (counting
    the suggestions and updates waiting), Settings, this build (a popup with the updater's word, What's new and
    GitHub) and Quit. Under it is the sign-in card: the characters as a list with one Play button, or the account
    form. Servers, Settings, Box set, the add-ons or What's new open as a panel beside it, so the characters stay in reach
    and no window covers another; a screen too narrow for both (each card may give up 15% of its width) shows the
    panel in the card's place.
  - **Gamepad**: the same as pages. Main has the character tiles, the server and the interface. The Account page holds
    the username and password once there are characters. The Box set page has left More options.
  - **Box set** (both packs; `view.boxSets`, `hs.LoginDo("box...")`, docs/layout.md "Box sets"): a server keeps named
    sets, picked from a combo (New, rename, copy, export to the clipboard, import, delete). Modern's card has four tabs:
    - *Characters*: the set's accounts in order with what each plays (a character, or character select), a tag, whether
      it is on and starts minimized, and whether it starts as a box (no window: `hailstone_box`, from the row's
      right click; its pill says "box"). Search, a tag filter, a selection that turns several rows on or off, tags or
      minimizes them, a right click moves a row, and which ones are online already (another Hailstone window
      plays them on this computer). *New account* (`hs.LoginDo("boxAccountNew", ...)`, `ui::box_add_account`) adds
      an account and the character it plays without logging in: the username, the password (kept in the keyring;
      left empty for an account whose password is saved already), the world (from the worlds the server listed, or
      typed) and the character. The character is assumed to exist and shows "not checked yet" until the account's
      first character select confirms it (or drops it, and that window stops at character select saying why). An
      account already in the set gets its entry switched to that character. *Settings from* picks another of the
      set's characters whose settings are copied to the new one once it is added (Window and frame rate by default,
      or any of Copy settings' parts; the Gamepad pack offers Window and frame rate or everything), so its first
      login starts with them; it is backed up and undone as Copy settings is. The Characters list leaves unchecked
      characters out. The Gamepad pack has it as a page under the Box set page.
    - *Options*: start spacing, either *Wait until ready* (start the next window once fewer than `max_loading` are
      still logging in or entering the world, by default 6, and at least a second after the last; a window slower than
      three minutes stops holding the queue) or a fixed
      delay in seconds; whether this window plays the first account that is not a box (an entry ticked Box always
      starts as one; with only boxes ticked this window stays the launcher and shows them);
      the started windows' background frame rate; start a crashed window again (three times at most); and open the
      in-game Box Set window.
    - *Copy settings*: one character's window layout, hot buttons and socials, chat, options, client settings and Lua
      scripts' autorun (any of them) to any of the set's other characters, while logged out. *Window and frame rate*
      copies only the window's place, size, mode and resolution and the frame rates out of the client settings,
      merged into each target's own (docs/layout.md "Box sets"). Every copy backs up first; Undo puts the last one
      back.
    - *Playing*: the launch below.

    The Gamepad pack has the same through pages: the entries four a page (each one's list sets its tag and Start
    minimized), *Several at once* for the selection, *Copy settings* as a page, and the set list's Export and Import
    (docs/gamepad.md).

    *Import from MQ autologin...* (More, or beside Import while there is no set; the Gamepad pack's set list) makes
    sets from the profile groups of a MacroQuest `login.db` (`ui/mq_import.h`, `core/mq_login_db.h`; `view.boxMq`,
    `hs.LoginDo("boxMq...")`): the system's file picker (or the path typed when it cannot open), the master password
    when the file has one (or go on without the passwords), then the choice of groups and of the world each of
    MacroQuest's servers is here. What is kept and replaced: docs/layout.md "Box sets".

    A password missing from the keyring is named under Play, with one field that saves the same password for several
    accounts. A connection that fails while a started window logs in is tried again up to 8 times, waiting 5 seconds
    and doubling to a minute; a refused password is not.
  - **The launch** (`hs.BoxLaunch`, `hs.BoxLaunchDo`; app/box_launcher.h): each window's state (waiting, logging in,
    entering the world, in the world, at the login screen, closed, crashed), Focus, Close, Skip and Start again, with
    Stop (start no more) and Close all. It shows on the Playing tab and in BoxLaunchWnd (the EQ menu's Box Set row),
    which opens by itself in the world while windows still wait. Started windows open without taking the focus.
    BoxLaunchWnd has two tabs (two pages, LB / RB, on the Gamepad interface): **Logged in characters**, the launch,
    first while there is one, and **Start characters**, the sets below; Start moves to the first.
  - **Starting from the world** (`hs.BoxSets`, `hs.BoxSetsDo`): BoxLaunchWnd also lists the server's box sets. Pick
    one (it opens on the set holding this window's account) and tick its characters, then Start launches the ticked
    ones, each in a window of its own or, with its *Box* ticked (RT on the Gamepad interface), as a headless box, with the set's pacing, grid, background frame rate and relaunch. Both ticks
    start from the set's own, as the login screen loaded them, and last until the client quits: nothing in the world
    writes `boxsets.ini`. A character whose window already runs (its account's lock held, from any window) or that this
    window plays is greyed out and unticked. The started windows join this window's launch (`BoxLauncher::add`), whichever
    set they are from and whatever still runs, each going by its own set's options, so
    the launch's table and buttons work on them; this window is never moved by the grid. A box window can start
    characters too, and is then the one that relaunches them after a crash. The status files are read every 3 seconds
    while the window is shown, not when it is hidden. A login with no saved server (`--host`) has no sets.
  - **First start** (`view.firstStart`): a Setup with three steps, game files, server and account, with Skip setup.
    It shows until a login has gone through once (hailstone.ini `login.first_login_done`). It never shows for a player
    whose saved server already keeps an account (`ui::load_login_settings`, `ui::finish_first_start`). The server step
    starts from the server the game folder's `eqhost.txt` gave a fresh install, when it gave one.
  - **The picked character in 3D** (Modern; the option `login_character`, 0/1, in the login screen's Settings and
    Options' Interface section): the card stands at the left while `view.sceneSide` is set and a free place beside it
    exists, but not in the first-start setup; by default it stands in the middle of the window's height like character
    select (`LS.LOOK cardHeight`), panels beside it stay at the top. The list's classes take their class colours, and while the scene is drawn
    the Hailstone crest stands at the bottom right, unless it would touch a card (`ui/modern/lib/login_scene.lua`). A
    character without a saved look gets a line of text over the login picture. On a normal start with a saved asset
    folder and look, the scene's preparation starts before the window is made. In an interface that gives the scene a
    free area, the window shows at once with an even, nearly black cover over it (`login_cover.h`):
    "Loading..." fades in after 1 s (counted from the first black frame), the input is swallowed, and after 2 s or a
    click, key or pad button the login screen comes up and the character fades in later (0.4 s); if the scene is ready
    sooner, the login screen and the character appear together with a 0.2 s fade. A failed scene or a lost device ends
    the cover at once. Without a free area (the Gamepad pack, or a window too small for the scene) there is no cover:
    the login screen comes up at once. Test/screenshot/first-start/box starts show the login screen at once without
    the cover (docs/graphics.md "Login screen scene").
    The view's fields and `sceneArea` are in ui-api.md "Login screen scene", the scene in graphics.md "Login screen
    scene". With the option on, in an interface that has the scene (one that calls `sceneArea`; the Gamepad pack does
    not), Play shows the client's loading screen while the login runs, and `hs.LoginScreen` and `hs.ServerSelect` are
    nil. A kick question, a missing or refused world, a login error, a message after a refused choice, or leaving the
    login screen ends that.
    - With the free place at least half the window wide, the card at the left is 550 design pixels wide instead of 440,
      with the name, the line under it and the account one font step larger. `sceneArea` goes by that width even while
      the card is still centred.
    - The wide card shows as many rows as fit (`LS.ListRows`), the narrow one at most six. The room is measured from
      the previous frame and always keeps the password field's space, so picking another row does not change the list's
      height.
    - With the option on, the picked row is scrolled into view when the screen opens, after a server switch and when
      the arrow keys pick another row, never on a mouse click.
  - **An error's fix**: `view.status.kind` is `"connect"` when no login server answered and `"account"` when it
    refused the password (`net::login_error_kind`). The packs offer the server's settings, or the password field
    again, under the error.
  - **`host:port`** typed or pasted in the address (`hs.LoginSet("host", ...)`) puts the port in its own field.
  - For screenshots, `test.login` in `ui/settings/<pack>.txt` opens a card or page as the screen appears, and again
    when it changes. Values: `setup` (`setup2`, `setup3`), `account`, `servers` (Modern), `settings` (Modern;
    `more` too), `boxset` (Modern: `boxoptions`, `boxcopy`, and `boxplay`, which also plays the set; `boxcopygo` copies the first character's settings to the rest, `test.boxcopyparts` the parts; `boxundo` undoes the last copy), `addons`; the Gamepad pack also takes `server`, `more`, `notes`, `keys` and `servers`.
- **Interface per server**: the login screen switches at once to the picked server's interface. `hs.LoginSet("ui", id)` writes only `ui` to a saved server's `server.ini` at once; other fields wait for Save or Log in.

#### `lua_ui_layout.cpp`

LoadskinWnd (/loadskin) and LayoutCopyWindow (/copylayout).

- LayoutCopyWindow copies another character's UI.ini or defaults.ini, for a screen size its keys keep, over this character's windowed places; characters played last come first.
- Hailstone adds LC_CopyChatCheckBox / LC_CopyOptionsCheckBox (chat.ini, options.ini) and a first-entry offer: activate(0) at the zone-in of a character with no UI.ini, when hailstone.ini ui.offer_layout_copy (option offer_layout_copy, on by default) is on and another character has a layout. LC_FirstVisitText and LC_OfferCheckBox show only then.
- **Key Bindings** (`LC_CopyKeysCheckBox`) replaces the character's primary and alternate keyboard mappings with those from the selected character's `hailstone.ini`. The mappings include the source's default movement scheme and any keys it cleared. The copy takes effect immediately. The first-entry offer preselects this option when the source has saved client settings.
- **Nameplates** in Modern and Gamepad replaces the current character's saved custom nameplate layout and named profiles with the selected character's. The layout includes the enabled setting and the order of the name rules. The copy takes effect immediately. This option is unchecked the first time you open Copy Layout manually. The first-entry offer preselects it when the selected character has saved nameplate settings. It is disabled for defaults, layouts from the current character, and characters without saved nameplates.

#### `lua_ui_names.cpp`

NameChangeWnd, NameChangePetWnd and NameChangeMercWnd over `connection/game_connection_names.cpp` (CNameChangeWnd and its copies).

- The server's invitations (OP_InvokeNameChangeImmediate / Lazy, OP_InvokeChangePetName(Immediate), 0x63d7 / 0x4cd9 for the mercenary) open them with the reminder prompt unless `[Preferences] Disable*NameChangeReminder` is set; the immediate ones clear it.
- `/changename`, `/changepetname`, `/changemercname` with no name open the manual prompt.
- Submit Name (or Enter) checks 4..15 characters and confirms (0x7c / 0x8c / 0x8d); yes sends {new name, character name, 0} as OP_GMNameChange, OP_ChangePetName or 0x36db, showing "Request Pending" until the answer. The result prints and shows as an OK dialog; success closes the window.
- Disable Reminder asks, then saves the flag in the character ini, this client's `hotbuttons.ini` (`ActionsUi::char_ini_int` / `write_char_ini`, `GameConnection::set_character_ini`).

#### Other lua_ui files

- `lua_ui_items.cpp`: InventoryWindow, the bag windows (Pack<n>, BankPack<n>, SharedBankPack<n>), WorldContainer (the open tradeskill object, as a container or by Experiment; the plain fallback shows only without a pack's window), LootWnd, MerchantWnd, BankWnd / BigBankWnd, TradeWnd, GiveWnd.
- `lua_ui_chat.cpp`: the 32 chat windows, channel routing, the chat menu and [ChatManager] keys, tabs, in the saved user colours.
- `lua_ui_menu.{h,cpp}`: the cascade menu (Hailstone's layout, or a server's `uifiles/default/CascadeMenu.txt`; docs/layout.md). EQMainWnd is in `lua_ui.cpp`.
- `lua_ui_progress.cpp`: SkillsWindow, TrainWindow, AAWindow, TaskWnd, TaskSelectWnd.
- `lua_ui_market.cpp`: BazaarWnd, BazaarSearchWnd, BazaarConfirmationWnd, BarterMerchantWnd, BarterSearchWnd, BarterWnd.
- `lua_ui_marketplace.cpp`: MarketplaceWnd. MKPW_CategoriesTree, MKPW_Thumbnails, MKPW_NewItems and MKPW_FeaturedItems read as lists; the file's header gives their columns.
- `lua_ui_mail.cpp`: MailWindow and MailCompositionWindow.
- `lua_ui_video.cpp`: VideoModesWindow (modes, full-screen refresh rates, Accept with the keep-it question).
- `lua_ui_zoneguide.cpp`: FindLocationWnd and ZonePathWnd (no zone guide data on EQEmu).
- `lua_ui_fellowship.cpp`: FellowshipWnd (up to 64 server-supplied members, invitations, MOTD, leadership, XP sharing, exact vitality, campsite filters and expiry; vitality gauges 147/148) and AlertHistoryWnd.
- `lua_ui_story.cpp`: StoryWnd (storyline\\story*.txt, newest first; links via `stml_href_path`). Settings: hailstone.ini news.last_read / news.automatic; it shows at the first zone-in when a story is new and Automatic is on.

### Shared host pieces

#### User colours

`user_color_rgb(i)` (app/lua_ui_windows.h) is CDisplay's table of 99 plus Hailstone's 54 extended ones, read from the character's `chat.ini` [TextColors] over the shared settings in `hailstone.ini`, with the game's defaults. The Colors page writes `chat.ini` (`servers/<profile>/characters/<world>/<name>/`, core/character_files.h); the asset folder is never written.

#### Context menus

A model's `context_menu(host, x, y)` calls `UiHost::open_menu(x, y, rows)` (rows: text, colour, check, enabled, separator, `act`, `submenu`), drawn by `menus.lua` (`hs.GameMenus` / `GameMenuHover` / `GameMenuClick` / `GameMenuClose`). `hs.GameMenus(scale)` measures at a scale: modern's `menus.scale`, 125 % by default (Options > Interface > HUD & Windows "Menu Size", or Ctrl+wheel over a menu). Right click on a Lua window opens the model's menu; Alt + right click (or a "Window" row, `UiHost::window_menu`) opens this client's window menu.

Submenus open beside the row that opened them. They start on the right, switch sides when there is more room on the other side and the current side cannot fit the next menu, and carry that direction to deeper levels. The gamepad pack passes its panel width and row heights in screen pixels, so it uses the same placement with its larger controls.

#### Dialog owners

- `open_quantity(host, QuantityOpen, done)` (`game::quantity_dialog_open`) accepts at once or shows the dialog at the caller's point; `done` gets the quantity.
- Yes / no: `UiHost::confirm`; text: `UiHost::text_entry`. `UiHost::click_rect` is the last clicked child's screen rectangle.
- Models can answer drop-downs (`StockWindow::combo` / `combo_select`, `hs.ComboInfo` / `hs.ComboSelect`) and move their window (`take_move`: centred dialogs).

#### The UI scale

Game fonts are built at the display's content scale (or `--ui-scale`), and the packs lay out at that scale (`ui.GetIO().uiScale`). Sizes stored in the UI ini stay unscaled. `ui.GetIO()` returns the same read-only table every call (one per Lua state), with that frame's values; a write raises an error.

`ui.GetIO().fontRevision` changes when the font atlas is rebuilt, the minimum text size or the Font Size changes. Include it when
caching text measurements or clipping, since changing the face can change glyph widths at the same scale.

#### Font size

Options' Font Size (`hs.Option("font_size")`, `ui.font_size` in `hailstone.ini`, shared by every character) is a
percent of the text's size: 100 when 0 or absent, held to 75..200. It takes effect from the next frame
(`ImGuiLayer::set_text_scale`) and, unlike the UI scale, leaves window sizes alone, so large text can be clipped or
crowded in a window laid out for the default.

- The UI, chat, chat tab face, built-in and bundled Roboto fonts (with their icons) are built at it. The name plates'
  font keeps its own size setting.
- A fixed design size is multiplied once where it is applied: `ui.PushFont`'s px, the chat tabs' labels, chat
  bubbles and the map. The chat font numbers (`/chatfontsize`, `ui.ChatFontSize`) do not change.
- `ui.DrawText`'s size is real pixels and is drawn as given: a size measured from text already has the Font Size in
  it. A script passing a fixed one multiplies it by `ui.GetIO().textScale`, as Modern's buff trays and hotbar tiles do.
- A headless box builds the display's fonts, so it follows the display's Font Size (`UiSetup.text_scale`).

#### Window places

`src/ui/ui_ini.{h,cpp}`: at world entry, windows are placed from `servers/<profile>/characters/<world>/<name>/UI.ini` over the game's `defaults.ini`. The game directory's `UI_<name>_<server>.ini` seeds it and is never written.

- **Place and size**: the XML rectangle, then `Width`/`Height` and `XPos`/`YPos` for 1280x1024 and `...Windowed`. Windowed values are stored for 4096 x 4096 and moved by `ConvertToRes`, whose sums wrap in 32 bits as the original's do.
- **Shown or not**: `Show` comes from the character's file only (defaults.ini too for HotButtonWnd), and only for a window whose IniFlags have bit 8, as CSidlScreenWnd::LoadIniInfo @0x85dda0 reads it. Without it a window starts shown when its IniFlags have bit 9 (player, target, group, buffs, songs, gems, compass, chat, EQ button, hot bar 1). Hailstone clears it for the aura window, which RoF2 starts shown.
  - It is read again at each entry into the world, also after a camp back to the same character, whose new connection starts with the Potion Belt closed. Changes are written only while in game, and once more as the layout is saved on leaving, so character select never writes its own state into the last character's file.
- **Chat windows**: a file with no `[ChatManager] NumWindows` takes defaults.ini's extra chat windows as tabs of the main window; after that only the character's file counts. A deliberate change: through defaults.ini, "Other Chat" came back at every start after the player closed it.
- Moves, resizes and show / hide are written back to the same keys.

The game's defaults.ini lays the HUD out for a large window: at 1280 x 720 player, hot bar, group and chat overlap; `--window-size 1920x1080` shows them apart.

### Developer tools

#### Developer windows

The info panel, spawn list and "Lua UI" control window are off unless `ui.dev_windows=1` in `hailstone.ini`; Ctrl+Shift+D toggles them.

#### The performance window

Ctrl+Shift+P, `/perf`, or `ui.perf_window=1`. It shows frame times, the main loop's phases (60-frame average beside the slowest of the last 300), renderer counts, memory and traffic.

The **Rendering** section counts the grass while the window is open (`render::FloraStats`): triangles and squares drawn,
skipped as hidden and skipped as off screen, out to Flora Distance. Drawn and hidden are read back
from the GPU, a few frames late. Tick **Update every refresh** to watch them as you move.

The graph, percentiles and phases measure main-loop updates. A frame runs Sleep (the `--max-fps` wait), Update, UI,
Prepare (sky clock, pre-game, environment, weather, audio, particles, fog and light, haze and previews), Begin frame,
Record and Present. A phase marked more than once adds up. Skipped draws still contribute elapsed time.

On Vulkan and Metal, **Begin frame** includes setup and two waits. Look under **Frame sections** with **Client** or
**All** selected. **Frame fence** measures CPU time waiting to reuse an earlier frame's resources. **Acquire image**
measures time obtaining a display buffer. Both can take time with vertical sync off. The line below the phases gives
the actual scene and output sizes in pixels, the MSAA sample count and the selected presentation mode. On Metal,
immediate disables display sync and FIFO enables it. Frame generation can select FIFO independently of the setting.

Rendered FPS counts submitted frames. Displayed FPS counts images accepted for presentation, including repeats
and generated images, independently of the real image's result. It cannot measure when a monitor shows a pixel.
The developer HUD and bug reports use the rate of real images accepted for presentation. On Metal,
`/debug_perfdump` also gives the display cadence from `presentedTime` callbacks, dropped drawables and draws
skipped because no drawable arrived. The callback counts cover the current timing session on that swapchain.

**With frame generation** (docs/graphics.md "Frame generation") the performance window also shows the share of
submissions with an accepted in-between image, repeats at cuts and camera snaps, skipped images, present mode,
image count, pacing waits and GPU time where available. The GPU pass, frame generation and FSR 3 timers all
account for wrap at the queue's timestamp bit count.

**Log hitches** (`ui.perf_log_hitches=1`) logs every frame of 1.5 times the typical frame time or more (10 ms at least: at 144 Hz a frame that misses one refresh is a stutter) as `perf: hitch ...`, phases longest first, then sections of 1 ms or more (`; in it: ...`). The typical frame time is a running average of the frames that were not hitches; after 30 hitches in a row it starts again from the latest frame, so a lasting drop in frame rate (a heavier zone, a slower power state) is not logged as a hitch every frame. The wait of a frame held back in the background (`display.background_fps`) or minimised does not count, and such frames stay out of the typical time; one whose work alone (or a late wake) takes longer than that cap allows, and is a hitch by the rule above, is still logged.

**Frame sections** are laps marked by the main loop and `LuaUi::frame` (`core/frame_sections.h`): the Update, UI, Prepare and Record phases' main calls (Update: connection, automation, world objects, player, spawn smoothing; Prepare: the sky clock, pre-game, sky hour and environment, weather, audio, fire lights, particles, actor emitters, fog and view, scene light and haze, view area and previews), the Record phase's cover and water maps and the scene's parts (the same names with Vulkan, Metal and Direct3D 12 where they do the same work: "sky", "zone draw", "actors draw", "flora draw", "scene other"; "ImGui render" is the UI's alone), the grass work (grass tiles, grass plants, grass upload, grass draw), each Lua window and the map views' parts, the script scan and Lua GC. The "Frame sections" table shows each one's 60-frame average and slowest frame, with a filter (`app::SectionAverages`).

`/debug_perfdump` writes all of it to a file in one go, `<data>/debug/perfdump-<renderer>-<zone>-<time>.txt` (`perf_dump_file_name`; chat and the log say where) (`app/perf_ui.h` `perf_report_lines`), to compare runs or renderers: the renderer, zone and spawns, how the swapchain presents and what a frame waits for as it begins (the GPU's earlier frames, the display's next image: `render/frame_waits.h`), the share of rendered frames that acquired a drawable where some were offscreen (Metal without vertical sync), the frame rate with its 1% low and the frame times' median, p99 and slowest, each phase's average and slowest ("other" the time no phase took), every frame section by average with its slowest frame and the frames it ran in, and the GPU's passes when timed; then, as those tables keep only the last 60 frames, each section's and GPU pass's slowest frame since the last dump with its average in the frames it ran in and how many (`SectionPeaks`), so a part that runs now and then (a lamp cache's occluder) shows too. The window keeps its CPU history while closed unless paused. Open `/perf` before taking the dump to collect current GPU timings and the two waits under **Begin frame**. With a renderer module (Direct3D 12) it adds the module's presents since the last dump, however long ago, as a frame-rate overlay counts them (`render::Renderer::take_present_stats`): the rate and 1% low of the intervals between presents, their p99 and slowest, how many took 10 ms or more, and the frames DXGI showed for more than one refresh, then the slowest presents with where the module's submit spent each one's time (waiting for the GPU, preparing, recording, executing and presenting, the GPU frame, the refreshes it stayed up). It ends with the zone in play (`app/perf_ui.h` `zone_traits_line`: its time type and whether it is lit as outdoors, whether it has water, unknown where the renderer cannot tell, and whether the modern lighting needs the sun's shadow map there, `render/sun_shadow_need.h`) and what the renderer holds (`memory_report_lines`, from `Display::memory_report`). With Vulkan that is VMA's heaps and named parts (`VkContext::memory_report`): the sun's and the lamps' shadow maps, the opaque scene's colour and depth copies, and what VMA's blocks on the card hold against what lies in them ("kept unused"). With a renderer module it is the module's `rhi::Memory` (`rhi::Device::memory`): Direct3D 12 gives the driver's figures for the card's and the system's memory (DXGI's `QueryVideoMemoryInfo`) and the same parts under the same names, its texture heaps' reserved, used and kept-unused bytes, the textures committed on their own, the scene and post targets, the buffers, the idle buffers and upload pages kept, and its particle vertex copies. The performance window's Memory section shows the same for either renderer.

`/debug_framedump` writes the next frame as the renderer drew it, for a renderer bug a screenshot cannot explain, under `<data>/debug/framedump-<time>/` (`render::Display::dump_next_frame`). With Direct3D 12 (`render::Renderer::dump_next_frame`, `rhi::FrameDump`), `frame.txt` holds the zone, the camera and the frame's terms (its far plane, the scene's size and the shaders' screen terms), then the module's log: the frame's sizes and where each pass goes among the draws, every zone run (its range, pass, culling, indices, mode, flags and alpha test), every scene draw, each hook as it ran (the draw it ran at, its items and the command list it started in), where each depth image was read, and how many command lists ran. Each image is a `.f32` file of little-endian floats, rows top first, its size on its `image` line: the depth just before the zone's water copies, the copy the water reads (reverse Z), the depth just before the water, and the depth at the end of the scene. The module waits for the GPU for that frame.

With Vulkan (`render::VulkanFrameDump`, `render/vulkan/frame_dump.h`) `frame.txt` holds the zone, the camera, the scene's size and samples, the passes in order (`pass`), and the grass: what its shaders are given (the push block, the player, the wind, the camera) and one line for each distance step's draw, with its instances as the GPU's buffer holds them (how far from the player they stand, their least and greatest size, and how many hold a number that is not finite). The last lines (`counts`) are what the GPU made of each of those draws, from a pipeline statistics query: the vertices and triangles asked for, the vertex shader's runs, the triangles into and out of clipping, and the pixels shaded. A step with no triangles out of clipping had its blades collapsed or put out of view by the vertex shader; one with triangles and no pixels was hidden, or too thin to touch a pixel. While worker threads record the scene, the grass lines may come before or after the passes round them. The file is written a few frames later, when the GPU is done, and nothing waits for it. There are no depth images with Vulkan yet, and no counts in a Tracy build or on a GPU without `pipelineStatisticsQuery`.

`/debug_zone_light on|off|auto` (temporary) forces Coarse Lamp Light's pass on or off wherever it can run, with either renderer (`render::ZoneLightForce`, `ZoneLightSwitch::force`), in place of its choice by the lamp light in view (`zone_light_pays`, docs/graphics.md "The zone's light pass"); `auto` gives the choice back. With the camera still it shows whether the pass would pay in a view where it stays off, the thresholds having been measured with Vulkan.

`/debug_gpu_skip pass ...` (temporary) leaves the named passes of the Direct3D 12 module out of every frame from then on (`rhi::Frame::skip`, `render::Renderer::gpu_skip_names`: the characters in the scene, their sun shadows and reflection, the sky and its clouds, the zone, objects, flora and particles, all sun shadows, the whole reflection), each name switching its pass off or on again and `off` drawing them all. With the camera still it shows what each pass costs in the GPU's power, which the performance window's times do not.

`/debug_tile_memory [part ...|off|on]` (temporary) switches the parts of the Metal renderer's drawing for tile memory (`render/scene_options.h` `tile_part`, docs/graphics.md "Tile memory") from the next frame: each named part off or on again, `off` all of them, `on` none. With the camera still it shows what each saves, and whether one of them is what is wrong in a picture.

`/debug_perf_gather` (`app/perf_gather.h`) runs a list of steps one after another: each a change of the Options window's display settings (`ClientApp::set_display_option`, the quality choices with Apply) or, with the Direct3D 12 module, passes left out (`rhi::Frame::skip`). Each step starts from the settings the run began with, settles (4 s; 10 s where Apply made the renderer again) and is measured for 6 s: the frame times, the GPU passes (timed while the run lasts, as with the performance window open) and the card's power, clock and load from `platform::GpuPowerMonitor` (AMD's ADLX on Windows, `third_party/adlx`, from the driver's `amdadlx64.dll`; amdgpu's `hwmon` files on Linux; other cards report none), read about ten times a second on a thread of its own. At the end, or on `/debug_perf_gather stop`, leaving the world or closing the game, every option is set back through the Options window's path and its settings entry written back exactly as it was (or removed where it was unset). The report is a table of every step against the first (the board's watts and their difference, the chip's, the clock and the load, and what a frame waited for, the GPU or the display) under a header with the present mode and the frame cap, and each step's passes, in the log (`perf_gather:`) and in `<data>/debug/perf-gather-<renderer>-<time>.txt`, so a run with each renderer in the same place compares row by row. The first and the last step are the run's own settings: what differs between those two changed during the run (the machine warming up, something else at work), so a difference of that size between two steps says nothing. On a GPU with tile memory (Metal) the run draws as fast as it can: vertical sync, the frame cap and frame generation, which keeps vertical sync on, are off while it lasts whatever the settings say (`PerfGather::unheld`), as held to the display's rate every step takes as long as the last, and an Apple GPU lowers its clock to fit. The settings themselves are not touched, so a crash leaves them as they were. Compare the steps by their frame ms then: a frame begins on the GPU before the one before it has ended, so its passes can add up to more. Elsewhere the rate stays as the player has it, since the power of two steps compares at one rate. Both the log and the file are kept up while it runs: a step's row is in the log as soon as it is measured, and the file is written again after each, so a run that ends early keeps what it has. A step whose Apply was put back is marked "NOT APPLIED".

On Metal the SMAA and AA-off steps both use native resolution and one sample per pixel, with temporal upscaling off. The 50% FSR 1 step also uses Apply to switch away from any temporal upscaler. Compare each of these rows to the other rows with matching settings. For example, comparing native SMAA to a MetalFX baseline changes both resolution and anti-aliasing when MetalFX runs below 100%.

Apply or revert pending graphics changes before starting. The scene renderers report the active upscaler, scale, scene dimensions, sample count and SMAA state. The gather checks the settings at the start and end of each measurement. A step that could not apply its change, would repeat the baseline, or requires a known missing feature shows the reason in place of a timing. Moving the window to the background or loading during a measurement invalidates that step. The Metal command buffer time is reported separately. It covers the GPU work in the buffer and must stay out of the sum of the passes.

During play each Metal window logs its focus, update cap and draw cap when they change. After 30 seconds at the same caps it logs updates and submissions per second. A box set's first player follows the set's background rate while other windows are queued or running. With no explicit rate set on Metal, unfocused members draw at 10 FPS while the game loop keeps its usual 30 Hz budget, subject to the player's lower frame cap. Minimising pauses draws. The zone-in cover can draw while the world settles.

`/debug_timeday 14` (or `6:30`, a 24-hour time) draws the light and sky at that hour, to test the sun, its shadows and its glint on water at any time of day; `/debug_timeday off` (or no argument) goes back to the game's hour. Only the drawing changes: the game's clock, `/time`, the music and anything a script reads keep the server's time (`game::parse_sky_hour`, applied after a zone's own lighting hour).

Plugins and scripts have rows of their own. Each native plugin's pulse hooks (its `OnPulse` among them) are "Plugin <name> pulse", and its `OnUpdateImGui` and ImGui hooks are "Plugin <name> imgui". A Lua script's resume is "Script <name> pulse", and its `mq.imgui` windows are "Script <name> imgui". The client's own pulse hooks are "Hooks <owner> pulse". A plugin can time its own parts beneath its rows (the SDK's `frame_section`, docs/plugins.md "Timing a plugin's parts"): HSMono gives each C# script's `OnPulse` and `OnUpdateImGui` as "Plugin HSMono/<script> pulse" and "... imgui", only in the frames the script was called (not while `mq_Delay` holds it). The pulse rows are inside "automation", and the imgui rows inside "plugins and scripts imgui". Work a plugin does on its own threads is not counted.

Buttons above the filter pick the rows of one kind by their names' prefixes (`core::frame_sections::kind_of`): All, Plugins, Scripts, Lua windows (`Lua window ...`) or Client (every other row). The text filter applies on top, so Plugins with `hsmono` shows HSMono's two rows. With Plugins, Scripts or Lua windows picked, a line under the table gives the rows' averages added up; the kinds' rows do not nest, so the sum is their time together (a plugin's parts, inside its own rows, are not added).

Besides the average over every frame, the table gives "per run", the average in the frames the row had time, and "ran", how many of the 60 frames those were. A script that waits most frames has a low average, a small "ran" and its real cost in "per run". A click on a column's header sorts by it; the average, longest first, is the default.

- On Vulkan with `display.parallel_record` (docs/graphics.md "Worker threads"), per-renderer laps are "... queued"
  and time only setup and queuing. Recording is in "scene record (opaque)", "scene record (zone)" (the wait when
  queued work is flushed before the zone's and the decals' own steps) and "scene record"; the zone's depth pre-pass is "zone depth queued" (or
  "zone depth draw" inline) and its light pass on the calling thread is "zone light record". Inline recording
  on Vulkan and Metal shows "... draw".
- The table is rebuilt twice a second (`app::kSectionsRefresh`) and on a filter change, drawing only rows in view: rebuilding every frame cost the time it measured.
- Sections nest: "Lua UI frame" holds every "Lua window ..." row.
- The Minimap's row includes "map marker collection", "map view lines", and "map filter geometry". The line
  draw keeps a nearby candidate list until the view moves beyond its margin or the map lines change. The marker
  collection goes over every spawn four times a second; in between it reads the group and, with a server plugin's map
  hooks, asks about the marked spawns again. A cached minimap draws again when that look is due (`note_redraw_in`).
- "KB/frame" is what the Lua state allocated in "Lua UI frame" and each window (`LuaUi::allocated_bytes`; `core::frame_sections::add_bytes`): the collector's future work. Short strings (40 bytes or less) are interned and free on reuse; per-frame tables, closures and long strings are what it counts.
- The Actors row counts instances not posed this frame.

**HUD refresh** (the last 5 seconds, `app::HudRefreshMeter`): with the UI Refresh Rate capped, how often the HUD was
drawn (and how often the cached image was shown instead), how many routine refreshes were skipped and what painted
the rest (a Lua window's inputs, other windows, a timed request from a plugin or this window, the once-a-second
repaint), paints for other reasons (input, the cursor, a game request ...), and per paint how many Lua windows ran and
how many were kept, and the same for the other ImGui windows (the client's, plugins' such as HSMono's scripts',
scripts'). Two lists below: the Lua windows drawn on every refresh with the call that makes them
(`LuaUi::volatile_windows`), and the other windows on the last paint, drawn or kept (`LuaUi::other_windows`). The
window itself updates twice a second and keeps its drawing between (ImGui's skip-refresh, `PerfUi::keep_drawing`),
asking for a repaint for its next update, so having it open does not keep the HUD from skipping refreshes; its
requests show as timed requests, about two a second. **Update every refresh** draws it every time instead.
`/debug_hudstats` prints the same, once, in chat and the log, and draws nothing: the clean measure.

**GPU passes.** Metal shows elapsed GPU time for the scene command buffer alongside its sampled stages.
Vertices can have their own row. Unattributed time between encoders includes any scheduling gaps, with
intervals around MetalFX labelled separately (docs/graphics.md "Metal"). Where the GPU cannot time stages,
one **Metal frame** row gives the command buffer time. Both measures leave out drawable acquisition and
the separate presentation command, and can overlap CPU work and waits.

GPU samples advance on completed readbacks, independently of HUD refresh. The dump reports CPU update
IDs, GPU sample count and readback age. On Metal it also reports build, focus, effective caps, scene and
output sizes, upscaler, anti-aliasing, sharpness, frame generation, sampled frame IDs and how often each
effect interrupted the scene or needed a snapshot. Closing the window clears GPU history. Zoning or
changing Metal's reported setup also starts a new GPU sample window.

On Vulkan, the table shows each pass's time, averaged the same way, with the total: sun cascades, cover and water maps, light cubes, sky, zone, objects, characters, translucent, AO, bloom, post, UI and frame generation. With the Direct3D 12 renderer the module times its own passes the same way (`rhi::GpuPasses`, `Frame::gpu_passes`, while the window is open), named as Vulkan's where the work is the same ("sun shadows", "zone", "actors", "flora", "ambient occlusion", "bloom", "UI") and by its own where it differs: "reflection", "scene draws" (the frame's `rhi::Draw`s between the module's own passes), "water, translucent draws", "temporal resolve" and "post (fog, grade)", which marches the zone's fog over the full-size depth. `/debug_perfdump` writes them under "GPU passes" while the window is open, with either renderer.

- On Vulkan, each pass is timed between `VkContext::gpu_mark` timestamps (`render/gpu_timer.h`), written only while the window is open and read back a frame or two late, so nothing waits on the GPU.
- On Vulkan with `display.parallel_record` each mark in the scene is a timestamp in a secondary buffer of its own, executed between the draws before and after it, so the scene keeps its per-pass rows. "opaque resolve, copies" is the translucent split's resolve and copies; "scene end (resolve)" the scene's last resolve.
- The zone viewer's `--gpu-timing` (with `--frames`) logs each pass's mean as `gpu pass: ...`, on Metal too.
- `--bench N` (the viewer and the client) waits until the zone has settled and stayed so for `--bench-settle S`
  seconds (viewer 2, client 10), times N frames, logs one `bench:` line (mean, p50, p95, p99 and slowest frame time,
  hitches, resident and committed memory, device-local GPU allocations; `app/frame_bench.h`), then leaves: the
  viewer at once, the client as a closed window does (`/camp desktop`, so the server keeps no link-dead character for
  the next login; it quits regardless 60 s later). With
  `--no-vsync` the client presents unthrottled for that run too. `tools/perf_track.py` runs it each night (docs/ci.md
  "Nightly performance"). The viewer also logs `bench-section:` for each main-thread frame section over the timed
  frames (`mean_ms=`, `name=`), largest mean first; without `--bench` it logs no sections.
- A frame's time is from the return of one real frame's `vkQueuePresentKHR` to the next (`app::PresentInterval`),
  what reaches the display: a frame cap's sleep, a wait for a swapchain image and a wait inside the present count in
  the frame they held back. Under a cap a late frame shows as a long frame; it used to be timed from after the cap's
  sleep, which timed the cap. Frame generation's in-between frames are not counted, and a loop that presented nothing
  adds no frame.
- On a headless surface (SDL's offscreen driver, `VK_EXT_headless_surface`, as every headless bench runs) the
  swapchain asks for 12 images (`render::kHeadlessSwapchainImages`, up to the surface's maximum); a window keeps its
  usual count. Mesa's headless swapchain hands back the image presented one frame before once every 2^N - 1 frames
  (N images), and that frame waits a whole GPU frame: with 5 images that was 3.2 % of frames, a false p99 and max in
  every GPU-bound headless bench before this change.
- The client's `--max-fps 0` lifts `display.max_fps` for the run, so an uncapped bench needs no ini change; before,
  0 was taken as "not given" and the saved cap stayed. Use a nonnegative integer or `auto` (also accepted as `-1`).
  Invalid arguments stop startup with an error so a typo cannot silently lift the cap.
- The client also logs `bench-ui:` for HUD work, `bench-hud:` for repaint reasons (with `skip_unchanged=`, the
  `ui.skip_unchanged_refreshes` it ran with), and `bench-gpu:` for mean GPU pass times. The GPU timings are read
  when a frame slot can be reused, so they arrive a couple of frames behind the CPU timings.
  With GPU culling enabled, `visibility setup`, `visibility reduction` and `visibility selection` separate
  preparation, depth tile construction and draw command generation.
- The client's `bench-crowd:` line averages zone spawns, actor instances supplied to the renderer before pose
  culling and actor draw calls over the same settled frames. None of these counts measures visible players.
  It ends with the characters and draws left out behind the zone, and the share of frames that tested for them
  (docs/graphics.md, "Hidden characters").

#### A Tracy build

For one timeline of the frames, the client's sections, the worker threads' jobs and the GPU's passes, build the client
with the [Tracy](https://github.com/wolfpld/tracy) profiler in it:

```sh
cmake -S . -B build-tracy -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DHAILSTONE_TRACY=ON && cmake --build build-tracy
```

Give it a build folder of its own, as here: the option stays on in a folder once set, and `tools/premerge.sh` refuses
such a folder, since what ships is built without it.

Build it optimized (`RelWithDebInfo` or `Release`): without a build type CMake optimizes nothing, and the times mean
little.

Then start the client or the zone viewer, and connect Tracy's viewer to `127.0.0.1`, or record to a file:

```sh
tracy-capture -a 127.0.0.1 -o hailstone.tracy -s 30     # 30 seconds
tracy-csvexport hailstone.tracy                         # each zone's count, mean, least and most; -g: the GPU's
tracy-csvexport -F -S hailstone.tracy                   # the frames' figures, once more for each section
```

A build records only while a viewer is connected, so the first moments are missed even by one that waits already. To
record the start whole, let the client wait for the viewer, here 20 seconds at most (60 is the most):

```sh
HAILSTONE_TRACY_WAIT=20 build-tracy/hailstone/hailstone
```

The viewer and the command line tools must be **version 0.15.1**, the version `cmake/Dependencies.cmake` pins; another
one refuses the connection. A second client on the computer takes the next port (8087; `-p 8087`).

**Never share such a build.** Any program on the computer can connect to it and read what it does. The option is off
by default, releases are built with it off, and a build with it on says so at the top of its log. With it off nothing
of Tracy is downloaded or in the binaries (`tests/profile_test.cpp` looks).

What the timeline shows:

- **Frames**: the main loop's, as the performance window counts them.
- **Zones**: `core::frame_sections::Timed` (scripts' and plugins' pulses), the waits for the GPU and the display
  (`vkWaitForFences (frame)`, `vkWaitForFences (resize)`, `vkAcquireNextImageKHR`), the submit, and the larger parts
  of drawing (`zone draw`, `actors prepare`, `shadow maps`). The GPU idle waits carry the name of their caller:
  `wait idle (frame generation)`, `wait idle (fsr3)`, `wait idle (shadow)`, `wait idle (smaa)`, `wait idle (scene options)`,
  `wait idle (renderer restart)`, `wait idle (simulate loss)`, `wait idle (scene-resize)`, `wait idle (bloom)`,
  `wait idle (water)`, `wait idle (cloud-resize)` and `wait idle (upload piece)`; without a name `wait idle`. The
  upload submit is `vkQueueSubmit2 (upload)`, and the presents are `vkQueuePresentKHR (generated)` and
  `vkQueuePresentKHR (real)`. With Direct3D 12 and OpenGL `module frame`: a renderer module has no zones of
  its own. Direct3D 12 also has `module wait for frame`, and the parts of its frame as plots (`module record` and the
  others).
- **The load of a zone**: `zone load` and the steps in it (`zone files`, `smooth ground`, the zone renderer's, `navmesh`,
  `zone flora`, `sky` and more); the workers' `collision`; and what a character or an object waits for (`character
  dress`, `object textures`).
- **A new look put up in play**: `new look`, in it `character texture on the spot` (a texture that has to be read there
  and then; in it `character file` and `decode texture`), `mip levels`, `upload texture` and `upload buffer`. The same
  names on the threads that prepare a look; `character textures again` is a look that went back to one for textures it
  missed. The plot `looks waiting for a texture` counts, each frame, the finished looks held back because another job is
  reading a texture of theirs.
- **Packets from the server**: each one's handling as `packet <kind>`, with the plugins' hooks on it. The names are
  those of `net/opcodes_rof2.inc`; one that is not there, such as Hailstone's own, is `packet of another kind`. Never
  what is in it.
- **Sections**, stretches of many frames that the viewer's statistics, its comparison of two traces and
  `tracy-csvexport -F -S` can be limited to. Two kinds, which overlap:
  - *Where the player is* (`app/play_stage.h`): `login` (the login screens and the connecting up to character select,
    also after a camp), `character select` (creation too), `loading` (from the moment a character enters or leaves a
    zone until the loading screen goes) and `zone <short name>`. The zone viewer has its zone, and
    `loading` when Tracy was connected before the load (`HAILSTONE_TRACY_WAIT`).
  - *Waiting for the server*: each `wait: ...` (`net::server_wait`). The client works meanwhile too: what it did is in
    the zones below it.

  A section begins just after a frame does, so the frame in which it ends counts for both. Its exact length is in a
  message at its end (`tracy-csvexport -m`). A viewer that connects halfway gets the section from that moment on, and
  one still open when the capture stops runs to its end. No section names a character or a server.
- **The start**: `client start`, `start add-ons`, `add-ons changed`, `add-on lists`, `scan Lua folder`, `load Lua
  script` and `character select scene`.
- **A GPU device recovery**: `recover device`, around `ClientApp::recover_device`.
- **Jobs**: on each worker `parallel loop`, `background task` and the scene's recording jobs under their pass's name,
  and on the job threads (`flora growth`, `appearances`) each job. Threads have their names.
- **Plots**: every frame section, one point each time it is timed (`frame_sections::add`, which `Timed` and `Lap` call).
  Each frame also has `presents a frame` (0, 1 or 2 images: with frame generation also the generated or repeated image).
  The plot `scene lights` shows the number of scene lights the frame lighting uses (0 for classic/smooth, up to 128 for
  modern).
- **Laps** (`frame_sections::Lap`, the stretches of Update, UI, Prepare and Record) are zones too, under the section's
  name. The zone needs its name at the start, so the code tells it there (`Lap::mark(name, next)`, `Lap::begin`); the
  section's time runs from mark to mark as ever, so where a condition decides what comes next a zone can be a little
  shorter than its plot. The client's `zone draw` and `flora draw` sections are the renderer's own zones of that name.
- **Uploads to the GPU**: `upload texture` (in it `mip levels`, `image memory` and `upload staging`), `upload buffer` and
  `upload submit`, and the plot `uploaded a frame`. The plot `upload batch bytes` shows the staged bytes of each upload
  batch; `upload staging in flight` (bytes) and `uploads pending` (count) come every frame. A batch of 64 MiB or more
  gives a message `upload batch 64 MiB or more (<MiB> MiB)` (Warning), of 256 MiB or more `upload batch 256 MiB or more
  (<MiB> MiB)` (Error); only as a profiler message, not in the log.
- **Waits for a lock**, only when another thread had it: `wait for the character library`, `wait for the texture
  claims`, `wait for the file writer's queue`, `wait for a file being written` and `wait for the log`. Another lock
  gets one with `core::profile::LockGuard` or `unique_lock` in place of the standard's.
- **Files**: `wait for the file writer` on the thread that waits; on the writer's `save file` (in it `synced write`),
  `append to file`, `flush files` and `file job`. No file names.
- **Pipelines**: each one made, by its family, and a message for one that was not in the pipeline cache.
- **Video memory by kind** (Vulkan only): each thing the renderer holds on the card is in one of Tracy's memory pools,
  `video memory: characters`, `zone`, `plants`, `objects`, `sky`, `effects` (particles, weather, spells), `interface`,
  `shadow maps`, `targets` (what is drawn into) and `swapchain` (the driver's size of its images); what no code named
  is in `other textures` and `other buffers`. `main memory for the GPU` is not on the card. A viewer that connects late
  gets everything that lives, so two captures hours apart show what grew. The plots `video memory by kind` (their sum)
  and `video memory kept unused` (free room in the allocator's blocks) come close to `video memory`, the driver's own
  figure; the rest is the driver's, and textures shared between clients. Name what new code takes with a
  `core::profile::GpuMemoryScope` (`core/gpu_memory.h`).
- **Memory and counts**, ten times a second: `resident memory`, `video memory`, `UI Lua heap`, and the `characters` in
  range, those posed and their draws. Besides `video memory`, those also include `video memory budget` (bytes),
  `video memory allocations` (count) and `video memory percent` (0 to 100; 0 without a budget), and the frame
  generation counters `frame generation images` (swapchain images), `frame generation generated` (generated in total),
  `frame generation skipped` (repeats plus frames without a second image) and `frame generation active` (1 or 0).
- **Messages**: the log's lines, each at its moment. The capture's trace information names the build it came from.
  While a viewer is connected, one line tells the environment: `Hailstone environment: build <build>; GPU <gpu>;
  validation on|off; overlays: <tools or none>`. The tools named are only the known overlay tools (the same labels as
  the overlay warning); the driver's layers are never enumerated. A viewer that connects later gets the line again. An
  upload batch of 64 MiB or more appears as Warning, of 256 MiB or more as Error (see Uploads to the GPU). The log line
  of a lost device begins with `GPU reset: ` (the fault line below it is unchanged).
- **GPU passes** (Vulkan only): the performance window's "GPU passes", placed on the CPU's timeline through
  `VK_EXT_calibrated_timestamps`. They are timed while a viewer is connected. They are handed over a frame or two late,
  so the "CPU" times Tracy gives a GPU zone, and its delay between the two, mean nothing here; the GPU times do.
  A pass's time runs from the mark before it. So `clouds` (the volumetric clouds) holds what the sky prepares before
  them too, and `sky prepare (clouds)` what is left after them; `ray lighting` follows `frame start, uploads`.
- **Pixels and triangles a pass** (Vulkan only): the plots `pixels: <pass>` and `triangles: <pass>`, under the GPU
  passes' names, while a viewer is connected. Pixels are the fragment shader's runs: a pixel drawn over is counted each
  time, a multisampled one once. Triangles are those sent in, before any is thrown away. Work outside a rendering
  (compute, copies) has none. They come a frame or two late, as the passes do. What the
  client's worker threads record after the scene's last mark (the target ring) has no pass and is not counted.

**Which function takes the processor's time** is an option of its own, as it costs time with no viewer connected too.
Add `-DHAILSTONE_TRACY_SAMPLING=ON`: each thread is looked at 1,000 times a second (`TRACY_SAMPLING_HZ=<n>` in the
environment sets another number), and Tracy's statistics list the functions, also those without a zone. The build keeps
frame pointers for it, so compare its times only with its own. With Tracy connected the zone viewer takes 0.1 to 0.2
GiB more memory for it, and the client about 0.9 GiB after a minute in a zone, still growing slowly.

- **Linux** needs no root where `/proc/sys/kernel/perf_event_paranoid` is 2 or lower: it then sees the client's own
  code, not the kernel's.
- **Windows** needs the client started as an administrator; without that there are no samples.
- What the system would add as root (thread switches, the kernel's functions) is not needed for it.

**Share a capture only where you would share the log.** The log's lines name characters and servers, and Tracy itself
stores your user name, your full name where the system knows it, and the computer's name. `tracy-update -s m` takes the
messages off the timeline, but their text stays in the file.

A new mark is one line, `const core::profile::Zone zone("name");` (`core/profile.h`), which is empty in every other
build; in long code without scopes of its own `Steps` names one step after the other, and `Section` is for what lasts
many frames. Compare measurements only between builds with the same setting: the marks cost time while a viewer is
connected.

#### Lua garbage collection

The Lua UI's collector runs in generational mode; `LuaUi::frame`'s first collection after loading switches it and makes the scripts' state the old generation.

- **Minor collections** (each 20 % of heap growth) reclaim the short-lived objects created during drawing.
- **Major collections** are the host's. When the heap reaches three times what was live after the last one (`kGcMajorTrigger`), a cycle begins that `LuaUi::frame` spreads over many frames, between the window draws: incremental steps with a time budget a frame ("Lua GC step"), the collector stopped meanwhile so that no window draw collects. The end, back to generational mode, is one pause ("Lua GC major"). A cycle that reaches five times the live heap or takes 20 s is finished at once in one long pause. A cycle is logged when its longest pause was 8 ms or more.
- Lua 5.5's own shift to major collections would run untimed inside window draws, so it is pushed to about eleven times the live heap (`LUA_GCPMINORMAJOR` 1000 %). If Lua shifts anyway (lgc.c `checkminormajor`), the next frame collects and returns to minor mode.
- "What was live" is Lua's `GCmajorminor`, read in `src/ui/lua/lua_gc_live.cpp`, the one file that includes Lua's internals.

This replaced an incremental collector whose catch-up paused frames up to 40 ms.

How to keep a Lua window's allocation down and measure it is in [Lua UI performance](#lua-ui-performance).

#### Settings

- Graphics settings (`display.msaa`, `display.tonemap`, `display.exposure`) are in `docs/graphics.md`.
- `ui.cpp_windows=1` in `hailstone.ini` keeps the C++ windows on beside the Lua ones.
- In `ui/settings/<name>.txt`, `enabled.<window>=0` turns a script window off and `test.pos.<screen>=x,y` pins a window (for screenshots).

#### Testing aids

- `test.tab.<window>.<tab box id>=n` in `ui/settings/<name>.txt` opens page n once (`W.Tabs`).
- `--auto-keys` also takes:
  - `UI:<window>:<child>`: a click on a child;
  - `LIST:<window>:<list>:<row>[:<column>]`;
  - `DLIST:<window>:<list>:<row>`: a double click;
  - `COMBO:<window>:<child>:<index>` (a list cell's box is `<list>:<row>`);
  - `MENU:<window>:<x>:<y>`: a right click, the context menu;
  - `MENUROW:<menu>:<row>` (0-based).
- `HAILSTONE_AUTO_DOOR_ID=n` makes `--auto-door` walk to door n; `HAILSTONE_AUTO_DOOR_SECONDS` lengthens the walk.
- `GameConnection::receive_zone_packet_for_test` feeds packets to windows in tests (`tests/ui_windows_test.cpp`).
- `--frames` counts login and loading frames, which run below the cap. Time a click late (or log `ui.GetTime()`) when a screenshot must show a self-closing dialog.

#### Checking

Log in to the local test server (`--host 127.0.0.1 --port 5997 --user ... --character NAME --frames 900 --screenshot FILE`, `XDG_CONFIG_HOME` set to a scratch directory, a fresh one for first-login layouts) and look for "ui script error" in the log.

- `--auto-keys INVENTORY,TOGGLE_OPTIONSWIN,...` presses window keys.
- `--show-items N` opens the inventory and bags (1), picks up the first item (2, shift-pickup 8), shows the primary weapon's item display (4), opens the main menu (16) or a spell display (32).
