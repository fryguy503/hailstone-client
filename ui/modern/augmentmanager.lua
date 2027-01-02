-- An empty item-display socket opens the finder here. Nothing in this window acts on a
-- slot, even a live one. The planner's indices are meaningful only within one inventory revision.
local API = hs.UI
local inv = API.inventory
local hud = dofile("lib/hud.lua")
local T = hud.T
local C, F = T.color, T.font
local WINDOW = "AugmentManagerWnd"
local DIALOG = {
  size = function() return 922, 650 end,
  place = function(sw, sh, w, h) return (sw - w) / 2, (sh - h) / 2 end,
  resizable = { 730, 430 }, fitContent = true, keepTitle = true,
}
local FIND, ALL, PLAN = 1, 2, 3
local TABS = { "Socket finder", "All augments", "Optimizer" }
local FILTER = { "All", "Loose", "Socketed" }
local STATS = { "AC", "HP", "Mana" }
local REMOVAL = { "Any removal", "No distillers", "No removals" }
local SELECTED = { primary = true }
local V = { page = FIND, slot = 0, filter = 1, sort = 1, query = "", goal = 1, bank = true, removal = 1,
  pins = {}, checks = {}, labels = {} }

local function signed(n)
  return n > 0 and ("+" .. n) or tostring(n)
end

local function amount(n, kind)
  return n .. " " .. kind .. (n == 1 and "" or "s")
end

local function clearPlan(keepSteps)
  V.plan = nil
  if not keepSteps then V.steps, V.done, V.checks = nil, 0, {} end
  ui.Invalidate()
end

local function setPin(i, id)
  if id and id > 0 and V.pins[i] ~= id then
    local used, first = 0, nil
    for slot, pin in pairs(V.pins) do
      if pin == id then used, first = used + 1, math.min(first or slot, slot) end
    end
    if used >= V.data.augments[id].quantity then V.pins[first] = nil end
  end
  V.pins[i] = id
  clearPlan()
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
    -- Moving the first item invalidates every index. An open checklist only
    -- keeps the previous plan's labels, icons and local check marks.
    clearPlan(V.steps and V.data and V.data.session == data.session and V.request == request)
  end
  local empty, first, quantity = 0, nil, 0
  for _, a in ipairs(data.augments) do
    quantity = quantity + a.quantity
    a.kind = a.source == 0 and "Loose" or "Socketed"
    a.tip = a.name .. "\n" .. a.location
    a.numbers = { tostring(a.stats[1]), tostring(a.stats[2]), tostring(a.stats[3]) }
  end
  for i, slot in ipairs(data.sockets) do
    local aug = data.augments[slot.current]
    if slot.worn and not aug then empty, first = empty + 1, first or i end
    if previous and previous.location == slot.location and previous.host == slot.host and previous.number == slot.number then
      V.slot = i
    end
    slot.caption = "Socket " .. slot.number .. "   /   Type " .. slot.type
    if not slot.worn then slot.badge = "#" .. slot.number .. "  /  Type " .. slot.type end
    slot.place = slot.location .. "   /   " .. slot.caption
    slot.fill = aug and aug.name or "Empty"
    slot.title = slot.host .. "   /   " .. slot.caption
    slot.tip = slot.host .. "\n" .. slot.place .. "\n" .. slot.fill
  end
  V.socketCount = "Worn   " .. empty .. " / " .. data.wornCount .. " open"
  V.inventoryCount = amount(quantity, "augment") .. "   /   " .. amount(data.wornCount, "worn socket")
  if request ~= V.request then
    if request > 0 then ui.SetWindowFocus("###modern.AugmentManagerWnd") end
    V.filter, V.steps = 1, false
    if data.query ~= nil then V.query, V.page = data.query, ALL
    elseif data.target > 0 then V.page, V.slot = FIND, data.target end
  end
  if not data.sockets[V.slot] then V.slot = first or (#data.sockets > 0 and 1 or 0) end
  V.data, V.request, V.matches, V.reveal = data, request, nil, true
end

local function open(page, slot)
  if V.steps and not V.plan then clearPlan() end
  if page == FIND and slot then V.slot, V.filter = slot, 1 end
  V.page, V.matches, V.steps = page, nil, false
  ui.Invalidate()
end

local function matches()
  if V.matches then return end
  local all = V.page == ALL
  local rows, counts = inv.AugmentMatches(V.data.revision, all and 0 or V.slot, V.filter, V.sort, all and V.query or "")
  if not rows then ui.RedrawIn(0) return end
  V.matches, V.focus, V.toTop = rows, rows[1], true
  for i, label in ipairs(FILTER) do V.labels[i] = label .. "  " .. counts[i] end
  V.matchCount = all and (counts[1] == 1 and "1 match" or counts[1] .. " matches") or (counts[1] .. " compatible")
  for _, r in ipairs(rows) do
    local a = V.data.augments[r.augment]
    local notes = {}
    if a.bank then notes[#notes + 1] = a.source == 0 and "Withdraw augment" or "Withdraw gear" end
    if a.source > 0 then notes[#notes + 1] = "Remove from " .. a.host end
    if a.quantity > 1 then notes[#notes + 1] = "Split off one to insert" end
    local n = all and (a.distiller > 0 and 1 or 0) or r.distillers
    notes[#notes + 1] = n > 0 and amount(n, "distiller") or "No distiller"
    r.note = table.concat(notes, "   /   ")
    r.tip = a.tip .. "\n" .. r.note
    if not all then
      r.delta = {}
      for j, name in ipairs(STATS) do r.delta[j] = signed(r.change[j]) .. " " .. name end
    end
  end
end

local function optimize()
  if V.plan then return end
  local plan = inv.AugmentPlan(V.data.revision, V.goal, V.bank, V.removal, V.pins)
  if not plan then ui.RedrawIn(0) return end
  V.plan = plan
  if not plan.valid then return end
  plan.totals = {}
  for j, name in ipairs(STATS) do
    local diff = plan.after[j] - plan.before[j]
    plan.totals[j] = { label = signed(diff) .. " " .. name, change = diff,
      values = plan.before[j] .. "  >  " .. plan.after[j] }
  end
  local inserted = 0
  plan.rows = {}
  for i, id in ipairs(plan.proposed) do
    local slot, aug = V.data.sockets[i], V.data.augments[id]
    local same = slot.current == id
    if not same and aug then inserted = inserted + 1 end
    local note = same and (aug and "Keep equipped" or "Leave open")
      or (aug and aug.location or ("Remove " .. slot.fill))
    plan.rows[i] = { name = aug and aug.name or "Empty", note = note, same = same,
      icon = aug and aug.icon, place = slot.location .. "  /  " .. slot.number,
      tip = slot.tip .. "\n" .. note }
  end
  plan.summary = amount(inserted, "insertion") .. "   /   " .. amount(#plan.remove, "removal")
  plan.cost = amount(plan.distillers, "distiller") .. "   /   " .. amount(plan.withdrawals, "withdrawal")
  V.progress = "0 / " .. #plan.steps .. " done"
end

-- Cache fit results for clipped item names and paths. The records live as long as the snapshot.
local function line(r, field, x, y, width, s, color, font, key)
  local cache = r._fit
  if not cache or cache.scale ~= s then cache = { scale = s } r._fit = cache end
  local v = cache[key or field]
  if not v or v.width ~= width then
    v = { width = width, text = T.Fit(r[field], width, font) }
    cache[key or field] = v
  end
  T.Text(x, y, v.text, color, font)
end

local function wash(x, y, w, h, c, a, radius)
  ui.DrawRectFilled(x, y, x + w, y + h, c[1], c[2], c[3], a, radius or 0)
end

local function icon(id, x, y, size, s)
  if id and id > 0 then
    local tex, u0, v0, u1, v1 = API.assets.ItemIcon(id)
    if T.Icon(x, y, size, s, tex, u0, v0, u1, v1) then return end
  end
  local c, m = C.gold, size / 2
  ui.DrawCircle(x + m, y + m, m * 0.72, c[1], c[2], c[3], 0.75, 1.5 * s)
  wash(x + m - 3 * s, y + m, 7 * s, s, c, 0.9)
  wash(x + m, y + m - 3 * s, s, 7 * s, c, 0.9)
end

local function button(id, x, y, w, s, label, selected)
  return T.Button(id, x, y, x + w, y + 28 * s, s, label, selected and SELECTED or nil)
end

-- Only the visible slice gets hit boxes, icons or text, even in a very full bank.
local function list(id, x, y, w, h, s, count, height, draw, scroll)
  if h <= 0 then return end
  ui.SetCursorScreenPos(x, y)
  ui.BeginChild(id, w, h, false)
  local px, py = ui.GetCursorScreenPos()
  local room, rh, pos = ui.GetContentRegionAvail(), height * s, ui.GetScrollY()
  if scroll then ui.SetScrollY(math.max(0, scroll * rh - h * 0.5)) end
  local first = math.max(1, math.floor(pos / rh) + 1)
  local last = math.min(count, math.ceil((pos + h) / rh) + 1)
  for i = first, last do
    ui.PushID(i)
    draw(i, px, py + (i - 1) * rh, room, rh, s)
    ui.PopID()
  end
  ui.SetCursorScreenPos(px, py + count * rh)
  ui.Dummy(room, 1)
  ui.EndChild()
end

local function bar(x, y, w, h, s, on)
  local clicked = T.Hit("##row", x, y, x + w, y + h - 2 * s, false)
  local hover = ui.IsItemHovered()
  if on or hover then
    wash(x, y, w, h - 2 * s, on and C.accent or C.ink, on and 0.13 or 0.06, 5 * s)
    if on then wash(x, y + 4 * s, 3 * s, h - 10 * s, C.accent, 0.9, s) end
  end
  wash(x, y + h - s, w, 1, C.ink, 0.08)
  local right = hover and ui.IsMouseClicked(ui.Mouse.Right)
  if right then T.TakeRightClick() end
  return clicked, hover, right
end

local function socket(i, x, y, w, h, s)
  local r = V.data.sockets[i]
  local click, hover, right = bar(x, y, w, h, s, V.page == FIND and V.slot == i)
  if click or right then open(FIND, i) end
  if hover then ui.SetTooltip(r.tip) end
  icon(r.icon, x + 8 * s, y + 12 * s, 36 * s, s)
  local tx, tw = x + 52 * s, w - 58 * s
  -- A bag path can take up an entire line. Keep its socket number and type visible.
  local badge = r.badge and T.Text(tx + tw, y + 6 * s, r.badge, C.muted, F.tiny, "right") + 6 * s or 0
  line(r, "host", tx, y + 5 * s, tw - badge, s, C.text, F.small)
  line(r, r.worn and "place" or "location", tx, y + 22 * s, tw, s, C.muted, F.tiny)
  line(r, "fill", tx, y + 38 * s, tw - (V.pins[i] and 45 * s or 0), s,
    r.current == 0 and C.gold or C.accent, F.small)
  if V.pins[i] then T.Text(x + w - 5 * s, y + 38 * s, "Pinned", C.gold, F.tiny, "right") end
end

local function tabs(x, y, w, s)
  local gap, width = 6 * s, math.min(145 * s, (w - 12 * s) / 3)
  for i, title in ipairs(TABS) do
    if button(title, x + (i - 1) * (width + gap), y, width, s, title, V.page == i) then open(i) end
  end
end

local function entry(i, x, y, w, h, s)
  local r = V.matches[i]
  local a = V.data.augments[r.augment]
  local click, hover, right = bar(x, y, w, h, s, V.focus == r)
  if click then V.focus = r ui.Invalidate() end
  if right then inv.InspectAugment(V.data.revision, r.augment) end
  if hover then ui.SetTooltip(a.tip) end
  icon(a.icon, x + 9 * s, y + 7 * s, 36 * s, s)
  local left, width = x + 54 * s, w - 218 * s
  line(a, "name", left, y + 6 * s, width, s, C.text, F.normal)
  local len = T.Text(left, y + 27 * s, a.kind, a.source == 0 and C.accent or C.gold, F.small)
  line(a, "location", left + len + 9 * s, y + 27 * s, width - len - 9 * s, s, C.muted, F.small)
  for j = 1, 3 do
    T.Text(x + w - (10 + (3 - j) * 50) * s, y + 16 * s, a.numbers[j],
      j == V.sort and C.accent or C.text, F.normal, "right")
  end
end

local function deltaColor(n)
  return n > 0 and C.pet or n < 0 and C.danger or C.muted
end

local function selection(x, y, w, s)
  local r = V.focus
  local a = V.data.augments[r.augment]
  wash(x, y, w, 89 * s, C.accent, 0.08, 6 * s)
  local tx, width = x + 12 * s, w - 155 * s
  line(r, "note", tx, y + 30 * s, width, s, C.gold, F.small)
  line(a, "location", tx, y + 9 * s, width, s, C.text, F.small, "detailPlace")
  if r.delta then
    local p = tx + T.Text(tx, y + 57 * s, "Worn change", C.muted, F.small) + 12 * s
    for j = 1, 3 do
      p = p + T.Text(p, y + 56 * s, r.delta[j], deltaColor(r.change[j]), F.normal) + 13 * s
    end
  else
    line(a, "name", tx, y + 54 * s, width, s, C.accent, F.normal, "detailName")
  end
  if ui.IsMouseHoveringRect(x, y, tx + width, y + 89 * s) then ui.SetTooltip(r.tip) end
  local pin = r.delta and V.data.sockets[V.slot].worn
  local bx = x + w - 135 * s
  if button("##inspect", bx, y + (pin and 11 or 31) * s, 124 * s, s, "Inspect") then
    inv.InspectAugment(V.data.revision, r.augment)
  end
  if pin and button("##pin", bx, y + 48 * s, 124 * s, s, "Pin & optimize", true) then
    setPin(V.slot, r.augment)
    open(PLAN)
  end
end

local function finder(x, y, w, h, s)
  local all, slot = V.page == ALL, V.data.sockets[V.slot]
  if not all and not slot then
    T.Text(x, y + 14 * s, "No gear with visible sockets. Check All augments for loose items.", C.muted, F.small)
    return
  end
  if all then
    ui.SetCursorScreenPos(x, y + 6 * s)
    ui.SetNextItemWidth(w - 74 * s)
    local query = ui.InputTextWithHint("##filter", "Search augments by name", V.query, 128)
    if button("##clear", x + w - 66 * s, y + 3 * s, 66 * s, s, "Clear") then query = "" end
    if query ~= V.query then V.query, V.matches = query, nil end
  else
    line(slot, "host", x, y + 4 * s, w - 155 * s, s, C.heading, F.large, "heading")
    T.Text(x + w, y + 8 * s, slot.caption, C.gold, F.small, "right")
    if ui.IsMouseHoveringRect(x, y, x + w, y + 28 * s) then ui.SetTooltip(slot.tip) end
  end
  matches()
  if not V.matches then return end
  for j, label in ipairs(V.labels) do
    if button(FILTER[j], x + (j - 1) * 104 * s, y + 37 * s, 98 * s, s, label, V.filter == j) then
      V.filter, V.matches = j, nil
      matches()
    end
  end
  if not V.matches then return end
  T.Text(x + w, y + 44 * s, V.matchCount, C.muted, F.small, "right")
  T.Text(x + 8 * s, y + 77 * s, "AUGMENT  /  LOCATION", C.muted, F.tiny)
  for j, name in ipairs(STATS) do
    if button(name, x + w - (16 + (4 - j) * 50) * s, y + 70 * s, 46 * s, s, name, V.sort == j) then
      V.sort, V.matches = j, nil
      matches()
    end
  end
  if not V.matches then return end
  if #V.matches == 0 then
    T.Text(x + 6 * s, y + 118 * s, "No matching augments.", C.muted, F.normal)
    return
  end
  list("##augResults", x, y + 104 * s, w, h - 200 * s, s, #V.matches, 50, entry, V.toTop and 0)
  V.toTop = false
  selection(x, y + h - 89 * s, w, s)
end

local function planRow(i, x, y, w, h, s)
  local row, slot = V.plan.rows[i], V.data.sockets[i]
  local pinned = V.pins[i]
  local label = pinned and (pinned == slot.current and "Unlock" or "Unpin")
    or (slot.current == 0 and "Keep empty" or "Keep current")
  local bx = x + w - 106 * s
  local hover = ui.IsMouseHoveringRect(x, y, bx, y + h)
  if hover then ui.SetTooltip(row.tip) end
  wash(x, y + h - s, w, 1, C.ink, 0.08)
  y = y + 2 * s
  line(row, "place", x + 5 * s, y + 14 * s, 102 * s, s, C.muted, F.small)
  icon(row.icon, x + 111 * s, y + 6 * s, 32 * s, s)
  local left, width = x + 151 * s, bx - x - 156 * s
  line(row, "name", left, y + 4 * s, width, s, row.same and C.text or C.accent, F.normal)
  line(row, "note", left, y + 24 * s, width, s, C.muted, F.small)
  if button("##lock", bx, y + 8 * s, 102 * s, s, label, pinned ~= nil) then
    V.toggle = i -- leave the current plan intact until the last visible row has drawn
  end
end

local function stepRow(i, x, y, w, h, s)
  local row = V.steps[i]
  local click, hover = bar(x, y, w, h, s, V.checks[i])
  if hover then ui.SetTooltip(row.label .. "\n" .. row.location) end
  if click then
    V.checks[i] = not V.checks[i]
    V.done = V.done + (V.checks[i] and 1 or -1)
    V.progress = V.done .. " / " .. #V.steps .. " done"
    ui.Invalidate()
  end
  y = y + 2 * s
  T.Text(x + 7 * s, y + 14 * s, V.checks[i] and "[x]" or "[  ]", C.accent, F.normal)
  icon(row.icon, x + 34 * s, y + 6 * s, 32 * s, s)
  line(row, "label", x + 74 * s, y + 4 * s, w - 80 * s, s, V.checks[i] and C.muted or C.text, F.normal)
  line(row, "location", x + 74 * s, y + 24 * s, w - 80 * s, s, C.muted, F.small)
end

local function planner(x, y, w, h, s)
  if V.steps and not V.plan then
    T.Text(x, y + 6 * s, "Previous move checklist", C.gold, F.large)
    T.Text(x + w, y + 10 * s, V.progress, C.text, F.small, "right")
    T.Text(x, y + 38 * s, "Inventory changed. Check item locations as you go.", C.muted, F.small)
    list("##moves", x, y + 66 * s, w, h - 109 * s, s, #V.steps, 50, stepRow)
    if button("##movesToggle", x + w - 145 * s, y + h - 33 * s, 145 * s, s, "Recalculate plan", true) then
      clearPlan()
    end
    return
  end
  if V.data.wornCount == 0 then
    T.Text(x, y + 12 * s, "No equipped items with sockets.", C.muted, F.normal)
    return
  end
  local pinned = next(V.pins) ~= nil
  T.Text(x, y + 6 * s, "Optimize worn gear", C.heading, F.large)
  if pinned and button("##release", x + w - 110 * s, y + 3 * s, 110 * s, s, "Clear pins") then
    V.pins = {}
    clearPlan()
  end
  T.Text(x, y + 39 * s, "Maximize", C.muted, F.tiny)
  local col = (w - 186 * s) / 2
  T.Text(x + 184 * s, y + 39 * s, "Removals", C.muted, F.tiny)
  for j, stat in ipairs(STATS) do
    if button(stat, x + (j - 1) * 58 * s, y + 56 * s, 54 * s, s, stat, V.goal == j) then
      V.goal = j
      clearPlan()
    end
  end
  ui.SetCursorScreenPos(x + 184 * s, y + 59 * s)
  ui.SetNextItemWidth(col - 5 * s)
  if ui.BeginCombo("##removal", REMOVAL[V.removal]) then
    for j, text in ipairs(REMOVAL) do
      if ui.Selectable(text, V.removal == j) then V.removal = j clearPlan() end
    end
    ui.EndCombo()
  end
  if button("##banks", x + w - col, y + 56 * s, col, s, V.bank and "Include banks" or "Exclude banks", V.bank) then
    V.bank = not V.bank
    clearPlan()
  end
  optimize()
  local plan = V.plan
  if not plan or not plan.valid then
    local note = plan and "No valid plan. Check your pins, bank and removal settings." or "Planning combinations..."
    T.Text(x, y + 110 * s, note, C.muted, F.small)
    return
  end
  local top = y + 96 * s
  wash(x, top, w, 67 * s, C.accent, 0.08, 6 * s)
  for j, stat in ipairs(plan.totals) do
    local left = x + (j - 1) * w / 3 + 12 * s
    T.Text(left, top + 8 * s, stat.label, deltaColor(stat.change), F.large)
    T.Text(left, top + 36 * s, stat.values, C.muted, F.small)
  end
  T.Text(x, y + 176 * s, V.steps and "MOVE CHECKLIST" or (plan.approximate and "ESTIMATED SET" or "PROPOSED SET"), C.gold, F.tiny)
  T.Text(x + w, y + 176 * s, V.steps and V.progress or plan.summary, C.muted, F.small, "right")
  list(V.steps and "##moves" or "##proposed", x, y + 198 * s, w, h - 241 * s, s,
    V.steps and #V.steps or #plan.rows, 50, V.steps and stepRow or planRow)
  T.Text(x, y + h - 27 * s, plan.cost, C.muted, F.small)
  if #plan.steps > 0 and button("##movesToggle", x + w - 140 * s, y + h - 33 * s, 140 * s, s,
      V.steps and "Back to plan" or "Move checklist", true) then
    V.steps = not V.steps and plan.steps or nil
    ui.Invalidate()
  end
  if V.toggle then
    local i = V.toggle
    V.toggle = nil
    if V.pins[i] then setPin(i, nil) else setPin(i, V.data.sockets[i].current) end
  end
end

local function body(x, y, w, h, s)
  refresh()
  if not V.data then return end
  local base = y + h - 28 * s
  local rail = math.min(257 * s, w - 458 * s)
  if rail >= 183 * s then
    wash(x, y, rail, base - y - 4 * s, C.ink, 0.028, 6 * s)
    T.Text(x + 8 * s, y + 6 * s, "SOCKETS", C.gold, F.small)
    T.Text(x + rail - 10 * s, y + 7 * s, V.socketCount, C.muted, F.tiny, "right")
    list("##sockets", x + 3 * s, y + 36 * s, rail - 6 * s, base - y - 46 * s, s,
      #V.data.sockets, 60, socket, V.reveal and V.slot - 1)
    V.reveal = false
    x, w = x + rail + 15 * s, w - rail - 15 * s
  elseif #V.data.sockets > 0 then
    ui.SetCursorScreenPos(x, y)
    ui.SetNextItemWidth(w)
    if ui.BeginCombo("##sockets", V.data.sockets[V.slot].title) then
      for i, r in ipairs(V.data.sockets) do
        ui.PushID(i)
        if ui.Selectable(r.title, V.slot == i) then open(FIND, i) end
        ui.PopID()
      end
      ui.EndCombo()
    end
    y = y + 34 * s
  end
  tabs(x, y, w, s)
  local top = y + 38 * s
  if V.page == PLAN then planner(x, top, w, base - top - 4 * s, s)
  else finder(x, top, w, base - top - 4 * s, s) end
  wash(x, base, w, 1, C.ink, 0.1)
  T.Text(x, base + 8 * s, V.page == PLAN and "Plan only. Nothing moves." or V.inventoryCount, C.muted, F.small)
  local live = V.data.bankLive
  local status = live and "Banks current" or (V.data.bankSeen and "Banks as last seen" or "Banks unknown")
  T.Text(x + w, base + 8 * s, status, live and C.muted or C.gold, F.small, "right")
end

ui.window("Augment Manager", function()
  if not API.session.InGame() then
    if V.data then
      V.data, V.matches, V.focus, V.pins = nil, nil, nil, {}
      clearPlan()
    end
    return
  end
  hud.Dialog(WINDOW, "Augment Manager", DIALOG, body)
end)
