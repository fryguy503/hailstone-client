-- The picker's page is a preview. The native draft owns the two shared banks for each physical hotbar slot.
if modernHotbarManagerBindings then return modernHotbarManagerBindings end

local API = hs.UI
local Host = API.hotbars.Bindings
local Actions = dofile("lib/hotbar_manager_actions.lua")
local State = dofile("lib/hotbar_manager_state.lua")
local Layout = dofile("lib/hotbar_layout.lua")
local B = {}
local active, focusOnOpen, hudFrame = false, false, -2
local bar, slot, page, bank = 1, 1, 1, 1
local lastPointer, lastFocus = {}, {}
local cached = {}
for i = 1, 12 do cached[i] = Layout.slotRecord() end
local captureRecord, readout, owners, seen = {}, {}, {}, {}
local conflictKey, conflictMessage

local ink = { 0.93, 0.95, 0.98, 1 }
local muted = { 0.68, 0.73, 0.80, 1 }
local warning = { 1, 0.84, 0.54, 1 }
local surface = { 0.067, 0.082, 0.110, 1 }
local field = { 0.106, 0.137, 0.188, 1 }
local edge = { 0.235, 0.302, 0.392, 1 }
local accent = { 0.125, 0.224, 0.306, 1 }
local cyan = { 0.45, 0.68, 0.85, 1 }
local hover = { 0.16, 0.22, 0.29, 1 }

local function labelFor(index)
  local sourceBar, sourcePage, sourceSlot = Actions.source(bar, page, index)
  local info = API.hotbars.PageInfo(sourceBar or bar, sourcePage or page, sourceSlot or index, Layout.prepareSlot(cached[index]))
  if not info or info.kind == "empty" then return "Empty" end
  if not info.label or info.label == "" then return "Unnamed action" end
  return info.label
end

local function livePage(index)
  local paging = Layout.paging(index)
  return paging and paging.effectivePage or 1
end

function B.open(selection)
  if not Host or not Host("open") then return false end
  bar, slot, bank = selection, 1, 1
  page = livePage(bar)
  active, focusOnOpen, hudFrame = true, true, -2
  lastPointer, lastFocus = {}, {}
  Host("target", bar, slot, bank)
  return true
end

function B.close(keep)
  if active then Host("finish", keep) end
  active, focusOnOpen, hudFrame = false, false, -2
end

function B.apply()
  if not Host then return true end
  return Host("apply")
end

function B.revert()
  if Host then Host("revert") end
  active, focusOnOpen, hudFrame = false, false, -2
end

function B.dirty()
  return Host and Host("dirty") or false
end

function B.target()
  if active then return bar, slot, page, bank end
end

local function selectTile(index, button)
  if Host("target", index, button, bank) then
    if bar ~= index then page = livePage(index) end
    bar, slot = index, button
  end
end

-- A stationary pointer and an ImGui navigation focus can name different slots. Only a newly entered target
-- gets to change the selection. The HUD and the list present separate targets for the same physical slot.
-- Pointer input wins if both targets changed in one frame.
local function chooseTile(surface, index, button, pointer, clicked, frame)
  local last = pointer and lastPointer or lastFocus
  local changed = last.surface ~= surface or last.bar ~= index or last.slot ~= button or (last.frame or -2) < frame - 1
  last.surface, last.bar, last.slot, last.frame = surface, index, button, frame
  if clicked or (changed and (pointer or lastPointer.selected ~= frame)) then
    selectTile(index, button)
    if pointer then lastPointer.selected = frame end
  end
end

function B.hover(index, button, pointer, clicked)
  if not active then return end
  hudFrame = ui.GetFrameCount()
  chooseTile("hud", index, button, pointer, clicked, hudFrame)
end

-- The slot's key text. On the ordinary bars, use the alternate only if the primary is empty. A requested bank
-- shows just that assignment. Nil tells an untrusted pack to use the stock window's key text.
function B.key(index, button, bindingBank)
  if not Host then return nil end
  local primary, alternate = Host("read", index, button)
  if primary == nil then return nil end
  if bindingBank == 2 or (bindingBank == nil and primary == "") then return alternate or "" end
  return primary
end

-- True when this interface may use the manager's binding and move calls (the built-in interface).
function B.available()
  return Host ~= nil and Host("read", 1, 1) ~= nil
end

local function trimmed(text, width)
  if ui.CalcTextSize(text) <= width then return text end
  local finish = #text + 1
  while finish > 1 do
    finish = utf8.offset(text, -1, finish) or 1
    local shorter = text:sub(1, finish - 1) .. "…"
    if ui.CalcTextSize(shorter) <= width then return shorter end
  end
  return ""
end

local function drawText(x, y, color, text)
  ui.DrawText(x, y, color[1], color[2], color[3], color[4], text)
end

local function drawTile(index, width, s, conflicted)
  local name = labelFor(index)
  local key = B.key(bar, index, bank) or ""
  if key == "" then key = "—" end
  local chosen = index == slot
  if chosen then
    ui.PushStyleColor(ui.Col.Button, table.unpack(accent))
    ui.PushStyleColor(ui.Col.Border, table.unpack(cyan))
  end
  local height = 29 * s
  local clicked = ui.Button("##bind-slot-" .. index, width, height)
  local hovered, focused = ui.IsItemHovered(), ui.IsItemFocused()
  local x1, y1, x2 = ui.GetItemRect()
  if chosen then ui.PopStyleColor(2) end
  if not conflicted and (clicked or hovered or focused) then chooseTile("list", bar, index, clicked or hovered, clicked, ui.GetFrameCount()) end
  local _, textHeight = ui.CalcTextSize(name)
  local keyWidth = ui.CalcTextSize(key)
  local textY = y1 + (height - textHeight) * 0.5
  local nameX = x1 + 30 * s
  local endX = x2 - 10 * s
  local nameWidth = endX - keyWidth - 9 * s - nameX
  drawText(x1 + 10 * s, textY, muted, tostring(index))
  drawText(nameX, textY, ink, trimmed(name, nameWidth))
  drawText(endX - keyWidth, textY, muted, key)
  if hovered and name ~= "Empty" and ui.CalcTextSize(name) > nameWidth then ui.SetTooltip(name) end
end

local function combo(label, key, current, choices, width)
  ui.Text(label)
  ui.SameLine(0, 6)
  ui.SetNextItemWidth(width)
  local open = ui.BeginCombo("##hotbar-binding-" .. key, choices[current])
  local value = current
  if open then
    for i, choice in ipairs(choices) do
      if ui.Selectable(choice .. "##select-" .. key .. i, i == current) then value = i end
    end
    ui.EndCombo()
  end
  return value, open
end

local barChoices, pageChoices, bankChoices = {}, {}, { "Primary", "Alternate" }
for i = 1, 10 do
  barChoices[i] = "Hotbar " .. i
  pageChoices[i] = tostring(i)
end

local function pushStyle(s)
  ui.PushStyleColor(ui.Col.WindowBg, table.unpack(surface))
  ui.PushStyleColor(ui.Col.Border, table.unpack(edge))
  ui.PushStyleColor(ui.Col.Button, table.unpack(field))
  ui.PushStyleColor(ui.Col.ButtonHovered, table.unpack(hover))
  ui.PushStyleColor(ui.Col.ButtonActive, table.unpack(accent))
  ui.PushStyleColor(ui.Col.FrameBg, table.unpack(field))
  ui.PushStyleVar(ui.StyleVar.WindowPadding, 14 * s, 11 * s)
  ui.PushStyleVar(ui.StyleVar.WindowRounding, 8 * s)
  ui.PushStyleVar(ui.StyleVar.WindowBorderSize, 1)
  ui.PushStyleVar(ui.StyleVar.FrameRounding, 5 * s)
  ui.PushStyleVar(ui.StyleVar.FrameBorderSize, 1)
  ui.PushStyleVar(ui.StyleVar.ItemSpacing, 6 * s, 6 * s)
end

local function drawReadout(key)
  local label = labelFor(slot)
  local hidden = slot > State.bar(bar).count and " · Outside the visible HUD slots" or ""
  if readout.page ~= page or readout.slot ~= slot or readout.label ~= label or readout.key ~= key or readout.hidden ~= hidden then
    readout.page, readout.slot, readout.label, readout.key, readout.hidden = page, slot, label, key, hidden
    readout.text = "Page " .. page .. " · Button " .. slot .. " · " .. label .. " · " .. (key == "" and "Unbound" or key) .. hidden
  end
  ui.TextWrapped(readout.text)
end

local function conflictText(capture)
  for command in pairs(seen) do seen[command] = nil end
  local count, changed = 0, capture.key ~= conflictKey
  for _, conflict in ipairs(capture.conflicts) do
    if not seen[conflict.command] then
      count = count + 1
      if owners[count] ~= conflict.label then owners[count], changed = conflict.label, true end
      seen[conflict.command] = true
    end
  end
  if count ~= #owners then changed = true end
  for i = count + 1, #owners do owners[i] = nil end
  if changed then
    conflictKey = capture.key
    conflictMessage = conflictKey .. " is assigned to " .. table.concat(owners, " and ") .. "."
  end
  return conflictMessage
end

function B.draw(onDone)
  if not active then return end
  local capture = Host("poll", captureRecord)
  if not capture or capture.escape then
    B.close(false)
    onDone(false)
    return
  end
  local pending = #capture.conflicts > 0
  local io = ui.GetIO()
  local s = io.uiScale or 1
  local width = math.max(210 * s, math.min(io.width * 0.97, 884 * s))
  ui.SetNextWindowPos(math.max(0, (io.width - width) * 0.5), math.min(83 * s, io.height * 0.12), ui.Cond.Always)
  ui.SetNextWindowSize(width, 0, ui.Cond.Always)
  if focusOnOpen then
    ui.SetNextWindowFocus()
    focusOnOpen = false
  end
  pushStyle(s)
  local flags = ui.WindowFlags.NoTitleBar | ui.WindowFlags.NoMove | ui.WindowFlags.NoResize |
                ui.WindowFlags.NoSavedSettings | ui.WindowFlags.AlwaysAutoResize
  local visible = ui.Begin("Key bindings##HotbarManagerBindings", nil, flags)
  local finish, cancelled
  if visible then
    local w = ui.GetContentRegionAvail()
    local x, y = ui.GetCursorPos()
    ui.Text("Key bindings")
    ui.SetCursorPos(math.max(x, x + w - 157 * s), y)
    cancelled = ui.Button("Cancel bindings", 100 * s, 28 * s)
    ui.SameLine(0, 5 * s)
    ui.BeginDisabled(pending)
    ui.PushStyleColor(ui.Col.Button, table.unpack(accent))
    finish = ui.Button("Done", 52 * s, 28 * s)
    ui.PopStyleColor()
    ui.EndDisabled()
    ui.TextWrapped("Hover or select a slot and press a key. Each binding follows its slot across all ten pages.")

    ui.BeginDisabled(pending)
    local previousPage = page
    local nextBar, barOpen = combo("Hotbar", "bar", bar, barChoices, 84 * s)
    if w >= 420 * s then ui.SameLine(0, 16 * s) end
    local nextPage, pageOpen = combo("Page", "page", page, pageChoices, 55 * s)
    if w >= 420 * s then ui.SameLine(0, 16 * s) end
    local nextBank, bankOpen = combo("Binding", "bank", bank, bankChoices, 88 * s)
    ui.EndDisabled()
    if nextBar ~= bar then selectTile(nextBar, slot) end
    if not pending and nextPage ~= previousPage then page = nextPage end
    if not pending and nextBank ~= bank and Host("target", bar, slot, nextBank) then bank = nextBank end
    local cols = w >= 550 * s and 3 or w >= 330 * s and 2 or 1
    local tileWidth = math.floor((w - 5 * s * (cols - 1)) / cols)
    for index = 1, 12 do
      if (index - 1) % cols ~= 0 then ui.SameLine(0, 5 * s) end
      drawTile(index, tileWidth, s, pending)
    end

    local key = B.key(bar, slot, bank) or ""
    drawReadout(key)
    ui.BeginDisabled(pending or key == "")
    if ui.Button("Clear assignment", 0, 27 * s) then Host("clear") end
    ui.EndDisabled()
    if pending then
      ui.PushStyleColor(ui.Col.Text, table.unpack(warning))
      ui.TextWrapped(conflictText(capture))
      ui.PopStyleColor()
      ui.PushStyleColor(ui.Col.Button, table.unpack(accent))
      if ui.Button("Move key here") then Host("resolve", "move") end
      ui.PopStyleColor()
      if w >= 305 * s then ui.SameLine() end
      if ui.Button("Keep both") then Host("resolve", "keep") end
      if w >= 305 * s then ui.SameLine() end
      if ui.Button("Cancel assignment") then Host("resolve", "cancel") end
    elseif capture.message ~= "" then
      ui.TextDisabled(capture.message)
    end

    local captureFocused = ui.IsWindowFocused() or hudFrame >= ui.GetFrameCount() - 1
    Host("heartbeat", captureFocused and not (io.typing or barOpen or pageOpen or bankOpen))
    if captureFocused then ui.CaptureKeyboard() end
  end
  ui.End()
  ui.PopStyleVar(6)
  ui.PopStyleColor(6)
  if finish or cancelled then
    B.close(finish == true)
    onDone(finish == true)
  end
end

modernHotbarManagerBindings = B
return B
