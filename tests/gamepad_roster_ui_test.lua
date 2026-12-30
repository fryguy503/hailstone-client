-- Drive the shipped windows with a live selection and roster independent of the display cache.
local realDofile = dofile
local function noop() end
local function yes() return true end
local function identity(x) return x end

local function rig(pack)
  local s = { guild = "Guild", target = "Amy", selected = "Amy", names = { "Amy", "Brad" },
    authority = true, frame = 0, calls = {} }
  local function record(button, who)
    s.calls[#s.calls + 1] = { button, who }
  end
  GPSTATE = {}
  ui = {
    GetTime = function() return s.frame * 0.016 end, window = function(_, draw) s.window = draw end,
    GetSetting = function() return "" end, SetCursorPos = noop, SameLine = noop,
    SetCursorScreenPos = noop, GetWindowPos = function() return 0, 0 end,
    GetCursorScreenPos = function() return 0, 0 end, GetContentRegionAvail = function() return 500 end,
    BeginChild = yes, EndChild = noop, Dummy = noop, CalcTextSize = function() return 20, 10 end,
  }
  local windows = {
    TabPage = function() return 0 end, SetTabPage = noop,
    Text = function(_, child) return child == "GuildName" and s.guild or "" end,
    ChildState = function() return s.authority, false end,
    ChildShown = function(_, id) return id == "UpdateMOTDButton" and s.authority end,
    ListInfo = function(_, list)
      if list == "MemberList" or list == "RAID_PlayerList" or list == "RAID_NoteList" then
        local selected = -1
        for i, name in ipairs(s.names) do if name == s.selected then selected = i - 1 end end
        return #s.names, 8, selected
      end
      return 0, 0, -1
    end,
    ListRow = function(_, list, index)
      local name = s.names[index + 1]
      if not name then return end
      if list == "MemberList" then return { name, "60", "Cleric", "Member", "", "", "Zone", "" } end
      if list == "RAID_PlayerList" then return { "1", name, "60", "Cleric", "", "" } end
      if list == "RAID_NoteList" then return { "1", name, s.note or "" } end
    end,
    ListClick = function(_, list, row)
      assert(list == "RAID_NoteList")
      s.selected = assert(s.names[row + 1])
      return true
    end,
    SetText = function(_, _, text) s.text = text end,
    ClickChild = function(_, child) record(child, child == "InviteButton" and s.target or s.selected) end,
  }
  hs = { UI = { windows = windows, session = { InGame = yes }, menus = { Contexts = yes },
    character = { Gauge = function() return 100, s.target, 1 end } } }
  local libs = {
    ["lib/theme.lua"] = { C = {}, S = 1, frame = noop, font = noop, unfont = noop, rect = noop, draw = noop,
      px = identity, fit = identity, button = function(id, _, _, _, opts) return id == s.hit and not opts.disabled end },
    ["lib/window.lua"] = { shown = yes, begin = yes, area = function() return 0, 0, 1600, 1000, 1600 end,
      pressed = noop, finish = noop, back = noop, list = noop, toSide = noop, sideBefore = noop, sideAfter = noop,
      confirm = function(state)
        local question = state.confirm
        s.prompt = question[1]
        if s.hit == "yes" then state.confirm = nil; question[2]() end
      end },
    ["lib/keyboard.lua"] = { new = function() return {} end,
      open = function(kb, prompt) s.prompt, kb.open = prompt, true end,
      draw = function(kb)
        if s.hit == "done" then kb.text, kb.open = "Typed note", false; return "ok" end
      end },
    ["lib/child.lua"] = { new = function() return {} end, busy = noop, button = noop },
    ["lib/markets.lua"] = { view = identity, frame = noop, order = function(_, rows) return rows end,
      viewBar = function() return 160 end },
    ["lib/extensions.lua"] = { Reset = noop, Used = noop, HasReview = noop },
    ["lib/click_casting.lua"] = {},
    ["lib/textbox.lua"] = {}, ["lib/pad.lua"] = {},
  }
  dofile = function(path) return assert(libs[path], path) end
  realDofile((CLIENT_ROOT or ".") .. "/ui/gamepad/" .. pack .. ".lua")
  dofile = realDofile
  function s.draw(hit)
    s.frame, s.hit = s.frame + 1, hit
    s.window()
  end
  function s.expect(button)
    if not button then assert(#s.calls == 0 and not s.text); return end
    assert(#s.calls == 1 and s.calls[1][1] == button and s.calls[1][2] == "Amy", button)
    if button:find("Update") then assert(s.text == "Typed note") end
  end
  s.draw()
  return s
end

for _, change in ipairs({ "none", "target", "guild", "authority" }) do
  local s = rig("guild")
  s.draw("##invite")
  assert(s.prompt:find("Amy", 1, true))
  if change == "target" then s.target = "Brad" end
  if change == "guild" then s.guild = "Other" end
  if change == "authority" then s.authority = false end
  s.draw("yes")
  s.expect(change == "none" and "InviteButton")
end

for key, button in pairs({ remove = "RemoveButton", promote = "PromoteButton", demote = "DemoteButton",
    leader = "MakeLeaderButton", tribute = "TributeOptOutButton", trophy = "TrophyTributeOptOutButton",
    public = "UpdatePublicButton", personal = "UpdatePersonalButton" }) do
  local finish = button:find("Update") and "done" or "yes"
  for _, change in ipairs({ "before", "after", "selection", "authority", "guild" }) do
    local s = rig("guild")
    if change == "before" then s.names = { "Brad", "Amy" } end
    s.draw("##" .. key)
    s.draw()
    if change == "before" then assert(not s.prompt)
    else assert(s.prompt:find("Amy", 1, true)) end
    if change == "after" then s.names = { "Brad", "Amy" } end
    if change == "selection" then s.selected = "Brad" end
    if change == "authority" then s.authority = false end
    if change == "guild" then s.guild = "Other" end
    s.draw(finish)
    s.expect(change == "after" and button)
  end
end

for _, change in ipairs({ "none", "before", "reordered", "replaced", "left", "authority", "note" }) do
  local s = rig("raid")
  if change == "before" then s.names = { "Brad", "Amy" } end
  s.draw("##note")
  if change == "before" then assert(not s.prompt)
  else assert(s.prompt == "Note for Amy") end
  if change == "reordered" then s.names = { "Brad", "Amy" } end
  if change == "replaced" then s.names = { "Chris", "Brad" } end
  if change == "left" then s.names = { "Brad" } end
  if change == "authority" then s.authority = false end
  if change == "note" then s.note = "Newer note" end
  s.draw("done")
  s.expect((change == "none" or change == "reordered") and "NoteUpdateButton")
end
