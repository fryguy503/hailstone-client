-- The floating HUD is independent of the Quest Journal and Achievements windows, and keeps its original layout key.
local API = hs.UI
local hud = dofile("lib/hud.lua")
local Q = dofile("lib/task_journal.lua")
local A = dofile("lib/achievement_tracker.lua")
local T = hud.T
local C = T.color
local KEY = "Quest Tracker"
local HEAD, FOOT, PAD = 28, 25, 9
local EMPTY = {}
-- What the tracker shows, in fields: Q.getTracked makes a new list each draw, and a fresh table stored in a file-level
-- local is made old at once (Lua's generational collector), garbage only a major collection frees.
local shown = { watched = EMPTY }
local achievements = EMPTY

local function openJournal(task)
  if not task then API.windows.Show("TaskWnd", true); return end
  if API.tasks.Open(task.id) then
    ui.SetSetting("tasks.section." .. tostring(task.id), "objectives")
    ui.SetSetting("tasks.category", "active")
    Q.invalidate()
  end
end

local function collapseKey(task) return "tasks.tracker.collapsed." .. tostring(task.id) end

local function link(id, x, y, w, h, s, label, tooltip)
  local clicked = T.Hit(id, x, y, x + w, y + h)
  if hud.DragItem() then clicked = false end
  local over = ui.IsItemHovered()
  local _, th = T.TextSize(label, T.font.small)
  T.Text(x, y + (h - th) / 2, label, over and C.text or C.accent, T.font.small)
  if over then ui.SetTooltip(tooltip or label) end
  return clicked
end

local function openAchievements()
  API.windows.Show("AchievementsWnd", true)
end

local function title(collapseId, linkId, fullName, count, key, x, y, w, s)
  local cw = count ~= "" and (T.TextSize(count, T.font.tiny) + 7 * s) or 0
  local collapsed = ui.GetSetting(key) == "1"
  local clicked = T.Hit(collapseId, x, y, x + 17 * s, y + 23 * s)
  local over = ui.IsItemHovered()
  T.Text(x + 6 * s, y + 4 * s, collapsed and ">" or "v", over and C.text or C.muted, T.font.small)
  if over then ui.SetTooltip(collapsed and "Expand objectives" or "Collapse objectives") end
  if clicked then
    collapsed = not collapsed
    ui.SetSetting(key, collapsed and "1" or "0")
  end
  local available = math.max(1, w - 18 * s - cw)
  local name = T.Fit(fullName, available, T.font.small)
  local opened = link(linkId, x + 18 * s, y, available, 23 * s, s, name, fullName)
  if cw > 0 then T.Text(x + w, y + 5 * s, count, C.muted, T.font.tiny, "right") end
  return collapsed, opened
end

local function objective(e, x, w, s)
  local _, y = ui.GetCursorScreenPos()
  local count = ""
  if (tonumber(e.goal) or 0) > 0 then count = tostring(e.count or 0) .. "/" .. tostring(e.goal) end
  local cw = count ~= "" and (T.TextSize(count, T.font.tiny) + 8 * s) or 0
  local wideCount = cw > w / 2
  ui.SetCursorScreenPos(x + 8 * s, y)
  ui.PushTextWrapPos(ui.GetCursorPos() + math.max(1, w - 8 * s - (wideCount and 0 or cw)))
  local color = e.done and C.muted or C.text
  ui.TextColored(color[1], color[2], color[3], 1, e.text or "")
  ui.PopTextWrapPos()
  if e.done then
    local c = C.pet
    ui.DrawLine(x - s, y + 7 * s, x + s, y + 9 * s, c[1], c[2], c[3], 1, 1.5 * s)
    ui.DrawLine(x + s, y + 9 * s, x + 5 * s, y + 4 * s, c[1], c[2], c[3], 1, 1.5 * s)
  else
    ui.DrawCircleFilled(x + 2 * s, y + 7 * s, 1.5 * s, C.faint[1], C.faint[2], C.faint[3], 1)
  end
  local _, after = ui.GetCursorScreenPos()
  if cw > 0 then
    T.Text(x + w, wideCount and after or (y + 1 * s), count, C.muted, T.font.tiny, "right")
    if wideCount then
      local _, th = T.TextSize(count, T.font.tiny)
      after = after + th + 2 * s
      ui.SetCursorScreenPos(x + 8 * s, after)
    end
  end
  if e.zone and e.zone ~= "" then
    ui.SetCursorScreenPos(x + 8 * s, after)
    ui.PushFont(T.font.tiny)
    ui.PushTextWrapPos(ui.GetCursorPos() + math.max(1, w - 8 * s))
    ui.TextColored(C.muted[1], C.muted[2], C.muted[3], 1, e.zone)
    ui.PopTextWrapPos()
    ui.PopFont()
  end
  local _, bottom = ui.GetCursorScreenPos()
  ui.SetCursorScreenPos(x, bottom + 3 * s)
  return bottom + 3 * s
end

local function allObjectives(id, label, tooltip, x, w, s)
  local _, bottom = ui.GetCursorScreenPos()
  local opened = link(id, x + 18 * s, bottom, w - 18 * s, 21 * s, s, label, tooltip)
  ui.SetCursorScreenPos(x, bottom + 25 * s)
  return opened
end

local function quest(task, s)
  local x, y = ui.GetCursorScreenPos()
  local w = ui.GetContentRegionAvail()
  local done, total = Q.stats(task)
  local collapsed, opened = title("##collapse" .. task.id, "##quest" .. task.id, task.title or "Quest",
    done .. "/" .. total, collapseKey(task), x, y, w, s)
  if opened then openJournal(task) end
  ui.SetCursorScreenPos(x, y + 24 * s)
  if collapsed then return end

  if (task.duration or 0) > 0 and task.left ~= nil then
    ui.SetCursorScreenPos(x + 18 * s, select(2, ui.GetCursorScreenPos()))
    ui.TextColored(C.heading[1], C.heading[2], C.heading[3], 1, Q.time(task.left) .. " remaining")
  end

  -- This is a deliberately compact view, not another progression list: only the first three known unfinished
  -- objectives in the game's ordering. The journal retains every hidden row and the server's group boundaries.
  local shown = 0
  for _, e in ipairs(task.objectives or {}) do
    if not e.separator and not e.hidden and not e.done then
      objective(e, x + 18 * s, math.max(1, w - 18 * s), s)
      shown = shown + 1
      if shown == 3 then break end
    end
  end
  if shown == 0 then
    ui.SetCursorScreenPos(x + 18 * s, select(2, ui.GetCursorScreenPos()))
    ui.PushTextWrapPos(0)
    ui.TextColored(C.muted[1], C.muted[2], C.muted[3], 1, "Open the journal for quest details.")
    ui.PopTextWrapPos()
  end
  if allObjectives("##all" .. task.id, "All objectives (" .. total .. ")", "Open this quest in the journal", x, w, s) then
    openJournal(task)
  end
end

local function achievementObjectives(entry, x, w, s)
  local objectives = entry.objectives
  if #objectives <= 3 then
    for _, e in ipairs(objectives) do objective(e, x, w, s) end
    return
  end
  local _, start = ui.GetCursorScreenPos()
  -- Wrapped rows have variable heights. Keep their measured offsets with this snapshot so scrolling a
  -- long list doesn't redraw every objective above and below the child.
  local offsets = entry.offsets
  if not offsets or offsets.width ~= w or offsets.scale ~= s then
    offsets = {width = w, scale = s, [0] = 0}
    for i, e in ipairs(objectives) do offsets[i] = objective(e, x, w, s) - start end
    entry.offsets = offsets
    return
  end
  local _, top = ui.GetWindowPos()
  local _, height = ui.GetWindowSize()
  local first, high = 1, #objectives + 1
  while first < high do
    local mid = (first + high) // 2
    if start + offsets[mid] < top then first = mid + 1 else high = mid end
  end
  ui.SetCursorScreenPos(x, start + offsets[first - 1])
  for i = first, #objectives do
    if start + offsets[i - 1] >= top + height then break end
    objective(objectives[i], x, w, s)
  end
  ui.SetCursorScreenPos(x, start + offsets[#objectives])
end

local function achievement(entry, s)
  local x, y = ui.GetCursorScreenPos()
  local w = ui.GetContentRegionAvail()
  local collapsed, opened = title("##collapseachievement" .. entry.id, "##achievement" .. entry.id,
    entry.name, entry.tracker_count, entry.collapse_key, x, y, w, s)
  if opened then A.open(entry) end
  ui.SetCursorScreenPos(x, y + 24 * s)
  if collapsed then return end
  if entry.toggle_label and allObjectives("##allachievement" .. entry.id, entry.toggle_label,
      entry.expanded and "Show up to three unfinished objectives" or "Show every objective, including completed ones",
      x, w, s) then
    A.toggle(entry)
  end
  achievementObjectives(entry, x + 18 * s, math.max(1, w - 18 * s), s)
end

local OPTS = {
  shown = function()
    return Q.trackerVisible() and (#shown.watched + #achievements > 0 or ui.GetSetting("tasks.tracker.visible") == "1")
  end,
  size = function() return 300, 350 end,
  place = function(W, H, w, h, s)
    return math.max(0, W - w - 18 * s), math.max(0, math.min(280 * s, H - h - 18 * s))
  end,
  resizable = { 220, 100 },
  rollup = true,
  titleHeight = HEAD,
  onClose = function() Q.setTrackerVisible(false) end,
  menu = function()
    if ui.MenuItem("Quest Journal") then openJournal() end
    if ui.MenuItem("Achievements") then openAchievements() end
    if ui.MenuItem("Hide tracker") then Q.setTrackerVisible(false) end
  end,
}

local function draw(x, y, w, h, s)
  local watched = shown.watched
  local count = #watched + #achievements
  local label = T.Fit("Objectives (" .. count .. ")", w - 104 * s, T.font.small)
  T.Text(x + PAD * s, y + 6 * s, label, C.heading, T.font.small)
  local ownLock = ui.GetSetting("hud.lock." .. KEY) == "1"
  local allLocked = ui.GetSetting("hud.locked") == "1"
  if T.Button("##trackerlock", x + w - 91 * s, y + 4 * s, x + w - 45 * s, y + 23 * s, s,
      ownLock and "Unlock" or "Lock", {
        enabled = not allLocked,
        tooltip = allLocked and "All frames are locked; use the frame menu to unlock them"
          or (ownLock and "Unlock tracker position and size" or "Lock tracker position and size"),
      }) then
    ui.SetSetting("hud.lock." .. KEY, ownLock and "0" or "1")
  end
  if T.Button("##trackerroll", x + w - 42 * s, y + 4 * s, x + w - 24 * s, y + 23 * s, s,
      OPTS.rolled and "+" or "-", { tooltip = OPTS.rolled and "Expand tracker" or "Roll up tracker" }) then
    hud.SetRolled(KEY, not OPTS.rolled)
  end
  if OPTS.rolled then return end
  ui.DrawLine(x + PAD * s, y + HEAD * s, x + w - PAD * s, y + HEAD * s, C.ink[1], C.ink[2], C.ink[3], 0.08, 1)

  local wx, wy = ui.GetWindowPos()
  ui.SetCursorPos(x - wx + PAD * s, y - wy + (HEAD + 4) * s)
  ui.PushStyleColor(ui.Col.ChildBg, 0, 0, 0, 0)
  ui.PushStyleVar(ui.StyleVar.WindowPadding, 0, 0)
  ui.BeginChild("##trackedquests", math.max(1, w - PAD * 2 * s), math.max(1, h - (HEAD + FOOT + 10) * s), false)
  ui.PopStyleVar()
  ui.PushFont(T.font.small)
  if count == 0 then
    ui.PushTextWrapPos(0)
    ui.TextColored(C.muted[1], C.muted[2], C.muted[3], 1,
      "No tracked objectives. Use Track in the Quest Journal or Achievements to add one.")
    ui.PopTextWrapPos()
  else
    if #watched > 0 then
      ui.TextColored(C.muted[1], C.muted[2], C.muted[3], 1, "Quests")
      for i, task in ipairs(watched) do
        if i > 1 then ui.Separator() end
        quest(task, s)
      end
    end
    if #achievements > 0 then
      if #watched > 0 then ui.Separator() end
      ui.TextColored(C.gold[1], C.gold[2], C.gold[3], 1, "Achievements")
      for i, entry in ipairs(achievements) do
        if i > 1 then ui.Separator() end
        achievement(entry, s)
      end
    end
  end
  -- Include the last quest's trailing cursor spacing in the child's content extent.
  ui.Dummy(0, 0)
  ui.PopFont()
  ui.EndChild()
  ui.PopStyleColor()

  local fy = y + h - FOOT * s
  ui.DrawLine(x + PAD * s, fy - 3 * s, x + w - PAD * s, fy - 3 * s, C.ink[1], C.ink[2], C.ink[3], 0.08, 1)
  local half = (w - PAD * 2 * s) / 2
  if link("##managequests", x + PAD * s, fy, half, 21 * s, s, "Quest Journal", "Manage tracked quests") then
    openJournal()
  end
  if link("##manageachievements", x + PAD * s + half, fy, half, 21 * s, s,
      "Achievements", "Manage tracked achievements") then openAchievements() end
end

ui.window("Quest Tracker", function()
  if not API.session.InGame() then A.reset(); return end
  -- A hidden tracker reads no quest or achievement progress.
  shown.watched = Q.trackerVisible() and Q.getTracked(Q.tasks()) or EMPTY
  achievements = A.rows()
  hud.Window(nil, KEY, OPTS, draw)
end)
