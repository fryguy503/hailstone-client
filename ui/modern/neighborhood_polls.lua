local API = hs.UI
local hud = dofile("lib/hud.lua")
local W = dofile("lib/widgets.lua")
local WINDOW = "VoteWnd"
local POLLS, CHOICES = "VW_PollList", "VW_ChoiceList"
local SUBMIT = "VW_Submit_Button"

local OPTS = {
  size = function() return 530, 465 end,
  resizable = { 380, 350 },
  onClose = function() API.windows.Show(WINDOW, false) end,
}

local function body(_, _, w, h, s)
  W.List(WINDOW, POLLS, w, math.max(100 * s, h * 0.31))
  local question = API.windows.Text(WINDOW, "VW_Question_Label") or ""
  if question ~= "" then ui.TextWrapped(question) end
  W.List(WINDOW, CHOICES, w, math.max(82 * s, h * 0.36))
  local status = API.windows.Text(WINDOW, "VW_Status_Label") or ""
  if status ~= "" then ui.TextWrapped(status) end
  W.Button(WINDOW, SUBMIT, API.windows.Text(WINDOW, SUBMIT) or "Vote", { primary = true, width = 118 * s })
end

ui.window("Neighborhood Polls", function()
  if not API.session.InGame() then return end
  hud.Dialog(WINDOW, "Neighborhood Polls", OPTS, body)
end)
