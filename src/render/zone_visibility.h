#pragma once

#include <algorithm>
#include <array>
#include <span>

#include "render/gpu.h"
#include "render/ground_levels.h"
#include "render/vk_context.h"

namespace hailstone::render {

// `samples`: the sample count of the depth the caller will read (VkContext::depth_proof_samples): one where that
// depth proves what is hidden at every sample of a pixel (single-sampled, or the farthest sample resolved), which the
// indirect path needs; more than one otherwise.
inline bool zone_visibility_supported(const DeviceCaps& caps, VkSampleCountFlagBits samples, std::size_t count) {
    return caps.indirect_count && samples == VK_SAMPLE_COUNT_1_BIT && count && count <= 1u << 20;
}

// Each group's most chunks, even when one material covers most of a forest: four 64-lane passes.
inline constexpr unsigned kVisibilityGroup = 256u;
inline unsigned visibility_batch_limit(unsigned device_limit) {
    return std::min(device_limit, kVisibilityGroup);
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
    glm::uvec4 draw;                              // index count, instances, first index, first instance
    glm::uvec4 coarse{0};                         // levels 1 and 2: first index, count, first index, count
    glm::uvec4 more{kNoGroundCell, 0, 0, 0};      // x: the ground block's number, or kNoGroundCell
};
static_assert(sizeof(VisibilityChunk) == 96);

struct VisibilityCounts {
    std::uint32_t triangles, hidden, visible, late;
};

// What a frame slot's previous use selected: its counts, and the pre-pass's triangles and the frame it was made with
// (frame 0: the slot was not used yet).
struct VisibilityResult {
    VisibilityCounts counts{};
    std::uint64_t sent = 0, frame = 0;
};

class ZoneVisibility {
public:
    explicit ZoneVisibility(VkContext& vk) : vk_(vk) {}
    ~ZoneVisibility();
    // `cells`: how many ground blocks the chunks' numbers go up to.
    void create(std::span<const VisibilityChunk> chunks, const std::filesystem::path& shaders,
                std::span<const glm::uvec2> ranges = {}, std::size_t cells = 0);
    // `levels`: each ground block's level for this frame, at most `cells` of them. `early`: a bit per chunk the
    // pre-pass drew; with it the blocks that show and have none also go into the late list. Empty: no late list.
    VisibilityResult dispatch(const FrameInfo& frame, VkDescriptorImageInfo depth, const glm::mat4& vp,
                              glm::vec3 eye, float scale, unsigned flags, std::uint64_t sent = 0,
                              std::uint64_t stamp = 0, std::span<const std::uint8_t> levels = {},
                              std::span<const std::uint32_t> early = {});
    // What the frame slot's last dispatch selected, read back once its fence has passed (the frame's begin); seen()
    // then holds its bit per chunk. The same result until the slot dispatches again.
    VisibilityResult collect(const FrameInfo& frame);
    std::span<const std::uint32_t> seen() const { return seen_; }
    // Whether there is a late list: only the compacted commands have one.
    bool can_draw_late() const { return groups_ != 0; }
    // The frame slot's commands (the main list, then the late one, list_size() each), for tests to copy out.
    VkBuffer command_buffer(std::uint32_t slot) const { return slots_[slot].commands.buffer; }
    unsigned list_size() const { return list_size_; }
    // The words of a bit per chunk.
    std::size_t bit_words() const { return count_ / 32 + 1; }
    unsigned draw(const FrameInfo& frame, unsigned first, unsigned count) const;
    // The blocks of the same range that the pre-pass did not draw.
    unsigned draw_late(const FrameInfo& frame, unsigned first, unsigned count) const;

private:
    unsigned draw_list(const FrameInfo& frame, unsigned base, unsigned first, unsigned count) const;

    VkContext& vk_;
    Buffer chunks_;
    unsigned count_ = 0;
    unsigned list_size_ = 0; // commands in one list, headers too
    std::size_t cells_ = 0;
    unsigned groups_ = 0;
    std::vector<unsigned> group_for_first_;
    std::vector<std::uint32_t> seen_;
    struct Slot {
        Buffer tiles, commands, counts, levels, early, seen;
        VkDescriptorSet set{};
        void* mapped = nullptr;
        std::uint32_t* mapped_levels = nullptr;
        std::uint32_t *mapped_early = nullptr, *mapped_seen = nullptr;
        VisibilityResult last{};
        std::uint64_t sent = 0, frame = 0;
        bool written = false;
    };
    std::array<Slot, VkContext::kFramesInFlight> slots_{};
    VkDescriptorSetLayout set_layout_{};
    VkDescriptorPool pool_{};
    VkPipelineLayout layout_{};
    VkPipeline pipeline_{};
};

} // namespace hailstone::render
