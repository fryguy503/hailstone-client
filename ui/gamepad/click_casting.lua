-- The controller edits the mouse shortcuts. Its own group and raid buttons keep their usual actions.
local W = dofile("lib/window.lua")
local CC = dofile("lib/click_casting.lua")
local T, pad = W.T, W.pad
local C, px, view = T.C, T.px, CC.view
local primary, warning = { primary = true }, { color = C.bad }
local hints = { { "a", "Choose" }, { "b", "Close" } }
local editHints = { { "a", "Choose" }, { "lb", "Previous spell" }, { "rb", "Next spell" }, { "b", "Cancel" } }
local window = { w = 920, h = 840, title = "Click Casting", alwaysFocus = true }
local list = { offset = 0 }
local detail, detailId
local function button(id, label, x, y, w, opts, disabled)
  ui.SetCursorScreenPos(x, y)
  return T.button(id, label, w, px(56), opts, pad, disabled)
end

local function spell(sp, x, y, right, bottom, label)
  local tex, u0, v0, u1, v1 = hs.UI.spells.Icon(sp.icon)
  local size = math.min(px(50), bottom - y - px(4))
  local mid = (y + bottom) / 2
  T.icon(tex, u0, v0, u1, v1, x, mid - size / 2, x + size, mid + size / 2)
  x = x + size + px(16)
  T.textIn(x, y, right, mid, T.fit(sp.name, right - x), C.text)
  T.font(18)
  T.textIn(x, mid, right, bottom, T.fit(label, right - x), CC.Active(sp) and C.dim or C.gold)
  T.unfont()
end

local function drawRow(i, x, y, right, bottom)
  local row = view.bindings[i]
  local label = CC.Label(row)
  right = right - px(14)
  local labelWidth = ui.CalcTextSize(label)
  local gap = math.min((right - x) * 0.48, labelWidth + px(4))
  T.textIn(right - gap, y, right, bottom, T.fit(label, gap), C.accent, 1)
  spell(row, x + px(12), y, right - gap - px(12), bottom, CC.Detail(row))
end
local function choose(i) CC.Edit(view.bindings[i]) end
local function key(i)
  local b = view.bindings[i]
  return b.mods * 5 + b.button
end

local function bindings(x, y, right, bottom, w)
  local gap = px(12)
  local width = (w - 2 * gap) / 3
  if button("##enabled", view.enabled and "Enabled" or "Disabled", x, y, width, view.enabled and primary) then
    CC.Enable(not view.enabled, view.group, view.raid)
  end
  if button("##group", view.group and "Group on" or "Group off", x + width + gap, y, width, view.group and primary) then
    CC.Enable(view.enabled, not view.group, view.raid)
  end
  if button("##raid", view.raid and "Raid on" or "Raid off", right - width, y, width, view.raid and primary) then
    CC.Enable(view.enabled, view.group, not view.raid)
  end
  local top, footer = y + px(82), bottom - px(112)
  local empty = #view.gems == 0
  list.selected = nil
  for i, row in ipairs(view.bindings) do if CC.Selected(row) then list.selected = i end end
  if #view.bindings > 0 then
    local visible = math.max(1, math.floor((footer - top) / px(82)))
    ui.SetCursorScreenPos(x, top)
    W.list("click-casts", list, #view.bindings, visible, 72, w, drawRow, choose, key)
  else
    T.textIn(x, top, right, footer, "No spells bound", C.dim, 0.5)
  end
  if button("##add", "+ Add binding", x, footer, w, primary, empty) then CC.Edit() end
  T.font(18)
  local note = CC.error or (empty and "Memorize a beneficial single-target spell to add a binding."
    or "Left-click to target     ·     Right-click for menu")
  T.textIn(x, footer + px(62), right, bottom, note, CC.error and C.gold or C.dim, 0.5)
  T.unfont()
end

local function cycle(d, delta)
  local count = #view.gems
  if count == 0 then return end
  local i = delta == 1 and 0 or 1
  for j, sp in ipairs(view.gems) do if sp.id == d.id then i = j break end end
  CC.Change(view.gems[(i - 1 + delta) % count + 1].id, d.button, d.mods)
end

local function edit(x, y, right, bottom, w)
  local d, sp = CC.draft, CC.Spell()
  local arrow, gap = px(74), px(12)
  local left = button("##previous", "<", x, y, arrow, nil, #view.gems == 0)
  local nextSpell = button("##next", ">", right - arrow, y, arrow, nil, #view.gems == 0)
  if left or W.pressed("lb") then cycle(d, -1)
  elseif nextSpell or W.pressed("rb") then cycle(d, 1) end
  if sp then
    if sp.id ~= detailId or sp.gem ~= detail.gem or sp.cast ~= detail.cast or sp.mana ~= detail.mana
        or sp.range ~= detail.range then
      detailId = sp.id
      detail = { gem = sp.gem, cast = sp.cast, mana = sp.mana, range = sp.range,
        text = string.format("%s  ·  %d mana  ·  Range %g", CC.Detail(sp), sp.mana, sp.range) }
    end
    spell(sp, x + arrow + px(18), y, right - arrow - px(18), y + px(58), detail.text)
  else
    T.textIn(x + arrow, y, right - arrow, y + px(56), "Choose a memorized spell", C.dim, 0.5)
  end
  local height = bottom - y - px(56)
  local mw = (w - 2 * gap) / 3
  T.textIn(x, y + height * 0.15, right, y + height * 0.22, "Modifiers", C.dim)
  for i, name in ipairs(CC.modifiers) do
    local bit = 1 << (i - 1)
    if button(name, name, x + (i - 1) * (mw + gap), y + height * 0.22, mw, d.mods & bit ~= 0 and primary) then
      CC.Change(d.id, d.button, d.mods ~ bit)
    end
  end
  T.textIn(x, y + height * 0.37, right, y + height * 0.44, "Mouse button", C.dim)
  local bw = (w - 4 * gap) / 5
  for i = 0, 4 do
    local name = CC.buttons[i]
    if button(name, name, x + i * (bw + gap), y + height * 0.44, bw, d.button == i and primary) then
      CC.Change(d.id, i, d.mods)
    end
  end
  T.textIn(x, y + height * 0.59, right, y + height * 0.66, "Or click below with the shortcut", C.dim)
  button("##capture", CC.Label(d), x, y + height * 0.66, w)
  CC.Capture()
  local error = CC.error or d.conflict or (not sp and "Choose a memorized spell.")
    or (sp.gem == 0 and "Inactive until you memorize this spell.")
  if error then T.textIn(x, y + height * 0.81, right, bottom - px(60), error, C.gold, 0.5) end
  if d.old and button("##remove", "Remove", x, bottom - px(56), mw, warning) then CC.Save(true) end
  if button("##cancel", "Cancel", x + mw + gap, bottom - px(56), mw) then CC.Cancel() end
  if button("##save", "Save", right - mw, bottom - px(56), mw, primary, not sp or d.conflict ~= nil) then
    CC.Save(false)
  end
end

ui.window("Click Casting", function()
  if not CC.Visible(W.shown) then return end
  window.hints = CC.draft and editHints or hints
  window.subtitle = CC.draft and (CC.draft.old and "Edit binding" or "Add binding") or "Mouse shortcuts for group and raid members"
  if W.begin("Click Casting", window) then
    if CC.draft then edit(W.area()) else bindings(W.area()) end
  end
  if W.finish() then
    if CC.draft then CC.Cancel() else CC.Close() end
  end
end)
