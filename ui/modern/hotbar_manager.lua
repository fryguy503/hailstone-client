local API = hs.UI
local State = dofile("lib/hotbar_manager_state.lua")
local Fade = dofile("lib/idle_fade.lua")
local Layout = dofile("lib/hotbar_layout.lua")
local Tiles = dofile("lib/hotbar_tiles.lua")
local Bindings = dofile("lib/hotbar_manager_bindings.lua")
local Actions = dofile("lib/hotbar_manager_actions.lua")
local WindowSettings = dofile("lib/managed_action_windows.lua")
local SpellSettings = dofile("lib/spell_bar_settings.lua")
local SpellEditor = dofile("lib/spell_bar_editor.lua")
local Discipline = dofile("lib/discipline_window.lua")
local ActionsWindow = dofile("lib/actions_window.lua")
local hud = dofile("lib/hud.lua")
local style = dofile("lib/style.lua")
local T = dofile("lib/theme.lua")
local C = T.color

local WINDOW = "HotbarManagerWindow"
local POSITION = "hud.pos." .. WINDOW
local tabs = { "General Settings", "Visibility", "Paging", "Alignment", "Text Style" }
local kinds = State.textKinds
local tab, section, textKind = 1, "bar", kinds[1]
local status, profileName, selectedProfile = "", "", nil
local closing, opened, testOpened = false, false, false
local offsets, placementInputs = {}, {}
local pages = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "10" }
local optionalPages = { "None", table.unpack(pages) }
local gridSizes = { "4 px", "8 px", "16 px" }
local gridSteps = { 4, 8, 16 }
local simulationKeys, simulationLabels = { "combat", "pet", "target" }, { "Combat", "Pet", "Target" }
local previewState, previewGeometry, placementRect = {}, {}, {}
local previewedPage
local profileNames, profileOptions = nil, { "Modern default" }
local lastSeen = {}
local titleDrag, spellOwner
local barNames = {}
for i = 1, 10 do barNames[i] = "Hotbar " .. i end
local managedEditors = {
  discipline = { window = "CombatAbilityWnd", title = "Discipline Window", preview = Discipline.Preview },
  actions = { window = "ActionsWindow", title = "Actions", preview = ActionsWindow.Preview },
}
local windowGridLabels, windowGrids = { "Auto", "4 x 2", "2 x 4", "8 x 1" }, { 0, 4, 2, 8 }
local windowThemeLabels, windowThemes = { "Use Modern palette" }, { "" }
for _, palette in ipairs(T.palettes.list) do
  windowThemeLabels[#windowThemeLabels + 1] = palette.name
  windowThemes[#windowThemes + 1] = palette.id
end

local function rect(x, y, w, h, color, radius)
  ui.DrawRectFilled(x, y, x + w, y + h, color[1], color[2], color[3], color[4] or 1, radius or 0)
end

local function line(x, y, x1, y1)
  ui.DrawLine(x, y, x1, y1, C.separator[1], C.separator[2], C.separator[3], C.separator[4] or 1, 1)
end

local function button(label, width, height, primary)
  if primary then
    ui.PushStyleColor(ui.Col.Button, C.accent[1], C.accent[2], C.accent[3], 0.21)
    ui.PushStyleColor(ui.Col.Border, C.accent[1], C.accent[2], C.accent[3], 0.50)
  else
    ui.PushStyleColor(ui.Col.Border, C.frameBorder[1], C.frameBorder[2], C.frameBorder[3], 0.58)
  end
  ui.PushStyleVar(ui.StyleVar.FrameBorderSize, 1)
  local clicked = ui.Button(label, width, height)
  ui.PopStyleVar()
  ui.PopStyleColor(primary and 2 or 1)
  return clicked
end

local function toggle(label, key, object, update)
  local value, changed = ui.Checkbox(label, object[key])
  if changed then update(key, value) end
end

local function choose(label, selected, values, width)
  ui.SetNextItemWidth(width or -1)
  local result
  if ui.BeginCombo("##" .. label, values[selected] or "Choose a layout") then
    for i, item in ipairs(values) do
      if ui.Selectable(item .. "##" .. label .. i, i == selected) then result = i end
    end
    ui.EndCombo()
  end
  return result
end

local function indexOf(values, value)
  for i, item in ipairs(values) do if item == value then return i end end
end

local function update(key, value) State.update(State.selected, key, value) end

local function columnTitle(title)
  ui.TextColored(C.heading[1], C.heading[2], C.heading[3], 1, title)
  ui.Separator()
end

local function fieldLabel(label, width, s)
  ui.Text(label)
  ui.SameLine(math.min(width * 0.50, math.max(76 * s, width - 92 * s)), 0)
end

local function slider(label, key, object, min, max, suffix, width, s, change, auto)
  fieldLabel(label, width, s)
  local value = object[key]
  if auto and value == 0 then value = min end
  local seconds = suffix == " ms"
  ui.SetNextItemWidth(math.max(26 * s, ui.GetContentRegionAvail() - (seconds and 58 or 43) * s))
  ui.PushStyleColor(ui.Col.FrameBg, 0, 0, 0, 0)
  ui.PushStyleColor(ui.Col.FrameBgHovered, 0, 0, 0, 0)
  ui.PushStyleColor(ui.Col.FrameBgActive, 0, 0, 0, 0)
  ui.PushStyleColor(ui.Col.SliderGrab, 0, 0, 0, 0)
  ui.PushStyleColor(ui.Col.SliderGrabActive, 0, 0, 0, 0)
  local nextValue, changed = ui.SliderInt("##" .. key, value, min, max, "")
  if changed and seconds then
    local step = key == "fadeDelay" and 100 or 50
    nextValue = math.floor(nextValue / step + 0.5) * step
  end
  ui.PopStyleColor(5)
  local x, y, right, bottom = ui.GetItemRect(true)
  local left = x + 6 * s
  right = right - 6 * s
  local middle = (y + bottom) / 2
  local fraction = max > min and (nextValue - min) / (max - min) or 0
  local marker = left + (right - left) * math.max(0, math.min(1, fraction))
  local alpha = ui.GetStyleAlpha()
  ui.DrawRectFilled(left, middle - 3 * s, right, middle + 3 * s, C.frameHover[1], C.frameHover[2], C.frameHover[3], alpha, 3 * s)
  if marker > left then
    ui.DrawRectFilled(left, middle - 3 * s, marker, middle + 3 * s, C.accent[1], C.accent[2], C.accent[3], 0.85 * alpha, 3 * s)
  end
  ui.DrawCircleFilled(marker, middle, 6 * s, C.accent[1], C.accent[2], C.accent[3], alpha)
  ui.SameLine()
  local automatic = auto and nextValue == min
  ui.Text(automatic and "Auto" or seconds and string.format("%g s", nextValue / 1000) or (tostring(nextValue) .. (suffix or "")))
  if changed then (change or update)(key, automatic and 0 or nextValue) end
end

local function option(label, key, object, values, width, s, change)
  fieldLabel(label, width, s)
  local result = choose(key, indexOf(values, object[key]), values)
  if result then (change or update)(key, values[result]) end
end

local allBarModes = { "Use UI global", "Custom", "Off" }
local function fadeSettings(values, width, s, change, scope)
  local all = scope == "all"
  columnTitle(all and "All hotbars" or "Idle fading")
  fieldLabel(all and "Idle fading" or "Source", width, s)
  local picked = choose("fadeMode", indexOf(Fade.modes, values.fadeMode), all and allBarModes or Fade.modes)
  if picked then change("fadeMode", Fade.modes[picked]) end
  if all then
    ui.BeginDisabled(values.fadeMode == "Off")
    toggle("Fade numbered bars together", "fadeTogether", values, change)
    if ui.IsItemHovered() then
      ui.SetTooltip("Bars set to Use global share hover and content changes.\nCustom, Off and window-menu Fades stay independent.")
    end
    ui.EndDisabled()
  end
  if values.fadeMode == "Off" then return end
  if values.fadeMode == "Use global" then
    if values.legacyFade or (scope == "bar" and ui.GetSetting("hud.fades." .. State.window(State.selected)) == "1") then
      ui.TextWrapped("Following Fades in the window menu.")
    elseif scope == "bar" then
      ui.TextWrapped("Following all hotbars. Edit Global settings to change the default.")
    else
      ui.TextWrapped("Following UI global. Edit Idle fading in Options > Interface.")
    end
    return
  end
  toggle("Show on hover", "fadeHover", values, change)
  toggle("Show on change", "fadeChange", values, change)
  if ui.IsItemHovered() then ui.SetTooltip("Show when the contents change. Timers and counts are ignored.") end
  slider("Idle opacity", "fadeOpacity", values, 0, 100, "%", width, s, change)
  slider("Stay visible", "fadeDelay", values, 0, 30000, " ms", width, s, change)
  slider("Fade duration", "fadeDuration", values, 0, 3000, " ms", width, s, change)
end

local function keepVisible(values, change)
  if values.fadeMode ~= "Custom" then return end
  columnTitle("Keep visible while")
  toggle("In combat", "fadeCombat", values, change)
  toggle("Have a target", "fadeTarget", values, change)
  toggle("Have a pet", "fadePet", values, change)
end

local function fadeEditor(values, width, s, change)
  local wide = width >= 475 * s
  local columnWidth = wide and (width - 12 * s) / 2 or width
  if ui.BeginChild("##idle-fade", columnWidth, 0, false) then
    fadeSettings(values, columnWidth, s, change)
    if not wide then keepVisible(values, change) end
  end
  ui.EndChild()
  if wide then
    ui.SameLine(0, 12 * s)
    if ui.BeginChild("##keep-visible", columnWidth, 0, false) then keepVisible(values, change) end
    ui.EndChild()
  end
end

local spellControls = {
  button = button, toggle = toggle, slider = slider, option = option, fieldLabel = fieldLabel, choose = choose,
  scale = hud.WindowScale, fadeEditor = fadeEditor,
}

local function pageOption(label, key, value, optional, width, s, change)
  fieldLabel(label, width, s)
  local selected = choose(key, optional and value + 1 or value, optional and optionalPages or pages)
  if selected then (change or update)(key, optional and selected - 1 or selected) end
end

local function previewContext()
  local live = Layout.context()
  for _, key in ipairs(simulationKeys) do
    local test = State.simulation[key]
    if test == nil then previewState[key] = live[key] == true else previewState[key] = test end
  end
  return previewState
end

local function setPreviewPage(_, value) State.previewPages[State.selected] = (value - 1) % 10 + 1 end
local function stepPreviewPage(delta) setPreviewPage(nil, previewedPage + delta) end
local function changeText(key, value) State.setText(State.selected, textKind, key, value) end
local function leaveBindings() State.mode = "manager" end

local function offset(label, key, bar, width, s)
  fieldLabel(label, width, s)
  ui.SetNextItemWidth(-1)
  local storage = State.selected .. key
  local field = offsets[storage] or tostring(math.floor(bar[key] * 100 + 0.5) / 100):gsub("%.0$", "")
  local changed
  field, changed = ui.InputText("##offset" .. storage, field, 8, ui.InputTextFlags.CharsDecimal)
  if changed then offsets[storage] = field end
  if ui.IsItemDeactivatedAfterEdit() or (ui.IsItemActive() and ui.IsKeyPressed(ui.Key.Enter)) then
    local value = tonumber(field)
    if value and offsets[storage] then
      update(key, math.max(-32000, math.min(32000, value)))
    end
    offsets[storage] = nil
  end
end

local function reposition(axis, bar)
  local anchor, x, y = bar.anchor, bar.x, bar.y
  if anchor == 0 then
    local px, py = Layout.getPosition(State.selected)
    local scale = ui.GetIO().uiScale or 1
    anchor = 1
    x = math.floor((px or x) / scale - 7.5)
    y = math.floor((py or y) / scale - 7.5)
  end
  if axis == "x" then anchor, x = (anchor - 1) // 3 * 3 + 2, 0
  else anchor, y = (anchor - 1) % 3 + 4, 0 end
  State.setPosition(State.selected, anchor, x, y)
end

local function firstColumn(bar, width, s, context)
  if tab == 1 then
    columnTitle("Bar style & layout")
    ui.BeginDisabled(State.hardLocked(State.selected))
    slider("Button scale", "scale", bar, 40, 175, "%", width, s)
    slider("Button spacing", "gap", bar, 0, 16, " px", width, s)
    slider("Visible buttons", "count", bar, 1, 12, nil, width, s)
    slider("Rows", "rows", bar, 1, bar.count, nil, width, s)
    ui.EndDisabled()
    slider("Opacity", "opacity", bar, 10, 100, "%", width, s)
    toggle("Show empty slots", "grid", bar, update)
  elseif tab == 2 then
    columnTitle("Show bar")
    option("Show when", "showIn", bar, State.visibility, width, s)
    option("Target", "targetRule", bar, State.targets, width, s)
    toggle("Click-through", "clickThrough", bar, update)
    toggle("Show tooltips", "tooltip", bar, update)
    keepVisible(bar, update)
    ui.TextWrapped("Visibility and mouse settings leave keyboard bindings active.")
  elseif tab == 3 then
    columnTitle("Base page")
    pageOption("Starting page", "defaultPage", bar.defaultPage, false, width, s)
    local page = State.previewBasePage(State.selected, bar)
    pageOption("Preview page", "previewPage", page, false, width, s, setPreviewPage)
    ui.TextWrapped("Manual page changes set the base page. Temporary overrides restore it when the condition ends.")
    local effective = State.previewPage(State.selected, context)
    if effective ~= page then ui.TextDisabled("Temporary override: page " .. effective) end
  elseif tab == 4 then
    columnTitle("Screen anchor")
    local hardLock = State.hardLocked(State.selected)
    local locked = State.positionLocked(State.selected)
    ui.BeginDisabled(locked)
    for i, label in ipairs(State.anchors) do
      if i % 3 ~= 1 then ui.SameLine() end
      if button(label, math.max(1, (width - 16 * s) / 3), 23 * s, bar.anchor == i) then
        State.setPosition(State.selected, i, bar.anchor > 0 and bar.x or 0, bar.anchor > 0 and bar.y or 0)
      end
    end
    offset("Horizontal offset", "x", bar, width, s)
    offset("Vertical offset", "y", bar, width, s)
    ui.EndDisabled()
    if locked then ui.TextWrapped(hardLock and "Unlock this bar’s layout in its frame menu." or "Unlock positions to edit the anchor and offsets.") end
  else
    columnTitle("Text style")
    fieldLabel("Style applies to", width, s)
    local picked = choose("textKind", indexOf(kinds, textKind), kinds)
    if picked then textKind = kinds[picked] end
    local text = bar.textStyles[textKind]
    slider("Text size", "textSize", text, 8, 16, " px", width, s, changeText)
    option("Text position", "textAnchor", text, State.textCorners, width, s, changeText)
    fieldLabel("Text color", width, s)
    local r, g, b = text.textColor:match("^#(%x%x)(%x%x)(%x%x)$")
    if r then
      ui.SetNextItemWidth(-1)
      local nr, ng, nb, changed = ui.ColorEdit3("##text-color", tonumber(r, 16) / 255, tonumber(g, 16) / 255, tonumber(b, 16) / 255)
      if changed then
        changeText("textColor", ("#%02x%02x%02x"):format(math.floor(nr * 255 + 0.5), math.floor(ng * 255 + 0.5), math.floor(nb * 255 + 0.5)))
      end
    end
    toggle("Text outline", "outline", text, changeText)
  end
end

local function secondColumn(bar, width, s)
  if tab == 1 then
    columnTitle("Button appearance")
    toggle("Show key labels", "keys", bar, update)
    toggle("Show action names", "actionText", bar, update)
    toggle("Show stack counts", "counts", bar, update)
    toggle("Show slot borders", "borders", bar, update)
    toggle("Show slot backgrounds", "slotBackground", bar, update)
    ui.BeginDisabled(State.hardLocked(State.selected))
    toggle("Show page arrows", "spinner", bar, update)
    ui.EndDisabled()
    toggle("Show bar frame", "frame", bar, update)
  elseif tab == 2 then
    fadeSettings(bar, width, s, update, "bar")
  elseif tab == 3 then
    columnTitle("Temporary overrides")
    pageOption("Shift held", "shiftPage", bar.shiftPage, true, width, s)
    pageOption("Ctrl held", "ctrlPage", bar.ctrlPage, true, width, s)
    pageOption("Alt held", "altPage", bar.altPage, true, width, s)
    pageOption("In combat", "combatPage", bar.combatPage, true, width, s)
    pageOption("Pet present", "petPage", bar.petPage, true, width, s)
    ui.TextDisabled("Rules apply in the order shown.")
  elseif tab == 4 then
    columnTitle("Placement")
    local globals = State.settings()
    toggle("Snap to grid", "snap", globals, State.setGlobal)
    local hardLock = State.hardLocked(State.selected)
    ui.BeginDisabled(hardLock)
    toggle("Reverse button order", "flipSlots", bar, update)
    toggle("Reverse row growth", "flipRows", bar, update)
    ui.EndDisabled()
    ui.BeginDisabled(State.positionLocked(State.selected))
    if button("Center horizontally", 136 * s, 25 * s) then reposition("x", bar) end
    if width >= 255 * s then ui.SameLine() end
    if button("Center vertically", 112 * s, 25 * s) then reposition("y", bar) end
    if button("Reset position", 105 * s, 25 * s) then State.resetPosition(State.selected) end
    ui.EndDisabled()
  else
    columnTitle("Icon style")
    toggle("Zoom icon art", "zoom", bar, update)
    ui.TextWrapped("Show or hide each text layer under General Settings.")
  end
end

local function drawGlobal(width, s)
  local globals = State.settings()
  local wide = width >= 510 * s
  if wide then
    width = (width - 20 * s) / 2
    ui.BeginChild("##bar-behavior", width, 0, false)
  end
  columnTitle("Placement")
  toggle("Snap bars to grid", "snap", globals, State.setGlobal)
  fieldLabel("Grid spacing", width, s)
  local grid = choose("grid-spacing", indexOf(gridSteps, globals.snapSize), gridSizes)
  if grid then State.setGlobal("snapSize", gridSteps[grid]) end
  ui.Spacing()
  columnTitle("Button behavior")
  option("Button lock override", "buttonLockOverride", globals, State.buttonLockOverrides, width, s, State.setGlobal)
  option("Tooltips", "tooltipPolicy", globals, State.tooltipPolicies, width, s, State.setGlobal)
  option("Out-of-range cue", "rangeCue", globals, State.rangeCues, width, s, State.setGlobal)
  if wide then
    ui.EndChild()
    ui.SameLine(0, 20 * s)
    ui.BeginChild("##bar-fading", width, 0, false)
  end
  fadeSettings(globals, width, s, State.setGlobal, "all")
  keepVisible(globals, State.setGlobal)
  if wide then ui.EndChild() end
end

local function drawProfiles(width, s)
  columnTitle("Active layout")
  ui.Text(State.activeProfile())
  ui.SetNextItemWidth(math.min(width, 280 * s))
  local enter
  profileName, enter = ui.InputTextWithHint("##profile-name", "Layout name", profileName, 33, ui.InputTextFlags.EnterReturnsTrue)
  ui.SameLine()
  if button("Save copy", 86 * s, 26 * s) or enter then
    local ok, message = State.saveProfile(profileName)
    status = ok and "Layout copy staged." or message
    if ok then selectedProfile, profileName = State.activeProfile(), "" end
  end
  ui.Spacing()
  columnTitle("Load a layout")
  local names = State.profileNames()
  if names ~= profileNames then
    profileNames = names
    table.move(names, 1, #names, 2, profileOptions)
    for i = #names + 2, #profileOptions do profileOptions[i] = nil end
  end
  local picked = choose("profile", indexOf(profileOptions, selectedProfile), profileOptions, math.min(width, 280 * s))
  if picked then selectedProfile = profileOptions[picked] end
  ui.SameLine()
  ui.BeginDisabled(not selectedProfile)
  if button("Load layout", 86 * s, 26 * s) and selectedProfile then
    local ok, message = State.loadProfile(selectedProfile)
    status = ok and "Layout loaded into the preview." or message
  end
  ui.EndDisabled()
  ui.TextWrapped("Layout profiles store hotbar appearance and positions. Key assignments and actions stay with the character.")
end

local function inlineIfFits(text, padding, rightEdge)
  local _, _, right = ui.GetItemRect()
  if right + ui.CalcTextSize(text) + padding <= rightEdge then ui.SameLine() end
end

local function drawPreview(bar, geometry, context, width, height, s)
  local page = State.previewPage(State.selected, context)
  local x, y = ui.GetCursorScreenPos()
  rect(x, y, width, height, C.inset, 5 * s)
  ui.DrawRect(x, y, x + width, y + height, C.frameBorder[1], C.frameBorder[2], C.frameBorder[3], 0.58, 5 * s, 1)
  if ui.BeginChild("##live-preview", width, height, false, ui.WindowFlags.NoScrollbar | ui.WindowFlags.NoScrollWithMouse) then
    local rightEdge = x + width
    ui.SetCursorPos(8 * s, 5 * s)
    ui.Text("Live preview")
    local reason = Layout.hiddenReason(bar, context)
    local visibility = reason and ((bar.enabled and " · Hidden · " or " · ") .. reason) or ""
    local summary = "· Page " .. page .. " / 10" .. visibility
    inlineIfFits(summary, 16 * s, rightEdge)
    ui.TextDisabled(summary)
    if tab == 2 or tab == 3 then
      for i, key in ipairs(simulationKeys) do
        local label = simulationLabels[i]
        inlineIfFits(label, 23 * s, rightEdge)
        if button(label, 0, 20 * s, context[key]) then State.simulation[key] = not context[key] end
      end
    elseif reason and bar.enabled then
      inlineIfFits("Visibility settings", 23 * s, rightEdge)
      if button("Visibility settings", 0, 20 * s) then tab = 2 end
    end
    local _, headerBottom = ui.GetCursorPos()
    local tileTop = math.max(27 * s, headerBottom)
    local scale = math.min(s * 0.82, (width - 8 * s) / geometry.width, (height - tileTop - 4 * s) / geometry.height)
    if scale > 0 then
      ui.SetCursorPos(4 * s, tileTop)
      local px, py = ui.GetCursorScreenPos()
      ui.SetWindowFontScale(scale / s)
      previewedPage = page
      local _, barHeight = Tiles.preview(bar, geometry, State.selected, page, px, py, scale,
        stepPreviewPage, Bindings.key, State.settings().rangeCue, context)
      ui.SetWindowFontScale(1)
      ui.SetCursorPos(4 * s, tileTop)
      ui.Dummy(1, barHeight)
    end
  end
  ui.EndChild()
end

local function navRow(label, selected, width, height)
  if selected then ui.PushStyleColor(ui.Col.Header, C.accent[1], C.accent[2], C.accent[3], 0.23) end
  local clicked = ui.Selectable(label, selected, 0, width, height)
  if selected then ui.PopStyleColor() end
  return clicked
end

local function drawSidebar(width, height, s)
  local rowHeight = math.max(18 * s, math.min(24 * s, (height - 70 * s) / 15 - 2 * s))
  ui.PushStyleVar(ui.StyleVar.WindowPadding, 9 * s, 15 * s)
  ui.PushStyleVar(ui.StyleVar.ItemSpacing, 3 * s, 2 * s)
  if ui.BeginChild("##hotbar-sidebar", width, height, true) then
    ui.TextDisabled("Action bars")
    for i = 1, 10 do
      local bar = State.bar(i)
      local x, y = ui.GetCursorScreenPos()
      local available = ui.GetContentRegionAvail()
      local selected = section == "bar" and State.selected == i
      if navRow("##hotbar" .. i, selected, available, rowHeight) then
        section, State.selected, State.identify = "bar", i, i
      end
      local dot = bar.enabled and C.accent or C.faint
      if bar.enabled then ui.DrawCircleFilled(x + 8 * s, y + rowHeight / 2 - s, 3 * s, dot[1], dot[2], dot[3], 1)
      else ui.DrawCircle(x + 8 * s, y + rowHeight / 2 - s, 3 * s, dot[1], dot[2], dot[3], 0.85, 1) end
      T.Text(x + 20 * s, y + 3 * s, "Hotbar " .. i, selected and C.text or C.muted, T.font.small)
      if bar.enabled then
        local paging = Layout.paging(i)
        local page = paging and paging.effectivePage or bar.defaultPage
        T.Text(x + available - 6 * s, y + 4 * s, "P" .. page, C.faint, T.font.tiny, "right")
      end
    end
    if navRow("Discipline Window", section == "discipline", ui.GetContentRegionAvail(), rowHeight) then
      section, State.identify = "discipline", nil
    end
    if navRow("Actions", section == "actions", ui.GetContentRegionAvail(), rowHeight) then
      section, State.identify = "actions", nil
    end
    if navRow("Spell Bar", section == "spell", ui.GetContentRegionAvail(), rowHeight) then
      section, State.identify = "spell", nil
    end
    ui.Separator()
    ui.TextDisabled("Manage")
    if navRow("Global settings", section == "global", ui.GetContentRegionAvail(), rowHeight) then section, State.identify = "global", nil end
    if navRow("Layout profiles", section == "profiles", ui.GetContentRegionAvail(), rowHeight) then section, State.identify = "profiles", nil end
  end
  ui.EndChild()
  ui.PopStyleVar(2)
end

local function windowUpdate(key, value)
  WindowSettings.update(managedEditors[section].window, key, value)
end

local function windowLayoutControls(settings, discipline, s)
  local width = ui.GetContentRegionAvail()
  columnTitle("Layout")
  if discipline then
    fieldLabel("Grid", width, s)
    local grid = choose("managedGrid", indexOf(windowGrids, settings.grid), windowGridLabels)
    if grid then windowUpdate("grid", windowGrids[grid]) end
  else
    slider("Minimum button width", "width", settings, 63, 180, " px", width, s, windowUpdate, true)
  end
  slider("Tile height", "height", settings, discipline and 29 or 23, 64, " px", width, s, windowUpdate, true)
  slider("Tile spacing", "gap", settings, 0, 16, " px", width, s, windowUpdate)
  if discipline then
    toggle("Show cooldown overlay", "overlay", settings, windowUpdate)
    toggle("Show cooldown timers", "timers", settings, windowUpdate)
  end
end

local function windowAppearanceControls(settings, discipline, s)
  local width = ui.GetContentRegionAvail()
  columnTitle("Appearance")
  fieldLabel("Theme", width, s)
  local theme = choose("managedTheme", indexOf(windowThemes, settings.theme), windowThemeLabels)
  if theme then windowUpdate("theme", windowThemes[theme]) end
  slider("Opacity", "opacity", settings, 30, 100, "%", width, s, windowUpdate)
  toggle(discipline and "Show slot borders" or "Show tile borders", "borders", settings, windowUpdate)
  if discipline then toggle("Show slot numbers", "numbers", settings, windowUpdate) end
end

local function drawManagedEditor(editor, width, s)
  local settings = WindowSettings.get(editor.window)
  ui.PushFont(T.font.normal)
  ui.Text(editor.title)
  ui.PopFont()
  if width >= 475 * s then ui.SameLine() end
  if button(editor.fading and "Layout" or "Fading", 72 * s, 26 * s, editor.fading) then
    editor.fading = not editor.fading
  end
  if width >= 360 * s then ui.SameLine(width - 210 * s) end
  if button("Reset window", 95 * s, 26 * s) then WindowSettings.reset(editor.window) end
  if width >= 210 * s then ui.SameLine() end
  toggle("Lock position", "positionLocked", settings, windowUpdate)
  ui.Separator()

  local discipline = section == "discipline"
  local wide = width >= 475 * s
  local _, room = ui.GetContentRegionAvail()
  local desired = editor.fading and (wide and 208 or 335) or (wide and (discipline and 156 or 122) or 258)
  local fieldsHeight = math.min(desired * s, math.max(49 * s, room - 125 * s))
  local columnWidth = wide and (width - 12 * s) / 2 or width
  if editor.fading then
    if ui.BeginChild("##window-fading", width, fieldsHeight, false) then
      fadeEditor(settings, width, s, windowUpdate)
    end
    ui.EndChild()
  else
    if ui.BeginChild("##window-layout", columnWidth, fieldsHeight, false) then
      windowLayoutControls(settings, discipline, s)
      if not wide then windowAppearanceControls(settings, discipline, s) end
    end
    ui.EndChild()
    if wide then
      ui.SameLine(0, 12 * s)
      if ui.BeginChild("##window-appearance", columnWidth, fieldsHeight, false) then
        windowAppearanceControls(settings, discipline, s)
      end
      ui.EndChild()
    end
  end

  local _, previewHeight = ui.GetContentRegionAvail()
  if previewHeight <= 18 * s then return end
  if ui.BeginChild("##window-preview", width, previewHeight, true, ui.WindowFlags.NoScrollbar) then
    ui.Text("Live preview")
    local previewWidth, height = ui.GetContentRegionAvail()
    local colors = T.WindowColors(settings.theme)
    style.Push(colors)
    ui.PushStyleVar(ui.StyleVar.Alpha, settings.opacity / 100)
    local ok, error = pcall(editor.preview, previewWidth, height, s, settings, colors)
    ui.PopStyleVar()
    style.Pop()
    if not ok then ui.Log(tostring(error)) end
  end
  ui.EndChild()
end

local function drawEditor(width, height, s)
  ui.PushStyleVar(ui.StyleVar.WindowPadding, 14 * s, 8 * s)
  if ui.BeginChild(section == "spell" and "##spell-editor" or "##hotbar-editor", width, height, true) then
    local available = ui.GetContentRegionAvail()
    if section == "bar" then
      local bar = State.bar(State.selected)
      local headingX, headingY = ui.GetCursorScreenPos()
      headingY = headingY + 9 * s
      ui.SetCursorScreenPos(headingX, headingY)
      ui.PushFont(T.font.normal)
      ui.Text("Hotbar " .. State.selected)
      ui.PopFont()
      local wideHeader = available >= 402 * s
      if wideHeader then ui.SetCursorScreenPos(headingX + available - 326 * s, headingY) end
      toggle("Lock bar position", "positionLocked", bar, update)
      if available >= 240 * s then ui.SameLine() end
      toggle("Lock bar buttons", "buttonsLocked", bar, update)
      if wideHeader then
        ui.SetCursorScreenPos(headingX + available - 74 * s, headingY)
      else
        ui.SameLine()
      end
      toggle("Enabled", "enabled", bar, update)
      ui.Dummy(0, 3 * s)
      local tabWidth = 0
      for i, label in ipairs(tabs) do
        local nextWidth = ui.CalcTextSize(label) + 15 * s
        if i > 1 and tabWidth + nextWidth <= available then
          ui.SameLine()
          tabWidth = tabWidth + nextWidth
        else
          tabWidth = nextWidth
        end
        local active = i == tab
        ui.PushStyleColor(ui.Col.Button, C.accent[1], C.accent[2], C.accent[3], active and 0.12 or 0)
        local clicked = ui.Button(label, 0, 28 * s)
        ui.PopStyleColor()
        if active then
          local x0, _, x1, y1 = ui.GetItemRect()
          ui.DrawLine(x0, y1 - s, x1, y1 - s, C.accent[1], C.accent[2], C.accent[3], 1, 2 * s)
        end
        if clicked then tab = i end
      end
      ui.Separator()
      local columnSpace = math.max(2, available - 20 * s)
      local firstWidth = columnSpace * 0.525
      local secondWidth = columnSpace - firstWidth
      local context = previewContext()
      local _, availableHeight = ui.GetContentRegionAvail()
      local io = ui.GetIO()
      local geometry = Layout.geometry(bar, bar.count, hud.WindowScale(State.window(State.selected)), io.width, io.height, previewGeometry)
      local fitWidth = math.min(s * 0.82, (available - 8 * s) / geometry.width)
      local desiredHeight = math.max(76 * s, math.ceil(geometry.height * fitWidth + 34 * s))
      local controlsHeight = math.min(186 * s, availableHeight * 0.54)
      local previewHeight = math.min(desiredHeight, math.max(76 * s, availableHeight - controlsHeight - 7 * s))
      local fieldHeight = math.max(1, availableHeight - previewHeight - 7 * s)
      ui.PushStyleVar(ui.StyleVar.ItemSpacing, 8 * s, (fieldHeight < 215 * s and 4 or 7) * s)
      if ui.BeginChild("##first-column", firstWidth, fieldHeight, false) then firstColumn(bar, firstWidth, s, context) end
      ui.EndChild()
      ui.SameLine(0, 20 * s)
      if ui.BeginChild("##second-column", secondWidth, fieldHeight, false) then secondColumn(bar, secondWidth, s) end
      ui.EndChild()
      ui.PopStyleVar()
      local _, previewRoom = ui.GetContentRegionAvail()
      drawPreview(bar, geometry, context, available, math.max(1, math.min(previewHeight, previewRoom)), s)
    elseif section == "spell" then
      SpellEditor.draw(available, s, spellControls)
    elseif managedEditors[section] then
      drawManagedEditor(managedEditors[section], available, s)
    else
      ui.PushFont(T.font.normal)
      ui.Text(section == "global" and "Global settings" or "Layout profiles")
      ui.PopFont()
      ui.Separator()
      if section == "global" then drawGlobal(available, s) else drawProfiles(available, s) end
    end
  end
  ui.EndChild()
  ui.PopStyleVar()
end

local function close()
  Bindings.revert()
  Actions.revert()
  State.finish()
  WindowSettings.revert()
  SpellSettings.revert()
  SpellEditor.close()
  managedEditors.actions.fading, managedEditors.discipline.fading = false, false
  ActionsWindow.ResetPreview()
  API.windows.Show(WINDOW, false)
  closing, opened = false, false
  titleDrag, spellOwner = nil, nil
end

local function dirty()
  return State.dirty() or Bindings.dirty() or Actions.dirty() or WindowSettings.dirty() or SpellSettings.dirty()
end

local function applyActionsAndBindings()
  local valid, message = Actions.validate()
  if not valid then return false, message end
  local moved
  moved, message = Actions.apply()
  if not moved then return false, message end
  local bound
  bound, message = Bindings.apply()
  if not bound then
    local restored, failure = Actions.rollback()
    if not restored then return false, (message or "Binding save failed.") .. " " .. (failure or "Action rollback failed.") end
    return false, message
  end
  Actions.revert()
  return true
end

local function stageWindows(put)
  local ok, message = WindowSettings.stage(put)
  if not ok then return false, message end
  return SpellSettings.stage(put)
end

local function apply()
  local ok, error = State.apply(applyActionsAndBindings, stageWindows)
  if ok then
    WindowSettings.commit()
    SpellSettings.commit()
    SpellEditor.showDraft()
  end
  status = ok and "Changes applied." or (error or "Could not apply hotbar changes.")
  return ok
end

local function footer(x, y, w, s)
  rect(x, y, w, 46 * s, C.title, 7 * s)
  line(x, y, x + w, y)
  local staged = dirty()
  local text = closing and "Apply or discard your changes before closing." or status
  if staged and (text == "Changes applied." or text == "Changes reverted.") then text = "" end
  if text == "" and section == "spell" then
    text = staged and "Preview only · Unsaved changes" or "Preview only · Changes take effect when applied."
  end
  if text == "" then text = staged and "Unapplied changes · Previewing live" or "Changes preview live before applying." end
  local controlsWidth = (closing and 280 or 171) * s
  ui.PushClipRect(x + 14 * s, y, x + w - controlsWidth - 11 * s, y + 45 * s, true)
  T.Text(x + 14 * s, y + 15 * s, text, C.muted, T.font.small)
  ui.PopClipRect()
  ui.SetCursorScreenPos(x + w - controlsWidth - 13 * s, y + 7 * s)
  if closing then
    if button("Keep editing", 86 * s, 30 * s) then closing = false end
    ui.SameLine()
    if button("Discard", 61 * s, 30 * s) then close() end
    ui.SameLine()
    if button("Apply and close", 109 * s, 30 * s, true) and apply() then close() end
  else
    ui.BeginDisabled(not staged)
    if button("Revert", 59 * s, 30 * s) then
      Bindings.revert()
      Actions.revert()
      State.revert()
      WindowSettings.revert()
      SpellSettings.revert()
      SpellEditor.showDraft()
      offsets, status = {}, "Changes reverted."
    end
    ui.SameLine()
    if button("Apply changes", 105 * s, 30 * s, true) then apply() end
    ui.EndDisabled()
  end
end

local function clampPosition(x, y, w, h, io)
  return math.floor(math.max(0, math.min(x, io.width - w))),
         math.floor(math.max(0, math.min(y, io.height - h)))
end

local function screenFrame(name, maxWidth, maxHeight, draw, positionKey, center)
  local io = ui.GetIO()
  local s = io.uiScale or 1
  local w = math.min(maxWidth * s, io.width - 24 * s)
  local h = math.min(maxHeight * s, io.height - 24 * s)
  local x = math.floor((io.width - w) / 2)
  local y = math.floor(math.max(8 * s, math.min(io.height * 0.092, io.height - h - 8 * s)))
  if center then y = math.floor((io.height - h) / 2) end
  if positionKey then
    local savedX, savedY = ui.GetSetting(positionKey, ""):match("^(-?%d+),(-?%d+)$")
    if savedX then
      local top = tonumber(savedY)
      if center and top + h > io.height then top = y end
      x, y = clampPosition(tonumber(savedX), top, w, h, io)
    end
  end
  ui.SetNextWindowPos(x, y, ui.Cond.Always)
  ui.SetNextWindowSize(w, h, ui.Cond.Always)
  local frame = ui.GetFrameCount()
  if not lastSeen[name] or frame - lastSeen[name] > 1 then ui.SetNextWindowFocus() end
  lastSeen[name] = frame
  style.Push()
  ui.PushStyleVar(ui.StyleVar.WindowPadding, 0, 0)
  local visible = ui.Begin(name, nil, ui.WindowFlags.NoSavedSettings | ui.WindowFlags.NoTitleBar | ui.WindowFlags.NoResize |
    ui.WindowFlags.NoMove | ui.WindowFlags.NoScrollbar)
  if visible then
    ui.PushFont(T.font.small)
    draw(x, y, w, h, s)
    ui.PopFont()
  end
  ui.End()
  ui.PopStyleVar()
  style.Pop()
end

local function dragTitle(x, y, w, h, s)
  ui.SetCursorScreenPos(x + 1, y + 1)
  ui.InvisibleButton("##move-hotbar-manager", w - 43 * s, 38 * s - 2)
  if not ui.IsItemActive() then
    titleDrag = nil
    return
  end
  local mx, my = ui.GetMousePos()
  if not titleDrag then titleDrag = { x = mx - x, y = my - y } end
  if ui.IsMouseDragging(ui.Mouse.Left) then
    local nx, ny = clampPosition(mx - titleDrag.x, my - titleDrag.y, w, h, ui.GetIO())
    if nx ~= x or ny ~= y then ui.SetSetting(POSITION, string.format("%d,%d", nx, ny)) end
  end
end

local function drawManager(x, y, w, h, s)
  rect(x, y, w, 38 * s, C.title, 7 * s)
  line(x, y + 38 * s, x + w, y + 38 * s)
  for i = 0, 3 do rect(x + (16 + i % 2 * 7) * s, y + (14 + i // 2 * 7) * s, 5 * s, 5 * s, i == 3 and C.faint or C.accent, s) end
  T.Text(x + 39 * s, y + 9 * s, "Hotbar Manager", C.text, T.font.normal)
  dragTitle(x, y, w, h, s)
  ui.SetCursorScreenPos(x + w - 37 * s, y + 6 * s)
  if ui.Button("×##close-hotbar-manager", 26 * s, 26 * s) then
    if dirty() then closing = true else close() end
  end
  if ui.IsItemHovered() then ui.SetTooltip("Close Hotbar Manager") end
  rect(x, y + 39 * s, w, 46 * s, C.title)
  line(x, y + 85 * s, x + w, y + 85 * s)
  ui.SetCursorScreenPos(x + 13 * s, y + 50 * s)
  local globals = State.settings()
  toggle("Lock all positions", "positionsLocked", globals, State.setGlobal)
  ui.SameLine(0, 12 * s)
  toggle("Lock all buttons", "buttonsLocked", globals, State.setGlobal)
  ui.SetCursorScreenPos(x + w - 205 * s, y + 46 * s)
  if button("Place bars", 87 * s, 30 * s) then
    placementInputs = {}
    State.beginPlacement()
  end
  ui.SameLine()
  if button("Key bindings", 99 * s, 30 * s, true) then
    if Bindings.open(State.selected) then State.mode = "bind"
    else status = "Hotbar key capture is unavailable." end
  end
  if not State.mode then return end
  local sidebarW = math.min(160 * s, w * 0.26)
  local bodyH = h - 132 * s
  rect(x + 1, y + 86 * s, sidebarW, bodyH, C.inset)
  ui.SetCursorScreenPos(x + 1, y + 85 * s)
  drawSidebar(sidebarW, bodyH, s)
  ui.SetCursorScreenPos(x + sidebarW, y + 85 * s)
  drawEditor(w - sidebarW - 1, bodyH, s)
  footer(x, y + h - 46 * s, w, s)
end

local function placementField(axis, position, width)
  ui.Text(axis:upper())
  ui.SameLine()
  local id = "##place-" .. axis .. State.selected
  ui.SetNextItemWidth(width)
  local field, changed = ui.InputText(id, placementInputs[id] or tostring(position or 0), 8, ui.InputTextFlags.CharsDecimal)
  if changed then placementInputs[id] = field end
  if ui.IsItemDeactivatedAfterEdit() or (ui.IsItemActive() and ui.IsKeyPressed(ui.Key.Enter)) then
    placementInputs[id] = nil
    return tonumber(field)
  end
end

local function nudgeButton(label, direction, s)
  local clicked = button(label .. "##nudge-" .. direction, 26 * s, 26 * s)
  if ui.IsItemHovered() then ui.SetTooltip("Move " .. direction .. " 1 pixel") end
  return clicked
end

local function drawPlacement(x, y, w, h, s)
  placementRect.x, placementRect.y, placementRect.w, placementRect.h = x, y, w, h
  State.placementRect = placementRect
  T.Text(x + 13 * s, y + 13 * s, "Place bars", C.text, T.font.normal)
  ui.SetCursorScreenPos(x + w - 218 * s, y + 10 * s)
  local cancel = button("Cancel placement", 135 * s, 30 * s)
  ui.SameLine()
  local done = button("Done##place", 60 * s, 30 * s, true)
  ui.SetCursorScreenPos(x + 13 * s, y + 47 * s)
  ui.PushTextWrapPos(w - 13 * s)
  if State.positionLocked(State.selected, true) then
    ui.TextWrapped("This bar is locked. Unlock it from its frame menu or select another bar.")
  else
    ui.TextWrapped("Drag a bar or its label. Hold Shift to bypass snapping.")
  end
  ui.PopTextWrapPos()
  local compact = w < 372 * s
  ui.SetCursorScreenPos(x + 13 * s, y + (compact and 85 or 76) * s)
  ui.Text("Bar")
  ui.SameLine()
  local selected = choose("placement-bar", State.selected, barNames, 118 * s)
  if selected and selected ~= State.selected then
    State.selected = selected
    placementInputs = {}
  end
  ui.SameLine(0, 13 * s)
  toggle("Snap to grid", "snap", State.settings(), State.setGlobal)

  local index = State.selected
  local px, py, bw, bh = Layout.getPosition(index)
  ui.BeginDisabled(State.positionLocked(index, true) or not bw)
  ui.SetCursorScreenPos(x + 13 * s, y + (compact and 116 or 111) * s)
  local nx = placementField("x", px, 60 * s)
  ui.SameLine(0, 12 * s)
  local ny = placementField("y", py, 60 * s)
  ui.SameLine()
  ui.TextDisabled("px")
  if compact then
    ui.SetCursorScreenPos(x + 13 * s, y + 147 * s)
  else
    ui.SameLine(0, 18 * s)
  end
  ui.Text("Nudge")
  ui.SameLine()
  local left = nudgeButton("←", "left", s)
  ui.SameLine(0, 4 * s)
  local up = nudgeButton("↑", "up", s)
  ui.SameLine(0, 4 * s)
  local down = nudgeButton("↓", "down", s)
  ui.SameLine(0, 4 * s)
  local right = nudgeButton("→", "right", s)
  ui.EndDisabled()
  if bw and (nx or ny or left or up or down or right) then
    local io = ui.GetIO()
    nx = (nx or px) + (right and 1 or 0) - (left and 1 or 0)
    ny = (ny or py) + (down and 1 or 0) - (up and 1 or 0)
    State.moveTo(index, nx, ny, io.width, io.height, bw, bh, s)
  end
  if cancel or done or ui.IsKeyPressed(ui.Key.Escape) then
    State.endPlacement(done and not cancel)
    placementInputs = {}
  end
end

ui.window("Hotbar Manager", function()
  if not API.session.InGame() then
    if State.mode then close() end
    testOpened = false
    return
  end
  if not testOpened then
    testOpened = true
    if ui.GetSetting("test.show." .. WINDOW) == "1" then State.open() end
  end
  if not API.windows.Shown(WINDOW) then
    if State.mode then close() end
    return
  end
  if not State.mode then
    State.begin()
  end
  if not opened then
    opened = true
    local testSection = ui.GetSetting("test.section." .. WINDOW)
    section, tab, textKind = (managedEditors[testSection] or testSection == "spell") and testSection or "bar", 1, kinds[1]
    if section == "spell" then SpellEditor.openTest() end
    status, profileName, selectedProfile, offsets = "", "", nil, {}
  end
  if State.requestSpell then
    section, State.identify, State.requestSpell = "spell", nil, nil
  end
  -- A direct character switch can skip the frame where InGame is false.
  -- Never carry over a spell book snapshot or another character's favorites.
  local owner = API.character and API.character.Name()
  if owner and spellOwner and owner ~= spellOwner then
    SpellSettings.revert()
    SpellEditor.close()
  end
  if owner then spellOwner = owner end
  if State.mode == "bind" then
    Bindings.draw(leaveBindings)
  elseif State.mode == "place" then
    local io = ui.GetIO()
    local compact = io.width < 396 * (io.uiScale or 1)
    screenFrame("Place bars##hotbar-placement", 884, compact and 185 or 151, drawPlacement)
  else
    local spell = section == "spell"
    screenFrame("Hotbar Manager##hotbar-manager", 884, spell and 1097 or 546, drawManager, POSITION, spell)
  end
end)
