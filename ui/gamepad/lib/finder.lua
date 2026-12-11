-- Search and filter pieces the pack's long lists share (the spell book's Find page, the Ability Book, the AA window,
-- skills and titles): a filter button (its name over its value; A steps or opens it), stepping through a list of
-- choices, and a name search that keeps each list's names in lower case.
--
--   local F = dofile("lib/finder.lua")
--   if F.button("##kind", "Kind", F.labelOf(KINDS, kind), w, h, kind ~= "all") then kind = F.nextOf(KINDS, kind) end
--   if F.matches(name, query) then ... end   -- query: "" (everything) or the search as typed, any case
local T = dofile("lib/theme.lua")
local pad = dofile("lib/pad.lua")
local F = {}

-- A filter button w x h at the cursor, the next on the same line: its name, and under it the value (accented while
-- the filter is on). Returns clicked.
local OPTS = { sub = "", align = 0, primary = false }
function F.button(id, label, value, w, h, on)
  OPTS.sub, OPTS.primary = value, on == true
  local clicked = T.button(id, label, w, h, OPTS, pad)
  ui.SameLine(0, T.px(10))
  return clicked
end

-- The choice after `current` in `choices` ({ { key, label } }), `step` (default 1) along, wrapping round.
function F.nextOf(choices, current, step)
  for i, c in ipairs(choices) do
    if c[1] == current then return choices[(i - 1 + (step or 1)) % #choices + 1][1] end
  end
  return choices[1][1]
end

function F.labelOf(choices, key)
  for _, c in ipairs(choices) do
    if c[1] == key then return c[2] end
  end
  return choices[1][2]
end

-- Text in lower case, kept (a list's names come back as the same strings every read).
local lowered, nLowered = {}, 0
function F.lower(text)
  text = text or ""
  local l = lowered[text]
  if not l then
    if nLowered >= 4096 then lowered, nLowered = {}, 0 end
    l = text:lower()
    lowered[text], nLowered = l, nLowered + 1
  end
  return l
end

-- Whether `text` holds the search `query` (any part, any case; "" holds everything).
function F.matches(text, query)
  if query == nil or query == "" then return true end
  return F.lower(text):find(F.lower(query), 1, true) ~= nil
end

-- The search as typed on the keys, trimmed.
function F.trim(text) return (text or ""):match("^%s*(.-)%s*$") end

return F
