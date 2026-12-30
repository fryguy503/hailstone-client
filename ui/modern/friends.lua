-- Friends and ignored use the game's lists and buttons. Hailstone adds the Recent teammates page in place
-- of the unused voice-chat page. The game menu and /recent can select it while this window is open.
local API = hs.UI
local hud = dofile("lib/hud.lua")
local W = dofile("lib/widgets.lua")
local S = dofile("lib/social.lua")
local recent = dofile("lib/recent_teammates.lua")
local WINDOW = "FriendsWindow"

local search = { [0] = "", [1] = "" }
local SEARCH_FROM = 8 -- rows: the search box shows from this many

-- One page: { add field id, add button id, list id, remove button id, what the page holds }.
local PAGES = {
  [0] = { edit = "NameInput", add = "AddButton", list = "FriendsList", remove = "DeleteButton",
    hint = "Add a friend by name", empty = "No friends yet.", emptyHint = "Type a name above and press Enter.",
    removeTip = "Take the selected name off your friends list" },
  [1] = { edit = "IgnoreNameInput", add = "IgnoreAddButton", list = "IgnoreList", remove = "IgnoreDeleteButton",
    hint = "Ignore a player by name", empty = "You are not ignoring anyone.",
    emptyHint = "Their tells and chat stay hidden while they are on this list.",
    removeTip = "Stop ignoring the selected name" },
}

local function count(id)
  local rows = API.windows.ListInfo(WINDOW, id)
  return rows or 0
end

local function page(p, s)
  local P = PAGES[p]
  -- the add field: typing goes to the window's edit box, Enter (or Add) is its Add button
  local btnW = 64 * s
  local _, committed = W.Edit(WINDOW, P.edit, { hint = P.hint, width = -(btnW + 8 * s) })
  local enter = committed and ui.IsKeyPressed(ui.Key.Enter)
  ui.SameLine()
  local clicked = W.Button(WINDOW, P.add, "Add", { width = btnW, primary = true })
  if enter and not clicked and W.Text(WINDOW, P.edit) ~= "" then API.windows.ClickChild(WINDOW, P.add, "left") end

  local rows = count(P.list)
  local needle = ""
  if rows >= SEARCH_FROM then
    search[p], needle = S.Search("friendsearch" .. p, search[p], "Search " .. rows .. " names")
  end
  local btnH = S.ButtonHeight(s)
  local listH = -(btnH + 8 * s)
  if rows == 0 then
    local aw, ah = ui.GetContentRegionAvail()
    S.Empty(aw, math.max(40 * s, ah - btnH - 8 * s), P.empty, P.emptyHint)
  else
    W.List(WINDOW, P.list, 0, listH, {
      columns = { [1] = { "", 0 } },
      filter = needle ~= "" and function(_, texts) return S.Matches(texts, needle) end or nil,
    })
  end
  local _, _, selected = API.windows.ListInfo(WINDOW, P.list)
  local has = (selected or -1) >= 0
  ui.BeginDisabled(not has)
  if p == 0 then
    W.ButtonRow(WINDOW, {
      { "WhoButton", "Who", { tooltip = "Look the selected friend up (/who all)" } },
      { P.remove, "Remove", { tooltip = P.removeTip } },
    }, btnH)
  else
    W.ButtonRow(WINDOW, { { P.remove, "Unignore", { tooltip = P.removeTip } } }, btnH)
  end
  ui.EndDisabled()
end

-- Keep the compact size for the original lists. A saved narrow Friends window also needs room for notes.
local minimum = { 220, 240 }
local WINDOW_OPTS = {
  size = function()
    if API.windows.TabPage(WINDOW, "Subwindows") == 2 then
      minimum[1], minimum[2] = 570, 310
      return 728, 644
    end
    minimum[1], minimum[2] = 220, 240
    return 280, 400
  end,
  resizable = minimum,
  fitContent = true,
  keepTitle = true,
}
local tabs = { { "", 0 }, { "", 1 }, { "", 2 } }
local TEST_CLICKS = "test.click." .. WINDOW
local showingRecent
local function drawWindow(x, y, w, h, s)
  -- TestClicks polls the clock for two seconds. An ordinary Friends window can be kept immediately.
  local clicks = hud.T.Setting(TEST_CLICKS)
  if clicks and clicks ~= "" then S.TestClicks(WINDOW) end
  tabs[1][1] = "Friends (" .. count("FriendsList") .. ")###friends"
  tabs[2][1] = "Ignored (" .. count("IgnoreList") .. ")###ignored"
  tabs[3][1] = w < 350 * s and "Recent###recent" or "Recent teammates###recent"
  local shown = W.Tabs(WINDOW, "Subwindows", tabs)
  showingRecent = shown == 2
  if showingRecent then recent.draw(s) else page(shown == 1 and 1 or 0, s) end
end

ui.window("Friends", function()
  showingRecent = false
  if API.session.InGame() then hud.Dialog(WINDOW, "Friends", WINDOW_OPTS, drawWindow) end
  if not showingRecent then recent.reset() end
end)
