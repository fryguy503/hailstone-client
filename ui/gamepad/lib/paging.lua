-- Hot bar paging rules (a Hailstone extension, docs/layout.md): the Modern pack's Hotbar Manager sets them per
-- character, and they turn a bar in every pack. The Gamepad pack cannot edit them, so it says when one has turned a
-- bar away from the page picked by hand (the pad's page keys and the arrows turn that page, not the one shown).
local API = hs.UI
local P = {}

-- The rules in the order the host tries them (game::HotButtonStore::page): the first that holds wins.
local RULES = {
  { "shiftPage", "shift", "while Shift is held" }, { "ctrlPage", "ctrl", "while Ctrl is held" },
  { "altPage", "alt", "while Alt is held" }, { "combatPage", "combat", "in combat" }, { "petPage", "pet", "with a pet" },
}

local notes = {} -- the note for each rule, page shown and page picked: made once
local function note(bar, rule, page, base)
  local key = bar * 1000000 + rule * 10000 + page * 100 + base
  local text = notes[key]
  if not text then
    text = string.format("Hot bar %d: page %d %s (a paging rule from the Modern Hotbar Manager); your page is %d",
      bar, page, RULES[rule][3], base)
    notes[key] = text
  end
  return text
end

-- For bar `bar` (1-based): the page shown and a note saying why, while a paging rule holds; nil otherwise.
-- `context` is hs.UI.hotbars.Context()'s (asked for when not given: one call can serve every bar).
function P.override(bar, context)
  local paging = API.hotbars.Paging and API.hotbars.Paging(bar)
  if not paging or not paging.effectivePage then return nil end
  context = context or (API.hotbars.Context and API.hotbars.Context()) or {}
  for i, rule in ipairs(RULES) do
    local page = paging[rule[1]] or 0
    if page > 0 and context[rule[2]] then
      return paging.effectivePage, note(bar, i, paging.effectivePage, paging.basePage or paging.effectivePage)
    end
  end
  return nil
end

return P
