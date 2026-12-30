-- Map: replaces the game's MapViewWnd (opened and closed by the game: the map key, the minimap, the EQ menu). The
-- zone's map in a resizable window (hs.DrawZoneMap: the stock map's lines and labels, the group, a /find path, the
-- player; north up), with:
--   * zoom with the wheel (around the cursor, or around you while following) or the buttons, Fit (the whole zone),
--     Follow (centred on you; zooming keeps it, panning stops it);
--   * dragging pans, a double click centres there;
--   * a click on an NPC's mark targets it, Shift + click walks there (the QoL tab's map clicks: hs.MapClickTarget,
--     hs.MapWalkTo);
--   * markers of your own, kept per zone (ui/settings/modern.txt, map.markers.<zone>): right-click the map to put
--     one there, or "Mark my spot"; the list at the right centres on one, renames or removes it;
--   * Auto Z (hs.MapAutoZ): the arrow sets the ranges above and below you and whether other floors fade or hide,
--     here and on the minimap;
--   * Map Pack switches which folder supplies the map, minimap and zone map;
--   * the cursor's location (as /loc gives it) and its distance from you, under the map;
--   * your zone's exits (hs.ZoneExits: where each zone line leads), and a route followed (lib/atlas.lua) as a banner
--     with the next zone and "Walk there";
--   * World: the atlas and the zone finder (lib/atlas.lua); a zone's map can be shown from there, with a bar back to
--     your own. The window opens in the view it was left in (map.view);
--   * Find (Hailstone's Find window, hs.FindNpcs; the find key opens the map on it): the zone's merchants, bankers,
--     guildmasters, other services and the server's points of interest, nearest first, with a search and a filter
--     per kind; a row clicked targets the NPC and centres the map on it, "Show path" draws the glowing guide path to
--     it, "Walk there" walks you there (the navigator), and the NPCs button marks the listed NPCs on the map.
-- The map's own editing (lines, labels, layers) is the classic map toolbar's: "Edit" opens it.
local API = hs.UI
local hud = dofile("lib/hud.lua")
local W = dofile("lib/widgets.lua")
local atlas = dofile("lib/atlas.lua")
local T = hud.T
local C = T.color
local WINDOW = "MapViewWnd"
local PACK_COMBO = "MVW_MapsDirCombobox"
local E = dofile("lib/extensions.lua")
local MC = dofile("lib/map_controls.lua")
local componentContext = {}

local SIDE_W, TOOL_H, STATUS_H = 250, 36, 24
local ZMIN, ZMAX = 1, 40

local M = { zoom = 1, follow = true, cx = nil, cy = nil, open = false, sel = nil, rename = nil, menuAt = nil, view = "zone",
  findWas = false }

local COLORS = {
  { 0.48, 0.78, 1.00 }, { 1.00, 0.80, 0.36 }, { 0.40, 0.90, 0.55 }, { 1.00, 0.42, 0.42 }, { 0.80, 0.55, 1.00 },
}
local COLOR_NAMES = { "Blue", "Gold", "Green", "Red", "Purple" }
-- the same colours as text colours (made once, not per marker per frame)
local TEXT_COLORS = {}
for k, c in ipairs(COLORS) do TEXT_COLORS[k] = { c[1], c[2], c[3], 1 } end

-- ---------------------------------------------------------------- markers
local function zoneKey() return select(2, API.map.ZoneName()) or "" end

-- The markers' setting name for this zone: made again only when the zone changes. The selected marker and the one
-- being renamed are indexes into this zone's list, so a new zone forgets them.
local keyZone, keyName = nil, nil
local function markersKey()
  local zone = zoneKey()
  if zone ~= keyZone then
    keyZone, keyName = zone, "map.markers." .. zone
    M.sel, M.rename, M.renameIndex = nil, nil, nil
  end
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

-- A fresh list of this zone's markers (the caller may change it and save it).
local function loadMarkers()
  return parseMarkers(ui.GetSetting(markersKey()) or "")
end

-- The list the open window draws: parsed again only when the zone's setting changes (every change to the list is
-- saved at once, so the setting's text is the list).
local drawn = { key = nil, raw = nil, list = nil }
local function drawnMarkers()
  local key = markersKey()
  local raw = ui.GetSetting(key) or ""
  if drawn.list == nil or drawn.key ~= key or drawn.raw ~= raw then
    drawn.key, drawn.raw, drawn.list = key, raw, parseMarkers(raw)
  end
  return drawn.list
end

local function saveMarkers(list)
  local parts = {}
  for _, m in ipairs(list) do
    local name = m.name:gsub("[|;]", " ")
    parts[#parts + 1] = string.format("%s|%.1f|%.1f|%d", name, m.x, m.y, m.color or 1)
  end
  ui.SetSetting(markersKey(), table.concat(parts, ";"))
end

local function addMarker(x, y, name)
  local list = loadMarkers()
  list[#list + 1] = { name = name or ("Marker " .. (#list + 1)), x = x, y = y, color = (#list % #COLORS) + 1 }
  saveMarkers(list)
  return #list
end

-- map units -> /loc (the original's spawn axes are the map's negated: /loc prints Y, X)
local function locOf(mx, my) return -my, -mx end

local function distance(ax, ay, bx, by)
  if not (ax and bx) then return nil end
  return math.sqrt((ax - bx) ^ 2 + (ay - by) ^ 2)
end

-- ---------------------------------------------------------------- pieces
local function drawToolButton(id, x, y, w, s, label, on, tip)
  local clicked = T.Hit(id, x, y, x + w, y + 26 * s)
  local hov = ui.IsItemHovered()
  local a = C.accent
  if on then
    ui.DrawRectFilled(x, y, x + w, y + 26 * s, a[1], a[2], a[3], 0.22, 6 * s)
    ui.DrawRect(x, y, x + w, y + 26 * s, a[1], a[2], a[3], 0.7, 6 * s, 1)
  else
    ui.DrawRectFilled(x, y, x + w, y + 26 * s, C.ink[1], C.ink[2], C.ink[3], hov and 0.09 or 0.05, 6 * s)
  end
  local _, th = T.TextSize("Ag", T.font.small)
  T.Text(x + w / 2, y + (26 * s - th) / 2, label, (on or hov) and C.text or C.muted, T.font.small, "center")
  if hov and tip then ui.SetTooltip(tip) end
  return clicked
end

-- A toolbar button as an extension component: its component id made once a button, and one draw function reading
-- the arguments set just before (E.Component calls it at once), rather than a string and a closure a button a frame.
local componentIds = {}
local pendingArgs = {}
local function drawPending()
  local p = pendingArgs
  return drawToolButton(p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8])
end
local function toolButton(id,x,y,w,s,label,on,tip)
  local cid = componentIds[id]
  if not cid then
    cid = "toolbar." .. (id:gsub("^##", ""))
    componentIds[id] = cid
  end
  local p = pendingArgs
  p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8] = id, x, y, w, s, label, on, tip
  return E.Component(WINDOW,cid,componentContext,drawPending)
end
local function mapPack(x, y, s)
  local packs, selected = API.windows.ComboInfo(WINDOW, PACK_COMBO)
  if not packs or #packs == 0 then return false end
  ui.SetCursorScreenPos(x, y)
  ui.PushFont(T.font.small)
  ui.SetNextItemWidth(170 * s)
  if ui.BeginCombo("Map Pack##map_pack", packs[selected + 1] or packs[1]) then
    for i, name in ipairs(packs) do
      local active = i - 1 == selected
      if ui.Selectable(name .. "###map_pack_" .. i, active) and not active then
        API.windows.ComboSelect(WINDOW, PACK_COMBO, i - 1)
      end
      if active then ui.SetItemDefaultFocus() end
    end
    ui.EndCombo()
  end
  ui.PopFont()
  return true
end

local function mapControls(x, y, s, showPack, showTrail)
  local rowY = y + TOOL_H * s
  local hasPack = showPack and mapPack(x, rowY, s)
  local controlsX = hasPack and x + 250 * s or x
  if showTrail then
    local trail = API.map.BreadcrumbTrail()
    if toolButton("##trail", controlsX, rowY, 126 * s, s, "Breadcrumb trail", trail,
        "Show your last 30 seconds of travel on the map and minimap") then
      API.map.BreadcrumbTrail(not trail)
    end
    controlsX = controlsX + 132 * s
  end
  local present = MC.Sync(M.view)
  if present and toolButton("##mapcontrols", controlsX, rowY, 112 * s, s, "Map controls", MC.Open(),
      "Controls supplied by installed addons") then
    MC.Toggle(M.view)
  end
  MC.Draw(M.view)
  return (hasPack or showTrail or present) and 34 or 0
end

local function markersPage(x, y, w, h, s, list, px, py, own)
  if not own then
    T.Text(x, y + 4 * s, "Your markers are on your", C.faint, T.font.small)
    T.Text(x, y + 20 * s, "own zone's map.", C.faint, T.font.small)
    return
  end
  if T.Button("##markme", x, y, x + w, y + 26 * s, s, "Mark my spot", { primary = true, enabled = px ~= nil }) then
    M.sel = addMarker(px, py)
    M.rename = M.sel
  end
  local ly = y + 36 * s
  if #list == 0 then
    T.Text(x, ly, "None yet. Right-click the map", C.faint, T.font.small)
    T.Text(x, ly + 16 * s, "to put one there.", C.faint, T.font.small)
  end
  local wx, wy = ui.GetWindowPos()
  ui.SetCursorPos(x - wx, ly - wy)
  ui.BeginChild("##markers", w, y + h - ly, false)
  local rw = ui.GetContentRegionAvail()
  local _, th = T.TextSize("Ag", T.font.small)
  for i, m in ipairs(list) do
    local rx, ry = ui.GetCursorScreenPos()
    local rh = 40 * s
    ui.InvisibleButton("##mk" .. i, rw, rh)
    local hov, on = ui.IsItemHovered(), M.sel == i
    if on then
      ui.DrawRectFilled(rx, ry, rx + rw, ry + rh, C.accent[1], C.accent[2], C.accent[3], 0.15, 6 * s)
    elseif hov then
      ui.DrawRectFilled(rx, ry, rx + rw, ry + rh, C.ink[1], C.ink[2], C.ink[3], 0.05, 6 * s)
    end
    local col = COLORS[m.color] or COLORS[1]
    ui.DrawCircleFilled(rx + 12 * s, ry + rh / 2, 5 * s, col[1], col[2], col[3], 1)
    T.Text(rx + 24 * s, ry + 4 * s, T.Fit(m.name, rw - 30 * s, T.font.small), C.text, T.font.small)
    local ly2, lx2 = locOf(m.x, m.y)
    local d = distance(m.x, m.y, px, py)
    T.Text(rx + 24 * s, ry + 6 * s + th, string.format("%d, %d%s", math.floor(ly2), math.floor(lx2),
      d and string.format("   %d away", math.floor(d)) or ""), C.faint, T.font.tiny)
    if ui.IsItemClicked(ui.Mouse.Left) then
      M.sel = i
      M.follow, M.cx, M.cy = false, m.x, m.y
      M.zoom = math.max(M.zoom, 3)
    end
    if ui.IsItemClicked(ui.Mouse.Right) then
      M.sel = i
      ui.OpenPopup("##markermenu")
      T.TakeRightClick()
    end
  end
  if ui.BeginPopup("##markermenu") then
    local m = list[M.sel or 0]
    if m then
      ui.TextDisabled(m.name)
      ui.Separator()
      if ui.MenuItem("Rename...") then M.rename = M.sel end
      if ui.BeginMenu("Colour") then
        for k, c in ipairs(COLORS) do
          if ui.MenuItem(COLOR_NAMES[k], m.color == k) then
            m.color = k
            saveMarkers(list)
          end
        end
        ui.EndMenu()
      end
      if ui.MenuItem("Remove") then
        table.remove(list, M.sel)
        saveMarkers(list)
        M.sel = nil
      end
    end
    ui.EndPopup()
  end
  ui.EndChild()
end

local viewZone -- (the Zone / World section, below)

-- ---------------------------------------------------------------- Find (hs.FindNpcs; lib/find.lua)
local FL = dofile("lib/find.lua")
local F = FL.state
local NONE = {} -- an empty list, never changed (no table a frame for "no markers" or "no NPCs")
local questText = nil -- the quest colour as a text colour, made once
local CATS = FL.CATS
local FC_IDS = {} -- the kinds' button ids, made once
for _, c in ipairs(CATS) do FC_IDS[c[1]] = "##fc" .. c[1] end
local findRows = FL.rows

-- Walk there (hs.FindNpcWalk): the navigator walks you to it; why not, in the Find page, when it cannot.
local function walkTo(row)
  local current = row and FL.current(row.id, row.token)
  if not current then return end
  local ok, why = API.find.NpcWalk(current.id, current.token)
  F.why = (not ok and why ~= "") and why or nil
end

local function selectNpc(r)
  r = FL.current(r.id, r.token)
  if not r or API.find.NpcTarget(r.id, r.token) == false then return end
  F.sel, F.selToken = r.id, r.token
  M.follow, M.cx, M.cy = false, r.x, r.y
  M.zoom = math.max(M.zoom, 3)
end

local function findPage(x, y, w, h, s, rows, own)
  local _, allowed, serverOnly, actorGuides = FL.policy()
  if not allowed then return end
  if not own then
    T.Text(x, y + 4 * s, "Find lists your own zone's", C.faint, T.font.small)
    T.Text(x, y + 20 * s, "NPCs, on its map.", C.faint, T.font.small)
    if T.Button("##findmine", x, y + 44 * s, x + w, y + 70 * s, s, "Back to my zone", { primary = true }) then
      viewZone(nil)
    end
    return
  end
  local locations = "FindLocationWnd"
  local locationList = "FLW_FindLocationList"
  local locationCount = API.windows.ListInfo(locations, locationList) or 0
  if locationCount > 0 then
    local bw = (w - 4 * s) / 2
    if toolButton("##findnpcs", x, y, bw, s, "NPCs", not F.locations) then F.locations = false end
    if toolButton("##findlocations", x + bw + 4 * s, y, bw, s, "Locations", F.locations) then F.locations = true end
    y, h = y + 33 * s, h - 33 * s
    if F.locations then
      F.hover, F.hoverToken = nil, nil
      local wx, wy = ui.GetWindowPos()
      ui.SetCursorPos(x - wx, y - wy)
      W.List(locations, locationList, w, math.max(1, h - 34 * s), {})
      W.Button(locations, "FLW_FindPathButton", "Show Path", { height = 28 * s })
      return
    end
  else
    F.locations = false
  end
  local wx, wy = ui.GetWindowPos()
  ui.SetCursorPos(x - wx, y - wy)
  ui.SetNextItemWidth(w)
  F.search = ui.InputTextWithHint("##findsearch", "Search names", F.search, 64)
  -- the kinds, two to a row
  local hidden = FL.hidden()
  local cy, cw = y + 32 * s, (w - 4 * s) / 2
  for i, c in ipairs(CATS) do
    local key = c[1]
    local bx, by = x + ((i - 1) % 2) * (cw + 4 * s), cy + ((i - 1) // 2) * 30 * s
    if toolButton(FC_IDS[key], bx, by, cw, s, FL.SHORT[key] or c[2], not hidden[key], c[2]) then
      FL.setHidden(key, not hidden[key])
    end
    local col = FL.COLORS[key]
    ui.DrawCircleFilled(bx + 9 * s, by + 13 * s, 3.5 * s, col[1], col[2], col[3], hidden[key] and 0.35 or 1)
  end
  local ly = cy + ((#CATS + 1) // 2) * 30 * s + 4 * s
  if actorGuides and API.find.CurrentTargetPath then
    local ready = API.find.CurrentTargetPath(false)
    if T.Button("##findtargetpath", x, ly, x + w, ly + 26 * s, s, "Show path to target", { enabled = ready }) then
      if API.find.CurrentTargetPath() then F.why = nil end
    end
    if ui.IsItemHovered() and not ready then ui.SetTooltip("Select a target first") end
    ly = ly + 30 * s
  end
  local footer = 34 * s
  ui.SetCursorPos(x - wx, ly - wy)
  ui.BeginChild("##findlist", w, math.max(y + h - ly - footer, 1), false)
  local rw = ui.GetContentRegionAvail()
  local _, th = T.TextSize("Ag", T.font.small)
  F.hover, F.hoverToken = nil, nil
  if #rows == 0 then
    local any = F.search:match("%S")
    T.Text(x, ly + 4 * s, any and "Nothing matches." or "Nothing to find here.", C.faint, T.font.small)
    if not any and not serverOnly then
      T.Text(x, ly + 20 * s, "No merchants, bankers or trainers.", C.faint, T.font.small)
    end
  end
  for i, r in ipairs(rows) do
    local rx, ry = ui.GetCursorScreenPos()
    local rh = 40 * s
    ui.InvisibleButton("##fn" .. i, rw, rh)
    local hov, on = ui.IsItemHovered(), FL.matches(r, F.sel, F.selToken)
    if hov then F.hover, F.hoverToken = r.id, r.token end
    if on then
      ui.DrawRectFilled(rx, ry, rx + rw, ry + rh, C.accent[1], C.accent[2], C.accent[3], 0.15, 6 * s)
    elseif hov then
      ui.DrawRectFilled(rx, ry, rx + rw, ry + rh, C.ink[1], C.ink[2], C.ink[3], 0.05, 6 * s)
    end
    local col = FL.COLORS[r.category] or FL.COLORS.poi
    ui.DrawCircleFilled(rx + 12 * s, ry + rh / 2, 5 * s, col[1], col[2], col[3], 1)
    -- quests from the server script on an NPC listed for its trade: a "!" beside its dot
    if (r.quests or 0) > 0 and r.category ~= "quest" then
      if not questText then
        local q = FL.COLORS.quest
        questText = { q[1], q[2], q[3], 1 }
      end
      T.Text(rx + 12 * s, ry + 2 * s, "!", questText, T.font.tiny, "center")
      if ui.IsItemHovered() then ui.SetTooltip("Has quests too") end
    end
    local dist = string.format("%d", math.floor(r.distance))
    local dw = T.TextSize(dist, T.font.tiny)
    T.Text(rx + 24 * s, ry + 4 * s, T.Fit(r.name, rw - 34 * s - dw, T.font.small), C.text, T.font.small)
    T.Text(rx + rw - 4 * s, ry + 6 * s, dist, C.faint, T.font.tiny, "right")
    T.Text(rx + 24 * s, ry + 6 * s + th, T.Fit(r.subtitle ~= "" and r.subtitle or r.label, rw - 30 * s, T.font.tiny),
      C.faint, T.font.tiny)
    if ui.IsItemClicked(ui.Mouse.Left) then selectNpc(r) end
    if hov and ui.IsMouseDoubleClicked(ui.Mouse.Left) then API.find.NpcPath(r.id, r.token) end
    if ui.IsItemClicked(ui.Mouse.Right) then
      F.menu = r
      ui.OpenPopup("##findmenu")
      T.TakeRightClick()
    end
  end
  if ui.BeginPopup("##findmenu") then
    local r = F.menu and FL.current(F.menu.id, F.menu.token)
    if r then
      ui.TextDisabled(r.name)
      ui.Separator()
      if ui.MenuItem("Target") then API.find.NpcTarget(r.id, r.token) end
      if ui.MenuItem("Show the path") then API.find.NpcPath(r.id, r.token) end
      if not serverOnly and ui.MenuItem("Walk there") then walkTo(r) end
      if ui.MenuItem("Centre the map here") then M.follow, M.cx, M.cy = false, r.x, r.y end
    else ui.CloseCurrentPopup() end
    ui.EndPopup()
  end
  ui.EndChild()
  -- the selected NPC: its path, a walk there, and ending the path
  local fy = y + h - footer + 6 * s
  local pathShown = API.map.FindPathShown()
  local n = (serverOnly and 1 or 2) + (pathShown and 1 or 0)
  local bw = (w - (n - 1) * 6 * s) / n
  local selected = FL.current(F.sel, F.selToken)
  local on = selected ~= nil
  if T.Button("##findpath", x, fy, x + bw, fy + 26 * s, s, "Show path", { primary = true, enabled = on }) then
    F.why = nil
    if selected then API.find.NpcPath(selected.id, selected.token) end
  end
  if not serverOnly then
    if T.Button("##findwalk", x + bw + 6 * s, fy, x + 2 * bw + 6 * s, fy + 26 * s, s, "Walk there", { enabled = on }) then
      walkTo(selected)
    end
    if ui.IsItemHovered() then ui.SetTooltip("Walks you there (any movement key stops it)") end
  end
  if pathShown and T.Button("##findend", x + (n - 1) * (bw + 6 * s), fy, x + w, fy + 26 * s, s, "End") then
    F.why = nil
    API.find.End()
  end
  if F.why then T.Text(x, fy - 16 * s, T.Fit("Can't walk there: " .. F.why, w, T.font.tiny), C.faint, T.font.tiny) end
end

-- The listed NPCs on the map (the NPCs button), and the selected or hovered one always.
local function drawNpcMarks(rows, toScreen, s, all)
  if not FL.policy() then return end
  for _, r in ipairs(rows) do
    local lit = FL.matches(r, F.sel, F.selToken) or FL.matches(r, F.hover, F.hoverToken)
    if all or lit then
      local sx, sy = toScreen(r.x, r.y)
      FL.drawMark(sx, sy, r, s, lit, lit or M.zoom >= 3, T)
    end
  end
end

-- ---------------------------------------------------------------- Zone / World
-- A zone's map in the Zone view (your own: nil).
function viewZone(short)
  API.map.ShowZone(short)
  local _, here = API.map.ZoneName()
  M.view, M.zoom, M.cx, M.cy = "zone", 1, nil, nil
  M.closedZone = nil
  ui.SetSetting("map.view", "zone")
  M.follow = short == nil or (here or ""):lower() == short:lower()
end

modern_options_destinations = modern_options_destinations or {}
modern_options_destinations[WINDOW] = function()
  local _, _, own = API.map.ZoneShown()
  if not own or M.closedZone then viewZone(nil)
  else
    M.view = "zone"
    ui.SetSetting("map.view", "zone")
  end
  M.optionsFocus = true
  API.windows.Show(WINDOW, true)
  ui.Invalidate()
end

local function openWorld(short)
  if M.view ~= "world" then
    M.view = "world"
    ui.SetSetting("map.view", "world")
    atlas.Opened()
  end
  if short then atlas.Show(short) end
end

-- The Zone / World switch at the toolbar's left; returns its width.
local function viewSwitch(x, y, s)
  local bw = 58 * s
  if toolButton("##vzone", x, y, bw, s, "Zone", M.view ~= "world", "This zone's map") then
    M.view = "zone"
    ui.SetSetting("map.view", "zone")
  end
  if toolButton("##vworld", x + bw + 2 * s, y, bw, s, "World", M.view == "world", "The atlas and the zone finder") then
    openWorld()
  end
  return 2 * bw + 14 * s
end

local function worldBody(x, y, w, h, s)
  local tx = x + viewSwitch(x, y, s)
  local side = ui.GetSetting("map.sidebar") ~= "0"
  local right = x + w - 30 * s
  -- zoom, at the right
  if toolButton("##azin", right - 34 * s, y, 30 * s, s, "+", false, "Zoom in") then
    atlas.zoom = math.min(5, atlas.zoom * 1.25)
  end
  if toolButton("##azout", right - 68 * s, y, 30 * s, s, "-", false, "Zoom out") then
    atlas.zoom = math.max(1, atlas.zoom / 1.25)
    if atlas.zoom <= 1.0001 then atlas.cx, atlas.cy = nil, nil end
  end
  local guide = "ZoneGuideWnd"
  local crumbsRight = right - 76 * s
  if API.windows.ChildState(guide, "ZGW_DataAvailable") == true then
    if toolButton("##worldguide", crumbsRight - 90 * s, y, 86 * s, s, "Zone Guide", API.windows.Shown(guide) == true) then
      API.windows.Show(guide, true)
    end
    crumbsRight = crumbsRight - 94 * s
  end
  atlas.DrawCrumbs(tx, y, s, crumbsRight - tx)
  if toolButton("##side", x + w - 30 * s, y, 30 * s, s, side and ">" or "<", false, side and "Hide the zone finder" or "Show the zone finder") then
    ui.SetSetting("map.sidebar", side and "0" or "1")
  end
  local extra = mapControls(x, y, s)
  local mx0, my0 = x, y + (TOOL_H + extra) * s
  local mx1 = x + w - (side and (SIDE_W + 12) * s or 0)
  local my1 = y + h - STATUS_H * s
  atlas.DrawView(mx0, my0, mx1, my1, s, viewZone)
  T.Text(mx0 + 4 * s, my1 + 5 * s, T.Fit("Wheel: zoom   Drag: pan   Click a region to open it, a zone to select it, double-click for its map",
    mx1 - mx0 - 8 * s, T.font.small), C.faint, T.font.small)
  if side then atlas.DrawFinder(mx1 + 12 * s, my0, SIDE_W * s, my1 - my0, s, viewZone) end
end

-- ---------------------------------------------------------------- window
local OPTS = {
  size = function() return 1000, 680 end,
  resizable = { 520, 360 },
  keepTitle = true,
  place = function(sw, sh, w, h) return sw / 2 - w / 2, sh / 2 - h / 2 end,
}
local function body(x, y, w, h, s)
  if M.view == "world" then
    M.pressAt = nil
    return worldBody(x, y, w, h, s)
  end
  local _, shownZone, own = API.map.ZoneShown()
  local list = own and drawnMarkers() or NONE
  local side = ui.GetSetting("map.sidebar") ~= "0"
  local stockNpcs, npcFind, serverOnly = FL.policy()
  local findTab = npcFind and ui.GetSetting("map.sideTab") ~= "markers"
  local showNpcs = FL.marks()
  -- Find's NPCs are your own zone's: listed and marked only on its map
  local npcs = (own and ((side and findTab) or showNpcs)) and findRows() or NONE
  -- the toolbar
  local tx = x + viewSwitch(x, y, s)
  local zoomOut = toolButton("##zout", tx, y, 30 * s, s, "-", false, "Zoom out")
  tx = tx + 34 * s
  T.Text(tx + 28 * s, y + 6 * s, string.format("x%.1f", M.zoom), C.muted, T.font.small, "center")
  tx = tx + 58 * s
  local zoomIn = toolButton("##zin", tx, y, 30 * s, s, "+", false, "Zoom in")
  tx = tx + 42 * s
  if toolButton("##fit", tx, y, 50 * s, s, "Fit", false, "The whole zone") then M.zoom, M.follow, M.cx, M.cy = 1, false, nil, nil end
  tx = tx + 54 * s
  if toolButton("##follow", tx, y, 70 * s, s, "Follow", M.follow, "Keep yourself in the middle") then M.follow = not M.follow end
  tx = tx + 74 * s
  local labels = ui.GetSetting("map.labels") ~= "0"
  if toolButton("##labels", tx, y, 70 * s, s, "Labels", labels, "The map's labels") then ui.SetSetting("map.labels", labels and "0" or "1") end
  tx = tx + 74 * s
  local showMarks = ui.GetSetting("map.showMarkers") ~= "0"
  if toolButton("##marks", tx, y, 80 * s, s, "Markers", showMarks, "Your markers on the map") then
    ui.SetSetting("map.showMarkers", showMarks and "0" or "1")
  end
  tx = tx + 84 * s
  if stockNpcs then
    if toolButton("##npcs", tx, y, 60 * s, s, "NPCs", showNpcs, "Mark the NPCs Find lists on the map") then
      ui.SetSetting("map.npcMarks", showNpcs and "0" or "1")
    end
    tx = tx + 64 * s
  end
  local autoZ = API.map.AutoZ()
  if toolButton("##autoz", tx, y, 64 * s, s, "Auto Z", autoZ, "Filter the map by your height") then API.map.AutoZ(not autoZ) end
  tx = tx + 66 * s
  if toolButton("##autozrange", tx, y, 22 * s, s, "v", false, "Set the ranges and fade or hide other floors") then ui.OpenPopup("##autozmenu") end
  if ui.BeginPopup("##autozmenu") then
    hud.AutoZControls(s)
    ui.EndPopup()
  end
  tx = tx + 26 * s
  if toolButton("##edit", tx, y, 54 * s, s, "Edit", false, "Open the map toolbar, then click a map label to select it") then
    API.windows.Show("MapToolbarWnd", true)
  end
  if toolButton("##side", x + w - 30 * s, y, 30 * s, s, side and ">" or "<", false, side and "Hide the side panel" or "Find and markers") then
    ui.SetSetting("map.sidebar", side and "0" or "1")
    if side and findTab then API.find.Open(false); M.findWas = false end
  end
  if zoomIn then M.zoom = math.min(ZMAX, M.zoom * 1.5) end
  if zoomOut then M.zoom = math.max(ZMIN, M.zoom / 1.5) end

  -- the map
  local vanillaQuery = API.map.Vanilla -- (API 1.11)
  local vanilla = type(vanillaQuery) == "function" and vanillaQuery() == true
  local extra = mapControls(x, y, s, true, own and not vanilla and API.map.BreadcrumbTrail)
  local mx0, my0 = x, y + (TOOL_H + extra) * s
  local mx1 = x + w - (side and (SIDE_W + 12) * s or 0)
  local my1 = y + h - STATUS_H * s
  ui.DrawRectFilled(mx0, my0, mx1, my1, C.mapBg[1], C.mapBg[2], C.mapBg[3], 0.95, 8 * s)
  local wx, wy = ui.GetWindowPos()
  ui.SetCursorPos(mx0 - wx, my0 - wy)
  ui.InvisibleButton("##maparea", math.max(mx1 - mx0, 1), math.max(my1 - my0, 1))
  local hovered, active = not MC.Open() and ui.IsItemHovered(), not MC.Open() and ui.IsItemActive()
  local mouseX, mouseY = ui.GetMousePos()
  local dragging = active and ui.IsMouseDragging(ui.Mouse.Left)
  local clicked = false
  if own and hovered and ui.IsMouseClicked(ui.Mouse.Left) then M.pressAt = { mouseX, mouseY } end
  if dragging then M.pressAt = nil end
  if M.pressAt and ui.IsMouseReleased(ui.Mouse.Left) then
    local p = M.pressAt
    M.pressAt = nil
    clicked = own and hovered and math.abs(mouseX - p[1]) <= 4 * s and math.abs(mouseY - p[2]) <= 4 * s
  end
  local editing = own and API.windows.Shown("MapToolbarWnd")
  ui.PushClipRect(mx0, my0, mx1, my1, true)
  ui.PushFont(T.font.small)
  local canvasDefault = false
  local k, midx, midy, px, py = E.Component(WINDOW,"map.canvas",componentContext,function()
    canvasDefault = true
    return API.map.DrawZone(mx0, my0, mx1, my1, M.zoom, M.cx, M.cy, labels, hovered, editing and clicked)
  end)
  ui.PopFont()
  local ccx, ccy = (mx0 + mx1) / 2, (my0 + my1) / 2

  local cursorX, cursorY = nil, nil
  if k and k > 0 then
    if M.follow then
      if px and M.zoom > 1.01 then M.cx, M.cy = px, py else M.cx, M.cy = midx, midy end
    end
    local cx, cy = M.cx or midx, M.cy or midy
    local function toScreen(mx, my) return ccx + (mx - cx) * k, ccy + (my - cy) * k end
    local function toMap(sx, sy) return cx + (sx - ccx) / k, cy + (sy - ccy) / k end
    -- markers, Find's NPCs and the exits; vanilla maps leave them out (the bars, buttons and text stay)
    if showMarks and not vanilla then
      for i, m in ipairs(list) do
        local sx, sy = toScreen(m.x, m.y)
        local col = COLORS[m.color] or COLORS[1]
        ui.DrawCircleFilled(sx + 1, sy + 2, 7 * s, 0, 0, 0, 0.5)
        ui.DrawCircleFilled(sx, sy, 6 * s, col[1], col[2], col[3], 1)
        ui.DrawCircle(sx, sy, 6 * s, C.ink[1], C.ink[2], C.ink[3], M.sel == i and 1 or 0.6, (M.sel == i and 2 or 1) * s)
        T.Text(sx + 9 * s, sy - 8 * s, m.name, TEXT_COLORS[m.color] or TEXT_COLORS[1], T.font.small)
      end
    end
    if not vanilla then drawNpcMarks(npcs, toScreen, s, showNpcs) end
    -- the exits (your own zone's)
    if own and not vanilla and ui.GetSetting("map.exits") ~= "0" then atlas.DrawExits(toScreen, s) end
    if hovered then cursorX, cursorY = toMap(mouseX, mouseY) end
    -- panning
    local io = ui.GetIO()
    if dragging and ((io.mouseDX or 0) ~= 0 or (io.mouseDY or 0) ~= 0) then
      M.follow = false
      M.cx, M.cy = cx - (io.mouseDX or 0) / k, cy - (io.mouseDY or 0) / k
    end
    -- zoom around the cursor
    if hovered and (io.wheel or 0) ~= 0 then
      local ax, ay = toMap(mouseX, mouseY)
      local z = math.max(ZMIN, math.min(ZMAX, M.zoom * (io.wheel > 0 and 1.25 or 0.8)))
      local k2 = k * z / M.zoom
      M.zoom = z
      if M.follow then
        -- following: zoom around you and keep following (only a drag or a double click stops it)
      elseif z > ZMIN then
        M.cx, M.cy = ax - (mouseX - ccx) / k2, ay - (mouseY - ccy) / k2
      else
        M.cx, M.cy = nil, nil
      end
    end
    if hovered and not (canvasDefault and editing) and ui.IsMouseDoubleClicked(ui.Mouse.Left) then
      M.follow = false
      M.cx, M.cy = toMap(mouseX, mouseY)
    end
    -- Outside the stock editor, ordinary clicks target NPCs and Shift + click walks.
    if clicked and not (canvasDefault and editing) then
      if io.shift then
        if API.map.WalkTo then API.map.WalkTo(mouseX, mouseY, false, 8 * s) end
      elseif API.map.ClickTarget then
        API.map.ClickTarget(mouseX, mouseY, false, 8 * s)
      end
    end
    if own and hovered and ui.IsMouseClicked(ui.Mouse.Right) and not ui.GetIO().alt then
      M.menuAt = { toMap(mouseX, mouseY) }
      ui.OpenPopup("##mapmenu")
      T.TakeRightClick()
    end
    if not M.follow and M.zoom <= ZMIN + 0.001 and not M.cx then M.cx, M.cy = nil, nil end
  elseif canvasDefault then
    T.Text(ccx, ccy - 8 * s, "No map for this zone.", C.muted, T.font.small, "center")
  end
  -- another zone's map: a bar back to yours; your own: the route followed
  if not own then
    local name = API.map.ZoneShown()
    local bx0, by0, bx1 = mx0 + 10 * s, my0 + 8 * s, mx1 - 10 * s
    ui.DrawRectFilled(bx0, by0, bx1, by0 + 34 * s, 0, 0, 0, 0.6, 8 * s)
    local _, th = T.TextSize("Ag", T.font.small)
    T.Text(bx0 + 12 * s, by0 + (34 * s - th) / 2, T.Fit("Viewing " .. (name or shownZone or ""), bx1 - bx0 - 260 * s, T.font.small),
      C.text, T.font.small)
    if T.Button("##mapback", bx1 - 120 * s, by0 + 4 * s, bx1 - 6 * s, by0 + 30 * s, s, "Back to my zone", { primary = true }) then
      viewZone(nil)
    end
    if T.Button("##mapatlas", bx1 - 236 * s, by0 + 4 * s, bx1 - 126 * s, by0 + 30 * s, s, "On the atlas") then
      openWorld(shownZone)
    end
  else
    atlas.DrawRouteBanner(mx0, my0, mx1, s, openWorld)
  end
  ui.PopClipRect()
  ui.DrawRect(mx0, my0, mx1, my1, C.ink[1], C.ink[2], C.ink[3], 0.08, 8 * s, 1)
  if ui.BeginPopup("##mapmenu") then
    local at = M.menuAt
    if not canvasDefault then M.menuAt=nil;ui.CloseCurrentPopup()
    elseif at then
      local ly, lx = locOf(at[1], at[2])
      ui.TextDisabled(string.format("Loc %d, %d", math.floor(ly), math.floor(lx)))
      ui.Separator()
      if ui.MenuItem("Put a marker here") then
        M.sel = addMarker(at[1], at[2])
        M.rename = M.sel
      end
      if ui.MenuItem("Find a path here") then API.find.MapLocation(at[1], at[2]) end
      if API.map.FindPathShown() and ui.MenuItem("End the find path") then API.find.End() end
      if ui.MenuItem("Centre here") then M.follow, M.cx, M.cy = false, at[1], at[2] end
      if ui.MenuItem("Back to me") then M.follow = true end
      ui.Separator()
      local showExits = ui.GetSetting("map.exits") ~= "0"
      if ui.MenuItem("Show the zone's exits", showExits) then ui.SetSetting("map.exits", showExits and "0" or "1") end
    end
    ui.EndPopup()
  end

  -- the status line: the cursor's location and distance, yours
  local sy = my1 + 5 * s
  if px then
    local ly, lx = locOf(px, py)
    T.Text(mx0 + 4 * s, sy, string.format("You  %d, %d", math.floor(ly), math.floor(lx)), C.muted, T.font.small)
  end
  if cursorX then
    local ly, lx = locOf(cursorX, cursorY)
    local d = distance(cursorX, cursorY, px, py)
    T.Text(mx1 - 4 * s, sy, string.format("Cursor  %d, %d%s", math.floor(ly), math.floor(lx),
      d and string.format("   %d away", math.floor(d)) or ""), C.muted, T.font.small, "right")
  end

  if side then
    local sx0, sw = mx1 + 12 * s, SIDE_W * s
    local tw = (sw - 4 * s) / 2
    if npcFind then
      local findTip = serverOnly and "NPCs the server marks as findable" or "Merchants, bankers, trainers and more"
      if toolButton("##tabfind", sx0, my0, tw, s, "Find", findTab, findTip) and not findTab then
        ui.SetSetting("map.sideTab", "find")
        API.find.Open(true); M.findWas = true
      end
      if toolButton("##tabmarks", sx0 + tw + 4 * s, my0, tw, s, "Markers", not findTab, "Your own markers") and findTab then
        ui.SetSetting("map.sideTab", "markers")
        API.find.Open(false); M.findWas = false
      end
    else
      T.Text(sx0, my0 + 6 * s, "Markers", C.text, T.font.small)
    end
    local py0 = my0 + 34 * s
    if findTab then findPage(sx0, py0, sw, my1 - py0, s, npcs, own)
    else markersPage(sx0, py0, sw, my1 - py0, s, list, px, py, own) end
  end

  -- renaming a marker
  if M.rename then
    ui.OpenPopup("##rename")
    M.renameText = (list[M.rename] or {}).name or ""
    M.renameIndex, M.rename = M.rename, nil
  end
  if ui.BeginPopup("##rename") then
    ui.Text("Marker name")
    ui.SetNextItemWidth(220 * s)
    if ui.IsWindowAppearing and ui.IsWindowAppearing() then ui.SetKeyboardFocusHere() end
    local text, enter = ui.InputText("##markername", M.renameText or "", 48, ui.InputTextFlags.EnterReturnsTrue | ui.InputTextFlags.AutoSelectAll)
    M.renameText = text
    if enter or ui.Button("OK") then
      local l = loadMarkers()
      if l[M.renameIndex] and text:match("%S") then
        l[M.renameIndex].name = text
        saveMarkers(l)
      end
      ui.CloseCurrentPopup()
    end
    ui.EndPopup()
  end
end

ui.window("Map", function()
  local _, npcFind = FL.policy()
  if not API.session.InGame() then return end
  local _, here, entry = API.map.ZoneName(true)
  if M.zoneEntry ~= entry or M.playerZone ~= here then
    M.pressAt = nil
    M.zoneEntry, M.playerZone = entry, here
    M.zoom, M.follow, M.cx, M.cy = 1, true, nil, nil
    M.closedZone = nil
    atlas.ResetView()
    if M.open and M.view == "world" then atlas.Opened() end
  end
  local shown = API.windows.Shown(WINDOW)
  -- Find (hs.FindOpen) is this window's Find page: the find key opening it shows the map on that page, closing it
  -- closes the map, and the map closing closes it.
  local findOpen = API.find.Open()
  if not npcFind then
    M.findWas = findOpen -- keep the preference and native open state; ownership retirement never calls an action
  elseif findOpen ~= M.findWas then
    M.findWas = findOpen
    if findOpen then
      ui.SetSetting("map.sidebar", "1")
      ui.SetSetting("map.sideTab", "find")
      -- Find is your own zone's: the Zone view on your own map
      local _, _, own = API.map.ZoneShown()
      if not own or M.closedZone then
        viewZone(nil)
      else
        M.view = "zone"
        ui.SetSetting("map.view", "zone")
      end
      if not shown then API.windows.Show(WINDOW, true) end
    elseif shown and ui.GetSetting("map.sideTab") ~= "markers" then
      API.windows.Show(WINDOW, false)
      shown = false
    end
  end
  if not shown then
    M.pressAt = nil
    MC.Reset()
    if M.open then
      -- The minimap draws the same map, so put your zone back until the window opens again.
      local _, short, own = API.map.ZoneShown()
      if not own then
        M.closedZone = short
        API.map.ShowZone(nil)
      end
      if npcFind and findOpen then
        API.find.Open(false)
        M.findWas = false
      end
    end
    M.open = false
    return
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
  local zone = API.map.ZoneShown() or ""
  if M.view == "world" then zone = "World" end
  if M.optionsFocus then ui.SetNextWindowFocus() M.optionsFocus = nil end
  componentContext = E.MapContext(M.view)
  hud.Dialog(WINDOW, zone ~= "" and zone or "Map", OPTS, body)
end)
