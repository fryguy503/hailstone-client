-- Character select: the account's characters in this UI's look (hs.CharacterSelect, app/lua_ui_pregame.cpp; the
-- client's screen, as ui/dev_screens.cpp character_select_screen draws it, not CCharacterListWnd). With the 3D scene
-- up the picked character's model stands in the middle of the screen, so the card sits at the left; without it the
-- card is centred. Each character is a row (name, level and class, race, zone); a click picks it (the scene shows
-- that model), a double click or Enter World enters the world. Create Character, Delete (asked first), Return Home
-- (asked first; only when the server allows it) and Back (the login screen: the client logs out) are under the list.
--
-- The keyboard is the client's key binds' here (app/client_app_input.cpp screen_keys: Enter World, next and
-- previous character, quit), so the card does not take Enter or the arrows itself: a second Enter World would go.
local API = hs.UI
local P = dofile("lib/pregame.lua")
local T = P.T
local C = T.color
local asked

local function drawCharacterDetails(c, x, y, right)
  local ids = c.classes
  if not ids or #ids == 0 or not API.character.ClassName then
    c.line = c.line or string.format("Level %d %s  \194\183  %s", c.level, c.classShort, c.raceName)
    T.Text(x, y, c.line, C.muted, T.font.small)
    return
  end
  if not c.classParts then
    c.levelText, c.raceText = "Level " .. c.level .. " ", "  \194\183  " .. c.raceName
    c.classParts = {}
    for i, id in ipairs(ids) do c.classParts[i] = API.character.ClassName(id, true) end
  end
  local _, height = T.TextSize("Ag", T.font.small)
  ui.PushClipRect(x, y, right, y + height + 2, true)
  x = x + T.Text(x, y, c.levelText, C.muted, T.font.small)
  for i, id in ipairs(ids) do
    if i > 1 then x = x + T.Text(x, y, "/", C.muted, T.font.small) end
    x = x + T.Text(x, y, c.classParts[i], T.ClassColor(id) or C.muted, T.font.small)
  end
  T.Text(x, y, c.raceText, C.muted, T.font.small)
  ui.PopClipRect()
end

local lastSelection, lastHeight
local function card(view, s, bh, maxHeight)
  local title = view.world ~= "" and view.world or "Characters"
  P.Title(title, view.server ~= "" and view.server or nil, s)
  local picked = view.characters[view.selected]
  local canCreate = view.canCreate ~= false
  local _, lh = ui.CalcTextSize("Ag")
  ui.BeginDisabled(view.busy)
  if #view.characters == 0 then
    ui.Dummy(0, 10 * s)
    P.Muted("No characters on this account yet.")
    if canCreate then P.Faint("Create one to start playing on " .. title .. ".") end
    ui.Dummy(0, 10 * s)
    if P.Primary("Create Character", -1, bh * 1.2, not view.busy and canCreate) then API.pregame.CharacterSelectDo("create") end
  else
    local rowH = lh * 2 + 12 * s
    local shown = math.min(#view.characters, view.scene and 8 or 10)
    -- Keep Enter, Create/Delete, Home, status and Back below the list. Measure from the cursor so
    -- title, subtitle and font changes all count, including the first frame of an auto-sized card.
    local _, top = ui.GetCursorPos()
    local footer = bh * 1.2 + 3 * (lh + 10 * s) + lh + 80 * s
    local listH = math.max(lh, math.min(shown * (rowH + 3 * s), maxHeight - top - footer))
    ui.PushStyleVar(ui.StyleVar.ItemSpacing, 8 * s, 3 * s)
    ui.BeginChild("##characters", 0, listH, false)
    for i, c in ipairs(view.characters) do
      ui.PushID(i)
      local clicked, double, x0, y0, x1 = P.Row("##char", view.selected == i, rowH, s)
      if view.selected == i and (i ~= lastSelection or listH ~= lastHeight) then ui.SetScrollHereY(0.5) end
      if clicked and view.selected ~= i then API.pregame.CharacterSelectDo("select", i) end
      if double then API.pregame.CharacterSelectDo("enter", i) end
      if ui.IsItemHovered() and c.className ~= "" then
        ui.SetTooltip(string.format("%s\nLevel %d %s %s", c.name, c.level, c.raceName, c.className))
      end
      local tx = x0 + 12 * s
      T.Text(tx, y0 + 5 * s, c.name, C.text)
      local detailsY, right = y0 + 6 * s + lh, x1 - 10 * s
      if c.zone ~= "" then
        local zone = T.Fit(c.zone, (x1 - x0) * 0.45, T.font.small)
        right = right - T.Text(right, detailsY, zone, C.faint, T.font.small, "right") - 6 * s
      end
      drawCharacterDetails(c, tx, detailsY, right)
      ui.PopID()
    end
    ui.EndChild()
    lastSelection, lastHeight = view.selected, listH
    ui.PopStyleVar()
    ui.Dummy(0, 2 * s)
    if P.Primary(picked and ("Enter World as " .. picked.name) or "Enter World", -1, bh * 1.2, picked ~= nil) then
      API.pregame.CharacterSelectDo("enter")
    end
    local half = (ui.GetContentRegionAvail() - 8 * s) / 2
    ui.BeginDisabled(not canCreate)
    if ui.Button("Create Character", half, 0) then API.pregame.CharacterSelectDo("create") end
    ui.EndDisabled()
    ui.SameLine()
    if P.Danger("Delete", half, 0, picked ~= nil) then
      asked = view.revision
      ui.OpenPopup("##deletecharacter")
    end
    -- Return Home: only when the server lets this character go home (asked first)
    ui.BeginDisabled(not (picked and picked.canGoHome))
    if ui.Button("Return Home", -1, 0) then
      asked = view.revision
      ui.OpenPopup("##returnhome")
    end
    ui.EndDisabled()
    P.Tip("Enter the world in the character's home city")
  end
  ui.EndDisabled()

  ui.Separator()
  local status = view.status
  if not canCreate and status.text == "" then status = { text = "Character slots full." } end
  ui.BeginChild("##rosterStatus", 0, lh + 2 * s, false)
  P.Status(status, view.busy, s)
  ui.EndChild()
  if ui.Button("Back") then API.pregame.CharacterSelectDo("back") end
  P.Tip("Log out, back to the login screen")

  local valid = picked ~= nil and asked == view.revision
  if P.Confirm("##deletecharacter", valid and string.format("Delete %s permanently?", picked.name),
      "The server removes the character; this cannot be undone.", "Delete", s, valid) then
    API.pregame.CharacterSelectDo("delete", asked)
  end
  if P.Confirm("##returnhome", valid and picked.homeQuestion, nil, "Return Home", s, valid and picked.canGoHome) then
    API.pregame.CharacterSelectDo("home", asked)
  end
end

local held = nil -- the view drawn last frame: hs.CharacterSelect gives true while it still holds (its revision)

ui.window("Character Select", function()
  local view = API.pregame.CharacterSelect(held and held.revision)
  if view == true then view = held else held = view end
  if not view then lastSelection = nil return end
  local s = P.Scale()
  local io = ui.GetIO()
  local _, lh = ui.CalcTextSize("Ag")
  local bh = lh + 14 * s
  local w = math.min((view.scene and 360 or 460) * s, io.width - 32 * s)
  local maxHeight = io.height - 32 * s
  local _, h = P.Size("charselect", w, 460 * s)
  local x = view.scene and 16 * s or (io.width - w) / 2
  local failure
  if P.Begin("charselect", x, math.max(16 * s, (io.height - h) / 2), w, s, maxHeight) then
    local ok, err = pcall(card, view, s, bh, maxHeight)
    if not ok then failure = err end
  end
  P.End()
  if failure then error(failure, 0) end
end)
