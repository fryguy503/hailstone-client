-- Visibility is the same stock list as Options → Chat Filters. Incoming tab routes are independent.
local windows = hs.UI.windows
local WINDOW, LIST, CHOICE = "OptionsWindow", "FilterList", "FilterComboBox"
local query, revision, rows, matches, summary = "", nil, {}, {}, ""

local function refresh(changed)
  local rev = ui.StateRevision()
  if rev == revision and not changed then return end
  if rev ~= revision then
    rows = windows.List(WINDOW, LIST)
    revision = rev
  end
  local search = query:lower():match("^%s*(.-)%s*$")
  local n = 0
  for i, row in ipairs(rows) do
    if search == "" or row[1]:lower():find(search, 1, true) then
      n = n + 1
      matches[n] = i
    end
  end
  for i = #matches, n + 1, -1 do matches[i] = nil end
  summary = "Chat Filters · " .. n .. (n == 1 and " setting" or " settings")
end

-- FilterComboBox belongs to the selected stock row. Options can select a different row before Undo.
local function choices(index)
  if windows.ListClick(WINDOW, LIST, index - 1) then return windows.ComboInfo(WINDOW, CHOICE) end
end

local function selectSetting(value)
  if not windows.ComboSelect(WINDOW, CHOICE, value) then return false end
  revision = nil
  ui.Invalidate()
  return true
end

local function picker(index, onChange)
  local row = rows[index]
  ui.PushID(index)
  if ui.BeginCombo("##visibility", row[2]) then
    local options, previous = choices(index)
    if options then
      for i, label in ipairs(options) do
        local value = i - 1
        ui.PushID(i)
        if ui.Selectable(label, value == previous) and value ~= previous and selectSetting(value) and onChange then
          onChange(row[1] .. " · " .. label, function()
            local current, selected = choices(index)
            if not current or selected ~= value or not current[previous + 1] then return false end
            return selectSetting(previous)
          end)
        end
        ui.PopID()
      end
    end
    ui.EndCombo()
  end
  ui.PopID()
end

return function(x, y, w, h, s, onChange)
  local searchW = math.min(340 * s, w * 0.56)
  ui.SetCursorScreenPos(x, y)
  ui.SetNextItemWidth(searchW)
  local value, changed = ui.InputTextWithHint("##visibility search", "Search visibility settings", query, 128)
  if changed then query = value end
  refresh(changed)
  ui.DrawText(x + searchW + 14 * s, y + 6 * s, 0.66, 0.72, 0.78, 1, summary)
  ui.DrawRectFilled(x, y + 36 * s, x + w, y + 72 * s, 0.09, 0.18, 0.25, 1, 4 * s)
  ui.DrawText(x + 12 * s, y + 47 * s, 0.76, 0.82, 0.88, 1,
    "Visibility applies across all tabs. Hidden messages keep their destination.")

  local top, height, rowH = y + 76 * s, math.max(s, h - 76 * s), 43 * s
  ui.SetCursorScreenPos(x, top)
  if ui.BeginChild("##chat visibility", w, height, false, ui.WindowFlags.NoBackground) then
    if changed then ui.SetScrollY(0) end
    local left, origin = ui.GetCursorScreenPos()
    local width = ui.GetContentRegionAvail()
    local pickerW = math.min(170 * s, width * 0.45)
    local first = math.max(1, math.floor((top - origin) / rowH) + 1)
    local last = math.min(#matches, math.ceil((top + height - origin) / rowH))
    for i = first, last do
      local index, ry = matches[i], origin + (i - 1) * rowH
      if i % 2 == 1 then ui.DrawRectFilled(left, ry, left + width, ry + rowH, 0.10, 0.14, 0.18, 1) end
      ui.DrawLine(left, ry + rowH - s, left + width, ry + rowH - s, 0.15, 0.20, 0.26, 1, s)
      ui.PushClipRect(left, ry, left + width - pickerW - 18 * s, ry + rowH, true)
      ui.DrawText(left + 12 * s, ry + 15 * s, 0.92, 0.94, 0.97, 1, rows[index][1])
      ui.PopClipRect()
      ui.SetCursorScreenPos(left + width - pickerW - 10 * s, ry + 9 * s)
      ui.SetNextItemWidth(pickerW)
      picker(index, onChange)
    end
    if #matches == 0 then
      ui.DrawText(left + 12 * s, top + 15 * s, 0.66, 0.72, 0.78, 1, "No matching visibility settings")
    end
    ui.SetCursorScreenPos(left, origin + #matches * rowH)
    ui.Dummy(1, 1)
  end
  ui.EndChild()
end
