// Compiled with HAILSTONE_TRACY=ON only (CMakeLists.txt).
#include "render/pass_counters.h"

#include <algorithm>
#include <span>
#include <string>
#include <utility>

#include "core/frame_sections.h"
#include "core/log.h"
#include "core/profile.h"
#include "render/vk_context.h"

namespace hailstone::render {

namespace {

// volk's functions, and who stands in for them. One device at a time has counters.
PassCounters* g_counters = nullptr;
PFN_vkCmdBeginRendering g_begin_rendering = nullptr;
PFN_vkCmdEndRendering g_end_rendering = nullptr;

} // namespace

void PassCounters::create(VkDevice device) {
    static_assert(kSlots == VkContext::kFramesInFlight);
    if (g_counters) return;
    VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    info.queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS;
    info.queryCount = kSlots * kMostQueries;
    // In the order of PassQueryResult.
    info.pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_PRIMITIVES_BIT |
                              VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT;
    if (vkCreateQueryPool(device, &info, nullptr, &pool_) != VK_SUCCESS) {
        pool_ = VK_NULL_HANDLE;
        log::warn("Profiler: no pixels a pass, the queries could not be made");
        return;
    }
    device_ = device;
    g_counters = this;
    g_begin_rendering = vkCmdBeginRendering;
    g_end_rendering = vkCmdEndRendering;
    vkCmdBeginRendering = begin_rendering;
    vkCmdEndRendering = end_rendering;
}

void PassCounters::destroy() {
    if (!pool_) return;
    // Another device's functions may have been loaded over them since.
    if (vkCmdBeginRendering == begin_rendering) vkCmdBeginRendering = g_begin_rendering;
    if (vkCmdEndRendering == end_rendering) vkCmdEndRendering = g_end_rendering;
    g_counters = nullptr;
    vkDestroyQueryPool(device_, pool_, nullptr);
    pool_ = VK_NULL_HANDLE;
    cmd_ = VK_NULL_HANDLE;
}

void PassCounters::begin_rendering(VkCommandBuffer cmd, const VkRenderingInfo* info) {
    g_begin_rendering(cmd, info);
    // A rendering of secondary buffers may hold nothing but their execution: their parts are counted.
    if (g_counters && !(info->flags & VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT)) g_counters->open(cmd);
}

void PassCounters::end_rendering(VkCommandBuffer cmd) {
    if (g_counters) g_counters->close(cmd);
    g_end_rendering(cmd);
}

int PassCounters::take(const char* name) {
    Slot& slot = slots_[slot_];
    const std::uint32_t query = slot.used.fetch_add(1, std::memory_order_relaxed);
    if (query >= kMostQueries) return -1;
    slot.names[query] = name;
    return static_cast<int>(query);
}

void PassCounters::open(VkCommandBuffer cmd) {
    if (!cmd || cmd != cmd_) return;
    open_ = take(nullptr);
    if (open_ < 0) return;
    unnamed_.push_back(open_);
    vkCmdBeginQuery(cmd, pool_, slot_ * kMostQueries + static_cast<std::uint32_t>(open_), 0);
}

void PassCounters::close(VkCommandBuffer cmd) {
    if (!cmd || cmd != cmd_ || open_ < 0) return;
    vkCmdEndQuery(cmd, pool_, slot_ * kMostQueries + static_cast<std::uint32_t>(open_));
    open_ = -1;
}

void PassCounters::begin_frame(VkCommandBuffer cmd, std::uint32_t slot) {
    cmd_ = VK_NULL_HANDLE; // an abandoned frame's
    open_ = -1;
    unnamed_.clear();
    if (!pool_ || slot >= kSlots) return;
    read(slot);
    if (!core::profile::connected()) return;
    slots_[slot].used = 0;
    slot_ = slot;
    vkCmdResetQueryPool(cmd, pool_, slot * kMostQueries, kMostQueries);
    cmd_ = cmd;
}

void PassCounters::mark(VkCommandBuffer cmd, const char* name) {
    if (!cmd || cmd != cmd_) return;
    const bool inside = open_ >= 0;
    if (inside) close(cmd);
    for (const int query : unnamed_) slots_[slot_].names[static_cast<std::size_t>(query)] = name;
    unnamed_.clear();
    if (inside) open(cmd);
}

void PassCounters::end_frame(VkCommandBuffer cmd) {
    if (!cmd || cmd != cmd_) return;
    mark(cmd, "rest");
    slots_[slot_].ended = true;
    cmd_ = VK_NULL_HANDLE;
}

int PassCounters::begin_part(VkCommandBuffer secondary, const char* name) {
    if (!name || !cmd_) return -1;
    const int query = take(name);
    if (query >= 0) vkCmdBeginQuery(secondary, pool_, slot_ * kMostQueries + static_cast<std::uint32_t>(query), 0);
    return query;
}

void PassCounters::end_part(VkCommandBuffer secondary, int query) const {
    if (query >= 0) vkCmdEndQuery(secondary, pool_, slot_ * kMostQueries + static_cast<std::uint32_t>(query));
}

void PassCounters::read(std::uint32_t slot) {
    Slot& done = slots_[slot];
    if (!done.ended) return;
    done.ended = false;
    const std::uint32_t taken = done.used, used = std::min(taken, kMostQueries);
    if (taken > kMostQueries) {
        static bool warned = false;
        if (!std::exchange(warned, true))
            log::warn("Profiler: {} renderings in a frame, the pixels of the last {} are missing", taken, taken - used);
    }
    if (used == 0) return;
    std::array<PassQueryResult, kMostQueries> results{};
    // VK_NOT_READY: one of them was never executed (its part of the frame was dropped); the others are there.
    const VkResult got = vkGetQueryPoolResults(device_, pool_, slot * kMostQueries, used, used * sizeof(results[0]),
                                               results.data(), sizeof(results[0]),
                                               VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
    if (got != VK_SUCCESS && got != VK_NOT_READY) return;
    sum_pass_counts(std::span(done.names).first(used), std::span(results).first(used), counts_);
    for (const PassCount& pass : counts_)
        if (std::ranges::find(plots_, pass.name, &Plot::pass) == plots_.end())
            plots_.push_back({pass.name, core::frame_sections::intern("triangles: " + std::string(pass.name)),
                              core::frame_sections::intern("pixels: " + std::string(pass.name))});
    // A pass that did not run goes to 0, once: a plot keeps its last value otherwise.
    for (Plot& plot : plots_) {
        const auto pass = std::ranges::find(counts_, plot.pass, &PassCount::name);
        const PassCount now = pass == counts_.end() ? PassCount{plot.pass} : *pass;
        const bool zero = now.triangles == 0 && now.pixels == 0;
        if (zero && plot.zero) continue;
        plot.zero = zero;
        core::profile::plot(plot.triangles, static_cast<float>(now.triangles));
        core::profile::plot(plot.pixels, static_cast<float>(now.pixels));
    }
}

} // namespace hailstone::render
