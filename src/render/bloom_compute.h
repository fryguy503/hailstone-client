#pragma once

#include <array>
#include <cstdint>
#include <filesystem>

#include <glm/glm.hpp>
#include <volk.h>

namespace hailstone::render {

inline constexpr std::uint32_t kBloomLevels = 6; // 1/2 .. 1/64 of the screen

// shaders/bloom_down.frag's, bloom_up.frag's and bloom.comp's push constants.
struct BloomPush {
    glm::vec2 texel{0.0f};  // one texel of the source, in UV
    glm::vec2 target{0.0f}; // one pixel of the level drawn, in UV
    std::uint32_t first = 0;
    std::uint32_t fogged = 0; // bloom.comp alone: the zone's fog is laid over the scene as it is read
};

// Bloom's levels written by dispatches (shaders/bloom.comp) in place of eleven renderings (VkContext::draw_bloom). On a
// GPU with tile memory a rendering has a price of its own, however small its target; dispatches share one encoder.
class BloomCompute {
public:
    struct Level {
        VkImage image = VK_NULL_HANDLE; // with VK_IMAGE_USAGE_STORAGE_BIT
        VkImageView view = VK_NULL_HANDLE;
        VkExtent2D extent{};
    };
    using Levels = std::array<Level, kBloomLevels>;

    BloomCompute(VkDevice device, VkPipelineCache cache, const std::filesystem::path& shader_dir);
    ~BloomCompute();
    BloomCompute(const BloomCompute&) = delete;
    BloomCompute& operator=(const BloomCompute&) = delete;

    // What is read and written, whenever the targets are made. The device is idle.
    void set_images(VkSampler linear, VkImageView scene, VkImageView fog, const Levels& levels);
    // `scene` (and `fog` when `fogged`) are readable by compute shaders; level 0 is left readable by fragment shaders.
    void record(VkCommandBuffer cmd, VkExtent2D scene, bool fogged) const;

private:
    // The scene into level 0, each level into the next, then each onto the one above it.
    static constexpr std::uint32_t kSteps = kBloomLevels * 2 - 1;

    explicit BloomCompute(VkDevice device) : device_(device) {}

    VkDevice device_;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline down_ = VK_NULL_HANDLE;
    VkPipeline up_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, kSteps> sets_{};
    Levels levels_{};
};

} // namespace hailstone::render
