#include "net/zone_compatibility_packets.h"

#include <algorithm>
#include <stdexcept>

#include "net/packet_io.h"

namespace hailstone::net {

AppPacket encode_zone_audio_settings(const ZoneAudioSettings& settings) {
    ByteWriter w;
    w.le<std::uint8_t>(settings.environment);
    w.le<std::uint8_t>(settings.combat_music);
    w.zeros(2);
    w.le(std::min(settings.realism, 100u));
    w.le(std::min(settings.music, 100u));
    w.le(std::min(settings.effects, 100u));
    return {kOpZoneAudioSettings, w.take()};
}

AppPacket encode_zone_view_distances(const ZoneViewDistances& settings) {
    ByteWriter w;
    w.le(settings.actor_far_clip);
    w.le(settings.zone_far_clip);
    w.le<std::uint8_t>(settings.override_avatar_proximity);
    w.zeros(3);
    return {kOpZoneViewDistances, w.take()};
}

std::optional<ZoneSpellRequirements> decode_zone_spell_requirements(const AppPacket& p) {
    if (p.opcode != kOpZoneSpellRequirements || p.data.size() < 8) return std::nullopt;
    return detail::decode_with(p, [](ByteReader& r) {
        ZoneSpellRequirements requirements;
        requirements.expected_association_crc = r.le<std::uint32_t>();
        const auto group_count = r.le<std::uint32_t>();
        if (group_count > r.remaining() / 8) throw std::out_of_range("invalid requirement group count");
        for (std::uint32_t group_index = 0; group_index < group_count; ++group_index) {
            const auto group = r.le<std::uint32_t>();
            const auto entry_count = r.le<std::uint32_t>();
            if (entry_count > r.remaining() / 8) throw std::out_of_range("invalid requirement entry count");
            for (std::uint32_t entry_index = 0; entry_index < entry_count; ++entry_index) {
                SpellRequirementAssociation entry;
                entry.group = group;
                entry.entry = r.le<std::uint32_t>();
                const auto value_count = r.le<std::uint32_t>();
                if (value_count > r.remaining() / 4) throw std::out_of_range("invalid requirement value count");
                entry.values.reserve(value_count);
                for (std::uint32_t i = 0; i < value_count; ++i) entry.values.push_back(r.le<std::uint32_t>());
                requirements.associations.push_back(std::move(entry));
            }
        }
        if (r.remaining()) throw std::out_of_range("trailing requirement data");
        return requirements;
    });
}

std::optional<std::vector<std::uint32_t>> decode_zone_spell_checksums(const AppPacket& p) {
    constexpr std::size_t count = kZoneSpellChecksumMaxId + 1;
    if (p.opcode != kOpZoneSpellChecksums || p.data.size() != count * sizeof(std::uint32_t)) return std::nullopt;
    return detail::decode_with(p, [](ByteReader& r) {
        std::vector<std::uint32_t> checksums(count);
        for (auto it = checksums.rbegin(); it != checksums.rend(); ++it) *it = r.le<std::uint32_t>();
        return checksums;
    });
}

AppPacket encode_zone_spell_mismatches(std::span<const std::uint32_t> spell_ids) {
    std::uint32_t bit_count = 0;
    for (auto id : spell_ids)
        if (id <= kZoneSpellChecksumMaxId) bit_count = std::max(bit_count, id + 1);

    const auto word_count = (bit_count + 63u) / 64u;
    std::vector<std::uint64_t> words(word_count);
    for (auto id : spell_ids)
        if (id < bit_count) words[id / 64u] |= std::uint64_t{1} << (id % 64u);

    ByteWriter w;
    w.le(bit_count);
    w.le(word_count);
    for (auto word : words) w.le(word);
    return {kOpZoneSpellChecksums, w.take()};
}

} // namespace hailstone::net
