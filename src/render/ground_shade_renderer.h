#pragma once

// The soft shade under characters: an R8 image of the AO image's size, 1 where nothing shades, into which every near
// character multiplies its shade (shaders/ground_shade.*) before the AO pass reads it (shaders/ao.frag). What it costs grows with the pixels the shades cover, not with the
// number of characters, which is capped.

#include <array>
#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

#include <glm/glm.hpp>
#include <vk_mem_alloc.h>

#include "render/gpu.h"
#include "render/ground_shade.h"
#include "render/vk_context.h"

namespace hailstone::render {

class GroundShadeRenderer {
public:
    // `depth_layout`: a set layout whose binding 0 is the scene depth for the fragment stage. Without the shader
    // files it draws nothing (ready() false), which it logs.
    GroundShadeRenderer(VkDevice device, VmaAllocator allocator, VkPipelineCache cache,
                        VkDescriptorSetLayout depth_layout, const std::filesystem::path& shader_dir);
    ~GroundShadeRenderer();
    GroundShadeRenderer(const GroundShadeRenderer&) = delete;
    GroundShadeRenderer& operator=(const GroundShadeRenderer&) = delete;

    static constexpr VkFormat kFormat = VK_FORMAT_R8_UNORM;

    bool ready() const { return pipeline_ != VK_NULL_HANDLE; }
    // This frame's characters and view matrix; used up by the next prepare.
    void set(const glm::mat4& view, std::span<const GroundShade> shades);

    // Which of them show from this frame's camera, which record then draws; false for none (or no shader files).
    bool prepare(float tan_half_x, float tan_half_y, float near_plane);

    // What record draws with.
    struct Frame {
        VkImage image = VK_NULL_HANDLE; // kFormat, the AO image's size
        VkImageView image_view = VK_NULL_HANDLE;
        VkExtent2D extent{};
        VkDescriptorSet depth_set = VK_NULL_HANDLE;
        std::uint32_t slot = 0; // the frame in flight
        float tan_half_x = 1.0f, tan_half_y = 1.0f;
        float depth_x = 0.0f, depth_y = 0.0f; // view depth = y / (d + x)
        float half_mode = 0.0f;               // 0 full size, 1 half size (shaders/ao_half.glsl)
    };
    // Outside rendering, before the AO pass: leaves the image ready to be sampled by a fragment shader. With shades
    // prepared it is cleared to 1 and they are multiplied in; else its content is undefined and must not be read.
    void record(VkCommandBuffer cmd, const Frame& frame);

private:
    VkDevice device_ = VK_NULL_HANDLE;
    VmaAllocator allocator_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    std::array<Buffer, VkContext::kFramesInFlight> buffers_{};
    std::array<void*, VkContext::kFramesInFlight> mapped_{};
    glm::mat4 view_{1.0f};
    std::vector<GroundShade> shades_;
    std::vector<GroundShadeInstance> instances_;
};

} // namespace hailstone::render
