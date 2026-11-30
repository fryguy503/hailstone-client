-- Dragging in the manager previews a permutation of existing action slots. Its addresses include the page at
-- the start and end of the drag, so activation keeps using the real action until Apply safely commits the draft.
if modernHotbarManagerActions then return modernHotbarManagerActions end
local Hotbars = hs.UI.hotbars
local A = {}
local pages, slots = 10, 12
local remapped, originals = {}, {}
local activeDrag, undo
local frame = -1

local function addressKey(bar, page, slot)
  return ((bar - 1) * pages + page - 1) * slots + slot
end

local function address(key)
  local index = key - 1
  return { index // (pages * slots) + 1, index // slots % pages + 1, index % slots + 1 }
end

function A.dirty() return next(remapped) ~= nil end

function A.revert()
  remapped, originals = {}, {}
  activeDrag, undo = nil, nil
end

function A.tick()
  local now = ui.GetFrameCount()
  if now == frame then return end
  frame = now
  if activeDrag and not ui.IsMouseDown(ui.Mouse.Left) and not ui.IsMouseReleased(ui.Mouse.Left) then
    activeDrag = nil
  end
end

function A.dragging() return activeDrag ~= nil end
function A.originIs(bar, page, slot) return activeDrag == addressKey(bar, page, slot) end

function A.drag(bar, page, slot)
  if not activeDrag and Hotbars.ActionSpec then activeDrag = addressKey(bar, page, slot) end
end

local function original(key)
  -- An unmapped slot may have changed through an ordinary cursor drop since its last staged move.
  if not remapped[key] then originals[key] = Hotbars.ActionSpec(table.unpack(address(key))) end
  return originals[key]
end

function A.drop(bar, page, slot)
  local from, to = activeDrag, addressKey(bar, page, slot)
  activeDrag = nil
  if not from or not original(from) or not original(to) or from == to then return end
  local atFrom, atTo = remapped[from] or from, remapped[to] or to
  if originals[atFrom] == originals[atTo] then return end
  remapped[from] = atTo ~= from and atTo or nil
  remapped[to] = atFrom ~= to and atFrom or nil
  if not next(remapped) then originals = {} end
end

function A.source(bar, page, slot)
  local from = remapped[addressKey(bar, page, slot)]
  if from then return table.unpack(address(from)) end
end

-- Turn the draft permutation into a bounded chain of swaps. Expected specs refer to the unmodified store,
-- including when a slot appears in more than one swap. The native batch validates all originals first.
local function swaps()
  local order, actual, at, result = {}, {}, {}, {}
  for key in pairs(remapped) do order[#order + 1] = key end
  table.sort(order)
  for _, key in ipairs(order) do
    local wanted = remapped[key]
    local current = actual[key] or key
    if wanted ~= current then
      local source = at[wanted] or wanted
      result[#result + 1] = {
        from = address(key), to = address(source), fromSpec = originals[key], toSpec = originals[source],
      }
      actual[key], actual[source] = wanted, current
      at[wanted], at[current] = key, source
    end
  end
  return result
end

function A.validate()
  if not A.dirty() then return true end
  return Hotbars.SwapActions(swaps(), true)
end

function A.apply()
  if not A.dirty() then return true end
  local operations = swaps()
  local reverted = {}
  for i = #operations, 1, -1 do
    local move = operations[i]
    local from, to = addressKey(table.unpack(move.from)), addressKey(table.unpack(move.to))
    reverted[#reverted + 1] = {
      from = move.from, to = move.to, fromSpec = originals[remapped[from] or from], toSpec = originals[remapped[to] or to],
    }
  end
  local ok, message = Hotbars.SwapActions(operations)
  if ok then undo = reverted end
  return ok, message
end

function A.rollback()
  if not undo then return true end
  local ok, message = Hotbars.SwapActions(undo)
  if ok then undo = nil end
  return ok, message
end

modernHotbarManagerActions = A
return A
