#include "net/handshake_packets.h"

#include "net/packet_io.h"

namespace hailstone::net {

using detail::decode_with;

void write_client_hello(ByteWriter& w, const ClientHello& v) {
    w.le(kHailstoneHandshakeMagic);
    w.le(v.protocol);
    w.le<std::uint16_t>(0);
    w.le(v.caps);
    w.le(v.content_version);
    // The last byte stays a NUL, so the server's C-string read ends inside the field.
    w.fixed_string(std::string_view(v.build).substr(0, kClientHelloBuildSize - 1), kClientHelloBuildSize);
}

std::optional<ClientHello> read_client_hello(ByteReader& r) {
    if (r.le<std::uint32_t>() != kHailstoneHandshakeMagic) return std::nullopt;
    ClientHello v;
    v.protocol = r.le<std::uint16_t>();
    r.skip(2);
    v.caps = r.le<std::uint32_t>();
    v.content_version = r.le<std::uint32_t>();
    v.build = r.fixed_string(kClientHelloBuildSize);
    if (v.protocol == 0) return std::nullopt;
    return v;
}

std::optional<ServerHello> decode_server_hello(const AppPacket& p) {
    if (p.opcode != kOpHailstoneHandshake) return std::nullopt;
    auto got = decode_with(p, [](ByteReader& r) -> std::optional<ServerHello> {
        if (r.le<std::uint32_t>() != kHailstoneHandshakeMagic) return std::nullopt;
        ServerHello v;
        v.protocol = r.le<std::uint16_t>();
        v.min_client_protocol = r.le<std::uint16_t>();
        v.caps = r.le<std::uint32_t>();
        if (v.protocol == 0) return std::nullopt;
        if (r.remaining() >= kServerHelloContentSize - kServerHelloSize) {
            v.content_version = r.le<std::uint32_t>();
            r.skip(4);
            v.content_set_id = r.le<std::uint64_t>();
        }
        return v;
    });
    return got ? *got : std::nullopt;
}

AppPacket encode(const ServerHello& v, bool content_fields) {
    ByteWriter w;
    w.le(kHailstoneHandshakeMagic);
    w.le(v.protocol);
    w.le(v.min_client_protocol);
    w.le(v.caps);
    if (content_fields) {
        w.le(v.content_version);
        w.le<std::uint32_t>(0);
        w.le(v.content_set_id);
    }
    return AppPacket(kOpHailstoneHandshake, w.take());
}

} // namespace hailstone::net
