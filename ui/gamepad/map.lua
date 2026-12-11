-- Map (gamepad pack): stands in for MapViewWnd, the large map the minimap opens. The zone's map fitted to a large
-- window, north up (hs.DrawZoneMap: the stock map's lines, labels, group, /find path, compass points and player),
-- following the player until it is panned. A stick pans, LB / RB zoom out / in, Y centres on the player again,
-- X shows / hides the labels, RT turns Auto Z (hs.MapAutoZ: what is well above or below the player fades) on or off;
-- the Map Pack dropdown is reached with the D-pad. With the mouse, dragging pans and the wheel zooms.
-- Under the map (D-pad down from it), as the Modern map has them: your own markers, kept per zone in the pack's
-- settings (map.markers.<zone>, Modern's format): Mark the centre puts one at the map's centre, Markers lists them
-- (centre on one, a find path to it, rename on the keys, remove); your zone's exits on the map (hs.ZoneExits: where
-- each zone line leads; Exits shows or hides them, map.exits); and a route followed (atlas.route): Route finds a zone
-- by name on the keys (the atlas' zones, hs.AtlasIndex) and follows the fewest zone changes to it (hs.ZoneRoute), a
-- banner over the map names the next zone, whose exit stands out, and Walk walks through its zone line
-- (hs.ZoneExitWalk). Modern's World view (the atlas pages) is not here.
local API = hs.UI
local T = dofile("lib/theme.lua")
local pad = dofile("lib/pad.lua")
local W = dofile("lib/window.lua")
local C = T.C
local E = dofile("lib/extensions.lua")
local MC = dofile("lib/map_controls.lua")
local CH = dofile("lib/child.lua")
local st = CH.new() -- the markers' and the route's pickers and keyboard

local MAP = "MapViewWnd"
local PACK_COMBO = "MVW_MapsDirCombobox"
local ZOOMS = { 1, 1.5, 2.25, 3.4, 5, 7.5, 11 }
local M = {
  zoom = 1,
  follow = true, -- centred on the player
  cx = nil, cy = nil, -- the centre when panned, in map units
  labels = ui.GetSetting("map.labels", "1") == "1",
  packOpen = false,
  packFocused = false, -- the Map Pack dropdown had the focus last frame (closed)
}

-- The frame's time step for the stick's pan: ImGui's time since the map's last frame (the frame rate is an average
-- over many frames, so a hitch would pan too far or too little); held to 0.1 s after a gap.
local panAt
local function panStep()
  local now = ui.GetTime()
  local dt = (panAt and now > panAt) and math.min(now - panAt, 0.1) or 0
  panAt = now
  return dt
end

-- ---------------------------------------------------------------- markers (Modern's map.markers.<zone> format)
local MARK_COLORS = {
  { 0.48, 0.78, 1.00, 1 }, { 1.00, 0.80, 0.36, 1 }, { 0.40, 0.90, 0.55, 1 }, { 1.00, 0.42, 0.42, 1 }, { 0.80, 0.55, 1.00, 1 },
}
local keyZone, keyName = nil, nil
local function markersKey()
  local zone = select(2, API.map.ZoneName()) or ""
  if zone ~= keyZone then keyZone, keyName = zone, "map.markers." .. zone end
  return keyName
end
local function parseMarkers(raw)
  local list = {}
  for item in raw:gmatch("[^;]+") do
    local name, x, y, c = item:match("^(.-)|(-?[%d.]+)|(-?[%d.]+)|(%d+)$")
    if name then list[#list + 1] = { name = name, x = tonumber(x), y = tonumber(y), color = tonumber(c) } end
  end
  return list
end
-- The list drawn: parsed again only when the zone's setting changes (each change is saved at once).
local drawn = { key = nil, raw = nil, list = {} }
local function markers()
  local key = markersKey()
  local raw = ui.GetSetting(key) or ""
  if drawn.key ~= key or drawn.raw ~= raw then drawn.key, drawn.raw, drawn.list = key, raw, parseMarkers(raw) end
  return drawn.list
end
local function saveMarkers(list)
  local parts = {}
  for _, m in ipairs(list) do
    parts[#parts + 1] = string.format("%s|%.1f|%.1f|%d", (m.name:gsub("[|;]", " ")), m.x, m.y, m.color or 1)
  end
  ui.SetSetting(markersKey(), table.concat(parts, ";"))
end
local function addMarker(x, y)
  local list = parseMarkers(ui.GetSetting(markersKey()) or "")
  list[#list + 1] = { name = "Marker " .. (#list + 1), x = x, y = y, color = (#list % #MARK_COLORS) + 1 }
  saveMarkers(list)
end

-- ---------------------------------------------------------------- exits and the route (Modern's lib/atlas.lua)
-- The zone's exits, read again every 2 s and when the zone changes (each read makes a table an exit).
local exitCache = { at = nil, zone = nil, list = {} }
local function exits()
  local c, now = exitCache, ui.GetTime()
  local _, zone = API.map.ZoneName()
  if not c.at or now - c.at >= 2 or now < c.at or c.zone ~= zone then
    c.at, c.zone, c.list = now, zone, API.map.ZoneExits and API.map.ZoneExits() or {}
  end
  return c.list
end
local function exitTo(short)
  for _, e in ipairs(exits()) do if e.zone:lower() == short:lower() then return e end end
end
local function routeTarget()
  local t = ui.GetSetting("atlas.route")
  return t ~= nil and t ~= "" and t or nil
end
-- The route to the target, kept until the zone, the target or what is known changes.
local routeCache = { key = nil, route = nil }
local function route(target)
  if not target then return nil end
  local _, here = API.map.ZoneName()
  local server, known, limit, expansion = API.map.ZoneLinks()
  local key = target .. ":" .. (here or "") .. ":" .. tostring(server) .. ":" .. tostring(known) .. ":" ..
    tostring(limit) .. ":" .. tostring(expansion)
  if routeCache.key ~= key then routeCache.key, routeCache.route = key, API.map.ZoneRoute(target) or false end
  return routeCache.route or nil
end
-- The atlas' zones the server has ({ name, zone }), by name, read again when hs.ZoneLinks changes.
local zoneIndex = { key = nil, list = {} }
local function zones()
  local server, _, limit, expansion = API.map.ZoneLinks()
  local key = tostring(server) .. ":" .. tostring(limit) .. ":" .. tostring(expansion)
  if zoneIndex.key ~= key then
    local list, seen = {}, {}
    local raw = API.map.AtlasIndex and API.map.AtlasIndex() or {}
    for _, z in ipairs(raw.zones or {}) do
      local k = z.zone:lower()
      if not seen[k] and z.allowed ~= false then
        seen[k] = true
        list[#list + 1] = { name = z.name, zone = z.zone, find = (z.name .. " " .. z.zone):lower() }
      end
    end
    table.sort(list, function(a, b) return a.name:lower() < b.name:lower() end)
    zoneIndex.key, zoneIndex.list = key, list
  end
  return zoneIndex.list
end

local function setZoom(step)
  M.zoom = math.max(1, math.min(#ZOOMS, M.zoom + step))
end

local function mapPack(packs, selected)
  ui.SetNextItemWidth(T.px(180))
  -- Y is also an ImGui activation key, but on the map it recentres the view.
  ui.BeginDisabled(pad.yActivated(true))
  local open = ui.BeginCombo("Map Pack##map_pack", packs[selected + 1] or packs[1])
  local focused = not open and ui.IsItemFocused()
  M.packOpen = open
  if open then
    for i, name in ipairs(packs) do
      local active = i - 1 == selected
      if ui.Selectable(name .. "###map_pack_" .. i, active) then
        M.packOpen = false
        if not active then API.windows.ComboSelect(MAP, PACK_COMBO, i - 1) end
      end
      if active then ui.SetItemDefaultFocus() end
    end
    ui.EndCombo()
  end
  ui.EndDisabled()
  return open, focused
end

-- The row under the map: the markers, the exits and the route (see the top). ux, uy: the map's centre now.
local function markerMenu(i)
  local list = markers()
  local m = list[i]
  if not m then return end
  CH.choose(st, m.name, { "Centre on it", "Find a path to it", "Rename", "Remove" }, 1, function(k)
    local l = parseMarkers(ui.GetSetting(markersKey()) or "")
    local cur = l[i]
    if not cur or cur.name ~= m.name then return end -- (the list changed meanwhile)
    if k == 1 then M.follow, M.cx, M.cy = false, cur.x, cur.y
    elseif k == 2 then API.find.MapLocation(cur.x, cur.y)
    elseif k == 3 then
      CH.type(st, "Marker name", cur.name, function(t)
        local l2 = parseMarkers(ui.GetSetting(markersKey()) or "")
        local t2 = t:match("^%s*(.-)%s*$") or ""
        if l2[i] and l2[i].name == cur.name and t2 ~= "" then
          l2[i].name = t2
          saveMarkers(l2)
        end
      end, { max = 48, from = "mapmarks" })
    else
      table.remove(l, i)
      saveMarkers(l)
    end
  end, "mapmarks")
end

local function routeMenu(target)
  CH.type(st, "Find a zone (its name)", "", function(t)
    local needle = (t:match("^%s*(.-)%s*$") or ""):lower()
    local names, shorts = {}, {}
    if target then
      names[1], shorts[1] = "Stop following the route", false
    end
    if needle ~= "" then
      for _, z in ipairs(zones()) do
        if z.find:find(needle, 1, true) then
          names[#names + 1], shorts[#shorts + 1] = z.name, z.zone
          if #names >= 40 then break end
        end
      end
      if #names == (target and 1 or 0) then -- (no atlas, or nothing matched: the text as a zone's short name)
        names[#names + 1], shorts[#shorts + 1] = "The zone called \"" .. needle .. "\"", needle
      end
    end
    if #names == 0 then return end
    CH.choose(st, "Follow the route to", names, 1, function(k)
      ui.SetSetting("atlas.route", shorts[k] or "")
    end, "maproute")
  end, { max = 48, from = "maproute" })
end

local function bottomRow(x0, x1, y, h, ux, uy, target, nextHop)
  local wx, wy = ui.GetWindowPos()
  local list = markers()
  local showExits = ui.GetSetting("map.exits") ~= "0"
  local canWalk = nextHop and exitTo(nextHop.zone) ~= nil
  local n = 5
  local gap = T.px(10)
  local bw = (x1 - x0 - gap * (n - 1)) / n
  ui.SetCursorPos(x0 - wx, y - wy)
  T.font(19)
  if T.button("##mapmark", "Mark the centre", bw, h, { disabled = not ux, align = 0, sub = "A marker here" }, pad) and ux then
    addMarker(ux, uy)
  end
  ui.SameLine(0, gap)
  CH.refocus(st, "mapmarks")
  if T.button("##mapmarks", "Markers", bw, h, { disabled = #list == 0, align = 0, sub = #list .. " here" }, pad)
      and #list > 0 then
    local names = {}
    for i, m in ipairs(list) do names[i] = m.name end
    CH.choose(st, "Your markers", names, 1, markerMenu, "mapmarks")
  end
  ui.SameLine(0, gap)
  if T.button("##mapexits", "Exits", bw, h, { primary = showExits, align = 0, sub = showExits and "On" or "Off" }, pad) then
    ui.SetSetting("map.exits", showExits and "0" or "1")
  end
  ui.SameLine(0, gap)
  CH.refocus(st, "maproute")
  if T.button("##maproute", "Route", bw, h, { align = 0, sub = target or "Find a zone" }, pad) then routeMenu(target) end
  ui.SameLine(0, gap)
  if T.button("##mapwalk", "Walk", bw, h, { disabled = not canWalk, align = 0,
        sub = nextHop and ("To " .. nextHop.name) or "No route" }, pad) and canWalk then
    API.map.ZoneExitWalk(nextHop.zone)
  end
  T.unfont()
end

-- The markers and the exits on the map: toScreen(map x, y) -> screen.
local function drawOverlay(x0, y0, x1, y1, ccx, ccy, k, ux, uy, nextHop)
  local function sx(mx) return ccx + (mx - ux) * k end
  local function sy(my) return ccy + (my - uy) * k end
  ui.PushClipRect(x0, y0, x1, y1, true)
  T.font(15)
  if ui.GetSetting("map.exits") ~= "0" then
    local nextKey = nextHop and nextHop.zone:lower()
    for _, e in ipairs(exits()) do
      local isNext = e.zone:lower() == nextKey
      local c = isNext and C.accent or C.gold or C.accent
      local ax, ay, bx, by = sx(e.x0), sy(e.y0), sx(e.x1), sy(e.y1)
      if math.abs(bx - ax) < T.px(4) then ax, bx = (ax + bx) / 2 - T.px(2), (ax + bx) / 2 + T.px(2) end
      if math.abs(by - ay) < T.px(4) then ay, by = (ay + by) / 2 - T.px(2), (ay + by) / 2 + T.px(2) end
      T.rect(math.min(ax, bx), math.min(ay, by), math.max(ax, bx), math.max(ay, by), c, isNext and 0.45 or 0.22, T.px(2))
      local tw, th = ui.CalcTextSize(e.name)
      local lx, ly = sx(e.x) - tw / 2 - T.px(6), sy(e.y) - th / 2 - T.px(3)
      T.rect(lx, ly, lx + tw + T.px(12), ly + th + T.px(6), C.mapBg or C.window, 0.85, T.px(4))
      T.draw(lx + T.px(6), ly + T.px(3), e.name, c)
    end
  end
  for _, m in ipairs(markers()) do
    local px, py = sx(m.x), sy(m.y)
    local c = MARK_COLORS[m.color] or MARK_COLORS[1]
    ui.DrawCircleFilled(px, py, T.px(8), c[1], c[2], c[3], 1)
    T.draw(px + T.px(12), py - T.px(10), m.name, c)
  end
  T.unfont()
  ui.PopClipRect()
end

-- The route banner over the top of the map.
local function routeBanner(x0, y0, x1, target, r, nextHop)
  local _, here = API.map.ZoneName()
  local text, color
  if here and here:lower() == target:lower() then
    text, color = "You have arrived in " .. target .. ".", C.gold or C.accent
  elseif not nextHop then
    text, color = "No known way to " .. target .. " from here.", C.dim
  else
    local n = #r - 1
    local last = r[#r]
    text = string.format("To %s  -  %d zone%s  -  next: %s", last and last.name or target, n, n == 1 and "" or "s",
      nextHop.name)
    color = C.text
  end
  local h = T.px(44)
  local bx0, bx1, by0 = x0 + T.px(12), x1 - T.px(12), y0 + T.px(10)
  T.rect(bx0, by0, bx1, by0 + h, C.window, 0.9, T.px(10))
  T.outline(bx0, by0, bx1, by0 + h, C.accent, 0.6, T.px(10), 1)
  T.font(19)
  T.textIn(bx0 + T.px(14), by0, bx1 - T.px(14), by0 + h, T.fit(text, bx1 - bx0 - T.px(28)), color, 0)
  T.unfont()
end

ui.window("Map", function()
  if not W.shown(MAP) then
    MC.Reset()
    M.packOpen, M.packFocused = false, false
    st.kb.open, st.pick, st.edit = false, nil, nil
    return
  end
  local zone, short, entry = API.map.ZoneName(true)
  if M.zoneEntry ~= entry or M.playerZone ~= short then
    M.zoneEntry, M.playerZone = entry, short
    M.zoom, M.follow, M.cx, M.cy = 1, true, nil, nil
  end
  local hasControls = MC.Sync("zone")
  local packs, selected = API.windows.ComboInfo(MAP, PACK_COMBO)
  local hasPack = packs and #packs > 0
  local packWasOpen = M.packOpen
  M.packOpen = false
  local hints = { { "lb", "Zoom out" }, { "rb", "Zoom in" }, { "y", "Centre" },
    { "x", M.labels and "Hide labels" or "Labels" }, { "rt", API.map.AutoZ() and "Auto Z off" or "Auto Z" },
    { "a", packWasOpen and "Select" or M.packFocused and "Map pack"
      or API.map.FindPathShown() and "End find" or "Find path to centre" }, { "b", packWasOpen and "Back" or "Close" } }
  if hasControls then table.insert(hints,1,{ "lt", "Map controls" }) end
  if W.begin("Map", { w = 1500, h = 960, title = zone and zone ~= "" and zone or "Map", close = not (MC.Open() or packWasOpen),
        hints = CH.hints(st, hints) }) then
    local x0, y0, x1, y1 = W.area()
    if CH.modal(st, x0, y0, x1, y1) then
      if CH.back(st, W.finish()) then API.windows.Show(MAP, false) end
      return
    end
    local target = routeTarget()
    local r = route(target)
    local nextHop = r and #r >= 2 and r[2] or nil
    local rowH = T.px(64)
    local rowY = y1 - rowH
    y1 = rowY - T.px(12)
    local context = E.MapContext("zone")
    local controlsWasOpen = MC.Open()
    local packOpen, packFocused = false, false
    if hasPack then
      ui.SetCursorScreenPos(x0, y0)
      packOpen, packFocused = mapPack(packs, selected)
    end
    M.packFocused = packFocused -- (the next frame's A and B hints)
    -- Native ImGui navigation handles the combo. A dismiss frame still belongs to the dropdown.
    local packInput = packWasOpen or packOpen
    if hasControls then
      if hasPack then ui.SameLine() end
      if E.Component(MAP, "toolbar.mapcontrols", context, function() return ui.Button("Map controls") end)
          or (not packInput and W.pressed("lt")) then
        MC.Toggle("zone")
      end
    end
    if hasPack or hasControls then y0 = y0 + T.px(44) end
    local mapInput = not (controlsWasOpen or MC.Open() or packInput)
    local wx, wy = ui.GetWindowPos()
    ui.SetCursorPos(x0 - wx, y0 - wy)
    ui.InvisibleButton("##maparea", x1 - x0, y1 - y0, ui.ButtonFlags.EnableNav)
    ui.SetItemDefaultFocus()
    local hovered = ui.IsItemHovered()
    -- (A's find path is the map's: not while a button under it has the focus)
    local mapFocused = not (ui.IsItemFocused and not ui.IsItemFocused() and pad.navVisible())
    T.rect(x0, y0, x1, y1, C.mapBg, 1, T.px(14))
    T.font(16)
    local cx, cy = M.cx, M.cy
    local canvasDefault = false
    local k, mx, my, px, py = E.Component(MAP,"map.canvas",context,function()
      canvasDefault=true
      return API.map.DrawZone(x0, y0, x1, y1, ZOOMS[M.zoom], cx, cy, M.labels, mapInput and hovered)
    end)
    mapInput = mapInput and canvasDefault
    T.unfont()
    local ux, uy = cx or mx, cy or my
    if k and canvasDefault and ux then
      local vanilla = API.map.Vanilla and API.map.Vanilla() == true
      if not vanilla then drawOverlay(x0, y0, x1, y1, (x0 + x1) / 2, (y0 + y1) / 2, k, ux, uy, nextHop) end
    end
    if target then routeBanner(x0, y0, x1, target, r, nextHop) end
    T.outline(x0, y0, x1, y1, C.edge, 1, T.px(14), 1)
    if k then
      -- following: the player in the middle once zoomed in (the whole zone at zoom 1)
      if M.follow then
        if M.zoom > 1 and px then M.cx, M.cy = px, py else M.cx, M.cy = mx, my end
      end
      -- panning: the mouse dragging, or a stick (map units per second at full deflection)
      local io = ui.GetIO()
      local dx, dy = 0, 0
      local dt = panStep()
      if mapInput and ui.IsItemActive() and ui.IsMouseDragging(ui.Mouse.Left) then
        dx, dy = -(io.mouseDX or 0) / k, -(io.mouseDY or 0) / k
      end
      if mapInput and W.focused() and pad.connected() then
        local sx = (pad.axis("lx") or 0) + (pad.axis("rx") or 0)
        local sy = (pad.axis("ly") or 0) + (pad.axis("ry") or 0)
        local speed = (x1 - x0) * 0.8 / k * dt
        dx, dy = dx + sx * speed, dy + sy * speed
      end
      if dx ~= 0 or dy ~= 0 then
        M.follow = false
        M.cx, M.cy = (M.cx or mx) + dx, (M.cy or my) + dy
      end
      if mapInput and hovered and (io.wheel or 0) ~= 0 then setZoom(io.wheel > 0 and 1 or -1) end
    end
    if mapInput and W.pressed("lb") then setZoom(-1) end
    if mapInput and W.pressed("rb") then setZoom(1) end
    if mapInput and W.pressed("y") then M.follow = true end
    -- the find path (the stock map's right click) to the point in the middle, or ending the shown one
    if mapInput and mapFocused and not packFocused and W.pressed("a") then
      if API.map.FindPathShown() then API.find.End() elseif M.cx then API.find.MapLocation(M.cx, M.cy) end
    end
    if mapInput and W.pressed("rt") then API.map.AutoZ(not API.map.AutoZ()) end
    if mapInput and W.pressed("x") then
      M.labels = not M.labels
      ui.SetSetting("map.labels", M.labels)
    end
    -- the zoom, bottom left
    T.font(17)
    T.draw(x0 + T.px(14), y1 - T.px(32), string.format("x%g%s", ZOOMS[M.zoom], M.follow and "" or "  (panned)"), C.dim)
    T.unfont()
    MC.Draw("zone", MC.Open() and W.pressed("b"))
    bottomRow(x0, x1, rowY, rowH, ux, uy, target, nextHop)
  end
  if CH.back(st, W.finish()) then API.windows.Show(MAP, false) end
end)
