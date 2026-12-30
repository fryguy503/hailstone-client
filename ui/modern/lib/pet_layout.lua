-- A separate choice from Unit Frame Manager's saved design. Stock resumes that design.
local M = {}
local bannerKey = "pet.dashboard.portrait"
local choices = { "Stock", "Commands", "Compact", "Pack" }
local labels = { Stock = "Stock", Commands = "Commands", Compact = "Compact", Pack = "Pack view" }

function M.Current()
  local selected = ui.GetSetting("pet.layout")
  return labels[selected] and selected or "Stock"
end

function M.ShowBanner()
  return ui.GetSetting(bannerKey) == "1"
end

function M.BannerMenu()
  local shown = M.ShowBanner()
  if ui.MenuItem("Show banner", shown) then ui.SetSetting(bannerKey, not shown) end
end

function M.BannerCheckbox()
  local shown, changed = ui.Checkbox("##pet_banner", M.ShowBanner())
  if changed then ui.SetSetting(bannerKey, shown) end
end

local function choose(combo)
  local selected = M.Current()
  for _, key in ipairs(choices) do
    local picked
    if combo then picked = ui.Selectable(labels[key], selected == key)
    else picked = ui.MenuItem(labels[key], selected == key) end
    if picked then ui.SetSetting("pet.layout", key) end
  end
end

function M.Menu()
  if ui.BeginMenu("Pet layout") then
    choose(false)
    ui.EndMenu()
  end
end

function M.Combo()
  if ui.BeginCombo("##pet_layout", labels[M.Current()]) then
    choose(true)
    ui.EndCombo()
  end
end

return M
