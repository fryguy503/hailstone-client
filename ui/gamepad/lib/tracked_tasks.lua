-- The tasks the player tracks (gamepad pack): the Quest Journal's Track toggle sets a task's flag, the HUD's quest
-- tracker (hudextras.lua) shows the flagged ones. The flags are the pack's settings tasks.tracked.<task id>, the
-- keys the Modern pack's tracker uses too; a key set back to "0" (its default) is dropped from the file.
local Q = {}

-- the keys, made once a task rather than a frame
local keys, nKeys = {}, 0
local function key(id)
  local k = keys[id]
  if not k then
    if nKeys >= 256 then keys, nKeys = {}, 0 end
    k = "tasks.tracked." .. tostring(id)
    keys[id], nKeys = k, nKeys + 1
  end
  return k
end

function Q.isTracked(id)
  return id ~= nil and id ~= 0 and ui.GetSetting(key(id)) == "1"
end

function Q.setTracked(id, on)
  if id == nil or id == 0 then return end
  ui.SetSetting(key(id), on and "1" or "0")
end

-- A task that left the list while in game (done, abandoned, failed) forgets its flag, so taking it again does not
-- bring its old tracking back. Only a later revision of the same session prunes: a new connection starts the
-- revision over, and out of game the list is empty. old / new: hs.UI.tasks.List results.
function Q.prune(old, new)
  if not (old and new and old.revision and new.revision) then return end
  if old.revision <= 0 or new.revision <= old.revision then return end
  local present = {}
  for _, t in ipairs(new) do present[t.id] = true end
  for _, t in ipairs(old) do
    if t.id and not present[t.id] and Q.isTracked(t.id) then Q.setTracked(t.id, false) end
  end
end

-- The active tasks' ids by title, for the journal's rows (the stock list's rows carry no id): hs.UI.tasks.List builds
-- every task's texts, so it is read again only on a new revision of the list. A title two tasks share maps to false,
-- since their rows cannot be told apart by it.
local byTitle, byTitleRevision = {}, nil
function Q.idsByTitle()
  local revision = hs.UI.tasks.Revision()
  if revision ~= byTitleRevision then
    byTitleRevision, byTitle = revision, {}
    for _, t in ipairs(hs.UI.tasks.List() or {}) do
      if t.title and t.id then
        if byTitle[t.title] == nil then byTitle[t.title] = t.id else byTitle[t.title] = false end
      end
    end
  end
  return byTitle
end

-- "1h 05m", "4m 09s", "12s" for a count of seconds.
function Q.time(seconds)
  local n = math.max(0, math.floor(tonumber(seconds) or 0))
  if n >= 86400 then return string.format("%dd %dh", n // 86400, n % 86400 // 3600) end
  if n >= 3600 then return string.format("%dh %02dm", n // 3600, n % 3600 // 60) end
  if n >= 60 then return string.format("%dm %02ds", n // 60, n % 60) end
  return n .. "s"
end

return Q
