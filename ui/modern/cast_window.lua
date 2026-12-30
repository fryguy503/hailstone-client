-- The opt-in standalone cast bar. The Player frame draws the same live cast when it is attached.
local API = hs.UI
local hud = dofile("lib/hud.lua")
local UF = dofile("lib/unit_frames.lua")
local Cast = dofile("lib/player_cast.lua")
local cfg, layout, shown

local OPTS = {
  managed = "Cast",
  panel = false,
  shown = function() return shown end,
  size = function() return cfg.width, math.max(12, layout.height + 2 * cfg.padding) end,
  place = function(W, H, w, h) return (W - w) / 2, H * 0.68 - h / 2 end,
  menu = function() if ui.MenuItem("Unit Frame Manager") then UF.Open("Cast") end end,
}

local function body(x, y, w, h, s)
  UF.Panel(cfg, x, y, w, h, s)
  Cast.Draw(cfg, layout, x + cfg.padding * s, y + cfg.padding * s, s, "cast.window")
end

ui.window("Cast", function()
  if not API.session.InGame() then return end
  cfg = UF.HudConfig(OPTS)
  if not cfg or cfg.dockMode ~= "Detached" then return end
  local cast = Cast.State()
  shown = Cast.Shown(cfg, cast, hud.Unlocked())
  if OPTS.fadeValues then UF.Watch(OPTS, cast.casting, cast.name, cfg.showPulsingSongs and cast.pulsing) end
  if shown then layout = Cast.Layout(cfg, cast, nil, layout) end
  OPTS.inputs = not cfg.clickThrough
  -- Keep the real replacement claimed via Cast.State(), but allow a detached bar to remain visible when idle.
  hud.Window(nil, Cast.window, OPTS, body)
end)
