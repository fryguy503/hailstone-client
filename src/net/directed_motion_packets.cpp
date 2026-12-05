#include "net/directed_motion_packets.h"

#include <algorithm>
#include <cmath>

#include "net/packet_io.h"

namespace hailstone::net {

namespace {
bool valid_position(const glm::vec3& p) {
    return std::abs(p.x) <= 1000000.0f && std::abs(p.y) <= 1000000.0f && std::abs(p.z) <= 1000000.0f;
}
} // namespace

std::optional<std::uint32_t> decode_spawn_fling_start(const AppPacket& p) {
    if (p.data.size() != 4) return std::nullopt;
    return detail::decode_with(p, [](ByteReader& r) { return r.le<std::uint32_t>(); });
}

std::optional<SpawnArc> decode_spawn_arc(const AppPacket& p) {
    const bool has_spawn = p.opcode == kOpSpawnArc;
    if (p.data.size() != (has_spawn ? 32u : 28u)) return std::nullopt;
    auto arc = detail::decode_with(p, [has_spawn](ByteReader& r) {
        SpawnArc out;
        out.collision = r.le<std::uint32_t>() != 0;
        out.travel_ms = r.le<std::int32_t>();
        out.flag08 = r.le<std::uint8_t>() == 1;
        out.no_fall_damage = r.le<std::uint8_t>() != 0;
        r.skip(2);
        out.upward_speed = r.f32();
        out.destination = {r.f32(), r.f32(), r.f32()};
        if (has_spawn) out.spawn_id = r.le<std::uint32_t>();
        return out;
    });
    if (!arc || !valid_position(arc->destination) || !(arc->upward_speed > 0 && arc->upward_speed <= 80.0f) ||
        arc->travel_ms < -1 || arc->travel_ms > 60000 || (has_spawn && arc->spawn_id == 0)) return std::nullopt;
    return arc;
}

std::optional<SpawnPhysicsUpdate> decode_spawn_physics_update(const AppPacket& p) {
    if (p.data.size() != 20) return std::nullopt;
    return detail::decode_with(p, [](ByteReader& r) {
        SpawnPhysicsUpdate out;
        out.effect.spell = r.le<std::uint32_t>();
        out.effect.caster = r.le<std::uint32_t>();
        out.effect.effect = r.le<std::uint32_t>();
        out.effect.magnitude = r.le<std::int32_t>();
        out.spawn_id = r.le<std::uint32_t>();
        return out;
    });
}

std::optional<VehicleTransferRequest> decode_vehicle_transfer_request(const AppPacket& p) {
    if (p.data.size() != 88) return std::nullopt;
    auto transfer = detail::decode_with(p, [](ByteReader& r) {
        VehicleTransferRequest out;
        out.name = r.fixed_string(64);
        out.zone = r.le<std::uint16_t>();
        out.instance = r.le<std::uint16_t>();
        out.destination = {r.f32(), r.f32(), r.f32()};
        out.heading = r.f32();
        out.keep_position = r.le<std::uint8_t>() != 0;
        return out;
    });
    if (!transfer || transfer->zone == 0 || transfer->name.size() == 64) return std::nullopt;
    if (!transfer->keep_position && (!valid_position(transfer->destination) || !std::isfinite(transfer->heading)))
        return std::nullopt;
    return transfer;
}

std::optional<AppPacket> encode_board_boat(std::string_view name) {
    if (name.size() < 5 || name.size() >= 64 || name.find('\0') != std::string_view::npos) return std::nullopt;
    ByteWriter w;
    w.fixed_string(name, 64);
    return make_packet(Op::BoardBoat, std::move(w));
}

} // namespace hailstone::net
