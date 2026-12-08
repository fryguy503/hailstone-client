#pragma once

#include "app/nameplate_manager_presentation.h"

namespace hailstone::net { class GameConnection; }

namespace hailstone::app::nameplates {

PlateObservations observe(const net::GameConnection&, bool target_through_walls, const Settings&,
                         const game::NameplateCanvasCandidate&);

} // namespace hailstone::app::nameplates
