#pragma once

// A character's saved look (core/character_look.h): taken from a character select row the way show_select_model
// dresses its preview (shroud race and class, held weapons, normalize_appearance), and put onto a model.

#include <string_view>

#include "core/character_look.h"

namespace hailstone::net {
struct CharacterSelectEntry;
}
namespace hailstone::game {
struct Spawn;
}

namespace hailstone::app {

CharacterLook look_of(const net::CharacterSelectEntry&);
void dress_model_player(game::Spawn&, const CharacterLook&, std::string_view name, int level);

} // namespace hailstone::app
