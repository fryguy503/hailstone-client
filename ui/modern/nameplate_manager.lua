local API = hs.UI
if not API.Supports("nameplates", "Revision") then return end

local Plates = API.nameplates
local Config = dofile("lib/nameplate_manager_config.lua")
local Fade = dofile("lib/idle_fade.lua")
local T = dofile("lib/theme.lua")
local style = dofile("lib/style.lua")
local OptionContributions = dofile("lib/option_contributions.lua")
local C = T.color
local WINDOW = "NameplateManagerWindow"
local TITLE = "Nameplate Manager"

local STANDARD = "Standard Names"
local modes = {"Design", "Arrange", "Presets & Copy", STANDARD}
local pages = {"Appearance", "Text", "Visibility", "Indicators"}
local sources = {"Draft", "Saved"}
local librarySources = {"Preset", "Draft", "Saved"}
local collections = {"Presets", "My profiles"}
local scopes = {"All plate settings", "Appearance only", "One type's appearance"}
local scenarios = {
  {"standard", "Long names", "Full names and guild tags with matching health bars"},
  {"vanguard", "Enemy health", "Current target, relative difficulty and low health"},
  {"beacon", "Party status", "Group health and known mana"},
  {"blackglass", "Boss threat", "Known aggro, health and observed casts"},
  {"group", "Group fight", "Target, group and pet"},
  {"boss", "Casting target", "Observed cast on current target"},
  {"crowd", "Crowded pull", "Overlapping sample anchors"},
  {"wounded", "Group triage", "Wounded and full-health allies"},
  {"pet", "Pet and owner", "Pet, target and owner"},
  {"casters", "Watching casts", "Observed casts across NPCs"},
  {"recovery", "Corpse recovery", "Corpse names and distances"},
  {"control", "Crowd control", "Known marks, auras and casts"},
  {"travel", "Out of combat", "Out-of-combat appearance"},
  {"limited", "Limited server data", "Unknown resources and auras are hidden"},
}
local scenarioByKey = {}
for _, scenario in ipairs(scenarios) do scenarioByKey[scenario[1]] = scenario end

local visibilityKeys = {
  npc = "show_npcs", player = "show_players", group = "show_group", pet = "show_pets",
  mercenary = "show_mercenaries", corpse = "show_corpses", self = "show_self",
}
local plateLabels = {all = "Shared defaults", rules = "Name rules"}
local unitKeys, unitFields = {}, {}
local order = {"all", "npc", "group", "player", "pet", "mercenary", "corpse", "self", "rules"}
for _, unit in ipairs(Config.units) do
  local key = unit[1]
  plateLabels[key] = unit[2]
  unitKeys[#unitKeys + 1] = key
  local fields = {}
  for _, field in ipairs(Config.unit_fields) do fields[field[1]] = key .. "_" .. field[1] end
  unitFields[key] = fields
end

local valueLabels = {
  classic = "Classic", classic_health = "Classic + Health", clock = "Boss Clock", lifeline = "Lifeline",
  warder = "Warder Badge", trails = "Trail Signs",
  vanguard = "Iron Vanguard", beacon = "Beacon", blackglass = "Blackglass",
  minimal = "Minimal", solid = "Solid", bevel = "Bevel", glass = "Glass", runic = "Runic",
  flat = "Flat", gradient = "Gradient", gloss = "Gloss", segments = "Segments",
  above = "Above", inside = "Inside", below = "Below", left = "Left", center = "Center", right = "Right",
  arrow = "Arrow", chevrons = "Chevrons", brackets = "Brackets", glow = "Glow", none = "None",
  consider = "Consider", class = "Class", health = "Health", custom = "Custom",
  mana = "Mana", endurance = "Endurance", off = "Off", percent = "Percent", current = "Current", both = "Both",
  detrimental = "Detrimental", all = "All", whitelist = "Named effects", any = "Any type", npc = "NPC", player = "Player", pet = "Pet",
}

local globalPageFields = {
  Appearance = {"plate_layout", "frame_style", "texture", "width", "height", "mana_height", "cast_height", "scale",
    "alpha", "border_width", "rounding", "target_style", "target_scale", "color_mode", "npc_color"},
  Text = {"name_position", "text_align", "font_scale", "show_name", "short_names", "show_level", "level_position",
    "show_class", "show_distance", "con_name_color", "health_text", "health_text_align", "max_name"},
  Visibility = {"clickable", "target_only", "combat_only", "injured_only", "show_health",
    "friendly_names_only", "max_distance", "distance_fade", "non_target_alpha", "through_walls"},
  Indicators = {"resource", "resource_text", "resource_target_only", "show_cast", "cast_target_only", "cast_name",
    "cast_time", "cast_reverse", "highlight_cast", "cast_gap", "cast_width", "cast_text_align", "badge_position",
    "badge_scale", "stock_marks", "target_marker", "show_auras", "aura_mode", "aura_names", "max_auras",
    "low_health_color", "low_health", "low_health_pulse", "show_aggro", "highlight_aggro", "aggro_threshold",
    "concealment_display"},
}
local unitPageFields = {
  Appearance = {"plate_layout", "frame_style", "texture", "width", "height", "mana_height", "cast_height", "scale", "alpha", "custom_color"},
  Text = {"name_position", "font_scale", "names_only"},
  Indicators = {"resource", "mana_height", "cast", "cast_height", "badge_position"},
}
local corpsePageFields = {Appearance = {"alpha"}, Text = {"font_scale"}}
local unitArrangement = {"offset_y", "scale"}
local fading = {"fade_hover", "fade_change", "fade_opacity", "fade_delay", "fade_duration"}
local keepVisible = {"fade_combat", "fade_target", "fade_pet"}
local arrangement = {"offset_y", "target_width", "stack", "stack_gap", "max_stack", "rest_scale", "rest_alpha",
  "rest_width", "rest_height", "combat_scale", "combat_width", "combat_height", "smoothing_ms"}
local personal = {"personal_bar", "personal_locked", "personal_width", "personal_height", "personal_mana", "personal_endurance"}
local colors = {"player_color", "group_color", "pet_color", "corpse_color", "low_color", "mana_color", "endurance_color",
  "cast_color", "aggro_color", "text_color", "border_color", "target_color", "background_color"}
local appearanceKeys = {"plate_layout", "frame_style", "texture", "width", "height", "mana_height", "cast_height", "scale",
  "alpha", "name_position", "font_scale", "badge_position"}
local sharedAppearanceKeys = {"target_style", "target_scale", "color_mode", "border_width", "rounding", "cast_width", "cast_gap",
  "npc_color", "group_color", "border_color", "target_color", "cast_color"}
local ruleKinds = {"any", "npc", "player", "pet"}

local S = {
  mode = modes[1], page = pages[1], unit = "all", scenario = "group", source = "Draft", librarySource = "Preset",
  collection = collections[1], scope = scopes[1], scopeType = "npc", selected = Config.DEFAULT_PRESET,
  copyFrom = "npc", copyTo = "pet", replaceRules = false, search = "", ruleName = "", ruleKind = "any", exact = false,
}
modern_options_destinations = modern_options_destinations or {}
modern_options_destinations[WINDOW] = function()
  S.openStandardNames = true
  API.windows.Show(WINDOW, true)
  ui.Invalidate()
end

local presets = {}
local function addPreset(name)
  local settings = Config.preset(name)
  local entry = {name = name, settings = settings, text = Config.export(settings),
    scenario = Config.preview_scenario[name] or "group", description = Config.descriptions[name]}
  presets[#presets + 1] = entry
end
addPreset(Config.DEFAULT_PRESET)
for _, name in ipairs(Config.new_presets) do addPreset(name) end
for _, name in ipairs(Config.presets) do if name ~= Config.DEFAULT_PRESET then addPreset(name) end end

local function button(label, selected, width, height)
  if selected then ui.PushStyleColor(ui.Col.Button, C.accent[1], C.accent[2], C.accent[3], 0.33) end
  local clicked = ui.Button(label, width or 0, height or 0)
  if selected then ui.PopStyleColor() end
  return clicked
end

local function buttonRow(labels, selected, wrapAfter)
  local choice
  for i, label in ipairs(labels) do
    if i > 1 and i ~= wrapAfter then ui.SameLine() end
    if button(label, label == selected) then choice = label end
  end
  return choice
end

local function combo(id, current, choices, labels)
  if ui.BeginCombo(id, labels and labels[current] or valueLabels[current] or current) then
    for _, value in ipairs(choices) do
      if ui.Selectable(labels and labels[value] or valueLabels[value] or value, current == value) then current = value end
    end
    ui.EndCombo()
  end
  return current
end

local function changeDraft(feedback)
  S.draftText = Config.export(S.draft)
  S.source, S.librarySource, S.feedback = "Draft", "Draft", feedback
  ui.Invalidate()
end

local function profilesFromHost()
  local profiles = Plates.Profiles()
  local entries, byName = {}, {}
  for name, text in pairs(profiles or {}) do
    local settings = Config.import(text)
    if settings then
      local entry = {name = name, settings = settings, text = text, scenario = "group",
        description = "Saved character appearance and name rules."}
      entries[#entries + 1], byName[name] = entry, entry
    end
  end
  table.sort(entries, function(a, b) return a.name < b.name end)
  S.profiles, S.profileByName, S.filterVersion = entries, byName, nil
end

local function refresh(revision)
  if S.revision == revision then return end
  local text = Plates.Read()
  local saved = Config.import(text) or Config.repair()
  local canonical = Config.export(saved)
  if not S.draft or S.draftText == S.savedText then
    S.draft, S.draftText = Config.repair(saved), canonical
  elseif canonical ~= S.savedText then
    S.feedback = "Saved nameplate settings changed while editing. Discard draft to reload them."
  end
  S.saved, S.savedText, S.revision = saved, canonical, revision
  profilesFromHost()
end

local function setOverride(unit, shouldOverride)
  local fields = unitFields[unit]
  local settings = S.draft
  if shouldOverride then
    local edited = false
    for key, field in pairs(fields) do
      if key ~= "override" and settings[field] ~= Config.fields[field][5] then edited = true; break end
    end
    if not edited then
      for _, key in ipairs(appearanceKeys) do settings[fields[key]] = settings[key] end
      settings[fields.offset_y] = settings.offset_y
    end
  end
  settings[fields.override] = shouldOverride
  changeDraft()
end

local function rgb(val)
  return (val >> 16 & 255) / 255, (val >> 8 & 255) / 255, (val & 255) / 255
end

local function selectColor(label, value)
  local r, g, b = rgb(value)
  local rn, gn, bn, changed = ui.ColorEdit3(label, r, g, b, ui.ColorEditFlags.NoInputs)
  if changed then return math.floor(rn * 255 + 0.5) << 16 | math.floor(gn * 255 + 0.5) << 8 | math.floor(bn * 255 + 0.5) end
  return value
end

local fieldLabels, fieldIds, integerSliders = {}, {}, {}
for _, entry in ipairs(Config.schema) do
  local key = entry[2]
  fieldIds[key] = "##np-" .. key
  fieldLabels[key] = entry[3] .. fieldIds[key]
  if entry[4] == "number" and math.tointeger(entry[6]) and math.tointeger(entry[7]) then
    integerSliders[key] = true
  end
end

local function field(key, projected, label)
  local spec = Config.fields[key]
  local value = projected
  if value == nil then value = S.draft[key] end
  local nextValue, changed, kind = value, false, spec[4]
  if kind == "bool" then
    nextValue, changed = ui.Checkbox(label or fieldLabels[key], value)
  elseif kind == "color" then
    if spec[6] == -1 then
      local independent = ui.Checkbox("Use independent health color", value >= 0)
      if independent ~= (value >= 0) then
        S.draft[key] = independent and S.draft.npc_color or -1
        changeDraft()
        return
      end
      if not independent then return end
    end
    local initial = value < 0 and S.draft.npc_color or value
    nextValue = selectColor(fieldLabels[key], initial)
    changed = nextValue ~= initial
  else
    ui.Text(spec[3])
    ui.SetNextItemWidth(-1)
    if kind == "enum" then
      nextValue = combo(fieldIds[key], value, spec[6]); changed = nextValue ~= value
    elseif kind == "string" then nextValue, changed = ui.InputText(fieldIds[key], value, spec[6] + 1)
    elseif integerSliders[key] then nextValue, changed = ui.SliderInt(fieldIds[key], math.floor(value + 0.5), spec[6], spec[7])
    else nextValue, changed = ui.SliderFloat(fieldIds[key], value, spec[6], spec[7], "%.2f") end
  end
  if changed then
    S.draft[key] = Config.value(key, nextValue)
    changeDraft()
  end
end

local function unitSetting(key)
  if key == "resource" then return S.draft.resource ~= "off" end
  if key == "cast" then return S.draft.show_cast end
  if key == "names_only" then return S.draft.friendly_names_only and (S.unit == "group" or S.unit == "player") end
  if key == "custom_color" then return -1 end
  return S.draft[key]
end

local function fields(keys, prefix)
  for _, key in ipairs(keys) do field(prefix and prefix[key] or key) end
end

local function idleFading()
  ui.SeparatorText("Idle fading")
  ui.TextWrapped("Choose Apply draft to save fading for standard names, Classic, other custom layouts and Personal Resources.")
  local mode = S.draft.fade_off and "Off" or S.draft.idle_fade and "Custom" or "Use global"
  ui.SetNextItemWidth(-1)
  local choice = combo("##np-fade-mode", mode, Fade.modes)
  if choice ~= mode then
    S.draft.idle_fade, S.draft.fade_off = choice == "Custom", choice == "Off"
    changeDraft()
  end
  if choice == "Custom" then
    fields(fading)
    ui.TextDisabled("Keep visible while")
    fields(keepVisible)
  elseif choice == "Use global" then
    ui.TextDisabled(Fade.global().fade and "Following UI global" or "Following UI global (off)")
  end
  ui.Separator()
end

local function rules()
  ui.Text("Name rules")
  ui.TextWrapped("First matching literal name rule wins.")
  ui.Separator()
  local entries = S.draft.rules
  local swap, remove, delta
  for i, rule in ipairs(entries) do
    ui.PushID(i)
    local enabled = ui.Checkbox("##enabled", rule.enabled)
    if enabled ~= rule.enabled then rule.enabled = enabled; changeDraft() end
    ui.SameLine()
    local expanded = ui.TreeNode(rule.name .. "###name-rule")
    if expanded then
      local hide = ui.Checkbox("Hide matching plates", rule.hide)
      local exact = ui.Checkbox("Exact name", rule.exact)
      local kind = combo("Entity kind", rule.kind, ruleKinds)
      local color = selectColor("Health color", rule.color)
      local scale, scaleChanged = ui.SliderFloat("Scale multiplier", rule.scale, 0.5, 2.0, "%.2f")
      if hide ~= rule.hide or exact ~= rule.exact or kind ~= rule.kind or color ~= rule.color or scaleChanged then
        rule.hide, rule.exact, rule.kind, rule.color = hide, exact, kind, color
        if scaleChanged then rule.scale = scale end
        changeDraft()
      end
      ui.BeginDisabled(i == 1)
      if ui.Button("Move up") then swap, delta = i, -1 end
      ui.EndDisabled()
      ui.SameLine()
      ui.BeginDisabled(i == #entries)
      if ui.Button("Move down") then swap, delta = i, 1 end
      ui.EndDisabled()
      ui.SameLine()
      if ui.Button("Remove") then remove = i end
      ui.TreePop()
    end
    ui.PopID()
  end
  if remove then table.remove(entries, remove); changeDraft()
  elseif swap then entries[swap], entries[swap + delta] = entries[swap + delta], entries[swap]; changeDraft() end
  ui.Separator()
  ui.SetNextItemWidth(-1)
  S.ruleName = ui.InputTextWithHint("##new-rule", "Name or fragment", S.ruleName, 81)
  S.ruleKind = combo("Entity kind##new-rule-kind", S.ruleKind, ruleKinds)
  S.exact = ui.Checkbox("Exact name##new-rule-exact", S.exact)
  ui.BeginDisabled(S.ruleName == "" or #entries >= Config.MAX_RULES)
  if ui.Button("Add hide rule") then
    local rule = Config.rule{name = S.ruleName, exact = S.exact, kind = S.ruleKind, hide = true}
    if rule then entries[#entries + 1], S.ruleName = rule, ""; changeDraft() end
  end
  ui.EndDisabled()
end

local function inspector(s)
  if S.unit == "rules" then rules(); return end
  ui.Text(plateLabels[S.unit])
  ui.Separator()
  local byUnit = unitFields[S.unit]
  local independent = byUnit and S.draft[byUnit.override]
  if byUnit then
    local value = ui.Checkbox("Customize this type", independent)
    if value ~= independent then setOverride(S.unit, value); independent = value end
    if not independent then ui.TextDisabled("Inherits shared defaults") end
  end
  if S.mode == "Design" then
    local width = ui.GetContentRegionAvail()
    S.page = buttonRow(pages, S.page, width < 277 * s and 3 or nil) or S.page
    ui.Separator()
  end
  if byUnit and S.mode == "Design" and S.page == "Visibility" then
    field(visibilityKeys[S.unit])
    ui.TextWrapped("Set idle fading for all types under Shared defaults > Visibility.")
  elseif byUnit then
    local keys = S.mode == "Arrange" and unitArrangement or
      (S.unit == "corpse" and corpsePageFields[S.page] or unitPageFields[S.page])
    if S.unit == "corpse" and S.mode == "Design" and S.page == "Indicators" then
      ui.TextWrapped("Corpse plates show a name and distance when enabled.")
      return
    end
    ui.BeginDisabled(not independent)
    for _, key in ipairs(keys) do
      local projected
      if not independent then projected = unitSetting(key) end
      field(byUnit[key], projected)
    end
    ui.EndDisabled()
  elseif S.mode == "Arrange" then
    fields(arrangement)
    if ui.CollapsingHeader("Personal resource window") then fields(personal) end
  elseif not byUnit then
    if S.page == "Indicators" and Plates.ServerIndicators then
      local detects, pacified, mezzed = Plates.ServerIndicators()
      if detects or pacified or mezzed then
        ui.TextDisabled("Server indicators")
        if detects then field("server_indicators_awareness") end
        if pacified and mezzed then field("server_indicators_status")
        elseif pacified then field("server_indicators_status", nil, "Pacified##np-server_indicators_status")
        elseif mezzed then field("server_indicators_status", nil, "Mezzed##np-server_indicators_status") end
        ui.Separator()
      end
    end
    if S.page == "Visibility" then idleFading() end
    fields(globalPageFields[S.page])
    if S.page == "Appearance" and ui.CollapsingHeader("Additional colors") then fields(colors) end
  end
end

local function chooseType(type)
  if type == S.unit then return end
  S.unit, S.showAll = type, false
  ui.Invalidate()
end

local function rail(s, narrow)
  if not narrow then ui.Text("Nameplates"); ui.Separator() end
  for i, unit in ipairs(order) do
    if narrow and i > 1 and i ~= 5 and i ~= 9 then ui.SameLine() end
    if not narrow and unit == "rules" then ui.Separator() end
    local byUnit = unitFields[unit]
    if narrow then
      if button(plateLabels[unit], S.unit == unit, 0, 26 * s) then chooseType(unit) end
    else
      ui.PushID(unit)
      if ui.Selectable("##np-type", S.unit == unit, 0, 0, (byUnit and 35 or 24) * s) then chooseType(unit) end
      local x, y, right, bottom = ui.GetItemRect()
      if S.unit == unit then
        ui.DrawRectFilled(x, y + 2 * s, x + 2 * s, bottom - 2 * s, C.accent[1], C.accent[2], C.accent[3], 1)
      end
      T.Text(x + 7 * s, y + 3 * s, plateLabels[unit], C.text, T.font.small)
      if byUnit then
        local visible = S.draft[visibilityKeys[unit]]
        T.Text(x + 7 * s, y + 17 * s, S.draft[byUnit.override] and "Custom" or "Shared", C.muted, T.font.tiny)
        local indicator = visible and C.accent or C.muted
        ui.DrawCircleFilled(right - 9 * s, y + 11 * s, 2.5 * s, indicator[1], indicator[2], indicator[3], visible and 1 or 0.5)
        if ui.IsItemHovered() then ui.SetTooltip(visible and "Shown" or "Hidden") end
      end
      ui.PopID()
    end
  end
end

local function scenarioCombo(s, current, id)
  ui.SetNextItemWidth(151 * s)
  if ui.BeginCombo(id, scenarioByKey[current][2]) then
    for _, scenario in ipairs(scenarios) do
      if ui.Selectable(scenario[2], current == scenario[1]) then current = scenario[1] end
    end
    ui.EndCombo()
  end
  return current
end

local function paintSample(text, scenario, unit, x, y, w, h, s, miniature, arranged)
  T.Panel(x, y, x + w, y + h, s)
  ui.PushClipRect(x + s, y + s, x + w - s, y + h - s, true)
  if not miniature then
    local step = 24 * s
    for gx = x + step, x + w - 1, step do ui.DrawLine(gx, y, gx, y + h, C.ink[1], C.ink[2], C.ink[3], 0.07) end
    for gy = y + step, y + h - 1, step do ui.DrawLine(x, gy, x + w, gy, C.ink[1], C.ink[2], C.ink[3], 0.07) end
    if arranged then
      local mid = x + w / 2
      ui.DrawLine(mid, y + 8 * s, mid, y + h - 8 * s, C.accent[1], C.accent[2], C.accent[3], 0.5)
      T.Text(x + 8 * s, y + 6 * s, "Anchor", C.muted, T.font.tiny)
    end
  end
  if not Plates.DrawPreview(text, scenario, unit, x, y, w, h, miniature, arranged) then
    if miniature then
      T.Text(x + w / 2, y + h / 2, "No sample plates", C.muted, T.font.tiny, "center")
    else
      T.Text(x + 9 * s, y + 12 * s, "No matching nameplates in this scenario", C.muted, T.font.small)
    end
  end
  ui.PopClipRect()
end

local function preview(s, height, selection, candidate)
  local library = selection ~= nil
  local width = ui.GetContentRegionAvail()
  ui.Text("Nameplate preview")
  if width >= 275 * s then ui.SameLine(math.max(1, width - 151 * s)) end
  local scenario = library and (S.presetScenario or selection.scenario) or S.scenario
  local nextScenario = scenarioCombo(s, scenario, "##np-scenario")
  if nextScenario ~= scenario then
    scenario = nextScenario
    if library then S.presetScenario = scenario else S.scenario = scenario end
  end
  local source = library and S.librarySource or S.source
  local choice = buttonRow(library and librarySources or sources, source)
  if choice then
    source = choice
    if library then S.librarySource = source else S.source = source end
  end
  local unit = S.unit
  if library then unit = S.scope == scopes[3] and S.scopeType or "all" end
  if unitFields[unit] then
    if width >= 280 * s then ui.SameLine() end
    if button("Show all types", S.showAll) then S.showAll = not S.showAll end
    if S.showAll then unit = "all" end
  end
  local text = source == "Saved" and S.savedText or S.draftText
  if source == "Preset" then text = candidate or selection.text end
  local x, y = ui.GetCursorScreenPos()
  local h = math.max(135 * s, height - 100 * s)
  ui.Dummy(width, h)
  paintSample(text, scenario, unit, x, y, width, h, s, false, S.mode == "Arrange")
  ui.TextDisabled("Sample units")
  if width >= 260 * s then ui.SameLine(0, 10 * s) end
  ui.TextDisabled(scenarioByKey[scenario][3])
end

local function panel(id, width, height, draw, a, b)
  if ui.BeginChild(id, width, height, true) then draw(a, b) end
  ui.EndChild()
end

local standardChecks = {
  {"pc_names", "Show Player Names"},
  {"own_name", "Show My Name", "Show your own name in third person."},
  {"npc_names", "Show NPC Names"},
  {"pet_owner_names", "Show Pet Owner Names"},
  {"con_name_colour", "Con-Coloured NPC Names", "Colour NPC names by consider level. Turn this off to keep them yellow."},
  {"target_plate_highlight", "Highlight Target Name", "Add a background and a marker to your target's name."},
  {"target_plate_through_walls", "Target Name Through Walls", "Keep the target's name visible behind walls and other objects."},
  {"plate_overlap_fade", "Fade Overlapping Names", "Fade names behind nearer names. Your target's name stays fully visible."},
  {"show_invis_undead", "Bracket Invis vs. Undead", "Bracket names when the client knows Invisibility versus Undead is active."},
}
local standardEdges = {"Shadow", "Outline", "None"}
local standardFonts

local function standardCombo(value, key, label, choices)
  ui.Text(label)
  ui.SetNextItemWidth(-1)
  if ui.BeginCombo("##" .. key, choices[value + 1] or tostring(value)) then
    local nextValue
    for i, choice in ipairs(choices) do
      if ui.Selectable(choice .. "##" .. i, value == i - 1) then nextValue = i - 1 end
    end
    ui.EndCombo()
    return nextValue
  end
end

local function standardSlider(value, key, label, minimum, maximum, percent, help)
  ui.Text(label)
  ui.SetNextItemWidth(-1)
  local adjusted, changed = ui.SliderInt("##" .. key, value, minimum, maximum, percent and (value .. " %") or nil)
  if help and ui.IsItemHovered(ui.HoveredFlags.DelayShort) then ui.SetTooltip(help) end
  if changed then return adjusted end
end

local function standardText(groups)
  ui.SeparatorText("Text style")
  standardFonts = standardFonts or API.settings.OptionChoices("plate_font_face")
  if #standardFonts > 0 then
    OptionContributions.Setting(groups, "plate_font_face", standardCombo, "Font", standardFonts)
  end
  OptionContributions.Setting(groups, "plate_font_size", standardSlider, "Size", 8, 48)
  OptionContributions.Check(groups, "plate_font_bold", "Bold")
  OptionContributions.Setting(groups, "plate_edge", standardCombo, "Edge", standardEdges)
  OptionContributions.Setting(groups, "plate_far_scale", standardSlider, "Size at Distance", 25, 100, true,
    "Size at 250 units and beyond as a percentage of the size up close.")
  OptionContributions.Setting(groups, "plate_tag_scale", standardSlider, "Guild and Owner Lines", 50, 100, true,
    "Size of guild, role and owner lines as a percentage of the name size.")
end

local function standardNames(s)
  local groups = OptionContributions.Collect()
  ui.TextWrapped("Visibility and text changes apply immediately to standard names.")
  OptionContributions.DrawGroup(groups["section:nameplates"])
  local width = ui.GetContentRegionAvail()
  if ui.BeginTable("##np-standard-fields", width >= 600 * s and 2 or 1, ui.TableFlags.SizingStretchSame) then
    ui.TableNextColumn()
    ui.SeparatorText("Visibility")
    for _, check in ipairs(standardChecks) do
      OptionContributions.Check(groups, check[1], check[2], check[3])
    end
    ui.TableNextColumn()
    standardText(groups)
    ui.EndTable()
  end
  idleFading()
end

local function workbench(width, height, s)
  if width >= 790 * s then
    local navWidth, inspectorWidth = 150 * s, math.min(355 * s, width * 0.34)
    panel("##np-rail", navWidth, height, rail, s, false)
    ui.SameLine(0, 7 * s)
    panel("##np-canvas", width - navWidth - inspectorWidth - 14 * s, height, preview, s, height)
    ui.SameLine(0, 7 * s)
    panel("##np-inspector", 0, height, inspector, s)
  else
    if ui.BeginChild("##np-stacked", 0, height, true) then
      rail(s, true)
      ui.Separator()
      preview(s, 306 * s)
      ui.Separator()
      inspector(s)
    end
    ui.EndChild()
  end
end

local function copyStyle(target, to, source, from)
  local sourceKeys, destinationKeys = unitFields[from], unitFields[to]
  local hasSourceStyle = source[sourceKeys.override]
  if not target[destinationKeys.override] then
    target[destinationKeys.offset_y] = target.offset_y
  end
  target[destinationKeys.override] = true
  for _, key in ipairs(appearanceKeys) do
    target[destinationKeys[key]] = hasSourceStyle and source[sourceKeys[key]] or source[key]
  end
  local color = hasSourceStyle and source[sourceKeys.custom_color] or -1
  if color < 0 and source.color_mode == "custom" then color = source.npc_color end
  target[destinationKeys.custom_color] = color
end

local function presetDraft(entry)
  local draft = Config.repair(S.scope == scopes[1] and entry.settings or S.draft)
  if S.scope == scopes[1] then
    if not S.replaceRules then draft.rules = S.draft.rules end
  elseif S.scope == scopes[2] then
    local source = entry.settings
    for _, key in ipairs(appearanceKeys) do draft[key] = source[key] end
    for _, key in ipairs(sharedAppearanceKeys) do draft[key] = source[key] end
    for _, unit in ipairs(unitKeys) do
      local override = unitFields[unit].override
      if source[override] or draft[override] then copyStyle(draft, unit, source, unit) end
    end
  else
    copyStyle(draft, S.scopeType, entry.settings, S.scopeType)
  end
  return draft
end

local function presetPreview(entry)
  if S.candidateEntry ~= entry or S.candidateScope ~= S.scope or S.candidateType ~= S.scopeType or
      S.candidateRules ~= S.replaceRules or S.candidateBase ~= S.draftText then
    S.candidateEntry, S.candidateScope, S.candidateType = entry, S.scope, S.scopeType
    S.candidateRules, S.candidateBase = S.replaceRules, S.draftText
    S.candidateText = Config.export(presetDraft(entry))
  end
  return S.candidateText
end

local function loadPreset(entry)
  S.draft = presetDraft(entry)
  S.unit = S.scope == scopes[3] and S.scopeType or "all"
  S.scenario, S.page = S.presetScenario or entry.scenario, pages[1]
  changeDraft(entry.name .. " loaded into draft")
end

local function libraryEntries()
  if S.filterVersion == S.collection and S.filterQuery == S.search then return S.results, S.selection end
  local from = S.collection == collections[1] and presets or S.profiles
  local results, selected = {}, nil
  local query = S.search:match("^%s*(.-)%s*$"):lower()
  for _, entry in ipairs(from) do
    if query == "" or entry.name:lower():find(query, 1, true) or entry.description:lower():find(query, 1, true) then
      results[#results + 1] = entry
      if S.selected == entry.name then selected = entry end
    end
  end
  selected = selected or results[1]
  S.results, S.selection, S.filterVersion, S.filterQuery = results, selected, S.collection, S.search
  return results, selected
end

local function selectPreset(entry)
  S.selection, S.selected, S.librarySource, S.presetScenario, S.showAll = entry, entry.name, "Preset", nil, false
  S.profilePrompt = nil
  ui.Invalidate()
end

local function presetTile(entry, x, y, width, height, scale, fontRevision)
  ui.PushID(entry.name)
  if ui.InvisibleButton("##np-preset", width, height, ui.ButtonFlags.EnableNav) then selectPreset(entry) end
  local active = S.selection == entry
  local highlighted = ui.IsItemHovered() or ui.IsItemFocused()
  local surface = active and C.accent or highlighted and C.frameHover or C.frame
  local border = active and C.accent or C.border
  local radius = 5 * scale
  ui.DrawRectFilled(x, y, x + width, y + height, surface[1], surface[2], surface[3], active and 0.26 or 0.9, radius)
  ui.DrawRect(x, y, x + width, y + height, border[1], border[2], border[3], active and 0.84 or 0.65, radius, 1)
  if active then
    ui.DrawRectFilled(x + 1, y + radius, x + 3 * scale, y + height - radius, border[1], border[2], border[3], 0.9)
  end

  local sampleWidth = math.min(width - 10 * scale, 155 * scale)
  paintSample(entry.text, entry.scenario, "all", x + (width - sampleWidth) / 2, y + 4 * scale,
    sampleWidth, 60 * scale, scale, true, false)
  local labelWidth = width - 12 * scale
  if entry.labelWidth ~= labelWidth or entry.fontRevision ~= fontRevision then
    entry.caption = T.Fit(entry.name, labelWidth, T.font.small)
    entry.labelWidth, entry.fontRevision = labelWidth, fontRevision
  end
  T.Text(x + 6 * scale, y + 68 * scale, entry.caption, C.text, T.font.small)
  if highlighted and entry.caption ~= entry.name then ui.SetTooltip(entry.name) end
  ui.PopID()
end

local function gallery(s, results)
  ui.SetNextItemWidth(-1)
  local search, changed = ui.InputTextWithHint("##np-preset-search", S.collection == collections[1] and "Find a preset..." or "Find a profile...", S.search, 81)
  if changed then S.search = search; ui.Invalidate() end
  if #results == 0 then ui.TextDisabled(S.collection == collections[2] and #S.profiles == 0 and "No saved profiles" or "No matches") end
  local width = ui.GetContentRegionAvail()
  local columns = width >= 446 * s and 3 or 2
  local gap, tileHeight = 6 * s, 86 * s
  local tileWidth = (width - gap * (columns - 1)) / columns
  local fontRevision = ui.GetIO().fontRevision
  local _, top = ui.GetWindowPos()
  local _, height = ui.GetWindowSize()
  for index, entry in ipairs(results) do
    if (index - 1) % columns ~= 0 then ui.SameLine(0, gap) end
    local x, y = ui.GetCursorScreenPos()
    if y + tileHeight >= top and y <= top + height then
      presetTile(entry, x, y, tileWidth, tileHeight, s, fontRevision)
    else
      ui.Dummy(tileWidth, tileHeight)
    end
  end
end

local function profilePrompt(entry, rename)
  S.profilePrompt, S.profileError = rename and entry or true, nil
  S.profileName, S.profileFocus = rename and entry.name or "", true
end

local function saveProfile()
  local name = S.profileName:match("^%s*(.-)%s*$")
  local original = S.profilePrompt ~= true and S.profilePrompt or nil
  if name == "" then S.profileError = "Enter a profile name."; return end
  if S.profileByName[name] and (not original or name ~= original.name) then S.profileError = "That profile name already exists."; return end
  if original and original.name == name then S.profilePrompt = nil; return end
  if not original and #S.profiles >= Config.MAX_PROFILES then S.profileError = "Profile limit reached."; return end
  local saved
  if original then saved = Plates.RenameProfile(original.name, name)
  else saved = Plates.SaveProfile(name, S.draftText) end
  if not saved then S.profileError = "Could not save the profile."; return end
  S.profilePrompt, S.collection, S.selected, S.search = nil, collections[2], name, ""
  S.feedback = original and "Profile renamed" or "Profile saved"
  ui.Invalidate()
end

local function profileActions()
  local selection = S.selection
  if S.collection == collections[2] and selection then
    if ui.Button("Rename##np-profile") then profilePrompt(selection, true) end
    ui.SameLine()
    if S.deleteProfile == selection.name then
      if ui.Button("Confirm delete##np-profile") then
        S.feedback = Plates.DeleteProfile(selection.name) and "Profile deleted" or "Could not delete profile."
        S.deleteProfile = nil
        ui.Invalidate()
      end
      ui.SameLine()
      if ui.Button("Cancel##np-delete-profile") then S.deleteProfile = nil end
    elseif ui.Button("Delete##np-profile") then S.deleteProfile = selection.name end
  end
  if S.profilePrompt then
    if S.profileFocus then ui.SetKeyboardFocusHere(); S.profileFocus = nil end
    S.profileName = ui.InputText("Profile name", S.profileName, 33)
    if ui.Button(S.profilePrompt == true and "Save profile" or "Rename profile") then saveProfile() end
    ui.SameLine()
    if ui.Button("Cancel##np-profile-prompt") then S.profilePrompt = nil end
    if S.profileError then ui.TextWrapped(S.profileError) end
  end
end

local function presetDetails(s, height)
  local selection = S.selection
  if not selection then return end
  preview(s, height, selection, presetPreview(selection))
  ui.Separator()
  ui.Text(selection.name)
  ui.TextWrapped(S.scope == scopes[1] and selection.description or "Appearance loads use the draft's visibility and placement.")
  if S.scope == scopes[1] then S.replaceRules = ui.Checkbox("Replace name rules", S.replaceRules) end
  local loadLabel = S.collection == collections[1] and "Load preset into draft" or "Load profile into draft"
  local width = ui.GetContentRegionAvail()
  if width >= 350 * s then
    local x = math.max(1, width - ui.CalcTextSize(loadLabel) - 16 * s)
    if S.scope == scopes[1] then ui.SameLine(x)
    else
      local _, y = ui.GetCursorPos()
      ui.SetCursorPos(x, y)
    end
  end
  if button(loadLabel, true) then loadPreset(selection) end
  profileActions()
end

local function library(width, height, s)
  local collection = buttonRow(collections, S.collection)
  if collection and collection ~= S.collection then
    S.collection, S.search, S.presetScenario, S.librarySource = collection, "", nil, "Preset"
    S.profilePrompt, S.deleteProfile, S.showAll = nil, nil, false
  end
  ui.SameLine(0, 12 * s)
  ui.Text("Load into draft")
  ui.SameLine()
  ui.SetNextItemWidth(math.min(174 * s, math.max(90 * s, ui.GetContentRegionAvail())))
  S.scope = combo("##np-load-scope", S.scope, scopes)
  if S.scope ~= scopes[1] then S.replaceRules = false end
  if S.scope == scopes[3] then
    if width >= 730 * s then ui.SameLine() end
    ui.SetNextItemWidth(142 * s)
    S.scopeType = combo("##np-load-type", S.scopeType, unitKeys, plateLabels)
  end
  local results = libraryEntries()
  local contentHeight = math.max(100 * s, height - (S.showCopy and 111 or 64) * s)
  if width >= 688 * s then
    panel("##np-gallery", math.min(600 * s, width * 0.55), contentHeight, gallery, s, results)
    ui.SameLine(0, 7 * s)
    panel("##np-preset-workspace", 0, contentHeight, presetDetails, s, math.max(225 * s, contentHeight - 110 * s))
  else
    if ui.BeginChild("##np-narrow-library", 0, contentHeight, true) then
      presetDetails(s, 268 * s)
      ui.Separator()
      if ui.BeginChild("##np-narrow-gallery", 0, 229 * s, true) then gallery(s, results) end
      ui.EndChild()
    end
    ui.EndChild()
  end
  if ui.Button("Save draft as profile...") then profilePrompt(nil, false) end
  ui.SameLine()
  if ui.Button("Copy unit appearance") then S.showCopy = not S.showCopy end
  if S.showCopy then
    ui.SetNextItemWidth(126 * s)
    S.copyFrom = combo("From##np-copy", S.copyFrom, unitKeys, plateLabels)
    if width >= 650 * s then ui.SameLine() end
    ui.SetNextItemWidth(126 * s)
    S.copyTo = combo("To##np-copy", S.copyTo, unitKeys, plateLabels)
    ui.SameLine()
    ui.BeginDisabled(S.copyFrom == S.copyTo)
    if ui.Button("Copy into draft") then
      copyStyle(S.draft, S.copyTo, S.draft, S.copyFrom)
      S.unit = S.copyTo
      changeDraft("Copied appearance to " .. plateLabels[S.copyTo])
    end
    ui.EndDisabled()
  end
  if not S.selection then profileActions() end
end

local function endSession()
  S.revision, S.draft, S.saved, S.draftText, S.savedText = nil, nil, nil, nil, nil
  S.profilePrompt, S.deleteProfile, S.feedback, S.ask, S.source, S.librarySource = nil, nil, nil, nil, "Draft", "Preset"
end

local function close()
  API.windows.Show(WINDOW, false)
  endSession()
end

local function apply()
  if not Plates.Apply(S.draftText) then S.feedback = "Could not apply nameplate settings."; return false end
  S.saved, S.savedText, S.feedback = Config.repair(S.draft), S.draftText, "Draft applied"
  return true
end

local function footer(width, s)
  ui.Separator()
  local dirty = S.draftText ~= S.savedText
  local status = S.ask and "Apply or discard your draft before closing." or S.feedback or
    (dirty and "Unapplied draft changes" or "Draft matches saved settings")
  ui.TextDisabled(status)
  if S.ask then
    if width >= 650 * s then ui.SameLine(math.max(1, width - 338 * s)) end
    if ui.Button("Keep editing") then S.ask = nil end
    ui.SameLine()
    if ui.Button("Discard and close") then close() end
    ui.SameLine()
    if button("Apply and close", true) and apply() then close() end
  else
    if width >= 535 * s then ui.SameLine(math.max(1, width - 199 * s)) end
    ui.BeginDisabled(not dirty)
    if ui.Button("Discard draft", 96 * s, 0) then S.draft = Config.repair(S.saved); changeDraft("Draft discarded") end
    ui.SameLine()
    if button("Apply draft", dirty, 96 * s) then apply() end
    ui.EndDisabled()
  end
end

local function draw(s)
  local width = ui.GetContentRegionAvail()
  local mode = buttonRow(modes, S.mode, width < 390 * s and 4 or nil)
  if mode and mode ~= S.mode then
    S.mode, S.profilePrompt = mode, nil
    if mode == "Arrange" then S.scenario = "crowd" end
    if mode == "Presets & Copy" and unitFields[S.unit] then S.scopeType = S.unit end
  end
  local standard = S.mode == STANDARD
  if not standard then
    if width >= 630 * s then ui.SameLine(math.max(1, width - 190 * s)) end
    field("enabled")
  end
  local fullNames = API.settings.Option("plate_full_names")
  if fullNames ~= nil then
    local checked, changed = ui.Checkbox("Show full names##plate_full_names", fullNames ~= 0)
    if changed then API.settings.SetOption("plate_full_names", checked and 1 or 0) end
    if ui.IsItemHovered(ui.HoveredFlags.DelayShort) then
      ui.SetTooltip("Shows the full caption and guild or owner line across all custom layouts. Plates widen to fit.")
    end
  end
  ui.Separator()
  local _, room = ui.GetContentRegionAvail()
  local showFooter = not standard or S.ask or S.draftText ~= S.savedText
  local height = math.max(100 * s, room - (showFooter and (width < 535 * s and 62 or 37) * s or 0))
  if standard then panel("##np-standard", 0, height, standardNames, s)
  elseif S.mode == "Presets & Copy" then library(width, height, s)
  else workbench(width, height, s) end
  if showFooter then footer(width, s) end
end

ui.window(TITLE, function()
  if not API.session.InGame() or not API.windows.Shown(WINDOW) then
    if S.draft then endSession() end
    return
  end
  if not S.draft then
    local demo = ui.GetSetting("test.nameplateManager.view")
    S.mode = demo == "presets" and modes[3] or demo == "arrange" and modes[2] or S.mode
    local preset = demo and ui.GetSetting("test.nameplateManager.preset")
    if preset == "Default" then preset = Config.DEFAULT_PRESET end
    if preset and Config.descriptions[preset] then
      S.collection, S.selected, S.librarySource, S.presetScenario = collections[1], preset, "Preset", nil
      S.search, S.filterVersion = "", nil
    end
    if S.mode == modes[2] then S.scenario = "crowd" end
    ui.SetNextWindowFocus()
  end
  if S.openStandardNames then
    S.mode, S.profilePrompt, S.openStandardNames = STANDARD, nil, nil
    ui.SetNextWindowFocus()
  end
  refresh(Plates.Revision())
  local io = ui.GetIO()
  local s = io.uiScale or 1
  local width, height = math.max(220, io.width - 20), math.max(260, io.height - 20)
  local w, h = math.min(1090 * s, width), math.min(660 * s, height)
  ui.SetNextWindowPos((io.width - w) / 2, (io.height - h) / 2, ui.Cond.FirstUseEver)
  ui.SetNextWindowSize(w, h, ui.Cond.FirstUseEver)
  ui.SetNextWindowSizeConstraints(math.min(420 * s, width), math.min(390 * s, height), width, height)
  style.Push()
  local visible, open = ui.Begin(TITLE, true, ui.WindowFlags.NoCollapse)
  if visible then draw(s) end
  ui.End()
  style.Pop()
  if not open and S.draft then
    if S.draftText ~= S.savedText then S.ask = true; ui.Invalidate()
    else close() end
  end
end)
