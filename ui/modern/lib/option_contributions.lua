-- Modern Options and its managers present the same OptionsWindow contribution targets.
local API = hs.UI
local list = API.Supports("contributions", "List") and API.contributions.List
local activate = API.Supports("contributions", "Activate") and API.contributions.Activate
local M = {}

function M.Collect()
  local groups = {}
  if list then
    for _, item in ipairs(list("OptionsWindow")) do
      local group = groups[item.target] or {}
      groups[item.target] = group
      group[#group + 1] = item
      group.disabled = group.disabled or item.disabled
    end
  end
  return groups
end

function M.Text(item)
  return item.text ~= "" and (item.plugin .. ": " .. item.text) or item.plugin
end

function M.Draw(item)
  ui.TextWrapped(M.Text(item))
  if item.action_label and item.action_label ~= "" and activate then
    ui.PushID(item.owner)
    ui.PushID(item.id)
    if ui.Button(item.action_label) then activate("OptionsWindow", item.owner, item.id) end
    ui.PopID()
    ui.PopID()
  end
end

function M.DrawGroup(group)
  if group then
    for _, item in ipairs(group) do M.Draw(item) end
  end
end

function M.Setting(groups, key, draw, ...)
  local value = API.settings.Option(key)
  if value == nil then return false end
  local group = groups["setting:" .. key]
  local disabled = group and group.disabled
  if disabled then ui.BeginDisabled() end
  local nextValue = draw(value, key, ...)
  if disabled then ui.EndDisabled() end
  M.DrawGroup(group)
  local changed = not disabled and nextValue ~= nil and nextValue ~= value
  if changed then API.settings.SetOption(key, nextValue) end
  return changed
end

local function checkbox(value, key, label, help)
  local checked, changed = ui.Checkbox(label .. "##" .. key, value ~= 0)
  if help and ui.IsItemHovered(ui.HoveredFlags.DelayShort) then ui.SetTooltip(help) end
  if changed then return checked and 1 or 0 end
end

function M.Check(groups, key, label, help)
  return M.Setting(groups, key, checkbox, label, help)
end

return M
