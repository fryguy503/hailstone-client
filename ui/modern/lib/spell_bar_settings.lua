-- One applied record for CastSpellWnd and a separate, sparse manager draft.
-- Existing frame-menu preferences keep their original keys and on-disk units.
if modernSpellBarSettings then return modernSpellBarSettings end

local Settings = {}
local Fade = dofile("lib/idle_fade.lua")
local revision = hs.UI.hotbars and hs.UI.hotbars.SettingsRevision or ui.StateRevision
local defaults = {
  direction = "Horizontal", wrap = 0, size = 40, gap = 5, names = false, book = "After gems",
  placement = "Right of icon", lines = "One line", fontSize = 13, align = "Auto", bold = false,
  fillNames = false, barWidth = 0, tileWidth = 0, anchor = "Center", inside = "Center",
  theme = "Use Modern", opacity = 100, shape = "Rounded", borders = "Spell color", background = true,
  resize = false, tip = 20, overlay = "Shade", strength = 62, shade = "#000000",
  timers = false, digits = 40, clock = "White", flash = false,
  numbers = false, numAnchor = "Top left", numX = 0, numY = 0, numSize = 11, numColor = "#ffffff",
  scheme = "RoF2 target", outline = false, tinted = false, tint = 27, colorText = false, areaOverride = true,
  good = "#64b8ff", bad = "#ff646c", area = "#ffbb55", lock = false, favorites = false, stars = "",
}
local horizontal = { "Left", "Center", "Right" }
local options = {
  placement = { "Left of icon", "Right of icon", "Above icon", "Below icon" },
  lines = { "One line", "Two lines", "Three lines", "Word wrap" }, align = { "Auto", "Left", "Center", "Right" },
  anchor = horizontal, inside = horizontal,
  numAnchor = { "Top left", "Top center", "Top right", "Middle left", "Center", "Middle right",
    "Bottom left", "Bottom center", "Bottom right" },
  scheme = { "RoF2 target", "Spell effect", "Icon palette" }, direction = { "Horizontal", "Vertical" },
  book = { "After gems", "Dock right", "Dock left" }, shape = { "Rounded", "Square", "Circle" },
  theme = { "Use Modern", "Midnight", "Charcoal", "Daylight", "High Contrast", "Ember", "Verdant", "Amethyst", "Rose" },
  borders = { "Spell color", "Theme", "None" }, overlay = { "Sweep", "Shade", "None" },
  clock = { "White", "Gold", "Theme" },
}
local ranges = {
  wrap = { 0, 13 }, size = { 22, 64 }, gap = { 0, 16 }, fontSize = { 10, 20 },
  barWidth = { 0, 960 }, tileWidth = { 0, 250 }, opacity = { 15, 100 }, tip = { 10, 30 },
  strength = { 20, 90 }, digits = { 30, 50 }, tint = { 10, 60 }, numSize = { 9, 18 },
  numX = { -20, 20 }, numY = { -20, 20 },
}
Settings.defaults, Settings.options, Settings.ranges = defaults, options, ranges

local layouts = {
  { direction = "Horizontal", wrap = 0, size = 40, gap = 5, names = false, book = "After gems" },
  { direction = "Horizontal", wrap = 6, size = 48, gap = 6, names = false, book = "Dock right" },
  { direction = "Horizontal", wrap = 4, size = 44, gap = 5, names = false, book = "Dock right" },
  { direction = "Vertical", wrap = 6, size = 38, gap = 5, names = true, book = "Dock right",
    placement = "Right of icon", fontSize = 13, lines = "Two lines", tileWidth = 170 },
  { direction = "Horizontal", wrap = 6, size = 40, gap = 4, names = true, book = "Dock right",
    placement = "Below icon", lines = "Word wrap", fontSize = 12, tileWidth = 68 },
  { direction = "Horizontal", wrap = 1, size = 40, gap = 5, names = true, book = "After gems",
    placement = "Right of icon", lines = "Word wrap", fontSize = 12, tileWidth = 160, barWidth = 320, inside = "Left" },
}
Settings.layouts = layouts
local function with(base, changes)
  for key, value in pairs(base) do if changes[key] == nil then changes[key] = value end end
  return changes
end
local looks = {
  {},
  { wrap = 6, size = 32, gap = 3, book = "Dock right", timers = true, overlay = "Sweep",
    numbers = true, numSize = 10, strength = 72 },
  with(layouts[6], { fillNames = true, tinted = true, numbers = true, timers = true, overlay = "Sweep", flash = true }),
  { wrap = 2, size = 43, gap = 7, names = true, fontSize = 17, bold = true, lines = "Word wrap",
    book = "Dock right", tileWidth = 202, fillNames = true, theme = "High Contrast", tip = 26,
    timers = true, digits = 47, strength = 80, clock = "Gold", borders = "Theme" },
  { wrap = 4, size = 54, gap = 5, book = "Dock right", shape = "Square", scheme = "Spell effect",
    numbers = true, numSize = 12, timers = true, digits = 47, strength = 78, clock = "Gold",
    overlay = "Sweep", shade = "#170c22", flash = true },
  with(layouts[5], { wrap = 4, size = 42, gap = 6, fontSize = 13, tileWidth = 100, shape = "Circle",
    theme = "Amethyst", tinted = true, tint = 21, tip = 22 }),
  { direction = "Vertical", size = 34, gap = 3, background = false, numbers = true,
    numSize = 10, strength = 72, tip = 22 },
}
for _, look in ipairs(looks) do with(defaults, look) end

local legacy = {
  direction = "vertical", names = "gemNames", background = "gemHideBackground", resize = "gemResize",
  wrap = "gemWrap", size = "icon", tip = "gemTipSize", lock = "lock", opacity = "alpha",
}
local keys = { favorites = "spellbar.favorites", stars = "spellbar.stars" }
local keep = { anchor = true, lock = true, favorites = true, stars = true }
local fade = { fadeMode = true }
defaults.fadeMode, options.fadeMode, keep.fadeMode = "Use global", Fade.modes, true
for i = 2, #Fade.fields do
  local field = Fade.fields[i]
  local key, default, low, high = table.unpack(field)
  defaults[key], keep[key], fade[key] = default, true, true
  if low then ranges[key] = { low, high } end
end
local visual = {}
for key in pairs(defaults) do
  keys[key] = keys[key] or (legacy[key] and ("hud." .. legacy[key] .. ".CastSpellWnd") or ("hud.spellBar." .. key))
  if not keep[key] then visual[#visual + 1] = key end
end

local function normalize(key, value)
  local default = defaults[key]
  if value == nil or value == "" then return default end
  if type(default) == "boolean" then
    if value == true or value == "1" then return true end
    if value == false or value == "0" then return false end
  elseif ranges[key] then
    local n, limits = tonumber(value), ranges[key]
    if not n or n ~= n then return default end
    if (key == "size" or key == "wrap") and not math.tointeger(n) then return default end
    if key == "tip" and (not math.tointeger(n) or n < limits[1] or n > limits[2]) then return default end
    return math.floor(math.max(limits[1], math.min(limits[2], n)) + 0.5)
  elseif options[key] then
    for _, choice in ipairs(options[key]) do if value == choice then return choice end end
  elseif key == "stars" then
    if type(value) == "string" then return value end
  elseif type(value) == "string" and value:match("^#%x%x%x%x%x%x$") then
    return value:lower()
  end
  return default
end

local function encode(key, value)
  if key == "direction" then value = value == "Vertical"
  elseif key == "background" then value = not value
  elseif key == "opacity" then return value / 100
  elseif key == "wrap" and value == 0 then return "" end
  if type(value) == "boolean" then return value and "1" or "0" end
  return value
end

local records, view, changes = {}, { version = 0 }, {}
local applied, last, restore
local versions = 0 -- one count for every owner's settings and the draft: a layout kept by version never meets another's
local function custom(s)
  for key, value in pairs(defaults) do
    if not legacy[key] and not fade[key] and key ~= "favorites" and key ~= "stars" and s[key] ~= value then return true end
  end
  return false
end

-- A covered window runs this module with its add-on's settings owner.
function Settings.get()
  local current = revision()
  local _, owner = ui.StateRevision(true)
  local key = owner or false
  local record = records[key]
  if not record then
    record = { version = 0 }
    records[key] = record
  end
  if current == record.revision then return record end
  record.revision = current
  for key in pairs(defaults) do
    local raw = ui.GetSetting(keys[key])
    if key == "fadeMode" and (not raw or raw == "") and ui.GetSetting("hud.spellBar.fade") == "1" then raw = "Custom" end
    if key == "direction" then raw = raw == "1" and "Vertical" or "Horizontal"
    elseif key == "background" then raw = raw ~= "1"
    elseif key == "opacity" then raw = (tonumber(raw) or 1) * 100 end
    record[key] = normalize(key, raw)
  end
  versions = versions + 1
  record.version = versions
  record.legacyFade = ui.GetSetting("hud.fades.CastSpellWnd") == "1"
  record.custom = custom(record)
  return record
end

local function refresh()
  local record = Settings.get()
  if applied == record and last == record.version then return end
  applied, last = record, record.version
  for key in pairs(defaults) do
    view[key] = changes[key]
    if view[key] == nil then view[key] = applied[key] end
  end
  versions = versions + 1
  view.version = versions
  view.legacyFade = record.legacyFade
  view.custom = custom(view)
end

function Settings.draft() refresh() return view end
function Settings.invalidate()
  for _, record in pairs(records) do record.revision = nil end
  last = nil
end

-- The HUD's context menu changes one setting immediately, without applying any manager edits.
function Settings.save(key, value)
  ui.SetSetting(keys[key], encode(key, normalize(key, value)))
  Settings.invalidate()
end

local function set(key, value)
  if view[key] == value then return end
  versions = versions + 1
  view.version = versions
  view[key] = value
  if value == applied[key] then changes[key] = nil else changes[key] = value end
end
function Settings.update(key, value)
  refresh()
  set(key, normalize(key, value))
  view.custom = custom(view)
end

function Settings.layout(index)
  refresh()
  set("barWidth", 0)
  set("tileWidth", 0)
  set("inside", "Center")
  for key, value in pairs(layouts[index]) do set(key, value) end
  view.custom = custom(view)
end

function Settings.matching(s)
  for i, look in ipairs(looks) do
    local same = true
    for _, key in ipairs(visual) do
      if s[key] ~= look[key] then same = false break end
    end
    if same then return i end
  end
end
local function applyStyle(style)
  for _, key in ipairs(visual) do set(key, style[key]) end
  view.custom = custom(view)
end
function Settings.preset(index)
  refresh()
  if not looks[index] then return end
  if not Settings.matching(view) then
    restore = {}
    for _, key in ipairs(visual) do restore[key] = view[key] end
  end
  applyStyle(looks[index])
end
function Settings.canRestore() return restore ~= nil end
function Settings.restore()
  refresh()
  if restore then applyStyle(restore) restore = nil end
end
function Settings.reset()
  Settings.preset(1)
  for key in pairs(fade) do set(key, defaults[key]) end
end

local indices = { {}, {} }
local function stars(current)
  local values = current and Settings.get() or Settings.draft()
  local source, index = values.stars, indices[current and 1 or 2]
  if source ~= index.source then
    index.source, index.count, index.ids = source, 0, {}
    for token in source:gmatch("[^,]+") do
      local id = math.tointeger(token)
      if id and id > 0 and not index.ids[id] then
        index.ids[id] = true
        index.count = index.count + 1
      end
    end
  end
  return index
end
function Settings.isStar(id, current) return stars(current).ids[id] == true end
function Settings.starCount(current) return stars(current).count end
function Settings.star(id)
  if not math.tointeger(id) or id <= 0 then return end
  local ids, removed = {}, false
  refresh()
  for token in view.stars:gmatch("[^,]+") do
    if tonumber(token) == id then removed = true else ids[#ids + 1] = token end
  end
  if not removed then ids[#ids + 1] = tostring(id) end
  Settings.update("stars", table.concat(ids, ","))
end

function Settings.dirty() return next(changes) ~= nil end
function Settings.stage(put)
  for key, value in pairs(changes) do
    local ok, message = put(keys[key], encode(key, value))
    if not ok then return false, message end
  end
  return true
end
function Settings.revert()
  changes, restore = {}, nil
  Settings.invalidate()
end
Settings.commit = Settings.revert
modernSpellBarSettings = Settings
return Settings
