-- Actions window: replaces the game's ActionsWindow. Its four pages as tabs (the game's own page: the Actions keys
-- that open a page open it here too), each a grid of tiles that reflows to the window's width:
--   * Main: who, invite or follow, disband, camp, sit or stand, run or walk (only the one of each pair that applies
--     now, as the game shows it);
--   * Abilities and Combat: the skills put on the window's buttons (a right click, or a click on an empty one, picks
--     the skill), melee attack lit while auto attack is on;
--   * Socials: the page's twelve socials, with the page arrows.
-- Every tile is the window's button: a click is its click, and dragging one puts its hot button on the cursor to
-- drop on an action bar (hs.PickUp), as on the stock window.
local API = hs.UI
local hud = dofile("lib/hud.lua")
local W = dofile("lib/widgets.lua")
local Actions = dofile("lib/actions_window.lua")
local Settings = dofile("lib/managed_action_windows.lua")
local T = hud.T
local WINDOW = "ActionsWindow"
local TABS = "ACTW_ActionsSubwindows"

local ORD = { "First", "Second", "Third", "Fourth", "Fifth", "Sixth" }
local DRAG = "Drag onto an action bar to make a hot button"

local function hint(text, colors)
  local faint = (colors or T.color).faint
  ui.PushFont(T.font.small)
  ui.PushTextWrapPos(0)
  ui.TextColored(faint[1], faint[2], faint[3], 1, text)
  ui.PopTextWrapPos()
  ui.PopFont()
end

local function mainTile(id, label, tip) return { id, label, { drag = true, tooltip = tip .. "\n" .. DRAG } } end
local MAIN_TILES = {
  mainTile("AMP_SitButton", "Sit", "Sit down (regenerates faster)"),
  mainTile("AMP_StandButton", "Stand", "Stand up"),
  mainTile("AMP_RunButton", "Run", "Run"),
  mainTile("AMP_WalkButton", "Walk", "Walk"),
  mainTile("AMP_WhoButton", "Who", "Who is in this zone"),
  mainTile("AMP_InviteButton", "Invite", "Invite your target to your group"),
  mainTile("AMP_FollowButton", "Follow", "Accept the group invitation"),
  mainTile("AMP_DisbandButton", "Disband", "Leave your group (or remove your target from it)"),
  mainTile("AMP_FindButton", "Find", "Find merchants, bankers, trainers and more in this zone"),
  mainTile("AMP_EndFindButton", "End Find", "Stop showing the path"),
  mainTile("AMP_CampButton", "Camp", "Sit down and log out"),
}
-- Tiles are reused until their assignment changes. Compare the visible ones so a
-- paired button such as Sit / Stand also wakes the window.
local visible = { main = {}, combat = {}, abilities = {}, socials = {} }
local watch
local function grid(list, kind, settings, s, colors)
  local shown = Actions.Grid(WINDOW, list, kind, settings, s, colors)
  if not watch then return end
  local last = visible[kind]
  local changed = last.count ~= #shown
  for i, tile in ipairs(shown) do
    if tile ~= last[i] then last[i], changed = tile, true end
  end
  if last.count and changed then hud.FadeChanged(WINDOW) end
  last.count = #shown
end

local function mainPage(settings, s, colors)
  grid(MAIN_TILES, "main", settings, s, colors)
end

-- A button's tile, kept while the name on it is the same (its tooltip is made from the name). make(id, name) -> tile.
local tileCache = {}
local function cachedTile(id, name, make)
  local c = tileCache[id]
  if not c or c.name ~= name then
    c = { name = name, tile = make(id, name) }
    tileCache[id] = c
  end
  return c.tile
end
local function abilityTile(id, name)
  if name ~= "" then
    return { id, name, { drag = true, right = true, tooltip = name .. "\nRight-click to choose another skill\n" .. DRAG } }
  end
  return { id, "+  Choose skill", { empty = true, right = true,
    tooltip = "An empty button: click to choose a skill for it" } }
end
local function socialTile(id, name)
  if name ~= "" then
    return { id, name, { drag = true, right = true, tooltip = name .. "\n" .. DRAG .. "\nRight-click to edit" } }
  end
  return { id, "", { empty = true, enabled = false, right = true, tooltip = "Right-click to make a social" } }
end

-- The ability buttons' ids by page prefix, and each page's tile list (filled in again every frame).
local ABILITY_IDS = { AAP_ = {}, ACP_ = {} }
for prefix, ids in pairs(ABILITY_IDS) do
  for i = 1, #ORD do ids[i] = prefix .. ORD[i] .. "AbilityButton" end
end
local abilityLists = { AAP_ = {}, ACP_ = {} }

-- The ability buttons of a page: the skill on each, or an empty tile that picks one.
local function abilityTiles(prefix, count, settings, s, colors)
  local list, ids = abilityLists[prefix], ABILITY_IDS[prefix]
  local filled = 0
  for i = 1, count do
    local id = ids[i]
    local name = W.Text(WINDOW, id)
    if name ~= "" then filled = filled + 1 end
    list[i] = cachedTile(id, name, abilityTile)
  end
  for i = count + 1, #list do list[i] = nil end
  grid(list, "abilities", settings, s, colors)
  return filled
end

local function abilitiesPage(settings, s, colors)
  local n = abilityTiles("AAP_", 6, settings, s, colors)
  ui.Dummy(0, 2 * s)
  hint(n == 0 and "Put your skills (Sneak, Hide, Forage, Begging...) on these buttons." or
    "Right-click a button to change its skill.", colors)
end

local RANGE_TILE = { "ACP_RangeAttackButton", "Range Attack", { drag = true, tooltip = "Fire your ranged weapon\n" .. DRAG } }
local MELEE_TIP = "Turn auto attack on or off\n" .. DRAG
local COMBAT_ON = {
  { "ACP_MeleeAttackButton", "Melee Attack", { drag = true, sub = "On", tooltip = MELEE_TIP } }, RANGE_TILE,
}
local COMBAT_OFF = {
  { "ACP_MeleeAttackButton", "Melee Attack", { drag = true, tooltip = MELEE_TIP } }, RANGE_TILE,
}

local function combatPage(settings, s, colors)
  local _, melee = API.windows.ChildState(WINDOW, "ACP_MeleeAttackButton")
  grid(melee and COMBAT_ON or COMBAT_OFF, "combat", settings, s, colors)
  ui.Dummy(0, 2 * s)
  Actions.CombatHeading(colors)
  local n = abilityTiles("ACP_", 4, settings, s, colors)
  ui.Dummy(0, 2 * s)
  hint(n == 0 and "Put your combat skills (Kick, Bash, Taunt...) on these buttons." or
    "Right-click a button to change its skill.", colors)
end

local SOCIAL_IDS = {}
for i = 1, 12 do SOCIAL_IDS[i] = "ASP_SocialButton" .. i end
local socialList = {}
local PREV_OPTS, NEXT_OPTS = { tooltip = "Previous page" }, { tooltip = "Next page" }
local PAGE_TEXT = {} -- "Page n of 10" by the page label
local lastSocialPage, lastTab

local function socialsPage(settings, s, colors)
  -- the page arrows and number
  local page = W.Text(WINDOW, "ASP_CurrentSocialPageLabel")
  if watch and lastSocialPage and lastSocialPage ~= page then hud.FadeChanged(WINDOW) end
  lastSocialPage = page
  local x, y = ui.GetCursorScreenPos()
  local w = ui.GetContentRegionAvail()
  local bh, bw = 24 * s, 30 * s
  PREV_OPTS.colors, NEXT_OPTS.colors = colors, colors
  if T.Button("##socleft", x, y, x + bw, y + bh, s, "<", PREV_OPTS) then
    API.windows.ClickChild(WINDOW, "ASP_SocialPageLeftButton", "left")
  end
  if T.Button("##socright", x + w - bw, y, x + w, y + bh, s, ">", NEXT_OPTS) then
    API.windows.ClickChild(WINDOW, "ASP_SocialPageRightButton", "left")
  end
  local _, th = T.TextSize("Ag", T.font.small)
  local pageText = PAGE_TEXT[page]
  if not pageText then
    pageText = "Page " .. (page ~= "" and page or "1") .. " of 10"
    PAGE_TEXT[page] = pageText
  end
  local C = colors or T.color
  T.Text(x + w / 2, y + (bh - th) / 2, pageText, C.text, T.font.small, "center", nil, C.textShadow)
  ui.SetCursorScreenPos(x, y)
  ui.Dummy(w, bh + 4 * s)
  local filled = 0
  for i = 1, 12 do
    local id = SOCIAL_IDS[i]
    local name = W.Text(WINDOW, id)
    if name ~= "" then filled = filled + 1 end
    socialList[i] = cachedTile(id, name, socialTile)
  end
  if filled == 0 then hint("No socials on this page.", colors) end
  ui.Dummy(0, 2 * s)
  grid(socialList, "socials", settings, s, colors)
end

local PAGES = { [0] = mainPage, [1] = abilitiesPage, [2] = combatPage, [3] = socialsPage }

local OPTS = Settings.dialog {
  size = function() return 300, 290 end,
  resizable = { 200, 180 },
}

local function body(x, y, w, h, s, settings, colors)
  local page = W.Tabs(WINDOW, TABS, Actions.tabs)
  watch = OPTS.idleFade and OPTS.idleFade.fadeChange
  if watch and lastTab and lastTab ~= page then hud.FadeChanged(WINDOW) end
  lastTab = page
  if ui.BeginChild("##actionspage", 0, 0, false) then
    ui.Dummy(0, 2 * s)
    local draw = PAGES[page] or mainPage
    draw(settings, s, colors)
  end
  ui.EndChild()
end

ui.window("Actions", function()
  if not API.session.InGame() then return end
  hud.Dialog(WINDOW, "Actions", OPTS, body)
end)
