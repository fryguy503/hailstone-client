-- Item display slots shared by both packs. Only the host can activate a contribution.
local API = hs.UI
local window = "ItemDisplayWindow"
local E = API.extensions
local available
local state, used, sections, empty = {}, {}, {}, {}
local names = { "panel", "context", "tooltip" }

-- Six displays can be open together. Share their metadata for this frame, never their item.
local function refresh()
  local now = ui.GetFrameCount()
  if state.frame == now then return end
  state.frame = now
  local list = false
  for _, slot in ipairs(names) do
    local active, drawing, contributions = E.HasContent(window, slot)
    sections[slot], used[slot] = drawing, active
    list = list or contributions
  end
  state.rows = list and API.contributions.List(window) or empty
  if used.tooltip and not sections.tooltip then
    used.tooltip = false
    for _, row in ipairs(state.rows) do
      if row.target == "tooltip" and row.text ~= "" then used.tooltip = true break end
    end
  end
end

local function draw(slot, context, height)
  if sections[slot] then E.DrawSection(window, slot, "before", context) end
  for _, row in ipairs(state.rows) do
    if row.target == slot and (slot ~= "tooltip" or row.text ~= "") then
      ui.TextWrapped(row.plugin .. (row.text == "" and "" or " · " .. row.text))
      if slot ~= "tooltip" and row.action_label ~= "" and not row.disabled then
        ui.PushID(row.owner)
        ui.PushID(row.id)
        -- Keep an add-on label from changing the widget ID or hiding the end of the label.
        local pressed = ui.Button(row.action_label:gsub("#", "#\u{200b}") .. "###activate", 0, height)
        ui.PopID()
        ui.PopID()
        if pressed then
          if slot == "context" then ui.CloseCurrentPopup() end
          API.contributions.Activate(window, row.owner, row.id)
        end
      end
    end
  end
  if sections[slot] then E.DrawSection(window, slot, "after", context) end
end

return function(display, height, iconMenu)
  if available == nil then available = API.Supports and API.Supports("extensions", "HasContent") end
  if not available then return end
  refresh()
  if not (used.panel or used.context or used.tooltip) then return end
  local item = API.inventory.SlotItem(display, "Hailstone_Item")
  if not item then return end
  local context = {display = display, id = item.id, name = item.name}
  ui.PushID(item.id)
  if used.context or used.tooltip then
    local label = used.context and "Item add-ons" or "Add-on notes"
    local open = ui.Button(label .. "##item-addons", -1, height)
    if open or iconMenu or ui.IsItemClicked(ui.Mouse.Right) then ui.OpenPopup("##item-menu") end
    local showTip = used.tooltip and (ui.IsItemHovered() or ui.IsItemFocused())
    if ui.BeginPopup("##item-menu") then
      draw(used.context and "context" or "tooltip", context, height)
      ui.EndPopup()
    elseif showTip and ui.BeginTooltip() then
      draw("tooltip", context, height)
      ui.EndTooltip()
    end
  end
  if used.panel then draw("panel", context, height) end
  ui.PopID()
end
