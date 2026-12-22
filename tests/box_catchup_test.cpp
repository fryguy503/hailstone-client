// The catch-up log and resync (net/box_catchup.h, net/box_receiver.h): what the log keeps and drops, the catch-up's
// parts, and the display's end finding gaps, new epochs and bad messages and asking for a resync.
#include <doctest/doctest.h>

#include <chrono>
#include <span>
#include <string>
#include <vector>

#include "net/actor_bus.h"
#include "net/box_catchup.h"
#include "net/box_receiver.h"
#include "net/box_stream.h"
#include "net/notice_packets.h"
#include "net/opcodes.h"
#include "net/spell_packets.h"
#include "net/tribute_packets.h"
#include "net/zone_packets.h"

using namespace hailstone;
using namespace hailstone::net;
using namespace std::chrono_literals;

namespace {

AppPacket position(std::uint16_t spawn, float x) {
    SpawnPositionUpdate u;
    u.spawn_id = spawn;
    u.motion.x = x;
    return encode(u);
}

AppPacket hp(std::int16_t spawn, std::uint32_t cur) {
    HpUpdate u;
    u.spawn_id = spawn;
    u.cur_hp = cur;
    u.max_hp = 100;
    return encode(u);
}

AppPacket op(Op o, std::uint8_t mark = 1) { return AppPacket(to_wire(o), {std::byte{mark}, std::byte{0}, std::byte{0}, std::byte{0}}); }

std::vector<std::uint16_t> opcodes(const std::vector<box::StreamPacket>& v) {
    std::vector<std::uint16_t> out;
    for (const auto& p : v) out.push_back(p.packet.opcode);
    return out;
}

} // namespace

TEST_CASE("Catch-up log: kept in order, the newest per key, presentation and the box's own left out") {
    box::CatchupLog log;
    log.record(box::Stream::World, op(Op::GuildsList), 1);       // login, kept
    log.record(box::Stream::Zone, op(Op::ZoneSpawns), 1);         // zone, kept
    log.record(box::Stream::Zone, position(5, 1.0f), 1);          // latest per spawn
    log.record(box::Stream::Zone, hp(5, 50), 1);
    log.record(box::Stream::Zone, position(5, 2.0f), 1);          // replaces the first, at its own place
    log.record(box::Stream::Zone, op(Op::ChannelMessage), 1);     // presentation: never logged
    log.record(box::Stream::World, op(Op::ZoneServerInfo), 1);    // local
    log.record(box::Stream::Zone, op(Op::ShopPlayerBuy), 1);      // drop: forwarded, not logged
    log.record(box::Stream::Zone, op(Op::TimeOfDay), 1);          // live: made at the catch-up
    log.record(box::Stream::Zone, op(Op::ExpUpdate, 1), 1);       // latest per connection
    log.record(box::Stream::Zone, op(Op::ExpUpdate, 2), 1);
    const auto p = log.packets();
    CHECK(opcodes(p) == std::vector<std::uint16_t>{to_wire(Op::GuildsList), to_wire(Op::ZoneSpawns), to_wire(Op::HPUpdate),
                                                   to_wire(Op::ClientUpdate), to_wire(Op::ExpUpdate)});
    const auto moved = decode_spawn_position_update(p[3].packet);
    REQUIRE(moved);
    CHECK(moved->motion.x == doctest::Approx(2.0f));
    CHECK(p[4].packet.data[0] == std::byte{2});
    CHECK(log.size() == 5);
}

TEST_CASE("Catch-up log: a zone change clears the zone's entries; a despawn its spawn's; a new login all") {
    box::CatchupLog log;
    log.record(box::Stream::World, op(Op::GuildsList), 1);
    log.record(box::Stream::Zone, op(Op::ZoneSpawns), 1);
    log.record(box::Stream::Zone, position(7, 1.0f), 1);
    log.record(box::Stream::Zone, hp(7, 10), 1);
    log.record(box::Stream::Zone, position(8, 1.0f), 1);
    log.record(box::Stream::Zone, encode_delete_spawn(7), 1);
    // Spawn 7's position and hit points go; its DeleteSpawn stays (it may have come in ZoneSpawns).
    CHECK(opcodes(log.packets()) == std::vector<std::uint16_t>{to_wire(Op::GuildsList), to_wire(Op::ZoneSpawns),
                                                               to_wire(Op::ClientUpdate), to_wire(Op::DeleteSpawn)});
    // The next zone: only the login's entries stay, and the new zone's come after them.
    log.record(box::Stream::Zone, op(Op::NewZone), 2);
    CHECK(opcodes(log.packets()) == std::vector<std::uint16_t>{to_wire(Op::GuildsList), to_wire(Op::NewZone)});
    log.clear();
    CHECK(log.packets().empty());
}

TEST_CASE("Catch-up log: thousands of updates compact to one per spawn") {
    box::CatchupLog log;
    for (int i = 0; i < 20000; ++i)
        log.record(box::Stream::Zone, position(static_cast<std::uint16_t>(i % 10), static_cast<float>(i)), 1);
    const auto p = log.packets();
    CHECK(p.size() == 10);
    for (const auto& e : p) {
        const auto u = decode_spawn_position_update(e.packet);
        REQUIRE(u);
        CHECK(u->motion.x >= 19990.0f); // each the newest
    }
}

TEST_CASE("Catch-up: begin, parts of at most 1 MiB, end; they round trip") {
    box::Header h;
    h.epoch = *box::epoch_from_uuid(actors::new_uuid());
    h.zone_generation = 4;
    std::vector<box::StreamPacket> packets;
    for (int i = 0; i < 40; ++i)
        packets.push_back({box::Stream::Zone, AppPacket(0x1000, std::vector<std::byte>(100'000, std::byte{1}))});
    const auto msgs = box::encode_catchup(h, packets, 77);
    REQUIRE(msgs.size() >= 6); // begin, at least four parts of 1 MiB for 4 MB, end
    std::size_t got = 0;
    std::uint32_t parts = 0;
    for (std::size_t i = 0; i < msgs.size(); ++i) {
        const auto m = box::parse_box_message(msgs[i]);
        REQUIRE(m);
        CHECK(m->header.zone_generation == 4);
        if (i == 0) {
            CHECK(m->header.kind == box::Kind::CatchupBegin);
            parts = m->catchup_parts;
        } else if (i + 1 == msgs.size()) {
            CHECK(m->header.kind == box::Kind::CatchupEnd);
            CHECK(m->catchup_parts == parts);
            CHECK(m->live_sequence == 77);
        } else {
            CHECK(m->header.kind == box::Kind::CatchupPart);
            CHECK(m->header.sequence == i - 1);
            CHECK(msgs[i].size() <= box::kMaxCatchupPart);
            got += m->packets.size();
        }
    }
    CHECK(parts == msgs.size() - 2);
    CHECK(got == packets.size());
    for (std::size_t n = 0; n < msgs.back().size(); ++n) CHECK_FALSE(box::parse_box_message(std::span(msgs.back()).first(n)));
}

namespace {

struct BoxSide {
    box::Header h;
    std::uint64_t seq = 0;
    BoxSide() { h.epoch = *box::epoch_from_uuid(actors::new_uuid()); }
    std::vector<std::byte> live(Op o) {
        box::Header x = h;
        x.sequence = seq++;
        return box::encode_packets(x, std::vector<box::StreamPacket>{{box::Stream::Zone, op(o)}});
    }
    std::vector<std::vector<std::byte>> catchup(std::vector<box::StreamPacket> packets) {
        return box::encode_catchup(h, packets, seq);
    }
};

box::StreamReceiver::Result feed(box::StreamReceiver& r, const std::vector<std::vector<std::byte>>& msgs,
                                 box::StreamReceiver::Clock::time_point now) {
    box::StreamReceiver::Result last;
    for (const auto& m : msgs) {
        auto x = r.receive(m, now);
        if (x.reset || !x.packets.empty() || x.resync) last = std::move(x);
    }
    return last;
}

} // namespace

TEST_CASE("Stream receiver: a new display asks for a resync, builds from the catch-up, then follows the stream") {
    BoxSide box;
    box::StreamReceiver r;
    const auto now = box::StreamReceiver::Clock::now();
    (void)box.live(Op::HPUpdate); // sent before the display listened
    auto first = r.receive(box.live(Op::HPUpdate), now);
    CHECK(r.state() == box::StreamReceiver::State::NoCopy);
    REQUIRE(first.resync);
    const auto ask = box::parse_box_message(*first.resync);
    REQUIRE(ask);
    CHECK(ask->header.kind == box::Kind::Resync);
    // Live messages while waiting do not apply and do not ask again.
    auto waiting = r.receive(box.live(Op::ManaChange), now);
    CHECK(waiting.packets.empty());
    CHECK_FALSE(waiting.resync);
    // The catch-up: the copy built again, then the stream from the end's sequence.
    auto built = feed(r, box.catchup({{box::Stream::Zone, op(Op::ZoneSpawns)}}), now);
    CHECK(built.reset);
    CHECK(opcodes(built.packets) == std::vector<std::uint16_t>{to_wire(Op::ZoneSpawns)});
    CHECK(r.valid());
    auto next = r.receive(box.live(Op::HPUpdate), now);
    CHECK(opcodes(next.packets) == std::vector<std::uint16_t>{to_wire(Op::HPUpdate)});
    CHECK(r.resyncs_asked() == 1);
}

TEST_CASE("Stream receiver: a catch-up expected unasked is not asked for, unless it does not come") {
    BoxSide box;
    box::StreamReceiver r;
    const auto now = box::StreamReceiver::Clock::now();
    r.expect_catchup(now);
    // What comes ahead of it (the box's own state, answering the watch) asks for nothing.
    auto ahead = r.receive(box.live(Op::HPUpdate), now);
    CHECK_FALSE(ahead.resync);
    CHECK_FALSE(r.tick(now + box::StreamReceiver::kResyncRetry / 2));
    auto built = feed(r, box.catchup({{box::Stream::Zone, op(Op::ZoneSpawns)}}), now);
    CHECK(built.reset);
    CHECK(r.valid());
    CHECK(r.resyncs_asked() == 0);

    // One that never comes is asked for after kResyncRetry.
    box::StreamReceiver late;
    late.expect_catchup(now);
    CHECK_FALSE(late.receive(box.live(Op::HPUpdate), now).resync);
    CHECK(late.tick(now + box::StreamReceiver::kResyncRetry));
    CHECK(late.resyncs_asked() == 1);
}

TEST_CASE("Stream receiver: chat lines are part of the stream: in order once live, a gap before them asks again") {
    BoxSide box;
    box::StreamReceiver r;
    const auto now = box::StreamReceiver::Clock::now();
    auto chat = [&](std::uint64_t number, std::string text) {
        box::Header x = box.h;
        x.sequence = box.seq++;
        box::ChatLine l;
        l.number = number;
        l.event.text = std::move(text);
        return box::encode_chat_lines(x, std::span(&l, 1));
    };
    // Waiting for a catch-up: a line applies to nothing.
    CHECK(r.receive(chat(1, "early"), now).chat.empty());
    (void)feed(r, box.catchup({}), now);
    REQUIRE(r.valid());
    auto got = r.receive(chat(2, "live"), now);
    REQUIRE(got.chat.size() == 1);
    CHECK(got.chat[0].number == 2);
    CHECK(got.chat[0].event.text == "live");
    // A line lost: the next shows the gap.
    (void)chat(3, "lost");
    auto after = r.receive(chat(4, "after"), now);
    CHECK(after.chat.empty());
    CHECK(after.resync);
    CHECK_FALSE(r.valid());
}

TEST_CASE("Stream receiver: an attach request round trips, and is no part of the stream") {
    BoxSide box;
    box::Header h = box.h;
    h.zone_generation = 4;
    const auto ask = box::encode_attach_request(h);
    const auto parsed = box::parse_box_message(ask);
    REQUIRE(parsed);
    CHECK(parsed->header.kind == box::Kind::AttachRequest);
    CHECK(parsed->header.epoch == box.h.epoch);
    CHECK(parsed->header.zone_generation == 4);
    CHECK(box::box_request(box::Kind::AttachRequest));
    CHECK_FALSE(box::from_display(box::Kind::AttachRequest));
    for (std::size_t n = 0; n < ask.size(); ++n) CHECK_FALSE(box::parse_box_message(std::span(ask).first(n)));
    auto longer = ask;
    longer.push_back(std::byte{0});
    CHECK_FALSE(box::parse_box_message(longer)); // (the header alone)

    // A receiver following the stream takes it as nothing: no gap, no resync, the copy still valid.
    box::StreamReceiver r;
    const auto now = box::StreamReceiver::Clock::now();
    (void)feed(r, box.catchup({{box::Stream::Zone, op(Op::ZoneSpawns)}}), now);
    REQUIRE(r.valid());
    const auto taken = r.receive(ask, now);
    CHECK_FALSE(taken.reset);
    CHECK_FALSE(taken.resync);
    CHECK(taken.packets.empty());
    CHECK(r.valid());
    CHECK(opcodes(r.receive(box.live(Op::HPUpdate), now).packets) == std::vector<std::uint16_t>{to_wire(Op::HPUpdate)});
    CHECK(r.resyncs_asked() == 0);
}

TEST_CASE("Stream receiver: a gap, a bad message or a new epoch ask for a resync; old messages are dropped") {
    BoxSide box;
    box::StreamReceiver r;
    auto now = box::StreamReceiver::Clock::now();
    (void)feed(r, box.catchup({}), now);
    REQUIRE(r.valid());
    const auto again = box.live(Op::HPUpdate);
    CHECK(r.receive(again, now).packets.size() == 1);
    CHECK(r.receive(again, now).packets.empty()); // the same one twice: dropped
    (void)box.live(Op::HPUpdate);                   // lost
    auto gap = r.receive(box.live(Op::HPUpdate), now);
    CHECK(gap.resync);
    CHECK_FALSE(r.valid());
    // Unanswered, it is asked again after a second, not before.
    CHECK_FALSE(r.tick(now + 500ms));
    CHECK(r.tick(now + 1100ms));
    (void)feed(r, box.catchup({}), now);
    REQUIRE(r.valid());
    // Bytes that are no message: a gap.
    CHECK(r.receive(std::vector<std::byte>{std::byte{1}}, now).resync);
    (void)feed(r, box.catchup({}), now);
    REQUIRE(r.valid());
    // The box started again: its stream is another epoch.
    BoxSide restarted;
    CHECK(r.receive(restarted.live(Op::HPUpdate), now).resync);
    CHECK(feed(r, restarted.catchup({}), now).reset);
    CHECK(r.valid());
    // A catch-up with a part missing is refused.
    BoxSide third;
    auto msgs = third.catchup({{box::Stream::Zone, AppPacket(0x1000, std::vector<std::byte>(box::kMaxCatchupPart, std::byte{0}))},
                               {box::Stream::Zone, AppPacket(0x1000, std::vector<std::byte>(16, std::byte{0}))}});
    REQUIRE(msgs.size() == 4);
    msgs.erase(msgs.begin() + 1);
    CHECK(feed(r, msgs, now + 5s).resync);
    CHECK_FALSE(r.valid());
}

TEST_CASE("Stream receiver: a message of a newer zone generation says the box changed zone, once") {
    BoxSide box;
    box::StreamReceiver r;
    const auto now = box::StreamReceiver::Clock::now();
    CHECK_FALSE(feed(r, box.catchup({}), now).zone_changed); // (a copy built from nothing follows no change)
    REQUIRE(r.valid());
    CHECK_FALSE(r.receive(box.live(Op::HPUpdate), now).zone_changed);
    box.h.zone_generation += 1;
    auto moved = r.receive(box.live(Op::HPUpdate), now);
    CHECK(moved.zone_changed);
    CHECK(moved.packets.size() == 1);
    CHECK(r.zone_generation() == box.h.zone_generation);
    CHECK_FALSE(r.receive(box.live(Op::HPUpdate), now).zone_changed);
    // A watch is the display's, never part of the box's stream: as a gap.
    CHECK(r.receive(box::encode_watch(box.h, box::Watch::Copy), now).resync);
}

TEST_CASE("Catch-up: the timer packets it makes from live state round trip") {
    const auto d = decode_discipline_timer(encode(DisciplineTimer{3, 600}));
    REQUIRE(d);
    CHECK(d->timer_id == 3);
    CHECK(d->seconds == 600);
    CHECK(encode(DisciplineTimer{}).data.size() == 12);
    const auto l = decode_linked_reuse(encode(LinkedReuse{5, 2000, 1700}));
    REQUIRE(l);
    CHECK(l->timer_id == 5);
    CHECK(l->end_time == 2000);
    CHECK(l->start_time == 1700);
    const auto r = decode_item_recast_delay(encode(ItemRecastDelay{120, 7, true}));
    REQUIRE(r);
    CHECK(r->delay_s == 120);
    CHECK(r->type == 7);
    CHECK(r->ignore_casting);
    CHECK(encode(ItemRecastDelay{}).data.size() == 12);
    const auto t = decode_tribute_timer(encode_tribute_timer(90'000));
    REQUIRE(t);
    CHECK(*t == 90'000);
}
