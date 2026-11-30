-- Box Set: Hailstone's own window (BoxLaunchWnd), the EQ menu's Box Set row. The box set launched from this window
-- (hs.BoxLaunch, app/box_launcher.h) while its character plays: each window's state, Focus, Close, Start again, and
-- Stop / Close all. It opens by itself once in the world while windows still wait to start.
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

local WINDOW_OPTS = {
  size = function() return 560, 380 end,
  resizable = { 420, 220 },
}

local function drawWindow(x, y, w, h, s)
  local v = launch()
  if not v then
    ui.TextColored(C.muted[1], C.muted[2], C.muted[3], 1, "No box set was started from this window.")
    ui.TextColored(C.faint[1], C.faint[2], C.faint[3], 1, "Box sets are played from the login screen's Box set.")
    return
  end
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
