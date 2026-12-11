-- Buffs (gamepad pack): the effects on you, your pet and your target, and your auras, in one menu-mode window (the
-- HUD's buff icons take no focus). The main menu's Buffs tile opens it, the Pet window's RB opens it on the pet's
-- page, and the game's AuraWindow (the EQ menu's Auras, its key) opens it on the Auras page and stands in for it.
-- LB / RB turn the pages:
--   Buffs, Songs   the stock BuffWindow's and ShortDurationBuffWindow's slots: icon, name, time left, cure counters
--                  and hits left (hs.BuffSlot's presentation details, as the modern trays read them)
--   Pet            PetInfoWindow's buffs (the removable ones carry the pet's entity and server slot)
--   Target         TargetWindow's buffs, for information
--   Auras          AuraWindow's list (hs.ListInfo / hs.ListRow), as the modern Auras window reads it
-- A on a buff opens its Spell Info (hs.ShowSpell), X removes it (the stock button's click-off, hs.WindowButton
-- message 3, as the modern buff menu's Remove: your own buffs and songs, and the pet's removable ones; on the Auras
-- page the list's right click, which removes the aura), Y adds it to the Blocked Buffs (or Blocked Pet Spells) list
-- through that window's own field and Add. The focused buff's details are on the right, with the same actions as
-- buttons for the mouse, and its effect slot lines under them while the Buff Slot Details option is on
-- (hs.SpellSlotLines answers nothing when it is off).
local API = hs.UI
local T = dofile("lib/theme.lua")
local pad = dofile("lib/pad.lua")
local W = dofile("lib/window.lua")
local S = dofile("lib/stml.lua")
local C = T.C

local AURA, AURA_LIST = "AuraWindow", "AuraList"
local ROW = 70
local PAGES = {
  { key = "buffs", title = "Buffs", window = "BuffWindow", prefix = "Buff", count = 42, block = "buff", remove = true,
    empty = "No buffs." },
  { key = "songs", title = "Songs", window = "ShortDurationBuffWindow", prefix = "Buff", count = 20, block = "buff",
    remove = true, empty = "No songs." },
  { key = "pet", title = "Pet", window = "PetInfoWindow", prefix = "PetBuff", count = 85, block = "pet",
    empty = "Your pet has no buffs." },
  { key = "target", title = "Target", window = "TargetWindow", prefix = "Buff", count = 42,
    empty = "Your target has no buffs." },
  { key = "auras", title = "Auras", aura = true, empty = "No auras." },
}
local PAGE_OF = {}
for i, p in ipairs(PAGES) do
  PAGE_OF[p.key] = i
  p.ids, p.records, p.items, p.list, p.side = {}, {}, {}, { offset = 0 }, {}
  for k = 1, p.count or 0 do p.ids[k] = p.prefix .. (k - 1) end
end
local AURA_PAGE = PAGE_OF.auras
-- Each page's action buttons (made once): Spell Info, Remove, Add to Blocked ..., as the modern buff menu has them.
for _, p in ipairs(PAGES) do
  local a = {}
  if not p.aura then a[#a + 1] = { id = "##info", label = "Spell info", glyph = "a", kind = "info" } end
  if p.aura or p.remove or p.block == "pet" then
    a[#a + 1] = { id = "##remove", label = "Remove", glyph = "x", kind = "remove" }
  end
  if p.block then
    a[#a + 1] = { id = "##block", label = p.block == "pet" and "Add to Blocked Pet Spells" or "Add to Blocked Buffs",
      glyph = "y", kind = "block" }
  end
  p.actions = a
end

local HINT_PAGES = { { "lb", "Page" }, { "rb", "Page" }, { "b", "Close" } }
local function hints(...)
  local out = { ... }
  for _, h in ipairs(HINT_PAGES) do out[#out + 1] = h end
  return out
end
local HINTS = {
  full = hints({ "a", "Spell info" }, { "x", "Remove" }, { "y", "Block" }),
  info = hints({ "a", "Spell info" }),
  aura = hints({ "x", "Remove" }),
}
local COUNTER_NAMES = { Co = "Corruption", D = "Disease", C = "Curse", P = "Poison" }

local page, back = 1, nil -- the page shown, and the window B goes back to ("pet")
local auraWas = false
local reopenPet = false -- B with `back` = "pet": the Pet window opens again next frame (not under the same B press)
local note, noteAt = nil, 0

-- A main menu tile / the Pet window: open on `key`'s page; `from` = "pet" goes back to the Pet window on B.
GPSTATE.openBuffs = function(key, from)
  page = PAGE_OF[key] or page
  back = from
  GPSTATE.buffsOpen = true
  PAGES[page].list.focusNext = 1
  return true
end

-- ---------------------------------------------------------------- reading
-- The page's buffs, packed into p.items (records kept from frame to frame, their time text made again only when the
-- whole second changes).
local function readBuffs(p)
  local ids, records, items = p.ids, p.records, p.items
  local n = 0
  for k = 1, #ids do
    local r = records[k]
    local spell, ms, name, good, _, counter, cr, cg, cb, limit, _, _, _, pet, slot, _, counterType =
      API.buffs.Slot(p.window, ids[k], true, true, true, r and r.name)
    if spell then
      if not r then
        r = { id = ids[k], color = { 1, 1, 1, 1 } }
        records[k] = r
      end
      r.spell, r.ms, r.name, r.good, r.pet, r.slot = spell, ms, name or "", good, pet, slot
      if counter and cr then r.color[1], r.color[2], r.color[3] = cr, cg, cb end
      if counter ~= r.counter or counterType ~= r.counterType then
        r.counter, r.counterType = counter, counterType
        r.counterText = counter and ((COUNTER_NAMES[counterType] or "Counters") .. " " .. counter) or nil
      end
      if limit ~= r.limit then
        r.limit = limit
        r.limitText = limit and (limit .. (limit == "1" and " hit left" or " hits left")) or nil
      end
      local sec = (ms and ms >= 0) and ms // 1000 or -1
      if r.sec ~= sec then r.sec, r.time = sec, sec >= 0 and T.duration(sec) or "Permanent" end
      n = n + 1
      items[n] = r
    end
  end
  for i = #items, n + 1, -1 do items[i] = nil end
end

local function readAuras(p)
  local records, items = p.records, p.items
  local n = API.windows.ListInfo(AURA, AURA_LIST) or 0
  for row = 1, n do
    local r = records[row]
    if not r then
      r = { id = row }
      records[row] = r
    end
    local texts, _, _, _, tex, u0, v0, u1, v1 = API.windows.ListRow(AURA, AURA_LIST, row - 1)
    r.name = texts and texts[1] or ""
    r.tex, r.u0, r.v0, r.u1, r.v1 = type(tex) == "userdata" and tex or nil, u0, v0, u1, v1
    items[row] = r
  end
  for i = #items, n + 1, -1 do items[i] = nil end
end

local function emptyText(p)
  if p.key == "pet" then
    local _, name, raw = API.character.Gauge(16)
    if raw == -1 or not name or name == "" then return "You have no pet." end
  elseif p.key == "target" then
    local _, name, raw = API.character.Gauge(6, true)
    if raw == -1 or not name or name == "" then return "You have no target." end
  end
  return p.empty
end

-- ---------------------------------------------------------------- actions
local function say(text) note, noteAt = text, ui.GetTime() end

local function canRemove(p, b)
  if not b then return false end
  if p.aura then return true end
  return p.remove == true or (p.block == "pet" and b.pet ~= nil)
end

local function spellInfo(b)
  if b and b.spell and b.spell ~= 0 then API.spells.Show(b.spell) end
end

-- (the slot was read this frame, so the click-off is for the buff shown)
local function remove(p, b)
  if not canRemove(p, b) then return end
  if p.aura then
    API.windows.ListClick(AURA, AURA_LIST, b.id - 1, "right")
  else
    API.windows.Button(p.window, b.id, 3)
  end
  say("Removed " .. b.name)
end

local function block(p, b)
  if not b or not b.spell then return end
  if p.block == "buff" then
    API.windows.SetText("BlockedBuffWnd", "BW_EditSpellToBlock", tostring(b.spell))
    API.windows.ClickChild("BlockedBuffWnd", "BW_AddSpellToBlock", "left")
    say(b.name .. " added to your blocked buffs")
  elseif p.block == "pet" then
    API.windows.SetText("BlockedPetBuffWnd", "BW_EditSpellToBlockFromPet", tostring(b.spell))
    API.windows.ClickChild("BlockedPetBuffWnd", "BW_AddSpellToBlockFromPet", "left")
    say(b.name .. " added to your pet's blocked spells")
  end
end

local function pageHints(p)
  if p.aura then return HINTS.aura end
  if not p.block then return HINTS.info end
  return HINTS.full -- (the pet's X removes only its removable buffs, as the modern menu offers Remove for them only)
end

-- ---------------------------------------------------------------- drawing
local function icon(p, b, x0, y0, size)
  local tex, u0, v0, u1, v1
  if p.aura then
    tex, u0, v0, u1, v1 = b.tex, b.u0, b.v0, b.u1, b.v1
  else
    tex, u0, v0, u1, v1 = API.windows.ChildArt(p.window, b.id, "decal")
  end
  T.rect(x0 - 2, y0 - 2, x0 + size + 2, y0 + size + 2, C.sunken, 1, T.px(6))
  if type(tex) == "userdata" then T.icon(tex, u0, v0, u1, v1, x0, y0, x0 + size, y0 + size) end
  if not p.aura then -- beneficial or detrimental: a bar along the icon's left edge
    T.rect(x0 - T.px(8), y0, x0 - T.px(4), y0 + size, b.good and C.good or C.bad, 1, T.px(2))
  end
end

local function drawRow(p, b, x0, y0, x1, y1)
  local size = y1 - y0 - T.px(14)
  local ix = x0 + T.px(18)
  icon(p, b, ix, y0 + T.px(7), size)
  local tx = ix + size + T.px(16)
  T.font(18)
  local timeW = b.time and ui.CalcTextSize(b.time) or 0
  if b.time then
    T.textIn(tx, y0, x1 - T.px(16), y1, b.time, (b.ms and b.ms >= 0 and b.ms < 30000) and C.endurance or C.dim, 1)
  end
  T.unfont()
  local sub = b.counterText or b.limitText
  local nameRight = x1 - T.px(16) - timeW - T.px(16)
  T.font(22)
  local _, nh = ui.CalcTextSize("Ag")
  if sub then
    T.draw(tx, y0 + T.px(6), T.fit(b.name, nameRight - tx))
    T.unfont()
    T.font(16)
    local sx = tx
    if b.counterText then
      T.draw(sx, y0 + T.px(6) + nh, b.counterText, b.color)
      sx = sx + ui.CalcTextSize(b.counterText) + T.px(16)
    end
    if b.limitText then T.draw(sx, y0 + T.px(6) + nh, b.limitText, C.dim) end
  else
    T.textIn(tx, y0, nameRight, y1, T.fit(b.name, nameRight - tx), C.text, 0)
  end
  T.unfont()
end

-- QoL Buff Slot Details: the effect slot lines of the buff shown (hs.SpellSlotLines, nil when the option is off or
-- the server turns it off). The text is kept per spell and asked again with its revision, so a frame on the same
-- buff gets one number back; its layout is kept by S.blockRows.
local SLOT_LINES_MAX = 32
local slotLines, slotLinesCount = {}, 0
local function slotLinesText(spell)
  local e = slotLines[spell]
  local rev, text = API.spells.SlotLines(spell, e and e.rev)
  if not rev then return nil end
  if text then
    if not e then
      if slotLinesCount >= SLOT_LINES_MAX then slotLines, slotLinesCount = {}, 0 end
      e = {}
      slotLines[spell] = e
      slotLinesCount = slotLinesCount + 1
    end
    e.rev, e.text = rev, text
  end
  return e and e.text
end

local function details(p, b, x0, y0, x1, y1, wx, wy)
  local side = p.side
  local size = T.px(72)
  local ty = y0
  if b then
    icon(p, b, x0 + T.px(10), ty, size)
    T.font(28)
    local _, nh = ui.CalcTextSize("Ag")
    T.draw(x0 + size + T.px(30), ty + T.px(2), T.fit(b.name, x1 - x0 - size - T.px(30)))
    T.unfont()
    T.font(18)
    local line = p.aura and "Aura" or ((b.good and "Beneficial" or "Detrimental") .. "  -  " .. (b.time or ""))
    T.draw(x0 + size + T.px(30), ty + T.px(6) + nh, line, b.good == false and C.bad or C.dim)
    T.unfont()
    ty = ty + size + T.px(14)
    if b.counterText or b.limitText then
      T.font(20)
      local _, lh = ui.CalcTextSize("Ag")
      if b.counterText then
        T.draw(x0, ty, "Cure counters: " .. b.counterText, b.color)
        ty = ty + lh + T.px(4)
      end
      if b.limitText then
        T.draw(x0, ty, b.limitText, C.text)
        ty = ty + lh + T.px(4)
      end
      T.unfont()
    end
    ty = ty + T.px(10)
  end
  -- the actions, as buttons (the mouse; D-pad right from the list reaches them)
  local bh, bw = T.px(64), x1 - x0
  local actions = p.actions
  for k, a in ipairs(actions) do
    ui.SetCursorPos(x0 - wx, ty - wy)
    W.sideBefore(side, k)
    local off = b == nil or (a.kind == "remove" and not canRemove(p, b))
    if T.button(a.id, a.label, bw, bh, { glyph = a.glyph, disabled = off, align = 0 }, pad) then
      if a.kind == "info" then spellInfo(b) elseif a.kind == "remove" then remove(p, b) else block(p, b) end
    end
    W.sideAfter(side, k, #actions, p.list)
    ty = ty + bh + T.px(10)
  end
  -- the effect slots (Buff Slot Details)
  local text = b and b.spell and slotLinesText(b.spell)
  if text and text ~= "" then
    ty = ty + T.px(8)
    ui.DrawLine(x0, ty, x1, ty, C.ink[1], C.ink[2], C.ink[3], 0.08, 1)
    ty = ty + T.px(10)
    T.font(18)
    local _, lh = ui.CalcTextSize("Ag")
    for _, row in ipairs(S.blockRows(text, math.max(1, x1 - x0))) do
      if ty + lh > y1 then break end
      S.drawRow(row, x0, ty)
      ty = ty + lh + T.px(2)
    end
    T.unfont()
  end
end

-- The pad's shortcuts on the focused row.
local function shortcuts(p, b)
  if not b then return end
  if W.pressed("x") then remove(p, b) end
  if W.pressed("y") and p.block then block(p, b) end
end

ui.window("Buffs", function()
  if reopenPet then
    reopenPet = false
    if GPSTATE.openPet then GPSTATE.openPet() end
  end
  if not API.session.InGame() then
    GPSTATE.buffsOpen, back, auraWas = false, nil, false
    return
  end
  -- AuraWindow (its key, the EQ menu's Auras) opens this window on the Auras page, and closing it there closes this
  local auraShown = W.shown(AURA)
  if auraShown and not auraWas then GPSTATE.openBuffs("auras") end
  if auraWas and not auraShown and GPSTATE.buffsOpen and page == AURA_PAGE then GPSTATE.buffsOpen = false end
  auraWas = auraShown
  if not GPSTATE.buffsOpen then return end
  T.frame()
  local p = PAGES[page]
  if p.aura then readAuras(p) else readBuffs(p) end
  local items = p.items
  if W.begin("Buffs", { w = 1500, h = 900, title = "Buffs", subtitle = "Spell info, remove and block your effects",
        hints = pageHints(p) }) then
    local turn = (W.pressed("rb") and 1) or (W.pressed("lb") and -1) or 0
    local x0, y0, x1, y1, cw = W.area()
    local wx, wy = ui.GetWindowPos()
    -- the page tabs (LB / RB, or a click)
    local tabW, tabH = math.min(T.px(220), (cw - T.px(10) * (#PAGES - 1)) / #PAGES), T.px(44)
    for i, pg in ipairs(PAGES) do
      local tx = x0 + (i - 1) * (tabW + T.px(10))
      T.rect(tx, y0, tx + tabW, y0 + tabH, i == page and C.accent or C.raised, i == page and 0.9 or 1, T.px(10))
      T.font(20)
      T.textIn(tx, y0, tx + tabW, y0 + tabH, pg.title, i == page and C.onAccent or C.text, 0.5)
      T.unfont()
      if i ~= page and T.mouseOver(tx, y0, tx + tabW, y0 + tabH) and ui.IsMouseClicked(ui.Mouse.Left) then
        turn = i - page
      end
    end
    local listW = cw * 0.55
    local ly = y0 + tabH + T.px(16)
    ui.SetCursorPos(x0 - wx, ly - wy)
    local list = p.list
    local focusedRow
    if #items == 0 then
      T.font(20)
      T.draw(x0, ly + T.px(10), emptyText(p), C.faint)
      T.unfont()
      ui.Dummy(0, 0)
    else
      local noteH = T.px(34)
      local visible = math.max(1, math.floor((y1 - noteH - ly + T.px(10)) / (T.px(ROW) + T.px(10))))
      list.shown = visible
      focusedRow = W.list("buffs" .. page, list, #items, visible, ROW, listW, function(i, rx0, ry0, rx1, ry1)
        drawRow(p, items[i], rx0, ry0, rx1, ry1)
      end, function(i) if not p.aura then spellInfo(items[i]) end end)
      W.toSide(p.side, focusedRow)
      -- the focused row went away (a buff wore off or was removed): the focus onto the last row shown
      local shownRows = math.min(visible, #items)
      if not focusedRow and p.lastRow and p.lastRow > shownRows then list.focusNext = shownRows end
    end
    p.lastRow = focusedRow and focusedRow - list.offset or nil
    -- the buff shown on the right: the focused row's, kept while the pad is on the buttons
    if focusedRow then
      p.cur = items[focusedRow].id
      list.selected = focusedRow
    end
    local cur
    for i = 1, #items do
      if items[i].id == p.cur then
        cur = items[i]
        list.selected = i
        break
      end
    end
    if not cur then
      cur = items[1]
      list.selected = cur and 1 or nil
    end
    if focusedRow then shortcuts(p, items[focusedRow]) end
    details(p, cur, x0 + listW + T.px(30), ly, x1, y1, wx, wy)
    if note and ui.GetTime() - noteAt < 4 then
      T.font(18)
      T.textIn(x0, y1 - T.px(30), x0 + listW, y1, T.fit(note, listW), C.gold, 0)
      T.unfont()
    else
      note = nil
    end
    if turn ~= 0 then
      page = (page - 1 + turn) % #PAGES + 1
      PAGES[page].list.focusNext = 1
    end
  end
  if W.finish() then
    GPSTATE.buffsOpen = false
    if auraShown then API.windows.Show(AURA, false) end
    reopenPet = back == "pet"
    back = nil
  end
end)
