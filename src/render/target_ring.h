#pragma once

// The rings at the target's feet (game/target_indicator.h; docs/graphics.md "The target ring"), as either renderer takes
// them: Vulkan's render::TargetRingRenderer and the renderer modules (rhi::Rings), each through target_ring.vert and
// target_ring.frag.

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>

#include <glm/glm.hpp>

#include "render/rhi.h"

namespace hailstone::render {

struct TargetRing {
    glm::vec3 feet{0.0f};
    float radius = 2.0f;
    glm::vec4 color{1.0f};   // the section's colour (display sRGB) and alpha, 0..1
    float width = 0.15f;     // the band's half width, world units
    float spin = 0.0f;       // the dashes' turn, radians in [0, 2 pi)
    float facing = 0.0f;     // the target's yaw (game::heading_to_yaw)
    float pulse = 0.0f;      // 0..1
    float flash = 0.0f;      // the sweep on a new target, 1 .. 0
    float xray = 0.0f;       // how strongly the hidden part shows through, 0 none
    float glow = 0.7f;       // how far past the colour the core goes (game::target_ring_core_boost)
    int pattern = 0;         // 0 plain, 1..7 Trivial to Deadly (game::TargetRingStyle)
};

// The frame's terms the decal needs.
struct TargetRingView {
    glm::mat4 view_proj{1.0f};
    glm::vec3 camera{0.0f};
    glm::vec3 forward{0.0f, 1.0f, 0.0f};
    float near_plane = 1.0f, far_plane = 1000.0f;
    glm::vec4 haze{0.0f}; // SceneLighting::haze (z 0: none)
};

// One upload, with an extra draw only for x-ray rings. The isometric indicators are independent of ShowTargetRing.
struct TargetRingBatch {
    static constexpr std::size_t kCapacity = 1 + 3 + 2; // personal, raid assists, movement and hover
    std::array<TargetRing, kCapacity> rings{};
    std::size_t count = 0;

    void add(const TargetRing& ring) {
        if (count < rings.size()) rings[count++] = ring;
    }
    std::span<const TargetRing> view() const { return {rings.data(), count}; }
};

// Whether the ground can paint the whole of `ring` itself (VkContext::set_ground_rings): what is drawn lies near the
// feet, and no steeper than the decal takes it, all the way round. The decal's level ring, in the air over a ledge or
// deep water, and its hidden part need TargetRingRenderer. `ground`: the highest drawn surface at or below a point.
using RingGround = std::function<std::optional<float>(const glm::vec3&)>;
bool ring_on_ground(const TargetRing& ring, const RingGround& ground);

// The ring as the shaders take it (target_ring.vert's instance attributes). The height range round the feet grows with
// the radius: a slope under a large target needs more; a cliff's foot or a lower floor uses the level ring.
rhi::Ring ring_instance(const TargetRing& ring);
// The renderer modules' ring block for `batch` seen from `view`, its depth copied before draw `world_end` and the
// rings drawn before draw `draw_at` (rhi::Rings).
void fill_rings(const TargetRingView& view, const TargetRingBatch& batch, std::uint32_t world_end,
                std::uint32_t draw_at, rhi::Rings& out);

} // namespace hailstone::render
