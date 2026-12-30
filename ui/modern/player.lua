-- Player frame: replaces the game's PlayerWindow. A level badge, the name, and the health, mana and endurance bars
-- (the game's own values: hs.Gauge / hs.Label by EQType), experience and alternate advancement experience (the
-- inventory's gauges 4 and 5) under them, the spell being cast, and while auto attack is on a pulsing red ring with a
-- halo, a red wash over the frame and a red level badge (the pet's health is the Pet window's). The cast bar replaces
-- the game's CastingWindow: the spell's name over a bar that fills as the cast completes (the casting gauge
-- counts the time left down from 1). The frame menu can keep the empty bar visible between casts or show repeating
-- bard songs (Hailstone: RoF2's CastingWindow shows only during the cast itself).
local API = hs.UI
local hud = dofile("lib/hud.lua")
local roles = dofile("lib/role_icons.lua")
local social = dofile("lib/social.lua")
local buffmenu = dofile("lib/buffmenu.lua")
local UF = dofile("lib/unit_frames.lua")
local Cast = dofile("lib/player_cast.lua")
local T = hud.T
local C = T.color
local WINDOW = "PlayerWindow"
local ROLE_COLORS = { C.mana, C.accent, C.endurance }
local CAST_H = 24 -- the cast bar's row (design pixels)
local PARCEL_H = 17
local CUSTOM_PLAYER_CAST_COLOR = UF.Color("#6652ab")
local MANA_READOUT = "player.manaReadout"
local ENDURANCE_READOUT = "player.enduranceReadout"
local MANA_H, ENDURANCE_H, READOUT_H = 9, 6, 16
local READOUT_CHOICES = {
  { "none", "None" }, { "percent", "Percentage" }, { "value", "Value" }, { "both", "Both" },
}
local READOUT_HEIGHT = { percent = READOUT_H, value = READOUT_H, both = READOUT_H }

local function readoutMenu(label, key, mode)
  if ui.BeginMenu(label) then
    for _, choice in ipairs(READOUT_CHOICES) do
      if ui.MenuItem(choice[2], mode == choice[1]) then ui.SetSetting(key, choice[1]) end
    end
    ui.EndMenu()
  end
end

-- The classes' short names, for a multiclass server's list when the full names do not fit (a level title the
-- table does not know shows its first three letters).
local SHORT = {
  Warrior = "WAR", Cleric = "CLR", Paladin = "PAL", Ranger = "RNG", ["Shadow Knight"] = "SHD", Shadowknight = "SHD",
  Druid = "DRU", Monk = "MNK", Bard = "BRD", Rogue = "ROG", Shaman = "SHM", Necromancer = "NEC", Wizard = "WIZ",
  Magician = "MAG", Enchanter = "ENC", Beastlord = "BST", Berserker = "BER",
}
-- A class's short name: the server's where its plugin named the class (API.character.ClassName), else the table's.
local HAS_CLASS_NAMES = API.Supports and API.Supports("character", "ClassName") == true
local function shortName(c)
  if HAS_CLASS_NAMES then
    for id = 1, 16 do
      if API.character.ClassName(id) == c then return API.character.ClassName(id, true) end
    end
  end
  return SHORT[c] or c:sub(1, 3):upper()
end

-- The class label (one class a line on a multiclass server) as a list, its names joined, their short names joined
-- and the hover text; kept while the label reads the same.
local classLabel, classList, shortList, classFull, classShort, classTip = nil, {}, {}, "", "", ""
local function classes()
  local label = API.character.Label(3) or ""
  if label ~= classLabel then
    classLabel = label
    local list = {}
    for line in (label .. "\n"):gmatch("(.-)\n") do
      for raw in line:gmatch("[^/,]+") do
        local part = raw:match("^%s*(.-)%s*$")
        if part ~= "" then list[#list + 1] = part end
      end
    end
    local short = {}
    for i, c in ipairs(list) do short[i] = shortName(c) end
    classList, shortList = list, short
    classFull, classShort = table.concat(list, " / "), table.concat(short, " / ")
    classTip = table.concat(list, "\n")
  end
  return classList, classFull, classShort, classTip
end

local function classLine(x, y, text, align, firstColor)
  local parts = text == classFull and classList or text == classShort and shortList
  if not parts or #parts < 2 then
    T.Text(x, y, text, firstColor, T.font.small, align)
    return
  end
  local width = T.TextSize(text, T.font.small)
  if align == "right" then x = x - width elseif align == "center" then x = x - width / 2 end
  for i, name in ipairs(parts) do
    if i > 1 then x = x + T.Text(x, y, " / ", C.muted, T.font.small) end
    x = x + T.Text(x, y, name, (i == 1 and firstColor) or social.ClassColor(classList[i]), T.font.small)
  end
end

-- The health bar's "hp / max" text, kept while the two labels read the same.
local hpKey, maxHpKey, hpBarText = nil, nil, nil
local function hpText(hp, maxHp)
  if hp ~= hpKey or maxHp ~= maxHpKey then
    hpKey, maxHpKey = hp, maxHp
    hpBarText = (hp and maxHp and hp ~= "") and (T.Thousands(hp) .. " / " .. T.Thousands(maxHp)) or nil
  end
  return hpBarText
end
local PERCENT = {} -- "n%" by n
local function percent(n)
  local t = PERCENT[n]
  if not t then
    t = n .. "%"
    PERCENT[n] = t
  end
  return t
end

local function readoutMode(key)
  local mode = T.Setting(key)
  return READOUT_HEIGHT[mode] and mode or "none"
end

-- "current / max" for a pair of labels, made again only when they change (drawn every frame, as hpText is)
local VALUE_CACHE = {} -- by the current label's id: { current, max, text }
local function resourceValue(currentId, maxId)
  local current, max = API.character.Label(currentId), API.character.Label(maxId)
  local c = VALUE_CACHE[currentId]
  if not c then
    c = {}
    VALUE_CACHE[currentId] = c
  end
  if c[1] ~= current or c[2] ~= max then
    c[1], c[2] = current, max
    c[3] = (current and max and current ~= "" and max ~= "") and (T.Thousands(current) .. " / " .. T.Thousands(max))
      or nil
  end
  return c[3]
end

local function resourceReadout(opts, mode, fraction, currentId, maxId)
  opts.text = (mode == "value" or mode == "both") and resourceValue(currentId, maxId) or nil
  opts.right = (mode == "percent" or mode == "both") and fraction and percent(math.floor(fraction * 100 + 0.5)) or nil
end

-- The combat state (the game's PW_CombatStateAnim: in combat, the combat timer, debuffed, resting, standing) as a pip
-- on the level badge with the game's tooltip, and while the combat timer runs (gauge 29: up to the last 30 s of
-- OP_RestState's downtime) a ring around the badge that empties with it and the time left (label 137) under it.
local STATE = {
  A_PWCSInCombat = "danger", A_PWCSTimer = "endurance", A_PWCSDebuff = "bad", A_PWCSRegen = "good",
  A_PWCSStanding = "muted",
}
local function combatState(cx, cy, r, s, cfg)
  local timer = (not cfg or cfg.showRest ~= false) and API.character.Gauge(29)
  if timer then
    local col = C.endurance
    local n = 48
    local steps = math.floor(n * timer + 0.5)
    local rr = r + 3 * s
    for k = 0, steps - 1 do -- clockwise from the top
      local a0, a1 = -math.pi / 2 + 2 * math.pi * k / n, -math.pi / 2 + 2 * math.pi * (k + 1) / n
      ui.DrawLine(cx + rr * math.cos(a0), cy + rr * math.sin(a0), cx + rr * math.cos(a1), cy + rr * math.sin(a1),
        col[1], col[2], col[3], 0.95, 2.5 * s)
    end
    local left = API.character.Label(137) or ""
    if left ~= "" then T.Text(cx, cy + rr + 1 * s, left, col, T.font.tiny, "center") end
  end
  if cfg and cfg.showCombat == false then return end
  local art = API.windows.ChildArt(WINDOW, "PW_CombatStateAnim", "decal")
  local tok = type(art) == "string" and STATE[art]
  if not tok then return end
  local col = C[tok] or C.muted
  local px, py, pr = cx + r * 0.72, cy + r * 0.72, 5 * s
  ui.DrawCircleFilled(px, py, pr + 1.5 * s, C.inset[1], C.inset[2], C.inset[3], 1)
  ui.DrawCircleFilled(px, py, pr, col[1], col[2], col[3], 1)
  if ui.IsMouseHoveringRect(px - pr, py - pr, px + pr, py + pr) and ui.IsWindowHovered() then
    local tip = API.windows.ChildTooltip(WINDOW, "PW_CombatStateAnim")
    if tip and tip ~= "" then ui.SetTooltip(tip) end
  end
end

-- What this frame's options and body read, set before hud.Window each frame (made once, not every frame).
local frame = { caster = false, showCastBar = false, manaFrac = nil, attack = nil }
local GLOW = { 0, 0, 0, 0 }
local PANEL_OPTS = { glowWidth = 3 }
local NO_TRAIL = { noTrail = true }
local pctXp, pctXpText, pctAa, pctAaText = nil, "", nil, "" -- the XP and AA percentages as last drawn
local HP_BAR = {}
local MANA_BAR, ENDURANCE_BAR = {}, {}
local NAME_COLOR = { 0, 0, 0, 1 }
local EFFECT_MENU = { block = "buff", remove = true }
local EFFECT_ICON = { radius = 4 }
local EFFECT_DOCK = { effects = {} }
local effectMenuSource
local EFFECT_SLOTS = {}
for _, source in ipairs({ { "BuffWindow", 42 }, { "ShortDurationBuffWindow", 20 } }) do
  for i = 0, source[2] - 1 do
    EFFECT_SLOTS[#EFFECT_SLOTS + 1] = { source = source[1], id = "Buff" .. i,
      hit = "##player.effect." .. source[1] .. "." .. i }
  end
end

-- The dock borrows the two stock trays' data and actions. Each icon keeps its source and slot even when two
-- different trays contain the same spell. As with the trays, the menu rechecks that slot before removing it.
local function effectDock(cfg, innerWidth, badgeWidth)
  if not cfg.showAuras or (cfg.showBuffs == false and cfg.showDebuffs == false) then return nil end
  local effects = EFFECT_DOCK.effects
  local count = 0
  for _, b in ipairs(EFFECT_SLOTS) do
    local spell, ms, name, good, fade = API.buffs.Slot(b.source, b.id, nil, nil, nil, b.name)
    b.name = name or ""
    if spell and ((good and cfg.showBuffs ~= false) or (not good and cfg.showDebuffs ~= false)) then
      b.spell, b.ms, b.good, b.fade = spell, ms, good, fade or 1
      count = count + 1
      effects[count] = b
    end
  end
  for i = #effects, count + 1, -1 do effects[i] = nil end
  if count == 0 then return nil end
  local place, icon, gap = cfg.auraPlace or "Below", cfg.auraSize or 22, cfg.auraGap or 3
  local spacing = cfg.barGap or 3
  local side = place == "Left" or place == "Right"
  local room = side and math.min(innerWidth / 3, innerWidth - badgeWidth - spacing - 32) or innerWidth
  -- A dock that cannot fit one icon stays beneath the frame so its bars are still usable at narrow widths.
  if side and room < icon then place, side, room = "Below", false, innerWidth end
  local columns = math.min(cfg.auraColumns or 12, count, math.max(1, math.floor((room + gap) / (icon + gap))))
  EFFECT_DOCK.place, EFFECT_DOCK.side, EFFECT_DOCK.icon, EFFECT_DOCK.gap = place, side, icon, gap
  EFFECT_DOCK.columns, EFFECT_DOCK.spacing = columns, spacing
  EFFECT_DOCK.width = columns * (icon + gap) - gap
  EFFECT_DOCK.height = math.ceil(count / columns) * (icon + gap) - gap
  return EFFECT_DOCK
end

local function drawEffects(cfg, dock, x, y, s)
  local size, step = dock.icon * s, (dock.icon + dock.gap) * s
  for i, b in ipairs(dock.effects) do
    local ix = x + ((i - 1) % dock.columns) * step
    local iy = y + ((i - 1) // dock.columns) * step
    local tex, u0, v0, u1, v1 = API.windows.ChildArt(b.source, b.id, "decal")
    if type(tex) ~= "userdata" then tex = nil end
    EFFECT_ICON.alpha = (0.2 + 0.8 * b.fade) * (cfg.opacity or 100) / 100
    local color = b.good and C.good or C.bad
    T.Icon(ix, iy, size, s, tex, u0, v0, u1, v1, color, EFFECT_ICON)
    T.Hit(b.hit, ix, iy, ix + size, iy + size, false)
    if cfg.showAuraTooltips ~= false and ui.IsItemHovered() then
      ui.SetTooltip(b.name .. "\n" .. T.LongDuration(b.ms) .. "\n" .. buffmenu.Hint(EFFECT_MENU))
    end
    if ui.IsItemClicked(ui.Mouse.Right) and not ui.GetIO().alt then
      effectMenuSource = b.source
      buffmenu.Open(effectMenuSource, b, EFFECT_MENU)
      T.TakeRightClick()
    end
    if cfg.showAuraTimes and b.ms and b.ms >= 0 then
      local second = b.ms // 1000
      if b.timerSecond ~= second then b.timerSecond, b.timerText = second, T.Duration(b.ms) end
      local text = UF.Fit(b, "timer", b.timerText, math.max(1, size - 2 * s), T.font.tiny, s)
      T.Text(ix + size / 2, iy + size - 10 * s, text, C.text, T.font.tiny, "center")
    end
  end
end

local vitalsHealth = { id = "health", tint = C.hp }
local vitalsMana = { id = "mana", tint = C.mana }
local vitalsEndurance = { id = "endurance", tint = C.endurance }
local casterBars = { vitalsHealth, vitalsMana, vitalsEndurance }
local meleeBars = { vitalsHealth, vitalsEndurance }
local vitalsReadouts = {}

local function updateVitals(entry, fraction, current, maximum)
  entry.fraction, entry.current, entry.maximum = fraction, tonumber((API.character.Label(current))),
    tonumber((API.character.Label(maximum)))
end

local function customVitals(cfg)
  local header = cfg.showHeader ~= false
  frame.roleMask = header and cfg.showRoles ~= false and roles.Mask(WINDOW) or 0
  local badge = header and cfg.showLevel ~= false
  local left = badge and 52 or 0
  updateVitals(vitalsHealth, frame.hpFrac, 17, 18)
  if frame.caster then updateVitals(vitalsMana, frame.manaFrac, 124, 125) end
  updateVitals(vitalsEndurance, frame.enduranceFrac, 126, 127)
  local bars = frame.caster and casterBars or meleeBars
  local readouts, count = vitalsReadouts, 0
  for _, bar in ipairs(bars) do
    local text = UF.HeaderText(cfg, bar)
    if text then count = count + 1; readouts[count] = text end
  end
  for i = #readouts, count + 1, -1 do readouts[i] = nil end
  local first, second, third = readouts[1], readouts[2], readouts[3]
  if first ~= frame.readout1 or second ~= frame.readout2 or third ~= frame.readout3 then
    frame.readout1, frame.readout2, frame.readout3 = first, second, third
    frame.headerText = table.concat(readouts, "  ·  ")
  end
  frame.headerText = frame.headerText or ""
  local innerWidth = cfg.width - 2 * cfg.padding
  frame.effectDock = effectDock(cfg, innerWidth, left)
  local dock = frame.effectDock
  local dockWidth = dock and dock.side and dock.width + dock.spacing or 0
  frame.vitals = UF.LiveLayout(cfg, bars, math.max(1, innerWidth - left - dockWidth), frame.vitals)
  frame.health = frame.vitals.rects.health
  frame.healthFraction = bars[1].fraction
  local nameRow = header and (UF.NameText(cfg, true, frame.health) or frame.roleMask ~= 0 or frame.headerText ~= "")
  local classRow = header and cfg.showClass and UF.HeaderStatus(cfg, true, frame.health)
  frame.badge, frame.nameRow, frame.classRow = badge, nameRow, classRow
  frame.headerHeight = (nameRow and 17 or 0) + (classRow and 14 or 0)
  frame.contentHeight = math.max(badge and 48 or 0, frame.headerHeight + frame.vitals.height)
end

local prepareBody
local OPTS = {
  managed = "Player",
  bodyOnlySize = true,
  size = function()
    prepareBody()
    local cfg = frame.custom
    local parcelRow = frame.parcelLabel and PARCEL_H or 0
    if cfg then
      local xp = cfg.showXp ~= false or cfg.showAA ~= false
      local h = frame.contentHeight + (xp and 25 or 0) + (frame.showCastBar and frame.castRow or 0) + parcelRow
      local dock = frame.effectDock
      if dock then h = dock.side and math.max(h, dock.height) or h + dock.height + dock.spacing end
      return cfg.width, 2 * cfg.padding + h
    end
    local manaRow = frame.caster and frame.manaHeight + 3 or 0
    return 300, 104 - ENDURANCE_H + frame.enduranceHeight + manaRow + (frame.showCastBar and frame.castRow or 0) + parcelRow
  end,
  panelOpts = PANEL_OPTS,
  menu = function()
    prepareBody()
    readoutMenu("Mana readout", MANA_READOUT, frame.manaReadout)
    readoutMenu("Endurance readout", ENDURANCE_READOUT, frame.enduranceReadout)
    if ui.MenuItem("Unit Frame Manager") then UF.Open("Player") end
    if ui.MenuItem("Cast Frame Settings") then UF.Open("Cast", "cast", "Visibility") end
  end,
}

local customUnit, customPanel = {}, {}
local vitalsHitIds = { health = "##unitframe.player.health", mana = "##unitframe.player.mana",
  endurance = "##unitframe.player.endurance" }

local function hitCustomVitals(cfg, id, bx, by, s, caption, current, maximum)
  local rect = frame.vitals.rects[id]
  if not rect then return end
  local x0, y0 = bx + rect.x * s, by + rect.y * s
  local x1, y1 = x0 + rect.w * s, y0 + rect.h * s
  local health = id == "health"
  local pressed = T.Hit(vitalsHitIds[id], x0, y0, x1, y1, health)
  local dragged = health and hud.DragItem()
  if pressed and health and not dragged and not ui.GetIO().alt then API.windows.ClickChild(WINDOW, "PlayerHP", "left") end
  if cfg.tooltip ~= false and caption and ui.IsItemHovered() then
    local value = resourceValue(current, maximum)
    if value then ui.SetTooltip(caption .. value) end
  end
end

local function drawCustomVitals(cfg, x, y, s, pad, name, classStatus)
  local bx = x + pad + (frame.badge and 52 * s or 0)
  local by = y + pad + frame.headerHeight * s
  customUnit.name = cfg.showHeader ~= false and cfg.showName ~= false and name or nil
  customUnit.status = cfg.showHeader and cfg.showClass and classStatus or nil
  UF.Draw(cfg, frame.vitals, bx, by, s, "player", customUnit)
  -- Register the health anchor first so the insets can own their hover targets.
  hitCustomVitals(cfg, "health", bx, by, s)
  hitCustomVitals(cfg, "mana", bx, by, s, "Mana ", 124, 125)
  hitCustomVitals(cfg, "endurance", bx, by, s, "Endurance ", 126, 127)
  return y + pad + (frame.contentHeight + 6) * s
end

local function body(x, y, w, h, s)
  prepareBody()
  local cfg = frame.custom
  local caster = frame.caster
  local pad = (cfg and cfg.padding or 10) * s
  local attack = frame.attack
  if cfg then
    local own = API.character.Name()
    local selected = cfg.selection and own and own ~= "" and API.character.Label(28) == own
    customPanel.highlight = (selected and cfg.selectionColor) or UF.LowAlert(cfg, frame.healthFraction) or PANEL_OPTS.glow
    UF.Panel(cfg, x, y, w, h, s, customPanel)
  end
  if attack then -- auto attack: a red wash over the frame, under its contents
    local d = C.danger
    ui.DrawRectFilled(x, y, x + w, y + h, d[1], d[2], d[3], 0.06 + 0.12 * attack, 7 * s)
  end
  local dock = cfg and frame.effectDock
  local effectsX, effectsY = x + pad, y + pad
  if dock then
    if dock.side then
      local inset = (dock.width + dock.spacing) * s
      if dock.place == "Left" then x = x + inset
      else effectsX = x + w - pad - dock.width * s end
      w = w - inset
    else
      local inset = (dock.height + dock.spacing) * s
      if dock.place == "Above" then y = y + inset
      else effectsY = y + h - pad - dock.height * s end
      h = h - inset
    end
  end
  -- the level badge (its ring red while auto attack is on)
  local r = 21 * s
  local cx, cy = x + pad + r, y + pad + r
  local level = API.character.Label(2) or ""
  if not cfg or frame.badge then
    local ring = attack and C.danger or C.accent
    ui.DrawCircleFilled(cx, cy, r, C.inset[1], C.inset[2], C.inset[3], 0.9)
    ui.DrawCircle(cx, cy, r, ring[1], ring[2], ring[3], attack and 1 or 0.85, (attack and 3 or 2) * s)
    local _, lh = T.TextSize(level, T.font.large)
    T.Text(cx, cy - lh / 2, level, C.text, T.font.large, "center")
    if not cfg or cfg.showStatus ~= false then combatState(cx, cy, r, s, cfg) end
  end

  local bx0, bx1 = cfg and not frame.badge and x + pad or cx + r + 10 * s, x + w - pad
  local hpFrac, hpLabel = frame.hpFrac, frame.hpLabel
  local name = (hpLabel or API.character.Name() or ""):match("^[^\n]*")
  local nameColor = C.text
  do
    local _, nr, ng, nb = API.character.Label(1) -- green for a group leader
    if nr then
      NAME_COLOR[1], NAME_COLOR[2], NAME_COLOR[3] = nr, ng, nb
      nameColor = NAME_COLOR
    end
  end
  local nameFont = cfg and (cfg.textSize == "Small" and T.font.small or T.font.normal) or T.font.normal
  local _, nameH = T.TextSize("Ag", nameFont)
  local mask = frame.roleMask
  local iconSize, iconGap = 16 * s, 3 * s
  local iconW = roles.Width(mask, iconSize, iconGap)
  local list, full, short, tip = classes()
  local classColor = list[1] and social.ClassColor(list[1]) or C.muted
  if cfg then
    customUnit.classColor = classColor
    nameColor = UF.NameColor(cfg, customUnit) or nameColor
  end
  local headerText, headerW = "", 0
  if cfg and frame.nameRow and frame.headerText ~= "" then
    headerText = T.Fit(frame.headerText, (bx1 - bx0) * 0.56, T.font.small)
    headerW = T.TextSize(headerText, T.font.small) + 5 * s
  end
  local nameRoom = bx1 - bx0 - headerW - (iconW > 0 and iconW + 5 * s or 0)
  local fittedName = (not cfg or UF.NameText(cfg, name, frame.health))
    and T.Fit(name, nameRoom, nameFont) or ""
  local nameW = T.TextSize(fittedName, nameFont)
  local nameY = y + pad - 2 * s
  if not cfg or frame.nameRow then
    local tx, align = bx0, "left"
    if cfg and fittedName ~= "" then tx, align = UF.TextAnchor(cfg.nameAnchor, bx0, math.max(1, nameRoom)) end
    T.Text(tx, nameY, fittedName, nameColor, nameFont, align)
    local nameRight = align == "right" and tx or (align == "center" and tx + nameW / 2 or tx + nameW)
    roles.Draw(mask, nameRight + 5 * s, nameY + (nameH - iconSize) / 2, iconSize, iconGap, ROLE_COLORS)
    if headerText ~= "" then T.Text(bx1, nameY, headerText, cfg.textColor, T.font.small, "right") end
  end
  -- a right click on the name: the group role menu (in a group); solo, or with Alt, the frame's own menu as anywhere
  -- else on the frame (the click is taken only when the role menu opened)
  if (not cfg or frame.nameRow) and ui.IsWindowHovered() and ui.IsMouseHoveringRect(bx0, nameY, bx1, nameY + nameH)
      and not ui.GetIO().alt and ui.IsMouseClicked(ui.Mouse.Right) then
    if API.windows.ClickChild(WINDOW, "PlayerHP", "right") then T.TakeRightClick() end
  end
  -- the classes on their own line: the full names when they fit, else the short ones, the full list on hover
  local text = full
  if T.TextSize(full, T.font.small) > bx1 - bx0 then
    text = T.Fit(short, bx1 - bx0, T.font.small)
  end
  local cy0 = y + pad + (((not cfg or frame.nameRow) and nameH) or 0) - 3 * s
  local _, ch = T.TextSize("Ag", T.font.small)
  if not cfg or frame.classRow then
    local tx, align = bx0, "left"
    if cfg then tx, align = UF.TextAnchor(cfg.statusAnchor, bx0, bx1 - bx0) end
    classLine(tx, cy0, text, align, classColor)
    if (not cfg or cfg.tooltip ~= false) and #list > 0 and ui.IsMouseHoveringRect(bx0, cy0, bx1, cy0 + ch)
        and ui.IsWindowHovered() then ui.SetTooltip(tip) end
  end

  local by
  if cfg then
    by = drawCustomVitals(cfg, x, y, s, pad, name, full)
  else
    by = cy0 + ch + 3 * s
    local hp, maxHp = frame.hp, frame.maxHp
    local pct = math.floor((hpFrac or 0) * 100 + 0.5)
    local hpColor = (hpFrac or 1) < 0.25 and C.hpLow or C.hp
    HP_BAR.text, HP_BAR.right, HP_BAR.font = hpText(hp, maxHp), percent(pct), T.font.small
    T.Bar("player.hp", bx0, by, bx1, by + 16 * s, s, hpFrac, hpColor, HP_BAR)
    if T.Hit("##hp", bx0, by, bx1, by + 16 * s) then API.windows.ClickChild(WINDOW, "PlayerHP", "left") end -- target yourself
    by = by + 19 * s
    if caster then
      local mf = frame.manaFrac -- (hs.Gauge(2), read once this frame)
      local bottom = by + frame.manaHeight * s
      resourceReadout(MANA_BAR, frame.manaReadout, mf, 124, 125)
      T.Bar("player.mana", bx0, by, bx1, bottom, s, mf, C.mana, MANA_BAR)
      T.Hit("##mana", bx0, by, bx1, bottom)
      if ui.IsItemHovered() then
        local value = MANA_BAR.text or resourceValue(124, 125)
        if value then ui.SetTooltip("Mana " .. value) end
      end
      by = bottom + 3 * s
    end
    local ef = frame.enduranceFrac
    local bottom = by + frame.enduranceHeight * s
    resourceReadout(ENDURANCE_BAR, frame.enduranceReadout, ef, 126, 127)
    T.Bar("player.end", bx0, by, bx1, bottom, s, ef, C.endurance, ENDURANCE_BAR)
    T.Hit("##end", bx0, by - 1 * s, bx1, bottom + s)
    if ui.IsItemHovered() then
      local value = ENDURANCE_BAR.text or resourceValue(126, 127)
      if value then ui.SetTooltip("Endurance " .. value) end
    end
    by = bottom + 6 * s
  end
  -- Experience and AA experience, across the frame (their percentages made again only when the gauges move).
  local showXP, showAA = not cfg or cfg.showXp ~= false, not cfg or cfg.showAA ~= false
  if showXP or showAA then
    local xp, aa = frame.xp, frame.aa
    local x0, x1 = x + pad, x + w - pad
    local split = x0 + (x1 - x0) * 0.64
    local xpRight, aaLeft = showAA and split - 6 * s or x1, showXP and split + 6 * s or x0
    local _, th = T.TextSize("Ag", T.font.tiny)
    local yb = by + th + 2 * s
    local banked = API.character.Label(71) or "0" -- unspent AA points
    if showXP then
      T.Text(x0, by, "XP", C.muted, T.font.tiny)
      if xp ~= pctXp then pctXp, pctXpText = xp, string.format("%.1f%%", xp * 100) end
      T.Text(xpRight, by, pctXpText, C.text, T.font.tiny, "right")
      T.Bar("player.xp", x0, yb, xpRight, yb + 5 * s, s, xp, C.xp, NO_TRAIL)
      for k = 1, 9 do -- a tick every tenth
        local tx = x0 + (xpRight - x0) * k / 10
        ui.DrawLine(tx, yb + 1, tx, yb + 5 * s - 1, 0, 0, 0, 0.5, 1)
      end
    end
    if showAA then
      T.Text(aaLeft, by, "AA", C.muted, T.font.tiny)
      local aw = T.TextSize("AA ", T.font.tiny)
      T.Text(aaLeft + aw, by, banked, C.aa, T.font.tiny)
      if aa ~= pctAa then pctAa, pctAaText = aa, string.format("%.1f%%", aa * 100) end
      T.Text(x1, by, pctAaText, C.text, T.font.tiny, "right")
      T.Bar("player.aa", aaLeft, yb, x1, yb + 5 * s, s, aa, C.aa, NO_TRAIL)
    end
    T.Hit("##xp", x0, by, x1, yb + 6 * s)
    if (not cfg or cfg.tooltip ~= false) and ui.IsItemHovered() then
      ui.BeginTooltip()
      ui.Text("Level " .. level)
      if showXP then ui.TextColored(C.xp[1], C.xp[2], C.xp[3], 1, string.format("Experience  %.2f%%", xp * 100)) end
      if showAA then
        ui.TextColored(C.aa[1], C.aa[2], C.aa[3], 1, string.format("AA experience  %.2f%%  (%s unspent)", aa * 100, banked))
      end
      ui.EndTooltip()
    end
  end
  local bottom = y + h - pad
  if frame.parcelLabel then
    bottom = bottom - PARCEL_H * s
    local animation = frame.parcelWarning and "A_ParcelsOverLimitIcon" or "A_ParcelsIcon"
    local tex, u0, v0, u1, v1, aw, ah = API.assets.Animation(animation)
    if type(tex) == "userdata" then
      local scale = s * math.min(28 / aw, 15 / ah)
      local x0, x1, y1 = x + pad, x + pad + aw * scale, bottom + ah * scale
      ui.DrawImage(tex, x0, bottom, x1, y1, u0, v0, u1, v1, 1, 1, 1, 1)
      if (not cfg or cfg.tooltip ~= false) and ui.IsWindowHovered() and ui.IsMouseHoveringRect(x0, bottom, x1, y1) then
        ui.SetTooltip(frame.parcelLabel)
      end
    else
      T.Text(x + pad, bottom, frame.parcelLabel, frame.parcelWarning and C.danger or C.accent, T.font.small)
    end
  end
  if frame.castLayout then
    local castCfg, layout = frame.castCfg, frame.castLayout
    local inset = castCfg.padding * s
    local height = (layout.height + 2 * castCfg.padding) * s
    local cx, cy = x + pad, bottom - height
    UF.Panel(castCfg, cx, cy, layout.width * s + 2 * inset, height, s)
    Cast.Draw(castCfg, layout, cx + inset, cy + inset, s, "cast.player")
  elseif frame.showCastBar then
    local x0, x1 = x + pad, x + w - pad
    local cy = bottom - (frame.castRow - 2) * s
    local _, th = T.TextSize("Ag", T.font.tiny)
    local cast = frame.cast
    local pulse = frame.castCfg.showPulsingSongs and cast.pulsing
    local done, text, textRight = nil, nil, x1
    if pulse then
      done, text = 1, pulse
      local status = "Pulsing"
      local statusWidth = T.TextSize(status, T.font.tiny)
      T.Text(x1, cy, status, cfg and C.muted or C.text, T.font.tiny, "right")
      textRight = x1 - statusWidth - (cfg and 5 or 8) * s
    elseif cast.casting then
      done, text = cast.fraction, cast.name
    end
    if text then T.Text(x0, cy, T.Fit(text, textRight - x0, T.font.tiny), C.text, T.font.tiny) end
    T.Bar("player.cast", x0, cy + th + 2 * s, x1, cy + th + (2 + frame.castHeight) * s, s, done,
      cfg and CUSTOM_PLAYER_CAST_COLOR or C.cast, NO_TRAIL)
  end
  if dock then drawEffects(cfg, dock, effectsX, effectsY, s) end
  if cfg and cfg.showAuras and effectMenuSource then buffmenu.Draw(effectMenuSource) end
end

local bodyReady = false
prepareBody = function()
  if bodyReady then return end
  bodyReady = true
  local cfg = frame.custom
  local manaFrac, _, manaRaw = API.character.Gauge(2)
  frame.caster, frame.manaFrac = manaRaw ~= -1, manaFrac
  frame.parcelWarning = API.windows.ChildShown(WINDOW, "PW_ParcelsOverLimitIcon") == true
  local parcelIcon = frame.parcelWarning and "PW_ParcelsOverLimitIcon" or "PW_ParcelsIcon"
  local showParcel = frame.parcelWarning or API.windows.ChildShown(WINDOW, parcelIcon) == true
  frame.parcelLabel = showParcel and API.windows.ChildTooltip(WINDOW, parcelIcon) or nil
  frame.manaReadout, frame.enduranceReadout = readoutMode(MANA_READOUT), readoutMode(ENDURANCE_READOUT)
  frame.manaHeight = READOUT_HEIGHT[frame.manaReadout] or MANA_H
  frame.enduranceHeight = READOUT_HEIGHT[frame.enduranceReadout] or ENDURANCE_H
  frame.hpFrac, frame.hpLabel = API.character.Gauge(1, true)
  frame.enduranceFrac = API.character.Gauge(3)
  frame.xp = (not cfg or cfg.showXp ~= false) and (API.character.Gauge(4) or 0)
  frame.aa = (not cfg or cfg.showAA ~= false) and (API.character.Gauge(5) or 0)
  if cfg then
    customVitals(cfg)
    frame.hp, frame.maxHp = vitalsHealth.current, vitalsHealth.maximum
  else
    frame.hp, frame.maxHp = API.character.Label(17), API.character.Label(18)
    frame.roleMask = roles.Mask(WINDOW)
  end
  local castCfg, styledCast = UF.Get("Cast", true)
  local cast = Cast.State()
  frame.cast, frame.castCfg = cast, castCfg
  frame.castLayout = nil
  frame.showCastBar = castCfg.dockMode == "Attached" and Cast.Shown(castCfg, cast, styledCast and hud.Unlocked())
  if styledCast and frame.showCastBar then
    local width = cfg and cfg.width - 2 * cfg.padding or 280
    local dock = cfg and frame.effectDock
    if dock and dock.side then width = width - dock.width - dock.spacing end
    -- An attached Cast uses its configured width up to the Player frame's available width.
    frame.castLayout = Cast.Layout(castCfg, cast, math.min(width, castCfg.width) - 2 * castCfg.padding,
      frame.retainedCastLayout)
    frame.retainedCastLayout = frame.castLayout
    frame.castRow = frame.castLayout.height + 2 * castCfg.padding + 4
  else
    -- Keep the built-in row's appearance for visibility-only changes.
    frame.castHeight = cfg and 17 or 7
    frame.castRow = CAST_H + frame.castHeight - 7
  end
  if OPTS.fadeValues then
    UF.Watch(OPTS, frame.hp, frame.maxHp, frame.hpFrac, frame.caster and frame.manaFrac, frame.enduranceFrac,
      frame.xp, frame.aa, frame.roleMask, frame.attack ~= nil, frame.parcelLabel,
      frame.showCastBar and cast.casting, frame.showCastBar and cast.name,
      frame.showCastBar and castCfg.showPulsingSongs and cast.pulsing)
    local effects = cfg and frame.effectDock and frame.effectDock.effects
    UF.WatchEffects(OPTS, effects, effects and #effects or 0)
  end
end

ui.window("Player", function()
  if not API.session.InGame() then return end
  local cfg = UF.HudConfig(OPTS)
  frame.custom = cfg
  bodyReady = false
  OPTS.panel = not cfg
  OPTS.inputs = not cfg or not cfg.clickThrough
  if cfg and not UF.Allowed(cfg) and not hud.Unlocked() then API.windows.Shown(WINDOW); return end
  -- The frame border consumes the attack glow even when another UI owns the body.
  local attacking = (not cfg or cfg.showAutoAttack ~= false) and API.windows.ChildShown(WINDOW, "A_AttackIndicatorAnimTop") == true
  local glow, attack = nil, nil
  if attacking then
    attack = math.abs(math.sin(ui.GetTime() * 4))
    GLOW[1], GLOW[2], GLOW[3], GLOW[4] = C.danger[1], C.danger[2], C.danger[3], 0.55 + 0.45 * attack
    glow = GLOW
  end
  PANEL_OPTS.glow, frame.attack = glow, attack
  hud.Window(WINDOW, "Player", OPTS, body)
end)
