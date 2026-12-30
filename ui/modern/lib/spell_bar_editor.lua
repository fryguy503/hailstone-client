-- Hotbar Manager's Spell Bar page. Only the preview sees the draft until the manager applies it.
local Settings = dofile("lib/spell_bar_settings.lua")
local Draw = dofile("lib/spell_bar_draw.lua")
local T = dofile("lib/theme.lua")
local C, F = T.color, T.font
local Editor = {}
local controls, cooldownStart, book, filtered
local fullSize = false
local customize, expanded, current, tab, search, starred = false, false, false, "Layout", "", false
local tabs = { "Layout", "Names", "Appearance", "Colors", "Numbers", "Cooldowns", "Fading", "Spells" }
local presets = {
  { "Classic", "One row, icons only" },
  { "Compact", "Two rows with timers" },
  { "Spell list", "Full-width names with color" },
  { "Large print", "Bold names, high contrast" },
  { "Raid grid", "Big cooldown timers" },
  { "Labeled gems", "Names below icons" },
  { "Side strip", "One narrow column" },
}
local layouts = { "Single row", "Two rows", "Grid", "Named list", "Captions", "Column" }
local lines = Settings.options.lines

function Editor.close()
  fullSize = false
  customize, expanded, current, tab, search, starred = false, false, false, "Layout", "", false
  cooldownStart, book, filtered = nil, nil, nil
end

function Editor.showDraft()
  current, filtered = false, nil
end

function Editor.openTest()
  local i = tonumber(ui.GetSetting("test.spellPreset"))
  if presets[i] then
    Settings.preset(i)
    expanded = i > 4
  end
  local name = ui.GetSetting("test.spellTab")
  if name == "Style" then name = "Appearance" end
  for _, label in ipairs(tabs) do
    if label == name then tab, customize = label, true end
  end
end

local function fill(x, y, w, h, c, a, r)
  ui.DrawRectFilled(x, y, x + w, y + h, c[1], c[2], c[3], a or 1, r or 0)
end

local function outline(x, y, w, h, c, a, r)
  ui.DrawRect(x + 0.5, y + 0.5, x + w - 0.5, y + h - 0.5, c[1], c[2], c[3], a, r)
end

local function stroke(x, y, x1, y1, c, s)
  ui.DrawLine(x, y, x1, y1, c[1], c[2], c[3], 1, s)
end

-- A little depth and contrast behind translucent windows, without loading any zone art.
local paper, night = { 0.93, 0.97, 1 }, { 0.034, 0.052, 0.093 }
local peaks = { 0.025, 0.36, 0.080, 0.44, 0.151, 0.32, 0.198, 0.27, 0.285, 0.38, 0.39, 0.34,
  0.53, 0.28, 0.65, 0.37, 0.73, 0.32, 0.80, 0.23, 0.895, 0.39, 0.95, 0.37, 1.03, 0.31 }
local function scenery(x, y, w, h, s)
  local lake = y + h * 0.68
  ui.DrawRectGradient(x, y, x + w, y + h * 0.4, 0.026, 0.061, 0.12, 1, 0.37, 0.46, 0.63, 1)
  ui.DrawRectGradient(x, y + h * 0.4, x + w, lake, 0.37, 0.46, 0.63, 1, 0.95, 0.7, 0.60, 1)
  for i = 1, 64 do
    local px, py = x + (i * 53 % 97) / 97 * w, y + (i * i * 37 % 101) / 101 * h * 0.38
    ui.DrawCircleFilled(px, py, (i % 3 + 1) * 0.32 * s, 0.87, 0.94, 1, 0.56)
  end
  local mx, my, r = x + 0.099 * w, y + 0.245 * h, math.min(15 * s, h * 0.06)
  for i = 1, 5 do ui.DrawCircleFilled(mx, my, r * (1 + i * 0.29), 0.6, 0.85, 1, 0.037) end
  ui.DrawCircleFilled(mx, my, r, 0.78, 0.94, 1, 0.95)
  ui.DrawCircleFilled(mx + r * 0.52, my - r * 0.26, r * 0.88, 0.26, 0.36, 0.52, 1)
  for i = 1, #peaks, 2 do
    local px, py = x + w * peaks[i], y + h * peaks[i + 1]
    local dy = lake - py
    local dx = dy * (0.92 + (i % 4) * 0.09)
    ui.DrawTriangleFilled(px - dx, lake, px, py, px + dx, lake, 0.37, 0.38, 0.53, 1)
    ui.DrawTriangleFilled(px - dx, lake, px, py, px - dx * 0.22, lake, 0.22, 0.29, 0.44, 1)
    ui.DrawTriangleFilled(px - dx * 0.24, py + dy * 0.24, px, py,
      px + dx * 0.32, py + dy * 0.32, 0.84, 0.77, 0.80, 1)
    ui.DrawTriangleFilled(px - dx * 0.36, py + dy * 0.38, px, py,
      px - dx * 0.12, py + dy * 0.31, 0.55, 0.59, 0.73, 1)
    ui.DrawTriangleFilled(px - dx * 0.21, py + dy * 0.37,
      px + dx * 0.02, py + dy * 0.16, px + dx * 0.18, py + dy * 0.4, 0.37, 0.38, 0.53, 1)
    ui.DrawTriangleFilled(px + dx * 0.06, py + dy * 0.3,
      px + dx * 0.14, py + dy * 0.24, px + dx * 0.2, py + dy * 0.39, 0.84, 0.77, 0.80, 1)
  end
  for side = 0, 1 do
    local edge, d = x + w * side, w * (1 - 2 * side)
    ui.DrawTriangleFilled(edge, y + h * 0.42, edge + d * 0.52, lake, edge, lake, 0.17, 0.24, 0.37, 1)
    for i = 0, 60 do
      local px = edge + d * i / 118
      local py = y + h * (0.42 + i / 236)
      local dy = h * (0.013 + (i * 19 % 13) / 420)
      ui.DrawTriangleFilled(px - 5 * s, py + 3 * s, px, py - dy, px + 5 * s, py + 3 * s, 0.17, 0.24, 0.37, 1)
    end
  end
  ui.DrawRectGradient(x, y + h * 0.46, x + w, lake, 0.46, 0.68, 0.83, 0, 0.46, 0.68, 0.83, 0.66)
  ui.DrawRectGradient(x, lake, x + w, y + h, 0.27, 0.40, 0.55, 1, 0.025, 0.049, 0.102, 1)
  for i = 1, 47 do
    local px, py = x + (i * 31 % 49) / 49 * w, lake + (i * 17 % 53) / 53 * h * 0.31
    ui.DrawLine(px, py, px + (6 + i % 9 * 3) * s, py, 0.62, 0.75, 0.83, 0.16, s)
  end
  -- The far shore, a cluster of spires and two stands of fir trees.
  local base = y + 0.566 * h
  ui.DrawTriangleFilled(x + w, base - h * 0.04, x + w, lake, x + w * 0.76, lake, 0.095, 0.15, 0.24, 1)
  for i = -2, 2 do
    local px = x + w * 0.91 + i * 7 * s
    local py = base - (i == 0 and 0.17 or i % 2 == 1 and 0.074 or 0.106) * h
    fill(px - 3 * s, py, 6 * s, base - py + 3 * s, night)
    ui.DrawTriangleFilled(px - 4 * s, py, px, py - 0.065 * h, px + 4 * s, py, 0.08, 0.11, 0.18, 1)
    for j = 1, 2 do
      ui.DrawRectFilled(px - s, py + j * 5 * s, px + s, py + (j * 5 + 2) * s, 1, 0.76, 0.4, 0.85)
    end
    fill(px - 4 * s, base, 8 * s, lake - base, night, 0.67)
    for j = 1, 4 do
      local row = base + 3 * j * s
      ui.DrawLine(px - s, row, px + s, row, 0.95, 0.71, 0.42, 0.74, s)
    end
  end
  for side = 0, 1 do
    local edge, d = x + w * side, w * (1 - 2 * side)
    ui.DrawTriangleFilled(edge, y + h * 0.53, edge, y + h, edge + d * 0.22, y + h, 0.04, 0.078, 0.14, 1)
    for i = 0, 11 do
      local px, py = edge + d * i * 0.015, y + (0.61 + i * 0.031) * h
      local dy = h * (0.31 - i * 0.014) * (1 - (i + side) % 3 * 0.18)
      for j = 1, 5 do
        local half = dy * (0.045 + j * 0.022)
        local row = py - dy * (0.64 - j * 0.14)
        ui.DrawTriangleFilled(px - half, row, px, row - dy * 0.46, px + half, row, 0.023, 0.058, 0.108, 1)
      end
    end
  end
  ui.DrawRectGradient(x, y + h * 0.75, x + w, y + h, 0.028, 0.046, 0.08, 0, 0.028, 0.046, 0.08, 0.92)
end

local function preview(w, h, s, values)
  local x, y = ui.GetCursorScreenPos()
  ui.PushClipRect(x, y, x + w, y + h, true)
  scenery(x, y, w, h, s)
  ui.PopClipRect()
  local elapsed = cooldownStart and ui.Clock() - cooldownStart
  if elapsed then
    if elapsed >= 13 then cooldownStart, elapsed = nil, nil else ui.RedrawIn(0) end
  end
  local scale = controls.scale("CastSpellWnd")
  local px, py, vw, vh = x + 9 * s, y + 39 * s, w - 18 * s, h - 78 * s
  local cols, rows, width, tile, height
  if fullSize then
    ui.SetCursorScreenPos(px, py)
    local flags = ui.WindowFlags.NoBackground | ui.WindowFlags.HorizontalScrollbar
    if ui.BeginChild("##spell-zoom", vw, vh, false, flags) then
      px, py = ui.GetCursorScreenPos()
      vw, vh = ui.GetContentRegionAvail()
      cols, rows, width, tile, height = Draw.preview(px, py, vw, vh, scale, values, elapsed, true)
      ui.Dummy(width * scale, height * scale)
    end
    ui.EndChild()
  else
    cols, rows, width, tile = Draw.preview(px, py, vw, vh, scale, values, elapsed)
  end
  outline(x, y, w, h, C.frameBorder, 0.7, 5 * s)
  if w > 339 * s then T.Text(x + 12 * s, y + 14 * s, "Live preview", paper, F.small) end
  local right = x + w - 10 * s
  ui.SetCursorScreenPos(right - 227 * s, y + 9 * s)
  if controls.button("Fit", 38 * s, 25 * s, not fullSize) then fullSize = false end
  ui.SameLine(0, s)
  if controls.button("100%", 50 * s, 25 * s, fullSize) then fullSize = true end
  if ui.IsItemHovered() then ui.SetTooltip("Show at HUD size. Scroll to see the entire bar.") end
  fill(right - 126 * s, y + 8 * s, 126 * s, 27 * s, night, 0.94, 4 * s)
  ui.SetCursorScreenPos(right - 125 * s, y + 9 * s)
  if controls.button("Current", 65 * s, 25 * s, current) then current, filtered = true, nil end
  ui.SameLine(0, 1 * s)
  if controls.button("Draft", 58 * s, 25 * s, not current) then Editor.showDraft() end
  if width then
    local summary = cols .. " × " .. rows .. " tiles · " .. math.floor(width + 0.5) .. " px wide"
    T.Text(x + 12 * s, y + h - 26 * s, T.Fit(summary, w - 157 * s, F.small), paper, F.small)
  end
  ui.SetCursorScreenPos(right - 128 * s, y + h - 34 * s)
  if controls.button(elapsed and "Stop cooldowns" or "Test cooldowns", 128 * s, 26 * s, elapsed) then
    if elapsed then cooldownStart = nil else cooldownStart = ui.Clock() end
  end
  ui.SetCursorScreenPos(x, y)
  ui.Dummy(w, h)
  return tile
end

-- Schematic thumbnails remain legible even if the player has no spells memorized.
local inks = {
  { 1, 0.59, 0.37 }, { 0.46, 0.79, 1 }, { 0.38, 0.91, 0.74 },
  { 0.80, 0.58, 1 }, { 1, 0.84, 0.43 }, { 0.99, 0.54, 0.78 },
}
local function thumbnail(i, x, y, s)
  fill(x, y, 56 * s, 40 * s, night, 1, 4 * s)
  if i == 3 then
    for j = 1, 4 do
      local py, c = y + (j * 8 - 3) * s, inks[j]
      fill(x + 8 * s, py, 6 * s, 6 * s, c, 1, s)
      fill(x + 16 * s, py, 32 * s, 6 * s, c, 0.25, s)
      fill(x + 18 * s, py + 2 * s, (13 + j % 2 * 9) * s, 2 * s, c)
    end
  elseif i == 4 then
    fill(x + 8 * s, y + 14 * s, 8 * s, 8 * s, inks[5], 1, s)
    fill(x + 8 * s, y + 24 * s, 8 * s, 2 * s, inks[5])
    T.Text(x + 32 * s, y + 9 * s, "Aa", paper, F.large, "center")
  else
    local n = i == 1 and 6 or i == 6 and 3 or i == 7 and 1 or 4
    local m = i == 1 and 1 or i == 5 and 3 or i == 7 and 5 or 2
    local d = (i == 1 and 8 or i == 6 and 15 or i == 7 and 7 or 10) * s
    for j = 0, n * m - 1 do
      local c = inks[j % 6 + 1]
      local px = x + 28 * s + (j % n - n / 2) * d
      local py = y + 20 * s + (j // n - m / 2) * d
      if i == 6 then
        ui.DrawCircleFilled(px + 7 * s, py + 5 * s, 4 * s, c[1], c[2], c[3], 1)
        fill(px + s, py + 12 * s, 12 * s, 1.5 * s, c)
      else
        fill(px, py, d - 2 * s, d - 2 * s, c, 0.48, s)
        outline(px, py, d - 2 * s, d - 2 * s, c, 1, s)
      end
    end
  end
end

local function panelButton(label, selected, x, y, w, h, s)
  local clicked = T.Hit(label, x, y, x + w, y + h, false)
  local over = ui.IsItemHovered()
  fill(x, y, w, h, over and C.frameHover or C.frame, 1, 5 * s)
  if selected then fill(x, y, w, h, C.accent, 0.10, 5 * s) end
  outline(x, y, w, h, selected and C.accent or C.frameBorder, selected and 0.77 or 0.38, 5 * s)
  return clicked
end

local function card(i, selected, x, y, w, h, s)
  local label, description = presets[i][1], presets[i][2]
  if panelButton(label, selected, x, y, w, h, s) then Settings.preset(i) end
  local compact = i > 4
  thumbnail(i, x + 10 * s, y + (compact and 9 or 12) * s, s)
  local tx, ty = x + (compact and 10 or 76) * s, y + (compact and 56 or 14) * s
  local color = selected and C.accent or C.text
  T.Text(tx, ty, T.Fit(label, x + w - tx - 12 * s, F.small), color, F.small)
  T.Text(tx, ty + 20 * s, T.Fit(description, x + w - tx - 8 * s, F.tiny), C.muted, F.tiny)
  if selected then
    local cx, cy = x + w - 15 * s, y + 15 * s
    stroke(cx - 5 * s, cy, cx - 2 * s, cy + 3 * s, C.accent, 1.5 * s)
    stroke(cx - 2 * s, cy + 3 * s, cx + 5 * s, cy - 5 * s, C.accent, 1.5 * s)
  end
end

local function presetPicker(w, s, values)
  local selected = Settings.matching(values)
  local x, y = ui.GetCursorScreenPos()
  local half, third = (w - 8 * s) / 2, (w - 16 * s) / 3
  ui.BeginDisabled(current)
  for i = 1, 4 do
    card(i, i == selected, x + (i - 1) % 2 * (half + 8 * s), y + (i - 1) // 2 * 72 * s, half, 64 * s, s)
  end
  ui.EndDisabled()
  y = y + 146 * s
  if T.Hit("##more-presets", x, y, x + w, y + 24 * s, false) then expanded = not expanded end
  local c = ui.IsItemHovered() and C.heading or C.accent
  local dy = expanded and -2 * s or 2 * s
  stroke(x + 4 * s, y + 12 * s - dy, x + 9 * s, y + 12 * s + dy, c, s)
  stroke(x + 9 * s, y + 12 * s + dy, x + 14 * s, y + 12 * s - dy, c, s)
  T.Text(x + 23 * s, y + 5 * s, expanded and "Fewer presets" or "More presets (3)", c, F.small)
  if not expanded then
    local collapsed = selected and selected > 4
    local hint = collapsed and presets[selected][1] or "Raid grid · Labeled gems · Side strip"
    T.Text(x + w - 5 * s, y + 5 * s, T.Fit(hint, w - 150 * s, F.small),
      collapsed and C.accent or C.muted, F.small, "right")
  end
  y = y + 29 * s
  if expanded then
    ui.BeginDisabled(current)
    for i = 5, 7 do
      card(i, i == selected, x + (i - 5) * (third + 8 * s), y, third, 99 * s, s)
    end
    ui.EndDisabled()
    y = y + 107 * s
  end
  local restore = not current and Settings.canRestore()
  if not selected or restore then
    T.Text(x + 4 * s, y + 5 * s, selected and "Custom draft saved" or "Custom settings", C.muted, F.small)
    if restore then
      ui.SetCursorScreenPos(x + w - 154 * s, y)
      if controls.button("Restore custom draft", 154 * s, 24 * s) then Settings.restore() end
    end
    y = y + 29 * s
  end
  ui.SetCursorScreenPos(x, y + 4 * s)
end

local fields = {
  Layout = {
    "direction", "wrap", "barWidth", "tileWidth", "anchor", "inside",
    "size", "gap", "names", "book", "fillNames", "resize",
  },
  Names = { "names", "fillNames", "barWidth", "tileWidth", "placement", "fontSize", "align", "bold", "resize" },
  Appearance = { "theme", "opacity", "shape", "tip", "background", "resize" },
  Colors = { "scheme", "borders", "outline", "colorText", "tinted", "tint", "good", "bad", "areaOverride", "area" },
  Numbers = { "numbers", "numAnchor", "numX", "numY", "numSize", "numColor" },
  Cooldowns = { "overlay", "shade", "strength", "flash", "timers", "digits", "clock" },
}
local labels = {
  direction = "Fill direction", wrap = "Tiles per row", barWidth = "Bar width", tileWidth = "Tile width",
  anchor = "Bar anchor", inside = "Align gems", size = "Icon size", gap = "Spacing",
  names = "Show spell names", book = "Spell book", fillNames = "Fill available width", resize = "Show resize bar",
  placement = "Position", fontSize = "Text size", align = "Alignment", bold = "Bold names",
  theme = "Theme", opacity = "Opacity", shape = "Gem shape", tip = "Tooltip size", background = "Window background",
  scheme = "Color by", borders = "Icon border", outline = "Outline icon and name", colorText = "Color spell names",
  tinted = "Tint name background", tint = "Tint strength", good = "Beneficial", bad = "Detrimental",
  areaOverride = "Use separate AoE color", area = "Area effect", numbers = "Show slot numbers",
  numAnchor = "Anchor", numX = "X offset", numY = "Y offset", numSize = "Text size", numColor = "Text color",
  overlay = "Overlay", shade = "Shade color", strength = "Shading", flash = "Flash when ready",
  timers = "Show cooldown timers", digits = "Timer size", clock = "Timer color",
}
local percentages = { opacity = true, tint = true, strength = true, digits = true }
local schemes = { "RoF2 target", "Spell effect", "By icon" }
local wrapChoices = { "Auto" }
for i = 1, 13 do wrapChoices[i + 1] = tostring(i) end

local function schemeControl(value, width, s)
  controls.fieldLabel(labels.scheme, width, s)
  local index
  for i, item in ipairs(Settings.options.scheme) do
    if value == item then index = i break end
  end
  local selected = controls.choose("scheme", index, schemes)
  if selected then Settings.update("scheme", Settings.options.scheme[selected]) end
end

-- A style edit should be visible immediately in the draft, even from an icons-only preset.
local nameFields = { placement = true, fontSize = true, align = true, bold = true, lines = true }
local numberFields = { numAnchor = true, numX = true, numY = true, numSize = true, numColor = true }
local function change(key, value)
  if nameFields[key] or (value and (key == "tinted" or key == "colorText" or key == "fillNames")) then
    Settings.update("names", true)
  elseif numberFields[key] then
    Settings.update("numbers", true)
  end
  Settings.update(key, value)
end

local function colorControl(key, value, width, s)
  controls.fieldLabel(labels[key], width, s)
  local r, g, b = value:match("^#(%x%x)(%x%x)(%x%x)$")
  local nr, ng, nb, changed = ui.ColorEdit3("##" .. key,
    tonumber(r, 16) / 255, tonumber(g, 16) / 255, tonumber(b, 16) / 255,
    ui.ColorEditFlags.NoInputs | ui.ColorEditFlags.NoLabel)
  if changed then
    change(key, string.format("#%02x%02x%02x",
      math.floor(nr * 255 + 0.5), math.floor(ng * 255 + 0.5), math.floor(nb * 255 + 0.5)))
  end
  ui.SameLine()
  ui.Text(value)
end

local function field(key, v, width, s, tile)
  local fillWidth = v.names and v.fillNames and v.barWidth > 0
  local disabled = (key == "inside" and fillWidth) or (key == "tint" and not v.tinted)
    or (key == "area" and not v.areaOverride) or ((key == "shade" or key == "strength") and v.overlay == "None")
    or ((key == "digits" or key == "clock") and not v.timers)
  ui.BeginDisabled(disabled)
  local range, options, label = Settings.ranges[key], Settings.options[key], labels[key]
  if key == "tileWidth" and fillWidth and tile then
    controls.fieldLabel(label, width, s)
    ui.Text("Auto · " .. math.floor(tile + 0.5) .. " px")
  elseif key == "wrap" then
    controls.fieldLabel(v.direction == "Vertical" and "Tiles per column" or label, width, s)
    local selected = controls.choose(key, v.wrap + 1, wrapChoices)
    if selected then Settings.update(key, selected - 1) end
  elseif key == "scheme" then
    schemeControl(v.scheme, width, s)
  elseif options then
    controls.option(label, key, v, options, width, s, change)
  elseif range then
    local min, auto = range[1], false
    if key == "barWidth" then min, auto = Draw.minBar(v) - 1, true end
    if key == "tileWidth" then min, auto = Draw.minTile(v) - 1, true end
    controls.slider(label, key, v, min, range[2], percentages[key] and "%" or " px", width, s, change, auto)
  elseif type(v[key]) == "boolean" then
    controls.toggle(label, key, v, change)
    if key == "fillNames" and ui.IsItemHovered() then
      ui.SetTooltip("Set a bar width to distribute the available space across the spell names.")
    end
  else
    colorControl(key, v[key], width, s)
  end
  ui.EndDisabled()
end

local function matchesLayout(i, values)
  for key, value in pairs(Settings.layouts[i]) do
    if values[key] ~= value then return false end
  end
  return true
end

local layoutColumns, layoutRows = { 5, 4, 3, 1, 3, 1 }, { 1, 2, 3, 3, 2, 3 }
local function layoutGlyph(x, y, i, names, c, s)
  if names then
    local rows = math.min(i, 3)
    for n = 1, rows do
      local dy = (n - (rows + 1) / 2) * 5 * s
      local width = (n == rows and rows > 1) and 11 or 16
      fill(x + (i == 4 and n == 3 and 5 * s or 0), y + dy, width * s, 1.3 * s, c)
    end
    if i == 4 then
      stroke(x + 5 * s, y + 5 * s, x + 8 * s, y + 3 * s, c, s)
      stroke(x + 5 * s, y + 5 * s, x + 8 * s, y + 8 * s, c, s)
      stroke(x + 16 * s, y, x + 16 * s, y + 5 * s, c, s)
    end
    return
  end
  local cols, rows = layoutColumns[i], layoutRows[i]
  local width = 17 * s / cols
  for row = 0, rows - 1 do
    local dy = y + (row - rows / 2) * 5 * s
    for col = 0, cols - 1 do
      fill(x + col * width, dy, i == 4 and 3 * s or width - s, 3.6 * s, c)
    end
    if i == 4 then fill(x + 6 * s, dy + s, 10 * s, 1.5 * s, c) end
  end
end

local function quickChoices(w, s, v)
  local names = tab == "Names"
  local choices = names and lines or layouts
  local perRow = names and (w >= 446 * s and 4 or 2) or (w >= 370 * s and 3 or 2)
  local width = (w - (perRow - 1) * 6 * s) / perRow
  local x, y = ui.GetCursorScreenPos()
  for i, label in ipairs(choices) do
    local px, py = x + (i - 1) % perRow * (width + 6 * s), y + (i - 1) // perRow * 35 * s
    local active = (names and v.names and v.lines == label) or (not names and matchesLayout(i, v))
    local clicked = panelButton(label, active, px, py, width, 29 * s, s)
    local text = T.Fit(label, width - 35 * s, F.small)
    local left = px + (width - ui.CalcTextSize(text) - 24 * s) / 2
    layoutGlyph(left, py + 14 * s, i, names, active and C.accent or C.muted, s)
    T.Text(left + 24 * s, py + 7 * s, text, active and C.accent or C.text, F.small)
    if clicked then
      if names then
        change("lines", label)
      else
        Settings.layout(i)
      end
    end
  end
  ui.SetCursorScreenPos(x, y + math.ceil(#choices / perRow) * 35 * s + 6 * s)
end

local function stockLegend(w, s)
  ui.TextDisabled("RoF2 target colors")
  local x, y = ui.GetCursorScreenPos()
  local n = w > 440 * s and 3 or 2
  for i, item in ipairs(Draw.stockTints) do
    local px, py = x + (i - 1) % n * w / n, y + (i - 1) // n * 24 * s
    ui.DrawCircleFilled(px + 6 * s, py + 7 * s, 5 * s, item[2], item[3], item[4], 1)
    T.Text(px + 18 * s, py, item[1], C.muted, F.small)
  end
  ui.Dummy(w, math.ceil(#Draw.stockTints / n) * 24 * s)
end

local function showFields(w, s, v, tile)
  if tab == "Fading" then return controls.fadeEditor(v, w, s, Settings.update) end
  if tab == "Layout" or tab == "Names" then quickChoices(w, s, v) end
  local keys = fields[tab]
  local count = tab == "Colors" and v.scheme ~= "Spell effect" and 6 or #keys
  local columns = w >= 475 * s and 2 or 1
  local width = (w - (columns - 1) * 20 * s) / columns
  local _, room = ui.GetContentRegionAvail()
  local rows = math.ceil(count / columns)
  local step = math.max(28 * s, math.min(34 * s, (room + 6 * s) / rows))
  local height = rows * step - 6 * s
  for column = 1, columns do
    if column == 2 then ui.SameLine(0, 20 * s) end
    if ui.BeginChild(column == 1 and "##spell-left" or "##spell-right",
      width, height, false, ui.WindowFlags.NoScrollbar) then
      local x, y = ui.GetCursorScreenPos()
      for i = column, count, columns do
        ui.SetCursorScreenPos(x, y + math.floor((i - column) / columns) * step)
        field(keys[i], v, width, s, tile)
      end
    end
    ui.EndChild()
  end
  if tab == "Colors" and v.scheme == "RoF2 target" then stockLegend(w, s) end
end

local function byName(a, b) return a.sortName < b.sortName end

-- Book() makes one table per scribed spell. Request it on tab entry or explicit refresh,
-- index once for search, and draw only the visible rows.
local function refreshBook()
  book, filtered = hs.UI.spells.Book() or {}, nil
  for _, e in ipairs(book) do
    e.sortName = e.name:lower()
    e.search = e.sortName .. " " .. (e.categoryName or ""):lower() .. " " .. (e.subcategoryName or ""):lower()
    e.rowId = "##spell-" .. e.slot
  end
  table.sort(book, byName)
end

local function filterBook()
  local filter = search:lower()
  filtered = {}
  for _, e in ipairs(book) do
    if (not starred or Settings.isStar(e.id, current)) and e.search:find(filter, 1, true) then
      filtered[#filtered + 1] = e
    end
  end
end

local starOutline = { 0, -8, 2, -2, 8, -2, 3, 2, 5, 8, 0, 4, -5, 8, -3, 2, -8, -2, -2, -2, 0, -8 }
local function star(x, y, s, on)
  local c = on and C.gold or C.faint
  for i = 1, #starOutline - 2, 2 do
    local x1, y1 = x + starOutline[i] * s, y + starOutline[i + 1] * s
    local x2, y2 = x + starOutline[i + 2] * s, y + starOutline[i + 3] * s
    stroke(x1, y1, x2, y2, c, s)
    if on then ui.DrawTriangleFilled(x, y, x1, y1, x2, y2, c[1], c[2], c[3], 1) end
  end
end

local function spellList(w, h, s)
  if not filtered then filterBook() ui.SetScrollY(0) end
  local x, y = ui.GetCursorScreenPos()
  local row = 28 * s
  local first = math.max(1, math.floor(ui.GetScrollY() / row))
  local last = math.min(#filtered, first + math.ceil(h / row) + 1)
  local refilter = false
  if #filtered == 0 then
    ui.TextDisabled(#book == 0 and "No scribed spells."
      or starred and "No matching favorites." or "No matching spells.")
    return
  end
  local io = ui.GetIO()
  local detail = w > 410 * s
  local nameWidth, categoryWidth = (detail and w * 0.66 or w) - 66 * s, w * 0.33
  for i = first, last do
    local e, py = filtered[i], y + (i - 1) * row
    local on = Settings.isStar(e.id, current)
    if T.Hit(e.rowId, x, py, x + w, py + row, false) and not current then
      Settings.star(e.id)
      refilter = starred
    end
    if ui.IsItemHovered() then
      fill(x, py, w, row, C.frameHover, 1, 3 * s)
      if not current then ui.SetTooltip(on and "Remove from Favorite spells" or "Add to Favorite spells") end
    end
    star(x + 13 * s, py + 13 * s, s, on)
    local tex, u0, v0, u1, v1 = hs.UI.spells.Icon(e.icon)
    T.Icon(x + 30 * s, py + 3 * s, 22 * s, s, tex, u0, v0, u1, v1)
    if e.fitName ~= e.name or e.fitCategory ~= e.categoryName or e.fitWidth ~= w
        or e.fitScale ~= s or e.fitUiScale ~= io.uiScale
        or e.fitRevision ~= io.fontRevision or e.fitTextScale ~= io.textScale then
      e.fitName, e.fitCategory, e.fitWidth = e.name, e.categoryName, w
      e.fitScale, e.fitUiScale, e.fitRevision, e.fitTextScale = s, io.uiScale, io.fontRevision, io.textScale
      e.nameLabel = T.Fit(e.name, nameWidth, F.small)
      e.categoryLabel = detail and T.Fit(e.categoryName or "", categoryWidth, F.small) or nil
    end
    T.Text(x + 61 * s, py + 6 * s, e.nameLabel, C.text, F.small)
    if detail then
      T.Text(x + w - 8 * s, py + 6 * s, e.categoryLabel, C.muted, F.small, "right")
    end
  end
  ui.SetCursorScreenPos(x, y + #filtered * row)
  ui.Dummy(1, 1)
  if refilter then filtered = nil end
end

local function spells(w, s, v)
  if not book then refreshBook() end
  ui.BeginDisabled(current)
  controls.toggle("Show Favorite spells first", "favorites", v, Settings.update)
  ui.EndDisabled()
  ui.SameLine()
  ui.TextDisabled(Settings.starCount(current) .. " starred")
  ui.SetNextItemWidth(w - 175 * s)
  local value, changed = ui.InputTextWithHint("##find-spell", "Find a spell or category", search, 96)
  if changed then search, filtered = value, nil end
  ui.SameLine()
  if controls.button("Starred", 78 * s, 24 * s, starred) then starred, filtered = not starred, nil end
  ui.SameLine()
  if controls.button("Refresh", 78 * s, 24 * s) then refreshBook() end
  local _, room = ui.GetContentRegionAvail()
  local h = math.max(room, 78 * s)
  if ui.BeginChild("##spell-favorites", w, h, true) then spellList(ui.GetContentRegionAvail(), h, s) end
  ui.EndChild()
end

local tabWidths = {}
local function tabBar(w, s)
  local x, y = ui.GetCursorScreenPos()
  local px, total = x, 0
  for i, label in ipairs(tabs) do
    tabWidths[i] = ui.CalcTextSize(label == "Appearance" and "Style" or label) + 12 * s
    total = total + tabWidths[i]
  end
  local gap = math.max(3 * s, (w - total - 1) / (#tabs - 1))
  for i, label in ipairs(tabs) do
    local text = label == "Appearance" and "Style" or label
    local width = tabWidths[i]
    if px + width > x + w then y, px = y + 35 * s, x end
    if T.Hit(label, px, y, px + width, y + 32 * s, false) then tab = label end
    if tab == label or ui.IsItemHovered() then fill(px, y, width, 32 * s, C.accent, 0.13) end
    if tab == label then fill(px, y + 30 * s, width, 2 * s, C.accent) end
    T.Text(px + width / 2, y + 9 * s, text, tab == label and C.accent or C.muted, F.small, "center")
    px = px + width + gap
  end
  ui.SetCursorScreenPos(x, y + 34 * s)
  ui.Separator()
end

function Editor.draw(w, s, widgets)
  controls = widgets
  local x, y = ui.GetCursorScreenPos()
  T.Text(x, y + 8 * s, "Spell Bar", C.text, F.normal)
  ui.SetCursorScreenPos(x + w - 205 * s, y)
  if controls.button("Presets", 94 * s, 31 * s, not customize) then customize = false end
  ui.SameLine(0, 4 * s)
  if controls.button("Customize", 107 * s, 31 * s, customize) then customize = true end
  local values = current and Settings.get() or Settings.draft()
  if not customize or tab ~= "Spells" then book, filtered = nil, nil end
  ui.SetCursorScreenPos(x, y + 43 * s)
  if not customize then
    presetPicker(w, s, values)
    local _, room = ui.GetContentRegionAvail()
    preview(w, math.max(168 * s, room), s, values)
    return
  end
  ui.BeginDisabled(current)
  controls.toggle("Lock position", "lock", values, Settings.update)
  ui.SetCursorScreenPos(x + w - 116 * s, y + 40 * s)
  if controls.button("Reset window", 116 * s, 26 * s) then Settings.reset() end
  ui.EndDisabled()
  ui.SetCursorScreenPos(x, y + 76 * s)
  local _, room = ui.GetContentRegionAvail()
  local panel = math.min((tab == "Layout" and 320 or 255) * s, room * 0.62)
  local tile = preview(w, math.max(153 * s, room - panel), s, values)
  tabBar(w, s)
  if tab == "Spells" then
    spells(w, s, values)
  else
    ui.BeginDisabled(current)
    if ui.BeginChild("##spell-fields", w, math.max(106 * s, select(2, ui.GetContentRegionAvail())), false) then
      showFields(ui.GetContentRegionAvail(), s, values, tile)
    end
    ui.EndChild()
    ui.EndDisabled()
  end
end

return Editor
