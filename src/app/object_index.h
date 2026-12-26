#pragma once

// Resources/OnDemandResources.txt's object models (EQGM and EQGS entries): "<NAME>_ACTORDEF" -> (archive, member),
// e.g. IT10804 -> tradeskill_objects.eqg it10804.mod. Read by WorldObjects at a zone's load, or ahead on the login
// scene's thread (app/login_scene.h).

#include <string>
#include <string_view>
#include <unordered_map>

namespace hailstone { class GameDir; }

namespace hailstone::app {

struct ObjectFile {
    std::string archive, member; // lower case
    bool skinned = false;
};
using ObjectIndex = std::unordered_map<std::string, ObjectFile>; // by name, upper case, without _ACTORDEF

// Lines archive^member^name^type; others, and archives that are no plain .eqg name, are left out.
ObjectIndex parse_object_index(std::string_view text);
ObjectIndex read_object_index(const GameDir& game); // empty when the file is missing

} // namespace hailstone::app
