#include "render/target_ring.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace hailstone::render {

namespace {
// How far above and below the feet the ground may lie.
float ring_height_range(const TargetRing& ring) { return 1.0f + 0.6f * ring.radius; }
} // namespace

bool ring_on_ground(const TargetRing& ring, const RingGround& ground) {
    if (ring.xray > 0.0f || ring.width <= 0.0f || !std::isfinite(ring.radius)) return false;
    constexpr int kAround = 16;
    constexpr float kSteepest = 1.7f; // target_ring.frag takes ground up to 60 degrees
    const float range = ring_height_range(ring);
    // The dashes inside the band, the band, the halo and the notch outside it; the sweep, while it closes in.
    const std::array<float, 4> circles{std::max(ring.radius - 3.0f * ring.width, 0.0f), ring.radius,
                                       ring.radius + 4.5f * ring.width, 1.7f * ring.radius};
    const std::size_t used = ring.flash > 0.0f ? 4 : 3;
    std::array<float, kAround> inner{};
    for (std::size_t c = 0; c < used; ++c) {
        std::array<float, kAround> heights{};
        for (std::size_t i = 0; i < heights.size(); ++i) {
            const float a = static_cast<float>(i) * (6.2831853f / static_cast<float>(kAround));
            const auto height = ground(ring.feet + glm::vec3(std::cos(a) * circles[c], std::sin(a) * circles[c], range));
            if (!height || std::abs(*height - ring.feet.z) >= range) return false;
            heights[i] = *height;
        }
        const float arc = circles[c] * (6.2831853f / static_cast<float>(kAround));
        for (std::size_t i = 0; i < heights.size(); ++i) {
            if (std::abs(heights[i] - heights[(i + 1) % heights.size()]) > kSteepest * arc) return false;
            if (c > 0 && std::abs(heights[i] - inner[i]) > kSteepest * std::abs(circles[c] - circles[c - 1])) return false;
        }
        inner = heights;
    }
    return true;
}

rhi::Ring ring_instance(const TargetRing& ring) {
    const float band = ring_height_range(ring);
    // One turn fits in eight radians. Carry the pattern in the same float so the four rows shared by all
    // renderers and the ground's uniform block keep their layout. See ring_cover in ring_look.glsl.
    const float spin = ring.spin + 8.0f * static_cast<float>(ring.pattern);
    const glm::vec4 rows[4]{glm::vec4(ring.feet, ring.radius), ring.color,
                            glm::vec4(ring.width, spin, ring.facing, band),
                            glm::vec4(ring.pulse, ring.flash, ring.xray, ring.glow)};
    rhi::Ring out{};
    float* fields[4]{out.feet, out.color, out.shape, out.cues};
    for (std::size_t i = 0; i < 4; ++i)
        for (int k = 0; k < 4; ++k) fields[i][k] = rows[i][k];
    return out;
}

void fill_rings(const TargetRingView& view, const TargetRingBatch& batch, std::uint32_t world_end,
                std::uint32_t draw_at, rhi::Rings& out) {
    out = {};
    std::memcpy(out.view_proj, &view.view_proj[0][0], sizeof(out.view_proj));
    for (int k = 0; k < 3; ++k) {
        out.camera[k] = view.camera[k];
        out.forward[k] = view.forward[k];
    }
    for (int k = 0; k < 4; ++k) out.haze[k] = view.haze[k];
    out.near_plane = view.near_plane;
    out.far_plane = view.far_plane;
    out.world_end = world_end;
    out.draw_at = std::max(world_end, draw_at);
    for (const auto& ring : batch.view()) {
        if (out.count == rhi::Rings::kMax) break;
        out.rings[out.count++] = ring_instance(ring);
    }
}

} // namespace hailstone::render
