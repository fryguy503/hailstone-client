#include "net/staff_action_packets.h"

#include <algorithm>
#include <cmath>

#include "net/packet_io.h"

namespace hailstone::net {
namespace {

constexpr std::size_t kNameBytes = 64;

bool valid_coordinate(float value) {
    return std::abs(value) <= 1.0e7f;
}

StaffActionNames read_names(ByteReader& r) {
    return {r.fixed_string(kNameBytes), r.fixed_string(kNameBytes)};
}

AppPacket named_action(Op opcode, std::string_view target, std::string_view staff) {
    ByteWriter w;
    w.fixed_string(target, kNameBytes);
    w.fixed_string(staff, kNameBytes);
    w.le<std::uint8_t>(0);
    return make_packet(opcode, std::move(w));
}

} // namespace

bool staff_action_name(std::string_view name) {
    return !name.empty() && name.size() < kNameBytes && std::ranges::all_of(name, [](unsigned char c) {
        return c > ' ' && c < 0x7f;
    });
}

std::optional<StaffActionNames> decode_staff_kick(const AppPacket& p) {
    if (!is_op(p, Op::GMKick) || p.data.size() != 129) return std::nullopt;
    auto names = detail::decode_with(p, read_names);
    if (!names || !staff_action_name(names->target)) return std::nullopt;
    return names;
}

std::optional<StaffBecomeNpc> decode_staff_become_npc(const AppPacket& p) {
    if (!is_op(p, Op::GMBecomeNPC) || p.data.size() != 8) return std::nullopt;
    return detail::decode_with(p, [](ByteReader& r) {
        return StaffBecomeNpc{r.le<std::uint32_t>(), r.le<std::int32_t>()};
    });
}

std::optional<StaffTravel> decode_staff_travel(const AppPacket& p) {
    if ((!is_op(p, Op::GMGoto) && !is_op(p, Op::GMSummon)) || p.data.size() != 152) return std::nullopt;
    auto travel = detail::decode_with(p, [](ByteReader& r) {
        StaffTravel v;
        v.names = read_names(r);
        r.skip(4);
        v.zone = r.le<std::uint32_t>();
        v.y = r.f32();
        v.x = r.f32();
        v.z = r.f32();
        return v;
    });
    if (!travel || !staff_action_name(travel->names.target) || !staff_action_name(travel->names.staff) ||
        (travel->zone != 0xffffffffu && (travel->zone & 0xffffu) == 0) ||
        !valid_coordinate(travel->x) || !valid_coordinate(travel->y) || !valid_coordinate(travel->z))
        return std::nullopt;
    return travel;
}

std::optional<StaffZoneReply> decode_staff_zone_reply(const AppPacket& p) {
    if (!is_op(p, Op::GMZoneRequest) || p.data.size() != 88) return std::nullopt;
    auto reply = detail::decode_with(p, [](ByteReader& r) {
        StaffZoneReply v;
        v.character = r.fixed_string(kNameBytes);
        v.zone = r.le<std::uint32_t>();
        v.x = r.f32();
        v.y = r.f32();
        v.z = r.f32();
        v.heading = r.f32();
        v.result = r.le<std::uint32_t>();
        return v;
    });
    if (!reply || !staff_action_name(reply->character) ||
        (reply->result == 1 && (!valid_coordinate(reply->x) || !valid_coordinate(reply->y) ||
                                !valid_coordinate(reply->z) || !std::isfinite(reply->heading))))
        return std::nullopt;
    return reply;
}

AppPacket encode_staff_kick(std::string_view target, std::string_view staff) {
    return named_action(Op::GMKick, target, staff);
}

AppPacket encode_staff_delete_corpse(std::string_view corpse, std::string_view staff) {
    return named_action(Op::GMDelCorpse, corpse, staff);
}

AppPacket encode_staff_become_npc(StaffBecomeNpc value) {
    ByteWriter w;
    w.le(value.spawn);
    w.le(value.max_level);
    return make_packet(Op::GMBecomeNPC, std::move(w));
}

AppPacket encode_staff_zone_query(std::string_view character, std::uint32_t zone) {
    ByteWriter w;
    w.fixed_string(character, kNameBytes);
    w.le(zone);
    w.zeros(20);
    return make_packet(Op::GMZoneRequest, std::move(w));
}

AppPacket encode_staff_zone_safe(std::uint32_t zone) {
    ByteWriter w;
    w.le(zone);
    return make_packet(Op::GMZoneRequest2, std::move(w));
}

AppPacket encode_staff_approval(std::string_view character, bool enabled) {
    ByteWriter w;
    w.fixed_string(character, kNameBytes);
    w.le<std::uint32_t>(enabled ? 1 : 0);
    return make_packet(Op::GMApproval, std::move(w));
}

} // namespace hailstone::net
