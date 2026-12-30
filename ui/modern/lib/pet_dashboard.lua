-- Optional Modern Pet presentations. Use the same gauges, buff slots, HUD placement and
-- plugin extension as Stock. The named commands leave the player's saved buttons alone.
local API = hs.UI
local art
local WINDOW = "PetInfoWindow"
local HP = "pet.dashboard.hp"
local FOLD = "pet.dashboard.folded"
local LIST = "pet.dashboard.list"
local TIMERS = "pet.dashboard.timers"
local title = { 0.95, 0.98, 1, 1 }
local green = { 0.52, 0.94, 0.68, 1 }
local dim = { 0.76, 0.83, 0.92, 1 }
local bar = { radius = 3 }
local panel = { opaque = true, radius = 7 }
local plain = { 0, 0, 0, 0 }
local layouts = {
  Commands = { width = 360, bannerWidth = 386, pad = 15, head = 102, target = 50, orders = 144, icon = 42 },
  Compact = { width = 280, bannerWidth = 298, pad = 11, head = 82, target = 40, orders = 79, icon = 34 },
  Pack = { width = 390, bannerWidth = 482, pad = 15, head = 92, target = 46, orders = 133, icon = 42 },
}
local command = {}
local function button(key, label, shape)
  local id = "PetCommand_" .. key
  command[key] = { id = id, hit = "##" .. id, label = label, shape = shape }
end

-- Icon strokes about the centre, in design pixels.
button("attack", "Attack", { -7,-7, 7,7, -7,7, 7,-7, -7,2, -2,7, 2,7, 7,2, -7,-7, -3,-6, 7,-7, 3,-6 })
button("back", "Back off", { -7,0, 3,0, -7,0, -2,-5, -7,0, -2,5, 3,0, 7,4, 7,4, 7,6 })
button("guard", "Guard", { 0,-6, 5,-4, 5,-4, 4,3, 4,3, 0,6, 0,6, -4,3, -4,3, -5,-4, -5,-4, 0,-6 })
button("follow", "Follow")
button("sit", "Sit", { -6,-4, 1,-4, 1,-4, -6,4, -6,4, 1,4, 2,-1, 6,-1, 6,-1, 2,4, 2,4, 6,4 })
button("stop", "Stop", { -5,-5, 5,-5, 5,-5, 5,5, 5,5, -5,5, -5,5, -5,-5 })
button("taunt", "Taunt")
button("hold", "Hold")
button("focus", "Focus")
button("regroup", "Regroup")
button("ghold", "Greater hold")
button("spellhold", "Spellhold")
button("feign", "Feign death")
button("health", "Health")
button("leader", "Leader")
button("qattack", "Quick attack")
button("target", "Target")
button("leave", "Leave")
local orders = { command.follow, command.guard, command.sit, command.stop }
local compactOrders = { command.follow, command.guard, command.taunt, command.hold }
local modes = { command.taunt, command.hold, command.focus }
local extras = { command.regroup, command.ghold, command.spellhold, command.feign,
  command.health, command.leader, command.qattack, command.target }
local up = { -5,2, 0,-3, 0,-3, 5,2 }
local down = { -5,-2, 0,3, 0,3, 5,-2 }
local function strokes(points, x, y, s, color)
  for i = 1, #points, 4 do
    ui.DrawLine(x + points[i] * s, y + points[i+1] * s, x + points[i+2] * s, y + points[i+3] * s,
      color[1], color[2], color[3], 1, 1.5 * s)
  end
end

local function dot(x, y, r, color)
  ui.DrawCircleFilled(x, y, r, color[1], color[2], color[3], 1)
end

local function paw(x, y, s, color)
  dot(x, y + 2 * s, 3.5 * s, color)
  for side = -1, 1, 2 do
    dot(x + side * 2 * s, y - 4 * s, 1.6 * s, color)
    dot(x + side * 5 * s, y - s, 1.5 * s, color)
  end
end

local function fill(x, y, w, h, color, alpha, r)
  ui.DrawRectFilled(x, y, x + w, y + h, color[1], color[2], color[3], alpha, r)
end

local function accent(x, y, w, h, color, alpha, r)
  ui.DrawRect(x, y, x + w, y + h, color[1], color[2], color[3], alpha, r, 1)
end

local percentages = {}
local function percent(fraction)
  if not fraction then return nil end
  local n = math.floor(fraction * 100 + 0.5)
  if not percentages[n] then percentages[n] = n .. "%" end
  return percentages[n]
end

local function available(b)
  local enabled, checked, pet = API.windows.ChildState(WINDOW, b.id)
  return enabled == true, checked == true, pet
end

local function menuItem(b)
  local enabled, checked = available(b)
  if ui.MenuItem(b.label, checked, enabled) and enabled then API.windows.ClickChild(WINDOW, b.id, "left") end
end

return function(hud, UF, vitals, layout, main, target, others, buffs)
  local T, C = hud.T, hud.T.color
  local D = {}
  local spec, compact, pack, folded, list, timers, banner, headHeight, iconSize
  local count, companions, pages, pageText, effectHeight, orderHeight, heading, foldKey, pluginFold
  local page, perPage = 1, 7
  local selectedPet, lastName, lastStyle

  function D.hpMode()
    return vitals.Mode(HP, "both")
  end

  function D.menu()
    vitals.Menu("Dashboard HP", HP, "both")
    layout.BannerMenu()
    if ui.MenuItem("Effect timers", timers) then ui.SetSetting(TIMERS, not timers) end
    ui.TextDisabled("Exact HP requires server support.")
  end

  function D.size(style, opts, nBuffs, nOthers)
    spec, compact, pack = layouts[style], style == "Compact", style == "Pack"
    foldKey, pluginFold = opts.fold or FOLD, opts.fold ~= nil
    -- A plugin's fold key stores open, the built-in key stores folded.
    folded = (T.Setting(foldKey) == "1") ~= pluginFold
    banner, timers = layout.ShowBanner(), T.Setting(TIMERS) ~= "0"
    headHeight = banner and spec.head or (compact and 42 or 46)
    local detailed = style == "Commands" and not folded and T.Setting(LIST) == "1"
    if lastStyle ~= style or lastName ~= main.name or detailed ~= list then page = 1 end
    lastStyle, lastName, list = style, main.name, detailed
    companions = nOthers
    orderHeight = folded and 52 or spec.orders
    local h = headHeight + spec.target + orderHeight + (nOthers > 0 and 18 + 26 * nOthers or 0)
    if opts.extra then h = h + opts.extra.height(1) end
    perPage = (list or folded) and 7 or 14
    pages = math.max(1, math.ceil(nBuffs / perPage))
    page = math.min(page, pages)
    if count ~= nBuffs then count = nBuffs; D.effectCount = "Effects  " .. count end
    heading = (not compact and not pack and not folded) or pages > 1
    if count > 0 then
      local n = math.min(perPage, count - (page - 1) * perPage)
      iconSize = list and 26 or folded and 30 or (compact and not banner) and 32 or spec.icon
      effectHeight = list and 30 or iconSize + (timers and 20 or 5)
      h = h + (heading and 36 or 0) + (list and n or math.ceil(n / 7)) * effectHeight + 9
    end
    return math.max(opts.width or 0, banner and spec.bannerWidth or spec.width), h
  end

  local function more()
    local confirm
    if ui.BeginPopup("##petMore") then
      if folded then
        for _, b in ipairs(orders) do menuItem(b) end
        for _, b in ipairs(modes) do menuItem(b) end
      elseif compact then
        menuItem(command.sit)
        menuItem(command.stop)
        menuItem(command.focus)
      end
      for _, b in ipairs(extras) do menuItem(b) end
      ui.Separator()
      layout.Menu()
      layout.BannerMenu()
      local enabled, _, pet = available(command.leave)
      if ui.MenuItem("Leave...", false, enabled) and enabled then confirm = pet end
      ui.EndPopup()
    end
    if confirm then
      selectedPet = confirm
      ui.OpenPopup("##petDismiss")
    end
    if ui.BeginPopup("##petDismiss") then
      local enabled, _, pet = available(command.leave)
      if not enabled or pet ~= selectedPet then ui.CloseCurrentPopup()
      else
        ui.Text("Dismiss " .. main.name .. "?")
        if ui.Button("Cancel") then ui.CloseCurrentPopup() end
        ui.SameLine()
        if ui.Button("Dismiss") then
          API.windows.ClickChild(WINDOW, command.leave.id, "left")
          ui.CloseCurrentPopup()
        end
      end
      ui.EndPopup()
    end
  end

  local function control(id, x, y, s, hint)
    local click = T.Hit(id, x, y, x + 26*s, y + 26*s, false)
    T.HoverFx(x, y, x + 26*s, y + 26*s, s)
    if ui.IsItemHovered() then ui.SetTooltip(hint) end
    return click
  end

  local function selectPet(pet, x, y, w, h, fullValue)
    if T.Hit(pet.hit, x, y, x+w, y+h, false) and not hud.DragItem() and not ui.GetIO().alt then
      API.windows.ClickChild(WINDOW, pet.child, "left")
    end
    if ui.IsItemHovered() then ui.SetTooltip(fullValue and (pet.name .. "\n" .. fullValue) or pet.name) end
  end

  local function header(x, y, w, s)
    local h, right = headHeight*s, x + w - spec.pad*s
    local start = x + spec.pad*s
    local hp = main.present and main.fraction or nil
    local low = hp and hp < 0.30
    local top = y + (banner and (compact and 7 or 12) or (compact and 2 or 4))*s
    local font = banner and not compact and T.font.large or T.font.normal
    local nameEnd = right - 55*s
    local value, pct = main.hpText.text, main.hpText.right
    if banner then
      art = art or dofile("lib/pet_art.lua")
      start = x + art.Draw(x, y, w, h, s)
      local ty = y + h/2 + (compact and 12 or 17)*s
      local label = value or (pct and "Health")
      if label then
        T.Text(start, ty + s, UF.Fit(main, "petValue", label, right-start-45*s, T.font.small, s), dim, T.font.small)
      end
      T.Text(right, ty, pct, low and C.hpLow or green, T.font.normal, "right")
    else
      -- Lay out the readouts from the right so a missing exact value gives the name more room.
      if pct then
        local tw = T.Text(nameEnd, top+5*s, pct, low and C.hpLow or green, T.font.normal, "right")
        nameEnd = nameEnd - tw - 10*s
      end
      if value then
        local fitted = UF.Fit(main, "petValue", value, nameEnd-start-80*s, T.font.small, s)
        local tw = T.Text(nameEnd, top+6*s, fitted, dim, T.font.small, "right")
        nameEnd = nameEnd - tw - 10*s
      end
    end
    local name = main.present and main.name or "No pet"
    local fitted = UF.Fit(main, "petTitle", name, nameEnd - start, font, s)
    local selected = main.present and select(2, API.windows.ChildState(WINDOW, main.child))
    T.Text(start, top + (banner and 3 or 5)*s, fitted, selected and green or title, font)
    if control("##petfold", right-50*s, top, s, folded and "Show all commands" or "Fold commands") then
      ui.SetSetting(foldKey, folded == pluginFold)
    end
    strokes(folded and down or up, right-37*s, top+13*s, s, dim)
    if control("##petMoreButton", right-22*s, top, s, "More pet commands") then ui.OpenPopup("##petMore") end
    for i = -1, 1 do dot(right + (i*5 - 9)*s, top + 13*s, 1.6*s, dim) end
    local by = banner and y + h/2 or y + h - 16*s
    local thickness = banner and not compact and 11 or 8
    T.Bar("dashboard.hp", start, by, right, by + thickness*s, s, hp, low and C.hpLow or C.pet, bar)
    if main.present then
      selectPet(main, x, y, right-52*s-x, h, value)
      if selected then accent(x, y, w, h, green, 0.9, 6*s) end
    end
    return y + h
  end

  local function targetRow(x, y, w, s)
    local pad, h = spec.pad*s, spec.target*s
    local left, right = x+pad, x+w-pad
    local has = main.present and target.name ~= nil
    local cy = y + (h - 9*s)/2
    local tint = has and C.bad or C.muted
    fill(x, y, w, h, C.inset, 0.48, 0)
    ui.DrawCircle(left+8*s, cy, 5*s, tint[1], tint[2], tint[3], 1, 1.5*s)
    dot(left+8*s, cy, 1.6*s, tint)
    local tw = T.Text(left+21*s, cy-6*s, "Pet target", C.muted, T.font.tiny)
    local start = left + 30*s + tw
    local label = has and target.name or "No target"
    if target.display ~= label then
      target.display = label
      T.BarReset("dashboard.target")
    end
    T.Text(start, cy-7*s, UF.Fit(target, "petTarget", label, right-start-48*s, T.font.small, s),
      has and C.text or C.muted, T.font.small)
    local fraction = has and target.fraction or nil
    T.Text(right, cy-7*s, percent(fraction), tint, T.font.small, "right")
    T.Bar("dashboard.target", left, y+h-14*s, right, y+h-9*s, s, fraction, C.hp)
    return y + h
  end

  local function roster(x, y, w, s)
    if companions == 0 then return y end
    local left, right = x + spec.pad*s, x + w - spec.pad*s
    y = y + 9*s
    for i = 1, companions do
      local o = others[i]
      local selected = select(2, API.windows.ChildState(WINDOW, o.child))
      local tint = o.fraction < 0.30 and C.hpLow or C.pet
      if selected then fill(left-4*s, y, right-left+8*s, 26*s, C.accent, 0.14, 4*s) end
      paw(left+8*s, y+13*s, s, selected and C.accent or C.muted)
      local start = left + w*0.25
      T.Text(left+24*s, y+6*s, UF.Fit(o, "roster", o.name, start-left-30*s, T.font.small, s), C.text, T.font.small)
      T.Bar(o.stockBar, start, y+8*s, right-46*s, y+18*s, s, o.fraction, tint, bar)
      T.Text(right, y+6*s, o.hpText.right, tint, T.font.small, "right")
      selectPet(o, left, y, right-left, 26*s)
      y = y + 26*s
    end
    y = y + 9*s
    fill(x, y-s, w, s, C.separator, 0.18, 0)
    return y
  end

  local function action(b, x, y, w, h, s, major, switch)
    local enabled, checked = available(b)
    local clicked = T.Hit(b.hit, x, y, x+w, y+h, false)
    local dragged = enabled and T.DragFrom(WINDOW, b.id)
    local cy, cx = y+h/2, x+w/2
    local strike = enabled and b == command.attack
    local ink = not enabled and C.faint or strike and C.onAccent or checked and C.accent or C.text
    local font = major and not compact and not folded and T.font.normal or T.font.small
    local tw, th = T.TextSize(b.label, font)
    local icon = (major or not compact) and tw + 25*s <= w
    if switch then
      local sx = cx - (tw+34*s)/2
      fill(sx, cy-7*s, 27*s, 14*s, checked and C.accent or C.frameBorder, enabled and 1 or 0.45, 7*s)
      dot(sx+(checked and 20 or 7)*s, cy, 5*s, checked and C.onAccent or ink)
      T.Text(sx+34*s, cy-th/2, b.label, ink, font)
    else
      local bg = strike and C.accent or checked and C.accent or C.frame
      fill(x, y, w, h, bg, checked and 0.21 or 1, 5*s)
      accent(x, y, w, h, (strike or checked) and C.accent or C.frameBorder, enabled and 0.72 or 0.26, 5*s)
      if checked then fill(cx-7*s, y+h-4*s, 14*s, 2*s, C.accent, 1, s) end
      if icon then
        local ix = cx - tw/2 - 4*s
        if b.shape then strokes(b.shape, ix, cy, s, ink)
        elseif b == command.follow then paw(ix, cy, s, ink) end
      end
      T.Text(cx + (icon and 11*s or 0), cy-th/2, b.label, ink, font, "center", nil, strike and plain or nil)
    end
    if enabled then
      T.HoverFx(x, y, x+w, y+h, s)
      if clicked and not dragged then API.windows.ClickChild(WINDOW, b.id, "left") end
    elseif ui.IsItemHovered() then ui.SetTooltip("Unavailable for this pet") end
  end

  local function controls(x, y, w, s)
    local pad, gap = spec.pad*s, (compact and 5 or 7)*s
    local left, inner = x+pad, w-2*pad
    local top = y + (folded and 10 or compact and 9 or 13)*s
    local side = pack and not folded
    local bw = (inner-gap) * (side and 0.54 or 0.5)
    local bh = (folded and 32 or compact and 31 or side and 33 or 41)*s
    action(command.attack, left, top, bw, bh, s, true)
    action(command.back, side and left or left+bw+gap, side and top+bh+gap or top, bw, bh, s, true)
    if folded then return end
    local cols = side and 2 or 4
    local ox = side and left+bw+gap or left
    local oy = side and top or top+bh+gap
    local sw = (inner - (ox-left) - (cols-1)*gap)/cols
    local sh = (compact and 28 or 33)*s
    for i, b in ipairs(compact and compactOrders or orders) do
      action(b, ox + (i-1)%cols*(sw+gap), oy + ((i-1)//cols)*(sh+gap), sw, sh, s)
    end
    if not compact then
      for i, b in ipairs(modes) do
        action(b, left+(i-1)*inner/3, y+(orderHeight-40)*s, inner/3, 30*s, s, false, true)
      end
    end
  end

  local function duration(b)
    if not b.ms or b.ms < 0 or b.ms >= 360000000 then return list and "Permanent" or nil end
    local sec = b.ms // 1000
    if b.stamp ~= sec then
      b.stamp = sec
      b.clock = sec >= 3600 and T.Duration(b.ms) or string.format("%d:%02d", sec//60, sec%60)
    end
    return b.clock
  end

  local function effects(x, y, w, s, buffHit)
    if count == 0 then return end
    local left, right = x+spec.pad*s, x+w-spec.pad*s
    if heading then
      fill(x, y, w, s, C.separator, 0.2, 0)
      T.Text(left, y+10*s, D.effectCount, C.text, T.font.small)
      if not compact and not pack and not folded then
        if T.Hit("##petList", right-54*s, y+3*s, right, y+31*s, false) then ui.SetSetting(LIST, not list) end
        T.Text(right, y+10*s, list and "Icons" or "List", ui.IsItemHovered() and C.accent or C.muted, T.font.small, "right")
        for i = -1, 1 do fill(right-50*s, y+(16+i*4)*s, 12*s, 1.5*s, C.muted, 1, s) end
      end
      if pages > 1 then
        local mid = x+w/2+8*s
        if D.page ~= page or D.pages ~= pages then
          D.page, D.pages, pageText = page, pages, page .. " / " .. pages
        end
        T.Text(mid, y+10*s, pageText, C.text, T.font.small, "center")
        local prev = T.Button("##petPrevious", mid-56*s, y+5*s, mid-29*s, y+28*s, s, "<")
        local nextPage = T.Button("##petNext", mid+29*s, y+5*s, mid+56*s, y+28*s, s, ">")
        if prev or nextPage then page = (page - 1 + (prev and -1 or 1)) % pages + 1 end
      end
      y = y + 36*s
    end
    local first = (page-1)*perPage+1
    local icon = iconSize*s
    local step = (right-left-icon)/6
    for i = first, math.min(first+perPage-1, count) do
      local b = buffs[i]
      local bx = list and left or left + (i-first)%7*step
      local by = y + (list and i-first or (i-first)//7)*effectHeight*s
      buffHit(b, bx, by, icon, s, list and right-left or icon, true)
      if list then
        T.Text(left+34*s, by+6*s, UF.Fit(b, "name", b.name, right-left-112*s, T.font.small, s),
          b.good and C.text or C.bad, T.font.small)
      end
      if timers or list then
        local soon = b.ms and b.ms >= 0 and b.ms < 60000
        T.Text(list and right or bx+icon/2, list and by+6*s or by+icon+3*s, duration(b),
          not b.good and C.bad or soon and C.gold or C.text, T.font.tiny, list and "right" or "center")
      end
    end
  end

  function D.draw(x, y, w, h, s, opts, buffHit)
    T.Panel(x, y, x+w, y+h, s, panel)
    y = header(x, y, w, s)
    y = targetRow(x, y, w, s)
    y = roster(x, y, w, s)
    if opts.extra then y = opts.extra.draw(x, y, w, s) end
    controls(x, y, w, s)
    effects(x, y+orderHeight*s, w, s, buffHit)
    more()
  end
  return D
end
