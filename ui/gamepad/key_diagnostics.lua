-- Step through findings with the shoulder buttons. Applying the draft is a separate action.
local API = hs.UI
local W = dofile("lib/window.lua")
local T, pad = W.T, W.pad
local C, px = T.C, T.px
local WINDOW = "KeyDiagnosticsWindow"
local TITLE = "Keybinding diagnostics"
local window = { w = 1140, h = 860, title = TITLE, alwaysFocus = true }
local hints = { { "a", "Choose" }, { "lb", "Previous" }, { "rb", "Next" }, { "b", "Close" } }
local keyHints = { { "a", "Choose" }, { "x", "Clear key" }, { "lb", "Previous" }, { "rb", "Next" }, { "b", "Close" } }
local captureHints = { { "a", "Choose" }, { "b", "Cancel" } }
local primary = { primary = true }
local primaryCap, alternateCap = { sub = "Primary", align = 0.5 }, { sub = "Alternate", align = 0.5 }
local categories = { conflict = "Shortcut conflict", broken = "Broken hotbutton" }
local view, choices, owners = {}, { offset = 0, selected = 1 }, { offset = 0 }
local revision, row, message, category, title, keep
local capturing, captureTarget, collisionTitle

local function refresh()
  if revision == view.revision then return end
  local previous = row and row.id
  revision, row = view.revision, view.rows[view.selected]
  window.subtitle = view.character .. "     " .. view.remaining .. " to review     " .. view.pending .. " pending"
  capturing = view.captureChoice > 0
  window.hints = hints
  if not row then return end
  if previous ~= row.id then choices.offset, choices.selected = 0, 1 end
  choices.selected = math.max(1, math.min(choices.selected, #row.choices))
  category = (row.resolved and "Conflict resolved" or categories[row.kind]) .. "     " .. view.selected .. " of " .. #view.rows
  title = row.title
  if row.kind == "broken" then
    title = title .. "    /    Hotbar " .. row.bar .. "    Page " .. row.page .. "    Button " .. row.slot
    keep = "Keep link"
  else
    title = row.key .. "    /    " .. title
    local first, count = nil, 0
    for i, item in ipairs(row.choices) do
      if item.owns then first, count = first or i, count+1 end
    end
    if row.resolved then choices.selected = 0
    elseif first and not row.choices[choices.selected].owns then choices.selected = first end
    keep = count > 2 and "Keep all" or "Keep both"
    if row.staged < 0 then window.hints = keyHints end
  end
  if capturing then
    window.hints = captureHints
    captureTarget = row.choices[view.captureChoice].label .. (view.captureBank == 1 and "   /   Primary" or "   /   Alternate")
    collisionTitle = view.captureKey .. " is already assigned to"
    owners.offset = 0
  end
end

local function selectFinding(delta)
  if #view.rows < 2 then return end
  local i = (view.selected+delta-1) % #view.rows + 1
  message = API.settings.KeyDiagnosticAction("select", i, 0, view.revision)
end
local function action(op, index)
  message = API.settings.KeyDiagnosticAction(op, view.selected, index, view.revision)
  ui.Invalidate()
end
local function drawChoice(i, x, y, x1, y1)
  x, x1 = x+px(18), x1-px(18)
  local item = row.choices[i]
  if row.kind == "conflict" then
    T.textIn(x, y, x1, y1, item.label, item.owns and C.text or C.dim)
    return
  end
  local mid = (y+y1)/2
  T.textIn(x, y, x1, mid, item.label, choices.selected == i and C.accent or C.text)
  T.font(18)
  T.textIn(x, mid, x1, y1, item.detail, C.dim)
  T.unfont()
end
local function choose(i)
  if row.kind == "conflict" and (row.resolved or not row.choices[i].owns) then return end
  choices.selected, message = i, nil
  ui.Invalidate()
end
local function button(id, text, x, y, w, highlight, disabled)
  ui.SetCursorScreenPos(x, y)
  return T.button(id, text, w, px(56), highlight and primary or nil, pad, disabled)
end

local function binding(x, y, w, i, first, key, changed)
  ui.SetCursorScreenPos(x, y)
  local opts = first and primaryCap or alternateCap
  opts.color = changed and C.accent or (not row.resolved and key == row.key) and C.bad or C.text
  local clicked, focused = T.button(first and "##primary" or "##alternate", key ~= "" and key or "-",
      w, px(74), opts, pad)
  if clicked then
    action(first and "capturePrimary" or "captureAlternate", i)
  elseif key ~= "" and (ui.IsItemClicked(ui.Mouse.Right) or (focused and W.pressed("x"))) then
    action(first and "clearPrimary" or "clearAlternate", i)
  end
  if ui.IsItemHovered() then
    ui.SetTooltip(key ~= "" and "Click to remap. Right-click to clear." or "Click to assign a shortcut.")
  end
end
local function drawOwner(i, x, y, x1, y1)
  T.textIn(x+px(18), y, x1-px(18), y1, view.conflicts[i], C.text)
end
local function capture(x, y, right, bottom, w)
  local by, gap = bottom-px(138), px(14)
  T.font(26)
  T.textIn(x, y, right, y+px(56), captureTarget, C.accent, 0.5)
  T.unfont()
  if view.captureKey == "" then
    T.textIn(x, y+px(64), right, by-px(80), "Press a shortcut on the keyboard", C.text, 0.5)
    local hint = view.captureMessage ~= "" and view.captureMessage or "Press Esc to cancel."
    T.textIn(x, by-px(80), right, by-px(16), hint, C.dim, 0.5)
    if button("##cancel", "Cancel", x, by, w) then action("cancelCapture", view.captureChoice) end
    return
  end
  T.textIn(x, y+px(65), right, y+px(114), collisionTitle, C.text, 0.5)
  local top = y+px(136)
  ui.SetCursorScreenPos(x, top)
  W.list("owners", owners, #view.conflicts, math.max(1, math.floor((by-top-px(55))/px(72))), 62, w, drawOwner)
  T.textIn(x, by-px(54), right, by, "Move here removes the shortcut from the actions above.", C.dim, 0.5)
  local bw = (w-2*gap)/3
  if button("##cancel", "Cancel", x, by, bw) then action("cancelCapture", view.captureChoice) end
  if button("##share", "Keep both", x+bw+gap, by, bw) then action("share", view.captureChoice) end
  if button("##move", "Move here", right-bw, by, bw, true) then action("move", view.captureChoice) end
end

local function review(x, y, right, bottom, w)
  local gap, nav = px(14), px(154)
  local previous = button("##previous", "Previous", x, y, nav, false, #view.rows < 2)
  local nextRow = button("##next", "Next", right-nav, y, nav, false, #view.rows < 2)
  if previous or W.pressed("lb") then selectFinding(-1)
  elseif nextRow or W.pressed("rb") then selectFinding(1) end
  T.textIn(x+nav+gap, y, right-nav-gap, y+px(56), category, C.accent, 0.5)
  T.font(26)
  T.textIn(x, y+px(64), right, y+px(103), title, C.text)
  T.unfont()
  local conflict = row.kind == "conflict"
  local reason = conflict and row.staged < 0 and "Choose a key to remap it. Press X or right-click to clear." or row.reason
  T.textIn(x, y+px(103), right, y+px(136), reason, C.dim)
  local top, buttons = y+px(151), bottom-px(138)
  if row.staged >= 0 then
    local item = row.choices[row.staged]
    T.textIn(x, top, right, buttons, item and item.action or keep, C.accent, 0.5)
    if button("##undo", "Review again", x, buttons, w) then action("stage", -1) end
    return
  end
  local left = px(262)
  if #row.choices > 0 then
    local visible = math.max(1, math.floor((buttons-top-px(40))/px(84)))
    local cw = math.min(w*0.24, px(220))
    local offset = math.min(choices.offset, math.max(0, #row.choices-visible))
    ui.SetCursorScreenPos(x, top)
    W.list("choices", choices, #row.choices, visible, 74, conflict and w-2*cw-gap or w, drawChoice, choose)
    if conflict then
      -- W.list can scroll at the end of its draw. Keep the two key columns aligned to the rows just painted.
      for i = 1+offset, math.min(#row.choices, offset+visible) do
        local item = row.choices[i]
        local yy = top + (i-offset-1)*(px(74)+px(10))
        ui.PushID(i)
        binding(right-2*cw-gap, yy, cw, i, true, item.primary, item.primaryChanged)
        binding(right-cw, yy, cw, i, false, item.alternate, item.alternateChanged)
        ui.PopID()
      end
      if row.resolved then
        T.textIn(x, buttons, right, buttons+px(56), "Apply changes to save these bindings.", C.accent, 0.5)
        return
      end
    end
    local item = row.choices[choices.selected]
    T.font(19)
    T.textIn(x, buttons-px(42), right, buttons, item.hint, C.dim)
    T.unfont()
    if button("##stage", item.action, x+left+gap, buttons, w-left-gap, true, conflict and not item.owns) then
      action("stage", choices.selected)
    end
  else
    T.textIn(x, top, right, buttons, "Unlock the hotbar to change the button.", C.dim, 0.5)
  end
  if button("##keep", keep, x, buttons, left) then action("stage", 0) end
end

ui.window(TITLE, function()
  if not W.shown(WINDOW) or not API.settings.KeyDiagnostics(view) then
    if revision then revision, message, view, row = nil, nil, {}, nil end
    return
  end
  refresh()
  if W.begin(TITLE, window) then
    local x, y, right, bottom, w = W.area()
    if capturing then capture(x, y, right, bottom, w)
    elseif row then review(x, y, right, bottom, w)
    else T.textIn(x, y, right, bottom-px(80), "No issues to review", C.accent, 0.5) end
    local gap, bw = px(14), (w-2*px(14))/3
    local by = bottom-px(56)
    if button("##rescan", "Rescan", x, by, bw, false, capturing or view.pending > 0) then
      message = API.settings.KeyDiagnosticAction("rescan")
    end
    if button("##revert", "Revert", x+bw+gap, by, bw, false, capturing or view.pending == 0) then
      message = API.settings.KeyDiagnosticAction("revert")
    end
    if button("##apply", "Apply changes", right-bw, by, bw, true, capturing or view.pending == 0) then
      message = API.settings.KeyDiagnosticAction("apply")
    end
    if message then
      T.rect(x, y+px(102), right, y+px(139), C.window, 1)
      T.textIn(x, y+px(102), right, y+px(139), message, C.accent, 0.5)
    end
  end
  if W.finish() then
    if capturing then action("cancelCapture", view.captureChoice) else API.windows.Show(WINDOW, false) end
  end
end)
