#pragma once

// A GameConnection with a small world set up directly (no server), for the MacroQuest tests: the player Tester
// (level 50 cleric) at the origin, a rat, a named NPC, a group mate and four spells in spells_us.txt (Minor Healing,
// Selo's Accelerando, Holy Armor and a discipline, 4498, for the NMS and Triune plugins' timer tables), and two AA
// names in dbstr_us.txt (9001 Innate Strength, 9002 Mystical Shielding).

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <functional>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "core/file_writer.h"
#include "core/game_dir.h"
#include "game/coords.h"
#include "game/mechanics/tables.h"
#include "net/game_connection.h"
#include "net/world_packets.h"
#include "scratch_dir.h"

namespace hailstone::net {

struct GameConnectionTestAccess {
    // State the character sheet is built from: the TLOs' shared character (with_cached_character) is built again
    // on its next read, as a change the test makes through the reference would not be seen otherwise.
    template <class T> static T& touch(GameConnection& c, T& state) {
        c.invalidate_character();
        return state;
    }
    // Synthetic eligibility only; callers still provide their own connection state/player actor.
    static void tracking_skill_fixture(GameConnection& c) {
        c.invalidate_character();
        if (!c.profile_) c.profile_.emplace();
        c.profile_->class_ = 4;
        c.profile_->skills.resize(100); c.profile_->skills[53] = 200;
        // The game files are read-only and may be shared: this connection gets its own, with the caps it needs.
        auto files = std::make_shared<GameFiles>(*c.files_);
        auto tables = std::make_shared<game::mechanics::GameTables>(*files->tables);
        std::string caps;
        for (int level = 1; level <= 100; ++level) caps += "4^53^" + std::to_string(level) + "^250^1\n";
        tables->skill_caps.parse(caps);
        files->tables = std::move(tables);
        c.use_game_files(std::move(files));
    }
    static void enable_quest_discovery(GameConnection& c) { c.zone_ready_ = true; c.hailstone_script_ = true; }
    static bool quest_discovery_requested(const GameConnection& c) { return c.quest_npcs_asked_; }
    static void expire_find_batch(GameConnection& c) { c.expire_find_requests(GameConnection::now_ms() + 10001); }
    static std::size_t find_request_count(const GameConnection& c) { return c.find_requests_.size(); }
    static void expire_tracking_request(GameConnection& c) {
        c.tracking_request_at_ = GameConnection::now_ms() - 10001; c.maintain_tracking();
    }
    static void expire_camp(GameConnection& c) { c.camp_started_ -= std::chrono::seconds(30); }
    static bool has_tracking_request(const GameConnection& c) { return c.tracking_request_.has_value(); }
    static const game::mechanics::GameTables& tables(const GameConnection& c) { return c.tables(); }
    static void replace_spawn(GameConnection& c, const Spawn& spawn) { c.apply_spawn(spawn); }
    static game::WorldState& world(GameConnection& c) { return touch(c, c.world_); }
    static glm::vec3& position(GameConnection& c) { return c.position_; } // the player's own (world coordinates)
    static PlayerStatus& status(GameConnection& c) { return touch(c, c.pstatus_); }
    static game::SpellState& spells(GameConnection& c) { return touch(c, c.spells_); }
    static std::int32_t& drunkenness(GameConnection& c) { return touch(c, c.drunkenness_); }
    static game::GroupState& group(GameConnection& c) { return touch(c, c.group_); }
    static game::GuildState& guild(GameConnection& c) { return c.guild_; }
    static game::RaidState& raid(GameConnection& c) { return touch(c, c.raid_); }
    static GameConnection::Expedition& expedition(GameConnection& c) { return c.expedition_; }
    static GameConnection::Leadership& leadership(GameConnection& c) { return touch(c, c.leadership_); }
    static std::vector<std::pair<std::uint32_t, game::BuffSlot>>& pet_buffs(GameConnection& c) { return c.pet_buffs_; }
    static game::PetState& pets(GameConnection& c) { return c.pets_; }
    static std::vector<game::BandolierSet>& bandolier(GameConnection& c) { return c.bandolier_; }
    static game::Inventory& inventory(GameConnection& c) { return touch(c, c.inventory_); }
    static void refresh_instrument_state(GameConnection& c) { c.refresh_instrument_state(); }
    static void move_item(GameConnection& c, const ItemSlot& from, const ItemSlot& to, std::uint32_t count) {
        c.move_item(from, to, count);
    }
    static std::optional<MerchantSession>& merchant(GameConnection& c) { return c.merchant_; }
    static std::optional<BankSession>& bank(GameConnection& c) { return c.bank_; }
    static std::optional<TradeSession>& trade(GameConnection& c) { return c.trade_; }
    static bool& spell_book_open(GameConnection& c) { return c.spell_book_open_; }
    static std::optional<RespawnWindow>& respawn(GameConnection& c) { return c.respawn_; }
    static std::optional<Confirmation>& confirmation(GameConnection& c) { return c.confirmation_; }
    static bool& respawn_chosen(GameConnection& c) { return c.respawn_chosen_; }
    static game::TaskState& tasks(GameConnection& c) { return c.tasks_; }
    static std::map<std::uint32_t, GameConnection::AltCurrency>& alt_currencies(GameConnection& c) { return c.alt_currencies_; }
    static std::optional<GameConnection::LootSession>& loot(GameConnection& c) { return c.loot_; }
    static std::optional<QuantityRequest>& quantity(GameConnection& c) { return c.quantity_; }
    static bool& combine_pending(GameConnection& c) { return c.combine_pending_; }
    static game::TradeskillState& tradeskill(GameConnection& c) { return c.tradeskill_; }
    static std::uint32_t& training_requested(GameConnection& c) { return c.training_requested_; }
    static int& search_pending(GameConnection& c) { return c.search_pending_; }
    static int& guild_bank_pending(GameConnection& c) { return c.guild_bank_.pending; }
    // A sort job that waits (its next click far off), as one under way between two clicks.
    static void park_item_job(GameConnection& c) {
        GameConnection::ItemJob job;
        job.clicks.push_back({});
        job.next_ms = std::numeric_limits<std::int64_t>::max();
        c.item_job_ = std::move(job);
    }
    static GameConnection::Tribute& tribute(GameConnection& c) { return c.tribute_; }
    static game::BankCoins& bank_coins(GameConnection& c) { return c.bank_coins_; }
    static game::MercManager& merc(GameConnection& c) { return c.merc_; }
    static std::vector<AuraUpdate>& auras(GameConnection& c) { return c.auras_; }
    static std::uint32_t& target_of_target(GameConnection& c) { return c.target_of_target_; }
    static glm::vec3& velocity(GameConnection& c) { return c.velocity_; }
    static bool item_command(GameConnection& c, const std::string& command, const std::string& args) {
        return c.item_command(command, args);
    }
    static void drop_on_doll(GameConnection& c) { c.drop_on_doll(); }
    static void apply_spawn(GameConnection& c, const Spawn& s) { c.apply_spawn(s); }
    // How often the evolving transfer's item list was built, and its pair compared with the snapshots.
    static std::pair<std::uint64_t, std::uint64_t> evolving_cache_work(const GameConnection& c) {
        return {c.evolving_cache_.builds, c.evolving_cache_.checks};
    }
    static game::XTargetState& xtargets(GameConnection& c) { return c.xtargets_; }
    static std::array<std::vector<std::int32_t>, 2>& blocked_buffs(GameConnection& c) { return c.blocked_buffs_; }
    static GameConnection::Aggro& aggro(GameConnection& c) { return c.aggro_; }
    static Coins& coins(GameConnection& c) { return c.coins_; }
    static std::array<std::uint32_t, 4>& cursor_coins(GameConnection& c) { return c.cursor_coins_; }
    static std::optional<PlayerProfile>& profile(GameConnection& c) { return touch(c, c.profile_); }
    static std::string& character(GameConnection& c) { return c.character_; }
    static bool& auto_attack(GameConnection& c) { return c.auto_attack_; }
    static ConnectionState& state(GameConnection& c) { return c.state_; }
    // A zone hand-off as world makes it: the zone's address in answer to OP_EnterWorld (the only state that takes it).
    static void zone_hand_off(GameConnection& c, std::uint16_t port = 9000) {
        c.state_ = ConnectionState::EnteringWorld;
        c.receive_world_packet_for_test(encode(ZoneServerInfo{"127.0.0.1", port}));
    }
    static std::optional<NewZone>& new_zone(GameConnection& c) { return c.new_zone_; }
    static std::vector<ZonePoint>& zone_points(GameConnection& c) { return c.zone_points_; }
    static std::vector<game::Door>& doors(GameConnection& c) { return c.doors_; }
    static std::vector<game::GroundObject>& ground_objects(GameConnection& c) { return c.ground_objects_; }
    static void handle_zone(GameConnection& c, const AppPacket& p) { c.handle_zone(p); }
    static void update_spells_at(GameConnection& c, std::int64_t now) { c.update_spells_at(now); }
    static void finish_zone_in(GameConnection& c) { c.finish_zone_in(); }
    static game::AltAdvState& alt_adv(GameConnection& c) { return touch(c, c.alt_adv_); }
    static void update_usable_gems(GameConnection& c) { c.update_usable_gems(); }
    static void start_scheduled_memorization(GameConnection& c) {
        c.set_mem_.next_time = GameConnection::eq_time() - 1;
        c.set_mem_frame();
    }
    static void memorize_tick(GameConnection& c, std::int64_t now) { c.memorize_tick(now); }
    static void raise_hook_events(GameConnection& c) { c.raise_hook_events(); }
    static game::ClientOptions& client_options(GameConnection& c) { return c.client_options_; }
    static void open_chat_log(GameConnection& c, const std::string& name) { c.open_chat_log(name); }
    static void log_command(GameConnection& c, const std::string& args) { c.log_command(args); }
    // The chat log on the file thread: its open file, putting that in error, and waiting for its lines to be out.
    static std::FILE* chat_log_stream(GameConnection& c) {
        return c.chat_log_written_.empty() ? nullptr : core::file_writer().stream_for_test(c.chat_log_written_);
    }
    static void fail_chat_log(GameConnection& c) {
        if (!c.chat_log_written_.empty()) core::file_writer().fail_for_test(c.chat_log_written_);
    }
    static void flush_chat_log(GameConnection&) {
        core::file_writer().flush();
    }
    static void chat(GameConnection& c, std::string text) { c.chat(ChatEvent::Kind::System, std::move(text)); }
    static std::string& safelock(GameConnection& c) { return c.safelock_; }
    static WorldTicket& ticket(GameConnection& c) { return c.ticket_; }
    static void set_server_rules(GameConnection& c, std::optional<plugin::Rules> r) {
        c.server_rules_ = std::move(r);
        ++c.server_rules_serial_;
    }
    static void update_server_rules(GameConnection& c) { c.update_server_rules(); }
    static void expire_large_dialog(GameConnection& c) {
        if (c.large_dialog_) c.large_dialog_->close_at_ms = GameConnection::now_ms() - 1;
    }
    static void lose_zone_socket(GameConnection& c) {
        if (c.zone_session_) c.zone_session_->simulate_socket_loss();
    }
    static void update_bulk_job(GameConnection& c, std::int64_t now) { c.update_bulk_job(now); }
    static auto& npc_checks(GameConnection& c) { return c.npc_checks_; }
    static void with_character(const GameConnection& c, const std::function<void(game::mechanics::Character&)>& fn) {
        c.with_character(fn);
    }
};

} // namespace hailstone::net

namespace hailstone::mq_test {

// A raid member by name, so a test does not depend on RaidMember's field order.
inline game::RaidMember raid_member(std::string name, std::uint32_t group = 0xffffffff, std::uint8_t class_ = 0,
                                    std::uint8_t level = 0, bool group_leader = false, bool main_assist = false,
                                    bool marker = false) {
    game::RaidMember m;
    m.name = std::move(name);
    m.group = group;
    m.class_ = class_;
    m.level = level;
    m.group_leader = group_leader;
    m.main_assist = main_assist;
    m.marker = marker;
    return m;
}

inline std::string spell_line(std::initializer_list<std::pair<int, std::string>> set) {
    std::vector<std::string> cols(237, "0");
    for (int i = 1; i <= 8; ++i) cols[static_cast<std::size_t>(i)].clear();
    for (const auto& [c, v] : set) cols[static_cast<std::size_t>(c)] = v;
    std::string line;
    for (std::size_t i = 0; i < cols.size(); ++i) line += (i ? "^" : "") + cols[i];
    return line;
}

struct World {
    std::filesystem::path dir;
    std::unique_ptr<GameDir> game;
    std::unique_ptr<net::GameConnection> conn;

    explicit World(const std::string& name, net::ConnectionOptions options = {}) {
        dir = test::unique_temp_path(name); // scratch_dir.h: concurrent test runs share the temp folder
        std::filesystem::create_directories(dir);
        {
            std::ofstream f(dir / "spells_us.txt");
            f << spell_line({{0, "200"}, {1, "Minor Healing"}, {9, "100"}, {13, "1500"}, {17, "0"}, {19, "10"},
                             {83, "1"}, {98, "5"}, {104, "255"}, {105, "1"}, {156, "42"}})
              << "\n";
            f << spell_line({{0, "717"}, {1, "Selo's Accelerando"}, {9, "0"}, {13, "3000"}, {17, "10"}, {83, "1"},
                             {98, "6"}, {154, "1"}})
              << "\n";
            f << spell_line({{0, "11"}, {1, "Holy Armor"}, {13, "2000"}, {17, "270"}, {19, "15"}, {83, "1"}, {98, "5"},
                             {105, "3"}})
              << "\n";
            f << spell_line({{0, "4498"}, {1, "Test Discipline"}, {17, "60"}, {83, "1"}}) << "\n";
            // Spell effects (86.., bases 20..): a mez (SPA 31) and a slow to 70% (SPA 11), detrimental.
            f << spell_line({{0, "3001"}, {1, "Test Mesmerize"}, {17, "8"}, {20, "1"}, {83, "0"}, {86, "31"}}) << "\n";
            f << spell_line({{0, "3002"}, {1, "Test Slow"}, {17, "30"}, {20, "70"}, {83, "0"}, {86, "11"}}) << "\n";
            // A disease counter (SPA 35, base 4) in the second effect slot, after a DoT.
            f << spell_line({{0, "3004"}, {1, "Test Plague"}, {17, "10"}, {20, "-10"}, {21, "4"}, {83, "0"}, {86, "0"},
                             {87, "35"}})
              << "\n";
            // A silence (SPA 96).
            f << spell_line({{0, "3005"}, {1, "Test Silence"}, {17, "5"}, {20, "1"}, {83, "0"}, {86, "96"}}) << "\n";
            // Poison (SPA 36, 3) and curse (116, 2) counters, and a disease effect with a negative base (a cure's).
            f << spell_line({{0, "3006"}, {1, "Test Venom"}, {17, "10"}, {20, "3"}, {21, "2"}, {22, "-5"}, {83, "0"},
                             {86, "36"}, {87, "116"}, {88, "35"}})
              << "\n";
            // A beneficial buff with a corruption counter effect (SPA 369, 1): no debuff.
            f << spell_line({{0, "3007"}, {1, "Test Ward"}, {17, "10"}, {20, "1"}, {83, "1"}, {86, "369"}}) << "\n";
            // An invulnerability (SPA 40), beneficial.
            f << spell_line({{0, "3008"}, {1, "Test Aura"}, {17, "3"}, {20, "1"}, {83, "1"}, {86, "40"}}) << "\n";
            // A bard song (the Bard level, column 111, 1).
            f << spell_line({{0, "3373"}, {1, "Test Chant"}, {13, "1000"}, {17, "3"}, {83, "0"}, {111, "1"}}) << "\n";
        }
        // Two AA names (dbstr type 1), for the tests of hailstone.alt_abilities, and a spell description (type 6) and
        // two spell categories (type 5) for get_spells_data_bulk's.
        std::ofstream(dir / "dbstr_us.txt") << "9001^1^Innate Strength^0^\n9002^1^Mystical Shielding^0^\n"
                                               "3020^6^Heals you for #1 hit points.^0^\n"
                                               "42^5^Heals^0^\n43^5^Direct^0^\n";
        game = std::make_unique<GameDir>(dir);
        options.servers_dir = dir / "servers"; // the character's files stay in the scratch folder
        conn = std::make_unique<net::GameConnection>(*game, options);
        using A = net::GameConnectionTestAccess;
        A::state(*conn) = net::ConnectionState::InZone;
        A::character(*conn) = "Tester";
        net::PlayerProfile prof;
        prof.class_ = 2;
        prof.race = 1;
        prof.level = 50;
        prof.aa_points = 7;
        A::profile(*conn) = prof;
        auto& ps = A::status(*conn);
        ps.hp = 750;
        ps.max_hp = 1000;
        ps.mana = 300;
        ps.max_mana = 1200;
        ps.endurance = 50;
        ps.max_endurance = 100;
        ps.level = 50;
        auto& w = A::world(*conn);
        w.zone_short_name = "qeynos2";
        w.zone_long_name = "North Qeynos";
        w.player_id = 1;
        add(1, "Tester", false, 50, {0, 0, 0});
        add(10, "a_rat01", true, 2, game::server_to_world({30, 40, 0})); // 50 away
        add(11, "Fippy_Darkpaw000", true, 8, game::server_to_world({0, 100, 2}));
        add(12, "Groupie", false, 48, game::server_to_world({0, -20, 0}));
        add(13, "a_rat02", true, 3, game::server_to_world({200, 0, 0}));
        w.spawns[13].is_corpse = true;
        w.target_id = 10;
        auto& sp = A::spells(*conn);
        sp.gems[0].spell = 200;
        sp.gems[1].spell = 11;
        sp.buffs[0].spell = 11;
        sp.buffs[0].tics = 10;
        sp.buffs[0].received_ms = net::GameConnection::now_ms();
        sp.buffs[3].spell = 717;
        sp.buffs[3].tics = 2;
        sp.buffs[3].received_ms = net::GameConnection::now_ms();
        auto& grp = A::group(*conn);
        grp.active = true;
        grp.leader = "Groupie";
        grp.slots[0].name = "Groupie";
        grp.slots[0].level = 48;
        grp.slots[0].main_tank = true;
        grp.slots[1].name = "Tester";
        A::coins(*conn) = {12, 3, 4, 5};
        A::auto_attack(*conn) = true;
        net::Item potion;
        potion.name = "Healing Potion";
        potion.id = 5001;
        potion.stack_count = 5;
        potion.max_stack = 20;
        A::inventory(*conn).put(net::ItemSlot::possessions(net::kSlotGeneral1), potion);
        net::Item bag;
        bag.name = "Small Bag";
        bag.id = 17005;
        bag.item_class = 1;
        bag.bag_slots = 4;
        A::inventory(*conn).put(net::ItemSlot::possessions(net::kSlotGeneral1 + 1), bag);
        net::Item gem;
        gem.name = "Healing Potion";
        gem.id = 5001;
        gem.stack_count = 2;
        gem.max_stack = 20;
        A::inventory(*conn).put(net::ItemSlot::possessions(net::kSlotGeneral1 + 1, 0), gem);
    }
    ~World() {
        conn.reset();
        game.reset();
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    void add(std::uint32_t id, const std::string& name, bool npc, int level, glm::vec3 pos) {
        auto& w = net::GameConnectionTestAccess::world(*conn);
        const bool fresh = !w.spawns.contains(id);
        if (fresh) ++w.spawn_set_serial; // as GameConnection::apply_spawn
        auto& s = w.spawns[id];
        if (fresh) s.incarnation = core::next_process_identity();
        s.id = id;
        s.name = name;
        s.is_npc = npc;
        s.level = static_cast<std::uint8_t>(level);
        s.position = pos;
        s.class_id = npc ? 1 : 2;
        s.race = 1;
        s.hp_percent = npc ? 80 : 100;
    }
};

} // namespace hailstone::mq_test
