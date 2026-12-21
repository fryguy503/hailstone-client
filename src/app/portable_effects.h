#pragma once

#include <cstddef>
#include <vector>

#include <glm/glm.hpp>

#include "render/rhi.h"

namespace hailstone::render {
struct FlyCamera;
struct SceneOptions;
struct SceneLighting;
struct Daylight;
struct ColorGrade;
class PortableZone;
}

namespace hailstone::app {

// Both the client and offline viewer submit the same immutable pass list. The
// storage is reused until the next frame. Append display-space UI afterwards.
class PortableEffects {
public:
    const render::rhi::Effects* compose(std::vector<render::rhi::Draw>& scene, render::PortableZone& zone,
                                      std::size_t first_instance, const render::FlyCamera& camera,
                                      const glm::mat4& projection, int width, int height, double seconds,
                                      const render::SceneOptions& options, const render::SceneLighting& light,
                                      const render::ColorGrade& grade, const render::Daylight& sky, float storm);

private:
    render::rhi::Effects effects_;
    std::vector<render::rhi::Draw> passes_;
};

} // namespace hailstone::app
