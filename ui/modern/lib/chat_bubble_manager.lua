-- The native settings record is authoritative. This page owns only its preview scene, interaction and cached layout.
local API = hs.UI
local M = {}
local function rgba(value, alpha)
  return (value >> 16 & 255) / 255, (value >> 8 & 255) / 255, (value & 255) / 255, alpha or 1
end

local function fill(x, y, w, h, color, radius, alpha)
  local r, g, b, a = rgba(color, alpha)
  ui.DrawRectFilled(x, y, x + w, y + h, r, g, b, a, radius or 0)
end

local function outline(x, y, w, h, color, radius, alpha)
  local r, g, b, a = rgba(color, alpha)
  ui.DrawRect(x, y, x + w, y + h, r, g, b, a, radius or 0, 1)
end

local ink, muted, accent = 0xe8edf5, 0xa7b7ca, 0x8fcff5
local surface, line, inset, selected = 0x192433, 0x314153, 0x131d2a, 0x25364a
local function text(x, y, value, color, alpha)
  local r, g, b, a = rgba(color or ink, alpha)
  ui.DrawText(x, y, r, g, b, a, value)
end

local function button(id, x, y, w, h)
  ui.SetCursorScreenPos(x, y)
  return ui.Button(id, w, h)
end

local function frame(x, y, w, h, s)
  fill(x, y, w, h, surface, 6 * s)
  outline(x, y, w, h, line, 6 * s)
end

local sections = { "Appearance", "Sources", "Behavior", "Visibility" }
local sceneLabels = { "Town conversation", "Long message", "Busy scene", "In combat", "Obstructed view", "NPC Say dialogue" }
local npcScene = #sceneLabels
local presetValues, presetLabels = { "classic", "color", "contrast", "custom" },
  { "Classic dark", "Channel outlines", "High contrast", "Custom" }
local colorValues, colorLabels = { "neutral", "channel", "class" }, { "Custom color", "By channel", "By class" }
local longValues, longLabels = { "expand", "wrap", "clip" },
  { "Compact · expand on hover or tap", "Wrap onto multiple lines", "Always one line" }
local stackValues, stackLabels = { "replace", "stack" }, { "Replace previous bubble", "Stack up to two bubbles" }
local overlapValues, overlapLabels = { "shift", "hide" }, { "Move them apart", "Hide the lower-priority bubble" }
local channels = {
  { "Say", "channelSay", 0xd4e7f6 }, { "Group", "channelGroup", 0x87d7f0 },
  { "Guild", "channelGuild", 0xa8eaa2 }, { "Raid", "channelRaid", 0xffc78e },
  { "Shout", "channelShout", 0xfda3b0 }, { "Tell", "channelTell", 0xc7b5ff },
  { "Emotes", "channelEmote", 0xf8da9b }, { "OOC", "channelOOC", 0xa3d5ff },
}
local actor = {
  { name = "Brannoc", badge = "50 WAR", key = "own", distance = 0, x = .66, y = .417, color = 0xeac694 },
  { name = "Guard Bob", badge = "10 WAR", key = "npcs", distance = 42, x = .303, y = .467, color = 0xeac694 },
  { name = "Mira's warder", badge = "45 BST", key = "pets", distance = 51, x = .40, y = .40, color = 0xe6cba4 },
  { name = "Mira", badge = "65 CLR", key = "players", distance = 42, x = .303, y = .467, color = 0xe6e2fc },
}
-- Newest first among messages from the same speaker. The speaker order breaks crowd ties by distance.
local scenes = {
  { { 1, 1, "We're heading west after we grab supplies. Meet us by the north gate in five." },
    { 4, 1, "I'll meet you there." } },
  { { 1, 1, "I'll let the others know." },
    { 4, 1, "Take the road past the aqueduct. At the crossroads, look for the stone marker on your left." } },
  { { 1, 7, "Brannoc waves." }, { 1, 8, "A group is forming at the docks." }, { 1, 5, "Anyone heading west?" },
    { 1, 4, "Meet by the gate." }, { 1, 3, "Good to see everyone." }, { 1, 2, "Ready when you are." },
    { 1, 1, "I'm at the north gate." }, { 4, 6, "I saved you a spot." }, { 4, 1, "Has anyone seen Tolan?" },
    { 4, 1, "The docks are still open." }, { 3, 1, "At your side, master." } },
  { { 1, 1, "I've got it. Stay behind me." }, { 4, 1, "Get back from the gate!" } },
  { { 1, 1, "Can you hear me from there?" }, { 4, 1, "The entrance is on the other side.", true } },
  { { 1, 1, "Hail, Guard Bob." }, { 2, 1, "Welcome, traveler. The road through the east gate leads to the aqueduct." } },
}
local settingLabels = {
  size = "Text size", width = "Max width", opacity = "Background opacity", lines = "Max wrapped lines",
  offset = "Height above speaker", duration = "Duration", fade = "Fade out", distance = "Max distance",
  limit = "Screen limit",
}
local units = { size = " px", width = " px", opacity = "%", offset = " px", duration = " s", fade = " s", distance = " units" }
local settingIds, channelIds, extraChannels = {}, {}, {}
for key, label in pairs(settingLabels) do settingIds[key] = "##" .. label end
for i, channel in ipairs(channels) do
  channelIds[i] = "##" .. channel[1]
  if i > 1 then extraChannels[channel[2]] = true end
end

local view, displayValues = {}, {}
local revision, scene, section = nil, 1, 1
local previewDirty, geometryW, geometryH, geometryScale = true
local replayUntil, previewExpired, pinned = nil, false, nil
local selectedMessages, delivered, cells, cellCount = {}, {}, {}, 0
local supportsArt = API.Supports("assets", "InterfaceImageByHash")
-- The packaged scene is immutable. The content cache avoids checking the file on each redraw and reacquires it after texture loss.
local previewArt = "assets/7d7d142a4934744c61a9f57891c19ecd1074b69719a5835517d70135aa906171.png"

local function indexOf(values, value)
  for i, entry in ipairs(values) do if entry == value then return i end end
  return 1
end

local function menu(id, selectedIndex, options, x, y, w)
  ui.SetCursorScreenPos(x, y)
  ui.SetNextItemWidth(w)
  local choice
  if ui.BeginCombo(id, options[selectedIndex]) then
    for i, option in ipairs(options) do
      if ui.Selectable(option, i == selectedIndex) then choice = i end
    end
    ui.EndCombo()
  end
  return choice
end

local function resetPreview()
  previewDirty, replayUntil, previewExpired, pinned = true, nil, false, nil
  ui.Invalidate()
end

function M.Open()
  revision = nil
  scene = indexOf(sceneLabels, ui.GetSetting("test.bubbles.scene"))
  section = indexOf(sections, ui.GetSetting("test.bubbles.section"))
  resetPreview()
end

local function apply(key, value)
  if API.chat.SetBubbleSetting(key, value) then
    if value == true and extraChannels[key] then scene = 3 end
    if value == true and key == "npcs" then scene = npcScene end
    revision = nil
    resetPreview()
  end
end

local function refresh()
  local nextRevision, fresh = API.chat.BubbleSettings(revision, view)
  if fresh then
    revision, view, previewDirty = nextRevision, fresh, true
    for key in pairs(settingLabels) do
      local value = key == "fade" and string.format("%g", view.fade) or tostring(view[key])
      displayValues[key] = value .. (units[key] or "")
    end
  end
  return view.enabled ~= nil
end

local function dropdown(label, id, key, values, labels, x, y, w, s)
  text(x, y, label, muted)
  local choice = menu(id, indexOf(values, view[key]), labels, x, y + 18 * s, w)
  if choice then apply(key, values[choice]) end
end

local function slider(key, x, y, w, s, minimum, maximum)
  local formatted = displayValues[key]
  text(x, y, settingLabels[key], muted)
  text(x + w - ui.CalcTextSize(formatted), y, formatted, accent)
  ui.SetCursorScreenPos(x, y + 18 * s)
  ui.SetNextItemWidth(w)
  local tenths = key == "fade"
  local value = tenths and math.floor(view.fade * 10 + .5) or view[key]
  local changedValue, changed = ui.SliderInt(settingIds[key], value, minimum, maximum, "")
  if changed then apply(key, tenths and changedValue / 10 or changedValue) end
end

local function check(label, key, x, y)
  ui.SetCursorScreenPos(x, y)
  local value, changed = ui.Checkbox(label, view[key] == true)
  if changed then apply(key, value) end
end

local function colorEdit(label, id, key, x, y, s)
  text(x, y + 4 * s, label, muted)
  ui.SetCursorScreenPos(x + ui.CalcTextSize(label) + 5 * s, y)
  local r, g, b = rgba(view[key])
  local r2, g2, b2, changed = ui.ColorEdit3(id, r, g, b, ui.ColorEditFlags.NoInputs | ui.ColorEditFlags.NoLabel)
  if changed then
    apply(key, (math.floor(r2 * 255 + .5) << 16) | (math.floor(g2 * 255 + .5) << 8) | math.floor(b2 * 255 + .5))
  end
end

local function appearance(x, y, w, s)
  local column = (w - 12 * s) / 2
  local right = x + column + 12 * s
  dropdown("Preset", "##bubble preset", "preset", presetValues, presetLabels, x, y, w, s)
  slider("size", x, y + 47 * s, column, s, 12, 22)
  slider("width", right, y + 47 * s, column, s, 150, 330)
  slider("opacity", x, y + 94 * s, column, s, 45, 100)
  dropdown("Text color", "##bubble text color mode", "colorMode", colorValues, colorLabels, right, y + 94 * s, column, s)
  fill(x, y + 140 * s, w, s, line)
  colorEdit("Background", "##bubble fill", "background", x, y + 147 * s, s)
  colorEdit("Text", "##bubble ink", "textColor", x + .45 * w, y + 147 * s, s)
  colorEdit("Border", "##bubble stroke", "border", x + .73 * w, y + 147 * s, s)
  fill(x, y + 175 * s, w, s, line)
  check("Names", "showName", x, y + 182 * s)
  check("Level & class", "showBadge", x + 77 * s, y + 182 * s)
  check("Tail", "tail", x + 194 * s, y + 182 * s)
end

local function sources(x, y, w, s)
  text(x, y, "Channels")
  for i, channel in ipairs(channels) do
    local cx, cy = x + (i - 1) % 2 * w / 2, y + (20 + 24 * ((i - 1) // 2)) * s
    local key = channel[2]
    check(channelIds[i], key, cx, cy)
    text(cx + 24 * s, cy + 4 * s, channel[1], channel[3])
  end
  y = y + 124 * s
  text(x, y, "Speakers")
  check("My character", "own", x, y + 20 * s)
  check("Nearby players", "players", x + w / 2, y + 20 * s)
  check("NPC Say dialogue", "npcs", x, y + 44 * s)
  check("Pets", "pets", x + w / 2, y + 44 * s)
  text(x, y + 77 * s, "Chat text filters also apply to overhead bubbles.", muted)
end

local function behavior(x, y, w, s)
  local column = (w - 12 * s) / 2
  local right = x + column + 12 * s
  dropdown("Long messages", "##bubble long format", "longMode", longValues, longLabels, x, y, w, s)
  slider("lines", x, y + 47 * s, column, s, 2, 6)
  slider("offset", right, y + 47 * s, column, s, -14, 32)
  slider("duration", x, y + 94 * s, column, s, 2, 12)
  slider("fade", right, y + 94 * s, column, s, 0, 15)
  dropdown("New message from the same speaker", "##bubble message replacement", "stack", stackValues, stackLabels,
    x, y + 141 * s, w, s)
  text(x, y + 190 * s, "Compact shows one line. Expansion uses Max wrapped lines.", muted)
end

local function visibility(x, y, w, s)
  local column = (w - 12 * s) / 2
  slider("distance", x, y, column, s, 15, 160)
  slider("limit", x + column + 12 * s, y, column, s, 1, 10)
  dropdown("When bubbles overlap", "##bubble overlap", "overlap", overlapValues, overlapLabels, x, y + 47 * s, w, s)
  check("Require line of sight", "los", x, y + 98 * s)
  check("Hide during combat", "combat", x, y + 125 * s)
  text(x, y + 162 * s, "Screen limit is 1–10. Nearby speakers get priority.", muted)
end

local panels = { appearance, sources, behavior, visibility }

local function settings(x, y, w, h, s)
  frame(x, y, w, h, s)
  ui.PushFont(3, 17)
  text(x + 12 * s, y + 12 * s, "Chat bubbles")
  ui.PopFont()
  text(x + 12 * s, y + 38 * s, view.enabled and "Enabled for this character." or "Off by default. Sample bubbles are shown in the preview.", muted)
  local tx, ty = x + w - 49 * s, y + 20 * s
  ui.SetCursorScreenPos(tx, ty)
  local toggled = ui.InvisibleButton("Enable chat bubbles", 36 * s, 20 * s, ui.ButtonFlags.EnableNav)
  fill(tx, ty, 36 * s, 20 * s, view.enabled and 0x2c6384 or 0x101a26, 10 * s)
  outline(tx, ty, 36 * s, 20 * s, (ui.IsItemHovered() or ui.IsItemFocused()) and accent or 0x577089, 10 * s)
  ui.DrawCircleFilled(tx + (view.enabled and 26 or 10) * s, ty + 10 * s, 6 * s, rgba(view.enabled and 0xe4f5ff or muted))
  if toggled then apply("enabled", not view.enabled) end

  local tabY, tabWidth = y + 62 * s, (w - 10 * s) / #sections
  fill(x + s, tabY, w - 2 * s, 34 * s, inset)
  for i, title in ipairs(sections) do
    local tabX = x + 5 * s + (i - 1) * tabWidth
    if i == section then fill(tabX, tabY, tabWidth, 33 * s, selected) end
    ui.SetCursorScreenPos(tabX, tabY)
    local pressed = ui.InvisibleButton(title, tabWidth, 34 * s, ui.ButtonFlags.EnableNav)
    text(tabX + (tabWidth - ui.CalcTextSize(title)) / 2, tabY + 9 * s, title, (i == section or ui.IsItemHovered()) and ink or muted)
    if i == section then fill(tabX, tabY + 32 * s, tabWidth, 2 * s, accent) end
    if pressed then
      section = i
      ui.Invalidate()
    end
  end
  fill(x, tabY + 34 * s, w, s, line)
  panels[section](x + 12 * s, tabY + 46 * s, w - 24 * s, s)
end

local function fits(sentence, width)
  return ui.CalcTextSize(sentence) <= width
end

local function shorten(sentence, width)
  if fits(sentence, width) then return sentence end
  local prefix = ""
  for word in sentence:gmatch("%S+") do
    local nextWord = prefix == "" and word or prefix .. " " .. word
    if not fits(nextWord .. "…", width) then break end
    prefix = nextWord
  end
  return prefix .. "…"
end

local function wrap(sentence, width, rows, limit)
  local active, count = "", 0
  for word in sentence:gmatch("%S+") do
    local nextWord = active == "" and word or active .. " " .. word
    if fits(nextWord, width) then active = nextWord
    else
      count = count + 1
      if count == limit then
        rows[count] = shorten(nextWord, width)
        return count
      end
      rows[count] = active ~= "" and active or shorten(word, width)
      active = active ~= "" and word or ""
    end
  end
  rows[count + 1] = active
  return count + 1
end

local function collide(left, top, right, bottom, s)
  for i = 1, cellCount do
    local existing = cells[i]
    if left < existing.left + existing.w + 7 * s and right > existing.left - 7 * s and
        top < existing.top + existing.h + 9 * s and bottom > existing.top - 9 * s then return true end
  end
  return false
end

local function layout(w, h, s)
  if not previewDirty and geometryW == w and geometryH == h and geometryScale == s then return end
  previewDirty, geometryW, geometryH, geometryScale = false, w, h, s
  cellCount = 0
  if scene == 4 and view.combat then return end
  for i = 1, #actor do selectedMessages[i], delivered[i] = 0, nil end
  local maxW = math.min(view.width * s, (w < 480 * s and .44 or .64) * w)
  local padding = 9 * s
  local showSpeaker = view.showName or view.showBadge
  ui.PushFont(3, view.size)
  local _, lineH = ui.CalcTextSize("Mg")
  for _, entry in ipairs(scenes[scene]) do
    if cellCount == view.limit then break end
    local who, channel = actor[entry[1]], channels[entry[2]]
    local sourceAllowed = view[who.key] and (who.key ~= "npcs" or channel[2] == "channelSay")
    if sourceAllowed and view[channel[2]] and who.distance <= view.distance and not (view.los and entry[4]) then
      local previous = selectedMessages[entry[1]]
      if previous < (view.stack == "stack" and 2 or 1) then
        local item = cells[cellCount + 1]
        if not item then
          item = { rows = {} }
          cells[cellCount + 1] = item
        end
        local header, badge = view.showName and who.name or "", view.showBadge and who.badge or nil
        ui.PushFont(3, 11)
        local nameW = header ~= "" and ui.CalcTextSize(header) or 0
        local badgeW = badge and (ui.CalcTextSize(badge) + 6 * s) or 0
        ui.PopFont()
        local headerW = nameW + badgeW + ((nameW > 0 and badgeW > 0) and 6 * s or 0)
        local width = math.min(maxW, math.max(ui.CalcTextSize(entry[3]), headerW) + 2 * padding)
        local inner = width - 2 * padding
        item.rowCount = wrap(entry[3], inner, item.rows, view.lines)
        item.compact, item.header, item.badge = shorten(entry[3], inner), header, badge
        item.nameW, item.badgeW = nameW, badgeW
        item.left = math.max(7 * s, math.min(w - width - 7 * s, who.x * w - width / 2))
        if w < 480 * s then
          item.left = math.max(7 * s, math.min(w - width - 7 * s, item.left + (who.x > .5 and 1 or -1) * .085 * w))
        end
        local shownRows = view.longMode == "wrap" and item.rowCount or 1
        local nameH = showSpeaker and (15 * s) or 0
        item.lineH, item.nameH = lineH, nameH
        item.w, item.h = width, shownRows * lineH + 12 * s + nameH
        item.expanded = false
        local bottom = math.min(h - 12 * s, who.y * h - view.offset * s)
        if previous > 0 then bottom = delivered[entry[1]] - 11 * s end
        bottom = math.max(item.h + 8 * s, bottom)
        local allowShift = view.overlap == "shift" or previous > 0
        while allowShift and bottom - item.h > 12 * s and
            collide(item.left, bottom - item.h, item.left + item.w, bottom, s) do bottom = bottom - 12 * s end
        item.top = bottom - item.h
        if item.top >= 7 * s and not collide(item.left, item.top, item.left + item.w, bottom, s) then
          item.anchor = math.max(item.left + 12 * s, math.min(item.left + item.w - 12 * s, who.x * w))
          item.channel, item.clazz, item.tail = channel[3], who.color, previous == 0
          cellCount = cellCount + 1
          selectedMessages[entry[1]], delivered[entry[1]] = previous + 1, item.top
        end
      end
    end
  end
  ui.PopFont()
end

local function bubble(item, index, x, y, s, alpha)
  local px, py = x + item.left, y + item.top
  local expandable = item.rowCount > 1 and view.longMode == "expand"
  local expanded = false
  local expandedHeight = item.rowCount * item.lineH + 12 * s + item.nameH
  if expandable then
    local hitHeight = (item.expanded or pinned == index) and expandedHeight or item.h
    ui.PushID(index)
    ui.SetCursorScreenPos(px, math.max(y + 5 * s, py + item.h - hitHeight))
    local pressed = ui.InvisibleButton("Expand message", item.w, hitHeight, ui.ButtonFlags.EnableNav)
    if pressed then
      pinned = pinned ~= index and index or nil
      ui.Invalidate()
    end
    expanded = ui.IsItemHovered() or ui.IsItemFocused() or pinned == index
    if expanded ~= item.expanded then
      item.expanded = expanded
      ui.Invalidate()
    end
    ui.PopID()
  end
  local rows = expanded or view.longMode == "wrap"
  local height = rows and expandedHeight or item.h
  local bottom = py + item.h
  py = math.max(y + 5 * s, bottom - height)
  bottom = py + height
  local radius = (view.preset == "contrast" and 4 or 8) * s
  local edgeColor = view.preset == "color" and item.channel or view.border
  local bodyColor = (view.colorMode == "channel" and item.channel) or (view.colorMode == "class" and item.clazz) or view.textColor
  fill(px + 1, py + 2 * s, item.w, height, 0x000000, radius, .42 * alpha)
  fill(px, py, item.w, height, view.background, radius, view.opacity * .01 * alpha)
  outline(px, py, item.w, height, edgeColor, radius, alpha)
  if item.tail and view.tail then
    local tx = x + item.anchor
    ui.DrawTriangleFilled(tx - 7 * s, bottom - 1, tx + 7 * s, bottom - 1, tx, bottom + 8 * s, rgba(edgeColor, alpha))
    ui.DrawTriangleFilled(tx - 6 * s, bottom - 1, tx + 6 * s, bottom - 1, tx, bottom + 6 * s,
      rgba(view.background, view.opacity * .01 * alpha))
  end
  if item.nameH > 0 then
    ui.PushFont(3, 11)
    local nameColor = view.colorMode == "class" and item.clazz or item.channel
    ui.PushClipRect(px + 5 * s, py + 3 * s, px + item.w - 5 * s, py + item.nameH + 6 * s, true)
    if item.header ~= "" then text(px + 9 * s, py + 6 * s, item.header, nameColor, alpha) end
    if item.badge then
      local bx = px + 9 * s + item.nameW + (item.nameW > 0 and 6 * s or 0)
      outline(bx, py + 5 * s, item.badgeW, 13 * s, nameColor, 3 * s, alpha)
      text(bx + 3 * s, py + 5 * s, item.badge, nameColor, alpha)
    end
    ui.PopClipRect()
    ui.PopFont()
  end
  ui.PushFont(3, view.size)
  local baseline = py + item.nameH + 6 * s
  if rows then
    for i = 1, item.rowCount do text(px + 9 * s, baseline + (i - 1) * item.lineH, item.rows[i], bodyColor, alpha) end
  else text(px + 9 * s, baseline, item.compact, bodyColor, alpha) end
  ui.PopFont()
end

local function replayOpacity()
  if previewExpired then return 0 end
  if not replayUntil then return 1 end
  local remaining = replayUntil - ui.Clock()
  if remaining > 0 then
    ui.RedrawIn(remaining)
    return 1
  end
  if view.fade > 0 and -remaining < view.fade then
    ui.RedrawIn(0)
    return 1 + remaining / view.fade
  end
  replayUntil, previewExpired = nil, true
  return 0
end

local function preview(x, y, w, viewH, s)
  local top, bottom = y + 43 * s, y + 43 * s + viewH
  frame(x, y, w, viewH + 91 * s, s)
  text(x + 12 * s, y + 14 * s, "In-game preview")
  if button("Replay messages", x + w - 133 * s, y + 8 * s, 120 * s, 27 * s) then
    replayUntil, previewExpired, pinned = ui.Clock() + view.duration, false, nil
    ui.Invalidate()
  end
  local tex = supportsArt and API.assets.InterfaceImageByHash(previewArt)
  if tex then ui.DrawImage(tex, x + 1, top, x + w - 1, bottom)
  else fill(x + 1, top, w - 2, viewH, 0x263833) end
  fill(x + 9 * s, top + 9 * s, 85 * s, 23 * s, inset, 4 * s, .94)
  text(x + 16 * s, top + 13 * s, "Town square")
  local opacity = replayOpacity()
  layout(w, viewH, s)
  if opacity > 0 then
    ui.PushClipRect(x + 1, top, x + w - 1, bottom, true)
    for i = cellCount, 1, -1 do bubble(cells[i], i, x, top, s, opacity) end
    ui.PopClipRect()
    if cellCount == 0 then
      local message = scene == 4 and view.combat and "Bubbles hidden during combat." or "No nearby speech matches these settings."
      local tw = ui.CalcTextSize(message)
      fill(x + (w - tw) / 2 - 9 * s, top + 38 * s, tw + 18 * s, 25 * s, inset, 4 * s)
      text(x + (w - tw) / 2, top + 43 * s, message)
    end
  end
  text(x + 12 * s, bottom + 15 * s, "Scene", muted)
  local choice = menu("##bubble preview scene", scene, sceneLabels, x + 53 * s, bottom + 8 * s, 162 * s)
  if choice and scene ~= choice then
    scene = choice
    resetPreview()
  end
  local hint = view.longMode == "expand" and "Hover, focus, or tap to expand." or "Replay to preview timing and fade."
  text(x + w - ui.CalcTextSize(hint) - 12 * s, bottom + 15 * s, hint, muted)
end

function M.Draw(x, y, w, s)
  if not refresh() then return y end
  local previewW = math.floor((w - 13 * s) * .587)
  local viewH = math.max(208 * s, math.floor(previewW * .548))
  local panelH = math.max(viewH + 91 * s, 326 * s)
  preview(x, y, previewW, viewH, s)
  settings(x + previewW + 13 * s, y, w - previewW - 13 * s, panelH, s)
  return y + panelH
end

return M
