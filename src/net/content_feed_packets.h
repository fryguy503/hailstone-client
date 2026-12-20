#pragma once

// The content feed's packets (docs/protocol/content-feed.md): game data a Hailstorm server's admin edits (strings,
// spells, base data, skill caps, zone names) comes from the server over the client's files, as a transfer of what
// changed since the version the client's cache holds. An extension past RoF2: both opcodes are used only after the
// world's OP_HailstoneHandshake carried kCapContentFeed (net/handshake_packets.h); a stock EQEmu server never sends
// the handshake, so neither opcode is ever sent to one. The same two on the world stream and the zone stream.
// Little-endian.
//
// OP_HailstoneContentRequest 0x1440, client -> server, 36 bytes:
//   {u32 magic 'HSCQ'; u16 format 1; u16 flags 0; u64 have set; u32 have version; u32 want version; u32 first piece;
//    u32 piece count 1-16; u32 reserved 0}.
//   want version is 0 on the first request of a transfer, then the `to` of the transfer being fetched.
// OP_HailstoneContent 0x1441, server -> client, a 40-byte header and then a piece's bytes:
//   {u32 magic 'HSCF'; u16 format 1; u16 kind; u64 set; u32 from; u32 to; u32 piece; u32 pieces; u32 total size;
//    u32 raw size; bytes}.
//   kind 1 piece (part of a transfer), 2 notice ("the content is now `set` at `to`"), 3 restart (the transfer asked
//   for is gone, or the set is not the server's), 4 current (the client is at `to`), 5 reset (a table to clear, which
//   the server sends again). Only a piece has bytes, and a reset its 4.
// Kind 5, reset, only after a handshake that carried kCapLiveTables (net/handshake_packets.h): the header (`set` and
//   `to` the server's set and version, the rest 0), then {u32 tables}, bit 0 the AA table (OP_SendAATable's).
//   A piece is 32768 bytes, the last one the rest; the pieces joined are a zlib stream of raw size bytes.
// The transfer's body, inflated:
//   {u32 magic 'HSCB'; u16 format 1; u16 reserved 0; u64 set; u32 from; u32 to; u32 count; count x record}
//   record: {u8 domain; u8 op (1 upsert, 2 delete); u16 key length; key; u32 payload length (0 for a delete);
//            payload}, sorted by domain.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "net/packet.h"

namespace hailstone::net {

inline constexpr std::uint16_t kOpHailstoneContentRequest = 0x1440;
inline constexpr std::uint16_t kOpHailstoneContent = 0x1441;
inline constexpr std::uint32_t kContentRequestMagic = 0x51435348; // "HSCQ" on the wire
inline constexpr std::uint32_t kContentMagic = 0x46435348;        // "HSCF"
inline constexpr std::uint32_t kContentBodyMagic = 0x42435348;    // "HSCB"
inline constexpr std::uint16_t kContentFormat = 1;
inline constexpr std::size_t kContentRequestSize = 36;
inline constexpr std::size_t kContentHeaderSize = 40;
inline constexpr std::size_t kContentBodyHeaderSize = 28;
inline constexpr std::uint32_t kContentPieceSize = 32768;
inline constexpr std::uint32_t kContentRequestPieces = 16;       // pieces one request may ask for
inline constexpr std::uint32_t kContentMaxRawSize = 128u << 20;  // a transfer inflated; more is refused
// A transfer compressed. The protocol names no bound of its own: zlib's worst case over the raw bound (stored
// blocks: 5 bytes per 16383, and its 6-byte wrapper), rounded up.
inline constexpr std::uint32_t kContentMaxTotalSize = kContentMaxRawSize + (kContentMaxRawSize >> 11) + 64;
inline constexpr std::uint32_t kContentMaxPayload = 60000;       // a row's payload (the server's validation)
inline constexpr std::size_t kContentMaxKey = 64;                // a row's key, in bytes
// The records of one transfer. The protocol names no bound; a stock database's whole copy is about 88,000 rows.
// Without one, a body of the smallest records (9 bytes each, deflating to almost nothing) fills gigabytes.
inline constexpr std::uint32_t kContentMaxRecords = 2000000;

enum class ContentKind : std::uint16_t { Piece = 1, Notice = 2, Restart = 3, Current = 4, Reset = 5 };
inline constexpr std::size_t kContentResetSize = kContentHeaderSize + 4;
// A reset's tables. A bit this build does not know is ignored.
inline constexpr std::uint32_t kContentResetAaTable = 1u << 0;

// The domains this build applies; a record of another is carried and skipped. Policy (6) is the client policy, one
// row of key "1" holding a hailstone.cfg's text (used only with kCapPolicy, net/handshake_packets.h). KitCategories (7)
// are the Fellowship window's campsite categories (key the category id, payload its label). A stock server feeds
// neither.
enum class ContentDomain : std::uint8_t {
    Strings = 1, Spells = 2, BaseData = 3, SkillCaps = 4, Zones = 5, Policy = 6, KitCategories = 7
};
inline constexpr std::string_view kContentPolicyKey = "1";
inline constexpr std::size_t kContentMaxKitCategoryLabel = 64; // the server's validation: 1 to 64 bytes, no line end
inline constexpr std::uint8_t kContentUpsert = 1;
inline constexpr std::uint8_t kContentDelete = 2;

struct ContentRequest {
    std::uint64_t have_set = 0;
    std::uint32_t have_version = 0;
    std::uint32_t want_version = 0;
    std::uint32_t first_piece = 0;
    std::uint32_t piece_count = 1;
};
AppPacket encode(const ContentRequest& v);
// Server direction, for tests. nullopt for a wrong opcode, size, magic or format, or a piece count outside 1-16.
std::optional<ContentRequest> decode_content_request(const AppPacket& p);

struct ContentHeader {
    ContentKind kind = ContentKind::Notice;
    std::uint64_t set = 0;
    std::uint32_t from = 0, to = 0;
    std::uint32_t piece = 0, pieces = 0;
    std::uint32_t total_size = 0, raw_size = 0;
    bool operator==(const ContentHeader&) const = default;
};
struct ContentPacket {
    ContentHeader header;
    std::vector<std::byte> bytes; // a piece's; empty for the other kinds
    std::uint32_t tables = 0;     // a reset's (kContentReset*); 0 for the other kinds
};
// nullopt for a wrong opcode, magic or format, an unknown kind, a short packet, or bytes after the header of a kind
// that has none (a reset has exactly its u32 tables). A piece is checked whole: from <= to, 1 <= pieces, piece < pieces, the sizes within their bounds,
// pieces the count total size makes, and exactly this piece's length of bytes.
std::optional<ContentPacket> decode_content(const AppPacket& p);
// Server direction, for tests.
AppPacket encode(const ContentHeader& header, std::span<const std::byte> bytes = {});
// Server direction, for tests: a reset (kind 5) of `tables` at the server's `set` and `version`.
AppPacket encode_content_reset(std::uint64_t set, std::uint32_t version, std::uint32_t tables);

// The length of piece `piece` of a transfer of `total_size` bytes (0 when it has no such piece).
std::uint32_t content_piece_length(std::uint32_t total_size, std::uint32_t piece);
std::uint32_t content_piece_count(std::uint32_t total_size);

struct ContentRecord {
    std::uint8_t domain = 0;
    std::uint8_t op = kContentUpsert;
    std::string key;
    std::string payload;
    bool operator==(const ContentRecord&) const = default;
};
struct ContentBody {
    std::uint64_t set = 0;
    std::uint32_t from = 0, to = 0;
    std::vector<ContentRecord> records;
};
// A transfer's joined pieces inflated: exactly `raw_size` bytes from the whole stream, or nullopt. Memory grows only
// with what the stream really holds, never by the size it was said to have.
std::optional<std::vector<std::byte>> inflate_content(std::span<const std::byte> compressed, std::uint32_t raw_size);
// A row's key as the protocol writes it: ASCII digits and ':', 1 to kContentMaxKey bytes.
bool content_key_ok(std::string_view key);
// The inflated body, checked whole: nullopt for a wrong magic or format, from > to, a count the bytes cannot hold or
// over kContentMaxRecords, an op other than upsert and delete, a key that is not content_key_ok, a delete with a
// payload, a payload over kContentMaxPayload, records not sorted by domain, or bytes left over. What a key's numbers
// and a payload say is the reader of their domain's to judge (a domain this build does not know is carried as it
// came).
std::optional<ContentBody> read_content_body(std::span<const std::byte> raw);
// A transfer that came as one piece, whole: its header checked, inflated and read, and the body's set, from and to
// the header's. nullopt for anything else.
std::optional<ContentBody> decode_content_transfer(const AppPacket& p);
// Server direction, for tests: the body's bytes, and them deflated.
std::vector<std::byte> encode_content_body(const ContentBody& body);
std::vector<std::byte> deflate_content(std::span<const std::byte> raw);

} // namespace hailstone::net
