-- Spell bar: replaces the game's CastSpellWnd. The memorized spells as icon tiles with their category colour,
-- the refresh shading over a gem that is not ready, and the spell book button at the end. A row or column by
-- default, with optional names and wrapping from the frame's menu.
-- The gems act as the game's: click casts (or memorizes the spell on the cursor), a quick right click forgets the
-- spell, holding the right button shows its display; releasing over it keeps it open. Dragging makes a hot button.
local API = hs.UI
local hud = dofile("lib/hud.lua")
local T = hud.T
local C = T.color
local WINDOW = "CastSpellWnd"
local GEMS = 12
local VERTICAL = "hud.vertical." .. WINDOW
local NAMES = "hud.gemNames." .. WINDOW
local HIDE_BACKGROUND = "hud.gemHideBackground." .. WINDOW
local RESIZE = "hud.gemResize." .. WINDOW
local WRAP = "hud.gemWrap." .. WINDOW
local ICON_SIZE = "hud.icon." .. WINDOW
-- Hailstone: the text size of the gems' hover and Alt labels (altLabels), design pixels (10 to 30); 20 by default.
local TIP_SIZE = "hud.gemTipSize." .. WINDOW
local TIP_SIZES = { 10, 12, 13, 14, 16, 18, 20, 22, 24, 26, 28, 30 }
local DEFAULT_TIP = 20
local DEFAULT_SIZE, GAP, PAD, NAME_SPACE = 40, 5, 8, 120

-- Find this spell's visible display, not an old ImGui rectangle left behind by a closed window.
local function overSpellDisplay(spell)
  local title = API.spells.Details(spell)
  if not title then return false end
  for n = 1, 6 do
    local window = n == 1 and "SpellDisplayWindow" or ("SpellDisplayWindow#" .. n)
    if API.windows.Shown(window) and API.windows.Title(window) == title then
      local x, y, w, h = ui.FindWindowRect("###modern." .. window)
      local mx, my = ui.GetMousePos()
      if x and mx >= x and mx < x + w and my >= y and my < y + h then return true end
    end
  end
  return false
end

-- Each gem's: its child, number, the record hs.GemInfo fills (its looks this frame), its tint ring and right button.
local all = {}
for i = 0, GEMS - 1 do
  local id = "CSPW_Spell" .. i
  local heldSpell
  all[i + 1] = {
    id = id, hit = "##" .. id, n = i + 1, numberText = tostring(i + 1),
    info = {}, ring = { 1, 1, 1, 0.9 }, icon = { radius = 6 },
    -- (a quick right click forgets the spell only when let go on the gem: slid off, or the gem gone mid-press
    -- (T.RightPressFrame's outside), it does nothing, as a hot button's)
    onClick = function(phase, outside)
      if phase == "rightup" and outside then return end
      if phase == "rightheld" then
        local state = API.spells.BookState()
        heldSpell = state and state.gems and state.gems[i + 1]
      end
      -- Hailstone: releasing over the display keeps it; elsewhere it closes as in the original.
      if phase == "rightupheld" then
        local spell = heldSpell
        heldSpell = nil
        local keep = spell and spell ~= -1 and overSpellDisplay(spell)
        API.spells.GemClick(id, phase)
        if keep then API.spells.Show(spell) end
        return
      end
      API.spells.GemClick(id, phase)
    end,
  }
end
local gems, count = {}, 0 -- the gems the game shows this frame, and how many (opts.size reads them first)
local size, cellWidth, padding, tileScale, minWrap, maxWrap, perLine, columns, rows
local vert, names

local function collect()
  count = 0
  for _, g in ipairs(all) do
    if API.spells.GemInfo(WINDOW, g.id, g.info).shown ~= false then
      count = count + 1
      gems[count] = g
    end
  end
end

local opts, minimum = {}, {}

local tipFont = { T.font.small, DEFAULT_TIP } -- (T.Text's { font, px }, kept)
local barMid, barTop -- the bar's middle and top this frame (altLabels picks the labels' side from them)
local function tipSize() -- the chosen size, or nil
  local px = math.tointeger(tonumber(ui.GetSetting(TIP_SIZE)))
  return px and px >= 10 and px <= 30 and px or nil
end

local function span(tiles, cell)
  return tiles * (cell + GAP) - GAP
end

local function fit(length, cell)
  return math.floor(((length - padding) / tileScale + GAP) / (cell + GAP) + 1e-6)
end

-- A small viewport at a large HUD scale might not fit any grid. Scale the tiles just enough to keep the last gem
-- and the book reachable, without changing the character's saved icon size or reducing the grip area.
local function scaleToFit(w, h, tiles)
  local best = 0
  for cols = 1, tiles do
    local nrows = math.ceil(tiles / cols)
    best = math.max(best, math.min((w - padding) / span(cols, cellWidth), (h - padding) / span(nrows, size)))
  end
  return best > 0 and best or 0.1
end

function opts.size(s)
  collect()
  vert = ui.GetSetting(VERTICAL) == "1"
  names = ui.GetSetting(NAMES) == "1"
  opts.panel = ui.GetSetting(HIDE_BACKGROUND) ~= "1" -- the original panel stays on by default
  local resize = ui.GetSetting(RESIZE) == "1"
  size = math.max(22, math.min(64, math.tointeger(tonumber(ui.GetSetting(ICON_SIZE))) or DEFAULT_SIZE))
  cellWidth = size + (names and NAME_SPACE or 0)
  -- The right and bottom edge padding must also fit the corner grip at small window scales.
  padding = PAD + (resize and math.max(14, math.ceil(12 / s)) or PAD)
  local tiles = count + 1 -- including the spell book
  local saved = math.tointeger(tonumber(ui.GetSetting(WRAP)))
  tileScale = 1
  minWrap, maxWrap = 1, tiles
  if names or resize or saved or size ~= DEFAULT_SIZE then
    local io = ui.GetIO()
    local w, h = io.width / s, io.height / s
    local cw, ch = math.max(0, fit(w, cellWidth)), math.max(0, fit(h, size))
    if cw * ch < tiles then
      tileScale = scaleToFit(w, h, tiles)
      cw, ch = math.max(1, fit(w, cellWidth)), math.max(1, fit(h, size))
    end
    local along, across = cw, ch
    if vert then along, across = ch, cw end
    maxWrap = math.min(tiles, along)
    minWrap = math.min(maxWrap, math.ceil(tiles / across))
  end
  local automatic = names and not vert and 4 or tiles
  perLine = math.max(minWrap, math.min(maxWrap, saved or automatic))
  columns, rows = perLine, math.ceil(tiles / perLine)
  if vert then columns, rows = rows, columns end
  minimum[1], minimum[2] = cellWidth * tileScale + padding, size * tileScale + padding
  opts.resizable = resize and minimum or nil
  return span(columns, cellWidth) * tileScale + padding, span(rows, size) * tileScale + padding
end

function opts.onResize(w, h, dx, dy)
  -- Choose the axis from the drag's origin, so a wrap changing the other axis cannot switch it mid-drag.
  local horizontal = math.abs(dx) >= math.abs(dy)
  local length, cell, current = w, cellWidth, columns
  if not horizontal then length, cell, current = h, size, rows end
  local nextCount = math.max(1, fit(length + (cell + GAP) * tileScale / 2, cell))
  if nextCount == current then return end
  if horizontal == vert then nextCount = math.ceil((count + 1) / nextCount) end
  nextCount = math.max(minWrap, math.min(maxWrap, nextCount))
  if nextCount ~= perLine then ui.SetSetting(WRAP, nextCount) end
end

function opts.onResetSize()
  ui.SetSetting(WRAP, "")
  ui.SetSetting(ICON_SIZE, "")
end

function opts.menu()
  if ui.MenuItem("Vertical", vert) then ui.SetSetting(VERTICAL, not vert) end
  ui.SetNextItemWidth(180)
  local v, changed = ui.SliderInt("Icon size", size, 22, 64)
  if changed then ui.SetSetting(ICON_SIZE, v) end
  ui.Separator()
  if ui.MenuItem("Show spell names", names) then ui.SetSetting(NAMES, not names) end
  if ui.MenuItem("Show window background", opts.panel) then ui.SetSetting(HIDE_BACKGROUND, opts.panel) end
  local resize = opts.resizable ~= nil
  if ui.MenuItem("Show resize bar", resize) then ui.SetSetting(RESIZE, not resize) end
  ui.Separator()
  -- Hailstone: the size of the gems' tooltips and of the labels holding Alt shows (altLabels)
  if ui.BeginMenu("Tooltip Font Size") then
    local current = tipSize() or DEFAULT_TIP
    for _, px in ipairs(TIP_SIZES) do
      local text = px == DEFAULT_TIP and (px .. " px (default)") or (px .. " px")
      if ui.MenuItem(text, current == px) then ui.SetSetting(TIP_SIZE, px == DEFAULT_TIP and "" or px) end
    end
    ui.EndMenu()
  end
end

-- Hailstone: while Alt is held, every memorized gem shows a label with its gem number and spell name, all at once,
-- drawn above every window; hovering a gem shows its own label the same way, with the recast under it while the gem
-- is cooling down (in place of a tooltip). A single column (or two) puts them beside the gems, on the side with more
-- room; a row (or two) puts them above and below, stacked where neighbours would overlap; a bigger grid's inner rows
-- put them over their gems, cut to the gem's cell. tiles: { gem number, name, x0, y0, x1, y1, col, row, the cell's
-- right edge (past the name, when names show), a second line or nil }.
local altTiles, altAbove, altBelow = {}, {}, {} -- (kept: the labels are drawn every frame Alt is down)
local hoverTile, hoverTiles = {}, {}
local function altLabels(tiles, n, s)
  local io = ui.GetIO()
  local screenW, screenH = io.width or 0, io.height or 0
  tipFont[2] = tipSize() or DEFAULT_TIP
  local font = tipFont
  local padX, padY, gap = 5 * s, 2 * s, 4 * s
  local _, lh = T.TextSize("Ag", font)
  local boxH = lh + 2 * padY
  local function label(t, width)
    local num, name, extra = tostring(t[1]), t[2], t[10]
    local nw = T.TextSize(num, font)
    local function measure()
      local w = nw + 6 * s + T.TextSize(name, font)
      if extra then w = math.max(w, T.TextSize(extra, font)) end
      return w + 2 * padX
    end
    local total = measure()
    if width and total > width then
      name = T.Fit(name, math.max(1, width - nw - 6 * s - 2 * padX), font)
      if extra then extra = T.Fit(extra, math.max(1, width - 2 * padX), font) end
      total = measure()
    end
    return num, nw, name, total, extra, extra and boxH + lh or boxH
  end
  local function draw(bx, by, num, nw, name, total, extra, bh)
    bx = math.max(0, math.min(bx, screenW - total))
    by = math.max(0, math.min(by, screenH - bh))
    ui.DrawRectFilled(bx, by, bx + total, by + bh, C.popup[1], C.popup[2], C.popup[3], 0.95, 4 * s)
    ui.DrawRect(bx, by, bx + total, by + bh, C.ink[1], C.ink[2], C.ink[3], 0.18, 4 * s, 1)
    T.Text(bx + padX, by + padY, num, C.accent, font)
    T.Text(bx + padX + nw + 6 * s, by + padY, name, C.text, font)
    if extra then T.Text(bx + padX, by + padY + lh, extra, C.muted, font) end
  end
  ui.Foreground(true)
  if columns <= 2 then
    -- beside: one column goes to the side with more room; two put the left column's on the left
    local leftSide = columns == 2 or (screenW > 0 and barMid and barMid > screenW / 2)
    for k = 1, n do
      local t = tiles[k]
      local num, nw, name, total, extra, bh = label(t)
      local by = (t[4] + t[6]) / 2 - bh / 2
      if leftSide and t[7] == 0 then draw(t[3] - gap - total, by, num, nw, name, total, extra, bh)
      else draw(t[9] + gap, by, num, nw, name, total, extra, bh) end
    end
  else
    -- above and below: the top row's labels above (below for a single row at the screen's top), the bottom row's
    -- below, each centred on its gem and moved out a level where it would overlap the one before
    for i = 1, #altAbove do altAbove[i] = nil end
    for i = 1, #altBelow do altBelow[i] = nil end
    for k = 1, n do
      local t = tiles[k]
      local up = t[8] == 0 and (rows > 1 or (barTop or 0) >= boxH * 2 + gap)
      local down = not up and (t[8] == rows - 1 or rows == 1)
      local cx = (t[3] + t[5]) / 2
      if up or down then
        local num, nw, name, total, extra, bh = label(t)
        local bx = math.max(0, math.min(cx - total / 2, screenW - total))
        local levels = up and altAbove or altBelow
        local level = 1
        while levels[level] and levels[level] + 2 * s > bx do level = level + 1 end
        levels[level] = bx + total
        local by = up and (t[4] - gap - (level - 1) * (boxH + 2 * s) - bh)
                     or (t[6] + gap + (level - 1) * (boxH + 2 * s))
        draw(bx, by, num, nw, name, total, extra, bh)
      else
        local width = (t[9] - t[3]) + GAP * s
        local num, nw, name, total, extra, bh = label(t, width)
        draw(cx - total / 2, t[6] - bh, num, nw, name, total, extra, bh)
      end
    end
  end
  ui.Foreground(false)
end

local function tilePosition(k, x, y, stepX, stepY) -- the k-th tile's corner (0-based), its column and row
  local col, row = k % perLine, k // perLine
  if vert then col, row = row, col end
  return x + col * stepX, y + row * stepY, col, row
end

local function body(x, y, w, h, s)
  local inset = PAD * s
  local fontScale
  if tileScale ~= 1 then
    fontScale = s / (ui.GetIO().uiScale or 1)
    s = s * tileScale
    ui.SetWindowFontScale(fontScale * tileScale)
  end
  local firstX, firstY = x + inset, y + inset
  local stepX, stepY = (cellWidth + GAP) * s, (size + GAP) * s
  local alt = ui.GetIO().alt
  local labelled, hovering = 0, false
  local sz = size * s
  local labelWidth = (NAME_SPACE - 12) * s
  local fontRevision = names and ui.GetIO().fontRevision
  local lineHeight
  if names then
    local _, lh = T.TextSize("Ag", T.font.small)
    lineHeight = lh
  end
  for k = 1, count do
    local g = gems[k]
    local info = g.info
    local gx, gy, col, row = tilePosition(k - 1, firstX, firstY, stepX, stepY)
    local tex = info.tex
    if type(tex) ~= "userdata" then tex = nil end
    local ring = nil
    local ia = 1
    if tex then
      ring = g.ring
      ring[1], ring[2], ring[3] = info.tintR or 1, info.tintG or 1, info.tintB or 1
      ia = info.tintA or 1
    end
    g.icon.alpha = ia
    T.Icon(gx, gy, sz, s, tex, info.u0, info.v0, info.u1, info.v1, ring, g.icon)
    if tex then
      -- Place the refresh rectangle with the same fraction read by GemInfo and the game's pixel rounding.
      local top = info.overlay and API.spells.GemOverlay(WINDOW, g.id, gy, gy + sz, info.overlay)
      if top and top < gy + sz then
        ui.DrawRectFilled(gx, math.max(top, gy), gx + sz, gy + sz, 0, 0, 0, 0.62, 6 * s)
        ui.DrawLine(gx + 2 * s, math.max(top, gy), gx + sz - 2 * s, math.max(top, gy), C.accent[1], C.accent[2], C.accent[3], 0.9, 1.5 * s)
      end
    else
      T.Text(gx + sz / 2, gy + sz / 2 - 7 * s, g.numberText, C.faint, T.font.small, "center")
    end
    local tip = info.tooltip
    if alt and tex and tip and tip ~= "" then
      labelled = labelled + 1
      local t = altTiles[labelled] or {}
      altTiles[labelled] = t
      t[1], t[2] = g.n, tip:match("^[^\n]*")
      t[3], t[4], t[5], t[6], t[7], t[8], t[9], t[10] = gx, gy, gx + sz, gy + sz, col, row, gx + cellWidth * s, nil
    end
    if names and tip and tip ~= "" then
      if g.nameSource ~= tip or g.nameWidth ~= labelWidth or g.fontRevision ~= fontRevision then
        g.nameSource, g.nameWidth, g.fontRevision = tip, labelWidth, fontRevision
        g.label = T.Fit(tip, labelWidth, T.font.small)
      end
      T.Text(gx + sz + 6 * s, gy + (sz - lineHeight) / 2, g.label, C.text, T.font.small)
    end
    local right = gx + cellWidth * s
    local clicked = T.Hit(g.hit, gx, gy, right, gy + sz)
    local key, hovered = ui.GetItemID(), ui.IsItemHovered()
    -- a spell dragged from the spell book (spellbook.lua) memorizes into this gem
    -- (this frame's only: a book closed mid-drag, or the character gone, leaves a stale one)
    local dragged = modern_spell_drag_frame == ui.GetFrameCount() and modern_spell_drag or nil
    -- (only while this bar is the window under the mouse: the book's own gems under it take the drop instead)
    if dragged and ui.IsMouseHoveringRect(gx, gy, right, gy + sz)
        and ui.IsWindowHovered(ui.HoveredFlags.ChildWindows | ui.HoveredFlags.AllowWhenBlockedByActiveItem) then
      ui.DrawRect(gx - 2 * s, gy - 2 * s, gx + sz + 2 * s, gy + sz + 2 * s, C.accent[1], C.accent[2], C.accent[3], 1, 7 * s, 2 * s)
      if ui.IsMouseReleased(ui.Mouse.Left) and not dragged.gem then API.spells.BookMemorize(dragged.slot, g.n - 1) end
    end
    T.HoverFx(gx, gy, right, gy + sz, s, 6)
    -- the hovered gem's label (altLabels), unless Alt shows them all
    if hovered and not alt and tip and tip ~= "" then
      local t, left = hoverTile, info.left or 0
      t[1], t[2] = g.n, tip:match("^[^\n]*")
      t[3], t[4], t[5], t[6], t[7], t[8], t[9] = gx, gy, gx + sz, gy + sz, col, row, gx + cellWidth * s
      if left > 0 then
        local duration = T.LongDuration(left + 999)
        if g.recastDuration ~= duration then
          g.recastDuration, g.recastText = duration, "Recast in " .. duration
        end
        t[10] = g.recastText
      else
        g.recastDuration, g.recastText, t[10] = nil, nil, nil
      end
      hovering = true
    end
    if T.DragFrom(WINDOW, g.id) then clicked = false end
    if clicked then API.spells.GemClick(g.id, "left") end
    if ui.IsItemClicked(ui.Mouse.Right) and not ui.GetIO().alt then
      T.RightPressStart(key, g.onClick)
      T.TakeRightClick()
    end
    T.RightPressFrame(key, g.onClick, hovered)
  end
  -- the spell book
  local bx, by = tilePosition(count, firstX, firstY, stepX, stepY)
  local book = vert and "CSPW_SpellBookV" or "CSPW_SpellBookH"
  local clicked = T.Hit("##book", bx, by, bx + sz, by + sz)
  ui.DrawRectFilled(bx, by, bx + sz, by + sz, C.ink[1], C.ink[2], C.ink[3], 0.05, 6 * s)
  ui.DrawRect(bx, by, bx + sz, by + sz, C.ink[1], C.ink[2], C.ink[3], 0.12, 6 * s, 1)
  -- a book glyph: two pages
  local cx, cy, pw, ph = bx + sz / 2, by + sz / 2, 11 * s, 15 * s
  ui.DrawRectFilled(cx - pw, cy - ph / 2, cx - 1 * s, cy + ph / 2, C.accent[1], C.accent[2], C.accent[3], 0.85, 2 * s)
  ui.DrawRectFilled(cx + 1 * s, cy - ph / 2, cx + pw, cy + ph / 2, C.accent[1], C.accent[2], C.accent[3], 0.85, 2 * s)
  T.HoverFx(bx, by, bx + sz, by + sz, s, 6)
  if ui.IsItemHovered() then ui.SetTooltip("Spell book\nRight-click: spell sets") end
  -- the book button's right click: the spell sets (CCastSpellWnd's loadout menu)
  if ui.IsItemClicked(ui.Mouse.Right) and not ui.GetIO().alt then
    ui.OpenPopup("##sets")
    T.TakeRightClick()
  end
  if ui.BeginPopup("##sets") then
    ui.TextDisabled("Spell sets")
    ui.Separator()
    local any = false
    for n, set in ipairs(API.spells.Sets() or {}) do
      if set.inUse then
        any = true
        if ui.MenuItem("Memorize " .. set.name .. "##set" .. n) then API.spells.MemorizeSet(n) end
      end
    end
    if not any then ui.TextDisabled("(none saved)") end
    ui.Separator()
    if ui.MenuItem("Save or manage sets...") then
      modern_book_tab = "sets"
      API.windows.ClickChild(WINDOW, book, "left")
    end
    ui.EndPopup()
  end
  if clicked then
    if not API.windows.ClickChild(WINDOW, book, "left") then API.windows.ClickChild(WINDOW, vert and "CSPW_SpellBookH" or "CSPW_SpellBookV", "left") end
  end
  barMid, barTop = x + w / 2, y
  if labelled > 0 then altLabels(altTiles, labelled, s) end
  if hovering then
    hoverTiles[1] = hoverTile
    altLabels(hoverTiles, 1, s)
  end
  if fontScale then ui.SetWindowFontScale(fontScale) end
end

ui.window("Spell Gems", function()
  if not API.session.InGame() then return end
  hud.Window(WINDOW, "Spell Gems", opts, body)
end)
