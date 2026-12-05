local API = hs.UI
local W = dofile("lib/window.lua")
local M = dofile("lib/markets.lua")
local T = W.T
local WINDOW = "VoteWnd"
local POLLS, CHOICES = "VW_PollList", "VW_ChoiceList"
local lists = { {}, {} }

local function draw_row(row, x0, y0, x1, y1)
  M.row(row, x0, y0, x1, y1, row.texts[1], row.texts[2], { rightW = T.px(112), icon = false })
end

ui.window("Neighborhood Polls", function()
  if not W.shown(WINDOW) then return end
  if W.begin("Neighborhood Polls", {
      w = 1070, h = 715, title = "Neighborhood Polls", hints = { {"a", "Select / activate"}, {"b", "Close"} }
    }) then
    local x0, y0, x1, y1 = W.area()
    local mid = y0 + (y1 - y0) * 0.40
    M.list(WINDOW, POLLS, lists[1], x0, y0, x1, mid,
      { rowH = 49, draw = draw_row, inspect = false, empty = "No neighborhood polls." })
    local wx, wy = ui.GetWindowPos()
    ui.SetCursorPos(x0 - wx, mid - wy)
    local question = API.windows.Text(WINDOW, "VW_Question_Label") or ""
    if question ~= "" then ui.TextWrapped(question) end
    local _, answers_y = ui.GetCursorScreenPos()
    local footer_y = math.max(answers_y + T.px(62), y1 - T.px(92))
    M.list(WINDOW, CHOICES, lists[2], x0, answers_y, x1, footer_y,
      { rowH = 49, draw = draw_row, inspect = false, empty = "No answers or results available." })
    ui.SetCursorPos(x0 - wx, footer_y - wy)
    local status = API.windows.Text(WINDOW, "VW_Status_Label") or ""
    if status ~= "" then ui.TextWrapped(status) end
    M.buttons(WINDOW, { {"VW_Submit_Button", "Vote", { primary = true, useText = true }} }, x0, x1, T.px(48))
  end
  if W.finish() then API.windows.Show(WINDOW, false) end
end)
