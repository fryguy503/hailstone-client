-- Both views use the same live routes, search and move action as the cards. Only batch selection is local.
local views = {}
local function color(n) return { (n >> 16 & 255) / 255, (n >> 8 & 255) / 255, (n & 255) / 255, 1 } end
local text, muted, blue = color(0xe8f0f8), color(0xa8bdd1), color(0x8bd6ff)
local pane, stripe, bar = color(0x182331), color(0x1b2735), color(0x1e2c3c)
local chosen, hot, line, edge = color(0x19354a), color(0x294a66), color(0x304052), color(0x567391)
local selected, bg, header, border = color(0x234663), color(0x111b28), color(0x273749), color(0x384b60)
local labelHeight
local counts = {}
local function number(n)
  if not counts[n] then counts[n] = tostring(n) end
  return counts[n]
end

local function fill(x, y, w, h, c, r)
  ui.DrawRectFilled(x, y, x + w, y + h, c[1], c[2], c[3], 1, r or 0)
end

local function label(x, y, w, value, ink, center)
  if w <= 0 then return end
  if center then x = x + math.max(0, (w - ui.CalcTextSize(value)) / 2) end
  ui.PushClipRect(x, y, x + w, y + labelHeight, true)
  ui.DrawText(x, y, ink[1], ink[2], ink[3], 1, value)
  ui.PopClipRect()
end

local function hit(id, x, y, w, h)
  ui.SetCursorScreenPos(x, y)
  local pressed = ui.InvisibleButton(id, w, h, ui.ButtonFlags.EnableNav)
  return pressed, ui.IsItemHovered() or ui.IsItemFocused()
end

local function button(id, x, y, w, h, active, disabled)
  ui.SetCursorScreenPos(x, y)
  if active then ui.PushStyleColor(ui.Col.Button, 0.14, 0.34, 0.51, 1) end
  if disabled then ui.BeginDisabled() end
  local pressed = ui.Button(id, w, h)
  if disabled then ui.EndDisabled() end
  if active then ui.PopStyleColor() end
  return pressed
end

local function radio(x, y, s, on, hovered)
  local ink = (on or hovered) and blue or edge
  ui.DrawCircleFilled(x, y, 8 * s, table.unpack(on and chosen or bg))
  ui.DrawCircle(x, y, 8 * s, ink[1], ink[2], ink[3], 1, (on and 2 or 1) * s)
  if on then ui.DrawCircleFilled(x, y, 3 * s, table.unpack(blue)) end
end

local function empty(ctx, x, y, w, s)
  label(x, y + 14 * s, w, "No matching filters", muted, true)
  if button("Clear search", x + w / 2 - 60 * s, y + 38 * s, 120 * s, 27 * s) then ctx.resetSearch() end
end

-- Keep stable IDs across a native snapshot refill. A joined channel slot may have acquired a different name.
local names, windows, groups, picked = {}, {}, {}, {}
local target, targetSerial, preset, review, revision, version
local gridTop, batchTop, dirty = true, true, true
local gridRows, batchRows, selectedRows, moves, sources = {}, {}, {}, {}, {}
local gridTitle, allLabel, pickedLabel, sameLabel, moveLabel, afterLabel, pickedCount
local gridY, batchY = {}, {}
local selectAll, partial = false, false
local shown, sourceLabels, sourceNames, seen = {}, {}, {}, {}

local function clear(t) for k in pairs(t) do t[k] = nil end end

function views.Reset()
  clear(picked)
  clear(selectedRows)
  clear(moves)
  clear(gridRows)
  clear(batchRows)
  clear(names)
  clear(windows)
  clear(groups)
  clear(sources)
  clear(shown)
  clear(seen)
  clear(sourceLabels)
  clear(sourceNames)
  target, targetSerial, preset, review, revision, version = nil, nil, nil, nil, nil, nil
  gridTop, batchTop, dirty = true, true, true
end

-- Cache row positions for clipped lists. Category headers are shorter than their filter rows.
local function groupRows(list, rows, offsets, height)
  local n, last, headerRow, y = 0, nil, nil, 0
  for _, row in ipairs(list) do
    if last ~= row.category then
      last = row.category
      n = n + 1
      headerRow = { heading=true, id=last, name=groups[last], count=0 }
      rows[n], offsets[n] = headerRow, y
      y = y + 32
    end
    headerRow.count = headerRow.count + 1
    n = n + 1
    rows[n], offsets[n] = row, y
    y = y + height
  end
  offsets[n + 1] = y
  for i = #rows, n + 1, -1 do rows[i] = nil end
end

local function heading(ctx, row, x, y, w, s, showCount)
  fill(x, y, w, 32 * s, bar)
  ctx.icon(row.id, x + 13 * s, y + 9 * s, muted)
  label(x + 35 * s, y + 9 * s, w - 73 * s, row.name, text)
  if showCount then label(x + w - 35 * s, y + 9 * s, 30 * s, number(row.count), muted, true) end
end

local function refresh(ctx)
  if revision == ctx.revision and version == ctx.version then return end
  if version ~= ctx.version and revision == ctx.revision then gridTop, batchTop, review = true, true, nil end
  revision, version, dirty = ctx.revision, ctx.version, true
  clear(windows)
  for _, frame in ipairs(ctx.state.windows) do windows[frame.slot] = frame.name end
  clear(names)
  for _, tab in ipairs(ctx.tabs) do
    names[tab.slot] = (windows[tab.window] or "") .. " / " .. tab.name
  end
  if target and (not names[target] or ctx.state.tabs[target].serial ~= targetSerial) then
    target, targetSerial = nil, nil
  end
  clear(groups)
  for _, category in ipairs(ctx.categories) do groups[category.id] = category.name end
  groupRows(ctx.list, gridRows, gridY, 37)
  gridTitle = "Filter · " .. #ctx.list
end

local function rail(ctx, x, y, w, h, s)
  fill(x, y, w, h, pane)
  fill(x + w - s, y, s, h, border)
  label(x + 16 * s, y + 15 * s, w - 22 * s, "Filter categories", muted)
  ui.SetCursorScreenPos(x + 8 * s, y + 40 * s)
  if ui.BeginChild("##routing categories", w - 16 * s, h - 40 * s, false, ui.WindowFlags.NoBackground) then
    local left, top = ui.GetCursorScreenPos()
    local width = ui.GetContentRegionAvail()
    local active = ctx.query ~= "" and -1 or ctx.category
    for i, group in ipairs(ctx.categories) do
      local ty = top + (i - 1) * 33 * s
      ui.PushID(group.id)
      local pressed, hover = hit("##group", left, ty, width, 33 * s)
      if pressed then ctx.setCategory(group.id) end
      local on = group.id == active
      local sub = group.id > 4 and group.id < 12
      local offset = (sub and 22 or 31) * s
      if hover or on then fill(left, ty, width, 33 * s, hover and hot or selected, 4 * s) end
      if not sub then ctx.icon(group.id, left + 10 * s, ty + 10 * s, on and blue or muted) end
      label(left + offset, ty + 9 * s, width - offset - 29 * s, group.name, on and blue or text)
      label(left + width - 30 * s, ty + 9 * s, 27 * s, number(group.count), muted, true)
      if hover then ui.SetTooltip(group.name) end
      ui.PopID()
    end
  end
  ui.EndChild()
end

local function gridHeader(ctx, x, y, w, first, start, col, s)
  fill(x, y, w, 56 * s, header)
  fill(x + first, y, w - first, 26 * s, bar)
  fill(x, y, w, s, border)
  fill(x, y + 55 * s, w, s, line)
  label(x + 11 * s, y + 21 * s, first - 18 * s, gridTitle, text)
  ui.PushClipRect(x + first, y, x + w, y + 56 * s, true)
  for i, tab in ipairs(ctx.tabs) do
    local tx = start + (i - 1) * col
    if i == 1 or ctx.tabs[i - 1].window ~= tab.window then
      local last = i
      while ctx.tabs[last + 1] and ctx.tabs[last + 1].window == tab.window do last = last + 1 end
      local left, right = math.max(x + first, tx), math.min(x + w, tx + (last - i + 1) * col)
      fill(tx, y, s, 56 * s, border)
      label(left + 4 * s, y + 5 * s, right - left - 8 * s, windows[tab.window] or "", muted, true)
    end
    label(tx + 4 * s, y + 34 * s, col - 8 * s, tab.name, text, true)
    if tx + col > x + first and tx < x + w and ui.IsWindowHovered() and ui.IsMouseHoveringRect(math.max(x + first, tx), y,
        math.min(x + w, tx + col), y + 56 * s) then ui.SetTooltip(names[tab.slot]) end
  end
  ui.PopClipRect()
end

local function grid(ctx, x, y, w, h, s)
  local wide = w >= 860 * s
  if wide then
    rail(ctx, x, y, 215 * s, h, s)
    x, w = x + 215 * s, w - 215 * s
  end
  fill(x, y, w, h, bg)
  local searchW = wide and 340 * s or math.min(w - 24 * s, math.max(335 * s, math.min(w - 200 * s, 485 * s)))
  ctx.search(x + 12 * s, y + 12 * s, searchW, s, wide)
  if w - searchW >= 195 * s then
    local note = "Choose one tab per filter."
    local tw = ui.CalcTextSize(note)
    label(x + w - tw - 13 * s, y + 21 * s, tw + s, note, muted)
  end
  local headerY = y + (not wide and searchW < 335 * s and 97 or 56) * s
  if #gridRows == 0 then empty(ctx, x, headerY, w, s); return end
  local first, rowH = math.min(242 * s, 0.34 * w), 37 * s
  local col = math.max(80 * s, (w - first - 16 * s) / math.max(1, #ctx.tabs))
  local top = headerY + 56 * s
  local height = math.max(s, y + h - top)
  local start = x + first
  ui.SetCursorScreenPos(x, top)
  if ui.BeginChild("##routing grid", w, height, false, ui.WindowFlags.HorizontalScrollbar | ui.WindowFlags.NoBackground) then
    if gridTop then ui.SetScrollY(0); gridTop = false end
    local ox, oy = ui.GetCursorScreenPos()
    start = ox + first
    local a = math.max(1, math.floor((top - oy) / rowH) + 1)
    local b = math.min(#gridRows, math.ceil((top + height - oy) / (32 * s)))
    local c = math.max(1, math.floor((x - ox) / col) + 1)
    local d = math.min(#ctx.tabs, math.ceil((x + w - start) / col))
    for i = a, b do
      local row, ry = gridRows[i], oy + gridY[i] * s
      if ry >= top + height then break end
      if row.heading then
        heading(ctx, row, x, ry, w, s)
      else
        fill(x, ry, w, rowH, pane)
        ui.DrawCircleFilled(x + 15 * s, ry + rowH / 2, 3.5 * s, table.unpack(row.ink))
        label(x + 25 * s, ry + 11 * s, first - 30 * s, row.name, text)
        if ui.IsWindowHovered() and ui.IsMouseHoveringRect(x, ry, x + first, ry + rowH) then
          ui.SetTooltip(row.name .. " → " .. (names[row.tab] or ctx.state.tabs[row.tab].name))
        end
        ui.PushID(row.id)
        ui.PushClipRect(x + first, top, x + w, top + height, true)
        for j = c, d do
          local tab, tx = ctx.tabs[j], start + (j - 1) * col
          local left, right = math.max(x + first, tx), math.min(x + w, tx + col)
          if right > left then
            local on = row.tab == tab.slot
            ui.PushID(tab.slot)
            local pressed, hover = hit("##route", left, ry, right - left, rowH)
            if hover or on then fill(tx, ry, col, rowH, hover and hot or chosen) end
            if j == 1 or ctx.tabs[j - 1].window ~= tab.window then fill(tx, ry, s, rowH, border) end
            radio(tx + col / 2, ry + rowH / 2, s, on, hover)
            if hover then ui.SetTooltip(row.name .. " → " .. names[tab.slot]) end
            if pressed and not on then ctx.move({row}, tab.slot) end
            ui.PopID()
          end
        end
        ui.PopClipRect()
        ui.PopID()
        fill(x, ry + rowH - s, w, s, line)
      end
    end
    ui.SetCursorScreenPos(ox, oy)
    ui.Dummy(first + col * #ctx.tabs, gridY[#gridRows + 1] * s)
  end
  ui.EndChild()
  gridHeader(ctx, x, headerY, w, first, start, col, s)
end

-- A quick pick only checks available rows. The player chooses the destination and confirms the move.
-- These are channel IDs from game/chat_windows.cpp, independent of the language of the labels.
local quick = {
  { "Raid chat", { 2, 3, 4, 54, 61, 89 } },
  { "Pet activity", { 43, 44, 45, 51, 52 } },
  { "Healing", { 75, 76, 101, 102, 103 } },
  { "My combat", { 9, 23, 24, 25, 30, 31, 32, 28, 57, 77, 98 } },
  { "Channels", { 5, 6, 7 }, true },
}
local function changed(reset)
  dirty = true
  if reset then batchTop = true end
  ui.Invalidate()
end

local function choose(ctx, index)
  clear(picked)
  preset, review = index, nil
  if index then
    local entry = quick[index]
    for _, row in ipairs(ctx.all) do
      if entry[3] and row.category == 1 then picked[row.id] = row.name end
      for _, id in ipairs(entry[2]) do
        if id == row.id then picked[id] = row.name; break end
      end
    end
    ctx.resetSearch()
  end
  changed(true)
end

local function filters(n) return number(n) .. (n == 1 and " filter" or " filters") end

local function summarize(ctx)
  if not dirty then return end
  dirty = false
  local selectedHere = 0
  clear(selectedRows)
  clear(moves)
  clear(shown)
  clear(seen)
  clear(sources)
  clear(sourceLabels)
  clear(sourceNames)
  local before = 0
  for _, row in ipairs(ctx.all) do
    seen[row.id] = row.name
    if row.tab == target then before = before + 1 end
    if picked[row.id] == row.name then
      selectedRows[#selectedRows + 1] = row
      if row.tab ~= target then
        moves[#moves + 1] = row
        sources[row.tab] = (sources[row.tab] or 0) + 1
      end
    end
  end
  for id, name in pairs(picked) do
    if seen[id] ~= name then picked[id], preset = nil, nil end
  end
  if #selectedRows == 0 or (review and review ~= -1 and not sources[review]) then review = nil end
  for _, row in ipairs(review and selectedRows or ctx.list) do
    if not review or review == -1 or review == row.tab then
      shown[#shown + 1] = row
      if picked[row.id] then selectedHere = selectedHere + 1 end
    end
  end
  groupRows(shown, batchRows, batchY, 36)
  selectAll = selectedHere > 0 and selectedHere == #shown
  partial = selectedHere > 0 and not selectAll
  allLabel = "Select all " .. #shown
  pickedCount = #selectedRows .. " selected"
  pickedLabel = review and "Show all" or pickedCount
  for slot, n in pairs(sources) do
    sourceLabels[slot] = filters(n) .. "  >"
    sourceNames[slot] = "From " .. ctx.state.tabs[slot].name
  end
  sameLabel = #selectedRows > #moves and (#selectedRows - #moves) .. " already in " .. ctx.state.tabs[target].name .. " · unchanged" or nil
  moveLabel = target and #moves > 0 and ("Move " .. filters(#moves) .. " to " .. ctx.state.tabs[target].name) or "Move filters"
  afterLabel = before .. "  →  " .. (before + #moves)
end

local function checklist(ctx, x, y, w, h, s)
  fill(x, y, w, h, pane)
  ctx.search(x + 12 * s, y + 12 * s, w - 24 * s, s)
  local ty = y + (w < 359 * s and 97 or 56) * s
  fill(x, ty, w, 36 * s, bar)
  fill(x, ty, w, s, line)
  fill(x, ty + 35 * s, w, s, border)
  if review then
    label(x + 10 * s, ty + 10 * s, w - 168 * s, review == -1 and "Selected filters" or ctx.state.tabs[review].name, blue)
  else
    ui.SetCursorScreenPos(x + 8 * s, ty + 6 * s)
    local checked, pressed = ui.Checkbox(allLabel, selectAll)
    if partial then fill(x + 13 * s, ty + 16 * s, 12 * s, 3 * s, blue) end
    if pressed then
      for _, row in ipairs(shown) do picked[row.id] = checked and row.name or nil end
      preset = nil
      changed(false)
    end
  end
  if button(pickedLabel, x + w - 158 * s, ty + 5 * s, 92 * s, 26 * s, review, #selectedRows == 0) then
    if review then review = nil else review = -1 end
    changed(true)
  end
  if button("Clear", x + w - 61 * s, ty + 5 * s, 55 * s, 26 * s, false, #selectedRows == 0) then choose(ctx) end
  local top, rowH = ty + 36 * s, 36 * s
  local height = math.max(s, y + h - top)
  if #batchRows == 0 then empty(ctx, x, top, w, s); return end
  ui.SetCursorScreenPos(x, top)
  if ui.BeginChild("##batch list", w, height, false, ui.WindowFlags.NoBackground) then
    if batchTop then ui.SetScrollY(0); batchTop = false end
    local left, oy = ui.GetCursorScreenPos()
    local width = ui.GetContentRegionAvail()
    local ownerW = math.min(width * 0.32, 128 * s)
    local a = math.max(1, math.floor((top - oy) / rowH) + 1)
    local b = math.min(#batchRows, math.ceil((top + height - oy) / (32 * s)))
    for i = a, b do
      local row, ry = batchRows[i], oy + batchY[i] * s
      if ry >= top + height then break end
      if row.heading then
        heading(ctx, row, left, ry, width, s, true)
      else
        ui.PushID(row.id)
        local on = picked[row.id] ~= nil
        local pressed, hovered = hit("##pick", left, ry, width, rowH)
        if pressed then
          if on then picked[row.id] = nil else picked[row.id] = row.name end
          preset = nil
          changed(false)
        end
        if hovered or on then fill(left, ry, width, rowH, hovered and hot or chosen) end
        fill(left, ry + rowH - s, width, s, line)
        local cx, cy = left + 12 * s, ry + 10 * s
        fill(cx, cy, 16 * s, 16 * s, on and blue or edge, 3 * s)
        if on then
          ui.DrawLine(cx + 3 * s, cy + 8 * s, cx + 7 * s, cy + 12 * s, 0.09, 0.14, 0.20, 1, 2 * s)
          ui.DrawLine(cx + 7 * s, cy + 12 * s, cx + 13 * s, cy + 4 * s, 0.09, 0.14, 0.20, 1, 2 * s)
        else
          fill(cx + s, cy + s, 14 * s, 14 * s, pane, 2 * s)
        end
        ui.DrawCircleFilled(left + 39 * s, ry + rowH / 2, 3.5 * s, table.unpack(row.ink))
        label(left + 49 * s, ry + 11 * s, width - ownerW - 54 * s, row.name, text)
        local owner = row.owner or ctx.state.tabs[row.tab].name
        local ow = math.min(ui.CalcTextSize(owner), ownerW - 12 * s)
        label(left + width - ow - 10 * s, ry + 11 * s, ow + s, owner, muted)
        if hovered then ui.SetTooltip(row.name .. " → " .. (names[row.tab] or ctx.state.tabs[row.tab].name)) end
        ui.PopID()
      end
    end
    ui.SetCursorScreenPos(left, oy + batchY[#batchRows + 1] * s)
    ui.Dummy(1, 1)
  end
  ui.EndChild()
end

local function destination(tab)
  target, targetSerial = tab.slot, tab.serial
  changed(false)
end

local function destinations(ctx, x, y, w, h, s)
  ui.PushFont(3, 15)
  label(x, y, w, "Move to tab", text)
  ui.PopFont()
  label(x + w - ui.CalcTextSize(pickedCount), y + 2 * s, w, pickedCount, muted)
  y = y + 29 * s
  local columns = w < 285 * s and 1 or 2
  local rows = math.ceil(#ctx.tabs / columns)
  if rows > 3 or rows * 54 * s > h - 165 * s then
    ui.SetCursorScreenPos(x, y)
    ui.SetNextItemWidth(w)
    if ui.BeginCombo("##batch destination", names[target] or "Choose a tab…") then
      for _, tab in ipairs(ctx.tabs) do
        ui.PushID(tab.slot)
        if ui.Selectable(names[tab.slot], tab.slot == target) then destination(tab) end
        ui.PopID()
      end
      ui.EndCombo()
    end
    return y + 38 * s
  end
  local step = (w + 7 * s) / columns
  for i, tab in ipairs(ctx.tabs) do
    local tx, ty = x + (i - 1) % columns * step, y + math.floor((i - 1) / columns) * 54 * s
    local width, on = step - 7 * s, target == tab.slot
    ui.PushID(tab.slot)
    local pressed, hover = hit("##destination", tx, ty, width, 47 * s)
    if pressed then destination(tab) end
    fill(tx, ty, width, 47 * s, on and edge or border, 5 * s)
    fill(tx + s, ty + s, width - 2 * s, 45 * s, hover and hot or on and selected or stripe, 4 * s)
    local card = ctx.cards[tab.slot]
    ctx.icon(card.kind, tx + 11 * s, ty + 16 * s, card.tone)
    if on then
      local cx, cy = tx + width - 23 * s, ty + 22 * s
      ui.DrawLine(cx, cy, cx + 4 * s, cy + 4 * s, 0.6, 0.85, 1, 1, 1.5 * s)
      ui.DrawLine(cx + 4 * s, cy + 4 * s, cx + 11 * s, cy - 3 * s, 0.6, 0.85, 1, 1, 1.5 * s)
    end
    label(tx + 35 * s, ty + 7 * s, width - (on and 61 or 40) * s, tab.name, on and blue or text)
    label(tx + 35 * s, ty + 25 * s, width - 40 * s, windows[tab.window] or "", muted)
    if hover then ui.SetTooltip(names[tab.slot]) end
    ui.PopID()
  end
  return y + (rows * 54 + 8) * s
end

local function summary(ctx, x, y, w, h, s)
  local top = destinations(ctx, x, y, w, h, s)
  summarize(ctx)
  fill(x, top, w, s, line)
  label(x, top + 12 * s, w, "Review changes", text)
  local actionY = y + h - 39 * s
  local reviewY = top + 36 * s
  ui.SetCursorScreenPos(x, reviewY)
  if ui.BeginChild("##batch review", w, math.max(s, actionY - reviewY - 6 * s), false, ui.WindowFlags.NoBackground) then
    local left, ry = ui.GetCursorScreenPos()
    local width = ui.GetContentRegionAvail()
    if #selectedRows == 0 or #moves == 0 then
      label(left, ry, width, #selectedRows == 0 and "Select filters or choose a quick pick." or "All selected filters already go here.", muted)
    else
      for _, tab in ipairs(ctx.tabs) do
        if sources[tab.slot] then
          ctx.icon(ctx.cards[tab.slot].kind, left, ry + 6 * s, muted)
          label(left + 23 * s, ry + 6 * s, width - 115 * s, sourceNames[tab.slot], text)
          ui.PushID(tab.slot)
          if button(sourceLabels[tab.slot], left + width - 87 * s, ry, 87 * s, 26 * s, review == tab.slot) then
            if review == tab.slot then review = nil else review = tab.slot end
            changed(true)
          end
          if ui.IsItemHovered() then ui.SetTooltip(names[tab.slot]) end
          ui.PopID()
          ry = ry + 32 * s
        end
      end
      if sameLabel then
        label(left, ry + 4 * s, width, sameLabel, muted)
        ry = ry + 25 * s
      end
      if target then
        fill(left, ry, width, 38 * s, border, 5 * s)
        fill(left + s, ry + s, width - 2 * s, 36 * s, bar, 4 * s)
        ctx.icon(ctx.cards[target].kind, left + 12 * s, ry + 12 * s, ctx.cards[target].tone)
        label(left + 36 * s, ry + 12 * s, width - 128 * s, ctx.state.tabs[target].name, text)
        label(left + width - 88 * s, ry + 12 * s, 82 * s, afterLabel, blue, true)
        ry = ry + 39 * s
      end
      ui.SetCursorScreenPos(left, ry)
      ui.Dummy(1, 1)
    end
  end
  ui.EndChild()
  local enabled = target and #moves > 0
  if enabled then
    ui.PushStyleColor(ui.Col.Text, 0.03, 0.1, 0.16, 1)
    ui.PushStyleColor(ui.Col.Button, 0.5, 0.81, 1, 1)
    ui.PushStyleColor(ui.Col.ButtonHovered, 0.66, 0.87, 1, 1)
    ui.PushStyleColor(ui.Col.ButtonActive, 0.37, 0.73, 0.96, 1)
  end
  local move = button(moveLabel, x, actionY, w, 39 * s, false, not enabled)
  if enabled then ui.PopStyleColor(4) end
  if move and ctx.move(moves, target) then
    choose(ctx)
  end
end

local pickIcons = { "guild", "pet", "healing", 2, 1 }
local pickWidths = { 97, 106, 88, 109, 96 }
local function batch(ctx, x, y, w, h, s)
  fill(x, y, w, h, bg)
  fill(x, y, w, 53 * s, pane)
  fill(x, y + 52 * s, w, s, border)
  local wide = w >= 635 * s
  local left = wide and 87 * s or 8 * s
  if wide then label(x + 15 * s, y + 19 * s, left, "Quick picks", muted) end
  for i, entry in ipairs(quick) do
    local width = wide and pickWidths[i] * s or (w - 44 * s) / 5
    local tx, ty = x + left, y + 10 * s
    local click, hover = hit(entry[1], tx, ty, width, 32 * s)
    if click then choose(ctx, i) end
    fill(tx, ty, width, 32 * s, i == preset and edge or border, 5 * s)
    fill(tx + s, ty + s, width - 2 * s, 30 * s, hover and hot or i == preset and selected or stripe, 4 * s)
    local icon = width >= 88 * s
    if icon then ctx.icon(pickIcons[i], tx + 10 * s, ty + 9 * s, i == preset and blue or text) end
    local offset = icon and 29 * s or 0
    label(tx + offset, ty + 9 * s, width - offset - (icon and 5 * s or 0), entry[1], i == preset and blue or text, true)
    left = left + width + 7 * s
  end
  summarize(ctx)
  local listW = math.min(w - 221 * s, math.max(w * 0.54, 360 * s))
  checklist(ctx, x, y + 53 * s, listW, h - 53 * s, s)
  fill(x + listW, y + 53 * s, s, h - 53 * s, border)
  summary(ctx, x + listW + 18 * s, y + 70 * s, w - listW - 35 * s, h - 87 * s, s)
end

function views.Draw(mode, ctx, x, y, w, h, s)
  labelHeight = 21 * s
  refresh(ctx)
  if mode == "Routing grid" then grid(ctx, x, y, w, h, s)
  else batch(ctx, x, y, w, h, s) end
end

return views
