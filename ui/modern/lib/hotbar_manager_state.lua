if modernHotbarManagerState then return modernHotbarManagerState end

local API = hs.UI
local layout = dofile("lib/hotbar_layout.lua")
local Fade = dofile("lib/idle_fade.lua")
local State = { selected = 1 }

State.anchors = { "Top left", "Top center", "Top right", "Middle left", "Center", "Middle right",
  "Bottom left", "Bottom center", "Bottom right" }
State.visibility = { "Always", "In combat", "Out of combat", "Pet present", "No pet" }
State.targets = { "Any target state", "Has target", "No target" }
State.textKinds = { "Key labels", "Action names", "Stack counts" }
State.textCorners = { "Top right", "Top left", "Bottom right", "Bottom left" }
State.tooltipPolicies = { "Always", "Out of combat", "Never" }
State.rangeCues = { "Hotkey color", "Tint button", "None" }
State.buttonLockOverrides = { "Off", "Shift", "Ctrl", "Alt" }

local SLOT_COUNT, BAR_COUNT = 12, 10
local PROFILE = "hotbarManager.profile."
local stock = { scale = "PercentSize", keys = "ShowKeyMap", spinner = "ShowSpinner" }
local pageFields = { "defaultPage", "shiftPage", "ctrlPage", "altPage", "combatPage", "petPage" }
local fields = {
  { "enabled", false }, { "scale", 100, 40, 175 }, { "gap", 4, 0, 16 }, { "count", SLOT_COUNT, 1, SLOT_COUNT },
  { "rows", 1, 1, SLOT_COUNT }, { "grid", true }, { "keys", true }, { "actionText", false },
  { "counts", true }, { "frame", true }, { "borders", true }, { "zoom", false }, { "spinner", true },
  { "tooltip", true }, { "clickThrough", false }, { "opacity", 100, 10, 100 }, { "fade", false },
  { "fadeOpacity", 35, 0, 100 }, { "fadeDelay", 350, 0, 30000 },
  { "showIn", State.visibility[1], State.visibility }, { "targetRule", State.targets[1], State.targets },
  { "defaultPage", 1, 1, 10 }, { "shiftPage", 0, 0, 10 }, { "ctrlPage", 0, 0, 10 }, { "altPage", 0, 0, 10 },
  { "combatPage", 0, 0, 10 }, { "petPage", 0, 0, 10 }, { "anchor", 0, 0, 9 },
  { "x", 0, -32000, 32000 }, { "y", 0, -32000, 32000 }, { "flipSlots", false }, { "flipRows", false },
}
-- Existing named layouts store the base fields positionally, followed by text styles and placement metadata.
-- Append new fields after that complete record so a profile saved before the new controls remains readable.
local profileBaseFieldCount = #fields
local fadeMode = { "fadeMode", "Use global", Fade.modes }
local profileExtensionFields = {
  { "slotBackground", true },
  table.unpack(Fade.fields, 4), -- the first three fields are already in the original record
}
profileExtensionFields[#profileExtensionFields + 1] = fadeMode
for _, definition in ipairs(profileExtensionFields) do fields[#fields + 1] = definition end
fields[#fields + 1] = { "positionLocked", false }
fields[#fields + 1] = { "buttonsLocked", false }
local globalFields = {
  { "positionsLocked", false }, { "buttonsLocked", false }, { "snap", true }, { "snapSize", 8, 4, 16 },
  { "tooltipPolicy", State.tooltipPolicies[1], State.tooltipPolicies },
  { "rangeCue", State.rangeCues[3], State.rangeCues },
  { "buttonLockOverride", State.buttonLockOverrides[1], State.buttonLockOverrides },
  { "fadeTogether", false }, fadeMode, table.unpack(Fade.fields, 2),
}
local globalKeys = {}
for _, definition in ipairs(globalFields) do globalKeys[definition[1]] = "hud.hotbar.global." .. definition[1] end
local textFields = {
  { "textSize", 10, 8, 16 }, { "textColor", "#fff3d6" }, { "textAnchor", State.textCorners[1], State.textCorners },
  { "outline", true },
}
local textDefaults = {
  [State.textKinds[1]] = { textSize = 10, textColor = "#fff3d6", textAnchor = "Top right", outline = true },
  [State.textKinds[2]] = { textSize = 8, textColor = "#edf2fa", textAnchor = "Bottom left", outline = true },
  [State.textKinds[3]] = { textSize = 10, textColor = "#edf2fa", textAnchor = "Bottom right", outline = true },
}
local pageKey = {}
for _, key in ipairs(pageFields) do pageKey[key] = true end
local geometryFields = { "scale", "gap", "count", "rows", "spinner", "anchor", "x", "y", "flipSlots", "flipRows" }

local draft, baseline, placement
local bars, globals, globalsRevision = {}, nil, nil
local profileNames, profileRevision
local changed = false

local function copy(t)
  local out = {}
  for k, v in pairs(t) do out[k] = type(v) == "table" and copy(v) or v end
  return out
end

local function equal(left, right)
  for k, v in pairs(left) do
    local w = right[k]
    if type(v) == "table" then
      if type(w) ~= "table" or not equal(v, w) then return false end
    elseif v ~= w then return false end
  end
  for k in pairs(right) do if left[k] == nil then return false end end
  return true
end

local function normalize(value, definition, fallback)
  if value == nil or value == "" then return fallback end
  if type(fallback) == "boolean" then
    if value == true or value == 1 or value == "1" then return true end
    if value == false or value == 0 or value == "0" then return false end
  elseif type(fallback) == "number" then
    local number = tonumber(value)
    if number and number == number then
      if definition[1] ~= "x" and definition[1] ~= "y" then number = math.floor(number) end
      return math.max(definition[3], math.min(definition[4], number))
    end
  elseif definition[1] == "textColor" then
    if type(value) == "string" and value:match("^#%x%x%x%x%x%x$") then return value end
  else
    for _, option in ipairs(definition[3]) do if value == option then return value end end
  end
  return fallback
end

local function encoded(value)
  if type(value) == "boolean" then return value and "1" or "0" end
  return tostring(value)
end

function State.window(index)
  return index == 1 and "HotButtonWnd" or ("HotButtonWnd" .. index)
end

function State.hardLocked(index)
  return ui.GetSetting("hud.lockLayout." .. State.window(index)) == "1"
end

-- The setting names, built once: the HUD reads every bar's settings each frame, and new strings each time would be
-- garbage for the collector.
local keyNames = {}
local function keyFor(index, key)
  local names = keyNames[index]
  if not names then names = {} keyNames[index] = names end
  local name = names[key]
  if not name then
    name = key == "positionLocked" and ("hud.lock." .. State.window(index)) or ("hud.hotbar." .. index .. "." .. key)
    names[key] = name
  end
  return name
end
local textKeys = {}
for i = 1, #State.textKinds do
  textKeys[i] = {}
  for _, definition in ipairs(textFields) do textKeys[i][definition[1]] = "text." .. i .. "." .. definition[1] end
end

-- The host revision includes unrelated UI settings. Check the next values in scratch records, and only publish
-- a new snapshot when this bar changed. Previously returned snapshots stay available to their callers.
local pendingBar, pendingLegacy, pendingGlobals = { values = { textStyles = {} }, authored = {} }, {}, {}
for _, kind in ipairs(State.textKinds) do pendingBar.values.textStyles[kind] = {} end

local function readBar(index)
  local result, authored = pendingBar.values, pendingBar.authored
  local legacy = layout.legacy(index, pendingLegacy)
  local paging = layout.paging(index)
  for _, definition in ipairs(fields) do
    local key, default = definition[1], definition[2]
    local value = legacy[key]
    if pageKey[key] then value = paging and paging[key] end
    if value == nil then value = default end
    local extended = not stock[key] and not pageKey[key] and key ~= "enabled"
    local saved = extended and ui.GetSetting(keyFor(index, key), "") or ""
    result[key] = normalize(saved, definition, value)
    authored[key] = saved ~= ""
  end
  -- Only an enabled manager fade predates the scope choice. Old zeroes
  -- inherit, and frame-menu fades still use the Display defaults.
  if not authored.fadeMode and result.fade then
    result.fadeMode = "Custom"
    if not authored.fadeChange then result.fadeChange = false end
    -- Without an idle opacity of its own such a bar faded to the Display setting's share of its own opacity.
    if not authored.fadeOpacity then
      result.fadeOpacity = math.floor(result.fadeOpacity * result.opacity / 100 + 0.5)
    end
  end
  result.fade = result.fadeMode == "Custom"
  if not authored.rows then result.rows = math.ceil(result.count / math.max(1, legacy.columns or SLOT_COUNT)) end
  result.rows = math.min(result.count, result.rows)
  result.legacyColumns = not authored.rows and (legacy.columns or SLOT_COUNT) or nil
  result.automaticPosition = result.anchor == 0 and not authored.x and not authored.y and not legacy.positionSaved
  authored.textStyles = nil
  for i, kind in ipairs(State.textKinds) do
    local style = result.textStyles[kind]
    for _, definition in ipairs(textFields) do
      local key = definition[1]
      local saved = ui.GetSetting(keyFor(index, textKeys[i][key]), "")
      style[key] = normalize(saved, definition, textDefaults[kind][key])
      if saved ~= "" then authored["textStyles"] = true end
    end
  end
end

local function resetCache()
  bars, globals, globalsRevision = {}, nil, nil
  profileNames = nil
end

-- What the bars' settings are read from (the pack's settings, the character's UI.ini, the paging rules) moves the
-- host's settings revision, so they are read again only after a change, not every frame. A host without it: each frame.
local function settingsRevision()
  return API.hotbars.SettingsRevision and API.hotbars.SettingsRevision() or ui.MemoFrame()
end

local function live(index)
  local revision = settingsRevision()
  local entry = bars[index]
  if not entry or entry.revision ~= revision then
    readBar(index)
    if not entry or not equal(entry.values, pendingBar.values) or not equal(entry.authored, pendingBar.authored) then
      entry = copy(pendingBar)
      bars[index] = entry
    end
    entry.revision = revision
  end
  -- Shown or hidden is the window's own state (its key, /windows), which the revision does not follow.
  entry.values.enabled = API.windows.Shown(State.window(index)) == true
  return entry
end

function State.bar(index)
  return draft and draft.bars[index] or live(index).values
end

function State.hasOverride(index, key)
  if draft then
    if draft.bars[index].automaticPosition and (key == "x" or key == "y") then return false end
    if key == "rows" and draft.bars[index].legacyColumns == nil then return true end
    local a, b = draft.bars[index][key], baseline.bars[index][key]
    if type(a) == "table" and not equal(a, b) then return true end
    if type(a) ~= "table" and a ~= b then return true end
  end
  return live(index).authored[key] or false
end

function State.settings()
  if draft then return draft.globals end
  local revision = settingsRevision()
  if globalsRevision ~= revision then
    for _, definition in ipairs(globalFields) do
      local key, fallback = definition[1], definition[2]
      pendingGlobals[key] = normalize(ui.GetSetting(globalKeys[key]), definition, fallback)
    end
    if not globals or not equal(globals, pendingGlobals) then globals = copy(pendingGlobals) end
    globalsRevision = revision
  end
  return globals
end

function State.positionLocked(index, placing)
  return State.hardLocked(index) or ui.GetSetting("hud.locked") == "1" or State.bar(index).positionLocked or
         (not placing and State.settings().positionsLocked)
end

function State.buttonsLocked(index, allowModifier)
  if State.hardLocked(index) then return true end
  local settings = State.settings()
  if not settings.buttonsLocked and not State.bar(index).buttonsLocked then return false end
  return not allowModifier or not ui.GetIO()[settings.buttonLockOverride:lower()]
end

local function snapshot()
  local values = { bars = {}, globals = copy(State.settings()), active = ui.GetSetting(PROFILE .. "active", "Current layout"), profiles = {} }
  for index = 1, BAR_COUNT do values.bars[index] = copy(live(index).values) end
  return values
end

function State.begin()
  if draft then return end
  resetCache()
  baseline = snapshot()
  draft = copy(baseline)
  State.mode, State.identify, State.simulation, State.previewPages = "manager", nil, {}, {}
end

function State.open(index)
  if not State.mode then State.begin() end
  if index then State.selected, State.identify = index, index end
  if State.mode == "manager" then API.windows.Show("HotbarManagerWindow", true) end
end

function State.finish()
  draft, baseline, placement = nil, nil, nil
  changed = false
  State.mode, State.identify, State.simulation, State.previewPages = nil, nil, nil, nil
  State.placementRect = nil
  resetCache()
end

local function mark()
  changed = not equal(draft, baseline)
end

function State.dirty() return changed end

function State.revert()
  draft = nil
  resetCache()
  baseline = snapshot()
  draft = copy(baseline)
  State.identify, State.simulation, State.previewPages = nil, {}, {}
  changed = false
end

function State.beginPlacement()
  placement = { draft = copy(draft), selected = State.selected, identify = State.identify }
  State.mode = "place"
end

function State.endPlacement(keep)
  if keep then
    State.identify = State.selected
  else
    draft = placement.draft
    profileNames = nil
    State.selected, State.identify = placement.selected, placement.identify
  end
  placement = nil
  State.placementRect = nil
  State.mode = "manager"
  mark()
end

function State.update(index, key, value)
  if not draft then
    ui.SetSetting(keyFor(index, key), encoded(value))
    resetCache()
    return
  end
  local bar = draft.bars[index]
  if (key == "x" or key == "y") and bar.automaticPosition then
    local x, y = layout.getPosition(index)
    bar.x, bar.y = math.floor((x or bar.x) + 0.5), math.floor((y or bar.y) + 0.5)
    bar.automaticPosition = false
  end
  bar[key] = value
  if key == "fadeMode" then bar.fade = value == "Custom" end
  if key == "count" then bar.rows = math.min(bar.rows, value) end
  if key == "rows" or key == "count" then bar.legacyColumns = nil end
  if key == "defaultPage" then State.previewPages[index] = nil end
  mark()
end

function State.setText(index, kind, key, value)
  draft.bars[index].textStyles[kind][key] = value
  mark()
end

function State.setGlobal(key, value)
  if draft then
    draft.globals[key] = value
    mark()
  else
    ui.SetSetting("hud.hotbar.global." .. key, encoded(value))
    resetCache()
  end
end

function State.setPosition(index, anchor, x, y)
  if draft then
    local bar = draft.bars[index]
    bar.anchor, bar.x, bar.y, bar.automaticPosition = anchor, x, y, false
    mark()
  else
    ui.SetSetting(keyFor(index, "anchor"), anchor)
    ui.SetSetting(keyFor(index, "x"), x)
    ui.SetSetting(keyFor(index, "y"), y)
    resetCache()
  end
end

-- Translate physical screen pixels to the bar's anchor offsets. A one-pixel move
-- can require a fractional offset at the current UI scale.
function State.moveTo(index, x, y, W, H, w, h, scale)
  if State.hardLocked(index) then return end
  local px, py = layout.getPosition(index)
  x = math.max(0, math.min(math.floor(x + 0.5), W - w))
  y = math.max(0, math.min(math.floor(y + 0.5), H - h))
  if x == px and y == py then return end
  local anchor = math.max(1, State.bar(index).anchor)
  local ox, oy = layout.origin(anchor, W, H, w, h, scale)
  x, y = (x - ox) / scale, (y - oy) / scale
  State.setPosition(index, anchor, math.tointeger(x) or x, math.tointeger(y) or y)
end

function State.resetPosition(index)
  -- Bottom center gives every bar a reachable starting point even if it was last saved off screen.
  State.setPosition(index, 8, 0, -8 - ((index - 1) % 10) * 52)
end

local function profileId(name)
  return (name:gsub(".", function(ch) return string.format("%02x", ch:byte()) end))
end

local function profileName(id)
  return (id:gsub("%x%x", function(hex) return string.char(tonumber(hex, 16)) end))
end

local function encodeBar(bar)
  local parts = {}
  for i = 1, profileBaseFieldCount do parts[#parts + 1] = encoded(bar[fields[i][1]]) end
  for _, kind in ipairs(State.textKinds) do
    for _, definition in ipairs(textFields) do parts[#parts + 1] = encoded(bar.textStyles[kind][definition[1]]) end
  end
  parts[#parts + 1] = encoded(bar.legacyColumns or 0)
  parts[#parts + 1] = encoded(bar.automaticPosition)
  for _, definition in ipairs(profileExtensionFields) do parts[#parts + 1] = encoded(bar[definition[1]]) end
  return table.concat(parts, "|")
end

local function decodeBar(text)
  local result, parts, n = { textStyles = {} }, {}, 0
  for value in text:gmatch("[^|]+") do parts[#parts + 1] = value end
  local baseSize = profileBaseFieldCount + #State.textKinds * #textFields + 2
  if #parts < baseSize or #parts > baseSize + #profileExtensionFields then return nil end
  for i = 1, profileBaseFieldCount do
    local definition = fields[i]
    n = n + 1
    result[definition[1]] = normalize(parts[n], definition, definition[2])
  end
  for _, kind in ipairs(State.textKinds) do
    local style = {}
    for _, definition in ipairs(textFields) do
      n = n + 1
      style[definition[1]] = normalize(parts[n], definition, textDefaults[kind][definition[1]])
    end
    result.textStyles[kind] = style
  end
  local columns = tonumber(parts[n + 1])
  if columns and columns >= 1 and columns <= SLOT_COUNT then result.legacyColumns = math.floor(columns) end
  result.automaticPosition = parts[n + 2] == "1"
  for i, definition in ipairs(profileExtensionFields) do
    result[definition[1]] = normalize(parts[baseSize + i], definition, definition[2])
  end
  if result.fade and #parts < baseSize + #profileExtensionFields then
    result.fadeMode = "Custom"
    if #parts <= baseSize + 1 then result.fadeChange = false end
  end
  return result
end

-- The saved and drafted layout names, sorted. The table is cached and shared until the settings move or a name is
-- drafted (callers compare it by identity to see a change): read it, never change it.
function State.profileNames()
  local revision = API.hotbars.SettingsRevision and API.hotbars.SettingsRevision()
  if revision and profileNames and profileRevision == revision then return profileNames end
  local names = {}
  for id in ui.GetSetting(PROFILE .. "names", ""):gmatch("%x+") do
    if #id <= 64 and #id % 2 == 0 then names[#names + 1] = profileName(id) end
  end
  for name in pairs(draft.profiles) do names[#names + 1] = name end
  table.sort(names)
  profileNames, profileRevision = names, revision
  return names
end

function State.activeProfile() return draft.active end

function State.saveProfile(name)
  name = name:match("^%s*(.-)%s*$")
  if name == "" or #name > 32 or name:find("[%c]") or name:lower() == "modern default" then return false, "Enter a new layout name." end
  local names = State.profileNames()
  for _, current in ipairs(names) do
    if current:lower() == name:lower() then return false, "A layout with that name already exists." end
  end
  if #names >= 32 then return false, "You can save up to 32 hotbar layouts per character." end
  draft.profiles[name] = copy(draft.bars)
  profileNames = nil
  draft.active = name
  mark()
  return true
end

function State.loadProfile(name)
  local saved = draft.profiles[name]
  local result = {}
  for index = 1, BAR_COUNT do
    if name == "Modern default" then
      local bar = { textStyles = copy(textDefaults) }
      for _, definition in ipairs(fields) do bar[definition[1]] = definition[2] end
      bar.enabled, bar.anchor, bar.y, bar.automaticPosition = index == 1, 8, -8 - (index - 1) * 52, false
      result[index] = bar
    elseif saved then
      result[index] = copy(saved[index])
    else
      result[index] = decodeBar(ui.GetSetting(PROFILE .. profileId(name) .. "." .. index, ""))
      if not result[index] then return false, "This saved hotbar layout is incomplete." end
    end
    result[index].positionLocked = draft.bars[index].positionLocked
    result[index].buttonsLocked = draft.bars[index].buttonsLocked
  end
  draft.bars, draft.active = result, name
  State.previewPages = {}
  mark()
  return true
end

function State.apply(applyBindings, stageWindows)
  local undo = {}
  local function put(write, value, previous)
    local ok, error = write(value)
    if ok == false then return false, error end
    undo[#undo + 1] = function() write(previous) end
    return true
  end
  local function setting(key, value)
    return put(function(v) return ui.SetSetting(key, v) end, encoded(value), ui.GetSetting(key, ""))
  end
  local function writeDraft()
    for index = 1, BAR_COUNT do
      local before, after = baseline.bars[index], draft.bars[index]
      local positionChanged = before.automaticPosition ~= after.automaticPosition
      if State.hardLocked(index) then
        if positionChanged then return false, "Unlock the layout of Hotbar " .. index .. " before moving it." end
        for _, key in ipairs(geometryFields) do
          if before[key] ~= after[key] or (key == "rows" and before.legacyColumns ~= after.legacyColumns) then
            return false, "Unlock the layout of Hotbar " .. index .. " before applying these changes."
          end
        end
      end
      local paging = API.hotbars.Paging(index)
      local proposed = copy(paging or {})
      local pageChanged = false
      if positionChanged and after.automaticPosition then
        if not setting("hud.pos." .. State.window(index), "") then return false, "Could not restore automatic placement." end
      end
      for _, definition in ipairs(fields) do
        local key = definition[1]
        local coordinate = key == "anchor" or key == "x" or key == "y"
        if before[key] ~= after[key] or (key == "rows" and before.legacyColumns ~= after.legacyColumns) or (positionChanged and coordinate) then
          if stock[key] then
            local label = stock[key]
            if not put(function(v) return API.hotbars.SetSetting(index, label, v) end, after[key], API.hotbars.Setting(index, label)) then
              return false, "Could not change " .. label .. " for Hotbar " .. index .. "."
            end
          elseif key == "enabled" then
            local window = State.window(index)
            put(function(v) API.windows.Show(window, v) end, after[key], API.windows.Shown(window))
          elseif pageKey[key] then
            proposed[key], pageChanged = after[key], true
          elseif key == "rows" and after.legacyColumns then
            if not setting("hud.perRow." .. State.window(index), after.legacyColumns) or not setting(keyFor(index, key), "") then
              return false, "Could not restore the saved row layout."
            end
          elseif not setting(keyFor(index, key), coordinate and after.automaticPosition and "" or after[key]) then
            return false, "Could not save Hotbar " .. index .. " settings."
          end
        end
      end
      if pageChanged then
        local ok, message = put(function(v)
          local error = API.hotbars.SetPaging(index, v, v == paging and paging.basePage or nil)
          return error == nil, error
        end, proposed, paging)
        if not ok then return false, message or "Could not save paging rules." end
      end
      for j, kind in ipairs(State.textKinds) do
        for _, definition in ipairs(textFields) do
          local key = definition[1]
          local old, new = before.textStyles[kind][key], after.textStyles[kind][key]
          if old ~= new and not setting(keyFor(index, "text." .. j .. "." .. key), new) then
            return false, "Could not save hotbar text style."
          end
        end
      end
    end
    for key, value in pairs(draft.globals) do
      if value ~= baseline.globals[key] and not setting("hud.hotbar.global." .. key, value) then
        return false, "Could not save global hotbar settings."
      end
    end
    if next(draft.profiles) then
      local names = {}
      for _, name in ipairs(State.profileNames()) do names[#names + 1] = profileId(name) end
      for name, profile in pairs(draft.profiles) do
        local key = PROFILE .. profileId(name)
        for index, bar in ipairs(profile) do
          if not setting(key .. "." .. index, encodeBar(bar)) then return false, "Could not save the hotbar layout." end
        end
      end
      if not setting(PROFILE .. "names", table.concat(names, ",")) then return false, "Could not save the layout list." end
    end
    if draft.active ~= baseline.active and not setting(PROFILE .. "active", draft.active) then return false, "Could not name the active layout." end
    if stageWindows then
      local ok, message = stageWindows(setting)
      if not ok then return false, message or "Could not save the window settings." end
    end
    if not API.hotbars.FlushLayout() or not ui.FlushSettings() then return false, "Could not save this character's hotbar layout." end
    return applyBindings()
  end
  local ok, message = writeDraft()
  if not ok then
    for i = #undo, 1, -1 do undo[i]() end
    if #undo > 0 then
      local stockSaved = API.hotbars.FlushLayout()
      local packSaved = ui.FlushSettings()
      if not stockSaved or not packSaved then message = (message or "Apply failed.") .. " Could not confirm rollback on disk." end
    end
    return false, message
  end
  State.revert()
  return true
end

function State.previewBasePage(index, bar)
  local base = State.previewPages and State.previewPages[index]
  if base then return base end
  if State.hasDraftStart(index) then return bar.defaultPage end
  local paging = layout.paging(index)
  return paging and paging.basePage or bar.defaultPage
end

function State.previewPage(index, context)
  local bar = State.bar(index)
  local io = ui.GetIO()
  return (io.shift and bar.shiftPage > 0 and bar.shiftPage) or
    (io.ctrl and bar.ctrlPage > 0 and bar.ctrlPage) or (io.alt and bar.altPage > 0 and bar.altPage) or
    (context.combat and bar.combatPage > 0 and bar.combatPage) or (context.pet and bar.petPage > 0 and bar.petPage) or
    State.previewBasePage(index, bar)
end

function State.hasDraftStart(index)
  return draft and draft.bars[index].defaultPage ~= baseline.bars[index].defaultPage
end

State.isShown = layout.shown

modernHotbarManagerState = State
return State
