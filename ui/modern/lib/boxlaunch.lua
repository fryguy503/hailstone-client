-- A box set's launch (hs.BoxLaunch, app/box_launcher.h): its windows, each one's state and its buttons. Drawn by the
-- login screen's Box set card (its Launch tab) and by the in-game Box Set window (boxlaunch.lua), from the window
-- that started the set.
--
--   local BL = dofile("lib/boxlaunch.lua")
--   BL.Summary(view, s)         -- "12 in the world, 4 loading, 56 waiting"
--   BL.Buttons(view, s)         -- Stop, Close all, Clear
--   BL.Table(view, s, height)   -- a row a window: character, state, note, Focus / Again / Skip / Close
local T = dofile("lib/theme.lua")
local C = T.color

local BL = {}

BL.STATE = {
  waiting = "Waiting", starting = "Starting", loggingIn = "Logging in", retrying = "Trying again",
  serverSelect = "Picking the world", characterSelect = "Character select", entering = "Entering the world",
  inWorld = "In the world", atLogin = "At the login screen", exited = "Closed", crashed = "Crashed",
}
local STATE_COLOR = {
  waiting = "faint", starting = "muted", loggingIn = "accent", retrying = "gold", serverSelect = "accent",
  characterSelect = "good", entering = "accent", inWorld = "good", atLogin = "gold", exited = "faint", crashed = "danger",
}

local function do_(action, i) return hs.UI.pregame.BoxLaunchDo(action, i) end

function BL.StateText(state) return BL.STATE[state] or state end
function BL.StateColor(state) return C[STATE_COLOR[state] or "muted"] or C.muted end

function BL.Summary(v, s)
  local parts = {}
  local total = #v.rows
  parts[#parts + 1] = string.format("%d of %d in the world", v.inWorld, total)
  if v.loading > 0 then parts[#parts + 1] = string.format("%d loading", v.loading) end
  if v.waiting > 0 then parts[#parts + 1] = string.format("%d waiting", v.waiting) end
  if v.failed > 0 then parts[#parts + 1] = string.format("%d need a look", v.failed) end
  local col = v.failed > 0 and C.gold or C.muted
  ui.TextColored(col[1], col[2], col[3], 1, v.set .. ":  " .. table.concat(parts, ", "))
end

local function anyRunning(v)
  for _, r in ipairs(v.rows) do if r.running and not r.self then return true end end
  return false
end

function BL.Buttons(v, s)
  ui.BeginDisabled(not v.queued)
  if ui.Button("Stop") then do_("stop") end
  ui.EndDisabled()
  if ui.IsItemHovered() then ui.SetTooltip("Start no more windows (the ones running stay)") end
  ui.SameLine()
  ui.BeginDisabled(not anyRunning(v))
  if ui.Button("Close all") then do_("closeAll") end
  ui.EndDisabled()
  if ui.IsItemHovered() then ui.SetTooltip("Close every other window: in the world they camp to the desktop") end
  if not v.queued and not anyRunning(v) then
    ui.SameLine()
    if ui.Button("Clear") then do_("clear") end
    if ui.IsItemHovered() then ui.SetTooltip("Put this launch away") end
  end
end

-- The rows in a scrolling table `height` high (0: as tall as they need; below 0: the space left but that).
function BL.Table(v, s, height)
  local flags = ui.TableFlags.RowBg | ui.TableFlags.BordersInnerH | ui.TableFlags.SizingFixedFit
  if height and height ~= 0 then flags = flags | ui.TableFlags.ScrollY end
  if not ui.BeginTable("##boxlaunch", 4, flags, 0, height or 0) then return end
  ui.TableSetupScrollFreeze(0, 1)
  ui.TableSetupColumn("Character", ui.TableColumnFlags.WidthStretch)
  ui.TableSetupColumn("State", ui.TableColumnFlags.WidthFixed, 130 * s)
  ui.TableSetupColumn("##note", ui.TableColumnFlags.WidthStretch)
  ui.TableSetupColumn("##buttons", ui.TableColumnFlags.WidthFixed, 150 * s)
  ui.TableHeadersRow()
  for i, r in ipairs(v.rows) do
    ui.PushID(i)
    ui.TableNextRow()
    ui.TableNextColumn()
    local name = r.character ~= "" and r.character or "(character select)"
    ui.Text(name)
    if ui.IsItemHovered() then
      ui.SetTooltip(r.username .. (r.world ~= "" and ("  \194\183  " .. r.world) or "")
        .. (r.tag ~= "" and ("\nTag: " .. r.tag) or "") .. (r.self and "\nThis window" or "")
        .. (r.launches > 1 and string.format("\nStarted %d times", r.launches) or ""))
    end
    ui.TableNextColumn()
    local col = BL.StateColor(r.state)
    ui.TextColored(col[1], col[2], col[3], 1, BL.StateText(r.state))
    ui.TableNextColumn()
    if r.note ~= "" then
      ui.TextColored(C.faint[1], C.faint[2], C.faint[3], 1, r.note)
      if ui.IsItemHovered() then ui.SetTooltip(r.note) end
    end
    ui.TableNextColumn()
    if r.running then
      if ui.SmallButton("Focus") then do_("focus", i) end
      if not r.self then
        ui.SameLine()
        if ui.SmallButton("Close") then do_("close", i) end
      end
    elseif r.state == "waiting" and r.note == "" then
      if ui.SmallButton("Skip") then do_("skip", i) end
    elseif not r.self then
      if ui.SmallButton("Start again") then do_("relaunch", i) end
    end
    ui.PopID()
  end
  ui.EndTable()
end

return BL
