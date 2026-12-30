-- Shared views and geometry for the Modern HUD and the Hotbar Manager.
if modernHotbarLayout then return modernHotbarLayout end
local API = hs.UI
local L = {}
local lastPosition = {}
local DEFAULT_COUNT = 12

function L.slotRecord()
  return { info = {}, tint = {}, faceColor = {} }
end

-- The host clears these fields on a slot that does not use them. Keep the arrays with the caller so the next spell
-- or social can fill them again, and let the host still return nil for an absent field.
function L.prepareSlot(record)
  local info = record.info
  info.tint, info.color = record.tint, record.faceColor
  return info
end

function L.window(index)
  return index == 1 and "HotButtonWnd" or "HotButtonWnd" .. index
end

local function setting(name, fallback)
  return tonumber(ui.GetSetting(name)) or fallback
end

function L.legacy(index, into)
  local window = L.window(index)
  local raw = ui.GetSetting("hud.pos." .. window) or ""
  local x, y = raw:match("^(-?[%d.]+),(-?[%d.]+)$")
  local columns = math.max(1, math.min(DEFAULT_COUNT, math.floor(setting("hud.perRow." .. window, DEFAULT_COUNT))))
  local fadeOpacity = tonumber(API.settings.UiIni("Main", "GlobalFadeToAlpha")) or 128
  local fadeDelay = tonumber(API.settings.UiIni("Main", "GlobalFadeDelay")) or 2000
  local fadeDuration = tonumber(API.settings.UiIni("Main", "GlobalFadeDuration")) or 500
  local result = into or {}
  result.enabled = API.windows.Shown(window) == true
  result.scale = API.hotbars.Setting(index, "PercentSize") or 100
  result.spinner = API.hotbars.Setting(index, "ShowSpinner") ~= false
  result.keys = API.hotbars.Setting(index, "ShowKeyMap") ~= false
  result.columns, result.rows = columns, math.ceil(DEFAULT_COUNT / columns)
  result.opacity = math.floor(setting("hud.alpha." .. window, 1) * 100 + 0.5)
  result.fadeOpacity = math.floor(math.max(0, math.min(255, fadeOpacity)) * 100 / 255 + 0.5)
  result.fadeDelay = math.max(0, math.min(30000, fadeDelay))
  result.fadeDuration = math.max(0, math.min(3000, fadeDuration))
  result.x, result.y, result.positionSaved = tonumber(x) or 0, tonumber(y) or 0, x ~= nil and y ~= nil
  return result
end

-- With an explicit Rows setting, distribute a partial last row across the layout if needed to draw the requested
-- number of rows. Inherited layouts keep their exact stock columns and a partial last row.
function L.geometry(bar, count, scale, maxW, maxH, into)
  local size = math.floor(44 * bar.scale / 100)
  local columns, rows
  if bar.legacyColumns then
    columns = math.min(count, bar.legacyColumns)
    rows = math.ceil(count / columns)
  else
    rows = math.min(count, bar.rows)
    columns = math.ceil(count / rows)
  end
  local gap = bar.gap
  local vertical = rows > columns
  local pager = bar.spinner and 28 or 0
  local extraW, extraH = vertical and 0 or pager, vertical and pager or 0
  local pad = 7
  if maxW then size = math.min(size, math.floor((maxW / scale - extraW - 2 * pad - (columns - 1) * gap) / columns)) end
  if maxH then size = math.min(size, math.floor((maxH / scale - extraH - 2 * pad - (rows - 1) * gap) / rows)) end
  size = math.max(1, size)
  local result = into or {}
  result.size, result.gap, result.cols, result.rows, result.count = size, gap, columns, rows, count
  result.balanced, result.vertical, result.pager = not bar.legacyColumns, vertical, pager
  result.left, result.top = pad + extraW, pad + extraH
  result.width = columns * (size + gap) - gap + extraW + 2 * pad
  result.height = rows * (size + gap) - gap + extraH + 2 * pad
  return result
end

function L.cell(g, index, flipSlots, flipRows)
  local position = (flipSlots and g.count - index or index - 1)
  local col, row
  if g.balanced then
    local base = g.count // g.rows
    local longer = g.count % g.rows
    local split = longer * (base + 1)
    if position < split then
      row, col = position // (base + 1), position % (base + 1)
    else
      row, col = longer + (position - split) // base, (position - split) % base
    end
  else
    col, row = position % g.cols, position // g.cols
  end
  if flipRows then row = g.rows - 1 - row end
  return g.left + col * (g.size + g.gap), g.top + row * (g.size + g.gap)
end

function L.origin(anchor, screenW, screenH, w, h, uiScale)
  if anchor == 0 then return 0, 0 end
  local margin = 8 * uiScale
  local col, row = (anchor - 1) % 3, (anchor - 1) // 3
  return margin + math.max(0, screenW - w - 2 * margin) * col / 2,
      margin + math.max(0, screenH - h - 2 * margin) * row / 2
end

function L.hiddenReason(bar, context)
  if not bar.enabled then return "Disabled" end
  local show, target = bar.showIn, bar.targetRule
  if show == "In combat" and not context.combat then return "In combat only" end
  if show == "Out of combat" and context.combat then return "Out of combat only" end
  if show == "Pet present" and not context.pet then return "Requires a pet" end
  if show == "No pet" and context.pet then return "Only shown without a pet" end
  if target == "Has target" and not context.target then return "Requires a target" end
  if target == "No target" and context.target then return "Only shown without a target" end
end

function L.shown(bar, context)
  return L.hiddenReason(bar, context) == nil
end

-- Combat, pet ownership and target presence come from the game's current session, independently of what other
-- HUD windows the player has open. The manager can pass isolated manual preview values to L.shown.
-- Read once a frame for every bar, with what it read for each (lib/frame_shared.lua).
local shared -- (loaded when first asked: the geometry alone needs no ui)
local CONTEXT, context = {}, {}
local function readContext()
  if API.hotbars.Context then context = API.hotbars.Context(context) end
  return context
end
function L.context()
  shared = shared or dofile("lib/frame_shared.lua")
  return shared(CONTEXT, readContext)
end

-- Read the current page even when another window changed it in this frame. Keep one record per bar for draw calls.
local pagingRecords = {}
function L.paging(index)
  if not API.hotbars.Paging then return end
  local into = pagingRecords[index]
  if not into then into = {} pagingRecords[index] = into end
  return API.hotbars.Paging(index, into)
end

function L.recordPosition(index, x, y, w, h)
  local point = lastPosition[index] or {}
  point.x, point.y, point.w, point.h = x, y, w, h
  lastPosition[index] = point
end

function L.getPosition(index)
  local position = lastPosition[index]
  if position then return position.x, position.y, position.w, position.h end
end

modernHotbarLayout = L
return L
