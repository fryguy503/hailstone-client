#pragma once

#include <array>
#include <cstddef>
#include <filesystem>

#include <glm/glm.hpp>

#include "render/gpu.h"
#include "render/vk_context.h"

struct HailstoneWorldDecal;

namespace hailstone::render {

// Projects an analytic footprint onto the visible opaque scene. Draw after the depth
// copy and before the actors so actors occlude it without receiving its fill.
class WorldDecalRenderer {
public:
    WorldDecalRenderer(VkContext& vk, const std::filesystem::path& shader_dir);
    virtual ~WorldDecalRenderer();
    WorldDecalRenderer(const WorldDecalRenderer&) = delete;
    WorldDecalRenderer& operator=(const WorldDecalRenderer&) = delete;

    // A unique slot within this frame is required for each draw's instance data.
    virtual bool draw(const FrameInfo& frame, const glm::mat4& view_projection, const HailstoneWorldDecal& decal,
                      std::size_t slot);

private:
    void create_pipeline(const std::filesystem::path& shader_dir);
    void destroy();

    VkContext& vk_;
    std::array<Buffer, VkContext::kFramesInFlight> instances_{};
    std::array<void*, VkContext::kFramesInFlight> mapped_{};
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
};

} // namespace hailstone::render
