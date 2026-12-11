#pragma once

// The Hailstone protocol handshake (docs/protocol/session.md, "The Hailstone handshake"). An extension past RoF2: a
// stock EQEmu world ignores the hello and never replies, and the connection then goes on as RoF2's does.
//
// Client -> world, inside OP_SendLoginInfo at offset 128 (world_packets.h LoginInfo), 48 bytes, little-endian:
//   {u32 magic 'HSHK'; u16 protocol; u16 reserved 0; u32 caps; u32 content version; char build[32], NUL-terminated}.
//   Bytes 64-127 before it stay EQEmu's World:CustomFilesKey string.
// OP_HailstoneHandshake 0x143f, world -> client, after OP_PostEnterWorld when the hello was understood:
//   {u32 magic; u16 the server's protocol; u16 the oldest client protocol it accepts; u32 caps}; later fields go after
//   these, and a reader ignores what it does not know.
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

// Capability bits: none are defined yet. A bit comes with the feature that needs it.
inline constexpr std::uint32_t kClientCaps = 0;

struct ClientHello {
    std::uint16_t protocol = kHailstoneProtocolVersion;
    std::uint32_t caps = kClientCaps;
    std::uint32_t content_version = 0; // the content this client has; 0 until content versions exist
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
};
// nullopt for a wrong opcode or magic, a protocol of 0, or a short packet; bytes after the known fields are ignored.
std::optional<ServerHello> decode_server_hello(const AppPacket& p);
AppPacket encode(const ServerHello& v); // server direction, for tests

} // namespace hailstone::net
