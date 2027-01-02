-- Window Cards editor. The native chat manager owns all edits and returns a snapshot only when its settings change.
-- Keep the view and derived lists private to this window. The closed window asks only whether it is shown.
local API = hs.UI
local OptionContributions = dofile("lib/option_contributions.lua")
if not API.Supports("chat", "ManagerState") then return end

local WINDOW = "ChatWindowManagerWindow"
local TITLE = "Chat Window Manager"
local ID = "Chat Window Manager###chat-window-manager"
local bubbles = API.Supports("chat", "BubbleSettings") and API.Supports("chat", "SetBubbleSetting")
  and dofile("lib/chat_bubble_manager.lua")
local board = dofile("lib/chat_filter_board.lua")
local visibility = dofile("lib/chat_visibility.lua")
local chatFade = dofile("lib/chat_fade.lua")
local resetScroll = false
local pages = { "Filters", "Formatting", "Appearance", "Tab settings" }
local classLabels = { "Off", "Abbreviation", "Full name" }
local channelLabels = { "Standard", "Full tags", "Short tags" }
local times = { "off", "12h-seconds", "24h-minutes", "24h-seconds" }
local timeLabels = { "Off", "12-hour", "24-hour", "24-hour with seconds" }
local hitModes = { [0] = "Mixed", "Normal", "Abbreviated", "Number only" }
local hitModeCategories = { "Your Hits", "Your Misses", "You Being Hit", "You Being Missed", "Others' Hits",
  "Others' Misses", "All hit reports", "Direct Spell Damage", "Damage Over Time", "Healing", "Healing Over Time" }
local allHitModes = 7 -- the public ChatHitModes/ChatSetHitMode index for both melee and spells
local tellChannel = { name = "Tell" }
local tabSizes = {}
for px = 10, 30 do tabSizes[#tabSizes + 1] = tostring(px) end
local sizeLabels = {}
for i = 0, 64 do sizeLabels[i] = tostring(i) end

local function rgb(value) return (value >> 16 & 255) / 255, (value >> 8 & 255) / 255, (value & 255) / 255, 1 end
local function color(value) return { rgb(value) } end
local shell, title, side = color(0x161c25), color(0x232e3d), color(0x1a222d)
local inset, control, border = color(0x111822), color(0x202a37), color(0x334153)
local edge, line, selected = color(0x495b71), color(0x273341), color(0x233d53)
local text, muted, accent = color(0xebf0f7), color(0xa7b6c7), color(0x9ad4f5)
local panel = color(0x1a232e)
local hover, header, danger = color(0x2a4054), color(0x202b39), color(0xffc5bd)
local clear = { 0, 0, 0, 0 }

local state, revision = {}, nil
local selectedKind, slot, serial, page = "tab", 1, nil, "Formatting"
local category, query, nameDraft, textDraft = 0, "", "", ""
local status, confirmation, destination, destinationSerial = "", nil, nil, nil
local filterFallback = "Removing a filter returns it to Main Chat."
local byWindow, titleCounts = {}, {}
local receives, available, preview = {}, {}, {}
local previewPieces, previewPieceCount, previewRows, previewStep = {}, 0, 0, 0
local previewWidth, previewScale
local filterRev, filterSlot, filterQuery, filterCategory, previewRev, previewSlot
local expandedHitModes, hitModeView, hitModeRevision = false, nil, nil
local opened, testOpened = false, false
local openChatWide = false
modern_options_destinations = modern_options_destinations or {}
modern_options_destinations[WINDOW] = function()
  openChatWide = true
  API.windows.Show(WINDOW, true)
  ui.Invalidate()
end
local scale, viewBottom, bodyTop = 1, 0, 0
local positionX, positionY, dragX, dragY

local function rect(x, y, w, h, c, rounding)
  ui.DrawRectFilled(x, y, x + w, y + h, c[1], c[2], c[3], c[4], (rounding or 0) * scale)
end

local function outline(x, y, w, h, c, rounding)
  ui.DrawRect(x, y, x + w, y + h, c[1], c[2], c[3], c[4], (rounding or 0) * scale, scale)
end

local function label(x, y, value, c)
  c = c or text
  ui.DrawText(x, y, c[1], c[2], c[3], c[4], value)
end

local function clippedLabel(x, y, w, h, value, c)
  if w <= 0 then return end
  ui.PushClipRect(x, y, x + w, y + h, true)
  label(x, y, value, c)
  ui.PopClipRect()
end

local function at(x, y) ui.SetCursorScreenPos(x, y) end
local function button(value, x, y, w, h, active, disabled)
  at(x, y)
  if active then ui.PushStyleColor(ui.Col.Button, table.unpack(selected)) end
  if disabled then ui.BeginDisabled() end
  local pressed = ui.Button(value, w, h)
  if disabled then ui.EndDisabled() end
  if active then ui.PopStyleColor() end
  return pressed
end

local function quietButton(value, x, y, w, h, active, ink)
  at(x, y)
  ui.PushStyleVar(ui.StyleVar.FrameBorderSize, 0)
  ui.PushStyleColor(ui.Col.Button, table.unpack(active and selected or clear))
  if ink then ui.PushStyleColor(ui.Col.Text, table.unpack(ink)) end
  local pressed = ui.Button(value, w, h)
  ui.PopStyleColor(ink and 2 or 1)
  ui.PopStyleVar()
  return pressed
end

local function check(value, checked, x, y, disabled)
  at(x, y)
  if disabled then ui.BeginDisabled() end
  local result, changed = ui.Checkbox(value, checked == true)
  if disabled then ui.EndDisabled() end
  if changed then return result end
end

local function appearanceCheck(labelText, checked, x, y)
  local result = check(labelText, checked, x, y)
  if checked == nil and result == nil then
    local left, top, _, bottom = ui.GetItemRect()
    local size = bottom - top
    rect(left + size * 0.25, top + size * 0.44, size * 0.5, size * 0.12, accent, 1)
  end
  return result
end

local function combo(id, current, values, labels, x, y, w)
  local value
  at(x, y)
  ui.SetNextItemWidth(w)
  if ui.BeginCombo(id, labels and labels[current] or values[current] or "Mixed") then
    for i, entry in ipairs(values) do
      ui.PushID(i)
      if ui.Selectable(labels and labels[i] or entry, i == current) then value = i end
      ui.PopID()
    end
    ui.EndCombo()
  end
  return value
end

local function itemText(entry, field)
  if field == "size" then return entry.label end
  if field == "name" then return entry.name == "" and "UI default" or entry.name end
  return (entry == "" or entry == "Default") and "UI default" or entry
end

local function entriesCombo(id, current, values, field, x, y, w, placeholder)
  local value
  at(x, y)
  ui.SetNextItemWidth(w)
  if ui.BeginCombo(id, current and itemText(current, field) or placeholder or "Choose…") then
    for i, entry in ipairs(values) do
      ui.PushID(i)
      if ui.Selectable(itemText(entry, field), entry == current) then value = entry end
      ui.PopID()
    end
    ui.EndCombo()
  end
  return value
end

local function indexOf(list, value)
  for i, entry in ipairs(list) do if entry == value then return i end end
  return 1
end

local function entryById(list, id, index)
  for _, entry in ipairs(list) do
    if entry.id == id and (index == nil or (entry.index or 0) == index) then return entry end
  end
end

local function choose(kind, item, nextPage)
  selectedKind, slot, serial = kind, item and item.slot or 0, item and item.serial or 0
  nameDraft, destination, destinationSerial, confirmation = item and item.name or "", nil, nil, nil
  resetScroll = true
  if nextPage then page = nextPage end
  if kind == "bubbles" then bubbles.Open() end
  filterRev, previewRev = nil, nil
  ui.Invalidate()
end

local function run(action, item, value, extra, success)
  local ok, tab, token = API.chat.ManagerAction(action, item and item.slot or 0, item and item.serial or 0, value, extra)
  if ok then
    status = success or "Chat settings updated."
    revision, filterRev, previewRev = nil, nil, nil
    if tab and token then
      selectedKind, slot, serial = "tab", tab, token
      confirmation, destination, destinationSerial, nameDraft = nil, nil, nil, ""
      if action == "new-window" or action == "new-tab" then page = "Tab settings" end
    end
    ui.Invalidate()
  else
    status = "Could not apply the chat change."
  end
  return ok
end

local history = {}
local function message(value)
  status = value
  ui.Invalidate()
end
local function remember(description, undo)
  if #history >= 50 then table.remove(history, 1) end
  history[#history+1] = undo
  message(description)
end
local function undoChange()
  local undo = table.remove(history)
  if not undo then return end
  local ok = undo()
  revision, filterRev, previewRev, hitModeRevision = nil, nil, nil, nil
  message(ok and "Last change undone" or "Settings changed elsewhere. Could not undo.")
end

local function create(window, name)
  local action = window and "new-tab" or "new-window"
  local ok, id, token = API.chat.ManagerAction(action, window and window.slot or 0,
    window and window.serial or 0, name)
  if not ok then return false end
  choose("board")
  remember("Created " .. name, function()
    local tab = state.tabs[id]
    if not tab or tab.serial ~= token or tab.name ~= name then return false end
    if #API.chat.ManagerFilters(id, token, -1, "") ~= 0 then return false end
    return API.chat.ManagerAction("close-tab", id, token)
  end)
  return true
end

local boardActions = { choose=choose, create=create, status=message, remember=remember }
local function setting(action, value, before, description)
  if not run(action, nil, value) then return false end
  local inverse = action == "text-add" and "text-remove" or action == "text-remove" and "text-add" or action
  remember(description, function()
    if action == "full-menus" and state.fullMenus ~= value then return false end
    if action == "search-button" and state.showSearchButton ~= value then return false end
    if action == "text-enabled" and state.textEnabled ~= value then return false end
    if action == "tells" and state.tells ~= value then return false end
    return API.chat.ManagerAction(inverse, 0, 0, before)
  end)
  return true
end

local function selectedItem()
  if selectedKind ~= "tab" and selectedKind ~= "window" then return nil end
  local items = selectedKind == "tab" and state.tabs or byWindow
  local item = items[slot]
  if item and (not serial or item.serial == serial) then return item end
end

local function refresh()
  local rev, fresh = API.chat.ManagerState(revision, state)
  if not rev then return false end
  if fresh then
    revision, state = rev, fresh
    for window in pairs(byWindow) do byWindow[window] = nil end
    for _, window in ipairs(state.windows) do
      byWindow[window.slot] = window
      window.label = window.name .. " [" .. window.slot .. "]"
    end
    for _, font in ipairs(state.fontSizes) do
      if not font.label then
        font.label = string.format("%d px%s (style %d)", font.size, font.bold and " bold" or "", font.id)
      end
    end
    for name in pairs(titleCounts) do titleCounts[name] = nil end
    for _, tab in pairs(state.tabs) do titleCounts[tab.name] = (titleCounts[tab.name] or 0) + 1 end
    local main = state.tabs[1]
    if not main then return false end
    filterFallback = "Removing a filter returns it to " .. main.name .. "."
    board.Refresh(state, rev)
    local item = selectedItem()
    if not item and (selectedKind == "tab" or selectedKind == "window") then
      if selectedKind == "tab" and slot == 0 then choose("tab", main)
      elseif selectedKind == "window" and slot == 0 then choose("window", byWindow[main.window])
      else choose("board") end
    end
    if item and (not serial or nameDraft == "") then serial, nameDraft = item.serial, item.name end
  end
  return state.tabs and state.tabs[1]
end

local function filterRows(tab, rows, titleText, x, y, w, here)
  local s, rowH = scale, 37 * scale
  label(x, y, titleText)
  y = y + 22 * s
  if #rows == 0 then
    rect(x, y, w, rowH, panel, 4)
    outline(x, y, w, rowH, border, 4)
    label(x + 10 * s, y + 10 * s, query ~= "" and "No matching filters" or "No filters in this category", muted)
    return y + rowH
  end
  local first = math.max(1, math.floor((bodyTop - y) / rowH) + 1)
  local last = math.min(#rows, math.ceil((viewBottom - y) / rowH))
  rect(x, y, w, #rows * rowH, panel, 4)
  outline(x, y, w, #rows * rowH, border, 4)
  for i = first, last do
    local row = rows[i]
    local ry = y + (i - 1) * rowH
    if here then
      rect(x + 1, ry + 1, w - 2, rowH - 1, selected)
      rect(x + 1, ry + 1, 2 * s, rowH - 1, accent)
    end
    rect(x + 2 * s, ry + rowH - s, w - 4 * s, s, line)
    local nameWidth = ui.CalcTextSize(row.name)
    local textWidth = w - 88 * s
    clippedLabel(x + 10 * s, ry + 11 * s, textWidth, rowH, row.name)
    if not here and row.owner and nameWidth + 12 * s < textWidth then
      clippedLabel(x + 17 * s + nameWidth, ry + 11 * s, textWidth - nameWidth - 7 * s, rowH, row.owner, muted)
    end
    if not here or not tab.main then
      ui.PushID(row.id)
      if button(here and "Remove" or "Add", x + w - 66 * s, ry + 5 * s, 56 * s, 26 * s) then
        board.Move(row.id, here and 1 or tab.slot)
      end
      ui.PopID()
    end
  end
  return y + #rows * rowH
end

local function filtersPage(tab, x, y, w)
  local s = scale
  at(x, y)
  ui.SetNextItemWidth(w * 0.62)
  local value, changed = ui.InputTextWithHint("##filter search", "Search filters", query, 128)
  if changed then query = value end
  ui.BeginDisabled(query ~= "")
  local choice = entriesCombo("##category", entryById(state.categories, category), state.categories, "name",
    x + w * 0.62 + 8 * s, y, w * 0.38 - 8 * s)
  ui.EndDisabled()
  if choice then category = choice.id end
  if filterRev ~= revision or filterSlot ~= slot or filterQuery ~= query or filterCategory ~= category then
    local r, a = API.chat.ManagerFilters(tab.slot, tab.serial, category, query, receives, available)
    if r and a then
      receives, available = r, a
      for _, row in ipairs(available) do
        local owner = byWindow[row.window]
        row.owner = owner and titleCounts[row.destination] and titleCounts[row.destination] > 1
          and ("In " .. owner.name .. " / " .. row.destination) or ("In " .. row.destination)
      end
    end
    filterRev, filterSlot, filterQuery, filterCategory = revision, slot, query, category
  end
  local width = (w - 12 * s) / 2
  local bottom = math.max(filterRows(tab, receives, "Receives", x, y + 45 * s, width, true),
    filterRows(tab, available, "Available", x + width + 12 * s, y + 45 * s, width, false))
  label(x, bottom + 10 * s, tab.main and "Assign a filter to another tab to move it from the default destination."
    or filterFallback, muted)
  return bottom + 33 * s
end

local function colorEdit(id, value, x, y, disabled)
  local r, g, b = rgb(value)
  at(x, y)
  if disabled then ui.BeginDisabled() end
  local nr, ng, nb, changed = ui.ColorEdit3(id, r, g, b, ui.ColorEditFlags.NoInputs | ui.ColorEditFlags.NoLabel)
  if disabled then ui.EndDisabled() end
  if changed then return (math.floor(nr * 255 + 0.5) << 16) | (math.floor(ng * 255 + 0.5) << 8) | math.floor(nb * 255 + 0.5) end
end

local function measurePreview(width)
  local _, lineHeight = ui.CalcTextSize("Ag")
  local count, lineIndex = 0, 0
  previewStep = math.max(23 * scale, lineHeight + 5 * scale)
  for _, row in ipairs(preview) do
    local offset = 0
    for _, span in ipairs(row) do
      -- Keep spaces between color spans, including the timestamp and channel prefix.
      for piece in span.text:gmatch("%S*%s*") do
        if piece ~= "" then
          local pieceWidth = ui.CalcTextSize(piece)
          if offset > 0 and offset + pieceWidth > width and piece:find("%S") then
            offset, lineIndex = 0, lineIndex + 1
          end
          count = count + 1
          local placed = previewPieces[count] or {}
          previewPieces[count] = placed
          placed.text, placed.x, placed.row, placed.width = piece, offset, lineIndex, pieceWidth
          placed.color, placed.background = span.color, span.background
          offset = offset + pieceWidth
        end
      end
    end
    lineIndex = lineIndex + 1
  end
  previewPieceCount, previewRows = count, lineIndex
end

local function previewBox(tab, x, y, w, presets)
  local s = scale
  if previewRev ~= revision or previewSlot ~= tab.slot then
    preview = API.chat.ManagerPreview(tab.slot, tab.serial, preview) or preview
    previewRev, previewSlot = revision, tab.slot
    previewWidth = nil
  end
  if previewWidth ~= w or previewScale ~= s then
    previewWidth, previewScale = w, s
    ui.PushChatFont(tab.font or 3, tab.face)
    measurePreview(w - 25 * s)
    ui.PopFont()
  end
  local h = math.max(150 * s, 59 * s + previewRows * previewStep)
  rect(x, y, w, h, inset, 4)
  outline(x, y, w, h, edge, 4)
  rect(x + s, y + s, w - 2 * s, 39 * s, header, 3)
  label(x + 10 * s, y + 13 * s, "Message preview")
  if presets then
    local standard = not tab.showLevel and tab.classLabel == "Off" and not tab.classColor and not tab.mentions
      and tab.tags == "Standard" and tab.time == "off" and (not tab.stampColor or tab.stampColor == 0xa7b9d1)
    local compact = tab.showLevel and tab.classLabel == "Abbreviation" and tab.classColor and tab.mentions
      and tab.tags == "Short tags" and tab.time == "24h-seconds" and (not tab.stampColor or tab.stampColor == 0xa7b9d1)
    label(x + 112 * s, y + 13 * s, standard and "Standard" or compact and "Compact example" or "Custom", muted)
    local right = x + w - 9 * s
    if not standard then
      right = right - 108 * s
      if button("Restore standard", right, y + 6 * s, 108 * s, 27 * s) then
        run("format-standard", tab, nil, nil, "Standard formatting restored.")
      end
      right = right - 6 * s
    end
    if not compact and button("Try compact format", right - 132 * s, y + 6 * s, 132 * s, 27 * s) then
      run("format-compact", tab, nil, nil, "Compact formatting shown on this tab.")
    end
  else
    if tab.highlight then
      local r, g, b, a = rgb(tab.color or 0xff0000)
      ui.DrawLine(x + s, y + 41 * s, x + w - s, y + 41 * s, r, g, b, a, s)
    end
    if tab.scrollbar then rect(x + w - 7 * s, y + 42 * s, 6 * s, h - 43 * s, border, 2) end
  end
  ui.PushClipRect(x + 1, y + 41 * s, x + w - 1, y + h - 1, true)
  ui.PushChatFont(tab.font or 3, tab.face)
  for i = 1, previewPieceCount do
    local piece = previewPieces[i]
    local px, py = x + 11 * s + piece.x, y + 51 * s + piece.row * previewStep
    local r, g, b, a = rgb(piece.color or 0xa9d7ac)
    if piece.background then
      local br, bg, bb, ba = rgb(piece.background)
      ui.DrawRectFilled(px, py - s, px + piece.width, py + previewStep - 5 * s, br, bg, bb, ba, 2 * s)
    end
    ui.DrawText(px, py, r, g, b, a, piece.text)
  end
  ui.PopFont()
  ui.PopClipRect()
  return y + h
end

local function formattingPage(tab, x, y, w)
  local s = scale
  y = previewBox(tab, x, y, w, true) + 12 * s
  local width, height = (w - 10 * s) / 2, 215 * s
  local right = x + width + 10 * s
  rect(x, y, width, height, panel, 4)
  outline(x, y, width, height, border, 4)
  rect(right, y, width, height, panel, 4)
  outline(right, y, width, height, border, 4)
  local left = x + 12 * s
  right = right + 12 * s
  label(left, y + 14 * s, "Player details")
  label(right, y + 14 * s, "Message prefixes")
  local level = check("Show player level", tab.showLevel, left, y + 38 * s)
  if level ~= nil then run("showLevel", tab, level) end
  local classColor = check("Color names by class", tab.classColor, left + 132 * s, y + 38 * s)
  if classColor ~= nil then run("classColor", tab, classColor) end
  label(left, y + 75 * s, "Class label")
  label(right, y + 43 * s, "Channel labels")
  local class = combo("##class label", indexOf(classLabels, tab.classLabel), classLabels, nil,
    left, y + 95 * s, width - 24 * s)
  if class then run("classLabel", tab, classLabels[class]) end
  local tags = combo("##channel labels", indexOf(channelLabels, tab.tags), channelLabels, nil,
    right, y + 63 * s, width - 24 * s)
  if tags then run("tags", tab, channelLabels[tags]) end
  local mentions = check("Highlight mentions of my name", tab.mentions, left, y + 135 * s)
  if mentions ~= nil then run("mentions", tab, mentions) end
  label(left, y + 179 * s, "Levels and classes appear when known.", muted)
  label(right, y + 109 * s, "Timestamps")
  local time = combo("##timestamps", indexOf(times, tab.time), times, timeLabels, right, y + 128 * s, width - 24 * s)
  if time then run("time", tab, times[time]) end
  label(right, y + 177 * s, "Timestamp color", muted)
  local stamp = colorEdit("##timestamp color", tab.stampColor or 0x8a8a8a, right + 110 * s, y + 170 * s, tab.time == "off")
  if stamp then run("stampColor", tab, stamp) end
  if button("Default color", right + 146 * s, y + 170 * s, 96 * s, 27 * s, false, not tab.stampColor) then
    run("stampColor", tab)
  end
  return y + height + s
end

-- A window has a value only when all its tabs agree. Keep a mixed choice distinct from off or UI default.
local function appearanceControls(item, x, y, w)
  local s = scale
  local window = item.tabs ~= nil
  local highStyle = item.font and item.font >= 8 and (not item.main or (window and #item.tabs > 1))
  local height = (window and 197 or 146) * s + (highStyle and 24 * s or 0)
  rect(x, y, w, height, panel, 4)
  outline(x, y, w, height, border, 4)
  local bottom = y + height
  if window then
    label(x + 12 * s, y + 12 * s, "Messages in all tabs of this window", accent)
    y = y + 26 * s
  end
  local width = (w - 36 * s) / 2
  local left, right = x + 12 * s, x + width + 24 * s
  label(left, y + 12 * s, "Font face")
  label(right, y + 12 * s, "Font size")
  local face = entriesCombo("##font face", item.face == "" and "Default" or item.face, state.faces, nil,
    left, y + 32 * s, width, "Mixed")
  if face then run(window and "window-face" or "face", item, face == "Default" and "" or face) end
  local font = entriesCombo("##font size", entryById(state.fontSizes, item.font), state.fontSizes, "size",
    right, y + 32 * s, width, "Mixed")
  if font then run(window and "window-font" or "font", item, font.id) end
  if highStyle then
    label(left, y + 67 * s, "Styles 8–10 reset to 3 on non-main tabs at login.", muted)
    y = y + 24 * s
  end
  if window then
    label(right, y + 71 * s, "Timestamps")
    local time = combo("##timestamps", item.time and indexOf(times, item.time), times, timeLabels, right, y + 90 * s, width)
    if time then run("window-time", item, times[time]) end
    y = y + 25 * s
  end
  local scroll = appearanceCheck(item.scrollbar == nil and "Show scrollbar (mixed)" or "Show scrollbar",
    item.scrollbar, left, y + 68 * s)
  if scroll ~= nil then run(window and "window-scrollbar" or "scrollbar", item, scroll) end
  local highlight = appearanceCheck(item.highlight == nil and "Highlight new messages (mixed)" or "Highlight new messages",
    item.highlight, left, y + 105 * s)
  if highlight ~= nil then run(window and "window-highlight" or "highlight", item, highlight) end
  local disabled = item.highlight == false
  local cx = x + w - 147 * s
  local rgbValue = colorEdit("##unread highlight color", item.color or 0xff0000, cx, y + 104 * s, disabled)
  if rgbValue then run(window and "window-color" or "color", item, rgbValue) end
  if window and not item.color then label(cx - 46 * s, y + 110 * s, "Mixed", muted) end
  if button("Default color", cx + 34 * s, y + 104 * s, 101 * s, 27 * s, false, disabled) then
    run(window and "window-color" or "color", item)
  end
  return bottom
end

local function appearancePage(tab, x, y, w)
  local bottom = appearanceControls(tab, x, y, w)
  return previewBox(tab, x, bottom + 12 * scale, w, false)
end

local function rename(item, action, titleText, x, y, w)
  label(x, y, titleText)
  at(x, y + 19 * scale)
  ui.SetNextItemWidth(w - 87 * scale)
  local submitted
  nameDraft, submitted = ui.InputText("##name", nameDraft, 61, ui.InputTextFlags.EnterReturnsTrue)
  local enabled = nameDraft ~= item.name and nameDraft ~= ""
  local clicked = button("Rename", x + w - 78 * scale, y + 19 * scale, 78 * scale, 27 * scale, false, not enabled)
  if enabled and (clicked or submitted) then
    run(action, item, nameDraft)
  end
end

local function moveControls(source, action, item, comboText, actionText, x, y, w)
  local s = scale
  local value = destination and byWindow[destination] or nil
  if destination and (not value or value.serial ~= destinationSerial) then
    destination, destinationSerial, value = nil, nil, nil
  end
  at(x, y)
  ui.SetNextItemWidth(w - 120 * s)
  if ui.BeginCombo("##destination", value and value.name or comboText) then
    for _, window in ipairs(state.windows) do
      if window.slot ~= source then
        ui.PushID(window.slot)
        if ui.Selectable(window.name, window == value) then destination, destinationSerial = window.slot, window.serial end
        ui.PopID()
      end
    end
    ui.EndCombo()
  end
  if button(actionText, x + w - 110 * s, y, 110 * s, 27 * s, false, not value) then
    if run(action, item, value.slot, destinationSerial) then destination, destinationSerial = nil, nil end
  end
end

local function confirm(action, item, titleText, x, y, w)
  if confirmation ~= action then return y end
  local s = scale
  rect(x, y, w, 70 * s, panel, 4)
  outline(x, y, w, 70 * s, border, 4)
  label(x + 11 * s, y + 9 * s, titleText, danger)
  if button("Confirm", x + 11 * s, y + 34 * s, 70 * s, 27 * s) then
    run(action, item)
    confirmation = nil
  end
  if button("Cancel", x + 88 * s, y + 34 * s, 70 * s, 27 * s) then confirmation = nil end
  return y + 72 * s
end

local function tabPage(tab, x, y, w)
  local s = scale
  rect(x, y, w, 154 * s, panel, 4)
  outline(x, y, w, 154 * s, border, 4)
  rename(tab, "rename-tab", "Tab name", x + 12 * s, y + 12 * s, w - 24 * s)
  local left, right, width = x + 12 * s, x + w / 2 + 6 * s, (w - 36 * s) / 2
  label(left, y + 70 * s, "Outgoing channel")
  label(right, y + 70 * s, "Language")
  local current = entryById(state.channels, tab.channel, tab.channel == 20 and tab.channelIndex or nil)
  if not current and tab.channel == 7 then current = tellChannel end
  local channel = entriesCombo("##outgoing channel", current, state.channels, "name", left, y + 88 * s, width)
  if channel then run("channel", tab, channel.id, channel.index) end
  local language = entriesCombo("##language", entryById(state.languages, tab.language), state.languages,
    "name", right, y + 88 * s, width)
  if language then run("language", tab, language.id) end
  local always = check("Always Chat Here", tab.always, left, y + 120 * s)
  if always ~= nil then run("always", tab, always) end
  y = y + 166 * s
  local window = byWindow[tab.window]
  if not window then return y end
  rect(x, y, w, 114 * s, panel, 4)
  outline(x, y, w, 114 * s, border, 4)
  label(left, y + 10 * s, "Tab placement")
  if button("← Move left", left, y + 34 * s, 90 * s, 27 * s, false, window.tabs[1] == tab.slot) then run("reorder", tab, -1) end
  if button("Move right →", left + 97 * s, y + 34 * s, 97 * s, 27 * s, false, window.tabs[#window.tabs] == tab.slot) then
    run("reorder", tab, 1)
  end
  if button("Detach to new window", left + 201 * s, y + 34 * s, 147 * s, 27 * s, false, #window.tabs == 1) then run("detach", tab) end
  moveControls(tab.window, "move-tab", tab, "Move to window…", "Move", left, y + 72 * s, w - 24 * s)
  y = y + 126 * s
  if button("Clear tab text", x, y, 98 * s, 27 * s) then confirmation = "clear" end
  if button("Close tab", x + 106 * s, y, 77 * s, 27 * s, false, tab.main) then confirmation = "close-tab" end
  y = confirm("clear", tab, "Clear the messages in this tab?", x, y + 36 * s, w)
  return confirm("close-tab", tab, "Close this tab? Its filters will go to the default chat tab.", x, y, w)
end

local function fadeCheck(c, field, name, x, y)
  local value = check(name, c[field], x, y)
  if value ~= nil then ui.SetSetting(c.keys[field], value) end
end

local Fade = dofile("lib/idle_fade.lua")
local function fadeControls(window, x, y, w)
  local c, s = chatFade(window.slot), scale
  local inherited = c.fadeMode == "Use global" and not c.legacy and Fade.global()
  local custom = c.fadeMode == "Custom"
  local onChange = (custom and c.fadeChange) or (inherited and inherited.fade and inherited.fadeChange)
  local extra = onChange and 33 * s or 0
  local height = (custom and 188 or inherited and not onChange and 67 or 46) * s + extra
  rect(x, y, w, height, panel, 4)
  outline(x, y, w, height, border, 4)
  ui.PushID(window.slot)
  local col = (w - 12 * s) / 3
  local left, middle, right = x + 12 * s, x + col + 12 * s, x + 2 * col + 12 * s
  label(left, y + 14 * s, "Idle fading")
  local mode = combo("##fadeMode", indexOf(Fade.modes, c.fadeMode), Fade.modes, nil, middle, y + 10 * s, col - 12 * s)
  if mode then ui.SetSetting(c.keys.fadeMode, Fade.modes[mode]) end
  if c.fadeMode == "Use global" then
    label(right, y + 14 * s, c.legacy and "Using window Fades" or "Following UI global", muted)
    if inherited and not onChange then
      local note = not inherited.fade and "Idle fading is off in Options > Interface."
        or "Show on change is off in Options > Interface."
      clippedLabel(left, y + 40 * s, w - 24 * s, 22 * s, note, muted)
    end
  elseif custom then
    fadeCheck(c, "fadeHover", "Show on hover", left, y + 45 * s)
    fadeCheck(c, "fadeChange", "Show on change", middle, y + 45 * s)
    if ui.IsItemHovered() then ui.SetTooltip("Show this window for new messages and tab switches.") end
  end
  if onChange then
    local row = y + (custom and 78 or 45) * s
    fadeCheck(c, "fadeVisibleOnly", "Ignore background tabs", left, row)
    local _, _, edgeX = ui.GetItemRect()
    if ui.IsItemHovered() then
      ui.SetTooltip("Background messages won't restart the timer. Unread indicators still work, and switching tabs still reveals chat.")
    end
    local room = x + w - edgeX - 24 * s
    local note = c.fadeVisibleOnly and "Only the selected tab can trigger a fade-in." or "Messages in any tab reveal chat."
    clippedLabel(edgeX + 12 * s, row + 4 * s, room, 22 * s, note, muted)
  end
  if custom then
    local below = y + extra
    label(left, below + 79 * s, "Keep visible while", muted)
    fadeCheck(c, "fadeCombat", "In combat", left, below + 97 * s)
    fadeCheck(c, "fadeTarget", "Have a target", middle, below + 97 * s)
    fadeCheck(c, "fadePet", "Have a pet", right, below + 97 * s)
    for i, field in ipairs(c.ranges) do
      local px = left + (i - 1) * col
      label(px, below + 133 * s, field.label, muted)
      at(px, below + 151 * s)
      ui.SetNextItemWidth(col - 12 * s)
      local value, changed = ui.SliderInt(field.id, c[field.key], 0, field.max)
      if changed then ui.SetSetting(c.keys[field.key], value) end
    end
  end
  ui.PopID()
  return y + height + 12 * s
end

-- The same character layout keys and ranges as the HUD's Window menu.
local layoutKeys = {}
local function percentSlider(id, key, low, high, x, y, w)
  at(x, y)
  ui.SetNextItemWidth(w)
  local percent = math.floor((tonumber(ui.GetSetting(key)) or 1) * 100 + 0.5)
  local value, changed = ui.SliderInt(id, percent, low, high)
  if changed then ui.SetSetting(key, string.format("%.2f", value / 100)) end
end

local function windowLayout(window, x, y, w)
  local s = scale
  local keys = layoutKeys[window.slot]
  if not keys then
    local suffix = ".Chat" .. window.slot
    keys = { alpha = "hud.alpha" .. suffix, scale = "hud.scale" .. suffix, rolled = "hud.rolled" .. suffix,
      pos = "hud.pos" .. suffix, size = "hud.size" .. suffix }
    layoutKeys[window.slot] = keys
  end
  rect(x, y, w, 234 * s, panel, 4)
  outline(x, y, w, 234 * s, border, 4)
  local left, right, width = x + 12 * s, x + w / 2 + 6 * s, (w - 36 * s) / 2
  rename(window, "rename-window", "Window name", left, y + 12 * s, w - 24 * s)
  label(left, y + 72 * s, "Tab label size (px)")
  local size = combo("##tab label size", indexOf(tabSizes, sizeLabels[window.size]), tabSizes, nil,
    left, y + 91 * s, width)
  if size then run("size", window, tonumber(tabSizes[size])) end
  local key = window.lockKey
  if key then
    local globalLock = ui.GetSetting("hud.locked") == "1"
    local locked = globalLock or ui.GetSetting(key) == "1"
    local newLock = check("Lock window position", locked, right, y + 70 * s, globalLock)
    if newLock ~= nil then ui.SetSetting(key, newLock and "1" or "0") end
  end
  local rolled = check("Collapse to tab strip", ui.GetSetting(keys.rolled) == "1", right, y + 98 * s)
  if rolled ~= nil then ui.SetSetting(keys.rolled, rolled and "1" or "") end
  label(left, y + 133 * s, "Window scale (%)")
  label(right, y + 133 * s, "Opacity (%)")
  percentSlider("##window scale", keys.scale, 50, 250, left, y + 152 * s, width)
  percentSlider("##window opacity", keys.alpha, 15, 100, right, y + 152 * s, width)
  if button("Reset position", left, y + 193 * s, width, 28 * s) then ui.SetSetting(keys.pos, "") end
  if button("Reset size", right, y + 193 * s, width, 28 * s) then
    ui.SetSetting(keys.size, "")
    ui.SetSetting(keys.scale, "")
  end
  return fadeControls(window, x, y + 246 * s, w)
end

local function windowTabs(window, x, y, w)
  local s = scale
  label(x, y, "Individual tabs", accent)
  y = y + 24 * s
  local step = 78 * s
  local bottom = y + #window.tabs * step
  local first = math.max(1, math.floor((bodyTop - y) / step) + 1)
  local last = math.min(#window.tabs, math.ceil((viewBottom - y) / step))
  y = y + (first - 1) * step
  for i = first, last do
    local id = window.tabs[i]
    local tab = state.tabs[id]
    ui.PushID(id)
    rect(x, y, w, 70 * s, panel, 4)
    outline(x, y, w, 70 * s, border, 4)
    label(x + 12 * s, y + 10 * s, sizeLabels[i], muted)
    clippedLabel(x + 34 * s, y + 10 * s, w / 2 - 38 * s, 20 * s, tab.name)
    local font = entryById(state.fontSizes, tab.font)
    if font then clippedLabel(x + w / 2, y + 10 * s, w / 2 - 8 * s, 20 * s, font.label, muted) end
    local width = (w - 12 * s) / #pages
    for index, name in ipairs(pages) do
      local left = x + 6 * s + (index - 1) * width
      if quietButton(name, left, y + 33 * s, width, 29 * s, false, accent) then choose("tab", tab, name) end
    end
    ui.PopID()
    y = y + step
  end
  return bottom
end

local function windowPage(window, x, y, w)
  local s = scale
  label(x, y + 6 * s, "Window")
  at(x + 63 * s, y)
  ui.SetNextItemWidth(w - 164 * s)
  if ui.BeginCombo("##chat window", window.label) then
    for _, other in ipairs(state.windows) do
      if ui.Selectable(other.label, other == window) then choose("window", other) end
    end
    ui.EndCombo()
  end
  if button("+ Add tab", x + w - 89 * s, y, 89 * s, 27 * s) then run("new-tab", window) end
  y = y + 40 * s
  local wide = w >= 904 * s
  local width = wide and (w - 14 * s) / 2 or w
  local right = wide and x + width + 14 * s or x
  local bottom = appearanceControls(window, right, y, width) + 14 * s
  local layoutBottom = windowLayout(window, x, wide and y or bottom, width)
  local tabsBottom = windowTabs(window, right, wide and bottom or layoutBottom, width)
  y = wide and layoutBottom or tabsBottom
  if #state.windows > 1 then
    moveControls(window.slot, "combine-window", window, "Combine into window…", "Combine windows", x, y, width)
    y = y + 39 * s
  end
  if button("Close window", x, y, 102 * s, 27 * s, false, window.main) then confirmation = "close-window" end
  local last = confirm("close-window", window, "Close this window and return its filters to Main Chat?", x, y + 36 * s, width)
  return math.max(last, tabsBottom)
end

-- Bulk choices can replace a mix of individual modes. Keep just the entries that changed.
local function changeReports(scope, mode)
  local before = {}
  for _, entry in ipairs(API.chat.HitModes()) do
    local id = entry.id
    local applies = scope == id or scope == allHitModes or (scope == "melee" and id < allHitModes)
        or (scope == "spells" and id > allHitModes)
    if applies and id ~= allHitModes and entry.mode ~= mode then before[id] = entry.mode end
  end
  if not next(before) then return end
  if type(scope) == "number" then API.chat.SetHitMode(scope, mode)
  elseif not run(scope, nil, mode) then return end
  revision, hitModeRevision = nil, nil
  remember("Chat hit reports updated", function()
    local current = API.chat.HitModes()
    for id in pairs(before) do
      if not current[id] or current[id].mode ~= mode then return false end
    end
    for id, previous in pairs(before) do API.chat.SetHitMode(id, previous) end
    return true
  end)
end

local function hitModeRow(details, x, y, w)
  local s = scale
  local selectWidth = math.min(w * 0.47, 126 * s)
  clippedLabel(x, y + 6 * s, w - selectWidth - 7 * s, 26 * s, details.name)
  ui.PushID(details.id)
  local mode = combo("##detail hit mode", details.mode + 1, details.modes, nil, x + w - selectWidth, y, selectWidth)
  ui.PopID()
  if mode and mode - 1 ~= details.mode then
    changeReports(details.id, mode - 1)
  end
end

local function individualHitModes(x, y, w)
  local s = scale
  if button(expandedHitModes and "Hide individual hit modes" or "Individual hit modes…",
      x, y, 176 * s, 27 * s, expandedHitModes) then
    expandedHitModes, hitModeRevision = not expandedHitModes, nil
    ui.Invalidate()
  end
  y = y + 36 * s
  if not expandedHitModes then return y end
  if not hitModeView or hitModeRevision ~= revision then
    hitModeView = API.chat.HitModes()
    hitModeRevision = revision
    for _, entry in ipairs(hitModeView) do
      if entry.name == "" or entry.id == allHitModes then entry.name = hitModeCategories[entry.id] end
      entry.modes[0] = hitModes[0]
      for mode = 1, 3 do
        if entry.modes[mode] == "" then
          entry.modes[mode] = mode == 3 and entry.id < allHitModes and entry.id % 2 == 0
              and "Miss only" or hitModes[mode]
        end
      end
    end
  end
  rect(x, y, w, 309 * s, panel, 4)
  outline(x, y, w, 309 * s, border, 4)
  local left, right, width = x + 12 * s, x + w / 2 + 6 * s, (w - 36 * s) / 2
  label(left, y + 12 * s, "Melee")
  label(right, y + 12 * s, "Spells")
  for _, entry in ipairs(hitModeView) do
    if entry.id < allHitModes then
      hitModeRow(entry, left, y + (36 + (entry.id - 1) * 34) * s, width)
    elseif entry.id > allHitModes then
      hitModeRow(entry, right, y + (36 + (entry.id - allHitModes - 1) * 34) * s, width)
    else
      hitModeRow(entry, left, y + 267 * s, w - 24 * s)
    end
  end
  rect(left, y + 252 * s, w - 24 * s, s, border)
  return y + 309 * s
end

local function textFilters(x, y, w)
  local s = scale
  local height = (125 + 34 * #state.textFilters) * s
  rect(x, y, w, height, panel, 4)
  outline(x, y, w, height, border, 4)
  label(x + 12 * s, y + 12 * s, "Text filters")
  local enabled = check("Hide messages matching a text filter", state.textEnabled, x + 12 * s, y + 36 * s, not state.textAvailable)
  if enabled ~= nil then setting("text-enabled", enabled, state.textEnabled, enabled and "Text filters on" or "Text filters off") end
  at(x + 12 * s, y + 75 * s)
  ui.SetNextItemWidth(w - 112 * s)
  ui.BeginDisabled(not state.textAvailable)
  local submitted
  textDraft, submitted = ui.InputTextWithHint("##text filter", "Text a line starts with, or *text anywhere", textDraft,
    256, ui.InputTextFlags.EnterReturnsTrue)
  ui.EndDisabled()
  local canAdd = state.textAvailable and textDraft ~= "" and textDraft ~= "*"
  local add = button("Add filter", x + w - 93 * s, y + 75 * s, 81 * s, 27 * s, false, not canAdd)
  if canAdd and (add or submitted) then
    if setting("text-add", textDraft, textDraft, "Text filter added") then textDraft = "" end
  end
  for i, phrase in ipairs(state.textFilters) do
    local ry = y + (111 + (i - 1) * 34) * s
    if ry + 34 * s >= bodyTop and ry < viewBottom then
      clippedLabel(x + 12 * s, ry + 7 * s, w - 274 * s, 26 * s, phrase)
      label(x + w - 250 * s, ry + 7 * s, phrase:sub(1, 1) == "*" and "Contains · case sensitive" or "Starts with", muted)
      ui.PushID(i)
      if button("Remove", x + w - 87 * s, ry, 75 * s, 27 * s) then setting("text-remove", phrase, phrase, "Text filter removed") end
      ui.PopID()
    end
  end
  return y + height
end

local function globalPage(x, y, w)
  local s = scale
  rect(x, y, w, 130 * s, panel, 4)
  outline(x, y, w, 130 * s, border, 4)
  local group = OptionContributions.Collect()["setting:use_tell_windows"]
  local tells = check("Use Tell Windows", state.tells, x + 12 * s, y + 12 * s, group and group.disabled)
  if tells ~= nil then setting("tells", tells, state.tells, tells and "Tell windows on" or "Tell windows off") end
  local width, right = (w - 36 * s) / 2, x + w / 2 + 6 * s
  if state.showSearchButton ~= nil then
    local show = check("Show search button", state.showSearchButton, right, y + 12 * s)
    if ui.IsItemHovered() then ui.SetTooltip("You can still right-click the chat output and choose Search chat...") end
    if show ~= nil then
      setting("search-button", show, state.showSearchButton, show and "Search button shown" or "Search button hidden")
    end
  end
  label(x + 12 * s, y + 47 * s, "Melee hit reports")
  label(right, y + 47 * s, "Spell hit reports")
  local melee = combo("##melee reports", (state.melee or 0) + 1, hitModes, nil, x + 12 * s, y + 65 * s, width)
  if melee then changeReports("melee", melee - 1) end
  local spell = combo("##spell reports", (state.spells or 0) + 1, hitModes, nil, right, y + 65 * s, width)
  if spell then changeReports("spells", spell - 1) end
  local note = state.fullMenus and "Right-click a chat tab for filters, hit modes and fonts."
    or "Turn on Full right-click menus below for filters, hit modes and fonts."
  clippedLabel(x + 12 * s, y + 102 * s, w - 24 * s, 22 * s, note, muted)
  y = y + 142 * s
  if group then
    at(x + 12 * s, y)
    ui.PushTextWrapPos()
    OptionContributions.DrawGroup(group)
    ui.PopTextWrapPos()
    local _, nextY = ui.GetCursorScreenPos()
    y = nextY + 6 * s
  end
  return individualHitModes(x, textFilters(x,y,w) + 10 * s, w)
end

local function drawDetail(x, y, w)
  local s = scale
  local item = selectedItem()
  if selectedKind == "global" then
    label(x, y + 3 * s, "Chat-wide settings")
    if bubbles and button("Chat bubbles", x + w - 104 * s, y, 104 * s, 25 * s) then choose("bubbles") end
    return globalPage(x, y + 35 * s, w)
  end
  if not item then return y end
  if selectedKind == "window" then return windowPage(item, x, y, w) end
  ui.PushFont(3, 22)
  clippedLabel(x, y, w, 30 * s, item.name)
  ui.PopFont()
  local px = x
  for _, name in ipairs(pages) do
    local bw = ui.CalcTextSize(name) + 21 * s
    if quietButton(name, px, y + 35 * s, bw, 33 * s, name == page, name ~= page and muted or nil) then
      page, confirmation = name, nil
      ui.SetScrollY(0)
      ui.Invalidate()
    end
    if name == page then rect(px, y + 66 * s, bw, 2 * s, accent) end
    px = px + bw + 4 * s
  end
  rect(x, y + 68 * s, w, s, border)
  y = y + 80 * s
  if page == "Filters" then return filtersPage(item, x, y, w) end
  if page == "Appearance" then return appearancePage(item, x, y, w) end
  if page == "Tab settings" then return tabPage(item, x, y, w) end
  return formattingPage(item, x, y, w)
end

local function fullMenus(x,y)
  local s = scale
  at(x,y)
  if ui.InvisibleButton("##full menus", 169*s, 30*s, ui.ButtonFlags.EnableNav) then
    setting("full-menus", not state.fullMenus, state.fullMenus,
      state.fullMenus and "Short right-click menus" or "Full right-click menus")
  end
  local hot = ui.IsItemHovered() or ui.IsItemFocused()
  rect(x,y+7*s,30*s,17*s,state.fullMenus and accent or edge,9)
  ui.DrawCircleFilled(x+(state.fullMenus and 21 or 9)*s,y+15.5*s,5.5*s,
    table.unpack(state.fullMenus and inset or text))
  label(x+38*s,y+8*s,"Full right-click menus",hot and accent or text)
  if hot then ui.SetTooltip("Show the full menu on chat tabs and output, including Filters and Hit Modes.") end
end

local function eye(x, y, c)
  local s = scale
  for i=-1,1,2 do
    ui.DrawLine(x-7*s,y,x-3*s,y+i*4*s,table.unpack(c))
    ui.DrawLine(x-3*s,y+i*4*s,x+3*s,y+i*4*s,table.unpack(c))
    ui.DrawLine(x+3*s,y+i*4*s,x+7*s,y,table.unpack(c))
  end
  ui.DrawCircleFilled(x,y,2*s,table.unpack(c))
end

local function nav(id, name, kind, x, y, width, active)
  local s = scale
  at(x,y)
  if ui.InvisibleButton(id,width,42*s,ui.ButtonFlags.EnableNav) then choose(kind) end
  local c = (active or ui.IsItemHovered() or ui.IsItemFocused()) and accent or muted
  local ix, iy = x+11*s, y+21*s
  if kind == "visibility" then
    eye(ix,iy,c)
  elseif kind == "text" then
    for i=0,2 do rect(ix+(i*2-7)*s,iy+(i*4-4)*s,(14-i*4)*s,1.5*s,c) end
  else
    outline(ix-7*s,iy-7*s,6*s,6*s,c,1)
    outline(ix+s,iy+s,6*s,6*s,c,1)
    rect(ix-5*s,iy-s,s,6*s,c)
    rect(ix-5*s,iy+4*s,6*s,s,c)
  end
  label(x+25*s, y+14*s, name, c)
  if active then rect(x,y+41*s,width,2*s,accent) end
end

local function content(x, y, w, h)
  local s = scale
  if selectedKind == "board" then
    board.Draw(x,y,w,h,s)
  elseif selectedKind == "visibility" then
    visibility(x+14*s, y+12*s, w-28*s, h-24*s, s, remember)
  else
    at(x,y)
    viewBottom, bodyTop = y+h, y
    if ui.BeginChild("##chat manager details", w, h, false, ui.WindowFlags.NoBackground) then
      if resetScroll then ui.SetScrollY(0) resetScroll=false end
      local dx,dy=ui.GetCursorScreenPos()
      local dw=ui.GetContentRegionAvail()-36*s
      local bottom
      if selectedKind == "text" then
        label(dx+18*s,dy+17*s,"Text filters hide matching game messages for all characters.",muted)
        bottom = textFilters(dx+18*s,dy+52*s,dw)
      else
        bottom = drawDetail(dx+18*s,dy+14*s,dw)
      end
      at(dx,bottom+11*s)
      ui.Dummy(1,1)
    end
    ui.EndChild()
  end
end

local function drawManager(x, y, w, h, displayW, displayH)
  local s = scale
  rect(x, y, w, h, shell, 7)
  outline(x, y, w, h, edge, 7)
  rect(x + s, y + s, w - 2 * s, 46 * s, title, 6)
  at(x + 1, y + 1)
  ui.InvisibleButton("##move manager", w - 220 * s, 45 * s)
  if ui.IsItemActive() then
    local mx, my = ui.GetMousePos()
    if not dragX then dragX, dragY = mx - x, my - y end
    if ui.IsMouseDragging(ui.Mouse.Left) then
      positionX = math.max(0, math.min(mx - dragX, displayW - w))
      positionY = math.max(0, math.min(my - dragY, displayH - h))
      ui.Invalidate()
    end
  else
    dragX, dragY = nil, nil
  end
  outline(x + 17 * s, y + 17 * s, 14 * s, 11 * s, accent, 2)
  ui.DrawLine(x + 20 * s, y + 27 * s, x + 20 * s, y + 31 * s, table.unpack(accent))
  ui.DrawLine(x + 20 * s, y + 31 * s, x + 24 * s, y + 27 * s, table.unpack(accent))
  ui.PushFont(3, 20)
  label(x + 43 * s, y + 15 * s, TITLE)
  ui.PopFont()
  if quietButton("×##close manager", x + w - 39 * s, y + 9 * s, 28 * s, 28 * s, false, muted) then
    API.windows.Show(WINDOW, false)
  end
  rect(x + s, y + 47 * s, w - 2 * s, s, border)

  if selectedKind == "bubbles" then
    local crumb = x + w - 245 * s
    if quietButton("Chat-wide settings", crumb, y + 9 * s, 116 * s, 28 * s, false, muted) then choose("global") end
    label(crumb + 123 * s, y + 17 * s, "›", accent)
    label(crumb + 139 * s, y + 17 * s, "Chat bubbles", muted)
    at(x + s, y + 48 * s)
    if ui.BeginChild("##chat bubble settings", w - 2 * s, h - 49 * s, false, ui.WindowFlags.NoBackground) then
      local dx, dy = ui.GetCursorScreenPos()
      local dw = ui.GetContentRegionAvail() - 26 * s
      local bottom = bubbles.Draw(dx + 13 * s, dy + 13 * s, dw, s)
      at(dx + s, bottom + 12 * s)
      ui.Dummy(1, 1)
    end
    ui.EndChild()
    return
  end

  if quietButton("Chat-wide settings", x+w-192*s,y+9*s,143*s,29*s,selectedKind=="global",text) then
    choose("global")
  end
  ui.DrawCircle(x+w-193*s,y+23*s,6*s,table.unpack(muted))
  ui.DrawCircleFilled(x+w-193*s,y+23*s,2*s,table.unpack(muted))
  for i=0,7 do
    local angle = i * math.pi / 4
    ui.DrawCircleFilled(x+w+(-193+7*math.cos(angle))*s,y+(23+7*math.sin(angle))*s,1.3*s,table.unpack(muted))
  end
  local top, footer = y+49*s, y+h-49*s
  rect(x+s,top,w-2*s,44*s,side)
  rect(x+s,top+43*s,w-2*s,s,border)
  local primary = board.mode=="Drag & drop" and "Filters" or board.mode
  local fw = ui.CalcTextSize(primary)+31*s
  nav("##routing",primary,"board",x+15*s,top,fw,selectedKind=="board")
  board.Picker(x+15*s+fw,top+5*s,s)
  nav("##visibility","Visibility","visibility",x+51*s+fw,top,94*s,selectedKind=="visibility")
  nav("##text filters","Text filters","text",x+157*s+fw,top,104*s,selectedKind=="text")
  if quietButton("Windows", x+w-198*s, top+6*s, 86*s, 31*s, selectedKind=="window", accent) then
    local item = selectedItem()
    local window = selectedKind == "window" and item or byWindow[(item or state.tabs[1]).window]
    choose("window", window)
  end
  if quietButton("+  Window",x+w-104*s,top+6*s,94*s,31*s,false,accent) then board.New() end
  content(x+s,top+44*s,w-2*s,math.max(s,footer-top-44*s))

  rect(x+s,footer,w-2*s,48*s,control,6)
  rect(x+s,footer,w-2*s,s,border)
  ui.DrawCircle(x+22*s,footer+24*s,7*s,0.48,0.89,0.75,1)
  ui.DrawLine(x+19*s,footer+24*s,x+21*s,footer+26*s,0.48,0.89,0.75,1)
  ui.DrawLine(x+21*s,footer+26*s,x+26*s,footer+21*s,0.48,0.89,0.75,1)
  local summary = status ~= "" and status or board.Count()
  local width = w-(#history>0 and 396 or 327)*s
  clippedLabel(x+37*s,footer+17*s,width,24*s,summary)
  if #history>0 then
    local textWidth = ui.CalcTextSize(summary)
    local left = x + 42*s + math.min(width, textWidth)
    if quietButton("Undo",left,footer+9*s,58*s,30*s,false,accent) then undoChange() end
  end
  fullMenus(x+w-278*s,footer+9*s)
  if button("     Preview",x+w-102*s,footer+9*s,86*s,30*s) then API.chat.Menu(1,true) end
  eye(x+w-86*s,footer+24*s,text)
  board.Dialog(x,y,w,h,s)
end

local function style()
  ui.PushStyleVar(ui.StyleVar.WindowPadding, 0, 0)
  ui.PushStyleVar(ui.StyleVar.FramePadding, 8 * scale, 5 * scale)
  ui.PushStyleVar(ui.StyleVar.FrameRounding, 4 * scale)
  ui.PushStyleVar(ui.StyleVar.FrameBorderSize, scale)
  ui.PushStyleColor(ui.Col.Text, table.unpack(text))
  ui.PushStyleColor(ui.Col.TextDisabled, table.unpack(muted))
  ui.PushStyleColor(ui.Col.Border, table.unpack(border))
  ui.PushStyleColor(ui.Col.Button, table.unpack(control))
  ui.PushStyleColor(ui.Col.ButtonHovered, table.unpack(hover))
  ui.PushStyleColor(ui.Col.ButtonActive, table.unpack(selected))
  ui.PushStyleColor(ui.Col.FrameBg, table.unpack(inset))
  ui.PushStyleColor(ui.Col.FrameBgHovered, table.unpack(control))
  ui.PushStyleColor(ui.Col.FrameBgActive, table.unpack(control))
  ui.PushStyleColor(ui.Col.CheckMark, table.unpack(accent))
  ui.PushStyleColor(ui.Col.PopupBg, table.unpack(side))
  ui.PushStyleColor(ui.Col.Header, table.unpack(selected))
  ui.PushStyleColor(ui.Col.HeaderHovered, table.unpack(hover))
  ui.PushStyleColor(ui.Col.HeaderActive, table.unpack(selected))
end

ui.window(TITLE, function()
  if not API.session.InGame() then
    opened, testOpened = false, false
    return
  end
  if not testOpened then
    testOpened = true
    if ui.GetSetting("test.show.ChatWindowManagerWindow") == "1" then API.windows.Show(WINDOW, true) end
  end
  if not API.windows.Shown(WINDOW) then
    if opened then
      opened, revision, filterRev, previewRev = false, nil, nil, nil
      history = {}
      board.Reset(boardActions)
    end
    return
  end
  if not opened then
    opened, status, confirmation, query = true, "", nil, ""
    history, revision, category, textDraft = {}, nil, 0, ""
    board.Reset(boardActions)
    expandedHitModes, hitModeView, hitModeRevision = false, nil, nil
    page = "Formatting"
    local testPage = ui.GetSetting("test.page.ChatWindowManagerWindow")
    if testPage == "Chat bubbles" and bubbles then choose("bubbles")
    elseif testPage == "Chat-wide settings" then choose("global")
    elseif testPage == "Windows" then choose("window")
    else
      selectedKind, slot, serial = "board", 0, nil
      local i = indexOf(pages, testPage)
      if pages[i] == testPage and testPage ~= "Filters" then selectedKind, page = "tab", testPage end
    end
    ui.SetNextWindowFocus()
  end
  if openChatWide then
    openChatWide = false
    choose("global")
    ui.SetNextWindowFocus()
  end
  local editingBubbles = selectedKind == "bubbles"
  if not editingBubbles and not refresh() then return end
  local io = ui.GetIO()
  scale = math.min(io.uiScale or 1, io.width / (editingBubbles and 980 or 625))
  local width, height = 1024, editingBubbles and 506 or 672
  local w, h = math.min(width * scale, io.width - 16 * scale), math.min(height * scale, io.height - 16 * scale)
  local x = math.floor(math.max(0, math.min(positionX or (io.width - w) / 2, io.width - w)))
  local y = math.floor(math.max(0, math.min(positionY or (io.height - h) / 2, io.height - h)))
  ui.SetNextWindowPos(x, y, ui.Cond.Always)
  ui.SetNextWindowSize(w, h, ui.Cond.Always)
  style()
  if ui.Begin(ID, nil, ui.WindowFlags.NoSavedSettings | ui.WindowFlags.NoTitleBar | ui.WindowFlags.NoResize |
      ui.WindowFlags.NoMove | ui.WindowFlags.NoBackground | ui.WindowFlags.NoScrollbar | ui.WindowFlags.NoScrollWithMouse) then
    ui.PushFont(3, 14)
    drawManager(x, y, w, h, io.width, io.height)
    ui.PopFont()
  end
  ui.End()
  ui.PopStyleColor(14)
  ui.PopStyleVar(4)
end)
