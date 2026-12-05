#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "net/packet.h"

namespace hailstone::net {

struct StaffActionNames {
    std::string target;
    std::string staff;
};

struct StaffBecomeNpc {
    std::uint32_t spawn = 0;
    std::int32_t max_level = 0;
};

struct StaffTravel {
    StaffActionNames names;
    std::uint32_t zone = 0;
    float y = 0, x = 0, z = 0;
};

struct StaffZoneReply {
    std::string character;
    std::uint32_t zone = 0;
    float x = 0, y = 0, z = 0, heading = 0;
    std::uint32_t result = 0;
};

bool staff_action_name(std::string_view name);
std::optional<StaffActionNames> decode_staff_kick(const AppPacket& packet);
std::optional<StaffBecomeNpc> decode_staff_become_npc(const AppPacket& packet);
std::optional<StaffTravel> decode_staff_travel(const AppPacket& packet);
std::optional<StaffZoneReply> decode_staff_zone_reply(const AppPacket& packet);

AppPacket encode_staff_kick(std::string_view target, std::string_view staff);
AppPacket encode_staff_delete_corpse(std::string_view corpse, std::string_view staff);
AppPacket encode_staff_become_npc(StaffBecomeNpc value);
AppPacket encode_staff_zone_query(std::string_view character, std::uint32_t zone);
AppPacket encode_staff_zone_safe(std::uint32_t zone);
AppPacket encode_staff_approval(std::string_view character, bool enabled);

} // namespace hailstone::net
