-- Map (gamepad pack): stands in for MapViewWnd, the large map the minimap opens. The zone's map fitted to a large
-- window, north up (hs.DrawZoneMap: the stock map's lines, labels, group, /find path, compass points and player),
-- following the player until it is panned. A stick pans, LB / RB zoom out / in, Y centres on the player again,
-- X shows / hides the labels, RT turns Auto Z on or off. The checkbox beside Map Pack hides other floors.
-- the Map Pack dropdown is reached with the D-pad. With the mouse, dragging pans and the wheel zooms.
-- Under the map (D-pad down from it), as the Modern map has them: your own markers, kept per zone in the pack's
-- settings (map.markers.<zone>, Modern's format): Mark the centre puts one at the map's centre, Markers lists them
-- (centre on one, a find path to it, rename on the keys, remove); your zone's exits on the map (hs.ZoneExits: where
-- each zone line leads; Exits shows or hides them, map.exits); and a route followed (atlas.route): Route finds a zone
-- by name on the keys (the atlas' zones, hs.AtlasIndex) and follows the fewest zone changes to it (hs.ZoneRoute), a
-- banner over the map names the next zone, whose exit stands out, and Walk walks through its zone line
-- (hs.ZoneExitWalk). World (the row's last button) is Modern's World view, the atlas pages (lib/atlas.lua): a stick
-- pans, LB / RB zoom, A on the region under the cross opens it and on a zone offers its map and its route, X goes up
-- a page, Y back to your zone's page, B back to the zone's map; the row then has Zone map, Find a zone (on the keys),
-- Up, Your zone and Stop route. A zone's map seen from there (hs.ShowZoneMap) has a banner and Y back to your own;
-- markers, exits and the find path are your own zone's. map.view keeps the view, as Modern's.
local API = hs.UI
local T = dofile("lib/theme.lua")
local pad = dofile("lib/pad.lua")
local W = dofile("lib/window.lua")
local C = T.C
local E = dofile("lib/extensions.lua")
local MC = dofile("lib/map_controls.lua")
local CH = dofile("lib/child.lua")
local atlas = dofile("lib/atlas.lua")
local st = CH.new() -- the markers' and the route's pickers and keyboard

local MAP = "MapViewWnd"
local TOOLS = "MapToolbarWnd"
local PACK_COMBO = "MVW_MapsDirCombobox"
local ZOOMS = { 1, 1.5, 2.25, 3.4, 5, 7.5, 11 }
local M = {
  zoom = 1,
  follow = true, -- centred on the player
  cx = nil, cy = nil, -- the centre when panned, in map units
  labels = ui.GetSetting("map.labels", "1") == "1",
  packOpen = false,
  packFocused = false, -- the Map Pack dropdown had the focus last frame (closed)
  view = "zone",       -- "zone" or "world" (the atlas), kept in map.view
  open = false,        -- the window was shown last frame
  closedZone = nil,    -- another zone's map shown as the window closed: shown again as it opens
}

-- A zone's map (your own: nil) in the Zone view, as Modern's viewZone.
local function viewZone(short)
  API.map.ShowZone(short)
  local _, here = API.map.ZoneName()
  M.view, M.zoom, M.cx, M.cy, M.closedZone, M.focusArea = "zone", 1, nil, nil, nil, true
  ui.SetSetting("map.view", "zone")
  M.follow = short == nil or (here or ""):lower() == short:lower()
end

-- The World view, turned to a zone's page when one is given.
local function openWorld(short)
  if M.view ~= "world" then
    M.view, M.focusArea = "world", true -- (the pad's focus onto the atlas, off the button that opened it)
    ui.SetSetting("map.view", "world")
    atlas.Opened()
  end
  if short then atlas.Show(short) end
end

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

local NO_MARKERS = {} -- (another zone's map: none; never changed)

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

-- Allow the toolbar to wrap when the window is narrower than its design size.
local function nextMapControl(x0, y0, x1, label, checkbox)
  local _, _, right = ui.GetItemRect()
  -- Include the item spacing and either the check box or the button's horizontal padding.
  if right + T.px(checkbox and 60 or 34) + ui.CalcTextSize(label) <= x1 then
    ui.SameLine()
  else
    y0 = y0 + T.px(44)
    ui.SetCursorScreenPos(x0, y0)
  end
  return y0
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

-- Map files are edited by the native toolbar, separate from the personal markers.
-- A picker's row is only a choice of tool. Recheck the host before using it.
local function endEdit()
  if not M.editing then return end
  API.windows.Show(TOOLS, false)
  M.editing, M.editPack, M.focusArea = false, nil, true
  st.pick, st.refocus = nil, nil
end

local function canEdit()
  return API.windows.ChildState(MAP, "MVW_ToolbarButton") == true
    and API.windows.ChildState(TOOLS, "MTW_SaveMapButton") == true
    and not (API.map.Vanilla and API.map.Vanilla())
end

local function useTool(child)
  if M.editing and API.windows.Shown(TOOLS) and API.windows.ChildState(TOOLS, child) == true then
    API.windows.ClickChild(TOOLS, child, "left")
  end
end

local function layers()
  local choices, ids, selected = {}, {}
  for i = 0, 3 do
    local key = "MVW_Layer" .. i
    local _, active = API.windows.ChildState(MAP, key .. "ActiveButton")
    local _, visible = API.windows.ChildState(MAP, key .. "Button")
    if active then selected = i + 1 end
    choices[i + 1], ids[i + 1] = "Edit layer " .. i .. (active and "  (active)" or ""), key .. "ActiveButton"
    choices[i + 5], ids[i + 5] = (visible and "Hide" or "Show") .. " layer " .. i, key .. "Button"
  end
  CH.choose(st, "Map layers", choices, selected, function(i)
    API.windows.ClickChild(MAP, ids[i], "left")
    if i <= 4 and not select(2, API.windows.ChildState(MAP, ids[i + 4])) then
      API.windows.ClickChild(MAP, ids[i + 4], "left")
    end
  end, "layers")
end

local GROUPS = {
  { "labels", "Labels", {
    { "Add label where you stand", "MTW_AddLabelButton" }, { "Edit selected label", "MTW_EditLabelButton" },
    { "Move selected label to you", "MTW_MoveLabelToMeButton" }, { "Remove selected label", "MTW_RemoveLabelButton" },
  } },
  { "lines", "Lines", {
    { "Start line where you stand", "MTW_StartLineButton" }, { "Add point", "MTW_AddPointButton" },
    { "End line", "MTW_EndLineButton" }, { "Auto Map", "MTW_AutoMapButton" },
    { "Remove selected lines", "MTW_RemoveLineButton" }, { "Join two selected lines", "MTW_JoinAtIntersectButton" },
  } },
  { "colours", "Colours", {
    { "New lines", "MTW_SetCurrentColorButton" }, { "Selected lines", "MTW_ChangeLineColorButton" },
    { "You", "MTW_SetMyColorButton" }, { "Group", "MTW_SetGroupColorButton" }, { "Find path", "MTW_SetPathColorButton" },
  } },
  { "clear", "Clear", {
    { "Clear active layer...", "MTW_ClearLayerButton" }, { "Clear whole map...", "MTW_ClearMapButton" },
  } },
}

local function tools(group)
  local choices = {}
  for i, item in ipairs(group[3]) do
    choices[i] = item[1]
    if item[2] == "MTW_AutoMapButton" then
      choices[i] = (select(2, API.windows.ChildState(TOOLS, item[2])) and "Stop" or "Start") .. " Auto Map"
    end
  end
  CH.choose(st, group[2], choices, 1, function(i) useTool(group[3][i][2]) end, group[1])
end

local ACTIVE = { "MVW_Layer0ActiveButton", "MVW_Layer1ActiveButton", "MVW_Layer2ActiveButton", "MVW_Layer3ActiveButton" }
local function editRow(x0, x1, y, h, cy)
  local gap = T.px(10)
  local bw = (x1 - x0 - gap * 6) / 7
  local cx, r = (x0 + x1) / 2, T.px(10)
  ui.DrawLine(cx - r, cy, cx + r, cy, 1, 1, 1, 1, 2)
  ui.DrawLine(cx, cy - r, cx, cy + r, 1, 1, 1, 1, 2)
  ui.SetCursorScreenPos(x0, y)
  T.font(19)
  local layer = "Layers"
  for i, child in ipairs(ACTIVE) do
    if select(2, API.windows.ChildState(MAP, child)) then layer = "Layer " .. (i - 1); break end
  end
  CH.refocus(st, "layers")
  if T.button("##layers", layer, bw, h, nil, pad) then layers() end
  for _, group in ipairs(GROUPS) do
    ui.SameLine(0, gap)
    CH.refocus(st, group[1])
    if T.button("##" .. group[1], group[2], bw, h, nil, pad) then tools(group) end
  end
  ui.SameLine(0, gap)
  if T.button("##savemap", "Save map", bw, h, nil, pad) then useTool("MTW_SaveMapButton") end
  ui.SameLine(0, gap)
  if T.button("##doneedit", "Done", bw, h, nil, pad) then endEdit() end
  T.unfont()
end

local function bottomRow(x0, x1, y, h, ux, uy, target, nextHop, own, shownZone, editable, pack)
  local wx, wy = ui.GetWindowPos()
  local list = own and markers() or NO_MARKERS
  local showExits = ui.GetSetting("map.exits") ~= "0"
  local canWalk = own and nextHop and exitTo(nextHop.zone) ~= nil
  local n = editable and 7 or 6
  local gap = T.px(10)
  local bw = (x1 - x0 - gap * (n - 1)) / n
  ui.SetCursorPos(x0 - wx, y - wy)
  T.font(19)
  if T.button("##mapmark", "Mark the centre", bw, h, { disabled = not ux or not own, align = 0,
        sub = own and "A marker here" or "Your zone's only" }, pad) and ux and own then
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
  if editable then
    ui.SameLine(0, gap)
    if T.button("##edit", "Edit", bw, h, { align = 0, sub = "Map layers" }, pad) then
      API.windows.ClickChild(MAP, "MVW_ToolbarButton", "left")
      if API.windows.Shown(TOOLS) then M.editing, M.editPack, M.focusArea = true, pack, true end
    end
  end
  ui.SameLine(0, gap)
  if T.button("##mapworld", "World", bw, h, { align = 0, sub = "The atlas" }, pad) then
    openWorld(not own and shownZone or nil)
  end
  T.unfont()
end

-- ---------------------------------------------------------------- the World view (lib/atlas.lua)
-- A on a zone: its map, and following the route to it (or no longer).
local function zoneMenu(e)
  local _, here = API.map.ZoneName()
  local isHere = here ~= nil and here:lower() == e.zone:lower()
  local r = atlas.RouteTo(e.zone)
  local exp = atlas.ExpansionName(e.expansion)
  local where = isHere and "You are here"
    or r and string.format("%d zone%s away%s", #r - 1, #r == 2 and "" or "s", r.assumed and " (some lines seen one way only)" or "")
    or "No known way from here"
  local following = atlas.Target() ~= nil and atlas.Target():lower() == e.zone:lower()
  local names, acts = { "Its map" }, { function() viewZone(e.zone) end }
  if following then
    names[2], acts[2] = "Stop following the route", function() ui.SetSetting("atlas.route", "") end
  elseif r and not isHere then
    names[2], acts[2] = "Follow the route here", function() ui.SetSetting("atlas.route", e.zone) end
  end
  CH.choose(st, e.name .. "  -  " .. e.region .. (exp and ("  -  " .. exp) or "") .. "  -  " .. where, names, 1,
    function(k) acts[k]() end, "mapatlas")
end

-- Find a zone: its name on the keys, then the atlas turned to it, the zone picked.
local function findZone()
  CH.type(st, "Find a zone (its name)", "", function(t)
    local needle = (t:match("^%s*(.-)%s*$") or ""):lower()
    if needle == "" then return end
    local found = atlas.Find(needle, 40)
    if #found == 0 then return end
    local names = {}
    for i, e in ipairs(found) do names[i] = e.name end
    CH.choose(st, "Show on the atlas", names, 1, function(k)
      atlas.Show(found[k].zone)
    end, "mapatlas")
  end, { max = 48, from = "mapfind" })
end

local function worldRow(x0, x1, y, h)
  local wx, wy = ui.GetWindowPos()
  local parent = atlas.Parent()
  local target = atlas.Target()
  local n = 5
  local gap = T.px(10)
  local bw = (x1 - x0 - gap * (n - 1)) / n
  ui.SetCursorPos(x0 - wx, y - wy)
  T.font(19)
  if T.button("##mapzone", "Zone map", bw, h, { align = 0, sub = "Back to the map" }, pad) then
    M.view, M.focusArea = "zone", true
    ui.SetSetting("map.view", "zone")
  end
  ui.SameLine(0, gap)
  CH.refocus(st, "mapfind")
  if T.button("##mapfind", "Find a zone", bw, h, { align = 0, sub = "By its name" }, pad) then findZone() end
  ui.SameLine(0, gap)
  if T.button("##mapup", "Up", bw, h, { disabled = not parent, align = 0,
        sub = parent and atlas.PageTitle(parent) or "The world" }, pad) and parent then
    atlas.OpenPage(parent)
  end
  ui.SameLine(0, gap)
  if T.button("##maphere", "Your zone", bw, h, { align = 0, sub = "Its page" }, pad) then
    atlas.Show(select(2, API.map.ZoneName()))
  end
  ui.SameLine(0, gap)
  if T.button("##mapstoproute", "Stop route", bw, h, { disabled = not target, align = 0,
        sub = target and atlas.ZoneTitle(target) or "None followed" }, pad) and target then
    ui.SetSetting("atlas.route", "")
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

-- Another zone's map (from the World view): a banner over the top naming it.
local function viewingBanner(x0, y0, x1, name)
  local h = T.px(44)
  local bx0, bx1, by0 = x0 + T.px(12), x1 - T.px(12), y0 + T.px(10)
  T.rect(bx0, by0, bx1, by0 + h, C.window, 0.9, T.px(10))
  T.outline(bx0, by0, bx1, by0 + h, C.accent, 0.6, T.px(10), 1)
  T.font(19)
  T.textIn(bx0 + T.px(14), by0, bx1 - T.px(14), by0 + h, T.fit("Viewing " .. (name or "") .. "  -  Y: back to your zone",
    bx1 - bx0 - T.px(28)), C.text, 0)
  T.unfont()
end

-- The World view's body (the atlas, the pad's pan, zoom and picks, the row under it). Returns whether B asked to go
-- back to the zone's map.
local function worldBody(x0, y0, x1, y1, hasControls)
  local rowH = T.px(64)
  local rowY = y1 - rowH
  y1 = rowY - T.px(12)
  local context = E.MapContext("world")
  local controlsWasOpen = MC.Open()
  if hasControls then
    ui.SetCursorScreenPos(x0, y0)
    if E.Component(MAP, "toolbar.mapcontrols", context, function() return ui.Button("Map controls") end)
        or W.pressed("lt") then
      MC.Toggle("world")
    end
    y0 = y0 + T.px(44)
  end
  local mapInput = not (controlsWasOpen or MC.Open())
  local wx, wy = ui.GetWindowPos()
  ui.SetCursorPos(x0 - wx, y0 - wy)
  CH.refocus(st, "mapatlas")
  if M.focusArea then
    ui.SetKeyboardFocusHere()
    M.focusArea = false
  end
  ui.InvisibleButton("##atlasarea", x1 - x0, y1 - y0, ui.ButtonFlags.EnableNav)
  ui.SetItemDefaultFocus()
  local hovered, active = ui.IsItemHovered(), ui.IsItemActive()
  local mapFocused = not (ui.IsItemFocused and not ui.IsItemFocused() and pad.navVisible())
  local pick, pickZone = atlas.Draw(x0, y0, x1, y1)
  M.pick, M.pickZone = pick, pickZone
  T.outline(x0, y0, x1, y1, C.edge, 1, T.px(14), 1)
  -- the page's title at the top, what the cross picks at the bottom
  T.font(22)
  T.draw(x0 + T.px(16), y0 + T.px(12), atlas.PageTitle(atlas.page), C.text)
  T.unfont()
  if pick then
    local text
    if pick.action == 2 then
      local name = pickZone and pickZone.name or (pick.tip ~= "" and pick.tip or pick.target)
      text = pickZone and not pickZone.allowed and (name .. "  -  not on this server") or name
    else
      text = pick.tip ~= "" and pick.tip or atlas.PageTitle(pick.target)
    end
    T.font(19)
    T.draw(x0 + T.px(16), y1 - T.px(36), text, C.text)
    T.unfont()
  end
  -- pan (a stick, or the mouse dragging) and zoom (LB / RB, or the wheel)
  local dt = panStep()
  if mapInput then
    local io = ui.GetIO()
    if active and ui.IsMouseDragging(ui.Mouse.Left) then atlas.Pan(-(io.mouseDX or 0), -(io.mouseDY or 0)) end
    if W.focused() and pad.connected() then
      local sx = (pad.axis("lx") or 0) + (pad.axis("rx") or 0)
      local sy = (pad.axis("ly") or 0) + (pad.axis("ry") or 0)
      local speed = (x1 - x0) * 0.6 * dt
      if sx ~= 0 or sy ~= 0 then atlas.Pan(sx * speed, sy * speed) end
    end
    if hovered and (io.wheel or 0) ~= 0 then atlas.Zoom(io.wheel) end
    if W.pressed("lb") then atlas.Zoom(-1) end
    if W.pressed("rb") then atlas.Zoom(1) end
    if W.pressed("y") and not atlas.Show(select(2, API.map.ZoneName())) then atlas.OpenPage("Default.xml") end
    if W.pressed("x") and atlas.Parent() then atlas.OpenPage(atlas.Parent()) end
    if mapFocused and W.pressed("a") and pick then
      if pick.action == 1 then
        atlas.OpenPage(pick.target)
      elseif pick.action == 2 and not (pickZone and not pickZone.allowed) then
        local e = pickZone or { zone = pick.target, name = pick.tip ~= "" and pick.tip or pick.target,
          region = atlas.PageTitle(atlas.page) }
        atlas.sel = e.zone
        zoneMenu(e)
      end
    end
  end
  MC.Draw("world", MC.Open() and W.pressed("b"))
  worldRow(x0, x1, rowY, rowH)
  return mapInput and W.pressed("b")
end

-- The pad's hints in the World view: A names what the cross picks (last frame's).
local function worldHints(hasControls)
  local p, z = M.pick, M.pickZone
  local a = not p and "Pick" or p.action == 1 and "Open"
    or (z and not z.allowed) and "Not on this server" or "Zone"
  local hints = { { "lb", "Zoom out" }, { "rb", "Zoom in" }, { "y", "Your zone" } }
  if atlas.Parent() then hints[#hints + 1] = { "x", "Up" } end
  hints[#hints + 1] = { "a", a }
  hints[#hints + 1] = { "b", "Zone map" }
  if hasControls then table.insert(hints, 1, { "lt", "Map controls" }) end
  return hints
end

ui.window("Map", function()
  if not W.shown(MAP) then
    endEdit()
    MC.Reset()
    M.packOpen, M.packFocused, M.toggleFocused = false, false, false
    st.kb.open, st.pick, st.edit = false, nil, nil
    if M.open then
      -- The minimap draws the same map, so your zone goes back until the window opens again (as Modern's).
      local _, shownZone, own = API.map.ZoneShown()
      if not own then
        M.closedZone = shownZone
        API.map.ShowZone(nil)
      end
    end
    M.open = false
    return
  end
  local zone, short, entry = API.map.ZoneName(true)
  if M.zoneEntry ~= entry or M.playerZone ~= short then
    endEdit()
    st.kb.open, st.pick, st.edit, st.refocus = false, nil, nil, nil
    M.zoneEntry, M.playerZone = entry, short
    M.zoom, M.follow, M.cx, M.cy = 1, true, nil, nil
    M.closedZone = nil
    atlas.ResetView()
    if M.open and M.view == "world" then atlas.Opened() end
  end
  if not M.open then
    M.open = true
    if M.closedZone then
      API.map.ShowZone(M.closedZone)
      M.closedZone = nil
    end
    M.view = ui.GetSetting("map.view") == "world" and "world" or "zone"
    if M.view == "world" then atlas.Opened() end
  end
  local world = M.view == "world"
  local shownName, shownZone, own = API.map.ZoneShown()
  if own == nil then own = true end
  local hasControls = MC.Sync(M.view)
  local packs, selected = API.windows.ComboInfo(MAP, PACK_COMBO)
  local pack = packs and selected and packs[selected + 1]
  local editable = not world and own and canEdit()
  if M.editing and (not editable or M.editPack ~= pack or not API.windows.Shown(TOOLS)) then endEdit() end
  local hasPack = not M.editing and not world and packs and #packs > 0
  if M.editing then hasControls = false end
  local packWasOpen = M.packOpen
  M.packOpen = false
  local hints, autoZ
  if world then
    hints = worldHints(hasControls)
  elseif M.editing then
    hints = { { "lb", "Zoom out" }, { "rb", "Zoom in" }, { "y", "Centre" },
      { "x", M.labels and "Pick lines" or "Pick labels" }, { "a", M.labels and "Select label" or "Mark line" },
      { "b", "Done editing" } }
  else
    autoZ = API.map.AutoZ()
    hints = { { "lb", "Zoom out" }, { "rb", "Zoom in" }, { "y", own and "Centre" or "Your zone" },
      { "x", M.labels and "Hide labels" or "Labels" }, { "rt", autoZ and "Auto Z off" or "Auto Z" },
      { "a", packWasOpen and "Select" or M.packFocused and "Map pack" or M.toggleFocused and "Toggle" or not own and "Select"
        or API.map.FindPathShown() and "End find" or "Find path to centre" }, { "b", packWasOpen and "Back" or "Close" } }
    if hasControls then table.insert(hints,1,{ "lt", "Map controls" }) end
  end
  local title = world and "World" or (not own and shownName) or zone
  local toZone = false
  if W.begin("Map", { w = 1500, h = 960, title = title and title ~= "" and title or "Map",
        close = not (MC.Open() or packWasOpen), hints = CH.hints(st, hints) }) then
    local x0, y0, x1, y1 = W.area()
    if CH.modal(st, x0, y0, x1, y1) then
      if CH.back(st, W.finish()) then API.windows.Show(MAP, false) end
      return
    end
    if world then
      toZone = worldBody(x0, y0, x1, y1, hasControls)
    else
      local target = own and routeTarget() or nil
      local r = route(target)
      local nextHop = r and #r >= 2 and r[2] or nil
      local rowH = T.px(64)
      local rowY = y1 - rowH
      y1 = rowY - T.px(12)
      local context = E.MapContext("zone")
      local controlsWasOpen = MC.Open()
      local vanilla = API.map.Vanilla and API.map.Vanilla() == true
      local hasTrail = own and not M.editing and not vanilla and API.map.BreadcrumbTrail
      local packOpen, packFocused = false, false
      M.toggleFocused = false
      if hasPack or hasTrail or hasControls then ui.SetCursorScreenPos(x0, y0) end
      if hasPack then
        packOpen, packFocused = mapPack(packs, selected)
        if own then
          y0 = nextMapControl(x0, y0, x1, "Hide outside Auto Z range", true)
          ui.BeginDisabled(not autoZ or pad.yActivated(true))
          local hide, changed = ui.Checkbox("Hide outside Auto Z range", API.map.AutoZHide())
          M.toggleFocused = ui.IsItemFocused()
          if changed then API.map.AutoZHide(hide) end
          ui.EndDisabled()
        end
      end
      if hasTrail then
        if hasPack then y0 = nextMapControl(x0, y0, x1, "Breadcrumb trail", true) end
        ui.BeginDisabled(pad.yActivated(true))
        local trail, changed = ui.Checkbox("Breadcrumb trail", API.map.BreadcrumbTrail())
        M.toggleFocused = M.toggleFocused or ui.IsItemFocused()
        if changed then API.map.BreadcrumbTrail(trail) end
        ui.EndDisabled()
      end
      M.packFocused = packFocused -- (the next frame's A and B hints)
      -- Native ImGui navigation handles the combo. A dismiss frame still belongs to the dropdown.
      local packInput = packWasOpen or packOpen
      if hasControls then
        if hasPack or hasTrail then y0 = nextMapControl(x0, y0, x1, "Map controls") end
        if E.Component(MAP, "toolbar.mapcontrols", context, function() return ui.Button("Map controls") end)
            or (not packInput and W.pressed("lt")) then
          MC.Toggle("zone")
        end
      end
      if hasPack or hasTrail or hasControls then y0 = y0 + T.px(44) end
      local mapInput = not (controlsWasOpen or MC.Open() or packInput)
      local wx, wy = ui.GetWindowPos()
      ui.SetCursorPos(x0 - wx, y0 - wy)
      if M.focusArea then
        ui.SetKeyboardFocusHere()
        M.focusArea = false
      end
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
        local pick = M.editing and mapInput and mapFocused and W.pressed("a")
        return API.map.DrawZone(x0, y0, x1, y1, ZOOMS[M.zoom], cx, cy, M.labels, mapInput and hovered, false, pick)
      end)
      mapInput = mapInput and canvasDefault
      T.unfont()
      local ux, uy = cx or mx, cy or my
      if own and k and canvasDefault and ux and not vanilla then
        drawOverlay(x0, y0, x1, y1, (x0 + x1) / 2, (y0 + y1) / 2, k, ux, uy, nextHop)
      end
      if not own then viewingBanner(x0, y0, x1, shownName)
      elseif target then routeBanner(x0, y0, x1, target, r, nextHop) end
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
      if mapInput and W.pressed("y") then
        if own then M.follow = true else viewZone(nil) end
      end
      -- the find path (the stock map's right click) to the point in the middle, or ending the shown one
      if own and not M.editing and mapInput and mapFocused and not packFocused and not M.toggleFocused and W.pressed("a") then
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
      if M.editing and (not canvasDefault or not k) then endEdit() end
      if M.editing then
        editRow(x0, x1, rowY, rowH, (y0 + y1) / 2)
      else
        bottomRow(x0, x1, rowY, rowH, ux, uy, target, nextHop, own, shownZone, editable and k and mapInput, pack)
      end
    end
  end
  if CH.back(st, W.finish()) then
    if M.editing then
      endEdit()
    elseif toZone then
      M.view, M.focusArea = "zone", true
      ui.SetSetting("map.view", "zone")
    else
      API.windows.Show(MAP, false)
    end
  end
end)
