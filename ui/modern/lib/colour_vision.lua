-- Options > Accessibility > Color Vision. Audition a preset on sample messages and targets without applying it.
local T = dofile("lib/theme.lua")
local meter = dofile("lib/target_cues.lua")
local C, settings = T.color, hs.UI.settings
local V = {}
V.cues = {
  { key = "vision_chat", label = "Chat colors", tip = "Use the preset for raid, group, tell and guild messages." },
  { key = "vision_ring", label = "Target ring colors", tip = "Match the ring at your target's feet to its con color." },
  { key = "vision_patterns", label = "Ring and bar patterns", tip = "Show difficulty on the ring and hatching on target meters." },
  { key = "vision_symbols", label = "Channel and status symbols", tip = "Label chat channels and mark low health and high aggro." },
}

-- Examples in the same channel order as ui::ChatVision. Original shows sample colors, never a saved chat log.
local presets = {
  [0] = { chat = { 0xff7979, 0x56efff, 0xff94fb, 0x70ef83 }, ring = { 0x00ee00, 0xffff00, 0xff2020 } },
  { name = "Deuteranopia", help = "Red-green", chat = { 0xffb45e, 0x8bd6ff, 0xeca9de, 0x63dfbf },
    ring = { 0x009e73, 0xf0e442, 0xd55e00 } },
  { name = "Protanopia", help = "Red-green", chat = { 0xffea74, 0x65c4ff, 0xffb889, 0xd4baff },
    ring = { 0x009e73, 0xf0e442, 0xd55e00 } },
  { name = "Tritanopia", help = "Blue-yellow", chat = { 0xff9a9f, 0x64c7fc, 0xffd1ef, 0x59e0cb },
    ring = { 0x009988, 0xee7733, 0xcc3311 } },
  { name = "High contrast", help = "Bright on dark", chat = { 0xffed5a, 0x66eeff, 0xffffff, 0xffb8eb },
    ring = { 0x6eeabb, 0xffef44, 0xff8851 } },
}
local examples = {
  { "[! Raid]", "Raid", "Thorne", "Stack on the north wall." },
  { "[+ Group]", "Group", "Bram", "Anyone need a port?" },
  { "[@ Tell]", "Tell", "Lyra", "I'll keep you healed." },
  { "[# Guild]", "Guild", "Pip", "Raid invites in five." },
}
local tiers = { "Very Easy", "Difficult", "Deadly" }
local selected, original, grayscale = 1, false, false
local function rgb(color, mono)
  local r, g, b
  if type(color) == "table" then
    r, g, b = color[1], color[2], color[3]
  else
    r, g, b = (color >> 16) / 255, ((color >> 8) & 255) / 255, (color & 255) / 255
  end
  if not mono then return r, g, b end
  local v = r * 0.213 + g * 0.715 + b * 0.072
  return v, v, v
end

local function controls(s, enabled, set, canChange)
  ui.SeparatorText("Color preset")
  for i, p in ipairs(presets) do
    local a, active = C.accent, i == selected
    if active then ui.PushStyleColor(ui.Col.Button, a[1], a[2], a[3], 0.24) end
    local x, y = ui.GetCursorScreenPos()
    local w = ui.GetContentRegionAvail()
    local _, h = T.TextSize(p.name, 4)
    local height = h + 15 * s
    if ui.Button(p.name .. "##vision", -1, height) then
      selected, original = i, false
      if enabled then set("colour_vision", i) end
    end
    if active then
      ui.PopStyleColor()
      ui.DrawRect(x, y, x + w - s, y + height, a[1], a[2], a[3], 1, 3 * s, 1.5 * s)
      T.Text(x + 9 * s, y + (height - h) / 2, ">", C.accent, 4)
    end
    if ui.IsItemHovered(ui.HoveredFlags.DelayShort) then ui.SetTooltip(p.help) end
    if w > ui.CalcTextSize(p.name) + 88 * s then
      for j, hex in ipairs(p.chat) do
        local r, g, b = rgb(hex)
        local left = x + w - (51 - 9 * j) * s
        ui.DrawRectFilled(left, y + height / 2 - 6 * s, left + 7 * s, y + height / 2 + 6 * s, r, g, b, 1, s)
      end
    end
  end
  ui.Spacing()
  ui.SeparatorText("Visual cues")
  for _, cue in ipairs(V.cues) do
    local value = settings.Option(cue.key)
    if value ~= nil then
      local locked = not canChange(cue.key)
      if locked then ui.BeginDisabled() end
      local nextValue, changed = ui.Checkbox(cue.label, value ~= 0)
      if changed then set(cue.key, nextValue and 1 or 0) original = false end
      if ui.IsItemHovered(ui.HoveredFlags.DelayShort) then ui.SetTooltip(cue.tip) end
      if locked then ui.EndDisabled() end
    end
  end
end

-- Three examples of the outer band, seen obliquely as on the ground. The facing chevron stays independent.
local function band(tier)
  local lines = {}
  local function point(i, factor)
    local a = i * math.pi / 32
    return math.cos(a) * factor, math.sin(a) * 0.36 * factor
  end
  local function segment(i, f, j, u, thickness)
    local n = #lines
    lines[n + 1], lines[n + 2] = point(i, f)
    lines[n + 3], lines[n + 4] = point(j, u)
    lines[n + 5] = thickness
  end
  for i = 0, 63 do
    if tier == 0 or tier == 2 or (tier == 1 and i % 4 < 2) or (tier == 3 and i % 8 < 6) then
      segment(i, 1, i + 1, 1, 2.5)
    end
    if tier == 2 then segment(i, 0.72, i + 1, 0.72, 1.5) end
    if tier == 3 and i % 8 == 3 then
      segment(i - 1, 1, i, 1.22, 2)
      segment(i, 1.22, i + 1, 1, 2)
    end
  end
  segment(46, 1.28, 48, 1.55, 2)
  segment(48, 1.55, 50, 1.28, 2)
  return lines
end

-- Keep unit coordinates across draws and scale them to the width of the preview.
local bands = {}
local function ring(x, y, radius, s, color, tier)
  local lines = bands[tier]
  if not lines then lines = band(tier) bands[tier] = lines end
  local r, g, b = rgb(color, grayscale)
  for j = 1, #lines, 5 do
    ui.DrawLine(x + radius * lines[j], y + radius * lines[j + 1],
      x + radius * lines[j + 2], y + radius * lines[j + 3], r, g, b, 1, lines[j + 4] * s)
  end
end

local function preview(s)
  ui.SeparatorText("Preview")
  original = ui.Checkbox("Original", original)
  if ui.GetContentRegionAvail() > ui.CalcTextSize("Original  Grayscale") + 76 * s then ui.SameLine() end
  grayscale = ui.Checkbox("Grayscale", grayscale)
  local chat = settings.Option("vision_chat") == 1 and not original
  local rings = settings.Option("vision_ring") == 1 and not original
  local patterns = settings.Option("vision_patterns") == 1 and not original
  local symbols = settings.Option("vision_symbols") == 1 and not original
  local x, y = ui.GetCursorScreenPos()
  local width = ui.GetContentRegionAvail()
  local _, h = T.TextSize("Ag", 4)
  local step = h + 9 * s
  local radius = math.min(40 * s, width / 8.4)
  local cy = y + radius * 0.60 + 11 * s
  local top = cy + radius * 0.56
  local barY = top + step + 10 * s
  local chatY = barY + step * 2 + 12 * s
  local height = chatY + step * 4 + 6 * s - y
  ui.Dummy(width, height)
  ui.DrawRectFilled(x, y, x + width, y + height, grayscale and 0.05 or 0.035, 0.05, grayscale and 0.05 or 0.077, 1, 5 * s)
  for i, name in ipairs(tiers) do
    local mid = x + (i - 0.5) * width / 3
    ring(mid, cy, radius, s, presets[rings and selected or 0].ring[i], patterns and i or 0)
    T.Text(mid, top, T.Fit(name, width / 3 - 3 * s, 4), C.ink, 4, "center")
  end
  ui.DrawRectFilled(x, barY - 10 * s, x + width, chatY - 6 * s, grayscale and 0.117 or 0.082, 0.117, grayscale and 0.117 or 0.17, 1)
  local x0 = x + T.TextSize("Health", 4) + 20 * s
  local x1 = x + width - T.TextSize("92%   High", 4) - 40 * s
  for i = 1, 2 do
    local hp = i == 1
    local fraction = hp and 0.18 or 0.92
    local line = barY + (i - 1) * step
    local mid = line + h / 2
    T.Text(x + 10 * s, line, hp and "Health" or "Aggro", C.ink, 4)
    if x1 > x0 then
      -- The stock target uses hp even at low health, and endurance at 76–99% aggro.
      local palette = modern_palettes.colourVision[modern_palettes.colourVisionModes[selected + 1]]
      local r, g, b = rgb(hp and (original and 0xee5555 or palette.hp) or C.endurance, grayscale)
      ui.DrawRectFilled(x0, mid - 5*s, x1, mid + 5*s, grayscale and 0.24 or 0.18, 0.24, grayscale and 0.24 or 0.33, 1, 2*s)
      ui.DrawRectFilled(x0, mid - 5*s, x0 + (x1 - x0)*fraction, mid + 5*s, r, g, b, 1, 2*s)
      if patterns then meter.pattern(x0, mid - 5*s, x1, mid + 5*s, s, fraction, not hp) end
    end
    local status = x + width - T.TextSize("High", 4) - 10 * s
    T.Text(status - 26 * s, line, hp and "18%" or "92%", C.ink, 4, "right")
    if symbols then meter.symbol(status - 19 * s, mid, s, C.ink, not hp and 92) end
    T.Text(status, line, hp and "Low" or "High", C.ink, 4)
  end
  local nameX = x + T.TextSize(symbols and "[+ Group]" or "Group", 4) + 21 * s
  for i, msg in ipairs(examples) do
    local r, g, b = rgb(presets[chat and selected or 0].chat[i], grayscale)
    local line = chatY + (i - 1) * step
    ui.PushFont(4)
    ui.DrawText(x + 10 * s, line, r, g, b, 1, symbols and msg[1] or msg[2])
    ui.DrawText(nameX, line, r, g, b, 1, msg[3])
    local tx = nameX + ui.CalcTextSize(msg[3]) + 8 * s
    ui.PopFont()
    if tx < x + width - 24 * s then
      T.Text(tx, line, T.Fit(msg[4], x + width - tx - 8 * s, 4), C.ink, 4)
    end
  end
end

function V.draw(s, set, canChange)
  local mode = settings.Option("colour_vision") or 0
  if mode > 0 and presets[mode] then selected = mode end
  local locked = not canChange("colour_vision")
  if locked then ui.BeginDisabled() end
  local enabled, changed = ui.Checkbox("Enable Color Vision", mode > 0)
  if changed then
    set("colour_vision", enabled and selected or 0)
    original = not enabled
  end
  if locked then ui.EndDisabled() end
  ui.TextWrapped(enabled and "Turn off to restore your own chat and target ring colors."
    or "Preview only. Choose a preset without changing your current colors.")
  local left = math.max(221 * s, ui.CalcTextSize("Channel and status symbols") + 40 * s)
  if ui.GetContentRegionAvail() >= left + 286 * s and ui.BeginTable("##vision-columns", 2, ui.TableFlags.SizingFixedFit) then
    ui.TableSetupColumn("Controls", ui.TableColumnFlags.WidthFixed, left)
    ui.TableSetupColumn("Examples", ui.TableColumnFlags.WidthStretch, 0)
    ui.TableNextRow()
    ui.TableNextColumn()
    controls(s, enabled, set, canChange)
    ui.TableNextColumn()
    preview(s)
    ui.EndTable()
  else
    controls(s, enabled, set, canChange)
    preview(s)
  end
  T.RefreshColourVision()
end

return V
