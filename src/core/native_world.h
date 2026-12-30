#pragma once

#include "core/game_dir.h"

namespace hailstone {

// One precedence rule for terrain, characters, maps and sound, including overlays.
// A refused revamp is still a stock zone.
inline bool uses_native_world(const GameDir& game, std::string_view name) {
    if (name.empty()) return false;
    const std::string stem(name);
    return game.exists(stem + ".hszone") && !game.exists(stem + ".eqg") && !game.exists(stem + ".s3d");
}

} // namespace hailstone
