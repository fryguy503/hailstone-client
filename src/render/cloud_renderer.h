#pragma once

// The modern sky's volumetric clouds (docs/graphics.md "Volumetric clouds"): shaders/clouds.comp marches a layer of
// cloud along each view ray into an image at half the scene's size, which the atmosphere (shaders/atmosphere.frag)
// blends over the sky. Its noise is made on the GPU when the renderer is made (shaders/cloud_noise.comp). The maths
// it runs on is render/clouds.h. Given the scene's depth after the zone's pre-pass, only the tiles that show sky are
// marched (shaders/cloud_mask.comp); given the last frame's, the others are marched a quarter as often.

#include <array>
#include <cstdint>
#include <filesystem>

#include <glm/glm.hpp>

#include "render/clouds.h"
#include "render/gpu.h"
#include "render/vk_context.h"

namespace hailstone::render {

// What the clouds are lit and shaped by this frame.
struct CloudFrame {
    glm::mat4 sky_view_proj{1.0f}; // the projection times the view's rotation (no translation): the sky's
    CloudCover cover;
    glm::vec3 to_light{0.0f, 0.0f, 1.0f}; // render::Daylight::to_light
    glm::vec3 light{0.0f};                // render::Daylight::light (after render::apply_storm)
    glm::vec3 ambient{0.0f};              // render::Daylight::sky (likewise)
    float storm = 0.0f;                   // render::WeatherLook::storm
    double seconds = 0.0;                 // the wall clock (the wind)
};

class CloudRenderer {
public:
    CloudRenderer(VkContext& vk, const std::filesystem::path& shader_dir);
    ~CloudRenderer();
    CloudRenderer(const CloudRenderer&) = delete;
    CloudRenderer& operator=(const CloudRenderer&) = delete;

    // Whose depth tells where sky shows: nobody's, this frame's (in VkContext::after_zone_depth, the depth it gives) or
    // the last frame's (VkContext::last_scene_depth).
    enum class DepthOf : std::uint8_t { None, ThisFrame, LastFrame };
    // Records this frame's march into frame.cmd, outside rendering: before VkContext::begin_scene, or in
    // VkContext::after_zone_depth with this frame's depth, to march only where sky shows. Afterwards view() is this
    // frame's clouds, readable by fragment shaders in VK_IMAGE_LAYOUT_GENERAL, where the sky shows.
    void record(const FrameInfo& frame, const CloudFrame& clouds, DepthOf of, const VkDescriptorImageInfo& depth);
    // Whether this frame's march should wait for the depth: the mask pays by the last count read back
    // (render::CloudMaskChoice). Once a frame, before its record; `frame_slot`'s earlier work is done.
    bool wants_mask(std::uint32_t frame_slot);
    void reset_history();
    VkImageView view() const { return targets_[current_].view; }
    VkDescriptorImageInfo shade() const { return {clamp_sampler_, shade_.view, VK_IMAGE_LAYOUT_GENERAL}; }
    VkSampler sampler() const { return clamp_sampler_; }

private:
    explicit CloudRenderer(VkContext& vk) : vk_(vk) {}
    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
    };
    Image make_image(VkImageType type, VkFormat format, glm::uvec3 size);
    void free_image(Image& image);
    void make_noise(const std::filesystem::path& shader_dir);
    void resize(glm::uvec2 extent);
    void create_mask_pipeline(const std::filesystem::path& shader_dir);
    void record_mask(const FrameInfo& frame, std::uint32_t target, DepthOf of, const VkDescriptorImageInfo& depth);

    VkContext& vk_;
    Image shape_, detail_, weather_, shade_;
    std::array<Image, 2> targets_{}; // this frame's and the last one's, in turn
    glm::uvec2 extent_{0u};
    bool targets_fresh_ = false; // made since the last record: still in VK_IMAGE_LAYOUT_UNDEFINED
    std::uint32_t current_ = 0;
    std::uint64_t frame_ = 0;

    VkSampler repeat_sampler_ = VK_NULL_HANDLE;
    VkSampler clamp_sampler_ = VK_NULL_HANDLE;
    std::array<Buffer, VkContext::kFramesInFlight> uniforms_{};
    std::array<void*, VkContext::kFramesInFlight> uniforms_mapped_{};
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    // One per frame slot and target: [slot * 2 + target written].
    std::array<VkDescriptorSet, VkContext::kFramesInFlight * 2> sets_{};
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;

    // The sky mask: one uint a tile, this frame's and the last one's, in turn as targets_; its own pass over the depth.
    std::array<Buffer, 2> masks_{};
    VkDescriptorSetLayout mask_set_layout_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, VkContext::kFramesInFlight * 2> mask_sets_{}; // as sets_
    VkPipelineLayout mask_layout_ = VK_NULL_HANDLE;
    VkPipeline mask_pipeline_ = VK_NULL_HANDLE;
    // The mask pass's count of marked tiles, one buffer a frame slot, read back when the slot comes round again.
    std::array<Buffer, VkContext::kFramesInFlight> counts_{};
    std::array<std::uint32_t*, VkContext::kFramesInFlight> counts_mapped_{};
    std::array<std::uint32_t, VkContext::kFramesInFlight> counted_tiles_{}; // the tiles counted over; 0: none
    CloudMaskChoice mask_choice_;

    // The last frame's, for the history: its view and what its sky was.
    glm::mat4 last_view_proj_{1.0f};
    CloudHistoryKey last_key_;
    glm::vec2 wind_{0.0f};
    double last_seconds_ = -1.0;
};

} // namespace hailstone::render
