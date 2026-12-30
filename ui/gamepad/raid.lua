-- Raid (gamepad pack): stands in for RaidWindow (the raid key, the EQ menu's Raid; an invitation opens it too). The
-- raid's buttons along the top (accept or decline an invitation, invite the target, leave, lock, the loot options,
-- the message of the day), the members by group on the left, and the leader's actions for the picked member on the
-- right: open their member menu, send a tell, move them to a group, or set their note (shown in their row).
-- Right-clicking a member or pressing Y on one opens that same menu. X searches the members by name on the keys (a
-- part of the name is enough; Done on an empty search shows them all). Each is the stock window's own button, shown
-- and enabled as the game
-- has it (hs.ChildShown, hs.ChildState); a note goes through the window's note list, note input and Update.
local API = hs.UI
local clicks = dofile("lib/click_casting.lua")
local preview = {}
local T = dofile("lib/theme.lua")
local pad = dofile("lib/pad.lua")
local W = dofile("lib/window.lua")
local K = dofile("lib/keyboard.lua")
local E = dofile("lib/extensions.lua")
local C = T.C

local RW = "RaidWindow"
local INVITE_EXPED = { "RAID_InviteExpedButton", "Invite Expedition", "Expedition members to raid" }
local INVITE_TASK = { "RAID_InviteTaskButton", "Invite Task", "Shared task members to raid" }
local listState = {}
local wasShown = false
local state = {} -- the question (W.confirm)
local kb = K.new()
local side = {} -- W.toSide
local pickFocused, pickAt = nil, 0
local picking = nil -- the member "Move to a group" picks a group for (a 12-button picker over the window)
local kbNote = nil -- the member and original note while the keyboard is open
local kbSearch = false -- the keyboard types the member search
local search = "" -- the member search: the members whose name holds it (any case)
local found, foundFrom, foundFor = {}, nil, nil -- the members it finds, kept while the list and the search are

-- The members whose name holds the search (all of them with no search).
local function filtered(list)
  if search == "" then return list end
  if foundFrom ~= list or foundFor ~= search then
    found, foundFrom, foundFor = {}, list, search
    local want = search:lower()
    for _, m in ipairs(list) do
      if m.name:lower():find(want, 1, true) then found[#found + 1] = m end
    end
  end
  return found
end

local function shown(child) return API.windows.ChildShown(RW, child) ~= false end
local function enabled(child) return API.windows.ChildState(RW, child) ~= false end

-- By group (none last), then by name.
local function byGroup(a, b)
  local ga, gb = a.group or 99, b.group or 99
  if ga ~= gb then return ga < gb end
  return a.name < b.name
end

-- Both stock lists (in groups, then not in one) as one: { list, row (0-based), group, name, level, class, rank }.
local function readMembers()
  local out = {}
  for _, l in ipairs({ "RAID_PlayerList", "RAID_NotInGroupPlayerList" }) do
    local rows = API.windows.ListInfo(RW, l)
    for i = 0, (rows or 0) - 1 do
      local r = API.windows.ListRow(RW, l, i)
      if r then
        out[#out + 1] = { list = l, row = i, group = tonumber(r[1] or ""), name = r[2] or "", level = r[3] or "",
          class = r[4] or "", classColor = r.colors and r.colors[4], role = r[5] or "", rank = r[6] or "" }
      end
    end
  end
  -- the members' notes (the note list: group, name, note)
  local notes = {}
  for i = 0, (API.windows.ListInfo(RW, "RAID_NoteList") or 0) - 1 do
    local r = API.windows.ListRow(RW, "RAID_NoteList", i)
    if r and r[2] then notes[r[2]] = { row = i, note = r[3] or "" } end
  end
  for _, m in ipairs(out) do
    local n = notes[m.name]
    m.note, m.noteRow = n and n.note or "", n and n.row
  end
  table.sort(out, byGroup)
  return out
end

-- The members, read again every 0.25 s, when either list's row count changes, and when the window opens: reading
-- them is a row at a time from the stock lists. (Who is selected is read every frame, below.)
local REFRESH = 0.25
local memberList, membersAt, memberRows = {}, nil, -1
local function members(rowsIn, rowsOut)
  local now = ui.GetTime()
  local rows = (rowsIn or 0) * 1000 + (rowsOut or 0)
  if not membersAt or now - membersAt >= REFRESH or now < membersAt or rows ~= memberRows then
    memberList, membersAt, memberRows = readMembers(), now, rows
  end
  return memberList
end

-- The message of the day without its markup, on one line, shortened to `w` (kept while the text and the size are).
local motdRaw, motdW, motdS, motdPlain, motdFit = nil, nil, nil, "", ""
local function motdLine(w)
  local raw = API.windows.Text(RW, "MOTDViewer") or ""
  if raw ~= motdRaw then
    motdRaw, motdW = raw, nil
    motdPlain = (raw:gsub("<[^>]*>", ""):gsub("%s+", " "))
  end
  if w ~= motdW or T.S ~= motdS then
    motdW, motdS = w, T.S
    motdFit = T.fit("MOTD: " .. (motdPlain ~= "" and motdPlain or "(none)"), w)
  end
  return motdPlain, motdFit
end

-- Resolve the named member in the current stock lists before selecting them or opening their menu: cached row
-- numbers can have changed. The picker also acts on the member it was opened for, even if selection moved.
local function selectMember(name, button)
  for _, l in ipairs({ "RAID_PlayerList", "RAID_NotInGroupPlayerList" }) do
    local rows, _, sel = API.windows.ListInfo(RW, l)
    for i = 0, (rows or 0) - 1 do
      local r = API.windows.ListRow(RW, l, i)
      if r and r[2] == name then
        if button == "right" or sel ~= i then API.windows.ListClick(RW, l, i, button or "left") end
        return true
      end
    end
  end
  return false
end

-- The note list follows join order, independent of the two member lists.
-- Resolve it again on submit even if its row count hasn't changed.
local function saveNote(edit, text)
  if not shown("UpdateMOTDButton") then return end
  for i = 0, (API.windows.ListInfo(RW, "RAID_NoteList") or 0) - 1 do
    local row = API.windows.ListRow(RW, "RAID_NoteList", i)
    if row and row[2] == edit.name then
      if (row[3] or "") ~= edit.note then return end
      if API.windows.ListClick(RW, "RAID_NoteList", i, "left") and enabled("NoteEdit") then
        API.windows.SetText(RW, "NoteEdit", text)
        if enabled("NoteUpdateButton") then API.windows.ClickChild(RW, "NoteUpdateButton", "left") end
      end
      return
    end
  end
end

local function targetName()
  local _, name, raw = API.character.Gauge(6)
  if raw == -1 or not name or name == "" then return nil end
  return name
end

-- Testing: the pack's settings file test.open = ...,raid opens it once, 6 s after
-- zoning in (closed first when the game restored it, so it takes the pad as a window opened in play does).
-- (the setting does not change in play: once it is read without raid, the hook stays off, as M.testShow does)
local testAt, testOff
local function testOpen()
  if testOff or GPSTATE["test_raid"] or not API.session.InGame() then return end
  if not (","..(ui.GetSetting("test.open") or "")..","):find(",raid,", 1, true) then
    testOff = true
    return
  end
  testAt = testAt or ui.GetTime()
  if ui.GetTime() - testAt > 6 then
    GPSTATE["test_raid"] = true
    API.windows.Show(RW, true)
  elseif ui.GetTime() - testAt > 5 then
    API.windows.Show(RW, false)
  end
end

ui.window("Raid", function()
  testOpen()
  if not W.shown(RW) then
    E.Reset()
    kb.open, state.confirm = false, nil
    picking, pickFocused = nil, nil -- (the picker is for the member picked while it was open)
    search, kbSearch = "", false -- (each opening shows every member)
    wasShown = false
    membersAt = nil -- (read afresh when it opens)
    return
  end
  T.frame()
  -- the pad's focus starts on the list
  if not wasShown then listState.focusNext = 1 end
  wasShown = true
  local rowsIn, _, selIn = API.windows.ListInfo(RW, "RAID_PlayerList")
  local rowsOut, _, selOut = API.windows.ListInfo(RW, "RAID_NotInGroupPlayerList")
  local all = members(rowsIn, rowsOut)
  local list = filtered(all)
  local selected
  for i, m in ipairs(list) do
    local sel = m.list == "RAID_PlayerList" and selIn or selOut
    if sel == m.row then selected = i end
  end
  local count = API.windows.Text(RW, "RAID_PlayerCountLabel") or "0"
  local avg = API.windows.Text(RW, "RAID_LevelAverageLabel") or "0"
  local inRaid = #all > 0
  if kb.open and kbNote and (not inRaid or not shown("UpdateMOTDButton")) then
    kb.open, kbNote = false, nil
  end
  local contextMenus = API.menus.Contexts() ~= false
  local hints = { { "a", "Select" }, { "b", (state.confirm or picking or E.HasReview()) and "Cancel" or "Close" } }
  if contextMenus and inRaid and not state.confirm and not picking then table.insert(hints, 2, { "y", "Member actions" }) end
  if inRaid and not state.confirm and not picking then table.insert(hints, 2, { "x", "Search" }) end
  local subtitle = inRaid and (count .. " players, average level " .. avg) or "Not in a raid"
  if inRaid and search ~= "" then subtitle = subtitle .. "  ·  \"" .. search .. "\": " .. #list .. " found" end
  if W.begin("Raid", { w = 1720, h = 960, title = "Raid",
        subtitle = subtitle,
        hints = kb.open and K.HINTS or hints }) then
    local x0, y0, x1, y1, cw = W.area()
    local wx, wy = ui.GetWindowPos()
    if state.confirm or picking or kb.open then E.Reset() end
    if state.confirm then
      W.confirm(state)
    elseif picking then
      -- the twelve groups (the stock RAID_Group1Button .. RAID_Group12Button), 4 x 3
      T.font(24)
      T.draw(x0, y0, "Move " .. picking .. " to group", C.text)
      T.unfont()
      local gw, gh = (cw - 3 * T.px(14)) / 4, T.px(110)
      for g = 1, 12 do
        if (g - 1) % 4 ~= 0 then ui.SameLine(0, T.px(14)) else ui.SetCursorPos(x0 - wx, y0 + T.px(56) + (g - 1) // 4 * (gh + T.px(14)) - wy) end
        if g == 1 and picking ~= pickFocused then
          ui.SetKeyboardFocusHere()
          pickFocused = picking
        end
        local child = "RAID_Group" .. g .. "Button"
        -- (not in the first moment: the A that opened the picker is still down)
        if T.button("##g" .. g, "Group " .. g, gw, gh, { disabled = not enabled(child) }, pad) and ui.GetTime() - pickAt > 0.4 then
          if selectMember(picking) then API.windows.ClickChild(RW, child, "left") end
          picking, pickFocused = nil, nil
          listState.focusNext = 1
        end
      end
    else
      -- the raid's buttons
      local target = targetName()
      local top = {}
      if shown("RAID_AcceptButton") then top[#top + 1] = { "RAID_AcceptButton", "Accept", "Join the raid", true } end
      if shown("RAID_DeclineButton") then top[#top + 1] = { "RAID_DeclineButton", "Decline", "Turn it down", true } end
      if shown("RAID_InviteButton") then top[#top + 1] = { "RAID_InviteButton", "Invite", target or "your target" } end
      if shown("RAID_DisbandButton") and inRaid then
        top[#top + 1] = { "RAID_DisbandButton", "Leave", "Leave the raid", false, "Leave the raid?" }
      end
      if inRaid and shown("RAID_LockButton") then top[#top + 1] = { "RAID_LockButton", "Lock", "No more invitations" } end
      if inRaid and shown("RAID_UnlockButton") then top[#top + 1] = { "RAID_UnlockButton", "Unlock", "Allow invitations" } end
      if inRaid then top[#top + 1] = { "RAID_OptionsButton", "Loot options", "Loot type, looters", false, nil, true } end
      if inRaid then top[#top + 1] = { "##motd", "Set MOTD", "Message of the day" } end
      if shown(INVITE_EXPED[1]) then top[#top + 1] = INVITE_EXPED end
      if shown(INVITE_TASK[1]) then top[#top + 1] = INVITE_TASK end
      local cols = 5
      local topRows = math.max(1, math.ceil(#top / cols))
      local bw = (cw - (cols - 1) * T.px(10)) / cols
      local bh = T.px(84)
      for i, b in ipairs(top) do
        if (i - 1) % cols ~= 0 then ui.SameLine(0, T.px(10))
        else ui.SetCursorPos(x0 - wx, y0 + ((i - 1) // cols) * (bh + T.px(10)) - wy) end
        local child = b[1]
        local on = child == "##motd" and enabled("UpdateMOTDButton") or (child ~= "##motd" and enabled(child))
        if T.button("##top" .. i, b[2], bw, bh, { sub = b[3], align = 0, disabled = not on, primary = b[4] == true }, pad) then
          if child == "##motd" then
            local motd = (API.windows.Text(RW, "MOTDViewer") or ""):gsub("<[^>]*>", "")
            kbNote, kbSearch = nil, false
            K.open(kb, "The raid's message of the day", motd, 255)
          elseif b[5] then
            state.confirm = { b[5], function() API.windows.ClickChild(RW, child, "left") end }
          else
            API.windows.ClickChild(RW, child, "left")
            if b[6] and pad.navVisible() then pad.set_mode("cursor") end -- the raid options are not a pad window
          end
        end
      end
      local ly = y0 + topRows * (bh + T.px(10)) + T.px(6)
      -- the message of the day
      if inRaid then
        T.font(19)
        local motd, line = motdLine(cw * 0.6)
        T.draw(x0, ly, line, motd ~= "" and C.text or C.faint)
        T.unfont()
        ly = ly + T.px(38)
      end
      local listW = cw * 0.6
      ui.SetCursorPos(x0 - wx, ly - wy)
      if kb.open then
        local r = K.draw(kb, pad, x0, ly, math.min(cw, T.px(1100)))
        if r == "ok" and kbSearch then
          search = (kb.text:gsub("^%s+", ""):gsub("%s+$", ""))
          listState.offset, listState.focusNext = 0, 1
        elseif r == "ok" and kbNote then
          saveNote(kbNote, kb.text)
        elseif r == "ok" then
          API.windows.SetText(RW, "MOTDInput", kb.text)
          API.windows.ClickChild(RW, "UpdateMOTDButton", "left")
        end
      elseif not inRaid then
        E.Reset()
        T.draw(x0, ly + T.px(10), "Invite a target, your expedition or your shared task to start a raid.", C.dim)
        ui.Dummy(1, 1)
      else
        if W.pressed("x") then
          kbNote, kbSearch = nil, true
          K.open(kb, "Find a raid member", search, 64, true)
        end
        if #list == 0 then T.draw(x0, ly + T.px(10), "No member's name holds \"" .. search .. "\". X searches again.", C.dim) end
        listState.selected = selected
        local visible = math.max(1, math.floor((y1 - ly + T.px(10)) / (T.px(56) + T.px(10))))
        listState.shown = visible
        local castRow
        local focusedRow = W.list("raid", listState, #list, visible, 56, listW, function(i, rx0, ry0, rx1, ry1, focused)
          local m = list[i]
          local used, info
          if ui.IsItemHovered() and ui.IsMouseHoveringRect(rx0, ry0, rx1, ry1) then
            used, info = API.spells.ClickCastMember(true, m.name, preview)
            if used then castRow = i end
          end
          if contextMenus and ((not used and ui.IsItemClicked(ui.Mouse.Right) and not ui.GetIO().alt)
            or (focused and W.pressed("y"))) then
            selectMember(m.name, "right")
          end
          local w = rx1 - rx0
          local col = i == selected and C.accent or C.text
          -- the group as a badge, alternate groups tinted so they read as blocks
          local gx1 = rx0 + T.px(70)
          T.rect(rx0 + T.px(8), ry0 + T.px(8), gx1, ry1 - T.px(8), m.group and ((m.group % 2 == 0) and C.mana or C.exp) or C.sunken,
            m.group and 0.35 or 1, T.px(8))
          T.font(20)
          T.textIn(rx0 + T.px(8), ry0, gx1, ry1, m.group and ("G" .. m.group) or "-", C.text, 0.5)
          T.unfont()
          T.font(22)
          T.textIn(gx1 + T.px(14), ry0, rx0 + w * 0.42, ry1, m.name, col, 0)
          T.textIn(rx0 + w * 0.42, ry0, rx0 + w * 0.72, ry1, m.level .. " " .. m.class, m.classColor or col, 0)
          local role = (m.role:find("A", 1, true) and "MA " or "") .. (m.role:find("M", 1, true) and "MK " or "")
          local rank = role .. m.rank
          if m.note ~= "" then rank = (rank ~= "" and (rank .. "  ") or "") .. "\"" .. m.note .. "\"" end
          T.textIn(rx0 + w * 0.72, ry0, rx1 - T.px(12), ry1, T.fit(rank, rx1 - T.px(12) - rx0 - w * 0.72), C.dim, 0)
          T.unfont()
          if info then clicks.Preview(info) end
        end, function(i)
          if i ~= castRow then selectMember(list[i].name) end
        end)
        W.toSide(side, focusedRow)
        -- The picked member's menu and the shortcuts that use the pack's picker or keyboard.
        local rx0 = x0 + listW + T.px(30)
        local rw = x1 - rx0
        local m = selected and list[selected]
        T.font(18)
        -- (the heading on the MOTD's line: the buttons start level with the first row, so D-pad down from it
        -- goes down the list, not across; ImGui scores a button just below a row's middle as "down")
        T.draw(rx0, ly - T.px(38), m and (m.name:upper() .. (m.group and ("  GROUP " .. m.group) or "  NO GROUP")) or "SELECT A MEMBER ON THE LEFT", C.dim)
        T.unfont()
        ui.SetCursorPos(rx0 - wx, ly - wy)
        ui.BeginChild("##raidactions", rw, y1 - ly, false)
        local ax, ay = ui.GetCursorScreenPos()
        local actionW = ui.GetContentRegionAvail()
        local ry = ay
        local abh = T.px(72)
        local who = m and m.name or ""
        local actions = {
          { "##memberactions", "Member actions", "Leadership, marking, looters and groups", m ~= nil and enabled("RAID_MemberActionsButton"),
            function() if selectMember(who) then API.windows.ClickChild(RW, "RAID_MemberActionsButton", "left") end end },
          { "##tell", "Send a tell", "Opens the chat with /tell", m ~= nil, function() W.chat("/tell " .. who .. " ") end },
          -- (the game moves members only in a locked raid, CRaidWnd::UpdateButtons: for the leader of an unlocked
          -- one this locks it, and the picker's groups light up once the lock is back)
          { "##move", "Move to a group",
            enabled("RAID_Group1Button") and "Pick one of the 12" or (enabled("RAID_LockButton") and "Locks the raid first" or ""),
            m ~= nil and (enabled("RAID_Group1Button") or enabled("RAID_LockButton")), function()
              if not enabled("RAID_Group1Button") then API.windows.ClickChild(RW, "RAID_LockButton", "left") end
              picking, pickAt = who, ui.GetTime()
            end },
          -- (the leader's: the window shows the MOTD's Update to the leader only)
          { "##note", "Set note", m and m.note ~= "" and m.note or "Seen by the whole raid",
            m ~= nil and m.noteRow ~= nil and shown("UpdateMOTDButton"),
            function()
              local row = API.windows.ListRow(RW, m.list, m.row)
              local note = API.windows.ListRow(RW, "RAID_NoteList", m.noteRow)
              if row and row[2] == who and note and note[2] == who then
                kbNote, kbSearch = { name = who, note = note[3] or "" }, false
                K.open(kb, "Note for " .. who, kbNote.note, 63)
              else
                membersAt = nil
              end
            end },
        }
        if not contextMenus then
          -- Turning off context menus keeps the same native actions reachable as direct controls.
          table.remove(actions, 1)
          local function memberButton(child)
            return function() if selectMember(who) then API.windows.ClickChild(RW, child, "left") end end
          end
          local direct = {
            { "##assist", "Main Assist", "Delegate to the selected member", m ~= nil and enabled("RAID_MainAssistButton"),
              memberButton("RAID_MainAssistButton") },
            { "##marker", "Mark NPC", "Delegate target marking", m ~= nil and enabled("RAID_MarkNPCButton"),
              memberButton("RAID_MarkNPCButton") },
            { "##findpc", "Find PC", "Find a path to this member", m ~= nil and enabled("RAID_FindPCButton"),
              memberButton("RAID_FindPCButton") },
            { "##nogroup", "Out of the groups", "Not in any group", m ~= nil and enabled("RAID_NoGroupButton"),
              memberButton("RAID_NoGroupButton") },
            { "##leader", "Make raid leader", "Hand the raid over", m ~= nil and enabled("RAID_MakeLeaderButton"), function()
              state.confirm = { "Make " .. who .. " the raid leader?", memberButton("RAID_MakeLeaderButton") }
            end },
            { "##removeleader", "Remove group leader", "Remove this member's group leadership", m ~= nil and enabled("RAID_RemoveLeaderButton"),
              memberButton("RAID_RemoveLeaderButton") },
            { "##addlooter", "Add looter", "May loot for the raid", m ~= nil and enabled("RAID_AddLooterButton"),
              memberButton("RAID_AddLooterButton") },
            { "##removelooter", "Remove looter", "", m ~= nil and enabled("RAID_RemoveLooterButton"),
              memberButton("RAID_RemoveLooterButton") },
          }
          for i, action in ipairs(direct) do table.insert(actions, i, action) end
        end
        local extensionUsed=E.Used(RW,"member_actions")
        if not extensionUsed then E.Reset() end -- an add-on gone: its review goes with it
        local extensionContext=extensionUsed and E.RaidContext() or {}
        local extensionRows=extensionUsed and E.Rows(RW,"member_actions",extensionContext) or {}
        if side.reviewActive and not E.HasReview() then
          side.want,side.reviewFocus=nil,nil
          listState.focusNext=1
        end
        side.reviewActive=E.HasReview()
        local firstExtension=#actions+1
        for _,row in ipairs(extensionRows)do
          actions[#actions+1]={row.id,row.label,"",row.enabled,function()
            local activated,phase=E.Activate(row,extensionContext)
            if activated then
              if phase=="review" then side.reviewFocus=true
              elseif row.kind~="action" then
                for index,action in ipairs(actions)do
                  if action.extension and action.extension.kind=="action" and action.extension.action.handle==row.action.handle then
                    side.want,side.at=index,ui.GetTime();break
                  end
                end
              end
            end
          end,extension=row}
        end
        if side.reviewFocus then
          for index,action in ipairs(actions)do
            if action.extension and action.extension.kind=="cancel" then
              side.want,side.at=index,ui.GetTime();side.reviewFocus=nil;break
            end
          end
        end
        for k, a in ipairs(actions) do
          if k==firstExtension then
            ui.SetCursorScreenPos(ax,ry)
            E.Before(RW,"member_actions",extensionContext);E.Message()
            ui.Spacing();ui.Separator();ui.Spacing()
            ui.TextDisabled("Addon actions");ui.Spacing()
            _,ry=ui.GetCursorScreenPos()
          end
          ui.SetCursorScreenPos(ax, ry)
          W.sideBefore(side, k)
          if T.button(a[1], a[2], actionW, abh, { sub = a[3] ~= "" and a[3] or nil, disabled = not a[4], align = 0 }, pad) then a[5]() end
          W.sideAfter(side, k, #actions, listState)
          ry = ry + abh + T.px(10)
        end
        if extensionUsed then
          ui.SetCursorScreenPos(ax,ry)
          if #extensionRows==0 then E.Before(RW,"member_actions",extensionContext);E.Message() end
          E.After(RW,"member_actions",extensionContext)
        end
        ui.EndChild()
      end
    end
  end
  local close = W.finish()
  if close and E.Back(RW,"member_actions",E.RaidContext()) then
    close=false;listState.focusNext=1
  end
  if close and picking then
    close, picking, pickFocused = false, nil, nil
    listState.focusNext = 1
  end -- B leaves the picker
  if W.back(close, state, kb, listState) then API.windows.Show(RW, false) end
end)
