-- One view of the native channel map for cards, the grid and batch moves. Only the visible
-- rows paint. Rebuild labels, groups and chip order when a settings snapshot changes.
local API = hs.UI.chat
local views = dofile("lib/chat_filter_views.lua")
local M = {}
local ctx = { category = -1, query = "", version = 0 }
local received, available, byId, groups, cards, frameById = {}, {}, {}, {}, {}, {}
local colors = {}
local function rgb(hex)
  if not colors[hex] then colors[hex] = { (hex >> 16) / 255, (hex >> 8 & 255) / 255, (hex & 255) / 255, 1 } end
  return colors[hex]
end
local ink, dim, blue, green = rgb(0xedf4fb), rgb(0xafc0d2), rgb(0x88d0ff), rgb(0x7ae2bf)
local bg, side, panel, edge, line = rgb(0x111b28), rgb(0x182331), rgb(0x202d3d), rgb(0x384b60), rgb(0x304052)
local hover, selectFill = rgb(0x31465c), rgb(0x234663)
local shades = { [0] = 0x90d6ff, 0xffd492, 0xffaaa4, 0xc9afff, 0xa1cede, 0xffb197, 0xeda7d3,
  0x77e1c2, 0xffc8a0, 0xf7b797, 0xe6c48a, 0xb5c6dc, 0xb8cddd }
local channelColors = { [1] = 0xe5b1ff, [2] = 0xaabfff, [3] = 0xff9da9, [4] = 0x7ce2bc, [5] = 0x9de0da,
  [6] = 0xffcb82, [7] = 0xffb396, [8] = 0xffc8a1, [54] = 0xa2dec2, [30] = 0xffcf88, [37] = 0xffb3a9,
  [39] = 0x91d1f3, [49] = 0xbdd5f0, [11] = 0x87d9c6, [47] = 0xe4ce8a, [108] = 0xb0c7ff }
local synonyms = { [1] = "private whisper message", [5] = "out of character", [6] = "trade selling wts wtb",
  [10] = "my spells casting", [32] = "too far away out of range", [36] = "casting other spells",
  [37] = "fizzle resist interrupted", [40] = "spell damage nonmelee", [42] = "random roll dice",
  [47] = "xp", [49] = "system notice", [54] = "fellowship chat", [101] = "healed heals",
  [108] = "lua mq addons add-ons" }
local examples = {
  [0] = 'Liora says, “The boat is here.”', [1] = 'Corin tells you, “Still looking for a healer?”',
  [2] = 'Mira tells the group, “Ready when you are.”', [3] = 'Thane tells the raid, “Meet at the west gate.”',
  [4] = 'Nessa tells the guild, “Anyone need a port?”', [6] = 'Korin auctions, “WTS a stack of silk.”',
  [9] = 'You hit a cave bat for 42 points of damage.', [32] = 'Your target is too far away, get closer!',
  [37] = 'Your spell fizzles!', [47] = 'You gain experience!', [101] = 'Mira healed you for 530 points.'
}
local modeNames = { "Drag & drop", "Routing grid", "Batch assign" }
local s, ops, recent, pending, dialog, dragging, scrollTop = 1, nil, {}, nil, nil, nil, false
local function rect(x, y, w, h, c, r, a)
  ui.DrawRectFilled(x, y, x + w, y + h, c[1], c[2], c[3], a or 1, (r or 0) * s)
end
local function border(x, y, w, h, c, r, a)
  ui.DrawRect(x, y, x + w, y + h, c[1], c[2], c[3], a or 1, (r or 0) * s, s)
end
local function stroke(x, y, dx, dy, c)
  ui.DrawLine(x, y, x + dx * s, y + dy * s, c[1], c[2], c[3], 1, 1.35 * s)
end
local function dot(x, y, c, r)
  ui.DrawCircleFilled(x, y, r * s, table.unpack(c))
end
local function text(x, y, str, c, w)
  c = c or ink
  if w then ui.PushClipRect(x, y, x + w, y + 21 * s, true) end
  ui.DrawText(x, y, c[1], c[2], c[3], 1, str)
  if w then ui.PopClipRect() end
end
local function hit(id, x, y, w, h)
  ui.SetCursorScreenPos(x, y)
  local clicked = ui.InvisibleButton(id, w, h, ui.ButtonFlags.EnableNav)
  return clicked, ui.IsItemHovered() or ui.IsItemFocused()
end
local function button(id, str, x, y, w, h, c, boxed)
  local click, hot = hit(id, x, y, w, h)
  if hot or boxed then rect(x, y, w, h, hot and hover or panel, 4) end
  if boxed then border(x, y, w, h, edge, 4) end
  local tw, th = ui.CalcTextSize(str)
  local left = math.max(0, (w - tw) / 2)
  text(x + left, y + (h - th) / 2, str, hot and ink or c, w - left)
  return click
end

-- Small line icons share the pack's text colors and scale without needing an icon font.
function M.Icon(kind, x, y, c)
  if kind == -1 then
    for i = 0, 2 do
      stroke(x, y+(3+3*i)*s, 7, 4, c)
      stroke(x+7*s, y+(7+3*i)*s, 7, -4, c)
    end
    stroke(x, y+3*s, 7, -3, c)
    stroke(x+7*s, y, 7, 3, c)
  elseif kind == "pet" then
    dot(x+2*s, y+5*s, c, 1.6)
    dot(x+5*s, y+2*s, c, 1.6)
    dot(x+9*s, y+2*s, c, 1.6)
    dot(x+12*s, y+5*s, c, 1.6)
    dot(x+7*s, y+9*s, c, 3)
    dot(x+5*s, y+11*s, c, 2.5)
    dot(x+9*s, y+11*s, c, 2.5)
  elseif kind == "healing" or kind == 7 then
    for i=-1,1,2 do
      local mid = x+7*s
      stroke(mid,y+3*s,3*i,-2,c)
      stroke(mid+3*i*s,y+s,3*i,1,c)
      stroke(mid+6*i*s,y+2*s,i,4,c)
      stroke(mid+7*i*s,y+6*s,-7*i,7,c)
    end
    stroke(x+4*s,y+6*s,6,0,c)
    stroke(x+7*s,y+3*s,0,6,c)
  elseif kind == 4 then
    for i=0,1 do
      border(x,y+7*i*s,14*s,6*s,c,1.5)
      dot(x+3*s,y+(3+7*i)*s,c,1)
    end
  elseif kind == "frame" then
    border(x, y, 14*s, 12*s, c, 2)
    stroke(x, y+4*s, 14, 0, c)
    stroke(x+5*s, y+4*s, 0, 8, c)
  elseif kind == 2 then
    stroke(x+s, y, 12, 13, c)
    stroke(x+13*s, y, -12, 13, c)
    stroke(x+7*s, y+12*s, 5, -5, c)
    stroke(x+2*s, y+7*s, 5, 5, c)
  elseif kind == 3 then
    stroke(x+6*s, y, 0, 13, c)
    stroke(x, y+6*s, 12, 0, c)
    stroke(x+12*s, y, 0, 4, c)
    stroke(x+10*s, y+2*s, 4, 0, c)
    ui.DrawCircle(x+6*s, y+6*s, 3*s, table.unpack(c))
  elseif kind == 1 then
    stroke(x+5*s, y, -2, 14, c)
    stroke(x+11*s, y, -2, 14, c)
    stroke(x, y+5*s, 14, 0, c)
    stroke(x, y+10*s, 14, 0, c)
  elseif kind == "guild" then
    ui.DrawCircle(x+5*s, y+3*s, 3*s, table.unpack(c))
    ui.DrawCircle(x+12*s, y+4*s, 2*s, table.unpack(c))
    border(x, y+9*s, 10*s, 5*s, c, 2)
    stroke(x+12*s, y+9*s, 2, 4, c)
  elseif kind == 0 then
    border(x, y, 14*s, 11*s, c, 2)
    stroke(x+2*s, y+10*s, 0, 4, c)
    stroke(x+2*s, y+14*s, 4, -4, c)
  else
    border(x+s, y, 12*s, 14*s, c, 2)
    stroke(x+4*s, y+5*s, 6, 0, c)
    stroke(x+4*s, y+9*s, 5, 0, c)
  end
end
local function order(a, b)
  if a.category ~= b.category then return groups[a.category].rank < groups[b.category].rank end
  return a.order < b.order
end
-- Show representative routes first on crowded cards. Keep the library in native menu order.
local previewRank = {}
for rank, id in ipairs({0, 1, 2, 8, 4, 3, 54, 9, 23, 30, 32, 10, 37, 39, 101, 12, 13, 14, 15, 16, 17, 18,
    19, 20, 21, 6, 49, 11, 47, 108}) do previewRank[id] = rank end
local function priority(a,b)
  if recent[a.id] ~= recent[b.id] then return recent[a.id] ~= nil end
  local ra, rb = previewRank[a.id] or 100, previewRank[b.id] or 100
  if ra ~= rb then return ra < rb end
  return order(a,b)
end
local function matches(row, query)
  for word in query:gmatch("%S+") do
    if not row.key:find(word, 1, true) then return false end
  end
  return true
end
local function rebuild()
  local list, rows = {}, {}
  local q, cat, last = ctx.query:lower(), ctx.category
  for _, row in ipairs(ctx.all) do
    if (q ~= "" and matches(row, q)) or (q == "" and (cat == -1 or cat == row.category or
        (cat == 4 and row.category > 4 and row.category < 12))) then
      if last ~= row.category then
        last = row.category
        rows[#rows+1] = groups[last]
        groups[last].shown = 0
      end
      groups[last].shown = groups[last].shown + 1
      list[#list+1], rows[#rows+1] = row, row
    end
  end
  ctx.list, ctx.rows, ctx.version = list, rows, ctx.version + 1
  ctx.count = #list == #ctx.all and tostring(#list) or (#list .. " / " .. #ctx.all)
  ui.Invalidate()
end
function ctx.setCategory(id)
  ctx.category, ctx.query, scrollTop = id, "", true
  rebuild()
end
function ctx.resetSearch() ctx.setCategory(-1) end

function M.Refresh(state, rev)
  if ctx.revision == rev then return end
  if ctx.state and ctx.main ~= state.tabs[1].serial then M.Reset(ops) end
  ctx.state, ctx.revision, ctx.main = state, rev, state.tabs[1].serial
  ctx.all, ctx.tabs, ctx.categories = {}, {}, {}
  groups, cards, byId, frameById = {}, {}, {}, {}
  ctx.cards, ctx.icon = cards, M.Icon
  local function group(id,name)
    local item = { id=id, name=name, count=0, heading=true, rank=#ctx.categories+1 }
    groups[id], ctx.categories[item.rank] = item, item
  end
  group(-1, "All filters")
  for _, category in ipairs(state.categories) do
    if category.id == 4 then group(12, "Other") end
    if category.id ~= 12 then group(category.id, category.name) end
  end
  local counts = {}
  for _, window in ipairs(state.windows) do
    frameById[window.slot] = window
    for _, slot in ipairs(window.tabs) do
      local tab = state.tabs[slot]
      if not tab.tell then ctx.tabs[#ctx.tabs+1] = tab end
      counts[tab.name] = (counts[tab.name] or 0) + 1
      cards[slot] = { rows={}, tab=tab }
    end
  end
  -- Keep native display order even when a filter moves between the two returned buffers.
  received, available = API.ManagerFilters(1, ctx.main, -1, "", received, available)
  for _, list in ipairs({ received, available }) do
    for _, row in ipairs(list) do
      local card, g = cards[row.tab], groups[row.category]
      if card and g then
        row.ink = rgb(channelColors[row.id] or shades[row.category] or 0xbed3e7)
        row.key = (row.name .. " " .. g.name .. " " .. (synonyms[row.id] or "")
          .. (row.category == 6 and " dot dots" or row.category == 5 and " dd" or "")
          .. (row.category >= 4 and row.category < 12 and " extended server" or "")):lower()
        row.owner = counts[row.destination] > 1 and (frameById[row.window].name .. " / " .. row.destination) or row.destination
        row.caption = row.id == 10 and "My spells" or row.name
        row.payload = rev .. "/" .. row.id
        g.count = g.count + 1
        if row.category > 4 and row.category < 12 then groups[4].count = groups[4].count + 1 end
        card.rows[#card.rows+1] = row
        ctx.all[#ctx.all+1], byId[row.id] = row, row
      end
    end
  end
  table.sort(ctx.all, order)
  groups[-1].count = #ctx.all
  ctx.total = #ctx.all .. " filters assigned"
  for _, g in ipairs(ctx.categories) do g.label = g.name .. " (" .. g.count .. ")" end
  for _, card in pairs(cards) do
    table.sort(card.rows, priority)
    card.count = #card.rows .. (#card.rows == 1 and " filter" or " filters")
    local first = card.rows[1]
    for _, row in ipairs(card.rows) do
      if not recent[row.id] then first = row break end
    end
    local cat = first and first.category or 0
    if card.tab.main then cat = 0
    elseif cat == 0 and first and (first.id == 4 or first.id == 3) then cat = "guild" end
    card.kind = cat
    card.tone = cat == "guild" and green or rgb(shades[cat] or 0xb8cddd)
    card.drop = "Move to " .. card.tab.name
    card.name = counts[card.tab.name] > 1 and (frameById[card.tab.window].name .. " / " .. card.tab.name) or card.tab.name
  end
  rebuild()
end

function ctx.move(rows, slot)
  local tab = ctx.state.tabs[slot]
  if not tab or tab.tell then return false end
  local moves, new = {}, {}
  for _, row in ipairs(rows) do
    if row.tab ~= slot then
      moves[#moves+1] = { row.id, row.tab, ctx.state.tabs[row.tab].serial, slot, tab.serial, row.name }
      new[row.id] = true
    end
  end
  if #moves == 0 then return false end
  if not API.ManagerAction("move-filters", 0, 0, moves) then
    ops.status("Chat changed. Choose the filters again.")
    return false
  end
  recent = new
  local msg = #moves == 1 and (moves[1][6] .. " moved from " .. cards[moves[1][2]].name .. " to " .. cards[slot].name)
      or (#moves .. " filters moved to " .. cards[slot].name)
  for _, m in ipairs(moves) do m[2], m[3], m[4], m[5] = m[4], m[5], m[2], m[3] end
  ops.remember(msg, function()
    recent = new
    return API.ManagerAction("move-filters", 0, 0, moves)
  end)
  return true
end
function M.Move(id, slot)
  if byId[id] then return ctx.move({ byId[id] }, slot) end
end

local function request(kind, slot)
  local tab = ctx.state.tabs[slot]
  local win = frameById[slot]
  local row = byId[slot]
  pending = { kind=kind, id=slot, query="", revision=ctx.revision,
    token=kind=="new" and win and win.serial or tab and tab.serial, name=kind=="move" and row.name or "" }
  ui.Invalidate()
end
function M.New(frame) request("new", frame or 0) end
function M.Reset(callbacks)
  ops, recent, pending, dialog, dragging, scrollTop = callbacks, {}, nil, nil, nil, false
  ctx.revision, ctx.state, ctx.query, ctx.category, ctx.main = nil, nil, "", -1, nil
  M.mode = modeNames[1]
  views.Reset()
end
function ctx.search(x,y,w,scale,only)
  local vertical = not only and w < 335 * scale
  local width = (vertical or only) and w or w * 0.55
  ui.SetCursorScreenPos(x, y)
  ui.SetNextItemWidth(width)
  ui.PushStyleVar(ui.StyleVar.FramePadding, 10*scale, 9*scale)
  local query, edited = ui.InputTextWithHint("##filter search", "     Search all filters", ctx.query, 128)
  if query == "" and not ui.IsItemActive() then
    ui.DrawCircle(x+15*scale, y+15*scale, 5.5*scale, table.unpack(dim))
    stroke(x+19*scale, y+19*scale, 4, 4, dim)
  end
  if edited then
    ctx.query, ctx.category, scrollTop = query, -1, true
    rebuild()
  end
  if only then ui.PopStyleVar() return end
  if vertical then y = y + 41*scale else x, w = x + width + 8*scale, w - width - 8*scale end
  ui.SetCursorScreenPos(x, y)
  ui.SetNextItemWidth(w)
  if ui.BeginCombo("##filter category", groups[ctx.category].label) then
    for _, g in ipairs(ctx.categories) do
      if ui.Selectable(g.label, g.id == ctx.category) then ctx.setCategory(g.id) end
    end
    ui.EndCombo()
  end
  ui.PopStyleVar()
end

local function source(row)
  if ui.BeginDragDropSource() then
    dragging = dragging or { id = row.id, tab = row.tab, payload = row.payload }
    ui.SetDragDropPayload("chat-route", dragging.payload)
    ui.PushStyleColor(ui.Col.Text, table.unpack(row.ink))
    ui.Text(row.name)
    ui.PopStyleColor()
    ui.EndDragDropSource()
  end
end

local function library(x, y, w, h)
  rect(x, y, w, h, side)
  rect(x, y, s, h, edge)
  local p = 14*s
  ui.PushFont(3, 16)
  text(x+p, y+p, "Filter library")
  ui.PopFont()
  local tw = ui.CalcTextSize(ctx.count)
  rect(x+w-p-tw-14*s, y+12*s, tw+14*s, 21*s, hover, 4)
  text(x+w-p-tw-7*s, y+15*s, ctx.count, dim)
  ctx.search(x+p, y+43*s, w-2*p, s)
  y, h = y+129*s, h-129*s
  if h < s then return end
  ui.SetCursorScreenPos(x, y)
  if ui.BeginChild("##filter library", w, h, false, ui.WindowFlags.NoBackground) then
    if scrollTop then ui.SetScrollY(0) scrollTop = false end
    local left, origin = ui.GetCursorScreenPos()
    local width, rh = ui.GetContentRegionAvail(), 36*s
    local first = math.max(1, math.floor((y-origin)/rh)+1)
    local last = math.min(#ctx.rows, math.ceil((y+h-origin)/rh))
    for i=first,last do
      local row, top = ctx.rows[i], origin+(i-1)*rh
      if row.heading then
        rect(left, top, width, rh, panel)
        M.Icon(row.id, left+p, top+11*s, rgb(shades[row.id] or 0xa1cede))
        text(left+36*s, top+11*s, row.name, ink, width-70*s)
        text(left+width-30*s, top+11*s, row.shown, dim)
      else
        ui.PushID(row.id)
        local click, hot = hit("##library filter", left, top, width, rh)
        source(row)
        if hot then rect(left, top, width, rh, hover) end
        rect(left, top+rh-s, width, s, line)
        for j=0,2 do
          dot(left+13*s, top+(13+j*5)*s, dim, 1.2)
          dot(left+18*s, top+(13+j*5)*s, dim, 1.2)
        end
        local ownerW = math.min(ui.CalcTextSize(row.owner)+s, width*0.35)
        local ownerX = left+width-ownerW-24*s
        text(left+34*s, top+10*s, row.name, ink, ownerX-left-39*s)
        text(ownerX, top+11*s, row.owner, dim, ownerW)
        stroke(left+width-15*s, top+14*s, 4, 4, dim)
        stroke(left+width-15*s, top+22*s, 4, -4, dim)
        if click then request("move",row.id)
        elseif hot and (ui.CalcTextSize(row.name)>ownerX-left-39*s or ui.CalcTextSize(row.owner)>ownerW) then
          ui.SetTooltip(row.name .. " → " .. row.owner)
        end
        ui.PopID()
      end
    end
    if #ctx.list == 0 then
      text(left+p, origin+p, "No matching filters", dim)
      if button("##clear search","Clear search",left+p,origin+38*s,106*s,28*s,blue,true) then ctx.resetSearch() end
    end
    ui.SetCursorScreenPos(left,origin+#ctx.rows*rh)
    ui.Dummy(1,1)
  end
  ui.EndChild()
end

local function chip(row, x,y,w, removable)
  local width = w - (removable and 22*s or 0)
  ui.PushID(row.id)
  local click, hot = hit("##assigned filter", x, y, width, 25*s)
  source(row)
  rect(x,y,w,25*s,row.ink,5,hot and 0.21 or 0.08)
  border(x,y,w,25*s,row.ink,5,0.29)
  text(x+7*s,y+6*s,row.caption,row.ink,width-10*s)
  if click then request("move",row.id) end
  if removable then
    local close, over = hit("##return filter", x+width,y,22*s,25*s)
    local c = over and ink or row.ink
    stroke(x+width+6*s,y+8*s,8,8,c)
    stroke(x+width+6*s,y+16*s,8,-8,c)
    if over then ui.SetTooltip("Return " .. row.name .. " to " .. ctx.state.tabs[1].name) end
    if close then M.Move(row.id, 1) end
  end
  ui.PopID()
end

local function chips(card,x,y,w)
  local slot, rows, removable = card.tab.slot, card.rows, not card.tab.main
  if card.tab.tell then text(x,y+4*s,"Private conversation",dim,w) return end
  local right, px, py, shown = x+w, x, y, 0
  local gap, addW = 6*s, 84*s
  local budget = w >= 272*s and 49 or 33
  -- Leave room for both the overflow list and the add action, even with long localized names.
  for i=1,math.min(#rows,4) do
    local r = rows[i]
    budget = budget - math.min(21, #r.name) - (removable and 5 or 2)
    if i > 1 and budget < 0 then break end
    local cw = math.min(w, ui.CalcTextSize(r.caption) + (removable and 34 or 15)*s)
    if px+cw > right+s and px>x then
      if py>y then break end
      px,py=x,y+31*s
    end
    local reserve = addW + (i < #rows and 81*s or 0)
    if py>y and px+cw+gap+reserve>right then break end
    chip(r,px,py,cw,removable)
    px,shown = px+cw+gap,i
  end
  if shown < #rows then
    local remain = #rows-shown
    if card.hidden ~= remain then
      card.hidden,card.more = remain,"+" .. remain .. " more"
    end
    local mw = ui.CalcTextSize(card.more)+16*s
    if px+mw>right then px,py=x,y+31*s end
    if button("##more",card.more,px,py,mw,25*s,dim,true) then request("all",slot) end
    px=px+mw+gap
  end
  if px+addW>right then px,py=x,y+31*s end
  if #rows == 0 then addW=w end
  if button("##add filter","+ Add filter",px,py,addW,25*s,blue) then request("add",slot) end
  for i=2*s,addW-3*s,6*s do
    local n=math.min(3*s,addW-i)
    rect(px+i,py,n,s,blue,0,0.48)
    rect(px+i,py+24*s,n,s,blue,0,0.48)
  end
  for i=2,22,6 do
    rect(px,py+i*s,s,3*s,blue,0,0.48)
    rect(px+addW,py+i*s,s,3*s,blue,0,0.48)
  end
end
local function drawCard(slot,x,y,w,h)
  local card = cards[slot]
  ui.PushID(slot)
  local over = ui.IsMouseHoveringRect(x,y,x+w,y+h)
  local drop = dragging and not card.tab.tell and dragging.tab ~= slot and
    byId[dragging.id] and byId[dragging.id].payload == dragging.payload
  rect(x,y,w,h,panel,7)
  rect(x,y,w,38*s,card.tone,6,0.055)
  rect(x,y+38*s,w,s,line)
  border(x,y,w,h,drop and blue or over and rgb(0x547693) or edge,7)
  local menu = button("##menu","…",x+w-34*s,y+4*s,30*s,28*s,dim)
  if menu or (over and ui.IsWindowHovered() and ui.IsMouseClicked(ui.Mouse.Right)) then API.Menu(slot,true) end
  local nameW = w-40*s
  if w>=240*s then
    local tw = ui.CalcTextSize(card.count)
    nameW = nameW-tw
    text(x+nameW,y+12*s,card.count,dim)
  end
  local click,hot = hit("##tab",x+4*s,y+3*s,nameW-6*s,31*s)
  M.Icon(card.kind,x+12*s,y+12*s,card.tone)
  ui.PushFont(3,15)
  text(x+34*s,y+11*s,card.tab.name,hot and blue or ink,nameW-40*s)
  ui.PopFont()
  if ui.IsItemHovered() then ui.SetTooltip(card.name .. " · View filters and tab settings") end
  if click then
    if card.tab.tell then ops.choose("tab",card.tab,"Formatting")
    else request("all",slot) end
  end
  chips(card,x+11*s,y+49*s,w-22*s)
  if drop then
    ui.SetCursorScreenPos(x,y)
    ui.Dummy(w,h)
    if ui.BeginDragDropTarget() then
      ui.PushStyleColor(ui.Col.DragDropTarget, 0, 0, 0, 0)
      local payload = ui.AcceptDragDropPayload("chat-route")
      ui.PopStyleColor()
      if payload == dragging.payload then M.Move(dragging.id,slot) end
      ui.EndDragDropTarget()
    end
    if drop and over then
      rect(x+3*s,y+3*s,w-6*s,h-6*s,selectFill,6,0.96)
      border(x+3*s,y+3*s,w-6*s,h-6*s,blue,6)
      local tw = ui.CalcTextSize(card.drop)
      text(x+math.max(6*s,(w-tw)/2),y+h/2-7*s,card.drop,blue,w-12*s)
    end
  end
  ui.PopID()
end
local function cardsPage(x,y,w,h)
  local right = math.min(316*s, math.max(223*s, w*0.31))
  local left = w-right
  rect(x,y,left,h,bg)
  library(x+left,y,right,h)
  ui.SetCursorScreenPos(x,y)
  if ui.BeginChild("##chat window cards",left,h,false,ui.WindowFlags.NoBackground) then
    local start,origin = ui.GetCursorScreenPos()
    local width = ui.GetContentRegionAvail()-30*s
    local cols = width>=422*s and 2 or 1
    local cw = (width-(cols-1)*10*s)/cols
    local px,py = start+15*s,origin+14*s
    stroke(px+2*s,py+2*s,4,11,blue)
    stroke(px+2*s,py+2*s,11,4,blue)
    stroke(px+13*s,py+6*s,-5,2,blue)
    stroke(px+8*s,py+8*s,-2,5,blue)
    text(px+23*s,py,"Drag a filter to move it, or click it to choose a tab.",ink,width-23*s)
    py = py+32*s
    for _, frame in ipairs(ctx.state.windows) do
      ui.PushID(frame.slot)
      local fw = math.min(ui.CalcTextSize(frame.name)+33*s,width-64*s)
      local pressed,hot = hit("##frame",px,py,fw,23*s)
      M.Icon("frame",px+s,py+5*s,dim)
      text(px+22*s,py+4*s,frame.name,hot and blue or ink,fw-24*s)
      if hot then ui.SetTooltip(frame.name .. " · Window settings") end
      if pressed then ops.choose("window",frame) end
      rect(px+fw,py+11*s,width-fw-54*s,s,line)
      if button("##new tab","+ Tab",px+width-48*s,py,48*s,23*s,dim) then M.New(frame.slot) end
      py=py+29*s
      for i, slot in ipairs(frame.tabs) do
        local col = (i-1)%cols
        local tw = col==0 and i==#frame.tabs and width or cw
        if py+123*s>y and py<y+h then drawCard(slot,px+col*(cw+10*s),py,tw,123*s) end
        if col==cols-1 or i==#frame.tabs then py=py+129*s end
      end
      ui.PopID()
    end
    ui.SetCursorScreenPos(start,py)
    ui.Dummy(1,1)
    if dragging and ui.IsMouseHoveringRect(x,y,x+left,y+h) then
      local _,my = ui.GetMousePos()
      if my<y+22*s then ui.SetScrollY(ui.GetScrollY()-10*s)
      elseif my>y+h-22*s then ui.SetScrollY(ui.GetScrollY()+10*s) end
    end
  end
  ui.EndChild()
  if dragging and not ui.IsMouseDown(ui.Mouse.Left) then dragging=nil ui.Invalidate() end
end

local popupName = "##chat filter chooser"
local function destinations(d, x, y, w, h)
  local row = byId[d.id]
  if not row or d.revision~=ctx.revision then return true end
  dot(x+4*s,y+7*s,row.ink,4)
  text(x+15*s, y, groups[row.category].name, dim, w*0.46)
  local owner = "Currently in " .. row.owner
  text(x+math.max(w*0.48,w-ui.CalcTextSize(owner)),y,owner,dim,w*0.52)
  local top = y+29*s
  if examples[row.id] then
    rect(x,top,w,41*s,bg)
    rect(x,top,2*s,41*s,row.ink)
    text(x+11*s,top+13*s,examples[row.id],row.ink,w-21*s)
    top=top+55*s
  end
  text(x,top,"Choose a destination")
  top=top+27*s
  ui.SetCursorScreenPos(x,top)
  local done = false
  if ui.BeginChild("##destinations",w,math.max(1,h-(top-y)),false,ui.WindowFlags.NoBackground) then
    local tx,ty=ui.GetCursorScreenPos()
    local width=(ui.GetContentRegionAvail()-9*s)/2
    for i,t in ipairs(ctx.tabs) do
      local px,py=tx+(i-1)%2*(width+8*s),ty+math.floor((i-1)/2)*55*s
      local card, here = cards[t.slot], t.slot==row.tab
      ui.PushID(t.slot)
      local choose,hot=hit("##destination",px,py,width,47*s)
      rect(px,py,width,47*s,hot and hover or here and selectFill or panel,5)
      border(px,py,width,47*s,here and blue or edge,5)
      M.Icon(card.kind,px+10*s,py+16*s,card.tone)
      text(px+32*s,py+6*s,t.name,ink,width-53*s)
      text(px+32*s,py+25*s,frameById[t.window].name,dim,width-40*s)
      if here then
        stroke(px+width-19*s,py+23*s,4,4,blue)
        stroke(px+width-15*s,py+27*s,9,-9,blue)
      end
      if choose then done = here or M.Move(row.id,t.slot) end
      ui.PopID()
    end
  end
  ui.EndChild()
  return done
end

local function filterList(d,x,y,w,h)
  local card=cards[d.id]
  if not card or d.token~=card.tab.serial then return true end
  local add=d.kind=="add"
  ui.SetCursorScreenPos(x,y)
  ui.SetNextItemWidth(w-(add and 0 or 112*s))
  local q,edited=ui.InputTextWithHint("##find filter","Search filters",d.query,128)
  if not add and button("##add","+ Add filter",x+w-101*s,y,101*s,28*s,blue,true) then
    request("add",d.id)
    return true
  end
  if edited or not d.rows or d.revision~=ctx.revision then
    d.query,d.revision,d.rows = q,ctx.revision,{}
    local words=q:lower()
    for _,row in ipairs(ctx.all) do
      if (row.tab~=d.id)==add and matches(row,words) then d.rows[#d.rows+1]=row end
    end
  end
  local done,top=false,y+41*s
  if add then
    text(x,top,"Choosing a filter moves it here from its current tab.",dim,w)
    top=top+27*s
  end
  ui.SetCursorScreenPos(x,top)
  if ui.BeginChild("##chooser rows",w,math.max(1,h-(top-y)),false,ui.WindowFlags.NoBackground) then
    if edited then ui.SetScrollY(0) end
    local tx,ty=ui.GetCursorScreenPos()
    local width,rh=ui.GetContentRegionAvail(),37*s
    local first=math.max(1,math.floor((top-ty)/rh)+1)
    local last=math.min(#d.rows,math.ceil((y+h-ty)/rh))
    for i=first,last do
      local row,ry=d.rows[i],ty+(i-1)*rh
      ui.PushID(row.id)
      local clicked,hot=hit("##filter",tx,ry,width,rh)
      if hot then rect(tx,ry,width,rh,hover,4) end
      local detail = add and row.owner or groups[row.category].name
      local dw=math.min(ui.CalcTextSize(detail)+s,width*0.32)
      dot(tx+9*s,ry+18*s,row.ink,3)
      text(tx+20*s,ry+11*s,row.name,ink,width-dw-56*s)
      text(tx+width-dw-24*s,ry+11*s,detail,dim,dw)
      text(tx+width-15*s,ry+11*s,add and "+" or "›",blue)
      rect(tx,ry+rh-s,width,s,line)
      if hot then ui.SetTooltip(row.name .. " · " .. groups[row.category].name .. " → " .. row.owner) end
      if clicked then
        if add then M.Move(row.id,d.id) else request("move",row.id) end
        done=true
      end
      ui.PopID()
    end
    if #d.rows==0 then text(tx,ty,"No matching filters",dim) end
    ui.SetCursorScreenPos(tx,ty+#d.rows*rh)
    ui.Dummy(1,1)
  end
  ui.EndChild()
  return done
end
local function create(d,x,y,w)
  local win=frameById[d.id]
  if d.id~=0 and (not win or win.serial~=d.token) then return true end
  text(x,y,win and "Tab name" or "Window and first tab name")
  ui.SetCursorScreenPos(x,y+23*s)
  ui.SetNextItemWidth(w)
  local enter
  d.query,enter=ui.InputTextWithHint("##new name","Name",d.query,16,ui.InputTextFlags.EnterReturnsTrue)
  if d.error then text(x,y+62*s,"Choose a name or check your tab limit.",rgb(0xffaaa4))
  else text(x,y+62*s,"New tabs start empty. Move filters into them at any time.",dim,w) end
  if button("##create",win and "Create tab" or "Create window",x,y+91*s,w,32*s,blue,true) or enter then
    local name=d.query:match("^%s*(.-)%s*$")
    if name~="" and ops.create(win,name) then return true end
    d.error=true
  end
  return false
end
function M.Dialog(x,y,w,h,scale)
  s=scale
  if pending then
    dialog,pending=pending,nil
    ui.OpenPopup(popupName)
  end
  local d=dialog
  if not d then return end
  local title,height
  if d.kind=="move" then
    title="Move " .. d.name
    height=155+math.ceil(#ctx.tabs/2)*55+(examples[d.id] and 55 or 0)
  elseif d.kind=="new" then
    title=d.id==0 and "New chat window" or ("New tab in " .. (frameById[d.id] and frameById[d.id].name or ""))
    height=206
  else
    local card=cards[d.id]
    local count = card and #card.rows or 0
    if d.kind=="add" then count = #ctx.all-count end
    title=(d.kind=="add" and "Add to " or "") .. (card and card.name or "") .. " · " .. count
    height=520
  end
  local pw,ph=math.min(455*s,w-20*s),math.min(height*s,h-20*s)
  ui.SetNextWindowPos(x+(w-pw)/2,y+(h-ph)/2,ui.Cond.Always)
  ui.SetNextWindowSize(pw,ph,ui.Cond.Always)
  if not ui.BeginPopup(popupName) then dialog=nil return end
  local px,py=ui.GetCursorScreenPos()
  rect(px,py,pw,46*s,panel)
  ui.PushFont(3, 16)
  text(px+15*s,py+14*s,title,ink,pw-(d.kind=="all" and 165 or 60)*s)
  ui.PopFont()
  local done=button("##dismiss","×",px+pw-40*s,py+7*s,30*s,30*s,dim) or ui.IsKeyPressed(ui.Key.Escape)
  if d.kind=="all" and button("##tab settings","Tab settings",px+pw-147*s,py+7*s,104*s,30*s,blue) then
    local tab=ctx.state.tabs[d.id]
    if tab and tab.serial==d.token then ops.choose("tab",tab,"Tab settings") end
    done=true
  end
  px,py,pw,ph=px+15*s,py+61*s,pw-30*s,ph-76*s
  if not done then
    if d.kind=="move" then done=destinations(d,px,py,pw,ph)
    elseif d.kind=="new" then done=create(d,px,py,pw)
    else done=filterList(d,px,py,pw,ph) end
  end
  if done then ui.CloseCurrentPopup() dialog=nil ui.Invalidate() end
  ui.EndPopup()
end

function M.Picker(x,y,scale)
  s=scale
  if button("##filter views","",x,y,23*s,33*s,blue) then ui.OpenPopup("##filter views") end
  stroke(x+6*s,y+15*s,5,5,blue)
  stroke(x+11*s,y+20*s,5,-5,blue)
  if ui.IsItemHovered() then ui.SetTooltip("Choose filter view") end
  ui.PushStyleVar(ui.StyleVar.WindowPadding,9*s,7*s)
  if ui.BeginPopup("##filter views") then
    for _, name in ipairs(modeNames) do
      if ui.Selectable(name,M.mode==name) then M.mode=name ops.choose("board") end
    end
    ui.EndPopup()
  end
  ui.PopStyleVar()
end
function M.Draw(x,y,w,h,scale)
  s=scale
  if M.mode==modeNames[1] then cardsPage(x,y,w,h)
  else views.Draw(M.mode,ctx,x,y,w,h,s) end
end
function M.Count() return ctx.total end
return M
