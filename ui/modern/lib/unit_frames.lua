-- The Modern unit frame editor and HUDs read the same settings and bar geometry.
modern = modern or { windows = {}, resetAll = false }
if modern.unitFrames then return modern.unitFrames end

local T = dofile("lib/theme.lua")
local Fade = dofile("lib/idle_fade.lua")
local API = hs.UI
local F = {}
modern.unitFrames = F

F.frames = { "Player", "Target", "Pet", "Party", "Cast", "Extended Targets" }
local builtins = { Player = "unit", Target = "unit", Pet = "unit", Party = "party", Cast = "cast",
  ["Extended Targets"] = "list" }
local additions = {}
F.presets = { "Hailstone Default", "Class Blocks", "Aura Rail", "Dark Plates", "Compact Rows", "Focus Outline",
  "Value Ledger", "Twin Rails", "Glass", "Class Tiles", "Combat Strip", "Gilded Frames", "Compact Vitals" }
F.resources = {
  Player = { "health", "mana", "endurance" },
  Target = { "health", "totHealth", "aggro" },
  Pet = { "health", "petTarget" },
  Party = { "health", "mana", "endurance", "pet" },
  Cast = { "cast" },
  ["Extended Targets"] = { "health", "mana", "endurance", "aggro" },
}
F.labels = { health = "Health", mana = "Mana", endurance = "Endurance", pet = "Pet health",
  totHealth = "Target of Target HP", petTarget = "Pet Target HP", aggro = "Aggro", cast = "Cast progress" }
F.editor = { frame = "Party", all = true, category = "Bars", resource = "health" }

local storage = "hud.unitFrames.v2"
-- Show pulsing bard songs (a Hailstone extension: RoF2's CastingWindow shows only during the cast itself) starts
-- from the former Player menu's setting, so Cast keeps what the player chose there.
local PULSING_SETTING = "player.showPulsingSongs"
-- Show cast bar's Always (a Hailstone extension for the same reason: the empty bar stays between casts) is Cast's
-- default while the former Player menu's Always show cast bar is on, so Cast keeps that choice too. Nothing writes
-- either setting now; a choice made under Cast is saved with Cast and wins over them.
local ALWAYS_SETTING = "player.alwaysShowCastBar"
-- ui.managed_frame_revision's second value is the settings revision: with it the saved frames are read again only
-- when it moves, and read straight from the host (T.Setting keeps a frame's first read).
local revision = ui.managed_frame_revision
if type(revision) == "function" then
  local _, settings = revision()
  if type(settings) ~= "number" then revision = nil end
else
  revision = nil
end
local readSetting = revision and ui.GetSetting or T.Setting
local function fieldDefault(field)
  if field.key == "showPulsingSongs" then return readSetting(PULSING_SETTING) == "1" end
  if field.key == "castMode" and readSetting(ALWAYS_SETTING) == "1" then return "Always" end
  return field.value
end

local colorDefaults = { health = "#e63d4d", mana = "#478fff", endurance = "#f7c242", pet = "#5cd68a",
  totHealth = "#e63d4d", petTarget = "#e63d4d", aggro = "#5cd68a", cast = "#609cdd" }
local placement = { "Main stack", "Above main", "Below main", "Split row", "Left rail", "Right rail",
  "Top edge", "Bottom edge" }
local fill = { "Left to right", "Right to left", "Bottom to top", "Top to bottom" }
local valuePlace = { "Inside bar", "Above bar", "Below bar", "Right of bar", "Name row", "Left of bar",
  "Value column", "Fill edge" }
local visibility = { "When available", "Below full", "Never" }
local align = { "Left", "Center", "Right" }
local exact = { ["Current / Max"] = true, Current = true, Missing = true, ["Exact + percent"] = true }
local anchors = { "Default layout", "Top left", "Top center", "Top right", "Center left", "Center", "Center right",
  "Bottom left", "Bottom center", "Bottom right" }
local positionKeys = { anchor = true, attach = true, x = true, y = true, snap = true, match = true }
-- Attach and match also affect frame width, so their edits still invalidate the styled geometry.
local positionOnly = { x = true, y = true, anchor = true, snap = true }
local linkedColors = { background = true, border = true, nameTint = true, textColor = true, track = true,
  selectionColor = true, lowColor = true }

function F.Kind(frame)
  return builtins[frame] or (additions[frame] and additions[frame].kind)
end

function F.IsAddon(frame)
  return additions[frame] ~= nil
end

function F.Label(frame)
  local desc = additions[frame]
  return desc and desc.title or frame
end

local function toggle(key, label, value)
  return { key = key, label = label, value = value, kind = "toggle" }
end
local function integer(key, label, value, low, high)
  return { key = key, label = label, value = value, low = low, high = high, kind = "integer" }
end
local function choice(key, label, value, options)
  return { key = key, label = label, value = value, options = options, kind = "choice" }
end
local function color(key, label, value)
  return { key = key, label = label, value = value, kind = "color" }
end

local function geometry(frame)
  local kind = F.Kind(frame)
  local party = kind == "party"
  local raid = kind == "raid"
  local defaultWidth = frame == "Extended Targets" and 205 or raid and 860 or party and 210 or frame == "Pet" and 240 or 300
  local fields = {
    integer("width", party and "Member width" or "Frame width", defaultWidth, raid and 300 or 118,
      raid and 1280 or party and 320 or 760),
    integer("padding", "Inner padding", 8, 3, 24),
    integer("gap", "Member or section spacing", 4, 0, 24),
    integer("barGap", "Bar spacing", 3, 0, 16),
    integer("railWidth", "Side rail width (%)", 25, 12, 36),
    integer("healthSideWidth", "Health side width (%)", 24, 12, 36),
    toggle("reserveRails", "Keep side rails aligned", true),
  }
  if party then
    fields[#fields + 1] = integer("columns", "Members per row", 1, 1, 5)
    fields[#fields + 1] = toggle("fillDown", "Fill each column before the next", false)
    fields[#fields + 1] = toggle("reverse", "Reverse member order", false)
    fields[#fields + 1] = toggle("showEmpty", "Reserve empty slots", false)
    fields[#fields + 1] = toggle("equal", "Match member card heights", true)
  end
  if raid then
    fields[#fields + 1] = integer("height", "Frame height", 600, 150, 1000)
    fields[#fields + 1] = integer("columns", "Subgroups per row", 4, 1, 6)
    fields[#fields + 1] = toggle("showEmpty", "Show empty subgroup rows", true)
  end
  return fields
end

local function position()
  local attach = choice("attach", "Attach to frame", "Screen", { "Screen" })
  attach.dynamic = true
  return {
    attach, choice("anchor", "Anchor point", anchors[1], anchors),
    integer("x", "Horizontal offset", 0, -4096, 4096), integer("y", "Vertical offset", 0, -2160, 2160),
    toggle("snap", "Snap offsets to grid", true), toggle("match", "Match attached width", false),
  }
end

local petUnavailableText = { showStatus = true, statusSlot = true, showRoles = true, showClass = true, showLevel = true }
local function visuals(frame)
  local link = choice("linkColors", "Link frame colors", "Independent", { "Independent" })
  link.dynamic = true
  local fields = {
    toggle("showName", "Unit name", true), toggle("nameInside", "Name inside health bar", false),
    choice("nameSlot", "Name text slot", "Header", { "Header", "Health bar", "Hidden" }),
    choice("nameAnchor", "Name anchor", "Left", align),
    toggle("showStatus", "Status text", true), toggle("showRoles", "Group role markers", true),
    choice("statusSlot", "Status text slot", "Header", { "Header", "Health bar", "Hidden" }),
    choice("statusAnchor", "Status anchor", "Right", align),
    toggle("showClass", "Class name", false), toggle("showLevel", "Level", false),
    choice("nameColor", "Name color source", "Default", { "Default", "Class", "Con", "Custom" }),
    color("nameTint", "Custom name color", "#f1f4f8"), color("textColor", "Readout color", "#f1f4f8"),
    choice("textSize", "Text size", "Default", { "Small", "Default", "Large" }),
    toggle("groupDigits", "Group digits", true), toggle("abbreviate", "Abbreviate large values", false),
    toggle("showHeader", "Frame heading", true), link, color("background", "Frame background", "#1b222d"),
    color("border", "Frame border", "#384656"), integer("opacity", "Frame opacity (%)", 100, 15, 100),
    integer("radius", "Frame corner radius", 5, 0, 16), integer("barRadius", "Bar corner radius", 3, 0, 12),
    integer("borderWidth", "Border thickness", 1, 0, 4),
    toggle("selection", "Highlight current target", false), color("selectionColor", "Selection color", "#eb955e"),
  }
  if frame == "Pet" then
    for i = #fields, 1, -1 do
      local field = fields[i]
      if petUnavailableText[field.key] then table.remove(fields, i)
      elseif field.key == "nameColor" then field.options = { "Default", "Custom" }
      elseif field.key == "statusAnchor" then field.label = "Name row readout anchor" end
    end
  end
  return fields
end

-- Idle fading belongs to a whole HUD window, including a frame that still uses its stock renderer.
local fadeFields = {
  choice("fadeMode", "Idle fading", "Use global", Fade.modes),
  toggle("fadeHover", "Show on hover", true),
  toggle("fadeChange", "Show on change", true),
  integer("fadeOpacity", "Idle opacity (%)", 20, 0, 100),
  integer("fadeDelay", "Stay visible (ms)", 3000, 0, 30000),
  integer("fadeDuration", "Fade duration (ms)", 500, 0, 3000),
  toggle("fadeCombat", "In combat", false),
  toggle("fadeTarget", "Have a target", false),
  toggle("fadePet", "Have a pet", false),
}
local fadeKeys = {}
for _, field in ipairs(fadeFields) do
  field.fadeOption = field.key ~= "fadeMode"
  fadeKeys[field.key] = true
end

local function show(frame)
  local fields = {
    toggle("hidden", "Hide frame", false),
    choice("combat", "Show in combat", "Always", { "Always", "Only in combat", "Only out of combat" }),
    toggle("clickThrough", "Click through frame", false), toggle("tooltip", "Show unit tooltips", true),
  }
  if frame == "Party" then
    fields[#fields + 1] = toggle("hideSolo", "Hide while solo", true)
    fields[#fields + 1] = toggle("showActions", "Invite and disband buttons", true)
    fields[#fields + 1] = toggle("showMercs", "Show mercenaries", true)
    fields[#fields + 1] = toggle("showSelf", "Include yourself in party", false)
    fields[#fields + 1] = toggle("pinSelf", "Pin yourself first", false)
    fields[#fields + 1] = toggle("pinLeader", "Pin group leader first", false)
    fields[#fields + 1] = toggle("slotNumbers", "Show member slot numbers", false)
    fields[#fields + 1] = toggle("partyCount", "Show member count", true)
    fields[#fields + 1] = toggle("deadOverlay", "Dim dead members", true)
    fields[#fields + 1] = choice("outOfZone", "Out-of-zone members", "show", { "show", "fade", "hide" })
    fields[#fields + 1] = choice("offline", "Offline or linkdead members", "fade", { "show", "fade", "hide" })
    fields[#fields + 1] = choice("rangeBehavior", "Out-of-range members", "show", { "show", "fade", "hide" })
    fields[#fields + 1] = integer("range", "Range threshold", 100, 10, 350)
    fields[#fields + 1] = integer("rangeOpacity", "Faded member opacity (%)", 55, 15, 100)
    fields[#fields + 1] = choice("sort", "Member order", "roster", { "roster", "name", "class", "roles", "health" })
    fields[#fields + 1] = toggle("showPet", "Show member pets", true)
    fields[#fields + 1] = toggle("petName", "Show pet names", false)
    fields[#fields + 1] = toggle("petClick", "Click pet bar to target pet", true)
  elseif frame == "Target" then
    fields[#fields + 1] = toggle("hideNoTarget", "Hide without a target", true)
    fields[#fields + 1] = toggle("showCorpse", "Show corpse targets", true)
    fields[#fields + 1] = toggle("showAssistMismatch", "Assist mismatch", true)
    fields[#fields + 1] = choice("assistSource", "Assist Source", "auto",
      { "auto", "raid", "raid1", "raid2", "raid3", "group" })
  elseif frame == "Pet" then
    fields[#fields + 1] = toggle("hideNoPet", "Hide without a pet", false)
  end
  if builtins[frame] then
    for _, field in ipairs(fadeFields) do fields[#fields + 1] = field end
  end
  return fields
end

-- times: the stock Target shows a buff's duration under a minute, so a customised one does too.
local function effectFields(enabled, times, columns)
  return {
    toggle("showAuras", "Dock effects to frame", enabled),
    choice("auraPlace", "Effect dock", "Below", { "Above", "Below", "Left", "Right" }),
    integer("auraSize", "Effect icon size", 22, 12, 40),
    integer("auraColumns", "Effect icons per row", columns or 12, 1, 16),
    integer("auraGap", "Icon spacing", 3, 0, 8),
    toggle("showBuffs", "Buffs", true), toggle("showDebuffs", "Detrimentals", true),
    toggle("showAuraTimes", "Effect duration", times), toggle("showAuraTooltips", "Effect tooltips", true),
  }
end

local function extras(frame)
  if frame == "Cast" then
    return {
      choice("dockMode", "Cast position", "Attached", { "Attached", "Detached" }),
      choice("castMode", "Show cast bar", "Stock", { "Stock", "Casting", "Always", "Never" }),
      toggle("showCastName", "Spell name", true), toggle("showCastTime", "Time remaining", true),
      toggle("showPulsingSongs", "Show pulsing bard songs", false),
    }
  end
  if frame == "Extended Targets" then
    return {
      integer("visibleRows", "Visible slots", 6, 1, 20),
      integer("rowHeight", "Minimum row height", 22, 15, 64),
      toggle("autoExpand", "Auto-expand to filled slots", false),
      toggle("keepEmpty", "Show empty slots", true),
    }
  end
  if F.Kind(frame) == "raid" then
    return {
      choice("sort", "Sort members within subgroup", "roster", { "roster", "name", "class", "roles" }),
      toggle("showSubgroup", "Show subgroup headings", true),
    }
  end
  if frame == "Player" then
    return {
      toggle("showXp", "Experience bar", true), toggle("showAA", "AA experience", true),
      toggle("showCombat", "Combat indicator", true), toggle("showRest", "Rest timer", true),
      toggle("showAutoAttack", "Auto-attack glow", true),
      table.unpack(effectFields(false, false)),
    }
  end
  if frame == "Target" then
    return {
      toggle("showCon", "Con indicator", true), toggle("conOutline", "Match border to target con", true),
      toggle("showTot", "Show Target of Target HP", true), toggle("showTotName", "Show Target of Target name", true),
      toggle("showAggro", "Aggro meter", true), toggle("showAggroTop", "Top other threat", true),
      integer("aggroThreshold", "Threat caution threshold (%)", 76, 40, 100),
      color("aggroWarning", "Caution color", "#f7c242"), color("aggroAlert", "Maximum threat color", "#e63d4d"),
      table.unpack(effectFields(true, true)),
    }
  end
  if frame == "Pet" then
    return {
      toggle("showPetTarget", "Show pet target HP", true), toggle("showPetTargetName", "Show pet target name", true),
      toggle("showOtherPets", "Show additional pets", true), toggle("petClick", "Click pet health to target pet", true),
      toggle("showPetCommands", "Show pet commands", true),
      integer("petCommandColumns", "Commands per row", 4, 1, 7),
      table.unpack(effectFields(true, false, 9)),
    }
  end
  return {}
end

local function barFields(frame, id)
  local party, target, pet = F.Kind(frame) == "party", frame == "Target", frame == "Pet"
  local health = id == "health"
  local heights = party and { health = 10, mana = 4, endurance = 4, pet = 5 }
      or target and { health = 18, totHealth = 8, aggro = 8 }
      or pet and { health = 10, petTarget = 5 }
      or { health = 16, mana = 9, endurance = 6, cast = 14, aggro = 8, pet = 5, totHealth = 8 }
  local places = { table.unpack(placement) }
  if not health and id ~= "cast" then
    places[#places + 1] = "Inside health top"
    places[#places + 1] = "Inside health bottom"
    places[#places + 1] = "Left of health"
    places[#places + 1] = "Right of health"
  end
  local readouts = { "Hidden", "Percent" }
  if not target and id ~= "cast" and id ~= "petTarget" and frame ~= "Extended Targets" then
    for _, value in ipairs({ "Current / Max", "Current", "Missing", "Exact + percent" }) do
      readouts[#readouts + 1] = value
    end
  end
  if id == "aggro" then readouts[#readouts + 1] = "Threat summary" end
  if id == "cast" then readouts[#readouts + 1] = "Spell and time" end
  local readout = health and (party or target or pet) and "Percent" or health and "Exact + percent" or "Hidden"
  if id == "totHealth" then readout = "Percent" end
  if id == "aggro" then readout = "Threat summary" end
  if id == "cast" then readout = "Spell and time" end
  if frame == "Extended Targets" and health then readout = "Percent" end
  local defaultPlace = "Main stack"
  if party and (id == "mana" or id == "endurance") then defaultPlace = "Split row" end
  if id == "pet" or id == "totHealth" or id == "aggro" or id == "petTarget" then defaultPlace = "Below main" end
  local paint = pet and { "Custom" } or { "Custom", "Class" }
  if target then paint[#paint + 1] = "Con" end
  if health or id == "totHealth" or id == "petTarget" then paint[#paint + 1] = "Health gradient" end
  if id == "aggro" then paint[#paint + 1] = "Threat level" end
  return {
    choice("show", "Show bar", "When available", visibility),
    choice("place", "Placement", defaultPlace, places),
    integer("height", "Height", heights[id] or 8, 3, 60), integer("width", "Width in slot (%)", id == "pet" and 94 or 100, 18, 100),
    choice("align", "Alignment in slot", id == "pet" and "Right" or "Left", align),
    integer("x", "X offset", 0, -20, 20), integer("y", "Y offset", 0, -20, 20),
    choice("fill", "Fill direction", fill[1], fill),
    choice("paint", "Fill color source", target and id == "aggro" and "Threat level" or "Custom", paint),
    color("color", "Custom fill", colorDefaults[pet and health and "pet" or id]),
    integer("opacity", "Fill opacity (%)", 100, 15, 100),
    choice("texture", "Bar texture", "Hailstone", { "Hailstone", "Flat", "Segmented",
      "Soft gradient", "Diagonal stripes", "Pips" }),
    toggle("smooth", "Smooth bar transitions", true),
    choice("readout", "Readout", readout, readouts),
    choice("readoutPlace", "Readout placement", health and (party or target or pet) and "Name row"
      or (id == "totHealth" or id == "aggro") and "Right of bar" or "Inside bar", valuePlace),
    choice("readoutAlign", "Readout alignment", "Right", align),
    choice("fallback", "Unavailable exact value", "Percent", { "Percent", "Blank", "Dash" }),
    toggle("hideFull", "Hide readout when full", false),
  }
end

local function barStyle()
  return {
    color("track", "Empty track color", "#0d131b"), integer("trackOpacity", "Track opacity (%)", 100, 0, 100),
    integer("valueColumnWidth", "Value column width (%)", 44, 20, 55),
    toggle("lowHealth", "Highlight low health", true), integer("lowThreshold", "Low health threshold (%)", 25, 5, 90),
    color("lowColor", "Low health color", "#ff6b33"), toggle("lowOutline", "Outline at low health", false),
    choice("order", "Order within a slot", "Health first", { "Health first", "Secondary first", "Reverse" }),
  }
end

local specs, lookups = {}, {}
local function registerSpec(frame)
  local spec = { Layout = geometry(frame), Appearance = visuals(frame), Visibility = show(frame), Extras = extras(frame),
    Shared = barStyle(), Position = position(), Bars = {} }
  local desc = additions[frame]
  if desc then
    for _, option in ipairs(desc.options or {}) do
      local field = {}
      for k, v in pairs(option) do field[k] = v end
      field.key = "extra." .. field.key
      spec.Extras[#spec.Extras + 1] = field
    end
  end
  local lookup = {}
  for _, category in ipairs({ "Layout", "Appearance", "Visibility", "Extras", "Shared", "Position" }) do
    for _, field in ipairs(spec[category]) do lookup[field.key] = field end
  end
  for _, id in ipairs(F.resources[frame]) do
    spec.Bars[id] = barFields(frame, id)
    for _, field in ipairs(spec.Bars[id]) do lookup[id .. "." .. field.key] = field end
  end
  specs[frame], lookups[frame] = spec, lookup
end
for _, frame in ipairs(F.frames) do registerSpec(frame) end

function F.Fields(frame, category, id)
  local spec = specs[frame]
  if not spec then return nil end
  if category == "Bars" then return spec.Bars[id] end
  return spec[category]
end

local function allowed(field, value)
  if not field then return nil end
  if field.dynamic then
    if value == field.value or (type(value) == "string" and (builtins[value] or additions[value]
          or value:match("^addon:[%x]+/[%w_%-]+$"))) then return value end
    return nil
  end
  if field.kind == "toggle" then
    if value == true or value == "true" then return true end
    if value == false or value == "false" then return false end
  elseif field.kind == "integer" then
    local n = math.tointeger(tonumber(value) or math.huge)
    if n and n >= field.low and n <= field.high then return n end
  elseif field.kind == "color" then
    if type(value) == "string" and (value:match("^#%x%x%x%x%x%x$") or
        field.key:sub(1, 6) == "extra." and value:match("^#%x%x%x%x%x%x%x%x$")) then return value:lower() end
  elseif field.kind == "choice" then
    for _, v in ipairs(field.options) do if value == v then return v end end
  end
  return nil
end

local presets = {
  ["Hailstone Default"] = {},
  ["Class Blocks"] = {
    nameInside = true, background = "#1c2229", ["health.height"] = 38, ["health.paint"] = "Class",
    ["health.readoutPlace"] = "Inside bar", ["health.readout"] = "Current / Max",
    ["mana.place"] = "Below main", ["mana.height"] = 6, ["endurance.place"] = "Inside health bottom",
    ["endurance.height"] = 4, ["endurance.width"] = 42, ["pet.width"] = 85,
  },
  ["Aura Rail"] = {
    nameColor = "Class", background = "#131b24", ["health.height"] = 26, ["health.paint"] = "Class",
    ["health.readoutPlace"] = "Inside bar", ["health.readout"] = "Percent",
    ["mana.place"] = "Right rail", ["mana.fill"] = "Bottom to top", ["mana.height"] = 26,
    ["mana.readout"] = "Percent", ["endurance.place"] = "Below main", ["endurance.height"] = 4,
    showAuras = true, auraPlace = "Left", auraColumns = 2, auraSize = 16,
  },
  ["Dark Plates"] = {
    nameColor = "Class", background = "#0d1117", border = "#26303d", radius = 3, barRadius = 1,
    ["health.color"] = "#27343e", ["health.height"] = 24, ["health.readoutPlace"] = "Inside bar",
    ["health.readout"] = "Exact + percent", ["mana.place"] = "Inside health bottom",
    ["mana.height"] = 3, ["mana.color"] = "#49c6de", ["mana.readout"] = "Hidden",
    ["endurance.place"] = "Below main", ["endurance.height"] = 3, ["endurance.width"] = 42,
    ["endurance.align"] = "Right", showAuras = true, auraPlace = "Below", auraColumns = 4, auraSize = 16,
  },
  ["Compact Rows"] = {
    padding = 3, gap = 3, barGap = 1, radius = 3, barRadius = 2, nameInside = true, textSize = "Small",
    background = "#151d21", border = "#34434b", ["health.paint"] = "Class", ["health.opacity"] = 78,
    ["health.height"] = 20, ["health.readout"] = "Percent", ["health.readoutPlace"] = "Inside bar",
    ["mana.place"] = "Inside health bottom", ["mana.height"] = 3, ["mana.width"] = 38, ["mana.readout"] = "Hidden",
    ["endurance.show"] = "Never", ["pet.show"] = "Never", showAuras = false,
  },
  ["Compact Vitals"] = {
    width = 204, padding = 3, gap = 2, barGap = 1, radius = 3, barRadius = 2, textSize = "Small",
    background = "#101a25", border = "#35495c", track = "#243241", selection = true, lowOutline = true,
    ["health.height"] = 17, ["health.color"] = "#ae4057", ["health.readout"] = "Percent",
    ["health.readoutPlace"] = "Inside bar", ["mana.color"] = "#336cad", ["endurance.color"] = "#98701f",
    ["mana.place"] = "Split row", ["mana.height"] = 14, ["mana.readout"] = "Percent",
    ["endurance.place"] = "Split row", ["endurance.height"] = 14, ["endurance.readout"] = "Percent",
    ["pet.height"] = 14, ["pet.width"] = 100, ["pet.readout"] = "Percent",
    showAuras = true, auraColumns = 12, auraSize = 16, auraGap = 1,
  },
  ["Focus Outline"] = {
    nameInside = true, padding = 6, radius = 3, opacity = 78, selection = true, background = "#283742", border = "#465a69",
    ["health.color"] = "#334850", ["health.height"] = 19, ["health.readoutPlace"] = "Inside bar",
    ["mana.place"] = "Above main", ["mana.width"] = 57, ["mana.align"] = "Right", ["mana.height"] = 4,
    ["mana.x"] = -4, ["mana.opacity"] = 76, ["endurance.place"] = "Below main", ["endurance.height"] = 3,
    ["endurance.width"] = 72, ["endurance.opacity"] = 66, ["pet.width"] = 62,
  },
  ["Value Ledger"] = {
    width = 326, padding = 9, gap = 4, barGap = 3, radius = 3, barRadius = 2, textSize = "Small",
    background = "#151b22", border = "#384653", track = "#293541", textColor = "#eaf1f7",
    ["health.color"] = "#d36567", ["mana.color"] = "#639ee5", ["endurance.color"] = "#d8ae5d",
    ["pet.color"] = "#6bb58e",
  },
  ["Twin Rails"] = {
    width = 288, padding = 6, barGap = 4, railWidth = 23, background = "#142027", border = "#435e67",
    ["health.height"] = 24, ["health.color"] = "#ca6a78", ["health.texture"] = "Soft gradient",
    ["health.readout"] = "Percent", ["health.readoutPlace"] = "Inside bar",
    ["mana.place"] = "Left rail", ["mana.fill"] = "Bottom to top", ["mana.height"] = 24,
    ["mana.texture"] = "Diagonal stripes", ["mana.readout"] = "Hidden",
    ["endurance.place"] = "Right rail", ["endurance.fill"] = "Bottom to top", ["endurance.height"] = 24,
    ["endurance.texture"] = "Pips", ["endurance.readout"] = "Hidden", ["pet.place"] = "Bottom edge",
  },
  ["Glass"] = {
    width = 288, padding = 7, barGap = 3, opacity = 80, radius = 8, barRadius = 6,
    background = "#203044", border = "#526b8d", track = "#162139",
    ["health.color"] = "#cb719b", ["health.height"] = 22, ["health.texture"] = "Soft gradient",
    ["health.readout"] = "Percent", ["health.readoutPlace"] = "Fill edge",
    ["mana.place"] = "Top edge", ["mana.height"] = 5, ["mana.texture"] = "Soft gradient",
    ["endurance.place"] = "Bottom edge", ["endurance.width"] = 70, ["endurance.align"] = "Right",
    ["endurance.height"] = 5, ["endurance.texture"] = "Soft gradient",
    ["pet.place"] = "Right of health", ["pet.height"] = 7, ["pet.texture"] = "Soft gradient",
  },
  ["Class Tiles"] = {
    width = 246, padding = 4, gap = 2, barGap = 2, radius = 3, barRadius = 2, textSize = "Large",
    background = "#19202a", border = "#3b4858", track = "#222e3b", lowHealth = false, lowOutline = true,
    ["health.height"] = 38, ["health.paint"] = "Class", ["health.color"] = "#667eb4",
    ["health.texture"] = "Soft gradient", ["health.readout"] = "Percent",
    ["health.readoutPlace"] = "Inside bar", ["health.readoutAlign"] = "Center",
    ["mana.place"] = "Inside health bottom", ["mana.height"] = 4, ["mana.width"] = 70, ["mana.texture"] = "Flat",
    ["endurance.place"] = "Bottom edge", ["endurance.height"] = 3, ["endurance.texture"] = "Flat",
    ["pet.place"] = "Below main", ["pet.height"] = 4, ["pet.texture"] = "Flat",
  },
  ["Combat Strip"] = {
    width = 238, columns = 5, padding = 4, gap = 4, barGap = 2, radius = 2, barRadius = 1, textSize = "Small",
    background = "#151a1f", border = "#34464c", track = "#273037", nameColor = "Class", nameAnchor = "Center",
    ["health.height"] = 13, ["health.color"] = "#5d827c", ["health.texture"] = "Segmented",
    ["health.readout"] = "Percent", ["health.readoutPlace"] = "Inside bar", ["health.readoutAlign"] = "Center",
    ["mana.place"] = "Bottom edge", ["mana.height"] = 4, ["mana.texture"] = "Flat", ["mana.readout"] = "Hidden",
    ["endurance.place"] = "Top edge", ["endurance.height"] = 3, ["endurance.texture"] = "Flat",
    ["pet.place"] = "Below main", ["pet.height"] = 3, ["pet.texture"] = "Flat",
    showAuras = true, auraPlace = "Below", auraColumns = 8, auraSize = 16,
  },
  ["Gilded Frames"] = {
    width = 338, padding = 7, gap = 6, barGap = 3, radius = 6, barRadius = 4,
    background = "#151f2d", border = "#b18c50", track = "#182b43", selectionColor = "#edc178",
    ["health.height"] = 26, ["health.color"] = "#4a83b6", ["health.texture"] = "Soft gradient",
    ["health.readout"] = "Percent", ["health.readoutPlace"] = "Inside bar",
    ["mana.place"] = "Below main", ["mana.height"] = 7, ["mana.texture"] = "Soft gradient",
    ["endurance.place"] = "Bottom edge", ["endurance.height"] = 4, ["endurance.color"] = "#bf9b61",
    ["endurance.texture"] = "Soft gradient", ["pet.place"] = "Below main", ["pet.height"] = 6,
    showAuras = true, auraPlace = "Above", auraColumns = 6, auraSize = 18,
  },
}
local partyWidths = { ["Aura Rail"] = 252, ["Dark Plates"] = 238, ["Compact Rows"] = 164, ["Focus Outline"] = 215,
  ["Value Ledger"] = 306, ["Twin Rails"] = 232, ["Glass"] = 236,
  ["Class Tiles"] = 166, ["Combat Strip"] = 128, ["Gilded Frames"] = 258, ["Compact Vitals"] = 160 }
local targetWidths = { ["Aura Rail"] = 320, ["Compact Rows"] = 230, ["Focus Outline"] = 275,
  ["Value Ledger"] = 326, ["Twin Rails"] = 288, ["Glass"] = 288,
  ["Class Tiles"] = 246, ["Combat Strip"] = 243, ["Gilded Frames"] = 338, ["Compact Vitals"] = 212 }
local castStyles = {
  ["Class Blocks"] = { 18, "#62a6ef", "Flat" }, ["Aura Rail"] = { 12, "#55c8d9", "Flat" },
  ["Dark Plates"] = { 18, "#ad8ddb", "Flat" }, ["Compact Rows"] = { 8, "#609cdd", "Hailstone" },
  ["Focus Outline"] = { 15, "#edb771", "Segmented" }, ["Value Ledger"] = { 8, "#79acd5", "Flat" },
  ["Twin Rails"] = { 13, "#63b5d0", "Diagonal stripes" }, ["Glass"] = { 14, "#8faee7", "Soft gradient" },
  ["Class Tiles"] = { 13, "#c186bc", "Flat" }, ["Combat Strip"] = { 9, "#87aba6", "Segmented" },
  ["Gilded Frames"] = { 16, "#d0a768", "Soft gradient" },
  ["Compact Vitals"] = { 5, "#68bde0", "Flat" },
}

local resolvedPresets = {}
local function presetValues(frame, name)
  local frameValues = resolvedPresets[frame]
  if not frameValues then frameValues = {}; resolvedPresets[frame] = frameValues end
  if frameValues[name] then return frameValues[name] end
  local values = {}
  for presetKey, value in pairs(presets[name]) do
    local key = presetKey
    if frame == "Target" then key = key:gsub("^mana%.", "aggro."):gsub("^endurance%.", "totHealth.") end
    if frame == "Pet" then
      key = key:gsub("^mana%.", "petTarget.")
      if key == "health.paint" and value == "Class" then value = "Health gradient" end
    end
    local v = allowed(lookups[frame][key], value)
    if v ~= nil then values[key] = v end
  end
  if name ~= "Hailstone Default" then
    if frame == "Party" then values.width = partyWidths[name] end
    if frame == "Target" then
      values.width, values["health.readout"] = targetWidths[name], "Percent"
      values["aggro.readout"] = name == "Aura Rail" and "Percent" or "Hidden"
      if name == "Aura Rail" then values["aggro.readoutPlace"] = "Inside bar" end
      if name == "Dark Plates" then values["aggro.paint"] = "Custom" end
      if values["health.paint"] == "Class" then values["health.paint"] = "Con" end
      if values.nameColor == "Class" then values.nameColor = "Con" end
      values["totHealth.show"], values["totHealth.readout"] = "When available", "Percent"
      values["totHealth.height"] = math.max(13, values["totHealth.height"] or 0)
      if name == "Class Blocks" then values["totHealth.place"] = "Bottom edge" end
      if name == "Twin Rails" then
        values["totHealth.readoutPlace"], values["totHealth.readoutAlign"] = "Inside bar", "Center"
      elseif name == "Gilded Frames" then
        values.conOutline, values.healthSideWidth = false, 28
        values["totHealth.place"], values["totHealth.height"] = "Right of health", 20
        values["totHealth.readoutPlace"], values["totHealth.readoutAlign"] = "Inside bar", "Center"
        values["totHealth.color"] = "#559d8c"
      end
    end
    if F.Kind(frame) == "cast" and lookups[frame]["cast.height"] then
      values["cast.height"], values["cast.color"], values["cast.texture"] = table.unpack(castStyles[name])
      if lookups[frame].castMode then values.castMode = "Casting" end
    end
    if name == "Compact Vitals" then
      -- Keep long readouts in their own lane. Threat can exceed 100%, even with a full bar.
      if frame == "Player" then
        values.width, values.showClass, values.showLevel = 244, true, true
        values["health.readout"] = "Exact + percent"
        values["mana.readout"], values["endurance.readout"] = "Current / Max", "Current / Max"
      elseif frame == "Target" then
        values.auraSize, values.auraGap = 22, 2
        values["aggro.readout"], values["aggro.readoutPlace"] = "Threat summary", "Inside bar"
        values["totHealth.readoutPlace"] = "Inside bar"
      elseif frame == "Party" then
        values.nameInside, values["pet.place"] = true, "Split row"
      elseif frame == "Pet" then
        values.nameInside = true
      elseif frame == "Extended Targets" then
        values.nameInside, values.rowHeight, values.width = true, 16, 184
        values["aggro.place"], values["aggro.readoutPlace"] = "Right of health", "Inside bar"
        values["aggro.height"], values.healthSideWidth = 17, 27
      elseif frame == "Cast" then
        values["cast.readoutPlace"] = "Name row"
      end
    elseif name == "Value Ledger" then
      for _, id in ipairs(F.resources[frame]) do
        local key = id .. "."
        if id == "cast" then
          values[key .. "readout"], values[key .. "readoutPlace"] = "Spell and time", "Name row"
        else
          values[key .. "place"], values[key .. "height"], values[key .. "width"] = "Main stack", 14, 100
          values[key .. "texture"], values[key .. "readoutPlace"] = "Flat", "Value column"
          values[key .. "readout"] = id == "aggro" and "Threat summary"
            or allowed(lookups[frame][key .. "readout"], "Current / Max") or "Percent"
        end
      end
    end
  end
  frameValues[name] = values
  return values
end

local castVisibility = { castMode = true, showPulsingSongs = true }
-- Changing the assist to follow works with the stock Target and survives a change of appearance.
local targetAssist = { showAssistMismatch = true, assistSource = true }
local legacyPlayerCast = {
  castMode = "castMode", showPulsingSongs = "showPulsingSongs", showCastName = "showCastName",
  castHeight = "cast.height", castWidth = "cast.width", castColor = "cast.color",
}

local function stock(frame, record)
  if not record then return true end
  if record.preset ~= F.presets[1] or record.edits.match then return false end
  for key in pairs(record.edits) do
    if not positionKeys[key] and not fadeKeys[key] and not (frame == "Cast" and castVisibility[key])
        and not (frame == "Target" and targetAssist[key]) then return false end
  end
  return true
end

local function decode(raw)
  local result = {}
  if type(raw) ~= "string" or #raw > 65536 then return result end
  raw = raw:gsub("^2:", "")
  for part in raw:gmatch("[^|]+") do
    local frame, name, values = part:match("^([^;]+);([^;]+);(.*)$")
    if builtins[frame] and presets[name] then
      local record = { preset = name, edits = {} }
      for key, value in values:gmatch("([%w_.%-]+)=([^;]+);") do
        if key == "fade" and value == "true" and not record.edits.fadeMode then record.edits.fadeMode = "Custom" end
        local moved = frame == "Player" and legacyPlayerCast[key]
        local field = moved and lookups.Cast[moved] or lookups[frame][key]
        local v = allowed(field, value)
        if v ~= nil then record.edits[key] = v end
      end
      result[frame] = record
    end
  end
  local player, cast = result.Player, result.Cast
  if player then
    local wasStock = stock("Cast", cast)
    for oldKey, newKey in pairs(legacyPlayerCast) do
      local value = player.edits[oldKey]
      if value ~= nil and (wasStock or castVisibility[newKey]) then
        cast = cast or { preset = F.presets[1], edits = {} }
        -- Detached bars already used Cast alone. Keep explicit Cast edits, including false.
        if cast.edits.dockMode ~= "Detached" and cast.edits[newKey] == nil then
          cast.edits[newKey] = value
          result.Cast = cast
        end
      end
      player.edits[oldKey] = nil
    end
    if player.preset == F.presets[1] and not next(player.edits) then result.Player = nil end
  end
  return result
end

local encodedRecords = setmetatable({}, { __mode = "k" })
local function encodeRecord(frame, record)
  local encoded = encodedRecords[record]
  if not encoded then
    local edits, keys = {}, {}
    for key in pairs(record.edits) do keys[#keys + 1] = key end
    table.sort(keys)
    for _, key in ipairs(keys) do edits[#edits + 1] = key .. "=" .. tostring(record.edits[key]) .. ";" end
    encoded = frame .. ";" .. record.preset .. ";" .. table.concat(edits)
    encodedRecords[record] = encoded
  end
  return encoded
end

local function encode(records, changedFrame, changedRecord)
  local parts = {}
  for _, frame in ipairs(F.frames) do
    local record = records[frame]
    if frame == changedFrame then record = changedRecord end
    if record then parts[#parts + 1] = encodeRecord(frame, record) end
  end
  return "2:" .. table.concat(parts, "|")
end

local setting, records, configs = nil, {}, {}
local draft, draftBase
local draftConfigs, positions, linkChoices = {}, {}, {}
local previewRevision = 0
local draftGeometryRevision, draftFrameRevisions = 0, {}
local savedPositionRevision, draftPositionRevision = 0, 0
local lastSettings
local pulsingDefault, alwaysDefault

local function invalidateDraft()
  draftConfigs, linkChoices, draftFrameRevisions = {}, {}, {}
  previewRevision = previewRevision + 1
end

local function invalidateSaved()
  configs, positions = {}, {}
  previewRevision = previewRevision + 1
end

local function reload()
  -- The saved frames and the cast bar's defaults are settings: nothing to read again until the settings
  -- revision moves (a setting written, a character's settings or a layout profile loaded).
  if revision then
    local _, settings = revision()
    if settings == lastSettings then return end
    lastSettings = settings
  end
  local pulsing, always = readSetting(PULSING_SETTING), readSetting(ALWAYS_SETTING)
  if pulsing ~= pulsingDefault or always ~= alwaysDefault then
    pulsingDefault, alwaysDefault = pulsing, always
    invalidateSaved()
    invalidateDraft()
  end
  local raw = readSetting(storage) or ""
  if raw ~= setting then
    local fresh = decode(raw)
    for _, frame in ipairs(F.frames) do records[frame] = fresh[frame] end
    setting = raw
    invalidateSaved()
  end
end

local function clone(record)
  if not record then return nil end
  local out = { preset = record.preset, edits = {} }
  for key, value in pairs(record.edits) do out.edits[key] = value end
  return out
end

local function cloneRecords(source)
  local result = {}
  for frame, record in pairs(source) do result[frame] = clone(record) end
  return result
end

local function equivalent(a, b)
  if a == b then return true end
  if not a or not b or a.preset ~= b.preset then return false end
  for k, v in pairs(a.edits) do if b.edits[k] ~= v then return false end end
  for k, v in pairs(b.edits) do if a.edits[k] ~= v then return false end end
  return true
end

local function valueOf(frame, record, key)
  local fields = lookups[frame]
  local field = fields and fields[key]
  if not field then return nil end
  if record then
    local v = record.edits[key]
    if v ~= nil then return v end
    v = presetValues(frame, record.preset)[key]
    if v ~= nil then return v end
  end
  return fieldDefault(field)
end

local function sourceOf(frame, state, field, follows)
  local seen
  while state do
    local row = state[frame]
    local target = valueOf(frame, row, field)
    if not target or not lookups[target] or target == frame or (seen and seen[target])
        or (follows and not follows(frame, row)) then break end
    seen = seen or {}
    seen[frame], frame = true, target
  end
  return frame
end

local function followsMatchedWidth(frame, record)
  return valueOf(frame, record, "match")
end

local function effectiveWidth(frame, state)
  local source = sourceOf(frame, state, "attach", followsMatchedWidth)
  return valueOf(source, state[source], "width") or valueOf(frame, state[frame], "width")
end

local function effectiveColor(frame, key, state)
  local source = sourceOf(frame, state, "linkColors")
  return valueOf(source, state[source], key) or valueOf(frame, state[frame], key)
end

local function positionActive(c)
  return c.x ~= 0 or c.y ~= 0 or c.anchor ~= anchors[1] or c.attach ~= "Screen"
end

local function refreshPosition(c, frame, record)
  if not c then return end
  for key in pairs(positionOnly) do c[key] = valueOf(frame, record, key) end
  c.positionActive = positionActive(c)
end

local function savePosition(frame, record)
  local raw = encode(records, frame, record)
  if ui.SetSetting(storage, raw) == false then return false, "Could not save unit frame settings." end
  if revision then
    local _, current = revision()
    lastSettings = current
  end
  setting, records[frame], positions[frame] = raw, record, nil
  refreshPosition(configs[frame], frame, record)
  savedPositionRevision = savedPositionRevision + 1
  return true
end

local function registerAddon(desc)
  -- The host refuses other resource ids; skipping them here as well keeps a bar without defaults out of the pack.
  local resources = {}
  for _, id in ipairs(desc.resources or {}) do
    if colorDefaults[id] then resources[#resources + 1] = id end
  end
  additions[desc.key], F.resources[desc.key] = desc, resources
  resolvedPresets[desc.key] = nil
  registerSpec(desc.key)
end

local function descriptorKey(desc)
  local key = { desc.kind, desc.title, tostring(desc.follow_presets), table.concat(desc.resources, ",") }
  for _, row in ipairs(desc.options or {}) do
    key[#key + 1] = table.concat({ row.key, row.kind, row.label, tostring(row.value), tostring(row.low), tostring(row.high),
      table.concat(row.options or {}, ",") }, "|")
  end
  return table.concat(key, "\n")
end

local function recordFromFlat(frame, flat)
  if not flat or not flat.preset or not presets[flat.preset] then return nil end
  local record = { preset = flat.preset, edits = {} }
  for key, value in pairs(flat) do
    local v = allowed(lookups[frame][key], value)
    if v ~= nil and v ~= valueOf(frame, record, key) then record.edits[key] = v end
  end
  return (record.preset ~= F.presets[1] or next(record.edits)) and record or nil
end

local function flatten(frame, record)
  if not record then return nil end
  local settings = { preset = record.preset }
  for key in pairs(lookups[frame]) do settings[key] = valueOf(frame, record, key) end
  return settings
end

local addonRevision, addonSettings, frameList

local function refreshAddons()
  if type(ui.managed_frames) ~= "function" or type(ui.managed_frame_settings) ~= "function" then return end
  if revision then
    local descriptors, settings = revision()
    if addonRevision == descriptors and addonSettings == settings then return end
    addonRevision, addonSettings = descriptors, settings
  end
  local changed = false
  local live = {}
  for _, desc in ipairs(ui.managed_frames() or {}) do
    live[desc.key] = true
    local signature = descriptorKey(desc)
    local new = not additions[desc.key]
    if new or additions[desc.key].signature ~= signature then
      desc.signature = signature
      registerAddon(desc)
      changed, frameList = true, nil
    end
    local fresh = recordFromFlat(desc.key, ui.managed_frame_settings(desc.key))
    if not equivalent(records[desc.key], fresh) then records[desc.key], changed = fresh, true end
    if new and draft and not draftBase[desc.key] and not draft[desc.key] then
      draftBase[desc.key], draft[desc.key] = clone(fresh), clone(fresh)
    end
  end
  for id in pairs(additions) do
    if not live[id] then
      additions[id], specs[id], lookups[id], F.resources[id], resolvedPresets[id], records[id], configs[id] =
        nil, nil, nil, nil, nil, nil, nil
      changed, frameList = true, nil
    end
  end
  if changed then
    invalidateSaved()
    invalidateDraft()
  end
end

function F.Frames()
  reload()
  refreshAddons()
  if frameList then return frameList end
  local result, extra = { table.unpack(F.frames) }, {}
  for id in pairs(additions) do extra[#extra + 1] = id end
  table.sort(extra, function(a, b)
    local ax, bx = F.Label(a), F.Label(b)
    if ax == bx then return a < b end
    return ax < bx
  end)
  for _, id in ipairs(extra) do result[#result + 1] = id end
  frameList = result
  return result
end

local function commit(nextRecords, durable, saveExtensions)
  local rollbacks = {}
  local previous = T.Setting(storage)
  local wroteBuiltins = false
  local function rollback(message, flush)
    local restored = true
    if wroteBuiltins and ui.SetSetting(storage, previous or "") == false then restored = false end
    for i = #rollbacks, 1, -1 do
      local change = rollbacks[i]
      if not ui.managed_frame_set_settings(change.frame, change.value) then restored = false end
    end
    if not restored then message = message .. " Some previous settings could not be restored." end
    if flush and not ui.FlushSettings() then message = message .. " Could not confirm rollback on disk." end
    return false, message
  end
  for frame in pairs(additions) do
    if not equivalent(records[frame], nextRecords[frame]) then
      local old = ui.managed_frame_settings(frame)
      if not ui.managed_frame_set_settings(frame, flatten(frame, nextRecords[frame])) then
        return rollback("A managed add-on window could not save its settings.")
      end
      rollbacks[#rollbacks + 1] = { frame = frame, value = old }
    end
  end
  local raw = encode(nextRecords)
  if raw ~= previous then
    if ui.SetSetting(storage, raw) == false then return rollback("Could not save unit frame settings.") end
    wroteBuiltins = true
  end
  -- Only Apply draft needs a synchronous save. A frame moved in layout mode still saves after it settles.
  if durable and type(ui.FlushSettings) == "function" and not ui.FlushSettings() then
    return rollback("Could not write unit frame settings to disk.", true)
  end
  if saveExtensions then
    local ok, reason = saveExtensions()
    if not ok then return rollback(reason or "An add-on could not save its draft.", true) end
  end
  setting, records = raw, nextRecords
  invalidateSaved()
  return true
end

local function style(record)
  if not record then return F.presets[1] end
  return next(record.edits) and record.preset .. " · Custom" or record.preset
end

function F.Style(frame)
  reload()
  return style(records[frame])
end

function F.Preset(frame)
  reload()
  local record = records[frame]
  return record and record.preset or F.presets[1]
end

function F.Value(frame, key)
  reload()
  return valueOf(frame, records[frame], key)
end

local function canLink(source, target, values, field)
  local seen = { [source] = true }
  while target do
    if seen[target] then return false end
    seen[target] = true
    target = valueOf(target, values[target], field)
  end
  return true
end

local function edit(values, frame, key, value)
  local fields = lookups[frame]
  if not fields then return false end
  local field = fields[key]
  local v = allowed(field, value)
  if v == nil then return false end
  if field.dynamic and not canLink(frame, v, values, key) then return false end
  -- Unchanged: nothing to save. Show pulsing songs is unchanged only once it is a choice of the frame's own (see below).
  if v == valueOf(frame, values[frame], key)
      and (key ~= "showPulsingSongs" or (values[frame] and values[frame].edits[key] ~= nil)) then
    return true, false
  end
  local record = values[frame] or { preset = F.presets[1], edits = {} }
  local inherited = presetValues(frame, record.preset)[key]
  if inherited == nil then inherited = fieldDefault(field) end
  -- A choice made here sticks, even one that matches the stock setting it starts from.
  if v == inherited and key ~= "showPulsingSongs" then record.edits[key] = nil else record.edits[key] = v end
  values[frame] = (record.preset ~= F.presets[1] or next(record.edits)) and record or nil
  return true, true
end

local function stage(values, frame, name, scope)
  if not lookups[frame] or not presets[name] then return false end
  local targets = type(scope) == "table" and scope or scope and F.Frames() or { frame }
  for _, unit in ipairs(targets) do
    local desc = additions[unit]
    if lookups[unit] and (scope ~= true or not desc or desc.follow_presets or unit == frame) then
      local record, old = { preset = name, edits = {} }, values[unit]
      if old then
        for key in pairs(positionKeys) do record.edits[key] = old.edits[key] end
        if unit == "Target" then
          for key in pairs(targetAssist) do record.edits[key] = old.edits[key] end
        end
        if name ~= F.presets[1] then record.edits.dockMode = old.edits.dockMode end
      end
      values[unit] = (name ~= F.presets[1] or next(record.edits)) and record or nil
    end
  end
  return true
end

function F.Snapshot()
  reload()
  return setting
end

function F.Restore(snapshot)
  reload()
  local values = decode(snapshot)
  for frame in pairs(additions) do values[frame] = clone(records[frame]) end
  return commit(values)
end

function F.Edit(frame, key, value)
  reload()
  if builtins[frame] and positionOnly[key] then
    local data = { [frame] = clone(records[frame]) }
    local ok, changed = edit(data, frame, key, value)
    if ok and changed then return savePosition(frame, data[frame]) end
    return ok
  end
  local values = cloneRecords(records)
  if not edit(values, frame, key, value) then return false end
  return commit(values)
end

function F.Apply(frame, name, all)
  F.Frames()
  local values = cloneRecords(records)
  if not stage(values, frame, name, all) then return false end
  return commit(values)
end

-- The draft lives in memory only, and belongs to the character it was started for: another character's saved frames
-- never take it (the character's name, read once a frame).
local draftOwner, ownerAt, ownerName, draftGeneration
local draftSerial = 0
local function generation()
  if revision then
    local _, _, generation = revision()
    return generation
  end
end
local function character()
  local frame = ui.MemoFrame()
  if ownerAt ~= frame then
    ownerAt = frame
    local session, character = API and API.session, API and API.character
    ownerName = session and session.InGame() and character and character.Name() or nil
  end
  return ownerName
end

function F.BeginDraft()
  F.Frames()
  draftBase, draft = cloneRecords(records), cloneRecords(records)
  draftOwner = character()
  draftGeneration, draftSerial = generation(), draftSerial + 1
  invalidateDraft()
end

local function draftRecords()
  if not draft or draftOwner ~= character() or draftGeneration ~= generation() then F.BeginDraft() end
  return draft
end

function F.DraftSerial()
  draftRecords()
  return draftSerial
end

function F.AddonSettings(frame, saved)
  local data = saved and records or draftRecords()
  if additions[frame] then return flatten(frame, data[frame]) or {} end
end

function F.DraftStyle(frame) return style(draftRecords()[frame]) end
function F.DraftPreset(frame)
  local record = draftRecords()[frame]
  return record and record.preset or F.presets[1]
end
function F.DraftValue(frame, key) return valueOf(frame, draftRecords()[frame], key) end

local function markDraftGeometry(frame)
  draftGeometryRevision = draftGeometryRevision + 1
  draftFrameRevisions[frame] = draftGeometryRevision
end

local function refreshDraftWidths(data)
  for id, c in pairs(draftConfigs) do
    local width = effectiveWidth(id, data)
    if c.width ~= width then
      c.width = width
      markDraftGeometry(id)
    end
  end
end

local function refreshDraftPaint(frame, key, field, data)
  if linkedColors[key] then
    for id, c in pairs(draftConfigs) do
      if id == frame or sourceOf(id, data, "linkColors") == frame then
        F.Color(effectiveColor(id, key, data), c[key])
      end
    end
    return
  end
  local c = draftConfigs[frame]
  if not c then return end
  local id, name = key:match("^([%w_%-]+)%.([%w_%-]+)$")
  local settings = id == "extra" and c.extra or id and c.bars[id] or c
  name = name or key
  local value = valueOf(frame, data[frame], key)
  if field.kind == "color" then F.Color(value, settings[name]) else settings[name] = value end
end

function F.EditDraft(frame, key, value)
  local data = draftRecords()
  local wasStock = stock(frame, data[frame])
  local ok, changed = edit(data, frame, key, value)
  if changed then
    if positionOnly[key] then
      refreshPosition(draftConfigs[frame], frame, data[frame])
      draftPositionRevision = draftPositionRevision + 1
    else
      local field = lookups[frame][key]
      if key == "width" then
        refreshDraftWidths(data)
      elseif fadeKeys[key] or field.kind == "color" or key == "opacity" or key == "trackOpacity" or key:match("%.opacity$") then
        refreshDraftPaint(frame, key, field, data)
      else
        invalidateDraft()
        return ok
      end
      if wasStock ~= stock(frame, data[frame]) then markDraftGeometry(frame) end
    end
  end
  return ok
end

function F.StagePreset(frame, name, scope)
  local ok = stage(draftRecords(), frame, name, scope)
  if ok then invalidateDraft() end
  return ok
end

function F.PreviewRevision() return previewRevision end
function F.PreviewPositionRevision(useDraft) return useDraft and draftPositionRevision or savedPositionRevision end
function F.DraftGeometryRevision() return draftGeometryRevision end
function F.DraftFrameRevision(frame) return draftFrameRevisions[frame] end

local function linkTargets(frame, field, sentinel)
  local frames = F.Frames()
  local cached = linkChoices[frame]
  if not cached then cached = {}; linkChoices[frame] = cached end
  if cached[field] then return cached[field] end
  local choices, data = { sentinel }, draftRecords()
  for _, id in ipairs(frames) do
    if id ~= frame and canLink(frame, id, data, field) then choices[#choices + 1] = id end
  end
  cached[field] = choices
  return choices
end
function F.AttachmentTargets(frame) return linkTargets(frame, "attach", "Screen") end
function F.ColorTargets(frame) return linkTargets(frame, "linkColors", "Independent") end

local copySections = {
  ["Health appearance"] = { "health.paint", "health.color", "health.opacity", "health.texture", "track", "trackOpacity" },
  ["Frame colors"] = { "background", "border", "opacity", "nameTint", "textColor", "track", "selectionColor", "lowColor" },
  ["Text slots"] = { "showName", "nameInside", "showStatus", "nameColor", "nameTint", "textSize", "textColor",
    "nameSlot", "nameAnchor", "statusSlot", "statusAnchor", "groupDigits", "abbreviate",
    "health.readout", "health.readoutPlace", "health.readoutAlign" },
}

function F.StageCopy(source, dest, section)
  local data, fields = draftRecords(), copySections[section]
  if not fields or not (lookups[source] and lookups[dest]) or source == dest then return false end
  if section == "Frame colors" then edit(data, dest, "linkColors", "Independent") end
  for _, name in ipairs(fields) do
    local from = linkedColors[name] and sourceOf(source, data, "linkColors") or source
    local v = valueOf(from, data[from], name)
    if name == "health.paint" and not allowed(lookups[dest][name], v) then
      if dest == "Pet" then v = "Health gradient"
      elseif v == "Con" then v = "Class" end
    end
    if name == "health.readout" and exact[v] and not allowed(lookups[dest][name], v) then v = "Percent" end
    if v ~= nil then edit(data, dest, name, v) end
  end
  invalidateDraft()
  return true
end

function F.DraftChanges()
  local data, count = draftRecords(), 0
  for _, frame in ipairs(F.Frames()) do
    if not equivalent(data[frame], draftBase[frame]) then count = count + 1 end
  end
  return count
end

function F.ApplyDraft(saveExtensions)
  local data, frames = draftRecords(), F.Frames()
  local nextRecords = cloneRecords(records)
  for _, frame in ipairs(frames) do
    if not equivalent(data[frame], draftBase[frame]) then
      if not equivalent(records[frame], draftBase[frame]) then
        return false, "Saved settings changed while this draft was open."
      end
      nextRecords[frame] = clone(data[frame])
    end
  end
  local ok, err = commit(nextRecords, true, saveExtensions)
  if ok then F.BeginDraft() end
  return ok, err
end

function F.DiscardDraft() F.BeginDraft() end

function F.Color(hex, into)
  local color = into or {}
  color[1], color[2], color[3], color[4] = tonumber(hex:sub(2, 3), 16) / 255, tonumber(hex:sub(4, 5), 16) / 255,
    tonumber(hex:sub(6, 7), 16) / 255, (tonumber(hex:sub(8, 9), 16) or 255) / 255
  return color
end

local function config(frame, record, state)
  local c = { bars = {}, extra = {} }
  local colorSource = sourceOf(frame, state, "linkColors")
  for _, id in ipairs(F.resources[frame]) do c.bars[id] = {} end
  for key, field in pairs(lookups[frame]) do
    local value = colorSource ~= frame and linkedColors[key] and valueOf(colorSource, state[colorSource], key)
      or valueOf(frame, record, key)
    if field.kind == "color" and key ~= "nameColor" then value = F.Color(value) end
    local id, name = key:match("^([%w_%-]+)%.([%w_%-]+)$")
    if id == "extra" then c.extra[name] = value
    elseif id then c.bars[id][name] = value
    else c[key] = value end
  end
  c.columns = c.columns or 1
  c.selectionBorder = c.selection
  if c.match and c.attach ~= "Screen" and state then c.width = effectiveWidth(frame, state) end
  c.positionActive = positionActive(c)
  return c
end

function F.Position(frame)
  reload()
  local pose = positions[frame]
  if pose ~= nil then return pose or nil end
  local row = records[frame]
  if not additions[frame] and (not row or not next(row.edits)) then positions[frame] = false; return nil end
  local x, y = valueOf(frame, row, "x"), valueOf(frame, row, "y")
  local anchor, attach = valueOf(frame, row, "anchor"), valueOf(frame, row, "attach")
  if not additions[frame] and x == 0 and y == 0 and anchor == anchors[1] and attach == "Screen" then
    positions[frame] = false
    return nil
  end
  pose = { x = x, y = y, anchor = anchor, attach = attach, snap = valueOf(frame, row, "snap") }
  positions[frame] = pose
  return pose
end

function F.Move(frame, x, y)
  reload()
  local fields = lookups[frame]
  if not fields then return false end
  local builtin = builtins[frame] ~= nil
  local data = builtin and { [frame] = clone(records[frame]) } or cloneRecords(records)
  local okX, changedX = edit(data, frame, "x", math.max(fields.x.low, math.min(fields.x.high, math.floor(x + 0.5))))
  local okY, changedY = edit(data, frame, "y", math.max(fields.y.low, math.min(fields.y.high, math.floor(y + 0.5))))
  if not (okX and okY) then return false end
  if not (changedX or changedY) then return true end
  if builtin then return savePosition(frame, data[frame]) end
  return commit(data)
end

function F.ResetPosition(frame)
  reload()
  local data = cloneRecords(records)
  for key in pairs(positionKeys) do edit(data, frame, key, lookups[frame][key].value) end
  return commit(data)
end

function F.IsStock(frame, useDraft)
  reload()
  return stock(frame, (useDraft and draftRecords() or records)[frame])
end

function F.Get(frame, includeStock)
  reload()
  if not lookups[frame] then return nil end
  local record = records[frame]
  local styled = not stock(frame, record)
  if not styled and not includeStock then return nil end
  if not configs[frame] then configs[frame] = config(frame, record, records) end
  if includeStock then return configs[frame], styled end
  return configs[frame]
end

-- Keep the built-in look when only its fade was edited. Each HUD holds its own last set of visible values.
function F.HudConfig(opts)
  local frame = opts.managed
  local cfg = F.Get(frame)
  local record = records[frame]
  local edits = record and record.edits
  -- Inheriting a fade doesn't require building a stock frame's full styling and bar geometry.
  local custom = edits and edits.fadeMode == "Custom"
  local fade = Fade.resolve(custom and (cfg or configs[frame] or F.Get(frame, true)) or edits)
  opts.idleFade, opts.fadeOff, opts.fadeChanged = fade, edits and edits.fadeMode == "Off", false
  if fade and fade.fadeChange then
    opts.fadeValues = opts.fadeValues or {}
    opts.fadeIndex = 0
  else
    opts.fadeValues = nil
  end
  return cfg
end

-- Compare scalars in display order. Pass the length before a variable list so losing its last row is a change.
-- Only the identity of an effect matters here, never its timer, counters or blinking opacity.
function F.Watch(opts, ...)
  local values, at = opts.fadeValues, opts.fadeIndex
  for i = 1, select("#", ...) do
    local value = select(i, ...)
    at = at + 1
    if values[at] ~= value then
      opts.fadeChanged = true
      values[at] = value
    end
  end
  opts.fadeIndex = at
end

function F.WatchEffects(opts, effects, count)
  F.Watch(opts, count)
  for i = 1, count do
    local effect = effects[i]
    F.Watch(opts, effect.source, effect.id, effect.spell)
  end
end

function F.Preview(frame)
  return (F.Get(frame, true))
end

function F.DraftPreview(frame)
  local data = draftRecords()
  if not lookups[frame] then return nil end
  if not draftConfigs[frame] then draftConfigs[frame] = config(frame, data[frame], data) end
  return draftConfigs[frame]
end

function F.AnchorPosition(c, w, h, s, reference)
  local anchor = c.anchor
  local towardLeft = anchor:find("left", 1, true)
  local towardRight = anchor:find("right", 1, true)
  local towardTop = anchor:find("Top", 1, true)
  local towardBottom = anchor:find("Bottom", 1, true)
  local x, y = reference.x, reference.y
  if reference.screen then
    if anchor ~= anchors[1] then
      x = x + (towardLeft and 0 or towardRight and reference.w - w or (reference.w - w) / 2)
      y = y + (towardTop and 0 or towardBottom and reference.h - h or (reference.h - h) / 2)
    end
  else
    if anchor == anchors[1] then towardLeft, towardBottom = true, true end
    x = x + (towardLeft and 0 or towardRight and reference.w - w or (reference.w - w) / 2)
    y = y + (towardTop and -h or towardBottom and reference.h or (reference.h - h) / 2)
    if anchor == "Center left" then x = reference.x - w end
    if anchor == "Center right" then x = reference.x + reference.w end
  end
  return x + c.x * s, y + c.y * s
end

function F.Open(frame, element, tab)
  if not F.editor.open then F.BeginDraft() end
  if lookups[frame] then
    F.editor.frame = frame
    if element then F.editor.element = element end
    if tab then
      F.editor.tab, F.editor.mode, F.editor.search = tab, "Design", ""
    end
  end
  F.editor.open = true
end

function F.Allowed(c)
  if not c then return true end
  if c.hidden then return false end
  if c.combat == "Always" then return true end
  local art = API.windows.ChildArt("PlayerWindow", "PW_CombatStateAnim", "decal")
  local fighting = art == "A_PWCSInCombat"
  return (c.combat == "Only in combat") == fighting
end

function F.Exact(c, id)
  local b = c and c.bars[id]
  return b and b.show ~= "Never" and exact[b.readout] == true
end

local function format(c, n)
  if c.abbreviate and math.abs(n) >= 1000 then return string.format("%.1fk", n / 1000) end
  if not c.groupDigits then return tostring(n) end
  local whole = math.floor(n)
  local magnitude = math.abs(whole)
  if magnitude < 1000 and whole ~= math.mininteger then return tostring(whole) end
  -- Format ordinary resource counts in one pass. Keep the general formatter for larger Lua numbers.
  if magnitude >= 1000 and magnitude < 1000000000000 then
    local sign = whole < 0 and "-" or ""
    local part = magnitude % 1000
    local head = magnitude // 1000
    if head < 1000 then return string.format("%s%d,%03d", sign, head, part) end
    local middle = head % 1000
    head = head // 1000
    if head < 1000 then return string.format("%s%d,%03d,%03d", sign, head, middle, part) end
    return string.format("%s%d,%03d,%03d,%03d", sign, head // 1000, head % 1000, middle, part)
  end
  return T.Thousands(n)
end

local percentages = {}
local function percentText(fraction)
  if fraction == nil then return nil end
  local rounded = math.floor(math.max(0, math.min(1, fraction)) * 100 + 0.5)
  local text = percentages[rounded]
  if not text then text = rounded .. "%"; percentages[rounded] = text end
  return text
end

local captionCache = setmetatable({}, { __mode = "k" })
function F.Readout(c, entry)
  local b = c.bars[entry.id]
  local current, maximum, frac = entry.current, entry.maximum, entry.fraction
  local mode, fallback = b.readout, b.fallback
  if mode == "Hidden" or (b.hideFull and frac and frac >= 1) then return nil end
  if mode == "Threat summary" or mode == "Spell and time" then return entry.value end
  if mode == "Percent" then return percentText(frac) end
  if type(current) ~= "number" or type(maximum) ~= "number" or maximum <= 0 then
    if fallback == "Dash" then return "—" end
    if fallback == "Percent" then return percentText(frac) end
    return nil
  end
  if mode == "Missing" then current, maximum = math.max(0, maximum - current), nil end
  if mode == "Current" then maximum = nil end
  local pct = mode == "Exact + percent" and percentText(frac) or nil
  local cache = captionCache[entry]
  if not cache then cache = {}; captionCache[entry] = cache end
  local numericStyle = cache.digits ~= c.groupDigits or cache.abbreviate ~= c.abbreviate
  local newCurrent = numericStyle or cache.current ~= current
  local newMaximum = numericStyle or cache.maximum ~= maximum
  if newCurrent then cache.currentText = format(c, current) end
  if newMaximum then cache.maximumText = maximum and format(c, maximum) or nil end
  if newCurrent or newMaximum or cache.mode ~= mode or cache.percent ~= pct then
    cache.mode, cache.digits, cache.abbreviate = mode, c.groupDigits, c.abbreviate
    cache.percent, cache.current, cache.maximum = pct, current, maximum
    if mode == "Missing" then cache.text = "−" .. cache.currentText
    elseif pct then cache.text = cache.currentText .. " / " .. cache.maximumText .. " (" .. pct .. ")"
    elseif cache.maximumText then cache.text = cache.currentText .. " / " .. cache.maximumText
    else cache.text = cache.currentText end
  end
  return cache.text
end

function F.HeaderText(c, entry)
  local b = c.bars[entry.id]
  if b and b.show ~= "Never" and b.readoutPlace == "Name row"
      and (b.show ~= "Below full" or not entry.fraction or entry.fraction < 1) then return F.Readout(c, entry) end
end

function F.NameColor(c, unit)
  unit = unit or {}
  if c.nameColor == "Custom" then return c.nameTint end
  if c.nameColor == "Class" then return unit.classColor end
  if c.nameColor == "Con" then return unit.conColor end
end

function F.NameText(c, name, health)
  if c.showName and c.nameSlot ~= "Hidden" and
      ((c.nameSlot ~= "Health bar" and not c.nameInside) or not health or c.bars.health.show == "Never") then return name end
end

-- Keep only the last fit for each text element on a retained card. Width, font and scale can all change.
local fitCache = setmetatable({}, { __mode = "k" })
function F.Fit(owner, slot, text, width, font, scale)
  if text == "" then return text end
  local fits = fitCache[owner]
  if not fits then fits = {}; fitCache[owner] = fits end
  local last = fits[slot]
  if not last then last = {}; fits[slot] = last end
  local fontRevision = ui.GetIO().fontRevision
  if last.text ~= text or last.width ~= width or last.font ~= font or last.scale ~= scale
      or last.fontRevision ~= fontRevision then
    last.text, last.width, last.font, last.scale = text, width, font, scale
    last.fontRevision = fontRevision
    last.fitted = T.Fit(text, width, font)
  end
  return last.fitted
end

function F.HeaderStatus(c, status, health)
  if c.showStatus and c.statusSlot ~= "Hidden" and
      (c.statusSlot ~= "Health bar" or not health or c.bars.health.show == "Never") then return status end
end

function F.TextAnchor(anchor, x, width)
  if anchor == "Center" then return x + width / 2, "center" end
  if anchor == "Right" then return x + width, "right" end
  return x, "left"
end

function F.LowAlert(c, fraction)
  if c.lowOutline and fraction and fraction * 100 < c.lowThreshold then return c.lowColor end
end

local function insets(where)
  return where == "Inside health top" or where == "Inside health bottom"
end

local function besideHealth(where)
  return where == "Left of health" or where == "Right of health"
end

local function columnLane(where)
  return where ~= "Left rail" and where ~= "Right rail" and where ~= "Split row"
    and not insets(where) and not besideHealth(where)
end

local function rect(layout, row, x, y, width, inset, column)
  local b = row.settings
  local w = math.max(1, math.floor(width * b.width / 100 + 0.5))
  local dx = b.align == "Center" and (width - w) / 2 or b.align == "Right" and width - w or 0
  local dx0 = math.max(0, math.min(layout.barWidth - w, x + dx + b.x))
  local place = b.readoutPlace
  local useColumn = column and place == "Value column" and layout.valueX
  local sideLabel = place == "Left of bar" or place == "Right of bar" or place == "Value column" and not useColumn
  local localSpace = row.caption and sideLabel and math.min(math.floor(w * 0.45), 76) or 0
  local leftSpace = place == "Left of bar" and localSpace or 0
  local above = not inset and row.caption and place == "Above bar" and 14 or 0
  local below = not inset and row.caption and place == "Below bar" and 14 or 0
  if not inset and (useColumn or row.caption and (place == "Inside bar" or place == "Left of bar"
      or place == "Fill edge" or place == "Value column")) then row.height = math.max(row.height, 13) end
  local dy = math.max(0, y + b.y)
  local r = row.box
  r.x, r.y, r.w, r.h = dx0 + leftSpace, dy + above, math.max(1, w - localSpace), row.height
  r.top, r.width, r.finish = dy, w, dy + above + row.height + below
  r.valueX, r.valueWidth = nil, nil
  if useColumn then
    r.valueX, r.valueWidth = layout.valueX, layout.valueWidth
  elseif localSpace > 0 then
    r.valueX, r.valueWidth = place == "Left of bar" and dx0 or dx0 + r.w, localSpace
  end
  layout.rects[row.entry.id] = r
  row.rect = r
  if not inset then layout.height = math.max(layout.height, r.finish) end
  return r.finish
end

local function lane(layout, key)
  local rows = layout.lanes[key]
  if not rows then rows = {}; layout.lanes[key] = rows end
  return rows
end

local function railWidth(layout, c, side)
  if #lane(layout, side) > 0 then return math.floor(layout.barWidth * c.railWidth / 100) end
  if c.reserveRails then
    for _, b in pairs(c.bars) do
      if b.place == side and b.show ~= "Never" then return math.floor(layout.barWidth * c.railWidth / 100) end
    end
  end
  return 0
end

local function sideRows(layout, rows, x, y, cell, gap, finish)
  for _, row in ipairs(rows) do
    local bottom = rect(layout, row, x, y, cell)
    finish, y = math.max(finish, bottom), bottom + gap
  end
  return finish
end

local function placeRow(layout, c, row, x, y, w, column)
  if row.entry.id ~= "health" then return rect(layout, row, x, y, w, false, column) end
  local before, after = lane(layout, "Left of health"), lane(layout, "Right of health")
  if (#before == 0 and #after == 0) or w < 16 then
    local finish = rect(layout, row, x, y, w, false, column)
    for _, sibling in ipairs(before) do finish = rect(layout, sibling, x, finish + c.barGap, w) end
    for _, sibling in ipairs(after) do finish = rect(layout, sibling, x, finish + c.barGap, w) end
    return finish
  end
  local cell = math.max(1, math.floor(w * c.healthSideWidth / 100))
  local gap = math.min(c.barGap, math.floor(w / 12))
  local beforeW, afterW = #before > 0 and cell + gap or 0, #after > 0 and cell + gap or 0
  local finish = rect(layout, row, x + beforeW, y, math.max(1, w - beforeW - afterW), false, column)
  finish = sideRows(layout, before, x, row.rect.y, cell, c.barGap, finish)
  return sideRows(layout, after, x + w - cell, row.rect.y, cell, c.barGap, finish)
end

local function stack(layout, c, rows, x, y, w, column)
  for _, row in ipairs(rows) do y = placeRow(layout, c, row, x, y, w, column) + c.barGap end
  return y
end

local mainLanes = { "Above main", "Main stack", "Split row", "Below main" }
local rails = { "Left rail", "Right rail" }
local insetLanes = { "Inside health top", "Inside health bottom" }

function F.BarCaption(c, entry)
  local bar = c.bars[entry.id]
  if bar and bar.show ~= "Never" and entry.fraction ~= nil
      and (bar.show ~= "Below full" or entry.fraction < 1) then
    return bar, F.Readout(c, entry)
  end
end

-- A live window can keep one layout per card; the editor may also build independent layouts.
function F.Layout(c, entries, width, layout)
  local totalWidth = math.max(1, width or c.width - c.padding * 2)
  layout = layout or { rects = {}, rows = {}, lanes = {}, slots = {} }
  layout.width, layout.barWidth, layout.height = totalWidth, totalWidth, 0
  layout.valueWidth, layout.valueX = nil, nil
  local rows = layout.rows
  for i = #rows, 1, -1 do rows[i] = nil end
  for id in pairs(layout.rects) do layout.rects[id] = nil end
  for _, list in pairs(layout.lanes) do
    for i = #list, 1, -1 do list[i] = nil end
  end

  local health
  local reverse = c.order == "Reverse"
  local first, last, step = 1, #entries, 1
  if reverse then first, last, step = last, first, -1 end
  for i = first, last, step do
    local entry = entries[i]
    local b, caption = F.BarCaption(c, entry)
    if b then
      local row = layout.slots[entry.id]
      if not row then row = { box = {} }; layout.slots[entry.id] = row end
      row.entry, row.settings, row.height, row.caption = entry, b, b.height, caption
      row.rect, row.clip = nil, nil
      if entry.id == "health" then health = row end
      if row ~= health or reverse or c.order == "Health first" then rows[#rows + 1] = row end
    end
  end
  if health and not reverse and c.order ~= "Health first" then rows[#rows + 1] = health end

  for _, row in ipairs(rows) do
    local place = row.settings.place
    if not health and (insets(place) or besideHealth(place)) then place = "Below main" end
    if columnLane(place) and row.settings.readoutPlace == "Value column" and row.settings.readout ~= "Hidden" then
      local valueWidth = math.floor(layout.width * c.valueColumnWidth / 100)
      local gutter = math.max(4, c.barGap)
      if valueWidth > 0 and layout.width - valueWidth - gutter >= 12 then
        layout.valueWidth, layout.valueX = valueWidth, layout.width - valueWidth
        layout.barWidth = layout.valueX - gutter
      end
    end
    local list = lane(layout, place)
    list[#list + 1] = row
  end

  local left, right = railWidth(layout, c, "Left rail"), railWidth(layout, c, "Right rail")
  local core = math.max(1, layout.barWidth - left - right)
  local bodyY = stack(layout, c, lane(layout, "Top edge"), 0, 0, layout.barWidth, true)
  local y = bodyY
  for _, key in ipairs(mainLanes) do
    local list = lane(layout, key)
    if key == "Split row" and #list > 0 then
      local split = math.max(1, (core - (#list - 1) * c.barGap) / #list)
      local end_y = y
      for i, row in ipairs(list) do
        end_y = math.max(end_y, placeRow(layout, c, row, left + (i - 1) * (split + c.barGap), y, split))
      end
      y = end_y + c.barGap
    else
      y = stack(layout, c, list, left, y, core, true)
    end
  end
  for _, side in ipairs(rails) do
    local start, w = side == "Left rail" and 0 or layout.barWidth - right + c.barGap,
      math.max(1, (side == "Left rail" and left or right) - c.barGap)
    y = math.max(y, stack(layout, c, lane(layout, side), start, bodyY, w))
  end
  stack(layout, c, lane(layout, "Bottom edge"), 0, y, layout.barWidth, true)
  if health and health.rect then
    local box = health.rect
    for _, side in ipairs(insetLanes) do
      local depth = 1
      for _, row in ipairs(lane(layout, side)) do
        row.height = math.min(row.height, math.max(1, box.h - depth - 1))
        local yy = side == "Inside health top" and box.y + depth or box.y + box.h - row.height - depth
        rect(layout, row, box.x + 1, yy, math.max(1, box.w - 2), true)
        row.clip = box
        depth = depth + row.height + 1
      end
    end
  end
  return layout
end

-- Whether F.Layout would place these entries' bars as it placed the retained layout's: bar geometry depends on the
-- config, the width, which resources show and in what order, and whether each has a caption (F.Layout's rect);
-- values and caption text do not. The rows take the new entries and captions as they are compared (a mismatch is
-- laid out again, which sets them all).
local function liveRowsMatch(c, entries, layout)
  local ids, captioned = layout.liveIds, layout.liveCaptioned
  if #ids ~= #entries then return false end
  for i, entry in ipairs(entries) do
    local b, caption = F.BarCaption(c, entry)
    if ids[i] ~= (b and entry.id or false) or captioned[i] ~= (caption ~= nil) then return false end
    if b then
      local row = layout.slots[entry.id]
      row.entry, row.caption = entry, caption
    end
  end
  return true
end

-- F.Layout for a live window that draws the same frame each frame: with the same config (F.Get gives a new one when
-- its settings change), width and bar shape it keeps the retained layout's geometry and only refreshes its values.
-- The retained layout must be this function's own: a caller that changes a layout after F.Layout cannot use it.
function F.LiveLayout(c, entries, width, layout)
  local totalWidth = math.max(1, width or c.width - c.padding * 2)
  if layout and layout.liveConfig == c and layout.width == totalWidth and liveRowsMatch(c, entries, layout) then
    return layout
  end
  layout = F.Layout(c, entries, width, layout)
  local ids, captioned = layout.liveIds or {}, layout.liveCaptioned or {}
  for i, entry in ipairs(entries) do
    local b, caption = F.BarCaption(c, entry)
    ids[i], captioned[i] = b and entry.id or false, caption ~= nil
  end
  for i = #ids, #entries + 1, -1 do ids[i], captioned[i] = nil, nil end
  layout.liveConfig, layout.liveIds, layout.liveCaptioned = c, ids, captioned
  return layout
end

function F.Panel(c, x, y, w, h, s, opts)
  local opacity = c.opacity / 100
  local bg, border = c.background, (opts and opts.highlight) or c.border
  ui.DrawRectFilled(x, y, x + w, y + h, bg[1], bg[2], bg[3], opacity, c.radius * s)
  if c.borderWidth > 0 or (opts and opts.highlight) then
    ui.DrawRect(x, y, x + w, y + h, border[1], border[2], border[3], opacity, c.radius * s, math.max(1, c.borderWidth * s))
  end
end

local function paint(c, row, unit)
  local b, entry = row.settings, row.entry
  local pct = math.max(0, math.min(1, entry.fraction))
  if b.paint == "Health gradient" then
    local color = row.gradient
    if not color then color = { 0, 0, 0.19, 1 }; row.gradient = color end
    color[1], color[2] = 1 - pct * 0.85, 0.25 + pct * 0.57
    return color
  end
  if b.paint == "Threat level" then
    if pct >= 1 then return c.aggroAlert or T.color.danger end
    if pct * 100 >= (c.aggroThreshold or 75) then return c.aggroWarning or T.color.endurance end
  end
  if (entry.id == "health" or entry.id == "totHealth" or entry.id == "petTarget")
      and c.lowHealth and pct * 100 < c.lowThreshold then return c.lowColor end
  if b.paint == "Class" and (entry.classColor or unit.classColor) then return entry.classColor or unit.classColor end
  if b.paint == "Con" and unit.conColor then return unit.conColor end
  return b.color
end

local function fillRect(b, x, y, w, h, fraction)
  if b.fill == "Right to left" then return x + w * (1 - fraction), y, x + w, y + h end
  if b.fill == "Bottom to top" then return x, y + h * (1 - fraction), x + w, y + h end
  if b.fill == "Top to bottom" then return x, y, x + w, y + h * fraction end
  return x, y, x + w * fraction, y + h
end

local function gradientBand(x0, x1, y0, height, yTop, yBottom, inset, r, g, b, dr, dg, db, alpha)
  if yTop >= yBottom then return end
  local t, u = (yTop - y0) / height, (yBottom - y0) / height
  ui.DrawRectGradient(x0 + inset, yTop, x1 - inset, yBottom,
    r - dr * t, g - dg * t, b - db * t, alpha, r - dr * u, g - dg * u, b - db * u, alpha)
end

local function softGradient(x0, y0, x1, y1, color, alpha, radius)
  local height = y1 - y0
  local r, g, b = color[1], color[2], color[3]
  local dr, dg, db = 0.16 + r * 0.12, 0.16 + g * 0.12, 0.16 + b * 0.12
  r, g, b = r * 0.84 + 0.16, g * 0.84 + 0.16, b * 0.84 + 0.16
  if radius < 1 then
    gradientBand(x0, x1, y0, height, y0, y1, 0, r, g, b, dr, dg, db, alpha)
    return
  end
  -- The Lua gradient primitive draws straight edges. Keep rounded shoulders with a bounded number of bands.
  local bands = math.min(3, math.ceil(radius / 2))
  local step = radius / bands
  for i = 1, bands do
    local a, z = (i - 1) * step, i * step
    local dy = radius - (a + z) / 2
    local inset = radius - math.sqrt(radius * radius - dy * dy)
    gradientBand(x0, x1, y0, height, y0 + a, y0 + z, inset, r, g, b, dr, dg, db, alpha)
    gradientBand(x0, x1, y0, height, y1 - z, y1 - a, inset, r, g, b, dr, dg, db, alpha)
  end
  gradientBand(x0, x1, y0, height, y0 + radius, y1 - radius, 0, r, g, b, dr, dg, db, alpha)
end

local function diagonalStripes(rx, ry, rw, rh, x0, y0, x1, y1, scale, alpha, radius)
  local inset = radius * 0.3
  local left, top, right, bottom = x0 + inset, y0 + inset, x1 - inset, y1 - inset
  local span = bottom - top
  local thickness = math.max(1, 1.35 * scale)
  if span <= thickness or right - left <= thickness then return end
  local step = math.max(8 * scale, (rw + rh) / 24)
  local phase = rx - (top - ry)
  local first = phase + math.ceil((left - phase) / step) * step
  ui.PushClipRect(left, top, right, bottom, true)
  for x = first, right + span, step do
    ui.DrawLine(x, top, x - span, bottom, 1, 1, 1, alpha * 0.28, thickness)
  end
  ui.PopClipRect()
end

local function drawPips(rx, ry, rw, rh, x0, y0, x1, y1, scale, vertical, color, alpha, radius)
  local start, length = vertical and ry or rx, vertical and rh or rw
  local low, high = vertical and y0 or x0, vertical and y1 or x1
  local count = math.max(1, math.min(20, math.floor(length / (11 * scale) + 0.5)))
  local slot = length / count
  local gap = math.min(scale, slot * 0.17)
  local inset = math.min(scale, (vertical and rw or rh) * 0.16)
  for i = 0, count - 1 do
    local a = math.max(low, start + slot * i + gap)
    local z = math.min(high, start + slot * (i + 1) - gap)
    if z > a then
      if vertical then
        ui.DrawRectFilled(x0 + inset, a, x1 - inset, z, color[1], color[2], color[3], alpha, radius)
      else
        ui.DrawRectFilled(a, y0 + inset, z, y1 - inset, color[1], color[2], color[3], alpha, radius)
      end
    end
  end
end

local function drawBar(c, row, x, y, s, prefix, unit)
  local r, b, entry = row.rect, row.settings, row.entry
  local rx, ry, rw, rh = x + r.x * s, y + r.y * s, r.w * s, r.h * s
  local alpha = (unit.alpha or 1) * c.opacity / 100
  local color = paint(c, row, unit)
  local fraction = math.max(0, math.min(1, entry.fraction))
  local radius = math.min(c.barRadius * s, rh / 2)
  local track = c.track
  if row.clip then
    local box = row.clip
    ui.PushClipRect(x + box.x * s, y + box.y * s, x + (box.x + box.w) * s, y + (box.y + box.h) * s, true)
  end
  local texture = entry.visionTexture or b.texture
  if texture == "Hailstone" and b.fill == "Left to right" then
    local opts = row.barOpts
    if not opts then opts = {}; row.barOpts = opts end
    opts.radius, opts.alpha, opts.fillAlpha = c.barRadius, alpha, b.opacity / 100
    opts.track, opts.trackAlpha, opts.noTrail = track, c.trackOpacity / 100, not b.smooth
    if row.barPrefix ~= prefix then row.barPrefix, row.barId = prefix, prefix .. "." .. entry.id end
    T.Bar(row.barId, rx, ry, rx + rw, ry + rh, s, fraction, color, opts)
  else
    ui.DrawRectFilled(rx, ry, rx + rw, ry + rh, track[1], track[2], track[3], alpha * c.trackOpacity / 100, radius)
    if fraction > 0 then
      local x0, y0, x1, y1 = fillRect(b, rx, ry, rw, rh, fraction)
      local opacity = alpha * b.opacity / 100
      local vertical = b.fill == "Bottom to top" or b.fill == "Top to bottom"
      local fillRadius = math.min(radius, (x1 - x0) / 2, (y1 - y0) / 2)
      if texture == "Soft gradient" then
        softGradient(x0, y0, x1, y1, color, opacity, fillRadius)
      elseif texture == "Pips" then
        drawPips(rx, ry, rw, rh, x0, y0, x1, y1, s, vertical, color, opacity, fillRadius)
      else
        ui.DrawRectFilled(x0, y0, x1, y1, color[1], color[2], color[3], opacity, radius)
      end
      if texture == "Segmented" then
        for i = 1, 4 do
          if vertical then
            local yy = ry + rh * i / 5
            if yy > y0 and yy < y1 then ui.DrawLine(x0, yy, x1, yy, 0, 0, 0, alpha * 0.45, 1) end
          else
            local xx = rx + rw * i / 5
            if xx > x0 and xx < x1 then ui.DrawLine(xx, y0, xx, y1, 0, 0, 0, alpha * 0.45, 1) end
          end
        end
      elseif texture == "Diagonal stripes" then
        diagonalStripes(rx, ry, rw, rh, x0, y0, x1, y1, s, opacity, fillRadius)
      end
    end
  end
  local font = c.textSize == "Large" and T.font.normal or c.textSize == "Small" and T.font.tiny or T.font.small
  local place = b.readoutPlace
  local caption = place ~= "Name row" and row.caption or nil
  local name = entry.id == "health" and c.showName and c.nameSlot ~= "Hidden"
    and (c.nameInside or c.nameSlot == "Health bar") and unit.name or nil
  local status = entry.id == "health" and c.showStatus and c.statusSlot == "Health bar" and unit.status or nil
  local _, th = T.TextSize("Ag", font)
  local pad = 3 * s
  local sharesBar = caption and not r.valueX
  local nameW = name and math.min(T.TextSize(name, font) + 2 * pad, rw * (sharesBar and 0.48 or 1)) or 0
  if name then
    local tx, a = F.TextAnchor(c.nameAnchor, rx + pad, math.max(1, (sharesBar or status) and rw / 2 - 2 * pad or rw - 2 * pad))
    T.Text(tx, ry + (rh - th) / 2, F.Fit(row, "name", name, math.max(1, nameW - 2 * pad), font, s),
      F.NameColor(c, unit) or c.textColor, font, a, alpha)
  end
  if status then
    local left = rx + ((name or sharesBar) and rw / 2 or 0) + pad
    local tx, a = F.TextAnchor(c.statusAnchor, left, math.max(1, rx + rw - left - pad))
    T.Text(tx, ry + (rh - th) / 2, F.Fit(row, "status", status, math.max(1, rx + rw - left - pad), font, s),
      c.textColor, font, a, alpha)
  end
  if status and (place == "Inside bar" or place == "Fill edge") then caption = nil end
  if caption then
    local cy = place == "Above bar" and y + r.top * s or place == "Below bar" and ry + rh
        or ry + (rh - th) / 2
    local left, right = rx, rx + rw
    if r.valueX then
      left, right = x + r.valueX * s, x + (r.valueX + r.valueWidth) * s
    elseif place == "Inside bar" or place == "Fill edge" then
      left = left + nameW
    end
    local a = name and place == "Inside bar" and "right" or b.readoutAlign:lower()
    local tx = a == "left" and left + pad or a == "center" and (left + right) / 2 or right - pad
    if right > left + 2 * pad then
      local fitted = F.Fit(row, "caption", caption, right - left - 2 * pad, font, s)
      if place == "Fill edge" then
        if b.fill == "Top to bottom" or b.fill == "Bottom to top" then
          local upward = b.fill == "Bottom to top"
          local edge = ry + rh * (upward and 1 - fraction or fraction)
          cy = math.max(ry, math.min(ry + math.max(0, rh - th), upward and edge or edge - th))
        else
          local rtl = b.fill == "Right to left"
          local edge = rx + rw * (rtl and 1 - fraction or fraction)
          local tw = T.TextSize(fitted, font)
          tx = math.max(left + pad, math.min(right - pad - tw, rtl and edge + pad or edge - pad - tw))
          a = "left"
        end
      end
      ui.PushClipRect(left, cy, right, cy + th, true)
      T.Text(tx, cy, fitted, c.textColor, font, a, alpha)
      ui.PopClipRect()
    end
  end
  if row.clip then ui.PopClipRect() end
end

local noUnit = {}
function F.Draw(c, layout, x, y, s, prefix, unit)
  unit = unit or noUnit
  if layout.valueX then
    local gx = x + (layout.valueX + layout.barWidth) / 2 * s
    local color = c.border
    ui.DrawLine(gx, y, gx, y + (layout.height - (layout.heading or 0)) * s, color[1], color[2], color[3],
      0.8 * (unit.alpha or 1) * c.opacity / 100, math.max(1, s))
  end
  for _, row in ipairs(layout.rows) do
    if not row.clip then drawBar(c, row, x, y, s, prefix, unit) end
  end
  for _, row in ipairs(layout.rows) do
    if row.clip then drawBar(c, row, x, y, s, prefix, unit) end
  end
end

function F.Reset(prefix)
  for id in pairs(F.labels) do T.BarReset(prefix .. "." .. id) end
end

return F
