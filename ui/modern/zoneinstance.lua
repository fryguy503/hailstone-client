local API = hs.UI
local hud = dofile("lib/hud.lua")
local W = dofile("lib/widgets.lua")
local WINDOW = "MIZoneSelectWnd"

ui.window("Choose a Zone Instance", function()
  if not API.session.InGame() then return end
  hud.Dialog(WINDOW, "Choose a Zone Instance", {
    size = function() return 400, 280 end,
    resizable = { 300, 200 },
    keepTitle = true,
    place = function(sw, sh, w, h) return (sw - w) / 2, (sh - h) / 2 end,
  }, function(_, _, _, _, s)
    local _, lineH = ui.CalcTextSize("Ag")
    local buttonH = lineH + 10 * s
    W.List(WINDOW, "ZoneList", 0, -(buttonH + 8 * s))
    if ui.IsKeyPressed and ui.Key and ui.Key.Enter and ui.IsKeyPressed(ui.Key.Enter)
        and ui.IsWindowFocused(ui.HoveredFlags.ChildWindows) and W.State(WINDOW, "SelectButton") then
      API.windows.ClickChild(WINDOW, "SelectButton", "left")
    end
    W.ButtonRow(WINDOW, {
      { "SelectButton", "Select", { primary = true } },
      { "CancelButton", "Cancel" },
    }, buttonH)
  end)
end)
