-- Box Set: Hailstone's own window (BoxLaunchWnd), the EQ menu's Box Set row. Two tabs:
--   Logged in characters: the launch from this window (hs.BoxLaunch, app/box_launcher.h): each window's state, Focus or
--     Attach, Close, Start again, and Stop / Close all. First, and shown while the launch has any.
--   Start characters: the server's box sets (hs.BoxSets): pick one, tick its characters (the ticks start from the set's
--     own and are not saved; one already online, or this window's, is greyed out) and Start them, each in a window of
--     its own or, with Box ticked, as a box with no window. Start moves to the first tab.
-- It opens by itself once in the world while windows still wait to start.
local API = hs.UI
local hud = dofile("lib/hud.lua")
local BL = dofile("lib/boxlaunch.lua")
local T = hud.T
local C = T.color
local WINDOW = "BoxLaunchWnd"

local opened = nil -- the launch it opened by itself for
local selectTab = nil -- "playing" or "start": selected on the next frame (Start moves to the logged in characters)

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
  if ui.Button(string.format("Start (%d)", p.ticked)) and setsDo("start") then selectTab = "playing" end
  ui.EndDisabled()
  if ui.IsItemHovered(ui.HoveredFlags.AllowWhenDisabled) then
    ui.SetTooltip(#p.missing > 0 and ("No saved password for " .. table.concat(p.missing, ", ")
      .. ": save them on the login screen's Box set (Passwords)")
      or "Start the ticked characters, each in a window of its own, or as a box with no window (Box)")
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
    -- (Box first: its width is the same on every row, so the names line up and have the rest of the line)
    local _, boxChanged = ui.Checkbox("Box", r.headless)
    if boxChanged then setsDo("toggleBox", i) end
    if ui.IsItemHovered(ui.HoveredFlags.AllowWhenDisabled) then
      ui.SetTooltip(r.self and "This window" or r.online and (r.headless and "Runs as a box: no window"
        or "Runs in a window of its own")
        or r.headless and "Starts as a box: no window; Attach (in Logged in characters) shows it in this window"
        or "Starts in a window of its own. Tick: as a box, with no window")
    end
    ui.SameLine(0, 16 * s)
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

local function tabFlags(name)
  return selectTab == name and ui.TabItemFlags.SetSelected or 0
end

local function drawWindow(x, y, w, h, s)
  local p = sets()
  local v = launch()
  if not (p or v) then
    ui.TextColored(C.muted[1], C.muted[2], C.muted[3], 1, "No box set was started from this window.")
    return
  end
  if ui.BeginTabBar("##boxsetTabs") then
    -- (the launch's tab only while there is one: Clear puts it away, and Start brings it back)
    if v and ui.BeginTabItem("Logged in characters", tabFlags("playing")) then
      BL.Summary(v, s)
      BL.Buttons(v, s)
      BL.Table(v, s, -1)
      ui.EndTabItem()
    end
    if p and ui.BeginTabItem("Start characters", tabFlags("start")) then
      drawSets(p, s, -1)
      ui.EndTabItem()
    end
    ui.EndTabBar()
  end
  if selectTab ~= "playing" or v then selectTab = nil end -- (kept until Start's launch shows)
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
