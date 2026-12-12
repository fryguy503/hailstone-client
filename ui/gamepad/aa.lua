-- Alternate Advancement (gamepad pack): stands in for AAWindow. One list of every ability on the game's four tabs
-- (General, Archetype, Class, Special: AAWindow's ModernList, app/lua_ui_progress.cpp, as the modern pack's window
-- reads it), with the stock columns (title, rank cur/max, cost, category, grey when it cannot be trained) and the era
-- (the expansion it came with). Filters along the top: Search (a name on the on-screen keys), Tab (LB / RB step it
-- too), Category (a list with each one's count), Show (owned, not owned, not maxed), the stock "Can purchase" and
-- Sort (the orders the modern pack's column heads pick, kept under its setting's key, aa.sort, in this pack's
-- settings) and Clear, then the share of experience going to AA (- / +, the stock buttons: 10 at a time). The
-- focused row is the stock selection, so the right column shows its rank, the next rank's cost, the level and the
-- abilities it needs, its reuse time (ModernSelected, ModernLevel, ModernPrereqs, ModernReuse) and the game's description.
--   A   Train: the stock Train button (the game asks to confirm with the cost unless AANoConfirm is set)
--   RT  Train all ranks on / off (the stock TrainAllButton: Train buys every rank it can, the server's buy all, else
--       the client's one rank after another)
--   Y   Use: an owned ability with a reuse time (the stock Hotkey button's hotbutton, pressed as a hot button)
--   X   Assign it to a hot button / cross hotbar slot (the Hotkey button's hotbutton)
-- Deliberate difference: the stock window shows one tab's list at a time.
local API = hs.UI
local W = dofile("lib/window.lua")
local T = W.T -- the window module's theme: the scale W.begin computed this frame
local pad = W.pad
local AS = dofile("lib/assign.lua")
local TB = dofile("lib/textbox.lua")
local K = dofile("lib/keyboard.lua")
local F = dofile("lib/finder.lua")
local C = T.C

local AW = "AAWindow"
local LIST = "ModernList"
local TABS = { { 0, "All tabs" }, { 1, "General" }, { 2, "Archetype" }, { 3, "Class" }, { 4, "Special" } }
local TAB_KEYS = { "1", "2", "3", "4" } -- ModernList's tab column
local VIEWS = { { "all", "All" }, { "owned", "Owned" }, { "unowned", "Not owned" }, { "unmaxed", "Not maxed" } }
-- The orders, as the modern pack's aa.sort values ("<column>:asc|desc"; its column heads pick them, again: the other
-- way): the Sort button steps through them. The list starts sorted by name, A to Z.
local SORTS = {
  { "name:asc", "Name, A to Z" }, { "name:desc", "Name, Z to A" },
  { "category:asc", "Category, A to Z" }, { "category:desc", "Category, Z to A" },
  { "tab:asc", "Tab, General first" }, { "tab:desc", "Tab, Special first" },
  { "era:asc", "Era, oldest first" }, { "era:desc", "Era, newest first" },
  { "kind:asc", "Activated first" }, { "kind:desc", "Passive first" },
  { "rank:asc", "Rank, lowest first" }, { "rank:desc", "Rank, highest first" },
  { "cost:asc", "Cost, lowest first" }, { "cost:desc", "Cost, highest first" },
}
local SORT_KNOWN = {}
for _, s in ipairs(SORTS) do SORT_KNOWN[s[1]] = true end
-- The saved order (aa.sort; anything else: by name, A to Z).
local function sortSetting()
  local v = ui.GetSetting("aa.sort") or ""
  return SORT_KNOWN[v] and v or "name:asc"
end

-- The filters (the window's own, kept while the game runs), the list's and the category list's W.list states.
GP_AA = GP_AA or { search = "", tab = 0, category = nil, view = "all", picker = false }
local G = GP_AA
local list, pickList = { offset = 0 }, { offset = 0 }
local kb = K.new()
local desc = {}
local rowCol = { 1, 1, 1, 1 } -- a row's colour, filled in for each row (not a table a row each frame)
local message, messageAt

local function say(text) message, messageAt = text, ui.GetTime() end
local function label(id) return (API.windows.Text(AW, id)) or "" end

-- "cur/max" of the list's second column.
local function ranks(texts)
  local cur, max = (texts[2] or ""):match("(%-?%d+)/(%d+)")
  return tonumber(cur) or 0, tonumber(max) or 0
end

local function seconds(n)
  n = tonumber(n) or 0
  if n <= 0 then return "-" end
  if n >= 3600 then
    local h, m = n // 3600, (n % 3600) // 60
    return m > 0 and string.format("%dh %dm", h, m) or string.format("%dh", h)
  end
  if n >= 60 then
    local m, sec = n // 60, n % 60
    return sec > 0 and string.format("%dm %ds", m, sec) or string.format("%dm", m)
  end
  return n .. "s"
end

-- every filter but the category's own (the category list counts with these)
local function passes(texts)
  if G.tab ~= 0 and texts[5] ~= TAB_KEYS[G.tab] then return false end
  if not F.matches(texts[1], G.search) then return false end
  if G.view ~= "all" then
    local cur, max = ranks(texts)
    if G.view == "owned" and cur <= 0 then return false end
    if G.view == "unowned" and cur > 0 then return false end
    if G.view == "unmaxed" and cur >= max then return false end
  end
  return true
end

-- The list's rows read four times a second (hs.WindowList makes new tables each read), the rows shown (their row
-- numbers in the list, 1-based) and the categories with their counts, made again when a read or a filter changes.
local data = { rows = {}, read = -1, shown = {}, cats = {} }
local lv = { colors = {} } -- the list's frame state for its row functions (below), and the rows' colours
local function refresh(force)
  if not force and ui.GetTime() - data.read < 0.25 then return end
  data.read = ui.GetTime()
  lv.colors = {} -- (the greys follow the points and the purchases)
  local rows = API.windows.List(AW, LIST) or {}
  -- unchanged rows keep the lists made from them
  local same = #rows == #data.rows
  if same then
    for i, t in ipairs(rows) do
      local o = data.rows[i]
      if t[1] ~= o[1] or t[2] ~= o[2] or t[3] ~= o[3] or t[4] ~= o[4] or t[5] ~= o[5] then
        same = false
        break
      end
    end
  end
  if not same then
    data.rows = rows
    data.key = nil
  end
end
-- A row's key for the sort column, as the modern pack's (lib/aa.lua keyOf): ties go by name, then by the game's order.
local sortKeys, sortNames, sortAsc = {}, {}, true
local function keyOf(sortKey, texts)
  if sortKey == "name" then return F.lower(texts[1]) end
  if sortKey == "category" then return F.lower(texts[4]) end
  if sortKey == "tab" then return tonumber(texts[5]) or 0 end
  if sortKey == "era" then return tonumber(texts[8]) or 0 end
  if sortKey == "kind" then return texts[7] == "1" and 0 or 1 end
  local cur, max = ranks(texts)
  if sortKey == "rank" then return math.max(cur, 0) * 1000 + max end
  if max > 0 and cur >= max then return math.huge end -- (cost: maxed as the dearest)
  return tonumber(texts[3]) or 0
end
local function byKey(a, b)
  local ka, kb = sortKeys[a], sortKeys[b]
  if ka ~= kb then
    if sortAsc then return ka < kb end
    return ka > kb
  end
  local na, nb = sortNames[a], sortNames[b]
  if na ~= nb then return na < nb end
  return a < b
end

local function shown()
  local d = data
  local sort = sortSetting()
  if d.key and d.search == G.search and d.tab == G.tab and d.category == G.category and d.view == G.view
      and d.sort == sort then return d end
  d.key, d.search, d.tab, d.category, d.view, d.sort = true, G.search, G.tab, G.category, G.view, sort
  local out, counts, order = {}, {}, {}
  local total = 0
  for i, t in ipairs(d.rows) do
    if passes(t) then
      total = total + 1
      local c = t[4] or ""
      if c ~= "" then
        if not counts[c] then counts[c], order[#order + 1] = 0, c end
        counts[c] = counts[c] + 1
      end
      if not G.category or c == G.category then out[#out + 1] = i end
    end
  end
  table.sort(order)
  local sortKey, dir = sort:match("^(%w+):(%a+)$")
  sortAsc = dir ~= "desc"
  for _, i in ipairs(out) do
    sortKeys[i], sortNames[i] = keyOf(sortKey, d.rows[i]), F.lower(d.rows[i][1])
  end
  table.sort(out, byKey)
  sortKeys, sortNames = {}, {}
  local cats = { { label = "All categories", count = total } }
  for _, c in ipairs(order) do cats[#cats + 1] = { cat = c, label = c, count = counts[c] } end
  d.shown, d.cats = out, cats
  return d
end

local function filtersOn() return G.search ~= "" or G.tab ~= 0 or G.category ~= nil or G.view ~= "all" end

local function split(text, sep)
  local out = {}
  for part in ((text or "") .. sep):gmatch("(.-)" .. sep) do out[#out + 1] = part end
  return out
end

-- split() of a child's text, kept while the text stays the same (the details read three a frame)
local splits = {}
local function splitKept(slot, text, sep)
  local c = splits[slot]
  if not c or c.text ~= text then
    c = { text = text, parts = split(text, sep) }
    splits[slot] = c
  end
  return c.parts
end

-- The selected ability at the right: its name, kind, rank, the next rank's cost, the level and the abilities it
-- needs, its reuse time, then the game's description and the points.
local tiles = { {}, {}, {} }
local function details(x0, y0, x1, y1)
  T.rect(x0, y0, x1, y1, C.sunken, 1, T.px(14))
  local px, py = x0 + T.px(18), y0 + T.px(14)
  local w = x1 - x0 - T.px(36)
  local sel = splitKept("selected", label("ModernSelected"), "\t")
  if not sel[1] or sel[1] == "" then
    T.font(20)
    T.draw(px, py, "Choose an ability to see its details.", C.dim)
    T.unfont()
    return
  end
  local name, cur, max, cost = sel[2] or "", tonumber(sel[3]) or 0, tonumber(sel[4]) or 0, sel[5] or ""
  local reuse = splitKept("reuse", label("ModernReuse"), "\t")
  local activated = reuse[1] ~= nil and reuse[1] ~= ""
  T.font(24)
  local _, th = ui.CalcTextSize("Ag")
  T.draw(px, py, T.fit(name, w), C.text)
  T.unfont()
  py = py + th + T.px(4)
  T.font(18)
  local _, lh = ui.CalcTextSize("Ag")
  local kind = activated and "Activated" or "Passive"
  if max > 0 and cur >= max then kind = kind .. "  -  Maxed" elseif cur > 0 then kind = kind .. "  -  Owned" end
  T.draw(px, py, kind, activated and C.accent or C.dim)
  py = py + lh + T.px(6)
  T.draw(px, py, string.format("Rank %d of %d", math.max(cur, 0), max), C.text)
  py = py + lh + T.px(4)
  T.bar(px, py, px + w, py + T.px(8), max > 0 and math.max(cur, 0) / max or 0, C.exp)
  py = py + T.px(18)
  T.unfont()
  -- next rank, level, reuse
  local level = label("ModernLevel")
  local _, levelMet = API.windows.ChildState(AW, "ModernLevel")
  local left = tonumber(reuse[2]) or 0
  local t = tiles
  t[1][1], t[1][2], t[1][3] = "NEXT RANK", cost ~= "" and (cost .. " pt") or "-", cost ~= "" and C.gold or C.faint
  t[2][1], t[2][2], t[2][3] = "LEVEL", level ~= "" and level or "-", (level ~= "" and levelMet == false) and C.bad or C.text
  t[3][1] = left > 0 and "READY IN" or "REUSE"
  t[3][2] = left > 0 and seconds(left) or (activated and seconds(reuse[1]) or "-")
  t[3][3] = left > 0 and C.endurance or C.text
  local gap = T.px(8)
  local tw = (w - 2 * gap) / 3
  local tileH = T.px(62)
  for k, tile in ipairs(t) do
    local tx = px + (k - 1) * (tw + gap)
    T.rect(tx, py, tx + tw, py + tileH, C.raised, 1, T.px(8))
    T.font(14)
    T.textIn(tx, py + T.px(4), tx + tw, py + T.px(24), tile[1], C.faint, 0.5)
    T.unfont()
    T.font(20)
    T.textIn(tx, py + T.px(24), tx + tw, py + tileH - T.px(4), tile[2], tile[3], 0.5)
    T.unfont()
  end
  py = py + tileH + T.px(10)
  -- the abilities it needs: a line each, "name<TAB>rank<TAB>1|0" (held)
  local prereqs = label("ModernPrereqs")
  if prereqs ~= "" then
    T.font(18)
    T.draw(px, py, "Requires", C.dim)
    py = py + lh + T.px(2)
    for n, line in ipairs(splitKept("prereqs", prereqs, "\n")) do
      local p = splitKept("prereq" .. n, line, "\t")
      local met = p[3] == "1"
      local c = met and C.good or C.bad
      ui.DrawCircleFilled(px + T.px(6), py + lh / 2, T.px(4), c[1], c[2], c[3], 1)
      T.textIn(px + T.px(18), py, px + w - T.px(90), py + lh, T.fit(p[1] or "", w - T.px(110)), met and C.text or C.dim, 0)
      T.textIn(px + w - T.px(90), py, px + w, py + lh, "rank " .. (p[2] or "1"), met and C.faint or C.bad, 1)
      py = py + lh + T.px(2)
    end
    T.unfont()
    py = py + T.px(6)
  end
  -- Train all ranks, the points and the experience at the bottom
  local bottomH = T.px(124)
  local trainAll = API.windows.ChildShown(AW, "TrainAllButton") ~= false
  local _, allOn = API.windows.ChildState(AW, "TrainAllButton")
  if trainAll then bottomH = bottomH + T.px(40) end
  T.font(18)
  TB.draw(label("Description"), px, py, x1 - T.px(14), y1 - bottomH, desc)
  local by = y1 - bottomH + T.px(8)
  ui.DrawLine(px, by - T.px(4), px + w, by - T.px(4), C.ink[1], C.ink[2], C.ink[3], 0.08, 1)
  if trainAll then
    T.glyph(pad, "rt", px + T.px(18), by + lh / 2 + T.px(4), T.px(28))
    T.draw(px + T.px(44), by + T.px(4), allOn and "Train all ranks: on (buys every rank it can)" or "Train all ranks: off",
      allOn and C.accent or C.dim)
    by = by + T.px(40)
  end
  local pointsLabel = API.windows.ChildShown(AW, "MonsterLabel") == true and "Monster points" or "AA points"
  T.draw(px, by, pointsLabel .. ": " .. label("CurrentCount"), C.text)
  T.draw(px, by + lh + T.px(6), "Spent: " .. label("TotalCount") .. "    Assigned: " .. label("AssignedCount"), C.dim)
  T.draw(px, by + 2 * (lh + T.px(6)), "Experience to AA: " .. label("ExpCount"), C.exp)
  T.unfont()
end

local function train(row)
  API.windows.ListClick(AW, LIST, row - 1, "left")
  if API.windows.ChildState(AW, "TrainButton") == false then say("You cannot train this ability now.")
  else API.windows.ClickChild(AW, "TrainButton", "left") end
  data.read = -1
end

-- The list's rows (made once: W.list is given the same functions each frame), reading `lv`, filled each frame.
-- A row's colour (the game greys what it will not train) is read with the rows, four times a second, not each frame.
local function aaRow(i, rx0, ry0, rx1, ry1, focused)
  local row = lv.map[i]
  local texts = lv.rows[row]
  if not texts then return end
  local col = lv.colors[row]
  if not col then
    local _, r, g, b = API.windows.ListRow(AW, LIST, row - 1)
    col = { r or 1, g or 1, b or 1, 1 }
    lv.colors[row] = col
  end
  local cRank, cCost, cCat, cEra = lv.cRank, lv.cCost, lv.cCat, lv.cEra
  local cur, max = ranks(texts)
  local maxed = max > 0 and cur >= max
  T.textIn(rx0 + T.px(20), ry0, cRank - T.px(10), ry1, T.fit(texts[1] or "", cRank - rx0 - T.px(30)), col, 0)
  T.textIn(cRank, ry0, cCost, ry1, texts[2] or "", maxed and C.exp or col, 0.5)
  T.textIn(cCost, ry0, cCat, ry1, maxed and "MAX" or (texts[3] or ""), maxed and C.exp or C.endurance, 0.5)
  T.font(17)
  T.textIn(cCat + T.px(10), ry0, cEra, ry1, T.fit(texts[4] or "", cEra - cCat - T.px(20)), C.dim, 0)
  local era = texts[6] or ""
  T.textIn(cEra + T.px(10), ry0, rx1 - T.px(16), ry1, T.fit(era ~= "" and era or "-", rx1 - cEra - T.px(26)), C.faint, 0)
  T.unfont()
  if focused then
    if list.lastFocus ~= row or list.lastName ~= texts[1] then -- the stock selection follows the focus
      list.lastFocus, list.lastName = row, texts[1]
      API.windows.ListClick(AW, LIST, row - 1, "left")
    end
    if W.pressed("y") then
      if lv.canUse then API.cursor.PressButtonFrom(AW, "HotButton")
      else say("Only an owned ability with a reuse time can be used.") end
    end
    if W.pressed("x") then
      if not AS.start(texts[1] or "", function() return API.cursor.PickUp(AW, LIST, row) end, "Alternate Advancement") then
        say("This ability makes no hot button.")
      end
    end
  end
end
local function aaPress(i)
  if lv.settled and lv.map[i] then train(lv.map[i]) end
end

local HINTS_PICK = { { "a", "Choose" }, { "b", "Back" } }
local HINTS = { { "a", "Train" }, { "rt", "All ranks: off" }, { "y", "Use" }, { "x", "Assign to slot" }, { "lb", "Tab" },
  { "rb", "Tab" }, { "b", "Close" } }
local WINDOW_OPTS = { w = 1700, h = 940, title = "Alternate Advancement" }

ui.window("Alternate Advancement", function()
  if not W.shown(AW) then
    kb.open, G.picker = false, false
    return
  end
  refresh()
  local d = shown()
  -- shown again (a right click on an ability's hot button selects it, CAAWnd::ShowAbility): the focus on the
  -- selected row, when the filters show it
  local frame = ui.GetFrameCount()
  if frame - (G.drawnFrame or -10) > 1 then
    local _, _, sel = API.windows.ListInfo(AW, LIST)
    for i, row in ipairs(d.shown) do
      if sel and row == sel + 1 then
        list.offset = math.max(0, i - 1)
        list.focusNext, list.lastFocus = 1, row
        break
      end
    end
  end
  G.drawnFrame = frame
  local timer = label("Timer")
  local canUse = timer ~= ""
  local pointsLabel = API.windows.ChildShown(AW, "MonsterLabel") == true and "Monster points" or "AA points"
  local _, allOn = API.windows.ChildState(AW, "TrainAllButton")
  local hints
  if kb.open then hints = K.HINTS
  elseif G.picker then hints = HINTS_PICK
  else
    hints = HINTS
    hints[2][2] = allOn and "All ranks: on" or "All ranks: off"
    hints[3][2] = canUse and "Use" or "Use (owned, with a timer)"
  end
  WINDOW_OPTS.subtitle = pointsLabel .. ": " .. label("CurrentCount") .. "   Spent: " .. label("TotalCount")
  WINDOW_OPTS.hints = hints
  if W.begin("Alternate Advancement", WINDOW_OPTS) then
    local settled = AS.settled("Alternate Advancement")
    local x0, y0, x1, y1, cw = W.area()
    local wx, wy = ui.GetWindowPos()
    local modal = kb.open or G.picker
    if not modal and W.pressed("lb") then G.tab = F.nextOf(TABS, G.tab, -1) list.offset, list.focusNext = 0, 1 end
    if not modal and W.pressed("rb") then G.tab = F.nextOf(TABS, G.tab, 1) list.offset, list.focusNext = 0, 1 end
    if not modal and W.pressed("rt") then API.windows.ClickChild(AW, "TrainAllButton", "left") end
    -- the filters, then the experience share's - / +
    local gap, fh = T.px(10), T.px(76)
    local expW = T.px(330)
    local fw = (cw - expW - 7 * gap) / 7
    ui.SetCursorPos(x0 - wx, y0 - wy)
    if F.button("##aasearch", "Search", G.search ~= "" and G.search or "Any name", fw, fh, G.search ~= "") then
      K.open(kb, "Find an ability by name", G.search, 48)
    end
    if F.button("##aatab", "Tab", F.labelOf(TABS, G.tab), fw, fh, G.tab ~= 0) then
      G.tab = F.nextOf(TABS, G.tab)
      list.offset = 0
    end
    if F.button("##aacat", "Category", G.category or "All", fw, fh, G.category ~= nil) then
      G.picker, pickList.offset, pickList.focusNext = true, 0, 1
    end
    if F.button("##aaview", "Show", F.labelOf(VIEWS, G.view), fw, fh, G.view ~= "all") then
      G.view = F.nextOf(VIEWS, G.view)
      list.offset = 0
    end
    local _, checked = API.windows.ChildState(AW, "CanPurchaseFilter")
    if F.button("##aafilter", "Can purchase", checked and "Only those" or "Off", fw, fh, checked == true) then
      API.windows.ClickChild(AW, "CanPurchaseFilter", "left")
      data.read = -1
    end
    local sort = sortSetting()
    if F.button("##aasort", "Sort", F.labelOf(SORTS, sort), fw, fh, sort ~= "name:asc") then
      ui.SetSetting("aa.sort", F.nextOf(SORTS, sort))
      list.offset = 0
    end
    if F.button("##aaclear", "Clear", filtersOn() and "Every filter" or "None on", fw, fh) and filtersOn() then
      G.search, G.tab, G.category, G.view = "", 0, nil, "all"
      list.offset = 0
    end
    local bw = T.px(64)
    if T.button("##less", "-", bw, fh, { disabled = API.windows.ChildState(AW, "LessExpButton") == false }, pad) then
      API.windows.ClickChild(AW, "LessExpButton", "left")
    end
    ui.SameLine(0, gap)
    local lx = ui.GetCursorScreenPos()
    local lw = expW - 2 * bw - 2 * gap - T.px(10)
    T.font(16)
    T.textIn(lx, y0 + T.px(6), lx + lw, y0 + fh / 2, "To AA", C.dim, 0.5)
    T.unfont()
    T.font(22)
    T.textIn(lx, y0 + fh / 2, lx + lw, y0 + fh - T.px(6), label("ExpCount"), C.exp, 0.5)
    T.unfont()
    ui.SetCursorScreenPos(lx + lw + gap, y0)
    if T.button("##more", "+", bw, fh, { disabled = API.windows.ChildState(AW, "MoreExpButton") == false }, pad) then
      API.windows.ClickChild(AW, "MoreExpButton", "left")
    end
    refresh()
    d = shown()
    -- the column heads and the list
    local top = y0 + fh + T.px(16)
    local listX1 = x1 - T.px(560)
    local listW = listX1 - x0
    local cRank, cCost, cCat, cEra = listX1 - T.px(560), listX1 - T.px(440), listX1 - T.px(350), listX1 - T.px(150)
    local rowH = 54
    if kb.open then
      if K.draw(kb, pad, x0, top, math.min(listW, T.px(1000))) == "ok" then
        G.search = F.trim(kb.text)
        list.offset = 0
      end
    elseif G.picker then
      ui.SetCursorPos(x0 - wx, top - wy)
      local visible = math.max(1, math.floor((y1 - top + T.px(10)) / T.px(rowH + 10)))
      local cats = d.cats
      W.list("aacats", pickList, #cats, visible, rowH, listW, function(i, rx0, ry0, rx1, ry1)
        local e = cats[i]
        local on = e.cat == G.category
        T.font(20)
        T.textIn(rx0 + T.px(18), ry0, rx1 - T.px(100), ry1, T.fit(e.label, rx1 - rx0 - T.px(120)), on and C.accent or C.text, 0)
        T.textIn(rx1 - T.px(100), ry0, rx1 - T.px(18), ry1, tostring(e.count), on and C.accent or C.dim, 1)
        T.unfont()
      end, function(i)
        G.category, G.picker = cats[i].cat, false
        list.offset, list.focusNext = 0, 1
      end)
    else
      T.font(18)
      T.draw(x0 + T.px(20), top, "ABILITY", C.dim)
      T.textIn(cRank, top, cCost, top + T.px(24), "RANK", C.dim, 0.5)
      T.textIn(cCost, top, cCat, top + T.px(24), "COST", C.dim, 0.5)
      T.draw(cCat + T.px(10), top, "CATEGORY", C.dim)
      T.draw(cEra + T.px(10), top, "ERA", C.dim)
      T.unfont()
      top = top + T.px(34)
      ui.SetCursorPos(x0 - wx, top - wy)
      local visible = math.max(1, math.floor((y1 - top + T.px(10)) / T.px(rowH + 10)))
      local rows, map = d.rows, d.shown
      if #map == 0 then
        T.font(20)
        T.draw(x0 + T.px(10), top + T.px(10), #rows == 0 and "No abilities." or "No ability matches. Clear shows them all.", C.dim)
        T.unfont()
      end
      list.shown = visible
      lv.map, lv.rows, lv.canUse, lv.settled = map, rows, canUse, settled
      lv.cRank, lv.cCost, lv.cCat, lv.cEra = cRank, cCost, cCat, cEra
      local focusedRow = W.list("aa", list, #map, visible, rowH, listW, aaRow, aaPress)
      if focusedRow then list.selected = focusedRow end
    end
    -- the right column: the selected ability
    details(listX1 + T.px(24), y0 + fh + T.px(16), x1, y1)
    if message and ui.GetTime() - messageAt < 3 then
      T.font(20)
      T.textIn(x0, y1 - T.px(30), listX1, y1, message, C.endurance, 0.5)
      T.unfont()
    end
  end
  local close = W.back(W.finish(), nil, kb, list)
  if close and G.picker then
    G.picker, close = false, false
    list.focusNext = 1
  end
  if close then API.windows.Show(AW, false) end
end)
