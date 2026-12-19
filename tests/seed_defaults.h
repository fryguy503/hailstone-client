#pragma once

#include "core/config.h"
#include "game/client_options.h"

namespace hailstone::test {

// Exercise the same first start as the asset picker, with no settings from the developer's profile.
inline void seed_defaults(GameDir& game) {
    Config config;
    game::seed_client_defaults(game, config);
}

} // namespace hailstone::test
