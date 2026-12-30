-- Draw the Modern Buff and Song windows and the manager's previews with the same tray geometry.
if modern_buff_tray then return modern_buff_tray end

local API = hs.UI
local hud = dofile("lib/hud.lua")
local buffmenu = dofile("lib/buffmenu.lua")
local Config = dofile("lib/buffconfig.lua")
local Fade = dofile("lib/idle_fade.lua")
local stml = dofile("lib/stml.lua")
local T, C = hud.T, hud.T.color

local tray = {}
local TITLES = { BuffWindow = "Buffs", ShortDurationBuffWindow = "Songs" }
local MENU = { block = "buff", remove = true, windowOptions = true }
local TEXT_REGIONS = { "above", "inline", "below" }
local FONT = T.font.small
local STATUS = { ["icon-tl"] = true, ["icon-tr"] = true, ["icon-bl"] = true, ["icon-br"] = true,
  ["icon-center"] = true, ["icon-bottom"] = true }
local slots = {}
for slot = 1, Config.Capacity("BuffWindow") do
  slots[slot] = { slot = slot, empty = true, id = "Buff" .. (slot - 1), hit = "##Buff" .. (slot - 1),
    label = tostring(slot), badge = "#" .. slot }
end

local function clamp(n, lo, hi) return math.max(lo, math.min(n, hi)) end
local function round(n) return math.floor(n + 0.5) end
local function offset(c, key, s)
  return (c[key .. "X"] or 0) * s, (c[key .. "Y"] or 0) * s
end

local colors = {}
local colorCount = 0
local function tint(value, fallback)
  if type(value) == "table" then return value end
  if type(value) ~= "string" then return fallback end
  local cached = colors[value]
  if cached then return cached end
  local rgb = value:match("^#(%x%x%x%x%x%x)$")
  if not rgb then return fallback end
  local n = tonumber(rgb, 16)
  local color = { ((n >> 16) & 255) / 255, ((n >> 8) & 255) / 255, (n & 255) / 255, 1 }
  if colorCount >= 128 then colors, colorCount = {}, 0 end
  colors[value] = color
  colorCount = colorCount + 1
  return color
end

local function fill(x, y, w, h, color, alpha, radius)
  local r, g, b, a = T.rgba(color, alpha)
  if w > 0 and h > 0 and a > 0 then ui.DrawRectFilled(x, y, x + w, y + h, r, g, b, a, radius) end
end

local function lineBox(x, y, w, h, color, alpha, radius, width)
  local r, g, b, a = T.rgba(color, alpha)
  if w > 0 and h > 0 and a > 0 then ui.DrawRect(x, y, x + w, y + h, r, g, b, a, radius, width) end
end

local function isTimed(b) return b and b.ms and b.ms >= 0 and b.ms < 100 * 3600000 end

local function duration(b, c, onIcon, durations)
  if not isTimed(b) then return c.permanent and b and "∞" or "" end
  local format = c.timerFormat
  if format == "short" and not (c.legacy or (onIcon and c.iconSize < 42)) then format = "long" end
  local seconds = math.floor(b.ms / 1000)
  local mode = durations[format]
  local cached = mode[b.slot]
  if cached and cached.seconds == seconds then return cached.text end
  if not cached then cached = {}; mode[b.slot] = cached end
  cached.seconds = seconds
  local h, m, s = seconds // 3600, (seconds // 60) % 60, seconds % 60
  if format == "clock" then
    cached.text = h > 0 and string.format("%d:%02d:%02d", h, m, s) or string.format("%d:%02d", m, s)
  elseif format == "seconds" then cached.text = seconds .. "s"
  elseif format == "short" then cached.text = T.Duration(b.ms)
  else cached.text = T.LongDuration(b.ms)
  end
  return cached.text
end

-- The existing EQ font atlas supplies the glyphs, and the explicit size follows each element's settings.
-- The Font Size option: an element's own text size is real pixels (ui.DrawText), so it is multiplied here.
local function textScale() return ui.GetIO().textScale or 1 end

local function textSize(text, px, fixed)
  local w, h = ui.CalcTextSize(text)
  if fixed then w = ui.CalcTextSize("0") * #text end
  return w * px / math.max(1, h)
end

local function fitText(text, width, px, fixed)
  if text == "" or width <= 0 then return "" end
  if textSize(text, px, fixed) <= width then return text end
  if textSize("...", px, false) > width then return "" end
  local _, baseHeight = ui.CalcTextSize("Ag")
  if fixed then
    local cells = math.floor(width / math.max(1, textSize("0", px, true)))
    return text:sub(1, math.max(0, cells - 3)) .. "..."
  end
  return T.Fit(text, width * math.max(1, baseHeight) / px, FONT)
end

-- A fitted long label needs several temporary strings. Keep the last result for each slot and text element.
local function fitCell(d, slot, role, text, width, px, fixed)
  -- The dots can make a fitted string two bytes longer than its source. Lua interns strings up to 40 bytes.
  if #text <= 38 then return fitText(text, width, px, fixed) end
  local cached = d.fitted[slot]
  if not cached then cached = {}; d.fitted[slot] = cached end
  local fit = cached[role]
  if not fit then fit = {}; cached[role] = fit end
  if fit.source ~= text or fit.width ~= width or fit.px ~= px or fit.fixed ~= fixed
      or fit.fontHeight ~= d.fontHeight or fit.uiScale ~= d.uiScale or fit.fontRevision ~= d.fontRevision then
    fit.value = fitText(text, width, px, fixed)
    fit.source, fit.width, fit.px, fit.fixed = text, width, px, fixed
    fit.fontHeight, fit.uiScale, fit.fontRevision = d.fontHeight, d.uiScale, d.fontRevision
  end
  return fit.value
end

local function textGlyph(x, y, text, px, r, g, b, a, sr, sg, sb, sa)
  local gx, gy = round(x), round(y)
  if sr then ui.DrawText(gx + 1, gy + 1, sr, sg, sb, sa, text, px) end
  ui.DrawText(gx, gy, r, g, b, a, text, px)
end

local function textAt(x, y, text, color, px, alpha, align, fixed, shadow)
  if text == "" then return end
  local w = textSize(text, px, fixed)
  if align == "center" then x = x - w / 2 elseif align == "right" then x = x - w end
  local r, g, b, a = T.rgba(color, alpha)
  local sr, sg, sb, sa
  if shadow then sr, sg, sb, sa = T.rgba(C.textShadow, alpha) end
  if fixed then
    local advance = textSize("0", px, true)
    for i = 1, #text do
      textGlyph(x + (i - 1) * advance, y, text:sub(i, i), px, r, g, b, a, sr, sg, sb, sa)
    end
  else
    textGlyph(x, y, text, px, r, g, b, a, sr, sg, sb, sa)
  end
end

local live, liveWithPresentation = {}, {}
-- The tray is hidden: its next read starts its records' durations afresh (tray.LiveItems' consecutive).
local function forgetLive(window)
  if live[window] then live[window].frame = nil end
  if liveWithPresentation[window] then liveWithPresentation[window].frame = nil end
end
function tray.LiveItems(window, modernCounters)
  local frame = ui.MemoFrame()
  local sources = modernCounters and liveWithPresentation or live
  local otherSources = modernCounters and live or liveWithPresentation
  local source = sources[window]
  if source and source.frame == frame then return source.items end
  if not source then
    source = { records = {}, items = {} }
    sources[window] = source
  end
  -- After a period without reads, the same spell may be a new application in the same slot. A cached HUD keeps the
  -- tray between its timed redraws, so the last read may be frames back: still consecutive unless the tray was hidden
  -- since (forgetLive, from its showOverride, which runs on every live draw).
  local consecutive = source.frame ~= nil
  local stateRev = ui.StateRevision and ui.StateRevision() or 0 -- (the decals read again after it moves)
  local other = otherSources[window]
  local sameFrame = other and other.frame == frame and other.records
  local items, count = source.items, 0
  for slot = 1, Config.Capacity(window) do
    local id = slots[slot].id
    local b = source.records[slot]
    local prior = sameFrame and sameFrame[slot]
    local priorName = (prior and prior.spell and prior.name) or (b and b.name)
    local spell, ms, name, good, fade, counter, cr, cg, cb, limit, _, _, _, totalMs, counterType =
      API.buffs.Slot(window, id, true, false, modernCounters == true, priorName)
    if spell then
      if not b then
        b = { slot = slot, id = id, tint = {} }
        source.records[slot] = b
      end
      -- Both presentations use the same decal. Each still reads its own counters and duration.
      -- Read once per spell in the slot (and again after ui.Invalidate, a setting or an action: ui.StateRevision):
      -- the decal changes only with the spell, and hs.ChildArt counts as moving with the player (another window's art
      -- turns with it), which would draw the tray on every step.
      if b.artSpell == spell and b.artRev == stateRev then -- (as read)
      elseif prior and prior.spell == spell and prior.artRev == stateRev then
        b.tex, b.u0, b.v0, b.u1, b.v1 = prior.tex, prior.u0, prior.v0, prior.u1, prior.v1
        b.artSpell, b.artRev = spell, stateRev
      else
        local tex, u0, v0, u1, v1 = API.windows.ChildArt(window, id, "decal")
        b.tex, b.u0, b.v0, b.u1, b.v1 = type(tex) == "userdata" and tex or nil, u0, v0, u1, v1
        b.artSpell, b.artRev = spell, stateRev
      end
      -- Server corrections and differing duration bonuses can outlast a locally calculated spell duration.
      b.totalMs = math.max(consecutive and b.spell == spell and b.totalMs or 0, ms or 0, totalMs or 0)
      b.spell, b.ms, b.name, b.good, b.fade = spell, ms, name or "", good, fade or 1
      b.counter, b.counterType, b.limit = counter, counterType, limit
      if counter and cr then
        local color = b.tint
        color[1], color[2], color[3], color[4] = cr, cg, cb, 1
        b.counterColor = color
      else b.counterColor = nil end
      count = count + 1
      items[count] = b
    elseif b then
      b.spell = nil
    end
  end
  for i = #items, count + 1, -1 do items[i] = nil end
  source.frame = frame
  return items
end

local function iconArt(b)
  if b.tex then return b.tex, b.u0, b.v0, b.u1, b.v1 end
  local index = b.iconIndex or b.iconId
  if index ~= nil then return API.spells.Icon(index) end
  return nil
end

local function bySlot(a, b) return a.slot < b.slot end
local order = {
  slot = bySlot,
  expiry = function(a, b)
    local aa, bb = isTimed(a) and a.ms or math.huge, isTimed(b) and b.ms or math.huge
    if aa ~= bb then return aa < bb end
    return bySlot(a, b)
  end,
  name = function(a, b)
    if a.name ~= b.name then return a.name < b.name end
    return bySlot(a, b)
  end,
  detrimental = function(a, b)
    if a.good ~= b.good then return not a.good end
    return bySlot(a, b)
  end,
  hits = function(a, b)
    local aa, bb = tonumber(a.limit) or 0, tonumber(b.limit) or 0
    if aa ~= bb then return aa > bb end
    return bySlot(a, b)
  end,
}

local function sorted(window, cfg, items, rows, occupied)
  if Config.ShowsEmptySlots(cfg) then
    local last = 0
    for _, buff in ipairs(items) do
      occupied[buff.slot] = buff
      last = math.max(last, buff.slot)
    end
    local displayed = cfg.legacy and last or cfg.maxVisibleSlots or Config.Capacity(window)
    -- Reserve room for active effects, even those in slots above the chosen limit.
    local blanks, visible = displayed - #items, 0
    for slot = 1, math.max(displayed, last) do
      local buff = occupied[slot]
      if buff then
        visible = visible + 1
        rows[visible], occupied[slot] = buff, nil
      elseif blanks > 0 then
        visible = visible + 1
        rows[visible], blanks = slots[slot], blanks - 1
      end
    end
    for i = #rows, visible + 1, -1 do rows[i] = nil end
    return #items
  end
  local n = 0
  for _, buff in ipairs(items) do
    if (cfg.filter == "all" or (cfg.filter == "beneficial" and buff.good)
        or (cfg.filter == "detrimental" and not buff.good)) and (not cfg.hidePermanent or isTimed(buff)) then
      n = n + 1
      rows[n] = buff
    end
  end
  for i = #rows, n + 1, -1 do rows[i] = nil end
  table.sort(rows, order[cfg.sort] or bySlot)
  return n
end

local function timerPlace(c)
  return c.timer == "overlay" and c.timerOverlay or (c.timer ~= "off" and c.timerOutside or nil)
end

local function reserve(heights, at, size)
  if at and not STATUS[at] and at ~= "leading" and at ~= "trailing" then
    heights[at] = math.max(heights[at] or 0, size + 2)
  end
end

local function lineHeights(c, heights)
  heights.above, heights.inline, heights.below = 0, 0, 0
  if c.names then reserve(heights, c.namePlace, c.nameSize) end
  reserve(heights, timerPlace(c), c.timerSize)
  if c.slotNumbers then reserve(heights, c.slotPlace, c.slotSize + 2) end
  if c.cures then reserve(heights, c.curePlace, c.counterSize + 2) end
  if c.hits then reserve(heights, c.hitsPlace, c.counterSize + 2) end
  if c.statusSymbols then reserve(heights, c.symbolPlace, c.counterSize + 2) end
  return heights.above + heights.inline + heights.below
end

local function measure(window, c, rows, g, maxW, maxH, wrap, savedW, savedH)
  local namedRows = c.layout == "list" or c.layout == "bars"
  local list = namedRows or (c.legacy and c.names)
  local vertical = namedRows or c.layout == "rail"
  local p, gap = c.padding, c.gap
  local lineHeight = lineHeights(c, g.lineHeights)
  local hasIcon = c.showIcon ~= false
  local icon = hasIcon and c.iconSize or 0
  local gutter = c.slotNumbers and (c.slotPlace == "leading" or c.slotPlace == "trailing") and c.slotSize * 1.7 + 5 or 0
  local cellW = namedRows and math.max(c.width, icon + gutter + 25) or math.max(icon + gutter, c.names and 82 or 26)
  if c.legacy and c.names and not namedRows then cellW = math.max(170, icon + gutter + 112) end
  if namedRows and savedW and savedW > 0 then cellW = math.min(math.max(savedW - 2 * p, icon + 40), maxW) end
  local trackExtra = c.progress and c.trackPlace ~= "behind" and c.trackHeight + 2 or 0
  local cellH = (list and math.max(icon, lineHeight) or icon + lineHeight)
  if c.legacy and c.names then
    cellH = math.max(cellH, math.max(icon, namedRows and 16 or (c.timer == "off" and 26 or 38)) + 8)
  end
  if c.progress then
    if c.trackPlace == "behind" then cellH = math.max(cellH, c.trackHeight)
    else cellH = cellH + trackExtra end
  end
  cellH = math.max(12, cellH)
  local titleH = c.title and 25 or 0
  local countH = c.count and (not c.title or c.countPlace == "footer") and 15 or 0
  local count = math.max(1, #rows)
  local maxCols = math.max(1, math.floor((maxW - p * 2 + gap) / (cellW + gap)))
  local maxRows = math.max(1, math.floor((maxH - p * 2 - titleH - countH + gap) / (cellH + gap)))
  local columns, linesUsed
  if vertical then
    if c.layout == "rail" and savedH and savedH > 0 then
      maxRows = math.min(maxRows, math.max(1, (savedH - p * 2 - titleH - countH + gap) // (cellH + gap)))
    end
    linesUsed = math.min(count, maxRows)
    columns = math.min(math.ceil(count / linesUsed), maxCols)
  else
    local preferred = c.layout == "strip" and count or wrap
    if savedW and savedW > 0 then preferred = math.max(1, (savedW - p * 2 + gap) // (cellW + gap)) end
    columns = math.min(count, maxCols, math.max(preferred, math.ceil(count / maxRows)))
    linesUsed = math.min(math.ceil(count / columns), maxRows)
  end
  local w = math.max(1, columns * (cellW + gap) - gap + p * 2)
  local h = math.max(1, linesUsed * (cellH + gap) - gap + p * 2 + titleH + countH)
  if titleH > 0 or countH > 0 then w = math.max(w, c.count and 152 or 90) end
  g.width, g.height, g.list, g.vertical = w, h, list, vertical
  g.cellW, g.cellH, g.cols, g.rows = cellW, cellH, columns, linesUsed
  g.title, g.footer, g.lineHeight = titleH, countH, lineHeight
  g.icon, g.window, g.trackExtra = icon, window, trackExtra
  g.legacyRibbon = c.legacy and c.names and not vertical
end

local function placeX(x, right, align)
  if align == "center" then return (x + right) / 2 end
  return align == "right" and right or x
end

local function drawHeader(x, y, w, h, s, window, c, g, itemCount, interactive)
  local a = c.opacity / 100
  local text = tint(c.textColor, C.text)
  local fs = s * textScale()
  local label
  if c.count then
    label = c.countFormat == "tracked" and (itemCount .. " / " .. Config.Capacity(window) .. " tracked")
      or (itemCount .. " active")
  end
  if g.title > 0 and (not interactive or not hud.Unlocked()) then
    local titleH = g.title * s
    fill(x, y, w, titleH, C.title, a, 5 * s)
    local left, right = x + 7 * s, x + w - (interactive and 24 or 7) * s
    local dx, dy = offset(c, "title", s)
    local titleStart, titleEnd = left, right
    if c.count and g.footer == 0 then
      local sx, sy = offset(c, "count", s)
      local countW = textSize(label, 10 * fs, false)
      if c.countAlign == "left" then titleStart = left + countW + 7 * s
      elseif c.countAlign == "right" then titleEnd = right - countW - 7 * s end
      textAt(placeX(left, right, c.countAlign) + sx, y + (titleH - 10 * fs) / 2 + sy, label,
        C.muted, 10 * fs, a, c.countAlign, false, true)
    end
    local title = fitText(TITLES[window], math.max(0, titleEnd - titleStart), 13 * fs, false)
    textAt(placeX(titleStart, titleEnd, c.titleAlign) + dx, y + (titleH - 13 * fs) / 2 + dy,
      title, text, 13 * fs, a, c.titleAlign, false, true)
    if interactive then
      local bx, by = x + w - 22 * s, y + 2 * s
      local clicked = T.Hit("##tray-manager", bx, by, x + w - 2 * s, y + titleH - 2 * s, false)
      T.HoverFx(bx, by, x + w - 2 * s, y + titleH - 2 * s, s)
      textAt(bx + 10 * s, y + (titleH - 11 * fs) / 2 - s, "...", C.muted, 11 * fs, a, "center", false, true)
      if clicked and modern_buff_manager then modern_buff_manager.Open(window) end
    end
  end
  if g.footer > 0 then
    local dx, dy = offset(c, "count", s)
    local left, right = x + 7 * s, x + w - 7 * s
    textAt(placeX(left, right, c.countAlign) + dx, y + h - 13 * s + dy,
      label, C.muted, 10 * fs, a, c.countAlign, false, true)
  end
end

local function trackRect(c, s, x, y, w, h, contentX, contentW)
  local bx, bw = x, w
  if c.trackWidth == "content" then
    bx, bw = contentX, contentW
  elseif c.trackWidth == "custom" then
    bw = w * c.trackPercent / 100
    if c.trackAlign == "center" then bx = x + (w - bw) / 2
    elseif c.trackAlign == "right" then bx = x + w - bw end
  end
  local bh = c.trackHeight * s
  local by = c.trackPlace == "above" and y or c.trackPlace == "below" and y + h - bh or y + (h - bh) / 2
  local dx, dy = offset(c, "track", s)
  return bx + dx, by + dy, bw, bh
end

local function newDrawScratch()
  local d = { parts = {}, partPool = {}, leading = {}, trailing = {}, selected = {},
    icon = {}, panel = {}, ribbon = {}, sample = {}, templates = {}, fitted = {},
    durations = { short = {}, long = {}, seconds = {}, clock = {} } }
  d.trackToken = function(key)
    if key == "slot" then return slots[d.trackSlot].label end
    if key == "name" then return d.trackName end
    if key == "time" then return d.trackTime end
    return "{" .. key .. "}"
  end
  return d
end

local function templateText(b, c, d)
  local template = c.trackTemplate or ""
  local entry = d.templates[b.slot]
  if not entry then entry = {}; d.templates[b.slot] = entry end
  if entry.template ~= template then
    entry.template, entry.text = template, nil
    entry.usesName = template:find("{name}", 1, true) ~= nil
    entry.usesTime = template:find("{time}", 1, true) ~= nil
  end
  local name = entry.usesName and b.name
  local time = entry.usesTime and duration(b, c, false, d.durations)
  if entry.text == nil or entry.name ~= name or entry.time ~= time then
    d.trackSlot, d.trackName, d.trackTime = b.slot, name, time
    entry.text = (template:gsub("{(%a+)}", d.trackToken))
    entry.name, entry.time = name, time
  end
  return entry.text
end

local function drawTrack(b, c, s, x, y, w, h, leftInset, rightInset, fraction, color, d)
  if w <= 0 or h <= 0 then return end
  local alpha = c.opacity / 100
  local radius = math.min(c.trackRadius * s, w / 2, h / 2)
  local x0, y0, x1, y1 = x, y, x + w, y + h
  if c.trackDirection == "rtl" then x0 = x1 - w * fraction
  elseif c.trackDirection == "ttb" then y1 = y + h * fraction
  elseif c.trackDirection == "btt" then y0 = y1 - h * fraction
  else x1 = x + w * fraction end
  local empty = tint(c.trackEmpty, C.inset)
  fill(x, y, w, h, empty, alpha, radius)
  if fraction > 0 then
    ui.PushClipRect(x0, y0, x1, y1, true)
    fill(x, y, w, h, color, alpha, radius)
    ui.PopClipRect()
  end
  if c.trackText == "off" then return end
  local name, right, align = "", "", c.trackTextAlign
  if c.trackText == "split" then
    name, right, align = b.name, duration(b, c, false, d.durations), "left"
  elseif c.trackText == "name" then name = b.name
  elseif c.trackText == "time" then name = duration(b, c, false, d.durations)
  elseif c.trackText == "custom" then
    name = templateText(b, c, d)
  end
  local px = c.trackTextSize * s * textScale()
  local left = x + c.trackTextInset * s + leftInset
  local endX = x + w - c.trackTextInset * s - rightInset
  local rightWidth = right ~= "" and math.min(textSize(right, px, false) + 4 * s, (endX - left) / 2) or 0
  local mainEnd = endX - rightWidth
  if endX <= left then return end
  name = fitCell(d, b.slot, "trackName", name, mainEnd - left, px, false)
  right = fitCell(d, b.slot, "trackRight", right, rightWidth, px, false)
  local dx, dy = offset(c, "trackText", s)
  local ty = y + (h - px) / 2 + dy
  local nameX, rightX = placeX(left, mainEnd, align) + dx, endX + dx
  ui.PushClipRect(x, y, x + w, y + h, true)
  local textColor = tint(c.trackEmptyText, C.text)
  textAt(nameX, ty, name, textColor, px, alpha, align, false, false)
  textAt(rightX, ty, right, textColor, px, alpha, "right", false, false)
  -- Repaint identically placed glyphs inside the exact fill rectangle. The color boundary follows the fill
  -- even through a letter, independently of the direction and with no discontinuity at 0% or 100%.
  if c.trackDualContrast and fraction > 0 then
    ui.PushClipRect(x0, y0, x1, y1, true)
    textColor = tint(c.trackFilledText, C.window)
    textAt(nameX, ty, name, textColor, px, alpha, align, false, false)
    textAt(rightX, ty, right, textColor, px, alpha, "right", false, false)
    ui.PopClipRect()
  end
  ui.PopClipRect()
end

local function counterText(value, kind, config)
  if value == nil or value == "" then return "" end
  if config.legacy or config.counterLabel ~= "typed" then return tostring(value) end
  return kind and (kind .. " " .. value) or tostring(value)
end

local function addPart(d, at, key, text, px, color, background, fixed, backgroundAlpha)
  if not at or text == "" then return end
  local n = #d.parts + 1
  local part = d.partPool[n]
  if not part then part = {}; d.partPool[n] = part end
  part.at, part.key, part.value, part.size = at, key, text, px * textScale()
  part.color, part.bg, part.fixed, part.bgAlpha = color, background, fixed, backgroundAlpha or 0.94
  d.parts[n] = part
end

local function makeParts(b, c, warning, ring, d)
  local parts = d.parts
  for i = #parts, 1, -1 do parts[i] = nil end
  local badgeBg = tint(c.counterBackground, C.window)
  local legacy = c.legacy
  if c.slotNumbers then
    addPart(d, c.slotPlace, "slot", legacy and slots[b.slot].badge or slots[b.slot].label, c.slotSize,
      tint(c.slotColor, C.muted), tint(c.slotBackground, C.window))
  end
  if c.names then
    addPart(d, c.namePlace, "name", b.empty and "Empty slot" or b.name, c.nameSize, b.empty and C.faint or tint(c.textColor, C.text))
  end
  if not b.empty then
    local at = timerPlace(c)
    local timerColor = legacy and (isTimed(b) and b.ms < 60000 and C.gold or C.muted)
      or (warning and tint(c.warnColor, C.gold) or tint(c.timerColor, C.muted))
    if at then
      addPart(d, at, "timer", duration(b, c, c.timer == "overlay", d.durations), c.timerSize,
        timerColor, c.timer == "overlay" and C.window or nil, c.timerFont == "mono" and isTimed(b),
        c.timer == "overlay" and (c.timerBgOpacity or 50) / 100 or nil)
    end
    if c.cures then
      addPart(d, c.curePlace, "cure", counterText(b.counter, b.counterType, c),
        c.counterSize, legacy and b.counterColor or tint(c.counterColor, C.text), not legacy and badgeBg or nil)
    end
    if c.hits then
      addPart(d, c.hitsPlace, "hits", counterText(b.limit, "H", c),
        c.counterSize, legacy and C.gold or tint(c.counterColor, C.text), not legacy and badgeBg or nil, nil,
        (c.hitsBgOpacity or 50) / 100)
    end
    if c.statusSymbols then
      addPart(d, c.symbolPlace, "symbol", b.good and "+" or "-", c.counterSize, c.highlight and ring or C.text, badgeBg)
    end
  end
  return parts
end

local function partWidth(part, s)
  local w = textSize(part.value, part.size * s, part.fixed)
  w = w + (part.bg and 4 * s or 0)
  return part.key == "slot" and math.max(w, 16 * s) or w
end

local function partAt(part, c, s, x, y, maxW, align, d, slot)
  local dx, dy = offset(c, part.key, s)
  local a, px = c.opacity / 100, part.size * s
  local value = fitCell(d, slot, part.fitKey or part.key, part.value, maxW - (part.bg and 4 * s or 0), px, part.fixed)
  if value == "" then return end
  local bw = math.min(maxW, partWidth(part, s))
  if align == "center" then x = x - bw / 2 elseif align == "right" then x = x - bw end
  x, y = x + dx, y + dy
  -- an on-icon timer's box at the manager's "Icon timer background opacity"; under half, the text keeps its shadow
  if part.bg and part.bgAlpha > 0 then fill(x, y - s, bw, px + 2 * s, part.bg, part.bgAlpha * a, 3 * s) end
  local textX = part.bg and x + bw / 2 or placeX(x, x + bw, align)
  textAt(textX, y, value, part.color or C.text, px, a, part.bg and "center" or align, part.fixed,
    not part.bg or part.bgAlpha < 0.5)
end

local function drawLineParts(parts, position, c, s, x, right, y, height, centered, d, slot)
  local selected = d.selected
  local count, name, fixed = 0, nil, 0
  for _, part in ipairs(parts) do
    if part.at == position then
      if part.key == "name" then name = part
      else
        count = count + 1
        selected[count] = part
        fixed = fixed + partWidth(part, s) + 3 * s
      end
    end
  end
  for i = #selected, count + 1, -1 do selected[i] = nil end
  if not name and count == 0 then return end
  if name then
    local align = c.nameAlign == "auto" and (centered and "center" or "left") or c.nameAlign
    local nameEnd = math.max(x, right - fixed)
    partAt(name, c, s, placeX(x, nameEnd, align), y + (height - name.size * s) / 2, nameEnd - x, align, d, slot)
  end
  local side = name and math.max(x, right - fixed + 3 * s) or centered and math.max(x, (x + right - fixed) / 2) or x
  if #selected == 1 and not name and position == "inline" and not centered and selected[1].key == "timer" then
    local part = selected[1]
    partAt(part, c, s, right, y + (height - part.size * s) / 2, right - x, "right", d, slot)
    return
  end
  for _, part in ipairs(selected) do
    partAt(part, c, s, side, y + (height - part.size * s) / 2, math.max(0, right - side), "left", d, slot)
    side = side + partWidth(part, s) + 3 * s
  end
end

local function drawLegacyRibbon(parts, c, s, x, y, w, h, d, slot)
  local name, timer
  for _, part in ipairs(parts) do
    if part.key == "name" then name = part elseif part.key == "timer" then timer = part end
  end
  if not name then return end
  local labels = d.ribbon[slot]
  if not labels then
    labels = { first = {key = "name", fitKey = "ribbonFirst"}, second = {key = "name", fitKey = "ribbonSecond"} }
    d.ribbon[slot] = labels
  end
  local size = name.size * s
  if labels.source ~= name.value or labels.width ~= w or labels.size ~= size
      or labels.fontHeight ~= d.fontHeight or labels.uiScale ~= d.uiScale or labels.fontRevision ~= d.fontRevision then
    local first, second = name.value, nil
    if textSize(first, size, false) > w then
      local split
      for space in first:gmatch("() +") do
        if textSize(first:sub(1, space - 1), size, false) > w then break end
        split = space
      end
      if split then first, second = first:sub(1, split - 1), first:sub(split + 1):match("^%s*(.*)") end
    end
    labels.first.value, labels.second.value = first, second
    labels.source, labels.width, labels.size = name.value, w, size
    labels.fontHeight, labels.uiScale, labels.fontRevision = d.fontHeight, d.uiScale, d.fontRevision
  end
  local first, second = labels.first, labels.second
  local height = (second.value and 2 or 1) * (name.size + 1) + (timer and timer.size + 1 or 0)
  local top = y + (h - height * s) / 2
  first.size, first.color = name.size, name.color
  partAt(first, c, s, x, top, w, "left", d, slot)
  top = top + (name.size + 1) * s
  if second.value then
    second.size, second.color = name.size, name.color
    partAt(second, c, s, x, top, w, "left", d, slot)
    top = top + (name.size + 1) * s
  end
  if timer then partAt(timer, c, s, x, top, w, "left", d, slot) end
end

local function sideParts(parts, at, s, list)
  local count, w = 0, 0
  for _, part in ipairs(parts) do
    if part.at == at then
      count = count + 1
      list[count] = part
      w = w + partWidth(part, s) + 3 * s
    end
  end
  for i = #list, count + 1, -1 do list[i] = nil end
  return w
end

local function drawSides(parts, c, s, x, y, h, d, slot)
  for _, part in ipairs(parts) do
    local w = partWidth(part, s)
    partAt(part, c, s, x, y + (h - part.size * s) / 2, w, "left", d, slot)
    x = x + w + 3 * s
  end
end

local function drawIcon(b, parts, c, s, x, y, icon, warning, ring, d)
  if icon <= 0 then return end
  local r, a = c.iconRadius * s, c.opacity / 100
  local dx, dy = offset(c, "icon", s)
  x, y = x + dx, y + dy
  if b.empty then
    lineBox(x, y, icon, icon, C.borderHi, a, r, s)
  else
    local tex, u0, v0, u1, v1 = iconArt(b)
    -- CBuffWindow::OnProcessFrame's fade under 19 s (hs.BuffSlot's fade, 1 for a bard's own short song), in every
    -- layout: a draft or preset changes the tray's looks, not this RoF2 cue
    local faded = a * (0.2 + 0.8 * (b.fade or 1))
    local options = d.icon
    options.alpha, options.wellAlpha, options.radius = faded, a, c.iconRadius
    T.Icon(x, y, icon, s, tex, u0, v0, u1, v1, nil, options)
    if c.highlight then
      if c.statusStyle == "glow" then lineBox(x - s, y - s, icon + 2 * s, icon + 2 * s, ring, faded * 0.35, r + s, 3 * s) end
      if c.statusStyle == "tint" then fill(x + s, y + s, icon - 2 * s, icon - 2 * s, ring, faded * 0.22, r) end
      lineBox(x, y, icon, icon, ring, faded, r, c.iconBorder * s)
    end
    if warning and (c.warning == "outline" or c.warning == "pulse") then
      local wr, wg, wb, wa = T.rgba(tint(c.warnColor, C.gold), a)
      if c.warning == "pulse" then wa = wa * (0.42 + 0.58 * (0.5 + math.sin(ui.GetTime() * 5) / 2)) end
      for d = 0, icon - s, 6 * s do
        local e = math.min(icon, d + 3 * s)
        ui.DrawLine(x + d, y - 2 * s, x + e, y - 2 * s, wr, wg, wb, wa, s)
        ui.DrawLine(x + d, y + icon + 2 * s, x + e, y + icon + 2 * s, wr, wg, wb, wa, s)
        ui.DrawLine(x - 2 * s, y + d, x - 2 * s, y + e, wr, wg, wb, wa, s)
        ui.DrawLine(x + icon + 2 * s, y + d, x + icon + 2 * s, y + e, wr, wg, wb, wa, s)
      end
    end
  end
  for _, part in ipairs(parts) do
    local at = part.at
    if STATUS[at] then
      local px, py, align = x, y, "left"
      if at == "icon-tr" or at == "icon-br" then px, align = x + icon, "right" end
      if at == "icon-bl" or at == "icon-br" or at == "icon-bottom" then py = y + icon - part.size * s end
      if at == "icon-center" or at == "icon-bottom" then px, align = x + icon / 2, "center" end
      if at == "icon-center" then py = y + (icon - part.size * s) / 2 end
      partAt(part, c, s, px, py, icon, align, d, b.slot)
    end
  end
end

-- QoL Buff Slot Details: the hovered buff's effect slot lines under its tooltip (hs.SpellSlotLines, coloured as
-- Spell Info's). The text comes only when it changed (a new spell, level or colour) and is parsed once then; a frame
-- on the same buff asks for one number and draws the kept pieces (stml.DrawLine keeps their wrap). nil: the option
-- is off or the server turns it off. At most SLOT_LINES_MAX spells are kept; past that the cache starts again.
local SLOT_LINES_MAX = 32
local slotLines, slotLinesCount = {}, 0
local function drawSlotLines(spell, s)
  local entry = slotLines[spell]
  local rev, text = API.spells.SlotLines(spell, entry and entry.rev)
  if not rev then return end
  if text then
    if not entry then
      if slotLinesCount >= SLOT_LINES_MAX then slotLines, slotLinesCount = {}, 0 end
      entry = {}
      slotLines[spell] = entry
      slotLinesCount = slotLinesCount + 1
    end
    entry.rev, entry.lines = rev, stml.Lines(text)
  end
  local lines = entry and entry.lines
  if not lines or #lines == 0 then return end
  ui.Separator()
  local fw, fh = ui.CalcTextSize("Wg il") -- (the font, for the kept wraps)
  local key, width = fw * 4096 + fh, 380 * s
  for i = 1, #lines do stml.DrawLine(lines[i], width, nil, key) end
end

local function drawCell(b, c, g, x, y, w, h, s, sampleFill, interactive, d)
  if b.empty and c.legacy and c.layout == "grid" and not c.names and not c.slotNumbers then return end
  local timed = not b.empty and isTimed(b)
  local fraction = timed and clamp(b.ms / math.max(1, b.totalMs or b.ms), 0, 1) or 1
  if timed and sampleFill ~= nil then
    fraction = clamp(sampleFill, 0, 100) / 100
    local sample = d.sample
    for key in pairs(sample) do sample[key] = nil end
    for key, value in pairs(b) do sample[key] = value end
    sample.ms = math.floor(math.max(0, b.totalMs or b.ms) * fraction)
    b = sample
  end
  local expiringSoon = timed and b.ms <= c.warnAt * 1000
  local warning = c.warning ~= "off" and expiringSoon
  local ring = b.good and (c.legacy and C.good or tint(c.good, C.good)) or (c.legacy and C.bad or tint(c.bad, C.bad))
  local parts = makeParts(b, c, warning, ring, d)
  local leftW = sideParts(parts, "leading", s, d.leading)
  local rightW = sideParts(parts, "trailing", s, d.trailing)
  local icon, endIcon = g.icon * s, c.iconOrder == "end"
  local includeTrack = c.progress and not b.empty and (timed or c.trackPermanent)
  local reserve = (c.trackPlace == "above" or c.trackPlace == "below") and g.trackExtra * s or 0
  local contentY, contentH = y + (c.trackPlace == "above" and reserve or 0), h - reserve
  local rowX, rowW = x + leftW, math.max(0, w - leftW - rightW)
  local iconGap = icon > 0 and 5 * s or 0
  local iconX = g.list and (endIcon and rowX + rowW - icon or rowX) or rowX + (rowW - icon) / 2
  local iconY = g.list and contentY + (contentH - icon) / 2
    or (endIcon and contentY + contentH - icon or contentY)
  local contentX = g.list and (endIcon and rowX or rowX + icon + iconGap) or rowX
  local contentW = math.max(0, g.list and rowW - icon - iconGap or rowW)
  local fillX, fillY, fillW, fillH, trackColor
  local behind = c.trackPlace == "behind"
  if includeTrack then
    fillX, fillY, fillW, fillH = trackRect(c, s, x, y, w, h, contentX, contentW)
    trackColor = c.trackFillSource == "status" and ring or tint(c.trackFill, C.accent)
    if c.trackWarn and expiringSoon then trackColor = tint(c.warnColor, C.gold) end
    if behind then
      local under = g.list and c.trackWidth == "row"
      drawTrack(b, c, s, fillX, fillY, fillW, fillH,
        under and leftW + (endIcon and 0 or icon + iconGap) or 0,
        under and rightW + (endIcon and icon + iconGap or 0) or 0, fraction, trackColor, d)
    end
  end
  drawSides(d.leading, c, s, x, g.list and contentY or iconY, g.list and contentH or icon, d, b.slot)
  drawSides(d.trailing, c, s, x + w - rightW, g.list and contentY or iconY, g.list and contentH or icon, d, b.slot)
  drawIcon(b, parts, c, s, iconX, iconY, icon, warning, ring, d)
  if g.legacyRibbon then
    drawLegacyRibbon(parts, c, s, contentX, contentY, contentW - 5 * s, contentH, d, b.slot)
  else
    local textY = g.list and contentY + (contentH - g.lineHeight * s) / 2
      or (endIcon and contentY or contentY + icon)
    for _, region in ipairs(TEXT_REGIONS) do
      local lh = (g.lineHeights[region] or 0) * s
      if lh > 0 then
        drawLineParts(parts, region, c, s, contentX, contentX + contentW, textY, lh, not g.list, d, b.slot)
        textY = textY + lh
      end
    end
  end
  if includeTrack and not behind then
    drawTrack(b, c, s, fillX, fillY, fillW, fillH, 0, 0, fraction, trackColor, d)
  end
  if interactive and not b.empty then
    T.Hit(slots[b.slot].hit, x, y, x + w, y + h, false)
    if g.list or icon == 0 then T.HoverFx(x, y, x + w, y + h, s)
    else T.HoverFx(iconX, iconY, iconX + icon, iconY + icon, s) end
    if c.tooltips and ui.IsItemHovered() then
      ui.BeginTooltip()
      local name = b.name
      if c.tooltipSlot then
        if d.tooltipSlot ~= b.slot or d.tooltipName ~= name then
          d.tooltipSlot, d.tooltipName = b.slot, name
          d.tooltipTitle = name .. " - Slot " .. b.slot
        end
        name = d.tooltipTitle
      end
      ui.TextColored(ring[1], ring[2], ring[3], 1, name)
      ui.TextDisabled(T.LongDuration(b.ms))
      if b.spell then drawSlotLines(b.spell, s) end
      ui.TextDisabled(buffmenu.Hint(MENU))
      ui.EndTooltip()
    end
    if ui.IsItemClicked(ui.Mouse.Left) and ui.GetIO().alt then
      buffmenu.Inspect(b)
    elseif ui.IsItemClicked(ui.Mouse.Right) and not ui.GetIO().alt then
      buffmenu.Open(g.window, b, MENU)
      T.TakeRightClick()
    end
  end
end

local function draw(window, configuration, items, count, x, y, w, h, s, g, sampleFill, interactive, d)
  local c, gap = configuration, configuration.gap
  if c.background then
    local radius = c.radius * s
    local alpha = c.opacity / 100 * c.bgOpacity / 100
    if c.bgColor then
      fill(x + s, y + 3 * s, w, h + s, C.shadow, 0.8 * alpha, radius + 2 * s)
      fill(x, y, w, h, tint(c.bgColor, C.panel), alpha, radius)
      lineBox(x, y, w, h, tint(c.borderColor, C.border), c.opacity / 100, radius, s)
    else
      d.panel.radius, d.panel.alpha = c.radius, alpha
      T.Panel(x, y, x + w, y + h, s, d.panel)
      if c.borderColor then lineBox(x, y, w, h, tint(c.borderColor, C.border), c.opacity / 100, radius, s) end
    end
  end
  ui.PushFont(FONT)
  local _, fontHeight = ui.CalcTextSize("Ag")
  local io = ui.GetIO()
  d.fontHeight, d.uiScale, d.fontRevision = fontHeight, io.uiScale, io.fontRevision
  drawHeader(x, y, w, h, s, window, c, g, count, interactive)
  local limit = math.min(#items, g.cols * g.rows)
  local reverse = c.direction == "reverse"
  for i = 1, limit do
    local index = i - 1
    local col, row
    if g.vertical then col, row = index // g.rows, index % g.rows
    else col, row = index % g.cols, index // g.cols end
    local leftStart = x + (c.padding + col * (g.cellW + gap)) * s
    local rightStart = x + w - (c.padding + (col + 1) * g.cellW + col * gap) * s
    local cx = reverse and rightStart or leftStart
    local cy = y + (c.padding + g.title + row * (g.cellH + gap)) * s
    local sourceIndex = g.vertical and reverse and not c.legacy and (limit - i + 1) or i
    drawCell(items[sourceIndex], c, g, cx, cy, g.cellW * s, g.cellH * s, s, sampleFill, interactive, d)
  end
  ui.PopFont()
end

-- Returns the drawn rectangle so the manager can drag and align the very same tray in its Arrange canvas.
local previews = {}
function tray.Preview(window, config, items, x, y, width, height, sampleFill, opts)
  opts = opts or T.NO_OPTS
  local preview = previews[window]
  if not preview then
    preview = { config = {}, rows = {}, occupied = {}, geometry = { lineHeights = {} }, draw = newDrawScratch() }
    preview.fits = setmetatable({}, {__mode = "k"})
    preview.defaultFit = {}
    previews[window] = preview
  end
  local c = Config.Normalize(window, config, preview.config)
  local rows, g = preview.rows, preview.geometry
  sorted(window, c, items, rows, preview.occupied)
  if opts.limit then for i = #rows, opts.limit + 1, -1 do rows[i] = nil end end
  measure(window, c, rows, g, c.layout == "strip" and 4000 or 1100, 2000, c.wrap)
  local limit = opts.scale or (ui.GetIO().uiScale or 1)
  local s = math.min(limit, width / g.width, height / g.height)
  if s <= 0 then return x, y, 0, 0 end
  local w, h = g.width * s, g.height * s
  if opts.align == "right" then x = x + width - w elseif opts.align ~= "left" then x = x + (width - w) / 2 end
  if opts.valign == "bottom" then y = y + height - h elseif opts.valign ~= "top" then y = y + (height - h) / 2 end
  local fit = config and preview.fits[config] or nil
  if config and not fit then fit = {}; preview.fits[config] = fit end
  preview.draw.fitted = fit or preview.defaultFit
  draw(window, c, rows, #items, x, y, w, h, s, g, sampleFill, false, preview.draw)
  return x, y, w, h
end

function tray.Register(name, window)
  local win = { frameMenu = true, panel = false, bodyOnlySize = true }
  local items, occupied, geometry, drawing = {}, {}, { lineHeights = {} }, newDrawScratch()
  local priorSpells
  local resizeMinimum, context = {12, 10}, {}
  local c, count, total, demo, custom
  local frame = -1
  local sizeKey, perRowKey, lockKey = "hud.size." .. window, "hud.perRow." .. window, "hud.lock." .. window
  local oldW, oldH
  local demoConfig
  local movedX, movedY -- a fixed-anchor tray's offsets while it is dragged, saved once the mouse is let go
  local function collect()
    local now = ui.MemoFrame()
    if now == frame then return end
    frame = now
    local scale = hud.WindowScale(window)
    local list = demo and Config.Sample(window, "mixed") or tray.LiveItems(window, custom)
    count = sorted(window, c, list, items, occupied)
    -- Compare filtered slots, never display order. Sorting by hits or expiry can reorder the same spells.
    win.idleFade, win.fadeOff, win.fadeChanged = Fade.resolve(c), c.fadeMode == "Off", false
    if win.idleFade and win.idleFade.fadeChange then
      priorSpells = priorSpells or {}
      for _, b in ipairs(items) do occupied[b.slot] = b.spell end
      for slot = 1, Config.Capacity(window) do
        if priorSpells[slot] ~= occupied[slot] then win.fadeChanged = true end
        priorSpells[slot], occupied[slot] = occupied[slot], nil
      end
    end
    total = #list
    local io = ui.GetIO()
    local wrap = c.wrap
    if c.legacy and not tonumber(ui.GetSetting(perRowKey)) then
      local room = hud.Layout().trayRoom
      if room then wrap = math.max(1, math.min(wrap, (room / scale - c.padding * 2 + c.gap) // (c.iconSize + c.gap))) end
    end
    local saved = ui.GetSetting(sizeKey) or ""
    local sw, sh = saved:match("^(%d+),(%d+)$")
    oldW, oldH = tonumber(sw) or 0, tonumber(sh) or 0
    local maxW, maxH = math.max(1, io.width / scale), math.max(1, io.height / scale)
    measure(window, c, items, geometry, maxW, maxH, wrap, c.legacy and oldW, c.legacy and oldH)
  end
  local function resizing()
    win.resizable = c.allowResize and resizeMinimum or nil
    win.resizeEdge = c.layout == "rail" and "bottom" or "left"
  end
  local function save(changes)
    for key, value in pairs(c) do
      if changes[key] == nil then changes[key] = value end
    end
    Config.Write(window, changes)
  end
  local function openManager()
    if modern_buff_manager then modern_buff_manager.Open(window) else hud.OpenFrameMenu() end
  end
  function win.size()
    collect()
    return geometry.width, geometry.height
  end
  function win.showOverride(shown, arranging)
    demo = T.Setting("test.buffManager.demo") == "hud"
    if demo then
      demoConfig = demoConfig or Config.Preset(window, window == "BuffWindow" and "Numbered Spell List" or "Full-Width Countdown")
      c, custom = demoConfig, false
      resizing()
      return true
    end
    if movedX and not ui.IsMouseDown(ui.Mouse.Left) then
      local x, y = movedX, movedY
      movedX, movedY = nil, nil
      if c then save({offsetX = x, offsetY = y}) end
    end
    if not shown then forgetLive(window); return false end
    c, custom = Config.Live(window)
    resizing()
    if arranging then return true end
    local ctx = c.combatOnly and API.hotbars.Context(context)
    local show = c.show and not (ctx and not ctx.combat)
    if not show then forgetLive(window) end
    return show
  end
  function win.hideWhen()
    if not c.hideEmpty then return false end
    collect()
    return count == 0
  end
  function win.locked()
    return T.Setting("hud.locked") == "1" or win.localLock()
  end
  function win.localLock()
    return c.legacy and T.Setting(lockKey) == "1" or not c.legacy and c.locked
  end
  function win.setLocalLock(locked)
    if demo then return end
    if c.legacy then ui.SetSetting(lockKey, locked)
    else save({locked = locked}) end
  end
  function win.position(x, y, W, H, w, h)
    if c.anchor == "auto" then return x, y end
    local scale = ui.GetIO().uiScale or 1
    local px, py = (movedX or c.offsetX) * scale, (movedY or c.offsetY) * scale
    return c.anchor:find("right", 1, true) and W - w - px or px,
      c.anchor:find("bottom", 1, true) and H - h - py or py
  end
  function win.onMove(x, y, W, H, w, h)
    if c.anchor == "auto" then return false end
    if demo then return true end
    local scale = ui.GetIO().uiScale or 1
    local offsetX = round((c.anchor:find("right", 1, true) and (W - w - x) or x) / scale)
    local offsetY = round((c.anchor:find("bottom", 1, true) and (H - h - y) or y) / scale)
    movedX, movedY = offsetX, offsetY
    return true
  end
  function win.onResetPosition()
    if not demo and c.anchor ~= "auto" then
      save({anchor = "auto", offsetX = 0, offsetY = 0})
    end
  end
  function win.onResize(width, height)
    if demo then return end
    collect()
    if c.legacy then
      if win.resizeEdge == "bottom" then oldH = round(height) else oldW = round(width) end
      ui.SetSetting(sizeKey, string.format("%d,%d", oldW, oldH))
      return
    end
    if geometry.list then
      save({width = round(width - c.padding * 2)})
    elseif c.layout == "grid" then
      save({wrap = clamp(math.floor((width - c.padding * 2 + c.gap) / (geometry.cellW + c.gap)), 1, 20)})
    else
      local extent = c.layout == "rail" and height or width
      local span = c.layout == "rail" and geometry.height or geometry.width
      local cells = c.layout == "rail" and geometry.rows or geometry.cols
      save({iconSize = round(c.iconSize + (extent - span) / math.max(1, cells))})
    end
  end
  function win.menu()
    if ui.MenuItem("Buff & Song Bar Manager") then openManager() end
  end
  local function body(x, y, w, h, s)
    collect()
    local simulated = demo and tonumber(T.Setting("test.buffManager.fill")) or nil
    draw(window, c, items, total, x, y, w, h, s, geometry, simulated, not demo, drawing)
    if not demo and buffmenu.Draw(window) then openManager() end
  end
  ui.window(name, function()
    if API.session.InGame() or T.Setting("test.buffManager.demo") == "hud" then
      hud.Window(window, name, win, body)
    end
  end)
end

modern_buff_tray = tray
return tray
