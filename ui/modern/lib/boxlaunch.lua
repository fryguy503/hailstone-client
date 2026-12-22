-- A box set's windows (hs.BoxLaunch, app/box_view.h): this window's launch's and the set's others that run, each
-- one's state and its buttons. Drawn by the login screen's Box set card (its Launch tab) and by the in-game Box Set
-- window (boxlaunch.lua), in any window.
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
  inWorld = "In the world", camping = "Camping", atLogin = "At the login screen", exited = "Closed", crashed = "Crashed",
}
local STATE_COLOR = {
  waiting = "faint", starting = "muted", loggingIn = "accent", retrying = "gold", serverSelect = "accent",
  characterSelect = "good", entering = "accent", inWorld = "good", camping = "gold", atLogin = "gold", exited = "faint", crashed = "danger",
}

local function do_(action, i) return hs.UI.pregame.BoxLaunchDo(action, i) end

function BL.StateText(state) return BL.STATE[state] or state end

-- Attaches the display to the box that plays `name` (a group or raid member's double click), when it can show it now
-- (a running box in the world, not shown, from a display login). Through the display's "box_attachable" option, so
-- it works in a shown box's own windows too (the group and raid windows are the box's): the box passes it on.
-- True when it asked.
function BL.AttachTo(name)
  if not name or name == "" then return false end
  local settings = hs.UI.settings
  for i, n in ipairs(settings.OptionChoices("box_attachable") or {}) do
    if n:lower() == name:lower() then
      settings.SetOption("box_attachable", i - 1)
      return true
    end
  end
  return false
end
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
  if ui.IsItemHovered() then ui.SetTooltip("Close every other window: in the world a window camps to the desktop, a box exits") end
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
  ui.TableSetupColumn("##buttons", ui.TableColumnFlags.WidthFixed, 250 * s)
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
      -- A headless box has no window of its own: this window attaches to it (shows it), and Detach stops. Only one
      -- in the world has a world to show.
      if r.headless and r.shown then
        if ui.SmallButton("Detach") then do_("hide") end
        if ui.IsItemHovered() then ui.SetTooltip("Stop showing this box here (it plays on)") end
      elseif r.headless then
        -- Only a display login (a window that plays no character of its own) shows a box.
        local inWorld = r.state == "inWorld" or r.state == "camping"
        ui.BeginDisabled(not (inWorld and v.canAttach))
        if ui.SmallButton("Attach") then do_("focus", i) end
        ui.EndDisabled()
        if ui.IsItemHovered(ui.HoveredFlags.AllowWhenDisabled) then
          ui.SetTooltip(not v.canAttach and "Needs a display login: this window plays a character of its own.\n"
            .. "Start another window and attach from its login screen."
            or inWorld and "Show this box in this window" or "Not in the world: nothing to show")
        end
      elseif ui.SmallButton("Focus") then
        do_("focus", i)
      end
      -- Camp a box to character select, or have it enter its set's character (step 4b): at once over the link when
      -- this window reaches it (linked), else through its command file.
      if r.headless and r.state == "inWorld" then
        ui.SameLine()
        if ui.SmallButton("Camp") then do_("camp", i) end
        if ui.IsItemHovered() then ui.SetTooltip("Camp to character select (it stays there)") end
      elseif r.headless and r.state == "characterSelect" and r.setCharacter ~= "" then
        ui.SameLine()
        if ui.SmallButton("Enter world") then do_("enter", i) end
        if ui.IsItemHovered() then ui.SetTooltip("Enter " .. r.setCharacter) end
      end
      if not r.self then
        ui.SameLine()
        if ui.SmallButton("Close") then do_("close", i) end
        if r.headless and ui.IsItemHovered() then ui.SetTooltip("End this box (in the world it exits at once)") end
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
