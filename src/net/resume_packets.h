#pragma once

// Zone resume (Hailstorm's client-resume.md sections 4 and 5, change CR1): OP_HailstoneResume 0x1443 (zone -> client)
// and OP_HailstoneResumeRequest 0x1445 (client -> zone). An extension past RoF2, acted on only after a world's
// OP_HailstoneHandshake granted kCapResume (net/handshake_packets.h) to a hello that asked for it; a stock EQEmu server
// sends no handshake and the opcode is then left to the stock path, as before. 0x1444 between them is stock
// OP_GuildRemove and is not one of these.
//
// All fields little-endian. Every packet starts with an 8-byte header {u32 magic; u16 format 1; u16 kind}; a reader
// ignores bytes past the fields it knows, so later formats append. A packet of an unknown format or kind decodes with
// `known` false and is ignored.
//
// OP_HailstoneResume, magic 'HSRS', kinds:
//   1 offer (<= 250 bytes): {u32 flags; u16 silence_ms; u16 window_s; u16 refresh_s; u8 target_count; u8 0;
//     u8 token[96]; targets}, sent after the zone-in, every refresh_s, when the backup changes and after accepted
//   2 move (<= 250): {u32 move_id; u32 flags; u16 deadline_s; u8 target_count; u8 0; u8 token[96]; targets}
//   3 accepted (24): {u32 flags; u32 player_id; u32 resync_id; u32 0}
//   4 refused (<= 83): {u16 reason; u16 retry_ms; u8 has_target; u8 0[3]; target if has_target}
//   5 resync begin (24): {u32 resync_id; u32 scope; u32 reason; u32 spawn_count}
//   6 resync end (20): {u32 resync_id; u32 spawns_sent; u32 id_hash}
// A target is {u8 role (1 owner, 2 backup); u8 host_len (1-63); u16 port; char host[host_len]}, no NUL.
//
// OP_HailstoneResumeRequest, magic 'HSRQ', kinds: 1 hello (exactly 136 bytes, the first application packet on a new
// session): {u32 flags; u16 attempt; u16 0; u32 move_id; f32 x, y, z, heading; u32 target_id; u8 token[96]};
// 2 fence (12): {u32 move_id}; 3 resync request (12): {u32 reason}.
//
// The token (96 bytes, magic 'HSRT', signed by the server) is opaque to the client: it is kept and sent back, never
// read.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "net/packet.h"

namespace hailstone::net {

inline constexpr std::uint16_t kOpHailstoneResume = 0x1443;        // zone -> client
inline constexpr std::uint16_t kOpHailstoneResumeRequest = 0x1445; // client -> zone
inline constexpr std::uint32_t kResumeMagic = 0x53525348;          // "HSRS" on the wire
inline constexpr std::uint32_t kResumeRequestMagic = 0x51525348;   // "HSRQ"
inline constexpr std::uint32_t kResumeTokenMagic = 0x54525348;     // "HSRT", the token's first bytes (the server's)
inline constexpr std::uint16_t kResumeFormat = 1;
inline constexpr std::size_t kResumeTokenSize = 96;
inline constexpr std::size_t kResumeHelloSize = 136;
inline constexpr std::size_t kResumeAcceptedSize = 24;
inline constexpr std::size_t kResumeRefusedMaxSize = 83;
inline constexpr std::size_t kResumeOfferMaxSize = 250; // offer and move
inline constexpr std::size_t kResumeResyncBeginSize = 24;
inline constexpr std::size_t kResumeResyncEndSize = 20;
inline constexpr std::size_t kResumeFenceSize = 12;     // fence and resync request
inline constexpr std::size_t kResumeHostMax = 63;

enum class ResumeKind : std::uint16_t { Offer = 1, Move = 2, Accepted = 3, Refused = 4, ResyncBegin = 5, ResyncEnd = 6 };
enum class ResumeRequestKind : std::uint16_t { Hello = 1, Fence = 2, ResyncRequest = 3 };

inline constexpr std::uint8_t kResumeRoleOwner = 1;
inline constexpr std::uint8_t kResumeRoleBackup = 2;

// Hello flags: why the client is resuming.
inline constexpr std::uint32_t kResumeHelloMove = 1u << 0;
inline constexpr std::uint32_t kResumeHelloSilence = 1u << 1;
inline constexpr std::uint32_t kResumeHelloOutOfSession = 1u << 2;
inline constexpr std::uint32_t kResumeHelloSocketError = 1u << 3;

using ResumeToken = std::array<std::byte, kResumeTokenSize>;

struct ResumeTarget {
    std::uint8_t role = kResumeRoleOwner;
    std::uint16_t port = 0;
    std::string host; // a name or an address literal, 1-63 bytes

    bool operator==(const ResumeTarget&) const = default;
};

// One OP_HailstoneResume. Only the fields of its kind are read; `known` is false for a format or kind this build does
// not know (nothing past the header is read then).
struct ResumePacket {
    std::uint16_t format = kResumeFormat;
    std::uint16_t kind = 0;
    bool known = true;
    std::uint32_t flags = 0;                                    // offer, move, accepted
    std::uint32_t move_id = 0;                                  // move
    std::uint16_t silence_ms = 0, window_s = 0, refresh_s = 0;  // offer
    std::uint16_t deadline_s = 0;                               // move
    ResumeToken token{};                                        // offer, move
    std::vector<ResumeTarget> targets;                          // offer, move (owner first); refused's one, if any
    std::uint32_t player_id = 0;                                // accepted
    std::uint32_t resync_id = 0;                                // accepted, resync begin and end
    std::uint16_t reason = 0, retry_ms = 0;                     // refused
    std::uint32_t scope = 0, resync_reason = 0, spawn_count = 0; // resync begin
    std::uint32_t spawns_sent = 0, id_hash = 0;                 // resync end
};

// nullopt for another opcode, a wrong magic, a packet too short for its kind's fields, or a target whose host is
// empty, longer than 63 bytes or holds a NUL.
std::optional<ResumePacket> decode_resume(const AppPacket& p);
// Server direction, for tests and the probe. A target's host is cut to 63 bytes.
AppPacket encode(const ResumePacket& v);

// OP_HailstoneResumeRequest. `kind` names the fields that count.
struct ResumeRequest {
    std::uint16_t kind = static_cast<std::uint16_t>(ResumeRequestKind::Hello);
    // hello
    std::uint32_t flags = 0;    // kResumeHello*
    std::uint16_t attempt = 1;  // 1, 2, ... for the server's logs
    float x = 0, y = 0, z = 0, heading = 0; // the client's own position, server coordinates
    std::uint32_t target_id = 0;
    ResumeToken token{};
    // hello (the move answered, else 0) and fence
    std::uint32_t move_id = 0;
    // resync request: 1 back from minimized, 2 the frame stalled, 3 an inconsistency
    std::uint32_t reason = 0;
};

// The hello is exactly 136 bytes; a fence and a resync request 12.
AppPacket encode(const ResumeRequest& v);
// The server's reading, for tests and the probe: nullopt for another opcode, magic, format or kind, a hello that is
// not exactly 136 bytes, or a fence or resync request shorter than 12.
std::optional<ResumeRequest> decode_resume_request(const AppPacket& p);

} // namespace hailstone::net
