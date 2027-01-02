-- Advanced Inventory (gamepad pack): stands in for Hailstone's InventoryManagerWnd (the modern pack's
-- inventorymanager.lua), so /finditem and /advi, the inventory's Advanced button and the main menu's tile open it.
-- Everything the character has, worn, carried, banked and in the shared bank, in one list (hs.AllItems):
--   * the row of filters along the top: Search (a name on the on-screen keyboard), Place, Kind, Mark and Sort step
--     through their choices on A; Stat (hs.ItemStats: the items that have it, with its column, sorted by it) and Flags
--     (usable by you, magic, lore, no trade, temporary, stackable, sellable) open a list with how many items each
--     choice would show; Order turns the sort around; Clear puts every filter back. LB / RB step the Place too;
--   * the list: A selects a row (or takes it out of the selection), X opens the row's actions (Keep, Sell, pick up,
--     use or open, open its bag, show only that name), Y shows its details, RT steps its mark (Keep, Sell, none:
--     lib/itemmarks.lua). A banked item moves only while the bank is open; the bank as last seen not at all;
--   * the column on the right: the focused item, then with a selection its bulk actions (hs.BulkItems: Sell at an
--     open merchant, Tribute at an open tribute master, Withdraw from the open bank, Destroy; each asked first, and
--     only if the selected items are still the same ones), else Sell marked (at an open merchant: hs.SellJunk),
--     Stack and Sort of your bags, Select all shown and Keep all shown; while a job runs, its progress and Stop;
--   * /finditem <text> opens it searching for that, the filters cleared (hs.TakeItemSearch).
-- The filters and sort are kept in this pack's settings ("advinv.*", the modern pack's keys in its own file).
local API = hs.UI
local T = dofile("lib/theme.lua")
local pad = dofile("lib/pad.lua")
local W = dofile("lib/window.lua")
local I = dofile("lib/items.lua")
local K = dofile("lib/keyboard.lua")
local M = dofile("lib/itemmarks.lua")
local C = T.C

local SCREEN = "InventoryManagerWnd"

local PLACES = { { "all", "Everything" }, { "worn", "Equipped" }, { "carried", "Carried" }, { "bank", "Bank" },
  { "shared", "Shared bank" } }
local PLACE_RANK = { worn = 1, carried = 2, bank = 3, shared = 4 }
local KINDS = { { "all", "All kinds" }, { "weapons", "Weapons" }, { "armor", "Armor and jewelry" },
  { "containers", "Containers" }, { "tradeskill", "Tradeskill" }, { "food", "Food and drink" },
  { "potions", "Potions and poisons" }, { "spells", "Spells and tomes" }, { "augments", "Augments" },
  { "other", "Other" } }
local KIND_NAME = {}
for _, k in ipairs(KINDS) do KIND_NAME[k[1]] = k[2] end
local MARKS = { { "any", "Any" }, { "keep", "Keep" }, { "sell", "Sell" }, { "none", "Unmarked" } }
local FLAGS = { { "usable", "Usable by me" }, { "magic", "Magic" }, { "lore", "Lore" }, { "notrade", "No Trade" },
  { "temporary", "Temporary" }, { "stackable", "Stackable" }, { "sellable", "Sellable" } }
local FLAG_TEST = {
  usable = function(it) return it.usable end,
  magic = function(it) return it.magic end,
  lore = function(it) return it.lore end,
  notrade = function(it) return it.noTrade end,
  temporary = function(it) return it.temporary end,
  stackable = function(it) return it.stackable end,
  sellable = function(it) return it.sellable end,
}
-- The sorts: text A to Z first, numbers largest first (Order turns either around).
local SORTS = { "Place", "Name", "Level", "Stat", "Quantity", "Value", "Weight" }
local SORT_OK, SORT_DESC_FIRST = {}, { Level = true, Stat = true, Quantity = true, Value = true, Weight = true }
for _, m in ipairs(SORTS) do SORT_OK[m] = true end

local STATS, STAT_LABEL = nil, {}
local function stats()
  if not STATS then
    STATS = API.inventory.ItemStats and API.inventory.ItemStats() or {}
    for _, st in ipairs(STATS) do STAT_LABEL[st[1]] = st[2] end
  end
  return STATS
end

-- ---------------------------------------------------------------- settings
local function setting(key, default)
  local v = ui.GetSetting("advinv." .. key)
  if v == nil or v == "" then return default end
  if type(default) == "boolean" then return v == "1" end
  return v
end
local function setSetting(key, v)
  ui.SetSetting("advinv." .. key, type(v) == "boolean" and (v and "1" or "0") or tostring(v))
end

local cfg = { flags = {} }
local function readSettings()
  cfg.place = setting("place", "all")
  cfg.kind = setting("kind", "all")
  cfg.mark = setting("mark", "any")
  cfg.sort = setting("sort", "Place")
  if not SORT_OK[cfg.sort] then cfg.sort = "Place" end
  cfg.desc = setting("desc", false)
  stats()
  cfg.stat = setting("stat", "")
  if cfg.stat ~= "" and not STAT_LABEL[cfg.stat] then cfg.stat = "" end
  if cfg.sort == "Stat" and cfg.stat == "" then cfg.sort = "Place" end
  for _, f in ipairs(FLAGS) do cfg.flags[f[1]] = setting("flag." .. f[1], false) end
end

-- The window's state, kept across a reload of the script (the tests read it): the search, the selection (by place,
-- with each item's id, serial and quantity when it was picked: a changed instance or stack loses its selection),
-- the open list (picker "stat" / "flags"), the row's action menu, the question before a bulk action.
GP_ADVINV = GP_ADVINV or { search = "", sel = { places = {}, n = 0 }, picker = nil, menu = nil }
local G = GP_ADVINV
local sel = G.sel
local kb = K.new()
local list = { offset = 0 }   -- W.list state: the items
local pickList = { offset = 0 } -- W.list state: the Stat / Flags picker
local menuList = { offset = 0 } -- W.list state: the row's actions
local side = {} -- W.toSide
local ask = {}  -- W.confirm state
local deferred = {} -- a click run once A is up (W.deferred: a stack's quantity dialog)

-- ---------------------------------------------------------------- the items
local data = { rows = {}, inv = -1, keep = -1, at = -100, stamp = 0 }

local function kindOf(it)
  if (it.bagSlots or 0) > 0 then return "containers" end
  local c = it.category or ""
  if KIND_NAME[c] and c ~= "all" then return c end
  return "other"
end

-- Where a row is ("Backpack, slot 3", "Bank 4").
local function placeText(r)
  if r.where == "worn" then return API.inventory.SlotName(r.slot) or "Worn" end
  if r.where == "carried" then
    if r.sub >= 0 then return (r.bag or "Bag") .. ", slot " .. (r.sub + 1) end
    return "General " .. (r.slot - 22)
  end
  local top = (r.where == "shared" and "Shared bank " or "Bank ") .. (r.slot + 1)
  if r.sub >= 0 then top = top .. ": " .. (r.bag or "Bag") .. ", slot " .. (r.sub + 1) end
  if r.stale then top = top .. " (as last seen)" end
  return top
end

-- Read again when the inventory or the marks change, and each second (an item's charges, the bank's slots).
local function refresh()
  local inv, keep = API.inventory.ItemsRevision()
  local now = ui.GetTime()
  if inv == data.inv and keep == data.keep and now - data.at < 1 and now >= data.at then return end
  data.inv, data.keep, data.at = inv, keep, now
  data.rows = API.inventory.AllItems() or {}
  for i, r in ipairs(data.rows) do
    local it = r.item
    r._order = i
    r._lname = (it.name or ""):lower()
    r._kind = kindOf(it)
    r._place = placeText(r)
    local loose = r.sub < 0 and (it.bagSlots or 0) == 0
    r._placeKey = (PLACE_RANK[r.where] or 9) * 1000000 + (loose and 0 or 100000) + r.slot * 100 + (r.sub + 1)
    r._count = it.stackable and it.count or 1
    r._value = (it.value or 0) * r._count
    r._weight = (it.weight or 0) * r._count
    r._stats = it.stats or {}
    r._level = math.max(it.reqLevel or 0, it.recLevel or 0)
    r._name = it.stackable and (it.count or 1) > 1 and ((it.name or "") .. " x" .. it.count) or (it.name or "")
  end
  data.stamp = data.stamp + 1
end

local function quantity(it) return it.stackable and (it.count or 1) or 1 end
local function matches(snapshot, it)
  return type(snapshot) == "table" and it ~= nil and snapshot.id == it.id and snapshot.serial == it.serial
    and snapshot.quantity == quantity(it)
end
local function selected(r) return matches(sel.places[r.place], r.item) end
local function selClear() sel.places, sel.n = {}, 0 end
local function selSet(r, on)
  if on == selected(r) then return end
  if on then
    if sel.places[r.place] == nil then sel.n = sel.n + 1 end
    sel.places[r.place] = { id = r.item.id, serial = r.item.serial, quantity = quantity(r.item) }
  else
    if sel.places[r.place] ~= nil then sel.n = sel.n - 1 end
    sel.places[r.place] = nil
  end
end
local function selPrune(rows)
  local keep, n = {}, 0
  for _, r in ipairs(rows) do
    if selected(r) then keep[r.place], n = sel.places[r.place], n + 1 end
  end
  sel.places, sel.n = keep, n
end

-- The rows shown, sorted, and how many each choice of the filters would show with the others as they are: kept until
-- the items, the marks, the search or a choice change.
local view = { rows = {}, counts = { place = {}, kind = {}, mark = {}, flag = {}, stat = {} } }
local viewKey = { flags = {} }
local function viewCurrent()
  local k = viewKey
  if not k.set or k.stamp ~= data.stamp or k.marks ~= M.MarksStamp() or k.keep ~= data.keep or k.search ~= G.search
      or k.place ~= cfg.place or k.kind ~= cfg.kind or k.mark ~= cfg.mark or k.sort ~= cfg.sort or k.desc ~= cfg.desc
      or k.stat ~= cfg.stat then
    return false
  end
  for _, f in ipairs(FLAGS) do
    if k.flags[f[1]] ~= (cfg.flags[f[1]] and true or false) then return false end
  end
  return true
end
local function viewNoteKey()
  local k = viewKey
  k.set, k.stamp, k.marks, k.keep, k.search = true, data.stamp, M.MarksStamp(), data.keep, G.search
  k.place, k.kind, k.mark, k.sort, k.desc, k.stat = cfg.place, cfg.kind, cfg.mark, cfg.sort, cfg.desc, cfg.stat
  for _, f in ipairs(FLAGS) do k.flags[f[1]] = cfg.flags[f[1]] and true or false end
end

local sortKeys, sortDesc = {}, false
local function bySort(a, b)
  local ka, kb2 = sortKeys[a], sortKeys[b]
  if ka ~= kb2 then
    if sortDesc then return ka > kb2 end
    return ka < kb2
  end
  if a._lname ~= b._lname then return a._lname < b._lname end
  return a._order < b._order
end

local function shownRows()
  if viewCurrent() then return view end
  viewNoteKey()
  local q = G.search:lower()
  local counts = { place = { all = 0 }, kind = { all = 0 }, mark = { any = 0 }, flag = {}, stat = { [""] = 0 } }
  local rows = {}
  for _, r in ipairs(data.rows) do
    local it = r.item
    local m = M.Mark(it)
    local okSearch = q == "" or r._lname:find(q, 1, true) ~= nil
    local okPlace = cfg.place == "all" or r.where == cfg.place
    local okKind = cfg.kind == "all" or r._kind == cfg.kind
    local okMark = cfg.mark == "any" or m == cfg.mark
    local okStat = cfg.stat == "" or r._stats[cfg.stat] ~= nil
    local okFlags = true
    for _, f in ipairs(FLAGS) do
      if cfg.flags[f[1]] and not FLAG_TEST[f[1]](it) then okFlags = false end
    end
    if okSearch then
      if okKind and okMark and okFlags and okStat then
        counts.place[r.where] = (counts.place[r.where] or 0) + 1
        counts.place.all = counts.place.all + 1
      end
      if okPlace and okMark and okFlags and okStat then
        counts.kind[r._kind] = (counts.kind[r._kind] or 0) + 1
        counts.kind.all = counts.kind.all + 1
      end
      if okPlace and okKind and okFlags and okStat then
        counts.mark[m] = (counts.mark[m] or 0) + 1
        counts.mark.any = counts.mark.any + 1
      end
      if okPlace and okKind and okMark and okFlags then
        counts.stat[""] = counts.stat[""] + 1
        for k in pairs(r._stats) do counts.stat[k] = (counts.stat[k] or 0) + 1 end
      end
      if okPlace and okKind and okMark and okStat then
        for _, f in ipairs(FLAGS) do
          if FLAG_TEST[f[1]](it) then
            local rest = true
            for _, g in ipairs(FLAGS) do
              if g[1] ~= f[1] and cfg.flags[g[1]] and not FLAG_TEST[g[1]](it) then rest = false end
            end
            if rest then counts.flag[f[1]] = (counts.flag[f[1]] or 0) + 1 end
          end
        end
      end
    end
    if okSearch and okPlace and okKind and okMark and okFlags and okStat then rows[#rows + 1] = r end
  end
  local mode = cfg.sort
  sortKeys, sortDesc = {}, cfg.desc
  for _, r in ipairs(rows) do
    local k
    if mode == "Name" then k = r._lname
    elseif mode == "Value" then k = r._value
    elseif mode == "Weight" then k = r._weight
    elseif mode == "Quantity" then k = r._count
    elseif mode == "Level" then k = r._level
    elseif mode == "Stat" then k = r._stats[cfg.stat] or 0
    else k = r._placeKey end
    sortKeys[r] = k
  end
  table.sort(rows, bySort)
  view.rows, view.counts = rows, counts
  selPrune(rows)
  view.labelsStale = true
  return view
end

-- ---------------------------------------------------------------- formats
local COINS = { { 1000, "p" }, { 100, "g" }, { 10, "s" }, { 1, "c" } }
-- The two largest coins of a copper amount ("12p 4g"); "" for none.
local moneyText = {}
local function money(cp)
  cp = math.floor(cp or 0)
  if cp <= 0 then return "" end
  local t = moneyText[cp]
  if t then return t end
  local parts, left = {}, cp
  for _, c in ipairs(COINS) do
    local n = left // c[1]
    if c[1] == 1000 then left = left % 1000 else left = left % c[1]; n = n % 10 end
    if n > 0 and #parts < 2 then parts[#parts + 1] = n .. c[2] end
  end
  t = table.concat(parts, " ")
  moneyText[cp] = t
  return t
end

local function statText(v)
  if v == nil then return "" end
  if v == math.floor(v) then return tostring(math.floor(v)) end
  return string.format("%.1f", v)
end

-- ---------------------------------------------------------------- acting on an item
local function bankOpen() return API.windows.Shown("BankWnd") == true or API.windows.Shown("BigBankWnd") == true end
local function banked(r) return r.where == "bank" or r.where == "shared" end
local function reach(r) return not banked(r) or (bankOpen() and not r.stale) end
local function slotClick(r, button)
  local sub = r.sub >= 0 and r.sub or nil
  if banked(r) then return API.inventory.BankSlotClick(r.slot, sub, button, r.where == "shared") end
  return API.inventory.ClickSlot(r.slot, sub, button)
end
-- Why a banked row cannot be reached, for the note.
local function unreachable(r)
  M.SetNote(r.stale and "That is your bank as you last saw it: visit a banker to move or use it."
    or ("That is in your " .. (r.where == "shared" and "shared bank" or "bank") .. ": open the bank to move or use it."))
end

local function filtersOn()
  if cfg.place ~= "all" or cfg.kind ~= "all" or cfg.mark ~= "any" or cfg.stat ~= "" then return true end
  for _, f in ipairs(FLAGS) do if cfg.flags[f[1]] then return true end end
  return false
end
local function resetFilters()
  setSetting("place", "all")
  setSetting("kind", "all")
  setSetting("mark", "any")
  setSetting("stat", "")
  if cfg.sort == "Stat" then setSetting("sort", "Place") setSetting("desc", false) end
  for _, f in ipairs(FLAGS) do setSetting("flag." .. f[1], false) end
  G.search = ""
end
local function setStat(key)
  setSetting("stat", key)
  if key ~= "" then
    setSetting("sort", "Stat")
    setSetting("desc", true)
  elseif cfg.sort == "Stat" then
    setSetting("sort", "Place")
    setSetting("desc", false)
  end
end
-- The next of `choices` ({ { key, label } }) after `current`.
local function nextOf(choices, current, step)
  for i, c in ipairs(choices) do
    if c[1] == current then return choices[(i - 1 + (step or 1)) % #choices + 1][1] end
  end
  return choices[1][1]
end
local function labelOf(choices, key)
  for _, c in ipairs(choices) do if c[1] == key then return c[2] end end
  return key
end
local function nextSort()
  for i, m in ipairs(SORTS) do
    if m == cfg.sort then
      local n = SORTS[i % #SORTS + 1]
      if n == "Stat" and cfg.stat == "" then n = SORTS[(i + 1) % #SORTS + 1] end
      return n
    end
  end
  return "Place"
end
local function flagsText()
  local n, first = 0, nil
  for _, f in ipairs(FLAGS) do
    if cfg.flags[f[1]] then
      n = n + 1
      first = first or f[2]
    end
  end
  if n == 0 then return "Any" end
  if n == 1 then return first end
  return n .. " on"
end

-- ---------------------------------------------------------------- the bulk actions
local BULK = {
  withdraw = { word = "Withdraw", verb = "Withdraw" },
  sell = { word = "Sell", verb = "Sell" },
  tribute = { word = "Tribute", verb = "Donate" },
  destroy = { word = "Destroy", verb = "Destroy" },
}
local BULK_MODES = { "sell", "tribute", "withdraw", "destroy" }
local function selPlaces(v)
  local out = {}
  for _, r in ipairs(v.rows) do
    if selected(r) then out[#out + 1] = r.place end
  end
  return out
end
-- The dry runs (a plan over every selected place each), kept while the places, the inventory, the marks and the job
-- read the same, and for at most a quarter second (a merchant or the bank opening changes the answers too).
local bulkDry = { at = -math.huge, places = nil, inv = nil, keep = nil, busy = nil, n = {}, err = {} }
local function bulkDryRuns(places, busy)
  local c = bulkDry
  local inv, keep = API.inventory.ItemsRevision()
  local now = ui.GetTime()
  local same = c.places ~= nil and #c.places == #places and c.inv == inv and c.keep == keep and c.busy == busy
    and now - c.at < 0.25 and now >= c.at
  if same then
    for i = 1, #places do
      if places[i] ~= c.places[i] then same = false break end
    end
  end
  if not same then
    c.at, c.places, c.inv, c.keep, c.busy = now, places, inv, keep, busy
    for _, mode in ipairs(BULK_MODES) do c.n[mode], c.err[mode] = API.inventory.BulkItems(mode, places, true) end
  end
  return c.n, c.err
end
-- Asks, then runs `mode` on the selected places if they still hold the same items (read afresh at the Yes).
local function bulkAsk(mode, places)
  local n, err, plan = API.inventory.BulkItems(mode, places, true, true)
  if err or n == 0 or not plan then
    M.SetNote(err or "The selected items changed. Select them again.")
    return
  end
  local snapshots, labels, rows, eligible = {}, {}, {}, {}
  for _, p in ipairs(places) do
    local s = sel.places[p]
    snapshots[p] = { id = s.id, serial = s.serial, quantity = s.quantity }
  end
  for _, r in ipairs(data.rows) do
    if selected(r) then labels[r.place] = r._name .. " (" .. r._place .. ")" end
  end
  for _, p in ipairs(plan) do
    eligible[p] = true
    rows[#rows + 1] = labels[p]
  end
  local skipped = mode == "withdraw" and "Skipped or inside a bag" or "Skipped"
  for _, p in ipairs(places) do
    if not eligible[p] then rows[#rows + 1] = skipped .. ": " .. labels[p] end
  end
  local b = BULK[mode]
  local text = string.format("%s %d item%s?%s", b.verb, n, n == 1 and "" or "s",
    (mode == "destroy" or mode == "tribute") and " This cannot be undone." or "")
  ask.confirm = { text, function()
    local live = {}
    for _, r in ipairs(API.inventory.AllItems() or {}) do live[r.place] = r.item end
    for _, p in ipairs(places) do
      if not matches(snapshots[p], live[p]) then
        selClear()
        M.SetNote("The selected items changed. Select them again.")
        return
      end
    end
    -- A job can only use the reviewed places, even if a previously skipped row becomes eligible.
    if API.inventory.BulkItems(mode, plan, true) ~= #plan then
      selClear()
      M.SetNote("The selected items changed. Select them again.")
      return
    end
    local _, why = API.inventory.BulkItems(mode, plan)
    M.SetNote(why)
    if not why then selClear() end
  end, rows = rows, summary = #places > n and (skipped .. ": " .. (#places - n)) or "" }
end

-- ---------------------------------------------------------------- the row's actions (X)
local menuRows = {} -- { label, fn } made when the menu opens
local function openMenu(r)
  local it = r.item
  menuRows = {}
  local function add(text, fn, enabled) menuRows[#menuRows + 1] = { text, fn, enabled ~= false } end
  local kept, sell = M.Kept(it), M.Junk(it)
  add(kept and "Remove Keep" or "Keep (never destroy, drop, trade, sell)", function() M.SetKeep(it, not kept) end)
  add(sell and "Remove the Sell mark" or (it.sellable and "Mark to sell" or "Mark to sell (merchants will not buy it)"),
    function() M.SetSell(it, not sell) end, sell or it.sellable == true)
  add(selected(r) and "Take out of the selection" or "Select", function() selSet(r, not selected(r)) end)
  add("Pick up", function()
    if not reach(r) then return unreachable(r) end
    W.deferred(deferred, function() slotClick(r, "left") end)
  end)
  add((it.bagSlots or 0) > 0 and "Open" or "Use", function()
    if not reach(r) then return unreachable(r) end
    slotClick(r, "rightup")
  end)
  if r.sub >= 0 and r.where ~= "shared" then
    add("Open its bag", function()
      if not reach(r) then return unreachable(r) end
      API.inventory.PlaceClick(r.place, "open")
    end)
  end
  add("Show only \"" .. (it.name or "") .. "\"", function()
    G.search = it.name or ""
    list.offset, list.focusNext = 0, 1
  end)
  G.menu = { place = r.place, name = it.name or "", where = r._place, item = it }
  menuList.offset, menuList.focusNext = 0, 1
end

-- ---------------------------------------------------------------- pieces
local FILTER_OPTS = { sub = "", align = 0, primary = false }
local function filterButton(id, label, value, w, h, on)
  FILTER_OPTS.sub, FILTER_OPTS.primary = value, on == true
  local clicked = T.button(id, label, w, h, FILTER_OPTS, pad)
  ui.SameLine(0, T.px(10))
  return clicked
end

-- A mark badge in x1 - w .. x1 (right aligned), vertically centred in y0 .. y1.
local function markBadge(x1, y0, y1, it)
  local m = M.Mark(it)
  if m == "keep" then
    local h = T.px(22)
    M.Shield(x1 - h * 0.8, (y0 + y1 - h) / 2, h, C.good)
  elseif m == "sell" then
    T.font(15)
    T.textIn(x1 - T.px(46), y0, x1, y1, "SELL", C.bad, 1)
    T.unfont()
  end
end

local function drawRow(v, i, rx0, ry0, rx1, ry1, statW)
  local r = v.rows[i]
  local it = r.item
  local s = ry1 - ry0 - T.px(12)
  local ix = rx0 + T.px(44)
  -- the selection's tick
  local on = selected(r)
  local bx, by = rx0 + T.px(10), (ry0 + ry1) / 2 - T.px(12)
  T.outline(bx, by, bx + T.px(24), by + T.px(24), on and C.accent or C.dim, on and 1 or 0.6, T.px(5), T.px(2))
  if on then T.rect(bx + T.px(5), by + T.px(5), bx + T.px(19), by + T.px(19), C.accent, 1, T.px(3)) end
  T.itemIcon(it.icon or 0, ix, ry0 + T.px(6), ix + s, ry0 + T.px(6) + s, reach(r) and 1 or 0.6)
  local right = rx1 - T.px(14)
  local markW = T.px(52)
  local valueW = T.px(120)
  local tx = ix + s + T.px(14)
  local nameX1 = right - markW - valueW - statW - T.px(16)
  local half = (ry0 + ry1) / 2
  T.font(20)
  T.textIn(tx, ry0 + T.px(2), nameX1, half + T.px(2), T.fit(r._name, nameX1 - tx), it.magic and C.link or C.text, 0)
  T.unfont()
  T.font(15)
  T.textIn(tx, half, nameX1, ry1 - T.px(4), T.fit(r._place, nameX1 - tx), C.dim, 0)
  local vx1 = right - markW
  T.textIn(vx1 - valueW, ry0, vx1, ry1, money(r._value), C.gold, 1)
  if statW > 0 then
    if r._statFor ~= cfg.stat then r._statFor, r._statText = cfg.stat, statText(r._stats[cfg.stat]) end
    T.textIn(vx1 - valueW - statW, ry0, vx1 - valueW - T.px(8), ry1, r._statText, C.text, 1)
  end
  T.unfont()
  markBadge(right, ry0, ry1, it)
end

-- ---------------------------------------------------------------- the window
local SIDE_OPTS = { disabled = false, primary = false, align = 0, sub = nil }
local function sideButton(id, label, sub, k, n, w, h, disabled, primary)
  SIDE_OPTS.disabled, SIDE_OPTS.primary, SIDE_OPTS.sub = disabled == true, primary == true, sub
  W.sideBefore(side, k)
  local clicked = T.button(id, label, w, h, SIDE_OPTS, pad)
  W.sideAfter(side, k, n, list)
  return clicked
end

-- The filters' texts, the subtitle and the like, made again only when the view is (shownRows) or the bank's state
-- changes.
local viewLabels = { stale = nil }
local function labels(v)
  local L = viewLabels
  local live, age = API.inventory.BankSeen()
  local stale = not live and age ~= nil
  if not v.labelsStale and L.stale == stale then return L end
  v.labelsStale, L.stale = false, stale
  local c = v.counts
  local keptN, sellN = 0, 0
  for _, r in ipairs(data.rows) do
    local m = M.Mark(r.item)
    if m == "keep" then keptN = keptN + 1 elseif m == "sell" then sellN = sellN + 1 end
  end
  L.sub = (#v.rows == #data.rows and (#data.rows .. " items") or (#v.rows .. " of " .. #data.rows .. " items"))
    .. "   " .. keptN .. " kept   " .. sellN .. " to sell" .. (stale and "   bank as last seen" or "")
  L.place = labelOf(PLACES, cfg.place) .. " (" .. (c.place[cfg.place] or 0) .. ")"
  L.kind = labelOf(KINDS, cfg.kind) .. " (" .. (c.kind[cfg.kind] or 0) .. ")"
  L.mark = labelOf(MARKS, cfg.mark) .. " (" .. (c.mark[cfg.mark] or 0) .. ")"
  L.stat = cfg.stat ~= "" and (STAT_LABEL[cfg.stat] or cfg.stat) or "Any"
  L.flags = flagsText()
  L.sort = cfg.sort == "Stat" and (STAT_LABEL[cfg.stat] or "Stat") or cfg.sort
  L.filtersOn = filtersOn()
  L.shownItems = #v.rows .. " items"
  return L
end
local junkLabels = {}
local function junkLabel(n)
  local t = junkLabels[n]
  if not t then
    t = "Sell marked (" .. n .. ")"
    junkLabels[n] = t
  end
  return t
end

local HINTS_ASK = { { "a", "Select" }, { "b", "No" } }
local HINTS_MENU = { { "a", "Select" }, { "b", "Back" } }
local HINTS_STAT = { { "a", "Choose" }, { "b", "Back" } }
local HINTS_FLAGS = { { "a", "On / off" }, { "b", "Back" } }
local HINTS_ROW = { { "a", "Select" }, { "x", "Actions" }, { "y", "Details" }, { "rt", "" }, { "lb", "" },
  { "rb", "Place" }, { "b", "Close" } }
local HINTS_LIST = { { "a", "Select" }, { "lb", "" }, { "rb", "Place" }, { "b", "Close" } }
local WINDOW_OPTS = { w = 1840, h = 1000, title = "Advanced Inventory" }

-- The item list's rows (made once: W.list is given the same functions each frame).
local rowView, rowStatW = view, 0
local function drawItemRow(i, rx, ry, rx1, ry1) drawRow(rowView, i, rx, ry, rx1, ry1, rowStatW) end
local function clickItemRow(i)
  local r = rowView.rows[i]
  if r then selSet(r, not selected(r)) end
end

local focusedRowLast = nil -- (last frame's: the hints)
ui.window("Advanced Inventory", function()
  if not W.shown(SCREEN) then
    kb.open, G.picker, G.menu, ask.confirm = false, nil, nil, nil
    return
  end
  W.runDeferred(deferred)
  refresh()
  readSettings()
  local q = API.inventory.TakeItemSearch and API.inventory.TakeItemSearch()
  if q then -- /finditem <text>: everything, searched
    resetFilters()
    readSettings()
    G.search, G.picker, G.menu = q, nil, nil
    selClear()
    list.offset = 0
  end
  local v = shownRows()
  G.shown = #v.rows -- (the tests read it)
  local L = labels(v)
  local hints
  if kb.open then hints = K.HINTS
  elseif ask.confirm then hints = HINTS_ASK
  elseif G.menu then hints = HINTS_MENU
  elseif G.picker == "stat" then hints = HINTS_STAT
  elseif G.picker == "flags" then hints = HINTS_FLAGS
  elseif focusedRowLast then
    HINTS_ROW[4][2] = focusedRowLast
    hints = HINTS_ROW
  else
    hints = HINTS_LIST
  end
  local note = M.Note()
  WINDOW_OPTS.subtitle, WINDOW_OPTS.subtitleColor, WINDOW_OPTS.hints = note or L.sub, note and C.bad or nil, hints
  if W.begin("Advanced Inventory", WINDOW_OPTS) then
    local x0, y0, x1, y1, cw = W.area()
    local wx, wy = ui.GetWindowPos()
    local modal = kb.open or ask.confirm ~= nil or G.menu ~= nil or G.picker ~= nil
    -- LB / RB: the place
    if not modal and W.pressed("lb") then setSetting("place", nextOf(PLACES, cfg.place, -1)) list.offset = 0 end
    if not modal and W.pressed("rb") then setSetting("place", nextOf(PLACES, cfg.place, 1)) list.offset = 0 end
    -- the filters
    local fh = T.px(76)
    local n = 10
    local fw = (cw - (n - 1) * T.px(10)) / n
    ui.SetCursorPos(x0 - wx, y0 - wy)
    local counts = v.counts
    if filterButton("##search", "Search", G.search ~= "" and G.search or "Any name", fw, fh, G.search ~= "") then
      K.open(kb, "Find an item by name", G.search, 64)
    end
    if G.search ~= "" and (data.augQuery ~= G.search or data.augInv ~= data.inv) then
      local revision = API.inventory.AugmentRevision()
      local _, counts = API.inventory.AugmentMatches(revision, 0, 3, 1, G.search)
      data.augLabel = (counts and counts[1] or 0) .. " found"
      data.augQuery, data.augInv = G.search, data.inv
    end
    if filterButton("##augments", "Augments", G.search ~= "" and data.augLabel or "All locations", fw, fh) then
      API.inventory.OpenAugments(G.search)
    end
    if filterButton("##place", "Place", L.place, fw, fh, cfg.place ~= "all") then
      setSetting("place", nextOf(PLACES, cfg.place)) list.offset = 0
    end
    if filterButton("##kind", "Kind", L.kind, fw, fh, cfg.kind ~= "all") then
      setSetting("kind", nextOf(KINDS, cfg.kind)) list.offset = 0
    end
    if filterButton("##mark", "Mark", L.mark, fw, fh, cfg.mark ~= "any") then
      setSetting("mark", nextOf(MARKS, cfg.mark)) list.offset = 0
    end
    if filterButton("##stat", "Stat", L.stat, fw, fh, cfg.stat ~= "") then
      G.picker, pickList.offset, pickList.focusNext = "stat", 0, 1
    end
    if filterButton("##flags", "Flags", L.flags, fw, fh, L.flags ~= "Any") then
      G.picker, pickList.offset, pickList.focusNext = "flags", 0, 1
    end
    if filterButton("##sort", "Sort", L.sort, fw, fh) then
      local m = nextSort()
      setSetting("sort", m)
      setSetting("desc", SORT_DESC_FIRST[m] == true)
    end
    if filterButton("##order", "Order", cfg.desc and "Descending" or "Ascending", fw, fh) then setSetting("desc", not cfg.desc) end
    FILTER_OPTS.sub, FILTER_OPTS.primary = L.filtersOn and "Every filter" or "None on", false
    if T.button("##clear", "Clear", fw, fh, FILTER_OPTS, pad) and (filtersOn() or G.search ~= "") then
      resetFilters()
      list.offset = 0
    end
    readSettings() -- (a filter pressed above: the list below shows it this frame)
    v = shownRows()
    G.shown = #v.rows
    L = labels(v)
    local ly = y0 + fh + T.px(16)
    local listW = cw - T.px(520)
    local rx0 = x0 + listW + T.px(24)
    local rowH = 64
    local visible = math.max(1, math.floor((y1 - ly + T.px(10)) / (T.px(rowH) + T.px(10))))
    ui.SetCursorPos(x0 - wx, ly - wy)
    local focusedRow
    if kb.open then
      if K.draw(kb, pad, x0, ly, math.min(listW, T.px(1100))) == "ok" then
        G.search = kb.text:match("^%s*(.-)%s*$") or ""
        list.offset = 0
      end
    elseif ask.confirm then
      ui.Dummy(1, 1) -- (the question is drawn over the window at the end)
    elseif G.menu then
      local mrows = menuRows
      T.font(22)
      T.draw(x0, ly, T.fit(G.menu.name, listW), C.text)
      T.unfont()
      T.font(17)
      T.draw(x0, ly + T.px(32), T.fit(G.menu.where, listW), C.dim)
      T.unfont()
      ui.SetCursorPos(x0 - wx, ly + T.px(64) - wy)
      W.list("advmenu", menuList, #mrows, math.max(1, math.min(#mrows, visible - 1)), 56, math.min(listW, T.px(900)), function(i, mx0, my0, mx1, my1)
        local row = mrows[i]
        T.font(20)
        T.textIn(mx0 + T.px(18), my0, mx1 - T.px(14), my1, T.fit(row[1], mx1 - mx0 - T.px(32)), row[3] and C.text or C.faint, 0)
        T.unfont()
      end, function(i)
        local row = mrows[i]
        if not row[3] then return end
        G.menu = nil
        row[2]()
        list.focusNext = 1
      end)
    elseif G.picker then
      local entries = G.picker == "stat" and stats() or FLAGS
      local count = G.picker == "stat" and #entries + 1 or #entries
      W.list("advpick", pickList, count, visible, rowH, listW, function(i, px0, py0, px1, py1)
        local key, text, num, on
        if G.picker == "stat" then
          if i == 1 then key, text = "", "Any stat" else key, text = entries[i - 1][1], entries[i - 1][2] end
          num, on = counts.stat[key] or 0, cfg.stat == key
        else
          key, text = entries[i][1], entries[i][2]
          num, on = counts.flag[key] or 0, cfg.flags[key] == true
        end
        T.font(20)
        T.textIn(px0 + T.px(18), py0, px1 - T.px(140), py1, text, on and C.accent or (num > 0 and C.text or C.faint), 0)
        T.textIn(px1 - T.px(130), py0, px1 - T.px(18), py1, (on and "on   " or "") .. num, on and C.accent or C.dim, 1)
        T.unfont()
      end, function(i)
        if G.picker == "stat" then
          setStat(i == 1 and "" or entries[i - 1][1])
          G.picker = nil
          list.offset, list.focusNext = 0, 1
        else
          local f = entries[i][1]
          setSetting("flag." .. f, not cfg.flags[f])
          list.offset = 0
        end
      end)
    else
      if #v.rows == 0 then
        T.draw(x0, ly + T.px(10), #data.rows == 0 and "Nothing here yet." or "No items match. Clear shows everything.", C.dim)
        ui.Dummy(1, 1)
      end
      rowView, rowStatW = v, cfg.stat ~= "" and T.px(90) or 0
      list.shown = visible
      focusedRow = W.list("advitems", list, #v.rows, visible, rowH, listW, drawItemRow, clickItemRow)
      local r = focusedRow and v.rows[focusedRow]
      if r then
        list.selected = focusedRow
        if W.pressed("x") then openMenu(r) end
        if W.pressed("y") then
          if reach(r) then slotClick(r, "rightheld") else unreachable(r) end
        end
        if W.pressed("rt") then M.Cycle(r.item) end
      end
      W.toSide(side, focusedRow)
    end
    focusedRowLast = focusedRow and v.rows[focusedRow] and M.CycleHint(v.rows[focusedRow].item) or nil
    -- the right column: the focused item, then the actions
    local rw = x1 - rx0
    local fr = focusedRow and v.rows[focusedRow] or nil
    local fitem = fr and fr.item or (G.menu and G.menu.item) or nil
    local bh, gap = T.px(64), T.px(10)
    local job, jobMode = M.JobText()
    local nButtons = job and 1 or 5
    local sumY1 = y1 - nButtons * (bh + gap)
    I.summary(fitem, fr and fr._place or (G.menu and G.menu.where) or "", rx0, y0 + fh + T.px(16), x1, sumY1 - T.px(6))
    if not modal then
      local by = sumY1 + T.px(4)
      local function at(k) ui.SetCursorPos(rx0 - wx, by + (k - 1) * (bh + gap) - wy) end
      if job then
        at(1)
        if sideButton("##advstop", "Stop", job, 1, 1, rw, bh, false, true) then API.inventory.StopItemJob() end
      elseif sel.n > 0 then
        local places = selPlaces(v)
        local nums, errs = bulkDryRuns(places, jobMode ~= nil)
        for k, mode in ipairs(BULK_MODES) do
          at(k)
          local b, num, err = BULK[mode], nums[mode] or 0, errs[mode]
          local subText = err or (num == 0 and "None of these" or (num .. " of the " .. #places .. " selected"))
          if sideButton("##advbulk" .. mode, num > 0 and (b.word .. " (" .. num .. ")") or b.word, subText, k, 5, rw, bh,
              err ~= nil or num == 0, mode ~= "destroy" and err == nil and num > 0) then
            bulkAsk(mode, places)
          end
        end
        at(5)
        if sideButton("##advclear", "Clear the selection", sel.n .. " selected", 5, 5, rw, bh) then selClear() end
      else
        local merchant = API.windows.Shown("MerchantWnd") == true
        local junk = M.JunkCarried()
        at(1)
        if sideButton("##advsell", junk > 0 and junkLabel(junk) or "Sell marked",
            merchant and "Every carried item marked Sell" or "Open a merchant first", 1, 5, rw, bh, not merchant or junk == 0,
            merchant and junk > 0) then
          M.SellJunk()
        end
        at(2)
        if sideButton("##advstack", "Stack your bags", "Fill partial stacks", 2, 5, rw, bh) then M.Run("inventory", "stack") end
        at(3)
        if sideButton("##advsort", "Sort your bags", "By type, then name", 3, 5, rw, bh) then M.Run("inventory", "sort") end
        at(4)
        if sideButton("##advselall", "Select all shown", L.shownItems, 4, 5, rw, bh, #v.rows == 0) then
          for _, r in ipairs(v.rows) do selSet(r, true) end
        end
        at(5)
        if sideButton("##advkeepall", "Keep all shown", "Never destroy, drop, trade or sell them", 5, 5, rw, bh, #v.rows == 0) then
          local its = {}
          for _, r in ipairs(v.rows) do its[#its + 1] = r.item end
          M.SetKeepMany(its, true)
        end
      end
    end
    W.confirm(ask) -- (over everything: drawn last)
  end
  local close = W.back(W.finish(), ask, kb, list)
  if close and G.menu then G.menu, close = nil, false list.focusNext = 1 end
  if close and G.picker then G.picker, close = nil, false list.focusNext = 1 end
  if close then API.windows.Show(SCREEN, false) end
end)
