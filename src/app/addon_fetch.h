#pragma once

// Fetches several things at once for the add-on manager (app/addon_manager.h): the store's manifests and the
// manifests of the installed add-ons. Not core/worker_pool.h: that is the frame's pool, and waiting on the network
// would block it.

#include <cstddef>
#include <functional>

namespace hailstone::app {

// The most fetches that run at the same time, the caller included.
inline constexpr std::size_t kAddonFetchesAtOnce = 6;

// Calls `fetch(i)` once for each i from 0 up to `count - 1`, on at most kAddonFetchesAtOnce threads including the
// caller, and returns when all are done. Threads take the next index from an atomic. A std::thread that cannot
// start (std::system_error) is not an error: the others and the caller do the work. An exception thrown by `fetch`
// is caught so the process does not terminate; the rest still run, and the first exception is rethrown on the
// caller. In the browser build (__EMSCRIPTEN__) all runs on the caller: its thread pool is fixed in size.
void fetch_side_by_side(std::size_t count, const std::function<void(std::size_t)>& fetch);

} // namespace hailstone::app
