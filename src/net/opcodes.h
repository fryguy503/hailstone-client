#pragma once

// RoF2 application opcodes for the world and zone servers. The names are
// EQEmu's (OP_ prefix dropped); the wire values come from stock EQEmu's
// utils/patches/patch_RoF2.conf via tools/gen_opcodes.py → opcodes_rof2.inc. The login
// server uses its own numbering and is not in this table.

#include <cstdint>

namespace hailstone::net {

enum class Op : std::uint16_t {
#define HAILSTONE_OP(name, value) name,
#include "net/opcodes_rof2.inc"
#undef HAILSTONE_OP
    Count_
};

// Wire value of an opcode; 0 when RoF2 has none (the conf lists 0x0000).
std::uint16_t to_wire(Op op);

// Name for a wire value; Op::Unknown when the value is 0 or unmapped. When
// several names share a value, the first one in the conf wins.
Op from_wire(std::uint16_t wire);

// "SendLoginInfo" etc.; "Unknown" for out-of-range values.
const char* op_name(Op op);

// The name a packet's handling has on a profiler's timeline (core/profile.h): "packet ClientUpdate", and one name for
// every value outside the table (Hailstone's own packets too). For the process's life.
const char* packet_mark(std::uint16_t wire);

} // namespace hailstone::net
