-- Potion Belt (gamepad pack): the belt the HUD shows (hudextras.lua; the HUD takes no focus), as a window the pad
-- drives, opened from the main menu's Potion Belt tile. The five belt slots on top: A uses the slot's item, or with an
-- item held puts that item on the slot (the game then puts it away); Y holds the right button on it (the game's
-- hold: its details); LB puts the slot's item on a hot button or a cross hotbar slot (the slot picker): an item hot
-- button for the first one you carry, as the inventory's LB makes (the stock belt's own hot button, its left button
-- held, is not built in either pack). Your bags under them: A picks an item up (the game's slot logic), X puts the
-- held item away.
-- Every slot click is the stock PotionBeltWnd's (hs.ClickChild: "left" stores the cursor's item, "right" uses the
-- slot, "rightheld" the hold), so the slots you may use and the rules are the game's.
local API = hs.UI
local T = dofile("lib/theme.lua")
local pad = dofile("lib/pad.lua")
local W = dofile("lib/window.lua")
local AS = dofile("lib/assign.lua")
local X = dofile("lib/exchange.lua")
local C = T.C

local PB = "PotionBeltWnd"
local NAME = "Potion Belt"
local SLOT_IDS, LABEL_IDS, BUTTON_IDS, NUMBERS = {}, {}, {}, {}
for i = 0, 4 do
  SLOT_IDS[i] = "PotionSlot" .. i
  LABEL_IDS[i] = "PotionSlotLabel" .. i
  BUTTON_IDS[i] = "##belt" .. i
  NUMBERS[i] = tostring(i + 1)
end
local NO_OPTS = {}
local HINTS_EMPTY = { { "a", "Use" }, { "y", "Details" }, { "lb", "Assign to slot" }, { "x", "Put away" }, { "b", "Close" } }
local HINTS_HELD = { { "a", "Put on the belt / put down" }, { "x", "Put away" }, { "b", "Close" } }
local nav, bags = {}, {}
local focusFirst = false
local message, messageAt

-- The first item named `name` you carry: its general slot and its place in a bag (nil for the slot itself), in
-- slot order. Read only when asked (a press), not each frame.
local function carried(name)
  for slot = 23, 32 do
    local it = API.inventory.Item(slot)
    if it then
      if it.name == name then return slot, nil end
      for i = 0, (it.bagSlots or 0) - 1 do
        local inner = API.inventory.Item(slot, i)
        if inner and inner.name == name then return slot, i end
      end
    end
  end
end

-- The belt slot's item on a hot button (the slot picker): an item hot button made by the game's left button held on
-- the carried item (inventory.lua's LB).
local function assign(name)
  local slot, bag = carried(name)
  if not slot then
    message, messageAt = "You carry no " .. name .. ".", ui.GetTime()
  elseif not AS.start(name, function() return API.inventory.ClickSlot(slot, bag, "leftheld") end, NAME) then
    message, messageAt = "This item makes no hot button.", ui.GetTime()
  end
end

-- The main menu's tile.
GPSTATE.openPotionBelt = function()
  GPSTATE.potionBeltOpen = true
  focusFirst = true
  return true
end

ui.window(NAME, function()
  if not API.session.InGame() then
    GPSTATE.potionBeltOpen = false
    return
  end
  if not GPSTATE.potionBeltOpen then return end
  T.frame()
  local ctx = X.frame(nav, NO_OPTS)
  if W.begin(NAME, { w = 1300, h = 860, title = NAME, subtitle = "Put potions on the belt and use them",
        hints = ctx.held and HINTS_HELD or HINTS_EMPTY }) then
    local x0, y0, x1, y1 = W.area()
    local wx, wy = ui.GetWindowPos()
    -- the belt
    ui.SetCursorPos(x0 - wx, y0 - wy)
    T.heading("The belt", x1 - x0)
    local by = select(2, ui.GetCursorScreenPos())
    local sz, gap = T.px(110), T.px(16)
    local focusedName
    for i = 0, 4 do
      local id = SLOT_IDS[i]
      local bx = x0 + i * (sz + gap)
      ui.SetCursorPos(bx - wx, by - wy)
      if focusFirst and i == 0 then
        ui.SetKeyboardFocusHere()
        pad.showCursor()
        focusFirst = false
      end
      local clicked, focused = T.button(BUTTON_IDS[i], "", sz, sz, NO_OPTS, pad)
      local name = API.windows.ChildTooltip(PB, id) or ""
      if name ~= "" then
        local tex, u0, v0, u1, v1 = API.windows.ChildArt(PB, id, "decal")
        if type(tex) == "userdata" then
          local m = math.floor(sz * 0.12)
          T.icon(tex, u0, v0, u1, v1, bx + m, by + m, bx + sz - m, by + sz - m)
        end
        -- the slot's recast (the belt button's cool-down): the part still to go, from below
        local top = API.spells.ButtonCoolDown(PB, id, by, by + sz)
        if top then ui.DrawRectFilled(bx, top, bx + sz, by + sz, 0, 0, 0, 0.55, T.px(12)) end
        local count = API.windows.Text(PB, LABEL_IDS[i]) or ""
        if count ~= "" then
          T.font(20)
          T.textIn(bx, by + sz - T.px(30), bx + sz - T.px(8), by + sz, count, count == "0" and C.bad or C.text, 1)
          T.unfont()
        end
      end
      T.font(16)
      T.draw(bx + T.px(8), by + T.px(5), NUMBERS[i], C.faint)
      T.unfont()
      if focused then
        focusedName = name
        if W.pressed("y") and name ~= "" then API.windows.ClickChild(PB, id, "rightheld") end
        if W.pressed("lb") and name ~= "" and not ctx.held then assign(name) end
      end
      if clicked then
        if ctx.held then
          API.windows.ClickChild(PB, id, "left") -- the held item onto the slot (the game puts it away)
        elseif name ~= "" then
          API.windows.ClickChild(PB, id, "right") -- uses it
        end
      end
    end
    -- the focused slot's item, or what A does
    local ty = by + sz + T.px(12)
    T.font(22)
    local line
    if message and ui.GetTime() - messageAt < 3 then
      line = message
    elseif focusedName then
      if ctx.held then
        line = "A puts " .. (ctx.held.name or "the held item") .. " on this slot"
      elseif focusedName ~= "" then
        line = focusedName
      else
        line = "An empty slot: pick up a potion below, then A on the slot."
      end
    else
      line = ctx.held and "Holding " .. (ctx.held.name or "an item") .. ": A on a belt slot puts it there."
        or "Pick up a potion from your bags, then A on a belt slot."
    end
    T.draw(x0, ty, T.fit(line, x1 - x0), focusedName and focusedName ~= "" and not ctx.held and C.text or C.dim)
    local _, lh = ui.CalcTextSize("Ag")
    T.unfont()
    -- your bags: the item to put on the belt
    local gy = ty + lh + T.px(20)
    ui.SetCursorPos(x0 - wx, gy - wy)
    T.heading("Your bags", x1 - x0)
    local per = math.max(1, math.floor((x1 - x0 + T.px(X.GAP)) / T.px(X.SIZE + X.GAP)))
    ui.SetCursorPos(x0 - wx, select(2, ui.GetCursorScreenPos()) - wy)
    X.bags(ctx, bags, x0, x1 - x0, per)
  end
  if W.finish() then GPSTATE.potionBeltOpen = false end
end)
