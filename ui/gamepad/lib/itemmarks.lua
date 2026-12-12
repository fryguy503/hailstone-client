-- Item marks, Stack / Sort and Sell marked for the gamepad pack's windows (the inventory, the bank, the merchant and
-- the Advanced Inventory), as the modern pack's lib/itemtools.lua keeps them:
--   Keep  items, by id, the client will not destroy, drop, trade, give, sell or send (hs.SetItemKept: kept by the
--         client in the character's kept_items.txt, game/kept_items.h, so both packs see the same marks);
--   Sell  items, by id, that the merchant's Sell marked sells (hs.SellJunk; hs.SetItemSellMarked: kept by the client
--         in the character's sell_items.txt, net/sell_items.h, so both packs see the same marks). Sell marks kept in
--         this pack's settings before the client kept them ("items.<name>.junk") are folded into the client's once.
-- An item has one mark or the other (the client takes Sell off an item marked Keep). RT on a slot steps its mark:
-- none, Keep, Sell (an item a merchant buys), none.
-- Stack and Sort run hs.SortItems with the locks and bag filters the settings hold ("items.<name>.locks",
-- ".filters": the pack sets none, but keeps what is there).
local API = hs.UI
local T = dofile("lib/theme.lua")
local C = T.C

local M = {}

-- (one table for every window that loads this file: a mark set in one shows in the others the same frame)
GP_ITEM_MARKS = GP_ITEM_MARKS or { note = nil, noteAt = 0, prefs = nil }
local S = GP_ITEM_MARKS

local function split(text, fn)
  for part in (text or ""):gmatch("[^,]+") do fn(part) end
end

-- The character's marks, read again when the character changes; the name is read once a frame (asked per slot).
local prefsFrame = -1
local function prefs()
  local frame = ui.GetFrameCount()
  if S.prefs and prefsFrame == frame then return S.prefs end
  prefsFrame = frame
  local who = (API.character.Label(1)) or ""
  if S.prefs and S.prefs.who == who then return S.prefs end
  local key = "items." .. who .. "."
  local p = { who = who, key = key, locks = {}, filters = {} }
  split(ui.GetSetting(key .. "locks"), function(v) p.locks[#p.locks + 1] = v end)
  split(ui.GetSetting(key .. "filters"), function(v)
    local place, cat = v:match("^(.-)=(.+)$")
    if place then p.filters[place] = cat end
  end)
  S.prefs = p
  return p
end

-- The Sell marks kept in this pack's settings before the client kept them ("items.<name>.junk"): handed to the
-- client once (added to what it has, the modern pack's too), then the key is emptied. Left for later while the client
-- has no character to keep them for (it says so: hs.SetItemsSellMarked's result).
local function foldOldJunk(p)
  if p.who == "" or p.junkFolded then return end
  local old = ui.GetSetting(p.key .. "junk")
  local items = {}
  split(old, function(v)
    local digits = v:match("^%s*(%d+)%s*$")
    local id = digits and tonumber(digits)
    if id and id >= 1 and id <= 4294967295 then items[#items + 1] = { id = id } end
  end)
  if #items == 0 or API.inventory.SetItemsSellMarked(items, true) then
    if old and old ~= "" then ui.SetSetting(p.key .. "junk", "") end
    p.junkFolded = true
  end
end

-- The Sell marks, read again only when the client says they changed (hs.ItemsRevision's third count), at most once
-- a frame.
local sell = { rev = -1, ids = {}, frame = -1 }
local function sellIds()
  local frame = ui.GetFrameCount()
  if sell.frame ~= frame then
    sell.frame = frame
    local _, _, rev = API.inventory.ItemsRevision()
    if rev ~= sell.rev then
      foldOldJunk(prefs())
      _, _, rev = API.inventory.ItemsRevision()
      local ids = {}
      for _, id in ipairs(API.inventory.SellMarkedItems()) do ids[id] = true end
      sell.rev, sell.ids = rev, ids
    end
  end
  return sell.ids
end
-- A Sell mark set: changed in place for this frame, asked for again next frame.
local function noteSell(id, on)
  sell.ids[id] = on or nil
  sell.rev, sell.frame = -1, -1
end

-- The Keep marks, asked again only when the client says they changed (hs.ItemsRevision's second count), read at most
-- once a frame.
local kept = { rev = -1, ids = {}, frame = -1 }
local function keptIds()
  local frame = ui.GetFrameCount()
  if kept.frame ~= frame then
    kept.frame = frame
    local _, rev = API.inventory.ItemsRevision()
    if rev ~= kept.rev then kept.rev, kept.ids = rev, {} end
  end
  return kept.ids
end
local function forgetKept()
  kept.ids, kept.rev, kept.frame = {}, -1, -1
end

function M.Junk(item) return item ~= nil and sellIds()[item.id] == true end
function M.Kept(item)
  if not item then return false end
  local ids = keptIds()
  local v = ids[item.id]
  if v == nil then
    v = API.inventory.ItemKept(item.id) == true
    ids[item.id] = v
  end
  return v
end
-- "keep", "sell" or "none".
function M.Mark(item)
  if M.Junk(item) then return "sell" end
  if M.Kept(item) then return "keep" end
  return "none"
end

-- (the client takes the Sell mark off an item marked Keep)
function M.SetKeep(item, on)
  if not item then return end
  API.inventory.SetItemKept(item.id, item.name or "", on)
  forgetKept()
  if on then noteSell(item.id, false) end
end
function M.SetSell(item, on)
  if not item then return end
  if on and M.Kept(item) then M.SetKeep(item, false) end
  API.inventory.SetItemSellMarked(item.id, item.name or "", on)
  noteSell(item.id, on)
end
-- Several items at once (the Advanced Inventory's rows shown): Keep on every one, or no Keep.
function M.SetKeepMany(items, on)
  API.inventory.SetItemsKept(items, on)
  forgetKept()
  if on then for _, item in ipairs(items) do noteSell(item.id, false) end end
end
function M.ClearSell()
  local items = {}
  for id in pairs(sellIds()) do items[#items + 1] = { id = id } end
  if #items > 0 then API.inventory.SetItemsSellMarked(items, false) end
  for _, it in ipairs(items) do noteSell(it.id, false) end
end

-- The next mark (RT): none -> Keep -> Sell -> none; an item no merchant buys goes from Keep back to none.
function M.Cycle(item)
  if not item then return end
  local m = M.Mark(item)
  if m == "none" then M.SetKeep(item, true)
  elseif m == "keep" and item.sellable then M.SetSell(item, true)
  elseif m == "keep" then M.SetKeep(item, false)
  else M.SetSell(item, false) end
end
local CYCLE_WORD = { none = "Mark: Keep", keep = "Mark: Sell", sell = "Unmark" }
-- The hint for RT on `item` (what the next press does).
function M.CycleHint(item)
  local m = M.Mark(item)
  if m == "keep" and not (item and item.sellable) then return "Unmark" end
  return CYCLE_WORD[m]
end

-- The Sell marks' change count (a window's cache of rows).
function M.MarksStamp()
  local _, _, rev = API.inventory.ItemsRevision()
  return rev
end

function M.JunkIds()
  local ids = {}
  for id in pairs(sellIds()) do ids[#ids + 1] = id end
  table.sort(ids)
  return ids
end

-- How many carried items marked Sell a merchant buys (the general slots and their bags); counted at most four times a
-- second (it reads every carried item), and again at once when the marks change.
local JUNK_EVERY = 0.25
function M.JunkCarried()
  local junk = sellIds()
  if next(junk) == nil then return 0 end
  local stamp = M.MarksStamp()
  local now = ui.GetTime()
  if S.junkFor == junk and S.junkStamp == stamp and S.junkAt and now - S.junkAt < JUNK_EVERY and now >= S.junkAt then
    return S.junkCount
  end
  local n = 0
  for slot = 23, 32 do
    local it = API.inventory.Item(slot)
    if it and (it.bagSlots or 0) > 0 then
      for i = 0, it.bagSlots - 1 do
        local c = API.inventory.Item(slot, i)
        if c and junk[c.id] and c.sellable then n = n + 1 end
      end
    elseif it and junk[it.id] and it.sellable then
      n = n + 1
    end
  end
  S.junkCount, S.junkAt, S.junkFor, S.junkStamp = n, now, junk, stamp
  return n
end

-- ---------------------------------------------------------------- running
local function note(err) if err then S.note, S.noteAt = err, ui.GetTime() end end
function M.SetNote(text) note(text) end

local function options()
  local p = prefs()
  return { locked = p.locks, filters = p.filters }
end
-- Stack, Sort or Tidy (`mode`) of "inventory", "bank" or a bag window.
function M.Run(where, mode) note(API.inventory.SortItems(where, mode, options())) end
function M.SellJunk() note(API.inventory.SellJunk(M.JunkIds())) end

-- The last refusal (why a job did not start) for a few seconds after it, else nil.
function M.Note()
  if S.note and ui.GetTime() - S.noteAt < 4 then return S.note end
end

local JOB_WORD = { sort = "Sorting", stack = "Stacking", tidy = "Tidying", sell = "Selling", destroy = "Destroying",
  tribute = "Donating", withdraw = "Withdrawing" }
-- The running job as a line ("Sorting 3 / 12"), or nil when none runs.
function M.JobText()
  local done, total, mode = API.inventory.ItemJob()
  if not done then return nil end
  return string.format("%s %d / %d", JOB_WORD[mode] or "Moving", done, total), mode
end

-- ---------------------------------------------------------------- drawing
-- A small shield (the Keep mark) with its top left at x, y, `h` high.
function M.Shield(x, y, h, color, alpha)
  local c = color or C.good
  local a = alpha or 1
  local w = h * 0.8
  ui.DrawRectFilled(x, y, x + w, y + h * 0.55, c[1], c[2], c[3], a, h * 0.12)
  ui.DrawTriangleFilled(x, y + h * 0.5, x + w, y + h * 0.5, x + w / 2, y + h, c[1], c[2], c[3], a)
end

-- Over a slot just drawn (x0, y0 .. x1, y1): the item's mark, a shield for Keep, a tint and "SELL" for Sell.
function M.Draw(x0, y0, x1, y1, item)
  if not item then return end
  if M.Junk(item) then
    local b = C.bad
    ui.DrawRectFilled(x0, y0, x1, y1, b[1], b[2], b[3], 0.2, T.px(10))
    T.font(13)
    local tw = ui.CalcTextSize("SELL")
    T.draw(x1 - tw - T.px(6), y0 + T.px(3), "SELL", C.bad)
    T.unfont()
  elseif M.Kept(item) then
    local h = math.max(T.px(14), (y1 - y0) * 0.22)
    M.Shield(x1 - h - T.px(4), y0 + T.px(5), h, C.good)
  end
end

return M
