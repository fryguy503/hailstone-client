-- Options: this client's own settings window, in place of the game's OptionsWindow. The sidebar groups the
-- settings by task, and search shows matching controls across those groups. Every game option of the original's
-- General, Display, Mouse and Mail pages is
-- here, under the stock labels and tooltips; the original's Voice and Share pages (its voice chat, Facebook, Twitter
-- and EQPlayers services) are left out.
--
-- Every setting is a client option by name: hs.Option(name) reads it (nil when the client does not have it, and its
-- row is left out), hs.SetOption(name, value) applies and saves it (hailstone.ini; app/client_app_options.cpp).
-- The key bindings, chat filters and user colours come from the original window's lists (app/lua_ui_dialogs.cpp
-- OptionsWindow).
--
-- For contrast (WCAG AA, lib/palettes.lua checks): the section headings in the palette's heading colour, and every
-- field, check box, combo box, slider and button outlined in its frameBorder colour (the window's own edge keeps the
-- hairline), so the controls stand out from the window and not only their text does.
local API = hs.UI
local style = dofile("lib/style.lua")
local T = dofile("lib/theme.lua")
local snap = dofile("lib/snap.lua")
local Fade = dofile("lib/idle_fade.lua")
local esc = dofile("lib/escape.lua")
local interfaceStatus = dofile("lib/interface_status.lua")
local petLayout = dofile("lib/pet_layout.lua")
local OptionContributions = dofile("lib/option_contributions.lua")
local C = T.color
local WINDOW = "OptionsWindow"

-- ---------------------------------------------------------------- helpers
-- A section heading, in the palette's heading colour.
local function heading(text)
  local h = C.heading
  ui.PushStyleColor(ui.Col.Text, h[1], h[2], h[3], h[4])
  ui.SeparatorText(text)
  ui.PopStyleColor()
end
local labelWidth = 170
local U = 1         -- the UI scale, this frame
local fuzzy = dofile("lib/fuzzy.lua")
local search = "" -- the search field's text; a row that does not match it is left out
local lastRowShown = true -- the last row() drew its row, so a note() under it goes too
local contributions = {}
local onlySections
local resultPage, resultPageShown, foundResults
local searchCache = {}

local function searchMatch(label, tooltip, context)
  if search == "" then return true end
  label = label or ""
  tooltip, context = tooltip or "", context or ""
  local cache = searchCache[label]
  if not cache then cache = {} searchCache[label] = cache end
  local byTooltip = cache[context]
  if not byTooltip then byTooltip = {} cache[context] = byTooltip end
  local yes = byTooltip[tooltip]
  if yes == nil then
    -- A steady search draws its results without rebuilding the text it already matched.
    local text = context == "" and tooltip or tooltip .. " " .. context
    yes = fuzzy.match(search, label, text)
    byTooltip[tooltip] = yes
  end
  return yes
end

local function resultHeading()
  if search == "" then return end
  foundResults = true
  if resultPage and not resultPageShown then
    ui.Spacing()
    heading(resultPage)
    resultPageShown = true
  end
end

-- Search indexes the old labels, then hands off to the window that owns the controls.
local nameplateLink = { window = "NameplateManagerWindow", label = "Nameplate Manager → Standard Names",
  help = "Nameplate visibility, highlighting, font and size",
  aliases = { "Show Player Names", "Show My Name", "Show NPC Names", "Show Pet Owner Names",
    "Con-Coloured NPC Names", "Highlight Target Name", "Target Name Through Walls", "Fade Overlapping Names",
    "Bracket Invis vs. Undead", "Name Plates Font", "Name Plates Size", "Name Plates Bold", "Name Plates Edge",
    "Size at Distance", "Guild and Owner Lines" } }
local overlayLink = { window = "BuffSongBarManagerWindow", label = "Buff & Song Bar Manager → Standard Overlays",
  help = "Stock buff and song countdowns, cure counters and limited-use hits",
  aliases = { "Show Buff Timer", "Show Buff Counters", "Show Buff Limit Uses",
    "Show Song Timer", "Show Song Counters", "Show Song Limit Uses" } }
local chatLink = { window = "ChatWindowManagerWindow", label = "Chat Window Manager → Chat-wide settings",
  help = "Tell windows and text filters",
  aliases = { "Use Tell Windows", "Hide chat lines by text", "/filter name" } }
local mapLink = { window = "MapViewWnd", label = "Map → Zone", help = "Choose the Map Pack for this character",
  aliases = { "Map Pack" } }
local openedManager = false

local function matchesLink(link)
  if searchMatch(link.label, link.help) then return true end
  for _, label in ipairs(link.aliases) do
    if searchMatch(label, link.help, link.label) then return true end
  end
  return false
end

local function drawLink(link)
  if not matchesLink(link) then return end
  resultHeading()
  if ui.Button(link.label, -1, 27 * U) then
    local open = modern_options_destinations and modern_options_destinations[link.window]
    if open then open() else API.windows.Show(link.window, true) end
    openedManager = true
  end
  if ui.IsItemHovered(ui.HoveredFlags.DelayShort) then ui.SetTooltip(link.help) end
end

local function canChange(name)
  local group = contributions["setting:" .. name]
  return not group or not group.disabled
end

local function setOption(name, value)
  if canChange(name) then API.settings.SetOption(name, value) end
end

local function noticeMatches(item, title)
  return searchMatch(OptionContributions.Text(item), item.action_label, title)
end

local function hasMatchingNotice(group, title)
  for _, item in ipairs(group) do
    if noticeMatches(item, title) then return true end
  end
  return false
end

local function drawSectionNotices(group, title)
  for _, item in ipairs(group) do
    if noticeMatches(item, title) then
      resultHeading()
      OptionContributions.Draw(item)
    end
  end
end

-- The section being drawn: its title counts in every row's search ("target ring" finds the Target Ring section's
-- rows; a plugin's section is its name). While a search is typed its heading and table wait for the first row that
-- matches (open: nil outside a section, "pending", "open", or "failed" when BeginTable said no).
local cur = { title = nil, open = nil }

local function matches(label, tooltip)
  return searchMatch(label, tooltip, cur.title)
end

-- A tooltip as a block of text: it wraps at a fixed width (never wider than the screen) and does not run off it.
local function showTip(text)
  if not ui.BeginTooltip() then return end
  ui.PushTextWrapPos(math.min(320 * U, (ui.GetIO().width or 1280) * 0.6))
  ui.Text(text)
  ui.PopTextWrapPos()
  ui.EndTooltip()
end

local function tip(text)
  if text and ui.IsItemHovered(ui.HoveredFlags.DelayShort) then showTip(text) end
end

local function beginSection(title, group)
  resultHeading()
  if title ~= resultPage then heading(title) end
  if group then drawSectionNotices(group, title) end
  if not ui.BeginTable("##" .. title, 2, ui.TableFlags.SizingFixedFit) then return false end
  ui.TableSetupColumn("label", ui.TableColumnFlags.WidthFixed, labelWidth)
  ui.TableSetupColumn("value", ui.TableColumnFlags.WidthStretch, 0)
  return true
end

-- Windows > Reopened Windows: hud.reopen's values and their labels
local REOPEN_VALUES = { "rolled", "unrolled" }
local REOPEN_LABELS = { "Keep rolled up", "Always unrolled" }

local function row(label, tooltip, draw, name)
  local group = name and contributions["setting:" .. name]
  lastRowShown = matches(label, tooltip) or (group and hasMatchingNotice(group, cur.title or label))
  if not lastRowShown then return end
  if cur.open == "pending" then cur.open = beginSection(cur.title) and "open" or "failed" end
  if cur.open == "failed" then
    lastRowShown = false
    return
  end
  local disabled = group and group.disabled
  if disabled then ui.BeginDisabled() end
  ui.TableNextRow()
  ui.TableNextColumn()
  ui.TextWrapped(label)
  tip(tooltip)
  ui.TableNextColumn()
  ui.SetNextItemWidth(-1)
  draw()
  tip(tooltip)
  if disabled then ui.EndDisabled() end
  if group then
    for _, item in ipairs(group) do
      ui.TableNextRow()
      ui.TableNextColumn()
      ui.TableNextColumn()
      OptionContributions.Draw(item)
    end
  end
end

-- A note under the row above, in the value column; it goes with its row.
local function note(text)
  if not lastRowShown then return end
  ui.TableNextRow()
  ui.TableNextColumn()
  ui.TableNextColumn()
  ui.PushTextWrapPos(0)
  ui.TextDisabled(text)
  ui.PopTextWrapPos()
end

-- A heading and a table of rows. While a search is typed, a section none of whose rows match is left out whole; the
-- section bodies draw outside row() and note() only when the search is empty.
local function section(title, body, target)
  if onlySections and not onlySections[title] then return end
  cur.title = title
  local group = target and contributions[target]
  if search == "" or (group and hasMatchingNotice(group, title)) then
    cur.open = nil
    if beginSection(title, group) then
      body()
      ui.EndTable()
    end
    ui.Spacing()
  else
    cur.open = "pending"
    body()
    if cur.open == "open" then ui.EndTable() end
    if cur.open ~= "pending" then ui.Spacing() end
  end
  cur.title, cur.open = nil, nil
  lastRowShown = true
end

local function drawSections(draw, sections)
  onlySections = sections
  draw()
  onlySections = nil
end

-- A combo box over choices (1-based here, the option's values 0-based); `values` maps a choice to the option's value.
local function combo(name, label, choices, tooltip, values)
  local v = API.settings.Option(name)
  if v == nil then
    lastRowShown = false -- no row: a note() meant for it is left out too
    return
  end
  row(label, tooltip, function()
    local current = v
    if values then
      current = -1
      for i, x in ipairs(values) do if x == v then current = i - 1 end end
    end
    local preview = choices[current + 1] or tostring(v)
    if ui.BeginCombo("##" .. name, preview) then
      for i, c in ipairs(choices) do
        if ui.Selectable(c .. "##" .. i, i - 1 == current) then
          setOption(name, values and values[i] or (i - 1))
        end
      end
      ui.EndCombo()
    end
  end, name)
end

local function check(name, label, tooltip)
  local v = API.settings.Option(name)
  if v == nil then
    lastRowShown = false -- no row: a note() meant for it is left out too
    return
  end
  row(label, tooltip, function()
    local on, changed = ui.Checkbox("##" .. name, v ~= 0)
    if changed then setOption(name, on and 1 or 0) end
  end, name)
end

-- A check box shown inverted: checked while the option is 0 (SyncGeneralPage's TradeskillWnd CtrlBypass box).
local function invcheck(name, label, tooltip)
  local v = API.settings.Option(name)
  if v == nil then
    lastRowShown = false -- no row: a note() meant for it is left out too
    return
  end
  row(label, tooltip, function()
    local on, changed = ui.Checkbox("##" .. name, v == 0)
    if changed then setOption(name, on and 0 or 1) end
  end, name)
end

-- A slider over the option's own values (min..max); text(v) is what it shows.
local function slider(name, label, min, max, text, tooltip)
  local v = API.settings.Option(name)
  if v == nil then
    lastRowShown = false -- no row: a note() meant for it is left out too
    return
  end
  row(label, tooltip, function()
    local nv, changed = ui.SliderInt("##" .. name, v, min, max, text and text(v) or nil)
    if changed then setOption(name, nv) end
  end, name)
end

-- The graphics sliders of 21 ticks (0..20) over each setting's range (app/client_app_zone.cpp kSliders).
local function ticks(name, label, text, tooltip) slider(name, label, 0, 20, text, tooltip) end

local function pct(v) return string.format("%d %%", v) end
local function deg(v) return v .. "°" end

-- ---------------------------------------------------------------- General
-- The original's General page (and its Mail page): game options, kept per character (options.ini, over eqclient.ini).

-- One bit of an option (the click-through mask).
local function bit(name, mask, label, tooltip)
  local v = API.settings.Option(name)
  if v == nil then
    lastRowShown = false -- no row: a note() meant for it is left out too
    return
  end
  row(label, tooltip, function()
    local on, changed = ui.Checkbox("##" .. name .. mask, v & mask ~= 0)
    if changed then setOption(name, on and (v | mask) or (v & ~mask)) end
  end, name)
end

local function generalTab()
  section("Character", function()
    check("anonymous", "Anonymous", "Hides your class, level and zone from /who and your guild's roster.")
    check("roleplaying", "Roleplaying", "Shows others that you are roleplaying.")
    check("show_helm", "Show My Helm", "Toggle whether your helm is visible or not.")
    if API.settings.Option("fast_camp_blocked") == 1 then
      row("Fast Camp", nil, function() ui.Text("Disabled on this server") end, "fast_camp")
    else
      check("fast_camp", "Fast Camp",
        "Hailstone: camping logs out at once instead of after 30 seconds. On most servers your character then stays in the zone, link dead, for about 90 seconds.")
    end
    check("loot_autosplit", "Autosplit", "Splits the coin you loot with your group.")
  end)
  section("Combat", function()
    check("attack_until_xtarget_clear", "Attack Until XTarget Is Clear",
      "Hailstone: when your target dies, auto attack stays on while your extended target list still holds a spawn, and goes off once it is clear.")
    check("auto_target_xtarget", "Auto Target Attackers",
      "Hailstone: when you have no target, an NPC that attacks you becomes your target. If your target dies or despawns, the client can pick another attacker from your extended target list.")
    check("face_on_attack", "Face Target On Attack",
      "Hailstone: on, the attack key and the attack buttons turn you to face your target when they turn auto attack on, as the original client does. Off: you keep facing where you were. /attack never turns you.")
    check("red_con_attack_guard", "Red-Con Attack Guard",
      "At level 10 or below, switching to a target more than two levels above you during auto attack can stop combat, as in the original client.")
  end)
  section("Social", function()
    check("inspect_others", "Inspect Other Players", "Right-click a player to inspect them when the player menu is bypassed.")
    check("hide_swarm_pet_deaths", "Hide Swarm Pet Deaths", "Ask the server to filter swarm pet death messages.")
    check("server_filter", "Server Chat Filtering", "Send the server filtering flag with this character's chat filters.")
    check("ChatKeepAlive", "Chat Keepalive (restart)", "Send keepalive packets to the chat server. Shared by all characters.")
    combo("DefaultChannel", "New Chat Windows (restart)", { "Say", "Group", "Raid", "Guild", "OOC", "Auction" },
      "Shared starting channel for new chat windows. Existing windows keep their own channels.", { 8, 2, 15, 0, 5, 4 })
    check("guild_invites", "Receive Guild Invites", "Off: guild invitations are declined for you.")
    combo("trade_with", "Allow Trading With", { "Everyone", "Party members only", "No one" },
      "Who can open a trade with you.", { 2, 1, 0 })
    check("raid_invite_confirm", "Confirm Raid Invites",
      "Toggle whether you want to receive a raid invite confirmation window.")
    check("auto_consent_group", "Auto Consent Group",
      "Toggle whether to automatically give your group consent to move your corpse.")
    check("auto_consent_raid", "Auto Consent Raid",
      "Toggle whether to automatically give your raid consent to move your corpse.")
    check("auto_consent_guild", "Auto Consent Guild",
      "Toggle whether to automatically give your guild consent to move your corpse.")
    check("autojoin_help", "Join General Channels", "Toggle whether to autojoin general help chat channels.")
    check("accept_kick_requests", "Accept Kick Requests",
      "If checked, you will automatically accept any kick requests made by another player logging into your account.")
  end)
  section("Items", function()
    check("fast_item_destroy", "Fast Item Destroy",
      "Toggle whether you want to destroy items without a confirmation window.")
    check("loot_all_confirm", "Confirm Loot All", "Toggle whether you want to loot all with a confirmation window.")
    check("temporary_item_warning", "Temporary Item Warning",
      "Hailstone: when you camp, show temporary items in your inventory, bank and shared bank that may disappear while you're offline.")
    combo("fast_drop", "Fast Drop", { "With confirmation", "Without confirmation", "Never" },
      "Dropping an item on the ground: whether it asks first, or never drops it.", { 0, 1, -1 })
    combo("loot_no_drop", "Loot No Drop Items", { "Always", "Not Usable", "Never" },
      "When to ask before looting a no-drop item.")
    -- CtrlBypass 1 (the default, the box clear): a right click opens a tradeskill container in the tradeskill
    -- window, ctrl+right click in its own; 0 (checked) swaps them.
    invcheck("tradeskill_ctrl_click", "Open Tradeskill List with Ctrl Right Click",
      "Open Tradeskill List with Ctrl Right Click.")
  end)
  section("Purchases", function()
    check("aa_no_confirm", "Fast AA Purchase",
      "Toggle whether you want to spend AA points without a confirmation window.")
    check("point_merchant_no_confirm", "Fast Adv Purchase",
      "Toggle whether you want to spend Adventure Points without a confirmation window.")
    check("leadership_no_confirm", "Fast LA Purchase",
      "Toggle whether you want to spend leadership points without a confirmation window.")
  end)
  section("Mercenaries and Offline Mode", function()
    check("dismiss_merc_confirm", "Confirm Dismiss Mercenary",
      "Toggle whether you want to dismiss your mercenary with a confirmation window.")
    check("offline_mode_confirm", "Confirm Offline Mode",
      "Toggle whether you want to receive a confirmation window before entering Offline Mode.")
  end)
  section("Movement and Clicking", function()
    check("allow_auto_duck", "Allow Auto-duck",
      "Toggle whether you will let the game make you duck to fit into small spaces.")
    check("allow_auto_stand", "Allow Auto-stand",
      "Toggle whether moving forward automatically makes your character stand up if sitting.")
    check("illusion_mounts", "Ride While Illusioned",
      "Hailstone: an illusion does not stop you summoning and riding a mount. Off: as in the original, many illusions refuse the mount.")
    check("emu_stacking", "Server Buff Stacking",
      "Hailstone: buff stacking checks (Spell.StacksTarget, WillLand and where a landing buff goes) pass over a spell's empty effect slots as the EQEmu server does. Off: as in the original, an empty slot ends the comparison, so a buff may be shown to stack that the server refuses.")
    check("cast_animation_fallback", "Proc Cast Animations",
      "Hailstone: a spell that lands without a cast (a weapon or item proc) and has no cast animation of its own plays the heal or the nuke cast animation, by whether it is beneficial. Off: nothing plays for such a spell.")
    check("fall_reaction_by_damage", "Light Falls Flinch",
      "Hailstone: a fall that takes less than 1% of your maximum HP (such as landing a jump while heavily loaded) plays the light flinch instead of the heavy hit. Off: as in the original, every fall that hurts plays the heavy hit.")
    check("environment_damage_amounts", "Show Environment Damage",
      "Hailstone: the lines for falling, drowning, lava and other environmental damage end with how much damage it did. Off: as in the original, the lines carry no number.")
    check("pack_stacks_first", "Auto-inventory Fills Pack Stacks First",
      "Hailstone: auto-inventory tops up part stacks in your packs before an empty worn slot, so arrows join the stack in your quiver. Off: as in the original, an empty worn slot that takes the item comes first.")
    check("cast_put_down", "Put Down Items While Casting",
      "Hailstone: while you cast a spell (not a bard song), a click on an inventory slot still puts down or swaps the item on your cursor; only picking one up is refused, with a message. Off: as in the original, a click on an inventory slot does nothing while you cast.")
    check("buttons_while_casting", "Hot Buttons While Casting",
      "Hailstone: while you cast a spell, hot buttons that run socials (with their plugin and script commands), actions, pet commands or leadership abilities still work. Commands that cast or use an item refuse on their own. Socials also work while you are stunned. Spell gem, skill, combat ability, attack and item buttons stay blocked. Off: as in the original, every hot button says you can't use that command until the cast ends.")
    check("cast_reply_timeout", "Unlock Gems the Server Never Answers",
      "Hailstone: when the server never answers a cast, your spell gems unlock once the cast time and the spell's recovery (at least 1.5 seconds) have passed. Off: as in the original, every gem stays locked until you zone.")
    bit("click_through", 1, "Click Through Self", "Click through yourself.")
    bit("click_through", 2, "Click Through Pets", "Click through pets.")
    bit("click_through", 4, "Click Through Mercs", "Click through mercenaries.")
  end)
  section("Mail", function()
    check("mail_forwarding", "Mail Forwarding", "Forward mail to the address registered in my Station Account.")
    check("new_mail_notify", "New Mail in Chat", "Notify me in the chat window when new mail arrives.")
    check("new_mail_sound", "New Mail Sound", "Play a sound when new mail arrives.")
    check("address_book_confirm_delete", "Confirm Address Book Deletion",
      "Ask for confirmation before deleting an address book entry.")
  end)
end

-- ---------------------------------------------------------------- Display
-- -1: auto, just under the display's refresh rate (app/frame_pace.h kMaxFpsAuto).
local FPS = { 0, -1, 30, 60, 75, 90, 120, 144, 165, 240 }
local FPS_NAMES = { "Unlimited", "Auto (just under the refresh rate)", "30", "60", "75", "90", "120", "144", "165", "240" }
local BG_FPS = { 0, -1, 1, 5, 10, 15, 30, 60 }
local BG_FPS_NAMES = { "Same as above", "0 (draw nothing)", "1", "5", "10", "15", "30", "60" }
local SCALES = { 0, 75, 100, 125, 150, 175, 200, 250 }
local SCALE_NAMES = { "Automatic (display)", "75 %", "100 %", "125 %", "150 %", "175 %", "200 %", "250 %" }
local FONT_SIZES = { 75, 80, 90, 100, 110, 125, 150, 175, 200 }
local FONT_SIZE_NAMES = {}
for i, v in ipairs(FONT_SIZES) do FONT_SIZE_NAMES[i] = v .. " %" end

-- The target ring's con sections (game::kTargetIndicatorSections 0..6): the row's label and the tooltip's con.
local RING_CONS = {
  { "Gray Con", "gray (trivial)" }, { "Green Con", "green" }, { "Light Blue Con", "light blue" },
  { "Dark Blue Con", "dark blue" }, { "White Con", "white (even)" }, { "Yellow Con", "yellow" }, { "Red Con", "red" },
}

-- Minimum Text Size's choices (game/accessibility.h: 0 off, else 10..24 points).
local MIN_TEXT_SIZES = { 0, 10, 11, 12, 13, 14, 16, 18, 20, 24 }
local MIN_TEXT_NAMES = {}
for i, v in ipairs(MIN_TEXT_SIZES) do MIN_TEXT_NAMES[i] = v == 0 and "Off" or (v .. " pt") end

-- The View sliders have a Default button. Keep their draw callbacks and labels across frames.
local function viewSlider(name, label, min, max, text, tooltip, default)
  local id, reset = "##" .. name, "Default##" .. name
  local value, shown
  local function draw()
    ui.SetNextItemWidth(ui.GetContentRegionAvail() - 70 * U)
    local nv, changed = ui.SliderInt(id, value, min, max, shown)
    if changed then setOption(name, nv) end
    tip(tooltip)
    ui.SameLine()
    if ui.Button(reset, 62 * U, 0) then setOption(name, default) end
  end
  return function()
    local v = API.settings.Option(name)
    if v == nil then lastRowShown = false return end
    if v ~= value then value, shown = v, text(v) end
    row(label, tooltip, draw, name)
  end
end
local fieldOfView = viewSlider("fov", "Field of View", 45, 120, deg,
  "Degrees across the screen. The original's is 63.", -1)
local shoulderOffset = viewSlider("shoulder_offset", "Shoulder Offset", 0, 40, pct,
  "Press Toggle camera view (F9 by default) to cycle over your right and left shoulders. "
  .. "The offset is a percentage of the camera distance. Set it to 0% to skip both views.", 25)

local function colorButton(name, rgb, id, child)
  local r, g, b = (rgb >> 16 & 0xff) / 255, (rgb >> 8 & 0xff) / 255, (rgb & 0xff) / 255
  ui.PushStyleColor(ui.Col.Button, r, g, b, 1)
  ui.PushStyleColor(ui.Col.ButtonHovered, r, g, b, 0.85)
  ui.PushStyleColor(ui.Col.ButtonActive, r, g, b, 0.7)
  if ui.Button(id, 60 * U, 0) and canChange(name) then API.windows.ClickChild(WINDOW, child) end
  ui.PopStyleColor(3)
end

local INDICATOR_VIEWS = { "Arrows", "Labels", "Opacity and Fade", "Colors" }
local INDICATOR_EDGES = { "Auto", "Left/right edges", "Top/bottom edges", "Left only", "Right only", "Top only", "Bottom only" }
local INDICATOR_SHAPES = { "Arrow", "Chevron", "Triangle" }
local INDICATOR_COLORS = { "Above", "Level", "Below", "Text", "Panel" }
local indicatorView = 1

local function indicatorDistance(name, label, lo, hi, tooltip)
  local v = API.settings.Option(name)
  if v == nil then return end
  row(label, tooltip, function()
    local text = v == 0 and "Off" or v .. " units"
    local step, changed = ui.SliderInt("##" .. name, v // 10, lo // 10, hi // 10, text)
    if changed then setOption(name, step * 10) end
  end, name)
end

local function indicatorOptions()
  check("group_indicators", "Show Offscreen Arrows",
    "Show the direction of group members outside your view in this zone, where map markers are allowed.")
  -- Search all four views, even when the arrows are off. Changing a detail never enables the overlay.
  local searching = search ~= ""
  if not searching and API.settings.Option("group_indicators") ~= 1 then return end
  check("group_indicator_all", "Show All Members",
    "Show all eligible group members. Turn this off to use your current pins again.")
  if API.settings.Option("group_indicator_all") == 1 then
    note("Pins are hidden while showing everyone. Your selections are kept.")
  else
    note("Pin a member in the Group window or right-click their name to switch their arrow on or off.")
  end
  if not searching then
    row("Customize Indicators", nil, function()
      if ui.BeginCombo("##group_indicator_view", INDICATOR_VIEWS[indicatorView]) then
        for i, title in ipairs(INDICATOR_VIEWS) do
          if ui.Selectable(title, i == indicatorView) then indicatorView = i end
        end
        ui.EndCombo()
      end
    end)
  end
  if searching or indicatorView == 1 then
    combo("group_indicator_placement", "Placement", INDICATOR_EDGES,
      "Choose which screen edges can hold arrows. Each arrow still points toward its member.")
    combo("group_indicator_shape", "Arrow Shape", INDICATOR_SHAPES, "Choose an arrow, chevron or triangle.")
    slider("group_indicator_size", "Indicator Scale", 60, 180, pct,
      "Scale the arrows and their labels together. 100% is the normal size at your current UI scale.")
    slider("group_indicator_inset", "Edge Inset", 4, 80, function(v) return v .. " px" end,
      "Leave at least this much space between the arrows and the edge of the view.")
    check("group_indicator_background", "Label Background", "Show a panel behind the text.")
  end
  if searching or indicatorView == 2 then
    check("group_indicator_name", "Show Name", "Identify the member by name or group slot.")
    if searching or API.settings.Option("group_indicator_name") ~= 0 then
      check("group_indicator_compact", "Use F-Key Labels", "Use the group slot (F2 to F6) in place of the member's name.")
    end
    check("group_indicator_rear", "Show Behind", "Add Behind to the label for members behind the camera.")
    check("group_indicator_distance", "Show Distance", "Show the distance to each member in world units, including height.")
    check("group_indicator_health", "Show Health", "Show each member's HP percentage when available.")
    check("group_indicator_elevation", "Show Elevation Label",
      "Show whether each member is above, below or level with you. Arrow colors still show elevation when this is off.")
    if searching or API.settings.Option("group_indicator_elevation") ~= 0 then
      check("group_indicator_numbers", "Show Height Difference",
        "Show the number of units above or below you alongside the elevation cue.")
    end
    slider("group_indicator_height", "Level Within", 0, 30, function(v) return v .. " units" end,
      "Treat members this many units above or below your feet as level with you.")
  end
  if searching or indicatorView == 3 then
    slider("group_indicator_opacity", "Opacity", 20, 100, pct, "How solid the arrows and their labels look before fading.")
    indicatorDistance("group_indicator_fade", "Start Fading At", 0, 2000,
      "Fade distant indicators beyond this distance. Set to zero to turn fading off.")
    if searching or (API.settings.Option("group_indicator_fade") or 0) > 0 then
      indicatorDistance("group_indicator_fade_span", "Fade Distance", 10, 1000,
        "How far beyond the start the indicator reaches its minimum opacity.")
      slider("group_indicator_fade_min", "Minimum Opacity", 0, 100, pct,
        "Percentage of the chosen opacity left after the fade. Zero hides distant indicators completely.")
    end
  end
  if searching or indicatorView == 4 then
    local any, canReset = false, true
    for _, part in ipairs(INDICATOR_COLORS) do
      local name = "group_indicator_color_" .. part:lower()
      local rgb = API.settings.Option(name)
      if rgb then
        any, canReset = true, canReset and canChange(name)
        row(part .. " Color", "Click to choose a color.", function()
          colorButton(name, rgb, "##" .. name, "GroupIndicatorColor" .. part)
        end, name)
      end
    end
    if any then
      row("", "Restore the default group indicator colors.", function()
        if not canReset then ui.BeginDisabled() end
        if ui.Button("Default Colors##group_indicators") and canReset then
          API.windows.ClickChild(WINDOW, "GroupIndicatorColorDefault")
        end
        if not canReset then ui.EndDisabled() end
      end)
    end
  end
end

local function idleFadeOptions()
  local values = Fade.global()
  local function toggle(key, label, help)
    row(label, help, function()
      local v, changed = ui.Checkbox("##" .. Fade.keys[key], values[key])
      if changed then ui.SetSetting(Fade.keys[key], v) end
    end)
  end
  local function range(key, label, limit, format, help)
    row(label, help, function()
      local value = values[key]
      local v, changed = ui.SliderInt("##" .. Fade.keys[key], value, 0, limit, string.format(format, value))
      if changed then ui.SetSetting(Fade.keys[key], v) end
    end)
  end
  toggle("fade", "Fade while idle", "Set the default for this character's HUD. Numbered hotbars can fade together in Hotbar Manager.")
  note("Override these defaults in UI Managers or the frame menus for the Network Bar and minimap.")
  if not values.fade then return end
  range("fadeOpacity", "Idle opacity", 100, "%d %%", "At 0% a transparent window can still respond to hover.")
  range("fadeDelay", "Stay visible", 30000, "%d ms", "How long to stay visible after the last trigger.")
  range("fadeDuration", "Fade duration", 3000, "%d ms", "Time to fade in or out. Set to zero for an instant change.")
  toggle("fadeHover", "Show on hover", "Keep the element visible while the pointer is over it.")
  toggle("fadeChange", "Show on change", "Reveal the element when its contents change. Chat Window Manager can exclude background tabs. Timers and counters are ignored.")
  toggle("fadeCombat", "In combat", "Stay visible during server combat or while melee auto attack or ranged autofire is on.")
  toggle("fadeTarget", "Have a target", "Stay visible while you have a target.")
  toggle("fadePet", "Have a pet", "Stay visible while you have a pet.")
end

local function displayTab()
  section("Window", function()
    combo("window_mode", "Display Mode", { "Windowed", "Borderless Fullscreen", "Fullscreen" },
      "Windowed: a normal window. Borderless: a window covering the whole screen at the desktop's resolution "
      .. "(quick to switch away from). Fullscreen: exclusive, at the resolution below.")
    local mode = API.settings.Option("window_mode") or 0
    local res = API.settings.Option("resolution")
    if res ~= nil then
      row("Resolution", mode == 1 and "Borderless fullscreen always uses the desktop's resolution."
        or "The window's size (windowed) or the screen mode (fullscreen).", function()
        local choices = API.settings.OptionChoices("resolution")
        ui.BeginDisabled(mode == 1)
        if ui.BeginCombo("##resolution", choices[res + 1] or "Custom", ui.ComboFlags.HeightLarge) then
          for i, c in ipairs(choices) do
            if ui.Selectable(c .. "##r" .. i, i - 1 == res) then setOption("resolution", i - 1) end
          end
          ui.EndCombo()
        end
        ui.EndDisabled()
      end, "resolution")
    end
    combo("renderer", "Renderer", API.settings.OptionChoices("renderer"),
      "What draws the game. Changing it takes a restart: Restart, below, closes the game and starts it again with the "
      .. "new one. Metal uses the full scene on supported Macs. Experimental renderers differ in features such as "
      .. "ray tracing and upscaling. If one cannot start, Hailstone uses Vulkan.")
    combo("vsync", "Vertical Sync", { "Off", "On", "Adaptive" },
      "On: no tearing, the frame rate follows the monitor. Off: lowest latency, may tear. "
      .. "Adaptive: syncs, but tears instead of stuttering when a frame is late (where the driver supports it).")
  end)
  section("Frame Rates", function()
    combo("max_fps", "Frame Rate Limit", FPS_NAMES, "The most frames a second the client draws.\n"
      .. "Auto: a little under the display's refresh rate (138 at 144 Hz), which keeps a FreeSync or G-Sync "
      .. "display smooth without vsync's delay.", FPS)
    combo("background_fps", "Background Frame Rate", BG_FPS_NAMES,
      "The frame limit while another window has the focus: saves power and heat with the game in the background. "
      .. "At 0 nothing is drawn; the game, chat and scripts keep running.",
      BG_FPS)
  end)
  section("Character Models and Lighting (restart)", function()
    local restart = "Shared by all characters. Restart Hailstone to apply."
    check("MultiPassLighting", "Multi-pass Lighting", restart)
    local models = { "Old Models", "New Models" }
    combo("UseLuclinElementals", "Elementals", models, "Choose Old Models or New Models for elementals. " .. restart)
    combo("AllLuclinPcModelsOff", "Player Models", models,
      "New Models uses your choices below. Old Models overrides them without clearing them. " .. restart, { 1, 0 })
    if API.settings.Option("AllLuclinPcModelsOff") == 0 then
      for _, race in ipairs({ "Human", "Barbarian", "Erudite", "Wood Elf", "High Elf", "Dark Elf", "Half Elf",
                              "Dwarf", "Troll", "Ogre", "Halfling", "Gnome", "Iksar", "Vah Shir" }) do
        local key = "UseLuclin" .. race:gsub(" ", "")
        combo(key .. "Male", race .. " Male", models, restart)
        combo(key .. "Female", race .. " Female", models, restart)
      end
    end
  end)
  section("View", function()
    -- The character's choice overrides the initial Hero's Forge mask.
    combo("hero_forge_armor", "Hero's Forge Armor",
      { "None", "Me", "My Group", "My Raid", "All PCs", "Me + NPCs", "Group + NPCs", "Raid + NPCs", "All" },
      "Whose Hero's Forge armor is shown. Changes at once.")
    fieldOfView()
    shoulderOffset()
  end)
  -- Hailstone's isometric camera (docs/isometric.md): the iso_* options, also /camera.
  section("Isometric Camera", function()
    check("click_move", "Click to Move in Every Camera",
      "Click the ground to walk there, and click a door, an item or an NPC out of reach to walk to it and use it, "
      .. "in the other cameras too. The isometric camera always moves this way.")
    check("iso_camera", "Isometric Camera",
      "Look down on your character from above and to one side, and click to move. /camera iso and /camera behind "
      .. "switch too; a hot button with /camera toggle gives it a key.")
    slider("iso_pitch", "Pitch", 20, 89, deg, "How steeply the camera looks down.")
    slider("iso_fov", "Field of View", 10, 90, deg, "Degrees across the screen. Narrower looks flatter, more isometric.")
    combo("iso_wasd", "Movement Keys", { "Relative to the camera", "Classic" },
      "Relative to the camera: W, A, S and D move up, left, down and right on the screen and the turn keys turn the "
      .. "camera. Classic: as in the other cameras.")
    slider("iso_reveal", "See-Through Circle", 0, 60, function(v) return v == 0 and "Off" or (v .. " units") end,
      "Walls, trees and hills between the camera and your character are cut away in a circle this size round you.")
    check("iso_reveal_always", "See-Through Always",
      "Cut the circle even when nothing is in the way. Off: only while something hides your character.")
    check("iso_roof", "Lift Roofs and Ceilings",
      "Under a roof or a ceiling, everything above your head round you is taken away, so rooms and caves show "
      .. "from above.")
    check("iso_silhouette", "Silhouette Behind Walls", "Your character's outline shows where something still hides them.")
    check("iso_marker", "Click Marker", "A ring on the ground where a click is taking you.")
    check("iso_hover", "Highlight Under Cursor", "A ring under the character, door or item the mouse is over.")
  end)
  section("Idle fading", idleFadeOptions)
  section("Interface", function()
    row("Settings Profiles", "Save, copy or share settings. Review a code before importing it.", function()
      if ui.Button("Open Settings Profiles", -1, 0) then API.chat.Submit(1, "/settingsprofiles") end
    end)
    if API.layoutProfiles and API.layoutProfiles.List then
      row("Layout Profiles", "Save and switch between named window layouts and chat settings.", function()
        if ui.Button("Manage Profiles", -1, 0) then API.windows.Show("LayoutProfilesWindow", true) end
      end)
    end
    local uiName = API.settings.Option("ui_name")
    if uiName ~= nil then
      local names, info = API.settings.OptionChoices("ui_name"), API.settings.OptionChoices("ui_name_info")
      local packs = API.Supports("interfaces", "List") and API.interfaces.List() or {}
      local function infoOf(i)
        local d, input = (info[i] or ""):match("^(.-)\n(.*)$")
        return (d or "") .. ((input and input ~= "") and ("\nMade for: " .. input) or "")
      end
      row("User Interface", "The look and layout of every window, kept for this server. Installed UI addons appear here automatically.", function()
        if ui.BeginCombo("##ui_name", names[uiName + 1] or "?") then
          for i, n in ipairs(names) do
            local available = not packs[i] or packs[i].available ~= false
            ui.BeginDisabled(not available)
            if ui.Selectable(n .. "##ui" .. i, i - 1 == uiName) then setOption("ui_name", i - 1) end
            ui.EndDisabled()
            if ui.IsItemHovered(ui.HoveredFlags.DelayShort | ui.HoveredFlags.AllowWhenDisabled) then
              showTip(infoOf(i) .. (available and "" or ("\nUnavailable: " .. (packs[i].reason or ""))))
            end
          end
          ui.EndCombo()
        end
      end, "ui_name")
    end
    if API.Supports("interfaces", "Status") then
      for _, entry in ipairs(interfaceStatus(API.interfaces.Status())) do
        row(entry[1], "Interface loading information and diagnostics", function() ui.TextWrapped(entry[2]) end)
      end
    end
    -- The running UI's colour palettes (the global ui_palette its theme sets up: classic's palette.lua, modern's
    -- lib/theme.lua); a pick shows at once and is kept in the UI's own settings.
    if ui_palette then
      local list, current = ui_palette.list(), ui_palette.current()
      local shown = list[1] and list[1].name or "?"
      for _, p in ipairs(list) do if p.id == current then shown = p.name end end
      row("Colour Palette", "The colours of every window of this interface. Changes at once.", function()
        if ui.BeginCombo("##ui_palette", shown) then
          for _, p in ipairs(list) do
            if ui.Selectable(p.name .. "##pal" .. p.id, p.id == current) then ui_palette.set(p.id) end
            tip(p.description)
          end
          ui.EndCombo()
        end
      end)
    end
    row("Pet layout", "Stock uses your Unit Frame Manager design. Pack view shows additional pets when available.",
      petLayout.Combo)
    if petLayout.Current() ~= "Stock" then
      row("Show pet banner", "Use the larger illustrated header on all three pet dashboards.", petLayout.BannerCheckbox)
    end
    -- The original's General page font button and list (the system's faces; /fontface).
    local fonts = API.settings.OptionChoices("font_face")
    if fonts and #fonts > 0 then
      combo("font_face", "Current Font", fonts, "The face every window's text is drawn in (/fontface).")
    end
    combo("font_size", "Font Size", FONT_SIZE_NAMES,
      "The size of the text in every window. Takes effect at once. UI Scale sizes the windows too.", FONT_SIZES)
    combo("ui_scale", "UI Scale", SCALE_NAMES,
      "The size of the windows and text. Takes effect the next time the game starts.", SCALES)
    local want, now = API.settings.Option("ui_scale"), API.settings.Option("ui_scale_now")
    if want and want > 0 and now and want ~= now then
      note("Restart the game to change the UI scale (now " .. now .. " %).")
    end
    local refresh = API.settings.Option("ui_refresh_fps")
    if refresh ~= nil then
      local uncapped = 121 -- slider endpoint after 120 FPS, saved as 0 by the host option
      row("UI Refresh Rate", "Hailstone: caps routine HUD redraws independently of the game frame rate. Input can refresh the HUD immediately. Uncapped redraws it every frame.", function()
        local shown = refresh == 0 and "Uncapped" or (refresh .. " FPS")
        local v, changed = ui.SliderInt("##ui_refresh_fps", refresh == 0 and uncapped or refresh, 15, uncapped, shown)
        if changed then setOption("ui_refresh_fps", v >= uncapped and 0 or v) end
      end, "ui_refresh_fps")
    end
    combo("find_trail_style", "Find Trail", { "Gold line (default)", "Rainbow trail" },
      "Choose the gold ground line or thin, winding rainbow strands hovering a few feet above the terrain along your Find route.")
    check("item_compare", "Compare Items",
      "Hailstone: an item's tooltip and its details show what wearing it instead of what you wear would change: your HP, mana, AC, stats and resists as the game works them out, caps included.")
    check("login_character", "Character on Login Screen",
      "Show your picked character behind the login card from the start. Takes extra work when Hailstone starts and more power.")
    check("item_compare_verdict", "Upgrade Verdict",
      "Hailstone: the comparison also says Upgrade, Downgrade or Mixed, weighing the changes by what matters for your class. It is a guide: the numbers are always shown.")
    check("item_show_id", "Show Item ID",
        "Hailstone: shows the item ID at the bottom of the inspection window's description.")
    check("show_target_ring", "Show 3D Target Ring", "Show ground rings under your target and your raid's main assist targets.")
    check("tab_skip_pets", "Tab Skips Pets",
      "Hailstone: the NPC target keys (Tab, F8) skip players' pets and mercenaries.")
    check("tab_target_through_walls", "Tab Target Through Walls and Doors",
      "Hailstone: the NPC target keys (Tab, F8) also select NPCs behind walls and closed doors. Off, they skip them, as in the original.")
    check("tab_target_offscreen", "Tab Target Off-Screen",
      "Hailstone: the NPC target keys (Tab, F8) also select nearby NPCs outside the camera view, including behind you, as the original does.")
    check("replace_gem_spell", "Drop Replaces a Memorized Spell",
      "Hailstone: a spell dragged from the spell book onto a gem that holds another spell memorizes in its place. Off, forget the old spell first, as in the original.")
    check("hotbutton_extras", "More Hot Button States",
      "Hailstone: hot buttons of the Actions window's skills show their timers, Melee Attack lights while auto attack is on, Sit while sitting.")
    check("offer_layout_copy", "Offer Layouts to New Characters",
      "Hailstone: a character's first time in the world opens Copy Layout, to start from another character's windows, hot buttons and settings.")
    check("context_menus", "Allow Context Menus", "Right-clicking a window opens its menu.")
    check("player_menu", "Player Right-Click Menu",
      "Hailstone: right-clicking another player opens a menu (Send Tell, Invite to Group, Invite to Raid, Trade, Inspect) instead of inspecting them. Needs context menus allowed.")
    check("right_click_consider", "Right-Click to Consider",
      "Right-click an NPC to consider it, as the original client always does. Hailstone: turn it off to make the right click do nothing. NPCs with their own right-click interaction, such as merchants, keep that action.")
    check("right_click_corpse_consider", "Right-Click Corpse Consider",
      "Right-click a corpse you cannot loot, such as one out of range, to consider it and see its decay timer, as the original client always does. Hailstone: turn it off to make that right click do nothing.")
    -- menus.lua's menus.scale (this pack's look: the size its context menus draw at; Ctrl+wheel over a menu too)
    row("Menu Size", "The size of right-click menus and their text. Ctrl+mouse wheel over a menu changes it too.", function()
      local v = math.floor((tonumber(ui.GetSetting("menus.scale")) or 1.25) * 100 + 0.5)
      local nv, changed = ui.SliderInt("##menus.scale", v, 75, 200, v .. " %")
      if changed then ui.SetSetting("menus.scale", string.format("%.2f", nv / 100)) end
    end)
    -- inventory.lua's inventory.slot_size (default 36 px; 32..64 px)
    row("Inventory Slot Size", "The default size of worn and carried slots in the Inventory window (32 to 64 px). Resizing the window still scales the paper doll slots up to 64 px.", function()
      local v = math.floor((tonumber(ui.GetSetting("inventory.slot_size")) or 36) + 0.5)
      if v < 32 then v = 32 elseif v > 64 then v = 64 end
      local nv, changed = ui.SliderInt("##inventory.slot_size", v, 32, 64, v .. " px")
      if changed then ui.SetSetting("inventory.slot_size", tostring(nv)) end
    end)
    check("pet_window_popup", "Pet Window Auto-Popup", "The pet window opens when you get a pet.")
    check("target_click_help", "Target Click Shows Help",
      "Show help text when you left click on a target object or player.")
  end)
  section("Offscreen Group Indicators", indicatorOptions)
  -- Hailstone's accessibility options (game/accessibility.h; docs/dev-ui.md "Accessibility"), the player's own
  -- (hailstone.ini accessibility.*, shared by every character).
  section("Accessibility", function()
    check("con_labels", "Con Labels",
      "Hailstone: show con colors in words on targets, nameplates and extended targets.")
    combo("min_text_size", "Minimum Text Size", MIN_TEXT_NAMES,
      "Hailstone: no text in the windows is drawn smaller than this. Windows made for smaller text may crowd.",
      MIN_TEXT_SIZES)
    slider("screen_effects", "Screen Effects", 0, 100, pct,
      "Hailstone: how strongly full-screen effects show: the lightning's flash, the camera shaking and being drunk "
      .. "warping the view. 0 % turns them off.")
  end)
  -- Hailstone's target ring settings (app/target_ring.cpp; docs/graphics.md "The target ring"): its color for each
  -- con (the color picker, hs.ClickChild TargetRingColor<n>), how opaque and how bright it is, and its cues.
  section("Target Ring", function()
    check("target_ring_cues", "Cues",
      "Hailstone: the ring sweeps in when you change target, and turns faster and pulses while you auto attack.")
    check("target_ring_xray", "Through Models",
      "Hailstone: the part of the ring hidden behind characters and walls shows faintly through them.")
    slider("target_ring_opacity", "Opacity", 25, 200, pct, "How solid the ring is, against the con color's own.")
    slider("target_ring_glow", "Glow", 0, 100, pct, "How brightly the ring's core shines (with the bloom).")
    -- Max Size (game::cap_ring_radius): 4 .. 40 units, and the slider's top end (41) is Off, the original's size.
    local maxSize = API.settings.Option("target_ring_max_size")
    if maxSize ~= nil then
      row("Max Size", "Hailstone: the largest the ring gets, so a giant's or a dragon's does not fill the screen; "
          .. "a smaller ring is left as it is. About 6 is a human's. All the way right is Off: every ring at its "
          .. "own size, as on the original client.", function()
        local v = maxSize == 0 and 41 or maxSize
        local nv, changed = ui.SliderInt("##target_ring_max_size", v, 4, 41, v > 40 and "Off" or tostring(v))
        if changed and nv ~= v then setOption("target_ring_max_size", nv > 40 and 0 or nv) end
      end, "target_ring_max_size")
    end
    local canResetColours = true
    for i, con in ipairs(RING_CONS) do
      local name = "target_ring_color_" .. (i - 1)
      local rgb = API.settings.Option(name)
      if rgb then
        canResetColours = canResetColours and canChange(name)
        row(con[1], "Hailstone: the ring's color for a target that cons " .. con[2] .. ". Click to change it.", function()
          colorButton(name, rgb, "##ringcolor" .. i, "TargetRingColor" .. (i - 1))
        end, name)
      end
    end
    row("", nil, function()
      if not canResetColours then ui.BeginDisabled() end
      if ui.Button("Default Colors") and canResetColours then API.windows.ClickChild(WINDOW, "TargetRingColorDefault") end
      if not canResetColours then ui.EndDisabled() end
    end)
  end)
  -- The original's window fade sliders (COptionsWnd::WndNotification, CXWndManager::SetGlobal*): they set every
  -- window's value at once and keep it in the UI ini's [Main].
  section("Windows", function()
    local function global(label, key, default, count, write, text, tooltip)
      local raw = tonumber(API.settings.UiIni("Main", key) or "") or default
      local v = write.from(raw)
      row(label, tooltip, function()
        local nv, changed = ui.SliderInt("##" .. key, v, 0, count - 1, text(v))
        if changed and nv ~= v then API.settings.SetUiIni("Main", key, tostring(write.to(nv))) end
      end)
    end
    global("Window Transparency", "GlobalAlpha", 255, 230,
      { from = function(a) return math.max(0, a - 26) end, to = function(v) return v + 26 end },
      function(v) return string.format("%d %%", (v + 26) * 100 // 255) end,
      "How opaque every window is when the mouse is over it.")
    global("Fade-to Transparency", "GlobalFadeToAlpha", 128, 256,
      { from = function(a) return a end, to = function(v) return v end },
      function(v) return string.format("%d %%", v * 100 // 255) end,
      "How opaque a window becomes once the mouse has left it: the windows with Fades ticked in their right-click menu.")
    global("Fade Delay (seconds)", "GlobalFadeDelay", 2000, 21,
      { from = function(ms) return ms // 500 end, to = function(v) return v * 500 end },
      function(v) return string.format("%.1f", v * 0.5) end,
      "How long a window with Fades waits after the mouse leaves it before it fades.")
    global("Fade Duration (seconds)", "GlobalFadeDuration", 500, 20,
      { from = function(ms) return math.max(0, ms // 500 - 1) end, to = function(v) return (v + 1) * 500 end },
      function(v) return string.format("%.1f", v * 0.5 + 0.5) end,
      "How long a window takes to fade, in or out.")
    -- Hailstone: the window dock (dock.lua, lib/hud.lua)
    row("Window Dock",
      "Hailstone: the roll-up button beside a window's close box puts the window in the dock, a strip with a button " ..
      "for each. Off: the window rolls up to its title bar.", function()
        local v, changed = ui.Checkbox("##hud.dock", ui.GetSetting("hud.dock") == "1")
        if changed then ui.SetSetting("hud.dock", v and "1" or "0") end
      end)
    -- Hailstone: whether a window closed rolled up opens rolled up again (lib/hud.lua hud.Dialog; hud.reopen)
    row("Reopened Windows",
      "Hailstone: a window you close while it is rolled up opens rolled up again (Keep rolled up), or always opens " ..
      "unrolled (Always unrolled).", function()
        local current = ui.GetSetting("hud.reopen") == "unrolled" and 2 or 1
        if ui.BeginCombo("##hud.reopen", REOPEN_LABELS[current]) then
          for i, label in ipairs(REOPEN_LABELS) do
            if ui.Selectable(label, i == current) then ui.SetSetting("hud.reopen", REOPEN_VALUES[i]) end
          end
          ui.EndCombo()
        end
      end)
    -- Hailstone: grid snapping for dragged windows (lib/snap.lua; also in every window's right-click menu)
    local snapOn = snap.On()
    row("Snap Windows to Grid",
      "Hailstone: a dragged window lines up on a grid. Hold Shift while dragging to place it freely.", function()
        local v, changed = ui.Checkbox("##hud.snap", snapOn)
        if changed then ui.SetSetting("hud.snap", v and "1" or "0") end
      end)
    if snapOn then
      row("Grid Size", "The grid's spacing, in pixels at a UI scale of 100 %.", function()
        local v, changed = ui.SliderInt("##hud.snap.size", snap.Size(), snap.MIN_SIZE, snap.MAX_SIZE)
        if changed then ui.SetSetting("hud.snap.size", tostring(v)) end
      end)
    end
  end)
  -- The original's Particles tabs (Spell, Environment, Actor): each kind's density (COptionsWnd's density combos;
  -- /particledensity sets the environment's).
  -- Hailstone: particle sets (docs/graphics.md "Particle sets"): each row has a Solo, a Group and a Raid choice; the
  -- client uses the set that matches the player's grouping (a raid over a group), and a Group or Raid choice left at
  -- "Same as solo" follows the Solo one.
  section("Particles", function()
    slider("SpellParticleOpacity", "Spell Opacity (restart)", 0, 100, pct, "Spell particle opacity for all characters.")
    slider("ActorParticleOpacity", "Actor Opacity (restart)", 0, 100, pct, "Actor particle opacity for all characters.")
    local DENSITIES = { "Off", "Low", "Medium", "High" }
    local SET_CHOICES = { "Same as solo", "Off", "Low", "Medium", "High" }
    local SETS = { { key = nil, label = "Solo" }, { key = "group", label = "Group" }, { key = "raid", label = "Raid" } }
    local inForce = API.settings.Option("particle_set") -- 0 solo, 1 group, 2 raid; nil: no sets
    local gap = 6 * U
    local function columnWidth() return (ui.GetContentRegionAvail() - 2 * gap) / 3 end
    local function pick(id, choices, v, w)
      ui.SetNextItemWidth(w)
      if ui.BeginCombo("##" .. id, choices[v + 1] or tostring(v)) then
        for i, c in ipairs(choices) do
          if ui.Selectable(c .. "##" .. i, i - 1 == v) then setOption(id, i - 1) end
        end
        ui.EndCombo()
      end
    end
    local function sets(name, label, tooltip)
      if inForce == nil then return combo(name, label, DENSITIES, tooltip) end
      local solo = API.settings.Option(name)
      if solo == nil then
        lastRowShown = false
        return
      end
      row(label, tooltip, function()
        local w = columnWidth()
        pick(name, DENSITIES, solo, w)
        for s = 2, 3 do
          local id = SETS[s].key .. "." .. name
          ui.SameLine(0, gap)
          pick(id, SET_CHOICES, API.settings.Option(id) or 0, w)
        end
      end, name)
    end
    if inForce ~= nil and search == "" then
      row("Particle Set", "Solo, in a group, in a raid: the client switches as you join or leave a group or raid, a "
        .. "raid first. A Group or Raid choice left at \"Same as solo\" follows the Solo one.", function()
        local w = columnWidth()
        for s, set in ipairs(SETS) do
          if s > 1 then ui.SameLine(0, gap) end
          local text = s == inForce + 1 and (set.label .. " (now)") or set.label
          if s == inForce + 1 then
            local a = C.accent
            ui.TextColored(a[1], a[2], a[3], a[4], text)
          else
            ui.TextDisabled(text)
          end
          ui.SameLine(0, 0)
          ui.Dummy(math.max(0, w - ui.CalcTextSize(text)), 0)
        end
      end)
    end
    sets("spell_particle_density", "Spell Particle Density", "How many particles spells give off.")
    -- Hailstone: whose spells, each on top of the spell density (the original's "On For" filter is not offered).
    sets("spell_particles_self", "Your Spell Particles",
      "Spells you cast and spells that land on you, on top of the spell particle density.")
    sets("spell_particles_players", "Other Players' Spell Particles",
      "Spells other players cast, on top of the spell particle density.")
    sets("spell_particles_npcs", "NPC Spell Particles",
      "Spells NPCs cast, pets and mercenaries included, on top of the spell particle density.")
    check("spell_crowd_limit", "Thin Crowded Spell Effects",
      "When very many spell effects cover the screen at once, as in a raid, the largest ones show fewer particles, so "
        .. "the screen does not turn white or black. Spells you or your pets cast and smaller effects stay whole.")
    sets("environment_particle_density", "Environment Particle Density",
      "How many particles the zone's clouds give off: torches, braziers, smoke and mist (/particledensity, which "
        .. "changes the set in use).")
    sets("actor_particle_density", "Actor Particle Density", "How many particles creatures and glowing weapons give off.")
  end)
  section("Picture", function()
    ticks("brightness", "Brightness", function(t) return string.format("%+d %%", (t - 10) * 10) end,
      "Lifts or lowers the whole picture (not the UI).")
    ticks("contrast", "Contrast", function(t) return string.format("%d %%", 50 + t * 5) end,
      "Spreads or narrows the picture's light and dark.")
    ticks("gamma", "Gamma", function(t) return string.format("%.2f", 0.5 + t * 0.05) end,
      "Brightens (higher) or darkens (lower) the shadows and mid tones.")
    if search == "" then
      ui.TableNextRow()
      ui.TableNextColumn()
      ui.TableNextColumn()
      if ui.Button("Reset Picture", 0, 0) then
        for _, o in ipairs({ "brightness", "contrast", "gamma" }) do setOption(o, 10) end
      end
    end
  end)
end

-- The RoF2 asset folder the game reads (hailstone.ini assets.path); the picker changes it on the login screen.
local function gameFiles()
  local pick = API.settings.Option("asset_folder_pick")
  if pick ~= nil then
    section("Game Files", function()
      row("Asset Folder", "Hailstone reads your game files from this folder.", function()
        ui.TextWrapped(API.settings.OptionChoices("asset_folder")[1] or "?")
      end)
      if search == "" then
        ui.TableNextRow()
        ui.TableNextColumn()
        ui.TableNextColumn()
        if pick == 0 then
          if ui.Button("Change Asset Folder", 0, 0) then API.settings.SetOption("asset_folder_pick", 1) end
          tip("Shows the folder picker on the login screen (after camping out), or the next time the game starts.")
        else
          if ui.Button("Keep This Folder", 0, 0) then API.settings.SetOption("asset_folder_pick", 0) end
        end
        if pick ~= 0 then
          note(API.settings.Option("asset_folder_override") == 1
            and "Started with --game-dir or EQ_GAME_DIR: that folder is used while it is given."
            or "The folder picker shows on the login screen: camp out to choose another asset folder.")
        end
      end
    end)
  end
end

-- ---------------------------------------------------------------- Graphics
-- Quality presets: each sets the costlier settings together; "Custom" when the settings match none.
local PRESETS = {
  { name = "Low", shadows = 0, light_shadows = 0, msaa = 0, ao = 0, distance_blur = 0, view_distance = 2 },
  { name = "Medium", shadows = 1, light_shadows = 4, msaa = 3, ao = 0, distance_blur = 1, view_distance = 4 },
  { name = "High", shadows = 2, light_shadows = 8, msaa = 3, ao = 1, distance_blur = 1, view_distance = 6 },
  { name = "Ultra", shadows = 3, light_shadows = 8, msaa = 2, ao = 1, distance_blur = 1, view_distance = 12 },
}
local PRESET_KEYS = { "shadows", "light_shadows", "msaa", "ao", "distance_blur", "view_distance" }

local presetValues = {}
local function currentPreset()
  for _, key in ipairs(PRESET_KEYS) do presetValues[key] = API.settings.Option(key) end
  for i, p in ipairs(PRESETS) do
    local same = true
    for _, k in ipairs(PRESET_KEYS) do
      if presetValues[k] ~= p[k] then same = false break end
    end
    if same then return i end
  end
end

local msaaAtStart -- the MSAA sample count changes at the next start or Apply: the setting the renderer was made with
local upscalerAtStart -- so does the upscaler
local graphicsMade -- Option "graphics_applied": the renderer made again (Apply, or its undoing) since these were read
local packAtStart -- so does the texture pack
local undoPreset
local presetHelp = "Sets shadows, anti-aliasing, ambient occlusion, distance blur and view distance together."

-- The Anti-aliasing choices: 0 Off, 1 2x MSAA, 2 4x MSAA, 3 SMAA (app/anti_aliasing_option.h). Off and SMAA both
-- draw with one sample, so only a change of the sample count waits for Apply or a restart; SMAA applies at once.
local SMAA_CHOICE = 3
local function aaSamplesChoice(choice)
  return choice == SMAA_CHOICE and 0 or choice
end
local function aaNeedsRestart(choice)
  return choice ~= nil and msaaAtStart ~= nil and aaSamplesChoice(choice) ~= aaSamplesChoice(msaaAtStart)
end

local function rememberGraphicsStart()
  local made = API.settings.Option("graphics_applied") or 0
  if made ~= graphicsMade then
    graphicsMade = made
    msaaAtStart, upscalerAtStart = nil, nil
  end
  msaaAtStart = msaaAtStart or API.settings.Option("msaa")
  upscalerAtStart = upscalerAtStart or API.settings.Option("upscaler")
end

-- A note for a setting the renderer takes when it is made (app/graphics_apply.h): Apply makes it again, upscaler
-- add-ons included, unless the settings kept down after a lost graphics device wait for a restart
-- (Option "apply_graphics").
local function applyNote(what)
  if API.settings.Option("apply_graphics") == 1 then
    note("Press Apply below to change " .. what .. ". The zone loads again.")
  else
    note("Restart the game to change " .. what .. ".")
  end
end

local function choosePreset(preset)
  local previous = {}
  for _, key in ipairs(PRESET_KEYS) do
    local value = presetValues[key]
    if canChange(key) and value ~= nil and value ~= preset[key] then
      previous[key] = value
      setOption(key, preset[key])
    end
  end
  if next(previous) then undoPreset = { previous = previous, preset = preset } end
end

local function canUndoPreset()
  if not undoPreset then return false end
  for key in pairs(undoPreset.previous) do
    if not canChange(key) or API.settings.Option(key) ~= undoPreset.preset[key] then return false end
  end
  return true
end

local function presetButtons(selected)
  local width = ui.GetContentRegionAvail()
  local columns = width < 285 * U and 2 or #PRESETS
  local buttonWidth = (width - 9 * U * (columns - 1)) / columns
  for i, preset in ipairs(PRESETS) do
    if (i - 1) % columns ~= 0 then ui.SameLine() end
    if i == selected then
      local a, t = C.accent, C.onAccent
      ui.PushStyleColor(ui.Col.Button, a[1], a[2], a[3], a[4])
      ui.PushStyleColor(ui.Col.Text, t[1], t[2], t[3], t[4])
    end
    local pressed = ui.Button(preset.name, buttonWidth, 31 * U)
    if i == selected then ui.PopStyleColor(2) end
    if pressed then choosePreset(preset) end
  end
  if not selected then ui.TextDisabled("Custom settings") end
end

local function graphicsPreset()
  if search ~= "" then
    if searchMatch("Graphics Preset", presetHelp) then
      resultHeading()
      heading("Graphics Preset")
      presetButtons(currentPreset())
      ui.Spacing()
    end
    return
  end
  local selected = currentPreset()
  local f = C.frame
  local width = ui.GetContentRegionAvail()
  local height = (width < 390 * U and 105 or 88) * U
  if width < 301 * U then height = height + 36 * U end
  if not selected then height = height + 19 * U end
  ui.PushStyleColor(ui.Col.ChildBg, f[1], f[2], f[3], f[4])
  local visible = ui.BeginChild("##graphics-presets", 0, height, true)
  ui.PopStyleColor()
  if visible then
    ui.Text("Graphics Preset")
    ui.TextWrapped(presetHelp)
    presetButtons(selected)
  end
  ui.EndChild()
  ui.Spacing()
end

local function graphicsTab()
  rememberGraphicsStart()
  section("Quality", function()
    -- 0 Low, 1 Medium, 2 High (render/graphics_tier.h): what the first start picked for this computer.
    local tier = API.settings.Option("gpu_tier")
    if tier ~= nil then
      local tierName = ({ [0] = "Low", [1] = "Medium", [2] = "High" })[tier] or "High"
      row("Detect", "Sets the graphics this computer's graphics card and processor suit, as the first start did: "
          .. tierName .. " here (Low also uses the classic lighting, without upscaling or radial flora). Anti-aliasing and the upscaler change the next time the game starts.", function()
        if ui.Button("Use " .. tierName .. " for This Computer", 0, 0) then setOption("detect_graphics", 1) end
      end, "detect_graphics")
    end
    combo("shadows", "Shadows", { "Off", "Low", "Medium", "High" },
      "Sun and moon shadows (modern lighting). Higher is sharper and slower.")
    combo("light_shadows", "Point Light Shadows", { "Off", "1", "2", "3", "4", "5", "6", "7", "8" },
      "How many nearby lights can cast shadows at once in Modern lighting, including carried lights and spells.")
    check("shadow_keep", "Keep Sun Shadows",
      "The sun's shadows are redrawn when something in them changes (modern lighting). Applies at once.")
    slider("shadow_clip_plane", "Shadow Clip Plane", 0, 100,
      function(v) return string.format("%d (%d units)", v, v * 5 + 10) end,
      "How far from the camera characters cast shadows (the original's advanced display setting; /shadows on <n>).")
    combo("msaa", "Anti-aliasing", { "Off", "2x MSAA", "4x MSAA", "SMAA" },
      "MSAA smooths edges by drawing extra samples of every pixel; it takes effect with Apply or the next time the game starts. "
        .. "SMAA smooths the edges it finds in the finished picture: much cheaper, but it can miss very thin lines "
        .. "and texture detail. With modern lighting (Vulkan) it also calms far buildings and ground while you move, for "
        .. "a little more GPU time and graphics memory. Switching between Off and SMAA applies at once.")
    if aaNeedsRestart(API.settings.Option("msaa")) then
      applyNote("anti-aliasing")
    end
    -- 0 Off, -1 Fast (Vulkan only), 1 FSR 1, 2 Temporal, 3 FSR 3.1, then 4 on the renderer's own (MetalFX) and the
    -- upscaler add-ons installed (render/temporal.h upscaler_choice); every one from 2 on is temporal.
    if (upscalerAtStart or 0) >= 2 then
      note("The temporal upscalers smooth edges themselves: MSAA and SMAA are off while one is on.")
    end
    local fastUpscale = API.settings.Option("fast_upscale") == 1
    local upscalers = { "Off", "AMD FSR 1", "Temporal (TAA)", "AMD FSR 3.1" }
    local upscalerValues = { 0, 1, 2, 3 }
    if fastUpscale then
      table.insert(upscalers, 2, "Fast")
      table.insert(upscalerValues, 2, -1)
    end
    local providerValue = 4 -- render/temporal.h kFirstProviderChoice
    for _, name in ipairs(API.settings.OptionChoices("upscaler_providers") or {}) do
      upscalers[#upscalers + 1] = name
      upscalerValues[#upscalerValues + 1] = providerValue
      providerValue = providerValue + 1
    end
    -- One paragraph for each choice, in the list's order.
    local upscalerHelp = "Off: Draws the 3D world at full size with no upscaling and no Frame Generation."
      .. (fastUpscale and "\n\nFast: Fastest but least pretty upscale. For very low end computers." or "")
      .. "\n\nAMD FSR 1: Sharpens each frame on its own, below a render scale of 100."
      .. "\n\nTemporal (TAA): Hailstone's own. Builds a smooth picture over several frames at every render scale and replaces MSAA."
      .. "\n\nAMD FSR 3.1: AMD's. Also builds a smooth picture over several frames at every render scale and replaces MSAA."
      .. "\n\nMetalFX: Apple's, with the Metal renderer on a Mac."
      .. "\n\nAdd-ons: Upscalers installed as add-ons work as FSR 3.1 does. One the graphics card cannot run falls back to FSR 3.1."
      .. (fastUpscale and "\n\nOff, Fast and AMD FSR 1 switch at once. The others take effect with Apply or the next time the game starts."
        or "\n\nTakes effect with Apply or the next time the game starts.")
    combo("upscaler", "Upscaler", upscalers, upscalerHelp, upscalerValues)
    local upscaler = API.settings.Option("upscaler")
    local active = API.settings.Option("active_upscaler")
    if active and active ~= upscaler then
      local activeName = "an add-on"
      for i, v in ipairs(upscalerValues) do if v == active then activeName = upscalers[i] end end
      note("Currently running " .. activeName)
    end
    -- Off, Fast and FSR 1 draw the same way (all Fsr1), so a change between them needs no restart.
    if upscaler ~= nil and upscalerAtStart ~= nil and upscaler ~= upscalerAtStart
        and (upscaler >= 2 or upscalerAtStart >= 2) then
      applyNote("the upscaler")
    end
    -- A Low computer (render/graphics_tier.h): FSR 3.1 and frame generation cost more than they give back there.
    if tier == 0 and (upscaler == 3 or API.settings.Option("frame_gen") == 1) then
      note("AMD FSR 3.1 and Frame Generation are slow on this computer's graphics: Off or AMD FSR 1 is faster here.")
    end
    -- Off draws at full size without frame generation: the settings below would do nothing.
    local off = upscaler == 0
    -- The usual presets (render/temporal.h UpscaleQuality), each a render scale; Custom is the slider's own.
    local temporal = (upscalerAtStart or 0) >= 2
    if not off then
      combo("upscale_quality", "Upscale Quality",
        { temporal and "Native AA" or "Native (no anti-aliasing)", "Quality", "Balanced", "Performance",
          "Ultra Performance", "Custom" },
        "Native draws the 3D world at full size (with Temporal or FSR 3.1 that is anti-aliasing alone). Quality, Balanced, Performance and Ultra Performance draw it at 67, 59, 50 and 33 % and upscale it: lower is faster and softer. Custom is the Render Scale below.")
      -- Frame generation needs a temporal upscaler running: one chosen but not yet started shows it with a note.
      if temporal or (upscaler or 0) >= 2 then
        check("frame_gen", "Frame Generation",
          "Shows a frame made between each two the game draws, from their motion: smoother movement on a high refresh rate screen. The game then draws at most half the refresh rate, keeps vertical sync on and reacts a little later. Needs a temporal upscaler: Temporal, AMD FSR 3.1, MetalFX or an add-on's.")
        if not temporal and API.settings.Option("frame_gen") == 1 then
          note("Frame Generation starts when the new upscaler does, after Apply or a restart.")
        end
      end
      slider("render_scale", "Render Scale", 33, 100, pct,
        "Draws the 3D world at this share of its size and upscales it. Lower is faster and softer; the interface stays sharp.")
      if (API.settings.Option("render_scale") or 100) < 100 or temporal then
        ticks("sharpness", "Upscale Sharpening", function(t) return pct(t * 5) end,
          "How much the upscaled picture is sharpened.")
      end
    end
    check("ao", "Ambient Occlusion", "Soft contact shadows where surfaces meet (modern lighting).")
    check("ao_half", "Half-Size Ambient Occlusion",
      "Works out the contact shadows at half size: faster at high resolutions, and a little softer (modern lighting).")
    check("distance_blur", "Distance Blur", "Softens the far distance a little (modern lighting).")
    combo("render_preset", "Rendering preset", { "Original", "Economy", "Balanced", "Cinematic" }, "Applies with Apply or at the next start. Individual choices override the preset.")
    combo("gpu_culling", "GPU culling", { "Adaptive", "CPU", "GPU" }, "Adaptive: the GPU skips scenery hidden behind other scenery, where that saves time. It needs modern lighting, the depth pre-pass and single-sample depth; without them the CPU draws as usual. Applies with Apply or at the next start.", { 2, 1, 3 })
    combo("actor_stream", "Character streaming", { "Preset", "Off", "On" }, "Applies with Apply or at the next start. Individual choices override the preset.")
    combo("animation_lod", "Distant animation LOD", { "Preset", "Off", "On" }, "Applies with Apply or at the next start. Individual choices override the preset.")
    combo("horizon_ao", "Horizon AO", { "Preset", "Off", "On" }, "Applies with Apply or at the next start. Individual choices override the preset.")
    combo("indirect_light", "Indirect light", { "Preset", "Off", "On" }, "Applies with Apply or at the next start. Individual choices override the preset.")
    check("ray_light", "Ray-traced indirect lighting",
      "Experimental. Requires modern lighting and Vulkan ray queries. Off by default for every preset. Applies with Apply or at the next start.")
    combo("planar_water", "Water reflections", { "Preset", "Off", "On" }, "Applies with Apply or at the next start. Individual choices override the preset.")
    combo("light_shafts", "Cloud shadows and shafts", { "Preset", "Off", "On" }, "Applies with Apply or at the next start. Individual choices override the preset.")
    combo("world_light", "Local lighting and soft shadows", { "Preset", "Off", "On" }, "Applies with Apply or at the next start. Includes local character light, materials, exposure and terrain.")
    combo("world_fx", "Mist and world interactions", { "Preset", "Off", "On" }, "Applies with Apply or at the next start. Includes footprints, ripples and weather detail.")
    combo("surface_detail", "Material and foliage detail", { "Preset", "Off", "On" }, "Applies with Apply or at the next start. Individual choices override the preset.")
    check("depth_prepass", "Depth Pre-pass",
      "Draws the zone's shapes once without lighting first, then lights only what is in front, so surfaces hidden behind others are not lit (modern lighting). Applies at once, so you can compare.")
    combo("zone_light", "Coarse Lamp Light", { "Off", "Automatic, fine (2 x 1)", "Automatic (2 x 2)" },
      "Works out the light of lamps, torches and spells on the zone at a coarser rate where many lamps shine, " ..
      "and leaves views with few lamps as they are; sunlight and textures stay sharp, so it saves GPU time in lit " ..
      "cities with a difference that is hard to see. Needs modern lighting, the depth pre-pass, MSAA off and a GPU " ..
      "with variable-rate shading; works with SMAA and every upscaler. Applies at once.")
    combo("actor_lamps", "Character Lamp Light", { "Exact", "Fast" },
      "Exact: every zone lamp lit at every pixel of a character. Fast: lamps far from a character and without " ..
      "a shadow are worked out once per character; slightly faster, a small change to the picture " ..
      "(modern lighting). Applies at once.")
    check("relief", "Ground Relief",
      "Texture packs built with photo ground and maps give the ground depth up close: stones and grass clumps hide one another and cast small shadows (modern lighting). Applies at once.")
    check("horizon_hills", "Horizon Hills",
      "Land, hills and mountains past the edges of outdoor zones, in the zone's own ground, so the world does not end in haze (modern lighting; scenery only).")
    check("zone_fog", "Zone Edge Fog",
      "A fog bank on the ground past the edges of outdoor zones, so the world fades into mist at a zone line instead of ending; the far mountains rise out of it (modern lighting).")
    check("volumetric_clouds", "Volumetric Clouds",
      "Clouds with depth that drift with the wind, light with the sun and close over in a storm, in place of the painted cloud layer (modern lighting, open skies). Turn off if the frame rate drops outdoors.")
    check("breath", "Breath in the Cold",
      "While snow falls or lies on the ground, and always in frozen zones such as Everfrost and the Velious wastes, people and creatures near you breathe out puffs of mist, quicker when they run. Uses the actor particle density.")
    slider("tree_detail", "Tree Detail Distance", 50, 200, pct,
      "How far a texture pack's generated trees keep their full and middle detail. Lower is faster; further trees turn to simpler ones sooner.")
    slider("flag_sway", "Flag Movement", 0, 200, pct,
      "How far flags on poles ripple in the wind (modern lighting). 100% is normal; 0% keeps them still.")
    slider("flag_sway_speed", "Flag Speed", 0, 200, pct,
      "How fast flags on poles ripple (modern lighting). 100% is normal; a storm still hurries them.")
    slider("banner_sway", "Banner Movement", 0, 200, pct,
      "How far banners and flags hanging from a bar sway in the wind (modern lighting). 100% is normal; 0% keeps them still. They never swing into the wall behind them, and move less indoors.")
    slider("banner_sway_speed", "Banner Speed", 0, 200, pct,
      "How fast hanging banners sway (modern lighting). 100% is normal; a storm still hurries them.")
    check("ground_npcs", "Ground Floating NPCs",
      "Draws an NPC the server left standing in the air on the ground below it (up to 50 units). Flying and levitating NPCs stay up.")
    ticks("bloom", "Bloom", function(t) return pct(t * 5) end, "A glow around bright lights and the sun.")
    ticks("view_distance", "View Distance", function(t) return string.format("%.2fx", 1 + t * 0.25) end,
      "How far the modern lighting draws, times the original's distance.")
    ticks("clip_plane", "Far Clip Plane", function(t) return pct(t * 100 // 20) end,
      "The original's view distance setting (the classic lighting draws this far; modern multiplies it).")
  end)
  -- Hailstone's grass: Close and Far have the same rows in the same order, then what one of them alone has.
  local function units(v) return string.format("%d units", v) end
  local function degrees(v) return string.format("%d degrees", v) end
  section("Grass - All", function()
    -- The presets: each sets every grass slider but Flora Distance; Custom once one is moved off them.
    local tweaks = API.settings.OptionChoices("grass_tweaks")
    if tweaks ~= nil and #tweaks > 0 then
      combo("grass_tweaks", "Grass Preset", tweaks,
        "Sets the sliders of all four Grass groups together, all but Flora Distance. Default is full grass near you that gets thinner and taller further out. Old is as much grass as there was before these sliders, which is faster. Moving a slider makes it Custom, and choosing Custom later brings your own settings back.")
      if API.settings.Option("grass_slope_waits") == 1 then applyNote("where the grass grows") end
    end
    check("grass", "Radial Flora",
      "Grass, flowers and ferns on the newer zones' open ground, and Hailstone's grass on classic zones such as East Commonlands (/showgrass).")
    slider("flora_distance", "Flora Distance", 400, 2400, units,
      "How far round the camera shrubs, flowers, ferns and the newer zones' own plants are drawn. Past 400 units they thin out with distance. Further is slower. Hailstone's grass has its own: End Distance under Grass - Far.")
    slider("night_life", "Fireflies and Wisps", 0, 200, pct,
      "How many groups of fireflies and will-o-wisps gather over the grass outdoors on clear nights, and how many are in each (modern lighting). The nearest groups light the ground faintly. 0% is none.")
    slider("grass_blade_width", "Blade Width", 25, 300, pct,
      "How wide each blade of Hailstone's grass is, near and far. Wider covers more of the ground.")
    slider("grass_face", "Face Camera", 0, 100, pct,
      "How far the blades of Hailstone's grass turn their flat side to the camera, which makes it look fuller (modern lighting). 0% is not at all.")
    slider("grass_moss_height", "Moss Grass Height", 25, 100, pct,
      "How tall Hailstone's grass stands on moss, next to its height on other ground. Only the Ruined City of Dranik, the Bloodfields and the Causeway say where their moss is. 100% is as tall as the rest; shorter shows more of the ground.")
    slider("grass_fade_amount", "Fade Out Amount", 0, 100, pct,
      "How far the grass shrinks into the ground at End Distance (Grass - Far) and past Slope Fade Distance, and the other plants at the edge of Flora Distance. 100% is all the way, so none appears suddenly as you move. 0% turns the fade off: grass keeps its full height all the way, and appears at the edge as you move.")
    if API.settings.Option("grass_fade_amount") ~= 0 then
      slider("grass_fade_length", "Fade Out Length", 0, 100, function(v)
          return string.format("%d%% (%d units)", v, (API.settings.Option("grass_far_end") or 0) * v // 100)
        end,
        "How far before End Distance (Grass - Far) the fade starts, as a share of that distance (the units shown). Other plants take the same share of Flora Distance. 20% is normal; 100% starts it right by you.")
    end
    slider("grass_slope_limit", "Slope Limit", 45, 90, degrees,
      "The steepest ground that grows grass on the classic zones. 45 is each zone's own limit; higher grows it on steeper hills and cliffs too, which is slower.")
    if API.settings.Option("grass_slope_waits") == 1 then applyNote("where the grass grows") end
    slider("grass_slope_start", "Slope Start Angle", 0, 80, degrees,
      "How steep the ground must be before Slope Thickness and Slope Lean begin. Both grow gradually from there. Lower thickens gentler slopes too, which is slower.")
    slider("grass_slope_thickness", "Slope Thickness", 0, 1000, pct,
      "How much more of Hailstone's grass grows on slopes, so they look covered: a little from Slope Start Angle, steadily more the steeper the ground. It adds to what the close and far Grass Density grow. 0% is none; higher is thicker and slower.")
    slider("grass_lean", "Slope Lean", -300, 300, pct,
      "How far the blades of Hailstone's grass lean on slopes. It starts at Slope Start Angle and goes by the slope: the steeper, the closer they lie to it. Over 0% they lean uphill, under 0% they hang downhill, and 0% is upright.")
    if API.settings.Option("grass_fade_amount") ~= 0 then
      slider("grass_slope_fade", "Slope Fade Distance", 0, 1000, units,
        "How far from your character the grass that Slope Thickness adds stays at full height. It shrinks away over Slope Fade Length past that. Higher is slower.")
      slider("grass_slope_fade_length", "Slope Fade Length", 0, 500, units,
        "How far past Slope Fade Distance the grass that Slope Thickness adds takes to shrink away. 0 ends it at once.")
    end
  end)
  section("Grass - Close", function()
    slider("grass_density", "Grass Density", 25, 300, pct,
      "How thick Hailstone's grass on the classic zones grows round your character, out to Grass Distance. Lower is sparser and faster; higher is thicker and slower.")
    slider("grass_length", "Grass Length", 25, 200, pct,
      "How long the blades of Hailstone's grass are round your character, out to Grass Distance. 100% is each zone's normal length.")
    slider("grass_full_distance", "Grass Distance", 40, 200, units,
      "How far the close grass keeps its full thickness and length, counted from your character. From there it changes gradually into the far grass. Further is slower.")
  end)
  section("Grass - Far", function()
    slider("grass_density_far", "Grass Density", 0, 300, pct,
      "How thick Hailstone's grass is from Start Distance on. It is never thicker than the close grass. 0% grows none out there. Lower is sparser and faster; higher is thicker and slower.")
    slider("grass_length_far", "Grass Length", 25, 200, pct,
      "How long the blades of Hailstone's grass are from Start Distance on. 100% is each zone's normal length.")
    slider("grass_far_start", "Start Distance", 50, 600, units,
      "How far from your character the close grass has fully changed into the far grass. It is always a little further out than the close Grass Distance. Further is thicker and slower.")
    slider("grass_far_end", "End Distance", 50, 2400, units,
      "How far from your character Hailstone's grass is drawn at all. Nearer is faster. Past 1,200 units it uses wider, sparser squares. Flora Distance is for the other plants and does not change it.")
    slider("grass_far_widening", "Blade Widening", 0, 200, pct,
      "How much wider the blades get with distance, to cover for there being fewer. 100% is normal, up to 2.3 times as wide; 0% keeps them as wide as near you.")
    check("grass_wide_squares", "Wide Squares",
      "Draws fewer squares of the far grass and makes each one wider to fill the gaps. Off keeps every square as it is near you, out to 1,200 units, which is thicker and slower the further End Distance is.")
    if API.settings.Option("grass_wide_squares") == 1 then slider("grass_wide_start", "Wide Squares Start", 50, 1100, units,
      "How far from your character the squares start to widen. They are twice as wide 120 units past it, and four times by twice as far as that. Nearer is faster.") end
    check("grass_far_plain", "Flat Blades",
      "Thins the far grass a second time and turns each tuft into one flat blade. Off keeps full tufts at this Grass Density all the way out, which is slower.")
    if API.settings.Option("grass_far_plain") == 1 then slider("grass_plain_distance", "Flat Blades Distance", 60, 1700, units,
      "How far from your character all the grass has become flat blades. It changes gradually from Start Distance to here, and is always a little further out than that. Nearer is faster.") end
  end)
  section("Grass - Above", function()
    slider("grass_fill", "Fill Amount", 0, 700, pct,
      "How much new grass grows in round your character as you zoom out and look down, in a circle that widens with the zoom, so less bare ground shows. First person has none. 0% is none; higher is thicker and slower.")
    slider("grass_fill_angle", "Fill Start Angle", 0, 80, degrees,
      "How far down the camera must look before the fill starts: 0 is level, 90 straight down. From there it grows to all of Fill Amount looking nearly straight down. Lower fills in sooner, which is slower.")
    slider("grass_fill_size", "Fill Size", 25, 400, pct,
      "How large the filled circle round your character is. It widens as you zoom out: 100% is one and a half times the zoom. Larger is slower.")
    slider("grass_fill_zoom", "Fill Full Zoom", 1, 60, units,
      "How far you must zoom out for all of Fill Amount to have grown in. Lower fills in sooner.")
  end)
  section("Lighting", function()
    combo("lighting", "Lighting", { "Classic (Low)", "Smooth Classic (Medium)", "Modern (High)" },
      "Classic: the original game's look. Smooth Classic: the same light worked out per pixel, with soft highlights in flames. Modern: per-pixel sun, shadows and haze.")
    combo("tonemap", "Tone Map", { "Automatic", "None", "AgX", "ACES" },
      "How bright light is fitted to the screen. Automatic: none with classic lighting, soft highlights with smooth classic, AgX with modern.")
    ticks("exposure", "Exposure", function(t) return string.format("%+.1f EV", -2 + t * 0.2) end,
      "The overall scene brightness before the tone map, in stops.")
    check("color_grade", "Colour Grade",
      "A subtle grade by the time of day, the weather and the zone's mood (modern lighting).")
    -- Hailstone's light presets: each sets the sliders below together; Custom once one is moved off them.
    local tweaks = API.settings.OptionChoices("light_tweaks")
    if tweaks ~= nil and #tweaks > 0 then
      combo("light_tweaks", "Light Tweaks", tweaks,
        "Sets the light sliders below together (modern lighting). Default puts them back to normal; the others are tuned looks. Moving a slider makes it Custom.")
    end
    slider("ambient_light", "Ambient Light", 0, 100, pct,
      "The soft fill light that keeps nights and dungeons readable, and the glow of the haze in the dark (modern lighting). 100% is normal; at 0% only the sun, the moon, torches, lamps and spells light the world, so a moonless night or an unlit corridor is dark.")
    slider("baked_lamp_light", "Baked Lamp Light", 0, 300, pct,
      "How strong a zone's lamps are (modern lighting): the glow they leave on the walls at night and indoors, and the light they cast on characters walking past. 100% is normal; lower makes lamp-lit rooms darker; higher lets the lamps light them up to three times as much.")
    slider("lamp_light_distance", "Lamp Light Distance", 100, 1500, function(v) return string.format("%d units", v) end,
      "How far from the camera a zone's lamps light characters and objects (modern lighting). The walls are lit everywhere; past this, people walking under a lamp are not. Further is slower in zones with many lamps.")
    slider("carried_light", "Carried Light", 0, 300, pct,
      "How bright torches, lanterns and other carried lights are, yours and everyone else's (modern lighting). 100% is normal; 0% turns them off.")
    slider("carried_light_reach", "Carried Light Reach", 25, 200, pct,
      "How far carried lights reach, yours and everyone else's (modern lighting). 100% is normal: a torch about 65 units, the brightest lights about 135.")
    slider("carried_light_stacking", "Carried Light Stacking", 0, 100, pct,
      "Where several carried lights overlap, how much the others add to the brightest (modern lighting). At 0%, the default, a crowd of torches lights no more than the brightest one; at 100% they all add up.")
    slider("character_effect_lights", "Character Effect Lights", 0, 32, function(v) return string.format("%d", v) end,
      "How many glowing effects on characters and their weapons light the ground round them (modern lighting): the strongest near the camera. 32 is the default; fewer is faster in a crowd such as a busy Bazaar, and 0 turns their light off.")
    slider("armor_min_brightness", "Armor Minimum Brightness", 0, 50, pct,
      "How dark worn armour may look, as a share of white: a piece shown darker gets just enough extra light to reach it, keeping its colour and pattern; skin and faces stay as they are. Dark dyes read nearly black in dim places; 15% to 30% keeps them readable. 0% (the default) is off.")
    slider("dye_boost", "Dye Boost", 0, 100, pct,
      "Brightens the darkest armour dyes, keeping their colour, up to this share of mid grey. 0% (the default) shows every dye as the server sends it.")
    slider("infravision_strength", "Infravision Strength", 0, 100, pct,
      "How much infravision brightens the dark. 100% is the original game's; 0% is as without it.")
    slider("ultravision_strength", "Ultravision Strength", 0, 100, pct,
      "How much ultravision brightens the dark. 100% is the original game's; 0% is as without it.")
  end)
  section("Camera", function()
    slider("max_camera_distance", "Max Camera Zoom", 10, 150, function(v) return string.format("%d units", v) end,
      "How far the mouse wheel zooms the camera out behind you. The default is 60.")
  end)
  -- Texture packs (display.texture_folder): a folder of the Hailstone folder's textures/, such as an HD pack built by
  -- Hailstone Texture Studio (a tool add-on, docs/addons.md), read at the next start.
  local pack = API.settings.Option("texture_pack")
  if pack ~= nil then
    packAtStart = packAtStart or pack
    section("Textures", function()
      row("Texture Pack", "Replacement textures from a folder of Hailstone's textures folder. Off: the game's own.",
        function()
          local choices = API.settings.OptionChoices("texture_pack")
          if ui.BeginCombo("##texture_pack", choices[pack + 1] or "A folder of its own") then
            for i, name in ipairs(choices) do
              if ui.Selectable(name, i == pack + 1) then setOption("texture_pack", i - 1) end
            end
            ui.EndCombo()
          end
        end, "texture_pack")
      if pack ~= packAtStart then note("Restart the game to change the texture pack.") end
      if search == "" then
        ui.TableNextRow()
        ui.TableNextColumn()
        ui.TableNextColumn()
        local studio = API.settings.Option("texture_studio")
        if studio == 1 then
          if ui.Button("Texture Studio...", 0, 0) then API.settings.SetOption("texture_studio", 1) end
          tip("Builds an HD texture pack from your own game files on your graphics card (a program of its own).")
        elseif studio == 2 then
          ui.TextDisabled("Texture Studio is switched off in Add-ons: switch it on there to start it.")
        else
          ui.TextDisabled("Texture Studio builds HD packs: install it from Add-ons on the login screen.")
        end
      end
    end)
  end
  -- Animation packs (display.animation_packs, one pack here): a folder of the Hailstone folder's animations/, used at
  -- once (the models already built read it again; each animation changes as it next starts). Several packs, a path
  -- or a folder that is gone show as hailstone.ini's own and stay until another choice is made.
  local anim = API.settings.Option("animation_pack")
  section("Animations", function()
    if anim ~= nil then
      row("Animation Pack", "Replacement animations from a folder of Hailstone's animations folder. Off: the game's own.",
        function()
          local choices = API.settings.OptionChoices("animation_pack")
          if ui.BeginCombo("##animation_pack", choices[anim + 1] or "Set in hailstone.ini") then
            for i, name in ipairs(choices) do
              if ui.Selectable(name, i == anim + 1) and i ~= anim + 1 then setOption("animation_pack", i - 1) end
            end
            ui.EndCombo()
          end
        end, "animation_pack")
    end
    -- display.head_tracking (render/head_look.h), Hailstone's own.
    check("head_tracking", "Head Tracking",
      "Characters and creatures turn their heads toward whom they look at: you at your target, your target at its "
        .. "target (or at you), your pet at its target.")
    check("npc_looks", "NPCs Look at You",
      "With Head Tracking on, NPCs that are not fighting look at you when you stand close in front of them.")
  end)
  -- The scene behind character select (display.select_scene): Hailstone's, the original's, then each of select-scenes/.
  local scene = API.settings.Option("select_scene")
  if scene ~= nil then
    section("Character Select", function()
      row("Scene", "The scene behind character select and creation, and your character on the login screen. Install more from Add-ons.",
        function()
          local choices = API.settings.OptionChoices("select_scene")
          if ui.BeginCombo("##select_scene", choices[scene + 1] or "Missing: Hailstone") then
            for i, name in ipairs(choices) do
              if ui.Selectable(name, i == scene + 1) then setOption("select_scene", i - 1) end
            end
            ui.EndCombo()
          end
        end, "select_scene")
    end)
  end
  if search == "" and ui.Button("Restore Default Graphics", 0, 0) then
    -- (anti-aliasing and the lighting mode stay as they are)
    setOption("view_distance", 6)
    setOption("exposure", 10)
    setOption("ao", 1)
    if API.settings.Option("ao_half") ~= nil then setOption("ao_half", 1) end
    setOption("distance_blur", 1)
    if API.settings.Option("ray_light") ~= nil then setOption("ray_light", 0) end
    if API.settings.Option("color_grade") ~= nil then setOption("color_grade", 1) end
    setOption("shadows", 2)
    if API.settings.Option("light_shadows") ~= nil then setOption("light_shadows", 8) end
    setOption("tonemap", 0)
    setOption("clip_plane", 15)
    if API.settings.Option("bloom") ~= nil then setOption("bloom", 10) end
    if API.settings.Option("render_scale") ~= nil then setOption("render_scale", 100) end
    if API.settings.Option("sharpness") ~= nil then setOption("sharpness", 10) end
    setOption("max_camera_distance", 60)
    if API.settings.Option("flora_distance") ~= nil then setOption("flora_distance", 400) end
    if API.settings.Option("night_life") ~= nil then setOption("night_life", 100) end
    if API.settings.Option("grass_tweaks") ~= nil then setOption("grass_tweaks", 0) end
  end
end

-- ---------------------------------------------------------------- Individual Sounds
-- A window of its own, opened from the Audio tab (Hailstone's own options, audio/individual_sounds.h): a volume for
-- each of a few sounds that tire players, on top of Sound Effects. Per row a box to type the percentage in, the
-- slider (steps of 5) in step with it, both 0..100 (lib/sound_volumes.lua), and a Test button that plays the sound
-- at that volume (hs.PlaySoundTest).
local V = dofile("lib/sound_volumes.lua")
local SOUND_BOX_CHARS = 3 -- "100"
local SOUND_BOX_W, SOUND_TEST_W, SOUND_NAME_W = 52, 56, 150 -- unscaled pixels
local SOUND_WINDOW_W, SOUND_WINDOW_H = 520, 360
local FILL_WIDTH = -1 -- ImGui: to the right edge
local AUTO_SIZE = 0   -- ImGui: the size the content gives (a stretch column takes what is left)
local SOUND_COLUMNS = 4 -- name, box, slider, Test
local SOUND_TEST_TIP = "Plays this sound once at the volume set here."
local soundsOpen = false
local soundText = {} -- name -> what is being typed in its box (only while the box is active)

local beepLists
local function closeSounds()
  soundsOpen = false
  soundText = {}
  if beepLists then beepLists.choices, beepLists.filter = nil, "" end -- read again when the window opens
end

-- The number box of one row. A number typed is applied at once, brought into 0..100 (lib/sound_volumes.lua parse),
-- and the new value is returned so the slider beside it shows the same one this frame (999 -> 100). ImGui keeps
-- what was typed in the box while it is active, so the text stays as typed (the binding has no way to replace the
-- edit buffer without taking Tab or the arrow keys from the box); the box shows the clamped value once it is left.
-- Text that is not a number yet (empty) changes nothing.
local function soundBox(name, v)
  local shown = soundText[name] or tostring(v)
  ui.SetNextItemWidth(SOUND_BOX_W * U)
  local text = ui.InputText("##box" .. name, shown, SOUND_BOX_CHARS,
    ui.InputTextFlags.CharsDecimal | ui.InputTextFlags.AutoSelectAll)
  if text ~= shown then
    soundText[name] = text
    local n = V.parse(text)
    if n then
      API.settings.SetOption(name, n)
      v = n
    end
  end
  if not ui.IsItemActive() then soundText[name] = nil end
  return v
end

local function soundRow(entry)
  local name, label, tooltip = entry[1], entry[2], entry[3]
  local v = API.settings.Option(name)
  if v == nil then return end
  ui.TableNextRow()
  ui.TableNextColumn()
  ui.Text(label)
  tip(tooltip)
  ui.TableNextColumn()
  v = soundBox(name, v)
  ui.TableNextColumn()
  ui.SetNextItemWidth(FILL_WIDTH)
  local nv, changed = ui.SliderInt("##slider" .. name, v, V.MIN, V.MAX, pct(v))
  if changed then
    soundText[name] = nil
    API.settings.SetOption(name, V.snap(nv))
  end
  tip(tooltip)
  ui.TableNextColumn()
  if ui.Button("Test##" .. name, SOUND_TEST_W * U, AUTO_SIZE) then API.settings.PlaySoundTest(name) end
  tip(SOUND_TEST_TIP)
end

-- The Beep sound (lib/sound_volumes.lua BEEP_SOUND), a row of its own under the Beep volume: the tone and the short
-- list, then a search over every other sound file of the game folder (thousands: only the first matches are listed).
-- A saved one this game folder lacks shows as such until another is picked. The lists are read once while the
-- window is open.
local BEEP_SEARCH_SHOWN = 100
beepLists = { choices = nil, featured = 0, filter = "" }
local function beepChoices()
  if not beepLists.choices then
    beepLists.choices = API.settings.OptionChoices(V.BEEP_SOUND) or {}
    beepLists.featured = 1 + #(API.settings.OptionChoices(V.BEEP_SOUND_FEATURED) or {})
  end
  return beepLists.choices, beepLists.featured
end

local function beepSoundRow()
  local v = API.settings.Option(V.BEEP_SOUND)
  if v == nil then return end
  local choices, featured = beepChoices()
  ui.TableNextRow()
  ui.TableNextColumn()
  ui.Text(V.BEEP_SOUND_LABEL)
  tip(V.BEEP_SOUND_TIP)
  ui.TableNextColumn()
  ui.TableNextColumn()
  ui.SetNextItemWidth(FILL_WIDTH)
  if ui.BeginCombo("##beepsound", choices[v + 1] or "(not in this game folder)", ui.ComboFlags.HeightLarge) then
    local function pick(i)
      if ui.Selectable(choices[i] .. "##beep" .. i, i - 1 == v) then API.settings.SetOption(V.BEEP_SOUND, i - 1) end
    end
    for i = 1, math.min(featured, #choices) do pick(i) end
    if #choices > featured then
      ui.Separator()
      ui.SetNextItemWidth(FILL_WIDTH)
      beepLists.filter = ui.InputTextWithHint("##beepsearch", "Search all sounds", beepLists.filter, 64)
      local needle, matched = beepLists.filter:lower(), 0
      for i = featured + 1, #choices do
        if needle == "" or choices[i]:lower():find(needle, 1, true) then
          matched = matched + 1
          if matched <= BEEP_SEARCH_SHOWN then pick(i) end
        end
      end
      if matched > BEEP_SEARCH_SHOWN then ui.TextDisabled((matched - BEEP_SEARCH_SHOWN) .. " more: type to narrow") end
    end
    ui.EndCombo()
  end
  tip(V.BEEP_SOUND_TIP)
  ui.TableNextColumn()
end

local function soundsBody()
  ui.PushTextWrapPos(0)
  ui.TextDisabled("Each volume is on top of Sound Effects. 100 % leaves a sound as it is, 0 % silences it.")
  ui.PopTextWrapPos()
  ui.Spacing()
  if ui.BeginTable("##individualsounds", SOUND_COLUMNS, ui.TableFlags.SizingFixedFit) then
    ui.TableSetupColumn("name", ui.TableColumnFlags.WidthFixed, SOUND_NAME_W * U)
    ui.TableSetupColumn("box", ui.TableColumnFlags.WidthFixed, SOUND_BOX_W * U)
    ui.TableSetupColumn("slider", ui.TableColumnFlags.WidthStretch, AUTO_SIZE)
    ui.TableSetupColumn("test", ui.TableColumnFlags.WidthFixed, SOUND_TEST_W * U)
    for _, entry in ipairs(V.SOUNDS) do
      soundRow(entry)
      if entry[1] == "beep" then beepSoundRow() end
    end
    ui.EndTable()
  end
  ui.Spacing()
  if ui.Button("Reset all to 100 %", AUTO_SIZE, AUTO_SIZE) then
    soundText = {}
    V.reset(API.settings.Option, API.settings.SetOption)
  end
  tip("Sets every volume in this window back to 100 %.")
end

ui.window("Individual Sounds", function()
  if not soundsOpen or not API.session.InGame() then return end
  U = ui.GetIO().uiScale or 1
  ui.SetNextWindowSize(SOUND_WINDOW_W * U, SOUND_WINDOW_H * U, ui.Cond.FirstUseEver)
  style.Push()
  local w, b = C.window, C.frameBorder
  ui.PushStyleColor(ui.Col.WindowBg, w[1], w[2], w[3], w[4])
  local visible, open = ui.Begin("Individual Sounds##hailstone", true, ui.WindowFlags.NoCollapse)
  ui.PushStyleColor(ui.Col.Border, b[1], b[2], b[3], b[4])
  ui.PushStyleVar(ui.StyleVar.FrameBorderSize, 1)
  local ok, err = true, nil
  if visible then ok, err = pcall(soundsBody) end
  ui.PopStyleVar()
  ui.PopStyleColor()
  ui.End()
  ui.PopStyleColor()
  style.Pop()
  if not ok then error(err, 0) end
  if not open then closeSounds() end
end)

-- ---------------------------------------------------------------- Audio
local function audioTab()
  section("Volume", function()
    check("mute", "Mute All Sound", "Silences music and sounds without changing the volumes.")
    check("mute_in_background", "Mute in Background",
      "Silences music and sounds while another window has the focus (a Hailstone option).")
    slider("master", "Master Volume", 0, 100, pct)
    slider("music", "Music", 0, 100, pct)
    slider("effects", "Sound Effects", 0, 100, pct, "Spells, combat and the world's sounds.")
    slider("npc_hits", "NPC Hit Sounds", 0, 100, pct,
      "NPCs being hit, blocking and dodging, on top of Sound Effects (a Hailstone option).")
    if API.settings.Option("own_footsteps") ~= nil then
      row("Individual Sounds",
        "Set volumes for footsteps, bags, money, thunder, equipping, creature sounds, AA gain, level-up and /beep. " ..
        "Choose the sound /beep plays.",
        function() if ui.Button("Individual Sounds...", FILL_WIDTH, AUTO_SIZE) then soundsOpen = true end end)
    end
  end)
  section("Sound", function()
    check("environment", "Environment Sounds", "The zone's ambient sounds: wind, water, birds and the like.")
    check("combat_music", "Combat Music", "Music when a fight starts.")
    check("reverb", "Reverb", "The room's echo on sounds.")
    slider("realism", "Reverb Amount", 0, 100, pct, "How much echo each sound gets (the original's Realism).")
  end)
end

-- ---------------------------------------------------------------- Controls
local KEYS_LIST, KEYS_FILTER = "OKP_KeyboardAssignmentList", "OKP_KeyboardFilterCombobox"

-- Names in the stock option lists stay put as their values change. Take them once per list shape and filter;
-- during a search read the live values and colors only for the matched rows.
local searchLists = {}
local function listSearchRows(id, rows, context, filter)
  local list = searchLists[id]
  if not list or list.rows ~= rows or list.filter ~= filter then
    list = { rows = rows, filter = filter, names = {}, matches = {} }
    searchLists[id] = list
    for r = 0, rows - 1 do
      local texts = API.windows.ListRow(WINDOW, id, r)
      list.names[r] = texts and texts[1] or ""
    end
  end
  if list.query ~= search then
    local matched = list.matches
    local count = 0
    for r = 0, rows - 1 do
      if searchMatch(list.names[r], nil, context) then
        count = count + 1
        matched[count] = r
      end
    end
    for i = #matched, count + 1, -1 do matched[i] = nil end
    list.query = search
  end
  return list.matches
end

local beforeKeySearch, diagnosticCount, diagnosticLabel
local diagnosticHelp = "Review conflicting shortcuts and broken hotbuttons."
local function restoreKeyFilter()
  if beforeKeySearch ~= nil then
    API.windows.ComboSelect(WINDOW, KEYS_FILTER, beforeKeySearch)
    beforeKeySearch = nil
  end
end

local function keyBindings(pings)
  local list = pings and "PingAssignmentList" or KEYS_LIST
  local choices, selected
  if not pings then choices, selected = API.windows.ComboInfo(WINDOW, KEYS_FILTER) end
  local searchableRows
  if search ~= "" then
    -- Search all commands while the result list is shown, then return Controls to the player's filter.
    if choices and choices[#choices] == "All" and selected ~= #choices - 1 then
      beforeKeySearch = beforeKeySearch or selected
      selected = #choices - 1
      API.windows.ComboSelect(WINDOW, KEYS_FILTER, selected)
    end
    local rows = API.windows.ListInfo(WINDOW, KEYS_LIST)
    if not rows then return end
    searchableRows = listSearchRows(KEYS_LIST, rows, "Key Bindings", selected)
    if #searchableRows == 0 and not searchMatch("Default Keys", nil, "Key Bindings")
        and not searchMatch("Keybinding Diagnostics", diagnosticHelp, "Key Bindings") then return end
  end
  resultHeading()
  heading("Key Bindings")
  if choices and search == "" then
    ui.Text("Show")
    ui.SameLine()
    ui.SetNextItemWidth(180 * U)
    if ui.BeginCombo("##keyfilter", choices[selected + 1] or "", ui.ComboFlags.HeightLarge) then
      for i, c in ipairs(choices) do
        if ui.Selectable(c .. "##k" .. i, i - 1 == selected) then API.windows.ComboSelect(WINDOW, KEYS_FILTER, i - 1) end
      end
      ui.EndCombo()
    end
    if ui.GetContentRegionAvail() >= 500 * U then ui.SameLine() end
  end
  if pings then
    ui.TextWrapped("Select a key and press its replacement. Escape clears it. Red marks a shared key.")
  else
    if ui.Button("Default Keys", 0, 0) then API.windows.Button(WINDOW, "OKP_DefaultKeysButton") end
    local count = API.settings.KeyDiagnosticCount()
    if count ~= diagnosticCount then
      diagnosticCount, diagnosticLabel = count, "Diagnostics (" .. count .. ")"
    end
    ui.SameLine()
    if ui.Button(diagnosticLabel, 0, 0) then
      API.windows.Show("KeyDiagnosticsWindow", true)
      openedManager = true
    end
    tip(diagnosticHelp)
    ui.TextDisabled("Click a key, then press its replacement. Escape clears it. Red keys are shared.")
  end
  local rows = searchableRows and #searchableRows or API.windows.ListInfo(WINDOW, list)
  if not rows then return end
  local availW, availH = ui.GetContentRegionAvail()
  local keyWidth = math.min(120 * U, availW * 0.25)
  local flags = ui.TableFlags.Borders | ui.TableFlags.RowBg | ui.TableFlags.ScrollY | ui.TableFlags.Resizable
  local height = search == "" and availH or math.min(availH, 180 * U)
  if ui.BeginTable("##keys", 3, flags, 0, math.max(height, 120 * U)) then
    ui.TableSetupColumn("Command", ui.TableColumnFlags.WidthStretch, 0)
    ui.TableSetupColumn("Key", ui.TableColumnFlags.WidthFixed, keyWidth)
    ui.TableSetupColumn("Alternate", ui.TableColumnFlags.WidthFixed, keyWidth)
    ui.TableHeadersRow()
    -- A row's key cells (columns 2 and 3), after its command's name.
    local function keyCells(r, texts)
      ui.Text(texts[1] or "")
      for c = 2, 3 do
        ui.TableNextColumn()
        local t = texts[c] or ""
        -- red: the key is bound to another command too
        local kc = texts.colors and texts.colors[c]
        if kc then ui.PushStyleColor(ui.Col.Text, kc[1], kc[2], kc[3], 1) end
        if ui.Selectable((t ~= "" and t or "-") .. "##" .. r .. "_" .. c, false) then
          API.windows.ListClick(WINDOW, list, r, "left", c - 1)
        end
        if kc then ui.PopStyleColor() end
        if kc and ui.IsItemHovered() then showTip("This key is bound to another command too.") end
      end
    end
    if not searchableRows then
      -- Only the rows in view are read and drawn: a row out of view is its height alone (a line of text, as each of
      -- its cells is), so the scrolled height stays the same without a list read and three widgets for each command.
      local _, viewY = ui.GetWindowPos()
      local _, viewH = ui.GetWindowSize()
      local _, lineH = ui.CalcTextSize("Ag")
      for r = 0, rows - 1 do
        ui.TableNextRow()
        ui.TableNextColumn()
        local _, rowY = ui.GetCursorScreenPos()
        local texts = rowY + lineH >= viewY and rowY <= viewY + viewH and API.windows.ListRow(WINDOW, list, r)
        if not texts then
          ui.Dummy(0, lineH)
        else
          keyCells(r, texts)
        end
      end
    else
      for _, r in ipairs(searchableRows) do
        local texts = API.windows.ListRow(WINDOW, KEYS_LIST, r)
        if texts then
          ui.TableNextRow()
          ui.TableNextColumn()
          keyCells(r, texts)
        end
      end
    end
    ui.EndTable()
  end
end

local pingAudiences = { "Automatic", "Group", "Raid" }
local function pingRadius(v) return v .. " px" end
local function pingSettings()
  check("ping_enabled", "Enable pings", "Enable built-in Beacon pings for this character.")
  combo("ping_audience", "Send to", pingAudiences, "Automatic sends to your raid when raided, otherwise your group. Choose Group to prefer your subgroup. Servers without a ping relay receive only the [PING] chat line.")
  check("ping_mute", "Mute ping sounds", "Keep the visual markers without playing a sound.")
  check("ping_hide_bar", "Hide quick controls", "The bar only appears in a group or raid. Drag the grip to move it. Shortcuts still work when hidden.")
  slider("ping_radius", "Wheel radius", 64, 120, pingRadius, "Size of the ping wheel in pixels. The default is 82.")
end

local function pingsPage()
  section("Beacon pings", pingSettings)
  -- Controls already includes these commands in a global search.
  if search == "" then keyBindings(true) end
end

local function controlsTab()
  section("Mouse", function()
    check("mouse_invert_y", "Invert Mouse Y", "Moving the mouse up looks down.")
    check("mouse_wheel_zoom", "Mouse Wheel Zoom", "The mouse wheel moves the camera in and out.")
    check("mouse_look", "Mouse Look", "Holding the right mouse button turns the view.")
    check("look_spring", "Look Spring", "The view springs back level when you move.")
    check("mouse_turn_zoom", "Turn Zoom Camera", "Toggle this to enable or disable zoom camera turning.")
    check("mouse_right_handed", "Right-handed Mouse", "Off: the mouse's left and right buttons are swapped.")
    slider("mouse_sensitivity", "Mouse Sensitivity", 0, 20, nil, "How far the view turns for a mouse movement.")
    if API.spells and API.spells.ClickCasting then
      row("Click Casting", "Bind a memorized spell to a mouse button and modifiers over group and raid members.",
        function()
          if ui.Button("Click Casting...", FILL_WIDTH, AUTO_SIZE) then
            API.windows.Show("ClickCastingWindow", true)
            openedManager = true
          end
        end)
    end
  end)
  keyBindings()
end

-- ---------------------------------------------------------------- Chat
local FILTERS, FILTER_SETTING = "FilterList", "FilterComboBox"

local function chatTab()
  if search == "" then
    heading("Chat Filters")
    ui.TextDisabled("Choose which messages appear in chat.")
  end
  drawLink(chatLink)
  local rows = API.windows.ListInfo(WINDOW, FILTERS)
  if not rows then return end
  local filtered
  if search ~= "" then
    filtered = listSearchRows(FILTERS, rows, "Chat Filters")
    if #filtered == 0 then return end
    resultHeading()
    heading("Chat Filters")
  end
  local _, availH = ui.GetContentRegionAvail()
  local flags = ui.TableFlags.Borders | ui.TableFlags.RowBg | ui.TableFlags.ScrollY
  local height = search == "" and availH or math.min(availH, 180 * U)
  if ui.BeginTable("##filters", 2, flags, 0, math.max(height, 120 * U)) then
    ui.TableSetupColumn("Messages", ui.TableColumnFlags.WidthStretch, 0)
    ui.TableSetupColumn("Show", ui.TableColumnFlags.WidthFixed, 140 * U)
    ui.TableHeadersRow()
    for i = 1, filtered and #filtered or rows do
      local r = filtered and filtered[i] or i - 1
      local texts = API.windows.ListRow(WINDOW, FILTERS, r)
      if texts then
        ui.TableNextRow()
        ui.TableNextColumn()
        ui.Text(texts[1] or "")
        ui.TableNextColumn()
        ui.SetNextItemWidth(-1)
        if ui.BeginCombo("##filter" .. r, texts[2] or "") then
          -- The setting's choices are the selected filter's (the original's list and its drop-down).
          API.windows.ListClick(WINDOW, FILTERS, r)
          local choices, selected = API.windows.ComboInfo(WINDOW, FILTER_SETTING)
          for i, c in ipairs(choices or {}) do
            if ui.Selectable(c .. "##f" .. i, i - 1 == selected) then API.windows.ComboSelect(WINDOW, FILTER_SETTING, i - 1) end
          end
          ui.EndCombo()
        end
      end
    end
    ui.EndTable()
  end
end

local COLORS = "ColorChooseList"
local CLASS_COLORS = "Class Colors"
local classNames, classNamesRevision = {}, nil

local function classColors()
  if not API.Supports("settings", "ClassColor") then return end
  local revision = API.character.ClassNamesRevision()
  if classNamesRevision ~= revision then
    for id = 1, 16 do classNames[id] = API.character.ClassName(id) end
    classNamesRevision = revision
  end
  local reset = "Reset Class Colors"
  local resetShown = searchMatch(reset)
  if not resetShown then
    local found = false
    for _, name in ipairs(classNames) do
      if searchMatch(name, nil, CLASS_COLORS) then found = true break end
    end
    if not found then return end
  end

  resultHeading()
  heading(CLASS_COLORS)
  local width = ui.GetContentRegionAvail()
  if ui.BeginTable("##class-colors", width >= 360 * U and 2 or 1, ui.TableFlags.SizingStretchSame) then
    for id, name in ipairs(classNames) do
      if searchMatch(name, nil, CLASS_COLORS) then
        local r, g, b = API.settings.ClassColor(id)
        if r then
          ui.TableNextColumn()
          local x, y = ui.GetCursorScreenPos()
          local size = 18 * U
          ui.Dummy(size, size)
          ui.DrawRectFilled(x, y, x + size, y + size, r, g, b, 1, 3 * U)
          local border = C.frameBorder
          ui.DrawRect(x, y, x + size, y + size, border[1], border[2], border[3], border[4], 3 * U)
          ui.SameLine()
          ui.PushID(id)
          if ui.Button(name, -1, 0) then API.settings.ClassColorPick(id) end
          ui.PopID()
        end
      end
    end
    ui.EndTable()
  end
  if resetShown and ui.Button(reset) then API.settings.ClassColorReset() end
  ui.Spacing()
end

-- Player class colors and the chat's user colors have separate defaults and reset controls.
local function colorsTab()
  classColors()
  local rows, _, selected = API.windows.ListInfo(WINDOW, COLORS)
  if not rows then return end
  local chatColors = "Chat Colors"
  local filtered
  if search ~= "" then
    filtered = listSearchRows(COLORS, rows, chatColors)
    if #filtered == 0 and not searchMatch("Change Selected Color", nil, chatColors)
      and not searchMatch("Reset Default Colors", nil, chatColors) then return end
  end
  resultHeading()
  heading(chatColors)
  local _, availH = ui.GetContentRegionAvail()
  local footer = 32 * U -- the buttons below
  local flags = ui.TableFlags.Borders | ui.TableFlags.RowBg | ui.TableFlags.ScrollY
  local height = search == "" and availH or math.min(availH, 180 * U)
  if ui.BeginTable("##colors", 2, flags, 0, math.max(height - footer, 120 * U)) then
    ui.TableSetupColumn("Text", ui.TableColumnFlags.WidthStretch, 0)
    ui.TableSetupColumn("Sample", ui.TableColumnFlags.WidthFixed, 140 * U)
    ui.TableHeadersRow()
    for i = 1, filtered and #filtered or rows do
      local r = filtered and filtered[i] or i - 1
      local texts = API.windows.ListRow(WINDOW, COLORS, r)
      if texts then
        ui.TableNextRow()
        ui.TableNextColumn()
        if ui.Selectable((texts[1] or "") .. "##c" .. r, r == selected, ui.SelectableFlags.SpanAllColumns) then
          API.windows.ListClick(WINDOW, COLORS, r)
        end
        ui.TableNextColumn()
        local c = texts.colors and texts.colors[2] or { 1, 1, 1 }
        ui.TextColored(c[1], c[2], c[3], 1, texts[2] or "")
      end
    end
    ui.EndTable()
  end
  if ui.Button("Change Selected Color") and selected >= 0 then API.windows.ClickChild(WINDOW, "UserColorChange") end
  ui.SameLine()
  if ui.Button("Reset Default Colors") then API.windows.ClickChild(WINDOW, "UserColorDefault") end
end

-- ---------------------------------------------------------------- Advanced
-- Hailstone's settings for this computer, every character's (hailstone.ini): the shared asset cache (docs/layout.md
-- "Shared archive memory", app/shared_memory_options.h), read at start.
local CACHE_SIZES = { 256, 512, 1024, 2048, 4096, 8192, 16384 }

local function cacheSize(mib)
  if mib >= 1024 then return string.format("%g GiB", mib / 1024) end
  return mib .. " MiB"
end

local function advancedTab()
  section("Shared Memory", function()
    check("shared_memory", "Share Asset Memory",
      "Hailstone: Clients started from this Hailstone folder share some of their asset data in memory (a server's own archives and the character models), so a box set uses less. Takes effect the next time the game starts.")
    local names = {}
    for i, mib in ipairs(CACHE_SIZES) do names[i] = cacheSize(mib) end
    combo("shared_memory_cache_mb", "Cache Size", names,
      "Hailstone: The disk space the shared cache may take, in this Hailstone folder's cache folder. Takes effect the next time the game starts.",
      CACHE_SIZES)
    local on, onNow = API.settings.Option("shared_memory"), API.settings.Option("shared_memory_now")
    local size, sizeNow = API.settings.Option("shared_memory_cache_mb"), API.settings.Option("shared_memory_cache_mb_now")
    if on ~= nil and onNow ~= nil and (on ~= onNow or (on ~= 0 and size ~= sizeNow)) then
      note("Restart the game to change shared memory (now " ..
        (onNow ~= 0 and ("on, " .. cacheSize(sizeNow)) or "off") .. ").")
    end
    local used = API.settings.Option("shared_memory_disk_mb")
    if used ~= nil then
      row("Cache on Disk", "Hailstone: The space the shared cache's files take now. Every client started from this folder shares them.",
        function() ui.Text(used < 0 and "Unknown" or cacheSize(used)) end)
    end
    check("shared_memory_clear", "Clear Cache at Next Start",
      "Hailstone: Deletes the shared cache's files the next time the game starts, before it uses them; they are built again as they are needed. On Windows a file another running client uses stays.")
    if API.settings.Option("shared_memory_clear") == 1 then note("The cache is cleared the next time the game starts.") end
  end)
end

-- Hailstone's display conveniences (game/qol_options.h; docs/dev-ui.md "QoL tab"), each a switch. The map rows set
-- /mapfilter's own filters (mq/map_filter.h), so the two always agree. A server's [qol] can turn any of them off
-- (app/qol_policy.h): its row then says so, and the player's choice stays for other servers.
local function qolCheck(name, label, tooltip)
  if API.settings.Option(name .. "_blocked") == 1 then
    row(label, tooltip, function() ui.Text("Off on this server") end, name)
  else
    check(name, label, tooltip)
  end
end

-- The spell and item windows' colours: label, option, what it colours.
local QOL_COLOURS = {
  { "Label Colour", "qol_color_label", "labels such as Slot 1:, Range:, Effect: and Bane:" },
  { "Number Colour", "qol_color_number", "the numbers in each effect slot line" },
  { "Duration Colour", "qol_color_duration", "the spell's duration" },
  { "Message Colour", "qol_color_message", "the cast on you, cast on others and wears off messages" },
  { "Description Colour", "qol_color_description", "a spell's description after Spell Effect:" },
  { "Recast Colour", "qol_color_recast", "an item's recast time and type and Spell Info's Recast" },
  { "Effect Colour", "qol_color_effect", "the effect after Effect: and Focus Effect:" },
  { "Slot Text Colour", "qol_color_slot_text", "the words of each effect slot line (its numbers take the Number Colour)" },
}

local function qolTab()
  section("NPCs", function()
    qolCheck("qol_npc_level", "NPC Level",
      "Hailstone: an NPC's level after its name, on its name plate, in the target window and on the map, as [12]. Merchants, bankers and trainers show none.")
    qolCheck("qol_npc_class", "NPC Class",
      "Hailstone: an NPC's class after its name, on its name plate and in the target window, as [12 WAR]. Only the classes players can be.")
  end)
  section("Spells", function()
    qolCheck("show_extended_spell_data", "Spell Slot Details",
      "Hailstone: the Spell Info window and the books' spell details also show recovery and recast times, range, each effect slot and the landing and wear-off messages. Off, only what the original shows.")
    qolCheck("qol_buff_slot_details", "Buff Slot Details",
      "Hailstone: a buff or song's tooltip also lists its effect slots, in the colours below, with the values at your level.")
    -- The spell and item windows' colours (game/spell_slot_colors.h), with Spell Slot Details off too: ImGui's
    -- colour editor per colour (a click on its swatch opens the picker); Default Colors puts all four back.
    local canReset = true
    for _, c in ipairs(QOL_COLOURS) do
      local name = c[2]
      local rgb = API.settings.Option(name)
      if rgb then
        canReset = canReset and canChange(name)
        row(c[1], "Hailstone: the colour of " .. c[3] .. " in the spell and item windows.", function()
          if not canChange(name) then ui.BeginDisabled() end
          ui.SetNextItemWidth(220 * U)
          local r, g, b, changed = ui.ColorEdit3("##" .. name, (rgb >> 16 & 0xff) / 255, (rgb >> 8 & 0xff) / 255, (rgb & 0xff) / 255)
          if changed then
            local function byte(v) return math.max(0, math.min(255, math.floor(v * 255 + 0.5))) end
            setOption(name, byte(r) << 16 | byte(g) << 8 | byte(b))
          end
          if not canChange(name) then ui.EndDisabled() end
        end, name)
      end
    end
    row("", nil, function()
      if not canReset then ui.BeginDisabled() end
      if ui.Button("Default Colors##qol") and canReset then
        for _, c in ipairs(QOL_COLOURS) do setOption(c[2], -1) end
      end
      if not canReset then ui.EndDisabled() end
    end)
  end)
  section("Map", function()
    qolCheck("qol_map_npcs", "NPCs in Consider Colours",
      "Hailstone: the map and minimap mark living NPCs in their consider colours (/mapfilter npc and npcconcolor).")
    qolCheck("qol_map_target_line", "Line to Your Target",
      "Hailstone: the map and minimap draw a line from you to your target (/mapfilter target and targetline).")
    qolCheck("qol_map_click_target", "Click an NPC to Target It",
      "Hailstone: a click on an NPC's mark on the map or minimap targets it. A click elsewhere on the minimap still opens the map.")
    qolCheck("qol_map_shift_nav", "Shift-Click to Walk There",
      "Hailstone: Shift + click on the map or minimap walks you there (the navigator, as /nav), or to the NPC whose mark you clicked.")
    if API.settings.Option("qol_map_held") == 1 then
      note("The map draws none of these now: vanilla maps are on, or this server does not allow /mapfilter.")
    end
  end)
end

-- Add-ons own their sections and the values behind these controls. Browse by owner, then by the order the add-on
-- registered its sections. Search also matches a section's owner and expands every matching group.
local function addonsPage()
  local options = API.plugins.Options()
  if #options == 0 then
    if search == "" then ui.TextWrapped("No active add-ons have registered settings.") end
    return
  end
  local by = {}
  local owners = {}
  for _, o in ipairs(options) do -- by owner (a compiled plugin and a script may share a name)
    local addon = by[o.owner]
    if not addon then
      addon = { name = o.plugin, sections = {}, order = {} }
      by[o.owner] = addon
      owners[#owners + 1] = o.owner
    end
    local name = o.section and o.section ~= "" and o.section or "General"
    local entries = addon.sections[name]
    if not entries then
      entries = {}
      addon.sections[name] = entries
      addon.order[#addon.order + 1] = name
    end
    entries[#entries + 1] = o
  end
  for _, owner in ipairs(owners) do
    local addon = by[owner]
    ui.PushID(owner)
    if search ~= "" or ui.CollapsingHeader(addon.name, ui.TreeNodeFlags.DefaultOpen) then
      for _, name in ipairs(addon.order) do
        local title = search == "" and name or addon.name .. " / " .. name
        section(title, function()
          for _, o in ipairs(addon.sections[name]) do
            row(o.label, nil, function()
              local id = "##plugin." .. o.owner .. "." .. o.name
              if o.max == 1 and o.min == 0 then
                local on, changed = ui.Checkbox(id, o.value ~= 0)
                if changed then API.plugins.SetOption(o.owner, o.name, on and 1 or 0) end
              else
                local nv, changed = ui.SliderInt(id, o.value, o.min, o.max)
                if changed then API.plugins.SetOption(o.owner, o.name, nv) end
              end
            end)
          end
        end)
      end
    end
    ui.PopID()
  end
end

-- ---------------------------------------------------------------- window
local WINDOW_SECTIONS = { Window = true, ["Frame Rates"] = true }
local RENDER_SECTIONS = { Particles = true, Picture = true, ["Character Models and Lighting (restart)"] = true }
local HUD_SECTIONS = { Interface = true, ["Idle fading"] = true, ["Offscreen Group Indicators"] = true,
  ["Target Ring"] = true, Windows = true }
local CHARACTER_SECTIONS = { Character = true, Combat = true, Items = true, Purchases = true,
  ["Mercenaries and Offline Mode"] = true, ["Movement and Clicking"] = true }
local SOCIAL_SECTIONS = { Social = true, Mail = true }
local CAMERA_SECTIONS = { View = true, ["Isometric Camera"] = true }
local ACCESS_SECTIONS = { Accessibility = true }

local function graphicsPage()
  rememberGraphicsStart()
  graphicsPreset()
  drawSections(displayTab, WINDOW_SECTIONS)
  local stream = API.settings.Option("streamer_supported")
  if stream ~= nil then
    section("Streamer Mode (Vulkan only)", function()
      if stream == 0 then
        row("Stream output", "Streamer Mode requires Vulkan.", function()
          ui.TextWrapped("Available in the main client running Vulkan.")
        end)
        return
      end
      check("streamer_mode", "Open Stream Output",
        "Privacy for streaming or recording. The separate window omits the game UI, chat, tells and nameplates. "
        .. "It stays black outside the world. Your own screen stays unchanged. Turn off Frame Generation first.")
      note("Use OBS Window Capture for “Hailstone Stream Output”. On Windows, select “Window title must match”. "
        .. "Capturing the game or desktop can reveal private details.")
      check("streamer_vitals", "Show Vitals on Stream", "Show health, mana and endurance bars without your name.")
      combo("streamer_fps", "Stream Frame Limit", { "15 FPS", "30 FPS", "60 FPS" },
        "The most frames per second copied to the stream window. Lower this to reduce the work of copying frames.")
      combo("streamer_resolution", "Stream Resolution", { "720p", "1080p", "Native" },
        "Fit the whole image within 1280 × 720 or 1920 × 1080 without enlarging it, or use the game's native resolution.")
      note("720p and 1080p are maximum sizes. Native uses the game's full resolution and can slow the game the most.")
    end)
  end
  if API.settings.Option("camera_fade_enabled") ~= nil then
    section("Camera Obstruction Fading", function()
      check("camera_fade_enabled", "Fade Obstructions",
        "Fade models that block your view. In first person, only nearby allies and companions can fade, "
        .. "and only if you turn on their options below. Fading keeps your click-through settings.")
      check("camera_fade_equipment", "Your Equipment",
        "Fade your weapons, shield or attached helmet when they block the view.")
      check("camera_fade_self", "Your Character", "Fade your character when the third-person camera gets very close.")
      check("camera_fade_allies", "Group and Raid",
        "Fade other players in your group or raid. Enemies and your current target stay visible.")
      check("camera_fade_pets", "Pets and Mercenaries",
        "Fade your own pets and mercenaries and those of your group or raid. Your current target stays visible.")
      slider("camera_fade_minimum", "Minimum Opacity", 5, 80, pct,
        "How much of an obstruction remains visible at full fade. Lower values make it easier to see through.")
    end)
  end
  if search ~= "" or ui.CollapsingHeader("Advanced rendering") then
    graphicsTab()
    drawSections(displayTab, RENDER_SECTIONS)
  end
end

local function interfacePage()
  if search == "" then heading("Managers") end
  drawLink(nameplateLink)
  drawLink(overlayLink)
  drawLink(mapLink)
  drawSections(displayTab, HUD_SECTIONS)
  if search ~= "" or ui.CollapsingHeader("Nameplate, spell and map conveniences") then qolTab() end
end

local function controlsPage()
  drawSections(displayTab, CAMERA_SECTIONS)
  controlsTab()
end

local chatViews = {
  { "Chat Filters", "Chat", chatTab },
  { "Social & Mail", "Social", function() drawSections(generalTab, SOCIAL_SECTIONS) end },
  { "Colors", "Colors", colorsTab },
}
local chatView = 1

local function chatPage()
  if search ~= "" then
    for i, view in ipairs(chatViews) do
      ui.PushID(i)
      view[3]()
      ui.PopID()
    end
    return
  end
  for i, view in ipairs(chatViews) do
    if i > 1 then ui.SameLine() end
    local select = i == chatView
    if select then
      local a = C.accent
      ui.PushStyleColor(ui.Col.Button, a[1], a[2], a[3], 0.42)
    end
    local pressed = ui.Button(view[1] .. "##options-chat")
    if select then ui.PopStyleColor() end
    if pressed and not select then chatView = i ui.SetScrollY(0) end
  end
  ui.Spacing()
  chatViews[chatView][3]()
end

local vision = dofile("lib/colour_vision.lua")
local accessView = 1
local function accessGeneral() drawSections(displayTab, ACCESS_SECTIONS) end
local function accessVision()
  if search == "" then
    vision.draw(U, setOption, canChange)
    return
  end
  section("Color Vision", function()
    local modes = API.settings.OptionChoices("colour_vision")
    if modes and #modes > 0 then
      combo("colour_vision", "Color Vision", modes,
        "Colorblind presets for chat, targets and the HUD. Off restores your own colors.")
      T.RefreshColourVision()
    end
    for _, cue in ipairs(vision.cues) do check(cue.key, cue.label, cue.tip) end
  end)
end
-- The page's helpers have a block of their own: Lua allows a file 200 locals at its top level.
local accessSpeech
do
-- Only the choice of editor and the unsaved preset name live here. The client owns the rules, including
-- each channel's filters, so changing a preset never turns on automatic speech.
local speechRules = {
  { "Tells", "speech_tell" }, { "Raid", "speech_raid" }, { "Group", "speech_group" },
  { "Guild", "speech_guild" }, { "Channels", "speech_custom" }, { "Say", "speech_say" },
  { "Shout", "speech_shout" }, { "OOC", "speech_ooc" }, { "Auction", "speech_auction" },
}
for _, rule in ipairs(speechRules) do
  rule.names, rule.include, rule.exclude = rule[2] .. "_names", rule[2] .. "_include", rule[2] .. "_exclude"
end
local filterRule, speechName, speechError = nil, "", nil

local function saveSpeechPreset()
  local name = speechName:match("^%s*(.-)%s*$")
  if name ~= "" and canChange("speech_save") then API.settings.SetSpeechText("speech_save", name) end
  local index = API.settings.Option("speech_preset") or 0
  local current = API.settings.OptionChoices("speech_preset")[index + 1]
  if index >= 5 and current and current:lower() == name:lower() then
    speechName, speechError = "", nil
    ui.CloseCurrentPopup()
  else
    speechError = "Choose a name other than a built-in preset. You can save up to eight presets."
  end
end

local function speechPresets()
  local presets = API.settings.OptionChoices("speech_preset")
  combo("speech_preset", "Preset", presets, "Choose reading rules. Custom keeps your last edits.")
  local index = API.settings.Option("speech_preset") or 0
  row("Saved presets", "Save your reading rules without changing your voice settings.", function()
    if ui.Button("Save as...##speech") then
      speechName, speechError = "", nil
      ui.OpenPopup("Save speech preset")
    end
    if ui.BeginPopup("Save speech preset") then
      local width = math.min(330 * U, ui.GetIO().width * 0.8)
      ui.SetNextItemWidth(width)
      if ui.IsWindowAppearing() then ui.SetKeyboardFocusHere() end
      local entered
      speechName, entered = ui.InputTextWithHint("##speech_save", "Preset name", speechName, 33,
        ui.InputTextFlags.EnterReturnsTrue)
      ui.PushTextWrapPos(width)
      ui.TextWrapped(speechError or "Save as replaces a preset with the same name.")
      ui.PopTextWrapPos()
      if ui.Button("Save##speech") or entered then saveSpeechPreset() end
      ui.SameLine()
      if ui.Button("Cancel##speech") then ui.CloseCurrentPopup() end
      ui.EndPopup()
    end
    if index >= 5 and presets[index + 1] and canChange("speech_delete") then
      if ui.GetContentRegionAvail() > ui.CalcTextSize("Save as...  Delete...") + 42 * U then ui.SameLine() end
      if ui.Button("Delete...##speech") then ui.OpenPopup("Delete speech preset") end
      if ui.BeginPopup("Delete speech preset") then
        ui.Text("Delete “" .. presets[index + 1] .. "”?")
        if ui.Button("Delete##speech") then setOption("speech_delete", 1) ui.CloseCurrentPopup() end
        ui.SameLine()
        if ui.Button("Cancel##delete-speech") then ui.CloseCurrentPopup() end
        ui.EndPopup()
      end
    end
  end, "speech_save")
end

local function speechChannels()
  -- The sender modes are shared by all nine sources. Read the list only once for this draw.
  local senders = API.settings.OptionChoices("speech_tell")
  for _, rule in ipairs(speechRules) do
    local key = rule[2]
    local before = API.settings.Option(key)
    if before ~= nil then
      combo(key, rule[1], senders, "Choose whose messages to read. Set names and phrases under Channel filters.")
      local mode = API.settings.Option(key)
      if mode ~= before and mode ~= 0 then filterRule = rule end
    end
  end
end

local voiceHelp = "Choose a local voice for chat and the test message."
local testHelp = "Test the voice even when automatic speech is off, or stop all queued speech."
local speechVoices
local function speechPlayback()
  -- Requesting the voice list starts asynchronous discovery. Unrelated Options searches should not start it.
  if matches("Voice", voiceHelp) or matches("Preview", testHelp) then
    -- The worker publishes its list once. Until then poll only the index, including for late browser voices.
    if not speechVoices then speechVoices = API.settings.OptionChoices("speech_voice") end
    local voice
    if #speechVoices == 0 then
      voice = API.settings.Option("speech_voice") or -1
      if voice >= 0 then speechVoices = API.settings.OptionChoices("speech_voice") end
    end
    local available = #speechVoices > 0
    if available then
      combo("speech_voice", "Voice", speechVoices, voiceHelp)
    else
      if voice ~= -1 then ui.RedrawIn(0.25) end
      row("Voice", voiceHelp, function()
        ui.TextWrapped(voice == -1 and "No local voice available" or "Finding local voices...")
      end)
    end
    row("Preview", testHelp, function()
      ui.BeginDisabled(not available or not canChange("speech_test"))
      if ui.Button("Test voice") then setOption("speech_test", 1) end
      ui.EndDisabled()
      if ui.GetContentRegionAvail() > ui.CalcTextSize("Test voice  Stop") + 36 * U then ui.SameLine() end
      if ui.Button("Stop##speech") then setOption("speech_stop", 1) end
    end)
  end
  slider("speech_speed", "Speed", 50, 200, pct, "Reading speed relative to the voice's usual pace.")
  slider("speech_volume", "Volume", 0, 100, pct, "Volume of spoken chat.")
  check("speech_sender", "Read sender", "Say the sender's name before each message.")
  check("speech_channel", "Announce channel", "Say the channel before each message.")
  check("speech_dedupe", "Skip repeats", "Ignore the same message from the same sender for 30 seconds.")
end

local function speechField(key, label, hint, help)
  local value = API.settings.SpeechText(key)
  if type(value) ~= "string" then return end
  row(label, help, function()
    local text, changed = ui.InputTextWithHint("##" .. key, hint, value, 161)
    if changed and value ~= text and canChange(key) then API.settings.SetSpeechText(key, text) end
  end, key)
end

local function speechFilters()
  if not filterRule or (API.settings.Option(filterRule[2]) or 0) == 0 then
    filterRule = nil
    for _, rule in ipairs(speechRules) do
      if (API.settings.Option(rule[2]) or 0) ~= 0 then filterRule = rule break end
    end
  end
  if not filterRule then
    row("Channel filters", "Choose players and filter phrases.", function()
      ui.TextWrapped("Choose a sender group for at least one channel first.")
    end)
    return
  end
  if (API.settings.Option("speech_custom") or 0) ~= 0 then
    speechField("speech_channels", "Joined channels", "Healers, General", "Use joined channel names, separated by commas. Blank reads none.")
  end
  row("Edit filters for", "Each enabled channel can have its own players and phrases.", function()
    if ui.BeginCombo("##speech_filter", filterRule[1]) then
      for _, rule in ipairs(speechRules) do
        if (API.settings.Option(rule[2]) or 0) ~= 0 and ui.Selectable(rule[1], rule == filterRule) then
          filterRule = rule
        end
      end
      ui.EndCombo()
    end
  end)
  if API.settings.Option(filterRule[2]) == 4 then
    speechField(filterRule.names, "Named players", "Lyra, Bram", "Separate player names with commas. Blank reads none.")
  end
  speechField(filterRule.include, "Must contain any", "cure, heal, move out", "Require any of these comma-separated phrases. Leave blank for all messages.")
  speechField(filterRule.exclude, "Skip if it contains", "afk, selling", "Skip messages containing any of these comma-separated phrases.")
end

local function speechSwitch()
  check("speech_enabled", "Read chat aloud", "Enable automatic text-to-speech (TTS) for incoming chat. Off by default.")
  speechPresets()
end
function accessSpeech()
  if search ~= "" then
    section("Chat text-to-speech", function()
      speechSwitch()
      speechChannels()
      speechPlayback()
      speechFilters()
    end)
    return
  end
  section("Chat text-to-speech", speechSwitch)
  local width, savedWidth = ui.GetContentRegionAvail(), labelWidth
  local channelLabel = ui.CalcTextSize("Channels") + 6 * U
  local rulesWidth = channelLabel + ui.CalcTextSize("Raid leader or main assist") + 60 * U
  if width >= rulesWidth + math.max(228 * U, ui.CalcTextSize("Announce channel") + 96 * U)
      and ui.BeginTable("##speech-columns", 2, ui.TableFlags.SizingFixedFit) then
    ui.TableSetupColumn("Rules", ui.TableColumnFlags.WidthFixed, rulesWidth)
    ui.TableSetupColumn("Speech", ui.TableColumnFlags.WidthStretch, 0)
    ui.TableNextRow()
    ui.TableNextColumn()
    labelWidth = channelLabel
    section("Reading rules", speechChannels)
    ui.TableNextColumn()
    labelWidth = math.min(120 * U, (width - rulesWidth) * 0.46)
    section("Voice & playback", speechPlayback)
    ui.EndTable()
    labelWidth = savedWidth
  else
    section("Voice & playback", speechPlayback)
    section("Reading rules", speechChannels)
  end
  section("Channel filters", speechFilters)
end
end
local drawCursorHotkey = dofile("lib/cursor_hotkey.lua")
local function cursorHotkey() drawCursorHotkey(setOption) end
local function cursorSettings()
  check("find_cursor", "Find My Cursor",
    "Adjust the cursor size, high-contrast outline and locator hotkey at login and in game.")
  if API.settings.Option("find_cursor") ~= 1 then
    note("Turn this on to change the cursor size, outline and locator hotkey.")
    return
  end
  slider("cursor_size", "Cursor Size", 100, 300, pct, "Enlarge the pointer without changing its speed.")
  check("cursor_outline", "High-Contrast Outline", "Keep the cursor visible on light and dark backgrounds.")
  row("Cursor Hotkey", "Press this key to pulse around the cursor.", cursorHotkey, "cursor_hotkey")
end
local function accessCursor() section("Cursor", cursorSettings) end
-- Chat speech stays last: accessibilityPage leaves it out where there is no speech service.
local accessViews = {
  { "General", "Accessibility", accessGeneral },
  { "Color Vision", "ColourVision", accessVision },
  { "Cursor", "Cursor", accessCursor },
  { "Chat text-to-speech", "ChatSpeech", accessSpeech },
}
local function accessibilityPage()
  -- A headless box has no speech service. It must not inherit the display's selected speech tab.
  local count = API.settings.Option("speech_enabled") ~= nil and #accessViews or #accessViews - 1
  if accessView > count then accessView = 1 end
  if search ~= "" then
    for i = 1, count do accessViews[i][3]() end
    return
  end
  local width = ui.GetContentRegionAvail()
  local used = 0
  for i = 1, count do
    local view = accessViews[i]
    local w = ui.CalcTextSize(view[1]) + 30 * U
    if used > 0 and used + w < width then ui.SameLine() else used = 0 end
    local active, a = i == accessView, C.accent
    if active then ui.PushStyleColor(ui.Col.Button, a[1], a[2], a[3], 0.2) end
    ui.PushStyleVar(ui.StyleVar.FrameBorderSize, 0)
    local pressed = ui.Button(view[1] .. "##options-access", w)
    ui.PopStyleVar()
    if active then
      ui.PopStyleColor()
      local x, _, right, bottom = ui.GetItemRect(true)
      ui.DrawLine(x, bottom, right, bottom, a[1], a[2], a[3], 1, 2 * U)
    end
    if pressed and not active then accessView = i ui.SetScrollY(0) end
    used = used + w + 10 * U
  end
  ui.Spacing()
  local view = accessViews[accessView]
  ui.PushID(view[2])
  view[3]()
  ui.PopID()
end

local PAGES = {
  { "Graphics & Display", "Graphics", graphicsPage, group = "Client", target = "section:display",
    extraTarget = "section:graphics", help = "Window mode, frame rates and rendering quality" },
  { "Interface", "Interface", interfacePage, help = "HUD, nameplates, layouts and tooltips" },
  { "Controls", "Controls", controlsPage, help = "Mouse, camera and keyboard bindings" },
  { "Audio", "Audio", audioTab, help = "Volume, individual sounds and effects" },
  { "Accessibility", "Accessibility", accessibilityPage, help = "Shared across all characters" },
  { "Gameplay", "General", function() drawSections(generalTab, CHARACTER_SECTIONS) end, group = "In Game",
    help = "Character, combat, loot and interactions" },
  { "Chat & Social", "Chat", chatPage, help = "Message filters, colors, privacy and mail" },
  { "Pings", "Pings", pingsPage,
    help = "Point at a player, NPC or the ground. Tap the wheel key for Alert, or hold it, flick and release. The default key is G." },
  { "Files & Cache", "Advanced", function() gameFiles() advancedTab() end, group = "System",
    help = "Game files and shared asset memory" },
  { "Addons", "Plugins", addonsPage, help = "Settings and sections supplied by active add-ons" },
}
local PAGE_BY_SECTION = { Display = 1, QoL = 2, Camera = 3, Buttons = 3, Sounds = 4, Game = 6, Social = 7,
  Colors = 7, Addons = #PAGES }
for i, page in ipairs(PAGES) do
  PAGE_BY_SECTION[page[2]] = i
  page.nav = page[1] .. "##options-page"
end
local restoreSection = ui.GetSetting("options.section")
for i, view in ipairs(accessViews) do
  PAGE_BY_SECTION[view[2]] = PAGE_BY_SECTION.Accessibility
  if restoreSection == view[2] then accessView = i end
end
local selectedPage = PAGE_BY_SECTION[restoreSection] or 1
if restoreSection == "Colors" then chatView = 3 end
if restoreSection == "Social" then chatView = 2 end
local savedSection = restoreSection
local resetScroll = false

local function drawPage(page)
  ui.PushID(page[2])
  local pagesNotices = page.target and contributions[page.target]
  if pagesNotices then drawSectionNotices(pagesNotices, page[1]) end
  local extraNotices = page.extraTarget and contributions[page.extraTarget]
  if extraNotices then drawSectionNotices(extraNotices, page[1]) end
  page[3]()
  ui.PopID()
end

local function navigate(index)
  if selectedPage ~= index or search ~= "" then resetScroll = true end
  restoreKeyFilter()
  selectedPage = index
  search, searchCache = "", {}
end

local function drawSidebar(width, height)
  local bg = C.title
  ui.PushStyleColor(ui.Col.ChildBg, bg[1], bg[2], bg[3], bg[4])
  local visible = ui.BeginChild("##options-sidebar", width, height, true)
  ui.PopStyleColor()
  if visible then
    for i, page in ipairs(PAGES) do
      if page.group then
        if i ~= 1 then ui.Spacing() end
        ui.TextDisabled(page.group)
      end
      if ui.Selectable(page.nav, search == "" and selectedPage == i, 0, 0, 28 * U) then navigate(i) end
    end
  end
  ui.EndChild()
end

local function pages()
  openedManager = false
  -- The native request from /filter still opens Chat Filters and leaves other chat pages for manual navigation.
  local want = API.windows.TabPage(WINDOW, "OPTW_OptionsSubwindows")
  if want and want >= 0 then API.windows.SetTabPage(WINDOW, "OPTW_OptionsSubwindows", -1) end
  if want == 4 then navigate(PAGE_BY_SECTION.Chat) chatView = 1 end
  if want == 100 then navigate(PAGE_BY_SECTION.Pings) end
  local io = ui.GetIO()
  if io.ctrl and ui.IsWindowFocused(3) and ui.IsKeyPressed(ui.Key.K) then ui.SetKeyboardFocusHere() end
  ui.SetNextItemWidth(-1)
  local query = ui.InputTextWithHint("##optionssearch", "Search all settings  (Ctrl+K)", search, 128)
  if query:match("^%s*$") then query = "" end
  if query ~= search then
    if query == "" then restoreKeyFilter() end
    search, searchCache, resetScroll = query, {}, true
  end
  local width, height = ui.GetContentRegionAvail()
  height = math.max(90 * U, height - 46 * U)
  local sidebarWidth = math.min(172 * U, width * 0.34)
  drawSidebar(sidebarWidth, height)
  ui.SameLine()
  local visible = ui.BeginChild("##options-body", 0, height, false)
  contributions = OptionContributions.Collect()
  if visible then
    if resetScroll then ui.SetScrollY(0) resetScroll = false end
    labelWidth = math.min(205 * U, ui.GetContentRegionAvail() * 0.48)
    local page = PAGES[selectedPage]
    foundResults, resultPage = false, nil
    if search == "" then
      ui.SetWindowFontScale(1.3)
      ui.Text(page[1])
      ui.SetWindowFontScale(1)
      ui.TextWrapped(page.help)
      ui.Spacing()
    else
      ui.Text("Search Results")
    end
    local windowNotices = contributions[""]
    if windowNotices then drawSectionNotices(windowNotices, WINDOW) end
    if search == "" then
      drawPage(page)
    else
      for _, matchPage in ipairs(PAGES) do
        resultPage, resultPageShown = matchPage[1], false
        drawPage(matchPage)
      end
      resultPage = nil
      if not foundResults then ui.TextDisabled("No settings match your search.") end
    end
    local sectionName = selectedPage == PAGE_BY_SECTION.Chat and chatViews[chatView][2]
      or selectedPage == PAGE_BY_SECTION.Accessibility and accessViews[accessView][2] or page[2]
    if savedSection ~= sectionName then
      ui.SetSetting("options.section", sectionName)
      savedSection = sectionName
    end
  end
  ui.EndChild()
  ui.Separator()
  -- The settings the renderer takes when it is made (app/graphics_apply.h): 1 Apply makes it again with the saved
  -- ones, 2 they wait for a restart. The texture pack always does.
  local applyState = API.settings.Option("apply_graphics") or 0
  local pack = packAtStart ~= nil and API.settings.Option("texture_pack")
  local restart = applyState == 2 or (pack and pack ~= packAtStart)
  local canApply = applyState == 1
  -- The renderer saved since the start (app/client_restart.h): 1..3 Restart starts the game again with it (back in
  -- the world, at character select, at the login screen), 4 not from this window (a box set's).
  local rendererRestart = API.settings.Option("renderer_restart") or 0
  local canRestart = rendererRestart >= 1 and rendererRestart <= 3
  ui.TextDisabled(canRestart and "Restart to change the renderer"
    or rendererRestart == 4 and "The renderer changes when this window starts again"
    or restart and "Restart to apply graphics changes"
    or canApply and "Apply makes the graphics changes now; the zone loads again"
    or API.settings.Option("graphics_reverted") == 1 and "The graphics device failed after Apply: the settings before it are back"
    or "Changes save automatically")
  local doneWidth = 72 * U
  local hasUndo = canUndoPreset()
  ui.SameLine(width - doneWidth - (hasUndo and 103 * U or 0) - (canApply and 79 * U or 0)
    - (canRestart and 87 * U or 0))
  if canRestart then
    local D = C.danger
    ui.PushStyleColor(ui.Col.Button, D[1], D[2], D[3], 0.22)
    ui.PushStyleColor(ui.Col.ButtonHovered, D[1], D[2], D[3], 0.45)
    ui.PushStyleColor(ui.Col.ButtonActive, D[1], D[2], D[3], 0.65)
    if ui.Button("Restart", 80 * U, 28 * U) then ui.OpenPopup("Restart Hailstone?##rendererRestart") end
    ui.PopStyleColor(3)
    if ui.IsItemHovered(ui.HoveredFlags.DelayShort) then
      ui.SetTooltip("Closes the game and starts it again with the renderer chosen. Asks first.")
    end
    ui.SameLine()
  end
  if canApply then
    if ui.Button("Apply", 72 * U, 28 * U) then API.settings.SetOption("apply_graphics", 1) end
    if ui.IsItemHovered(ui.HoveredFlags.DelayShort) then
      ui.SetTooltip("Makes the renderer again with the anti-aliasing, upscaler and Advanced rendering settings changed since the game started, all at once, behind a loading screen.")
    end
    ui.SameLine()
  end
  if hasUndo then
    if ui.Button("Undo Preset", 96 * U, 28 * U) then
      for key, value in pairs(undoPreset.previous) do setOption(key, value) end
      undoPreset = nil
    end
    ui.SameLine()
  end
  local done = ui.Button("Done", doneWidth, 28 * U)
  -- The warning before the restart: a modal, so nothing else is clicked meanwhile.
  if ui.BeginPopupModal("Restart Hailstone?##rendererRestart", nil, ui.WindowFlags.AlwaysAutoResize) then
    ui.PushTextWrapPos(ui.GetCursorPos() + 380 * U)
    ui.Text("Hailstone will close and start again with the new renderer.")
    ui.Spacing()
    ui.TextDisabled(rendererRestart == 1 and "You come back in the world as this character, logged in again with "
      .. "the saved password. Your character is disconnected without camping while the game starts again."
      or rendererRestart == 2 and "You come back at character select, logged in again with the saved password."
      or "You come back at the login screen: this account's password is not saved (or the game was started "
      .. "with a launcher ticket), so log in again yourself.")
    ui.PopTextWrapPos()
    ui.Spacing()
    local D = C.danger
    ui.PushStyleColor(ui.Col.Button, D[1], D[2], D[3], 0.22)
    ui.PushStyleColor(ui.Col.ButtonHovered, D[1], D[2], D[3], 0.45)
    ui.PushStyleColor(ui.Col.ButtonActive, D[1], D[2], D[3], 0.65)
    if ui.Button("Restart now", 110 * U, 28 * U) then
      ui.CloseCurrentPopup()
      API.settings.SetOption("restart_renderer", 1)
    end
    ui.PopStyleColor(3)
    ui.SameLine()
    if ui.Button("Cancel", 80 * U, 28 * U) or ui.IsKeyPressed(ui.Key.Escape) then ui.CloseCurrentPopup() end
    ui.EndPopup()
  end
  return done or openedManager
end

ui.window("Options", function()
  if not API.session.InGame() or not API.windows.Shown(WINDOW) then
    restoreKeyFilter()
    undoPreset = nil
    return
  end
  local io = ui.GetIO()
  U = io.uiScale or 1
  local maxW, maxH = math.max(120, io.width - 12 * U), math.max(100, io.height - 12 * U)
  local width, height = math.min(780 * U, maxW), math.min(608 * U, maxH)
  ui.SetNextWindowSizeConstraints(math.min(445 * U, maxW), math.min(330 * U, maxH), maxW, maxH)
  ui.SetNextWindowSize(width, height, ui.Cond.FirstUseEver)
  ui.SetNextWindowPos((io.width - width) * 0.5, (io.height - height) * 0.5, ui.Cond.FirstUseEver)
  style.Push()
  local w, b = C.window, C.frameBorder
  ui.PushStyleColor(ui.Col.WindowBg, w[1], w[2], w[3], w[4])
  local visible, open = ui.Begin("Options##hailstone", true, ui.WindowFlags.NoCollapse | ui.WindowFlags.NoScrollbar)
  if esc.Frame(WINDOW) then open = false end
  -- the controls' outline (inside the window only: its own edge keeps the hairline)
  ui.PushStyleColor(ui.Col.Border, b[1], b[2], b[3], b[4])
  ui.PushStyleVar(ui.StyleVar.FrameBorderSize, 1)
  local ok, done = true, false
  if visible then ok, done = pcall(pages) end
  -- (also after an error in a page: what was pushed above)
  ui.PopStyleVar()
  ui.PopStyleColor()
  if visible and ui.BeginPopupContextWindow("##optionsmenu") then -- a right click on an empty spot
    if ui.MenuItem("Close") then open = false end
    esc.MenuItem(WINDOW)
    ui.EndPopup()
  end
  ui.End()
  ui.PopStyleColor()
  style.Pop()
  if not ok then error(done, 0) end
  if not open or done then API.windows.Show(WINDOW, false) end
end)
