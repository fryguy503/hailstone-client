#pragma once

#include "app/nameplate_manager_presentation.h"

namespace hailstone::net { class GameConnection; }
namespace hailstone::app { struct UiHost; }

namespace hailstone::app::nameplates {

struct FadeInput;
FadeInput observe_fade(const UiHost&, const net::GameConnection&);

PlateObservations observe(const net::GameConnection&, bool target_through_walls, const Settings&,
                         const game::NameplateCanvasCandidate&);

} // namespace hailstone::app::nameplates
