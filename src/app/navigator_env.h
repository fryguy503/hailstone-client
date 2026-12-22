#pragma once

// What /nav, /moveto, /stick and /afollow (app/navigator.h) need from the client, built the same way for the window
// and a box (app/box_app.h): the spawns and doors from the connection, the zone's collision for line of sight, the
// doors' models for the door in the way and a door's reach, the player's melee range, the server's paths. The
// window's ClientApp::use_door, door_reachable and melee_range_to are these.

#include <cstdint>
#include <functional>
#include <optional>

#include <glm/glm.hpp>

#include "app/navigator.h"

namespace hailstone { class Config; }
namespace hailstone::game { class CollisionMesh; }
namespace hailstone::game::mechanics { class Character; }
namespace hailstone::net { class GameConnection; }

namespace hailstone::app {

class WorldObjects;

// The player's melee range of a spawn (__get_melee_range over both spawns' MeleeRadius, model scale and
// AvatarHeight), for /stick's default distance; nullopt without such a spawn.
std::optional<float> melee_range_to(const net::GameConnection& conn, std::uint32_t id);
// A click on door `id` (EQSwitch's use: the key on the cursor, the skill a lock asks for); false without the door or
// its model. `hit`: where a pick met it.
bool use_door(net::GameConnection& conn, const WorldObjects& objects, const game::mechanics::Character* ch,
              std::uint8_t id, std::optional<glm::vec3> hit = std::nullopt);
// Whether the player is within reach of door `id` for a click (game::door_within_reach, as UseSwitch tests it).
bool door_reachable(const net::GameConnection& conn, const WorldObjects& objects, std::uint8_t id,
                    std::optional<glm::vec3> hit = std::nullopt);

// What the navigator's environment reads, asked each time (they change with the zone and the connection).
struct NavigatorSources {
    std::function<net::GameConnection*()> connection;
    std::function<const game::CollisionMesh*()> collision;
    std::function<const WorldObjects*()> objects;
    std::function<const game::mechanics::Character*()> character;
    std::function<Navigator*()> navigator; // itself, for its options (the doors not shut that it passes)
    std::function<void(const std::string&)> chat_without_connection; // where its lines go with none (may be null)
};
Navigator::Env navigator_env(NavigatorSources sources, const Config& config);

} // namespace hailstone::app
