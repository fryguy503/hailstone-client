-- Managed HUD elements inherit settings. The native renderers read
-- these same per-character keys in UiHost::global_idle_fade.
if modernIdleFade then return modernIdleFade end
local Fade = {
  modes = { "Use global", "Custom", "Off" },
  fields = {
    { "fade", false }, { "fadeOpacity", 20, 0, 100 }, { "fadeDelay", 3000, 0, 30000 },
    { "fadeHover", true }, { "fadeChange", true }, { "fadeDuration", 500, 0, 3000 },
    { "fadeCombat", false }, { "fadeTarget", false }, { "fadePet", false },
  },
  keys = {},
}
for _, field in ipairs(Fade.fields) do Fade.keys[field[1]] = "hud.idleFade." .. field[1] end

local function readFields(values, keys, first)
  for i = first, #Fade.fields do
    local key, default, low, high = table.unpack(Fade.fields[i])
    local raw = ui.GetSetting(keys[key])
    if low then
      values[key] = math.max(low, math.min(high, math.tointeger(raw) or default))
    elseif default then values[key] = raw ~= "0"
    else values[key] = raw == "1" end
  end
end

local global = { uiGlobal = true }
local lastRevision, lastOwner
function Fade.global()
  local revision, owner = ui.StateRevision(true)
  if revision == lastRevision and owner == lastOwner then return global end
  lastRevision, lastOwner = revision, owner
  readFields(global, Fade.keys, 1)
  return global
end

-- An absent parent means the UI default. False is a disabled intermediate
-- level, so bars following it cannot fall through to an enabled UI default.
function Fade.resolve(config, parent, legacy)
  local mode = config and config.fadeMode
  if mode == "Off" then return nil end
  if mode == "Custom" or (not mode and config and config.fade) then return config end
  if legacy then return nil end
  if parent ~= nil then return parent or nil end
  local defaults = Fade.global()
  return defaults.fade and defaults or nil
end

-- Chat slots and HUD frames with their own menus use the same per-window keys.
local Frame = {}
Frame.__index = Frame
function Fade.frame(window)
  return setmetatable({ window = window, revision = -1,
    keys = { fadeMode = "hud.idleFade." .. window, legacy = "hud.fades." .. window } }, Frame)
end

function Frame:read()
  local revision, owner = ui.StateRevision(true)
  if self.revision == revision and self.owner == owner then return self end
  self.revision, self.owner = revision, owner
  local keys = self.keys
  local mode = ui.GetSetting(keys.fadeMode)
  -- A saved 1 was an enabled chat override, 0 was the default.
  self.fadeMode = (mode == "1" or mode == "Custom") and "Custom" or mode == "Off" and "Off" or "Use global"
  self.legacy = self.fadeMode == "Use global" and ui.GetSetting(keys.legacy) == "1"
  if self.fadeMode == "Custom" then
    if not keys.fadeHover then
      for i = 2, #Fade.fields do
        local key = Fade.fields[i][1]
        keys[key] = "hud." .. key .. "." .. self.window
      end
    end
    readFields(self, keys, 2)
  end
  return self
end

function Frame:apply(opts)
  self:read()
  opts.idleFade = Fade.resolve(self, nil, self.legacy)
  opts.fadeOff = self.fadeMode == "Off"
end

local function toggle(c, key, label)
  local value, changed = ui.Checkbox(label, c[key])
  if changed then ui.SetSetting(c.keys[key], value) end
end

local function slider(c, key, label, max)
  ui.SetNextItemWidth(150)
  local value, changed = ui.SliderInt(label, c[key], 0, max)
  if changed then ui.SetSetting(c.keys[key], value) end
end

function Frame:menu()
  if not ui.BeginMenu("Idle fading") then return end
  for _, mode in ipairs(Fade.modes) do
    if ui.MenuItem(mode, self.fadeMode == mode and not self.legacy) then
      if mode == "Use global" then ui.SetSetting(self.keys.legacy, false) end
      ui.SetSetting(self.keys.fadeMode, mode)
    end
  end
  if ui.MenuItem("Window Fades", self.legacy) then
    ui.SetSetting(self.keys.legacy, true)
    ui.SetSetting(self.keys.fadeMode, "Use global")
  end
  if ui.IsItemHovered() then ui.SetTooltip("Use the hover fade in Options > Interface > Windows.") end
  if self.fadeMode == "Custom" then
    ui.Separator()
    slider(self, "fadeOpacity", "Idle opacity (%)", 100)
    slider(self, "fadeDelay", "Stay visible (ms)", 30000)
    slider(self, "fadeDuration", "Fade duration (ms)", 3000)
    toggle(self, "fadeHover", "Show on hover")
    toggle(self, "fadeChange", "Show on change")
    toggle(self, "fadeCombat", "In combat")
    toggle(self, "fadeTarget", "Have a target")
    toggle(self, "fadePet", "Have a pet")
  end
  ui.EndMenu()
end

modernIdleFade = Fade
return Fade
