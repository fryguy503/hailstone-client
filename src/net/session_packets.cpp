#include "net/session_packets.h"

#include "core/byte_io.h"
#include "net/packet_io.h"
#include "net/settings_packets.h"

namespace hailstone::net {

using detail::decode_with;

std::optional<HailstoneSession> decode_hailstone_session(const AppPacket& p) {
    if (p.opcode != kOpHailstoneSession || p.data.size() < kHailstoneSessionSize) return std::nullopt;
    auto got = decode_with(p, [](ByteReader& r) -> std::optional<HailstoneSession> {
        if (r.le<std::uint32_t>() != kHailstoneSessionMagic || r.le<std::uint16_t>() != kHailstoneSessionFormat)
            return std::nullopt;
        r.skip(2);
        HailstoneSession v;
        v.flags = r.le<std::uint32_t>();
        const auto status = r.le<std::uint16_t>();
        if (v.flags & kServerAccountStatus) {
            if (status > 32767) return std::nullopt;
            v.account_status = status;
        }
        return v;
    });
    return got ? *got : std::nullopt;
}

AppPacket encode(const HailstoneSession& v) {
    ByteWriter w;
    w.le(kHailstoneSessionMagic);
    w.le(kHailstoneSessionFormat);
    w.le<std::uint16_t>(0);
    w.le((v.flags & ~kServerAccountStatus) | (v.account_status ? kServerAccountStatus : 0u));
    w.le<std::uint16_t>(v.account_status.value_or(0));
    w.le<std::uint16_t>(0);
    return AppPacket(kOpHailstoneSession, w.take());
}

} // namespace hailstone::net
