-- The add-on manager's card on the login screen (view.addons, docs/addons.md): a list on the left, the picked
-- add-on's details on the right, three tabs above.
--   Installed   the add-ons in this folder, in groups: "Installed", "In your folders" (by hand), "From <server>"
--   Find        the store's add-ons (view.addons.store); a link to one from somewhere else goes in the footer
--   Updates     newer versions and removal requests, in groups: "Ready", "Asks for more, needs your OK",
--               "Needs a look"
-- An install card (view.addons.offer) takes the right pane on any tab. A Find Install whose look returns the item as
-- it was shown installs in that same press without a card and the card stays on its tab; anything else shows a card,
-- and nothing in a card is installed until its Install is pressed. Find servers (login.lua) draws the same card with
-- M.Offer (its Install still shows the Installed tab).
--
--   local addons = dofile("lib/addons_screen.lua")
--   addons.Card(view, s, bh)     the card's body; true when the link field was written (login.lua then redraws)
--   addons.Offer(o, s, bh)       an install card (Find servers)
--   addons.ReviewPending()       a notice's Review: the Updates tab, its first pending row picked
local P = dofile("lib/pregame.lua")
local T = P.T
local C = T.color
local API = hs.UI
local D = dofile("lib/addons_details.lua")

local M = {}

local ENTER = ui.InputTextFlags.EnterReturnsTrue

-- Design pixels (times s) for the layout.
local BAR_H = 26         -- a list row's bar height
local BAR_ROOM = 12      -- the room above and below the hairline above the details' button bar
local BAR_LINE = 1       -- that hairline's thickness
local BAR_GAP = 3        -- the gap between two bars
local BAR_RADIUS = 4     -- a bar's rounding
local BAR_STRIP = 4      -- the kind colour strip at a bar's left
local BAR_PAD_L = 10     -- a bar's left padding, before the check box or text
local BAR_PAD_R = 8      -- a bar's right padding, after the version
local CHECK_COL = 22     -- the check box's column in a bar (Installed rows all start their text after it)
local TEXT_GAP = 7       -- the gap after the title or name
local TITLE_MIN = 80     -- a long title's least width in a bar, before the tags and the version give way
local TAG_GAP = 8        -- the gap between the tag and the version
local SELECT_THICK = 1.5 -- the selected bar's outline thickness
local FILTER_W = 170     -- the kind filter's width
local BUTTON_PAD = 16    -- the room a button takes beyond its label
local LIST_SHARE = 0.43  -- the list's share of the card's width (the details take the rest)
local NARROW_W = 620     -- below this width the details go under the list
local NARROW_LIST_H = 260 -- the list's height then (the search line and Update all sit inside it)
local NARROW_DETAIL_H = 200 -- the details' height under it: fixed, so the card's height does not grow frame by frame
local BODY_MAX = 590     -- the list and the details: at most this tall, and at least BODY_MIN
local BODY_MIN = 200
-- The card's own metrics (pregame.lua P.Begin pushes them): a button or field is its text line plus FRAME_PAD_Y above and
-- below, and every item is followed by ITEM_GAP_Y. They are measured from the text height, never from the last frame.
local FRAME_PAD_Y = 5    -- the frame padding (times the scale)
local ITEM_GAP_Y = 7     -- the item spacing, down (times the scale)
local ITEM_GAP_X = 8     -- the item spacing, across: the gap between two buttons of a bar
local CARD_PAD_Y = 16    -- the card's bottom window padding
local CARD_MARGIN = 18   -- the room left under the card's footer: more than login.lua's 16, or the card would scroll
local FOOTER_GAP = 4     -- the Dummy above the footer
local TOOLS_ROOM = 12    -- the search line's room beyond its text

-- A button or field's height, from the text line height lh.
local function frameH(lh, s)
  return lh + 2 * FRAME_PAD_Y * s
end

-- The room the card takes under its body: the item gap, the footer's Dummy, the status line with its gap, the buttons'
-- line, the bottom padding and the margin. The body's top is measured on the screen (cy), so the header is not counted again.
local function belowBody(lh, s)
  return (2 * ITEM_GAP_Y + FOOTER_GAP) * s + lh + ITEM_GAP_Y * s + frameH(lh, s) + (CARD_PAD_Y + CARD_MARGIN) * s
end
local QUERY_MAX = 256    -- the search text's longest length
local LINK_MAX = 400     -- the link field's longest length
local QUEUE_WAIT = 60    -- frames the Update all queue waits for a row it sent to leave the ready group, then goes on
local STORE_LOOK_TIP = "Downloads and installs it. If it asks for more than shown here, you are asked first."
local STORE_INSTALLING = "Installing..."
local STORE_INSTALLED = "Installed"
local STORE_CHANGED = "This changed since you looked: check it and press Install."
local ONE_CLICK_IDLE = 3 -- frames with no offer and no look shown before a press is forgotten (the view lags one frame)
local LINK_BUTTONS = { "Look", "Cancel" }
local CLOSE = { "Close" }
local HEADER_GAP = 12      -- the room between the server's name and Close in the header line
local SERVER_LABEL = "Server: " -- muted, before the picked server's name in the header line

local TABS = { "installed", "find", "updates" }
local TEST_TABS = { store = "find", mine = "installed", updates = "updates" }
local KINDS = {
  { "", "All kinds" }, { "script", "Scripts" }, { "plugin", "Plugins" }, { "tool", "Tools" },
  { "upscaler", "Upscalers" }, { "ui", "Interfaces" }, { "hosted", "Hosted" }, { "animation", "Animations" },
  { "scene", "Scenes" },
}
local KIND_NAME = {
  script = "Script", plugin = "Plugin", tool = "Tool", upscaler = "Upscaler", ui = "Interface",
  hosted = "Hosted add-on", animation = "Animation pack", scene = "Scene",
}
-- Kind colours as palette tokens, read from T.color when drawn (lib/palettes.lua; colour-vision modes included).
local KIND_COLOR = {
  script = "accent", plugin = "xp", tool = "copper", upscaler = "pet", ui = "gold", hosted = "mana",
  animation = "endurance", scene = "silver",
}
local ARROW = "→" -- the UI fonts have U+2192 (other Modern labels, such as the hotbar manager's, draw it too)
local READY_HEAD, ASK_HEAD, LOOK_HEAD = "Ready", "Asks for more, needs your OK", "Needs a look"

-- The screen's state. `sel` is the picked key per tab; `model` the list built from the view (rebuilt when the view,
-- the tab, the search or the kind changes); `summary` the counts and labels of the view.
local st = {
  tab = "installed",
  pending = nil,        -- a tab to select next frame
  query = "",           -- the search text
  kind = "",            -- the kind filter ("" for all)
  link = false,         -- the footer's link field is open
  sel = {},
  model = nil,
  summary = nil,
  tested = nil,         -- test.addontab as last applied
  ask = nil,            -- a switch that needs a confirmation: { id, question, action, key, on }
  askOpen = false,
  removeName = nil,    -- the add-on the Remove question is about
  removeKey = nil,     -- what LoginDo "addonRemove" gets: switchKey of that row
  removeManual = false, -- a hand-placed add-on: deleted for good, the question's note is removeWarning
  removeWarning = "",  -- its warning (the row's removeWarning)
  removeAsk = false,    -- the question opens next frame
  queue = nil,          -- Update all ready: { names, sent, waited } while its updates go one after another
  acted = false,        -- a call into the client went out this frame
  browseAsked = false,  -- addonBrowse was sent and the view has not yet shown the fetch begun or done
  drawnFrame = nil,     -- the frame the card was last drawn in: a queue left over from a frame with no card ends
  boxH = {},            -- the details boxes' heights keyed by box id (addons_details.lua)
  detailKey = nil,      -- the picked item's key the box heights belong to
  oneClick = nil,       -- a Find Install/Update whose look is under way: what the list showed, and its look state
  installing = nil,     -- Find installs started here, by source, until each is installed or fails: { sawRow, sawBusy,
                        -- statusError, name, kind }
  changedKey = nil,     -- the offer key of a store offer that changed since the look: its card says so
}

-- Calls into the client (the add-on manager's keys, docs/addons.md). The client keeps only the last action of a frame,
-- so a call marks the frame and the queue sends nothing in a frame that already has one.
local function LoginDo(...)
  st.acted = true
  return API.pregame.LoginDo(...)
end
local function LoginSet(...) return API.pregame.LoginSet(...) end

-- The lower-cased search text of each item (weak: the items belong to the view).
local hays = setmetatable({}, { __mode = "k" })

-- ---------------------------------------------------------------- data
local function str(v) return v or "" end

local function sameName(a, b) return str(a):lower() == str(b):lower() end

local function statusErrorText(a)
  local line = a and a.status
  if line and line.error == true then return str(line.text) end
  return ""
end

-- SemVer 2.0.0 precedence as core/version.cpp compares it, for whether a store offer is older than what was shown.
local function allDigits(s) return s ~= "" and s:match("^%d+$") ~= nil end

local function verNumber(s)
  if not allDigits(s) or (#s > 1 and s:sub(1, 1) == "0") then return nil end
  local n = tonumber(s)
  if not n or n > 4294967295 then return nil end
  return n
end

local function verIdentifier(s) return s ~= "" and s:match("^[%w%-]+$") ~= nil end

local function parseVer(text)
  text = str(text)
  if text:sub(1, 1) == "v" or text:sub(1, 1) == "V" then text = text:sub(2) end
  local plus = text:find("+", 1, true)
  if plus then
    local build = text:sub(plus + 1)
    while true do
      local dot = build:find(".", 1, true)
      local field = dot and build:sub(1, dot - 1) or build
      if not verIdentifier(field) then return nil end
      if not dot then break end
      build = build:sub(dot + 1)
    end
    text = text:sub(1, plus - 1)
  end
  local core, pre = text, nil
  local dash = text:find("-", 1, true)
  if dash then
    core, pre = text:sub(1, dash - 1), text:sub(dash + 1)
    if pre == "" then return nil end
  end
  local parts, pos = {}, 1
  for i = 1, 2 do
    local dot = core:find(".", pos, true)
    if not dot then return nil end
    parts[i] = verNumber(core:sub(pos, dot - 1))
    if not parts[i] then return nil end
    pos = dot + 1
  end
  local last = core:sub(pos)
  if last:find(".", 1, true) then return nil end
  parts[3] = verNumber(last)
  if not parts[3] then return nil end
  local pres = {}
  if pre then
    local rest = pre
    while true do
      local dot = rest:find(".", 1, true)
      local field = dot and rest:sub(1, dot - 1) or rest
      if not verIdentifier(field) or (allDigits(field) and not verNumber(field)) then return nil end
      pres[#pres + 1] = field
      if not dot then break end
      rest = rest:sub(dot + 1)
      if rest == "" then return nil end
    end
  end
  return { major = parts[1], minor = parts[2], patch = parts[3], pre = pres }
end

local function compareVer(a, b)
  for _, key in ipairs({ "major", "minor", "patch" }) do
    if a[key] ~= b[key] then return a[key] < b[key] and -1 or 1 end
  end
  if #a.pre == 0 or #b.pre == 0 then
    if #a.pre == #b.pre then return 0 end
    return #a.pre == 0 and 1 or -1
  end
  for i = 1, math.min(#a.pre, #b.pre) do
    local x, y = a.pre[i], b.pre[i]
    local xn, yn = allDigits(x), allDigits(y)
    if xn and yn then
      if #x ~= #y then return #x < #y and -1 or 1 end
      if x ~= y then return x < y and -1 or 1 end
    elseif xn ~= yn then
      return xn and -1 or 1
    elseif x ~= y then
      return x < y and -1 or 1
    end
  end
  if #a.pre ~= #b.pre then return #a.pre < #b.pre and -1 or 1 end
  return 0
end

-- A store need's text without the ending needs_text gives it ("." or " (optional)."), so it can be compared with the
-- offer need's longer sentence (offer_needs), which starts with the same words then ":" or ",".
local function needPrefix(text)
  text = str(text)
  local optional = " (optional)."
  if #text >= #optional and text:sub(-#optional) == optional then
    return text:sub(1, #text - #optional)
  end
  if text:sub(-1) == "." then return text:sub(1, #text - 1) end
  return text
end

local function needMatches(shown, offered)
  local base = needPrefix(shown)
  if base == "" then return false end
  local text = str(offered)
  if text:sub(1, #base) ~= base then return false end
  local after = text:sub(#base + 1, #base + 1)
  return after == ":" or after == ","
end

-- No offer need may be one the seen item did not have (a dependency swapped for another, or one raised, does not match).
local function needsAreSeen(seen, o)
  local shown = seen.needs or {}
  local offered = o.needs or {}
  if #offered > #shown then return false end
  local used = {}
  for _, need in ipairs(offered) do
    local found = false
    for i, had in ipairs(shown) do
      if not used[i] and needMatches(had, need) then
        used[i], found = true, true
        break
      end
    end
    if not found then return false end
  end
  return true
end

local function offerHasNewCaps(seen, o)
  for _, c in ipairs(o.caps or {}) do
    if not (seen.caps and seen.caps[str(c)]) then return true end
  end
  return false
end

-- Whether a store offer is the add-on the list showed, unchanged in everything that matters: the same source (both
-- are addon_source_text as the client writes them), name, kind, signature, start behaviour and permissions (no new
-- ones), a version not older than the shown one, no blocked reason, host first or named-by, no needs the shown item
-- did not have, and no bundled code the details did not show. Nor may it ask for more than the installed version does
-- or replace files the player changed: the list does not say so, the card does.
local function sameAsSeen(seen, o)
  if not seen or not o then return false end
  if str(o.source) ~= str(seen.source) then return false end
  if str(o.name) ~= str(seen.name) or str(o.kind) ~= str(seen.kind) then return false end
  if str(o.blocked) ~= "" or str(o.hostFirst) ~= "" or str(o.neededBy) ~= "" then return false end
  if o.older == true or str(o.bundled) ~= "" then return false end
  if #(o.newCaps or {}) > 0 or #(o.modified or {}) > 0 then return false end
  if (o.autoload == true) ~= (seen.autoload == true) then return false end
  if (str(o.key) ~= "") ~= (seen.signed == true) then return false end
  if offerHasNewCaps(seen, o) then return false end
  if not needsAreSeen(seen, o) then return false end
  if str(o.version) ~= str(seen.version) then
    local a, b = parseVer(o.version), parseVer(seen.version)
    if not (a and b) or compareVer(a, b) < 0 then return false end
  end
  return true
end

-- Whether the changed offer's card should carry the gold "changed" line: only caps, signature, name or kind changed,
-- and not when the card explains itself (blocked, host first, older, needs) or the change is not shown on that card.
local function changedLineWanted(seen, o)
  if str(o.blocked) ~= "" or str(o.hostFirst) ~= "" or o.older == true then return false end
  if str(o.bundled) ~= "" or (o.autoload == true) ~= (seen.autoload == true) then return false end
  if not needsAreSeen(seen, o) then return false end
  if offerHasNewCaps(seen, o) then return true end
  if (str(o.key) ~= "") ~= (seen.signed == true) then return true end
  return str(o.name) ~= str(seen.name) or str(o.kind) ~= str(seen.kind)
end

local function offerSignature(o)
  return "offer:" .. str(o.source) .. ":" .. str(o.name) .. ":" .. str(o.version)
end

local function seenOfStoreItem(it, a)
  local caps, needs = {}, {}
  for _, c in ipairs(it.caps or {}) do caps[str(c)] = true end
  for i, text in ipairs(it.needs or {}) do needs[i] = str(text) end
  return {
    source = str(it.source), name = str(it.name), kind = str(it.kind), version = str(it.version),
    caps = caps, signed = it.signed == true, needs = needs, autoload = it.autoload == true,
    sawInspecting = false, idle = 0, matched = false, sent = false, offerKey = nil,
    statusError = statusErrorText(a),
  }
end

-- Remembers a Find install (Install, Update to or a card's Install), one entry per source, until its item state says
-- it is there or the view says it failed.
local function beginInstalling(a, source, name, kind)
  local key = str(source)
  st.installing = st.installing or {}
  st.installing[key] = {
    source = key, name = str(name), kind = str(kind), sawRow = false, sawBusy = false,
    statusError = statusErrorText(a),
  }
end

local function pendingRemoval(r)
  return str(r.removalReason) ~= "" and not r.removalKept
end

local function hasUpdate(r)
  return r.canUpdate == true and str(r.newVersion) ~= ""
end

-- The kind's colour table, read from T.color now (palettes and colour-vision modes change it in place).
local function kindColor(kind)
  return C[KIND_COLOR[kind] or "muted"] or C.muted
end

-- Whether a comma-separated list of world names names `server` (whole names, compared without case).
local function worldsHas(worlds, server)
  if server == "" then return false end
  local want = server:lower()
  for part in (str(worlds) .. ","):gmatch("([^,]*),") do
    local name = part:match("^%s*(.-)%s*$")
    if name ~= "" and name:lower() == want then return true end
  end
  return false
end

-- A row's tags and their palette tokens, by tab (nil when it has none). An installed row can show both Update and Off.
local function rowTags(it, tab)
  if tab == "find" then
    if it.state == "installed" then return "Installed", "good" end
    return nil
  end
  if tab == "updates" then
    if pendingRemoval(it) then return "Remove?", "danger" end
    local state = str(it.state)
    if state == "blocked" then return "Blocked", "danger" end
    if state == "failed" then return "Failed", "danger" end
    if state == "modified" then return "Changed files", "gold" end
    if state == "approval" or #(it.newCaps or {}) > 0 then return "Asks more", "gold" end
    return nil
  end
  local tag1, token1
  if hasUpdate(it) then tag1, token1 = "Update", "gold" end
  if it.switchable == true and it.enabled == false then
    if tag1 then return tag1, token1, "Off", "faint" end
    return "Off", "faint"
  end
  return tag1, token1
end

-- A row's version text: Updates show the old and new version with an arrow.
local function rowVersion(it, tab)
  local old, new = str(it.version), str(it.newVersion)
  if tab ~= "updates" or new == "" then return old end
  if old == "" then return new end
  return old .. " " .. ARROW .. " " .. new
end

-- Which Updates group a row is in; nil when it is in none. A modified, blocked or failed row, and a removal request, are
-- in "Needs a look" whatever canUpdate says (a blocked one cannot update; a failed check has no new version, but its
-- Try again stays). A row the client lets update is in "Asks for more" when it asks for more, else in "Ready".
local function updateGroup(r)
  if pendingRemoval(r) then return LOOK_HEAD end
  local state = str(r.state)
  if state == "modified" or state == "blocked" or state == "failed" then return LOOK_HEAD end
  if r.canUpdate ~= true then return nil end
  if state == "approval" or #(r.newCaps or {}) > 0 then return ASK_HEAD end
  if hasUpdate(r) then return READY_HEAD end
  return nil
end

-- The switch key the server expects: a manual script and plugin may share a name ("manual:<kind>:<name>").
local function switchKey(r)
  if r.group == "manual" then return "manual:" .. str(r.kind) .. ":" .. str(r.name) end
  return r.name
end

-- Whether a row has a Remove: an installed add-on, or a hand-placed one the server's check says can go.
local function removable(r)
  return r.group == "installed" or (r.group == "manual" and r.canRemove == true)
end

local function rowKey(r)
  return str(r.group) .. ":" .. str(r.kind) .. ":" .. str(r.name)
end

local function haystack(it)
  local h = hays[it]
  if not h then
    h = (str(it.title) .. "\n" .. str(it.name) .. "\n" .. str(it.description) .. "\n" .. str(it.author)):lower()
    hays[it] = h
  end
  return h
end

-- The counts for the tab labels, and the Update-all count (with the ready rows picked out).
local function summarize(a)
  local sum = { installed = 0, updates = 0, ready = {}, src = a }
  for _, r in ipairs(a.rows or {}) do
    if r.group == "installed" then sum.installed = sum.installed + 1 end
    local group = updateGroup(r)
    if group then sum.updates = sum.updates + 1 end
    if group == READY_HEAD then sum.ready[#sum.ready + 1] = r end
  end
  sum.labels = {
    installed = sum.installed > 0 and string.format("Installed (%d)###installed", sum.installed) or "Installed###installed",
    find = "Find###find",
    updates = sum.updates > 0 and string.format("Updates (%d)###updates", sum.updates) or "Updates###updates",
  }
  sum.readyLabel = string.format("Update all ready (%d)", #sum.ready)
  return sum
end

local function passes(it, q, kind)
  if kind ~= "" and it.kind ~= kind then return false end
  return q == "" or haystack(it):find(q, 1, true) ~= nil
end

-- The list for a tab: group heads (with their counts), then item entries. Built only when its inputs change; what
-- does not change per frame (tag, version text, tooltip) is cached on the entry here.
local function buildModel(a, tab, q, kind)
  local m = { src = a, tab = tab, q = q, kind = kind, list = {}, byKey = {}, items = {} }
  local function addHead(head, count)
    m.list[#m.list + 1] = { head = head, count = count, countText = tostring(count) }
  end
  local function add(it, key)
    local tag, tagToken, tag2, tag2Token = rowTags(it, tab)
    -- The bar shows a title without the short name, so the tooltip names it.
    local tip = KIND_NAME[it.kind] or str(it.kind)
    if str(it.title) ~= "" then tip = tip .. " (" .. str(it.name) .. ")" end
    local e = {
      item = it, key = key, tag = tag, tagToken = tagToken, tag2 = tag2, tag2Token = tag2Token,
      ver = rowVersion(it, tab), tip = tip,
    }
    m.list[#m.list + 1] = e
    m.byKey[key] = e
    m.items[#m.items + 1] = e
  end
  local function addGroup(head, bucket)
    if #bucket == 0 then return end
    addHead(head, #bucket)
    for _, v in ipairs(bucket) do add(v.it, v.key) end
  end
  if tab == "installed" then
    local heads = {
      installed = "Installed", manual = "In your folders",
      server = "From " .. (a.server ~= "" and a.server or "this server"),
    }
    for _, g in ipairs({ "installed", "manual", "server" }) do
      local bucket = {}
      for _, r in ipairs(a.rows or {}) do
        if r.group == g and passes(r, q, kind) then bucket[#bucket + 1] = { it = r, key = rowKey(r) } end
      end
      addGroup(heads[g], bucket)
    end
  elseif tab == "find" then
    local buckets = { {}, {}, {} }
    local heads = { a.server ~= "" and ("For " .. a.server) or nil, "For any server", "For other servers" }
    for _, it in ipairs(a.store or {}) do
      if passes(it, q, kind) then
        local worlds = str(it.worlds)
        local g = 3
        if a.server ~= "" and worldsHas(worlds, a.server) then g = 1
        elseif worlds == "" then g = 2 end
        buckets[g][#buckets[g] + 1] = { it = it, key = "store:" .. str(it.source) }
      end
    end
    for g = 1, 3 do
      if heads[g] then addGroup(heads[g], buckets[g]) end
    end
  else
    for _, g in ipairs({ READY_HEAD, ASK_HEAD, LOOK_HEAD }) do
      local bucket = {}
      for _, r in ipairs(a.rows or {}) do
        if updateGroup(r) == g and passes(r, q, kind) then bucket[#bucket + 1] = { it = r, key = rowKey(r) } end
      end
      addGroup(g, bucket)
    end
  end
  return m
end

-- The model for the view now. A selection that no longer shows is replaced by the first item.
local function currentModel(a)
  if not st.summary or st.summary.src ~= a then st.summary = summarize(a) end
  local m = st.model
  if not (m and m.src == a and m.tab == st.tab and m.q == st.query and m.kind == st.kind) then
    m = buildModel(a, st.tab, st.query, st.kind)
    st.model = m
  end
  local key = st.sel[st.tab]
  if not (key and m.byKey[key]) then
    st.sel[st.tab] = m.items[1] and m.items[1].key or nil
  end
  return m
end

-- ---------------------------------------------------------------- text helpers
-- The card's scale this frame (set by M.Card before anything is drawn).
local cardScale = 1

local function kindLabel(it)
  -- An offer or store item says autoload; an installed row says managed, and a managed script is an autoload one.
  if it.autoload or (it.managed and it.kind == "script") then return "Managed add-on" end
  return KIND_NAME[it.kind] or str(it.kind)
end

local function kindCaption(k)
  for _, pair in ipairs(KINDS) do
    if pair[1] == k then return pair[2] end
  end
  return "All kinds"
end

-- Text cut to `room`; empty when even its cut with dots would not fit (so nothing overlaps).
local function fitRoom(text, room, font)
  if text == nil or text == "" or room <= 0 then return "" end
  if T.TextSize(text, font) <= room then return text end
  local cut = T.Fit(text, room, font)
  if T.TextSize(cut, font) > room then return "" end
  return cut
end

-- The details drawing lives in lib/addons_details.lua; it draws with this file's shared helpers and state.
D.init({
  state = st, getScale = function() return cardScale end, itemGap = ITEM_GAP_Y,
  kindColor = kindColor, kindLabel = kindLabel, fitRoom = fitRoom,
  pendingRemoval = pendingRemoval, hasUpdate = hasUpdate,
  loginDo = function(...) return LoginDo(...) end,
})

-- ---------------------------------------------------------------- the list
-- A switch for an installed, manual or server row. A server's row: a disabled checked box (the server decides).
-- Returns true when it drew a check box. The caller sets the check box's font and zero frame padding.
local function drawSwitch(view, r, s)
  if r.group == "server" then
    ui.BeginDisabled(true)
    ui.Checkbox("##on", true)
    ui.EndDisabled()
    P.Tip("The server decides")
    return true
  end
  if r.switchable ~= true then return false end
  ui.BeginDisabled(view.busy == true)
  local on, changed = ui.Checkbox("##on", r.enabled ~= false)
  ui.EndDisabled()
  if changed then
    if on or not r.requiredHere then
      LoginDo("addonEnabled", switchKey(r), on)
    else
      local server = str(view.addons.server)
      st.ask = { id = "##switchaddon", question = (server ~= "" and server or "The server") .. " requires " .. r.name
        .. ". You cannot play there while it is off.", action = "Turn it off", key = switchKey(r), on = on }
      st.askOpen = true
    end
  end
  P.Tip(r.enabled == false and "Turn it on here" or "Turn it off here")
  return true
end

-- A bar's body and its kind colour strip (clipped inside the bar's rounding).
local function drawBarBackdrop(it, x0, y0, x1, y1, s, selected, off)
  local rad = BAR_RADIUS * s
  local frame = C.frame
  ui.DrawRectFilled(x0, y0, x1, y1, frame[1], frame[2], frame[3], selected and 0.80 or 0.55, rad)
  local kc = kindColor(it.kind)
  ui.PushClipRect(x0, y0, x0 + BAR_STRIP * s, y1, true)
  ui.DrawRectFilled(x0, y0, x0 + 2 * rad, y1, kc[1], kc[2], kc[3], off and 0.35 or 1, rad)
  ui.PopClipRect()
end

-- The check box inside an Installed row's bar, with no frame padding, centred in the bar.
local function drawRowBox(view, it, tab, s, rowX, rowY, barH, textH)
  if tab ~= "installed" then return end
  ui.PushFont(T.font.normal)
  ui.PushStyleVar(ui.StyleVar.FramePadding, 0, 0)
  ui.SetCursorPos(rowX + BAR_PAD_L * s, rowY + (barH - textH) / 2)
  drawSwitch(view, it, s)
  ui.PopStyleVar()
  ui.PopFont()
end

-- The Selectable for the rest of the bar, with transparent hover and selected colours (the bar draws them) and the
-- bar's own outlines; keyboard and gamepad navigation keep its focus outline. Returns clicked.
local function drawRowItem(selected, x0, y0, x1, y1, selX, selW, rowY, barH, s, rad)
  ui.PushStyleColor(ui.Col.Header, 0, 0, 0, 0)
  ui.PushStyleColor(ui.Col.HeaderHovered, 0, 0, 0, 0)
  ui.PushStyleColor(ui.Col.HeaderActive, 0, 0, 0, 0)
  ui.PushStyleVar(ui.StyleVar.ItemSpacing, 0, BAR_GAP * s)
  -- Position from the bar's own top, not from where the check box left the cursor.
  ui.SetCursorPos(selX, rowY)
  local clicked = ui.Selectable("##row", selected, ui.SelectableFlags.AllowDoubleClick, selW, barH)
  local hovered = ui.IsItemHovered()
  ui.PopStyleVar()
  ui.PopStyleColor(3)
  if selected then
    local A, t = C.accent, SELECT_THICK * s
    ui.DrawRect(x0 + t / 2, y0 + t / 2, x1 - t / 2, y1 - t / 2, A[1], A[2], A[3], 1,
      math.max(0, rad - t / 2), t)
  elseif hovered then
    local I, t = C.ink, s
    ui.DrawRect(x0 + t / 2, y0 + t / 2, x1 - t / 2, y1 - t / 2, I[1], I[2], I[3], 0.35,
      math.max(0, rad - t / 2), t)
  end
  return clicked
end

-- A bar's texts: the title (cut first, down to TITLE_MIN) or without one the name (never cut), the tags and
-- right-aligned the version.
local function drawBarTexts(e, it, textX, rightX, textY, font, s, off)
  local gap, tagGap = TEXT_GAP * s, TAG_GAP * s
  local hasTitle = str(it.title) ~= ""
  local label = hasTitle and it.title or str(it.name)
  local labelW = T.TextSize(label, font)
  if hasTitle then labelW = math.min(labelW, TITLE_MIN * s) end
  local ver = e.ver or ""
  local t1, tok1, t2, tok2 = e.tag, e.tagToken, e.tag2, e.tag2Token
  local w1 = t1 and T.TextSize(t1, font) or 0
  local w2 = t2 and T.TextSize(t2, font) or 0
  local tagsW = w1 + (t2 and (tagGap + w2) or 0)
  local verW = ver ~= "" and T.TextSize(ver, font) or 0
  local roomForRight = math.max(0, rightX - textX - labelW - gap)
  local verShown = ver
  local verGap = tagsW > 0 and tagGap or 0
  if verShown ~= "" and verW > roomForRight - tagsW - verGap then
    verShown = fitRoom(ver, roomForRight - tagsW - verGap, font)
    verW = verShown ~= "" and T.TextSize(verShown, font) or 0
  end
  verGap = tagsW > 0 and verShown ~= "" and tagGap or 0
  local roomForTags = roomForRight - verW - verGap
  if tagsW > roomForTags then
    t2, w2, tagsW = nil, 0, w1
    if t1 and w1 > roomForTags then
      t1 = fitRoom(t1, roomForTags, font)
      if t1 == "" then t1 = nil end
      w1 = t1 and T.TextSize(t1, font) or 0
      tagsW = w1
    end
  end
  local tagStart = rightX - verW - (tagsW > 0 and verShown ~= "" and tagGap or 0) - tagsW
  if hasTitle then label = fitRoom(label, tagStart - gap - textX, font) end
  T.Text(textX, textY, label, off and C.faint or C.text, font)
  if t1 then T.Text(tagStart, textY, t1, C[tok1] or C.faint, font) end
  if t2 then T.Text(tagStart + w1 + tagGap, textY, t2, C[tok2] or C.faint, font) end
  if verShown ~= "" then T.Text(rightX, textY, verShown, off and C.faint or C.muted, font, "right") end
end

-- One list row: a bar in the kind's colour strip and body, the check box (Installed rows), the
-- title (or name), then the tags and right-aligned the version. The Selectable
-- takes the rest of the bar; the check box does not pick the row.
local function drawRow(view, e, tab, s, barH, textH)
  local it = e.item
  local selected = st.sel[tab] == e.key
  local off = it.switchable == true and it.enabled == false
  ui.PushID(e.key)
  local rowX, rowY = ui.GetCursorPos()
  local x0, y0 = ui.GetCursorScreenPos()
  local avail = ui.GetContentRegionAvail() -- the width alone: as an argument the call would pass the height too
  local x1 = x0 + math.max(0, avail)
  local y1 = y0 + barH
  local rad = BAR_RADIUS * s
  drawBarBackdrop(it, x0, y0, x1, y1, s, selected, off)
  local textX = x0 + (BAR_PAD_L + (tab == "installed" and CHECK_COL or 0)) * s
  local boxCol = tab == "installed" and (BAR_PAD_L + CHECK_COL) * s or 0
  drawRowBox(view, it, tab, s, rowX, rowY, barH, textH)
  local selX = rowX + boxCol
  local selW = math.max(0, x1 - (x0 + boxCol))
  if drawRowItem(selected, x0, y0, x1, y1, selX, selW, rowY, barH, s, rad) then st.sel[tab] = e.key end
  drawBarTexts(e, it, textX, x1 - BAR_PAD_R * s, y0 + (barH - textH) / 2,
    T.font.normal, s, off)
  P.Tip(e.tip)
  ui.PopID()
end

-- A group head with its count at the right in C.faint (masked from the separator hairline behind it).
local function drawHead(e, s)
  local x0, y0 = ui.GetCursorScreenPos()
  local avail = ui.GetContentRegionAvail()
  P.Heading(e.head)
  if e.countText then
    local text = e.countText
    local tw, ch = T.TextSize(text, T.font.small)
    local _, hh = T.TextSize(e.head, T.font.normal)
    local pad = 3 * s
    local rowH = hh + 2 * pad
    local right = x0 + avail - 4 * s
    local wc = C.window
    ui.DrawRectFilled(right - tw - 4 * s, y0, right + 4 * s, y0 + rowH, wc[1], wc[2], wc[3], 1)
    T.Text(right, y0 + (rowH - ch) / 2, text, C.faint, T.font.small, "right")
  end
end

-- The list's groups and rows, or the empty state.
local function drawList(view, a, m, s, lh)
  if #m.list == 0 then
    ui.PushTextWrapPos(0)
    local plain = st.query == "" and st.kind == ""
    if m.tab == "find" then
      if a.browsing then
        P.Spinner(lh / 2, s)
        ui.SameLine()
        P.Muted("Finding add-ons...")
      elseif not a.available then P.Faint(str(a.whyOff))
      elseif str(a.storeError) ~= "" then P.Faint(a.storeError)
      else P.Faint(plain and "No add-ons are listed yet." or "No add-ons match.") end
    elseif m.tab == "updates" then
      P.Faint(plain and "Everything is up to date." or "Nothing matches your search or kind.")
    else
      P.Faint(plain and "No scripts or plugins yet. Find some on the Find tab." or "Nothing matches your search or kind.")
    end
    ui.PopTextWrapPos()
    return
  end
  local _, textH = T.TextSize("Ag", T.font.normal)
  local barH = math.max(BAR_H * s, textH + 4 * s)
  for _, e in ipairs(m.list) do
    if e.head then drawHead(e, s) else drawRow(view, e, m.tab, s, barH, textH) end
  end
end

-- ---------------------------------------------------------------- offers and bars
local function installLabel(o)
  if str(o.hostFirst) ~= "" then return "Install " .. o.hostFirst .. " first" end
  if o.older then return "Install the older version" end
  return str(o.installedVersion) == "" and "Install" or "Install this version"
end

-- A button bar wraps: a button goes beside the one before it when it fits the line, else on a new line (login.lua's
-- flow). barFirst is set by each bar at its start.
local barFirst = true
local function barSlot(label, s)
  if barFirst then
    barFirst = false
    return
  end
  ui.SameLine()
  if ui.GetContentRegionAvail() < ui.CalcTextSize(label) + BUTTON_PAD * s then ui.NewLine() end
end

-- Find servers' card (login.lua's offerCard): the offer's text, then Install, Cancel and Repository. Its Install shows
-- the Installed tab, where the add-on appears with its progress.
function M.Offer(o, s, bh)
  ui.Dummy(0, 4 * s)
  P.Heading(str(o.name))
  local kindLine = string.format("A %s%s", o.autoload and "managed add-on" or str(o.kind),
    str(o.author) ~= "" and (" by " .. o.author) or "")
  local kindShown = fitRoom(kindLine, ui.GetContentRegionAvail(), T.font.normal)
  P.Muted(kindShown)
  if kindShown ~= kindLine then P.Tip(kindLine) end
  ui.PushTextWrapPos(0)
  D.OfferIntro(o)
  D.OfferBody(o)
  ui.PopTextWrapPos()
  ui.Dummy(0, 2 * s)
  barFirst = true
  barSlot(installLabel(o), s)
  if P.Primary(installLabel(o), 0, bh, str(o.blocked) == "") then
    LoginDo("addonInstall", o.older and "older" or nil)
    st.pending = "installed"
  end
  barSlot("Cancel", s)
  if ui.Button("Cancel") then LoginDo("addonCancel") end
  barSlot("Repository", s)
  if ui.Button("Repository") then LoginDo("addonPage") end
  P.Tip(o.page)
end

-- The bar under the details: the main action, Cancel, the notes and GitHub. It wraps (barSlot).
local function offerBar(a, o, s)
  barFirst = true
  local label = installLabel(o)
  barSlot(label, s)
  if P.Primary(label, 0, 0, str(o.blocked) == "") then
    if LoginDo("addonInstall", o.older and "older" or nil) then
      beginInstalling(a, o.source, o.name, o.kind)
    end
  end
  barSlot("Cancel", s)
  if ui.Button("Cancel") then LoginDo("addonCancel") end
  if str(o.notes) ~= "" then
    barSlot("Release notes", s)
    if ui.Button("Release notes") then LoginDo("addonNotes") end
  end
  if str(o.page) ~= "" then
    barSlot("GitHub", s)
    if ui.Button("GitHub") then LoginDo("addonPage") end
  end
end

-- The store item's bar: Install (in one press when the looked-at offer matches; otherwise its install card), Update to,
-- Installing... while the look or install runs, or a disabled normal Installed button once it is there.
local function installingStore(it)
  local source = str(it.source)
  local seen = st.oneClick
  if seen and seen.source == source then return true end
  local cur = st.installing
  return cur ~= nil and cur[source] ~= nil
end

local function storeActionLabel(it)
  if installingStore(it) then return STORE_INSTALLING end
  if it.state == "install" then return "Install" end
  if it.state == "update" then return "Update to " .. str(it.version) end
  if it.state == "installed" then return STORE_INSTALLED end
  return nil
end

local function storeBar(a, it, s)
  barFirst = true
  local installing = installingStore(it)
  local label = storeActionLabel(it)
  if label then
    barSlot(label, s)
    if label == STORE_INSTALLED then
      ui.BeginDisabled(true)
      ui.Button(STORE_INSTALLED)
      ui.EndDisabled()
    else
      local busy = installing or a.inspecting == true or a.available ~= true
      if P.Primary(label, 0, 0, not busy) then
        if LoginDo("addonStoreLook", it.source) then
          st.oneClick = seenOfStoreItem(it, a)
        else
          st.oneClick = nil
        end
      end
      if it.state == "update" then
        P.Tip("You have " .. str(it.installedVersion) .. ". " .. STORE_LOOK_TIP)
      else
        P.Tip(STORE_LOOK_TIP)
      end
    end
  end
  if str(it.notes) ~= "" then
    barSlot("Release notes", s)
    if ui.Button("Release notes") then LoginDo("addonNotes", it.source) end
  end
end

-- The row's main update action, by its state.
local function updateLabel(r)
  if r.state == "approval" then return "Approve and update" end
  if r.state == "modified" then return "Update anyway" end
  if r.state == "failed" then return "Try again" end
  return "Update"
end

-- The installed row's bar: the action its state calls for (Update, Try again, Approve and update, Update anyway), Start,
-- the notes, GitHub, the folder, the removal request's Keep, the consent buttons, and Remove on the right. It acts on
-- the row it is drawn for. It wraps (barSlot).
local CFG_LABEL = "Add to InGame.cfg..."

local function rowBar(view, a, r, s)
  barFirst = true
  local locked = view.busy == true or a.moving == true or a.inspecting == true
  if r.canStart then
    barSlot("Start", s)
    ui.BeginDisabled(locked)
    if P.Primary("Start", 0, 0, not locked) then LoginDo("addonStart", r.name) end
    ui.EndDisabled()
    P.Tip("Start " .. r.name .. " (it opens a window of its own)")
  end
  if r.canUpdate == true then
    local what = updateLabel(r)
    barSlot(what, s)
    if P.Primary(what, 0, 0, not locked) then LoginDo("addonUpdate", r.name) end
  end
  if str(r.notes) ~= "" then
    barSlot("Release notes", s)
    if ui.Button("Release notes") then LoginDo("addonNotes", r.name) end
  end
  if str(r.page) ~= "" then
    barSlot("GitHub", s)
    if ui.Button("GitHub") then LoginDo("addonPage", r.name) end
  end
  if str(r.folder) ~= "" then
    barSlot("Open folder", s)
    if ui.Button("Open folder") then LoginDo("addonFolder", r.name) end
  end
  if #(r.cfgLines or {}) > 0 then
    barSlot(CFG_LABEL, s)
    ui.BeginDisabled(locked)
    if ui.Button(CFG_LABEL) then LoginDo("addonCfgAsk", r.name) end
    ui.EndDisabled()
    P.Tip("Asks where to add: " .. table.concat(r.cfgLines, ", "))
  end
  if pendingRemoval(r) then
    barSlot("Keep add-on", s)
    ui.BeginDisabled(locked or not r.canRemove)
    if ui.Button("Keep add-on") then LoginDo("addonKeep", r.name) end
    ui.EndDisabled()
  end
  if r.consent == "allowed" then
    barSlot("Don't allow it any more", s)
    if ui.Button("Don't allow it any more") then LoginDo("addonRevoke", r.name) end
    P.Tip("It stops running on this server; the server's features that need it go too")
  elseif r.consent == "denied" then
    barSlot("Ask me again", s)
    if ui.Button("Ask me again") then LoginDo("addonAskAgain", r.name) end
    P.Tip("Your next visit asks again whether it may run")
  end
  if removable(r) then
    barSlot("Remove", s)
    ui.BeginDisabled(locked or not r.canRemove)
    P.AlignRight(ui.CalcTextSize("Remove") + BUTTON_PAD * s)
    if P.Danger("Remove", 0, 0, true) then
      st.removeName = r.name
      st.removeKey = switchKey(r)
      st.removeManual = r.group == "manual"
      st.removeWarning = str(r.removeWarning)
      st.removeFiles = #(r.cfgFiles or {}) > 0 and table.concat(r.cfgFiles, ", ") or nil
      st.removeLines = st.removeFiles ~= nil
      st.removeAsk = true
    end
    ui.EndDisabled()
  end
end

-- The bar's labels, collected before the bar is drawn, so its height is known first. Each collector lists the same
-- buttons, in the same order, as its bar below; a bar's button that shows only on a condition has that condition here too.
local barLabels, barCount = {}, 0

local function addLabel(label)
  barCount = barCount + 1
  barLabels[barCount] = label
end

local function offerLabels(o)
  addLabel(installLabel(o))
  addLabel("Cancel")
  if str(o.notes) ~= "" then addLabel("Release notes") end
  if str(o.page) ~= "" then addLabel("GitHub") end
end

local function storeLabels(it)
  local label = storeActionLabel(it)
  if label then addLabel(label) end
  if str(it.notes) ~= "" then addLabel("Release notes") end
end

local function rowLabels(r)
  if r.canStart then addLabel("Start") end
  if r.canUpdate == true then addLabel(updateLabel(r)) end
  if str(r.notes) ~= "" then addLabel("Release notes") end
  if str(r.page) ~= "" then addLabel("GitHub") end
  if str(r.folder) ~= "" then addLabel("Open folder") end
  if #(r.cfgLines or {}) > 0 then addLabel(CFG_LABEL) end
  if pendingRemoval(r) then addLabel("Keep add-on") end
  if r.consent == "allowed" then
    addLabel("Don't allow it any more")
  elseif r.consent == "denied" then
    addLabel("Ask me again")
  end
  if removable(r) then addLabel("Remove") end
end

-- While a one-press Find install matches its offer, and until the client has taken it, the pane keeps drawing the
-- store item rather than the offer card (no card flashes up between the press and the download row).
local function hidesOffer(a)
  local seen = st.oneClick
  return a.offer ~= nil and seen ~= nil and seen.matched and str(a.offer.source) == seen.source
end

local function offerShown(a)
  return a.offer ~= nil and not hidesOffer(a)
end

-- The labels of the pane's bar: the offer's when one waits (on any tab), else the picked item's.
local function paneLabels(a, m)
  barCount = 0
  if offerShown(a) then return offerLabels(a.offer) end
  local e = m.byKey[st.sel[m.tab] or ""]
  if not e then return end
  if m.tab == "find" then storeLabels(e.item) else rowLabels(e.item) end
end

-- The bar's height at this width, as barSlot wraps it: a button beside the one before while it fits, else on a new line.
-- Each line is a frame high, with the item gap between lines. An empty bar is no height.
local function barHeight(lh, s, width)
  if barCount == 0 then return 0 end
  local lines, x = 1, 0
  for i = 1, barCount do
    local w = ui.CalcTextSize(barLabels[i]) + BUTTON_PAD * s
    if i > 1 then
      if width - x - ITEM_GAP_X * s < w then
        lines = lines + 1
        x = 0
      else
        x = x + ITEM_GAP_X * s
      end
    end
    x = x + w
  end
  return lines * frameH(lh, s) + (lines - 1) * ITEM_GAP_Y * s
end

-- The pane's bar, drawn: the offer's when one waits, else the picked item's.
local function paneBar(view, a, m, s)
  if offerShown(a) then return offerBar(a, a.offer, s) end
  local e = m.byKey[st.sel[m.tab] or ""]
  if not e then return end
  if m.tab == "find" then storeBar(a, e.item, s) else rowBar(view, a, e.item, s) end
end

-- The pane's text, above the bar: the offer when one waits (on any tab), else the picked item, else a hint.
local function paneText(a, m, s)
  if offerShown(a) then
    local o = a.offer
    local key = offerSignature(o)
    D.OfferPane(o, s, key, st.changedKey == key)
    return
  end
  local e = m.byKey[st.sel[m.tab] or ""]
  if not e then
    P.Muted(m.tab == "updates" and "Nothing to pick." or "Pick an add-on on the left.")
    return
  end
  if m.tab == "find" then D.Store(e.item, s, m.tab, e.key) else D.Row(e.item, s, m.tab, e.key) end
end

-- The right pane. Its text scrolls in a child of its own; the button bar stays whole at the pane's bottom, in a child
-- whose height is measured first (barHeight) and the text takes the rest of paneH.
local function drawDetails(view, a, m, s, paneH, lh)
  paneLabels(a, m)
  local width = ui.GetContentRegionAvail()
  local barH = barHeight(lh, s, width)
  local room = (2 * BAR_ROOM + BAR_LINE) * s -- equal room above and below the hairline
  local blockH = barH > 0 and (barH + room) or 0
  local textH = math.max(1, paneH - blockH)
  ui.BeginChild("##addondetailtext", 0, textH, false)
  ui.PushTextWrapPos(0)
  paneText(a, m, s)
  ui.PopTextWrapPos()
  ui.EndChild()
  if barH > 0 then
    ui.SetCursorPos(0, textH + BAR_ROOM * s)
    local sx, sy = ui.GetCursorScreenPos()
    local b = C.border
    ui.DrawLine(sx, sy, sx + width, sy, b[1], b[2], b[3], b[4] or 1, BAR_LINE * s)
    ui.SetCursorPos(0, textH + room)
    ui.BeginChild("##addonbar", 0, barH, false)
    paneBar(view, a, m, s)
    ui.EndChild()
  end
end

-- ---------------------------------------------------------------- the card
-- The removal question's choice: the InGame.cfg lines Hailstone added for the add-on go with it, or stay.
local function removeLinesBox()
  st.removeLines = ui.Checkbox("Also take its line out of " .. st.removeFiles, st.removeLines == true)
end

-- The questions: a switch that needs a confirmation, and a removal.
local function questions(s)
  if st.askOpen then
    st.askOpen = false
    ui.OpenPopup(st.ask.id)
  end
  if st.removeAsk then
    st.removeAsk = false
    ui.OpenPopup("##removeaddon")
  end
  local ask = st.ask
  if ask and P.Confirm(ask.id, ask.question, nil, ask.action, s) then
    LoginDo("addonEnabled", ask.key, ask.on)
    st.ask = nil
  end
  local manual = st.removeManual
  if P.Confirm("##removeaddon", string.format("Remove %s?", st.removeName or ""),
      manual and st.removeWarning or "Its own files go; files of yours in its folder (its settings) stay.",
      manual and "Delete" or "Remove", s, nil, st.removeFiles and removeLinesBox or nil) and st.removeName then
    if st.removeFiles then LoginDo("addonRemove", st.removeKey or st.removeName, st.removeLines == true)
    else LoginDo("addonRemove", st.removeKey or st.removeName) end
  end
end

local function tabBar(sum)
  local pending = st.pending
  st.pending = nil
  if ui.BeginTabBar("##addontabs") then
    for _, key in ipairs(TABS) do
      local flags = pending == key and ui.TabItemFlags.SetSelected or 0
      if ui.BeginTabItem(sum.labels[key], flags) then
        if st.tab ~= key then st.tab, st.query, st.kind = key, "", "" end
        ui.EndTabItem()
      end
    end
    ui.EndTabBar()
  end
end

-- The search box and the kind filter, on one line above the list.
local function filters(s)
  ui.SetNextItemWidth(-(FILTER_W + TOOLS_ROOM) * s)
  local text = ui.InputTextWithHint("##addonsearch", "Search", st.query, QUERY_MAX, 0)
  if text ~= st.query then st.query = text end
  ui.SameLine(0, TOOLS_ROOM * s)
  ui.SetNextItemWidth(FILTER_W * s)
  if ui.BeginCombo("##addonkind", kindCaption(st.kind)) then
    for _, pair in ipairs(KINDS) do
      if ui.Selectable(pair[2], st.kind == pair[1]) then st.kind = pair[1] end
    end
    ui.EndCombo()
  end
end

-- The header line: the title, then at the right the picked server's name and Close. Close is always whole; the
-- server's name is shortened to the room that is left.
local function headerLine(a, s)
  ui.PushFont(T.font.large)
  ui.TextColored(C.text[1], C.text[2], C.text[3], 1, "Add-ons")
  ui.PopFont()
  ui.SameLine()
  local closeW = P.ButtonsWidth(CLOSE, s)
  local server = ""
  if str(a.server) ~= "" then
    local room = math.max(0, ui.GetContentRegionAvail() - closeW - HEADER_GAP * s)
    server = T.Fit(SERVER_LABEL .. a.server, room, T.font.normal)
  end
  local serverW = server ~= "" and T.TextSize(server, T.font.normal) + HEADER_GAP * s or 0
  P.AlignRight(serverW + closeW)
  if server ~= "" then
    -- drawn in the font its width was measured in, on the line of Close's text: the text drops by the frame padding,
    -- and Close is put back on the header's top line (SameLine would take the text's lower line)
    local x, y = ui.GetCursorPos()
    ui.PushFont(T.font.normal)
    ui.SetCursorPos(x, y + FRAME_PAD_Y * s)
    P.Muted(server)
    ui.PopFont()
    ui.SameLine()
    local closeX = ui.GetCursorPos()
    ui.SetCursorPos(closeX, y)
  end
  if ui.Button("Close") then LoginSet("addonsOpen", false) end
end

-- The footer: the status line, then the link field or the buttons. Returns true when it wrote the link field.
local function footer(a, s, sum)
  local wrote = false
  P.Status(a.status, a.inspecting == true or a.moving == true, s)
  if st.link and a.available then
    ui.SetNextItemWidth(-(P.ButtonsWidth(LINK_BUTTONS, s) + 8 * s))
    local text, enter = ui.InputTextWithHint("##addonlink", "https://github.com/owner/repo", str(a.link), LINK_MAX, ENTER)
    if text ~= str(a.link) then
      LoginSet("addonLink", text)
      a.link = text
      wrote = true
    end
    P.Tip("Paste a link to an add-on's GitHub repository, a release of it or a branch")
    ui.SameLine()
    if (P.Primary("Look", 0, 0, not a.inspecting and str(a.link) ~= "") or enter) and not a.inspecting then
      LoginDo("addonInspect")
    end
    ui.SameLine()
    if ui.Button("Cancel") then st.link = false end
  else
    if a.available then
      if ui.Button("Install from link") then st.link = true end
      ui.SameLine()
    end
    if a.available and st.tab ~= "find" then
      if ui.Button("Check for updates") then LoginDo("addonCheck") end
      P.Tip("Look for newer versions of your add-ons now")
      ui.SameLine()
    end
    if a.available and st.tab == "find" and a.browsed then
      if ui.Button("Refresh the list") then LoginDo("addonBrowse", true) end
      P.Tip("Fetch the list of add-ons again")
    end
  end
  return wrote
end

-- test.addontab = store, mine or updates (ui/settings/modern.txt) picks that tab, for screenshots and the tests.
local function applyTest()
  local test = T.Setting("test.addontab")
  if test and test ~= "" and test ~= st.tested and TEST_TABS[test] then st.pending = TEST_TABS[test] end
  st.tested = test
end

-- ---------------------------------------------------------------- Update all
-- The names of the ready rows, in the order the list shows them.
local function readyNames(sum)
  local names = {}
  for _, r in ipairs(sum.ready) do names[#names + 1] = r.name end
  return names
end

-- The row of a name while it is still ready for its update; nil once it has changed (left the ready group or gone).
local function readyRow(a, name)
  for _, r in ipairs(a.rows or {}) do
    if r.name == name and updateGroup(r) == READY_HEAD then return r end
  end
  return nil
end

-- The Update all queue: one row at a time. The client keeps one action a frame, so the next name goes only in a frame
-- that has none yet (st.acted is set by every call this frame; this step runs after the card's own calls) and while the
-- client reports nothing busy (view.busy, a.moving). A sent name stays queued until its row is seen to change (it leaves
-- the ready group) or QUEUE_WAIT frames pass. The names only ever shrink, so the queue always ends.
local function queueStep(view, a)
  local q = st.queue
  if not q or st.acted or view.busy == true or a.moving == true then return end
  if q.sent then
    if readyRow(a, q.sent) and q.waited < QUEUE_WAIT then
      q.waited = q.waited + 1
      return
    end
    q.sent = nil
  end
  while #q.names > 0 do
    local name = table.remove(q.names, 1)
    if readyRow(a, name) then
      LoginDo("addonUpdate", name)
      q.sent, q.waited = name, 0
      return
    end
  end
  st.queue = nil
end

-- The Find tab's fetch of the store. Shown with no fetch begun or done, the card sends addonBrowse once. browsed is set
-- even when the fetch failed (addon_manager.cpp browse), so a failure is not fetched again by itself; Refresh the list
-- (shown once browsed) asks again. A click made this frame wins: the fetch waits for a frame without one. browseAsked
-- holds until the view shows the fetch begun or done, since the client applies the call a frame later.
local function browseStep(a)
  if st.tab ~= "find" or not a.available then return end
  if a.browsed == true or a.browsing == true then
    st.browseAsked = false
    return
  end
  if st.browseAsked or st.acted then return end
  st.browseAsked = LoginDo("addonBrowse") == true
end

-- The one-press Find install: compare the offer that comes for the pressed item with what the list showed. A match
-- waits for oneClickStep to send addonInstall; a mismatch forgets the press and lets the offer's card explain itself
-- (with the changed line only for caps, signature, name or kind). The press is forgotten when another source's offer
-- comes, when the look ends without an offer (inspecting was seen true and is now false), or when sendOneClick notes
-- the client took it (the offer is gone).
local function settleOneClick(a)
  local seen = st.oneClick
  if not seen then
    if not a.offer then st.changedKey = nil end
    return
  end
  local o = a.offer
  if o then
    if str(o.source) ~= seen.source then
      st.oneClick, st.changedKey = nil, nil
      return
    end
    if seen.sent then
      if offerSignature(o) ~= seen.offerKey then st.oneClick, st.changedKey = nil, nil end
      return
    end
    if sameAsSeen(seen, o) then
      seen.matched = true
      st.changedKey = nil
      return
    end
    st.oneClick = nil
    st.changedKey = changedLineWanted(seen, o) and offerSignature(o) or nil
    return
  end
  st.changedKey = nil
  if seen.sent then
    st.oneClick = nil
    return
  end
  -- A failed look puts an error on the status line without ever showing inspecting: a new error ends the press.
  local err = statusErrorText(a)
  if err ~= "" and err ~= seen.statusError and a.inspecting ~= true and a.moving ~= true then
    st.oneClick = nil
    return
  end
  if a.inspecting == true then
    seen.sawInspecting, seen.idle = true, 0
    return
  end
  if seen.sawInspecting then
    st.oneClick = nil
    return
  end
  -- A look can fail before the view shows it (the view is a frame behind): after a few empty frames it has ended.
  seen.idle = seen.idle + 1
  if seen.idle >= ONE_CLICK_IDLE then st.oneClick = nil end
end

-- Sends the one addonInstall of a matched press, once, in a frame with no other client call.
local function oneClickStep(a)
  local seen = st.oneClick
  if not seen or not seen.matched or seen.sent or not a.offer or st.acted then return end
  if LoginDo("addonInstall") then
    seen.sent, seen.offerKey = true, offerSignature(a.offer)
    beginInstalling(a, seen.source, seen.name, seen.kind)
  end
end

local function storeItemOf(a, source)
  for _, it in ipairs(a.store or {}) do
    if str(it.source) == source then return it end
  end
  return nil
end

local function installedRowOf(a, p)
  for _, r in ipairs(a.rows or {}) do
    if r.group == "installed" and sameName(r.name, p.name) then return r end
  end
  return nil
end

-- Ends each Find Installing... state once its item is there, or when its install fails: its row failed or went away
-- after it was shown, or a new error on the status line with nothing busy (only for an entry whose row was already
-- shown, so one add-on's error cannot end another that has no row yet). No timer: the view's row and a.moving say
-- when it is over.
local function settleInstalling(a)
  local all = st.installing
  if not all then return end
  local err = statusErrorText(a)
  local count = 0
  for _ in pairs(all) do count = count + 1 end
  for source, p in pairs(all) do
    local done = false
    local it = storeItemOf(a, source)
    if it and str(it.state) == "installed" and a.moving ~= true then
      done = true
    else
      local row = installedRowOf(a, p)
      local state = row and str(row.state) or ""
      local rowBusy = state == "downloading" or state == "ready"
      if rowBusy then p.sawBusy = true end
      local hadRow = p.sawRow
      if row then
        p.sawRow = true
        if hadRow and state == "failed" then
          done = true
        elseif p.sawBusy and state ~= "failed" and not rowBusy and a.moving ~= true then
          done = true
        end
      elseif p.sawRow then
        done = true
      end
      if not done then
        if err ~= "" and err ~= p.statusError then
          if (hadRow or count == 1) and a.moving ~= true and a.inspecting ~= true and not rowBusy then
            done = true
          else
            p.statusError = err
          end
        end
      end
      if not done then
        if not it and not rowBusy and a.moving ~= true then
          done = true
        elseif not row and a.offer == nil and a.moving ~= true and a.inspecting ~= true then
          done = true
        end
      end
    end
    if done then all[source] = nil end
  end
  if next(all) == nil then st.installing = nil end
end

-- The left pane: the search and kind filter, the list, and on Updates the Update all button under the list.
local function leftPane(view, a, sum, m, s, lh, w, h)
  ui.BeginChild("##addonleft", w, h, false)
  filters(s)
  local showAll = st.tab == "updates" and #sum.ready > 0
  -- The search line, then the list; under the list the Update all line. The list takes what is left of h, so the pane
  -- is exactly h tall and has no scrollbar of its own.
  local reserve = frameH(lh, s) + ITEM_GAP_Y * s + (showAll and (ITEM_GAP_Y * s + frameH(lh, s)) or 0)
  ui.BeginChild("##addonlist", 0, math.max(1, h - reserve), false)
  drawList(view, a, m, s, lh)
  ui.EndChild()
  if showAll then
    if P.Primary(sum.readyLabel, 0, 0, view.busy ~= true and a.moving ~= true) then
      st.queue = { names = readyNames(sum), waited = 0 }
    end
    P.Tip("Installs the ready updates one after another: only those asking for nothing more")
  end
  ui.EndChild()
end

-- The card's body (login.lua's card draw). Returns true when the link field was written.
function M.Card(view, s, bh)
  local a = view.addons
  cardScale = s
  st.acted = false
  -- A queue or a one-press look left from a frame in which the card was not drawn (it was closed) does not resume
  -- without a new press.
  local frame = ui.GetFrameCount()
  if st.drawnFrame and frame - st.drawnFrame > 1 then
    st.queue = nil
    st.oneClick, st.changedKey = nil, nil
  end
  st.drawnFrame = frame
  settleOneClick(a)
  settleInstalling(a)
  applyTest()
  headerLine(a, s)
  currentModel(a)
  local sum = st.summary
  tabBar(sum)
  local m = st.model
  local winW = ui.GetWindowSize()
  local _, wy = ui.GetWindowPos()
  local _, cy = ui.GetCursorPos()
  local lh = select(2, ui.CalcTextSize("Ag"))
  local narrow = winW < NARROW_W * s
  -- The body takes what the screen has below its top (cy, measured with the header and tabs) less the footer, kept
  -- between BODY_MIN and BODY_MAX design pixels.
  local io = ui.GetIO()
  local bodyH = math.max(BODY_MIN * s, math.min(io.height - (wy + cy) - belowBody(lh, s), BODY_MAX * s))
  leftPane(view, a, sum, m, s, lh, narrow and 0 or winW * LIST_SHARE, narrow and NARROW_LIST_H * s or bodyH)
  if not narrow then ui.SameLine() end
  local paneH = narrow and NARROW_DETAIL_H * s or bodyH
  ui.BeginChild("##addondetailpane", 0, paneH, false)
  drawDetails(view, a, m, s, paneH, lh)
  ui.EndChild()
  ui.Dummy(0, 4 * s)
  local wrote = footer(a, s, sum)
  questions(s)
  browseStep(a)
  queueStep(view, a)
  oneClickStep(a)
  return wrote
end

-- A notice's Review: the Updates tab, its first pending row picked (the caller checked the server accepted it).
function M.ReviewPending()
  st.pending = "updates"
  st.query, st.kind = "", ""
  st.sel.updates = nil
end

-- The pure parts, for tests/addons_screen_test.lua (not used by the card).
M.internals = {
  state = st, summarize = summarize, buildModel = buildModel, currentModel = currentModel,
  updateGroup = updateGroup, switchKey = switchKey, kindColor = kindColor, fitRoom = fitRoom,
  statusOf = D.statusOf, sameAsSeen = sameAsSeen,
}

return M
