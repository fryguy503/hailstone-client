#include <doctest/doctest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

#include "app/lua_ui.h"
#include "mock_server/harness.h"
#include "net/packet_io.h"
#include "net/player_packets.h"

using namespace hailstone;
using namespace hailstone::net;
using namespace hailstone::test;

namespace {

AppPacket zone_instances(std::uint64_t session_id, std::int32_t count, bool long_form = false) {
    ByteWriter w;
    w.zeros(64);
    w.le(session_id);
    w.le(count);
    w.zeros(20);
    for (std::uint32_t index = 0; index < 10; ++index) {
        w.le<std::uint32_t>(2 + index);
        w.le<std::int32_t>(static_cast<std::int32_t>(index) + 3);
        if (index != 9 || long_form) w.le<std::uint32_t>(700 + index);
    }
    return make_packet(Op::PickZoneWindow, std::move(w));
}

AppPacket leaderboard() {
    ByteWriter w;
    w.zeros(24);
    w.fixed_string("Gennro", 64);
    w.zeros(16);
    w.fixed_string("Rowan", 64);
    w.zeros(16 + 98 * 80);
    return make_packet(Op::PVPLeaderBoardReply, std::move(w));
}

AppPacket leaderboard_detail(std::string_view name) {
    ByteWriter w;
    w.fixed_string(name, 64);
    w.zeros(64);
    for (std::uint32_t field : {60u, 9u, 1u, 502u, 53u, 0u, 73u, 27u, 33u, 4852u}) w.le(field);
    return make_packet(Op::PVPLeaderBoardDetailsReply, std::move(w));
}

AppPacket bandolier_update(std::uint32_t action, std::uint32_t old_id, std::uint32_t id, std::uint32_t icon,
                           std::string_view name) {
    ByteWriter w;
    w.le(action);
    w.le(old_id);
    w.le(id);
    w.le(icon);
    w.fixed_string(name, 64);
    return make_packet(Op::Bandolier, std::move(w));
}

} // namespace

TEST_CASE("Zone instance picker rejects truncated and overfull offers") {
    const auto short_offer = decode_zone_instance_list(zone_instances(801, 10));
    REQUIRE(short_offer);
    REQUIRE(short_offer->rows.size() == 10);
    CHECK(short_offer->rows.back().zone_id == 11);
    CHECK(short_offer->rows.back().players == 12);
    const auto long_offer = decode_zone_instance_list(zone_instances(802, 10, true));
    REQUIRE(long_offer);
    CHECK(long_offer->session_id == 802);
    CHECK(long_offer->rows.back().zone_id == 11);
    CHECK_FALSE(decode_zone_instance_list(zone_instances(801, -1)));
    CHECK_FALSE(decode_zone_instance_list(zone_instances(801, 11)));
    auto truncated = zone_instances(801, 10);
    truncated.data.pop_back();
    CHECK_FALSE(decode_zone_instance_list(truncated));
}

TEST_CASE("Zone instance picker sends only a current offered choice") {
    ManualClock clock;
    auto options = quick_options();
    options.session.clock = clock.source();
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    clock.hold();
    const auto send_offer = [&](std::uint64_t session_id) {
        rig.server.zone.send_reliable(zone_instances(session_id, 2));
        REQUIRE(rig.until([&] {
            const auto& list = rig.conn.zone_instance_picker().list;
            return list && list->session_id == session_id;
        }));
    };
    const auto& picker = rig.conn.zone_instance_picker();
    send_offer(0x1122334455667788ull);
    const auto stale_revision = picker.revision;
    send_offer(0x8877665544332211ull);
    CHECK_FALSE(rig.conn.choose_zone_instance(0, stale_revision));
    CHECK_FALSE(rig.conn.choose_zone_instance(2, picker.revision));
    CHECK(MockEqServer::count(rig.server.zone_log, Op::PickZone) == 0);

    app::UiHost host;
    host.conn = &rig.conn;
    host.game = &rig.game;
    host.in_game = host.ui_ready = true;
    app::UiApi api(host);
    CHECK(api.shown("MIZoneSelectWnd"));
    REQUIRE(api.click_list("MIZoneSelectWnd", "ZoneList", 1, 0));
    REQUIRE(api.click_child("MIZoneSelectWnd", "SelectButton", "left"));
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, Op::PickZone) == 1; }));
    auto request = std::ranges::find_if(rig.server.zone_log, [](const AppPacket& p) { return is_op(p, Op::PickZone); });
    REQUIRE(request != rig.server.zone_log.end());
    REQUIRE(request->data.size() == 12);
    ByteReader r(request->data);
    CHECK(r.le<std::uint64_t>() == 0x8877665544332211ull);
    CHECK(r.le<std::uint32_t>() == 1);
    CHECK_FALSE(api.shown("MIZoneSelectWnd"));
    CHECK(rig.conn.state() == ConnectionState::InZone);
    CHECK_FALSE(rig.conn.zone_change_pending());

    send_offer(813);
    clock.advance(10s);
    CHECK_FALSE(rig.conn.choose_zone_instance(0, picker.revision));
    rig.step();
    CHECK_FALSE(picker.list);
    CHECK(MockEqServer::count(rig.server.zone_log, Op::PickZone) == 1);
}

TEST_CASE("PvP details request a listed player and accept only the matching reply") {
    Rig rig;
    REQUIRE(rig.to_zone());
    rig.conn.set_pvp_leaderboard_open(true);
    rig.server.zone.send_reliable(leaderboard());
    REQUIRE(rig.until([&] { return rig.conn.pvp().leaderboard && rig.conn.pvp().leaderboard->rows.size() == 2; }));
    CHECK_FALSE(rig.conn.pvp_leaderboard_detail_request(2));
    REQUIRE(rig.conn.pvp_leaderboard_detail_request(1));
    CHECK_FALSE(rig.conn.pvp_leaderboard_detail_request(0));
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, Op::PVPLeaderBoardDetailsRequest) == 1; }));
    auto request = std::ranges::find_if(rig.server.zone_log, [](const AppPacket& p) {
        return is_op(p, Op::PVPLeaderBoardDetailsRequest);
    });
    REQUIRE(request != rig.server.zone_log.end());
    REQUIRE(request->data.size() == 68);
    ByteReader r(request->data);
    CHECK(r.le<std::uint32_t>() == 0);
    CHECK(r.fixed_string(64) == "Rowan");

    rig.conn.receive_zone_packet_for_test(leaderboard_detail("Gennro"));
    CHECK(rig.conn.pvp().detail_pending);
    CHECK_FALSE(rig.conn.pvp().detail);
    auto wrong_size = leaderboard_detail("Rowan");
    wrong_size.data.pop_back();
    rig.conn.receive_zone_packet_for_test(wrong_size);
    CHECK(rig.conn.pvp().detail_pending);
    rig.server.zone.send_reliable(leaderboard_detail("ROWAN"));
    REQUIRE(rig.until([&] { return rig.conn.pvp().detail.has_value(); }));
    const auto& detail = *rig.conn.pvp().detail;
    CHECK(detail.level == 60);
    CHECK(detail.race == 9);
    CHECK(detail.class_ == 1);
    CHECK(detail.guild_id == 502);
    CHECK(detail.total_aa == 53);
    CHECK(detail.player.kills == 73);
    CHECK(detail.player.deaths == 27);
    CHECK(detail.player.infamy == 33);
    CHECK(detail.player.points == 4852);
    CHECK_FALSE(rig.conn.pvp().detail_pending);

    rig.conn.close_pvp_leaderboard_detail();
    REQUIRE(rig.conn.pvp_leaderboard_detail_request(0));
    rig.server.zone.send_reliable(AppPacket(to_wire(Op::PVPLeaderBoardDetailsReply), std::vector<std::byte>(168)));
    REQUIRE(rig.until([&] { return !rig.conn.pvp().detail_pending; }));
    CHECK_FALSE(rig.conn.pvp().detail);
    CHECK(rig.conn.pvp().detail_name == "Gennro");
    CHECK(rig.conn.pvp().leaderboard_open);
    rig.conn.set_pvp_leaderboard_open(false);
    CHECK(rig.conn.pvp().detail_name.empty());
    CHECK(rig.conn.pvp().leaderboard->rows.size() == 2);
}

TEST_CASE("Bandolier item replacement updates matching set slots without moving gear") {
    auto config = MockConfig::standard();
    config.characters[0].inventory.push_back(make_item(1801, "Old blade", 13));
    config.characters[0].inventory.push_back(make_item(1802, "Shield", 14));
    Rig rig(std::move(config));
    REQUIRE(rig.to_zone());
    REQUIRE(rig.conn.bandolier_create(0, "Melee"));
    REQUIRE(rig.conn.bandolier_create(1, "Backup"));
    auto update = bandolier_update(4, 1801, 1901, 36, "New blade");
    auto wrong_action = bandolier_update(2, 1801, 1902, 42, "Unrelated");
    REQUIRE_FALSE(decode_bandolier_item_update(wrong_action));
    auto truncated = update;
    truncated.data.resize(18);
    REQUIRE_FALSE(decode_bandolier_item_update(truncated));
    rig.conn.receive_zone_packet_for_test(truncated);
    rig.conn.receive_zone_packet_for_test(wrong_action);
    CHECK(rig.conn.bandolier()[0].items[0].id == 1801);

    const auto inventory_revision = rig.conn.inventory().revision();
    rig.server.zone.send_reliable(update);
    REQUIRE(rig.until([&] { return rig.conn.bandolier()[0].items[0].id == 1901; }));
    for (std::size_t set = 0; set < 2; ++set) {
        CHECK(rig.conn.bandolier()[set].items[0].id == 1901);
        CHECK(rig.conn.bandolier()[set].items[0].name == "New blade");
        CHECK(rig.conn.bandolier()[set].items[0].icon == 36);
        CHECK(rig.conn.bandolier()[set].items[1].id == 1802);
    }
    CHECK(rig.conn.bandolier()[0].name == "Melee");
    CHECK(rig.conn.bandolier()[1].name == "Backup");
    CHECK(rig.conn.bandolier()[2].name.empty());
    CHECK(rig.conn.inventory().revision() == inventory_revision);
    CHECK(rig.conn.inventory().at(ItemSlot::possessions(13))->id == 1801);
}
