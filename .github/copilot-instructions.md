# Hailstone repository instructions

Open and read [AGENTS.md](../AGENTS.md) and the
[agent briefing](../docs/agents/README.md) before changing or reviewing this
repository. Use the briefing to load the task-specific source and validation
guides. Apply the same rules when reviewing a pull request or preparing a
handoff.

Before designing, editing or reviewing a Lua window or its native draw or
bridge path, read [Lua UI performance](../docs/dev-ui.md#lua-ui-performance).
Back new built-in Lua windows with C++ views through `hs.UI` and keep Lua
focused on layout, styling and input. Aim for zero avoidable allocations on
steady-state frames in Lua and C++. Verify allocation and frame-time evidence
when reviewing a new window or a changed per-frame path.
