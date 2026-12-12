-- The map's World view for the pad (Modern's lib/atlas.lua, docs/navigation.md "Zone atlas"; Hailstone's, not the
-- original's atlas page): the game folder's Atlas pages (hs.AtlasIndex, hs.AtlasPageData), panned with a stick and
-- zoomed in steps. A cross in the middle of the view picks the region or zone under it (or the nearest one close
-- by); map.lua opens a region, or offers a zone's map and its route. Your zone pulses, the picked zone and the
-- route's zones are marked, and the zones the server does not have are dimmed.
local API = hs.UI
local T = dofile("lib/theme.lua")
local C = T.C

local A = { page = "Default.xml", zoom = 1, cx = nil, cy = nil, sel = nil, opened = false }
local ZOOM_MAX = 5
local BLACK = { 0, 0, 0, 1 }

-- The expansions as the zone table numbers them (game::zone_expansion).
local EXPANSIONS = {
  [0] = "Classic", "Kunark", "Velious", "Luclin", "Planes of Power", "Ykesha", "Lost Dungeons", "Gates of Discord",
  "Omens of War", "Dragons of Norrath", "Depths of Darkhollow", "Prophecy of Ro", "Serpent's Spine", "Buried Sea",
  "Secrets of Faydwer", "Seeds of Destruction", "Underfoot", "House of Thule", "Veil of Alaris", "Rain of Fear",
}
function A.ExpansionName(n) return EXPANSIONS[n or -1] end

-- ---------------------------------------------------------------- data
local byZone, pageTitles, pageParents = {}, {}, {}
local indexKey = nil

-- What decides which zones the server has; the index is read again when it changes.
local function limitKey()
  local server, _, limit, expansion = API.map.ZoneLinks()
  return tostring(server) .. ":" .. tostring(limit) .. ":" .. tostring(expansion)
end

local function loadIndex()
  local key = limitKey()
  if key == indexKey then return end
  indexKey = key
  local raw = API.map.AtlasIndex and API.map.AtlasIndex() or { pages = {}, zones = {} }
  byZone, pageTitles, pageParents = {}, {}, {}
  for _, p in ipairs(raw.pages or {}) do
    pageTitles[p.file:lower()] = p.title
    pageParents[p.file:lower()] = p.parent
  end
  for _, z in ipairs(raw.zones or {}) do
    local k = z.zone:lower()
    if not byZone[k] then
      byZone[k] = { zone = z.zone, page = z.page, region = pageTitles[z.page:lower()] or z.page, name = z.name,
        expansion = z.id ~= 0 and z.expansion or nil, allowed = z.allowed ~= false }
    end
  end
end
function A.Zone(short)
  loadIndex()
  return short and byZone[short:lower()] or nil
end
function A.ZoneTitle(short)
  local e = A.Zone(short)
  return e and e.name or short
end
function A.PageTitle(file)
  loadIndex()
  return file and (pageTitles[file:lower()] or file) or ""
end
-- The page above the one shown (nil at the world's page).
function A.Parent()
  loadIndex()
  local p = pageParents[A.page:lower()]
  return p ~= nil and p ~= "" and p or nil
end

local pages = {}
local function pageData(file)
  local key = file:lower()
  if pages[key] == nil then pages[key] = API.map.AtlasPageData and API.map.AtlasPageData(file) or false end
  return pages[key] or nil
end

-- The routes from your zone, by destination, kept until your zone or what is known changes.
local routeCache = { key = nil, routes = {} }
function A.RouteTo(short)
  if not short then return nil end
  local _, here = API.map.ZoneName()
  local server, known, limit, expansion = API.map.ZoneLinks()
  local key = (here or "") .. ":" .. tostring(server) .. ":" .. tostring(known) .. ":" .. tostring(limit) .. ":"
    .. tostring(expansion)
  if routeCache.key ~= key then routeCache.key, routeCache.routes = key, {} end
  local k = short:lower()
  local r = routeCache.routes[k]
  if r == nil then
    r = API.map.ZoneRoute(short) or false
    routeCache.routes[k] = r
  end
  return r or nil
end

function A.Target()
  local t = ui.GetSetting("atlas.route")
  return t ~= nil and t ~= "" and t or nil
end

-- ---------------------------------------------------------------- the page shown
function A.OpenPage(file)
  A.page, A.zoom, A.cx, A.cy = file, 1, nil, nil
end

-- The atlas turned to the zone's page and centred on it.
function A.Show(short)
  loadIndex()
  local e = short and byZone[short:lower()]
  if not e then return false end
  A.sel = e.zone
  A.OpenPage(e.page)
  local page = pageData(e.page)
  for _, l in ipairs(page and page.links or {}) do
    if l.action == 2 and l.target:lower() == e.zone:lower() then
      A.cx, A.cy, A.zoom = (l.x0 + l.x1) / 2, (l.y0 + l.y1) / 2, 1.6
      break
    end
  end
  return true
end

function A.ResetView()
  A.OpenPage("Default.xml")
  A.sel, A.opened = nil, false
end

-- The first time the World view opens in this zone, it starts at your zone's page.
function A.Opened()
  if A.opened then return end
  A.opened = true
  local _, here = API.map.ZoneName()
  if not A.sel and here and A.Show(here) then A.sel = nil end
end

function A.Zoom(step)
  A.zoom = math.max(1, math.min(ZOOM_MAX, A.zoom * (step > 0 and 1.25 or 1 / 1.25)))
end

-- Pans by dx, dy screen pixels (the scale of the last frame drawn).
local lastK, lastPage = nil, nil
function A.Pan(dx, dy)
  if not lastK or not lastPage then return end
  A.cx = math.max(0, math.min(lastPage.width, (A.cx or lastPage.width / 2) + dx / lastK))
  A.cy = math.max(0, math.min(lastPage.height, (A.cy or lastPage.height / 2) + dy / lastK))
end

-- ---------------------------------------------------------------- drawing
local function pulse(speed) return 0.5 + 0.5 * math.sin((ui.GetTime() or 0) * (speed or 3)) end

-- The link the cross picks: the last one under it (as the original's mouse), else the nearest within `reach`
-- screen pixels of it. P maps page units to the screen.
local function pickLink(page, P, vcx, vcy, reach)
  for i = #page.links, 1, -1 do
    local l = page.links[i]
    local ax, ay = P(l.x0, l.y0)
    local bx, by = P(l.x1, l.y1)
    if vcx >= ax and vcy >= ay and vcx < bx and vcy < by then return l end
  end
  local best, bestD = nil, reach * reach
  for _, l in ipairs(page.links) do
    local ax, ay = P(l.x0, l.y0)
    local bx, by = P(l.x1, l.y1)
    local dx = vcx < ax and ax - vcx or (vcx > bx and vcx - bx or 0)
    local dy = vcy < ay and ay - vcy or (vcy > by and vcy - by or 0)
    local d = dx * dx + dy * dy
    if d < bestD then best, bestD = l, d end
  end
  return best
end

-- Draws the page shown in x0..x1, y0..y1 (screen). Returns the link the cross picks (or nil), and its zone's entry
-- (nil for a region, or a zone the atlas index does not know).
function A.Draw(x0, y0, x1, y1)
  loadIndex()
  local page = pageData(A.page)
  T.rect(x0, y0, x1, y1, C.mapBg, 1, T.px(14))
  if not page or (page.width or 0) <= 0 then
    lastK, lastPage = nil, nil
    T.textIn(x0, y0, x1, y1, "No atlas in the game folder (Atlas\\Default).", C.dim, 0.5)
    return nil, nil
  end
  local vw, vh = x1 - x0, y1 - y0
  local fit = math.min(vw / page.width, vh / page.height)
  local k = fit * A.zoom
  local cx, cy = A.cx or page.width / 2, A.cy or page.height / 2
  local vcx, vcy = (x0 + x1) / 2, (y0 + y1) / 2
  local function P(px, py) return vcx + (px - cx) * k, vcy + (py - cy) * k end
  lastK, lastPage = k, page

  ui.PushClipRect(x0, y0, x1, y1, true)
  if page.background and (page.bgw or 0) > 0 then
    local tex = API.map.AtlasTexture(page.background)
    if tex then
      local tw, th = page.bgw * k, page.bgh * k
      local sx0, sy0 = P(0, 0)
      sx0 = sx0 - math.ceil((sx0 - x0) / tw) * tw
      sy0 = sy0 - math.ceil((sy0 - y0) / th) * th
      for ty = sy0, y1, th do
        for tx = sx0, x1, tw do ui.DrawImage(tex, tx, ty, tx + tw, ty + th, 0, 0, 1, 1, 1, 1, 1, 0.55) end
      end
    end
  end
  for _, im in ipairs(page.images) do
    local tex, tw, th = API.map.AtlasTexture(im.file)
    if tex and tw > 0 and th > 0 then
      local ax, ay = P(im.x0, im.y0)
      local bx, by = P(im.x1, im.y1)
      ui.DrawImage(tex, ax, ay, bx, by, 0, 0, math.min(1, (im.x1 - im.x0) / tw), math.min(1, (im.y1 - im.y0) / th))
    end
  end
  T.font(k >= 1.4 and 19 or 16)
  for _, l in ipairs(page.labels) do
    local lx, ly = P(l.x, l.y)
    T.text(lx, ly, l.text, C.text, 0.92)
  end
  T.unfont()

  local _, here = API.map.ZoneName()
  here = (here or ""):lower()
  local route = A.RouteTo(A.Target())
  local pick = pickLink(page, P, vcx, vcy, T.px(48))
  for _, l in ipairs(page.links) do
    local ax, ay = P(l.x0, l.y0)
    local bx, by = P(l.x1, l.y1)
    local key = l.target:lower()
    local r = T.px(6)
    local e = l.action == 2 and byZone[key] or nil
    if e and not e.allowed then
      T.rect(ax, ay, bx, by, BLACK, l == pick and 0.45 or 0.55, r)
    elseif l.action == 2 then
      local mx, my = (ax + bx) / 2, (ay + by) / 2
      if A.sel and key == A.sel:lower() then
        T.outline(ax - T.px(3), ay - T.px(3), bx + T.px(3), by + T.px(3), C.accent, 0.25 + 0.25 * pulse(4), r, T.px(4))
        T.outline(ax, ay, bx, by, C.accent, 1, r, T.px(2))
      end
      if key == here then
        local p = pulse(3)
        ui.DrawCircle(mx, my, T.px(10 + 10 * p), C.gold[1], C.gold[2], C.gold[3], 0.9 * (1 - p), T.px(3))
        ui.DrawCircleFilled(mx, my, T.px(7), C.gold[1], C.gold[2], C.gold[3], 1)
      elseif route then
        for step, z in ipairs(route) do
          if z.zone:lower() == key then
            ui.DrawCircleFilled(mx, my, T.px(11), C.accent[1], C.accent[2], C.accent[3], 1)
            T.font(15)
            T.textIn(mx - T.px(11), my - T.px(11), mx + T.px(11), my + T.px(11), tostring(step - 1), C.onAccent, 0.5)
            T.unfont()
            break
          end
        end
      end
    end
    if l == pick then
      T.rect(ax, ay, bx, by, C.accent, 0.16, r)
      T.outline(ax, ay, bx, by, C.accent, 0.85, r, T.px(2))
    end
  end
  -- the cross
  local arm = T.px(12)
  ui.DrawLine(vcx - arm, vcy, vcx + arm, vcy, 0, 0, 0, 0.6, T.px(4))
  ui.DrawLine(vcx, vcy - arm, vcx, vcy + arm, 0, 0, 0, 0.6, T.px(4))
  ui.DrawLine(vcx - arm, vcy, vcx + arm, vcy, 1, 1, 1, 0.95, T.px(2))
  ui.DrawLine(vcx, vcy - arm, vcx, vcy + arm, 1, 1, 1, 0.95, T.px(2))
  ui.PopClipRect()
  return pick, pick and pick.action == 2 and byZone[pick.target:lower()] or nil
end

-- The zones of the atlas the server has whose name holds `needle` (lower case), by name, up to `max`.
function A.Find(needle, max)
  loadIndex()
  local out = {}
  for _, e in pairs(byZone) do
    if e.allowed and (e.name .. " " .. e.zone):lower():find(needle, 1, true) then out[#out + 1] = e end
  end
  table.sort(out, function(a, b) return a.name:lower() < b.name:lower() end)
  for i = #out, (max or #out) + 1, -1 do out[i] = nil end
  return out
end

return A
