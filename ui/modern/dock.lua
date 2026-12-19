-- The window dock: a HUD frame with a button for each dialog sent to it (lib/hud.lua: the roll-up button beside a
-- dialog's close box, a double click on its title bar, or its menu's "Send to dock"). A click on a button brings that
-- dialog back where it was, in front; the small X at its right closes that window. Off until it is switched on in Options > Windows (hud.dock). Shown while something is docked, and in layout mode so it can be placed; moved,
-- scaled, sized and locked as the other frames are.
-- The buttons are all one width (the widest title's, within limits) and fill a grid: one row if it fits until the player sizes
-- the dock, then as many columns as the width the player gave holds, and as many rows as they need. The dock is
-- drawn as large as its buttons: the player's width is the most it takes, so a few buttons make a small dock.
local hud = dofile("lib/hud.lua")
local T = hud.T
local C = T.color
local KEY = "WindowDock"
local FONT = T.font.small
-- design pixels: the padding, the gap between buttons, a button's height and side padding, the narrowest and widest
-- button, the empty strip's width (layout mode), and a button's close box and the room it takes at the right
local PAD, GAP, BUTTON_H, SIDE, CELL_MIN, CELL_MAX, EMPTY_W = 4, 4, 20, 10, 80, 180, 120
local CLOSE, CLOSE_W = 14, 18

-- The button width the labels ask for (design pixels), worked out when the list or the display's scale changes.
local measured = { rev = -1, uiScale = -1, cell = CELL_MIN, cols = 1, colsRev = -1 }
local function cellWidth(list)
  local uiScale = ui.GetIO().uiScale or 1
  if measured.rev == list.rev and measured.uiScale == uiScale then return measured.cell end
  local widest = 0
  for _, e in ipairs(list) do
    -- (measured outside the frame, at the display's scale alone: design pixels once divided by it)
    widest = math.max(widest, T.TextSize(e.title, FONT) / uiScale)
    e.hit, e.closeHit = "##dock." .. e.id, "##dockx." .. e.id
    e.close = e.close or function() hud.DockClose(e.id) end -- (made once an entry: CloseX's callback)
    e.fitW = nil
  end
  measured.rev, measured.uiScale = list.rev, uiScale
  measured.cell = math.max(CELL_MIN, math.min(CELL_MAX, widest + 2 * SIDE + CLOSE_W))
  return measured.cell
end

-- Columns and rows for n buttons in a dock `width` design pixels wide.
local function grid(n, width, cell)
  -- (+ 0.01: an exact fit, the unsized dock's, stays one row through the float error of a fractional scale)
  local cols = math.max(1, math.min(n, (width - 2 * PAD + GAP + 0.01) // (cell + GAP)))
  return cols, (n + cols - 1) // cols
end
local function heightFor(rows) return 2 * PAD + rows * BUTTON_H + (rows - 1) * GAP end

local OPTS = {
  hudKey = KEY,
  shown = function() return #hud.DockEntries() > 0 end,
  showOverride = function(shown, layout) return shown or layout end,
  excludeFromLayout = true,
  resizable = { CELL_MIN + 2 * PAD, heightFor(1) },
  -- the size before the player picks one: one row
  size = function()
    local list = hud.DockEntries()
    if #list == 0 then return EMPTY_W, heightFor(1) end
    local cell = cellWidth(list)
    return 2 * PAD + #list * cell + (#list - 1) * GAP, heightFor(1)
  end,
  -- the buttons' grid within the size the dock has (at least one button), and the dock as large as that grid
  grow = function(dw, _, s)
    local list = hud.DockEntries()
    if #list == 0 then return EMPTY_W, heightFor(1) end
    local cell = cellWidth(list)
    -- Saved widths are in design pixels, including after a resolution or scale change.
    dw = math.min(dw, ui.GetIO().width / s)
    local cols, rows = grid(#list, math.max(dw, cell + 2 * PAD), cell)
    -- (the grid is worked out here, from the design width, once: the frame's screen width is rounded, and dividing
    -- it by the scale again can fall just under a column's edge)
    measured.cols, measured.colsRev = cols, list.rev
    return 2 * PAD + cols * cell + (cols - 1) * GAP, heightFor(rows)
  end,
  -- left of the menu button in the bottom right corner
  place = function(W, H, w, h, s) return W - w - 70 * s, H - h - 12 * s end,
}

local function draw(x, y, w, h, s)
  local list = hud.DockEntries()
  local _, th = T.TextSize("Ag", FONT)
  if #list == 0 then
    T.Text(x + w / 2, y + (h - th) / 2, "Window dock", C.muted, FONT, "center")
    return
  end
  -- (an entry that came in after this frame's size and grow: drawn from the next frame)
  if measured.rev ~= list.rev or measured.colsRev ~= list.rev then return end
  local cols, cw = measured.cols, measured.cell
  local A = C.accent
  local i = 0
  for _, e in ipairs(list) do
    if hud.DockLive(e.id) then
      local col, row = i % cols, i // cols
      i = i + 1
      local bx = x + (PAD + col * (cw + GAP)) * s
      local y0 = y + (PAD + row * (BUTTON_H + GAP)) * s
      local bw, y1 = cw * s, y0 + BUTTON_H * s
      if e.fitW ~= bw then e.label, e.fitW = T.Fit(e.title, bw - (2 * SIDE + CLOSE_W) * s, FONT), bw end
      local clicked = T.Hit(e.hit, bx, y0, bx + bw, y1)
      local dragged = hud.DragItem()
      local over, active = ui.IsItemHovered(), ui.IsItemActive()
      local fill = active and 0.40 or over and 0.30 or 0.14
      ui.DrawRectFilled(bx, y0, bx + bw, y1, A[1], A[2], A[3], fill, 4 * s)
      ui.DrawRect(bx, y0, bx + bw, y1, A[1], A[2], A[3], over and 0.9 or 0.35, 4 * s, 1)
      T.Text(bx + (bw - CLOSE_W * s) / 2, y0 + (y1 - y0 - th) / 2, e.label, C.text, FONT, "center")
      if over and not dragged then ui.SetTooltip("Bring back " .. e.title) end
      if clicked and not dragged then hud.DockRestore(e.id) end
      -- the close box, over the button's right end: it keeps the hover (no overlap), also from the frame's corner
      -- grip drawn after it
      local cs = CLOSE * s
      hud.CloseX(e.closeHit, bx + bw - (CLOSE_W - CLOSE) / 2 * s - cs, y0 + (y1 - y0 - cs) / 2, cs, e.close, false)
      if ui.IsItemHovered() then ui.SetTooltip("Close " .. e.title) end
    end
  end
  -- An entry's dialog can stop being drawn with nothing the dock reads changing (its script stopped, or closed it
  -- without asking hud.Dialog): look again in a second.
  ui.RedrawIn(1)
end

ui.window("Window Dock", function()
  -- Options > Windows > Window Dock (hud.dock "1"; off by default): off, dialogs roll up to their title bars
  if ui.GetSetting("hud.dock") ~= "1" then
    hud.DockClear()
    return
  end
  if not hs.UI.session.InGame() then return end
  hud.Window(nil, "Window Dock", OPTS, draw)
end)
