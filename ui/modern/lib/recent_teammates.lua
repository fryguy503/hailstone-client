-- The Recent teammates page of FriendsWindow. The window model owns the history, collapsed sections,
-- note being edited and invitation choices. A row token ties each action to what the player saw.
local API = hs.UI
local T = dofile("lib/theme.lua")
local S = dofile("lib/social.lua")
local icons = dofile("lib/menuicons.lua")
local C = T.color
local WINDOW = "FriendsWindow"
local GROUP, PLAYER, GUILD, PICKS = "RecentGroups", "RecentPlayers", "RecentGuilds", "RecentPicks"
local views = {
  { GROUP, "By Group", "Group Status" },
  { PLAYER, "By Player", "Change Appearance" },
  { GUILD, "By Guild", "Guild" },
}
local view = GROUP
local small, normal = T.font.small, T.font.normal
local primary, disabled = { primary = true }, { enabled = false }

local function text(id)
  return API.windows.Text(WINDOW, id) or ""
end

local function activate(list, r, column)
  return API.windows.ListActivate(WINDOW, list, r.index, r.token, "left", column)
end

local function fill(x, y, w, h, c, alpha)
  ui.DrawRectFilled(x, y, x + w, y + h, c[1], c[2], c[3], alpha)
end

local function viewBar(s)
  local x, y = ui.GetCursorScreenPos()
  local w = math.min(140 * s, ui.GetContentRegionAvail() / 3)
  ui.PushID("views") -- the scrolling children use the same list names
  for _, v in ipairs(views) do
    local id = v[1]
    if T.Hit(id, x, y, x + w, y + 35 * s, false) then view = id end
    local on = view == id
    local color = on and C.accent or C.muted
    if ui.IsItemHovered() then fill(x, y, w, 35 * s, C.accent, 0.08) end
    if on then fill(x, y + 33 * s, w, 2 * s, color, 1) end
    local labelX = x + 6 * s
    if w >= 100 * s then
      icons.Draw(v[3], x + 14 * s, y + 16 * s, 17 * s, color)
      labelX = x + 30 * s
    end
    T.Text(labelX, y + 9 * s, v[2], color, small)
    if w >= 120 * s then
      local count = text(id)
      fill(x + w - 33 * s, y + 7 * s, 28 * s, 19 * s, color, 0.12)
      T.Text(x + w - 19 * s, y + 10 * s, count, color, T.font.tiny, "center")
    end
    x = x + w
  end
  ui.PopID()
end

-- At most five other players per group. By Guild can exceed a single 256-row range when each player
-- is in a different guild. Rebuild the variable-height row offsets only on a changed range or layout.
local pages, rows = {}, {}
local previous, compact, height
local function readRows(list, narrow)
  local changed = previous ~= list or compact ~= narrow
  local first, n = 0, 0
  repeat
    n = n + 1
    local page = pages[n]
    if not page then page = { rows = {} }; pages[n] = page end
    local rev, data, total = API.windows.ListRange(WINDOW, list, first, 256, page.revision, page.rows)
    if not rev then previous = nil; return false end
    if data then
      page.rows, page.revision = data, rev
      changed = true
    end
    first = first + 256
  until first >= total
  if changed then
    previous, compact, height = list, narrow, 0
    local i = 0
    for p = 1, n do
      for _, r in ipairs(pages[p].rows) do
        i = i + 1
        rows[i] = r
        r.top = height
        if r[1] == "player" then
          height = height + (narrow and list ~= PICKS and 85 or 58)
        else
          height = height + (r[1] == "guild" and 34 or 42)
        end
      end
    end
    for j = i + 1, #rows do rows[j] = nil end
    for j = n + 1, #pages do pages[j] = nil end
  end
  return #rows > 0
end

local function header(list, r, x, y, w, s)
  local group = list == GROUP
  local h = (group and 42 or 34) * s
  local right = x + w - (group and 112 or 0) * s
  if T.Hit("##section", x, y, right, y + h, false) then activate(list, r, 0) end
  fill(x, y, w, h, C.accent, ui.IsItemHovered() and 0.18 or 0.10)
  local mid = y + h / 2
  local a, b = x + 10 * s, mid - 2 * s
  local c = C.muted
  if r[4] == "open" then
    ui.DrawLine(a, b, a + 5*s, b + 5*s, c[1], c[2], c[3], 1, 1.5*s)
    ui.DrawLine(a + 5*s, b + 5*s, a + 10*s, b, c[1], c[2], c[3], 1, 1.5*s)
  else
    ui.DrawLine(a + 3*s, b - 3*s, a + 8*s, mid, c[1], c[2], c[3], 1, 1.5*s)
    ui.DrawLine(a + 8*s, mid, a + 3*s, b + 7*s, c[1], c[2], c[3], 1, 1.5*s)
  end
  icons.Draw(group and "Plot Search" or "Guild", x + 36 * s, mid, 16 * s, C.gold)
  local detail = group and r[9] or (r[3] .. (r[3] == "1" and " teammate" or " teammates"))
  local room = right - x - 70 * s - T.TextSize(detail, small)
  local title = T.Fit(r[2], math.max(1, room), normal)
  local tw = T.Text(x + 51 * s, mid - 8 * s, title, group and C.text or C.heading, normal)
  if room > 0 then T.Text(x + 61 * s + tw, mid - 6 * s, detail, C.muted, small) end
  if title ~= r[2] and ui.IsItemHovered() then ui.SetTooltip(r[2]) end
  if group and T.Button("##regroup", right + 6*s, mid - 14*s, x + w - 6*s, mid + 14*s, s,
      "Regroup", r[11] == "Regroup" and primary or disabled) then activate(list, r, 1) end
end

-- Resolve the installed portrait each draw. The texture cache may retire an old handle.
local function identity(r, x, y, w, s, showGuild)
  local tex, u0, v0, u1, v1
  if r[6] ~= "" then tex, u0, v0, u1, v1 = API.assets.Animation(r[6]) end
  if not T.Icon(x, y + 5*s, 48*s, s, tex, u0, v0, u1, v1) then
    icons.Draw("Change Appearance", x + 24*s, y + 29*s, 25*s, C.muted)
  end
  x, w = x + 56*s, math.max(1, w - 56*s)
  local tag = showGuild and r[7] ~= ""
  T.Text(x, y + (tag and 3 or 10)*s, T.Fit(r[2], w, normal), C.text, normal)
  if tag then
    T.Text(x, y + 21*s, "<" .. T.Fit(r[7], w - 18*s, small) .. ">", C.heading, small)
  end
  local line = y + (tag and 38 or 31)*s
  local lw = 0
  if r[3] ~= "" then lw = T.Text(x, line, "Lv. " .. r[3], C.muted, small) + 7*s end
  if r[4] ~= "" and w - lw > 12*s then
    T.Text(x + lw, line, T.Fit(r[4], w - lw, small), T.ClassColor(tonumber(r[5])) or C.muted, small)
  end
end

local function player(list, r, x, y, w, s, canPick)
  local pick, grouped = list == PICKS, list == GROUP
  local left, right = x + 6*s, x + w - 6*s
  local buttonX = right - (pick and 30 or 82)*s
  local bottom = y + (compact and not pick and 85 or 58)*s
  local clicked = T.Hit("##person", left, y, buttonX - 5*s, bottom, false)
  if ui.IsItemHovered() then
    fill(left, y, buttonX - left - 5*s, bottom - y, C.ink, 0.05)
    if not pick then ui.SetTooltip(r[10] ~= "" and r[10] or "Add a private note") end
  end
  local information = buttonX - left - 10*s
  if pick then
    local checked = r[13] == "1"
    local enabled = r[11] == "Invite" and (checked or canPick)
    identity(r, left, y, information - (enabled and 0 or 84*s), s, true)
    ui.SetCursorScreenPos(buttonX, y + 18*s)
    ui.BeginDisabled(not enabled)
    local _, toggled = ui.Checkbox("##pick", checked)
    ui.EndDisabled()
    if enabled and (clicked or toggled) then activate(list, r, 0) end
    if not enabled then
      local status = r[11] == "Invite" and "Full" or r[11] == "" and "Unavailable" or r[11]
      T.Text(buttonX - 12*s, y + 22*s, status, C.muted, small, "right")
    end
  else
    if clicked then activate(list, r, 0) end
    local preferred = grouped and 265 or list == GUILD and 173 or 236
    local whoW = compact and information or math.min(preferred*s, information * 0.44)
    identity(r, left, y, whoW, s, list ~= GUILD)
    local noteX, noteY = left + whoW + 8*s, y + 22*s
    if compact then noteX, noteY = left, y + 61*s end
    if not grouped then
      local zoneW = math.min(152*s, (buttonX - noteX) * 0.50)
      if compact then
        T.Text(noteX, noteY, T.Fit(r[8] .. " · " .. r[9], zoneW, small), C.muted, small)
      else
        T.Text(noteX, y + 11*s, T.Fit(r[8], zoneW, small), C.text, small)
        T.Text(noteX, y + 31*s, T.Fit(r[9], zoneW, small), C.muted, small)
      end
      noteX = noteX + zoneW + 10*s
    end
    local has = r[10] ~= ""
    local noteW = buttonX - noteX - 29*s
    if has then
      icons.Draw("Quest Journal", noteX + 7*s, noteY + 7*s, 15*s, C.gold)
    else
      T.Text(noteX + 7*s, noteY - 2*s, "+", C.muted, normal, "center")
    end
    if noteW > 15*s then
      -- Fitting a long UTF-8 note creates substrings. A changed list revision already replaces the row.
      if r.noteWidth ~= noteW or r.noteScale ~= s then
        r.noteWidth, r.noteScale = noteW, s
        r.caption = T.Fit(has and r[10] or "Add note", noteW, small)
      end
      T.Text(noteX + 20*s, noteY, r.caption, has and C.text or C.muted, small)
    end
    local label = r[11] == "" and "Invite" or r[11]
    if T.Button("##invite", buttonX, y + 14*s, right, y + 43*s, s, label,
        r[11] == "Invite" and primary or disabled) then activate(list, r, 1) end
  end
  fill(left, bottom - 1, right - left, 1, C.ink, 0.12)
end

local function roster(list, s, slots)
  local selected = 0
  if ui.BeginChild(list, 0, -35*s, false) then
    local x, y = ui.GetCursorScreenPos()
    local w, h = ui.GetContentRegionAvail()
    if readRows(list, w < 520*s) then
      local scroll = ui.GetScrollY()
      local _, viewport = ui.GetWindowSize()
      local first, last = 1, #rows
      while first < last do
        local mid = (first + last + 1) // 2
        if rows[mid].top*s <= scroll then first = mid else last = mid - 1 end
      end
      if list == PICKS then
        for _, r in ipairs(rows) do if r[13] == "1" then selected = selected + 1 end end
      end
      for i = first, #rows do
        local r = rows[i]
        local top = r.top*s
        if top >= scroll + viewport then break end
        ui.PushID(r.index)
        ui.PushID(r[12])
        if r[1] == "player" then player(list, r, x, y + top, w, s, selected < slots)
        else header(list, r, x, y + top, w, s) end
        ui.PopID()
        ui.PopID()
      end
      ui.SetCursorScreenPos(x, y)
      ui.Dummy(1, height*s)
    elseif list == PICKS then
      S.Empty(w, h, "No teammates available to invite.")
    else
      S.Empty(w, h, "No recent teammates yet.", "Players you group with will appear here.")
    end
  end
  ui.EndChild()
  return selected
end

local function controls(s, action, label, enabled)
  local x, y = ui.GetCursorScreenPos()
  local right = x + ui.GetContentRegionAvail()
  if T.Button("##cancel", right - 227*s, y, right - 137*s, y + 29*s, s, "Cancel") then
    API.windows.ClickChild(WINDOW, "RecentCancel", "left")
  elseif T.Button("##confirm", right - 130*s, y, right, y + 29*s, s, label, enabled and primary or disabled) then
    API.windows.ClickChild(WINDOW, action, "left")
  end
end

-- ImGui counts bytes. Keep a pasted overlength draft editable locally until it meets the model's
-- character limit, including if the field loses focus. Never submit an older, shorter draft instead.
local editing, overflow
local function noteEditor(s)
  local title = text("RecentTitle")
  if editing ~= title then editing, overflow = title, nil end
  ui.PushID(title)
  ui.Text("Private note for " .. title)
  ui.Separator()
  ui.SetNextItemWidth(-1)
  local draft, changed = ui.InputTextWithHint("##note", "What do you want to remember?", overflow or text("RecentNote"), 720)
  local length = utf8.len(draft) or 181
  if changed then
    overflow = length > 180 and draft or nil
    if not overflow then API.windows.SetText(WINDOW, "RecentNote", draft) end
  end
  local c = length > 180 and C.danger or C.muted
  ui.TextColored(c[1], c[2], c[3], 1, length .. " / 180")
  ui.SameLine()
  ui.TextDisabled("Only you can see this note.")
  ui.Spacing()
  local x, y = ui.GetCursorScreenPos()
  if T.Button("##clear", x, y, x + 66*s, y + 29*s, s, "Clear") then
    overflow = nil
    API.windows.SetText(WINDOW, "RecentNote", "")
  end
  ui.SetCursorScreenPos(x, y)
  controls(s, "RecentSave", "Save note", length <= 180)
  ui.PopID()
end

local function draw(s)
  local dialog = text("RecentDialog")
  if dialog ~= "note" then editing, overflow = nil, nil end
  if dialog == "note" then
    noteEditor(s)
  elseif dialog == "regroup" then
    local slots = tonumber(text("RecentSlots")) or 0
    ui.Text("Regroup · " .. text("RecentTitle"))
    local selected = roster(PICKS, s, slots)
    local x, y = ui.GetCursorScreenPos()
    T.Text(x, y + 7*s, selected .. " selected · " .. slots .. " open slots", C.muted, small)
    controls(s, "RecentSend", "Invite selected", selected > 0 and selected <= slots)
  else
    viewBar(s)
    roster(view, s, 0)
    S.Caption("Only you can see your notes.")
  end
end

local function reset()
  editing, overflow, view = nil, nil, GROUP
  if previous then
    pages, rows, previous = {}, {}, nil
  end
end

return { draw = draw, reset = reset }
