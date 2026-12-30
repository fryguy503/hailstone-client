-- Friends (gamepad pack): stands in for FriendsWindow (the friends key, the EQ menu's Friends/Ignore). LB / RB switch
-- between Friends, Ignore and Recent Teammates. On the first two pages, A picks a name for a tell (the chat
-- window's keyboard with "/tell name "), /who, remove (asked first). Names are added from the target or typed on an
-- on-screen keyboard. Every action is the stock window's own: its name box and buttons (hs.SetWindowText,
-- hs.ClickChild), so /friends and /ignore run as they do from the classic window. Search (beside the page tabs)
-- shows only the names with the text typed on the keys.
local API = hs.UI
local T = dofile("lib/theme.lua")
local pad = dofile("lib/pad.lua")
local W = dofile("lib/window.lua")
local K = dofile("lib/keyboard.lua")
local Recent = dofile("lib/recent_teammates.lua")
local C = T.C

local FW = "FriendsWindow"
local PAGES = {
  { title = "Friends", list = "FriendsList", input = "NameInput", add = "AddButton", remove = "DeleteButton",
    empty = "Your friends list is empty.", noun = "friend" },
  { title = "Ignore", list = "IgnoreList", input = "IgnoreNameInput", add = "IgnoreAddButton",
    remove = "IgnoreDeleteButton", empty = "You are not ignoring anyone.", noun = "ignored player" },
  { title = "Recent Teammates" },
}
local hints = { { "lb", "Previous" }, { "rb", "Next" }, { "a", "Select" }, { "b", "Close" } }
local page = 1
local lists = { {}, {} } -- W.list states
local state = {}         -- the question (W.confirm)
local kb = K.new()
local side = {} -- W.toSide
local needle = "" -- the Search's text (both lists)
local kbFor = nil -- what the keyboard types: "search", or a name to add

local function tabs(x0, y0)
  local to
  if not kb.open then
    if W.pressed("lb") then to = page > 1 and page - 1 or #PAGES
    elseif W.pressed("rb") then to = page % #PAGES + 1 end
  end
  local tw, bottom = T.px(210), y0 + T.px(48)
  T.font(20)
  for i, pg in ipairs(PAGES) do
    T.rect(x0, y0, x0 + tw, bottom, i == page and C.accent or C.raised, i == page and 0.9 or 1, T.px(10))
    T.textIn(x0, y0, x0 + tw, bottom, pg.title, i == page and C.onAccent or C.text, 0.5)
    if i ~= page and not kb.open and T.mouseOver(x0, y0, x0 + tw, bottom) and ui.IsMouseClicked(ui.Mouse.Left) then
      to = i
    end
    x0 = x0 + tw + T.px(10)
  end
  T.unfont()
  if to then API.windows.SetTabPage(FW, "Subwindows", to - 1) end
  return x0 + T.px(20)
end

-- The target's name, when there is one.
local function targetName()
  local _, name, raw = API.character.Gauge(6)
  if raw == -1 or not name or name == "" then return nil end
  return name
end

-- The names of a list (the stock window's rows) and its selected row (1-based, nil for none).
local function names(p)
  local rows, _, selected = API.windows.ListInfo(FW, p.list)
  local out = {}
  for i = 0, (rows or 0) - 1 do
    local r = API.windows.ListRow(FW, p.list, i)
    out[#out + 1] = r and r[1] or ""
  end
  return out, selected and selected >= 0 and selected + 1 or nil
end

-- Adds `name` as the stock window does: its name box, then its Add button.
local function add(p, name)
  if not name or name == "" then return end
  API.windows.SetText(FW, p.input, name)
  API.windows.ClickChild(FW, p.add, "left")
end

-- Testing: the pack's settings file test.open = ...,friends opens it once, 6 s after
-- zoning in (closed first when the game restored it, so it takes the pad as a window opened in play does).
-- (the setting does not change in play: once it is read without friends, the hook stays off, as M.testShow does)
local testAt, testOff
local function testOpen()
  if testOff or GPSTATE["test_friends"] or not API.session.InGame() then return end
  if not (","..(ui.GetSetting("test.open") or "")..","):find(",friends,", 1, true) then
    testOff = true
    return
  end
  testAt = testAt or ui.GetTime()
  if ui.GetTime() - testAt > 6 then
    GPSTATE["test_friends"] = true
    API.windows.Show(FW, true)
  elseif ui.GetTime() - testAt > 5 then
    API.windows.Show(FW, false)
  end
end

ui.window("Friends", function()
  testOpen()
  if not W.shown(FW) then
    kb.open, state.confirm, state.note = false, nil, nil
    if page == 3 then Recent.reset() page = 1 end
    return
  end
  T.frame()
  -- The EQ menu and /recent can change the host's tab while this window is open.
  local nextPage = (API.windows.TabPage(FW, "Subwindows") or 0) + 1
  local changed = nextPage ~= page
  if changed then
    if page == 3 then Recent.reset() end
    page = nextPage
    kb.open, state.confirm, state.note, side.want = false, nil, nil, nil
  end
  if page == 3 then
    Recent.draw(W, K, tabs)
    return
  end
  local p = PAGES[page]
  local list, selected = names(p)
  if changed then
    if #list > 0 then lists[page].focusNext = 1 else side.want, side.at = 2, ui.GetTime() end
  end
  local sel = selected and list[selected]
  -- the names the Search lets through (their rows, 1-based)
  local function filtered()
    local out = {}
    local n = needle:lower()
    for i, name in ipairs(list) do
      if n == "" or name:lower():find(n, 1, true) then out[#out + 1] = i end
    end
    return out
  end
  local shown = filtered()
  if W.begin("Friends", { w = 1400, h = 860, title = "Friends",
        subtitle = p.title .. " (" .. #list .. ")",
        hints = kb.open and K.HINTS or hints }) then
    local x0, y0, x1, y1, cw, ch = W.area()
    local wx, wy = ui.GetWindowPos()
    if state.confirm then
      W.confirm(state)
    else
      local searchX = tabs(x0, y0)
      if not kb.open then
        ui.SetCursorPos(searchX - wx, y0 - wy)
        T.font(18)
        if T.button("##frsearch", "Search", T.px(320), T.px(44), { sub = needle ~= "" and needle or nil,
              primary = needle ~= "", align = 0 }, pad) then
          K.open(kb, "Show only the names with", needle, 32)
          kbFor = "search"
        end
        T.unfont()
      end
      local listW = cw * 0.42
      local ly = y0 + T.px(60)
      ui.SetCursorPos(x0 - wx, ly - wy)
      if #shown == 0 then
        T.draw(x0, ly + T.px(10), #list == 0 and p.empty or "No name matches the search.", C.dim)
        ui.Dummy(1, 1)
      else
        local ls = lists[page]
        ls.selected = nil
        for k, i in ipairs(shown) do if i == selected then ls.selected = k end end
        local visible = math.max(1, math.floor((y1 - ly + T.px(10)) / (T.px(60) + T.px(10))))
        ls.shown = visible
        local focusedRow = W.list("fr" .. page, ls, #shown, visible, 60, listW, function(k, rx0, ry0, rx1, ry1)
          local i = shown[k]
          T.font(24)
          T.textIn(rx0 + T.px(18), ry0, rx1 - T.px(18), ry1, list[i], i == selected and C.accent or C.text, 0)
          T.unfont()
        end, function(k) API.windows.ListClick(FW, p.list, shown[k] - 1, "left") end)
        W.toSide(side, focusedRow)
      end
      -- the right side: the actions, or the keyboard
      local rx0 = x0 + listW + T.px(30)
      local rw = x1 - rx0
      if kb.open then
        local r = K.draw(kb, pad, rx0, y0 + T.px(60), rw)
        if r == "ok" and kbFor == "search" then
          needle = kb.text:match("^%s*(.-)%s*$") or ""
          lists[page].offset = 0
        elseif r == "ok" then
          add(p, kb.text)
        end
      else
        local bh = T.px(84)
        local function at(y) ui.SetCursorPos(rx0 - wx, y - wy) end
        local y = y0 + T.px(60)
        local target = targetName()
        at(y)
        W.sideBefore(side, 1)
        if T.button("##addtarget", page == 1 and "Add your target" or "Ignore your target", rw, bh,
              { sub = target or "No target", disabled = not target, align = 0 }, pad) then add(p, target) end
        W.sideAfter(side, 1, page == 1 and 5 or 3, lists[page])
        y = y + bh + T.px(12)
        at(y)
        W.sideBefore(side, 2)
        if T.button("##addname", page == 1 and "Add a name" or "Ignore a name", rw, bh,
              { sub = "Type it on the keyboard", align = 0 }, pad) then
          K.open(kb, page == 1 and "Add a friend" or "Ignore a player", "", 64, true)
          kbFor = "add"
        end
        W.sideAfter(side, 2, page == 1 and 5 or 3, lists[page])
        y = y + bh + T.px(24)
        T.font(18)
        if state.note and ui.GetTime() - state.noteAt < 6 then
          T.draw(rx0, y, state.note, C.gold)
        else
          state.note = nil
          T.draw(rx0, y, (sel and sel ~= "") and ("SELECTED: " .. sel:upper()) or "SELECT A NAME ON THE LEFT", C.dim)
        end
        T.unfont()
        y = y + T.px(34)
        local none = not sel or sel == ""
        if page == 1 then
          at(y)
          W.sideBefore(side, 3)
          if T.button("##tell", "Send a tell", rw, bh, { sub = "Opens the chat with /tell", disabled = none, align = 0 }, pad) then
            W.chat("/tell " .. sel .. " ")
          end
          W.sideAfter(side, 3, page == 1 and 5 or 3, lists[page])
          y = y + bh + T.px(12)
          at(y)
          W.sideBefore(side, 4)
          if T.button("##who", "Who", rw, bh, { sub = "Where they are (/who all)", disabled = none, align = 0 }, pad) then
            API.windows.ClickChild(FW, "WhoButton", "left")
            GPSTATE.whoOpen = true
          end
          W.sideAfter(side, 4, page == 1 and 5 or 3, lists[page])
          y = y + bh + T.px(12)
        end
        at(y)
        W.sideBefore(side, (page == 1 and 5 or 3))
        if T.button("##remove", "Remove", rw, bh, { sub = page == 1 and "Off your friends list" or "Stop ignoring",
              disabled = none, align = 0 }, pad) then
          local who, list_, button = sel, p.list, p.remove
          state.confirm = { "Remove " .. who .. " from your " .. (page == 1 and "friends" or "ignore") .. " list?", function()
            -- the stock Remove acts on its selected row: select the name again (the list may have changed), and
            -- press Remove only when that row is the one selected (else it would remove whoever is selected now)
            local again = names(p)
            local row = nil
            for i, n in ipairs(again) do
              if n == who then row = i break end
            end
            if row then
              API.windows.ListClick(FW, list_, row - 1, "left")
              local _, picked = names(p)
              if picked == row then
                API.windows.ClickChild(FW, button, "left")
                return
              end
            end
            state.note, state.noteAt = who .. " is no longer on the list.", ui.GetTime()
          end }
        end
        W.sideAfter(side, (page == 1 and 5 or 3), page == 1 and 5 or 3, lists[page])
      end
    end
  end
  if W.back(W.finish(), state, kb, lists[page]) then API.windows.Show(FW, false) end
end)
