// Zone resume, change CR2 (net/resync_state.h; Hailstorm's client-resume.md 10.2): the resync bracket the zone opens
// and closes with OP_HailstoneResume kinds 5 and 6, and the client's merge inside it. A spawn the client holds under
// the same identity is updated in place (incarnation, actor, target and casting kept), another identity replaces it,
// an unknown one is added; at the end whatever of the begin's scopes was not sent is swept (the own spawn and the own
// eye excepted). A bracket left open 30 s, superseded by a later begin, or left by a zone change ends without a sweep.
// Without capability bit 3 (a stock EQEmu server) nothing of this runs: every record replaces its spawn, as before.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <span>
#include <vector>

#include "core/byte_io.h"
#include "game/coords.h"
#include "manual_clock.h"
#include "mock_server/harness.h"
#include "net/door_packets.h"
#include "net/handshake_packets.h"
#include "net/resume_packets.h"
#include "net/resync_state.h"
#include "net/spell_packets.h"
#include "net/zone_packets.h"

using namespace hailstone;
using namespace hailstone::net;
using namespace std::chrono_literals;

namespace {

using Clock = ResyncState::Clock;

ResumePacket begin_packet(std::uint32_t id, std::uint32_t scope = 0x3ff, std::uint32_t reason = 6,
                          std::uint32_t count = 0) {
    ResumePacket v;
    v.kind = static_cast<std::uint16_t>(ResumeKind::ResyncBegin);
    v.resync_id = id;
    v.scope = scope;
    v.resync_reason = reason;
    v.spawn_count = count;
    return v;
}

ResumePacket end_packet(std::uint32_t id, std::uint32_t sent = 0, std::uint32_t hash = 0) {
    ResumePacket v;
    v.kind = static_cast<std::uint16_t>(ResumeKind::ResyncEnd);
    v.resync_id = id;
    v.spawns_sent = sent;
    v.id_hash = hash;
    return v;
}

test::MockConfig resume_world(std::uint32_t caps = kCapLiveTables | kCapResume) {
    auto config = test::MockConfig::standard();
    config.hailstone_hello = ServerHello{.protocol = 1, .min_client_protocol = 1, .caps = caps};
    return config;
}

// The zone's record for a spawn as the standard mock zone has it (qeynos2: own spawn 7, 101 a_rat001, 102 Guard_Bob).
Spawn rat(float x = -300.0f, float y = -140.0f) { return test::make_spawn("a_rat001", 101, 1, 54, x, y, 3.0f, 64.0f); }
Spawn guard() { return test::make_spawn("Guard_Bob", 102, 1, 1, -250.0f, -160.0f, 3.5f, 256.0f); }

AppPacket new_spawn(const Spawn& s) {
    AppPacket p = encode(s);
    p.opcode = to_wire(Op::NewSpawn);
    return p;
}

std::vector<std::uint32_t> spawn_ids(const GameConnection& conn) {
    std::vector<std::uint32_t> ids;
    for (const auto& [id, s] : conn.world().spawns) ids.push_back(id);
    return ids;
}

DoorRecord door(std::uint8_t id) {
    DoorRecord d;
    d.name = "DOOR" + std::to_string(id);
    d.door_id = id;
    return d;
}

GroundObject object(std::uint32_t drop_id) {
    GroundObject o;
    o.drop_id = o.drop_id2 = drop_id;
    o.name = "IT63_ACTORDEF";
    o.zone_id = 2;
    return o;
}

} // namespace

// ---------------------------------------------------------------- the bracket alone

TEST_CASE("resync state: the id hash is the server's") {
    // Hailstorm's shared fixture: resync_end's id hash of ids 1, 2 and 3 (bytes b5 71 46 79).
    CHECK(resync_id_hash({1, 2, 3}) == 0x794671b5u);
    CHECK(resync_id_hash({3, 1, 2, 2}) == 0x794671b5u); // sorted, each once
    CHECK(resync_id_hash({}) == 2166136261u);
}

TEST_CASE("resync state: the end sweeps what was not seen, in the begin's scopes, but the own spawn and eye") {
    ResyncState st;
    const auto t0 = Clock::time_point{} + 1h;
    CHECK_FALSE(st.open());
    CHECK_FALSE(st.covers(kResyncScopeSpawns));
    CHECK_FALSE(st.begin(begin_packet(17, 0x7, 6, 3), t0));
    CHECK(st.open());
    CHECK(st.resync_id() == 17);
    CHECK(st.covers(kResyncScopeSpawns));
    st.spawn_record(10, ResyncRecord::InPlace);
    st.spawn_record(11, ResyncRecord::Replaced);
    st.spawn_record(12, ResyncRecord::Added);
    st.spawn_record(13, ResyncRecord::InPlace);
    st.spawn_deleted(13); // deleted inside the bracket: not seen any more
    st.door(1);
    st.object(500);
    const std::vector<std::uint32_t> spawns{7, 9, 10, 11, 12, 20, 21}; // 7 own, 9 the eye
    const std::vector<std::uint32_t> doors{1, 2}, objects{500, 501};

    // Another resync's end leaves the bracket as it is.
    CHECK_FALSE(st.end(end_packet(16), t0, {spawns, 7, 9, doors, objects}));
    CHECK(st.open());

    const auto hash = resync_id_hash({7, 9, 10, 11, 12});
    const auto sweep = st.end(end_packet(17, 4, hash), t0 + 1s, {spawns, 7, 9, doors, objects});
    REQUIRE(sweep);
    CHECK_FALSE(st.open());
    CHECK(sweep->spawns == std::vector<std::uint32_t>{20, 21});
    CHECK(sweep->doors == std::vector<std::uint32_t>{2});
    CHECK(sweep->objects == std::vector<std::uint32_t>{501});
    const auto& s = sweep->summary;
    CHECK(s.closed == ResyncClose::End);
    CHECK(s.resync_id == 17);
    CHECK(s.reason == 6);
    CHECK(s.announced == 3);
    CHECK(s.records == 4);
    CHECK(s.in_place == 2);
    CHECK(s.replaced == 1);
    CHECK(s.added == 1);
    CHECK(s.deleted == 1);
    CHECK(s.swept_spawns == 2);
    CHECK(s.swept_doors == 1);
    CHECK(s.swept_objects == 1);
    CHECK(s.count_matches);
    CHECK(s.hash_matches);
    CHECK(s.client_hash == hash);
    // A second end finds nothing open.
    CHECK_FALSE(st.end(end_packet(17), t0 + 2s, {spawns, 7, 9, doors, objects}));
}

TEST_CASE("resync state: scopes not named are not swept; a count or hash that differs is only reported") {
    ResyncState st;
    const auto t0 = Clock::time_point{} + 1h;
    st.begin(begin_packet(3, 0x4, 4), t0); // AFK return without spawns: only ground objects
    st.spawn_record(10, ResyncRecord::InPlace); // recorded, but spawns are not this bracket's
    const std::vector<std::uint32_t> spawns{7, 10, 20}, doors{1}, objects{500};
    const auto sweep = st.end(end_packet(3, 9, 1234), t0, {spawns, 7, 0, doors, objects});
    REQUIRE(sweep);
    CHECK(sweep->spawns.empty());
    CHECK(sweep->doors.empty());
    CHECK(sweep->objects == std::vector<std::uint32_t>{500});
    CHECK_FALSE(sweep->summary.count_matches);
    CHECK_FALSE(sweep->summary.hash_matches);
    CHECK(sweep->summary.client_hash == resync_id_hash({7, 10, 20}));
}

TEST_CASE("resync state: a nested begin, a time-out and leaving end a bracket without a sweep") {
    ResyncState st;
    const auto t0 = Clock::time_point{} + 1h;
    st.begin(begin_packet(1), t0);
    st.spawn_record(10, ResyncRecord::Added);
    const auto old = st.begin(begin_packet(2), t0 + 1s);
    REQUIRE(old);
    CHECK(old->resync_id == 1);
    CHECK(old->closed == ResyncClose::Superseded);
    CHECK(old->records == 1);
    CHECK(st.resync_id() == 2);
    // The old one's end is ignored; the new one has seen nothing yet.
    const std::vector<std::uint32_t> spawns{7, 10};
    CHECK_FALSE(st.end(end_packet(1), t0 + 2s, {spawns, 7, 0, {}, {}}));

    CHECK_FALSE(st.expire(t0 + 1s + ResyncState::kOpenLimit - 1ms));
    const auto expired = st.expire(t0 + 1s + ResyncState::kOpenLimit);
    REQUIRE(expired);
    CHECK(expired->closed == ResyncClose::TimedOut);
    CHECK_FALSE(st.open());

    // An end that comes after the limit closes it the same way: no sweep.
    st.begin(begin_packet(3), t0);
    const auto late = st.end(end_packet(3), t0 + 31s, {spawns, 7, 0, {}, {}});
    REQUIRE(late);
    CHECK(late->summary.closed == ResyncClose::TimedOut);
    CHECK(late->spawns.empty());

    st.begin(begin_packet(4), t0);
    const auto left = st.abandon();
    REQUIRE(left);
    CHECK(left->closed == ResyncClose::Left);
    CHECK_FALSE(st.abandon());
    // Nothing is recorded while no bracket is open.
    st.spawn_record(10, ResyncRecord::Added);
    st.door(1);
    CHECK_FALSE(st.open());
}

// ---------------------------------------------------------------- the connection's merge

TEST_CASE("resync merge: the same identity is updated in place, another replaced, the unknown added, the unsent swept") {
    test::Rig rig(resume_world());
    REQUIRE(rig.to_zone());
    REQUIRE(rig.conn.resume_granted());
    auto& conn = rig.conn;
    const auto me = conn.world().player_id;
    REQUIRE(me == 7);
    REQUIRE(conn.world().spawns.contains(101));
    REQUIRE(conn.world().spawns.contains(102));
    // A spawn that will go while the client heard nothing, a door and two ground objects.
    conn.receive_zone_packet_for_test(new_spawn(test::make_spawn("a_ghost", 103, 1, 54, -310.0f, -150.0f, 3.0f)));
    conn.receive_zone_packet_for_test(encode_spawn_doors({door(1), door(2)}));
    conn.receive_zone_packet_for_test(encode(object(500)));
    conn.receive_zone_packet_for_test(encode(object(501)));
    REQUIRE(conn.doors().size() == 2);
    REQUIRE(conn.ground_objects().size() == 2);

    // The rat is the target, has its actor made and is casting.
    conn.set_target(101);
    REQUIRE(conn.world().target_id == 101);
    conn.world_for_test().spawns.at(101).actor_made = true;
    conn.receive_zone_packet_for_test(encode(BeginCast{1000, 101, 5000}));
    REQUIRE(conn.spell_state().others.contains(101));
    const auto rat_incarnation = conn.world().spawns.at(101).incarnation;
    const auto guard_incarnation = conn.world().spawns.at(102).incarnation;
    const auto own_incarnation = conn.world().spawns.at(me).incarnation;
    const auto own_position = conn.world().spawns.at(me).position;

    conn.receive_zone_packet_for_test(encode(begin_packet(17, 0x3ff, 6, 3)));
    CHECK(conn.resync_open());
    // The rat, hurt, a level up and 40 units on.
    auto r = rat(-300.0f, -100.0f);
    r.level = 11;
    r.hp_percent = 40;
    conn.receive_zone_packet_for_test(encode(r));
    // Id 102 is someone else now.
    conn.receive_zone_packet_for_test(encode(test::make_spawn("a_bat", 102, 1, 34, -250.0f, -160.0f, 3.5f)));
    // A newcomer.
    conn.receive_zone_packet_for_test(new_spawn(test::make_spawn("Fippy", 104, 1, 1, -200.0f, -100.0f, 3.0f)));
    // A record for the own spawn, somewhere else: not moved.
    conn.receive_zone_packet_for_test(encode(test::make_spawn(test::MockCharacter{}.name, me, 0, 1, 900.0f, 900.0f, 3.0f)));
    conn.receive_zone_packet_for_test(encode_spawn_doors({door(1)}));
    conn.receive_zone_packet_for_test(encode(object(500)));

    // In place: nothing new-spawn about it yet.
    const auto& rat_now = conn.world().spawns.at(101);
    CHECK(rat_now.incarnation == rat_incarnation);
    CHECK(rat_now.actor_made);
    CHECK(rat_now.level == 11);
    CHECK(rat_now.hp_percent == 40);
    CHECK(conn.world().target_id == 101);
    CHECK(conn.spell_state().others.contains(101));
    // The position came as a movement update: the stepped position is the record's, the drawn one eases to it.
    const auto at = game::world_to_server(rat_now.position);
    CHECK(at.y == doctest::Approx(-100.0f));
    CHECK(at.x == doctest::Approx(-300.0f));
    // Replaced, and added.
    CHECK(conn.world().spawns.at(102).name == "a_bat");
    CHECK(conn.world().spawns.at(102).incarnation != guard_incarnation);
    REQUIRE(conn.world().spawns.contains(104));
    // The own spawn: same incarnation, not moved.
    CHECK(conn.world().spawns.at(me).incarnation == own_incarnation);
    CHECK(conn.world().spawns.at(me).position == own_position);

    // The end: the ghost, door 2 and object 501 were not sent.
    const std::vector<std::uint32_t> left{me, 101, 102, 104};
    conn.receive_zone_packet_for_test(encode(end_packet(17, 4, resync_id_hash(left))));
    CHECK_FALSE(conn.resync_open());
    CHECK_FALSE(conn.world().spawns.contains(103));
    CHECK(spawn_ids(conn).size() == left.size());
    REQUIRE(conn.doors().size() == 1);
    CHECK(conn.doors()[0].id == 1);
    REQUIRE(conn.ground_objects().size() == 1);
    CHECK(conn.ground_objects()[0].drop_id == 500);
    // The rat lived through it all.
    CHECK(conn.world().spawns.at(101).incarnation == rat_incarnation);
    CHECK(conn.world().target_id == 101);
    REQUIRE(conn.last_resync());
    const auto& s = *conn.last_resync();
    CHECK(s.closed == ResyncClose::End);
    CHECK(s.records == 4);
    CHECK(s.in_place == 2); // the rat and the own spawn
    CHECK(s.replaced == 1);
    CHECK(s.added == 1);
    CHECK(s.swept_spawns == 1);
    CHECK(s.swept_doors == 1);
    CHECK(s.swept_objects == 1);
    CHECK(s.count_matches);
    CHECK(s.hash_matches);

    // After the bracket a record replaces its spawn again, as it always did.
    conn.receive_zone_packet_for_test(encode(rat()));
    CHECK(conn.world().spawns.at(101).incarnation != rat_incarnation);
    CHECK(conn.state() == ConnectionState::InZone);
}

TEST_CASE("resync merge: an NPC corpse the client saw die is merged in place, its target kept") {
    // The client's death path keeps is_npc on the corpse (handle_death renames it "a_rat's_corpse101"); EQEmu then
    // renames it to its own "a_rat`s_corpse101" (OP_MobRename, attack.cpp NPC::Death), and its record says NPC 2.
    test::Rig rig(resume_world());
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    const auto me = conn.world().player_id;
    conn.receive_zone_packet_for_test(encode(Death{.spawn_id = 101, .killer_id = me, .corpse_id = 101}));
    REQUIRE(conn.world().spawns.at(101).is_corpse);
    REQUIRE(conn.world().spawns.at(101).is_npc);
    CHECK(conn.world().spawns.at(101).name == "a_rat's_corpse101");
    ByteWriter w;
    w.fixed_string("a_rat's_corpse101", 64);
    w.fixed_string("a_rat's_corpse101", 64);
    w.fixed_string("a_rat`s_corpse101", 64);
    w.le<std::uint32_t>(0);
    w.le<std::uint32_t>(1);
    conn.receive_zone_packet_for_test(AppPacket(to_wire(Op::MobRename), w.take()));
    REQUIRE(conn.world().spawns.at(101).name == "a_rat`s_corpse101");
    conn.set_target(101);
    REQUIRE(conn.world().target_id == 101);
    const auto corpse_incarnation = conn.world().spawns.at(101).incarnation;
    const auto guard_incarnation = conn.world().spawns.at(102).incarnation;

    conn.receive_zone_packet_for_test(encode(begin_packet(9, 0x1, 6)));
    conn.receive_zone_packet_for_test(encode(guard()));
    conn.receive_zone_packet_for_test(encode(test::make_spawn("a_rat`s_corpse101", 101, 2, 54, -300.0f, -140.0f, 3.0f)));
    conn.receive_zone_packet_for_test(encode(test::make_spawn(test::MockCharacter{}.name, me, 0, 1, -300.0f, -140.0f, 3.0f)));
    conn.receive_zone_packet_for_test(encode(end_packet(9, 3, resync_id_hash({me, 101, 102}))));
    const auto& corpse = conn.world().spawns.at(101);
    CHECK(corpse.incarnation == corpse_incarnation);
    CHECK(corpse.is_corpse);
    CHECK(conn.world().target_id == 101);
    CHECK(conn.world().spawns.at(102).incarnation == guard_incarnation);
    REQUIRE(conn.last_resync());
    CHECK(conn.last_resync()->in_place == 3);
    CHECK(conn.last_resync()->replaced == 0);
    CHECK(conn.last_resync()->hash_matches);
    CHECK(conn.resyncs_closed() == 1);

    // A held corpse is not a live NPC of the same name (nor the reverse): another identity, replaced.
    conn.receive_zone_packet_for_test(encode(begin_packet(10, 0x1, 6)));
    conn.receive_zone_packet_for_test(encode(test::make_spawn("a_rat`s_corpse101", 101, 1, 54, -300.0f, -140.0f, 3.0f)));
    CHECK(conn.world().spawns.at(101).incarnation != corpse_incarnation);
    CHECK_FALSE(conn.world().spawns.at(101).is_corpse);
    conn.receive_zone_packet_for_test(encode(end_packet(10)));
    CHECK(conn.last_resync()->replaced == 1);
    CHECK(conn.resyncs_closed() == 2);
}

TEST_CASE("resync merge: a delete inside the bracket removes; a count or hash that differs is only logged") {
    test::Rig rig(resume_world());
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    const auto me = conn.world().player_id;
    conn.receive_zone_packet_for_test(encode(begin_packet(5, 0x1, 5)));
    conn.receive_zone_packet_for_test(encode(guard()));
    conn.receive_zone_packet_for_test(encode(rat()));
    conn.receive_zone_packet_for_test(encode_delete_spawn(101));
    CHECK_FALSE(conn.world().spawns.contains(101));
    // A hash that disagrees is reported only.
    conn.receive_zone_packet_for_test(encode(end_packet(5, 3, 99)));
    CHECK(conn.world().spawns.contains(me));
    CHECK(conn.world().spawns.contains(102));
    REQUIRE(conn.last_resync());
    CHECK(conn.last_resync()->records == 2);
    CHECK(conn.last_resync()->deleted == 1);
    CHECK(conn.last_resync()->swept_spawns == 0);
    CHECK_FALSE(conn.last_resync()->count_matches);
    CHECK_FALSE(conn.last_resync()->hash_matches);
    CHECK(conn.last_resync()->client_hash == resync_id_hash({me, 102}));
    CHECK(conn.state() == ConnectionState::InZone);
}

TEST_CASE("resync merge: a bracket open 30 s ends without a sweep, and its late end is ignored") {
    test::ManualClock clock;
    auto options = test::quick_options();
    options.session.clock = clock.source();
    test::Rig rig(resume_world(), options);
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    clock.hold();
    conn.receive_zone_packet_for_test(encode(begin_packet(8)));
    const auto rat_incarnation = conn.world().spawns.at(101).incarnation;
    conn.receive_zone_packet_for_test(encode(rat()));
    CHECK(conn.world().spawns.at(101).incarnation == rat_incarnation);
    clock.advance(29s);
    rig.step();
    CHECK(conn.resync_open());
    clock.advance(1s);
    rig.step();
    CHECK_FALSE(conn.resync_open());
    REQUIRE(conn.last_resync());
    CHECK(conn.last_resync()->closed == ResyncClose::TimedOut);
    // The guard was never sent, but nothing is swept on partial information; the late end changes nothing.
    conn.receive_zone_packet_for_test(encode(end_packet(8, 1, 0)));
    CHECK(conn.world().spawns.contains(102));
    CHECK(conn.last_resync()->closed == ResyncClose::TimedOut);
    // Records after it replace again.
    conn.receive_zone_packet_for_test(encode(rat()));
    CHECK(conn.world().spawns.at(101).incarnation != rat_incarnation);
}

TEST_CASE("resync merge: a begin inside a bracket closes the old one unswept; a zone change abandons one") {
    test::Rig rig(resume_world());
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    const auto me = conn.world().player_id;
    conn.receive_zone_packet_for_test(encode(begin_packet(1)));
    conn.receive_zone_packet_for_test(encode(rat()));
    conn.receive_zone_packet_for_test(encode(begin_packet(2)));
    REQUIRE(conn.last_resync());
    CHECK(conn.last_resync()->resync_id == 1);
    CHECK(conn.last_resync()->closed == ResyncClose::Superseded);
    CHECK(conn.world().spawns.contains(102));
    // The old one's end is ignored; the new one's sweeps what the new one did not see (the rat came in the old one).
    conn.receive_zone_packet_for_test(encode(end_packet(1)));
    CHECK(conn.resync_open());
    conn.receive_zone_packet_for_test(encode(guard()));
    conn.receive_zone_packet_for_test(encode(end_packet(2, 1, resync_id_hash({me, 102}))));
    CHECK_FALSE(conn.world().spawns.contains(101));
    CHECK(conn.world().spawns.contains(102));
    CHECK(conn.last_resync()->hash_matches);

    conn.receive_zone_packet_for_test(encode(begin_packet(3)));
    REQUIRE(conn.resync_open());
    rig.server.request_zone_change(2, 10, 20, 30);
    REQUIRE(rig.until([&] { return rig.conn.state() == ConnectionState::Zoning; }));
    CHECK_FALSE(conn.resync_open());
    CHECK(conn.last_resync()->resync_id == 3);
    CHECK(conn.last_resync()->closed == ResyncClose::Left);
    REQUIRE(rig.until_state(ConnectionState::InZone));
    CHECK_FALSE(conn.resync_open());
}

TEST_CASE("resync merge: without bit 3 granted no bracket opens and records replace as before") {
    // A stock world (no handshake), and a Hailstorm world with World:HailstoneResume off.
    for (const bool hello : {false, true}) {
        CAPTURE(hello);
        test::Rig rig(hello ? resume_world(kCapLiveTables) : test::MockConfig::standard());
        REQUIRE(rig.to_zone());
        auto& conn = rig.conn;
        REQUIRE_FALSE(conn.resume_granted());
        const auto rat_incarnation = conn.world().spawns.at(101).incarnation;
        conn.receive_zone_packet_for_test(encode(begin_packet(1)));
        CHECK_FALSE(conn.resync_open());
        conn.receive_zone_packet_for_test(encode(rat()));
        CHECK(conn.world().spawns.at(101).incarnation != rat_incarnation);
        conn.receive_zone_packet_for_test(encode(end_packet(1)));
        CHECK(conn.world().spawns.contains(102)); // nothing swept
        CHECK_FALSE(conn.last_resync());
        CHECK(conn.state() == ConnectionState::InZone);
    }
}
