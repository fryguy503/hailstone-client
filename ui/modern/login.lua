-- Login: the client's login screen in this UI's look (hs.LoginScreen, app/lua_ui_pregame.cpp; a Hailstone screen, not
-- the original's). Built so a player does one thing at a time:
--   the top bar     Hailstone, the server played on (a list of the saved ones, Add a server, Manage servers), then
--                   Box set, Add-ons (with what waits there), Settings, this build (the updater's word on it, What's
--                   new) and Quit
--   the cards       the sign-in card (Setup, Characters or Account) in the middle of the screen, or at the left with a
--                   character's scene behind it, and a panel (Servers,
--                   Settings, Box set or Add-ons) beside it when one is open; a screen too narrow for both shows the
--                   panel in the card's place:
--                     Setup         the first start (view.firstStart: no login has gone through yet): the game
--                                   files, the server (picked from Hailstone's list, or the one eqhost.txt named,
--                                   or typed) and the account, a step each
--                     Characters    the characters seen on the server's accounts, the one played last picked; Play
--                                   logs in, picks its world and enters it (a password typed under the list when its
--                                   account has none saved)
--                     Account       username and password, the saved accounts as buttons above them, Remember me
--                                   (then Save my password), Log in
--                     Servers       My servers: the saved servers, each one's name, address, interface and files;
--                                   Save, Delete. Find servers: Hailstone's list of servers (docs/server-index.md),
--                                   each with Add and the add-ons it needs
--                     Settings      the music, cursor, interface, renderer, game files, display mode and resolution,
--                                   texture and animation packs, character select's scene
--                     Box set       the accounts that log in together, each in a window of its own, and what each
--                                   plays
--                     Add-ons       the store and the add-ons installed (docs/addons.md)
--                     What's new    this release's notes (from this build's popup)
-- An error says what to do about it beside it: a server that does not answer offers its settings, a refused password
-- the field again (status.kind). Everything the client's own screen (ui/dev_screens.cpp login_screen) offers is here.
local API = hs.UI
local P = dofile("lib/pregame.lua")
local LS = dofile("lib/login_scene.lua")
local T = P.T
local C = T.color
local NAME_FONT = T.font[LS.values.nameFont] or T.font.large
local LINE_FONT = T.font[LS.values.lineFont] or T.font.normal
local addonCfg = dofile("lib/addon_cfg.lua") -- the question about an add-on's InGame.cfg lines (view.addons.cfgAsk)
local addons = dofile("lib/addons_screen.lua") -- the add-on manager's card (view.addons)

local ENTER = ui.InputTextFlags.EnterReturnsTrue

local st = {
  frame = -10,        -- the frame the screen was last drawn (a gap: it appears again)
  mode = nil,         -- the sign-in card: "characters" or "account" (nil: picked as the screen appears)
  panel = nil,        -- nil (the sign-in card), "servers", "settings" or "boxset"
  setup = nil,        -- the first start's steps: { step = 1..3 }, nil when not setting up
  focusPass = false,  -- the password field takes the keyboard next frame
  focusUser = false,  -- the username field does
  tested = nil,       -- test.login as last applied
  notesTested = false,-- test.whatsnew applied
  packAtStart = nil,  -- the texture pack as the screen first showed it (a change is read at the next start)
}
local port = { active = false, text = "" } -- the Port field's own text while it is typed in (it may be empty then)
local forgetName = nil  -- the account the Forget question is about
local serverTab = nil   -- the servers card's tab to select next frame ("mine" or "find"), nil: as it is
local findQuery = ""    -- Find servers' search text
local findOpen = {}     -- Find servers: the ids of the listings opened to their full card
local findCache = {}    -- the last search: { servers, query, list }
local findTested = nil  -- test.findsearch as it was last applied
local held = nil        -- the view drawn last frame: hs.LoginScreen gives true while it still holds (its revision)

-- (built once: tables and long texts made each frame are garbage the collector works through)
local CLOSE, DONE, FORGET = { "Close" }, { "Done" }, { "Forget" }
local NO_KEYRING_NOTE = "No system keyring was found (libsecret, the Credential Manager or the Keychain), so "
  .. "passwords are not saved."
local KEYRING_TIP = "Kept in your system's keyring once the server accepts it, never in Hailstone's folder. "
  .. "The box set needs it."
local UI_TIP = "The look and layout of the game's windows on this server, kept with it. The screen changes to it now."
local DELETE_NOTE = "Its folder (the server's files, maps and the characters' files) moves to servers/.deleted/, from "
  .. "where it can be brought back by hand."
local ADDRESS_HINT = "login.example.com:5999"
local INDEX_ADDON_TIP = "Opens its install card: what it is and what it asks to do. Nothing is installed until you "
  .. "say yes there."
local INDEX_ALL_TIP = "Offers each add-on it names that you do not have, required ones first, each on its own "
  .. "install card."
local INDEX_ADD_TIP = "Saves it in your servers. Its required add-ons are offered next, each on its own install card."
local INDEX_FOOTER = "Listed alphabetically. Server owners can ask to be listed at "
  .. "github.com/projecthailstone/hailstone-server-index."

local function packName(view, id)
  for _, p in ipairs(view.uiPacks) do
    if p.id == id then return p.name end
  end
  return id
end

local function serverName(view)
  if view.transient then return "Test login" end
  local sv = view.servers[view.selected]
  return sv and sv.name or "New server"
end

-- servers/<id>/assets of the server's files folder (the whole path is the tooltip).
local function shortPath(path)
  return path:match("([^/\\]+[/\\][^/\\]+[/\\][^/\\]+)[/\\]?$") or path
end

local function wrapped(text, col)
  ui.PushTextWrapPos(0)
  if col then ui.TextColored(col[1], col[2], col[3], 1, text) else ui.TextWrapped(text) end
  ui.PopTextWrapPos()
end

-- A text field showing the view's `key`; an edit goes to the client at once. Returns whether Enter was pressed.
local function field(view, id, key, hint, flags)
  local text, enter = ui.InputTextWithHint(id, hint, view[key], 256, (flags or 0) | ENTER)
  if text ~= view[key] then
    API.pregame.LoginSet(key, text)
    view[key] = text
    held = nil -- (written here: the next frame reads the client's view whole again)
  end
  return enter
end

-- The Port field: its own text while typed in, so it can be cleared to type another number.
local function portField(view)
  local shown = port.active and port.text or tostring(view.port)
  local text, enter = ui.InputTextWithHint("##port", "Port", shown, 5, ui.InputTextFlags.CharsDecimal | ENTER)
  port.active, port.text = ui.IsItemActive(), text
  local n = tonumber(text)
  if n and n ~= view.port then API.pregame.LoginSet("port", math.floor(n)) end
  return enter
end

-- The address and the port on one line ("host:port" typed in the address fills both: hs.LoginSet "host"). A name
-- that is only the address follows it (emptied: the address shows and is saved in its place).
local function addressFields(view, s)
  local follow, before = view.name ~= "" and view.name == view.host, view.host
  ui.SetNextItemWidth(ui.GetContentRegionAvail() - 78 * s)
  local enter = field(view, "##host", "host", ADDRESS_HINT)
  if follow and view.host ~= before then
    API.pregame.LoginSet("name", "")
    view.name = ""
  end
  P.Tip("The login server's address, as the server's website gives it. A port after a colon goes in Port.")
  ui.SameLine()
  ui.SetNextItemWidth(70 * s)
  return portField(view) or enter
end

-- A muted label level with the text of the field beside it (ImGui's AlignTextToFramePadding is not bound: the
-- card's frame padding is 5 * s).
local function label(text, s)
  local x, y = ui.GetCursorPos()
  ui.SetCursorPos(x, y + 5 * s)
  P.Muted(text)
end

-- A two-column row: a muted label, then the control (the rest of the width).
local function detail(text, s, draw)
  ui.TableNextRow()
  ui.TableNextColumn()
  label(text, s)
  ui.TableNextColumn()
  ui.SetNextItemWidth(-1)
  return draw()
end

local function beginDetails(id, s, labelW)
  if not ui.BeginTable(id, 2, ui.TableFlags.SizingFixedFit) then return false end
  ui.TableSetupColumn("label", ui.TableColumnFlags.WidthFixed, (labelW or 84) * s)
  ui.TableSetupColumn("value", ui.TableColumnFlags.WidthStretch, 0)
  return true
end

-- Whether the box set can show: a saved server (its accounts can be added or imported there).
local function canBox(view)
  return not view.transient and view.selected > 0
end

local function openServers()
  st.panel = "servers"
  API.pregame.LoginSet("addonsOpen", false)
end

-- ---------------------------------------------------------------- the status line
-- The status, and the fix for an error beside it (status.kind): the server's settings when no server answered, the
-- password field again when the server refused it.
local function statusLine(view, s)
  P.Status(view.status, view.busy, s)
  local status = view.status
  if not status.error or view.busy then return end
  if status.kind == "connect" and not view.transient then
    if ui.Button(st.setup and "Check the address" or "Check the server's address") then
      if st.setup then st.setup.step = 2 else openServers() end
    end
    P.Tip("No login server answered at " .. view.host .. ":" .. view.port)
  elseif status.kind == "account" then
    if ui.Button("Type the password again") then
      if not st.setup then st.mode = "account" end
      API.pregame.LoginSet("password", "")
      st.focusPass = true
    end
  end
end

local function sessionButton(view, bh)
  if view.sessionTicketAvailable and not view.busy then
    if ui.Button("Sign in with session", -1, bh) then API.pregame.LoginDo("resume_token") end
    P.Tip("Use the session your launcher started, without a password")
  end
end

-- ---------------------------------------------------------------- the account form
-- The saved accounts as a row of buttons (the picked one in the accent colour); many of them: a list.
local function savedAccounts(view, s)
  if view.transient or #view.accounts == 0 then return end
  P.Muted("Saved accounts")
  if #view.accounts > 6 then
    ui.SetNextItemWidth(-1)
    if ui.BeginCombo("##accounts", view.username ~= "" and view.username or "Pick an account") then
      for _, a in ipairs(view.accounts) do
        ui.PushID(a.username)
        if ui.Selectable(a.username, a.username == view.username) then API.pregame.LoginDo("account", a.username) end
        P.Tip(a.passwordSaved and "Password saved" or "No password saved")
        ui.PopID()
      end
      ui.EndCombo()
    end
    return
  end
  local avail = ui.GetContentRegionAvail()
  local used = 0
  for i, a in ipairs(view.accounts) do
    local w = ui.CalcTextSize(a.username) + 16 * s
    if i > 1 and used + 8 * s + w <= avail then
      ui.SameLine(0, 8 * s)
      used = used + 8 * s + w
    else
      used = w
    end
    ui.PushID(a.username)
    local clicked
    if a.username == view.username then clicked = P.Primary(a.username, 0, 0, true)
    else clicked = ui.Button(a.username) end
    if clicked then
      API.pregame.LoginDo("account", a.username)
      st.focusPass = not a.passwordSaved
    end
    P.Tip(a.passwordSaved and "Password saved: one click and Log in" or "No password saved")
    ui.PopID()
  end
  ui.Dummy(0, 2 * s)
end

-- Remember me (the username in the server's accounts), then Save my password once it is ticked and there is a
-- keyring: ticking Remember me ticks both.
local function rememberRow(view, s)
  if view.transient then return end
  local v, changed = ui.Checkbox("Remember me", view.remember)
  if changed then
    if v then
      API.pregame.LoginSet("remember", true)
      if view.canSavePasswords then API.pregame.LoginSet("savePassword", true) end
    else
      API.pregame.LoginSet("savePassword", false)
      API.pregame.LoginSet("remember", false)
    end
  end
  P.Tip("Keep this account in the server's list, one click away next time.")
  if not view.canSavePasswords then
    wrapped(NO_KEYRING_NOTE, C.faint)
  elseif view.remember then
    ui.SameLine(0, 16 * s)
    local sv, ch = ui.Checkbox("Save my password", view.savePassword)
    if ch then API.pregame.LoginSet("savePassword", sv) end
    P.Tip(KEYRING_TIP)
  end
end

-- Username and password. Returns whether Enter was pressed in one of them.
local function credentials(view, appearing)
  local submit = false
  if (appearing and view.username == "") or st.focusUser then
    ui.SetKeyboardFocusHere()
    st.focusUser = false
  end
  ui.SetNextItemWidth(-1)
  submit = field(view, "##user", "username", "Username") or submit
  -- a saved account typed in full counts as picked (its saved password comes with it)
  if ui.IsItemDeactivatedAfterEdit() and view.password == "" and view.username ~= "" then
    API.pregame.LoginDo("account", view.username)
  end
  if (appearing and view.username ~= "" and view.password == "") or st.focusPass then
    ui.SetKeyboardFocusHere()
    st.focusPass = false
  end
  ui.SetNextItemWidth(-1)
  submit = field(view, "##pass", "password", "Password", ui.InputTextFlags.Password) or submit
  return submit
end

-- ---------------------------------------------------------------- the characters
-- "Level 50 CLR  ·  World"
local function characterLine(c)
  local who = c.level > 0 and string.format("Level %d %s", c.level, c.classes) or c.classes
  if c.world ~= "" then who = who .. "  \194\183  " .. c.world end
  return who
end

-- The launch's row that plays this character's account as a headless box (step 3d): its index and row, else nil. Such
-- a character is attached to, not played: a login here would take the account from its box.
local function boxRowFor(q)
  local launch = API.pregame.BoxLaunch()
  if not (launch and q) then return nil end
  for i, r in ipairs(launch.rows) do
    if r.headless and r.running and r.username:lower() == q.account:lower() then return i, r end
  end
  return nil
end

local cardWide = false    -- the sign-in card is drawn wide (LS.LOOK.cardWide, at the left) this frame: big letters, more rows
local signInShift = 0     -- how far below the cards' top the sign-in card stands at the left: the list's room stays the same
local listBelow = nil     -- height below the characters list on the wide card, measured last frame
local lastQuick           -- the picked row drawn last frame, to scroll to a pick made with the arrow keys
local arrowPick = false   -- the arrow keys picked a row: scroll it into view on the next frame
local lastServer          -- the selected server drawn last frame, to scroll a newly picked row into view after a switch

-- The character rows' metrics: row height, the height of a row with its spacing, and the fonts' line heights.
local function listMetrics(s, wide)
  local _, lh = ui.CalcTextSize("Ag")
  if not wide then
    local rowH = lh * 2 + 14 * s
    return { rowH = rowH, step = rowH + 4 * s, lh = lh }
  end
  local _, nameH = T.TextSize("Ag", NAME_FONT)
  local _, lineH = T.TextSize("Ag", LINE_FONT)
  local rowH = nameH + lineH + LS.values.rowSpace * s
  return { rowH = rowH, step = rowH + 4 * s, lh = lh, nameH = nameH, lineH = lineH }
end

local function characterList(view, s, wide, rows, m)
  local rowH = m.rowH
  -- The picked row is scrolled into view when the screen opens and when the arrow keys pick another one, never on a
  -- mouse click (which would move the list under the pointer); with Show character off nothing scrolls by itself.
  local scrollPick = view.showCharacter and (arrowPick or lastQuick == nil)
  ui.PushStyleVar(ui.StyleVar.ItemSpacing, 8 * s, 4 * s)
  ui.BeginChild("##quick", 0, rows * m.step, false)
  for i, c in ipairs(view.characters) do
    ui.PushID(i)
    local clicked, double, x0, y0, x1 = P.Row("##row", view.quick == i, rowH, s)
    if scrollPick and view.quick == i then ui.SetScrollHereY(0.5) end
    if clicked and view.quick ~= i then
      arrowPick = false
      API.pregame.LoginSet("quick", i)
      st.focusPass = not c.passwordSaved
    end
    local boxI = boxRowFor(c)
    if double and boxI then API.pregame.BoxLaunchDo("focus", boxI)
    elseif double and c.passwordSaved then API.pregame.LoginDo("play", i) end
    if ui.IsItemHovered() and boxI then
      ui.SetTooltip(string.format("%s on %s\nAccount %s\nPlayed by a box: double-click to attach", c.name, c.world,
        c.account))
    elseif ui.IsItemHovered() then
      ui.SetTooltip(string.format("%s on %s\nAccount %s%s", c.name, c.world, c.account,
        c.passwordSaved and "\nDouble-click to play" or "\nNo saved password: type it below, then Play."))
    end
    local tx = x0 + 14 * s
    local right = x1 - 10 * s
    local pill = boxI and "box" or not c.passwordSaved and "needs password" or c.last and "last played" or nil
    if wide then
      -- Wide card: one font step larger, the name clipped before the pill, the classes clipped before the account,
      -- and the account at most 40% of the row's width.
      local pillW, pillH = 0, 0
      if pill then
        ui.PushFont(T.font.tiny)
        local tw, th = ui.CalcTextSize(pill)
        ui.PopFont()
        pillW, pillH = tw + 12 * s, th + 4 * s
      end
      local nameY = y0 + 8 * s
      local nameW = math.max(1, right - (pill and pillW + 8 * s or 0) - tx)
      T.Text(tx, nameY, T.Fit(c.name, nameW, NAME_FONT), C.text, NAME_FONT)
      local lineY = nameY + m.nameH + 4 * s
      local acc = T.Fit(c.account, 0.40 * (x1 - x0), LINE_FONT)
      local accW = T.TextSize(acc, LINE_FONT)
      local clipRight = math.max(tx + 1, right - accW - 6 * s)
      ui.PushClipRect(tx, lineY, clipRight, lineY + m.lineH + 2, true)
      local x = tx
      if view.showCharacter then
        if c.level > 0 then x = x + T.Text(x, lineY, "Level " .. c.level .. " ", C.muted, LINE_FONT) end
        local parts = {}
        for part in (c.classes or ""):gmatch("[^/]+") do parts[#parts + 1] = part end
        local ids = c.classIds or {}
        if #parts > 0 and #ids == #parts then
          for j, part in ipairs(parts) do
            if j > 1 then x = x + T.Text(x, lineY, "/", C.muted, LINE_FONT) end
            x = x + T.Text(x, lineY, part, T.ClassColor(ids[j]) or C.muted, LINE_FONT)
          end
        else
          x = x + T.Text(x, lineY, c.classes or "", C.muted, LINE_FONT)
        end
        if c.world ~= "" then T.Text(x, lineY, "  \194\183  " .. c.world, C.muted, LINE_FONT) end
      else
        T.Text(tx, lineY, characterLine(c), C.muted, LINE_FONT)
      end
      ui.PopClipRect()
      if pill then
        P.Pill(right - pillW, nameY + math.max(0, (m.nameH - pillH) / 2), pill,
          c.passwordSaved and C.accent or C.gold, s)
      end
      T.Text(right, lineY, acc, C.faint, LINE_FONT, "right")
    else
      T.Text(tx, y0 + 6 * s, c.name, C.text)
      local lineY = y0 + 7 * s + m.lh
      if view.showCharacter then
        -- Like charselect.lua's details: the level muted, each class in its class colour, then the world; long lines
        -- are clipped before the account (which stays at the right as before).
        local accW = T.TextSize(c.account, T.font.small)
        local _, th = T.TextSize("Ag", T.font.small)
        local clipRight = math.max(tx + 1, right - accW - 6 * s)
        ui.PushClipRect(tx, lineY, clipRight, lineY + th + 2, true)
        local x = tx
        if c.level > 0 then x = x + T.Text(x, lineY, "Level " .. c.level .. " ", C.muted, T.font.small) end
        local parts = {}
        for part in (c.classes or ""):gmatch("[^/]+") do parts[#parts + 1] = part end
        local ids = c.classIds or {}
        if #parts > 0 and #ids == #parts then
          for j, part in ipairs(parts) do
            if j > 1 then x = x + T.Text(x, lineY, "/", C.muted, T.font.small) end
            x = x + T.Text(x, lineY, part, T.ClassColor(ids[j]) or C.muted, T.font.small)
          end
        else
          x = x + T.Text(x, lineY, c.classes or "", C.muted, T.font.small)
        end
        if c.world ~= "" then T.Text(x, lineY, "  \194\183  " .. c.world, C.muted, T.font.small) end
        ui.PopClipRect()
      else
        T.Text(tx, lineY, characterLine(c), C.muted, T.font.small)
      end
      if pill then
        ui.PushFont(T.font.tiny)
        local pw = ui.CalcTextSize(pill) + 12 * s
        ui.PopFont()
        P.Pill(right - pw, y0 + 7 * s, pill, c.passwordSaved and C.accent or C.gold, s)
      end
      T.Text(right, y0 + 7 * s + m.lh, c.account, C.faint, T.font.small, "right")
    end
    ui.PopID()
  end
  ui.EndChild()
  ui.PopStyleVar()
  lastQuick = view.quick
  arrowPick = false
end

local function charactersCard(view, s, bh)
  local wide = cardWide
  P.Title("Welcome back", serverName(view), s)
  ui.BeginDisabled(view.busy)
  local m = listMetrics(s, wide)
  local _, listTop = ui.GetCursorScreenPos()
  local rows
  if wide then
    local io = ui.GetIO()
    local contentBottom = io.height - 16 * s - 16 * s + signInShift
    local below = listBelow
    if not below then
      -- First wide frame: an estimate from the password label and field, the button, the status and the link.
      local fieldH = m.lh + 10 * s
      below = 2 * s + m.lh + fieldH + 4 * s + bh * 1.2 + m.lh + bh + 2 * s + m.lh + 42 * s
    end
    rows = LS.ListRows(#view.characters, math.max(0, contentBottom - listTop - below), m.step)
  else
    rows = math.min(#view.characters, 6)
  end
  characterList(view, s, wide, rows, m)
  local listEnd = listTop + rows * m.step
  local q = view.characters[view.quick]
  local submit = false
  -- A character its box plays is attached to (the launch's Attach), never logged in here: no password, and the button
  -- (and Enter) attaches, while the box is in the world.
  local boxI, boxR = boxRowFor(q)
  if not boxI and q and not q.passwordSaved then
    ui.Dummy(0, 2 * s)
    P.Muted("Password for " .. q.account)
    if st.focusPass then
      ui.SetKeyboardFocusHere()
      st.focusPass = false
    end
    ui.SetNextItemWidth(-1)
    submit = field(view, "##pass", "password", "Password", ui.InputTextFlags.Password)
  elseif wide then
    -- Reserve the password field's lines even when it is not shown, so picking another row does not change the
    -- list's room and height.
    ui.Dummy(0, 2 * s)
    ui.Dummy(0, m.lh)
    ui.Dummy(0, m.lh + 10 * s)
  end
  ui.Dummy(0, 4 * s)
  local canPlay, label
  local attachable = true
  if boxI then
    attachable = API.pregame.BoxLaunch().canAttach
    canPlay = not view.busy and attachable and (boxR.state == "inWorld" or boxR.state == "camping")
    label = "Attach to " .. (boxR.character ~= "" and boxR.character or q.name)
  else
    canPlay = q ~= nil and not view.busy and (q.passwordSaved or view.password ~= "")
    label = q and ("Play " .. q.name) or "Pick a character"
  end
  if P.Primary(label .. "###play", -1, bh * 1.2, canPlay) then submit = true end
  if boxI and not attachable then P.Tip("Needs a display login: this window plays a character of its own")
  elseif boxI and not canPlay then P.Tip("Its box is not in the world: Enter world from the Box sets panel first") end
  -- Enter plays the picked character (the arrows pick another) while nothing is typed in
  local io = ui.GetIO()
  if not io.typing and ui.IsWindowFocused() then
    if ui.IsKeyPressed(ui.Key.Enter) then submit = true end
    local n = #view.characters
    if n > 0 and ui.IsKeyPressed(ui.Key.DownArrow) then
      arrowPick = true
      API.pregame.LoginSet("quick", view.quick % n + 1)
    end
    if n > 0 and ui.IsKeyPressed(ui.Key.UpArrow) then
      arrowPick = true
      API.pregame.LoginSet("quick", (view.quick - 2) % n + 1)
    end
  end
  if submit and canPlay then
    if boxI then API.pregame.BoxLaunchDo("focus", boxI) else API.pregame.LoginDo("play") end
  end
  ui.EndDisabled()
  statusLine(view, s)
  sessionButton(view, bh)
  ui.Dummy(0, 2 * s)
  ui.BeginDisabled(view.busy)
  if P.Link("Log in with another account") then
    st.mode = "account"
    st.focusUser = true
  end
  P.Tip("Type a username and password, then pick the world and the character")
  ui.EndDisabled()
  if wide then
    local _, _, _, endY = ui.GetItemRect()
    listBelow = math.max(0, endY - listEnd)
  end
end

local function accountCard(view, s, bh, appearing)
  P.Title("Log in", serverName(view), s)
  local submit = false
  ui.BeginDisabled(view.busy)
  if view.transient then
    P.Muted("Server")
    submit = addressFields(view, s) or submit
    ui.Dummy(0, 2 * s)
  end
  savedAccounts(view, s)
  submit = credentials(view, appearing) or submit
  rememberRow(view, s)
  ui.Dummy(0, 4 * s)
  if P.Primary("Log in", -1, bh * 1.2, view.ready) then submit = true end
  if submit and view.ready then API.pregame.LoginDo("login") end
  ui.EndDisabled()
  statusLine(view, s)
  sessionButton(view, bh)
  if #view.characters > 0 then
    ui.Dummy(0, 2 * s)
    ui.BeginDisabled(view.busy)
    if P.Link("Back to your characters") then st.mode = "characters" end
    ui.EndDisabled()
  end
end

-- ---------------------------------------------------------------- the first start
local STEPS = { "Game files", "Server", "Account" }

-- "1 Game files   2 Server   3 Account": the steps done in green, this one in the accent colour.
local function stepper(step, s)
  for i, name in ipairs(STEPS) do
    if i > 1 then ui.SameLine(0, 18 * s) end
    local col = i < step and C.good or i == step and C.accent or C.faint
    ui.TextColored(col[1], col[2], col[3], 1, string.format("%d  %s", i, name))
  end
  ui.Dummy(0, 4 * s)
end

local function gameFolderPicker(view)
  local current = view.gameFolders[1]
  if not current then
    wrapped("No game files are picked yet.", C.danger)
  else
    ui.TextColored(C.text[1], C.text[2], C.text[3], 1, current.label)
    ui.PushTextWrapPos(0)
    P.Faint(current.path)
    ui.PopTextWrapPos()
  end
  if view.gameFolderFixed then
    P.Faint("Set by --game-dir or EQ_GAME_DIR.")
    return
  end
  if #view.gameFolders > 1 then
    ui.SetNextItemWidth(-1)
    if ui.BeginCombo("##recentgame", "Use one used before") then
      for i, f in ipairs(view.gameFolders) do
        if i > 1 then
          ui.PushID(i)
          ui.BeginDisabled(not f.usable)
          if ui.Selectable(f.label .. "  \194\183  " .. f.path, false) then API.pregame.LoginDo("gameFolder", i) end
          ui.EndDisabled()
          if not f.usable then P.Tip("Not usable now: it is gone or changed since") end
          ui.PopID()
        end
      end
      ui.EndCombo()
    end
  end
  if ui.Button("Use another folder...") then API.pregame.LoginDo("browse") end
end

local function setupCard(view, s, bh, appearing)
  local step = st.setup.step
  P.Title("Welcome to Hailstone", "Three steps and you are in", s)
  stepper(step, s)
  ui.BeginDisabled(view.busy)
  if step == 1 then
    P.Heading("Your game files")
    wrapped("Hailstone reads your game files in place.")
    ui.Dummy(0, 2 * s)
    gameFolderPicker(view)
    ui.Dummy(0, 6 * s)
    if P.Primary("Next", -1, bh, view.gameFolders[1] ~= nil) then st.setup.step = 2 end
  elseif step == 2 then
    P.Heading("Your server")
    local si = view.serverIndex
    if si.available and #si.servers > 0 then
      wrapped("Pick it from Hailstone's list of servers, or type its address below.")
      ui.Dummy(0, 2 * s)
      local _, lh = ui.CalcTextSize("Ag")
      local rowH = lh * 2 + 14 * s
      ui.PushStyleVar(ui.StyleVar.ItemSpacing, 8 * s, 4 * s)
      ui.BeginChild("##setupindex", 0, math.min(#si.servers, 4) * (rowH + 4 * s), false)
      for _, sv in ipairs(si.servers) do
        ui.PushID(sv.id)
        local picked = view.host == sv.host and view.port == sv.port
        local clicked, _, x0, y0, x1 = P.Row("##pick", picked, rowH, s)
        if clicked and API.pregame.LoginDo("serverIndexAdd", sv.id) then
          st.setup.step = 3
          st.focusUser = true
        end
        if ui.IsItemHovered() then ui.SetTooltip(sv.host .. ":" .. sv.port .. "\n" .. sv.description) end
        local tx = x0 + 14 * s
        T.Text(tx, y0 + 6 * s, sv.name, C.text)
        ui.PushClipRect(tx, y0, x1 - 10 * s, y0 + rowH, true)
        T.Text(tx, y0 + 7 * s + lh, sv.description, C.muted, T.font.small)
        ui.PopClipRect()
        if sv.missingRequired > 0 then
          ui.PushFont(T.font.tiny)
          local pw = ui.CalcTextSize("needs an add-on") + 12 * s
          ui.PopFont()
          P.Pill(x1 - 10 * s - pw, y0 + 7 * s, "needs an add-on", C.gold, s)
        end
        ui.PopID()
      end
      ui.EndChild()
      ui.PopStyleVar()
      ui.Dummy(0, 4 * s)
    end
    wrapped(view.host ~= "" and ("This server is filled in already. Keep it, or type the login address your server "
      .. "gives on its website, such as " .. ADDRESS_HINT .. ".")
      or ("Type the login address your server gives on its website, such as " .. ADDRESS_HINT .. "."))
    ui.Dummy(0, 2 * s)
    local next = false
    if beginDetails("##setupserver", s, 70) then
      detail("Address", s, function() next = addressFields(view, s) or next end)
      detail("Name", s, function()
        field(view, "##name", "name", view.host ~= "" and view.host or "Optional: how the list shows it")
      end)
      ui.EndTable()
    end
    ui.Dummy(0, 6 * s)
    if ui.Button("Back", 90 * s, bh) then st.setup.step = 1 end
    ui.SameLine()
    if P.Primary("Next", -1, bh, view.host ~= "") then next = true end
    if next and view.host ~= "" then
      API.pregame.LoginDo("save") -- (a folder for its own files is made with it)
      st.setup.step = 3
      st.focusUser = true
    end
  else
    P.Heading("Your account")
    wrapped("The username and password you made for " .. serverName(view) .. ".")
    ui.Dummy(0, 2 * s)
    local submit = credentials(view, appearing)
    rememberRow(view, s)
    ui.Dummy(0, 6 * s)
    if ui.Button("Back", 90 * s, bh * 1.2) then st.setup.step = 2 end
    ui.SameLine()
    if P.Primary("Log in", -1, bh * 1.2, view.ready) then submit = true end
    if submit and view.ready then API.pregame.LoginDo("login") end
  end
  ui.EndDisabled()
  statusLine(view, s)
  ui.Dummy(0, 2 * s)
  ui.BeginDisabled(view.busy)
  if P.Link("Skip setup") then
    st.setup = nil
    st.mode = "account"
  end
  P.Tip("Go to the usual login screen; Settings and the server list have everything set up here")
  ui.EndDisabled()
end

-- ---------------------------------------------------------------- servers
-- The UI pack the server is played with (hs.LoginSet "ui"): the screen changes to it at once, and a saved server
-- keeps it at once.
local function interfaceCombo(view)
  if ui.BeginCombo("##ui", packName(view, view.ui)) then
    for _, p in ipairs(view.uiPacks) do
      ui.PushID(p.id)
      local available = p.available ~= false
      ui.BeginDisabled(not available)
      if ui.Selectable(p.name, p.id == view.ui) and available and p.id ~= view.ui then API.pregame.LoginSet("ui", p.id) end
      ui.EndDisabled()
      P.Tip((p.description or "") .. "\nMade for: " .. p.input
        .. (available and "" or "\nUnavailable: " .. (p.reason or "")))
      ui.PopID()
    end
    ui.EndCombo()
  end
  P.Tip(UI_TIP)
end

local function serverDetails(view, s)
  local picked = view.selected > 0
  local sv = view.servers[view.selected]
  local changed = not picked or sv.name ~= view.name or sv.host ~= view.host or sv.port ~= view.port
    or sv.addonUcsPerMinute ~= view.addonUcsPerMinute or sv.addonUcsDefault ~= view.addonUcsDefault
    or sv.addonUcsLocked ~= view.addonUcsLocked
  P.Heading(picked and view.name ~= "" and view.name or picked and view.host or "New server")
  if beginDetails("##server", s, 92) then
    detail("Name", s, function() field(view, "##name", "name", view.host ~= "" and view.host or "Server name") end)
    detail("Address", s, function() addressFields(view, s) end)
    detail("Interface", s, function() interfaceCombo(view) end)
    detail("Add-on UCS", s, function()
      local rate, auto = view.addonUcsPerMinute, view.addonUcsDefault
      ui.SetNextItemWidth(-ui.CalcTextSize("Use default") - 46 * s)
      local n, edited = ui.SliderInt("##addonUcsPerMinute", rate, 0, 1000,
        auto and "Auto" or rate == 0 and "Off" or rate .. " / min")
      if edited then API.pregame.LoginSet("addonUcsPerMinute", n) end
      P.Tip("Ctrl-click to type a fixed limit. Use 0 for Off.\nAll add-ons share up to 1000 sends/min.\nThis limit counts your channel messages without blocking them.")
      ui.SameLine()
      local useDefault, toggled = ui.Checkbox("Use default", auto)
      if toggled then API.pregame.LoginSet("addonUcsDefault", useDefault) end
      local locked, changedLock = ui.Checkbox("Do not allow add-ons to override", view.addonUcsLocked)
      if changedLock then API.pregame.LoginSet("addonUcsLocked", locked) end
      if auto then
        wrapped(view.addonUcsLocked and "The default stays at 3/min."
          or "The default is 3/min. A server add-on can request up to 1000/min.", C.muted)
      elseif rate == 0 then
        wrapped("Add-on messages and automatic channel joins are off.", C.muted)
      elseif rate > 3 then
        wrapped("Your limit is fixed. Exceeding the server limit can disconnect you.", C.gold)
      else
        wrapped("Your limit is fixed. Set 0 to turn off add-on messages.", C.muted)
      end
    end)
    detail("Files", s, function()
      local x, y = ui.GetCursorPos()
      ui.SetCursorPos(x, y + 5 * s) -- (level with the label)
      if picked then
        ui.PushTextWrapPos(0)
        P.Faint(shortPath(view.assetsDir))
        ui.PopTextWrapPos()
        P.Tip(view.assetsDir .. "\nThe server's own client files, found before the game files.")
        if ui.SmallButton("Open folder") then API.pregame.LoginDo("openAssets") end
      else
        wrapped("A folder for the server's own files is made when it is saved.", C.faint)
      end
    end)
    ui.EndTable()
  end
  ui.Dummy(0, 2 * s)
  local label = picked and "Save changes" or "Save server"
  if P.Primary(label, 0, 0, view.host ~= "" and changed) then API.pregame.LoginDo("save") end
  if picked then
    ui.SameLine()
    if P.Danger("Delete server", 0, 0, true) then ui.OpenPopup("##deleteserver") end
    if changed then
      ui.SameLine()
      local x, y = ui.GetCursorPos()
      ui.SetCursorPos(x, y + 5 * s)
      P.Faint("Not saved yet")
    end
  end
  if P.Confirm("##deleteserver", string.format("Delete \"%s\"?", serverName(view)), DELETE_NOTE, "Delete", s) then
    API.pregame.LoginDo("delete")
  end
end

local offerCard -- (an add-on's install card: with the add-ons card below; Find servers shows it too)

-- Find servers (view.serverIndex, docs/server-index.md): a listing's add-ons, each with what the player has of it
-- and, on hover, what it is (from its manifest, once the store's list is fetched).
local function indexAddons(sv, s)
  local missing = 0
  for _, a in ipairs(sv.addons) do
    local state = a.state == "installed" and "installed" or a.state == "missing" and "not installed"
      or "not in the add-on store"
    local col = a.state == "installed" and C.good or a.required and C.gold or C.muted
    ui.TextColored(col[1], col[2], col[3], 1,
      string.format("%s %s (%s)", a.required and "Requires" or "Recommends", a.name, state))
    if a.description ~= "" then P.Tip(a.description) end
    if a.state == "missing" then missing = missing + 1 end
    if a.state == "missing" then
      ui.SameLine()
      ui.PushID(a.name)
      if ui.SmallButton("Install") then API.pregame.LoginDo("serverIndexAddon", sv.id, a.name) end
      P.Tip(INDEX_ADDON_TIP)
      ui.PopID()
    end
  end
  if missing > 1 then
    if ui.Button("Install all") then API.pregame.LoginDo("serverIndexAddonAll", sv.id) end
    P.Tip(INDEX_ALL_TIP)
  end
end

-- The listings whose name, description or address hold every word of the search, in any case; the whole list for
-- an empty search. Kept while the list and the search are the same.
local function findFiltered(servers, query)
  if query == "" then return servers end
  local c = findCache
  if c.servers == servers and c.query == query then return c.list end
  local words = {}
  for w in query:lower():gmatch("%S+") do words[#words + 1] = w end
  local list = {}
  for _, sv in ipairs(servers) do
    local hay = (sv.name .. "\n" .. sv.description .. "\n" .. sv.host):lower()
    local all = true
    for _, w in ipairs(words) do
      if not hay:find(w, 1, true) then
        all = false
        break
      end
    end
    if all then list[#list + 1] = sv end
  end
  c.servers, c.query, c.list = servers, query, list
  return list
end

-- The rest of a listing's card, under its description once opened: the address, the add-ons and what to do.
local function indexDetails(view, sv, s)
  local x0, y0 = ui.GetCursorScreenPos()
  local w = ui.GetContentRegionAvail()
  ui.Indent(14 * s)
  ui.Dummy(0, 2 * s)
  ui.PushTextWrapPos(x0 + w - 10 * s - ui.GetWindowPos())
  P.Faint(sv.host .. ":" .. sv.port)
  indexAddons(sv, s)
  if sv.moved then
    ui.TextColored(C.gold[1], C.gold[2], C.gold[3], 1, string.format(
      "This server moved to %s:%d. Your saved server still uses its old address.", sv.host, sv.port))
  end
  ui.PopTextWrapPos()
  if not sv.added then
    local label = sv.missingRequired > 0 and "Add and install add-ons" or "Add"
    if P.Primary(label, 0, 0, not view.busy) and API.pregame.LoginDo("serverIndexAdd", sv.id)
      and sv.missingRequired == 0 then
      serverTab = "mine" -- (else its add-ons' cards come up here first)
    end
    P.Tip(INDEX_ADD_TIP)
  else
    ui.BeginDisabled(view.busy)
    if ui.Button("Pick") and API.pregame.LoginDo("serverIndexAdd", sv.id) then serverTab = "mine" end
    ui.EndDisabled()
  end
  if sv.moved then
    ui.SameLine()
    ui.BeginDisabled(view.busy)
    if ui.Button("Use the new address") then API.pregame.LoginDo("serverIndexMove", sv.id) end
    ui.EndDisabled()
  end
  for _, link in ipairs({ { "discord", sv.discord, "Discord" }, { "web", sv.website, "Website" } }) do
    if link[2] ~= "" then
      ui.SameLine(0, 12 * s)
      local x, y = ui.GetCursorPos()
      ui.SetCursorPos(x, y + 4 * s) -- (level with the buttons)
      if P.Link(link[3] .. "##" .. link[1]) then API.pregame.LoginDo("serverIndexOpen", sv.id, link[1]) end
      P.Tip(link[2])
    end
  end
  ui.Unindent(14 * s)
  ui.Dummy(0, 2 * s)
  local _, y1 = ui.GetCursorScreenPos()
  ui.DrawRect(x0, y0, x0 + w, y1 - 2 * s, C.frameBorder[1], C.frameBorder[2], C.frameBorder[3], 1, 6 * s, 1)
  ui.Dummy(0, 2 * s)
end

-- A listing as a compact card: a row with its name and what the player has of it, its description under it; a
-- click on the row opens the rest of the card (address, add-ons, buttons), and another closes it.
local function indexItem(view, sv, s, lh)
  ui.PushID("index:" .. sv.id)
  local open = findOpen[sv.id] == true
  local rowH = lh + 8 * s
  local clicked, _, x0, y0, x1 = P.Row("##indexrow", open, rowH, s)
  if clicked then findOpen[sv.id] = not open or nil end
  local tag, col
  if sv.moved then tag, col = "moved", C.gold
  elseif sv.added then tag, col = "in your servers", C.good
  elseif sv.missingRequired > 0 then tag, col = "needs an add-on", C.gold end
  if tag then
    ui.PushFont(T.font.tiny)
    local pw = ui.CalcTextSize(tag) + 12 * s
    ui.PopFont()
    P.Pill(x1 - 10 * s - pw, y0 + 5 * s, tag, col, s)
  end
  T.Text(x0 + 14 * s, y0 + 4 * s, (open and "- " or "+ ") .. sv.name, C.text)
  ui.Indent(14 * s)
  ui.PushTextWrapPos(x1 - 10 * s - ui.GetWindowPos())
  ui.PushFont(T.font.small)
  ui.PushStyleColor(ui.Col.Text, C.muted[1], C.muted[2], C.muted[3], 1)
  ui.TextWrapped(sv.description)
  ui.PopStyleColor()
  ui.PopFont()
  ui.PopTextWrapPos()
  ui.Unindent(14 * s)
  if open then indexDetails(view, sv, s) end
  ui.Dummy(0, 2 * s)
  ui.PopID()
end

local function findServersTab(view, s, bh)
  local si = view.serverIndex
  local a = view.addons
  local _, lh = ui.CalcTextSize("Ag")
  -- (the store's list: each add-on's manifest, which says what it is)
  if a.available and not a.browsed and not a.browsing then API.pregame.LoginDo("addonBrowse") end
  if a.offer or a.inspecting then
    -- A listing's add-on's install card (Install, Install all, Add), here in the list's place: the list is back once
    -- it is answered, or the next one comes up.
    ui.BeginChild("##serverindex", 0, 17 * lh, false)
    P.Status(a.status, a.inspecting or a.moving, s)
    if a.offer then offerCard(a.offer, s, bh) end
    ui.EndChild()
    return
  end
  if a.moving or (a.status.text ~= "" and a.status.error) then P.Status(a.status, a.moving, s) end
  -- testing: test.findsearch (a search) and test.findopen (a listing's id: its card opened) in ui/settings/modern.txt,
  -- for screenshots and the tests
  local test = T.Setting("test.findsearch")
  if test and test ~= findTested then
    findTested, findQuery = test, test
  end
  test = T.Setting("test.findopen")
  if test and test ~= "" then findOpen[test] = true end
  if si.available and #si.servers > 0 then
    ui.SetNextItemWidth(-1)
    findQuery = ui.InputTextWithHint("##findsearch", "Search servers", findQuery, 65)
  end
  ui.BeginChild("##serverindex", 0, 17 * lh, false)
  if not si.available then
    ui.PushTextWrapPos(0)
    P.Faint(si.whyOff)
    ui.PopTextWrapPos()
  elseif #si.servers == 0 then
    if si.fetching then
      P.Spinner(lh / 2, s)
      ui.SameLine()
      P.Muted("Fetching the list of servers...")
    else
      ui.PushTextWrapPos(0)
      P.Faint(si.error ~= "" and si.error or "No servers are listed yet.")
      ui.PopTextWrapPos()
    end
  else
    if si.error ~= "" then
      ui.PushTextWrapPos(0)
      P.Faint(si.error)
      ui.PopTextWrapPos()
    end
    local list = findFiltered(si.servers, findQuery)
    if #list == 0 then P.Faint("No server matches the search.") end
    ui.PushStyleVar(ui.StyleVar.ItemSpacing, 8 * s, 3 * s)
    for _, sv in ipairs(list) do indexItem(view, sv, s, lh) end
    ui.PopStyleVar()
  end
  ui.EndChild()
  ui.PushTextWrapPos(0)
  P.Faint(INDEX_FOOTER)
  ui.PopTextWrapPos()
  if si.available and not si.fetching and P.Link("Refresh the list") then API.pregame.LoginDo("serverIndexRefresh") end
end

local function myServersTab(view, s)
  ui.BeginDisabled(view.busy)
  if ui.BeginTable("##serverslayout", 2, ui.TableFlags.SizingFixedFit) then
    ui.TableSetupColumn("list", ui.TableColumnFlags.WidthFixed, 170 * s)
    ui.TableSetupColumn("details", ui.TableColumnFlags.WidthStretch, 0)
    ui.TableNextRow()
    ui.TableNextColumn()
    for i, sv in ipairs(view.servers) do
      ui.PushID(i)
      if ui.Selectable(sv.name, i == view.selected) and i ~= view.selected then API.pregame.LoginDo("select", i) end
      P.Tip(sv.host .. ":" .. sv.port)
      ui.PopID()
    end
    if #view.servers > 0 then ui.Separator() end
    if ui.Selectable("+ Add a server", view.selected <= 0) and view.selected > 0 then API.pregame.LoginDo("new") end
    ui.TableNextColumn()
    serverDetails(view, s)
    ui.EndTable()
  end
  ui.EndDisabled()
end

local function serversCard(view, s, bh)
  P.Title("Servers", "The servers you play on", s)
  local Sel = ui.TabItemFlags.SetSelected
  if ui.BeginTabBar("##servertabs") then
    if ui.BeginTabItem("My servers", serverTab == "mine" and Sel or 0) then
      myServersTab(view, s)
      ui.EndTabItem()
    end
    if ui.BeginTabItem("Find servers", serverTab == "find" and Sel or 0) then
      findServersTab(view, s, bh)
      ui.EndTabItem()
    end
    ui.EndTabBar()
  end
  serverTab = nil
  P.Status(view.status, view.busy, s)
  P.AlignRight(P.ButtonsWidth(DONE, s))
  if ui.Button("Done") then st.panel = nil end
end

-- ---------------------------------------------------------------- settings
-- The texture pack (hs.Option "texture_pack", display.texture_folder; the Options window's Textures row too): Off,
-- then each folder of Hailstone's textures/, such as a pack Hailstone Texture Studio built. Read at the next start:
-- textures already loaded stay as they are.
local function texturePack(s)
  local pack = API.settings.Option("texture_pack")
  if pack == nil then return end
  st.packAtStart = st.packAtStart or pack
  detail("Textures", s, function()
    local choices = API.settings.OptionChoices("texture_pack")
    if ui.BeginCombo("##texture_pack", choices[pack + 1] or "A folder of its own") then
      for i, name in ipairs(choices) do
        if ui.Selectable(name, i == pack + 1) and i ~= pack + 1 then API.settings.SetOption("texture_pack", i - 1) end
      end
      ui.EndCombo()
    end
    P.Tip("Replacement textures from a folder of Hailstone's textures folder, such as a pack Texture Studio built. "
      .. "Off: the game's own.")
    if pack ~= st.packAtStart then P.Faint("Used from the next start") end
  end)
end

-- The animation pack (hs.Option "animation_pack", display.animation_packs; the Options window's Animations row too):
-- Off, then each folder of Hailstone's animations/. Used as the characters load; several packs set in hailstone.ini
-- show as such and stay until another choice is made.
local function animationPack(s)
  local pack = API.settings.Option("animation_pack")
  if pack == nil then return end
  detail("Animations", s, function()
    local choices = API.settings.OptionChoices("animation_pack")
    if ui.BeginCombo("##animation_pack", choices[pack + 1] or "Set in hailstone.ini") then
      for i, name in ipairs(choices) do
        if ui.Selectable(name, i == pack + 1) and i ~= pack + 1 then API.settings.SetOption("animation_pack", i - 1) end
      end
      ui.EndCombo()
    end
    P.Tip("Replacement animations from a folder of Hailstone's animations folder. Off: the game's own.")
  end)
end

-- The scene behind character select, character creation and the login screen (hs.Option "select_scene",
-- display.select_scene; the Options window's row too): Hailstone's, the original game's, then each scene of
-- Hailstone's select-scenes/ (scene add-ons, the player's own).
local function selectScene(s)
  local scene = API.settings.Option("select_scene")
  if scene == nil then return end
  detail("Character scene", s, function()
    local choices = API.settings.OptionChoices("select_scene")
    if ui.BeginCombo("##select_scene", choices[scene + 1] or "Missing: Hailstone") then
      for i, name in ipairs(choices) do
        if ui.Selectable(name, i == scene + 1) and i ~= scene + 1 then API.settings.SetOption("select_scene", i - 1) end
      end
      ui.EndCombo()
    end
    P.Tip("The scene behind character select and creation, and your character on the login screen. Install more from Add-ons.")
  end)
end

-- The window's mode and size (hs.Option "window_mode" and "resolution", display.window_mode and display.resolution;
-- the Options window's Display rows too): applied at once.
local WINDOW_MODES = { "Windowed", "Borderless Fullscreen", "Fullscreen" }
local function windowRows(s)
  local mode = API.settings.Option("window_mode")
  if mode == nil then return end
  detail("Display mode", s, function()
    if ui.BeginCombo("##window_mode", WINDOW_MODES[mode + 1] or "") then
      for i, name in ipairs(WINDOW_MODES) do
        if ui.Selectable(name, i == mode + 1) and i ~= mode + 1 then API.settings.SetOption("window_mode", i - 1) end
      end
      ui.EndCombo()
    end
    P.Tip("Windowed: a normal window. Borderless: a window covering the whole screen at the desktop's resolution "
      .. "(quick to switch away from). Fullscreen: exclusive, at the resolution below.")
  end)
  local res = API.settings.Option("resolution")
  if res == nil then return end
  detail("Resolution", s, function()
    local choices = API.settings.OptionChoices("resolution")
    ui.BeginDisabled(mode == 1)
    if ui.BeginCombo("##resolution", mode == 1 and "The desktop's" or (choices[res + 1] or "Custom"),
        ui.ComboFlags.HeightLarge) then
      for i, c in ipairs(choices) do
        if ui.Selectable(c .. "##r" .. i, i - 1 == res) then API.settings.SetOption("resolution", i - 1) end
      end
      ui.EndCombo()
    end
    ui.EndDisabled()
    P.Tip(mode == 1 and "Borderless fullscreen always uses the desktop's resolution."
      or "The window's size (windowed) or the screen mode (fullscreen).")
  end)
end

local cursorHotkey = dofile("lib/cursor_hotkey.lua")

local function settingsCard(view, s, bh)
  P.Title("Settings", "This computer's, for every server", s)
  ui.BeginDisabled(view.busy)
  if beginDetails("##settings", s, 104) then
    detail("Music", s, function()
      local v, changed = ui.Checkbox("##music", view.music)
      if changed then API.pregame.LoginSet("music", v) end
      ui.SameLine()
      P.Faint("On the login, server and character screens")
    end)
    local cursor = API.settings.Option("find_cursor")
    if cursor ~= nil then
      detail("Cursor", s, function()
        local on, changed = ui.Checkbox("Find my cursor##find_cursor", cursor ~= 0)
        if changed then API.settings.SetOption("find_cursor", on and 1 or 0) end
        ui.PushTextWrapPos(0)
        P.Faint("Use the hotkey to pulse around the cursor.")
        ui.PopTextWrapPos()
      end)
      if cursor ~= 0 then
        detail("Cursor size", s, function()
          local size = API.settings.Option("cursor_size")
          local value, changed = ui.SliderInt("##cursor_size", size, 100, 300, size .. " %")
          if changed then API.settings.SetOption("cursor_size", value) end
          local outline = API.settings.Option("cursor_outline")
          local on, toggled = ui.Checkbox("High-contrast outline##cursor_outline", outline ~= 0)
          if toggled then API.settings.SetOption("cursor_outline", on and 1 or 0) end
        end)
        detail("Hotkey", s, cursorHotkey)
      end
    end
    local loginCharacter = API.settings.Option("login_character")
    if loginCharacter ~= nil then
      detail("Show character", s, function()
        local on, changed = ui.Checkbox("##login_character", loginCharacter ~= 0)
        if changed then API.settings.SetOption("login_character", on and 1 or 0) end
        ui.PushTextWrapPos(0)
        P.Faint("Shows your picked character here from the start. Takes extra work when Hailstone starts and more power")
        ui.PopTextWrapPos()
      end)
    end
    if not view.transient then
      detail("Interface", s, function()
        interfaceCombo(view)
        P.Faint("Kept with " .. serverName(view))
      end)
    end
    local renderer = API.settings.Option("renderer")
    if renderer ~= nil then
      detail("Renderer", s, function()
        local choices = API.settings.OptionChoices("renderer")
        ui.BeginDisabled(#choices == 0)
        if ui.BeginCombo("##renderer", choices[renderer + 1] or "Not listed") then
          for i, name in ipairs(choices) do
            if ui.Selectable(name, i == renderer + 1) and i ~= renderer + 1 then
              API.settings.SetOption("renderer", i - 1)
            end
          end
          ui.EndCombo()
        end
        ui.EndDisabled()
        P.Faint("Restart Hailstone to apply")
      end)
    end
    local stream = API.settings.Option("streamer_mode")
    if stream ~= nil then
      detail("Streamer mode", s, function()
        local on, changed = ui.Checkbox("Vulkan only##streamer_mode", stream ~= 0)
        if changed then API.settings.SetOption("streamer_mode", on and 1 or 0) end
        ui.PushTextWrapPos(0)
        P.Faint("Use OBS Window Capture for “Hailstone Stream Output” only. On Windows, select “Window title must match”. "
          .. "Turn off Frame Generation. The output stays black outside the world.")
        ui.PopTextWrapPos()
      end)
    end
    if view.gameFolders[1] then
      detail("Game files", s, function()
        local current = view.gameFolders[1]
        if view.gameFolderFixed then
          label(current.label, s)
          P.Tip(current.path .. "\nSet by --game-dir or EQ_GAME_DIR.")
          return
        end
        if ui.BeginCombo("##gamefiles", current.label) then
          for i, f in ipairs(view.gameFolders) do
            ui.PushID(i)
            ui.BeginDisabled(not f.usable)
            if ui.Selectable(f.label, i == 1) and i ~= 1 then API.pregame.LoginDo("gameFolder", i) end
            ui.EndDisabled()
            P.Tip(f.path .. (f.usable and "" or "\nNot usable now: see Browse."))
            ui.PopID()
          end
          ui.Separator()
          if ui.Selectable("Browse...") then API.pregame.LoginDo("browse") end
          ui.EndCombo()
        end
        P.Tip("Your game files are in " .. current.path .. "\nYour server can provide additional files.")
      end)
    end
    windowRows(s)
    texturePack(s)
    animationPack(s)
    selectScene(s)
    ui.EndTable()
  end
  ui.EndDisabled()
  P.Status(view.status, view.busy, s)
  P.AlignRight(P.ButtonsWidth(DONE, s))
  if ui.Button("Done") then st.panel = nil end
end

-- ---------------------------------------------------------------- the box set
-- The server's box sets (view.boxSets, core/box_sets.h): named lists of characters that log in together, each in a
-- Hailstone window of its own. Tabs: Characters (the set's entries: who plays what, tags, a selection to act on),
-- Options (how the windows start), Copy settings (one character's to many) and, while a set plays from here,
-- Launch (hs.BoxLaunch). Every edit is saved at once (hs.LoginDo "box...").
local BL = dofile("lib/boxlaunch.lua")

local function characterLabel(c)
  local who = c.level > 0 and string.format("  \194\183  %d %s", c.level, c.classes) or ""
  return c.name .. who .. "  \194\183  " .. c.world .. (c.checked == false and "  \194\183  not checked yet" or "")
end
local box = {
  tab = nil,        -- the tab to select next frame
  filter = "",      -- the Characters tab's search
  tag = "",         -- its tag filter ("" all)
  sel = {},         -- selected entries, by account (lower case)
  newTag = "",      -- the tag the selection gets
  rename = nil,     -- the set's name while it is renamed
  newName = "",     -- a new set's name
  copyFrom = nil,   -- the account whose character's settings are copied
  copyParts = 63,   -- core/character_copy.h CopyPart bits
  copyTo = "all",   -- "all", "tag" or "selected"
  copyTag = "",
  password = "",    -- the password saved for the accounts without one
  mqMaster = "",    -- the MacroQuest import's master password (not kept)
  mqPath = "",      -- and its file's path, typed when the picker cannot open
  launchSeen = nil, -- the launch the Launch tab last opened for
  -- New account's fields (the password not kept); copyFrom: the account whose character's settings the new one gets
  acct = { username = "", password = "", world = "", character = "", copyFrom = nil, copyParts = 64 },
  acctSent = false, -- New account was asked: its fields clear once the status says it was added
}
local COPY_PARTS = {
  { 1, "Window layout", "The windows' places and sizes, the chat windows, the UI's per-character settings" },
  { 2, "Hot buttons and socials", "The hot bars, socials, abilities, saved hotbar sets and blocked buffs" },
  { 4, "Chat", "Chat filters and colours" },
  { 8, "Game options", "The Options window's game settings" },
  { 16, "Client settings and keys", "Graphics, sound, mouse and key bindings kept for the character" },
  { 32, "Lua scripts' autorun", "Which Lua scripts start by themselves for the character (the Scripts window's Autorun); the scripts and their own settings are shared already" },
  { 64, "Window and frame rate", "Only the window's place, size, mode and resolution and the frame rates, from the client settings; the character's other settings and keys stay" },
}

-- The copy's parts as checkboxes, two to a row; returns the parts as ticked. Window and frame rate is part of Client
-- settings and keys, so it is shown ticked and greyed out while that is ticked.
local function copyPartChecks(parts, s)
  for k, p in ipairs(COPY_PARTS) do
    if k % 2 == 0 then ui.SameLine(280 * s) end
    local within = p[1] == 64 and (parts & 16) ~= 0
    ui.BeginDisabled(within)
    local v, changed = ui.Checkbox(p[2] .. "##copypart" .. p[1], within or (parts & p[1]) ~= 0)
    ui.EndDisabled()
    if changed then parts = v and (parts | p[1]) or (parts & ~p[1]) end
    P.Tip(within and "Included: Client settings and keys copies the whole file" or p[3])
  end
  return parts
end
local BG_FPS = { { 0, "Each window's own setting" }, { 30, "30 frames a second" }, { 10, "10 frames a second" },
  { 5, "5 frames a second" }, { -1, "Nothing (only the focused window draws)" } }

local function lower(s) return (s or ""):lower() end

local function accountOf(view, name)
  for _, a in ipairs(view.accounts) do if lower(a.username) == lower(name) then return a end end
end

local function entryLabel(e)
  if e.character ~= "" then return e.character end
  return e.world ~= "" and ("Character select on " .. e.world) or "Character select"
end

-- What an entry plays: its account's characters, or character select on a world.
local function playsPicker(view, i, e, width)
  local a = accountOf(view, e.username)
  ui.SetNextItemWidth(width)
  if ui.BeginCombo("##plays", entryLabel(e), ui.ComboFlags.HeightLarge) then
    for j, c in ipairs(a and a.characters or {}) do
      ui.PushID(j)
      if ui.Selectable(characterLabel(c), c.name == e.character and c.world == e.world) then
        API.pregame.LoginDo("boxEntrySet", i, "world", c.world)
        API.pregame.LoginDo("boxEntrySet", i, "character", c.name)
      end
      ui.PopID()
    end
    if a and #a.characters > 0 then ui.Separator() end
    ui.TextDisabled("Pick at character select:")
    if ui.Selectable("  on the world played last", e.character == "" and e.world == "") then
      API.pregame.LoginDo("boxEntrySet", i, "world", "")
    end
    for _, w in ipairs(view.worlds) do
      ui.PushID(w)
      if ui.Selectable("  on " .. w, e.character == "" and e.world == w) then
        API.pregame.LoginDo("boxEntrySet", i, "world", w)
      end
      ui.PopID()
    end
    ui.EndCombo()
  end
end

local function selectedList(set)
  local out = {}
  for i, e in ipairs(set.entries) do if box.sel[lower(e.username)] then out[#out + 1] = i end end
  return out
end

local function matches(e)
  if box.tag ~= "" and e.tag ~= box.tag then return false end
  if box.filter == "" then return true end
  local f = lower(box.filter)
  return lower(e.character):find(f, 1, true) or lower(e.username):find(f, 1, true) or lower(e.tag):find(f, 1, true)
end

local function tagsOf(set)
  local seen, out = {}, {}
  for _, e in ipairs(set.entries) do
    if e.tag ~= "" and not seen[e.tag] then
      seen[e.tag] = true
      out[#out + 1] = e.tag
    end
  end
  table.sort(out)
  return out
end

local MQ_TIP = "Make box sets from the profile groups of MacroQuest's AutoLogin: pick config/login.db in the "
  .. "MacroQuest folder. The file is only read."

-- The set picker and what is done to a set (new, rename, duplicate, export, import, delete).
local function boxSetHeader(view, set, s)
  ui.SetNextItemWidth(260 * s)
  if ui.BeginCombo("##boxsets", set and set.name or "No set yet", ui.ComboFlags.HeightLarge) then
    for i, bs in ipairs(view.boxSets) do
      ui.PushID(i)
      local on = 0
      for _, e in ipairs(bs.entries) do if e.on then on = on + 1 end end
      if ui.Selectable(string.format("%s  (%d)", bs.name, on), i == view.boxSet) then
        API.pregame.LoginDo("boxSetPick", i)
        box.sel = {}
      end
      ui.PopID()
    end
    ui.EndCombo()
  end
  P.Tip("The set to play and edit")
  ui.SameLine()
  if ui.Button("New") then
    box.newName = ""
    ui.OpenPopup("##boxnew")
  end
  P.Tip("A new, empty set")
  ui.SameLine()
  ui.BeginDisabled(not set)
  if ui.Button("More...") then ui.OpenPopup("##boxmore") end
  ui.EndDisabled()
  P.Tip("Rename, copy, export or delete this set; import a set, or MacroQuest's autologin")
  if not set then
    ui.SameLine()
    if ui.Button("Import") then
      local text = ui.GetClipboardText() or ""
      if not API.pregame.LoginDo("boxImport", text) then box.importFailed = true end
    end
    P.Tip("Add a set copied from another computer (its export, on the clipboard)")
    ui.SameLine()
    ui.BeginDisabled(view.boxLaunching)
    if ui.Button("Import from MQ autologin...") then API.pregame.LoginDo("boxMqOpen") end
    ui.EndDisabled()
    P.Tip(MQ_TIP)
  end

  if ui.BeginPopup("##boxnew") then
    P.Muted("The new set's name")
    ui.SetNextItemWidth(240 * s)
    if ui.IsWindowAppearing() then ui.SetKeyboardFocusHere() end
    local text, enter = ui.InputTextWithHint("##newname", "Raid, Group A ...", box.newName, 64, ENTER)
    box.newName = text
    if (ui.Button("Make it") or enter) then
      API.pregame.LoginDo("boxSetNew", box.newName ~= "" and box.newName or "New set")
      box.sel = {}
      box.tab = "characters"
      ui.CloseCurrentPopup()
    end
    ui.EndPopup()
  end
  local deleteAsk = false
  if ui.BeginPopup("##boxmore") then
    if box.rename == nil and ui.IsWindowAppearing() then box.rename = set and set.name or "" end
    P.Muted("Name")
    ui.SetNextItemWidth(220 * s)
    local text, enter = ui.InputText("##rename", box.rename or "", 64, ENTER)
    box.rename = text
    ui.SameLine()
    if (ui.Button("Rename") or enter) and box.rename ~= "" then
      if API.pregame.LoginDo("boxSetRename", box.rename) then ui.CloseCurrentPopup() end
    end
    ui.Separator()
    if ui.Selectable("Make a copy of this set") then API.pregame.LoginDo("boxSetDuplicate") end
    if ui.Selectable("Export (copy it to the clipboard)") then ui.SetClipboardText(view.boxExport) end
    P.Tip("Its characters and options as text, to paste on another computer (no passwords)")
    if ui.Selectable("Import a set from the clipboard") then
      if not API.pregame.LoginDo("boxImport", ui.GetClipboardText() or "") then box.importFailed = true end
    end
    ui.BeginDisabled(view.boxLaunching)
    if ui.Selectable("Import from MQ autologin...") then API.pregame.LoginDo("boxMqOpen") end
    ui.EndDisabled()
    P.Tip(MQ_TIP)
    ui.Separator()
    if ui.Selectable("Delete this set...") then deleteAsk = true end
    ui.EndPopup()
  else
    box.rename = nil
  end
  if deleteAsk then ui.OpenPopup("##boxdelete") end
  if P.Confirm("##boxdelete", string.format("Delete the set %s?", set and set.name or ""),
      "Only the set: the accounts, characters and their settings stay.", "Delete", s) then
    API.pregame.LoginDo("boxSetDelete")
    box.sel = {}
  end
  if box.importFailed then
    box.importFailed = nil
    box.importNote = "The clipboard holds no box set (copy one with Export first)."
  end
end

-- New account: an account and the character it plays, added to the set without logging in (hs.LoginDo
-- "boxAccountNew"). The character is assumed to exist; the account's first character select checks it.
local function boxNewAccount(view, set, s)
  local f = box.acct
  if box.acctSent and view.boxStatus.text ~= "" then
    if not view.boxStatus.error then f.username, f.world, f.character, f.copyFrom = "", "", "", nil end
    box.acctSent = false
  end
  if not ui.BeginPopup("##boxacct") then return end
  P.Muted("An account and the character it plays")
  local w = 240 * s
  ui.SetNextItemWidth(w)
  if ui.IsWindowAppearing() then ui.SetKeyboardFocusHere() end
  f.username = ui.InputTextWithHint("##acctuser", "Username", f.username, 64)
  local saved = accountOf(view, f.username)
  ui.SetNextItemWidth(w)
  f.password = ui.InputTextWithHint("##acctpass", saved and saved.passwordSaved and "Password (saved already)"
    or "Password", f.password, 128, ui.InputTextFlags.Password)
  P.Tip("Kept in your system's keyring, as Save my password does: the account's window logs in with it")
  ui.SetNextItemWidth(w)
  if #view.worlds > 0 then
    if ui.BeginCombo("##acctworld", f.world ~= "" and f.world or "World") then
      for _, wn in ipairs(view.worlds) do
        if ui.Selectable(wn, wn == f.world) then f.world = wn end
      end
      ui.EndCombo()
    end
  else
    f.world = ui.InputTextWithHint("##acctworld", "World, as the server lists it", f.world, 64)
  end
  ui.SetNextItemWidth(w)
  f.character = ui.InputTextWithHint("##acctchar", "Character (empty: character select)", f.character, 64)
  -- another character's settings for the new one, ready for its first login
  local fromIndex, from = nil, nil
  for i, e in ipairs(set.entries) do
    if e.character ~= "" and f.copyFrom and lower(e.username) == lower(f.copyFrom) then fromIndex, from = i, e end
  end
  ui.SetNextItemWidth(w)
  if ui.BeginCombo("##acctcopy", from and ("Settings of " .. from.character) or "No settings copied",
      ui.ComboFlags.HeightLarge) then
    if ui.Selectable("No settings copied", from == nil) then f.copyFrom = nil end
    for _, e in ipairs(set.entries) do
      if e.character ~= "" then
        ui.PushID(e.username)
        if ui.Selectable(e.character .. "  \194\183  " .. e.username, from == e) then f.copyFrom = e.username end
        ui.PopID()
      end
    end
    ui.EndCombo()
  end
  P.Tip("Copies that character's settings to the new one now, so its first login starts with them. Its files are "
    .. "backed up as Copy settings does: Undo puts them back.")
  if from then f.copyParts = copyPartChecks(f.copyParts, s) end
  local ready = f.username ~= "" and (f.password ~= "" or (saved and saved.passwordSaved))
    and (from == nil or (f.copyParts ~= 0 and f.character ~= ""))
  ui.BeginDisabled(not ready)
  if ui.Button("Add to the set") then
    API.pregame.LoginDo("boxAccountNew", f.username, f.password, f.world, f.character, fromIndex or 0,
      from and f.copyParts or 0)
    f.password = ""
    box.acctSent = true
    ui.CloseCurrentPopup()
  end
  ui.EndDisabled()
  ui.SameLine()
  if ui.Button("Cancel") then
    f.password = ""
    ui.CloseCurrentPopup()
  end
  P.Faint("Nothing is checked with the server now: the account's first login checks the character.")
  ui.EndPopup()
end

-- The Characters tab: the set's entries, a search, tags, a selection, adding accounts.
local function boxCharacters(view, set, s, bh)
  -- adding: the saved accounts not in the set yet
  local missing = {}
  for _, a in ipairs(view.accounts) do
    local inSet = false
    for _, e in ipairs(set.entries) do if lower(e.username) == lower(a.username) then inSet = true end end
    if not inSet then missing[#missing + 1] = a end
  end
  ui.SetNextItemWidth(170 * s)
  ui.BeginDisabled(#missing == 0)
  if ui.BeginCombo("##boxadd", #missing == 0 and "Every account is in" or "Add an account", ui.ComboFlags.HeightLarge) then
    if ui.Selectable(string.format("Add all %d", #missing)) then
      for _, a in ipairs(missing) do API.pregame.LoginDo("boxEntryAdd", a.username) end
    end
    ui.Separator()
    for _, a in ipairs(missing) do
      ui.PushID(a.username)
      if ui.Selectable(a.username .. (a.character ~= "" and ("  \194\183  " .. a.character) or "")) then
        API.pregame.LoginDo("boxEntryAdd", a.username)
      end
      ui.PopID()
    end
    ui.EndCombo()
  end
  ui.EndDisabled()
  P.Tip("One account plays one character at a time, so a set holds each account once. An account is saved here "
    .. "once you log in with it with Remember me ticked, or with New account.")
  ui.SameLine()
  ui.BeginDisabled(not view.canSavePasswords or view.boxLaunching)
  if ui.Button("New account...") then ui.OpenPopup("##boxacct") end
  ui.EndDisabled()
  P.Tip(view.canSavePasswords and "Add an account and the character it plays without logging in with it"
    or NO_KEYRING_NOTE)
  boxNewAccount(view, set, s)
  ui.SameLine()
  ui.SetNextItemWidth(170 * s)
  box.filter = ui.InputTextWithHint("##boxfilter", "Search", box.filter, 64)
  local tags = tagsOf(set)
  if #tags > 0 then
    ui.SameLine()
    ui.SetNextItemWidth(130 * s)
    if ui.BeginCombo("##boxtag", box.tag == "" and "All tags" or box.tag) then
      if ui.Selectable("All tags", box.tag == "") then box.tag = "" end
      for _, t in ipairs(tags) do if ui.Selectable(t, box.tag == t) then box.tag = t end end
      ui.EndCombo()
    end
  end

  -- every entry as a box (hailstone_box: no window) or as a window; each entry keeps its own (boxsets.ini's flag)
  if #set.entries > 0 then
    local all = {}
    for i = 1, #set.entries do all[#all + 1] = i end
    ui.BeginDisabled(view.boxLaunching)
    if ui.SmallButton("All as boxes") then API.pregame.LoginDo("boxEntriesSet", all, "headless", true) end
    P.Tip("Every character starts as a box: no window, shown in this window from the launch's Show")
    ui.SameLine()
    if ui.SmallButton("All as windows") then API.pregame.LoginDo("boxEntriesSet", all, "headless", false) end
    P.Tip("Every character starts in a window of its own")
    ui.EndDisabled()
  end

  -- what the selection gets
  local sel = selectedList(set)
  if #sel > 0 then
    P.Muted(string.format("%d selected:", #sel))
    ui.SameLine()
    if ui.SmallButton("Play") then API.pregame.LoginDo("boxEntriesSet", sel, "on", true) end
    P.Tip("They log in when the set plays")
    ui.SameLine()
    if ui.SmallButton("Leave out") then API.pregame.LoginDo("boxEntriesSet", sel, "on", false) end
    P.Tip("They stay in the set but do not log in")
    ui.SameLine()
    if ui.SmallButton("Minimized") then API.pregame.LoginDo("boxEntriesSet", sel, "minimized", true) end
    ui.SameLine()
    if ui.SmallButton("Not minimized") then API.pregame.LoginDo("boxEntriesSet", sel, "minimized", false) end
    ui.SameLine()
    if ui.SmallButton("As boxes") then API.pregame.LoginDo("boxEntriesSet", sel, "headless", true) end
    ui.SameLine()
    if ui.SmallButton("As windows") then API.pregame.LoginDo("boxEntriesSet", sel, "headless", false) end
    ui.SameLine()
    ui.SetNextItemWidth(90 * s)
    box.newTag = ui.InputTextWithHint("##newtag", "Tag", box.newTag, 32)
    ui.SameLine()
    if ui.SmallButton("Tag") then API.pregame.LoginDo("boxEntriesSet", sel, "tag", box.newTag) end
    P.Tip("Give them this tag (empty: none). Tags pick who settings are copied to, and filter the list.")
    ui.SameLine()
    if ui.SmallButton("Remove") then
      API.pregame.LoginDo("boxEntriesSet", sel, "remove")
      box.sel = {}
    end
    ui.SameLine()
    if ui.SmallButton("Clear") then box.sel = {} end
  end

  local _, lh = ui.CalcTextSize("Ag")
  local rowH = lh + 12 * s
  local height = math.min(#set.entries + 1, 12) * rowH + 6 * s
  local flags = ui.TableFlags.RowBg | ui.TableFlags.BordersInnerH | ui.TableFlags.SizingFixedFit | ui.TableFlags.ScrollY
  local menuAt, forget = nil, nil
  if #set.entries == 0 then
    ui.Dummy(0, 6 * s)
    wrapped("No characters yet: add the accounts that play together.", C.muted)
  elseif ui.BeginTable("##boxentries", 6, flags, 0, height) then
    ui.TableSetupScrollFreeze(0, 1)
    ui.TableSetupColumn("##sel", ui.TableColumnFlags.WidthFixed, 22 * s)
    ui.TableSetupColumn("Plays", ui.TableColumnFlags.WidthStretch)
    ui.TableSetupColumn("Box", ui.TableColumnFlags.WidthFixed, 34 * s)
    ui.TableSetupColumn("Account", ui.TableColumnFlags.WidthFixed, 120 * s)
    ui.TableSetupColumn("Tag", ui.TableColumnFlags.WidthFixed, 80 * s)
    ui.TableSetupColumn("##state", ui.TableColumnFlags.WidthFixed, 150 * s)
    ui.TableHeadersRow()
    -- the first entry that is on and not a box plays in this window (unless this window is the launcher; a set of
    -- boxes alone leaves it the launcher: BoxLauncher::start)
    local first = true
    for i, e in ipairs(set.entries) do
      local plays = e.on and not e.headless and first and not set.launcher
      if plays then first = false end
      if matches(e) then
        ui.PushID(i)
        ui.TableNextRow()
        ui.TableNextColumn()
        local key = lower(e.username)
        local v, changed = ui.Checkbox("##sel", box.sel[key] == true)
        if changed then box.sel[key] = v or nil end
        ui.TableNextColumn()
        local on, onChanged = ui.Checkbox("##on", e.on)
        if onChanged then API.pregame.LoginDo("boxEntrySet", i, "on", on) end
        P.Tip(e.on and "Logs in when the set plays" or "Left out: stays in the set, does not log in")
        ui.SameLine()
        playsPicker(view, i, e, -1)
        ui.TableNextColumn()
        local headless, headlessChanged = ui.Checkbox("##box", e.headless)
        if headlessChanged then API.pregame.LoginDo("boxEntrySet", i, "headless", headless) end
        P.Tip(e.headless and "Starts as a box: no window; Show (in the launch) shows it in this window"
          or "Starts in a window of its own. Tick: as a box, with no window")
        ui.TableNextColumn()
        ui.Text(e.username)
        if ui.BeginPopupContextItem("##row") then
          if ui.MenuItem("Move up", false, i > 1) then API.pregame.LoginDo("boxEntryMove", i, i - 1) end
          if ui.MenuItem("Move down", false, i < #set.entries) then API.pregame.LoginDo("boxEntryMove", i, i + 1) end
          if ui.MenuItem("Move to the top", false, i > 1) then API.pregame.LoginDo("boxEntryMove", i, 1) end
          if ui.MenuItem("Start minimized", e.minimized) then
            API.pregame.LoginDo("boxEntrySet", i, "minimized", not e.minimized)
          end
          if ui.MenuItem("Start as a box (no window)", e.headless) then
            API.pregame.LoginDo("boxEntrySet", i, "headless", not e.headless)
          end
          ui.Separator()
          if ui.MenuItem("Take out of the set") then API.pregame.LoginDo("boxEntryRemove", i) end
          if ui.MenuItem("Forget the account...") then forget = e.username end
          ui.EndPopup()
        end
        P.Tip("Right click: move, minimized, as a box, take out, forget")
        ui.TableNextColumn()
        ui.SetNextItemWidth(-1)
        local tag, tagEnter = ui.InputTextWithHint("##tag", "", e.tag, 32, ENTER)
        if tagEnter or (ui.IsItemDeactivatedAfterEdit() and tag ~= e.tag) then
          API.pregame.LoginDo("boxEntrySet", i, "tag", tag)
        end
        ui.TableNextColumn()
        local pill, col
        local unchecked = false
        for _, c in ipairs((accountOf(view, e.username) or {}).characters or {}) do
          if c.checked == false and c.name == e.character and c.world == e.world then unchecked = true end
        end
        if not e.saved then pill, col = "not a saved account", C.danger
        elseif not e.passwordSaved then pill, col = "no saved password", C.gold
        elseif unchecked and not e.online then pill, col = "not checked yet", C.muted
        elseif e.online then pill, col = "playing now", C.good
        elseif plays then pill, col = "this window", C.accent
        elseif e.on and e.headless then pill, col = "box", C.muted
        elseif e.on and e.minimized then pill, col = "minimized", C.muted end
        if pill then
          local x, y = ui.GetCursorScreenPos()
          local pw, ph = P.Pill(x, y + 3 * s, pill, col, s)
          ui.Dummy(pw, ph)
        end
        ui.PopID()
      end
    end
    ui.EndTable()
  end
  if forget then
    forgetName = forget
    ui.OpenPopup("##forgetaccount")
  end
  if P.Confirm("##forgetaccount", string.format("Forget %s on this server?", forgetName or ""),
      "Its saved password leaves the system keyring, and it leaves every box set.", "Forget", s) and forgetName then
    API.pregame.LoginDo("forget", forgetName)
  end
end

-- The Options tab: how the set's windows start.
local function boxOptions(view, set, s)
  if beginDetails("##boxopts", s, 170) then
  detail("Space the logins", s, function()
    ui.SetNextItemWidth(-1)
    if ui.BeginCombo("##pacing", set.pacing == "ready" and "Wait until windows are ready" or "A fixed delay") then
      if ui.Selectable("Wait until windows are ready", set.pacing == "ready") then
        API.pregame.LoginDo("boxSetOption", "pacing", "ready")
      end
      P.Tip("The next window starts once fewer than the limit are logging in or loading. Best for big sets.")
      if ui.Selectable("A fixed delay", set.pacing == "delay") then API.pregame.LoginDo("boxSetOption", "pacing", "delay") end
      ui.EndCombo()
    end
  end)
  if set.pacing == "ready" then
    detail("Loading at once", s, function()
      ui.SetNextItemWidth(-1)
      local n, changed = ui.SliderInt("##maxloading", set.maxLoading, 1, 16)
      if changed then API.pregame.LoginDo("boxSetOption", "maxLoading", n) end
      P.Tip("How many windows may be logging in or loading a zone at the same time")
    end)
  end
  detail(set.pacing == "ready" and "Seconds apart at least" or "Seconds between windows", s, function()
    ui.SetNextItemWidth(-1)
    local n, changed = ui.SliderInt("##delay", set.delay, 0, 60)
    if changed then API.pregame.LoginDo("boxSetOption", "delay", n) end
  end)
  detail("This window", s, function()
    ui.SetNextItemWidth(-1)
    if ui.BeginCombo("##launcher", set.launcher and "Stays here and starts the others" or "Plays the first character") then
      if ui.Selectable("Plays the first character", not set.launcher) then
        API.pregame.LoginDo("boxSetOption", "launcher", false)
      end
      P.Tip("This window plays the first ticked character not ticked Box; the others start on their own. "
        .. "With only boxes ticked, it stays here and shows them")
      if ui.Selectable("Stays here and starts the others", set.launcher) then
        API.pregame.LoginDo("boxSetOption", "launcher", true)
      end
      P.Tip("This window stays at the login screen showing every window's progress; each character gets a window")
      ui.EndCombo()
    end
  end)
  detail("Background windows draw", s, function()
    local now = BG_FPS[1][2]
    for _, o in ipairs(BG_FPS) do if o[1] == set.backgroundFps then now = o[2] end end
    ui.SetNextItemWidth(-1)
    if ui.BeginCombo("##bgfps", now) then
      for _, o in ipairs(BG_FPS) do
        if ui.Selectable(o[2], o[1] == set.backgroundFps) then API.pregame.LoginDo("boxSetOption", "backgroundFps", o[1]) end
      end
      ui.EndCombo()
    end
    P.Tip("While another window has the focus. Fewer frames leave the computer more room for many windows; the "
      .. "game still runs in each.")
  end)
  ui.EndTable()
  end
  local v, changed = ui.Checkbox("Start a window again when it crashes (three times at most)", set.relaunch)
  if changed then API.pregame.LoginDo("boxSetOption", "relaunch", v) end
  local con, conChanged = ui.Checkbox("Show a console window for each headless box", set.showConsole)
  if conChanged then API.pregame.LoginDo("boxSetOption", "showConsole", con) end
end

-- The Copy settings tab: one character's settings to many.
local function boxCopy(view, set, s)
  wrapped("Copy one character's settings to others in this set. Their files are backed up first: Undo puts them "
    .. "back. Characters playing now are left out.", C.muted)
  ui.Dummy(0, 2 * s)
  local fromIndex, from = nil, nil
  for i, e in ipairs(set.entries) do
    if e.character ~= "" and box.copyFrom and lower(e.username) == lower(box.copyFrom) then fromIndex, from = i, e end
  end
  if beginDetails("##boxcopy", s, 110) then
  detail("From", s, function()
    ui.SetNextItemWidth(-1)
    if ui.BeginCombo("##from", from and (from.character .. "  \194\183  " .. from.username) or "Pick a character",
        ui.ComboFlags.HeightLarge) then
      for _, e in ipairs(set.entries) do
        if e.character ~= "" then
          ui.PushID(e.username)
          if ui.Selectable(e.character .. "  \194\183  " .. e.username, from == e) then box.copyFrom = e.username end
          ui.PopID()
        end
      end
      ui.EndCombo()
    end
  end)
  local tags = tagsOf(set)
  local sel = selectedList(set)
  detail("To", s, function()
    local label = box.copyTo == "tag" and ("The characters tagged " .. (box.copyTag ~= "" and box.copyTag or "..."))
      or box.copyTo == "selected" and string.format("The selected characters (%d)", #sel)
      or "Every other character in the set"
    ui.SetNextItemWidth(-1)
    if ui.BeginCombo("##to", label) then
      if ui.Selectable("Every other character in the set", box.copyTo == "all") then box.copyTo = "all" end
      for _, t in ipairs(tags) do
        if ui.Selectable("The characters tagged " .. t, box.copyTo == "tag" and box.copyTag == t) then
          box.copyTo, box.copyTag = "tag", t
        end
      end
      if ui.Selectable(string.format("The selected characters (%d)", #sel), box.copyTo == "selected") then
        box.copyTo = "selected"
      end
      ui.EndCombo()
    end
  end)
  ui.EndTable()
  end
  P.Muted("What")
  box.copyParts = copyPartChecks(box.copyParts, s)
  -- the targets
  local to, playing, unset = {}, 0, 0
  for i, e in ipairs(set.entries) do
    local picked = box.copyTo == "all" or (box.copyTo == "tag" and e.tag == box.copyTag)
      or (box.copyTo == "selected" and box.sel[lower(e.username)])
    if picked and i ~= fromIndex then
      if e.character == "" then unset = unset + 1
      elseif e.online then playing = playing + 1
      else to[#to + 1] = i end
    end
  end
  ui.Dummy(0, 4 * s)
  local note = {}
  if playing > 0 then note[#note + 1] = string.format("%d playing now", playing) end
  if unset > 0 then note[#note + 1] = string.format("%d with no character picked", unset) end
  if #note > 0 then P.Faint("Left out: " .. table.concat(note, ", ")) end
  local ok = fromIndex ~= nil and #to > 0 and box.copyParts ~= 0 and not view.boxLaunching
  local goLabel = fromIndex and string.format("Copy to %d character%s", #to, #to == 1 and "" or "s") or "Copy"
  if P.Primary(goLabel .. "###boxcopygo", 0, 0, ok) then
    ui.OpenPopup("##boxcopyask")
  end
  if view.boxCopyBackup ~= "" then
    ui.SameLine()
    if ui.Button("Undo the last copy") then API.pregame.LoginDo("boxCopyUndo") end
    P.Tip("Puts back what the last copy replaced: " .. view.boxCopyBackup)
  end
  if P.Confirm("##boxcopyask", string.format("Replace the settings of %d character%s?", #to, #to == 1 and "" or "s"),
      "With " .. (from and from.character or "") .. "'s. Their files are backed up first.", "Copy", s) then
    API.pregame.LoginDo("boxCopy", fromIndex, to, box.copyParts)
  end
end

-- The accounts the set needs a password for: one password saved for all of them.
local function boxPasswords(view, s)
  if #view.boxMissing == 0 then box.password = "" return end
  if not view.canSavePasswords then
    wrapped(NO_KEYRING_NOTE, C.gold)
    return
  end
  local names = table.concat(view.boxMissing, ", ")
  if #names > 120 then names = names:sub(1, 117) .. "..." end
  wrapped(string.format("%d account%s with no saved password: %s", #view.boxMissing,
    #view.boxMissing == 1 and "" or "s", names), C.gold)
  ui.SetNextItemWidth(220 * s)
  local text, enter = ui.InputTextWithHint("##boxpass", "Their password", box.password, 128,
    ui.InputTextFlags.Password | ENTER)
  box.password = text
  ui.SameLine()
  if (ui.Button(string.format("Save for %d", #view.boxMissing)) or enter) and box.password ~= "" then
    API.pregame.LoginDo("boxPasswords", box.password, view.boxMissing)
    box.password = ""
  end
  P.Tip("Saved in your system's keyring for each of them, as Save my password does. Accounts that use different "
    .. "passwords: log in with each once instead.")
end

-- The import from MacroQuest's AutoLogin (view.boxMq, hs.LoginDo "boxMq..."), in the card's place while it is open:
-- the file, its master password, then which groups to take and which world each of its servers is.
local function boxMqImport(view, mq, s, bh)
  local function cancel()
    ui.SameLine()
    if ui.Button("Cancel") then
      box.mqMaster = ""
      API.pregame.LoginDo("boxMqCancel")
    end
  end
  if mq.state == "picking" then
    wrapped("Pick login.db: it is in the config folder of your MacroQuest folder.", C.muted)
    ui.Dummy(0, 0)
    cancel()
  elseif mq.state == "reading" then
    P.Muted("Reading login.db...")
    cancel()
  elseif mq.state == "failed" then
    wrapped(mq.error, C.danger)
    ui.SetNextItemWidth(-1)
    local text, enter = ui.InputTextWithHint("##mqpath", "The path of MacroQuest's config/login.db", box.mqPath, 1024, ENTER)
    box.mqPath = text
    ui.BeginDisabled(box.mqPath == "")
    if ui.Button("Read it") or (enter and box.mqPath ~= "") then API.pregame.LoginDo("boxMqOpen", box.mqPath) end
    ui.EndDisabled()
    ui.SameLine()
    if ui.Button("Pick a file...") then API.pregame.LoginDo("boxMqOpen") end
    cancel()
  elseif mq.state == "password" then
    wrapped("The passwords in this login.db are encrypted. Type MacroQuest's master password to import them too.", C.muted)
    ui.SetNextItemWidth(260 * s)
    if ui.IsWindowAppearing() then ui.SetKeyboardFocusHere() end
    local text, enter = ui.InputTextWithHint("##mqmaster", "Master password", box.mqMaster, 256,
      ui.InputTextFlags.Password | ENTER)
    box.mqMaster = text
    if mq.error ~= "" then wrapped(mq.error, C.danger) end
    if ui.Button("Continue") or enter then
      API.pregame.LoginDo("boxMqPassword", box.mqMaster)
      box.mqMaster = ""
    end
    ui.SameLine()
    if ui.Button("Import without passwords") then
      box.mqMaster = ""
      API.pregame.LoginDo("boxMqSkip")
    end
    cancel()
  else
    P.Muted("Where each of MacroQuest's servers is on " .. serverName(view))
    if beginDetails("##mqservers", s, 170) then
      for i, sv in ipairs(mq.servers) do
        detail(sv.name, s, function()
          ui.PushID(i)
          ui.SetNextItemWidth(-1)
          if #view.worlds > 0 then
            if ui.BeginCombo("##world", sv.world ~= "" and sv.world or "Not here: leave its characters out") then
              if ui.Selectable("Not here: leave its characters out", sv.world == "") then
                API.pregame.LoginDo("boxMqWorld", i, "")
              end
              for _, w in ipairs(view.worlds) do
                if ui.Selectable(w, w == sv.world) then API.pregame.LoginDo("boxMqWorld", i, w) end
              end
              ui.EndCombo()
            end
          else
            local text = ui.InputTextWithHint("##world", "World, as the server lists it (empty: left out)", sv.world, 64)
            if text ~= sv.world then API.pregame.LoginDo("boxMqWorld", i, text) end
          end
          if sv.longName ~= "" then P.Tip("MacroQuest knows it as " .. sv.longName) end
          ui.PopID()
        end)
      end
      ui.EndTable()
    end
    ui.Dummy(0, 2 * s)
    P.Muted("Profile groups")
    local _, lh = ui.CalcTextSize("Ag")
    if ui.BeginChild("##mqgroups", 0, math.min(#mq.groups, 8) * (lh * 2 + 14 * s) + 8 * s) then
      for i, g in ipairs(mq.groups) do
        ui.PushID(i)
        ui.BeginDisabled(g.count == 0)
        local on, changed = ui.Checkbox(string.format("%s  (%d)", g.name, g.count), g.on and g.count > 0)
        if changed then API.pregame.LoginDo("boxMqGroup", i, on) end
        ui.EndDisabled()
        if g.count == 0 then P.Faint("No character of it can be imported")
        elseif g.replaces then P.Faint("Replaces the set " .. g.set .. ", with its tags and options")
        elseif g.set ~= g.name then P.Faint("Becomes the set " .. g.set) end
        if #g.leftOut > 0 then
          P.Faint(string.format("%d left out", #g.leftOut))
          P.Tip(table.concat(g.leftOut, "\n"))
        end
        ui.PopID()
      end
    end
    ui.EndChild()
    if mq.passwords then
      wrapped("Passwords go to your system's keyring. One you saved in Hailstone yourself is kept.", C.muted)
    else
      wrapped("The accounts are imported without their passwords.", C.gold)
    end
    if mq.error ~= "" then wrapped(mq.error, C.danger) end
    if P.Primary("Import###mqimport", 160 * s, bh, mq.ready) then
      if API.pregame.LoginDo("boxMqImport") then
        box.sel, box.tab = {}, "characters"
      end
    end
    cancel()
  end
end

local function boxSetCard(view, s, bh)
  if view.boxMq then
    P.Title("Import from MQ autologin", "MacroQuest's profile groups become box sets", s)
    boxMqImport(view, view.boxMq, s, bh)
    return
  end
  P.Title("Box sets", "Characters that play together, each in its own window", s)
  local set = view.boxSets[view.boxSet]
  boxSetHeader(view, set, s)
  if box.importNote then
    P.Faint(box.importNote)
    if ui.IsMouseClicked(ui.Mouse.Left) then box.importNote = nil end
  end
  ui.Dummy(0, 2 * s)
  local launch = API.pregame.BoxLaunch()
  if launch and box.launchSeen ~= launch.set then
    box.launchSeen = launch.set
    box.tab = "launch"
  elseif not launch then
    box.launchSeen = nil
  end
  if set or launch then
    if ui.BeginTabBar("##boxtabs") then
      local function tab(id, label)
        local flags = box.tab == id and ui.TabItemFlags.SetSelected or 0
        return ui.BeginTabItem(label .. "###" .. id, flags)
      end
      if set and tab("characters", string.format("Characters (%d)", #set.entries)) then
        boxCharacters(view, set, s, bh)
        ui.EndTabItem()
      end
      if set and tab("options", "Options") then
        boxOptions(view, set, s)
        ui.EndTabItem()
      end
      if set and tab("copy", "Copy settings") then
        boxCopy(view, set, s)
        ui.EndTabItem()
      end
      if launch and tab("launch", string.format("Playing (%d/%d)", launch.inWorld, #launch.rows)) then
        BL.Summary(launch, s)
        BL.Buttons(launch, s)
        BL.Table(launch, s, math.min(#launch.rows + 1, 12) * (select(2, ui.CalcTextSize("Ag")) + 10 * s))
        ui.EndTabItem()
      end
      box.tab = nil
      ui.EndTabBar()
    end
  else
    wrapped("A box set is a list of characters that log in together, each in a Hailstone window of its own. Make one "
      .. "with New, or import one copied from another computer or from MacroQuest's autologin.", C.muted)
  end
  if set then
    ui.Dummy(0, 2 * s)
    boxPasswords(view, s)
  end
  P.Status(view.boxStatus.text ~= "" and view.boxStatus or nil, false, s)
  if set then
    local playLabel = view.boxLaunching and "A box set is playing"
      or view.boxCount == 0 and "Tick the characters to play"
      or string.format("Play %s (%d)", set.name, view.boxCount)
    if P.Primary(playLabel .. "###loginbox", -1, bh * 1.2, view.boxReady and not view.busy) then
      API.pregame.LoginDo("boxPlay")
      -- this window plays the first ticked entry that is not a box; none (or the set keeps it the launcher): the launch
      local plays = false
      if not set.launcher then
        for _, e in ipairs(set.entries) do
          if e.on and not e.headless then plays = true break end
        end
      end
      if plays then st.panel = nil else box.tab = "launch" end
    end
    if not view.boxReady and not view.boxLaunching and #view.boxMissing > 0 then
      P.Tip("Save the passwords above first")
    end
  end
  P.AlignRight(P.ButtonsWidth(CLOSE, s))
  if ui.Button("Close") then st.panel = nil end
end

-- ---------------------------------------------------------------- add-ons
-- The add-on manager (view.addons, docs/addons.md) is drawn by lib/addons_screen.lua: the card's tabs, list and
-- details. Find servers shows the same install card (offerCard).
function offerCard(o, s, bh)
  addons.Offer(o, s, bh)
end

local function addonsCard(view, s, bh)
  -- (the link field was written: the next frame reads the client's view whole again)
  if addons.Card(view, s, bh) then held = nil end
end

-- ---------------------------------------------------------------- notices
-- The updater's news (view.update, docs/updater.md): its sentence and its buttons, in the build's popup.
local function updateNotice(view, s)
  local u = view.update
  if not u then return end
  local col = u.state == "failed" and C.danger or C.accent
  ui.PushStyleColor(ui.Col.Text, col[1], col[2], col[3], col[4] or 1)
  ui.TextWrapped(u.text)
  ui.PopStyleColor()
  if u.state == "downloading" and u.progress >= 0 then ui.ProgressBar(u.progress, -1, 4 * s, "") end
  local first = true
  local function button(label, action, primary, tip)
    if not first then ui.SameLine() end
    first = false
    local clicked
    if primary then clicked = P.Primary(label, 0, 0, true) else clicked = ui.Button(label) end
    if clicked then API.pregame.LoginDo(action) end
    P.Tip(tip)
  end
  if u.canRestart then button("Restart now", "updateRestart", true, "Install " .. u.version .. " and start it") end
  if u.canDownload then
    button(u.state == "failed" and "Try again" or "Download", "updateDownload", true, "Download " .. u.version)
  end
  if u.hasNotes then button("Release notes", "updateNotes", false, u.notes) end
  if u.canSkip then button("Skip", "updateSkip", false, "Not offered again until a newer release comes") end
  ui.Dummy(0, 2 * s)
end

-- The picked server's suggested add-ons (view.addons.suggestions, docs/addons.md "Suggested add-ons"): its sentence,
-- then Look at it (the install card: nothing is installed yet), Not now and Don't ask again.
local function suggestionNotice(view, s)
  for _, sg in ipairs(view.addons.suggestions or {}) do
    ui.PushID("suggest:" .. sg.source)
    ui.PushStyleColor(ui.Col.Text, C.accent[1], C.accent[2], C.accent[3], C.accent[4] or 1)
    ui.TextWrapped(sg.text)
    ui.PopStyleColor()
    -- Installed but switched off: the switch is the one thing to do, not the install card.
    local switching = (sg.switchOn or "") ~= ""
    if switching then
      if P.Primary("Switch it on", 0, 0, not view.busy and not view.addons.moving) then
        API.pregame.LoginDo("addonEnabled", sg.switchOn, true)
      end
    elseif P.Primary(sg.required and "Review required add-on" or "Look at it", 0, 0, not view.busy) then
      API.pregame.LoginDo("addonSuggestLook", sg.source)
    end
    P.Tip(switching and "It is installed but switched off in Add-ons"
      or "What it is and what it asks to do: nothing is installed yet")
    if not sg.required then
      ui.SameLine()
      if ui.Button("Not now") then API.pregame.LoginDo("addonSuggestLater", sg.source) end
      P.Tip("Not suggested again until Hailstone starts again")
      ui.SameLine()
      if ui.Button("Don't ask again") then API.pregame.LoginDo("addonSuggestNever", sg.source) end
      P.Tip("Not suggested again for this server")
    end
    ui.Dummy(0, 2 * s)
    ui.PopID()
  end
end

-- ---------------------------------------------------------------- this build
-- The build's popup (view.about, docs/updater.md "What the player sees"): whether it is up to date, or the updater's
-- news with its buttons, What's new (this release's part of CHANGELOG.md) and Hailstone's GitHub page.
local ABOUT_COLORS = { uptodate = "good", checking = "muted", newer = "gold", unknown = "faint", off = "faint",
  behind = "bad" }

local function aboutPopup(view, s)
  local a = view.about
  ui.PushStyleVar(ui.StyleVar.WindowPadding, 14 * s, 12 * s)
  local open = ui.BeginPopup("##about")
  ui.PopStyleVar()
  if not open then return end
  ui.PushTextWrapPos(ui.GetCursorPos() + 320 * s)
  ui.PushFont(T.font.large)
  ui.TextColored(C.text[1], C.text[2], C.text[3], 1, "Hailstone " .. a.version)
  ui.PopFont()
  if a.build ~= "" then P.Faint("This build: " .. a.build) end
  if view.update then
    updateNotice(view, s)
  else
    local col = C[ABOUT_COLORS[a.status] or "faint"]
    ui.TextColored(col[1], col[2], col[3], 1, a.text)
  end
  ui.PopTextWrapPos()
  ui.Dummy(0, 2 * s)
  ui.BeginDisabled(#a.notes == 0)
  if ui.Button("What's new") then
    st.panel = "notes"
    API.pregame.LoginSet("addonsOpen", false)
    ui.CloseCurrentPopup()
  end
  ui.EndDisabled()
  P.Tip(#a.notes == 0 and "The release notes are not in this Hailstone folder (CHANGELOG.md)."
    or "What changed in this version")
  if a.page ~= "" then
    ui.SameLine()
    if ui.Button("GitHub") then API.pregame.LoginDo("openProject") end
    P.Tip("Hailstone's page, in your web browser:\n" .. a.page)
  end
  ui.EndPopup()
end

-- What's new: a panel beside the sign-in card, as the others are, not a popup over it.
local function notesCard(view, s)
  local a = view.about
  local io = ui.GetIO()
  P.Heading("What's new in Hailstone " .. a.version)
  ui.BeginChild("##notes", 0, math.max(120 * s, math.min(460 * s, io.height - 300 * s)), false)
  ui.PushTextWrapPos(0)
  for _, line in ipairs(a.notes) do
    ui.TextColored(C.accent[1], C.accent[2], C.accent[3], 1, "\194\183")
    ui.SameLine()
    ui.Indent(14 * s)
    ui.TextWrapped(line)
    ui.Unindent(14 * s)
    ui.Dummy(0, 1 * s)
  end
  ui.PopTextWrapPos()
  ui.EndChild()
  ui.Dummy(0, 2 * s)
  if a.page ~= "" then
    if ui.Button("Open GitHub") then API.pregame.LoginDo("openProject") end
    ui.SameLine()
  end
  P.AlignRight(P.ButtonsWidth(CLOSE, s))
  if ui.Button("Close") then st.panel = nil end
end

-- ---------------------------------------------------------------- the top bar
-- What waits in the add-ons: the picked server's suggestions and the updates to approve or install.
local function addonsWaiting(view)
  local n = #(view.addons.suggestions or {})
  for _, r in ipairs(view.addons.rows) do
    if r.group == "installed" and (r.canUpdate or (r.removalReason ~= "" and not r.removalKept)) then n = n + 1 end
  end
  return n
end

-- The server played on: the saved ones, then Add a server and Manage servers.
local function serverSwitcher(view, s)
  if view.transient then
    label("Test login  \194\183  " .. view.host .. ":" .. view.port, s)
    return
  end
  if st.setup then return end
  ui.SetNextItemWidth(math.max(80 * s, math.min(230 * s, (ui.GetContentRegionAvail()))))
  if ui.BeginCombo("##servers", serverName(view), ui.ComboFlags.HeightLarge) then
    for i, sv in ipairs(view.servers) do
      ui.PushID(i)
      if ui.Selectable(sv.name, i == view.selected) and i ~= view.selected then
        API.pregame.LoginDo("select", i)
        st.mode = nil -- (that server's characters, or its account form)
      end
      P.Tip(sv.host .. ":" .. sv.port)
      ui.PopID()
    end
    if #view.servers > 0 then ui.Separator() end
    if ui.Selectable("+ Add a server") then
      API.pregame.LoginDo("new")
      openServers()
      serverTab = "mine"
    end
    if view.serverIndex.available and ui.Selectable("Find a server...") then
      openServers()
      serverTab = "find"
    end
    if ui.Selectable("Manage servers...") then
      openServers()
      serverTab = "mine"
    end
    ui.EndCombo()
  end
  P.Tip(view.host ~= "" and ("The server you play on: " .. view.host .. ":" .. view.port) or "The server you play on")
end

local barButtons = {} -- (the right-hand buttons' labels, kept from frame to frame for their width)

-- The next of the bar's buttons on this line, else on the next one (a narrow window).
local function flow(text, s)
  ui.SameLine()
  if ui.GetContentRegionAvail() < P.ButtonsWidth({ text }, s) then ui.NewLine() end
end

local function topBar(view, s)
  ui.BeginDisabled(view.busy)
  ui.PushFont(T.font.large)
  local x, y = ui.GetCursorPos()
  ui.SetCursorPos(x, y + 3 * s)
  ui.TextColored(C.text[1], C.text[2], C.text[3], 1, "Hailstone")
  ui.PopFont()
  ui.SameLine(0, 18 * s)
  serverSwitcher(view, s)
  ui.EndDisabled()

  -- the right-hand buttons
  local box = canBox(view) and not st.setup
  local waiting = addonsWaiting(view)
  local about = view.about
  for i = #barButtons, 1, -1 do barButtons[i] = nil end
  local boxLabel = view.boxCount > 0 and string.format("Box set (%d)", view.boxCount) or "Box set"
  local addonsLabel = waiting > 0 and string.format("Add-ons (%d)", waiting) or "Add-ons"
  local aboutLabel = view.update and "Update available" or about.version
  if box then barButtons[#barButtons + 1] = boxLabel end
  barButtons[#barButtons + 1] = addonsLabel
  barButtons[#barButtons + 1] = "Settings"
  barButtons[#barButtons + 1] = aboutLabel
  barButtons[#barButtons + 1] = "Quit"
  local width = P.ButtonsWidth(barButtons, s)
  ui.SameLine()
  if ui.GetContentRegionAvail() < width then ui.NewLine() end
  P.AlignRight(width)
  ui.BeginDisabled(view.busy)
  if box then
    if ui.Button(boxLabel .. "###box") then
      st.panel = st.panel ~= "boxset" and "boxset" or nil
      API.pregame.LoginSet("addonsOpen", false)
    end
    P.Tip("Log in several accounts at once, each in its own window")
    flow(addonsLabel, s)
  end
  local waitingCol = waiting > 0 and C.accent or C.text
  ui.PushStyleColor(ui.Col.Text, waitingCol[1], waitingCol[2], waitingCol[3], 1)
  if ui.Button(addonsLabel .. "###addons") then
    API.pregame.LoginSet("addonsOpen", not view.addons.open)
    st.panel = nil
  end
  ui.PopStyleColor()
  P.Tip(waiting > 0 and "Add-ons waiting for you: this server's suggestions and updates"
    or "Find and install extra windows and features, and keep them up to date")
  flow("Settings", s)
  if ui.Button("Settings") then
    st.panel = st.panel ~= "settings" and "settings" or nil
    API.pregame.LoginSet("addonsOpen", false)
  end
  P.Tip("The music, the interface, the game files and the texture pack")
  flow(aboutLabel, s)
  ui.EndDisabled()
  local clicked
  if view.update then
    clicked = P.Primary(aboutLabel .. "###about", 0, 0, true)
  else
    local col = C[ABOUT_COLORS[about.status] or "faint"]
    ui.PushStyleColor(ui.Col.Text, col[1], col[2], col[3], 1)
    clicked = ui.Button(aboutLabel .. "###about")
    ui.PopStyleColor()
  end
  if clicked then ui.OpenPopup("##about") end
  P.Tip(view.update and view.update.text or ("Hailstone " .. about.version .. ": " .. about.text))
  flow("Quit", s)
  if ui.Button("Quit") then API.pregame.LoginDo("quit") end
  aboutPopup(view, s)
  -- testing: test.whatsnew = 1 in ui/settings/modern.txt opens What's new once, for screenshots and the tests
  if not st.notesTested and #about.notes > 0 and T.Setting("test.whatsnew") == "1" then
    st.notesTested = true
    st.panel = "notes"
  end
end

-- ---------------------------------------------------------------- the screen
local function signInCard(view, s, bh)
  local appearing = ui.IsWindowAppearing()
  suggestionNotice(view, s)
  if st.setup then
    setupCard(view, s, bh, appearing)
  elseif st.mode == "characters" and #view.characters > 0 then
    charactersCard(view, s, bh)
  else
    accountCard(view, s, bh, appearing)
  end
end

local function addonPendingNotice(view)
  ui.TextWrapped(view.addons.pendingNotice)
  if P.Primary("Review add-ons", 0, 0, not view.busy) then
    if API.pregame.LoginDo("addonReviewPending") then addons.ReviewPending() end
  end
  ui.SameLine()
  if ui.Button("Dismiss") then API.pregame.LoginDo("addonDismissPending") end
end

local BAR = { key = "login.bar", draw = topBar }
local SIGN_IN = { key = "login", draw = signInCard, w = 440 }
local ADDON_NOTICE = { key = "login.addon-notice", draw = addonPendingNotice, w = 360 }
local CARDS = {
  servers = { key = "login.servers", draw = serversCard, w = 620 },
  settings = { key = "login.settings", draw = settingsCard, w = 480 },
  boxset = { key = "login.boxset", draw = boxSetCard, w = 760 },
  addons = { key = "login.addons", draw = addonsCard, w = 940 },
  notes = { key = "login.notes", draw = notesCard, w = 560 },
}
local ADDON_CFG = { key = "login.addon-cfg", draw = addonCfg.Card, w = 480 }
local BAR_OPTS = { padX = 12, padY = 8, alpha = 0.82 }
local ADDON_NOTICE_OPTS = { padX = 12, padY = 8, noFocusOnAppearing = true }

local function drawCard(c, view, s, bh, x, y, w, maxHeight, opts)
  local ok, err = true
  if P.Begin(c.key, x, y, w, s, maxHeight, opts) then
    ok, err = pcall(c.draw, view, s, bh, true)
  end
  P.End()
  if not ok then error(err, 0) end
end

-- As the screen appears: the setup on a first start, else the characters when there are any, else the account form.
local function appear(view)
  st.panel = nil
  lastQuick, arrowPick = nil, false -- (a new appearance scrolls the picked row into view again)
  st.setup = view.firstStart and { step = 1 } or nil
  st.mode = #view.characters > 0 and "characters" or "account"
  -- A box set playing (back from a box shown, or after a launch from this window): its Playing tab, not the login.
  if API.pregame.BoxLaunch() and canBox(view) and not view.firstStart then
    st.panel = "boxset"
    box.tab = "launch"
  end
  -- testing: test.login = addons, boxset (boxoptions, boxcopy: its tabs; boxplay plays the set; boxcopygo copies
  -- the first character's settings to the rest, test.boxcopyparts the parts, 63 all; boxundo undoes the last copy), servers,
  -- find (the servers card's Find servers tab), settings, notes, account or setup (and setup2, setup3) in
  -- ui/settings/modern.txt opens that card as the screen first appears, and again when the screen appears after the
  -- setting changed, for screenshots and the tests
  local test = ui.GetSetting("test.login") or ""
  if test ~= st.tested then
    st.tested = test
    if test == "addons" then API.pregame.LoginSet("addonsOpen", true)
    elseif test == "boxset" or test == "servers" or test == "settings" or test == "notes" then
      st.panel = test
    elseif test == "find" then -- (the servers card's Find servers tab)
      st.panel = "servers"
      serverTab = "find"
    elseif test == "boxoptions" or test == "boxcopy" then
      st.panel = "boxset"
      box.tab = test == "boxoptions" and "options" or "copy"
    elseif test == "boxplay" then -- (a live box set run with no mouse)
      st.panel = "boxset"
      box.tab = "launch"
      API.pregame.LoginDo("boxPlay")
    elseif test == "boxcopygo" or test == "boxundo" then -- (the same: copy the first entry to the rest, or undo it)
      st.panel = "boxset"
      box.tab = "copy"
      if test == "boxundo" then
        API.pregame.LoginDo("boxCopyUndo")
      else
        local set = view.boxSets[view.boxSet]
        local to = {}
        for i = 2, set and #set.entries or 0 do to[#to + 1] = i end
        API.pregame.LoginDo("boxCopy", 1, to, tonumber(ui.GetSetting("test.boxcopyparts") or "") or 63)
      end
    elseif test == "more" then st.panel = "settings" -- (the old More options' name, for older screenshot scripts)
    elseif test == "account" then st.mode = "account"
    elseif test:match("^setup") then st.setup = { step = tonumber(test:sub(6)) or 1 } end
  end
end

-- The crest (with the scene) or the note (the option is on, the picked character has no saved look), in a transparent
-- window without input behind the cards.
local NOTE_TEXT = "Log in once to see this character here"

local function drawSceneLayer(view, io, s, rects)
  local flags = ui.WindowFlags.NoDecoration | ui.WindowFlags.NoBackground | ui.WindowFlags.NoInputs
      | ui.WindowFlags.NoMove | ui.WindowFlags.NoSavedSettings | ui.WindowFlags.NoFocusOnAppearing
      | ui.WindowFlags.NoScrollWithMouse | ui.WindowFlags.NoBringToFrontOnFocus
  ui.SetNextWindowPos(0, 0, ui.Cond.Always)
  ui.SetNextWindowSize(io.width, io.height, ui.Cond.Always)
  ui.PushStyleVar(ui.StyleVar.WindowPadding, 0, 0)
  ui.PushStyleVar(ui.StyleVar.WindowBorderSize, 0)
  ui.PushStyleVar(ui.StyleVar.WindowMinSize, 1, 1)
  if ui.Begin("###modern.pregame.login.scene", nil, flags) then
    if view.scene then
      local tex = API.pregame.LoginCrest()
      local r = tex and LS.Crest(io, s, rects) or nil
      if r then ui.DrawImage(tex, r.x0, r.y0, r.x1, r.y1, 0, 0, 1, 1) end
    elseif view.sceneNote then
      local tw, th = T.TextSize(NOTE_TEXT, T.font.small)
      local padX, padY = 12 * s, 6 * s
      local r = LS.Note(io, s, tw + 2 * padX, th + 2 * padY, rects)
      if r then
        local bg = C.window
        ui.DrawRectFilled(r.x0, r.y0, r.x1, r.y1, bg[1], bg[2], bg[3], 0.90, 6 * s)
        T.Text(r.x0 + padX, r.y0 + padY, NOTE_TEXT, C.text, T.font.small)
      end
    end
  end
  ui.PopStyleVar(3)
  ui.End()
end

ui.window("Login", function()
  local view = API.pregame.LoginScreen(held and held.revision)
  if view == true then view = held else held = view end
  local frame = ui.GetFrameCount()
  if not view then
    st.frame = -10
    return
  end
  if view.selected ~= lastServer then
    lastServer = view.selected
    lastQuick, arrowPick = nil, false
  end
  if frame - st.frame > 1 then appear(view) end
  st.frame = frame
  if st.mode == nil then st.mode = #view.characters > 0 and "characters" or "account" end
  if st.panel == "boxset" and not canBox(view) then st.panel = nil end
  if (st.panel == "servers") and view.transient then st.panel = nil end
  if st.panel == "notes" and #view.about.notes == 0 then st.panel = nil end
  -- Escape closes the card on top (not while a field has the keyboard)
  local io = ui.GetIO()
  local asksCfg = addonCfg.Wanted(view)
  if (asksCfg or st.panel) and not io.typing and ui.IsKeyPressed(ui.Key.Escape) then
    if asksCfg then
      addonCfg.Close(view)
      asksCfg = false
    else
      st.panel = nil
    end
  end

  local s = P.Scale()
  local _, lh = ui.CalcTextSize("Ag")
  local bh = lh + 14 * s
  local margin, gap = 16 * s, 18 * s
  drawCard(BAR, view, s, bh, margin, margin, io.width - 2 * margin, nil, BAR_OPTS)
  local _, barH = P.Size(BAR.key, 0, 48 * s)
  local top = margin + barH + gap
  local room = io.width - 2 * margin
  local rects = { { x0 = margin, y0 = margin, x1 = io.width - margin, y1 = margin + barH } }
  if not view.addons.open and view.addons.pendingNotice ~= "" then
    local w = math.min(ADDON_NOTICE.w * s, room)
    local nx, ny = io.width - margin - w, top
    drawCard(ADDON_NOTICE, view, s, bh, nx, ny, w, nil, ADDON_NOTICE_OPTS)
    local _, noticeH = P.Size(ADDON_NOTICE.key, w, 62 * s)
    rects[#rects + 1] = { x0 = nx, y0 = ny, x1 = nx + w, y1 = ny + noticeH }
    top = top + noticeH + gap
  end

  -- The sign-in card, with the add-ons or a panel beside it when the screen is wide enough for both (each may give up
  -- a little of its width for that); a narrower screen shows the add-ons or the panel in the card's place. When the
  -- card stands at the left (view.sceneSide: a character is picked and its scene shows, can come, or waits for its
  -- first login) the panel stands beside it, as in the mockup; otherwise the cards are centred as before.
  -- (the question about an add-on's InGame.cfg lines takes the panel's place until it is answered or put away)
  local panel = asksCfg and ADDON_CFG or view.addons.open and CARDS.addons or CARDS[st.panel]
  local maxH = function(y) return math.max(1, io.height - margin - y) end
  -- The sign-in card's width when at the left, and whether it stands there: not during the first-start setup, and
  -- only when the free place beside it exists.
  local leftW = LS.CardWidth(io, s, SIGN_IN.w, top)
  local atLeft = view.sceneSide and not st.setup and LS.Area(io, s, leftW, top) ~= nil
  local signInW = atLeft and leftW or SIGN_IN.w
  cardWide = atLeft and leftW > SIGN_IN.w
  local fit = panel and room / ((signInW + panel.w) * s + gap) or 0
  local placed = {}
  signInShift = 0
  if panel and fit >= 0.85 then
    fit = math.min(1, fit)
    local w1, w2 = signInW * s * fit, panel.w * s * fit
    local _, h1 = P.Size(SIGN_IN.key, w1, 420 * s)
    local _, h2 = P.Size(panel.key, w2, 420 * s)
    if atLeft then
      local sy = LS.CardY(io, top, h1)
      placed[#placed + 1] = { card = SIGN_IN, x = margin, y = sy, w = w1, h = h1 }
      placed[#placed + 1] = { card = panel, x = margin + w1 + gap, y = top, w = w2, h = h2 }
      signInShift = math.floor(sy) - math.floor(top)
    else
      local x = (io.width - w1 - gap - w2) / 2
      local y = math.max(top, (io.height - math.max(h1, h2)) / 2)
      placed[#placed + 1] = { card = SIGN_IN, x = x, y = y, w = w1, h = h1 }
      placed[#placed + 1] = { card = panel, x = x + w1 + gap, y = y, w = w2, h = h2 }
    end
  else
    local c = panel or SIGN_IN
    local cw = c == SIGN_IN and signInW or c.w
    local w = math.max(1, math.min(cw * s, room))
    local _, h = P.Size(c.key, w, 420 * s)
    local x, y
    if atLeft then
      x, y = margin, top
      if c == SIGN_IN then
        y = LS.CardY(io, top, h)
        signInShift = math.floor(y) - math.floor(top)
      end
    else
      x = (io.width - w) / 2
      y = math.max(top, (io.height - h) / 2)
    end
    placed[#placed + 1] = { card = c, x = x, y = y, w = w, h = h }
  end
  for _, p in ipairs(placed) do
    rects[#rects + 1] = { x0 = p.x, y0 = p.y, x1 = p.x + p.w, y1 = p.y + p.h }
  end

  -- The place the scene may use: the sign-in card's left-hand place (with the width it would get there, even while
  -- the card is still centred), every frame while the option is on (also before the scene is there, so it can load).
  -- Not in the first-start setup.
  if view.showCharacter and not st.setup then
    local scene = LS.Scene(io, s, leftW, top)
    if scene then
      API.pregame.LoginSet("sceneArea", scene.x0, scene.y0, scene.x1, scene.y1, scene.middleX,
        LS.values.minDistance, LS.values.pitch, scene.emitterGap)
    else
      API.pregame.LoginSet("sceneArea")
    end
  end
  if view.scene or view.sceneNote then drawSceneLayer(view, io, s, rects) end

  for _, p in ipairs(placed) do drawCard(p.card, view, s, bh, p.x, p.y, p.w, maxH(p.y)) end
end)
