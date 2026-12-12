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
local tabSizes = { "10", "12", "13", "14", "16", "18", "20", "22", "24", "26", "28", "30" }
local sizeLabels = {}
for i = 0, 64 do sizeLabels[i] = tostring(i) end

local function rgb(value) return (value >> 16 & 255) / 255, (value >> 8 & 255) / 255, (value & 255) / 255, 1 end
local function color(value) return { rgb(value) } end
local shell, title, side = color(0x161c25), color(0x232e3d), color(0x1a222d)
local inset, control, border = color(0x111822), color(0x202a37), color(0x334153)
local edge, line, selected = color(0x495b71), color(0x273341), color(0x233d53)
local text, muted, accent = color(0xebf0f7), color(0xa7b6c7), color(0x9ad4f5)
local panel, activeCard, activeBorder = color(0x1a232e), color(0x1b2b3b), color(0x547692)
local hover, header, danger = color(0x2a4054), color(0x202b39), color(0xffc5bd)
local clear = { 0, 0, 0, 0 }

local state, revision = {}, nil
local selectedKind, slot, serial, page = "tab", 1, nil, "Formatting"
local category, query, nameDraft, textDraft = 0, "", "", ""
local status, confirmation, destination, destinationSerial = "", nil, nil, nil
local filterFallback = "Removing a filter returns it to Main Chat."
local byWindow, titleCounts, cards, tabPositions = {}, {}, {}, {}
local receives, available, preview = {}, {}, {}
local previewPieces, previewPieceCount, previewRows, previewStep = {}, 0, 0, 0
local previewWidth, previewScale
local filterRev, filterSlot, filterQuery, filterCategory, previewRev, previewSlot
local cardsRev, cardsWidth, cardsScale, cardHeight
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

local function namedButton(id, value, x, y, w, h, active, windowIcon)
  local pressed
  if windowIcon then pressed = quietButton(id, x, y, w, h, active)
  else pressed = button(id, x, y, w, h, active) end
  local insetX = windowIcon and 25 * scale or 6 * scale
  if windowIcon then
    outline(x + 8 * scale, y + 9 * scale, 12 * scale, 9 * scale, muted, 1)
    rect(x + 9 * scale, y + 10 * scale, 10 * scale, 2 * scale, muted)
  end
  clippedLabel(x + insetX, y + 5 * scale, w - insetX - 6 * scale, h - 5 * scale, value)
  if active then rect(x + 2 * scale, y + h - 2 * scale, w - 4 * scale, 2 * scale, accent) end
  return pressed
end

local function check(value, checked, x, y, disabled)
  at(x, y)
  if disabled then ui.BeginDisabled() end
  local result, changed = ui.Checkbox(value, checked == true)
  if disabled then ui.EndDisabled() end
  if changed then return result end
end

local function combo(id, current, values, labels, x, y, w)
  local value
  at(x, y)
  ui.SetNextItemWidth(w)
  if ui.BeginCombo(id, labels and labels[current] or values[current] or "Choose…") then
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
  if field == "size" then return sizeLabels[entry.size] or "Custom" end
  if field == "name" then return entry.name == "" and "UI default" or entry.name end
  return (entry == "" or entry == "Default") and "UI default" or entry
end

local function entriesCombo(id, current, values, field, x, y, w)
  local value
  at(x, y)
  ui.SetNextItemWidth(w)
  if ui.BeginCombo(id, current and itemText(current, field) or "Choose…") then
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

local function selectedItem()
  if selectedKind == "global" then return nil end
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
    for _, window in ipairs(state.windows) do byWindow[window.slot] = window end
    for name in pairs(titleCounts) do titleCounts[name] = nil end
    for _, tab in pairs(state.tabs) do titleCounts[tab.name] = (titleCounts[tab.name] or 0) + 1 end
    local main = state.tabs[1]
    if main then filterFallback = "Removing a filter returns it to " .. main.name .. "." end
    cardsRev = nil
    local item = selectedItem()
    if selectedKind ~= "global" and not item then
      local group = state.windows[1]
      item = group and (state.tabs[group.selected] or state.tabs[group.tabs[1]])
      if item then choose("tab", item) end
    end
    if item and (not serial or nameDraft == "") then
      serial, nameDraft = item.serial, item.name
    end
  end
  return state.windows ~= nil
end

local function measureCards(w)
  if cardsRev == revision and cardsWidth == w and cardsScale == scale then return cardHeight end
  cardsRev, cardsWidth, cardsScale = revision, w, scale
  local cols = math.max(1, math.min(#state.windows, math.floor((w + 8 * scale) / (176 * scale)), 3))
  local cw = (w - (cols - 1) * 8 * scale) / cols
  local rowTop, rowHeight = 0, 0
  for i, group in ipairs(state.windows) do
    local column = (i - 1) % cols
    if column == 0 then rowTop, rowHeight = rowTop + rowHeight, 0 end
    local card = cards[i] or {}
    cards[i] = card
    card.x, card.y, card.w = column * (cw + 8 * scale), rowTop, cw
    local x, y = 6 * scale, 36 * scale
    for _, tabSlot in ipairs(group.tabs) do
      local tab = state.tabs[tabSlot]
      local tw = math.min(cw - 12 * scale, ui.CalcTextSize(tab.name) + 14 * scale)
      if x + tw > cw - 5 * scale and x > 6 * scale then x, y = 6 * scale, y + 31 * scale end
      local pos = tabPositions[tabSlot] or {}
      tabPositions[tabSlot] = pos
      pos.x, pos.y, pos.w = x, y, tw
      x = x + tw + 4 * scale
    end
    card.h = y + 34 * scale
    rowHeight = math.max(rowHeight, card.h + 8 * scale)
  end
  cardHeight = math.max(0, rowTop + rowHeight - 8 * scale)
  return cardHeight
end

local function drawCards(w)
  local x, y = ui.GetCursorScreenPos()
  local active = selectedItem()
  local windowSlot = active and (selectedKind == "window" and active.slot or active.window)
  for i, window in ipairs(state.windows) do
    local card = cards[i]
    local cx, cy = x + card.x, y + card.y
    local selectedWindow = windowSlot == window.slot
    rect(cx, cy, card.w, card.h, selectedWindow and activeCard or inset, 5)
    outline(cx, cy, card.w, card.h, selectedWindow and activeBorder or border, 5)
    ui.PushID(window.slot)
    if namedButton("##window", window.name, cx + 6 * scale, cy + 5 * scale, card.w - 43 * scale, 26 * scale,
        selectedWindow and selectedKind == "window", true) then choose("window", window) end
    if quietButton("+##tab", cx + card.w - 32 * scale, cy + 5 * scale, 25 * scale, 26 * scale, false, muted) then
      run("new-tab", window)
    end
    if ui.IsItemHovered() then ui.SetTooltip("Add tab") end
    for _, tabSlot in ipairs(window.tabs) do
      local tab, pos = state.tabs[tabSlot], tabPositions[tabSlot]
      ui.PushID(tabSlot)
      if namedButton("##tab", tab.name, cx + pos.x, cy + pos.y, pos.w, 27 * scale,
          selectedKind == "tab" and serial == tab.serial and slot == tabSlot) then choose("tab", tab) end
      ui.PopID()
    end
    ui.PopID()
  end
  at(x, y + cardHeight)
  ui.Dummy(w, scale)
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
        run("filter", tab, row.id, not here)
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
  return y + height + s
end

local function appearancePage(tab, x, y, w)
  local s = scale
  rect(x, y, w, 146 * s, panel, 4)
  outline(x, y, w, 146 * s, border, 4)
  local width = (w - 36 * s) / 2
  label(x + 12 * s, y + 12 * s, "Font face")
  label(x + width + 24 * s, y + 12 * s, "Text size (px)")
  local face = entriesCombo("##font face", tab.face ~= "" and tab.face or "Default", state.faces, nil,
    x + 12 * s, y + 32 * s, width)
  if face then run("face", tab, face == "Default" and "" or face) end
  local font = entriesCombo("##font size", entryById(state.fontSizes, tab.font), state.fontSizes, "size",
    x + width + 24 * s, y + 32 * s, width)
  if font then run("font", tab, font.id) end
  local scroll = check("Show scrollbar", tab.scrollbar, x + 12 * s, y + 70 * s)
  if scroll ~= nil then run("scrollbar", tab, scroll) end
  local highlight = check("Highlight new messages", tab.highlight, x + 12 * s, y + 105 * s)
  if highlight ~= nil then run("highlight", tab, highlight) end
  local rgbValue = colorEdit("##unread highlight color", tab.color or 0xff0000, x + 193 * s, y + 103 * s, not tab.highlight)
  if rgbValue then run("color", tab, rgbValue) end
  if button("Default color", x + 228 * s, y + 103 * s, 92 * s, 27 * s, false, not tab.highlight) then run("color", tab) end
  return previewBox(tab, x, y + 158 * s, w, false)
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

local function windowPage(window, x, y, w)
  local s = scale
  rect(x, y, w, 137 * s, panel, 4)
  outline(x, y, w, 137 * s, border, 4)
  rename(window, "rename-window", "Window name", x + 12 * s, y + 12 * s, w - 24 * s)
  label(x + 12 * s, y + 72 * s, "Tab label size (px)")
  local size = combo("##tab label size", indexOf(tabSizes, sizeLabels[window.size]), tabSizes, nil,
    x + 12 * s, y + 91 * s, w * 0.45)
  if size then run("size", window, tonumber(tabSizes[size])) end
  local key = window.lockKey
  if key then
    local globalLock = ui.GetSetting("hud.locked") == "1"
    local locked = globalLock or ui.GetSetting(key) == "1"
    local newLock = check("Lock window position", locked, x + w / 2 + 12 * s, y + 91 * s, globalLock)
    if newLock ~= nil then ui.SetSetting(key, newLock and "1" or "0") end
  end
  y = y + 149 * s
  local height = (40 + #window.tabs * 23) * s
  rect(x, y, w, height, panel, 4)
  outline(x, y, w, height, border, 4)
  label(x + 12 * s, y + 11 * s, "Tabs in display order")
  for i, id in ipairs(window.tabs) do
    label(x + 13 * s, y + (32 + (i - 1) * 23) * s, sizeLabels[i], muted)
    label(x + 34 * s, y + (32 + (i - 1) * 23) * s, state.tabs[id].name)
  end
  y = y + height + 12 * s
  moveControls(window.slot, "combine-window", window, "Combine into window…", "Combine windows", x, y, w)
  y = y + 39 * s
  if button("Close window", x, y, 102 * s, 27 * s, false, window.main) then confirmation = "close-window" end
  return confirm("close-window", window, "Close this window and its tabs? Filters will go to the default chat tab.", x, y + 36 * s, w)
end

local function hitModeRow(details, x, y, w)
  local s = scale
  local selectWidth = math.min(w * 0.47, 126 * s)
  clippedLabel(x, y + 6 * s, w - selectWidth - 7 * s, 26 * s, details.name)
  ui.PushID(details.id)
  local mode = combo("##detail hit mode", details.mode + 1, details.modes, nil, x + w - selectWidth, y, selectWidth)
  ui.PopID()
  if mode and mode - 1 ~= details.mode then
    API.chat.SetHitMode(details.id, mode - 1)
    revision, hitModeRevision = nil, nil
    status = "Chat hit reports updated."
    ui.Invalidate()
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

local function globalPage(x, y, w)
  local s = scale
  rect(x, y, w, 104 * s, panel, 4)
  outline(x, y, w, 104 * s, border, 4)
  local group = OptionContributions.Collect()["setting:use_tell_windows"]
  local tells = check("Use Tell Windows", state.tells, x + 12 * s, y + 12 * s, group and group.disabled)
  if tells ~= nil then run("tells", nil, tells) end
  local width, right = (w - 36 * s) / 2, x + w / 2 + 6 * s
  label(x + 12 * s, y + 47 * s, "Melee hit reports")
  label(right, y + 47 * s, "Spell hit reports")
  local melee = combo("##melee reports", (state.melee or 0) + 1, hitModes, nil, x + 12 * s, y + 65 * s, width)
  if melee then run("melee", nil, melee - 1) end
  local spell = combo("##spell reports", (state.spells or 0) + 1, hitModes, nil, right, y + 65 * s, width)
  if spell then run("spells", nil, spell - 1) end
  y = y + 116 * s
  if group then
    at(x + 12 * s, y)
    ui.PushTextWrapPos()
    OptionContributions.DrawGroup(group)
    ui.PopTextWrapPos()
    local _, nextY = ui.GetCursorScreenPos()
    y = nextY + 6 * s
  end
  local height = (125 + 34 * #state.textFilters) * s
  rect(x, y, w, height, panel, 4)
  outline(x, y, w, height, border, 4)
  label(x + 12 * s, y + 12 * s, "Text filters")
  local enabled = check("Hide messages matching a text filter", state.textEnabled, x + 12 * s, y + 36 * s, not state.textAvailable)
  if enabled ~= nil then run("text-enabled", nil, enabled) end
  at(x + 12 * s, y + 75 * s)
  ui.SetNextItemWidth(w - 112 * s)
  ui.BeginDisabled(not state.textAvailable)
  local submitted
  textDraft, submitted = ui.InputTextWithHint("##text filter", "Text a line starts with, or *text anywhere", textDraft,
    256, ui.InputTextFlags.EnterReturnsTrue)
  ui.EndDisabled()
  local canAdd = state.textAvailable and textDraft ~= ""
  local add = button("Add filter", x + w - 93 * s, y + 75 * s, 81 * s, 27 * s, false, not canAdd)
  if canAdd and (add or submitted) then
    if run("text-add", nil, textDraft) then textDraft = "" end
  end
  for i, phrase in ipairs(state.textFilters) do
    local ry = y + (111 + (i - 1) * 34) * s
    if ry + 34 * s >= bodyTop and ry < viewBottom then
      clippedLabel(x + 12 * s, ry + 7 * s, w - 112 * s, 26 * s, phrase)
      ui.PushID(i)
      if button("Remove", x + w - 87 * s, ry, 75 * s, 27 * s) then run("text-remove", nil, phrase) end
      ui.PopID()
    end
  end
  return individualHitModes(x, y + height + 10 * s, w)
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
  ui.PushFont(3, selectedKind == "window" and 20 or 22)
  clippedLabel(x, y, w - (selectedKind == "window" and 108 * s or 0), 30 * s, item.name)
  ui.PopFont()
  if selectedKind == "window" then
    if button("+ Add tab", x + w - 89 * s, y, 89 * s, 27 * s) then run("new-tab", item) end
    return windowPage(item, x, y + 38 * s, w)
  end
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

local function drawManager(x, y, w, h, displayW, displayH)
  local s = scale
  rect(x, y, w, h, shell, 7)
  outline(x, y, w, h, edge, 7)
  rect(x + s, y + s, w - 2 * s, 46 * s, title, 6)
  at(x + 1, y + 1)
  ui.InvisibleButton("##move manager", w - 43 * s, 45 * s)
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
  ui.PushFont(3, 16)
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

  local cardMargin, listWidth = 13 * s, w - 26 * s
  local cardWidth = listWidth - (cardHeight and cardHeight > 146 * s and 13 * s or 0)
  local fullCards = measureCards(cardWidth)
  local cardsBody = math.min(fullCards + s, 146 * s)
  local cardsTop = y + 93 * s
  local details = cardsTop + cardsBody + 11 * s
  rect(x + s, y + 48 * s, w - 2 * s, details - y - 48 * s, side)
  rect(x + s, details, w - 2 * s, s, border)
  label(x + 18 * s, y + 65 * s, "Chat windows")
  if quietButton("+ Window", x + 96 * s, y + 58 * s, 71 * s, 26 * s, false, accent) then run("new-window") end
  if quietButton("Chat-wide settings", x + w - 140 * s, y + 58 * s, 125 * s, 26 * s, selectedKind == "global") then
    choose("global")
  end
  at(x + cardMargin, cardsTop)
  if ui.BeginChild("##chat window cards", listWidth, cardsBody, false, ui.WindowFlags.NoBackground) then
    drawCards(cardWidth)
  end
  ui.EndChild()

  local footer = y + h - 48 * s
  at(x + s, details + s)
  viewBottom, bodyTop = footer, details + s
  if ui.BeginChild("##chat manager details", w - 2 * s, math.max(s, footer - details - s), false, ui.WindowFlags.NoBackground) then
    local dx, dy = ui.GetCursorScreenPos()
    local dw = ui.GetContentRegionAvail() - 36 * s
    local bottom = drawDetail(dx + 18 * s, dy + 14 * s, dw)
    at(dx, bottom + 11 * s)
    ui.Dummy(1, 1)
  end
  ui.EndChild()
  rect(x + s, footer, w - 2 * s, 47 * s, side, 6)
  rect(x + s, footer, w - 2 * s, s, border)
  clippedLabel(x + 15 * s, footer + 17 * s, w - 95 * s, 24 * s, status, muted)
  if button("Done", x + w - 66 * s, footer + 9 * s, 53 * s, 29 * s) then API.windows.Show(WINDOW, false) end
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
    if opened then opened, revision, filterRev, previewRev = false, nil, nil, nil end
    return
  end
  if not opened then
    opened, status, confirmation, query = true, "Changes apply immediately.", nil, ""
    expandedHitModes, hitModeView, hitModeRevision = false, nil, nil
    page = "Formatting"
    local testPage = ui.GetSetting("test.page.ChatWindowManagerWindow")
    if testPage == "Chat bubbles" and bubbles then choose("bubbles")
    elseif testPage == "Chat-wide settings" then choose("global")
    else
      selectedKind, slot, serial = "tab", 0, nil
      local i = indexOf(pages, testPage)
      if pages[i] == testPage then page = testPage end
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
  local width, height = editingBubbles and 1024 or 736, editingBubbles and 506 or 724
  local w, h = math.min(width * scale, io.width - 16 * scale), math.min(height * scale, io.height - 16 * scale)
  local x = math.floor(math.max(0, math.min(positionX or (io.width - w) / 2, io.width - w)))
  local y = math.floor(math.max(0, math.min(positionY or (io.height - h) / 2, io.height - h)))
  ui.SetNextWindowPos(x, y, ui.Cond.Always)
  ui.SetNextWindowSize(w, h, ui.Cond.Always)
  style()
  if ui.Begin(ID, nil, ui.WindowFlags.NoSavedSettings | ui.WindowFlags.NoTitleBar | ui.WindowFlags.NoResize |
      ui.WindowFlags.NoMove | ui.WindowFlags.NoBackground | ui.WindowFlags.NoScrollbar | ui.WindowFlags.NoScrollWithMouse) then
    ui.PushFont(3, 13)
    drawManager(x, y, w, h, io.width, io.height)
    ui.PopFont()
  end
  ui.End()
  ui.PopStyleColor(14)
  ui.PopStyleVar(4)
end)
