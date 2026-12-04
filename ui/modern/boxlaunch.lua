-- Box Set: Hailstone's own window (BoxLaunchWnd), the EQ menu's Box Set row. At the top, the server's box sets
-- (hs.BoxSets): pick one, tick its characters (the ticks start from the set's own and are not saved; one already
-- online, or this window's, is greyed out) and Start them, each in a window of its own. Below, the launch from this
-- window (hs.BoxLaunch, app/box_launcher.h): each window's state, Focus, Close, Start again, and Stop / Close all.
-- It opens by itself once in the world while windows still wait to start.
local API = hs.UI
local hud = dofile("lib/hud.lua")
local BL = dofile("lib/boxlaunch.lua")
local T = hud.T
local C = T.color
local WINDOW = "BoxLaunchWnd"

local opened = nil -- the launch it opened by itself for

-- hs.BoxLaunch with the last view's revision answers true while nothing changed: the view is built anew only when
-- the launch changes, not each frame (this runs each frame in the world, shown or not).
local rev, cached
local function launch()
  local r = API.pregame.BoxLaunch(rev)
  if r == true then return cached end
  cached, rev = r, r and r.revision
  return r
end

-- hs.BoxSets the same way; it is read only while the window is shown (the client reads the status files then).
local setsRev, setsCached
local function sets()
  local r = API.pregame.BoxSets(setsRev)
  if r == true then return setsCached end
  setsCached, setsRev = r, r and r.revision
  return r
end

local WINDOW_OPTS = {
  size = function() return 560, 520 end,
  resizable = { 420, 300 },
}

local function setsDo(action, i) return API.pregame.BoxSetsDo(action, i) end

-- The set picker, its characters with their ticks, and Start.
local function drawSets(p, s, height)
  if p.blocked ~= "" then
    ui.TextColored(C.muted[1], C.muted[2], C.muted[3], 1, p.blocked)
    return
  end
  ui.SetNextItemWidth(200 * s)
  if ui.BeginCombo("##boxset", p.sets[p.selected] or "") then
    for i, name in ipairs(p.sets) do
      if ui.Selectable(name .. "##set" .. i, i == p.selected) then setsDo("pick", i) end
    end
    ui.EndCombo()
  end
  ui.SameLine()
  if ui.SmallButton("All") then setsDo("all", true) end
  ui.SameLine()
  if ui.SmallButton("None") then setsDo("all", false) end
  ui.SameLine()
  ui.BeginDisabled(p.ticked == 0 or #p.missing > 0)
  if ui.Button(string.format("Start (%d)", p.ticked)) then setsDo("start") end
  ui.EndDisabled()
  if ui.IsItemHovered(ui.HoveredFlags.AllowWhenDisabled) then
    ui.SetTooltip(#p.missing > 0 and ("No saved password for " .. table.concat(p.missing, ", ")
      .. ": save them on the login screen's Box set (Passwords)")
      or "Start the ticked characters, each in a window of its own")
  end
  if p.status.text ~= "" then
    local col = p.status.error and C.danger or C.muted
    ui.TextColored(col[1], col[2], col[3], 1, p.status.text)
  end
  ui.BeginChild("##boxsetrows", 0, height, true)
  for i, r in ipairs(p.rows) do
    ui.PushID(i)
    local fixed = r.online or r.self
    ui.BeginDisabled(fixed)
    local name = r.character ~= "" and r.character or (r.username .. " (character select)")
    local _, changed = ui.Checkbox(name, r.on)
    if changed then setsDo("toggle", i) end
    if r.self or r.online then
      ui.SameLine()
      ui.TextColored(C.faint[1], C.faint[2], C.faint[3], 1, r.self and "This window" or "Online")
    elseif r.tag ~= "" then
      ui.SameLine()
      ui.TextColored(C.faint[1], C.faint[2], C.faint[3], 1, r.tag)
    end
    ui.EndDisabled()
    if ui.IsItemHovered(ui.HoveredFlags.AllowWhenDisabled) then
      ui.SetTooltip(r.username .. (r.world ~= "" and ("  \194\183  " .. r.world) or ""))
    end
    ui.PopID()
  end
  ui.EndChild()
end

local function drawWindow(x, y, w, h, s)
  local p = sets()
  local v = launch()
  if p then drawSets(p, s, v and 160 * s or -1) end
  if not v then
    if not p then
      ui.TextColored(C.muted[1], C.muted[2], C.muted[3], 1, "No box set was started from this window.")
    end
    return
  end
  ui.Separator()
  BL.Summary(v, s)
  BL.Buttons(v, s)
  BL.Table(v, s, -1)
end

ui.window("Box Set", function()
  if not API.session.InGame() then return end
  local v = launch()
  if v and v.queued and opened ~= v.set then
    opened = v.set
    API.windows.Show(WINDOW, true)
  end
  hud.Dialog(WINDOW, "Box Set", WINDOW_OPTS, drawWindow)
end)
