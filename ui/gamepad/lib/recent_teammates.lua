-- FriendsWindow's third page. The host owns the history, folds, invitations, note and regroup dialogs.
-- Keep one visible range, including each row's token so a moved row can't take someone else's click.
local API = hs.UI
local T = dofile("lib/theme.lua")
local icons = dofile("lib/menuicons.lua")
local C = T.C
local FW = "FriendsWindow"
local R = {}
local views = {
  { "RecentGroups", "By group" },
  { "RecentPlayers", "By player" },
  { "RecentGuilds", "By guild" },
}
local hints = { { "lb", "Previous" }, { "rb", "Next" }, { "y", "View" }, { "a", "Expand / Note" },
  { "x", "Invite / Regroup" }, { "b", "Close" } }
local pickHints = { { "a", "Select" }, { "x", "Send invites" }, { "b", "Cancel" } }
local window = { w = 1400, h = 860, title = "Recent Teammates" }
local primary = { primary = true }
local send = { primary = true, glyph = "x" }
local list, picks = { focusNext = 1 }, {}
local rows, first, revision = {}, 0, nil
local view, picking, clicked, overAction = 1, false, nil, nil
local kb = {}

function R.reset()
  view, revision = 1, nil
  list.offset, list.focusNext = 0, 1
  kb.open, kb.text, kb.prompt = false, "", ""
  for i = #rows, 1, -1 do rows[i] = nil end
end

local function refresh(name, visible)
  -- Guild headers can take the list past 256 rows. Picks are the five other group slots at most.
  first = picking and 0 or (list.offset or 0)
  local size = picking and 5 or visible
  local rev, _, total = API.windows.ListRange(FW, name, first, size, revision, rows)
  if not picking and total and first > 0 and first + size > total then
    -- A fold near the bottom may have removed the entire range.
    first = math.max(0, total - size)
    list.offset = first
    rev, _, total = API.windows.ListRange(FW, name, first, size, nil, rows)
  end
  revision = rev
  return total or 0
end

local function portrait(r, x, y, size)
  local tex, u0, v0, u1, v1, w, h
  if r[6] ~= "" then tex, u0, v0, u1, v1, w, h = API.assets.Animation(r[6]) end
  if not tex or not w or not h or w <= 0 or h <= 0 then
    icons.Draw("Change Appearance", x, y, size * 0.65, C.dim)
    return
  end
  local scale = size / math.max(w, h)
  local dx, dy = w * scale / 2, h * scale / 2
  T.icon(tex, u0, v0, u1, v1, x - dx, y - dy, x + dx, y + dy)
end

local function rowKey(i) return rows[i - first][12] end
local function click(i) clicked = i end

local function drawRow(i, x0, y0, x1, y1)
  local r = rows[i - first]
  local p, mid = T.px(16), (y0 + y1) / 2
  local left, right = x0 + p, x1 - p
  local action = r[11]
  if picking and action == "Invite" then
    local checked = r[13] == "1"
    T.textIn(right - T.px(160), y0, right, y1, checked and "Selected" or "Select", checked and C.accent or C.dim, 1)
  elseif action == "Invite" or action == "Regroup" then
    local ax, ay, by = right - T.px(146), mid - T.px(25), mid + T.px(25)
    local hover = T.mouseOver(ax, ay, right, by)
    if hover then overAction = i end
    T.rect(ax, ay, right, by, C.accent, hover and 0.36 or 0.16, T.px(9))
    T.textIn(ax, ay, right, by, action, C.accent, 0.5)
  else
    T.textIn(right - T.px(160), y0, right, y1, action, C.dim, 1)
  end
  right = right - T.px(164)
  if r[1] ~= "player" then
    if not r.heading then
      r.heading = (r[4] == "open" and "-  " or "+  ") .. r[2] .. "  (" .. r[3] .. ")"
    end
    T.textIn(left, y0, right - T.px(185), y1, r.heading, C.gold, 0)
    T.textIn(right - T.px(180), y0, right, y1, r[9], C.dim, 1)
    return
  end
  if not r.detail then
    local level = r[3] ~= "" and ("Lv. " .. r[3] .. "  ") or ""
    r.detail = level .. r[4]
    r.name = r[7] == "" and r[2] or (r[2] .. "  <" .. r[7] .. ">")
  end
  portrait(r, left + T.px(30), mid, T.px(60))
  left = left + T.px(74)
  local split = left + (right - left) * 0.43
  T.textIn(left, y0 + T.px(7), split - p, mid, r.name, C.text, 0)
  T.font(20)
  T.textIn(left, mid, split - p, y1 - T.px(7), r.detail, T.classColor(tonumber(r[5])) or C.dim, 0)
  local withZone = not picking and view ~= 1
  if withZone then
    T.textIn(split, y0 + T.px(7), right - T.px(170), mid, r[8], C.text, 0)
    T.textIn(right - T.px(165), y0 + T.px(7), right, mid, r[9], C.dim, 1)
  end
  local note = r[10]
  if note ~= "" or not picking then
    T.textIn(split, withZone and mid or y0, right, withZone and y1 - T.px(7) or y1,
      note ~= "" and note or "Add private note", note ~= "" and C.text or C.dim, 0)
  end
  T.unfont()
end

local function roster(W, x, y, w, bottom)
  local state = picking and picks or list
  local name = picking and "RecentPicks" or views[view][1]
  local visible = math.max(1, math.floor((bottom - y + T.px(10)) / (T.px(82) + T.px(10))))
  local total = refresh(name, visible)
  if total == 0 then
    T.textIn(x, y, x + w, bottom, picking and "No teammates available." or "Your recent groups will appear here.", C.dim, 0.5)
    return
  end
  local wx, wy = ui.GetWindowPos()
  ui.SetCursorPos(x - wx, y - wy)
  clicked, overAction = nil, nil
  local focused = W.list(name, state, total, visible, 82, w, drawRow, click, rowKey)
  local invite = not picking and (clicked and clicked == overAction and ui.IsMouseReleased(ui.Mouse.Left)
    or not clicked and focused and W.pressed("x"))
  local i = clicked or (invite and focused)
  if not i then return end
  local r = rows[i - first]
  if invite and r[11] ~= "Invite" and r[11] ~= "Regroup" then return end
  if picking and r[11] ~= "Invite" then return end
  if API.windows.ListActivate(FW, name, r.index, r.token, "left", invite and 1 or 0) and not picking then
    list.focusNext = i - first
    picks.offset, picks.focusNext = 0, 1
  end
end

local function regroup(W, x, y, right, bottom, width)
  roster(W, x, y, width, bottom - T.px(82))
  local count = 0
  for _, r in ipairs(rows) do if r[13] == "1" then count = count + 1 end end
  local slots = tonumber(API.windows.Text(FW, "RecentSlots") or "") or 0
  local wx, wy = ui.GetWindowPos()
  y = bottom - T.px(62)
  local slotText = slots == 1 and " open slot" or " open slots"
  T.textIn(x, y, right - T.px(450), bottom, count .. " selected    " .. slots .. slotText, C.dim, 0)
  ui.SetCursorPos(right - T.px(440) - wx, y - wy)
  if T.button("##recentCancel", "Cancel", T.px(180), T.px(62), nil, W.pad) then
    API.windows.ClickChild(FW, "RecentCancel", "left")
    return
  end
  ui.SameLine()
  local blocked = count == 0 or count > slots
  if T.button("##recentSend", "Send invites", T.px(250), T.px(62), send, W.pad, blocked)
      or (not blocked and W.pressed("x")) then API.windows.ClickChild(FW, "RecentSend", "left") end
end

local function note(W, K, x, y, width)
  if not kb.open then
    K.open(kb, "Only you can see this note. Save an empty note to delete it.", API.windows.Text(FW, "RecentNote"), 180)
  end
  -- K limits bytes and adds ASCII. Allow for multibyte characters already in the note.
  kb.max = 180 + #kb.text - (utf8.len(kb.text) or #kb.text)
  local result = K.draw(kb, W.pad, x, y, width)
  if result == "ok" then
    API.windows.SetText(FW, "RecentNote", kb.text)
    API.windows.ClickChild(FW, "RecentSave", "left")
  elseif result == "cancel" then
    API.windows.ClickChild(FW, "RecentCancel", "left")
  elseif ui.CalcTextSize(kb.text) > (width - T.px(32)) * T.BASE / 24 then
    -- The keyboard's single edit line clips long notes.
    ui.TextWrapped(kb.text)
  end
end

function R.draw(W, K, tabs)
  local dialog = API.windows.Text(FW, "RecentDialog") or ""
  picking = dialog == "regroup"
  local editing = dialog == "note"
  if not editing then kb.open, kb.text = false, "" end
  window.title = editing and "Private note" or picking and "Regroup" or "Recent Teammates"
  window.subtitle = dialog ~= "" and API.windows.Text(FW, "RecentTitle") or "Only you can see your notes."
  window.hints = editing and K.HINTS or picking and pickHints or hints
  if W.begin("Friends", window) then
    local x, y, right, bottom, width = W.area()
    if editing then
      note(W, K, x, y, width)
    elseif picking then
      regroup(W, x, y, right, bottom, width)
    else
      local start = tabs(x, y)
      local wx, wy = ui.GetWindowPos()
      local bw = math.min(T.px(180), (right - start - T.px(20)) / 3)
      ui.SetCursorPos(start - wx, y - wy)
      local to = W.pressed("y") and view % #views + 1 or nil
      for i, v in ipairs(views) do
        if i > 1 then ui.SameLine() end
        if T.button(v[1], v[2], bw, T.px(48), i == view and primary or nil, W.pad) then to = i end
      end
      if to then view, list.offset, list.focusNext = to, 0, 1 end
      roster(W, x, y + T.px(64), width, bottom)
    end
  end
  if W.finish() then
    if dialog ~= "" then API.windows.ClickChild(FW, "RecentCancel", "left")
    else API.windows.Show(FW, false) end
  end
end

return R
