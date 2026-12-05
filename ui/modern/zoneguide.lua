local API = hs.UI
local hud = dofile("lib/hud.lua")
local W = dofile("lib/widgets.lua")
local K = dofile("lib/quests_kit.lua")
local T = hud.T
local C = T.color
local PATH = "ZonePathWnd"
local GUIDE = "ZoneGuideWnd"
local GUIDE_LIST = "ZGW_Zones_ListBox"

-- testing: test.draw.<screen>=1 draws the window though the game has not opened it (Zone Path without a path)
local drawKeys = {}
local function forced(win)
  local key = drawKeys[win]
  if not key then key = "test.draw." .. win; drawKeys[win] = key end
  return T.Setting(key) == "1" or nil
end

local PATH_OPTS = {
  size = function() return 280, 300 end,
  resizable = { 200, 160 },
}
local function pathBody(x, y, w, h, s)
  K.Muted("The zones on the way to your destination:", C.muted)
  ui.Dummy(0, 2 * s)
  local rows = API.windows.ListInfo(PATH, "ZPW_ZoneList") or 0
  if rows == 0 then
    ui.BeginChild("##pathempty", 0, 0, false)
    K.Empty("No path.", "Find a place in another zone to get one.")
    ui.EndChild()
  else
    W.List(PATH, "ZPW_ZoneList", 0, 0, {})
  end
end

local GUIDE_OPTS = {
  size = function() return 460, 510 end,
  resizable = { 300, 280 },
}
local search = ""
local function guideBody(_, _, _, _, s)
  local n = API.windows.ListInfo(GUIDE, GUIDE_LIST) or 0
  if n == 0 then
    K.Empty("No zone guide data.", "Use the World view in the map to browse zones.")
    return
  end
  ui.SetNextItemWidth(-1)
  search = ui.InputTextWithHint("##zonesearch", "Search zones", search, 80)
  local needle = search:lower()
  local _, h = ui.GetContentRegionAvail()
  W.List(GUIDE, GUIDE_LIST, 0, math.max(1, h - 62 * s), {
    filter = needle ~= "" and function(_, texts) return texts[1]:lower():find(needle, 1, true) ~= nil end or nil,
    filterKey = needle,
  })
  W.Button(GUIDE, "ZGW_FindPath_Btn", "Show Route", { primary = true, height = 28 * s })
  ui.SameLine()
  W.Button(GUIDE, "ZGW_ClearPath_Btn", "Clear Route", { height = 28 * s })
  local status = W.Text(GUIDE, "ZGW_RouteStatus")
  if status ~= "" then K.Muted(status) end
end

ui.window("Zone Guide", function()
  if API.session.InGame() then hud.Dialog(GUIDE, "Zone Guide", GUIDE_OPTS, guideBody) end
end)

ui.window("Zone Path", function()
  if not API.session.InGame() then return end
  PATH_OPTS.shown = forced(PATH)
  hud.Dialog(PATH, "Zone Path", PATH_OPTS, pathBody)
end)
