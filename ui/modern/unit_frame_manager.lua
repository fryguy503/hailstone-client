local API = hs.UI
local UF = dofile("lib/unit_frames.lua")
local Assist = dofile("lib/assist_indicator.lua")
local Cast = dofile("lib/player_cast.lua")
local T = dofile("lib/theme.lua")
local style = dofile("lib/style.lua")
local snap = dofile("lib/snap.lua")
local E, C = UF.editor, T.color
local menuWindow = "UnitFrameManagerWindow"

if ui.managed_frame_hud then
  local hud = dofile("lib/hud.lua")
  local active, shells = nil, {}
  local function newShell(frame)
    local opts = { managed = frame, hudKey = frame, panel = false, retained = {}, frameMenu = true }
    opts.size = function(s) return opts.w / s, opts.h / s end
    opts.place = function() return opts.x, opts.y end
    opts.useDefaultPosition = function() return true end
    opts.menu = function()
      if ui.MenuItem("Unit Frame Manager") then UF.Open(frame, "Frame", "Layout") end
    end
    opts.draw = function(x, y, w, h, scale)
      opts.body(x, y, w, h, scale, hud.Unlocked())
    end
    return opts
  end
  ui.managed_frame_hud(function(frame, op, body, w, h, x, y, through, ax, ay, aw, ah)
    if op == "scale" then return hud.WindowScale(frame) end
    if active then
      if active ~= frame then return end
      if op == "drag" then return hud.DragItem() end
      if op == "menu" then
        if ui.GetIO().alt then return true end
        hud.T.TakeRightClick()
        return false
      end
      return
    end
    if op ~= "window" or w <= 0 or h <= 0 then return end
    UF.Frames()
    if not UF.IsAddon(frame) then return end
    local opts = shells[frame] or newShell(frame)
    shells[frame] = opts
    opts.w, opts.h, opts.x, opts.y, opts.inputs, opts.body = w, h, x, y, not through, body
    local ref = opts.retained
    ref.x, ref.y, ref.w, ref.h = ax, ay, aw, ah
    active = frame
    local ok, visible, name = pcall(hud.Window, nil, UF.Label(frame), opts, opts.draw)
    active, opts.body = nil, nil
    if not ok then error(visible, 0) end
    return visible == true, name
  end)
end

local modes = { "Design", "Arrange", "Presets & Copy" }
local addonMode = "Add-on Settings"
local addonModes = { table.unpack(modes) }
addonModes[#addonModes + 1] = addonMode
local settingsWindow, settingsSection, designSection = "UnitFrameManager", "addon.settings", "addon.design"
local tabs = { "Layout", "Appearance", "Text slots", "Visibility" }
local states = { "Full party", "Low health", "Out of range", "Casting", "Pulsing song", "Server data unavailable", "No pet" }
local idleCast = { fraction = 0 }
local activeCast = { casting = true, fraction = 0.69, name = "Purifying Rhythms", remaining = 2400 }
local pulsingCast = { fraction = 0, pulsing = "Purifying Rhythms" }
local copySections = { "Health appearance", "Frame colors", "Text slots" }
local scope = { "All eligible frames", "This frame" }
local empty = {}
local searchCategories = { "Layout", "Appearance", "Visibility", "Extras", "Shared", "Position" }
local textFields = {
  showName = true, nameInside = true, showStatus = true, showRoles = true, showClass = true,
  showLevel = true, nameColor = true, nameTint = true, textColor = true, textSize = true,
  nameSlot = true, nameAnchor = true, statusSlot = true, statusAnchor = true,
  groupDigits = true, abbreviate = true, showHeader = true,
}
local barTab = {
  place = "Layout", height = "Layout", width = "Layout", align = "Layout",
  x = "Layout", y = "Layout", fill = "Layout",
  show = "Visibility", readout = "Text slots", readoutPlace = "Text slots",
  readoutAlign = "Text slots", fallback = "Text slots", hideFull = "Text slots",
}
local presetNotes = {
  ["Hailstone Default"] = "Hailstone's stock HUD layout.",
  ["Class Blocks"] = "Class-colored health blocks and compact resource accents.",
  ["Aura Rail"] = "Resource rails and a dedicated effect dock where supported.",
  ["Dark Plates"] = "Dark tracks and thin, high-contrast resource bars.",
  ["Compact Rows"] = "Wide, shallow frames and condensed labels.",
  ["Compact Vitals"] = "Narrow cards with paired resources, pet health, threat, effects and cast time. Keeps exact player values.",
  ["Focus Outline"] = "A distinct selected-target outline and health warnings.",
  ["Value Ledger"] = "Aligned readouts show current / maximum values where available and percentages where supplied.",
  ["Twin Rails"] = "Health stays in the center between two textured resource rails.",
  ["Glass"] = "Translucent gradients with power strips across the top and bottom edges.",
  ["Class Tiles"] = "Tall class-colored member cards with stacked resource bars.",
  ["Combat Strip"] = "A compact horizontal party strip with dark cards and thin bars.",
  ["Gilded Frames"] = "Blue gradients and gold borders with Target of Target beside your target's health.",
}
local examples = {
  Player = {
    { name = "Tamsin", class = "Enchanter", classId = 14, tint = { 0.66, 0.48, 0.88, 1 }, values = {
      health = 0.87, mana = 0.71, endurance = 0.94,
    } },
  },
  Target = {
    { name = "a stone guardian", totName = "Corvan", tint = { 0.95, 0.63, 0.36, 1 }, values = {
      health = 0.64, totHealth = 0.84, aggro = 0.61,
    } },
  },
  Pet = {
    { name = "Vabtik", petTargetName = "a stone guardian", petTargetLine = "» a stone guardian",
      values = { health = 0.82, petTarget = 0.54 }, maximum = 2300 },
  },
  Party = {
    { name = "Corvan", class = "Warrior", classId = 1, tint = { 0.78, 0.53, 0.34, 1 }, values = { health = 0.92, endurance = 0.82 } },
    { name = "Hesketh", class = "Cleric", classId = 2, tint = { 0.81, 0.84, 0.94, 1 }, values = { health = 0.97, mana = 0.72, endurance = 0.91 } },
    { name = "Ardis", class = "Enchanter", classId = 14, tint = { 0.66, 0.48, 0.88, 1 }, values = { health = 0.83, mana = 0.89 } },
    { name = "Melwyn", class = "Magician", classId = 13, tint = { 0.42, 0.69, 0.94, 1 }, values = { health = 0.72, mana = 0.91, endurance = 0.93, pet = 0.77 } },
    { name = "Dunstan", class = "Druid", classId = 6, tint = { 0.37, 0.79, 0.52, 1 }, values = { health = 0.88, mana = 0.63, endurance = 0.97 } },
  },
  Cast = {
    { values = {} },
  },
  ["Extended Targets"] = {
    { name = "a stone guardian", tint = { 0.95, 0.63, 0.36, 1 }, values = { health = 0.64, aggro = 0.61 } },
    { name = "a wandering sentinel", tint = { 0.91, 0.40, 0.37, 1 }, values = { health = 0.45, mana = 0.63, aggro = 0.92 } },
  },
  raid = {
    { name = "Vandaar", class = "Paladin", classId = 3, tint = { 0.93, 0.71, 0.64, 1 }, values = { health = 0.93, mana = 0.76, endurance = 0.89 } },
    { name = "Faelrin", class = "Ranger", classId = 4, tint = { 0.39, 0.79, 0.57, 1 }, values = { health = 0.79, mana = 0.61, endurance = 0.84 } },
    { name = "Veesha", class = "Wizard", classId = 12, tint = { 0.46, 0.69, 0.90, 1 }, values = { health = 0.97, mana = 0.59, endurance = 0.54 } },
    { name = "Iriya", class = "Cleric", classId = 2, tint = { 0.81, 0.84, 0.94, 1 }, values = { health = 0.86, mana = 0.81, endurance = 0.93 } },
  },
}
local noPet = { { name = "No pet", values = {}, empty = true } }
local extraPet = { name = "Karn", health = { id = "health", fraction = 0.96, current = 1728, maximum = 1800 } }
local petCommands = { "Attack", "Back Off", "Follow", "Guard", "Sit", "Stay", "Taunt", "Hold" }

local function selectedButton(label, selected, width, height)
  if selected then
    local a = C.accent
    ui.PushStyleColor(ui.Col.Button, a[1], a[2], a[3], 0.31)
  end
  local clicked = ui.Button(label, width, height)
  if selected then ui.PopStyleColor() end
  return clicked
end

local function buttonRow(items, selected, prefix, s, label)
  local avail = ui.GetContentRegionAvail()
  local gap, used = 6 * s, 0
  local clicked
  for _, id in ipairs(items) do
    local name = label and label(id) or id
    local w = math.max(1, math.min(avail, T.TextSize(name, T.font.small) + 24 * s))
    if used > 0 and used + gap + w <= avail then
      ui.SameLine(0, gap)
      used = used + gap
    else
      used = 0
    end
    if selectedButton(name .. "###" .. prefix .. id, id == selected, w, 26 * s) then clicked = id end
    used = used + w
  end
  return clicked
end

local function combo(id, value, options, caption)
  local picked = value
  if ui.BeginCombo(id, caption and caption(value) or tostring(value or "")) then
    for _, choice in ipairs(options) do
      local name = caption and caption(choice) or tostring(choice)
      if ui.Selectable(name .. "###" .. tostring(choice), choice == value) then picked = choice end
    end
    ui.EndCombo()
  end
  return picked
end

local function panel(id, width, height, draw, shaded, ...)
  if shaded then ui.PushStyleColor(ui.Col.ChildBg, C.panel[1], C.panel[2], C.panel[3], 0.55) end
  local show = ui.BeginChild(id, width, height, true)
  if show then draw(...) end
  ui.EndChild()
  if shaded then ui.PopStyleColor() end
end

local function frameLabel(id)
  return UF.Label(id) or id
end

local assistSources = {
  auto = "Auto (raid then group)", raid = "Any raid MA", group = "Group MA",
  raid1 = "Raid MA 1", raid2 = "Raid MA 2", raid3 = "Raid MA 3",
}
local function assistLabel(id) return assistSources[id] end

local function elementLabel(id)
  return UF.labels[id] or id
end

local function choose(frame, element, tab)
  if E.frame ~= frame then E.copyFrom = nil end
  E.frame, E.element, E.tab = frame, element, tab or "Layout"
end

-- ListActions allocates its results. Keep the selected frame's placement until it changes or the
-- extension registry changes, including when a section retires during its own draw.
local addonFrame, addonRegistry, addonSection, addonContext
local supportsDesign = true
local function addonSettings(frame)
  if not UF.IsAddon(frame) or type(ui.managed_frame_take_open) ~= "function" or
      type(ui.managed_frame_revision) ~= "function" or
      not API.Supports or not API.Supports("extensions", "ListActions") then return nil end
  local registry = ui.managed_frame_revision()
  if addonFrame == frame and addonRegistry == registry then return addonSection, addonContext end
  addonFrame, addonRegistry, addonSection, addonContext = frame, registry, nil, nil
  local context = { frame = frame }
  if supportsDesign then
    local ok, list = pcall(API.extensions.ListActions, settingsWindow, designSection, context)
    -- A loose copy of the pack can also run on a host that predates this display point.
    supportsDesign = ok
    local first = ok and list.sections[1]
    if first and first.enabled then addonSection, addonContext = designSection, context end
  end
  if not addonSection then
    local sections = API.extensions.ListActions(settingsWindow, settingsSection, context).sections
    if sections[1] and sections[1].enabled then addonSection, addonContext = settingsSection, context end
  end
  return addonSection, addonContext
end

local function addonStale() addonRegistry = nil end

-- Only opt-in frames participate. Keep the participants while the player switches tabs or frames.
local extraRevision, drafts, previews
local function refreshSections(frames)
  if not ui.managed_frame_hud then return end
  local revision = ui.managed_frame_revision()
  if revision == extraRevision then return end
  extraRevision, drafts, previews = revision, {}, {}
  for _, frame in ipairs(frames) do
    if UF.IsAddon(frame) then
      local context = { frame = frame }
      local function offered(name)
        local sections = API.extensions.ListActions(settingsWindow, name, context).sections
        return sections[1] and sections[1].enabled
      end
      if offered("addon.draft") then drafts[#drafts + 1] = context end
      if offered("addon.preview") then previews[frame] = true end
    end
  end
end

local function request(ctx, action)
  ctx.action, ctx.serial = action, UF.DraftSerial()
  local count, ok, reason = API.extensions.DrawSection(settingsWindow, "addon.draft", "after", ctx)
  if count ~= 1 then return false, "The add-on draft is unavailable." end
  return ok, reason
end

local function saveDrafts()
  local saved = {}
  for _, ctx in ipairs(drafts or empty) do
    if ctx.changed then
      local ok, reason = request(ctx, "apply")
      if not ok then
        for i = #saved, 1, -1 do
          if not request(saved[i], "rollback") then
            return false, "Apply failed. Some add-on settings could not be restored."
          end
        end
        return false, reason
      end
      saved[#saved + 1] = ctx
    end
  end
  return true
end

local function chooseFrame(frame)
  choose(frame, addonSettings(frame) == designSection and "Frame" or UF.resources[frame][1] or "Frame")
end

local function isEffect(key)
  return key:lower():find("aura", 1, true) or key == "showBuffs" or key == "showDebuffs"
end

local function extraElement(frame, key)
  if isEffect(key) then return "Effects" end
  if frame == "Target" then
    if key == "showTot" or key == "showTotName" then return "totHealth" end
    if key:lower():find("aggro", 1, true) then return "aggro" end
  end
  if frame == "Pet" then
    if key == "showPetTarget" or key == "showPetTargetName" then return "petTarget" end
    if key == "showPetCommands" or key == "petCommandColumns" then return "Commands" end
  end
  if frame == "Cast" and (key == "dockMode" or key == "showPulsingSongs" or key:lower():find("cast", 1, true)) then return "cast" end
  return "Frame"
end

local function extraTab(row, element)
  if element == "Effects" then
    if row.key == "showAuraTimes" then return "Text slots" end
    return row.kind == "toggle" and "Visibility" or "Layout"
  end
  if row.key == "showAggroTop" or row.key == "showTotName" or row.key == "showPetTargetName"
      or row.key == "showCastName" or row.key == "showCastTime" then
    return "Text slots"
  end
  if row.kind == "color" or row.key == "aggroThreshold" or row.key == "conOutline" then return "Appearance" end
  if row.key == "dockMode" or row.kind == "integer" then return "Layout" end
  return "Visibility"
end

local fieldViews = setmetatable({}, { __mode = "k" })
local legacyFades = {
  Player = "hud.fades.PlayerWindow", Party = "hud.fades.GroupWindow", Target = "hud.fades.TargetWindow",
  Pet = "hud.fades.PetInfoWindow", Cast = "hud.fades.CastingWindow", ["Extended Targets"] = "hud.fades.ExtendedTargetWnd",
}
local function field(row, resource, s)
  if row.fadeOption and UF.DraftValue(E.frame, "fadeMode") ~= "Custom" then return end
  if row.key == "fadeMode" then
    ui.Separator()
    if E.frame == "Cast" and UF.DraftValue("Cast", "dockMode") == "Attached" then
      ui.TextWrapped("Attached casts fade with Player. These settings apply to the detached cast bar.")
    end
  elseif row.key == "fadeCombat" then
    ui.TextDisabled("Keep visible while")
  end
  local view = fieldViews[row]
  if not view or view.resource ~= resource then
    local key = resource and resource .. "." .. row.key or row.key
    view = { resource = resource, key = key, id = "##uf-" .. key }
    fieldViews[row] = view
  end
  local key, id = view.key, view.id
  local val = UF.DraftValue(E.frame, key)
  if val == nil then return end
  local value = val
  local label = row.label
  if row.kind == "toggle" then
    local width = ui.GetContentRegionAvail()
    local fontRevision = ui.GetIO().fontRevision
    if view.width ~= width or view.scale ~= s or view.fontRevision ~= fontRevision then
      local display = T.Fit(label, math.max(1, width - 35 * s), T.font.small)
      view.width, view.scale, view.fontRevision = width, s, fontRevision
      view.checkbox, view.trimmed = display .. id, display ~= label
    end
    value = ui.Checkbox(view.checkbox, val)
    if view.trimmed and ui.IsItemHovered() then ui.SetTooltip(label) end
  else
    ui.Text(label)
    ui.SetNextItemWidth(-1)
    if row.kind == "integer" then
      value = ui.SliderInt(id, val, row.low, row.high)
    elseif row.kind == "number" then
      value = ui.SliderFloat(id, val, row.low, row.high, "%.2f")
    elseif row.kind == "choice" then
      local options, caption = row.options, nil
      if key == "attach" then options, caption = UF.AttachmentTargets(E.frame), frameLabel end
      if key == "linkColors" then options, caption = UF.ColorTargets(E.frame), frameLabel end
      if key == "assistSource" then caption = assistLabel end
      value = combo(id, val, options, caption)
      if key == "assistSource" and ui.IsItemHovered() then
        ui.SetTooltip("Auto accepts any raid main assist target. If none is available, it uses the group main assist.")
      end
    elseif row.kind == "color" then
      if view.color ~= val then view.color, view.rgb = val, UF.Color(val) end
      local rgb = view.rgb
      local r, g, b, changed = ui.ColorEdit3(id, rgb[1], rgb[2], rgb[3])
      if changed then
        value = string.format("#%02x%02x%02x", math.floor(r * 255 + 0.5), math.floor(g * 255 + 0.5), math.floor(b * 255 + 0.5)) .. val:sub(8)
      end
    end
  end
  if key == "fadeMode" and value == "Use global" then
    ui.TextDisabled(ui.GetSetting(legacyFades[E.frame]) == "1" and "Using window Fades" or "Following UI global")
  end
  if value ~= val then
    local ok, reason = UF.EditDraft(E.frame, key, value)
    E.feedback = ok and nil or reason
    if ok then E.savedPreview = false end
  end
end

local function fields(frame, category, resource, predicate, s, ...)
  local count = 0
  for _, row in ipairs(UF.Fields(frame, category, resource) or empty) do
    if not predicate or predicate(row, ...) then
      count = count + 1
      field(row, resource, s)
    end
  end
  return count
end

local elementLists = setmetatable({}, { __mode = "k" })
local function elementsFor(frame)
  local resources = UF.resources[frame]
  local elements = elementLists[resources]
  if elements then return elements end
  elements = { "Frame" }
  for _, id in ipairs(resources) do elements[#elements + 1] = id end
  if frame == "Pet" then elements[#elements + 1] = "Commands" end
  for _, row in ipairs(UF.Fields(frame, "Extras") or empty) do
    if isEffect(row.key) then elements[#elements + 1] = "Effects"; break end
  end
  elementLists[resources] = elements
  return elements
end

local function frameTextField(row, tab) return (textFields[row.key] == true) == (tab == "Text slots") end
local function barField(row, tab) return (barTab[row.key] or "Appearance") == tab end
local function sharedAppearance(row)
  return row.key ~= "order" and row.key ~= "lowOutline" and row.key ~= "valueColumnWidth"
end
local function fieldNamed(row, key) return row.key == key end
local function componentField(row, frame, element, tab)
  return extraElement(frame, row.key) == element and extraTab(row, element) == tab
end

local function design(s)
  local frame, element, tab = E.frame, E.element, E.tab
  local elements = elementsFor(frame)
  local valid = false
  for _, id in ipairs(elements) do if id == element then valid = true; break end end
  if not valid then
    element, E.element = "Frame", "Frame"
  end
  ui.Text("Component")
  ui.SetNextItemWidth(-1)
  local nextElement = combo("##uf-element", element, elements, elementLabel)
  if nextElement ~= element then element, E.element = nextElement, nextElement end
  tab = buttonRow(tabs, tab, "uf-tab-", s) or tab
  E.tab = tab
  ui.Separator()
  local count = 0
  local section, context = addonSettings(frame)
  if section == designSection then
    context.element, context.tab = element, tab
    if ui.managed_frame_hud then
      context.serial, context.settings = UF.DraftSerial(), UF.AddonSettings(frame)
    end
    count = API.extensions.DrawSection(settingsWindow, designSection, "after", context)
    if count == 0 then addonStale() end
  end
  if element == "Frame" then
    if tab == "Text slots" or tab == "Appearance" then
      count = count + fields(frame, "Appearance", nil, frameTextField, s, tab)
    else
      count = count + fields(frame, tab, nil, nil, s)
    end
  elseif element ~= "Effects" and element ~= "Commands" then
    count = count + fields(frame, "Bars", element, barField, s, tab)
    if tab == "Appearance" then
      ui.SeparatorText("Shared tracks and health")
      count = count + fields(frame, "Shared", nil, sharedAppearance, s)
    elseif tab == "Layout" then
      count = count + fields(frame, "Shared", nil, fieldNamed, s, "order")
      local placement = UF.DraftValue(frame, element .. ".place")
      if placement == "Left of health" or placement == "Right of health" then
        count = count + fields(frame, "Layout", nil, fieldNamed, s, "healthSideWidth")
      end
    elseif tab == "Text slots" then
      count = count + fields(frame, "Appearance", nil, fieldNamed, s, "textColor")
      count = count + fields(frame, "Shared", nil, fieldNamed, s, "valueColumnWidth")
    elseif tab == "Visibility" and element == "health" then
      count = count + fields(frame, "Shared", nil, fieldNamed, s, "lowOutline")
    end
  end
  count = count + fields(frame, "Extras", nil, componentField, s, frame, element, tab)
  if count == 0 then ui.TextDisabled("No settings in this section.") end
end

local function arrange(s)
  ui.TextWrapped("Drag a frame heading in the HUD preview or set its position here.")
  ui.Separator()
  fields(E.frame, "Position", nil, nil, s)
  if ui.Button("Reset arrangement###uf-reset-position") then
    for _, row in ipairs(UF.Fields(E.frame, "Position") or empty) do UF.EditDraft(E.frame, row.key, row.value) end
    E.feedback, E.savedPreview = nil, false
  end
end

local copySources, sourceFrame, sourceFrames = {}
local function presets(frames, s)
  E.scope = E.scope or scope[1]
  ui.Text("Preset targets")
  ui.SetNextItemWidth(-1)
  E.scope = combo("##uf-preset-scope", E.scope, scope)
  E.preset = buttonRow(UF.presets, E.preset, "unit-choose-", s) or E.preset
  ui.TextWrapped(presetNotes[E.preset] or "")
  if ui.Button("Stage preset###uf-stage-preset", -1, 28 * s) then
    local ok, reason = UF.StagePreset(E.frame, E.preset, E.scope == scope[1])
    E.feedback, E.savedPreview = ok and nil or reason, false
  end
  ui.Spacing()
  ui.SeparatorText("Copy a section")
  if sourceFrame ~= E.frame or sourceFrames ~= frames then
    copySources, sourceFrame, sourceFrames = {}, E.frame, frames
    for _, id in ipairs(frames) do if id ~= E.frame then copySources[#copySources + 1] = id end end
  end
  local sources = copySources
  E.copyFrom = E.copyFrom or sources[1]
  E.copySection = E.copySection or copySections[1]
  ui.Text("Copy from")
  ui.SetNextItemWidth(-1)
  E.copyFrom = combo("##uf-copy-from", E.copyFrom, sources, frameLabel)
  ui.Text("Copy section")
  ui.SetNextItemWidth(-1)
  E.copySection = combo("##uf-copy-section", E.copySection, copySections)
  ui.BeginDisabled(not E.copyFrom)
  if ui.Button("Stage section copy###uf-stage-copy", -1, 28 * s) then
    local ok, reason = UF.StageCopy(E.copyFrom, E.frame, E.copySection)
    E.feedback, E.savedPreview = ok and nil or reason, false
  end
  ui.EndDisabled()
end

local function sampleRows(frame, c)
  if frame == "Pet" and E.sample == "No pet" then return noPet end
  local fixed = examples[frame] or (UF.Kind(frame) == "raid" and examples.raid)
  if fixed then
    local samples = {}
    for i, member in ipairs(fixed) do samples[i] = member end
    if frame == "Party" and c.showSelf then table.insert(samples, 1, examples.Player[1]) end
    if c.sort == "name" then table.sort(samples, function(a, b) return a.name < b.name end) end
    if c.sort == "class" then
      table.sort(samples, function(a, b) return a.class == b.class and a.name < b.name or (a.class or "") < (b.class or "") end)
    end
    if c.sort == "health" then table.sort(samples, function(a, b) return a.values.health < b.values.health end) end
    if frame == "Extended Targets" then
      local count = math.max(c.visibleRows, c.autoExpand and #samples or 0)
      for i = #samples, count + 1, -1 do samples[i] = nil end
      if c.keepEmpty then
        for i = #samples + 1, count do samples[i] = { name = "Empty slot " .. i, values = {}, empty = true } end
      end
    end
    return samples
  end
  local values = {}
  for _, id in ipairs(UF.resources[frame]) do values[id] = 0.73 end
  return { { name = frameLabel(frame), values = values } }
end

local function stockSample(frame, sample)
  if frame == "Player" then
    return { name = sample.name, class = "Bard", classId = 8, level = "60", tint = sample.tint,
      values = { health = 1, mana = 1, endurance = 1 }, maximum = 5893 }
  end
  if frame == "Target" then
    return { name = "a stone guardian", totName = "Corvan", tint = { 0.33, 0.65, 0.99, 1 },
      values = { health = 1, totHealth = 0.87, aggro = 0.61 } }
  end
  return sample
end

local function entriesFor(frame, c, sample, index)
  local entries = {}
  for _, id in ipairs(UF.resources[frame]) do
    local fraction = sample.values[id]
    if id == "health" and index == 1 and E.sample == "Low health" then fraction = 0.19 end
    local allowed = (id ~= "aggro" or c.showAggro ~= false) and (id ~= "totHealth" or c.showTot ~= false)
      and (id ~= "petTarget" or c.showPetTarget)
      and (id ~= "pet" or c.showPet ~= false)
    if allowed and fraction ~= nil then
      local item = { id = id, fraction = fraction }
      if E.sample ~= "Server data unavailable" and id ~= "petTarget" then
        local maximum = sample.maximum or (id == "mana" and 7350 or id == "endurance" and 6800 or 9987)
        item.current, item.maximum = math.floor(fraction * maximum + 0.5), maximum
      end
      if id == "aggro" then
        local prefix = frame == "Target" and "Aggro " or ""
        item.value = prefix .. math.floor(fraction * 100 + 0.5) .. "%"
      end
      if id == "totHealth" then item.name = sample.totName end
      if id == "petTarget" and c.showPetTargetName then item.name = sample.petTargetName end
      entries[#entries + 1] = item
    end
  end
  return entries
end

local function effectIcons(c, slot, frame, sample, icons)
  if (frame ~= "Player" and frame ~= "Target" and frame ~= "Pet") or not c.showAuras
      or (frame == "Pet" and sample.empty) then return icons or { h = 0 } end
  if not icons then
    icons = { h = 0 }
    local prefix = frame == "Pet" and "PetBuff" or "Buff"
    for i = 1, frame == "Target" and 7 or 4 do
      local good = i % 3 ~= 0
      if (good and c.showBuffs ~= false) or (not good and c.showDebuffs ~= false) then
        icons[#icons + 1] = { good = good, id = prefix .. (i - 1), time = (43 - i * 4) .. "s" }
      end
    end
  end
  local space = c.auraGap or 3
  local size = c.auraSize or 21
  if frame == "Pet" then
    if c.auraPlace == "Left" or c.auraPlace == "Right" then slot = slot / 3 end
    size = math.min(size, math.max(1, slot))
  end
  local fit = math.max(1, math.floor((slot + space) / (size + space)))
  icons.columns = math.max(1, math.min(c.auraColumns or 12, fit, #icons))
  icons.size, icons.gap = size, space
  icons.w = icons.columns * (size + space) - space
  icons.h = #icons > 0 and math.ceil(#icons / icons.columns) * (size + space) - space or 0
  return icons
end

local function previewGroup(frame, c, width, s, stock, castDock, castSample, group)
  -- A retained group has the same sample, renderer, and configuration apart from its width and paint.
  local reuse = group and group.c == c and group.stock == stock
  if not reuse then
    group = { id = frame, c = c, stock = stock, samples = sampleRows(frame, c), cards = {}, rows = {}, hits = {}, panel = {} }
  end
  local samples, cards, rows = group.samples, group.cards, group.rows
  local kind = UF.Kind(frame)
  if kind == "raid" then width = math.min(width, c.width * s) end
  local cols = math.max(1, math.min(c.columns, kind ~= "raid" and #samples or c.columns, math.floor(width / (100 * s))))
  local cardW = math.min(c.width * s, (width - (cols - 1) * c.gap * s) / cols)
  cardW = math.max(1, cardW)
  local padding = c.padding
  local rootW = cardW * cols + (cols - 1) * c.gap * s
  if frame == "Cast" then
    group.attached = c.dockMode == "Attached" and not c.hidden
    group.hidden = not group.attached and (c.hidden or not Cast.Visible(c, castSample))
  end
  if frame == "Pet" then group.hidden = c.hideNoPet and E.sample == "No pet" end
  if reuse and group.width == rootW and group.columns == cols then return group end
  group.width, group.columns, group.gap = rootW, cols, c.gap * s
  if c.hidden or group.attached or group.hidden then group.height = 48 * s; return group end

  local maxRows = #samples
  local rowCount = math.ceil(maxRows / cols)
  local cardCount = 0
  for row = 1, rowCount do rows[row] = 0 end
  for i = 1, maxRows do
    local index = c.reverse and maxRows - i + 1 or i
    local sample = samples[index]
    local out = E.sample == "Out of range" and (kind == "party" or kind == "raid") and i == 2
    if not out or c.rangeBehavior ~= "hide" then
      cardCount = cardCount + 1
      local card = cards[cardCount]
      if card then sample = card.sample elseif stock then sample = stockSample(frame, sample) end
      local header, badge, foot = 0, 0, 0
      local entries = card and card.entries or entriesFor(frame, c, sample, i)
      local health = card and card.health
      if not card then for _, entry in ipairs(entries) do if entry.id == "health" then health = entry; break end end end
      local status = out and "Out of range" or (kind == "party" and i == 1 and "Group leader" or nil)
      local headerName, headerStatus, headerValue
      if card then
        headerName, headerStatus, headerValue = card.headerName, card.headerStatus, card.headerValue
      else
        headerName = UF.NameText(c, sample.name, health)
        headerStatus = UF.HeaderStatus(c, status, health)
        headerValue = health and UF.HeaderText(c, health)
        if frame == "Pet" then
          for _, item in ipairs(entries) do
            if item.id == "petTarget" then
              local caption = UF.HeaderText(c, item)
              if caption then headerValue = headerValue and headerValue .. "  ·  " .. caption or caption end
              break
            end
          end
          if not c.showHeader then headerName, headerValue = nil, nil end
        end
      end
      if headerName or headerStatus or headerValue then header = frame == "Pet" and 22 or 18 end
      local icons = effectIcons(c, cardW / s - padding * 2, frame, sample, card and card.icons)
      local sectionGap = frame == "Pet" and c.gap or c.barGap
      local above = c.auraPlace == "Above" and icons.h > 0 and icons.h + sectionGap or 0
      local side = (c.auraPlace == "Left" or c.auraPlace == "Right") and icons.h > 0 and icons.w + sectionGap or 0
      local below = c.auraPlace == "Below" and icons.h > 0 and icons.h + sectionGap or 0
      local castLayout
      if frame == "Player" then
        if stock then header, badge, headerName = 35, 57, sample.name end
        if c.showXp or c.showAA then foot = foot + 22 end
        if castDock then
          castLayout = Cast.Layout(castDock, castSample, math.max(1, cardW / s - 2 * padding), card and card.cast)
          foot = foot + castLayout.height + 4
        end
      elseif frame ~= "Cast" then
        if header > 0 and c.showClass and sample.class then header = header + 13 end
      end
      local barWidth = math.max(1, cardW / s - 2 * padding - badge - side)
      local bars
      if frame == "Cast" then
        header = 0
        bars = Cast.Layout(c, castSample, barWidth, card and card.bars)
      else
        bars = UF.Layout(c, entries, barWidth, card and card.bars)
      end
      local totName, aggroTop
      if frame == "Target" then
        if bars.rects.totHealth and c.showTotName ~= false then totName = sample.totName end
        aggroTop = bars.rects.aggro and c.showAggroTop
        foot = foot + (totName and 16 or 0) + (aggroTop and 16 or 0)
      end
      local petParts
      if frame == "Pet" then
        petParts = card and card.petParts or {}
        if c.showPetTargetName and bars.rects.petTarget then
          petParts.target = sample.petTargetLine
          foot = foot + 16
        end
        if c.showOtherPets and not sample.empty then
          local extraEntries = petParts.entries
          if not extraEntries then
            local hp = extraPet.health
            extraEntries = { E.sample == "Server data unavailable" and { id = hp.id, fraction = hp.fraction } or hp }
            petParts.entries = extraEntries
          end
          local hp = extraEntries[1]
          petParts.other = UF.Layout(c, extraEntries, barWidth, petParts.other)
          petParts.otherName = c.showHeader and UF.NameText(c, extraPet.name, hp)
          petParts.otherReadout = c.showHeader and UF.HeaderText(c, hp)
          petParts.otherHeader = (petParts.otherName or petParts.otherReadout) and 22 or 0
          local otherHeight = petParts.otherHeader + petParts.other.height
          if otherHeight > 0 then
            if header + bars.height + foot > 0 then foot = foot + c.gap end
            petParts.otherY = foot
            foot = foot + otherHeight
          end
        end
      end
      local mainHeight = math.max(header + bars.height + foot, side > 0 and icons.h or 0)
      if petParts then
        petParts.commandsY = mainHeight + ((mainHeight + above) > 0 and c.gap or 0)
        if c.showPetCommands then mainHeight = petParts.commandsY + math.ceil(#petCommands / c.petCommandColumns) * 28 end
      end
      local cardH = math.max(mainHeight + 2 * padding + above + below, c.rowHeight or 0) * s
      local row = c.fillDown and (i - 1) % rowCount + 1 or (i - 1) // cols + 1
      local col = c.fillDown and (i - 1) // rowCount or (i - 1) % cols
      local alpha = out and c.rangeBehavior == "fade" and (c.rangeOpacity or 55) / 100 or 1
      if not card then
        local key = "unit.preview." .. (E.savedPreview and "saved." or "draft.") .. frame .. "." .. i
        card = { sample = sample, entries = entries, health = health, status = status, key = key, i = i,
          alpha = alpha, hits = {}, unit = { name = sample.name, status = status, classColor = sample.tint,
            conColor = sample.tint, alpha = alpha } }
        if stock and frame == "Player" and health then
          card.stockHealthId = key .. ".stock-health"
          card.stockHealth = {
            center = health.current and string.format("%s/%s", health.current == 5893 and "5,893" or tostring(health.current), "5,893") or nil,
            right = string.format("%d%%", math.floor(health.fraction * 100)), font = T.font.tiny, noTrail = true,
          }
        end
        if stock and (frame == "Target" or frame == "Player" or frame == "Pet") then
          card.stockPanel = { glow = frame == "Target" and sample.tint or nil }
        elseif alpha < 1 then
          card.faded = setmetatable({}, { __index = c })
        end
        cards[cardCount] = card
      end
      card.headerName, card.headerStatus, card.headerValue = headerName, headerStatus, headerValue
      card.cast, card.bars, card.header, card.badge = castLayout, bars, header, badge
      card.totName, card.aggroTop = totName, aggroTop
      if petParts and not petParts.otherKey then petParts.otherKey = card.key .. ".additional" end
      card.petParts = petParts
      card.icons, card.above, card.side, card.below = icons, above, side, below
      card.h, card.w, card.row, card.col = cardH, cardW, row, col
      rows[row] = math.max(rows[row], cardH)
    end
  end
  group.subgroup = kind == "raid" and c.showSubgroup
  local y = (group.subgroup and 44 or 26) * s
  group.assistY = frame == "Target" and c.showAssistMismatch and y
  if group.assistY then y = y + Assist.height * s end
  for row = 1, rowCount do
    for _, card in ipairs(cards) do
      if card.row == row then
        card.y = y
        card.x = card.col * (cardW + group.gap)
        if c.equal then card.h = rows[row] end
      end
    end
    if rows[row] > 0 then y = y + rows[row] + group.gap end
  end
  group.height = y
  return group
end

local function previewHit(group, card, id, x, y, w, h, bounds)
  local left, top = math.max(x, bounds[1]), math.max(y, bounds[2])
  local right, bottom = math.min(x + w, bounds[3]), math.min(y + h, bounds[4])
  if right <= left or bottom <= top then return false, false end
  ui.SetCursorScreenPos(left, top)
  local hits = card and card.hits or group.hits
  local key = hits[id]
  if not key then
    key = "##uf-preview-" .. group.id .. "-" .. (card and card.i or 0) .. "-" .. id
    hits[id] = key
  end
  local clicked = ui.InvisibleButton(key, right - left, bottom - top, ui.ButtonFlags.EnableNav)
  return clicked, ui.IsItemHovered()
end

local previewIcon = { radius = 3 }
local effectWindows = { Player = "PlayerWindow", Target = "TargetWindow", Pet = "PetInfoWindow" }
local function previewEffects(group, card, x, y, stacksY, s, bounds)
  local c, icons = group.c, card.icons
  if icons.h == 0 then return end
  local fx, fy = x + c.padding * s, y + c.padding * s
  if c.auraPlace == "Below" then fy = y + card.h - (c.padding + icons.h) * s end
  if c.auraPlace == "Right" then fx = x + card.w - (c.padding + icons.w) * s; fy = stacksY end
  if c.auraPlace == "Left" then fy = stacksY end
  for i, icon in ipairs(icons) do
    local ix = fx + ((i - 1) % icons.columns) * (icons.size + icons.gap) * s
    local iy = fy + ((i - 1) // icons.columns) * (icons.size + icons.gap) * s
    local ring = icon.good and C.good or C.bad
    local tex, u0, v0, u1, v1
    if API.windows and API.windows.ChildArt then
      tex, u0, v0, u1, v1 = API.windows.ChildArt(effectWindows[group.id], icon.id, "decal")
      if type(tex) ~= "userdata" then tex = nil end
    end
    local size = icons.size * s
    T.Icon(ix, iy, size, s, tex, u0, v0, u1, v1, ring, previewIcon)
    if not tex then
      local m = size / 2
      ui.DrawCircleFilled(ix + m, iy + m, m * 0.72, ring[1] * 0.36, ring[2] * 0.48, ring[3] * 0.65, 1)
      ui.DrawLine(ix + m * 0.58, iy + m * 1.42, ix + m * 1.46, iy + m * 0.48, ring[1], ring[2], ring[3], 0.93, 1.7 * s)
      ui.DrawCircleFilled(ix + m * 1.35, iy + m * 0.58, 1.7 * s, ring[1], ring[2], ring[3], 1)
    end
    if c.showAuraTimes then
      T.Text(ix + size / 2, iy + size - 11 * s, icon.time, C.text, T.font.tiny, "center")
    end
    if E.mode == "Design" then
      local clicked, hovered = previewHit(group, card, "effect-" .. i, ix, iy, size, size, bounds)
      if clicked then choose(group.id, "Effects") end
      if hovered and c.showAuraTooltips then ui.SetTooltip("Sample " .. (icon.good and "buff" or "detrimental")) end
    end
  end
end

local noTrail = { noTrail = true }
-- The stock Player cast row's options: playerFooter fills in the sample's text.
local stockCast = { font = T.font.tiny, noTrail = true }

local function shortMeter(id, caption, percentage, left, right, y, s, fraction, color)
  T.Text(left, y, caption, C.muted, T.font.tiny)
  T.Text(right, y, percentage, C.text, T.font.tiny, "right")
  T.Bar(id, left, y + 13 * s, right, y + 18 * s, s, fraction, color, noTrail)
end

local function playerFooter(group, card, y, fullX, fullW, s, castDock)
  local c = group.c
  if c.showXp or c.showAA then
    local split = fullX + fullW * 0.63
    if c.showXp then shortMeter("unit.preview.xp", "XP", "73.0%", fullX, c.showAA and split - 4 * s or fullX + fullW, y, s, 0.73, C.xp) end
    if c.showAA then shortMeter("unit.preview.aa", "AA", "24.0%", c.showXp and split + 4 * s or fullX, fullX + fullW, y, s, 0.24, C.aa) end
    y = y + 22 * s
  end
  if card.cast then
    local castH = card.cast.height * s
    if group.stockCast then
      local fraction = card.cast.name and group.castSample.pulsing and 1 or group.castSample.fraction
      stockCast.text, stockCast.right = card.cast.name, card.cast.readout
      T.Bar("unit.preview.stock-cast", fullX, y, fullX + fullW, y + castH, s, fraction, C.cast, stockCast)
    else
      Cast.Draw(castDock, card.cast, fullX, y, s, "unit.preview.attached-cast")
    end
    return fullX, y, fullW, castH
  end
end

local function petFooter(group, card, x, y, bx, by, barW, s, bounds)
  local c, parts = group.c, card.petParts
  local fullX, fullW = x + c.padding * s, card.w - 2 * c.padding * s
  local footerY = by + (card.header + card.bars.height) * s
  if parts.target then
    T.Text(bx, footerY, UF.Fit(card, "petTargetName", parts.target, barW, T.font.tiny, s), C.muted, T.font.tiny)
    if E.mode == "Design" and previewHit(group, card, "petTargetName", bx, footerY, barW, 16 * s, bounds) then
      choose("Pet", "petTarget", "Text slots")
    end
  end
  if parts.otherY then
    footerY = footerY + parts.otherY * s
    local name, readout = parts.otherName, parts.otherReadout
    if name then
      local width = readout and barW * 0.6 or barW
      local tx, align = UF.TextAnchor(c.nameAnchor, bx, width)
      T.Text(tx, footerY, UF.Fit(card, "otherPetName", name, width, T.font.small, s),
        UF.NameColor(c, extraPet) or C.text, T.font.small, align)
    end
    if readout then
      local width = name and barW * 0.4 or barW
      local tx, align = UF.TextAnchor(c.statusAnchor, bx + barW - width, width)
      T.Text(tx, footerY, UF.Fit(card, "otherPetReadout", readout, width, T.font.tiny, s),
        c.textColor, T.font.tiny, align)
    end
    local height = parts.otherHeader + parts.other.height
    UF.Draw(c, parts.other, bx, footerY + parts.otherHeader * s, s, parts.otherKey, extraPet)
    if E.mode == "Design" and previewHit(group, card, "otherPet", bx, footerY, barW, height * s, bounds) then
      choose("Pet", "Frame", "Visibility")
    end
  end
  if not c.showPetCommands then return end
  local cols, cellGap = c.petCommandColumns, 4 * s
  local commandY = y + (c.padding + card.above + parts.commandsY) * s
  local cellWidth = math.max(1, (fullW - (cols - 1) * cellGap) / cols)
  local a = C.inset
  for index, command in ipairs(petCommands) do
    local left = fullX + ((index - 1) % cols) * (cellWidth + cellGap)
    local top = commandY + ((index - 1) // cols) * 28 * s
    ui.DrawRectFilled(left, top, left + cellWidth, top + 24 * s, a[1], a[2], a[3], 0.8, 3 * s)
    local caption = UF.Fit(card, index, command, math.max(1, cellWidth - 4 * s), T.font.tiny, s)
    T.Text(left + cellWidth / 2, top + 4 * s, caption, C.muted, T.font.tiny, "center")
  end
  if E.mode == "Design" and previewHit(group, card, "Commands", fullX, commandY, fullW,
      math.ceil(#petCommands / cols) * 28 * s, bounds) then
    choose("Pet", "Commands")
  end
end

local function previewCard(group, card, x, y, s, bounds, castDock)
  local c, frame, sample = group.c, group.id, card.sample
  local width, pad = card.w, c.padding * s
  local bx = x + pad + (card.badge + (c.auraPlace == "Left" and card.side or 0)) * s
  local by = y + pad + card.above * s
  local barW = width - 2 * pad - (card.badge + card.side) * s
  local selected = not E.savedPreview and E.frame == frame
  local highlight = UF.LowAlert(c, card.health and card.health.fraction) or
    (selected and E.element == "Frame" and C.accent or c.selection and C.selectionColor)
  if frame == "Target" and not group.stock and c.showCon and c.conOutline ~= false then
    highlight = highlight or sample.tint
  end
  local unit = card.unit
  local classColor = T.ClassColor(sample.classId)
  unit.classColor = classColor or sample.tint

  if card.stockPanel then
    T.Panel(x, y, x + width, y + card.h, s, card.stockPanel)
    if highlight then
      ui.DrawRect(x, y, x + width, y + card.h, highlight[1], highlight[2], highlight[3], 0.84, 5 * s, 1)
    end
  else
    group.panel.highlight = highlight
    if card.faded then card.faded.opacity = c.opacity * card.alpha end
    UF.Panel(card.faded or c, x, y, width, card.h, s, group.panel)
  end

  if card.badge > 0 then
    local cx, cy, r = x + pad + 23 * s, by + 27 * s, 21 * s
    ui.DrawCircleFilled(cx, cy, r, C.inset[1], C.inset[2], C.inset[3], 1)
    ui.DrawCircle(cx, cy, r, C.accent[1], C.accent[2], C.accent[3], 0.77, 1.6 * s)
    T.Text(cx, cy - 17 * s, "Lv", C.muted, T.font.tiny, "center")
    T.Text(cx, cy - 3 * s, sample.level, C.text, T.font.normal, "center")
  end

  local endX = bx + math.max(1, barW)
  if card.header > 0 then
    local nameX = bx
    if frame == "Target" and (group.stock or c.showCon) then
      local tint = sample.tint or C.accent
      ui.DrawCircleFilled(bx + 4 * s, by + 7 * s, 3.6 * s, tint[1], tint[2], tint[3], card.alpha)
      nameX = bx + 12 * s
    end
    local name, label = card.headerName, card.headerStatus or card.headerValue
    if frame == "Player" and group.stock then label = nil end
    local font = c.textSize == "Large" and T.font.normal or c.textSize == "Small" and T.font.tiny or T.font.small
    local available = math.max(1, endX - nameX)
    local left = label and available * 0.58 or available
    local rightStart = name and nameX + left or nameX
    local nx, na = UF.TextAnchor(c.nameAnchor, nameX, left)
    local sx, sa = UF.TextAnchor((card.headerStatus or frame == "Pet") and c.statusAnchor or "Right", rightStart, endX - rightStart)
    if name then
      local tint = UF.NameColor(c, unit) or (group.stock and frame == "Target" and sample.tint)
        or (sample.empty and C.muted or C.text)
      T.Text(nx, by, T.Fit(name, left, font), tint, font, na, card.alpha)
    end
    if label then T.Text(sx, by, T.Fit(label, math.max(1, endX - rightStart), T.font.tiny), c.textColor, T.font.tiny, sa, card.alpha) end
    if sample.class and (c.showClass or (frame == "Player" and group.stock)) then
      T.Text(nameX, by + 15 * s, sample.class, classColor or C.muted, T.font.tiny, "left", card.alpha)
    end
  end

  local barsY = by + card.header * s
  local key = card.key
  if frame == "Cast" then Cast.Draw(c, card.bars, bx, barsY, s, key)
  else UF.Draw(c, card.bars, bx, barsY, s, key, unit) end
  if group.stock and frame == "Player" then
    local box = card.bars.rects.health
    if box then
      local hp = card.health
      local left, top, right = bx + box.x * s, barsY + box.y * s, bx + (box.x + box.w) * s
      ui.PushClipRect(left, top, right, top + box.h * s, true)
      T.Bar(card.stockHealthId, left, top, right, top + box.h * s, s, hp.fraction, C.hp, card.stockHealth)
      ui.PopClipRect()
    end
  end
  if E.mode == "Design" then
    for i = #card.bars.rows, 1, -1 do
      local row = card.bars.rows[i]
      local r, id = row.rect, row.entry.id
      local xx, yy, ww, hh = bx + r.x * s, barsY + (r.y + (card.bars.heading or 0)) * s, r.w * s, r.h * s
      local clicked, hovered = previewHit(group, card, id, xx, yy, ww, hh, bounds)
      if clicked then choose(frame, id) end
      if hovered then
        local tooltip = elementLabel(id)
        if id == "totHealth" and row.entry.name then
          tooltip = string.format("%s: %s (%d%%)", tooltip, row.entry.name, math.floor(row.entry.fraction * 100 + 0.5))
        end
        ui.SetTooltip(tooltip)
      end
      if hovered or (selected and E.element == id) then
        ui.DrawRect(xx, yy, xx + ww, yy + hh, C.accent[1], C.accent[2], C.accent[3], 0.83, 2 * s, 1)
      end
      if r.valueX and row.caption then
        local textClick, textHover = previewHit(group, card, id .. "-readout", bx + r.valueX * s, yy, r.valueWidth * s, hh, bounds)
        if textClick then choose(frame, id); E.tab = "Text slots" end
        if textHover then ui.SetTooltip(elementLabel(id) .. " readout") end
      end
    end
  end
  local endY = barsY + card.bars.height * s + 3 * s
  if frame == "Player" then
    local castX, castY, castW, castH = playerFooter(group, card, endY, x + pad, width - 2 * pad, s, castDock)
    if castX and E.mode == "Design" then
      local clicked, hovered = previewHit(group, card, "attached-cast", castX, castY, castW, castH, bounds)
      if clicked then choose("Cast", "cast") end
      if hovered then ui.SetTooltip("Cast") end
    end
  elseif frame == "Target" then
    if card.totName then
      local width = endX - bx
      local label = group.stock and card.totName or "Target of Target: " .. card.totName
      if T.TextSize(label, T.font.tiny) > width then label = "ToT: " .. card.totName end
      label = T.Fit(label, width, T.font.tiny)
      T.Text(bx, endY, label, C.muted, T.font.tiny, "left", card.alpha)
      if E.mode == "Design" then
        local clicked, hovered = previewHit(group, card, "totHealth-name", bx, endY,
          math.min(width, T.TextSize(label, T.font.tiny)), 15 * s, bounds)
        if clicked then choose(frame, "totHealth", "Text slots") end
        if hovered then ui.SetTooltip("Target of Target: " .. card.totName) end
      end
      endY = endY + 16 * s
    end
    if card.aggroTop then
      T.Text(bx, endY, "Top: " .. examples.Party[1].name, C.muted, T.font.tiny, "left", card.alpha)
      T.Text(endX, endY, "93%", C.muted, T.font.tiny, "right", card.alpha)
    end
  elseif frame == "Pet" then
    petFooter(group, card, x, y, bx, by, math.max(1, barW), s, bounds)
  end
  previewEffects(group, card, x, y, by, s, bounds)
end

local function drawPreviewGroup(group, s, bounds, castDock, originX, originY)
  local frame, x, y = group.id, group.x + originX, group.y + originY
  local focus = E.frame == frame
  local a = C.accent
  local title = T.Fit(frameLabel(frame), math.max(1, group.width - 14 * s), T.font.small)
  local clicked, hovered = previewHit(group, nil, "Frame", x, y, group.width, 23 * s, bounds)
  local arranging = E.mode == "Arrange" and not E.savedPreview
  if clicked then choose(frame, "Frame") end
  if arranging and ui.IsItemActive() and ui.IsMouseDown(0) then
    local mx, my = ui.GetMousePos()
    if hovered and not E.drag then
      E.drag = { frame = frame, mouseX = mx, mouseY = my, x = group.c.x or 0, y = group.c.y or 0 }
      choose(frame, "Frame")
    end
    local drag = E.drag
    if drag and drag.frame == frame and ui.IsMouseDragging(0) then
      local grid = group.c.snap and not ui.GetIO().shift and snap.Size() or 1
      local xValue = math.floor((drag.x + (mx - drag.mouseX) / s) / grid + 0.5) * grid
      local yValue = math.floor((drag.y + (my - drag.mouseY) / s) / grid + 0.5) * grid
      UF.EditDraft(frame, "x", xValue)
      UF.EditDraft(frame, "y", yValue)
      E.feedback = nil
    end
  end
  if focus or hovered then
    ui.DrawRectFilled(x, y, x + group.width, y + 23 * s, a[1], a[2], a[3], focus and 0.18 or 0.09, 4 * s)
  end
  T.Text(x + 7 * s, y + 3 * s, title, focus and C.heading or C.muted, T.font.small)
  if hovered and arranging then ui.SetTooltip("Drag to position " .. frameLabel(frame)) end
  if group.c.hidden or group.attached or group.hidden then
    local message = group.attached and "Attached to Player" or "Hidden"
    T.Text(x + 7 * s, y + 26 * s, message, C.faint, T.font.tiny)
    return
  end
  if group.subgroup then T.Text(x + 5 * s, y + 25 * s, "Group 1", C.muted, T.font.tiny) end
  if group.assistY and E.sample ~= "Server data unavailable" then
    local top = y + group.assistY
    Assist.Draw(x, top, group.width, s, "a frost shaman")
    if E.mode == "Design" then
      local clicked, hovered = previewHit(group, nil, "assistMismatch", x, top, group.width, Assist.height * s, bounds)
      if clicked then choose(frame, "Frame", "Visibility") end
      if hovered then ui.SetTooltip("Assist mismatch") end
    end
  end
  for _, card in ipairs(group.cards) do
    previewCard(group, card, x + card.x, y + card.y, s, bounds, castDock)
  end
end

local sidebarFrames = { "Pet", "Cast", "Extended Targets" }
local stackedFrames = { "Pet", "Party", "Cast", "Extended Targets" }
local sceneFrames = { Player = true, Target = true, Pet = true, Party = true, Cast = true, ["Extended Targets"] = true }

local function buildScene(width, s, frames, board, focus)
  local x, y = 0, 0
  local gap, edge = 9 * s, 11 * s
  local pair = width >= 255 * s
  local half = math.max(1, (width - edge * 2 - gap) * (pair and 0.5 or 1) + (pair and 0 or gap))
  local full = math.max(1, width - edge * 2)
  local fit = s * math.max(0.64, math.min(1, half / (252 * s)))
  local config = E.savedPreview and UF.Preview or UF.DraftPreview
  local useDraft = not E.savedPreview
  board = board or { layouts = {}, order = {}, bounds = {}, screenAnchor = { screen = true }, reference = {} }
  local layouts, order = board.layouts, board.order
  local count = 0
  local cast = config("Cast")
  local castSample = E.sample == "Casting" and activeCast or E.sample == "Pulsing song" and pulsingCast or idleCast
  local castDock = cast.dockMode == "Attached" and not cast.hidden and Cast.Visible(cast, castSample) and cast or nil
  local stockCast = castDock and UF.IsStock("Cast", useDraft)
  local function add(frame, space)
    local revision = useDraft and UF.DraftFrameRevision(frame) or nil
    local group = layouts[frame]
    if not group or group.space ~= space or group.revision ~= revision then
      group = previewGroup(frame, config(frame), space, fit, UF.IsStock(frame, useDraft), castDock, castSample, group)
      group.space, group.revision = space, revision
    end
    group.stockCast, group.castSample = stockCast, castSample
    layouts[frame] = group
    count = count + 1
    order[count] = group
    return group
  end
  local function line(frames, top)
    local rowGap = #frames > 1 and gap or 0
    local slot = (full - rowGap) / #frames
    local bottom = top
    for col, frame in ipairs(frames) do
      local group = add(frame, slot)
      group.nominalX = x + edge + (col - 1) * (slot + rowGap)
      group.nominalY = top
      bottom = math.max(bottom, top + group.height)
    end
    return bottom + gap
  end
  local function two(a, b, top)
    if pair then return line({ a, b }, top) end
    return line({ b }, line({ a }, top))
  end
  local nextY = y + edge
  if focus then
    nextY = line({ focus }, nextY)
  else
    nextY = two("Player", "Target", nextY)
    if pair and config("Party").columns >= 4 then
      nextY = line({ "Party" }, nextY)
      nextY = two("Cast", "Extended Targets", nextY)
      nextY = line({ "Pet" }, nextY)
    elseif pair then
      local party = add("Party", half)
      party.nominalX, party.nominalY = x + edge, nextY
      local sidebarY = nextY
      for _, frame in ipairs(sidebarFrames) do
        local group = add(frame, half)
        group.nominalX, group.nominalY = x + edge + half + gap, sidebarY
        sidebarY = sidebarY + group.height + gap
      end
      nextY = math.max(nextY + party.height + gap, sidebarY)
    else
      for _, frame in ipairs(stackedFrames) do nextY = line({ frame }, nextY) end
    end
    for _, id in ipairs(frames) do
      if not sceneFrames[id] then nextY = line({ id }, nextY) end
    end
  end
  local height = nextY - y + edge - gap
  board.fit, board.height, board.castDock = fit, height, castDock
  local anchor = board.screenAnchor
  anchor.x, anchor.y, anchor.w, anchor.h = x + edge, y + edge, full, height - 2 * edge
  board.positionRevision = nil
  return board
end

-- A move changes the positions of the frame and any frames anchored to it. Their card geometry is unchanged.
local function position(board, group)
  if group.x then return end
  if group.visiting then
    group.x, group.y = group.nominalX, group.nominalY
    return
  end
  group.visiting = true
  local c, fit = group.c, board.fit
  local link = board.layouts[c.attach]
  local ref = board.screenAnchor
  if link and link ~= group then
    position(board, link)
    ref = board.reference
    ref.x, ref.y, ref.w, ref.h, ref.screen = link.x, link.y + 19 * fit, link.width, link.height - 19 * fit, false
  elseif not link and c.anchor == "Default layout" then
    ref = board.reference
    ref.x, ref.y, ref.w, ref.h, ref.screen = group.nominalX, group.nominalY, group.width, group.height, true
  end
  group.x, group.y = UF.AnchorPosition(c, group.width, group.height, fit, ref)
  group.x = math.max(1, math.min(board.width - 24 * fit, group.x))
  group.y = math.max(1, math.min(board.height - 24 * fit, group.y))
  group.visiting = nil
end

local previewScene
local function scene(s, frames, focus)
  local width = math.max(1, (ui.GetContentRegionAvail()))
  local x, y = ui.GetCursorScreenPos()
  if focus and previews and previews[focus] then
    local _, height = ui.GetContentRegionAvail()
    local context = { frame = focus, serial = UF.DraftSerial(), sample = E.sample, saved = E.savedPreview == true,
      x = x, y = y, width = width, height = math.max(100 * s, height), scale = s,
      settings = UF.AddonSettings(focus, E.savedPreview) }
    local drawn = API.extensions.DrawSection(settingsWindow, "addon.preview", "after", context)
    if drawn == 1 then return end
  end
  local revision = UF.PreviewRevision()
  local geometryRevision = not E.savedPreview and UF.DraftGeometryRevision() or nil
  local board = previewScene
  if board and board.focus ~= focus then ui.SetScrollY(0) end
  local compatible = board and board.width == width and board.scale == s and board.revision == revision
      and board.sample == E.sample and board.showSaved == E.savedPreview and board.focus == focus
  if not compatible or board.geometryRevision ~= geometryRevision then
    board = buildScene(width, s, frames, compatible and board or nil, focus)
    board.width, board.scale, board.revision = width, s, revision
    board.geometryRevision = geometryRevision
    board.sample, board.showSaved = E.sample, E.savedPreview
    board.focus = focus
    previewScene = board
  end
  local positionRevision = UF.PreviewPositionRevision(not E.savedPreview)
  if board.positionRevision ~= positionRevision then
    if focus then
      local group = board.layouts[focus]
      group.x, group.y = group.nominalX, group.nominalY
    else
      for _, group in ipairs(board.order) do group.x, group.y = nil, nil end
      for _, group in ipairs(board.order) do position(board, group) end
    end
    board.positionRevision = positionRevision
  end
  local height, fit = board.height, board.fit
  local inset, ink = C.inset, C.ink
  ui.DrawRectFilled(x, y, x + width, y + height, inset[1], inset[2], inset[3], 0.72, 6 * s)
  ui.DrawRect(x, y, x + width, y + height, ink[1], ink[2], ink[3], 0.13, 6 * s, 1)
  local step = E.mode == "Arrange" and snap.Size() * fit or 22 * s
  for gx = x + step, x + width - 1, step do
    ui.DrawLine(gx, y + 1, gx, y + height - 1, ink[1], ink[2], ink[3], 0.045, 1)
  end
  for gy = y + step, y + height - 1, step do
    ui.DrawLine(x + 1, gy, x + width - 1, gy, ink[1], ink[2], ink[3], 0.045, 1)
  end
  local bounds = board.bounds
  bounds[1], bounds[2], bounds[3], bounds[4] = x + 1, y + 1, x + width - 1, y + height - 1
  ui.PushClipRect(bounds[1], bounds[2], bounds[3], bounds[4], true)
  for _, group in ipairs(board.order) do drawPreviewGroup(group, fit, bounds, board.castDock, x, y) end
  ui.PopClipRect()
  ui.SetCursorScreenPos(x, y)
  ui.Dummy(width, height)
end

local function raidSampleLabel(state)
  return state == "Full party" and "Raid sample" or state
end

local function preview(s, frames, previewHeight)
  local Cw = ui.GetContentRegionAvail()
  local focus = E.mode == "Design" and addonSettings(E.frame) == designSection and E.frame or nil
  ui.Text(focus and "Frame preview" or "HUD preview")
  local width = math.min(190 * s, Cw)
  if Cw >= 292 * s then ui.SameLine(Cw - width) end
  ui.SetNextItemWidth(width)
  E.sample = combo("##uf-preview-state", E.sample, states, focus and UF.Kind(focus) == "raid" and raidSampleLabel or nil)
  if ui.IsItemHovered() then ui.SetTooltip("Preview sample") end
  local caption = E.savedPreview and "Show draft" or "Show saved layout"
  if ui.Button(caption .. "###uf-compare") then
    E.savedPreview, E.drag = not E.savedPreview, nil
  end
  ui.SameLine()
  ui.TextDisabled(E.savedPreview and "Saved layout" or "Draft")
  if E.sample == "Server data unavailable" then ui.TextWrapped("Exact server values use the configured fallback.") end
  panel("##uf-board-scroll", 0, previewHeight or 0, scene, false, s, frames, focus)
end

local function frameTree(frames, s, wide)
  ui.Text("Frames")
  ui.Separator()
  if not wide then
    local frame = buttonRow(frames, E.frame, "uf-frame-", s, frameLabel)
    if frame then chooseFrame(frame) end
    return
  end
  local a = C.accent
  for index, frame in ipairs(frames) do
    if index == #UF.frames + 1 then ui.Spacing(); ui.SeparatorText("Add-ons") end
    local x, y = ui.GetCursorScreenPos()
    local width = math.max(1, ui.GetContentRegionAvail())
    local h = 43 * s
    local label = frameLabel(frame)
    if ui.InvisibleButton("##uf-frame-" .. frame, width, h, ui.ButtonFlags.EnableNav) then
      chooseFrame(frame)
    end
    local focus = E.frame == frame
    local hover = ui.IsItemHovered()
    if focus or hover then
      ui.DrawRectFilled(x, y, x + width, y + h, a[1], a[2], a[3], focus and 0.18 or 0.09, 4 * s)
    end
    if focus then
      ui.DrawRectFilled(x, y + 5 * s, x + 2 * s, y + h - 5 * s, a[1], a[2], a[3], 0.88, 1)
    end
    T.Text(x + 8 * s, y + 5 * s, T.Fit(label, width - 16 * s, T.font.small), focus and C.heading or C.text, T.font.small)
    local preset = UF.DraftStyle(frame)
    T.Text(x + 8 * s, y + 22 * s, T.Fit(preset, width - 16 * s, T.font.tiny), C.muted, T.font.tiny)
    if hover then ui.SetTooltip(label .. " / " .. preset) end
  end
end

local function searchMatch(terms, label)
  for _, term in ipairs(terms) do
    if not label:find(term, 1, true) then return false end
  end
  return true
end

local function searchCatalog(frames)
  local catalog = {}
  local function add(frame, category, element)
    local rows = UF.Fields(frame, category, element) or empty
    for _, row in ipairs(rows) do
      local component = element or (category == "Extras" and extraElement(frame, row.key) or "Frame")
      local name = frameLabel(frame) .. " / " .. elementLabel(component) .. " / " .. row.label
      catalog[#catalog + 1] = { frame = frame, category = category, element = element, component = component,
        row = row, name = name, lower = name:lower(), id = "hit-" .. frame .. "-" .. (element or category) .. "-" .. row.key }
    end
  end
  for _, frame in ipairs(frames) do
    for _, id in ipairs(UF.resources[frame]) do add(frame, "Bars", id) end
    for _, category in ipairs(searchCategories) do add(frame, category) end
  end
  return catalog
end

local catalog, searchFrames, searchQuery
local searchMatches, searchTerms = {}, {}
local function matchingSettings(frames, query)
  if searchFrames ~= frames then
    catalog, searchFrames, searchQuery = searchCatalog(frames), frames, nil
  end
  if searchQuery == query then return searchMatches end
  local termCount = 0
  for term in query:gmatch("%S+") do
    termCount = termCount + 1
    searchTerms[termCount] = term
  end
  for i = #searchTerms, termCount + 1, -1 do searchTerms[i] = nil end
  local count = 0
  for _, hit in ipairs(catalog) do
    if searchMatch(searchTerms, hit.lower) then
      count = count + 1
      searchMatches[count] = hit
    end
  end
  for i = #searchMatches, count + 1, -1 do searchMatches[i] = nil end
  searchQuery = query
  return searchMatches
end

local function searchResults(frames, query, s)
  ui.SeparatorText("Matching settings")
  local matches = matchingSettings(frames, query)
  for _, hit in ipairs(matches) do
    local frame, category, component, row = hit.frame, hit.category, hit.component, hit.row
    ui.PushID(hit.id)
    ui.TextWrapped(hit.name)
    if ui.Button("Go to setting") then
      local tab = category
      if category == "Position" then E.mode, tab = "Arrange", "Layout"
      else
        E.mode = "Design"
        if category == "Bars" then tab = barTab[row.key] or "Appearance" end
        if category == "Appearance" and textFields[row.key] then tab = "Text slots" end
        if category == "Extras" then tab = extraTab(row, component) end
        if category == "Shared" then
          component = UF.resources[frame][1] or "Frame"
          tab = row.key == "order" and "Layout" or row.key == "valueColumnWidth" and "Text slots" or "Appearance"
        end
      end
      choose(frame, component, tab)
      E.search = ""
    end
    local before = E.frame
    E.frame = frame
    field(row, hit.element, s)
    E.frame = before
    ui.PopID()
    if E.search == "" then return end
  end
  if #matches == 0 then ui.TextDisabled("No matching settings.") end
end

local function inspector(frames, query, s)
  ui.Text(frameLabel(E.frame))
  ui.Separator()
  if query ~= "" then searchResults(frames, query, s)
  elseif E.mode == "Arrange" then arrange(s)
  elseif E.mode == "Presets & Copy" then presets(frames, s)
  else design(s) end
end

local function stacked(frames, query, s, height)
  frameTree(frames, s, false)
  ui.Separator()
  if query ~= "" then inspector(frames, query, s); ui.Separator() end
  preview(s, frames, math.max(120 * s, math.min(height * 0.61, 300 * s)))
  if query == "" then ui.Separator(); inspector(frames, query, s) end
end

local rawSearch, normalizedSearch
-- Open the requested frame's Design inspector or dedicated settings view. A repeated request for what is
-- already shown does not retake focus.
local function honour(requested, arrangeRequested)
  local opened = not E.open
  UF.Open()
  UF.Frames()
  if not UF.IsAddon(requested) then return opened end
  local section = addonSettings(requested)
  local inline = section == designSection
  local mode = arrangeRequested and "Arrange" or inline and modes[1] or section == settingsSection and addonMode or E.mode
  if E.frame == requested and E.mode == mode and
      (not inline or (E.element == "Frame" and E.tab == tabs[1] and E.search == "")) then return opened end
  choose(requested, inline and "Frame" or UF.resources[requested][1] or "Frame")
  E.mode, E.search, E.drag = mode, "", nil
  return true
end

local function draw(s)
  local frames = UF.Frames()
  refreshSections(frames)
  if not UF.Kind(E.frame) then choose("Party", "health") end
  local section, addon = addonSettings(E.frame)
  local dedicated = section == settingsSection
  if E.mode == addonMode and not dedicated then E.mode = nil end
  E.mode = E.mode or modes[1]
  E.sample = E.sample or states[1]
  E.element = E.element or UF.resources[E.frame][1] or "Frame"
  E.tab = E.tab or tabs[1]
  E.preset = E.preset or UF.DraftPreset(E.frame)
  if E.drag and not ui.IsMouseDown(0) then E.drag = nil end

  local width = ui.GetContentRegionAvail()
  if E.mode ~= addonMode then
    ui.SetNextItemWidth(math.min(290 * s, width))
    E.search = ui.InputTextWithHint("##unit-frame-search", "Find a setting...", E.search or "", 81)
  end
  local mode = buttonRow(dedicated and addonModes or modes, E.mode, "uf-view-", s)
  if mode and mode ~= E.mode then
    E.mode, E.search, E.drag = mode, "", nil
    if mode == "Presets & Copy" then E.preset = UF.DraftPreset(E.frame) end
  end
  ui.Separator()

  if E.mode == addonMode then
    ui.Text(frameLabel(E.frame))
    if API.extensions.DrawSection(settingsWindow, settingsSection, "after", addon) == 0 then addonStale() end
    return
  end

  local _, remaining = ui.GetContentRegionAvail()
  local height = math.max(65 * s, remaining - 42 * s)
  if rawSearch ~= E.search then rawSearch, normalizedSearch = E.search, E.search:lower():match("^%s*(.-)%s*$") end
  local query = normalizedSearch
  if width >= 795 * s then
    local navWidth, inspectorWidth = 157 * s, math.min(345 * s, width * 0.31)
    local gap = 7 * s
    local previewWidth = width - navWidth - inspectorWidth - 2 * gap
    panel("##uf-frame-tree", navWidth, height, frameTree, true, frames, s, true)
    ui.SameLine(0, gap)
    panel("##uf-preview-pane", previewWidth, height, preview, true, s, frames)
    ui.SameLine(0, gap)
    panel("##uf-inspector", 0, height, inspector, true, frames, query, s)
  else
    panel("##uf-stacked", 0, height, stacked, true, frames, query, s, height)
  end

  ui.Separator()
  local changes = UF.DraftChanges()
  for _, ctx in ipairs(drafts or empty) do
    local changed, reason = request(ctx, "status")
    if changed and not ctx.changed then E.feedback = nil end
    if reason and reason ~= "" then E.feedback = reason end
    ctx.changed = changed
    if changed then changes = changes + 1 end
  end
  local status = E.feedback or (changes == 0 and "Draft matches saved layout" or
    (changes == 1 and "1 frame has draft changes" or tostring(changes) .. " frames have draft changes"))
  if width > 574 * s then
    ui.TextDisabled(status)
    ui.SameLine(width - 226 * s)
  end
  ui.BeginDisabled(changes == 0)
  if ui.Button("Discard draft###uf-discard", 104 * s, 27 * s) then
    for _, ctx in ipairs(drafts or empty) do request(ctx, "discard") end
    UF.DiscardDraft()
    E.feedback, E.savedPreview, E.preset = "Draft discarded", false, UF.DraftPreset(E.frame)
  end
  ui.SameLine(0, 7 * s)
  if selectedButton("Apply draft###uf-apply", changes > 0, 104 * s, 27 * s) then
    local ok, reason = UF.ApplyDraft(saveDrafts)
    E.feedback, E.savedPreview = ok and "Draft applied" or reason, false
  end
  ui.EndDisabled()
  if width <= 574 * s then
    ui.SameLine(0, 8 * s)
    local short = T.Fit(status, math.max(1, ui.GetContentRegionAvail()), T.font.tiny)
    ui.TextDisabled(short)
    if short ~= status and ui.IsItemHovered() then ui.SetTooltip(status) end
  end
end

ui.window("Unit Frame Manager", function()
  -- An add-on's open request (ui.managed_frame_open) is taken only once the manager can show it: one made before a
  -- character is in the world waits in the host until then.
  if not API.session.InGame() then return end
  -- Consume the EQ menu's open request; the editor owns its draft and close state.
  local focus = API.windows.Shown(menuWindow)
  if focus then
    API.windows.Show(menuWindow, false)
    UF.Open()
  end
  local requested, arrangeRequested
  if ui.managed_frame_take_open then requested, arrangeRequested = ui.managed_frame_take_open() end
  -- Focus only when the request opens the manager or changes what it shows: an add-on that repeats its request
  -- each frame must not keep taking focus from the window the player is using.
  if requested and honour(requested, arrangeRequested) then focus = true end
  if not E.open then return end
  local io = ui.GetIO()
  local s = io.uiScale or 1
  local width, height = math.max(180, io.width - 24), math.max(180, io.height - 24)
  local w, h = math.min(1160 * s, width), math.min(800 * s, height)
  ui.SetNextWindowPos(math.max(0, (io.width - w) / 2), math.max(0, (io.height - h) / 2), ui.Cond.FirstUseEver)
  ui.SetNextWindowSize(w, h, ui.Cond.FirstUseEver)
  ui.SetNextWindowSizeConstraints(math.min(390 * s, width), math.min(420 * s, height), width, height)
  if focus then ui.SetNextWindowFocus() end
  style.Push()
  local visible, open = ui.Begin("Unit Frame Manager##hailstone", true, ui.WindowFlags.NoCollapse)
  local ok, err = true, nil
  if visible then ok, err = pcall(draw, s) end
  ui.End()
  style.Pop()
  E.open = open
  if not open then E.drag, E.savedPreview, E.feedback = nil, false, nil end
  if not ok then error(err, 0) end
end, true)
