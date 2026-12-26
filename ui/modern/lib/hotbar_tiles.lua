-- The same hotbutton art, labels and page controls serve the Modern HUD and the manager's live preview.
local API = hs.UI
local T = dofile("lib/theme.lua")
local L = dofile("lib/hotbar_layout.lua")
local actions = dofile("lib/hotbar_manager_actions.lua")
local C = T.color
local M = {}
local BUTTONS = 12
local ids, hits = {}, {}
local noShadow = { 0, 0, 0, 0 }
local noStyles, previewPanel = {}, { radius = 5 }
local previewTiles = {}
local COLOR_LIMIT = 128
local colorCache, colorOrder, nextColor = {}, {}, 1

for i = 1, BUTTONS do
  ids[i], hits[i] = "HB_Button" .. i, "##HB_Button" .. i
end

M.ids, M.hits = ids, hits

function M.new()
  local tiles = {}
  for i = 1, BUTTONS do
    local tile = L.slotRecord()
    tile.wrap, tile.color = {}, { 0, 0, 0, 1 }
    tiles[i] = tile
  end
  return tiles
end

local function wrapLabel(wrap, page, label, width)
  local cache = wrap[page]
  if not cache then
    cache = { lines = {} }
    wrap[page] = cache
  end
  local full = T.TextSize(label, T.font.tiny)
  local fontRevision = ui.GetIO().fontRevision
  if cache.label == label and cache.width == width and cache.full == full and cache.fontRevision == fontRevision then
    return cache.lines, cache.count, cache.height
  end
  local lines, count, line = cache.lines, 0, ""
  local first, last = label:find("%S+")
  while first do
    local word = label:sub(first, last)
    local joined = line == "" and word or line .. " " .. word
    if T.TextSize(joined, T.font.tiny) > width and line ~= "" then
      count = count + 1
      lines[count], line = line, word
    else
      line = joined
    end
    first, last = label:find("%S+", last + 1)
  end
  if line ~= "" then count = count + 1; lines[count] = line end
  for i = count + 1, #lines do lines[i] = nil end
  local _, height = T.TextSize("Ag", T.font.tiny)
  cache.label, cache.width, cache.full, cache.count, cache.height = label, width, full, count, height
  cache.fontRevision = fontRevision
  return lines, count, height
end

local function keyLegend(key)
  return (key:gsub("Shift%+", "S+"):gsub("Ctrl%+", "C+"):gsub("Alt%+", "A+"))
end

local function textColor(hex, default)
  if not hex or hex == "" then return default end
  local rgb = colorCache[hex]
  if rgb then return rgb end
  local value = #hex == 7 and tonumber(hex:sub(2), 16)
  if not value then return default end
  rgb = { ((value >> 16) & 255) / 255, ((value >> 8) & 255) / 255, (value & 255) / 255, 1 }
  local oldest = colorOrder[nextColor]
  if oldest then colorCache[oldest] = nil end
  colorOrder[nextColor], colorCache[hex] = hex, rgb
  nextColor = nextColor % COLOR_LIMIT + 1
  return rgb
end

local function styledText(text, x, y, size, s, st, fallback, anchor, colorOverride)
  local color = colorOverride or textColor(st and st.textColor, fallback)
  local position = st and st.textAnchor or anchor
  local top = position:sub(1, 3) == "Top"
  local right = position:sub(-5) == "right"
  local margin = math.max(1, 3 * s)
  if not st or not st.textSize then
    local _, th = T.TextSize(text, T.font.tiny)
    local fit = T.Fit(text, size - 2 * margin, T.font.tiny)
    T.Text(right and x + size - margin or x + margin, top and y + margin or y + size - th - margin,
        fit, color, T.font.tiny, right and "right" or "left", nil, st and st.outline == false and noShadow or nil)
    return
  end
  -- Use the same font to measure and draw, with a custom text size in logical pixels. Lua's draw API still
  -- applies the accessibility minimum if the selected size is smaller than the player's text floor.
  local px = st.textSize * s * (ui.GetIO().textScale or 1) -- (DrawText takes real pixels: the Font Size option too)
  ui.PushFont(T.font.tiny)
  local _, currentSize = ui.CalcTextSize("Ag")
  local ratio = px / math.max(1, currentSize)
  local fit = T.Fit(text, (size - 2 * margin) / ratio, T.font.tiny)
  local width = ui.CalcTextSize(fit) * ratio
  local cx = right and x + size - margin - width or x + margin
  local cy = top and y + margin or y + size - px - margin
  if st.outline ~= false then ui.DrawText(cx + 1, cy + 1, 0, 0, 0, 0.85, fit, px) end
  ui.DrawText(cx, cy, color[1], color[2], color[3], color[4] or 1, fit, px)
  ui.PopFont()
end

local function drawFace(tile, info, page, x, y, size, s, textBottom, style, background)
  local label, face = info.label, info.social
  if background then
    ui.DrawRectFilled(x + 1, y + 1, x + size - 1, y + size - 1, C.accent[1], C.accent[2], C.accent[3], 0.10, 6 * s)
  end
  ui.PushClipRect(x, y, x + size, textBottom, true)
  local color = C.text
  if face then
    color = tile.color
    color[1], color[2], color[3] = info.color[1], info.color[2], info.color[3]
    if info.faceCooldown > 0 then
      ui.DrawRectFilled(x, y + size * (1 - info.faceCooldown), x + size, y + size, 0, 0, 0, 0.5, 6 * s)
    end
    if not info.enabled then ui.DrawRectFilled(x, y, x + size, y + size, 0, 0, 0, 0.45, 6 * s) end
  end
  if style then
    styledText(label, x, y, size, s, style, color, "Bottom left")
  else
    local lines, count, lineHeight = wrapLabel(tile.wrap, page, label, size - 4 * s)
    local countShown = math.min(count, 3)
    local ty = math.max(y, y + (textBottom - y - countShown * lineHeight) / 2)
    for i = 1, countShown do
      T.Text(x + size / 2, ty + (i - 1) * lineHeight, lines[i], color, T.font.tiny, "center")
    end
  end
  ui.PopClipRect()
  if face and info.overlay ~= "" then
    T.Text(x + size - 3 * s, y + size - 13 * s, info.overlay, C.text, T.font.tiny, "right")
  end
  if face and info.running then
    ui.DrawRect(x + 1, y + 1, x + size - 1, y + size - 1, C.accent[1], C.accent[2], C.accent[3], 0.9, 6 * s, 2 * s)
  end
end

function M.tile(tile, info, bar, page, x, y, size, s, key, rangeCue, showEmpty)
  local empty, tex, label = info.kind == "empty", info.tex, info.label
  if empty and not showEmpty and not bar.grid then return end
  local styles = bar.textStyles or noStyles
  local stack = bar.counts and info.stackCount and tostring(info.stackCount)
  local textBottom = y + size
  if stack then
    local _, height = T.TextSize(stack, T.font.tiny)
    textBottom = math.max(y + 1, textBottom - height - 2 * s)
  end
  local x1, y1 = x + size, y + size
  local inset, radius = C.inset, math.min(size / 2, 6 * s)
  local background = bar.slotBackground ~= false
  if background then ui.DrawRectFilled(x, y, x1, y1, inset[1], inset[2], inset[3], empty and 0.42 or 0.85, radius) end
  ui.PushClipRect(x, y, x1, y1, true)
  if tex then
    local p = math.min(size / 3, 1.5 * s)
    local u0, v0, u1, v1 = info.u0 or 0, info.v0 or 0, info.u1 or 1, info.v1 or 1
    if bar.zoom then
      local du, dv = 0.08 * (u1 - u0), 0.08 * (v1 - v0)
      u0, v0, u1, v1 = u0 + du, v0 + dv, u1 - du, v1 - dv
    end
    ui.DrawImage(tex, x + p, y + p, x1 - p, y1 - p, u0, v0, u1, v1, 1, 1, 1, info.iconAlpha or 1)
  elseif not empty and label ~= "" then
    drawFace(tile, info, page, x, y, size, s, textBottom, bar.actionText and styles["Action names"], background)
  end
  if info.cooldown then
    local top = y + size * info.cooldown
    ui.DrawRectFilled(x, top, x1, y1, 0, 0, 0, 0.55, radius)
    ui.DrawLine(x, top, x1, top, C.accent[1], C.accent[2], C.accent[3], 0.8, 1.5 * s)
    local text = T.CooldownText(info.left)
    if text then
      if stack then ui.PushClipRect(x, y, x1, textBottom, true) end
      T.Text(x + size / 2, y + (textBottom - y) / 2 - 7 * s, text, C.text, T.font.small, "center")
      if stack then ui.PopClipRect() end
    end
  end
  if info.checked then
    ui.DrawRectFilled(x, y, x1, y1, C.accent[1], C.accent[2], C.accent[3], 0.16, radius)
    ui.DrawRect(x + 1, y + 1, x1 - 1, y1 - 1, C.accent[1], C.accent[2], C.accent[3], 0.95, radius, 2 * s)
  end
  if info.unavailable then ui.DrawRectFilled(x, y, x1, y1, 0, 0, 0, 0.55, radius) end
  if info.outOfRange and rangeCue == "Tint button" then
    ui.DrawRectFilled(x, y, x1, y1, C.danger[1], C.danger[2], C.danger[3], 0.42, radius)
  end
  if tex and bar.actionText and label ~= "" then
    ui.DrawRectFilled(x, y1 - math.min(size / 2, 14 * s), x1, y1, 0, 0, 0, 0.55, radius)
    styledText(label, x, y, size, s, styles["Action names"], C.text, "Bottom left")
  end
  if stack then styledText(stack, x, y, size, s, styles["Stack counts"], C.text, "Bottom right") end
  if key and key ~= "" then
    local tint = info.outOfRange and rangeCue == "Hotkey color" and C.danger or nil
    styledText(keyLegend(key), x, y, size, s, styles["Key labels"], C.faint, "Top right", tint)
  end
  if bar.borders then
    ui.DrawRect(x + 0.5, y + 0.5, x1 - 0.5, y1 - 0.5, C.frameBorder[1], C.frameBorder[2], C.frameBorder[3],
       empty and 0.40 or 0.68, radius, 1)
  end
  ui.PopClipRect()
end

local function arrow(id, up, x, y, w, h, s, select)
  local color = C.muted
  if select then
    if T.Hit(id, x, y, x + w, y + h) then select(up and -1 or 1) end
    if ui.IsItemHovered() then color = C.accent end
  end
  local cx, cy = x + w / 2, y + h / 2
  local width = math.min(5 * s, w * 0.35)
  local height = math.min(2.5 * s, h * 0.35) * (up and 1 or -1)
  ui.DrawTriangleFilled(cx - width, cy + height, cx + width, cy + height, cx, cy - height,
       color[1], color[2], color[3], 1)
end

function M.pager(g, page, x, y, w, h, s, select)
  if g.pager == 0 then return end
  local _, th = T.TextSize("10", T.font.small)
  if g.vertical then
    local cx, cy = x + w / 2, y + (7 + g.pager / 2) * s
    T.Text(cx, cy - th / 2, tostring(page), C.text, T.font.small, "center")
    arrow("##hb_page_prev", true, cx - 33 * s, cy - 10 * s, 20 * s, 20 * s, s, select)
    arrow("##hb_page_next", false, cx + 13 * s, cy - 10 * s, 20 * s, 20 * s, s, select)
  else
    local cx, cy = x + (7 + g.pager / 2) * s, y + h / 2
    local ah = math.min(15 * s, math.max(2 * s, (h - th) / 2))
    T.Text(cx, cy - th / 2, tostring(page), C.text, T.font.small, "center")
    arrow("##hb_page_prev", true, cx - 10 * s, cy - th / 2 - ah, 20 * s, ah, s, select)
    arrow("##hb_page_next", false, cx - 10 * s, cy + th / 2, 20 * s, ah, s, select)
  end
end

function M.preview(bar, g, index, page, x, y, s, selectPage, keyOf, rangeCue, context)
  local w, h = g.width * s, g.height * s
  ui.PushStyleVar(ui.StyleVar.Alpha, ui.GetStyleAlpha() * bar.opacity / 100)
  if bar.frame then T.Panel(x, y, x + w, y + h, s, previewPanel) end
  local tiles = previewTiles[index] or M.new()
  previewTiles[index] = tiles
  M.pager(g, page, x, y, w, h, s, selectPage)
  local cue = (not context or context.target) and rangeCue
  if API.hotbars.CheckRange then API.hotbars.CheckRange(cue ~= nil and cue ~= false and cue ~= "None") end
  for i = 1, g.count do
    local dx, dy = L.cell(g, i, bar.flipSlots, bar.flipRows)
    local sourceBar, sourcePage, sourceSlot = actions.source(index, page, i)
    local info = API.hotbars.PageInfo(sourceBar or index, sourcePage or page, sourceSlot or i, L.prepareSlot(tiles[i]))
    local key = bar.keys and keyOf and keyOf(index, i)
    if info then M.tile(tiles[i], info, bar, page, x + dx * s, y + dy * s, g.size * s, s, key, cue) end
  end
  ui.PopStyleVar()
  return w, h
end

return M
