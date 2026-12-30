-- Share the selection and its paint dependencies across the visible hotbars and spell bar.
if modernKeyDiagnosticTarget then return modernKeyDiagnosticTarget end
local API = hs.UI
local shared = dofile("lib/frame_shared.lua")
local M, target = {}, {}

local function read()
  if not API.windows.PeekShown("KeyDiagnosticsWindow") then return false end
  local bar, page, slot, gem = API.settings.KeyDiagnosticTarget()
  if not bar then return false end
  target.bar, target.page, target.slot, target.gem = bar, page, slot, gem
  return target
end

function M.get()
  return shared(target, read)
end

-- Draw inside the tile so a clipped edge or a neighbouring slot cannot hide the mark.
function M.outline(C, x, y, size, radius, s)
  local color = C.ink[1] == 0 and C.heading or C.xp
  local width = math.max(1, math.floor(2 * s + 0.5))
  local inset = math.ceil(width / 2)
  local x0, y0 = math.floor(x + 0.5) + inset, math.floor(y + 0.5) + inset
  local x1, y1 = math.floor(x + size + 0.5) - inset, math.floor(y + size + 0.5) - inset
  radius = math.max(0, radius - inset)
  ui.PushStyleVar(ui.StyleVar.Alpha, 1)
  ui.DrawRect(x0, y0, x1, y1, 0, 0, 0, 0.72, radius, width + 2)
  ui.DrawRect(x0, y0, x1, y1, color[1], color[2], color[3], 1, radius, width)
  ui.PopStyleVar()
end

modernKeyDiagnosticTarget = M
return M
