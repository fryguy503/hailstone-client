#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "net/packet.h"

namespace hailstone::net {

inline constexpr std::uint16_t kOpZoneAudioSettings = 0x4f05;
inline constexpr std::uint16_t kOpZoneSpellRequirements = 0x6cd0;
inline constexpr std::uint16_t kOpZoneViewDistances = 0x74f4;
inline constexpr std::uint16_t kOpZoneSpellChecksums = 0x7b32;
inline constexpr std::uint32_t kZoneSpellChecksumMaxId = 45000;

struct ZoneAudioSettings {
    bool environment = true;
    bool combat_music = true;
    std::uint32_t realism = 0;
    std::uint32_t music = 0;
    std::uint32_t effects = 0;
};

struct ZoneViewDistances {
    std::uint32_t actor_far_clip = 0;
    std::uint32_t zone_far_clip = 0;
    bool override_avatar_proximity = false;
};

struct SpellRequirementAssociation {
    std::uint32_t group = 0;
    std::uint32_t entry = 0;
    std::vector<std::uint32_t> values;
    bool operator==(const SpellRequirementAssociation&) const = default;
};

struct ZoneSpellRequirements {
    std::uint32_t expected_association_crc = 0;
    std::vector<SpellRequirementAssociation> associations;
    bool operator==(const ZoneSpellRequirements&) const = default;
};

AppPacket encode_zone_audio_settings(const ZoneAudioSettings& settings);
AppPacket encode_zone_view_distances(const ZoneViewDistances& settings);
std::optional<ZoneSpellRequirements> decode_zone_spell_requirements(const AppPacket& p);
std::optional<std::vector<std::uint32_t>> decode_zone_spell_checksums(const AppPacket& p);
AppPacket encode_zone_spell_mismatches(std::span<const std::uint32_t> spell_ids);

} // namespace hailstone::net
