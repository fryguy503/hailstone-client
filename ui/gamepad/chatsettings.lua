-- Chat Settings (gamepad pack): stands in for the Chat Window Manager (ChatWindowManagerWindow, so /chatmanager and
-- the Chat Log's Settings button open it) and the chat window's menu, which the pad cannot reach. Pages (LB / RB):
--   Tab         the tab being edited (its first row picks it, left / right): name, outgoing channel, language,
--               Always Chat Here, timestamps, font, highlight, the formatting switches, its place (move left / right,
--               to another window, detach), clear and close
--   Filters     which messages the tab receives: a category row, then each kind of message (A sends it here or back
--               to the main tab)
--   Windows     each chat window: rename, tab label size, appearance across its tabs, a new tab, combining it into
--               another window or every other window into it (the chat menu's Combine Chat Windows), close;
--               and a new window. A tab goes back out to a window of its own with the Tab page's Detach.
--   Chat-wide   tell windows, search button, hit reports and the text filters (/filter name)
--   Bubbles     the overhead chat bubbles (hs.UI.chat.BubbleSettings), when the client has them
-- Every edit goes through hs.UI.chat.ManagerAction / SetBubbleSetting, the calls Modern's manager uses; the rows are
-- built again only when the chat's settings revision (or the page, tab or category) changes.
local API = hs.UI
if not API.Supports("chat", "ManagerState") then return end
local T = dofile("lib/theme.lua")
local pad = dofile("lib/pad.lua")
local W = dofile("lib/window.lua")
local K = dofile("lib/keyboard.lua")
local C = T.C

local WINDOW = "ChatWindowManagerWindow"
local hasBubbles = API.Supports("chat", "BubbleSettings") and API.Supports("chat", "SetBubbleSetting")
local PAGES = { "Tab", "Filters", "Windows", "Chat-wide" }
if hasBubbles then PAGES[#PAGES + 1] = "Bubbles" end
local LIST_IDS = {}
for i = 1, #PAGES do LIST_IDS[i] = "chatset" .. i end

local TIMES = { "off", "12h-seconds", "24h-minutes", "24h-seconds" }
local TIME_LABELS = { "Off", "12-hour", "24-hour", "24-hour with seconds" }
local CLASS_LABELS = { "Off", "Abbreviation", "Full name" }
local TAGS = { "Standard", "Full tags", "Short tags" }
local HIT_MODES = { [-1] = "Mixed", [0] = "Normal", [1] = "Abbreviated", [2] = "Number only" }
local TAB_SIZES = {}
for px = 10, 30 do TAB_SIZES[#TAB_SIZES + 1] = px end

local state, revision = {}, -1 -- (-1: no revision read yet; the first may be 0)
local page, tabSlot, category = 1, nil, 0
local rows, rowsFor = {}, nil
local receives, available = {}, {}
local lists = {}
local status = ""
local kb, kbFor = K.new(), nil -- the keyboard and what it types: { action, item } or "text-add"
local ask = {} -- W.confirm's state
local opened = false
local subtitle, subtitleFor = "", ""

local function indexOf(list, value)
  for i, v in ipairs(list) do if v == value then return i end end
  return nil
end
local function step(list, current, dir)
  local i = indexOf(list, current) or (dir > 0 and 0 or 1)
  return list[(i - 1 + dir) % #list + 1]
end

local function run(action, item, value, extra, done)
  local ok, tab, serial = API.chat.ManagerAction(action, item and item.slot or 0, item and item.serial or 0, value, extra)
  status = ok and (done or "Chat settings updated.") or "Could not apply the chat change."
  if ok and tab and serial and (action == "new-tab" or action == "detach" or action == "new-window") then
    tabSlot = tab
  end
  rowsFor = nil
  return ok
end

-- The tabs in display order, each window's in turn (the first row of Tab and Filters steps through them).
local order = {}
local function tabOrder()
  for i = #order, 1, -1 do order[i] = nil end
  for _, window in ipairs(state.windows or {}) do
    for _, slot in ipairs(window.tabs) do
      if state.tabs[slot] then order[#order + 1] = slot end
    end
  end
  return order
end

local function windowOf(tab)
  for _, window in ipairs(state.windows or {}) do
    if window.slot == tab.window then return window end
  end
end

local function tabRow(tab)
  local window = windowOf(tab)
  local label = (window and window.name ~= "" and window.name ~= tab.name) and (window.name .. ": " .. tab.name) or tab.name
  return { "Tab", label, function(dir) tabSlot = step(order, tabSlot, dir); rowsFor = nil end, key = "tab" }
end

local function bool(label, on, set, key) return { label, on and "On" or "Off", function() set(not on) end, key = key } end

local function choice(label, values, labels, current, set, key)
  local i = indexOf(values, current) or 1
  return { label, labels and labels[i] or tostring(values[i]), function(dir)
    set(values[(i - 1 + dir) % #values + 1])
  end, key = key }
end

local function byId(list, id, index)
  for i, entry in ipairs(list or {}) do
    if entry.id == id and (index == nil or (entry.index or 0) == index) then return i end
  end
end

local function entryRow(label, list, current, field, set, key)
  if not list or #list == 0 then return { label, "-", key = key } end
  local i = current or 1
  local text = field and list[i][field] or list[i]
  return { label, current and text or "-", function(dir) set(list[(i - 1 + dir) % #list + 1]) end, key = key }
end

local function askFor(text, action) ask.confirm = { text, action } end
local function keys(prompt, text, purpose)
  kbFor = purpose
  K.open(kb, prompt, text or "", 64)
end

-- A window edit changes one setting on every current tab. A nil field means their choices differ.
local function appearanceRows(out, item, window)
  local time = indexOf(TIMES, item.time)
  out[#out + 1] = { window and "   Timestamps (all tabs)" or "Timestamps", TIME_LABELS[time] or "Mixed", function(dir)
    run(window and "window-time" or "time", item, step(TIMES, item.time, dir))
  end, key = window and "wtime:" .. item.slot or "time" }
  local sizes = state.fontSizes
  local at = byId(sizes, item.font)
  local size = at and sizes[at]
  local label = size and string.format("%d px%s (style %d)", size.size, size.bold and " bold" or "", size.id) or "Mixed"
  if size and size.id >= 8 and (not item.main or (window and #item.tabs > 1)) then
    label = label .. " · resets outside Main at login"
  end
  out[#out + 1] = { window and "   Font size (all tabs)" or "Font size", label, function(dir)
    local from = at or (dir > 0 and 0 or 1)
    if #sizes > 0 then run(window and "window-font" or "font", item, sizes[(from - 1 + dir) % #sizes + 1].id) end
  end, key = window and "wfont:" .. item.slot or "font" }
  if state.faces and #state.faces > 0 then
    local face = item.face == "" and "Default" or item.face
    out[#out + 1] = { window and "   Font face (all tabs)" or "Font face",
      face == "Default" and "UI default" or face or "Mixed", function(dir)
        local f = step(state.faces, face, dir)
        run(window and "window-face" or "face", item, f == "Default" and "" or f)
      end, key = window and "wface:" .. item.slot or "face" }
  end
  local highlight = item.highlight
  out[#out + 1] = { window and "   Highlight new messages (all tabs)" or "Highlight new messages",
    highlight == nil and "Mixed" or highlight and "On" or "Off", function()
      run(window and "window-highlight" or "highlight", item, not highlight)
    end, key = window and "whighlight:" .. item.slot or "highlight" }
end

-- ---------------------------------------------------------------- pages
local function tabPage(out, tab)
  out[#out + 1] = tabRow(tab)
  out[#out + 1] = { "Rename", tab.name, press = function() keys("Tab name", tab.name, { "rename-tab", tab }) end,
    key = "rename" }
  local current = byId(state.channels, tab.channel, tab.channel == 20 and tab.channelIndex or nil)
  if not current and tab.tell then
    out[#out + 1] = { "Outgoing channel", "Tell", key = "channel" }
  else
    out[#out + 1] = entryRow("Outgoing channel", state.channels, current, "name", function(c)
      run("channel", tab, c.id, c.index)
    end, "channel")
  end
  out[#out + 1] = entryRow("Language", state.languages, byId(state.languages, tab.language), "name", function(l)
    run("language", tab, l.id)
  end, "language")
  out[#out + 1] = bool("Always Chat Here", tab.always, function(on) run("always", tab, on) end, "always")
  appearanceRows(out, tab, false)
  out[#out + 1] = bool("Show level", tab.showLevel, function(on) run("showLevel", tab, on) end, "showLevel")
  out[#out + 1] = choice("Class", CLASS_LABELS, nil, tab.classLabel, function(v) run("classLabel", tab, v) end, "class")
  out[#out + 1] = bool("Class colours", tab.classColor, function(on) run("classColor", tab, on) end, "classColor")
  out[#out + 1] = bool("Mark mentions of you", tab.mentions, function(on) run("mentions", tab, on) end, "mentions")
  out[#out + 1] = choice("Channel tags", TAGS, nil, tab.tags, function(v) run("tags", tab, v) end, "tags")
  local window = windowOf(tab)
  if window then
    local at = indexOf(window.tabs, tab.slot) or 1
    out[#out + 1] = { "Position in window", at .. " of " .. #window.tabs, function(dir)
      if (dir < 0 and at > 1) or (dir > 0 and at < #window.tabs) then run("reorder", tab, dir) end
    end, key = "reorder" }
    local others = {}
    for _, w in ipairs(state.windows) do if w.slot ~= window.slot then others[#others + 1] = w end end
    for _, w in ipairs(others) do
      out[#out + 1] = { "Move to window", w.name, press = function()
        run("move-tab", tab, w.slot, w.serial, "Tab moved.")
      end, key = "move:" .. w.slot }
    end
    if #window.tabs > 1 then
      out[#out + 1] = { "Detach to a new window", "", press = function() run("detach", tab, nil, nil, "Tab detached.") end,
        key = "detach" }
    end
    out[#out + 1] = { "New tab in this window", "", press = function() run("new-tab", window, nil, nil, "Tab added.") end,
      key = "newtab" }
  end
  out[#out + 1] = { "Clear the tab's text", "", press = function()
    askFor("Clear the messages in this tab?", function() run("clear", tab, nil, nil, "Tab cleared.") end)
  end, key = "clear" }
  if not tab.main then
    out[#out + 1] = { "Close the tab", "", press = function()
      askFor("Close this tab? Its filters go to the main tab.", function() run("close-tab", tab, nil, nil, "Tab closed.") end)
    end, key = "close" }
  end
end

local function filtersPage(out, tab)
  out[#out + 1] = tabRow(tab)
  local cats = state.categories or {}
  local ci = byId(cats, category) or 1
  out[#out + 1] = { "Messages", cats[ci] and cats[ci].name or "-", function(dir)
    if #cats > 0 then category = cats[(ci - 1 + dir) % #cats + 1].id; rowsFor = nil end
  end, key = "category" }
  local here, there = API.chat.ManagerFilters(tab.slot, tab.serial, category, "", receives, available)
  local function add(entry, isHere)
    out[#out + 1] = { entry.name, isHere and "Here" or ("In " .. (entry.destination or "?")), press = function()
      run("filter", tab, entry.id, not isHere)
    end, key = "filter:" .. entry.id }
  end
  for _, entry in ipairs(here or {}) do add(entry, true) end
  for _, entry in ipairs(there or {}) do add(entry, false) end
end

-- The window each window's Combine into row points at (left / right picks it), by window slot.
local combineTo = {}

local function combineRows(out, window, name)
  local others = {}
  for _, w in ipairs(state.windows) do if w.slot ~= window.slot then others[#others + 1] = w end end
  if #others == 0 then return end
  local at = 1
  for i, w in ipairs(others) do if w.slot == combineTo[window.slot] then at = i end end
  local into = others[at]
  out[#out + 1] = { "   Combine into", into.name ~= "" and into.name or ("Window " .. into.slot), function(dir)
    combineTo[window.slot] = others[(at - 1 + dir) % #others + 1].slot
    rowsFor = nil
  end, press = function()
    run("combine-window", window, into.slot, into.serial, "Windows combined.")
  end, key = "wcombine:" .. window.slot }
  out[#out + 1] = { "   Combine every window into this one", "", press = function()
    askFor("Move every other window's tabs into " .. name .. "?", function()
      local moved = false
      for _, w in ipairs(others) do moved = run("combine-window", w, window.slot, window.serial) or moved end
      if moved then status = "Windows combined." end
    end)
  end, key = "wcombineall:" .. window.slot }
end

local function windowsPage(out)
  for _, window in ipairs(state.windows or {}) do
    local name = window.name ~= "" and window.name or ("Window " .. window.slot)
    out[#out + 1] = { name, "Rename", press = function() keys("Window name", window.name, { "rename-window", window }) end,
      key = "wrename:" .. window.slot, heading = true }
    local size = window.size or 13
    out[#out + 1] = { "   Tab label size", size .. " px", function(dir)
      run("size", window, step(TAB_SIZES, size, dir))
    end, key = "wsize:" .. window.slot }
    appearanceRows(out, window, true)
    out[#out + 1] = { "   New tab", "", press = function() run("new-tab", window, nil, nil, "Tab added.") end,
      key = "wtab:" .. window.slot }
    combineRows(out, window, name)
    if not window.main then
      out[#out + 1] = { "   Close the window", "", press = function()
        askFor("Close " .. name .. " and its tabs?", function() run("close-window", window, nil, nil, "Window closed.") end)
      end, key = "wclose:" .. window.slot }
    end
  end
  out[#out + 1] = { "New chat window", "", press = function() run("new-window", nil, nil, nil, "Window added.") end,
    key = "newwindow" }
end

local function chatWidePage(out)
  out[#out + 1] = bool("Use tell windows", state.tells, function(on) run("tells", nil, on) end, "tells")
  if state.showSearchButton ~= nil then
    out[#out + 1] = bool("Show search button", state.showSearchButton, function(on)
      run("search-button", nil, on)
    end, "search-button")
  end
  for _, which in ipairs({ { "melee", "Melee hit reports" }, { "spells", "Spell hit reports" } }) do
    local mode = state[which[1]] or 0
    out[#out + 1] = { which[2], HIT_MODES[mode] or "Mixed", function(dir)
      run(which[1], nil, (math.max(0, mode) + dir) % 3)
    end, key = which[1] }
  end
  if state.textAvailable then
    out[#out + 1] = bool("Hide lines matching a text filter", state.textEnabled, function(on)
      run("text-enabled", nil, on)
    end, "text-enabled")
    for _, phrase in ipairs(state.textFilters or {}) do
      out[#out + 1] = { "   " .. phrase, "A: remove", press = function() run("text-remove", nil, phrase) end,
        key = "text:" .. phrase }
    end
    out[#out + 1] = { "Add a text filter", "", press = function() keys("Hide lines containing", "", "text-add") end,
      key = "text-add" }
  end
end

-- ---------------------------------------------------------------- bubbles
local bubble, bubbleRevision = {}, -1
local BUBBLE_BOOLS = {
  { "Chat bubbles", "enabled" },
  { "Say", "channelSay" }, { "Group", "channelGroup" }, { "Guild", "channelGuild" }, { "Raid", "channelRaid" },
  { "Shout", "channelShout" }, { "Tell", "channelTell" }, { "Emotes", "channelEmote" }, { "OOC", "channelOOC" },
  { "My character", "own" }, { "Nearby players", "players" }, { "NPC Say dialogue", "npcs" }, { "Pets", "pets" },
  { "Names", "showName" }, { "Level and class", "showBadge" }, { "Tail", "tail" },
  { "Require line of sight", "los" }, { "Hide during combat", "combat" },
}
local BUBBLE_CHOICES = {
  { "Style", "preset", { "classic", "color", "contrast", "custom" },
    { "Classic dark", "Channel outlines", "High contrast", "Custom" } },
  { "Colour", "colorMode", { "neutral", "channel", "class" }, { "Custom colour", "By channel", "By class" } },
  { "Long messages", "longMode", { "expand", "wrap", "clip" }, { "Compact, expand on hover", "Wrap", "One line" } },
  { "Several messages", "stack", { "replace", "stack" }, { "Replace the previous bubble", "Stack up to two" } },
  { "Overlapping bubbles", "overlap", { "shift", "hide" }, { "Move them apart", "Hide the lower-priority one" } },
}
-- label, key, lowest, highest, step, unit (the client's ranges, app/lua_ui_chat_bubbles.cpp)
local BUBBLE_RANGES = {
  { "Text size", "size", 12, 22, 1, " px" }, { "Max width", "width", 150, 330, 10, " px" },
  { "Background opacity", "opacity", 45, 100, 5, "%" }, { "Max wrapped lines", "lines", 2, 6, 1, "" },
  { "Height above speaker", "offset", -14, 32, 2, " px" }, { "Duration", "duration", 2, 12, 1, " s" },
  { "Max distance", "distance", 15, 160, 5, " units" }, { "Screen limit", "limit", 1, 10, 1, "" },
}
local BUBBLE_COLOURS = { { "Background", "background" }, { "Text", "textColor" }, { "Border", "border" } }
local CHANNEL_NAMES = { { "red", 16 }, { "green", 8 }, { "blue", 0 } }

local function setBubble(key, value)
  if API.chat.SetBubbleSetting(key, value) then bubbleRevision, rowsFor = -1, nil
  else status = "Could not change the bubble setting." end
end

local function bubblesPage(out)
  local rev, fresh = API.chat.BubbleSettings(bubbleRevision, bubble)
  if fresh then bubbleRevision, bubble = rev, fresh end
  for i, b in ipairs(BUBBLE_BOOLS) do
    out[#out + 1] = bool(i == 1 and b[1] or ("   " .. b[1]), bubble[b[2]] == true, function(on) setBubble(b[2], on) end,
      "b:" .. b[2])
    if i == 1 then
      for _, c in ipairs(BUBBLE_CHOICES) do
        out[#out + 1] = choice(c[1], c[3], c[4], bubble[c[2]], function(v) setBubble(c[2], v) end, "b:" .. c[2])
      end
    end
  end
  for _, r in ipairs(BUBBLE_RANGES) do
    local v = bubble[r[2]] or r[3]
    out[#out + 1] = { r[1], v .. r[6], function(dir) setBubble(r[2], math.max(r[3], math.min(r[4], v + dir * r[5]))) end,
      key = "b:" .. r[2] }
  end
  local fade = bubble.fade or 0
  out[#out + 1] = { "Fade out", string.format("%g s", fade), function(dir)
    setBubble("fade", math.max(0, math.min(15, math.floor(fade * 10 + 0.5) + dir)) / 10)
  end, key = "b:fade" }
  -- each colour by its red, green and blue (16 a step), as the colour picker's bars
  for _, c in ipairs(BUBBLE_COLOURS) do
    local rgb = bubble[c[2]] or 0
    for _, ch in ipairs(CHANNEL_NAMES) do
      local v = (rgb >> ch[2]) & 255
      out[#out + 1] = { c[1] .. " " .. ch[1], tostring(v), function(dir)
        local n = math.max(0, math.min(255, v + dir * 16))
        setBubble(c[2], (rgb & ~(255 << ch[2])) | (n << ch[2]))
      end, key = "b:" .. c[2] .. ch[1], swatch = rgb }
    end
  end
end

-- ---------------------------------------------------------------- the window
local function build()
  local out = rows
  for i = #out, 1, -1 do out[i] = nil end
  local name = PAGES[page]
  tabOrder()
  if not (tabSlot and state.tabs[tabSlot]) then
    tabSlot = GPSTATE.chatSettingsTab or order[1]
    if not (tabSlot and state.tabs[tabSlot]) then tabSlot = order[1] end
  end
  local tab = tabSlot and state.tabs[tabSlot]
  if name == "Tab" and tab then tabPage(out, tab)
  elseif name == "Filters" and tab then filtersPage(out, tab)
  elseif name == "Windows" then windowsPage(out)
  elseif name == "Chat-wide" then chatWidePage(out)
  elseif name == "Bubbles" then bubblesPage(out) end
  if #out == 0 then out[1] = { "No chat window is open", "" } end
end

local function showPage(p)
  page = p
  rowsFor = nil
  lists[p] = lists[p] or { offset = 0 }
  lists[p].focusNext = 1
end

local function pageTabs(x0, y0, x1)
  T.font(19)
  local _, th = ui.CalcTextSize("Ag")
  local h = th + T.px(16)
  local gw = T.glyphWidth(pad, "lb", T.px(28))
  local gw2 = T.glyphWidth(pad, "rb", T.px(28))
  T.glyph(pad, "lb", x0 + gw / 2, y0 + h / 2, T.px(28))
  local x = x0 + gw + T.px(10)
  for i, p in ipairs(PAGES) do
    local w = ui.CalcTextSize(p) + T.px(28)
    T.rect(x, y0, x + w, y0 + h, page == i and C.accent or C.raised, page == i and 0.9 or 1, T.px(10))
    T.textIn(x, y0, x + w, y0 + h, p, page == i and C.onAccent or C.text, 0.5)
    if T.mouseOver(x, y0, x + w, y0 + h) and ui.IsMouseClicked(ui.Mouse.Left) then showPage(i) end
    x = x + w + T.px(8)
  end
  T.glyph(pad, "rb", x + gw2 / 2, y0 + h / 2, T.px(28))
  T.unfont()
  return y0 + h + T.px(18)
end

local function keyboardDone(text)
  local purpose = kbFor
  kbFor = nil
  if purpose == "text-add" then
    if text ~= "" then run("text-add", nil, text, nil, "Text filter added.") end
  elseif type(purpose) == "table" and text ~= "" then
    run(purpose[1], purpose[2], text, nil, "Renamed.")
  end
end

local HINTS = { { "left", "Less" }, { "right", "More" }, { "a", "Change" }, { "lb", "Page" }, { "rb", "Page" },
  { "b", "Close" } }

-- The list's row callbacks, made once (rowWidth: the list's width this frame).
local rowWidth = 0
local function drawRow(i, rx0, ry0, rx1, ry1, isFocused)
  local r = rows[i]
  if not r then return end
  local cw = rowWidth
  T.textIn(rx0 + T.px(18), ry0, rx0 + cw * 0.5, ry1, T.fit(r[1], cw * 0.5 - T.px(24)), r.heading and C.accent or C.text, 0)
  local vx1 = rx1 - T.px(18)
  local midY = (ry0 + ry1) / 2
  if r.swatch then
    local sw = r.swatch
    ui.DrawRectFilled(vx1 - T.px(36), midY - T.px(14), vx1, midY + T.px(14), (sw >> 16 & 255) / 255,
      (sw >> 8 & 255) / 255, (sw & 255) / 255, 1, T.px(6))
    vx1 = vx1 - T.px(48)
  end
  if r[3] then
    T.triangle("right", vx1 - T.px(6), midY, T.px(7), isFocused and C.accent or C.dim, 1)
    vx1 = vx1 - T.px(26)
  end
  local tw = T.textIn(rx0 + cw * 0.5, ry0, vx1, ry1, T.fit(r[2] or "", vx1 - rx0 - cw * 0.5), r[3] and C.text or C.dim, 1)
  if r[3] then T.triangle("left", vx1 - tw - T.px(16), midY, T.px(7), isFocused and C.accent or C.dim, 1) end
  if isFocused and r[3] then
    if pad.menuPressed("left") then r[3](-1) end
    if pad.menuPressed("right") then r[3](1) end
  end
  if ui.IsItemClicked(ui.Mouse.Right) and r[3] then r[3](-1) end
end
local function pressRow(i)
  local r = rows[i]
  if not r then return end
  if r.press then r.press() elseif r[3] then r[3](1) end
end
local function rowKey(i) return rows[i] and rows[i].key end

ui.window("Chat Settings", function()
  if not W.shown(WINDOW) then
    if opened then
      opened, kbFor, ask.confirm, revision, rowsFor, tabSlot = false, nil, nil, -1, nil, nil
      K.cancel(kb)
    end
    return
  end
  if not opened then
    opened, status, tabSlot = true, "", GPSTATE.chatSettingsTab
    local testPage = indexOf(PAGES, ui.GetSetting("test.chatsettings.page")) -- (tests: open on that page)
    if testPage then page = testPage end
    lists[page] = lists[page] or { offset = 0 }
    lists[page].focusNext = 1
  end
  local rev, fresh = API.chat.ManagerState(revision, state)
  if fresh then revision, state, rowsFor = rev, fresh, nil end
  if hasBubbles and PAGES[page] == "Bubbles" then
    local brev = API.chat.BubbleSettings(bubbleRevision)
    if brev ~= bubbleRevision then rowsFor = nil end
  end
  local tab = tabSlot and state.tabs and state.tabs[tabSlot]
  local name = tab and (PAGES[page] == "Tab" or PAGES[page] == "Filters") and tab.name or ""
  if name ~= subtitleFor then subtitleFor, subtitle = name, name ~= "" and ("Editing " .. name) or "" end
  if W.begin("Chat Settings", { w = 1300, h = 940, title = "Chat Settings", subtitle = subtitle,
        hints = kb.open and K.HINTS or HINTS }) then
    local x0, y0, x1, y1, cw = W.area()
    local wx, wy = ui.GetWindowPos()
    if kb.open then
      local r = K.draw(kb, pad, x0, y0, cw)
      if r == "ok" then kb.open = false; keyboardDone(kb.text) elseif r == "cancel" then kb.open = false end
    elseif not W.confirm(ask) then
      if W.pressed("lb") then showPage((page - 2) % #PAGES + 1) end
      if W.pressed("rb") then showPage(page % #PAGES + 1) end
      if rowsFor ~= page then build(); rowsFor = page end
      local top = pageTabs(x0, y0, x1)
      if status ~= "" then
        T.font(18)
        T.textIn(x0, top - T.px(14), x1, top + T.px(14), status, C.dim, 1)
        T.unfont()
        top = top + T.px(20)
      end
      ui.SetCursorPos(x0 - wx, top - wy)
      local list = lists[page] or { offset = 0 }
      lists[page] = list
      local visible = math.max(1, math.floor((y1 - top + T.px(10)) / T.px(66)))
      rowWidth = cw
      local focused = W.list(LIST_IDS[page], list, #rows, visible, 56, cw, drawRow, pressRow, rowKey)
      if focused then list.last = focused end
    end
  end
  if W.back(W.finish(), ask, kb, lists[page]) then API.windows.Show(WINDOW, false) end
end)
