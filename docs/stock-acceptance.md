# Stock client acceptance and soak

Use a disposable profile for each tester on a stock EQEmu RoF2 test server. Leave the asset folders read-only.
Use the same build, data set, graphics settings and route across comparisons. Exercise an ordinary player account
as well as the GM smoke scripts in [CI and local builds](ci.md#live-smoke-tests). Keep accounts, character names
and raw logs out of the results you publish.

## Record each run

Record the build revision, server revision, OS, driver, display mode, resolution, foreground and background caps,
MSAA, UI refresh rate, audio and active add-ons. Keep separate results for Modern with mouse and keyboard and
Gamepad with a physical controller. Record pass, fail or untested per row, what the server observed, and the
smallest repeatable sequence for any discrepancy. Record the same character after relogging when persistence matters.

| Exercise | Evidence to collect in each pack |
| --- | --- |
| Fresh profile and upgrade | Select a stock asset folder, change a setting, relaunch, check server selection and saved UI layout. Keep a copy of the previous installation for the updater test. |
| Login and recovery | Enter a zone, transfer twice, camp to character select and switch characters. Cancel an admission and retry. Confirm the old character's scrollback and new character's settings remain separate. |
| Movement and navigation | Cross a zone line, climb, swim, ride a lift and pass through a narrow doorway. Check map, compass and camera modes. Verify position against a second client. |
| Inventory and loot | Use disposable items. Split a stack, switch cursor items during a confirmation, close a quantity question, loot a second corpse and try Loot All. Check exactly which slots changed on both clients after relogging. |
| Commerce | Buy, sell, cancel and retry a sale, trade and cancel with the second character, then complete a trade. Compare coin and item deltas. Check the normal merchant Buy page for resale. Stock servers have no separate Recover list. |
| Combat and spells | Engage, interrupt, cast, cure one of two debuffs, zone with one active, die and resurrect. Compare cast timing, counters, movement, pet state and health to server state. Record a separate result for directional movement at an obstacle. |
| Friends, groups and raids | Invite, replace an invitation, decline, accept, change leader, join a chat channel and reconnect. Check the inviter, roster and chat tabs in both windows. |
| Physical input | In Gamepad use only the controller from login through camp. Check focus after dialogs, targeting, radial menus, hotbars, on-screen keyboard, disconnect and reconnect. Verify returning to keyboard and mouse in Modern. |
| Logout | Camp to desktop, confirm the server released the character, and verify a clean process exit. Check for unintended file or setting changes. |

Run server-specific housing and add-on features separately on a server that supplies them. Record a device-loss
exercise separately on validation hardware, including the loading stage, recovery result and whether the same
session remained usable. Stop if the system reports driver resets.

## Measure one hour with multiple clients

1. Launch at least two clients with `--soak` and distinct test characters. Keep the normal shared asset cache
   enabled and check that each writes its own log. Use logged timestamps from the same machine. The option
   only records samples. It never drives the characters or requests logout.
2. Start with two quiet minutes in a settled zone, an empty cursor including coins and no open dialogs.
   Repeat in each pack with the window focused. Compare against a busy hub with moving characters, repeated
   appearance changes and spawns entering and leaving view. Keep a second client nearby to check visual state.
3. Stay logged in for at least 60 minutes of overlap. Allow extra time for staggered starts and complete
   intervals. Zone out and back several times. Remain for a full minute on each side of a transfer. Return to
   the same spot and camera at the end. Record zoning delays separately. Camp each client to desktop.
4. Run `python3 tools/soak_report.py --require-zoning first.log second.log` on the two complete local logs.
   The default requires 60 minutes in common. Use `--minutes 2` only for a short rehearsal.
   A missing logout, reversed clock or gap of two minutes or more makes the run incomplete. Use distinct logs from one
   invocation each. Do not combine rotated fragments from different runs.
5. Review per-minute p95, p99, maximum frame time, resident memory, private commit where available and device-local
   allocations. Compare the same scenes at the same caps and focus. Plot or inspect the original `soak:` rows for
   trends. Compare memory measures separately. A sustained rise on repeated identical visits warrants investigation.

The first frame after a load and frames outside settled play are excluded. The label, pack and spawn count are
a snapshot at each interval's end. Visits count entries into settled play. Background and cursor repaint counts
help identify samples affected by pacing or HUD work. A successful report confirms time coverage and logout only.
Check the workload, visual results, server observations and clean exit independently.
