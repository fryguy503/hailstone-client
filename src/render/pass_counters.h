#pragma once

// How many triangles and pixels each GPU pass draws, for a profiler's timeline (docs/dev-ui.md "A Tracy build"), while
// a viewer is connected. Only a build configured with HAILSTONE_TRACY=ON has it; in every other one it is empty.
//
// Vulkan ends a query in the rendering it began in, and in the command buffer. So each rendering of the frame's
// command buffer has its own, a mark inside one (VkContext::gpu_mark) ends one and begins the next, and each job of a
// worker's secondary buffer (render/scene_recorder.h) has its own too. A pass is the sum of its queries. For the
// renderings' begin and end it stands in for volk's two functions.

#include <volk.h>

#include <cstdint>

#ifdef HAILSTONE_TRACY
#include <array>
#include <atomic>
#include <vector>

#include "render/pass_counts.h"
#endif

namespace hailstone::render {

#ifdef HAILSTONE_TRACY

class PassCounters {
public:
    PassCounters() = default;
    ~PassCounters() { destroy(); }
    PassCounters(const PassCounters&) = delete;
    PassCounters& operator=(const PassCounters&) = delete;

    // The device was made with pipelineStatisticsQuery, and its functions are loaded (volkLoadDevice).
    void create(VkDevice device);
    void destroy(); // the device is idle

    // The frame of `slot` begins in `cmd`, outside a rendering. The slot's last frame is done: its counts go to the
    // profiler first. Without a viewer nothing is counted.
    void begin_frame(VkCommandBuffer cmd, std::uint32_t slot);
    // What `cmd` drew since the last mark is the pass `name`.
    void mark(VkCommandBuffer cmd, const char* name);
    // The frame's commands end; what no mark named is "rest".
    void end_frame(VkCommandBuffer cmd);

    // A part of a secondary buffer that is executed inside a rendering, from any thread. begin returns what end
    // takes. A part without a name is not counted.
    int begin_part(VkCommandBuffer secondary, const char* name);
    void end_part(VkCommandBuffer secondary, int query) const;

private:
    static constexpr std::uint32_t kSlots = 2;        // VkContext::kFramesInFlight
    static constexpr std::uint32_t kMostQueries = 512; // a frame's; what comes after them is not counted

    struct Slot {
        std::array<const char*, kMostQueries> names{};
        std::atomic<std::uint32_t> used{0};
        bool ended = false; // its commands are whole: its queries were reset, and are written once it is done
    };

    static void VKAPI_CALL begin_rendering(VkCommandBuffer cmd, const VkRenderingInfo* info);
    static void VKAPI_CALL end_rendering(VkCommandBuffer cmd);

    int take(const char* name);
    void open(VkCommandBuffer cmd);
    void close(VkCommandBuffer cmd);
    void read(std::uint32_t slot);

    VkDevice device_ = VK_NULL_HANDLE;
    VkQueryPool pool_ = VK_NULL_HANDLE;
    std::atomic<VkCommandBuffer> cmd_{VK_NULL_HANDLE}; // the frame that is counted, null: none
    std::uint32_t slot_ = 0;
    std::array<Slot, kSlots> slots_;
    int open_ = -1;            // the query running in cmd_
    std::vector<int> unnamed_; // cmd_'s queries since the last mark
    std::vector<PassCount> counts_;
    struct Plot {
        const char* pass;
        const char* triangles;
        const char* pixels;
        bool zero = true; // its last point is 0
    };
    std::vector<Plot> plots_;
};

#else

class PassCounters {
public:
    void create(VkDevice) {}
    void destroy() {}
    void begin_frame(VkCommandBuffer, std::uint32_t) {}
    void mark(VkCommandBuffer, const char*) {}
    void end_frame(VkCommandBuffer) {}
    int begin_part(VkCommandBuffer, const char*) { return -1; }
    void end_part(VkCommandBuffer, int) const {}
};

#endif

} // namespace hailstone::render
