-- Combat abilities: replaces the game's CombatSkillSelectWnd, the list the combat ability window's "S" opens. The
-- character's combat abilities (disciplines) as a table with a search: name, level, duration, reuse and reuse timer
-- (columns 1, 2, 6, 7 and 8 of the original's list), each sortable. The timers that match the selected ability's
-- are marked, since abilities on one timer share a reuse. Below the table the selected one's description and Make
-- Hotkey (or a double click), which puts it on the cursor for a hot button or a combat ability button. Rows and the
-- button are the original's (CSSW_SkillSelectorList, CSSW_MakeHotkeyButton).
local API = hs.UI
local hud = dofile("lib/hud.lua")
local W = dofile("lib/widgets.lua")
local P = dofile("lib/progress.lua")
local M = dofile("lib/markets.lua")
local T = hud.T
local C = T.color
local WINDOW = "CombatSkillSelectWnd"
local LIST = "CSSW_SkillSelectorList"

local search = ""
-- The selected ability's timer, from the table's last frame (M.Table returns the selected row after drawing).
local selTimer = nil

-- "h:mm:ss" -> seconds, so the time columns sort by length rather than as text.
local function seconds(t)
  local h, m, sec = (t or ""):match("^(%d+):(%d+):(%d+)$")
  return h and tonumber(h) * 3600 + tonumber(m) * 60 + tonumber(sec) or 0
end

-- A time (texts[n]) right-aligned, faint when it is zero (an ability without a duration).
local function timeCell(n)
  return M.Number(n, function(r) return r.texts[n] == "0:00:00" and C.faint or C.muted end)
end

local COLS = {
  { "Name", 0, cell = M.TextCell(1), default = "asc" },
  { "Lvl", 34, cell = M.Number(2, function() return C.muted end) },
  { "Duration", 64, cell = timeCell(6), sort = function(r) return seconds(r.texts[6]) end },
  { "Reuse", 64, cell = timeCell(7), sort = function(r) return seconds(r.texts[7]) end },
  { "Timer", 44, text = 8,
    cell = M.Number(8, function(r) return (selTimer ~= nil and r.texts[8] == selTimer) and C.accent or C.muted end) },
}

local OPTS = {
  size = function() return 440, 400 end,
  resizable = { 300, 240 },
}
local function body(x, y, w, h, s)
  search = P.Search("##csksearch", search, "Search combat skills")
  local needle = search:lower()
  local _, lh = ui.CalcTextSize("Ag")
  local btnH = lh + 10 * s
  local descH = 54 * s
  local _, _, selRow = M.Table(WINDOW, LIST, 0, -(descH + btnH + 16 * s), COLS, {
    key = "csk.list",
    filter = needle ~= "" and function(r)
      return (r.texts[1] or ""):lower():find(needle, 1, true) ~= nil
    end or nil,
    filterKey = needle,
    doubleClick = function() API.windows.ClickChild(WINDOW, "CSSW_MakeHotkeyButton", "left") end,
    empty = "You have no combat abilities",
    emptyFiltered = "No ability matches the search",
  })
  -- (on a change the HUD draws again, so a kept frame does not show the old marks)
  local timer = selRow and selRow.texts[8] or nil
  if timer ~= selTimer then
    selTimer = timer
    ui.Invalidate()
  end
  local _, dy = ui.GetCursorScreenPos()
  dy = dy + 4 * s
  ui.DrawRectFilled(x, dy, x + w, dy + descH, C.ink[1], C.ink[2], C.ink[3], 0.03, 6 * s)
  ui.SetCursorScreenPos(x + 8 * s, dy + 6 * s)
  if W.Text(WINDOW, "CSSW_SkillDescriptionStmlBox") == "" then
    P.Empty(w - 16 * s, descH - 12 * s, "Select an ability")
  else
    W.Stml(WINDOW, "CSSW_SkillDescriptionStmlBox", w - 16 * s, descH - 12 * s)
  end
  ui.SetCursorScreenPos(x, y + h - btnH)
  W.Button(WINDOW, "CSSW_MakeHotkeyButton", "Make Hotkey", { primary = true, width = w, height = btnH,
    tooltip = "Puts the selected ability on the cursor: drop it on a hot button or a combat ability button" })
end

local function testOpen() API.windows.ClickChild("CombatAbilityWnd", "CAW_OpenCombatSkillSelectWnd", "left") end
ui.window("Combat Skills", function()
  if not API.session.InGame() then return end
  P.TestOpen(WINDOW, testOpen)
  hud.Dialog(WINDOW, "Combat Abilities", OPTS, body)
end)
