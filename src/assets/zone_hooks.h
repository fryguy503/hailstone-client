#pragma once

// Work an extension (core/extensions.h, docs/extensions.md) does on every zone that load_zone returns, after the
// environment emitters and the model overrides: adding objects of its own to Zone::draw_objects and placements,
// say. Not the original's. A hook runs on the thread that loads the zone, and zones load in the background (the
// zone view, a neighbour loaded ahead), so it must be safe to call from several threads at once.

#include <cstddef>

namespace hailstone::assets {

struct Zone;

using ZoneHook = void (*)(Zone& zone);

// Adds `hook` for every later load; false when it is null or 8 are registered.
bool register_zone_hook(ZoneHook hook);
std::size_t zone_hook_count();
// For tests that add one of their own: drops those after the first `count` (no zone may load meanwhile).
void truncate_zone_hooks_for_tests(std::size_t count);

// Runs each registered hook in order; one that throws is logged and the rest still run. How many returned normally.
std::size_t run_zone_hooks(Zone& zone);

} // namespace hailstone::assets
