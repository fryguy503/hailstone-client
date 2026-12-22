#include "net/forwarding.h"

#include <array>
#include <cstddef>

namespace hailstone::net {

namespace {

constexpr ForwardRule kRules[] = {
#define HAILSTONE_FORWARD(name, cls, scope, log, key) \
    {ForwardClass::cls, LogScope::scope, LogPolicy::log, LogKey::key},
#include "net/forwarding_rof2.inc"
#undef HAILSTONE_FORWARD
};
static_assert(std::size(kRules) == static_cast<std::size_t>(Op::Count_));

constexpr ForwardRule kUnknown{};

} // namespace

const ForwardRule& forward_rule(Op op) {
    const auto i = static_cast<std::size_t>(op);
    return i < std::size(kRules) ? kRules[i] : kUnknown;
}

ForwardRule forward_rule_for_wire(std::uint16_t wire) {
    const Op op = from_wire(wire);
    const ForwardRule& rule = forward_rule(op);
    // Not in the table (Op::Unknown, never on the wire) or only the client's: as unknown.
    if (rule.cls == ForwardClass::Unused || rule.cls == ForwardClass::Sent) return kUnknown;
    return rule;
}

bool forwarded(const ForwardRule& rule, bool attached) {
    switch (rule.cls) {
    case ForwardClass::State:
    case ForwardClass::Unknown:
    case ForwardClass::Sent: return true;
    case ForwardClass::Presentation: return attached;
    case ForwardClass::Local:
    case ForwardClass::Unused: return false;
    }
    return true;
}

} // namespace hailstone::net
