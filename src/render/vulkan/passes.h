#pragma once

#include <array>
#include <cstdint>
#include <memory>

#include "render/rhi.h"
#include "render/vk_context.h"
#include "render/vulkan/frame_buffers.h"

namespace hailstone::render::rhi {

enum class Pass { Mirror, Scene, Post, Shadow };

// Offscreen attachments are shared between frames, ordered by image barriers.
// The uniform data and descriptor sets belong to the acquired frame slot.
class Passes {
public:
    static constexpr VkFormat kColor = VK_FORMAT_R16G16B16A16_SFLOAT;
    static constexpr VkFormat kDepth = VK_FORMAT_D32_SFLOAT;

    explicit Passes(VkContext& vk);
    ~Passes();
    Passes(const Passes&) = delete;
    Passes& operator=(const Passes&) = delete;
    void initialize();
    VkDescriptorSetLayout layout() const { return layout_; }
    void prepare(const Frame& frame);
    void update(const FrameInfo& target, const Frame& frame);
    void bind(const FrameInfo& target, VkPipelineLayout layout, Pass pass) const;
    VkExtent2D begin(VkCommandBuffer cmd, Pass pass, const Frame& frame) const;
    void end(VkCommandBuffer cmd, Pass pass) const;

private:
    struct Targets;
    static constexpr std::uint32_t kSetsPerSlot = static_cast<std::uint32_t>(Pass::Shadow);
    VkContext& vk_;
    FrameBuffers uniforms_;
    std::shared_ptr<Targets> targets_;
    VkSampler nearest_{}, linear_{};
    VkDescriptorSetLayout layout_{};
    VkDescriptorPool pool_{};
    std::array<VkDescriptorSet, VkContext::kFramesInFlight * kSetsPerSlot> sets_{};
    render::Texture white_, black_;

    VkDescriptorSet descriptor(std::uint32_t slot, Pass pass) const;
    void write(std::uint32_t slot, Pass pass, VkImageView shadow, VkImageView color);
};

} // namespace hailstone::render::rhi
