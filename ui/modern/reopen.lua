-- Options > Windows > Reopened Windows "Always unrolled" for the pack's game windows whose scripts stop drawing while
-- the game has them closed (the map, the inventory, the bags): forgets the roll-up of each one closed while rolled up,
-- so it opens unrolled (lib/hud.lua hud.ReopenSweep). Draws nothing.
local hud = dofile("lib/hud.lua")

ui.window("Reopened Windows", function() hud.ReopenSweep() end)
