#pragma once

// OP_HailstoneSession 0x1442, world or zone -> client (Hailstorm's hailstone-native.md, change C1): the session's
// settings, pushed by a Hailstorm server in place of the answer to OP_HailstoneSettingsRequest (net/settings_packets.h).
// An extension past RoF2, handled only after a world's OP_HailstoneHandshake carried kCapPolicy
// (net/handshake_packets.h); a stock EQEmu server sends no handshake and never this opcode. Little-endian, 16 bytes:
//   {u32 magic 'HSSS'; u16 format 1; u16 reserved 0; u32 flags; u16 account status; u16 reserved 0}.
// The flags are OP_HailstoneSettings' (kServerManagementOffered, kServerAccountStatus, kServerGroupVitals); the status
// counts only with kServerAccountStatus. Sent after the handshake, at each zone-in, and whenever the account's status
// or the server's settings change, so the status it carries holds until the next one (it does not lapse as the
// settings reply's does). Later fields go after these, and a reader ignores what it does not know.

#include <cstddef>
#include <cstdint>
#include <optional>

#include "net/packet.h"

namespace hailstone::net {

inline constexpr std::uint16_t kOpHailstoneSession = 0x1442;
inline constexpr std::uint32_t kHailstoneSessionMagic = 0x53535348; // "HSSS" on the wire
inline constexpr std::uint16_t kHailstoneSessionFormat = 1;
inline constexpr std::size_t kHailstoneSessionSize = 16;

struct HailstoneSession {
    std::uint32_t flags = 0;
    std::optional<std::uint16_t> account_status = std::nullopt; // with kServerAccountStatus; 0 through 32767
};

// nullopt for a wrong opcode, magic or format, a packet shorter than 16 bytes, or a status above 32767; bytes after
// the known fields are ignored.
std::optional<HailstoneSession> decode_hailstone_session(const AppPacket& p);
AppPacket encode(const HailstoneSession& v); // server direction, for tests

} // namespace hailstone::net
