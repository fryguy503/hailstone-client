-- The Modern manager stages presentation changes for Actions and Discipline.
-- Keep the records shared with the HUD and refresh them only when settings change.
if modernActionWindows then return modernActionWindows end

local API = hs.UI
local Fade = dofile("lib/idle_fade.lua")
local Settings = {}
local EMPTY = {}
local revision = API.hotbars and API.hotbars.SettingsRevision or ui.MemoFrame
local THEME = rawget(_G, "modern_palettes") -- (lib/theme.lua's one copy of the palettes, else loaded here)
if not THEME then
  THEME = dofile("lib/palettes.lua")
  modern_palettes = THEME
end
local themes = { [""] = true }
for _, palette in ipairs(THEME.list) do themes[palette.id] = true end

local common = {
  { "gap", 6, 0, 16 }, { "borders", true },
  { "theme", "", themes }, { "opacity", 100, 30, 100 }, { "positionLocked", false },
  { "fadeMode", "Use global" }, table.unpack(Fade.fields, 2),
}
local grids = { [0] = true, [2] = true, [4] = true, [8] = true }
local entries = {
  { window = "CombatAbilityWnd", fields = {
    { "grid", 0, grids }, { "height", 0, 30, 64 }, { "numbers", true }, { "overlay", true }, { "timers", true },
  } },
  { window = "ActionsWindow", fields = { { "width", 0, 64, 180 }, { "height", 0, 24, 64 } } },
}
local byWindow = {}
for _, entry in ipairs(entries) do
  local window, fields = entry.window, entry.fields
  for _, field in ipairs(common) do fields[#fields + 1] = field end
  entry.byName, entry.applied, entry.view, entry.keys = {}, {}, {}, {}
  entry.geometry = { "hud.pos." .. window, "hud.size." .. window, "hud.scale." .. window }
  entry.oldFade = "hud.actionWindow." .. window .. ".fade"
  entry.frameFade = "hud.fades." .. window
  entry.resetRevision = 0
  for _, field in ipairs(fields) do
    local key = field[1]
    entry.byName[key] = field
    entry.keys[key] = key == "opacity" and ("hud.alpha." .. window) or ("hud.actionWindow." .. window .. "." .. key)
  end
  byWindow[window] = entry
end

local function normalize(field, value)
  local key, default, min, max = table.unpack(field)
  if key == "theme" then return themes[value] and value or default end
  if key == "fadeMode" then
    for _, mode in ipairs(Fade.modes) do if mode == value then return mode end end
    return default
  end
  if type(default) == "boolean" then
    if value == true or value == "1" then return true end
    if value == false or value == "0" then return false end
    return default
  end
  local n = tonumber(value)
  if not n or n ~= n then return default end
  if key == "grid" then return grids[n] and n or default end
  if default == 0 and n == 0 then return 0 end
  return math.floor(math.max(min, math.min(max, n)) + 0.5)
end

local function refresh(entry)
  local current = revision()
  if entry.revision == current then return end
  entry.revision = current
  for _, field in ipairs(entry.fields) do
    local key = field[1]
    local raw = ui.GetSetting(entry.keys[key])
    if key == "opacity" then raw = (tonumber(raw) or 1) * 100 end
    if key == "fadeMode" and (not raw or raw == "") and ui.GetSetting(entry.oldFade) == "1" then raw = "Custom" end
    local value = normalize(field, raw)
    entry.applied[key], entry.view[key] = value, value
    if entry.draft and entry.draft[key] ~= nil then entry.view[key] = entry.draft[key] end
  end
  entry.view.legacyFade = ui.GetSetting(entry.frameFade) == "1"
end

function Settings.get(window)
  local entry = byWindow[window]
  refresh(entry)
  return entry.view, entry.resetRevision
end

-- hud.Dialog asks for these settings only while the window is shown.
function Settings.dialog(opts)
  opts.managedSettings = function(window)
    local settings, reset = Settings.get(window)
    opts.idleFade = Fade.resolve(settings, nil, settings.legacyFade)
    opts.fadeOff = settings.fadeMode == "Off"
    return settings, reset
  end
  return opts
end

function Settings.update(window, key, value)
  local entry = byWindow[window]
  refresh(entry)
  value = normalize(entry.byName[key], value)
  if value == entry.view[key] then return end
  entry.view[key] = value
  if value == entry.applied[key] then
    entry.draft[key] = nil
    if next(entry.draft) == nil then entry.draft = nil end
  else
    if not entry.draft then entry.draft = {} end
    entry.draft[key] = value
  end
end

function Settings.reset(window)
  local entry = byWindow[window]
  for _, field in ipairs(entry.fields) do Settings.update(window, field[1], field[2]) end
  for _, key in ipairs(entry.geometry) do
    if ui.GetSetting(key, "") ~= "" then entry.resetGeometry = true break end
  end
end

function Settings.dirty()
  for _, entry in ipairs(entries) do
    if entry.draft or entry.resetGeometry then return true end
  end
  return false
end

function Settings.revert()
  for _, entry in ipairs(entries) do
    if entry.draft or entry.resetGeometry then entry.revision = nil end
    entry.draft, entry.resetGeometry = nil, nil
  end
end

-- Use the manager's undo log and flush with its other changes. Keep the draft on a failed apply.
function Settings.stage(put)
  for _, entry in ipairs(entries) do
    for key, value in pairs(entry.draft or EMPTY) do
      if key == "opacity" then
        value = value / 100
      elseif type(value) == "boolean" then
        value = value and "1" or "0"
      end
      local ok, message = put(entry.keys[key], value)
      if not ok then return false, message end
    end
    if entry.resetGeometry then
      for _, key in ipairs(entry.geometry) do
        local ok, message = put(key, "")
        if not ok then return false, message end
      end
    end
  end
  return true
end

function Settings.commit()
  for _, entry in ipairs(entries) do
    if entry.resetGeometry then entry.resetRevision = entry.resetRevision + 1 end
  end
  Settings.revert()
end

modernActionWindows = Settings
return Settings
