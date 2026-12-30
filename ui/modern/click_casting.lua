-- Keep the editor open while trying a binding on a group or raid member.
local CC = dofile("lib/click_casting.lua")
local T = dofile("lib/theme.lua")
local style = dofile("lib/style.lua")
local esc = dofile("lib/escape.lua")
local C, F = T.color, T.font
local view = CC.view
local s, detailSpell, detail
local rowFont = { 5, 15 }

local function push(which, c)
  ui.PushStyleColor(which, c[1], c[2], c[3], 1)
end

local function primary(label, w, disabled)
  ui.BeginDisabled(disabled)
  push(ui.Col.Button, C.accent)
  push(ui.Col.ButtonHovered, C.heading)
  push(ui.Col.ButtonActive, C.accent)
  push(ui.Col.Text, C.onAccent)
  local hit = ui.Button(label, w, 36 * s)
  ui.PopStyleColor(4)
  ui.EndDisabled()
  return hit
end

local function heading(text)
  ui.TextColored(C.heading[1], C.heading[2], C.heading[3], 1, text)
end

local function errorText(message)
  if not message then return end
  push(ui.Col.Text, C.gold)
  ui.TextWrapped(message)
  ui.PopStyleColor()
end

local function icon(spell, x, y, size)
  local tex, u0, v0, u1, v1 = hs.UI.spells.Icon(spell.icon)
  T.Icon(x, y, size, s, tex, u0, v0, u1, v1)
end

-- The shortcut and pencil are part of the row's one edit button.
local function binding(row, x, y, w)
  local right, height = x + w, 56 * s
  ui.PushID(row.mods * 5 + row.button)
  if T.Hit("##edit", x, y, right, y + height, false) then CC.Edit(row) end
  ui.PopID()
  local hot = ui.IsItemHovered()
  local selected = CC.Selected(row) or hot
  local c = selected and C.frameActive or C.frame
  ui.DrawRectFilled(x, y, right, y + height, c[1], c[2], c[3], 0.88, 6 * s)
  if selected then
    ui.DrawRect(x, y, right, y + height, C.accent[1], C.accent[2], C.accent[3], 1, 6 * s, 1.3 * s)
  end
  icon(row, x + 8 * s, y + 8 * s, 40 * s)
  local label = CC.Label(row)
  local width, th = T.TextSize(label, F.small)
  local left, line = x + 57 * s, y + height / 2
  local key = right - width - 47 * s
  local compact = key - left < 104 * s
  if compact then key, line = left, line + 11 * s end
  local name = T.Fit(row.name, (compact and right - 32 * s or key - 8 * s) - left, rowFont)
  T.Text(left, y + 8 * s, name, C.text, rowFont)
  if not compact then
    T.Text(left, y + 30 * s, CC.Detail(row), CC.Active(row) and C.muted or C.gold, F.small)
  end
  c = C.frameBorder
  local kx = math.min(right - 31 * s, key + width + 16 * s)
  ui.DrawRectFilled(key, line - 11 * s, kx, line + 11 * s, c[1], c[2], c[3], 0.18, 4 * s)
  ui.DrawRect(key, line - 11 * s, kx, line + 11 * s, c[1], c[2], c[3], 0.8, 4 * s, 1)
  local keyText = T.Fit(label, kx - key - 14 * s, F.small)
  T.Text(key + 7 * s, line - th / 2, keyText, C.text, F.small)
  c = hot and C.accent or C.muted
  local a, b = right - 22 * s, y + 32 * s
  ui.DrawLine(a, b, a + 8 * s, b - 8 * s, c[1], c[2], c[3], 1, 4 * s)
  ui.DrawLine(a + 10 * s, b - 10 * s, a + 11 * s, b - 11 * s, c[1], c[2], c[3], 1, 4 * s)
  ui.DrawTriangleFilled(a - 3 * s, b + 3 * s, a - s, b - s, a + s, b + s, c[1], c[2], c[3], 1)
  if hot and (compact or name ~= row.name or keyText ~= label) then
    ui.SetTooltip(row.name .. "   " .. CC.Detail(row) .. "\n" .. label)
  end
end

local function list()
  local enabled, a = ui.Checkbox("Enable click casting", view.enabled)
  local group, b = ui.Checkbox("Group frames", view.group)
  if ui.GetContentRegionAvail() >= 300 * s then ui.SameLine(0, 24 * s) end
  local raid, c = ui.Checkbox("Raid frames", view.raid)
  if a or b or c then CC.Enable(enabled, group, raid) end
  ui.Separator()
  heading("Spell")
  ui.SameLine(math.max(130 * s, ui.GetContentRegionAvail() - 132 * s))
  heading("Mouse binding")
  local w, room = ui.GetContentRegionAvail()
  local h = math.max(88 * s, room - 78 * s)
  local empty = #view.gems == 0
  if ui.BeginChild("##click-bindings", w, h) then
    if #view.bindings == 0 then
      ui.TextWrapped(empty and "Memorize a beneficial single-target spell to add your first binding."
        or "Add a binding to cast a memorized spell by clicking a group or raid member.")
    else
      local x, y = ui.GetCursorScreenPos()
      local step = 61 * s
      local width = ui.GetContentRegionAvail()
      ui.Dummy(1, step * #view.bindings - 5 * s)
      local first = math.max(1, math.floor(ui.GetScrollY() / step) + 1)
      for i = first, math.min(#view.bindings, first + math.ceil(h / step)) do
        binding(view.bindings[i], x, y + (i - 1) * step, width)
      end
    end
  end
  ui.EndChild()
  if primary("+ Add binding", -1, empty) then CC.Edit() end
  ui.PushFont(F.small)
  if CC.error then errorText(CC.error)
  elseif empty then ui.TextWrapped("No eligible spells memorized.")
  else ui.TextDisabled("Left-click to target     ·     Right-click for menu") end
  ui.PopFont()
end

local function spellPicker(d)
  heading("Spell")
  local chosen = CC.Spell()
  if chosen then
    local x, y = ui.GetCursorScreenPos()
    icon(chosen, x, y, 36 * s)
    ui.Dummy(36 * s, 36 * s)
    ui.SameLine()
  end
  ui.SetNextItemWidth(-1)
  if ui.BeginCombo("##spell", chosen and chosen.name or "Choose a memorized spell") then
    for _, gem in ipairs(view.gems) do
      ui.PushID(gem.gem)
      if ui.Selectable(gem.name, d.id == gem.id) then CC.Change(gem.id, d.button, d.mods) end
      ui.PopID()
    end
    ui.EndCombo()
  end
  if chosen then
    if detailSpell ~= chosen.id or detail.gem ~= chosen.gem or detail.cast ~= chosen.cast
        or detail.mana ~= chosen.mana or detail.range ~= chosen.range then
      detailSpell = chosen.id
      detail = { gem = chosen.gem, cast = chosen.cast, mana = chosen.mana, range = chosen.range,
        text = string.format("%s  ·  %d mana  ·  Range %g", CC.Detail(chosen), chosen.mana, chosen.range) }
    end
    ui.PushFont(F.small)
    ui.TextDisabled(detail.text)
    ui.PopFont()
  end
end

local function choice(label, w, on)
  if on then
    push(ui.Col.Border, C.accent)
    push(ui.Col.Text, C.accent)
    push(ui.Col.Button, C.frameActive)
  end
  local hit = ui.Button(label, w, 33 * s)
  if on then ui.PopStyleColor(3) end
  return hit
end

local function edit()
  local d = CC.draft
  ui.SeparatorText(d.old and "Edit binding" or "Add binding")
  spellPicker(d)
  ui.Spacing()
  heading("Modifiers")
  local w = ui.GetContentRegionAvail()
  for i, name in ipairs(CC.modifiers) do
    if i > 1 then ui.SameLine(0, 6 * s) end
    local bit = 1 << (i - 1)
    if choice(name, (w - 12 * s) / 3, d.mods & bit ~= 0) then CC.Change(d.id, d.button, d.mods ~ bit) end
  end
  heading("Mouse button")
  ui.PushFont(F.small)
  for i = 0, 4 do
    if i > 0 then ui.SameLine(0, 5 * s) end
    local label = CC.buttons[i]
    if w < 350 * s and i > 2 then label = i == 3 and "M4" or "M5" end
    if choice(label, (w - 20 * s) / 5, d.button == i) then CC.Change(d.id, i, d.mods) end
  end
  ui.PopFont()
  ui.Spacing()
  ui.TextDisabled("Or click below with the shortcut")
  ui.PushID("capture")
  ui.Button(CC.Label(d), -1, 45 * s)
  CC.Capture()
  ui.PopID()
  local chosen = CC.Spell()
  errorText(CC.error or d.conflict or (not chosen and "Choose a memorized spell.")
    or (chosen.gem == 0 and "Inactive until you memorize this spell."))
  local _, space = ui.GetContentRegionAvail()
  if space > 49 * s then ui.Dummy(0, space - 49 * s) end
  local bw = (w - 20 * s) / 3
  if d.old then
    push(ui.Col.Text, C.bad)
    if ui.Button("Remove", bw, 36 * s) then CC.Save(true) end
    ui.PopStyleColor()
  else ui.Dummy(bw, 36 * s) end
  ui.SameLine(0, 10 * s)
  if ui.Button("Cancel", bw, 36 * s) then CC.Cancel() end
  ui.SameLine(0, 10 * s)
  if primary("Save", bw, d.conflict ~= nil or not chosen) then CC.Save(false) end
end

ui.window("Click Casting", function()
  if not CC.Visible(hs.UI.windows.Shown) then return end
  local io = ui.GetIO()
  s = io.uiScale or 1
  local maxW, maxH = math.max(120, io.width - 12 * s), math.max(100, io.height - 12 * s)
  local w, h = math.min(430 * s, maxW), math.min(558 * s, maxH)
  ui.SetNextWindowSizeConstraints(math.min(350 * s, maxW), math.min(390 * s, maxH), maxW, maxH)
  ui.SetNextWindowPos(math.max(0, io.width - w - 24 * s), (io.height - h) / 2, ui.Cond.FirstUseEver)
  ui.SetNextWindowSize(w, h, ui.Cond.FirstUseEver)
  style.Push()
  ui.PushStyleVar(ui.StyleVar.WindowPadding, 16 * s, 14 * s)
  ui.PushStyleVar(ui.StyleVar.ItemSpacing, 8 * s, 8 * s)
  ui.PushStyleVar(ui.StyleVar.FramePadding, 6 * s, 6 * s)
  local visible, open = ui.Begin("Click Casting###modern.ClickCastingWindow", true, ui.WindowFlags.NoCollapse)
  if visible then
    push(ui.Col.Border, C.frameBorder)
    ui.PushStyleVar(ui.StyleVar.FrameBorderSize, 1)
    if CC.draft then edit() else list() end
    ui.PopStyleVar()
    ui.PopStyleColor()
    if esc.Frame("ClickCastingWindow") then open = false end
    if ui.BeginPopupContextWindow("##castmenu") then
      esc.MenuItem("ClickCastingWindow")
      ui.EndPopup()
    end
  end
  ui.End()
  ui.PopStyleVar(3)
  style.Pop()
  if not open then CC.Close() end
end)
