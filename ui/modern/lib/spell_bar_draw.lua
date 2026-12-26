-- One geometry and paint path for the Modern spell gems and the manager's read-only preview.
-- The caller owns input. Coordinates in layout() are design pixels until begin() applies the window scale.
if modernSpellBarDraw then return modernSpellBarDraw end
local T = dofile("lib/theme.lua")
local spells = hs.UI.spells
local D = {}
local PAD = 8
local floor, ceil, min, max = math.floor, math.ceil, math.min, math.max
local alignments = { Left = 0, Center = 0.5, Right = 1 }
local limits = { ["One line"] = 1, ["Two lines"] = 2, ["Three lines"] = 3 }
local anchors = { ["Top left"] = 0, ["Top center"] = 1, ["Top right"] = 2, ["Middle left"] = 3, Center = 4,
  ["Middle right"] = 5, ["Bottom left"] = 6, ["Bottom center"] = 7, ["Bottom right"] = 8 }
local palettes = {}
for _, entry in ipairs(T.palettes.list) do palettes[entry.name] = entry.id end

function D.new()
  return { rowHeight = {}, rowY = {}, members = {}, arcX = {}, arcY = {},
    nameFont = { T.font.small }, numFont = { T.font.small },
    timerFont = { T.font.normal }, shade = {}, numColor = {}, good = {}, bad = {}, area = {} }
end

local function stacked(p)
  return p.names and (p.placement == "Above icon" or p.placement == "Below icon")
end

function D.minTile(p)
  if not p.names then return p.size end
  local text = max(42, p.fontSize * 3) + (p.tinted and 10 or 0)
  return stacked(p) and max(p.size, 48, text) or p.size + 7 + max(46, text)
end

local function preferred(p)
  local auto = not p.names and p.size or stacked(p) and max(68, p.size) or p.size + 120
  return max(D.minTile(p), p.tileWidth > 0 and p.tileWidth or auto)
end

local function padding(p, s)
  return PAD + (p.resize and max(14, ceil(12 / s)) or PAD)
end

local function dock(p)
  return p.book == "After gems" and 0 or p.size + p.gap
end

function D.minBar(p)
  return padding(p, 1) + dock(p) + (p.fillNames and p.names and D.minTile(p) or preferred(p))
end

local function span(n, cell, gap)
  return n * (cell + gap) - gap
end

local function fits(length, cell, gap)
  return floor((length + gap) / (cell + gap) + 1e-6)
end

-- Fit a whole UTF-8 prefix and break on whitespace where possible. A long word can occupy several rows.
-- Only called when a label, the available space or the font changes.
local function split(text, width)
  local last, word = 0, nil
  for i in text:gmatch("()[^%z\128-\191]") do
    if i > 1 then
      if ui.CalcTextSize(text:sub(1, i - 1)) > width then break end
      last = i - 1
      if text:byte(i) == 32 then word = last end
    end
  end
  local at = word or last
  if at == 0 then at = (text:find("[^%z\128-\191]", 2) or (#text + 1)) - 1 end
  return text:sub(1, at), text:sub(at + 1):gsub("^ +", "")
end

local function wrap(g, text, width, p, scale, io, font)
  if g.source == text and g.width == width and g.lines == p.lines and g.font == font[2]
      and g.scale == scale and g.revision == io.fontRevision and g.textScale == io.textScale then return end
  g.source, g.width, g.lines, g.font = text, width, p.lines, font[2]
  g.scale, g.revision, g.textScale = scale, io.fontRevision, io.textScale
  local label = g.label or {}
  local n, limit = 1, limits[p.lines] or math.huge
  while n < limit and ui.CalcTextSize(text) > width do
    label[n], text = split(text, width)
    n = n + 1
  end
  label[n] = T.Fit(text, width, font)
  g.label, g.lineCount = label, n
end

local function cell(d, index)
  local u, v = index % d.perLine, index // d.perLine
  if d.vertical then return v, u end
  return u, v
end

-- Row heights include the actual wrapped text, so a single unusually long name only grows its own row.
local function measure(d, gems, count, p, s, io)
  for row = 0, d.rows - 1 do d.rowHeight[row] = p.size end
  if p.names and p.custom then
    d.labelWidth = d.tile - (d.stacked and 0 or p.size + 7)
    d.padX, d.padY = p.tinted and 5 or p.outline and 4 or 0, p.tinted and 3 or p.outline and 2 or 0
    local align = alignments[p.align]
    d.align = align or (d.stacked and 0.5 or p.placement == "Left of icon" and 1 or 0)
    local font = d.nameFont
    font[2] = p.fontSize * s / (io.uiScale or 1)
    ui.PushFont(font[1], font[2])
    local _, height = ui.CalcTextSize("Ag")
    d.leading = height / s
    local room = max(1, (d.labelWidth - 2 * d.padX - 1) * s)
    for i = 1, count do
      local g = gems[i]
      local tip = g.info.tooltip
      wrap(g, tip and tip ~= "" and tip or "Empty", room, p, s, io, font)
      g.labelHeight = g.lineCount * d.leading + 2 * d.padY
      local _, row = cell(d, i - 1)
      local heightNeeded = g.labelHeight + (d.stacked and p.size + 4 or 0)
      d.rowHeight[row] = max(d.rowHeight[row], heightNeeded)
    end
    ui.PopFont()
    font[2] = p.fontSize
  end
  local height = 0
  for row = 0, d.rows - 1 do
    d.rowY[row] = height
    height = height + d.rowHeight[row] + p.gap
  end
  return height - p.gap
end

-- A recast repaints several times a second, but neither its fraction nor its seconds change a tile's
-- geometry. The same settings table can change in place, or the manager can switch between two tables.
local function unchanged(d, gems, count, s, p, io)
  if d.p ~= p or not p.version or d.version ~= p.version or d.count ~= count or d.baseScale ~= s
      or d.screenW ~= io.width or d.screenH ~= io.height or d.uiScale ~= io.uiScale
      or d.fontRevision ~= io.fontRevision or d.textScale ~= io.textScale then return false end
  for i = 1, count do
    local g = gems[i]
    if d.members[i] ~= g or g.layoutName ~= g.info.tooltip then return false end
  end
  return true
end

function D.layout(d, gems, count, s, p)
  local io = ui.GetIO()
  d.alt = io.alt
  if unchanged(d, gems, count, s, p, io) then return d.width, d.totalHeight end
  local vertical, inline = p.direction == "Vertical", p.book == "After gems"
  local tiles = max(1, count + (inline and 1 or 0))
  local pad, side = padding(p, s), dock(p)
  local pref, fixed = preferred(p), p.barWidth > 0 and max(p.barWidth, D.minBar(p)) or 0
  local fill = p.names and p.fillNames and fixed > 0
  local cw = fill and (p.wrap > 0 and D.minTile(p) or min(pref, max(D.minTile(p), fixed - pad - side))) or pref
  local ch = p.size + (stacked(p) and (p.fontSize + 4) or 0)
  local w, h = io.width / s - pad, io.height / s - pad
  -- Leave the untouched single row/column exactly as the default HUD placed it.
  local scale, lo, hi = 1, 1, tiles
  if p.custom or p.names or p.resize or p.wrap > 0 or p.size ~= 40 then
    local room = fixed > 0 and min(w, fixed - pad) or w
    local cols, rows = fits(room - side, cw, p.gap), fits(h, ch, p.gap)
    if cols * rows < tiles or cols < 1 or rows < 1 then
      -- Keep every gem and the book reachable at large window scales. Don't resize the grip.
      scale = 0
      for n = 1, tiles do
        scale = max(scale, min(room / (span(n, cw, p.gap) + side), h / span(ceil(tiles / n), ch, p.gap)))
      end
      scale = max(0.01, min(scale, 1))
      cols, rows = max(1, fits(room / scale - side, cw, p.gap)), max(1, fits(h / scale, ch, p.gap))
    end
    if vertical then cols, rows = rows, cols end
    hi, lo = min(tiles, cols), min(cols, ceil(tiles / rows))
  end
  local automatic = p.names and not vertical and fixed == 0 and (stacked(p) and 6 or 4) or tiles
  d.perLine = max(lo, min(hi, p.wrap > 0 and p.wrap or automatic))
  d.columns, d.rows = d.perLine, ceil(tiles / d.perLine)
  if vertical then d.columns, d.rows = d.rows, d.columns end
  d.vertical, d.stacked, d.tiles, d.pad, d.side = vertical, stacked(p), tiles, pad, side
  d.minWrap, d.maxWrap = lo, hi
  d.bookOnly = fill and inline and count > 0 and (vertical and count % d.perLine == 0 or d.rows == 1)
  local nameCols = d.columns - (d.bookOnly and 1 or 0)
  local bookWidth = d.bookOnly and p.size + p.gap or 0
  local available = min(fixed - pad, w) / scale - side
  d.tile = fill and max(D.minTile(p), (available - bookWidth - (nameCols - 1) * p.gap) / nameCols) or pref
  local content = span(nameCols, d.tile, p.gap) + bookWidth + side
  d.inner = max(content, available + side)
  d.offset = (d.inner - content) * alignments[p.inside]
  d.height = measure(d, gems, count, p, s, io)
  d.scale = p.custom and max(0.01, min(scale, h / d.height)) or scale
  d.width, d.totalHeight = d.inner * d.scale + pad, d.height * d.scale + pad
  for i = 1, count do
    local g = gems[i]
    d.members[i], g.layoutName = g, g.info.tooltip
    g.col, g.row = cell(d, i - 1)
    g.dx = g.col * (d.tile + p.gap) + (p.book == "Dock left" and side or 0)
    g.dy, g.height = d.rowY[g.row], d.rowHeight[g.row]
  end
  d.p, d.version, d.count, d.baseScale = p, p.version, count, s
  d.screenW, d.screenH, d.uiScale = io.width, io.height, io.uiScale
  d.fontRevision, d.textScale = io.fontRevision, io.textScale
  d.lineScale, d.parsed = nil, false
  return d.width, d.totalHeight
end

-- The original grip reflows in whole tiles, including when dragging the corner diagonally.
function D.wrapForDrag(d, w, h, dx, dy)
  local horizontal = math.abs(dx) >= math.abs(dy)
  local length, step, n = (w - d.pad) / d.scale - d.side, d.tile, d.columns
  if not horizontal then
    length, n = (h - d.pad) / d.scale, d.rows
    step = (d.height - (d.rows - 1) * d.p.gap) / d.rows
  end
  local nextCount = max(1, fits(length + (step + d.p.gap) / 2, step, d.p.gap))
  if nextCount == n then return end
  if horizontal == d.vertical then nextCount = ceil(d.tiles / nextCount) end
  nextCount = max(d.minWrap, min(d.maxWrap, nextCount))
  if nextCount ~= d.perLine then return nextCount end
end

local function rgb(c, value)
  c[1], c[2], c[3] = ((value >> 16) & 255) / 255, ((value >> 8) & 255) / 255, (value & 255) / 255
  return c
end

local function parse(c, value)
  if c.hex ~= value then
    c.hex = value
    rgb(c, tonumber(value:sub(2), 16))
  end
end

-- Representative keys for the manager legend and sample gems. The HUD always reads the game's target tint.
D.stockTints = {}
local function stock(name, value)
  local c = rgb({}, value)
  D.stockTints[#D.stockTints + 1] = { name, c[1], c[2], c[3] }
end
stock("Single target", 0xde2121)
stock("Self", 0xcede29)
stock("Group", 0x9c31de)
stock("Point-blank AE", 0x5242de)
stock("Targeted AE < 3s", 0x42de63)
stock("Targeted AE >= 3s", 0xde7b21)

-- A stable palette keyed by icon ID. It doesn't sample the player's textures or depend on a particular atlas.
local iconColors = { 0xff843d, 0x6bddff, 0x61f5ab, 0xc9a3ff, 0xffce60, 0xfd90f4,
                     0x9bafff, 0xff6c85, 0x75fff1, 0xff9c57, 0xb2f164, 0xffdc71 }
local function spellColor(d, g)
  local p, info = d.p, g.info
  if p.scheme == "Spell effect" then
    if p.areaOverride and info.area then return d.area end
    return info.beneficial and d.good or d.bad
  elseif p.scheme == "Icon palette" then
    return rgb(g.ring, iconColors[(info.icon or 0) % #iconColors + 1])
  end
  if info.targetColor then return rgb(g.ring, info.targetColor) end
  g.ring[1], g.ring[2], g.ring[3] = info.tintR or 1, info.tintG or 1, info.tintB or 1
  return g.ring
end

function D.begin(d, x, y, w, h, s)
  local p = d.p
  local c = p.custom and T.WindowColors(palettes[p.theme]) or T.color
  if p.background then
    if c == T.color then T.Panel(x, y, x + w, y + h, s)
    else
      ui.DrawRectFilled(x, y, x + w, y + h, c.panel[1], c.panel[2], c.panel[3], c.panel[4], 7 * s)
      ui.DrawRect(x, y, x + w, y + h, c.border[1], c.border[2], c.border[3], c.border[4], 7 * s, 1)
    end
  end
  if d.scale ~= 1 then
    d.restore = s / (d.uiScale or 1)
    ui.SetWindowFontScale(d.restore * d.scale)
  end
  d.colors, d.s = c, s * d.scale
  local leftGrip = p.resize and p.custom and p.anchor == "Right"
  d.x = x + (leftGrip and d.pad - PAD or PAD) * s + d.offset * d.s
  d.y = y + PAD * s
  d.sz = p.size * d.s
  d.radius = p.shape == "Circle" and d.sz / 2 or p.shape == "Square" and 0 or 6 * d.s
  if p.names and d.lineScale ~= d.s then
    local _, height = T.TextSize("Ag", p.custom and d.nameFont or T.font.small)
    d.lineHeight, d.lineScale = height, d.s
  end
  if p.custom and not d.parsed then
    d.numFont[2] = p.numSize
    parse(d.shade, p.shade)
    parse(d.numColor, p.numColor)
    parse(d.area, p.area)
    parse(d.good, p.good)
    parse(d.bad, p.bad)
    d.parsed = true
  end
  return d.s
end

function D.finish(d)
  if d.restore then ui.SetWindowFontScale(d.restore) end
  d.restore = nil
end

local function name(d, g, x, y, spell)
  local p, s, c = d.p, d.s, d.colors
  if not p.custom then
    local tip, width = g.info.tooltip, 108 * s
    if not tip or tip == "" then return end
    if tip ~= g.oldTip or width ~= g.oldWidth or d.fontRevision ~= g.oldRevision or d.textScale ~= g.oldTextScale then
      g.oldTip, g.oldWidth, g.oldRevision, g.oldTextScale = tip, width, d.fontRevision, d.textScale
      g.oldLabel = T.Fit(tip, width, T.font.small)
    end
    T.Text(x + d.sz + 6 * s, y + (d.sz - d.lineHeight) / 2, g.oldLabel, c.text, T.font.small)
    return
  end
  local width, height = d.labelWidth * s, g.labelHeight * s
  if not p.background then
    ui.DrawRectFilled(x, y, x + width, y + height, c.panel[1], c.panel[2], c.panel[3], c.panel[4], 4 * s)
  end
  if spell and p.tinted then
    ui.DrawRectFilled(x, y, x + width, y + height, spell[1], spell[2], spell[3], p.tint / 100, 4 * s)
  end
  local r, green, b = c.text[1], c.text[2], c.text[3]
  if spell and p.colorText then
    r, green, b = r * 0.54 + spell[1] * 0.46, green * 0.54 + spell[2] * 0.46, b * 0.54 + spell[3] * 0.46
  end
  local shadow = c.textShadow
  local pad = d.padX * s
  local baseline = y + d.padY * s
  ui.PushFont(d.nameFont[1], d.nameFont[2])
  local lh = d.lineHeight
  local leading = height - 2 * d.padY * s
  baseline = baseline + (leading - g.lineCount * lh) / 2
  ui.PushClipRect(x, y, x + width, y + height, true)
  for i = 1, g.lineCount do
    local text = g.label[i]
    local tx = floor(x + pad + (width - 2 * pad - ui.CalcTextSize(text)) * d.align + 0.5)
    local ty = floor(baseline + (i - 1) * lh + 0.5)
    ui.DrawText(tx + 1, ty + 1, shadow[1], shadow[2], shadow[3], shadow[4], text)
    ui.DrawText(tx, ty, r, green, b, spell and 1 or 0.7, text)
    if p.bold then ui.DrawText(tx + 1, ty, r, green, b, 0.8, text) end
  end
  ui.PopClipRect()
  ui.PopFont()
end

-- Intersect the rotating hand with the rounded square (a circle at maximum radius).
local function hand(cx, cy, half, radius, progress)
  local a = progress * 2 * math.pi
  local x, y = math.sin(a), -math.cos(a)
  local u, v = math.abs(x), math.abs(y)
  local outer, inner = half / max(u, v), half - radius
  if min(u, v) * outer > inner then
    local t = inner * (u + v)
    outer = t + math.sqrt(max(0, radius * radius - 2 * inner * inner + t * t))
  end
  return cx + x * outer, cy + y * outer
end

local function cooldown(d, g, x, y)
  local info, p, sz, s = g.info, d.p, d.sz, d.s
  local f, shade, strength, a = info.overlay, d.shade, p.strength / 100, d.colors.accent
  if f and p.overlay == "Sweep" then
    local half = sz / 2
    local cx, cy = x + half, y + half
    local hx, hy = hand(cx, cy, half, d.radius, f)
    local px, py = hx, hy
    -- Every recasting gem shares the same rim. Only the moving hand needs a fresh intersection.
    local segments = p.shape == "Square" and 8 or p.shape == "Circle" and 32 or 16
    if sz ~= d.arcSize or d.radius ~= d.arcRadius then
      d.arcSize, d.arcRadius = sz, d.radius
      for i = 1, segments do d.arcX[i], d.arcY[i] = hand(0, 0, half, d.radius, i / segments) end
    end
    for i = floor(f * segments) + 1, segments do
      local nx, ny = cx + d.arcX[i], cy + d.arcY[i]
      ui.DrawTriangleFilled(cx, cy, px, py, nx, ny, shade[1], shade[2], shade[3], strength)
      px, py = nx, ny
    end
    ui.DrawLine(cx, cy, hx, hy, a[1], a[2], a[3], 0.9, 1.5 * s)
  elseif f and p.overlay == "Shade" then
    local top = g.sample and y + f * sz or spells.GemOverlay("CastSpellWnd", g.id, y, y + sz, f)
    if top and top < y + sz then
      top = max(top, y)
      local inset = 2 * s
      if p.custom then
        -- Clip a full-height mask to keep the moving edge flat, including at the top of a circular icon.
        local r = d.radius
        local delta = max(0, r - min(top - y, y + sz - top))
        inset = max(inset, r - math.sqrt(max(0, r * r - delta * delta)))
        ui.PushClipRect(x, top, x + sz, y + sz, true)
        ui.DrawRectFilled(x, y, x + sz, y + sz, shade[1], shade[2], shade[3], strength, r)
        ui.PopClipRect()
      else
        ui.DrawRectFilled(x, top, x + sz, y + sz, 0, 0, 0, 0.62, 6 * s)
      end
      ui.DrawLine(x + inset, top, x + sz - inset, top, a[1], a[2], a[3], 0.9, 1.5 * s)
    end
  end
  if p.flash and not f then
    if g.cooling and g.cooling == info.tooltip then g.flash = ui.Clock() end
    if g.flash then
      local alpha = 1 - (ui.Clock() - g.flash) / 0.41
      if alpha > 0 then
        ui.DrawRectFilled(x, y, x + sz, y + sz, 0.85, 0.97, 1, 0.68 * alpha, d.radius)
        ui.DrawRect(x, y, x + sz, y + sz, 1, 1, 1, alpha, d.radius, 2 * s)
        ui.RedrawIn(0)
      else g.flash = nil end
    end
  else g.flash = nil end
  g.cooling = p.flash and f and info.tooltip or nil
end

local white, gold = { 1, 1, 1 }, { 1, 0.875, 0.475 }
local function markers(d, g, x, y)
  local p, sz, s = d.p, d.sz, d.s
  local left = p.timers and (g.info.left or 0) or 0
  local center, digits = 0.53, p.digits / 100
  if p.numbers then
    local anchor = anchors[p.numAnchor]
    local w, h = T.TextSize(g.numberText, d.numFont)
    w = min(sz, w + 5 * s)
    h = min(sz, h + 2 * s)
    local margin = p.shape == "Circle" and floor(p.size * 0.1) * s or 0
    local nx = max(0, min(sz - w, margin + (sz - w - margin * 2) * (anchor % 3) / 2 + p.numX * s))
    local ny = max(0, min(sz - h, margin + (sz - h - margin * 2) * (anchor // 3) / 2 + p.numY * s))
    local overlap = left > 0 and (p.size < 38 or (math.abs(nx + w / 2 - sz / 2) < sz * 0.32
                                                and math.abs(ny + h / 2 - sz / 2) < sz * 0.34))
    if not overlap or p.size >= 35 then
      if overlap then center, digits = ny + h / 2 < sz / 2 and 0.76 or 0.24, 0.32 end
      nx, ny = x + nx, y + ny
      ui.DrawRectFilled(nx, ny, nx + w, ny + h, 0.02, 0.03, 0.08, 0.86, 4 * s)
      T.Text(nx + w / 2, ny + s, g.numberText, d.numColor, d.numFont, "center")
    end
  end
  if left > 0 then
    local seconds = ceil(left / 1000)
    if seconds ~= g.seconds then g.seconds, g.timer = seconds, tostring(seconds) end
    local font = d.timerFont
    font[2] = floor(p.size * digits)
    local w, h = T.TextSize(g.timer, font)
    if w > sz - 2 * s then
      font[2] = max(4, floor(font[2] * (sz - 2 * s) / w))
      w, h = T.TextSize(g.timer, font)
    end
    local col = p.clock == "Theme" and d.colors.accent or (p.clock == "Gold" and gold or white)
    local cx, cy = x + sz / 2, y + sz * center
    ui.DrawRectFilled(cx - w / 2 - s, cy - h / 2, cx + w / 2 + s, cy + h / 2, 0, 0, 0, 0.56, 3 * s)
    T.Text(cx, cy - h / 2, g.timer, col, font, "center")
  end
end

function D.gem(d, g)
  local p, c, s, sz = d.p, d.colors, d.s, d.sz
  local x, y, w, h = d.x + g.dx * s, d.y + g.dy * s, d.tile * s, g.height * s
  local gx, gy = x + (w - sz) / 2, y + (h - sz) / 2
  local tx, ty = x, y
  if p.names and not p.custom then gx = x end
  if p.names and p.custom then
    local lh = g.labelHeight * s
    if d.stacked then
      -- Line up the icons even when a neighbour's name wraps to a longer caption.
      if p.placement == "Above icon" then gy, ty = y + h - sz, y + h - sz - lh - 4 * s
      else gy, ty = y, y + sz + 4 * s end
    else
      ty = y + (h - lh) / 2
      if p.placement == "Left of icon" then tx, gx = x, x + w - sz
      else tx, gx = x + w - d.labelWidth * s, x end
    end
  end
  local info = g.info
  local tex = type(info.tex) == "userdata" and info.tex or nil
  local full = tex or (info.spellId or 0) > 0 or g.sample
  local spell
  local alpha = tex and (info.tintA or 1) or 1
  if not p.custom then
    if full then
      spell = g.ring
      spell[1], spell[2], spell[3] = info.tintR or 1, info.tintG or 1, info.tintB or 1
    end
    g.icon.alpha = alpha
    T.Icon(gx, gy, sz, s, tex, info.u0, info.v0, info.u1, info.v1, tex and spell or nil, g.icon)
  else
    spell = full and spellColor(d, g) or nil
    ui.DrawRectFilled(gx, gy, gx + sz, gy + sz, c.inset[1], c.inset[2], c.inset[3], 0.85, d.radius)
    if tex then
      local inset = p.borders == "None" and 0 or 1.5 * s
      ui.DrawImage(tex, gx + inset, gy + inset, gx + sz - inset, gy + sz - inset, info.u0, info.v0, info.u1, info.v1,
        1, 1, 1, alpha, max(0, d.radius - inset))
    end
  end
  if not tex and full and (p.custom or g.sample) then
    -- Keep an occupied gem distinguishable from an empty slot if the character's icon sheet is missing.
    ui.DrawRectFilled(gx, gy, gx + sz, gy + sz, spell[1], spell[2], spell[3], 0.48, d.radius)
    local initial = info.tooltip and info.tooltip:match("^.[\128-\191]*")
    T.Text(gx + sz / 2, gy + sz / 2 - 8 * s, initial or "?", c.text, T.font.normal, "center")
  elseif not tex then
    T.Text(gx + sz / 2, gy + sz / 2 - 7 * s, g.numberText, c.faint, T.font.small, "center")
  end
  if full then
    if info.overlay or p.flash or g.cooling or g.flash then cooldown(d, g, gx, gy) end
    if p.timers or p.numbers then markers(d, g, gx, gy) end
  else g.cooling, g.flash = nil, nil end
  if p.custom then
    local rim = not spell and c.border or p.borders == "Theme" and c.accent or p.borders == "Spell color" and spell
    if rim then ui.DrawRect(gx, gy, gx + sz, gy + sz, rim[1], rim[2], rim[3], 0.9, d.radius, 1.5 * s) end
  end
  if p.names then name(d, g, tx, ty, spell) end
  if spell and p.outline then
    ui.DrawRect(x - s, y - s, x + w + s, y + h + s, spell[1], spell[2], spell[3], 1, 6 * s, 1.5 * s)
  end
  return x, y, x + w, y + h, gx, gy, g.col, g.row
end

function D.book(d, count)
  local c, p, s, sz = d.colors, d.p, d.s, d.sz
  local x, y, height
  if p.book == "After gems" then
    local col, row = cell(d, count)
    x, y = d.x + col * (d.tile + p.gap) * s, d.y + d.rowY[row] * s
    height = d.rowHeight[row] * s
    if p.custom and not d.bookOnly then x = x + (d.tile * s - sz) / 2 end
    y, height = y + (height - sz) / 2, sz
  else
    local width = span(d.columns, d.tile, p.gap) + p.gap
    x, y, height = d.x + (p.book == "Dock right" and width * s or 0), d.y, d.height * s
  end
  local ink, a = c.ink, c.accent
  ui.DrawRectFilled(x, y, x + sz, y + height, ink[1], ink[2], ink[3], 0.05, 6 * s)
  ui.DrawRect(x, y, x + sz, y + height, ink[1], ink[2], ink[3], 0.12, 6 * s, 1)
  local cx, cy = x + sz / 2, y + height / 2
  if p.custom then
    local u = min(1.5 * s, sz / 33)
    for i = -1, 1, 2 do
      local edge = cx + i * 11 * u
      ui.DrawLine(cx, cy - 6 * u, edge, cy - 8 * u, a[1], a[2], a[3], 1, u)
      ui.DrawLine(edge, cy - 8 * u, edge, cy + 6 * u, a[1], a[2], a[3], 1, u)
      ui.DrawLine(edge, cy + 6 * u, cx, cy + 8 * u, a[1], a[2], a[3], 1, u)
      for k = -2, 2, 4 do
        ui.DrawLine(cx + i * 3 * u, cy + k * u, edge - i * 3 * u, cy + (k - 1) * u, a[1], a[2], a[3], 1, u)
      end
    end
    ui.DrawLine(cx, cy - 6 * u, cx, cy + 8 * u, a[1], a[2], a[3], 1, u)
  else
    local pw, ph = 11 * s, 7.5 * s
    ui.DrawRectFilled(cx - pw, cy - ph, cx - s, cy + ph, a[1], a[2], a[3], 0.85, 2 * s)
    ui.DrawRectFilled(cx + s, cy - ph, cx + pw, cy + ph, a[1], a[2], a[3], 0.85, 2 * s)
  end
  return x, y, x + sz, y + height
end

-- Preview state is separate from live gem input and cooldown state. Read textures again each frame.
local sample = {
  { "Wildfire", 5 }, { "Frost Lance", 1 }, { "Bloom of Renewal", 3, true },
  { "Call of the Northern Storm", 6 }, { "Sun Ward", 2, true }, { "Oracle Sight", 2, true },
  { "Veil of the Silent Moon", 3, true }, { "Blood Pact", 1, true }, { "Gale Force", 4 },
  { "Falling Stars", 5 }, { "Grasping Thorns of the Wild", 1 }, { "Sunburst", 3, true },
}
local preview, slots, visible = D.new(), {}, {}
local function previewGems(seconds)
  local count = 0
  for i = 1, #sample do
    local g = slots[i]
    if not g then
      g = { id = "CSPW_Spell" .. (i - 1), numberText = tostring(i), info = {}, ring = {1, 1, 1, 0.9}, icon = {radius = 6} }
      slots[i] = g
    end
    if spells.GemInfo("CastSpellWnd", g.id, g.info).shown ~= false then
      count = count + 1
      visible[count] = g
    end
  end
  -- A class without spell gems can still inspect the presets.
  if count == 0 then
    count = #slots
    for i = 1, count do visible[i] = slots[i] end
  end
  for i = 1, count do
    local g, example = visible[i], sample[i]
    local info = g.info
    g.sample = info.shown == false or not info.tooltip or info.tooltip == ""
    if g.sample then
      local key, tint = example[2], D.stockTints[example[2]]
      info.tooltip, info.beneficial, info.area, info.icon = example[1], example[3], key >= 4, i - 1
      info.tintR, info.tintG, info.tintB, info.targetColor = tint[2], tint[3], tint[4], nil
      info.tex, info.u0, info.v0, info.u1, info.v1 = spells.Icon(info.icon)
    end
    local start = i == 2 and 7 or i == 9 and 4 or i == 11 and 12 or 0
    local left = max(0, start - (seconds or 0))
    local total = i == 2 and 10 or i == 9 and 9 or 16
    info.left, info.overlay, info.tintA = left * 1000, left > 0 and 1 - left / total or nil, 1
  end
  return count
end

function D.preview(x, y, w, h, s, p, seconds, fullSize)
  local count = previewGems(seconds)
  local width, height = D.layout(preview, visible, count, s, p)
  if fullSize then w, h = max(w, width * s), max(h, height * s) end
  local scale = max(0.01, min(s, w / width, h / height))
  local xx = x + (w - width * scale) * alignments[p.anchor]
  local yy = y + (h - height * scale) / 2
  ui.PushClipRect(x, y, x + w, y + h, true)
  ui.PushStyleVar(ui.StyleVar.Alpha, ui.GetStyleAlpha() * p.opacity / 100)
  local base = preview.uiScale or 1
  ui.SetWindowFontScale(scale / base)
  D.begin(preview, xx, yy, width * scale, height * scale, scale)
  for i = 1, count do D.gem(preview, visible[i]) end
  D.book(preview, count)
  D.finish(preview)
  ui.SetWindowFontScale(1)
  ui.PopStyleVar()
  ui.PopClipRect()
  return preview.columns, preview.rows, width, preview.tile, height
end

modernSpellBarDraw = D
return D
