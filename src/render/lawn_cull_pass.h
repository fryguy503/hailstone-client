#pragma once

// Skipping hidden grass on Vulkan (render/lawn_cull.h): a compute pass between the opaque scene and the grass, in
// VkContext::after_zone_depth, that packs the lawn's squares which can show and writes each draw's indirect command.

#include <array>
#include <cstdint>
#include <filesystem>
#include <span>

#include <glm/glm.hpp>

#include "render/gpu.h"
#include "render/lawn_cull.h"
#include "render/rhi.h"
#include "render/vk_context.h"

namespace hailstone::render {

class LawnCullPass {
public:
    LawnCullPass(VkContext& vk, const std::filesystem::path& shaders);
    ~LawnCullPass();
    LawnCullPass(const LawnCullPass&) = delete;
    LawnCullPass& operator=(const LawnCullPass&) = delete;

    // Tests the lawn draws of `draws` (rhi::FloraDraw; the pictured plants' are left alone), whose instances are in
    // `plants` (a storage buffer of `plant_count`), against `depth`: single-sampled, or each pixel's farthest sample,
    // drawn with `view_proj`. False, with nothing recorded, where the view cannot be tested.
    bool record(const FrameInfo& frame, VkDescriptorImageInfo depth, const glm::mat4& view_proj, VkBuffer plants,
                std::uint32_t plant_count, std::span<const rhi::FloraDraw> draws);
    // Draws `draws[index]` as record left it. The pipeline and its state are the caller's; the instances are bound here.
    void draw(const FrameInfo& frame, std::uint32_t index, const rhi::FloraDraw& draw) const;
    // What the frame slot's last use left of its draws, once its fence has passed (from the frame's begin to record);
    // count 0 where it had none.
    rhi::FloraCounts collect(const FrameInfo& frame);

private:
    explicit LawnCullPass(VkContext& vk) : vk_(vk) {}

    struct Slot {
        Buffer tiles, kept, commands, read;
        const void* mapped = nullptr; // read's
        VkDescriptorSet set = VK_NULL_HANDLE;
        rhi::FloraCounts asked; // the draws recorded, their kept not known yet
    };
    VkContext& vk_;
    std::array<Slot, VkContext::kFramesInFlight> slots_{};
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
};

} // namespace hailstone::render
