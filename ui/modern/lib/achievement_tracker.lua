-- Achievement pins belong to this character. Store stable achievement IDs so a refreshed catalog can reorder rows.
local API = hs.UI
local A = {}
local PINS = "achievements.tracked"
local EMPTY = {}
local saved, ids, pinned = nil, {}, {}
local revision, rows = nil, EMPTY
local expanded = {}

local function readPins()
  local value = ui.GetSetting(PINS) or ""
  if value == saved then return end
  saved = value
  ids, pinned, revision, rows = {}, {}, nil, EMPTY
  for part in value:gmatch("[^,]+") do
    local id = part:match("^%d+$") and math.tointeger(tonumber(part))
    if id and id <= 4294967295 and not pinned[id] then
      ids[#ids + 1], pinned[id] = id, true
    end
  end
  for id in pairs(expanded) do
    if not pinned[id] then expanded[id] = nil end
  end
end

function A.visible() return ui.GetSetting("tasks.tracker.visible") ~= "0" end

function A.isTracked(id)
  readPins()
  return pinned[id] == true
end

function A.setTracked(id, on)
  if not id then return end
  readPins()
  local nextIds = {}
  for _, current in ipairs(ids) do
    if current ~= id then nextIds[#nextIds + 1] = current end
  end
  if on then
    nextIds[#nextIds + 1] = id
    ui.SetSetting("tasks.tracker.visible", "1")
  else
    ui.SetSetting("achievements.collapsed." .. id, "0")
  end
  ui.SetSetting(PINS, table.concat(nextIds, ","))
end

function A.open(entry)
  if API.achievements.Open(entry.catalog_token, entry.definition_index) then
    achievement_tracker_focus = entry
  end
end

-- A title clicked in the HUD can fall outside the browser's remembered filters.
function A.takeFocus(state)
  local entry = achievement_tracker_focus
  achievement_tracker_focus = nil
  return entry and entry.catalog_token == state.catalog_token and
    entry.definition_index == state.selected_index and state.detail_source == "own"
end

-- Expansion belongs to the current tracker session, independently of folding a title or opening details.
function A.reset()
  if saved then saved, revision, rows, expanded = nil, nil, EMPTY, {} end
end

function A.toggle(entry)
  expanded[entry.id] = not entry.expanded or nil
  revision = nil
  ui.Invalidate()
end

function A.rows()
  if not A.visible() then
    -- The browser can unpin an expanded achievement while the HUD is hidden.
    if next(expanded) then readPins() end
    return EMPTY
  end
  readPins()
  if #ids == 0 then return EMPTY end
  local nextRevision, current = API.achievements.Tracked(ids, revision, next(expanded) and expanded or nil)
  if not nextRevision then return EMPTY end
  if not current then return rows end
  revision, rows = nextRevision, current
  local done
  for i = #rows, 1, -1 do
    local entry = rows[i]
    if entry.status == "Completed" then
      done = done or {}
      done[entry.id] = true
      ui.SetSetting("achievements.collapsed." .. entry.id, "0")
      table.remove(rows, i)
    else
      entry.tracker_count = entry.total > 0 and (entry.done .. "/" .. entry.total) or ""
      entry.expanded = expanded[entry.id] == true
      entry.toggle_label = entry.expanded and "Show fewer" or
        (entry.objective_total > #entry.objectives and ("Show all (" .. entry.objective_total .. ")") or nil)
      entry.collapse_key = "achievements.collapsed." .. entry.id
      entry.offsets = nil -- a fresh progress snapshot can change the height of a wrapped row
    end
  end
  if done then
    local nextIds = {}
    for _, id in ipairs(ids) do
      if not done[id] then nextIds[#nextIds + 1] = id end
    end
    ui.SetSetting(PINS, table.concat(nextIds, ","))
  end
  return rows
end

return A
