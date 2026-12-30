-- Options (gamepad pack): stands in for OptionsWindow, so the options key and the EQ menu open it. Pages (LB / RB):
--   Gamepad       the pad's settings (hs.gamepad.setting / set_setting: dead zone, thresholds, camera, rumble)
--   Buttons       what each button does in game mode (hs.gamepad.binding / set_binding), A picks a new action
--   Cross Hotbar  which hot button each cross hotbar slot fires (hs.gamepad.cross_slot / set_cross_slot)
--   Hot Bars      a bar's paging rules (hs.UI.hotbars.Paging / SetPaging, the rules Modern's Hotbar Manager edits),
--                 the out-of-range cue and the keys bound to the bar's buttons (hs.UI.hotbars.Bindings "read")
--   Interface, Game, Display, Audio   the client options (hs.Option / hs.SetOption), as the classic Options window
--   Sounds        the Individual Sounds volumes: left / right steps one, A plays the sound (Test), the last row resets
--   Colors        the character's class colors: A opens the picker or resets the defaults
--   Chat Filters  what the chat shows of each kind of message (the stock window's FilterList)
--   Chat Colors   the chat's user colours: A opens the picker on one, or resets the defaults
--   Camera        shoulder offset, obstruction fading and the isometric camera (docs/isometric.md)
--   Advanced      this computer's: the shared asset cache, the asset folder (read only; the login screen picks another)
--   Addons        settings from active add-ons, grouped by owner and their chosen section
--   Controls      the mouse's settings, then the key bindings: A waits for the keyboard's next key for a command, X
--                 for its alternate key; the Show filter, Default Keys and Keybinding Diagnostics
-- Every row is changed with the D-pad left / right (or A); the mouse clicks a row (right click: back).
local API = hs.UI
local T = dofile("lib/theme.lua")
local pad = dofile("lib/pad.lua")
local W = dofile("lib/window.lua")
local K = dofile("lib/keyboard.lua")
local interfaceStatus = dofile("lib/interface_status.lua")
local V = dofile("lib/sound_volumes.lua")
local vitals = dofile("lib/vitals.lua")
local G = dofile("lib/stock.lua")
local C = T.C

local OW = "OptionsWindow"
local SOUND_SUFFIX = " %"
-- The click targets inside a row, as drawn this frame (lib/sound_volumes.lua clickTarget): the list's own row button
-- is the only ImGui item, so a click is hit-tested by ImGui (windows on top included) and only then split by where
-- on the row the mouse was.
local rowGeometry = {}
local ARROW_HIT = 14   -- half the side of an arrow's click target, unscaled pixels
local TEST_CHIP_W = 80 -- the Test chip's width, unscaled pixels
local CHIP_INSET = 8   -- the chip's gap above and below, unscaled pixels
local TEST_LABEL = "Test"

local function contributedRows(rows, targets)
  local groups, result = {}, {}
  local heldColors = {}
  local activate = API.Supports("contributions", "Activate") and API.contributions.Activate or nil
  if API.Supports("contributions", "List") then
    for _, item in ipairs(API.contributions.List(OW)) do
      local group = groups[item.target] or {}
      groups[item.target] = group
      group[#group + 1] = item
      group.disabled = group.disabled or item.disabled
    end
  end

  local function addNotices(group)
    if not group then return end
    for _, item in ipairs(group) do
      local text = item.text ~= "" and (item.plugin .. ": " .. item.text) or item.plugin
      local action = activate and item.action_label ~= "" and item.action_label or nil
      result[#result + 1] = { note = text, action = action, contribution = item,
        key = "notice:" .. #item.owner .. ":" .. item.owner .. item.id }
    end
  end

  addNotices(groups[""])
  for _, target in ipairs(targets or {}) do addNotices(groups[target]) end
  for _, r in ipairs(rows) do
    if r.section then
      addNotices(groups[r.section])
    else
      local group = r.option and groups["setting:" .. r.option]
      if group and group.disabled then
        r.disabled, r[3] = true, nil
        if r.colorGroup then heldColors[r.colorGroup] = true end
      end
      if r.colorDefault then r.disabled = heldColors[r.colorDefault] end -- keep the reset off while a colour is held
      result[#result + 1] = r
      addNotices(group)
    end
  end
  return result
end

local function drawNoticeRow(row, x0, y0, x1, y1, focused)
  local left, right = x0 + T.px(18), x1 - T.px(18)
  local endText = right
  local displayAction
  if row.action then
    displayAction = T.fit(row.action, (right - left) * 0.32)
    local width = ui.CalcTextSize(displayAction)
    T.textIn(right - width, y0, right, y1, displayAction, C.accent, 1)
    endText = right - width - T.px(18)
  end
  local text = T.fit(row.note, endText - left)
  T.textIn(left, y0, endText, y1, text, C.text, 0)
  if (text ~= row.note or displayAction ~= row.action) and (focused or ui.IsItemHovered()) and ui.BeginTooltip() then
    ui.PushTextWrapPos(T.px(500))
    ui.TextWrapped(row.note)
    if row.action then ui.TextWrapped(row.action) end
    ui.PopTextWrapPos()
    ui.EndTooltip()
  end
end

-- ---------------------------------------------------------------- rows
-- A row: { label, value text, change(dir), option = stock key } where dir is +1 / -1; nil change: read only.
local function gamepadRow(label, name, lo, hi, step, fmt)
  local v = pad.setting(name)
  if v == nil then return nil end
  local text
  if fmt == "bool" then text = v ~= 0 and "On" or "Off"
  elseif fmt == "pct" then text = string.format("%d%%", math.floor(v * 100 + 0.5))
  else text = string.format(fmt or "%.2f", v) end
  return { label, text, function(dir)
    if fmt == "bool" then pad.set_setting(name, v == 0 and 1 or 0)
    else pad.set_setting(name, math.max(lo, math.min(hi, v + dir * step))) end
  end }
end

-- The tag after an extension's label (a row's `ext`).
local EXT_TAG = "Hailstone"

-- A line over the grass rows of one group, and over what follows them; none where there are no grass rows.
local function grassHeading(text)
  return API.settings.Option("grass") ~= nil and { note = text } or nil
end

local function optionRow(label, name, choices, values)
  local v = API.settings.Option(name)
  if v == nil then return nil end
  if choices == "bool" then
    return { label, v ~= 0 and "On" or "Off", function() API.settings.SetOption(name, v ~= 0 and 0 or 1) end,
      option = name }
  elseif type(choices) == "table" and type(choices[1]) ~= "number" then -- names (a range starts with a number)
    local idx = 1
    if values then
      for i = 1, #choices do if (values[i] or (i - 1)) == v then idx = i end end
    elseif v >= 0 and v < #choices then
      idx = v + 1
    end
    return { label, choices[idx] or tostring(v), function(dir)
      local n = (idx - 1 + dir) % #choices + 1
      API.settings.SetOption(name, values and values[n] or (n - 1))
    end, option = name }
  else -- a number range { lo, hi, step, suffix }
    local r = choices
    return { label, tostring(v) .. (r[4] or ""), function(dir)
      API.settings.SetOption(name, math.max(r[1], math.min(r[2], v + dir * r[3])))
    end, option = name }
  end
end

-- A row over the option's own values lo..hi in steps (Modern's sliders), text(v) what it shows.
local function rangeRow(label, name, lo, hi, step, text)
  local v = API.settings.Option(name)
  if v == nil then return nil end
  return { label, text(v), function(dir)
    API.settings.SetOption(name, math.max(lo, math.min(hi, v + dir * step)))
  end, option = name }
end
local function pctText(v) return v .. " %" end

local function addCursorHotkey(rows)
  local capture = API.settings.Option("cursor_hotkey_capture")
  if capture and capture > 0 then
    local prompt = capture == 2 and "Key unavailable. Try another or press Esc." or "Press a new hotkey. Esc or B cancels."
    rows[#rows + 1] = { "Cancel hotkey change", prompt, option = "cursor_hotkey", cursorCapture = true,
      press = function() API.settings.SetOption("cursor_hotkey_capture", 0) end }
    return
  end
  local keys = API.settings.OptionChoices("cursor_hotkey")
  local label = keys and keys[1] or "Ctrl+Shift+L"
  if capture == nil then
    rows[#rows + 1] = { "Cursor hotkey", label }
    return
  end
  rows[#rows + 1] = { "Change cursor hotkey", label, option = "cursor_hotkey", press = function()
    API.settings.SetOption("cursor_hotkey_capture", 1)
    ui.RedrawIn(0)
  end }
  rows[#rows + 1] = { "Reset cursor hotkey", "Press A", key = "cursor_hotkey_reset",
    press = function() API.settings.SetOption("cursor_hotkey", 0) end }
  rows[#rows + 1] = { note = "The hotkey pulses around the cursor and takes priority over game bindings." }
end

-- The animation pack (display.animation_packs, one pack here): Off, then each folder of animations/, used at once.
-- Several packs, a path or a folder that is gone (hailstone.ini's own) show so; a press moves to a choice of the list.
local function animationPackRow()
  local x = optionRow("Animation pack", "animation_pack", API.settings.OptionChoices("animation_pack"))
  if x and API.settings.Option("animation_pack") == -1 then x[2] = "Set in hailstone.ini" end
  return x
end

-- The scene behind character select (display.select_scene): Hailstone's, the original's, then each of select-scenes/.
local function selectSceneRow()
  local x = optionRow("Character select scene", "select_scene", API.settings.OptionChoices("select_scene"))
  if x and API.settings.Option("select_scene") == -1 then x[2] = "Missing: Hailstone" end
  return x
end

-- A switch shown inverted: On while the option is 0 (SyncGeneralPage's TradeskillWnd CtrlBypass box, as Modern's).
local function invertedRow(label, name)
  local v = API.settings.Option(name)
  if v == nil then return nil end
  return { label, v == 0 and "On" or "Off", function() API.settings.SetOption(name, v == 0 and 1 or 0) end,
    option = name }
end

-- One bit of an option as a switch (the click-through mask).
local function bitRow(label, name, mask)
  local v = API.settings.Option(name)
  if v == nil then return nil end
  local on = v & mask ~= 0
  return { label, on and "On" or "Off", function()
    API.settings.SetOption(name, on and (v & ~mask) or (v | mask))
  end, option = name, key = "setting:" .. name .. ":" .. mask }
end

-- Hailstone's presets of sliders ("light_tweaks", "grass_tweaks"; option_choices: the presets, then Custom). Custom shows
-- while the sliders match no preset but is never stepped onto, so left and right always land on a preset; with
-- `custom` it is stepped onto too, which brings the player's own sliders back.
local function tweaksRow(label, name, custom)
  local v = API.settings.Option(name)
  local choices = API.settings.OptionChoices(name)
  if v == nil or choices == nil or #choices < 2 then return nil end
  local presets = #choices - 1
  return { label, choices[v + 1] or "Custom", function(dir)
    local n
    if custom then n = (v + dir) % #choices
    elseif v < presets then n = (v + dir) % presets else n = dir > 0 and 0 or presets - 1 end
    API.settings.SetOption(name, n)
    -- No sliders of the player's own to bring back: on to the next preset.
    if custom and n == presets and API.settings.Option(name) == v then API.settings.SetOption(name, dir > 0 and 0 or presets - 1) end
  end, option = name }
end

-- The Upscaler row's choices: Off, Fast (-1; Vulkan only), then the client's four from FSR 1 on, then the renderer's
-- own (MetalFX) and the upscaler add-ons installed (render/temporal.h upscaler_choice: 4 on).
local function upscalerChoices()
  local choices = { "Off", "FSR 1", "Temporal", "FSR 3.1" }
  local values = { 0, 1, 2, 3 }
  if API.settings.Option("fast_upscale") == 1 then
    table.insert(choices, 2, "Fast")
    table.insert(values, 2, -1)
  end
  local providerValue = 4 -- render/temporal.h kFirstProviderChoice
  for _, name in ipairs(API.settings.OptionChoices("upscaler_providers") or {}) do
    choices[#choices + 1] = name
    values[#values + 1] = providerValue
    providerValue = providerValue + 1
  end
  return choices, values
end

local function upscalerRow()
  local choices, values = upscalerChoices()
  local active = API.settings.Option("active_upscaler")
  local label = "Upscaler (next start)"
  if active and active ~= API.settings.Option("upscaler") then
    local activeName = "an add-on"
    for i, v in ipairs(values) do if v == active then activeName = choices[i] end end
    label = "Upscaler (running " .. activeName .. ")"
  end
  return optionRow(label, "upscaler", choices, values)
end

-- The upscale quality presets (render/temporal.h UpscaleQuality: 0 Native AA .. 4 Ultra Performance), each a render
-- scale; 5 Custom (another render scale) shows but is stepped past.
local function upscaleQualityRow()
  local v = API.settings.Option("upscale_quality")
  if v == nil then return nil end
  local names = { "Native AA", "Quality", "Balanced", "Performance", "Ultra performance", "Custom" }
  return { "Upscale quality", names[v + 1] or "Custom", function(dir)
    local n = v >= 5 and (dir > 0 and 0 or 4) or (v + dir) % 5
    API.settings.SetOption("upscale_quality", n)
  end, option = "upscale_quality" }
end

-- The graphics this computer suits (render/graphics_tier.h: 0 Low, 1 Medium, 2 High); A applies them again, as the
-- first start did.
local function detectGraphicsRow()
  local tier = API.settings.Option("gpu_tier")
  if tier == nil then return nil end
  local name = ({ [0] = "Low", [1] = "Medium", [2] = "High" })[tier] or "High"
  return { "Graphics for this computer", "Use " .. name, function() API.settings.SetOption("detect_graphics", 1) end,
    option = "detect_graphics" }
end

-- The renderer saved since the start (app/client_restart.h, Option "renderer_restart": 1..3 a restart comes back in
-- the world, at character select, at the login screen; 4 not from this window, a box set's). A asks first; A again
-- closes the game and starts it again with the new renderer, Cancel goes back.
local restartAsked = false
local function restartRendererRow()
  local state = API.settings.Option("renderer_restart") or 0
  if state == 4 then return { note = "The renderer changes when this window starts again." } end
  if state < 1 or state > 3 then
    restartAsked = false
    return nil
  end
  if not restartAsked then
    return { "Change the renderer", "Restart the game", function() restartAsked = true end, option = "renderer" }
  end
  local back = state == 1 and "back in the world" or state == 2 and "back at character select"
    or "back at the login screen (log in yourself)"
  return { "Restart Hailstone now? " .. back, "Yes, restart",
    function() restartAsked = false; API.settings.SetOption("restart_renderer", 1) end, option = "renderer" }
end
local function restartCancelRow()
  if not restartAsked then return nil end
  return { "Keep playing", "Cancel", function() restartAsked = false end, option = "renderer" }
end

-- The settings the renderer takes when it is made (the "(Apply)" rows, anti-aliasing's sample count and the upscaler;
-- app/graphics_apply.h): Option "apply_graphics" 1 makes them now with A, upscaler add-ons included; 2 waits for a
-- restart (the settings kept down after a lost graphics device).
local function applyGraphicsRow()
  local state = API.settings.Option("apply_graphics")
  if state == 1 then
    return { "Apply graphics changes", "Apply now (the zone loads again)",
      function() API.settings.SetOption("apply_graphics", 1) end, option = "apply_graphics" }
  elseif state == 2 then
    return { note = "Some graphics changes apply when the game starts again." }
  elseif API.settings.Option("graphics_reverted") == 1 then
    return { note = "The graphics device failed after the last Apply: the settings before it are back." }
  end
  return nil
end

-- The frame caps (Modern's Frame Rate Limit and Background Frame Rate): -1 is auto, just under the display's refresh
-- rate (app/frame_pace.h kMaxFpsAuto); in the background -1 draws nothing and 0 is the same as the cap above.
local FPS = { 0, -1, 30, 60, 75, 90, 120, 144, 165, 240 }
local FPS_NAMES = { "Unlimited", "Auto (under the refresh rate)", "30", "60", "75", "90", "120", "144", "165", "240" }
local BG_FPS = { 0, -1, 1, 5, 10, 15, 30, 60 }
local BG_FPS_NAMES = { "Same as above", "0 (draw nothing)", "1", "5", "10", "15", "30", "60" }
local DENSITIES = { "Off", "Low", "Medium", "High" }
-- Hailstone: particle sets (docs/graphics.md "Particle sets"). The client uses the Solo, Group or Raid set by the
-- player's grouping (a raid over a group); the "Particle set to edit" row picks the set the particle rows below it
-- change, opening on the one in use. A Group or Raid row left at "Same as solo" follows the Solo one.
local PARTICLE_SETS = { "Solo", "Group", "Raid" }
local PARTICLE_SET_PREFIX = { "", "group.", "raid." }
local PARTICLE_SET_CHOICES = { "Same as solo", "Off", "Low", "Medium", "High" }
local particleSetEdited = nil -- 1..3 once a press picked one; nil: the set in use
local function particleSetShown()
  local now = API.settings.Option("particle_set")
  if now == nil then return nil, nil end
  return particleSetEdited or (now + 1), now + 1
end
local function particleSetRow()
  local s, now = particleSetShown()
  if s == nil then return nil end
  return { "Particle set to edit", PARTICLE_SETS[s] .. (s == now and " (in use)" or ""), function(dir)
    particleSetEdited = (s - 1 + dir) % #PARTICLE_SETS + 1
  end, option = "particle_set" }
end
local function particleRow(label, name)
  local s = particleSetShown() or 1
  if s == 1 then return optionRow(label, name, DENSITIES) end
  return optionRow(label .. " (" .. PARTICLE_SETS[s] .. ")", PARTICLE_SET_PREFIX[s] .. name, PARTICLE_SET_CHOICES)
end

-- The window's size or the fullscreen mode (option_choices "resolution"): left / right steps through them, A opens
-- Video Modes (system.lua) for the refresh rates too. Borderless always uses the desktop's, so nothing to step.
local function resolutionRow()
  local res = API.settings.Option("resolution")
  if res == nil then return nil end
  local choices = API.settings.OptionChoices("resolution") or {}
  local borderless = API.settings.Option("window_mode") == 1
  local r = { "Resolution", borderless and "The desktop's (borderless)" or (choices[res + 1] or "Custom"), nil,
    option = "resolution", press = function() API.windows.Show("VideoModesWindow", true) end }
  if not borderless and #choices > 0 then
    r[3] = function(dir)
      local n = res < 0 and (dir > 0 and 0 or #choices - 1) or (res + dir) % #choices
      API.settings.SetOption("resolution", n)
    end
  end
  return r
end

-- The original's General page font list (the system's faces; /fontface): 0 the default, -1 a face not in the list.
local function fontRow()
  local v = API.settings.Option("font_face")
  local fonts = v ~= nil and API.settings.OptionChoices("font_face")
  if not fonts or #fonts == 0 then return nil end
  return { "Current font", fonts[v + 1] or "Another face", function(dir)
    API.settings.SetOption("font_face", (math.max(0, v) + dir) % #fonts)
  end, option = "font_face" }
end

-- The text's size in every window (ui.font_size, a percent), at once; a value of one's own steps to its neighbour.
local FONT_SIZES = { 75, 80, 90, 100, 110, 125, 150, 175, 200 }
local function fontSizeRow()
  local v = API.settings.Option("font_size")
  if v == nil then return nil end
  return { "Font Size", v .. " %", function(dir)
    local at, n = 0, #FONT_SIZES
    for i, size in ipairs(FONT_SIZES) do if size <= v then at = i end end
    if dir < 0 and FONT_SIZES[at] ~= v then at = at + 1 end
    API.settings.SetOption("font_size", FONT_SIZES[(at - 1 + dir) % n + 1])
  end, option = "font_size", tip = "The size of the text in every window. Takes effect at once. UI Scale sizes the windows too." }
end

-- Field of view, 45..120 degrees; A puts back the original's (below 0: its 90 units, 63 degrees).
local function fovRow()
  local v = API.settings.Option("fov")
  if v == nil then return nil end
  return { "Field of view", v .. "°  (A: default)", function(dir)
    API.settings.SetOption("fov", math.max(45, math.min(120, v + dir)))
  end, option = "fov", press = function() API.settings.SetOption("fov", -1) end }
end

-- The graphics sliders of 21 ticks (0..20) over each setting's range (app/client_app_zone.cpp kSliders).
local function tickRow(label, name, text) return rangeRow(label, name, 0, 20, 1, text) end

-- Puts brightness, contrast and gamma back to the middle (Modern's Reset Picture).
local PICTURE = { "brightness", "contrast", "gamma" }
local function pictureResetRow()
  if API.settings.Option("brightness") == nil then return nil end
  return { "Reset picture", "Press A", key = "picture_reset", press = function()
    for _, o in ipairs(PICTURE) do if API.settings.Option(o) ~= nil then API.settings.SetOption(o, 10) end end
  end }
end

-- Upscale Sharpening shows where something is upscaled: below a render scale of 100, or with a temporal upscaler.
local function sharpeningRow()
  local upscaler = API.settings.Option("upscaler")
  if upscaler == 0 then return nil end
  if (API.settings.Option("render_scale") or 100) >= 100 and (upscaler or 0) < 2 then return nil end
  return tickRow("Upscale sharpening", "sharpness", function(t) return pctText(t * 5) end)
end

-- Hailstone Texture Studio (a tool add-on) builds HD texture packs; A starts it where it is installed.
local function textureStudioRow()
  local v = API.settings.Option("texture_studio")
  if v == nil then return nil end
  if v == 2 then return { "Texture Studio", "Switched off in Add-ons: switch it on there", ext = true } end
  if v ~= 1 then return { "Texture Studio", "Install it from Add-ons on the login screen", ext = true } end
  return { "Texture Studio", "Press A to start it", ext = true, key = "texture_studio",
    press = function() API.settings.SetOption("texture_studio", 1) end }
end

-- A opens the pack's colour picker. Reset affects just the colours in this group.
local RING_CONS = { "Gray con", "Green con", "Light blue con", "Dark blue con", "White con", "Yellow con", "Red con" }
local INDICATOR_COLORS = { "Above", "Level", "Below", "Text", "Panel" }
local function addColorRows(rows, parts, title, prefix, child)
  local any = false
  for i, part in ipairs(parts) do
    local key = parts == RING_CONS and (i - 1) or part
    local name = prefix .. tostring(key):lower()
    local rgb = API.settings.Option(name)
    if rgb then
      any = true
      rows[#rows + 1] = { title .. " colour: " .. part, ("#%06X"):format(rgb), ext = true, option = name,
        colorGroup = prefix, swatch = rgb, valueColor = C.text,
        press = function() API.windows.ClickChild(OW, child .. key) end }
    end
  end
  if any then
    rows[#rows + 1] = { title .. " default colours", "Press A", ext = true, key = prefix .. "default",
      colorDefault = prefix, press = function() API.windows.ClickChild(OW, child .. "Default") end }
  end
end

-- Keep the view selector in place so the D-pad can switch between short lists without losing focus.
local INDICATOR_VIEWS = { "Arrows", "Labels", "Opacity and fade", "Colours" }
local INDICATOR_EDGES = { "Auto", "Left/right edges", "Top/bottom edges", "Left only", "Right only", "Top only", "Bottom only" }
local INDICATOR_SHAPES = { "Arrow", "Chevron", "Triangle" }
local INDICATOR_SCALE = { 60, 180, 5, " %" }
local indicatorView = 1

-- The list row remains the only navigation target. Pad and arrow presses still step the value.
local draggingScale = false
local function indicatorScaleSlider(row, x0, x1, y)
  local lo, hi = INDICATOR_SCALE[1], INDICATOR_SCALE[2]
  local value = API.settings.Option(row.option)
  local mx = ui.GetMousePos()
  if ui.IsMouseClicked(ui.Mouse.Left) then
    draggingScale = ui.IsItemActive() and mx >= x0 - T.px(8) and mx <= x1 + T.px(8)
  end
  if draggingScale and ui.IsItemActive() and ui.IsMouseDown(ui.Mouse.Left) then
    local t = math.max(0, math.min(1, (mx - x0) / (x1 - x0)))
    local nextValue = math.floor(lo + t * (hi - lo) + 0.5)
    if nextValue ~= value then API.settings.SetOption(row.option, nextValue) end
  end
  if not ui.IsMouseDown(ui.Mouse.Left) then
    row.scaleRelease = draggingScale
    draggingScale = false
  end
  local thumb = x0 + (x1 - x0) * (value - lo) / (hi - lo)
  local h = T.px(4)
  T.rect(x0, y - h, x1, y + h, C.sunken, 1, h)
  T.rect(x0, y - h, thumb, y + h, C.accent, 1, h)
  local c = draggingScale and C.text or C.accent
  ui.DrawCircleFilled(thumb, y, T.px(9), c[1], c[2], c[3], 1)
end

local function addIndicatorRows(rows)
  local enabled = optionRow("Offscreen group indicators", "group_indicators", "bool")
  if not enabled then return end
  enabled.ext = true
  rows[#rows + 1] = enabled
  if API.settings.Option("group_indicators") == 0 then return end
  local function add(label, name, choices)
    local r = optionRow(label, "group_indicator_" .. name, choices or "bool")
    if r then
      r.ext = true
      rows[#rows + 1] = r
    end
    return r
  end
  add("Show all members", "all")
  rows[#rows + 1] = { note = API.settings.Option("group_indicator_all") == 1
    and "Pins are hidden. Switch this off to use your pins again."
    or "Press " .. pad.label("y") .. " on a member in Group to pin their arrow." }
  rows[#rows + 1] = { "Customize indicators", INDICATOR_VIEWS[indicatorView], function(dir)
    indicatorView = (indicatorView - 1 + dir) % #INDICATOR_VIEWS + 1
  end, key = "group_indicator_view" }
  if indicatorView == 1 then
    add("Arrow placement", "placement", INDICATOR_EDGES)
    add("Arrow shape", "shape", INDICATOR_SHAPES)
    add("Indicator scale", "size", INDICATOR_SCALE)
    add("Arrow edge inset", "inset", { 4, 80, 1, " px" })
    add("Label background", "background")
  elseif indicatorView == 2 then
    add("Show name", "name")
    if API.settings.Option("group_indicator_name") ~= 0 then add("Use F-key labels", "compact") end
    add("Show Behind", "rear")
    add("Show distance", "distance")
    add("Show health percentage", "health")
    add("Show elevation label", "elevation")
    if API.settings.Option("group_indicator_elevation") ~= 0 then
      add("Show height difference", "numbers")
    end
    add("Level within", "height", { 0, 30, 1, " units" })
  elseif indicatorView == 3 then
    add("Indicator opacity", "opacity", { 20, 100, 5, " %" })
    local start = add("Start fading at", "fade", { 0, 2000, 10, " units" })
    if start then
      if API.settings.Option("group_indicator_fade") == 0 then
        start[2] = "Off"
      else
        add("Fade distance", "fade_span", { 10, 1000, 10, " units" })
        add("Minimum opacity", "fade_min", { 0, 100, 5, " %" })
        rows[#rows + 1] = { note = "The minimum is a share of your opacity. At 0%, distant indicators disappear." }
      end
    end
  else
    addColorRows(rows, INDICATOR_COLORS, "Indicator", "group_indicator_color_", "GroupIndicatorColor")
  end
end

-- The original's window fade sliders, as Modern's Options > Display > Windows sets them (COptionsWnd::WndNotification,
-- CXWndManager::SetGlobal*: every window's value at once, kept in the UI ini's [Main]); this pack's windows read them
-- in lib/theme.lua (T.hudAlpha, T.menuAlpha). Which windows fade is this pack's own pair of switches (Modern ticks
-- Fades per window in its right-click menu). The steps are Modern's sliders': the transparencies in 5 %, the times
-- in half seconds.
local function pct(a) return a * 100 // 255 end
local function alphaRow(label, key, default, lo)
  local a = math.max(lo, math.min(255, tonumber(API.settings.UiIni("Main", key) or "") or default))
  return { label, pct(a) .. " %", function(dir)
    local p = math.max(0, math.min(100, (pct(a) + 2) // 5 * 5 + dir * 5))
    API.settings.SetUiIni("Main", key, tostring(math.max(lo, math.min(255, (p * 255 + 50) // 100))))
  end, key = "fade:" .. key }
end
local function secondsRow(label, key, default, lo, hi)
  local ms = tonumber(API.settings.UiIni("Main", key) or "") or default
  local v = math.max(lo, math.min(hi, ms // 500))
  return { label, string.format("%.1f s", v * 0.5), function(dir)
    API.settings.SetUiIni("Main", key, tostring(math.max(lo, math.min(hi, v + dir)) * 500))
  end, key = "fade:" .. key }
end
local function fadeSwitch(label, setting)
  local on = ui.GetSetting(setting) == "1"
  return { label, on and "On" or "Off", function() ui.SetSetting(setting, on and "0" or "1") end,
    key = "fade:" .. setting, ext = true }
end
local function addWindowFadeRows(rows)
  if not (API.settings.UiIni and API.settings.SetUiIni) then return end
  rows[#rows + 1] = alphaRow("Window transparency", "GlobalAlpha", 255, 26)
  rows[#rows + 1] = fadeSwitch("Fade HUD panels", "fades.hud")
  rows[#rows + 1] = fadeSwitch("Fade menu windows", "fades.menus")
  rows[#rows + 1] = alphaRow("Fade-to transparency", "GlobalFadeToAlpha", 128, 0)
  rows[#rows + 1] = secondsRow("Fade delay", "GlobalFadeDelay", 2000, 0, 20)
  rows[#rows + 1] = secondsRow("Fade duration", "GlobalFadeDuration", 500, 1, 20)
end

-- What a binding can be (docs/gamepad.md section 4), with friendly names.
local ACTIONS = {
  { "interact", "Interact / use" }, { "cancel", "Cancel" }, { "AUTOPRIM", "Auto attack" }, { "JUMP", "Jump" },
  { "SIT_STAND", "Sit / stand" }, { "AUTORUN", "Auto run" }, { "DUCK", "Duck" }, { "RUN_WALK", "Run / walk" },
  { "target_prev", "Previous NPC target" }, { "target_next", "Next NPC target" },
  { "target_group", "Target self and group" }, { "TARGETME", "Target yourself" }, { "TOGGLETARGET", "Swap target" },
  { "CYCLEPCTARGETS", "Cycle player targets" }, { "TARGETCORPSE", "Target corpse" }, { "CLEAR_TARGET", "Clear target" },
  { "CONSIDER", "Consider" }, { "HAIL", "Hail" }, { "USE", "Use (doors, objects)" },
  { "hotpage_prev", "Hot bar page back" }, { "hotpage_next", "Hot bar page forward" },
  { "CAST1", "Cast gem 1" }, { "CAST2", "Cast gem 2" }, { "CAST3", "Cast gem 3" }, { "CAST4", "Cast gem 4" },
  { "STOP_CAST", "Stop casting" }, { "INVENTORY", "Inventory" }, { "SPELLBOOK", "Spell book" },
  { "menu", "Main menu" }, { "cursor", "Cursor mode" }, { "camera_toggle", "First person / behind" },
  { "camera_iso", "Isometric camera" },
  { "chat", "Chat keyboard" }, { "CYCLE_XTARGET", "Cycle extended targets" }, { "none", "Nothing" },
}
-- the extended target slots' keys (TARGET_XTARGET_n: the 5 slots every character has), before Nothing
for n = 1, 5 do table.insert(ACTIONS, #ACTIONS, { "TARGET_XTARGET_" .. n, "Target extended target " .. n }) end
local ACTION_NAME = {}
for _, a in ipairs(ACTIONS) do ACTION_NAME[a[1]] = a[2] end
local function actionName(a)
  if a == nil then return "-" end
  if a == "" then return "Cross hotbar slot" end
  local bare = a:gsub("^CMD_", "")
  if ACTION_NAME[a] then return ACTION_NAME[a] end
  if ACTION_NAME[bare] then return ACTION_NAME[bare] end
  local bar, button = a:match("^hot:(%d+):(%d+)$")
  if bar then return "Hot bar " .. bar .. ", button " .. button end
  return a
end

local INPUTS = { "a", "b", "x", "y", "lb", "rb", "up", "down", "left", "right", "ls", "rs", "back", "start", "back+start" }
local SLOT_BUTTONS = { "left", "up", "right", "down", "x", "y", "b", "a" }
local SETS = { "LT", "RT", "LT+RT" }

local page = 1
local lists = {}
local picking = nil -- the input whose new action is being chosen

-- The pad's focus goes to row `want` of a list (a page just shown, the action list just opened, the row whose action
-- was just chosen): the row ImGui had focused is gone then, and the pad would have nothing focused.
local function aim(state, count, visible)
  if not state.want then return end
  local i = math.max(1, math.min(state.want, math.max(1, count)))
  if i <= state.offset or i > state.offset + visible then state.offset = math.max(0, math.min(i - 1, count - visible)) end
  state.focusNext = i - state.offset
  state.want = nil
end

local function showPage(p)
  page = p
  picking = nil
  lists[p] = lists[p] or { offset = 0 }
  lists[p].want = lists[p].last or 1
end

-- Keep each add-on's sections together while leaving only its editable rows in the pad's focus order.
local function addonRows()
  local owners, ownerOrder = {}, {}
  for _, option in ipairs(API.plugins.Options()) do
    local owner = option.owner
    local addon = owners[owner]
    if not addon then
      addon = { sections = {}, order = {} }
      owners[owner] = addon
      ownerOrder[#ownerOrder + 1] = owner
    end
    local section = option.section
    if not section or section == "" then section = "General" end
    local group = addon.sections[section]
    if not group then
      group = {}
      addon.sections[section] = group
      addon.order[#addon.order + 1] = section
    end
    group[#group + 1] = option
  end

  local rows = {}
  for _, owner in ipairs(ownerOrder) do
    local addon = owners[owner]
    for _, section in ipairs(addon.order) do
      for _, option in ipairs(addon.sections[section]) do
        local switch = option.min == 0 and option.max == 1
        local shown = switch and (option.value ~= 0 and "On" or "Off") or tostring(option.value)
        rows[#rows + 1] = { option.label, shown, function(dir)
          local value = switch and (option.value ~= 0 and 0 or 1)
            or math.max(option.min, math.min(option.max, option.value + dir))
          API.plugins.SetOption(owner, option.name, value)
        end, addonContext = option.plugin .. " / " .. section,
          key = "addon:" .. #owner .. ":" .. owner .. option.name }
      end
    end
  end
  if #rows == 0 then rows[1] = { "No add-ons have options", "" } end
  return rows
end

local function inputLabel(input)
  local parts = {}
  for b in input:gmatch("[^+]+") do parts[#parts + 1] = pad.label(b) end
  return table.concat(parts, " + ")
end

-- ---------------------------------------------------------------- the Hot Bars page
-- A bar's paging rules (a Hailstone extension, docs/layout.md), saved at once to the character's UI.ini as Modern's
-- Hotbar Manager saves them on Apply: the starting page, then the overrides in the order the host tries them.
local PAGING_ROWS = {
  { "defaultPage", "Starting page", 1 }, { "shiftPage", "Shift held", 0 }, { "ctrlPage", "Ctrl held", 0 },
  { "altPage", "Alt held", 0 }, { "combatPage", "In combat", 0 }, { "petPage", "Pet present", 0 },
}
local RANGE_CUES = { "Tint button", "None" }
local hotBar, hotBarMessage = 1, nil -- the bar the page edits; why the last change was not saved
local pagingRecord = {}

local function hotBarRows()
  local rows = {}
  rows[#rows + 1] = { "Hot bar", "Hot bar " .. hotBar, function(dir)
    hotBar, hotBarMessage = (hotBar - 1 + dir) % 10 + 1, nil
  end }
  local paging = API.hotbars.Paging and API.hotbars.Paging(hotBar, pagingRecord)
  if paging and API.hotbars.SetPaging then
    for _, f in ipairs(PAGING_ROWS) do
      local v = paging[f[1]] or f[3]
      rows[#rows + 1] = { f[2], v == 0 and "Off" or ("Page " .. v), function(dir)
        local lo = f[3]
        local rules = {}
        for _, g in ipairs(PAGING_ROWS) do rules[g[1]] = paging[g[1]] or g[3] end
        rules[f[1]] = (v - lo + dir) % (11 - lo) + lo -- (Off and 1..10 for an override, 1..10 for the start)
        hotBarMessage = API.hotbars.SetPaging(hotBar, rules)
      end, ext = true }
    end
    if paging.effectivePage and paging.basePage and paging.effectivePage ~= paging.basePage then
      rows[#rows + 1] = { "Showing now", "Page " .. paging.effectivePage .. " (a rule holds; your page is "
        .. paging.basePage .. ")" }
    end
  else
    rows[#rows + 1] = { "Paging rules", "Not available here" }
  end
  if hotBarMessage then rows[#rows + 1] = { "Not saved", hotBarMessage, valueColor = C.bad } end
  local cue = ui.GetSetting("hotbar.rangeCue", RANGE_CUES[1])
  rows[#rows + 1] = { "Out-of-range cue", cue, function()
    ui.SetSetting("hotbar.rangeCue", cue == "None" and RANGE_CUES[1] or "None")
  end, ext = true }
  -- the keys bound to the bar's buttons (Options > Controls, or Modern's Hotbar Manager, change them); nothing to show
  -- where the interface may not read them
  local read = API.hotbars.Bindings
  if read and read("read", 1, 1) ~= nil then
    for b = 1, 12 do
      local primary, alternate = read("read", hotBar, b)
      local text = (primary ~= nil and primary ~= "") and primary or "-"
      if alternate and alternate ~= "" then text = text .. "  or  " .. alternate end
      rows[#rows + 1] = { "Button " .. b .. " key", text }
    end
  end
  return rows
end

local classColors, classNamesRevision = {}, nil
local function classColorRows()
  if not API.Supports("settings", "ClassColor") then return classColors end
  local revision = API.character.ClassNamesRevision()
  if classNamesRevision ~= revision then
    for id = 1, 16 do
      classColors[id] = { API.character.ClassName(id), "", classId = id, key = "class-color:" .. id }
    end
    classColors[17] = { "Reset Class Colors", "", press = API.settings.ClassColorReset }
    classNamesRevision = revision
  end
  return classColors
end

-- The chat's message filters and user colours: the stock window's FilterList (each kind of message, and what the
-- chat shows of it: left / right picks the next setting, through its FilterComboBox as the drop-down does) and its
-- ColorChooseList (A opens the colour picker on one: UserColorChange, the pack's Color Picker; the last row puts the
-- defaults back: UserColorDefault).
local CHAT_FILTERS, CHAT_FILTER_SETTING, CHAT_COLORS = "FilterList", "FilterComboBox", "ColorChooseList"
local function chatFilterRows()
  local rows = {}
  local count = API.windows.ListInfo(OW, CHAT_FILTERS)
  for r = 0, (count or 0) - 1 do
    local texts = API.windows.ListRow(OW, CHAT_FILTERS, r)
    if texts then
      rows[#rows + 1] = { texts[1] or "", texts[2] or "", function(dir)
        API.windows.ListClick(OW, CHAT_FILTERS, r)
        local choices, selected = API.windows.ComboInfo(OW, CHAT_FILTER_SETTING)
        if choices and #choices > 0 then
          API.windows.ComboSelect(OW, CHAT_FILTER_SETTING, ((selected or 0) + dir) % #choices)
        end
      end, key = "chat-filter:" .. r }
    end
  end
  if #rows == 0 then rows[1] = { "No chat filters to show", "" } end
  return rows
end
local function chatColorRows()
  local rows = {}
  local count = API.windows.ListInfo(OW, CHAT_COLORS)
  for r = 0, (count or 0) - 1 do
    local texts = API.windows.ListRow(OW, CHAT_COLORS, r)
    if texts then
      local c = texts.colors and texts.colors[2]
      rows[#rows + 1] = { texts[1] or "", texts[2] or "", press = function()
        API.windows.ListClick(OW, CHAT_COLORS, r)
        API.windows.ClickChild(OW, "UserColorChange")
      end, key = "chat-color:" .. r, valueColor = c and { c[1], c[2], c[3], 1 } or nil }
    end
  end
  if count then
    rows[#rows + 1] = { "Reset Default Colors", "", press = function() API.windows.ClickChild(OW, "UserColorDefault") end,
      key = "chat-color-default" }
  else
    rows[1] = { "No chat colours to show", "" }
  end
  return rows
end

-- The Controls page: the original's Mouse page, then its Keys page (the window's OKP_* children, as Modern's Controls
-- tab): the Show filter (left / right), Default Keys (A; the game's own Yes / No asks first), then a row for each
-- command. A on one waits for the keyboard's next key for it, X for its alternate key (Escape clears it); a key bound
-- to another command too shows red. The rows' texts are read for the rows in view only, as they are drawn.
local KEYS_LIST, KEYS_FILTER = "OKP_KeyboardAssignmentList", "OKP_KeyboardFilterCombobox"
local keyRows, pingKeys = {}, {}
local castingRow = { "Click Casting", "Press A", key = "click-casting",
  press = function()
    API.windows.Show("ClickCastingWindow", true)
    API.windows.Show(OW, false)
  end }
local diagnosticsRow = { "", "Press A", key = "keys-diagnostics",
  press = function()
    API.windows.Show("KeyDiagnosticsWindow", true)
    API.windows.Show(OW, false)
  end }

local function fillKeyRow(r)
  local texts = API.windows.ListRow(OW, r.keyList, r.keyRow)
  if not texts then return end
  local primary = (texts[2] and texts[2] ~= "") and texts[2] or "-"
  local alternate = (texts[3] and texts[3] ~= "") and texts[3] or "-"
  r[1], r[2] = texts[1] or "", primary .. "   /   " .. alternate
  local c = texts.colors and (texts.colors[2] or texts.colors[3])
  r.valueColor = c and { c[1], c[2], c[3], 1 } or C.text
end

-- Only a filter or row-count change invalidates the commands. Read the current bindings for visible rows.
local function appendKeys(rows, list, cache, count, filter)
  if cache.count ~= count or cache.filter ~= filter then
    for r = 0, math.max(count, cache.count or 0) - 1 do
      cache[r + 1] = r < count and { "", "", keyList = list, keyRow = r, key = "key:" .. r,
        press = function() API.windows.ListClick(OW, list, r, "left", 1) end } or nil
    end
    cache.count, cache.filter = count, filter
  end
  for i = 1, count do rows[#rows + 1] = cache[i] end
end

local pingSettings = {
  { "Enable Beacon pings", "ping_enabled", "bool" },
  { "Send to", "ping_audience", { "Automatic", "Group", "Raid" } },
  { "Mute ping sounds", "ping_mute", "bool" },
  { "Hide quick controls", "ping_hide_bar", "bool" },
  { "Wheel radius", "ping_radius", { 64, 120, 1, " px" } },
}
local pingHelp = { note = "Tap G for Alert or hold, flick and release. Automatic uses your raid first, then your group. Without a zone relay only the [PING] chat line goes out." }
local function pingRows()
  local rows = {}
  for _, entry in ipairs(pingSettings) do
    local r = optionRow(entry[1], entry[2], entry[3])
    if r then rows[#rows + 1] = r end
  end
  rows[#rows + 1] = pingHelp
  appendKeys(rows, "PingAssignmentList", pingKeys, API.windows.ListInfo(OW, "PingAssignmentList") or 0)
  return rows
end

local function controlRows()
  local rows = {}
  local list = table.pack(
    optionRow("Invert mouse Y", "mouse_invert_y", "bool"),
    optionRow("Mouse wheel zoom", "mouse_wheel_zoom", "bool"),
    optionRow("Mouse look", "mouse_look", "bool"),
    optionRow("Look spring", "look_spring", "bool"),
    optionRow("Turn zoom camera", "mouse_turn_zoom", "bool"),
    optionRow("Right-handed mouse", "mouse_right_handed", "bool"),
    optionRow("Mouse sensitivity", "mouse_sensitivity", { 0, 20, 1 })
  )
  -- table.pack counts the nil rows (options this client lacks) too, so none past them is dropped.
  for i = 1, list.n do if list[i] then rows[#rows + 1] = list[i] end end
  if API.spells and API.spells.ClickCasting then rows[#rows + 1] = castingRow end
  local choices, selected = API.windows.ComboInfo(OW, KEYS_FILTER)
  if choices and #choices > 0 then
    rows[#rows + 1] = { "Keys shown", choices[(selected or 0) + 1] or "", function(dir)
      API.windows.ComboSelect(OW, KEYS_FILTER, ((selected or 0) + dir) % #choices)
    end, key = "keys-filter" }
  end
  local count = API.windows.ListInfo(OW, KEYS_LIST)
  if count then
    rows[#rows + 1] = { "Default keys", "Press A", key = "keys-default",
      press = function() API.windows.Button(OW, "OKP_DefaultKeysButton") end }
    local issues = API.settings.KeyDiagnosticCount()
    if diagnosticsRow.count ~= issues then
      diagnosticsRow.count, diagnosticsRow[1] = issues, "Diagnostics (" .. issues .. ")"
    end
    rows[#rows + 1] = diagnosticsRow
    appendKeys(rows, KEYS_LIST, keyRows, count, selected)
  end
  if #rows == 0 then rows[1] = { "This client has no control options", "" } end
  return rows
end

-- Keep the switch on Interface. Expand the rest on demand, so the nine channels do not push the
-- existing interface controls out of reach for players who do not use speech.
local speech = { keyboard = K.new() }
local speechRules = {
  { "Tells", "speech_tell" }, { "Raid", "speech_raid" }, { "Group", "speech_group" },
  { "Guild", "speech_guild" }, { "Channels", "speech_custom" }, { "Say", "speech_say" },
  { "Shout", "speech_shout" }, { "OOC", "speech_ooc" }, { "Auction", "speech_auction" },
}
local function speechEdit(rows, label, key)
  local saving = key == "speech_save"
  local text = saving and "" or API.settings.SpeechText(key)
  if type(text) ~= "string" then return end
  rows[#rows + 1] = { label, text ~= "" and text or (saving and "Name preset" or "Edit"), option = key, valueColor = C.accent,
    press = function()
      speech.edit = key
      local prompt = saving and "Save as replaces a preset with the same name." or label .. " (separate with commas)"
      K.open(speech.keyboard, prompt, text, saving and 32 or 160)
    end }
end
local function speechRows(rows)
  local enabled = optionRow("Chat text-to-speech", "speech_enabled", "bool")
  if not enabled then return end
  rows[#rows + 1] = enabled
  rows[#rows + 1] = { "Speech settings", speech.expanded and "Collapse" or "Expand", key = "speech-settings", valueColor = C.accent,
    press = function() speech.expanded = not speech.expanded end }
  if not speech.expanded then return end
  local presets = API.settings.OptionChoices("speech_preset")
  if presets and #presets > 0 then
    rows[#rows + 1] = optionRow("Reading preset", "speech_preset", presets)
    speechEdit(rows, "Save rules as", "speech_save")
    if speech.error then rows[#rows + 1] = { note = speech.error } end
    local index = API.settings.Option("speech_preset") or 0
    if index >= 5 and presets[index + 1] then
      rows[#rows + 1] = { "Delete preset", presets[index + 1], option = "speech_delete", press = function()
        speech.confirm = { "Delete “" .. presets[index + 1] .. "”?", function()
          if API.settings.Option("speech_preset") == index then API.settings.SetOption("speech_delete", 1) end
        end }
      end }
    end
  end
  -- The first request starts discovery. Only the index changes once the worker publishes its list.
  if not speech.voices then speech.voices = API.settings.OptionChoices("speech_voice") end
  local voice
  if #speech.voices == 0 then
    voice = API.settings.Option("speech_voice") or -1
    if voice >= 0 then speech.voices = API.settings.OptionChoices("speech_voice") end
  end
  if #speech.voices > 0 then
    rows[#rows + 1] = optionRow("Voice", "speech_voice", speech.voices)
    rows[#rows + 1] = { "Test voice", "Play", option = "speech_test", valueColor = C.accent,
      press = function() API.settings.SetOption("speech_test", 1) end }
  else
    if voice ~= -1 then ui.RedrawIn(0.25) end
    rows[#rows + 1] = { "Voice", voice == -1 and "No local voice available" or "Finding local voices..." }
  end
  rows[#rows + 1] = { "Stop speech", "Stop", option = "speech_stop", valueColor = C.accent,
    press = function() API.settings.SetOption("speech_stop", 1) end }
  rows[#rows + 1] = rangeRow("Speech speed", "speech_speed", 50, 200, 5, pctText)
  rows[#rows + 1] = rangeRow("Speech volume", "speech_volume", 0, 100, 5, pctText)
  rows[#rows + 1] = optionRow("Read sender", "speech_sender", "bool")
  rows[#rows + 1] = optionRow("Announce channel", "speech_channel", "bool")
  rows[#rows + 1] = optionRow("Skip repeats for 30 seconds", "speech_dedupe", "bool")
  local senders = API.settings.OptionChoices("speech_tell")
  if not senders or #senders == 0 then return end
  for _, rule in ipairs(speechRules) do
    local label, key = rule[1], rule[2]
    local mode = API.settings.Option(key)
    if mode ~= nil then
      rows[#rows + 1] = optionRow("Read " .. label, key, senders)
      if mode ~= 0 then
        if key == "speech_custom" then speechEdit(rows, "Joined channel names", "speech_channels") end
        if mode == 4 then speechEdit(rows, label .. " players", key .. "_names") end
        speechEdit(rows, label .. " must contain any", key .. "_include")
        speechEdit(rows, label .. " skip phrases", key .. "_exclude")
      end
    end
  end
end

local function applySpeechText()
  local text = speech.keyboard.text
  if speech.edit == "speech_save" then text = text:match("^%s*(.-)%s*$") end
  API.settings.SetSpeechText(speech.edit, text)
  if speech.edit == "speech_save" then
    local index = API.settings.Option("speech_preset") or 0
    local current = API.settings.OptionChoices("speech_preset")[index + 1]
    speech.error = nil
    if index < 5 or not current or current:lower() ~= text:lower() then
      speech.error = "Choose a name other than a built-in preset. You can save up to eight presets."
    end
  end
end

local shoulderNote = { note = "Toggle camera view (default F9) cycles through both shoulders. Set 0% to skip both." }
local function resetShoulder() API.settings.SetOption("shoulder_offset", 25) end

local PAGES = {
  { "Gamepad", function()
    local rows = {}
    local function add(r) if r then rows[#rows + 1] = r end end
    add(gamepadRow("Gamepad", "enabled", 0, 1, 1, "bool"))
    add(gamepadRow("Stick dead zone", "deadzone", 0, 0.6, 0.05, "pct"))
    add(gamepadRow("Trigger press point", "trigger_threshold", 0.1, 0.9, 0.05, "pct"))
    add(gamepadRow("Walk forward / back past", "move_threshold", 0.1, 0.9, 0.05, "pct"))
    add(gamepadRow("Strafe past", "strafe_threshold", 0.1, 0.9, 0.05, "pct"))
    add(gamepadRow("Camera speed", "camera_speed", 0.5, 8, 0.25, "%.2f"))
    add(gamepadRow("Invert camera up / down", "invert_y", 0, 1, 1, "bool"))
    add(gamepadRow("Cursor speed", "cursor_speed", 200, 3000, 100, "%.0f"))
    add(gamepadRow("Rumble", "rumble", 0, 1, 1, "bool"))
    local ok, name = pad.connected()
    rows[#rows + 1] = { "Connected pad", ok and ((name and name ~= "") and name or "Yes") or "None" }
    return rows
  end },
  { "Buttons", function()
    local rows = {}
    for _, input in ipairs(INPUTS) do
      local a = pad.binding(input)
      if a ~= nil then rows[#rows + 1] = { inputLabel(input), actionName(a), nil, pick = input } end
    end
    return rows
  end },
  { "Cross Hotbar", function()
    local rows = {}
    for s = 1, 3 do
      for n = 1, 8 do
        local bar, button = pad.cross_slot(s, n)
        if bar then
          local label = SETS[s] .. " + " .. pad.label(SLOT_BUTTONS[n])
          local kind, hb = API.hotbars.Button(bar == 1 and "HotButtonWnd" or ("HotButtonWnd" .. bar), "HB_Button" .. button)
          local what = (hb and hb ~= "") and ("  (" .. hb .. ")") or (kind == "empty" and "  (empty)" or "")
          rows[#rows + 1] = { label, "Bar " .. bar .. ", button " .. button .. what, function(dir)
            -- left / right: the button (1..12), wrapping into the next bar
            local idx = ((bar - 1) * 12 + (button - 1) + dir) % 120
            if pad.set_cross_slot then pad.set_cross_slot(s, n, idx // 12 + 1, idx % 12 + 1) end
          end }
        end
      end
    end
    return rows
  end },
  { "Interface", function()
    local rows = {}
    local trail = optionRow("Find trail", "find_trail_style", { "Gold line (default)", "Rainbow trail" })
    if trail then rows[#rows + 1] = trail end
    local uiName = API.settings.Option("ui_name")
    if uiName ~= nil then
      local names = API.settings.OptionChoices("ui_name")
      local r = optionRow("User interface", "ui_name", names)
      if r and API.Supports("interfaces", "List") then
        local packs = API.interfaces.List()
        r[3] = function(dir)
          for step = 1, #names do
            local idx = (uiName + dir * step) % #names
            if not packs[idx + 1] or packs[idx + 1].available ~= false then
              API.settings.SetOption("ui_name", idx)
              return
            end
          end
        end
      end
      if r then rows[#rows + 1] = r end
    end
    if API.Supports("interfaces", "Status") then
      for _, entry in ipairs(interfaceStatus(API.interfaces.Status(), 42)) do rows[#rows + 1] = entry end
    end
    do -- this pack's colour palettes (lib/palettes.lua): left / right picks the next one, shown at once
      local list, idx = T.palettes.list, 1
      for i, p in ipairs(list) do if p.id == T.palette then idx = i end end
      rows[#rows + 1] = { "Colour palette", list[idx].name, function(dir)
        T.setPalette(list[(idx - 1 + dir) % #list + 1].id)
      end }
    end
    do -- Hailstone's accessibility options (game/accessibility.h; docs/dev-ui.md "Accessibility")
      local modes = API.settings.OptionChoices("colour_vision")
      local cv = modes and #modes > 0 and optionRow("Color vision", "colour_vision", modes) or nil
      if cv then
        local set = cv[3]
        cv[3] = function(dir) -- every window's theme lays the mode's colors over the palette (lib/theme.lua T.frame)
          set(dir)
          ui_colour_vision_gen = (ui_colour_vision_gen or 0) + 1
        end
        rows[#rows + 1] = cv
      end
      local sizes, names = { 0, 10, 11, 12, 13, 14, 16, 18, 20, 24 }, {}
      for i, v in ipairs(sizes) do names[i] = v == 0 and "Off" or (v .. " pt") end
      local list = table.pack(optionRow("Con labels", "con_labels", "bool"),
        optionRow("Color vision: chat colors", "vision_chat", "bool"),
        optionRow("Color vision: ring colors", "vision_ring", "bool"),
        optionRow("Color vision: patterns", "vision_patterns", "bool"),
        optionRow("Color vision: symbols", "vision_symbols", "bool"),
        optionRow("Minimum text size", "min_text_size", names, sizes),
        optionRow("Screen effects", "screen_effects", { 0, 100, 10, " %" }),
        optionRow("Find my cursor", "find_cursor", "bool"))
      for i = 1, list.n do if list[i] then rows[#rows + 1] = list[i] end end
      if API.settings.Option("find_cursor") == 1 then
        rows[#rows + 1] = rangeRow("Cursor size", "cursor_size", 100, 300, 25, pctText)
        rows[#rows + 1] = optionRow("High-contrast outline", "cursor_outline", "bool")
        addCursorHotkey(rows)
      end
    end
    speechRows(rows)
    -- The map pack: the map's maps directory (MVW_MapsDirCombobox, "Main" "MapSkin" in the character's UI ini).
    local packs, pack = API.windows.ComboInfo("MapViewWnd", "MVW_MapsDirCombobox")
    if packs and #packs > 0 then
      rows[#rows + 1] = { "Map pack", packs[pack + 1] or packs[1], function(dir)
        API.windows.ComboSelect("MapViewWnd", "MVW_MapsDirCombobox", (pack + dir) % #packs)
      end }
    end
    local r = optionRow("Modern and native UI scale", "ui_scale", { "Automatic", "75 %", "100 %", "125 %", "150 %", "175 %", "200 %", "250 %" },
      { 0, 75, 100, 125, 150, 175, 200, 250 })
    if r then
      rows[#rows + 1] = r
      rows[#rows + 1] = { note = "Applies on restart. Gamepad windows size themselves to the screen." }
    end
    local refresh = API.settings.Option("ui_refresh_fps")
    if refresh ~= nil then
      rows[#rows + 1] = { "UI Refresh Rate", refresh == 0 and "Uncapped" or (refresh .. " FPS"), function(dir)
        local next = refresh
        if refresh == 0 then
          if dir < 0 then next = 120 end
        elseif refresh == 120 and dir > 0 then
          next = 0
        else
          next = math.max(15, math.min(120, refresh + dir * 5))
        end
        if next ~= refresh then API.settings.SetOption("ui_refresh_fps", next) end
      end, option = "ui_refresh_fps", ext = true }
    end
    rows[#rows + 1] = { section = "section:nameplates" }
    -- A third field true marks a Hailstone extension (Modern's tooltip for it starts "Hailstone:"); the row shows a
    -- Hailstone tag after its label, since Gamepad rows have no tooltips.
    for _, o in ipairs({ { "Player names", "pc_names", true }, { "My name", "own_name", true }, { "NPC names", "npc_names" },
        { "Con-coloured NPC names", "con_name_colour", true }, { "Bracket Invis vs. Undead", "show_invis_undead" }, { "Highlight target name", "target_plate_highlight", true }, { "Target name through walls", "target_plate_through_walls", true }, { "Fade overlapping names", "plate_overlap_fade", true }, { "Target ring", "show_target_ring", true },
        { "Target ring cues", "target_ring_cues", true }, { "Target ring through models", "target_ring_xray", true },
        { "Target skips pets", "tab_skip_pets", true }, { "Target through walls and doors", "tab_target_through_walls", true },
        { "Target off-screen", "tab_target_offscreen", true }, { "Gem replaces spell", "replace_gem_spell", true },
        { "Buff timers", "show_buff_timer" }, { "Song timers", "show_song_timer" },
        { "Compare items with what you wear", "item_compare", true }, { "Upgrade / downgrade verdict", "item_compare_verdict", true },
        { "Show Item ID", "item_show_id", true },
        { "Context menus", "context_menus", true }, { "Player right-click menu", "player_menu", true },
        { "Right-click to consider", "right_click_consider" }, { "Right-click corpse consider", "right_click_corpse_consider" },
        { "More hot button states", "hotbutton_extras", true },
        { "Offer layouts to new characters", "offer_layout_copy", true } }) do
      local x = optionRow(o[1], o[2], "bool")
      if x then
        x.ext = o[3] == true
        rows[#rows + 1] = x
      end
    end
    addIndicatorRows(rows)
    -- The name plates' text (game/nameplate_style.h).
    local faces = API.settings.OptionChoices("plate_font_face")
    if faces and #faces > 0 then
      local x = optionRow("Name font", "plate_font_face", faces)
      if x then rows[#rows + 1] = x end
    end
    for _, o in ipairs({ { "Name size", "plate_font_size", { 8, 48, 1, " pt" } }, { "Bold names", "plate_font_bold", "bool" },
        { "Show full names", "plate_full_names", "bool" },
        { "Name edge", "plate_edge", { "Shadow", "Outline", "None" } },
        { "Name size at distance", "plate_far_scale", { 25, 100, 5, " %" } },
        { "Guild and owner lines", "plate_tag_scale", { 50, 100, 5, " %" } } }) do
      local x = optionRow(o[1], o[2], o[3])
      if x then rows[#rows + 1] = x end
    end
    for _, o in ipairs({ { "Target ring opacity", "target_ring_opacity", { 25, 200, 25, " %" } },
        { "Target ring glow", "target_ring_glow", { 0, 100, 10, " %" } } }) do
      local x = optionRow(o[1], o[2], o[3])
      if x then rows[#rows + 1] = x end
    end
    -- The ring's Max Size (game::cap_ring_radius): 4 .. 40 units, or Off (0), the original's size.
    local sizeNames, sizeValues = {}, {}
    for v = 4, 40 do sizeNames[#sizeNames + 1] = tostring(v); sizeValues[#sizeValues + 1] = v end
    sizeNames[#sizeNames + 1] = "Off"; sizeValues[#sizeValues + 1] = 0
    local x = optionRow("Target ring max size", "target_ring_max_size", sizeNames, sizeValues)
    if x then rows[#rows + 1] = x end
    addColorRows(rows, RING_CONS, "Target ring", "target_ring_color_", "TargetRingColor")
    vitals.addOptions(rows)
    local modes = API.chat.HitModes()
    local function addHitMode(h)
      rows[#rows + 1] = { "Hit mode: " .. h.name, h.modes[h.mode + 1] or "Mixed", function(dir)
        API.chat.SetHitMode(h.id, (math.max(0, h.mode) + dir) % #h.modes)
      end }
    end
    for i, h in ipairs(modes) do if i ~= 7 then addHitMode(h) end end
    if modes[7] then addHitMode(modes[7]) end
    -- MacroQuest's /filter name (hs.ChatTextFilters): the switch, and A on a text removes it. Texts are added with
    -- /filter name add <text> (a keyboard's work).
    if API.chat.TextFilters then
      local on, texts = API.chat.TextFilters()
      if on ~= nil then
        rows[#rows + 1] = { "Hide chat lines by text", on and "On" or "Off", function()
          API.chat.SetTextFiltersOn(not on)
        end }
        for _, t in ipairs(texts) do
          rows[#rows + 1] = { "Text filter: " .. t, "A: remove", press = function() API.chat.RemoveTextFilter(t) end,
            key = "textfilter:" .. t }
        end
      end
    end
    addWindowFadeRows(rows)
    return rows
  end },
  { "Game", function()
    local rows = {}
    -- The third field marks a Hailstone extension. The optional fourth is a tooltip.
    for _, o in ipairs({ { "Anonymous", "anonymous" }, { "Roleplaying", "roleplaying" }, { "Show my helm", "show_helm" },
        { "Autosplit coin", "loot_autosplit" }, { "Guild invites", "guild_invites" }, { "Confirm Loot All", "loot_all_confirm" },
        { "Temporary item warning", "temporary_item_warning", true,
          "Hailstone: when you camp, show temporary items in your inventory, bank and shared bank that may disappear while you're offline." },
        { "Fast item destroy", "fast_item_destroy" }, { "Pet window pops up", "pet_window_popup" },
        { "Auto-duck", "allow_auto_duck" }, { "Auto-stand", "allow_auto_stand" },
        { "Ride while illusioned", "illusion_mounts", true },
        { "Proc cast animations", "cast_animation_fallback", true },
        { "Light falls flinch", "fall_reaction_by_damage", true },
        { "Show environment damage", "environment_damage_amounts", true },
        { "Auto-inventory fills pack stacks first", "pack_stacks_first", true },
        { "Put down items while casting", "cast_put_down", true },
        { "Hot buttons while casting", "buttons_while_casting", true },
        { "Unlock gems the server never answers", "cast_reply_timeout", true },
        { "Use tell windows", "use_tell_windows" },
        { "Inspect other players", "inspect_others" },
        { "Hide swarm pet deaths", "hide_swarm_pet_deaths" },
        { "Server chat filtering", "server_filter" },
        { "Chat keepalive (restart)", "ChatKeepAlive" },
        { "Attack until XTarget clear", "attack_until_xtarget_clear", true },
        { "Auto Target Attackers", "auto_target_xtarget", true }, { "Face target on attack", "face_on_attack", true },
        { "Red-con attack guard", "red_con_attack_guard" },
        { "Fast camp", "fast_camp", true } }) do
      local x = optionRow(o[1], o[2], "bool")
      if x and o[2] == "fast_camp" and API.settings.Option("fast_camp_blocked") == 1 then
        x[2], x[3], x.disabled = "Disabled on this server", nil, true
      end
      if x then
        x.ext, x.tip = o[3] == true, o[4]
        rows[#rows + 1] = x
    end
    end
    local x = optionRow("Loot No Drop items", "loot_no_drop", { "Always", "Not usable", "Never" })
    if x then rows[#rows + 1] = x end
    -- The rest of the original's General page and its Mail page (Modern's General tab).
    local list = table.pack(
      optionRow("New chat windows (restart)", "DefaultChannel",
        { "Say", "Group", "Raid", "Guild", "OOC", "Auction" }, { 8, 2, 15, 0, 5, 4 }),
      optionRow("Allow trading with", "trade_with", { "Everyone", "Party members only", "No one" }, { 2, 1, 0 }),
      optionRow("Confirm raid invites", "raid_invite_confirm", "bool"),
      optionRow("Auto consent group", "auto_consent_group", "bool"),
      optionRow("Auto consent raid", "auto_consent_raid", "bool"),
      optionRow("Auto consent guild", "auto_consent_guild", "bool"),
      optionRow("Join general channels", "autojoin_help", "bool"),
      optionRow("Accept kick requests", "accept_kick_requests", "bool"),
      optionRow("Fast drop", "fast_drop", { "With confirmation", "Without confirmation", "Never" }, { 0, 1, -1 }),
      -- CtrlBypass 1 (the default, Off here): a right click opens a tradeskill container in the tradeskill window,
      -- ctrl+right click in its own; 0 swaps them.
      invertedRow("Open tradeskill list with Ctrl right click", "tradeskill_ctrl_click"),
      optionRow("Fast AA purchase", "aa_no_confirm", "bool"),
      optionRow("Fast Adv purchase", "point_merchant_no_confirm", "bool"),
      optionRow("Fast LA purchase", "leadership_no_confirm", "bool"),
      optionRow("Confirm dismiss mercenary", "dismiss_merc_confirm", "bool"),
      optionRow("Confirm Offline Mode", "offline_mode_confirm", "bool"),
      optionRow("Target click shows help", "target_click_help", "bool"),
      optionRow("Server buff stacking", "emu_stacking", "bool"),
      bitRow("Click through self", "click_through", 1),
      bitRow("Click through pets", "click_through", 2),
      bitRow("Click through mercs", "click_through", 4),
      optionRow("Mail forwarding", "mail_forwarding", "bool"),
      optionRow("New mail in chat", "new_mail_notify", "bool"),
      optionRow("New mail sound", "new_mail_sound", "bool"),
      optionRow("Confirm address book deletion", "address_book_confirm_delete", "bool")
    )
    -- table.pack counts the nil rows (options this client lacks) too, so none past them is dropped.
    for i = 1, list.n do
      local r = list[i]
      if r then
        r.ext = r.option == "emu_stacking" -- (Hailstone's own: EQEmu's stacking over the original's)
        rows[#rows + 1] = r
      end
    end
    return rows
  end },
  { "Display", function()
    local rows = {}
    local stream = API.settings.Option("streamer_supported")
    local list = table.pack(
      optionRow("Display mode", "window_mode", { "Windowed", "Borderless", "Fullscreen" }),
      resolutionRow(),
      optionRow("Renderer", "renderer", API.settings.OptionChoices("renderer")),
      restartRendererRow(),
      restartCancelRow(),
      optionRow("Vertical sync", "vsync", { "Off", "On", "Adaptive" }),
      optionRow("Frame rate limit", "max_fps", FPS_NAMES, FPS),
      optionRow("Background frame rate", "background_fps", BG_FPS_NAMES, BG_FPS),
      stream == 0 and { note = "Streamer mode requires Vulkan in the main client." },
      optionRow("Streamer mode (Vulkan only)", "streamer_mode", "bool"),
      stream == 1 and { note = "Use OBS Window Capture for Hailstone Stream Output. Avoid game and desktop capture." },
      stream == 1 and { note = "On Windows, select “Window title must match”. Turn off Frame Generation." },
      stream == 1 and { note = "No game UI, chat or nameplates. The output stays black outside the world." },
      optionRow("Show vitals on stream", "streamer_vitals", "bool"),
      optionRow("Stream frame limit", "streamer_fps", { "15 FPS", "30 FPS", "60 FPS" }),
      optionRow("Stream resolution", "streamer_resolution", { "720p", "1080p", "Native" }),
      stream == 1 and { note = "720p and 1080p never upscale. Native uses game resolution and can slow the game the most." },
      -- below 0 the original's field of view (63 degrees): A puts it back
      fovRow(),
      fontRow(),
      fontSizeRow(),
      detectGraphicsRow(),
      optionRow("Shadows", "shadows", { "Off", "Low", "Medium", "High" }),
      optionRow("Point light shadows", "light_shadows", { "Off", "1", "2", "3", "4", "5", "6", "7", "8" }),
      optionRow("Keep sun shadows", "shadow_keep", "bool"),
      rangeRow("Shadow clip plane", "shadow_clip_plane", 0, 100, 5,
        function(v) return string.format("%d (%d units)", v, v * 5 + 10) end),
      optionRow("Anti-aliasing", "msaa", { "Off", "2x", "4x", "SMAA" }),
      upscaleQualityRow(),
      optionRow("Render scale", "render_scale", { 33, 100, 1, " %" }),
      sharpeningRow(),
      upscalerRow(),
      optionRow("Frame generation (Temporal, FSR 3.1)", "frame_gen", "bool"),
      optionRow("Ambient occlusion", "ao", "bool"),
      optionRow("Local lighting and soft shadows (Apply)", "world_light", { "Preset", "Off", "On" }),
      optionRow("Mist and world interactions (Apply)", "world_fx", { "Preset", "Off", "On" }),
      optionRow("Rendering preset (Apply)", "render_preset", { "Original", "Economy", "Balanced", "Cinematic" }),
      optionRow("GPU culling (Apply)", "gpu_culling", { "Adaptive", "CPU", "GPU" }, { 2, 1, 3 }),
      { note = "Adaptive skips hidden scenery where that saves time. GPU culling needs modern lighting, the depth "
          .. "pre-pass and no MSAA; else the CPU draws." },
      optionRow("Character streaming (Apply)", "actor_stream", { "Preset", "Off", "On" }),
      optionRow("Distant animation LOD (Apply)", "animation_lod", { "Preset", "Off", "On" }),
      optionRow("Horizon AO (Apply)", "horizon_ao", { "Preset", "Off", "On" }),
      optionRow("Indirect light (Apply)", "indirect_light", { "Preset", "Off", "On" }),
      optionRow("Ray-traced indirect lighting (Apply)", "ray_light", "bool"),
      optionRow("Water reflections (Apply)", "planar_water", { "Preset", "Off", "On" }),
      optionRow("Cloud shadows and shafts (Apply)", "light_shafts", { "Preset", "Off", "On" }),
      optionRow("Material and foliage detail (Apply)", "surface_detail", { "Preset", "Off", "On" }),
      applyGraphicsRow(),
      optionRow("Half-size ambient occlusion", "ao_half", "bool"),
      optionRow("Depth pre-pass", "depth_prepass", "bool"),
      optionRow("Coarse lamp light", "zone_light", { "Off", "Automatic, fine (2 x 1)", "Automatic (2 x 2)" }),
      optionRow("Character lamp light", "actor_lamps", { "Exact", "Fast" }),
      optionRow("Ground relief", "relief", "bool"),
      optionRow("Distance blur", "distance_blur", "bool"),
      optionRow("Horizon hills", "horizon_hills", "bool"),
      optionRow("Zone edge fog", "zone_fog", "bool"),
      optionRow("Volumetric clouds", "volumetric_clouds", "bool"),
      optionRow("Breath in the cold", "breath", "bool"),
      tickRow("Bloom", "bloom", function(t) return pctText(t * 5) end),
      tickRow("View distance", "view_distance", function(t) return string.format("%.2fx", 1 + t * 0.25) end),
      tickRow("Far clip plane", "clip_plane", function(t) return pctText(t * 100 // 20) end),
      grassHeading("Grass - All"),
      tweaksRow("Grass preset (Apply)", "grass_tweaks", true),
      optionRow("Radial flora", "grass", "bool"),
      optionRow("Flora distance", "flora_distance", { 400, 2400, 100, " units" }),
      optionRow("Fireflies and wisps", "night_life", { 0, 200, 10, " %" }),
      optionRow("Blade width", "grass_blade_width", { 25, 300, 5, " %" }),
      optionRow("Face camera", "grass_face", { 0, 100, 10, " %" }),
      optionRow("Moss grass height", "grass_moss_height", { 25, 100, 5, " %" }),
      optionRow("Fade out amount", "grass_fade_amount", { 0, 100, 10, " %" }),
      optionRow("Fade out length", "grass_fade_length", { 0, 100, 5, " %" }),
      optionRow("Slope limit (Apply)", "grass_slope_limit", { 45, 90, 5, " degrees" }),
      optionRow("Slope start angle", "grass_slope_start", { 0, 80, 5, " degrees" }),
      optionRow("Slope thickness", "grass_slope_thickness", { 0, 1000, 50, " %" }),
      optionRow("Slope lean", "grass_lean", { -300, 300, 10, " %" }),
      optionRow("Slope fade distance", "grass_slope_fade", { 0, 1000, 50, " units" }),
      optionRow("Slope fade length", "grass_slope_fade_length", { 0, 500, 20, " units" }),
      grassHeading("Grass - Close"),
      optionRow("Grass density", "grass_density", { 25, 300, 25, " %" }),
      optionRow("Grass length", "grass_length", { 25, 200, 5, " %" }),
      optionRow("Grass distance", "grass_full_distance", { 40, 200, 20, " units" }),
      grassHeading("Grass - Far"),
      optionRow("Grass density", "grass_density_far", { 0, 300, 25, " %" }),
      optionRow("Grass length", "grass_length_far", { 25, 200, 5, " %" }),
      optionRow("Start distance", "grass_far_start", { 50, 600, 25, " units" }),
      optionRow("End distance", "grass_far_end", { 50, 2400, 50, " units" }),
      optionRow("Blade widening", "grass_far_widening", { 0, 200, 10, " %" }),
      optionRow("Wide squares", "grass_wide_squares", "bool"),
      optionRow("Wide squares start", "grass_wide_start", { 50, 1100, 50, " units" }),
      optionRow("Flat blades", "grass_far_plain", "bool"),
      optionRow("Flat blades distance", "grass_plain_distance", { 60, 1700, 50, " units" }),
      grassHeading("Grass - Above"),
      optionRow("Fill amount", "grass_fill", { 0, 700, 50, " %" }),
      optionRow("Fill start angle", "grass_fill_angle", { 0, 80, 5, " degrees" }),
      optionRow("Fill size", "grass_fill_size", { 25, 400, 25, " %" }),
      optionRow("Fill full zoom", "grass_fill_zoom", { 1, 60, 2, " units" }),
      grassHeading("Scenery"),
      optionRow("Tree detail distance", "tree_detail", { 50, 200, 10, " %" }),
      optionRow("Flag movement", "flag_sway", { 0, 200, 10, " %" }),
      optionRow("Flag speed", "flag_sway_speed", { 0, 200, 10, " %" }),
      optionRow("Banner movement", "banner_sway", { 0, 200, 10, " %" }),
      optionRow("Banner speed", "banner_sway_speed", { 0, 200, 10, " %" }),
      optionRow("Lighting", "lighting", { "Classic (Low)", "Smooth Classic (Medium)", "Modern (High)" }),
      optionRow("Tone map", "tonemap", { "Automatic", "None", "AgX", "ACES" }),
      tickRow("Exposure", "exposure", function(t) return string.format("%+.1f EV", -2 + t * 0.2) end),
      optionRow("Colour grade", "color_grade", "bool"),
      tweaksRow("Light tweaks", "light_tweaks"),
      optionRow("Ambient light", "ambient_light", { 0, 100, 10, " %" }),
      optionRow("Baked lamp light", "baked_lamp_light", { 0, 300, 10, " %" }),
      optionRow("Lamp light distance", "lamp_light_distance", { 100, 1500, 100, " units" }),
      optionRow("Carried light", "carried_light", { 0, 300, 10, " %" }),
      optionRow("Carried light reach", "carried_light_reach", { 25, 200, 25, " %" }),
      optionRow("Carried light stacking", "carried_light_stacking", { 0, 100, 10, " %" }),
      optionRow("Character effect lights", "character_effect_lights", { 0, 32, 4, "" }),
      optionRow("Armor min brightness", "armor_min_brightness", { 0, 50, 5, " %" }),
      optionRow("Dye boost", "dye_boost", { 0, 100, 10, " %" }),
      optionRow("Infravision strength", "infravision_strength", { 0, 100, 10, " %" }),
      optionRow("Ultravision strength", "ultravision_strength", { 0, 100, 10, " %" }),
      optionRow("Max camera zoom", "max_camera_distance", { 10, 150, 10, " units" }),
      -- the original Display page's hero's forge ("new armor") list: whose forge armour is drawn
      optionRow("Hero's Forge armor", "hero_forge_armor",
        { "None", "Me", "My Group", "My Raid", "All PCs", "Me + NPCs", "Group + NPCs", "Raid + NPCs", "All" }),
      optionRow("Ground floating NPCs", "ground_npcs", "bool"),
      -- the original's Particles tabs (Spell, Environment, Actor); Hailstone's own: whose spells, on top of the spell
      -- density
      optionRow("Multi-pass lighting (restart)", "MultiPassLighting", "bool"),
      optionRow("Spell opacity (restart)", "SpellParticleOpacity", { 0, 100, 5, " %" }),
      optionRow("Actor opacity (restart)", "ActorParticleOpacity", { 0, 100, 5, " %" }),
      particleSetRow(),
      particleRow("Spell particle density", "spell_particle_density"),
      particleRow("Your spell particles", "spell_particles_self"),
      particleRow("Other players' spell particles", "spell_particles_players"),
      particleRow("NPC spell particles", "spell_particles_npcs"),
      optionRow("Thin crowded spell effects", "spell_crowd_limit", "bool"),
      particleRow("Environment particle density", "environment_particle_density"),
      particleRow("Actor particle density", "actor_particle_density"),
      -- the picture (not the UI): 21 ticks each, 10 the middle
      tickRow("Brightness", "brightness", function(t) return string.format("%+d %%", (t - 10) * 10) end),
      tickRow("Contrast", "contrast", function(t) return pctText(50 + t * 5) end),
      tickRow("Gamma", "gamma", function(t) return string.format("%.2f", 0.5 + t * 0.05) end),
      pictureResetRow(),
      -- the texture pack (display.texture_folder, from the next start): Off, then each folder of textures/
      optionRow("Texture pack (next start)", "texture_pack", API.settings.OptionChoices("texture_pack")),
      textureStudioRow(),
      animationPackRow(),
      -- display.head_tracking (render/head_look.h), Hailstone's own
      optionRow("Head tracking", "head_tracking", "bool"),
      optionRow("NPCs look at you", "npc_looks", "bool"),
      selectSceneRow()
    )
    -- table.pack counts the nil rows (options this client lacks) too, so none past them is dropped.
    for i = 1, list.n do if list[i] then rows[#rows + 1] = list[i] end end
    return rows
  end, { "section:display", "section:graphics" } },
  { "QoL", function()
    -- Hailstone's display conveniences (game/qol_options.h; docs/dev-ui.md "QoL tab"), every one an extension. The
    -- map rows set /mapfilter's own filters (mq/map_filter.h).
    local rows = {}
    for _, o in ipairs({ { "NPC level", "qol_npc_level" }, { "NPC class", "qol_npc_class" },
        { "Spell slot details", "show_extended_spell_data", colours = true },
        { "NPCs on the map in con colours", "qol_map_npcs" }, { "Line to your target on the map", "qol_map_target_line" },
        { "Click an NPC on the map to target", "qol_map_click_target" },
        { "Shift-click the map to walk there", "qol_map_shift_nav" } }) do
      local x = optionRow(o[1], o[2], "bool")
      if x and API.settings.Option(o[2] .. "_blocked") == 1 then -- the server's [qol] (app/qol_policy.h)
        x[2], x[3], x.disabled = "Off on this server", nil, true
      end
      if x then
        x.ext = true
        rows[#rows + 1] = x
      end
      -- The spell and item windows' colours under it (game/spell_slot_colors.h; with the switch off too): A opens
      -- this pack's colour picker on one (the window's QolColor children, app/lua_ui_dialogs.cpp); the last row puts
      -- all four back.
      if o.colours then
        for _, c in ipairs({ { "Label colour", "qol_color_label", "Label" }, { "Number colour", "qol_color_number", "Number" },
            { "Duration colour", "qol_color_duration", "Duration" }, { "Message colour", "qol_color_message", "Message" },
            { "Description colour", "qol_color_description", "Description" }, { "Recast colour", "qol_color_recast", "Recast" },
            { "Effect colour", "qol_color_effect", "Effect" }, { "Slot text colour", "qol_color_slot_text", "SlotText" } }) do
          local rgb = API.settings.Option(c[2])
          if rgb then
            rows[#rows + 1] = { "   " .. c[1], ("#%06X"):format(rgb), ext = true, option = c[2],
              press = function() API.windows.ClickChild(OW, "QolColor" .. c[3]) end }
          end
        end
        rows[#rows + 1] = { "   Default colours", "Press A", ext = true, key = "qol_color_default",
          press = function() API.windows.ClickChild(OW, "QolColorDefault") end }
      end
    end
    if API.settings.Option("qol_map_held") == 1 then -- no arrows: a line to read
      rows[#rows + 1] = { "Map filters", "Off now (vanilla maps or the server)" }
    end
    return rows
  end },
  { "Camera", function()
    local rows = {}
    local shoulder = rangeRow("Shoulder offset", "shoulder_offset", 0, 40, 5, pctText)
    if shoulder then
      shoulder[2] = shoulder[2] .. "  (A resets)"
      shoulder.press = resetShoulder
      rows[1], rows[2] = shoulder, shoulderNote
    end
    local list = table.pack(
      optionRow("Camera obstruction fading", "camera_fade_enabled", "bool"),
      optionRow("Fade your equipment", "camera_fade_equipment", "bool"),
      optionRow("Fade your character up close", "camera_fade_self", "bool"),
      optionRow("Fade group and raid members", "camera_fade_allies", "bool"),
      optionRow("Fade friendly pets and mercenaries", "camera_fade_pets", "bool"),
      optionRow("Minimum opacity", "camera_fade_minimum", { 5, 80, 5, " %" }),
      optionRow("Isometric camera", "iso_camera", "bool"),
      optionRow("Click to move in every camera", "click_move", "bool"),
      optionRow("Pitch", "iso_pitch", { 20, 89, 1, "°" }),
      optionRow("Field of view", "iso_fov", { 10, 90, 1, "°" }),
      optionRow("Movement", "iso_wasd", { "Relative to the camera", "Classic" }),
      optionRow("See-through circle", "iso_reveal", { 0, 60, 2, " units" }),
      optionRow("See-through always", "iso_reveal_always", "bool"),
      optionRow("Lift roofs and ceilings", "iso_roof", "bool"),
      optionRow("Silhouette behind walls", "iso_silhouette", "bool"),
      optionRow("Click marker", "iso_marker", "bool"),
      optionRow("Highlight under cursor", "iso_hover", "bool")
    )
    -- table.pack counts the nil rows (options this client lacks) too, so none past them is dropped.
    for i = 1, list.n do
      local r = list[i]
      if r then
        r.ext = r.option:find("camera_fade_", 1, true) == 1
        rows[#rows + 1] = r
      end
    end
    return rows
  end },
  { "Audio", function()
    local rows = {}
    local list = table.pack(
      optionRow("Mute", "mute", "bool"),
      optionRow("Mute in background", "mute_in_background", "bool"),
      optionRow("Master volume", "master", { 0, 100, 5, " %" }),
      optionRow("Music", "music", { 0, 100, 5, " %" }),
      optionRow("Sound effects", "effects", { 0, 100, 5, " %" }),
      optionRow("NPC hit sounds", "npc_hits", { 0, 100, 5, " %" }),
      optionRow("Environment sounds", "environment", "bool"),
      optionRow("Combat music", "combat_music", "bool"),
      optionRow("Reverb", "reverb", "bool"),
      optionRow("Reverb amount", "realism", { 0, 100, 5, " %" })
    )
    -- table.pack counts the nil rows (options this client lacks) too, so none past them is dropped.
    for i = 1, list.n do if list[i] then rows[#rows + 1] = list[i] end end
    return rows
  end },
  -- Hailstone's Individual Sounds (lib/sound_volumes.lua): left / right changes a volume by one step (the pad has no
  -- number box), A plays the sound at that volume (the Test button), and the last row sets them all back to 100 %.
  { "Sounds", function()
    local rows = {}
    for _, entry in ipairs(V.SOUNDS) do
      local name, label = entry[1], entry[2]
      local v = API.settings.Option(name)
      if v ~= nil then
        rows[#rows + 1] = { label, v .. SOUND_SUFFIX, function(dir) API.settings.SetOption(name, V.step(v, dir)) end,
          test = name }
      end
    end
    -- The Beep sound: left / right through the tone and the short list (a pad has no search: a sound picked from the
    -- whole list in another interface shows by name, and left / right starts again from the tone), A plays it.
    local beepV = API.settings.Option(V.BEEP_SOUND)
    if beepV ~= nil then
      local short = { "Tone" }
      for _, name in ipairs(API.settings.OptionChoices(V.BEEP_SOUND_FEATURED) or {}) do short[#short + 1] = name end
      local shown = short[beepV + 1]
      if not shown then shown = (API.settings.OptionChoices(V.BEEP_SOUND) or {})[beepV + 1] or "(not in this game folder)" end
      local cur = (beepV >= 0 and beepV < #short) and beepV or 0
      rows[#rows + 1] = { V.BEEP_SOUND_LABEL, shown, function(dir)
        API.settings.SetOption(V.BEEP_SOUND, (cur + dir) % #short)
      end, test = "beep", option = V.BEEP_SOUND }
    end
    if #rows > 0 then
      rows[#rows + 1] = { "Reset all to " .. V.FULL .. SOUND_SUFFIX, "", nil,
        press = function() V.reset(API.settings.Option, API.settings.SetOption) end }
    else
      rows[1] = { "This client has no Individual Sounds", "" }
    end
    return rows
  end },
  { "Colors", classColorRows },
  { "Chat Filters", chatFilterRows },
  { "Chat Colors", chatColorRows },
  -- Hailstone's settings for this computer, every character's (hailstone.ini): the shared asset cache (docs/layout.md
  -- "Shared archive memory", app/shared_memory_options.h), read at start.
  { "Advanced", function()
    local rows = {}
    local sizes, names = { 256, 512, 1024, 2048, 4096, 8192, 16384 }, {}
    local function size(mib) return mib >= 1024 and string.format("%g GiB", mib / 1024) or (mib .. " MiB") end
    for i, mib in ipairs(sizes) do names[i] = size(mib) end
    local list = table.pack(
      optionRow("Share asset memory (next start)", "shared_memory", "bool"),
      optionRow("Shared cache size (next start)", "shared_memory_cache_mb", names, sizes),
      optionRow("Clear the cache at next start", "shared_memory_clear", "bool")
    )
    -- table.pack counts the nil rows (options this client lacks) too, so none past them is dropped. Every row here is
    -- a Hailstone extension (the tag after its label).
    for i = 1, list.n do if list[i] then list[i].ext = true; rows[#rows + 1] = list[i] end end
    local used = API.settings.Option("shared_memory_disk_mb")
    if used ~= nil then rows[#rows + 1] = { "Cache on disk", used < 0 and "Unknown" or size(used), ext = true } end
    -- The RoF2 asset folder the game reads (hailstone.ini assets.path), read only: the switch shows the folder picker
    -- on the login screen (after camping out) or at the next start, as the login screen's Game files > Browse does.
    local pick = API.settings.Option("asset_folder_pick")
    if pick ~= nil then
      rows[#rows + 1] = { "Asset folder", (API.settings.OptionChoices("asset_folder") or {})[1] or "?", ext = true }
      rows[#rows + 1] = { "Choose another asset folder", pick ~= 0 and "At the login screen" or "Off", function()
        API.settings.SetOption("asset_folder_pick", pick ~= 0 and 0 or 1)
      end, option = "asset_folder_pick", ext = true }
      if pick ~= 0 then
        rows[#rows + 1] = { note = API.settings.Option("asset_folder_override") == 1
          and "Started with --game-dir or EQ_GAME_DIR: that folder is used while it is given."
          or "The folder picker shows on the login screen: camp out to choose another asset folder." }
      end
    end
    if #rows == 0 then rows[1] = { "This client has no advanced options", "" } end
    return rows
  end },
  -- Add-on options keep their usual A and left/right actions.
  { "Addons", addonRows },
  { "Controls", controlRows },
  { "Pings", pingRows },
  { "Models (restart)", function()
    local rows = {}
    local models = { "Old Models", "New Models" }
    local function add(label, key, values)
      local r = optionRow(label, key, models, values)
      if r then rows[#rows + 1] = r end
    end
    add("Elementals", "UseLuclinElementals")
    add("Player models", "AllLuclinPcModelsOff", { 1, 0 })
    if API.settings.Option("AllLuclinPcModelsOff") == 0 then
      for _, race in ipairs({ "Human", "Barbarian", "Erudite", "Wood Elf", "High Elf", "Dark Elf", "Half Elf",
                              "Dwarf", "Troll", "Ogre", "Halfling", "Gnome", "Iksar", "Vah Shir" }) do
        local key = "UseLuclin" .. race:gsub(" ", "")
        add(race .. " male", key .. "Male")
        add(race .. " female", key .. "Female")
      end
    end
    return rows
  end },
  { "Hot Bars", hotBarRows }, -- LB from the first page goes straight to Hot Bars.
}

local restoreSection = ui.GetSetting("options.section")
if restoreSection == "Plugins" then restoreSection = "Addons" end
for i, p in ipairs(PAGES) do if p[1] == restoreSection then showPage(i) end end
local savedSection = nil

local function pageTabs(x0, y0, x1)
  T.font(19)
  local _, th = ui.CalcTextSize("Ag")
  local h = th + T.px(16)
  local gw = T.glyphWidth(pad, "lb", T.px(28))
  local gw2 = T.glyphWidth(pad, "rb", T.px(28))
  T.glyph(pad, "lb", x0 + gw / 2, y0 + h / 2, T.px(28))
  local start = x0 + gw + T.px(10)
  local x, y = start, y0
  for i, p in ipairs(PAGES) do
    local tw = ui.CalcTextSize(p[1])
    local w = tw + T.px(28)
    if x > start and x + w + T.px(8) + gw2 > x1 then x, y = start, y + h + T.px(8) end
    T.rect(x, y, x + w, y + h, page == i and C.accent or C.raised, page == i and 0.9 or 1, T.px(10))
    T.textIn(x, y, x + w, y + h, p[1], page == i and C.onAccent or C.text, 0.5)
    if T.mouseOver(x, y, x + w, y + h) and ui.IsMouseClicked(ui.Mouse.Left) then showPage(i) end
    x = x + w + T.px(8)
  end
  T.glyph(pad, "rb", x + gw2 / 2, y + h / 2, T.px(28))
  T.unfont()
  return y + h + T.px(18)
end

ui.window("Options", function()
  if W.shown(OW, true) and API.windows.TabPage(OW, "OPTW_OptionsSubwindows") == 100 then
    API.windows.SetTabPage(OW, "OPTW_OptionsSubwindows", -1)
    for i, p in ipairs(PAGES) do if p[1] == "Pings" then showPage(i) break end end
  end
  if not W.shown(OW, true) then
    picking = nil
    speech.confirm = nil
    K.cancel(speech.keyboard)
    return
  end
  local hints = speech.keyboard.open and K.HINTS
      or speech.confirm and { { "a", "Select" }, { "b", "Cancel" } }
      or picking and { { "a", "Choose" }, { "b", "Back" } }
      or page == 2 and { { "a", "Choose action" }, { "lb", "Page" }, { "rb", "Page" }, { "b", "Close" } }
      or PAGES[page][1] == "Sounds" and { { "left", "Less" }, { "right", "More" }, { "a", "Test / reset" }, { "lb", "Page" }, { "rb", "Page" }, { "b", "Close" } }
      or (PAGES[page][1] == "Colors" or PAGES[page][1] == "Chat Colors") and { { "a", "Select" }, { "lb", "Page" }, { "rb", "Page" }, { "b", "Close" } }
      or PAGES[page][1] == "Controls" and { { "a", "Change key" }, { "x", "Alternate key" }, { "lb", "Page" }, { "rb", "Page" }, { "b", "Close" } }
      or PAGES[page][1] == "Pings" and { { "a", "Change" }, { "x", "Alternate key" }, { "lb", "Page" }, { "rb", "Page" }, { "b", "Close" } }
      or { { "left", "Less" }, { "right", "More" }, { "a", "Change" }, { "lb", "Page" }, { "rb", "Page" }, { "b", "Close" } }
  local back = false
  if W.begin("Options", { w = 1300, h = 940, title = picking and ("Button " .. inputLabel(picking)) or "Options", hints = hints }) then
    local x0, y0, x1, y1, cw = W.area()
    local wx, wy = ui.GetWindowPos()
    if speech.keyboard.open then
      if K.draw(speech.keyboard, pad, x0, y0, cw) == "ok" then applySpeechText() end
    elseif speech.confirm then
      W.confirm(speech)
    elseif picking then
      lists.pick = lists.pick or { offset = 0 }
      local visible = math.max(1, math.floor((y1 - y0 + T.px(10)) / T.px(66)))
      local current = pad.binding(picking)
      if lists.pick.want == true then -- opened: the focus on the action the button has now
        lists.pick.want = 1
        for i, a in ipairs(ACTIONS) do
          if current == a[1] or current:gsub("^CMD_", "") == a[1] then lists.pick.want = i + 1 end
        end
      end
      aim(lists.pick, #ACTIONS + 1, visible)
      W.list("pick", lists.pick, #ACTIONS + 1, visible, 56, cw, function(i, rx0, ry0, rx1, ry1)
        local label = i == 1 and "Default" or ACTIONS[i - 1][2]
        local on = i > 1 and (current == ACTIONS[i - 1][1] or current:gsub("^CMD_", "") == ACTIONS[i - 1][1])
        T.textIn(rx0 + T.px(18), ry0, rx1 - T.px(18), ry1, label, on and C.accent or C.text, 0)
      end, function(i)
        pad.set_binding(picking, i == 1 and "" or ACTIONS[i - 1][1])
        picking = nil
        lists[page].want = lists[page].last
      end)
      if W.pressed("b") then back = true end
    else
      if W.pressed("lb") then showPage((page - 2) % #PAGES + 1) end
      if W.pressed("rb") then showPage(page % #PAGES + 1) end
      local top = pageTabs(x0, y0, x1)
      if PAGES[page][1] == "Colors" then
        T.font(19)
        T.draw(x0, top, "Class Colors", C.text)
        T.unfont()
        top = top + T.px(34)
      end
      ui.SetCursorPos(x0 - wx, top - wy)
      local rows = contributedRows(PAGES[page][2](), PAGES[page][3])
      if savedSection ~= PAGES[page][1] then
        savedSection = PAGES[page][1]
        ui.SetSetting("options.section", savedSection)
      end
      lists[page] = lists[page] or { offset = 0 }
      local visible = math.max(1, math.floor((y1 - top + T.px(10)) / T.px(66)))
      aim(lists[page], #rows, visible)
      local focusedRow = W.list("page" .. page, lists[page], #rows, visible, 56, cw, function(i, rx0, ry0, rx1, ry1, focused)
        local r = rows[i]
        if r.note then drawNoticeRow(r, rx0, ry0, rx1, ry1, focused) return end
        if r.cursorCapture and not r.disabled then
          -- Scrolling the row away stops the capture, just like leaving this page.
          API.settings.SetOption("cursor_hotkey_capture", 2)
          ui.RedrawIn(0)
        end
        if r.keyRow then fillKeyRow(r) end
        local labelLeft, labelTop, labelRight = rx0 + T.px(18), ry0, rx0 + cw * 0.5
        if r.addonContext then
          labelTop = ry0 + T.px(22)
          T.font(16)
          T.textIn(labelLeft, ry0 + T.px(2), labelRight, labelTop,
            T.fit(r.addonContext, labelRight - labelLeft), C.dim, 0)
          T.unfont()
        end
        local lw = T.textIn(labelLeft, labelTop, labelRight, ry1, r[1], r.disabled and C.dim or C.text, 0)
        if r.tip and ui.IsItemHovered() and ui.BeginTooltip() then
          ui.PushTextWrapPos(T.px(500))
          ui.TextWrapped(r.tip)
          ui.PopTextWrapPos()
          ui.EndTooltip()
        end
        if r.ext then -- a Hailstone extension, not an original setting
          T.font(18)
          T.textIn(rx0 + T.px(30) + lw, ry0, rx0 + cw * 0.5, ry1, EXT_TAG, C.dim, 0)
          T.unfont()
        end
        local vx1 = rx1 - T.px(18)
        local midY = (ry0 + ry1) / 2
        if r.classId then
          local red, green, blue = API.settings.ClassColor(r.classId)
          if red then G.swatch(vx1 - T.px(36), midY - T.px(14), vx1, midY + T.px(14), red, green, blue) end
          return
        end
        if r.swatch then -- keep the hex value readable even when the chosen colour matches the background
          local rgb = r.swatch
          G.swatch(vx1 - T.px(36), midY - T.px(14), vx1, midY + T.px(14),
            (rgb >> 16 & 0xff) / 255, (rgb >> 8 & 0xff) / 255, (rgb & 0xff) / 255)
          vx1 = vx1 - T.px(50)
        end
        local geo = rowGeometry[i] or {}
        rowGeometry[i] = geo
        geo.chipX0, geo.chipX1, geo.leftX, geo.rightX = nil, nil, nil, nil
        geo.rowX0, geo.rowY0, geo.rowX1, geo.rowY1 = rx0, ry0, rx1, ry1
        if r.test then -- the Sounds page: a Test chip, so the mouse can test without A
          local cx0 = rx0 + cw * 0.5
          geo.chipX0, geo.chipX1 = cx0, cx0 + T.px(TEST_CHIP_W)
          T.rect(cx0, ry0 + T.px(CHIP_INSET), geo.chipX1, ry1 - T.px(CHIP_INSET), focused and C.accent or C.sunken, 1, T.px(8))
          T.textIn(cx0, ry0, geo.chipX1, ry1, TEST_LABEL, focused and C.onAccent or C.text, 0.5)
        end
        if r[3] then -- arrows either side of the value
          geo.rightX = vx1 - T.px(6)
          T.triangle("right", geo.rightX, midY, T.px(7), focused and C.accent or C.dim, 1)
          vx1 = vx1 - T.px(26)
        end
        local tw = T.textIn(rx0 + cw * 0.5, ry0, vx1, ry1, T.fit(r[2], vx1 - rx0 - cw * 0.5), r.valueColor or (r[3] and C.text or C.dim), 1)
        if r[3] then
          geo.leftX = vx1 - tw - T.px(16)
          T.triangle("left", geo.leftX, midY, T.px(7), focused and C.accent or C.dim, 1)
          if r.option == "group_indicator_size" then
            local last = math.min(rx1 - T.px(164), geo.leftX - T.px(36))
            local first = math.max(labelRight, last - T.px(320))
            if last - first >= T.px(60) then indicatorScaleSlider(r, first, last, midY) end
          end
        end
        if focused and r[3] then
          if pad.menuPressed("left") then r[3](-1) end
          if pad.menuPressed("right") then r[3](1) end
        end
        if ui.IsItemClicked(ui.Mouse.Right) and r[3] then r[3](-1) end
      end, function(i)
        local r = rows[i]
        if r.action then API.contributions.Activate(OW, r.contribution.owner, r.contribution.id) return end
        if r.disabled then return end -- (a plugin's contribution holds the setting)
        if r.pick then picking = r.pick lists.pick = { offset = 0, want = true } return end
        if r.classId then API.settings.ClassColorPick(r.classId) return end
        -- W.list calls this once per click of the row's button: ImGui's press and release over it (the mouse; so
        -- IsMouseReleased is true this frame) or the pad's A (nav activation). One call, one action.
        -- A release counts only with the mouse over this row, so a stray release in the frame of the pad's A is not
        -- a click on it.
        local mx, my = ui.GetMousePos()
        local byMouse = ui.IsMouseReleased(ui.Mouse.Left) and V.overRow(rowGeometry[i], mx, my)
        if byMouse and r.scaleRelease then return end -- a drag must not also advance the row
        local target = byMouse and V.clickTarget(rowGeometry[i], mx, T.px(ARROW_HIT)) or nil
        V.perform(r, V.activation(r, byMouse and "mouse" or "pad", target), API.settings.PlaySoundTest)
      end, function(i)
        local r = rows[i]
        return r.key or (r.option and "setting:" .. r.option)
      end)
      if focusedRow then lists[page].last = focusedRow end
      -- X on a command: the keyboard's next key becomes its alternate key
      if focusedRow and rows[focusedRow].keyRow and W.pressed("x") then
        API.windows.ListClick(OW, rows[focusedRow].keyList, rows[focusedRow].keyRow, "left", 2)
      end
    end
  end
  local closed = W.back(W.finish(), speech, speech.keyboard)
  if speech.wasModal then lists[page].want = lists[page].last end
  if picking and (back or closed) then
    picking = nil
    lists[page].want = lists[page].last -- back on the button's row
  elseif closed and PAGES[page][1] == "Interface" and (API.settings.Option("cursor_hotkey_capture") or 0) > 0 then
    API.settings.SetOption("cursor_hotkey_capture", 0)
  elseif closed then
    -- a key still waited for is not taken from the game once the window is gone (column 0: no capture)
    if PAGES[page][1] == "Controls" and (API.windows.ListInfo(OW, KEYS_LIST) or 0) > 0 then
      API.windows.ListClick(OW, KEYS_LIST, 0, "left", 0)
    end
    API.windows.Show(OW, false)
  end
end)
