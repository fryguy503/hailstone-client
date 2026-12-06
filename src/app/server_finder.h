#pragma once

// Find servers (docs/server-index.md), a Hailstone feature with no original counterpart: the server index's servers
// (core/server_index.h) against the player's saved servers and add-ons. A listing the player added is a saved server
// like any other; its index id lets the list say so, and offer the index's new address when it changes. Nothing here
// changes a saved server or installs anything: the login screen does that on the player's word.

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "app/addon_suggest.h"
#include "core/addon_index.h"
#include "core/server_index.h"
#include "core/server_profile.h"

namespace hailstone::app {

struct ServerFinderAddon {
    std::string name;
    bool required = false;
    // Installed: the player has one of that name or repository. Missing: the add-on index lists it and the player
    // does not have it (source and key say where it comes from). Unlisted: the add-on index does not list it (or is
    // not known yet), so there is nothing to install it from.
    enum class State { Installed, Missing, Unlisted } state = State::Unlisted;
    std::string source;                  // the add-on index's owner/repo ("" unlisted)
    std::optional<Ed25519PublicKey> key; // the add-on index's key for it
};

struct ServerFinderEntry {
    ServerIndexEntry server;
    std::string profile; // the saved server that is this one ("" not added)
    // The saved server was added from this listing (ServerProfile::index_id) and has another address or port than
    // the index has now.
    bool moved = false;
    std::vector<ServerFinderAddon> addons;
};

// Each server of the index, in its order. A saved server is this listing's when its index id is this one's, else
// (one added by hand, or before the index listed it) when its address and port are; an address compares in any
// case and without a final dot.
std::vector<ServerFinderEntry> server_finder_entries(const ServerIndex& index, const AddonIndex* addon_index,
                                                     const std::vector<ServerProfile>& profiles,
                                                     const AddonsHad& had);

// The saved server Add makes of a listing: its name, address and port, and its index id, in a new folder of
// `servers` (make_profile_id).
ServerProfile server_finder_profile(const ServerIndexEntry& server, const std::filesystem::path& servers);

// The add-ons Add offers to install for `entry`: its required ones the player does not have and can get.
std::vector<const ServerFinderAddon*> server_finder_missing_required(const ServerFinderEntry& entry);

} // namespace hailstone::app
