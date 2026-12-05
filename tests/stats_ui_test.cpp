// The stats window's player (app/stats_ui.h) reads its connection's spell table: it must not outlive the connection.
// A crash report: a link death in game, character select, the zone again, and the first frame's fog read the
// player's TotalEffect through the destroyed connection's spell table.
#include <doctest/doctest.h>

#include <functional>

#include "app/stats_ui.h"
#include "game/mechanics/character.h"
#include "mock_server/harness.h"
#include "mq_test_world.h"
#include "net/item_packets.h"

using namespace hailstone;
using namespace hailstone::test;

TEST_CASE("Stats window: the player it built goes when the connection leaves the zone or is forgotten") {
    EmptyGameDir dir;
    GameDir game(dir.path());
    MockEqServer server(MockConfig::standard());
    net::GameConnection conn(game, quick_options());
    auto until = [&](const std::function<bool()>& done) { return pump([&] { conn.update(); server.poll(); }, done); };
    conn.start(server.ticket());
    REQUIRE(until([&] { return conn.state() == net::ConnectionState::CharacterSelect; }));
    conn.enter_world("Gennro");
    REQUIRE(until([&] { return conn.state() == net::ConnectionState::InZone; }));

    app::StatsUi stats(game); // the player updates without starting an ImGui frame
    stats.update(conn);
    REQUIRE(stats.character() != nullptr);
    stats.forget();
    CHECK(stats.character() == nullptr);

    stats.update(conn);
    REQUIRE(stats.character() != nullptr);
    conn.disconnect();
    REQUIRE(conn.state() != net::ConnectionState::InZone);
    stats.update(conn);
    CHECK(stats.character() == nullptr);
}

TEST_CASE("Stats window: the player stays through the camp countdown") {
    // A report: camping, the character's stats went to zero until the camp ended.
    EmptyGameDir dir;
    GameDir game(dir.path());
    MockEqServer server(MockConfig::standard());
    net::GameConnection conn(game, quick_options());
    auto until = [&](const std::function<bool()>& done) { return pump([&] { conn.update(); server.poll(); }, done); };
    conn.start(server.ticket());
    REQUIRE(until([&] { return conn.state() == net::ConnectionState::CharacterSelect; }));
    conn.enter_world("Gennro");
    REQUIRE(until([&] { return conn.state() == net::ConnectionState::InZone; }));

    app::StatsUi stats(game);
    stats.update(conn);
    REQUIRE(stats.character() != nullptr);
    const auto str = stats.character()->stats().stats.str;
    CHECK(str > 0);

    conn.camp();
    REQUIRE(conn.state() == net::ConnectionState::Camping);
    stats.update(conn);
    REQUIRE(stats.character() != nullptr);
    CHECK(stats.character()->stats().stats.str == str);
}

TEST_CASE("Stats window: the player is built again only when what it is built from changes") {
    using A = net::GameConnectionTestAccess;
    EmptyGameDir dir;
    GameDir game(dir.path());
    MockEqServer server(MockConfig::standard());
    net::GameConnection conn(game, quick_options());
    auto until = [&](const std::function<bool()>& done) { return pump([&] { conn.update(); server.poll(); }, done); };
    conn.start(server.ticket());
    REQUIRE(until([&] { return conn.state() == net::ConnectionState::CharacterSelect; }));
    conn.enter_world("Gennro");
    REQUIRE(until([&] { return conn.state() == net::ConnectionState::InZone; }));

    app::StatsUi stats(game);
    stats.update(conn);
    REQUIRE(stats.character() != nullptr);
    const auto* first = stats.character();
    const auto built = stats.rebuilds_for_test();
    // Nothing changed: the same player, not built again.
    for (int frame = 0; frame < 5; ++frame) stats.update(conn);
    CHECK(stats.character() == first);
    CHECK(stats.rebuilds_for_test() == built);

    auto changed = [&](const char* what) {
        INFO(what);
        const auto before = stats.rebuilds_for_test();
        stats.update(conn);
        CHECK(stats.rebuilds_for_test() == before + 1);
        stats.update(conn); // and once only
        CHECK(stats.rebuilds_for_test() == before + 1);
    };
    A::status(conn).hp -= 1; // (the low-health AGI and the regen read it)
    changed("hit points");
    REQUIRE(A::profile(conn));
    REQUIRE(A::profile(conn)->skills.size() > 1);
    A::profile(conn)->skills[1] += 1;
    changed("a skill");
    game::BuffSlot buff;
    buff.spell = 2;
    buff.tics = 10;
    buff.received_ms = net::GameConnection::now_ms();
    A::spells(conn).buffs[0] = buff;
    changed("a buff");
    net::Item ring;
    ring.id = 1001;
    ring.name = "Ring";
    REQUIRE(A::inventory(conn).put(net::ItemSlot::possessions(30), ring));
    changed("an item");
}
