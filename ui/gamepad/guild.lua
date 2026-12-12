-- Guild (gamepad pack): stands in for GuildManagementWnd (the guild key, the EQ menu's Guild). The message of the
-- day on top, the members below (X shows or hides the offline ones, Y the alts), and on the right what can be done
-- with the picked member: a tell, promote, demote, a rank picked from the ranks the game allows (the Access page's
-- rank box), make leader, remove (each asked first), your personal note on them, renaming their rank (the stock
-- text entry), and inviting the target. Each is the stock window's control (hs.ClickChild, the rank box through
-- hs.ComboSelect), enabled as CGuildMgmtWnd::UpdateButtons enables it for the player's rank and the guild's
-- permissions (hs.ChildState), so the game decides what is allowed. The Tribute page is the picked member's tribute
-- line (state, donations, last donation, from the stock TributeList, whose rows are MemberList's) and its opt-out
-- (yourself, or others with the guild permission). The Banner page shows the active banner, kits and appearance.
-- The roster has the pack's Search (name, class, rank, zone or note, on the keys) and Sort (M.view / M.viewBar: the
-- game is not asked), and each member's Alt flag, public note (with the guild permission) and trophy tribute
-- opt-out; Invite and Dump (the roster to a file, /outputfile guild) are on the page row. The Information page is the
-- guild's chat channel (Join) and web page (View), each set on the keys where the rank may (UpdateChannel,
-- UpdateURL). The Ranks page lists the ranks with how many members hold each (GT_Rank_List; A renames one through
-- the stock text entry where the game allows) and the focused rank's permissions (GT_Permissions_List's column for
-- that rank: A changes one the game lets you change, the others are greyed).
local API = hs.UI
local T = dofile("lib/theme.lua")
local pad = dofile("lib/pad.lua")
local W = dofile("lib/window.lua")
local K = dofile("lib/keyboard.lua")
local CH = dofile("lib/child.lua")
local TB = dofile("lib/textbox.lua")
local M = dofile("lib/markets.lua")
local C = T.C

local GW = "GuildManagementWnd"
local listState = {}
local wasShown = false
local state = {} -- the question (W.confirm)
local kb = K.new()
local side = {} -- W.toSide
-- The pages (the stock tab box's): Roster (its Notes and Tribute pages are the roster's actions), Information,
-- Ranks (Access's) and Banner. LB / RB step through them.
local PAGES = { { "Roster", 0 }, { "Information", 3 }, { "Ranks", 5 }, { "Banner", 4 } }
local PAGE_OF_TAB = { [0] = 1, [1] = 1, [2] = 1, [3] = 2, [4] = 4, [5] = 3 }
local page = 1
local bannerPage = false
local infoControls = CH.new() -- the Information page's keyboard
local rankList, permList, permSide = {}, {}, {}
local permRank = 1 -- the rank (1..8) whose permissions the Ranks page shows: the rank row focused last
local F = { kb = kb } -- the roster's Search and Sort (M.viewBar) type on the window's keyboard
local bannerControls, bannerList, bannerDescription, bannerSide = CH.new(), {}, {}, {}
local bannerWasEditing = false
-- The window's ShowOffline / HideAlts toggles (its list shows only the members they let through; kept in UI.ini).
local function toggle(id) local _, c = API.windows.ChildState(GW, id) return c == true end

-- The members as the stock list has them (MemberList: name, level, class, rank, alt, last on, zone, public note),
-- with their row (0-based) and whether they are online (the zone is shown only for those); the ones the toggles let
-- through (view), by row (byRow), and how many are online. Refresh on the host's filtered roster revision,
-- falling back to a timed refresh on hosts without it. Read the selection every frame.
local ROSTER_REFRESH = 0.25
local roster = { at = nil }
local function members(showOffline, hideAlts)
  local rows, _, selected = API.windows.ListInfo(GW, "MemberList")
  rows = rows or 0
  local revision = API.windows.Text(GW, "Hailstone_GuildRoster") or ""
  local c, now = roster, revision == "" and ui.GetTime() or 0
  if not c.at or revision ~= c.revision or (revision == "" and (now - c.at >= ROSTER_REFRESH or now < c.at))
      or rows ~= c.rows or showOffline ~= c.showOffline or hideAlts ~= c.hideAlts then
    c.revision = revision
    local all, view, byRow, online = {}, {}, {}, 0
    for i = 0, rows - 1 do
      local r = API.windows.ListRow(GW, "MemberList", i)
      if r then
        local m = { row = i, index = i, name = r[1] or "", level = r[2] or "", class = r[3] or "", rank = r[4] or "",
          classColor = r.colors and r.colors[3], alt = (r[5] or "") ~= "", lastOn = r[6] or "", zone = r[7] or "",
          note = r[8] or "", online = (r[7] or "") ~= "" }
        all[#all + 1], byRow[i] = m, m
        if m.online then online = online + 1 end
        if (showOffline or m.online) and not (hideAlts and m.alt) then view[#view + 1] = m end
      end
    end
    c.at, c.rows, c.showOffline, c.hideAlts = now, rows, showOffline, hideAlts
    c.all, c.view, c.byRow, c.online = all, view, byRow, online
  end
  return c.all, c.view, selected and c.byRow[selected] or nil, c.online
end

-- The roster's Search and Sort (the pack's own, as the modern pack's sortable table and search).
local function memberText(m) return m.name .. " " .. m.class .. " " .. m.rank .. " " .. m.zone .. " " .. m.note end
local function levelOf(m) return tonumber(m.level) or 0 end
local rosterView = M.view({ key = "guildroster", text = memberText, prompt = "Show only the members with",
  listOrder = "Roster order", sorts = { { "Name", function(m) return m.name end },
    { "Level: highest", levelOf, desc = true }, { "Class", function(m) return m.class end },
    { "Rank", function(m) return m.rank end },
    { "Zone", function(m) return m.online and m.zone or "~" end } } }) -- (the offline members last)

local function targetName()
  local _, name, raw = API.character.Gauge(6)
  if raw == -1 or not name or name == "" then return nil end
  return name
end

local function enabled(child) return API.windows.ChildState(GW, child) ~= false end

-- A row number in the quarter-second display cache can now belong to someone
-- else. Check the live selection on a press and again after a modal.
local function stillSelected(who)
  local _, _, row = API.windows.ListInfo(GW, "MemberList")
  local member = row and row >= 0 and API.windows.ListRow(GW, "MemberList", row)
  if member and who ~= "" and member[1] == who then return true end
  roster.at = nil
  return false
end

local function confirmMember(guild, who, child, prompt)
  state.confirm = { prompt, function()
    if API.windows.Text(GW, "GuildName") == guild and stillSelected(who)
        and API.windows.ChildState(GW, child) == true then
      API.windows.ClickChild(GW, child, "left")
    end
  end }
end

-- The Access page's rank box of a member (the child "GT_Member_List:<row>"): its child, choices and the chosen one.
local function rankBox(name)
  for i = 0, (API.windows.ListInfo(GW, "GT_Member_List") or 0) - 1 do
    local r = API.windows.ListRow(GW, "GT_Member_List", i)
    if r and r[2] == name then
      local child = "GT_Member_List:" .. i
      local choices, chosen = API.windows.ComboInfo(GW, child)
      return child, choices or {}, chosen
    end
  end
end

-- The rank list's row of a rank name (for its rename: the list's double click).
local function rankRow(rank)
  for i = 0, (API.windows.ListInfo(GW, "GT_Rank_List") or 0) - 1 do
    local r = API.windows.ListRow(GW, "GT_Rank_List", i)
    if r and r[2] == rank then return i end
  end
end

-- The picked member's rank box and their rank's row, read every 0.25 s while the same member is picked (each is a
-- scan of a list); an action on them finds them again first.
local rankCache = { at = nil }
local function memberRanks(who, rank)
  local c, now = rankCache, ui.GetTime()
  if not c.at or now - c.at >= ROSTER_REFRESH or now < c.at or who ~= c.who or rank ~= c.rank then
    c.at, c.who, c.rank = now, who, rank
    c.child, c.choices = rankBox(who)
    c.row = rankRow(rank)
  end
  return c.child, c.choices, c.row
end

local ranking = nil -- the member whose new rank is being picked: { name, child, choices, chosen }
local rankFocused = nil

-- Testing: the pack's settings file test.open = ...,guild opens it once, 6 s after
-- zoning in (closed first when the game restored it, so it takes the pad as a window opened in play does).
-- (the setting does not change in play: once it is read without guild, the hook stays off, as M.testShow does)
local testAt, testOff
local function testOpen()
  if testOff or GPSTATE["test_guild"] or not API.session.InGame() then return end
  if not (","..(ui.GetSetting("test.open") or "")..","):find(",guild,", 1, true) then
    testOff = true
    return
  end
  testAt = testAt or ui.GetTime()
  if ui.GetTime() - testAt > 6 then
    GPSTATE["test_guild"] = true
    API.windows.Show(GW, true)
  elseif ui.GetTime() - testAt > 5 then
    API.windows.Show(GW, false)
  end
end

-- The message of the day without its markup, on one line, and shortened to `w` (kept while the text and the size
-- are: it can be a long text).
local motdRaw, motdW, motdS, motdPlain, motdFit = nil, nil, nil, "", ""
local function motdLine(raw, w)
  if raw ~= motdRaw then
    motdRaw, motdW = raw, nil
    motdPlain = (raw:gsub("<[^>]*>", ""):gsub("%s+", " "))
  end
  if w ~= motdW or T.S ~= motdS then
    motdW, motdS = w, T.S
    motdFit = T.fit(motdPlain ~= "" and motdPlain or "(none)", w)
  end
  return motdPlain, motdFit
end

local BANNER_LAYERS = { "BannerBackgroundPreview", "BannerEmblemPreview" }

local function bannerPreview(x, y, size)
  local drawn = false
  for _, id in ipairs(BANNER_LAYERS) do
    local tex, u0, v0, u1, v1 = API.windows.ChildArt(GW, id, "decal")
    if type(tex) == "userdata" then
      local r, g, b, a = API.windows.ChildColor(GW, id, "decal")
      ui.DrawImage(tex, x, y, x + size, y + size, u0, v0, u1, v1, r or 1, g or 1, b or 1, a or 1)
      drawn = true
    end
  end
  return drawn
end

local function banners(x0, y0, x1, y1, wx, wy)
  local leftW = (x1 - x0) * 0.59
  local rightX = x0 + leftW + T.px(24)
  local bw, bh = x1 - rightX, T.px(64)
  local buttons, focusedRow
  local editing = API.windows.ChildShown(GW, "SaveBannerSettings") == true
  local enteredEditor = editing and not bannerWasEditing
  if bannerWasEditing and not editing then bannerList.focusNext = 1 end
  bannerWasEditing = editing
  T.font(22)
  T.draw(x0, y0, CH.text(GW, "TimeRemainingValueLabel"), C.text)
  T.unfont()
  if editing then
    local size = math.min(leftW, T.px(320))
    local y = y0 + T.px(48)
    if bannerPreview(x0, y, size) then y = y + size + T.px(20) end
    T.font(20)
    T.draw(x0, y, "Background pattern " .. CH.text(GW, "BannerBackgroundPattern"), C.dim)
    T.draw(x0, y + T.px(30), "Emblem pattern " .. CH.text(GW, "BannerEmblemPattern"), C.dim)
    T.unfont()
    buttons = {
      { "Layer1TexturePrev", "Previous background" }, { "Layer1TextureNext", "Next background" },
      { "Layer1ColorBtn", "Background color" }, { "Layer2TexturePrev", "Previous emblem" },
      { "Layer2TextureNext", "Next emblem" }, { "Layer2ColorBtn", "Emblem color" },
      { "SaveBannerSettings", "Save" }, { "CancelEditBanner", "Cancel" },
    }
  else
    local y = y0 + T.px(48)
    local half = (leftW - T.px(10)) / 2
    ui.SetCursorPos(x0 - wx, y - wy)
    CH.combo(bannerControls, GW, "BannerFilter", "Kit type", half, T.px(70), { keep = true })
    ui.SameLine(0, T.px(10))
    CH.toggle(GW, "ShowAllPossibleBannersButton", "Show all kits", half, T.px(70), { keep = true })
    y = y + T.px(86)
    local listH = (y1 - y) * 0.57
    ui.SetCursorPos(x0 - wx, y - wy)
    local noData = API.windows.ChildShown(GW, "BannerData") == false
    focusedRow = CH.list(GW, "BannerKitList", bannerList, leftW, listH, { rowH = 52, font = 19,
      empty = noData and "No banner data from this server." or "No banner kits listed.", columns = { { 2, 1 } } })
    W.toSide(bannerSide, focusedRow)
    y = y + listH + T.px(15)
    local size = math.min(T.px(154), y1 - y)
    local textX = x0
    if size > 0 and bannerPreview(x0, y, size) then textX = x0 + size + T.px(15) end
    TB.draw(CH.text(GW, "BannerDescription"), textX, y, x0 + leftW, y1, bannerDescription)
    buttons = {
      { "PlantBannerButton", "Plant banner", "At your location" }, { "RemoveBannerButton", "Remove banner" },
      { "EditBannerButton", "Edit appearance" }, { "RefreshBannerListButton", "Refresh kits" },
    }
  end
  for i, b in ipairs(buttons) do
    ui.SetCursorPos(rightX - wx, y0 + (i - 1) * (bh + T.px(9)) - wy)
    if not editing then W.sideBefore(bannerSide, i) end
    if enteredEditor and i == 3 then ui.SetKeyboardFocusHere() end
    CH.button(GW, b[1], b[2], bw, bh, { sub = b[3], align = 0, primary = b[1] == "SaveBannerSettings" })
    if not editing then W.sideAfter(bannerSide, i, #buttons, bannerList) end
  end
end

-- The Information page: the guild's chat channel and web page, each typed on the keys and sent at once (Update)
-- where the rank may set it, with Join / View beside it.
local function information(x0, y0, x1, wx, wy)
  local fw = math.min(x1 - x0, T.px(1200))
  local bw, fh, gap = T.px(240), T.px(84), T.px(14)
  local ew = fw - bw - gap
  local function row(y, caption, key, child, update, prompt, max, other, otherLabel, otherSub)
    y = y + CH.caption(x0, y, caption) + T.px(10)
    ui.SetCursorPos(x0 - wx, y - wy)
    local text = CH.text(GW, child)
    CH.edit(infoControls, key, prompt, text, function(t)
      API.windows.SetText(GW, child, t)
      API.windows.ClickChild(GW, update, "left")
    end, ew, fh, { max = max }, not CH.enabled(GW, child))
    ui.SameLine(0, gap)
    CH.button(GW, other, otherLabel, bw, fh, { keep = true, sub = otherSub, align = 0, disabled = text == "" })
    return y + fh + T.px(30)
  end
  local y = row(y0, "Guild channel", "guildchannel", "ChannelInput", "UpdateChannel",
    "The guild's chat channel (the leader sets it)", 255, "JoinChannel", "Join", "The channel")
  row(y, "Guild web page", "guildurl", "URLInput", "UpdateURL", "The guild's web address", 512, "GotoURL", "View",
    "In the browser")
end

-- The Ranks page's permissions (30 rows: the name, then "X" in each rank's column that has it; a cell the game does
-- not let you change is coloured grey), read again every 0.25 s and after a change is asked.
local permCache = { at = nil, rows = {} }
local function permissions()
  local c, now = permCache, ui.GetTime()
  if not c.at or now - c.at >= ROSTER_REFRESH or now < c.at then
    c.at = now
    local n = API.windows.ListInfo(GW, "GT_Permissions_List") or 0
    local rows = c.rows
    for i = 0, n - 1 do rows[i + 1] = API.windows.ListRow(GW, "GT_Permissions_List", i) or {} end
    for k = #rows, n + 1, -1 do rows[k] = nil end
  end
  return c.rows
end

local permRankName = ""
local function ranksPage(x0, y0, x1, y1, wx, wy)
  local leftW = (x1 - x0) * 0.4
  CH.caption(x0, y0, "Ranks (A renames one where your rank may)")
  local ly = y0 + T.px(34)
  ui.SetCursorPos(x0 - wx, ly - wy)
  local row, texts = CH.list(GW, "GT_Rank_List", rankList, leftW, y1 - ly, { rowH = 56,
    draw = function(_, t, rx0, ry0, rx1, ry1, focused)
      T.font(22)
      T.textIn(rx0 + T.px(18), ry0, rx0 + T.px(60), ry1, t[1] or "", C.dim, 0)
      T.textIn(rx0 + T.px(60), ry0, rx1 - T.px(170), ry1, t[2] or "", focused and C.accent or C.text, 0)
      local n = tonumber(t[3]) or 0
      T.textIn(rx1 - T.px(170), ry0, rx1 - T.px(18), ry1, n == 1 and "1 member" or (n .. " members"), C.dim, 1)
      T.unfont()
    end,
    onA = function(r)
      -- the rank list's double click: the stock text entry asks for the name (where the game allows it)
      API.windows.ListClick(GW, "GT_Rank_List", r, "double")
      if pad.navVisible() then pad.set_mode("cursor") end
    end })
  if row and row + 1 ~= permRank or (row and texts and texts[2] ~= permRankName) then
    permRank, permRankName = row + 1, texts and texts[2] or ""
  end
  -- the focused rank's permissions
  local rx0 = x0 + leftW + T.px(30)
  local rw = x1 - rx0
  CH.caption(rx0, y0, "Permissions of rank " .. permRank .. (permRankName ~= "" and ("  " .. permRankName) or ""))
  local rows = permissions()
  local col = permRank + 1
  ui.SetCursorPos(rx0 - wx, ly - wy)
  local visible = math.max(1, math.floor((y1 - ly + T.px(10)) / (T.px(52) + T.px(10))))
  permList.shown = visible
  W.list("guildperms", permList, #rows, visible, 52, rw, function(i, ax0, ay0, ax1, ay1)
    local r = rows[i]
    local fixed = r.colors and r.colors[col] ~= nil
    local has = r[col] == "X"
    local a = fixed and 0.5 or 1
    T.font(21)
    T.textIn(ax0 + T.px(18), ay0, ax1 - T.px(150), ay1, r[1] or "", C.text, 0, a)
    T.textIn(ax1 - T.px(150), ay0, ax1 - T.px(18), ay1, has and "Yes" or "No", has and C.accent or C.faint, 1, a)
    T.unfont()
  end, function(i)
    local r = rows[i]
    if r and not (r.colors and r.colors[col] ~= nil) then
      API.windows.ListClick(GW, "GT_Permissions_List", i - 1, "left", permRank)
      permCache.at = nil
    end
  end)
end

-- Goes to page k (PAGES): the stock tab box's page, the pad's focus on the page's first control.
local function setPage(k)
  page = k
  bannerPage = k == 4
  API.windows.SetTabPage(GW, "Subwindows", PAGES[k][2])
  if k == 1 then listState.focusNext = 1
  elseif k == 2 then infoControls.refocus = "editguildchannel"
  elseif k == 3 then rankList.focusNext = 1; permCache.at = nil
  else bannerList.focusNext = 1 end
end

-- The keyboard for the roster's own texts (not the Search's).
local function typeFor(purpose, prompt, text, who)
  F.target = nil
  K.open(kb, prompt, text, 255)
  kb.purpose, kb.member = purpose, who
end

ui.window("Guild", function()
  testOpen()
  if not W.shown(GW) then
    kb.open, state.confirm = false, nil
    ranking, rankFocused = nil, nil -- (the picker is for the member picked while it was open)
    bannerControls.pick, bannerWasEditing = nil, false
    infoControls.kb.open, infoControls.edit = false, nil
    F.target = nil
    wasShown = false
    roster.at, rankCache.at, permCache.at = nil, nil, nil -- (read afresh when it opens again)
    return
  end
  T.frame()
  M.frame()
  -- the pad's focus starts on the page's first control
  local tabPage = PAGE_OF_TAB[API.windows.TabPage(GW, "Subwindows") or 0] or 1
  if not wasShown or tabPage ~= page then setPage(tabPage) end
  wasShown = true
  local name = API.windows.Text(GW, "GuildName")
  if name ~= state.guild then
    state.guild, state.confirm, kb.open, F.target = name, nil, false, nil
    ranking, rankFocused = nil, nil
    roster.at, rankCache.at, permCache.at = nil, nil, nil
  end
  local inGuild = name ~= nil and name ~= ""
  local showOffline, hideAlts = toggle("ShowOfflineButton"), toggle("HideAltButton")
  local all, view, selected, online
  if inGuild and page == 1 then all, view, selected, online = members(showOffline, hideAlts) end
  local hints = { { "b", "Close" } }
  local pageHints, nextHint = { "lb", "Previous" }, { "rb", "Next" }
  if inGuild then
    local bannerBack = API.windows.ChildShown(GW, "SaveBannerSettings") == true and "Cancel" or "Close"
    if page == 4 then
      hints = CH.hints(bannerControls, { pageHints, nextHint, { "a", "Select" }, { "b", bannerBack } })
    elseif page == 2 then
      hints = CH.hints(infoControls, { pageHints, nextHint, { "a", "Select" }, { "b", "Close" } })
    elseif page == 3 then
      hints = { pageHints, nextHint, { "a", "Select" }, { "b", "Close" } }
    else
      hints = { pageHints, nextHint, { "x", showOffline and "Hide offline" or "Show offline" },
        { "y", hideAlts and "Show alts" or "Hide alts" }, { "a", "Select" },
        { "b", (kb.open or state.confirm) and "Cancel" or "Close" } }
    end
  end
  if W.begin("Guild", { w = 1720, h = 960, title = inGuild and name or "Guild",
        subtitle = inGuild and (page == 1 and #all .. " members, " .. online .. " online" or PAGES[page][1]) or "",
        hints = kb.open and K.HINTS or hints }) then
    local x0, y0, x1, y1, cw = W.area()
    local wx, wy = ui.GetWindowPos()
    if inGuild and not kb.open and not state.confirm and not ranking and not CH.busy(bannerControls)
        and not CH.busy(infoControls) then
      local go
      for k, p in ipairs(PAGES) do
        if k == 1 then ui.SetCursorPos(x0 - wx, y0 - wy) else ui.SameLine() end
        if T.button("##guildPage" .. k, p[1], T.px(180), T.px(50), { primary = page == k }, pad) and k ~= page then
          go = k
        end
      end
      if W.pressed("lb") then go = page > 1 and page - 1 or #PAGES
      elseif W.pressed("rb") then go = page < #PAGES and page + 1 or 1 end
      if page == 1 then
        -- Invite and Dump: not about the picked member
        local target = targetName()
        ui.SameLine(0, T.px(40))
        if T.button("##invite", "Invite " .. (target or "your target"), T.px(380), T.px(50),
              { disabled = not target or not enabled("InviteButton") }, pad) then
          state.confirm = { "Invite " .. target .. " into the guild?", function()
            if targetName() == target and API.windows.ChildState(GW, "InviteButton") == true then
              API.windows.ClickChild(GW, "InviteButton", "left")
            end
          end }
        end
        ui.SameLine()
        CH.button(GW, "DumpButton", "Dump roster", T.px(220), T.px(50), { keep = true })
      end
      if go then setPage(go) end
      y0 = y0 + T.px(64)
      if page == 1 then
        if W.pressed("x") then API.windows.ClickChild(GW, "ShowOfflineButton", "left") end
        if W.pressed("y") then API.windows.ClickChild(GW, "HideAltButton", "left") end
      end
    elseif inGuild and kb.open then
      y0 = y0 + T.px(64)
    end
    if state.confirm then
      W.confirm(state)
    elseif ranking then
      -- the ranks the game lets this member be moved to
      T.font(24)
      T.draw(x0, y0, "New rank for " .. ranking.name, C.text)
      T.unfont()
      local gw, gh = (cw - 3 * T.px(14)) / 4, T.px(96)
      for i, ch in ipairs(ranking.choices) do
        if (i - 1) % 4 ~= 0 then ui.SameLine(0, T.px(14)) else ui.SetCursorPos(x0 - wx, y0 + T.px(56) + (i - 1) // 4 * (gh + T.px(14)) - wy) end
        if i == 1 and rankFocused ~= ranking then
          ui.SetKeyboardFocusHere()
          rankFocused = ranking
        end
        local current = i - 1 == ranking.chosen
        if T.button("##rk" .. i, ch, gw, gh, { sub = current and "Current" or nil, primary = current }, pad) and ui.GetTime() - ranking.at > 0.4 then
          if not current then
            -- the member's rank box found again by name: the Access page's rows may have changed since the picker
            -- opened, and a row number would then set another member's rank; the choice is checked to still be
            -- the one shown
            local child, choices = rankBox(ranking.name)
            if child and choices[i] == ch and stillSelected(ranking.name) and enabled(child) then
              API.windows.ComboSelect(GW, child, i - 1)
            end
          end
          ranking, rankFocused = nil, nil
          listState.focusNext = 1
          break
        end
      end
    elseif not inGuild then
      T.draw(x0, y0, "You are not in a guild.", C.dim)
      ui.Dummy(1, 1)
    elseif page == 4 then
      if not CH.modal(bannerControls, x0, y0, x1, y1) then banners(x0, y0, x1, y1, wx, wy) end
    elseif page == 2 then
      if not CH.modal(infoControls, x0, y0, x1, y1) then information(x0, y0, x1, wx, wy) end
    elseif page == 3 then
      ranksPage(x0, y0, x1, y1, wx, wy)
    else
      -- Returning to the roster via a shoulder button can change the page after the window title was drawn.
      if not all then all, view, selected, online = members(showOffline, hideAlts) end
      local shownMembers = M.order(rosterView, view, roster.at)
      -- the message of the day
      local motd = API.windows.Text(GW, "MOTDViewer") or ""
      local author = API.windows.Text(GW, "MOTDAuthorLabel") or ""
      local mh = T.px(96)
      local bw = T.px(260)
      T.rect(x0, y0, x1 - bw - T.px(14), y0 + mh, C.sunken, 1, T.px(12))
      T.font(17)
      T.draw(x0 + T.px(16), y0 + T.px(10), "MESSAGE OF THE DAY" .. (author ~= "" and ("  -  " .. author) or ""), C.dim)
      T.unfont()
      T.font(22)
      local plain, line = motdLine(motd, x1 - bw - x0 - T.px(50))
      T.draw(x0 + T.px(16), y0 + T.px(44), line, plain ~= "" and C.text or C.faint)
      T.unfont()
      ui.SetCursorPos(x1 - bw - wx, y0 - wy)
      if T.button("##motd", "Set MOTD", bw, mh, { disabled = not enabled("UpdateMOTDButton") or kb.open }, pad) then
        typeFor("motd", "The guild's message of the day", plain)
      end
      -- the members: Search and Sort, then the list
      local ly = y0 + mh + T.px(18)
      local listW = cw * 0.6
      if not kb.open then ly = M.viewBar(F, rosterView, x0, x0 + listW, ly, { h = 56, list = listState }) end
      T.font(17)
      local cols = { 0.02, 0.33, 0.58, 0.75 }
      local labels = { "NAME", "LEVEL / CLASS", "RANK", "ZONE / LAST ON" }
      for i, l in ipairs(labels) do T.draw(x0 + listW * cols[i], ly, l, C.dim) end
      T.unfont()
      ly = ly + T.px(32)
      ui.SetCursorPos(x0 - wx, ly - wy)
      if #shownMembers == 0 then
        T.draw(x0, ly + T.px(10), #view > 0 and "No members match the search."
          or (showOffline and "No members." or "No members online (X shows the offline ones)."), C.dim)
        ui.Dummy(1, 1)
      else
        listState.selected = nil
        for i, m in ipairs(shownMembers) do if m == selected then listState.selected = i end end
        local visible = math.max(1, math.floor((y1 - ly + T.px(10)) / (T.px(56) + T.px(10))))
        listState.shown = visible
        local focusedRow = W.list("members", listState, #shownMembers, visible, 56, listW, function(i, rx0, ry0, rx1, ry1)
          local m = shownMembers[i]
          local col = m.online and C.text or C.faint
          if i == listState.selected then col = C.accent end
          local w = rx1 - rx0
          T.font(22)
          T.textIn(rx0 + w * cols[1], ry0, rx0 + w * cols[2] - T.px(8), ry1, m.name .. (m.alt and " (alt)" or ""), col, 0)
          T.textIn(rx0 + w * cols[2], ry0, rx0 + w * cols[3] - T.px(8), ry1, m.level .. " " .. m.class, m.classColor or col, 0)
          T.textIn(rx0 + w * cols[3], ry0, rx0 + w * cols[4] - T.px(8), ry1, m.rank, col, 0)
          T.textIn(rx0 + w * cols[4], ry0, rx1 - T.px(12), ry1, m.online and m.zone or m.lastOn, col, 0)
          T.unfont()
        end, function(i)
          local m = shownMembers[i]
          local row = API.windows.ListRow(GW, "MemberList", m.row)
          if row and row[1] == m.name then API.windows.ListClick(GW, "MemberList", m.row, "left")
          else roster.at = nil end
        end)
        W.toSide(side, focusedRow)
      end
      -- the right side: the keyboard, or the actions
      local rx0 = x0 + listW + T.px(30)
      local rw = x1 - rx0
      local ry = y0 + mh + T.px(18)
      local function at(y) ui.SetCursorPos(rx0 - wx, y - wy) end
      if kb.open then
        local r = K.draw(kb, pad, rx0, ry, rw)
        if r == "ok" and F.target then
          F.target.set(kb.text)
        elseif r == "ok" and kb.purpose == "motd" then
          API.windows.SetText(GW, "MOTDInput", kb.text)
          API.windows.ClickChild(GW, "UpdateMOTDButton", "left")
        elseif r == "ok" and kb.purpose == "personal" and stillSelected(kb.member) and enabled("PersonalInput") then
          API.windows.SetText(GW, "PersonalInput", kb.text)
          API.windows.ClickChild(GW, "UpdatePersonalButton", "left")
        elseif r == "ok" and kb.purpose == "public" and stillSelected(kb.member) and enabled("PublicInput") then
          API.windows.SetText(GW, "PublicInput", kb.text)
          API.windows.ClickChild(GW, "UpdatePublicButton", "left")
        end
        if r then
          F.refocus = F.target and F.target.id
          F.target = nil
        end
      else
        local bh = T.px(50) -- (eleven actions)
        T.font(18)
        T.draw(rx0, ry, selected and (selected.name:upper() .. "  " .. selected.rank:upper()) or "SELECT A MEMBER ON THE LEFT", C.dim)
        T.unfont()
        ry = ry + T.px(34)
        local who = selected and selected.name or ""
        local boxChild, boxChoices
        if selected then boxChild, boxChoices = memberRanks(who, selected.rank) end
        local personal = selected and (API.windows.ListRow(GW, "NoteList", selected.row) or {})[3] or ""
        -- the Tribute page's row of the member: name, tribute state, trophy state, donations, last donation
        local trib = selected and API.windows.ListRow(GW, "TributeList", selected.row) or {}
        local tribSub = selected and ("Tribute " .. (trib[2] or "") .. ", donated " .. (trib[4] or "0") ..
          ((trib[5] or "") ~= "" and (", last " .. trib[5]) or "")) or "Select a member"
        local isAlt = select(2, API.windows.ChildState(GW, "AltFlagButton")) == true
        local actions = {
          { "##tell", "Send a tell", "Opens the chat with /tell", selected ~= nil and selected.online, function()
            W.chat("/tell " .. who .. " ")
          end },
          { "##promote", "Promote", "One rank up", enabled("PromoteButton"), function()
            confirmMember(name, who, "PromoteButton", "Promote " .. who .. "?")
          end },
          { "##demote", "Demote", "One rank down", enabled("DemoteButton"), function()
            confirmMember(name, who, "DemoteButton", "Demote " .. who .. "?")
          end },
          { "##leader", "Make leader", "Hand the guild over", enabled("MakeLeaderButton"), function()
            confirmMember(name, who, "MakeLeaderButton", "Make " .. who .. " the guild leader?")
          end },
          { "##remove", "Remove", "Out of the guild", enabled("RemoveButton") and selected ~= nil, function()
            confirmMember(name, who, "RemoveButton", "Remove " .. who .. " from the guild?")
          end },
          { "##rank", "Set rank", "Pick from the ranks you may give", boxChild ~= nil and enabled(boxChild) and #boxChoices > 1,
            function()
              -- (read afresh: the shown box may be up to 0.25 s old, and the picker marks the current rank)
              local child, choices, chosen = rankBox(who)
              if child then ranking = { name = who, child = child, choices = choices, chosen = chosen, at = ui.GetTime() } end
            end },
          { "##alt", "Alt flag", selected and (isAlt and "Marked as an alt" or "Not marked as an alt") or "",
            selected ~= nil and enabled("AltFlagButton"), function()
              API.windows.ClickChild(GW, "AltFlagButton", "left")
            end },
          { "##public", "Public note", selected and selected.note ~= "" and selected.note or "The guild sees it",
            selected ~= nil and enabled("PublicInput"), function()
              typeFor("public", "Public note on " .. who, selected.note, who)
            end },
          { "##personal", "Personal note", personal ~= "" and personal or "Only you see it", selected ~= nil, function()
            typeFor("personal", "Your note on " .. who, personal, who)
          end },
          { "##tribute", "Tribute opt out", tribSub, enabled("TributeOptOutButton"), function()
            confirmMember(name, who, "TributeOptOutButton", "Opt " .. who .. " out of the guild tribute?")
          end },
          { "##trophy", "Trophy opt out", selected and ("Trophy tribute " .. (trib[3] or "")) or "",
            enabled("TrophyTributeOptOutButton"), function()
              confirmMember(name, who, "TrophyTributeOptOutButton", "Opt " .. who .. " out of the trophy tribute?")
            end },
        }
        for k, a in ipairs(actions) do
          at(ry)
          W.sideBefore(side, k)
          if T.button(a[1], a[2], rw, bh, { sub = a[3], disabled = not selected or not a[4], align = 0 }, pad)
              and stillSelected(who) then a[5]() end
          W.sideAfter(side, k, #actions, listState)
          ry = ry + bh + T.px(6)
        end
      end
    end
  end
  local close = W.finish()
  if close and ranking then
    close, ranking, rankFocused = false, nil, nil
    listState.focusNext = 1
  end -- B leaves the rank picker
  if page == 4 then
    if not CH.back(bannerControls, close) then return end
    if API.windows.ChildShown(GW, "SaveBannerSettings") == true then
      API.windows.ClickChild(GW, "CancelEditBanner", "left")
      return
    end
  elseif page == 2 then
    if not CH.back(infoControls, close) then return end
  end
  if close and kb.open and F.target then F.refocus, F.target = F.target.id, nil end
  if W.back(close, state, kb, listState) then API.windows.Show(GW, false) end
end)
