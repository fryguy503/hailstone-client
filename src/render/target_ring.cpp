#include "render/target_ring.h"

#include <algorithm>
#include <cstring>

namespace hailstone::render {

rhi::Ring ring_instance(const TargetRing& ring) {
    const float band = 1.0f + 0.6f * ring.radius;
    const glm::vec4 rows[4]{glm::vec4(ring.feet, ring.radius), ring.color,
                            glm::vec4(ring.width, ring.spin, ring.facing, band),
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
