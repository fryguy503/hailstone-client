-- Inventory (gamepad pack): stands in for InventoryWindow, so the inventory key (I) and the EQ menu open it.
-- Equipment, the ten bag slots and the contents of the bag last focused, the character's numbers, and the focused
-- item described on the right (nothing is hover-only). Every slot goes through the game's slot logic (hs.ClickSlot):
--   A   pick up / put down / swap (the left click: the item goes on the cursor, shown here as "Holding")
--   X   use the item (the quick right click: open a bag, read a book, cast a clicky); holding one: put it away
--   Y   the item's full details (the held right button: the item display)
--   LB  holding an item: destroy it (the stock Destroy button: its confirmation, or with Fast Item Destroy on this
--       window's own Yes / No, since LB pages elsewhere);
--       else put the focused item on a hot button (the slot picker; the left button held on the slot: a link that
--       follows the item wherever it is moved)
--   RB  holding an item: drop it on the ground (a click on the world with it: the game's drop rules and question)
-- Focusing a bag in the bag slots shows its contents below them. Under the coins, the alternate currencies (the stock
-- Alt. Currency page's AltCurr_PointList, a row selecting its row there): A on one with nothing held claims it onto
-- the cursor as items (Create Item: the quantity dialog, up to a stack), A holding its item or X puts every item of
-- it carried back (Reclaim; both OP_AltCurrencyReclaim). While something is held every currency is listed (Display
-- Missing), so one claimed down to 0 still takes its item back.
-- Hailstone, as the modern pack's inventory has them: RT steps the focused item's mark (Keep, Sell, none: lib/itemmarks.lua,
-- shown on every slot); Stack and Sort under the open bag run on all your bags (hs.SortItems "inventory"); Stats shows
-- every number the game gives in place of the slots (hs.CharacterStats: each attribute and resist as total, base,
-- heroic and cap, the item bonuses, regeneration, the pools without buffs), Advanced Inventory opens that window.
local API = hs.UI
local T = dofile("lib/theme.lua")
local pad = dofile("lib/pad.lua")
local W = dofile("lib/window.lua")
local I = dofile("lib/items.lua")
local AS = dofile("lib/assign.lua")
local icons = dofile("lib/menuicons.lua")
local M = dofile("lib/itemmarks.lua")
local C = T.C

local INV = "InventoryWindow"
local WORN_ROWS = {
  { 0, 1, 2, 3, 4, 5, 6, 8 },
  { 7, 9, 10, 12, 15, 16, 17, 20 },
  { 18, 19, 13, 14, 11, 22, 21 },
}
local destroyQ = {} -- the question before LB destroys the held item with Fast Item Destroy on (W.confirm)
local openBag = nil -- the bag slot (23..32) whose contents are shown
local CURRENCY_LIST = "AltCurr_PointList"
local currencies = {} -- W.list state
local currencyFocused, customizationFocused = false, false -- last frame's focus (for the hints)
local markHint = nil -- last frame's focused item's RT (lib/itemmarks.lua), for the hints
local APPEARANCE = "Change Appearance"
local APPEARANCE_BUTTON = { align = 0 }
local page = "items" -- "items" (the slots) or "stats" (every number: statsPage)
local toolOpts = { disabled = false } -- Stack / Sort (disabled while a job runs)

local function label(t) return API.character.Label(t) or "" end

-- The slots' ImGui ids and names (fixed), made once rather than every frame.
local SLOT_IDS, SLOT_NAMES = {}, {}
for _, row in ipairs(WORN_ROWS) do
  for _, slot in ipairs(row) do SLOT_IDS[slot] = "##worn" .. slot end
end
for slot = 23, 32 do SLOT_IDS[slot] = "##gen" .. slot end
local function slotName(slot)
  local n = SLOT_NAMES[slot]
  if not n then
    n = API.inventory.SlotName(slot)
    SLOT_NAMES[slot] = n
  end
  return n
end
local bagIds = {} -- [bag slot][i]: "##bag<slot>_<i>"
local function bagId(slot, i)
  local ids = bagIds[slot]
  if not ids then
    ids = {}
    bagIds[slot] = ids
  end
  local id = ids[i]
  if not id then
    id = "##bag" .. slot .. "_" .. i
    ids[i] = id
  end
  return id
end

local function stat(x, y, w, name, value, c)
  T.draw(x, y, name, C.dim)
  local tw = ui.CalcTextSize(value)
  T.draw(x + w - tw, y, value, c)
end

local function vitality(x0, y, x1, gauge, name, color)
  local fill, amount = API.character.Gauge(gauge)
  if not amount or amount == "" then return y end
  T.font(17)
  stat(x0, y, x1 - x0, name, string.format("%.1f%%", (fill or 0) * 100), C.text)
  T.unfont()
  T.font(14)
  -- Keep the exact server values as strings, including pools larger than Lua's exact integer range.
  T.draw(x0, y + T.px(19), T.fit(amount, x1 - x0), C.dim)
  T.unfont()
  T.bar(x0, y + T.px(37), x1, y + T.px(42), fill, color)
  return y + T.px(48)
end

-- The character's numbers, in x0 .. x1 from y.
local function sheet(x0, y, x1)
  local name = (label(1)):gsub("\n.*", "")
  T.font(28)
  local _, h = T.text(x0, y, T.fit(name, x1 - x0))
  T.unfont()
  y = y + h
  T.font(18)
  local _, sh = T.text(x0, y, "Level " .. label(2) .. "  " .. label(3), C.dim)
  T.unfont()
  y = y + sh + T.px(14)
  T.font(20)
  local _, lh = ui.CalcTextSize("Ag")
  lh = lh + T.px(4)
  local w = x1 - x0
  stat(x0, y, w, "HP", label(17) .. " / " .. label(18)) y = y + lh
  if (tonumber(label(125)) or 0) > 0 then stat(x0, y, w, "Mana", label(124) .. " / " .. label(125)) y = y + lh end
  stat(x0, y, w, "Endurance", label(126) .. " / " .. label(127)) y = y + lh
  y = vitality(x0, y, x1, 147, "XP vitality", C.exp)
  if (tonumber(label(2)) or 0) >= 51 then y = vitality(x0, y, x1, 148, "AA vitality", C.gold) end
  stat(x0, y, w, "AC", label(22)) y = y + lh
  local atk = label(23)
  if atk ~= "" then stat(x0, y, w, "ATK", atk) y = y + lh end
  local title = label(74) -- IW_CharTitle: the AA title prefix
  if title ~= "" then stat(x0, y, w, "Title", title) y = y + lh end
  y = y + T.px(10)
  local half = (w - T.px(20)) / 2
  local STATS = { { "STR", 5 }, { "STA", 6 }, { "AGI", 8 }, { "DEX", 7 }, { "WIS", 9 }, { "INT", 10 }, { "CHA", 11 } }
  local RES = { { "Poison", 12 }, { "Disease", 13 }, { "Fire", 14 }, { "Cold", 15 }, { "Magic", 16 }, { "Corrupt", 136 } }
  local ys = y
  for i, s in ipairs(STATS) do
    local v, r, g, b = API.character.Label(s[2])
    stat(x0, ys + (i - 1) * lh, half, s[1], v or "", r and { r, g, b, 1 } or nil)
  end
  for i, s in ipairs(RES) do
    local v, r, g, b = API.character.Label(s[2])
    stat(x0 + half + T.px(20), ys + (i - 1) * lh, half, s[1], v or "", r and { r, g, b, 1 } or nil)
  end
  y = ys + #STATS * lh + T.px(10)
  local wv, wr, wg, wb = API.character.Label(24)
  stat(x0, y, w, "Weight", (wv or "") .. " / " .. label(25), wr and { wr, wg, wb, 1 } or nil) y = y + lh
  T.unfont()
  -- money
  y = y + T.px(10)
  local pp, gp, sp, cp = API.character.Money()
  T.font(20)
  local coins = { { pp, "pp", C.platinum }, { gp, "gp", C.gold }, { sp, "sp", C.silver }, { cp, "cp", C.copper } }
  local x = x0
  for _, c in ipairs(coins) do
    local tw = T.text(x, y, tostring(c[1] or 0), C.text)
    x = x + tw + T.px(4)
    local uw = T.text(x, y, c[2], c[3])
    x = x + uw + T.px(14)
  end
  T.unfont()
  local _, ch = ui.CalcTextSize("Ag")
  return y + ch
end

-- ---------------------------------------------------------------- the Stats page
-- Every number the game gives (the modern pack's Stats page): each attribute and resist as total, base, heroic and cap
-- (EQTypes), the item bonuses with their caps, regeneration and the pools with and without buffs (hs.CharacterStats;
-- the rows are made again twice a second while the page shows, not each frame).
local STAT_ROWS = { { "Strength", 5, 238, 251, 264 }, { "Stamina", 6, 239, 252, 265 }, { "Dexterity", 7, 240, 253, 266 },
  { "Agility", 8, 241, 254, 267 }, { "Wisdom", 9, 242, 255, 268 }, { "Intelligence", 10, 243, 256, 269 },
  { "Charisma", 11, 244, 257, 270 } }
local RESIST_ROWS = { { "Poison", 12, 245, 258, 271 }, { "Disease", 13, 246, 259, 272 }, { "Fire", 14, 247, 260, 273 },
  { "Cold", 15, 248, 261, 274 }, { "Magic", 16, 249, 262, 275 }, { "Corruption", 136, 250, 263, 276 } }
local BONUS_ROWS = { { "Spell Shielding", 215 }, { "Combat Effects", 216 }, { "Shielding", 217 }, { "Damage Shield", 218 },
  { "DoT Shielding", 219 }, { "DS Mitigation", 220 }, { "Avoidance", 221 }, { "Accuracy", 222 },
  { "Stun Resist", 223 }, { "Strikethrough", 224 }, { "Heal Amount", 225 }, { "Spell Damage", 226 },
  { "Clairvoyance", 227 } }
local STAT_HEADS = { "Total", "Base", "Heroic", "Cap" }
local STAT_COLS = { 0.46, 0.62, 0.79, 1.0 }
local function charStats() return API.character.Stats and API.character.Stats() or {} end

local function thousands(v)
  if v == nil then return "-" end
  local n = tostring(math.floor(tonumber(v) or 0))
  local sign, digits = n:match("^(-?)(%d+)$")
  if not digits then return n end
  return sign .. digits:reverse():gsub("(%d%d%d)", "%1,"):reverse():gsub("^,", "")
end
local function colored(t)
  local v, r, g, b = API.character.Label(t)
  return v or "", r and { r, g, b, 1 } or nil
end
-- A label the stock client has none of ("Unknown...") comes only from a server's own client: nil then.
local function serverLabel(t)
  local v, col = colored(t)
  if v == "" or v:find("^Unknown") then return nil end
  return v, col
end

local function statSection(x, y, w, title)
  T.font(18)
  local _, th = ui.CalcTextSize("Ag")
  T.draw(x, y, title:upper(), C.accent)
  T.unfont()
  ui.DrawLine(x, y + th + T.px(3), x + w, y + th + T.px(3), C.accent[1], C.accent[2], C.accent[3], 0.3, 1)
  return y + th + T.px(10)
end
-- name, value [, colour [, note]] rows (a note, dim, before the value); returns the next y.
local function statRows(x, y, w, rows, lh)
  for i, r in ipairs(rows) do
    if i % 2 == 0 then T.rect(x - T.px(6), y - T.px(1), x + w + T.px(6), y + lh - T.px(3), C.ink, 0.03, T.px(4)) end
    local value = r[2] or ""
    local vw = ui.CalcTextSize(value)
    T.draw(x + w - vw, y, value, r[3] or C.text)
    local nw = 0
    if r[4] then
      nw = ui.CalcTextSize(r[4]) + T.px(14)
      T.draw(x + w - vw - nw, y, r[4], C.faint)
    end
    T.draw(x, y, T.fit(r[1], math.max(0, w - vw - nw - T.px(8))), C.dim)
    y = y + lh
  end
  return y
end
-- An attribute's or resist's row as drawn: { name, { { text, colour } x 4 } } (total, base, heroic, cap).
local function tableRows(rows)
  local out = {}
  for i, r in ipairs(rows) do
    local total, tc = colored(r[2])
    local base, bc = colored(r[3])
    local heroic = colored(r[4])
    local cap = colored(r[5])
    local hasHeroic = heroic ~= "" and heroic ~= "0"
    out[i] = { r[1], { { total, tc or C.text }, { base, bc or C.dim },
      { hasHeroic and heroic or "-", hasHeroic and C.gold or C.faint }, { cap, C.faint } } }
  end
  return out
end
local function statTable(x, y, w, rows, lh)
  T.font(15)
  for c, hd in ipairs(STAT_HEADS) do
    local tw = ui.CalcTextSize(hd)
    T.draw(x + w * STAT_COLS[c] - tw, y, hd, C.faint)
  end
  T.unfont()
  y = y + T.px(20)
  for i, r in ipairs(rows) do
    if i % 2 == 0 then T.rect(x - T.px(6), y - T.px(1), x + w + T.px(6), y + lh - T.px(3), C.ink, 0.03, T.px(4)) end
    T.draw(x, y, r[1], C.dim)
    for c, cell in ipairs(r[2]) do
      local tw = ui.CalcTextSize(cell[1])
      T.draw(x + w * STAT_COLS[c] - tw, y, cell[1], cell[2])
    end
    y = y + lh
  end
  return y
end

-- The page's rows, made again with the numbers (twice a second), not each frame.
local function buildStats(st)
  local m = {}
  local _, _, manaRaw = API.character.Gauge(2)
  m.pools = { { "Health", thousands(label(17)) .. " / " .. thousands(label(18)), nil,
    st.maxHpBase and ("no buffs " .. thousands(st.maxHpBase)) or nil } }
  if manaRaw ~= -1 then
    m.pools[#m.pools + 1] = { "Mana", thousands(label(124)) .. " / " .. thousands(label(125)), nil,
      st.maxManaBase and ("no buffs " .. thousands(st.maxManaBase)) or nil }
  end
  m.pools[#m.pools + 1] = { "Endurance", thousands(label(126)) .. " / " .. thousands(label(127)), nil,
    st.maxEnduranceBase and ("no buffs " .. thousands(st.maxEnduranceBase)) or nil }
  local function regenNote(base, eqtype)
    local combat = label(eqtype) -- (the game's combat regeneration: no resting bonus)
    if combat ~= "" then return "in combat " .. combat end
    return base and ("no items " .. thousands(base)) or nil
  end
  m.regen = { { "Health", thousands(st.hpRegen), C.hp, regenNote(st.hpRegenBase, 212) } }
  if manaRaw ~= -1 then m.regen[#m.regen + 1] = { "Mana", thousands(st.manaRegen), C.mana, regenNote(st.manaRegenBase, 213) } end
  m.regen[#m.regen + 1] = { "Endurance", thousands(st.enduranceRegen), C.endurance, regenNote(st.enduranceRegenBase, 214) }
  local ac, acc = colored(22)
  m.fight = { { "Armor class", ac, acc } }
  for _, s in ipairs({ { "Mitigation", 6668 }, { "Avoidance", 6667 } }) do
    local v, col = serverLabel(s[2])
    if v then m.fight[#m.fight + 1] = { s[1], v, col } end
  end
  local atk = label(23)
  if atk ~= "" then m.fight[#m.fight + 1] = { "Attack", atk } end
  m.fight[#m.fight + 1] = { "Defense", thousands(st.defense) }
  local haste = tonumber((label(211))) or 100
  m.fight[#m.fight + 1] = { "Haste", (haste - 100) .. "%", haste > 100 and C.good or nil }
  local xp, aa = API.character.Gauge(4) or 0, API.character.Gauge(5) or 0
  local wv, wc = colored(24)
  m.progress = { { "Level", label(2) .. (st.maxLevel and (" of " .. thousands(st.maxLevel)) or "") } }
  local title = label(74)
  if title ~= "" then m.progress[#m.progress + 1] = { "Title", title } end
  m.progress[#m.progress + 1] = { "Experience", string.format("%.2f%%", xp * 100), C.exp }
  m.progress[#m.progress + 1] = { "AA experience", string.format("%.2f%%", aa * 100), C.gold }
  m.progress[#m.progress + 1] = { "AA points", label(71) }
  m.progress[#m.progress + 1] = { "Weight", wv .. " / " .. label(25), wc }
  m.attrs, m.resists = tableRows(STAT_ROWS), tableRows(RESIST_ROWS)
  -- the item bonuses, "current / cap" for the capped ones
  local caps = st.bonusCaps or {}
  m.b1, m.b2 = {}, {}
  for i, b in ipairs(BONUS_ROWS) do
    local v, c = colored(b[2])
    local shown = v ~= "" and v ~= "0"
    if caps[b[2]] and v ~= "" then v = v .. " / " .. caps[b[2]] end
    local row = { b[1], v, shown and (c or C.text) or C.faint }
    if i <= math.ceil(#BONUS_ROWS / 2) then m.b1[#m.b1 + 1] = row else m.b2[#m.b2 + 1] = row end
  end
  return m
end
local statsModel = { at = -math.huge, m = nil }

-- The page in x0, y0 .. x1, y1.
local function statsPage(x0, y0, x1, y1)
  local now = ui.GetTime()
  if not statsModel.m or now - statsModel.at >= 0.5 or now < statsModel.at then
    statsModel.m, statsModel.at = buildStats(charStats()), now
  end
  local m = statsModel.m
  T.rect(x0, y0, x1, y1, C.sunken, 1, T.px(14))
  local p = T.px(20)
  local cw = x1 - x0 - 2 * p
  local colL = math.floor((cw - T.px(40)) * 0.42)
  local colR = cw - T.px(40) - colL
  local lx, rx = x0 + p, x0 + p + colL + T.px(40)
  T.font(18)
  local _, th = ui.CalcTextSize("Ag")
  local lh = th + T.px(6)
  -- left: pools, regeneration, defense and offense, progress
  local y = statSection(lx, y0 + p, colL, "Health, mana and endurance")
  y = statRows(lx, y, colL, m.pools, lh) + T.px(8)
  y = statSection(lx, y, colL, "Regeneration (per tick)")
  y = statRows(lx, y, colL, m.regen, lh) + T.px(8)
  y = statSection(lx, y, colL, "Defense and offense")
  y = statRows(lx, y, colL, m.fight, lh) + T.px(8)
  y = statSection(lx, y, colL, "Progress")
  statRows(lx, y, colL, m.progress, lh)
  -- right: attributes, resists, item bonuses
  local yr = statSection(rx, y0 + p, colR, "Attributes")
  yr = statTable(rx, yr, colR, m.attrs, lh) + T.px(8)
  yr = statSection(rx, yr, colR, "Resists")
  yr = statTable(rx, yr, colR, m.resists, lh) + T.px(8)
  yr = statSection(rx, yr, colR, "Item bonuses")
  local half = (colR - T.px(24)) / 2
  statRows(rx, yr, half, m.b1, lh)
  statRows(rx + half + T.px(24), yr, half, m.b2, lh)
  T.unfont()
end

-- The currencies from y in x0 .. x1, down to y1.
local function currencyList(x0, y, x1, y1, holding)
  local _, missing = API.windows.ChildState(INV, "AltCurr_DisplayMissingButton")
  if (missing == true) ~= holding then API.windows.ClickChild(INV, "AltCurr_DisplayMissingButton", "left") end
  local list = API.character.AltCurrencies(holding) or {}
  local _, crystals = API.windows.ChildState(INV, "IW_CrystalBalances")
  if crystals then
    local radiant = API.windows.Text(INV, "IW_GoodPoints")
    local ebon = API.windows.Text(INV, "IW_EvilPoints")
    list[#list + 1] = { name = "Radiant Crystals", count = tonumber(radiant), crystal = "IW_CreateRadiant" }
    list[#list + 1] = { name = "Ebon Crystals", count = tonumber(ebon), crystal = "IW_CreateEbon" }
    list[#list + 1] = { name = "Reclaim All Crystals", action = "IW_ReclaimCrystals" }
  end
  local wx, wy = ui.GetWindowPos()
  ui.SetCursorPos(x0 - wx, y - wy)
  T.heading("Currencies")
  if #list == 0 then
    T.font(18)
    T.draw(x0, select(2, ui.GetCursorScreenPos()), "None", C.faint)
    T.unfont()
    return false
  end
  local rowH = 56
  local _, ly = ui.GetCursorScreenPos()
  local visible = math.max(1, math.floor((y1 - ly + T.px(10)) / (T.px(rowH) + T.px(10))))
  local function act(i, reclaim)
    local entry = list[i]
    if entry.action then
      API.windows.ClickChild(INV, entry.action, "left")
    elseif entry.crystal then
      if not reclaim then API.windows.ClickChild(INV, entry.crystal, "left") end
    else
      API.windows.ListClick(INV, CURRENCY_LIST, i - 1, "left")
      API.windows.ClickChild(INV, reclaim and "AltCurr_ReclaimButton" or "AltCurr_CreateItemButton", "left")
    end
  end
  local focused = W.list("##currency", currencies, #list, visible, rowH, x1 - x0, function(i, rx0, ry0, rx1, ry1)
    local c = list[i]
    if c.action then
      T.font(19)
      T.textIn(rx0 + T.px(14), ry0, rx1 - T.px(14), ry1, c.name, C.text, 0)
      T.unfont()
      return
    end
    local none = (c.count or 0) == 0
    local s = ry1 - ry0 - T.px(12)
    T.itemIcon(c.icon or 0, rx0 + T.px(8), ry0 + T.px(6), rx0 + T.px(8) + s, ry0 + T.px(6) + s, none and 0.4 or 1)
    T.font(19)
    local count = tostring(c.count or 0)
    local cw = ui.CalcTextSize(count)
    T.textIn(rx0 + s + T.px(18), ry0, rx1 - cw - T.px(24), ry1, T.fit(c.name or "", rx1 - rx0 - s - cw - T.px(44)),
      none and C.faint or C.text, 0)
    T.textIn(rx1 - cw - T.px(14), ry0, rx1 - T.px(14), ry1, count, none and C.faint or C.gold, 1)
    T.unfont()
  end, function(i)
    act(i, holding)
  end)
  -- X: Reclaim with nothing held, every item of the focused currency carried (the window refuses one with no item)
  if focused and not holding and not list[focused].action and W.pressed("x") then
    act(focused, true)
  end
  return focused ~= nil
end

ui.window("Inventory", function()
  if not W.shown(INV) then return end
  T.frame()
  local held = API.inventory.Item(API.inventory.CursorSlot or 33)
  local holding = held ~= nil
  if not holding then destroyQ.confirm = nil end -- (the question is about the held item)
  local hints = destroyQ.confirm and { { "a", "Select" }, { "b", "Cancel" } }
      or customizationFocused and { { "a", "Select" }, { "b", page == "stats" and "Back" or "Close" } }
      or holding and { { "a", currencyFocused and "Reclaim" or "Place" }, { "x", "Put away" }, { "lb", "Destroy" }, { "rb", "Drop" }, { "y", "Details" }, { "b", "Close" } }
      or currencyFocused and { { "a", "Claim" }, { "x", "Reclaim all" }, { "b", "Close" } }
      or markHint and { { "a", "Pick up" }, { "x", "Use" }, { "y", "Details" }, { "lb", "Assign to slot" }, { "rt", markHint }, { "b", "Close" } }
      or { { "a", "Pick up" }, { "x", "Use" }, { "y", "Details" }, { "lb", "Assign to slot" }, { "b", "Close" } }
  if W.begin("Inventory", { w = 1700, h = 980, title = "Inventory", hints = hints }) then
    if not W.confirm(destroyQ) then
      local x0, y0, x1, y1 = W.area()
      local wx, wy = ui.GetWindowPos()
      local leftW, rightW = T.px(400), T.px(380)
      local midX = x0 + leftW + T.px(40)
      local sheetY = sheet(x0, y0, x0 + leftW)
      local shroud = API.windows.Text(INV, "ShroudModeLabel") or ""
      if shroud ~= "" then
        T.draw(x0, sheetY + T.px(8), shroud, C.accent)
        sheetY = sheetY + T.px(33)
      end
      local actionY = sheetY + T.px(8) - wy
      local dyeW, actionGap = T.px(90), T.px(8)
      local appearanceW = leftW - dyeW - actionGap
      ui.SetCursorPos(x0 - wx, actionY)
      local faceClicked, faceFocused, _, ay0, ax1, ay1 = T.button("##facepick", APPEARANCE, appearanceW, T.px(51), APPEARANCE_BUTTON, pad)
      icons.Draw(APPEARANCE, ax1 - T.px(28), (ay0 + ay1) / 2, T.px(24), C.text)
      if faceClicked then API.windows.ClickChild(INV, "IW_FacePick", "left") end
      ui.SameLine(0, actionGap)
      local dyeClicked, dyeFocused = T.button("##IW_Tinting", "Dye", dyeW, T.px(51), nil, pad)
      if dyeClicked then API.windows.ClickChild(INV, "IW_Tinting", "left") end
      sheetY = sheetY + T.px(58)
      -- the Stats page, and the Advanced Inventory (Hailstone: InventoryManagerWnd)
      ui.SetCursorPos(x0 - wx, sheetY + T.px(8) - wy)
      local halfW = (leftW - actionGap) / 2
      local statsClicked, statsFocused = T.button("##statspage", page == "stats" and "Items" or "Stats", halfW, T.px(51), nil, pad)
      if statsClicked then page = page == "stats" and "items" or "stats" end
      ui.SameLine(0, actionGap)
      local advClicked, advFocused = T.button("##advinv", "Advanced", halfW, T.px(51),
        { primary = API.windows.Shown("InventoryManagerWnd") == true }, pad)
      if advClicked then API.windows.Show("InventoryManagerWnd", not API.windows.Shown("InventoryManagerWnd")) end
      customizationFocused = faceFocused or dyeFocused or statsFocused or advFocused
      sheetY = sheetY + T.px(58)
      if API.windows.ChildShown(INV, "ShroudProgressButton") == true then
        ui.SetCursorPos(x0 - wx, sheetY + T.px(8) - wy)
        if T.button("##shroudProgress", "Shroud Progress", leftW, T.px(51), {}, pad) then
          API.windows.ClickChild(INV, "ShroudProgressButton", "left")
        end
        sheetY = sheetY + T.px(58)
      end
      currencyFocused = currencyList(x0, sheetY + T.px(16), x0 + leftW, y1, held ~= nil)
      local focusedItem, focusedWhere, focusedSlot, focusedBag, focusedMark
      if held and W.pressed("lb") then
        -- (LB is "previous page" in other windows: with Fast Item Destroy on, the game would not ask, so this does)
        if (API.settings.Option("fast_item_destroy") or 0) ~= 0 then
          destroyQ.confirm = { "Destroy " .. (held.name or "the held item") .. "?", function()
            API.windows.ClickChild(INV, "IW_Destroy", "left")
          end }
        else
          API.windows.ClickChild(INV, "IW_Destroy", "left")
        end
      end
      if held and W.pressed("rb") and API.gamepad and API.gamepad.DropCursor then API.gamepad.DropCursor() end
      local size, gap = T.px(84), T.px(10)
      local bagName -- (a slot in the open bag is named "<bag>, slot <n>" only when it has the focus)
      local function slotAt(id, slot, bag, item, where, sz)
        local clicked, focused, sx0, sy0, sx1, sy1 = T.slot(id, item, sz or size, { label = bag == nil and where or nil }, pad)
        M.Draw(sx0, sy0, sx1, sy1, item)
        if focused then
          focusedItem, focusedWhere = item, where or (bagName .. ", slot " .. (bag + 1))
          if item and not held then
            if W.pressed("rt") then M.Cycle(item) end -- Hailstone: the item's mark (Keep, Sell, none)
            focusedMark = M.CycleHint(item)
          end
          focusedSlot, focusedBag = slot, bag
          if bag == nil and slot >= 23 and slot <= 32 and item and (item.bagSlots or 0) > 0 then openBag = slot end
          if W.pressed("x") then
            if held then API.chat.Submit(1, "/autoinventory") else API.inventory.ClickSlot(slot, bag, "rightup") end
          end
          if W.pressed("y") and item then API.inventory.ClickSlot(slot, bag, "rightheld") end
          -- the item on a hot button (the game's left button held on the slot: an item link that follows the item)
          if not held and item and W.pressed("lb") then
            AS.start(item.name, function() return API.inventory.ClickSlot(slot, bag, "leftheld") end, "Inventory")
          end
          if held then -- what A would put here: the held item's icon at the slot's corner
            T.itemIcon(held.icon, sx1 - T.px(30), sy0 - T.px(14), sx1 + T.px(10), sy0 + T.px(26))
          end
        end
        if clicked then API.inventory.ClickSlot(slot, bag, "left") end
        if ui.IsItemClicked(ui.Mouse.Right) then API.inventory.ClickSlot(slot, bag, "rightup") end
      end
      if page == "stats" then
        statsPage(midX, y0, x1, y1)
      else
        -- equipment
        ui.SetCursorPos(midX - wx, y0 - wy)
        T.heading("Equipment")
        for _, row in ipairs(WORN_ROWS) do
          ui.SetCursorPos(midX - wx, select(2, ui.GetCursorScreenPos()) - wy)
          for i, slot in ipairs(row) do
            if i > 1 then ui.SameLine(0, gap) end
            slotAt(SLOT_IDS[slot], slot, nil, API.inventory.Item(slot), slotName(slot))
          end
        end
        -- the bag slots
        ui.SetCursorPos(midX - wx, select(2, ui.GetCursorScreenPos()) + T.px(10) - wy)
        T.heading("Bags")
        ui.SetCursorPos(midX - wx, select(2, ui.GetCursorScreenPos()) - wy)
        local bsize = T.px(76)
        for slot = 23, 32 do
          if slot > 23 then ui.SameLine(0, T.px(8)) end
          slotAt(SLOT_IDS[slot], slot, nil, API.inventory.Item(slot), slotName(slot), bsize)
        end
        -- the open bag's contents (the first bag until one is focused); read after the slots' clicks above
        local bag = openBag and API.inventory.Item(openBag)
        if not (bag and (bag.bagSlots or 0) > 0) then
          openBag = nil
          for slot = 23, 32 do
            local it = API.inventory.Item(slot)
            if it and (it.bagSlots or 0) > 0 then
              openBag, bag = slot, it
              break
            end
          end
        end
        if bag and (bag.bagSlots or 0) > 0 then
          ui.SetCursorPos(midX - wx, select(2, ui.GetCursorScreenPos()) + T.px(10) - wy)
          T.heading(bag.name)
          bagName = bag.name
          local per = 10
          for i = 0, bag.bagSlots - 1 do
            if i % per == 0 then ui.SetCursorPos(midX - wx, select(2, ui.GetCursorScreenPos()) - wy) else ui.SameLine(0, T.px(8)) end
            slotAt(bagId(openBag, i), openBag, i, API.inventory.Item(openBag, i), nil, bsize)
          end
          -- Hailstone: Stack and Sort of all your bags (hs.SortItems "inventory"), as the modern pack's
          ui.SetCursorPos(midX - wx, select(2, ui.GetCursorScreenPos()) + T.px(6) - wy)
          local job = M.JobText()
          toolOpts.disabled = job ~= nil
          if T.button("##invstack", "Stack", T.px(160), T.px(54), toolOpts, pad) then M.Run("inventory", "stack") end
          ui.SameLine(0, T.px(8))
          if T.button("##invsort", "Sort", T.px(160), T.px(54), toolOpts, pad) then M.Run("inventory", "sort") end
          local tx, ty = ui.GetItemRect()
          local line = job or M.Note()
          if line then
            T.font(18)
            T.textIn(tx + T.px(176), ty, x1 - rightW - T.px(24), ty + T.px(54), T.fit(line, x1 - rightW - tx - T.px(200)), job and C.dim or C.bad, 0)
            T.unfont()
          end
        else
          openBag = nil
        end
        -- the right column: the focused item, what is held
        local rx0 = x1 - rightW
        local holdH = held and T.px(110) or 0
        I.summary(focusedItem, focusedWhere, rx0, y0, x1, y1 - holdH - (held and T.px(12) or 0),
          focusedItem and focusedSlot and API.compare.Item(focusedSlot, focusedBag) or nil)
        if held then
          local hy0 = y1 - holdH
          T.rect(rx0, hy0, x1, y1, C.accent, 0.16, T.px(14))
          T.outline(rx0, hy0, x1, y1, C.accent, 0.6, T.px(14), T.px(2))
          local s = T.px(64)
          T.itemIcon(held.icon, rx0 + T.px(16), hy0 + (holdH - s) / 2, rx0 + T.px(16) + s, hy0 + (holdH + s) / 2)
          T.font(17)
          T.draw(rx0 + T.px(96), hy0 + T.px(18), "HOLDING", C.accent)
          T.unfont()
          T.font(21)
          T.draw(rx0 + T.px(96), hy0 + T.px(44), T.fit(held.name or "", x1 - rx0 - T.px(110)))
          T.unfont()
          T.font(16)
          T.draw(rx0 + T.px(96), hy0 + T.px(76), "A place  X put away  LB destroy  RB drop", C.dim)
          T.unfont()
        end
      end
      markHint = focusedMark
    end
  end
  local close = W.back(W.finish(), destroyQ)
  if close and page == "stats" then page, close = "items", false end -- (B leaves the Stats page first)
  if close then API.windows.Show(INV, false) end
end)
