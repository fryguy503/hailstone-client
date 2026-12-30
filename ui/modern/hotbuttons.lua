-- The Modern action bars use the stock slot, page and drag/drop actions, with geometry shared by the manager.
local API = hs.UI
local hud = dofile("lib/hud.lua")
local layout = dofile("lib/hotbar_layout.lua")
local Fade = dofile("lib/idle_fade.lua")
local tiles = dofile("lib/hotbar_tiles.lua")
local diagnostics = dofile("lib/key_diagnostic_target.lua")
local state = dofile("lib/hotbar_manager_state.lua")
local binds = dofile("lib/hotbar_manager_bindings.lua")
local actions = dofile("lib/hotbar_manager_actions.lua")
local snap = dofile("lib/snap.lua")
local T, C = hud.T, hud.T.color
local linkedFade = hud.NewFadeGroup()
local SLOT_COUNT = 12
local PANEL = { radius = 6 }
local labelFrame, labelCount = -1, 0
local labels, labelXs, labelYs = {}, {}, {}

local function clamp(value, low, high) return math.min(math.max(value, low), high) end

local function overlaps(body, x, y, w, h)
  return x < body.x + body.w and x + w > body.x and y < body.y + body.h and y + h > body.y
end

local function labelFree(x, y, w, h, toolbar)
  if toolbar and overlaps(toolbar, x, y, w, h) then return false end
  for i = 1, labelCount do
    if overlaps(labels[i], x, y, w, h) then return false end
  end
  return true
end

local function addLabelEdges(other, nx, ny, w, h, gap, maxX, maxY)
  labelXs[nx + 1] = clamp(other.x - w - gap, 0, maxX)
  labelXs[nx + 2] = clamp(other.x + other.w + gap, 0, maxX)
  labelYs[ny + 1] = clamp(other.y - h - gap, 0, maxY)
  labelYs[ny + 2] = clamp(other.y + other.h + gap, 0, maxY)
  return nx + 2, ny + 2
end

-- The labels never change the size or position of the bar that owns them. Shift them aside if other labels
-- or the placement controls occupy the preferred rectangle.
local function labelPosition(x, y, w, h, labelW, labelH, s, inPlacement)
  local io = ui.GetIO()
  local gap = math.max(1, math.floor(4 * s + 0.5))
  local maxX, maxY = io.width - labelW, io.height - labelH
  local above, below = y - labelH - gap, y + h + gap
  local preferredY = above >= 0 and above or below <= maxY and below or y
  local px, py = clamp(x, 0, maxX), clamp(preferredY, 0, maxY)
  if not inPlacement then return px, py end

  local frame = ui.MemoFrame()
  if frame ~= labelFrame then labelFrame, labelCount = frame, 0 end
  local toolbar = state.placementRect
  local resultX, resultY = px, py
  if not labelFree(px, py, labelW, labelH, toolbar) then
    labelXs[1], labelXs[2], labelXs[3], labelXs[4] = px, clamp(x + w - labelW, 0, maxX), 0, maxX
    labelYs[1], labelYs[2], labelYs[3] = py, clamp(above, 0, maxY), clamp(below, 0, maxY)
    labelYs[4], labelYs[5], labelYs[6] = clamp(y, 0, maxY), 0, maxY
    local nx, ny = 4, 6
    for i = 1, labelCount do
      nx, ny = addLabelEdges(labels[i], nx, ny, labelW, labelH, gap, maxX, maxY)
    end
    if toolbar then nx, ny = addLabelEdges(toolbar, nx, ny, labelW, labelH, gap, maxX, maxY) end
    local distance = math.huge
    for row = 1, ny do
      local cy = labelYs[row]
      for col = 1, nx do
        local cx = labelXs[col]
        local score = math.abs(cx - px) + math.abs(cy - py)
        if score < distance and labelFree(cx, cy, labelW, labelH, toolbar) then
          resultX, resultY, distance = cx, cy, score
        end
      end
    end
  end
  labelCount = labelCount + 1
  local rect = labels[labelCount]
  if not rect then rect = {} labels[labelCount] = rect end
  rect.x, rect.y, rect.w, rect.h = resultX, resultY, labelW, labelH
  return resultX, resultY
end

local function bar(index)
  local window = layout.window(index)
  local name = index == 1 and "Hotbuttons" or "Hotbuttons " .. index
  local label = "Hotbar " .. index
  local perRowKey = "hud.perRow." .. window
  local lockKey = "hud.lockLayout." .. window
  local frameFadeKey = "hud.fades." .. window

  local slotTiles = tiles.new()
  for i = 1, SLOT_COUNT do
    local id = tiles.ids[i]
    slotTiles[i].onRight = function(phase, outside)
      if state.mode then return end
      if phase == "rightheld" then API.hotbars.Click(window, id, "rightheld")
      elseif phase == "rightup" and not outside then API.hotbars.Click(window, id, "right") end
    end
  end

  local config, settings, context, placing, bindingMode, binding, shown, identified, barLabel, canPlace
  local geometry, resizeGeometry, resizeCandidate = {}, {}, {}
  local bindSlot, bindPage, bindBank
  local opts = { resizable = { 40, 40 }, lockLabel = "Lock bar position" }
  local appearance = {}
  local handleName = "###hotbar_placement_" .. index
  local handleDrag, resizeScale
  local watchedPage

  local function setShape(columns)
    if config.legacyColumns and not state.mode then
      ui.SetSetting(perRowKey, columns)
    else
      state.update(index, "rows", math.ceil(config.count / columns))
    end
  end

  opts.size = function(s)
    local io = ui.GetIO()
    resizeScale = s
    layout.geometry(config, config.count, s, io.width, io.height, geometry)
    return geometry.width, geometry.height
  end

  opts.onResize = function(w, h, dx, dy, startW, startH)
    -- Resolve the axis from the pointer, not the rectangle left by the previous frame's reflow. Use the press
    -- rectangle on the other axis to break ties when several arrangements have the same width or height.
    local horizontal = math.abs(dx) >= math.abs(dy)
    local main, other = horizontal and w or h, horizontal and startH or startW
    local io = ui.GetIO()
    local legacy = config.legacyColumns ~= nil
    local candidate = resizeCandidate
    candidate.scale, candidate.gap, candidate.spinner, candidate.rows = config.scale, config.gap, config.spinner, 1
    candidate.legacyColumns = nil
    local shape, mainDist, otherDist = nil, math.huge, math.huge
    for i = 1, config.count do
      if legacy then candidate.legacyColumns = i else candidate.rows = i end
      local size = layout.geometry(candidate, config.count, resizeScale, io.width, io.height, resizeGeometry)
      local primary = math.abs((horizontal and size.width or size.height) - main)
      local secondary = math.abs((horizontal and size.height or size.width) - other)
      if primary < mainDist or primary == mainDist and secondary < otherDist then
        shape, mainDist, otherDist = i, primary, secondary
      end
    end
    if legacy then
      if shape ~= geometry.cols then setShape(shape) end
    elseif shape ~= config.rows then
      state.update(index, "rows", shape)
    end
  end

  opts.locked = function() return state.positionLocked(index, placing) end
  opts.showOverride = function(stockShown, layoutMode)
    if bindingMode then return binding or shown end
    if placing then return config.enabled or state.selected == index end
    if not state.mode and not stockShown then return false end
    return (layoutMode and config.enabled) or shown
  end
  opts.position = function(x, y, W, H, w, h)
    if config.anchor == 0 then
      if binding and not shown and config.automaticPosition then
        -- An unslotted hidden bar must stay out of the stock stack, with its preview clear of the picker.
        return layout.origin(9, W, H, w, h, ui.GetIO().uiScale or 1)
      end
      if state.hasOverride(index, "x") then x = config.x end
      if state.hasOverride(index, "y") then y = config.y end
    else
      local uiScale = ui.GetIO().uiScale or 1
      x, y = layout.origin(config.anchor, W, H, w, h, uiScale)
      x, y = math.floor(x + config.x * uiScale + 1e-7), math.floor(y + config.y * uiScale + 1e-7)
    end
    return x, y
  end

  opts.useDefaultPosition = function()
    return config.automaticPosition and state.hasOverride(index, "automaticPosition")
  end

  opts.onMove = function(x, y, W, H, w, h)
    if not state.mode and config.anchor == 0 and not state.hasOverride(index, "x") and not state.hasOverride(index, "y") then
      return false
    end
    state.moveTo(index, x, y, W, H, w, h, ui.GetIO().uiScale or 1)
    return true
  end

  opts.moveGrid = function()
    local io = ui.GetIO()
    if io.shift then return end
    if placing or state.mode then return settings.snap and settings.snapSize * (io.uiScale or 1) or nil end
    return snap.Grid()
  end

  opts.onResetPosition = function()
    if config.anchor ~= 0 or state.hasOverride(index, "x") or state.hasOverride(index, "y") then
      state.resetPosition(index)
    end
  end

  opts.menu = function()
    if binds.available() and ui.MenuItem("Hotbar Manager") then state.open(index) end
    if ui.MenuItem("Lock bar buttons", config.buttonsLocked) then state.update(index, "buttonsLocked", not config.buttonsLocked) end
    if ui.MenuItem("Lock all positions", settings.positionsLocked) then state.setGlobal("positionsLocked", not settings.positionsLocked) end
    if ui.MenuItem("Lock all buttons", settings.buttonsLocked) then state.setGlobal("buttonsLocked", not settings.buttonsLocked) end
    local hardLock = state.hardLocked(index)
    if ui.MenuItem("Lock layout", hardLock) then ui.SetSetting(lockKey, hardLock and "0" or "1") end
    ui.BeginDisabled(opts.locked())
    ui.SetNextItemWidth(180)
    if config.legacyColumns then
      local columns, changed = ui.SliderInt("Buttons per row", geometry.cols, 1, config.count)
      if changed then setShape(columns) end
    else
      local rows, changed = ui.SliderInt("Rows", config.rows, 1, config.count)
      if changed then state.update(index, "rows", rows) end
    end
    ui.EndDisabled()
  end

  local function stepPage(delta)
    API.windows.ClickChild(window, delta < 0 and "HB_PageUpButton" or "HB_PageDownButton", "left")
  end

  local function hitSlot(i, bx, by, sz, navigating)
    if not navigating then return T.Hit(tiles.hits[i], bx, by, bx + sz, by + sz, false) end
    local wx, wy = ui.GetWindowPos()
    ui.SetCursorPos(bx - wx, by - wy)
    return ui.InvisibleButton(tiles.hits[i], sz, sz, ui.ButtonFlags.EnableNav)
  end

  local function placementInput(source, clicked, x, y, w, h)
    local io = ui.GetIO()
    local active, focused = ui.IsItemActive(), ui.IsItemFocused()
    if clicked or active or focused then state.selected = index end
    if not canPlace then return end

    local down, released = ui.IsMouseDown(ui.Mouse.Left), ui.IsMouseReleased(ui.Mouse.Left)
    local mx, my = ui.GetMousePos()
    if active and down and not handleDrag then
      handleDrag = { source = source, x = x, y = y, mouseX = mx, mouseY = my }
    end
    -- Use the bar's original rectangle and the full pointer displacement. A label may change sides near an
    -- edge or jump aside when it meets another label; its window position is never a drag input.
    local drag = handleDrag
    if drag and drag.source == source then
      if active and ui.IsMouseDragging(ui.Mouse.Left) then drag.moved = true end
      if drag.moved and (active or released) then
        local tx, ty = drag.x + mx - drag.mouseX, drag.y + my - drag.mouseY
        local grid = opts.moveGrid()
        if grid then
          tx, ty = snap.Axis(tx, w, io.width, grid), snap.Axis(ty, h, io.height, grid)
          snap.DrawGrid(grid, C.accent)
        end
        if tx ~= drag.lastX or ty ~= drag.lastY then
          state.moveTo(index, tx, ty, io.width, io.height, w, h, io.uiScale or 1)
          drag.lastX, drag.lastY = tx, ty
        end
      end
      if not down then handleDrag = nil end
    end
    if focused then
      ui.CaptureKeyboard()
      local step = opts.moveGrid() or 1
      local dx, dy = 0, 0
      if ui.IsKeyPressed(ui.Key.LeftArrow) then dx = -step end
      if ui.IsKeyPressed(ui.Key.RightArrow) then dx = step end
      if ui.IsKeyPressed(ui.Key.UpArrow) then dy = -step end
      if ui.IsKeyPressed(ui.Key.DownArrow) then dy = step end
      if dx ~= 0 or dy ~= 0 then state.moveTo(index, x + dx, y + dy, io.width, io.height, w, h, io.uiScale or 1) end
    end
  end

  local function identify(x, y, w, h, s)
    local io = ui.GetIO()
    local text = label .. (canPlace and " · Move" or placing and " · Locked" or "")
    local tw = T.TextSize(text, T.font.small)
    local bw = math.min(io.width, math.ceil(tw + 14 * s))
    local bh = math.min(io.height, math.ceil(22 * s))
    local bx, by = labelPosition(x, y, w, h, bw, bh, s, placing)
    local flags = ui.WindowFlags.NoDecoration | ui.WindowFlags.NoBackground | ui.WindowFlags.NoMove |
         ui.WindowFlags.NoSavedSettings | ui.WindowFlags.NoFocusOnAppearing | ui.WindowFlags.NoScrollWithMouse
    if not placing then flags = flags | ui.WindowFlags.NoInputs end
    ui.SetNextWindowPos(math.floor(bx), math.floor(by), ui.Cond.Always)
    ui.SetNextWindowSize(bw, bh, ui.Cond.Always)
    ui.PushStyleVar(ui.StyleVar.WindowPadding, 0, 0)
    ui.PushStyleVar(ui.StyleVar.WindowMinSize, 1, 1)
    ui.PushStyleVar(ui.StyleVar.WindowBorderSize, 0)
    local visible = ui.Begin(handleName, nil, flags)
    ui.PopStyleVar(3)
    if visible then
      bx, by = ui.GetWindowPos()
      ui.SetWindowFontScale(s / (io.uiScale or 1))
      if placing then
        ui.SetCursorPos(0, 0)
        local clicked = ui.InvisibleButton("##place_hotbar", bw, bh, ui.ButtonFlags.EnableNav)
        placementInput("label", clicked, x, y, w, h)
        if not canPlace and ui.IsItemHovered() then ui.SetTooltip("Unlock this frame’s layout to move it.") end
      end
      local active = state.selected == index or identified
      local fill = active and C.titleActive or C.title
      ui.DrawRectFilled(bx, by, bx + bw, by + bh, fill[1], fill[2], fill[3], 0.98, 4 * s)
      ui.DrawRect(bx, by, bx + bw, by + bh, C.accent[1], C.accent[2], C.accent[3], active and 0.9 or 0.45, 4 * s, 1)
      T.Text(bx + 7 * s, by + 3 * s, text, C.text, T.font.small)
      ui.SetWindowFontScale(1)
    end
    ui.End()
  end

  local function body(x, y, w, h, s)
    if barLabel then
      ui.PushStyleVar(ui.StyleVar.Alpha, 1)
      identify(x, y, w, h, s)
      ui.PopStyleVar()
    end
    local g = geometry
    layout.recordPosition(index, x, y, w, h)
    if canPlace then
      ui.SetCursorPos(0, 0)
      local clicked = ui.InvisibleButton("##place_body", w, h, ui.ButtonFlags.EnableNav)
      placementInput("body", clicked, x, y, w, h)
    end
    if config.frame or placing then T.Panel(x, y, x + w, y + h, s, PANEL) end
    if placing or binding or identified then
      local color = C.accent
      local selected = index == state.selected or binding or identified
      ui.PushStyleVar(ui.StyleVar.Alpha, 1)
      ui.DrawRect(x + 1, y + 1, x + w - 1, y + h - 1, color[1], color[2], color[3],
           selected and 0.96 or 0.55, 6 * s, selected and 2 * s or s)
      ui.PopStyleVar()
    end

    local paging = layout.paging(index)
    local page = bindPage or paging and paging.effectivePage
    if not page then
      local pageLabel = API.windows.Text(window, "HB_HorizontalCurrentPageLabel")
      page = tonumber(pageLabel) or 1
    end
    local normalInput = not placing and not bindingMode and not config.clickThrough and not hud.Unlocked()
    local previewActions = state.mode == "manager"
    tiles.pager(g, page, x, y, w, h, s, normalInput and stepPage or nil)
    local holding = normalInput and API.cursor.HoldingButton()
    local dragLocked = state.buttonsLocked(index, true)
    local altOwnsButton = not dragLocked and ui.GetIO().alt and state.buttonsLocked(index)
    local tooltips = config.tooltip and settings.tooltipPolicy ~= "Never" and
         (settings.tooltipPolicy ~= "Out of combat" or not context.combat)
    local sz = g.size * s
    local watch = opts.idleFade and opts.idleFade.fadeChange
    local changed = watchedPage ~= page
    -- outOfRange is worked out only while a cue shows it (each draw asks again: the host turns it off every frame)
    if API.hotbars.CheckRange then API.hotbars.CheckRange(settings.rangeCue ~= "None") end

    for i = 1, g.count do
      local t = slotTiles[i]
      local id = tiles.ids[i]
      local dx, dy = layout.cell(g, i, config.flipSlots, config.flipRows)
      local bx, by = x + dx * s, y + dy * s
      local info, sourceBar
      local into = layout.prepareSlot(t)
      if state.mode and API.hotbars.PageInfo then
        local sourcePage, sourceSlot
        sourceBar, sourcePage, sourceSlot = actions.source(index, page, i)
        if sourceBar or binding then
          info = API.hotbars.PageInfo(sourceBar or index, sourcePage or page, sourceSlot or i, into)
        end
      end
      if not info then info = API.hotbars.Info(window, id, into) end
      if watch then
        -- Compare the visible assignment. A cooldown can also toggle checked,
        -- and a scripted social can put a live counter in its label.
        local name = not info.lua and info.label
        if t.kind ~= info.kind or t.name ~= name or t.social ~= info.socialSlot or
            t.tex ~= info.tex or t.u0 ~= info.u0 or t.v0 ~= info.v0 then
          t.kind, t.name, t.social = info.kind, name, info.socialSlot
          t.tex, t.u0, t.v0 = info.tex, info.u0, info.v0
          changed = true
        end
      end
      local key
      if binding or config.keys then
        if binds.key then
          key = binds.key(index, i, bindBank)
        end
        if key == nil then key = API.windows.Text(window, id) end
      end
      tiles.tile(t, info, config, page, bx, by, sz, s, key, settings.rangeCue, placing or (binding and bindSlot == i))

      if binding then
        local clicked = hitSlot(i, bx, by, sz, true)
        if (clicked or ui.IsItemHovered() or ui.IsItemFocused()) and binds.hover then
          binds.hover(index, i, ui.IsItemHovered(), clicked)
        end
        if bindSlot == i then
          ui.PushStyleVar(ui.StyleVar.Alpha, 1)
          ui.DrawRect(bx, by, bx + sz, by + sz, C.accent[1], C.accent[2], C.accent[3], 1, 5 * s, 2 * s)
          ui.PopStyleVar()
        end
      elseif normalInput then
        if altOwnsButton and ui.IsMouseHoveringRect(bx, by, bx + sz, by + sz) then opts.altMove = false end
        local clicked = hitSlot(i, bx, by, sz, false)
        local item, hovered = ui.GetItemID(), ui.IsItemHovered()
        if info.kind ~= "empty" or config.grid then T.HoverFx(bx, by, bx + sz, by + sz, s, 6) end
        if tooltips and hovered then
          if info.social and info.tooltip ~= "" then ui.SetTooltip(info.tooltip)
          elseif info.label ~= "" then ui.SetTooltip(info.label) end
        end
        if previewActions and not dragLocked and not holding and info.kind ~= "empty" and
              ui.IsItemActive() and ui.IsMouseDragging(ui.Mouse.Left) then actions.drag(index, page, i) end
        local moving = previewActions and not holding and not dragLocked and actions.dragging()
        local overDrop = not dragLocked and (holding or moving) and
            ui.IsMouseHoveringRect(bx, by, bx + sz, by + sz) and
            ui.IsWindowHovered(ui.HoveredFlags.ChildWindows | ui.HoveredFlags.AllowWhenBlockedByActiveItem)
        local drop = overDrop and ui.IsMouseReleased(ui.Mouse.Left)
        if previewActions then
          if holding and not dragLocked and (overDrop or hovered) then
            if sourceBar then
              ui.SetTooltip("Apply or revert the pending button move first.")
            elseif drop or clicked then
              API.hotbars.Click(window, id, "left")
            end
          elseif moving then
            local from = actions.originIs(index, page, i)
            if drop then
              actions.drop(index, page, i)
            elseif overDrop or from then
              ui.DrawRect(bx, by, bx + sz, by + sz, C.accent[1], C.accent[2], C.accent[3], 1, 5 * s, 2 * s)
              if overDrop and not from then
                ui.SetTooltip("Move to " .. label .. " · Page " .. page .. " · Button " .. i)
              end
            end
          end
        else
          local pickedUp = not dragLocked and T.DragFrom(window, id)
          if drop or (clicked and not pickedUp and (not holding or not dragLocked) and
                (info.kind ~= "empty" or config.grid or holding)) then API.hotbars.Click(window, id, "left") end
          if ui.IsItemClicked(ui.Mouse.Right) and not ui.GetIO().alt then
            T.RightPressStart(item, t.onRight)
            T.TakeRightClick()
          end
          T.RightPressFrame(item, t.onRight, hovered)
        end
      end
    end
    if watch and watchedPage and changed then hud.FadeChanged(window) end
    watchedPage = watch and page
    local target = diagnostics.get()
    if target and target.bar == index and target.page == page and target.slot <= g.count
        and not (state.mode and actions.source(index, page, target.slot)) then
      local dx, dy = layout.cell(g, target.slot, config.flipSlots, config.flipRows)
      diagnostics.outline(C, x + dx * s, y + dy * s, sz, math.min(sz / 2, 6 * s), s)
    end
  end

  ui.window(name, function()
    if not API.session.InGame() then return end
    if not state.mode and not API.windows.Shown(window) then hud.ForgetFade(window); return end
    actions.tick()
    config, settings, context = state.bar(index), state.settings(), layout.context()
    placing = state.mode == "place"
    bindingMode = state.mode == "bind"
    local bindBar
    if bindingMode and binds.target then bindBar, bindSlot, bindPage, bindBank = binds.target() end
    binding = bindBar == index
    if not binding then bindSlot, bindPage, bindBank = nil, nil, nil end
    shown = layout.shown(config, context)
    identified = shown and state.mode == "manager" and state.identify == index
    barLabel = placing or identified
    canPlace = placing and not state.positionLocked(index, true)
    if not canPlace then handleDrag = nil end
    opts.panel = false
    opts.altMove = nil
    opts.inputs = canPlace or (not placing and (binding or (not bindingMode and not config.clickThrough)))
    opts.editorHandle = state.mode ~= nil
    opts.behindEditor = state.mode == "manager" or placing or bindingMode
    opts.excludeFromLayout = (placing or binding) and not shown
    appearance.editing = placing or (binding and not shown)
    opts.fadeActive = identified or binding
    appearance.opacity = state.hasOverride(index, "opacity") and config.opacity / 100 or nil
    appearance.fadeOpacity = state.hasOverride(index, "fadeOpacity") and config.fadeOpacity / 100 or nil
    appearance.fadeDelay = state.hasOverride(index, "fadeDelay") and config.fadeDelay / 1000 or nil
    local inherited = config.fadeMode == "Use global" and Fade.resolve(settings)
    opts.idleFade = Fade.resolve(config, inherited or false, inherited and T.Setting(frameFadeKey) == "1")
    opts.fadeGroup = settings.fadeTogether and inherited and linkedFade or nil
    opts.fadeOff = config.fadeMode == "Off"
    opts.appearance = appearance
    hud.Window(window, name, opts, body)
  end)
end

for index = 1, 10 do bar(index) end
