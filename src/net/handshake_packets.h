#pragma once

// The Hailstone protocol handshake (docs/protocol/login.md, "The Hailstone handshake"). An extension past RoF2: a
// stock EQEmu world ignores the hello and never replies, and the connection then goes on as RoF2's does.
//
// Client -> world, inside OP_SendLoginInfo at offset 128 (world_packets.h LoginInfo), 48 bytes, little-endian:
//   {u32 magic 'HSHK'; u16 protocol; u16 reserved 0; u32 caps; u32 content version; char build[32], NUL-terminated}.
//   Bytes 64-127 before it stay EQEmu's World:CustomFilesKey string.
// OP_HailstoneHandshake 0x143f, world -> client, after OP_PostEnterWorld when the hello was understood:
//   {u32 magic; u16 the server's protocol; u16 the oldest client protocol it accepts; u32 caps}, 12 bytes; a world
//   with the content feed (net/content_feed_packets.h) sends 28: {u32 content version; u32 reserved 0; u64 content set
//   id} after them. Later fields go after these, and a reader ignores what it does not know.
// A server that requires the handshake turns a client without one away at character select. A feature either side may
// lack is a capability bit; the protocol version changes only when the old messages stop working.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "core/byte_io.h"
#include "net/packet.h"

namespace hailstone::net {

inline constexpr std::uint32_t kHailstoneHandshakeMagic = 0x4b485348; // "HSHK" on the wire
inline constexpr std::uint16_t kOpHailstoneHandshake = 0x143f;
inline constexpr std::uint16_t kHailstoneProtocolVersion = 1;
inline constexpr std::size_t kClientHelloOffset = 128; // in OP_SendLoginInfo
inline constexpr std::size_t kClientHelloSize = 48;
inline constexpr std::size_t kClientHelloBuildSize = 32;

inline constexpr std::size_t kServerHelloSize = 12;        // the fields every world sends
inline constexpr std::size_t kServerHelloContentSize = 28; // with the content feed's

// Capability bits, the same in both directions. A bit comes with the feature that needs it.
inline constexpr std::uint32_t kCapContentFeed = 1u << 0; // the content feed (net/content_feed_packets.h)
// The server's policy (Hailstorm's hailstone-native.md, change C1): the client policy comes as the feed's domain 6
// (net/content_feed_packets.h) in place of the hailstone.cfg among the server's files, and the session's settings and
// account status come pushed as OP_HailstoneSession (net/session_packets.h) in place of OP_HailstoneSettingsRequest's
// answer.
inline constexpr std::uint32_t kCapPolicy = 1u << 1;
// The live AA table: OP_HailstoneContent kind 5 (reset) clears the AA window's table and the server sends it again.
inline constexpr std::uint32_t kCapLiveTables = 1u << 2;
// Zone resume (Hailstorm's client-resume.md, change CR1; net/resume_packets.h): the zone sends OP_HailstoneResume
// offers (a token and the hosts to resume at). Granted only when the world's handshake carries it and the hello the
// client sent asked for it (GameConnection::resume_granted()); without it 0x1443 is left to the stock path.
inline constexpr std::uint32_t kCapResume = 1u << 3;
// Character-select messages (Hailstorm's hailstone-native.md section 7, slice W5-4n; net/select_message_packets.h):
// world may send OP_HailstoneSelectMessage with a refused OP_EnterWorld, and the character select shows its text (the
// refused second login's "still logged in elsewhere") in place of the generic line of the OP_ZoneUnavail it comes
// with. Granted, as bit 3 is, only when the world's handshake carries it and the hello asked for it
// (GameConnection::select_message_granted()); without it 0x1446 is not read.
inline constexpr std::uint32_t kCapSelectMessage = 1u << 4;
inline constexpr std::uint32_t kClientCaps = kCapContentFeed | kCapPolicy | kCapLiveTables | kCapResume | kCapSelectMessage;

struct ClientHello {
    std::uint16_t protocol = kHailstoneProtocolVersion;
    std::uint32_t caps = kClientCaps;
    std::uint32_t content_version = 0; // the content version this client's cache holds for the server; 0: none
    std::string build;                 // build_version(), cut to 31 bytes
};
// Writes the 48 bytes; the caller places them at kClientHelloOffset.
void write_client_hello(ByteWriter& w, const ClientHello& v);
// nullopt when the magic is missing (a stock client's zeros) or the protocol is 0.
std::optional<ClientHello> read_client_hello(ByteReader& r);

struct ServerHello {
    std::uint16_t protocol = 0;
    std::uint16_t min_client_protocol = 0;
    std::uint32_t caps = 0;
    // The 28-byte reply's; 0 when the world sent the 12 bytes alone.
    std::uint32_t content_version = 0;
    std::uint64_t content_set_id = 0;
};
// nullopt for a wrong opcode or magic, a protocol of 0, or a packet shorter than 12 bytes; the content fields are read
// when all 16 bytes of them are there, and bytes after the known fields are ignored.
std::optional<ServerHello> decode_server_hello(const AppPacket& p);
// Server direction, for tests: 28 bytes, or the 12 an older world sends.
AppPacket encode(const ServerHello& v, bool content_fields = true);

} // namespace hailstone::net
