#pragma once

#include <glm/common.hpp>

#include "render/scene_lighting.h"

namespace hailstone::render {

// Apply once after setting the cascades. Only the sky-facing share of each material
// receives this diffuse fill. Keep the baked-light weights and the lamp pools intact.
inline void apply_daylight_fill(SceneLighting& scene, float sun_height, float storm) {
    const float strength = glm::smoothstep(0.f, 0.22f, sun_height) * (1.f - glm::clamp(storm, 0.f, 1.f));
    if (scene.params.x < 0.5f || strength <= 0.f || glm::vec3(scene.light) == glm::vec3(0.f)) return;
    const glm::vec3 sun(scene.light);
    const glm::vec3 incident = sun * (sun_height * strength);
    // A cool diffuse sky in the shade and a warmer return on vertical faces and undersides.
    // Scale the return by the irradiance on a horizontal plane, not the sun's full intensity.
    scene.sky += glm::vec4(incident * glm::vec3(0.048f, 0.076f, 0.125f), 0.f);
    scene.ground += glm::vec4(incident * glm::vec3(0.15f, 0.103f, 0.058f), 0.f);
    scene.light += glm::vec4(sun * strength * glm::vec3(0.025f, -0.025f, -0.095f), 0.f);
    scene.shadow_params.w = strength;
}

} // namespace hailstone::render
