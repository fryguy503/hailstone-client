-- The Target and its design preview share this strip, independent of the preset's header and effect placement.
local T = dofile("lib/theme.lua")
local UF = dofile("lib/unit_frames.lua")
local C = T.color
local Assist = { height = 30 } -- includes the gap before the frame
local panel = { opaque = true, radius = 5 }

function Assist.Draw(x, y, w, s, name)
  local h = (Assist.height - 4) * s
  local mid, font = y + h / 2, T.font.small
  local gold = C.gold
  local r, g, b = gold[1], gold[2], gold[3]
  T.Panel(x, y, x + w, y + h, s, panel)
  ui.DrawRectFilled(x, y + 2 * s, x + 3 * s, y + h - 2 * s, r, g, b, 1, s)
  -- A fork and a label keep the mismatch readable independently of colour.
  local cx, stroke = x + 16 * s, math.max(1, 1.6 * s)
  ui.DrawLine(cx, mid + 7 * s, cx, mid, r, g, b, 1, stroke)
  for side = -1, 1, 2 do
    local tip = cx + side * 6 * s
    ui.DrawLine(cx, mid, tip, mid - 6 * s, r, g, b, 1, stroke)
    ui.DrawLine(tip, mid - 6 * s, tip, mid - s, r, g, b, 1, stroke)
    ui.DrawLine(tip, mid - 6 * s, tip - side * 5 * s, mid - 6 * s, r, g, b, 1, stroke)
  end

  local labelW, th = T.TextSize("Off assist", font)
  local nameW = T.TextSize(name, font)
  local left, right = x + 28 * s, x + w - 7 * s
  local ty = mid - th / 2
  ui.PushClipRect(left, y, right, y + h, true)
  -- Give up the redundant MA caption before cutting the name on Compact Vitals.
  if right - left >= labelW + 80 * s then
    T.Text(left, ty, "Off assist", gold, font)
    left = left + labelW + 9 * s
    local maW = T.TextSize("MA", font)
    if right - left >= maW + nameW + 30 * s then
      ui.DrawLine(left, mid - 7 * s, left, mid + 7 * s, r, g, b, 0.4, s)
      left = left + 9 * s
      T.Text(left, ty, "MA", gold, font)
      left = left + maW + 5 * s
    end
  else
    left = left + T.Text(left, ty, "MA", gold, font) + 5 * s
  end
  ui.DrawLine(left, mid, left + 10 * s, mid, r, g, b, 1, stroke)
  ui.DrawLine(left + 6 * s, mid - 4 * s, left + 10 * s, mid, r, g, b, 1, stroke)
  ui.DrawLine(left + 6 * s, mid + 4 * s, left + 10 * s, mid, r, g, b, 1, stroke)
  left = left + 16 * s
  local fitted = nameW <= right - left and name or UF.Fit(Assist, "name", name, right - left, font, s)
  T.Text(left, ty, fitted, C.text, font)
  ui.PopClipRect()
  return fitted ~= name
end

return Assist
