-- The login screen (gamepad pack): hs.LoginScreen stands in for the client's own (ui/dev_screens.cpp login_screen),
-- laid out around what a player does most, the rest a page away. A Hailstone screen, not the original's.
--   Setup           the first start (view.firstStart: no login has gone through yet): the game files, the server
--                   and the account, a step each; Skip setup goes to Main
--   Main            the characters seen on this server's accounts as tiles (A plays one at once: its account, world
--                   and character), the server (LB / RB step through the saved ones and New server, A lists them),
--                   its interface (stepped in place, kept with the server); then, with characters, Log in with
--                   another account (the Account page), else the account itself as on that page. Start logs in, or
--                   asks for the first field missing
--   Account         username and password on the on-screen keys, the saved accounts in a list (its last entry
--                   forgets one, after a question), Remember me (then Save my password), Log in
--   Server settings the server's name, address, port, add-on UCS limit, its own files folder, Save and Delete
--   Find servers    Hailstone's list of servers (view.serverIndex, docs/server-index.md), from the server list and
--                   the setup's server step: A on one adds it (then offers its required add-ons' install cards),
--                   picks it when it is saved already, gives a saved one the list's new address, installs one of
--                   its add-ons (or all of them; the install cards show on this page) or opens its Discord or
--                   website. Search servers (Y) narrows the list on the on-screen keys
--   More (Y)        box sets, game files, renderer, texture and animation packs, character select's
--                   scene, add-ons, Find my cursor, About Hailstone
--                   (What's new, its GitHub page), music and Quit
--   Box sets        the server's box sets (core/box_sets.h): the set played (made, renamed, copied, exported to and
--                   imported from the clipboard, deleted), each character in it on or left out, what it plays, its
--                   tag (four a page), how the windows start, whether this window plays too, one password saved
--                   for the accounts without one; Play. Several at once gives picked entries one edit; Copy
--                   settings copies one character's settings to others (with Undo), as Modern's tabs do
--   Box set playing the launch (hs.BoxLaunch): each window's state; A brings it to the front or starts it again
--   Add-ons         a GitHub link to an add-on (docs/addons.md) and its install card, the store (every add-on of the
--                   add-on index: A on one installs it through its card), then every script and plugin: A on one
--                   lists what can be done with it and what it may do (the server's own: nothing that removes or
--                   stops them). The page follows view.addons.open (hs.LoginSet "addonsOpen").
--   What's new      this release's part of CHANGELOG.md (view.about.notes): A on an entry shows it whole
-- The build and the updater's word on it (view.about) sit in the screen's top left corner. An error says what to do
-- about it under the status (status.kind): the server's settings when no server answered, the password again when
-- the server refused it.
-- B goes back from a page, a list or the keys. A text is typed on the keys or, with a real keyboard, in the box over
-- them (Enter accepts, Escape cancels).
local API = hs.UI
local T = dofile("lib/theme.lua")
local pad = dofile("lib/pad.lua")
local W = dofile("lib/window.lua")
local KF = dofile("lib/keyfield.lua")
local P = dofile("lib/pregame.lua")
local C = T.C

local NAME = "Login"
local WIDTH = 1180
local ROW_H, GAP = 64, 10
local st = {
  page = "main",      -- "setup", "main", "account", "server", "more", "boxset", "boxlaunch", "boxaccount", "addons",
                      -- "notes", "find", "cursor"
  findFrom = nil,     -- Find servers was opened from: "setup" (an Add goes on to the account step) or nil (Main)
  find = { offset = 0 },   -- Find servers' list
  findQuery = "",          -- Find servers' search
  findCache = {},          -- the last search: { servers, query, list }
  -- the box set's New account (not kept); copyFrom: the account whose character's settings the new one gets
  acct = { username = "", password = "", world = "", character = "", copyFrom = nil, copyParts = 64 },
  acctSent = false,   -- New account was asked: back to the set once the status says it was added
  boxSel = {},        -- the box set's entries picked on Several at once, by account (lower case)
  boxNote = nil,      -- the box set page's note (an export copied, an import that found no set)
  -- Copy settings: the account whose character's settings are copied, the parts (core/character_copy.h CopyPart
  -- bits, Modern's 63 first), to "all", "tag" (tag) or "picked"
  copy = { from = nil, parts = 63, to = "all", tag = "" },
  setupStep = 1,      -- the Setup page's step (1 game files, 2 server, 3 account)
  edit = nil,         -- the keys up: { field, title, buf, password, digits, noBlank, back, submit, done }
  pick = nil,         -- a list to choose from: { title, items = { { label, sub, fn, current, disabled } }, back }
  confirm = nil,      -- W.confirm's question
  kb = KF.new(),
  list = { offset = 0 },
  addons = { offset = 0 }, -- the add-ons page's list
  store = { offset = 0 },  -- the add-ons page's store
  notes = { offset = 0 },  -- What's new's list
  note = nil,              -- What's new: the entry shown whole (its index)
  tiles = { offset = 0 },
  h = {},             -- each page's height (design px), measured as it was drawn last
  frame = -10,
}
local F = P.focus()

local function px(n) return T.px(n) end

-- An add-on's name for the player: its title beside the short name, which the actions use ("Auto AA Spend (autoaaspend)").
local function addonName(x)
  if (x.title or "") ~= "" then return x.title .. " (" .. x.name .. ")" end
  return x.name
end

-- An add-on's name with tail (its version, kind) for width px, in the font in use. A long title is cut first (T.fit's
-- "..."), so the short name stays whole after it. shape: how the text is drawn (string.upper for a heading).
local function fitName(x, tail, width, shape)
  shape = shape or function(t) return t end
  local full = addonName(x) .. tail
  if (x.title or "") == "" or ui.CalcTextSize(shape(full)) <= width then return full end
  local rest = " (" .. x.name .. ")" .. tail
  return T.fit(shape(x.title), width - ui.CalcTextSize(shape(rest))) .. shape(rest)
end

-- Whether the box set can show: a saved server with saved accounts.
local function canBox(v)
  return not v.transient and v.selected > 0
end

local function serverName(v)
  if v.transient then return "Test login" end
  local s = v.servers[v.selected]
  return s and s.name or "New server"
end

local function packName(v, id)
  for _, p in ipairs(v.uiPacks) do
    if p.id == id then
      return p.name, p.available == false and ("Unavailable: " .. (p.reason or "")) or p.description, p.available ~= false
    end
  end
  return id, "", false
end

-- Shortens text with "..." from its start (a folder: the end is what tells them apart).
-- The first n (up to #text) whose "..." .. text:sub(n) fits, by halves: a shorter tail is never wider.
local function fitStart(text, w)
  if ui.CalcTextSize(text) <= w then return text end
  local lo, hi = 1, math.max(1, #text)
  while lo < hi do
    local mid = (lo + hi) // 2
    if ui.CalcTextSize("..." .. text:sub(mid)) > w then lo = mid + 1 else hi = mid end
  end
  return "..." .. text:sub(T.charStart(text, lo)) -- (on to a character's start: narrower, so it still fits)
end

-- ---------------------------------------------------------------- the keys
-- Opens the keys for a field. e: field (hs.LoginSet's name, or nil with done), title, text, password, digits,
-- noBlank, capital, back (the item the focus returns to), submit (Enter logs in, as the client's fields do),
-- done(text) (after the field is set), byPad (Start opened it: the keys take the focus).
local function openEdit(e)
  e.buf = e.text or ""
  st.edit = e
  st.kb.shift = e.capital == true
  if e.byPad or P.padDrives() then KF.focus(st.kb) else e.typeFocus = true end
end

local function clean(e, t)
  if e.digits then t = t:gsub("%D", "") end
  if e.noBlank then t = t:gsub("%s", "") end
  local max = e.max or (e.digits and 5 or 64) -- (the client's keyboard keeps 64; a link up to 400)
  if #t > max then t = T.cutBytes(t, max) end
  return t
end

local function closeEdit(accept, enter)
  local e = st.edit
  -- Validate the whole entry. Truncating 10000 or stripping the sign from -10 would raise the send limit.
  if accept and e.field == "addonUcsPerMinute" and (not e.buf:match("^%d+$") or tonumber(e.buf) > 1000) then
    e.title = "Enter 0 to 1000 messages per minute. Use 0 for Off."
    return
  end
  st.edit = nil
  F:want(e.back)
  if not accept then return end
  if e.field == "port" or e.field == "addonUcsPerMinute" then
    local n = tonumber(e.buf)
    if n then API.pregame.LoginSet(e.field, n) end
  elseif e.field then
    API.pregame.LoginSet(e.field, e.buf)
  end
  if e.done then e.done(e.buf) end
  if enter and e.submit then API.pregame.LoginDo("login") end
end

-- The field to fill before the login can go (the client's Start asks for it): host, username, password.
local function missing(v)
  if v.host == "" then
    return { field = "host", title = v.transient and "Server address" or "Address", noBlank = true, back = "##host",
      submit = true }
  end
  if v.username == "" then return { field = "username", title = "Username", back = "##user", submit = true } end
  return { field = "password", title = "Password", password = true, back = "##pass", submit = true }
end

local function drawEdit(x0, y0, x1)
  local e = st.edit
  T.font(24)
  local _, th = ui.CalcTextSize("Ag")
  T.text(x0, y0, e.title, C.dim)
  T.unfont()
  P.at(x0, y0 + th + px(8))
  ui.SetNextItemWidth(x1 - x0)
  if e.typeFocus then
    ui.SetKeyboardFocusHere()
    e.typeFocus = false
  end
  local flags = ui.InputTextFlags.EnterReturnsTrue
  if e.password then flags = flags | ui.InputTextFlags.Password end
  if e.digits then flags = flags | ui.InputTextFlags.CharsDecimal end
  T.font(26)
  local t, enter = ui.InputText("##loginedit", e.buf, (e.max or 64) + 1, flags, { moveToEnd = true })
  T.unfont()
  if t ~= e.buf then e.buf = clean(e, t) end
  P.at(x0, P.y() + px(10))
  local done = KF.draw(st.kb, function() return e.buf end, function(s) e.buf = clean(e, s) end, x0, x1, { keyHeight = 62 })
  if enter then closeEdit(true, true)
  elseif done == "done" or P.press("start") then closeEdit(true, false)
  elseif ui.IsKeyPressed(ui.Key.Escape) then closeEdit(false) end
end

-- ---------------------------------------------------------------- lists
-- addon, when given ({ x = the add-on, tail = its version text }), is the title's add-on: drawn with fitName at the
-- picker's width, so a long title does not hide the short name.
local function openPick(title, items, back, currentLabel, addon)
  st.pick = { title = title, items = items, back = back, currentLabel = currentLabel, addon = addon }
  local cur = 1
  for i, it in ipairs(items) do if it.current then cur = i end end
  local visible = math.min(#items, 8)
  st.list = { offset = math.max(0, math.min(cur - 1, #items - visible)) }
  st.list.focusNext = cur - st.list.offset
end

local function closePick()
  F:want(st.pick.back)
  st.pick = nil
end

local function drawPick(x0, y0, x1)
  local p = st.pick
  T.font(24)
  local _, th = ui.CalcTextSize("Ag")
  T.text(x0, y0, p.addon and fitName(p.addon.x, p.addon.tail, x1 - x0) or p.title, C.dim)
  T.unfont()
  local y = y0 + th + px(10)
  if p.notice then y = y + P.status(p.notice, false, x0, y, x1, p.notice) + px(10) end
  P.at(x0, y)
  local items = p.items
  W.list("pick", st.list, #items, math.min(#items, 8), 72, x1 - x0, function(i, rx0, ry0, rx1, ry1, focused)
    local it = items[i]
    local fa = it.disabled and 0.45 or 1
    local textR = rx1 - px(16)
    if it.current then
      textR = textR - P.pill(rx1 - px(16), (ry0 + ry1) / 2, p.currentLabel or "Selected", C.accent, 1) - px(12)
    end
    if it.sub and it.sub ~= "" then
      local mid = (ry0 + ry1) / 2
      T.textIn(rx0 + px(18), mid - th * 0.95, textR, mid, T.fit(it.label, textR - rx0 - px(18)), C.text, 0, fa)
      T.font(17)
      T.textIn(rx0 + px(18), mid, textR, mid + th * 0.8, fitStart(it.sub, textR - rx0 - px(18)), C.dim, 0, fa)
      T.unfont()
    else
      T.textIn(rx0 + px(18), ry0, textR, ry1, T.fit(it.label, textR - rx0 - px(18)), focused and C.text or C.text, 0, fa)
    end
  end, function(i)
    local it = items[i]
    if it.disabled then return end
    closePick()
    it.fn()
  end)
end

-- ---------------------------------------------------------------- servers
-- The saved servers in turn, then New server (0), and round again.
local function stepServer(v, dir)
  local n = #v.servers
  if v.transient or n == 0 then return end
  local i = (v.selected + dir) % (n + 1)
  if i == 0 then API.pregame.LoginDo("new") else API.pregame.LoginDo("select", i) end
end

local function serverList(v)
  local items = {}
  for i, s in ipairs(v.servers) do
    local where = s.host ~= "" and (s.host .. ":" .. s.port) or "No address yet"
    items[#items + 1] = { label = s.name, sub = where .. "  ·  " .. (packName(v, s.ui)),
      current = v.selected == i, fn = function() API.pregame.LoginDo("select", i) end }
  end
  items[#items + 1] = { label = "New server", sub = "Type its address and port", current = v.selected == 0,
    fn = function()
      API.pregame.LoginDo("new")
      st.page = "server"
      F:want("##name")
    end }
  if v.serverIndex.available then
    items[#items + 1] = { label = "Find a server", sub = "Pick one from Hailstone's list of servers",
      fn = function()
        st.page, st.findFrom = "find", nil
        F:want(nil)
      end }
  end
  return items
end

local function accountList(v)
  local items = {}
  for _, a in ipairs(v.accounts) do
    local sub = a.passwordSaved and "Password saved" or "No saved password"
    if a.character ~= "" then sub = a.character .. "  ·  " .. sub end
    items[#items + 1] = { label = a.username, sub = sub, current = a.username == v.username,
      fn = function() API.pregame.LoginDo("account", a.username) end }
  end
  -- Forget one (Modern's Forget the account): its saved password leaves the system keyring, and it leaves every box
  -- set; the question comes first.
  if #v.accounts > 0 then
    items[#items + 1] = { label = "Forget an account", sub = "Its saved password goes, and it leaves every box set",
      fn = function()
        local forget = {}
        for _, a in ipairs(v.accounts) do
          local name = a.username
          forget[#forget + 1] = { label = name, fn = function()
            st.confirm = { "Forget " .. name .. " on this server?", function()
              API.pregame.LoginDo("forget", name)
              F:want("##user")
            end }
          end }
        end
        openPick("Forget which account?", forget, "##accounts")
      end }
  end
  return items
end

-- ---------------------------------------------------------------- continue as
-- The characters as a row of tiles, three at a time; the D-pad past the last shown one moves the row on.
local TILE_H = 104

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

local function playTile(v, i)
  local q = v.characters[i]
  -- A character its box plays is attached to (the launch's Attach), never logged in here; only one in the world.
  local boxI, boxR = boxRowFor(q)
  if boxI then
    -- (only a display login shows a box: not a window playing a character of its own)
    if API.pregame.BoxLaunch().canAttach and (boxR.state == "inWorld" or boxR.state == "camping") then
      API.pregame.BoxLaunchDo("focus", boxI)
    end
    return
  end
  if q.passwordSaved then
    API.pregame.LoginDo("play", i)
    return
  end
  -- (no saved password: the account goes in the fields, and the password typed now plays the character)
  API.pregame.LoginSet("quick", i)
  openEdit({ title = "Password for " .. q.account, password = true, back = "##tile" .. i,
    byPad = P.padDrives(), done = function(text)
      API.pregame.LoginSet("password", text)
      if text ~= "" then API.pregame.LoginDo("play", i) end
    end })
end

local function drawTiles(v, x0, y, x1)
  local n = #v.characters
  local s = st.tiles
  local shown = math.min(n, 3)
  s.offset = math.max(0, math.min(s.offset, n - shown))
  local gap = px(14)
  local tw = math.min((x1 - x0 - gap * (shown - 1)) / shown, px(420))
  local th = px(TILE_H)
  local moved = false
  for k = 1, shown do
    local i = s.offset + k
    local q = v.characters[i]
    P.at(x0 + (k - 1) * (tw + gap), y)
    local id = "##tile" .. i
    if s.focusNext == k then
      F:want(id)
      s.focusNext = nil
    end
    local clicked, focused, tx0, ty0, tx1, ty1 = P.button(F, id, "", tw, th, { disabled = v.busy })
    if q.last then T.rect(tx0, ty0 + px(14), tx0 + px(5), ty1 - px(14), C.accent, 1, px(3)) end
    local fa = v.busy and 0.45 or 1
    local ix0, ix1 = tx0 + px(20), tx1 - px(16)
    -- the badge: the password to type wins over "Last played"
    local badgeW = 0
    if boxRowFor(q) then badgeW = P.pill(ix1, ty0 + px(26), "Box: attach", C.accent, 1)
    elseif not q.passwordSaved then badgeW = P.pill(ix1, ty0 + px(26), "Needs password", C.endurance, 1)
    elseif q.last then badgeW = P.pill(ix1, ty0 + px(26), "Last played", C.accent, 1) end
    T.font(27)
    local _, nh = ui.CalcTextSize("Ag")
    T.text(ix0, ty0 + px(12), T.fit(q.name, ix1 - ix0 - badgeW - px(10)), C.text, fa)
    T.unfont()
    T.font(19)
    local _, lh = ui.CalcTextSize("Ag")
    local what = q.level > 0 and ("Level " .. q.level .. (q.classes ~= "" and (" " .. q.classes) or "")) or q.classes
    T.text(ix0, ty0 + px(12) + nh + px(2), T.fit(what, ix1 - ix0), C.dim, fa)
    T.unfont()
    T.font(17)
    T.text(ix0, ty0 + px(12) + nh + lh + px(6), T.fit(q.world .. "  ·  " .. q.account, ix1 - ix0), C.faint, fa)
    T.unfont()
    if clicked then playTile(v, i) end
    if focused and not moved and ui.IsWindowFocused(3) and pad.connected() then
      if k == shown and i < n and pad.pressed("right") then
        s.offset, s.focusNext, moved = s.offset + 1, k, true
      elseif k == 1 and i > 1 and pad.pressed("left") then
        s.offset, s.focusNext, moved = s.offset - 1, 1, true
      end
    end
  end
  -- more to either side: an arrow at that end
  local cy = y + th / 2
  if s.offset > 0 then T.triangle("left", x0 - px(14), cy, px(8), C.dim, 1) end
  if s.offset + shown < n then T.triangle("right", x0 + shown * (tw + gap) - gap + px(14), cy, px(8), C.dim, 1) end
  if T.mouseOver(x0, y, x1, y + th) then
    local wheel = ui.GetIO().wheel or 0
    if wheel ~= 0 then s.offset = math.max(0, math.min(n - shown, s.offset - (wheel > 0 and 1 or -1))) end
  end
  return th
end

-- ---------------------------------------------------------------- the interface
-- The UI pack the server is played with, stepped in place on the main page: the screen changes to it at once (the
-- client loads that pack, which may be another than this one), and a saved server keeps it at once.
local function interfaceRow(v, x0, y, w, h)
  P.at(x0, y)
  local pname, pdesc, currentAvailable = packName(v, v.ui)
  local availableCount = 0
  for _, p in ipairs(v.uiPacks) do if p.available ~= false then availableCount = availableCount + 1 end end
  local disabled = v.busy or availableCount == 0 or (availableCount == 1 and currentAvailable)
  local step = P.cycle(F, "##ui", "Interface", pname, w, h, { note = pdesc, disabled = disabled })
  if pdesc ~= "" and ui.IsItemHovered(ui.HoveredFlags.AllowWhenDisabled) then ui.SetTooltip(pdesc) end
  if step then
    local cur = 1
    for i, p in ipairs(v.uiPacks) do if p.id == v.ui then cur = i end end
    for _ = 1, #v.uiPacks do
      cur = (cur - 1 + step) % #v.uiPacks + 1
      local n = v.uiPacks[cur]
      if n.available ~= false then
        if n.id ~= v.ui then API.pregame.LoginSet("ui", n.id) end
        break
      end
    end
  end
end

-- ---------------------------------------------------------------- pages
local function heading(text, x0, y, w)
  P.at(x0, y)
  T.heading(text, w)
  return P.y()
end

-- Lines of dim text (or red, `bad`) wrapped across the page; returns the y under them.
local function lines(text, x0, y, x1, bad, max)
  if not text or text == "" then return y end
  return y + P.status({ text = text, error = bad }, false, x0, y, x1, { lines = max or 3 }) + px(4)
end

-- The game folders to pick from: the one in use, the ones used before, Browse.
local function openGameFolders(v)
  local items = {}
  for i, f in ipairs(v.gameFolders) do
    items[#items + 1] = { label = f.label, sub = f.usable and f.path or (f.path .. "  (not usable now)"),
      current = i == 1, disabled = not f.usable,
      fn = function() if i > 1 then API.pregame.LoginDo("gameFolder", i) end end }
  end
  items[#items + 1] = { label = "Browse...", sub = "Pick another folder containing your game files", fn = function() API.pregame.LoginDo("browse") end }
  openPick("Game files", items, "##game", "In use")
end

-- Log in, or the first field still missing on the keys (as the client's Start does).
local function loginOrAsk(v, byPad)
  if v.busy then return end
  if v.ready then
    API.pregame.LoginDo("login")
  else
    local e = missing(v)
    e.text, e.byPad = v[e.field] or "", byPad
    openEdit(e)
  end
end

-- The updater's news (v.update, docs/updater.md) under Log in: its sentence, then its buttons in one row.
local function updateRow(v, x0, y, x1, w)
  local u = v.update
  y = y + P.status({ text = u.text, error = u.state == "failed" }, false, x0, y, x1)
  local items = {}
  if u.canRestart then items[#items + 1] = { "##updrestart", "Restart now", "updateRestart" } end
  if u.canDownload then
    items[#items + 1] = { "##upddownload", u.state == "failed" and "Try again" or "Download", "updateDownload" }
  end
  if u.hasNotes then items[#items + 1] = { "##updnotes", "Release notes", "updateNotes" } end
  if u.canSkip then items[#items + 1] = { "##updskip", "Skip", "updateSkip" } end
  if #items == 0 then return y end
  local rh, gap = px(ROW_H), px(GAP)
  y = y + gap
  local bw = (w - gap * (#items - 1)) / #items
  P.at(x0, y)
  for i, it in ipairs(items) do
    if i > 1 then ui.SameLine(0, gap) end
    if P.button(F, it[1], it[2], bw, rh) then API.pregame.LoginDo(it[3]) end
  end
  return y + rh
end

-- The picked server's suggested add-ons (v.addons.suggestions, docs/addons.md "Suggested add-ons") under Log in:
-- each one's sentence, then Look at it (the install card on the add-ons page), Not now and Don't ask again.
local function suggestionRows(v, x0, y, x1, w)
  local rh, gap = px(ROW_H), px(GAP)
  for i, sg in ipairs(v.addons.suggestions or {}) do
    y = y + px(14)
    y = y + P.status({ text = sg.text, error = false }, false, x0, y, x1)
    y = y + gap
    local bw = sg.required and w or (w - 2 * gap) / 3
    P.at(x0, y)
    -- Installed but switched off: the switch is the one thing to do, not the install card.
    if (sg.switchOn or "") ~= "" then
      if P.button(F, "##sgswitch" .. i, "Switch it on", bw, rh,
          { primary = true, disabled = v.busy or v.addons.moving }) then
        API.pregame.LoginDo("addonEnabled", sg.switchOn, true)
      end
    elseif P.button(F, "##sglook" .. i, sg.required and "Review required add-on" or "Look at it", bw, rh,
        { primary = true, disabled = v.busy }) then
      API.pregame.LoginDo("addonSuggestLook", sg.source)
    end
    if not sg.required then
      ui.SameLine(0, gap)
      if P.button(F, "##sglater" .. i, "Not now", bw, rh, { disabled = v.busy }) then
        API.pregame.LoginDo("addonSuggestLater", sg.source)
      end
      ui.SameLine(0, gap)
      if P.button(F, "##sgnever" .. i, "Don't ask again", bw, rh, { disabled = v.busy }) then
        API.pregame.LoginDo("addonSuggestNever", sg.source)
      end
    end
    y = y + rh
  end
  return y
end

-- Remember me (the username in the server's accounts; ticking it also saves the password when there is a keyring),
-- then Save my password once it is on. Returns the y under them.
local function rememberRow(v, x0, y, w)
  if v.transient then return y end
  local rh, gap = px(ROW_H), px(GAP)
  local busy = v.busy
  P.at(x0, y)
  local both = v.remember and v.canSavePasswords
  local half = both and (w - gap) / 2 or w
  if P.toggle(F, "##remember", "Remember me", v.remember, half, rh,
        { disabled = busy, note = v.canSavePasswords and "Keep the account in this server's list"
          or "No system keyring: only the username is kept" }) then
    if v.remember then
      API.pregame.LoginSet("savePassword", false)
      API.pregame.LoginSet("remember", false)
    else
      API.pregame.LoginSet("remember", true)
      if v.canSavePasswords then API.pregame.LoginSet("savePassword", true) end
    end
  end
  if both then
    ui.SameLine(0, gap)
    if P.toggle(F, "##savepw", "Save my password", v.savePassword, half, rh,
          { disabled = busy, note = "Kept in the system keyring" }) then
      API.pregame.LoginSet("savePassword", not v.savePassword)
    end
  end
  return y + rh + gap
end

-- The account: username, the saved accounts, password, Remember me, then Log in beside a second button
-- ({ id, label, glyph, fn }). Returns the y under it.
local function accountSection(v, x0, y, x1, w, second)
  local rh, gap = px(ROW_H), px(GAP)
  local busy = v.busy
  y = heading("Account", x0, y, w)
  P.at(x0, y)
  local accounts = not v.transient and #v.accounts > 0
  local aw = accounts and px(250) or 0
  if P.field(F, "##user", "Username", v.username, w - (accounts and aw + gap or 0), rh,
        { placeholder = "Type your username", disabled = busy }) then
    openEdit({ field = "username", title = "Username", text = v.username, back = "##user", submit = true })
  end
  if accounts then
    ui.SameLine(0, gap)
    if P.button(F, "##accounts", "Saved accounts", aw, rh, { disabled = busy }) then
      openPick("Saved accounts", accountList(v), "##user")
    end
  end
  P.at(x0, y + rh + gap)
  local stars = string.rep("*", #v.password)
  if P.field(F, "##pass", "Password", stars, w, rh, { placeholder = "Type your password", disabled = busy }) then
    openEdit({ field = "password", title = "Password", password = true, back = "##pass", submit = true })
  end
  y = rememberRow(v, x0, y + 2 * (rh + gap), w) + px(8)

  -- Log in: greyed until the fields are filled, but A on it then asks for what is missing (as Start does)
  P.at(x0, y)
  local mw = px(300)
  local lh = px(80)
  F:aim("##login")
  T.font(28)
  local clicked, focused = T.button("##login", "Log in", w - mw - gap, lh,
    { primary = v.ready, disabled = busy, glyph = "start", align = 0.5 }, pad)
  T.unfont()
  F:track("##login", focused)
  if clicked and not busy then loginOrAsk(v, P.padDrives()) end
  ui.SameLine(0, gap)
  if P.button(F, second.id, second.label, mw, lh, { glyph = second.glyph, disabled = busy, align = 0.5 }) then
    second.fn()
  end
  return y + lh
end

local function openMore()
  st.page = "more"
  F:want(nil)
end
local MORE = { id = "##more", label = "More options", glyph = "y", fn = openMore }
local function backToMain()
  st.page = "main"
  F:want("##account")
end
local BACK_TO_MAIN = { id = "##back", label = "Back", glyph = "b", fn = backToMain }

local function mainPage(v, x0, y, x1, w)
  local rh, gap = px(ROW_H), px(GAP)
  local busy = v.busy
  local chars = #v.characters > 0
  -- the one-button way in
  if chars then
    y = heading("Continue as", x0, y, w)
    y = y + drawTiles(v, x0, y, x1) + px(18)
  end

  y = heading("Server", x0, y, w)
  if v.transient then
    P.at(x0, y)
    local half = (w - gap) / 2
    if P.field(F, "##host", "Address", v.host, half, rh, { placeholder = "Type the address", disabled = busy, labelW = 130 }) then
      openEdit({ field = "host", title = "Server address", text = v.host, noBlank = true, back = "##host", submit = true })
    end
    ui.SameLine(0, gap)
    if P.field(F, "##port", "Port", tostring(v.port), half, rh, { disabled = busy, labelW = 100 }) then
      openEdit({ field = "port", title = "Port", text = tostring(v.port), digits = true, back = "##port", submit = true })
    end
  else
    local sw = px(250)
    P.at(x0, y)
    local note = v.host ~= "" and (v.host .. ":" .. v.port) or "No address yet"
    if P.field(F, "##server", "Playing on", serverName(v), w - sw - gap, px(76), { chevron = true, note = note, disabled = busy }) then
      openPick("Server", serverList(v), "##server")
    end
    ui.SameLine(0, gap)
    if P.button(F, "##settings", "Server settings", sw, px(76), { disabled = busy }) then
      st.page = "server"
      F:want("##name")
    end
    y = y + px(76) - rh
    y = y + rh + gap
    interfaceRow(v, x0, y, w, px(76))
    y = y + px(76) - rh
  end
  y = y + rh + px(18)

  if chars then
    -- the account form a page away: the tiles are the way in
    P.at(x0, y)
    local mw = px(300)
    if P.button(F, "##account", "Log in with another account", w - mw - gap, px(72), { disabled = busy }) then
      st.page = "account"
      F:want("##user")
    end
    ui.SameLine(0, gap)
    if P.button(F, "##more", "More options", mw, px(72), { glyph = "y", disabled = busy }) then openMore() end
    y = y + px(72)
  else
    y = accountSection(v, x0, y, x1, w, MORE)
  end
  if v.sessionTicketAvailable and not busy then
    P.at(x0, y + gap)
    if P.button(F, "##resume_token", "Sign in with session", w, rh) then API.pregame.LoginDo("resume_token") end
    y = y + gap + rh
  end
  if v.update then y = updateRow(v, x0, y + px(14), x1, w) end
  y = suggestionRows(v, x0, y, x1, w)
  return y
end

local function accountPage(v, x0, y, x1, w)
  return accountSection(v, x0, y, x1, w, BACK_TO_MAIN)
end

-- ---------------------------------------------------------------- setup
-- The first start, a step a page: the game files (the folder picked before this screen), the server (the one
-- eqhost.txt named, when it did) and the account.
local SETUP_STEPS = { "Game files", "Server", "Account" }

local function setupPage(v, x0, y, x1, w)
  local rh, gap = px(ROW_H), px(GAP)
  local busy = v.busy
  local step = st.setupStep
  -- "1 Game files   2 Server   3 Account": done in green, this one in the accent colour
  T.font(22)
  local _, th = ui.CalcTextSize("Ag")
  local x = x0
  for i, name in ipairs(SETUP_STEPS) do
    local text = i .. "  " .. name
    T.text(x, y, text, i < step and C.good or i == step and C.accent or C.faint)
    x = x + ui.CalcTextSize(text) + px(28)
  end
  T.unfont()
  y = y + th + px(16)
  local bw = (w - gap) / 2
  if step == 1 then
    y = heading("Your game files", x0, y, w)
    y = lines("Hailstone reads your game files in place.",
      x0, y, x1) + gap
    P.at(x0, y)
    local cur = v.gameFolders[1]
    local note = v.gameFolderFixed and "Set by --game-dir or EQ_GAME_DIR" or (cur and cur.path) or ""
    if P.field(F, "##game", "Playing with", cur and cur.label or "None found", w, px(76),
          { chevron = not v.gameFolderFixed, note = fitStart(note, w - px(260)), disabled = busy or v.gameFolderFixed }) then
      openGameFolders(v)
    end
    y = y + px(76) + px(22)
    P.at(x0, y)
    if P.button(F, "##setupnext", "Next", w, px(72), { primary = cur ~= nil, disabled = busy or not cur, align = 0.5 }) then
      st.setupStep = 2
      F:want("##host")
    end
    y = y + px(72)
  elseif step == 2 then
    y = heading("Your server", x0, y, w)
    if v.serverIndex.available and #v.serverIndex.servers > 0 then
      P.at(x0, y)
      if P.button(F, "##setupfind", "Pick it from Hailstone's list of servers", w, rh,
            { disabled = busy, align = 0.5, primary = v.host == "" }) then
        st.page, st.findFrom = "find", "setup"
        F:want(nil)
      end
      y = y + rh + gap
      y = lines("Or type its address:", x0, y, x1) + gap
    end
    y = lines(v.host ~= "" and "This server is filled in already. Keep it, or type the login address your server "
      .. "gives on its website, such as login.example.com:5999."
      or "Type the login address your server gives on its website, such as login.example.com:5999.", x0, y, x1) + gap
    P.at(x0, y)
    local pw = px(260)
    if P.field(F, "##host", "Address", v.host, w - pw - gap, rh, { placeholder = "Type the address", disabled = busy }) then
      openEdit({ field = "host", title = "Server address", text = v.host, noBlank = true, back = "##host",
        done = function(text) if text:find(":%d+$") then F:want("##name") end end })
    end
    ui.SameLine(0, gap)
    if P.field(F, "##port", "Port", tostring(v.port), pw, rh, { disabled = busy, labelW = 100 }) then
      openEdit({ field = "port", title = "Port", text = tostring(v.port), digits = true, back = "##port" })
    end
    P.at(x0, y + rh + gap)
    if P.field(F, "##name", "Name", v.name, w, rh, { placeholder = v.host ~= "" and v.host or "Optional",
          disabled = busy }) then
      openEdit({ field = "name", title = "Server name", text = v.name, back = "##name" })
    end
    y = y + 2 * (rh + gap) + px(12)
    P.at(x0, y)
    if P.button(F, "##setupback", "Back", bw, px(72), { glyph = "b", align = 0.5, disabled = busy }) then
      st.setupStep = 1
      F:want("##setupnext")
    end
    ui.SameLine(0, gap)
    if P.button(F, "##setupnext", "Next", bw, px(72), { primary = v.host ~= "", disabled = busy or v.host == "",
          align = 0.5 }) then
      API.pregame.LoginDo("save") -- (a folder for its own files is made with it)
      st.setupStep = 3
      F:want("##user")
    end
    y = y + px(72)
  else
    y = accountSection(v, x0, y, x1, w, { id = "##setupback", label = "Back", glyph = "b", fn = function()
      st.setupStep = 2
      F:want("##host")
    end })
  end
  y = y + px(18)
  P.at(x0, y)
  if P.button(F, "##skipsetup", "Skip setup", w, rh, { disabled = busy, align = 0.5 }) then
    st.page = "main"
    F:want(nil)
  end
  return y + rh
end

local ucsField, ucsToggle = {}, {}
local function serverPage(v, x0, y, x1, w)
  local rh, gap = px(ROW_H), px(GAP)
  local busy = v.busy
  local picked = v.selected > 0
  P.at(x0, y)
  if P.field(F, "##name", "Name", v.name, w, rh, { placeholder = v.host ~= "" and v.host or "Shown in the server list",
        disabled = busy }) then
    openEdit({ field = "name", title = "Server name", text = v.name, back = "##name" })
  end
  P.at(x0, y + rh + gap)
  if P.field(F, "##host", "Address", v.host, w, rh, { placeholder = "Type the address", disabled = busy }) then
    openEdit({ field = "host", title = "Server address", text = v.host, noBlank = true, back = "##host", submit = true })
  end
  P.at(x0, y + 2 * (rh + gap))
  if P.field(F, "##port", "Port", tostring(v.port), w, rh, { disabled = busy }) then
    openEdit({ field = "port", title = "Port", text = tostring(v.port), digits = true, back = "##port", submit = true })
  end
  y = y + 3 * (rh + gap)
  P.at(x0, y)
  local rate, auto = v.addonUcsPerMinute, v.addonUcsDefault
  ucsField.disabled, ucsToggle.disabled = busy, busy
  if auto then
    ucsField.note = v.addonUcsLocked and "The default stays at 3/min."
      or "The default is 3/min. A server add-on can request up to 1000/min."
  elseif rate == 0 then
    ucsField.note = "Add-on messages and automatic channel joins are off."
  elseif rate > 3 then
    ucsField.note = "Your limit is fixed. Exceeding the server limit can disconnect you."
  else
    ucsField.note = "Your limit is fixed. Set 0 to turn off add-on messages."
  end
  if P.field(F, "##addonUcsPerMinute", "Add-on UCS", auto and "Auto" or rate == 0 and "Off" or rate .. " / min",
        w, rh, ucsField) then
    openEdit({ field = "addonUcsPerMinute", title = "Fixed add-on UCS limit per minute (0 for Off, 1000 max)",
      text = tostring(rate), back = "##addonUcsPerMinute" })
  end
  y = y + rh + gap
  P.at(x0, y)
  local half = (w - gap) / 2
  if P.toggle(F, "##addonUcsDefault", "Use default", auto, half, rh, ucsToggle) then
    API.pregame.LoginSet("addonUcsDefault", not auto)
  end
  ui.SameLine(0, gap)
  if P.toggle(F, "##addonUcsLocked", "Do not allow add-ons to override", v.addonUcsLocked, half, rh, ucsToggle) then
    API.pregame.LoginSet("addonUcsLocked", not v.addonUcsLocked)
  end
  y = y + rh + gap
  P.at(x0, y)
  local files = picked and v.assetsDir or "A folder made when the server is saved"
  if P.field(F, "##files", "Server files", picked and fitStart(files, w - px(420)) or files, w, rh,
        { disabled = busy or not picked, note = picked and "A opens the folder: the server's own files go here" or nil }) then
    API.pregame.LoginDo("openAssets")
  end
  y = y + rh + px(22)
  P.at(x0, y)
  local bw = (w - 2 * gap) / 3
  if P.button(F, "##save", "Save", bw, px(72), { primary = v.host ~= "", disabled = busy or v.host == "" }) then
    API.pregame.LoginDo("save")
  end
  ui.SameLine(0, gap)
  if P.button(F, "##delete", "Delete", bw, px(72), { disabled = busy or not picked }) then
    local name = serverName(v)
    st.confirm = { "Delete " .. name .. "? Its folder moves to servers/.deleted/.", function()
      API.pregame.LoginDo("delete")
      st.page = "main"
      F:want("##server")
    end }
  end
  ui.SameLine(0, gap)
  if P.button(F, "##back", "Back", bw, px(72), { glyph = "b", align = 0.5 }) then
    st.page = "main"
    F:want("##settings")
  end
  return y + px(72)
end

-- ---------------------------------------------------------------- find servers
local function noop() end
local offerSection -- (an add-on's install card: with the add-ons page below; Find servers shows it too)

-- Hailstone's list of servers (view.serverIndex, docs/server-index.md).
local function findBack()
  if st.findFrom == "setup" then
    st.page = "setup"
    F:want("##setupfind")
  else
    st.page = "main"
    F:want("##server")
  end
  st.findFrom = nil
end

local function findActions(v, sv)
  local items = {}
  local afterAdd = function()
    if st.findFrom == "setup" then
      st.page, st.setupStep, st.findFrom = "setup", 3, nil
      F:want("##user")
    else
      st.page, st.findFrom = "main", nil
      F:want(nil)
    end
  end
  if not sv.added then
    items[#items + 1] = { label = sv.missingRequired > 0 and "Add and install add-ons" or "Add",
      sub = sv.missingRequired > 0 and "Saved in your servers; its add-ons are offered next, each on its own card"
        or "Saved in your servers", disabled = v.busy,
      fn = function()
        -- (with add-ons to offer, their cards come up on this page first)
        if API.pregame.LoginDo("serverIndexAdd", sv.id) and sv.missingRequired == 0 then afterAdd() end
      end }
  else
    items[#items + 1] = { label = "Pick it", sub = "It is in your servers already", disabled = v.busy,
      fn = function() if API.pregame.LoginDo("serverIndexAdd", sv.id) then afterAdd() end end }
  end
  if sv.moved then
    items[#items + 1] = { label = "Use the new address", sub = sv.host .. ":" .. sv.port .. ": your saved server "
      .. "still uses its old one", disabled = v.busy,
      fn = function() API.pregame.LoginDo("serverIndexMove", sv.id) end }
  end
  local missing = 0
  for _, a in ipairs(sv.addons) do
    if a.state == "missing" then missing = missing + 1 end
  end
  if missing > 1 then
    items[#items + 1] = { label = "Install all its add-ons", sub = "Each one you do not have, required ones first, "
      .. "each on its own install card", disabled = not v.addons.available or v.addons.inspecting,
      fn = function() API.pregame.LoginDo("serverIndexAddonAll", sv.id) end }
  end
  for _, a in ipairs(sv.addons) do
    if a.state == "missing" then
      items[#items + 1] = { label = "Install " .. a.name, sub = (a.required and "Required" or "Recommended")
        .. (a.description ~= "" and (": " .. a.description) or ": its install card says what it asks to do"),
        disabled = not v.addons.available or v.addons.inspecting,
        fn = function() API.pregame.LoginDo("serverIndexAddon", sv.id, a.name) end }
    end
  end
  if sv.discord ~= "" then
    items[#items + 1] = { label = "Open its Discord", sub = sv.discord,
      fn = function() API.pregame.LoginDo("serverIndexOpen", sv.id, "discord") end }
  end
  if sv.website ~= "" then
    items[#items + 1] = { label = "Open its website", sub = sv.website,
      fn = function() API.pregame.LoginDo("serverIndexOpen", sv.id, "web") end }
  end
  items[#items + 1] = { label = sv.description, sub = sv.host .. ":" .. sv.port, disabled = true, fn = noop }
  for _, a in ipairs(sv.addons) do
    local state = a.state == "installed" and "installed" or a.state == "missing" and "not installed"
      or "not in the add-on store"
    items[#items + 1] = { label = (a.required and "Requires " or "Recommends ") .. a.name,
      sub = state .. (a.description ~= "" and ("  ·  " .. a.description) or ""), disabled = true, fn = noop }
  end
  openPick(sv.name, items, "##find")
end

-- The listings whose name, description or address hold every word of the search, in any case; the whole list for
-- an empty search. Kept while the list and the search are the same.
local function findFiltered(servers, query)
  if query == "" then return servers end
  local c = st.findCache
  if c.servers == servers and c.query == query then return c.list end
  local words = {}
  for word in query:lower():gmatch("%S+") do words[#words + 1] = word end
  local list = {}
  for _, sv in ipairs(servers) do
    local hay = (sv.name .. "\n" .. sv.description .. "\n" .. sv.host):lower()
    local all = true
    for _, word in ipairs(words) do
      if not hay:find(word, 1, true) then
        all = false
        break
      end
    end
    if all then list[#list + 1] = sv end
  end
  c.servers, c.query, c.list = servers, query, list
  return list
end

local function findSearch()
  openEdit({ title = "Search servers", text = st.findQuery, back = "##findsearch", max = 64,
    done = function(text)
      st.findQuery = text
      st.find = { offset = 0 }
    end })
end

local function findPage(v, x0, y, x1, w)
  local si = v.serverIndex
  local a = v.addons
  local gap = px(GAP)
  -- (the store's list: each add-on's manifest, which says what it is)
  if a.available and not a.browsed and not a.browsing then API.pregame.LoginDo("addonBrowse") end
  if a.offer or a.inspecting then
    -- A listing's add-on's install card (Install, Install all, Add), on this page: the list is back once it is
    -- answered, or the next one comes up.
    y = y + P.status(a.status, a.inspecting or a.moving, x0, y, x1) + gap
    return offerSection(a, x0, y, x1, w, "##find")
  end
  if a.moving or (a.status.text ~= "" and a.status.error) then
    y = y + P.status(a.status, a.moving, x0, y, x1) + gap
  end
  local list = findFiltered(si.servers, st.findQuery)
  if not si.available then
    y = lines(si.whyOff, x0, y, x1) + gap
  elseif #si.servers == 0 then
    if si.fetching then y = y + P.status({ text = "Fetching the list of servers..." }, true, x0, y, x1) + gap
    else y = lines(si.error ~= "" and si.error or "No servers are listed yet.", x0, y, x1) + gap end
  else
    if si.error ~= "" then y = lines(si.error, x0, y, x1, true) + gap end
    P.at(x0, y)
    local q = st.findQuery
    if P.button(F, "##findsearch", q == "" and "Search servers" or ("Search: " .. q), x1 - x0, px(64),
      { glyph = "y" }) then
      findSearch()
    end
    y = P.y() + gap
    if #list == 0 then y = lines("No server matches the search.", x0, y, x1) + gap end
    P.at(x0, y)
    W.list("find", st.find, #list, math.min(#list, 6), 72, x1 - x0, function(i, rx0, ry0, rx1, ry1, focused)
      local sv = list[i]
      local mid = (ry0 + ry1) / 2
      T.font(22)
      local _, th = ui.CalcTextSize("Ag")
      local tag, col = nil, C.accent
      if sv.moved then tag, col = "Moved", C.bad
      elseif sv.added then tag, col = "Added", C.good
      elseif sv.missingRequired > 0 then tag, col = "Needs an add-on", C.endurance end
      local right = rx1 - px(16)
      if tag then right = right - px(16) - P.pill(rx1 - px(16), mid, tag, col, 1) end
      T.textIn(rx0 + px(18), mid - th, right, mid, T.fit(sv.name, right - rx0 - px(18)), C.text, 0)
      T.unfont()
      T.font(17)
      T.textIn(rx0 + px(18), mid, right, mid + th, T.fit(sv.description, right - rx0 - px(18)), C.dim, 0)
      T.unfont()
    end, function(i) findActions(v, list[i]) end)
    y = P.y() + gap
  end
  y = lines("Listed alphabetically. Server owners can ask to be listed at "
    .. "github.com/projecthailstone/hailstone-server-index.", x0, y, x1) + gap
  P.at(x0, y)
  local bw = (w - gap) / 2
  if P.button(F, "##findrefresh", "Refresh the list", bw, px(64), { disabled = not si.available or si.fetching }) then
    API.pregame.LoginDo("serverIndexRefresh")
  end
  ui.SameLine(0, gap)
  if P.button(F, "##back", "Back", bw, px(64), { glyph = "b", align = 0.5 }) then findBack() end
  return y + px(64)
end

-- What a box set's entry plays: its character (and that one's world), else character select on a world.
local function accountOf(v, name)
  for _, a in ipairs(v.accounts) do if a.username:lower() == name:lower() then return a end end
end

local function boxPlays(v, e)
  if e.character ~= "" then
    local a = accountOf(v, e.username)
    for _, c in ipairs(a and a.characters or {}) do
      if c.name == e.character and c.world == e.world then
        return c.name .. (c.level > 0 and ("  ·  " .. c.level .. " " .. c.classes) or "")
          .. (c.checked == false and "  ·  not checked yet" or ""), c.world
      end
    end
    return e.character, e.world
  end
  return "Character select", e.world ~= "" and e.world or "The world played last"
end

local function boxPlaysList(v, i, e, back)
  local items = {}
  local a = accountOf(v, e.username)
  for _, c in ipairs(a and a.characters or {}) do
    local sub = (c.level > 0 and ("Level " .. c.level .. " " .. c.classes .. "  ·  ") or "") .. c.world
      .. (c.checked == false and "  ·  not checked yet" or "")
    items[#items + 1] = { label = c.name, sub = sub, current = e.character == c.name and e.world == c.world,
      fn = function()
        API.pregame.LoginDo("boxEntrySet", i, "world", c.world)
        API.pregame.LoginDo("boxEntrySet", i, "character", c.name)
      end }
  end
  items[#items + 1] = { label = "Character select", sub = "On the world played last",
    current = e.character == "" and e.world == "",
    fn = function() API.pregame.LoginDo("boxEntrySet", i, "world", "") end }
  for _, wname in ipairs(v.worlds) do
    items[#items + 1] = { label = "Character select", sub = "On " .. wname, current = e.character == "" and e.world == wname,
      fn = function() API.pregame.LoginDo("boxEntrySet", i, "world", wname) end }
  end
  -- the entry itself: its tag (Modern's Tag column), starting minimized or as a box, its place in the set, or out of it
  items[#items + 1] = { label = e.tag ~= "" and ("Tag: " .. e.tag) or "Tag...",
    sub = "Tags pick who settings are copied to, and who Several at once picks", fn = function()
      openEdit({ title = "Tag for " .. e.username .. " (empty: none)", text = e.tag, max = 32, back = back,
        done = function(t) API.pregame.LoginDo("boxEntrySet", i, "tag", t:match("^%s*(.-)%s*$") or "") end })
    end }
  items[#items + 1] = { label = e.minimized and "Start minimized: on" or "Start minimized: off",
    sub = "Its window starts minimized", fn = function()
      API.pregame.LoginDo("boxEntrySet", i, "minimized", not e.minimized)
    end }
  items[#items + 1] = { label = e.headless and "Start as a box: on" or "Start as a box: off",
    sub = "It plays with no window (hailstone_box)", fn = function()
      API.pregame.LoginDo("boxEntrySet", i, "headless", not e.headless)
    end }
  local n = #(v.boxSets[v.boxSet] or { entries = {} }).entries
  if i > 1 then
    items[#items + 1] = { label = "Move up", sub = "Starts before the one above", fn = function()
      API.pregame.LoginDo("boxEntryMove", i, i - 1)
    end }
    items[#items + 1] = { label = "Move to the top", sub = "Starts first", fn = function()
      API.pregame.LoginDo("boxEntryMove", i, 1)
    end }
  end
  if i < n then
    items[#items + 1] = { label = "Move down", sub = "Starts after the one below", fn = function()
      API.pregame.LoginDo("boxEntryMove", i, i + 1)
    end }
  end
  items[#items + 1] = { label = "Take out of the set", sub = "The account and its characters stay", fn = function()
    API.pregame.LoginDo("boxEntryRemove", i)
  end }
  openPick(e.username .. ": what it plays, its place", items, back)
end

-- Background windows' frame rate (the set's backgroundFps), as Modern's choices.
local BG_FPS = { { 0, "Each window's own setting" }, { 30, "30 frames a second" }, { 10, "10 frames a second" },
  { 5, "5 frames a second" }, { -1, "Nothing (only the focused window draws)" } }
local function bgFpsText(set)
  for _, o in ipairs(BG_FPS) do if o[1] == set.backgroundFps then return o[2] end end
  return BG_FPS[1][2]
end

-- The Set field's list: the sets, then New set, for the picked one Rename, Make a copy and Export, Import, and Delete
-- (asked first).
local function boxSetList(v, set)
  local items = {}
  for i, bs in ipairs(v.boxSets) do
    items[#items + 1] = { label = bs.name, sub = #bs.entries .. " characters", current = i == v.boxSet,
      fn = function()
        API.pregame.LoginDo("boxSetPick", i)
        st.boxFirst, st.boxSel = 0, {}
      end }
  end
  items[#items + 1] = { label = "New set...", sub = "Name it on the keys", fn = function()
    openEdit({ title = "The new set's name", text = "", back = "##boxsetpick", done = function(t)
      t = t:match("^%s*(.-)%s*$") or ""
      API.pregame.LoginDo("boxSetNew", t ~= "" and t or "New set")
      st.boxFirst, st.boxSel = 0, {}
    end })
  end }
  if set then
    items[#items + 1] = { label = "Rename " .. set.name .. "...", fn = function()
      openEdit({ title = "The set's name", text = set.name, back = "##boxsetpick", done = function(t)
        t = t:match("^%s*(.-)%s*$") or ""
        if t ~= "" then API.pregame.LoginDo("boxSetRename", t) end
      end })
    end }
    items[#items + 1] = { label = "Make a copy of " .. set.name, fn = function() API.pregame.LoginDo("boxSetDuplicate") end }
    -- Export and import go through the clipboard, as Modern's do (view.boxExport, hs.LoginDo "boxImport")
    items[#items + 1] = { label = "Export " .. set.name, sub = "Copy it to the clipboard, to paste on another "
      .. "computer (no passwords)", fn = function()
        ui.SetClipboardText(v.boxExport)
        st.boxNote = set.name .. " is on the clipboard: Import a set from the clipboard on the other computer."
      end }
  end
  items[#items + 1] = { label = "Import a set from the clipboard", sub = "A set exported on another computer",
    fn = function()
      if API.pregame.LoginDo("boxImport", ui.GetClipboardText() or "") then
        st.boxNote, st.boxFirst, st.boxSel = nil, 0, {}
      else
        st.boxNote = "The clipboard holds no box set (copy one with Export first)."
      end
    end }
  items[#items + 1] = { label = "Import from MQ autologin...", disabled = v.boxLaunching,
    sub = "MacroQuest's profile groups, from its config/login.db", fn = function()
      if API.pregame.LoginDo("boxMqOpen") then
        st.boxNote, st.boxFirst, st.boxSel, st.mqFirst = nil, 0, {}, 0
        F:want("##mqcancel")
      end
    end }
  if set then
    items[#items + 1] = { label = "Delete " .. set.name .. "...", sub = "Asked first", fn = function()
      openPick("Delete the set " .. set.name .. "? Only the set: the accounts, characters and their settings stay.", {
        { label = "Delete", fn = function()
          API.pregame.LoginDo("boxSetDelete")
          st.boxSel = {}
        end },
        { label = "Cancel", fn = noop },
      }, "##boxsetpick")
      st.list.focusNext = 2 -- (on Cancel)
    end }
  end
  return items
end

-- Add an account: the saved accounts not in the set yet (all of them at once first).
local function boxAddList(v, set)
  local missingAccounts = {}
  for _, a in ipairs(v.accounts) do
    local inSet = false
    for _, e in ipairs(set.entries) do if e.username:lower() == a.username:lower() then inSet = true end end
    if not inSet then missingAccounts[#missingAccounts + 1] = a end
  end
  local items = {}
  if #missingAccounts > 1 then
    items[1] = { label = string.format("Add all %d", #missingAccounts), fn = function()
      for _, a in ipairs(missingAccounts) do API.pregame.LoginDo("boxEntryAdd", a.username) end
    end }
  end
  for _, a in ipairs(missingAccounts) do
    items[#items + 1] = { label = a.username, sub = a.character ~= "" and a.character or nil, fn = function()
      API.pregame.LoginDo("boxEntryAdd", a.username)
    end }
  end
  return items
end

-- How the set's windows are spaced as they start, as a few choices (the mouse's screen sets each number).
local SPACING = {
  { "ready", 2, 3, "Wait until ready, 2 at once" }, { "ready", 4, 3, "Wait until ready, 4 at once" },
  { "ready", 8, 2, "Wait until ready, 8 at once" }, { "delay", nil, 3, "Every 3 seconds" },
  { "delay", nil, 10, "Every 10 seconds" }, { "delay", nil, 30, "Every 30 seconds" },
}

local function spacingText(set)
  if set.pacing == "ready" then return string.format("Wait until ready, %d at once", set.maxLoading) end
  return string.format("Every %d second%s", set.delay, set.delay == 1 and "" or "s")
end

local BOX_ROWS = 4
local BOX_STATE = {
  waiting = "Waiting", starting = "Starting", loggingIn = "Logging in", retrying = "Trying again",
  serverSelect = "Picking the world", characterSelect = "Character select", entering = "Entering the world",
  inWorld = "In the world", camping = "Camping", atLogin = "At the login screen", exited = "Closed", crashed = "Crashed",
}

-- The entries picked on Several at once (st.boxSel, by account in lower case, Modern's selection): their indexes.
local function boxSelected(set)
  local out = {}
  for i, e in ipairs(set.entries) do if st.boxSel[e.username:lower()] then out[#out + 1] = i end end
  return out
end
local function boxSelCount(set)
  local n = 0
  for _, e in ipairs(set.entries) do if st.boxSel[e.username:lower()] then n = n + 1 end end
  return n
end

-- The set's tags, sorted.
local function boxTags(set)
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

-- The accounts the set needs a password for: one password, typed on the keys, saved in the keyring for all of them
-- (Modern's "Save for N", hs.LoginDo "boxPasswords"). Returns the y under it.
local function boxPasswords(v, x0, y, x1, w)
  local n = #v.boxMissing
  if n == 0 then return y end
  local gap = px(GAP)
  if not v.canSavePasswords then
    return lines(n .. " account(s) without a saved password, and no system keyring to save one in: log in with "
      .. "each by hand.", x0, y, x1, true) + gap
  end
  local names = table.concat(v.boxMissing, ", ")
  P.at(x0, y)
  if P.field(F, "##boxpass", n == 1 and "1 account without a saved password" or (n .. " accounts without a saved password"),
        "Save one password for " .. (n == 1 and "it" or ("all " .. n)), w, px(ROW_H),
        { labelW = 470, chevron = true, note = names }) then
    local missingNow = {}
    for k, a in ipairs(v.boxMissing) do missingNow[k] = a end
    openEdit({ title = "The password of " .. names .. " (kept in the system keyring)", password = true, max = 128,
      back = "##boxpass", done = function(t)
        if t ~= "" then API.pregame.LoginDo("boxPasswords", t, missingNow) end
      end })
  end
  return y + px(ROW_H) + gap
end

local function boxPage(v, x0, y, x1, w)
  local rh, gap = px(ROW_H), px(GAP)
  local busy = v.busy
  local set = v.boxSets[v.boxSet]
  local launch = API.pregame.BoxLaunch()
  -- the set
  P.at(x0, y)
  if P.field(F, "##boxsetpick", "Set", set and set.name or "None yet", w, rh,
        { chevron = true, labelW = 110, disabled = busy,
          note = #v.boxSets == 0 and "A makes or imports one"
            or "A picks another, or makes, renames, copies, exports, imports or deletes one" }) then
    openPick("Box sets", boxSetList(v, set), "##boxsetpick")
  end
  y = y + rh + gap
  if launch then
    P.at(x0, y)
    if P.field(F, "##boxlaunch", "Playing", string.format("%d of %d in the world", launch.inWorld, #launch.rows), w, rh,
          { chevron = true, labelW = 110, note = launch.set }) then
      st.page = "boxlaunch"
      st.boxLaunchFirst = 0
      F:want("##bl1")
    end
    y = y + rh + gap
  end
  if not set then
    if st.boxNote then y = lines(st.boxNote, x0, y, x1) + gap end
    return y
  end
  -- its entries, BOX_ROWS a page
  local n = #set.entries
  st.boxFirst = math.max(0, math.min(st.boxFirst or 0, math.max(0, n - BOX_ROWS)))
  local fw = px(360)
  for k = 1, math.min(BOX_ROWS, n - st.boxFirst) do
    local i = st.boxFirst + k
    local e = set.entries[i]
    P.at(x0, y)
    local note = not e.passwordSaved and "No saved password" or e.online and "Playing now" or (e.on and "Plays" or "Left out")
    if e.on and e.headless then note = note .. ", as a box"
    elseif e.on and e.minimized then note = note .. ", minimized" end
    if e.tag ~= "" then note = note .. "  ·  " .. e.tag end
    if P.toggle(F, "##box" .. k, e.username, e.on, fw, rh, { disabled = busy, note = note }) then
      API.pregame.LoginDo("boxEntrySet", i, "on", not e.on)
    end
    ui.SameLine(0, gap)
    local what, where = boxPlays(v, e)
    if P.field(F, "##plays" .. k, "Plays", what, w - fw - gap, rh,
          { labelW = 90, chevron = true, note = where, disabled = busy }) then
      boxPlaysList(v, i, e, "##plays" .. k)
    end
    y = y + rh + gap
  end
  if n > BOX_ROWS then
    local bw = (w - gap) / 2
    P.at(x0, y)
    if P.button(F, "##boxprev", "Previous", bw, rh, { disabled = st.boxFirst == 0, align = 0.5 }) then
      st.boxFirst = math.max(0, st.boxFirst - BOX_ROWS)
    end
    ui.SameLine(0, gap)
    if P.button(F, "##boxnext", string.format("Next  (%d-%d of %d)", st.boxFirst + 1, math.min(n, st.boxFirst + BOX_ROWS), n),
          bw, rh, { disabled = st.boxFirst + BOX_ROWS >= n, align = 0.5 }) then
      st.boxFirst = st.boxFirst + BOX_ROWS
    end
    y = y + rh + gap
  end
  P.at(x0, y)
  local addable = boxAddList(v, set)
  local qw = (w - 3 * gap) / 4
  if P.button(F, "##boxadd", "Add an account", qw, rh, { disabled = busy or v.boxLaunching or #addable == 0,
        sub = #addable == 0 and "Every saved one is in" or "A saved account" }) then
    openPick("Add to " .. set.name, addable, "##boxadd")
  end
  ui.SameLine(0, gap)
  if P.button(F, "##boxacctopen", "New account", qw, rh, { disabled = busy or v.boxLaunching or not v.canSavePasswords,
        sub = "Without logging in" }) then
    st.page = "boxaccount"
    st.acctSent = false
    F:want("##acctuser")
  end
  ui.SameLine(0, gap)
  local nsel = boxSelCount(set)
  if P.button(F, "##boxmanyopen", "Several at once", qw, rh, { disabled = busy or n == 0,
        sub = nsel > 0 and (nsel .. " picked") or "Play, tag, take out" }) then
    st.page, st.boxManyFirst = "boxmany", 0
    F:want("##bmpick")
  end
  ui.SameLine(0, gap)
  if P.button(F, "##boxcopyopen", "Copy settings", qw, rh, { disabled = busy or n < 2,
        sub = "One's to others" }) then
    st.page = "boxcopy"
    F:want("##bcfrom")
  end
  y = y + rh + gap
  -- how it starts
  local hw = (w - gap) / 2
  P.at(x0, y)
  if P.field(F, "##boxspacing", "Start", spacingText(set), hw, rh, { chevron = true, labelW = 90, disabled = busy }) then
    local items = {}
    for _, o in ipairs(SPACING) do
      items[#items + 1] = { label = o[4], current = spacingText(set) == o[4], fn = function()
        API.pregame.LoginDo("boxSetOption", "pacing", o[1])
        if o[2] then API.pregame.LoginDo("boxSetOption", "maxLoading", o[2]) end
        API.pregame.LoginDo("boxSetOption", "delay", o[3])
      end }
    end
    openPick("How the windows start", items, "##boxspacing")
  end
  ui.SameLine(0, gap)
  if P.toggle(F, "##boxlauncher", "This window plays too", not set.launcher, hw, rh,
        { disabled = busy, note = set.launcher and "It stays here and starts the others"
            or "It plays the first that is not a box" }) then
    API.pregame.LoginDo("boxSetOption", "launcher", not set.launcher)
  end
  y = y + rh + gap
  -- the background windows' frame rate, and starting a crashed window again
  P.at(x0, y)
  if P.field(F, "##boxbgfps", "Background", bgFpsText(set), hw, rh, { chevron = true, labelW = 140, disabled = busy,
        note = "What a window draws while another has the focus" }) then
    local items = {}
    for _, o in ipairs(BG_FPS) do
      items[#items + 1] = { label = o[2], current = o[1] == (set.backgroundFps or 0), fn = function()
        API.pregame.LoginDo("boxSetOption", "backgroundFps", o[1])
      end }
    end
    openPick("Background windows draw", items, "##boxbgfps")
  end
  ui.SameLine(0, gap)
  if P.toggle(F, "##boxrelaunch", "Start again after a crash", set.relaunch == true, hw, rh,
        { disabled = busy, note = "Three times at most" }) then
    API.pregame.LoginDo("boxSetOption", "relaunch", not set.relaunch)
  end
  y = y + rh + gap
  P.at(x0, y)
  if P.toggle(F, "##boxconsole", "Show a console window for each headless box", set.showConsole == true, w, rh,
        { disabled = busy }) then
    API.pregame.LoginDo("boxSetOption", "showConsole", not set.showConsole)
  end
  y = y + rh + gap
  y = boxPasswords(v, x0, y, x1, w)
  if st.boxNote then y = lines(st.boxNote, x0, y, x1) + gap end
  if v.boxStatus.text ~= "" then y = lines(v.boxStatus.text, x0, y, x1) + gap end
  y = y + px(8)
  P.at(x0, y)
  local label = v.boxLaunching and "A box set is playing" or v.boxCount == 0 and "Tick the characters to play"
    or ("Play " .. set.name .. " (" .. v.boxCount .. ")")
  local bw = (w - gap) / 2
  if P.button(F, "##loginbox", label, w - bw - gap, px(72), { primary = v.boxReady, disabled = busy or not v.boxReady,
        glyph = "start", align = 0.5 }) then
    API.pregame.LoginDo("boxPlay")
  end
  ui.SameLine(0, gap)
  if P.button(F, "##back", "Back", bw, px(72), { glyph = "b", align = 0.5 }) then
    st.page, st.boxNote = "more", nil
    F:want("##boxset")
  end
  return y + px(72)
end

-- The import from MacroQuest's AutoLogin (view.boxMq, hs.LoginDo "boxMq..."), in the Box set page's place while it is
-- open: the file, its master password, then which world each of its servers is and which groups to take, MQ_ROWS a page.
local MQ_ROWS = 5
local function mqCancel()
  API.pregame.LoginDo("boxMqCancel")
  F:want("##boxsetpick")
end
local function mqImport(mq)
  if mq.state ~= "choose" or not mq.ready then return end
  if API.pregame.LoginDo("boxMqImport") then
    st.boxFirst, st.boxSel = 0, {}
    F:want("##boxsetpick")
  end
end

local function mqWorldPick(v, i, sv, back)
  if #v.worlds == 0 then
    openEdit({ title = "World, as the server lists it (empty: left out)", text = sv.world, back = back,
      done = function(t) API.pregame.LoginDo("boxMqWorld", i, t) end })
    return
  end
  local items = { { label = "Not here", sub = "Its characters are left out", current = sv.world == "",
    fn = function() API.pregame.LoginDo("boxMqWorld", i, "") end } }
  for _, wn in ipairs(v.worlds) do
    items[#items + 1] = { label = wn, current = wn == sv.world,
      fn = function() API.pregame.LoginDo("boxMqWorld", i, wn) end }
  end
  openPick("The world here that is " .. (sv.longName ~= "" and sv.longName or sv.name), items, back)
end

local function boxMqPage(v, x0, y, x1, w)
  local rh, gap = px(ROW_H), px(GAP)
  local mq = v.boxMq
  y = heading("Import from MQ autologin", x0, y, w)
  local bw = (w - gap) / 2
  local first, firstReady, firstFn -- the button beside Cancel
  if mq.state == "picking" then
    y = lines("Pick login.db: it is in the config folder of your MacroQuest folder.", x0, y, x1) + gap
  elseif mq.state == "reading" then
    y = lines("Reading login.db...", x0, y, x1) + gap
  elseif mq.state == "failed" then
    y = lines(mq.error, x0, y, x1, true) + gap
    P.at(x0, y)
    if P.field(F, "##mqpath", "File", "", w, rh, { placeholder = "Type the path of config/login.db", labelW = 160 }) then
      openEdit({ title = "The path of MacroQuest's config/login.db", max = 400, back = "##mqcancel", done = function(t)
        if t ~= "" then API.pregame.LoginDo("boxMqOpen", t) end
      end })
    end
    y = y + rh + gap
    first, firstReady, firstFn = "Pick a file", true, function() API.pregame.LoginDo("boxMqOpen") end
  elseif mq.state == "password" then
    y = lines("The passwords in this login.db are encrypted. MacroQuest's master password imports them too.", x0, y, x1)
      + gap
    P.at(x0, y)
    if P.field(F, "##mqmaster", "Master password", "", w, rh, { placeholder = "Type it on the keys", labelW = 240 }) then
      openEdit({ title = "MacroQuest's master password", password = true, max = 256, back = "##mqgo",
        done = function(t) API.pregame.LoginDo("boxMqPassword", t) end })
    end
    y = y + rh + gap
    if mq.error ~= "" then y = lines(mq.error, x0, y, x1, true) + gap end
    first, firstReady, firstFn = "Without passwords", true, function() API.pregame.LoginDo("boxMqSkip") end
  else
    local ns = #mq.servers
    local n = ns + #mq.groups
    st.mqFirst = math.max(0, math.min(st.mqFirst or 0, math.max(0, n - MQ_ROWS)))
    for k = st.mqFirst + 1, math.min(n, st.mqFirst + MQ_ROWS) do
      P.at(x0, y)
      local id = "##mqrow" .. (k - st.mqFirst)
      if k <= ns then
        local sv = mq.servers[k]
        if P.field(F, id, "Server " .. sv.name, sv.world, w, rh,
              { placeholder = "Not here: left out", labelW = 300, chevron = true }) then
          mqWorldPick(v, k, sv, id)
        end
      else
        local g = mq.groups[k - ns]
        local note = g.count == 0 and "No character of it can be imported"
          or g.replaces and ("Replaces " .. g.set) or g.set ~= g.name and ("Becomes " .. g.set) or nil
        if g.count > 0 and #g.leftOut > 0 then
          note = (note and note .. ", " or "") .. #g.leftOut .. " left out"
        end
        if P.toggle(F, id, string.format("%s (%d)", g.name, g.count), g.on and g.count > 0, w, rh,
              { disabled = g.count == 0, note = note }) then
          API.pregame.LoginDo("boxMqGroup", k - ns, not g.on)
        end
      end
      y = y + rh + gap
    end
    if n > MQ_ROWS then
      P.at(x0, y)
      if P.button(F, "##mqprev", "Previous", bw, rh, { disabled = st.mqFirst == 0, align = 0.5 }) then
        st.mqFirst = st.mqFirst - MQ_ROWS
      end
      ui.SameLine(0, gap)
      if P.button(F, "##mqnext", "Next", bw, rh, { disabled = st.mqFirst + MQ_ROWS >= n, align = 0.5 }) then
        st.mqFirst = st.mqFirst + MQ_ROWS
      end
      y = y + rh + gap
    end
    y = lines(mq.passwords and "Passwords go to the system keyring. One you saved in Hailstone yourself is kept."
      or "The accounts are imported without their passwords.", x0, y, x1) + gap
    if mq.error ~= "" then y = lines(mq.error, x0, y, x1, true) + gap end
    first, firstReady, firstFn = "Import", mq.ready, function() mqImport(mq) end
  end
  y = y + px(8)
  P.at(x0, y)
  if first then
    if P.button(F, "##mqgo", first, w - bw - gap, px(72), { primary = mq.state == "choose" and firstReady,
          disabled = not firstReady, glyph = mq.state == "choose" and "start" or nil, align = 0.5 }) then
      firstFn()
    end
    ui.SameLine(0, gap)
  end
  if P.button(F, "##mqcancel", "Cancel", first and bw or w, px(72), { glyph = "b", align = 0.5 }) then mqCancel() end
  return y + px(72)
end

-- What New account copies from another character (core/character_copy.h CopyPart bits).
local ACCT_COPY = { { 64, "Window and frame rate" }, { 63, "Everything (client settings, layout, hot buttons, chat, options, scripts)" } }

-- New account's source character in the set (its index and entry), when one is picked.
local function acctCopySource(set, f)
  if not set or not f.copyFrom then return nil, nil end
  for i, e in ipairs(set.entries) do
    if e.character ~= "" and e.username:lower() == f.copyFrom:lower() then return i, e end
  end
  return nil, nil
end

-- Whether New account's fields can be sent, and sends them (Add to the set, or Start).
local function acctReady(v, set, f)
  local saved = accountOf(v, f.username)
  local from = acctCopySource(set, f)
  return f.username ~= "" and (f.password ~= "" or (saved and saved.passwordSaved) or false)
    and (from == nil or f.character ~= "")
end
local function acctSend(v, set, f)
  if not acctReady(v, set, f) then return end
  local fromIndex = acctCopySource(set, f)
  API.pregame.LoginDo("boxAccountNew", f.username, f.password, f.world, f.character, fromIndex or 0,
    fromIndex and f.copyParts or 0)
  f.password = ""
  st.acctSent = true
end

-- New account (hs.LoginDo "boxAccountNew"): an account and the character it plays added to the set without logging
-- in. The character is assumed to exist; the account's first character select checks it. Settings from: another
-- character's settings copied to the new one, ready for its first login.
local function boxAccountPage(v, x0, y, x1, w)
  local rh, gap = px(ROW_H), px(GAP)
  local f = st.acct
  local set = v.boxSets[v.boxSet]
  if st.acctSent and v.boxStatus.text ~= "" then
    st.acctSent = false
    if not v.boxStatus.error then
      f.username, f.world, f.character, f.copyFrom = "", "", "", nil
      st.page = "boxset"
      F:want("##boxacctopen")
      return y
    end
  end
  y = heading("New account in " .. (set and set.name or "the set"), x0, y, w)
  P.at(x0, y)
  if P.field(F, "##acctuser", "Username", f.username, w, rh, { placeholder = "The account's username", labelW = 160 }) then
    openEdit({ title = "Username", text = f.username, back = "##acctuser", done = function(t) f.username = t end })
  end
  y = y + rh + gap
  local saved = accountOf(v, f.username)
  P.at(x0, y)
  if P.field(F, "##acctpass", "Password", string.rep("*", #f.password), w, rh,
        { placeholder = saved and saved.passwordSaved and "Saved already" or "Kept in the system keyring",
          labelW = 160 }) then
    openEdit({ title = "Password", password = true, back = "##acctpass", done = function(t) f.password = t end })
  end
  y = y + rh + gap
  P.at(x0, y)
  if P.field(F, "##acctworld", "World", f.world, w, rh,
        { placeholder = #v.worlds > 0 and "Pick the character's world" or "As the server lists it", labelW = 160,
          chevron = #v.worlds > 0 }) then
    if #v.worlds > 0 then
      local items = {}
      for _, wn in ipairs(v.worlds) do
        items[#items + 1] = { label = wn, current = wn == f.world, fn = function() f.world = wn end }
      end
      openPick("The character's world", items, "##acctworld")
    else
      openEdit({ title = "World", text = f.world, back = "##acctworld", done = function(t) f.world = t end })
    end
  end
  y = y + rh + gap
  P.at(x0, y)
  if P.field(F, "##acctchar", "Character", f.character, w, rh,
        { placeholder = "Empty: stop at character select", labelW = 160 }) then
    openEdit({ title = "Character", text = f.character, back = "##acctchar", noBlank = true,
      done = function(t) f.character = t end })
  end
  y = y + rh + gap
  local _, from = acctCopySource(set, f)
  local hw = (w - gap) / 2
  P.at(x0, y)
  if P.field(F, "##acctcopy", "Settings from", from and from.character or "", from and hw or w, rh,
        { placeholder = "None copied", labelW = 160, chevron = true }) then
    local items = { { label = "None copied", current = from == nil, fn = function() f.copyFrom = nil end } }
    for _, e in ipairs(set and set.entries or {}) do
      if e.character ~= "" then
        items[#items + 1] = { label = e.character .. "  \194\183  " .. e.username, current = from == e,
          fn = function() f.copyFrom = e.username end }
      end
    end
    openPick("Copy another character's settings to it", items, "##acctcopy")
  end
  if from then
    ui.SameLine(0, gap)
    local what = ACCT_COPY[1][2]
    for _, o in ipairs(ACCT_COPY) do if o[1] == f.copyParts then what = o[2] end end
    if P.field(F, "##acctcopywhat", "Copy", what, hw, rh, { labelW = 90, chevron = true }) then
      local items = {}
      for _, o in ipairs(ACCT_COPY) do
        items[#items + 1] = { label = o[2], current = o[1] == f.copyParts, fn = function() f.copyParts = o[1] end }
      end
      openPick("What to copy", items, "##acctcopywhat")
    end
  end
  y = y + rh + gap
  if from and f.character == "" then y = lines("Name the character to copy settings to it.", x0, y, x1) + gap end
  y = lines("Nothing is checked with the server now: the account's first login checks the character.", x0, y, x1) + gap
  if v.boxStatus.text ~= "" and v.boxStatus.error then y = lines(v.boxStatus.text, x0, y, x1) + gap end
  y = y + px(8)
  local ready = acctReady(v, set, f)
  local bw = (w - gap) / 2
  P.at(x0, y)
  if P.button(F, "##acctadd", "Add to the set", w - bw - gap, px(72), { primary = ready, disabled = not ready,
        glyph = "start", align = 0.5 }) then
    acctSend(v, set, f)
  end
  ui.SameLine(0, gap)
  if P.button(F, "##acctback", "Back", bw, px(72), { glyph = "b", align = 0.5 }) then
    f.password = ""
    st.page = "boxset"
    F:want("##boxacctopen")
  end
  return y + px(72)
end

-- Several at once (Modern's selection on the Characters tab): pick entries (by hand, all, none or a tag), then give
-- them all one edit (hs.LoginDo "boxEntriesSet"): play or leave out, minimized or not, a tag, or out of the set. The
-- picked ones are also Copy settings' "The picked characters".
local MANY_ROWS = 5
local function boxBack(focus)
  st.page = "boxset"
  F:want(focus)
end

local function boxManyPage(v, x0, y, x1, w)
  local rh, gap = px(ROW_H), px(GAP)
  local set = v.boxSets[v.boxSet]
  if not set then
    boxBack("##boxsetpick")
    return y
  end
  local busy = v.busy or v.boxLaunching
  local sel = boxSelected(set)
  P.at(x0, y)
  if P.field(F, "##bmpick", "Pick", #sel == 0 and "None picked" or string.format("%d of %d picked", #sel, #set.entries),
        w, rh, { labelW = 110, chevron = true, note = "A picks all, none or those with a tag; or tick them below" }) then
    local items = {
      { label = "Every character in the set", fn = function()
        for _, e in ipairs(set.entries) do st.boxSel[e.username:lower()] = true end
      end },
      { label = "None", fn = function() st.boxSel = {} end },
    }
    for _, t in ipairs(boxTags(set)) do
      items[#items + 1] = { label = "Those tagged " .. t, sub = "Only them", fn = function()
        st.boxSel = {}
        for _, e in ipairs(set.entries) do if e.tag == t then st.boxSel[e.username:lower()] = true end end
      end }
    end
    openPick("Pick", items, "##bmpick")
  end
  y = y + rh + gap
  -- the entries as ticks, MANY_ROWS a page
  local n = #set.entries
  st.boxManyFirst = math.max(0, math.min(st.boxManyFirst or 0, math.max(0, n - MANY_ROWS)))
  for k = 1, math.min(MANY_ROWS, n - st.boxManyFirst) do
    local i = st.boxManyFirst + k
    local e = set.entries[i]
    local key = e.username:lower()
    local what = boxPlays(v, e)
    local note = e.username .. "  ·  " .. (e.on and "Plays" or "Left out") .. (e.minimized and ", minimized" or "")
      .. (e.tag ~= "" and ("  ·  " .. e.tag) or "")
    P.at(x0, y)
    if P.toggle(F, "##bm" .. k, what, st.boxSel[key] == true, w, rh, { note = note }) then
      st.boxSel[key] = (not st.boxSel[key]) or nil
    end
    y = y + rh + gap
  end
  if n > MANY_ROWS then
    local bw = (w - gap) / 2
    P.at(x0, y)
    if P.button(F, "##bmprev", "Previous", bw, rh, { disabled = st.boxManyFirst == 0, align = 0.5 }) then
      st.boxManyFirst = math.max(0, st.boxManyFirst - MANY_ROWS)
    end
    ui.SameLine(0, gap)
    if P.button(F, "##bmnext", string.format("Next  (%d-%d of %d)", st.boxManyFirst + 1,
          math.min(n, st.boxManyFirst + MANY_ROWS), n), bw, rh,
          { disabled = st.boxManyFirst + MANY_ROWS >= n, align = 0.5 }) then
      st.boxManyFirst = st.boxManyFirst + MANY_ROWS
    end
    y = y + rh + gap
  end
  -- what the picked ones get
  y = heading(#sel == 0 and "Pick some first" or string.format("The %d picked", #sel), x0, y + px(6), w)
  local off = busy or #sel == 0
  local qw = (w - 3 * gap) / 4
  P.at(x0, y)
  if P.button(F, "##bmplay", "Play", qw, rh, { disabled = off, sub = "They log in" }) then
    API.pregame.LoginDo("boxEntriesSet", sel, "on", true)
  end
  ui.SameLine(0, gap)
  if P.button(F, "##bmout", "Leave out", qw, rh, { disabled = off, sub = "Stay, do not log in" }) then
    API.pregame.LoginDo("boxEntriesSet", sel, "on", false)
  end
  ui.SameLine(0, gap)
  if P.button(F, "##bmmin", "Minimized", qw, rh, { disabled = off, sub = "Start minimized" }) then
    API.pregame.LoginDo("boxEntriesSet", sel, "minimized", true)
  end
  ui.SameLine(0, gap)
  if P.button(F, "##bmnomin", "Not minimized", qw, rh, { disabled = off }) then
    API.pregame.LoginDo("boxEntriesSet", sel, "minimized", false)
  end
  y = y + rh + gap
  local tw = (w - 2 * gap) / 3
  P.at(x0, y)
  if P.button(F, "##bmtag", "Tag...", tw, rh, { disabled = off, sub = "On the keys (empty: none)" }) then
    openEdit({ title = "Their tag (empty: none)", text = "", max = 32, back = "##bmtag", done = function(t)
      API.pregame.LoginDo("boxEntriesSet", sel, "tag", t:match("^%s*(.-)%s*$") or "")
    end })
  end
  ui.SameLine(0, gap)
  if P.button(F, "##bmremove", "Take out...", tw, rh, { disabled = off, sub = "Asked first" }) then
    st.confirm = { string.format("Take %d out of %s? The accounts and their characters stay.", #sel, set.name),
      function()
        API.pregame.LoginDo("boxEntriesSet", sel, "remove")
        st.boxSel = {}
        F:want("##bmpick")
      end }
  end
  ui.SameLine(0, gap)
  if P.button(F, "##bmback", "Back", tw, rh, { glyph = "b", align = 0.5 }) then boxBack("##boxmanyopen") end
  y = y + rh + gap
  if v.boxStatus.text ~= "" then y = lines(v.boxStatus.text, x0, y, x1, v.boxStatus.error) end
  return y
end

-- Copy settings (Modern's tab, hs.LoginDo "boxCopy"): one character's settings to others in the set (every other
-- one, those with a tag, or those picked on Several at once), the parts ticked; their files are backed up first and
-- Undo the last copy puts them back ("boxCopyUndo"). Characters playing now and entries with no character are left
-- out. COPY_PARTS: core/character_copy.h CopyPart bits, Modern's words.
local COPY_PARTS = {
  { 1, "Window layout", "Places and sizes, chat windows" },
  { 2, "Hot buttons and socials", "Hot bars, socials, abilities" },
  { 4, "Chat", "Filters and colours" },
  { 8, "Game options", "The Options window's game settings" },
  { 16, "Client settings and keys", "Graphics, sound, mouse and keys" },
  { 32, "Lua scripts' autorun", "Which scripts start by themselves" },
  { 64, "Window and frame rate", "Only those, from the client settings" },
}
local function copyTargets(set, fromIndex)
  local to, playing, unset = {}, 0, 0
  local c = st.copy
  for i, e in ipairs(set.entries) do
    local picked = c.to == "all" or (c.to == "tag" and e.tag == c.tag)
      or (c.to == "picked" and st.boxSel[e.username:lower()])
    if picked and i ~= fromIndex then
      if e.character == "" then unset = unset + 1
      elseif e.online then playing = playing + 1
      else to[#to + 1] = i end
    end
  end
  return to, playing, unset
end

-- What Copy would do now: the set, the source's index and entry, the targets' indexes, and the left-out counts.
local function copyPlan(v)
  local set = v.boxSets[v.boxSet]
  if not set then return nil end
  local fromIndex, from = nil, nil
  for i, e in ipairs(set.entries) do
    if e.character ~= "" and st.copy.from and e.username:lower() == st.copy.from:lower() then fromIndex, from = i, e end
  end
  local to, playing, unset = copyTargets(set, fromIndex)
  return set, fromIndex, from, to, playing, unset
end

-- Copy asks first (Start or the button): the copy replaces the targets' files.
local function boxCopyAsk(v)
  local set, fromIndex, from, to = copyPlan(v)
  if not set or not fromIndex or #to == 0 or st.copy.parts == 0 or v.busy or v.boxLaunching then return end
  local parts = st.copy.parts
  st.confirm = { string.format("Replace the settings of %d character%s with %s's? Their files are backed up first.",
    #to, #to == 1 and "" or "s", from.character), function()
      API.pregame.LoginDo("boxCopy", fromIndex, to, parts)
      F:want("##bcgo")
    end }
end

local function boxCopyPage(v, x0, y, x1, w)
  local rh, gap = px(ROW_H), px(GAP)
  local set = v.boxSets[v.boxSet]
  if not set then
    boxBack("##boxsetpick")
    return y
  end
  local c = st.copy
  y = lines("Copy one character's settings to others in " .. set.name .. ". Their files are backed up first: Undo "
    .. "puts them back. Characters playing now are left out.", x0, y, x1) + gap
  local _, fromIndex, from = copyPlan(v)
  P.at(x0, y)
  if P.field(F, "##bcfrom", "From", from and from.character or "", w, rh,
        { placeholder = "Pick a character", labelW = 110, chevron = true, note = from and from.username or nil }) then
    local items = {}
    for _, e in ipairs(set.entries) do
      if e.character ~= "" then
        items[#items + 1] = { label = e.character, sub = e.username, current = from == e,
          fn = function() c.from = e.username end }
      end
    end
    if #items == 0 then
      items[1] = { label = "No character picked in this set yet", disabled = true, fn = noop }
    end
    openPick("Copy whose settings?", items, "##bcfrom")
  end
  y = y + rh + gap
  local tags = boxTags(set)
  if c.to == "tag" then
    local ok = false
    for _, t in ipairs(tags) do if t == c.tag then ok = true end end
    if not ok then c.to = "all" end
  end
  local nsel = boxSelCount(set)
  local toLabel = c.to == "tag" and ("The characters tagged " .. c.tag)
    or c.to == "picked" and string.format("The picked characters (%d)", nsel) or "Every other character in the set"
  P.at(x0, y)
  if P.field(F, "##bcto", "To", toLabel, w, rh, { labelW = 110, chevron = true }) then
    local items = { { label = "Every other character in the set", current = c.to == "all",
      fn = function() c.to = "all" end } }
    for _, t in ipairs(tags) do
      items[#items + 1] = { label = "The characters tagged " .. t, current = c.to == "tag" and c.tag == t,
        fn = function() c.to, c.tag = "tag", t end }
    end
    items[#items + 1] = { label = string.format("The picked characters (%d)", nsel), sub = "Picked on Several at once",
      current = c.to == "picked", fn = function() c.to = "picked" end }
    openPick("Copy to", items, "##bcto")
  end
  y = y + rh + gap
  -- what: two to a row; Window and frame rate is part of Client settings and keys (on and greyed while that is)
  y = heading("What", x0, y + px(4), w)
  local hw = (w - gap) / 2
  for k, part in ipairs(COPY_PARTS) do
    if k % 2 == 1 then P.at(x0, y) else ui.SameLine(0, gap) end
    local within = part[1] == 64 and (c.parts & 16) ~= 0
    if P.toggle(F, "##bcpart" .. part[1], part[2], within or (c.parts & part[1]) ~= 0, hw, rh,
          { disabled = within, note = within and "In Client settings and keys" or part[3] }) then
      c.parts = (c.parts & part[1]) ~= 0 and (c.parts & ~part[1]) or (c.parts | part[1])
    end
    if k % 2 == 0 or k == #COPY_PARTS then y = y + rh + gap end
  end
  local to, playing, unset = copyTargets(set, fromIndex)
  local note = {}
  if playing > 0 then note[#note + 1] = string.format("%d playing now", playing) end
  if unset > 0 then note[#note + 1] = string.format("%d with no character picked", unset) end
  if #note > 0 then y = lines("Left out: " .. table.concat(note, ", "), x0, y, x1) + gap end
  if v.boxStatus.text ~= "" then y = lines(v.boxStatus.text, x0, y, x1, v.boxStatus.error) + gap end
  local ok = fromIndex ~= nil and #to > 0 and c.parts ~= 0 and not v.boxLaunching and not v.busy
  local undo = v.boxCopyBackup ~= ""
  local n = undo and 3 or 2
  local bw = (w - (n - 1) * gap) / n
  y = y + px(6)
  P.at(x0, y)
  local goLabel = fromIndex and string.format("Copy to %d character%s", #to, #to == 1 and "" or "s") or "Copy"
  if P.button(F, "##bcgo", goLabel, bw, px(72), { primary = ok, disabled = not ok, glyph = "start", align = 0.5 }) then
    boxCopyAsk(v)
  end
  if undo then
    ui.SameLine(0, gap)
    if P.button(F, "##bcundo", "Undo the last copy", bw, px(72), { disabled = v.busy or v.boxLaunching,
          sub = v.boxCopyBackup, align = 0.5 }) then
      API.pregame.LoginDo("boxCopyUndo")
    end
  end
  ui.SameLine(0, gap)
  if P.button(F, "##bcback", "Back", bw, px(72), { glyph = "b", align = 0.5 }) then boxBack("##boxcopyopen") end
  return y + px(72)
end

-- RT's command on a launch row (step 4b): Camp on a box in the world, Enter world on one at character select whose
-- entry names a character; nil when it has none (a window, a box this window does not reach).
local function rowCommand(r)
  if not (r and r.headless and r.running) then return nil end
  if r.state == "inWorld" then return "camp", "Camp" end
  if r.state == "characterSelect" and r.setCharacter ~= "" then return "enter", "Enter world" end
  return nil
end

-- The launch's windows (hs.BoxLaunch): A brings one to the front (attaches to a box), or starts one that ended again;
-- RT camps a box or has it enter the world (rowCommand).
local function boxLaunchPage(v, x0, y, x1, w)
  local rh, gap = px(ROW_H), px(GAP)
  local launch = API.pregame.BoxLaunch()
  if not launch then
    st.page = "boxset"
    F:want("##boxsetpick")
    return y
  end
  local n = #launch.rows
  st.boxLaunchFirst = math.max(0, math.min(st.boxLaunchFirst or 0, math.max(0, n - 6)))
  for k = 1, math.min(6, n - st.boxLaunchFirst) do
    local i = st.boxLaunchFirst + k
    local r = launch.rows[i]
    P.at(x0, y)
    local cmd, cmdLabel = rowCommand(r)
    local note = r.note ~= "" and r.note or nil
    if cmdLabel then note = (note and (note .. "  ·  ") or "") .. "RT: " .. cmdLabel end
    if r.running and r.headless and not r.shown and not launch.canAttach then
      note = (note and (note .. "  ·  ") or "") .. "Attach needs a display login"
    end
    local clicked, focused = P.field(F, "##bl" .. k, r.character ~= "" and r.character or r.username,
      BOX_STATE[r.state] or r.state, w, rh, { labelW = 300, note = note })
    if clicked then
      if r.running and r.headless and not launch.canAttach then
        -- (attaching needs a display login: this window plays a character of its own)
      elseif r.running then API.pregame.BoxLaunchDo("focus", i)
      elseif not r.self then API.pregame.BoxLaunchDo("relaunch", i) end
    end
    if focused and cmd and P.press("rt") then API.pregame.BoxLaunchDo(cmd, i) end
    y = y + rh + gap
  end
  local bw = (w - 3 * gap) / 4
  P.at(x0, y)
  if P.button(F, "##blprev", "Previous", bw, rh, { disabled = st.boxLaunchFirst == 0, align = 0.5 }) then
    st.boxLaunchFirst = math.max(0, st.boxLaunchFirst - 6)
  end
  ui.SameLine(0, gap)
  if P.button(F, "##blnext", "Next", bw, rh, { disabled = st.boxLaunchFirst + 6 >= n, align = 0.5 }) then
    st.boxLaunchFirst = st.boxLaunchFirst + 6
  end
  ui.SameLine(0, gap)
  if P.button(F, "##blstop", "Stop starting", bw, rh, { disabled = not launch.queued, align = 0.5 }) then
    API.pregame.BoxLaunchDo("stop")
  end
  ui.SameLine(0, gap)
  if P.button(F, "##blclose", "Close all", bw, rh, { align = 0.5 }) then
    st.confirm = { "Close every other window? In the world a window camps to the desktop, a box exits.", function()
      API.pregame.BoxLaunchDo("closeAll")
    end }
  end
  y = y + rh + gap
  P.at(x0, y)
  if P.button(F, "##back", "Back", w, px(72), { glyph = "b", align = 0.5 }) then
    st.page = "boxset"
    F:want("##boxlaunch")
  end
  return y + px(72)
end


local function cursorPage(v, x0, y, w)
  local rh, gap = px(ROW_H), px(GAP)
  local enabled = API.settings.Option("find_cursor") == 1
  P.at(x0, y)
  if P.toggle(F, "##find_cursor", "Find my cursor", enabled, w, rh,
        { disabled = v.busy, note = "Use the hotkey to pulse around the cursor." }) then
    API.settings.SetOption("find_cursor", enabled and 0 or 1)
  end
  y = y + rh + gap
  local size = API.settings.Option("cursor_size")
  local disabled = v.busy or not enabled
  P.at(x0, y)
  local step = P.cycle(F, "##cursor_size", "Cursor size", size .. " %", w, rh, { disabled = disabled })
  if step then
    local nextSize = size + step * 25
    API.settings.SetOption("cursor_size", nextSize > 300 and 100 or nextSize < 100 and 300 or nextSize)
  end
  y = y + rh + gap
  P.at(x0, y)
  local outline = API.settings.Option("cursor_outline") == 1
  if P.toggle(F, "##cursor_outline", "High-contrast outline", outline, w, rh, { disabled = disabled }) then
    API.settings.SetOption("cursor_outline", outline and 0 or 1)
  end
  y = y + rh + gap
  if enabled then
    local capture = API.settings.Option("cursor_hotkey_capture")
    P.at(x0, y)
    if capture and capture > 0 then
      local prompt = capture == 2 and "Key unavailable. Try another or press Esc." or "Press a new hotkey. Esc or B cancels."
      local cancel = P.field(F, "##cursor_hotkey_capture", "Cancel hotkey change", prompt, w, rh, { labelW = 250 })
      API.settings.SetOption("cursor_hotkey_capture", (cancel or v.busy) and 0 or 2)
      ui.RedrawIn(0)
    else
      local keys = API.settings.OptionChoices("cursor_hotkey")
      local label = keys and keys[1] or "Ctrl+Shift+L"
      local resetW = px(208)
      if P.field(F, "##cursor_hotkey_capture", capture and "Change hotkey" or "Cursor hotkey", label,
            capture and w - gap - resetW or w, rh, { disabled = v.busy or capture == nil,
            note = "The hotkey takes priority over game bindings." }) then
        API.settings.SetOption("cursor_hotkey_capture", 1)
        ui.RedrawIn(0)
      end
      if capture ~= nil then
        ui.SameLine(0, gap)
        if P.button(F, "##cursor_hotkey_reset", "Reset hotkey", resetW, rh, { disabled = v.busy }) then
          API.settings.SetOption("cursor_hotkey", 0)
        end
      end
    end
    y = y + rh + gap
  end
  P.at(x0, y)
  if P.button(F, "##back", "Back", w, rh, { glyph = "b", align = 0.5 }) then
    st.page = "more"
    F:want("##cursor")
  end
  return y + rh
end

local function morePage(v, x0, y, x1, w)
  local rh, gap = px(ROW_H), px(GAP)
  local busy = v.busy
  if canBox(v) then
    P.at(x0, y)
    local set = v.boxSets[v.boxSet]
    local ticked = set and (set.name .. "  ·  " .. v.boxCount .. " playing") or "None yet"
    if P.field(F, "##boxset", "Box sets", ticked, w, px(76),
          { chevron = true, note = "Characters that play together, each in its own window", disabled = busy }) then
      st.page = "boxset"
      F:want("##boxsetpick")
    end
    y = y + px(76) + gap + px(12)
  end

  -- Share a row so the Back button stays above the pad hints on this fixed-height page.
  local renderer = API.settings.Option("renderer")
  local fileW = renderer ~= nil and (w - gap) / 2 or w
  local labelW = renderer ~= nil and 148 or 210
  y = heading(renderer ~= nil and "Game files and graphics" or "Game files", x0, y, w)
  P.at(x0, y)
  local cur = v.gameFolders[1]
  local label = cur and cur.label or "None found"
  local note = v.gameFolderFixed and "Set by --game-dir or EQ_GAME_DIR" or (cur and cur.path) or ""
  if P.field(F, "##game", "Playing with", label, fileW, px(76), { chevron = not v.gameFolderFixed,
        labelW = labelW, note = fitStart(note, fileW - px(labelW + 50)), disabled = busy or v.gameFolderFixed }) then
    openGameFolders(v)
  end
  if renderer ~= nil then
    local choices = API.settings.OptionChoices("renderer")
    ui.SameLine(0, gap)
    if P.field(F, "##renderer", "Renderer", choices[renderer + 1] or "Not listed", fileW, px(76),
          { labelW = 128, chevron = #choices > 0, note = "Restart Hailstone to apply", disabled = busy or #choices == 0 }) then
      local items = {}
      for i, name in ipairs(choices) do
        items[i] = { label = name, current = i == renderer + 1,
          fn = function() if i ~= renderer + 1 then API.settings.SetOption("renderer", i - 1) end end }
      end
      openPick("Renderer on next start", items, "##renderer", "Chosen")
    end
  end
  y = y + px(76) + gap

  -- the window's mode and size (hs.Option "window_mode" and "resolution"; the Options page's rows too), at once
  local mode = API.settings.Option("window_mode")
  if mode ~= nil then
    local MODES = { "Windowed", "Borderless", "Fullscreen" }
    local SUBS = { "A normal window", "The whole screen at the desktop's resolution", "Exclusive, at the resolution below" }
    local stream = API.settings.Option("streamer_mode")
    local modeW = stream ~= nil and (w - gap) / 2 or w
    P.at(x0, y)
    if P.field(F, "##windowmode", "Display mode", MODES[mode + 1] or "", modeW, px(76),
          { labelW = stream ~= nil and 160 or nil, chevron = true, note = SUBS[mode + 1], disabled = busy }) then
      local items = {}
      for i, name in ipairs(MODES) do
        items[#items + 1] = { label = name, sub = SUBS[i], current = i == mode + 1,
          fn = function() if i ~= mode + 1 then API.settings.SetOption("window_mode", i - 1) end end }
      end
      openPick("Display mode", items, "##windowmode", "Chosen")
    end
    if stream ~= nil then
      ui.SameLine(0, gap)
      if P.field(F, "##streamer_mode", "Streamer mode", stream ~= 0 and "On" or "Off", modeW, px(76),
            { labelW = 176, chevron = true, disabled = busy, note = "Vulkan only" }) then
        openPick("Streamer mode (Vulkan only)", {
          { label = "Off", current = stream == 0, fn = function() API.settings.SetOption("streamer_mode", 0) end },
          { label = "On", current = stream ~= 0, sub = "Use OBS Window Capture for Hailstone Stream Output only.",
            fn = function() API.settings.SetOption("streamer_mode", 1) end },
        }, "##streamer_mode")
        st.pick.notice = { text = "On Windows, select “Window title must match”. Turn off Frame Generation. "
          .. "The output stays black outside the world." }
      end
    end
    y = y + px(76) + gap
    local res = API.settings.Option("resolution")
    if res ~= nil then
      local choices = API.settings.OptionChoices("resolution") or {}
      P.at(x0, y)
      if P.field(F, "##resolution", "Resolution", mode == 1 and "The desktop's" or (choices[res + 1] or "Custom"), w,
            px(76), { chevron = mode ~= 1, note = mode == 1 and "Borderless always uses the desktop's resolution"
              or "The window's size, or the screen mode in fullscreen", disabled = busy or mode == 1 }) then
        local items = {}
        for i, c in ipairs(choices) do
          items[#items + 1] = { label = c, current = i - 1 == res,
            fn = function() if i - 1 ~= res then API.settings.SetOption("resolution", i - 1) end end }
        end
        openPick("Resolution", items, "##resolution", "Chosen")
      end
      y = y + px(76) + gap
    end
  end

  -- the texture pack (hs.Option "texture_pack", display.texture_folder; the Options page's row too): Off, then each
  -- folder of Hailstone's textures/, such as a pack Hailstone Texture Studio built. Read at the next start.
  local pack = API.settings.Option("texture_pack")
  if pack ~= nil then
    st.packAtStart = st.packAtStart or pack
    local choices = API.settings.OptionChoices("texture_pack")
    P.at(x0, y)
    local packNote = pack ~= st.packAtStart and "Used from the next start" or "Replacement textures, from the next start"
    if P.field(F, "##texpack", "Texture pack", choices[pack + 1] or "A folder of its own", w, px(76),
          { chevron = true, note = packNote, disabled = busy }) then
      local items = {}
      for i, name in ipairs(choices) do
        items[#items + 1] = { label = name, sub = i == 1 and "The game's own textures" or nil, current = i == pack + 1,
          fn = function() if i ~= pack + 1 then API.settings.SetOption("texture_pack", i - 1) end end }
      end
      openPick("Texture pack", items, "##texpack", "Chosen")
    end
    y = y + px(76) + gap
  end

  -- the animation pack (hs.Option "animation_pack", display.animation_packs; the Options page's row too): Off, then
  -- each folder of Hailstone's animations/, used as the characters load. Several packs set in hailstone.ini show so.
  local anim = API.settings.Option("animation_pack")
  if anim ~= nil then
    local choices = API.settings.OptionChoices("animation_pack")
    P.at(x0, y)
    if P.field(F, "##animpack", "Animation pack", choices[anim + 1] or "Set in hailstone.ini", w, px(76),
          { chevron = true, note = "Replacement animations for the characters", disabled = busy }) then
      local items = {}
      for i, name in ipairs(choices) do
        items[#items + 1] = { label = name, sub = i == 1 and "The game's own animations" or nil, current = i == anim + 1,
          fn = function() if i ~= anim + 1 then API.settings.SetOption("animation_pack", i - 1) end end }
      end
      openPick("Animation pack", items, "##animpack", "Chosen")
    end
    y = y + px(76) + gap
  end

  -- the scene behind character select (hs.Option "select_scene", display.select_scene; the Options page's row too):
  -- Hailstone's, the original game's, then each scene of Hailstone's select-scenes/
  local scene = API.settings.Option("select_scene")
  if scene ~= nil then
    local choices = API.settings.OptionChoices("select_scene")
    P.at(x0, y)
    if P.field(F, "##selectscene", "Character select scene", choices[scene + 1] or "Missing: Hailstone", w, px(76),
          { chevron = true, note = "More can be installed from Add-ons", disabled = busy }) then
      local items = {}
      for i, name in ipairs(choices) do
        items[#items + 1] = { label = name, sub = i == 2 and "The game's own scene" or nil, current = i == scene + 1,
          fn = function() if i ~= scene + 1 then API.settings.SetOption("select_scene", i - 1) end end }
      end
      openPick("Character select scene", items, "##selectscene", "Chosen")
    end
    y = y + px(76) + gap
  end
  y = y + px(22) - gap

  -- the add-ons (docs/addons.md): a page of their own
  local installed = 0
  for _, r in ipairs(v.addons.rows) do if r.group == "installed" then installed = installed + 1 end end
  local cursor = API.settings.Option("find_cursor")
  local half = (w - gap) / 2
  P.at(x0, y)
  if P.field(F, "##addons", "Add-ons", installed == 1 and "1 installed" or (installed .. " installed"),
        cursor ~= nil and half or w, px(76), { labelW = 128, chevron = true,
        note = "Find and install extra windows and features", disabled = busy }) then
    API.pregame.LoginSet("addonsOpen", true)
    F:want("##addonlink")
  end
  if cursor ~= nil then
    ui.SameLine(0, gap)
    local keys = cursor == 1 and API.settings.OptionChoices("cursor_hotkey")
    if P.field(F, "##cursor", "Find my cursor", cursor == 1 and "On" or "Off", half, px(76),
          { chevron = true, note = keys and keys[1] or "Size, outline and hotkey", disabled = busy }) then
      st.page = "cursor"
      F:want("##find_cursor")
    end
  end
  y = y + px(76) + gap

  -- About Hailstone (view.about, docs/updater.md): What's new and its GitHub page
  local about = v.about
  P.at(x0, y)
  if P.field(F, "##about", "Hailstone", about.version, w, px(76), { chevron = true, note = about.text }) then
    local items = {
      { label = "What's new", sub = "What changed in this version", disabled = #about.notes == 0,
        fn = function()
          st.page, st.note = "notes", nil
          st.notes.offset, st.notes.focusNext = 0, 1
        end },
    }
    if about.page ~= "" then
      items[#items + 1] = { label = "Open Hailstone's GitHub page", sub = about.page,
        fn = function() API.pregame.LoginDo("openProject") end }
    end
    if about.build ~= "" then items[#items + 1] = { label = "This build: " .. about.build, disabled = true, fn = noop } end
    openPick("Hailstone " .. about.version, items, "##about")
  end
  y = y + px(76) + gap

  P.at(x0, y)
  if P.toggle(F, "##music", "Music", v.music, half, rh, { disabled = busy, note = "On the login and character screens" }) then
    API.pregame.LoginSet("music", not v.music)
  end
  ui.SameLine(0, gap)
  if P.button(F, "##quit", "Quit Hailstone", half, rh) then API.pregame.LoginDo("quit") end
  y = y + rh + gap
  P.at(x0, y)
  if P.button(F, "##back", "Back", w, px(64), { glyph = "b", align = 0.5 }) then
    st.page = "main"
    F:want("##more")
  end
  return y + px(64)
end

-- ---------------------------------------------------------------- add-ons

local function addonPendingNotice(v, x0, y, x1, w)
  local gap, pad, h = px(GAP), px(12), px(104)
  T.panel(x0, y, x1, y + h, 1, px(10), C.raised)
  T.font(19)
  T.textIn(x0 + pad, y, x1 - pad, y + px(40), T.fit(v.addons.pendingNotice, w - 2 * pad), C.text, 0)
  T.unfont()
  P.at(x0 + pad, y + px(40))
  local bw = (w - 2 * pad - gap) / 2
  if P.button(F, "##addonpendingreview", "Review add-ons", bw, px(52), { primary = true, disabled = v.busy }) then
    if API.pregame.LoginDo("addonReviewPending") then
      local rows = v.addons.rows
      for i, r in ipairs(rows) do
        if (r.removalReason ~= "" and not r.removalKept) or (r.canUpdate and r.newVersion ~= "") then
          st.addons.offset = math.max(0, math.min(i - 1, #rows - 3))
          st.addons.focusNext = i - st.addons.offset
          break
        end
      end
    end
  end
  ui.SameLine(0, gap)
  if P.button(F, "##addonpendingdismiss", "Dismiss", bw, px(52)) then API.pregame.LoginDo("addonDismissPending") end
  return y + h + gap
end

-- What can be done with a row, and what it may do (greyed out, for reading).
local function addonActions(r, back)
  local items = {}
  local key = r.group == "manual" and ("manual:" .. r.kind .. ":" .. r.name) or r.name
  local removal = r.removalReason ~= ""
  local remove = {
    label = removal and "Remove add-on" or "Remove",
    sub = "Its own files go; yours in its folder stay",
    disabled = not r.canRemove,
    fn = function()
      st.confirm = { "Remove " .. r.name .. "? Its own files go; yours in its folder stay.", function()
        API.pregame.LoginDo("addonRemove", r.name, #(r.cfgFiles or {}) > 0)
      end }
    end,
  }
  -- (Remove takes the InGame.cfg lines Hailstone added for it out too; the second one leaves them)
  local keepLines
  if #(r.cfgFiles or {}) > 0 then
    local files = table.concat(r.cfgFiles, ", ")
    remove.sub = "Its own files go, and its line in " .. files
    keepLines = { label = "Remove, but keep its InGame.cfg line", sub = "It stays in " .. files,
      disabled = not r.canRemove, fn = function()
        st.confirm = { "Remove " .. r.name .. "? Its line stays in " .. files .. ".", function()
          API.pregame.LoginDo("addonRemove", r.name, false)
        end, wrap = true }
      end }
  end
  if removal then
    if not r.removalKept then
      items[#items + 1] = { label = "Keep add-on", disabled = not r.canRemove,
        fn = function() API.pregame.LoginDo("addonKeep", r.name) end }
    end
    items[#items + 1] = remove
    if keepLines then items[#items + 1] = keepLines end
  end
  if r.group == "manual" and r.canRemove then
    items[#items + 1] = { label = "Remove", sub = "It is deleted for good",
      fn = function()
        st.confirm = { "Remove " .. r.name .. "? " .. r.removeWarning, function()
          API.pregame.LoginDo("addonRemove", key)
        end, "Delete", wrap = true }
      end }
  end
  if r.canStart then
    items[#items + 1] = { label = "Start", sub = "It opens a window of its own", fn = function() API.pregame.LoginDo("addonStart", r.name) end }
  end
  if r.switchable then
    local sub = r.managed and (r.kind == "hosted" and "Its plugin may load it when enabled and allowed by this server"
      or "Runs automatically when enabled and allowed by this server")
      or "Not loaded while disabled"
    if r.requiredHere then sub = "The server you picked requires this add-on. " .. sub end
    items[#items + 1] = { label = r.enabled and "Disable add-on" or "Enable add-on", sub = sub,
      fn = function() API.pregame.LoginDo("addonEnabled", key, not r.enabled) end }
  end
  if r.group == "installed" then
    if r.canUpdate then
      local what = r.state == "approval" and "Approve and update" or r.state == "modified" and "Update anyway"
        or r.state == "failed" and "Try again" or "Update"
      items[#items + 1] = { label = what, sub = r.stateText, fn = function() API.pregame.LoginDo("addonUpdate", r.name) end }
    end
    items[#items + 1] = { label = r.autoUpdate and "Stop updating by itself" or "Update by itself",
      sub = "Newer versions that ask for nothing more install at start",
      fn = function() API.pregame.LoginDo("addonAuto", r.name, not r.autoUpdate) end }
    if r.page ~= "" then
      items[#items + 1] = { label = "Open its repository", sub = r.page, fn = function() API.pregame.LoginDo("addonPage", r.name) end }
    end
    if #(r.cfgLines or {}) > 0 then
      items[#items + 1] = { label = "Add to InGame.cfg...", sub = table.concat(r.cfgLines, ", "),
        fn = function() API.pregame.LoginDo("addonCfgAsk", r.name) end }
    end
    if not removal then
      items[#items + 1] = remove
      if keepLines then items[#items + 1] = keepLines end
    end
  end
  -- the server's compiled plugin: the player's word on it (docs/plugins.md "The server's compiled plugins ask first")
  if r.consent == "allowed" then
    items[#items + 1] = { label = "Don't allow it any more", sub = "It stops running on this server",
      fn = function() API.pregame.LoginDo("addonRevoke", r.name) end }
  elseif r.consent == "denied" then
    items[#items + 1] = { label = "Ask me again", sub = "Your next visit asks whether it may run",
      fn = function() API.pregame.LoginDo("addonAskAgain", r.name) end }
  end
  if r.folder ~= "" then
    items[#items + 1] = { label = "Open its folder", sub = r.folder, fn = function() API.pregame.LoginDo("addonFolder", r.name) end }
  end
  if r.note ~= "" then items[#items + 1] = { label = r.note, disabled = true, fn = noop } end
  for _, c in ipairs(r.caps) do items[#items + 1] = { label = "May " .. c, disabled = true, fn = noop } end
  for _, c in ipairs(r.newCaps) do
    items[#items + 1] = { label = "The new version also asks to " .. c, disabled = true, fn = noop }
  end
  local ver = r.version ~= "" and (" " .. r.version) or ""
  openPick(addonName(r) .. ver, items, back, nil, { x = r, tail = ver })
  if removal then
    st.pick.notice = { text = (r.removalKept and "Kept installed. Removal requested by " or "Removal requested by ")
      .. r.source .. ". " .. r.removalReason, lines = 5 }
  end
end

-- The question about an add-on's InGame.cfg lines (view.addons.cfgAsk, docs/addons.md "InGame.cfg lines"): the places
-- they can go as a list, the lines above it. B puts it away until the next start.
local function openCfgAsk(q)
  local lines = table.concat(q.lines, ", ")
  local items = {}
  for _, p in ipairs(q.places) do
    local add = function() API.pregame.LoginDo("addonCfgAdd", p.key, q.serial) end
    items[#items + 1] = { label = p.label, sub = p.note ~= "" and p.note or p.file, disabled = p.has,
      fn = p.note == "" and add or function()
        st.confirm = { "Add " .. lines .. " to " .. p.file .. "? " .. p.note, add, "Add it", wrap = true }
      end }
  end
  items[#items + 1] = { label = "Don't add it", sub = "You are not asked again; its row in Add-ons can add it later",
    fn = function() API.pregame.LoginDo("addonCfgNo", q.serial) end }
  openPick("Add to InGame.cfg?", items, F.last)
  local text = q.name .. " asks to add this to InGame.cfg, whose commands run as if you typed them each time a "
    .. "character enters the world: " .. lines
  if #q.replaces > 0 then text = text .. "  (it replaces " .. table.concat(q.replaces, ", ") .. ")" end
  st.pick.notice = { text = text, lines = 30, plain = true } -- (the player approves these commands: all of them shown)
end

-- An add-on's install card (view.addons.offer): the add-ons page's, and Find servers' for a listing's add-ons.
-- back: the item the focus goes to once it is answered. Returns the y under it.
function offerSection(a, x0, y, x1, w, back)
  local gap = px(GAP)
  local o = a.offer
  if o then
    T.font(18) -- the heading's font (T.heading), for the fit
    local head = fitName(o, " " .. o.version, w, string.upper)
    T.unfont()
    y = heading(head, x0, y, w)
    y = lines("A " .. (o.autoload and "managed add-on" or o.kind) .. (o.author ~= "" and (" by " .. o.author) or "") .. ", from " .. o.source
      .. (o.installedVersion ~= "" and ("  ·  installed now: " .. o.installedVersion) or ""), x0, y, x1)
    y = lines(o.description, x0, y, x1)
    if o.autoload then y = lines("Starts automatically when enabled. Manage it from My add-ons.", x0, y, x1) end
    if (o.neededBy or "") ~= "" and o.neededByServer then
      y = lines(o.neededBy .. " requires it to play there.", x0, y, x1)
    elseif (o.neededBy or "") ~= "" then
      y = lines(o.neededBy .. " names it: install it only if you want it too.", x0, y, x1)
    end
    if o.kind ~= "tool" and o.kind ~= "upscaler" and o.kind ~= "ui" then
      y = lines("It asks to: " .. table.concat(o.caps, "; ") .. ".", x0, y, x1, false, 4)
    end
    if o.needs and #o.needs > 0 then y = lines(table.concat(o.needs, " "), x0, y, x1, false, 4) end
    y = lines(o.key ~= "" and ("Signed with key " .. o.key .. ": later versions must carry it.")
      or "Not signed: later versions come from whoever controls the repository.", x0, y, x1)
    if o.kind == "ui" then
      y = lines("Full client interface access", x0, y, x1, true, 3)
      y = lines("A UI pack can call host interface, account and game actions. Install only interfaces you trust.", x0, y, x1, false, 4)
    elseif o.kind == "plugin" then
      y = lines("A plugin is a program: these permissions limit what it does through Hailstone, not what it can do "
        .. "on your computer. Install only plugins you trust.", x0, y, x1, true)
    elseif o.kind == "hosted" then
      y = lines("A hosted add-on is code its host plugin runs: it does what that plugin may do through Hailstone, "
        .. "and can do anything on your computer the plugin can. Install only add-ons you trust.", x0, y, x1, true)
    elseif o.kind == "tool" then
      y = lines("A tool is a program of its own: it runs on your computer with your rights, outside Hailstone, which "
        .. "starts it when you ask. Install only tools you trust.", x0, y, x1, true)
    elseif o.kind == "upscaler" then
      y = lines("An upscaler runs inside Hailstone with your rights: it sees only the frames it upscales through "
        .. "Hailstone, but it is a program and can do anything on your computer. Install only upscalers you trust. "
        .. "Pick it under Options, Graphics, Upscaler; it starts the next time the game does.", x0, y, x1, true)
    elseif o.kind == "animation" then
      y = lines("An animation pack is clips, not code. Pick it in Options, as the animation pack.", x0, y, x1)
    elseif o.kind == "scene" then
      y = lines("A scene is models and textures, not code. Pick it in Options, as the character select scene.", x0, y, x1)
    end
    if (o.bundled or "") ~= "" then y = lines(o.bundled, x0, y, x1, false) end
    if o.older then
      y = lines("This is an older version than the one installed (" .. o.installedVersion .. "): installing it goes "
        .. "back to " .. o.version .. ".", x0, y, x1, true)
    end
    if #(o.newCaps or {}) > 0 then
      y = lines("New since the version you have: " .. table.concat(o.newCaps, "; ") .. ".", x0, y, x1, true, 4)
    end
    if #(o.modified or {}) > 0 then
      y = lines("You changed " .. #o.modified .. " of its files: installing replaces them.", x0, y, x1, true)
    end
    y = lines(o.blocked, x0, y, x1, true)
    P.at(x0, y)
    local bw = (w - 2 * gap) / 3
    local label = o.hostFirst ~= "" and ("Install " .. o.hostFirst .. " first")
      or o.older and "Install the older version"
      or (o.installedVersion == "" and "Install" or "Install this version")
    if P.button(F, "##addoninstall", label, bw, px(64),
          { primary = o.blocked == "", disabled = o.blocked ~= "" }) then
      API.pregame.LoginDo("addonInstall", o.older and "older" or nil)
      F:want(back)
    end
    ui.SameLine(0, gap)
    if P.button(F, "##addoncancel", "Cancel", bw, px(64)) then API.pregame.LoginDo("addonCancel") end
    ui.SameLine(0, gap)
    if P.button(F, "##addonpage", "Repository", bw, px(64)) then API.pregame.LoginDo("addonPage") end
    y = y + px(64) + gap
  end
  return y
end

local function addonsPage(v, x0, y, x1, w)
  local a = v.addons
  local rh, gap = px(ROW_H), px(GAP)
  if a.available then
    P.at(x0, y)
    if P.field(F, "##addonlink", "GitHub link", a.link, w, rh,
          { placeholder = "https://github.com/owner/repo", disabled = a.inspecting }) then
      openEdit({ field = "addonLink", title = "GitHub link to an add-on", text = a.link, noBlank = true, max = 400,
        back = "##addonlink", byPad = P.padDrives(),
        done = function(text) if text ~= "" then API.pregame.LoginDo("addonInspect") end end })
    end
    y = y + rh + gap
  else
    y = lines(a.whyOff, x0, y, x1) + gap
  end
  if a.inspecting or a.moving or a.status.text ~= "" then y = y + P.status(a.status, a.inspecting or a.moving, x0, y, x1) + gap end

  y = offerSection(a, x0, y, x1, w, "##addonlink")

  -- the store (view.addons.store, docs/addons.md "Finding add-ons")
  y = heading("Find add-ons", x0, y, w)
  if a.available and not a.browsed and not a.browsing then API.pregame.LoginDo("addonBrowse") end
  local store = a.store
  if a.browsing then
    y = y + P.status({ text = "Finding add-ons..." }, true, x0, y, x1) + gap
  elseif #store == 0 then
    y = lines(a.available and (a.storeError ~= "" and a.storeError or "No add-ons are listed yet.") or a.whyOff,
      x0, y, x1) + gap
  else
    P.at(x0, y)
    W.list("store", st.store, #store, math.min(#store, 3), 72, x1 - x0, function(i, rx0, ry0, rx1, ry1, focused)
      local it = store[i]
      local mid = (ry0 + ry1) / 2
      T.font(22)
      local _, th = ui.CalcTextSize("Ag")
      local tag, col = "Install", C.accent
      if it.state == "update" then tag = "Update"
      elseif it.state == "installed" then tag, col = "Installed", C.good
      elseif it.state == "manual" then tag, col = "In your folders", C.dim
      elseif it.state == "unavailable" then tag, col = "Not available", C.bad end
      local pw = P.pill(rx1 - px(16), mid, tag, col, 1)
      local right = rx1 - px(32) - pw
      local tail = (it.version ~= "" and ("  " .. it.version) or "") .. (it.kind ~= "" and ("  ·  " .. it.kind) or "")
      local name = fitName(it, tail, right - rx0 - px(18))
      T.textIn(rx0 + px(18), mid - th, right, mid, T.fit(name, right - rx0 - px(18)), C.text, 0)
      T.unfont()
      T.font(17)
      local sub = it.state == "unavailable" and it.problem or it.description
      if it.worlds ~= "" then sub = "For " .. it.worlds .. (sub ~= "" and ("  ·  " .. sub) or "") end
      T.textIn(rx0 + px(18), mid, right, mid + th, T.fit(sub, right - rx0 - px(18)),
        it.state == "unavailable" and C.bad or C.dim, 0)
      T.unfont()
    end, function(i)
      local it = store[i]
      local items = {}
      if it.state == "install" or it.state == "update" then
        items[#items + 1] = { label = it.state == "install" and "Install" or ("Update to " .. it.version),
          sub = "What it is and what it asks to do: nothing is installed yet", disabled = a.inspecting,
          fn = function() API.pregame.LoginDo("addonStoreLook", it.source) end }
      end
      if it.description ~= "" then items[#items + 1] = { label = it.description, disabled = true, fn = noop } end
      for _, cap in ipairs(it.strongCaps) do
        items[#items + 1] = { label = "Reaches past its own work: " .. cap, disabled = true, fn = noop }
      end
      for _, need in ipairs(it.needs) do items[#items + 1] = { label = need, disabled = true, fn = noop } end
      if it.worlds ~= "" then items[#items + 1] = { label = "Made for " .. it.worlds, disabled = true, fn = noop } end
      if it.notes ~= "" then
        items[#items + 1] = { label = "Release notes", sub = "Opens the add-on's notes in the browser",
          fn = function() API.pregame.LoginDo("addonNotes", it.source) end }
      end
      if it.author ~= "" then items[#items + 1] = { label = "By " .. it.author, disabled = true, fn = noop } end
      if it.installedVersion ~= "" then
        items[#items + 1] = { label = "You have " .. it.installedVersion, disabled = true, fn = noop }
      end
      if it.problem ~= "" then items[#items + 1] = { label = it.problem, disabled = true, fn = noop } end
      local ver = it.version ~= "" and (" " .. it.version) or ""
      openPick(addonName(it) .. ver, items, "##store", nil, { x = it, tail = ver })
    end)
    y = P.y() + gap
  end

  y = heading("Your scripts and plugins", x0, y, w)
  local rows = a.rows
  if #rows == 0 then
    y = lines("None yet.", x0, y, x1)
  else
    P.at(x0, y)
    local group = { installed = "Installed", manual = "In your folders",
      server = a.server ~= "" and ("From " .. a.server) or "From this server" }
    W.list("addons", st.addons, #rows, math.min(#rows, 3), 72, x1 - x0, function(i, rx0, ry0, rx1, ry1, focused)
      local r = rows[i]
      local mid = (ry0 + ry1) / 2
      T.font(22)
      local _, th = ui.CalcTextSize("Ag")
      local pw = P.pill(rx1 - px(16), mid, group[r.group] or r.group, r.group == "server" and C.endurance or C.accent, 1)
      local right = rx1 - px(32) - pw
      local tail = (r.version ~= "" and ("  " .. r.version) or "") .. "  ·  "
        .. ((r.managed and r.kind ~= "hosted") and "add-on" or r.kind)
      T.textIn(rx0 + px(18), mid - th, right, mid, T.fit(fitName(r, tail, right - rx0 - px(18)), right - rx0 - px(18)),
        C.text, 0)
      T.unfont()
      T.font(17)
      local sub = r.removalReason ~= "" and not r.removalKept and "Removal requested"
        or r.stateText ~= "" and r.stateText or r.note ~= "" and r.note or r.description
      local bad = r.state == "failed" or r.state == "blocked"
      T.textIn(rx0 + px(18), mid, right, mid + th, T.fit(sub, right - rx0 - px(18)), bad and C.bad or C.dim, 0)
      T.unfont()
    end, function(i) addonActions(rows[i], "##addonrows") end)
    y = P.y() + gap
  end

  P.at(x0, y)
  local bw = (w - 2 * gap) / 3
  if P.button(F, "##addoncheck", "Check for updates", bw, px(64), { disabled = not a.available }) then
    API.pregame.LoginDo("addonCheck")
  end
  ui.SameLine(0, gap)
  if P.button(F, "##addonrefresh", "Refresh the list", bw, px(64), { disabled = not a.available or a.browsing }) then
    API.pregame.LoginDo("addonBrowse", true)
  end
  ui.SameLine(0, gap)
  if P.button(F, "##back", "Back", bw, px(64), { glyph = "b", align = 0.5 }) then
    API.pregame.LoginSet("addonsOpen", false)
    F:want("##addons")
  end
  return y + px(64)
end

-- ---------------------------------------------------------------- what's new
-- This release's part of CHANGELOG.md (view.about.notes): its entries, each on a row; A shows one whole.
local function notesPage(v, x0, y, x1, w)
  local notes = v.about.notes
  local gap = px(GAP)
  if st.note and notes[st.note] then
    y = lines(notes[st.note], x0, y, x1, false, 16) + gap
    P.at(x0, y)
    if P.button(F, "##noteback", "Back to the list", w, px(64), { glyph = "b", align = 0.5 }) then
      st.notes.focusNext = st.note - st.notes.offset
      st.note = nil
    end
    return y + px(64)
  end
  y = heading("What's new in Hailstone " .. v.about.version, x0, y, w)
  P.at(x0, y)
  W.list("notes", st.notes, #notes, math.min(#notes, 8), 72, x1 - x0, function(i, rx0, ry0, rx1, ry1)
    P.status({ text = notes[i] }, false, rx0 + px(18), ry0 + px(8), rx1 - px(18), { lines = 2 })
  end, function(i) st.note = i end)
  y = P.y() + gap
  P.at(x0, y)
  if P.button(F, "##back", "Back", w, px(64), { glyph = "b", align = 0.5 }) then
    st.page = "more"
    F:want("##about")
  end
  return y + px(64)
end

-- The screen's top left corner: this build and the updater's word on it (view.about), to read only (its buttons
-- are on the More page).
local CORNER_FLAGS = ui.WindowFlags.NoDecoration | ui.WindowFlags.NoInputs | ui.WindowFlags.NoSavedSettings
  | ui.WindowFlags.NoFocusOnAppearing | ui.WindowFlags.NoBringToFrontOnFocus | ui.WindowFlags.AlwaysAutoResize
  | ui.WindowFlags.NoBackground
local CORNER_COLORS = { uptodate = "good", checking = "dim", newer = "gold", unknown = "faint", off = "faint",
  behind = "bad" }
local function corner(v)
  local a = v.about
  if not a then return end
  ui.SetNextWindowPos(px(20), px(16), ui.Cond.Always)
  if ui.Begin("###gamepad.login.about", nil, CORNER_FLAGS) then
    T.resetFonts()
    T.font(24)
    local _, th = T.text(px(20), px(16), "Hailstone " .. a.version, C.text)
    ui.Dummy(ui.CalcTextSize("Hailstone " .. a.version), th)
    T.unfont()
    T.font(18)
    local col = C[CORNER_COLORS[a.status] or "faint"]
    local tw, sh = T.text(px(20), px(16) + th + px(2), a.text, col)
    ui.Dummy(tw, sh)
    T.unfont()
  end
  ui.End()
end

-- ---------------------------------------------------------------- the status's fix
-- Under an error, what to do about it (status.kind): the server's settings when no server answered, the password
-- again when the server refused it. Returns the y under it.
local function statusFix(v, x0, y, w)
  local status = v.status
  if not status.error or v.busy or st.edit or st.pick or st.confirm then return y end
  local label, fn
  if status.kind == "connect" and not v.transient then
    label, fn = "Check the server's address", function()
      if st.page == "setup" then
        st.setupStep = 2
        F:want("##host")
      else
        st.page = "server"
        F:want("##host")
      end
    end
  elseif status.kind == "account" then
    label, fn = "Type the password again", function()
      if st.page == "main" and #v.characters > 0 then st.page = "account" end
      API.pregame.LoginSet("password", "")
      openEdit({ field = "password", title = "Password", password = true, back = "##pass", submit = true,
        byPad = P.padDrives() })
    end
  end
  if not label then return y end
  y = y + px(GAP)
  P.at(x0, y)
  if P.button(F, "##statusfix", label, w, px(ROW_H), { align = 0.5 }) then fn() end
  return y + px(ROW_H)
end

-- ---------------------------------------------------------------- the window
-- (the lists kept from frame to frame: tables made each frame are garbage the collector works through)
local HINTS_CONFIRM = { { "a", "Select" }, { "b", "Cancel" } }
local HINTS_PICK = { { "a", "Choose" }, { "b", "Back" } }
local HINTS_MAIN = { { "a", "Select" }, { "start", "Log in" }, { "y", "More" } }
local HINTS_MAIN_SERVERS = { { "a", "Select" }, { "start", "Log in" }, { "y", "More" }, { "lb", "" }, { "rb", "Server" } }
local HINTS_SERVER = { { "a", "Select" }, { "start", "Log in" }, { "b", "Back" } }
local HINTS_BOX = { { "a", "Select" }, { "start", "Play" }, { "b", "Back" } }
local HINTS_OTHER = { { "a", "Select" }, { "b", "Back" } }
local HINTS_IMPORT = { { "a", "Select" }, { "start", "Import" }, { "b", "Cancel" } }
local HINTS_COPY = { { "a", "Select" }, { "start", "Copy" }, { "b", "Back" } }
local HINTS_FIND = { { "a", "Select" }, { "y", "Search" }, { "b", "Back" } }

local function hints(v)
  if st.confirm then return HINTS_CONFIRM end
  if st.edit then
    local h = {}
    for _, x in ipairs(KF.hints) do h[#h + 1] = x end
    h[#h + 1] = { "start", "Done" }
    h[#h + 1] = { "b", "Cancel" }
    return h
  end
  if st.pick then return HINTS_PICK end
  if st.page == "main" then
    return (not v.transient and #v.servers > 0) and HINTS_MAIN_SERVERS or HINTS_MAIN
  end
  if st.page == "setup" and st.setupStep < 3 then return HINTS_OTHER end -- (Start logs in from the account step)
  if st.page == "server" or st.page == "account" or st.page == "setup" then return HINTS_SERVER end
  if st.page == "boxset" and v.boxMq then return v.boxMq.ready and HINTS_IMPORT or HINTS_OTHER end
  if st.page == "boxset" then return HINTS_BOX end
  if st.page == "boxcopy" then return HINTS_COPY end
  if st.page == "boxlaunch" or st.page == "boxaccount" or st.page == "boxmany" then return HINTS_OTHER end
  if st.page == "find" and #v.serverIndex.servers > 0 and not v.addons.offer then return HINTS_FIND end
  return HINTS_OTHER
end

-- Where the focus goes as the screen appears: the character played last, else the first field to fill, else Log in.
local function firstFocus(v)
  if v.sessionTicketAvailable and not v.busy then F:want("##resume_token") return end
  if #v.characters > 0 then
    local at = v.quick > 0 and v.quick or 1
    for i, q in ipairs(v.characters) do if q.last and v.quick == 0 then at = i end end
    st.tiles.offset = math.max(0, math.min(at - 1, #v.characters - math.min(#v.characters, 3)))
    st.tiles.focusNext = at - st.tiles.offset
    return
  end
  if v.host == "" then F:want(v.transient and "##host" or "##settings")
  elseif v.username == "" then F:want("##user")
  elseif v.password == "" then F:want("##pass")
  else F:want("##login") end
end

-- The pad's and the keyboard's shortcuts for the page (not while the keys, a list or a question is up).
local function shortcuts(v)
  local pageBack = { server = "##settings", more = "##more", account = "##account" }
  if st.confirm then
    if P.press("b") or ui.IsKeyPressed(ui.Key.Escape) then st.confirm = nil end
    return
  end
  if st.edit then
    if P.press("b") then closeEdit(false) end
    return
  end
  if st.pick then
    if P.press("b") or ui.IsKeyPressed(ui.Key.Escape) then closePick() end
    return
  end
  -- (the keyboard's Enter and Escape: only while this window has the focus and nothing is being typed)
  local keys = W.focused() and not ui.GetIO().typing
  if st.page == "cursor" then
    if P.press("b") or (keys and ui.IsKeyPressed(ui.Key.Escape)) then
      if (API.settings.Option("cursor_hotkey_capture") or 0) > 0 then
        API.settings.SetOption("cursor_hotkey_capture", 0)
      else
        st.page = "more"
        F:want("##cursor")
      end
    end
    return
  end
  if st.page == "boxlaunch" then
    if P.press("b") or (keys and ui.IsKeyPressed(ui.Key.Escape)) then
      st.page = "boxset"
      F:want("##boxlaunch")
    end
    return
  end
  if st.page == "boxaccount" then
    if P.press("start") then acctSend(v, v.boxSets[v.boxSet], st.acct) end
    if P.press("b") or (keys and ui.IsKeyPressed(ui.Key.Escape)) then
      st.acct.password = ""
      st.page = "boxset"
      F:want("##boxacctopen")
    end
    return
  end
  if st.page == "boxmany" or st.page == "boxcopy" then
    if st.page == "boxcopy" and P.press("start") then boxCopyAsk(v) end
    if P.press("b") or (keys and ui.IsKeyPressed(ui.Key.Escape)) then
      boxBack(st.page == "boxcopy" and "##boxcopyopen" or "##boxmanyopen")
    end
    return
  end
  if st.page == "boxset" and v.boxMq then
    if P.press("start") then mqImport(v.boxMq) end
    if P.press("b") or (keys and ui.IsKeyPressed(ui.Key.Escape)) then mqCancel() end
    return
  end
  if st.page == "boxset" then
    if P.press("start") and v.boxReady and not v.busy then API.pregame.LoginDo("boxPlay") end
    if P.press("b") or (keys and ui.IsKeyPressed(ui.Key.Escape)) then
      st.page, st.boxNote = "more", nil
      F:want("##boxset")
    end
    return
  end
  if st.page == "setup" then
    if P.press("start") and st.setupStep == 3 then loginOrAsk(v, true) end
    if keys and ui.IsKeyPressed(ui.Key.Enter) and st.setupStep == 3 and v.ready then API.pregame.LoginDo("login") end
    if (P.press("b") or (keys and ui.IsKeyPressed(ui.Key.Escape))) and st.setupStep > 1 then
      st.setupStep = st.setupStep - 1
      F:want("##setupnext")
    end
    return
  end
  if P.press("start") then loginOrAsk(v, true) end
  if keys and ui.IsKeyPressed(ui.Key.Enter) and v.ready then API.pregame.LoginDo("login") end
  if st.page == "main" then
    -- (B drops ImGui's focus in a window like this one: it goes back where it was)
    if P.press("b") then F:want(F.last) end
    if P.press("y") and not v.busy then
      st.page = "more"
      F:want(nil)
    end
    if not v.busy then
      if P.press("lb") then stepServer(v, -1) end
      if P.press("rb") then stepServer(v, 1) end
    end
  elseif st.page == "addons" then
    if P.press("b") or (keys and ui.IsKeyPressed(ui.Key.Escape)) then
      API.pregame.LoginSet("addonsOpen", false)
      F:want("##addons")
    end
  elseif st.page == "find" then
    if v.addons.offer then -- (an add-on's install card is up: Back puts it away)
      if P.press("b") or (keys and ui.IsKeyPressed(ui.Key.Escape)) then API.pregame.LoginDo("addonCancel") end
    elseif P.press("b") or (keys and ui.IsKeyPressed(ui.Key.Escape)) then findBack()
    elseif P.press("y") and #v.serverIndex.servers > 0 then findSearch() end
  elseif st.page == "notes" then
    if P.press("b") or (keys and ui.IsKeyPressed(ui.Key.Escape)) then
      if st.note then
        st.notes.focusNext = st.note - st.notes.offset
        st.note = nil
      else
        st.page = "more"
        F:want("##about")
      end
    end
  elseif P.press("b") or (keys and ui.IsKeyPressed(ui.Key.Escape)) then
    F:want(pageBack[st.page])
    st.page = "main"
  end
end

local OPTS = { w = WIDTH, close = false, alwaysFocus = true }
local held = nil -- the view drawn last frame: hs.LoginScreen gives true while it still holds (its revision)

ui.window(NAME, function()
  local v = API.pregame.LoginScreen and API.pregame.LoginScreen(held and held.revision)
  if v == true then v = held else held = v end
  if not v then
    st.frame = -10
    return
  end
  local frame = ui.GetFrameCount()
  local appearing = frame - st.frame > 1
  st.frame = frame
  if appearing then
    st.page, st.edit, st.pick, st.confirm = "main", nil, nil, nil
    firstFocus(v)
    -- A box set playing (back from a box shown, or after a launch from this window): its launch page, not the login.
    if API.pregame.BoxLaunch() and canBox(v) and not v.firstStart then st.page = "boxlaunch" end
    if v.firstStart then
      st.page, st.setupStep = "setup", 1
      F:want("##setupnext")
    end
    -- testing: test.login = server, more, notes, account, boxset (boxmany, boxcopy), setup (setup2, setup3), addons, find, keys or servers in
    -- ui/settings/gamepad.txt opens that page (or the keys, or the server list) as the screen first appears, and
    -- again when the screen appears after the setting changed, for screenshots and the tests
    local test = ui.GetSetting("test.login") or ""
    if test == st.tested then test = "" else st.tested = test end
    if test == "server" or test == "more" or test == "notes" or test == "account" then st.page = test
    elseif (test == "boxset" or test == "boxlaunch" or test == "boxmany" or test == "boxcopy") and canBox(v) then
      st.page = test
    elseif test:match("^setup") then st.page, st.setupStep = "setup", tonumber(test:sub(6)) or 1
    elseif test == "addons" then API.pregame.LoginSet("addonsOpen", true)
    elseif test == "find" and not v.transient then st.page = "find"
    elseif test == "keys" then openEdit({ field = "username", title = "Username", text = v.username, back = "##user", byPad = true })
    elseif test == "servers" and not v.transient then openPick("Server", serverList(v), "##server") end
  end
  if v.transient and (st.page == "server" or st.page == "setup" or st.page == "find") then st.page = "main" end
  if (st.page == "boxset" or st.page == "boxlaunch" or st.page == "boxaccount" or st.page == "boxmany"
      or st.page == "boxcopy") and not canBox(v) then
    st.page = "more"
  end
  if st.page == "account" and #v.characters == 0 then st.page = "main" end -- (the account is on Main then)
  -- the add-ons page follows view.addons.open (the client keeps it, as the other pack's card)
  if v.addons.open and st.page ~= "addons" then st.page = "addons"
  elseif not v.addons.open and st.page == "addons" then st.page = "more" end
  if v.busy then st.edit, st.pick = nil, nil end -- (nothing can change while the server answers)

  -- an add-on's InGame.cfg lines: asked once nothing else is open
  local ask = v.addons.cfgAsk
  if ask and ask.serial ~= st.cfgAsked and not v.busy and not v.addons.moving and not st.edit and not st.pick
      and not st.confirm then
    st.cfgAsked = ask.serial
    openCfgAsk(ask)
  end

  -- (a question keeps the page's size: it is drawn over it)
  local key = st.edit and "edit" or st.pick and "pick" or st.page
  local h = st.h[key] or 860
  local opts = OPTS
  opts.h, opts.hints = math.min(1040, h), hints(v)
  if W.begin(NAME, opts) then
    local x0, y0, x1, _, w = W.area()
    shortcuts(v)
    -- the wordmark and what is picked (the header of every page)
    T.font(46)
    local _, th = ui.CalcTextSize("Ag")
    T.text(x0, y0, "Hailstone", C.text)
    local ww = ui.CalcTextSize("Hailstone")
    T.unfont()
    local sub = st.page == "server" and ("Server settings  ·  " .. serverName(v))
      or st.page == "more" and "More options" or st.page == "addons" and "Add-ons"
      or st.page == "cursor" and "Find my cursor"
      or st.page == "notes" and "What's new" or st.page == "find" and "Find servers"
      or st.page == "boxset" and "Box sets"
      or st.page == "boxlaunch" and "Box set playing" or st.page == "boxaccount" and "Box sets  ·  New account"
      or st.page == "boxmany" and "Box sets  ·  Several at once" or st.page == "boxcopy" and "Box sets  ·  Copy settings"
      or st.page == "setup" and ("Welcome  ·  step " .. st.setupStep .. " of 3")
      or st.page == "account" and ("Log in  ·  " .. serverName(v)) or serverName(v)
    T.font(22)
    local _, sh = ui.CalcTextSize("Ag")
    T.text(x0 + ww + px(18), y0 + th - sh - px(6), T.fit(sub, x1 - x0 - ww - px(18)), C.dim)
    T.unfont()
    local y = y0 + th + px(12)
    ui.DrawLine(x0, y, x1, y, C.ink[1], C.ink[2], C.ink[3], 0.08, 1)
    y = y + px(16)
    if not st.confirm and not st.edit and not st.pick and not v.addons.open and v.addons.pendingNotice ~= "" then
      y = addonPendingNotice(v, x0, y, x1, w)
    end

    local bottom
    if W.confirm(st) then
      bottom = y + px(260)
    elseif st.edit then
      drawEdit(x0, y, x1)
      bottom = P.y()
    elseif st.pick then
      drawPick(x0, y, x1)
      bottom = P.y()
    elseif st.page == "server" then
      bottom = serverPage(v, x0, y, x1, w)
    elseif st.page == "more" then
      bottom = morePage(v, x0, y, x1, w)
    elseif st.page == "cursor" then
      bottom = cursorPage(v, x0, y, w)
    elseif st.page == "addons" then
      bottom = addonsPage(v, x0, y, x1, w)
    elseif st.page == "find" then
      bottom = findPage(v, x0, y, x1, w)
    elseif st.page == "notes" then
      bottom = notesPage(v, x0, y, x1, w)
    elseif st.page == "account" then
      bottom = accountPage(v, x0, y, x1, w)
    elseif st.page == "boxset" and v.boxMq then
      bottom = boxMqPage(v, x0, y, x1, w)
    elseif st.page == "boxset" then
      bottom = boxPage(v, x0, y, x1, w)
    elseif st.page == "boxlaunch" then
      bottom = boxLaunchPage(v, x0, y, x1, w)
    elseif st.page == "boxaccount" then
      bottom = boxAccountPage(v, x0, y, x1, w)
    elseif st.page == "boxmany" then
      bottom = boxManyPage(v, x0, y, x1, w)
    elseif st.page == "boxcopy" then
      bottom = boxCopyPage(v, x0, y, x1, w)
    elseif st.page == "setup" then
      bottom = setupPage(v, x0, y, x1, w)
    else
      bottom = mainPage(v, x0, y, x1, w)
    end
    bottom = bottom + px(16)
    bottom = bottom + P.status(v.status, v.busy, x0, bottom, x1)
    bottom = statusFix(v, x0, bottom, w)
    -- the window's height for this page next frame: its body, the hints and the padding
    local _, wy = ui.GetWindowPos()
    if not st.confirm then st.h[key] = (bottom - wy + px(24) + px(48) + px(14)) / T.S end
    F:tick()
  end
  W.finish()
  corner(v)
end)
