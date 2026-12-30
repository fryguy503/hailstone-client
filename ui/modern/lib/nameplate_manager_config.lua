-- SPDX-License-Identifier: MIT
-- Adapted from the Crest nameplate add-on settings.
--[[
MIT License

Copyright (c) 2026 Fryguy

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
]]
-- Data-only settings. Every disk/import value passes through this schema.
local M = {VERSION = 1, MAX_RULES = 64, MAX_PROFILES = 16, DEFAULT_PRESET = "Classic"}
M.schema = {
  {"general", "enabled", "Enable custom nameplates", "bool", false},
  {"general", "clickable", "Click plates to target", "bool", true},
  {"general", "through_walls", "Show plates through walls", "bool", false},
  {"general", "max_distance", "Maximum distance (except target)", "number", 200, 20, 250},
  {"general", "target_only", "Only the current target", "bool", false},
  {"general", "combat_only", "Only while in combat", "bool", false},
  {"general", "injured_only", "Hide full health (except target)", "bool", false},
  {"general", "idle_fade", "Fade while idle", "bool", false},
  {"general", "fade_off", "Disable idle fading", "bool", false},
  {"general", "fade_hover", "Show on hover", "bool", true},
  {"general", "fade_change", "Show on change", "bool", true},
  {"general", "fade_combat", "In combat", "bool", false},
  {"general", "fade_target", "Have a target", "bool", false},
  {"general", "fade_pet", "Have a pet", "bool", false},
  {"general", "fade_opacity", "Idle opacity (%)", "number", 20, 0, 100},
  {"general", "fade_delay", "Stay visible (ms)", "number", 3000, 0, 30000},
  {"general", "fade_duration", "Fade duration (ms)", "number", 500, 0, 3000},
  {"general", "show_npcs", "NPCs", "bool", true},
  {"general", "show_players", "Players", "bool", true},
  {"general", "show_group", "Group members", "bool", true},
  {"general", "show_pets", "Pets", "bool", true},
  {"general", "show_mercenaries", "Mercenaries", "bool", true},
  {"general", "show_corpses", "Corpses", "bool", false},
  {"general", "show_self", "Your own plate", "bool", false},
  {"general", "friendly_names_only", "Players use names only", "bool", false},
  {"layout", "width", "Bar width", "number", 142, 40, 400},
  {"layout", "height", "Health height", "number", 12, 3, 40},
  {"layout", "mana_height", "Resource height", "number", 4, 2, 20},
  {"layout", "cast_height", "Cast height", "number", 9, 3, 30},
  {"layout", "scale", "Global scale", "number", 1, 0.5, 2},
  {"layout", "target_scale", "Target scale multiplier", "number", 1.15, 1, 1.5},
  {"layout", "font_scale", "Text size multiplier", "number", 1, 0.6, 1.6},
  {"layout", "offset_y", "Vertical offset", "number", 0, -100, 100},
  {"layout", "alpha", "Opacity", "number", 1, 0.15, 1},
  {"layout", "non_target_alpha", "Other plates while targeting", "number", 0.7, 0.15, 1},
  {"layout", "distance_fade", "Fade at maximum distance", "bool", true},
  {"layout", "smoothing_ms", "Bar smoothing (milliseconds)", "number", 120, 0, 500},
  {"appearance", "plate_layout", "Plate layout", "enum", "classic", {"classic", "classic_health", "clock", "lifeline", "warder", "trails", "vanguard", "beacon", "blackglass"}},
  {"appearance", "frame_style", "Frame design", "enum", "solid", {"minimal", "solid", "bevel", "glass", "runic"}},
  {"appearance", "texture", "Bar texture", "enum", "gradient", {"flat", "gradient", "gloss", "segments"}},
  {"appearance", "target_style", "Target decoration", "enum", "arrow", {"arrow", "chevrons", "brackets", "glow", "none"}},
  {"appearance", "badge_position", "Indicator placement", "enum", "above", {"above", "below", "left", "right"}},
  {"appearance", "badge_scale", "Indicator scale", "number", 1, 0.5, 2.5},
  {"appearance", "cast_gap", "Cast bar separation", "number", 2, 0, 24},
  {"appearance", "cast_width", "Cast bar width (0 inherits)", "number", 0, 0, 400},
  {"appearance", "health_text_align", "Health text alignment", "enum", "center", {"left", "center", "right"}},
  {"appearance", "cast_text_align", "Cast text alignment", "enum", "center", {"left", "center", "right"}},
  {"appearance", "name_position", "Name position", "enum", "above", {"above", "inside", "below"}},
  {"appearance", "text_align", "Name alignment", "enum", "center", {"left", "center", "right"}},
  {"appearance", "border_width", "Border thickness", "number", 1, 0, 4},
  {"appearance", "rounding", "Corner rounding", "number", 2, 0, 12},
  {"appearance", "stack", "Separate overlapping plates", "bool", true},
  {"appearance", "stack_gap", "Stack spacing", "number", 4, 0, 20},
  {"appearance", "max_stack", "Maximum stack displacement", "number", 96, 0, 200},
  {"combat", "combat_scale", "In combat scale multiplier", "number", 1, 0.5, 1.5},
  {"combat", "rest_scale", "Out of combat scale multiplier", "number", 1, 0.5, 1.5},
  {"combat", "rest_alpha", "Out of combat opacity multiplier", "number", 1, 0.15, 1},
  {"combat", "combat_width", "In combat width (0 inherits)", "number", 0, 0, 400},
  {"combat", "rest_width", "Out of combat width (0 inherits)", "number", 0, 0, 400},
  {"combat", "combat_height", "In combat height (0 inherits)", "number", 0, 0, 40},
  {"combat", "rest_height", "Out of combat height (0 inherits)", "number", 0, 0, 40},
  {"combat", "target_width", "Target width (0 inherits)", "number", 0, 0, 400},
  {"combat", "resource_target_only", "Resource bar only on target", "bool", false},
  {"combat", "cast_target_only", "Cast bar only on target", "bool", false},
  {"combat", "low_health_pulse", "Pulse low health border", "bool", false},
  {"personal", "personal_bar", "Personal resource window", "bool", false},
  {"personal", "personal_locked", "Lock personal window position", "bool", false},
  {"personal", "personal_width", "Personal window width", "number", 280, 140, 600},
  {"personal", "personal_height", "Personal health bar height", "number", 22, 12, 50},
  {"personal", "personal_mana", "Personal mana bar", "bool", true},
  {"personal", "personal_endurance", "Personal endurance bar", "bool", true},
  {"text", "show_name", "Show names", "bool", true},
  {"text", "short_names", "Use short names", "bool", true},
  {"text", "con_name_color", "Color name and level by con", "bool", false},
  {"text", "show_level", "Show level", "bool", true},
  {"text", "level_position", "Level position", "enum", "above", {"above", "below"}},
  {"text", "show_class", "Show class", "bool", false},
  {"text", "show_distance", "Show distance", "bool", false},
  {"text", "max_name", "Maximum name characters", "number", 36, 8, 80},
  {"bars", "health_text", "Health label", "enum", "percent", {"percent", "current", "both", "none"}},
  {"bars", "show_health", "Show health bars", "bool", true},
  {"bars", "resource", "Resource bar", "enum", "mana", {"mana", "endurance", "off"}},
  {"bars", "resource_text", "Resource percentage", "bool", false},
  {"bars", "color_mode", "Health color", "enum", "consider", {"consider", "class", "health", "custom"}},
  {"bars", "low_health", "Low health threshold", "number", 25, 0, 100},
  {"bars", "low_health_color", "Highlight low health", "bool", true},
  {"casts", "show_cast", "Show observed casts", "bool", true},
  {"casts", "cast_name", "Show spell name", "bool", true},
  {"casts", "cast_time", "Show remaining cast time", "bool", true},
  {"casts", "cast_reverse", "Cast bar counts down", "bool", false},
  {"casts", "highlight_cast", "Highlight casting plates", "bool", true},
  {"indicators", "target_marker", "Target arrow", "bool", true},
  {"indicators", "stock_marks", "Group / raid numeric marks", "bool", true},
  {"indicators", "concealment_display", "Concealment display", "enum", "Parentheses + tags", {"Parentheses + tags", "Parentheses only", "Tags", "Name suffix", "Off"}},
  {"indicators", "server_indicators_awareness", "Sees your invis", "bool", true},
  {"indicators", "server_indicators_status", "Pacified and Mezzed", "bool", true},
  {"indicators", "server_indicators_marks", "Shared marker symbols", "bool", true},
  {"indicators", "show_aggro", "Show known aggro percentage", "bool", false},
  {"indicators", "highlight_aggro", "Highlight known high aggro", "bool", false},
  {"indicators", "aggro_threshold", "High aggro threshold", "number", 90, 1, 100},
  {"auras", "show_auras", "Show known target / self auras", "bool", false},
  {"auras", "aura_mode", "Aura filter", "enum", "detrimental", {"detrimental", "all", "whitelist"}},
  {"auras", "aura_names", "Aura names (comma separated)", "string", "", 512},
  {"auras", "max_auras", "Maximum aura badges", "number", 3, 1, 5},
  {"colors", "npc_color", "NPC / custom", "color", 0xe5b454},
  {"colors", "player_color", "Player", "color", 0x55b9ee},
  {"colors", "group_color", "Group", "color", 0x55d69a},
  {"colors", "pet_color", "Pet", "color", 0x89ccdf},
  {"colors", "corpse_color", "Corpse", "color", 0x9097a1},
  {"colors", "low_color", "Low health", "color", 0xff535c},
  {"colors", "mana_color", "Mana", "color", 0x4d94ff},
  {"colors", "endurance_color", "Endurance", "color", 0xe6c657},
  {"colors", "cast_color", "Casting", "color", 0xf4bb55},
  {"colors", "aggro_color", "High aggro", "color", 0xff7354},
  {"colors", "text_color", "Text", "color", 0xf2f5fa},
  {"colors", "border_color", "Border", "color", 0x202c3c},
  {"colors", "target_color", "Target border", "color", 0xf9df86},
  {"colors", "background_color", "Empty bar", "color", 0x111823},
}
M.units={{'npc','NPCs'},{'player','Players'},{'group','Group members'},{'pet','Pets'},
  {'mercenary','Mercenaries'},{'corpse','Corpses'},{'self','Your own world plate'}}
M.unit_fields={
  {'override','Use independent appearance','bool',false},
  {'width','Bar width','number',142,40,400}, {'height','Health height','number',12,3,40},
  {'mana_height','Resource height','number',4,2,20}, {'cast_height','Cast height','number',9,3,30},
  {'font_scale','Text scale','number',1,0.6,1.6}, {'scale','Unit scale','number',1,0.5,2},
  {'alpha','Unit opacity','number',1,0.15,1}, {'offset_y','Vertical offset','number',0,-100,100},
  {'custom_color','Unit health color','color',-1,-1}, {'names_only','Names only','bool',false},
  {'resource','Show resource bar','bool',true}, {'cast','Show cast bar','bool',true},
  {'plate_layout','Plate layout','enum','classic',{'classic','classic_health','clock','lifeline','warder','trails','vanguard','beacon','blackglass'}},
  {'frame_style','Frame design','enum','solid',{'minimal','solid','bevel','glass','runic'}},
  {'texture','Bar texture','enum','gradient',{'flat','gradient','gloss','segments'}},
  {'name_position','Name position','enum','above',{'above','inside','below'}},
  {'badge_position','Indicator placement','enum','above',{'above','below','left','right'}},
}
for _,unit in ipairs(M.units) do
  for _,f in ipairs(M.unit_fields) do
    M.schema[#M.schema+1]={'unit_'..unit[1],unit[1]..'_'..f[1],f[2],f[3],f[4],f[5],f[6]}
  end
end
local index = {}
for _, d in ipairs(M.schema) do index[d[2]] = d end
local function finite(n) return type(n) == "number" and n == n and math.abs(n) < math.huge end
M.finite = finite
function M.text(s, max)
  if type(s) ~= "string" then return "" end
  return (s:gsub("[%z\1-\31\127]", " ")):sub(1, max or 128)
end
function M.value(key, v)
  local d = index[key]
  if not d then return nil end
  if d[4] == "bool" then return type(v) == "boolean" and v or (type(v) ~= "boolean" and d[5] or false) end
  if d[4] == "number" then return finite(v) and math.max(d[6], math.min(d[7], v)) or d[5] end
  if d[4] == "color" then return finite(v) and math.floor(math.max(d[6] or 0, math.min(0xffffff, v))) or d[5] end
  if d[4] == "string" then return type(v) == "string" and M.text(v, d[6]) or d[5] end
  if d[4] == "enum" then
    for _, s in ipairs(d[6]) do if s == v then return v end end
    return d[5]
  end
end
function M.rule(r)
  if type(r) ~= "table" then return nil end
  local name = M.text(rawget(r, "name"), 80)
  if name == "" then return nil end
  local kind = rawget(r, "kind")
  if kind ~= "npc" and kind ~= "player" and kind ~= "pet" then kind = "any" end
  local color = rawget(r, "color")
  local scale = rawget(r, "scale")
  return {name=name, exact=rawget(r,"exact") == true, kind=kind,
    enabled=rawget(r,"enabled") ~= false, hide=rawget(r,"hide") == true,
    color=finite(color) and math.floor(math.max(0,math.min(0xffffff,color))) or 0xe5b454,
    scale=finite(scale) and math.max(0.5,math.min(2,scale)) or 1}
end
function M.repair(s)
  s = type(s) == "table" and s or {}
  local out = {version=M.VERSION, rules={}}
  for _, d in ipairs(M.schema) do out[d[2]] = M.value(d[2], rawget(s,d[2])) end
  local rules = rawget(s,"rules")
  if type(rules) == "table" then
    for i=1,M.MAX_RULES do
      local r = M.rule(rawget(rules,i))
      if r then out.rules[#out.rules+1] = r end
    end
  end
  return out
end
function M.preset(name)
  local s = M.repair()
  s.enabled = true
  for _, newPreset in ipairs(M.new_presets) do
    if name == newPreset then s.stock_marks = false; break end
  end
  if name == "Classic + Health" then
    s.plate_layout = 'classic_health'; s.frame_style = 'minimal'; s.texture = 'flat'; s.width = 40; s.height = 3
    s.target_scale = 1; s.non_target_alpha = 1; s.distance_fade = false; s.stack = false
    s.max_distance = 250; s.show_corpses = true; s.show_self = true; s.stock_marks = true
    s.short_names = false; s.show_level = false; s.health_text = 'none'; s.low_health_color = false
    s.resource = 'off'; s.show_cast = false; s.concealment_display = 'Parentheses only'
  elseif name == "Bare" or name == "Minimal" then
    s.width=110; s.height=8; s.font_scale=0.85; s.show_level=false; s.resource="off"
    s.frame_style='minimal'; s.texture='flat'; s.border_width=0; s.rounding=0
    s.name_position='below'; s.target_style='brackets'; s.badge_position='right'; s.badge_scale=0.8
    s.health_text_align='right'; s.cast_gap=7; s.cast_width=92
  elseif name == "Inset" or name == "Compact" then
    s.width=154; s.height=18; s.frame_style='solid'; s.texture='flat'; s.name_position='inside'
    s.text_align='left'; s.health_text_align='right'; s.target_style='chevrons'; s.show_level=false
    s.rounding=0; s.border_width=2; s.resource='off'; s.badge_position='above'
  elseif name == "Forged" then
    s.width=172; s.height=16; s.frame_style='bevel'; s.texture='gloss'; s.target_style='brackets'
    s.mana_height=8
    s.rounding=3; s.border_width=3; s.border_color=0x9d8656; s.name_position='above'
    s.badge_position='left'; s.badge_scale=1.1; s.show_level=true; s.health_text_align='right'
    s.cast_gap=5; s.cast_height=15; s.cast_text_align='center'
  elseif name == "Glass" then
    s.width=174; s.height=19; s.frame_style='glass'; s.texture='gloss'; s.target_style='glow'
    s.rounding=7; s.border_width=1; s.name_position='inside'; s.text_align='left'; s.health_text_align='right'
    s.badge_position='below'; s.cast_gap=10; s.cast_width=142; s.cast_height=12; s.show_level=false
    s.alpha=0.88; s.background_color=0x101d28
  elseif name == "Runic" then
    s.width=184; s.height=19; s.frame_style='runic'; s.texture='segments'; s.target_style='chevrons'
    s.mana_height=6
    s.rounding=0; s.border_width=2; s.border_color=0x8da4b8; s.name_position='above'; s.font_scale=1.15
    s.badge_position='left'; s.badge_scale=1.25; s.cast_gap=8; s.cast_width=146; s.cast_height=15
  elseif name == "Split" then
    s.width=176; s.height=11; s.frame_style='minimal'; s.texture='flat'; s.target_style='brackets'
    s.name_position='below'; s.show_level=false; s.cast_gap=18; s.cast_width=124; s.cast_height=14
    s.badge_position='right'; s.badge_scale=1.25; s.health_text_align='right'; s.cast_text_align='left'
    s.border_width=1; s.rounding=0; s.resource_text=true
  elseif name == "Tactical" then
    s.width=166; s.height=13; s.frame_style='solid'; s.texture='segments'; s.target_style='brackets'
    s.name_position='inside'; s.text_align='left'; s.health_text_align='right'; s.show_level=false
    s.badge_position='below'; s.cast_gap=6; s.cast_width=166; s.cast_height=11; s.rounding=0
    s.show_aggro=true; s.highlight_aggro=true; s.non_target_alpha=0.85
  elseif name == "Tank" then
    s.width=166; s.height=15; s.highlight_aggro=true; s.show_aggro=true; s.show_class=true
    s.frame_style='runic'; s.texture='segments'; s.target_style='chevrons'; s.badge_position='left'
  elseif name == "Healer" then
    s.width=154; s.height=14; s.resource_text=true; s.color_mode="class"; s.show_npcs=false
    s.frame_style='glass'; s.texture='gloss'; s.rounding=6; s.target_style='glow'; s.badge_position='right'
  elseif name == "Large" then
    s.width=180; s.height=18; s.font_scale=1.25; s.mana_height=7; s.cast_height=13
    s.frame_style='bevel'; s.texture='gloss'; s.target_style='brackets'; s.badge_scale=1.4
  elseif name == "Cast Focus" then
    s.cast_height=16; s.cast_color=0xffc35b; s.non_target_alpha=0.85; s.highlight_cast=true
    s.show_class=true; s.height=10; s.show_auras=true
    s.frame_style='glass'; s.texture='gloss'; s.cast_gap=12; s.cast_width=200; s.target_style='glow'
  elseif name == "Raid" then
    s.width=128; s.height=10; s.show_players=false; s.show_pets=false; s.show_mercenaries=false
    s.max_distance=170; s.stack=true; s.max_stack=150; s.show_aggro=true
    s.frame_style='minimal'; s.texture='flat'; s.name_position='inside'; s.target_style='brackets'; s.badge_position='right'
  elseif name == "Server" then
    s.width=155; s.show_class=true; s.show_auras=true; s.show_aggro=true; s.highlight_aggro=true
  elseif name == "Classic Names" then
    s.show_health=false; s.resource='off'; s.show_cast=false; s.show_level=false; s.stack=false
    s.frame_style='minimal'; s.target_style='none'
  elseif name == "Boss Clock" then
    s.plate_layout = 'clock'; s.target_only = true; s.target_width = 218; s.target_scale = 1.04
    s.height = 6; s.cast_height = 24; s.cast_gap = 8; s.show_auras = true; s.badge_position = 'right'
    s.cast_color = 0x8dbbff; s.cast_reverse = true
    s.target_style = 'brackets'; s.frame_style = 'glass'; s.resource = 'off'
  elseif name == "Lifeline" then
    s.plate_layout = 'lifeline'; s.injured_only = true; s.width = 175; s.height = 7
    s.low_health = 40; s.color_mode = 'health'; s.target_style = 'none'; s.show_level = false
    s.show_class = true; s.mana_height = 3; s.show_cast = false
    s.show_npcs = false; s.show_players = false; s.show_pets = false; s.show_mercenaries = false
  elseif name == "Warder Badge" then
    s.show_players = false; s.show_mercenaries = false
    s.pet_override = true; s.pet_plate_layout = 'warder'; s.pet_width = 186
    s.pet_height = 5; s.pet_frame_style = 'glass'; s.pet_custom_color = 0x76cab3
  elseif name == "Trail Signs" then
    s.plate_layout = 'trails'; s.show_distance = true; s.con_name_color = true; s.width = 183
    s.height = 3; s.stack_gap = 11; s.max_stack = 150; s.health_text = 'none'; s.show_cast = false
    s.target_scale = 1.05; s.target_style = 'chevrons'; s.resource = 'off'
    s.show_players = false; s.show_group = false; s.show_pets = false; s.show_mercenaries = false
  elseif name == "Quiet Travel" then
    s.frame_style = 'minimal'; s.texture = 'flat'; s.rest_scale = 0.76; s.rest_alpha = 0.72
    s.friendly_names_only = true; s.resource = 'off'; s.height = 9; s.target_style = 'none'
  elseif name == "High Contrast" then
    s.width = 179; s.height = 19; s.font_scale = 1.25; s.border_width = 3
    s.texture = 'flat'; s.target_style = 'brackets'; s.color_mode = 'custom'; s.npc_color = 0xef9e51
    s.group_override = true; s.group_custom_color = 0x67d5ad
    s.pet_override = true; s.pet_custom_color = 0x68c7ed
    for _, unit in ipairs({'group', 'pet'}) do
      s[unit .. '_width'] = s.width; s[unit .. '_height'] = s.height
      s[unit .. '_font_scale'] = s.font_scale; s[unit .. '_texture'] = s.texture
    end
  elseif name == "Spellwatch" then
    s.plate_layout = 'clock'; s.width = 182; s.cast_height = 22; s.cast_gap = 6
    s.cast_color = 0x8dbbff; s.cast_reverse = true
    s.show_health = false; s.resource = 'off'; s.show_level = false
    s.show_players = false; s.show_group = false; s.show_pets = false; s.show_mercenaries = false
  elseif name == "Aftermath" then
    s.plate_layout = 'trails'; s.width = 174; s.show_health = false; s.resource = 'off'
    s.show_cast = false; s.show_level = false; s.show_distance = true; s.target_style = 'none'
    s.show_npcs = false; s.show_players = false; s.show_group = false
    s.show_pets = false; s.show_mercenaries = false; s.show_corpses = true
  elseif name == "Crowd Control" then
    s.plate_layout = 'trails'; s.texture = 'segments'; s.width = 167; s.height = 5; s.cast_height = 15
    s.stack_gap = 8; s.target_style = 'chevrons'; s.badge_position = 'above'; s.show_auras = true
    s.stock_marks = true; s.health_text = 'none'; s.resource = 'off'
    s.show_players = false; s.show_group = false; s.show_pets = false; s.show_mercenaries = false
  elseif name == "Iron Vanguard" then
    s.npc_override = true; s.npc_plate_layout = 'vanguard'; s.npc_width = 186; s.npc_height = 11
    s.npc_frame_style = 'bevel'; s.npc_texture = 'segments'; s.npc_resource = false; s.npc_cast = false
    s.color_mode = 'consider'; s.con_name_color = true; s.low_health = 30; s.border_width = 3
    s.target_width = 216; s.target_scale = 1.07; s.target_style = 'brackets'
    s.show_players = false; s.show_pets = false; s.show_mercenaries = false
  elseif name == "Beacon" then
    s.group_override = true; s.group_plate_layout = 'beacon'; s.group_width = 181; s.group_height = 10
    s.group_frame_style = 'glass'; s.group_texture = 'gradient'; s.group_cast = false; s.group_mana_height = 4
    s.group_color = 0x68dab9; s.low_health = 40; s.show_class = true
    s.show_players = false; s.show_pets = false; s.show_mercenaries = false
  elseif name == "Blackglass" then
    s.npc_override = true; s.npc_plate_layout = 'blackglass'; s.npc_width = 190; s.npc_height = 12
    s.npc_frame_style = 'glass'; s.npc_texture = 'gloss'; s.npc_resource = false; s.npc_cast_height = 10
    s.npc_custom_color = 0xb691ee; s.border_color = 0x956dc6; s.target_color = 0xd3adf5
    s.show_aggro = true; s.highlight_aggro = true; s.aggro_threshold = 85
    s.target_width = 224; s.target_scale = 1.06; s.target_style = 'chevrons'; s.cast_gap = 3
    s.show_players = false; s.show_pets = false; s.show_mercenaries = false
  end
  return s
end
local function hex(s) return (s:gsub(".", function(c) return string.format("%02x",c:byte()) end)) end
local function unhex(s)
  if #s%2~=0 or s:find("[^%da-fA-F]") then return nil end
  return (s:gsub("..",function(c) return string.char(tonumber(c,16)) end))
end
-- Text imports cannot contain code. Unknown keys and malformed records are refused.
function M.export(settings)
  local s, out = M.repair(settings), {"NAMEPLATES1"}
  for _, d in ipairs(M.schema) do
    local v=s[d[2]]
    if d[4]=="string" then v=hex(v) end
    out[#out+1]=d[2].."="..tostring(v)
  end
  for _,r in ipairs(s.rules) do
    out[#out+1]=table.concat({"rule",hex(r.name),r.exact and "1" or "0",r.kind,r.enabled and "1" or "0",
      r.hide and "1" or "0",r.color,r.scale},"|")
  end
  return table.concat(out,"\n")
end
function M.import(text)
  if type(text)~="string" or #text>32768 then return nil,"Profile text is too large." end
  local first, s, seen, lines = true, {rules={}}, {}, 0
  for raw_line in (text.."\n"):gmatch("([^\n]*)\n") do
    local line=raw_line:gsub("\r$",""); lines=lines+1
    if lines>512 then return nil,"Too many profile records." end
    if first then
      if line == "CREST1" then s.enabled = true
      elseif line ~= "NAMEPLATES1" then return nil, "Expected a nameplate profile." end
      first = false
    elseif line~="" then
      if line:sub(1,5)=="rule|" then
        local n,e,k,en,h,c,z=line:match("^rule|([%da-fA-F]*)|([01])|(%a+)|([01])|([01])|(%d+)|([%d%.]+)$")
        local name=n and unhex(n)
        if not name or #s.rules>=M.MAX_RULES then return nil,"Invalid rule record." end
        local r=M.rule{name=name,exact=e=="1",kind=k,enabled=en=="1",hide=h=="1",color=tonumber(c),scale=tonumber(z)}
        if not r then return nil,"Invalid rule name." end
        s.rules[#s.rules+1]=r
      else
        local key,v=line:match("^([%w_]+)=(.*)$")
        local d=key and index[key]
        if not d or seen[key] then return nil,"Unknown or duplicate setting." end
        seen[key]=true
        if d[4]=="bool" then
          if v~="true" and v~="false" then return nil,"Invalid boolean." end
          v=v=="true"
        elseif d[4]=="number" or d[4]=="color" then
          v=tonumber(v); if not finite(v) then return nil,"Invalid number." end
        elseif d[4]=="string" then v=unhex(v); if not v then return nil,"Invalid text." end
        else
          local valid=false; for _,entry in ipairs(d[6]) do if entry==v then valid=true end end
          if not valid then return nil,"Invalid selection." end
        end
        s[key]=v
      end
    end
  end
  return M.repair(s)
end
M.presets = {M.DEFAULT_PRESET, "Bare", "Inset", "Forged", "Glass", "Runic", "Split", "Tactical", "Tank", "Healer", "Large", "Cast Focus", "Raid", "Classic Names"}
M.new_presets = {"Classic + Health", "Iron Vanguard", "Beacon", "Blackglass", "Spellwatch", "Aftermath", "Crowd Control", "Boss Clock",
  "Lifeline", "Warder Badge", "Trail Signs", "Quiet Travel", "High Contrast"}
M.preview_scenario = {
  ['Classic + Health'] = 'standard',
  ['Iron Vanguard'] = 'vanguard', Beacon = 'beacon', Blackglass = 'blackglass',
  ['Boss Clock'] = 'boss', Lifeline = 'wounded', ['Warder Badge'] = 'pet', ['Trail Signs'] = 'crowd',
  ['Quiet Travel'] = 'travel', Spellwatch = 'casters', Aftermath = 'recovery', ['Crowd Control'] = 'control',
}
M.fields = index
M.descriptions = {
  ['Classic + Health'] = 'Keeps the standard nameplate look with full names and a matching health strip.',
  ['Iron Vanguard'] = 'Armored NPC plates frame difficulty in an iron shield and give low health its own prominent rail.',
  Beacon = 'Gold compass diamonds mark group members, with a bright health rail and a separate strip for known mana.',
  Blackglass = 'Angular violet NPC banners put health and known aggro in view, with compact casts when observed.',
  ['Boss Clock'] = 'Shows only your current target, with a wide timer for its observed cast and a thin health strip.',
  Lifeline = 'Puts wounded allies first with large health percentages and a separate strip for known mana.',
  ['Warder Badge'] = 'Gives pets a labeled badge with large health text while other plates keep their usual layout.',
  ['Trail Signs'] = 'NPC signboards show distance beside the name and health in a thin underline.',
  ['Quiet Travel'] = 'Shows friendly names and dims and shrinks other plates out of combat.',
  ['High Contrast'] = 'Enlarges text, brightens bars and adds strong borders and target brackets.',
  Spellwatch = 'Puts observed enemy casts and their remaining time first across multiple NPC plates.',
  Aftermath = 'Shows corpse name and distance on a quiet plaque during recovery.',
  ['Crowd Control'] = 'Shows known target auras, group or raid marks, and observed cast cues across a pull.',
  Classic='The starting layout. Solid frames with names above and health, resources and casts together.',
  Bare='Unframed thin strips, names below, indicators at the side and a detached cast bar.',
  Inset='Square boxed bars, names inside, health aligned right and large target chevrons.',
  Forged='Raised metal bevel, glossy fill, side indicators and bracketed targets.',
  Glass='Rounded translucent glass, inset names, lower indicators and a detached cast bar.',
  Runic='Angular ornamental frame, segmented fill, side sigils and strong target chevrons.',
  Split='Lightweight health strip with a narrower, separated cast bar and side indicators.',
  Tactical='Segmented dashboard bars, inset labels, lower indicators and target brackets.',
  Tank='Armored segmented frame with aggro emphasis and target chevrons.',
  Healer='Glass group plates with readable resource labels and side indicators.',
  Large='Large beveled bars and enlarged text, resources, casts and indicators.',
  ['Cast Focus']='Compact health with a larger detached cast bar and known aura badges.',
  Raid='Dense, minimal inset plates with side indicators and bounded separation.',
  ['Classic Names']='Names and indicators without health, resource or cast bars.',
}
return M
