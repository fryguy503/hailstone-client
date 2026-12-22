#pragma once

// A left click in the world on a spawn, a door or a ground object (CEverQuest::LMouseUp): the window's own, and a
// headless box's for the display that picked it from its view (docs/research/headless-boxes.md, "Commands": the
// display sends the box a WorldClick).

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include <glm/glm.hpp>

namespace hailstone::net { class GameConnection; }
namespace hailstone::game::mechanics { class Character; }

namespace hailstone::app {

class UiApi;
class WorldObjects;

// The click on spawn `id`: targeted, its lines, the context tip, or the cursor's item or coin given to it
// (DropItemOrMoneyOnPlayer). `previous_target` (CTargetManager +0x168) takes the target it replaced, when given.
void left_click_spawn(net::GameConnection& conn, UiApi* ui, std::uint32_t id, std::uint32_t* previous_target);

// A click with no spawn under it (CEverQuest::LMouseUp; the window's ClientApp::click_world) on door `id`: with an item
// on the cursor, a key or lockpick (game::cursor_item_is_switch_key) is used on it and anything else is not taken
// (false: it goes to the ground); with none, the door is used (ClickedSwitch, app/navigator_env.h use_door). `hit`:
// where the pick met it. `ch`: the character whose skill a lock asks for (null: the connection's skills).
bool left_click_door(net::GameConnection& conn, const WorldObjects& objects, const game::mechanics::Character* ch,
                     std::uint8_t id, std::optional<glm::vec3> hit);
// The same on ground object `id`: a key or lockpick on the cursor is taken and does nothing, anything else is not
// taken (false); with none, the object is picked up or opened (OP_ClickObject).
bool left_click_object(net::GameConnection& conn, std::uint32_t id);

// A door click's point as a WorldClick's text (net::box::kWorldClickDoor), "x y z", and read back (nullopt: not three
// finite numbers).
std::string world_click_point_text(const glm::vec3& point);
std::optional<glm::vec3> world_click_point(std::string_view text);

} // namespace hailstone::app
