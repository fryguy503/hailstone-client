-- Shared live cast state and renderer for the attached Player row and standalone Cast frame.
modern = modern or { windows = {}, resetAll = false }
if modern.playerCast then return modern.playerCast end

local API = hs.UI
local T = dofile("lib/theme.lua")
local UF = dofile("lib/unit_frames.lua")
local M = { window = "CastingWindow" }
local HAS_PULSING = API.Supports and API.Supports("character", "PulsingSong")
local shared = dofile("lib/frame_shared.lua")
local state = {}

-- Read once a frame for the Player row and the Cast frame, with what it read for both (lib/frame_shared.lua).
local function readState()
  local casting = API.windows.Shown(M.window)
  state.casting, state.fraction, state.name, state.remaining, state.pulsing = casting, 0, nil, nil, nil
  if casting then
    local left, _, raw = API.character.Gauge(7)
    if left and raw ~= -1 then state.fraction = 1 - left end
    state.name = API.character.Label(134)
    local remaining = API.windows.Text(M.window, "Hailstone_CastTimeRemaining")
    state.remaining = tonumber(remaining)
  elseif HAS_PULSING then
    local _, name = API.character.PulsingSong()
    if name and name ~= "" then state.pulsing = name end
  end
  return state
end
function M.State() return shared(state, readState) end

-- Stock and Casting show the bar while a spell is cast, as RoF2's CastingWindow. Always (the empty bar kept between
-- casts) and a pulsing song after its first cast are Hailstone extensions: RoF2's window shows only during the cast
-- itself. The former Player menu's Always show cast bar is Cast's default for castMode (lib/unit_frames.lua).
function M.Visible(cfg, cast)
  local mode = cfg.castMode
  return mode ~= "Never" and
    (cast.casting or (cfg.showPulsingSongs and cast.pulsing ~= nil) or mode == "Always")
end

function M.Shown(cfg, cast, arrange)
  return arrange or (UF.Allowed(cfg) and M.Visible(cfg, cast))
end

function M.Layout(cfg, cast, width, layout)
  local entries = layout and layout.castEntries or { { id = "cast" } }
  local entry = entries[1]
  local pulse = cfg.showPulsingSongs and cast.pulsing
  local name = cfg.showCastName and (cast.name or pulse) or nil
  local time
  if cfg.showCastTime then
    if cast.remaining then
      local tenths = math.ceil(cast.remaining / 100)
      if entry.tenths ~= tenths then entry.tenths, entry.time = tenths, string.format("%.1fs", tenths / 10) end
      time = entry.time
    elseif pulse then time = "Pulsing" end
  end
  local bar = cfg.bars.cast
  local combined = bar.readout == "Spell and time" and bar.readoutPlace ~= "Name row"
  entry.fraction = pulse and 1 or cast.fraction
  if entry.combined ~= combined or entry.castName ~= name or entry.castTime ~= time then
    entry.combined, entry.castName, entry.castTime = combined, name, time
    entry.value = combined and (name and time and (name .. "   " .. time) or name or time) or nil
  end
  local heading = not combined and (cfg.showCastName or cfg.showCastTime or bar.readoutPlace == "Name row")
  layout = UF.Layout(cfg, entries, width, layout)
  layout.castEntries = entries
  layout.heading = heading and 16 or 0
  layout.height = layout.height + layout.heading
  layout.name = name
  local readout = UF.HeaderText(cfg, entry)
  if layout.lastTime ~= time or layout.lastReadout ~= readout then
    layout.lastTime, layout.lastReadout = time, readout
    layout.readout = time and readout and (readout .. "   " .. time) or time or readout
  end
  return layout
end

function M.Draw(cfg, layout, x, y, s, prefix)
  local fraction = layout.castEntries[1].fraction
  -- Clear the fill animation when progress drops at the end of a cast or the start of the next one.
  if layout.drawnFraction == nil or fraction < layout.drawnFraction then UF.Reset(prefix) end
  layout.drawnFraction = fraction
  local readout = layout.readout
  if layout.heading > 0 then
    local width = layout.width * s
    local font = cfg.textSize == "Large" and T.font.normal or cfg.textSize == "Small" and T.font.tiny or T.font.small
    local _, th = T.TextSize("Ag", font)
    local ty = y + (layout.heading * s - th) / 2
    local reserve = 0
    if readout then
      readout = UF.Fit(layout, "readout", readout, width * (layout.name and 0.45 or 1), font, s)
      reserve = T.Text(x + width, ty, readout, cfg.textColor, font, "right") + 5 * s
    end
    if layout.name then T.Text(x, ty, UF.Fit(layout, "name", layout.name, width - reserve, font, s), cfg.textColor, font) end
  end
  UF.Draw(cfg, layout, x, y + layout.heading * s, s, prefix)
end

modern.playerCast = M
return M
