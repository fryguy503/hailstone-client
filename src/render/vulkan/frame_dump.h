#pragma once

// /debug_framedump with Vulkan (docs/dev-ui.md): the next frame's log, for a renderer bug a picture cannot explain. The
// passes in the order they were recorded, what the renderers note of their draws, and for the draws they count what
// the GPU made of them (a pipeline statistics query each). Written once the frame's fence has passed, so nothing waits.

#include <volk.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace hailstone::render {

// A draw's query, in the order Vulkan writes the statistics asked for, then whether they were written.
struct DrawCounts {
    std::uint64_t vertices = 0, triangles = 0; // as the draw asked for them
    std::uint64_t vertex_runs = 0;             // the vertex shader's
    std::uint64_t clip_in = 0, clip_out = 0;   // triangles that reached clipping, and that came out of it
    std::uint64_t pixels = 0;                  // the fragment shader's runs
    std::uint64_t written = 0;
};
// The draw's line in the log.
std::string draw_counts_line(std::string_view label, const DrawCounts& counts);

class VulkanFrameDump {
public:
    VulkanFrameDump() = default;
    VulkanFrameDump(const VulkanFrameDump&) = delete;
    VulkanFrameDump& operator=(const VulkanFrameDump&) = delete;

    // `counts`: the device was made with pipelineStatisticsQuery. Without it the log has no counts.
    void create(VkDevice device, bool counts);
    void destroy(); // the device is idle; a dump not finished is written with what it has

    // The next frame begun goes to `folder`/frame.txt, after `header`. A dump in progress is finished first.
    void request(std::filesystem::path folder, std::vector<std::string> header);

    // The frame of `slot` begins in `cmd`, outside a rendering; the slot's last frame is done.
    void begin_frame(VkCommandBuffer cmd, std::uint32_t slot);
    void end_frame(); // its commands are whole
    // This frame is being dumped. Its recording threads may ask, and call the rest.
    bool recording() const { return state_ == State::Recording; }
    void line(std::string_view text);
    // Counts the draws between the two, in one rendering of one command buffer. begin_draw returns what end_draw
    // takes, -1 where nothing is counted.
    int begin_draw(VkCommandBuffer cmd, std::string label);
    void end_draw(VkCommandBuffer cmd, int query) const;

private:
    enum class State { Idle, Recording, Waiting };
    static constexpr std::uint32_t kMostDraws = 256;

    void finish(bool drawn);

    VkDevice device_ = VK_NULL_HANDLE;
    VkQueryPool pool_ = VK_NULL_HANDLE; // made for the first dump
    bool counts_ = false;
    std::atomic<State> state_{State::Idle};
    std::uint32_t slot_ = 0;
    std::filesystem::path asked_; // empty: none
    std::vector<std::string> asked_header_;
    std::filesystem::path folder_;
    std::mutex mutex_; // text_ and labels_, while recording
    std::string text_;
    std::vector<std::string> labels_; // each query's
};

} // namespace hailstone::render
