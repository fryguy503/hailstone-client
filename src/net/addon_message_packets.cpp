#include "net/addon_message_packets.h"

#include "core/byte_io.h"
#include "net/packet_io.h"

namespace hailstone::net {

using detail::decode_with;

bool addon_message_name_ok(std::string_view name) {
    if (name.empty() || name.size() > kAddonNameMax) return false;
    for (std::size_t i = 0; i < name.size(); ++i) {
        const char c = name[i];
        const bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        if (!alnum && (i == 0 || (c != '-' && c != '_'))) return false;
    }
    return true;
}

std::optional<AddonMessage> decode_addon_message(const AppPacket& p) {
    if (p.opcode != kOpHailstoneAddonMessage) return std::nullopt;
    auto got = decode_with(p, [](ByteReader& r) -> std::optional<AddonMessage> {
        const std::size_t name_len = r.le<std::uint8_t>();
        if (name_len == 0 || name_len > kAddonNameMax) return std::nullopt;
        const auto name = r.bytes(name_len);
        AddonMessage v;
        v.addon.assign(reinterpret_cast<const char*>(name.data()), name.size());
        if (!addon_message_name_ok(v.addon)) return std::nullopt;
        const std::size_t len = r.le<std::uint16_t>();
        if (len > kAddonPayloadMax || r.remaining() != len) return std::nullopt;
        const auto payload = r.bytes(len);
        v.payload.assign(reinterpret_cast<const char*>(payload.data()), payload.size());
        return v;
    });
    return got ? *got : std::nullopt;
}

std::optional<AppPacket> encode(const AddonMessage& v) {
    if (!addon_message_name_ok(v.addon) || v.payload.size() > kAddonPayloadMax) return std::nullopt;
    ByteWriter w;
    w.reserve(1 + v.addon.size() + 2 + v.payload.size());
    w.le(static_cast<std::uint8_t>(v.addon.size()));
    w.bytes({reinterpret_cast<const std::byte*>(v.addon.data()), v.addon.size()});
    w.le(static_cast<std::uint16_t>(v.payload.size()));
    w.bytes({reinterpret_cast<const std::byte*>(v.payload.data()), v.payload.size()});
    return AppPacket(kOpHailstoneAddonMessage, w.take());
}

} // namespace hailstone::net
