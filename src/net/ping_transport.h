#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "net/packet_io.h"

namespace hailstone::net {

// Hailstone zone extension. Only the server supplies the sender for a relayed ping.
inline constexpr std::uint16_t kOpHailstonePing = 0x1447;
inline constexpr std::size_t kPingMaxPayload = 180;

struct PingRelay {
    std::string sender;
    std::string payload;
};

namespace detail {

inline constexpr std::uint32_t kPingMagic = 0x47505348; // HSPG
inline constexpr std::uint16_t kPingVersion = 1;
inline constexpr std::size_t kPingHeaderSize = 8;
inline constexpr std::size_t kPingMaxSender = 63;
enum class PingAction : std::uint16_t { Subscribe = 1, Unsubscribe = 2, Send = 3, Relay = 4 };

inline bool ping_sender_ok(std::string_view name) {
    if (name.empty() || name.size() > kPingMaxSender) return false;
    for (char c : name)
        if (!(c >= 'A' && c <= 'Z') && !(c >= 'a' && c <= 'z')) return false;
    return true;
}

inline bool ping_payload_ok(std::string_view payload) {
    if (payload.empty() || payload.size() > kPingMaxPayload) return false;
    for (char c : payload)
        if (c < ' ' || c > '~') return false;
    return true;
}

inline ByteWriter ping_header(PingAction action, std::size_t body_size = 0) {
    ByteWriter w;
    w.reserve(kPingHeaderSize + body_size);
    w.le(kPingMagic);
    w.le(kPingVersion);
    w.le(static_cast<std::uint16_t>(action));
    return w;
}

} // namespace detail

inline AppPacket encode_ping_subscription(bool on) {
    auto w = detail::ping_header(on ? detail::PingAction::Subscribe : detail::PingAction::Unsubscribe);
    return AppPacket(kOpHailstonePing, w.take());
}

// Invalid fields produce an empty packet. The game layer checks the Beacon fields and roster.
inline AppPacket encode_ping_request(std::string_view payload) {
    if (!detail::ping_payload_ok(payload)) return {};
    auto w = detail::ping_header(detail::PingAction::Send, payload.size() + 1);
    detail::write_cstring(w, payload);
    return AppPacket(kOpHailstonePing, w.take());
}

inline AppPacket encode_ping_relay(std::string_view sender, std::string_view payload) {
    if (!detail::ping_sender_ok(sender) || !detail::ping_payload_ok(payload)) return {};
    auto w = detail::ping_header(detail::PingAction::Relay, sender.size() + payload.size() + 2);
    detail::write_cstring(w, sender);
    detail::write_cstring(w, payload);
    return AppPacket(kOpHailstonePing, w.take());
}

inline std::optional<PingRelay> decode_ping_relay(const AppPacket& p) {
    if (p.opcode != kOpHailstonePing || p.data.size() < detail::kPingHeaderSize + 4 ||
        p.data.size() > detail::kPingHeaderSize + detail::kPingMaxSender + kPingMaxPayload + 2) return std::nullopt;
    PingRelay relay;
    auto valid = detail::decode_with(p, [&](ByteReader& r) {
        if (r.le<std::uint32_t>() != detail::kPingMagic || r.le<std::uint16_t>() != detail::kPingVersion ||
            r.le<std::uint16_t>() != static_cast<std::uint16_t>(detail::PingAction::Relay)) return false;
        relay.sender = r.cstring();
        relay.payload = r.cstring();
        return r.empty() && detail::ping_sender_ok(relay.sender) && detail::ping_payload_ok(relay.payload);
    });
    if (!valid.value_or(false)) return std::nullopt;
    return relay;
}

} // namespace hailstone::net
