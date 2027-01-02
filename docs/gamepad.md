# Gamepad support and the gamepad UI

Hailstone can be played with an Xbox, PlayStation, Nintendo or generic SDL3 gamepad through `ui/gamepad`, a UI
pack built for it (`input=gamepad`). This is a **client extension**: RoF2 has no gamepad scheme.

The pad only *presses the client's key commands* (game/keymap.h, `KeyCommand`), through the same `key_command` /
`movement_.command` paths as the keys, so every game rule stays the game's. The stick gives the digital forward /
back / strafe commands, since the keyboard commands have no analog speed.

Mouse and keyboard keep working alongside the pad, with any UI pack. The gamepad pack lays its windows out for the
pad: large text and targets, focus navigation instead of a pointer, no window that needs typing.

## 1. Layers

| Layer | Where | What it does |
|---|---|---|
| Device | `src/platform/window.*` (SDL_INIT_GAMEPAD) | opens and closes pads on hot-plug and fills `InputState::pad` (buttons, axes, type) once per frame |
| Bindings | `src/game/gamepad_bindings.*` (pure, unit-tested) | maps pad buttons and chords to key commands, or to the pad's own actions (cross hotbar slot, mode switch, camera) |
| App | `src/app/client_app_gamepad.cpp` | in game mode, turns the bindings into key events, movement and camera; in menu and cursor modes, hands the pad to the windows |
| ImGui | `src/ui/imgui_layer.cpp` | `NavEnableGamepad`; menu mode lets the SDL3 backend drive ImGui navigation |
| Lua | `src/app/lua_ui_gamepad.cpp` (`hs.gamepad`), `src/ui/lua/lua_imgui.cpp` (navigation calls) | gives the windows the pad's state, its mode and its glyphs |
| UI pack | `ui/gamepad/` | the HUD, the cross hotbar, the main menu and the gamepad windows |

## 2. Modes

The pad is in one of three modes (`hs.gamepad.mode()`).

**game**: the pad moves, turns the camera, targets and fires hot buttons. ImGui gets no pad input.

**menu**: a gamepad window has the focus. The pad drives ImGui navigation (D-pad or left stick moves, A activates,
B goes back or closes, LB / RB switch tabs); the game gets nothing.

- The Main menu action (Start by default) or any gamepad window that asks for focus enters it. Closing the last
  window leaves it.
- A mouse click elsewhere takes ImGui's focus but not the pad: the pad's next button gives the newest window its
  focus back.
- Windows asking in the same frame all count, the last on top; when the top one closes (a Tip over the merchant),
  the one under it takes the focus.
- Windows restored at zone-in do not ask, so the pad starts out playing.
- Pad items must use `ui.ButtonFlags.EnableNav`: ImGui 1.91 leaves invisible buttons out of navigation.
- It also ends when no window has had the focus for a few frames.

**cursor**: for windows not built for the pad (the temporary C++ windows). The left stick moves the pointer, the
right stick scrolls; A is a left click, X a right click, B leaves. Back toggles it from game mode; the real mouse
moving or clicking ends it. The main menu enters it only for a tile chosen with the pad.

The pad's commands act even while a window has the keyboard: the pad is not the keyboard.

### Interface lock

With the interface locked (/safelock) the pad loses what the mouse and locked keys lose:

- its key commands go through the keys' refusal;
- its hot buttons, interact, cancel, targeting and camera do nothing;
- menu and cursor modes fall back to game mode;
- `hs.gamepad.down` / `pressed` / `released` answer false.

The chat input's windows are exempt (`pad_chat_window` in app/gamepad.h), so a pad alone unlocks it: Back + Start,
then `/safelock <password>` on the keys (or the quick-chat list's "/safelock ..."). Checked: __ProcessMouseEvents,
__ExecuteCmd.

### Input scripts

Testing: `--input-script` (app/input_script.h) plays a virtual Xbox pad's buttons and sticks, keys, typed text and
mouse input at set times after zoning in, so all of the above can be checked without a pad.

- `c<seconds>` counts from when character select appeared (`3.5 text /camp; c3 pad start` camps and re-enters);
  `d<seconds>` from a link death's disconnected screen.
- It also takes screenshots, logs the pad's mode and ImGui's focus, sends the close request (`close`) and silences
  the links (`droplink`).

## 3. Default bindings (game mode)

Button names use Xbox labels. The UI shows each pad's own glyphs (`hs.gamepad.glyph`).

| Input | Action | Key command |
|---|---|---|
| Left stick | move: forward / back past 0.35, strafe left / right past 0.5 | CMD_FORWARD, CMD_BACK, CMD_STRAFE_LEFT/RIGHT (held) |
| L3 (click) | autorun toggle | CMD_AUTORUN |
| Right stick | camera: sideways turns (like mouse look), up / down tilts | (yaw_, pitch_, as update_mouse_look) |
| R3 (click) | first person / camera behind the player | (camera_distance_ 0 / last) |
| A | use / interact: the target's right-click action when it is in range, else USE (doors, objects) | USE, or the spawn's right click |
| B | cancel: stop casting, else close the top window, else clear the target | CMD_STOP_CAST, CLOSE_TOP_WINDOW, CLEAR_TARGET |
| X | auto attack toggle | AUTOPRIM |
| Y | jump | CMD_JUMP |
| LB / RB | previous / next NPC target, nearest first | CYCLENPCTARGETS (RB), its reverse (LB) |
| D-pad up / down | cycle self and group members (F1..F6) / sit or stand | TARGETME, PARTY1..5 / SIT_STAND |
| D-pad left / right | hot bar 1 previous / next page | HOTPAGE1_* |
| LT held, RT held, LT+RT held | **cross hotbar** sets 1, 2 and 3: while the trigger is held, D-pad and face buttons fire that set's 8 slots instead of their usual actions | hot buttons (below) |
| Start | main menu (menu mode) | |
| Back | cursor mode toggle | |
| Back + Start | toggle the chat input (an on-screen keyboard in the gamepad pack) | |

A hot bar paging rule (a Hailstone extension, docs/layout.md) holds in this pack too; Options > Hot Bars sets a bar's
rules with the pad, as the Modern pack's Hotbar Manager does. While one holds, the bar's page shows in the accent colour with the reason on hover, and a line above the
cross hotbar names each of its bars the rule has turned. D-pad left / right still change the page picked by hand,
which shows again once the rule stops holding.

The **cross hotbar** has 3 sets of 8 slots: D-pad left, up, right, down, then X, Y, B, A. By default they are hot
bars 1, 2 and 3, buttons 1–8 (LT, RT, LT+RT). A slot fires `ActionsUi::hot_button(bar, button)` as a hot button key
does, so the hot bar windows show and edit the same buttons. A new character's bars hold no spells: LB on a memorized
gem in the spell book puts one on a slot (the slot picker), as X does for abilities, disciplines and AAs.

A trigger counts as held past 0.5; the stick dead zone is 0.2 (radial). Every value is a setting.

When housing placement starts from a menu, the controller switches to cursor mode after you release A.
Use the left stick to aim or move the preview, A to place, and B to cancel or return to game mode.
D-pad Up cycles placement modes, LB and RB rotate, and the right stick adjusts height in Free mode.

## 4. Settings

The bindings and vibration settings use the character's `hailstone.ini` while playing
([settings layout](layout.md#a-characters-settings)). The shared file supplies initial values.

```
gamepad.enabled = 1
gamepad.deadzone = 0.2
gamepad.trigger_threshold = 0.5
gamepad.camera_speed = 2.5        ; radians per second at full right-stick deflection
gamepad.invert_y = 0
gamepad.rumble = 1
gamepad.rumble_intensity = 100
gamepad.rumble_preset = 0
gamepad.rumble_hp = 25
gamepad.rumble_mana = 20
gamepad.move_threshold = 0.35     ; the left stick's forward / back
gamepad.strafe_threshold = 0.5    ; and strafe
gamepad.cursor_speed = 900        ; cursor mode: pixels per second at full left-stick deflection (100% UI scale)
gamepad.bind.<input> = <action>   ; e.g. gamepad.bind.x = AUTOPRIM, gamepad.bind.lt+a = hot:1:8
gamepad.cross.<set>.<slot> = <bar>:<button>
```

`<action>` is one of:

- a `KeyCommand` name (`game::command_by_name`), with or without `CMD_` (`CMD_FORWARD` = `FORWARD`);
- `hot:<bar>:<button>`, or `none`;
- a pad action: `menu`, `cursor`, `camera_toggle`, `camera_iso` (the isometric camera on or off,
  docs/isometric.md), `interact`, `cancel`, `target_prev`, `target_next`, `target_group` (D-pad up's self and group
  cycle), `hotpage_prev`, `hotpage_next` (D-pad left / right), `chat`.

`<input>` is a button name, a trigger chord (`lt+a`, `rt+up`, `lt+rt+x`) or `back+start`. A chord with no binding
of its own gives its cross hotbar slot (D-pad and face buttons) or the plain button's action. Only the bindings that
differ from the defaults are written.

The gamepad pack's Options page edits them. The numbers are also client options (`hs.Option` / `hs.SetOption`):
`gamepad_<setting>` in whole steps (thresholds and dead zone in percent, camera speed in tenths, booleans 0 / 1).

Interact (A) uses the target's right-click action within 15 units, else USE on what is at the screen's middle, else
the nearest door in front.

### Controller vibration

Open **Options → Controls → Controller Vibration** in Modern or **Options → Vibration** in Gamepad. Check the
controller name and use **Test vibration** to send a short pulse. A successful send means the driver accepted
it. If you feel nothing, check the device's own vibration setting. **Rumble** turns off all vibration, including
scripts and tests. **Overall strength** scales all output from 0 to 100%. Visual and audio cues still work.

Automatic alerts start disabled. Pick an **Alert preset** (`gamepad.rumble_preset`).

| Value | Preset | Events |
|---|---|---|
| 0 | Disabled | No gameplay alerts. Tests and scripts still follow Rumble. |
| 1 | Essential | Low health and crowd control |
| 2 | Balanced | Essential plus an interrupted cast, the first hit after eight quiet seconds, group and raid invitations, resurrection offers and levels gained |
| 3 | Immersive | Balanced plus low mana, a fizzle or missed note, incoming tells, a group member's low health, achievements, artifact loot and successful fishing |
| 4 | Custom | Your own event selection |

Changing an event selects Custom. In Gamepad press the select button to toggle a row, and left or right to adjust
its strength. Event strengths apply in addition to overall strength. Switching presets keeps the saved custom
selection. **Vibration defaults** resets only vibration settings, including the master switch and the preset.

The health and mana thresholds are percentages from 5 to 90. Health applies to you and, if enabled, to group members
with known health. A warning fires once on crossing the threshold and rearms five percentage points above it.
Joining a group or entering a zone below the threshold does not count. Crowd control includes stuns and detrimental
mesmerize, charm, fear, root and silence effects. Artifact loot uses the item's explicit artifact flag. The client
does not infer drop rates. Repeated alerts have cooldowns. An urgent warning can replace a less important pattern.

In `hailstone.ini`, `gamepad.rumble_<event>` saves each Custom switch. `gamepad.rumble_<event>_intensity` is
its strength from 0 to 100, initially 100. Event names are `health`, `low_mana`, `interrupt`, `fizzle`,
`crowd_control`, `attacked`, `group_health`, `group_invite`, `raid_invite`, `tell`, `resurrection`, `level`,
`achievement`, `rare_loot` (artifacts) and `fishing`. Scripts can read `hs.UI.gamepad.Setting("rumble_supported")`
(1 or 0) and reset vibration with `hs.UI.gamepad.SetSetting("rumble_reset", 1)`.

Only the focused game window sends pulses. Leaving play, changing characters, losing focus or replacing the pad
cancels the pattern. The most recently connected input pad receives vibration, including when docking a handheld.

- For DualShock 4 or DualSense, try USB first. Bluetooth requires SDL enhanced reports. Use direct SDL input to
  keep Sony labels when available. Steam Input may present an Xbox controller instead.
- On Steam Deck LCD or OLED, use a gamepad layout in Steam Input or the native SDL gamepad.
- On Windows, Xbox controllers and the ROG Ally family use the same two-channel rumble. On Ally check Gamepad
  Mode, the embedded controller and vibration levels in Armoury Crate SE.

SDL reports the active pad's capabilities. These alerts use ordinary rumble. No adaptive triggers, audio-driven
DualSense effects or separate Steam output are used.

### The client's pre-game screens

Outside the world, the client's ImGui screens (shown with a pack that does not draw its own) take pad navigation
in game mode too; Back still gives cursor mode.

- The screens show the pad's buttons at the bottom (`ui::set_screen_gamepad`).
- The cursor starts on the first empty login field or the picked server or character; the picked row follows it.
- A on a row plays that server or enters the world with that character.
- Start does the screen's main action (Login, Play, Enter World, Create). B goes back (not on the login screen).
- A text field activated with the pad (A, or Y) opens an on-screen keyboard: A types the key under the cursor, X
  deletes, Y types a space, LB is shift, Start or Done accepts, and B cancels.
- On the login screen, Start with a field still empty opens the keyboard on it.

### The gamepad pack's pre-game screens

The Gamepad UI draws its own pre-game screens (`ui/gamepad/login.lua`, `serverselect.lua`, `charselect.lua`,
`charcreate.lua` over `hs.LoginScreen` and the rest, docs/dev-ui.md).

- **Login** starts on Continue as's character tiles: A plays one (asking for a password not saved). LB / RB change
  the server. With characters, the username and password are a page away (Log in with another account). Y opens More
  options (the box set's page, game files, add-ons, About Hailstone with What's new, music, Quit). Start logs in (or
  opens the keys on the first empty field); on the Box set page it plays the set. B goes back from a page.
  A first start opens on Setup's three steps (game files, server, account). An error that has a fix (no server
  answered, a refused password) shows its button under the status.
- **Box set** (More options): the Set field picks a set from a list, which also makes a new set (named on the keys),
  renames, copies, exports or deletes (asked first) the picked one, and imports one. Export and import go through the
  clipboard as Modern's do (the set's text, no passwords); an import of something else says so under the set. *Import from MQ autologin...* takes
  the Box set page's place while it is open: the file, its master password, the worlds and groups five a page, Import
  (Start). Its
  accounts show four a page with Previous and Next (a toggle turns each on or off, its note the tag and Minimized;
  its Plays field picks what it plays, then Tag (on the keys), Start minimized, Start as a box, Move up, Move to the top, Move down
  and Take out of the set). A row of four: Add an account (the saved accounts not in the set, all at once first), New
  account, Several at once and Copy settings. Start spacing (Wait until ready or a delay), Background (the frame rate
  of a window without the focus), "Start again after a crash", "This window plays too", and, while accounts in the
  set have no saved password, one field that saves one password (typed on the keys) for all of them in the system
  keyring (Modern's Save for N). Play. While a set plays, its windows' states show on the Launch page and in the
  System page's Box Set row in the world.
  - **Several at once** (Modern's selection): Pick picks every entry, none or those with a tag; each entry is also a
    toggle (five a page). The picked ones get Play, Leave out, Minimized, Not minimized, Tag (on the keys) or Take out
    (asked first). The pick stays for Copy settings.
  - **Copy settings** (Modern's tab): From picks the character whose settings are copied; To is every other
    character, those with a tag, or those picked on Several at once; seven toggles pick the parts (Window and frame
    rate is on and greyed while Client settings and keys is on). Those playing now or with no character are left out
    (counted). Copy (or Start) asks first; Undo the last copy shows once a copy left a backup. B goes back.
- **Server select** starts on Last Played when available. A or Start plays the focused world, Y marks it a favourite
  (or unmarks it), and B goes back.
- **Character select**: the focused character is the one the scene shows. A or Start enters the world, X creates,
  Y asks before deleting and B goes back. Delete and Return Home start on Cancel. If the selection or roster
  changes, the question closes and the player must confirm again.
- **Character creation**:
  - the rows are stepped in place (gender, race, class, deity, start city: D-pad left / right, or A);
  - A on the name opens the keys, and X asks the server for a random name;
  - A on Stats opens a row per stat: left / right returns or spends a point, X spends all it can, LB resets;
  - Y opens Appearance;
  - Start creates once every point is spent and the name has 4 to 15 letters. B cancels.
  - the box under the rows describes the focused race, class, deity, city or stat.

Testing: `test.login = server | more | notes | addons | keys | servers` in `ui/settings/gamepad.txt` opens that page once.

## 5. Lua API (`hs.gamepad`)

The contract between the C++ side and `ui/gamepad`. Button names are `a b x y lb rb lt rt back start guide
ls rs up down left right touchpad`. Axis names are `lx ly rx ry lt rt` (-1..1 after the dead zone, triggers 0..1).

| Call | Returns |
|---|---|
| `hs.gamepad.connected()` | bool, plus the pad's name |
| `hs.gamepad.type()` | `"xbox"`, `"playstation"`, `"nintendo"` or `"generic"` |
| `hs.gamepad.down(b)` / `pressed(b)` / `released(b)` | bool: held / went down this frame / went up this frame |
| `hs.gamepad.pressed("menu")` / `pressed("chat")` | the resolved Main menu or Chat keyboard action fired in game mode this frame, after bindings and chords |
| `hs.gamepad.axis(a)` | number |
| `hs.gamepad.mode()` / `set_mode(m)` | `"game"`, `"menu"` or `"cursor"` |
| `hs.gamepad.cross_set()` | 0 none, 1 LT, 2 RT, 3 LT+RT: the set being held |
| `hs.gamepad.cross_slot(set, slot)` | bar, button (1-based) of a cross hotbar slot (set 1..3, slot 1..8); nil out of range |
| `hs.gamepad.set_cross_slot(set, slot, bar, button)` | bool: the slot set and saved (`gamepad.cross.*`) |
| `hs.gamepad.glyph(b)` | the label for the connected pad: `"A"`/`"Cross"`/`"B"` ..., `"LB"`/`"L1"`/`"L"` ... |
| `hs.gamepad.binding(input)` / `set_binding(input, action)` | the action string for an input such as `"x"` or `"lt+a"` (note 1) |
| `hs.gamepad.setting(name)` / `set_setting(name, value)` | the `gamepad.*` numbers above, by name (note 2) |
| `hs.gamepad.rumble(low, high, ms)` | bool (note 3) |
| `hs.gamepad.request_focus(window)` | puts the pad in menu mode with ImGui's focus on that Lua window (note 4) |
| `hs.gamepad.drop_cursor()` | True for a prompt or a sent request (note 5) |
| `hs.UI.gamepad.RequestDropCursor()` | UI API 1.27. Returns `empty`, `refused`, `confirm` or `sent` (note 5) |
| `hs.gamepad.takes_b()` | a UI window will close itself on B this frame (game mode) (note 6) |

Notes:

1. `binding` gives `""` for a chord with no binding of its own (its cross slot applies), and nil for an unknown
   input. `set_binding` returns bool; `""` or nil puts the default back.
2. With or without the `gamepad.` prefix; booleans 0 / 1. `set_setting` also takes true / false, clamps, saves and
   returns bool (false for NaN or infinity). Both give nil for an unknown name. A NaN or infinite value in
   `hailstone.ini` loads as the default.
3. Strengths are clamped to 0..1 and duration to 5000 ms. Nonpositive duration or zero strengths stop the
   motors. A pulse returns false without a supported, enabled pad, with vibration off or muted, without focus,
   for a nonfinite strength or if the driver refuses it.
4. Named by its `ui.Begin` title; focus moves from the next frame once the window exists. As with `set_mode`, a
   plugin needs `commands` (docs/plugins.md "What plugin windows may call"), else its window does not take the focus.
5. As for a world click, an empty cursor or a refused drop (such as a Keep item) returns false from
   `DropCursor`. A confirmation can still be cancelled. A sent request awaits the server. An outer
   permission check can return nil before either call runs.
6. The client's B then leaves the target alone, as Escape closes only the top window.

Glyphs:

- Xbox: `A B X Y LB RB LT RT View Menu Guide LS RS`;
- PlayStation: `Cross Circle Square Triangle L1 R1 L2 R2 Share Options PS L3 R3`;
- Nintendo: `B A Y X L R ZL ZR - + Home LS RS` (its bottom face button is B);
- others: `Back` / `Start`;
- the D-pad is `Up Down Left Right`.

The pad's X is kept from ImGui's navigation (ImGuiLayer::new_frame), whose window switcher it would open; windows
read X from `hs.gamepad`. Y is ImGui's "input" key, which presses the focused button as A does; the pack's buttons
ignore a press made with Y down (`pad.yActivated`).

Navigation calls the gamepad windows use: `ui.IsItemFocused()`,
`ui.SetWindowFocus(name)`, `ui.IsWindowAppearing()`, `ui.GetIO().nav_active` and `ui.GetIO().nav_visible`.

## 6. The gamepad UI pack (`ui/gamepad`)

The **More** menu scrolls to reveal the focused row. Use the D-pad and A to reach a plugin entry even
when the menu is taller than the display. Activation uses its current registration token, so a removed
entry cannot hand the press to another plugin.

`ui.ini`: `name=Gamepad`, `input=gamepad,mouse`, `game_art=icons` (only the item, spell and gem icon sheets). It is
built for 10-foot viewing: a base font of at least 20 px at 1080p, targets of at least 48 px, every action reachable
from the pad.

Windows the pack lacks fall back to the C++ windows (`lua::replaces`), used in cursor mode.

### HUD

Always on, with no focus:

- player HP, mana and endurance, pulsing red while auto attack is on, and a bard's song while it pulses
  (`hs.UI.character.PulsingSong`). No mouse input, except in a group its name row: a click targets the player, a
  right click opens the group role menu;
- the target with its con colour and distance (`hs.UI.session.TargetDistance`, the distance the client's range
  checks use). When you are off assist, the strip above it names the [main assist target](mechanics.md#assist-shortcuts).
  Any raid MA target counts as a match. Without one, the HUD checks the group MA.
- the group, the pet, the casting bar, short buff rows, the zone and the compass, with the compass marks
  (expedition, adventure, the `/find` path's end and the task NPC, `hs.UI.compass.Markers`) as small triangles;
- the extended target slots that hold a spawn, with their role, aggro and health and, while the slot menu shows them,
  their mana and endurance bars (the main menu's Targets uses them with the pad).

### Minimap and map

**Minimap** (top right, a client extension): the zone map in a circle around the player (`hs.DrawMinimap`), north
up or turning with the player (right click), zone name above, clock below, + / - zoom (or the wheel). A click opens
the map.

**Map** (stands in for MapViewWnd): the zone fitted to a large window (`hs.DrawZoneMap`), north up, with labels,
group, the /find path and the player. It follows the player until panned (stick or drag). LB / RB zoom, Y recentres,
X toggles labels, RT toggles Auto Z (`hs.MapAutoZ`). With Auto Z on, use the D-pad and A to check **Hide outside
Auto Z range** beside Map Pack. This hides other floors on both maps. Uncheck it to fade them again.
Use the D-pad and A to turn on **Breadcrumb trail** in the toolbar. Blue dots on the map and minimap show
where you walked over the last 30 seconds. This starts off for each character.
Use the D-pad to focus **Map Pack**, A to open it or select a
pack, and B to dismiss the dropdown.
Reopening the map keeps its zoom and centre until zoning or logging out. A row under the map (D-pad down) has Mark
the centre and Markers (your own markers, per zone, as Modern's: centre on one, a find path to it, rename, remove),
Exits (your zone's exits on the map, `hs.ZoneExits`), Route (find a zone by name on the keys and follow the fewest
zone changes to it: a banner names the next zone), Walk (through the next zone line, `hs.ZoneExitWalk`) and World.

**Edit** opens the map toolbar on your own zone when editing is available. Choose **Layer** to edit or show
layers 0–3. Pan with a stick, zoom with LB / RB and press A on the map to select a saved label under the cross.
X switches between picking labels and marking lines. Mark two lines to join them or pick an empty spot to clear
the selection. **Labels** adds a label at your feet, edits its text, colour and size, moves it to you or removes
it. **Lines** starts a line, adds points where you stand, ends it, toggles Auto Map, removes marked lines or joins
two. **Colours** changes new or marked lines, your dot, the group and the Find path. **Clear** asks before
clearing a layer or the whole map. **Save map** writes the layers to your server's maps folder. B or **Done**
leaves editing. Switching map packs or zoning dismisses the tools.

**World** is Modern's World view (`ui/gamepad/lib/atlas.lua`, docs/navigation.md "Zone atlas"): the atlas pages,
opening on your zone's page. A cross in the middle picks the region or zone under it (or the nearest within a short
reach), named at the bottom; the page's title is at the top. A stick pans, LB / RB zoom, Y goes to your zone's page
and X up a page. A on a region opens its page; A on a zone lists Its map and Follow the route here (with how many
zones away it is), or Stop following the route. Zones the server does not have are dimmed and cannot be picked. B
goes back to the zone's map. The row under it: Zone map, Find a zone (its name on the keys, then the atlas turned to
it), Up, Your zone and Stop route. Its map shows that zone in the map (`hs.ShowZoneMap`) with a banner, without your
markers, exits or find path. Y goes back to your own. The minimap stays on your zone while you browse.
Reopening the map restores the browsed zone until you zone or log out. The view is kept in `map.view` (`ui/settings/gamepad.txt`).
Modern's zone finder list beside the atlas is Find a zone's list here.

The zone map and minimap share layer and height settings and lighten dark line colours.
Neither shows other players or NPCs, as the game's map does not.

### Cross hotbar

Bottom centre: each set as two diamonds (D-pad, face buttons) in the pad's glyphs, the held set enlarged and the
others dimmed. Each slot shows its icon, cooldown and usability. A spell gem whose known recipient is nearer than its
minimum or farther than its maximum range is tinted red (`outOfRange` with `hs.UI.hotbars.CheckRange`, Modern's
"Tint button" cue), on the extra hot bars too; Options > Hot Bars > Out-of-range cue turns it off
(`hotbar.rangeCue` in `ui/settings/gamepad.txt`).

### Click casting

Open **All Windows → Character → Click Casting**, use **Options → Controls** or type `/clickcast`.
Use **A** to edit a binding and **LB** or **RB** to change the spell. The shortcuts work with the mouse
on group and raid members. The controller's own targeting and menu buttons keep their usual actions.
See [Click casting](mechanics.md#click-casting) for the shortcut and conflict rules.

### Group roles

group.lua, lib/role_icons.lua. The Group window (main menu, Group) lists the player, then the members, with icons
for the roles the server confirmed.

- Y on a row opens the member's role menu (Main Tank, Main Assist, Puller), as a right click on a name does
  (docs/dev-ui.md). A toggles a role, B closes; rows are greyed for all but the leader.
- The HUD's group rows and player name open it with a right click too.
- Turn on **Offscreen group indicators** under **Options > Interface** to pin group members. In **Group**,
  press Y on another member, choose **Show offscreen arrow** and press A. Repeat to unpin. You can do this
  without being the leader. The HUD shows the pin beside the name and an arrow when the member is out of
  view. **Show all members** hides pins and shows everyone eligible. Switch it off to return to your pins.
- In **Options > Interface**, move left or right on **Customize indicators** to choose Arrows, Labels,
  Opacity and fade, or Colours. Under Arrows, drag **Indicator scale** or use left and right to resize
  arrows and labels in 5% steps. Press A on a colour to open the picker. See
  [Offscreen group indicators](dev-ui.md#offscreen-group-indicators) for the per-character settings.

### Main menu

The Main menu binding opens `mainmenu.lua` (by default on releasing Start). B closes the menu. Start can also
close it while assigned to Main menu. Back + Start opens the keyboard only while bound to Chat keyboard.
Each tile opens the gamepad window, or the C++ window in cursor mode where
there is none:

- Inventory, Find Items (the Advanced Inventory), Spells, Buffs, Abilities, AA, Skills, Map, Group, Targets, Pet,
  Potion Belt, Raid, Guild, Friends, Recent Teammates, Who, Bazaar, Quests, Mail, Chat, Options;
- All Windows: every window of the EQ menu;
- More (`system.lua`), the game's other windows: help, a bug report, the storyline, the NPC journal, adventures,
  expeditions, PvP, the zone guide, alerts, trophies, the display and the user interface, the notes, the Lua
  scripts, the web browser, and Tracking for a character with the skill (`hs.UseSkill(53)`);
- Hot Bars and Camp.

### Gamepad windows

**Inventory and equipment**: a slot grid. A picks up and moves an item, Y shows its details.

- Focus **Change Appearance** below the character sheet and press A to open the appearance editor.
- Holding an item, X puts it away and RB drops it. LB always asks before destroying it, even with Fast Item Destroy
  on, since LB turns pages elsewhere. Closing Inventory cancels the question. A replacement item needs a fresh answer.
- With nothing held, LB puts the focused item on a hot button through the slot picker, as a link that follows it.
- Alternate currencies under the coins: A claims one onto the cursor; A holding its item, or X on a currency, reclaims
  every item of it you carry (worn, packs and bags, cursor). All are listed while something is held.
- Item marks (Hailstone, `lib/itemmarks.lua`, as the modern pack's): every slot shows a Keep shield or a Sell tint, and RT
  steps the focused item's mark: Keep, then Sell (for an item a merchant buys), then none. Both marks are the
  client's (`kept_items.txt` and `sell_items.txt`, per character), so Modern and the gamepad pack see the same ones.
  The Sell marks this pack kept before in its own settings (`items.<name>.junk` in the character's `ui-gamepad.txt`)
  are folded into the client's the first time it reads them, and the key is emptied.
- **Stack** and **Sort** under the open bag run on all your bags (`hs.SortItems("inventory")`).
- **Stats** shows every number the game gives in place of the slots: each attribute and resist as total, base, heroic and
  cap, the item bonuses with their caps, regeneration, the pools with and without buffs (`hs.CharacterStats`). B goes
  back to the slots. **Advanced** opens the Advanced Inventory.

**Advanced Inventory** (`inventorymanager.lua`, Hailstone's `InventoryManagerWnd`; `/finditem`, `/advi`, the main menu's
Find Items tile, the inventory's Advanced button): everything worn, carried, banked and in the shared bank in one list.

- Filters along the top: Search (the on-screen keyboard), Place, Kind, Mark and Sort step on A; Stat and Flags open a
  list with each choice's count; Order reverses the sort; Clear resets them. LB / RB step the Place.
- In the list: A selects a row, X opens its actions (Keep, Sell, pick up, use or open, open its bag, show only that
  name), Y its details, RT its mark. Banked items move only while the bank is open.
- The right column: with a selection, Sell, Tribute, Withdraw and Destroy (each asked first, and only if the same items
  are still there: `hs.BulkItems`); else Sell marked at an open merchant, Stack and Sort of your bags, Select all shown
  and Keep all shown. LB and RB page through the confirmation's list of affected items followed by skipped rows.
  While a job runs, its progress and Stop.
- `/finditem <text>` opens it searching for that, its filters cleared.

**Spell gems and the spell book**: A on a spell takes it (sitting or mounted), then A on a gem memorizes it there.
X on a gem forgets its spell; X on a spell picks it up to move in the book (the stock right click,
`hs.UI.spells.BookSwap`), X on another slot (an empty one too) swaps the two, and X on the same one puts it back.
R3 on a spell (on the pages and in Find) deletes it after a question (Cancel is focused).
Y on a spell or a gem opens its Spell Info (`hs.UI.spells.Show`). A on a memorized gem casts it. LB on a memorized
gem puts it on a hot button or a cross hotbar slot through the slot picker (the gem's hotbutton, as dragging it onto a
bar does: it casts whatever spell the gem holds then); elsewhere LB / RB turn the pages. RT opens the spell sets
(RT again goes back); A loads one and X edits it. LT opens Find (LT again goes back).

The HUD and the book mark gems with a green check when you have the [listed reagents](mechanics.md#reagents-on-gems)
and a red cross when you're short. Hover over a gem to see the carried and required quantities.

- Find lists the whole book. Filters along the top: Search (the on-screen keys; a name or category), Category (a list
  of the categories and subcategories with their counts), Level (all, up to your level, above it), Kind (beneficial
  or detrimental), Gems (memorized or not), Sort (level, name, category, mana, cast time, book order), Order and
  Clear. The focused spell's details are at the right: its level, skill, category, mana, cast and recast time, range
  and the game's spell display text (`hs.UI.spells.Details`; the right stick scrolls it).
- In Find, A memorizes the spell into a gem picked from a list (an empty one, unless Drop Replaces a Memorized Spell is on;
  `hs.UI.spells.BookMemorize`), X moves it in the book as on the pages, Y opens its Spell Info. B steps back.

- The editor fills a set's twelve slots from the whole book, LB / RB its pages, without memorizing anything.
- A on a spell then A on a slot, or A on an empty slot then the spell. X empties a slot, Y saves.
- Testing: `test.book.view=sets|find|edit<n>|editnew`.

**Options > Interface > Chat text-to-speech** reads selected incoming messages aloud. Automatic reading starts
off. Open **Speech settings** to choose a local voice, test playback, pick a preset or edit channels. Use the
on-screen keyboard for player names, channel names, phrases and saved preset names. These settings are shared
with Modern (docs/dev-ui.md "Chat text-to-speech").

**Pet** opens the command window. Under **Options > Interface > Pet layout**, choose **Stock** (the default,
with the original 14 buttons), **Commands** (Attack and Back off above movement and mode buttons), **Compact**
(a smaller panel with less-used commands under More) or **Pack view** (adds two targetable companion rows
when the server supplies them). The HUD still shows the folded pet bar.

In the three dashboard layouts, A on a health bar targets that pet. A on a command issues it and an **ON**
mark shows an active mode. **More** includes **Leave**, which asks before dismissing the pet. X puts a
command on a hot bar. If it has no assigned slot yet, X opens the saved button grid first. Y opens that grid
directly, then Y on a slot chooses its command. Switching layouts preserves those assignments.
RB opens Pet buffs. B goes back or folds the window.

**Buffs** (`buffs.lua`, the main menu's Buffs tile): the HUD's buff icons take no focus, so this window lists the
effects with their names, time left, cure counters and hits left. LB / RB turn the pages:

- Buffs and Songs (BuffWindow, ShortDurationBuffWindow): A opens Spell Info, X removes the buff (the stock button's
  click-off), Y adds it to the Blocked Buffs list (that window's own field and Add).
- Pet: the same, with the Blocked Pet Spells list; X removes only the buffs the server lets you remove. The Pet
  window's RB opens this page, and B comes back to the Pet window.
- Target: names and time left; A opens Spell Info.
- Auras: it stands in for AuraWindow, so the EQ menu's Auras and its key open this page. X removes an aura (the
  list's right click); B closes the stock window too.

The focused buff's details are on the right, with the same actions as buttons, and its effect slot lines while the
Buff Slot Details option is on (docs/dev-ui.md).

**Loot**: A loots the item, X takes it, Y its details, LB Loot All, RB Link All (every item's link in the chat input).

**Item details**: X links the item in the chat input, as a click on its icon does; B closes. Under the stats, Modified
values switches the grid between the item's own values and those that apply to you (the stock IDW_ModButton), and an
appearance socket shows Buy Now when the game offers one.

**Merchant**: Buy, Sell and (at a parcel merchant) Parcels pages (LB / RB). On Buy, X switches Usable only
(the game's), and a bar over the goods searches them by name (on the keys), sorts them (name, price, level, how many)
and switches Affordable only. The search, sort and Affordable only are the pack's own, as in the modern pack: the game
is not asked, and A still buys the game's row. Money parcels show Submitted until you leave the page. Check chat for the result. On Sell, X sells every carried item marked Sell, one sale after another
(X again stops), and RT steps the focused item's mark.

**Bank**: the bank, your bags and the coin (LB / RB between them). Search (the on-screen keyboard) dims the bank's items
that do not match and rings the ones that do and the bags holding them (`hs.FindItems("bank")`); Stack and Sort run on
the bank's bags; Auto-Inventory puts the held item in your bags. Slots show their marks and RT steps the focused item's.

**Potion Belt** (`potionbelt.lua`, the main menu's Potion Belt tile): the HUD's belt takes no focus, so this window
shows its five slots over your bags. A on a slot uses its item, or puts the held item there (the game then puts the
held item away); Y holds the right button on it (the game's hold); LB puts its item on a hot button or a cross
hotbar slot through the slot picker, as an item hot button for the first one you carry (the inventory's LB). The
stock belt's own hot button (the left button held on a slot) is not built in either pack. A in the bags picks an item
up, X puts it away.

**The chat log** (chat.lua): the chat windows' lines, with a quick-chat list and an on-screen keyboard.

- LB / RB step through every tab of every chat window. The chosen tab becomes active. Tabs above the log use each
  window's tab label size. Unread messages flash a dot in the tab's highlight colour when highlighting is on.
- The log and HUD ticker use the displayed tab's font face and size. The pack scales chat fonts for viewing at a
  distance. Style 3 keeps the usual 21 px log and 19 px ticker at 1080p, with tab labels at 18 px for setting 13.
- On the log, the D-pad scrolls three lines and LT / RT a page; the Page Up / Down keys page it too.
- A on the log lists the links on screen, newest first: an item or achievement opens its display, a group opens or
  closes, and a player's name offers Send a tell (their tell window with Use Tell Windows on), Target and Invite to
  group.
- X lists where plain text goes: the tab's Channel menu (Say, Group, Raid, Guild, OOC, Auction and the chat channels
  joined; picking one sets the tab's outgoing channel, as the menu does), Shout (for the pad only: `/shout` goes
  before the text), and Reply to the last tell.
- **Search chat** above the phrases or keyboard searches the retained messages in every tab and window, newest first.
  Type on the on-screen keys and choose Done. A physical keyboard can also edit the search field.
  A on a result opens its tab and highlights the message in context, expanding grouped notices if needed.
  LB and RB step to newer and older matches. Y edits the search. X or **Back to live** returns to the newest lines.
  B cancels the keyboard or leaves search. Searching preserves any unsent text and returns to its tab when you leave.
  If that tab closed, choose a channel before sending the draft.
- Reply puts `/tell <the last player who told you> ` in the input; again steps back through the players, as Tab does
  on a `/tell` line. Older and Newer under the keys recall the lines sent before.
- Tell (beside Reply, and the last row of X's list) lists the players who told you last (`Reply: <name>`, newest
  first, at most 50), your friends and the raid's members (both of the Raid window's lists, at most 72), as the chat
  window's menu has Reply to..., Tell a friend... and Tell a raidmember...; A puts `/tell <name> ` in the input
  (`;tell` for a name from another server, as the menu does). The players to reply to come from
  `hs.UI.chat.ReplyNames`, which leaves Reply's place in them where it was.
- Settings opens Chat Settings for the tab shown.
- Keys: digits, letters, `' , . ?` and a row of `/ # @ % : - ! ( ) +`. Shift gives capitals and
  `! @ # $ % ^ & * ( )` over the digits. The windows' smaller keyboards (lib/keyboard.lua) match.

**Chat Settings** (chatsettings.lua): stands in for the Chat Window Manager, so `/chatmanager` opens it, and for the
chat window's menu, which the pad cannot open. LB / RB change the page; left / right change a row, A presses it.

- Tab: the first row picks the tab edited. Its name (on the keys), outgoing channel, language, Always Chat Here,
  timestamps, font size and face, highlight, the formatting switches (level, class, class colours, mentions, channel
  tags), its position, moving it to another window, detaching it, a new tab beside it, clearing and closing it.
- Filters: a category row, then each kind of message with where it goes now; A sends it to the tab, or back to the
  main tab.
- **Windows** lets you set the message font size and face, timestamps and new-message highlighting across all
  current tabs in one window. **Mixed** means the tabs differ. Changing a row leaves the other settings alone.
  Use **Tab** to override a single tab. The font size shows the base pixel size, bold weight when used, and
  the style number for `/chatfontsize`. Styles 8 through 10 reset to style 3 at login outside Main Chat.
  **Tab label size** changes the strip above the log separately.
- The same page lets you rename or close windows and add a tab or window. Combine into (left / right
  picks the window, A moves every tab there: Modern's Combine into window...) and Combine every window into this one
  (asked first: the chat menu's Combine Chat Windows). The Tab page's Detach splits a tab back out. The layout is the
  client's chat manager's, shared with Modern.
- Chat-wide includes **Show search button**, on by default. Turn it off to hide **Search chat** above the
  phrases and keyboard. The setting also controls the magnifying glass in Modern for this character.
  This page also controls tell windows, melee and spell hit reports and text filters (`/filter name`).
  Turn text filters on or off, remove one or add one on the keys.
- Bubbles: the overhead chat bubbles, Modern's Chat bubbles settings as rows. A colour is set by its red, green and
  blue (16 a step).

Testing: `test.chatsettings.page = <page>` in `ui/settings/gamepad.txt` opens it on that page.

**Confirmation dialogs**: A / B; the focus starts on No.

**Extended Target** (xtarget.lua, the main menu's Targets): the HUD's panel takes no focus, so this window lists
every extended target slot the game shows, empty ones too ("(empty)", or the name the slot keeps), with the slot's
number, its name in its con colour, its role when it is not an auto hater, its aggro, health, and mana and endurance
bars while the slot menu shows them (as Modern's rows). A targets the slot's spawn; X (or a right click) opens the
game's menu for that slot (slot type, Current Target, auto-add haters, the mana and endurance bars, target sets),
drawn by menus.lua, so an empty slot can be given a type; Y shows or hides the HUD's panel. Options > Buttons can
bind a pad button to Cycle extended targets (CYCLE_XTARGET) or Target extended target 1 to 5 (TARGET_XTARGET_n).

**Options > Gamepad**: the bindings, dead zone, camera speed and inversion.

**Options > Hot Bars**: the first row picks the bar (1 to 10); then its paging rules (starting page, and the page
while Shift, Ctrl or Alt is held, in combat or with a pet, Off or 1 to 10; tried in that order), each saved to the
character's UI.ini at once (`hs.UI.hotbars.SetPaging`, the rules Modern's Hotbar Manager saves on Apply), a line
when a rule holds now, the out-of-range cue, and the keys bound to the bar's twelve buttons, read only
(`hs.UI.hotbars.Bindings("read")`; Options > Controls or Modern's manager change them).

**Options > Chat Filters and Chat Colors**: what the chat shows of each kind of message (left / right picks the next
setting) and the chat's user colours (A opens the colour picker on one; the last row restores the defaults).
Modern presents these under **Options > Chat & Social**.

**Options > Game, Display, Interface, Audio and Advanced** also carry the rest of Modern's Options rows, as pad rows
(left / right steps, A changes or presses): on Game, the original's General page's other switches (trading, raid
invites, consent, general channels, kick requests, fast drop, the tradeskill Ctrl right click, the fast purchases,
the mercenary and Offline Mode questions, target click help, Hailstone's server buff stacking, click through self,
pets and mercs) and its Mail page; on Display, the resolution (left / right steps it, A opens Video Modes), the frame
rate caps, the field of view (A puts back the original's), the font, the graphics rows (shadow clip plane,
sharpening, distance blur, horizon hills, zone edge fog, volumetric clouds, bloom, view distance, far clip plane, tone
map, exposure, colour grade), the particle densities (with a "Particle set to edit" row for the Solo, Group and Raid
sets, graphics.md "Particles: particle sets"), brightness, contrast and gamma with Reset picture, and Texture
Studio (A starts it where installed); on Interface, the target ring's colour per con (A opens the colour picker) and
its default colours; on Audio, reverb and its amount; on Advanced, the asset folder (read only) and the switch that
shows the folder picker on the login screen. Interface also has the window fade rows (see "Window transparency and
fades" below).

**Options > Controls**: the mouse's settings (invert Y, wheel zoom, mouse look, look spring, turn zoom, right-handed,
sensitivity), then the key bindings (the window's `OKP_*` children, as in Modern): the Show filter, Default
Keys (the game's question first), and a row per command with its key and alternate key (red: bound to another
command too). A on a command waits for the keyboard's next key for it, X for its alternate (Escape clears it);
closing the window stops the wait. Only the rows in view are read.

**Options > Addons**: each editable row shows its add-on and its section. Settings registered without a section
appear under **General**. Use A or left/right to change the selected row.

**Login > Account > Saved accounts**: the last entry, Forget an account, lists the saved accounts; the one picked is
forgotten after a question (`LoginDo("forget")`: its saved password leaves the keyring, and it leaves every box set).

### Raid

raid.lua. Right-click a member, press Y on the row, or use Member actions for the shared member menu (Main Assist,
Mark NPC delegation, Find PC, leadership and looter actions); A chooses, B closes. X searches the members by name on
the on-screen keys (any part of the name, any case); Done on an empty search shows them all again. Group picker, tell and note
controls sit beside the roster, raid-wide controls (Invite Expedition, Invite Task among them) above.
Submitting a note looks up the named member again. If they left, the note changed or you lost leadership,
the edit is discarded.

### Abilities, skills and AAs

abilities.lua, abilitybook.lua, skills.lua, aa.lua.

- **Active discipline**: above the list, remaining seconds and a draining bar. Its icon or LB ends it; the icon is
  out of pad navigation, so A never ends it.
- **Cooldowns**: a faded red reuse fill and countdown, on every entry sharing the timer.
- **The Actions window's four pages** (LB / RB). Y chooses an ability button's skill.
- **The combat abilities** (disciplines): icon, level, reuse time left and the spell's description. RT here and in
  the Actions window opens the Ability Book.
- **The Ability Book** (`AbilityBookWnd`: RT in Actions or Combat Abilities, the EQ menu's Ability Book,
  `/abilitybook`): the activated AAs, combat abilities and activated skills in one list (`hs.UI.abilities.Book`).
  LB / RB turn its two pages.
  - Abilities: filters along the top (Search on the on-screen keys, by name or description; Kind; Ready;
    Favorites; On autoskill; Class with more than one; Sort; Order; Clear), and the focused ability's costs, reuse,
    timer group (with what shares it) and description at the right. A uses it, X assigns it to a slot, Y makes it a
    favourite or not, RT puts it on the autoskill list or takes it off.
  - Autoskill: the switch (A on it), then the list in order with each entry's conditions. X moves an entry earlier,
    Y later, RT takes it off; A sets its conditions on a page of rows (when to use it, only when its buff has worn
    off, endurance, mana, your and the target's health; left / right change one, saved at once). B steps back.
  - Testing: `test.abilitybook.page=autoskill` opens it on that page.
- **The skills**: value / cap, the usable ones used with A, and their reuse time. Search (on the on-screen keys)
  narrows the list to the names holding what is typed.
- **The AA window**: one list of every tab's abilities (the window's `ModernList`, as Modern reads it) with the rank,
  cost, category and era. Filters along the top: Search (the on-screen keys), Tab (LB / RB step it too), Category (a
  list with each one's count), Show (owned, not owned, not maxed), the game's "Can purchase", Sort and Clear, then the
  AA experience percentage (- / +). Sort steps through the orders the modern pack's column heads give (name, category,
  tab, era, activated or passive, rank, the next rank's cost, each either way; maxed counts as the dearest), kept under
  the modern pack's key `aa.sort`; the list starts by name, A to Z, as Modern's does. The details at the right give the rank, the next rank's cost, the level and the
  abilities it needs (met or not), its reuse time and the description. A trains with the game's confirmation, RT
  turns Train all ranks on or off (Train then buys every rank it can), Y uses an owned ability with a reuse time and
  X assigns it to a slot.

**The slot picker** (slotpicker.lua): X on an entry assigns it. LB / RB step through the three cross sets and ten hot
bars; A drops the hotbutton there, as a drag does.

The main menu's **Hot Bars** opens the picker holding nothing:

- A opens the slot's hotbutton menu (as the right button held on a hot button): Assign Social (a new one opens the
  social editor), Assign Label, Assign Icon, Change Size, Clear, Activate, Memorize ...
- Y on a bar's page opens the bar menu: hotbutton sets, Clear current hotbuttons, Button Size, Show Key Map, Show
  Spinner, Open New Bar.

### Quests, mail, tradeskills, tribute

- **The quest journal**: tasks, objectives with progress, time left, shared task members, history. X twice abandons
  the focused task; Y (or the Track button) tracks the selected task or stops, for the HUD's quest tracker. A tracked
  task's row has an accent bar and "Tracked", as Modern's journal marks it: the selected row by its id, the others by
  their title's task in `hs.UI.tasks.List` (read again only on a new revision; two tasks of one title are not told
  apart, so only the selected one of them is marked). The
  Shared page's buttons beside the members (the leader's): Add Target, Add by Name (the on-screen keyboard, then
  `/taskaddplayer`), Remove Member and Make Leader (on the focused member; Make Leader asks first), Invite Raid,
  Invite Expedition and End Shared Task.
- **A task giver's offers**: A accepts, X declines.
- **The mailbox**: inbox and trash, a Search over sender and subject, read, delete, reply, mailbox switch, and
  composing with the on-screen keyboard (`lib/keyfield.lua`). Empty Trash asks about all messages in the mailbox's
  trash, including those hidden by search. Focus starts on Cancel.
- **The tradeskill window**: recipes (Sort orders them by name or trivial, the pack's own order), the search (X: the
  keys type the name or the trivial range, A on a field picks which), favourites, components carried, how many you
  can make, Combine, Combine All / Stop and a count to combine (A on Count types it); a container's slots beside the
  bags.
- **The tribute master** (benefits, modify / upgrade / downgrade / save, donations) and the tribute benefits window.

### Dialogs, readers and pickers

dialogs.lua, reading.lua, reports.lua, colors.lua, appearance.lua, title.lua, iconselection.lua. Their text goes
through `lib/stock.lua`'s `G.edit` on the on-screen keys.

- The text prompt, the name changes (character, pet, mercenary), the map label and the alarm.
- The context tip, notes, books (LB / RB turn the pages) and spell displays (the right stick scrolls them).
- The bug report, feedback, veteran reward claims and the respawn choices.
- The server's large dialog (largedialog.lua): with a voice file, Replay (X), Mute (Y) and the volume (LB / RB).
- The colour picker and armour dye: the D-pad picks a channel and changes it.
- Set appearance: the D-pad steps the features.
- The item preview: the right stick turns it, LB / RB zoom.
- Titles: LB / RB titles or suffixes, X uses, Y removes. Search beside the list (on the on-screen keys) narrows
  both lists to the names holding what is typed.
- The hot button icon picker: the D-pad moves through the icons, LB / RB pages, LT the type, RT the page size, X
  types the number.

Testing: `test.show = Screen[@seconds],...` in `ui/settings/gamepad.txt` shows those stock windows after zoning in
(`spell:<id>` a spell display; `read:<slot>[.<bag index>]` right-clicks that slot to read it).

### Adventures, expeditions, PvP

adventure.lua, expedition.lua.

- **An adventure recruiter's window**: text, the current adventure's time and progress, kind and risk, Request,
  Accept / Decline, Leave (asked first), View Stats.
- The adventure record and leaderboard, and the PvP record and leaderboard (X refreshes; the boards have a name
  Search and Sort).
- **The expedition**: members, Quit (asked first), the leader's Add / Remove / Make Leader / Invite Raid / Invite
  Task, the lockouts (with a Search).
- The choice of expeditions a door leads into.

### Help, story, journal, the zone guide

help.lua, journal.lua, navigation.lua, trophy.lua.

- **The help pages**, their links as a list: A follows one, LB Back, X Contents.
- The storyline and the alert history.
- **The NPC journal**: NPCs and their lines, X adds to the selection, Search, category filter and entry category
  (typed on the keys), Delete (asked first), Save.
- Find, the zone guide (a Search over the zones) and Zone Path.
- **The tribute trophies**: LB / RB Personal / Guild, X / Y upgrade / downgrade, Opted in for the guild's trophies.

### Display, layout

The **Modern and native UI scale** setting applies after restart. Gamepad windows fit their controls and text to
the display. Inventory reduces its slot sizes on narrow displays to keep the equipment, bags and focus ring clear
of the item details.

system.lua: Video Modes, Load Skin and Copy Layout, over the stock windows' children through `lib/model.lua` (a combo
box's choices as a list A picks from).

Testing: `test.show=<screen>,...` in `ui/settings/gamepad.txt` shows those stock windows once, `test.show.after`
seconds (default 6) after zoning in.

### More of the HUD

hudextras.lua, hotbars.lua. None takes the pad's focus, and B leaves them up.

- The air meter while short of air.
- The aggro meter under the target.
- The Objectives tracker under the buffs shows up to four tracked quests and achievements. Each shows its title,
  progress and first three unfinished objectives. On an achievement, use the mouse or A in cursor mode to select
  **Show all**. Finished objectives are marked **Done**. Scroll long lists with the wheel or right stick and
  select **Show fewer** to return to the unfinished preview. Quests stay in place while achievements scroll.
  Timed quests also show time left. The tracker reads `hs.UI.tasks.List` only when `hs.UI.tasks.Revision`
  changes. A task that leaves the list drops its `tasks.tracked.<task id>` setting (`lib/tracked_tasks.lua`).
- The potion belt (bottom right); the main menu's Potion Belt window puts items on it and uses them with the pad.
- The cursor's item: at the pointer, or in menu mode a "Holding ..." card.
- Hot bars 2..10 when opened, as rows above the cross hotbar, for the mouse or cursor mode; the main menu's Hot Bars
  edits them with the pad.

A click on a bar's page number makes it a column left of the minimap with its pager on top, as the game's bar laid
out taller than wide (CHotButtonWnd::OnCompleteMoveOrResize); `hotbar.vertical.<window>` in ui/settings/gamepad.txt.

### Social and other windows

These stand in for their stock windows child by child (lib/child.lua): check boxes as toggles, drop-downs as lists,
edit boxes on the on-screen keys, lists as W.list.

- Inspect, leadership and group mentoring, Looking for Guild (LB / RB pages).
- **The guild** (LB / RB: Roster, Information, Ranks, Banner): the roster's Search (name, class, rank, zone or note)
  and Sort, Invite and Dump on the page row, and the picked member's actions (promote, demote, rank, Alt flag, public
  and personal notes, guild and trophy tribute opt-outs). Information sets the guild's channel (Join) and web page
  (View) on the keys; Ranks lists each rank with its member count (A renames) and the focused rank's permissions (A
  changes one the game lets you change). Changing targets cancels a pending invitation on confirmation.
  Member actions and notes check the named selection again when you submit them.
- **The social editor**: each line shows its command's kind; Wait after picks its /pause; X / Y move the focused
  line up / down. While a line is typed, the slash commands that start with the word typed are keys under the
  keyboard (A types the rest). More has the cooldown, Copy / Paste share text, Edit as Lua and the Examples. Test
  saves and presses it (Stop while running); Hot bar uses the slot picker.
- **Hailstone's Lua social editor**: the code as lines (A types one with a row of code keys, X adds, Y deletes), or
  the text editor for a real keyboard.
- **Friends** has three pages. LB and RB cycle through Friends, Ignore and Recent Teammates.
  The first two have a Search beside the page tabs. The Lua Scripts window has one over its list.
- **Recent Teammates** opens directly from the main menu or with `/recent`. Y switches between
  past groups, individual players and guilds. A expands or folds a group or guild. On a player, A opens
  the keyboard for a private note. Choose Done to save it, or save an empty note to delete it.
  X invites one player or opens Regroup on a group heading. In Regroup, A changes who is selected
  and X sends invitations to the selected players. B cancels the note or the invitations.
- **The address book and the ignore list** (from the mail windows' Address Book): X adds a name to an open message's
  To.
- Raid options, the combat abilities list (Make Hotkey goes through the slot picker), group search and its filters,
  the fellowship, the bandolier and blocked spells (yours and your pet's).

Testing: `test.show = <ScreenID>,...` in ui/settings/gamepad.txt shows those stock windows 10 s after zoning in;
`test.luasocial = <n>` opens the Lua social editor on social n.

### Markets and services

bazaar.lua, barter.lua, pointmerchant.lua, mercenary.lua, guildbank.lua, train.lua, tracking.lua, marketplace.lua;
shared pieces in `lib/markets.lua`.

The goods lists have a bar of the pack's own over them (`M.view` / `M.viewBar`, as the modern pack's sortable,
searchable tables): Search types a filter on the keys (Done with nothing typed shows everything), Sort steps through
the orders with A (the list's own order first), and toggles such as Affordable only leave rows out. The game is not
asked; A and Y still act on the game's row. It is on the merchant's goods, the bazaar search's results, a buyer's
and the barter search's buy lines, the point merchants' goods (with Affordable only), the guild bank's two lists
and the tribute master's available benefits. Outside the markets it is on the guild roster, the mailbox, the Lua
Scripts window, the zone guide, the expedition's lockouts and the adventure and PvP leaderboards.

- **The bazaar trader**: wares as slots, the price as coin buttons, begin / end trading, add / remove, Offline Mode
  (when the game offers it), the activity text. The wares are in the satchels' order: the modern pack's trader
  window does not sort them either.
- **The bazaar search** (the main menu's **Bazaar** tile): filters as keyboard fields and pickers, Hide other
  traders; A buys, Y inspects, Find Trader shows the way to the trader; the purchase confirmation's focus starts on
  Cancel.
- **The barter buyer** (item, offer and buy-line pages), a buyer's window and the barter search. Each of the buyer's
  lists has a Sort over it, as the modern pack's sortable columns: the item search's results by name, your items and
  the offer's by name or most first, the buy lines by name, most wanted or best paid.
- **The point and adventure merchants**: buy, Y inspects a good, and a sell page with your bags.
- The mercenary merchant, manager and info.
- **The guild bank**: bank and deposits pages, with your bags to deposit from.
- **The marketplace**: categories, the shelf with its search and sort, the selected item and its purchase pages; the
  landing shows the item of the week (Show me goes to it) over the new and featured items.
- **A guildmaster's training**: X trains, Y changes the order.
- **Tracking** has con filters and options. Press A on a name or X to track it. Reopen Tracking and select **Stop tracking** to stop. Done or B closes the window and keeps tracking.

Testing: `test.show=<screen>,...` shows those stock windows ten seconds in. `test.draw=<screen>,...` draws the pack's
window for windows only an NPC opens (empty), one at a time with `test.draw.every=<seconds>`.

### The notes

playernotes.lua; /note, or the main menu's More. The right stick or LB / RB scrolls, Edit is on the keys, Add makes
a dated note as /note does.

A server plugin may bring gamepad windows of its own (its `ui/gamepad/`, documented in its own repository). Its
entries join More through `hs.PluginMenu` (docs/plugins.md "Plugin windows").

### Options page

On **Camera**, **Camera obstruction fading** lets you see through models blocking your view.
**Fade your equipment** starts off. Your character and gear still fade together by default when the camera
gets very close. Mounts stay solid. You can also enable fading for group and raid members and friendly pets
and mercenaries. Left and right adjust **Minimum opacity** in steps of five percentage points.
The character keeps the same choices in [Modern](dev-ui.md#the-options-window).

On **Display**, [Streamer Mode](graphics.md#streamer-mode-vulkan-only) opens a separate Vulkan output for
window capture. Choose whether to show your vitals and set the stream frame limit and resolution here.
720p is the default. 1080p adds detail and Native copies the game at full resolution. The **More** page
at login also has the on/off switch. The controller continues to operate the main game window.

Gamepad rows have no tooltips, so an option that is Hailstone's own rather than the original's (Modern's tooltip for
it starts "Hailstone:") shows a dim **Hailstone** tag after its label: on the Interface page, the name plate,
targeting, spell, item comparison, context menu, hot button and layout options; on the Game page, riding while
illusioned, proc cast animations, the auto-inventory and casting switches, the XTarget and facing options and fast
camp, and server buff stacking; on the Display page, Texture Studio; the target ring colours; and every row of the
Advanced page (the shared asset cache, the asset folder).

### Window transparency and fades

Options > Interface: **Window transparency**, **Fade-to transparency**, **Fade delay** and **Fade duration** are
Modern's Options > Display > Windows sliders, kept in the same place (the character's UI ini, `[Main]`
`GlobalAlpha`, `GlobalFadeToAlpha`, `GlobalFadeDelay`, `GlobalFadeDuration`), so either pack's change holds in both;
left / right steps 5 % or half a second, over Modern's ranges (10 to 100 %, 0 to 100 %, 0 to 10 s, 0.5 to 10 s).
Modern ticks Fades per window in its right-click menu; this pack's windows have none, so two switches (Hailstone's
own, the settings `fades.hud` and `fades.menus`, both off at first) pick which windows fade:

- every HUD panel (the HUD, More of the HUD, the cross hotbar, the hot bars, the chat ticker) and every menu-mode
  window is drawn at the Window transparency;
- **Fade HUD panels**: a panel eases to the Fade-to transparency once the mouse has been off it for the Fade delay,
  and back when the mouse comes over it, each over the Fade duration (Modern's rule). The cross hotbar stays in full
  view while a set is held;
- **Fade menu windows**: a window fades the same way while it has neither the pad's focus nor the mouse (the pad back
  in the game, or another window on top).

`lib/theme.lua` (`T.hudAlpha`, `T.menuAlpha`) works the alpha out and the window pushes it as ImGui's style alpha,
which every draw call takes. At the defaults (fully opaque, no fades) it costs a revision check and reads no clock; a
fade reads `ui.Clock` and says when it next changes with `ui.RedrawIn`, so a settled window stays keepable by the
cached HUD. The HUD's fades read the mouse's position, which draws those panels on every refresh while they are on.

### Colour palettes

`lib/palettes.lua`; Options > Interface > Colour palette, the setting `palette` in `ui/settings/gamepad.txt`.

The same eight palettes as Modern (docs/dev-ui.md "Colour palettes"), with this pack's tokens (window, raised,
sunken, text, dim, accent, onAccent, ink, chatBg, chatText, coins, ...). `lib/theme.lua` puts the pick into `T.C` in
place. Each keeps the WCAG checks in the file (`tests/lua_scripts_test.cpp`). The pad's glyphs keep their dark face
on every palette. Testing: `test.palette.cycle=<seconds>`.
