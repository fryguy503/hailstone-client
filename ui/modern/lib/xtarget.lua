-- Extended targets (extendedtarget.lua) as a library, so a plugin's or script's window can be the pack's with its own
-- part on each row (a window named "Extended Target" covers the pack's: dofile("lib/xtarget.lua") finds this one).
-- xtarget.window(opts) draws the whole window; opts (all optional):
--   width = the window's (unscaled; 210)
--   row = {
--     width = n: unscaled pixels kept at the right of each filled row for the plugin's part (the name, the numbers
--       and the bars stop short of it, and so does the row's click);
--     draw = function(r, x0, y0, x1, y1, s): draws that part (its own hit boxes take its clicks);
--     style = function(r): nil, or { alpha = n (the row drawn faded), ring = {r, g, b, a} (its outline),
--       strike = true (a line through the name), tag = { text, {r, g, b, a} } (a small label after the name) },
--   }
-- r, a filled or empty slot (draw and style are called for filled ones only): n (0-based slot; hailstone.xtarget(n + 1) in a script), id (the
-- game's gauge child), name, filled, hp (0..1), con ({r, g, b, a} or nil), role (nil for an auto hater), aggro,
-- mana, endurance.
-- The window: replaces the game's ExtendedTargetWnd with a compact list at the right, shown while the game
-- shows the window: a solid panel with a title strip (drag it to move the frame) with the
-- filled and the available slots (the server's count: 5 + the Extended Target AA's, less the slots the server
-- module hides), one row per slot, an empty one too (faint, "(empty)" or the name the slot keeps), a filled one's name
-- in its con colour over its health, and the slot's role when it is not an auto hater (the game's role button tool
-- tip). A click targets it; a right click opens the game's menu for that slot (its type, Current Target, auto-add
-- haters, mana / endurance bars, target sets, and Hailstone's Auto expand), so an empty slot can be given a type. The
-- frame is as tall as its first six rows until the player drags its right or bottom edge; the rows past its height
-- scroll inside it. With Auto expand on (hud.expand.ExtendedTargetWnd: that menu's row, or the frame's own menu) it
-- grows past that height to show every row down to the last filled one, and shrinks back as they empty, never taller
-- than the screen.
local API = hs.UI
local hud = dofile("lib/hud.lua")
local T = hud.T
local C = T.color
local WINDOW = "ExtendedTargetWnd"
local MANAGED = "Extended Targets"
local MAX_SLOTS = 20
local EXPAND = "hud.expand." .. WINDOW
local DEFAULT_ROWS = 6 -- the rows a frame without a size of its own is tall enough for

local M = {}

-- The children's names and the rows' ids, made once (slot n is entry n + 1).
local IDS = {}
for n = 0, MAX_SLOTS - 1 do
  IDS[n + 1] = { gauge = "ETW_Gauge" .. n, hpLabel = "ETW_HPLabel" .. n, mana = "ETW_ManaGauge" .. n,
    stamina = "ETW_STAGauge" .. n, aggro = "ETW_AggroPct" .. n, role = "ETW_Role" .. n, hit = "##ETW_Gauge" .. n,
    hp = "xt.hp" .. n, manaBar = "xt.mana" .. n, endBar = "xt.end" .. n,
    managedAggro = "ETW_UnitFrameAggroPct" .. n, prefix = "xt.managed." .. n }
end

-- This frame's window, worked out in size() (hud.Window asks for it only while the window is drawn): the rows (the
-- first nRows of rows; each slot's row table is kept from frame to frame), the slots the game shows, how many hold
-- a spawn, the target's name, and the window's height for its first DEFAULT_ROWS rows and down to its last filled row.
local UF, cfg
local rows, nRows, slots, filledCount, target, base, full = {}, 0, 0, 0, "", 0, 0
local rowOf, conOf = {}, {} -- slot -> its row table, its con colour table
local NO_OPTS = {}
-- The draw's options and their row part, in fields: a fresh table stored in a file-level local is made old at once
-- (Lua's generational collector) and only a major collection frees it, with all it holds.
local drawn = { opts = NO_OPTS, extra = nil }
local ROW, HEAD, PAD = 30, 24, 6
-- Under the rows: room for hud.Window's corner grip (14 pixels a side, at least 12 on screen), with 2 to spare, so the
-- scrolling area (a child window, which takes the mouse wherever it lies) leaves the bottom edge and the grip free.
local FOOT = 16

local function rowH(r) return cfg and r.height or ROW + ((r.mana or r.endurance) and 5 or 0) end

local function addonWidth(r, w)
  local extra = drawn.extra
  if not extra or not extra.draw or not r.filled then return 0 end
  return math.max(0, math.min(w - 32, extra.width or 0))
end

local function updateManagedEntries(r)
  local aggro = tonumber((r.aggro or ""):match("^(%d+)%%$"))
  local entries = r.entries
  if not entries then
    entries = { { id = "health" }, { id = "mana" }, { id = "endurance" }, { id = "aggro" } }
    r.entries, r.captions = entries, {}
  end
  entries[1].fraction = r.filled and r.raw ~= -2 and r.hp or nil
  entries[2].fraction, entries[3].fraction = r.mana, r.endurance
  entries[4].fraction, entries[4].value = aggro and math.min(100, aggro) / 100, r.aggro
  local shape = 0
  for i, entry in ipairs(entries) do
    local bar, caption = UF.BarCaption(cfg, entry)
    entry.caption = caption
    -- Fractions and captions can change without changing placement. Track which bars and captions exist.
    if bar then shape = shape | (1 << i) end
    if caption then shape = shape | (1 << (i + #entries)) end
  end
  r.shape = shape
end

local function geometry(r, w, view)
  local entries = r.entries
  local innerWidth = math.max(1, w - addonWidth(r, w) - 10)
  local bars = r[view]
  if not bars or bars.config ~= cfg or bars.shape ~= r.shape or bars.width ~= innerWidth then
    bars = UF.Layout(cfg, entries, innerWidth, bars)
    bars.config, bars.shape = cfg, r.shape
    r[view] = bars
  else
    for _, bar in ipairs(bars.rows) do bar.caption = bar.entry.caption end
  end
  return bars
end

local function managedRow(r, w)
  local bars = geometry(r, w, "nominalBars")
  r.bars = bars
  local health = bars.rects.health
  local entries = r.entries
  local status = r.raw == -3 and "Corpse" or nil
  local readouts, n, changed = r.captions, 0, false
  if cfg.showRoles and r.role then
    n, changed = 1, readouts[1] ~= r.role
    readouts[1] = r.role
  end
  local headStatus = UF.HeaderStatus(cfg, status, health)
  if headStatus then
    n = n + 1
    changed = changed or readouts[n] ~= headStatus
    readouts[n] = headStatus
  end
  for _, entry in ipairs(entries) do
    local readout = UF.HeaderText(cfg, entry)
    if readout then
      n = n + 1
      changed = changed or readouts[n] ~= readout
      readouts[n] = readout
    end
  end
  changed = changed or #readouts ~= n
  for i = #readouts, n + 1, -1 do readouts[i] = nil end
  if changed then r.readouts = table.concat(readouts, "  ·  ") end
  r.readouts, r.status = r.readouts or "", status
  local look = r.look
  local addonName = cfg.showName and cfg.nameSlot ~= "Hidden" and look and (look.strike or look.tag)
  r.nameRow = UF.NameText(cfg, true, health) or addonName
  r.rowHead = (r.nameRow or r.readouts ~= "") and (cfg.textSize == "Large" and 20 or 16) or 0
  r.height = math.max(cfg.rowHeight, r.rowHead + bars.height + 8)
end

local function gather()
  nRows, slots = 0, 0
  local labels = API.settings.Option("con_labels") == 1
  for n = 0, MAX_SLOTS - 1 do
    local ids = IDS[n + 1]
    local id = ids.gauge
    -- a row the game does not show: past the server's count, or a slot a server's plugin leaves out (NMS: your own
    -- pets, which the server puts in the last slots; Options "Hide My Pets in Extended Target")
    local shown = API.windows.ChildShown(WINDOW, id) ~= false
    if shown then slots = slots + 1 end
    local frac, name, raw = API.character.Gauge(42 + n)
    local filled = shown and API.windows.ChildShown(WINDOW, ids.hpLabel) == true
    if shown then -- every slot the game shows, an empty one too: its row is where its right click picks it
      local r, g, b = API.windows.ChildColor(WINDOW, id)
      local row = rowOf[n]
      if not row then
        row = {}
        rowOf[n] = row
      end
      local con = nil
      if r then
        con = conOf[n]
        if not con then
          con = {}
          conOf[n] = con
        end
        con[1], con[2], con[3], con[4] = r, g, b, 1
      end
      -- an empty slot: the name the slot keeps (a named player not in the zone), else "(empty)"
      if not filled then name = (name and name ~= "") and name or "(empty)" end
      row.n, row.id, row.hp, row.name, row.filled, row.raw, row.con = n, id, frac, name, filled, raw, con
      local label = labels and filled and API.windows.ChildTooltip(WINDOW, id) or ""
      if row.label ~= label or row.unitName ~= row.name then
        row.label, row.unitName = label, row.name
        row.caption = label ~= "" and ("(" .. label .. ") " .. (row.name or "")) or (row.name or "")
      end
      row.mana, row.endurance, row.aggro, row.role = nil, nil, nil, nil
      if API.windows.ChildShown(WINDOW, ids.mana) == true then row.mana = API.character.Gauge(62 + n) end
      if API.windows.ChildShown(WINDOW, ids.stamina) == true then row.endurance = API.character.Gauge(82 + n) end
      if API.windows.ChildShown(WINDOW, ids.aggro) == true then
        row.aggro = API.windows.Text(WINDOW, cfg and ids.managedAggro or ids.aggro)
      end
      local role = API.windows.ChildShown(WINDOW, ids.role) ~= false and API.windows.ChildTooltip(WINDOW, ids.role) or ""
      if role ~= "" and role ~= "Auto Hater" then row.role = role end
      if not cfg or cfg.keepEmpty or row.filled then
        if cfg then
          local extra = drawn.extra
          row.look = extra and extra.style and row.filled and extra.style(row) or nil
          updateManagedEntries(row)
          managedRow(row, cfg.width - 2 * cfg.padding)
        end
        nRows = nRows + 1
        rows[nRows] = row
      end
    end
  end
  target = API.character.Label(28) or ""
  base = cfg and ((cfg.showHeader and HEAD + 4 or cfg.padding) + cfg.padding + 2) or HEAD + 4 + FOOT
  full = base
  filledCount = 0
  local h = base
  for i = 1, nRows do
    local r = rows[i]
    h = h + rowH(r) + (cfg and cfg.gap or 3)
    if i <= (cfg and cfg.visibleRows or DEFAULT_ROWS) then base = h end
    if r.filled then
      filledCount = filledCount + 1
      full = h
    end
  end
  if nRows == 0 then base = base + 24 end
end

local HUD_OPTS
local function size(s)
  gather()
  if HUD_OPTS.fadeValues then
    UF.Watch(HUD_OPTS, nRows)
    for i = 1, nRows do
      local row = rows[i]
      UF.Watch(HUD_OPTS, row.n, row.filled, row.name, row.role, row.raw, row.mana, row.endurance, row.aggro)
    end
  end
  if cfg then
    if cfg.autoExpand then base = math.max(base, full) end
    return cfg.width, math.min(base, ui.GetIO().height / s)
  end
  return drawn.opts.width or 210, base
end

-- Auto expand: tall enough for the rows down to the last filled one, within the screen (its corner grip stays on it).
local function grow(dw, dh, s)
  if ui.GetSetting(EXPAND) ~= "1" then return dw, dh end
  return dw, math.max(dh, math.min(full, ui.GetIO().height / s))
end

local function menu()
  local on = cfg and cfg.autoExpand or (not cfg and ui.GetSetting(EXPAND) == "1")
  if ui.MenuItem("Auto expand", on) then
    if cfg then UF.Edit(MANAGED, "autoExpand", not on)
    else ui.SetSetting(EXPAND, on and "0" or "1") end
  end
  if ui.IsItemHovered() then
    ui.SetTooltip("Grow the frame to show every slot down to the last one with a target, and shrink it back as they clear")
  end
  if ui.MenuItem("Unit Frame Manager") then UF.Open(MANAGED) end
end

local ring = {}    -- (a row's outline colour, filled for each row)
local barOpts = {} -- (T.Bar's options, filled for each bar: T.Bar keeps nothing of them)
local managedUnit = {}

local function drawManagedRow(r, look, x, y, w, s, alpha)
  local ids = IDS[r.n + 1]
  local font = cfg.textSize == "Large" and T.font.normal or cfg.textSize == "Small" and T.font.tiny or T.font.small
  local unit = managedUnit
  unit.name, unit.status, unit.conColor, unit.alpha = not r.nameRow and r.caption or nil, r.status, r.con, alpha
  local nameColor = (r.filled and (UF.NameColor(cfg, unit) or cfg.textColor)) or C.faint
  local inset = 5 * s
  if r.rowHead > 0 then
    local _, th = T.TextSize("Ag", font)
    local ty = y + (r.rowHead * s - th) / 2 + 3 * s
    local statusRoom = math.max(1, (w - 2 * inset) * (r.nameRow and 0.45 or 1))
    local right = T.Fit(r.readouts, statusRoom, font)
    local rightW = T.TextSize(right, font)
    local statusX, statusAlign = UF.TextAnchor(cfg.statusAnchor, x + w - inset - statusRoom, statusRoom)
    T.Text(statusX, ty, right, cfg.textColor, font, statusAlign, alpha)
    if r.nameRow then
      local tag = look and look.tag
      local occupied = rightW > 0 and statusRoom + 4 * s or 0
      local room = math.max(1, w - 2 * inset - occupied)
      local tagW = tag and math.min(T.TextSize(tag[1], T.font.tiny) + 8 * s, room * 0.44) or 0
      local name = T.Fit(r.caption, math.max(1, room - tagW - (tag and 3 * s or 0)), font)
      local nameX, nameAlign = UF.TextAnchor(cfg.nameAnchor, x + inset, math.max(1, room - tagW - (tag and 3 * s or 0)))
      local nameW = T.Text(nameX, ty, name, nameColor, font, nameAlign, alpha)
      local nameLeft = nameAlign == "right" and nameX - nameW or (nameAlign == "center" and nameX - nameW / 2 or nameX)
      if look and look.strike then
        local mid = ty + th / 2
        ui.DrawLine(nameLeft, mid, nameLeft + nameW, mid, nameColor[1], nameColor[2], nameColor[3], alpha, s)
      end
      if tag and tagW >= 8 * s then
        local tx = nameLeft + nameW + 3 * s
        local tc = tag[2] or C.accent
        ui.DrawRectFilled(tx, ty + s, tx + tagW, ty + th, tc[1], tc[2], tc[3], 0.18 * alpha, th / 2)
        T.Text(tx + 4 * s, ty + s, T.Fit(tag[1], tagW - 8 * s, T.font.tiny), tc, T.font.tiny, nil, alpha)
      end
    end
  end
  if r.filled and r.lastName ~= r.name then UF.Reset(ids.prefix) end
  r.lastName = r.filled and r.name or nil
  UF.Draw(cfg, r.bars, x + inset, y + (r.rowHead + 4) * s, s, ids.prefix, unit)
end

local function drawStockRow(r, ids, look, x, cy, wr, s, th, a)
  local pad = 7 * s
  local pct = r.filled and (math.floor((r.hp or 0) * 100 + 0.5) .. "%") or ""
  local tag = look and look.tag
  local tagW = tag and (T.TextSize(tag[1], T.font.tiny) + 14 * s) or 0
  local name = T.Fit(r.caption, wr - (r.role and 120 or 50) * s - tagW, T.font.small)
  local nameColor = r.filled and (r.con or C.text) or C.faint
  T.Text(x + pad, cy + 3 * s, name, nameColor, T.font.small, nil, a)
  local nw = T.TextSize(name, T.font.small)
  if look and look.strike then
    ui.DrawLine(x + pad, cy + 3 * s + th / 2, x + pad + nw, cy + 3 * s + th / 2, nameColor[1], nameColor[2],
      nameColor[3], 0.9 * a, 1.2 * s)
  end
  if tag then
    local _, tt = T.TextSize("Ag", T.font.tiny)
    local tc = tag[2] or C.accent
    local tx = x + pad + nw + 5 * s
    local ty = cy + 3 * s + (th - tt) / 2 - 1 * s
    ui.DrawRectFilled(tx, ty, tx + tagW - 5 * s, ty + tt + 2 * s, tc[1], tc[2], tc[3], 0.18, (tt + 2 * s) / 2)
    T.Text(tx + 4.5 * s, ty + 1 * s, tag[1], tc, T.font.tiny)
  end
  local right = r.aggro and r.aggro ~= "" and (r.aggro .. "  " .. pct) or pct
  if r.role then right = r.role .. "  " .. right end
  T.Text(x + wr - pad, cy + 3 * s, right, C.muted, T.font.small, "right", a)
  local by = cy + 3 * s + th + 3 * s
  barOpts.alpha = a
  T.Bar(ids.hp, x + pad, by, x + wr - pad, by + 6 * s, s, r.filled and r.hp or nil, C.hp, barOpts)
  if r.mana or r.endurance then
    local half = (wr - 2 * pad - 4 * s) / 2
    by = by + 8 * s
    if r.mana then T.Bar(ids.manaBar, x + pad, by, x + pad + half, by + 3 * s, s, r.mana, C.mana, barOpts) end
    if r.endurance then
      T.Bar(ids.endBar, x + wr - pad - half, by, x + wr - pad, by + 3 * s, s, r.endurance, C.endurance, barOpts)
    end
  end
end

local function body(x0, y, w0, h, s)
  -- the title strip: empty, so a drag there moves the frame
  if cfg then UF.Panel(cfg, x0, y, w0, h, s) end
  local top
  if not cfg or cfg.showHeader then
    local _, hh = T.TextSize("Ag", T.font.small)
    T.Text(x0 + 10 * s, y + (HEAD * s - hh) / 2, "Extended Target", C.muted, T.font.small)
    if slots > 0 then T.Text(x0 + w0 - 10 * s, y + (HEAD * s - hh) / 2, filledCount .. " / " .. slots, C.faint, T.font.small, "right") end
    ui.DrawLine(x0 + 8 * s, y + HEAD * s, x0 + w0 - 8 * s, y + HEAD * s, C.ink[1], C.ink[2], C.ink[3], 0.07, 1)
    top = y + (HEAD + 4) * s
  else
    top = y + cfg.padding * s
  end
  if nRows == 0 then
    T.Text(x0 + w0 / 2, top + 4 * s, "No extended targets", C.faint, T.font.small, "center")
    return
  end
  -- The rows scroll under the title strip when the player sizes the frame shorter than they are (the wheel, or the
  -- scroll bar). The area stays off the frame's right and bottom edges and its corner grip (hud.Window's resize
  -- handles: 6 pixels at least 5, the grip 14 at least 12), which a child window over them would hide from the
  -- mouse. Sized by size() it is a little taller than the rows, so no scroll bar shows for rounding.
  local side = cfg and cfg.padding * s or math.max(PAD * s, 7)
  local listH = y + h - top - (cfg and cfg.padding * s or math.max(14 * s, 12))
  if listH < 1 then return end
  ui.SetCursorScreenPos(x0 + side, top)
  local passThrough = cfg and cfg.clickThrough and not hud.Unlocked()
  ui.BeginChild("##xtrows", w0 - 2 * side, listH, false, passThrough and ui.WindowFlags.NoInputs or 0)
  local x, cy = ui.GetCursorScreenPos() -- (the area's top left, scrolled)
  local w = ui.GetContentRegionAvail() -- (less the scroll bar while it shows)
  local _, th = T.TextSize("Ag", T.font.small)
  local extra = drawn.extra
  local actualWidth = cfg and math.abs(w / s - (cfg.width - 2 * cfg.padding)) > 0.75 and w / s
  for i = 1, nRows do
    local r = rows[i]
    local ids = IDS[r.n + 1]
    if actualWidth then
      r.bars = geometry(r, actualWidth, "actualBars")
      -- The narrower child can wrap bar geometry without changing which header fields exist.
      r.height = math.max(cfg.rowHeight, r.rowHead + r.bars.height + 8)
    end
    local rh = rowH(r) * s
    local look = cfg and r.look or (not cfg and extra and extra.style and r.filled and extra.style(r)) or nil
    local a = look and look.alpha or 1
    local keep = cfg and addonWidth(r, w / s) * s or (extra and extra.draw and r.filled and (extra.width or 0) or 0) * s
    local clicked = T.Hit(ids.hit, x, cy, x + w - keep, cy + rh) and not passThrough
    if hud.DragItem() then clicked = false end -- a drag moves the frame
    local hovered = not passThrough and ui.IsItemHovered()
    local isTarget = r.filled and r.name == target and target ~= ""
    ui.DrawRectFilled(x, cy, x + w, cy + rh, C.ink[1], C.ink[2], C.ink[3], (hovered and 0.07 or 0.035) * (r.filled and 1 or 0.6), 6 * s)
    local rc = look and look.ring or (cfg and r.filled and UF.LowAlert(cfg, r.hp))
    if not rc and isTarget and (not cfg or cfg.selection) then
      ring[1], ring[2], ring[3], ring[4] = C.ink[1], C.ink[2], C.ink[3], 0.7
      rc = cfg and cfg.selectionColor or ring
    elseif not rc and hovered then
      ring[1], ring[2], ring[3], ring[4] = C.accent[1], C.accent[2], C.accent[3], 0.6
      rc = ring
    end
    if rc then ui.DrawRect(x, cy, x + w, cy + rh, rc[1], rc[2], rc[3], rc[4], 6 * s, 1.5 * s) end
    local wr = w - keep
    if cfg then
      drawManagedRow(r, look, x, cy, wr, s, a)
      if cfg.tooltip and hovered and r.filled and r.name and r.name ~= "" then ui.SetTooltip(r.name) end
    else
      drawStockRow(r, ids, look, x, cy, wr, s, th, a)
    end
    if keep > 0 then extra.draw(r, x + wr, cy, x + w, cy + rh, s) end
    if clicked and r.filled then API.windows.ClickChild(WINDOW, r.id, "left") end
    if hovered and ui.IsMouseClicked(ui.Mouse.Right) and not ui.GetIO().alt then
      API.windows.ClickChild(WINDOW, ids.role, "rightup") -- this slot's menu
      T.TakeRightClick()
    end
    cy = cy + rh + (cfg and cfg.gap or 3) * s
  end
  ui.EndChild()
end

-- Six rows tall until the player drags an edge; then that size is kept. The rows past it scroll, unless Auto expand
-- grows the frame to them.
local STOCK_SIZE = { 160, 70 }
HUD_OPTS = { managed = MANAGED, size = size, grow = grow, menu = menu, panelOpts = { opaque = true } }

function M.window(o)
  drawn.opts = o or NO_OPTS
  drawn.extra = drawn.opts.row
  if not API.session.InGame() then return end
  UF = UF or dofile("lib/unit_frames.lua")
  cfg = UF.HudConfig(HUD_OPTS)
  if cfg and not UF.Allowed(cfg) and not hud.Unlocked() then API.windows.Shown(WINDOW); return end
  HUD_OPTS.resizable = not cfg and STOCK_SIZE or nil
  HUD_OPTS.panel = not cfg
  HUD_OPTS.inputs = not cfg or not cfg.clickThrough
  hud.Window(WINDOW, "Extended Target", HUD_OPTS, body)
end

return M
