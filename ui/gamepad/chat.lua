-- Chat (gamepad pack): stands in for the chat windows (Chat1: the C++ chat stays off).
--   Chat ticker    the newest lines of the main chat window, bottom left of the HUD (read only, fades when quiet)
--   Chat Log       from the main menu (or Back + Start, or the chat keys: Enter, / ...): the chat windows' lines and
--                  ways to talk without a keyboard: quick-chat phrases and an on-screen keyboard.
--                  LB / RB step through every tab of every chat window (hs.UI.chat.SelectTab, Activate), D-pad up /
--                  down scroll the log and LT / RT page it (on the log; Page Up / Down too), A on the log lists the
--                  links on screen (an item's display, a player's tell / target / invite, a group opened or closed),
--                  X picks where plain text goes (the tab's Channel menu, Shout, or a reply to the last tell).
--                  Tell lists the players to reply to, the friends and the raid members to start a tell to (the
--                  chat window menu's Reply to..., Tell a friend... and Tell a raidmember...).
--                  The keyboard has the lines sent before (Older / Newer) and Reply; Settings opens Chat Settings.
--                  Search chat lists results across tabs without taking the draft or marking tabs read.
-- What is sent goes through the stock chat window (hs.ChatSubmit): its history and the game's command interpreter.
local API = hs.UI
local canSearch = API.Supports("chat", "Search")
local T = dofile("lib/theme.lua")
local pad = dofile("lib/pad.lua")
local W = dofile("lib/window.lua")
local S = dofile("lib/stml.lua")
local K = dofile("lib/keyboard.lua")
local chatlinks = dofile("lib/chatlinks.lua")
local C = T.C
S.LINK = C.chatLink -- (this copy of stml: chat links in the colour made for the chat's page)
local CHAT_GROUP_LINK = 1003
local CHAT_GROUP_TAG = '^<c "#%x+"><a WndNotify="' .. CHAT_GROUP_LINK .. ',(%d+)">'
local CHAT_TIMESTAMP = '^<c "#%x+">%b[] </c>()'

-- The links in a raw line a player can act on (an item, a player's name, an achievement): { message, data, label }.
local LINK_PATTERN = '<a WndNotify="(%d+),([^"]*)"[^>]*>(.-)</a>'
local ACTED = { [27] = true, [1001] = true, [1002] = true }
local function lineLinks(raw)
  if not raw:find("WndNotify", 1, true) then return nil end
  local out
  for kind, data, label in raw:gmatch(LINK_PATTERN) do
    local message = tonumber(kind)
    if ACTED[message] then
      out = out or {}
      out[#out + 1] = { message, data, S.plain(S.parse(label)) }
    end
  end
  return out
end

local function parsed(raw)
  local start = raw:byte(14) == 91 and raw:match(CHAT_TIMESTAMP) or 1 -- '[' after the first colour tag
  local group = raw:match(CHAT_GROUP_TAG, start)
  if not group then
    local line = S.parse(raw, C.chatText)
    line.links = lineLinks(raw)
    return line
  end
  local summary, notices = raw:match("^([^\n]*)\n?(.*)$")
  local line = S.parse(summary, C.chatText, true)
  line.group = group
  line.label = S.plain(line)
  line.messages = {}
  for message in notices:gmatch("[^\n]+") do
    local m = S.parse(message, C.chatText)
    m.links = lineLinks(message)
    line.messages[#line.messages + 1] = m
  end
  return line
end

local cache = {} -- by window slot: { version, tab, lines = { segments }, display = { segments } }
-- The window's lines, parsed; only the lines that came since the last look are asked for and parsed (hs.ChatText's
-- incremental form), unless the window's lines changed otherwise. Players' names come as links (A acts on them).
-- `tab`: the logical slot of the tab that is up; another tab starts the lines afresh.
local function lines(slot, tab)
  local c = cache[slot]
  if not c then
    c = { version = -1, lines = {}, display = {} }
    cache[slot] = c
  end
  if tab and c.tab ~= tab then c.version, c.tab = -1, tab end
  local version, raw, reset, count = API.chat.Text(slot, c.version, true, nil, true, true, true)
  if version and raw and version ~= c.version then
    c.version, c.changed = version, ui.GetTime()
    if reset then c.lines = {} end
    local l = c.lines
    local n = #l
    for _, r in ipairs(raw) do
      n = n + 1
      l[n] = parsed(r)
    end
    local drop = n - math.max(count or n, 0)
    if drop > 0 then
      table.move(l, drop + 1, n, 1)
      for i = n - drop + 1, n do l[i] = nil end
    end
    local display, at = c.display, 0
    for _, line in ipairs(l) do
      at = at + 1
      display[at] = line
      if line.messages then
        for _, message in ipairs(line.messages) do
          at = at + 1
          display[at] = message
        end
      end
    end
    for i = #display, at + 1, -1 do display[i] = nil end
  end
  return c
end

local function pushLineFont(slot, c, size)
  local style, _, channel = API.chat.Info(slot)
  local face = API.chat.FontFace(slot)
  T.chatFont(size, style, face)
  -- Two faces can measure "Wg" alike and still wrap messages at different words.
  local metrics, revision = S.fontKey(), ui.GetIO().fontRevision
  if c.metrics ~= metrics or c.style ~= style or c.face ~= face or c.fontRevision ~= revision then
    c.metrics, c.style, c.face, c.fontRevision = metrics, style, face, revision
    c.fontKey = {}
  end
  return c.fontKey, channel
end

-- The keyboard's button ids, made once (not each frame).
local KEY_IDS = {}
for r, row in ipairs(K.KEYS) do
  KEY_IDS[r] = {}
  for k in ipairs(row) do KEY_IDS[r][k] = "##k" .. r .. "_" .. k end
end
local NO_OPTS = {} -- (T.button only reads its options)
local tickerRows = {}

-- The chat keys (Enter, '/', ...): the text they start with; opens the log with the keyboard on its input.
local typed = nil
local input, inputLinks, inputError = "", {}, nil
local draftSerial
local activeInput
local function editSpans(first, removed, inserted) chatlinks.Edit(inputLinks, first, removed, inserted) end
local inputOpts = {
  colorSpans = function(text) return chatlinks.ColorSpans(inputLinks, text, S.LINK) end,
}
local slotIdx = 1
-- The longest input: the text box's (its 2048-byte buffer, less the NUL). The on-screen keys stop there, as typing
-- in the box does, rather than growing a line the box would cut.
local INPUT_MAX = 2047
local function append(s)
  if #input + #s <= INPUT_MAX then input = input .. s end
end

-- The chat windows, read once a frame (the ticker, the log and a send each want them).
local windowsFrame, windowsList = nil, {}
local function chatWindows()
  local f = ui.GetFrameCount()
  if f ~= windowsFrame then windowsFrame, windowsList = f, API.chat.Windows(windowsList) end
  return windowsList
end
-- The input with its links' tags put back, worked out again only when the input or its links change (the ticker
-- offers it to the chat keys every frame). Editing a label changes the text or drops its tag.
local expandedText, expandedFor, expandedLinks, expandedCount = "", "", nil, 0
local function expandedInput()
  if input ~= expandedFor or not rawequal(inputLinks, expandedLinks) or #inputLinks ~= expandedCount then
    expandedFor, expandedLinks, expandedCount = input, inputLinks, #inputLinks
    expandedText = chatlinks.Expand(inputLinks, input)
  end
  return expandedText
end

-- ---------------------------------------------------------------- ticker
ui.window("Chat Ticker", function()
  if not API.session.InGame() then input, inputLinks, inputError, typed = "", {}, nil, nil; return end
  local shown = W.shown("Chat1")
  local main, mainTab = 1, nil
  local windows = chatWindows()
  for _, window in ipairs(windows) do
    if window.main then
      main = window.slot
      mainTab = window.tabs[window.tab] and window.tabs[window.tab].slot
      break
    end
  end
  if main ~= 1 then shown = W.shown("Chat" .. main) end
  if not shown then return end
  local start, replace
  local text = not draftSerial and expandedInput() or nil
  for index, window in ipairs(windows) do
    start, replace = API.chat.TakeFocus(window.slot, text)
    if start then slotIdx = index; break end
  end
  if start then
    typed = { text = start, replace = replace }
    GPSTATE.chatOpen = true
    -- the pad's Back + Start (its "chat" binding presses the chat key) opens the on-screen keyboard, not a typed line
    GPSTATE.chatByKeyboard = not pad.pressed("chat")
    GPSTATE.chatOpenedFrame = ui.GetFrameCount()
  end
  if GPSTATE.chatOpen then return end
  local c = lines(main, mainTab)
  local n = #c.display
  if n == 0 then return end
  T.frame()
  T.resetFonts()
  local w, h = T.px(640), T.px(250)
  local bottom = T.H - T.px(90)
  -- clear of the cross hotbar: on a narrow screen it comes up over the bar's left end (under the pet, if any)
  local bar, now = GPSTATE.crossBar, ui.GetTime()
  if bar and now - bar.at < 0.5 and T.px(24) + w > bar.x0 - T.px(12) then
    bottom = bar.y0 - T.px(12)
    local pet = GPSTATE.hudPet
    local top = (pet and now - pet.at < 0.5) and pet.y1 + T.px(12) or bottom - h
    h = math.max(T.px(100), math.min(h, bottom - top))
  end
  ui.SetNextWindowPos(T.px(24), bottom - h, ui.Cond.Always)
  ui.SetNextWindowSize(w, h, ui.Cond.Always)
  -- the Options window's Window Transparency and the HUD's fades (lib/theme.lua T.hudAlpha)
  local fade = T.hudAlpha("Chat Ticker", T.px(24), bottom - h, T.px(24) + w, bottom)
  if fade < 1 then ui.PushStyleVar(ui.StyleVar.Alpha, fade) end
  ui.PushStyleVar(ui.StyleVar.WindowPadding, 0, 0)
  ui.PushStyleVar(ui.StyleVar.WindowBorderSize, 0)
  -- a click on it opens the chat with the keyboard on its input (the pad's navigation passes it by)
  local flags = ui.WindowFlags.NoDecoration | ui.WindowFlags.NoBackground | ui.WindowFlags.NoSavedSettings
      | ui.WindowFlags.NoFocusOnAppearing | ui.WindowFlags.NoBringToFrontOnFocus | W.NoNav
  if ui.Begin("Chat Ticker", nil, flags) then
    local x0, y0 = ui.GetWindowPos()
    ui.SetCursorPos(0, 0)
    if ui.InvisibleButton("##ticker", w, h) then
      typed = { text = "", replace = true }
      GPSTATE.chatOpen = true
      GPSTATE.chatByKeyboard = true
    end
    local quiet = ui.GetTime() - (c.changed or 0)
    local alpha = quiet < 15 and 1 or math.max(0.35, 1 - (quiet - 15) / 10)
    local font = pushLineFont(main, c, 19)
    local _, lh = ui.CalcTextSize("Ag")
    -- the newest rows, wrapped, from the bottom up; the panel only as tall as they are
    local all, na = tickerRows, 0
    for i = n, math.max(1, n - 12), -1 do
      local rows = S.rows(c.display[i], w - T.px(28), font)
      for r = #rows, 1, -1 do na = na + 1; all[na] = rows[r] end
      if na * lh > h then break end
    end
    for i = #all, na + 1, -1 do all[i] = nil end
    local used = math.min(h - T.px(12), #all * lh)
    T.rect(x0, y0 + h - used - T.px(20), x0 + w, y0 + h, C.chatBg, alpha, T.px(14))
    local y = y0 + h - T.px(10)
    ui.PushClipRect(x0, y0 + T.px(6), x0 + w, y0 + h, true)
    for _, row in ipairs(all) do
      y = y - lh
      S.drawRow(row, x0 + T.px(14), y, alpha)
      if y < y0 then break end
    end
    ui.PopClipRect()
    T.unfont()
  end
  ui.End()
  ui.PopStyleVar(fade < 1 and 3 or 2)
end)

-- ---------------------------------------------------------------- the log, quick chat and keyboard
local PHRASES = { "Hail", "Hello!", "Thanks!", "Ready", "Not ready", "Incoming!", "Help!", "Follow me", "On my way",
  "Need a break", "Back", "Looking for group", "Yes", "No", "Good fight!", "Bye!" }
-- Commands that need the rest typed: the keyboard opens with the text (/safelock: the locked interface leaves the pad
-- only this window, so its password is typed here).
local STARTS = { { "/safelock ...", "/safelock " } }
-- Plain text goes to the tab's outgoing channel (its Channel menu: Say, Group, Raid, Guild, OOC, Auction and the
-- chat channels joined, set with hs.UI.chat.ManagerAction as the menu does), or, picked for the pad alone, a
-- channel that menu does not have: its command goes before the text.
local ONE_OFF = { { "Shout", "/shout " } }
local prefix, prefixName = nil, nil
local scroll = 0 -- lines up from the newest
local mode = "quick" -- "quick", "keys", or a list on the right: "channel", "tell", "links", "player"
local backMode = "quick" -- where B goes from a list
local shift = false
-- The pad's focus goes to the first phrase or key: when the chat opens with the pad, and when Y switches between
-- the two (the focused button is gone then).
local focusFirst = false
local chatDrawn = -10
local shownLinks, shownCount = {}, 0 -- the links in the lines on screen (newest first), filled as they are drawn
local linkHint = false -- last frame: the focused log showed links, which A lists
local picked = {} -- the links listed, as A found them
local player = nil -- the name whose actions are listed
local sideList = { offset = 0 }
local manager, managerRev = {}, -1 -- (-1: none read yet)
local channelRows = {}
local tellRows = {}
local function focusHere()
  if focusFirst then
    ui.SetKeyboardFocusHere()
    pad.showCursor()
    focusFirst = false
  end
end

-- The window the log shows (LB / RB step through every tab of every window) and the list of windows.
local function currentWindow()
  local windows = chatWindows()
  if slotIdx > #windows then slotIdx = 1 end
  return windows[slotIdx], windows
end

local function stepTab(dir)
  local win, windows = currentWindow()
  if not win then return end
  local wi, t = slotIdx, win.tab + dir
  if t < 1 or t > #win.tabs then
    if #windows == 1 then t = (t - 1) % #win.tabs + 1
    else
      wi = (wi - 1 + dir) % #windows + 1
      win = windows[wi]
      t = dir > 0 and 1 or #win.tabs
    end
  end
  slotIdx = wi
  if t ~= win.tab then API.chat.SelectTab(win.slot, t) end
  API.chat.Activate(win.slot) -- (where Enter and the chat keys go, as a click on a chat window)
  scroll, windowsFrame = 0, nil
end

local function send(text, composed)
  if text == "" then return true end
  local win = currentWindow()
  local slot = win and win.slot or 1
  local p = (text:sub(1, 1) == "/" or not prefix) and "" or prefix
  local expanded, reason = chatlinks.ForSubmit(composed and inputLinks or {}, text, p)
  if not expanded then inputError = reason; return false end
  if composed and draftSerial then
    local up = win and win.tabs[win.tab]
    if not up or up.draftSerial ~= draftSerial or not API.chat.SubmitDraft(draftSerial, expanded) then
      inputError = "The original tab closed or its destination changed. Choose a channel before sending."
      return false
    end
    draftSerial = nil
  else
    API.chat.Submit(slot, expanded)
  end
  inputError = nil
  return true
end

-- Reply: "/tell <the player who told you last> " in the input; again steps to the one before (hs.UI.chat.CycleReply,
-- the Tab key on a /tell line).
local function reply()
  local current = expandedInput()
  local tellLine = current:match("^/[Tt][Ee][Ll][Ll]") or current:match("^/[Rr][Tt][Aa][Rr][Gg][Ee][Tt]")
  local line = API.chat.CycleReply(tellLine and current or "/tell ", false)
  if line then input, inputLinks, inputError = line, {}, nil end
  mode, focusFirst = "keys", true
end

-- The lines sent before (hs.UI.chat.History), into the input.
local function history(older)
  local win = currentWindow()
  local line = API.chat.History(win and win.slot or 1, older)
  if line then
    inputLinks = {}
    input, inputError = chatlinks.Collapse(inputLinks, line), nil
  end
end

local function openList(which)
  if mode == "quick" or mode == "keys" then backMode = mode end
  mode = which
  sideList.offset, sideList.focusNext = 0, 1
end

local function openChannels(win)
  local rev, fresh = API.chat.ManagerState(managerRev, manager)
  if fresh then managerRev, manager = rev, fresh end
  for i = #channelRows, 1, -1 do channelRows[i] = nil end
  local up = win and win.tabs[win.tab]
  local rec = up and manager.tabs and manager.tabs[up.slot]
  if rec and not rec.tell then
    for _, c in ipairs(manager.channels or {}) do
      channelRows[#channelRows + 1] = { c.name, id = c.id, index = c.index, tab = rec,
        current = not prefix and c.id == rec.channel and (c.id ~= 20 or c.index == rec.channelIndex) }
    end
  end
  for _, o in ipairs(ONE_OFF) do channelRows[#channelRows + 1] = { o[1], prefix = o[2], current = prefix == o[2] } end
  channelRows[#channelRows + 1] = { "Reply to the last tell", reply = true }
  channelRows[#channelRows + 1] = { "Tell a friend or raid member...", tells = true }
  openList("channel")
end

-- The names to start a tell to, as the chat window's menu lists them (app/lua_ui_chat.cpp chat_menu: Reply to...
-- from the players who told you last, newest first (hs.UI.chat.ReplyNames, which leaves Reply's place in them
-- alone), Tell a friend... from the friends list, Tell a raidmember... from the raid's members, at most 72): the
-- stock Friends and Raid windows' lists. All are read once as the list opens.
local FRIENDS_WINDOW, RAID_WINDOW = "FriendsWindow", "RaidWindow"
local RAID_LISTS = { "RAID_PlayerList", "RAID_NotInGroupPlayerList" }
local RAID_NAMES = 72 -- (the menu's)
local function addTells(window, list, column, label, limit)
  local added = 0
  for i = 0, (API.windows.ListInfo(window, list) or 0) - 1 do
    if limit and added >= limit then break end
    local r = API.windows.ListRow(window, list, i)
    local name = r and r[column]
    if name and name ~= "" then
      tellRows[#tellRows + 1] = { label .. name, name = name }
      added = added + 1
    end
  end
  return added
end

local function openTells()
  for i = #tellRows, 1, -1 do tellRows[i] = nil end
  for _, name in ipairs(API.chat.ReplyNames()) do tellRows[#tellRows + 1] = { "Reply: " .. name, name = name } end
  addTells(FRIENDS_WINDOW, "FriendsList", 1, "Friend: ")
  local left = RAID_NAMES
  for _, list in ipairs(RAID_LISTS) do left = left - addTells(RAID_WINDOW, list, 2, "Raid: ", left) end
  if #tellRows == 0 then tellRows[1] = { "No tells, friends or raid members", empty = true } end
  openList("tell")
end

-- The line a tell to `name` starts with (game::tell_menu_text, the menu's: a name from another server, with a
-- '.', goes by ';tell'; a leading '[' or ';' is the command's own character).
local function tellLine(name)
  local c = "/"
  if name:find(".", 1, true) then
    name = name:gsub("^%.", "")
    c = ";"
  end
  local first = name:sub(1, 1)
  if first == "[" or first == ";" then c, name = first, name:sub(2) end
  return c .. "tell " .. name .. " "
end

local function chooseTell(row)
  if row.empty then return end
  draftSerial = nil
  inputLinks = {}
  input, inputError = tellLine(row.name), nil
  mode, focusFirst = "keys", true
end

local function chooseChannel(row)
  if row.reply then reply() return end
  if row.tells then openTells() return end
  if row.prefix then prefix, prefixName = row.prefix, row[1]
  else
    if not API.chat.ManagerAction("channel", row.tab.slot, row.tab.serial, row.id, row.index) then return end
    prefix, prefixName = nil, nil
  end
  draftSerial, inputError = nil, nil
  mode, focusFirst = backMode, true
end

-- A name as one word of a command (a newline or space in it would put more on the line).
local function commandWord(s) return ((s or ""):gsub("%c", ""):match("^%s*(%S+)")) or "" end

local LINK_KIND = { [27] = "Item", [1001] = "Player", [1002] = "Achievement", [CHAT_GROUP_LINK] = "Group" }
local PLAYER_ACTIONS = { "Send a tell", "Target", "Invite to group" }

local function chooseLink(slot, link)
  if link[1] == 1001 then
    player = link[2]
    openList("player")
  else
    API.chat.Link(slot, link[1], link[2]) -- an item's or achievement's display, a group opened or closed
  end
end

local function playerAction(slot, i)
  local name = commandWord(player)
  if name == "" then return end
  if i == 1 then API.chat.Link(slot, 1001, name) -- a tell: its tell window, or "/tell name " in the input
  elseif i == 2 then API.chat.Submit(slot, "/target " .. name)
  else API.chat.Submit(slot, "/invite " .. name) end
  mode = "links"
  sideList.focusNext = 1
end

-- The current window's tabs along the top of the log: the one up highlighted, others with new lines marked.
local tabFontKeys = {}
local function tabWidth(tab)
  return math.min(ui.CalcTextSize(tab.title or "") + T.px(28), T.px(260))
end

local function tabStrip(win, x0, y0, x1)
  local key = tabFontKeys[win.slot]
  if not key then key = "chat.tabFont." .. win.slot; tabFontKeys[win.slot] = key end
  local px = math.tointeger(tonumber(ui.GetSetting(key)))
  if not px or px < 10 or px > 30 then px = 13 end
  T.font(18 * px / 13)
  local _, th = ui.CalcTextSize("Ag")
  local h = th + T.px(12)
  -- Larger labels can fill the strip. Keep the tab picked with the bumpers in view.
  local first, room = win.tab, x1 - x0 - tabWidth(win.tabs[win.tab])
  while first > 1 do
    room = room - tabWidth(win.tabs[first - 1]) - T.px(6)
    if room < 0 then break end
    first = first - 1
  end
  local x = x0
  for i = first, #win.tabs do
    local tab = win.tabs[i]
    local label = tab.title or ""
    local w = tabWidth(tab)
    if x + w > x1 then break end
    local up = i == win.tab
    T.rect(x, y0, x + w, y0 + h, up and C.accent or C.raised, up and 0.9 or 1, T.px(8))
    T.textIn(x + T.px(10), y0, x + w - T.px(10), y0 + h, T.fit(label, w - T.px(20)), up and C.onAccent or C.text, 0.5)
    if not up and tab.flash and tab.highlighted then
      local rgb = tab.flashColor or 0xff0000
      ui.DrawCircleFilled(x + w - T.px(8), y0 + T.px(8), T.px(4),
        (rgb >> 16 & 255) / 255, (rgb >> 8 & 255) / 255, (rgb & 255) / 255, 1)
    end
    x = x + w + T.px(6)
  end
  T.unfont()
  return y0 + h + T.px(8)
end

-- A list on the right (channels, links, a player's actions): A chooses.
local function sideRows(id, count, x0, y0, x1, y1, label, choose)
  local wx, wy = ui.GetWindowPos()
  ui.SetCursorPos(x0 - wx, y0 - wy)
  local visible = math.max(1, math.floor((y1 - y0 + T.px(10)) / T.px(62)))
  W.list(id, sideList, count, visible, 52, x1 - x0, function(i, rx0, ry0, rx1, ry1, focused)
    local text, colour = label(i)
    T.textIn(rx0 + T.px(16), ry0, rx1 - T.px(16), ry1, T.fit(text, rx1 - rx0 - T.px(32)), colour or C.text, 0)
  end, choose)
end

local SIDE_TITLES = { channel = "Talk in", tell = "Send a tell to", links = "Links on screen", player = "" }
-- The side lists' row text and choice (made once, not each frame).
local function channelLabel(i)
  local row = channelRows[i]
  return row[1], row.current and C.accent or nil
end
local function channelChoose(i) chooseChannel(channelRows[i]) end
local function tellLabel(i)
  local row = tellRows[i]
  return row[1], row.empty and C.dim or nil
end
local function tellChoose(i) chooseTell(tellRows[i]) end

-- Search keeps its own keyboard and only the page of results on screen. The page records are reused, so a
-- jump keeps the message identity, never the row or the tab's position in a window.
local SEARCH_HINTS = { { "a", "Jump" }, { "lb", "Newer" }, { "rb", "Older" }, { "y", "Keyboard" },
  { "x", "Back to live" }, { "b", "Back" } }
local search
local function searchQuery(text)
  local s = search
  if text == s.query then return end
  s.query, s.version, s.offset, s.selected, s.serial, s.target = text, nil, 0, nil, nil, nil
end

local function openSearch(up)
  openList("search")
  search = { query = "", kb = K.new(), offset = 0, rows = {}, total = 0 }
  if input ~= "" and up then draftSerial = draftSerial or up.draftSerial end
  if pad.connected() and pad.mode() == "menu" then K.open(search.kb, "Search all tabs", "", 128)
  else search.focusInput = true end
end

local function closeSearch()
  if draftSerial then
    -- Restore a moved tab and keep checking the destination until the actual send.
    local restored = false
    windowsFrame = nil
    for i, win in ipairs(chatWindows()) do
      for j, entry in ipairs(win.tabs) do
        if entry.draftSerial == draftSerial then
          slotIdx, restored = i, true
          if j ~= win.tab then API.chat.SelectTab(win.slot, j) end
          break
        end
      end
      if restored then break end
    end
  end
  mode, focusFirst, scroll, search, windowsFrame = backMode, true, 0, nil, nil
end

local function jumpTo(i)
  local s = search
  local hit = s.rows[i - s.first + 1]
  if not hit then return end
  local frame = API.chat.Jump(hit.serial, hit.seq, hit.part)
  if not frame then s.version = nil; return end
  s.serial, s.seq, s.part, s.selected = hit.serial, hit.seq, hit.part, i
  s.logVersion, s.follow, s.focusNext = nil, true, i - s.offset
  windowsFrame = nil
  for wi, win in ipairs(chatWindows()) do
    if win.slot == frame then slotIdx = wi; break end
  end
end

-- A grouped line in ChatText becomes a heading plus each expanded message in the log. Measure just enough
-- wrapped rows after the hit to put it near the middle. Keep it there on new chat until the player scrolls.
local function positionHit(c, width, font, rows)
  local s = search
  if not s.serial then return end
  if s.logVersion == c.version and s.font == font and s.width == width and s.height == rows then return s.target end
  s.logVersion, s.font, s.width, s.height = c.version, font, width, rows
  local _, tab, index, part = API.chat.Locate(s.serial, s.seq, s.part)
  local line = tab == c.tab and c.lines[index]
  s.target = line and (part == 0 and line or line.messages and line.messages[part])
  if not s.target or not s.follow then return s.target end
  local at = index
  for i = 1, index - 1 do
    if c.lines[i].messages then at = at + #c.lines[i].messages end
  end
  at = at + part
  local space = (rows - #S.rows(s.target, width, font)) / 2
  while at < #c.display and space > 0 do
    space = space - #S.rows(c.display[at + 1], width, font)
    if space >= 0 then at = at + 1 end
  end
  scroll = #c.display - at
  return s.target
end

local function hitKey(i) return search.rows[i - search.first + 1].key end
local function hitRow(i, x0, y0, x1, y1)
  local r = search.rows[i - search.first + 1]
  local left, mid = x0 + T.px(14), (y0 + y1) / 2
  T.textIn(left, y0, x1, mid, r.source, C.accent, 0)
  T.rect(left + r.a, mid, left + r.b, y1, C.gold, 0.24, T.px(3))
  T.textIn(left, mid, x1, y1, r.excerpt, C.text, 0)
end

local function searchRows(visible, width)
  local s = search
  local first, font = s.offset + 1, S.fontKey()
  if s.first ~= first or s.visible ~= visible then s.version = nil end
  local rev, rows, total, selected = API.chat.Search(s.query, s.version, s.rows, first, visible, s.serial, s.seq, s.part)
  if rows then
    s.rows, s.total, s.version, s.first, s.visible = rows, total, rev, first, visible
    if s.serial then
      s.selected = selected
      if not selected then s.serial, s.target = nil, nil end
    end
    local last = math.max(0, total - visible)
    if s.offset > last then s.offset = last; return searchRows(visible, width) end
  elseif s.resultFont == font and s.resultWidth == width then return end
  s.resultFont, s.resultWidth = font, width
  for _, r in ipairs(s.rows) do
    r.key = r.serial .. ":" .. r.seq .. ":" .. r.part
    r.source = r.time ~= "" and (r.time .. "   " .. r.tab) or r.tab
    -- Keep the matched word visible even when the beginning of the message is outside the excerpt.
    local text = r.text:gsub("[%c]", " ")
    local from = T.charStart(text, math.max(1, r.start - 14))
    local before = (from > 1 and "..." or "") .. text:sub(from, r.start - 1)
    if ui.CalcTextSize(before) > width * 0.45 then before = "..." end
    r.excerpt = T.fit(before .. text:sub(r.start), width)
    r.a = ui.CalcTextSize(before)
    r.b = math.min(width, r.a + ui.CalcTextSize(text:sub(r.start, r.start + #s.query - 1)))
  end
end

local function drawSearch(x0, y0, x1, y1)
  local s = search
  local wx, wy = ui.GetWindowPos()
  local width = x1 - x0
  if s.kb.open then
    local done = K.draw(s.kb, pad, x0, y0, width)
    if done == "ok" then searchQuery(s.kb.text); s.focusNext = 1
    elseif done == "cancel" and s.query == "" then closeSearch() end
    return
  end
  local action = T.px(150)
  ui.SetNextItemWidth(width - action - T.px(10))
  if s.focusInput then ui.SetKeyboardFocusHere(); s.focusInput = false end
  local text, enter = ui.InputText("##chatquery", s.query, 129, ui.InputTextFlags.EnterReturnsTrue)
  searchQuery(text)
  ui.SameLine(0, T.px(10))
  if T.button("##editquery", "Keyboard", action, T.px(42), NO_OPTS, pad) or W.pressed("y") then
    K.open(s.kb, "Search all tabs", s.query, 128)
  end
  local top = select(2, ui.GetCursorScreenPos())
  local endY = y1 - T.px(62)
  T.font(20)
  local visible = math.max(1, math.floor((endY - top - T.px(30)) / T.px(78)))
  local space = width - T.px(42)
  searchRows(visible, space)
  local step = W.pressed("lb") and -1 or W.pressed("rb") and 1
  if (step or enter) and s.total > 0 then
    local i = enter and 1 or ((s.selected or (step < 0 and 1 or 0)) + step - 1) % s.total + 1
    if i <= s.offset or i > s.offset + visible then
      s.offset = math.max(0, math.min(i - 1, s.total - visible))
      searchRows(visible, space)
    end
    jumpTo(i)
  end
  local label = s.query == "" and "Search all tabs" or s.total == 0 and "No matches in any tab"
    or (s.selected and (s.selected .. " / ") or "") .. s.total .. (s.total == 1 and " match" or " matches") .. " · All tabs"
  T.draw(x0, top, label, C.dim)
  ui.SetCursorPos(x0 - wx, top + T.px(34) - wy)
  W.list("##matches", s, s.total, visible, 68, width, hitRow, jumpTo, hitKey)
  T.unfont()
  ui.SetCursorPos(x0 - wx, endY + T.px(10) - wy)
  if T.button("##chatlive", "Back to live", width, T.px(52), NO_OPTS, pad) or W.pressed("x") then closeSearch() end
end

ui.window("Chat Log", function()
  if input == "" then draftSerial = nil end
  if not API.session.InGame() then
    if search then search, mode, scroll = nil, "quick", 0 end
    input, inputLinks, inputError, typed = "", {}, nil, nil
    return
  end
  -- Back + Start: the chat input (here, the keyboard)
  -- (in game mode the client's own back+start binding opens it, through the chat key: the ticker above, this frame)
  if pad.mode() == "menu" and not pad.pressed("menu") and pad.setting("enabled") ~= 0
      and ((pad.down("back") and pad.pressed("start")) or (pad.down("start") and pad.pressed("back")))
      and pad.binding("back+start") == "chat"
      and GPSTATE.chatOpenedFrame ~= ui.GetFrameCount() then
    GPSTATE.chatOpen = not GPSTATE.chatOpen
    GPSTATE.chatByKeyboard = false
    if GPSTATE.chatOpen then mode = "keys" end
    GPSTATE.menuOpen = false
  end
  -- another window's tell or reply (W.chat): the keyboard with that text, the pad's focus on the window
  if search and (not GPSTATE.chatOpen or GPSTATE.chatText or typed) then closeSearch() end
  if GPSTATE.chatText then
    draftSerial = nil
    inputLinks = {}
    input, mode, GPSTATE.chatText = chatlinks.Collapse(inputLinks, GPSTATE.chatText), "keys", nil
    inputError = nil
    GPSTATE.chatOpen, GPSTATE.chatByKeyboard = true, false
  end
  if not GPSTATE.chatOpen then return end
  -- opened (from the menu, Back + Start, ...) for the pad: its focus on the first phrase or key, not the log
  local f = ui.GetFrameCount()
  if f - chatDrawn > 1 then
    if not GPSTATE.chatByKeyboard then focusFirst = true end
    if mode ~= "keys" then mode = "quick" end
  end
  chatDrawn = f
  if typed then
    if typed.replace then input, inputLinks, draftSerial = "", {}, nil end
    input = input .. chatlinks.Collapse(inputLinks, typed.text, #input)
    mode, typed, inputError = "keys", nil, nil
    GPSTATE.chatFocusInput = GPSTATE.chatByKeyboard -- (the pad uses the on-screen keys)
  end
  local win, windows = currentWindow()
  local slot = win and win.slot or 1
  local up = win and win.tabs[win.tab]
  local listing = mode == "channel" or mode == "tell" or mode == "links" or mode == "player" or mode == "search"
  local hints
  if search then hints = search.kb.open and K.HINTS or SEARCH_HINTS
  elseif listing then hints = { { "a", "Choose" }, { "b", "Back" } }
  else
    hints = { { "lb", "Tab" }, { "rb", "Tab" }, { "x", "Channel" }, { "y", mode == "quick" and "Keyboard" or "Quick chat" },
      { "b", "Close" } }
    if linkHint then table.insert(hints, 1, { "a", "Links" }) end
  end
  local subtitle = win and (win.windowTitle and win.windowTitle ~= "" and win.windowTitle ~= win.title
    and (win.windowTitle .. " · " .. (win.title or "")) or (win.title or "")) or ""
  if W.begin("Chat Log", { w = 1600, h = 960, title = "Chat", subtitle = subtitle, hints = hints }) then
    if not listing then
      if W.pressed("lb") then stepTab(-1) end
      if W.pressed("rb") then stepTab(1) end
      win, windows = currentWindow()
      slot = win and win.slot or 1
      up = win and win.tabs[win.tab]
      if W.pressed("x") then openChannels(win) end
      if W.pressed("y") then
        mode = mode == "quick" and "keys" or "quick"
        focusFirst = true
      end
    end
    local x0, y0, x1, y1 = W.area()
    local wx, wy = ui.GetWindowPos()
    local logX1 = x0 + (x1 - x0) * 0.55
    if win then y0 = tabStrip(win, x0, y0, logX1) end
    -- the log: a focusable panel (D-pad up / down scrolls while it has the focus, LT / RT a page)
    ui.SetCursorPos(x0 - wx, y0 - wy)
    local logActivated = ui.InvisibleButton("##log", logX1 - x0, y1 - y0, ui.ButtonFlags.EnableNav)
    logActivated = logActivated and not listing and not pad.yActivated(logActivated) -- (A or a click; Y is the mode's)
    local logFocused = pad.focused()
    local previousScroll = scroll
    if logFocused then
      if pad.menuPressed("up") then scroll = scroll + 3 end
      if pad.menuPressed("down") then scroll = math.max(0, scroll - 3) end
    end
    local logHovered = ui.IsItemHovered()
    if logHovered then
      local wheel = ui.GetIO().wheel or 0
      if wheel ~= 0 then scroll = math.max(0, scroll + math.floor(wheel * 3 + 0.5)) end
    end
    T.rect(x0, y0, logX1, y1, C.sunken, 1, T.px(14))
    T.rect(x0, y0, logX1, y1, C.chatBg, 1, T.px(14)) -- (the chat's page: its user colours are made for a dark one)
    if logFocused then T.focusRing(x0, y0, logX1, y1, T.px(14)) end
    local c = lines(slot, up and up.slot)
    local font, channel = pushLineFont(slot, c, 21)
    local _, lh = ui.CalcTextSize("Ag")
    -- a page: the PAGEUP / PAGEDOWN keys for this window (hs.UI.chat.Page), or LT / RT on the log
    local pageDir = API.chat.Page(slot)
    if logFocused then
      if pad.menuPressed("lt") then pageDir = -1 elseif pad.menuPressed("rt") then pageDir = 1 end
    end
    if pageDir then scroll = math.max(0, scroll - pageDir * math.max(1, math.floor((y1 - y0) / lh) - 2)) end
    ui.PushClipRect(x0 + T.px(8), y0 + T.px(8), logX1 - T.px(8), y1 - T.px(8), true)
    local y = y1 - T.px(14)
    local n = #c.display
    local target
    if search then
      if scroll ~= previousScroll then search.follow = false end
      target = positionHit(c, logX1 - x0 - T.px(32), font, math.floor((y1 - y0 - T.px(28)) / lh))
    end
    scroll = math.min(scroll, math.max(0, n - 1))
    local left, top, bottom = x0 + T.px(16), y0 + T.px(8), y1 - T.px(8)
    local mx, my = ui.GetMousePos()
    local clickedGroup
    local links = 0
    for i = n - scroll, 1, -1 do
      local line = c.display[i]
      local rows = S.rows(line, logX1 - x0 - T.px(32), font)
      local lineShown = false
      for r = #rows, 1, -1 do
        y = y - lh
        local row = rows[r]
        if line == target then
          T.rect(left - T.px(6), y, logX1 - T.px(10), y + lh, C.chatLink, 0.18)
          T.rect(left - T.px(8), y, left - T.px(4), y + lh, C.chatLink, 1)
        end
        S.drawRow(row, left, y)
        if y >= top and y + lh <= bottom then lineShown = true end
        local last = row[#row]
        if line.group and last and y >= top and y + lh <= bottom then
          local right = left + last[3] + ui.CalcTextSize(last[1])
          if logHovered and mx >= left and mx <= right and my >= y and my < y + lh then
            local col = last[2]
            ui.DrawLine(left, y + lh, right, y + lh, col[1], col[2], col[3], 1, 1)
            if ui.IsMouseClicked(ui.Mouse.Left) then clickedGroup = line.group end
          end
        end
      end
      if lineShown then
        if line.group then
          line.groupLink = line.groupLink or { CHAT_GROUP_LINK, line.group, line.label or "" }
          links = links + 1
          shownLinks[links] = line.groupLink
        end
        if line.links then
          for _, link in ipairs(line.links) do
            links = links + 1
            shownLinks[links] = link
          end
        end
      end
      if y < y0 then break end
    end
    for k = shownCount, links + 1, -1 do shownLinks[k] = nil end
    shownCount = links
    ui.PopClipRect()
    linkHint = links > 0 and logFocused and not listing
    if clickedGroup then API.chat.Link(slot, CHAT_GROUP_LINK, clickedGroup) end
    if logActivated and not clickedGroup and links > 0 then
      for k = #picked, 1, -1 do picked[k] = nil end
      table.move(shownLinks, 1, links, 1, picked)
      openList("links")
    end
    if scroll > 0 then T.textIn(x0, y0 + T.px(8), logX1 - T.px(16), y0 + T.px(8) + lh, scroll .. " lines up", C.dim, 1) end
    T.unfont()
    -- the right side: what to say
    local rx0 = logX1 + T.px(24)
    local rw = x1 - rx0
    local ry0 = select(2, W.area())
    ui.SetCursorPos(rx0 - wx, ry0 - wy)
    T.font(20)
    if search then
      drawSearch(rx0, ry0, x1, y1)
    elseif listing then
      T.draw(rx0, ry0, mode == "player" and (player or "") or SIDE_TITLES[mode], C.accent)
    elseif not canSearch or not win or win.showSearchButton == false then
      T.textIn(rx0, ry0, x1, ry0 + T.px(34), "To: " .. (prefixName or channel or ""), C.accent, 0)
    else
      local sw = T.px(158)
      T.textIn(rx0, ry0, x1 - sw - T.px(8), ry0 + T.px(34), "To: " .. (prefixName or channel or ""), C.accent, 0)
      ui.SetCursorPos(x1 - sw - wx, ry0 - wy)
      if T.button("##chatsearch", "Search chat", sw, T.px(34), NO_OPTS, pad) then openSearch(up) end
    end
    T.unfont()
    local listTop = ry0 + T.px(40)
    if mode == "channel" then
      sideRows("##channels", #channelRows, rx0, listTop, x1, y1, channelLabel, channelChoose)
    elseif mode == "tell" then
      sideRows("##tells", #tellRows, rx0, listTop, x1, y1, tellLabel, tellChoose)
    elseif mode == "links" then
      sideRows("##links", #picked, rx0, listTop, x1, y1, function(i)
        local link = picked[i]
        return (LINK_KIND[link[1]] or "Link") .. ": " .. link[3]
      end, function(i) chooseLink(slot, picked[i]) end)
    elseif mode == "player" then
      sideRows("##player", #PLAYER_ACTIONS, rx0, listTop, x1, y1, function(i) return PLAYER_ACTIONS[i] end,
        function(i) playerAction(slot, i) end)
    elseif mode == "quick" and not listing then
      ui.SetCursorPos(rx0 - wx, listTop - wy)
      local cols = 2
      local bw = (rw - T.px(10)) / cols
      for i, p in ipairs(PHRASES) do
        if (i - 1) % cols ~= 0 then ui.SameLine(0, T.px(10)) else ui.SetCursorPos(rx0 - wx, select(2, ui.GetCursorScreenPos()) - wy) end
        if i == 1 then focusHere() end
        if T.button("##q" .. i, p, bw, T.px(56), NO_OPTS, pad) then
          send(p)
        end
      end
      for i, st in ipairs(STARTS) do
        if (#PHRASES + i - 1) % cols ~= 0 then ui.SameLine(0, T.px(10)) else ui.SetCursorPos(rx0 - wx, select(2, ui.GetCursorScreenPos()) - wy) end
        if T.button("##qs" .. i, st[1], bw, T.px(56), NO_OPTS, pad) then
          input, mode, focusFirst = st[2], "keys", true
          inputLinks, inputError = {}, nil
        end
      end
      ui.SetCursorPos(rx0 - wx, select(2, ui.GetCursorScreenPos()) + T.px(10) - wy)
      local quarter = (rw - 3 * T.px(10)) / 4
      if T.button("##reply", "Reply", quarter, T.px(56), NO_OPTS, pad) then reply() end
      ui.SameLine(0, T.px(10))
      if T.button("##tell", "Tell", quarter, T.px(56), NO_OPTS, pad) then openTells() end
      ui.SameLine(0, T.px(10))
      if T.button("##channel", "Channel", quarter, T.px(56), NO_OPTS, pad) then openChannels(win) end
      ui.SameLine(0, T.px(10))
      if T.button("##settings", "Settings", quarter, T.px(56), NO_OPTS, pad) then
        GPSTATE.chatSettingsTab = up and up.slot or nil
        API.windows.Show("ChatWindowManagerWindow", true)
      end
    elseif mode == "keys" and not listing then
      -- the typed line (a keyboard types into it too)
      ui.SetCursorPos(rx0 - wx, listTop - wy)
      ui.SetNextItemWidth(rw)
      -- An insertion or new focus starts at the end. Keep a physical keyboard's caret on subsequent frames.
      inputOpts.moveToEnd = GPSTATE.chatFocusInput or activeInput ~= input
      inputOpts.atomicSpans = #inputLinks > 0 and editSpans or nil
      if GPSTATE.chatFocusInput then
        ui.SetKeyboardFocusHere()
        GPSTATE.chatFocusInput = false
      end
      local text, entered = ui.InputText("##chatinput", input, INPUT_MAX + 1, ui.InputTextFlags.EnterReturnsTrue, inputOpts)
      activeInput = ui.IsItemActive() and text or nil
      if text ~= input then inputError = nil end
      input = text
      if input == "" then inputLinks, draftSerial = {}, nil end
      if entered then
        if send(text, true) then
          input, inputLinks = "", {}
          -- Enter sends and closes only after an intact line was accepted.
          if GPSTATE.chatByKeyboard then GPSTATE.chatOpen = false end
        end
      end
      if inputError then ui.TextWrapped(inputError) end
      ui.SetCursorPos(rx0 - wx, select(2, ui.GetCursorScreenPos()) + T.px(10) - wy)
      local kw = (rw - 9 * T.px(8)) / 10
      for r, row in ipairs(K.KEYS) do
        ui.SetCursorPos(rx0 - wx, select(2, ui.GetCursorScreenPos()) - wy)
        for k, key in ipairs(row) do
          if k > 1 then ui.SameLine(0, T.px(8)) end
          local label = K.label(key, shift)
          if r == 2 and k == 1 then focusHere() end -- (q)
          if T.button(KEY_IDS[r][k], label, kw, T.px(60), NO_OPTS, pad) then
            append(label)
            shift = false
          end
        end
      end
      ui.SetCursorPos(rx0 - wx, select(2, ui.GetCursorScreenPos()) - wy)
      local third = (rw - 3 * T.px(8)) / 4
      if T.button("##shift", "Shift", third, T.px(60), { primary = shift }, pad) then shift = not shift end
      ui.SameLine(0, T.px(8))
      if T.button("##space", "Space", third, T.px(60), NO_OPTS, pad) then append(" ") end
      ui.SameLine(0, T.px(8))
      if T.button("##back", "Delete", third, T.px(60), NO_OPTS, pad) then
        local last = inputLinks[#inputLinks]
        if last and last.at + #last.name == #input + 1 then
          input, inputLinks[#inputLinks] = input:sub(1, last.at - 1), nil
        else
          input = T.dropChar(input)
        end
        inputError = nil
      end
      ui.SameLine(0, T.px(8))
      if T.button("##send", "Send", third, T.px(60), { primary = true }, pad) then
        if send(input, true) then input, inputLinks = "", {} end
      end
      ui.SetCursorPos(rx0 - wx, select(2, ui.GetCursorScreenPos()) - wy)
      if T.button("##older", "Older", third, T.px(60), NO_OPTS, pad) then history(true) end
      ui.SameLine(0, T.px(8))
      if T.button("##newer", "Newer", third, T.px(60), NO_OPTS, pad) then history(false) end
      ui.SameLine(0, T.px(8))
      if T.button("##kreply", "Reply", third, T.px(60), NO_OPTS, pad) then reply() end
      ui.SameLine(0, T.px(8))
      if T.button("##kchannel", "Channel", third, T.px(60), NO_OPTS, pad) then openChannels(win) end
    end
  end
  -- Escape closes it too while its input has the keyboard (the game does not see that key then)
  local escape = GPSTATE.chatOpen and ui.IsKeyPressed(ui.Key.Escape)
  if W.finish() or escape then
    -- B in a list goes back (a player's actions to the links, a list to what was on the right); else it closes
    if search then
      if search.kb.open and search.query ~= "" then K.cancel(search.kb) else closeSearch() end
    elseif escape then GPSTATE.chatOpen = false
    elseif mode == "player" then mode, sideList.focusNext = "links", 1
    elseif listing then mode, focusFirst = backMode, true
    else GPSTATE.chatOpen = false end
  end
  if not GPSTATE.chatOpen then GPSTATE.chatByKeyboard = false end
end)
