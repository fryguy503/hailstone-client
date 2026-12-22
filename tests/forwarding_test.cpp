// A headless box's forwarding table (net/forwarding.h, generated from tools/data/forwarding_rof2.txt): every RoF2
// opcode has a decision, and the decisions mean what the design says.
#include <doctest/doctest.h>

#include <cstddef>
#include <string>

#include "net/forwarding.h"
#include "net/opcodes.h"

using namespace hailstone;
using namespace hailstone::net;

TEST_CASE("Forwarding: every opcode with a wire value has a decision, and one with none is unused") {
    std::size_t decided = 0;
    for (std::size_t i = 0; i < static_cast<std::size_t>(Op::Count_); ++i) {
        const Op op = static_cast<Op>(i);
        const ForwardRule& r = forward_rule(op);
        CAPTURE(std::string(op_name(op)));
        if (to_wire(op) == 0) {
            CHECK(r.cls == ForwardClass::Unused);
            continue;
        }
        ++decided;
        CHECK(r.cls != ForwardClass::Unused);
        const bool logged = r.log == LogPolicy::Keep || r.log == LogPolicy::Latest;
        switch (r.cls) {
        case ForwardClass::State:
            CHECK(r.scope != LogScope::None);
            CHECK(r.log != LogPolicy::None);
            break;
        case ForwardClass::Unknown:
            CHECK(r.scope == LogScope::Login); // kept for the whole login
            CHECK(r.log == LogPolicy::Keep);
            break;
        default: // presentation, local, sent: never logged
            CHECK(r.scope == LogScope::None);
            CHECK_FALSE(logged);
        }
        CHECK((r.log == LogPolicy::Latest) == (r.key != LogKey::None));
    }
    CHECK(decided > 500);
}

TEST_CASE("Forwarding: what goes to the display, attached and not") {
    const ForwardRule& update = forward_rule(Op::ClientUpdate);
    CHECK(update.cls == ForwardClass::State);
    CHECK(update.scope == LogScope::Zone);
    CHECK(update.log == LogPolicy::Latest);
    CHECK(update.key == LogKey::Spawn);
    CHECK(forwarded(update, false));

    const ForwardRule& chat = forward_rule(Op::ChannelMessage);
    CHECK(chat.cls == ForwardClass::Presentation);
    CHECK_FALSE(forwarded(chat, false));
    CHECK(forwarded(chat, true));

    const ForwardRule& handoff = forward_rule(Op::ZoneServerInfo); // the box's own zone connection
    CHECK(handoff.cls == ForwardClass::Local);
    CHECK_FALSE(forwarded(handoff, true));

    // Timers are made again from live state; the world's state packets are kept for the login.
    CHECK(forward_rule(Op::Buff).log == LogPolicy::Live);
    CHECK(forward_rule(Op::TimeOfDay).log == LogPolicy::Live);
    CHECK(forward_rule(Op::SendAATable).scope == LogScope::Login);
    CHECK(forward_rule(Op::GuildsList).scope == LogScope::Login);
    CHECK(forward_rule(Op::GuildsList).log == LogPolicy::Keep);
}

TEST_CASE("Forwarding: a wire value the table does not know, or only the client sends, goes as unknown") {
    const ForwardRule unknown{};
    CHECK(forward_rule_for_wire(0) == unknown);
    // A value no RoF2 opcode has: a server extension's or a plugin's.
    std::uint16_t free_value = 0xfffe;
    while (from_wire(free_value) != Op::Unknown) --free_value;
    CHECK(forward_rule_for_wire(free_value) == unknown);
    CHECK(forwarded(forward_rule_for_wire(free_value), false));
    REQUIRE(forward_rule(Op::CastSpell).cls == ForwardClass::Sent);
    CHECK(forward_rule_for_wire(to_wire(Op::CastSpell)) == unknown);
    CHECK(forward_rule_for_wire(to_wire(Op::ClientUpdate)) == forward_rule(Op::ClientUpdate));
}
