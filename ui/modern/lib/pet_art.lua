-- The wolf is the pet window's emblem, independent of the pet's race or model.
local M = {}
local scene = "assets/e3bb14f8e43f3c542d9539767094d09c1b7be0228d8875ba81a9e61f5f802b17.png"
local image = hs.UI.assets and hs.UI.assets.InterfaceImageByHash

-- A box can get an image ID that the display cannot resolve (scoped artwork).
-- Paint the fallback first so its header still has a dark ground and a paw.
local function paw(cx, cy, d)
  ui.DrawCircleFilled(cx, cy + d * 0.13, d * 0.17, 0.58, 0.80, 0.98, 1)
  for side = -1, 1, 2 do
    ui.DrawCircleFilled(cx + side * d * 0.12, cy + d * 0.20, d * 0.12, 0.58, 0.80, 0.98, 1)
    ui.DrawCircleFilled(cx + side * d * 0.12, cy - d * 0.22, d * 0.09, 0.58, 0.80, 0.98, 1)
    ui.DrawCircleFilled(cx + side * d * 0.29, cy - d * 0.05, d * 0.08, 0.58, 0.80, 0.98, 1)
  end
end

-- Crop the six-to-one panorama at the right edge. Reserve enough of the left
-- for the wolf's muzzle, capped at 31% to keep room for the name on narrow HUDs.
function M.Draw(x, y, w, h, s)
  if w <= 0 or h <= 0 then return 0 end
  local span = math.min(6, math.max(3.65, w / h))
  local reserved = 1.13 * w / span
  local radius = 6 * s
  -- The immutable cache avoids file checks on redraw. Its texture can be evicted.
  local tex = image and image(scene)
  ui.DrawRectFilled(x, y, x + w, y + h, 0.05, 0.10, 0.17, 1, radius)
  -- Don't let a second emblem show through a fading window.
  if not tex or ui.GetStyleAlpha() == 1 then
    paw(x + reserved / 2, y + h / 2, math.min(reserved, h) * 0.85)
  end
  if tex then ui.DrawImage(tex, x, y, x + w, y + h, 0, 0, span / 6, 1, 1, 1, 1, 1, radius) end
  return reserved
end

return M
