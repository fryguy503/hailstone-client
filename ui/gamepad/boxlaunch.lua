-- Box Set (gamepad pack): Hailstone's own BoxLaunchWnd, from More and the EQ menu. The box set launched from this
-- window (hs.BoxLaunch, app/box_launcher.h) while its character plays: one row a window with its state. A brings the
-- window to the front (or starts one that ended again), X closes it, Y stops starting more.
local API = hs.UI
local T = dofile("lib/theme.lua")
local W = dofile("lib/window.lua")
local C = T.C
local WIN = "BoxLaunchWnd"

local listState = {}
local wasShown = false

local STATE = {
  waiting = "Waiting", starting = "Starting", loggingIn = "Logging in", retrying = "Trying again",
  serverSelect = "Picking the world", characterSelect = "Character select", entering = "Entering the world",
  inWorld = "In the world", atLogin = "At the login screen", exited = "Closed", crashed = "Crashed",
}
local STATE_COLOR = { inWorld = "good", characterSelect = "good", crashed = "bad", atLogin = "bad", retrying = "bad" }

ui.window("Box Set", function()
  if not W.shown(WIN) then
    wasShown = false
    return
  end
  T.frame()
  local v = API.pregame.BoxLaunch()
  if not wasShown then listState.focusNext = 1 end
  wasShown = true
  local rows = v and v.rows or {}
  local subtitle = v and string.format("%s: %d of %d in the world", v.set, v.inWorld, #rows) or "Nothing playing"
  local hints = { { "a", "Focus / start again" }, { "x", "Close it" }, { "b", "Close" } }
  if v and v.queued then table.insert(hints, 3, { "y", "Stop starting" }) end
  if W.begin("Box Set", { w = 1300, h = 900, title = "Box Set", subtitle = subtitle, hints = hints }) then
    local x0, y0, x1, y1, cw = W.area()
    local wx, wy = ui.GetWindowPos()
    ui.SetCursorPos(x0 - wx, y0 - wy)
    local rowH = 64
    local visible = math.max(1, math.floor((y1 - y0 + T.px(10)) / (T.px(rowH) + T.px(10))))
    if #rows == 0 then
      T.font(20)
      T.draw(x0, y0 + T.px(10), "No box set was started from this window. Box sets play from the login screen.",
        C.faint)
      T.unfont()
      ui.Dummy(0, 0)
    else
      local row = W.list(WIN, listState, #rows, visible, rowH, cw, function(i, rx0, ry0, rx1, ry1)
        local r = rows[i]
        T.font(22)
        T.textIn(rx0 + T.px(18), ry0, rx1 - T.px(420), ry1 - T.px(20),
          T.fit(r.character ~= "" and r.character or r.username, rx1 - rx0 - T.px(440)), C.text, 0)
        T.unfont()
        T.font(15)
        T.textIn(rx0 + T.px(18), ry0 + T.px(28), rx1 - T.px(420), ry1,
          T.fit(r.note ~= "" and r.note or r.username, rx1 - rx0 - T.px(440)), C.dim, 0)
        T.unfont()
        T.font(18)
        T.textIn(rx1 - T.px(400), ry0, rx1 - T.px(20), ry1, STATE[r.state] or r.state,
          C[STATE_COLOR[r.state] or "dim"] or C.dim, 1)
        T.unfont()
      end, function(i)
        local r = rows[i]
        if r.running then API.pregame.BoxLaunchDo("focus", i)
        elseif not r.self then API.pregame.BoxLaunchDo("relaunch", i) end
      end)
      if row then
        local r = rows[row]
        if W.pressed("x") and r.running and not r.self then API.pregame.BoxLaunchDo("close", row) end
      end
      if v and v.queued and W.pressed("y") then API.pregame.BoxLaunchDo("stop") end
    end
  end
  if W.finish() then API.windows.Show(WIN, false) end
end)
