-- The Discipline Window replaces CombatAbilityWnd. Its buttons, Skills picker and active discipline
-- still use the game's handlers and timers. The Hotbar Manager configures their presentation.
local API = hs.UI
local hud = dofile("lib/hud.lua")
local W = dofile("lib/widgets.lua")
local P = dofile("lib/progress.lua")
local D = dofile("lib/discipline_window.lua")
local Settings = dofile("lib/managed_action_windows.lua")
local T = hud.T
local WINDOW = "CombatAbilityWnd"
local DRAW_KEY = "test.draw." .. WINDOW -- testing: draws the window though the game has not opened it
local EFFECT_BUTTON, EFFECT_LABEL = "CAW_CombatEffectButton", "CAW_CombatEffectLabel"
local SKILLS_BUTTON = "CAW_OpenCombatSkillSelectWnd"
local SKILLS_OPTS = {
  tooltip = "Every combat ability you know: drag one onto a button here or onto a hot bar",
}
local EMPTY_TOOLTIP = "An empty button\nRight-click to choose an ability, or drop one here from Combat Skills"
local USE_TOOLTIP = "\nClick to use it; right-click to choose another\nDrag onto an action bar to make a hot button"
local slots = {}
for i = 1, D.count do
  slots[i] = { index = i, child = "CAW_Button" .. i, hit = "##caw" .. i }
end
local effect = { barId = "cawEffectTime", bar = { noTrail = true } }
local layout, scrollLayout = {}, {}
local watch

local function cooldownTime(slot, ms)
  local sec = math.ceil(ms / 1000)
  if sec ~= slot.second then
    slot.second = sec
    if sec >= 3600 then
      slot.countdown = string.format("%d:%02d:%02d", sec // 3600, (sec // 60) % 60, sec % 60)
    else
      slot.countdown = string.format("%d:%02d", sec // 60, sec % 60)
    end
  end
  return slot.countdown
end

local function tooltip(slot, name, timer)
  if name == "" then return EMPTY_TOOLTIP end
  if slot.tooltipName ~= name or slot.tooltipTimer ~= timer then
    slot.tooltipName, slot.tooltipTimer = name, timer
    slot.tooltip = name .. (timer and "\nReady in " .. timer or "") .. USE_TOOLTIP
  end
  return slot.tooltip
end

local function abilityTile(slot, x, y, g, settings, colors)
  local name = W.Text(WINDOW, slot.child)
  if watch and slot.assignment ~= name then
    if slot.assignment then hud.FadeChanged(WINDOW) end
    slot.assignment = name
  end
  local empty = name == ""
  ui.SetCursorScreenPos(x, y)
  ui.SetNextItemAllowOverlap()
  local clicked = ui.InvisibleButton(slot.hit, g.tileW, g.tileH)
  local hovered, held = ui.IsItemHovered(), ui.IsItemActive()
  if ui.IsItemClicked(ui.Mouse.Right) and not ui.GetIO().alt then
    API.windows.ClickChild(WINDOW, slot.child, "rightup")
    T.TakeRightClick()
  end
  local dragged = not empty and T.DragFrom(WINDOW, slot.child)
  local timer, shade
  if not empty and (settings.overlay or settings.timers) then
    local _, _, _, _, _, left, reuse = API.spells.ButtonCoolDown(WINDOW, slot.child, y, y + g.tileH)
    if left and left > 0 then
      if settings.overlay then shade = left / math.max(left, reuse or 0, 1) end
      if settings.timers then timer = cooldownTime(slot, left) end
    end
  end
  D.Tile(x, y, g, slot, name, timer, shade, hovered, held, settings, colors)
  if hovered and not dragged then ui.SetTooltip(tooltip(slot, name, timer)) end
  if clicked and not dragged then API.windows.ClickChild(WINDOW, slot.child, "left") end
end

local function drawGrid(g, settings, colors)
  local x, y = ui.GetCursorScreenPos()
  for i = 1, D.count do
    local col, row = (i - 1) % g.cols, (i - 1) // g.cols
    abilityTile(slots[i], x + col * (g.tileW + g.gap), y + row * (g.tileH + g.gap), g, settings, colors)
  end
  ui.SetCursorScreenPos(x, y)
  ui.Dummy(g.width, g.contentH)
end

local function testOpen() API.windows.Show(WINDOW, true) end
local OPTS = Settings.dialog {
  size = function() return 360, 190 end,
  resizable = { 200, 150 },
  keepTitle = true,
}

local function body(x, y, w, h, s, settings, colors)
  colors = colors or T.color
  w = ui.GetContentRegionAvail()
  local active, name = effect.active, effect.name
  effect.active = API.windows.ChildShown(WINDOW, EFFECT_BUTTON) ~= false
  effect.name = W.Text(WINDOW, EFFECT_LABEL)
  watch = OPTS.idleFade and OPTS.idleFade.fadeChange
  if watch and active ~= nil and (active ~= effect.active or name ~= effect.name) then
    hud.FadeChanged(WINDOW)
  end
  if effect.active then
    local tex, u0, v0, u1, v1 = API.windows.ChildArt(WINDOW, EFFECT_BUTTON, "decal")
    effect.tex = type(tex) == "userdata" and tex or nil
    effect.u0, effect.v0, effect.u1, effect.v1 = u0, v0, u1, v1
    effect.progress, effect.remaining = API.character.Gauge(26)
    effect.remaining = effect.remaining or ""
  else
    effect.tex, effect.progress, effect.remaining = nil, nil, ""
  end
  local icon, textH = D.Header(x, y, w, s, effect, colors)
  if effect.active then
    if T.Hit("##cawEffect", x, y, x + icon, y + icon) then
      API.windows.ClickChild(WINDOW, EFFECT_BUTTON, "left")
    end
    T.HoverFx(x, y, x + icon, y + icon, s)
    if ui.IsItemHovered() then ui.SetTooltip("Click to end this discipline") end
  end
  local skillsW = 64 * s
  ui.SetCursorScreenPos(x + w - skillsW, y + (icon - (textH + 10 * s)) / 2)
  SKILLS_OPTS.width = skillsW
  W.Button(WINDOW, SKILLS_BUTTON, "Skills", SKILLS_OPTS)
  ui.SetCursorScreenPos(x, y + D.headerHeight * s)
  local gridW, gridH = ui.GetContentRegionAvail()
  D.Layout(layout, gridW, gridH, s, settings)
  if layout.width <= gridW + 0.5 and layout.contentH <= gridH + 0.5 then
    drawGrid(layout, settings, colors)
  else
    -- A fixed grid keeps its rows and readable tile widths even in a small window.
    local flags = ui.WindowFlags.HorizontalScrollbar
    if ui.BeginChild("##discipline-tiles", gridW, math.max(1, gridH), false, flags) then
      local innerW, innerH = ui.GetContentRegionAvail()
      D.Layout(scrollLayout, innerW, innerH, s, settings)
      drawGrid(scrollLayout, settings, colors)
    end
    ui.EndChild()
  end
end

ui.window(D.title, function()
  if not API.session.InGame() then return end
  P.TestOpen(WINDOW, testOpen)
  OPTS.shown = T.Setting(DRAW_KEY) == "1" or nil
  hud.Dialog(WINDOW, D.title, OPTS, body)
end)
