#pragma once

// OP_HailstoneSelectMessage 0x1446, world -> client, world stream (Hailstorm's hailstone-native.md section 7, slice
// W5-4n; the client half is W5-4nc): a message for the character select, such as why world turned an OP_EnterWorld
// away (the refused second login: the character is still logged in elsewhere). An extension past RoF2, read only
// after a world's OP_HailstoneHandshake granted kCapSelectMessage (net/handshake_packets.h) to a hello that asked for
// it; a stock EQEmu world sends no handshake and never this opcode, and a RoF2 client at character select shows only
// its own fixed strings. World sends it just before the stock OP_ZoneUnavail of the refusal.
// Little-endian, a 12-byte header and the text:
//   {u32 magic 'HSSM'; u16 format (1); u16 reason; u16 flags; u16 text length; char text[length]},
//   the text UTF-8 with no NUL (the server sends at most 480 bytes). Flag bit 0 (kSelectMessageReplacesNext): an
// OP_ZoneUnavail follows for the same refusal, and this text is shown in place of its generic line. A later format
// keeps this header and appends after the text; a reader ignores what it does not know (bytes, flag bits, reasons).

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "net/packet.h"

namespace hailstone::net {

inline constexpr std::uint16_t kOpHailstoneSelectMessage = 0x1446;
inline constexpr std::uint32_t kSelectMessageMagic = 0x4d535348; // "HSSM" on the wire
inline constexpr std::uint16_t kSelectMessageFormat = 1;          // what this build writes; it reads any format >= 1
inline constexpr std::size_t kSelectMessageHeaderSize = 12;
inline constexpr std::size_t kSelectMessageTextMax = 480;         // HAILSTONE_SELECT_MESSAGE_MAX_TEXT; longer is cut
inline constexpr std::uint16_t kSelectMessageReplacesNext = 1u << 0;

// The reasons (HAILSTONE_SELECT_REASON_*). The text is shown whatever the reason; one this build does not know is
// shown the same way.
inline constexpr std::uint16_t kSelectReasonOther = 0;
inline constexpr std::uint16_t kSelectReasonStillOnline = 1; // the character's online lease is held elsewhere

struct SelectMessage {
    std::uint16_t format = kSelectMessageFormat;
    std::uint16_t reason = kSelectReasonOther;
    std::uint16_t flags = 0;
    std::string text; // as shown: see decode_select_message; empty: the client's own line (select_message_text)
};

// nullopt for a wrong opcode or magic, format 0, a packet shorter than its header, or a text length past the end;
// bytes after the text are ignored. The text is made safe to show: a byte that is not part of well-formed UTF-8
// becomes '?', a control character a space, and a text over 480 bytes is cut there (never inside a character).
std::optional<SelectMessage> decode_select_message(const AppPacket& p);
AppPacket encode(const SelectMessage& v); // server direction, for tests

// What the character select shows: the server's text, or the client's own line for the reason when it sent none.
std::string select_message_text(const SelectMessage& v);

} // namespace hailstone::net
