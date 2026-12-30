-- Minimap: a frame of this UI's own (no stock window), from the gamepad UI's (ui/gamepad/hud.lua). The zone map in a
-- circle around the player (hs.DrawMinimap: the map window's lines, the group, a /find path; what the stock map shows,
-- no other players or NPCs), the zone's name above it and the game clock below. A click opens the map window (a click
-- on an NPC's mark targets it, Shift + click walks there: the QoL tab's map clicks), the wheel or + / - zoom, a right
-- click turns rotation with the player on or off; Alt+right-click the frame's menu (which also has Auto Z and its
-- ranges above and below you, hud.AutoZControls).
-- Shown or hidden from any frame's menu (All frames > Minimap: hud.minimap).
local API = hs.UI
local hud = dofile("lib/hud.lua")
local FL = dofile("lib/find.lua")
local T = hud.T
local C = T.color

-- The circle's radius in map units, closest first. The four closest spread a camp's NPCs apart enough to click one.
local RANGES = { 40, 60, 80, 100, 150, 225, 300, 600, 1200, 2400 }
local DEFAULT_RANGE = 600
local OLD_RANGES = { 150, 300, 600, 1200, 2400 } -- minimap.zoom, a place in this list, before minimap.range
local NO_ROWS = {}
local MOVE_STEP = 0.01 -- map units: a position still settling is not a move

-- The saved range (minimap.range) as a place in RANGES: the nearest. Without one, the old minimap.zoom's range.
local function zoom()
  local want = tonumber(ui.GetSetting("minimap.range"))
  if not want then
    local old = tonumber(ui.GetSetting("minimap.zoom"))
    want = old and OLD_RANGES[math.floor(old)] or DEFAULT_RANGE
  end
  local best, bestD = 1, math.huge
  for i, r in ipairs(RANGES) do
    local d = math.abs(r - want)
    if d < bestD then best, bestD = i, d end
  end
  return best
end
local function setZoom(step) ui.SetSetting("minimap.range", RANGES[math.max(1, math.min(#RANGES, zoom() + step))]) end
local function rotating() return ui.GetSetting("minimap.rotate") == "1" end

local function clock()
  local h, m = API.session.GameTime()
  if not h then return nil end
  local h12 = h % 12
  if h12 == 0 then h12 = 12 end
  return string.format("%d:%02d %s", h12, m, h < 12 and "AM" or "PM")
end

-- A small round button on the ring; true when clicked.
local function ringButton(id, cx, cy, r, label, s)
  local clicked = T.Hit(id, cx - r, cy - r, cx + r, cy + r)
  local hov = ui.IsItemHovered()
  ui.DrawCircleFilled(cx, cy, r, C.panel[1], C.panel[2], C.panel[3], 0.95)
  ui.DrawCircle(cx, cy, r, C.accent[1], C.accent[2], C.accent[3], hov and 0.9 or 0.35, 1.5 * s)
  local _, th = T.TextSize(label, T.font.normal)
  T.Text(cx, cy - th / 2 - 1 * s, label, hov and C.accent or C.text, T.font.normal, "center")
  return clicked
end

local WINDOW_OPTS = {
  shown = function() return ui.GetSetting("hud.minimap") ~= "0" end,
  frameFade = dofile("lib/idle_fade.lua").frame("Minimap"),
  size = function() return 200, 248 end,
  panel = false,
  menu = function()
    if ui.MenuItem("Rotate with the player", rotating()) then ui.SetSetting("minimap.rotate", rotating() and "0" or "1") end
    ui.Separator()
    hud.AutoZControls(hud.Scale())
    ui.Separator()
    if ui.MenuItem("Hide") then ui.SetSetting("hud.minimap", "0") end
  end,
}
local lastZone, lastEntry, lastRange, lastRotate, lastMarks, lastSelection, lastToken
local lastX, lastY
local function drawWindow(x, y, w, h, s)
  local cx = x + w / 2
  local r = 86 * s
  local cy = y + 30 * s + r
  -- the zone's name, on the world (no panel or drop shadow): light text with a dark shadow on every palette
  local watch = WINDOW_OPTS.idleFade and WINDOW_OPTS.idleFade.fadeChange
  local zone, _, entry = API.map.ZoneName(watch)
  zone = zone or ""
  if zone ~= "" then
    local name = T.Fit(zone, w - 24 * s, T.font.small)
    T.Text(cx, y + 4 * s, name, C.barText, T.font.small, "center", nil, C.barShadow)
  end
  -- a light backdrop under the map: the chat window's panel (T.Panel at its resting 0.7) as a disc
  local r0, g0, b0, a0 = T.rgba(C.shadow, 0.8 * 0.7)
  ui.DrawCircleFilled(cx + 1 * s, cy + 3 * s, r + 2 * s, r0, g0, b0, a0)
  r0, g0, b0, a0 = T.rgba(C.panel, 0.7)
  ui.DrawCircleFilled(cx, cy, r, r0, g0, b0, a0)
  r0, g0, b0, a0 = T.rgba(C.border, 0.7)
  ui.DrawCircle(cx, cy, r, r0, g0, b0, a0, 1)
  T.Hit("##minimap", cx - r, cy - r, cx + r, cy + r)
  local dragged = hud.DragItem() -- a drag moves the frame
  -- The mouse only over the ring (a cached HUD keeps the minimap otherwise: ui.GetMousePos draws it on every
  -- refresh, and a hovered window draws on every move anyway).
  local overRing = ui.IsItemHovered()
  local mx, my
  if overRing then mx, my = ui.GetMousePos() end
  local hovered = overRing and (mx - cx) ^ 2 + (my - cy) ^ 2 <= r * r
  local range, rotate = RANGES[zoom()], rotating()
  local nx, ny, pmx, pmy, k = API.map.DrawMinimap(cx, cy, r, range, rotate)
  local F, all = FL.state, FL.marks()
  -- Retire retained actor state promptly, without asking the host for NPCs when this minimap uses none.
  local rows = (all or F.sel or F.hover or F.menu or F.why) and FL.rows() or NO_ROWS
  -- The player's own movement, a new zone or a changed map choice matters. Turning, moving marks and the clock do not.
  if watch then
    local moved = pmx and lastX and (math.abs(pmx - lastX) > MOVE_STEP or math.abs(pmy - lastY) > MOVE_STEP)
    if moved or not (pmx and lastX) then lastX, lastY = pmx, pmy end
    if lastRange and (moved or lastZone ~= zone or lastEntry ~= entry or lastRange ~= range or lastRotate ~= rotate
        or lastMarks ~= all or lastSelection ~= F.sel or lastToken ~= F.selToken) then
      hud.FadeChanged("Minimap")
    end
    lastZone, lastEntry, lastRange, lastRotate = zone, entry, range, rotate
    lastMarks, lastSelection, lastToken = all, F.sel, F.selToken
  else
    lastRange, lastX = nil, nil
  end
  -- the Find window's NPCs (lib/find.lua): as the map marks them, inside the ring; not on vanilla maps
  local vanillaQuery = API.map.Vanilla -- (API 1.11)
  if FL.policy() and pmx and k and not (type(vanillaQuery) == "function" and vanillaQuery() == true) then
    if all or F.sel then
      local sn, cs = nx, -ny -- north's screen direction is (sin, -cos) of the turn
      for _, row in ipairs(rows) do
        local lit = FL.matches(row, F.sel, F.selToken) or FL.matches(row, F.hover, F.hoverToken)
        if all or lit then
          local dx, dy = (row.x - pmx) * k, (row.y - pmy) * k
          local sx, sy = dx * cs - dy * sn, dx * sn + dy * cs
          if sx * sx + sy * sy <= (r - 4 * s) ^ 2 then FL.drawMark(cx + sx, cy + sy, row, s * 0.85, lit, false) end
        end
      end
    end
  end
  ui.DrawCircle(cx, cy, r, C.accent[1], C.accent[2], C.accent[3], 0.35, 1.5 * s)
  -- north on the ring
  if nx then
    local px, py = cx + nx * r, cy + ny * r
    ui.DrawCircleFilled(px, py, 10 * s, C.panel[1], C.panel[2], C.panel[3], 1)
    ui.DrawCircle(px, py, 10 * s, C.danger[1], C.danger[2], C.danger[3], 0.9, 1.5 * s)
    local _, th = T.TextSize("N", T.font.small)
    T.Text(px, py - th / 2, "N", C.danger, T.font.small, "center")
  end
  if hovered then
    -- the QoL tab's map clicks (docs/dev-ui.md "QoL tab"), which the host refuses while a switch is off
    local npc = API.map.NpcAt and API.map.NpcAt(mx, my, true, 8 * s)
    local clickTarget = npc and API.settings.Option("qol_map_click_target") == 1
    local shiftWalk = API.settings.Option("qol_map_shift_nav") == 1
    ui.SetTooltip(string.format("%s\n%s   Wheel: zoom (range %d)\n%sRight-click: %s", zone,
      clickTarget and "Click: target" or "Click: the map", range,
      shiftWalk and "Shift-click: walk there\n" or "", rotate and "north up" or "turn with the player"))
    local wheel = ui.GetIO().wheel or 0
    if wheel ~= 0 then setZoom(wheel > 0 and -1 or 1) end
    if ui.IsMouseReleased(ui.Mouse.Left) and not dragged then
      if ui.GetIO().shift and shiftWalk and API.map.WalkTo then
        API.map.WalkTo(mx, my, true, 8 * s)
      elseif not (clickTarget and API.map.ClickTarget(mx, my, true, 8 * s)) then
        API.windows.Show("MapViewWnd", true)
      end
    end
    if ui.IsMouseClicked(ui.Mouse.Right) and not ui.GetIO().alt then
      ui.SetSetting("minimap.rotate", rotate and "0" or "1")
      T.TakeRightClick()
    end
  end
  -- zoom on the lower right of the ring, the clock below (on the world, like the zone's name)
  local a1, a2 = math.rad(35), math.rad(58)
  if ringButton("##zoomin", cx + math.cos(a1) * (r + 2 * s), cy + math.sin(a1) * (r + 2 * s), 12 * s, "+", s) then setZoom(-1) end
  if ringButton("##zoomout", cx + math.cos(a2) * (r + 2 * s), cy + math.sin(a2) * (r + 2 * s), 12 * s, "-", s) then setZoom(1) end
  local t = clock()
  if t then
    T.Text(cx, cy + r + 11 * s, t, C.barText, T.font.small, "center", nil, C.barShadow)
  end
end

ui.window("Minimap", function()
  FL.policy()
  if not API.session.InGame() then return end
  hud.Window(nil, "Minimap", WINDOW_OPTS, drawWindow)
end)
