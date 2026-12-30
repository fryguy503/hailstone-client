#pragma once

#include <glm/glm.hpp>

#include "render/camera_fade.h"

namespace hailstone::game { struct GroupState; struct RaidState; struct WorldState; }

namespace hailstone::app {

class DrawnActors;

struct CameraSight {
    glm::vec3 camera{}, eye{}, forward{};
    bool first_person = false;
    const game::GroupState* group = nullptr;
    const game::RaidState* raid = nullptr;
    std::uint32_t opponent = 0;
    bool pvp = false;
};

// From the final camera and the last poses available to picking. Does not query the world collision
// mesh, move the camera, change visibility or request a new model.
render::CameraFadeView camera_obstruction(render::CameraFadeState& state, const render::CameraFadeSettings& settings,
                                         const game::WorldState& world, const DrawnActors& actors,
                                         const CameraSight& sight, float dt);

} // namespace hailstone::app
