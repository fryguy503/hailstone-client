-- The modern UI's windows: borderless HUD frames that draw their own panels, tied to the game window they replace.
--
--   local hud = dofile("lib/hud.lua")
--   ui.window("Player", function()
--     hud.Window("PlayerWindow", "Player", {
--       size = function(s) return 300, 86 end,                         -- design pixels (times s on screen)
--     }, function(x, y, w, h, s) ... end)                              -- draws into that screen rectangle
--   end)
--
-- Until the player moves a frame it sits where the default layout (lib/layout.lua) puts it for this screen, among
-- the frames shown now; a frame that layout does not know gives its own opts.place.
--
-- The game decides whether a window is shown (hs.ReplaceWindow: its keys, /commands and close buttons work as
-- they do for the stock window). Places are the modern UI's own (ui/settings/modern.txt, hud.pos.<window>), not
-- the character's UI ini, so switching back to Classic finds the stock layout untouched.
--
-- Moving and sizing, with no title bar: drag a frame by any spot that is not a button, slot or bar (or anywhere
-- with Alt held); a frame that can change size (the chat) does so from its right and bottom edges and its
-- bottom-right corner. The scale is the right-click menu's.
-- "Lock" (one frame, or all of them) stops both. Layout mode (the right-click menu) also shows the frames that
-- hide while empty (target, group, extended targets, buffs), outlined, so they can be placed too. "Snap to grid"
-- (lib/snap.lua) lines up the frames and dialogs a drag places. A window that can be closed has "Close with Esc" in
-- its right-click menu (lib/escape.lua; some windows have it ticked from the start).

local API = hs.UI
local T = dofile("lib/theme.lua")
local style = dofile("lib/style.lua")
local snap = dofile("lib/snap.lua")
local esc = dofile("lib/escape.lua")
local hud = { T = T }

-- Shared by every window script (each dofile makes its own copy of this file).
modern = modern or { windows = {}, resetAll = false }
local shared = modern
shared.managedRects = shared.managedRects or {}

local Setting = T.Setting -- (ui.GetSetting, read once a frame: lib/theme.lua)

-- A saved "a,b" setting's two parts (a size, a place), kept by the raw text so a window's frame does not take the
-- string apart again each frame. (Emptied when it grows: a drag makes a new place a frame.)
local SIZE, POS = "([%d.]+),([%d.]+)", "(-?[%d.]+),(-?[%d.]+)"
local pairCache, pairCount = { [SIZE] = {}, [POS] = {} }, 0
local function settingPair(raw, pattern)
  local byRaw = pairCache[pattern]
  local m = byRaw[raw]
  if not m then
    if pairCount >= 512 then
      for _, t in pairs(pairCache) do for r in pairs(t) do t[r] = nil end end
      pairCount = 0
    end
    local a, b = raw:match(pattern)
    m = { a or false, b or false }
    byRaw[raw] = m
    pairCount = pairCount + 1
  end
  return m[1] or nil, m[2] or nil
end

local function num(key, default)
  local v = tonumber(Setting(key))
  if v == nil then return default end
  return v
end

-- A window's setting keys, made once (window -> { scale = "hud.scale.<window>", ... }).
shared.keys = shared.keys or {}
local function keysOf(window)
  local k = shared.keys[window]
  if not k then
    k = { scale = "hud.scale." .. window, alpha = "hud.alpha." .. window, pos = "hud.pos." .. window,
      size = "hud.size." .. window, lock = "hud.lock." .. window, fades = "hud.fades." .. window,
      rolled = "hud.rolled." .. window,
      test = "test.pos." .. window, id = "###modern." .. window }
    shared.keys[window] = k
  end
  return k
end

-- A window's ImGui name: its title and its key (made again only when the title changes).
local function windowName(k, title)
  if k.title ~= title then k.title, k.name = title, title .. k.id end
  return k.name
end

-- Layout mode (the setting kept its first name)
function hud.Unlocked() return Setting("hud.unlocked") == "1" end
function hud.SetUnlocked(on) ui.SetSetting("hud.unlocked", on and "1" or "0") end
function hud.Scale() return num("hud.scale", 1.0) end
function hud.Locked(window)
  return Setting("hud.locked") == "1" or Setting(keysOf(window).lock) == "1"
end

-- Whether a frame is rolled up (only its title bar is drawn) and how to roll it (hud.rolled.<window>, kept until it
-- is expanded, closing and opening the frame again included).
function hud.Rolled(window) return Setting(keysOf(window).rolled) == "1" end
function hud.SetRolled(window, on) ui.SetSetting(keysOf(window).rolled, on and "1" or "") end

-- The scale a window draws at: the display's UI scale (the EQ fonts already carry it), the HUD scale and the
-- window's own.
function hud.WindowScale(window)
  return (ui.GetIO().uiScale or 1) * hud.Scale() * num(keysOf(window).scale, 1.0)
end

-- Whether the game shows `screen` this frame: the one place hud.Window and hud.Dialog ask. Asking also takes the
-- game window over (its keys, /commands and close buttons work as the stock window's do, and the stock window is
-- not drawn). It may also return where the stock window sits (hud.Dialog asks hs.ReplaceWindow when it does not).
local function gameShown(screen) return API.windows.Shown(screen) end

-- The default layout (lib/layout.lua) over the frames up in the last frames: window -> { w, h, name, fit, rolled }
-- in shared.frames, the solve kept for as long as nothing it was worked out from changes: a frame
-- shows or changes size (noteFrame), one it placed is not up for more than 2 frames (its room is given back), the
-- screen's size or the HUD's scale changes.
-- Whether a frame is up is ImGui's (ui.WindowUp), not a stamp the frame sets as it draws: a cached HUD keeps a frame
-- whose inputs did not change without running it (docs/dev-ui.md "Kept windows"), and the frame is still up then.
-- A solve that moves the frames tells every window (ui.Invalidate), so kept frames draw at their new places.
local defaults = dofile("lib/layout.lua")
shared.frames = shared.frames or {}
-- Frames share screen space, but each owner can have a different HUD scale. Comparing one owner's
-- rectangles with another's would invalidate the HUD every time the two draw in turn.
shared.layouts = shared.layouts or {}
shared.geometry = shared.geometry or 0
-- (An entry noted before its window's name was, by an older copy of this file in the same Lua state: not up.)
local function up(name, frames) return type(name) == "string" and ui.WindowUp(name, frames) end

local function noteFrame(key, w, h, fit, rolled, name)
  local f = shared.frames[key]
  local seen = f ~= nil and up(f.name, 2)
  if not seen or f.w ~= w or f.h ~= h or f.fit ~= fit or f.rolled ~= rolled then
    shared.geometry = shared.geometry + 1
  end
  if not f then
    f = {}
    shared.frames[key] = f
  end
  if not seen then f.showing = true end -- (up from now: its Begin comes after this, frameUp)
  f.w, f.h, f.name, f.fit, f.rolled = w, h, name, fit, rolled
end

-- A frame is up from when it is noted (before its first Begin) for as long as ImGui has it up.
local function frameUp(f)
  if f.showing then
    if up(f.name, 2) then f.showing = nil end
    return true
  end
  return up(f.name, 2)
end

local function sameRects(a, b)
  if not a or not b then return false end
  for k, r in pairs(a) do
    local o = b[k]
    if type(r) == "table" then
      if type(o) ~= "table" or o.x ~= r.x or o.y ~= r.y or o.w ~= r.w or o.h ~= r.h then return false end
    elseif o ~= r then
      return false
    end
  end
  for k in pairs(b) do if a[k] == nil then return false end end
  return true
end

-- The default layout's rectangles on this screen (layout.Solve), and its trayRoom.
function hud.Layout()
  local io = ui.GetIO()
  local s = (io.uiScale or 1) * hud.Scale()
  local _, owner = ui.StateRevision(true)
  local c = shared.layouts[owner or ""]
  if c and c.geometry == shared.geometry and c.W == io.width and c.H == io.height and c.s == s then
    local live = true
    for _, f in pairs(c.frames) do -- (the frames' own tables, kept up to date by noteFrame)
      if not frameUp(f) then
        live = false
        break
      end
    end
    if live then return c.rects end
  end
  local frames = {}
  for k, f in pairs(shared.frames) do
    if frameUp(f) then frames[k] = f end
  end
  local rects = defaults.Solve(io.width, io.height, s, frames)
  -- An owner's first frame can move windows already placed by the pack earlier in this paint.
  local previous = c and c.rects or shared.solvedRects
  if previous and not sameRects(rects, previous) then ui.Invalidate() end
  shared.layouts[owner or ""] = { geometry = shared.geometry, W = io.width, H = io.height, s = s,
                                  frames = frames, rects = rects }
  shared.solvedRects = rects
  return rects
end

local pending = {} -- window -> "reset": back to the default place next frame
-- window -> whether the game had it shown last frame, and whether the player opened it (hidden, then shown: a window
-- key or menu entry) since: an opened frame is drawn even when its hideWhen says there is nothing to show
local wasShown, opened = {}, {}

-- window -> the frame as drawn this frame (its place, size, the screen's size, whether it is locked) and whether it
-- moved; kept from frame to frame. current: the frame being drawn (for hud.DragItem); pressMoved: whether this press
-- has moved it.
local frameStates = {}
local current = nil
local pressMoved = false
local dialogResizes = {}

local function dialogExtent(key, id, origin, size, coord, minSize, scale, screen, grid)
  local byId = dialogResizes[key]
  if not byId then byId = {}; dialogResizes[key] = byId end
  local drag = byId[id]
  if not drag then drag = { coord = coord, size = size }; byId[id] = drag end
  return snap.Extent(origin, drag.size, coord - drag.coord, minSize, scale, screen, grid)
end

local function endDialogResize(key, id)
  local byId = dialogResizes[key]
  if byId then byId[id] = nil end
end

-- window -> where the drag has taken it before snapping ({ x, y }), while one goes on with the grid on: each
-- frame's mouse move is too small to reach the next grid line on its own
local drags = {}
local managedReference, managedFallback = {}, { anchor = "Default layout" }

local function managedPlace(id, x, y, w, h, s, W, H, retained)
  local manager = shared.unitFrames
  local pose = id and manager and manager.Position(id)
  if not pose then return x, y end
  -- The frame it is attached to while that frame is up (drawn or kept: ui.WindowUp), else an add-on's published one.
  local r = shared.managedRects[pose.attach]
  local attached = r ~= nil and up(r.name, 1)
  if not attached and ui.managed_frame_rect then
    local rx, ry, rw, rh = ui.managed_frame_rect(pose.attach)
    if rx then
      r = managedReference
      r.x, r.y, r.w, r.h, r.screen = rx, ry, rw, rh, false
      attached = true
    end
  end
  if not attached and retained and retained.x and retained.y and retained.w and retained.h then
    r, attached = retained, true
  end
  if pose.attach == "Screen" then
    local default = pose.anchor == "Default layout"
    r = managedReference
    r.x, r.y, r.w, r.h, r.screen = default and x or 0, default and y or 0, W, H, true
  elseif not attached then
    r = managedReference
    r.x, r.y, r.w, r.h, r.screen = x, y, W, H, true
    managedFallback.x, managedFallback.y = pose.x, pose.y
    local px, py = manager.AnchorPosition(managedFallback, w, h, s, r)
    return px, py, pose
  end
  local px, py = manager.AnchorPosition(pose, w, h, s, r)
  return px, py, pose
end

-- A managed frame's rectangle for the frames attached to it; when it moves, they draw again (ui.Invalidate), kept or not.
local function noteManagedRect(id, x, y, w, h, name)
  if not id then return end
  local r = shared.managedRects[id]
  if not r then
    r = {}
    shared.managedRects[id] = r
  end
  if r.x ~= x or r.y ~= y or r.w ~= w or r.h ~= h then ui.Invalidate() end
  r.x, r.y, r.w, r.h, r.name = x, y, w, h, name
  if ui.managed_frame_publish_rect then ui.managed_frame_publish_rect(id, x, y, w, h) end
end

-- Moves frame st (a frameStates entry) by dx, dy: its hud.pos setting, on the grid when snapping.
local function moveGrid(st)
  if st.pose and not st.pose.snap then return nil end
  if st.moveOpts.moveGrid then return st.moveOpts.moveGrid() end
  return snap.Grid()
end

local function onScreen(pos, size, screen)
  return math.max(0, math.min(pos, screen - size))
end

local function writePosition(st, x, y)
  if st.moveOpts.onMove and st.moveOpts.onMove(x, y, st.W, st.H, st.w, st.h) then return end
  if st.pose then
    -- The anchor can put a frame beyond the screen. Convert the visible drag target back to an
    -- offset from that anchor, leaving a saved offset alone on an axis the player did not move.
    local ox, oy = st.pose.x, st.pose.y
    if x ~= st.x then ox = ox + (x - st.placedX) / st.scale end
    if y ~= st.y then oy = oy + (y - st.placedY) / st.scale end
    shared.unitFrames.Move(st.managed, ox, oy)
    return
  end
  ui.SetSetting(st.keys.pos, string.format("%d,%d", math.floor(x + 0.5), math.floor(y + 0.5)))
end

local function moveBy(st, dx, dy)
  st.moving = true
  if dx == 0 and dy == 0 then return end
  local key = st.key
  local g = moveGrid(st)
  if not g and not st.pose then
    drags[key] = nil
    writePosition(st, st.x + dx, st.y + dy)
    return
  end
  -- A managed frame's offset is whole design pixels (lib/unit_frames.lua F.Move): it moves from the drag's running
  -- total, or a slow drag at a large UI scale, under a design pixel a frame, would never move it.
  local d = drags[key] or { x = st.x, y = st.y }
  d.x, d.y = d.x + dx, d.y + dy
  drags[key] = d
  if st.pose then
    -- A reversal at an edge should move immediately, even on the same press.
    d.x, d.y = onScreen(d.x, st.w, st.W), onScreen(d.y, st.h, st.H)
  end
  local x, y = d.x, d.y
  if g then
    x, y = snap.Axis(x, st.w, st.W, g), snap.Axis(y, st.h, st.H, g)
  end
  if st.pose then
    if dx == 0 then x = st.x end
    if dy == 0 then y = st.y end
  end
  writePosition(st, x, y)
end

-- After a piece's hit box (T.Hit) on a frame whose pieces cover it (group cards, the menu button): dragging the
-- piece moves the frame. True while this press has moved it (the piece's click is then not a click).
function hud.DragItem()
  -- (the button read only while a press moved: a cached HUD draws the windows that read a button again when it goes
  -- down or up over the world, and keeps the others)
  if pressMoved and not ui.IsMouseDown(ui.Mouse.Left) and not ui.IsMouseReleased(ui.Mouse.Left) then pressMoved = false end
  if not current or current.locked then return pressMoved end
  if ui.IsItemActive() and ui.IsMouseDragging(ui.Mouse.Left) then
    local io = ui.GetIO()
    moveBy(current, io.mouseDX, io.mouseDY)
    pressMoved = true
  end
  return pressMoved
end

-- The Options window's window sliders (the UI ini's [Main] GlobalAlpha, GlobalFadeToAlpha, GlobalFadeDelay,
-- GlobalFadeDuration: CXWndManager::SetGlobal*), read again for every script once something may have changed them
-- (ui.StateRevision: a UI ini write is a script action): alphas 0..1, times in seconds.
shared.fadeGlobals = shared.fadeGlobals or { revision = -1 }
local globals = shared.fadeGlobals
local function ini(key, default) return tonumber(API.settings.UiIni("Main", key) or "") or default end
local function fadeSettings()
  local revision = ui.StateRevision()
  if globals.revision ~= revision then
    globals.revision = revision
    globals.alpha = math.max(0, math.min(255, ini("GlobalAlpha", 255))) / 255
    globals.to = math.max(0, math.min(255, ini("GlobalFadeToAlpha", 128))) / 255
    globals.delay = math.max(0, ini("GlobalFadeDelay", 2000)) / 1000
    globals.duration = math.max(0, ini("GlobalFadeDuration", 500)) / 1000
  end
  return globals
end

-- Windows normally keep their own transition. Linked bars share a transition,
-- but each still reports hover from inside its own window.
local fades = {}
local hotbars
local function contextActive(c)
  if not (c.fadeCombat or c.fadePet or c.fadeTarget) then return false end
  hotbars = hotbars or dofile("lib/hotbar_layout.lua")
  local ctx = hotbars.context()
  return (c.fadeCombat and (ctx.combat or ctx.autoAttack or ctx.autoFire))
      or (c.fadePet and ctx.pet) or (c.fadeTarget and ctx.target)
end

-- Earlier bars have already drawn. Invalidate them and ask any later bars
-- that still receive this frame's old alpha to draw again as well.
local function wakeGroup(group)
  if group.pending then return end
  group.pending = true
  ui.Invalidate()
end

-- For controls whose contents are first known in the body, after Begin has taken the frame's alpha.
function hud.FadeChanged(key)
  local f = fades[key]
  f = f and (f.group or f)
  if f and f.onChange then
    if f.members then wakeGroup(f) end
    f.changed = true
    ui.RedrawIn(0)
  end
end

function hud.ForgetFade(key)
  local f = fades[key]
  if f and f.group then
    local group = f.group
    group.members[key] = nil
    if f.hovered then wakeGroup(group) end
    if not next(group.members) then
      group.from, group.to = 1, 1
      group.since, group.over, group.held, group.changed = nil, nil, nil, nil
    end
  end
  fades[key] = nil
end

-- A state stays active until it ends. A change is a pulse. Both get the full hold after fading back in.
local function transition(f, peak, idle, duration, delay, fade, c, opts)
  local target = peak
  local now
  if fade then
    f.onHover = not c or c.fadeHover
    f.onChange = c and c.fadeChange
    local held = (f.onHover and f.hovered) or (c and (opts.fadeActive or contextActive(c)))
    local pulse = f.onChange and (opts.fadeChanged or f.changed)
    if held or f.held or pulse or not f.over then
      now = ui.Clock()
      f.over = now
      if f.to ~= target then f.over = now + duration
      elseif f.since then f.over = math.max(now, f.since + duration) end
    end
    f.held, f.changed = held, false
    if not held then
      now = now or ui.Clock()
      local left = f.over + delay - now
      if left > 0 then ui.RedrawIn(left)
      elseif not pulse then target = idle
      else ui.RedrawIn(0) end
    end
  else
    f.over, f.held, f.hovered, f.changed, f.onHover, f.onChange = nil, nil, nil, nil, nil, nil
  end
  if target == f.to and not f.since then return f.to end
  now = now or ui.Clock()
  local t = (f.since and duration > 0) and math.min(1, (now - f.since) / duration) or 1
  local current = f.from + (f.to - f.from) * t
  if target ~= f.to then
    f.from, f.to, f.since = current, target, now
    if duration == 0 then current, f.since = target, nil end
  elseif t >= 1 then
    f.since = nil -- eased all the way: settled
  end
  if f.since then ui.RedrawIn(0) end
  return current
end

-- A bar can report a change after earlier bars have drawn. Sample the group
-- once per frame, carrying its next redraw deadline to every cached bar.
function hud.NewFadeGroup()
  local group = { members = {}, from = 1, to = 1 }
  function group.advance()
    group.pending, group.hovered = false, false
    for _, member in pairs(group.members) do
      if member.hovered then group.hovered = true; break end
    end
    local c = group.config
    return transition(group, 1, 0, c.fadeDuration / 1000, c.fadeDelay / 1000, true, c, group)
  end
  return group
end

local function windowAlpha(key, k, layout, opts, managed)
  local appearance = opts.appearance
  if appearance and appearance.editing then hud.ForgetFade(key); return 1 end
  local g = fadeSettings()
  local opacity = managed and managed.opacity / 100 or (appearance and appearance.opacity) or num(k.alpha, 1.0)
  local c = opts.idleFade
  -- Keep the legacy frame-menu Fades setting until the player explicitly overrides it.
  if c and c.uiGlobal and Setting(k.fades) == "1" then c = nil end
  local group = (c and not layout and not opts.fadeActive and opts.fadeGroup) or nil
  local f = fades[key]
  if f and f.group ~= group then hud.ForgetFade(key); f = nil end
  if not f then
    f = { from = g.alpha, to = g.alpha, group = group }
    fades[key] = f
    if group then group.members[key] = f end
  end
  if group then
    group.config = c
    f.onHover = c.fadeHover
    local visible = ui.FrameShared(group, group.advance)
    if group.pending then ui.RedrawIn(0) end
    local idle = math.min(opacity, c.fadeOpacity / 100)
    return g.alpha * (idle + (opacity - idle) * visible)
  end
  local fade = appearance and appearance.fade
  if opts.fadeOff then fade = false
  elseif c then fade = true end
  if fade == nil then fade = Setting(k.fades) == "1" end
  local duration = opts.fadeOff and 0 or c and c.fadeDuration / 1000 or g.duration
  local delay = c and c.fadeDelay / 1000 or (appearance and appearance.fadeDelay) or g.delay
  local idle = c and c.fadeOpacity / 100 or (appearance and appearance.fadeOpacity)
  local target = idle and opacity > 0 and g.alpha * math.min(1, idle / opacity) or g.to
  return opacity * transition(f, g.alpha, target, duration, delay, fade and not layout, c, opts)
end

-- Ask inside the real window so a cached HUD can keep it until the mouse enters or leaves.
local function noteHover(key, clickThrough)
  local f = fades[key]
  if not f or not f.onHover then return end
  local over = ui.IsWindowHovered(ui.HoveredFlags.ChildWindows | ui.HoveredFlags.AllowWhenBlockedByActiveItem)
  if clickThrough then
    -- NoInputs windows never become ImGui's hovered window. A move over the
    -- world won't invalidate their cached draw, so sample just these areas.
    ui.RedrawIn(0.05)
    local x, y = ui.GetWindowPos()
    local w, h = ui.GetWindowSize()
    over = ui.IsMouseHoveringRect(x, y, x + w, y + h)
  end
  if over ~= f.hovered then
    if f.group and (over or f.hovered) then wakeGroup(f.group) end
    f.hovered = over
    if over or f.held then ui.RedrawIn(0) end
  end
end

-- (from its right-click menu, while open: the window stays in full view)
local function fadesMenuItem(key, opts)
  local f = fades[key]
  if f then (f.group or f).over = ui.Clock() end
  if opts.frameFade then opts.frameFade:menu(); return end
  local on = ui.GetSetting("hud.fades." .. key) == "1"
  if opts.fadeOff or (opts.idleFade and not (opts.idleFade.uiGlobal and on)) then
    ui.TextDisabled("Fades (set in manager)")
    return
  end
  if ui.MenuItem("Fades", on) then ui.SetSetting("hud.fades." .. key, on and "0" or "1") end
  if ui.IsItemHovered() then
    ui.SetTooltip("Fade to the Options window's Fade-to Transparency when the mouse leaves (Options > Interface > Windows)")
  end
end

local function menu(window, title, opts)
  ui.TextDisabled(title)
  ui.Separator()
  local own = ui.GetSetting("hud.lock." .. window) == "1"
  if opts.localLock then own = opts.localLock() end
  if ui.MenuItem(opts.lockLabel or "Lock this frame", own) then
    if opts.setLocalLock then opts.setLocalLock(not own)
    else ui.SetSetting("hud.lock." .. window, own and "0" or "1") end
  end
  local all = ui.GetSetting("hud.locked") == "1"
  if ui.MenuItem("Lock all frames", all) then ui.SetSetting("hud.locked", all and "0" or "1") end
  local layout = hud.Unlocked()
  if ui.MenuItem("Layout mode (show every frame)", layout) then hud.SetUnlocked(not layout) end
  snap.MenuItems()
  ui.Separator()
  ui.SetNextItemWidth(180)
  local v, changed = ui.SliderFloat("Scale##win", num("hud.scale." .. window, 1.0), 0.5, 2.5)
  if changed then ui.SetSetting("hud.scale." .. window, string.format("%.2f", v)) end
  ui.SetNextItemWidth(180)
  v, changed = ui.SliderFloat("Opacity##win", num("hud.alpha." .. window, 1.0), 0.15, 1.0)
  if changed then ui.SetSetting("hud.alpha." .. window, string.format("%.2f", v)) end
  fadesMenuItem(window, opts)
  if opts.menu then
    ui.Separator()
    opts.menu()
  end
  ui.Separator()
  if ui.MenuItem("Reset position") then
    if opts.onResetPosition then opts.onResetPosition() end
    pending[window] = "reset"
  end
  if ui.MenuItem("Reset size") then
    ui.SetSetting("hud.size." .. window, "")
    ui.SetSetting("hud.scale." .. window, "")
    if opts.onResetSize then opts.onResetSize() end
  end
  if opts.rollup then
    if hud.Rolled(window) then
      if ui.MenuItem("Expand") then hud.SetRolled(window, false) end
    elseif ui.MenuItem("Roll up") then hud.SetRolled(window, true) end
  end
  if opts.onClose then
    if ui.MenuItem("Close") then opts.onClose() end
  elseif opts.closable ~= false and opts.screen and ui.MenuItem("Close") then
    API.windows.Show(opts.screen, false)
  end
  if opts.onClose or (opts.closable ~= false and opts.screen) then esc.MenuItem(window) end
  if ui.BeginMenu("All frames") then
    ui.SetNextItemWidth(180)
    local hs, hc = ui.SliderFloat("HUD scale", hud.Scale(), 0.5, 2.5)
    if hc then ui.SetSetting("hud.scale", string.format("%.2f", hs)) end
    local mm = ui.GetSetting("hud.minimap") ~= "0"
    if ui.MenuItem("Minimap", mm) then ui.SetSetting("hud.minimap", mm and "0" or "1") end
    if ui.MenuItem("Reset every position") then shared.resetAll = ui.GetTime() end
    ui.EndMenu()
  end
  ui.Separator()
  ui.TextDisabled("Drag an empty spot, or Alt+drag, to move")
  if opts.resizable then
    if opts.resizeEdge == "left-bottom" then ui.TextDisabled("Drag the left or bottom edge or corner to resize")
    elseif opts.resizeEdge == "left" then ui.TextDisabled("Drag the left edge to resize")
    elseif opts.resizeEdge == "bottom" then ui.TextDisabled("Drag the bottom edge to resize")
    else ui.TextDisabled("Drag an edge or the bottom-right corner to resize") end
  end
  ui.TextDisabled("Alt+right-click always opens this menu")
end

-- Open from the frame, after ending any popup that offered its window options.
function hud.OpenFrameMenu() ui.OpenPopup("##hudmenu") end

-- The map and minimap share the Auto Z ranges and the choice to fade or hide other floors.
local AUTOZ_MAX = 300
function hud.AutoZControls(s)
  local on, above, below = API.map.AutoZ()
  if ui.MenuItem("Auto Z", on) then API.map.AutoZ(not on) end
  if ui.IsItemHovered() then ui.SetTooltip("Filter the map by your height") end
  if not on then ui.BeginDisabled() end
  local hide, changed = ui.Checkbox("Hide outside range", API.map.AutoZHide())
  if changed then API.map.AutoZHide(hide) end
  if ui.IsItemHovered() then ui.SetTooltip("Uncheck to keep other floors faintly visible") end
  ui.SetNextItemWidth(180 * (s or 1))
  local a, ca = ui.SliderInt("##autozabove", above, 1, AUTOZ_MAX, string.format("+%d above you", above))
  ui.SetNextItemWidth(180 * (s or 1))
  local b, cb = ui.SliderInt("##autozbelow", below, 1, AUTOZ_MAX, string.format("-%d below you", below))
  if not on then ui.EndDisabled() end
  if ca or cb then API.map.AutoZ(on, a, b) end
end

-- An X button of this UI's own (a frame's close box): size x size at x, y; onClose() when it is clicked. overlap
-- false keeps the hover from items drawn over it later (T.Hit's).
function hud.CloseX(id, x, y, size, onClose, overlap)
  local clicked = T.Hit(id, x, y, x + size, y + size, overlap)
  local hovered, active = ui.IsItemHovered(), ui.IsItemActive()
  local c = (hovered or active) and T.color.text or T.color.faint
  if hovered then ui.DrawRectFilled(x, y, x + size, y + size, 0.85, 0.30, 0.30, active and 0.9 or 0.6, size / 4) end
  local m = size * 0.3
  ui.DrawLine(x + m, y + m, x + size - m, y + size - m, c[1], c[2], c[3], 1, 1.5)
  ui.DrawLine(x + m, y + size - m, x + size - m, y + m, c[1], c[2], c[3], 1, 1.5)
  if clicked then onClose() end
end

-- A resizable frame's horizontal (right = true, mirrored with left) or bottom grip changes its size; `setSize`
-- applies the new size (hud.size.<window>, or the frame's own reflow). With `snaps` the edge lands on the grid (or
-- the screen's edge) while the grid is on.
local function frameEdge(st, id, x0, y0, x1, y1, right, s, minW, minH, snaps, setSize, left)
  T.Hit(id, x0, y0, x1, y1)
  local active, over = ui.IsItemActive(), ui.IsItemHovered()
  local wx, wy, w, h = st.wx, st.wy, st.w, st.h
  if active or over then
    local c = T.color.accent
    local a = active and 1 or 0.6
    if right then
      local edge = left and wx + 2 * s or wx + w - 2 * s
      ui.DrawLine(edge, wy + 6 * s, edge, y1, c[1], c[2], c[3], a, 2 * s)
    else ui.DrawLine(wx + 6 * s, wy + h - 2 * s, x1, wy + h - 2 * s, c[1], c[2], c[3], a, 2 * s) end
  end
  if active and not st.resize then
    local mx, my = ui.GetMousePos()
    st.resize = { x = mx, y = my, w = st.w, h = st.h,
      right = left and (st.savedPosition and st.x + w or st.W) or nil }
  end
  if active and ui.IsMouseDragging(ui.Mouse.Left) then
    local mx, my = ui.GetMousePos()
    local grid = snaps and snap.Grid() or nil
    if grid then snap.DrawGrid(grid, T.color.accent) end
    local dx, dy = right and mx - st.resize.x or 0, not right and my - st.resize.y or 0
    if left then dx = -dx end
    local nw = right and snap.Extent(wx, st.resize.w / s, dx, minW, s, st.W, grid)
      or math.max(minW, st.w / s)
    if left then nw = math.min((st.resize.right or st.W) / s, nw) end
    local nh = right and math.max(minH, st.h / s)
      or snap.Extent(wy, st.resize.h / s, dy, minH, s, st.H, grid)
    setSize(nw, nh, grid, dx, dy)
  end
end

-- A tray reflows from one edge. Its grip owns only the frame's padding, including when the panel is hidden.
local function singleResizeEdge(st, edge, e, s, opts)
  local x, y, w, h = st.wx, st.wy, st.w, st.h
  local left = edge == "left"
  if left then T.Hit("##resizeleft", x, y, x + e, y + h, false)
  else T.Hit("##resizebottom", x, y + h - e, x + w, y + h, false) end
  local active, over = ui.IsItemActive(), ui.IsItemHovered()
  if active or over or ui.IsWindowHovered(ui.HoveredFlags.ChildWindows) then
    local c, a = T.color.accent, (active or over) and 1 or 0.55
    local span = math.min(14 * s, (left and h or w) / 3)
    if left then
      local gx, gy = x + 2 * s, y + h / 2
      ui.DrawLine(gx, gy - span, gx, gy + span, c[1], c[2], c[3], a, 2 * s)
    else
      local gx, gy = x + w / 2, y + h - 2 * s
      ui.DrawLine(gx - span, gy, gx + span, gy, c[1], c[2], c[3], a, 2 * s)
    end
  end
  if over and not active then ui.SetTooltip("Drag to resize") end
  if not active then return end
  local mx, my = ui.GetMousePos()
  if not st.resize then
    st.resize = { x = mx, y = my, w = w, h = h, right = left and st.savedPosition and st.x + w or nil }
  end
  if not ui.IsMouseDragging(ui.Mouse.Left) then return end
  local drag = st.resize
  local nw, nh = w / s, h / s
  if left then
    nw = math.min((drag.right or st.W) / s, math.max(opts.resizable[1], (drag.w + drag.x - mx) / s))
    st.resizeRight = drag.right
  else
    nh = math.min((st.H - st.y) / s, math.max(opts.resizable[2], (drag.h + my - drag.y) / s))
  end
  opts.onResize(nw, nh)
end

-- hud.Window(screen, title, opts, body)
--   screen: the game window this replaces (hs.ReplaceWindow), or nil for a frame of this UI's own (opts.shown()).
--   opts.size(s) -> w, h        the frame's size in design pixels (may change with its contents); called only while
--                                the frame is drawn, so work for the frame alone can go there
--   opts.place(W, H, w, h, s) -> x, y   the default place on a W x H screen (w, h on screen), for a frame the
--                                default layout (lib/layout.lua) does not place; neither: the screen's middle
--   opts.fit = true              (with resizable) the layout sizes the frame until the player does (the chat)
--   opts.panel = false           no panel behind the body (the body draws its own pieces)
--   opts.blankTop() -> height    reserved but empty space above the body in design pixels, left to the world for clicks
--   opts.menu()                  extra rows for the right-click menu
--   opts.frameMenu = true        use the frame menu on an unhandled right click, including without Alt
--   opts.locked() -> true        override the stored frame lock with the caller's effective lock (hotbar draft)
--   opts.inputs = false          the frame never takes the mouse (moved in layout mode only)
--   opts.hideWhen() -> true      not drawn this frame unless in layout mode (an empty target frame)
--   opts.showOverride(shown, layout)  decides what to draw independently of the stock window's saved visibility
--   opts.position(x, y, W, H, w, h, s) -> x, y  overrides the resolved position before clamping the frame
--   opts.onMove(x, y, W, H, w, h) -> true       stores a new position instead of writing hud.pos
--   opts.onResetPosition()        clears extra position settings when Reset position is selected
--   opts.moveGrid() -> g or nil  an alternate drag grid, in screen pixels
--   opts.appearance               optional opacity, fade, fadeOpacity, fadeDelay (seconds), and editing (full alpha)
--   opts.idleFade                 resolved manager settings (percent, milliseconds)
--   opts.frameFade                per-window settings edited on the frame menu instead of a manager
--   opts.fadeGroup                optional shared transition for bars inheriting the same settings
--   opts.fadeOff                  explicitly override both inherited and frame-menu fades
--   opts.fadeChanged, fadeActive  a content change this draw, or an interaction to keep visible
--   opts.editorHandle = true     the body owns the frame's input while editing
--   opts.behindEditor = true     keep the focusable HUD behind a separate editing panel
--   opts.excludeFromLayout      the editor revealed a frame that should not take up room in the default layout
--   opts.altMove = false         the body's hovered control takes the Alt-drag instead of the frame overlay
--   opts.resizable = { minW, minH }   its right and bottom edges and its bottom-right corner change its size
--                                (hud.size.<window>); a frame without it has no grip (its scale is the menu's)
--   opts.grow(dw, dh, s) -> dw, dh   with resizable: the size this frame is drawn at, from the size it has (its own or
--                                opts.size's); the extended targets' Auto expand grows it to its filled rows
--   opts.onResize(nw, nh)        with resizable: the drag changes the frame's own layout instead of hud.size (the hot
--                                bars' buttons per row); opts.size must then give the frame its size from that layout.
--                                Such a drag is not snapped to the grid (the frame rounds the size its own way)
--                                The default grips also pass dx, dy and startW, startH (the press size in design
--                                pixels), which do not change when a reflow changes the current rectangle.
--   opts.resizeEdge = "left" or "bottom"   with resizable and onResize: one grip in the frame's padding
--                     "left-bottom"       mirrors the standard grips for a right-anchored frame
--   opts.onResetSize()           clears extra size settings when Reset size is selected
--   opts.onClose()               a frame that can be put away (not a HUD piece): an X in its top right corner calls it
--   opts.rollup = true           the frame rolls up into its title bar (hud.rolled.<window>): rolled up, only the
--                                title bar is drawn and the frame is as tall as it (opts.titleHeight, design pixels);
--                                the body draws the title bar itself (the frame does not draw one)
--   opts.titleHeight = 26        the title bar's height in design pixels (a rolled up frame's height)
--   opts.allowSmall = true       a fixed-size frame can be shorter than ImGui's default minimum height
--   body(x, y, w, h, s)          draws into the frame's screen rectangle
function hud.Window(screen, title, opts, body)
  opts.screen = screen
  local key = opts.hudKey or screen or title
  local shown
  if screen then shown = gameShown(screen) else shown = (opts.shown == nil) or opts.shown() end
  local layout = hud.Unlocked()
  if opts.showOverride then shown = opts.showOverride(shown, layout) end
  if shown and wasShown[key] == false then opened[key] = true end
  wasShown[key] = shown and true or false
  if not shown then
    opened[key] = nil
    hud.ForgetFade(key)
    return
  end
  if opts.hideWhen and not layout and not opened[key] and opts.hideWhen() then hud.ForgetFade(key); return end
  if opts.frameFade then opts.frameFade:apply(opts) end
  local k = keysOf(key)
  local locked = hud.Locked(key)
  if opts.locked then locked = opts.locked() end
  local rolled = opts.rollup and hud.Rolled(key) or false
  opts.rolled = rolled -- (the body's own: this frame's, as the frame is drawn)

  local io = ui.GetIO()
  local hudScale, ownScale = hud.Scale(), num(k.scale, 1.0)
  local s = (io.uiScale or 1) * hudScale * ownScale -- (hud.WindowScale)
  local dw, dh = opts.size(s)
  local fit = false
  if opts.resizable and not opts.onResize then
    local sz = Setting(k.size)
    local sw, sh = settingPair(sz or "", SIZE)
    if sw then
      dw, dh = math.max(tonumber(sw), opts.resizable[1]), math.max(tonumber(sh), opts.resizable[2])
    elseif opts.fit then
      -- no size of its own yet: the layout's, from the room this screen has
      fit = true
      local r = hud.Layout()[key]
      if r then dw, dh = r.w / s, r.h / s end
    end
    if opts.grow then dw, dh = opts.grow(dw, dh, s) end
  end
  if rolled then dh = opts.titleHeight or 26 end -- (the title bar only)
  local w, h = math.floor(dw * s + 0.5), math.floor(dh * s + 0.5)
  local W, H = io.width, io.height
  shared.windows[key] = true
  if not opts.excludeFromLayout then noteFrame(key, w, h, fit, rolled, windowName(k, title)) end

  -- the place: saved, else the default; kept on screen when the resolution shrinks
  local saved = not (opts.useDefaultPosition and opts.useDefaultPosition()) and Setting(k.pos)
  if pending[key] == "reset" or (shared.resetAll and (shared.resetDone or {})[key] ~= shared.resetAll) then
    ui.SetSetting(k.pos, "")
    local manager = opts.managed and shared.unitFrames
    if manager and manager.Position(opts.managed) then manager.ResetPosition(opts.managed) end
    saved = nil
    shared.resetDone = shared.resetDone or {}
    shared.resetDone[key] = shared.resetAll
  end
  pending[key] = nil
  local x, y
  if saved and saved ~= "" then
    local sx, sy = settingPair(saved, POS)
    x, y = tonumber(sx), tonumber(sy)
  end
  local st = frameStates[key]
  local savedPosition = x ~= nil
  if st and st.resizeRight then
    if savedPosition then
      -- The tray may round its width. Anchor the right edge using the width actually laid out this frame.
      local anchored = math.max(0, st.resizeRight - w)
      if anchored ~= x then ui.SetSetting(k.pos, string.format("%.0f,%.0f", anchored, y)) end
      x = anchored
    end
    st.resizeRight = nil
  end
  if not x then x, y = defaults.Place(hud.Layout(), key, w, h, (io.uiScale or 1) * hudScale) end
  if not x and opts.place then x, y = opts.place(W, H, w, h, s) end
  if not x then x, y = W / 2 - w / 2, H / 2 - h / 2 end
  if opts.position then x, y = opts.position(x, y, W, H, w, h, s) end
  local pose
  x, y, pose = managedPlace(opts.managed, x, y, w, h, s, W, H, opts.retained)
  local placedX, placedY = x, y
  x, y = onScreen(x, w, W), onScreen(y, h, H)
  local testPos = Setting(k.test)
  if testPos then
    local tx, ty = testPos:match("(-?%d+),(-?%d+)")
    if tx then x, y = tonumber(tx), tonumber(ty) end
  end

  -- Keep the full rectangle for layout, attachments and dragging. Only the visible part takes the mouse.
  local blank = not layout and opts.blankTop and math.floor(opts.blankTop() * s + 0.5) or 0
  ui.SetNextWindowPos(math.floor(x), math.floor(y) + blank, ui.Cond.Always)
  ui.SetNextWindowSize(w, h - blank, ui.Cond.Always)
  local flags = ui.WindowFlags.NoDecoration | ui.WindowFlags.NoBackground | ui.WindowFlags.NoSavedSettings
      | ui.WindowFlags.NoScrollWithMouse | ui.WindowFlags.NoFocusOnAppearing | ui.WindowFlags.NoMove
  if opts.inputs == false and (opts.editorHandle or not layout) then flags = flags | ui.WindowFlags.NoInputs end
  if opts.behindEditor then flags = flags | ui.WindowFlags.NoBringToFrontOnFocus end
  -- a rolled up frame is a title bar, and shorter than ImGui's smallest window (its WindowMinSize): it may be one
  -- (its size is set here every frame, so the auto-resize has nothing to do)
  if rolled or opts.allowSmall then flags = flags | ui.WindowFlags.AlwaysAutoResize end

  local alpha = windowAlpha(key, k, layout, opts)
  -- Out of sight, and the mouse does not bring it back: a click there is the world's, not a hidden button's.
  local faded = fades[key]
  if alpha < 0.01 and not layout and not opts.editorHandle and faded and (faded.over or faded.group) and not faded.onHover then
    flags = flags | ui.WindowFlags.NoInputs
  end
  noteManagedRect(opts.managed, x, y, w, h, windowName(k, title))
  style.Push() -- menus and tooltips
  ui.PushStyleVar(ui.StyleVar.WindowPadding, 0, 0)
  ui.PushStyleVar(ui.StyleVar.WindowBorderSize, 0)
  -- Begin skips the body at exactly zero. Keep its hit area and change detection even when all pixels round to zero.
  ui.PushStyleVar(ui.StyleVar.Alpha, math.max(alpha, 0.001))
  local failure = nil -- an error in the body: raised once the window is closed and the style popped
  local visible = ui.Begin(windowName(k, title), nil, flags)
  noteHover(key, opts.inputs == false)
  ui.PopStyleVar(3)
  local closeNow = false -- Esc closes it (lib/escape.lua): once its Begin and End are done
  if not opts.editorHandle and (opts.onClose or (opts.closable ~= false and screen)) then closeNow = esc.Frame(key) end
  if visible then
    local wx, wy = ui.GetWindowPos()
    wy = wy - blank
    ui.SetWindowFontScale(hudScale * ownScale)
    T.ResetRightClick()
    ui.PushStyleVar(ui.StyleVar.Alpha, math.max(alpha, 0.001))
    if drags[key] ~= nil and not ui.IsMouseDown(ui.Mouse.Left) then drags[key] = nil end
    -- this frame, for moveBy and hud.DragItem
    if not st then
      st = { key = key, keys = k }
      frameStates[key] = st
    end
    st.x, st.y, st.w, st.h, st.W, st.H, st.wx, st.wy = x, y, w, h, W, H, wx, wy
    st.pose, st.managed = pose, opts.managed
    st.placedX, st.placedY = placedX, placedY
    st.savedPosition = savedPosition
    st.scale = s
    st.moveOpts = opts
    st.moving, st.locked = false, locked and not layout
    if st.resize and not ui.IsMouseDown(ui.Mouse.Left) then st.resize = nil end
    local resizeEdge = opts.resizable and opts.onResize and not rolled and not io.alt and opts.resizeEdge or nil
    local leftBottom = resizeEdge == "left-bottom"
    local edgeSize = leftBottom and math.max(5, 6 * s) or resizeEdge and math.max(2, math.floor(5 * s)) or 0
    -- the frame's own drag handle, under its pieces: the empty spots move it
    if not opts.editorHandle and (not locked or layout) then
      local left = (resizeEdge == "left" or leftBottom) and edgeSize or 0
      local bottom = (resizeEdge == "bottom" or leftBottom) and edgeSize or 0
      T.Hit("##move", wx + left, wy, wx + w, wy + h - bottom)
      if ui.IsItemActive() and ui.IsMouseDragging(ui.Mouse.Left) then moveBy(st, io.mouseDX, io.mouseDY) end
    end
    current = st
    local layoutOverlay = layout and not opts.editorHandle
    if layoutOverlay then ui.BeginDisabled(true) end -- in layout mode a drag moves the frame
    if opts.panel ~= false then T.Panel(wx, wy, wx + w, wy + h, s, opts.panelOpts) end
    local ok, err = pcall(body, wx, wy, w, h, s)
    if not ok then failure = err end
    if opts.onClose and not layout then hud.CloseX("##hudclose", wx + w - 20 * s, wy + 4 * s, 16 * s, opts.onClose) end
    if layoutOverlay then
      ui.EndDisabled()
      local c = T.color.accent
      ui.DrawRectFilled(wx, wy, wx + w, wy + h, c[1], c[2], c[3], 0.10, 6 * s)
      ui.DrawRect(wx, wy, wx + w, wy + h, c[1], c[2], c[3], 0.95, 6 * s, 1.5)
      T.Text(wx + 6 * s, wy + 4 * s, title, c, T.font.small)
    end
    if not opts.editorHandle and (not locked or layout) then
      -- Alt held: one handle over the whole frame, on top of its pieces
      if io.alt and opts.altMove ~= false and ui.IsMouseHoveringRect(wx, wy, wx + w, wy + h) then
        T.Hit("##altmove", wx, wy, wx + w, wy + h)
        if ui.IsItemActive() and ui.IsMouseDragging(ui.Mouse.Left) then moveBy(st, io.mouseDX, io.mouseDY) end
      end
      if st.moving then
        local c = T.color.accent
        ui.DrawRect(wx, wy, wx + w, wy + h, c[1], c[2], c[3], 0.9, 6 * s, 1.5)
        local g = moveGrid(st)
        if g then snap.DrawGrid(g, c) end
      end
      if resizeEdge and not leftBottom then
        singleResizeEdge(st, resizeEdge, edgeSize, s, opts)
      elseif opts.resizable and (not opts.resizeEdge or leftBottom) and not rolled then
        -- the right and bottom edges and the corner grip (shown while the frame is hovered) change its size in design
        -- pixels; the scale is the right-click menu's, or opts.onResize changes the frame's own layout
        local g = math.max(12, 14 * s)
        local hovered = ui.IsMouseHoveringRect(wx, wy, wx + w, wy + h)
        local e = math.max(5, 6 * s)
        local minW, minH = opts.resizable[1], opts.resizable[2]
        -- a frame that lays itself out from the drag (opts.onResize: the hot bars' whole buttons) takes the mouse's
        -- size as it is and shows no grid: its own rounding would put it off the grid lines anyway
        local snaps = not opts.onResize
        -- Made once for the frame and kept in its state (a new function each frame was garbage for every resizable
        -- window); it reads this frame's options from there.
        st.sizeOpts = opts
        local setSize = st.setSize
        if not setSize then
          setSize = function(nw, nh, grid, dx, dy)
            local o = st.sizeOpts
            if o.onResize then o.onResize(nw, nh, dx, dy, st.resize.w / st.scale, st.resize.h / st.scale)
            else ui.SetSetting(st.keys.size, string.format(grid and "%.3f,%.3f" or "%.0f,%.0f", nw, nh)) end
          end
          st.setSize = setSize
        end
        if leftBottom then
          frameEdge(st, "##resizeleft", wx, wy, wx + e, wy + h - g, true, s, minW, minH, snaps, setSize, true)
          frameEdge(st, "##resizebottom", wx + g, wy + h - e, wx + w, wy + h, false, s, minW, minH, snaps, setSize)
        else
          frameEdge(st, "##resizeright", wx + w - e, wy, wx + w, wy + h - g, true, s, minW, minH, snaps, setSize)
          frameEdge(st, "##resizebottom", wx, wy + h - e, wx + w - g, wy + h, false, s, minW, minH, snaps, setSize)
        end
        local corner = leftBottom and wx or wx + w - g
        T.Hit("##resize", corner, wy + h - g, corner + g, wy + h)
        local active, over = ui.IsItemActive(), ui.IsItemHovered()
        if hovered or active then
          local c = T.color.accent
          local a = (active or over) and 1 or 0.45
          for n = 1, 3 do
            local d = n * 3.5 * s
            local gx, direction = leftBottom and wx + 3 * s or wx + w - 3 * s, leftBottom and 1 or -1
            ui.DrawLine(gx + direction * d, wy + h - 3 * s, gx, wy + h - d - 3 * s, c[1], c[2], c[3], a, 1.5)
          end
        end
        if over and not active then ui.SetTooltip("Drag to resize") end
        if active and not st.resize then
          local mx, my = ui.GetMousePos()
          st.resize = { x = mx, y = my, w = st.w, h = st.h,
            right = leftBottom and (st.savedPosition and st.x + w or st.W) or nil }
        end
        if active and ui.IsMouseDragging(ui.Mouse.Left) then
          local mx, my = ui.GetMousePos()
          local grid = snaps and snap.Grid() or nil
          if grid then snap.DrawGrid(grid, T.color.accent) end
          local dx, dy = mx - st.resize.x, my - st.resize.y
          if leftBottom then dx = -dx end
          local nw = snap.Extent(wx, st.resize.w / s, dx, minW, s, W, grid)
          if leftBottom then nw = math.min((st.resize.right or st.W) / s, nw) end
          local nh = snap.Extent(wy, st.resize.h / s, dy, minH, s, H, grid)
          setSize(nw, nh, grid, dx, dy)
        end
      end
    end
    ui.PopStyleVar()
    ui.SetWindowFontScale(1)

    -- right click: the game window's own menu (hs.WindowContextMenu) unless a piece took the click or Alt is held;
    -- else this UI's frame menu
    -- (hovered first: only the hovered frame reads the button)
    if not opts.editorHandle and ui.IsWindowHovered(ui.HoveredFlags.ChildWindows)
        and ((io.alt and not T.AltRightClickTaken()) or not T.RightClickTaken()) and ui.IsMouseClicked(ui.Mouse.Right) then
      if opts.frameMenu or io.alt or layout or not (screen and API.menus.WindowContext(screen)) then hud.OpenFrameMenu() end
    end
    if not opts.editorHandle and screen and API.menus.TakeWindow(screen) then hud.OpenFrameMenu() end
    if not opts.editorHandle and ui.BeginPopup("##hudmenu") then
      menu(key, title, opts)
      ui.EndPopup()
    end
  end
  ui.End()
  style.Pop()
  if closeNow then
    if opts.onClose then opts.onClose() else API.windows.Show(screen, false) end
  end
  if failure then error(failure, 0) end
  return visible, windowName(k, title)
end

-- ---------------------------------------------------------------- the window dock
-- A dialog's roll-up sends it to the dock (dock.lua): it is not drawn, and the dock shows a button with its title that
-- brings it back, in front (hud.rolled.<window>, kept as the roll-up was: closed and opened again, or after a camp,
-- it is back in the dock). shared.dock is the pack's: the pack's copy of this file makes it, and a plugin's dialogs write only
-- strings, numbers and booleans into it through their view of the pack's table, so nothing of a plugin's stays there to
-- run once it unloads. Entries by dock id (the owner and the window's key):
--   titles[id]   the button's text              marks[id]  the ImGui name of the dialog's stand-in window
--   order[id]    when it was docked (n)          fresh[id]  noted since the dock last checked it
--   restore[id]  the dock's click, for the owner's hud.Dialog to take (a plugin's settings are its own)
--   close[id]    the dock's close box, taken the same way (the owner closes it as its own close box does)
--   rev          bumped on every change (the dock's list is rebuilt from it)
-- A docked dialog begins an empty stand-in window each frame it is drawn (kept with it by a cached HUD), so the dock
-- drops an entry whose script stopped drawing it (closed without asking hud.Dialog, or stopped) by ui.WindowUp.
local function dockTable()
  local D = shared.dock
  if D == nil then
    local _, owner = ui.StateRevision(true)
    if owner ~= nil then return nil end -- (a plugin before the pack's first dialog: the roll-up as before)
    D = { titles = {}, marks = {}, order = {}, fresh = {}, restore = {}, close = {}, n = 0, rev = 0 }
    shared.dock = D
  elseif D.close == nil and select(2, ui.StateRevision(true)) == nil then
    D.close = {} -- (a table made by an older copy of this file, before a source reload)
  end
  return D
end

-- key -> { id = the dock id, mark = the stand-in's name }: this copy's (each script dofiles its own, as one owner)
local dockNames = {}
local function dockNamesOf(key)
  local n = dockNames[key]
  if not n then
    local _, owner = ui.StateRevision(true)
    local id = owner and (owner .. "/" .. key) or key
    n = { id = id, mark = "###hud.dock." .. id }
    dockNames[key] = n
  end
  return n
end

local function dockRemove(D, id)
  local close = D.close or {}
  if D.titles[id] == nil and D.restore[id] == nil and close[id] == nil then return end
  D.titles[id], D.marks[id], D.order[id], D.fresh[id], D.restore[id], close[id] = nil, nil, nil, nil, nil, nil
  D.rev = D.rev + 1
  ui.Invalidate() -- (the dock reads this table, not an hs read)
end

local function dockNote(D, id, title, mark)
  if D.titles[id] == title then return end
  if D.titles[id] == nil then
    D.n = D.n + 1
    D.order[id], D.fresh[id] = D.n, true
  end
  D.titles[id], D.marks[id] = title, mark
  D.rev = D.rev + 1
  ui.Invalidate()
end

-- The stand-in: nothing drawn, no input, off screen; only up (ui.WindowUp) while its dialog is docked and drawn.
local markFlags = nil
local function dockMark(name)
  if not markFlags then
    local F = ui.WindowFlags
    markFlags = F.NoDecoration | F.NoBackground | F.NoInputs | F.NoSavedSettings | F.NoFocusOnAppearing | F.NoNav
      | F.NoBringToFrontOnFocus
  end
  ui.SetNextWindowPos(-100, -100, ui.Cond.Always)
  ui.SetNextWindowSize(1, 1, ui.Cond.Always)
  ui.Begin(name, nil, markFlags)
  ui.End()
end

-- The dock's entries for dock.lua: { { id =, title = }, ... } in the order docked, the same table until something
-- changes.
local dockList = { rev = -1 }
local function byDockOrder(a, b) return (a.order or 0) < (b.order or 0) end
function hud.DockEntries()
  local D = dockTable()
  if not D then return dockList end
  if dockList.rev ~= D.rev then
    for i = #dockList, 1, -1 do dockList[i] = nil end
    for id, title in pairs(D.titles) do dockList[#dockList + 1] = { id = id, title = title, order = D.order[id] } end
    table.sort(dockList, byDockOrder)
    dockList.rev = D.rev
  end
  return dockList
end

-- Whether an entry's dialog is still docked and drawn; drops it (false) when not. An entry noted since the last check
-- passes once: its stand-in may begin after the dock in that frame.
function hud.DockLive(id)
  local D = dockTable()
  if not D or D.titles[id] == nil then return false end
  if D.fresh[id] then
    D.fresh[id] = nil
    return true
  end
  if ui.WindowUp(D.marks[id], 2) then return true end
  dockRemove(D, id)
  return false
end

-- Empties the dock (dock.lua, while Options > Windows > Window Dock is off: the dialogs roll up to their title bars).
function hud.DockClear()
  local D = dockTable()
  if not D then return end
  for id in pairs(D.titles) do dockRemove(D, id) end
end

-- The dock's button: brings the dialog back at its owner's next draw.
function hud.DockRestore(id)
  local D = dockTable()
  if not D or D.titles[id] == nil then return end
  D.restore[id] = true
  ui.Invalidate()
end

-- The dock's close box: closes the dialog at its owner's next draw.
function hud.DockClose(id)
  local D = dockTable()
  if not D or D.titles[id] == nil or not D.close then return end
  D.close[id] = true
  ui.Invalidate()
end

-- ---------------------------------------------------------------- dialogs
-- A resizable dialog's right (right = true) or bottom edge, with the window's corner at gx, gy: lit while hovered or
-- held; true while dragged.
local function dialogEdge(id, x0, y0, x1, y1, right, gx, gy, s, c)
  ui.EdgeButton(id, x0, y0, x1, y1)
  local active, over = ui.IsItemActive(), ui.IsItemHovered()
  if active or over then
    local lx0, ly0 = right and gx - 2 * s or x0 + 8 * s, right and y0 or gy - 2 * s
    local lx1, ly1 = right and gx - 2 * s or x1, right and y1 or gy - 2 * s
    ui.DrawLine(lx0, ly0, lx1, ly1, c[1], c[2], c[3], active and 1 or 0.6, 2 * s)
  end
  return active, active and ui.IsMouseDragging(ui.Mouse.Left)
end

-- hud.Dialog(screen, title, opts, body): a window with a title bar and a close box (inventory, bags, ...), always
-- movable (its place is kept as the frames' are), sized to its contents.
--   opts.size(s) -> w, h         the contents' size in design pixels
--   opts.place(W, H, w, h, s, x, y) -> x, y   the first place (x, y: where the stock window sits)
--   opts.onClose()               instead of hiding the game window
--   opts.closable = false        no close box (a window only the server closes: the respawn choices), and no roll-up
--   opts.rollup = false          no roll-up button (a question to answer: a confirmation, a quantity)
--   opts.key                     the place's key when one script draws several windows of one screen name
--   opts.resizable = { minW, minH }   resized from its right and bottom edges (hud.size.<window>, design pixels);
--                                body gets the current contents' size
--   opts.managedSettings(key) -> settings, reset revision   per-window palette, opacity, and position lock
-- A resizable dialog's bottom-right corner resizes it as its edges do; its scale (hud.scale.<window>, text and all)
-- is the right-click menu's slider, or Ctrl+mouse wheel over it. A dialog with a close box also
-- rolls up to its title bar or, with Window Dock enabled, to its dock button
-- (hud.rolled.<window>, kept until it is unrolled, closing and opening it again included unless Reopened Windows,
-- below, says Always unrolled).
--   body(x, y, w, h, s [, settings, colors])   draws the contents at that screen rectangle
local dialogLayoutGeneration = {}
local dialogResetRevision = {}
-- Options > Windows > Reopened Windows (hud.reopen, the pack's setting): "unrolled" opens a dialog closed while rolled
-- up unrolled; anything else keeps it rolled up. A plugin's copy reads the pack's choice through ui.GetSetting's
-- fallback to the pack's key. A dialog forgets its roll-up when hud.Dialog is asked for it while the game has it
-- closed; many scripts stop asking then (the map, the inventory, the bags), so the pack's game-window dialogs drawn
-- rolled up are also noted in shared.reopenWatch (window -> its game screen: opts.key can differ from it), and
-- reopen.lua forgets the roll-up of each one the game has closed (hud.ReopenSweep).
shared.reopenWatch = shared.reopenWatch or {}

function hud.ReopenSweep()
  local watch = shared.reopenWatch
  if next(watch) == nil or Setting("hud.reopen") ~= "unrolled" or not API.session.InGame() then return end
  for key, screen in pairs(watch) do
    local rolledKey = keysOf(key).rolled
    if Setting(rolledKey) ~= "1" then
      watch[key] = nil
    elseif not API.windows.PeekShown(screen) then -- (a look that does not claim the game window)
      ui.SetSetting(rolledKey, "")
      watch[key] = nil
    end
  end
end
function hud.Dialog(screen, title, opts, body)
  local key = opts.key or screen
  local shown, sx, sy = gameShown(screen)
  if opts.shown ~= nil then shown = opts.shown end
  local rollable = opts.closable ~= false and opts.rollup ~= false
  -- Options > Windows > Window Dock (hud.dock "1"; off by default; a plugin's copy reads the pack's choice through
  -- ui.GetSetting's fallback to the pack's key). The dock is a frame of the game's HUD: a dialog drawn before the
  -- world, at character creation, rolls up to its title bar as before.
  local D = rollable and Setting("hud.dock") == "1" and API.session.InGame() and dockTable() or nil
  local names = D and dockNamesOf(key)
  if not shown then
    fades[key] = nil
    if D then dockRemove(D, names.id) end
    -- closed in the game (not at a camp, whose windows come back as they were left): with Always unrolled it forgets
    -- its roll-up
    if rollable and Setting("hud.reopen") == "unrolled"
        and API.session.InGame() then
      local rolledKey = keysOf(key).rolled
      if Setting(rolledKey) == "1" then ui.SetSetting(rolledKey, "") end
    end
    return
  end
  local k = keysOf(key)
  local rolled = rollable and Setting(k.rolled) == "1"
  local focus = false
  if rolled and D and D.restore[names.id] then -- the dock's button: out of the dock, in front
    ui.SetSetting(k.rolled, "")
    rolled, focus = false, true
  end
  if not opts.keepTitle then
    local gameTitle = API.windows.Title(screen)
    if gameTitle and gameTitle ~= "" then title = gameTitle end
  end
  -- (a game window of the pack's, for reopen.lua: one the script draws itself, opts.shown, has no game state to
  -- look at, and a plugin's roll-up is in its own settings)
  if rolled and opts.shown == nil and not shared.reopenWatch[key] and select(2, ui.StateRevision(true)) == nil then
    shared.reopenWatch[key] = screen
    ui.Invalidate() -- (reopen.lua reads the table)
  end
  if D then
    if rolled then
      if D.close and D.close[names.id] then
        dockRemove(D, names.id)
        if Setting("hud.reopen") == "unrolled" then ui.SetSetting(k.rolled, "") end
        if opts.onClose then opts.onClose() else API.windows.Show(screen, false) end
        return
      end
      dockNote(D, names.id, title, names.mark)
      fades[key] = nil
      dockMark(names.mark)
      return
    end
    dockRemove(D, names.id)
  end
  if sx == nil then sx, sy = select(2, API.windows.Replace(screen)) end -- (where the stock window sits)
  local generation = API.layoutProfiles and API.layoutProfiles.Generation and API.layoutProfiles.Generation() or 0
  local restored = generation ~= (dialogLayoutGeneration[key] or 0)
  dialogLayoutGeneration[key] = generation
  local managed, colors
  if opts.managedSettings then
    local resetRevision
    managed, resetRevision = opts.managedSettings(key)
    restored = restored or resetRevision ~= (dialogResetRevision[key] or 0)
    dialogResetRevision[key] = resetRevision
    colors = T.WindowColors(managed.theme)
  end
  local locked = managed and managed.positionLocked
  local io = ui.GetIO()
  local ownScale = num(k.scale, 1.0)
  local s = (io.uiScale or 1) * ownScale
  local dw, dh = opts.size(s)
  local w, h = math.floor(dw * s + 0.5), math.floor(dh * s + 0.5)
  local saved = Setting(k.pos)
  if pending[key] == "reset" then
    ui.SetSetting(k.pos, "")
    saved = nil
  end
  local reset = pending[key] == "reset"
  pending[key] = nil
  local x, y
  if saved and saved ~= "" then
    local px, py = settingPair(saved, POS)
    x, y = tonumber(px), tonumber(py)
  end
  if not x then
    if opts.place then x, y = opts.place(io.width, io.height, w, h, s, sx or 100, sy or 100)
    else x, y = sx or 100, sy or 100 end
  end
  -- on screen as a whole where it fits (its title bar's close box too), else its top left corner
  local outerW, outerH = w + 20 * s, h + 40 * s -- (the padding and title bar)
  if opts.resizable then
    local a, b = settingPair(Setting(k.size) or "", SIZE)
    outerW, outerH = (tonumber(a) or dw) * s, (tonumber(b) or dh) * s
  end
  x = math.max(0, math.min(x, io.width - math.min(outerW, io.width)))
  y = math.max(0, math.min(y, io.height - math.min(outerH, io.height)))
  local testPos = Setting(k.test)
  if testPos then
    local tx, ty = testPos:match("(-?%d+),(-?%d+)")
    if tx then x, y = tonumber(tx), tonumber(ty) end
  end
  -- With the grid on, the dialog sits where its setting says, as a frame does: where ImGui's title bar drag put it
  -- this frame (before Begin) is snapped and kept. ImGui works the drag out from the mouse each frame, not from the
  -- last place, so the snapping does not hold it back.
  local snapped = false
  local g = not locked and snap.Grid()
  if g and not reset and not restored and not testPos then
    snapped = true
    local rx, ry, rw, rh = ui.FindWindowRect(k.id)
    if rx and (math.abs(rx - x) >= 1 or math.abs(ry - y) >= 1) then
      x, y = snap.Axis(rx, rw, io.width, g), snap.Axis(ry, rh, io.height, g)
      x = math.max(0, math.min(x, io.width - math.min(rw, io.width)))
      y = math.max(0, math.min(y, io.height - math.min(rh, io.height)))
      ui.SetSetting(k.pos, string.format("%d,%d", math.floor(x), math.floor(y)))
      snap.DrawGrid(g, T.color.accent)
    end
  end
  ui.SetNextWindowPos(math.floor(x), math.floor(y),
    (reset or restored or testPos or snapped) and ui.Cond.Always or ui.Cond.Appearing)
  local savedW, savedH
  if opts.resizable then
    local sz = Setting(k.size) or ""
    local a, b = settingPair(sz, SIZE)
    savedW, savedH = tonumber(a), tonumber(b)
    savedW = savedW and math.max(savedW, opts.resizable[1])
    savedH = savedH and math.max(savedH, opts.resizable[2])
    -- its size is kept in design pixels and set every frame: a new scale (the menu's Scale, Ctrl+wheel, the UI
    -- scale) zooms the whole window, not only what is in it; its edges and corner (below) change the size. It is
    -- drawn no bigger than the screen (the saved size is kept): a large scale left its foot below the screen's edge.
    ui.SetNextWindowSize(math.min((savedW or dw) * s, io.width), math.min((savedH or dh) * s, io.height),
      ui.Cond.Always)
  end
  local alpha = windowAlpha(key, k, false, opts, managed)
  style.Push(colors)
  ui.PushStyleVar(ui.StyleVar.WindowPadding, 10 * s, 8 * s)
  ui.PushStyleVar(ui.StyleVar.Alpha, math.max(alpha, 0.001))
  local flags = ui.WindowFlags.NoSavedSettings | ui.WindowFlags.NoResize
      | ui.WindowFlags.NoScrollbar | ui.WindowFlags.NoScrollWithMouse
  if locked then flags = flags | ui.WindowFlags.NoMove end
  if not opts.resizable then flags = flags | ui.WindowFlags.AlwaysAutoResize end
  -- the roll-up: ImGui's collapse button beside the close box, the state kept in the setting (applied every frame,
  -- so a click or a double click on the title bar, which ImGui applies after it, still toggles it). With the dock
  -- the dialog is drawn only unrolled; a click sets the setting and the next frame docks it.
  if rollable then
    ui.SetNextWindowCollapsed(rolled, ui.Cond.Always)
  else
    flags = flags | ui.WindowFlags.NoCollapse
  end
  if focus then ui.SetNextWindowFocus() end
  local failure = nil
  local visible, open = ui.Begin(windowName(k, title), opts.closable ~= false or nil, flags, rollable)
  if opts.closable == false then open = true
  elseif esc.Frame(key) then open = false end
  ui.PopStyleVar(2)
  if rollable and ui.IsWindowCollapsed() ~= rolled then ui.SetSetting(k.rolled, rolled and "" or "1") end
  -- A rolled up dialog still has its title bar.
  local wx, wy = ui.GetWindowPos()
  noteHover(key)
  if not restored and not locked and (math.abs(wx - x) >= 1 or math.abs(wy - y) >= 1) then
    ui.SetSetting(k.pos, string.format("%d,%d", math.floor(wx), math.floor(wy)))
  end
  if visible then
    do -- an opaque layer of the window colour: the scene, and the text of windows behind, showed through the window
      -- colour alone; the Opacity setting fades it with the rest
      local ww, wh = ui.GetWindowSize()
      local wc = (colors or T.color).window
      ui.DrawRectFilled(wx, wy, wx + ww, wy + wh, wc[1], wc[2], wc[3], alpha, 8)
    end
    -- fields, check boxes, combo boxes and buttons outlined in the palette's frameBorder (3:1 against the window), the
    -- window's own edge keeping its hairline
    local fb = (colors or T.color).frameBorder
    ui.PushStyleColor(ui.Col.Border, fb[1], fb[2], fb[3], fb[4])
    ui.PushStyleVar(ui.StyleVar.FrameBorderSize, 1)
    ui.PushStyleVar(ui.StyleVar.Alpha, math.max(alpha, 0.001)) -- child windows still run when fully faded
    ui.SetWindowFontScale(ownScale)
    T.ResetRightClick()
    local cx, cy = ui.GetCursorScreenPos()
    local cpx, cpy = ui.GetCursorPos()
    if opts.resizable then
      -- the contents' size from the window's
      w, h = ui.GetContentRegionAvail()
      -- The resize limits describe the outer frame. Responsive dialogs lay out their controls inside its
      -- actual content rectangle, even when the display is smaller than those limits.
      if not opts.fitContent then
        w = math.max(w, opts.resizable[1] * s)
        h = math.max(h, opts.resizable[2] * s)
      end
    end
    local ok, err = pcall(body, cx, cy, w, h, s, managed, colors)
    if not ok then failure = err end
    ui.SetCursorPos(cpx, cpy)
    local c = (colors or T.color).accent
    local windowHovered = ui.IsWindowHovered(ui.HoveredFlags.ChildWindows)
    if opts.resizable then
      -- the right and bottom edges, below the title bar and short of the corner, and the corner grip change its size
      -- (design pixels); a dialog sized to its contents has no grip
      local g = math.max(12, 14 * s)
      local ww, wh = ui.GetWindowSize()
      local gx, gy = wx + ww, wy + wh
      local e = math.max(5, 6 * s)
      local curW, curH = savedW or dw, savedH or dh
      local minW, minH = opts.resizable[1], opts.resizable[2]
      local rightActive, rightDragging = dialogEdge("##dlgright", gx - e, cy, gx, gy - g, true, gx, gy, s, c)
      if rightActive then
        local mx = ui.GetMousePos()
        local grid = snap.Grid()
        local nw = dialogExtent(key, "right", wx, ww / s, mx, minW, s, io.width, grid)
        if rightDragging then
          if grid then snap.DrawGrid(grid, c) end
          local nh = math.max(minH, curH)
          ui.SetSetting(k.size, string.format(grid and "%.3f,%.3f" or "%.0f,%.0f", nw, nh))
        end
      else
        endDialogResize(key, "right")
      end
      local bottomActive, bottomDragging = dialogEdge("##dlgbottom", wx, gy - e, gx - g, gy, false, gx, gy, s, c)
      if bottomActive then
        local _, my = ui.GetMousePos()
        local grid = snap.Grid()
        local nh = dialogExtent(key, "bottom", wy, wh / s, my, minH, s, io.height, grid)
        if bottomDragging then
          if grid then snap.DrawGrid(grid, c) end
          local nw = math.max(minW, curW)
          ui.SetSetting(k.size, string.format(grid and "%.3f,%.3f" or "%.0f,%.0f", nw, nh))
        end
      else
        endDialogResize(key, "bottom")
      end
      ui.EdgeButton("##dlgresize", gx - g, gy - g, gx, gy)
      local active, over = ui.IsItemActive(), ui.IsItemHovered()
      gx, gy = gx - 3 * s, gy - 3 * s -- (the lines clear of the rounded corner)
      if windowHovered or active then
        local a = (active or over) and 1 or 0.35
        for n = 1, 3 do
          local d = n * 3.5 * s
          ui.DrawLine(gx - d, gy, gx, gy - d, c[1], c[2], c[3], a, 1.5)
        end
      end
      if over and not active then ui.SetTooltip("Drag to resize") end
      if active then
        local mx, my = ui.GetMousePos()
        local grid = snap.Grid()
        local nw = dialogExtent(key, "corner-x", wx, ww / s, mx, minW, s, io.width, grid)
        local nh = dialogExtent(key, "corner-y", wy, wh / s, my, minH, s, io.height, grid)
        if ui.IsMouseDragging(ui.Mouse.Left) then
          if grid then snap.DrawGrid(grid, c) end
          ui.SetSetting(k.size, string.format(grid and "%.3f,%.3f" or "%.0f,%.0f", nw, nh))
        end
      else
        endDialogResize(key, "corner-x")
        endDialogResize(key, "corner-y")
      end
    end
    ui.SetCursorPos(cpx, cpy)
    if not opts.resizable then ui.Dummy(w, h) end -- the contents' size, for the auto-resize
    ui.SetWindowFontScale(1)
    ui.PopStyleVar() -- the contents' Alpha
    -- Ctrl+wheel over the window zooms it, as the menu's Scale does
    if io.ctrl and (io.wheel or 0) ~= 0 and ui.IsWindowHovered(ui.HoveredFlags.ChildWindows) then
      local scale = math.max(0.6, math.min(2.0, num(k.scale, 1.0) * 1.1 ^ io.wheel))
      ui.SetSetting(k.scale, string.format("%.3f", scale))
    end
    if ((io.alt and not T.AltRightClickTaken()) or not T.RightClickTaken()) and ui.IsMouseClicked(ui.Mouse.Right)
        and ui.IsWindowHovered(ui.HoveredFlags.ChildWindows) then
      if io.alt or not API.menus.WindowContext(screen) then ui.OpenPopup("##dialogmenu") end
    end
    if API.menus.TakeWindow(screen) then ui.OpenPopup("##dialogmenu") end
    if ui.BeginPopup("##dialogmenu") then
      ui.TextDisabled(title)
      ui.Separator()
      ui.SetNextItemWidth(180)
      local v, changed = ui.SliderFloat("Scale##dlg", num("hud.scale." .. key, 1.0), 0.6, 2.0)
      if changed then ui.SetSetting("hud.scale." .. key, string.format("%.2f", v)) end
      ui.SetNextItemWidth(180)
      v, changed = ui.SliderFloat("Opacity##dlg", num("hud.alpha." .. key, 1.0), 0.3, 1.0)
      if changed then ui.SetSetting("hud.alpha." .. key, string.format("%.2f", v)) end
      fadesMenuItem(key, opts)
      if opts.menu then
        ui.Separator()
        opts.menu()
      end
      ui.Separator()
      snap.MenuItems()
      if ui.MenuItem("Reset position") then pending[key] = "reset" end
      if ui.MenuItem("Reset size") then
        ui.SetSetting("hud.scale." .. key, "")
        if opts.resizable then ui.SetSetting("hud.size." .. key, "") end
      end
      if opts.closable ~= false then
        ui.Separator()
        if rollable and ui.MenuItem(D and "Send to dock" or "Roll up") then ui.SetSetting(k.rolled, "1") end
        if ui.MenuItem("Close") then open = false end
        esc.MenuItem(key)
      end
      ui.Separator()
      if opts.resizable then ui.TextDisabled("Drag an edge or the bottom-right corner to resize") end
      ui.TextDisabled("Ctrl+mouse wheel to zoom")
      ui.EndPopup()
    end
    ui.PopStyleVar()
    ui.PopStyleColor()
  end
  ui.End()
  style.Pop()
  if failure then error(failure, 0) end
  if not open then
    if opts.onClose then opts.onClose() else API.windows.Show(screen, false) end
  end
end

return hud
