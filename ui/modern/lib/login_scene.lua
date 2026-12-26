-- Pure layout helpers for the login screen's character scene (ui/modern/login.lua): the area free of cards passed to
-- the client (hs.LoginSet "sceneArea"), the crest's place, the "Log in once to see this character here" note, the
-- sign-in card's width when it stands at the left and how many character rows fit.
-- Design sizes are multiplied by the UI scale s; rectangles are screen pixels {x0, y0, x1, y1}.
local LS = {}

-- Every setting of the login screen's character scene, in one table: change a value here and no C++ build is needed
-- (the build copies changed scripts beside the client and a running client reloads them). Each row is
--   { value, unit, low, high, default, what it does }
-- with low and high the limits (a number, or for a font or a choice the names it may be) and default the value used
-- for one that is not a number (or NaN or infinite), or an unknown font or choice. LS.Limits clamps the table once at
-- load.
-- Numbers without a look (field of view cap, bisection steps, collision probe, the 0.25 s wait) stay named constants
-- in src/game/login_scene_camera.cpp, src/app/client_app_login_scene.cpp and src/app/login_scene.h.
local FONTS = { "tiny", "small", "normal", "large", "huge" } -- T.font's names (ui/modern/lib/theme.lua)
LS.LOOK = {
  -- character
  place = { 0.5, "share", 0, 1, 0.5, "where the character's middle stands with centre free: 0 at the card's right edge, 1 at the window's right edge; near 0 or 1 it stays 5% of the area's width in and looks smaller" },
  centre = { "window", "choice", { "window", "free" }, nil, "window", "where the character stands: window = the middle of the whole window, shifted right in a narrow window but never below placeLeast; free = between the card's right edge and the window's right edge, by place" },
  placeLeast = { 0.32, "share", 0, 1, 0.32, "least place with centre window, so the character never crowds the card" },
  gapCard = { 18, "px", 0, 200, 18, "space between the sign-in card and the character's place" },
  gapRight = { 18, "px", 0, 200, 18, "space between the character's place and the window's right edge" },
  gapTop = { 0, "px", 0, 200, 0, "space below the top bar and the character's place" },
  gapBottom = { 16, "px", 0, 200, 16, "space between the character's place and the window's bottom" },
  air = { 0.05, "share", 0, 0.3, 0.05, "space around the character, as a share of the free place on each side" },
  -- camera
  minDistance = { 1.3, "x", 1, 4, 1.3, "closest camera distance, times character select's" },
  pitch = { -4, "deg", -30, 10, -4, "how high the camera stands and looks down" },
  emitterGap = { 2, "units", 0, 10, 2, "free space the camera keeps around a flame or smoke emitter's cloud" },
  -- card
  cardWide = { 550, "px", 440, 900, 550, "width of the sign-in card at the left on a wide window" },
  cardWideShare = { 0.5, "share", 0, 1, 0.5, "least share of the window the free place beside the wide card needs" },
  nameFont = { "large", "T.font", FONTS, nil, "large", "font of a character's name on the wide card" },
  lineFont = { "normal", "T.font", FONTS, nil, "normal", "font of the line under the name on the wide card" },
  rowSpace = { 20, "px", 0, 60, 20, "space below the character rows on the wide card" },
  cardHeight = { "middle", "choice", { "middle", "top" }, nil, "middle", "where the sign-in card at the left stands: middle = in the middle of the window (below the top bar), top = at the top" },
  -- crest
  crestSize = { 0.13, "share", 0.02, 0.4, 0.13, "crest size as a share of the smaller of the window width and its 16:9 height" },
  crestRight = { 0.016, "share", 0, 0.2, 0.016, "crest's distance from the right, as a share of the window width" },
  crestBottom = { 0.012, "share", 0, 0.2, 0.012, "crest's distance from the bottom, as a share of the window width" },
}

-- A clamped copy of a look table (LS.LOOK's shape): a value that is not a number, or is NaN or infinite, becomes the
-- default; outside low..high it becomes that limit. A string is one of the names in its low list (a font or a choice);
-- anything else becomes its default. The rest of this file and login.lua use only the result, computed once at load.
function LS.Limits(look)
  local out = {}
  for name, row in pairs(look) do
    local value, low, high, default = row[1], row[3], row[4], row[5]
    if type(default) == "string" then
      local known = false
      for _, font in ipairs(type(low) == "table" and low or {}) do
        if value == font then
          known = true
          break
        end
      end
      if not known then value = default end
    else
      if type(value) ~= "number" or value ~= value or value == math.huge or value == -math.huge then
        value = default
      end
      if type(low) == "number" and value < low then value = low end
      if type(high) == "number" and value > high then value = high end
    end
    out[name] = value
  end
  return out
end
LS.values = LS.Limits(LS.LOOK)
local V = LS.values

local MARGIN = 16 -- design pixels: the cards' screen margin (login.lua's margin)

local function overlap(a, b)
  return a.x0 < b.x1 and b.x0 < a.x1 and a.y0 < b.y1 and b.y0 < a.y1
end

-- The place behind the sign-in card when it stands at the left (margin 16, gap gapCard, the card signInW wide), from
-- the top (plus gapTop) to gapBottom above the bottom and gapRight from the right edge. nil when the place is
-- narrower than 180 or shorter than 220 (times s).
function LS.Area(io, s, signInW, top)
  local margin = MARGIN * s
  local x0 = margin + signInW * s + V.gapCard * s
  local y0 = top + V.gapTop * s
  local x1 = io.width - V.gapRight * s
  local y1 = io.height - V.gapBottom * s
  if x1 - x0 < 180 * s or y1 - y0 < 220 * s then return nil end
  return { x0 = x0, y0 = y0, x1 = x1, y1 = y1 }
end

-- The scene area and the character's place passed to hs.LoginSet("sceneArea", ...): LS.Area shrunk by air on every
-- side, as fractions of the window, and middleX, the character's middle. With centre free that is the free place's
-- middle between the card's right edge and the window's right edge by place; with centre window it is the middle of
-- the window, shifted right in a narrow window but never below placeLeast. nil without a free place.
function LS.Scene(io, s, signInW, top)
  local area = LS.Area(io, s, signInW, top)
  if not area then return nil end
  local airX, airY = V.air * (area.x1 - area.x0), V.air * (area.y1 - area.y0)
  local cardRight = MARGIN * s + signInW * s
  local place = V.place
  if V.centre == "window" then
    place = math.max(V.placeLeast, (io.width / 2 - cardRight) / (io.width - cardRight))
  end
  return {
    x0 = (area.x0 + airX) / io.width,
    y0 = (area.y0 + airY) / io.height,
    x1 = (area.x1 - airX) / io.width,
    y1 = (area.y1 - airY) / io.height,
    middleX = (cardRight + place * (io.width - cardRight)) / io.width,
    emitterGap = V.emitterGap,
  }
end

-- The sign-in card's design width when it stands at the left: cardWide when the free place beside it exists and is
-- at least cardWideShare of the window wide; otherwise the normal width.
function LS.CardWidth(io, s, normal, top)
  local area = LS.Area(io, s, V.cardWide, top)
  if area and area.x1 - area.x0 >= io.width * V.cardWideShare then return V.cardWide end
  return normal
end

-- The sign-in card's y when it stands at the left: with cardHeight top the top of the cards, with middle the middle of
-- the window, but never above top and with its bottom inside the window.
function LS.CardY(io, top, h)
  if V.cardHeight ~= "middle" then return top end
  local y = (io.height - h) / 2
  if y < top then y = top end
  if y + h > io.height then y = io.height - h end
  if y < top then y = top end
  return y
end

-- The characters list's rows: as many as fit in `room` at `step` each, at most n and at least 1 (0 when n is 0).
function LS.ListRows(n, room, step)
  return math.min(n, math.max(1, math.floor(room / step)))
end

-- The crest at the bottom right: crestSize of the smaller of the window's width and its 16:9 height, crestRight from
-- the right and crestBottom from the bottom of the window's width. nil when narrower than 56 or when it (with 8*s of
-- space) touches a card.
function LS.Crest(io, s, rects)
  local w = V.crestSize * math.min(io.width, io.height * 16 / 9)
  if w < 56 then return nil end
  local x1 = io.width - V.crestRight * io.width
  local y1 = io.height - V.crestBottom * io.width
  local rect = { x0 = x1 - w, y0 = y1 - w, x1 = x1, y1 = y1 }
  local pad = 8 * s
  local spaced = { x0 = rect.x0 - pad, y0 = rect.y0 - pad, x1 = rect.x1 + pad, y1 = rect.y1 + pad }
  for _, card in ipairs(rects or {}) do
    if overlap(spaced, card) then return nil end
  end
  return rect
end

-- The note at the bottom right, margin 16*s. When it touches a card it moves above or below that card (8*s away);
-- nil when neither fits inside the window's height or it still touches a card there.
function LS.Note(io, s, textW, textH, rects)
  local margin, gap = 16 * s, 8 * s
  local x1 = io.width - margin
  local x0 = x1 - textW
  if x0 < margin then return nil end
  local function touches(rect)
    for _, card in ipairs(rects or {}) do
      if overlap(rect, card) then return true end
    end
    return false
  end
  local base = { x0 = x0, y0 = io.height - margin - textH, x1 = x1, y1 = io.height - margin }
  if not touches(base) then return base end
  for _, card in ipairs(rects or {}) do
    if overlap(base, card) then
      local above = { x0 = x0, y0 = card.y0 - gap - textH, x1 = x1, y1 = card.y0 - gap }
      if above.y0 >= 0 and not touches(above) then return above end
      local below = { x0 = x0, y0 = card.y1 + gap, x1 = x1, y1 = card.y1 + gap + textH }
      if below.y1 <= io.height and not touches(below) then return below end
    end
  end
  return nil
end

return LS
