#pragma once

// Slow CPU work on a helper thread while the calling thread keeps the window answering the system: `pump` is called
// once at the start and then after every `every` the work still runs, and the call returns as soon as it is done.

#include <chrono>
#include <functional>

namespace hailstone::platform {

inline constexpr std::chrono::milliseconds kPumpInterval{50};

// Runs `work` on a helper thread, calling `pump` on the calling thread first and every `every` while it runs; when
// `work` throws, the same exception is rethrown here. On the browser build `work` runs on the calling thread alone.
void run_pumping(const std::function<void()>& work, const std::function<void()>& pump,
                 std::chrono::milliseconds every = kPumpInterval);

} // namespace hailstone::platform
