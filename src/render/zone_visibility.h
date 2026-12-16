#pragma once

#include <algorithm>
#include <array>
#include <span>

#include "render/gpu.h"
#include "render/vk_context.h"

namespace hailstone::render {

// The depth resolve keeps only sample zero. It cannot prove that a chunk is
// hidden at every sample, so the indirect path only uses single-sample depth.
inline bool zone_visibility_supported(const DeviceCaps& caps, VkSampleCountFlagBits samples, std::size_t count) {
    return caps.indirect_count && samples == VK_SAMPLE_COUNT_1_BIT && count && count <= 1u << 20;
}

// Limit each group to sixteen 64-lane passes, even when one material covers most of a forest.
inline unsigned visibility_batch_limit(unsigned device_limit) {
    return std::min(device_limit, 1024u);
}

// Zero selects the fixed-command fallback. Vulkan guarantees at least 65535 workgroups in X.
inline unsigned visibility_batches(std::span<const glm::uvec2> ranges, unsigned count, unsigned limit) {
    if (!limit) return 0;
    unsigned groups = 0, end = 0;
    for (auto r : ranges) {
        if (!r.y || r.x < end || r.x >= count || r.y > count - r.x) return 0;
        end = r.x + r.y;
        const auto needed = 1 + (r.y - 1) / limit;
        if (needed > 65535 - groups) return 0;
        groups += needed;
    }
    return groups;
}

struct VisibilityChunk {
    glm::vec4 lo, hi, origin;
    glm::uvec4 draw;
};
static_assert(sizeof(VisibilityChunk) == 64);

struct VisibilityCounts {
    std::uint32_t triangles, hidden, visible;
};

class ZoneVisibility {
public:
    explicit ZoneVisibility(VkContext& vk) : vk_(vk) {}
    ~ZoneVisibility();
    void create(std::span<const VisibilityChunk> chunks, const std::filesystem::path& shaders,
                std::span<const glm::uvec2> ranges = {});
    VisibilityCounts dispatch(const FrameInfo& frame, VkDescriptorImageInfo depth, const glm::mat4& vp,
                              glm::vec3 eye, float scale, unsigned flags);
    unsigned draw(const FrameInfo& frame, unsigned first, unsigned count) const;

private:
    VkContext& vk_;
    Buffer chunks_;
    unsigned count_ = 0;
    unsigned groups_ = 0;
    std::vector<unsigned> group_for_first_;
    struct Slot {
        Buffer tiles, commands, counts;
        VkDescriptorSet set{};
        void* mapped = nullptr;
        bool written = false;
    };
    std::array<Slot, VkContext::kFramesInFlight> slots_{};
    VkDescriptorSetLayout set_layout_{};
    VkDescriptorPool pool_{};
    VkPipelineLayout layout_{};
    VkPipeline pipeline_{};
};

} // namespace hailstone::render
