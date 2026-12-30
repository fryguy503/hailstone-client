-- Group (gamepad pack), from the main menu: the stock group window's buttons as large tiles (Invite your target,
-- Follow / Decline an invitation, Disband, LFG) and the members to target. Each is a click on the stock
-- GroupWindow's child, so the game enables, hides and handles them as it does its own buttons. In a group the
-- player's own row comes first; Y on a row (or a right click) opens that member's group role menu, the one the
-- Group and Player windows open on a right-clicked name (app/lua_ui_hud.cpp), drawn by menus.lua with the pad.
local API = hs.UI
local clicks = dofile("lib/click_casting.lua")
local preview = {}
local T = dofile("lib/theme.lua")
local pad = dofile("lib/pad.lua")
local W = dofile("lib/window.lua")
local roles = dofile("lib/role_icons.lua")
local C = T.C
local ROLE_COLORS = { C.mana, C.accent, C.endurance }

local GW = "GroupWindow"
local PINS = {}
for i = 1, 5 do PINS[i] = "Hailstone_GroupPin" .. i end
local BUTTONS = {
  { "FollowButton", "Follow", "Join the group you were invited to" },
  { "DeclineButton", "Decline", "Turn the invitation down" },
  { "InviteButton", "Invite", "Invite your target" },
  { "DisbandButton", "Disband", "Leave the group" },
  { "LFGButton", "LFG", "Looking for group" },
}

-- An invitation: the client's own prompt (Follow / Decline, ui/group_windows.cpp) takes the pad when it appears, so
-- A follows without a trip through the menu (the group window's Follow below does the same).
local invited = false
local HINTS = { { "a", "Select" }, { "y", "Roles" }, { "b", "Close" } }

-- Attaches the display to the box that plays `name` when it can show it now (its "box_attachable" option).
local function attachTo(name)
  for i, n in ipairs(API.settings.OptionChoices("box_attachable") or {}) do
    if n:lower() == name:lower() then
      API.settings.SetOption("box_attachable", i - 1)
      return
    end
  end
end

-- A member's row: name, role icons and health; A (or a click) targets them, Y (or a right click) opens their role
-- menu, whose first row attaches to a member a box plays (as a double click does). `window` / `child` is the stock
-- child both clicks go to (the Player window's own for the player's row).
local function memberRow(id, cw, name, frac, mask, window, child, pinned)
  local clicked, focused, bx0, by0, bx1, by1 = T.button(id, "", cw, T.px(64), {}, pad)
  local hovered = ui.IsItemHovered()
  local member = name:gsub("\n.*", "")
  local used, info
  -- Navigation can highlight a row while the mouse is elsewhere.
  if hovered and ui.IsMouseHoveringRect(bx0, by0, bx1, by1) then
    used, info = API.spells.ClickCastMember(false, member, preview)
  end
  -- (the menu opens beside the row: hs.ClickChild notes this item's place for it)
  if focused and W.pressed("y") then API.windows.ClickChild(window, child, "right") end
  local nx, nr = bx0 + T.px(18), bx0 + cw * 0.45
  local iconSize, iconGap = T.px(20), T.px(4)
  if pinned then
    roles.Pin(nr - iconSize, (by0 + by1 - iconSize) / 2, iconSize, true, C.accent)
    nr = nr - iconSize - iconGap
  end
  local iconW = roles.Width(mask, iconSize, iconGap)
  local fittedName = T.fit(member, nr - nx - (iconW > 0 and iconW + T.px(6) or 0))
  local nameW, nameH = ui.CalcTextSize(fittedName)
  T.draw(nx, (by0 + by1 - nameH) / 2, fittedName)
  local roleHovered = roles.Draw(mask, nx + nameW + T.px(6), (by0 + by1 - iconSize) / 2,
    iconSize, iconGap, ROLE_COLORS)
  T.bar(bx0 + cw * 0.48, by0 + T.px(20), bx1 - T.px(18), by1 - T.px(24), frac, C.hp)
  if not used then
    if hovered and ui.IsMouseClicked(ui.Mouse.Right) then API.windows.ClickChild(window, child, "right") end
    if clicked then API.windows.ClickChild(window, child, "left") end -- targets the member, as F1..F6
    if hovered and ui.IsMouseDoubleClicked(ui.Mouse.Left) then attachTo(member) end
  end
  if info then
    clicks.Preview(info)
  elseif hovered and not roleHovered then
    ui.SetTooltip(name .. (pinned ~= nil and "\nRight-click for roles and offscreen arrow" or "\nRight-click for group roles"))
  end
end

ui.window("Group", function()
  if not API.session.InGame() then return end
  local inv = API.windows.ChildShown(GW, "FollowButton") == true
  if inv and not invited then pad.focus("Group invitation##hailstone_invite") end
  invited = inv
  if not GPSTATE.groupOpen then return end
  HINTS[2][2] = API.windows.ChildShown(GW, PINS[1]) and "Roles / arrow" or "Roles"
  if W.begin("Group", { w = 900, h = 720, title = "Group", hints = HINTS }) then
    local x0, _, x1, _, cw = W.area()
    local bw = (cw - T.px(20)) / 3
    local n = 0
    for _, b in ipairs(BUTTONS) do
      if API.windows.ChildShown(GW, b[1]) ~= false then
        if n % 3 ~= 0 then ui.SameLine(0, T.px(10)) end
        n = n + 1
        local enabled = API.windows.ChildState(GW, b[1])
        if T.button("##" .. b[1], b[2], bw, T.px(96), { sub = b[3], disabled = enabled == false, align = 0 }, pad) then
          API.windows.ClickChild(GW, b[1], "left")
        end
      end
    end
    ui.Dummy(cw, T.px(10))
    T.heading("Members", cw)
    local any = false
    for i = 1, 5 do
      local _, name, raw = API.character.Gauge(10 + i)
      if raw ~= -1 and name and name ~= "" then any = true break end
    end
    if any then
      -- the player (PlayerWindow's name and HP gauge): the leader may give themselves a role too
      local frac = API.character.Gauge(1)
      local name = (API.character.Label(1) or ""):gsub("\n.*", "")
      memberRow("##self", cw, name, frac, roles.Mask("PlayerWindow"), "PlayerWindow", "PlayerHP")
    end
    for i = 1, 5 do
      local frac, name, raw = API.character.Gauge(10 + i)
      if raw ~= -1 and name and name ~= "" then
        local _, pinned = API.windows.ChildState(GW, PINS[i])
        memberRow("##m" .. i, cw, name, frac, roles.Mask(GW, i), GW, "Gauge" .. i, pinned)
      end
    end
    if not any then T.draw(x0, select(2, ui.GetCursorScreenPos()), "You are not in a group.", C.dim) end
  end
  if W.finish() then GPSTATE.groupOpen = false end
end)
