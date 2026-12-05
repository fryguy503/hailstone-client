local API = hs.UI
local T = dofile("lib/theme.lua")
local W = dofile("lib/window.lua")
local M = dofile("lib/model.lua")
local WINDOW = "MIZoneSelectWnd"
local choices = {}

ui.window("Choose a Zone Instance", function()
  if not W.shown(WINDOW) then return end
  T.frame()
  if W.begin("Choose a Zone Instance", { w = 1050, h = 680, title = "Choose a Zone Instance", alwaysFocus = true,
        hints = { { "a", "Select row" }, { "y", "Confirm" }, { "b", "Cancel" } } }) then
    local x0, y0, x1, y1 = W.area()
    local wx, wy = ui.GetWindowPos()
    local bh = T.px(72)
    M.list(WINDOW, "ZoneList", choices, x0, y0, x1, y1 - bh - T.px(14), {
      activate = function(i)
        API.windows.ListClick(WINDOW, "ZoneList", i - 1, "double")
      end,
    })
    ui.SetCursorPos(x0 - wx, y1 - bh - wy)
    M.buttons(WINDOW, {
      { "SelectButton", "Select", { primary = true, glyph = "y" } },
      { "CancelButton", "Cancel" },
    }, x0, x1, bh)
  end
  if W.finish() then API.windows.Show(WINDOW, false) end
end)
