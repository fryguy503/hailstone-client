-- Geometry and drawing shared by the Discipline Window and its action-free manager preview.
local T = dofile("lib/theme.lua")
local D = {
  title = "Discipline Window",
  count = 8,
  headerHeight = 40, -- active-discipline strip plus the gap before the tiles
}

local SMALL, TINY = T.font.small, T.font.tiny
local MIN_HEIGHT = 30
local NUMBER_LABELS = { "1", "2", "3", "4", "5", "6", "7", "8" }

local function columns(w, gap, s, grid)
  if grid ~= 0 then return grid end
  local n = math.max(1, math.min(D.count, math.floor((w + gap) / (82 * s + gap))))
  return n > 4 and n < D.count and 4 or n
end

function D.Layout(into, w, h, s, settings)
  if into.availableW == w and into.availableH == h and into.scale == s and
      into.grid == settings.grid and into.height == settings.height and into.spacing == settings.gap then
    return
  end
  if into.scale ~= s then
    local _, textH = T.TextSize("Ag", SMALL)
    local _, timerH = T.TextSize("Ag", TINY)
    into.textH, into.timerH = textH, timerH
  end
  into.availableW, into.availableH, into.scale = w, h, s
  into.grid, into.height, into.spacing = settings.grid, settings.height, settings.gap
  local gap = settings.gap * s
  local cols = columns(w, gap, s, settings.grid)
  local rows = math.ceil(D.count / cols)
  local width = math.max(w, cols * 48 * s + (cols - 1) * gap)
  local tileW = math.floor((width - (cols - 1) * gap) / cols)
  local autoHeight = math.min(56 * s, (h - (rows - 1) * gap) / rows)
  local tileH = math.max(MIN_HEIGHT * s, settings.height == 0 and autoHeight or settings.height * s)
  into.cols, into.gap, into.tileW, into.tileH = cols, gap, tileW, tileH
  into.width = cols * tileW + (cols - 1) * gap
  into.contentH = rows * tileH + (rows - 1) * gap
end

local function fitted(cache, name, width, s)
  if cache.fitName ~= name or cache.fitWidth ~= width or cache.fitScale ~= s then
    cache.fitName, cache.fitWidth, cache.fitScale = name, width, s
    cache.fitted = T.Fit(name, width, SMALL)
  end
  return cache.fitted
end

function D.Tile(x, y, layout, slot, name, timer, shade, hovered, held, settings, colors)
  local w, h, s = layout.tileW, layout.tileH, layout.scale
  local empty = name == ""
  local rad = 6 * s
  local base = colors.ink
  local fill = empty and 0.02 or 0.06
  if held then fill = fill + 0.10 elseif hovered then fill = fill + 0.06 end
  ui.DrawRectFilled(x, y, x + w, y + h, base[1], base[2], base[3], fill, rad)
  local danger = colors.danger
  if shade then
    ui.DrawRectFilled(x, y, x + w, y + h, danger[1], danger[2], danger[3], 0.08, rad)
    ui.DrawRectFilled(x, y, x + w * shade, y + h, danger[1], danger[2], danger[3], 0.20, rad)
  end
  if hovered or settings.borders then
    local edge = hovered and colors.accent or (shade and danger or base)
    ui.DrawRect(x, y, x + w, y + h, edge[1], edge[2], edge[3], hovered and 0.6 or (shade and 0.45 or 0.14),
      rad, hovered and 1.5 or 1)
  end
  local shadow = colors.textShadow
  if settings.numbers then
    T.Text(x + 6 * s, y + 4 * s, NUMBER_LABELS[slot.index], colors.faint, TINY, nil, nil, shadow)
  end
  local textH, timerH = layout.textH, layout.timerH
  local label = empty and "Empty" or fitted(slot, name, w - (timer and settings.numbers and 24 or 12) * s, s)
  if timer then
    local top = y + math.max(s, (h - textH - timerH - 2 * s) / 2)
    local offset = settings.numbers and 4 * s or 0
    T.Text(x + w / 2 + offset, top, label, colors.muted, SMALL, "center", nil, shadow)
    T.Text(x + w / 2, top + textH + 2 * s, timer, danger, TINY, "center", nil, shadow)
  else
    T.Text(x + w / 2, y + (h - textH) / 2, label, empty and colors.faint or colors.text, SMALL, "center", nil, shadow)
  end
end

function D.Header(x, y, w, s, effect, colors)
  local icon = 32 * s
  T.Icon(x, y, icon, s, effect.tex, effect.u0, effect.v0, effect.u1, effect.v1, effect.active and colors.accent or nil)
  local textX = x + icon + 8 * s
  local textW = math.max(0, w - (textX - x) - 72 * s)
  if effect.scale ~= s then
    local _, height = T.TextSize("Ag", SMALL)
    effect.textH, effect.scale = height, s
    effect.dotsW, effect.timerText = T.TextSize("...", SMALL), nil
  end
  local remaining = effect.remaining
  if effect.timerText ~= remaining then
    effect.timerText = remaining
    effect.timerW = remaining ~= "" and (T.TextSize(remaining, SMALL) + 8 * s) or 0
  end
  local textH = effect.textH
  local available = textW - (effect.timerW or 0)
  local name = available >= effect.dotsW and fitted(effect, effect.name, available, s) or ""
  local shadow = colors.textShadow
  T.Text(textX, y + (effect.active and 0 or (icon - textH) / 2), name,
    effect.active and colors.text or colors.muted, SMALL, nil, nil, shadow)
  if effect.active and textW > 0 then
    T.Text(textX + textW, y, remaining, colors.muted, SMALL, "right", nil, shadow)
    effect.bar.track = colors.inset
    T.Bar(effect.barId, textX, y + textH + 6 * s, textX + textW, y + textH + 14 * s, s,
      effect.progress or 0, colors.accent, effect.bar)
  end
  return icon, textH
end

local samples = {
  "Furious", "Final Stand", "Fortitude", "Mighty Strike", "Stonewall", "Resurgence", "Resolute", "",
}
local previewEffect = {
  active = true, name = "Defensive Discipline", remaining = "0:18", progress = 0.68,
  barId = "disciplinePreviewTime", bar = { noTrail = true },
}
local previewLayout, previewSlots = {}, {}
for i = 1, D.count do previewSlots[i] = { index = i } end

function D.Preview(width, height, s, settings, colors)
  if width <= 0 or height <= 0 then return end
  colors = colors or T.color
  local frameW = settings.grid == 8 and 8 * 74 + 7 * settings.gap + 20 or 360
  local tileW = frameW - 20
  local titleH = 24
  local gridTop = titleH + 8 + D.headerHeight
  local cols = columns(tileW, settings.gap, 1, settings.grid)
  local rows = math.ceil(D.count / cols)
  local tileH = settings.height == 0 and 42 or math.max(MIN_HEIGHT, settings.height)
  local gridH = rows * tileH + (rows - 1) * settings.gap
  local frameH = gridTop + gridH + 8
  local scale = math.min(s, width / frameW, height / frameH)
  ui.SetWindowFontScale(scale / s)
  local x, y = ui.GetCursorScreenPos()
  local x0, y0 = x + (width - frameW * scale) / 2, y + (height - frameH * scale) / 2
  local x1, y1 = x0 + frameW * scale, y0 + frameH * scale
  local window, title, border = colors.window, colors.title, colors.frameBorder
  ui.DrawRectFilled(x0, y0, x1, y1, window[1], window[2], window[3], 1, 6 * scale)
  ui.DrawRectFilled(x0, y0, x1, y0 + titleH * scale, title[1], title[2], title[3], 1, 6 * scale)
  ui.DrawRect(x0, y0, x1, y1, border[1], border[2], border[3], 0.6, 6 * scale)
  T.Text(x0 + 10 * scale, y0 + 4 * scale, D.title, colors.text, SMALL, nil, nil, colors.textShadow)
  local left, top = x0 + 10 * scale, y0 + (titleH + 8) * scale
  D.Header(left, top, tileW * scale, scale, previewEffect, colors)
  T.Text(left + 16 * scale, top + 7 * scale, "D", colors.accent, SMALL, "center", nil, colors.textShadow)
  local bx = x1 - 74 * scale
  ui.DrawRect(bx, top + 3 * scale, x1 - 10 * scale, top + 28 * scale, border[1], border[2], border[3], 0.6, 4 * scale)
  T.Text(bx + 32 * scale, top + 7 * scale, "Skills", colors.text, SMALL, "center", nil, colors.textShadow)
  D.Layout(previewLayout, tileW * scale, gridH * scale, scale, settings)
  local g = previewLayout
  for i = 1, D.count do
    local col, row = (i - 1) % g.cols, (i - 1) // g.cols
    D.Tile(left + col * (g.tileW + g.gap), y0 + gridTop * scale + row * (g.tileH + g.gap), g,
      previewSlots[i], samples[i], i == 2 and settings.timers and "0:24" or nil,
      i == 2 and settings.overlay and 0.4 or nil, false, false, settings, colors)
  end
  ui.SetWindowFontScale(1)
  ui.Dummy(width, height)
end

return D
