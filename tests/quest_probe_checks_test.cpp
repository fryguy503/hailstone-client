// playprobe's step 4 checks, the parts that read no connection (tools/quest_probe_checks.h): the fed policy's
// lines, the rules by name, the kit categories the feed carries, the names spawns are matched by, the --build
// rewrite of the world login's hello, OP_HailstoneSession's account status and give-money's coin.
#include <doctest/doctest.h>

#include <algorithm>
#include <cstddef>
#include <string>
#include <unordered_map>
#include <vector>

#include "../tools/quest_probe_checks.h"
#include "core/byte_io.h"
#include "net/world_packets.h"

using namespace hailstone;

TEST_CASE("quest probe: a fed policy line is found in its section, spaces and key case aside") {
    const std::string text = "; comment\n[map]\nvanilla = on\n\n[QoL]\nNpc_Level=off\n# vanilla = off\n[client]\nmin_build = 0.7.6\n";
    CHECK(probe::policy_has_line(text, "[map] vanilla = on"));
    CHECK(probe::policy_has_line(text, "[map]vanilla=on"));
    CHECK(probe::policy_has_line(text, "[qol] npc_level = off"));
    CHECK(probe::policy_has_line(text, "vanilla = on"));        // any section
    CHECK(probe::policy_has_line(text, "min_build = 0.7.6"));
    CHECK_FALSE(probe::policy_has_line(text, "[qol] vanilla = on")); // another section's
    CHECK_FALSE(probe::policy_has_line(text, "[map] vanilla = off")); // the comment is no line
    CHECK_FALSE(probe::policy_has_line(text, "[map] vanilla = ON"));  // values keep their case
    CHECK_FALSE(probe::policy_has_line(text, "[map vanilla = on"));
    CHECK_FALSE(probe::policy_has_line(text, ""));
    CHECK_FALSE(probe::policy_has_line("", "vanilla = on"));
}

TEST_CASE("quest probe: rules by their hailstone.cfg names") {
    std::vector<std::string> warnings;
    const plugin::Rules r = plugin::parse_server_cfg(
        "[map]\nvanilla = on\n[qol]\nnpc_level = off\n[management]\nmin_status = 150\n[mytools]\nmode = fast\n", &warnings);
    CHECK(probe::rule_value(r, "map.vanilla") == "on");
    CHECK(probe::rule_value(r, "MAP.Vanilla") == "on");
    CHECK(probe::rule_value(r, "qol.npc_level") == "off");
    CHECK(probe::rule_value(r, "qol.npc_class") == "on");
    CHECK(probe::rule_value(r, "camping.client_fast_camp") == "on");
    CHECK(probe::rule_value(r, "management.min_status") == "150");
    CHECK(probe::rule_value(r, "mytools.mode") == "fast");
    CHECK_FALSE(probe::rule_value(r, "map.nothing").has_value());
    CHECK_FALSE(probe::rule_value(r, "vanilla").has_value());
    CHECK(probe::rule_word(" True ") == "on");
    CHECK(probe::rule_word("no") == "off");
    CHECK(probe::rule_word("150") == "150");
}

TEST_CASE("quest probe: the feed's policy row") {
    net::ContentBody body;
    body.set = 7;
    body.to = 3;
    body.records = {{probe::kFedPolicyDomain, net::kContentUpsert, "1", "[map]\nvanilla = on\n"},
                    {7, net::kContentUpsert, "1", "General"}};
    net::ContentStore store;
    store.apply(body);
    CHECK(probe::fed_row(store, probe::kFedPolicyDomain, "1") == "[map]\nvanilla = on\n");
    CHECK_FALSE(probe::fed_row(store, probe::kFedPolicyDomain, "2").has_value());
    CHECK_FALSE(probe::fed_row(net::ContentStore{}, probe::kFedPolicyDomain, "1").has_value());
}

TEST_CASE("quest probe: names and zones as the steps take them") {
    CHECK(probe::name_key("Captain_Tillin") == "captain tillin");
    CHECK(probe::name_key("Captain_Tillin000") == "captain tillin");
    CHECK(probe::name_key("#Guard_Bob00") == "guard bob");
    CHECK(probe::zone_arg("2") == 2);
    CHECK(probe::zone_arg("") == 0);
}

TEST_CASE("quest probe: --build rewrites only the hello's build") {
    net::LoginInfo info;
    info.account_id = "12";
    info.session_key = "abcdefghij";
    info.custom_files_key = "files";
    info.zoning = true;
    info.hello = net::ClientHello{.content_version = 9, .build = "0.7.6"};
    net::AppPacket p = net::encode(info);
    REQUIRE(probe::set_hello_build(p, "0.1.0-old"));
    const auto back = net::decode_login_info(p);
    REQUIRE(back);
    REQUIRE(back->hello);
    CHECK(back->hello->build == "0.1.0-old");
    CHECK(back->hello->content_version == 9);
    CHECK(back->hello->caps == net::kClientCaps);
    CHECK(back->account_id == "12");
    CHECK(back->session_key == "abcdefghij");
    CHECK(back->custom_files_key == "files");
    CHECK(back->zoning);
    // Cut to the field's 31 bytes and a NUL.
    REQUIRE(probe::set_hello_build(p, std::string(40, 'x')));
    CHECK(net::decode_login_info(p)->hello->build == std::string(31, 'x'));
    // A login without the hello (a stock client's zeros) is left as it is.
    info.hello.reset();
    net::AppPacket stock = net::encode(info);
    const auto before = stock.data;
    CHECK_FALSE(probe::set_hello_build(stock, "9.9.9"));
    CHECK(stock.data == before);
}

TEST_CASE("quest probe: OP_HailstoneSession's account status") {
    const auto session = [](std::uint32_t magic, std::uint16_t format, std::uint32_t flags, std::uint16_t status, std::size_t extra) {
        ByteWriter w;
        w.le<std::uint32_t>(magic);
        w.le<std::uint16_t>(format);
        w.le<std::uint16_t>(0);
        w.le<std::uint32_t>(flags);
        w.le<std::uint16_t>(status);
        w.le<std::uint16_t>(0);
        w.zeros(extra);
        return net::AppPacket(probe::kOpHailstoneSession, w.take());
    };
    CHECK(probe::session_account_status(session(probe::kHailstoneSessionMagic, 1, 4, 255, 0)) == 255);
    CHECK(probe::session_account_status(session(probe::kHailstoneSessionMagic, 1, 4 | 8, 80, 6)) == 80); // later fields
    CHECK_FALSE(probe::session_account_status(session(probe::kHailstoneSessionMagic, 1, 0, 255, 0)));    // no status bit
    CHECK_FALSE(probe::session_account_status(session(0x12345678, 1, 4, 255, 0)));
    CHECK_FALSE(probe::session_account_status(session(probe::kHailstoneSessionMagic, 2, 4, 255, 0)));
    net::AppPacket shorter = session(probe::kHailstoneSessionMagic, 1, 4, 255, 0);
    shorter.data.resize(13);
    CHECK_FALSE(probe::session_account_status(shorter));
    net::AppPacket other = session(probe::kHailstoneSessionMagic, 1, 4, 255, 0);
    other.opcode = 0x1433;
    CHECK_FALSE(probe::session_account_status(other));
}

TEST_CASE("quest probe: give-money's coin") {
    const auto p = probe::purse_arg("1 2 3 4");
    REQUIRE(p);
    CHECK(p->coin[3] == 1);
    CHECK(p->coin[2] == 2);
    CHECK(p->coin[1] == 3);
    CHECK(p->coin[0] == 4);
    CHECK(p->copper() == 1234);
    CHECK(probe::purse_arg("0 0 0 5")->copper() == 5);
    CHECK_FALSE(probe::purse_arg("0 0 0 0"));
    CHECK_FALSE(probe::purse_arg("1 2 3"));
    CHECK_FALSE(probe::purse_arg("1 2 3 4 5"));
    CHECK_FALSE(probe::purse_arg("1 2 x 4"));
}

TEST_CASE("quest probe: only a quest NPC or zone link answer the connection takes counts") {
    const auto good = net::encode_quest_npcs({{"Dranom_Ghenson", net::kQuestNpcItems}});
    CHECK(probe::is_quest_npcs_reply(good));
    net::AppPacket bad = good;
    bad.data.resize(3); // short: the connection logs and drops it
    CHECK_FALSE(probe::is_quest_npcs_reply(bad));
    net::AppPacket wrong_magic = good;
    wrong_magic.data[0] ^= std::byte{0xff};
    CHECK_FALSE(probe::is_quest_npcs_reply(wrong_magic));
    net::AppPacket links;
    links.opcode = net::kOpHsZoneLinks;
    links.data = {std::byte{1}, std::byte{2}};
    CHECK_FALSE(probe::is_zone_links_reply(links));
    CHECK_FALSE(probe::is_zone_links_reply(good));
}

TEST_CASE("quest probe: expect-spawn's name and hold") {
    auto a = probe::spawn_arg("ProbeA");
    REQUIRE(a);
    CHECK(a->name == "ProbeA");
    CHECK(a->hold_seconds == 0);
    a = probe::spawn_arg(" ProbeA hold 10 ");
    REQUIRE(a);
    CHECK(a->name == "ProbeA");
    CHECK(a->hold_seconds == 10);
    CHECK_FALSE(probe::spawn_arg(""));
    CHECK_FALSE(probe::spawn_arg("ProbeA hold"));
    CHECK_FALSE(probe::spawn_arg("ProbeA hold 0"));
    CHECK_FALSE(probe::spawn_arg("ProbeA hold x"));
    CHECK_FALSE(probe::spawn_arg("ProbeA hold -5"));
    CHECK_FALSE(probe::spawn_arg("Probe A"));
}

TEST_CASE("quest probe: the newest NPC is the last to arrive, not the highest id") {
    std::unordered_map<std::uint32_t, game::Spawn> spawns;
    const auto add = [&](std::uint32_t id, bool npc, bool corpse) {
        game::Spawn s;
        s.id = id;
        s.is_npc = npc;
        s.is_corpse = corpse;
        spawns[id] = s;
    };
    add(900, true, false);
    add(12, true, false); // a reused low id, spawned last
    add(40, false, false);
    std::vector<std::uint32_t> arrivals;
    probe::note_arrival(arrivals, 900);
    probe::note_arrival(arrivals, 12);
    CHECK(probe::newest_npc(arrivals, spawns) == 12);
    probe::note_arrival(arrivals, 40); // a player after it
    CHECK(probe::newest_npc(arrivals, spawns) == 12);
    add(12, true, true); // it died: its corpse is no NPC to name
    CHECK(probe::newest_npc(arrivals, spawns) == 900);
    probe::note_arrival(arrivals, 77); // gone again before the check
    CHECK(probe::newest_npc(arrivals, spawns) == 900);
    probe::note_arrival(arrivals, 900); // the same id again moves to the end
    CHECK(arrivals.back() == 900);
    CHECK(std::count(arrivals.begin(), arrivals.end(), 900u) == 1);
    CHECK(probe::newest_npc({}, spawns) == 0);
    std::vector<std::uint32_t> many;
    for (std::uint32_t i = 1; i <= 10; ++i) probe::note_arrival(many, i, 4);
    CHECK(many == std::vector<std::uint32_t>{7, 8, 9, 10});
    probe::note_arrival(many, 0, 4);
    CHECK(many.size() == 4);
}
