#pragma once

// Where the player is, as the sections of a profiler's timeline (docs/dev-ui.md "A Tracy build"): what statistics and
// the comparison of two traces can be limited to. For core::profile::Section, and nothing else.

#include <cstdint>
#include <string>
#include <string_view>

#include "core/ascii_case.h"

namespace hailstone::app {

enum class PlayStage : std::uint8_t { Login, CharacterSelect, Loading, Zone };

// `zone_shown`: the world is on the screen with no loading screen over it. `login_screen`: the login or the server
// list. `character_screen`: character select or creation. None of them is a loading screen: a zone's once a character
// is on its way in, else the login's last step.
constexpr PlayStage play_stage(bool zone_shown, bool login_screen, bool character_screen, bool character_entered) {
    if (zone_shown) return PlayStage::Zone;
    if (character_screen) return PlayStage::CharacterSelect;
    return login_screen || !character_entered ? PlayStage::Login : PlayStage::Loading;
}

// The section's name. A zone's is "zone <short name>" in lower case, however the server or the command line wrote it.
// Never the name of a character or a server.
inline std::string stage_name(PlayStage stage, std::string_view zone_short_name) {
    switch (stage) {
    case PlayStage::Login: return "login";
    case PlayStage::CharacterSelect: return "character select";
    case PlayStage::Loading: return "loading";
    case PlayStage::Zone: break;
    }
    if (zone_short_name.empty()) return "no zone"; // the viewer with a model alone
    std::string name = "zone ";
    for (const char c : zone_short_name) name += ascii_lower(c);
    return name;
}

} // namespace hailstone::app
