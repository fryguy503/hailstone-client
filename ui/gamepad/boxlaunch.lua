-- Box Set (gamepad pack): Hailstone's own BoxLaunchWnd, from More and the EQ menu. Two pages, LB / RB between them.
-- Logged in characters (first while there are any): the box set launched from this window (hs.BoxLaunch,
-- app/box_launcher.h), one row a window with its state. A brings the window to the front or attaches to a box (or
-- starts one that ended again), X closes it, Y stops starting more.
-- Start characters (hs.BoxSets): the server's box sets, X the next one; its characters, A ticks one (the ticks start
-- from the set's own and are not saved; one already online, or this window's, is greyed out), Y starts the ticked
-- ones, each in a window of its own, and moves to the logged in characters. RT starts the focused one as a box, with no
-- window, or in a window again (not saved either).
local API = hs.UI
local T = dofile("lib/theme.lua")
local W = dofile("lib/window.lua")
local C = T.C
local WIN = "BoxLaunchWnd"

local listState = {}
local setsState = {}
local wasShown = false
local focusedPick = nil -- the sets page's focused row last frame (its RT hint)
local focusedRow = nil -- the playing list's focused row last frame (its RT hint)
local page = nil -- 1 sets, 2 playing (nil: chosen when the window opens)

local STATE = {
  waiting = "Waiting", starting = "Starting", loggingIn = "Logging in", retrying = "Trying again",
  serverSelect = "Picking the world", characterSelect = "Character select", entering = "Entering the world",
  inWorld = "In the world", camping = "Camping", atLogin = "At the login screen", exited = "Closed", crashed = "Crashed",
}
local STATE_COLOR = { inWorld = "good", camping = "good", characterSelect = "good", crashed = "bad", atLogin = "bad", retrying = "bad" }

local function drawSets(p, x0, y0, y1, cw)
  local rowH = 64
  local visible = math.max(1, math.floor((y1 - y0 + T.px(10)) / (T.px(rowH) + T.px(10))))
  local message = p.blocked ~= "" and p.blocked or (p.status.text ~= "" and p.status.text or nil)
  if #p.rows == 0 or p.blocked ~= "" then
    T.font(20)
    T.draw(x0, y0 + T.px(10), message or "This set has no characters.", C.faint)
    T.unfont()
    ui.Dummy(0, 0)
    return
  end
  local row = W.list(WIN .. "sets", setsState, #p.rows, visible, rowH, cw, function(i, rx0, ry0, rx1, ry1)
    local r = p.rows[i]
    local fixed = r.online or r.self
    local box = T.px(26)
    local by = ry0 + (ry1 - ry0 - box) / 2
    T.outline(rx0 + T.px(18), by, rx0 + T.px(18) + box, by + box, fixed and C.faint or C.edge, 1, T.px(4), 2)
    if r.on then T.rect(rx0 + T.px(23), by + T.px(5), rx0 + T.px(13) + box, by + box - T.px(5), C.good, 1, T.px(2)) end
    local tx = rx0 + T.px(64)
    T.font(22)
    T.textIn(tx, ry0, rx1 - T.px(320), ry1 - T.px(20),
      T.fit(r.character ~= "" and r.character or r.username, rx1 - tx - T.px(340)), fixed and C.faint or C.text, 0)
    T.unfont()
    T.font(15)
    T.textIn(tx, ry0 + T.px(28), rx1 - T.px(320), ry1, T.fit(r.username .. (r.tag ~= "" and ("  \194\183  " .. r.tag) or ""),
      rx1 - tx - T.px(340)), C.dim, 0)
    T.unfont()
    if fixed or r.headless then
      T.font(18)
      T.textIn(rx1 - T.px(300), ry0, rx1 - T.px(20), ry1,
        r.self and "This window" or r.online and (r.headless and "Online, as a box" or "Online") or "As a box",
        fixed and C.faint or C.dim, 1)
      T.unfont()
    end
  end, function(i)
    local r = p.rows[i]
    if not (r.online or r.self) then API.pregame.BoxSetsDo("toggle", i) end
  end)
  return row
end

-- Whether RT can change how the row starts (a box or a window): not one online, or this window's.
local function canBox(r) return r and not (r.online or r.self) end

-- RT's command on a launch row (step 4b): Camp on a box in the world, Enter world on one at character select whose
-- entry names a character; nil when it has none (a window). A box this window does not reach over the link hears it
-- through its command file.
local function rowCommand(r)
  if not (r and r.headless and r.running) then return nil end
  if r.state == "inWorld" then return "camp", "Camp" end
  if r.state == "characterSelect" and r.setCharacter ~= "" then return "enter", "Enter world" end
  return nil
end

local function drawPlaying(v, x0, y0, y1, cw)
  local rows = v and v.rows or {}
  local rowH = 64
  local visible = math.max(1, math.floor((y1 - y0 + T.px(10)) / (T.px(rowH) + T.px(10))))
  if #rows == 0 then
    T.font(20)
    T.draw(x0, y0 + T.px(10), "No box set was started from this window: start one on the Start characters page.", C.faint)
    T.unfont()
    ui.Dummy(0, 0)
    return
  end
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
    if r.running and r.headless and not v.canAttach then
      -- (attaching needs a display login: this window plays a character of its own)
    elseif r.running then API.pregame.BoxLaunchDo("focus", i)
    elseif not r.self then API.pregame.BoxLaunchDo("relaunch", i) end
  end)
  if row then
    local r = rows[row]
    if W.pressed("x") and r.running and not r.self then API.pregame.BoxLaunchDo("close", row) end
    local cmd = rowCommand(r)
    if cmd and W.pressed("rt") then API.pregame.BoxLaunchDo(cmd, row) end
  end
  focusedRow = row
  if v and v.queued and W.pressed("y") then API.pregame.BoxLaunchDo("stop") end
end

ui.window("Box Set", function()
  if not W.shown(WIN) then
    wasShown = false
    return
  end
  T.frame()
  local v = API.pregame.BoxLaunch()
  local p = API.pregame.BoxSets()
  if not wasShown then
    listState.focusNext = 1
    setsState.focusNext = 1
    page = v and 2 or 1 -- a launch running: its page first
  end
  wasShown = true
  if not p then page = 2 end
  local switched = false
  if p and (W.pressed("lb") or W.pressed("rb")) then
    page = page == 1 and 2 or 1
    switched = true
    if page == 1 then setsState.focusNext = 1 else listState.focusNext = 1 end
  end
  local subtitle, hints
  if page == 1 then
    local name = p.sets[p.selected] or ""
    subtitle = p.blocked ~= "" and "Start characters" or string.format("Start characters: %s, %d ticked", name, p.ticked)
    if #p.missing > 0 then subtitle = subtitle .. " (no saved password for " .. table.concat(p.missing, ", ") .. ")" end
    hints = { { "a", "Tick" }, { "lb", "Logged in" }, { "b", "Close" } }
    if #p.sets > 1 then table.insert(hints, 2, { "x", "Next set" }) end
    if p.ticked > 0 and #p.missing == 0 then table.insert(hints, 2, { "y", "Start" }) end
    local r = focusedPick and p.rows[focusedPick]
    if canBox(r) then table.insert(hints, 2, { "rt", r.headless and "In a window" or "As a box" }) end
  else
    local rows = v and v.rows or {}
    subtitle = v and string.format("Logged in characters: %s, %d of %d in the world", v.set, v.inWorld, #rows)
      or "No logged in characters"
    hints = { { "a", v and not v.canAttach and "Focus / start again" or "Focus or attach / start again" },
      { "x", "Close it" }, { "b", "Close" } }
    local _, label = rowCommand(focusedRow and rows[focusedRow])
    if label then table.insert(hints, 3, { "rt", label }) end
    if v and v.queued then table.insert(hints, 3, { "y", "Stop starting" }) end
    if p then table.insert(hints, 3, { "lb", "Start characters" }) end
  end
  if W.begin("Box Set", { w = 1300, h = 900, title = "Box Set", subtitle = subtitle, hints = hints }) then
    local x0, y0, x1, y1, cw = W.area()
    local wx, wy = ui.GetWindowPos()
    ui.SetCursorPos(x0 - wx, y0 - wy)
    if page == 1 then
      focusedPick = drawSets(p, x0, y0, y1, cw)
      if not switched and focusedPick and canBox(p.rows[focusedPick]) and W.pressed("rt") then
        API.pregame.BoxSetsDo("toggleBox", focusedPick)
      end
      if not switched and p.blocked == "" then
        if W.pressed("x") and #p.sets > 1 then
          API.pregame.BoxSetsDo("pick", p.selected % #p.sets + 1)
          setsState.offset, setsState.focusNext = 0, 1
        end
        if W.pressed("y") and p.ticked > 0 and #p.missing == 0 then
          API.pregame.BoxSetsDo("start")
          page, listState.focusNext = 2, 1
        end
      end
    else
      drawPlaying(v, x0, y0, y1, cw)
    end
  end
  if W.finish() then API.windows.Show(WIN, false) end
end)
