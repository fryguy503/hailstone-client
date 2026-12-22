#pragma once

#include <chrono>
#include <cstdint>
#include <stdexcept>

#include "render/swapchain_size.h"

namespace hailstone::render {

struct ViewRect {
    struct { std::int32_t x = 0, y = 0; } offset;
    Extent extent;
};

// Selected before device creation. Keep these choices through
// renderer recovery even if a restart-only setting has since changed.
struct DeviceOptions {
    bool disable_sharing = false;
    bool ray_light = false;
};

enum class Vsync : std::uint8_t { Off, On, Adaptive };

enum class ScreenshotMode { File, Automatic, Capture };

struct PresentStamp {
    std::uint64_t count = 0;
    std::chrono::steady_clock::time_point at{};
};

struct HeapUse {
    bool device_local = false; // VRAM, else system memory
    std::uint64_t usage = 0, budget = 0; // the process's use of the heap, and how much it may use
    std::uint64_t allocated = 0;         // what the allocator's blocks hold
    std::uint32_t allocations = 0;
};

class DeviceLost : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

} // namespace hailstone::render
