#pragma once

// Reads the zone's depth back as DepthTiles (render/depth_tiles.h): shaders/depth_tiles.comp reduces it into a buffer
// the CPU reads once the frame's fence has passed.

#include <array>
#include <filesystem>

#include "render/depth_tiles.h"
#include "render/gpu.h"
#include "render/vk_context.h"

namespace hailstone::render {

class DepthTilesPass {
public:
    DepthTilesPass(VkContext& vk, const std::filesystem::path& shaders);
    ~DepthTilesPass();
    DepthTilesPass(const DepthTilesPass&) = delete;
    DepthTilesPass& operator=(const DepthTilesPass&) = delete;

    // Records the reduction of `depth` (single-sampled, readable by compute: VkContext::after_zone_depth), drawn with
    // `view_proj`.
    void record(const FrameInfo& frame, VkDescriptorImageInfo depth, const glm::mat4& view_proj);
    enum class Result : std::uint8_t { Waiting, Failed, Taken };
    // The capture of frame `number` (VkContext::frames_begun) into `out`: Waiting until its frame slot has come round,
    // Failed where that frame never ran. Taken: `out` still wants forget and finish.
    Result collect(const FrameInfo& frame, std::uint64_t number, DepthTiles& out);

private:
    explicit DepthTilesPass(VkContext& vk) : vk_(vk) {}

    struct Slot {
        Buffer tiles; // the stamp, then the tiles
        const std::byte* mapped = nullptr;
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkExtent2D extent{};
        glm::mat4 view_proj{1.0f};
        std::uint64_t number = 0;
    };
    VkContext& vk_;
    std::array<Slot, VkContext::kFramesInFlight> slots_{};
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
};

} // namespace hailstone::render
