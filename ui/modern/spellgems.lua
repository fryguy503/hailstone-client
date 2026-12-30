-- The Modern CastSpellWnd. The Hotbar Manager previews the same layout with a separate settings draft.
-- The gems act as the game's: click casts (or memorizes the spell on the cursor), a quick right click forgets the
-- spell, holding the right button shows its display; releasing over it keeps it open. Dragging makes a hot button.
local API = hs.UI
local hud = dofile("lib/hud.lua")
local T = hud.T
local C = T.color
local Settings = dofile("lib/spell_bar_settings.lua")
local Fade = dofile("lib/idle_fade.lua")
local Draw = dofile("lib/spell_bar_draw.lua")
local diagnostics = dofile("lib/key_diagnostic_target.lua")
local WINDOW = "CastSpellWnd"
local GEMS = 12
local POS = "hud.pos." .. WINDOW
local WRAP = "hud.gemWrap." .. WINDOW
local ICON_SIZE = "hud.icon." .. WINDOW
local TIP_SIZE = "hud.gemTipSize." .. WINDOW
local TIP_SIZES = { 10, 12, 13, 14, 16, 18, 20, 22, 24, 26, 28, 30 }
local DEFAULT_TIP = 20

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
local layout = Draw.new()
local settings

local function collect(watch)
  count = 0
  local changed = false
  for _, g in ipairs(all) do
    local info = API.spells.GemInfo(WINDOW, g.id, g.info)
    if info.shown ~= false then
      count = count + 1
      gems[count] = g
    end
    if watch then
      local spell = info.shown ~= false and info.spellId
      if g.spell ~= nil and g.spell ~= spell then changed = true end
      g.spell = spell
    end
  end
  return changed
end

local opts, minimum = { panel = false }, {}
local tipFont = { T.font.small, DEFAULT_TIP }
local barMid, barTop -- the bar's middle and top this frame (altLabels picks the labels' side from them)

function opts.size(s)
  settings = Settings.get()
  opts.idleFade = Fade.resolve(settings, nil, settings.legacyFade)
  opts.fadeOff = settings.fadeMode == "Off"
  opts.fadeChanged = collect(opts.idleFade and opts.idleFade.fadeChange)
  local w, h = Draw.layout(layout, gems, count, s, settings)
  minimum[1] = settings.custom and Draw.minBar(settings) or layout.tile * layout.scale + layout.pad
  minimum[2] = settings.size * layout.scale + layout.pad
  opts.resizable = settings.resize and minimum or nil
  opts.resizeEdge = settings.custom and settings.anchor == "Right" and "left-bottom" or nil
  return w, h
end

-- Keep the chosen edge (or centre) still when an applied edit changes the bar's width. A drag, profile
-- switch, new character, scale or screen change gets the ordinary HUD placement, as does the legacy bar.
local previous = {}
function opts.position(x, y, W, H, w, h, s)
  local saved = T.Setting(POS)
  local owner = API.character.Name()
  local generation = API.layoutProfiles and API.layoutProfiles.Generation and API.layoutProfiles.Generation() or 0
  if previous.owner ~= owner then
    for _, g in ipairs(all) do g.cooling, g.flash = nil, nil end
  end
  if previous.w and w ~= previous.w and (settings.custom or previous.custom)
      and saved == previous.saved and owner == previous.owner and count == previous.count
      and W == previous.W and H == previous.H and s == previous.s and generation == previous.generation then
    local factor = settings.anchor == "Right" and 1 or settings.anchor == "Center" and 0.5 or 0
    x = math.max(0, math.min(W - w, previous.x + (previous.w - w) * factor))
    y = math.max(0, math.min(H - h, previous.y))
    local adjusted = string.format("%d,%d", math.floor(x), math.floor(y))
    if saved ~= adjusted then ui.SetSetting(POS, adjusted) end
    saved = adjusted
  end
  previous.saved, previous.owner, previous.count, previous.generation = saved, owner, count, generation
  previous.W, previous.H, previous.s, previous.custom = W, H, s, settings.custom
  previous.x, previous.y, previous.w = math.max(0, math.min(W - w, x)), math.max(0, math.min(H - h, y)), w
  return x, y
end

function opts.onResize(w, h, dx, dy, startW)
  if settings.custom and (not dx or math.abs(dx) >= math.abs(dy)) then
    if settings.anchor == "Center" then w = startW + 2 * dx / layout.baseScale end
    w = math.min(Settings.ranges.barWidth[2], math.max(minimum[1], math.floor(w + 0.5)))
    if w ~= settings.barWidth then Settings.save("barWidth", w) end
    return
  end
  local wrap = Draw.wrapForDrag(layout, w, h, dx, dy)
  if wrap then ui.SetSetting(WRAP, wrap) end
end

function opts.onResetSize()
  ui.SetSetting(WRAP, "")
  ui.SetSetting(ICON_SIZE, "")
  if settings.barWidth > 0 then Settings.save("barWidth", 0) end
  if settings.tileWidth > 0 then Settings.save("tileWidth", 0) end
end

function opts.menu()
  if ui.MenuItem("Spell Bar settings...") then
    local Manager = dofile("lib/hotbar_manager_state.lua")
    if not Manager.mode or Manager.mode == "manager" then
      Manager.requestSpell = true
      Manager.open()
    end
  end
  ui.Separator()
  local vertical = settings.direction == "Vertical"
  if ui.MenuItem("Vertical", vertical) then Settings.save("direction", vertical and "Horizontal" or "Vertical") end
  ui.SetNextItemWidth(180)
  local v, changed = ui.SliderInt("Icon size", settings.size, 22, 64)
  if changed then Settings.save("size", v) end
  ui.Separator()
  if ui.MenuItem("Show spell names", settings.names) then Settings.save("names", not settings.names) end
  if ui.MenuItem("Show window background", settings.background) then Settings.save("background", not settings.background) end
  if ui.MenuItem("Show resize bar", settings.resize) then Settings.save("resize", not settings.resize) end
  ui.Separator()
  -- Hailstone: the size of the gems' tooltips and of the labels holding Alt shows (altLabels)
  if ui.BeginMenu("Tooltip Font Size") then
    local current = settings.tip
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
  local columns, rows = layout.columns, layout.rows
  tipFont[2] = settings.tip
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
        local width = (t[9] - t[3]) + settings.gap * s
        local num, nw, name, total, extra, bh = label(t, width)
        draw(cx - total / 2, t[6] - bh, num, nw, name, total, extra, bh)
      end
    end
  end
  ui.Foreground(false)
end

local function body(x, y, w, h, s)
  s = Draw.begin(layout, x, y, w, h, s)
  local alt = layout.alt
  local labelled, hovering = 0, false
  local sz = layout.sz
  local target = diagnostics.get()
  local markedGem = target and target.gem
  -- A spell dragged from the book can only be dropped in the same frame.
  local dragged = modern_spell_drag and modern_spell_drag_frame == ui.GetFrameCount() and modern_spell_drag or nil
  for k = 1, count do
    local g = gems[k]
    local info = g.info
    local left, top, right, bottom, gx, gy, col, row = Draw.gem(layout, g)
    local tip = info.tooltip
    if alt and type(info.tex) == "userdata" and tip and tip ~= "" then
      labelled = labelled + 1
      local t = altTiles[labelled] or {}
      altTiles[labelled] = t
      t[1], t[2] = g.n, tip:match("^[^\n]*")
      t[3], t[4], t[5], t[6], t[7], t[8], t[9], t[10] = left, top, settings.custom and right or gx + sz, bottom, col, row, right, nil
    end
    local clicked = T.Hit(g.hit, left, top, right, bottom)
    local key, hovered = ui.GetItemID(), ui.IsItemHovered()
    -- (only while this bar is the window under the mouse: the book's own gems under it take the drop instead)
    if dragged and ui.IsMouseHoveringRect(left, top, right, bottom)
        and ui.IsWindowHovered(ui.HoveredFlags.ChildWindows | ui.HoveredFlags.AllowWhenBlockedByActiveItem) then
      ui.DrawRect(gx - 2 * s, gy - 2 * s, gx + sz + 2 * s, gy + sz + 2 * s, C.accent[1], C.accent[2], C.accent[3], 1, 7 * s, 2 * s)
      if ui.IsMouseReleased(ui.Mouse.Left) and not dragged.gem then API.spells.BookMemorize(dragged.slot, g.n - 1) end
    end
    T.HoverFx(left, top, right, bottom, s, settings.names and 6 or layout.radius / s)
    if markedGem == g.n then diagnostics.outline(C, gx, gy, sz, layout.radius, s) end
    -- the hovered gem's label (altLabels), unless Alt shows them all
    if hovered and not alt and tip and tip ~= "" then
      local t, remaining = hoverTile, info.left or 0
      t[1], t[2] = g.n, tip:match("^[^\n]*")
      t[3], t[4], t[5], t[6], t[7], t[8], t[9] = left, top, settings.custom and right or gx + sz, bottom, col, row, right
      if remaining > 0 then
        local duration = T.LongDuration(remaining + 999)
        if g.recastDuration ~= duration then
          g.recastDuration, g.recastText = duration, "Recast in " .. duration
        end
        t[10] = g.recastText
      else
        g.recastDuration, g.recastText, t[10] = nil, nil, nil
      end
      hovering = true
    elseif settings.custom and hovered and not alt then
      ui.SetTooltip("Empty gem\nRight-click to select a spell")
    end
    if T.DragFrom(WINDOW, g.id) then clicked = false end
    if clicked then API.spells.GemClick(g.id, "left") end
    if ui.IsItemClicked(ui.Mouse.Right) and not alt then
      T.RightPressStart(key, g.onClick)
      T.TakeRightClick()
    end
    T.RightPressFrame(key, g.onClick, hovered)
  end
  -- the spell book
  local bx, by, br, bb = Draw.book(layout, count)
  local vert = layout.vertical
  local book = vert and "CSPW_SpellBookV" or "CSPW_SpellBookH"
  local clicked = T.Hit("##book", bx, by, br, bb)
  T.HoverFx(bx, by, br, bb, s, 6)
  if ui.IsItemHovered() then ui.SetTooltip("Spell book\nRight-click: spell sets") end
  -- the book button's right click: the spell sets (CCastSpellWnd's loadout menu)
  if ui.IsItemClicked(ui.Mouse.Right) and not alt then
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
  Draw.finish(layout)
end

ui.window("Spell Gems", function()
  if not API.session.InGame() then
    previous.w, previous.owner, layout.version = nil, nil, nil
    return
  end
  hud.Window(WINDOW, "Spell Gems", opts, body)
end)
