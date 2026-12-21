#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>

namespace hailstone::plugin {

// One owner, one sample per outermost entry. Nested calls to the same owner are already included.
// Wall time includes synchronous host work and calls to other add-ons, so rows need not sum to frame time.
struct CallbackProfile {
    std::uint64_t calls = 0;
    double total_us = 0, peak_us = 0;
    std::size_t lua_bytes = 0; // filled at read time from the script allocator

    using Clock = std::chrono::steady_clock;
    void begin(Clock::time_point now = Clock::now()) { started = now; }
    void end(Clock::time_point now = Clock::now()) {
        const double us = std::chrono::duration<double, std::micro>(now - started).count();
        ++calls;
        total_us += us;
        if (us > peak_us) peak_us = us;
    }

private:
    Clock::time_point started{};
};

} // namespace hailstone::plugin
