-- Group frames: replace the game's GroupWindow. A solid panel with a title strip (drag it, or any empty spot, to
-- move the frame), a card per member (name, health, mana and endurance, their pet), clickable member and pet bars, and
-- the invite, disband, accept and decline buttons under the cards (the game's own buttons: they are enabled when
-- the game enables them).
local API = hs.UI
local clicks = dofile("lib/click_casting.lua")
local preview = {}
local hud = dofile("lib/hud.lua")
local roles = dofile("lib/role_icons.lua")
local vitals = dofile("lib/vitals.lua")
local UF = dofile("lib/unit_frames.lua")
local social = dofile("lib/social.lua")
local BL = dofile("lib/boxlaunch.lua") -- (a member a box plays: a double click attaches)
local T = hud.T
local C = T.color
local WINDOW = "GroupWindow"
local ROLE_COLORS = { C.mana, C.accent, C.endurance }
local HP_DISPLAY = "group.hpDisplay"
local MANA_DISPLAY = "group.manaDisplay"
local ENDURANCE_DISPLAY = "group.enduranceDisplay"
local PET_DISPLAY = "group.petHpDisplay"
local READOUT_H, READOUT_STEP = 16, 19

-- Each slot's ids and its member record (filled in again every frame), made once.
local SLOTS = {}
for i = 1, 5 do
  SLOTS[i] = {
    gauge = "Gauge" .. i, hit = "##Gauge" .. i, hp = "group.hp" .. i, mana = "group.mana" .. i,
    endurance = "group.end" .. i, pet = "group.pet" .. i, petGauge = "PetGauge" .. i,
    details = "Hailstone_PartyMember" .. i, pin = "Hailstone_GroupPin" .. i, prefix = "group." .. i,
    m = { i = i, hpText = { font = T.font.tiny }, manaText = { font = T.font.tiny },
      enduranceText = { font = T.font.tiny }, petText = { font = T.font.tiny } },
    tint = { 0, 0, 0, 1 }, color = { 0, 0, 0, 1 },
  }
end

local function readout(opts, mode, gauge, fraction)
  opts.text, opts.right = nil, nil
  if fraction == nil then return false end
  opts.text, opts.right = vitals.Read(mode, gauge, fraction)
  return opts.text ~= nil or opts.right ~= nil
end

local function member(i)
  local frac, name, raw, tr, tg, tb = API.character.Gauge(10 + i)
  if raw == -1 or not name or name == "" then return nil end
  local slot = SLOTS[i]
  local m = slot.m
  m.hp, m.name, m.dead, m.away, m.hpKnown = frac, name:match("^[^\n]*"), raw == -3, raw == -2, raw >= 0
  m.tint, m.mana, m.endurance, m.pet, m.petName, m.color = nil, nil, nil, nil, nil, nil
  -- a special value's tint (-2: not in the zone, full in the game's dark red)
  if tr then
    local t = slot.tint
    t[1], t[2], t[3] = tr, tg, tb
    m.tint = t
  end
  local mf, _, mraw = API.character.Gauge(30 + i)
  if mraw ~= -1 then m.mana = mf end
  m.manaKnown = mraw >= 0
  local ef, _, eraw = API.character.Gauge(35 + i)
  if eraw ~= -1 then m.endurance = ef end
  m.enduranceKnown = eraw >= 0
  local pf, pname, praw = API.character.Gauge(16 + i)
  if praw ~= -1 and pname and pname ~= "" then m.pet, m.petName = pf, pname end
  local r, g, b = API.windows.ChildColor(WINDOW, slot.gauge) -- a leader's name in green
  if r then
    local c = slot.color
    c[1], c[2], c[3] = r, g, b
    m.color = c
  end
  m.roles = roles.Mask(WINDOW, i)
  local _, pinned = API.windows.ChildState(WINDOW, slot.pin)
  m.pinned = pinned -- nil when off, false for an unpinned member
  return m
end

local CARD_W = 210
local HEAD, PAD = 24, 6
local COUNT = {} -- "n / 6" by n

local function cardH(m)
  return 47 + (m.hpText.text and READOUT_H - 10 or 0) + (m.manaReadout and READOUT_STEP or 0)
    + (m.enduranceReadout and READOUT_STEP or 0) + (m.pet and (m.petReadout and READOUT_H + 4 or 9) or 0)
end

-- What the options and body read, set each frame before hud.Window (they are made once, not every frame).
local members = {}
local frame = { invited = false, canInvite = false, grouped = false }
local INVITED_BUTTONS = { { "FollowButton", "Accept", true, "##FollowButton" }, { "DeclineButton", "Decline", nil, "##DeclineButton" } }
local GROUP_BUTTONS = { { "InviteButton", "Invite", nil, "##InviteButton" }, { "DisbandButton", "Disband", nil, "##DisbandButton" } }
local BUTTON_OPTS = {}
local customRows, customCards = {}, {}
local customCardPool, heights, tops = {}, {}, {}
local selfRow = { i = 0 }
local SELF_SLOT = { gauge = "PlayerHP", petGauge = "PetHP", hit = "##GroupSelf", prefix = "group.0" }
local selfColor = { 0, 0, 0, 1 }

local function memberDetails(m)
  if m.i == 0 then
    local name, red, green, blue = API.character.Label(1)
    m.name, m.level, m.class = name, tonumber(API.character.Label(2)), API.character.Label(3)
    m.leader = red == 0 and green == 1 and blue == 0
    m.classColor = social.Class(m.class) and social.ClassColor(m.class) or nil
    selfColor[1], selfColor[2], selfColor[3] = red, green, blue
    m.color = m.leader and selfColor or nil
    m.roles = roles.Mask("PlayerWindow")
    return
  end
  local text = API.windows.Text(WINDOW, SLOTS[m.i].details) or ""
  local class, level, flags, distance, owner = text:match("^(%d+),(%d+),(%d+),([^,]*),(.*)$")
  class, level, flags, distance = tonumber(class), tonumber(level), tonumber(flags) or 0, tonumber(distance)
  m.level = level and level > 0 and level or nil
  local knownClass = class and class >= 1 and class <= #social.CLASSES
  m.class = knownClass and (API.character.ClassName and API.character.ClassName(class) or social.CLASSES[class][1]) or nil
  m.classColor = T.ClassColor(class)
  m.distance, m.owner = distance and distance >= 0 and distance or nil, owner
  m.leader, m.merc = (flags & 1) ~= 0, (flags & 2) ~= 0
  m.offline, m.linkdead, m.selected = (flags & 4) ~= 0, (flags & 8) ~= 0, (flags & 16) ~= 0
end

local function gauge(cfg, out, index, fraction, tint, own)
  local id = out.id
  out.fraction, out.tint, out.current, out.maximum = fraction, tint, nil, nil
  local exact = UF.Exact(cfg, id)
  -- The exact-vitals feed can supply a fraction before the ordinary percent packet arrives.
  if fraction == nil and (not exact or own and id ~= "pet") then return out end
  if own and id ~= "pet" then
    if exact then
      local labelId = id == "health" and 17 or id == "mana" and 124 or 126
      out.current = tonumber((API.character.Label(labelId)))
      out.maximum = tonumber((API.character.Label(labelId + 1)))
    end
  elseif API.character.GaugeValues then
    local current, maximum, percent = API.character.GaugeValues(index, 1, exact)
    out.current, out.maximum = exact and current or nil, exact and maximum or nil
    out.fraction = percent and percent / 100 or nil
  end
  return out
end

local function selfVitals(m)
  local hp, name = API.character.Gauge(1)
  local mana, _, mr = API.character.Gauge(2)
  local endurance, _, er = API.character.Gauge(3)
  local pet, petName, pr = API.character.Gauge(16)
  m.hp, m.hpKnown = hp, hp ~= nil
  m.mana, m.manaKnown = mana, mr and mr >= 0
  m.endurance, m.enduranceKnown = endurance, er and er >= 0
  m.pet, m.petName = pr and pr >= 0 and pet or nil, petName
  if not m.name or m.name == "" then m.name = (name or ""):match("^[^\n]*") end
end

local function customBars(cfg, m)
  local own, i = m.i == 0, m.i
  local bars = m.customBars
  if not bars then
    bars = { { id = "health" }, { id = "mana" }, { id = "endurance" } }
    m.customBars, m.petBar = bars, { id = "pet" }
  end
  gauge(cfg, bars[1], own and 1 or 10 + i, m.dead and 0 or m.hpKnown and m.hp or nil, m.tint, own)
  gauge(cfg, bars[2], own and 2 or 30 + i, m.manaKnown and m.mana or nil, nil, own)
  gauge(cfg, bars[3], own and 3 or 35 + i, m.enduranceKnown and m.endurance or nil, nil, own)
  bars[4] = cfg.showPet ~= false and gauge(cfg, m.petBar, 16 + i, m.pet, nil, own) or nil
  return bars
end

local function memberStatus(cfg, m)
  if m.dead then return "Dead" end
  if m.offline then return "Offline" end
  if m.linkdead then return "Linkdead" end
  if m.away then return "Away" end
  if cfg.range and m.distance and m.distance > cfg.range then return "Out of range" end
end

local function statusRule(cfg, status)
  if status == "Away" then return cfg.outOfZone end
  if status == "Offline" or status == "Linkdead" then return cfg.offline end
  if status == "Out of range" then return cfg.rangeBehavior end
end

local orderValues = {
  name = function(m) return m.name:lower() end,
  class = function(m) return (m.class or ""):lower() end,
  roles = function(m) return m.roles == 0 and 1 or 0 end,
  health = function(m) return m.hpKnown and m.hp or 1 end,
}

local sortConfig, sortValue
local function sortMembers(a, b)
  if sortConfig.pinSelf and (a.i == 0) ~= (b.i == 0) then return a.i == 0 end
  if sortConfig.pinLeader and a.leader ~= b.leader then return a.leader end
  if sortValue then
    local av, bv = sortValue(a), sortValue(b)
    if av ~= bv then return av < bv end
  end
  return a.i < b.i
end

local function customSize(cfg, s)
  for i = #customRows, 1, -1 do customRows[i] = nil end
  for i = #customCards, 1, -1 do customCards[i] = nil end
  for _, m in ipairs(members) do
    memberDetails(m)
    m.status = memberStatus(cfg, m)
    local rule = statusRule(cfg, m.status)
    m.faded = rule == "fade"
    if rule ~= "hide" and (cfg.showMercs ~= false or not m.merc) then
      customRows[#customRows + 1] = m
    end
  end
  if cfg.showSelf and frame.grouped then
    memberDetails(selfRow)
    selfVitals(selfRow)
    if selfRow.name ~= "" then customRows[#customRows + 1] = selfRow end
  end
  sortConfig, sortValue = cfg, orderValues[cfg.sort]
  if sortValue or cfg.pinSelf or cfg.pinLeader then table.sort(customRows, sortMembers) end

  local count = #customRows
  local units = cfg.showEmpty and frame.grouped and (cfg.showSelf and 6 or 5) or math.max(1, count)
  local space = math.max(1, ui.GetIO().width / s - 2 * PAD)
  local columns = math.min(cfg.columns, units, math.max(1, math.floor((space + cfg.gap) / (64 + cfg.gap))))
  local width = math.min(cfg.width, (space - (columns - 1) * cfg.gap) / columns)
  local padding = math.min(cfg.padding, math.max(0, math.floor(width / 5)))
  local rows = math.ceil(units / columns)
  for row = 1, rows do heights[row] = 0 end
  for i = 1, units do
    local m = customRows[i]
    local card = customCardPool[i]
    if not card then card = { captions = {} }; customCardPool[i] = card end
    local layout, readouts
    if m then
      local bars = customBars(cfg, m)
      layout = UF.LiveLayout(cfg, bars, width - 2 * padding, card.retainedLayout)
      card.retainedLayout = layout
      local captions, n, changed = card.captions, 0, false
      for _, bar in ipairs(bars) do
        local caption = UF.HeaderText(cfg, bar)
        if caption then
          n = n + 1
          changed = changed or captions[n] ~= caption
          captions[n] = caption
        end
      end
      changed = changed or #captions ~= n
      for ix = #captions, n + 1, -1 do captions[ix] = nil end
      if changed then card.captionText = n > 0 and table.concat(captions, "  ") or nil end
      readouts = card.captionText
    end
    local row, column
    if cfg.fillDown then row, column = (i - 1) % rows + 1, math.floor((i - 1) / rows) + 1
    else row, column = math.floor((i - 1) / columns) + 1, (i - 1) % columns + 1 end
    if cfg.reverse then
      if columns == 1 then row = rows - row + 1 else column = columns - column + 1 end
    end
    local hpBar = layout and layout.rects.health
    local header = m and (UF.NameText(cfg, m.name, hpBar) or
      UF.HeaderStatus(cfg, m.status, hpBar) or (cfg.showRoles ~= false and m.roles ~= 0) or
      (cfg.showLevel and m.level) or (cfg.showClass and m.class) or readouts or cfg.slotNumbers
      or m.pinned ~= nil) and 18 or 0
    local petName = layout and layout.rects.pet and cfg.petName and m.petName or nil
    local height = layout and math.max(22, 2 * padding + header + layout.height + (petName and 15 or 0)) or 24
    heights[row] = math.max(heights[row] or 0, height)
    card.member, card.layout, card.x = m, layout, (column - 1) * (width + cfg.gap)
    card.row, card.header, card.readouts, card.height, card.petName = row, header, readouts, height, petName
    customCards[i] = card
  end
  local y = cfg.showHeader ~= false and HEAD + 4 or PAD
  for row = 1, rows do
    tops[row], y = y, y + (heights[row] or 0) + cfg.gap
  end
  frame.cardW, frame.cardPad = width, padding
  for _, card in ipairs(customCards) do
    card.y = tops[card.row]
    if cfg.equal ~= false then card.height = heights[card.row] end
  end
  frame.actionsY = y
  return 2 * PAD + width * columns + (columns - 1) * cfg.gap,
    y + ((frame.invited or cfg.showActions ~= false) and 28 or PAD)
end

-- Exact values are requested only while hud.Window draws the group frame.
local membersReady = false
local function collectMembers()
  if membersReady then return end
  membersReady = true
  for k = #members, 1, -1 do members[k] = nil end
  for i = 1, 5 do
    local m = member(i)
    if m then members[#members + 1] = m end
  end
end
local OPTS
local function size(s)
  collectMembers()
  local width, height
  if frame.cfg then width, height = customSize(frame.cfg, s) end
  if OPTS.fadeValues then
    local rows = frame.cfg and customRows or members
    UF.Watch(OPTS, frame.invited, frame.canInvite, frame.grouped, #rows)
    for _, m in ipairs(rows) do
      UF.Watch(OPTS, m.name, m.hp, m.mana, m.endurance, m.dead, m.away, m.roles, m.pinned, m.status)
      if not frame.cfg or frame.cfg.showPet then UF.Watch(OPTS, m.petName, m.pet) end
    end
  end
  if frame.cfg then return width, height end
  local hp = vitals.Mode(HP_DISPLAY, "percent")
  local mana = vitals.Mode(MANA_DISPLAY, "none")
  local endurance = vitals.Mode(ENDURANCE_DISPLAY, "none")
  local pet = vitals.Mode(PET_DISPLAY, "none")
  local total = HEAD + PAD
  for _, m in ipairs(members) do
    readout(m.hpText, hp, 10 + m.i, m.hpKnown and m.hp or nil)
    m.manaReadout = readout(m.manaText, mana, 30 + m.i, m.manaKnown and m.mana or nil)
    m.enduranceReadout = readout(m.enduranceText, endurance, 35 + m.i, m.enduranceKnown and m.endurance or nil)
    m.petReadout = readout(m.petText, pet, 16 + m.i, m.pet)
    total = total + cardH(m) + 4
  end
  if #members == 0 then total = total + 22 end
  return CARD_W, total + 28
end

OPTS = {
  managed = "Party",
  bodyOnlySize = true,
  size = size,
  menu = function()
    if ui.MenuItem("Unit Frame Manager") then UF.Open("Party") end
    vitals.Menu("Member HP", HP_DISPLAY, "percent")
    vitals.Menu("Member Mana", MANA_DISPLAY, "none")
    vitals.Menu("Member Endurance", ENDURANCE_DISPLAY, "none")
    vitals.Menu("Pet HP", PET_DISPLAY, "none")
    ui.TextDisabled("Exact values require server support.")
  end,
  panelOpts = { opaque = true },
  -- solo: shown only with an invitation to answer or a player to invite
  hideWhen = function()
    if frame.invited then return false end
    local cfg = frame.cfg
    if (cfg and cfg.hideSolo == false) or frame.canInvite or frame.grouped then return false end
    collectMembers()
    return #members == 0
  end,
}

local function drawTitle(x0, y, w0, s, showCount)
  -- the title strip: empty, so a drag there moves the frame
  local _, th = T.TextSize("Ag", T.font.small)
  T.Text(x0 + 10 * s, y + (HEAD * s - th) / 2, "Group", C.muted, T.font.small)
  if showCount and #members > 0 then
    local n = #members + 1
    local count = COUNT[n]
    if not count then
      count = n .. " / 6"
      COUNT[n] = count
    end
    T.Text(x0 + w0 - 10 * s, y + (HEAD * s - th) / 2, count, C.faint, T.font.small, "right")
  end
  ui.DrawLine(x0 + 8 * s, y + HEAD * s, x0 + w0 - 8 * s, y + HEAD * s, C.ink[1], C.ink[2], C.ink[3], 0.07, 1)
end

local function drawButtons(x, cy, w, s)
  local by = cy + 2 * s
  local bh = 22 * s
  local buttons = frame.invited and INVITED_BUTTONS or GROUP_BUTTONS
  local bw = (w - (#buttons - 1) * 6 * s) / #buttons
  for k, b in ipairs(buttons) do
    local bx = x + (k - 1) * (bw + 6 * s)
    local enabled = API.windows.ChildState(WINDOW, b[1])
    local tip = API.windows.ChildTooltip(WINDOW, b[1])
    BUTTON_OPTS.enabled, BUTTON_OPTS.primary, BUTTON_OPTS.tooltip = enabled ~= false, b[3], tip ~= "" and tip or nil
    if T.Button(b[4], bx, by, bx + bw, by + bh, s, b[2], BUTTON_OPTS) then
      API.windows.ClickChild(WINDOW, b[1], "left")
    end
  end
end

-- The card owns one hit box so dragging still moves the whole frame. Partition
-- its header before handling a member click. Sorted cards keep their gauge index.
local function pinButton(m, right, top, s, hovered, alpha)
  if m.pinned == nil then return false end
  local hot = hovered and ui.IsMouseHoveringRect(right - 20 * s, top, right, top + 18 * s)
  local color = hot and C.text or m.pinned and C.accent or C.muted
  roles.Pin(right - 17 * s, top + 2 * s, 14 * s, m.pinned, color, alpha)
  if hot then ui.SetTooltip(m.pinned and "Hide offscreen arrow" or "Show offscreen arrow") end
  return hot
end

-- A bound press owns the gesture even if the pointer leaves the card or crosses its pet bar or pin.
-- An empty name checks for that press without starting another one.
local function memberInput(m, window, slot, hovered, clicked, overPet, overPin)
  local used, info
  if (hovered or ui.IsItemActive()) and not hud.Unlocked() then
    used, info = API.spells.ClickCastMember(false, hovered and not overPet and not overPin and m.name or "", preview)
  end
  if used then
    if ui.IsMouseClicked(ui.Mouse.Right) then T.TakeRightClick() end
    return false, info
  end
  if hud.DragItem() then clicked = false end
  -- A right click opens the role menu. Alt or no menu leaves it to the frame.
  if hovered and not ui.GetIO().alt and ui.IsMouseClicked(ui.Mouse.Right) then
    if API.windows.ClickChild(window, slot.gauge, "right") then T.TakeRightClick() end
  end
  if overPin then
    if clicked then API.windows.ClickChild(window, slot.pin, "left") end
    return false
  end
  if hovered and m.i ~= 0 and ui.IsMouseDoubleClicked(ui.Mouse.Left) then BL.AttachTo(m.name) end
  return clicked, info
end

local customUnit = {}
local function drawCustomCard(cfg, card, x, y, w, s)
  local m, h = card.member, card.height * s
  local opacity = cfg.opacity / 100
  local radius = cfg.radius * s
  if not m then
    local ink = C.ink
    local _, textH = T.TextSize("Ag", T.font.small)
    ui.DrawRectFilled(x, y, x + w, y + h, ink[1], ink[2], ink[3], 0.04 * opacity, radius)
    T.Text(x + w / 2, y + (h - textH) / 2, #members == 0 and "Not in a group" or "Empty",
      C.faint, T.font.small, "center", opacity)
    return
  end
  local own = m.i == 0
  local slot = own and SELF_SLOT or SLOTS[m.i]
  local window = own and "PlayerWindow" or WINDOW
  local pad = frame.cardPad * s
  local sx, sw = x + pad, w - 2 * pad
  local barY = y + pad + card.header * s
  local clicked, hovered
  if not cfg.clickThrough then
    clicked = T.Hit(slot.hit, x, y, x + w, y + h)
    hovered = clicks.MemberHovered()
  end

  local fade = m.faded and cfg.rangeOpacity / 100 or 1
  if m.dead and cfg.deadOverlay then fade = fade * 0.55 end
  local alpha = opacity * fade
  local background = cfg.background or C.panel
  ui.DrawRectFilled(x, y, x + w, y + h, background[1], background[2], background[3],
    (background[4] or 1) * alpha, radius)
  local selected = (cfg.selectionBorder or cfg.selection) and m.selected
  local low = UF.LowAlert(cfg, m.hpKnown and m.hp)
  local outline = selected and (cfg.selectionColor or C.accent) or low or hovered and C.accent or cfg.border or C.border
  local borderWidth = ((selected or low) and math.max(2, cfg.borderWidth) or hovered and math.max(1, cfg.borderWidth)
    or cfg.borderWidth) * s
  if borderWidth > 0 then
    ui.DrawRect(x, y, x + w, y + h, outline[1], outline[2], outline[3],
      (outline[4] or 1) * (hovered and 0.85 or 1) * alpha, radius, borderWidth)
  end

  local overPin = pinButton(m, sx + sw, y + pad, s, hovered, alpha)
  local overPet, info
  if not cfg.clickThrough then
    local pet = card.layout.rects.pet
    overPet = (hovered or clicked) and pet and m.pet and ui.IsMouseHoveringRect(
      sx + pet.x * s, barY + pet.y * s, sx + (pet.x + pet.w) * s, barY + (pet.y + pet.h) * s)
    local petCaption = hovered and card.petName and ui.IsMouseHoveringRect(
      sx, barY + card.layout.height * s, sx + sw, barY + (card.layout.height + 15) * s)
    clicked, info = memberInput(m, window, slot, hovered, clicked, overPet or petCaption, overPin)
  end
  local roleHovered = false
  local name = cfg.slotNumbers and m.i > 0 and (m.i .. ". " .. m.name) or m.name
  customUnit.name, customUnit.status, customUnit.classColor, customUnit.alpha = name, m.status, m.classColor, fade
  if card.header > 0 then
    local headerW = m.pinned ~= nil and math.max(1, sw - 20 * s) or sw
    local textY = y + pad + 2 * s
    local nameFont = cfg.textSize == "Large" and T.font.normal or cfg.textSize == "Small" and T.font.tiny or T.font.small
    local roleMask = cfg.showRoles ~= false and m.roles or 0
    local status = UF.HeaderStatus(cfg, m.status, card.layout.rects.health)
    local class = cfg.showClass and m.class or nil
    local level = cfg.showLevel and m.level or nil
    local identity = level and class and (level .. " " .. class) or class or level and tostring(level)
    local rightText = status or card.readouts
    local details = identity and rightText and (identity .. "  " .. rightText) or identity or rightText
    local dx, detailW = sx, headerW
    local headName = UF.NameText(cfg, name, card.layout.rects.health)
    local nameOnRight = cfg.nameAnchor == "Right"
    local nameX = sx
    local nameArea = headerW
    if details and headName then
      detailW, nameArea = headerW * 0.45, headerW * 0.51
      if nameOnRight then nameX = sx + headerW - nameArea else dx = sx + headerW - detailW end
    end
    if details then
      local tx, alignment = UF.TextAnchor(cfg.statusAnchor, dx, detailW)
      local color = class and m.classColor or (status and C.faint or C.muted)
      T.Text(tx, textY, T.Fit(details, detailW, T.font.tiny), color, T.font.tiny, alignment, alpha)
    end
    local iconSize, iconGap = 12 * s, 3 * s
    local iconW = roles.Width(roleMask, iconSize, iconGap)
    if not headName and details then nameArea = 0 end
    local nameW, nextX = 0, nameX
    if headName then
      local available = nameArea - iconW - 4 * s
      if available >= 12 * s then
        local nameColor = UF.NameColor(cfg, customUnit) or m.color or C.text
        local tx, alignment = UF.TextAnchor(cfg.nameAnchor, nameX, available)
        nameW = T.Text(tx, textY, T.Fit(headName, available, nameFont), nameColor, nameFont, alignment, alpha)
        nextX = tx + nameW * (alignment == "right" and 0 or alignment == "center" and 0.5 or 1)
      end
    end
    if roleMask ~= 0 and nameX + nameArea - nextX >= iconW then
      roleHovered = roles.Draw(roleMask, nextX + (nameW > 0 and 4 * s or 0), textY, iconSize, iconGap, ROLE_COLORS)
    end
  end
  UF.Draw(cfg, card.layout, sx, barY, s, slot.prefix, customUnit)
  if card.petName then
    local label = T.Fit(card.petName, math.max(1, sw), T.font.tiny)
    T.Text(sx, barY + (card.layout.height + 2) * s, label, C.pet, T.font.tiny, nil, alpha)
  end

  if info then
    clicks.Preview(info)
  elseif hovered and not overPin and not roleHovered and cfg.tooltip ~= false then
    local details = m.status and ("\n" .. m.status) or ""
    local role = m.roles ~= 0 and ("\n" .. roles.Labels[m.roles]) or ""
    local pet = m.pet and ("\nPet: " .. m.petName) or ""
    ui.SetTooltip(m.name .. details .. role .. pet .. "\nRight-click for group roles")
  end
  if clicked then
    local child = overPet and cfg.petClick ~= false and slot.petGauge or slot.gauge
    API.windows.ClickChild(window, child, "left")
  end
end

local function customBody(cfg, x0, y, w0, h, s)
  if cfg.showHeader ~= false then drawTitle(x0, y, w0, s, cfg.partyCount ~= false) end
  for _, card in ipairs(customCards) do
    drawCustomCard(cfg, card, x0 + (PAD + card.x) * s, y + card.y * s, frame.cardW * s, s)
  end
  if frame.invited or cfg.showActions ~= false then
    drawButtons(x0 + PAD * s, y + frame.actionsY * s, w0 - 2 * PAD * s, s)
  end
end

local function body(x0, y, w0, h, s)
  collectMembers()
  if frame.cfg then
    customBody(frame.cfg, x0, y, w0, h, s)
    return
  end
  drawTitle(x0, y, w0, s, true)
  local x, w = x0 + PAD * s, w0 - 2 * PAD * s
  local cy = y + HEAD * s + 4 * s
  if #members == 0 then
    T.Text(x0 + w0 / 2, cy + 3 * s, "Not in a group", C.faint, T.font.small, "center")
    cy = cy + 22 * s
  end
  for _, m in ipairs(members) do
    local slot = SLOTS[m.i]
    local ch = cardH(m) * s
    local clicked = T.Hit(slot.hit, x, cy, x + w, cy + ch)
    local hovered = clicks.MemberHovered()
    ui.DrawRectFilled(x, cy, x + w, cy + ch, C.ink[1], C.ink[2], C.ink[3], hovered and 0.07 or 0.035, 6 * s)
    if hovered then ui.DrawRect(x, cy, x + w, cy + ch, C.accent[1], C.accent[2], C.accent[3], 0.6, 6 * s, 1.5 * s) end
    local pad = 8 * s
    local overPin = pinButton(m, x + w - 4 * s, cy + 3 * s, s, hovered, 1)
    local headerW = m.pinned ~= nil and w - 20 * s or w
    local _, nh = T.TextSize("Ag", T.font.small)
    local iconSize, iconGap = 14 * s, 3 * s
    local iconW = roles.Width(m.roles, iconSize, iconGap)
    local name = T.Fit(m.name, headerW - 60 * s - (iconW > 0 and iconW + 4 * s or 0), T.font.small)
    local nameW = T.TextSize(name, T.font.small)
    T.Text(x + pad, cy + 5 * s, name, m.color or C.text, T.font.small)
    local roleHovered = roles.Draw(m.roles, x + pad + nameW + 4 * s, cy + 5 * s + (nh - iconSize) / 2,
      iconSize, iconGap, ROLE_COLORS)
    local status = (m.dead and "Dead") or (m.away and "Away") or (not m.hpText.text and m.hpText.right)
    if status then T.Text(x + headerW - pad, cy + 5 * s, status, m.dead and C.danger or C.muted, T.font.small, "right") end
    local by = cy + 5 * s + nh + 3 * s
    local hpHeight = (m.hpText.text and READOUT_H or 10) * s
    T.Bar(slot.hp, x + pad, by, x + w - pad, by + hpHeight, s, m.dead and 0 or m.hp,
      m.tint or ((m.hp or 1) < 0.25 and C.hpLow or C.hp), m.hpText.text and m.hpText or nil)
    by = by + hpHeight + 2 * s
    local half = (w - 2 * pad - 4 * s) / 2
    if m.mana and not m.manaReadout then
      T.Bar(slot.mana, x + pad, by, x + pad + half, by + 4 * s, s, m.mana, C.mana)
    end
    if m.endurance and not m.enduranceReadout then
      T.Bar(slot.endurance, x + pad + half + 4 * s, by, x + w - pad, by + 4 * s, s, m.endurance, C.endurance)
    end
    by = by + 7 * s
    if m.manaReadout then
      T.Bar(slot.mana, x + pad, by, x + w - pad, by + READOUT_H * s, s, m.mana, C.mana, m.manaText)
      by = by + READOUT_STEP * s
    end
    if m.enduranceReadout then
      T.Bar(slot.endurance, x + pad, by, x + w - pad, by + READOUT_H * s, s, m.endurance, C.endurance, m.enduranceText)
      by = by + READOUT_STEP * s
    end
    local child = slot.gauge
    if m.pet then
      local px0, px1, py1 = x + pad + 10 * s, x + w - pad, by + (m.petReadout and READOUT_H or 5) * s
      T.Bar(slot.pet, px0, by, px1, py1, s, m.pet, C.pet, m.petText)
      if (hovered or clicked) and ui.IsMouseHoveringRect(px0, by, px1, py1) then child = slot.petGauge end
    end
    local info
    clicked, info = memberInput(m, WINDOW, slot, hovered, clicked, child == slot.petGauge, overPin)
    if info then
      clicks.Preview(info)
    elseif hovered and not overPin and not roleHovered then
      ui.SetTooltip(m.name .. (m.roles ~= 0 and ("\n" .. roles.Labels[m.roles]) or "")
        .. (m.pet and ("\nPet: " .. m.petName) or "") .. "\nRight-click for group roles\nAlt+right-click for readout options")
    end
    if clicked then API.windows.ClickChild(WINDOW, child, "left") end
    cy = cy + ch + 4 * s
  end
  drawButtons(x, cy, w, s)
end

ui.window("Group", function()
  if not API.session.InGame() then return end
  membersReady = false
  frame.invited = API.windows.ChildShown(WINDOW, "FollowButton") == true
  frame.canInvite = API.windows.ChildState(WINDOW, "InviteButton") == true
  frame.grouped = API.windows.ChildState(WINDOW, "DisbandButton") == true
  frame.cfg = UF.HudConfig(OPTS)
  if frame.cfg and not frame.invited and not UF.Allowed(frame.cfg) and not hud.Unlocked() then
    API.windows.Shown(WINDOW)
    return
  end
  OPTS.panel = not frame.cfg
  OPTS.inputs = not (frame.cfg and frame.cfg.clickThrough and not frame.invited)
  hud.Window(WINDOW, "Group", OPTS, body)
end)
