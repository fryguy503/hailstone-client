#pragma once

// The game-side parsers in tests/fuzz_decoders.inc (HAILSTONE_FUZZ_GAME_DECODER) take the bytes as a span or text.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "app/nameplate_manager_settings.h"
#include "game/bank_snapshot.h"
#include "game/barter.h"
#include "game/character_import.h"
#include "game/group.h"
#include "game/mercenary.h"
#include "game/missiles.h"
#include "game/pings.h"
#include "game/social.h"
#include "game/spells.h"
#include "game/tracking.h"
#include "game/world_state.h"
#include "game/zoning.h"

namespace hailstone::app::nameplates {
std::optional<SettingsData> decode_legacy_crest_lua(std::string_view text);
}

namespace hailstone::game {

// spell_text_hit_report over the bytes as text, on the NonMelee type (283) that takes both hit and heal forms.
inline auto fuzz_spell_text_hit_report(std::string_view text) { return spell_text_hit_report(text, 283); }

inline auto fuzz_legacy_crest_profile(std::string_view text) {
    return app::nameplates::decode_legacy_crest_lua(text);
}

// The zone relay supplies the sender. Exercise the untrusted marker body independently.
inline auto fuzz_ping(std::string_view text) {
    struct Party {
        WorldState world;
        GroupState group;
        RaidState raid;
        SocialState social;

        Party() {
            world.player_id = 12;
            auto& peer = world.spawns[88];
            peer.id = 88;
            peer.incarnation = 1;
            peer.name = "Lyra";
            group.add(peer.name, 50, false, "");
            RaidMember member;
            member.name = peer.name;
            raid.add(member);
            raid.active = true;
        }
    };
    static const Party party;
    return pings::decode("Lyra", text, 5, 9, party.world, party.group, party.raid, party.social);
}

inline auto fuzz_character_import(std::string_view text) {
    const CharacterImportInput source{{CharacterImportFileKind::Settings, "Fuzz_Main.ini"}, std::string(text)};
    const std::span sources(&source, 1);
    CharacterImportFiles current;
    for (const auto& path : character_import_destinations(sources)) current.emplace(path, std::nullopt);
    const auto plan = plan_character_import(sources, current);
    std::vector<std::size_t> selected;
    for (std::size_t i = 0; i < plan.rows.size(); ++i) selected.push_back(i);
    std::string error;
    return select_character_import(plan, current, selected, false, error);
}

// The mercenary handlers report through MercHooks; these ignore every call.
struct FuzzMercHooks : MercHooks {
    void chat(const std::string&, std::int32_t) override {}
    void event(std::uint32_t, std::int32_t) override {}
    void send(std::uint16_t, std::vector<std::uint8_t>) override {}
    void debug_log(const std::string&) override {}
    bool find_window(const char*) override { return false; }
    void hide_window(const char*) override {}
    void store_window_visibility(const char*) override {}
    void report_upkeep_charged(std::uint8_t) override {}
    void report_upkeep_waived() override {}
    std::uint32_t tick_count() override { return 0; }
    std::uint32_t fast_time() override { return 0; }
    void confirm(std::uint32_t, std::int32_t, std::int32_t) override {}
};

// OP_MercenaryDataResponse / OP_MercenaryDataUpdate: variable-length lists with nested stance lists.
inline bool fuzz_merc_data_response(std::span<const std::uint8_t> packet) {
    MercManager m;
    FuzzMercHooks h;
    merc_handle_data_response(m, packet, h);
    return true;
}

inline bool fuzz_merc_data_update(std::span<const std::uint8_t> packet) {
    MercManager m;
    FuzzMercHooks h;
    merc_handle_data_update(m, packet, h);
    return true;
}

// The tracking reply, as a ranger with /tracksort 1 (names A..Z) so the sort runs too.
inline bool fuzz_tracking_list(std::span<const std::uint8_t> data) {
    TrackList list{};
    return set_tracking_list(list, data, true, 1, [](const std::string& s) { return s; });
}

} // namespace hailstone::game

namespace hailstone::fuzz_game {

template <typename R> void feed(R (*fn)(std::span<const std::byte>), std::span<const std::byte> d) { (void)fn(d); }

template <typename R> void feed(R (*fn)(std::span<const std::uint8_t>), std::span<const std::byte> d) {
    (void)fn(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(d.data()), d.size()));
}

template <typename R> void feed(R (*fn)(std::string_view), std::span<const std::byte> d) {
    (void)fn(std::string_view(reinterpret_cast<const char*>(d.data()), d.size()));
}

} // namespace hailstone::fuzz_game
