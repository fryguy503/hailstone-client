-- The HUD (gamepad pack): always on, never takes the pad's focus. Each part stands in for a stock window, so its
-- key and the EQ menu still show and hide it, and the C++ window stays off:
--   Player (PlayerWindow)      name, level and class, HP / mana / endurance, a bard's pulsing song, experience
--   Target (TargetWindow)      name in its con colour, HP, its buffs, the target's target
--   Group (GroupWindow)        the members' HP / mana / endurance (a click targets one, as F2..F6)
--   Pet (PetInfoWindow)        the pet's name and HP
--   Extended Target (ExtendedTargetWnd)   the slots holding a spawn: name, HP, role (a click targets one)
--   Casting (CastingWindow)    the spell being cast and its bar
--   Buffs (BuffWindow, ShortDurationBuffWindow)   icons with the time left
--   Compass (CompassWindow)    a heading strip with the compass marks (expedition, adventure, /find path, task)
--   Minimap (a client extension, no stock window): the zone map around the player, top right; a click opens the
--                              map window (MapViewWnd), the wheel or + / - zoom, a right click turns rotation on/off
-- Every value is the game's (hs.Label / hs.Gauge by EQType, the stock windows' children); nothing is computed here.
local API = hs.UI
-- Asked once: the catalog does not change while the interface runs (API.Supports scans it).
local HAS_TARGET_DISTANCE = API.Supports and API.Supports("session", "TargetDistance") == true
local T = dofile("lib/theme.lua")
local pad = dofile("lib/pad.lua")
local W = dofile("lib/window.lua")
local A = dofile("lib/actions.lua")
local roles = dofile("lib/role_icons.lua")
local vitals = dofile("lib/vitals.lua")
local cues = dofile("lib/target_cues.lua")
local C = T.C
local ROLE_COLORS = { C.mana, C.accent, C.endurance }
local playerClassColor = { 0, 0, 0, 1 }

-- A HUD window at x, y (design px), w x h; inputs: the mouse may click in it. draw(x0, y0, x1, y1). Returns the
-- alpha it drew at (T.hudAlpha), for a hit area that draws over it.
local function hud(name, x, y, w, h, inputs, draw)
  T.frame()
  T.resetFonts()
  local px, py, pw, ph = T.px(x), T.px(y), T.px(w), T.px(h)
  if px < 0 then px = T.W + px - pw end -- negative x: from the right edge
  if py < 0 then py = T.H + py - ph end
  ui.SetNextWindowPos(px, py, ui.Cond.Always)
  ui.SetNextWindowSize(pw, ph, ui.Cond.Always)
  ui.PushStyleVar(ui.StyleVar.WindowPadding, 0, 0)
  ui.PushStyleVar(ui.StyleVar.WindowBorderSize, 0)
  local flags = ui.WindowFlags.NoDecoration | ui.WindowFlags.NoBackground | ui.WindowFlags.NoSavedSettings
      | ui.WindowFlags.NoMove | ui.WindowFlags.NoFocusOnAppearing | ui.WindowFlags.NoBringToFrontOnFocus | W.NoNav
  if not inputs then flags = flags | ui.WindowFlags.NoInputs end
  -- the Options window's Window Transparency and the HUD's fades (lib/theme.lua T.hudAlpha)
  local alpha = T.hudAlpha(name, px, py, px + pw, py + ph)
  if alpha < 1 then ui.PushStyleVar(ui.StyleVar.Alpha, alpha) end
  if ui.Begin(name, nil, flags) then
    T.font(T.BASE)
    draw(px, py, px + pw, py + ph)
    T.unfont()
  end
  ui.End()
  ui.PopStyleVar(alpha < 1 and 3 or 2)
  return alpha
end

local function num(type)
  local t = API.character.Label(type)
  return t or ""
end

-- A window that takes the mouse over x0, y0 .. x1, y1 (screen px) alone, over a HUD window that takes none: the part
-- of a panel a click does something on, so the rest of the panel leaves the mouse to the world. draw(x0, y0, x1, y1);
-- alpha: the panel's (what hud returned), for a hit area that draws.
local function hitArea(name, x0, y0, x1, y1, draw, alpha)
  ui.SetNextWindowPos(x0, y0, ui.Cond.Always)
  ui.SetNextWindowSize(math.max(1, x1 - x0), math.max(1, y1 - y0), ui.Cond.Always)
  ui.PushStyleVar(ui.StyleVar.WindowPadding, 0, 0)
  ui.PushStyleVar(ui.StyleVar.WindowBorderSize, 0)
  local minSize = ui.StyleVar.WindowMinSize -- (ImGui's 32 px smallest window would reach past the strip)
  if minSize then ui.PushStyleVar(minSize, 1, 1) end
  local flags = ui.WindowFlags.NoDecoration | ui.WindowFlags.NoBackground | ui.WindowFlags.NoSavedSettings
      | ui.WindowFlags.NoMove | ui.WindowFlags.NoFocusOnAppearing | ui.WindowFlags.NoBringToFrontOnFocus | W.NoNav
  local faded = alpha and alpha < 1
  if faded then ui.PushStyleVar(ui.StyleVar.Alpha, alpha) end
  if ui.Begin(name, nil, flags) then draw(x0, y0, x1, y1) end
  ui.End()
  ui.PopStyleVar((minSize and 3 or 2) + (faded and 1 or 0))
end

-- ---------------------------------------------------------------- player
-- The name row, in a group: where the role icons go and a right click opens the group role menu (filled in by the
-- panel each frame, used by the name's hit area after it).
local nameRow = { shown = false }

ui.window("HUD Player", function()
  if not W.shown("PlayerWindow") then return end
  local mana, _, mraw = API.character.Gauge(2)
  local parcelWarning = API.windows.ChildShown("PlayerWindow", "PW_ParcelsOverLimitIcon") == true
  local parcelIcon = parcelWarning and "PW_ParcelsOverLimitIcon" or "PW_ParcelsIcon"
  local showParcel = parcelWarning or API.windows.ChildShown("PlayerWindow", parcelIcon) == true
  local parcelLabel = showParcel and API.windows.ChildTooltip("PlayerWindow", parcelIcon) or nil
  local parcelX0, parcelY0, parcelX1, parcelY1
  nameRow.shown = false
  -- a bard's song repeating after its first cast (hs.PulsingSong, a Hailstone extension the modern player window
  -- shows too): a bar under endurance while it pulses
  local _, song = API.character.PulsingSong()
  if song == "" then song = nil end
  local height = (mraw ~= -1 and 176 or 148) + (parcelLabel and 24 or 0) + (song and 27 or 0)
  local panelAlpha = hud("HUD Player", 32, 28, 470, height, false, function(x0, y0, x1, y1)
    T.panel(x0, y0, x1, y1, 0.9)
    -- auto attack (PlayerWindow's A_AttackIndicatorAnim*): a pulsing red wash and a thick red ring
    if API.windows.ChildShown("PlayerWindow", "A_AttackIndicatorAnimTop") == true then
      local pulse = math.abs(math.sin(ui.GetTime() * 4))
      T.rect(x0, y0, x1, y1, C.bad, 0.06 + 0.12 * pulse, T.px(14))
      local t = T.px(4)
      T.outline(x0 - t / 2, y0 - t / 2, x1 + t / 2, y1 + t / 2, C.bad, 0.55 + 0.45 * pulse, T.px(14) + t / 2, t)
    end
    local p = T.px(16)
    local name = (API.character.Label(1, true) or ""):gsub("\n.*", "")
    local lvl = num(2)
    local cls, cr, cg, cb = API.character.Label(3)
    cls = cls or ""
    local level = (lvl ~= "" and ("Level " .. lvl) or "") .. (cls ~= "" and ("  " .. cls) or "")
    local timer = API.character.Label(137) or ""
    T.font(18)
    level = T.fit(level, (x1 - x0 - 2 * p) * 0.45)
    local levelW = ui.CalcTextSize(level)
    local timerW = timer ~= "" and ui.CalcTextSize(timer) or 0
    T.unfont()
    local nameRight = x1 - p - levelW - (levelW > 0 and T.px(14) or 0)
      - timerW - (timerW > 0 and T.px(14) or 0)
    T.font(26)
    local mask = roles.Mask("PlayerWindow")
    local iconSize, iconGap = T.px(18), T.px(4)
    local iconW = roles.Width(mask, iconSize, iconGap)
    local fittedName = T.fit(name, nameRight - x0 - p - (iconW > 0 and iconW + T.px(6) or 0))
    local nameW, nh = T.text(x0 + p, y0 + p - T.px(2), fittedName)
    local nameY = y0 + p - T.px(2)
    local iconX, iconY = x0 + p + nameW + T.px(6), nameY + (nh - iconSize) / 2
    -- in a group the name row takes the mouse (its own window, below) and draws the icons, for their tooltips;
    -- the rest of the panel takes no input, so a click there reaches the world as it did before
    if API.windows.ChildState("GroupWindow", "DisbandButton") == true or mask ~= 0 then
      nameRow.shown = true
      nameRow.x0, nameRow.y0, nameRow.x1, nameRow.y1 = x0 + p, nameY, nameRight, nameY + nh
      nameRow.mask, nameRow.ix, nameRow.iy, nameRow.size, nameRow.gap = mask, iconX, iconY, iconSize, iconGap
    else
      roles.Draw(mask, iconX, iconY, iconSize, iconGap, ROLE_COLORS)
    end
    T.unfont()
    T.font(18)
    if cr then
      playerClassColor[1], playerClassColor[2], playerClassColor[3] = cr, cg, cb
    end
    T.textIn(x0 + p, y0 + p, x1 - p, y0 + p + nh, level, cr and playerClassColor or C.dim, 1)
    -- the combat timer (label 137: OP_RestState's downtime left), left of the level while it runs
    if timer ~= "" then
      T.textIn(x0 + p, y0 + p, x1 - p - levelW - T.px(14), y0 + p + nh, timer, C.endurance, 1)
    end
    T.unfont()
    local y = y0 + p + nh + T.px(8)
    local bh = T.px(30)
    local hp = API.character.Gauge(1)
    T.bar(x0 + p, y, x1 - p, y + bh, hp, C.hp, num(17) .. " / " .. num(18), num(19) .. "%")
    y = y + bh + T.px(6)
    local small = T.px(22)
    T.font(17)
    if mraw ~= -1 then
      T.bar(x0 + p, y, x1 - p, y + small, mana, C.mana, num(124) .. " / " .. num(125), num(20) .. "%")
      y = y + small + T.px(5)
    end
    local en = API.character.Gauge(3)
    T.bar(x0 + p, y, x1 - p, y + small, en, C.endurance, num(126) .. " / " .. num(127), num(21) .. "%")
    if song then
      y = y + small + T.px(5)
      T.bar(x0 + p, y, x1 - p, y + small, 1, C.cast, T.fit(song, (x1 - x0 - 2 * p) * 0.7), "Pulsing")
    end
    if parcelLabel then
      local animation = parcelWarning and "A_ParcelsOverLimitIcon" or "A_ParcelsIcon"
      local tex, u0, v0, u1, v1, aw, ah = API.assets.Animation(animation)
      if type(tex) == "userdata" then
        local scale = math.min(T.px(34) / aw, T.px(21) / ah)
        parcelX0, parcelY0 = x0 + p, y1 - T.px(30)
        parcelX1, parcelY1 = parcelX0 + aw * scale, parcelY0 + ah * scale
        T.icon(tex, u0, v0, u1, v1, parcelX0, parcelY0, parcelX1, parcelY1)
      else
        T.draw(x0 + p, y1 - T.px(30), parcelLabel, parcelWarning and C.bad or C.accent)
      end
    end
    T.unfont()
    -- experience: a thin line along the bottom edge
    local xp = API.character.Gauge(4) or 0
    local ey = y1 - T.px(7)
    T.rect(x0 + p, ey, x1 - p, ey + T.px(4), C.sunken, 1, T.px(2))
    if xp > 0 then T.rect(x0 + p, ey, x0 + p + (x1 - x0 - 2 * p) * math.min(1, xp), ey + T.px(4), C.exp, 1, T.px(2)) end
  end)
  if parcelX0 then
    hitArea("HUD Parcel Status", parcelX0, parcelY0, parcelX1, parcelY1, function()
      if ui.IsWindowHovered() then ui.SetTooltip(parcelLabel) end
    end)
  end
  if not nameRow.shown then return end
  local r = nameRow
  hitArea("HUD Player Name", r.x0, r.y0, r.x1, r.y1, function(x0, y0, x1, y1)
    -- a left click targets the player (CPlayerWnd's click on its gauges), a right click opens the group role menu
    if ui.InvisibleButton("##name", x1 - x0, y1 - y0) then API.windows.ClickChild("PlayerWindow", "PlayerHP", "left") end
    local hovered = ui.IsItemHovered()
    local roleHovered = roles.Draw(r.mask, r.ix, r.iy, r.size, r.gap, ROLE_COLORS)
    if hovered and not roleHovered then ui.SetTooltip("Right-click for group roles") end
    if hovered and ui.IsMouseClicked(ui.Mouse.Right) then API.windows.ClickChild("PlayerWindow", "PlayerHP", "right") end
  end, panelAlpha)
end)

-- ---------------------------------------------------------------- target
local conRgba, conBar = { 0, 0, 0, 1 }, { 0, 0, 0, 1 } -- the target's con colour, and its bar's (darker)
local function conColour()
  if API.windows.ChildShown("TargetWindow", "A_TargetBoxStaticAnimFill") == false then return nil end
  local r, g, b = API.windows.ChildColor("TargetWindow", "A_TargetBoxStaticAnimFill", "decal")
  if r then
    conRgba[1], conRgba[2], conRgba[3] = r, g, b
    return conRgba
  end
  return nil
end

local TARGET_BUFFS = {} -- TargetWindow's Buff0..Buff41
for i = 0, 41 do TARGET_BUFFS[i + 1] = "Buff" .. i end
local targetBuffs = {} -- the slots holding a buff, in order
-- The slots holding a buff are found every 0.25 s (42 slots asked), and at once for a new target; their icons are
-- read every frame (an emptied slot's icon is gone at once).
local nTargetBuffs, buffsAt, buffsFor = 0, nil, nil
local distFeet, distText -- the target's distance and its text, made again only when it changes
local assist = {} -- keep the full name for the host, and the fitted label for the strip

ui.window("HUD Target", function()
  if not W.shown("TargetWindow") then
    buffsAt, assist.name, assist.label = nil, nil, nil
    return
  end
  local frac, name, raw = API.character.Gauge(6, true)
  if raw == -1 or not name or name == "" then
    buffsAt, assist.name, assist.label = nil, nil, nil -- (the next target's buffs found at once)
    return
  end
  -- a second row only for the target's buffs or its target (hs.Gauge(27))
  local tfrac, tname, traw = API.character.Gauge(27, true)
  local now = ui.GetTime()
  if not buffsAt or now - buffsAt >= 0.25 or now < buffsAt or name ~= buffsFor then
    buffsAt, buffsFor = now, name
    local nBuffs = 0
    for i = 1, #TARGET_BUFFS do
      if API.buffs.Slot("TargetWindow", TARGET_BUFFS[i]) then
        nBuffs = nBuffs + 1
        targetBuffs[nBuffs] = TARGET_BUFFS[i]
      end
    end
    nTargetBuffs = nBuffs
  end
  local nBuffs = nTargetBuffs
  local hasTot = traw ~= -1 and tname and tname ~= ""
  local extra = hasTot or nBuffs > 0
  local totX0, totY0, totX1, totY1
  local assistName = API.character.AssistMismatch("auto", assist.name)
  if assistName ~= assist.name then assist.name, assist.label = assistName, nil end
  local strip = 38 -- Reserve the row under the compass so the target-of-target button never jumps.
  hud("HUD Target", 660, 74, 600, (extra and 150 or 110) + strip, false, function(x0, y0, x1, y1)
    if assist.name then
      local bottom = y0 + T.px(strip - 4)
      T.panel(x0, y0, x1, bottom, 0.97)
      T.font(20)
      local left = x0 + T.px(20)
      local width = T.textIn(left, y0, x1, bottom, "Off assist   |   MA", C.gold, 0)
      left = left + width + T.px(14)
      local right = x1 - T.px(16)
      local available, font = right - left, ui.GetIO().fontRevision
      if not assist.label or assist.width ~= available or assist.font ~= font or assist.scale ~= T.S then
        assist.width, assist.font, assist.scale = available, font, T.S
        assist.label = T.fit(assist.name, available)
      end
      T.textIn(left, y0, right, bottom, assist.label, C.text, 0)
      T.unfont()
    end
    y0 = y0 + T.px(strip)
    T.panel(x0, y0, x1, y1, 0.9)
    local con = conColour()
    local p = T.px(16)
    if con then -- the con colour as the panel's left edge and the name
      T.rect(x0, y0 + T.px(14), x0 + T.px(6), y1 - T.px(14), con, 1, T.px(3))
    end
    -- Con Labels (Options > Interface; game/accessibility.h): the con colour in words, which the host gives the con
    -- box as its tooltip while the option is on.
    local conName = con and API.windows.ChildTooltip("TargetWindow", "A_TargetBoxStaticAnimFill")
    local shown = (conName and conName ~= "") and (name .. " (" .. conName .. ")") or name
    T.font(26)
    local _, nh = ui.CalcTextSize("Ag")
    local patterns, symbols = cues.options()
    local nx = x0 + p + T.px(4)
    if symbols and raw and raw >= 0 and frac and frac < 0.25 then
      nx = cues.symbol(nx, y0 + p + nh / 2, 1.5 * T.S, C.text)
    end
    T.textIn(nx, y0 + p - T.px(2), x1 - p - T.px(90), y0 + p + nh, shown, con or C.text, 0)
    T.unfont()
    -- The distance the client's range checks use (hs.UI.session.TargetDistance, UI API 1.21); an older host lacks it.
    if HAS_TARGET_DISTANCE then
      local d = API.session.TargetDistance()
      if d then
        T.font(18)
        local feet = math.floor(d + 0.5)
        if feet ~= distFeet then distFeet, distText = feet, string.format("%d ft", feet) end -- (made when it changes)
        T.textIn(x1 - p - T.px(140), y0 + p, x1 - p, y0 + p + nh, distText, C.dim, 1)
        T.unfont()
      end
    end
    local y = y0 + p + nh + T.px(6)
    local bh = T.px(30)
    local pct = API.character.Label(29) or ""
    local right = pct ~= "" and (pct .. "%") or ""
    if con then conBar[1], conBar[2], conBar[3] = con[1] * 0.85, con[2] * 0.85, con[3] * 0.85 end
    local bx = x0 + p + T.px(4)
    T.bar(bx, y, x1 - p, y + bh, raw == -3 and 0 or frac, con and conBar or C.hp, raw == -3 and "Corpse" or "", right)
    if patterns and raw ~= -3 then
      cues.pattern(bx, y, x1 - p, y + bh, T.S, frac, false, 0, ui.CalcTextSize(right) + T.px(10))
    end
    y = y + bh + T.px(8)
    -- the target's buffs: small icons
    local s = T.px(28)
    local x = x0 + p + T.px(4)
    for i = 1, nBuffs do
      local tex, u0, v0, u1, v1 = API.windows.ChildArt("TargetWindow", targetBuffs[i], "decal")
      if type(tex) == "userdata" then
        T.icon(tex, u0, v0, u1, v1, x, y, x + s, y + s)
        x = x + s + T.px(3)
        if x + s > x1 - p - T.px(180) then break end
      end
    end
    -- the target's target
    if hasTot then
      T.font(16)
      totX0, totY0, totX1, totY1 = x1 - p - T.px(170), y + T.px(2), x1 - p, y + s - T.px(2)
      T.bar(totX0, totY0, totX1, totY1, tfrac, C.hp, T.fit(tname, T.px(150)))
      T.unfont()
    end
  end)
  if totX0 then
    hitArea("HUD Target of Target", totX0, totY0, totX1, totY1, function(x0, y0, x1, y1)
      if ui.InvisibleButton("##tot", x1 - x0, y1 - y0) then
        API.windows.ClickChild("TargetOfTargetWindow", "TargetOfTarget_HP", "left")
      end
    end)
  end
end)

-- ---------------------------------------------------------------- group
local clicks = dofile("lib/click_casting.lua")
local preview = {}
local MEMBER_IDS = {} -- each row's button and the group window's gauge for it
for i = 1, 5 do
  MEMBER_IDS[i] = { button = "##member" .. i, gauge = "Gauge" .. i, pet = "PetGauge" .. i,
    pin = "Hailstone_GroupPin" .. i }
end
local members = {} -- the members shown this frame (records kept from frame to frame)

ui.window("HUD Group", function()
  if not W.shown("GroupWindow") then return end
  local hpMode, manaMode, enduranceMode, petMode = vitals.modes()
  local count, height = 0, 16
  for i = 1, 5 do
    local frac, name, raw, tr, tg, tb = API.character.Gauge(10 + i)
    -- tr, tg, tb: a special value's tint (-2, not in the zone: full in the game's dark red)
    if raw ~= -1 and name and name ~= "" then
      count = count + 1
      local m = members[count]
      if not m then
        m = { rgba = { 0, 0, 0, 1 } }
        members[count] = m
      end
      m.i, m.name, m.hp = i, name, frac
      if raw == -3 then m.hpText = "Dead"
      elseif raw == -2 then m.hpText = "Away"
      else m.hpText = vitals.text(hpMode, 10 + i) end
      local mana, _, manaRaw = API.character.Gauge(30 + i)
      local endurance, _, enduranceRaw = API.character.Gauge(35 + i)
      m.mana = manaRaw and manaRaw >= 0 and mana or nil
      m.endurance = enduranceRaw and enduranceRaw >= 0 and endurance or nil
      m.manaText = m.mana and vitals.text(manaMode, 30 + i) or ""
      m.enduranceText = m.endurance and vitals.text(enduranceMode, 35 + i) or ""
      m.pet, m.petText = nil, ""
      if petMode ~= "none" then
        local pf, _, petRaw = API.character.Gauge(16 + i)
        if petRaw and petRaw >= 0 then m.pet, m.petText = pf, vitals.text(petMode, 16 + i) end
      end
      m.rowH = 62 + (m.manaText ~= "" and 23 or 0) + (m.enduranceText ~= "" and 23 or 0) + (m.pet and 23 or 0)
      height = height + m.rowH + 6
      m.roles = roles.Mask("GroupWindow", i)
      local _, pinned = API.windows.ChildState("GroupWindow", MEMBER_IDS[i].pin)
      m.pinned = pinned
      if tr then
        m.tint = m.rgba
        m.tint[1], m.tint[2], m.tint[3] = tr, tg, tb
      else
        m.tint = nil
      end
    end
  end
  if count == 0 then return end
  hud("HUD Group", 32, 214, 400, height, true, function(x0, y0, x1, y1)
    local y = y0
    T.font(18)
    local _, th = ui.CalcTextSize("Ag") -- (once for the rows, in their font)
    T.unfont()
    for k = 1, count do
      local m = members[k]
      local ids = MEMBER_IDS[m.i]
      local ry1 = y + T.px(m.rowH)
      ui.SetCursorPos(0, y - y0)
      local clicked = ui.InvisibleButton(ids.button, x1 - x0, T.px(m.rowH))
      local hovered = ui.IsItemHovered()
      T.panel(x0, y, x1, ry1, hovered and 1 or 0.85, T.px(12))
      local p = T.px(12)
      T.font(18)
      local iconSize, iconGap = T.px(18), T.px(4)
      local iconW = roles.Width(m.roles, iconSize, iconGap)
      local readoutW = ui.CalcTextSize(m.hpText)
      if m.pinned then
        readoutW = readoutW + iconGap + iconSize
        roles.Pin(x1 - p - readoutW, y + T.px(6) + (th - iconSize) / 2, iconSize, true, C.accent)
      end
      local member = m.name:gsub("\n.*", "")
      local name = T.fit(member, x1 - x0 - 2 * p - readoutW - T.px(8)
        - (iconW > 0 and iconW + T.px(6) or 0))
      local nameW = ui.CalcTextSize(name)
      T.draw(x0 + p, y + T.px(6), name)
      roles.Draw(m.roles, x0 + p + nameW + T.px(6), y + T.px(6) + (th - iconSize) / 2,
        iconSize, iconGap, ROLE_COLORS)
      T.textIn(x0 + p, y + T.px(6), x1 - p, y + T.px(6) + th, m.hpText, C.dim, 1)
      T.unfont()
      local by = y + T.px(10) + th
      T.bar(x0 + p, by, x1 - p, by + T.px(12), m.hp, m.tint or C.hp)
      local half = (x1 - x0 - 2 * p - T.px(6)) / 2
      by = by + T.px(16)
      if m.mana and m.manaText == "" then T.bar(x0 + p, by, x0 + p + half, by + T.px(7), m.mana, C.mana) end
      if m.endurance and m.enduranceText == "" then
        T.bar(x1 - p - half, by, x1 - p, by + T.px(7), m.endurance, C.endurance)
      end
      by = by + T.px(11)
      local child = ids.gauge
      if m.rowH > 62 then
        T.font(16)
        if m.manaText ~= "" then
          T.bar(x0 + p, by, x1 - p, by + T.px(19), m.mana, C.mana, "Mana", m.manaText)
          by = by + T.px(23)
        end
        if m.enduranceText ~= "" then
          T.bar(x0 + p, by, x1 - p, by + T.px(19), m.endurance, C.endurance, "Endurance", m.enduranceText)
          by = by + T.px(23)
        end
        if m.pet then
          local bottom = by + T.px(19)
          T.bar(x0 + p, by, x1 - p, bottom, m.pet, C.good, "Pet HP", m.petText)
          if (hovered or clicked) and ui.IsMouseHoveringRect(x0 + p, by, x1 - p, bottom) then child = ids.pet end
        end
        T.unfont()
      end
      local used, info
      if hovered then
        used, info = API.spells.ClickCastMember(false, child == ids.pet and "" or member, preview)
      end
      if not used then
        if hovered and not ui.GetIO().alt and ui.IsMouseClicked(ui.Mouse.Right) then
          API.windows.ClickChild("GroupWindow", ids.gauge, "right")
        end
        if clicked then API.windows.ClickChild("GroupWindow", child, "left") end
      end
      if info then clicks.Preview(info) end
      y = ry1 + T.px(6)
    end
  end)
end)

-- ---------------------------------------------------------------- extended target
-- The slots that hold a spawn (the server's auto haters: NPCs with aggro on you or your group; the roles the game's
-- menu or /xtarget set), under the minimap: name in its con colour, HP, the role when it is not an auto hater, the
-- aggro and the mana and endurance bars while the game shows them (the slot menu's switches, as Modern's rows). The
-- count of slots is the server's (5 + the Extended Target AA's) less the slots the server module hides. A click
-- targets the slot's spawn. The pad uses the slots, empty ones too, from the main menu's Targets (xtarget.lua).
local XT_IDS = {} -- each slot's children
for n = 0, 19 do
  XT_IDS[n] = { gauge = "ETW_Gauge" .. n, hpLabel = "ETW_HPLabel" .. n, role = "ETW_Role" .. n, button = "##xtarget" .. n,
    mana = "ETW_ManaGauge" .. n, stamina = "ETW_STAGauge" .. n, aggro = "ETW_AggroPct" .. n }
end
local xtRows = {} -- the slots holding a spawn this frame (records kept from frame to frame)
-- Each slot's role (its tooltip), asked every 0.25 s rather than a frame: it changes only when a role is set.
local xtRoles, xtRolesAt = {}, {}
local function xtRole(window, n)
  local now, at = ui.GetTime(), xtRolesAt[n]
  if not at or now - at >= 0.25 or now < at then
    xtRoles[n], xtRolesAt[n] = API.windows.ChildTooltip(window, XT_IDS[n].role) or "", now
  end
  return xtRoles[n]
end
ui.window("HUD Extended Target", function()
  if not W.shown("ExtendedTargetWnd") then return end
  local WINDOW = "ExtendedTargetWnd"
  local nRows, slots, bars = 0, 0, false
  local labels = API.settings.Option("con_labels") == 1
  for n = 0, 19 do
    local ids = XT_IDS[n]
    -- a slot the game shows: in the server's count and not left out by a server's plugin (NMS: your own pets)
    -- (a hidden slot can sit between shown ones: all twenty are asked)
    local shown = API.windows.ChildShown(WINDOW, ids.gauge) ~= false
    if shown then slots = slots + 1 end
    if shown and API.windows.ChildShown(WINDOW, ids.hpLabel) == true then
      local frac, name = API.character.Gauge(42 + n)
      local r, g, b = API.windows.ChildColor(WINDOW, ids.gauge)
      local role = xtRole(WINDOW, n)
      nRows = nRows + 1
      local row = xtRows[nRows]
      if not row then
        row = { conRgba = { 0, 0, 0, 1 }, conBar = { 0, 0, 0, 1 } }
        xtRows[nRows] = row
      end
      row.n, row.name, row.hp, row.pct = n, name or "", frac, API.character.Label(151 + n) or ""
      local label = labels and API.windows.ChildTooltip(WINDOW, ids.gauge) or ""
      if row.label ~= label or row.unitName ~= row.name then
        row.label, row.unitName = label, row.name
        row.caption = label ~= "" and ("(" .. label .. ") " .. (row.name or "")) or (row.name or "")
      end
      row.role = role ~= "" and role ~= "Auto Hater" and role or nil
      row.mana = API.windows.ChildShown(WINDOW, ids.mana) == true and API.character.Gauge(62 + n) or nil
      row.endurance = API.windows.ChildShown(WINDOW, ids.stamina) == true and API.character.Gauge(82 + n) or nil
      row.aggro = API.windows.ChildShown(WINDOW, ids.aggro) == true and API.windows.Text(WINDOW, ids.aggro) or nil
      if row.aggro == "" then row.aggro = nil end
      bars = bars or row.mana ~= nil or row.endurance ~= nil
      if r then
        row.con = row.conRgba
        row.con[1], row.con[2], row.con[3] = r, g, b
        row.conBar[1], row.conBar[2], row.conBar[3] = r * 0.85, g * 0.85, b * 0.85
      else
        row.con = nil
      end
    end
  end
  if nRows == 0 then return end
  local rows = xtRows
  local rowH = bars and 60 or 52
  hud("HUD Extended Target", -24, 390, 300, 34 + nRows * (rowH + 4), true, function(x0, y0, x1, y1)
    T.font(16)
    local _, th = ui.CalcTextSize("Ag")
    T.textIn(x0 + T.px(10), y0 + T.px(4), x1 - T.px(10), y0 + T.px(4) + th, "Extended Target", C.dim, 0)
    T.textIn(x0 + T.px(10), y0 + T.px(4), x1 - T.px(10), y0 + T.px(4) + th, nRows .. " / " .. slots, C.dim, 1)
    T.unfont()
    local y = y0 + T.px(30)
    T.font(17)
    local _, h = ui.CalcTextSize("Ag") -- (once for the rows, in their font)
    T.unfont()
    for k = 1, nRows do
      local r = rows[k]
      local ry1 = y + T.px(rowH)
      ui.SetCursorPos(0, y - y0)
      if ui.InvisibleButton(XT_IDS[r.n].button, x1 - x0, T.px(rowH)) then API.windows.ClickChild(WINDOW, XT_IDS[r.n].gauge, "left") end
      T.panel(x0, y, x1, ry1, ui.IsItemHovered() and 1 or 0.85, T.px(10))
      local p = T.px(10)
      T.font(17)
      local reserve = T.px((r.role and 110 or 50) + (r.aggro and 50 or 0))
      T.textIn(x0 + p, y + T.px(5), x1 - p - reserve, y + T.px(5) + h, T.fit(r.caption, x1 - x0 - 2 * p - reserve), r.con or C.text, 0)
      local right = r.pct ~= "" and (r.pct .. "%") or ""
      if r.aggro then right = r.aggro .. "  " .. right end
      if r.role then right = r.role .. "  " .. right end
      T.textIn(x0 + p, y + T.px(5), x1 - p, y + T.px(5) + h, right, C.dim, 1)
      T.unfont()
      local by = y + T.px(9) + h
      T.bar(x0 + p, by, x1 - p, by + T.px(10), r.hp, r.con and r.conBar or C.hp)
      if r.mana or r.endurance then
        local half = (x1 - x0 - 2 * p - T.px(6)) / 2
        by = by + T.px(13)
        if r.mana then T.bar(x0 + p, by, x0 + p + half, by + T.px(5), r.mana, C.mana) end
        if r.endurance then T.bar(x1 - p - half, by, x1 - p, by + T.px(5), r.endurance, C.endurance) end
      end
      y = ry1 + T.px(4)
    end
  end)
end)

-- ---------------------------------------------------------------- pet
ui.window("HUD Pet", function()
  if not W.shown("PetInfoWindow") then return end
  local frac, name, raw = API.character.Gauge(16)
  if raw == -1 or not name or name == "" then return end
  hud("HUD Pet", 32, -350, 400, 70, false, function(x0, y0, x1, y1)
    local hp = GPSTATE.hudPet or {} -- (the chat ticker stays under it)
    hp.y1, hp.at = y1, ui.GetTime()
    GPSTATE.hudPet = hp
    T.panel(x0, y0, x1, y1, 0.85, T.px(12))
    local p = T.px(12)
    T.font(18)
    local _, th = ui.CalcTextSize("Ag")
    local readout = vitals.text(vitals.petMode(), 16)
    local readoutW = ui.CalcTextSize(readout)
    T.draw(x0 + p, y0 + T.px(6), T.fit("Pet: " .. name, x1 - x0 - 2 * p - T.px(8) - readoutW))
    T.textIn(x0 + p, y0 + T.px(6), x1 - p, y0 + T.px(6) + th, readout, C.dim, 1)
    T.unfont()
    T.bar(x0 + p, y0 + T.px(12) + th, x1 - p, y0 + T.px(26) + th, frac, C.good)
  end)
end)

-- ---------------------------------------------------------------- casting
ui.window("HUD Casting", function()
  if not W.shown("CastingWindow") then return end
  local frac, _, raw = API.character.Gauge(7)
  if raw == -1 then return end
  hud("HUD Casting", 710, -330, 500, 64, false, function(x0, y0, x1, y1)
    T.panel(x0, y0, x1, y1, 0.9, T.px(14))
    local p = T.px(12)
    T.bar(x0 + p, y0 + p, x1 - p, y1 - p, frac, C.cast, API.character.Label(134) or "")
  end)
end)

-- ---------------------------------------------------------------- buffs
local BUFF_IDS = {} -- Buff0..Buff41
for i = 0, 41 do BUFF_IDS[i] = "Buff" .. i end
local blocks = { BuffWindow = { n = 0 }, ShortDurationBuffWindow = { n = 0 } } -- each window's buffs this frame

-- The buffs of `screen`'s count slots, packed: its block (n of them, each a record kept from frame to frame).
local function buffBlock(screen, count)
  local list = blocks[screen]
  local n = 0
  for i = 0, count - 1 do
    local spell, ms, name, _, fade = API.buffs.Slot(screen, BUFF_IDS[i])
    if spell then
      n = n + 1
      local b = list[n]
      if not b then
        b = {}
        list[n] = b
      end
      b.id, b.ms, b.name, b.fade = BUFF_IDS[i], ms, name, fade or 1
      -- the time left under it (T.short), formatted again only when the whole second changes
      if ms and ms > 0 then
        local sec = math.floor(ms / 1000)
        if b.sec ~= sec then b.sec, b.time = sec, T.short(ms / 1000) end
      end
    end
  end
  list.n = n
  return list
end

local function drawBuffs(screen, list, x0, y0, x1, size)
  local gap = T.px(6)
  local x, y = x1 - size, y0
  T.font(14)
  local _, th = ui.CalcTextSize("0")
  for k = 1, list.n do
    local b = list[k]
    local tex, u0, v0, u1, v1 = API.windows.ChildArt(screen, b.id, "decal")
    T.rect(x - 2, y - 2, x + size + 2, y + size + 2, C.sunken, 1, T.px(6))
    T.icon(tex, u0, v0, u1, v1, x, y, x + size, y + size, 0.2 + 0.8 * b.fade) -- the game's fade under 19 s
    if b.ms and b.ms > 0 then
      local t = b.time
      local tw = ui.CalcTextSize(t)
      T.draw(x + (size - tw) / 2, y + size + T.px(1), t, b.ms < 30000 and C.endurance or C.dim)
    end
    x = x - size - gap
    if x < x0 then
      x = x1 - size
      y = y + size + th + T.px(8)
    end
  end
  T.unfont()
  return y + size + th + T.px(8)
end

ui.window("HUD Buffs", function()
  local long = W.shown("BuffWindow")
  local short = W.shown("ShortDurationBuffWindow")
  if not long and not short then return end
  local lb = long and buffBlock("BuffWindow", 42) or nil
  local sb = short and buffBlock("ShortDurationBuffWindow", 20) or nil
  local nl, ns = lb and lb.n or 0, sb and sb.n or 0
  if nl == 0 and ns == 0 then return end
  hud("HUD Buffs", -344, 24, 300, 420, false, function(x0, y0, x1, y1)
    local size = T.px(40)
    local y = y0
    if nl > 0 then y = drawBuffs("BuffWindow", lb, x0, y, x1, size) end
    if ns > 0 then drawBuffs("ShortDurationBuffWindow", sb, x0, y + T.px(6), x1, T.px(34)) end
  end)
end)

-- ---------------------------------------------------------------- compass
local NO_MARKERS = {}
local CARDINALS = { { 0, "N" }, { 45, "NW" }, { 90, "W" }, { 135, "SW" }, { 180, "S" }, { 225, "SE" }, { 270, "E" }, { 315, "NE" } }

ui.window("HUD Compass", function()
  if not W.shown("CompassWindow") then return end
  local _, _, _, heading = API.compass.Strips()
  if not heading then return end
  hud("HUD Compass", 760, 22, 400, 44, false, function(x0, y0, x1, y1)
    T.panel(x0, y0, x1, y1, 0.8, T.px(22))
    local cx = (x0 + x1) / 2
    local k = (x1 - x0 - T.px(40)) / 180 -- 180 degrees across the strip
    ui.PushClipRect(x0 + T.px(14), y0, x1 - T.px(14), y1, true)
    for deg = 0, 345, 15 do
      local off = ((heading - deg + 180) % 360) - 180 -- a heading to the left is larger
      local x = cx + off * k
      if deg % 45 ~= 0 then ui.DrawLine(x, y1 - T.px(12), x, y1 - T.px(6), C.ink[1], C.ink[2], C.ink[3], 0.3, 1) end
    end
    T.font(18)
    for _, c in ipairs(CARDINALS) do
      local off = ((heading - c[1] + 180) % 360) - 180
      local x = cx + off * k
      local tw, th = ui.CalcTextSize(c[2])
      T.draw(x - tw / 2, (y0 + y1 - th) / 2, c[2], c[2] == "N" and C.accent or (#c[2] == 1 and C.text or C.dim))
    end
    T.unfont()
    -- the stock compass's marks: expedition, adventure, the /find path's end, the task NPC (hs.CompassMarkers: its
    -- window x, half a pixel a degree from its centre column 49, a mark to the left smaller), moved onto the strip
    -- as upward triangles
    for _, mx in ipairs(API.compass.Markers() or NO_MARKERS) do
      local x = cx + (mx - 49) / 0.5 * k
      T.triangle("up", x, y1 - T.px(9), T.px(6), C.good, 1)
    end
    ui.PopClipRect()
    T.triangle("down", cx, y0 + T.px(5), T.px(5), C.accent, 1)
  end)
end)

-- ---------------------------------------------------------------- minimap
-- The zone map in a circle around the player (hs.DrawMinimap: the map window's lines, group, /find path and compass
-- points), its zone name above and the game clock below. The range and rotation are kept in the pack's settings.
local RANGES = { 150, 300, 600, 1200, 2400 }
local mini = {
  zoom = tonumber(ui.GetSetting("minimap.zoom", "3")) or 3,
  rotate = ui.GetSetting("minimap.rotate", "0") == "1",
}

local function miniZoom(step)
  mini.zoom = math.max(1, math.min(#RANGES, mini.zoom + step))
  ui.SetSetting("minimap.zoom", mini.zoom)
end

local clockH, clockM, clockText -- the clock's text, made again only when the time changes
local function clock()
  local h, m = API.session.GameTime()
  if not h then return nil end
  if h ~= clockH or m ~= clockM then
    local h12 = h % 12
    if h12 == 0 then h12 = 12 end
    clockH, clockM, clockText = h, m, string.format("%d:%02d %s", h12, m, h < 12 and "AM" or "PM")
  end
  return clockText
end

-- A small round button on the ring: returns true when clicked.
local function ringButton(id, cx, cy, r, label)
  local wx, wy = ui.GetWindowPos()
  ui.SetCursorPos(cx - r - wx, cy - r - wy)
  local clicked = ui.InvisibleButton(id, r * 2, r * 2)
  local hov = ui.IsItemHovered()
  ui.DrawCircleFilled(cx, cy, r, C.raised[1], C.raised[2], C.raised[3], 0.95)
  ui.DrawCircle(cx, cy, r, C.edge[1], C.edge[2], C.edge[3], hov and 0.6 or 0.25, T.px(1.5))
  T.font(20)
  local tw, th = ui.CalcTextSize(label)
  T.draw(cx - tw / 2, cy - th / 2 - T.px(1), label, hov and C.accent or C.text)
  T.unfont()
  return clicked
end

ui.window("HUD Minimap", function()
  if not API.session.InGame() then return end
  hud("HUD Minimap", -24, 20, 300, 352, true, function(x0, y0, x1, y1)
    local cx, r = (x0 + x1) / 2, T.px(128)
    local cy = y0 + T.px(44) + r
    -- the zone name
    local zone = API.map.ZoneName() or ""
    if zone ~= "" then
      T.font(19)
      zone = T.fit(zone, x1 - x0 - T.px(24))
      local tw, th = ui.CalcTextSize(zone)
      T.panel(cx - tw / 2 - T.px(14), y0, cx + tw / 2 + T.px(14), y0 + th + T.px(10), 0.85, T.px(12))
      T.draw(cx - tw / 2, y0 + T.px(5), zone, C.text)
      T.unfont()
    end
    -- the disc, the map and the ring
    ui.DrawCircleFilled(cx, cy, r + T.px(5), C.bg[1], C.bg[2], C.bg[3], 0.92)
    ui.DrawCircleFilled(cx, cy, r, C.mapBg[1], C.mapBg[2], C.mapBg[3], C.mapBg[4])
    local wx, wy = ui.GetWindowPos()
    ui.SetCursorPos(cx - r - wx, cy - r - wy)
    ui.InvisibleButton("##minimap", r * 2, r * 2)
    local hovered = ui.IsItemHovered()
    local nx, ny = API.map.DrawMinimap(cx, cy, r, RANGES[mini.zoom], mini.rotate)
    ui.DrawCircle(cx, cy, r, C.edge[1], C.edge[2], C.edge[3], 0.35, T.px(2))
    ui.DrawCircle(cx, cy, r + T.px(4), 0, 0, 0, 0.5, T.px(3))
    -- north on the ring
    if nx then
      local px, py = cx + nx * r, cy + ny * r
      ui.DrawCircleFilled(px, py, T.px(13), C.bg[1], C.bg[2], C.bg[3], 1)
      ui.DrawCircle(px, py, T.px(13), C.accent[1], C.accent[2], C.accent[3], 0.8, T.px(1.5))
      T.font(17)
      local tw, th = ui.CalcTextSize("N")
      T.draw(px - tw / 2, py - th / 2, "N", C.accent)
      T.unfont()
    end
    if hovered then
      ui.SetTooltip(string.format("%s\nClick: map  Wheel: zoom (range %d)\nRight click: %s", zone,
        RANGES[mini.zoom], mini.rotate and "north up" or "rotate with the player"))
      local wheel = ui.GetIO().wheel or 0
      if wheel ~= 0 then miniZoom(wheel > 0 and -1 or 1) end
      if ui.IsMouseClicked(ui.Mouse.Left) then A.toggle("MapViewWnd") end
      if ui.IsMouseClicked(ui.Mouse.Right) then
        mini.rotate = not mini.rotate
        ui.SetSetting("minimap.rotate", mini.rotate)
      end
    end
    -- zoom buttons on the lower right of the ring (as minimaps commonly have), the clock below
    local a1, a2 = math.rad(35), math.rad(60)
    if ringButton("##minizoomin", cx + math.cos(a1) * (r + T.px(2)), cy + math.sin(a1) * (r + T.px(2)), T.px(16), "+") then
      miniZoom(-1)
    end
    if ringButton("##minizoomout", cx + math.cos(a2) * (r + T.px(2)), cy + math.sin(a2) * (r + T.px(2)), T.px(16), "-") then
      miniZoom(1)
    end
    local t = clock()
    if t then
      T.font(18)
      local tw, th = ui.CalcTextSize(t)
      local ty = cy + r + T.px(10)
      T.panel(cx - tw / 2 - T.px(12), ty, cx + tw / 2 + T.px(12), ty + th + T.px(8), 0.85, T.px(10))
      T.draw(cx - tw / 2, ty + T.px(4), t, C.dim)
      T.unfont()
    end
  end)
end)

-- ---------------------------------------------------------------- the menu button (mouse; Start on the pad)
ui.window("HUD Menu Button", function()
  if not API.session.InGame() then return end
  local open = GPSTATE and GPSTATE.menuOpen
  if open then return end
  hud("HUD Menu Button", 24, -24, 210, 52, true, function(x0, y0, x1, y1)
    ui.SetCursorPos(0, 0)
    local clicked = ui.InvisibleButton("##menu", x1 - x0, y1 - y0)
    local hov = ui.IsItemHovered()
    T.panel(x0, y0, x1, y1, hov and 1 or 0.75, T.px(26))
    T.font(18)
    if pad.binding("start") == "menu" then
      local gw = T.glyph(pad, "start", x0 + T.px(14) + T.px(30), (y0 + y1) / 2, T.px(30))
      T.textIn(x0 + T.px(14) + T.px(30) + gw / 2 + T.px(10), y0, x1 - T.px(10), y1, "Menu", C.text, 0)
    else
      T.textIn(x0, y0, x1, y1, "Menu", C.text, 0.5)
    end
    T.unfont()
    if clicked then GPSTATE.menuOpen = true end
  end)
end)
