local API = hs.UI
local Config = dofile("lib/buffconfig.lua")
local Tray = dofile("lib/bufftray.lua")
local T = dofile("lib/theme.lua")
local style = dofile("lib/style.lua")
local fuzzy = dofile("lib/fuzzy.lua")
local OptionContributions = dofile("lib/option_contributions.lua")
local C = T.color

local WINDOW = "BuffSongBarManagerWindow"
local standardOverlaysMode = "Standard Overlays"
local modes = { "Design", "Arrange", "Presets & Copy", standardOverlaysMode }
local standardOverlayGroups = {
  {"Buffs", "show_buff_timer", "show_buff_counters", "show_buff_limit_use"},
  {"Songs", "show_song_timer", "show_song_counters", "show_song_limit_use"},
}
local samples = { table.unpack(Config.Scenarios) }
samples[#samples + 1] = { "live", "Live effects" }
local targets = { { "selected", "Selected bar" }, { "both", "Both bars" } }
local newExamples = {
  ["Numbered Spell List"] = true, ["Full-Width Countdown"] = true, ["Reverse Drain"] = true,
  ["Split Readout"] = true, ["Corner Watch"] = true,
}
local windows = Config.Windows
local pages, pageButtons, barButtons, groupInfo = {}, {}, {}, {}
for _, window in ipairs(windows) do
  barButtons[window] = Config.Title(window) .. "##buff-scope-" .. window
end
for _, page in ipairs(Config.Pages) do
  local choices = {}
  pages[page.name] = page
  pageButtons[page.name] = page.name .. "##buff-page-" .. page.name
  groupInfo[page] = { choices = choices, combo = "buff-group-" .. page.name }
  for _, group in ipairs(page.groups) do
    local contexts = {}
    choices[#choices + 1] = { group.name, group.name }
    groupInfo[group] = { id = page.name .. "/" .. group.name, heading = page.name .. " / " .. group.name, contexts = contexts }
    for _, field in ipairs(group.fields) do
      contexts[field] = page.name .. " " .. group.name .. " " .. (field.help or "")
    end
  end
end

local S = {
  bar = windows[1], mode = modes[1], page = Config.Pages[1].name, groups = {},
  query = "", sample = "mixed", fill = 55, scrub = false, target = "selected",
}

modern_buff_manager = modern_buff_manager or {}
function modern_buff_manager.Open(window)
  if window == windows[1] or window == windows[2] then S.bar = window end
  S.focus = true
  API.windows.Show(WINDOW, true)
end
modern_options_destinations = modern_options_destinations or {}
modern_options_destinations[WINDOW] = function()
  S.openStandardOverlays = true
  modern_buff_manager.Open()
  ui.Invalidate()
end

local function color(hex, fallback)
  local r, g, b = tostring(hex):match("^#(%x%x)(%x%x)(%x%x)$")
  if r then return tonumber(r, 16) / 255, tonumber(g, 16) / 255, tonumber(b, 16) / 255 end
  local c = fallback or C.text
  return c[1], c[2], c[3]
end

local function copy(t)
  local result = {}
  for k, v in pairs(t) do result[k] = v end
  return result
end

local function differs(a, b)
  for k, v in pairs(a) do if b[k] ~= v then return true end end
  for k in pairs(b) do if a[k] == nil then return true end end
  return false
end

local function readSettings()
  local result = {}
  for _, window in ipairs(windows) do result[window] = Config.Read(window) end
  return result
end

local function discard()
  S.saved = S.examples or readSettings()
  S.draft = {}
  for _, window in ipairs(windows) do S.draft[window] = copy(S.saved[window]) end
  S.feedback = nil
end

local function dirty()
  if not S.draft then return false end
  for _, window in ipairs(windows) do
    if differs(S.saved[window], S.draft[window]) then return true end
  end
  return false
end

local function edit(key, value)
  local draft = S.draft[S.bar]
  if draft[key] == value then return end
  draft[key], draft.preset = value, "Custom"
  if key == "layout" and value == "bars" then draft.progress = true end
  S.feedback = nil
end

local function apply()
  if S.examples then
    for _, window in ipairs(windows) do S.examples[window] = Config.Normalize(window, S.draft[window]) end
    discard()
    S.feedback = "Draft applied to the demo."
    return true
  end
  local updated = {}
  local function failed(reason)
    local recovered = true
    for i = #updated, 1, -1 do
      local prior = updated[i]
      if not Config.Restore(prior.window, prior.value) then recovered = false end
    end
    if #updated > 0 and not ui.FlushSettings() then recovered = false end
    S.feedback = reason
    if not recovered then S.feedback = S.feedback .. " Could not confirm rollback on disk." end
    return false
  end
  for _, window in ipairs(windows) do
    local saved, draft = S.saved[window], S.draft[window]
    if differs(saved, draft) then
      local previous = Config.Stored(window)
      local merged = Config.Read(window)
      for key, value in pairs(draft) do if value ~= saved[key] then merged[key] = value end end
      local success, reason = Config.Write(window, Config.Normalize(window, merged))
      if not success then return failed(reason or "Could not save the bar.") end
      updated[#updated + 1] = { window = window, value = previous }
    end
  end
  if #updated > 0 and not ui.FlushSettings() then return failed("Could not save this character's effect bars.") end
  discard()
  S.feedback = "Draft applied."
  return true
end

local function close()
  API.windows.Show(WINDOW, false)
  S.saved, S.draft, S.drag, S.feedback, S.ask = nil, nil, nil, nil, false
end

local function button(label, width, height, active)
  if active then
    ui.PushStyleColor(ui.Col.Button, C.accent[1], C.accent[2], C.accent[3], 0.26)
    ui.PushStyleColor(ui.Col.Border, C.accent[1], C.accent[2], C.accent[3], 0.58)
  else
    ui.PushStyleColor(ui.Col.Border, C.frameBorder[1], C.frameBorder[2], C.frameBorder[3], 0.55)
  end
  ui.PushStyleVar(ui.StyleVar.FrameBorderSize, 1)
  local clicked = ui.Button(label, width or 0, height or 0)
  ui.PopStyleVar()
  ui.PopStyleColor(active and 2 or 1)
  return clicked
end

local function combo(id, value, choices, width)
  local display = tostring(value or "")
  for _, choice in ipairs(choices) do
    if choice[1] == value then display = choice[2]; break end
  end
  ui.SetNextItemWidth(width or -1)
  if ui.BeginCombo("##" .. id, display) then
    for _, choice in ipairs(choices) do
      if ui.Selectable(choice[2] .. "##" .. tostring(choice[1]), choice[1] == value) then value = choice[1] end
    end
    ui.EndCombo()
  end
  return value
end

local function panel(id, width, height, draw, ...)
  local c = C.panel
  ui.PushStyleColor(ui.Col.ChildBg, c[1], c[2], c[3], 0.60)
  local visible = ui.BeginChild(id, width, height, true)
  if visible then draw(...) end
  ui.EndChild()
  ui.PopStyleColor()
end

local function heading(text)
  local c = C.heading
  ui.TextColored(c[1], c[2], c[3], c[4], text)
end

local function fit(text, width, font)
  return T.Fit(text, math.max(1, width), font)
end

local function setting(field, s)
  local draft = S.draft[S.bar]
  local key, label = field.key, field.label
  local kind, value = field.type, draft[field.key]
  if value == nil then return end
  local id = "buff-" .. key
  local enabled = field.enabled == nil or (type(field.enabled) == "function" and field.enabled(draft, S.bar))
    or field.enabled == true
  local formatted = field.unit and field.unit ~= "" and tostring(value) .. field.unit or nil
  local width = ui.GetContentRegionAvail()
  local nextValue = value
  if key == "fadeCombat" then ui.TextDisabled("Keep visible while") end
  ui.BeginDisabled(not enabled)
  if kind == "checkbox" then
    local caption = fit(label, width - 34 * s, T.font.small)
    nextValue = ui.Checkbox(caption .. "##" .. id, value)
    if caption ~= label and ui.IsItemHovered() then ui.SetTooltip(label) end
  else
    local x, y = ui.GetCursorScreenPos()
    local labelWidth = ui.CalcTextSize(label)
    local column = width * 0.50
    if labelWidth + 8 * s <= column and width >= 248 * s then
      ui.SetCursorScreenPos(x, y + 3 * s)
      ui.Text(label)
      ui.SameLine()
      ui.SetCursorScreenPos(x + column, y)
    else
      ui.TextWrapped(label)
    end
    ui.SetNextItemWidth(-1)
    if kind == "select" then
      nextValue = combo(id, value, field.options)
    elseif kind == "range" then
      nextValue = ui.SliderInt("##" .. id, value, field.min, field.max, formatted)
      nextValue = math.max(field.min, math.min(field.max, nextValue))
    elseif kind == "color" then
      local r, g, b, changed = ui.ColorEdit3("##" .. id, color(value))
      if changed then nextValue = ("#%02x%02x%02x"):format(math.floor(r * 255 + 0.5), math.floor(g * 255 + 0.5), math.floor(b * 255 + 0.5)) end
    elseif kind == "text" then
      nextValue = ui.InputText("##" .. id, value, field.max or 80)
    end
  end
  if field.help and ui.IsItemHovered() then ui.SetTooltip(field.help) end
  ui.EndDisabled()
  if nextValue ~= value then edit(key, nextValue) end
  if key == "fadeMode" and nextValue == "Use global" then
    ui.TextDisabled(ui.GetSetting("hud.fades." .. S.bar) == "1" and "Using window Fades" or "Following UI global")
  end
end

local searchQuery, searchBar, matches = nil, nil, {}
local function search(query)
  if searchQuery == query and searchBar == S.bar then return end
  searchQuery, searchBar = query, S.bar
  for _, page in ipairs(Config.Pages) do
    for _, group in ipairs(page.groups) do
      local matched = matches[group]
      if not matched then matched = {}; matches[group] = matched end
      local count = 0
      for _, field in ipairs(group.fields) do
        if (not field.window or field.window == S.bar) and fuzzy.match(query, field.label, groupInfo[group].contexts[field]) then
          count = count + 1
          matched[count] = field
        end
      end
      for i = #matched, count + 1, -1 do matched[i] = nil end
    end
  end
end

local function settingsGroups(page, s, query)
  local groups = page.groups
  local active
  if not query and #groups > 1 then
    local info = groupInfo[page]
    local choices = info.choices
    S.groups[page.name] = combo(info.combo, S.groups[page.name] or choices[1][1], choices)
    active = S.groups[page.name]
    ui.Separator()
  end
  local count = 0
  for _, group in ipairs(groups) do
    if not active or active == group.name then
      local info = groupInfo[group]
      local fields = query and matches[group] or group.fields
      if #fields > 0 then
        ui.PushID(info.id)
        if query then heading(info.heading) end
        if group.name == "Idle fading" and S.draft[S.bar].fadeMode ~= "Custom" then
          setting(group.fields[1], s)
        else
          for _, field in ipairs(fields) do setting(field, s) end
        end
        ui.PopID()
      end
      count = count + #fields
    end
  end
  return count
end

local function inspector(s)
  if S.query:find("%S") then
    search(S.query)
    heading("Search results")
    ui.TextDisabled(Config.Title(S.bar))
    ui.Separator()
    local count = 0
    for _, page in ipairs(Config.Pages) do count = count + settingsGroups(page, s, S.query) end
    if count == 0 then ui.TextDisabled("No matching settings.") end
    return
  end

  local page = pages[S.mode == "Arrange" and "Position" or S.page]
  if not page then return end
  heading(page.name)
  ui.TextDisabled(Config.Title(S.bar))
  ui.Separator()
  if S.mode == "Arrange" then
    ui.TextWrapped("Drag a bar in the preview or set its screen anchor and offsets here.")
  end
  settingsGroups(page, s)
end

local function chooseBar(window)
  if window == S.bar then return end
  S.bar, S.feedback, S.drag = window, nil, nil
end

local function sidebar(s, tall)
  heading("Bars")
  ui.Separator()
  for _, window in ipairs(windows) do
    if not tall and window ~= windows[1] then ui.SameLine() end
    local width = tall and ui.GetContentRegionAvail() or math.min(150 * s, ui.GetContentRegionAvail())
    if button(barButtons[window], width, 28 * s, window == S.bar) then chooseBar(window) end
    if tall then
      local preset = S.draft[window].preset or "Custom"
      ui.TextDisabled(fit(preset, width, T.font.small))
      if ui.IsItemHovered() then ui.SetTooltip(preset) end
      ui.Dummy(0, 3 * s)
    end
  end
  if S.mode ~= "Design" then return end
  ui.Separator()
  heading("Settings")
  for _, page in ipairs(Config.Pages) do
    if page.name ~= "Position" then
      if not tall and (page ~= Config.Pages[1]) and ui.GetContentRegionAvail() > 152 * s then ui.SameLine() end
      local width = tall and ui.GetContentRegionAvail() or 0
      if button(pageButtons[page.name], width, 24 * s, S.page == page.name and S.query == "") then
        S.page, S.query = page.name, ""
      end
    end
  end
end

local function getPreviewItems(window, sample)
  if sample == "live" then return Tray.LiveItems(window, true) or {} end
  return Config.Sample(window, sample) or {}
end

local function drawRect(x, y, w, h, c, alpha, radius)
  ui.DrawRectFilled(x, y, x + w, y + h, c[1], c[2], c[3], alpha or c[4], radius or 0)
end

local arrangeOptions, extents = {}, {}
for _, window in ipairs(windows) do extents[window] = {} end

local function arrangePosition(window, io, s)
  local cfg = S.draft[window]
  local anchor, ox, oy = cfg.anchor, cfg.offsetX, cfg.offsetY
  if anchor == "auto" then
    local liveX, liveY, liveW, liveH = ui.FindWindowRect("###modern." .. window)
    if liveX then
      local right, bottom = liveX + liveW / 2 >= io.width / 2, liveY + liveH / 2 >= io.height / 2
      ox = (right and io.width - liveX - liveW or liveX) / s
      oy = (bottom and io.height - liveY - liveH or liveY) / s
      anchor = (bottom and "bottom-" or "top-") .. (right and "right" or "left")
    else
      anchor = window == windows[1] and "top-right" or "bottom-right"
    end
  end
  return anchor, anchor:sub(-5) == "right", anchor:sub(1, 6) == "bottom", ox, oy, cfg
end

local function arrangePreview(x, y, w, h, s)
  local io = ui.GetIO()
  local ratio = math.min(w / io.width, h / io.height)
  local sw, sh = io.width * ratio, io.height * ratio
  local vx, vy = x + (w - sw) / 2, y + (h - sh) / 2
  local step = math.max(12 * s, 40 * ratio)
  local ink = C.ink
  for dx = 0, sw, step do ui.DrawLine(vx + dx, vy, vx + dx, vy + sh, ink[1], ink[2], ink[3], 0.10, 1) end
  for dy = 0, sh, step do ui.DrawLine(vx, vy + dy, vx + sw, vy + dy, ink[1], ink[2], ink[3], 0.10, 1) end
  local cursorX, cursorY = ui.GetCursorScreenPos()
  local scale = ratio * s
  if S.drag and not ui.IsMouseDown(0) then S.drag = nil end
  local mx, my = ui.GetMousePos()
  if S.drag then
    local drag = S.drag
    local dx, dy = (mx - drag.mx) / scale, (my - drag.my) / scale
    if math.abs(dx) + math.abs(dy) > 1 then
      dx, dy = drag.right and -dx or dx, drag.bottom and -dy or dy
      if drag.resize then
        local resize = drag.resize
        local distance = resize.vertical and dy or dx
        local nextSize = math.floor(resize.value + distance / resize.step + 0.5)
        edit(resize.key, math.max(resize.min, math.min(resize.max, nextSize)))
      else
        edit("anchor", drag.anchor)
        edit("offsetX", math.max(0, math.min(drag.maxX, math.floor(drag.x + dx + 0.5))))
        edit("offsetY", math.max(0, math.min(drag.maxY, math.floor(drag.y + dy + 0.5))))
      end
    end
  end
  arrangeOptions.scale = scale
  for _, window in ipairs(windows) do
    local anchor, right, bottom, offsetX, offsetY, cfg = arrangePosition(window, io, s)
    local ox = math.min(sw * 0.97, math.max(3 * s, offsetX * scale))
    local oy = math.min(sh * 0.97, math.max(3 * s, offsetY * scale))
    arrangeOptions.align, arrangeOptions.valign = right and "right" or "left", bottom and "bottom" or "top"
    local rx, ry, rw, rh = Tray.Preview(window, cfg, getPreviewItems(window, S.sample),
      vx + (right and 0 or ox), vy + (bottom and 0 or oy), sw - ox, sh - oy, nil, arrangeOptions)
    local r = extents[window]
    r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8], r[9] = rx, ry, rw, rh, anchor, right, bottom, offsetX, offsetY
  end
  for _, window in ipairs(windows) do
    local r = extents[window]
    if r[1] and r[3] > 0 and r[4] > 0 then
      local rx, ry, rw, rh, anchor, right, bottom, offsetX, offsetY = table.unpack(r)
      local active = window == S.bar
      local c = active and C.accent or C.borderHi
      ui.DrawRect(rx - 1, ry - 1, rx + rw + 1, ry + rh + 1, c[1], c[2], c[3], active and 0.88 or 0.65, 4 * s, active and 1.5 or 1)
      local cfg = S.draft[window]
      local title = Config.Title(window) .. (cfg.locked and " (locked)" or "")
      local tw = T.TextSize(title, T.font.tiny) + 10 * s
      local labelY = math.min(vy + sh - 16 * s, math.max(vy, ry - 16 * s))
      drawRect(rx, labelY, tw, 16 * s, C.title, 1, 3 * s)
      T.Text(rx + 5 * s, labelY, title, C.text, T.font.tiny)
      local onGrip = false
      if cfg.allowResize then
        local grip = math.min(13 * s, rw, rh)
        local gx, gy = (right and rx or rx + rw), (bottom and ry or ry + rh)
        local sideX, sideY = right and 1 or -1, bottom and 1 or -1
        onGrip = (mx - gx) * sideX >= 0 and (mx - gx) * sideX <= grip
          and (my - gy) * sideY >= 0 and (my - gy) * sideY <= grip
        for i = 1, 3 do
          local extent = grip * i / 4
          ui.DrawLine(gx, gy + extent * sideY, gx + extent * sideX, gy, c[1], c[2], c[3], onGrip and 1 or 0.70, 1)
        end
      end
      T.Hit("##buff-arrange-" .. window, rx, labelY, math.max(rx + tw, rx + rw), math.max(labelY + 16 * s, ry + rh), false)
      if ui.IsItemClicked(ui.Mouse.Left) and not S.drag then
        chooseBar(window)
        if onGrip or not cfg.locked then
          S.drag = { mx = mx, my = my, x = offsetX, y = offsetY, anchor = anchor, right = right, bottom = bottom,
            maxX = math.floor((sw - rw) / scale), maxY = math.floor((sh - rh) / scale) }
          if onGrip then
            local effects = getPreviewItems(window, S.sample)
            local resize = { key = "iconSize", value = cfg.iconSize, min = 18, max = 64, step = math.max(1, #effects) }
            if cfg.layout == "list" or cfg.layout == "bars" then
              resize = { key = "width", value = cfg.width, min = 100, max = 400, step = 1 }
            elseif cfg.layout == "grid" then
              resize = { key = "wrap", value = math.min(cfg.wrap, math.max(1, #effects)), min = 1, max = 20, step = cfg.iconSize + cfg.gap }
            elseif cfg.layout == "rail" then
              resize.vertical = true
            end
            S.drag.resize = resize
          end
        end
      end
    end
  end
  ui.SetCursorScreenPos(cursorX, cursorY)
end

local designOptions = { valign = "center", align = "center" }
local previewContext = {}
local function designPreview(x, y, w, h, s)
  local gap = 10 * s
  -- A short, wide viewport can fit both trays without halving the vertical space for spell lists.
  local side = w >= 402 * s or (w >= 340 * s and w >= h * 1.2)
  local sectionW, sectionH = side and (w - gap) / 2 or w, side and h or (h - gap) / 2
  local fill = S.scrub and S.fill or nil
  designOptions.scale = s
  for i, window in ipairs(windows) do
    local sx = x + (side and i == 1 and sectionW + gap or 0)
    local sy = y + (not side and i == 2 and sectionH + gap or 0)
    local selected = S.bar == window
    local cfg = S.draft[window]
    local c = selected and C.accent or C.border
    drawRect(sx, sy, sectionW, sectionH, C.window, 0.54, 5 * s)
    ui.DrawRect(sx, sy, sx + sectionW, sy + sectionH, c[1], c[2], c[3], selected and 0.66 or 0.55, 5 * s, 1)
    T.Text(sx + 8 * s, sy + 5 * s, Config.Title(window), selected and C.accent or C.heading, T.font.small)
    local effects = getPreviewItems(window, S.sample)
    local visible = cfg.show ~= false
    local combat = S.sample == "raid" or S.sample == "bard" or S.sample == "cure"
    if S.sample == "live" and cfg.combatOnly then
      local context = API.hotbars.Context(previewContext)
      combat = context and context.combat
    end
    if cfg.combatOnly and not combat then visible = false end
    if cfg.hideEmpty and #effects == 0 then visible = false end
    if visible then
      Tray.Preview(window, cfg, effects, sx + 7 * s, sy + 27 * s, sectionW - 14 * s, sectionH - 34 * s, fill,
        designOptions)
    else
      T.Text(sx + sectionW / 2, sy + sectionH / 2, cfg.show == false and "Bar disabled" or "Hidden in this state", C.muted, T.font.small, "center")
    end
  end
end

local function preview(s, height)
  local width = ui.GetContentRegionAvail()
  local compact = width < 320 * s
  heading("HUD preview")
  if not compact then ui.SameLine(math.max(106 * s, width - 155 * s), 0) end
  local value = combo("buff-preview-sample", S.sample, samples, math.min(145 * s, (ui.GetContentRegionAvail())))
  if S.sample ~= value then S.sample = value end
  local _, room = ui.GetContentRegionAvail()
  local stageHeight = height or math.max(100 * s, room - (S.mode == "Arrange" and 39 or 111) * s)
  local x, y = ui.GetCursorScreenPos()
  drawRect(x, y, width, stageHeight, C.popup, 0.82, 6 * s)
  if S.mode == "Arrange" then arrangePreview(x, y, width, stageHeight, s)
  else designPreview(x + 5 * s, y + 5 * s, width - 10 * s, stageHeight - 10 * s, s) end
  ui.Dummy(width, stageHeight)
  if S.mode == "Arrange" then
    ui.TextDisabled("Drag the corner grip to resize when enabled.")
    return
  end
  local anyTracks = S.draft[windows[1]].progress or S.draft[windows[2]].progress
  if anyTracks then
    S.scrub = ui.Checkbox("Simulate remaining time##buff-sim-enabled", S.scrub)
    if not compact then ui.SameLine() end
    ui.BeginDisabled(not S.scrub)
    ui.SetNextItemWidth(-1)
    S.fill = ui.SliderInt("##buff-sim-fill", S.fill, 0, 100, S.fill .. "%")
    ui.EndDisabled()
  end
  local cfg = S.draft[S.bar]
  if cfg.highlight then
    local r, g, b = color(cfg.good, C.good)
    ui.TextColored(r, g, b, 1, "Beneficial")
    ui.SameLine(0, 14 * s)
    r, g, b = color(cfg.bad, C.bad)
    ui.TextColored(r, g, b, 1, "Detrimental")
  end
  if cfg.cures or cfg.hits then ui.TextDisabled(cfg.cures and cfg.hits and "Cure counters and limited-use hits" or cfg.cures and "Cure counters" or "Limited-use hits") end
end

local function loadPreset(preset)
  if not preset then return end
  for _, window in ipairs(windows) do
    if S.target == "both" or window == S.bar then S.draft[window] = Config.Preset(window, preset) end
  end
  S.mode = "Design"
  S.page = S.draft[S.bar].progress and "Duration Bars" or "Element Positions"
  if not pages[S.page] then S.page = Config.Pages[1].name end
  S.feedback = preset.name .. " loaded into " .. (S.target == "both" and "both bars" or Config.Title(S.bar)) .. "."
end

local function copyStyle()
  local other = S.bar == windows[1] and windows[2] or windows[1]
  local from, to = S.draft[S.bar], S.draft[other]
  for _, page in ipairs(Config.Pages) do
    if page.name ~= "Position" and page.name ~= "Visibility" then
      for _, group in ipairs(page.groups) do
        for _, field in ipairs(group.fields) do
          if from[field.key] ~= nil and to[field.key] ~= nil then to[field.key] = from[field.key] end
        end
      end
    end
  end
  to.preset = "Custom"
  S.draft[other] = Config.Normalize(other, to)
  S.feedback = "Copied styling to " .. Config.Title(other) .. "."
end

local cards = {}
local cardOptions = { align = "left" }
local function presetCard(preset, width, s)
  local card = cards[preset]
  if not card then
    card = { id = "##buff-preset-" .. preset.name, configs = {} }
    for _, window in ipairs(windows) do
      local config = Config.Preset(window, preset)
      config.background, config.title, config.count = false, false, false
      card.configs[window] = config
    end
    cards[preset] = card
  end
  local x, y = ui.GetCursorScreenPos()
  local h = 142 * s
  if ui.InvisibleButton(card.id, width, h) then S.preset = preset end
  local hovered = ui.IsItemHovered()
  if hovered then ui.SetTooltip(preset.description) end
  local active = S.preset == preset
  local c = (active or hovered) and C.accent or C.border
  drawRect(x, y, width, h, (active or hovered) and C.frameHover or C.frame, 0.87, 6 * s)
  ui.DrawRect(x, y, x + width, y + h, c[1], c[2], c[3], (active or hovered) and 0.80 or 0.55, 6 * s, 1)
  local inset = 7 * s
  drawRect(x + inset, y + inset, width - 2 * inset, 84 * s, C.popup, 0.9, 4 * s)
  cardOptions.scale = s * 0.62
  for i, window in ipairs(windows) do
    local row = y + inset + (i - 1) * 40 * s
    local config = card.configs[window]
    local items = getPreviewItems(window, preset.name == "Raid Compact" and "raid" or "mixed")
    cardOptions.limit = (config.layout == "list" or config.layout == "bars") and 2 or 5
    T.Text(x + 12 * s, row + 12 * s, i == 1 and "Buffs" or "Songs", C.muted, T.font.tiny)
    Tray.Preview(window, config, items, x + 43 * s, row + 1 * s, width - 53 * s, 39 * s, nil,
      cardOptions)
  end
  local lineWidth = width - 2 * inset
  local fontRevision = ui.GetIO().fontRevision
  if card.lineWidth ~= lineWidth or card.scale ~= s or card.fontRevision ~= fontRevision then
    local description, rest = preset.description, ""
    if T.TextSize(description, T.font.tiny) > lineWidth then
      local endWord
      for space in description:gmatch("() ") do
        if T.TextSize(description:sub(1, space - 1), T.font.tiny) > lineWidth then break end
        endWord = space
      end
      if endWord then description, rest = description:sub(1, endWord - 1), description:sub(endWord + 1) end
    end
    card.title = fit(preset.name, lineWidth, T.font.small)
    card.description = fit(description, lineWidth, T.font.tiny)
    card.rest = fit(rest, lineWidth, T.font.tiny)
    card.lineWidth, card.scale, card.fontRevision = lineWidth, s, fontRevision
  end
  T.Text(x + inset, y + 96 * s, card.title, C.text, T.font.small)
  T.Text(x + inset, y + 114 * s, card.description, C.muted, T.font.tiny)
  T.Text(x + inset, y + 127 * s, card.rest, C.muted, T.font.tiny)
end

local function presetRow(title, isNew, columns, gap, cardWidth, s)
  heading(title)
  local index = 0
  for _, preset in ipairs(Config.Presets) do
    if (newExamples[preset.name] == true) == isNew then
      if index % columns ~= 0 then ui.SameLine(0, gap) end
      presetCard(preset, cardWidth, s)
      index = index + 1
    end
  end
end

local function presets(s)
  heading("Preset examples")
  ui.Text("Load into")
  ui.SameLine()
  S.target = combo("buff-preset-target", S.target, targets, math.min(130 * s, (ui.GetContentRegionAvail())))
  ui.SameLine()
  ui.BeginDisabled(S.preset == nil)
  if button("Load preset", 0, 24 * s, S.preset ~= nil) then loadPreset(S.preset) end
  ui.EndDisabled()
  ui.Separator()
  local width = ui.GetContentRegionAvail()
  local gap = 7 * s
  local columns = math.max(1, math.min(5, math.floor((width + gap) / (172 * s + gap))))
  local cardWidth = (width - (columns - 1) * gap) / columns
  presetRow("Element placement & duration", true, columns, gap, cardWidth, s)
  ui.Dummy(0, 4 * s)
  presetRow("Classic layouts", false, columns, gap, cardWidth, s)
  ui.Separator()
  local other = S.bar == windows[1] and windows[2] or windows[1]
  if button("Copy styling to " .. Config.Title(other), 0, 26 * s) then copyStyle() end
  ui.TextWrapped("The destination bar keeps its position and visibility settings.")
end

local function switchMode(mode)
  if mode ~= S.mode then S.mode, S.query, S.drag, S.feedback = mode, "", nil, nil end
end

local function footer(s)
  ui.Separator()
  local width = ui.GetContentRegionAvail()
  local changes = dirty()
  local showReset = S.mode ~= standardOverlaysMode
  local status = S.feedback or (S.ask and "Apply or discard your changes before closing." or (changes and "Unapplied changes" or "Draft matches saved settings"))
  if width >= 620 * s then
    ui.TextDisabled(fit(status, width - 355 * s, T.font.small))
    if ui.IsItemHovered() then ui.SetTooltip(status) end
    ui.SameLine(math.max(1, width - (not S.ask and not showReset and 217 or 342) * s), 0)
  end
  if S.ask then
    if button("Keep editing", 99 * s, 26 * s) then S.ask = false end
    ui.SameLine(0, 7 * s)
    if button("Discard and close", 105 * s, 26 * s) then close() end
    ui.SameLine(0, 7 * s)
    if button("Apply and close", 105 * s, 26 * s, true) and S.draft and apply() then close() end
  else
    if showReset then
      if button("Reset bar##buff-reset", 99 * s, 26 * s) then
        S.draft[S.bar] = Config.Default(S.bar)
        S.feedback = Config.Title(S.bar) .. " reset in the draft."
      end
      ui.SameLine(0, 7 * s)
    end
    ui.BeginDisabled(not changes)
    if button("Discard draft##buff-discard", 105 * s, 26 * s) then discard(); S.feedback = "Draft discarded." end
    ui.SameLine(0, 7 * s)
    if button("Apply draft##buff-apply", 105 * s, 26 * s, changes) then apply() end
    ui.EndDisabled()
  end
  if width < 620 * s then ui.TextDisabled(fit(status, width, T.font.small)) end
end

local function refreshLegacyCounter(window, field)
  if S.examples or Config.HasCustom(window) then return end
  local saved, draft = S.saved[window], S.draft[window]
  local value = Config.Read(window)[field]
  if draft[field] == saved[field] then draft[field] = value end
  saved[field] = value
end

local function standardOverlays()
  ui.TextWrapped("Changes apply immediately. Modern trays use the timer from their layout. Applied layouts also have their own counter settings.")
  local groups = OptionContributions.Collect()
  for i, group in ipairs(standardOverlayGroups) do
    ui.Spacing()
    heading(group[1])
    OptionContributions.Check(groups, group[2], "Show timer")
    if OptionContributions.Check(groups, group[3], "Show cure counters") then refreshLegacyCounter(windows[i], "cures") end
    if OptionContributions.Check(groups, group[4], "Show limited-use hits") then refreshLegacyCounter(windows[i], "hits") end
  end
end

local function stacked(s, height)
  sidebar(s, false)
  ui.Separator()
  if S.mode == "Presets & Copy" then presets(s)
  else
    local searching = S.query:find("%S")
    if searching then inspector(s); ui.Separator() end
    preview(s, math.max(160 * s, math.min(320 * s, height * 0.61)))
    if not searching then ui.Separator(); inspector(s) end
  end
end

local inspectorPanel = {}
local function draw(s)
  local width = ui.GetContentRegionAvail()
  ui.SetNextItemWidth(math.min(250 * s, width))
  local query, changed = ui.InputTextWithHint("##buff-search", "Find a setting...", S.query, 81)
  if changed then S.mode, S.query = "Design", query end
  if width > 700 * s then ui.SameLine(0, 12 * s) end
  for i, mode in ipairs(modes) do
    if i > 1 and (mode ~= standardOverlaysMode or width >= 420 * s) then ui.SameLine(0, 6 * s) end
    local size = T.TextSize(mode, T.font.small) + 23 * s
    if button(mode .. "##buff-mode", size, 26 * s, mode == S.mode) then switchMode(mode) end
  end
  ui.Separator()
  local _, room = ui.GetContentRegionAvail()
  local showFooter = S.mode ~= standardOverlaysMode or S.ask or dirty()
  local footerHeight = showFooter and (width >= 620 * s and 43 or 64) * s or 0
  local height = math.max(60 * s, room - footerHeight)
  if S.mode == standardOverlaysMode then
    panel("##buff-standard-overlays", 0, height, standardOverlays)
    if showFooter then footer(s) end
    return
  end
  if width >= 785 * s then
    local gap, nav = 7 * s, 153 * s
    panel("##buff-sidebar", nav, height, sidebar, s, true)
    ui.SameLine(0, gap)
    if S.mode == "Presets & Copy" then
      panel("##buff-presets", 0, height, presets, s)
    else
      local inspectorWidth = math.min(332 * s, width * 0.32)
      local previewWidth = width - nav - inspectorWidth - 2 * gap
      panel("##buff-preview", previewWidth, height, preview, s)
      ui.SameLine(0, gap)
      if inspectorPanel.bar ~= S.bar or inspectorPanel.page ~= S.page or inspectorPanel.mode ~= S.mode then
        inspectorPanel.id = "##buff-inspector-" .. S.bar .. "/" .. S.page .. "/" .. S.mode
        inspectorPanel.bar, inspectorPanel.page, inspectorPanel.mode = S.bar, S.page, S.mode
      end
      panel(inspectorPanel.id, 0, height, inspector, s)
    end
  else
    panel("##buff-stacked", 0, height, stacked, s, height)
  end
  footer(s)
end

local testOpened = false
local function begin()
  if T.Setting("test.buffManager.demo") == "1" and not S.examples then
    S.examples = {
      [windows[1]] = Config.Preset(windows[1], "Numbered Spell List"),
      [windows[2]] = Config.Preset(windows[2], "Full-Width Countdown"),
    }
    S.bar, S.page = windows[2], "Duration Bars"
    local view = T.Setting("test.buffManager.view")
    if view == "presets" then S.mode = "Presets & Copy" end
    if view == "positions" then S.bar, S.page = windows[1], "Element Positions" end
    if view == "overlay" then S.groups["Duration Bars"] = "Overlay text" end
    local fill = tonumber(T.Setting("test.buffManager.fill"))
    if fill then S.scrub, S.fill = true, math.max(0, math.min(100, math.floor(fill + 0.5))) end
  end
  discard()
end

ui.window("Buff & Song Bar Manager", function()
  if not API.session.InGame() then
    S.saved, S.draft, S.examples, S.drag, S.ask, testOpened = nil, nil, nil, nil, false, false
    return
  end
  if not testOpened then
    testOpened = true
    if T.Setting("test.show." .. WINDOW) == "1" then modern_buff_manager.Open() end
  end
  if not API.windows.Shown(WINDOW) then
    S.saved, S.draft, S.drag, S.ask = nil, nil, nil, false
    return
  end
  if not S.draft then begin() end
  if S.openStandardOverlays then
    switchMode(standardOverlaysMode)
    S.openStandardOverlays = nil
  end
  local io = ui.GetIO()
  local s = io.uiScale or 1
  local maxW, maxH = math.max(180, io.width - 24), math.max(180, io.height - 24)
  local w, h = math.min(1170 * s, maxW), math.min(711 * s, maxH)
  ui.SetNextWindowPos(math.max(0, (io.width - w) / 2), math.max(0, (io.height - h) / 2), ui.Cond.FirstUseEver)
  ui.SetNextWindowSize(w, h, ui.Cond.FirstUseEver)
  ui.SetNextWindowSizeConstraints(math.min(400 * s, maxW), math.min(360 * s, maxH), maxW, maxH)
  if S.focus then ui.SetNextWindowFocus(); S.focus = false end
  style.Push()
  local visible, open = ui.Begin("Buff & Song Bar Manager##hailstone", true, ui.WindowFlags.NoCollapse)
  local ok, err = true, nil
  if visible then ok, err = pcall(draw, s) end
  ui.End()
  style.Pop()
  if not open and S.draft then
    if dirty() then S.ask = true else close() end
  end
  if not ok then error(err, 0) end
end)
