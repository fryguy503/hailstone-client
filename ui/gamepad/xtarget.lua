-- Extended Target (gamepad pack), from the main menu: the extended target slots as a list the pad can use, since the
-- HUD's panel (hud.lua) takes no focus. Every slot the game shows (the server's count, 5 + the Extended Target AA's,
-- less the slots a server's plugin hides), an empty one too ("(empty)", or the name the slot keeps), each with its
-- name in its con colour, its role when it is not an auto hater, its aggro and health, and its mana and endurance
-- bars when the game shows them (as Modern's lib/xtarget.lua reads them from the stock ExtendedTargetWnd).
-- A (or a click) targets the slot's spawn; X (or a right click) opens the game's menu for that slot (its type,
-- Current Target, auto-add haters, the mana / endurance bars, target sets), drawn by menus.lua with the pad, so an
-- empty slot can be given a type; Y shows or hides the HUD's panel (the stock window's shown state).
local API = hs.UI
local T = dofile("lib/theme.lua")
local pad = dofile("lib/pad.lua")
local W = dofile("lib/window.lua")
local C = T.C

local XW = "ExtendedTargetWnd"
local MAX_SLOTS = 20

-- Each slot's children (slot n is entry n + 1), made once.
local IDS = {}
for n = 0, MAX_SLOTS - 1 do
  IDS[n + 1] = { gauge = "ETW_Gauge" .. n, hpLabel = "ETW_HPLabel" .. n, mana = "ETW_ManaGauge" .. n,
    stamina = "ETW_STAGauge" .. n, aggro = "ETW_AggroPct" .. n, role = "ETW_Role" .. n }
end

local rows, nRows, filled = {}, 0, 0 -- the slots the game shows this frame (records kept from frame to frame)
local listState = { offset = 0 }
local wasOpen = false

-- The slots, read from the stock window's children.
local function gather()
  nRows, filled = 0, 0
  local labels = API.settings.Option("con_labels") == 1
  for n = 0, MAX_SLOTS - 1 do
    local ids = IDS[n + 1]
    if API.windows.ChildShown(XW, ids.gauge) ~= false then
      nRows = nRows + 1
      local row = rows[nRows]
      if not row then
        row = { con = { 1, 1, 1, 1 } }
        rows[nRows] = row
      end
      local frac, name = API.character.Gauge(42 + n)
      local isFilled = API.windows.ChildShown(XW, ids.hpLabel) == true
      if isFilled then filled = filled + 1 end
      row.n, row.filled, row.hp = n, isFilled, frac
      row.name = isFilled and (name or "") or ((name and name ~= "") and name or "(empty)")
      local label = labels and isFilled and API.windows.ChildTooltip(XW, ids.gauge) or ""
      if row.label ~= label or row.unitName ~= row.name then
        row.label, row.unitName = label, row.name
        row.caption = label ~= "" and ("(" .. label .. ") " .. (row.name or "")) or (row.name or "")
      end
      local r, g, b = API.windows.ChildColor(XW, ids.gauge)
      if r then row.con[1], row.con[2], row.con[3], row.hasCon = r, g, b, true else row.hasCon = false end
      row.mana = API.windows.ChildShown(XW, ids.mana) == true and API.character.Gauge(62 + n) or nil
      row.endurance = API.windows.ChildShown(XW, ids.stamina) == true and API.character.Gauge(82 + n) or nil
      row.aggro = API.windows.ChildShown(XW, ids.aggro) == true and (API.windows.Text(XW, ids.aggro) or "") or ""
      local role = API.windows.ChildShown(XW, ids.role) ~= false and API.windows.ChildTooltip(XW, ids.role) or ""
      row.role = role ~= "" and role ~= "Auto Hater" and role or nil
    end
  end
end

-- The game's menu for the slot (Modern's right click on a row: the role button's).
local function slotMenu(row) API.windows.ClickChild(XW, IDS[row.n + 1].role, "rightup") end

local HINTS = { { "a", "Target" }, { "x", "Slot menu" }, { "y", "HUD panel" }, { "b", "Close" } }

-- (its own name: a plugin's or script's window named "Extended Target" stands in for the HUD frame in Modern)
ui.window("Extended Target Slots", function()
  if not API.session.InGame() then
    GPSTATE.xtOpen = false
    return
  end
  if not GPSTATE.xtOpen then
    wasOpen = false
    return
  end
  if not wasOpen then listState.focusNext = 1 end -- the pad's focus starts on the first slot
  wasOpen = true
  gather()
  local onHud = API.windows.Shown(XW) == true
  if W.begin("Extended Target Slots", { w = 1100, h = 900, title = "Extended Target",
        subtitle = nRows > 0 and (filled .. " of " .. nRows .. " slots hold a target" .. (onHud and "" or ", hidden on the HUD"))
          or "No extended target slots",
        hints = HINTS }) then
    local x0, y0, _, y1, cw = W.area()
    if W.pressed("y") then API.windows.Show(XW, not onHud) end
    if nRows == 0 then
      T.draw(x0, y0 + T.px(10), "The server gives this character no extended target slots.", C.dim)
      ui.Dummy(1, 1)
    else
      local _, target = API.character.Gauge(6)
      listState.selected = nil
      for i = 1, nRows do
        local r = rows[i]
        if r.filled and target and target ~= "" and r.name == target then listState.selected = i end
      end
      local visible = math.max(1, math.floor((y1 - y0 + T.px(10)) / T.px(86)))
      W.list("xtarget", listState, nRows, visible, 76, cw, function(i, rx0, ry0, rx1, ry1, focused)
        local r = rows[i]
        if (focused and W.pressed("x")) or (ui.IsItemClicked(ui.Mouse.Right) and not ui.GetIO().alt) then slotMenu(r) end
        local p = T.px(16)
        -- the slot's number, as the TARGET_XTARGET_n keys count them
        T.font(18)
        T.textIn(rx0 + p, ry0, rx0 + p + T.px(30), ry0 + T.px(40), tostring(r.n + 1), C.dim, 0)
        T.unfont()
        local nx = rx0 + p + T.px(40)
        local hp = r.filled and r.hp and (math.floor(r.hp * 100 + 0.5) .. "%") or ""
        local right = r.aggro ~= "" and (r.aggro .. "  " .. hp) or hp
        if r.role then right = r.role .. "  " .. right end
        T.font(22)
        local rw = ui.CalcTextSize(right)
        T.textIn(nx, ry0 + T.px(4), rx1 - p - rw - T.px(12), ry0 + T.px(40), T.fit(r.caption, rx1 - p - rw - T.px(12) - nx),
          r.filled and (r.hasCon and r.con or C.text) or C.faint, 0)
        T.textIn(nx, ry0 + T.px(4), rx1 - p, ry0 + T.px(40), right, C.dim, 1)
        T.unfont()
        if r.filled then
          local by = ry0 + T.px(44)
          T.bar(nx, by, rx1 - p, by + T.px(10), r.hp or 0, C.hp)
          if r.mana or r.endurance then
            local half = (rx1 - p - nx - T.px(8)) / 2
            by = by + T.px(14)
            if r.mana then T.bar(nx, by, nx + half, by + T.px(6), r.mana, C.mana) end
            if r.endurance then T.bar(rx1 - p - half, by, rx1 - p, by + T.px(6), r.endurance, C.endurance) end
          end
        end
      end, function(i)
        local r = rows[i]
        if r.filled then API.windows.ClickChild(XW, IDS[r.n + 1].gauge, "left") end -- targets it, as a click on its row
      end)
    end
  end
  if W.finish() then GPSTATE.xtOpen = false end
end)
