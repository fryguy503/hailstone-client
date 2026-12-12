#pragma once

// OP_HailstoneAddonMessage 0x143e (docs/protocol/rof2-packets.md "Hailstone add-on messages"): a message between a script on the client and a
// server add-on (a Hailstorm zone's addons/<name>). An extension past RoF2: a stock EQEmu zone does not know the
// opcode and drops it, and never sends one.
//
// Both directions, little-endian: {u8 name length 1-32; the add-on's name; u16 payload length; the payload}. The
// packet ends with the payload. A name is letters, digits, '-' and '_', starting with a letter or digit; a payload is
// at most 8192 bytes of any content.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "net/packet.h"

namespace hailstone::net {

inline constexpr std::uint16_t kOpHailstoneAddonMessage = 0x143e;
inline constexpr std::size_t kAddonNameMax = 32;
inline constexpr std::size_t kAddonPayloadMax = 8192;

struct AddonMessage {
    std::string addon;
    std::string payload;
};

// Whether `name` is a server add-on's name (the server's manifest rule).
bool addon_message_name_ok(std::string_view name);
// nullopt for a wrong opcode, a bad name, a payload over the limit, or a length that does not match the packet.
std::optional<AddonMessage> decode_addon_message(const AppPacket& p);
// nullopt when the name or the payload is out of bounds.
std::optional<AppPacket> encode(const AddonMessage& v);

} // namespace hailstone::net
