#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <glm/glm.hpp>

namespace hailstone::game { struct Particle; }

namespace hailstone::render {

inline constexpr std::uint32_t kMaxParticleTextures = 512;
inline constexpr std::uint32_t kMaxParticleQuads = 20000;

// A particle's quad corners (top-left, top-right, bottom-right, bottom-left: the texture's top edge first) for an
// EDD billboard mode (+0x70), as EQGraphicsDX9's quad builder (in FUN_10072160) places them: 1 a streak along the
// particle's axis, widened on the screen's x; 2 flat on the world's horizontal plane; anything else facing the
// camera (`right`, `up`). The rotation turns modes 0 and 2. Hailstone's kWorldBasisBillboard instead takes the
// width and height directions from the particle's axes[0] and axes[1], without camera-facing rotation.
// kTrailStrandBillboard keeps the segment along axes[1], with its width facing the camera.
// False when it is not drawn (below the axis, an invalid generated basis, or a strand viewed end-on).
bool particle_corners(const game::Particle& p, std::uint32_t billboard, const glm::vec3& right, const glm::vec3& up,
                      std::array<glm::vec3, 4>& corners);

struct Frustum;
// Whether a particle's quad can show in the camera's view volume (render/culling.h): the sphere it may turn in, its
// half-diagonal, against the frustum. Conservative, as the zone's chunk tests: nothing that shows is dropped.
bool particle_in_view(const Frustum& view, const glm::vec3& position, float width, float height, float size_factor);

// The modern stream's order: back to front by `dist2` (the farthest first), keeping the `cap` nearest when there are
// more. Past the cap only the kept ones are sorted (std::nth_element picks them first).
template <class Item> void keep_nearest_back_to_front(std::vector<Item>& items, std::size_t cap) {
    auto farther = [](const Item& a, const Item& b) { return a.dist2 > b.dist2; };
    if (items.size() > cap) {
        std::nth_element(items.begin(), items.begin() + static_cast<std::ptrdiff_t>(cap), items.end(),
                         [](const Item& a, const Item& b) { return a.dist2 < b.dist2; });
        items.resize(cap);
    }
    std::sort(items.begin(), items.end(), farther);
}

} // namespace hailstone::render
