-- Augment Manager. The left list picks a socket; press A on a match to inspect
-- it or X to reserve it for a worn slot. Plans and check marks never move items.
local API = hs.UI
local inv = API.inventory
local W = dofile("lib/window.lua")
local T, pad = W.T, W.pad
local C = T.C
local K = dofile("lib/keyboard.lua")
local kb = K.new()
local SCREEN = "AugmentManagerWnd"
local FIND, ALL, PLAN = 1, 2, 3
local TABS = { "Socket finder", "All augments", "Optimizer" }
local GOAL = { "Maximize AC", "Maximize HP", "Maximize Mana" }
local SORT = { "Sort by AC", "Sort by HP", "Sort by Mana" }
local REMOVALS = { "Any removal", "No distillers", "No removals" }
local HINTS = { { "a", "Select / inspect" }, { "x", "Pin & optimize" }, { "lb", "Previous" }, { "rb", "Next" }, { "b", "Back" } }
local ALL_HINTS = { { "a", "Select / inspect" }, { "lb", "Previous" }, { "rb", "Next" }, { "b", "Back" } }
local PLAN_HINTS = { { "a", "Keep / release" }, { "lb", "Previous" }, { "rb", "Next" }, { "b", "Back" } }
local STEPS_HINTS = { { "a", "Check off" }, { "b", "Back to plan" } }
local OPTIONS = { w = 1630, h = 960, title = "Augment Manager" }
local V = { page = FIND, slot = 0, filter = 1, sort = 1, query = "", goal = 1, bank = true, removal = 1,
  pins = {}, checked = {}, filters = {} }
local sockets, list = {}, {}

local function resetPlan(keepSteps)
  V.plan = nil
  if not keepSteps then V.steps, V.checked, V.done = nil, {}, 0 end
  ui.Invalidate()
end

local function pin(i, aug)
  if aug and aug > 0 and V.pins[i] ~= aug then
    local used, first = 0, nil
    for k, v in pairs(V.pins) do
      if v == aug then used, first = used + 1, math.min(first or k, k) end
    end
    if used >= V.data.augments[aug].quantity then V.pins[first] = nil end
  end
  V.pins[i] = aug
  resetPlan()
end

local function open(page)
  if V.steps and not V.plan then resetPlan() end
  list.offset, list.selected = 0, nil
  V.page, V.matches, V.steps = page, nil, false
  ui.Invalidate()
end

local function signed(n)
  return n > 0 and ("+" .. n) or tostring(n)
end

local function refresh()
  local revision, request = inv.AugmentRevision()
  if V.data and V.data.revision == revision and V.request == request then return end
  local data = inv.AugmentItems()
  if not data then V.data = nil return end
  local previous = V.data and V.data.sockets[V.slot]
  if not V.data or V.data.revision ~= data.revision then
    V.pins = {}
    V.slot = 0
    -- The open checklist keeps just its labels, icons and local progress as
    -- the player moves items. Socket indices from the previous revision expire.
    resetPlan(V.steps and V.data and V.data.session == data.session and V.request == request)
  end
  local empty
  for _, a in ipairs(data.augments) do
    a.kind = a.source == 0 and "Loose" or "Socketed"
    a.line = a.kind .. "   /   " .. a.location
    a.numbers = string.format("%d AC     %d HP     %d Mana", a.stats[1], a.stats[2], a.stats[3])
  end
  for i, r in ipairs(data.sockets) do
    local a = data.augments[r.current]
    if r.worn and not a then empty = empty or i end
    if previous and previous.location == r.location and previous.host == r.host and previous.number == r.number then
      V.slot = i
    end
    r.place = r.worn and (r.location .. "   /   Socket " .. r.number .. "   /   Type " .. r.type)
      or (r.location .. "  /  #" .. r.number .. "  /  Type " .. r.type)
    r.fill = a and a.name or "Empty"
    r.title = r.host .. "   /   " .. r.place
  end
  if V.request ~= request then
    if request > 0 then ui.SetNextWindowFocus() end
    kb.open, V.filter = false, 1
    if data.query ~= nil then V.page, V.query = ALL, data.query
    elseif data.target > 0 then V.page, V.slot = FIND, data.target end
  end
  if not data.sockets[V.slot] then V.slot = empty or (#data.sockets > 0 and 1 or 0) end
  sockets.selected, sockets.offset = V.slot, math.max(V.slot - 2, 0)
  if not V.steps or V.request ~= request then open(V.page) end
  V.data, V.request = data, request
end

local function refreshMatches()
  if V.matches then return end
  local all = V.page == ALL
  local rows, counts = inv.AugmentMatches(V.data.revision, all and 0 or V.slot, V.filter, V.sort, all and V.query or "")
  if not rows then ui.RedrawIn(0) return end
  V.filters[1], V.filters[2], V.filters[3] = "All  " .. counts[1], "Loose  " .. counts[2], "Socketed  " .. counts[3]
  V.matches, list.offset, list.selected = rows, 0, 1
  for _, row in ipairs(rows) do
    local a = V.data.augments[row.augment]
    local cost = all and (a.distiller > 0 and 1 or 0) or row.distillers
    local note = cost == 0 and "No distiller" or (cost == 1 and "1 distiller" or (cost .. " distillers"))
    if a.bank then note = "Withdraw first   /   " .. note end
    if a.quantity > 1 then note = "Split off one   /   " .. note end
    if not all then
      local d = row.change
      note = note .. "   /   Worn change   " .. signed(d[1]) .. " AC    " .. signed(d[2]) .. " HP    " .. signed(d[3]) .. " Mana"
    end
    row.note = note
  end
end

local function optimize()
  if V.plan then return end
  local p = inv.AugmentPlan(V.data.revision, V.goal, V.bank, V.removal, V.pins)
  if not p then ui.RedrawIn(0) return end
  V.plan = p
  if not p.valid then return end
  p.metrics, p.rows = {}, {}
  for j, stat in ipairs({ "AC", "HP", "Mana" }) do
    local d = p.after[j] - p.before[j]
    p.metrics[j] = { label = signed(d) .. " " .. stat .. "    (" .. p.before[j] .. " > " .. p.after[j] .. ")",
      color = d < 0 and C.bad or d > 0 and C.good or C.dim }
  end
  for i, id in ipairs(p.proposed) do
    local r, a = V.data.sockets[i], V.data.augments[id]
    local same, pinned = r.current == id, V.pins[i]
    p.rows[i] = { icon = a and a.icon, name = a and a.name or "Empty", place = r.place,
      note = same and (a and "Keep equipped" or "Leave open") or (a and a.location or ("Remove " .. r.fill)),
      action = pinned and (pinned == r.current and "Unlock" or "Unpin") or (r.current == 0 and "Keep empty" or "Keep current"),
      color = same and C.text or C.accent }
  end
  p.cost = string.format("%d removals    /    %d distillers    /    %d withdrawals", #p.remove, p.distillers, p.withdrawals)
  V.progress = "0 / " .. #p.steps .. " done"
end

local PRIMARY = { primary = true }
local function button(id, label, x, y, w, selected)
  ui.SetCursorScreenPos(x, y)
  return T.button(id, label, w, T.px(54), selected and PRIMARY or nil, pad)
end

local function pair(x, y, right, bottom, title, sub, color)
  local mid = (y + bottom) / 2
  T.textIn(x, mid - T.px(26), right, mid, title, color or C.text)
  T.font(18)
  T.textIn(x, mid, right, mid + T.px(25), sub, C.dim)
  T.unfont()
end

local function icon(id, x, y, bottom)
  local size, top = T.px(50), (y + bottom - T.px(50)) / 2
  x = x + T.px(12)
  T.rect(x, top, x + size, top + size, C.sunken, 1, T.px(6))
  T.itemIcon(id, x, top, x + size, top + size)
  return x + size + T.px(12)
end

local function socketRow(i, x, y, right, bottom)
  local r = V.data.sockets[i]
  local tx = icon(r.icon, x, y, bottom)
  right = right - T.px(8)
  T.textIn(tx, y + T.px(4), right, y + T.px(32), r.host, C.text)
  T.font(18)
  T.textIn(tx, y + T.px(32), right, y + T.px(55), r.place, C.dim)
  T.textIn(tx, y + T.px(55), right, bottom - T.px(4), r.fill, r.current == 0 and C.gold or C.accent)
  T.unfont()
end

local function pickSocket(i)
  V.slot, V.filter, sockets.selected = i, 1, i
  open(FIND)
  list.focusNext = 1
end

local function visible(h, row)
  return math.max(1, math.floor((h + T.px(10)) / (T.px(row) + T.px(10))))
end

local function matchRow(i, x, y, right, bottom)
  local a = V.data.augments[V.matches[i].augment]
  local tx = icon(a.icon, x, y, bottom)
  right = right - T.px(14)
  local mid = (y + bottom) / 2
  T.font(19)
  local width = T.textIn(tx, mid - T.px(26), right, mid, a.numbers, C.accent, 1)
  T.textIn(tx, mid, right, mid + T.px(26), a.line, a.source == 0 and C.dim or C.gold)
  T.unfont()
  T.textIn(tx, mid - T.px(26), right - width - T.px(10), mid, a.name, C.text)
end

local function inspect(i)
  list.selected = i
  inv.InspectAugment(V.data.revision, V.matches[i].augment)
end

local function results(x, y, width, bottom)
  local slot, all = V.data.sockets[V.slot], V.page == ALL
  if not all and not slot then
    T.draw(x, y, "No gear with visible sockets.", C.dim)
    return
  end
  local header, canPin = y, not all and slot.worn
  if all then
    if button("##query", V.query ~= "" and V.query or "Search by name", x, y, width - T.px(158)) then
      K.open(kb, "Search augments by name", V.query, 128)
    end
    if button("##clear", "Clear", x + width - T.px(148), y, T.px(148)) then V.query, V.matches = "", nil end
  else
    T.textIn(x, y, x + width - (canPin and T.px(260) or 0), y + T.px(54), slot.title, C.gold)
  end
  refreshMatches()
  if not V.matches then return end
  y = y + T.px(66)
  local gap = T.px(10)
  local bw = (width - 3 * gap) / 4
  for j, name in ipairs(V.filters) do
    if button(name, name, x + (j - 1) * (bw + gap), y, bw, j == V.filter) then V.filter, V.matches = j, nil end
  end
  if button("##sort", SORT[V.sort], x + width - bw, y, bw) then V.sort, V.matches = V.sort % 3 + 1, nil end
  refreshMatches()
  if not V.matches then return end
  y = y + T.px(70)
  if #V.matches == 0 then
    T.draw(x, y, "No matching augments.", C.dim)
    return
  end
  local detail = bottom - T.px(84)
  ui.SetCursorScreenPos(x, y)
  local focus = W.list("augMatches", list, #V.matches, visible(detail - y - gap, 72), 72, width, matchRow, inspect)
  if focus then list.selected = focus end
  local r = V.matches[list.selected]
  if not r then return end
  local a = V.data.augments[r.augment]
  pair(x, detail, x + width, bottom, a.location, r.note, C.accent)
  -- Keep the action above the card for anything currently held on the cursor.
  if canPin and (button("##pin", "Pin & optimize", x + width - T.px(248), header, T.px(248), true)
      or (focus and W.pressed("x"))) then
    pin(V.slot, r.augment)
    open(PLAN)
  end
end

local function planRow(i, x, y, right, bottom)
  local r = V.plan.rows[i]
  local tx = icon(r.icon, x, y, bottom)
  right = right - T.px(12)
  local place = T.px(285)
  T.font(18)
  T.textIn(tx, y, tx + place, bottom, r.place, C.dim)
  T.textIn(right - T.px(138), y, right, bottom, r.action, V.pins[i] and C.gold or C.dim, 1)
  T.unfont()
  pair(tx + place, y, right - T.px(148), bottom, r.name, r.note, r.color)
end

local function stepRow(i, x, y, right, bottom)
  local r = V.steps[i]
  T.textIn(x + T.px(14), y, x + T.px(50), bottom, V.checked[i] and "[x]" or "[  ]", C.accent)
  pair(icon(r.icon, x + T.px(46), y, bottom), y, right - T.px(14), bottom, r.label, r.location,
    V.checked[i] and C.dim or C.text)
end

local function checkStep(i)
  V.checked[i] = not V.checked[i]
  V.done = V.done + (V.checked[i] and 1 or -1)
  V.progress = V.done .. " / " .. #V.steps .. " done"
  ui.Invalidate()
end

local function keep(i)
  V.keep = i -- invalidate the plan after the list has finished drawing
end

local function planner(x, y, width, bottom)
  if V.steps and not V.plan then
    pair(x, y, x + width, y + T.px(70), "Previous move checklist",
      "Inventory changed. Check item locations as you go.", C.gold)
    T.textIn(x, y, x + width, y + T.px(70), V.progress, C.text, 1)
    y = y + T.px(82)
    ui.SetCursorScreenPos(x, y)
    W.list("augSteps", list, #V.steps, visible(bottom - T.px(74) - y, 70), 70, width, stepRow, checkStep)
    if button("##steps", "Recalculate plan", x, bottom - T.px(55), width, true) then open(PLAN) end
    return
  end
  if V.data.wornCount == 0 then T.draw(x, y, "No equipped items with sockets.", C.dim) return end
  local gap = T.px(10)
  local bw = (width - 3 * gap) / 4
  if button("##goal", GOAL[V.goal], x, y, bw, true) then V.goal = V.goal % 3 + 1 resetPlan() end
  if button("##removals", REMOVALS[V.removal], x + bw + gap, y, bw) then V.removal = V.removal % 3 + 1 resetPlan() end
  if button("##bank", V.bank and "Include banks" or "Exclude banks", x + 2 * (bw + gap), y, bw, V.bank) then
    V.bank = not V.bank
    resetPlan()
  end
  if button("##release", "Clear pins", x + width - bw, y, bw) then V.pins = {} resetPlan() end
  optimize()
  local p = V.plan
  y = y + T.px(72)
  if not p or not p.valid then
    T.draw(x, y, p and "No valid plan. Check pins, bank and removal settings." or "Planning combinations...", C.dim)
    return
  end
  local w = width / 3
  for j, metric in ipairs(p.metrics) do
    local left = x + (j - 1) * w
    T.rect(left, y, left + w - gap, y + T.px(68), C.sunken, 1, T.px(10))
    T.textIn(left, y, left + w - gap, y + T.px(68), metric.label, metric.color, 0.5)
  end
  y = y + T.px(79)
  local label = V.steps and "Move checklist" or (p.approximate and "Estimated set" or "Proposed set")
  T.textIn(x, y, x + width, y + T.px(38), label, C.gold)
  T.textIn(x, y, x + width, y + T.px(38), V.steps and V.progress or p.cost, C.dim, 1)
  y = y + T.px(48)
  ui.SetCursorScreenPos(x, y)
  local rows = V.steps or p.rows
  W.list(V.steps and "augSteps" or "augPlan", list, #rows, visible(bottom - T.px(74) - y, 70), 70, width,
    V.steps and stepRow or planRow, V.steps and checkStep or keep)
  if #p.steps > 0 and button("##steps", V.steps and "Back to plan" or "Move checklist", x, bottom - T.px(55), width) then
    V.steps, list.offset, list.focusNext = not V.steps and p.steps or nil, 0, 1
  end
  if V.keep then
    local i = V.keep
    if V.pins[i] then pin(i, nil) else pin(i, V.data.sockets[i].current) end
    V.keep = nil
  end
end

local function body()
  local x, y, right, bottom, width = W.area()
  local gap, rail = T.px(12), width * 0.29
  if kb.open then
    if K.draw(kb, pad, x, y, math.min(width, T.px(1100))) == "ok" then V.query, V.matches = kb.text, nil end
    return
  end
  if W.pressed("lb") then open((V.page + 1) % 3 + 1) end
  if W.pressed("rb") then open(V.page % 3 + 1) end
  local bw = (width - 2 * gap) / 3
  for j, title in ipairs(TABS) do
    if button(title, title, x + (j - 1) * (bw + gap), y, bw, j == V.page) then open(j) end
  end
  y = y + T.px(75)
  T.textIn(x, y, x + rail, y + T.px(54), "Sockets", C.gold)
  local top = y + T.px(66)
  ui.SetCursorScreenPos(x, top)
  W.list("augSockets", sockets, #V.data.sockets, visible(bottom - top, 86), 86, rail, socketRow, pickSocket)
  local column = x + rail + gap
  ui.SetCursorScreenPos(column, y)
  ui.BeginGroup() -- W.list starts each subsequent row at the group's left edge.
  if V.page == PLAN then planner(column, y, right - column, bottom)
  else results(column, y, right - column, bottom) end
  ui.EndGroup()
end

ui.window("Augment Manager", function()
  if not W.shown(SCREEN) then
    kb.open = false
    if V.data and not API.session.InGame() then
      V.data, V.matches, V.pins = nil, nil, {}
      resetPlan()
    end
    return
  end
  refresh()
  if not V.data then return end
  OPTIONS.subtitle = V.data.bankLive and "Preview only    /    Banks current"
    or (V.data.bankSeen and "Preview only    /    Banks as last seen" or "Preview only    /    Banks unknown")
  local slot = V.data.sockets[V.slot]
  OPTIONS.hints = kb.open and K.HINTS or V.steps and STEPS_HINTS or V.page == PLAN and PLAN_HINTS
    or V.page == FIND and slot and slot.worn and HINTS or ALL_HINTS
  if W.begin("Augment Manager", OPTIONS) then body() end
  if W.back(W.finish(), nil, kb, list) then
    if V.steps then open(PLAN) else API.windows.Show(SCREEN, false) end
  end
end)
