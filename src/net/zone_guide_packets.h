#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <glm/vec3.hpp>

#include "net/packet.h"

namespace hailstone::net {

inline constexpr std::uint16_t kOpFindLocationCatalog = 0x2956;
inline constexpr std::uint16_t kOpFindLocationInit = 0x2a92, kOpFindConnectionsInit = 0x6d6e;
inline constexpr std::uint16_t kOpFindZoneConnections = 0x6a68, kOpZoneGuideData = 0x4ad2;

struct FindLocation {
    std::uint32_t id = 0;
    std::string name, description;
};

struct FindZoneConnection {
    std::uint32_t kind = 0, switch_id = 0, destination = 0, number = 0;
    glm::vec3 point{0};
};

struct ZoneGuideLabel {
    std::int32_t id = 0, value = 0;
    std::string name;
};

struct ZoneGuideExit {
    std::uint32_t destination = 0;
    std::int32_t transfer = -1;
    std::uint32_t expansions = 0;
};

struct ZoneGuideZone {
    std::uint32_t id = 0;
    std::string name;
    std::int32_t classification = -1;
    std::uint32_t min_level = 0, max_level = 0;
    std::vector<ZoneGuideExit> exits;
};

struct ZoneGuideData {
    std::vector<ZoneGuideLabel> classifications, zone_types, transfers;
    std::vector<ZoneGuideZone> zones;
    const ZoneGuideZone* find(std::uint32_t id) const;
};

std::optional<std::vector<FindLocation>> decode_find_location_catalog(const AppPacket& p);
std::optional<std::vector<FindZoneConnection>> decode_find_zone_connections(const AppPacket& p);
std::optional<ZoneGuideData> decode_zone_guide_data(const AppPacket& p);

} // namespace hailstone::net
