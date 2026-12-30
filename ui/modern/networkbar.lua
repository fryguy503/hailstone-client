-- The stock NETSTAT action opens a small HUD strip. A visible strip samples the shared client telemetry view,
-- while the frame supplies position, scale, opacity and its right-click menu.
local API = hs.UI
local hud = dofile("lib/hud.lua")
local T = hud.T
local C = T.color
local WINDOW, TITLE = "NetworkBarWindow", "Network Bar"
local STYLE_KEY, METRICS_KEY = "hud.networkBar.style", "hud.networkBar.metrics"
local PRESETS = {
  { id = "compact", name = "Compact", mask = 5 },
  { id = "signal", name = "Signal", mask = 3 },
  { id = "history", name = "History", mask = 5 },
}
local METRICS = {
  { name = "Ping", mask = 1, format = "%d ms", width = 47, maximum = 300 },
  { name = "Incoming packet loss", mask = 2, format = "%.1f%% loss", width = 57 },
  { name = "FPS", mask = 4, format = "%d FPS", width = 49, maximum = 240 },
  { name = "Jitter", mask = 8, format = "%d ms jit", width = 64 },
  { name = "Frame time", mask = 16, format = "%.1f ms fr", width = 67, maximum = 80 },
}
-- Use one warning in place of the stale network readings, keeping the player's local frame metrics.
for i, metric in ipairs(METRICS) do metric.index = i end
local WARNING = { name = "Zone server", index = 6, mask = 31, width = 90 }
local STALLED = { WARNING, METRICS[3], METRICS[5] }
local readings, timeoutLeft = METRICS, nil
local SAMPLE_INTERVAL, HISTORY_INTERVAL, HISTORY_SECONDS = 0.5, 1, 30
local HISTORY_CAPACITY = HISTORY_SECONDS // HISTORY_INTERVAL + 1
local TRACE_WIDTH = 20
local values, display, alerts = {}, {}, {}
local history = {}
for i = 1, HISTORY_CAPACITY do history[i] = {} end
local traceCount, traceHead, nextTrace = 0, 0, 0
local nextSample, epoch, lastRevision, pendingPing = nil, nil, nil, nil
local preset, mask
local columns, measured = {}, {}
local width, height, textHeight, layoutScale, fontRevision, layoutPreset, layoutMask, textChanged
local stats = API.network and API.network.Stats
local silence = API.network and API.network.SilenceMs

local function refreshSettings()
  local style = T.Setting(STYLE_KEY)
  local selected = style == "signal" and PRESETS[2] or (style == "history" and PRESETS[3] or PRESETS[1])
  local selectedMask = math.tointeger(tonumber(T.Setting(METRICS_KEY)) or 0) or 0
  if selectedMask < 1 or selectedMask > 31 then selectedMask = selected.mask end
  preset, mask = selected, selectedMask
end

local function clearHistory()
  traceHead, traceCount, nextTrace, lastRevision, pendingPing = 0, 0, 0, nil, nil
end

local function reset()
  nextSample, epoch = nil, nil
  clearHistory()
end

local function updateMetric(index, value, alert)
  alerts[index] = alert
  if values[index] == value and display[index] ~= nil then return end
  values[index] = value
  display[index] = value and string.format(METRICS[index].format, value) or "—"
  textChanged = true
end

local function updateWarning()
  local idle, limit
  if silence then idle, limit = silence() end
  -- A stock zone can wait nine seconds between keepalives. Only the session decides when the link ends.
  local seconds = idle and idle >= 10000 and idle // 1000 or nil
  local left = seconds and seconds >= 60 and limit > 0 and math.max(0, math.ceil((limit - idle) / 1000)) or nil
  if seconds == values[WARNING.index] and left == timeoutLeft then return end
  values[WARNING.index], timeoutLeft = seconds, left
  readings = seconds and STALLED or METRICS
  display[WARNING.index] = left and string.format("No reply %ds · timeout in %ds", seconds, left)
      or (seconds and string.format("No reply %ds", seconds))
  textChanged = true
end

local function update(now)
  if nextSample and now < nextSample then return end
  nextSample = now + SAMPLE_INTERVAL
  local ping, loss, jitter, fps, frame, serial, revision
  if stats then ping, loss, jitter, fps, frame, serial, revision = stats() end
  updateWarning()
  if readings == STALLED then ping, loss, jitter, pendingPing = nil, nil, nil, nil end
  if serial ~= epoch or (nextTrace > 0 and now - nextTrace > HISTORY_INTERVAL) then clearHistory() end
  epoch = serial
  if revision ~= lastRevision then pendingPing, lastRevision = ping, revision end
  if now >= nextTrace then
    traceHead = traceHead % HISTORY_CAPACITY + 1
    traceCount = math.min(traceCount + 1, HISTORY_CAPACITY)
    local entry = history[traceHead]
    entry.at, entry[1], entry[3], entry[5] = now, pendingPing, fps, frame
    pendingPing, nextTrace = nil, now + HISTORY_INTERVAL
  end
  updateMetric(1, ping and math.min(9999, math.floor(ping + 0.5)), ping and ping >= 150)
  updateMetric(2, loss and math.floor(loss * 10 + 0.5) / 10, loss and loss >= 1)
  updateMetric(3, fps and math.min(9999, math.floor(fps + 0.5)), fps and fps < 45)
  updateMetric(4, jitter and math.min(999, math.floor(jitter + 0.5)), jitter and jitter >= 25)
  updateMetric(5, frame and math.min(999.9, math.floor(frame * 10 + 0.5) / 10), frame and frame >= 25)
end

local function layout(s, io)
  local fontChanged = s ~= layoutScale or io.fontRevision ~= fontRevision
  if not fontChanged and not textChanged and preset == layoutPreset and mask == layoutMask then return end
  width = (preset.id == "signal" and 20 or 14) + 3
  ui.PushFont(T.font.tiny, 12 * s / (io.uiScale or 1))
  if fontChanged then
    local _, h = ui.CalcTextSize("0")
    textHeight = h
    height = math.max(20, textHeight / s + 6)
    for i = 1, WARNING.index do measured[i] = nil end
  end
  for _, metric in ipairs(readings) do
    local i = metric.index
    if mask & metric.mask ~= 0 then
      local label = display[i]
      if measured[i] ~= label then
        measured[i] = label
        local textWidth = ui.CalcTextSize(label)
        columns[i] = math.max(metric.width, textWidth / s + 6)
      end
      width = width + columns[i]
      if preset.id == "history" and metric.maximum then width = width + TRACE_WIDTH end
    end
  end
  ui.PopFont()
  layoutScale, fontRevision, layoutPreset, layoutMask, textChanged = s, io.fontRevision, preset, mask, false
end

local function menu()
  if ui.BeginMenu("Layout") then
    for _, candidate in ipairs(PRESETS) do
      if ui.MenuItem(candidate.name, candidate == preset) and candidate ~= preset then
        ui.SetSetting(STYLE_KEY, candidate.id)
        ui.SetSetting(METRICS_KEY, "")
      end
    end
    ui.EndMenu()
  end
  if ui.BeginMenu("Metrics") then
    for _, metric in ipairs(METRICS) do
      local on = mask & metric.mask ~= 0
      if ui.MenuItem(metric.name, on, not on or mask ~= metric.mask) then
        ui.SetSetting(METRICS_KEY, mask ~ metric.mask)
      end
    end
    if ui.MenuItem("Restore layout defaults", false, mask ~= preset.mask) then ui.SetSetting(METRICS_KEY, "") end
    ui.EndMenu()
  end
end

local function drawHistory(index, now, x, y, s)
  local c = alerts[index] and C.gold or C.accent
  local maximum = METRICS[index].maximum
  local lastX, lastY
  for n = 0, traceCount - 1 do
    local point = history[(traceHead - n - 1) % HISTORY_CAPACITY + 1]
    local elapsed = now - point.at
    if elapsed > HISTORY_SECONDS then break end
    if point[index] ~= nil then
      local px = x + (1 - elapsed / HISTORY_SECONDS) * (TRACE_WIDTH - 4) * s
      local py = y + (1 - math.min(point[index] / maximum, 1)) * 10 * s
      if lastX then ui.DrawLine(px, py, lastX, lastY, c[1], c[2], c[3], 1)
      else ui.DrawCircleFilled(px, py, math.max(0.8, s), c[1], c[2], c[3], 1) end
      lastX, lastY = px, py
    end
  end
end

local now
local function body(x, y, w, h, s)
  local silent = values[WARNING.index]
  local networkAlert = silent or alerts[1] or alerts[2] or alerts[4]
  local hasNetwork = silent or values[1] ~= nil or values[2] ~= nil or values[4] ~= nil
  local connection = hasNetwork and (networkAlert and C.gold or C.pet) or C.faint
  if silent and silent >= 30 then connection = C.bad end
  local midY = y + h / 2
  local at = x + 14 * s
  if preset.id == "signal" then
    for i = 1, 3 do
      local c = (not hasNetwork or (networkAlert and i > 1)) and C.faint or connection
      local barX = x + (3 + 4 * i) * s
      ui.DrawRectFilled(barX, midY + (2 - 2 * i) * s, barX + 2 * s, midY + 4 * s, c[1], c[2], c[3], 1)
    end
    at = x + 20 * s
  else
    ui.DrawCircleFilled(x + 8 * s, midY, math.max(1.5, 2 * s), connection[1], connection[2], connection[3], 1)
  end
  local textY = math.floor(midY - textHeight / 2 + 0.5)
  local shadow = C.textShadow
  local separated = false
  ui.PushFont(T.font.tiny)
  for _, metric in ipairs(readings) do
    local i = metric.index
    if mask & metric.mask ~= 0 then
      if separated then
        local c = C.separator
        ui.DrawLine(at, midY - 4 * s, at, midY + 4 * s, c[1], c[2], c[3], c[4])
      end
      local text = display[i]
      local c = alerts[i] and C.gold or (values[i] ~= nil and C.text or C.muted)
      if metric == WARNING then c = connection end
      local textX = math.floor(at + 3 * s + 0.5)
      ui.DrawText(textX + 1, textY + 1, shadow[1], shadow[2], shadow[3], shadow[4], text, textHeight)
      ui.DrawText(textX, textY, c[1], c[2], c[3], c[4], text, textHeight)
      at = at + columns[i] * s
      if preset.id == "history" and metric.maximum then
        drawHistory(i, now, at - 2 * s, midY - 5 * s, s)
        at = at + TRACE_WIDTH * s
      end
      separated = true
    end
  end
  ui.PopFont()
  if ui.IsMouseHoveringRect(x, y, x + w, y + h) and ui.IsWindowHovered() and ui.BeginTooltip() then
    for _, metric in ipairs(readings) do
      local i = metric.index
      if mask & metric.mask ~= 0 then
        ui.Text(metric.name)
        ui.SameLine()
        ui.Text(values[i] ~= nil and display[i] or "Unavailable")
      end
    end
    if preset.id == "history" then ui.TextDisabled("Traces show the last 30 seconds") end
    ui.TextDisabled("Right-click to configure")
    ui.EndTooltip()
  end
end

local OPTS
OPTS = {
  frameFade = dofile("lib/idle_fade.lua").frame(WINDOW),
  size = function(s)
    refreshSettings()
    now = ui.GetTime()
    -- Only entering or leaving "No reply" changes the row set. Samples and countdown ticks leave it alone.
    local previous = readings
    update(now)
    OPTS.fadeChanged = readings ~= previous
    layout(s, ui.GetIO())
    return width, height
  end,
  place = function(_, _, _, _, s) return 12 * s, 34 * s end,
  panelOpts = { radius = 5 },
  allowSmall = true,
  frameMenu = true,
  menu = menu,
  showOverride = function(shown)
    if not shown and nextSample then reset() end
    return shown
  end,
}

ui.window(WINDOW, function()
  if not API.session.InGame() then
    if nextSample then reset() end
    return
  end
  hud.Window(WINDOW, TITLE, OPTS, body)
end)
