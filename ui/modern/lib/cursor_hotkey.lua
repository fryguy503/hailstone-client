-- Login and Options share the same binding. Only a visible editor renews the keyboard capture.
local API = hs.UI

return function(setOption)
  setOption = setOption or API.settings.SetOption
  local capture = API.settings.Option("cursor_hotkey_capture")
  if capture and capture > 0 then
    ui.TextWrapped(capture == 2 and "Key unavailable. Try another or press Esc." or "Press a new hotkey or Esc to cancel.")
    local cancel = ui.Button("Cancel##cursor_hotkey_capture")
    setOption("cursor_hotkey_capture", cancel and 0 or 2)
    ui.RedrawIn(0)
    return
  end
  local keys = API.settings.OptionChoices("cursor_hotkey")
  ui.TextWrapped(keys and keys[1] or "Ctrl+Shift+L")
  if capture == nil then return end
  if ui.Button("Change##cursor_hotkey_capture") then
    setOption("cursor_hotkey_capture", 1)
    ui.RedrawIn(0)
  end
  ui.SameLine()
  if ui.Button("Reset##cursor_hotkey_reset") then setOption("cursor_hotkey", 0) end
  ui.PushTextWrapPos(0)
  ui.TextDisabled("The cursor hotkey takes priority over game bindings.")
  ui.PopTextWrapPos()
end
