-- Ability Book (gamepad pack): stands in for Hailstone's own AbilityBookWnd (the EQ menu's "Ability Book",
-- /abilitybook, RT in the Actions and Combat Abilities windows): every ability you can activate apart from spells
-- (the activated AAs, the combat abilities and the activated skills: hs.UI.abilities.Book), as the modern pack's
-- book has it. LB / RB turn its two pages:
--   Abilities   filters along the top: Search (a name or the description, on the on-screen keys), Kind, Ready,
--               Favorites, On autoskill, Class (with more than one), Sort, Order and Clear; the list (name, kind,
--               timer group, reuse, ready) and the focused ability's details at the right (its costs, reuse, timer
--               group and what shares it, the description: a combat ability's is the game's spell display text).
--               A uses it as its hot button does, X assigns it to a slot, Y makes it a favourite or not, RT puts it
--               on the autoskill list or takes it off.
--   Autoskill   the switch (the master switch, kept per character) and the list in its order, each entry's
--               conditions in a line: A sets them (a page of rows, left / right change one), X moves it earlier, Y
--               later, RT takes it off. Autoskill uses the first ready ability of the list, one at a time, while you
--               fight; a beneficial one may be set to any time or out of combat, one with a buff to only when the
--               buff has worn off. A server can turn it off.
-- Everything goes through hs.UI.abilities (src/app/lua_ui_abilitybook.cpp), so the game's and the server's rules hold.
local API = hs.UI
local W = dofile("lib/window.lua")
local T = W.T -- the window module's theme: the scale W.begin computed this frame
local pad = W.pad
local AS = dofile("lib/assign.lua")
local TB = dofile("lib/textbox.lua")
local K = dofile("lib/keyboard.lua")
local F = dofile("lib/finder.lua")
local C = T.C

local SCREEN = "AbilityBookWnd"
local NAME = "Ability Book"
local PAGES = { "Abilities", "Autoskill" }
local KINDS = { aa = "Alternate ability", disc = "Combat ability", skill = "Skill" }
local KIND_SHORT = { aa = "AA", disc = "Combat", skill = "Skill" }
local KIND_ORDER = { aa = 1, disc = 2, skill = 3 }
local KIND_CHOICES = { { "all", "All" }, { "aa", "AAs" }, { "disc", "Combat" }, { "skill", "Skills" } }
local ONOFF_READY = { { false, "Any" }, { true, "Ready now" } }
local ONOFF_FAV = { { false, "Any" }, { true, "Favorites" } }
local ONOFF_AUTO = { { false, "Any" }, { true, "On the list" } }
local SORTS = { { "name", "Name" }, { "kind", "Kind" }, { "timer", "Timer group" }, { "reuse", "Reuse" },
  { "left", "Time left" }, { "level", "Level" }, { "cost", "Cost" } }
local WHEN = { fighting = "While you fight", always = "Any time", resting = "Out of combat" }
local WHEN_ORDER = { "fighting", "always", "resting" }

-- The filters and the page (the window's own, kept while the game runs).
GP_ABOOK = GP_ABOOK or { page = 1, search = "", kind = "all", ready = false, favorites = false, auto = false, class = 0,
  sort = "name", desc = false }
local G = GP_ABOOK
local list, autoList, condList = { offset = 0 }, { offset = 0 }, { offset = 0 }
local kb = K.new()
local editing = nil -- the autoskill entry whose conditions are being set (its key)
local desc = {}
local message, messageAt

local function say(text) message, messageAt = text, ui.GetTime() end

-- ---------------------------------------------------------------- the book's read
local book, byKey = {}, {}
local st = { classes = {}, autoskill = { on = false, allowed = true, held = false, list = {} } }
local lastRead, stamp = -1, 0
local autoIndex, mask = {}, 0
local function refresh(force)
  if not force and ui.GetTime() - lastRead < 0.25 then return end
  lastRead = ui.GetTime()
  book = API.abilities.Book() or {}
  st = API.abilities.BookState() or st
  stamp = stamp + 1
  byKey = {}
  for _, e in ipairs(book) do
    byKey[e.key] = e
    e._lname, e._ldesc = (e.name or ""):lower(), (e.description or ""):lower()
  end
  autoIndex = {}
  for i, r in ipairs(st.autoskill.list) do
    if not autoIndex[r.key] then autoIndex[r.key] = i end
  end
  mask = 0
  for _, c in ipairs(st.classes) do mask = mask | (1 << (c.id - 1)) end
end

local function seconds(n)
  if not n or n <= 0 then return "-" end
  if n >= 3600 then return string.format("%dh %02dm", n // 3600, n % 3600 // 60) end
  if n >= 60 then return string.format("%dm %02ds", n // 60, n % 60) end
  return string.format("%ds", n)
end

local function onAutoskill(key)
  local i = autoIndex[key]
  if i then return i, st.autoskill.list[i] end
  return nil
end

-- The class an ability counts under: "Shared" when every one of the player's classes has it (or any class may use
-- it), else the first of the player's classes that has it (the modern book's rule).
local function classOf(e)
  local has = e.classes & mask
  if e.classes == 0 or has == mask or has == 0 then return "Shared", 0 end
  for _, c in ipairs(st.classes) do
    if has & (1 << (c.id - 1)) ~= 0 then return c.name, c.id end
  end
  return "Shared", 0
end
local function multiclass() return #st.classes > 1 end

local function timerLabel(e)
  if e.kind == "skill" then return "Own timer" end
  if e.timer < 0 then return "No timer" end
  return (e.kind == "aa" and "AA timer " or "Combat timer ") .. e.timer
end
local function timerGroup(e)
  if e.kind == "skill" or e.timer < 0 then return nil end
  return e.kind .. ":" .. e.timer
end

local function cost(e)
  if e.endurance > 0 and e.mana > 0 then return e.endurance .. " end, " .. e.mana .. " mana" end
  if e.endurance > 0 then return e.endurance .. " end" end
  if e.mana > 0 then return e.mana .. " mana" end
  return "-"
end

-- The class filter's choices: every class, the shared abilities, then each of the player's classes.
local function classChoices()
  local out = { { 0, "All classes" }, { -1, "Shared" } }
  for _, c in ipairs(st.classes) do out[#out + 1] = { c.id, c.name } end
  return out
end

local function matches(e, q)
  if G.kind ~= "all" and e.kind ~= G.kind then return false end
  if G.ready and not e.ready then return false end
  if G.favorites and not e.favorite then return false end
  if G.auto and not onAutoskill(e.key) then return false end
  if multiclass() and G.class ~= 0 then
    local _, id = classOf(e)
    if G.class == -1 then
      if id ~= 0 then return false end
    elseif id ~= 0 and e.classes & (1 << (G.class - 1)) == 0 then
      return false
    end
  end
  if q ~= "" and not (e._lname:find(q, 1, true) or e._ldesc:find(q, 1, true)) then return false end
  return true
end

local SORT_KEY = {
  name = function(e) return e._lname end,
  kind = function(e) return KIND_ORDER[e.kind] or 4 end,
  timer = function(e)
    if not timerGroup(e) then return 99999 end
    return (KIND_ORDER[e.kind] or 4) * 1000 + e.timer
  end,
  reuse = function(e) return e.reuse end,
  left = function(e) return e.remaining end,
  level = function(e) return e.level end,
  cost = function(e) return e.endurance + e.mana end,
}

-- The rows the list shows, kept while the read, the search, the filters and the sort stay the same.
local rowCache = { rows = {} }
local function shownRows()
  local c = rowCache
  if c.stamp == stamp and c.search == G.search and c.kind == G.kind and c.ready == G.ready
      and c.favorites == G.favorites and c.auto == G.auto and c.class == G.class and c.sort == G.sort
      and c.desc == G.desc then
    return c.rows
  end
  c.stamp, c.search, c.kind, c.ready, c.favorites = stamp, G.search, G.kind, G.ready, G.favorites
  c.auto, c.class, c.sort, c.desc = G.auto, G.class, G.sort, G.desc
  local q = G.search:lower()
  local rows = {}
  for _, e in ipairs(book) do
    if matches(e, q) then rows[#rows + 1] = e end
  end
  local kf, d = SORT_KEY[G.sort] or SORT_KEY.name, G.desc
  local keys = {}
  for _, e in ipairs(rows) do keys[e] = kf(e) end
  table.sort(rows, function(a, b)
    local ka, kb2 = keys[a], keys[b]
    if ka ~= kb2 then
      if d then return ka > kb2 end
      return ka < kb2
    end
    return a._lname < b._lname
  end)
  c.rows = rows
  return rows
end

local function filtersOn()
  return G.search ~= "" or G.kind ~= "all" or G.ready or G.favorites or G.auto or G.class ~= 0
end

local function icon(e, x0, y0, size, alpha)
  local tex, u0, v0, u1, v1
  if e.icon and e.icon >= 0 then tex, u0, v0, u1, v1 = API.spells.Icon(e.icon) end
  T.rect(x0, y0, x0 + size, y0 + size, C.raised, alpha or 1, T.px(6))
  if tex then
    T.icon(tex, u0, v0, u1, v1, x0, y0, x0 + size, y0 + size, alpha)
  else
    T.font(16)
    T.textIn(x0, y0, x0 + size, y0 + size, (e.name or ""):sub(1, 2), C.dim, 0.5)
    T.unfont()
  end
  -- the reuse still to go, shaded from the bottom up
  if e.remaining > 0 and e.reuse > 0 then
    local f = math.min(1, e.remaining / e.reuse)
    ui.DrawRectFilled(x0, y0 + size * (1 - f), x0 + size, y0 + size, 0, 0, 0, 0.5, T.px(6))
  end
end

local function use(e)
  if not e then return end
  if not API.abilities.Use(e.key) then say(e.ready and ("You cannot use " .. e.name .. " now.") or (e.name .. " is not ready.")) end
  lastRead = -1
end
local function toggleFavorite(e)
  API.abilities.Favorite(e.key, not e.favorite)
  lastRead = -1
end
local function toggleAutoskill(e)
  if not e.autoable then
    say("Only combat skills, combat abilities and activated AAs go on the autoskill list.")
    return
  end
  local on = onAutoskill(e.key) ~= nil
  API.abilities.Autoskill(e.key, not on)
  say(on and (e.name .. " is off the autoskill list.") or (e.name .. " is on the autoskill list."))
  lastRead = -1
end

-- ---------------------------------------------------------------- the details
local shares = {}
local tagLine = {}
local TILES = { { "COST" }, { "REUSE" }, { "TIMER" }, { "READY" } } -- (filled in for the ability shown)
local detailText = { key = nil }
local function details(e, x0, y0, x1, y1)
  T.rect(x0, y0, x1, y1, C.sunken, 1, T.px(14))
  local px, py = x0 + T.px(18), y0 + T.px(16)
  local w = x1 - x0 - T.px(36)
  if not e then
    T.font(20)
    T.draw(px, py, "Choose an ability to see its details.", C.dim)
    T.unfont()
    return
  end
  local is = T.px(64)
  icon(e, px, py, is)
  T.font(24)
  local _, th = ui.CalcTextSize("Ag")
  T.draw(px + is + T.px(14), py, T.fit(e.name, w - is - T.px(14)), C.text)
  T.unfont()
  T.font(18)
  local _, lh = ui.CalcTextSize("Ag")
  local sub = KINDS[e.kind] or "Ability"
  if e.maxRank > 1 then sub = sub .. string.format("  -  rank %d of %d", e.rank, e.maxRank) end
  if e.level > 0 then sub = sub .. "  -  level " .. e.level end
  T.draw(px + is + T.px(14), py + th + T.px(2), T.fit(sub, w - is - T.px(14)), C.dim)
  if tagLine.stamp ~= stamp or tagLine.key ~= e.key then -- (made again with each read)
    local tags = {}
    if e.favorite then tags[#tags + 1] = "Favorite" end
    local ai = onAutoskill(e.key)
    if ai then tags[#tags + 1] = "Autoskill #" .. ai end
    if multiclass() then tags[#tags + 1] = (classOf(e)) end
    tagLine.stamp, tagLine.key, tagLine.text = stamp, e.key, table.concat(tags, "  -  ")
  end
  if tagLine.text ~= "" then T.draw(px + is + T.px(14), py + th + lh + T.px(4), T.fit(tagLine.text, w - is - T.px(14)), C.accent) end
  T.unfont()
  -- the numbers in tiles
  local ty = py + math.max(is, th + 2 * lh + T.px(4)) + T.px(12)
  local tiles = TILES
  tiles[1][2], tiles[2][2] = cost(e), seconds(e.reuse)
  tiles[3][2] = e.kind == "skill" and "Own" or (e.timer >= 0 and tostring(e.timer) or "-")
  tiles[4][2] = e.ready and "Now" or seconds(e.remaining)
  local gap = T.px(8)
  local tw = (w - 3 * gap) / 4
  local tileH = T.px(62)
  for k, t in ipairs(tiles) do
    local tx = px + (k - 1) * (tw + gap)
    T.rect(tx, ty, tx + tw, ty + tileH, C.raised, 1, T.px(8))
    T.font(14)
    T.textIn(tx, ty + T.px(4), tx + tw, ty + T.px(24), t[1], C.faint, 0.5)
    T.unfont()
    T.font(19)
    T.textIn(tx + T.px(4), ty + T.px(24), tx + tw - T.px(4), ty + tileH - T.px(4), T.fit(t[2], tw - T.px(8)),
      (k == 4 and e.ready) and C.good or C.text, 0.5)
    T.unfont()
  end
  local dy = ty + tileH + T.px(12)
  -- what shares its timer
  local g = timerGroup(e)
  if g then
    local sh = shares
    if sh.stamp ~= stamp or sh.key ~= e.key then
      sh.stamp, sh.key = stamp, e.key
      local others = {}
      for _, o in ipairs(book) do
        if o.key ~= e.key and timerGroup(o) == g then others[#others + 1] = o.name end
      end
      table.sort(others)
      sh.line = #others > 0 and ("Shares its timer with " .. table.concat(others, ", ")) or nil
    end
    if sh.line then
      T.font(17)
      T.draw(px, dy, T.fit(sh.line, w), C.dim)
      T.unfont()
      dy = dy + T.px(30)
    end
  end
  -- the description (a combat ability's: the game's spell display text)
  local extended = e.kind == "disc" and API.settings.Option("show_extended_spell_data")
  if detailText.key ~= e.key or detailText.extended ~= extended then
    local raw = e.description or ""
    if e.kind == "disc" and e.spell > 0 then
      local _, text = API.spells.Details(e.spell)
      raw = text or ""
    end
    if raw == "" then raw = "No description." end
    detailText = { key = e.key, extended = extended, text = raw }
  end
  T.font(18)
  TB.draw(detailText.text, px, dy, x1 - T.px(14), y1 - T.px(14), desc)
  T.unfont()
end

-- ---------------------------------------------------------------- the Abilities page
-- The Abilities list's rows (made once: W.list is given the same functions each frame), reading `av`, filled each
-- frame.
local av = {}
local function abilityRow(i, rx0, ry0, rx1, ry1)
  local rows, rowH, cKind, cTimer, cReuse, cReady = av.rows, av.rowH, av.cKind, av.cTimer, av.cReuse, av.cReady
  local e = rows[i]
  local is = T.px(rowH) - T.px(12)
  icon(e, rx0 + T.px(10), ry0 + T.px(6), is)
  local nx = rx0 + is + T.px(24)
  local name = e.name .. (e.maxRank > 1 and (" " .. e.rank) or "")
  T.font(20)
  T.textIn(nx, ry0, cKind - T.px(34), ry1, T.fit(name, cKind - nx - T.px(40)), C.text, 0)
  if e.favorite then T.textIn(cKind - T.px(30), ry0, cKind - T.px(8), ry1, "*", C.gold, 0.5) end
  T.unfont()
  T.font(17)
  T.textIn(cKind, ry0, cTimer - T.px(8), ry1, KIND_SHORT[e.kind] or "", C.dim, 0)
  T.textIn(cTimer, ry0, cReuse - T.px(8), ry1, T.fit(timerLabel(e), cReuse - cTimer - T.px(12)), C.dim, 0)
  T.textIn(cReuse, ry0, cReady - T.px(8), ry1, seconds(e.reuse), C.dim, 0)
  T.textIn(cReady, ry0, rx1 - T.px(36), ry1, e.ready and "Ready" or seconds(e.remaining), e.ready and C.good or C.cast, 0)
  T.unfont()
  if onAutoskill(e.key) then
    ui.DrawCircleFilled(rx1 - T.px(22), (ry0 + ry1) / 2, T.px(6), C.accent[1], C.accent[2], C.accent[3], 1)
  end
end
local function abilityPress(i)
  if AS.settled(NAME) then use(av.rows[i]) end
end

local function drawAbilities(x0, y0, x1, y1, cw, wx, wy)
  local rows = shownRows()
  local gap, fh = T.px(10), T.px(76)
  local multi = multiclass()
  local n = multi and 9 or 8
  local fw = (cw - (n - 1) * gap) / n
  ui.SetCursorPos(x0 - wx, y0 - wy)
  local changed = false
  if F.button("##absearch", "Search", G.search ~= "" and G.search or "Any name", fw, fh, G.search ~= "") then
    K.open(kb, "Find an ability by name or description", G.search, 48)
  end
  if F.button("##abkind", "Kind", F.labelOf(KIND_CHOICES, G.kind), fw, fh, G.kind ~= "all") then
    G.kind, changed = F.nextOf(KIND_CHOICES, G.kind), true
  end
  if F.button("##abready", "Ready", F.labelOf(ONOFF_READY, G.ready), fw, fh, G.ready) then
    G.ready, changed = not G.ready, true
  end
  if F.button("##abfav", "Favorites", F.labelOf(ONOFF_FAV, G.favorites), fw, fh, G.favorites) then
    G.favorites, changed = not G.favorites, true
  end
  if F.button("##abauto", "Autoskill", F.labelOf(ONOFF_AUTO, G.auto), fw, fh, G.auto) then
    G.auto, changed = not G.auto, true
  end
  if multi then
    local choices = classChoices()
    if F.button("##abclass", "Class", F.labelOf(choices, G.class), fw, fh, G.class ~= 0) then
      G.class, changed = F.nextOf(choices, G.class), true
    end
  end
  if F.button("##absort", "Sort", F.labelOf(SORTS, G.sort), fw, fh) then G.sort, changed = F.nextOf(SORTS, G.sort), true end
  if F.button("##aborder", "Order", G.desc and "Descending" or "Ascending", fw, fh) then G.desc, changed = not G.desc, true end
  if F.button("##abclear", "Clear", filtersOn() and "Every filter" or "None on", fw, fh) and filtersOn() then
    G.search, G.kind, G.ready, G.favorites, G.auto, G.class = "", "all", false, false, false, 0
    changed = true
  end
  if changed then
    list.offset = 0
    rows = shownRows()
  end
  local top = y0 + fh + T.px(16)
  local listX1 = x1 - T.px(560)
  local listW = listX1 - x0
  if kb.open then
    if K.draw(kb, pad, x0, top, math.min(listW, T.px(1000))) == "ok" then
      G.search = F.trim(kb.text)
      list.offset, list.focusNext = 0, 1
    end
    return
  end
  local cKind, cTimer, cReuse, cReady = listX1 - T.px(560), listX1 - T.px(440), listX1 - T.px(250), listX1 - T.px(140)
  T.font(18)
  T.draw(x0 + T.px(84), top, "ABILITY", C.dim)
  T.draw(cKind, top, "KIND", C.dim)
  T.draw(cTimer, top, "TIMER", C.dim)
  T.draw(cReuse, top, "REUSE", C.dim)
  T.draw(cReady, top, "READY", C.dim)
  T.unfont()
  top = top + T.px(34)
  ui.SetCursorPos(x0 - wx, top - wy)
  local rowH = 58
  local visible = math.max(1, math.floor((y1 - top + T.px(10)) / T.px(rowH + 10)))
  if #rows == 0 then
    T.font(20)
    T.draw(x0 + T.px(10), top + T.px(10), #book == 0 and "You have no abilities to activate yet." or "No abilities match. Clear shows them all.", C.dim)
    T.unfont()
  end
  list.shown = visible
  av.rows, av.rowH, av.cKind, av.cTimer, av.cReuse, av.cReady = rows, rowH, cKind, cTimer, cReuse, cReady
  local focusedRow = W.list("abook", list, #rows, visible, rowH, listW, abilityRow, abilityPress)
  local e = focusedRow and rows[focusedRow] or nil
  if e then
    list.selected = focusedRow
    if W.pressed("x") and not AS.start(e.name, function() return API.cursor.PickUp(SCREEN, e.key) end, NAME) then
      say(e.name .. " makes no hot button.")
    end
    if W.pressed("y") then toggleFavorite(e) end
    if W.pressed("rt") then toggleAutoskill(e) end
  end
  list.focused = e
  details(e, listX1 + T.px(24), y0 + fh + T.px(16), x1, y1 - T.px(36))
end

-- ---------------------------------------------------------------- the Autoskill page
-- An entry's conditions in a line.
local summaries, summariesAt = {}, -1
local function summary(r, e)
  if summariesAt ~= stamp then summaries, summariesAt = {}, stamp end
  local kept = summaries[r]
  if kept then return kept end
  local when = (e and not e.beneficial) and "fighting" or (r.when or "fighting")
  local parts = { WHEN[when] }
  if r.keepBuff and e and e.buff then parts[#parts + 1] = "when its buff is off" end
  if r.endurance > 0 then parts[#parts + 1] = "endurance " .. r.endurance .. "%+" end
  if r.mana > 0 then parts[#parts + 1] = "mana " .. r.mana .. "%+" end
  if r.selfHp > 0 then parts[#parts + 1] = "you under " .. r.selfHp .. "%" end
  if r.targetHp > 0 then parts[#parts + 1] = "target under " .. r.targetHp .. "%" end
  if r.targetHpAbove > 0 then parts[#parts + 1] = "target over " .. r.targetHpAbove .. "%" end
  kept = table.concat(parts, ", ")
  summaries[r] = kept
  return kept
end

-- The condition rows of the entry being set: { label, value text, step(dir) }; a change is saved at once.
local function conditionRows(r, e)
  local rows = {}
  local function save()
    API.abilities.AutoskillRule(r.key, r.endurance, r.mana, r.targetHp, r.targetHpAbove, r.selfHp, r.when or "fighting",
      r.keepBuff == true)
    lastRead = -1
  end
  if e and e.beneficial then
    local when = r.when or "fighting"
    rows[#rows + 1] = { "Use it", WHEN[when], function(dir)
      local at = 1
      for i, k in ipairs(WHEN_ORDER) do if k == when then at = i end end
      r.when = WHEN_ORDER[(at - 1 + dir) % #WHEN_ORDER + 1]
      save()
    end }
  else
    rows[#rows + 1] = { "Use it", "While you fight (it is not beneficial)" }
  end
  if e and e.buff then
    rows[#rows + 1] = { "Only when its buff has worn off", r.keepBuff and "Yes" or "No", function()
      r.keepBuff = not r.keepBuff
      save()
    end }
  end
  local function percent(label, field, fmt, none)
    rows[#rows + 1] = { label, r[field] == 0 and none or string.format(fmt, r[field]), function(dir)
      r[field] = math.max(0, math.min(100, r[field] + 5 * dir))
      save()
    end }
  end
  percent("Endurance at least", "endurance", "%d%%", "Any")
  percent("Mana at least", "mana", "%d%%", "Any")
  percent("Your health below", "selfHp", "%d%%", "Any")
  percent("Target health below", "targetHp", "%d%%", "Any")
  percent("Target health above", "targetHpAbove", "%d%%", "No minimum")
  return rows
end

local function drawConditions(x0, y0, x1, y1, cw, wx, wy)
  local i, r = onAutoskill(editing)
  if not r then
    editing = nil
    autoList.focusNext = 1
    return
  end
  local e = byKey[r.key]
  T.font(24)
  local _, th = ui.CalcTextSize("Ag")
  T.draw(x0, y0, T.fit(i .. ". " .. (e and e.name or r.key), cw), C.text)
  T.unfont()
  T.font(18)
  T.draw(x0, y0 + th + T.px(4), "Left / right change a condition; it is saved at once.", C.dim)
  T.unfont()
  local top = y0 + th + T.px(44)
  ui.SetCursorPos(x0 - wx, top - wy)
  local rows = conditionRows(r, e)
  local w = math.min(cw, T.px(1100))
  W.list("abcond", condList, #rows, #rows, 56, w, function(k, rx0, ry0, rx1, ry1, focused)
    local row = rows[k]
    T.font(20)
    T.textIn(rx0 + T.px(18), ry0, rx0 + w * 0.5, ry1, row[1], C.text, 0)
    local vx1 = rx1 - T.px(18)
    local midY = (ry0 + ry1) / 2
    if row[3] then
      T.triangle("right", vx1 - T.px(6), midY, T.px(7), focused and C.accent or C.dim, 1)
      vx1 = vx1 - T.px(26)
    end
    local tw = T.textIn(rx0 + w * 0.5, ry0, vx1, ry1, row[2], row[3] and C.text or C.dim, 1)
    if row[3] then T.triangle("left", vx1 - tw - T.px(16), midY, T.px(7), focused and C.accent or C.dim, 1) end
    T.unfont()
    if focused and row[3] then
      if pad.menuPressed("left") then row[3](-1) end
      if pad.menuPressed("right") then row[3](1) end
    end
  end, function(k)
    local row = rows[k]
    if row[3] then row[3](1) end
  end)
end

-- The Autoskill list's rows (made once), reading `autoV`, filled each frame.
local autoV = {}
local function autoRow(k, rx0, ry0, rx1, ry1)
  local entries, rowH, cw = autoV.entries, autoV.rowH, autoV.cw
  local r = entries[k]
  local e = byKey[r.key]
  T.font(20)
  T.textIn(rx0 + T.px(14), ry0, rx0 + T.px(54), ry1, tostring(k), C.dim, 0.5)
  T.unfont()
  local is = T.px(rowH) - T.px(14)
  if e then icon(e, rx0 + T.px(60), ry0 + T.px(7), is) end
  local nx = rx0 + T.px(70) + is
  T.font(20)
  T.textIn(nx, ry0, rx0 + cw * 0.45, ry1, T.fit(e and e.name or (r.key .. " (not available now)"), rx0 + cw * 0.45 - nx - T.px(10)),
    e and C.text or C.faint, 0)
  T.unfont()
  T.font(17)
  T.textIn(rx0 + cw * 0.45, ry0, rx1 - T.px(20), ry1, T.fit(summary(r, e), rx1 - rx0 - cw * 0.45 - T.px(30)), C.dim, 0)
  T.unfont()
end
local function autoPress(k)
  local r = autoV.entries[k]
  if r then
    editing = r.key
    condList.offset, condList.focusNext = 0, 1
  end
end

local AUTO_ABOUT = "While it is on, autoskill uses the first ready ability of the list, one at a time, while you fight "
  .. "(auto attack on an NPC in melee range). A beneficial one can be set to any time or out of combat."

local function drawAutoskill(x0, y0, x1, y1, cw, wx, wy)
  local a = st.autoskill
  if editing then
    drawConditions(x0, y0, x1, y1, cw, wx, wy)
    return
  end
  -- the switch, and what it does
  local bh = T.px(76)
  ui.SetCursorPos(x0 - wx, y0 - wy)
  local label = not a.allowed and "Not allowed here" or (a.on and (a.held and "On (held by a script)" or "On") or "Off")
  if T.button("##abswitch", "Autoskill: " .. label, T.px(420), bh, { primary = a.on, disabled = not a.allowed,
      sub = a.allowed and "A turns it on or off (/abilitybook auto)" or "This server turned autoskill off" }, pad) then
    API.abilities.AutoskillEnable(not a.on)
    lastRead = -1
  end
  T.font(18)
  ui.PushTextWrapPos(x1)
  ui.SetCursorPos(x0 + T.px(440) - wx, y0 + T.px(6) - wy)
  ui.PushStyleColor(ui.Col.Text, C.dim[1], C.dim[2], C.dim[3], 1)
  ui.TextWrapped(AUTO_ABOUT)
  ui.PopStyleColor(1)
  ui.PopTextWrapPos()
  T.unfont()
  local top = y0 + bh + T.px(20)
  ui.SetCursorPos(x0 - wx, top - wy)
  local entries = a.list
  local rowH = 64
  local visible = math.max(1, math.floor((y1 - top + T.px(10)) / T.px(rowH + 10)))
  if #entries == 0 then
    T.font(20)
    T.draw(x0 + T.px(10), top + T.px(10), "The list is empty: RT on an ability on the Abilities page adds it.", C.dim)
    T.unfont()
  end
  autoList.shown = visible
  autoV.entries, autoV.rowH, autoV.cw = entries, rowH, cw
  local focusedRow = W.list("abauto", autoList, #entries, visible, rowH, cw, autoRow, autoPress)
  local r = focusedRow and entries[focusedRow]
  if r then
    if W.pressed("x") and focusedRow > 1 then
      API.abilities.AutoskillMove(r.key, -1)
      autoList.focusNext = math.max(1, focusedRow - 1 - autoList.offset)
      lastRead = -1
    end
    if W.pressed("y") and focusedRow < #entries then
      API.abilities.AutoskillMove(r.key, 1)
      autoList.focusNext = math.min(visible, focusedRow + 1 - autoList.offset)
      lastRead = -1
    end
    if W.pressed("rt") then
      API.abilities.Autoskill(r.key, false)
      lastRead = -1
    end
  end
end

-- ---------------------------------------------------------------- the window
local HINTS_LIST = { { "a", "Use" }, { "x", "Assign to slot" }, { "y", "Favorite" }, { "rt", "Autoskill" },
  { "lb", "Page" }, { "rb", "Page" }, { "b", "Close" } }
local HINTS_AUTO = { { "a", "Conditions" }, { "x", "Earlier" }, { "y", "Later" }, { "rt", "Remove" },
  { "lb", "Page" }, { "rb", "Page" }, { "b", "Close" } }
local HINTS_COND = { { "left", "Less" }, { "right", "More" }, { "a", "Change" }, { "b", "Back" } }
local WINDOW_OPTS = { w = 1700, h = 960, title = NAME }

local drawnFrame = -10
ui.window(NAME, function()
  if not W.shown(SCREEN) then
    kb.open, editing = false, nil
    return
  end
  local frame = ui.GetFrameCount()
  local appearing = frame - drawnFrame > 1
  drawnFrame = frame
  refresh(appearing)
  if appearing then
    list.focusNext, autoList.focusNext = 1, 1
    -- testing: test.abilitybook.page=autoskill in ui/settings/gamepad.txt opens it on that page
    if ui.GetSetting("test.abilitybook.page") == "autoskill" then G.page = 2 end
  end
  local a = st.autoskill
  WINDOW_OPTS.subtitle = PAGES[G.page] .. "   -   Autoskill " .. (not a.allowed and "not allowed here" or (a.on and "on" or "off"))
  if kb.open then WINDOW_OPTS.hints = K.HINTS
  elseif G.page == 1 then
    local e = list.focused
    HINTS_LIST[3][2] = (e and e.favorite) and "Unfavorite" or "Favorite"
    HINTS_LIST[4][2] = (e and onAutoskill(e.key)) and "Off autoskill" or "To autoskill"
    WINDOW_OPTS.hints = HINTS_LIST
  elseif editing then WINDOW_OPTS.hints = HINTS_COND
  else WINDOW_OPTS.hints = HINTS_AUTO end
  if W.begin(NAME, WINDOW_OPTS) then
    local x0, y0, x1, y1, cw = W.area()
    local wx, wy = ui.GetWindowPos()
    if not kb.open and not editing then
      if W.pressed("lb") or W.pressed("rb") then
        G.page = G.page == 1 and 2 or 1
        list.focusNext, autoList.focusNext = 1, 1
      end
    end
    if G.page == 1 then
      drawAbilities(x0, y0, x1, y1, cw, wx, wy)
    else
      drawAutoskill(x0, y0, x1, y1, cw, wx, wy)
    end
    if message and ui.GetTime() - messageAt < 3 then
      T.font(19)
      T.textIn(x0, y1 - T.px(30), x1, y1, T.fit(message, cw), C.endurance, 0)
      T.unfont()
    end
  end
  local close = W.back(W.finish(), nil, kb, G.page == 1 and list or autoList)
  if close and editing then
    editing, close = nil, false
    autoList.focusNext = 1
  end
  if close then API.windows.Show(SCREEN, false) end
end)
