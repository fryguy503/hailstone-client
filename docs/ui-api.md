# Modular UI API

Every interface (Modern, Gamepad, any other pack) draws its own presentation over the same client-owned `hs.UI`
contract. The client owns game state, window models, actions and permission checks; an interface does not duplicate
game rules, packets or server-specific logic.

```lua
local API = hs.UI
assert(API.version.major == 1, "This interface requires UI API 1")

if API.session.InGame() then
  local name = API.character.Name()
  local hpFraction, hpText = API.character.Gauge(1)
  -- Draw these values using this interface's widgets.
end
```

Use dot calls. Methods are grouped by service (`session`, `character`, `inventory`, `windows`, `chat`, `spells`,
`tasks`, `achievements`, `map`, `scripts`, `plugins`, `pregame`, `gamepad`, ...). The full generated mapping is in
[UI API Reference](ui-api-reference.md).

## Compatibility

Both shipped packs share this catalog. Keep an existing module member's name, function or constant kind,
arguments, return shape and units when extending it. Put incompatible behavior under a new name, document
the migration and test the old entry with both packs. Apply the same rule to documented stock window and
control names, `ui` widgets and their numeric constants. Pack-local widget IDs and helper functions are private.
The [compatibility checks](ci.md) cover registrations and selected binding details. Keep executable tests
for units, lifetimes, indexing, errors, side effects and conditional return values.

Use `hs.UI.Supports(module, member)` to discover additions. Presence alone says nothing about the current
permission, pack presenter or game state. For example, `session.VoiceChat()` returns false and `debug.Tree()`
reserves a name with an empty table. Existing flat aliases remain available for compatibility. Use the
versioned modules for new calls. In a script, use only the services provided by its module and permissions.
For editor completion, run `python3 tools/gen_ui_api_docs.py --lua-meta /path/outside/the/pack/hs.lua` and
add that file to the editor's Lua library. It supplies names, parameters and call notes, plus types for
the new 1.27 calls. Overloaded calls can be variadic. Never load it in the client.

## Layout profiles

API 1.12 adds `hs.UI.layoutProfiles`. It is available to interface code during a character session. `List()` returns saved
names for the active pack. `Preview(name)` returns
`{name, width, height, windows, chat, rects}` or `nil, reason`.
`rects` lists `{name, x, y, w, h}` window bounds in pixels at the saved screen size. An empty list means
no window geometry is available. Previewing leaves the current layout in use. `Save(name[, overwrite])` returns `true` or
`false, reason[, code]`. If a name is taken, the code is `"exists"`. Ask the player before retrying with
`overwrite=true`.

`Apply(name[, discard_unsaved])` needs a preview of that profile first, then reads the saved file again, so a
later overwrite from another client is the one applied. If the current layout does not match
a saved profile, it returns `false, reason, "unsaved"`. An interface can offer to save the current setup or retry
with `discard_unsaved=true` after the player chooses to apply without saving. Apply and `Undo()` otherwise return
`true` or `false, reason`. `CanUndo()` reports whether the current
session has a previous layout to restore. `Generation()` increases when the new positions take effect
at the start of the next UI frame. Open pack dialogs can use that signal to refresh their placement.
Script and plugin callers cannot read or change the saved profiles.

## Chat tabs and windows

`hs.UI.chat.Windows([into])` lists visible chat windows in slot order: `slot` identifies the window, `tab` is the
selected position in `tabs`, `title` the selected tab's label, `windowTitle` the window's title. A tab's `slot` stays
with it as it moves; slots may be reused after closing. Tab arguments are the current one-based position in `tabs`.
`lastMessage` is the latest live message sequence received by any tab in that window.
`lastVisibleMessage` tracks the latest message that arrived while its tab was selected.
Both start at zero. Selecting a tab, unread flashes and formatting changes leave both values unchanged.
A per-frame caller can pass `into` to reuse the list and records.
Copy what must survive the next fill.

| Method | Behavior |
| --- | --- |
| `SplitTab(windowSlot, tab)` | Opens a separate window with the tab; returns its slot, or nil. |
| `JoinTab(windowSlot, tab, targetWindowSlot)` | Appends and selects the tab in another window. An empty source window closes. |
| `ReorderTab(windowSlot, tab, delta)` | Moves and selects the tab within its window (negative left, positive right). |
| `CombineTabs(targetWindowSlot)` | Appends tabs from other windows; returns the number moved. |
| `SetWindowTitle(windowSlot, title)` | Renames the window independently of its tab labels. |
| `SetTabFlash(windowSlot, tab, enabled)` | Whether background messages highlight the tab. |
| `SetTabFlashColor(windowSlot, tab[, rgb])` | A `0xRRGGBB` highlight; nil or omitted restores red. |
| `SetTabScrollbar(windowSlot, tab, enabled)` | Whether the tab shows an output scrollbar (`scrollbar` on the record). |

`NewTab`, `SelectTab` and `CloseTab` use the same tab order; `CloseWindow` closes a window and its tabs. The window
holding Main Chat cannot close. `SetTitle(windowSlot, title[, tab])` and `Clear(windowSlot[, tab])` act on the
selected tab when the position is omitted. Moving a tab keeps its lines, routing and preferences; temporary tell tabs
can move during the session.

Tab records expose `unread` (also with flashing off), `flash`, `flashColor` (nil for red) and `highlighted` (draw the
highlight this frame). A background message flashes the label every half second for five seconds, then leaves it
highlighted until selected. Mutations need `commands`. Feature-check with `hs.UI.Supports('chat', 'SplitTab')`.

UI API 1.38 adds chat history search. Test for `hs.UI.Supports("chat", "Search")` on older clients.

- `hs.UI.chat.Search(query[, version, into, first, limit, serial, seq, part])` returns
  `version, rows, total, position`. It searches retained messages in open tabs without marking them read.
  Matching is literal with ASCII case ignored. An empty query returns no hits. Results are newest first.
  `first` starts at 1, and `limit` defaults to 50 and is clamped to 1..128. Pass nil for `version` to force a
  page read. A matching version returns nil for `rows`. The caller's optional `into` array and records are
  overwritten on refresh. Rows carry logical tab `slot`, tab name `tab`, `serial`, `seq`, `part`, plain `text`,
  first match `start` (one-based byte offset), `color` (0xRRGGBB), and local `time` (HH:MM or empty).
  Pass a previous hit's `serial, seq, part` to get its current one-based result `position`, or nil if absent.
- `hs.UI.chat.Jump(serial, seq[, part])` selects the tab and expands the group if needed. It returns the current
  `windowSlot, tabSlot, index, part` or nil if the entry is gone. `index` refers to the full grouped
  `Text` output, starting at 1. A regular line or group heading has `part = 0`. Children start at 1.
  The pack places the viewport using its own wrapping. This action requires `commands`.
- `hs.UI.chat.Locate(serial, seq[, part])` returns the same position without selecting a tab or expanding a group.
  A hidden group child returns nil. Keep the identity only within the current character session.
- `hs.UI.chat.SubmitDraft(serial, text)` submits a draft through its original tab after a jump. Save the
  tab's `draftSerial` from `Windows()` before jumping. Moving the tab keeps this value. Closing or replacing the tab
  or changing its default channel or recipient invalidates it. A stale draft returns false and stays unsent.
  This action requires `commands`.

`hs.UI.chat.Text(slot, version, names, timestamps, incremental, groups)` accepts an optional sixth argument.
When true, a chat group occupies one STML entry. Its coloured heading shows the title and count in both states
and carries a `WndNotify="1003,id"` disclosure link. An expanded group includes its messages on subsequent lines.
An interface can use
`hs.UI.chat.Link(slot, 1003, id)` to toggle the group in that tab. The toggle resets its cached text. Calls that
omit the sixth argument receive the individual messages as ordinary lines.

Pass a seventh argument of `true` to `Text` to apply the selected tab's optional player, channel, mention, and
timestamp styling. Its version accounts for the styling, so an existing incremental cache refreshes when necessary.

UI API 1.29 adds `item, achievement = hs.UI.chat.LinkColors()` (flat `hs.ChatLinkColors`). Both results are
`0xRRGGBB` values for the current chat palette. With no game folder loaded they default to `0xff00ff` and
`0xff7f00`. Say links use the item color. `Text` supplies these colors in the `Color="#rrggbb"` attribute of
item and validated achievement links. A change invalidates the cached text. The link message and data stay the same.

The Chat Window Manager has a separate settings model that reads any open tab without selecting or acknowledging it.
`ManagerState(revision[, into])` returns the current revision and, when that revision differs, a snapshot with
`windows`, `tabs`, `categories`, `channels`, `languages`, `fontSizes`, `faces`, `tells`, `fullMenus`, `showSearchButton`, `melee`, `spells`,
`textAvailable`, `textEnabled`, and `textFilters`. Window and tab records carry a `slot` and `serial`. Window tabs
are listed in display order and refer to the logical slots in `tabs`. A caller can reuse `into` across reads.

`ManagerFilters(tabSlot, tabSerial, categoryId, query[, receives, available])` returns the two filter lists for
that logical tab. Category `-1` or a nonempty query searches all categories. Each row carries its `id`, `name`,
`category`, catalog `order`, owning `window`, `tab` and `destination` name. The optional tables let the caller
reuse the results.
`ManagerPreview(tabSlot, tabSerial[, into])` renders sample lines as arrays of `{text, color, background?}` spans.
Colors are `0xRRGGBB`. `ManagerAction(action, slot, serial[, value[, extra]])` applies an edit through the same
chat settings used by the context menus. The serial guards against a tab or window being closed and its slot
reused. Move and combine take a destination slot and serial as their last two arguments. Global actions use slot
and serial zero. Creation and detaching return the resulting tab's slot and serial after success. Manager mutations
need `commands`.

`ManagerAction("move-filters", 0, 0, moves)` takes a dense array of
`{id, fromTab, fromSerial, toTab, toSerial, name}` rows. Use the current filter name for a joined channel.
It validates every source, destination and channel before saving a single edit. A duplicate filter, stale
slot, changed owner, changed joined channel or private tell destination rejects the entire batch.

`ManagerAction("full-menus", 0, 0, enabled)` sets the character's `fullMenus` boolean, initially false.
`ManagerAction("search-button", 0, 0, enabled)` sets `showSearchButton` for the character, initially true.
Each window in `hs.UI.chat.Windows()` also carries this boolean. Hiding the button leaves `Search` and `Jump` available.
`Menu(windowSlot)` opens the full context menu for the selected tab. `Menu(tabSlot, true)` uses the Modern
menu preference for a logical tab without selecting it. Both open at the pointer.

## Optional world nameplate presentations

In UI API 1.30, `detects, pacified, mezzed = hs.UI.nameplates.ServerIndicators()` (flat
`hs.NameplateManagerServerIndicators`) returns three booleans. Each reports whether an active add-on offers
that indicator for the current server. All three are false without a provider, outside the trusted pack or
while its Nameplate Manager is closed. The values describe support, independent of any NPC's current state.
The open manager refreshes when support changes. Use `API.Supports("nameplates", "ServerIndicators")`
to check whether the host has this method.

`hs.UI.nameplates` is a generic drawing service, also `require('hailstone').nameplates` for ordinary add-on scripts;
it needs no full interface. The UI facade publishes `Version`, the script module `version`; both are 1. Script
consumers need `read`, `ui` and `extend`; server policy and installed file ceilings apply.

`Register([name,] callback[, options])` returns an opaque owner handle, or nil and a reason. The name is
local to the caller and defaults to `default`. With UI API 1.27, `{limit=32, spawn=false, context=false}`
requests at most 32 candidates, target first, and omits both detail tables. The default is the full frame.
`limit` is an integer from 1 to 1024. Omit only the fields the renderer can do without.
`Unregister(handle)` removes only the caller's own. A replacement, permission loss, script stop, file reload,
interface reload or VM shutdown retires its claims and click regions; saved functions cannot recapture authority from
an expired source file. Deactivation retires registrations, so register again when reactivated.
Pausing a script suspends callbacks until it resumes.

The callback runs in the world-plate pass. Its frame has `serial`, `now_ms`, `dt_ms` (monotonic, no shared epoch),
`font_size`, `font`, `viewport={x,y,w,h}` and `candidates`. Each candidate has a current-frame `token`, projected head
`x,y`, axial `depth`, `native_scale`, a spawn snapshot (numeric id and incarnation) and `context` (the
assembled caption, target/self/group/raid state, distance, and only genuinely known health/resources/cast/aggro/marker
values). `context.secondary_caption` is the optional stock second line. A Lua callback may retain and
edit its own copy of the tables. Its changes stay private. Tokens expire at frame end and apply only to drawing.

`context.invisible` and `context.invisible_undead` flag observed regular and undead invisibility; `context.concealed`
also covers an untyped concealment update, Hide and invisibility versus animals. The host knows only your own and the
current target's server-supplied buffs: false means no positive evidence. Older hosts omit these fields.

The host applies its awareness, hidden-actor, range and frustum gates before publishing candidates. The add-on owns
appearance, text, bars, shapes, icons, animation, placement and stacking. The callback returns an array of models:

```lua
{token=candidate.token, bounds={x=-60,y=-18,w=120,h=18},
 offset_x=0, offset_y=0, through_walls=false, clickable=true,
 commands={{kind='RectFilled',x0=-60,y0=-18,x1=60,y1=0,color=0x344255,alpha=1}}}
```

Coordinates are window pixels relative to the projected head; positive offsets move right/down. Bounds and viewport
clip every command. Kinds: `Rect`, `RectFilled`, `Gradient`, `Line`, `Circle`, `CircleFilled`, `Triangle`,
`TriangleFilled`, `Text`, `Image`; the host has no health-bar, badge or preset recipes. Rectangle/line/image use
`x0,y0,x1,y1`, triangles add `x2,y2`, circles/text use `x,y`. Colors are integer RGB with separate 0..1 alpha. Text
adds `text,size,font`; images use a live texture and UVs; Gradient adds `color2,alpha2`.

`MeasureText(text,size,font=0)` returns advance `width,height` and glyph-ink bounds `ink_x0,ink_y0,ink_x1,ink_y1`
(font 0 the plate font, 1..6 shared UI fonts), from the current draw pass. Script `SpellIcon(icon)` returns a live
texture plus `u0,v0,u1,v1`, or nil; interface code can use `hs.UI.spells.Icon`.

An omitted token, nil answer, invalid command list or failed callback keeps the ordinary caption. `{token=...,hide=true}`
hides the whole caption. A valid nonempty model replaces the whole caption (secondary lines and target decoration
included) for that frame only. No registration changes global name switches. Without depth support, ordinary captions
stay rather than an untested overlay.

Limits:

- 32 registered owners and 1,024 candidates;
- 512 commands per model and 32,768 commands per frame;
- 65,536 estimated vertices per model and 262,144 per frame;
- text limited to 1,024 bytes per command; every parameter must be finite and bounded.

Models over the frame's geometry budget fall back individually, target first. Rounded rectangles use fixed
tessellation. Image handles are checked again at draw time.

`clickable` enables manual selection only. The host validates the displayed frame, owner, connection, zone and entity
incarnation, respects click-through masks and self-view rules, and keeps UI/modal, cursor and drag handling. With
`through_walls=false` the clicked ray must be clear of the scene and visible actors. Through-wall drawing bypasses no
awareness or server action rules.

## Named window extensions

`hs.UI.extensions` accepts host-declared display points. A window and section are nonempty ASCII identifiers
of at most 128 bytes (letters, digits, `_`, `.`, `:`, `-`). In 1.27 `extensions.Points()` lists `window`,
`section` (including the `toolbar.*` pattern), `actions`, `before`, `after` and `replace`. The optional
`offered` flag describes the loaded built-in pack. It is absent for an unknown or custom presenter.
The pack must actually emit the point before a callback can run. The two action presenters are

| Window | Section | Context |
| --- | --- | --- |
| `RaidWindow` | `member_actions` | The current selected raid member, including members outside the zone or without a group |
| `MapViewWnd` | `controls` | The current world/zone map view and copied presentation policy; no member selection |

Invalid identifiers are rejected. Selection, leader flags and map policy grant no authority. Every slot follows the
owner, capability and lifetime rules below.

```lua
local E = hs.UI.extensions
local handle, reason = E.RegisterAction('RaidWindow', 'member_actions', 'inspect', 'Inspect member',
  {requiresSelection=true, requiredCaps={'read'}, priority=0},
  function(window, id, phase, context, reviewToken)
    -- Validate the current context before performing this action.
    return {ok=true, message='Done'}
  end)
```

`RegisterAction(window,section,id,label,options,callback)` returns an opaque handle, or nil and a reason.

- The capability floor is `read` plus `ui`; `requiredCaps` adds existing names such as `chat`, needed at registration
  and still live at execution.
- `priority` is an integer from -10,000 to 10,000; ties order by owner, id and handle.
- At most 32 registrations per owner and 128 per UI VM, display callbacks included.

Presenters keep add-on actions apart from stock controls, in compact wrapping rows with stable focus; Confirm and
Cancel get a review row. Gamepad Raid uses its full-width scrolling menu with an add-on actions heading. `priority`
sets the order; no other presentation metadata is needed.

`ListActions(window,section,context)` returns metadata only (`handle`, `owner`, `id`, `label`, `enabled`,
`requiresSelection`, `requiresReview`, `priority`), never calling a callback. API 1.5 adds a `sections` array
(`handle`, `owner`, `id`, `placement`, `enabled`, `priority`) listing visible display registrations, so a presenter
can find a display-only slot; older hosts omit it.

`InvokeAction(handle,phase,context[,reviewToken])` returns `{ok=boolean,message=string[,reviewToken=string]}`.

- An ordinary action accepts `invoke`.
- With `requiresReview=true` it accepts `review`, then `confirm` or `cancel` with the returned token. A successful
  review must give a nonempty message and token.
- `ok` must be a Lua boolean. Messages are at most 4,096 bytes, tokens 1,024.

The add-on validates its token, server, roster and permissions before acting; the registry confers no server
authority.

Context is a bounded data table. The raid presenters supply `selection={name,group,...}` and an advisory roster
`revision`; treat other fields as optional. Review compares the selection and context again before confirming; a
stale selection, owner or permission clears the pending UI without a callback. Only explicit user activation
dispatches phases.

The map presenters supply:

- `window='MapViewWnd'`, `section='controls'`, `view='world'|'zone'`;
- the current short zone name `zone`, the map's short `shown_zone`, and boolean `own_zone` (unavailable zone names
  are empty strings);
- a fresh copied `policy` from `hs.UI.map.Policy()`;
- `revision`: a length-framed concatenation of the view/zone values and the policy's context, source, revision, flags
  and name. Compare for equality only; never parse, persist or treat it as authority or a token.

Map callbacks get no `selection`, so `requiresSelection=true` actions stay disabled. The presenters re-read context on
activation and clear stale rows and reviews without callbacks. Connection/source/zone/view changes or retired
registrations close the panel; content revisions and preference edits refresh it and invalidate stale reviews.

The map's **Map controls** panel holds registered actions and before/after display callbacks. In Gamepad, LT enters
it; B returns (or cancels a review) before closing the map. While it owns input, map pan/zoom and Find shortcuts are
suspended.

Only the display points the interfaces offer take actions and sections; any other is an error (`RegisterAction`,
`RegisterSection`, `ListActions` and `DrawSection` alike). The offered points:

- `ItemDisplayWindow` [item add-ons](#item-add-ons) in Modern and Gamepad, with `panel`, `context` and
  `tooltip` sections for each displayed item.
- `RaidWindow` `member_actions`;
- `MapViewWnd` `controls`;
- `MapViewWnd` `map.canvas`;
- the map toolbar's buttons, `MapViewWnd` `toolbar.<button>` (`toolbar.zin`, `toolbar.mapcontrols`, ...);
- `UnitFrameManager` `addon.design` (inside the Design inspector) and `addon.settings` (dedicated Add-on Settings
  view) in Modern. Both take an add-on section with `after` placement and the frame's local ID. The pack lists
  and draws only the section whose owner and ID match `context.frame`, the selected managed frame's opaque key.
  The Design callback also gets `context.element` and `context.tab`. Modern also offers `addon.preview`
  and `addon.draft` for the same owner and frame, both `after` only. The preview callback returns width
  and height, the draft callback a boolean and optional reason. The presenter gets these after the success
  count. See [Unit Frame Manager](plugins.md#unit-frame-manager).

`RegisterSection(window,section,'before'|'after'|'replace',id,callback[,options])` registers a drawing callback
receiving `window,section,placement,context`. `DrawSection(window,section,placement,context)` is the presenter entry;
for `before`/`after` it returns the count of successful callbacks (zero outside a drawing frame).

API 1.5 adds `replace`, returning a boolean:

- Only the first eligible, visible registration runs (lower priority first, then owner, id, handle).
- A completed callback returns true even when it draws nothing, hiding the default.
- Missing, revoked or failed replacements return false, and a failing winner does not fall through to a second one:
  the presenter draws its default.
- Feature-check API version 1.5 before using `replace`; method discovery cannot tell.

Section callbacks use the same capability floor and `requiredCaps`/`priority`; action callbacks never run while
drawing. Each callback has its own widget-ID namespace and cannot pop the parent's window, table, tab, popup or style
scopes. Parent font scale, pending window/item settings and last-item state are restored afterwards; cursor advance
is kept.

UI authors emit before, replacement/default and after content with `E.Component(window,section,context,defaultDraw)`.

- The default function stays private to the presenter.
- An add-on removes an element with an empty successful `replace` callback; removing the handle restores it.
- This is cooperative composition, not access to internal windows or gameplay actions; un-emitted components are
  untouched.
- On older hosts or an unknown API major, `E.Component` calls its default directly.

For example, a map presenter can wrap its zoom-in button at the declared toolbar point.

```lua
local Slots = dofile('lib/extensions.lua')
-- Inside the presenter, with its map context and existing button function.
Slots.Component('MapViewWnd', 'toolbar.zin', context, drawZoomIn)
```

An add-on hides it and later restores the default:

```lua
local E = hs.UI.extensions
local handle = E.RegisterSection('MapViewWnd','toolbar.zin','replace','hide-zoom',function() end)
local function restoreZoom()
  if handle then E.Remove(handle); handle=nil end
end
```

An existing element without a slot needs a Lua anchor or presenter override, not a new C++ method.

`Remove(handle)` removes only the owner's registration. `IsRegistered(handle)` (owner and trusted root UI) stays true
through temporary permission loss or missing selection, while metadata shows disabled and invocation is denied.

Handles retire on source reload, source failure, owner removal, VM/host destruction, or a native owner's authority
growing past the captured ceiling. Idle maintenance releases retired captures. A failed Lua callback follows the
source-file error policy: that file's callbacks retire; the built-in window and other files stay usable.

Callbacks run as their registered source, under the intersection of captured and live permissions.

- Only trusted root UI or the same owner may invoke; foreign plugins cannot borrow another owner's authority,
  root UI's included.
- Native callbacks are refused when their live host authority exceeds the captured or caller scope.
- Dispatch nesting is limited to eight.
- A saved function or proxy identity is not a lifecycle token: keep handles and use `IsRegistered`.

## Map label selection

UI API 1.20 adds an optional tenth argument, `selectLabel`, to `hs.UI.map.DrawZone` (`hs.DrawZoneMap`).
Pass true on a left-button release over the canvas after a click. With the toolbar open on the player's zone,
the visible saved label under the pointer is selected for the toolbar, or an empty click clears the selection.
This uses the label's drawn text and dot, respects the canvas clip and map filters, and leaves the return values unchanged.

UI API 1.25 adds an optional eleventh argument, `selectCentre`. Pass true on a controller press to pick at the
centre of the canvas on the visible active layer. The toolbar must be open on the player's zone. With labels
on, this picks a saved label by its text or dot. With labels off, this adds the nearest line within reach to
the selection. An empty press clears the selection. The centre takes precedence over a pointer release.

## Auto Z

UI API 1.32 adds `hide = hs.UI.map.AutoZHide([hide])` (flat `hs.MapAutoZHide`, commands capability).
Pass true to hide off-floor lines, labels and marks on the map and minimap, or false to fade them (the default).
The call returns the saved choice even when Auto Z is off. `hs.UI.map.AutoZ()` still returns `on, above, below`.

## Map breadcrumb trail

UI API 1.34 adds `on = hs.UI.map.BreadcrumbTrail([on])` (flat `hs.MapBreadcrumbTrail`). Pass a boolean to
set the trail for both the zone map and minimap. The call returns the character's saved choice, off by default.
Add-ons without the `commands` permission get `nil` and leave the setting unchanged.

The client saves only the setting in `UI.ini` under `[MapViewWnd]` as `BreadcrumbTrail`. While enabled, the
client keeps up to 30 seconds of movement in memory. Older dots fade as you travel or stand still. Turning
the trail off, changing zones or entering vanilla map mode clears the dots. Vanilla mode suspends the trail
without changing the saved choice.

## Map overlays

API 1.13 gives `hs.UI.map.DrawZone` (flat `hs.DrawZoneMap`) a ninth argument, `hovered`: true while the pointer
is over the map canvas. With Labels off, the zone map then shows the label of the plugin mark under the pointer when
that mark asks for it (docs/plugins.md "Spawns on the maps"). The Modern and Gamepad maps pass their hover state; an
older host ignores the argument.

API 1.8 adds `hs.UI.map.RegisterOverlay(draw [, options])`, a drawing layer the client owns for the zone map
(`hs.DrawZoneMap`) and the minimap (`hs.DrawMinimap`). An add-on draws there whatever copy of `map.lua` or
`minimap.lua` draws the view, another add-on's included.

```lua
local handle, reason = hs.UI.map.RegisterOverlay(function(view)
  if view.kind ~= 'minimap' then return end
  ui.DrawCircle(view.cx, view.cy, view.radius, 1, 1, 0, 0.6) -- a ring on the minimap's edge
end, {priority = 0})
```

Vanilla maps (`/mapfilter vanilla`, a server's `[map] vanilla`) call no overlays. Code that draws over a map itself,
after `hs.DrawZoneMap` or `hs.DrawMinimap`, asks `hs.UI.map.Vanilla()` and leaves its marks out while it is true,
keeping its text and controls.

`view` is one plain table, read-only by convention:

| Field | Meaning |
| --- | --- |
| `kind` | `'zone'` for the map window's zone map, `'minimap'` for the minimap |
| `x0`, `y0`, `x1`, `y1` | The area drawn, in screen pixels (the minimap's bounding square) |
| `cx`, `cy` | The view's screen centre |
| `radius` | The minimap's disc radius in pixels; `0` for the zone map |
| `scale` | Screen pixels per map unit |
| `turn` | The view's rotation in heading units (0 is north up; the minimap's rotate option) |
| `center_x`, `center_y` | The map position of the centre, in map units |
| `player_x`, `player_y` | The player's map position; absent on another zone's map |
| `zone` | The short zone name drawn by this view. The minimap always uses the player's zone, even when the map window shows another zone. |
| `current_zone` | Whether this view shows the player's own zone. Always true for the minimap. |

`options.priority` is an integer from -10,000 to 10,000 (default 0). Callbacks run by ascending priority, ties in
registration order. At most 16 registrations per owner and 64 per UI VM.

The zone map's callbacks draw on the map window's own draw list, inside the rectangle's clip (`x0`..`y1`), also when
the code that drew the view left `ui.Foreground(true)` on: a shape that runs past the clip is cut off. An overlay that
turns `ui.Foreground(true)` on itself draws above every window, as any code does. The minimap has no clip of its own:
stay within `cx ± radius` and `cy ± radius` yourself. Map units are the same pair `hs.DrawZoneMap` and the Find rows
take (the `/loc` x and y, negated).

`RegisterOverlay` returns an opaque handle, or nil and a reason. `UnregisterOverlay(handle)` removes only the owner's
registration and returns a boolean; it is ungated, so an add-on whose capabilities were reduced can still take its
own overlay off.

- The capability floor is `read` plus `ui`, needed at registration and still live when a callback runs. A callback
  that needs more (say a `commands` call) gets it only if its owner holds it: the registry confers no authority.
- A callback runs as its registered source even when another add-on's window or map code drew the view.
- A callback runs on the frame's time budget. Running into the time the drawing code kept for itself is not its
  failure: it is skipped, and stays registered. A callback that runs too long on its own is a failure like any other.
- A handle belongs to the owner that registered it: only that owner can remove its overlay, and the pack's code and an
  add-on never remove each other's.
- Registrations retire on source reload, source failure, owner removal, VM/host destruction and a native owner's
  authority growing past the captured ceiling. A failed callback follows the source-file error policy: that file's
  callbacks retire, other files keep drawing. An owner that merely loses a capability is skipped while it lacks it and
  draws again when it is back; it is not retired.
- Drawing a map does not start a second pass: an overlay's own `hs.DrawZoneMap` or `hs.DrawMinimap` draws the view
  without overlays.

**Where the overlays sit.** The client draws the view first, then the callbacks, then the pack continues. In the
Modern zone map that means the lines, labels, group, Find path and player, then the overlays, then the NPC marks,
exits and markers; Modern's minimap likewise. Gamepad calls the same two methods and adds its own
ring and buttons around the minimap afterwards. Both packs draw through `hs.DrawZoneMap` and `hs.DrawMinimap`, so
overlays appear in both.

**When they do not run.** Only a drawn view dispatches. Nothing runs while the map or minimap is hidden, outside a
drawing frame, or when an add-on replaces the map through `hs.UI.extensions` (`MapViewWnd` `map.canvas`): the
replacement draws its own view and `hs.DrawZoneMap` never runs, so overlays belong to that replacement. The
stock-style `hs.DrawMap` (`map.Draw`), which neither shipped pack calls, draws no overlays either.

## Color controls for interface and addon settings

The `ui` library has `ColorButton(label,r,g,b[,a,flags,width,height]) -> pressed` and `ColorPicker3` / `ColorEdit3`
`(label,r,g,b[,flags]) -> r,g,b,changed`, with 0..1 components. The default picker is a hue wheel with RGB integer
editing; `ui.ColorEditFlags` lists the options. A swatch can sit in a settings row with the picker in a popup.
Nonfinite values and calls outside an ImGui frame are refused; unsupported or conflicting flags are normalized, alpha
editing is off, and global picker preferences are unchanged.

## Interface discovery and loading

Options lists built-in interfaces and installed `kind ui` add-ons together; installing one registers its interfaces.
A selection is saved per server and applied between frames, after the current UI callback returns.

`API.interfaces.List()` returns entries in selector order: `id`, `name`, `description`, `input`, `source` (`builtin`
or `addon`), `addon`, `base`, `bases`, `runtime`, `available`, `reason`. Use `id` for identity (names need not be
unique). A missing backend shows as `available=false` with a reason.

`API.interfaces.Status()` describes the current load: `selected` (requested) and `loaded` (effective) entries,
`state` (`loading`, `ready`, `pending`, `fallback`, `error`), `bases` (effective chain), `scriptCount`,
`loadedScriptCount`, `errorCount`, `windowCount` and `diagnostics`. An unavailable selection can stay selected while
another provides the fallback. Modern and Gamepad show this in Options.

UI add-ons replace the trusted client interface and have full access to the host UI API, account and game actions
included; their install card says so. They are not capability-limited plugin or script windows: never describe
`caps none` on a UI add-on as a sandbox.

## Drawing image assets

`API.assets.Image(relativeGamePath)` returns an opaque texture handle, width and height in pixels, or a single nil. It
reads DDS, TGA, PNG, BMP and JPEG from the indexed game-asset layers, the server's overlay included. Paths are
relative and case-insensitive, with either separator; absolute paths, traversal, ambiguous components, control
characters and other file types are refused.

```lua
local texture, width, height = API.assets.Image("images/interface-atlas.png")
if texture then
  ui.DrawImage(texture, x, y, x + width, y + height, 0, 0, 1, 1)
end
```

The caller supplies layout and UVs. For rounded corners, pass the radius in screen pixels after the tint
(`ui.DrawImage(texture, x0, y0, x1, y1, u0, v0, u1, v1, 1, 1, 1, 1, radius)`). The default radius is zero.
The API reads no layout metadata, writes nothing and exposes no arbitrary files.
Explicit image requests ignore `game_art`; `assets.Texture` keeps its default-art behaviour. Handles use the bounded
texture cache: reacquire each draw, since an evicted handle stops drawing safely.

For custom widget art:

- `ui.IsItemDisabled()` reports the last widget's disabled state, also after `ui.EndDisabled()`, without changing its
  identity or input.
- `ui.GetStyleAlpha()` returns the current style opacity, a disabled scope's factor included; `ui.Draw*` already
  applies it.
- `ui.GetItemRect()` returns the total item bounds, or with true the interaction frame (without a slider's external
  label). Both keep the last item's ID, value and disabled state.

## Login screen scene

`hs.LoginScreen` (flat `hs.LoginScreen`, `API.pregame.LoginScreen`) reports the optional character scene behind the
login card: `showCharacter` (the `login_character` option), `scene` (the picked character's scene is drawn now) and
`sceneNote` (the option is on, but the picked character has no saved look yet) and `sceneSide` (the login card stands
at the left: a character is picked and its scene shows, can come, or waits for its first login). Each row of
`characters` also has `classIds`: the stock class ids 1..16 for its `classes` short names, with an unknown part left
out (`"None"` gives an empty list). The saved appearance itself is never exposed to Lua.

`hs.LoginSet("sceneArea", x0, y0, x1, y1, middleX, minDistance, pitch, emitterGap)` passes the area free of cards
and air as fractions of the window, clamped to 0..1; without four numbers or with `x1 <= x0` or `y1 <= y0` it clears
the area. The last four are optional: `middleX` (0..1, the character's middle; default the middle of the area, kept
within it), `minDistance` (1..4 times character select's camera distance; default 1.3), `pitch` (-30..10 degrees;
default -4) and `emitterGap` (0..10 world units of free space kept around a flame or smoke emitter's cloud; default 2);
values outside those bounds are clamped and a non-number is the default. Unlike the other fields, it also works while
the view is busy, and it has the same gate as `hs.LoginScreen` (`plugin_window`, `trusted_ui`). Any call, a clearing one
too, says this interface has the scene: with the option on, Play then shows the client's loading screen in place of the
login and server screens. An interface that never calls it keeps those screens.

`hs.LoginCrest()` (`API.pregame.LoginCrest`) returns the texture, width and height of `icons/hailstone-crest.png` via
the host's UI textures, or nil when the file is missing or the caller is off the login screen (the same gate as
`hs.LoginScreen`).

## Data and actions

The API aliases the client's existing functions: arguments, returns, nil/false results, caching, list invalidation and
action checks keep their meanings. Flat `hs.*` bindings stay for low-level integrations; packs use `hs.UI`.

**Breaking change for older UI files.** The client no longer defines the `eq` global. This reverses the
earlier promise to keep that name. Update interface packs, plugin and script UI folders, and player
overrides before switching clients. A file that indexes the missing global can fail to load or draw.

| Former client call | Compatible replacement |
| --- | --- |
| `local API = eq.UI` | `local API = hs.UI` |
| `eq.InGame()` | `hs.InGame()` or `hs.UI.session.InGame()` |
| `eq.Plugin("example")` | `hs.Plugin("example")` or `hs.UI.plugins.Get("example")` |

Check saved references such as `local client = eq` and lookups such as `_G["eq"]` too. Change only
references to the client global. EQEmu server quest scripts still use their own `eq` API.
The `hs` spelling works on clients that offered both names. The versioned `hs.UI` catalog, flat `hs`
calls, permissions, callback ownership and reload rules are unchanged.

Examples inside a window's draw callback:

```lua
local API = hs.UI

local shown = API.windows.Shown("InventoryWindow")
if not shown and ui.Button("Open inventory") then
  API.windows.Show("InventoryWindow", true)
end

local enabled, checked = API.windows.ChildState("InventoryWindow", "IW_DoneButton")
if shown and enabled and ui.Button("Done") then
  API.windows.ClickChild("InventoryWindow", "IW_DoneButton", "left")
end

local tasks = API.tasks.List()
local revision = API.tasks.Revision()
-- Open an existing quest using its received task ID:
-- API.tasks.Open(task.id)
```

These are game-window operations, not state setters: actions run the window's handler, and buying, trading,
destroying, casting and the like keep their permission, state and server checks.

Some queries have deliberate effects: `windows.Shown` keeps `hs.WindowShown`'s claim of a Lua replacement, and
`windows.Replace` claims the window too. Follow the [window contract](dev-ui.md) rather than treating every
zero-capability call as a pure getter. `requiredCaps = 0` means no outer gate; functions may still check caller or
screen state.

### Assist mismatch

UI API 1.36 adds `hs.UI.character.AssistMismatch([source [, previousName]])` (flat `hs.AssistMismatch`).
It returns the [main assist target](mechanics.md#assist-shortcuts)'s display name when your target differs.
It compares spawn IDs, so two actors with the same name can still produce a warning. The optional previous
result lets the host reuse the Lua string when the name stays the same.

`"auto"` (default) accepts any available raid MA target, falling back to the group MA only when none
is available. `"raid"` accepts any raid MA without that fallback. Both show the nearest valid raid
target on a mismatch. `"raid1"`, `"raid2"`, `"raid3"` and `"group"` check only the requested slot.
The result is nil on a match, an unknown source, a missing or unusable target, or while zoning.
The player's own MA slot counts as a match immediately. If a raid resend identifies the player as an MA
without a slot number, only explicitly assigned slots belonging to other players can warn in raid mode.
This read sends no requests and changes neither selection nor auto-attack.

### Checked reads and actions in UI API 1.27

- `windows.PeekShown(name)` reads visibility without claiming a replacement.
- `session.TargetIdentity()` returns an opaque token, `meterMatches`, context and actor incarnation.
  The three identifiers are strings. A retarget, replacement actor or new context changes the token.
  Without a current in-zone actor the sole result is nil. `meterMatches` requires visible player aggro
  for that target, including any meter lock. Zero can be a known reading. Use the token for display only.
- `plugins.HasFunction(plugin, name)` checks for a callable export without running it. Keep the integer
  `token` from a `plugins.Menu()` entry for `plugins.MenuActivate(token)`. It returns true on dispatch and
  rejects a changed, removed or inaccessible entry. `MenuClick(index)` still uses the current ordering.
- `gamepad.RequestDropCursor()` returns `empty`, `refused`, `confirm` or `sent`. `DropCursor()` is true for
  the latter two. These report a local request only. A prompt can be cancelled and the server may refuse
  a request. The outer actions gate can return nil.

### Pet commands by name

In `PetInfoWindow`, `PetCommand_<name>` addresses a command independently of the player's 14 saved
`Pet<n>_Button` assignments. Use the command names `health`, `leader`, `attack`, `qattack`, `follow`, `guard`,
`sit`, `stop`, `regroup`, `taunt`, `hold`, `ghold`, `spellhold`, `focus`, `feign`, `back`, `leave` and `target`.

```lua
local win = hs.UI.windows
local enabled, checked = win.ChildState("PetInfoWindow", "PetCommand_follow")
if enabled and ui.Button(checked and "Following" or "Follow") then
  win.ClickChild("PetInfoWindow", "PetCommand_follow", "left")
end
```

`ChildState` reports whether the focused pet's command menu allows the command and whether its
toggle is on. Both values are false for an unavailable command or a missing pet. A left click uses
the same `/pet` handler as the assigned buttons. A true return reports dispatch only. For
`PetCommand_leave`, the third result of `ChildState` gives the focused pet's spawn ID when available.
Ask for confirmation and check this ID again before dispatching. Cancel if it changed or is missing.
`hs.UI.cursor.PickUp` can make a hot button only if the command already has a saved slot, since the
hot button stores that slot. To change an assignment, right-click the numbered button.

### Window list conventions

`windows.ListInfo(name, child)` returns row count, column count, selected row, labels and widths.
A nonempty multiple selection adds a sixth result, a table keyed by zero-based row. Labels and widths
start at one. `ListRow(name, child, row)` returns texts and three colour components. An icon adds
texture and four UV coordinates. Texts and `texts.colors` start at one. `iconColumn`, `comboColumn`
and click columns start at zero. Missing lists and missing rows return one nil.

In 1.27, `windows.ListRange(name, child, first, count[, knownRevision[, into]])` returns an opaque
integer revision, rows and total row count. `first` starts at zero and `count` is 0..256. A range
past the end is empty. Each row is a one-based array of texts with `index`, `token` and `disabled`.
Pass a plain dense output array of up to 256 rows to reuse it. Nested rows are fresh. A matching
revision leaves the array alone and returns nil in place of rows. A missing list returns just nil.

`windows.ListActivate(name, child, index, token[, button[, column[, mods]]])` checks the current row
before calling the usual click handler. It needs actions permission and returns false for a missing,
disabled or changed row. The range tracks position, size, total, context, visible text and disabled
state. Tracking, Bazaar search, Auras, both point merchants and the barter sale lists include
subject identity too. Other lists can contain identical-looking replacements. Use a service's
identity-checked action when the underlying object matters.

## Click casting

Since API 1.36, `hs.UI.spells` provides the following methods for the active character in the world.
Buttons 0 through 4 are left, right, middle and the two side buttons. Add 1 for Shift, 2 for Ctrl and
4 for Alt to form the modifier mask. See [Click casting](mechanics.md#click-casting) for reserved clicks.

- `ClickCasting([into])` returns a table with `owner`, `enabled`, `group`, `raid`, `bindings`,
  `gems` and `conflicts`, or nil outside play. A changed owner invalidates drafts. For shortcuts taken
  by the key map, `conflicts[mods * 5 + button]` is the command label. Both arrays reuse their row tables
  when passed back in `into`. Rows contain `button`, `mods`, `id`, `name`, `icon`, `cast` (ms),
  `mana`, `range` and the one-based `gem` (0 if forgotten). The eligible gem rows have button -1.
- `SetClickCasting(enabled, group, raid)` saves the switches and returns success.
- `BindClickCast(oldButton, oldMods, button, mods, spellID)` saves a binding. Pass -1 for
  `oldButton` to add one or 0 for `spellID` to remove an existing one. A conflict returns false
  and an explanation. A successful change returns true.
- Call `CaptureClickCast()` every time you draw the recording field, immediately after the item,
  even when the pointer is elsewhere. It returns the button and mask on a click over the field.
  Recording and both settings methods require the commands capability.
- UI packs only. Call `ClickCastMember(raid, name [, into])` on the hovered player row before normal clicks.
  Pass true for a raid row. Use an empty name on a non-player part of the row to cancel a held click.
  A true first result consumes the gesture. The optional second result is a binding row with `member`,
  `distance`, `range` and `reason` (empty when ready). Each preview sets `range` to the effective
  range or 0 if the check stopped before measuring it. This method requires actions and target.

### Add-on group and raid frames

An add-on's Lua window can use the same saved shortcuts and checks. Call
`hs.UI.spells.ClickCastFrame(raid, name, spawnID, incarnation [, into])` immediately after the player's
button on each draw. It checks the last item's hover and active state. Pass true for a raid member
or false for a group member. Use the player's full roster name, current spawn ID and the matching
`HailstoneSpawn.incarnation` from the same observation. The incarnation can be an integer or its
decimal text. This call needs `read`, `ui`, `target` and `actions`.

Use a stable, unique button ID. Only offer the gesture on interactive player rows. Skip pets, empty
slots, layout editing, click-through mode and any gestures your add-on reserves for management.
The following example uses an add-on's existing row, target and menu functions.

```lua
local api = hs.UI
local cast = api.Supports("spells", "ClickCastFrame") and api.spells.ClickCastFrame
local preview = {}
local function drawMember(row, width, height)
  local hit = ui.InvisibleButton(row.buttonID, width, height)
  local used, info
  if cast and row.interactive and row.livePlayer then
    used, info = cast(true, row.name, row.spawnID, row.incarnation, preview)
  end
  if not used and row.interactive then
    if hit then targetMember(row) end
    memberMenu(row)
  end
  if info then
    local reason = info.reason ~= "" and ("\n" .. info.reason) or ""
    ui.SetTooltip(info.name .. " → " .. info.member .. reason)
  end
end
```

The first result is true when the native gesture owns the click, including a rejected cast. Honor it
on press and release. The optional preview has the same fields as `ClickCastMember`. The caller, control,
member, spawn and incarnation must match through release. Otherwise the client cancels the cast.
The helper never infers a player from drawn text or takes over another window's clicks.

## Server add-ons warning

API 1.6 adds `addons.Policy()` and `addons.PolicyAction(action, serial)` (flat `hs.AddonPolicy`,
`hs.AddonPolicyAction`).

- `Policy()` is nil unless a server's required add-on has failed once in the world; then
  `{serial, message, can_retry}`, the same table until the failure changes (read-only).
- `PolicyAction("retry", serial)` retries the failed required add-ons once and returns whether it did.
- Both are for the client's own interfaces: add-on or hand-placed interfaces and plugin or script code get nil and
  false, and cannot replace the "AddonPolicy" window (docs/plugins.md "Opt-in add-on policies").

## Server Management

When the view has `drafts` enabled, the trusted Modern window can submit a single exact quest text replacement
or NPC rename for web review. Action 4 uses the save envelope with three fields named `target`, `before` and
`after` in `draft_quest` or `draft_npc`. Only send this action after the server advertises the
`; hailstorm-drafts-v1` trailing comment. The reply carries a receipt and leaves the policy snapshot intact.


The built-in Modern pack uses `serverManagement` for GM policy editing. The encounter grants access using the
account's server-side status. This module is closed to add-on code and custom interface packs.

- `Available()` reports whether the client can request the server's policy. `Open()` requests the first snapshot
  or refreshes the current snapshot when `reload_required` is set. It also succeeds if the request is already pending
  or the current snapshot is usable.
- `CanonicalCommandName(name)` resolves a command spelling as the policy parser does, including RoF2 abbreviations.
- `AddonTlos(source[, request])` returns a manifest review record for a GitHub add-on while a GM snapshot is open.
  The record contains `repo`, `version`, and `status` (`unchecked`, `pending`, `ready`, or `unavailable`). Optional
  `required_tlos` and `suggested_tlos` arrays are absent when the manifest does not declare them. Set `request`
  to true after an explicit review action to fetch the manifest. No package is downloaded or installed.
- `View([known_serial[, known_catalog_serial]])` returns `nil` without an authorized snapshot. The result has
  `serial`, `catalog_serial`, `revision`, `file_revision`, `message`, `saving`, `reload_required`, and `reloading`.
  A new snapshot serial adds `minimum_status`, `reloaded`, and `fields` (an array of `{section, key, value}`).
  `reloaded` indicates that a policy refresh replaced an open snapshot. A new snapshot or catalog serial adds
  `commands` (an array of `{name, description, origin, aliases, groups}`) and `tlos`
  (an array of `{name, description, origin}`, with `origin` equal to `builtin` or `addon`).
  The catalogs can update during a draft edit.
  During a zone transfer the result contains only `paused = true` so the window can retain its draft while hidden.
- `Save(revision, edits)` sends only edited `{section, key, value}` records and returns whether submission started.
  Success supplies a new snapshot serial. A stale or unconfirmed save requires an `Open()` refresh before the next
  save. The window retains the current snapshot and draft in the meantime. An empty value is an explicit edit.
- `Close()` clears the visible management session. The client can request a fresh snapshot on the next open.

## Class names

API 1.7 adds `character.ClassName(id[, short])` (flat `hs.ClassName`) and `character.ClassNamesRevision()`
(`hs.ClassNamesRevision`).

`ClassName` is the class's displayed name, or short name with `short`: the server's where its plugin or script named
it (`set_class_name`, docs/plugins.md), else the stock one. Text the client hands over (labels, rows, `className` at
character select) already carries these. An interface mapping text back to a class, or with its own class list, asks
`ClassName` by id and keys caches on `ClassNamesRevision()`.

## Class colors

The `settings` module exposes the same per-character palette used in Options and Raid Options. Playable class IDs
are `1` through `16`. Class colors apply to class labels and to chat names and bubbles with class coloring enabled.

- `ClassColor(classId)` returns `r, g, b` in the range `0` to `1`, or `nil` for an invalid class ID. The original
  chat colors supply the defaults.
- `ClassColorPick(classId)` opens the color picker for the class and returns whether it opened. Accepting the
  picker saves the color. Canceling keeps the current color.
- `ClassColorReset([classId])` restores the default for the supplied class, or for every class when the argument
  is omitted. It returns whether the reset succeeded.

Pick and reset return `false` for an invalid class ID or if the character layout is unavailable. Callers without
`commands` permission get `nil` from the capability gate.

When a stock `/who` result shows a playable class, `character.WhoResults()` includes `displayClass`,
`displayClassId`, and `displayClassOffset` (a one-based byte offset into `line`). These fields are absent when
the class is hidden or a server extension supplies the result text.

## Zone entries

API 1.10 adds an optional argument to `map.ZoneName` (flat `hs.ZoneName`): `ZoneName(true)` returns a third value, a
number that changes on every entry into the world, the same zone again included, and is nil outside the world.
Without the argument it returns the name and short name as before. Compare it for equality only. The packs' map
windows keep their zoom and centre while closed and reset them when it changes; an older host returns no third value.

## Vanilla maps

API 1.11 adds `map.Vanilla()` (flat `hs.MapVanilla`): true while the maps are vanilla (`/mapfilter vanilla`, or a
server's `[map] vanilla`). The maps then draw only their lines and call no overlays; a pack or add-on that draws its
own marks over a map leaves them out, keeping its text and controls (docs/plugins.md "Vanilla maps").

## Discovering optional features

```lua
local API = hs.UI

if API.Supports("achievements", "List") then
  local state = API.achievements.List()
  -- The received state determines what this server currently offers.
end

local description = API.Describe("tasks", "Open")
-- {name="Open", binding="OpenTask", kind="function", requiredCaps=...}
```

`Supports(module[, member])` reports whether a module or member exists in this host. It grants no permission and
promises neither server data nor a currently available action; use returned state and enabled/visible flags for
those. An unsupported optional feature should leave the rest of a UI usable.

`Describe()` returns the version and modules in deterministic order, each with `name` and `methods`; each member has
`name`, `binding` path, `kind` (`function` or `constant`) and `requiredCaps` mask. `Describe(module)` and
`Describe(module, member)` narrow it; unknown ones return nil. Constants use the same lookup (`API.inventory.CursorSlot`).

## Compatibility policy

`API.version` has independent `major` and `minor` numbers. Additions may extend a major; existing arguments, results
and behaviour stay compatible within it. Ignore unused fields and feature-check optional methods. A breaking change
needs a new major and an explicit migration.

The API version is independent of the Hailstone release and the plugin SDK ABI, and describes host support, not a
server's. Flat `hs` bindings use the same guarded closures as the namespaced methods.

API 1.16 adds two packaged artwork reads, both returning a texture, its pixel width and height, or nil.
`API.assets.InterfaceImage(relativeUiPath)` searches the calling folder, selected interface and approved bases.
It checks the file's size and modification time on each request for editable artwork.
`API.assets.InterfaceImageByHash("assets/<64 lowercase SHA-256 hex>.png")` checks the caller's decoded PNG on first use
against the SHA-256 of its little-endian uint32 width and height followed by its top-first RGBA8 pixels and serves that immutable image from the bounded texture cache. A removed or reloaded owner loses
its grant. Eviction requires the next caller to resolve and verify the image again. Acquire a current texture
for every frame. A missing file, mismatched digest or undecodable raster returns nil.

`API.inventory.CanReuseItemRecord(reader)` identifies the host's `Item` reader. A slot painter can opt into
the third output-table argument when `CanReuseItemRecord(API.inventory.Item)` returns true.
An overridden reader continues to receive its usual slot and bag arguments.

API 1.15 adds, for the QoL tab's Buff Slot Details (docs/dev-ui.md "QoL tab"):

- `hs.UI.spells.SlotLines(id [, known])` (flat `hs.SpellSlotLines`): `rev, stml`: the spell's effect slot lines alone,
  coloured as Spell Info's (the QoL tab's colours), joined by `<BR>` (`""` for none), at the player's level. `rev`
  changes when the lines do; pass the last one back as `known` and only `rev` comes back while nothing changed, so a
  tooltip asking every frame builds and allocates nothing. nil while `qol_buff_slot_details` is off (or the server's
  `[qol] buff_slot_details` turns it off) or for an unknown spell.

API 1.14 adds, for the QoL tab's map clicks (docs/dev-ui.md "QoL tab"):

- `hs.UI.map.NpcAt(x, y, minimap [, radius])` (flat `hs.MapNpcAt`): the spawn id of the living NPC whose mark the zone
  map (or, with `minimap`, the minimap) drew nearest that screen point this frame, within `radius` pixels (default 8);
  nil when there is none, or the view shows another zone.
- `hs.UI.map.ClickTarget(x, y, minimap [, radius])` (flat `hs.MapClickTarget`, the target capability): targets that
  NPC. Returns `ok, why`; false while the player's switch or the server's `[qol]` turns the feature off, the
  server's `[commands]` deny `/target`, or no mark is there.
- `hs.UI.map.WalkTo(x, y, minimap [, radius])` (flat `hs.MapWalkTo`, the move capability): walks to that NPC, else to
  the spot (the navigator; `/nav`'s rule applies). Returns `ok, why`.

API 1.13 adds:

- `procRate` and `procLevel` on `hs.DisplayItemData(n)`'s record: the proc's rate modifier (signed) and the level the
  wearer needs for it to proc, both 0 without a proc.
- `hs.UI.character.GaugeValues(eqType[, petIndex[, requestExact]])` (flat `hs.GaugeValues`): a group member's HP,
  mana or endurance, or a pet's HP, as `current, maximum, percent`, each nil when the server sent no such reading.
- `hs.UI.chat.Timestamps(slot)` and `hs.UI.chat.SetTimestamps(slot, format)` (flat `hs.ChatTimestamps` and
  `hs.ChatSetTimestamps`): the timestamp format of a window's selected tab (`"off"`, `"12h-seconds"`, `"24h-minutes"`
  or `"24h-seconds"`), kept per tab.
- `hs.UI.chat.FontFace(slot)` and `hs.UI.chat.SetFontFace(slot, face)` (flat `hs.ChatFontFace` and
  `hs.ChatSetFontFace`): the font face of a window's selected tab, a family of the UI font list (`""` for the UI's
  own), kept per tab. `ui.PushChatFont(index, face)` draws in it at that chat font's size; a face not loaded draws in
  the UI's.
- The `unavailable` field of `hs.UI.hotbars.Info` (flat `hs.HotButtonInfo`): true for a Slam binding the current
  form cannot use, so the interface can dim it.
- The `cooldownLeftMs` field of an item record (`hs.Item`, `hs.BagSlotItem`, `hs.SlotItem`): a live inventory
  item's recast time left in milliseconds, beside `cooldown`; both are absent while the item is not cooling.
- `hs.UI.chat.TextFilters()` (flat `hs.ChatTextFilters`): MacroQuest's `/filter name` texts, as `on, texts`. A
  game chat line that starts with a text (case ignored), or contains one that starts with `*` (the rest, case kept),
  is hidden from the chat windows while `on` is true.
- `hs.UI.chat.SetTextFiltersOn(on)`, `hs.UI.chat.AddTextFilter(text)` and `hs.UI.chat.RemoveTextFilter(text)` (flat
  `hs.ChatSetTextFiltersOn`, `hs.ChatAddTextFilter` and `hs.ChatRemoveTextFilter`): `/filter name on|off`, `add` and
  `remove`. Adding gives false for an empty text, `"*"` alone (it would hide every line) or one already listed, and removing false for one not listed (case
  ignored). The texts are shared by every character.
- `hs.UI.spells.GemInfo` (flat `hs.GemInfo`) returns `left` and `duration`, the remaining and total milliseconds of
  the gem's cool-down overlay (both 0 when ready). The fields `spellId`, `icon` (the index for `hs.UI.spells.Icon`),
  `beneficial`, `area` and `targetColor` describe its memorized spell. The numeric fields are 0 and the flags false on
  empty gems, including when reusing a table. `targetColor` is the stock target tint as `0xRRGGBB` before dimming.
  `area` is Hailstone's display grouping for area, directional, beam and free-target spells.
  `reagentsReady` is true if the character carries all [listed reagents](mechanics.md#reagents-on-gems) and false
  if any are short. `reagentText` gives each item's carried/required count. Both fields are nil without a
  check, including on empty or locked gems and when reusing a table. `tooltip` stays the spell name.
- Modern stores the spell menu preference in `spellbar.favorites` (`"1"` to show it) and starred spell IDs in
  `spellbar.stars` (comma-separated decimal IDs). Both are per character and stay out of copied layouts. The gem
  menu shows **Favorite spells** first when enabled and at least one starred spell is in the current spell book.
  Spells are sorted by level (highest first), then by name. Lists longer than 12 split into level and name ranges.
- `hs.UI.spells.SpellDetails` (flat `hs.SpellDetails`) text follows the character's **Spell Slot Details**
  option (`show_extended_spell_data`, on by default): with it, recovery, recast, range, effect slots and the landing
  and wear-off messages follow the original's lines.
- For the Hotbar Manager, in `hs.UI.hotbars`: `PageInfo(bar, page, slot [, into])` (any page's slot, without turning
  the bar), `ActionSpec(bar, page, slot)` (a slot's exact contents, to stage a move) and `SwapActions(moves [,
  validateOnly])` (staged slot moves, checked against those contents and saved at once); `Paging(bar)`,
  `SetPaging(bar, rules)` and `Context()` (Hailstone's paging rules and the state they test); `SetSetting(bar, name,
  value)` (a stock bar setting, as the bar's menu sets it); `FlushLayout()` and `ui.FlushSettings()` (the
  character's layout and pack settings written now); and `Bindings(op, ...)` (the manager's key binding draft).
  `SetPaging`, `SetSetting` and `FlushLayout` need the commands capability and `SwapActions` the actions one;
  `FlushLayout`, `ui.FlushSettings` and `Bindings` answer only the built-in interface.
- The `outOfRange` field of `API.hotbars.Info` and `API.hotbars.PageInfo`: true when a spell gem's known recipient
  is nearer than its minimum or farther than its maximum range. It is false for unknown recipients, non-spell
  actions and self or ground-targeted spells. The cue only affects appearance. It is worked out only once the pack
  has called `hs.UI.hotbars.CheckRange(true)` in the same frame (flat `hs.HotBarCheckRange`; every frame starts with
  it off), so a pack whose cue is off pays nothing for it; otherwise it is false.
- The ninth argument of `hs.UI.map.DrawZone` (flat `hs.DrawZoneMap`), `hovered`: true while the pointer is over
  the map canvas, so that with Labels off a plugin mark that asks for it shows its label on hover (see "Map
  overlays").
- `hs.UI.hotbars.SettingsRevision()` (flat `hs.HotBarSettingsRevision`): a number that changes whenever something a
  bar's settings are read from changes: the pack's settings (`ui.SetSetting`, a character's file loaded), the
  character's UI.ini and the paging rules. A pack that keeps what it read reads again only when it changed; a bar's
  shown state is the window's own and is not counted.
- `hs.UI.hotbars.Paging(bar [, into])` and `hs.UI.hotbars.Context([into])` refill and return a plain `into` table
  when supplied, so a draw loop can reuse its records. Without the optional table, each call returns a fresh one.
  In `Context`, `combat` is the server's combat flag. `autoAttack` and `autoFire` report the local melee
  auto attack and ranged autofire toggles separately. Any of the three keeps a combat-triggered fade
  visible. Combat paging and visibility rules use only `combat`.
- `previousName`, the sixth argument of `hs.UI.buffs.Slot` (flat `hs.BuffSlot`): the name the slot returned last.
  While the name is unchanged, the call returns that same string, so a window that polls each frame makes no new
  one.
- `presentationDetails`, the fifth argument of `hs.UI.buffs.Slot` (flat `hs.BuffSlot`), a Hailstone extension for
  layouts beyond the stock tray's: when true, two results follow the others, `nominalMs` (a timed effect's full
  duration for a progress bar, nil for a permanent one) and `counterType` (the short cure type label of the counter
  overlay, such as `"D"` for disease, nil without one). For the player's buff and song windows it also gives each
  button's own counters and hits, whether or not the stock counter options are on, where RoF2's buttons show the
  counters summed over every copy of the spell and follow those options. `nominalMs` is the spell's duration at the
  buff's caster level by the player's own formula, never shorter than the time the server sent (docs/unknowns.md
  "Buff tray nominal duration").
- `fraction`, the fifth argument of `hs.UI.spells.GemOverlay` (flat `hs.GemOverlay`): the `overlay` fraction
  `hs.UI.spells.GemInfo` gave for the same gem in the same frame, so the rectangle is placed without reading the gem
  again. Out of 0..1 or not a number, it is ignored.
- `previous`, the third argument of `ui.GetSetting(key, default, previous)`: the string the call returned last.
  While the saved value still matches, that same string is returned.
- `ui.GetIO().fontRevision`: a number that changes when the font atlas is rebuilt, the minimum text size or the Font
  Size changes, for caches of text measurements and clipped labels.
- `ui.GetIO().textScale`: the Font Size option as a multiplier (1 by default). The fonts and `ui.PushFont`'s px have it
  already; multiply a fixed pixel size given to `ui.DrawText` by it.
- `hs.UI.character.PulsingSong()` (flat `hs.PulsingSong`), a Hailstone extension: `spellId, name` for the local
  bard's repeating song after the initial cast, or nil during the initial cast, after the song ends and outside the
  zone. The spell-bar refresh confirms that the song pulses; when the server sends none, the client goes by the cast
  ETA for an eligible song it still tracks.
- For the Unit Frame Manager (docs/plugins.md "Unit Frame Manager"): `ui.managed_frame_register(id, descriptor)`,
  `ui.managed_frame_unregister(id)` and `ui.managed_frames()` (an add-on's own frames in the manager);
  `ui.managed_frame_settings(id)` (the player's choices for one); `ui.managed_frame_set_settings(key, values)` (the
  built-in interface only); `ui.managed_frame_publish_rect(id, x, y, width, height)` and
  `ui.managed_frame_rect(key)` (a drawn frame's rectangle, for another to attach to); `ui.managed_frame_revision(id)`
  (the active registration's identifier and the settings revision, to keep a settings table until either changes;
  with no argument, a revision for the registry); `ui.managed_frame_open(id)`
  (opens the manager on the add-on frame's **Design** inspector when it registers `addon.design`, or its
  **Add-on Settings** view when it registers `addon.settings`). The built-in interface's side of that request is its own: `ui.window(name, draw, true)`, a third
  argument only the built-in interface's `Unit Frame Manager` window may give, makes that window the presenter
  `ui.managed_frame_open` looks for, and `ui.managed_frame_take_open()`, which add-ons do not see, gives it the
  requested frame's key and Arrange flag, then clears the request while it draws. The optional second
  argument `"Arrange"` to `ui.managed_frame_open` requests that mode. A third result from
  `ui.managed_frame_revision` is the layout generation. Modern uses `ui.managed_frame_hud` for a
  pack-owned window, member dragging and frame menus. See [Native HUD and shared drafts](plugins.md#native-hud-and-shared-drafts)
  for the drawing contract and the `addon.draft` and `addon.preview` display points.

Check `API.version.minor >= 13` (or feature-check the method) before relying on them.

## Service policy and observed identities

The read-only `hs.UI.map.Policy()` result includes `custom_spawns`, `stock_npcs`, `npc_find`, `name`, `revision`,
and `context`. The optional `npc_find_server_only` field is true when Find uses the server's NPC list and path.

- `revision` and `context` are opaque decimal strings: compare for equality only; never parse, persist or treat as
  authorization.
- `revision` tracks provider identity, content and eligibility (same-name replacements too); `context` changes across
  connection, zone and player-incarnation boundaries. Clear retained rows, hover, selection and menus when either
  changes. A display name is not identity.
- Without an active policy the values are `false`, `true`, `true` and `""`.

The flags:

- `custom_spawns` selects an exclusive extension-marker provider; the others suppress stock NPC presentation and NPC
  Find independently.
- Stock presenters re-read policy and row eligibility before showing Find NPC rows, markers and controls, and keep
  saved preferences.
- When `npc_find_server_only` is true, use Show Path and hide Walk. Treat an absent field as false for older hosts.
- PC group/raid Find, coordinates, static labels, user pins, Tracking, nameplates and raw spawn reads keep their own
  rules.
- Tracking invalidates source-owned work on provider lifecycle changes, not map-only content changes.

API 1.5 adds opaque string `source`, the provider lifecycle epoch: it changes on provider replacement and
activation/permission transitions, not on content revisions or preference edits. Treat it as optional on older hosts
(the map presenter falls back to `"0"`); never infer authorization from it. No native SDK record field is added.

`hs.UI.find.Npcs()` rows include opaque `context`, `incarnation` and `token` strings.

- Keep a row's token with its id and pass it to `NpcTarget(id[, token])`, `NpcPath(id[, token])` or
  `NpcWalk(id[, token])`.
- A stale token fails closed if its actor, player, context or policy source changed, even with a reused id. Tokens are
  short-lived observations, not authority.
- Calls without a token stay compatible, as fresh intent against the eligible actor. Every action checks live policy.

`Supports` describes the host's structure, not a permission, eligibility or server guarantee.

### Shared service invariants

Use the same observation/lifecycle pattern for a new service. Extend existing records with optional fields before
adding a window-specific adapter; unknown fields may be ignored and absent methods detected with `Supports`. A new
host feature still needs its own implementation and contract.

| Service area | Observation and invalidation | Activation boundary |
| --- | --- | --- |
| Map, minimap and Find | Policy revision/context, frame-fresh eligibility and actor tokens; cache geometry separately | Reconcile retained menus/selection and validate the observed actor again |
| Guides and navigation | Actor references and origin/goal/context request leases | Replacements, stops, timeouts and uncorrelated replies cannot activate another goal; local/manual intent stays separate |
| Tracking | Its own current skill/provider admission, source context and received actor identities | Apply the same gate to skill, window, refresh, selection and delayed replies; map presentation policy is independent |
| Group and raid actions | Roster revision, owner/member incarnations and current selection | Revalidate explicit actions and reviews; server-specific authority stays in the addon |
| Item and loot presentation | Current inventory/received-item identity, provider revision and escaped text | Preserve current item/action checks and retire stale provider-derived presentation |
| Nameplates and world geometry | Owner, frame/epoch and current entity claims | Bound submissions and validate live ownership; invalid claims retain the stock presentation |
| Interface and addon lifecycle | Source generations, approved roots and captured capability ceilings | Reload or removal retires captured work; switching occurs outside the running callback |
| Native and script providers | The same policy fields and intent domains, with source/content revisions | Enforce live permissions and preserve older size-checked SDK prefixes, including legacy alignment |

A policy applies to its declared intent domain: a map ownership claim does not forbid targeting, spawn data, tracking
or nameplates. Keep authorization out of display caches, never persist transient tokens as preferences, never use a
display name as identity, and keep saved preferences so ordinary behaviour returns when a provider goes.

## Item add-ons

In UI API 1.31 both built-in packs offer three sections in `ItemDisplayWindow`.
`any, drawing, contributions = hs.UI.extensions.HasContent(window, section)` checks any declared
display point without building the full lists. The first boolean is true if either of the others
is true. The second reports visible, permitted drawing registrations for that point across all frames.
The third reports visible plugin or script contributions whose target matches the section.
It excludes upscaler notices. Actions registered with `RegisterAction` are listed separately by
`ListActions`. Use this hint only for layout and keep checking permissions when drawing or acting.
Check `hs.UI.extensions.Points()` for these entries before registering with an older client.

| Section | Where it appears |
| --- | --- |
| `panel` | Inline in the scrolling item details |
| `context` | Open **Item add-ons** or right-click the item icon |
| `tooltip` | Hover or focus **Item add-ons**. If only a tooltip is available, **Add-on notes** also opens it on click. |

An add-on's UI file can register a drawing callback at `before` or `after`. Each callback receives
`context.display` (the actual window name, including any `#2` through `#6` suffix), `context.id`
(the item type's numeric ID) and `context.name`. The same item can appear in several displays.
Treat these fields as presentation data. Recheck current game state before acting on an item.

```lua
local E = hs.UI.extensions
for _, p in ipairs(E.Points()) do
    if p.window == "ItemDisplayWindow" and p.section == "panel" then
        E.RegisterSection(p.window, p.section, "after", "catalog", function(_, _, _, item)
            ui.TextWrapped("Catalog entry " .. item.id .. " · " .. item.name)
        end)
    end
end
```

A script or compiled plugin can supply a [UI contribution](#ui-contributions) without shipping UI files.
Use `window = "ItemDisplayWindow"` and set `target` to one of the three sections. Both packs show the
add-on name and text between the two groups of callbacks. A `panel` or `context` row can offer a command
button. Tooltips show text only. The host resolves the command as its owner when clicked, and never
substitutes item names into command text.

```lua
hailstone.ui_contribution{
    id = "catalog", window = "ItemDisplayWindow", target = "context",
    text = "Search saved gear", action_label = "Open catalog", command = "/catalog"
}
```

## Declarative add-on settings

From 0.8, choose **Options → Addons** in Modern or Gamepad to edit settings declared by an add-on.
A script or compiled plugin with the `ui` capability can declare a control without a window, a file
parser or getter and setter callbacks. A Lua social cannot use this service.

```lua
local hs = require("hailstone")
local prefs = hs.service and hs.service("settings", 1)
if prefs then
    assert(prefs.declare{name="markers", label="Show markers", section="Map", default=1})
    assert(prefs.declare{name="range", label="Range", section="Map", min=10, max=500, default=80})
    if prefs.get("markers") == 1 then print("Range", prefs.get("range")) end
end
```

Declare each key on load. Read it again when needed to pick up changes from either pack.
The range 0 to 1 produces a switch. Other ranges produce an integer slider in Modern and
left/right steps in Gamepad. A pack reads these rows through `hs.UI.plugins.Options()` and changes them
through `hs.UI.plugins.SetOption(owner, name, value)`, just like callback-backed options.

| Lua call | Result |
| --- | --- |
| `declare{name, label, section, min, max, default}` | True on success. Use named fields. Only `name` is required. |
| `get(name)` | Current integer or one `nil` for an undeclared key. Use `== 1` for a switch since Lua treats zero as true. |
| `set(name, value)` | True on success. Unknown keys and out-of-range values return false. |
| `reset(name)` | Restore the declared default and forget any saved override. Returns false for an unknown key. |

Names use 1–64 lowercase ASCII letters, digits, dots, hyphens or underscores. Labels default to
the key and sections to **General**. Both accept up to 128 UTF-8 bytes of nonblank text without
control characters. The bounds default to 0 and 1. Use integers from −1,000,000,000 to 1,000,000,000
with `min < max`. The default must be in range and defaults to `min`. Invalid declarations return
false and leave any previous control intact. Invalid argument types raise a Lua error.

In C, check `HAILSTONE_HOST_HAS(host, get_service)` and request `HAILSTONE_SERVICE_SETTINGS`
version 1. Check the returned pointer and table size before use.

```c
if (HAILSTONE_HOST_HAS(host, get_service)) {
    const HailstoneSettingsV1* prefs = (const HailstoneSettingsV1*)
        host->get_service(host->host, HAILSTONE_SERVICE_SETTINGS, 1);
    if (prefs && prefs->size >= sizeof(*prefs)) {
        int range;
        if (prefs->declare(host->host, "range", "Range", "Map", 10, 500, 80) &&
            prefs->get(host->host, "range", &range)) WriteChatf("Range %d", range);
    }
}
```

All four native calls take `host->host` first and return 1 on success or 0 on refusal. The
`get` call writes its final output argument only on success. Pass NULL for an optional label or section.

The 64-option limit and replacement rules are shared with [callback-backed options](plugins.md#sections-in-addons).
The settings service can read or write only the caller's declared controls. Losing `ui` or unloading
removes those controls. Hailstone queues changed values in `addon-settings.ini` under its data directory.
Player-installed add-ons keep their choices across characters and servers. Scripts and compiled plugins
have separate sections even with the same name. Server-supplied add-ons also have separate sections per
server profile. Narrowing a range clamps a saved value when the add-on declares it again.

## UI contributions

API 1.9 adds `hs.UI.contributions`. Packs can use `hs.UI.Supports("contributions", "List")` to detect the service.
`List(window)` returns plain records
for the window's current contributions. Each record has `owner`, `plugin`, `id`, `target`, `text`, `disabled` and
`action_label`. They are ordered by owner and then ID. An add-on's own Lua window can read its own contributions.
The pack draws these records at the anchors it supports. An empty `target` is the window's notice area.

Use stable target IDs for sections and controls. Show all applicable notices with their source. A control is
unavailable when any record for it sets `disabled`. Make the control non-interactive in this case and keep its
reasons and any actions usable. The setting value is still owned by the existing settings service. The client never
lists a disabling record for `setting:upscaler`, `setting:ui_name` or `setting:texture_pack` (the way out of an add-on
or a broken pack; docs/plugins.md "Adding to a pack's window"), so a pack need not guard them itself.

On an explicit action click, call `Activate(window, owner, id)`. The host resolves the current registration and
checks its owner's current permissions before dispatch. It returns false if the action is unavailable.

Stock Options uses `OptionsWindow` with a window notice area, `section:display`, `section:graphics` and
`setting:<id>` for supported option rows. Gamepad Options also presents `section:nameplates`. Modern presents
that section and the moved name setting targets in **Nameplate Manager → Standard Names**. Modern's
**Buff & Song Bar Manager → Standard Overlays** and **Chat Window Manager → Chat-wide settings** present the
moved buff, song and tell window setting targets. All of these managers read and activate those contributions
under the existing `OptionsWindow` ID. Future presenters can use the same API with their own window and target IDs.
See [plugin windows](plugins.md#adding-to-a-packs-window) for
registration APIs.

## Owned method hooks

API 1.3 adds `hs.UI.hooks.Register(method, phase, callback[, options])`, `Remove(handle)` and `List([method])` within
the UI VM.

- `method` is the canonical name without `hs.UI.` (`"character.Gauge"`).
- Register returns an opaque handle, or nil when the method, permissions or budget refuse; registry refusals add a
  reason, an outer permission gate may return nil alone. Remove returns a boolean.
- List returns the caller's own records (handle, id, method, phase, priority, order, owner, enabled,
  passive, unavailableReason). A method query adds hookable, policy and reason.
- `API.Describe(module, member)` exposes hookable, hookPolicy and hookReason regardless of permissions.

Options: optional `id` (1..64 printable bytes) and integer `priority` (-1000..1000, default 0). Lower priorities run
first, then registration order. The same source, method, phase and id replaces a registration. A dispatch takes a
snapshot: new registrations start on the next call, removed ones stop at once.

In 1.27 a `before` or `after` observer may set `passive=true` to skip the default redraw of sibling
windows. Use this for observation only. If it publishes Lua state a cached window reads, call
`ui.Invalidate()` on change. Around hooks cannot opt out.

- `before(args)` gets a copied packed argument table (`args.n` keeps nil positions); returns and mutations are
  ignored.
- `after(results, args)` gets copied packed results and the original arguments; returns and mutations are ignored.
- `around(next, ...)` gets copied arguments and returns replacement results. It may call `next(...)` once to continue
  the chain to the original guarded method. `next` is synchronous: retaining, repeating, yielding or calling it as
  another owner cannot perform a later or duplicate action.

#### Hook order and errors

Before observers run first, then the around chain in priority order, then after observers on the resulting values.

- Original errors, nil or false payloads included, stay errors and are never retried.
- A failing observer is retired and leaves the call unchanged.
- A failing around hook uses its downstream result if `next` ran; otherwise the rest of the chain gets the original
  arguments.
- No error path repeats the original.

#### Hook data limits

Arguments and results must be acyclic plain data (nil, booleans, numbers, strings, tables with string/number keys and
no metatable): at most 64 values, 4096 nodes, 64 KiB of strings/keys and 16 table levels.

- Data past these limits bypasses observation and reaches the caller unchanged; an around callback that catches a
  result-limit error cannot conceal or truncate the original result. A budget skip does not retire the registration.
- Unmodified pass-through keeps the original table identities; modifications become new data.
- Without hooks, the original closure is called directly.

#### Hookable methods

The catalog opts in audited plain-data methods: character.Gauge, character.Label, character.Name, tasks.Open and
tasks.Revision. A capability mask alone never makes a method hookable. Pregame/account access, imports, add-on
management, owner-specific plugin services, one-shot requests and all other unaudited methods stay closed; enabling
more needs an argument/result and caller-guard audit (the UI_HOOK_POLICY annotations).

#### Hook permissions

Hook owners need UI, Read and Extend plus the method's permissions (existing policy bits, no new consent or SDK
fields).

- The original caller is checked before anything is exposed.
- Each callback runs with the intersection of the caller, the owner's captured ceiling and its live permissions.
- Source reload/removal, permission revocation, a closed VM or a destroyed host retires registrations.
- Root-UI callbacks need the root UI role, which no set of capability bits grants a plugin.
- Distinct add-on owners cannot trigger each other's callbacks.
- Native-owner callbacks also need all their live native authority within the effective ceiling.
- A narrower caller skips the callback without retiring it; List reports why.
- Kept aliases see current registrations while keeping their original guarded closure.

Limits: 128 registrations per VM, 16 per source, 16 per method. After 8 nested hooked calls, calls use the original
method. Hooks do not cross independent script/plugin Lua states.

## Trader item lookups

UI API 1.17 adds `hs.UI.inventory.LookupTraderItem(slot)`, the same lookup as Ctrl+Shift+left-click in the Trader window.
Pass a 0-based Trader slot index, matching the suffix in `BZR_BazaarSlot0`, `BZR_BazaarSlot1`, and so on.
The call requires `actions`. It returns true when it opens Bazaar Search and submits the clicked item's name
with the default filters. It returns false if Trader is closed, the slot has no current item, or a search is
already running. Wait for `hs.UI.windows.ChildState("BazaarSearchWnd", "BZR_QueryButton")` to report enabled
before reading the results in `BZR_ItemList` with `hs.UI.windows.ListInfo` and `hs.UI.windows.ListRow`.

## Network and rendering telemetry

UI API 1.18 adds `hs.UI.network.Stats()` for compact network meters. The seven return values, in order, are
`pingMs, incomingLossPct, jitterMs, fps, frameMs, sessionEpoch, networkSample`. Unavailable values are nil.

- Ping is the most recent measured round trip from a UDP send to its reliable acknowledgment or periodic
  session-stat reply. The local send buffer's wait is excluded.
  Jitter is smoothed absolute variation between successive RTTs from reliable acknowledgments and needs at least two.
- Incoming loss is the percentage of server datagrams missing on this session, estimated from the cumulative
  counters in the latest session-stat exchange. The zone's regular exchange runs every 30 seconds.
- FPS counts real frames successfully presented over a short sample. Frame time is the latest interval between
  those frames in milliseconds. Generated frames and the frequency of Lua HUD redraws do not affect the count.
- The opaque session epoch changes when the zone connection changes. The sample number changes on each new RTT.
  A history display can use the epoch to clear old data and the sample number to skip duplicate readings.

UI API 1.33 adds `idleMs, timeoutMs = hs.UI.network.SilenceMs()`. It returns the time since the last valid
zone datagram and the receive timeout, both in milliseconds. The timeout is zero if the timer is disabled
or a negotiated zone resume is underway with its own deadline. A received keepalive resets the elapsed time.
Sending packets, including retries, leaves it running.
The call returns nil outside an active zone session.

Use this clock to flag stale readings during a gap. Without a new server reply, `Stats()` still reports the
last measured ping and cumulative loss. Neither read sends requests. Network values are only available while
the zone connection is active.

## Chat speech settings

UI API 1.35 adds two `hs.UI.settings` calls for the built-in display packs. Add-ons and headless boxes
cannot read or change these settings. Disabled speech and the selected rules are independent.

- `SpeechText(key)` returns the current text, or nil when denied or unknown. `speech_channels` lists joined
  channels. Each of `speech_tell`, `speech_raid`, `speech_group`, `speech_guild`, `speech_say`, `speech_shout`,
  `speech_ooc`, `speech_auction` and `speech_custom` takes the suffix `_names`, `_include` or `_exclude`.
- `SetSpeechText(key, value)` requires `commands`. It edits a comma-separated list of up to 160 bytes and
  switches to Custom, or saves the current rules with `speech_save` and a name of up to 32 bytes. It returns
  no values. Invalid, unavailable or denied writes leave settings alone. Read the selected index with
  `Option("speech_preset")` and the names with `OptionChoices("speech_preset")`.

## Light tweaks

UI API 1.37 adds two `hs.UI.settings` calls for the player's own light tweaks. Both require `commands`.

- `ok, reason = SaveLightTweak(name)` keeps the light sliders as they are under `name`, in place of one of the
  player's with that name. When it cannot, `ok` is false and `reason` says why, in words for the player.
- `ok = RemoveLightTweak(name)` removes one of the player's. The sliders stay as they are.

`OptionChoices("light_tweaks")` lists Hailstone's, then the player's, then Custom. `Option("light_tweaks")` is the one
that shows, from 0, `SetOption` sets one, and `Option("light_tweaks_own")` is how many are the player's. In a window of
a box, the display keeps and removes them, so the list follows a few seconds later and `reason` covers the name alone.

## Keybinding diagnostics

UI API 1.34 adds four calls to `hs.UI.settings` for the bundled interfaces. All require `commands`.
The native editor owns the choices. Add-ons cannot read or apply them.

- `KeyDiagnosticCount()` gives the number of findings in the review, including pending ones.
- `KeyDiagnostics([into])` returns `character`, `revision`, `selected`, `remaining`, `pending` and `rows`.
  Pass the previous plain table back unchanged to avoid rebuilding the rows. Each row gives an opaque `id`,
  `kind` (`conflict` or `broken`), `title`, `reason`, `key`, `keyCode`, `bar`, `page`, `slot`, `gem`,
  `staged`, `edited`, `resolved` and `choices`. A choice gives `label`, `detail`, `primary`, `alternate`, `action`,
  `hint`, `gem`, `owns`, `primaryChanged` and `alternateChanged`. Key names reflect the draft. `owns` marks a
  current owner of the shared shortcut. A direct edit can resolve several rows or leave a conflict in place.
  `remaining` counts rows still to review. `pending` counts edited banks and staged row decisions.
  The review also gives `captureChoice` and `captureBank` (1 primary, 2 alternate, both fields 0 when idle),
  `captureMessage` for rejected keys, and `captureKey` and `conflicts` (action labels) while awaiting a decision.
- `KeyDiagnosticTarget()` returns bar, page, slot and gem for a selected broken link, otherwise no values.
  Locations and indices start at 1, with 0 for no location or selection.
- `KeyDiagnosticAction(op[, row, choice, revision])` returns nil on success or an error message.
  Use the displayed revision with `select` (choice 0) and `stage` (choice index, 0 to keep, −1 to undo).
  With the same row, choice and revision, use `capturePrimary`, `captureAlternate`, `clearPrimary` or
  `clearAlternate` on a conflict. Read the review every frame during capture. Send `move`, `share` or
  `cancelCapture` with the selected row, captured choice and latest revision to answer a collision.
  `cancelCapture` also stops waiting for a key. `apply`, `revert` and `rescan` take no indices.
  Closing the window discards pending choices.

## Camera fading options

Use `hs.UI.settings.Option(name)` and `hs.UI.settings.SetOption(name, value)` to read and change the
character's camera obstruction settings. A switch uses 1 for on and 0 for off.

| Option | Default | What it controls |
| --- | --- | --- |
| `camera_fade_enabled` | 1 | Turns fading on or off while keeping the other choices. |
| `camera_fade_equipment` | 0 | Individual weapons, shields and attached helmets that block the view. |
| `camera_fade_self` | 1 | Your character and gear together when the third-person camera gets close. |
| `camera_fade_allies` | 0 | Other players in your group or raid. |
| `camera_fade_pets` | 0 | Pets and mercenaries belonging to you or your group or raid. |
| `camera_fade_minimum` | 15 | Minimum opacity, clamped to 5–80 percent. The player keeps 5 percentage points more and allies and companions keep 10 more. |

Each option is saved under `camera.fade_*` in the character's `hailstone.ini`. For example,
`camera_fade_equipment` sets `camera.fade_equipment`.

## Chat bubble settings

UI API 1.19 adds `hs.UI.chat.BubbleSettings([revision[, into]])` and
`hs.UI.chat.SetBubbleSetting(key, value)`. The reader returns the current revision and, when it differs from the
argument, a settings record. Pass a retained plain table as `into` to reuse it. The writer requires `commands`
and an active character layout. It returns false for unknown keys, out-of-range values, or values of the wrong type.

- Boolean keys include `enabled`, `channelSay`, `channelGroup`, `channelGuild`, `channelRaid`, `channelShout`,
  `channelTell`, `channelEmote`, `channelOOC`, `own`, `players`, `npcs`, `pets`, `showName`, `showBadge`, `tail`,
  `los` and `combat`.
  The default sources are `channelSay`, `own`, and `players`. Set `npcs` to opt into attributed nearby NPC dialogue
  on the Say channel. Pet speech uses `pets`.
- Numeric keys include `size` and `width` (pixels), `opacity` (percent), `lines`, `offset` (pixels), `duration` and
  `fade` (seconds), `distance` (world units), and `limit`. The three colors (`background`, `textColor`, `border`)
  are RGB integers. `lines` ranges from 2 to 6 and `limit` ranges from 1 to 10. Both default to 4.
- Choice keys include `preset` (`classic`, `color`, `contrast`, `custom`), `colorMode` (`neutral`, `channel`,
  `class`), `longMode` (`expand`, `wrap`, `clip`), `stack` (`replace`, `stack`), and `overlap` (`shift`, `hide`).
  Applying a preset changes its appearance fields together. Editing one of those fields selects Custom.

## Target distance

UI API 1.21 adds `hs.UI.session.TargetDistance()` (flat `hs.TargetDistance`): the distance from the player to the
current target in world units (feet), as the client's own range and interaction checks measure it (the original's
`CDisplay::PlayerDistance`, 3D, from the player's own position). It returns nil with no target, before the
player's spawn exists and out of game. A cached HUD draws a window that reads it again when the player or the
target moves (it is a motion read), not when other spawns move.

## Achievement tracking

The passive `hs.UI.achievements.Tracked(ids[, revision[, expanded]])` (flat `hs.AchievementTracked`) was added in
UI API 1.22. The optional expansion map is available from 1.26.
Pass an array of stable unsigned 32-bit achievement IDs. It returns an opaque revision string and rows in the input
order, with hidden or unavailable IDs omitted. For unchanged IDs, pass back the revision to reuse the last rows
when the second result is nil. Pass nil for the revision when the IDs or expansion choices change. Outside a character
session it returns nil.

Each row has `id`, `name`, `status`, `catalog_token` and the current zero-based `definition_index`. The token
and index can open the detail with `achievements.Open`. A completed row carries only those fields so the client
can retire the pin. Other rows include `done` and `total` for known objective satisfaction, `objective_total` for
all counted objectives, and up to three unfinished `objectives` in browser order. Each preview objective has
`text` and, when the count and goal are available, exact decimal strings `count` and `goal`. The read uses the
player's own state even when a chat link or comparison is open.

The `expanded` table maps achievement IDs to booleans. For example,
`Tracked({42, 73}, nil, {[42] = true})` returns all counted objectives for 42 and the unfinished preview for 73.
An expanded objective also has a boolean `done` from the server's satisfaction flag. The count alone never sets
that flag. Repeated IDs share their expanded row within one result. Changing the view sends no request and
leaves the selected achievement alone.

## Augment finder and optimizer

UI API 1.39 adds these `hs.UI.inventory` methods. Lists and item references are one-based. An index of
zero denotes an empty socket or no source. Stat arrays are in AC, HP, mana order.

- `AugmentRevision()` returns a snapshot revision and a separate request counter (both zero outside
  play). Refresh on either change. Discard pins and plans on a revision change.
- `AugmentItems()` returns `{session, revision, target, query?, bankLive, bankSeen, wornCount, sockets, augments}`
  in play. The session changes on logout or character change. Never carry a checklist across sessions.
  The bank flags indicate a live view and the existence of a saved copy respectively.
  `target` is the requested socket or zero. `query` requests a name search. The first `wornCount` sockets
  belong to stat-bearing equipment (through Power Source). Sockets have `host, location, icon, number, type, current, worn, stale`.
  Augments have `id, name, icon, quantity, location, host, source, distiller, stats, bank, stale`. The distiller
  is its required item ID for removal or zero. `source` identifies the socket of an installed augment.
- `AugmentMatches(revision, socket [, filter, sort, query])` returns matching rows
  `{augment, change, distillers}` and counts for all, loose and socketed matches. Filter 1, 2 or 3
  selects one of those groups. Sort 1, 2 or 3 picks the stat, descending. Both default to 1. A zero
  socket searches by name across all locations with no proposed stat change. Each location has one
  row. The counts include all units in a stack.
- `AugmentPlan(revision, goal, bank, removals, pins)` starts or polls a background plan. Goal 1, 2 or 3
  selects a stat. The boolean `bank` includes both banks. Removals 1, 2 or 3 permit any removal, only
  distiller-free removals or none. Map worn socket indices to desired augment indices or zero for empty.
  Pins and proposals may use a loose stack's index up to its `quantity` times.
  Poll the same arguments while pending, requesting a redraw. A changed request supersedes it. The
  result has `valid, approximate, before, after, proposed, remove, withdrawals, distillers, steps`.
  `proposed` follows worn socket order. `remove` lists augment indices. Steps have `label, location, icon`.
  A conflicting plan has `valid=false`. No inventory actions are performed.
- `OpenAugments([query])` (commands) opens the full list. `InspectAugment(revision, index)` (actions)
  opens an item display. Both return success, false if unavailable and nil if denied. Stale revisions
  cannot inspect a replacement. Snapshot, match and plan reads return no result when unavailable,
  pending or out of date.

## Previewing a bulk action

UI API 1.28 adds a fourth argument to `hs.UI.inventory.BulkItems` (also `hs.BulkItems`). With both flags true,
`count, err, plan = API.inventory.BulkItems(mode, places, true, true)` returns the eligible place keys, in job
order, for `sell`, `tribute`, `withdraw` or `destroy`. A selected bank bag includes its contents in one move.
This preview starts no job. Check `err` even for a nonempty plan, since the action may require an open merchant,
bank or tribute master. Outside the game the plan is empty with an error. The actions permission still applies.

The three-argument dry run still returns only a count and possible error. The real action still uses the third
result to report a pending confirmation. On older hosts the preview lacks a plan, so check the version or verify
that the third result is a table before displaying the item list.

## Shared Sell marks

UI API 1.23 moves the Sell marks (what the merchant's Sell marked sells, `hs.SellJunk`) into the client, as the Keep
marks are, so the Modern and gamepad packs share them. They are kept per character in `sell_items.txt`
(`net/sell_items.h`, docs/layout.md). In `hs.UI.inventory` (flat names alike):

- `ItemSellMarked(id)`: whether the item is marked Sell.
- `SellMarkedItems()`: every marked item id, in id order.
- `SetItemSellMarked(id, name, on)` and `SetItemsSellMarked({{id=..., name=...}, ...}, on)` (up to 4096, validated
  whole first; `name` is optional and only for a person reading the file): they mark or unmark every copy. They return
  true when the marks are kept for a character, false before one is in the world (the marks then last the session
  only). A kept item is not marked Sell, and marking an item Keep takes its Sell mark off. Both need the actions
  capability.
- `ItemsRevision()` returns a third counter, the Sell marks', for a window's cache of them.

The two reads are game reads of state no hit point update changes, so a cached HUD keeps a window that reads them
until a mark changes. Before 1.23 each pack kept its Sell marks in its own settings (`items.<name>.junk`); each pack
now folds that key into the client's marks the first time it reads them for a character and then empties it.

## Players to reply to

UI API 1.24 adds `hs.UI.chat.ReplyNames()` (flat `hs.ChatReplyNames`): the players who told you last, newest first
(at most 50), the names the chat window's Reply to... menu lists, as a new array of strings; `{}` with no connection.
A name from another server keeps its leading `[`, as the menu shows it. Unlike `CycleReply` it is a read: the
reply keys' place in the list stays where it was. A cached HUD draws a window that reads it again when a chat line
or another packet arrives (a game read of the chat and the other area), not on hit point updates.

## Adding a new client feature

1. Implement its authoritative model and public Lua binding in the client, with tests. Server-specific
   implementations stay in their add-ons.
2. Register the binding in its registrar, then add its module, member and capability declaration to
   `src/app/lua_ui_api.inc`, sorted by module and member.
3. Document arguments, results, state transitions and unavailable/denied results. Regenerate the reference with
   `python tools/gen_ui_api_docs.py` and the test fixture with `python tools/migrate_ui_api.py --mock-adapter`.
4. Any interface can then call `API.<module>.<Member>(...)` or check `API.Supports`, with no adapter.

The catalog owns capability metadata and public names; registration rejects missing, unlisted, duplicate or mistyped
entries, and tests check the descriptor against the registered functions, constants and gates.

Aliases are published **after** capability gates and cache-invalidation wrappers are installed. Never register a raw C
function again as an alias: that can bypass its wrapper or split shared state. Aliases keep the original closure,
upvalues and caller scope.

A new method does not design its screen: UI authors choose the presentation, and pack inheritance supplies the base
interface's until a derived one overrides it.

## Starting another UI

Create `ui/my-interface/ui.ini` in the Hailstone folder ([layout](layout.md)), or ship the interface as a UI add-on
([add-ons](addons.md#ui-packs)):

```ini
name=My Interface
description=My presentation over the shared Hailstone UI API.
base=modern
ui_api=1.27
input=mouse
```

`ui_api` is optional. Starting in 1.27 the host requires the same major and at least the requested
minor. An incompatible base makes derived packs unavailable too. Check `interfaces.Status()` for
the selected and effective packs and the reason for fallback. Existing packs without a requirement
keep working. Set `min_client` on a managed add-on as well, since older clients ignore this key.

An optional `base=modern` or `base=gamepad` inherits windows and helper libraries.

- A top-level Lua file of the same relative name replaces that window; a helper such as `lib/theme.lua` can be
  overridden too.
- The derived pack's files win, the rest come from its base chain; removing an override restores the inherited file.
- Settings stay the selected interface's.
- Cycles, invalid parents and chains longer than 32 packs are rejected.
- Base folders must stay within approved roots: the installed `ui/` tree, or an installed UI add-on's
  `ui-addons/<addon>/ui/` tree in the data folder.
- Within a managed bundle, unqualified bases resolve locally before built-ins; `builtin:modern` or
  `addon.<addon>.<pack>` are explicit.
- Descriptors with an unsupported runtime stay visible as unavailable when their base chain is valid. Only Lua is
  supported.

A helper can decorate its inherited version through `API.interfaces.LoadBase(relativeLuaFile)`: `lib/theme.lua` can
import the base theme, wrap its drawing functions and return it, and inherited presenters (later client additions
included) get the decorated helper through their usual `dofile("lib/theme.lua")`.

```lua
local API = hs.UI
local theme = API.interfaces.LoadBase("lib/theme.lua")
-- Decorate the inherited drawing functions here.
return theme
```

The import searches only approved bases, starting after the caller's pack (a selected-pack helper starts at its
nearest base), so chained helpers never import themselves.

- All return values, nil positions included, are kept.
- Files run as text in the current UI VM, with the caller's environment, capabilities and presenter ownership.
- Plugin callers keep their own globals and permissions and cannot select another plugin's folder.
- Kept imports stop working when their owner is removed.
- Absolute paths, traversal, escaped links, selected-root files and recursive imports are refused.
- Errors clear import state before propagating.

Shared presentation modules can live under `<Hailstone data>/ui-data/<stable interface ID>/`.
`API.interfaces.LoadData(relativeLuaFile[, baseOnly])` runs a text Lua module there and returns all its values,
searching the selected interface's data, then its approved bases in order (true skips the selected ID). A sparse
derived interface thus inherits a base's data without copying it.

These roots hold shared, non-secret material such as styles and layouts, apart from credentials, private settings and
plugin folders.

- Modules keep the caller's environment, capability checks, owner lifetime and presenter ownership.
- `LoadBase`'s path, text-only, recursion and protected-error rules apply, including escaped data folders.
- An ID directory cannot redirect to another ID, even inside the data root.
- `LoadData` interprets no schema and writes nothing.
- A cached returned table needs an interface/window reload after an edit.
- Core updates keep `ui-data/`; add-on updates and removal leave it for a future reinstall.

The registry refreshes about once a second and after add-on manager changes.

- A changed `ui.ini` resolves metadata and the base chain again, and queues a reload if the active interface changed.
- Top-level window additions and replacements follow the usual script scan.
- Manual helper-only edits need a window or full UI reload, since scripts keep the helper functions they loaded.
- Package updates compare the content generations of the selected bundle and its bases, so helper-only updates
  reload even with `ui.ini` unchanged.
- A derived window that replaces a whole base file owns later changes to that window.

The example under [sdk/ui/example](../sdk/ui/example/) overrides only the player window and keeps Modern's others. It
is a starting point, not an installed interface choice.

Each pack keeps its own presentation helpers (Modern's HUD/widgets, Gamepad's navigation/window helpers) over the same
`hs.UI` methods. Inheritance reuses them through approved roots; `dofile` cannot escape those roots through `..`,
links or sibling folders.

## Migration and checks

```sh
python tools/migrate_ui_api.py --pack modern --pack gamepad --check
python tools/migrate_ui_api.py --mock-adapter --check
python tools/gen_ui_api_docs.py --check
```

The migration tool reads the same catalog and changes Lua code tokens, leaving comments and strings alone. Unknown
APIs need a deliberate review; it never fakes support for a missing binding.

Run the whole test suite after UI changes. The Lua/ImGui pack tests run Modern and Gamepad against the host API;
contract tests check closure identity, discovery, denied actions and caller/lifetime limits. Fixture adapters belong
in tests only, never as production fallbacks.
