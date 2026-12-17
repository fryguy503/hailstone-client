-- Merchant: replaces the game's MerchantWnd. The merchant's goods as a table (icon, name, how many the merchant
-- has, the price in coins, the level) with a search box, sorting by any column (the price by its whole value),
-- "Usable only" (the game's MW_UsableButton, on to start) and "Affordable only"; prices you cannot pay are dimmed. Below it the item being considered (the merchant's, or
-- one of yours picked in your bags to sell) with its price, Buy or Sell, Inspect, and your purse.
-- The rows, the selection and the buttons are the game's (hs.ListRow / hs.ListClick / hs.ClickChild on ItemList,
-- MW_Buy_Button, MW_Sell_Button, ...): a row click selects in the original, a right click inspects, Buy and Sell
-- open the game's quantity dialog. Only a parcel merchant offers Parcels.
-- Hailstone: Sell junk sells every carried item marked as junk (lib/itemtools.lua), one after the other; the
-- Parcels page lists the parcels waiting, with Retrieve and Claim all, and sends an item or money by parcel.
local API = hs.UI
local hud = dofile("lib/hud.lua")
local W = dofile("lib/widgets.lua")
local TC = dofile("lib/trade_common.lua")
local tools = dofile("lib/itemtools.lua")
local items = dofile("lib/items.lua")
local T = hud.T
local C = T.color
local WINDOW = "MerchantWnd"
local LIST = "ItemList"

local search = ""
local affordable = false
local sortCol, sortAsc = nil, true -- nil: the merchant's own order
local consideredH = nil             -- the height the strip under the table took last frame

-- The merchant's rows: { row, name, lname (lower case), qty, copper, level, tex, uv }. A row's record is kept while
-- everything it was made from reads the same (the cells and the icon), so a frame makes no tables and no lower-case
-- names for rows that did not change. The rows are read again every ROW_REREAD seconds, at once when their count
-- changes or the window opens (a ListRow a row a frame is a hundred calls into the game for a big merchant).
local rowCache, rowList = {}, {}
local nextKey = 0
local rowsChanged = true -- set when a record was made or the row count changed: the filtered, sorted view is redone
local ROW_REREAD = 0.25
local rowsReadAt, rowsReadCount = -math.huge, -1
local function same(e, t, tex, u0, v0, u1, v1)
  return e.src2 == t[2] and e.src3 == t[3] and e.src4 == t[4] and e.src5 == t[5] and e.src6 == t[6]
    and e.src7 == t[7] and e.src8 == t[8] and e.tex == tex and e.uv[1] == u0 and e.uv[2] == v0 and e.uv[3] == u1
    and e.uv[4] == v1
end
local function readRows(rows)
  local out = rowList
  local now = ui.GetTime()
  if rows == rowsReadCount and now - rowsReadAt < ROW_REREAD and now >= rowsReadAt then return out end
  rowsReadAt, rowsReadCount = now, rows
  local n = 0
  for r = 0, rows - 1 do
    local t, _, _, _, tex, u0, v0, u1, v1 = API.windows.ListRow(WINDOW, LIST, r)
    if t then
      local e = rowCache[r]
      if not (e and same(e, t, tex, u0, v0, u1, v1)) then
        local name = t[2] or ""
        e = { row = r, name = name, lname = name:lower(), qty = t[3] or "",
          copper = TC.Copper(t[4], t[5], t[6], t[7]), level = t[8] or "", tex = tex, uv = { u0, v0, u1, v1 },
          src2 = t[2], src3 = t[3], src4 = t[4], src5 = t[5], src6 = t[6], src7 = t[7], src8 = t[8] }
        -- A mouse release after a refresh must not activate a different offer at the same row.
        nextKey = nextKey + 1
        e.key = nextKey
        e.split = TC.Split(e.copper)
        rowCache[r] = e
        rowsChanged = true
      end
      n = n + 1
      if out[n] ~= e then out[n], rowsChanged = e, true end
    end
  end
  if #out ~= n then rowsChanged = true end
  for k = n + 1, #out do out[k] = nil end
  for r in pairs(rowCache) do if r >= rows then rowCache[r] = nil end end
  return out
end

local function down(dy)
  local cx, cy = ui.GetCursorPos()
  ui.SetCursorPos(cx, cy + dy)
end

local KEYS = { function(e) return e.lname end, function(e) return tonumber(e.qty) or math.huge end,
  function(e) return e.copper end, function(e) return tonumber(e.level) or 0 end }

-- the sort's comparator, made once: the key and direction are this frame's
local sortKey = KEYS[1]
local function byKey(a, b)
  local x, y = sortKey(a), sortKey(b)
  if x ~= y then if sortAsc then return x < y else return x > y end end
  return a.row < b.row
end
local view = {}
-- what the view was made from last: it is filtered and sorted again only when one of these or the rows change
local viewNeedle, viewAffordable, viewPurse, viewSortCol, viewSortAsc = nil, nil, nil, nil, nil

-- A replacement or reorder can leave the row count unchanged between cache reads.
-- ListClick resolves against the current list, so only forward a click on the offer we drew.
local function selectOffer(e, button)
  local t, _, _, _, tex, u0, v0, u1, v1 = API.windows.ListRow(WINDOW, LIST, e.row)
  if not t or not same(e, t, tex, u0, v0, u1, v1) then
    rowsReadAt = -math.huge
    return nil
  end
  if API.windows.ListClick(WINDOW, LIST, e.row, button) then return e end
end

local function goods(s, h)
  local rows, _, selected = API.windows.ListInfo(WINDOW, LIST)
  local all = readRows(rows or 0)
  local purse = TC.Purse()
  local needle = search:lower()
  if rowsChanged or needle ~= viewNeedle or affordable ~= viewAffordable or (affordable and purse ~= viewPurse)
      or sortCol ~= viewSortCol or sortAsc ~= viewSortAsc then
    rowsChanged = false
    viewNeedle, viewAffordable, viewPurse, viewSortCol, viewSortAsc = needle, affordable, purse, sortCol, sortAsc
    local n = 0
    for _, e in ipairs(all) do
      if (needle == "" or e.lname:find(needle, 1, true)) and (not affordable or e.copper <= purse) then
        n = n + 1
        view[n] = e
      end
    end
    for k = n + 1, #view do view[k] = nil end
    if sortCol and KEYS[sortCol] then
      sortKey = KEYS[sortCol]
      table.sort(view, byKey)
    end
  end
  if #all == 0 then
    local _, usableOnly = W.State(WINDOW, "MW_UsableButton")
    TC.Empty(usableOnly and "Nothing here you can use. Untick Usable only to see everything."
      or "This merchant has nothing for sale.", h)
    return
  end
  local flags = ui.TableFlags.RowBg | ui.TableFlags.ScrollY | ui.TableFlags.BordersInnerV | ui.TableFlags.Sortable
      | ui.TableFlags.SizingFixedFit
  if not ui.BeginTable("##goods", 4, flags, 0, h) then return end
  ui.TableSetupScrollFreeze(0, 1)
  ui.TableSetupColumn("Item", ui.TableColumnFlags.WidthStretch, 0)
  ui.TableSetupColumn("Qty", ui.TableColumnFlags.WidthFixed, 34 * s)
  ui.TableSetupColumn("Price", ui.TableColumnFlags.WidthFixed, 96 * s)
  ui.TableSetupColumn("Lvl", ui.TableColumnFlags.WidthFixed, 36 * s)
  ui.TableHeadersRow()
  local col, asc = ui.TableGetSortSpecs()
  if col then sortCol, sortAsc = col + 1, asc end
  local _, lh = ui.CalcTextSize("Ag")
  local icon = math.floor(lh + 6 * s)
  local visible
  for _, e in ipairs(view) do
    if e.row == selected then visible = e end
    ui.TableNextRow()
    ui.TableNextColumn()
    ui.PushID(e.key)
    local x, y = ui.GetCursorScreenPos()
    if ui.Selectable("##row", e.row == selected, ui.SelectableFlags.SpanAllColumns, 0, icon) then
      visible = selectOffer(e, "left")
      selected = nil
    end
    if ui.IsItemClicked(ui.Mouse.Right) and not ui.GetIO().alt then
      visible = selectOffer(e, "right")
      selected = nil
      T.TakeRightClick()
    end
    if ui.IsItemHovered() and not ui.IsMouseDown(ui.Mouse.Right) then
      -- Hailstone: the row's item against what you wear (docs/item-compare.md)
      items.NameTooltip(e.name, API.compare.SlotItem(WINDOW, LIST .. ":" .. e.row), "Right-click for the item's details")
    end
    if e.tex then ui.DrawImage(e.tex, x, y, x + icon, y + icon, e.uv[1], e.uv[2], e.uv[3], e.uv[4]) end
    local tooMuch = e.copper > purse
    T.Text(x + icon + 6 * s, y + (icon - lh) / 2, e.name, tooMuch and C.muted or C.text, T.font.normal)
    ui.TableNextColumn()
    down((icon - lh) / 2)
    ui.TextColored(C.muted[1], C.muted[2], C.muted[3], 1, e.qty)
    ui.TableNextColumn()
    down((icon - lh) / 2)
    TC.Amount(e.split, tooMuch and C.danger or nil)
    ui.TableNextColumn()
    down((icon - lh) / 2)
    ui.TextColored(C.muted[1], C.muted[2], C.muted[3], 1, e.level)
    ui.PopID()
  end
  if #view == 0 then
    ui.TableNextRow()
    ui.TableNextColumn()
    ui.TextColored(C.faint[1], C.faint[2], C.faint[3], 1, "No goods match.")
  end
  ui.EndTable()
  return visible
end

-- The item being considered, its price and the buttons that act on it.
local COIN_WORDS = { platinum = 1, gold = 2, silver = 3, copper = 4 }
local function considered(s, btnH, visible)
  local name = W.Text(WINDOW, "MW_SelectedItemLabel")
  local x, y = ui.GetCursorScreenPos()
  local w = ui.GetContentRegionAvail()
  local size = 40 * s
  local selling = API.windows.ChildShown(WINDOW, "MW_Sell_Button") == true
  -- Search and affordability filter only the pack's view. The stock window can still
  -- have a hidden offer selected, or its live label can disagree with a cached row.
  if not selling and (not visible or visible.name ~= name) then name = "" end
  local tex, u0, v0, u1, v1
  if name ~= "" then tex, u0, v0, u1, v1 = API.windows.ChildArt(WINDOW, "MW_SelectedItem", "decal") end
  if tex == false then tex = nil end
  ui.DrawRectFilled(x - 4 * s, y - 4 * s, x + w + 4 * s, y + size + 4 * s, C.ink[1], C.ink[2], C.ink[3], 0.035, 7 * s)
  T.Icon(x, y, size, s, tex, u0, v0, u1, v1, nil, { radius = 6 })
  local tx = x + size + 10 * s
  local bw = 74 * s
  local textW = w - size - 10 * s - 2 * (bw + 6 * s)
  if name == "" then
    T.Text(tx, y + 3 * s, "Nothing selected", C.muted, T.font.normal)
    T.Text(tx, y + 21 * s, T.Fit("Pick an item to buy, or click one in your bags to sell it", textW, T.font.small),
      C.faint, T.font.small)
  else
    T.Text(tx, y + 2 * s, T.Fit(name, textW, T.font.normal), C.text, T.font.normal)
    -- the game's price ("2 platinum, 5 gold") as coins; its own words if they do not read as coins
    local price = W.Text(WINDOW, "MW_SelectedPriceLabel")
    local coins, read = { 0, 0, 0, 0 }, price == ""
    for n, word in price:gmatch("(%d+)%s+(%a+)") do
      local k = COIN_WORDS[word:lower()]
      if k then coins[k], read = tonumber(n), true end
    end
    local caption = selling and "Sells for" or "Costs"
    local cw = T.Text(tx, y + 21 * s, caption, C.muted, T.font.small)
    if read then
      ui.SetCursorScreenPos(tx + cw + 6 * s, y + 21 * s)
      ui.PushFont(T.font.small)
      TC.Amount(coins)
      ui.PopFont()
    else
      T.Text(tx + cw + 6 * s, y + 21 * s, T.Fit(price, textW - cw - 6 * s, T.font.small), C.gold, T.font.small)
    end
    -- Keep a press on Buy with the same offer across frames.
    ui.PushID(selling and "sell" or visible.key)
    ui.SetCursorScreenPos(x + w - 2 * bw - 6 * s, y + (size - btnH) / 2)
    W.Button(WINDOW, "MW_Inspect_Button", "Inspect", { width = bw, height = btnH, tooltip = "Show the item's details" })
    ui.SameLine(0, 6 * s)
    if selling then
      W.Button(WINDOW, "MW_Sell_Button", "Sell", { width = bw, height = btnH, primary = true,
        tooltip = "Sell it (a stack asks how many)" })
    else
      W.Button(WINDOW, "MW_Buy_Button", "Buy", { width = bw, height = btnH, primary = true,
        tooltip = "Buy it (a stackable item asks how many)" })
    end
    ui.PopID()
  end
  ui.SetCursorScreenPos(x, y + size + 10 * s)
  ui.Dummy(w, 0)
end

local function purchasePage(s, h, btnH)
  -- search and filter
  local fw = T.TextSize("Usable only", T.font.normal) + T.TextSize("Affordable only", T.font.normal) + 68 * s
  ui.SetNextItemWidth(-fw)
  search = ui.InputTextWithHint("##merchantsearch", "Search goods", search, 64)
  ui.SameLine()
  W.Check(WINDOW, "MW_UsableButton", "Usable only", { hidden = false,
    tooltip = "Hide what your class or race cannot use, and spell scrolls you already know" })
  ui.SameLine()
  local _, ch = ui.Checkbox("Affordable only##aff", affordable)
  if ch then affordable = not affordable end
  if ui.IsItemHovered() then ui.SetTooltip("Hide what costs more than you carry") end
  local _, availH = ui.GetContentRegionAvail()
  local visible = goods(s, math.max(60 * s, availH - (consideredH or 60 * s)))
  local _, top = ui.GetCursorScreenPos()
  ui.Dummy(0, 2 * s)
  considered(s, btnH, visible)
  local _, bottom = ui.GetCursorScreenPos()
  consideredH = bottom - top
end

-- The parcels waiting here (EQEmu's: hs.Parcels): left-click picks one for Retrieve, right-click inspects it.
-- Retrieve takes the first when none is picked; Claim all takes every one, one after another (Hailstone).
local pickedParcel = nil
-- a parcel's "From ..." line by sender and date, made once rather than a frame (dropped past FROM_LINES_MAX, so a
-- long session's senders and dates do not pile up)
local fromLines, fromLineCount = {}, 0
local FROM_LINES_MAX = 256
local function fromLine(from, sent)
  local bySent = fromLines[from]
  if not bySent then bySent = {}; fromLines[from] = bySent end
  local line = bySent[sent]
  if not line then
    if fromLineCount >= FROM_LINES_MAX then
      fromLines, fromLineCount = {}, 0
      bySent = {}
      fromLines[from] = bySent
    end
    fromLineCount = fromLineCount + 1
    line = (from ~= "" and ("From " .. from) or "From the server") ..
      (sent > 0 and ("  \xC2\xB7  " .. os.date("%b %d", sent)) or "")
    bySent[sent] = line
  end
  return line
end
local function parcels(s, btnH)
  local list, claiming, busy = API.inventory.Parcels()
  list = list or {}
  local _, availH = ui.GetContentRegionAvail()
  local listH = math.max(40 * s, availH - 6 * (btnH + 8 * s) - 16 * s) -- (room for the buttons and the Send fields)
  if #list == 0 then
    TC.Empty("No parcels waiting.", listH)
  else
    ui.BeginChild("##parcels", 0, listH, false)
    local cx, cy = ui.GetCursorScreenPos()
    local cw = ui.GetContentRegionAvail()
    local _, th = T.TextSize("Ag", T.font.small)
    local rh, isz = 38 * s, 30 * s
    local found = false
    for k, p in ipairs(list) do
      local y = cy + (k - 1) * rh
      local it = p.item
      local hit = T.Hit("##parcel" .. k, cx, y, cx + cw, y + rh - 2 * s, false)
      local hov = ui.IsItemHovered()
      if ui.IsItemClicked(ui.Mouse.Right) and not ui.GetIO().alt
          and API.windows.ClickChild(WINDOW, "ParcelList:" .. p.slot, "right") then
        T.TakeRightClick()
      end
      local picked = pickedParcel == p.slot
      if picked then found = true end
      if picked or hov then
        local a = picked and 0.16 or 0.06
        local col = picked and C.accent or C.ink
        ui.DrawRectFilled(cx, y, cx + cw, y + rh - 2 * s, col[1], col[2], col[3], a, 5 * s)
      end
      local tex, u0, v0, u1, v1 = API.assets.ItemIcon(it.icon)
      T.Icon(cx + 4 * s, y + (rh - isz) / 2 - 1 * s, isz, s, tex, u0, v0, u1, v1, nil, { radius = 5 })
      local nx = cx + isz + 14 * s
      local name = it.name .. ((it.stackable and it.count > 1) and ("  x" .. it.count) or "")
      T.Text(nx, y + 4 * s, T.Fit(name, cw - isz - 24 * s, T.font.small), it.magic and C.magic or C.text, T.font.small)
      local from = fromLine(p.from, p.sent)
      T.Text(nx, y + 4 * s + th, T.Fit(from, cw - isz - 24 * s, T.font.tiny), C.faint, T.font.tiny)
      if hov and p.note ~= "" then ui.SetTooltip(p.note) end
      if hit then pickedParcel, found = p.slot, true end
    end
    if not found then pickedParcel = nil end
    ui.Dummy(cw, #list * rh)
    ui.EndChild()
  end
  ui.Dummy(0, 2 * s)
  local w = ui.GetContentRegionAvail()
  local bw = (w - 8 * s) / 2
  local x, y = ui.GetCursorScreenPos()
  local take = pickedParcel or (list[1] and list[1].slot)
  if T.Button("##retrieve", x, y, x + bw, y + btnH, s, "Retrieve",
      { enabled = take ~= nil and not busy and claiming == 0,
        tooltip = pickedParcel and "Take the parcel picked above" or "Take the first parcel (or click one above)" }) then
    API.inventory.RetrieveParcel(take)
  end
  local label = claiming > 0 and string.format("Claiming... %d left", claiming)
    or (#list > 0 and ("Claim all (" .. #list .. ")") or "Claim all")
  if T.Button("##claimall", x + bw + 8 * s, y, x + w, y + btnH, s, label,
      { primary = true, enabled = #list > 0 and claiming == 0, tooltip = "Take every parcel here into your bags" }) then
    API.inventory.ClaimAllParcels()
  end
  ui.Dummy(w, btnH + 6 * s)
end

-- Sending a parcel (Hailstone over EQEmu's OP_ShopSendParcel): an item picked in the bags (a click on it while
-- the merchant is open), or money typed in or picked with the inventory's coin buttons (the game's quantity dialog
-- asks how much; that coin's box takes it); To and Note are the window's boxes. An item's Send is the window's
-- (a stack asks how many); money goes by hs.SendParcelMoney. The server's answer comes in the chat.
local sendMoney, coins, sendNote, moneySerial = false, { "", "", "", "" }, nil, nil
local COIN_NAMES = { "pp", "gp", "sp", "cp" }
local COIN_LONG = { "platinum", "gold", "silver", "copper" }
-- Send money asks first (Hailstone): the amount and the recipient as they were when Send money was clicked, sent
-- only by the popup's Send. { to, note, coins = { pp, gp, sp, cp } }
local moneyAsk = nil
local function amountText(n)
  local parts = {}
  for i = 1, 4 do if n[i] > 0 then parts[#parts + 1] = T.Thousands(n[i]) .. " " .. COIN_LONG[i] end end
  return table.concat(parts, ", ")
end
local function sendParcel(s, btnH)
  local _, _, _, sending, picked, money = API.inventory.Parcels()
  -- a pick with the inventory's coin buttons: that coin for sending, the Money side shown
  if money and money.serial ~= moneySerial then
    moneySerial, sendNote = money.serial, nil
    coins[money.coin + 1] = tostring(money.amount)
    sendMoney = true
  end
  TC.Caption("Send a parcel")
  local w = ui.GetContentRegionAvail()
  local x, y = ui.GetCursorScreenPos()
  local segW = 70 * s
  if T.Button("##sendItem", x, y, x + segW, y + btnH, s, "Item", { primary = not sendMoney }) then sendMoney = false end
  if T.Button("##sendMoney", x + segW + 4 * s, y, x + 2 * segW + 4 * s, y + btnH, s, "Money", { primary = sendMoney }) then
    sendMoney = true
  end
  local rx = x + 2 * segW + 14 * s
  if sendMoney then
    local p = { API.character.Money() }
    local cw = (x + w - rx - 3 * 6 * s) / 4
    for i = 1, 4 do
      ui.SetCursorScreenPos(rx + (i - 1) * (cw + 6 * s), y + 1 * s)
      ui.SetNextItemWidth(cw)
      local t, changed = ui.InputTextWithHint("##coin" .. i, COIN_NAMES[i] .. " (" .. (p[i] or 0) .. ")", coins[i], 12)
      if changed then coins[i], sendNote = t:gsub("%D", ""), nil end
    end
  elseif picked then
    local tex, u0, v0, u1, v1 = API.assets.ItemIcon(picked.icon)
    local isz = btnH
    T.Icon(rx, y, isz, s, tex, u0, v0, u1, v1, nil, { radius = 4 })
    local name = picked.name .. ((picked.stackable and picked.count > 1) and ("  x" .. picked.count) or "")
    T.Text(rx + isz + 8 * s, y + (btnH - select(2, T.TextSize("Ag"))) / 2, T.Fit(name, x + w - rx - isz - 8 * s), C.text)
  else
    T.Text(rx, y + (btnH - select(2, T.TextSize("Ag", T.font.small))) / 2, "Click an item or coin in your inventory",
      C.faint, T.font.small)
  end
  ui.SetCursorScreenPos(x, y + btnH + 6 * s)
  ui.TextColored(C.muted[1], C.muted[2], C.muted[3], 1, "To")
  ui.SameLine(60 * s)
  local to = W.Edit(WINDOW, "MW_Send_To_Edit", { hint = "The character's name", max = 64 })
  ui.TextColored(C.muted[1], C.muted[2], C.muted[3], 1, "Note")
  ui.SameLine(60 * s)
  local note = W.Edit(WINDOW, "MW_Note_Edit", { hint = "A note with the parcel (optional)", max = 128 })
  ui.Dummy(0, 2 * s)
  local bx, by = ui.GetCursorScreenPos()
  local bw = 120 * s
  if sendMoney then
    local n = {}
    for i = 1, 4 do n[i] = tonumber(coins[i]) or 0 end
    local copper = n[1] * 1000 + n[2] * 100 + n[3] * 10 + n[4]
    local any = copper > 0 and copper <= 2147483647
    if copper > 2147483647 then sendNote = "That is too much to send at once." end
    if T.Button("##sendmoneybtn", bx, by, bx + bw, by + btnH, s, sending and "Sending..." or "Send money",
        { primary = true, enabled = any and to ~= "" and not sending, tooltip = "Send this money to " .. (to ~= "" and to or "...") }) then
      moneyAsk = { to = to, note = note, coins = n }
      ui.OpenPopup("##confirmparcelmoney")
    end
    if ui.BeginPopup("##confirmparcelmoney") then
      local ask = moneyAsk
      if ask then
        ui.Text("Send " .. amountText(ask.coins) .. " to " .. ask.to .. "?")
        if ask.note ~= "" then ui.TextColored(C.muted[1], C.muted[2], C.muted[3], 1, "Note: " .. ask.note) end
        ui.Dummy(0, 4 * s)
        if ui.Button("Send") then
          local m = ask.coins
          sendNote = API.inventory.SendParcelMoney(ask.to, ask.note, m[1], m[2], m[3], m[4])
          if not sendNote then coins = { "", "", "", "" } end
          moneyAsk = nil
          ui.CloseCurrentPopup()
        end
        ui.SameLine()
      end
      if ui.Button("Cancel") or ui.IsKeyPressed(ui.Key.Escape) or not ask then
        moneyAsk = nil
        ui.CloseCurrentPopup()
      end
      ui.EndPopup()
    end
  else
    ui.SetCursorScreenPos(bx, by)
    W.Button(WINDOW, "MW_Send_Button", sending and "Sending..." or "Send",
      { width = bw, height = btnH, primary = true,
        tooltip = picked and ("Send " .. picked.name .. " to " .. (to ~= "" and to or "...")) or "Pick an item in your bags first" })
  end
  local message = sendMoney and sendNote or nil
  if not sendMoney then message = API.windows.Text(WINDOW, "MW_SendStatus") end
  if message and message ~= "" then
    T.Text(bx + bw + 10 * s, by + (btnH - select(2, T.TextSize("Ag", T.font.small))) / 2, T.Fit(message, w - bw - 10 * s, T.font.small),
      C.danger or C.faint, T.font.small)
    if ui.IsMouseHoveringRect(bx + bw, by, bx + w, by + btnH) then ui.SetTooltip(message) end
  end
  ui.SetCursorScreenPos(bx, by)
  ui.Dummy(w, btnH + 4 * s)
end

local PURCHASE = { { "Buy & Sell", 0 } }
local PAGES = { PURCHASE[1], { "Parcels", 2 } }
local SELLING_OPTS = { tooltip = "Click to stop" }

local OPTS = {
  size = function() return 440, 520 end,
  resizable = { 340, 320 },
}
local session
local function opened()
  local current = API.windows.Text(WINDOW, "MW_Session")
  if session == current then return end
  session, pickedParcel, moneySerial = current, nil, nil
  sendNote, moneyAsk, sendMoney = nil, nil, false
  coins = { "", "", "", "" }
  rowsReadAt = -math.huge
end

local function body(x, y, w, h, s)
  opened()
  local _, lh = ui.CalcTextSize("Ag")
  local btnH = lh + 10 * s
  local parcelsHere = API.windows.ChildShown(WINDOW, "MW_ParcelPage")
  local page = W.Tabs(WINDOW, "MW_MerchantSubwindows", parcelsHere and PAGES or PURCHASE)
  local footer = btnH + 12 * s
  ui.BeginChild("##merchantpage", 0, -footer, false)
  if page == 2 and parcelsHere then
    parcels(s, btnH)
    sendParcel(s, btnH)
  else
    purchasePage(s, h, btnH)
  end
  ui.EndChild()
  -- footer: your purse and Done
  ui.Separator()
  local fx, fy = ui.GetCursorScreenPos()
  local fw = ui.GetContentRegionAvail()
  ui.SetCursorScreenPos(fx, fy + (btnH - lh) / 2)
  ui.TextColored(C.muted[1], C.muted[2], C.muted[3], 1, "You have")
  ui.SameLine()
  local p, g, sv, c = API.character.Money()
  TC.Amount({ p, g, sv, c })
  local done, total, mode = API.inventory.ItemJob()
  local junkW = 130 * s
  local jx = fx + fw - 90 * s - 8 * s - junkW
  if done and mode == "sell" then
    if T.Button("##selljunk", jx, fy, jx + junkW, fy + btnH, s, string.format("Selling %d / %d", done, total),
        SELLING_OPTS) then API.inventory.StopItemJob() end
  else
    local n = tools.JunkCarried()
    if T.Button("##selljunk", jx, fy, jx + junkW, fy + btnH, s, n > 0 and ("Sell marked (" .. n .. ")") or "Sell marked",
        { enabled = n > 0, tooltip = tools.Note() or (n > 0 and "Sell every item you marked to sell"
          or "Mark items to sell in the Advanced Inventory first") }) then tools.SellJunk() end
  end
  ui.SetCursorScreenPos(fx + fw - 90 * s, fy)
  W.Button(WINDOW, "MW_Done_Button", "Done", { width = 90 * s, height = btnH })
end

ui.window("Merchant", function()
  if not API.session.InGame() then return end
  hud.Dialog(WINDOW, "Merchant", OPTS, body)
end)
