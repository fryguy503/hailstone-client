-- Target gauges (both packs). Read only when a visible meter needs painting.
local V = {}
local revision, patterns, symbols
function V.options()
  local current = ui.StateRevision()
  if current ~= revision then
    local option = hs.UI.settings.Option
    local enabled = (option("colour_vision") or 0) > 0
    patterns = enabled and option("vision_patterns") == 1
    symbols = enabled and option("vision_symbols") == 1
    revision = current
  end
  return patterns, symbols
end

-- Anchor the marks to the track so they stay put as it fills. Leave text and the rounded ends clear.
function V.pattern(x0, y0, x1, y1, s, fraction, aggro, left, right)
  if not fraction or fraction <= 0 then return end
  local w, h = x1 - x0, y1 - y0
  local stop = math.min(x1 - (right or 0), x0 + w * math.min(1, fraction)) - h * 0.35
  local slant = aggro and 0 or h * 0.55
  local step = math.max(10 * s, w / 24)
  for x = x0 + (left or 0) + h * 0.35, stop - slant, step do
    ui.DrawLine(x, y1 - s, x + slant, y0 + s, 0, 0, 0, 0.55, math.max(1, 2 * s))
  end
end

-- Beside the label, independent of the gauge fill. A third chevron marks maximum hate.
function V.symbol(x, y, s, color, aggro)
  local r, g, b = color[1], color[2], color[3]
  if aggro then
    for i = 0, aggro >= 100 and 2 or 1 do
      local top = y + (4 * i - 5) * s
      ui.DrawLine(x + s, top + 4 * s, x + 7 * s, top, r, g, b, 1, 2 * s)
      ui.DrawLine(x + 7 * s, top, x + 13 * s, top + 4 * s, r, g, b, 1, 2 * s)
    end
  else
    ui.DrawLine(x, y + 6 * s, x + 7 * s, y - 7 * s, r, g, b, 1, 1.5 * s)
    ui.DrawLine(x + 7 * s, y - 7 * s, x + 14 * s, y + 6 * s, r, g, b, 1, 1.5 * s)
    ui.DrawLine(x, y + 6 * s, x + 14 * s, y + 6 * s, r, g, b, 1, 1.5 * s)
    ui.DrawLine(x + 7 * s, y - 2 * s, x + 7 * s, y + s, r, g, b, 1, 2 * s)
    ui.DrawCircleFilled(x + 7 * s, y + 3.5 * s, s, r, g, b, 1)
  end
  return x + 19 * s
end

return V
