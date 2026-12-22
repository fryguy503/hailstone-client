#pragma once

// What a headless box does with each opcode it receives (Hailstone's own; docs/research/headless-boxes.md, "What is
// forwarded" and "Catch-up log"): whether the display is sent it, and how the catch-up log keeps it. The decisions
// are tools/data/forwarding_rof2.txt's, generated into forwarding_rof2.inc by tools/gen_forwarding.py, which
// refuses an opcode with none. A wire value the table does not know (a server extension, a plugin's opcode) is
// unknown: forwarded and kept for the whole login.

#include <cstdint>

#include "net/opcodes.h"

namespace hailstone::net {

enum class ForwardClass : std::uint8_t {
    State,        // changes what the display shows: forwarded attached or not
    Presentation, // text, sounds and effects alone: forwarded only while attached, never logged
    Local,        // the box's own business (the world's login and character select, zone changes): never sent
    Sent,         // only the client sends it; one that arrives anyway goes as Unknown
    Unknown,      // not classified: forwarded, kept for the whole login
    Unused,       // no wire value in RoF2: never arrives
};

enum class LogScope : std::uint8_t {
    None,  // not logged
    Login, // kept for the whole login
    Zone,  // cleared at a zone change
};

enum class LogPolicy : std::uint8_t {
    None,   // not logged
    Keep,   // every packet
    Latest, // the newest per LogKey
    Drop,   // forwarded live, not logged (transactions, window replies)
    Live,   // not logged: made again from the box's live state at the catch-up
};

enum class LogKey : std::uint8_t {
    None,
    Connection,  // one for the connection
    Spawn,       // per spawn
    SpawnType,   // per spawn and appearance type
    SpawnSlot,   // per spawn and wear slot
    XTargetSlot, // per extended target slot
};

struct ForwardRule {
    ForwardClass cls = ForwardClass::Unknown;
    LogScope scope = LogScope::Login;
    LogPolicy log = LogPolicy::Keep;
    LogKey key = LogKey::None;
    bool operator==(const ForwardRule&) const = default;
};

// The rule for an opcode, and for a wire value as received (net::from_wire's opcode; unknown for one the table does
// not know).
const ForwardRule& forward_rule(Op op);
ForwardRule forward_rule_for_wire(std::uint16_t wire);

// Whether the box sends a received packet of this rule to the display, attached or not.
bool forwarded(const ForwardRule& rule, bool attached);

} // namespace hailstone::net
