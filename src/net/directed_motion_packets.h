#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include <glm/vec3.hpp>

#include "net/packet.h"

namespace hailstone::net {

inline constexpr std::uint16_t kOpSpawnFlingStart = 0x2c01, kOpSpawnArc = 0x7fff;
inline constexpr std::uint16_t kOpApplyPhysicsEffect = 0x7900, kOpRemovePhysicsEffect = 0x5688;
inline constexpr std::uint16_t kOpVehicleTransfer = 0x650e, kOpVehicleTransferError = 0x7776;

struct SpawnArc {
    std::uint32_t spawn_id = 0;
    std::int32_t travel_ms = -1;
    bool collision = true, flag08 = false, no_fall_damage = false;
    float upward_speed = 0.0f; // world units per 50 ms
    glm::vec3 destination{0.0f}; // world order
};
std::optional<std::uint32_t> decode_spawn_fling_start(const AppPacket& p);
std::optional<SpawnArc> decode_spawn_arc(const AppPacket& p);

struct SpawnPhysicsEffect {
    std::uint32_t spell = 0, caster = 0, effect = 0;
    std::int32_t magnitude = 0;
    bool same_effect(const SpawnPhysicsEffect& other) const {
        return spell == other.spell && caster == other.caster && effect == other.effect;
    }
};
struct SpawnPhysicsUpdate {
    std::uint32_t spawn_id = 0;
    SpawnPhysicsEffect effect;
};
std::optional<SpawnPhysicsUpdate> decode_spawn_physics_update(const AppPacket& p);

struct VehicleTransferRequest {
    std::string name;
    std::uint16_t zone = 0, instance = 0;
    glm::vec3 destination{0.0f}; // world order
    float heading = 0.0f;
    bool keep_position = false;
};
std::optional<VehicleTransferRequest> decode_vehicle_transfer_request(const AppPacket& p);
std::optional<AppPacket> encode_board_boat(std::string_view name);

} // namespace hailstone::net
