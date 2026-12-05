#include "net/game_connection.h"

#include "core/log.h"
#include "net/zone_compatibility_packets.h"

namespace hailstone::net {

void GameConnection::report_zone_view_distances(const ZoneViewDistances& settings) {
    if (in_zone_before_exit() && !zone_change_pending_ && settings.actor_far_clip && settings.zone_far_clip)
        send_zone(encode_zone_view_distances(settings));
}

bool GameConnection::handle_zone_compatibility(const AppPacket& p) {
    if (p.opcode != kOpZoneSpellRequirements && p.opcode != kOpZoneSpellChecksums) return false;
    if (zone_exit_ != ZoneExit::None ||
        (state_ != ConnectionState::ZoneEntering && state_ != ConnectionState::InZone)) return true;

    if (p.opcode == kOpZoneSpellRequirements) {
        if (auto requirements = decode_zone_spell_requirements(p); requirements && spell_requirements_ != requirements) {
            const auto actual = spell_table_->assoc_file_crc();
            const auto expected = requirements->expected_association_crc;
            if (expected && expected != actual &&
                (!spell_requirements_ || spell_requirements_->expected_association_crc != expected)) {
                log::warn("Zone spell requirements differ from the local association file (expected {:08x}, local {:08x})",
                          expected, actual);
            }
            spell_requirements_ = std::move(*requirements);
        }
        return true;
    }

    if (const auto checksums = decode_zone_spell_checksums(p)) {
        std::vector<std::uint32_t> mismatches;
        for (std::uint32_t id = 0; id <= kZoneSpellChecksumMaxId; ++id)
            if ((*checksums)[id] != spell_table_->spell_crc(id)) mismatches.push_back(id);
        send_zone(encode_zone_spell_mismatches(mismatches));
    }
    return true;
}

} // namespace hailstone::net
