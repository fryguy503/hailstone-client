-- Click-cast editor state. The bindings belong to the character, only an unsaved edit lives in the pack.
-- Both packs use the same record layout and mouse button numbers (ImGui order).
if modern_click_casting then return modern_click_casting end
local spells = hs.UI.spells
local colors = dofile("lib/theme.lua").color
local M = { view = {}, modifiers = { "Shift", "Ctrl", "Alt" },
  buttons = { [0] = "Left", "Right", "Middle", "Mouse 4", "Mouse 5" } }
modern_click_casting = M

local labels = {}
local function chord(button, mods) return mods * 5 + button end
for mask = 0, 7 do
  local prefix = ""
  for i, name in ipairs(M.modifiers) do
    if mask & (1 << (i - 1)) ~= 0 then prefix = prefix .. name .. " + " end
  end
  for button = 0, 4 do labels[chord(button, mask)] = prefix .. M.buttons[button] end
end

function M.Label(row) return labels[chord(row.button, row.mods)] end

local function keyOwner(button, mods)
  if button >= 2 then return M.view.conflicts[chord(button, mods)] end
end

function M.Active(row)
  return row.gem > 0 and not keyOwner(row.button, row.mods)
end

-- T.Hit allows overlap so Alt+Left can move a frame. Keep the row under that drag
-- handle available for Alt+Middle and side buttons, while still respecting popups.
function M.MemberHovered()
  return ui.IsItemHovered(1 << 8) -- ImGuiHoveredFlags_AllowWhenOverlappedByItem
end

local details = {}
function M.Detail(row)
  if keyOwner(row.button, row.mods) then return "Key conflict" end
  local i = row.gem
  if i == 0 then return "Not memorized" end
  local entry = details[i]
  if not entry or entry.cast ~= row.cast then
    entry = { cast = row.cast, label = string.format("Gem %d  ·  %g s", i, row.cast / 1000) }
    details[i] = entry
  end
  return entry.label
end

-- A tooltip is a preview only. Releasing a bound button on the same member does the casting.
local preview = {}
function M.Preview(info)
  if not ui.BeginTooltip() then return end
  local tex, u0, v0, u1, v1 = spells.Icon(info.icon)
  local size = 38 * ui.GetIO().uiScale
  if tex then ui.Image(tex, size, size, u0, v0, u1, v1) ui.SameLine() end
  local distance = math.floor(info.distance + 0.5)
  if preview.member ~= info.member or preview.id ~= info.id or preview.name ~= info.name then
    preview.member, preview.id, preview.name = info.member, info.id, info.name
    preview.title = info.name .. "  →  " .. info.member
  end
  if preview.cast ~= info.cast or preview.mana ~= info.mana or preview.distance ~= distance then
    preview.cast, preview.mana, preview.distance = info.cast, info.mana, distance
    preview.cost = string.format("%g s  ·  %d mana", info.cast / 1000, info.mana)
    if distance >= 0 then preview.cost = preview.cost .. "  ·  " .. distance .. " units" end
  end
  ui.BeginGroup()
  ui.Text(preview.title)
  ui.TextDisabled(preview.cost)
  ui.EndGroup()
  local c = colors.accent
  ui.TextColored(c[1], c[2], c[3], 1, M.Label(info))
  if info.reason ~= "" then
    c = colors.gold
    ui.SameLine()
    ui.TextColored(c[1], c[2], c[3], 1, info.reason)
  end
  ui.EndTooltip()
end

local function conflict(button, mods, old)
  local owner = keyOwner(button, mods)
  if owner then return "Already assigned to " .. owner .. " in Controls." end
  if button <= 1 then
    if mods == 0 then return button == 0 and "Left-click targets a member." or "Right-click opens the member menu." end
    if mods & 4 ~= 0 then return button == 0 and "Alt + Left moves a frame." or "Alt + Right opens frame options." end
  end
  for _, b in ipairs(M.view.bindings) do
    if b.button == button and b.mods == mods and chord(button, mods) ~= old then
      return "Already assigned to " .. b.name .. "."
    end
  end
end

function M.Change(id, button, mods)
  local d = M.draft
  d.id, d.button, d.mods, M.error = id, button, mods, nil
  d.keyOwner = keyOwner(button, mods)
  d.conflict = conflict(button, mods, d.old)
  ui.Invalidate()
end

function M.Edit(row)
  local s = row or M.view.gems[1]
  if not s then return end
  M.draft = { oldButton = row and row.button or -1, oldMods = row and row.mods or 0,
    old = row and chord(row.button, row.mods) }
  if not row then
    for _, mask in ipairs({ 1, 2, 0, 3, 4, 5, 6, 7 }) do
      for button = 0, 4 do
        if not conflict(button, mask) then return M.Change(s.id, button, mask) end
      end
    end
  end
  M.Change(s.id, row and row.button or 0, row and row.mods or 1)
end

function M.Spell()
  local d = M.draft
  for _, gem in ipairs(M.view.gems) do if gem.id == d.id then return gem end end
  if d.old then
    for _, b in ipairs(M.view.bindings) do
      if b.id == d.id and chord(b.button, b.mods) == d.old then return b end
    end
  end
end

function M.Capture()
  local button, mods = spells.CaptureClickCast()
  if button then M.Change(M.draft.id, button, mods) end
end

function M.Cancel()
  M.draft, M.error = nil, nil
  ui.Invalidate()
end

function M.Save(remove)
  local d = M.draft
  local ok, reason = spells.BindClickCast(d.oldButton, d.oldMods, d.button, d.mods, remove and 0 or d.id)
  if not ok then M.error = reason return end
  M.selected = not remove and chord(d.button, d.mods) or nil
  M.Cancel()
end

function M.Selected(row) return M.selected == chord(row.button, row.mods) end

function M.Enable(enabled, group, raid)
  if not spells.SetClickCasting(enabled, group, raid) then M.error = "Cannot change click casting." else M.error = nil end
end

local WINDOW = "ClickCastingWindow"
local checked, editOnOpen
local function reset()
  M.draft, M.error, M.selected, editOnOpen = nil, nil, nil, nil
end

function M.Close()
  hs.UI.windows.Show(WINDOW, false)
  reset()
end

-- The EQ menu, /clickcast and Options share the native window. Check it even
-- while closed so the menu knows this pack provides the editor.
function M.Visible(shown)
  if not hs.UI.session.InGame() then
    if checked then reset() end
    checked = false
    return false
  end
  if not checked then
    checked = true
    if ui.GetSetting("test.show.ClickCastingWindow") == "1" then
      hs.UI.windows.Show(WINDOW, true)
      editOnOpen = tonumber(ui.GetSetting("test.edit.ClickCastingWindow") or "")
    end
  end
  local owner = M.view.owner
  if not shown(WINDOW) or not spells or not spells.ClickCasting or not spells.ClickCasting(M.view) then
    reset()
    return false
  end
  if owner and owner ~= M.view.owner then reset() end
  local d = M.draft
  if d and d.keyOwner ~= keyOwner(d.button, d.mods) then M.Change(d.id, d.button, d.mods) end
  if editOnOpen and M.view.bindings[editOnOpen] then
    M.Edit(M.view.bindings[editOnOpen])
    editOnOpen = nil
  end
  return true
end

return M
