-- Item marks, Stack / Sort and Sell marked for the gamepad pack's windows (the inventory, the bank, the merchant and
-- the Advanced Inventory), as the modern pack's lib/itemtools.lua keeps them:
--   Keep  items, by id, the client will not destroy, drop, trade, give, sell or send (hs.SetItemKept: kept by the
--         client in the character's kept_items.txt, game/kept_items.h, so both packs see the same marks);
--   Sell  items, by id, that the merchant's Sell marked sells (hs.SellJunk), kept in this pack's settings per character
--         ("items.<name>.junk", the key the modern pack uses in its own settings file).
-- An item has one mark or the other. RT on a slot steps its mark: none, Keep, Sell (an item a merchant buys), none.
-- Stack and Sort run hs.SortItems with the locks and bag filters the settings hold ("items.<name>.locks",
-- ".filters": the pack sets none, but keeps what is there).
local API = hs.UI
local T = dofile("lib/theme.lua")
local C = T.C

local M = {}

-- (one table for every window that loads this file: a mark set in one shows in the others the same frame)
GP_ITEM_MARKS = GP_ITEM_MARKS or { note = nil, noteAt = 0, prefs = nil, stamp = 0 }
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
  local p = { who = who, key = key, locks = {}, filters = {}, junk = {} }
  split(ui.GetSetting(key .. "locks"), function(v) p.locks[#p.locks + 1] = v end)
  split(ui.GetSetting(key .. "junk"), function(v) p.junk[tonumber(v) or 0] = true end)
  split(ui.GetSetting(key .. "filters"), function(v)
    local place, cat = v:match("^(.-)=(.+)$")
    if place then p.filters[place] = cat end
  end)
  S.prefs = p
  return p
end

local function saveJunk()
  local p = prefs()
  local out = {}
  for k in pairs(p.junk) do out[#out + 1] = tostring(k) end
  table.sort(out)
  ui.SetSetting(p.key .. "junk", table.concat(out, ","))
  S.stamp = S.stamp + 1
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

function M.Junk(item) return item ~= nil and prefs().junk[item.id] == true end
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

function M.SetKeep(item, on)
  if not item then return end
  if on and M.Junk(item) then
    prefs().junk[item.id] = nil
    saveJunk()
  end
  API.inventory.SetItemKept(item.id, item.name or "", on)
  forgetKept()
end
function M.SetSell(item, on)
  if not item then return end
  if on and M.Kept(item) then M.SetKeep(item, false) end
  prefs().junk[item.id] = on or nil
  saveJunk()
end
-- Several items at once (the Advanced Inventory's rows shown): Keep on every one, or no Keep.
function M.SetKeepMany(items, on)
  local changed = false
  for _, item in ipairs(items) do
    if on and M.Junk(item) then prefs().junk[item.id], changed = nil, true end
  end
  if changed then saveJunk() end
  API.inventory.SetItemsKept(items, on)
  forgetKept()
end
function M.ClearSell()
  prefs().junk = {}
  saveJunk()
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
function M.MarksStamp() return S.stamp end

function M.JunkIds()
  local ids = {}
  for id in pairs(prefs().junk) do ids[#ids + 1] = id end
  table.sort(ids)
  return ids
end

-- How many carried items marked Sell a merchant buys (the general slots and their bags); counted at most four times a
-- second (it reads every carried item), and again at once when the marks change.
local JUNK_EVERY = 0.25
function M.JunkCarried()
  local p = prefs()
  if next(p.junk) == nil then return 0 end
  local now = ui.GetTime()
  if S.junkFor == p and S.junkStamp == S.stamp and S.junkAt and now - S.junkAt < JUNK_EVERY and now >= S.junkAt then
    return S.junkCount
  end
  local n = 0
  for slot = 23, 32 do
    local it = API.inventory.Item(slot)
    if it and (it.bagSlots or 0) > 0 then
      for i = 0, it.bagSlots - 1 do
        local c = API.inventory.Item(slot, i)
        if c and p.junk[c.id] and c.sellable then n = n + 1 end
      end
    elseif it and p.junk[it.id] and it.sellable then
      n = n + 1
    end
  end
  S.junkCount, S.junkAt, S.junkFor, S.junkStamp = n, now, p, S.stamp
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
