-- The add-on details drawing for the Modern add-on card (ui/modern/lib/addons_screen.lua, docs/addons.md):
-- the header with its status label, the facts box, the permissions box, and the install card's details. The screen
-- passes its shared helpers and state in through D.init.
local P = dofile("lib/pregame.lua")
local T = P.T
local C = T.color

local D = {}
local ctx = {}

function D.init(c) ctx = c end

-- Design pixels (times s).
local ICON = 44             -- the kind icon's square in the details
local TITLE_ROOM = 120      -- the least title room beside the status label, else the label goes under the author line
local STATUS_GAP = 12       -- the room between the title and the status label
local STATUS_PAD_X = 10     -- the status label's room beside its text
local STATUS_PAD_Y = 3      -- the status label's room above and below its text
local STATUS_RADIUS = 5
local STATUS_ALPHA = 0.15
local BOX_PAD = 12
local BOX_RADIUS = 7
local BOX_ALPHA = 0.45
local BOX_GAP = 10
local FACT_MIN_TWO = 300    -- below this box width the facts have one column
local FACT_GAP_X = 18
local FACT_GAP_Y = 9
local CAPTION_GAP = 2
local LIST_ROOM = 14        -- the room of a list line's marker, before its text
local WARN_GAP = 4
local SIGN_GAP = 2

local PLUGIN_WARNING = "A plugin is a program: these permissions limit what it does through Hailstone, not what it "
  .. "can do on your computer. Install only plugins you trust."
local TOOL_WARNING = "A tool is a program of its own: it runs on your computer with your rights, outside Hailstone, "
  .. "which starts it when you ask. Install only tools you trust."
local UPSCALER_WARNING = "An upscaler runs inside Hailstone with your rights: it sees only the frames it upscales "
  .. "through Hailstone, but it is a program and can do anything on your computer. Install only upscalers you trust. "
  .. "Pick it under Options, Graphics, Upscaler; it starts the next time the game does."
local HOSTED_WARNING = "A hosted add-on is code its host plugin runs: it does what that plugin may do through "
  .. "Hailstone, and can do anything on your computer the plugin can. Install only add-ons you trust."
local UI_WARNING = "A UI pack can call host interface, account and game actions. Install only interfaces you trust."
local ANIMATION_TEXT = "An animation pack is clips, not code. Pick it in Options, as the animation pack."
local SCENE_TEXT = "A scene is models and textures, not code. Pick it in Options, as the character select scene."
local NO_PERM = { tool = true, upscaler = true, ui = true, hosted = true, animation = true, scene = true }
local NO_PERMS_TEXT = "It asks for no game permissions, but runs with your rights on this computer."
local NOT_SIGNED = "Not signed"
local NOT_SIGNED_NOTE = "Not signed: later versions come from whoever controls the repository."

local function str(v) return v or "" end

-- The kind's warning, or nil.
local function kindWarning(kind)
  if kind == "plugin" then return PLUGIN_WARNING
  elseif kind == "tool" then return TOOL_WARNING
  elseif kind == "upscaler" then return UPSCALER_WARNING
  elseif kind == "hosted" then return HOSTED_WARNING
  elseif kind == "ui" then return UI_WARNING
  elseif kind == "animation" then return ANIMATION_TEXT
  elseif kind == "scene" then return SCENE_TEXT end
  return nil
end

-- The status label's text and palette token, or nil when there is none.
local function statusOf(it, tab)
  if tab == "offer" then
    if it.older then return "Older version", "gold" end
    if str(it.blocked) ~= "" then return "Blocked", "danger" end
    return nil
  end
  local state = str(it.state)
  if tab == "find" then
    if state == "installed" then return "Installed", "good" end
    if state == "manual" then return "In your folders", "muted" end
    if state == "update" then return "Update: " .. str(it.version), "gold" end
    if state == "unavailable" then return "Not available", "danger" end
    return "Not installed", "muted"
  end
  if ctx.pendingRemoval(it) then return "Removal requested", "gold" end
  if state == "failed" then return "Failed", "danger" end
  if state == "blocked" then return "Blocked", "danger" end
  if ctx.hasUpdate(it) then return str(it.newVersion) .. " is out", "gold" end
  if it.switchable == true and it.enabled == false then return "Off", "faint" end
  if it.group == "server" then return "Always on", "muted" end
  return "On", "good"
end

D.statusOf = statusOf

local function sizeText(bytes)
  if not bytes or bytes <= 0 then return nil end
  if bytes >= 1048576 then return string.format("%.1f MB", bytes / 1048576) end
  return string.format("%.0f KB", math.max(1, bytes / 1024))
end

-- A kind icon in simple shapes (a plug, a wrench, a pair of arrows, a page), `design` design pixels square, at x, y
-- in screen coordinates, in `colour`.
local function kindIcon(kind, x, y, s, design, colour)
  local size = design * s
  local u = size / 40 -- the original 40-pixel drawing's scale
  local A = colour or C.accent
  ui.DrawRectFilled(x, y, x + size, y + size, C.frame[1], C.frame[2], C.frame[3], 1, 6 * u)
  local cx, cy = x + size / 2, y + size / 2
  local k = size / 4
  local stroke = math.max(1, 2 * u)
  if kind == "plugin" then
    ui.DrawLine(cx - k / 2, y + 6 * u, cx - k / 2, cy, A[1], A[2], A[3], 1, stroke)
    ui.DrawLine(cx + k / 2, y + 6 * u, cx + k / 2, cy, A[1], A[2], A[3], 1, stroke)
    ui.DrawCircle(cx, cy + k / 3, k, A[1], A[2], A[3], 1, stroke)
  elseif kind == "tool" then
    ui.DrawLine(cx - k, cy + k, cx + k, cy - k, A[1], A[2], A[3], 1, stroke)
    ui.DrawCircleFilled(cx + k, cy - k, 3 * u, A[1], A[2], A[3], 1)
  elseif kind == "upscaler" then
    ui.DrawLine(x + 8 * u, y + 8 * u, cx, cy, A[1], A[2], A[3], 1, stroke)
    ui.DrawLine(x + size - 8 * u, y + size - 8 * u, cx, cy, A[1], A[2], A[3], 1, stroke)
  else
    local thin = math.max(1, u)
    ui.DrawRect(cx - k, y + 8 * u, cx + k, y + size - 8 * u, A[1], A[2], A[3], 1, 2 * u, thin)
    ui.DrawLine(cx - k / 2, cy - 2 * u, cx + k / 2, cy - 2 * u, A[1], A[2], A[3], 1, thin)
    ui.DrawLine(cx - k / 2, cy + 3 * u, cx + k / 2, cy + 3 * u, A[1], A[2], A[3], 1, thin)
  end
end

-- One list line, wrapped at the current wrap position: its marker at the left and the text after LIST_ROOM. mode is
-- "strong" (a gold "!" in C.gold, text in C.text), "perm" (a dot in C.muted, text in C.text) or "bullet" (a dot in
-- C.text, text in C.text).
local function listLine(text, mode)
  local s = ctx.getScale()
  local x, y = ui.GetCursorPos()
  local lh = select(2, ui.CalcTextSize("Ag"))
  if mode == "strong" then
    ui.TextColored(C.gold[1], C.gold[2], C.gold[3], 1, "!")
  else
    local col = mode == "perm" and C.muted or C.text
    local sx, sy = ui.GetCursorScreenPos()
    ui.DrawCircleFilled(sx + 4 * s, sy + lh / 2, 2.5 * s, col[1], col[2], col[3], col[4] or 1)
  end
  ui.SetCursorPos(x + LIST_ROOM * s, y)
  ui.TextColored(C.text[1], C.text[2], C.text[3], 1, text)
end

local function bullets(list, mode)
  for _, line in ipairs(list or {}) do listLine(line, mode or "bullet") end
end

-- What it may do: the strong permissions first under "Pay attention", then the others under "Also"; without strong
-- ones just the list. heads is false for Find servers' card, whose old layout keeps just the list with the new colours.
local function caps(list, strong, heads)
  local set = {}
  local strongList = strong or {}
  local hasStrong = #strongList > 0
  local others = false
  for _, c in ipairs(list or {}) do
    local isStrong = false
    for _, sc in ipairs(strongList) do
      if sc == c then isStrong = true; break end
    end
    if not isStrong then others = true; break end
  end
  if hasStrong and heads ~= false then
    ui.TextColored(C.gold[1], C.gold[2], C.gold[3], 1, "Pay attention")
  end
  if hasStrong then
    for _, c in ipairs(strongList) do
      set[c] = true
      listLine(c, "strong")
    end
  end
  if hasStrong and others and heads ~= false then
    ui.TextColored(C.muted[1], C.muted[2], C.muted[3], 1, "Also")
  end
  for _, c in ipairs(list or {}) do
    if not set[c] then listLine(c, "perm") end
  end
end

-- The M.Offer card (Find servers) still draws its warning in gold; the pane puts it in the permissions box.
local function warnGold(kind)
  local text = kindWarning(kind)
  if text then ui.TextColored(C.gold[1], C.gold[2], C.gold[3], 1, text) end
end

-- ---------------------------------------------------------------- boxes
-- The state's item key and box heights (st.boxH keyed by id, item key and pane width). Cleared when the picked item
-- changes, so a box's old height cannot be reused or let it grow.
local function clearBoxes(key)
  local st = ctx.state
  if st.detailKey ~= key then
    st.detailKey = key
    st.boxH = {}
  end
end

local function boxGap(s)
  local x, y = ui.GetCursorPos()
  ui.SetCursorPos(x, y + BOX_GAP * s)
end

local function shiftDown(amount)
  local x, y = ui.GetCursorPos()
  ui.SetCursorPos(x, y + amount)
end

-- A box: the background from the height measured last frame, the content inset by BOX_PAD on all sides, then the
-- content's height measured. The wrap edge and content width are the box's inner width.
local function box(id, s, drawInner)
  local st = ctx.state
  local boxW = ui.GetContentRegionAvail()
  local lx, ly = ui.GetCursorPos()
  local x0s, y0s = ui.GetCursorScreenPos()
  local entry = st.boxH[id]
  local key = st.detailKey
  local h = nil
  if entry and entry.item == key and entry.width == boxW then h = entry.h end
  if h then
    local f = C.frame
    ui.DrawRectFilled(x0s, y0s, x0s + boxW, y0s + h, f[1], f[2], f[3], BOX_ALPHA, BOX_RADIUS * s)
  end
  local pad = BOX_PAD * s
  local innerW = math.max(1, boxW - 2 * pad)
  ui.SetCursorPos(lx + pad, ly + pad)
  ui.Indent(pad)
  ui.PushTextWrapPos(lx + pad + innerW)
  drawInner(innerW, boxW)
  local _, cy = ui.GetCursorPos()
  local gap = ctx.itemGap * s
  local contentH = math.max(0, (cy - (ly + pad)) - gap)
  ui.PopTextWrapPos()
  ui.Unindent(pad)
  local newH = contentH + 2 * pad
  if entry then
    entry.item, entry.width, entry.h = key, boxW, newH
  else
    st.boxH[id] = { item = key, width = boxW, h = newH }
  end
  ui.SetCursorPos(lx, ly + newH)
  ui.Dummy(0, 0)
  ui.SetCursorPos(lx, ly + newH)
end

-- ---------------------------------------------------------------- header
local function drawStatusLabel(text, token, x, y, s)
  local col = C[token] or C.muted
  local font = T.font.normal
  local tw, th = T.TextSize(text, font)
  local w = tw + 2 * STATUS_PAD_X * s
  local h = th + 2 * STATUS_PAD_Y * s
  ui.DrawRectFilled(x, y, x + w, y + h, col[1], col[2], col[3], STATUS_ALPHA, STATUS_RADIUS * s)
  T.Text(x + STATUS_PAD_X * s, y + STATUS_PAD_Y * s, text, col, font)
  return w, h
end

local function authorLine(it, lineW)
  local by = str(it.author) ~= "" and (" by " .. it.author) or ""
  local byLine = ctx.kindLabel(it) .. by
  local name = str(it.title) ~= "" and str(it.name) or ""
  if name == "" then
    local shown = ctx.fitRoom(byLine, lineW, T.font.normal)
    P.Muted(shown)
    if shown ~= byLine then P.Tip(byLine) end
    return
  end
  local suffix = " · " .. name
  local suffixW = T.TextSize(suffix, T.font.normal)
  local full = byLine .. suffix
  if suffixW <= lineW then
    local prefixShown = ctx.fitRoom(byLine, lineW - suffixW, T.font.normal)
    if prefixShown ~= "" then
      P.Muted(prefixShown .. suffix)
      if prefixShown ~= byLine then P.Tip(full) end
      return
    end
  end
  -- even cut, the short name cannot share the line: it goes on its own line below, whole
  local cut = ctx.fitRoom(byLine, lineW, T.font.normal)
  if cut ~= "" then P.Muted(cut) end
  if cut ~= byLine then P.Tip(full) end
  P.Muted(name)
end

local function header(it, s, tab)
  local x, y = ui.GetCursorScreenPos()
  local color = ctx.kindColor(it.kind)
  kindIcon(it.kind, x, y, s, ICON, color)
  ui.Dummy(ICON * s, ICON * s)
  ui.SameLine(0, 12 * s)
  local lineW = ui.GetContentRegionAvail()
  local stText, stToken = statusOf(it, tab)
  local labelW, labelH = 0, 0
  if stText then
    local tw, th = T.TextSize(stText, T.font.normal)
    labelW = tw + 2 * STATUS_PAD_X * s
    labelH = th + 2 * STATUS_PAD_Y * s
  end
  local title = str(it.title) ~= "" and it.title or str(it.name)
  local beside = stText ~= nil and (lineW - labelW - STATUS_GAP * s >= TITLE_ROOM * s)
  local titleWrapW = beside and (lineW - labelW - STATUS_GAP * s) or lineW
  local textScreenX, textScreenY = ui.GetCursorScreenPos()
  ui.BeginGroup()
  local lx = ui.GetCursorPos()
  ui.PushFont(T.font.large)
  ui.PushStyleColor(ui.Col.Text, C.text[1], C.text[2], C.text[3], 1)
  ui.PushTextWrapPos(lx + math.max(1, titleWrapW))
  ui.TextWrapped(title)
  ui.PopTextWrapPos()
  ui.PopStyleColor()
  ui.PopFont()
  authorLine(it, lineW)
  if stText and not beside then
    local sx, sy = ui.GetCursorScreenPos()
    drawStatusLabel(stText, stToken, sx, sy, s)
    ui.Dummy(labelW, labelH)
  end
  ui.EndGroup()
  if stText and beside then
    drawStatusLabel(stText, stToken, textScreenX + lineW - labelW, textScreenY + 2 * s, s)
  end
end

-- ---------------------------------------------------------------- facts
local function factCell(key, value)
  if value == nil or value == "" then return nil end
  return { key = key, value = value }
end

local function sourceCell(source, signed)
  local text = str(source)
  if text == "" then return nil end
  return { key = "Source", value = text, full = true, warn = signed == false and NOT_SIGNED or nil }
end

local function needsCell(needs)
  if #(needs or {}) == 0 then return nil end
  return { key = "Needs", needs = needs, full = false }
end

local function checkboxCell(r)
  return { key = "Updates", type = "checkbox", value = r.autoUpdate == true, name = r.name, full = false }
end

local function cellNaturalWidth(cell, s)
  if cell.type == "checkbox" then
    local tw = T.TextSize("Update by itself", T.font.normal)
    local _, th = T.TextSize("Ag", T.font.normal)
    return tw + th + 4 * s
  end
  if cell.needs then
    local w = 0
    for _, line in ipairs(cell.needs) do
      local tw = T.TextSize(line, T.font.normal)
      if tw > w then w = tw end
    end
    return w + LIST_ROOM * s
  end
  return T.TextSize(cell.value, T.font.normal)
end

-- One facts cell at local x, y, cw wide. Returns its height. cellX - innerLeft is the indent room for wrapped lines.
local function drawFactCell(cell, cellX, y, innerLeft, cw, s)
  local offset = cellX - innerLeft
  if offset > 0 then ui.Indent(offset) end
  local height = 0
  if cell.type == "checkbox" then
    ui.SetCursorPos(cellX, y)
    local v, changed = ui.Checkbox("Update by itself", cell.value)
    if changed then ctx.loginDo("addonAuto", cell.name, v) end
    local _, cy = ui.GetCursorPos()
    height = math.max(0, cy - y - ctx.itemGap * s)
  else
    ui.SetCursorPos(cellX, y)
    local sx, sy = ui.GetCursorScreenPos()
    local capFont = T.font.small
    local _, capH = T.TextSize(cell.key, capFont)
    T.Text(sx, sy, cell.key, C.muted, capFont)
    local valueY = y + capH + CAPTION_GAP * s
    local bottom = valueY
    if cell.needs then
      ui.SetCursorPos(cellX, valueY)
      ui.PushTextWrapPos(cellX + cw)
      bullets(cell.needs, "bullet")
      local _, cy = ui.GetCursorPos()
      bottom = cy - ctx.itemGap * s
      ui.PopTextWrapPos()
    elseif cell.value ~= "" then
      ui.SetCursorPos(cellX, valueY)
      ui.PushTextWrapPos(cellX + cw)
      ui.TextColored(C.text[1], C.text[2], C.text[3], 1, cell.value)
      local _, cy = ui.GetCursorPos()
      bottom = cy - ctx.itemGap * s
      ui.PopTextWrapPos()
    end
    if cell.warn then
      local warnY = bottom + SIGN_GAP * s
      ui.SetCursorPos(cellX, warnY)
      ui.PushTextWrapPos(cellX + cw)
      ui.TextColored(C.gold[1], C.gold[2], C.gold[3], 1, cell.warn)
      local _, cy = ui.GetCursorPos()
      bottom = cy - ctx.itemGap * s
      ui.PopTextWrapPos()
    end
    height = math.max(0, bottom - y)
  end
  if offset > 0 then ui.Unindent(offset) end
  return height
end

-- The facts grid: two columns filled left to right, a value that does not fit a half takes the full width, Source
-- always does and is last; below FACT_MIN_TWO one column.
local function drawFacts(cells, s, innerW, boxW)
  local lx, ly = ui.GetCursorPos()
  local oneCol = boxW < FACT_MIN_TWO * s
  local colW = oneCol and innerW or (innerW - FACT_GAP_X * s) / 2
  for _, cell in ipairs(cells) do
    if not oneCol and not cell.full and cellNaturalWidth(cell, s) > colW then cell.full = true end
  end
  local y = 0
  local i = 1
  while i <= #cells do
    local row = {}
    if oneCol or cells[i].full then
      row[1] = cells[i]
      i = i + 1
    else
      row[1] = cells[i]
      if i + 1 <= #cells and not cells[i + 1].full then
        row[2] = cells[i + 1]
        i = i + 2
      else
        i = i + 1
      end
    end
    local rowH = 0
    for ci, cell in ipairs(row) do
      local cx = (ci == 1) and 0 or (colW + FACT_GAP_X * s)
      local cw = (oneCol or cell.full) and innerW or colW
      local h = drawFactCell(cell, lx + cx, ly + y, lx, cw, s)
      if h > rowH then rowH = h end
    end
    y = y + rowH + FACT_GAP_Y * s
  end
  local contentH = math.max(0, y - FACT_GAP_Y * s)
  ui.SetCursorPos(lx, ly + contentH)
  ui.Dummy(0, 0)
end

-- A facts box, when there is a cell.
local function factsBox(id, cells, s)
  if #cells == 0 then return false end
  box(id, s, function(innerW, boxW) drawFacts(cells, s, innerW, boxW) end)
  return true
end

-- ---------------------------------------------------------------- permissions
local function preparePermissions(opts)
  local kind = opts.kind
  local noPerm = NO_PERM[kind] == true
  local capsList = (not noPerm and opts.caps) or {}
  local showCaps = #capsList > 0
  local showEmpty = not noPerm and not showCaps and opts.emptyText ~= nil and opts.emptyText ~= ""
  local showHeading = opts.heading ~= nil and (showCaps or showEmpty or (opts.alwaysHeading and not noPerm))
  local needs = opts.needs or {}
  local showNeeds = #needs > 0
  local warning = kindWarning(kind)
  if not showHeading and not showCaps and not showEmpty and not showNeeds and not warning then return nil end
  local alone = not showHeading and not showCaps and not showEmpty and not showNeeds
  return {
    heading = showHeading and opts.heading or nil,
    caps = capsList,
    strong = opts.strongCaps,
    emptyText = showEmpty and opts.emptyText or nil,
    needs = needs,
    showNeeds = showNeeds,
    needsHeading = opts.needsHeading,
    warning = warning,
    warningAlone = alone,
  }
end

local function drawPermissions(p, s)
  if p.heading then ui.TextColored(C.heading[1], C.heading[2], C.heading[3], 1, p.heading) end
  if p.caps and #p.caps > 0 then caps(p.caps, p.strong) end
  if p.emptyText then ui.TextColored(C.faint[1], C.faint[2], C.faint[3], 1, p.emptyText) end
  if p.showNeeds then
    if p.needsHeading then ui.TextColored(C.muted[1], C.muted[2], C.muted[3], 1, p.needsHeading) end
    bullets(p.needs, "bullet")
  end
  if p.warning then
    if not p.warningAlone then shiftDown(WARN_GAP * s) end
    local col = p.warningAlone and C.text or C.muted
    ui.TextColored(col[1], col[2], col[3], 1, p.warning)
  end
end

local function permissionsBox(id, opts, s, gapBefore)
  local p = preparePermissions(opts)
  if not p then return false end
  if gapBefore then boxGap(s) end
  box(id, s, function() drawPermissions(p, s) end)
  return true
end

-- ---------------------------------------------------------------- notices and descriptions
local function description(text, s)
  if str(text) == "" then return end
  ui.TextWrapped(text)
  shiftDown(0.5 * ctx.itemGap * s)
end

local function rowNotice(r)
  if ctx.pendingRemoval(r) then
    P.Muted((r.removalKept and "Kept installed. Removal requested by " or "Removal requested by ") .. str(r.source))
    ui.TextWrapped(r.removalReason)
  end
  if ctx.hasUpdate(r) and #(r.newCaps or {}) > 0 then
    P.Muted("It also wants to:")
    bullets(r.newCaps)
  end
  if #(r.modified or {}) > 0 then P.Faint(string.format("You changed %d of its files.", #r.modified)) end
  local hidden = ctx.hasUpdate(r) and ("Version " .. str(r.newVersion) .. " is out.") or nil
  if str(r.stateText) ~= "" and str(r.stateText) ~= hidden then
    local col = (r.state == "failed" or r.state == "blocked") and C.danger or C.accent
    ui.TextColored(col[1], col[2], col[3], 1, r.stateText)
  end
end

local function onThisServer(r)
  if str(r.note) ~= "" then return r.note end
  if r.switchable == true and r.enabled == false then return "Turned off" end
  if r.group == "server" then return "Always on here" end
  return nil
end

local function rowCells(r)
  local cells = {}
  local function add(cell) if cell then cells[#cells + 1] = cell end end
  add(factCell("On this server", onThisServer(r)))
  add(factCell("Version", r.version))
  if r.group == "installed" then add(checkboxCell(r)) end
  add(needsCell(r.needs))
  add(sourceCell(r.source, r.signed))
  return cells
end

local function storeCells(it)
  local cells = {}
  local function add(cell) if cell then cells[#cells + 1] = cell end end
  add(factCell("Version", it.version))
  add(factCell("Made for", it.worlds))
  add(needsCell(it.needs))
  add(factCell("Size", sizeText(it.size)))
  add(factCell("Needs Hailstone", it.minClient))
  add(sourceCell(it.source, it.signed))
  return cells
end

local function offerCells(o)
  local cells = {}
  local function add(cell) if cell then cells[#cells + 1] = cell end end
  add(factCell("Version", o.version))
  add(factCell("Installed now", o.installedVersion))
  local signed = nil
  if str(o.key) == "" then signed = false end
  add(sourceCell(o.source, signed))
  return cells
end

local function rowPermissions(r)
  return {
    kind = r.kind, caps = r.caps, strongCaps = r.strongCaps, heading = "What it may do",
    emptyText = r.group == "installed" and NO_PERMS_TEXT or nil,
  }
end

local function storePermissions(it)
  return {
    kind = it.kind, caps = it.caps, strongCaps = it.strongCaps, heading = "What it may do",
  }
end

local function offerPermissions(o)
  return {
    kind = o.kind, caps = o.caps, strongCaps = o.strongCaps, heading = "It asks to:", alwaysHeading = true,
    needs = o.needs, needsHeading = "Other add-ons:",
  }
end

-- ---------------------------------------------------------------- pane entries
function D.Row(r, s, tab, key)
  clearBoxes(key)
  header(r, s, tab)
  description(r.description, s)
  rowNotice(r)
  local facts = factsBox("##addonfacts", rowCells(r), s)
  permissionsBox("##addonpermissions", rowPermissions(r), s, facts)
end

function D.Store(it, s, tab, key)
  clearBoxes(key)
  header(it, s, tab)
  description(it.description, s)
  if it.state == "unavailable" then
    ui.TextColored(C.danger[1], C.danger[2], C.danger[3], 1, str(it.problem))
  elseif it.state == "manual" then
    P.Faint("One of this name is in your folders already.")
  end
  if it.autoload then ui.TextWrapped("Starts automatically when enabled. Manage it on the Installed tab.") end
  local facts = factsBox("##addonfacts", storeCells(it), s)
  permissionsBox("##addonpermissions", storePermissions(it), s, facts)
end

-- What an update does to the installed version that only the offer knows: new permissions, and changed files it replaces.
local function updateNotes(o)
  if #(o.newCaps or {}) > 0 then
    ui.TextColored(C.gold[1], C.gold[2], C.gold[3], 1, "New since the version you have:")
    bullets(o.newCaps)
  end
  if #(o.modified or {}) > 0 then
    ui.TextColored(C.gold[1], C.gold[2], C.gold[3], 1,
      string.format("You changed %d of its files: installing replaces them.", #o.modified))
  end
end

function D.OfferPane(o, s, key, changed)
  clearBoxes(key)
  header(o, s, "offer")
  description(o.description, s)
  if str(o.neededBy) ~= "" and o.neededByServer then
    P.Faint(o.neededBy .. " requires it to play there.")
  elseif str(o.neededBy) ~= "" then
    P.Faint(o.neededBy .. " names it: install it only if you want it too.")
  end
  if o.autoload then ui.TextWrapped("Starts automatically when enabled. Manage it on the Installed tab.") end
  if changed then
    ui.TextColored(C.gold[1], C.gold[2], C.gold[3], 1, "This changed since you looked: check it and press Install.")
  end
  local facts = factsBox("##addonfacts", offerCells(o), s)
  local perms = permissionsBox("##addonpermissions", offerPermissions(o), s, facts)
  local hasOutside = str(o.key) == "" or str(o.bundled) ~= "" or o.older or str(o.blocked) ~= ""
    or #(o.newCaps or {}) > 0 or #(o.modified or {}) > 0
  if (facts or perms) and hasOutside then shiftDown(ctx.itemGap * s) end
  if str(o.key) == "" then
    ui.TextColored(C.gold[1], C.gold[2], C.gold[3], 1, NOT_SIGNED_NOTE)
  end
  if str(o.bundled) ~= "" then ui.TextWrapped(o.bundled) end
  updateNotes(o)
  if o.older then
    ui.TextColored(C.gold[1], C.gold[2], C.gold[3], 1, string.format(
      "This is an older version than the one installed (%s): installing it goes back to %s.",
      str(o.installedVersion), str(o.version)))
  end
  if str(o.blocked) ~= "" then
    ui.TextColored(C.danger[1], C.danger[2], C.danger[3], 1, o.blocked)
  end
end

-- ---------------------------------------------------------------- Find servers' card (M.Offer)
-- The offer's first lines, for Find servers' card only: its layout stays as it was.
local function offerIntro(o)
  P.Faint(string.format("Version %s, from %s", str(o.version), str(o.source)))
  if str(o.description) ~= "" then ui.TextWrapped(o.description) end
  if o.autoload then ui.TextWrapped("Starts automatically when enabled. Manage it on the Installed tab.") end
  if str(o.installedVersion) ~= "" then P.Faint("Installed now: " .. o.installedVersion) end
end

-- The offer's body for Find servers' card: layout as before; only the key line and the caps' colours change.
local function offerBody(o)
  if str(o.neededBy) ~= "" and o.neededByServer then P.Faint(o.neededBy .. " requires it to play there.")
  elseif str(o.neededBy) ~= "" then P.Faint(o.neededBy .. " names it: install it only if you want it too.") end
  if o.kind ~= "tool" and o.kind ~= "upscaler" and o.kind ~= "ui" then
    ui.Text("It asks to:")
    caps(o.caps, o.strongCaps, false)
  end
  if o.needs and #o.needs > 0 then
    ui.Text("Other add-ons:")
    bullets(o.needs)
  end
  if str(o.key) == "" then
    ui.TextColored(C.gold[1], C.gold[2], C.gold[3], 1, NOT_SIGNED_NOTE)
  end
  warnGold(o.kind)
  if str(o.bundled) ~= "" then ui.TextWrapped(o.bundled) end
  updateNotes(o)
  if o.older then
    ui.TextColored(C.gold[1], C.gold[2], C.gold[3], 1, string.format(
      "This is an older version than the one installed (%s): installing it goes back to %s.",
      str(o.installedVersion), str(o.version)))
  end
  if str(o.blocked) ~= "" then
    ui.TextColored(C.danger[1], C.danger[2], C.danger[3], 1, o.blocked)
  end
end

D.OfferIntro = offerIntro
D.OfferBody = offerBody

return D
