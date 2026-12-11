-- The zone guide's windows (gamepad pack), standing in for the stock windows and answered through them
-- (lib/model.lua, app/lua_ui_zoneguide.cpp):
--   Find (hs.FindNpcs, Hailstone's Find window in place of the game's FindLocationWnd; app/lua_ui_find.cpp)
--                                the zone's merchants, bankers, guildmasters, other services and points of interest,
--                                nearest first, one kind or all: A on one targets it and starts the path to it (the
--                                window then closes, as the game's find window did); X walks there (the navigator)
--   Zone Guide (ZoneGuideWnd)    the destinations, with a Search typed on the keys (lib/markets.lua's M.view): A or Y
--                                shows the route to one
--   Zone Path (ZonePathWnd)      the steps of the zone guide's active path (the game refuses to show it without one)
local API = hs.UI
local T = dofile("lib/theme.lua")
local pad = dofile("lib/pad.lua")
local W = dofile("lib/window.lua")
local M = dofile("lib/model.lua")
local MK = dofile("lib/markets.lua")
local C = T.C

-- ---------------------------------------------------------------- find (Hailstone's Find window, hs.FindNpcs)
local findList = { offset = 0 }
local locations, locationList, showLocations = "FindLocationWnd", "FLW_FindLocationList", false
local locationRows = {}
local findKind = 0 -- 0 all, else the index into hs.FindCategories()
local CATS = API.find.Categories and API.find.Categories() or {}
local findPolicy, findServerOnly, findPolicyName, findPolicyCustom, findPolicyStock
local findRevision, findContext, findZone = nil, nil, nil
local pathHints = { { "a", "Show the path" }, { "b", "Close" } }
local walkHints = { { "a", "Show the path" }, { "x", "Walk there" }, { "b", "Close" } }
-- The rows shown (hs.FindNpcs, of the kind picked): made again every 0.2 s, as hs.FindNpcs makes its own list
-- (each call builds a table per NPC), and at once for another kind or a new policy, zone or context (findList).
local findRows, findRowsAt, findRowsKind, findRowsList = {}, nil, nil, nil
local function shownRows(kind)
  local now = ui.GetTime()
  if not findRowsAt or now - findRowsAt >= 0.2 or now < findRowsAt or findRowsKind ~= findKind
      or findRowsList ~= findList then
    local rows = {}
    for _, r in ipairs(API.find.Npcs()) do
      if not kind or r.category == kind[1] then rows[#rows + 1] = r end
    end
    findRows, findRowsAt, findRowsKind, findRowsList = rows, now, findKind, findList
  end
  return findRows
end

local function npcFindPolicy()
  local query = API.map.Policy
  local policy = type(query) == "function" and query() or nil
  local allowed = type(policy) ~= "table" or policy.npc_find ~= false
  local serverOnly = type(policy) == "table" and policy.npc_find_server_only == true
  local name = type(policy) == "table" and policy.name or ""
  local custom = type(policy) == "table" and policy.custom_spawns == true
  local stock = type(policy) ~= "table" or policy.stock_npcs ~= false
  local revision = type(policy) == "table" and policy.revision or nil
  local context = type(policy) == "table" and policy.context or nil
  local zone = select(2, API.map.ZoneName())
  if findPolicy ~= allowed or findPolicyName ~= name or findPolicyCustom ~= custom or findPolicyStock ~= stock
      or findServerOnly ~= serverOnly
      or findRevision ~= revision or findContext ~= context or findZone ~= zone or not allowed then
    findList = { offset = 0 }
    findPolicy, findPolicyName, findPolicyCustom, findPolicyStock = allowed, name, custom, stock
    findServerOnly = serverOnly
    findRevision, findContext, findZone = revision, context, zone
  end
  return allowed, serverOnly, type(policy) == "table" and policy.actor_guides == true
end

ui.window("Find", function()
  if not API.session.InGame() or not API.find.Open() then -- (before the policy: shut, it costs nothing)
    findRowsAt = nil
    return
  end
  local allowed, serverOnly, actorGuides = npcFindPolicy()
  if not allowed then return end
  T.frame()
  if W.begin("Find", { w = 1200, h = 860, title = "Find",
        subtitle = serverOnly and "NPCs the server marks as findable" or "Merchants, bankers, trainers and more in this zone",
        hints = serverOnly and pathHints or walkHints }) then
    local x0, y0, x1, y1 = W.area()
    local wx, wy = ui.GetWindowPos()
    local bh = T.px(76)
    ui.SetCursorPos(x0 - wx, y0 - wy)
    local n = API.windows.ListInfo(locations, locationList) or 0
    if n == 0 then showLocations = false end
    local top = y0
    if n > 0 then
      if T.button("##findview", showLocations and "Showing: Locations" or "Showing: NPCs",
                  x1 - x0, bh, T.NO_OPTS, pad) then
        showLocations = not showLocations
      end
      top = top + bh + T.px(18)
      ui.SetCursorPos(x0 - wx, top - wy)
    end
    if showLocations then
      M.list(locations, locationList, locationRows, x0, top, x1, y1 - bh - T.px(10), {
        activate = function(i)
          API.windows.ListClick(locations, locationList, i - 1, "left")
          API.windows.ClickChild(locations, "FLW_FindPathButton", "left")
        end,
      })
      ui.SetCursorPos(x0 - wx, y1 - bh - wy)
      M.button(locations, "FLW_FindPathButton", "Show Path", x1 - x0, bh)
    else
      local kind = CATS[findKind]
      if T.button("##findkind", "Showing: " .. (kind and kind[2] or "Everything"), x1 - x0, bh, T.NO_OPTS, pad) then
        findKind = (findKind + 1) % (#CATS + 1)
        findList.offset = 0
      end
      local rows = shownRows(kind)
      top = top + bh + T.px(18)
      if actorGuides and API.find.CurrentTargetPath then
        ui.SetCursorPos(x0 - wx, top - wy)
        if T.button("##findtargetpath", "Show path to target", x1 - x0, bh, T.NO_OPTS, pad,
            not API.find.CurrentTargetPath(false)) and API.find.CurrentTargetPath() then
          API.find.Open(false)
        end
        top = top + bh + T.px(18)
      end
      ui.SetCursorPos(x0 - wx, top - wy)
      if #rows == 0 then
        T.font(24)
        T.draw(x0, top + T.px(10), "Nothing to find here.", C.dim)
        T.unfont()
        ui.Dummy(1, 1)
      else
        local rowH = 70
        local visible = math.max(1, math.floor((y1 - top + T.px(10)) / T.px(rowH + 10)))
        local _, th = ui.CalcTextSize("Ag") -- (once for the rows: they draw in the window's font)
        local focused = W.list("find", findList, #rows, visible, rowH, x1 - x0, function(i, rx0, ry0, rx1, ry1)
          local r = rows[i]
          local mid = (ry0 + ry1) / 2
          T.textIn(rx0 + T.px(20), mid - th, rx1 - T.px(160), mid, r.name, C.text, 0)
          T.textIn(rx0 + T.px(20), mid, rx1 - T.px(160), mid + th, r.subtitle ~= "" and r.subtitle or r.label, C.dim, 0)
          T.textIn(rx1 - T.px(150), ry0, rx1 - T.px(20), ry1, string.format("%d away", math.floor(r.distance)), C.dim, 1)
        end, function(i)
          -- as the original's find window: the path to the row, and the window goes
          local row = rows[i]
          if API.find.NpcTarget(row.id, row.token) ~= false and API.find.NpcPath(row.id, row.token) ~= false then
            API.find.Open(false)
          end
        end)
        -- X: walk there (the navigator; any movement stops it), the window closing
        if not serverOnly and focused and W.pressed("x") then
          local row = rows[focused]
          if API.find.NpcTarget(row.id, row.token) ~= false and API.find.NpcWalk(row.id, row.token) then API.find.Open(false) end
        end
      end
    end
  end
  if W.finish() then API.find.Open(false) end
end)

-- ---------------------------------------------------------------- the zone path (ZonePathWnd)
local ZW = "ZonePathWnd"
local steps = {}

local guide, guideList = "ZoneGuideWnd", "ZGW_Zones_ListBox"
local destinations = {}
local guideForm = MK.form()
local guideView = MK.view({ key = "zoneguide", text = function(r) return r.texts[1] end,
  prompt = "Show only the zones named with" })
local GUIDE_HINTS = { { "a", "Show route" }, { "y", "Show route" }, { "b", "Close" } }
local function showRoute(r)
  API.windows.ListClick(guide, guideList, r.index, "left")
  API.windows.ClickChild(guide, "ZGW_FindPath_Btn", "left")
end
local function destinationRow(r, rx0, ry0, rx1, ry1, focused, selected)
  if focused and W.pressed("y") then showRoute(r) end
  T.font(21)
  T.textIn(rx0 + T.px(18), ry0, rx1 - T.px(18), ry1, T.fit(r.texts[1] or "", rx1 - rx0 - T.px(36)),
    selected and C.accent or C.text, 0)
  T.unfont()
end
local GUIDE_LIST = { empty = "No zone guide data from this server.", emptyFiltered = "No zone matches the search.",
  view = guideView, inspect = false, onA = showRoute, draw = destinationRow, rowH = 56 }
ui.window("Zone Guide", function()
  if not W.shown(guide) then return end
  T.frame()
  if W.begin("Zone Guide", { w = 1000, h = 850, title = "Zone Guide", hints = MK.hints(guideForm, GUIDE_HINTS) }) then
    local x0, y0, x1, y1 = W.area()
    local wx, wy = ui.GetWindowPos()
    if MK.modal(guideForm, x0, y0, x1, y1) then
      MK.back(guideForm, W.finish()) -- (B takes the keyboard down)
      return
    end
    local bh = T.px(72)
    local status = M.text(guide, "ZGW_RouteStatus")
    local ly = MK.viewBar(guideForm, guideView, x0, x1, y0, { h = 56, list = destinations })
    MK.list(guide, guideList, destinations, x0, ly, x1, y1 - bh - T.px(54), GUIDE_LIST)
    if status ~= "" then T.draw(x0, y1 - bh - T.px(40), status, C.dim) end
    ui.SetCursorPos(x0 - wx, y1 - bh - wy)
    M.buttons(guide, { { "ZGW_FindPath_Btn", "Show Route" }, { "ZGW_ClearPath_Btn", "Clear Route" } }, x0, x1, bh)
  end
  if MK.back(guideForm, W.finish()) then API.windows.Show(guide, false) end
end)

ui.window("Zone Path", function()
  if not W.shown(ZW) then return end
  T.frame()
  if W.begin("Zone Path", { w = 1000, h = 800, title = "Zone Path", subtitle = "The zones on the way",
        hints = { { "b", "Close" } } }) then
    local x0, y0, x1, y1 = W.area()
    M.list(ZW, "ZPW_ZoneList", steps, x0, y0, x1, y1, { empty = "No path is set." })
  end
  if W.finish() then API.windows.Show(ZW, false) end
end)
