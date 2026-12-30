-- The paper doll's own art, Hailstone's and not the game's: a dark plate behind the worn slots and the character's
-- class banner in the middle of them, with a slow glow, a turning halo and rising motes in the class colour. The
-- pictures are packaged PNGs named by their content (API.assets.InterfaceImageByHash, API 1.16); a client without
-- that read, or a picture that fails its check, draws nothing and costs nothing.
local T = dofile("lib/theme.lua")
local C = T.color
local D = {}

-- The banner of each class, class id 1..16 in the order of lib/social.lua's CLASSES.
D.EMBLEMS = {
  "assets/0b26eb8169623bea50ca220040c9f7b828a45f63052469a437ea1a66e7f440ba.png", -- Warrior
  "assets/305da5d212cf8220edf1890ac21d76d96188e792dafbe1f9abc47e2f9f903c49.png", -- Cleric
  "assets/edb528203e2eae540ea9c0072b3c8e927d9c7676c8ee46bafb4552ba977e4ccc.png", -- Paladin
  "assets/ef0a305fb1df3a0db1a3a2e8328df409ccf893d2490f5e91fc0bcb4d111e1cf1.png", -- Ranger
  "assets/cb00f8f0db5839a37bb85189a0e3090fd903dd832a28a409058de7cde3202c2b.png", -- Shadow Knight
  "assets/5af146fec60f606763c09bbe29ae00a4c447f01cb59180c2701812a8e9f9ea94.png", -- Druid
  "assets/4b61d0cd19acbeb5c0307a9650d5004d84fa7a87203e102f5d4a2e59027f4346.png", -- Monk
  "assets/7a67a329c09cf2123d8d457a202aa1d084a69ed213095fd2f02aaa8785eee183.png", -- Bard
  "assets/e6e0f2650c0d8a764030261e75fe09a9334e51db7e974a39bf90963d34699059.png", -- Rogue
  "assets/31bc0cb5520028be1984ba790dff5cd8f605ad960107ab3b350c9830a70d1b9b.png", -- Shaman
  "assets/b3819b98c6ab0b7e1d169c3ad971f9ef51a951e7847a46fbfb8622de391a0059.png", -- Necromancer
  "assets/074e754c6ddb660fce7eb4a0eed976d567a77c0ce98d30a463a3913cf472c0fe.png", -- Wizard
  "assets/2d3215b14268ab9b369fac89c6596aca78b175b300bc0d68f8dcd1b8cb3ba866.png", -- Magician
  "assets/f52c2bd55cb875fa9ba125b7b20eff6283edce68b40dca68ffecff9b60d42c58.png", -- Enchanter
  "assets/28d7a63247901a81199a151645693104ac5752d45ebb04368d262a097defe49f.png", -- Beastlord
  "assets/0487a7b58c48c022aa444b1565b77fb2a1ca73cdeb8d8f4d85f87f69c4bb792c.png", -- Berserker
}
D.PLATE = "assets/7997fe0bc61ba81c53535d8cac8cb4b9c0096f87fe83eb823ab9d3cc01744cc6.png"

-- The seconds the art stands between two draws: slow enough to cost a boxed crew little, quick enough to move.
D.INTERVAL = 0.1
local HALO, MOTES = 16, 6
local TWO_PI = math.pi * 2

-- The rectangle a picture of iw x ih takes in the box (x0, y0, x1, y1), with `margin` kept clear on every side.
function D.Fit(x0, y0, x1, y1, iw, ih, margin)
  local k = math.min((x1 - x0 - 2 * margin) / iw, (y1 - y0 - 2 * margin) / ih)
  local cx, cy, hw, hh = (x0 + x1) / 2, (y0 + y1) / 2, iw * k / 2, ih * k / 2
  return cx - hw, cy - hh, cx + hw, cy + hh
end

-- Draws the plate over (x, y, w, h) and the banner in the box (gx0, gy0, gx1, gy1) as they are at `now` seconds.
-- color: the class colour { r, g, b }, or nil for the accent. plate / emblem: texture, width, height; a nil one is
-- not drawn. Everything but the plate stays inside the banner's box, behind the slots that are drawn after it.
function D.Draw(x, y, w, h, gx0, gy0, gx1, gy1, s, now, color, plate, pw, ph, emblem, ew, eh)
  if not plate and not emblem then return end
  if ui.RedrawIn then ui.RedrawIn(D.INTERVAL) end
  local r, g, b = color and color[1] or C.accent[1], color and color[2] or C.accent[2], color and color[3] or C.accent[3]
  if plate then
    -- a dark well, the picture tinted towards the class colour, and a thin rim
    local m = 3 * s
    ui.DrawRectFilled(x - m, y - m, x + w + m, y + h + m, C.inset[1], C.inset[2], C.inset[3], 0.6, 8 * s)
    ui.DrawImage(plate, x, y, x + w, y + h, 0, 0, 1, 1, 0.7 + 0.3 * r, 0.7 + 0.3 * g, 0.7 + 0.3 * b, 0.9)
    ui.DrawRect(x - m, y - m, x + w + m, y + h + m, C.ink[1], C.ink[2], C.ink[3], 0.18, 8 * s, 1)
  end
  if not emblem then return end
  local gw, gh = gx1 - gx0, gy1 - gy0
  local cx, cy = (gx0 + gx1) / 2, (gy0 + gy1) / 2
  local breathe = 0.5 + 0.5 * math.sin(now * 1.3)
  ui.PushClipRect(gx0, gy0, gx1, gy1, true)
  -- the glow: three soft discs that swell and fade
  local radius = gw * (0.46 + 0.04 * breathe)
  for i = 1, 3 do
    ui.DrawCircleFilled(cx, cy, radius * (1 - 0.24 * i), r, g, b, 0.055 + 0.03 * breathe)
  end
  -- the halo: dashes that turn once in half a minute
  local hr = gw * 0.44
  for i = 0, HALO - 1 do
    local a = now * 0.2 + i * TWO_PI / HALO
    ui.DrawLine(cx + math.cos(a) * hr, cy + math.sin(a) * hr,
      cx + math.cos(a + 0.2) * hr, cy + math.sin(a + 0.2) * hr, r, g, b, 0.55, 1.5 * s)
  end
  -- motes rising along both sides, each fading in and out as it goes
  for i = 0, MOTES - 1 do
    local p = (now * 0.1 + i / MOTES) % 1
    local side = (i % 2 == 0) and 1 or -1
    local mx = cx + side * gw * (0.34 + 0.07 * math.sin(now * 0.7 + i * 1.7))
    ui.DrawCircleFilled(mx, gy1 - p * gh, (1.1 + 0.5 * (i % 3)) * s, r, g, b, 0.75 * math.sin(p * math.pi))
  end
  -- the banner, floating a little
  local bob = 1.5 * s * math.sin(now * 0.9)
  local x0, y0, x1, y1 = D.Fit(gx0, gy0 + bob, gx1, gy1 + bob, ew, eh, 4 * s)
  ui.DrawImage(emblem, x0, y0, x1, y1, 0, 0, 1, 1, 1, 1, 1, 0.9 + 0.1 * breathe)
  ui.PopClipRect()
end

return D
