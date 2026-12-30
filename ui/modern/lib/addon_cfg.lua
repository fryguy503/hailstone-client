-- The question about an add-on's InGame.cfg lines (view.addons.cfgAsk, docs/addons.md "InGame.cfg lines"): the lines
-- whole, the places they can go, and Add it or Don't add it. login.lua draws it as a card in the panel's place.
--   cfg.Wanted(view)       the question waits and the player has not put it away
--   cfg.Close(view)        put it away for now (Escape, Later): it is asked again at the next start
--   cfg.Card(view, s)      the card's body
local P = dofile("lib/pregame.lua")
local C = P.T.color
local API = hs.UI

local M = {}

local ROWS = 7           -- the places' list shows this many at once
local ROW_H = 26
local BUTTONS = { "Later" }

local st = { serial = nil, closed = nil, place = nil }

-- The picked place: the first one the lines do not run at yet, until the player picks another.
local function picked(q)
  if st.serial ~= q.serial then st.serial, st.place = q.serial, nil end
  for _, p in ipairs(q.places) do
    if p.key == st.place then return p end
  end
  -- (none picked yet, or the picked server changed and took the place with it)
  for _, p in ipairs(q.places) do
    if not p.has then
      st.place = p.key
      return p
    end
  end
end

function M.Wanted(view)
  local q = view.addons.cfgAsk
  return q ~= nil and q.serial ~= st.closed
end

function M.Close(view)
  local q = view.addons.cfgAsk
  st.closed = q and q.serial or nil
end

function M.Card(view, s)
  local q = view.addons.cfgAsk
  if not q then return end
  local place = picked(q)
  P.Heading("Add to InGame.cfg?")
  ui.PushTextWrapPos(0)
  ui.TextWrapped(q.name .. " asks to add this to InGame.cfg. Its commands run as if you typed them, each time a "
    .. "character enters the world:")
  for _, line in ipairs(q.lines) do
    ui.TextColored(C.accent[1], C.accent[2], C.accent[3], 1, line)
  end
  for _, line in ipairs(q.replaces) do P.Muted("It replaces: " .. line) end
  P.Caption("Add it for")
  ui.BeginChild("##cfgplaces", 0, math.min(ROWS, #q.places) * (ROW_H + 7) * s, false)
  for _, p in ipairs(q.places) do
    local clicked, double, x0, y0, x1, y1 = P.Row("##" .. p.key, p == place, ROW_H * s, s)
    if clicked then st.place, place = p.key, p end
    if double and not p.has and not view.busy then API.pregame.LoginDo("addonCfgAdd", p.key, q.serial) end
    local _, th = ui.CalcTextSize("Ag")
    local ty = (y0 + y1 - th) / 2
    local col = p.has and C.muted or C.text
    ui.DrawText(x0 + 12 * s, ty, col[1], col[2], col[3], 1, p.label)
    if p.has then
      local w = ui.CalcTextSize("Already there")
      ui.DrawText(x1 - 10 * s - w, ty, C.muted[1], C.muted[2], C.muted[3], 1, "Already there")
    end
  end
  ui.EndChild()
  if place then
    P.Faint(place.file)
    if place.note ~= "" then P.Muted(place.note) end
  end
  ui.PopTextWrapPos()
  ui.Dummy(0, 2 * s)
  local locked = view.busy == true or view.addons.moving == true
  local can = place ~= nil and not place.has and not locked
  if P.Primary("Add it", 0, 0, can) and can then API.pregame.LoginDo("addonCfgAdd", place.key, q.serial) end
  ui.SameLine()
  ui.BeginDisabled(locked)
  if ui.Button("Don't add it") then API.pregame.LoginDo("addonCfgNo", q.serial) end
  ui.EndDisabled()
  P.Tip("Nothing is written, and you are not asked again. The add-on's Add to InGame.cfg button asks later.")
  ui.SameLine()
  P.AlignRight(P.ButtonsWidth(BUTTONS, s))
  if ui.Button("Later") then M.Close(view) end
end

return M
