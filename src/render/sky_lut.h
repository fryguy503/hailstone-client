#pragma once

// The modern sky's scattering in a small table (docs/graphics.md "Sky: atmosphere"): shaders/sky_lut.comp works out
// the two sums of shaders/sky_scatter.glsl for this frame's sun into two images, which the atmosphere
// (shaders/atmosphere.frag) reads once a pixel. It does not depend on the window's or the scene's size.

#include <cstdint>
#include <filesystem>

#include <glm/glm.hpp>

#include "render/gpu.h"
#include "render/vk_context.h"

namespace hailstone::render {

class SkyLut {
public:
    // shaders/sky_scatter.glsl kSkyLutSize (tests/sky_lut_test.cpp holds them together).
    static constexpr std::uint32_t kWidth = 64;
    static constexpr std::uint32_t kHeight = 128;

    SkyLut(VkContext& vk, const std::filesystem::path& shader_dir);
    ~SkyLut();
    SkyLut(const SkyLut&) = delete;
    SkyLut& operator=(const SkyLut&) = delete;

    // Records this frame's table into cmd: outside rendering, before VkContext::begin_scene. Afterwards rayleigh()
    // and mie() are readable by fragment shaders. `mie_scale` the haze in the air (1 normal).
    void record(VkCommandBuffer cmd, const glm::vec3& to_sun, float mie_scale);
    VkDescriptorImageInfo rayleigh() const { return {sampler_, images_[0].view, VK_IMAGE_LAYOUT_GENERAL}; }
    VkDescriptorImageInfo mie() const { return {sampler_, images_[1].view, VK_IMAGE_LAYOUT_GENERAL}; }

private:
    explicit SkyLut(VkContext& vk) : vk_(vk) {}
    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
    };
    void create_images();
    void create_descriptors();
    void create_pipeline(const std::filesystem::path& shader_dir);

    VkContext& vk_;
    Image images_[2]; // Rayleigh, Mie
    bool fresh_ = true; // not yet recorded: still in VK_IMAGE_LAYOUT_UNDEFINED
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet set_ = VK_NULL_HANDLE; // the images never change: one set for every frame
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
};

} // namespace hailstone::render
