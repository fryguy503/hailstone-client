#pragma once

// The rings at the target's feet (game/target_indicator.h; docs/graphics.md "The target ring"), drawn
// as a decal over what the scene's depth shows there (shaders/target_ring.frag): it lies on the ground under the
// target, follows slopes and steps, and whatever stands in front of it (the target's own legs, other characters,
// walls) hides it. Where no ground lies near the feet (a target swimming or in the air), it is a level ring at the
// feet, hidden the same way. Only the world depth captured before characters supplies decal surfaces.

#include <array>
#include <cstddef>
#include <filesystem>

#include "render/gpu.h"
#include "render/target_ring.h"
#include "render/vk_context.h"

namespace hailstone::render {

class TargetRingRenderer {
public:
    TargetRingRenderer(VkContext& vk, const std::filesystem::path& shader_dir);
    virtual ~TargetRingRenderer();
    TargetRingRenderer(const TargetRingRenderer&) = delete;
    TargetRingRenderer& operator=(const TargetRingRenderer&) = delete;

    // After begin_depth_projectors and opaque actors, before begin_translucent replaces the snapshot.
    virtual void draw(const FrameInfo& frame, const TargetRingView& view, const TargetRingBatch& batch);

private:
    explicit TargetRingRenderer(VkContext& vk) : vk_(vk) {}
    void create_pipeline(const std::filesystem::path& shader_dir);

    VkContext& vk_;
    std::array<Buffer, VkContext::kFramesInFlight> instances_{};
    std::array<void*, VkContext::kFramesInFlight> mapped_{};
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
};

} // namespace hailstone::render
