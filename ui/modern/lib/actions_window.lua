-- Shared Actions panel styling and geometry. The manager supplies sample tiles, without a game window to click.
if modernActionsWindow then return modernActionsWindow end

local tiles = dofile("lib/hudx_tiles.lua")
local T = dofile("lib/theme.lua")

local Actions = {}
Actions.tabs = { { "Main", 0 }, { "Abilities", 1 }, { "Combat", 2 }, { "Socials", 3 } }

local defaults = {
  main = { minW = 92, h = 32 },
  abilities = { minW = 120, h = 34 },
  combat = { minW = 120, h = 40 },
  socials = { minW = 96, h = 30 },
}
local grid = { shown = {}, labels = {} }

function Actions.Grid(win, list, kind, settings, s, colors)
  local base = defaults[kind]
  grid.minW = settings.width > 0 and settings.width or base.minW
  grid.h = settings.height > 0 and settings.height or base.h
  grid.gap, grid.borders, grid.scale, grid.colors = settings.gap, settings.borders, s, colors
  tiles.Grid(win, list, grid)
  return grid.shown
end

function Actions.CombatHeading(colors)
  local C = colors or T.color
  ui.Dummy(0, 2)
  ui.TextColored(C.accent[1], C.accent[2], C.accent[3], 1, "Combat abilities")
  local x, y = ui.GetCursorScreenPos()
  local w = ui.GetContentRegionAvail()
  ui.DrawLine(x, y, x + w, y, C.ink[1], C.ink[2], C.ink[3], 0.08, 1)
  ui.Dummy(0, 3)
end

local emptySkill = { empty = true }
local emptySocial = { enabled = false, empty = true }
local main = {
  { "sit", "Sit" }, { "walk", "Walk" }, { "who", "Who" }, { "invite", "Invite" },
  { "disband", "Disband" }, { "find", "Find" }, { "camp", "Camp" },
}
local abilities = {
  { "hide", "Hide" }, { "sneak", "Sneak" }, { "forage", "Forage" },
  { "ability4", "+  Choose skill", emptySkill }, { "ability5", "+  Choose skill", emptySkill },
  { "ability6", "+  Choose skill", emptySkill },
}
local attacks = { { "melee", "Melee Attack", { on = true, sub = "On" } }, { "range", "Range Attack" } }
local combat = {
  { "kick", "Kick" }, { "bash", "Bash" }, { "taunt", "Taunt" }, { "combat4", "+  Choose skill", emptySkill },
}
local socials = { { "assist", "Assist" }, { "incoming", "Incoming" }, { "ready", "Ready" } }
for i = #socials + 1, 12 do socials[i] = { "social" .. i, "", emptySocial } end

local previewPage, resetTabSelection = 0, false
function Actions.ResetPreview()
  previewPage, resetTabSelection = 0, true
end

local function previewTabs()
  if not ui.BeginTabBar("##actions-preview-tabs") then return end
  for _, tab in ipairs(Actions.tabs) do
    local flags = resetTabSelection and tab[2] == 0 and ui.TabItemFlags.SetSelected or 0
    if ui.BeginTabItem(tab[1], flags) then
      previewPage = tab[2]
      ui.EndTabItem()
    end
  end
  resetTabSelection = false
  ui.EndTabBar()
end

local function previewBody(settings, s, colors)
  if previewPage == 1 then
    Actions.Grid(nil, abilities, "abilities", settings, s, colors)
  elseif previewPage == 2 then
    Actions.Grid(nil, attacks, "combat", settings, s, colors)
    Actions.CombatHeading(colors)
    Actions.Grid(nil, combat, "abilities", settings, s, colors)
  elseif previewPage == 3 then
    ui.TextDisabled("Page 1 of 10")
    Actions.Grid(nil, socials, "socials", settings, s, colors)
  else
    Actions.Grid(nil, main, "main", settings, s, colors)
  end
end

function Actions.Preview(width, height, s, settings, colors)
  if width <= 0 or height <= 0 then return end
  local C = colors or T.color
  local w = math.min(300 * s, width)
  local x, y = ui.GetCursorScreenPos()
  ui.SetCursorScreenPos(x + math.floor((width - w) / 2), y)
  local bg = C.window
  ui.PushStyleColor(ui.Col.ChildBg, bg[1], bg[2], bg[3], 1)
  ui.PushStyleVar(ui.StyleVar.WindowPadding, 8 * s, 6 * s)
  if ui.BeginChild("##actions-preview-window", w, height, true) then
    ui.Text("Actions")
    previewTabs()
    if ui.BeginChild("##actions-preview-page", 0, 0, false) then previewBody(settings, s, colors) end
    ui.EndChild()
  end
  ui.EndChild()
  ui.PopStyleVar()
  ui.PopStyleColor()
end

modernActionsWindow = Actions
return Actions
