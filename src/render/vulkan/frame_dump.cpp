#include "render/vulkan/frame_dump.h"

#include <format>
#include <utility>

#include "core/file_writer.h"
#include "core/log.h"
#include "core/profile.h"

namespace hailstone::render {

std::string draw_counts_line(std::string_view label, const DrawCounts& c) {
    if (!c.written) return std::format("counts {}: none (the GPU did not run it)", label);
    return std::format("counts {}: vertices {} triangles {} vertex shader {} clipping in {} out {} pixels {}", label,
                       c.vertices, c.triangles, c.vertex_runs, c.clip_in, c.clip_out, c.pixels);
}

void VulkanFrameDump::create(VkDevice device, bool counts) {
    device_ = device;
    // Two queries of one kind may not run at once, and a profiler's build has PassCounters' round every draw.
    counts_ = counts && !core::profile::kEnabled;
}

void VulkanFrameDump::destroy() {
    if (state_ != State::Idle) finish(state_ == State::Waiting);
    if (pool_) vkDestroyQueryPool(device_, pool_, nullptr);
    pool_ = VK_NULL_HANDLE;
    device_ = VK_NULL_HANDLE;
    counts_ = false;
}

void VulkanFrameDump::request(std::filesystem::path folder, std::vector<std::string> header) {
    asked_ = std::move(folder);
    asked_header_ = std::move(header);
}

void VulkanFrameDump::begin_frame(VkCommandBuffer cmd, std::uint32_t slot) {
    if (state_ == State::Recording) finish(false); // its commands were never submitted
    if (state_ == State::Waiting && slot == slot_) finish(true);
    if (asked_.empty() || state_ != State::Idle) return;
    folder_ = std::exchange(asked_, {});
    text_.clear();
    labels_.clear();
    for (const auto& text : std::exchange(asked_header_, {})) text_ += text + '\n';
    slot_ = slot;
    if (counts_ && !pool_) {
        VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        info.queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS;
        info.queryCount = kMostDraws;
        // In the order of DrawCounts.
        info.pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_VERTICES_BIT |
                                  VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_PRIMITIVES_BIT |
                                  VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT |
                                  VK_QUERY_PIPELINE_STATISTIC_CLIPPING_INVOCATIONS_BIT |
                                  VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT |
                                  VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT;
        if (vkCreateQueryPool(device_, &info, nullptr, &pool_) != VK_SUCCESS) {
            pool_ = VK_NULL_HANDLE;
            counts_ = false;
            log::warn("/debug_framedump: no counts, the queries could not be made");
        }
    }
    if (pool_) vkCmdResetQueryPool(cmd, pool_, 0, kMostDraws);
    else text_ += "no counts: not with this GPU or build\n";
    state_ = State::Recording;
}

void VulkanFrameDump::end_frame() {
    if (state_ == State::Recording) state_ = State::Waiting;
}

void VulkanFrameDump::line(std::string_view text) {
    if (!recording()) return;
    const std::scoped_lock lock(mutex_);
    text_ += text;
    text_ += '\n';
}

int VulkanFrameDump::begin_draw(VkCommandBuffer cmd, std::string label) {
    if (!recording() || !pool_) return -1;
    int query = -1;
    {
        const std::scoped_lock lock(mutex_);
        if (labels_.size() >= kMostDraws) return -1;
        query = static_cast<int>(labels_.size());
        labels_.push_back(std::move(label));
    }
    vkCmdBeginQuery(cmd, pool_, static_cast<std::uint32_t>(query), 0);
    return query;
}

void VulkanFrameDump::end_draw(VkCommandBuffer cmd, int query) const {
    if (query >= 0) vkCmdEndQuery(cmd, pool_, static_cast<std::uint32_t>(query));
}

void VulkanFrameDump::finish(bool drawn) {
    if (!drawn) text_ += "the frame was given up before it was drawn\n";
    static_assert(sizeof(DrawCounts) == 7 * sizeof(std::uint64_t));
    for (std::size_t i = 0; drawn && i < labels_.size(); ++i) {
        DrawCounts counts;
        // VK_NOT_READY: the draw's commands were dropped; `written` stays 0.
        const VkResult got = vkGetQueryPoolResults(device_, pool_, static_cast<std::uint32_t>(i), 1, sizeof(counts),
                                                   &counts, sizeof(counts),
                                                   VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        if (got != VK_SUCCESS) counts = {};
        text_ += draw_counts_line(labels_[i], counts) + '\n';
    }
    core::file_writer().replace(folder_ / "frame.txt", std::exchange(text_, {}));
    labels_.clear();
    folder_.clear();
    state_ = State::Idle;
}

} // namespace hailstone::render
