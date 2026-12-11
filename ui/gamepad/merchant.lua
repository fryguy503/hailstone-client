-- Merchant (gamepad pack): stands in for MerchantWnd. Its pages, LB / RB to switch:
--   Buy      the merchant's goods; A buys the focused one (the stock Buy button: the quantity dialog asks how many)
--   Sell     your bags; A sells the focused item (selected by a click on its slot, as with the merchant open in the
--            game, then the stock Sell button and its quantity dialog)
--   Parcels  at a parcel merchant (EQEmu's): the parcels waiting, A retrieves the focused one, X claims them all;
--            Y sends one: To and Note on the keyboard, then A on an item of your bags sends it (the stock Send
--            button: a stack asks how many), or money: A on a coin of your purse (the inventory's coin buttons: the
--            quantity dialog asks how much) picks it, and Send money sends what is picked, else asks the platinum
--            on the keyboard (hs.SendParcelMoney). Each send is asked first (Yes / No, Hailstone), and an item's
--            "sent" shows only once it has left the bags
--   Recover  the stock window's buy back page (its Recover button; the client has no buy back list yet, so the page
--            says there is nothing to buy back, as the modern pack's does)
-- Hailstone, as the modern pack's merchant has it: on Sell, X sells every carried item marked Sell (hs.SellJunk, one
-- after the other; X again stops it), RT steps the focused item's mark (Keep, Sell, none: lib/itemmarks.lua, shown on
-- every slot).
-- Y inspects the focused item. On Buy, X switches "Usable only" (the stock MW_UsableButton, on to start); the bar
-- over the goods searches them by name (the on-screen keyboard), sorts them (name, price, level, how many) and
-- switches "Affordable only" (the pack's own, as the modern pack's: the game is not asked). The price and the
-- merchant's rules are the stock window's.
local API = hs.UI
local T = dofile("lib/theme.lua")
local pad = dofile("lib/pad.lua")
local W = dofile("lib/window.lua")
local I = dofile("lib/items.lua")
local K = dofile("lib/keyboard.lua")
local X = dofile("lib/exchange.lua")
local Marks = dofile("lib/itemmarks.lua")
local M = dofile("lib/markets.lua")
local C = T.C

local MW = "MerchantWnd"
local page = 1 -- 1 buy, 2 sell, 3 parcels, 4 recover
local markHint = nil -- last frame's RT hint on Sell (the focused item's next mark)
local buyList = { offset = 0 }
local pendingBuy, pendingSell = nil, nil -- a row / slot selected this frame, its button pressed next frame
local parcelList = { offset = 0 }
local sendMode, pendingSend, parcelNote = false, nil, nil
local sendQ = {} -- the question before a parcel goes (W.confirm)
local shownFrame = nil -- the last frame the window was drawn: a pending press is for the frame after it only
-- An item's send in flight: { slot, bag, name, count, to, frame, dialog, seen, answeredAt } from the stock Send's
-- click until the item leaves the bags ("sent"), or the send is dropped (a quantity dialog cancelled, a refusal).
local awaitSend = nil
-- the money picked with the purse's coins (hs.Parcels' money, by its serial), platinum first
local sendCoins, moneySerial = { 0, 0, 0, 0 }, nil
local kb, kbFor = K.new(), nil -- the keyboard, and what it types ("to", "note", "money")
-- The pad's focus: on the first row or slot when a page shows (the other page's item is gone), and on the slot now in
-- the sold item's place when it leaves the bags.
local sellFocus, sellRefocus, lastPage
local recoverFocus = false -- the Recover page's button takes the pad's focus when the page shows
local RECOVER_OPTS = { disabled = true }

-- The goods' search, sort and Affordable only (lib/markets.lua's view; F the search's keyboard).
local F = M.form()
local function priceOf(r) return M.coinsOf(r.texts, 4) end
local goods = M.view({ key = "merchant", text = function(r) return r.texts[2] end, prompt = "Show only the goods named",
  sorts = { { "Name", function(r) return r.texts[2] end }, { "Price: lowest", priceOf },
    { "Price: highest", priceOf, desc = true }, { "Level", function(r) return tonumber(r.texts[8] or "") or 0 end },
    { "Most in stock", function(r) return tonumber(r.texts[3] or "") or math.huge end, desc = true } },
  toggles = { { "Affordable only", function(r, purse) return priceOf(r) <= (purse or 0) end } } })

local UNITS = { { 4, "pp" }, { 5, "gp" }, { 6, "sp" }, { 7, "cp" } }
local function coins(texts)
  local out = {}
  for _, u in ipairs(UNITS) do
    local v = tonumber(texts[u[1]] or "") or 0
    if v > 0 then out[#out + 1] = v .. u[2] end
  end
  return #out > 0 and table.concat(out, " ") or "free"
end

-- A parcel's date ("Nov 22"), made once per time rather than a frame. The time is the server's: one out of os.date's
-- range (or a platform's that refuses it) shows no date rather than raising every frame.
local sentDates = {}
local function sentDate(t)
  local d = sentDates[t]
  if d == nil then
    d = false
    if type(t) == "number" and t > 0 and t < 4102444800 then -- (before 2100: a 32-bit time_t's range and more)
      local ok, r = pcall(os.date, "%b %d", math.floor(t))
      if ok and type(r) == "string" then d = r end
    end
    sentDates[t] = d
  end
  return d or nil
end

-- Follows an item's send (awaitSend) with the frame's parcel state: "sent" once the item has left its slot (or
-- the stack is smaller), "not sent" when the stock Send's click sent nothing (its quantity dialog cancelled, the
-- item refused) or the merchant answered and the item stayed. (The server's own words come in the chat.)
local function watchSend(sending)
  local a = awaitSend
  if not a or pendingSend then return end
  local now = API.inventory.Item(a.slot, a.bag)
  if not now or now.name ~= a.name or (now.count or 0) < a.count then
    parcelNote, awaitSend = a.name .. " sent to " .. a.to, nil
    return
  end
  if sending then
    a.seen = true
  elseif a.seen then
    -- answered: the server's delete may come just after its answer, so the item has a moment to go
    a.answeredAt = a.answeredAt or ui.GetTime()
    if ui.GetTime() - a.answeredAt > 2 then
      parcelNote, awaitSend = a.name .. " was not sent (the chat says why).", nil
    end
  elseif API.windows.Shown("QuantityWnd") then
    a.dialog = true
  elseif a.dialog or ui.GetFrameCount() > a.frame + 1 then
    -- the quantity dialog put away without a send, or the click sent nothing (the item refused)
    parcelNote, awaitSend = a.name .. " was not sent.", nil
  end
end

-- The pages in the tabs' order (the stock window's: Purchase, Recover, Parcels), with Parcels at a parcel merchant only.
local PAGE_NAMES = { "Buy", "Sell", "Parcels", "Recover" }
local TABS2, TABS3 = { 1, 2, 4 }, { 1, 2, 4, 3 }
-- The stock tab box's page for each of these (MW_MerchantSubwindows: 0 Purchase, 1 Recover, 2 Parcels).
local STOCK_PAGE = { 0, 0, 2, 1 }
local function stepPage(order, step)
  for i, id in ipairs(order) do
    if id == page then return order[math.max(1, math.min(#order, i + step))] end
  end
  return order[1]
end
local bagSlots = {} -- the bag slots' items, read once a frame (I.readBagSlots)

local function tabs(x0, y0, parcelsHere)
  local order = parcelsHere and TABS3 or TABS2
  local x = x0
  T.font(22)
  for _, i in ipairs(order) do
    local l = PAGE_NAMES[i]
    local tw, th = ui.CalcTextSize(l)
    local w = tw + T.px(40)
    T.rect(x, y0, x + w, y0 + th + T.px(16), page == i and C.accent or C.raised, page == i and 0.9 or 1, T.px(10))
    T.textIn(x, y0, x + w, y0 + th + T.px(16), l, page == i and C.onAccent or C.text, 0.5)
    if T.mouseOver(x, y0, x + w, y0 + th + T.px(16)) and ui.IsMouseClicked(ui.Mouse.Left) then page = i end
    x = x + w + T.px(10)
  end
  local _, th = ui.CalcTextSize("Ag")
  T.unfont()
  return y0 + th + T.px(28)
end

ui.window("Merchant", function()
  if not W.shown(MW) then
    -- (a press asked for on the last frame of one merchant must not land on the next merchant's first)
    sendQ.confirm, awaitSend = nil, nil
    pendingBuy, pendingSell, pendingSend = nil, nil, nil
    shownFrame = nil
    F.kb.open = false
    return
  end
  local frame = ui.GetFrameCount()
  if shownFrame ~= frame - 1 then
    -- (not drawn last frame: what it asked for then is for a window that has gone)
    if pendingSend then awaitSend = nil end
    pendingBuy, pendingSell, pendingSend = nil, nil, nil
  end
  shownFrame = frame
  T.frame()
  X.frame() -- runs a purse coin's click once A is up (its quantity dialog)
  -- the stock button the previous frame asked for, once the selection is the game's
  if pendingBuy then API.windows.ClickChild(MW, "MW_Buy_Button", "left") pendingBuy = nil end
  if pendingSell then API.windows.ClickChild(MW, "MW_Sell_Button", "left") pendingSell = nil end
  if pendingSend then
    API.windows.ClickChild(MW, "MW_Send_Button", "left")
    pendingSend = nil
    if awaitSend then awaitSend.frame = ui.GetFrameCount() end
  end
  -- (read once a frame, after the clicks above: each read builds the parcel list)
  local parcelRows, parcelClaiming, _, parcelSending, _, parcelMoney = API.inventory.Parcels()
  watchSend(parcelSending)
  local parcelsHere = parcelRows ~= nil
  if page == 3 and not parcelsHere then page = 1 end
  local title = API.windows.Title(MW) or ""
  local pp, gp, sp, cp = API.character.Money()
  local hints = { { "a", page == 1 and "Buy" or "Sell" }, { "y", "Inspect" }, { "lb", "Previous page" }, { "rb", "Next page" }, { "b", "Close" } }
  local _, usableOnly = API.windows.ChildState(MW, "MW_UsableButton")
  if page == 1 then table.insert(hints, 3, { "x", usableOnly and "Show everything" or "Usable only" }) end
  local jobText, jobMode = Marks.JobText()
  local junk = Marks.JunkCarried()
  if page == 2 then
    table.insert(hints, 2, { "x", jobMode == "sell" and "Stop selling" or ("Sell marked (" .. junk .. ")") })
    if markHint then table.insert(hints, 4, { "rt", markHint }) end
  elseif page == 4 then
    hints = { { "a", "Select" }, { "lb", "Previous page" }, { "rb", "Next page" }, { "b", "Close" } }
  end
  if kb.open or F.kb.open then
    hints = K.HINTS
  elseif sendQ.confirm then
    hints = { { "a", "Select" }, { "b", "No" } }
  elseif page == 3 and sendMode then
    hints = { { "a", "Send" }, { "y", "Back to the parcels" }, { "b", "Back" } }
  elseif page == 3 then
    hints = { { "a", "Retrieve" }, { "x", "Claim all" }, { "y", "Send a parcel" }, { "lb", "Previous page" }, { "b", "Close" } }
  end
  local sellMark -- (the focused bag item's RT hint, kept for the next frame's hints)
  if W.begin("Merchant", { w = 1500, h = 900, title = title ~= "" and title or "Merchant",
        subtitle = string.format("You have %dpp %dgp %dsp %dcp", pp or 0, gp or 0, sp or 0, cp or 0),
        hints = hints }) then
    local order = parcelsHere and TABS3 or TABS2
    if not kb.open and not F.kb.open and not sendQ.confirm and W.pressed("lb") then page = stepPage(order, -1) end
    if not kb.open and not F.kb.open and not sendQ.confirm and W.pressed("rb") then page = stepPage(order, 1) end
    if page ~= 1 then F.kb.open = false end
    if page ~= 3 then sendQ.confirm = nil end
    if page ~= lastPage then
      if page == 1 then buyList.focusNext = 1 elseif page == 4 then recoverFocus = true else sellRefocus = 1 end
      buyList.lastFocus = nil
      lastPage = page
    end
    -- the stock window's page: Purchase (Buy and Sell), Recover or Parcels, where the purse's coins pick money to send
    API.windows.SetTabPage(MW, "MW_MerchantSubwindows", STOCK_PAGE[page])
    local x0, y0, x1, y1 = W.area()
    local wx, wy = ui.GetWindowPos()
    local listX1 = x1 - T.px(420)
    local top = tabs(x0, y0, parcelsHere)
    ui.SetCursorPos(x0 - wx, top - wy)
    local focusedItem, focusedWhere, focusedRow, focusedCompare
    if page == 1 and M.modal(F, x0, top, listX1, y1) then
      ui.Dummy(1, 1) -- (the search's keyboard in the goods' place)
    elseif page == 1 then
      if not kb.open and W.pressed("x") then
        API.windows.ClickChild(MW, "MW_UsableButton", "left")
        buyList.focusNext, buyList.lastFocus = 1, nil
      end
      local pp, gp, sp, cp = API.character.Money()
      goods.extra = (pp or 0) * 1000 + (gp or 0) * 100 + (sp or 0) * 10 + (cp or 0)
      local listTop = M.viewBar(F, goods, x0, listX1 - T.px(14), top, { list = buyList })
      local all, _, version = M.rows(MW, "ItemList")
      local order = M.order(goods, all, version)
      local rows = #order
      ui.SetCursorPos(x0 - wx, listTop - wy)
      if #all == 0 then
        T.draw(x0, listTop, usableOnly and "Nothing here you can use. X shows everything." or "Nothing for sale.", C.dim)
      elseif rows == 0 then
        T.draw(x0, listTop, "No good matches the search or Affordable only.", C.dim)
      end
      local rowH = 64
      local visible = math.max(1, math.floor((y1 - listTop) / T.px(rowH + 10)))
      W.list("buy", buyList, rows, visible, rowH, listX1 - x0, function(i, rx0, ry0, rx1, ry1, focused)
        local r = order[i]
        if not r then return end
        local texts, tex, uv = r.texts, r.tex, r.uv
        local s = ry1 - ry0 - T.px(12)
        if tex then T.icon(tex, uv[1], uv[2], uv[3], uv[4], rx0 + T.px(8), ry0 + T.px(6), rx0 + T.px(8) + s, ry0 + T.px(6) + s) end
        local qty = (texts[3] or "") ~= "" and (" x" .. texts[3]) or ""
        T.textIn(rx0 + s + T.px(24), ry0, rx1 - T.px(260), ry1, T.fit((texts[2] or "") .. qty, rx1 - rx0 - s - T.px(300)), C.text, 0)
        local lvl = (texts[8] or "") ~= "" and ("Lvl " .. texts[8] .. "   ") or ""
        local price = coins(texts)
        T.textIn(rx1 - T.px(300), ry0, rx1 - T.px(14), ry1, lvl .. price, priceOf(r) > goods.extra and C.faint or C.endurance, 1)
        if focused then
          focusedWhere = "Price: " .. price
          focusedRow = { name = texts[2] or "", qty = texts[3] or "", price = price, tex = tex, uv = uv }
          focusedCompare = API.compare.SlotItem(MW, "ItemList:" .. r.index) -- Hailstone: against what you wear
          if buyList.lastFocus ~= r.index then -- select it in the stock window: the price and the item to inspect
            buyList.lastFocus = r.index
            API.windows.ListClick(MW, "ItemList", r.index, "left")
          end
          if W.pressed("y") then API.windows.ListClick(MW, "ItemList", r.index, "right") end
        end
      end, function(i)
        local r = order[i]
        if not r then return end
        API.windows.ListClick(MW, "ItemList", r.index, "left")
        pendingBuy = true
      end)
    elseif page == 4 then
      -- Recover: the stock page's Recover button (no buy back list yet: it stays disabled, as the modern pack's)
      T.draw(x0, top, "Nothing to buy back.", C.dim)
      ui.SetCursorPos(x0 - wx, top + T.px(44) - wy)
      if recoverFocus then
        ui.SetKeyboardFocusHere()
        recoverFocus = false
      end
      RECOVER_OPTS.disabled = API.windows.ChildState(MW, "MW_Recover_Button") ~= true
      if T.button("##recover", "Recover", T.px(260), T.px(64), RECOVER_OPTS, pad) then
        API.windows.ClickChild(MW, "MW_Recover_Button", "left")
      end
    elseif page == 3 and kb.open then
      local r = K.draw(kb, pad, x0, top, math.min(listX1 - x0, T.px(1100)))
      if r == "ok" then
        local t = kb.text:match("^%s*(.-)%s*$") or ""
        if kbFor == "to" then API.windows.SetText(MW, "MW_Send_To_Edit", t)
        elseif kbFor == "note" then API.windows.SetText(MW, "MW_Note_Edit", t)
        elseif kbFor == "money" then
          local n = tonumber(t:match("%d+") or "")
          local to = API.windows.Text(MW, "MW_Send_To_Edit") or ""
          if n and n > 0 then
            sendQ.confirm = { "Send " .. n .. "pp to " .. to .. "?", function()
              parcelNote = API.inventory.SendParcelMoney(to, API.windows.Text(MW, "MW_Note_Edit") or "", n, 0, 0, 0)
                or (n .. "pp sent to " .. to)
            end }
          end
        end
      end
    elseif page == 3 and not sendMode then
      -- the parcels waiting here
      local list, claiming = parcelRows or {}, parcelClaiming
      if #list == 0 then
        T.draw(x0, top, "No parcels waiting. Y sends one.", C.dim)
        ui.Dummy(1, 1)
      else
        local rowH = 64
        local visible = math.max(1, math.floor((y1 - top) / T.px(rowH + 10)))
        W.list("parcels", parcelList, #list, visible, rowH, listX1 - x0, function(i, rx0, ry0, rx1, ry1, focused)
          local p = list[i]
          local it = p.item
          local s = ry1 - ry0 - T.px(12)
          local tex, u0, v0, u1, v1 = API.assets.ItemIcon(it.icon)
          if tex then T.icon(tex, u0, v0, u1, v1, rx0 + T.px(8), ry0 + T.px(6), rx0 + T.px(8) + s, ry0 + T.px(6) + s) end
          local name = it.name .. ((it.stackable and it.count > 1) and (" x" .. it.count) or "")
          local from = p.from ~= "" and ("From " .. p.from) or "From the server"
          T.textIn(rx0 + s + T.px(24), ry0, rx1 - T.px(300), ry1, T.fit(name, rx1 - rx0 - s - T.px(340)), C.text, 0)
          T.textIn(rx1 - T.px(300), ry0, rx1 - T.px(14), ry1, T.fit(from, T.px(286)), C.dim, 1)
          if focused then
            focusedItem = it
            local date = sentDate(p.sent)
            focusedWhere = from .. (date and (", " .. date) or "") .. (p.note ~= "" and (": " .. p.note) or "")
          end
        end, function(i) API.inventory.RetrieveParcel(list[i].slot) end)
      end
      if not kb.open and W.pressed("x") and #list > 0 and claiming == 0 then API.inventory.ClaimAllParcels() end
      if not kb.open and W.pressed("y") then sendMode, sellRefocus, parcelNote = true, 1, nil end
    elseif page == 3 and sendQ.confirm then
      ui.Dummy(1, 1) -- (the question is drawn over the window at the end)
    elseif page == 3 then
      -- sending: To, Note and money, then your bags (A on an item sends it)
      local sending, money = parcelSending, parcelMoney
      if money and money.serial ~= moneySerial then
        moneySerial = money.serial
        sendCoins[money.coin + 1] = money.amount
      end
      local picked = {}
      for i, u in ipairs({ "pp", "gp", "sp", "cp" }) do
        if sendCoins[i] > 0 then picked[#picked + 1] = sendCoins[i] .. u end
      end
      local to = API.windows.Text(MW, "MW_Send_To_Edit") or ""
      local note = API.windows.Text(MW, "MW_Note_Edit") or ""
      local gap = T.px(10)
      local bh, bw = T.px(84), (listX1 - x0 - 2 * gap) / 3
      if sellRefocus == 1 then ui.SetKeyboardFocusHere() sellRefocus = nil end
      if T.button("##pto", "To", bw, bh, { sub = to ~= "" and to or "Pick a name", align = 0 }, pad) then
        kbFor = "to"
        K.open(kb, "Send the parcel to", to, 63, true)
      end
      ui.SameLine(0, gap)
      if T.button("##pnote", "Note", bw, bh, { sub = note ~= "" and note or "None", align = 0 }, pad) then
        kbFor = "note"
        K.open(kb, "A note with the parcel", note, 127)
      end
      ui.SameLine(0, gap)
      if T.button("##pmoney", "Send money", bw, bh,
          { sub = #picked > 0 and table.concat(picked, " ") or "Platinum", align = 0, disabled = to == "" or sending }, pad) then
        if #picked > 0 then
          local amount, c = table.concat(picked, " "), { sendCoins[1], sendCoins[2], sendCoins[3], sendCoins[4] }
          sendQ.confirm = { "Send " .. amount .. " to " .. to .. "?", function()
            local why = API.inventory.SendParcelMoney(to, note, c[1], c[2], c[3], c[4])
            parcelNote = why or (amount .. " sent to " .. to)
            if not why then sendCoins = { 0, 0, 0, 0 } end
          end }
        else
          kbFor = "money"
          K.open(kb, "Platinum to send to " .. to, "", 9)
        end
      end
      -- your purse: the inventory's coin buttons, which on this page pick money to send
      local mine = { API.character.Money() }
      X.coinRow("pcoin", x0, listX1 - x0, function(i) return mine[i + 1] end,
        function(i) X.afterA(function() API.windows.ClickChild("InventoryWindow", "IW_Money" .. i, "left") end) end,
        { outlined = function(i) return select(2, API.windows.ChildState("InventoryWindow", "IW_Money" .. i)) == true end })
      local size = T.px(76)
      local per = math.max(1, math.floor((listX1 - x0 + gap) / (size + gap)))
      local n = 0
      local function cell(slot, bag, item, where)
        if n % per ~= 0 then ui.SameLine(0, gap) end
        n = n + 1
        local clicked, focused = T.slot(I.cellId("send", slot, bag), item, size, {}, pad)
        if focused then focusedItem, focusedWhere = item, where end
        if clicked and item then
          if to == "" then
            parcelNote = "Pick who it is for first (To)."
          elseif not sending and not awaitSend then
            local name, count = item.name, item.count or 1
            sendQ.confirm = { "Send " .. name .. " to " .. to .. "?", function()
              -- (the bags may have changed while it was asked: only the same item goes)
              local now = API.inventory.Item(slot, bag)
              if not now or now.name ~= name then
                parcelNote = name .. " has moved: pick it again."
                return
              end
              API.inventory.ClickSlot(slot, bag, "left") -- selects it for the merchant
              pendingSend = true
              awaitSend = { slot = slot, bag = bag, name = name, count = now.count or count, to = to, frame = math.huge }
              parcelNote = "Sending " .. name .. " to " .. to .. "..."
            end }
          end
        end
      end
      -- (a click here only selects an item for the merchant: nothing moves, so the slots are read once)
      I.readBagSlots(bagSlots)
      for slot = 23, 32 do
        local it = bagSlots[slot]
        if it and (it.bagSlots or 0) == 0 then cell(slot, nil, it, API.inventory.SlotName(slot)) end
      end
      for slot = 23, 32 do
        local bag = bagSlots[slot]
        if bag and (bag.bagSlots or 0) > 0 then
          for i = 0, bag.bagSlots - 1 do
            local it = API.inventory.Item(slot, i)
            if it then cell(slot, i, it, bag.name) end
          end
        end
      end
      if not kb.open and W.pressed("y") then sendMode = false parcelList.focusNext = 1 end
    else
      -- your bags: the ten bag slots, then each bag's contents
      -- X: Sell marked (Hailstone: every carried item marked Sell, one sale after the other), or stop the sales
      if not kb.open and W.pressed("x") then
        if jobMode == "sell" then API.inventory.StopItemJob() else Marks.SellJunk() end
      end
      local size, gap = T.px(76), T.px(8)
      local per = math.max(1, math.floor((listX1 - x0 + gap) / (size + gap)))
      local n = 0
      local focusedAt
      local function cell(slot, bag, item, where)
        if n % per ~= 0 then ui.SameLine(0, gap) end
        n = n + 1
        if sellRefocus == n then ui.SetKeyboardFocusHere() sellRefocus = nil end
        local clicked, focused, sx0, sy0, sx1, sy1 = T.slot(I.cellId("sell", slot, bag), item, size, T.NO_OPTS, pad)
        Marks.Draw(sx0, sy0, sx1, sy1, item)
        if focused then
          focusedItem, focusedWhere, focusedAt = item, where, n
          if item then
            if W.pressed("rt") then Marks.Cycle(item) end -- Hailstone: the item's mark (Keep, Sell, none)
            sellMark = Marks.CycleHint(item)
          end
          if item then focusedCompare = API.compare.Item(slot, bag) end -- Hailstone: against what you wear
          if W.pressed("y") and item then API.inventory.ClickSlot(slot, bag, "rightheld") end
        end
        if clicked and item then
          API.inventory.ClickSlot(slot, bag, "left") -- selects it for the merchant
          pendingSell = true
        end
      end
      -- (a click here only selects an item for the merchant: nothing moves, so the slots are read once)
      I.readBagSlots(bagSlots)
      for slot = 23, 32 do
        local it = bagSlots[slot]
        if it and (it.bagSlots or 0) == 0 then cell(slot, nil, it, API.inventory.SlotName(slot)) end
      end
      for slot = 23, 32 do
        local bag = bagSlots[slot]
        if bag and (bag.bagSlots or 0) > 0 then
          for i = 0, bag.bagSlots - 1 do
            local it = API.inventory.Item(slot, i)
            if it then cell(slot, i, it, bag.name) end
          end
        end
      end
      if n == 0 then T.draw(x0, top, "Nothing to sell.", C.dim) end
      if sellRefocus and sellRefocus > n then sellRefocus = n > 0 and n or nil end
      if focusedAt then
        sellFocus = focusedAt
      elseif sellFocus and W.focused() and n > 0 then -- the focused item was sold
        sellRefocus = math.min(sellFocus, n)
        sellFocus = nil
      end
    end
    -- the right column: the focused item, the stock window's selection
    if page >= 2 then
      I.summary(focusedItem, focusedWhere, listX1 + T.px(24), y0, x1, y1 - T.px(170), focusedCompare)
    else -- the merchant's row: its icon, name and price (Y shows the item's details)
      local px0, py1 = listX1 + T.px(24), y1 - T.px(170)
      T.rect(px0, y0, x1, py1, C.sunken, 1, T.px(14))
      local p = T.px(18)
      if focusedRow then
        local s = T.px(72)
        T.rect(px0 + p, y0 + p, px0 + p + s, y0 + p + s, C.raised, 1, T.px(10))
        if focusedRow.tex then
          local uv = focusedRow.uv
          T.icon(focusedRow.tex, uv[1], uv[2], uv[3], uv[4], px0 + p + T.px(6), y0 + p + T.px(6), px0 + p + s - T.px(6), y0 + p + s - T.px(6))
        end
        T.font(24)
        local tx = px0 + p + s + T.px(14)
        T.draw(tx, y0 + p, T.fit(focusedRow.name, x1 - p - tx))
        T.unfont()
        T.font(20)
        local _, lh = ui.CalcTextSize("Ag")
        local y = y0 + p + s + T.px(14)
        T.draw(px0 + p, y, "Price: " .. focusedRow.price, C.endurance)
        if focusedRow.qty ~= "" then T.draw(px0 + p, y + lh + T.px(4), "In stock: " .. focusedRow.qty, C.dim) end
        T.unfont()
        I.comparison(focusedCompare, px0 + p, y + 2 * (lh + T.px(4)), x1 - p, py1 - p - T.px(40))
        T.font(18)
        T.hints(pad, { { "y", "Item details" } }, px0 + p, py1 - p - T.px(30), T.px(30))
        T.unfont()
      end
    end
    local sy = y1 - T.px(150)
    T.rect(listX1 + T.px(24), sy, x1, y1, C.sunken, 1, T.px(14))
    T.font(18)
    if page == 3 then
      local claiming, sending = parcelClaiming, parcelSending
      T.draw(listX1 + T.px(42), sy + T.px(16), "PARCELS", C.dim)
      T.unfont()
      T.font(22)
      local status = (claiming or 0) > 0 and string.format("Claiming... %d left", claiming)
        or (sending and "Sending..." or parcelNote or (sendMode and "A on an item sends it" or "Y sends a parcel"))
      T.textIn(listX1 + T.px(42), sy + T.px(48), x1 - T.px(18), y1 - T.px(12), T.fit(status, x1 - listX1 - T.px(60)), C.text, 0)
      T.unfont()
      W.confirm(sendQ) -- (over everything: drawn last)
    else
      T.draw(listX1 + T.px(42), sy + T.px(16), "SELECTED", C.dim)
      local line = jobText or Marks.Note() -- (Sell marked: its progress, or why it did not start)
      if line then T.textIn(listX1 + T.px(150), sy + T.px(6), x1 - T.px(18), sy + T.px(40), T.fit(line, x1 - listX1 - T.px(170)), jobText and C.dim or C.bad, 1) end
      T.unfont()
      T.font(22)
      local selName = API.windows.Text(MW, "MW_SelectedItemLabel") or ""
      T.draw(listX1 + T.px(42), sy + T.px(48), T.fit(selName ~= "" and selName or "-", x1 - listX1 - T.px(60)))
      T.draw(listX1 + T.px(42), sy + T.px(88), API.windows.Text(MW, "MW_SelectedPriceLabel") or "", C.endurance)
      T.unfont()
    end
  end
  markHint = page == 2 and sellMark or nil
  local close = W.back(M.back(F, W.finish()), sendQ, kb)
  if close and page == 3 and sendMode then
    sendMode, close = false, false
    parcelList.focusNext = 1
  end
  if close then API.windows.Show(MW, false) end
end)
