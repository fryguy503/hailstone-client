// Adapted from Beacon 0.2.3, Copyright (c) 2026 Fryguy, MIT. See THIRD_PARTY.md.
#include <doctest/doctest.h>

#include <limits>
#include <string>
#include <string_view>

#include "game/group.h"
#include "game/pings.h"
#include "game/social.h"
#include "game/world_state.h"
#include "net/opcodes.h"
#include "net/ping_transport.h"

using namespace hailstone;
using namespace game::pings;

namespace {

// Synthetic messages in the Beacon 0.2.3 format, independent of the native encoder.
constexpr std::string_view ground = "1 0 5 9 88 0 0 0 20.50 -10.25 3.00";
constexpr std::string_view raidCall = "1 1 5 9 88 12 0 1 20.50 -10.25 3.00";
constexpr std::string_view attack = "1 0 5 9 88 99 588686058 1 20.50 -10.25 3.00";

struct Party {
    game::WorldState world;
    game::GroupState group;
    game::RaidState raid;
    game::SocialState social;

    Party() {
        world.player_id = 12;
        auto& me = world.spawns[12];
        me.id = 12;
        me.incarnation = 1;
        me.name = "Kael";
        auto& peer = world.spawns[88];
        peer.id = 88;
        peer.incarnation = 2;
        peer.name = "Lyra";
        group.add("Kael", 50, false, "");
        group.add("Lyra", 50, false, "");
        raid.active = true;
        game::RaidMember member;
        member.name = "Lyra";
        raid.add(member);
        member.name = "Kael";
        raid.add(member);
    }

    std::optional<Ping> receive(std::string_view line, std::string_view sender = "Lyra") const {
        return decode(sender, line, 5, 9, world, group, raid, social);
    }
};

game::Spawn guard() {
    game::Spawn npc;
    npc.id = 99;
    npc.is_npc = true;
    npc.name = "Guard_Bob01";
    npc.incarnation = 11;
    npc.race = 1;
    npc.class_id = 2;
    return npc;
}

} // namespace

TEST_CASE("pings use the available roster and default to raid when both are active") {
    for (int choice : {0, 1, 2}) {
        CAPTURE(choice);
        CHECK_FALSE(audience(choice, false, false));
        CHECK(audience(choice, true, false) == Scope::Group);
        CHECK(audience(choice, false, true) == Scope::Raid);
    }
    CHECK(audience(0, true, true) == Scope::Raid);
    CHECK(audience(1, true, true) == Scope::Group);
    CHECK(audience(2, true, true) == Scope::Raid);
}

TEST_CASE("pings use the relay's numeric Beacon v1 body in loc order") {
    Party p;
    CHECK(net::from_wire(net::kOpHailstonePing) == net::Op::Unknown);
    Ping ping{Kind::Danger, Scope::Group, 5, 9, 0, {-10.25f, 20.5f, 3}, "never on the wire"};
    CHECK(encode(ping, 88) == ground);
    const auto received = p.receive(ground, "lyRA");
    REQUIRE(received);
    CHECK(received->sender == "Lyra");
    CHECK(received->kind == Kind::Danger);
    CHECK(received->scope == Scope::Group);
    CHECK(received->point == ping.point);
    ping.kind = Kind::Assist;
    ping.scope = Scope::Raid;
    ping.actor = 12;
    CHECK(encode(ping, 88) == raidCall);
    const auto ally = p.receive(raidCall);
    REQUIRE(ally);
    CHECK(ally->actor == 12);
    CHECK(ally->scope == Scope::Raid);
    for (Kind kind : {Kind::Danger, Kind::Assist, Kind::Move, Kind::Mana, Kind::Regroup, Kind::Camp, Kind::Clear}) {
        const Ping sample{kind, Scope::Group, 5, 9, 0, {-15.51f, 9, 1.2f}, "Lyra"};
        const auto result = p.receive(encode(sample, 88));
        REQUIRE(result);
        CHECK(result->kind == kind);
        CHECK(result->point == sample.point);
    }
}

TEST_CASE("pings reject malformed relay messages and calls from another instance") {
    Party p;
    for (std::size_t length = 0; length < attack.size(); ++length)
        CHECK_FALSE(p.receive(attack.substr(0, length)));
    const auto invalid = [&](std::string_view from, std::string_view to) {
        std::string payload(ground);
        payload.replace(payload.find(from), from.size(), to);
        CAPTURE(payload);
        CHECK_FALSE(p.receive(payload));
    };
    invalid("1 0", "2 0");
    invalid("1 0", "1 2");
    invalid("5 9", "5 8");
    invalid("5 9", "6 9");
    for (auto id : {"12", "77", "0", "088", " 88", "+88", "4294967296"}) invalid("88", id);
    for (auto fields : {"0 0 7", "0 15 0", "99 15 3", "99 15 5", "99 15 6", "99 4294967296 1", "99 -1 1"})
        invalid("0 0 0", fields);
    for (auto number : {"", "3", "3.", "3.0", "3.000", "3.00 ", "03.00", "3e00", "nan", "-inf", "1048576.01",
                        "-1048576.01", "3.00 /say hi", "3.00\n"})
        invalid("3.00", number);
    CHECK_FALSE(p.receive(std::string(181, '9')));
    CHECK_FALSE(p.receive(std::string(ground) + '\0'));
    Ping ping{Kind::Danger, Scope::Group, 5, 9, 0, {1048576, -1048576, 0}, "Lyra"};
    CHECK(p.receive(encode(ping, 88)));
    CHECK(encode(ping, 0).empty());
    for (float bad : {1048577.f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
        ping.point.x = bad;
        CHECK(encode(ping, 88).empty());
    }
}

TEST_CASE("pings bind the relay sender to a current player in the requested audience") {
    Party p;
    auto& peer = p.world.spawns.at(88);
    CHECK_FALSE(p.receive(ground, "Kael"));
    CHECK_FALSE(p.receive(ground, "Other"));
    CHECK_FALSE(p.receive(ground, "Lyra."));
    CHECK_FALSE(p.receive(ground, ""));
    SUBCASE("a group departure leaves raid calls available") {
        p.group.remove("Lyra");
        CHECK(p.receive(raidCall));
    }
    SUBCASE("a raid departure leaves group calls available") {
        p.raid.remove("Lyra");
        CHECK_FALSE(p.receive(raidCall));
        CHECK(p.receive(ground));
        return;
    }
    SUBCASE("inactive group with stale slots") { p.group.active = false; }
    SUBCASE("offline group member") { p.group.slots[1].offline = true; }
    SUBCASE("same name on a mercenary slot") { p.group.slots[1].merc = true; }
    SUBCASE("self name with another id") { p.world.spawns.at(12).name = "LYRA"; }
    SUBCASE("missing peer") { p.world.spawns.erase(88); }
    SUBCASE("pet") { peer.pet_owner_id = 12; }
    SUBCASE("NPC") { peer.is_npc = true; }
    SUBCASE("mercenary") { peer.mercenary = true; }
    SUBCASE("corpse") { peer.is_corpse = true; }
    SUBCASE("removal pending") { peer.removal_pending = true; }
    SUBCASE("no local incarnation") { peer.incarnation = 0; }
    SUBCASE("stale spawn id") { peer.id = 89; }
    CHECK_FALSE(p.receive(ground));
}

TEST_CASE("pings identify NPCs across clients and allow the spawn to arrive after its marker") {
    Party p;
    const auto npc = guard();
    CHECK(npcTag(npc) == 588686058u);
    CHECK(npcTag(p.world.spawns.at(12)) == 0);
    const auto pending = p.receive(attack);
    REQUIRE(pending);
    CHECK(encode(*pending, 88) == attack);
    CHECK_FALSE(p.receive("1 0 5 9 88 99 0 1 20.50 -10.25 3.00"));
    auto& local = p.world.spawns[99];
    local = npc;
    ++local.incarnation;
    CHECK(matches(*pending, local));
    CHECK(p.receive(attack));
    SUBCASE("same display name with a different server suffix") { local.name = "Guard_Bob02"; }
    SUBCASE("different race") { ++local.race; }
    SUBCASE("different class") { ++local.class_id; }
    SUBCASE("the server reused the id for a player") { local.is_npc = false; }
    SUBCASE("the NPC died and retained its id") { local.is_corpse = true; }
    CHECK_FALSE(matches(*pending, local));
    CHECK_FALSE(p.receive(attack));
}

TEST_CASE("ping chat stays readable without coordinates on actors or executable name syntax") {
    Party p;
    auto npc = guard();
    Ping ping{Kind::Assist, Scope::Group, 5, 9, 99, {-10.25f, 20.5f, 3}, "Kael", npcTag(npc)};
    CHECK(callout(ping, &npc, 12) == "[PING] Attack on Guard Bob");
    npc.name = "Guard_${Me.Name};%t\r\n/raid";
    CHECK(displayName(npc) == "Guard MeNametraid");
    npc.name = "#;/";
    CHECK(displayName(npc) == "target");
    const auto& player = p.world.spawns.at(88);
    ping.actor = 88;
    ping.npcTag = 0;
    CHECK(callout(ping, &player, 12) == "[PING] Assist on Lyra");
    ping.kind = Kind::Danger;
    CHECK(callout(ping, &player, 12) == "[PING] Alert on Lyra");
    ping.kind = Kind::Move;
    CHECK(callout(ping, &player, 12) == "[PING] Moving to Lyra");
    ping.kind = Kind::Mana;
    CHECK(callout(ping, &player, 88) == "[PING] Low mana");
    ping.actor = 0;
    ping.kind = Kind::Regroup;
    CHECK(callout(ping, nullptr, 12) == "[PING] Regroup @ 20.50, -10.25, 3.00");
    ping.kind = Kind::Clear;
    CHECK(callout(ping, nullptr, 12) == "[PING] Camp cleared");
}

TEST_CASE("ping budgets refill independently of other players and the sound cooldown") {
    State state;
    CHECK(state.local.take(100));
    CHECK(state.local.take(150));
    CHECK(state.local.take(160));
    CHECK_FALSE(state.local.take(8099));
    CHECK(state.local.take(8100));
    CHECK(state.local.available(8101) == 0);
    CHECK(state.local.available(8150) == 1);
    CHECK(state.local.available(8160) == 2);
    CHECK(state.allowRemote("Lyra", 100));
    CHECK(state.allowRemote("Lyra", 100));
    CHECK(state.allowRemote("Lyra", 100));
    CHECK_FALSE(state.allowRemote("LYRA", 101));
    CHECK(state.allowRemote("Kael", 101));
    CHECK(state.chime(50));
    CHECK_FALSE(state.chime(3449));
    CHECK(state.chime(3450));
}

TEST_CASE("ping camps stay put and only their sender can clear them in the chosen audience") {
    State state;
    Ping ping{Kind::Camp, Scope::Group, 5, 2, 42, {1, 2, 3}, "Kael", 1234};
    CHECK(state.apply(ping, 77, 50));
    const auto& camp = state.camp(ping.scope);
    CHECK(camp.ping.actor == 0);
    CHECK(camp.ping.npcTag == 0);
    CHECK(camp.incarnation == 0);
    CHECK_FALSE(state.camp(Scope::Raid).present(99));
    ping.point.x += 10;
    CHECK(camp.ping.point.x == 1);
    CHECK(camp.present(15000));
    ping.kind = Kind::Clear;
    ping.sender = "Lyra";
    CHECK_FALSE(state.apply(ping, 0, 16000));
    ping.sender = "Kael";
    CHECK(state.apply(ping, 0, 16001));
    CHECK_FALSE(camp.present(16002));
}

TEST_CASE("new pings replace overlapping labels and leaving the group preserves raid camp") {
    State state;
    Ping ping{Kind::Mana, Scope::Group, 5, 2, 42, {1, 2, 3}, "Kael"};
    state.apply(ping, 9, 1);
    ping.sender = "Lyra";
    ping.kind = Kind::Assist;
    state.apply(ping, 9, 2);
    CHECK(state.marks[0].ping.kind == Kind::Assist);
    CHECK_FALSE(state.marks[1].present(3));
    CHECK(state.marks[0].present(7001));
    CHECK_FALSE(state.marks[0].present(7002));
    ping.kind = Kind::Camp;
    state.apply(ping, 9, 3);
    ping.scope = Scope::Raid;
    state.apply(ping, 9, 4);
    state.leave(Scope::Group);
    CHECK_FALSE(state.marks[0].present(5));
    CHECK_FALSE(state.camp(Scope::Group).present(5));
    CHECK(state.camp(Scope::Raid).present(5));
}

TEST_CASE("ignoring a sender immediately retires their active calls and camps across both audiences") {
    Party p;
    State state;
    const auto call = p.receive(ground);
    REQUIRE(call);
    state.apply(*call, 0, 10);
    auto camp = *call;
    camp.kind = Kind::Camp;
    state.apply(camp, 0, 11);
    camp.scope = Scope::Raid;
    state.apply(camp, 0, 12);
    auto local = *call;
    local.sender = "Kael";
    state.apply(local, 0, 13);
    p.social.ignored.push_back("Server.LYRAN");
    state.retireIgnored(p.social);
    CHECK(state.marks[0].present(14));
    p.social.ignored.push_back("Server.LyRa");
    state.retireIgnored(p.social);
    CHECK_FALSE(state.marks[0].present(15));
    CHECK_FALSE(state.camp(Scope::Group).present(15));
    CHECK_FALSE(state.camp(Scope::Raid).present(15));
    CHECK(state.marks[1].present(15));
    CHECK_FALSE(p.receive(ground));
    CHECK_FALSE(p.receive(raidCall));
    p.social.ignored.clear();
    CHECK(p.receive(ground));
    CHECK_FALSE(state.camp(Scope::Raid).present(16));
}

TEST_CASE("ping wheel directions and projections respect the dead zone and viewport") {
    CHECK(sector(0, -50, 20) == 0);
    CHECK(sector(43, -25, 20) == 1);
    CHECK(sector(43, 25, 20) == 2);
    CHECK(sector(0, 50, 20) == 3);
    CHECK(sector(-43, 25, 20) == 4);
    CHECK(sector(-43, -25, 20) == 5);
    CHECK(sector(0, -20, 20) == -1);
    CHECK(sector(std::numeric_limits<float>::quiet_NaN(), 0, 20) == -1);
    float matrix[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const float area[4] = {10, 20, 400, 300};
    const auto tip = project(matrix, area, {0, .5f, .4f});
    REQUIRE(tip);
    CHECK(tip->x == 210);
    CHECK(tip->y == 95);
    CHECK_FALSE(project(matrix, area, {1.2f, 0, 0}));
    matrix[15] = -1.f;
    CHECK_FALSE(project(matrix, area, {0, 0, 0}));
}
