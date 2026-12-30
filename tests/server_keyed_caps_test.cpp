// What the server keys by ids or names of its own choosing stays bounded: per spawn the client knows (and forgotten
// with it), per window that asked, or under a generous cap well above anything a server legitimately sends.

#include <doctest/doctest.h>

#include <algorithm>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "game/bazaar.h"
#include "game/spells.h"
#include "game/tasks.h"
#include "core/byte_io.h"
#include "manual_clock.h"
#include "mock_server/harness.h"
#include "net/augment_packets.h"
#include "net/chat_server.h"
#include "net/group_packets.h"
#include "net/market_packets.h"
#include "net/ping_transport.h"
#include "net/settings_packets.h"
#include "net/social_packets.h"
#include "net/spell_packets.h"
#include "net/task_packets.h"
#include "net/tribute_packets.h"

using namespace hailstone;
using namespace hailstone::net;
using namespace hailstone::test;

namespace {

constexpr std::uint32_t kKnown = 50;
constexpr std::uint16_t kUnknown = 4321;
constexpr std::string_view kPingBody = "1 0 2 0 87 87 0 3 4.00 5.00 6.00";

// A reliable marker lets the mock check even an empty list of requests without waiting on a timeout.
void check_ping_packets(Rig& rig, std::initializer_list<AppPacket> expected) {
    const auto& log = rig.server.zone_log;
    const auto before = MockEqServer::count(log, Op::RandomReq);
    rig.conn.send_zone_packet(encode_random_request(0, 100));
    REQUIRE(rig.until([&] { return MockEqServer::count(log, Op::RandomReq) == before + 1; }));
    auto next = expected.begin();
    for (const auto& packet : log) {
        if (packet.opcode != kOpHailstonePing) continue;
        REQUIRE(next != expected.end());
        CHECK(packet.data == next->data);
        ++next;
    }
    CHECK(next == expected.end());
}

bool add_known(Rig& rig) {
    rig.server.add_spawn(make_spawn("Known", kKnown, 0, 1, 10.0f, 10.0f, 3.0f, 0.0f));
    return rig.until([&] { return rig.conn.world().spawns.count(kKnown) == 1; });
}

AppPacket select_tribute(Op op, std::uint32_t id, const std::string& text) {
    ByteWriter w;
    if (op == Op::SelectTribute) {
        w.le(std::uint32_t{0}); // the spawn id
        w.le(id);
        w.fixed_string(text, text.size() + 1);
    } else { // guild: u32 id, 8 bytes, the text
        w.le(id);
        w.le(std::uint32_t{0});
        w.le(std::uint32_t{0});
        w.fixed_string(text, text.size() + 1);
    }
    return AppPacket(to_wire(op), w.take());
}

} // namespace

TEST_CASE("native pings: only an offered and enabled zone relay may carry markers") {
    Rig rig;
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    const auto offer = encode(HailstoneSettings{kServerPingRelay});
    const auto incoming = encode_ping_relay("Kael", kPingBody);
    CHECK(conn.send_ping(kPingBody) == "idle");
    conn.set_ping_sharing(true);
    conn.receive_zone_packet_for_test(encode(HailstoneSettings{kServerGroupVitals}));
    CHECK(conn.ping_status() == "unavailable");
    CHECK(conn.send_ping(kPingBody) == "unavailable");
    conn.receive_zone_packet_for_test(incoming);
    CHECK_FALSE(conn.poll_ping());
    check_ping_packets(rig, {});

    rig.server.zone.send_reliable(offer);
    REQUIRE(rig.until([&] { return conn.ping_status() == "ready"; }));
    conn.receive_zone_packet_for_test(offer);
    CHECK(conn.send_ping("bad\ntext") == "invalid payload");
    REQUIRE(conn.send_ping(kPingBody).empty());
    conn.receive_zone_packet_for_test(encode_ping_relay(conn.character_name(), kPingBody));
    conn.receive_zone_packet_for_test(incoming);
    conn.receive_zone_packet_for_test(encode_ping_relay("KAEL", kPingBody));
    conn.set_ping_sharing(true); // a repeated selection keeps the inbox and sends no extra subscribe
    const auto received = conn.poll_ping();
    REQUIRE(received);
    CHECK(received->sender == "Kael");
    CHECK(received->payload == kPingBody);
    CHECK_FALSE(conn.poll_ping());

    conn.receive_zone_packet_for_test(incoming);
    conn.set_ping_sharing(false);
    conn.receive_zone_packet_for_test(incoming);
    CHECK(conn.ping_status() == "idle");
    CHECK(conn.send_ping(kPingBody) == "idle");
    CHECK_FALSE(conn.poll_ping());
    check_ping_packets(rig, {encode_ping_subscription(true), encode_ping_request(kPingBody),
                             encode_ping_subscription(false)});
}

TEST_CASE("native pings: withdrawal and zoning retire both the old subscription and unread markers") {
    Rig rig;
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    const auto offer = encode(HailstoneSettings{kServerPingRelay});
    const auto stale = encode_ping_relay("Kael", kPingBody);
    conn.receive_zone_packet_for_test(offer);
    CHECK(conn.ping_status() == "idle");
    conn.set_ping_sharing(true);
    REQUIRE(conn.ping_status() == "ready");
    check_ping_packets(rig, {encode_ping_subscription(true)});
    conn.receive_zone_packet_for_test(stale);

    SUBCASE("the server withdraws permission and later offers it again") {
        rig.server.zone.send_reliable(encode(HailstoneSettings{}));
        REQUIRE(rig.until([&] { return conn.ping_status() == "unavailable"; }));
        CHECK(conn.send_ping(kPingBody) == "unavailable");
        conn.receive_zone_packet_for_test(stale);
        check_ping_packets(rig, {encode_ping_subscription(true)}); // no opcode after permission is withdrawn
        conn.receive_zone_packet_for_test(offer);
    }
    SUBCASE("the new zone requires a fresh offer and a new choice to share") {
        rig.server.request_zone_change(1, 20.0f, 10.0f, 3.0f);
        REQUIRE(rig.until([&] { return rig.server.zone_entries == 2 && conn.state() == ConnectionState::InZone; }));
        CHECK(conn.ping_status() == "idle");
        SUBCASE("the roster arrives first") {
            conn.set_ping_sharing(true);
            CHECK(conn.send_ping(kPingBody) == "unavailable");
            check_ping_packets(rig, {encode_ping_subscription(true)});
            conn.receive_zone_packet_for_test(offer);
        }
        SUBCASE("the offer arrives first") {
            conn.receive_zone_packet_for_test(offer);
            CHECK(conn.send_ping(kPingBody) == "idle");
            conn.receive_zone_packet_for_test(stale);
            check_ping_packets(rig, {encode_ping_subscription(true)});
            conn.set_ping_sharing(true);
        }
    }
    REQUIRE(conn.ping_status() == "ready");
    CHECK_FALSE(conn.poll_ping());
    check_ping_packets(rig, {encode_ping_subscription(true), encode_ping_subscription(true)});
    rig.server.zone.send_reliable(encode_ping_relay("Mira", kPingBody));
    std::optional<GameConnection::PingMessage> fresh;
    REQUIRE(rig.until([&] { return (fresh = conn.poll_ping()).has_value(); }));
    CHECK(fresh->sender == "Mira");
}

TEST_CASE("native pings: an unread relay inbox keeps at most 32 messages in order") {
    Rig rig;
    REQUIRE(rig.to_zone());
    rig.conn.set_ping_sharing(true);
    rig.conn.receive_zone_packet_for_test(encode(HailstoneSettings{kServerPingRelay}));
    for (int i = 0; i < 40; ++i)
        rig.conn.receive_zone_packet_for_test(encode_ping_relay("Kael", std::to_string(i)));
    for (int i = 0; i < 32; ++i) {
        const auto ping = rig.conn.poll_ping();
        REQUIRE(ping);
        CHECK(ping->payload == std::to_string(i));
    }
    CHECK_FALSE(rig.conn.poll_ping());
}

TEST_CASE("native pings: relay and readable calls honor ignore without joining or sending over UCS") {
    auto config = MockConfig::standard();
    config.send_chat_server = true;
    auto gm = make_spawn("Lyra", 88, 0, 1, -288.0f, -142.0f, 3.5f);
    gm.gm = true;
    config.zones.at(2).spawns.push_back(gm);
    Rig rig(std::move(config));
    auto& conn = rig.conn;
    const auto& commands = rig.server.ucs_log;
    std::ofstream(rig.dir.path() / "eqstr_us.txt", std::ios::app) << "5112 RAID %1%2: %3\n";
    conn.reload_game_files();
    REQUIRE(rig.to_zone());
    conn.set_ping_sharing(true);
    REQUIRE(rig.until([&] { return !commands.empty(); }));
    ByteWriter login;
    login.le<std::uint8_t>(1);
    login.le<std::uint32_t>(1);
    login.le<std::uint32_t>(0);
    net::detail::write_cstring(login, "SOE.EQ.mock.Gennro");
    login.le<std::uint8_t>(0);
    rig.server.ucs.send_reliable(AppPacket(ucs::kMailLogin, login.take()));
    REQUIRE(rig.until([&] { return conn.chat_server_connected() && commands.size() >= 2; }));
    CHECK(conn.send_ping(kPingBody) == "unavailable");
    check_ping_packets(rig, {});

    rig.server.zone.send_reliable(encode(HailstoneSettings{kServerPingRelay}));
    REQUIRE(rig.until([&] { return conn.ping_status() == "ready"; }));
    conn.receive_zone_packet_for_test(encode_ping_relay("Lyra", kPingBody)); // ignored before the next draw
    for (const auto* name : {"SOE.EQ.mock.LYRA", "SOE.EQ.mock.Kael"}) {
        ByteWriter ignored;
        ignored.le<std::uint8_t>(0);
        net::detail::write_cstring(ignored, name);
        rig.server.ucs.send_reliable(AppPacket(ucs::kIgnore, ignored.take()));
    }
    REQUIRE(rig.until([&] { return conn.is_ignored("Lyra") && conn.is_ignored("Kael"); }));
    rig.chat();
    rig.server.zone.send_reliable(encode_ping_relay("Kael", kPingBody));
    rig.server.zone.send_reliable(encode_ping_relay("Mira", kPingBody));
    REQUIRE(conn.send_ping(kPingBody).empty());
    check_ping_packets(rig, {encode_ping_subscription(true), encode_ping_request(kPingBody)});

    for (const auto* name : {"Lyra", "Kael", "Mira"}) {
        rig.server.chat(name, 2, "[PING] Low mana");
        rig.server.chat(name, 15, "[PING] Regroup");
    }
    rig.server.chat("Lyra", 2, "ordinary message");
    rig.server.chat("Lyra", 15, "raid announcement");
    std::vector<ChatEvent> lines;
    REQUIRE(rig.until([&] {
        for (auto& line : rig.chat()) lines.push_back(std::move(line));
        return has_line(lines, "RAID Lyra: raid announcement");
    }));
    CHECK(lines.size() == 4);
    CHECK(has_line(lines, "GROUP Mira: [PING] Low mana"));
    CHECK(has_line(lines, "RAID Mira: [PING] Regroup"));
    CHECK(has_line(lines, "GROUP Lyra: ordinary message"));
    const auto message = conn.poll_ping();
    REQUIRE(message);
    CHECK(message->sender == "Mira");
    CHECK_FALSE(conn.poll_ping());

    // Login and the normal mailbox command are followed immediately by the player's own /list.
    conn.set_ping_sharing(false);
    conn.send_command("/list");
    REQUIRE(rig.until([&] { return commands.size() >= 3; }));
    REQUIRE(commands.size() == 3);
    REQUIRE(commands[2].opcode == ucs::kMail);
    ByteReader command(commands[2].data);
    CHECK(command.cstring() == ";list");
}

TEST_CASE("server keyed state: group mana and endurance are kept only for a known spawn") {
    // Handle_OP_MobEnduranceUpdate @0x4bd350 returns for an id with no spawn.
    Rig rig;
    REQUIRE(rig.to_zone());
    REQUIRE(add_known(rig));
    rig.conn.receive_zone_packet_for_test(encode_mob_percent(Op::MobManaUpdate, {static_cast<std::uint16_t>(kKnown), 40}));
    rig.conn.receive_zone_packet_for_test(encode_mob_percent(Op::MobEnduranceUpdate, {static_cast<std::uint16_t>(kKnown), 30}));
    for (std::uint16_t id = 1000; id < 1100; ++id) {
        rig.conn.receive_zone_packet_for_test(encode_mob_percent(Op::MobManaUpdate, {id, 10}));
        rig.conn.receive_zone_packet_for_test(encode_mob_percent(Op::MobEnduranceUpdate, {id, 10}));
    }
    CHECK(rig.conn.group().mana_percent.size() == 1);
    CHECK(rig.conn.group().mana_percent.at(kKnown) == 40);
    CHECK(rig.conn.group().endurance_percent.size() == 1);
    CHECK(rig.conn.group().endurance_percent.at(kKnown) == 30);
}

TEST_CASE("group vitals: snapshots require capability and polling, expire and follow spawns") {
    using namespace std::chrono_literals;
    ManualClock clock;
    auto options = quick_options();
    options.session.clock = clock.source();
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    REQUIRE(add_known(rig));
    clock.hold();

    const auto request_count = [&] {
        return std::ranges::count(rig.server.zone_log, kOpHsGroupVitalsRequest, &AppPacket::opcode);
    };
    const auto send_reply = [&] {
        rig.conn.receive_zone_packet_for_test(encode_group_vitals({
            {kKnown, {100, 120}, {50, 60}, {99, 100}}, {kUnknown, {100, 120}, {}, {}}}));
    };
    rig.conn.request_group_vitals();
    send_reply();
    CHECK_FALSE(rig.conn.group_vital(kKnown));
    CHECK_FALSE(rig.conn.group_vital_refresh(true, false));

    rig.conn.receive_zone_packet_for_test(encode(HailstoneSettings{kServerGroupVitals}));
    rig.conn.request_group_vitals();
    rig.conn.request_group_vitals();
    REQUIRE(rig.until([&] { return request_count() == 1; }));
    send_reply();
    const auto* exact = rig.conn.group_vital(kKnown);
    REQUIRE(exact);
    CHECK(exact->hp.current == 100);
    CHECK(rig.conn.group_vital_refresh(true, true) == 1000ms);
    CHECK(rig.conn.group_vital_refresh(false, true) == 3000ms);
    CHECK_FALSE(rig.conn.group_vital_refresh(false, false));
    CHECK_FALSE(rig.conn.group_vital(kUnknown));

    clock.advance(999ms);
    rig.conn.request_group_vitals();
    rig.conn.receive_zone_packet_for_test(encode_group_vitals({}));
    CHECK(rig.conn.group_vital(kKnown)); // unsolicited between polls
    clock.advance(1ms);
    rig.conn.request_group_vitals();
    REQUIRE(rig.until([&] { return request_count() == 2; }));
    clock.advance(1999ms);
    CHECK(rig.conn.group_vital(kKnown));
    CHECK(rig.conn.group_vital_refresh(false, true) == 1ms);
    clock.advance(1ms);
    CHECK_FALSE(rig.conn.group_vital(kKnown));
    send_reply();
    REQUIRE(rig.conn.group_vital(kKnown));

    rig.conn.receive_zone_packet_for_test(encode(GroupUpdateB{1, "Gennro", {}}));
    CHECK_FALSE(rig.conn.group_vital(kKnown));
    rig.conn.request_group_vitals();
    send_reply();
    REQUIRE(rig.conn.group_vital(kKnown));
    rig.conn.receive_zone_packet_for_test(encode_delete_spawn(kKnown));
    CHECK_FALSE(rig.conn.group_vital(kKnown));
}

TEST_CASE("group vitals: exact values stay available through the camp countdown until logout") {
    using namespace std::chrono_literals;
    ManualClock clock;
    auto options = quick_options();
    options.session.clock = clock.source();
    Rig rig(MockConfig::standard(), options);
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    REQUIRE(add_known(rig));
    conn.receive_zone_packet_for_test(encode(GroupUpdateB{1, "Gennro", {{0, "Gennro", 0, {}}, {1, "Known", 0, {}}}}));
    conn.receive_zone_packet_for_test(encode(HailstoneSettings{kServerGroupVitals}));
    clock.hold();

    const auto count_packets = [&](std::uint16_t opcode) {
        return std::ranges::count(rig.server.zone_log, opcode, &AppPacket::opcode);
    };
    conn.request_group_vitals();
    REQUIRE(rig.until([&] { return count_packets(kOpHsGroupVitalsRequest) == 1; }));
    conn.receive_zone_packet_for_test(encode_group_vitals({{kKnown, {100, 120}, {}, {}}}));
    conn.camp();
    REQUIRE(conn.state() == ConnectionState::Camping);
    REQUIRE(conn.group_vital(kKnown));
    CHECK(conn.group_vital(kKnown)->hp.current == 100);

    clock.advance(1s);
    conn.request_group_vitals();
    REQUIRE(rig.until([&] { return count_packets(kOpHsGroupVitalsRequest) == 2; }));
    conn.receive_zone_packet_for_test(encode_group_vitals({{kKnown, {90, 120}, {}, {}}}));
    REQUIRE(conn.group_vital(kKnown));
    CHECK(conn.group_vital(kKnown)->hp.current == 90);

    rig.server.drop_on_logout = false;
    conn.set_fast_camp(true);
    REQUIRE(rig.until([&] { return rig.server.logouts == 1; }));
    REQUIRE(conn.state() == ConnectionState::Camping);
    CHECK_FALSE(conn.group_vital(kKnown));
    clock.advance(1s);
    conn.request_group_vitals();
    conn.send_zone_packet(encode_random_request(1, 1)); // fence the attempted poll with the zone link still open
    REQUIRE(rig.until([&] { return count_packets(to_wire(Op::RandomReq)) == 1; }));
    CHECK(count_packets(kOpHsGroupVitalsRequest) == 2);
}

TEST_CASE("server keyed state: another caster's cast is kept only for a known spawn and goes with it") {
    Rig rig;
    REQUIRE(rig.to_zone());
    REQUIRE(add_known(rig));
    std::vector<std::string> cols(237, "0");
    for (int i = 1; i <= 8; ++i) cols[static_cast<std::size_t>(i)].clear();
    for (int i = 86; i <= 97; ++i) cols[static_cast<std::size_t>(i)] = "254";
    cols[0] = "300";
    cols[1] = "Bolt";
    std::string line;
    for (std::size_t i = 0; i < cols.size(); ++i) line += (i ? "^" : "") + cols[i];
    auto table = std::make_shared<game::SpellTable>();
    REQUIRE(table->parse(line) == 1);
    rig.conn.set_spell_table_for_test(table);
    // A huge cast time keeps an entry for weeks: unknown casters add no cast, and the cast stages stop at the cap.
    rig.conn.receive_zone_packet_for_test(encode(BeginCast{300, static_cast<std::uint16_t>(kKnown), 0x7fffffffu}));
    CHECK(rig.conn.spell_state().others.count(kKnown) == 1);
    const std::size_t cap = GameConnection::cast_stages_kept_for_test();
    for (std::uint16_t id = 1000; id < 1000 + cap + 10; ++id)
        rig.conn.receive_zone_packet_for_test(encode(BeginCast{300, id, 0x7fffffffu}));
    CHECK(rig.conn.spell_state().others.size() == 1);
    CHECK(rig.conn.cast_stages_shown_for_test() == cap);
    // The known caster's go with its spawn.
    rig.server.remove_spawn(kKnown);
    REQUIRE(rig.until([&] { return rig.conn.world().spawns.count(kKnown) == 0; }));
    CHECK(rig.conn.spell_state().others.empty());
    CHECK(rig.conn.cast_stages_shown_for_test() == cap - 1);
}

TEST_CASE("server keyed state: an augment's solvent text is taken only for a window that asked") {
    Rig rig;
    REQUIRE(rig.to_zone());
    for (std::uint32_t window = 100; window < 200; ++window)
        rig.conn.receive_zone_packet_for_test(encode(AugmentInfo{0, window, "Solvent", 0}));
    CHECK(rig.conn.augment_solvent_text(150).empty());
    rig.conn.request_augment_info(1234, 7);
    CHECK(rig.conn.augment_solvent_text(7).empty()); // asked, no answer yet
    rig.conn.receive_zone_packet_for_test(encode(AugmentInfo{0, 7, "Solvent", 0}));
    CHECK_FALSE(rig.conn.augment_solvent_text(7).empty());
    CHECK(rig.conn.augment_solvent_text(150).empty());
}

TEST_CASE("server keyed state: tributes and their descriptions stop at kTributesKept new ids") {
    Rig rig;
    REQUIRE(rig.to_zone());
    for (std::uint32_t id = 1; id <= kTributesKept + 10; ++id) {
        TributeAbility a;
        a.id = id;
        a.name = "T";
        rig.conn.receive_zone_packet_for_test(encode(a));
        rig.conn.receive_zone_packet_for_test(encode_guild_tribute_info(a));
        rig.conn.receive_zone_packet_for_test(select_tribute(Op::SelectTribute, id, "d"));
        rig.conn.receive_zone_packet_for_test(select_tribute(Op::GuildSelectTribute, id, "d"));
    }
    const auto& t = rig.conn.tribute();
    const auto& g = rig.conn.guild_tribute();
    CHECK(t.abilities.size() == kTributesKept);
    CHECK(t.descriptions.size() == kTributesKept);
    CHECK(g.abilities.size() == kTributesKept);
    CHECK(g.descriptions.size() == kTributesKept);
    CHECK_FALSE(t.abilities.contains(kTributesKept + 1));
    // An id already kept is still updated.
    TributeAbility a;
    a.id = 1;
    a.name = "Renamed";
    rig.conn.receive_zone_packet_for_test(encode(a));
    rig.conn.receive_zone_packet_for_test(select_tribute(Op::SelectTribute, 1, "new"));
    CHECK(t.abilities.at(1).name == "Renamed");
    CHECK(t.descriptions.at(1) == "new");
}

TEST_CASE("server keyed state: bazaar traders and search rows stop at their caps") {
    Rig rig;
    REQUIRE(rig.to_zone());
    for (std::uint32_t id = 1; id <= game::kBazaarTradersKept + 10; ++id) {
        BazaarTrader t;
        t.trader_id = id;
        t.name = "Trader";
        rig.conn.receive_zone_packet_for_test(encode_bazaar_add_trader(t));
    }
    CHECK(rig.conn.bazaar_search_state().traders.size() == game::kBazaarTradersKept);
    BazaarTrader again;
    again.trader_id = 1;
    again.name = "Moved";
    rig.conn.receive_zone_packet_for_test(encode_bazaar_add_trader(again));
    CHECK(rig.conn.bazaar_search_state().traders.at(1).name == "Moved");

    BazaarResults r;
    r.trader_id = 1;
    for (int i = 0; i < 100; ++i) {
        BazaarResult e;
        e.trader_id = 1, e.serial = "0000000000000001", e.cost = 1, e.quantity = 1, e.item_id = 1001, e.name = "Thing";
        r.results.push_back(e);
    }
    const std::size_t packets = game::kBazaarResultsKept / r.results.size() + 2;
    for (std::size_t i = 0; i < packets; ++i) rig.conn.receive_zone_packet_for_test(encode(r));
    CHECK(rig.conn.bazaar_search_state().results.size() == game::kBazaarResultsKept);
}

TEST_CASE("server keyed state: the shared task's members stop at kSharedTaskMembersKept") {
    Rig rig;
    REQUIRE(rig.to_zone());
    for (std::size_t i = 0; i < game::kSharedTaskMembersKept + 10; ++i)
        rig.conn.receive_zone_packet_for_test(encode(SharedTaskMemberChange{true, "M" + std::to_string(i)}));
    CHECK(rig.conn.tasks().shared_members.size() == game::kSharedTaskMembersKept);
    // A removal still works at the cap, and makes room.
    rig.conn.receive_zone_packet_for_test(encode(SharedTaskMemberChange{false, "M0"}));
    rig.conn.receive_zone_packet_for_test(encode(SharedTaskMemberChange{true, "Late"}));
    CHECK(rig.conn.tasks().shared_members.size() == game::kSharedTaskMembersKept);
    CHECK(rig.conn.tasks().shared_members.back() == "Late");
}
