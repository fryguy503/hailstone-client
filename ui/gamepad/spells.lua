-- Spells (gamepad pack):
--   Spell gems (CastSpellWnd)   a column of the twelve gems on the right edge of the HUD: icon, cool-down and
--                               fade as the stock gems draw them; a click casts (the pad casts from the cross
--                               hotbar or the CAST keys)
--   Spell book (SpellBookWnd)   the book's two pages and the gems side by side. A on a spell takes it (the book's
--                               own click: sitting or mounted), then A on a gem memorizes it there;
--                               X on a gem forgets its spell, X on a spell picks it up to move in the book and
--                               X on another slot swaps the two (the stock book's right click); RS deletes a spell
--                               after a question (hs.SpellBookDelete); Y on a spell or a gem opens its Spell Info
--                               (hs.ShowSpell, as the book's Alt + click and a gem's held right button do); LB on a
--                               memorized gem puts it on a hot button (the slot picker, lib/assign.lua), elsewhere
--                               LB / RB turn the pages. B closes the book.
--   Find (LT in the book)       the whole book as one list: search (the on-screen keys), category, level, kind,
--                               memorized, sort; the focused spell's details (hs.SpellDetails) at the right. A
--                               memorizes it into a gem picked from a list, X moves it, RS deletes it, Y opens its
--                               Spell Info.
--   Spell sets (RT in the book) the character's sets as cards: A loads one onto the gems, X edits it; New set and
--                               From gems make one. The editor puts spells from the whole book into the set's
--                               twelve slots without memorizing anything; Y saves, B steps back.
-- The book and gems are clicks on the stock windows' children, so memorizing, scribing and casting follow the game;
-- the sets are hs.SpellSets and friends (src/app/lua_ui_spellbook.cpp).
local API = hs.UI
local T = dofile("lib/theme.lua")
local pad = dofile("lib/pad.lua")
local W = dofile("lib/window.lua")
local K = dofile("lib/keyboard.lua")
local F = dofile("lib/finder.lua")
local TB = dofile("lib/textbox.lua")
local AS = dofile("lib/assign.lua")
local C = T.C

local GEMS = "CastSpellWnd"
local BOOK = "SpellBookWnd"
local GEM_IDS, gemInfo = {}, {} -- each gem's child, and the record hs.GemInfo fills for it
for g = 0, 11 do
  GEM_IDS[g] = "CSPW_Spell" .. g
  gemInfo[g] = {}
end
local tintEdge = { 1, 1, 1, 1 } -- a gem's tint, as its edge's colour

-- One gem at x0, y0 (size): its holder, icon, cool-down (hs.GemInfo: the gem's art, tint, cool-down and tooltip).
-- filled: gemInfo[g] was filled this frame (the HUD column's count asked it before the gems had a place),
-- so only the cool-down's top is asked, and only while it cools down.
local function drawGem(g, x0, y0, size, alpha, filled)
  local x1, y1 = x0 + size, y0 + size
  local r = T.px(10)
  local info
  if filled then
    info = gemInfo[g]
    info.top = info.overlay and API.spells.GemOverlay(GEMS, GEM_IDS[g], y0, y1, info.overlay) or nil
  else
    info = API.spells.GemInfo(GEMS, GEM_IDS[g], gemInfo[g], y0, y1)
  end
  local tex = info.tex
  local has = type(tex) == "userdata"
  T.rect(x0, y0, x1, y1, has and C.raised or C.sunken, alpha, r)
  if has then
    local tr, ia = info.tintR, info.tintA
    if tr then
      tintEdge[1], tintEdge[2], tintEdge[3] = tr, info.tintG, info.tintB
      T.outline(x0, y0, x1, y1, tintEdge, 0.9 * (alpha or 1), r, T.px(3))
    end
    local m = math.floor(size * 0.1)
    T.icon(tex, info.u0, info.v0, info.u1, info.v1, x0 + m, y0 + m, x1 - m, y1 - m, (ia or 1) * (alpha or 1))
    local top = info.top
    if top then ui.DrawRectFilled(x0, top, x1, y1, info.coolR, info.coolG, info.coolB, info.coolA or 0.6, r) end
  else
    T.font(14)
    T.textIn(x0, y0, x1, y1, tostring(g + 1), C.faint, 0.5)
    T.unfont()
  end
  T.outline(x0, y0, x1, y1, C.edge, alpha, r)
end

-- A gem's name for the slot picker: its tooltip's first line (the spell), else its number.
local function gemLabel(g)
  local tip = gemInfo[g].tooltip
  local first = type(tip) == "string" and tip:match("^[^\n]+") or nil
  return first or ("Gem " .. (g + 1))
end

local function gemTooltip(g)
  local info = gemInfo[g]
  local tip = info.tooltip
  if tip and tip ~= "" then
    local left = info.left or 0
    ui.SetTooltip(left > 0 and (tip .. "\nRecast in " .. T.duration(math.ceil(left / 1000))) or tip)
  end
end

-- ---------------------------------------------------------------- the HUD's gem column
local hudGems = {} -- the gems the column shows this frame

ui.window("HUD Spell Gems", function()
  if not W.shown(GEMS) then return end
  T.frame()
  T.resetFonts()
  local size, gap = T.px(46), T.px(6)
  -- any spell memorized, and the gems the character may use (CanUseMemorizedSpellSlot: 8, then the SPA 326 slots;
  -- the stock window hides the rest)
  local any, count = false, 0
  for g = 0, 11 do
    local info = API.spells.GemInfo(GEMS, GEM_IDS[g], gemInfo[g])
    if type(info.tex) == "userdata" then any = true end
    if info.shown ~= false then
      count = count + 1
      hudGems[count] = g
    end
  end
  if not any then return end -- no spells memorized (a melee class): no column
  local h = count * size + (count - 1) * gap + T.px(20)
  local w = size + T.px(20)
  -- under the minimap and its clock (hud.lua: 20 + 352 design px), on the right edge
  ui.SetNextWindowPos(T.W - w - T.px(16), math.min(T.px(380), T.H - h - T.px(16)), ui.Cond.Always)
  ui.SetNextWindowSize(w, h, ui.Cond.Always)
  ui.PushStyleVar(ui.StyleVar.WindowPadding, 0, 0)
  ui.PushStyleVar(ui.StyleVar.WindowBorderSize, 0)
  local flags = ui.WindowFlags.NoDecoration | ui.WindowFlags.NoBackground | ui.WindowFlags.NoSavedSettings
      | ui.WindowFlags.NoMove | ui.WindowFlags.NoFocusOnAppearing | ui.WindowFlags.NoBringToFrontOnFocus | W.NoNav
  if ui.Begin("HUD Spell Gems", nil, flags) then
    local wx, wy = ui.GetWindowPos()
    T.panel(wx, wy, wx + w, wy + h, 0.7, T.px(16))
    for k = 1, count do
      local g = hudGems[k]
      local x0, y0 = wx + T.px(10), wy + T.px(10) + (k - 1) * (size + gap)
      ui.SetCursorPos(x0 - wx, y0 - wy)
      ui.PushID(g)
      local clicked = ui.InvisibleButton("##gem", size, size)
      local hovered = ui.IsItemHovered()
      ui.PopID()
      drawGem(g, x0, y0, size, nil, true)
      if hovered then
        T.outline(x0, y0, x0 + size, y0 + size, C.accent, 1, T.px(10), T.px(2))
        gemTooltip(g)
        if ui.IsMouseClicked(ui.Mouse.Right) then API.spells.GemClick(GEM_IDS[g], "right") end
      end
      if clicked then API.spells.GemClick(GEM_IDS[g], "left") end
    end
  end
  ui.End()
  ui.PopStyleVar(2)
end)

-- ---------------------------------------------------------------- the spell book
-- The pad's left / right between the gems and the pages, and between the pages, are made here: ImGui's navigation
-- does not cross from the gems to the pages. { gem = g } or { spell = m } (and the sets' { card = k }, { new = 1 },
-- the editor's { slot = k }, { espell = i }): focused next frame.
local jump = nil
local bookFocus = nil -- the page row focused last frame: { name, slot } (the hints), nil on a gem
local gemFocus = nil -- the memorized gem focused (0-based; the hints and LB), nil off them or on an empty one
local function jumpHere(kind, i)
  if jump and jump[kind] == i then
    ui.SetKeyboardFocusHere()
    pad.showCursor()
    jump = nil
  end
end

-- ---------------------------------------------------------------- spell sets
-- The book's RT page: the game's spell sets (hotbuttons.ini [SpellLoadouts], /memspellset) as cards, A loads one, X
-- edits it. The editor (Hailstone's own: hs.SaveSpellSet(name, spells) / hs.EditSpellSet) puts spells into a set's
-- twelve slots without memorizing them: A on a spell then A on a slot (or A on an empty slot, then the spell),
-- X empties a slot, A on a full slot then on another swaps the two; Y saves.
local SLOTS = 12
local view = "book"     -- "book", "sets" or "edit"
local ed = nil          -- the set being edited: { n (nil: new), name, spells, saved, held = { id } / { slot }, target }
local state = {}        -- the question (W.confirm)
local kb = K.new()
local kbFor = nil       -- what the keys are typing: "search" (the Find page) or nil (a set's name)
local flash = nil       -- { text, until }: the sets page's last word
local book, bookRead = {}, -1
local byId = {}
local edPage = 0
local lastDrawn = -1
local testView = nil    -- the last test.book.view applied

local bookStamp = 0 -- counts the reads that changed the book: the Find page's list is kept until it (or a filter) changes

-- Whether a read of the book holds what the last one did (the same spells in the same slots and gems).
local function sameBook(a, b)
  if #a ~= #b then return false end
  local bySlot = {}
  for _, e in ipairs(b) do bySlot[e.slot] = e end
  for _, x in ipairs(a) do
    local y = bySlot[x.slot]
    if not y or y.id ~= x.id or y.gem ~= x.gem or y.level ~= x.level or y.name ~= x.name
        or y.deletable ~= x.deletable then return false end
  end
  return true
end

local function refreshBook(force)
  if not force and ui.GetTime() - bookRead < 0.25 then return end
  bookRead = ui.GetTime()
  local read = API.spells.Book() or {}
  if sameBook(read, book) then return end -- nothing changed: the sorted book and the lists made from it are kept
  book, byId = read, {}
  bookStamp = bookStamp + 1
  for _, e in ipairs(book) do
    byId[e.id] = e
    e._lname = (e.name or ""):lower()
  end
  table.sort(book, function(a, b)
    if a.level ~= b.level then return a.level < b.level end
    return a._lname < b._lname
  end)
end

local function copySpells(t)
  local c = {}
  for k = 1, SLOTS do c[k] = (t and t[k]) or -1 end
  return c
end

-- A set memorizes a spell once (MemorizeSet keeps the later gem): placed in slot k it leaves any other.
local function putSpell(spells, k, id)
  for j = 1, SLOTS do
    if j ~= k and spells[j] == id then spells[j] = -1 end
  end
  spells[k] = id
end

local function spellName(id)
  local e = byId[id]
  return e and e.name or ("Spell " .. id .. " (not in your book)")
end

local function iconOf(id)
  local e = byId[id]
  if not e then return nil end
  return API.spells.Icon(e.icon)
end

local function openEditor(n, set, fromGems)
  local st = API.spells.BookState() or {}
  local spells = set and copySpells(set.spells) or copySpells(fromGems and st.gems or nil)
  ed = { n = n, name = set and set.name or "", spells = spells }
  ed.saved = { name = ed.name, spells = copySpells(spells) }
  view, edPage = "edit", 0
  kbFor = nil
  if n == nil then K.open(kb, "Name the new spell set", "", 24, true) else jump = { slot = 1 } end
end

local function dirty()
  if not ed then return false end
  if ed.name ~= ed.saved.name then return true end
  for k = 1, SLOTS do
    if ed.spells[k] ~= ed.saved.spells[k] then return true end
  end
  return false
end

local function trim(t) return (t or ""):match("^%s*(.-)%s*$") end

-- What saving would do: canSave, the set it replaces (another of that name), whether a new one has room.
local function saveCheck(sets)
  local name = trim(ed.name)
  local clash, free = nil, false
  for n, set in ipairs(sets) do
    if not set.inUse then free = true
    elseif n ~= ed.n and set.name:lower() == name:lower() then clash = set.name end
  end
  return name ~= "" and (ed.n ~= nil or clash ~= nil or free), clash, free
end

local function save(sets)
  if not saveCheck(sets) then return end
  local name = trim(ed.name)
  local at
  if ed.n then at = API.spells.EditSet(ed.n, name, ed.spells) else at = API.spells.SaveSet(name, ed.spells) end
  if at then
    flash = { "Saved " .. name, ui.GetTime() + 3 }
    ed, view = nil, "sets"
    jump = { card = at }
  end
end

-- A row of a set's spell icons from x0, y0, `size` each.
local function setIcons(spells, x0, y0, size, gap)
  for k = 1, SLOTS do
    local ix = x0 + (k - 1) * (size + gap)
    local id = spells[k] or -1
    T.rect(ix, y0, ix + size, y0 + size, id ~= -1 and C.raised or C.sunken, 1, T.px(6))
    if id ~= -1 then
      local tex, u0, v0, u1, v1 = iconOf(id)
      if tex then
        T.icon(tex, u0, v0, u1, v1, ix + 2, y0 + 2, ix + size - 2, y0 + size - 2)
      else
        T.textIn(ix, y0, ix + size, y0 + size, "?", C.bad, 0.5)
      end
    end
  end
end

local function drawSets(x0, y0, x1, y1, wx, wy)
  if W.pressed("rt") then view = "book" end -- (back to the pages, as RT came here)
  local sets = API.spells.Sets() or {}
  local used = {}
  for n, set in ipairs(sets) do
    if set.inUse then used[#used + 1] = n end
  end
  local full = #used >= #sets and #sets > 0
  ui.SetCursorPos(x0 - wx, y0 - wy)
  jumpHere("new", 1)
  if T.button("##newset", "New set", T.px(300), T.px(64), { primary = not full, disabled = full }, pad) then
    openEditor(nil, nil, false)
  end
  ui.SameLine(0, T.px(16))
  if T.button("##gemset", "From gems", T.px(300), T.px(64), { disabled = full }, pad) then openEditor(nil, nil, true) end
  T.font(20)
  local note, col = string.format("%d of 10 sets", #used), C.dim
  if flash and ui.GetTime() < flash[2] then note, col = flash[1], C.good else flash = nil end
  T.textIn(x0 + T.px(640), y0, x1, y0 + T.px(64), note, col, 1)
  T.unfont()
  local cy0 = y0 + T.px(84)
  if #used == 0 then
    T.font(22)
    T.draw(x0, cy0, "No spell sets yet. New set starts an empty one; From gems saves the spells on your gems.", C.dim)
    T.unfont()
    return
  end
  local gap = T.px(14)
  local cardW = (x1 - x0 - gap) / 2
  local cardH = math.min(T.px(132), (y1 - cy0 - 4 * gap) / 5)
  T.font(22)
  local _, th = ui.CalcTextSize("Ag") -- (once for the cards, in their font)
  T.unfont()
  for k, n in ipairs(used) do
    local set = sets[n]
    local col2, row = (k - 1) % 2, (k - 1) // 2
    local cx0, ry0 = x0 + col2 * (cardW + gap), cy0 + row * (cardH + gap)
    ui.SetCursorPos(cx0 - wx, ry0 - wy)
    ui.PushID("set" .. n)
    jumpHere("card", n)
    local clicked = T.settle(ui.InvisibleButton("##card", cardW, cardH, ui.ButtonFlags.EnableNav), pad)
    if pad.yActivated(clicked) then clicked = false end
    local focused = pad.focused()
    local rightClicked = ui.IsItemClicked(ui.Mouse.Right)
    ui.PopID()
    local r = T.px(12)
    T.rect(cx0, ry0, cx0 + cardW, ry0 + cardH, C.raised, focused and 1 or 0.8, r)
    T.font(22)
    T.draw(cx0 + T.px(16), ry0 + T.px(12), T.fit(set.name, cardW - T.px(32)), C.text)
    T.unfont()
    local isz = math.min(T.px(48), (cardW - T.px(32) - 11 * T.px(6)) / 12)
    setIcons(set.spells, cx0 + T.px(16), ry0 + T.px(20) + th, isz, T.px(6))
    if focused then
      T.focusRing(cx0, ry0, cx0 + cardW, ry0 + cardH, r)
      if W.pressed("x") then openEditor(n, set, false) end
    end
    if rightClicked then openEditor(n, set, false) end
    if clicked and view == "sets" then
      API.spells.MemorizeSet(n)
      view = "book" -- to watch the gems fill
    end
  end
end

local function drawEditor(x0, y0, x1, y1, wx, wy)
  local sets = API.spells.Sets() or {}
  local st = API.spells.BookState() or {}
  local usable = st.usableGems or 8
  refreshBook()
  local L = T.px(440)
  -- the name
  ui.SetCursorPos(x0 - wx, y0 - wy)
  local shown = trim(ed.name) ~= "" and ed.name or "(no name yet)"
  if T.button("##edname", shown, L, T.px(76), { sub = "Set name: A to type it", align = 0 }, pad) then
    kbFor = nil
    K.open(kb, "Spell set name", ed.name, 24, true)
  end
  -- the twelve slots, four by three
  local gap = T.px(12)
  local size = (L - 3 * gap) / 4
  local gy = y0 + T.px(76) + T.px(16)
  for k = 1, SLOTS do
    local col, row = (k - 1) % 4, (k - 1) // 4
    local sx0, sy0 = x0 + col * (size + gap), gy + row * (size + gap)
    ui.SetCursorPos(sx0 - wx, sy0 - wy)
    ui.PushID("slot" .. k)
    jumpHere("slot", k)
    local clicked = T.settle(ui.InvisibleButton("##slot", size, size, ui.ButtonFlags.EnableNav), pad)
    if pad.yActivated(clicked) then clicked = false end
    local focused = pad.focused()
    local rightClicked = ui.IsItemClicked(ui.Mouse.Right)
    ui.PopID()
    local id = ed.spells[k]
    local canUse = k <= usable
    local r = T.px(10)
    T.rect(sx0, sy0, sx0 + size, sy0 + size, id ~= -1 and C.raised or C.sunken, canUse and 1 or 0.45, r)
    if id ~= -1 then
      local tex, u0, v0, u1, v1 = iconOf(id)
      local m = math.floor(size * 0.1)
      if tex then
        T.icon(tex, u0, v0, u1, v1, sx0 + m, sy0 + m, sx0 + size - m, sy0 + size - m,
          (ed.held and ed.held.slot == k) and 0.35 or (canUse and 1 or 0.5))
      else
        T.textIn(sx0, sy0, sx0 + size, sy0 + size, "?", C.bad, 0.5)
      end
      T.font(14)
      T.draw(sx0 + T.px(6), sy0 + T.px(4), tostring(k), C.text)
      T.unfont()
    else
      T.font(18)
      T.textIn(sx0, sy0, sx0 + size, sy0 + size, canUse and tostring(k) or "-", C.faint, 0.5)
      T.unfont()
    end
    T.outline(sx0, sy0, sx0 + size, sy0 + size, C.edge, 1, r)
    if ed.target == k then T.outline(sx0 + 1, sy0 + 1, sx0 + size - 1, sy0 + size - 1, C.endurance, 1, r, T.px(3)) end
    if focused then
      T.focusRing(sx0, sy0, sx0 + size, sy0 + size, r)
      ed.focus = { slot = k }
      if W.pressed("x") then
        ed.spells[k] = -1
        if ed.held and ed.held.slot == k then ed.held = nil end
      end
      if col == 3 and W.pressed("right") then jump = { espell = edPage * 16 + math.floor(row * 8 / 3) } end
    end
    if rightClicked then ed.spells[k] = -1 end
    if clicked then
      if ed.held and ed.held.id then
        putSpell(ed.spells, k, ed.held.id)
        ed.held = nil
      elseif ed.held and ed.held.slot then
        local from = ed.held.slot
        ed.spells[k], ed.spells[from] = ed.spells[from], ed.spells[k]
        ed.held = nil
      elseif id ~= -1 then
        ed.held = { slot = k }
      else
        ed.target = k -- then a spell for it
        jump = { espell = edPage * 16 }
      end
    end
  end
  -- the buttons under them
  local canSave, clash, free = saveCheck(sets)
  local by = gy + 3 * size + 2 * gap + T.px(20)
  local bw = (L - gap) / 2
  ui.SetCursorPos(x0 - wx, by - wy)
  if T.button("##edsave", clash and "Replace" or "Save", bw, T.px(60), { primary = canSave, disabled = not canSave,
      glyph = "y" }, pad) then
    save(sets)
    return
  end
  ui.SameLine(0, gap)
  if T.button("##edcancel", "Cancel", bw, T.px(60), {}, pad) then
    ed, view = nil, "sets"
    return
  end
  ui.SetCursorPos(x0 - wx, by + T.px(60) + gap - wy)
  if T.button("##edgems", "From gems", bw, T.px(60), {}, pad) then ed.spells = copySpells(st.gems) end
  ui.SameLine(0, gap)
  if T.button("##edclear", "Clear", bw, T.px(60), {}, pad) then ed.spells, ed.held, ed.target = copySpells(nil), nil, nil end
  if ed.n then
    ui.SetCursorPos(x0 - wx, by + 2 * (T.px(60) + gap) - wy)
    if T.button("##eddelete", "Delete set", L, T.px(60), {}, pad) then
      local n, name = ed.n, ed.name
      state.confirm = { "Delete the spell set " .. name .. "?", function()
        API.spells.DeleteSet(n)
        ed, view = nil, "sets"
        jump = { new = 1 }
      end }
    end
  end
  -- what is going on, under the buttons
  local ny = by + 3 * (T.px(60) + gap)
  local note, col = "Nothing is memorized until you load the set.", C.dim
  if ed.held and ed.held.id then
    note, col = "Choose a slot for " .. spellName(ed.held.id), C.accent
  elseif ed.held and ed.held.slot then
    note, col = "Choose a slot to swap gem " .. ed.held.slot .. " with", C.accent
  elseif ed.target then
    note, col = "Choose a spell for gem " .. ed.target, C.accent
  elseif trim(ed.name) == "" then
    note = "Give the set a name to save it."
  elseif clash then
    note, col = "Saving replaces your set " .. clash, C.gold
  elseif not ed.n and not free then
    note, col = "All 10 sets are in use: delete one first.", C.bad
  elseif ed.focus and ed.focus.slot and ed.spells[ed.focus.slot] ~= -1 then
    local k = ed.focus.slot
    note = "Gem " .. k .. ": " .. spellName(ed.spells[k]) .. (k > usable and " (you cannot use this gem yet)" or "")
  end
  T.font(18)
  ui.PushTextWrapPos(x0 + L)
  ui.SetCursorPos(x0 - wx, ny - wy)
  ui.PushStyleColor(ui.Col.Text, col[1], col[2], col[3], 1)
  ui.TextWrapped(note)
  ui.PopStyleColor(1)
  ui.PopTextWrapPos()
  T.unfont()
  -- the book: two columns of eight, every spell scribed by level
  local px0 = x0 + L + T.px(40)
  local pageW = (x1 - px0 - T.px(30)) / 2
  local rowH = (y1 - y0 - T.px(10)) / 8 - T.px(10)
  local pages = math.max(1, (#book + 15) // 16)
  if edPage >= pages then edPage = pages - 1 end
  local inSet = {}
  for k = 1, SLOTS do
    if ed.spells[k] ~= -1 then inSet[ed.spells[k]] = k end
  end
  for page = 0, 1 do
    for i = 0, 7 do
      local m = page * 8 + i
      local e = book[edPage * 16 + m + 1]
      local rx0, ry0 = px0 + page * (pageW + T.px(30)), y0 + i * (rowH + T.px(10))
      ui.SetCursorPos(rx0 - wx, ry0 - wy)
      ui.PushID("espell" .. m)
      jumpHere("espell", edPage * 16 + m)
      local clicked = T.settle(ui.InvisibleButton("##s", pageW, rowH, ui.ButtonFlags.EnableNav), pad)
      if pad.yActivated(clicked) then clicked = false end
      local focused = pad.focused()
      ui.PopID()
      local rx1, ry1 = rx0 + pageW, ry0 + rowH
      T.rect(rx0, ry0, rx1, ry1, e and C.raised or C.sunken, 0.9, T.px(10))
      if e then
        if ed.held and ed.held.id == e.id then T.rect(rx0, ry0, rx1, ry1, C.accent, 0.25, T.px(10)) end
        local is = rowH - T.px(12)
        local tex, u0, v0, u1, v1 = API.spells.Icon(e.icon)
        if tex then T.icon(tex, u0, v0, u1, v1, rx0 + T.px(6), ry0 + T.px(6), rx0 + T.px(6) + is, ry0 + T.px(6) + is) end
        local badge = inSet[e.id]
        local right = badge and T.px(56) or T.px(10)
        T.textIn(rx0 + is + T.px(20), ry0, rx1 - right - T.px(60), ry1, T.fit(e.name, pageW - is - right - T.px(90)), C.text, 0)
        T.font(16)
        T.textIn(rx1 - right - T.px(60), ry0, rx1 - right - T.px(6), ry1, "L" .. e.level, C.dim, 1)
        T.unfont()
        if badge then
          local bx, byy = rx1 - T.px(30), (ry0 + ry1) / 2
          ui.DrawCircleFilled(bx, byy, T.px(16), C.accent[1], C.accent[2], C.accent[3], 1)
          T.font(16)
          T.textIn(bx - T.px(16), byy - T.px(16), bx + T.px(16), byy + T.px(16), tostring(badge), C.onAccent, 0.5)
          T.unfont()
        end
      end
      if focused then
        T.focusRing(rx0, ry0, rx1, ry1, T.px(10))
        ed.focus = { spell = e and e.id }
        local base = edPage * 16
        if page == 0 and W.pressed("left") then jump = { slot = math.min(2, math.floor(i * 3 / 8)) * 4 + 4 } end
        if page == 0 and W.pressed("right") then jump = { espell = base + m + 8 } end
        if page == 1 and W.pressed("left") then jump = { espell = base + m - 8 } end
      end
      if clicked and e then
        if ed.target then
          putSpell(ed.spells, ed.target, e.id)
          jump = { slot = ed.target }
          ed.target, ed.held = nil, nil
        else
          ed.held = { id = e.id }
          local k = nil -- the first empty gem you can use, else gem 1
          for j = 1, math.min(usable, SLOTS) do
            if ed.spells[j] == -1 then k = j break end
          end
          jump = { slot = k or 1 }
        end
      end
    end
  end
  if W.pressed("lb") and edPage > 0 then edPage = edPage - 1 end
  if W.pressed("rb") and edPage < pages - 1 then edPage = edPage + 1 end
  if W.pressed("y") then save(sets) end
end

-- Asks before RS deletes a spell: a memorized spell stays in its gem until forgotten. `slot` is its book slot.
local function askDelete(e)
  if not e or not e.deletable then return end
  local text = "Delete " .. e.name .. " from your spell book? This is permanent."
  if e.gem then text = text .. " It stays in gem " .. (e.gem + 1) .. " until you forget it." end
  local slot, id = e.slot, e.id
  state.confirm = { text, function()
    API.spells.BookDelete(slot, id)
    bookRead = -1
  end, "Delete", "Cancel", wrap = true, spell = true }
end

-- The spell on a page slot, asked of the book only on the press.
local function askDeleteAt(slot)
  for _, e in ipairs(API.spells.Book() or {}) do
    if e.slot == slot then
      askDelete(e)
      return
    end
  end
end

-- ---------------------------------------------------------------- the Find page (LT in the book)
-- The whole book as one list, as the modern pack's book has it: a search (the on-screen keys), the category (a list
-- with each one's count), the level, beneficial or detrimental, memorized or not, and the sort; the focused spell's
-- details at the right (hs.SpellDetails, the game's spell display text). A memorizes it (a gem from a list:
-- hs.SpellBookMemorize, the game's rules), X moves it in the book (hs.SpellBookSwap: X on another swaps the two),
-- Y opens its Spell Info.
local FIND_LEVELS = { { "all", "All levels" }, { "usable", "Up to my level" }, { "above", "Above my level" } }
local FIND_KINDS = { { "all", "All" }, { "beneficial", "Beneficial" }, { "detrimental", "Detrimental" } }
local FIND_MEM = { { "any", "Any" }, { "yes", "Memorized" }, { "no", "Not memorized" } }
local FIND_SORTS = { { "level", "Level" }, { "name", "Name" }, { "category", "Category" }, { "mana", "Mana" },
  { "cast", "Cast time" }, { "slot", "Book order" } }
local function newFind()
  return { search = "", cat = nil, sub = nil, level = "all", kind = "all", mem = "any", sort = "level", desc = false,
    list = { offset = 0 }, pick = { offset = 0 }, picker = nil, gemFor = nil, info = {}, details = nil }
end
local find = newFind()

local function myLevel() return tonumber((API.character.Label(2))) or 1 end

local function seconds(ms)
  if not ms or ms <= 0 then return "Instant" end
  local s = ms / 1000
  if s >= 60 then return string.format("%dm %02ds", math.floor(s / 60), math.floor(s % 60)) end
  if s == math.floor(s) then return string.format("%ds", math.floor(s)) end
  return string.format("%.1fs", s)
end

-- every filter but the category's own (the category list counts with these)
local function findPasses(e, level, q)
  if find.level == "usable" and e.level > level then return false end
  if find.level == "above" and e.level <= level then return false end
  if find.kind == "beneficial" and not e.beneficial then return false end
  if find.kind == "detrimental" and e.beneficial then return false end
  if find.mem == "yes" and not e.gem then return false end
  if find.mem == "no" and e.gem then return false end
  if q ~= "" then
    local lc, ls = (e.categoryName or ""):lower(), (e.subcategoryName or ""):lower()
    if not (e._lname:find(q, 1, true) or lc:find(q, 1, true) or ls:find(q, 1, true)) then return false end
  end
  return true
end

local FIND_KEY = {
  level = function(e) return e.level end,
  name = function(e) return e._lname end,
  category = function(e) return (e.categoryName or "") .. "\1" .. (e.subcategoryName or "") end,
  mana = function(e) return e.mana or 0 end,
  cast = function(e) return e.castTime or 0 end,
  slot = function(e) return e.slot end,
}

-- The rows shown and the categories (in order, each with its count and subcategories), kept while the book's read,
-- the search, the filters and the sort stay the same.
local findCache = {}
local function findRows()
  local c, level = findCache, myLevel()
  if c.stamp == bookStamp and c.search == find.search and c.cat == find.cat and c.sub == find.sub
      and c.level == find.level and c.kind == find.kind and c.mem == find.mem and c.sort == find.sort
      and c.desc == find.desc and c.myLevel == level then
    return c
  end
  c.stamp, c.search, c.cat, c.sub, c.level, c.kind = bookStamp, find.search, find.cat, find.sub, find.level, find.kind
  c.mem, c.sort, c.desc, c.myLevel = find.mem, find.sort, find.desc, level
  local q = find.search:lower()
  local rows, cats, order = {}, {}, {}
  for _, e in ipairs(book) do
    if findPasses(e, level, q) then
      local cn, sn = e.categoryName or "", e.subcategoryName or ""
      local cat = cats[cn]
      if not cat then
        cat = { name = cn, count = 0, subs = {}, subOrder = {} }
        cats[cn] = cat
        order[#order + 1] = cn
      end
      cat.count = cat.count + 1
      if sn ~= "" then
        if not cat.subs[sn] then cat.subs[sn], cat.subOrder[#cat.subOrder + 1] = 0, sn end
        cat.subs[sn] = cat.subs[sn] + 1
      end
      if (not find.cat or cn == find.cat) and (not find.sub or sn == find.sub) then rows[#rows + 1] = e end
    end
  end
  local kf, desc = FIND_KEY[find.sort] or FIND_KEY.level, find.desc
  table.sort(rows, function(a, b)
    local ka, kb2 = kf(a), kf(b)
    if ka ~= kb2 then
      if desc then return ka > kb2 end
      return ka < kb2
    end
    if a.level ~= b.level then return a.level < b.level end
    return a._lname < b._lname
  end)
  table.sort(order, function(a, b)
    if a == "" then return false end
    if b == "" then return true end
    return a < b
  end)
  -- the picker's entries: every spell, then each category and its subcategories
  local entries = { { label = "All categories", count = 0 } }
  local total = 0
  for _, cn in ipairs(order) do
    local cat = cats[cn]
    total = total + cat.count
    entries[#entries + 1] = { cat = cn, label = cn ~= "" and cn or "Other", count = cat.count }
    table.sort(cat.subOrder)
    for _, sn in ipairs(cat.subOrder) do
      entries[#entries + 1] = { cat = cn, sub = sn, label = "    " .. sn, count = cat.subs[sn] }
    end
  end
  entries[1].count = total
  c.rows, c.entries = rows, entries
  return c
end

local function findCategoryLabel()
  if not find.cat then return "All" end
  local label = find.cat ~= "" and find.cat or "Other"
  return find.sub and (label .. " / " .. find.sub) or label
end

local function findFiltersOn()
  return find.search ~= "" or find.cat ~= nil or find.level ~= "all" or find.kind ~= "all" or find.mem ~= "any"
end

local findFlash = nil -- { text, until, colour }: the Find page's last word
local function say(text, col) findFlash = { text, ui.GetTime() + 3, col } end

-- Whether a gem that holds a spell takes another (Hailstone's replace_gem_spell); the game memorizes only into an
-- empty one.
local function gemTakes(st, g)
  return (st.gems and (st.gems[g + 1] or -1) == -1) or (API.settings.Option("replace_gem_spell") or 0) ~= 0
end

local FIND_TILES = { "Mana", "Cast", "Recast", "Range" }
local findTileValues = {}
local function findDetails(e, x0, y0, x1, y1, st)
  T.rect(x0, y0, x1, y1, C.sunken, 1, T.px(14))
  local px, py = x0 + T.px(18), y0 + T.px(16)
  local w = x1 - x0 - T.px(36)
  if not e then
    T.font(20)
    T.draw(px, py, "Choose a spell to see its details.", C.dim)
    T.unfont()
    return
  end
  local is = T.px(64)
  local tex, u0, v0, u1, v1 = API.spells.Icon(e.icon)
  if tex then T.icon(tex, u0, v0, u1, v1, px, py, px + is, py + is) end
  T.font(24)
  local _, th = ui.CalcTextSize("Ag")
  T.draw(px + is + T.px(14), py, T.fit(e.name, w - is - T.px(14)), e.beneficial and C.good or C.bad)
  T.unfont()
  T.font(18)
  local _, sh = ui.CalcTextSize("Ag")
  local sub = "Level " .. e.level .. ((e.skillName and e.skillName ~= "") and ("  -  " .. e.skillName) or "")
  T.draw(px + is + T.px(14), py + th + T.px(2), T.fit(sub, w - is - T.px(14)), C.dim)
  local cat = (e.categoryName or "") ~= "" and (e.categoryName .. ((e.subcategoryName or "") ~= "" and (" / " .. e.subcategoryName) or "")) or ""
  T.draw(px + is + T.px(14), py + th + sh + T.px(4), T.fit(cat, w - is - T.px(14)), C.faint)
  T.unfont()
  -- the numbers in tiles
  local ty = py + math.max(is, th + 2 * sh + T.px(4)) + T.px(14)
  local v = findTileValues
  v[1] = (e.mana or 0) > 0 and tostring(e.mana) or ((e.endurance or 0) > 0 and (e.endurance .. " end") or "-")
  v[2] = seconds(e.castTime)
  v[3] = (e.recastTime or 0) > 0 and seconds(e.recastTime) or "-"
  v[4] = (e.range or 0) > 0 and tostring(math.floor(e.range)) or "-"
  local gap = T.px(8)
  local tw = (w - 3 * gap) / 4
  local tileH = T.px(64)
  for k, label in ipairs(FIND_TILES) do
    local tx = px + (k - 1) * (tw + gap)
    T.rect(tx, ty, tx + tw, ty + tileH, C.raised, 1, T.px(8))
    T.font(15)
    T.textIn(tx, ty + T.px(4), tx + tw, ty + T.px(26), label, C.faint, 0.5)
    T.unfont()
    T.font(20)
    T.textIn(tx, ty + T.px(26), tx + tw, ty + tileH - T.px(4), v[k], C.text, 0.5)
    T.unfont()
  end
  local dy = ty + tileH + T.px(12)
  T.font(18)
  local where = e.gem and ("Memorized in gem " .. (e.gem + 1)) or "Not memorized"
  if st.swapSlot == e.slot then where = "Picked up to move: X on another spell swaps them" end
  T.draw(px, dy, T.fit(where, w), st.swapSlot == e.slot and C.gold or (e.gem and C.accent or C.dim))
  T.unfont()
  dy = dy + T.px(34)
  -- the game's spell display text (the right stick scrolls it)
  local extended = API.settings.Option("show_extended_spell_data")
  local d = find.details
  if not d or d.id ~= e.id or d.extended ~= extended then
    local _, raw = API.spells.Details(e.id)
    find.details = { id = e.id, extended = extended, text = raw or "" }
    d = find.details
  end
  T.font(18)
  TB.draw(d.text, px, dy, x1 - T.px(14), y1 - T.px(14), find.info)
  T.unfont()
end

-- The Find list's rows (made once: W.list is given the same functions each frame), reading `fv`, filled each frame.
local fv = {}
local function findRow(i, rx0, ry0, rx1, ry1)
  local rows, lvl, st, rowH = fv.rows, fv.lvl, fv.st, fv.rowH
  local e = rows[i]
  local dim = e.level > lvl
  local is = T.px(rowH) - T.px(12)
  local tex, u0, v0, u1, v1 = API.spells.Icon(e.icon)
  if tex then T.icon(tex, u0, v0, u1, v1, rx0 + T.px(6), ry0 + T.px(6), rx0 + T.px(6) + is, ry0 + T.px(6) + is, dim and 0.45 or 1) end
  if st.swapSlot == e.slot then T.outline(rx0, ry0, rx1, ry1, C.gold, 1, T.px(10), T.px(3)) end
  local w = rx1 - rx0
  local nx = rx0 + is + T.px(18)
  T.font(20)
  T.textIn(nx, ry0, rx0 + w * 0.5, ry1, T.fit(e.name, rx0 + w * 0.5 - nx - T.px(8)), dim and C.faint or C.text, 0)
  T.unfont()
  T.font(17)
  T.textIn(rx0 + w * 0.5, ry0, rx0 + w * 0.6, ry1, "L" .. e.level, dim and C.bad or C.dim, 0)
  local cost = (e.mana or 0) > 0 and tostring(e.mana) or ((e.endurance or 0) > 0 and (e.endurance .. " end") or "-")
  T.textIn(rx0 + w * 0.6, ry0, rx0 + w * 0.7, ry1, cost, C.dim, 0)
  local cat = (e.subcategoryName or "") ~= "" and e.subcategoryName or (e.categoryName or "")
  T.textIn(rx0 + w * 0.7, ry0, rx1 - T.px(54), ry1, T.fit(cat, rx1 - T.px(54) - rx0 - w * 0.7), C.faint, 0)
  T.unfont()
  if e.gem then
    local bx, byy = rx1 - T.px(30), (ry0 + ry1) / 2
    ui.DrawCircleFilled(bx, byy, T.px(16), C.accent[1], C.accent[2], C.accent[3], 1)
    T.font(16)
    T.textIn(bx - T.px(16), byy - T.px(16), bx + T.px(16), byy + T.px(16), tostring(e.gem + 1), C.onAccent, 0.5)
    T.unfont()
  end
end
local function findPress(i)
  local rows = fv.rows
  local e = rows[i]
  if not e then return end
  if e.gem then
    say(e.name .. " is in gem " .. (e.gem + 1) .. ".", C.dim)
    return
  end
  find.picker, find.gemFor, find.pick.offset, find.pick.focusNext = "gem", e, 0, 1
end

local function drawFind(x0, y0, x1, y1, wx, wy, st)
  refreshBook()
  local c = findRows()
  -- the filters along the top
  local n = 8
  local gap = T.px(10)
  local fw = (x1 - x0 - (n - 1) * gap) / n
  local fh = T.px(76)
  ui.SetCursorPos(x0 - wx, y0 - wy)
  if find.focusSearch then
    ui.SetKeyboardFocusHere()
    pad.showCursor()
    find.focusSearch = nil
  end
  local changed = false
  if F.button("##fsearch", "Search", find.search ~= "" and find.search or "Any name", fw, fh, find.search ~= "") then
    kbFor = "search"
    K.open(kb, "Find a spell by name or category", find.search, 48)
  end
  if F.button("##fcat", "Category", findCategoryLabel(), fw, fh, find.cat ~= nil) then
    find.picker, find.pick.offset, find.pick.focusNext = "cat", 0, 1
  end
  if F.button("##flevel", "Level", F.labelOf(FIND_LEVELS, find.level), fw, fh, find.level ~= "all") then
    find.level, changed = F.nextOf(FIND_LEVELS, find.level), true
  end
  if F.button("##fkind", "Kind", F.labelOf(FIND_KINDS, find.kind), fw, fh, find.kind ~= "all") then
    find.kind, changed = F.nextOf(FIND_KINDS, find.kind), true
  end
  if F.button("##fmem", "Gems", F.labelOf(FIND_MEM, find.mem), fw, fh, find.mem ~= "any") then
    find.mem, changed = F.nextOf(FIND_MEM, find.mem), true
  end
  if F.button("##fsort", "Sort", F.labelOf(FIND_SORTS, find.sort), fw, fh) then
    find.sort, changed = F.nextOf(FIND_SORTS, find.sort), true
  end
  if F.button("##forder", "Order", find.desc and "Descending" or "Ascending", fw, fh) then
    find.desc, changed = not find.desc, true
  end
  if F.button("##fclear", "Clear", findFiltersOn() and "Every filter" or "None on", fw, fh) and findFiltersOn() then
    find.search, find.cat, find.sub, find.level, find.kind, find.mem = "", nil, nil, "all", "all", "any"
    changed = true
  end
  if changed then
    find.list.offset = 0
    c = findRows()
  end
  local ly = y0 + fh + T.px(16)
  local listW = (x1 - x0) * 0.6
  local rowH = 60
  local visible = math.max(1, math.floor((y1 - ly + T.px(10)) / (T.px(rowH) + T.px(10))))
  ui.SetCursorPos(x0 - wx, ly - wy)
  local focused = nil
  if find.picker == "cat" then
    local entries = c.entries
    W.list("findcat", find.pick, #entries, visible, rowH, listW, function(i, rx0, ry0, rx1, ry1)
      local en = entries[i]
      local on = en.cat == find.cat and en.sub == find.sub
      T.font(20)
      T.textIn(rx0 + T.px(18), ry0, rx1 - T.px(100), ry1, T.fit(en.label, rx1 - rx0 - T.px(120)), on and C.accent or C.text, 0)
      T.textIn(rx1 - T.px(100), ry0, rx1 - T.px(18), ry1, tostring(en.count), on and C.accent or C.dim, 1)
      T.unfont()
    end, function(i)
      local en = entries[i]
      find.cat, find.sub, find.picker = en.cat, en.sub, nil
      find.list.offset, find.list.focusNext = 0, 1
    end)
  elseif find.picker == "gem" and find.gemFor then
    local e = find.gemFor
    local usable = math.min(st.usableGems or 8, SLOTS)
    T.font(22)
    T.draw(x0, ly, T.fit("Memorize " .. e.name .. " into", listW), C.text)
    T.unfont()
    ui.SetCursorPos(x0 - wx, ly + T.px(40) - wy)
    W.list("findgem", find.pick, usable, math.max(1, math.min(usable, visible - 1)), rowH, listW,
      function(i, rx0, ry0, rx1, ry1)
        local g = i - 1
        local cur = st.gems and st.gems[i] or -1
        local ok = gemTakes(st, g)
        T.font(20)
        T.textIn(rx0 + T.px(18), ry0, rx0 + T.px(130), ry1, "Gem " .. i, ok and C.text or C.faint, 0)
        local what = cur ~= -1 and cur ~= 0 and spellName(cur) or "(empty)"
        T.textIn(rx0 + T.px(140), ry0, rx1 - T.px(18), ry1, T.fit(what, rx1 - rx0 - T.px(160)), ok and C.dim or C.faint, 0)
        T.unfont()
      end, function(i)
        local g = i - 1
        if not gemTakes(st, g) then
          say("Gem " .. i .. " holds a spell: forget it first (X on the gem in the book).", C.bad)
          return
        end
        API.spells.BookMemorize(e.slot, g)
        say("Memorizing " .. e.name .. " into gem " .. i, C.good)
        find.picker, find.gemFor = nil, nil
        find.list.focusNext = 1
        bookRead = -1
      end)
  else
    local rows = c.rows
    if #rows == 0 then
      T.font(20)
      T.draw(x0, ly + T.px(10), #book == 0 and "Your spell book is empty." or "No spells match. Clear shows them all.", C.dim)
      T.unfont()
      ui.Dummy(1, 1)
    end
    find.list.shown = visible
    local lvl = c.myLevel
    fv.rows, fv.lvl, fv.st, fv.rowH = rows, lvl, st, rowH
    focused = W.list("findspells", find.list, #rows, visible, rowH, listW, findRow, findPress)
    local e = focused and rows[focused]
    if e then
      find.list.selected = focused
      if W.pressed("y") then API.spells.Show(e.id) end
      if W.pressed("x") then
        API.spells.BookSwap(e.slot)
        bookRead = -1
      end
      if W.pressed("rs") then askDelete(e) end
    end
    find.focused = e
  end
  -- the focused spell, at the right
  local rx0 = x0 + listW + T.px(24)
  local e = (find.picker == "gem" and find.gemFor) or (not find.picker and find.focused) or nil
  local noteH = T.px(40)
  findDetails(e, rx0, y0 + fh + T.px(16), x1, y1 - noteH, st)
  -- a word: what was just done, or why nothing will be
  local note, col = nil, C.dim
  if findFlash and ui.GetTime() < findFlash[2] then note, col = findFlash[1], findFlash[3] or C.good
  elseif not st.sittingOrMounted then note = "Sit down to memorize spells or move them in the book."
  else note = string.format("%d of %d spells shown", #c.rows, #book) end
  T.font(18)
  T.textIn(rx0, y1 - noteH, x1, y1, T.fit(note, x1 - rx0), col, 0)
  T.unfont()
  if W.pressed("lt") then view = "book" end
end

-- Y: Spell Info for the gem's spell (hs.SpellBookState's gems, -1 for an empty gem) or the page slot's (the book
-- shows slots (left page - 1) * 8 + 0..15; hs.SpellBook gives each slot's spell). Read only on the press.
local function gemInfoShown(g)
  local st = API.spells.BookState()
  local id = st and st.gems and st.gems[g + 1]
  if id and id ~= -1 and id ~= 0 then API.spells.Show(id) end
end
local function bookInfoShown(m)
  local left = tonumber(API.windows.Text(BOOK, "SBW_LeftPageNum") or "")
  if not left then return end
  local slot = (left - 1) * 8 + m
  for _, e in ipairs(API.spells.Book() or {}) do
    if e.slot == slot then
      API.spells.Show(e.id)
      return
    end
  end
end

local function drawBook(x0, y0, x1, y1, wx, wy, holding, holdingSpell)
  bookFocus, gemFocus = nil, nil
  local st = API.spells.BookState() or {}
  local gems = st.gems or {}
  -- the gems on the left, two columns of six
  local gsize, ggap = T.px(76), T.px(12)
  T.heading("Gems")
  local gy = select(2, ui.GetCursorScreenPos())
  for g = 0, 11 do
    if API.windows.ChildShown(GEMS, "CSPW_Spell" .. g) == false then goto nextgem end -- a gem the character cannot use
    local col, row = g // 6, g % 6
    local gx0, gy0 = x0 + col * (gsize + ggap), gy + row * (gsize + ggap)
    ui.SetCursorPos(gx0 - wx, gy0 - wy)
    ui.PushID("gem" .. g)
    jumpHere("gem", g)
    local clicked = ui.InvisibleButton("##g", gsize, gsize, ui.ButtonFlags.EnableNav)
    if pad.yActivated(clicked) then clicked = false end -- (Y is not a press)
    local focused = pad.focused()
    ui.PopID()
    drawGem(g, gx0, gy0, gsize)
    if ui.IsItemHovered() then gemTooltip(g) end
    if focused then
      T.focusRing(gx0, gy0, gx0 + gsize, gy0 + gsize, T.px(10))
      if W.pressed("x") then API.spells.GemClick("CSPW_Spell" .. g, "right") end
      if W.pressed("y") then gemInfoShown(g) end
      -- LB on a memorized gem: onto a hot button or a cross hotbar slot through the slot picker, as dragging it onto
      -- a bar does (CastSpellWnd's pick-up makes the gem's hotbutton, which casts whatever spell the gem holds then).
      -- On an empty gem LB turns the page as elsewhere in the book.
      if (gems[g + 1] or -1) > 0 then
        gemFocus = g
        if W.pressed("lb") then AS.start(gemLabel(g), function() return API.cursor.PickUp(GEMS, GEM_IDS[g]) end, "Spell Book") end
      end
      if col == 1 and W.pressed("right") then jump = { spell = row } end
    end
    if clicked then API.spells.GemClick("CSPW_Spell" .. g, "left") end
    if ui.IsItemClicked(ui.Mouse.Right) then API.spells.GemClick("CSPW_Spell" .. g, "right") end
    ::nextgem::
  end
  local gx1 = x0 + 2 * gsize + ggap
  -- the memorize / scribe progress, under the gems
  if API.windows.ChildShown(BOOK, "SBW_Memorize_Gauge") == true then
    -- (the memorize gauge's EQType 9 reads 0, not nothing, while a scroll is scribed: the state picks the gauge)
    local scribing = st.scribing
    local frac = API.character.Gauge(scribing and 10 or 9)
    local by = gy + 6 * (gsize + ggap) + T.px(10)
    T.font(18)
    T.bar(x0, by, gx1, by + T.px(28), frac, C.cast, scribing and "Scribing" or "Memorizing")
    T.unfont()
  end
  -- the two pages: eight spells each (the left page's first book slot: (left page - 1) * 8)
  local left = tonumber(API.windows.Text(BOOK, "SBW_LeftPageNum") or "")
  local swapSlot = st.swapSlot
  local px0 = gx1 + T.px(40)
  local pageW = (x1 - px0 - T.px(30)) / 2
  local rowH = (y1 - y0 - T.px(10)) / 8 - T.px(10)
  for page = 0, 1 do
    for i = 0, 7 do
      local m = page * 8 + i
      local rx0, ry0 = px0 + page * (pageW + T.px(30)), y0 + i * (rowH + T.px(10))
      ui.SetCursorPos(rx0 - wx, ry0 - wy)
      local name = API.windows.Text(BOOK, "SBW_SpellName" .. m) or ""
      ui.PushID("spell" .. m)
      jumpHere("spell", m)
      local clicked = ui.InvisibleButton("##s", pageW, rowH, ui.ButtonFlags.EnableNav)
      if pad.yActivated(clicked) then clicked = false end -- (Y is not a press)
      local focused = pad.focused()
      ui.PopID()
      local rx1, ry1 = rx0 + pageW, ry0 + rowH
      T.rect(rx0, ry0, rx1, ry1, name ~= "" and C.raised or C.sunken, 0.9, T.px(10))
      local tex, u0, v0, u1, v1 = API.windows.ChildArt(BOOK, "SBW_Spell" .. m, "decal")
      local is = rowH - T.px(12)
      if type(tex) == "userdata" then T.icon(tex, u0, v0, u1, v1, rx0 + T.px(6), ry0 + T.px(6), rx0 + T.px(6) + is, ry0 + T.px(6) + is) end
      T.textIn(rx0 + is + T.px(20), ry0, rx1 - T.px(10), ry1, name ~= "" and T.fit(name, pageW - is - T.px(30)) or "", C.text, 0)
      local slot = left and (left - 1) * 8 + m
      if slot and swapSlot == slot then T.outline(rx0, ry0, rx1, ry1, C.gold, 1, T.px(10), T.px(3)) end
      if focused then
        T.focusRing(rx0, ry0, rx1, ry1, T.px(10))
        if page == 0 and W.pressed("left") then jump = { gem = 6 + math.min(i, 5) } end
        if page == 0 and W.pressed("right") then jump = { spell = m + 8 } end
        if page == 1 and W.pressed("left") then jump = { spell = m - 8 } end
        if W.pressed("y") and name ~= "" then bookInfoShown(m) end
        -- X: the stock book's right click (hs.SpellBookSwap): picks the spell up to move, and X on another slot
        -- (an empty one too) swaps the two; on the same one, puts it back
        if W.pressed("x") and slot and (name ~= "" or swapSlot) then API.spells.BookSwap(slot) end
        if W.pressed("rs") and name ~= "" and slot then askDeleteAt(slot) end
        bookFocus = { name = name, slot = slot }
      end
      if clicked and name ~= "" then API.windows.ClickChild(BOOK, "SBW_Spell" .. m, "left") end
    end
  end
  -- (the book's PageUp arrow turns forward and PageDown back, as the game has them: LB back, RB forward)
  -- (on a gem LB puts it on a hot button instead)
  if W.pressed("lb") and not gemFocus then API.windows.ClickChild(BOOK, "SBW_PageDown_Button", "left") end
  if W.pressed("rb") then API.windows.ClickChild(BOOK, "SBW_PageUp_Button", "left") end
  if holdingSpell then -- under the gems (and their memorize bar): the spell held, waiting for a gem
    T.font(20)
    local _, lh = ui.CalcTextSize("Ag")
    local ty = gy + 6 * (gsize + ggap) + T.px(50)
    T.draw(x0, ty, "Choose a gem for", C.accent)
    T.draw(x0, ty + lh, T.fit(holding.spell, px0 - x0 - T.px(10)), C.text)
    T.unfont()
  end
  if W.pressed("rt") then
    view = "sets"
    jump = { new = 1 }
  end
  if W.pressed("lt") then
    view = "find"
    find.list.focusNext, find.picker = 1, nil
    refreshBook(true)
    if #findRows().rows == 0 then find.focusSearch = true end
  end
end

-- The editor, the sets page's word and the question belong to the character they were made for: camping (or another
-- character's name) clears them, so Save cannot write into the next character's set of that number.
local edWho = nil
local function forCharacter()
  local who = API.session.InGame() and (API.character.Label(1) or "") or nil
  if who == edWho then return end
  edWho = who
  ed, view, state.confirm, flash, jump, edPage = nil, "book", nil, nil, nil, 0
  kb, kbFor, find, findFlash, bookFocus = K.new(), nil, newFind(), nil, nil
  book, byId, bookRead = {}, {}, -1
end

-- (made once: the window's options and the pages' hints are filled in, not made, each frame)
local BOOK_OPTS = { w = 1500, h = 900 }
local FIND_HINTS_CAT = { { "a", "Choose" }, { "b", "Back" } }
local FIND_HINTS_GEM = { { "a", "Memorize here" }, { "b", "Back" } }
local FIND_HINTS = { { "a", "Memorize" }, { "x", "Move" }, { "rs", "Delete (press)" }, { "y", "Spell info" },
  { "lt", "Spell book" }, { "b", "Back" } }
local BOOK_HINTS = { { "a", "Take spell" }, { "x", "Move" }, { "rs", "Delete (press)" }, { "y", "Spell info" },
  { "lb", "Page" }, { "rb", "Page" }, { "lt", "Find" }, { "rt", "Spell sets" }, { "b", "Close" } }
-- (the same hints without Delete, for a gem: no slot to delete from)
local BOOK_HINTS_PLAIN = { BOOK_HINTS[1], BOOK_HINTS[2], BOOK_HINTS[4], BOOK_HINTS[5], BOOK_HINTS[6],
  BOOK_HINTS[7], BOOK_HINTS[8], BOOK_HINTS[9] }

ui.window("Spell Book", function()
  forCharacter()
  if not W.shown(BOOK) then return end
  -- shown again: back at the pages (unless a set was being edited), and a stale delete question drops
  local frame = ui.GetFrameCount()
  if frame - lastDrawn > 1 then
    if state.confirm and state.confirm.spell then state.confirm = nil end
    if view == "sets" or view == "find" then view = "book" end
  end
  lastDrawn = frame
  -- testing: test.book.view=book|sets|find|edit<set number>|editnew in ui/settings/gamepad.txt
  local tv = ui.GetSetting("test.book.view")
  if tv and tv ~= testView then
    testView = tv
    if tv == "book" or tv == "sets" or tv == "find" then
      view = tv
    elseif tv:match("^edit") then
      local n = tonumber(tv:match("%d+"))
      openEditor(n, n and (API.spells.Sets() or {})[n], false)
    end
  end
  if view == "edit" and not ed then view = "sets" end
  local holding = API.cursor.Attachment and API.cursor.Attachment()
  local holdingSpell = holding and holding.spell ~= nil
  local st = API.spells.BookState() or {}
  local title, subtitle, hints
  if view == "book" then
    title = "Spell Book"
    subtitle = "Pages " .. (API.windows.Text(BOOK, "SBW_LeftPageNum") or "") .. " - " .. (API.windows.Text(BOOK, "SBW_RightPageNum") or "")
    local x = "Forget"
    if bookFocus then x = st.swapSlot and (st.swapSlot == bookFocus.slot and "Put back" or "Move here") or "Move" end
    BOOK_HINTS[1][2] = holdingSpell and "Memorize here" or (gemFocus and "Cast" or "Take spell")
    BOOK_HINTS[2][2], BOOK_HINTS[5][2] = x, gemFocus and "Hot button" or "Page"
    hints = bookFocus and bookFocus.name ~= "" and BOOK_HINTS or BOOK_HINTS_PLAIN
  elseif view == "find" then
    title, subtitle = "Find Spells", "Every spell in your book: search, filter, memorize, move"
    if find.picker == "cat" then
      hints = FIND_HINTS_CAT
    elseif find.picker == "gem" then
      hints = FIND_HINTS_GEM
    else
      local x = "Move"
      if st.swapSlot then x = (find.focused and find.focused.slot == st.swapSlot) and "Put back" or "Move here" end
      FIND_HINTS[2][2] = x
      hints = FIND_HINTS
    end
  elseif view == "sets" then
    title, subtitle = "Spell Sets", "Load a set onto your gems, or edit one without memorizing it"
    hints = { { "a", "Load" }, { "x", "Edit" }, { "rt", "Spell book" }, { "b", "Back" } }
  else
    refreshBook()
    title = ed.n and "Edit Spell Set" or "New Spell Set"
    subtitle = string.format("Page %d of %d", edPage + 1, math.max(1, (#book + 15) // 16))
    local busy = ed.held or ed.target
    hints = { { "a", busy and "Place" or "Choose" }, { "x", "Remove" }, { "lb", "Page" }, { "rb", "Page" },
      { "y", "Save" }, { "b", busy and "Cancel" or "Back" } }
  end
  if kb.open then hints = K.HINTS end
  local opts = BOOK_OPTS
  opts.title, opts.subtitle, opts.hints = title, subtitle, hints
  if W.begin("Spell Book", opts) then
    local x0, y0, x1, y1 = W.area()
    local wx, wy = ui.GetWindowPos()
    if state.confirm then
      W.confirm(state)
    elseif kb.open then
      local w = math.min(x1 - x0, T.px(900))
      local r = K.draw(kb, pad, x0 + (x1 - x0 - w) / 2, y0 + T.px(40), w)
      if kbFor == "search" then
        if r == "ok" then
          find.search = F.trim(kb.text)
          find.list.offset = 0
        end
        if r then
          kbFor = nil
          find.focusSearch = true
        end
      else
        if r == "ok" and ed then ed.name = T.cutBytes(kb.text, 24) end
        if r then jump = { slot = 1 } end
        if r == "cancel" and ed and ed.n == nil and trim(ed.name) == "" and not dirty() then ed, view = nil, "sets" end
      end
    elseif view == "book" then
      drawBook(x0, y0, x1, y1, wx, wy, holding, holdingSpell)
    elseif view == "sets" then
      drawSets(x0, y0, x1, y1, wx, wy)
    elseif view == "find" then
      drawFind(x0, y0, x1, y1, wx, wy, st)
    elseif ed then
      drawEditor(x0, y0, x1, y1, wx, wy)
    end
  end
  if W.back(W.finish(), state, kb) then
    -- B steps back: a pick, the editor (asking first when it has changes), the sets, then the book closes
    if view == "edit" and ed then
      if ed.held or ed.target then
        ed.held, ed.target = nil, nil
      elseif dirty() then
        state.confirm = { "Leave without saving the set?", function() ed, view = nil, "sets" end }
      else
        ed, view = nil, "sets"
        jump = { new = 1 }
      end
    elseif view == "find" and find.picker then
      find.picker, find.gemFor = nil, nil
      find.list.focusNext = 1
    elseif view ~= "book" then
      view = "book"
    else
      API.windows.Show(BOOK, false)
    end
  end
end)
