-- Target frame: replaces the game's TargetWindow. The target's name in its con colour, its health, its target (the
-- target of target, when the server sends it), the aggro meter (the AggroMeterWnd's values: our share of the
-- target's hate, gauge 149 / label 305, and the most hated besides us, labels 303 / 307; aggro.lua keeps the stock
-- window from showing) and its buffs under the frame, each with the buff's menu on a right click (lib/buffmenu.lua:
-- Spell Info) or Spell Info alone on an Alt + left click. Hidden while nothing is targeted.
local API = hs.UI
local hud = dofile("lib/hud.lua")
local buffmenu = dofile("lib/buffmenu.lua")
local UF = dofile("lib/unit_frames.lua")
local Assist = dofile("lib/assist_indicator.lua")
local cues = dofile("lib/target_cues.lua")
local T = hud.T
local C = T.color
local WINDOW = "TargetWindow"
local MAX_BUFFS = 85

-- The con colour the game tints the target box with (nil: the target does not con, yourself or a corpse).
local targetTint = { 0, 0, 0, 1 }
local function conColor()
  if API.windows.ChildShown(WINDOW, "A_TargetBoxStaticAnimTop") ~= true then return nil end
  local r, g, b = API.windows.ChildColor(WINDOW, "A_TargetBoxStaticAnimTop", "decal")
  if not r then r, g, b = API.windows.ChildColor(WINDOW, "A_TargetBoxStaticAnimTop") end
  if r then targetTint[1], targetTint[2], targetTint[3] = r, g, b; return targetTint end
  return nil
end

-- The target's buffs (a record each, kept from frame to frame), n of them; ids and hit ids built once.
local IDS, HITS = {}, {}
for i = 0, MAX_BUFFS - 1 do
  IDS[i + 1] = "Buff" .. i
  HITS[i + 1] = "##tbBuff" .. i
end
local buffs, nBuffs = {}, 0

local function targetBuffs()
  nBuffs = 0
  for i = 1, MAX_BUFFS do
    local b = buffs[nBuffs + 1]
    local spell, ms, name, good = API.buffs.Slot(WINDOW, IDS[i], nil, nil, nil, b and b.name)
    if spell then
      nBuffs = nBuffs + 1
      if not b then
        b = {}
        buffs[nBuffs] = b
      end
      b.id, b.hit, b.spell, b.ms, b.name, b.good = IDS[i], HITS[i], spell, ms, name, good
      -- the time left on it (T.Duration), formatted again only when what it shows changes
      local key = (not ms or ms < 0 or ms >= 100 * 3600000) and -1 or math.floor(ms / 1000)
      if b.durKey ~= key then b.durKey, b.duration = key, T.Duration(ms) end
    end
  end
end

local ICON, GAP, PER_ROW = 22, 3, 12

-- What the frame shows this frame, read once it is known to show (hideWhen and size: hud.Window calls them first).
local name, nameFrame, frame = "", -1, -1
local hp, hpRaw, tot, totText, totRaw, hasTot, aggro, aggroOn, top, rows
local config, custom, geometry, assistName, strip

-- A name can be shared by several actors. Keep the health trail only for this selection.
local lastTarget, meterMatches
local function readName()
  local f = ui.MemoFrame()
  if f == nameFrame then return end
  nameFrame = f
  name = API.character.Label(28) or ""
  local token
  token, meterMatches = API.session.TargetIdentity()
  if token ~= lastTarget then
    lastTarget = token
    T.BarReset("target.hp")
    if UF.Reset then UF.Reset("target") end
  end
end
local function read()
  local f = ui.MemoFrame()
  if f == frame then return end
  frame = f
  readName()
  -- Size the frame by the setting, never by the current mismatch. A server update must not move a click.
  strip = config.showAssistMismatch and Assist.height or 0
  assistName = name ~= "" and config.showAssistMismatch
    and API.character.AssistMismatch(config.assistSource, assistName) or nil
  if name ~= "" then targetBuffs() else nBuffs = 0 end
  local _
  hp, _, hpRaw = API.character.Gauge(6)
  tot, totText, totRaw = API.character.Gauge(27, true)
  hasTot = totRaw ~= nil and totRaw ~= -1 and totText and totText ~= ""
  rows = math.ceil(nBuffs / PER_ROW)
  -- the aggro meter, while it is on this target (the server sends it for the player's target or the locked one)
  local a, _, aggroRaw = API.character.Gauge(149)
  aggro = a
  aggroOn = name ~= "" and aggroRaw ~= nil and aggroRaw ~= -1 and meterMatches
  top = (64 + (hasTot and 20 or 0) + (aggroOn and 32 or 0))
end

local geometryState = { effects = {}, captions = {} }
local targetHP = { id = "health", tint = C.hp }
local targetOfTargetHP = { id = "totHealth", tint = C.hp }
local targetAggro = { id = "aggro", label = "Aggro" }
local targetBars = { targetHP }

local function customGeometry(cfg)
  local g = geometryState
  local frac, raw = hp, hpRaw
  local dead = raw == -3
  local bars, count = targetBars, 1
  targetHP.fraction, targetHP.value = dead and 0 or frac, dead and "Corpse" or nil
  if hasTot and cfg.showTot ~= false then
    targetOfTargetHP.fraction, targetOfTargetHP.label = tot, totText
    count = count + 1
    bars[count] = targetOfTargetHP
  end
  local mine, other, otherPct
  if aggroOn and cfg.showAggro ~= false then
    mine = tonumber((API.character.Label(305))) or math.floor((aggro or 0) * 100 + 0.5)
    local col = mine >= 100 and C.danger or (mine > 75 and C.endurance or C.pet)
    targetAggro.fraction, targetAggro.tint = math.min(1, mine / 100), col
    if targetAggro.percent ~= mine then targetAggro.percent, targetAggro.value = mine, "Aggro " .. mine .. "%" end
    count = count + 1
    bars[count] = targetAggro
    other, otherPct = API.character.Label(303) or "", API.character.Label(307) or ""
  end

  for i = #bars, count + 1, -1 do bars[i] = nil end
  local effects, effectCount = g.effects, 0
  if cfg.showAuras ~= false then
    for i = 1, nBuffs do
      local b = buffs[i]
      if (b.good and cfg.showBuffs ~= false) or (not b.good and cfg.showDebuffs ~= false) then
        effectCount = effectCount + 1
        effects[effectCount] = b
      end
    end
  end
  for i = #effects, effectCount + 1, -1 do effects[i] = nil end
  local place = cfg.auraPlace or "Below"
  local side = place == "Left" or place == "Right"
  local gap = cfg.auraGap or GAP
  local innerWidth = math.max(1, cfg.width - 2 * cfg.padding)
  local icon = math.min(cfg.auraSize or ICON, side and math.max(1, innerWidth / 3) or innerWidth)
  local maxColumns = math.max(1, math.floor(((side and innerWidth / 3 or innerWidth) + gap) / (icon + gap)))
  local columns = math.max(1, math.min(cfg.auraColumns or PER_ROW, maxColumns, #effects))
  local auraWidth = #effects > 0 and (columns * (icon + gap) - gap) or 0
  local auraHeight = #effects > 0 and (math.ceil(#effects / columns) * (icon + gap) - gap) or 0
  local auraGap = #effects > 0 and (cfg.barGap or 3) or 0
  local barsWidth = math.max(1, innerWidth - (side and auraWidth + auraGap or 0))
  local vitals = UF.LiveLayout(cfg, bars, barsWidth, g.vitals)
  local totLine = vitals.rects.totHealth and totText and totText ~= "" and cfg.showTotName ~= false
  local topLine = vitals.rects.aggro and other and other ~= "" and cfg.showAggroTop ~= false
  local captions, captionCount = g.captions, 0
  local status = dead and "Corpse" or nil
  local headerStatus = UF.HeaderStatus(cfg, status, vitals.rects.health)
  if headerStatus then captionCount, captions[1] = 1, headerStatus end
  for _, bar in ipairs(bars) do
    local text = not (dead and bar.id == "health") and UF.HeaderText(cfg, bar)
    if text then captionCount = captionCount + 1; captions[captionCount] = text end
  end
  for i = #captions, captionCount + 1, -1 do captions[i] = nil end
  local a, b, c, d = captions[1], captions[2], captions[3], captions[4]
  if a ~= g.caption1 or b ~= g.caption2 or c ~= g.caption3 or d ~= g.caption4 then
    g.caption1, g.caption2, g.caption3, g.caption4 = a, b, c, d
    g.headerText = table.concat(captions, "  ·  ")
  end
  local headerText = g.headerText or ""
  local header = cfg.showHeader ~= false and (UF.NameText(cfg, true, vitals.rects.health) or cfg.showCon ~= false
    or headerText ~= "")
  local headerHeight = header and 24 or 0
  local detailsHeight = (totLine and 16 or 0) + (topLine and 16 or 0)
  local frameHeight = vitals.height + detailsHeight
  if side then
    frameHeight = math.max(frameHeight, auraHeight)
  else
    frameHeight = frameHeight + auraHeight + auraGap
  end
  g.vitals, g.mine, g.other, g.otherPct, g.topLine, g.totLine = vitals, mine, other, otherPct, topLine, totLine
  g.detailsHeight, g.headerText, g.status, g.health = detailsHeight, headerText, status, raw and raw >= 0 and frac or nil
  g.barsWidth, g.height = barsWidth, math.max(32, 2 * cfg.padding + headerHeight + frameHeight)
  g.auraPlace, g.auraSize, g.auraColumns, g.auraGap = place, icon, columns, gap
  g.auraWidth, g.auraHeight, g.auraSpacing, g.headerHeight = auraWidth, auraHeight, auraGap, headerHeight
  return g
end

local opts
opts = {
  managed = "Target",
  bodyOnlySize = true,
  blankTop = function() return assistName and 0 or strip end,
  size = function()
    read()
    if custom then geometry = customGeometry(custom) end
    if opts.fadeValues then
      local showTot = hasTot and (not custom or custom.showTot ~= false)
      local showAggro = aggroOn and (not custom or custom.showAggro ~= false)
      UF.Watch(opts, lastTarget, name, hpRaw, assistName, showTot and totText, showTot and tot, showAggro and aggro)
      if custom then UF.WatchEffects(opts, geometry.effects, #geometry.effects)
      else UF.WatchEffects(opts, buffs, nBuffs) end
    end
    if custom then return custom.width, geometry.height + strip end
    return 300, top + strip + (rows > 0 and (rows * (ICON + GAP) + 6) or 0)
  end,
  hideWhen = function()
    readName()
    return name == "" and (not custom or custom.hideNoTarget ~= false)
  end,
  panel = false,
  menu = function()
    if ui.MenuItem("Unit Frame Manager") then UF.Open("Target") end
  end,
}

-- the drawing calls' options and colours, made once and filled each frame (the calls read them and keep nothing)
local GLOW = { 0, 0, 0, 0.55 }
local PANEL_OPTS = { glow = nil }
local HP_BAR, TOT_BAR = { center = nil, font = nil }, { right = nil, font = nil }
local NO_TRAIL = { noTrail = true }
local BUFF_ICON = { radius = 4 }

local function drawBuff(b, ix, yy, icon, s, cfg)
  local tex, u0, v0, u1, v1 = API.windows.ChildArt(WINDOW, b.id, "decal")
  if type(tex) ~= "userdata" then tex = nil end
  T.Icon(ix, yy, icon * s, s, tex, u0, v0, u1, v1, b.good and C.good or C.bad, BUFF_ICON)
  T.Hit(b.hit, ix, yy, ix + icon * s, yy + icon * s, false)
  if (not cfg or cfg.showAuraTooltips ~= false) and ui.IsItemHovered() then
    ui.SetTooltip(b.name .. "\n" .. T.LongDuration(b.ms) .. "\n" .. buffmenu.Hint())
  end
  if ui.IsItemClicked(ui.Mouse.Left) and ui.GetIO().alt then
    buffmenu.Inspect(b)
  elseif ui.IsItemClicked(ui.Mouse.Right) and not ui.GetIO().alt then
    buffmenu.Open(WINDOW, b)
    T.TakeRightClick()
  end
  if (not cfg or cfg.showAuraTimes ~= false) and b.ms and b.ms >= 0 and b.ms < 60000 then
    T.Text(ix + icon * s / 2, yy + icon * s - 9 * s, b.duration, C.text, T.font.tiny, "center")
  end
end

local customUnit, customPanel = {}, {}
local hits = {
  health = { id = "##unitframe.target.health", window = WINDOW, child = "TargetHP" },
  totHealth = { id = "##unitframe.target.totHealth", window = "TargetOfTargetWindow", child = "TargetOfTarget_HP" },
  aggro = { id = "##unitframe.target.aggro" },
}

local function hitCustomBar(cfg, id, bx, by, s, tooltip)
  local g, hit = geometry, hits[id]
  local rect = g.vitals.rects[id]
  if not rect then return end
  local x0, y0 = bx + rect.x * s, by + rect.y * s
  local clicked = T.Hit(hit.id, x0, y0, x0 + rect.w * s, y0 + rect.h * s, id == "health")
  local dragged = hit.window and hud.DragItem()
  if hit.window and clicked and not dragged and not ui.GetIO().alt then API.windows.ClickChild(hit.window, hit.child, "left") end
  if cfg.tooltip ~= false and tooltip and ui.IsItemHovered() then
    if id == "aggro" then
      tooltip = string.format("Your share of %s's hate: %d%%", name, g.mine)
      if g.topLine then tooltip = tooltip .. string.format("\nMost hated besides you: %s (%s%%)", g.other, g.otherPct) end
    end
    ui.SetTooltip(tooltip)
  end
end

local function drawCustom(cfg, x, y, w, h, s)
  local g = geometry
  local patterns, symbols = cues.options()
  targetHP.visionTexture = patterns and "Diagonal stripes" or nil
  targetAggro.visionTexture = patterns and "Segmented" or nil
  local tint = conColor()
  local con = cfg.showCon ~= false and tint or nil
  if con then GLOW[1], GLOW[2], GLOW[3] = con[1], con[2], con[3] end
  local selected = cfg.selection and name ~= "" and cfg.selectionColor
  local outline = con and cfg.conOutline ~= false and GLOW
  customPanel.highlight = selected or UF.LowAlert(cfg, g.health) or outline
  UF.Panel(cfg, x, y, w, h, s, customPanel)
  local ox, oy = x + cfg.padding * s, y + cfg.padding * s
  local caption = API.character.Label(28, true) or name
  if caption == "" then caption = "No target" end
  customUnit.name, customUnit.status, customUnit.conColor = caption, g.status, tint
  if g.headerHeight > 0 then
    local nx = ox
    local right = x + w - cfg.padding * s
    if con then
      ui.DrawCircleFilled(nx + 5 * s, oy + 8 * s, 5 * s, con[1], con[2], con[3], 1)
      nx = nx + 15 * s
    end
    if symbols and g.health and g.health * 100 < cfg.lowThreshold then
      nx = cues.symbol(nx, oy + 8 * s, s, cfg.textColor)
    end
    if symbols and g.mine and g.vitals.rects.aggro and g.mine >= cfg.aggroThreshold then
      nx = cues.symbol(nx, oy + 8 * s, s, cfg.textColor, g.mine)
    end
    local headline = UF.NameText(cfg, caption, g.vitals.rects.health)
    local showDetails = g.headerText ~= ""
    local available = right - nx
    local nameX, nameW, detailX, detailW = nx, available, nx, available
    if headline and showDetails then
      nameW, detailW = available * 0.52, available * 0.45
      if cfg.nameAnchor == "Right" then nameX = right - nameW else detailX = right - detailW end
    end
    if showDetails then
      local tx, alignment = UF.TextAnchor(cfg.statusAnchor, detailX, detailW)
      T.Text(tx, oy, T.Fit(g.headerText, detailW, T.font.small), cfg.textColor, T.font.small, alignment)
    end
    if headline then
      local conName = con and API.windows.ChildTooltip(WINDOW, "A_TargetBoxStaticAnimTop")
      local text = conName and conName ~= "" and headline .. " (" .. conName .. ")" or headline
      local tx, alignment = UF.TextAnchor(cfg.nameAnchor, nameX, nameW)
      T.Text(tx, oy, T.Fit(text, nameW, T.font.normal),
        UF.NameColor(cfg, customUnit) or con or C.text, T.font.normal, alignment)
    end
  end

  local bx, by = ox, oy + g.headerHeight * s
  local ax, ay = ox, by
  if g.auraPlace == "Left" then bx = bx + (g.auraWidth + g.auraSpacing) * s end
  if g.auraPlace == "Right" then ax = bx + (g.barsWidth + g.auraSpacing) * s end
  if g.auraPlace == "Above" then by = by + (g.auraHeight + g.auraSpacing) * s end
  if g.auraPlace == "Below" then ay = by + (g.vitals.height + g.detailsHeight + g.auraSpacing) * s end
  UF.Draw(cfg, g.vitals, bx, by, s, "target", customUnit)
  hitCustomBar(cfg, "health", bx, by, s)
  hitCustomBar(cfg, "totHealth", bx, by, s, totText)
  if g.mine then hitCustomBar(cfg, "aggro", bx, by, s, true) end
  local width = g.barsWidth * s
  local lineY = by + (g.vitals.height + 2) * s
  if g.totLine then
    T.Text(bx, lineY, T.Fit("Target of Target: " .. totText, width, T.font.tiny), C.muted, T.font.tiny)
    lineY = lineY + 16 * s
  end
  if g.topLine then
    local pct = g.otherPct ~= "" and g.otherPct .. "%" or ""
    T.Text(bx, lineY, T.Fit("Top: " .. g.other, width - T.TextSize(pct, T.font.tiny) - 5 * s, T.font.tiny), C.faint, T.font.tiny)
    T.Text(bx + width, lineY, pct, C.faint, T.font.tiny, "right")
  end
  for i, b in ipairs(g.effects) do
    local col, row = (i - 1) % g.auraColumns, (i - 1) // g.auraColumns
    local step = (g.auraSize + g.auraGap) * s
    drawBuff(b, ax + col * step, ay + row * step, g.auraSize, s, cfg)
  end
  buffmenu.Draw(WINDOW)
end

local function body(x, y, w, h, s)
  read()
  local extra = math.floor(strip * s + 0.5)
  if assistName then
    local clipped = Assist.Draw(x, y, w, s, assistName)
    if clipped and config.tooltip ~= false and ui.IsWindowHovered() and ui.IsMouseHoveringRect(x, y, x + w, y + extra) then
      ui.SetTooltip(assistName)
    end
  end
  y, h = y + extra, h - extra
  if custom then return drawCustom(custom, x, y, w, h, s) end
  local con = conColor()
  local frameH = top * s
  if con then GLOW[1], GLOW[2], GLOW[3] = con[1], con[2], con[3] end
  PANEL_OPTS.glow = con and GLOW or nil
  T.Panel(x, y, x + w, y + frameH, s, PANEL_OPTS)
  local pad = 10 * s
  local frac, raw = hp, hpRaw
  local caption = API.character.Label(28, true) or name
  -- Con Labels (Options > Accessibility; game/accessibility.h): the con colour in words, which the host gives the
  -- con box as its tooltip while the option is on.
  local conName = con and API.windows.ChildTooltip(WINDOW, "A_TargetBoxStaticAnimTop")
  if conName and conName ~= "" then caption = caption .. " (" .. conName .. ")" end
  local pct = API.character.Label(29) or ""
  local patterns, symbols = cues.options()
  -- name and the con dot
  local nx = x + pad
  if con then
    ui.DrawCircleFilled(nx + 5 * s, y + pad + 8 * s, 5 * s, con[1], con[2], con[3], 1)
    nx = nx + 15 * s
  end
  -- The same low-health boundary as the stock Player and Group bars.
  if symbols and raw and raw >= 0 and frac and frac < 0.25 then
    nx = cues.symbol(nx, y + pad + 8 * s, s, C.text)
  end
  local _, nh = T.TextSize("Ag", T.font.normal)
  T.Text(nx, y + pad - 2 * s, T.Fit(caption, x + w - pad - 52 * s - nx, T.font.normal), con or C.text, T.font.normal)
  if pct ~= "" then T.Text(x + w - pad, y + pad - 3 * s, pct .. "%", C.text, T.font.large, "right") end
  local by = y + pad + nh + 4 * s
  local dead = raw == -3
  HP_BAR.center, HP_BAR.font = dead and "Corpse" or nil, T.font.small
  T.Bar("target.hp", x + pad, by, x + w - pad, by + 18 * s, s, dead and 0 or frac, C.hp, HP_BAR)
  if patterns and not dead then cues.pattern(x + pad, by, x + w - pad, by + 18 * s, s, frac) end
  if T.Hit("##hp", x + pad, by, x + w - pad, by + 18 * s) then API.windows.ClickChild(WINDOW, "TargetHP", "left") end
  by = by + 22 * s
  if hasTot then
    local tf, tname = tot, totText
    local tpct = API.character.Label(120) or ""
    T.Text(x + pad, by - 1 * s, "\xC2\xBB", C.muted, T.font.small) -- the target's target
    local tx = x + pad + 12 * s
    local tw = (x + w - pad) - tx
    T.Text(tx, by - 2 * s, T.Fit(tname, tw * 0.5, T.font.small), C.muted, T.font.small)
    TOT_BAR.right, TOT_BAR.font = tpct ~= "" and (tpct .. "%") or nil, T.font.tiny
    local bx0, by0, bx1, by1 = tx + tw * 0.52, by + 2 * s, x + w - pad, by + 10 * s
    T.Bar("target.tot", bx0, by0, bx1, by1, s, tf, C.hp, TOT_BAR)
    if not ui.GetIO().alt and T.Hit("##tot", bx0, by0, bx1, by1, false) then
      API.windows.ClickChild("TargetOfTargetWindow", "TargetOfTarget_HP", "left")
    end
  end
  if aggroOn then
    by = by + (hasTot and 18 or 0) * s
    ui.DrawLine(x + pad, by - 3 * s, x + w - pad, by - 3 * s, C.ink[1], C.ink[2], C.ink[3], 0.06, 1)
    local mine = tonumber((API.character.Label(305))) or math.floor((aggro or 0) * 100 + 0.5)
    -- green while others hold it, yellow nearing, red at the top
    local col = mine > 99 and C.danger or (mine > 75 and C.endurance or C.pet) -- the game's 75 / 100 thresholds
    local left = x + pad
    if symbols and mine > 75 then left = cues.symbol(left, by + 6 * s, s, C.text, mine) end
    T.Text(left, by, "Aggro", C.muted, T.font.tiny)
    local bx0, bx1 = left + 44 * s, x + w - pad - 40 * s
    local share = math.min(1, mine / 100)
    T.Bar("target.aggro", bx0, by + 2 * s, bx1, by + 10 * s, s, share, col, NO_TRAIL)
    if patterns then cues.pattern(bx0, by + 2 * s, bx1, by + 10 * s, s, share, true) end
    T.Text(x + w - pad, by, mine .. "%", col, T.font.tiny, "right")
    local other, otherPct = API.character.Label(303) or "", API.character.Label(307) or ""
    if other ~= "" then
      T.Text(bx0, by + 13 * s, T.Fit("Top: " .. other, w * 0.6, T.font.tiny), C.faint, T.font.tiny)
      if otherPct ~= "" then T.Text(x + w - pad, by + 13 * s, otherPct .. "%", C.faint, T.font.tiny, "right") end
    end
    T.Hit("##aggro", x + pad, by, x + w - pad, by + 26 * s)
    if ui.IsItemHovered() then
      ui.SetTooltip(string.format("Your share of %s's hate: %d%%%s", name, mine,
        other ~= "" and string.format("\nMost hated besides you: %s (%s%%)", other, otherPct) or ""))
    end
  end
  -- buffs, under the frame
  local iy = y + frameH + 6 * s
  for i = 1, nBuffs do
    local b = buffs[i]
    local col, row = (i - 1) % PER_ROW, (i - 1) // PER_ROW
    local ix = x + col * (ICON + GAP) * s
    local yy = iy + row * (ICON + GAP) * s
    drawBuff(b, ix, yy, ICON, s)
  end
  buffmenu.Draw(WINDOW)
end

ui.window("Target", function()
  if not API.session.InGame() then return end
  custom = UF.HudConfig(opts)
  config = custom or UF.Get("Target", true)
  opts.inputs = not custom or not custom.clickThrough
  if custom and not hud.Unlocked() then
    local shown = UF.Allowed(custom)
    local _, _, raw = API.character.Gauge(6)
    if not shown or (raw == -3 and custom.showCorpse == false) then API.windows.Shown(WINDOW); return end
  end
  hud.Window(WINDOW, "Target", opts, body)
end)
