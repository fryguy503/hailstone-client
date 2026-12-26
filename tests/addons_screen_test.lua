-- The modern add-on card (ui/modern/lib/addons_screen.lua) run over a stand-in `ui`, `hs` and pregame lib: no drawing.
-- What is checked: the list's groups and tabs, the search and kind filter, Update all (ready rows only, one name a
-- frame, waiting for the row it sent), Needs a look (blocked, failed and removal rows), Try again, that nothing
-- installs without a press and a Find Install installs in one press only when the looked-at offer matches, the
-- Remove and switch questions, the switch keys, the card's size on a narrow or short screen, the status label, the
-- facts and permissions boxes, the header's long texts and short name, that pushes, begins and text wraps balance on
-- every path, and that missing contract fields do not break the card. Each check counts; a failed one stops the script.
CLIENT_ROOT = CLIENT_ROOT or (arg and arg[1]) or "."
local base = CLIENT_ROOT .. "/ui/modern/"
local real_dofile = dofile

local checks = 0
local function check(value, why) checks = checks + 1; assert(value, why) end

-- ---------------------------------------------------------------- stand-ins
local function enum() return setmetatable({}, { __index = function() return 0 end }) end
local noop = function() end
local pressed, pushes, selectKey, switchResult, calls = nil, {}, nil, nil, {}
local primaryCalls = {}      -- every P.Primary call of the last card: { label, enabled }
local frameCall = nil        -- the last LoginDo of a frame: the client keeps only that one (client_app_ui.cpp)
local drawn = {}             -- the texts the card draws (T.Text, ui.TextWrapped)
local circles = 0            -- the bullet dots the card draws (ui.DrawCircleFilled)
local setY = {}              -- the y of each ui.SetCursorPos
local events = {}            -- the buttons and tab bars of the last frame, in drawing order
local buttons = {}           -- every ui.Button of the last card: { label, disabled }
local childH = {}            -- the height each child was begun with
local depth = {}             -- open pushes, begins and wraps per kind; all 0 after a card
local winW, winH, ioH = 960, 900, 900
local frameNo = 0            -- the frame counter: card() adds one a frame; a test that skips frames adds to it directly
local confirmAnswer, lastConfirm = nil, nil
local availW = 400           -- the width GetContentRegionAvail returns from the window's left edge
local curX, curY = 0, 0      -- the stand-in cursor (window coordinates)
local textRects = {}         -- every T.Text: { x0, x1, y, text, font }
local wrappedCalls = {}      -- every ui.TextWrapped: { text, wrapped } (wrapped: a wrap position was pushed)
local tips = {}              -- every P.Tip text
local selectables = 0        -- Selectable calls in the card
local selectableRects = {}   -- every ui.Selectable item: { id, x0, y0, x1, y1 }
local checkboxRects = {}     -- every ui.Checkbox item: { id, row, x0, y0, x1, y1 }
local clipCalls = {}         -- the intersect argument of every ui.PushClipRect
local fonts = {}             -- the font stack, for the check box square's size
local curFont = 5
local rects = {}             -- every ui.DrawRectFilled: { x0, y0, x1, y1, r, g, b, a, rounding }
local lines = {}             -- every ui.DrawLine: { x0, y0, x1, y1, r, g, b, a, thickness }
local colored = {}           -- every ui.TextColored: { text, r, g, b }
local circleList = {}        -- every ui.DrawCircleFilled: { x, y, radius, r, g, b, a }
local wrapStack = {}         -- pushed text wrap positions (0: the window's edge)
local wrapCalls = {}         -- every ui.PushTextWrapPos value
local indentX = 0            -- the stand-in Indent, for wrapped lines
local itemTopY = nil         -- the top line of the last layout item, for SameLine
local ITEM_GAP = 7           -- the pregame card's ItemSpacing.y
local BAR_ROOM, BAR_LINE = 12, 1 -- the room above and below the button bar's hairline, and its thickness
local BOX_PAD, BOX_GAP, FACT_GAP_Y, CAPTION_GAP = 12, 10, 9, 2
-- A simple text measure for the stand-in: one byte of a UTF-8 character is charW wide, other bytes 0; heights by font.
local FONT_W = { [2] = 5, [3] = 6, [5] = 7, [6] = 9 }
local FONT_H = { [2] = 10, [3] = 12, [5] = 14, [6] = 18 }
local function textWidth(text, font)
  local cw = FONT_W[font] or 7
  local w = 0
  for i = 1, #text do
    local b = text:byte(i)
    if b < 0x80 or b >= 0xC0 then w = w + cw end
  end
  return w
end
local function textHeight(font) return FONT_H[font] or 14 end
local function textSize(text, font) return textWidth(text, font), textHeight(font) end
local function fitText(text, width, font)
  if textWidth(text, font) <= width then return text end
  local function cont(b) return b ~= nil and b >= 0x80 and b < 0xC0 end
  local len = #text
  local first = 1
  while first < len and cont(text:byte(first + 1)) do first = first + 1 end
  local best = first
  local n = len
  while n > first do
    n = n - 1
    while n > first and cont(text:byte(n + 1)) do n = n - 1 end
    if textWidth(text:sub(1, n) .. "...", font) <= width then best = n; break end
  end
  return text:sub(1, best) .. "..."
end
-- both values, as the binding returns them: the height is taller than any width used here
local function regionAvail() return math.max(0, availW - curX), 5000 end
local BODY = 590 -- the body's greatest height
local function curId() return pushes[#pushes] end
local function bump(key, d) depth[key] = (depth[key] or 0) + d end

-- One text item in the stand-in's simple layout: a line height per wrapped line, then the item gap, and the next
-- line starts at the indent. edge is the wrap edge in window coordinates, or nil when the text does not wrap.
local function advanceText(text, font, edge)
  itemTopY = curY
  local th = textHeight(font)
  local lines = 1
  if edge then
    local room = edge - curX
    if room < 1 then room = 1 end
    local w = textWidth(text, font)
    if w > room then lines = math.ceil(w / room) end
  end
  curY = curY + lines * th + ITEM_GAP
  curX = indentX
end

ui = setmetatable({
  InputTextFlags = enum(), TableFlags = enum(), TableColumnFlags = enum(), TabItemFlags = enum(),
  Col = enum(), StyleVar = enum(), SelectableFlags = enum(), HoveredFlags = enum(),
  PushID = function(id) pushes[#pushes + 1] = id; bump("id", 1) end,
  PopID = function() pushes[#pushes] = nil; bump("id", -1) end,
  PushFont = function(font)
    fonts[#fonts + 1] = curFont
    if font and font ~= 0 then curFont = font end
    bump("font", 1)
  end,
  PopFont = function() curFont = fonts[#fonts] or 5; fonts[#fonts] = nil; bump("font", -1) end,
  PushTextWrapPos = function(x)
    bump("wrap", 1)
    wrapStack[#wrapStack + 1] = x or 0
    wrapCalls[#wrapCalls + 1] = x or 0
  end,
  PopTextWrapPos = function()
    bump("wrap", -1)
    wrapStack[#wrapStack] = nil
  end,
  PushStyleColor = function() bump("color", 1) end,
  PopStyleColor = function(n) bump("color", -(n or 1)) end,
  PushStyleVar = function() bump("var", 1) end,
  PopStyleVar = function(n) bump("var", -(n or 1)) end,
  PushClipRect = function(_, _, _, _, intersect) bump("clip", 1); clipCalls[#clipCalls + 1] = intersect end,
  PopClipRect = function() bump("clip", -1) end,
  BeginDisabled = function() bump("disabled", 1) end,
  EndDisabled = function() bump("disabled", -1) end,
  BeginChild = function(id, _, h)
    bump("child", 1); childH[id] = h; curX, curY, indentX, itemTopY = 0, 0, 0, nil; return true
  end,
  EndChild = function() bump("child", -1); curX, curY, indentX, itemTopY = 0, 0, 0, nil end,
  GetIO = function() return { width = winW, height = ioH } end,
  GetWindowSize = function() return winW, winH end,
  GetWindowPos = function() return 0, 0 end,
  GetFrameCount = function() return frameNo end,
  Button = function(label)
    events[#events + 1] = "button:" .. label
    buttons[#buttons + 1] = { label = label, disabled = (depth.disabled or 0) > 0 }
    return pressed ~= nil and label == pressed
  end,
  Selectable = function(_, _, _, w, h)
    selectables = selectables + 1
    selectableRects[#selectableRects + 1] = {
      id = curId(), x0 = curX, y0 = curY, x1 = curX + (w or 0), y1 = curY + (h or 0),
    }
    local clicked = selectKey ~= nil and curId() == selectKey
    curX = indentX
    return clicked
  end,
  Checkbox = function(id, v)
    local side = textHeight(curFont)
    checkboxRects[#checkboxRects + 1] = {
      id = id, row = curId(), x0 = curX, y0 = curY, x1 = curX + side, y1 = curY + side,
    }
    itemTopY = curY
    curY = curY + side + 10 + ITEM_GAP
    curX = indentX
    if id == "##on" and switchResult then return switchResult.value, switchResult.changed end
    return v, false
  end,
  InputTextWithHint = function(_, _, value) return value end,
  CalcTextSize = function() return 10, 14 end,
  TextColored = function(r, g, b, _, text)
    drawn[#drawn + 1] = text
    colored[#colored + 1] = { text = text, r = r, g = g, b = b }
    local edge = nil
    if #wrapStack > 0 then
      local wp = wrapStack[#wrapStack]
      edge = wp == 0 and availW or wp
    end
    advanceText(text, curFont, edge)
  end,
  Text = function(text)
    drawn[#drawn + 1] = text
    local edge = nil
    if #wrapStack > 0 then
      local wp = wrapStack[#wrapStack]
      edge = wp == 0 and availW or wp
    end
    advanceText(text, curFont, edge)
  end,
  TextWrapped = function(text)
    drawn[#drawn + 1] = text
    wrappedCalls[#wrappedCalls + 1] = { text = text, wrapped = (depth.wrap or 0) > 0 }
    local wp = #wrapStack > 0 and wrapStack[#wrapStack] or 0
    local edge = wp == 0 and availW or wp
    advanceText(text, curFont, edge)
  end,
  DrawRectFilled = function(x0, y0, x1, y1, r, g, b, a, rounding)
    rects[#rects + 1] = { x0 = x0, y0 = y0, x1 = x1, y1 = y1, r = r, g = g, b = b, a = a, rounding = rounding }
  end,
  DrawLine = function(x0, y0, x1, y1, r, g, b, a, thickness)
    lines[#lines + 1] = { x0 = x0, y0 = y0, x1 = x1, y1 = y1, r = r, g = g, b = b, a = a, thickness = thickness }
  end,
  DrawCircleFilled = function(x, y, radius, r, g, b, a)
    circles = circles + 1
    circleList[#circleList + 1] = { x = x, y = y, radius = radius, r = r, g = g, b = b, a = a }
  end,
  Dummy = function(w, h)
    itemTopY = curY
    curX = curX + (w or 0)
    if h then curY = curY + h + ITEM_GAP end
  end,
  Indent = function(w) indentX = indentX + (w or 0); curX = indentX end,
  Unindent = function(w) indentX = indentX - (w or 0); curX = indentX end,
  SameLine = function(offset, spacing)
    if itemTopY then curY = itemTopY end
    if offset and offset ~= 0 then curX = curX + offset + (spacing or 0) else curX = curX + (spacing or 0) end
  end,
  GetCursorPos = function() return curX, curY end,
  SetCursorPos = function(x, y) curX, curY = x, y; setY[#setY + 1] = y end,
  GetCursorScreenPos = function() return curX, curY end,
  GetContentRegionAvail = regionAvail,
  IsItemHovered = function() return false end,
  BeginTabBar = function() events[#events + 1] = "tabs"; return false end,
  BeginTabItem = function() return false end,
  BeginCombo = function() return false end,
  BeginTable = function() return false end,
  OpenPopup = noop,
}, { __index = function() return noop end })

hs = { UI = { pregame = {
  LoginDo = function(...) frameCall = { ... } return true end,
  LoginSet = function(...) calls[#calls + 1] = { ... } return true end,
} } }

-- The pregame lib: its helpers reduced to what the card calls (Primary and Row go through the stand-in ui).
local palette = {}
for i, key in ipairs({ "text", "muted", "faint", "accent", "onAccent", "gold", "good", "danger", "frame",
  "frameBorder", "ink", "xp", "copper", "silver", "pet", "mana", "endurance", "window", "border", "heading" }) do
  palette[key] = { (i % 10) / 10 + 0.05, ((i * 3) % 10) / 10 + 0.05, ((i * 7) % 10) / 10 + 0.05, 1 }
end
local P = {
  T = {
    color = palette,
    font = { tiny = 2, small = 3, normal = 5, large = 6, huge = 6 },
    Text = function(x, y, text, color, font, align)
      drawn[#drawn + 1] = text
      local w = textWidth(text, font)
      local x0 = align == "right" and (x - w) or x
      textRects[#textRects + 1] = {
        x0 = x0, x1 = x0 + w, y = y, text = text, font = font, color = color,
      }
    end,
    TextSize = textSize,
    Fit = fitText,
    Setting = function() return nil end,
  },
  Muted = function(text)
    ui.TextColored(palette.muted[1], palette.muted[2], palette.muted[3], 1, text)
  end,
  Faint = function(text)
    ui.TextColored(palette.faint[1], palette.faint[2], palette.faint[3], 1, text)
  end,
  Heading = noop,
  Tip = function(text) if text and text ~= "" then tips[#tips + 1] = text end end,
  Status = noop, Spinner = noop, AlignRight = noop,
  ButtonsWidth = function(labels) return 100 * #labels end,
  Primary = function(label, _, _, enabled)
    primaryCalls[#primaryCalls + 1] = { label = label, enabled = enabled }
    return enabled and ui.Button(label)
  end,
  Danger = function(label, _, _, enabled) return enabled and ui.Button(label) end,
  Row = function() return ui.Selectable(), false, 0, 0, 200, 30 end,
  Confirm = function(id, question, note, action)
    lastConfirm = { id = id, question = question, note = note, action = action }
    return confirmAnswer ~= nil and id == confirmAnswer
  end,
}

dofile = function(p)
  if p == "lib/pregame.lua" then return P end
  return real_dofile(base .. p)
end
local addons = dofile("lib/addons_screen.lua")
local I = addons.internals
local st = I.state

-- ---------------------------------------------------------------- fixtures
local function resetDraw()
  drawn, wrappedCalls, tips, colored, rects, circleList = {}, {}, {}, {}, {}, {}
  lines, wrapCalls = {}, {}
  textRects, selectableRects, checkboxRects = {}, {}, {}
  circles, selectables = 0, 0
end

local function reset()
  calls, frameCall, drawn, childH, depth, pushes = {}, nil, {}, {}, {}, {}
  circles, setY = 0, {}
  pressed, selectKey, switchResult, confirmAnswer, lastConfirm = nil, nil, nil, nil, nil
  winW, winH, ioH = 960, 900, 900
  availW, curX, curY = 400, 0, 0
  indentX, itemTopY, wrapStack = 0, nil, {}
  textRects, wrappedCalls, tips, selectables = {}, {}, {}, 0
  rects, lines, colored, circleList, wrapCalls = {}, {}, {}, {}, {}
  selectableRects, checkboxRects, clipCalls, fonts, curFont = {}, {}, {}, {}, 5
  st.tab, st.query, st.kind, st.sel, st.model, st.summary = "installed", "", "", {}, nil, nil
  st.pending, st.ask, st.askOpen, st.removeAsk, st.removeName = nil, nil, false, false, nil
  st.removeKey, st.removeManual, st.removeWarning = nil, false, ""
  st.queue, st.acted, st.link, st.browseAsked, st.drawnFrame = nil, false, false, false, nil
  st.oneClick, st.installing, st.changedKey = nil, nil, nil
  st.boxH, st.detailKey = {}, nil
  primaryCalls = {}
  buttons = {}
  frameNo = 0
end

local function boxBgs()
  local out = {}
  for _, r in ipairs(rects) do
    if r.a == 0.45 and r.r == palette.frame[1] and r.g == palette.frame[2] and r.b == palette.frame[3] then
      out[#out + 1] = r
    end
  end
  return out
end

local function coloredWith(text, token)
  local col = palette[token]
  for _, c in ipairs(colored) do
    if c.text == text and c.r == col[1] and c.g == col[2] and c.b == col[3] then return true end
  end
  return false
end

local function textIndex(text)
  for i, t in ipairs(drawn) do if t == text then return i end end
  return nil
end

local function textIndexAfter(text, from)
  for i = (from or 0) + 1, #drawn do if drawn[i] == text then return i end end
  return nil
end

local function textRectOf(text, font)
  for _, r in ipairs(textRects) do
    if r.text == text and (font == nil or r.font == font) then return r end
  end
  return nil
end

local function view(rows, store, extra)
  local a = { server = "Test server", available = true, browsed = true, rows = rows or {}, store = store or {},
    status = { text = "", error = false }, link = "", storeError = "", whyOff = "", browsing = false,
    inspecting = false, moving = false }
  for k, v in pairs(extra or {}) do a[k] = v end
  return { busy = false, addons = a }
end

-- One frame of the card. The client keeps only the last LoginDo of a frame, so only that one is recorded.
local function card(v)
  frameCall, events, primaryCalls, buttons = nil, {}, {}, {}
  frameNo = frameNo + 1
  local r = addons.Card(v, 1, 30)
  if frameCall then calls[#calls + 1] = frameCall end
  frameCall = nil
  return r
end

local function balanced()
  for _, n in pairs(depth) do if n ~= 0 then return false end end
  return true
end

local function heads(m)
  local out = {}
  for _, e in ipairs(m.list) do if e.head then out[#out + 1] = e.head end end
  return table.concat(out, "|")
end

local function called(name)
  local out = {}
  for _, c in ipairs(calls) do if c[1] == name then out[#out + 1] = c end end
  return out
end

local function hasCall(name, arg)
  for _, c in ipairs(called(name)) do if arg == nil or c[2] == arg then return true end end
  return false
end

local function contains(list, text)
  for _, t in ipairs(list) do if t == text then return true end end
  return false
end

local function rowsFor(names)
  local out = {}
  for i, n in ipairs(names) do
    out[i] = { group = "installed", kind = "script", name = n, canUpdate = true, newVersion = "2.0" }
  end
  return out
end

local OFFER = { name = "autoloot", version = "1.2", kind = "script", source = "owner/autoloot", caps = {},
  needs = {}, key = "", blocked = "", notes = "", page = "" }

local STORE_CHANGED = "This changed since you looked: check it and press Install."
local STORE_TIP = "Downloads and installs it. If it asks for more than shown here, you are asked first."
local INSTALLING = "Installing..."
local ONE_CLICK_EMPTY_FRAMES = 3 -- the screen's ONE_CLICK_IDLE: empty frames before a press is forgotten

local function storeItem(extra)
  local it = { source = "owner/autoloot", name = "autoloot", kind = "script", state = "install", version = "1.2",
    description = "loots", author = "Ann", worlds = "", caps = {}, strongCaps = {}, needs = {}, signed = false,
    autoload = false, notes = "", installedVersion = "" }
  for k, v in pairs(extra or {}) do it[k] = v end
  return it
end

local function makeOffer(extra)
  local o = { name = "autoloot", version = "1.2", kind = "script", source = "owner/autoloot", caps = {},
    strongCaps = {}, needs = {}, key = "", blocked = "", notes = "", page = "", description = "loots", author = "Ann",
    title = "", installedVersion = "", older = false, autoload = false, bundled = "", neededBy = "",
    neededByServer = false, hostFirst = "" }
  for k, v in pairs(extra or {}) do o[k] = v end
  return o
end

local function primaryCall(label)
  for _, c in ipairs(primaryCalls) do if c.label == label then return c end end
  return nil
end

local function buttonState(label)
  for i = #buttons, 1, -1 do if buttons[i].label == label then return buttons[i] end end
  return nil
end

-- ---------------------------------------------------------------- groups and tabs
reset()
do
  local rows = {
    { group = "installed", kind = "script", name = "alpha", version = "1.0", switchable = true, enabled = true, author = "Ann" },
    { group = "manual", kind = "script", name = "beta", version = "0.1", switchable = true, enabled = true, description = "tracks xp" },
    { group = "server", kind = "plugin", name = "gamma", switchable = false },
  }
  local m = I.buildModel(view(rows).addons, "installed", "", "")
  check(heads(m) == "Installed|In your folders|From Test server", "installed groups: " .. heads(m))
  check(#m.items == 3, "three installed rows")
  check(m.byKey["installed:script:alpha"] ~= nil, "row key by group, kind and name")
  check(I.switchKey(rows[1]) == "alpha", "installed switch key is the name")
  check(I.switchKey(rows[2]) == "manual:script:beta", "manual switch key is manual:<kind>:<name>")
  check(I.switchKey(rows[3]) == "gamma", "server row's key is the name (it has no switch)")
end

-- ---------------------------------------------------------------- Updates groups and counts
reset()
do
  local rows = {
    { group = "installed", kind = "script", name = "ready1", canUpdate = true, newVersion = "2.0", state = "" },
    { group = "installed", kind = "script", name = "ask1", canUpdate = true, newVersion = "2.0", newCaps = { "net" } },
    { group = "installed", kind = "plugin", name = "look1", canUpdate = true, newVersion = "2.0", state = "modified" },
    { group = "installed", kind = "script", name = "gone", removalReason = "Replaced", removalKept = false },
    { group = "installed", kind = "script", name = "kept", removalReason = "Old", removalKept = true },
  }
  local a = view(rows).addons
  local sum = I.summarize(a)
  check(sum.updates == 4, "four rows to look at (the kept removal is not one)")
  check(#sum.ready == 1 and sum.ready[1].name == "ready1", "only ready1 is ready")
  check(sum.readyLabel == "Update all ready (1)", "Update all label: " .. sum.readyLabel)
  check(sum.labels.updates == "Updates (4)###updates", "Updates tab label")
  local m = I.buildModel(a, "updates", "", "")
  check(heads(m) == "Ready|Asks for more, needs your OK|Needs a look", "update groups: " .. heads(m))
  check(#m.items == 4, "four update rows in the list")
end

-- ---------------------------------------------------------------- Needs a look: blocked, failed, nothing to do
reset()
do
  local rows = {
    { group = "installed", kind = "script", name = "blocked1", canUpdate = false, newVersion = "2.0", state = "blocked" },
    { group = "installed", kind = "script", name = "failed1", canUpdate = true, newVersion = "", state = "failed" },
    { group = "installed", kind = "script", name = "nochange", canUpdate = false, newVersion = "" },
  }
  local a = view(rows).addons
  local m = I.buildModel(a, "updates", "", "")
  check(heads(m) == "Needs a look", "blocked and failed rows are in Needs a look: " .. heads(m))
  check(#m.items == 2, "a row with nothing to update is in no update group")
  check(I.summarize(a).updates == 2, "two rows to look at")
  st.tab = "updates"
  st.sel.updates = "installed:script:failed1"
  pressed = "Try again"
  card(view(rows))
  pressed = nil
  check(hasCall("addonUpdate", "failed1"), "Try again on a failed row calls addonUpdate")
  check(balanced(), "a card with Needs a look rows balances")
end
reset()
do
  local rows = { { group = "installed", kind = "script", name = "blocked1", canUpdate = false, newVersion = "2.0", state = "blocked" } }
  st.tab = "updates"
  st.sel.updates = "installed:script:blocked1"
  pressed = "Update"
  card(view(rows))
  pressed = nil
  check(not hasCall("addonUpdate"), "a blocked row offers no update, whatever is pressed")
end

-- ---------------------------------------------------------------- search and kind filter
reset()
do
  local rows = {
    { group = "installed", kind = "script", name = "alpha", author = "Ann" },
    { group = "installed", kind = "script", name = "beta", description = "tracks xp" },
    { group = "installed", kind = "plugin", name = "gamma" },
  }
  local a = view(rows).addons
  check(#I.buildModel(a, "installed", "ann", "").items == 1, "search reads the author")
  check(#I.buildModel(a, "installed", "xp", "").items == 1, "search reads the description")
  check(#I.buildModel(a, "installed", "", "plugin").items == 1, "kind filter")
  check(#I.buildModel(a, "installed", "zzz", "").items == 0, "no match is an empty list")
  -- the model is rebuilt when the search changes
  st.tab, st.query, st.kind = "installed", "", ""
  local first = I.currentModel(a)
  st.query = "beta"
  check(I.currentModel(a) ~= first, "a changed search rebuilds the list")
end

-- ---------------------------------------------------------------- missing contract fields
reset()
do
  local a = view({ { group = "installed", name = "bare" } }, { { source = "x/y", name = "Store item" } }).addons
  for _, tab in ipairs({ "installed", "find", "updates" }) do
    st.tab = tab
    local ok, err = pcall(addons.Card, { busy = nil, addons = a }, 1, 30)
    check(ok, "card with missing fields on " .. tab .. ": " .. tostring(err))
  end
  local ok, err = pcall(addons.Offer, { name = "x", version = "1" }, 1, 0)
  check(ok, "offer with missing fields: " .. tostring(err))
end

-- ---------------------------------------------------------------- a title's bar leaves the short name to the details
reset()
do
  local rows = { { group = "installed", kind = "script", name = "autoloot", title = "Auto Loot Helper with a long title",
    version = "1.2" } }
  card(view(rows))
  local names = 0
  local suffix = " · autoloot"
  for _, t in ipairs(drawn) do
    if t == "autoloot" or t:sub(-#suffix) == suffix then names = names + 1 end
  end
  check(names == 1, "the short name is drawn once, in the details line, not " .. names .. " times")
  check(contains(tips, "Script (autoloot)"), "the bar's tooltip names the kind and the short name")
end

-- ---------------------------------------------------------------- the header's kind: a managed script, not a hosted one
reset()
do
  local rows = {
    { group = "installed", kind = "script", name = "managed1", managed = true, version = "1.0" },
    { group = "installed", kind = "hosted", name = "host1", managed = true, version = "1.0" },
  }
  st.sel.installed = "installed:script:managed1"
  card(view(rows))
  check(contains(drawn, "Managed add-on"), "a managed script's header says Managed add-on")
  reset()
  st.sel.installed = "installed:hosted:host1"
  card(view(rows))
  check(contains(drawn, "Hosted add-on"), "a hosted add-on's header says Hosted add-on")
  check(not contains(drawn, "Managed add-on"), "a hosted add-on is not called a managed script")
end

-- ---------------------------------------------------------------- Update all: ready rows only
reset()
do
  local rows = {
    { group = "installed", kind = "script", name = "ready1", canUpdate = true, newVersion = "2.0" },
    { group = "installed", kind = "script", name = "ask1", canUpdate = true, newVersion = "2.0", newCaps = { "net" } },
    { group = "installed", kind = "plugin", name = "look1", canUpdate = true, newVersion = "2.0", state = "modified" },
    { group = "installed", kind = "script", name = "gone", removalReason = "Replaced", removalKept = false },
  }
  st.tab = "updates"
  pressed = "Update all ready (1)"
  card(view(rows))
  pressed = nil
  for _ = 1, 3 do card(view(rows)) end
  local updates = called("addonUpdate")
  check(#updates == 1 and updates[1][2] == "ready1", "Update all touches only the ready row")
  check(not hasCall("addonInstall"), "Update all never installs")
end

-- ---------------------------------------------------------------- Update all: one name a frame, and the wait
reset()
do
  st.tab = "updates"
  pressed = "Update all ready (2)"
  card(view(rowsFor({ "r1", "r2" })))
  pressed = nil
  check(#called("addonUpdate") == 1 and calls[#calls][2] == "r1", "Update all sends the first ready row in its frame")
  for _ = 1, 10 do card(view(rowsFor({ "r1", "r2" }))) end
  check(#called("addonUpdate") == 1, "while r1 stays ready the queue waits; nothing more is sent")
  local busy = view(rowsFor({ "r2" }))
  busy.busy = true
  card(busy)
  check(#called("addonUpdate") == 1, "a busy view gets no next name")
  card(view(rowsFor({ "r2" })))
  check(#called("addonUpdate") == 2 and calls[#calls][2] == "r2", "when r1 has left the ready group, r2 goes")
  card(view({}))
  check(st.queue == nil, "the queue ends when its last name is gone")
end

-- ---------------------------------------------------------------- Update all: a row that never leaves ends the queue
reset()
do
  st.tab = "updates"
  pressed = "Update all ready (1)"
  card(view(rowsFor({ "stuck" })))
  pressed = nil
  for _ = 1, 200 do card(view(rowsFor({ "stuck" }))) end
  check(st.queue == nil, "a row that never leaves the ready group does not hold the queue")
  check(#called("addonUpdate") == 1, "and it is sent once")
end

-- ---------------------------------------------------------------- one action a frame: the queue waits for it
reset()
do
  local rows = {
    { group = "installed", kind = "script", name = "f1", canUpdate = true, newVersion = "", state = "failed" },
    { group = "installed", kind = "script", name = "r1", canUpdate = true, newVersion = "2.0" },
  }
  st.tab = "updates"
  st.sel.updates = "installed:script:f1"
  st.queue = { names = { "r1" }, waited = 0 }
  pressed = "Try again"
  card(view(rows))
  pressed = nil
  check(calls[#calls][1] == "addonUpdate" and calls[#calls][2] == "f1", "Try again is this frame's action")
  check(st.queue ~= nil and st.queue.names[1] == "r1", "the queue waits for a frame without an action")
  card(view(rows))
  check(calls[#calls][2] == "r1", "the next frame sends the queued name")
end

-- ---------------------------------------------------------------- Install only after a press on an offer
reset()
do
  local store = { storeItem({ source = "owner/other", name = "other" }) }
  st.tab, st.sel.find = "find", "store:owner/other"
  card(view({}, store, { offer = OFFER }))
  check(not hasCall("addonInstall"), "the offer alone installs nothing")
  pressed = "Install"
  card(view({}, store, { offer = OFFER }))
  pressed = nil
  check(hasCall("addonInstall"), "Install on the offer calls addonInstall")
  check(st.pending == nil, "Install on an offer in this screen no longer switches tab")
  check(st.tab == "find" and st.sel.find == "store:owner/other", "the tab and picked add-on stay after a card's Install")
  check(st.installing ~= nil and st.installing[OFFER.source] ~= nil, "the card's Install marks the Find item installing")
end
reset()
do
  -- a store item: Install asks for its look first (the install card, or one-press install when unchanged)
  local store = { storeItem() }
  st.tab = "find"
  pressed = "Install"
  card(view({}, store))
  pressed = nil
  check(hasCall("addonStoreLook", "owner/autoloot"), "Install on a store item looks first")
  check(not hasCall("addonInstall"), "the press alone sends no addonInstall")
  check(st.oneClick ~= nil and st.oneClick.source == "owner/autoloot", "the press remembers what the list showed")
  check(contains(tips, STORE_TIP), "Install's tooltip says it downloads and installs")
end

-- ---------------------------------------------------------------- Find one-press install
-- Presses Install (or Update to) on a store item, then draws one frame while the look runs.
local function pressStore(item, extra)
  reset()
  local store = { item }
  st.tab = "find"
  local p = item.state == "update" and ("Update to " .. item.version) or "Install"
  pressed = p
  card(view({}, store))
  pressed = nil
  check(hasCall("addonStoreLook", item.source), "the press sends addonStoreLook")
  check(#called("addonStoreLook") == 1, "exactly one addonStoreLook")
  check(st.oneClick ~= nil, "the press remembers the shown item")
  card(view({}, store, extra or { inspecting = true }))
  return store
end

-- A match installs once, in the same press, with the offer card hidden and no flash.
reset()
do
  local store = pressStore(storeItem())
  local offer = makeOffer()
  for i = 1, 10 do
    resetDraw()
    card(view({}, store, { offer = offer }))
    check(not contains(events, "button:Cancel"), "no Cancel in matching frame " .. i)
    check(not contains(drawn, "It asks to:"), "the offer card is not drawn in matching frame " .. i)
    local inst = primaryCall(INSTALLING)
    check(inst ~= nil and inst.enabled == false, "the pane's button says Installing... and is disabled in matching frame " .. i)
    check(#called("addonInstall") == 1, "exactly one addonInstall after matching frame " .. i)
    if i == 1 then
      check(hasCall("addonInstall"), "a matching offer sends addonInstall in that same frame")
      check(st.pending == nil, "a one-press install does not switch tabs")
      check(st.oneClick ~= nil and st.oneClick.sent == true, "the press waits for the client to take the offer")
    end
  end
  -- the client takes the offer: the offer goes, the press is forgotten, and the button keeps Installing...
  local rows = { { group = "installed", kind = "script", name = "autoloot", version = "1.2", state = "Downloading" } }
  card(view(rows, store))
  check(st.oneClick == nil, "the press is forgotten once the offer is gone")
  check(st.tab == "find", "the screen stays on Find")
  check(st.installing ~= nil, "the download keeps the item installing")
  local inst = primaryCall(INSTALLING)
  check(inst ~= nil and inst.enabled == false, "after the offer the button still says Installing... and is disabled")
  check(not contains(events, "button:Cancel"), "the taken offer shows no card")
end

-- The look runs: the pane keeps the item, Installing... disabled, and barHeight uses the same label.
reset()
do
  local item = storeItem({ notes = "https://example.invalid/notes", caps = { "read" } })
  local store = { item }
  st.tab = "find"
  pressed = "Install"
  card(view({}, store))
  pressed = nil
  local oldCalc = ui.CalcTextSize
  ui.CalcTextSize = function(text) return textWidth(text, P.T.font.normal), 14 end
  availW = 200
  resetDraw()
  card(view({}, store, { inspecting = true }))
  ui.CalcTextSize = oldCalc
  availW = 400
  check(contains(drawn, "What it may do") and not contains(drawn, "It asks to:"),
    "while the look runs the pane shows the store item, not the card")
  check(not contains(drawn, "Cancel") and not contains(events, "button:Cancel"), "no Cancel while the look runs")
  local inst = primaryCall(INSTALLING)
  check(inst ~= nil and inst.enabled == false, "the button reads Installing... and is disabled while the look runs")
  check(primaryCall("Install") == nil, "the Install label is gone while the look runs")
  -- at 200 wide, Installing... + Release notes wraps to two lines (24 + 7 + 24); Install would fit one line (24)
  check(childH["##addonbar"] == 55, "barHeight measures Installing... and Release notes, not " .. tostring(childH["##addonbar"]))
end

-- Each change from the shown item opens the card, sends nothing, and shows the changed line only where it should.
reset()
do
  local function mismatch(name, seenExtra, offerExtra, changed)
    local store = pressStore(storeItem(seenExtra))
    local offer = makeOffer(offerExtra)
    resetDraw()
    card(view({}, store, { offer = offer }))
    check(not hasCall("addonInstall"), name .. ": no addonInstall")
    check(contains(events, "button:Cancel"), name .. ": the install card is shown")
    check(st.oneClick == nil, name .. ": the press is forgotten")
    local line = textIndex(STORE_CHANGED)
    check((line ~= nil) == (changed == true), name .. ": changed line " .. (changed and "shown" or "not shown"))
    if changed then
      check(coloredWith(STORE_CHANGED, "gold"), name .. ": the changed line is C.gold")
      local ver = textIndex("Version")
      check(ver ~= nil and line < ver, name .. ": the changed line sits above the boxes")
    end
  end
  mismatch("caps added", { caps = { "read" } }, { caps = { "read", "net" } }, true)
  mismatch("signed yes to no", { signed = true }, { key = "" }, true)
  mismatch("signed no to yes", { signed = false }, { key = "KEY" }, true)
  mismatch("name changed", nil, { name = "autoloot2" }, true)
  mismatch("kind changed", nil, { kind = "plugin" }, true)
  mismatch("version older", { version = "1.2.0" }, { version = "1.1.0" }, false)
  mismatch("older flag", nil, { older = true }, false)
  mismatch("blocked", nil, { blocked = "needs a newer Hailstone" }, false)
  mismatch("hostFirst", nil, { hostFirst = "hsmono" }, false)
  mismatch("neededBy", nil, { neededBy = "other" }, false)
  mismatch("needs added", { needs = { "Needs dep 1.0 or later." } },
    { needs = { "Needs dep 1.0 or later: installed.", "Needs two 1.0 or later: installed." } }, false)
  mismatch("needs swapped", { needs = { "Needs dep 1.0 or later." } },
    { needs = { "Needs other 1.0 or later: installed." } }, false)
  mismatch("needs raised", { needs = { "Needs dep 1.0 or later." } },
    { needs = { "Needs dep 2.0 or later: installed." } }, false)
  mismatch("needs optional to required", { needs = { "Can use dep (optional)." } },
    { needs = { "Needs dep: installed." } }, false)
  mismatch("bundled", nil, { bundled = "It brings code of its own, which it loads itself: runtime (native libraries)." }, false)
  mismatch("autoload differs", nil, { autoload = true }, false)
  mismatch("more than the installed version asks", { caps = { "read", "net" }, state = "update" },
    { caps = { "read", "net" }, installedVersion = "1.0", newCaps = { "net" } }, false)
  check(contains(drawn, "New since the version you have:"), "the card names the new permissions")
  mismatch("files the player changed", { state = "update" },
    { installedVersion = "1.0", modified = { "init.lua" } }, false)
  check(contains(drawn, "You changed 1 of its files: installing replaces them."), "the card says files are replaced")
  mismatch("other source", nil, { source = "owner/other" }, false)
end

-- Fewer caps and a newer version with the same caps install; so do matching signed and same-count needs.
reset()
do
  local store = pressStore(storeItem({ caps = { "read", "net" }, version = "1.2.0", signed = true,
    needs = { "Needs dep 1.0 or later." } }))
  local offer = makeOffer({ caps = { "read" }, version = "1.3.0", key = "KEY",
    needs = { "Needs dep 1.0 or later: installed." } })
  card(view({}, store, { offer = offer }))
  check(hasCall("addonInstall"), "fewer caps and a newer version with the same or fewer caps install")
  check(not contains(events, "button:Cancel"), "the matched offer shows no card")
  reset()
  store = pressStore(storeItem({ needs = { "Can use dep (optional)." } }))
  card(view({}, store, { offer = makeOffer({ needs = { "Can use dep: offered after this one, from owner/dep. It is optional." } }) }))
  check(hasCall("addonInstall"), "an optional need with the same words matches")
end

-- Version order: releases over pre-releases, later pre-releases, and unparsable versions equal only as text.
reset()
do
  local function installs(seenVer, offerVer)
    local store = pressStore(storeItem({ version = seenVer }))
    card(view({}, store, { offer = makeOffer({ version = offerVer }) }))
    return hasCall("addonInstall")
  end
  check(installs("1.3.0-rc.1", "1.3.0"), "a release installs over its pre-release")
  check(installs("1.3.0-rc.1", "1.3.0-rc.2"), "a later pre-release installs")
  check(not installs("1.3.0", "1.3.0-rc.1"), "a pre-release is older than its release")
  check(installs("dev", "dev"), "an unparsable version equal as text matches")
  check(not installs("dev", "other"), "an unparsable changed version does not match")
end

-- Update to <version> is one press too, with its tooltip.
reset()
do
  local item = storeItem({ state = "update", version = "1.3", installedVersion = "1.2" })
  local store = { item }
  st.tab = "find"
  pressed = "Update to 1.3"
  card(view({}, store))
  pressed = nil
  check(hasCall("addonStoreLook", item.source), "Update to looks first")
  check(contains(tips, "You have 1.2. " .. STORE_TIP), "Update's tooltip starts with the installed version")
  card(view({}, store, { inspecting = true }))
  card(view({}, store, { offer = makeOffer({ version = "1.3", installedVersion = "1.2" }) }))
  check(hasCall("addonInstall"), "Update to installs in one press when the offer matches")
end

-- The look ends without an offer, then a later pasted link to the same source: nothing installs by itself.
reset()
do
  local item = storeItem()
  local store = { item }
  st.tab = "find"
  pressed = "Install"
  card(view({}, store))
  pressed = nil
  card(view({}, store, { inspecting = true }))
  card(view({}, store, { inspecting = false }))
  check(st.oneClick == nil, "a look that ended without an offer forgets the press")
  for _ = 1, 3 do card(view({}, store, { offer = makeOffer() })) end
  check(not hasCall("addonInstall"), "a later offer of the same source is not installed by itself")
  check(contains(events, "button:Cancel"), "it shows its install card")
end

-- Closed and reopened: the press is gone and a waiting offer shows as a normal card.
reset()
do
  local store = pressStore(storeItem())
  frameNo = frameNo + 3 -- the card was closed for a few frames
  resetDraw()
  card(view({}, store, { offer = makeOffer() }))
  check(st.oneClick == nil, "a frame without the card forgets the press")
  check(not hasCall("addonInstall"), "a waiting offer after a reopen installs nothing")
  check(contains(events, "button:Cancel"), "a waiting offer after a reopen shows the normal card")
end

-- A look that ends without the view ever showing inspecting is forgotten after a few empty frames.
reset()
do
  local store = { storeItem() }
  st.tab = "find"
  pressed = "Install"
  card(view({}, store))
  pressed = nil
  check(st.oneClick ~= nil, "the press is remembered")
  for i = 1, ONE_CLICK_EMPTY_FRAMES do
    card(view({}, store, { inspecting = false }))
    if i < ONE_CLICK_EMPTY_FRAMES then
      check(st.oneClick ~= nil, "still waiting for the view to show the look on empty frame " .. i)
      check(primaryCall(INSTALLING) ~= nil, "the button still says Installing... on empty frame " .. i)
    end
  end
  check(st.oneClick == nil, "an empty look that never showed inspecting is forgotten")
  local inst = primaryCall("Install")
  check(inst ~= nil and inst.enabled == true, "the button is Install again once the look is forgotten")
  card(view({}, store, { offer = makeOffer() }))
  check(not hasCall("addonInstall"), "a later offer of the same source is not installed by itself")
  check(contains(events, "button:Cancel"), "the later offer shows its normal card")
end

-- One action a frame: another call this frame makes addonInstall wait for the next.
reset()
do
  local store = pressStore(storeItem())
  local offer = makeOffer()
  pressed = "Refresh the list"
  card(view({}, store, { offer = offer }))
  pressed = nil
  check(hasCall("addonBrowse") and not hasCall("addonInstall"), "another call this frame wins; addonInstall waits")
  check(st.oneClick ~= nil and st.oneClick.sent ~= true, "the press waits for a frame without an action")
  card(view({}, store, { offer = offer }))
  check(hasCall("addonInstall"), "addonInstall goes in the next frame without another call")
end

-- A dependency's card after it is not installed by itself.
reset()
do
  local store = pressStore(storeItem())
  card(view({}, store, { offer = makeOffer() }))
  check(#called("addonInstall") == 1, "the pressed add-on installed once")
  local dep = makeOffer({ name = "dep", source = "owner/dep", description = "a dependency" })
  for _ = 1, 5 do
    resetDraw()
    card(view({}, store, { offer = dep }))
    check(contains(events, "button:Cancel"), "the dependency's card is shown")
    check(not contains(drawn, STORE_CHANGED), "the dependency's card has no changed line")
  end
  check(#called("addonInstall") == 1, "the dependency is never installed by itself")
end

-- ---------------------------------------------------------------- Round 2: stay on Find, Installing... until installed, grey Installed
-- No jump after a one-press install: on Find the tab and picked store item stay over the frames until installed.
reset()
do
  local store = { storeItem({ caps = { "read" } }) }
  st.tab, st.sel.find = "find", "store:owner/autoloot"
  pressed = "Install"
  card(view({}, store))
  pressed = nil
  check(st.tab == "find" and st.sel.find == "store:owner/autoloot", "the tab and picked item stay after the press")
  card(view({}, store, { inspecting = true }))
  check(st.tab == "find" and st.sel.find == "store:owner/autoloot", "the tab and picked item stay while the look runs")
  local offer = makeOffer()
  for _ = 1, 3 do
    card(view({}, store, { offer = offer }))
    check(st.tab == "find" and st.sel.find == "store:owner/autoloot", "the tab and picked item stay with the offer")
  end
  local row = { group = "installed", kind = "script", name = "autoloot", state = "downloading" }
  card(view({ row }, store))
  check(st.tab == "find" and st.sel.find == "store:owner/autoloot", "the tab and picked item stay while it downloads")
  row.state = "ready"
  card(view({ row }, store, { moving = true }))
  check(st.tab == "find" and st.sel.find == "store:owner/autoloot", "the tab and picked item stay while files move")
  row.state = "uptodate"
  card(view({ row }, { storeItem({ caps = { "read" }, state = "installed" }) }))
  check(st.tab == "find" and st.sel.find == "store:owner/autoloot", "the tab and picked item stay until installed")
end

-- No jump after a card's Install, on each tab, over the frames until installed; the picked item returns after the card.
for _, tab in ipairs({ "installed", "find", "updates" }) do
  reset()
  local other = { group = "installed", kind = "script", name = "other", version = "1.0", canUpdate = true,
    newVersion = "2.0", switchable = true, enabled = true }
  local newRow = { group = "installed", kind = "script", name = "autoloot", state = "downloading" }
  local store = { storeItem({ caps = { "read" } }) }
  local selKey = tab == "find" and "store:owner/autoloot" or "installed:script:other"
  st.tab, st.sel[tab] = tab, selKey
  local offer = makeOffer({ description = "offer card" })
  card(view({ other, newRow }, store, { offer = offer }))
  check(st.tab == tab and st.sel[tab] == selKey, tab .. ": tab and picked key before Install on the card")
  pressed = "Install"
  card(view({ other, newRow }, store, { offer = offer }))
  pressed = nil
  check(hasCall("addonInstall"), tab .. ": Install on the card sends addonInstall")
  check(st.pending == nil and st.tab == tab and st.sel[tab] == selKey,
    tab .. ": no jump after Install on the card")
  check(st.installing ~= nil, tab .. ": the card's Install marks it installing")
  resetDraw()
  card(view({ other, newRow }, store))
  check(st.tab == tab and st.sel[tab] == selKey, tab .. ": tab and picked key stay after the card goes")
  if tab == "find" then
    check(contains(drawn, "loots") and not contains(drawn, "offer card"),
      "the pane shows the picked store item again after the card")
  end
  check(st.installing ~= nil, tab .. ": downloading keeps it installing")
  newRow.state = "ready"
  card(view({ other, newRow }, store, { moving = true }))
  check(st.tab == tab and st.sel[tab] == selKey and st.installing ~= nil,
    tab .. ": moving keeps the tab, picked key and installing")
  newRow.state = "uptodate"
  card(view({ other, newRow }, { storeItem({ caps = { "read" }, state = "installed" }) }))
  check(st.tab == tab and st.sel[tab] == selKey, tab .. ": tab and picked key stay until installed")
  check(st.installing == nil, tab .. ": installing ends when the item state is installed")
end

-- M.Offer (Find servers' card) still shows the Installed tab.
reset()
pressed = "Install"
addons.Offer(OFFER, 1, 0)
pressed = nil
check(frameCall ~= nil and frameCall[1] == "addonInstall", "Find servers' card Install still sends addonInstall")
check(st.pending == "installed", "M.Offer still sets the Installed tab next")
check(st.installing == nil, "M.Offer does not mark a Find store item installing")

-- The button label over Install / Update to, Installing... (look, download, moving), then a grey Installed.
for _, case in ipairs({
  { name = "Install", item = storeItem(), click = "Install", offer = makeOffer() },
  { name = "Update to", item = storeItem({ state = "update", version = "1.3.0", installedVersion = "1.2.0" }),
    click = "Update to 1.3.0", offer = makeOffer({ version = "1.3.0", installedVersion = "1.2.0" }) },
}) do
  reset()
  local store = { case.item }
  st.tab, st.sel.find = "find", "store:" .. case.item.source
  card(view({}, store))
  local first = primaryCall(case.click)
  check(first ~= nil and first.enabled == true, case.name .. ": the first button is " .. case.click)
  pressed = case.click
  card(view({}, store))
  pressed = nil
  card(view({}, store, { inspecting = true }))
  local inst = primaryCall(INSTALLING)
  check(inst ~= nil and inst.enabled == false, case.name .. ": the look shows Installing... disabled")
  card(view({}, store, { offer = case.offer }))
  check(hasCall("addonInstall"), case.name .. ": the matching offer installs")
  inst = primaryCall(INSTALLING)
  check(inst ~= nil and inst.enabled == false, case.name .. ": the matching frame shows Installing... disabled")
  local row = { group = "installed", kind = "script", name = "autoloot", state = "downloading" }
  card(view({ row }, store))
  inst = primaryCall(INSTALLING)
  check(inst ~= nil and inst.enabled == false, case.name .. ": downloading shows Installing... disabled")
  row.state = "ready"
  card(view({ row }, store, { moving = true }))
  inst = primaryCall(INSTALLING)
  check(inst ~= nil and inst.enabled == false, case.name .. ": moving files shows Installing... disabled")
  row.state = "uptodate"
  resetDraw()
  card(view({ row }, { storeItem({ state = "installed", version = case.offer.version }) }))
  check(st.installing == nil, case.name .. ": done once the item state is installed")
  check(primaryCall(INSTALLING) == nil and primaryCall("Install") == nil and primaryCall("Installed") == nil,
    case.name .. ": no primary button after it is installed")
  local b = buttonState("Installed")
  check(b ~= nil and b.disabled == true, case.name .. ": the bar shows a disabled normal Installed button")
  check(contains(drawn, "Installed"), case.name .. ": the status label at the top right stays")
end

-- A failed look gives Install back (a new status error with nothing busy, no inspecting).
reset()
do
  local store = { storeItem() }
  st.tab, st.sel.find = "find", "store:owner/autoloot"
  pressed = "Install"
  card(view({}, store))
  pressed = nil
  check(st.oneClick ~= nil, "the press is remembered")
  resetDraw()
  card(view({}, store, { inspecting = false, status = { text = "owner/autoloot: cannot reach github.com", error = true } }))
  check(st.oneClick == nil and st.installing == nil, "a failed look forgets the press and installs nothing")
  local inst = primaryCall("Install")
  check(inst ~= nil and inst.enabled == true, "a failed look gives Install back")
end

-- A failed download gives Install back: the row says failed, or goes away after it was shown, or a status error.
reset()
do
  local function failedAfterRequest(v, why)
    reset()
    local store = { storeItem() }
    st.tab, st.sel.find = "find", "store:owner/autoloot"
    pressed = "Install"
    card(view({}, store))
    pressed = nil
    card(view({}, store, { inspecting = true }))
    card(view({}, store, { offer = makeOffer() }))
    check(hasCall("addonInstall"), why .. ": the install starts")
    local row = { group = "installed", kind = "script", name = "autoloot", state = "downloading" }
    card(view({ row }, store))
    check(primaryCall(INSTALLING) ~= nil, why .. ": downloading shows Installing...")
    resetDraw()
    card(v(row, store))
    check(st.installing == nil, why .. ": the failed install ends Installing...")
    local inst = primaryCall("Install")
    check(inst ~= nil and inst.enabled == true, why .. ": the button is Install again")
  end
  failedAfterRequest(function(row, store)
    row.state = "failed"
    return view({ row }, store, { status = { text = "autoloot was not installed: the package does not match", error = true } })
  end, "row failed")
  failedAfterRequest(function(row, store)
    row.state = "failed"
    return view({ row }, store)
  end, "row failed without error")
  failedAfterRequest(function()
    return view({}, { storeItem() })
  end, "row gone after it was there")
  failedAfterRequest(function()
    return view({}, { storeItem() }, { status = { text = "autoloot was not installed: no", error = true } })
  end, "status error with nothing busy")
end

-- Two installs at once: A stays Installing... while B starts and fails; each one ends on its own.
reset()
do
  local a = storeItem({ source = "owner/a", name = "a", description = "first add-on" })
  local b = storeItem({ source = "owner/b", name = "b", description = "second add-on" })
  local store = { a, b }
  st.tab, st.sel.find = "find", "store:owner/a"
  -- start A and let the client take its offer (A downloading)
  pressed = "Install"
  card(view({}, store))
  pressed = nil
  card(view({}, store, { inspecting = true }))
  card(view({}, store, { offer = makeOffer({ source = "owner/a", name = "a" }) }))
  check(#called("addonInstall") == 1, "A starts installing")
  local rowA = { group = "installed", kind = "script", name = "a", state = "downloading" }
  card(view({ rowA }, store))
  check(st.tab == "find" and st.sel.find == "store:owner/a", "A still picked on Find")
  check(primaryCall(INSTALLING) ~= nil, "A shows Installing... while downloading")
  -- now press Install on B while A downloads
  st.sel.find = "store:owner/b"
  pressed = "Install"
  card(view({ rowA }, store))
  pressed = nil
  check(hasCall("addonStoreLook", "owner/b"), "B starts its look")
  card(view({ rowA }, store, { inspecting = true }))
  local offerB = makeOffer({ source = "owner/b", name = "b" })
  card(view({ rowA }, store, { offer = offerB }))
  check(#called("addonInstall") == 2, "B starts installing too")
  check(st.installing["owner/a"] ~= nil and st.installing["owner/b"] ~= nil, "both A and B are installing")
  -- A fails while B has no row yet: B's offer is still in view (the view lags), so B must stay installing
  rowA.state = "failed"
  card(view({ rowA }, store, { offer = offerB, status = { text = "a was not installed: no", error = true } }))
  check(st.installing["owner/a"] == nil, "A's failed row ends A's Installing...")
  check(st.installing["owner/b"] ~= nil, "A's error does not end B, which has no row yet")
  -- B downloads; selecting A gives Install back, selecting B still shows Installing...
  local rowB = { group = "installed", kind = "script", name = "b", state = "downloading" }
  st.sel.find = "store:owner/a"
  card(view({ rowA, rowB }, store))
  local instA = primaryCall("Install")
  check(instA ~= nil and instA.enabled == true, "A's button is Install again after its failure")
  check(st.installing["owner/b"] ~= nil, "B is still installing while it downloads")
  st.sel.find = "store:owner/b"
  card(view({ rowA, rowB }, store))
  local instB = primaryCall(INSTALLING)
  check(instB ~= nil and instB.enabled == false, "B still shows a disabled Installing...")
  -- B finishes on its own: grey Installed; A stays Install
  rowB.state = "uptodate"
  local doneStore = {
    storeItem({ source = "owner/a", name = "a", description = "first add-on" }),
    storeItem({ source = "owner/b", name = "b", description = "second add-on", state = "installed" }),
  }
  resetDraw()
  card(view({ rowA, rowB }, doneStore))
  check(st.installing == nil, "B ends Installing... when its item is installed")
  local bButton = buttonState("Installed")
  check(bButton ~= nil and bButton.disabled == true, "B shows Installed")
  st.sel.find = "store:owner/a"
  resetDraw()
  card(view({ rowA, rowB }, doneStore))
  local instA2 = primaryCall("Install")
  check(instA2 ~= nil and instA2.enabled == true, "A is still Install after B finishes")
end

-- Status error with nothing busy ends Installing... before a row has even shown (one install).
reset()
do
  local store = { storeItem() }
  st.tab, st.sel.find = "find", "store:owner/autoloot"
  pressed = "Install"
  card(view({}, store))
  pressed = nil
  card(view({}, store, { inspecting = true }))
  card(view({}, store, { offer = makeOffer() }))
  check(hasCall("addonInstall"), "the install starts")
  resetDraw()
  card(view({}, store, { status = { text = "autoloot was not installed: no", error = true } }))
  check(st.installing == nil, "a new status error with nothing busy ends Installing...")
  local inst = primaryCall("Install")
  check(inst ~= nil and inst.enabled == true, "a status error gives Install back")
end

-- Installed is a disabled normal button and sends nothing when pressed.
reset()
do
  local store = { storeItem({ state = "installed" }) }
  st.tab, st.sel.find = "find", "store:owner/autoloot"
  pressed = "Installed"
  resetDraw()
  card(view({}, store))
  pressed = nil
  local b = buttonState("Installed")
  check(b ~= nil and b.disabled == true, "Installed is a disabled normal button")
  check(primaryCall("Installed") == nil and #primaryCalls == 0, "Installed is not a primary button")
  check(#calls == 0, "pressing Installed sends nothing")
  check(contains(drawn, "Installed"), "the status label stays Installed")
end

-- Labels and bar height agree for Installed; manual and unavailable get no such button.
reset()
do
  local store = { storeItem({ state = "installed", notes = "https://example.invalid/notes" }) }
  st.tab, st.sel.find = "find", "store:owner/autoloot"
  local oldCalc = ui.CalcTextSize
  ui.CalcTextSize = function(text) return textWidth(text, P.T.font.normal), 14 end
  availW = 190
  card(view({}, store))
  ui.CalcTextSize = oldCalc
  availW = 400
  local b = buttonState("Installed")
  check(b ~= nil and b.disabled == true, "Installed is drawn before Release notes")
  -- at 190 wide, Installed + Release notes wraps to two lines (24 + 7 + 24); Install would fit one line (24)
  check(childH["##addonbar"] == 55, "barHeight includes Installed with Release notes, not " .. tostring(childH["##addonbar"]))
end

for _, state in ipairs({ "manual", "unavailable" }) do
  reset()
  local store = { storeItem({ state = state }) }
  st.tab, st.sel.find = "find", "store:owner/autoloot"
  resetDraw()
  card(view({}, store))
  check(primaryCall("Install") == nil and primaryCall("Installed") == nil and primaryCall(INSTALLING) == nil,
    state .. ": no Install or Installed primary button")
  check(buttonState("Installed") == nil and buttonState("Install") == nil, state .. ": no Installed or Install button")
  check(childH["##addonbar"] == nil, state .. ": no bar without a button")
end

-- ---------------------------------------------------------------- switch keys and requiredHere
reset()
do
  local needed = { group = "installed", kind = "script", name = "needed", switchable = true, enabled = true, requiredHere = true }
  st.tab = "installed"
  switchResult = { value = false, changed = true }
  card(view({ needed }))
  check(not hasCall("addonEnabled"), "switching off a required add-on waits for confirmation")
  check(st.ask ~= nil and st.ask.key == "needed" and st.ask.on == false, "the question holds the key and the value")
  check(st.ask.question == "Test server requires needed. You cannot play there while it is off.",
    "the question names the add-on: " .. tostring(st.ask and st.ask.question))
  confirmAnswer = st.ask.id
  card(view({ needed }))
  check(hasCall("addonEnabled", "needed"), "the confirmed switch calls addonEnabled")
end
reset()
do
  local manual = { group = "manual", kind = "script", name = "beta", switchable = true, enabled = true, requiredHere = true }
  st.tab = "installed"
  switchResult = { value = false, changed = true }
  card(view({ manual }))
  check(not hasCall("addonEnabled"), "a manual required add-on waits for confirmation too")
  check(st.ask ~= nil and st.ask.key == "manual:script:beta", "the question carries the manual:<kind>:<name> key")
end
reset()
do
  local plain = { group = "installed", kind = "script", name = "plain", switchable = true, enabled = true, requiredHere = false }
  st.tab = "installed"
  switchResult = { value = false, changed = true }
  card(view({ plain }))
  check(hasCall("addonEnabled", "plain"), "a switch not required here is sent at once")
end

-- ---------------------------------------------------------------- Remove acts on the row it was asked about
reset()
do
  local rows = {
    { group = "installed", kind = "script", name = "a" },
    { group = "installed", kind = "script", name = "b" },
  }
  st.tab = "installed"
  st.sel.installed = "installed:script:b"
  pressed = "Remove"
  card(view(rows))
  pressed = nil
  check(st.removeName == "b", "Remove asks about the picked row")
  confirmAnswer = "##removeaddon"
  card(view(rows))
  check(hasCall("addonRemove", "b") and not hasCall("addonRemove", "a"), "the confirmed removal is for that row only")
end

-- ---------------------------------------------------------------- a hand-placed add-on: its Remove says what goes, Delete goes
reset()
do
  local warning = "beta.lua is deleted for good. This cannot be undone."
  local rows = {
    { group = "installed", kind = "script", name = "a" },
    { group = "manual", kind = "script", name = "beta", canRemove = true, removeWarning = warning },
  }
  st.tab = "installed"
  st.sel.installed = "manual:script:beta"
  pressed = "Remove"
  card(view(rows))
  pressed = nil
  check(st.removeManual == true and st.removeName == "beta", "Remove asks about the hand-placed row")
  confirmAnswer = "##removeaddon"
  card(view(rows))
  check(lastConfirm.id == "##removeaddon" and lastConfirm.note == warning and lastConfirm.action == "Delete",
    "its question shows the row's warning, and the button is Delete")
  check(hasCall("addonRemove", "manual:script:beta"), "the confirmed removal is sent with the manual key")

  -- Without canRemove there is no Remove at all.
  reset()
  rows[2].canRemove = false
  st.tab = "installed"
  st.sel.installed = "manual:script:beta"
  pressed = "Remove"
  card(view(rows))
  pressed = nil
  check(st.removeName == nil, "a hand-placed add-on that cannot go has no Remove")

  -- An installed add-on keeps today's question.
  reset()
  st.tab = "installed"
  st.sel.installed = "installed:script:a"
  pressed = "Remove"
  card(view(rows))
  pressed = nil
  confirmAnswer = "##removeaddon"
  card(view(rows))
  check(lastConfirm.action == "Remove" and lastConfirm.note == "Its own files go; files of yours in its folder (its settings) stay.",
    "an installed add-on keeps today's question and button")
end

-- ---------------------------------------------------------------- the card's size and balance on every path
reset()
do
  local rows = {
    { group = "installed", kind = "script", name = "alpha", version = "1.0", switchable = true, enabled = true },
    { group = "manual", kind = "script", name = "beta", version = "0.1", state = "modified" },
    { group = "installed", kind = "script", name = "ready1", canUpdate = true, newVersion = "2.0", state = "failed" },
  }
  local store = { { source = "owner/x", name = "x", kind = "script", state = "install", version = "1", description = "",
    author = "", worlds = "", caps = {}, needs = {} } }
  for _, tab in ipairs({ "installed", "find", "updates" }) do
    for _, w in ipairs({ 960, 500 }) do
      winW = w
      st.tab = tab
      card(view(rows, store))
      check(balanced(), "pushes, begins and wraps balance on " .. tab .. " at width " .. w)
    end
  end
  st.tab = "find"
  card(view(rows, store, { offer = OFFER }))
  check(balanced(), "pushes, begins and wraps balance with an offer")
end
reset()
do
  -- 300 high: the card takes 97 below the body (the text, the footer, the margin), so the body is 203
  ioH = 300
  card(view({ { group = "installed", kind = "script", name = "alpha" } }))
  check(childH["##addondetailpane"] == 203, "a 300 high screen gives the body 203 (the room under it taken away), not " .. tostring(childH["##addondetailpane"]))
  -- 250 high: 153 is less than the minimum, so the body is its minimum of 200
  ioH = 250
  card(view({ { group = "installed", kind = "script", name = "alpha" } }))
  check(childH["##addondetailpane"] == 200, "a short screen gives the body its minimum height, not " .. tostring(childH["##addondetailpane"]))
  ioH = 900
  card(view({ { group = "installed", kind = "script", name = "alpha" } }))
  check(childH["##addondetailpane"] == BODY, "a tall screen gives the body its maximum height")
  winW = 500
  card(view({ { group = "installed", kind = "script", name = "alpha" } }))
  check(childH["##addonleft"] == 260, "a narrow card puts the details under a list of its own height")
  check(childH["##addondetailpane"] == 200, "a narrow card's details have a fixed height")
end

-- ---------------------------------------------------------------- a queue left from a card that was closed
reset()
do
  local rows = rowsFor({ "r1", "r2" })
  st.tab = "updates"
  pressed = "Update all ready (2)"
  card(view(rows))
  pressed = nil
  check(#called("addonUpdate") == 1, "the queue sent its first name")
  frameNo = frameNo + 3 -- the card was closed for a few frames
  card(view(rows))
  check(st.queue == nil, "a queue left from a closed card does not resume")
  check(#called("addonUpdate") == 1, "and nothing is sent when the card is opened again")
end

-- ---------------------------------------------------------------- Find: one fetch when shown unbrowsed
reset()
do
  st.tab = "find"
  local v = view({}, {}, { browsed = false, browsing = false })
  card(v)
  check(#called("addonBrowse") == 1, "Find opened unbrowsed sends exactly one addonBrowse")
  card(v)
  check(#called("addonBrowse") == 1, "not sent again while the view has not yet shown the fetch")
  v.addons.browsing = true
  card(v)
  check(#called("addonBrowse") == 1, "nothing is sent while browsing")
  v.addons.browsing = false
  v.addons.browsed = true
  card(v)
  card(v)
  check(#called("addonBrowse") == 1, "nothing is sent once browsed, and not again after a failure either")
end
reset()
do
  st.tab = "find"
  card(view({}, {}, { browsed = false, available = false }))
  check(#called("addonBrowse") == 0, "nothing is sent when the card is not available")
end
reset()
do
  for _, tab in ipairs({ "installed", "updates" }) do
    st.tab = tab
    card(view({}, {}, { browsed = false }))
    check(#called("addonBrowse") == 0, "no fetch is sent on " .. tab)
  end
end
reset()
do
  -- a click in the frame wins: the fetch waits for a frame without one
  st.tab = "find"
  pressed = "Cancel"
  card(view({}, {}, { browsed = false, offer = OFFER }))
  pressed = nil
  check(hasCall("addonCancel") and not hasCall("addonBrowse"), "a click in the frame wins over the fetch")
  card(view({}, {}, { browsed = false, offer = OFFER }))
  check(#called("addonBrowse") == 1, "the fetch goes in the next frame without a click")
end
reset()
do
  -- Refresh the list is shown after a failed or empty fetch (browsed is set both ways)
  st.tab = "find"
  pressed = "Refresh the list"
  card(view({}, {}, { browsed = true, browsing = false }))
  pressed = nil
  check(hasCall("addonBrowse", true), "Refresh the list asks for the list again")
end

-- ---------------------------------------------------------------- the review of a notice
reset()
do
  addons.ReviewPending()
  check(st.pending == "updates", "Review opens the Updates tab")
  check(st.sel.updates == nil, "Review picks the first pending row again")
end

-- ---------------------------------------------------------------- the link field writes its value
reset()
do
  st.link = true
  local wrote = card(view({}, {}, { link = "" }))
  check(wrote == false, "an unchanged link field writes nothing")
  check(not hasCall("addonLink"), "no addonLink while the field is untouched")
  check(balanced(), "the link field balances")
end

-- ---------------------------------------------------------------- Close is in the header, before the tabs
-- The header line has the one Close: it is reachable without scrolling, so it is drawn before the tab bar and the
-- footer, on every tab, with the link field open and with an offer shown.
local function closeFirst()
  local close, tabs, count = nil, nil, 0
  for i, e in ipairs(events) do
    if e == "button:Close" then close = close or i; count = count + 1 end
    if e == "tabs" then tabs = tabs or i end
  end
  return close ~= nil and tabs ~= nil and close < tabs and count == 1
end
local rowsForClose = { { group = "installed", kind = "script", name = "one", version = "1.0" } }
local storeForClose = { { name = "two", kind = "plugin", source = "owner/two", version = "2.0", state = "install" } }
for _, tab in ipairs({ "installed", "find", "updates" }) do
  reset()
  st.tab = tab
  card(view(rowsForClose, storeForClose))
  check(closeFirst(), "Close is drawn once, before the tabs, on the " .. tab .. " tab")
end
reset()
st.tab = "installed"
card(view(rowsForClose, storeForClose, { offer = OFFER }))
check(closeFirst(), "Close is drawn before the tabs while an offer is shown")
reset()
st.tab = "find"
st.link = true
card(view({}, storeForClose))
check(closeFirst(), "Close is drawn before the tabs while the link field is open")
reset()
pressed = "Close"
card(view(rowsForClose, storeForClose))
check(hasCall("addonsOpen", false), "pressing Close asks to close the card")
pressed = nil

-- ---------------------------------------------------------------- the layout round
-- The stand-in measures a text line as 14 high and a button as 10 wide plus 16 for its frame, so a frame is 24 high
-- (14 + 2 * 5) and an item gap is 7: a bar of one line is 24 high, of two lines 24 + 7 + 24.
reset()
do
  -- an offer's bar holds Install and Cancel; it is one line on a wide pane and two on a narrow one, and the text takes
  -- what the bar does not
  local offer = {}
  for k, v in pairs(OFFER) do offer[k] = v end
  local barRoom = 2 * BAR_ROOM + BAR_LINE
  card(view({}, {}, { offer = offer }))
  check(childH["##addonbar"] == 24, "an offer's bar is one line on a wide pane, not " .. tostring(childH["##addonbar"]))
  check(childH["##addondetailtext"] == BODY - 24 - barRoom, "the text above the bar takes the rest of the pane")
  local hairline = nil
  for _, l in ipairs(lines) do
    if l.r == palette.border[1] and l.g == palette.border[2] and l.b == palette.border[3] then hairline = l end
  end
  check(hairline ~= nil, "the button bar has a hairline above it")
  if hairline then
    check(math.abs(hairline.y0 - (BODY - 24 - barRoom + BAR_ROOM)) < 0.001,
      "the hairline has room above and below it")
    check(math.abs(hairline.x1 - hairline.x0 - availW) < 0.001, "the hairline spans the pane")
    check(hairline.thickness == BAR_LINE, "the hairline is one design pixel thick")
  end
  ui.GetContentRegionAvail = function() return 30 end
  card(view({}, {}, { offer = offer }))
  ui.GetContentRegionAvail = regionAvail
  check(childH["##addonbar"] == 24 + 7 + 24, "an offer's bar is two lines when it does not fit, not " .. tostring(childH["##addonbar"]))
  check(childH["##addondetailtext"] == BODY - 55 - barRoom, "the text gives the room of the second line to the bar")
  check(childH["##addondetailpane"] == BODY, "the pane keeps its height")
end
reset()
do
  -- nothing picked: there is no bar, so its child is not begun and the text takes the whole pane
  st.sel.installed = nil
  card(view({ { group = "server", kind = "plugin", name = "gamma" } }))
  check(childH["##addonbar"] == nil, "a row with no button has no bar")
  check(childH["##addondetailtext"] == BODY, "with no bar the text takes the whole pane")
end
reset()
do
  -- the list's reserve is the search line and the gap under it (installed tab: no Update all)
  card(view({ { group = "installed", kind = "script", name = "alpha", version = "1.0" } }))
  check(childH["##addonlist"] == BODY - 24 - 7, "the list takes the pane less the search line, not " .. tostring(childH["##addonlist"]))
  st.tab = "updates"
  local rows = { { group = "installed", kind = "script", name = "ready1", version = "1.0", canUpdate = true, newVersion = "2.0" } }
  card(view(rows))
  local showAll = #st.summary.ready > 0
  check(showAll, "the Updates tab shows Update all for a ready row")
  check(childH["##addonlist"] == BODY - 24 - 7 - 7 - 24, "the list leaves room for the search line and Update all, not " .. tostring(childH["##addonlist"]))
end
reset()
do
  -- a switched-off add-on's tag is Off, on every server (it is not Off here)
  card(view({ { group = "installed", kind = "script", name = "alpha", version = "1.0", switchable = true, enabled = false } }))
  check(contains(drawn, "Off"), "a switched-off row is tagged Off")
  check(not contains(drawn, "Off here"), "the tag no longer says Off here")
end
reset()
do
  -- the status label says "<new version> is out"; the old notice line goes and a state text that repeats it is not
  -- said a second time, while a state text that says more stays
  local row = { group = "installed", kind = "script", name = "alpha", version = "1.0", canUpdate = true,
    newVersion = "2.0", stateText = "Version 2.0 is out." }
  st.sel.installed = "installed:script:alpha"
  card(view({ row }))
  local oldShown, labelShown = 0, 0
  for _, text in ipairs(drawn) do
    if text == "Version 2.0 is out." then oldShown = oldShown + 1 end
    if text == "2.0 is out" then labelShown = labelShown + 1 end
  end
  check(oldShown == 0, "the old update notice line is gone, not shown " .. oldShown .. " times")
  check(labelShown == 1, "the status label says 2.0 is out once, not " .. labelShown .. " times")
  row.stateText = "Version 2.0 is out, but you changed files of this one: updating replaces them."
  reset()
  st.sel.installed = "installed:script:alpha"
  card(view({ row }))
  check(contains(drawn, row.stateText), "a state text that says more is shown")
  check(not contains(drawn, "Version 2.0 is out."), "the old notice line stays gone")
  check(contains(drawn, "2.0 is out"), "the status label still says it")
end
reset()
do
  -- a list's lines: each is a dot (or a gold !) and its text, wrapped; a long line is drawn whole, not cut by BulletText
  local long = string.rep("run other commands (windows, options, /who, other plugins' commands) ", 3)
  local offer = {}
  for k, v in pairs(OFFER) do offer[k] = v end
  offer.needs = { long, "short" }
  card(view({}, {}, { offer = offer }))
  check(contains(drawn, long), "a long needs line is drawn as one wrapped text")
  check(contains(drawn, "short"), "a short needs line is drawn too")
  check(circles == 2, "each needs line has its dot, not " .. circles)
  reset()
  local strong = {}
  for k, v in pairs(OFFER) do strong[k] = v end
  strong.caps, strong.strongCaps = { "short" }, { "strong one" }
  card(view({}, {}, { offer = strong }))
  check(contains(drawn, "strong one"), "a strong cap is drawn in gold, as its text")
  check(circles == 1, "a strong cap has no dot; the ordinary cap has its dot, not " .. circles)
end
reset()
do
  -- an installed row's check box sits inside the bar, centred vertically, and the Selectable is the rest of the bar
  local _, textH = P.T.TextSize("Ag", P.T.font.normal)
  local barH = math.max(26, textH + 4)
  card(view({ { group = "installed", kind = "script", name = "alpha", version = "1.0", switchable = true, enabled = true } }))
  check(balanced(), "the row bar balances")
  local box, sel
  for _, c in ipairs(checkboxRects) do if c.id == "##on" then box = c end end
  for _, r in ipairs(selectableRects) do if r.id == "installed:script:alpha" then sel = r end end
  check(box ~= nil and sel ~= nil, "the row's check box and Selectable are drawn inside the list")
  if box and sel then
    check(sel.y0 == 0 and sel.y1 == barH, "the Selectable is the bar's height, not " .. sel.y0 .. ".." .. sel.y1)
    check(box.y0 >= sel.y0 and box.y1 <= sel.y1, "the check box is inside the bar")
    check(math.abs((box.y0 + box.y1) / 2 - (sel.y0 + sel.y1) / 2) < 0.001, "the check box is centred in the bar")
    check(sel.x0 >= box.x1, "the Selectable starts at or right of the check box's right edge")
  end
  check(#clipCalls > 0, "the bar strips clip their colour")
  for _, intersect in ipairs(clipCalls) do
    check(intersect == true, "the strip clip intersects the list child's clip")
  end
end

-- ---------------------------------------------------------------- Find groups
reset()
do
  local store = {
    { source = "a/one", name = "for-triune", kind = "script", worlds = "Project Triune" },
    { source = "a/two", name = "any", kind = "script", worlds = "" },
    { source = "a/three", name = "other", kind = "script", worlds = "Other Server" },
    { source = "a/four", name = "part", kind = "script", worlds = "Project Triune Two" },
    { source = "a/five", name = "second", kind = "script", worlds = "P99, project triune" },
    { source = "a/six", name = "other2", kind = "plugin", worlds = "Test" },
  }
  local function names(m)
    local out = {}
    for i, e in ipairs(m.items) do out[i] = e.item.name end
    return table.concat(out, ",")
  end
  local function counts(m)
    local out = {}
    for _, e in ipairs(m.list) do if e.head then out[e.head] = e.count end end
    return out
  end
  local m = I.buildModel(view({}, store, { server = "Project Triune" }).addons, "find", "", "")
  check(heads(m) == "For Project Triune|For any server|For other servers", "find groups: " .. heads(m))
  check(names(m) == "for-triune,second,any,other,part,other2", "within a group the index's order: " .. names(m))
  local c = counts(m)
  check(c["For Project Triune"] == 2 and c["For any server"] == 1 and c["For other servers"] == 3,
    "each head counts its rows")
  -- a world's name that only starts with the server's, or has it as a part, is another server's
  local part = view({}, { { source = "x/y", name = "n", kind = "script", worlds = "Project Triune Two" } },
    { server = "Project Triune" }).addons
  check(heads(I.buildModel(part, "find", "", "")) == "For other servers", "a longer name is not that server's")
  local inner = view({}, { { source = "x/z", name = "n", kind = "script", worlds = "Project Triune" } },
    { server = "Triune" }).addons
  check(heads(I.buildModel(inner, "find", "", "")) == "For other servers", "a part of a name is not that server's")
  -- another picked server, and case without case
  local m3 = I.buildModel(view({}, store, { server = "P99" }).addons, "find", "", "")
  check(heads(m3) == "For P99|For any server|For other servers", "another server's find groups: " .. heads(m3))
  check(names(m3) == "second,any,for-triune,other,part,other2", "another server's order: " .. names(m3))
  local ci = view({}, { { source = "c/d", name = "ci", kind = "script", worlds = " P99 , Other" } },
    { server = "p99" }).addons
  check(heads(I.buildModel(ci, "find", "", "")) == "For p99", "world names compare without case")
  -- without a picked server the first group is left out
  local m4 = I.buildModel(view({}, store, { server = "" }).addons, "find", "", "")
  check(heads(m4) == "For any server|For other servers", "no picked server leaves out For <server>: " .. heads(m4))
  check(names(m4) == "any,for-triune,other,part,second,other2", "no picked server keeps the index order: " .. names(m4))
end

-- ---------------------------------------------------------------- tags, tooltips and the updates version text
reset()
do
  local rows = {
    { group = "installed", kind = "script", name = "off", switchable = true, enabled = false, version = "1" },
    { group = "installed", kind = "script", name = "offupd", canUpdate = true, newVersion = "2", version = "1",
      switchable = true, enabled = false },
    { group = "installed", kind = "script", name = "upd", canUpdate = true, newVersion = "2", version = "1",
      switchable = true, enabled = true },
    { group = "installed", kind = "script", name = "ready", version = "1", switchable = true, enabled = true },
  }
  local m = I.buildModel(view(rows).addons, "installed", "", "")
  check(m.byKey["installed:script:off"].tag == "Off", "an off installed row is tagged Off")
  check(m.byKey["installed:script:off"].tagToken == "faint", "Off is C.faint")
  check(m.byKey["installed:script:off"].tag2 == nil, "an off row without an update has one tag")
  check(m.byKey["installed:script:offupd"].tag == "Update"
    and m.byKey["installed:script:offupd"].tag2 == "Off", "an off row with an update is tagged Update and Off")
  check(m.byKey["installed:script:upd"].tag == "Update", "a row with an update is tagged Update")
  check(m.byKey["installed:script:upd"].tagToken == "gold", "Update is C.gold")
  check(m.byKey["installed:script:ready"].tag == nil, "a ready installed row has no tag")
  check(m.byKey["installed:script:upd"].tip == "Script", "an installed row's tooltip names its kind")
  local store = {
    { source = "x/a", name = "a", kind = "script", state = "installed", worlds = "" },
    { source = "x/b", name = "b", kind = "plugin", state = "install", worlds = "" },
  }
  local fm = I.buildModel(view({}, store).addons, "find", "", "")
  check(fm.items[1].tag == "Installed" and fm.items[1].tagToken == "good", "an installed store item is tagged Installed")
  check(fm.items[2].tag == nil, "a store item not installed has no tag")
  check(fm.items[1].tip == "Script" and fm.items[2].tip == "Plugin", "Find rows name their kind in the tooltip")
  local urows = {
    { group = "installed", kind = "script", name = "ready", canUpdate = true, newVersion = "2", version = "1" },
    { group = "installed", kind = "script", name = "approve", canUpdate = true, newVersion = "2", version = "1",
      state = "approval" },
    { group = "installed", kind = "script", name = "caps", canUpdate = true, newVersion = "2", version = "1",
      newCaps = { "net" } },
    { group = "installed", kind = "script", name = "modified", canUpdate = true, newVersion = "2", version = "1",
      state = "modified" },
    { group = "installed", kind = "script", name = "failed", canUpdate = true, newVersion = "", version = "1.5",
      state = "failed" },
    { group = "installed", kind = "script", name = "blocked", canUpdate = false, newVersion = "2", version = "1",
      state = "blocked" },
    { group = "installed", kind = "script", name = "remove", removalReason = "Gone", removalKept = false, version = "1" },
  }
  local um = I.buildModel(view(urows).addons, "updates", "", "")
  local function tagOf(name) return um.byKey["installed:script:" .. name] end
  check(tagOf("ready").tag == nil, "a ready update has no tag")
  check(tagOf("approve").tag == "Asks more" and tagOf("approve").tagToken == "gold", "approval asks more in C.gold")
  check(tagOf("caps").tag == "Asks more", "new permissions ask more too")
  check(tagOf("modified").tag == "Changed files", "a modified row says Changed files")
  check(tagOf("failed").tag == "Failed" and tagOf("failed").tagToken == "danger", "failed is in C.danger")
  check(tagOf("blocked").tag == "Blocked" and tagOf("blocked").tagToken == "danger", "blocked is in C.danger")
  check(tagOf("remove").tag == "Remove?", "a pending removal request says Remove?")
  check(tagOf("approve").tip == "Script", "an update row's tooltip names its kind")
  -- versions: "<old> → <new>", only the version when there is no new version
  check(tagOf("ready").ver == "1 → 2", "an update shows old and new version: " .. tostring(tagOf("ready").ver))
  check(tagOf("failed").ver == "1.5", "with no new version only the version shows: " .. tostring(tagOf("failed").ver))
  check(tagOf("blocked").ver == "1 → 2", "blocked row shows both versions too")
  -- the row's tooltip is drawn in every tab
  reset()
  card(view({ { group = "installed", kind = "script", name = "alpha", version = "1.0" } }))
  check(contains(tips, "Script"), "the row's kind tooltip is drawn")
end

-- ---------------------------------------------------------------- the kind colour table covers every C++ kind
reset()
do
  local file = io.open(CLIENT_ROOT .. "/src/core/addon_manifest.h", "r")
  check(file ~= nil, "addon_manifest.h is readable")
  local source = file:read("a")
  file:close()
  local body = source:match("enum class AddonKind[^\n]*{([^}]*)}")
  check(body ~= nil, "the AddonKind enum is in addon_manifest.h")
  local expected = {
    script = "accent", plugin = "xp", tool = "copper", upscaler = "pet", ui = "gold", hosted = "mana",
    animation = "endurance", scene = "silver",
  }
  local seen = 0
  for word in body:gmatch("%a+") do
    local kind = word:lower()
    local token = expected[kind]
    check(token ~= nil, "the kind colour table covers " .. kind)
    check(palette[token] ~= nil, "the palette has token " .. token)
    check(I.kindColor(kind) == palette[token], "the kind colour for " .. kind .. " is C." .. token)
    seen = seen + 1
  end
  check(seen == 8, "all eight C++ kinds were checked, not " .. seen)
  check(I.kindColor("mystery") == palette.muted, "an unknown kind uses C.muted")
  local old = palette.gold
  palette.gold = { 0.9, 0.8, 0.7, 1 }
  check(I.kindColor("ui") == palette.gold, "the kind colour is read from the palette when used, not copied at load")
  palette.gold = old
end

-- ---------------------------------------------------------------- a row's box sends addonEnabled and does not pick the row
reset()
do
  local rows = {
    { group = "installed", kind = "script", name = "other", switchable = true, enabled = true, version = "1" },
    { group = "installed", kind = "script", name = "target", switchable = true, enabled = true, version = "1" },
  }
  st.tab = "installed"
  st.sel.installed = "installed:script:other"
  switchResult = { value = false, changed = true }
  card(view(rows))
  switchResult = nil
  check(hasCall("addonEnabled", "target"), "the row's box still sends addonEnabled")
  check(st.sel.installed == "installed:script:other", "the box does not pick its row")
  local box, sel
  for _, c in ipairs(checkboxRects) do if c.row == "installed:script:target" then box = c end end
  for _, r in ipairs(selectableRects) do if r.id == "installed:script:target" then sel = r end end
  check(box ~= nil and sel ~= nil and sel.x0 >= box.x1,
    "the row's Selectable starts at or right of the check box, so the box is outside it")
  reset()
  st.tab = "installed"
  st.sel.installed = "installed:script:other"
  selectKey = "installed:script:target"
  card(view(rows))
  selectKey = nil
  check(st.sel.installed == "installed:script:target", "the rest of the bar still picks the row")
  check(selectables >= 2, "every row still has its Selectable for navigation")
end

-- ---------------------------------------------------------------- long manifest texts in the list bar
local LONG_TITLE = string.rep("W", 60)
local LONG_NAME = "a" .. string.rep("b", 31) -- addon_name_ok's longest name (32 bytes)
local LONG_AUTHOR = string.rep("a", 200)
local LONG_DESC = string.rep("d", 200)
local LONG_VER = "1.2.3-beta.10+meta"
local LONG_NEW_VER = "4.5.6-beta.20+meta"
local DETAIL_ICON_GAP = 44 + 12 -- the details' icon and the gap before its text

local function barRects(textH, barH)
  local textY = (barH - textH) / 2
  local out = {}
  for _, r in ipairs(textRects) do if r.y == textY then out[#out + 1] = r end end
  return out
end

reset()
do
  local _, textH = P.T.TextSize("Ag", P.T.font.normal)
  local barH = math.max(26, textH + 4)
  for _, size in ipairs({ { width = 640, win = 960 }, { width = 400, win = 500 } }) do
    for _, tab in ipairs({ "installed", "find", "updates" }) do
      reset()
      availW, winW = size.width, size.win
      st.tab = tab
      if tab == "installed" then
        local row = { group = "installed", kind = "script", name = LONG_NAME, title = LONG_TITLE, version = LONG_VER,
          switchable = true, enabled = true, canUpdate = true, newVersion = "2.0", author = LONG_AUTHOR,
          description = LONG_DESC }
        card(view({ row }))
      elseif tab == "find" then
        local store = { { source = "owner/long", name = LONG_NAME, title = LONG_TITLE, kind = "plugin",
          version = LONG_VER, state = "installed", author = LONG_AUTHOR, description = LONG_DESC, worlds = "",
          caps = {}, needs = {} } }
        card(view({}, store))
      else
        local row = { group = "installed", kind = "script", name = LONG_NAME, title = LONG_TITLE, version = "1.0",
          newVersion = LONG_NEW_VER, canUpdate = true, state = "modified", author = LONG_AUTHOR,
          description = LONG_DESC }
        card(view({ row }))
      end
      check(balanced(), "long texts balance on " .. tab .. " at width " .. size.width)
      local rects = barRects(textH, barH)
      local sawName, sawFullTitle, sawCutTitle, sawFullVer = false, false, false, false
      for _, r in ipairs(rects) do
        check(r.x0 >= -0.001 and r.x1 <= size.width + 0.001,
          "bar text stays inside " .. tab .. " at " .. size.width .. ": " .. r.text)
        if r.text == LONG_NAME then sawName = true end
        if r.text == LONG_TITLE then sawFullTitle = true end
        if #r.text >= 3 and r.text:sub(-3) == "..." then sawCutTitle = true end
        if r.text == LONG_VER or r.text == "1.0 " .. "→" .. " " .. LONG_NEW_VER then sawFullVer = true end
      end
      check(not sawName, "a bar with a title leaves the short name out on " .. tab .. " at " .. size.width)
      check(not sawFullTitle, "the 60-byte title is cut when it does not fit (" .. tab .. " at " .. size.width .. ")")
      table.sort(rects, function(a, b) return a.x0 < b.x0 end)
      for i = 2, #rects do
        check(rects[i - 1].x1 <= rects[i].x0 + 0.001,
          "bar texts do not overlap on " .. tab .. " at " .. size.width .. ": " .. rects[i - 1].text .. " / " .. rects[i].text)
      end
      check(sawCutTitle, "the title is cut with dots on " .. tab .. " at " .. size.width)
      check(sawFullVer, "the version keeps its room on " .. tab .. " at " .. size.width)
    end
  end
end

-- a long title keeps TITLE_MIN: at the width where it, the tag and the version just fit all is whole; one less cuts the
-- version, not the title
reset()
do
  local BAR_LEFT, BAR_RIGHT, TITLE_MIN = 10 + 22, 8, 80 -- padding and check box column; right padding; the title's least width
  local TEXT_GAP, TAG_GAP = 7, 8
  local font = P.T.font.normal
  local _, textH = P.T.TextSize("Ag", font)
  local barH = math.max(26, textH + 4)
  local fits = BAR_LEFT + TITLE_MIN + TEXT_GAP + P.T.TextSize("Update", font) + TAG_GAP + P.T.TextSize(LONG_VER, font)
    + BAR_RIGHT
  local dots = P.T.Fit(LONG_TITLE, TITLE_MIN, font)
  for _, c in ipairs({ { width = fits, whole = true }, { width = fits - 1, whole = false } }) do
    reset()
    availW, winW = c.width, 500
    st.tab = "installed"
    card(view({ { group = "installed", kind = "script", name = LONG_NAME, title = LONG_TITLE, version = LONG_VER,
      switchable = true, enabled = true, canUpdate = true, newVersion = "2.0" } }))
    local sawTitle, sawTag, sawVer = false, false, false
    for _, r in ipairs(barRects(textH, barH)) do
      -- a version cut at a whole letter leaves the title a little more than its least width
      local cutTitle = r.text:sub(1, 1) == "W" and r.text:sub(-3) == "..."
      if r.text == dots or (not c.whole and cutTitle and #r.text >= #dots) then sawTitle = true end
      if r.text == "Update" then sawTag = true end
      if r.text == LONG_VER then sawVer = true end
    end
    check(sawTitle, "the title keeps at least its least width at " .. c.width)
    check(sawTag, "the tag stays at " .. c.width)
    check(sawVer == c.whole, "the version is " .. (c.whole and "whole" or "cut") .. " at " .. c.width)
  end
end

-- ---------------------------------------------------------------- long manifest texts in the details header and the offer
reset()
do
  local longRow = { group = "installed", kind = "script", name = LONG_NAME, title = LONG_TITLE, version = LONG_VER,
    switchable = true, enabled = true, canUpdate = true, newVersion = "2.0", author = LONG_AUTHOR,
    description = LONG_DESC }
  local longStore = { { source = "owner/long", name = LONG_NAME, title = LONG_TITLE, kind = "plugin",
    version = LONG_VER, state = "install", author = LONG_AUTHOR, description = LONG_DESC, worlds = "", caps = {},
    needs = {} } }
  local cases = {
    { tab = "installed", rows = { longRow }, store = {}, kind = "Script by ", status = "2.0 is out",
      button = "button:Update" },
    { tab = "find", rows = {}, store = longStore, kind = "Plugin by ", status = "Not installed",
      button = "button:Install" },
    { tab = "updates", rows = { { group = "installed", kind = "script", name = LONG_NAME, title = LONG_TITLE,
      version = "1.0", newVersion = LONG_NEW_VER, canUpdate = true, state = "modified", author = LONG_AUTHOR,
      description = LONG_DESC } }, store = {}, kind = "Script by ", status = LONG_NEW_VER .. " is out",
      button = "button:Update anyway" },
  }
  local suffix = " · " .. LONG_NAME
  for _, size in ipairs({ { width = 640, win = 960 }, { width = 300, win = 500 } }) do
    for _, c in ipairs(cases) do
      reset()
      availW, winW = size.width, size.win
      st.tab = c.tab
      card(view(c.rows, c.store))
      check(balanced(), "long header texts balance on " .. c.tab .. " at " .. size.width)
      local titleWrapped, descWrapped = false, false
      for _, w in ipairs(wrappedCalls) do
        if w.text == LONG_TITLE and w.wrapped then titleWrapped = true end
        if w.text == LONG_DESC and w.wrapped then descWrapped = true end
      end
      check(titleWrapped, "the title wraps inside the pane on " .. c.tab .. " at " .. size.width)
      check(descWrapped, "the description is wrapped on " .. c.tab .. " at " .. size.width)
      local nameWhole = false
      for _, t in ipairs(drawn) do
        if t == LONG_NAME or t:sub(-#suffix) == suffix then nameWhole = true end
      end
      check(nameWhole, "the short name is whole on " .. c.tab .. " at " .. size.width)
      check(contains(drawn, c.status), "the status label is drawn on " .. c.tab .. " at " .. size.width)
      local statusRect = textRectOf(c.status)
      check(statusRect ~= nil and statusRect.x0 >= 0 and statusRect.x1 <= size.width + 0.001,
        "the status label fits the pane on " .. c.tab .. " at " .. size.width)
      local fullLine = c.kind .. LONG_AUTHOR .. suffix
      check(not contains(drawn, fullLine), "the author line is cut on " .. c.tab .. " at " .. size.width)
      local cut = nil
      for _, t in ipairs(drawn) do
        if t:sub(1, #c.kind) == c.kind and t ~= fullLine then
          cut = t
          check(t:find("...", 1, true) ~= nil, "the cut author line has dots on " .. c.tab .. " at " .. size.width)
          check(P.T.TextSize(t, P.T.font.normal) <= size.width - DETAIL_ICON_GAP + 0.001,
            "the author line fits beside the icon on " .. c.tab .. " at " .. size.width)
        end
      end
      check(cut ~= nil, "the author line is drawn cut on " .. c.tab .. " at " .. size.width)
      check(contains(tips, fullLine), "its full line is the tooltip on " .. c.tab .. " at " .. size.width)
      check(childH["##addonbar"] == 24, "the button bar stays at the pane's foot on " .. c.tab)
      check(contains(events, c.button), "its button stays drawn on " .. c.tab)
    end
  end
end

reset()
do
  -- M.Offer (Find servers' card): its kind/author line is cut and its full text is the tooltip
  availW = 300
  local offer = { name = LONG_NAME, title = LONG_TITLE, version = "1.2", kind = "script", source = "owner/long",
    author = LONG_AUTHOR, description = LONG_DESC, caps = {}, needs = {}, key = "", blocked = "", notes = "",
    page = "" }
  addons.Offer(offer, 1, 0)
  check(balanced(), "the offer balances with long texts")
  local line = "A script by " .. LONG_AUTHOR
  local prefix = "A script by "
  check(not contains(drawn, line), "the offer's kind and author line is cut")
  local cut = nil
  for _, t in ipairs(drawn) do
    if t:sub(1, #prefix) == prefix and t ~= line then
      cut = t
      check(P.T.TextSize(t, P.T.font.normal) <= availW, "the offer's kind and author line fits its card")
    end
  end
  check(cut ~= nil, "the offer's kind and author line is drawn cut")
  check(contains(tips, line), "the offer line's full text is its tooltip")
  local descWrapped = false
  for _, w in ipairs(wrappedCalls) do if w.text == LONG_DESC and w.wrapped then descWrapped = true end end
  check(descWrapped, "the offer's description is wrapped")
  reset()
  availW, winW = 300, 500
  local v = view({}, {}, { offer = offer })
  card(v)
  check(balanced(), "the offer card balances with long texts")
  check(childH["##addonbar"] == 24, "the offer's bar stays at the pane's foot")
  check(contains(events, "button:Install") and contains(events, "button:Cancel"),
    "the offer's buttons stay in view")
end


-- ---------------------------------------------------------------- the status label
reset()
do
  local function is(it, tab, text, token, why)
    local gotText, gotToken = I.statusOf(it, tab)
    check(gotText == text and gotToken == token,
      why .. ": got " .. tostring(gotText) .. "/" .. tostring(gotToken))
  end
  is({ state = "installed" }, "find", "Installed", "good", "Find: installed")
  is({ state = "manual" }, "find", "In your folders", "muted", "Find: in your folders")
  is({ state = "update", version = "2.0" }, "find", "Update: 2.0", "gold", "Find: update")
  is({ state = "unavailable" }, "find", "Not available", "danger", "Find: unavailable")
  is({ state = "install" }, "find", "Not installed", "muted", "Find: not installed")
  for _, tab in ipairs({ "installed", "updates" }) do
    is({ group = "installed", removalReason = "x", removalKept = false, state = "failed", canUpdate = true,
      newVersion = "2.0" }, tab, "Removal requested", "gold", "removal before failed on " .. tab)
    is({ group = "installed", state = "failed", canUpdate = true, newVersion = "2.0", switchable = true,
      enabled = false }, tab, "Failed", "danger", "failed before update and off on " .. tab)
    is({ group = "installed", state = "blocked", canUpdate = true, newVersion = "2.0" }, tab, "Blocked", "danger",
      "blocked on " .. tab)
    is({ group = "installed", canUpdate = true, newVersion = "2.0", switchable = true, enabled = false }, tab,
      "2.0 is out", "gold", "update before off on " .. tab)
    is({ group = "installed", switchable = true, enabled = false }, tab, "Off", "faint", "off on " .. tab)
    is({ group = "installed", switchable = true, enabled = true }, tab, "On", "good", "on on " .. tab)
    is({ group = "server", kind = "plugin" }, tab, "Always on", "muted", "a server's own on " .. tab)
  end
  is({ older = true, blocked = "no" }, "offer", "Older version", "gold", "offer: older before blocked")
  is({ blocked = "no" }, "offer", "Blocked", "danger", "offer: blocked")
  local text, token = I.statusOf({}, "offer")
  check(text == nil and token == nil, "an offer with nothing against it has no status label")
end

-- ---------------------------------------------------------------- facts: order, missing values, source, columns
reset()
do
  local item = { source = "owner/item", name = "item", kind = "script", state = "install", version = "1.0",
    worlds = "Any server", needs = { "dep1" }, size = 2048, minClient = "0.7", caps = {} }
  st.tab = "find"
  card(view({}, { item }))
  local order = { "Version", "1.0", "Made for", "Any server", "Needs", "dep1", "Size", "2 KB", "Needs Hailstone",
    "0.7", "Source", "owner/item" }
  local at = 0
  for _, t in ipairs(order) do
    local idx = textIndexAfter(t, at)
    check(idx ~= nil, "facts draw " .. t .. " in their order")
    if idx then at = idx end
  end
end
reset()
do
  local item = { source = "owner/item", name = "item", kind = "script", state = "install", version = "1.0",
    worlds = "", minClient = "", caps = {}, needs = {} }
  st.tab = "find"
  card(view({}, { item }))
  check(textIndex("Made for") == nil and textIndex("Needs Hailstone") == nil and textIndex("Needs") == nil
    and textIndex("Size") == nil, "a fact whose value is empty is left out")
  check(contains(drawn, "Source"), "a fact with a value stays")
end
reset()
do
  local longSource = "owner/" .. string.rep("a", 30)
  local item = { source = longSource, name = "item", kind = "script", state = "install", version = "1.0",
    caps = {}, needs = {} }
  st.tab = "find"
  card(view({}, { item }))
  resetDraw()
  card(view({}, { item }))
  local bgs = boxBgs()
  local cellH = textHeight(P.T.font.small) + CAPTION_GAP + textHeight(P.T.font.normal)
  local expected = cellH * 2 + FACT_GAP_Y + 2 * BOX_PAD
  check(#bgs == 1, "one facts box background on its second frame, not " .. #bgs)
  check(bgs[1] ~= nil and math.abs((bgs[1].y1 - bgs[1].y0) - expected) < 0.001,
    "a long source takes the full width, one line per row: " .. tostring(bgs[1] and (bgs[1].y1 - bgs[1].y0)))
  local versionR, sourceR = textRectOf("Version", P.T.font.small), textRectOf("Source", P.T.font.small)
  check(versionR ~= nil and sourceR ~= nil, "Version and Source captions are drawn")
  if versionR and sourceR then
    check(math.abs(sourceR.x0 - versionR.x0) < 0.001 and sourceR.y > versionR.y,
      "Source starts its own full-width row below Version")
  end
end
reset()
do
  local item = { source = "owner/item", name = "item", kind = "script", state = "install", version = "1.0",
    worlds = "Any", caps = {}, needs = {} }
  local function captionsAt(width)
    reset()
    availW, winW = width, 500
    st.tab = "find"
    card(view({}, { item }))
    local v, w = textRectOf("Version", P.T.font.small), textRectOf("Made for", P.T.font.small)
    return v, w
  end
  local v2, w2 = captionsAt(300)
  check(v2 ~= nil and w2 ~= nil and math.abs(w2.y - v2.y) < 0.001, "at box width 300 the facts have two columns")
  local v1, w1 = captionsAt(299)
  check(v1 ~= nil and w1 ~= nil and w1.y > v1.y, "at box width 299 the facts have one column")
end

-- ---------------------------------------------------------------- signing: Not signed only, in gold, for unsigned
reset()
do
  local function detailsNotSigned(signed, explicit)
    reset()
    local row = { group = "installed", kind = "script", name = "a", version = "1.0", source = "owner/a",
      caps = {} }
    if explicit then row.signed = signed end
    card(view({ row }))
    local found = false
    for _, t in ipairs(drawn) do if t == "Not signed" then found = true end end
    return found, coloredWith("Not signed", "gold")
  end
  local found, gold = detailsNotSigned(false, true)
  check(found and gold, "an unsigned detail shows Not signed in C.gold under its source")
  check(not detailsNotSigned(true, true), "a signed detail says nothing about signing")
  check(not detailsNotSigned(nil, false), "an unknown signing says nothing")
  local noSource = {
    { group = "server", kind = "plugin", name = "srv", signed = false },
    { group = "manual", kind = "script", name = "man", signed = false },
  }
  for _, key in ipairs({ "server:plugin:srv", "manual:script:man" }) do
    reset()
    st.sel.installed = key
    card(view(noSource))
    local foundNS = false
    for _, t in ipairs(drawn) do if t == "Not signed" then foundNS = true end end
    check(not foundNS and textIndex("Source") == nil,
      key .. " without a source has no Source cell and does not say Not signed")
  end
  local function checkNoOldSigning(where)
    for _, t in ipairs(drawn) do
      check(not t:find("Signed by its maker", 1, true), where .. " never says Signed by its maker: " .. t)
      check(not t:find("Signed with key", 1, true), where .. " never says Signed with key: " .. t)
    end
    for _, t in ipairs(tips) do
      check(not t:find("Signed by its maker", 1, true) and not t:find("Signed with key", 1, true),
        where .. " never says it in a tooltip")
    end
  end
  local unsigned = { name = "a", version = "1", kind = "script", source = "owner/a", key = "", caps = {},
    needs = {}, blocked = "", notes = "", page = "" }
  reset()
  st.tab = "installed"
  card(view({}, {}, { offer = unsigned }))
  check(contains(drawn, "Not signed") and coloredWith("Not signed", "gold"),
    "an unsigned offer marks Not signed in C.gold under its source")
  check(coloredWith("Not signed: later versions come from whoever controls the repository.", "gold"),
    "the unsigned note stays in C.gold")
  checkNoOldSigning("an unsigned offer")
  local signedOffer = {}
  for k, v in pairs(unsigned) do signedOffer[k] = v end
  signedOffer.key = "KEY"
  reset()
  st.tab = "installed"
  card(view({}, {}, { offer = signedOffer }))
  local said = false
  for _, t in ipairs(drawn) do
    if t:find("Not signed", 1, true) then said = true end
  end
  check(not said, "a signed offer says nothing about signing")
  checkNoOldSigning("a signed offer")
  reset()
  addons.Offer(signedOffer, 1, 0)
  checkNoOldSigning("Find servers' card")
  reset()
  addons.Offer(unsigned, 1, 0)
  check(coloredWith("Not signed: later versions come from whoever controls the repository.", "gold"),
    "Find servers' card keeps the unsigned note in C.gold")
  checkNoOldSigning("Find servers' card unsigned")
end

-- ---------------------------------------------------------------- permissions: strong ones first, warnings in their box
reset()
do
  local row = { group = "installed", kind = "script", name = "a", version = "1.0",
    caps = { "read", "net", "send" }, strongCaps = { "net" } }
  card(view({ row }))
  local whatI, payI = textIndex("What it may do"), textIndex("Pay attention")
  local netI, alsoI = textIndex("net"), textIndex("Also")
  local readI, sendI = textIndex("read"), textIndex("send")
  check(whatI and payI and netI and alsoI and readI and sendI and whatI < payI and payI < netI and netI < alsoI
    and alsoI < readI and readI < sendI,
    "strong permissions are listed under Pay attention before Also and the others")
  check(coloredWith("!", "gold"), "a strong permission's ! is C.gold")
  check(coloredWith("net", "text") and not coloredWith("net", "gold"),
    "a strong permission's text is C.text, not C.gold")
  check(coloredWith("Pay attention", "gold"), "Pay attention is C.gold")
  check(coloredWith("Also", "muted"), "Also is C.muted")
  check(coloredWith("read", "text"), "an ordinary permission's text is C.text")
  local mutedDots = 0
  for _, c in ipairs(circleList) do
    if c.r == palette.muted[1] and c.g == palette.muted[2] and c.b == palette.muted[3] then
      mutedDots = mutedDots + 1
    end
  end
  check(mutedDots == 2, "the two ordinary permissions have dots in C.muted, not " .. mutedDots)
  check(circles == 2, "strong permissions have no dot, the two ordinary ones have one each: " .. circles)
end
reset()
do
  local row = { group = "installed", kind = "script", name = "a", version = "1.0", caps = { "net" },
    strongCaps = { "net" } }
  card(view({ row }))
  check(contains(drawn, "Pay attention") and contains(drawn, "net") and not contains(drawn, "Also"),
    "an add-on whose permissions are all strong has no empty Also heading")
  check(circles == 0, "an all-strong list has no dots, not " .. circles)
end
reset()
do
  local row = { group = "installed", kind = "script", name = "a", version = "1.0", caps = { "read" } }
  card(view({ row }))
  check(contains(drawn, "read") and not contains(drawn, "Pay attention") and not contains(drawn, "Also"),
    "without strong permissions the list has no sub-heads")
end
reset()
do
  local cases = {
    { kind = "plugin", prefix = "A plugin is a program", heading = true },
    { kind = "tool", prefix = "A tool is a program", heading = false },
    { kind = "upscaler", prefix = "An upscaler runs inside", heading = false },
    { kind = "ui", prefix = "A UI pack can call", heading = false },
    { kind = "hosted", prefix = "A hosted add-on is code", heading = false },
    { kind = "animation", prefix = "An animation pack is clips", heading = false },
    { kind = "scene", prefix = "A scene is models", heading = false },
  }
  for _, c in ipairs(cases) do
    reset()
    local item = { source = "owner/" .. c.kind, name = c.kind, kind = c.kind, state = "install", version = "1",
      caps = { "read" }, strongCaps = {}, needs = {} }
    st.tab = "find"
    card(view({}, { item }))
    local warning = nil
    for _, t in ipairs(drawn) do if t:sub(1, #c.prefix) == c.prefix then warning = t end end
    check(warning ~= nil, "the " .. c.kind .. " warning is drawn")
    check(contains(drawn, "What it may do") == c.heading,
      "the " .. c.kind .. (c.heading and " has" or " has no") .. " permissions heading")
    if warning then
      local token = c.heading and "muted" or "text"
      check(coloredWith(warning, token), "the " .. c.kind .. " warning is C." .. token)
    end
    if not c.heading then
      check(not contains(drawn, "read"), "the " .. c.kind .. " shows no game permissions")
    end
  end
end

-- ---------------------------------------------------------------- boxes: background height measured from content
reset()
do
  local row = { group = "installed", kind = "script", name = "a", version = "1.0", source = "owner/a",
    caps = { "read", "net" }, strongCaps = { "net" } }
  local v = view({ row })
  card(v)
  check(#boxBgs() == 0, "a box's first frame has no background")
  resetDraw()
  card(v)
  local b2 = boxBgs()
  check(#b2 == 2, "the facts and permissions boxes have a background on their second frame, not " .. #b2)
  local cellH = textHeight(P.T.font.small) + CAPTION_GAP + textHeight(P.T.font.normal)
  local factsH = cellH * 2 + FACT_GAP_Y + 2 * BOX_PAD
  local permLines = 5 -- heading, Pay attention, strong, Also, ordinary
  local permsH = permLines * textHeight(P.T.font.normal) + (permLines - 1) * ITEM_GAP + 2 * BOX_PAD
  table.sort(b2, function(a, b) return (a.y1 - a.y0) < (b.y1 - b.y0) end)
  check(#b2 == 2 and math.abs((b2[1].y1 - b2[1].y0) - factsH) < 0.001
    and math.abs((b2[2].y1 - b2[2].y0) - permsH) < 0.001,
    "the boxes' backgrounds are as high as their content plus padding: "
      .. tostring(b2[1] and (b2[1].y1 - b2[1].y0)) .. ", " .. tostring(b2[2] and (b2[2].y1 - b2[2].y0)))
  resetDraw()
  card(v)
  local b3 = boxBgs()
  table.sort(b3, function(a, b) return (a.y1 - a.y0) < (b.y1 - b.y0) end)
  check(#b3 == 2 and math.abs((b3[1].y1 - b3[1].y0) - factsH) < 0.001
    and math.abs((b3[2].y1 - b3[2].y0) - permsH) < 0.001,
    "the third frame has the same box heights, no creep")
end
reset()
do
  local rows = {
    { group = "installed", kind = "script", name = "a", version = "1.0", caps = { "one" } },
    { group = "installed", kind = "script", name = "b", version = "1.0", caps = { "one", "two", "three" } },
  }
  local v = view(rows)
  st.sel.installed = "installed:script:a"
  card(v)
  card(v)
  check(#boxBgs() == 2, "item a's boxes draw their backgrounds on the second frame")
  resetDraw()
  st.sel.installed = "installed:script:b"
  card(v)
  check(#boxBgs() == 0, "another item's box height is not reused on its first frame")
  check(st.detailKey == "installed:script:b", "the box heights belong to the new item")
  resetDraw()
  card(v)
  check(#boxBgs() == 2, "item b's boxes draw their backgrounds on their second frame")
end

-- ---------------------------------------------------------------- the install pane has the same boxes
reset()
do
  local offer = { name = "a", version = "2.0", kind = "script", source = "owner/a", key = "",
    caps = { "read" }, needs = { "dep1" }, description = "d", installedVersion = "1.0", blocked = "",
    notes = "", page = "" }
  st.tab = "installed"
  card(view({}, {}, { offer = offer }))
  check(contains(drawn, "Version") and contains(drawn, "Installed now") and contains(drawn, "1.0")
    and contains(drawn, "Source") and contains(drawn, "owner/a"), "the offer's facts box shows its facts")
  check(contains(drawn, "It asks to:") and contains(drawn, "read") and contains(drawn, "Other add-ons:")
    and contains(drawn, "dep1"), "the offer's permissions box shows its permissions and needs")
  local ver, src = textRectOf("Version", P.T.font.small), textRectOf("Source", P.T.font.small)
  check(ver ~= nil and src ~= nil and src.y > ver.y, "the offer's Source is the last, full-width fact")
  reset()
  local older = {}
  for k, v in pairs(offer) do older[k] = v end
  older.older = true
  st.tab = "installed"
  card(view({}, {}, { offer = older }))
  check(contains(drawn, "Older version"), "an older offer's header has the Older version label")
end

return checks
