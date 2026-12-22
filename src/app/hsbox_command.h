#pragma once

// /hsbox (Hailstone's own): a box set's windows from the chat line, as the Box Set window's buttons
// (docs/research/headless-boxes.md "Attaching"). ClientApp runs it (client_app_box.cpp); the words and the name are
// read here, so they are tested without a window.
//   /hsbox attach <name>   show that box here (a display login)       /hsbox detach      stop showing it
//   /hsbox camp <name>     camp that box to character select          /hsbox close <name> end that window or box
//   /hsbox close-all       end every other window of the set           /hsbox camp-all    camp every box in the world

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "app/box_view.h"

namespace hailstone::app {

inline constexpr std::string_view kHsboxUsage =
    "Usage: /hsbox attach <character> | detach | camp <character> | camp-all | close <character> | close-all";

struct HsboxCommand {
    enum class Kind { Usage, Attach, Detach, Camp, CampAll, Close, CloseAll };
    Kind kind = Kind::Usage;
    std::string name; // Attach, Camp, Close: the character (or account) named
};

// The words after /hsbox, ignoring case; Usage when they are not one of the forms above.
HsboxCommand parse_hsbox(std::string_view args);

// The set's window `name` names (a row of app/box_view.h's view): its character (as it plays, else its set's
// entry's) or else its account, ignoring case. A character wins over an account of the same name.
std::optional<std::size_t> find_box_window(const std::vector<BoxViewRow>& windows, std::string_view name);

} // namespace hailstone::app
