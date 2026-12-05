-- shared(key, build): build() once a frame for every window that asks for `key`, its value shared (ui.FrameShared).
-- A cached HUD keeps a window given the value only while what build read is unchanged: the reads are carried with
-- the value to every window it is given to (docs/dev-ui.md "Writing a window a cached HUD can keep"). A cache filled
-- by hand from ui.MemoFrame records the reads for the window that built it alone.
-- Where the ui table has no FrameShared (a test's), the same cache by ui.MemoFrame, without the reads carried: one
-- for every import, as the client's.
local found, native = pcall(function() return ui.FrameShared end) -- (a test's strict ui raises)
if found and type(native) == "function" then return native end
FRAME_SHARED_FALLBACK = FRAME_SHARED_FALLBACK or setmetatable({}, { __mode = "k" })
local cache = FRAME_SHARED_FALLBACK
return function(key, build)
  local frame, hit = ui.MemoFrame(), cache[key]
  if hit and hit.frame == frame then return hit.value end
  local value = build()
  if hit then hit.frame, hit.value = frame, value else cache[key] = { frame = frame, value = value } end
  return value
end
