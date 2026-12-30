-- The settings of a Modern buff or song tray are one character layout record.
if modern_buff_config then return modern_buff_config end

local C = {}
local API = hs.UI
local BUFF, SONG = "BuffWindow", "ShortDurationBuffWindow"
C.Windows = { BUFF, SONG }
C.Scenarios = { {"mixed", "Mixed effects"}, {"raid", "Raid load"}, {"bard", "Bard rotation"},
                {"cure", "Cures needed"}, {"empty", "No effects"} }

function C.Title(window) return window == SONG and "Song Bar" or "Buff Bar" end
function C.Capacity(window) return window == SONG and 20 or 42 end
function C.ShowsEmptySlots(config)
  return config.emptySlots and config.sort == "slot" and config.filter == "all" and not config.hidePermanent
end

local function put(target, changes)
  for key, value in pairs(changes or {}) do target[key] = value end
  return target
end

local function check(key, label, default, enabled)
  return {key = key, label = label, type = "checkbox", default = default, enabled = enabled}
end
local function choice(key, label, default, options, enabled)
  return {key = key, label = label, type = "select", default = default, options = options, enabled = enabled}
end
local function range(key, label, default, min, max, enabled, window)
  return {key = key, label = label, type = "range", default = default, min = min, max = max, enabled = enabled, window = window}
end
local function color(key, label, default, enabled)
  return {key = key, label = label, type = "color", default = default, enabled = enabled}
end
local function field_text(key, label, default, enabled)
  return {key = key, label = label, type = "text", default = default, enabled = enabled}
end
local function group(name, ...) return {name = name, fields = {...}} end
local function page(name, ...) return {name = name, groups = {...}} end
local function on(key) return function(d) return d[key] end end
local function is(key, value) return function(d) return d[key] == value end end
local function positioned(fields, key, label, enabled)
  fields[#fields + 1] = range(key .. "X", label .. " horizontal offset", 0, -28, 28, enabled)
  fields[#fields + 1] = range(key .. "Y", label .. " vertical offset", 0, -24, 24, enabled)
  return table.unpack(fields)
end

local align = {{"left", "Left"}, {"center", "Center"}, {"right", "Right"}}
local outside = {{"inline", "Beside name"}, {"above", "Above name line"}, {"below", "Below name line"},
                 {"leading", "Left of row"}, {"trailing", "Right of row"}}
local corners = {{"icon-tl", "Icon top left"}, {"icon-tr", "Icon top right"}, {"icon-bl", "Icon bottom left"},
                 {"icon-br", "Icon bottom right"}, {"icon-center", "Icon center"}}
local badges = {table.unpack(corners)}
for _, v in ipairs(outside) do badges[#badges + 1] = v end
local timer_corners = {{"icon-bottom", "Icon bottom edge"}, table.unpack(corners)}
local slot_corners = {table.unpack(corners)}
for i = 1, 3 do slot_corners[#slot_corners + 1] = outside[i] end
slot_corners[#slot_corners + 1] = {"leading", "Left slot column"}
slot_corners[#slot_corners + 1] = {"trailing", "Right slot column"}
local function uses_timer(d) return d.timer ~= "off" end
local function has_time(d)
  return uses_timer(d) or (d.progress and (d.trackText == "time" or d.trackText == "split" or d.trackText == "custom"))
end
local function has_copy(d) return d.progress and d.trackText ~= "off" end
local function has_size(d) return d.layout == "list" or d.layout == "bars" end
local function has_counters(d) return d.cures or d.hits end
local function custom_width(d) return d.progress and d.trackWidth == "custom" end
local function uses_status_colors(d) return d.highlight or (d.progress and d.trackFillSource == "status") end

C.Pages = {
  page("Layout",
    group("Geometry", choice("layout", "Display style", "grid", {{"grid", "Wrapped grid"}, {"strip", "Horizontal strip"},
      {"rail", "Vertical rail"}, {"list", "Spell list"}, {"bars", "Duration bars"}}),
      range("iconSize", "Icon size", 34, 18, 64), range("wrap", "Icons per row", 14, 1, 20, is("layout", "grid")),
      range("width", "List width", 268, 100, 400, has_size), range("gap", "Spacing", 4, 0, 16),
      range("padding", "Panel padding", 6, 0, 20)),
    group("Order and slots", choice("direction", "Growth direction", "forward", {{"forward", "Forward"}, {"reverse", "Reverse"}}),
      choice("sort", "Sort effects", "slot", {{"slot", "Slot order"}, {"expiry", "Shortest first"}, {"name", "Spell name"},
        {"detrimental", "Detrimental first"}, {"hits", "Limited-use hits first"}}),
      check("emptySlots", "Show empty slots", false),
      range("maxVisibleSlots", "Maximum Visible Slots", C.Capacity(BUFF), 10, C.Capacity(BUFF), C.ShowsEmptySlots, BUFF),
      check("slotNumbers", "Show slot numbers", false))),
  page("Element Positions",
    group("Slot number", positioned({check("slotNumbers", "Show slot numbers", false),
      choice("slotPlace", "Slot number position", "icon-tl", slot_corners, on("slotNumbers")),
      range("slotSize", "Slot text size", 9, 7, 18, on("slotNumbers")), color("slotColor", "Slot text", "#c0cada", on("slotNumbers")),
      color("slotBackground", "Slot background", "#101824", on("slotNumbers"))}, "slot", "Slot", on("slotNumbers"))),
    group("Timer", positioned({choice("timer", "Standalone timer", "below", {{"off", "Hidden"}, {"below", "Outside icon"}, {"overlay", "On icon"}}),
      choice("timerOutside", "Outside timer position", "inline", outside, is("timer", "below")),
      choice("timerOverlay", "Icon timer position", "icon-bottom", timer_corners, is("timer", "overlay")),
      range("timerBgOpacity", "Icon timer background opacity (%)", 50, 0, 100, is("timer", "overlay"))}, "timer", "Timer", uses_timer)),
    group("Spell icon", positioned({choice("iconOrder", "Icon order", "start", {{"start", "Before text"}, {"end", "After text"}})}, "icon", "Icon")),
    group("Spell name", positioned({check("names", "Show spell names", false),
      choice("namePlace", "Name position", "inline", {{"inline", "Main line"}, {"above", "Above main line"}, {"below", "Below main line"}}, on("names")),
      choice("nameAlign", "Name alignment", "auto", {{"auto", "Match layout"}, table.unpack(align)}, on("names"))}, "name", "Name", on("names"))),
    group("Cure badge", positioned({choice("curePlace", "Cure badge position", "icon-tr", badges, on("cures"))}, "cure", "Cure badge", on("cures"))),
    group("Hit badge", positioned({choice("hitsPlace", "Hit badge position", "icon-tl", badges, on("hits")),
      range("hitsBgOpacity", "Hit badge background opacity (%)", 50, 0, 100, on("hits"))}, "hits", "Hit badge", on("hits"))),
    group("Status symbol", positioned({choice("symbolPlace", "Status symbol position", "icon-bl", badges, on("statusSymbols"))}, "symbol", "Status symbol", on("statusSymbols"))),
    group("Title", positioned({choice("titleAlign", "Title alignment", "left", align, on("title"))}, "title", "Title", on("title"))),
    group("Active count", positioned({choice("countPlace", "Active count position", "header", {{"header", "In header"}, {"footer", "Below effects"}}, on("count")),
      choice("countAlign", "Active count alignment", "right", align, on("count"))}, "count", "Active count", on("count")))),
  page("Duration Bars",
    group("Bar geometry", positioned({check("progress", "Show duration bars", false),
      choice("trackWidth", "Bar width", "content", {{"content", "Text area"}, {"row", "Entire spell row"}, {"custom", "Custom share of row"}}, on("progress")),
      range("trackPercent", "Custom width (%)", 75, 20, 100, custom_width),
      choice("trackPlace", "Bar position", "below", {{"above", "Above"}, {"behind", "Behind"}, {"below", "Below"}}, on("progress")),
      choice("trackAlign", "Bar alignment", "left", align, custom_width), range("trackHeight", "Bar height", 4, 2, 34, on("progress")),
      range("trackRadius", "Track corner radius", 2, 0, 14, on("progress"))}, "track", "Bar", on("progress"))),
    group("Overlay text", positioned({choice("trackText", "Text on bar", "off", {{"off", "None"}, {"split", "Name left, timer right"},
      {"name", "Spell name"}, {"time", "Time remaining"}, {"custom", "Custom template"}}, on("progress")),
      field_text("trackTemplate", "Template {slot} {name} {time}", "{slot} {name} · {time}", function(d) return d.progress and d.trackText == "custom" end),
      choice("trackTextAlign", "Overlay alignment", "left", align, function(d) return has_copy(d) and d.trackText ~= "split" end),
      range("trackTextSize", "Overlay text size", 11, 7, 20, has_copy), range("trackTextInset", "Overlay text padding", 6, 0, 36, has_copy),
      check("trackDualContrast", "Change text color over fill", true, has_copy),
      color("trackFilledText", "Text over filled area", "#0e2437", function(d) return has_copy(d) and d.trackDualContrast end),
      color("trackEmptyText", "Text over empty area", "#eaf4ff", has_copy)}, "trackText", "Overlay text", has_copy)),
    group("Fill and track", choice("trackDirection", "Drain direction", "ltr", {{"ltr", "Toward left"}, {"rtl", "Toward right"},
      {"ttb", "Toward top"}, {"btt", "Toward bottom"}}, on("progress")),
      choice("trackFillSource", "Fill color source", "fixed", {{"fixed", "Fixed color"}, {"status", "Spell status"}}, on("progress")),
      color("trackFill", "Fixed fill color", "#90b8e7", function(d) return d.progress and d.trackFillSource == "fixed" end),
      color("trackEmpty", "Empty track color", "#28394f", on("progress")), check("trackWarn", "Use warning color at expiry", true, on("progress")),
      check("trackPermanent", "Track for permanent effects", false, on("progress")))),
  page("Appearance",
    group("Panel", check("title", "Show title bar", false), check("background", "Show panel background", false),
      color("bgColor", "Panel color", "#111c2a", on("background")), color("borderColor", "Panel border color", "#546c85", on("background")),
      range("bgOpacity", "Background opacity (%)", 91, 0, 100, on("background")), range("opacity", "Bar opacity (%)", 100, 25, 100),
      range("radius", "Panel corner radius", 6, 0, 16, on("background"))),
    group("Icons", range("iconRadius", "Icon corner radius", 4, 0, 16), range("iconBorder", "Icon border width", 2, 1, 4))),
  page("Status Colors", group("Spell status", check("highlight", "Highlight spell status", true),
    choice("statusStyle", "Highlight style", "outline", {{"outline", "Outline"}, {"glow", "Glow"}, {"tint", "Tint"}}, on("highlight")),
    color("good", "Beneficial color", "#64b8ff", uses_status_colors), color("bad", "Detrimental color", "#ff646c", uses_status_colors),
    check("statusSymbols", "Show + / − symbols", false))),
  page("Timers & Text",
    group("Spell names and tooltips", check("names", "Show spell names", false), range("nameSize", "Name text size", 12, 8, 18, on("names")),
      color("textColor", "Name and title color", "#e7f1ff"), check("tooltips", "Show spell tooltips", true),
      check("tooltipSlot", "Slot numbers in tooltips", false, on("tooltips"))),
    group("Remaining time", choice("timerFormat", "Time format", "short", {{"short", "Compact"}, {"clock", "Clock"}, {"seconds", "Seconds"}}, has_time),
      choice("timerFont", "Timer font", "ui", {{"ui", "Interface"}, {"mono", "Monospace"}}, uses_timer),
      range("timerSize", "Timer text size", 11, 8, 18, uses_timer), color("timerColor", "Timer color", "#eef4fc", uses_timer), check("permanent", "Mark permanent effects", false, has_time)),
    group("Expiry warning", choice("warning", "Warning style", "off", {{"off", "Off"}, {"text", "Timer color"},
      {"outline", "Timer + dashed outline"}, {"pulse", "Timer + pulsing outline"}}), range("warnAt", "Warn at or below (seconds)", 10, 1, 60),
      color("warnColor", "Warning color", "#ffd077"))),
  page("Counters",
    group("What to show", check("cures", "Cure counters remaining", true), check("hits", "Limited-use hits remaining", true),
      check("count", "Active slot summary", false), choice("countFormat", "Slot summary", "active", {{"active", "Active count"}, {"tracked", "Active / tracked"}}, on("count"))),
    group("Badges", choice("counterLabel", "Badge labels", "number", {{"typed", "Type and value"}, {"number", "Value only"}}, has_counters),
      range("counterSize", "Counter text size", 10, 8, 16, has_counters), color("counterColor", "Counter text color", "#fff4da", has_counters),
      color("counterBackground", "Counter background", "#192334", has_counters))),
  page("Visibility",
    group("Show bar", check("show", "Enable this bar", true), check("hideEmpty", "Hide when empty", true), check("combatOnly", "Show only in combat", false)),
    group("Idle fading", choice("fadeMode", "Idle fading", "Use global",
      {{"Use global", "Use global"}, {"Custom", "Custom"}, {"Off", "Off"}}),
      check("fadeHover", "Show on hover", true),
      check("fadeChange", "Show on change", true),
      range("fadeOpacity", "Idle opacity (%)", 20, 0, 100),
      range("fadeDelay", "Stay visible (ms)", 3000, 0, 30000),
      range("fadeDuration", "Fade duration (ms)", 500, 0, 3000),
      check("fadeCombat", "In combat", false),
      check("fadeTarget", "Have a target", false),
      check("fadePet", "Have a pet", false)),
    group("Effect filter", choice("filter", "Show effects", "all", {{"all", "All effects"}, {"beneficial", "Beneficial only"}, {"detrimental", "Detrimental only"}}),
      check("hidePermanent", "Hide permanent effects", false))),
  page("Position", group("Placement", choice("anchor", "Screen anchor", "auto", {{"auto", "Modern layout"}, {"top-left", "Top left"},
      {"top-right", "Top right"}, {"bottom-left", "Bottom left"}, {"bottom-right", "Bottom right"}}),
    range("offsetX", "Horizontal inset", 22, 0, 2400), range("offsetY", "Vertical inset", 28, 0, 1600),
    check("locked", "Lock drag position", false), check("allowResize", "Allow drag resizing", false))),
}

local fields, ordered = {}, {}
for _, p in ipairs(C.Pages) do
  for _, g in ipairs(p.groups) do
    for _, f in ipairs(g.fields) do
      if not fields[f.key] then fields[f.key], ordered[#ordered + 1] = f, f.key end
    end
  end
end

fields.fadeChange.help = "Show when an effect appears, disappears or changes. Timers and counters are ignored."

function C.Default(window, out)
  out = out or {}
  out.preset = "Modern defaults"
  for key, f in pairs(fields) do
    if not f.window or f.window == window then out[key] = f.default else out[key] = nil end
  end
  if window == SONG then out.iconSize, out.warnAt, out.offsetY = 26, 6, 35 end
  return out
end

local function clean_text(value, fallback, length)
  if type(value) == "string" and #value <= length and not value:find("[%z\r\n]") and utf8.len(value) then return value end
  return fallback
end

function C.Normalize(window, config, out)
  out = C.Default(window, out)
  config = config or {}
  for key, f in pairs(fields) do
    local value = config[key]
    if value ~= nil and out[key] ~= nil then
      if f.type == "checkbox" then
        if value == true or value == "1" then out[key] = true end
        if value == false or value == "0" then out[key] = false end
      elseif f.type == "range" then
        local number = tonumber(value)
        if number and number == number then out[key] = math.floor(math.max(f.min, math.min(f.max, number)) + 0.5) end
      elseif f.type == "select" then
        for _, option in ipairs(f.options) do if value == option[1] then out[key] = value; break end end
      elseif f.type == "color" then
        if type(value) == "string" and value:match("^#%x%x%x%x%x%x$") then out[key] = value:lower() end
      else out[key] = clean_text(value, out[key], 120) end
    end
  end
  out.preset = clean_text(config.preset, out.preset, 48)
  return out
end

local legacyFields = { "icon", "perRow", "buffNames", "buffLayout", "buffSlotBadges", "showEmptySlots",
  "showSlotNumbers", "buffHideTime", "buffBackground", "buffTitleBar", "buffResize", "lock", "size" }
local settings, legacyKeys = {}, {}
for _, window in ipairs(C.Windows) do
  settings[window] = "hud.buffManager.settings." .. window
  local keys = {}
  for _, field in ipairs(legacyFields) do keys[field] = "hud." .. field .. "." .. window end
  legacyKeys[window] = keys
end

local function setting(window) return settings[window] or ("hud.buffManager.settings." .. window) end

function C.HasCustom(window) return ui.GetSetting(setting(window), "") ~= "" end

local function legacy_counters(window)
  if not (API.settings and API.settings.Option) then return nil, nil end
  local stem = window == SONG and "show_song_" or "show_buff_"
  return API.settings.Option(stem .. "counters") ~= 0, API.settings.Option(stem .. "limit_use") ~= 0
end

local function read_legacy(window, values)
  local keys = legacyKeys[window]
  local changed = false
  for _, field in ipairs(legacyFields) do
    local key = keys and keys[field] or ("hud." .. field .. "." .. window)
    local value = ui.GetSetting(key, "", values[field])
    if values[field] ~= value then
      changed = true
      values[field] = value
    end
  end
  return changed
end

local function from_legacy(window, values, cures, hits)
  local cfg = C.Default(window)
  cfg.iconSize = tonumber(values.icon) or cfg.iconSize
  cfg.wrap = tonumber(values.perRow) or cfg.wrap
  cfg.names = values.buffNames == "1"
  cfg.direction = "reverse"
  if values.buffLayout == "vertical" then cfg.layout = cfg.names and "list" or "rail" end
  cfg.slotNumbers = values.buffSlotBadges == "1"
  if cfg.slotNumbers then cfg.slotPlace = "leading" end
  cfg.emptySlots, cfg.tooltipSlot = values.showEmptySlots == "1", values.showSlotNumbers == "1"
  if values.buffHideTime == "1" then cfg.timer = "off" end
  if cfg.names and cfg.layout == "grid" then cfg.timerOutside = "below" end
  cfg.background, cfg.title = values.buffBackground == "1", values.buffTitleBar == "1"
  cfg.allowResize = values.buffResize == "1"
  cfg.locked = values.lock == "1"
  local width = tonumber(values.size:match("^(%d+),%d+$"))
  if width and width > 0 then
    if cfg.layout == "list" then cfg.width = width - cfg.padding * 2
    elseif cfg.layout == "grid" then cfg.wrap = math.max(1, (width - cfg.padding * 2 + cfg.gap) // (cfg.iconSize + cfg.gap)) end
  end
  if cures ~= nil then cfg.cures, cfg.hits = cures, hits end
  return C.Normalize(window, cfg)
end

local function encode(value)
  if type(value) == "boolean" then return value and "1" or "0" end
  return (tostring(value):gsub("[%%;=]", function(ch) return string.format("%%%02x", ch:byte()) end))
end

local function decode(window, saved)
  local value = {}
  for key, entry in saved:gmatch("([%w_]+)=([^;]*);") do
    value[key] = entry:gsub("%%(%x%x)", function(hex) return string.char(tonumber(hex, 16)) end)
  end
  -- Earlier saves wrote fade=0 even when only the layout had been edited.
  if not value.fadeMode and value.fade == "1" then value.fadeMode = "Custom" end
  return C.Normalize(window, value)
end

function C.Read(window)
  local saved = ui.GetSetting(setting(window), "")
  if saved == "" then
    local values = {}
    read_legacy(window, values)
    return from_legacy(window, values, legacy_counters(window))
  end
  return decode(window, saved)
end

-- The editor takes independent drafts with Read. Live trays only read the saved layout when it can have changed.
local live = {}
function C.Live(window)
  local revision = API.hotbars.SettingsRevision()
  local cache = live[window]
  if not cache then cache = { legacy = {} }; live[window] = cache end
  if cache.revision ~= revision then
    cache.revision = revision
    local saved = ui.GetSetting(setting(window), "", cache.saved)
    if cache.saved ~= saved then cache.config = nil end
    cache.saved = saved
    if saved == "" and read_legacy(window, cache.legacy) then cache.config = nil end
  end
  if cache.saved ~= "" then
    if not cache.config then cache.config = decode(window, cache.saved) end
    return cache.config, true
  end
  local cures, hits = legacy_counters(window)
  if not cache.config or cache.cures ~= cures or cache.hits ~= hits then
    cache.config = from_legacy(window, cache.legacy, cures, hits)
    cache.config.legacy = true
    cache.cures, cache.hits = cures, hits
  end
  return cache.config, false
end

function C.Write(window, config)
  if window ~= BUFF and window ~= SONG then return false, "Unknown effect bar." end
  local normalized = C.Normalize(window, config)
  local n = {"preset=" .. encode(normalized.preset) .. ";"}
  for _, key in ipairs(ordered) do
    if normalized[key] ~= nil then n[#n + 1] = key .. "=" .. encode(normalized[key]) .. ";" end
  end
  if not ui.SetSetting(setting(window), table.concat(n)) then return false, "Could not save the " .. C.Title(window) .. "." end
  return true
end

function C.Stored(window) return ui.GetSetting(setting(window), "") end
function C.Restore(window, value) return ui.SetSetting(setting(window), value) end

local function example(config, changes) return put(put({}, config), changes) end
local function preset(name, description, buffs, songs)
  return {name = name, description = description, buffs = buffs, songs = songs}
end
local classic = {title = true, background = true, count = true, gap = 6, padding = 8,
  counterLabel = "typed", warning = "outline", allowResize = true}
local classic_buff = example(classic, {iconSize = 40, wrap = 6, anchor = "top-right"})
local classic_song = example(classic, {layout = "strip", iconSize = 33, gap = 5, anchor = "bottom-right"})
local compact = {iconSize = 25, wrap = 10, gap = 3, padding = 5, timer = "overlay", timerSize = 9, counterLabel = "number"}
local rail = {layout = "rail", iconSize = 34, padding = 2, anchor = "top-right", title = false, background = false,
  slotNumbers = true, timer = "overlay", count = false, curePlace = "below", hitsPlace = "below"}
local contrast = {iconSize = 46, gap = 8, wrap = 4, iconBorder = 3, good = "#57eadb", bad = "#ff9c55",
  statusSymbols = true, timerSize = 14, counterSize = 13, curePlace = "below", hitsPlace = "below"}
local numbered = {layout = "list", width = 232, iconSize = 22, gap = 3, names = true, slotNumbers = true,
  slotPlace = "leading", slotSize = 11, timer = "off", warning = "off", cures = false, hits = false, countPlace = "footer"}
local full_width = {layout = "bars", progress = true, width = 245, iconSize = 22, gap = 4, timer = "off", trackWidth = "row",
  trackPlace = "behind", trackHeight = 23, trackRadius = 4, trackWarn = false, trackText = "split", trackTextInset = 6,
  trackPermanent = true, permanent = true}
local reverse = example(full_width, {iconSize = 18, gap = 3, trackHeight = 15, trackPlace = "below", trackText = "name",
  trackTextAlign = "center", trackTextY = -1, trackDirection = "rtl", trackFill = "#edb883", trackEmpty = "#423042",
  trackFilledText = "#2c1730", trackEmptyText = "#ffe6e9", timer = "overlay", timerOverlay = "icon-tr", slotNumbers = true,
  slotPlace = "trailing", slotSize = 11, titleAlign = "center", countAlign = "left", countPlace = "footer"})
local split = example(numbered, {width = 229, sort = "detrimental", namePlace = "above", nameAlign = "left", nameX = 2, nameY = -1,
  iconX = 2, slotX = -1, titleX = 3, countX = -2, timer = "below", timerOutside = "trailing", timerY = 1, timerColor = "#c2e2ff",
  progress = true, trackPlace = "below", trackWidth = "custom", trackPercent = 65, trackAlign = "right", trackHeight = 6,
  trackFill = "#92d5d4", trackWarn = false, trackX = -5, cures = true, curePlace = "icon-br", hits = true, hitsPlace = "icon-tl"})
local corner = {slotNumbers = true, slotPlace = "icon-bl", slotSize = 10, slotY = 2, timer = "overlay", timerOverlay = "icon-tr",
  timerY = -1, cures = true, curePlace = "icon-tl", cureX = -2, hits = true, hitsPlace = "icon-br", hitsX = 2,
  statusSymbols = true, symbolPlace = "icon-center"}

C.Presets = {
  preset("Classic Trays", "Wrapped buffs and a compact song strip with timers beneath.", {}, {}),
  preset("Raid Compact", "Dense grids with small icons and an active slot count.", compact,
    example(compact, {layout = "grid", wrap = 7, iconSize = 24})),
  preset("Cure Watch", "Detrimental effects first, with typed cure counts beside named buffs.",
    {layout = "list", names = true, width = 223, iconSize = 28, sort = "detrimental", hits = false,
     curePlace = "below", bad = "#ff7d75", statusSymbols = true},
    {layout = "rail", iconSize = 32, hits = false, filter = "detrimental", anchor = "top-left", statusSymbols = true}),
  preset("Bard Pulse", "Large song timers and an early warning for the next refresh.",
    {iconSize = 28, wrap = 6, timer = "off", padding = 5, cures = false, hits = false},
    {iconSize = 49, gap = 7, timerFormat = "seconds", timerSize = 15, progress = true, warning = "pulse", background = false}),
  preset("Tank Wards", "Named buff rows focus on limited-use hits and remaining time.",
    {layout = "list", names = true, width = 205, iconSize = 29, sort = "hits", cures = false, counterColor = "#ffe29a", gap = 3},
    {iconSize = 26, opacity = 76, background = false, cures = false, hits = false, anchor = "bottom-left"}),
  preset("Expiry Queue", "Shortest time first, with duration bars and permanent effects last.",
    {layout = "bars", names = true, width = 208, iconSize = 24, sort = "expiry", trackFill = "#8bdbff", warnAt = 25,
     progress = true, gap = 4, permanent = true},
    {layout = "bars", names = true, width = 175, iconSize = 23, sort = "expiry", progress = true, gap = 3,
     anchor = "top-left", offsetY = 28, trackFill = "#d8bdff"}),
  preset("Side Rails", "Narrow vertical columns with slot numbers and no panels.", rail,
    example(rail, {iconSize = 30, offsetX = 79, offsetY = 28})),
  preset("High Contrast", "Thick teal and orange rings, status symbols, and large text.", contrast,
    example(contrast, {iconSize = 41, layout = "grid", anchor = "bottom-left", gap = 7})),
  preset("Numbered Spell List", "Real slot numbers and spell names with both countdown displays hidden.", numbered,
    example(numbered, {width = 215, slotPlace = "trailing", anchor = "bottom-left"})),
  preset("Full-Width Countdown", "Full-width tracks with split text colors and spell-status fills on Songs.",
    example(full_width, {trackFill = "#8dd4ff", trackEmpty = "#243952"}),
    example(full_width, {width = 248, anchor = "bottom-left", trackFillSource = "status", trackFill = "#a8edcf", trackEmpty = "#233950"})),
  preset("Reverse Drain", "Centered labels over reverse fills, and vertical tracks above the song icons.",
    example(reverse, {width = 215}), example(reverse, {width = 192, anchor = "top-left", trackPlace = "above",
      trackDirection = "ttb", iconOrder = "end", slotPlace = "leading", trackText = "custom", trackTextX = 2,
      trackTemplate = "{name} · {time}", trackFill = "#e8adf0", trackEmpty = "#3c2948", trackFilledText = "#2c1730"})),
  preset("Split Readout", "Names above a right-inset track, timers in a side column, and offset badges.", split,
    example(split, {width = 232, anchor = "bottom-left", trackAlign = "left", trackPercent = 74, trackX = 4, iconOrder = "end"})),
  preset("Corner Watch", "Slots, timers, cure counters, and hits occupy separate icon corners.",
    example(corner, {iconSize = 45, wrap = 5, gap = 7}), example(corner, {layout = "grid", wrap = 4,
      iconSize = 38, anchor = "bottom-left", timerOverlay = "icon-tl", curePlace = "icon-tr", slotPlace = "icon-br", hitsPlace = "icon-bl"})),
}

function C.Preset(window, value)
  if type(value) == "string" then
    for _, p in ipairs(C.Presets) do if p.name == value then value = p; break end end
  end
  if type(value) ~= "table" then return C.Default(window) end
  local cfg = example(window == SONG and classic_song or classic_buff, window == SONG and value.songs or value.buffs)
  cfg.preset = value.name
  return C.Normalize(window, cfg)
end

local function fixture(slot, name, icon, seconds, total, good, kind, count, hits)
  return {slot = slot, name = name, iconIndex = icon, ms = seconds * 1000, totalMs = total * 1000, good = good ~= false,
    counterType = kind, counter = count, limit = hits}
end
local buffs = {
  fixture(1, "Virtue", 132, 1038, 2400), fixture(2, "Clarity", 21, 691, 1800), fixture(3, "Spirit of Wolf", 4, 490, 1200),
  fixture(5, "Regrowth", 118, 348, 900), fixture(6, "Levitation", 80, -1, -1), fixture(8, "Tashanian", 72, 23, 84, false),
  fixture(9, "Venomous Wound", 118, 8, 44, false, "P", 12), fixture(12, "Guardian Ward", 132, 150, 310, true, nil, nil, 3),
}
local songs = {
  fixture(1, "Cantata of Replenishment", 99, 13, 18), fixture(2, "War March", 49, 8, 18), fixture(4, "Psalm of Veeshan", 156, 5, 18),
  fixture(6, "Cursed Refrain", 72, 9, 24, false, "C", 6), fixture(8, "Resonant Guard", 21, 15, 24, true, nil, nil, 2),
}
local mist = fixture(13, "Corrupting Mist", 72, 30, 75, false, "Co", 4)
local fever = fixture(15, "Withering Fever", 156, 25, 65, false, "D", 8)
local raid = {table.unpack(buffs)}
for _, b in ipairs({mist, fever, fixture(17, "Fortifying Light", 132, 108, 180, true, nil, nil, 4),
                    fixture(18, "Ancient Protection", 99, 840, 1200), fixture(20, "Storm Guard", 49, 440, 480)}) do
  raid[#raid + 1] = b
end
local samples = {
  mixed = {[BUFF] = buffs, [SONG] = songs}, raid = {[BUFF] = raid, [SONG] = songs},
  bard = {[BUFF] = {table.unpack(buffs, 1, 4)}, [SONG] = {songs[1], songs[2], songs[3],
    fixture(5, "Chorus of Renewal", 99, 3, 18), songs[5], fixture(9, "Quickstep", 4, 1, 18)}},
  cure = {[BUFF] = {buffs[6], buffs[7], buffs[8], mist, fever, buffs[1], fixture(16, "Lingering Venom", 118, 17, 60, false, "P")},
          [SONG] = songs},
  empty = {[BUFF] = {}, [SONG] = {}},
}

function C.Sample(window, scenario) return (samples[scenario] or samples.mixed)[window] end

modern_buff_config = C
return C
