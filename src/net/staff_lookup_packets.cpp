#include "net/staff_lookup_packets.h"

#include <algorithm>
#include <cmath>

#include "net/packet_io.h"

namespace hailstone::net {

namespace {

constexpr std::size_t kNameBytes = 64;
constexpr std::size_t kLookupBytes = 152;
constexpr std::size_t kEmoteBytes = 512;

bool valid_field(std::string_view value, std::size_t bytes) {
    return !value.empty() && value.size() < bytes && std::ranges::none_of(value, [](unsigned char c) {
        return c < 32 || c == 127;
    });
}

bool valid_emote(std::string_view message) {
    // Some receiving paths interpret percent markers again when rendering an announcement.
    return valid_field(message, kEmoteBytes) && message.find('%') == std::string_view::npos;
}

std::optional<AppPacket> encode_staff_emote(Op op, std::string_view message) {
    if (!valid_emote(message)) return std::nullopt;
    ByteWriter writer;
    writer.fixed_string(message, kEmoteBytes);
    return make_packet(op, std::move(writer));
}

} // namespace

std::optional<AppPacket> encode_staff_player_lookup(std::string_view target, std::string_view requester) {
    if (!valid_field(target, kNameBytes) || !valid_field(requester, kNameBytes)) return std::nullopt;
    ByteWriter writer;
    writer.fixed_string(target, kNameBytes);
    writer.fixed_string(requester, kNameBytes);
    writer.zeros(kLookupBytes - 2 * kNameBytes);
    return make_packet(Op::GMFind, std::move(writer));
}

std::optional<StaffLookupReply> decode_staff_lookup_reply(const AppPacket& packet) {
    if (!is_op(packet, Op::GMFind) || packet.data.size() != kLookupBytes) return std::nullopt;
    return detail::decode_with(packet, [](ByteReader& reader) {
        StaffLookupReply reply;
        reply.target = reader.fixed_string(kNameBytes);
        reply.requester = reader.fixed_string(kNameBytes);
        const auto success = reader.le<std::uint32_t>();
        reply.zone = reader.le<std::uint32_t>();
        reply.x = reader.f32();
        reply.y = reader.f32();
        reply.z = reader.f32();
        reader.skip(4);
        if (!valid_field(reply.target, kNameBytes) || !valid_field(reply.requester, kNameBytes) || success > 1 ||
            !std::isfinite(reply.x) || !std::isfinite(reply.y) || !std::isfinite(reply.z))
            throw std::out_of_range("invalid staff lookup result");
        reply.found = success == 1;
        return reply;
    });
}

AppPacket encode_staff_servers(std::uint32_t requester) {
    ByteWriter writer;
    writer.le(requester);
    return make_packet(Op::GMServers, std::move(writer));
}

std::optional<AppPacket> encode_staff_corpse_search(std::string_view name) {
    if (!valid_field(name, kNameBytes)) return std::nullopt;
    ByteWriter writer;
    writer.zeros(kNameBytes);
    writer.fixed_string(name, kNameBytes);
    writer.le<std::uint32_t>(0);
    return make_packet(Op::GMSearchCorpse, std::move(writer));
}

std::optional<StaffCorpseResult> decode_staff_corpse_result(const AppPacket& packet) {
    if (!is_op(packet, Op::GMSearchCorpse) || packet.data.size() != 2 * kNameBytes + sizeof(std::uint32_t))
        return std::nullopt;
    return detail::decode_with(packet, [](ByteReader& reader) {
        reader.skip(kNameBytes);
        StaffCorpseResult result;
        result.character = reader.fixed_string(kNameBytes);
        result.zone = reader.le<std::uint32_t>();
        if (!valid_field(result.character, kNameBytes) || result.zone == 0)
            throw std::out_of_range("invalid corpse search result");
        return result;
    });
}

std::optional<AppPacket> encode_staff_zone_emote(std::string_view message) {
    return encode_staff_emote(Op::GMEmoteZone, message);
}

std::optional<AppPacket> encode_staff_world_emote(std::string_view message) {
    return encode_staff_emote(Op::GMEmoteWorld, message);
}

std::optional<std::string> staff_world_emote_command(std::string_view message) {
    if (!valid_emote(message)) return std::nullopt;
    // World announcements use the zone server's role-checked command route.
    return "#emote world 0 " + std::string(message);
}

AppPacket encode_staff_tell_toggle(bool receive) {
    ByteWriter writer;
    writer.zeros(kNameBytes);
    writer.le<std::uint32_t>(receive ? 1 : 0);
    return make_packet(Op::GMToggle, std::move(writer));
}

} // namespace hailstone::net
