#pragma once

#include <cstddef>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "render/culling.h"
#include "render/rhi.h"

namespace hailstone::render {
struct FlyCamera;
struct SceneOptions;
struct SceneLighting;
struct Daylight;
struct ColorGrade;
class PortableZone;

// Both the client and offline viewer submit the same immutable pass list. The
// storage is reused until the next frame. Append display-space UI afterwards.
class PortableEffects {
public:
    // Foliage is the first group at first_instance. Draws beyond the supplied
    // bounds are never culled on the basis of another instance's mesh.
    const rhi::Effects* compose(std::vector<rhi::Draw>& scene, PortableZone& zone,
                                std::size_t first_instance, const FlyCamera& camera,
                                const glm::mat4& projection, int width, int height, double seconds,
                                const SceneOptions& options, const SceneLighting& light,
                                const ColorGrade& grade, const Daylight& sky, float storm,
                                std::span<const Box> foliage_bounds = {});

private:
    rhi::Effects effects_;
    std::vector<rhi::Draw> passes_;
};

} // namespace hailstone::render
