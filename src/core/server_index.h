#pragma once

// The server index (docs/server-index.md): a list, signed with the release key, of public EQEmu servers the login
// screen's Find servers shows, so that a player can add one without typing its address. A Hailstone feature with no
// original counterpart. It is data from its own repository (projecthailstone/hailstone-server-index), not code in
// the client: the client names no server. Text, one record a line, like the add-on index (core/addon_index.h):
//
//   hailstone-server-index 1
//   serial <n>                          optional, once: a number each publish raises (hailstone_sign sign writes the
//                                       time it signs); the client refuses an index older than the one it keeps
//   server  <id> <host> <port>          a server: its id (server_index_id_ok), login server host and port
//   name    <id> <text>                 what the list shows (1 to 64 bytes), once a server
//   desc    <id> <text>                 a short description (1 to 200 characters), once a server
//   discord <id> <https url>            optional, once: its Discord invite
//   web     <id> <https url>            optional, once: its website
//   addon   <id> <name> required|recommended   optional, up to 16: an add-on of the add-on index the server needs
//                                       or can use (by its manifest's name)
//   signature <Ed25519 signature, 128 hex digits>   the release key's, over every byte before this line
//
// A record naming a server comes after that server's own line. Unknown records are skipped, for later versions; a
// record this knows that does not parse, or a server without its name or description, refuses the whole index.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/ed25519.h"

namespace hailstone {

struct ServerIndexAddon {
    std::string name;      // addon_name_ok: an add-on of the add-on index, by name
    bool required = false; // else recommended
};

struct ServerIndexEntry {
    std::string id;   // server_index_id_ok
    std::string host; // as written
    int port = 0;     // 1 to 65535
    std::string name;
    std::string description;
    std::string discord; // "" none; else https://...
    std::string website; // "" none; else https://...
    std::vector<ServerIndexAddon> addons; // in the index's order
};

struct ServerIndex {
    std::optional<std::uint64_t> serial;  // nullopt: none
    std::vector<ServerIndexEntry> servers; // by name (any case), then id
};

// Whether `id` can be a server's id in the index: 1 to 32 of 'a'-'z', '0'-'9' and '-', starting with a letter or
// digit.
bool server_index_id_ok(std::string_view id);

// The index in `text` when its signature is `key`'s and it parses; nullopt with *error why not.
std::optional<ServerIndex> parse_server_index(std::string_view text, const Ed25519PublicKey& key,
                                              std::string* error = nullptr);

// The largest index read (and fetched).
inline constexpr std::size_t kMaxServerIndexBytes = 256 * 1024;

// The index's file name (where the client fetches it: app/updater.h default_server_index()).
inline constexpr std::string_view kServerIndexName = "hailstone-server-index.txt";

} // namespace hailstone
