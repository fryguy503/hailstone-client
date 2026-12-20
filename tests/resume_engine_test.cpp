// Zone resume, change CR3 (net/resume_engine.h; Hailstorm's client-resume.md sections 6 and 12): the resume engine's
// decisions alone, the session's end causes and last receive it reads, and the connection resuming against the mock
// server: silence and OP_OutOfSession start it, the hello goes to the offer's hosts in order, the answers are acted on,
// the gap's rules hold, and a stock EQEmu server (no offer) never resumes. Also the planned move (CR4) and a crash
// takeover's clean-up (CR6, section 9).
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "manual_clock.h"
#include "mock_server/harness.h"
#include "mq_test_world.h"
#include "mock_server/soe_endpoint.h"
#include "net/handshake_packets.h"
#include "net/opcodes.h"
#include "net/resume_engine.h"
#include "net/resume_packets.h"
#include "net/session.h"
#include "game/spells.h"
#include "net/zone_packets.h"

using namespace hailstone;
using namespace hailstone::net;
using namespace std::chrono_literals;

namespace {

using Clock = ResumeEngine::Clock;

ResumeToken token_of(std::uint8_t b) {
    ResumeToken t{};
    t.fill(std::byte{b});
    return t;
}

ResumePacket make_offer(std::vector<ResumeTarget> targets, std::uint8_t token = 1, std::uint16_t silence_ms = 2000,
                        std::uint16_t window_s = 90) {
    ResumePacket v;
    v.kind = static_cast<std::uint16_t>(ResumeKind::Offer);
    v.silence_ms = silence_ms;
    v.window_s = window_s;
    v.refresh_s = 30;
    v.token = token_of(token);
    v.targets = std::move(targets);
    return v;
}

ResumeTarget owner(std::string host, std::uint16_t port = 7000) { return {kResumeRoleOwner, port, std::move(host)}; }
ResumeTarget backup(std::string host, std::uint16_t port = 7000) { return {kResumeRoleBackup, port, std::move(host)}; }

ResumePacket refused(std::uint16_t reason, std::uint16_t retry_ms = 0, std::optional<ResumeTarget> target = {}) {
    ResumePacket v;
    v.kind = static_cast<std::uint16_t>(ResumeKind::Refused);
    v.reason = reason;
    v.retry_ms = retry_ms;
    if (target) v.targets = {*target};
    return v;
}

ResumePacket accepted(std::uint32_t player_id = 7, std::uint32_t resync_id = 5,
                      std::uint32_t flags = kResumeAcceptedSameHost) {
    ResumePacket v;
    v.kind = static_cast<std::uint16_t>(ResumeKind::Accepted);
    v.flags = flags;
    v.player_id = player_id;
    v.resync_id = resync_id;
    return v;
}

} // namespace

TEST_CASE("resume engine: the shared numbers") {
    CHECK(kResumeAttemptRequestInterval == 250ms);
    CHECK(kResumeAttemptConnectTimeout == 2000ms);
    CHECK(kResumeAnswerWait == 2000ms);
    CHECK(kResumeMoveFenceWait == 3000ms);
    CHECK(kResumeMoveAnswerWait == 4000ms);
    CHECK(resume_backoff(0) == 500ms);
    CHECK(resume_backoff(1) == 1000ms);
    CHECK(resume_backoff(2) == 2000ms);
    CHECK(resume_backoff(9) == 2000ms);
    CHECK(kResumeChatQueue == 16);
    CHECK(std::string(kResumeRefusedLine) == "You cannot do that while reconnecting.");
    CHECK(std::string(kResumeBannerText) == "Reconnecting to the zone...");
    CHECK(std::string(resume_refused_name(6)) == "superseded");
    CHECK(std::string(resume_refused_name(99)) == "unknown reason");

    ResumeEngine e;
    CHECK_FALSE(e.armed());
    CHECK(e.silence() == 2000ms);
    CHECK(e.window() == 90000ms);
    e.offer(make_offer({}, 1)); // no target: not held
    CHECK_FALSE(e.armed());
    e.offer(make_offer({owner("a")}, 1, 0, 0));
    CHECK(e.armed());
    CHECK(e.silence() == 2000ms); // defaults for zero
    CHECK(e.window() == 90000ms);
    e.offer(make_offer({owner("a")}, 1, 300, 45));
    CHECK(e.silence() == 1000ms); // kept within 1000-10000
    CHECK(e.window() == 45000ms);
    e.offer(make_offer({owner("a")}, 1, 60000));
    CHECK(e.silence() == 10000ms);
}

TEST_CASE("resume engine: nothing starts unarmed; one target is asked at once") {
    ResumeEngine e;
    const auto t0 = Clock::time_point{} + 1h;
    e.start(kResumeHelloSilence, t0, t0 + 2s);
    CHECK_FALSE(e.resuming());

    e.offer(make_offer({owner("a")}, 3));
    e.start(kResumeHelloSilence, t0, t0 + 2s);
    REQUIRE(e.resuming());
    CHECK(e.silence_began() == t0);
    auto a = e.next_attempt(t0 + 2s);
    REQUIRE(a);
    CHECK(a->target == owner("a"));
    CHECK(a->number == 1);
    CHECK(a->flags == kResumeHelloSilence);
    CHECK_FALSE(a->named);
    CHECK(e.token() == token_of(3));
    CHECK(e.in_flight());
    CHECK_FALSE(e.next_attempt(t0 + 3s)); // one at a time
    // No session: the backoff 0.5, 1, 2, 2 s, always the owner.
    auto now = t0 + 4s;
    const std::vector<std::chrono::milliseconds> gaps{500ms, 1000ms, 2000ms, 2000ms};
    for (std::size_t i = 0; i < gaps.size(); ++i) {
        CAPTURE(i);
        CHECK(e.attempt_failed(now) == ResumeEngine::Step::Continue);
        CHECK_FALSE(e.next_attempt(now + gaps[i] - 1ms));
        a = e.next_attempt(now + gaps[i]);
        REQUIRE(a);
        CHECK(a->target == owner("a"));
        CHECK(a->number == i + 2);
        now += gaps[i] + 2s;
    }
    // Another cause after the start: the next hellos carry it.
    e.add_cause(kResumeHelloOutOfSession);
    CHECK(e.attempt_failed(now) == ResumeEngine::Step::Continue);
    a = e.next_attempt(now + 2s);
    REQUIRE(a);
    CHECK(a->flags == (kResumeHelloSilence | kResumeHelloOutOfSession));
    // A newer offer while resuming: its token is the one sent.
    e.offer(make_offer({owner("a")}, 4));
    CHECK(e.token() == token_of(4));
    // The window counts from the silence.
    CHECK_FALSE(e.expired(t0 + 90s - 1ms));
    CHECK(e.expired(t0 + 90s));
    const auto s = e.finish(ResumeEnd::WindowPassed, t0 + 90s);
    CHECK(s.end == ResumeEnd::WindowPassed);
    CHECK(s.attempts == 6);
    CHECK(s.gap == 90s);
    CHECK(s.resuming == 88s);
    CHECK_FALSE(e.resuming());
    CHECK(e.armed()); // the offer stays until the zone is left
    e.disarm();
    CHECK_FALSE(e.armed());
}

TEST_CASE("resume engine: the backup first, then the owner; a hello's answer and its wait") {
    ResumeEngine e;
    const auto t0 = Clock::time_point{} + 1h;
    e.offer(make_offer({owner("p"), backup("b")}));
    e.start(kResumeHelloSilence, t0, t0 + 2s);
    auto a = e.next_attempt(t0 + 2s);
    REQUIRE(a);
    CHECK(a->target == backup("b"));
    e.hello_sent(t0 + 2100ms);
    CHECK(e.hello_out());
    CHECK_FALSE(e.answer_overdue(t0 + 4099ms));
    CHECK(e.answer_overdue(t0 + 4100ms));
    CHECK(e.attempt_failed(t0 + 4100ms) == ResumeEngine::Step::Continue);
    a = e.next_attempt(t0 + 4600ms);
    REQUIRE(a);
    CHECK(a->target == owner("p"));
    CHECK(e.attempt_failed(t0 + 5s) == ResumeEngine::Step::Continue);
    a = e.next_attempt(t0 + 6s);
    REQUIRE(a);
    CHECK(a->target == backup("b"));
    // Another kind of packet is no answer.
    ResumePacket offer = make_offer({owner("p")});
    CHECK(e.answer(offer, t0 + 6s) == ResumeEngine::Step::Continue);
    CHECK(e.in_flight());
    CHECK(e.answer(accepted(7, 5, kResumeAcceptedFailover), t0 + 6500ms) == ResumeEngine::Step::Switch);
    const auto s = e.finish(ResumeEnd::Resumed, t0 + 6500ms);
    CHECK(s.where == "b:7000");
    CHECK(s.accepted_flags == kResumeAcceptedFailover);
    CHECK(s.player_id == 7);
    CHECK(s.resync_id == 5);
    CHECK(s.attempts == 3);
}

TEST_CASE("resume engine: refusals") {
    const auto t0 = Clock::time_point{} + 1h;
    SUBCASE("4 (loading) and 7 (rate limited) ask the same host again after retry_ms, 500 ms without one") {
        ResumeEngine e;
        e.offer(make_offer({owner("p"), backup("b")}));
        e.start(kResumeHelloSilence, t0, t0);
        REQUIRE(e.next_attempt(t0)->target == backup("b"));
        CHECK(e.answer(refused(kResumeRefusedLoading, 700), t0) == ResumeEngine::Step::Continue);
        CHECK_FALSE(e.next_attempt(t0 + 699ms));
        REQUIRE(e.next_attempt(t0 + 700ms)->target == backup("b"));
        CHECK(e.answer(refused(kResumeRefusedRateLimited, 0), t0 + 1s) == ResumeEngine::Step::Continue);
        CHECK_FALSE(e.next_attempt(t0 + 1499ms));
        REQUIRE(e.next_attempt(t0 + 1500ms)->target == backup("b"));
    }
    SUBCASE("3 with the owner's endpoint: that endpoint next, at once; one that then does not answer drops out") {
        ResumeEngine e;
        e.offer(make_offer({owner("p")}));
        e.start(kResumeHelloSilence, t0, t0);
        REQUIRE(e.next_attempt(t0)->target == owner("p"));
        CHECK(e.answer(refused(kResumeRefusedNotOwner, 0, owner("q", 7100)), t0) == ResumeEngine::Step::Continue);
        auto a = e.next_attempt(t0);
        REQUIRE(a);
        CHECK(a->target == owner("q", 7100));
        CHECK(a->named);
        // Loading there: the same named endpoint again.
        CHECK(e.answer(refused(kResumeRefusedLoading, 500), t0) == ResumeEngine::Step::Continue);
        a = e.next_attempt(t0 + 500ms);
        REQUIRE(a);
        CHECK(a->target == owner("q", 7100));
        CHECK(a->named);
        // No answer: dropped; the offer's owner again.
        CHECK(e.attempt_failed(t0 + 3s) == ResumeEngine::Step::Continue);
        a = e.next_attempt(t0 + 4s);
        REQUIRE(a);
        CHECK(a->target == owner("p"));
        CHECK_FALSE(a->named);
        // It names q again: q is out for this resume, so the owner is asked again.
        CHECK(e.answer(refused(kResumeRefusedNotOwner, 0, owner("q", 7100)), t0 + 4s) == ResumeEngine::Step::Continue);
        a = e.next_attempt(t0 + 4s);
        REQUIRE(a);
        CHECK(a->target == owner("p"));
    }
    SUBCASE("3 without an endpoint and no retry: the host is out; none left ends it") {
        ResumeEngine e;
        e.offer(make_offer({owner("p")}));
        e.start(kResumeHelloSilence, t0, t0);
        REQUIRE(e.next_attempt(t0));
        CHECK(e.answer(refused(kResumeRefusedNotOwner, 0), t0) == ResumeEngine::Step::Stop);
        CHECK(e.stop_reason() == ResumeEnd::NoHost);
    }
    SUBCASE("3 without an endpoint, with a retry: the same host after it") {
        ResumeEngine e;
        e.offer(make_offer({owner("p")}));
        e.start(kResumeHelloSilence, t0, t0);
        REQUIRE(e.next_attempt(t0));
        CHECK(e.answer(refused(kResumeRefusedNotOwner, 500), t0) == ResumeEngine::Step::Continue);
        REQUIRE(e.next_attempt(t0 + 500ms)->target == owner("p"));
    }
    SUBCASE("1, 2, 5, 6, 8 and an unknown reason: the token is dead") {
        for (const std::uint16_t reason : {std::uint16_t{1}, std::uint16_t{2}, std::uint16_t{5}, std::uint16_t{6}, std::uint16_t{8}, std::uint16_t{42}}) {
            CAPTURE(reason);
            ResumeEngine e;
            e.offer(make_offer({owner("p"), backup("b")}));
            e.start(kResumeHelloSilence, t0, t0);
            REQUIRE(e.next_attempt(t0));
            CHECK(e.answer(refused(reason, 500), t0) == ResumeEngine::Step::Stop);
            CHECK(e.stop_reason() == ResumeEnd::Refused);
            const auto s = e.finish(ResumeEnd::Refused, t0 + 1s);
            CHECK(s.reason == reason);
            CHECK(s.where == "b:7000");
        }
    }
}

TEST_CASE("resume engine: the old session heard again") {
    const auto t0 = Clock::time_point{} + 1h;
    SUBCASE("no hello out: the attempt is dropped and the resume ends") {
        ResumeEngine e;
        e.offer(make_offer({owner("p")}));
        e.start(kResumeHelloSilence, t0, t0 + 2s);
        REQUIRE(e.next_attempt(t0 + 2s));
        CHECK(e.old_heard());
        CHECK(e.stop_reason() == ResumeEnd::Recovered);
        CHECK_FALSE(e.in_flight());
    }
    SUBCASE("a hello out: its answer decides") {
        for (const int outcome : {0, 1, 2}) {
            CAPTURE(outcome);
            ResumeEngine e;
            e.offer(make_offer({owner("p")}));
            e.start(kResumeHelloSilence, t0, t0 + 2s);
            REQUIRE(e.next_attempt(t0 + 2s));
            e.hello_sent(t0 + 2s);
            CHECK_FALSE(e.old_heard());
            CHECK(e.recovering());
            CHECK_FALSE(e.old_heard()); // once
            if (outcome == 0) {
                CHECK(e.answer(accepted(), t0 + 3s) == ResumeEngine::Step::Switch); // the zone moved us already
            } else if (outcome == 1) {
                CHECK(e.answer(refused(kResumeRefusedRateLimited, 500), t0 + 3s) == ResumeEngine::Step::Stop);
                CHECK(e.stop_reason() == ResumeEnd::Recovered);
            } else {
                CHECK(e.attempt_failed(t0 + 4s) == ResumeEngine::Step::Stop);
                CHECK(e.stop_reason() == ResumeEnd::Recovered);
            }
            CHECK_FALSE(e.next_attempt(t0 + 10s));
        }
    }
}

TEST_CASE("resume engine: a late answer") {
    const auto t0 = Clock::time_point{} + 1h;
    const auto overdue = [&](ResumeEngine& e) {
        e.offer(make_offer({owner("p"), backup("b")}));
        e.start(kResumeHelloSilence, t0, t0);
        REQUIRE(e.next_attempt(t0));
        e.hello_sent(t0 + 100ms);
        REQUIRE(e.answer_overdue(t0 + 2100ms));
        CHECK(e.attempt_failed(t0 + 2100ms, true) == ResumeEngine::Step::Continue);
        REQUIRE(e.late());
        CHECK(e.late()->target == backup("b"));
        CHECK(e.late()->number == 1);
        const auto a = e.next_attempt(t0 + 2600ms);
        REQUIRE(a);
        CHECK(a->target == owner("p"));
    };
    SUBCASE("a late accepted switches to the late attempt") {
        ResumeEngine e;
        overdue(e);
        CHECK(e.late_answer(accepted(7, 9)) == ResumeEngine::Step::Switch);
        CHECK_FALSE(e.late());
        CHECK_FALSE(e.in_flight());
        const auto s = e.finish(ResumeEnd::Resumed, t0 + 3s);
        CHECK(s.where == "b:7000");
        CHECK(s.resync_id == 9);
    }
    SUBCASE("refused 6 waits for the late attempt; its accepted switches") {
        ResumeEngine e;
        overdue(e);
        e.hello_sent(t0 + 2700ms);
        CHECK(e.answer(refused(kResumeRefusedSuperseded), t0 + 2800ms) == ResumeEngine::Step::Continue);
        CHECK(e.waiting_late());
        CHECK_FALSE(e.next_attempt(t0 + 4s));
        CHECK(e.late_tick(t0 + 4s) == ResumeEngine::Step::Continue);
        CHECK(e.late_answer(accepted()) == ResumeEngine::Step::Switch);
        CHECK(e.finish(ResumeEnd::Resumed, t0 + 4s).where == "b:7000");
    }
    SUBCASE("refused 6 stands when the late attempt says nothing in 2 s, or goes, or refuses") {
        for (const int outcome : {0, 1, 2}) {
            CAPTURE(outcome);
            ResumeEngine e;
            overdue(e);
            e.hello_sent(t0 + 2700ms);
            CHECK(e.answer(refused(kResumeRefusedSuperseded), t0 + 2800ms) == ResumeEngine::Step::Continue);
            if (outcome == 0) {
                CHECK(e.late_tick(t0 + 4799ms) == ResumeEngine::Step::Continue);
                CHECK(e.late_tick(t0 + 4800ms) == ResumeEngine::Step::Stop);
            } else if (outcome == 1) {
                CHECK(e.late_gone() == ResumeEngine::Step::Stop);
            } else {
                CHECK(e.late_answer(refused(kResumeRefusedLoading, 500)) == ResumeEngine::Step::Stop);
            }
            CHECK(e.stop_reason() == ResumeEnd::Refused);
            const auto s = e.finish(ResumeEnd::Refused, t0 + 5s);
            CHECK(s.reason == kResumeRefusedSuperseded);
            CHECK(s.where == "p:7000");
        }
    }
    SUBCASE("without a late attempt refused 6 ends the resume at once") {
        ResumeEngine e;
        e.offer(make_offer({owner("p")}));
        e.start(kResumeHelloSilence, t0, t0);
        REQUIRE(e.next_attempt(t0));
        CHECK(e.answer(refused(kResumeRefusedSuperseded), t0 + 1s) == ResumeEngine::Step::Stop);
        CHECK(e.stop_reason() == ResumeEnd::Refused);
    }
    SUBCASE("a late refusal without a wait lets it go; the resume goes on") {
        ResumeEngine e;
        overdue(e);
        CHECK(e.late_answer(refused(kResumeRefusedLoading, 500)) == ResumeEngine::Step::Continue);
        CHECK_FALSE(e.late());
        CHECK(e.in_flight());
    }
}

TEST_CASE("resume engine: the gap's rules by opcode") {
    CHECK(resume_gap_rule(to_wire(Op::ClientUpdate)) == ResumeGapRule::Drop);
    CHECK(resume_gap_rule(to_wire(Op::ChannelMessage)) == ResumeGapRule::Queue);
    CHECK(resume_gap_rule(to_wire(Op::Emote)) == ResumeGapRule::Queue);
    CHECK(resume_gap_rule(to_wire(Op::Camp)) == ResumeGapRule::Hold);
    for (const Op op : {Op::MoveItem, Op::LootRequest, Op::TradeRequest, Op::ShopRequest, Op::ShopPlayerBuy,
                        Op::CastSpell, Op::ZoneChange, Op::ClickDoor, Op::DeleteItem})
        CHECK(resume_gap_rule(to_wire(op)) == ResumeGapRule::Refuse);
    // State-changing actions past the first list (review of C5-4c).
    for (const Op op : {Op::MoveMultipleItems, Op::ItemVerifyRequest, Op::TradeSkillCombine, Op::ApplyPoison,
                        Op::CombatAbility, Op::PetCommands, Op::AltCurrencyPurchase, Op::AdventureMerchantPurchase})
        CHECK(resume_gap_rule(to_wire(op)) == ResumeGapRule::Refuse);
    CHECK(resume_gap_rule(to_wire(Op::TargetMouse)) == ResumeGapRule::Target);
    CHECK(resume_gap_rule(to_wire(Op::TargetCommand)) == ResumeGapRule::Target);
    CHECK(resume_gap_rule(to_wire(Op::Consider)) == ResumeGapRule::Quiet);
    CHECK(resume_gap_rule(kOpHailstoneResumeRequest) == ResumeGapRule::Quiet);
}

// ---- the session ----

TEST_CASE("resume session: why a session ended, its last receive, and a keepalive now") {
    test::ManualClock clock;
    clock.hold();
    SessionOptions o;
    o.hold_time = 0ms;
    o.service_interval = 2ms;
    o.clock = clock.source();
    const auto pump_until = [&](test::SoeEndpoint& server, Session& s, const std::function<bool()>& done) {
        return test::pump([&] { s.update(); server.poll(); }, done);
    };
    {
        test::SoeEndpoint server;
        auto s = Session::create(o);
        CHECK_FALSE(s->last_received());
        CHECK(s->ended_by() == SessionEnd::None);
        s->connect("127.0.0.1", server.port());
        REQUIRE(pump_until(server, *s, [&] { return s->state() == SessionState::Connected; }));
        const auto first = s->last_received();
        REQUIRE(first);
        clock.advance(3s);
        server.send_keepalive();
        REQUIRE(pump_until(server, *s, [&] { return s->last_received() && *s->last_received() == *first + 3s; }));
        const int before = server.stats.keepalives_in;
        s->send_keepalive();
        REQUIRE(pump_until(server, *s, [&] { return server.stats.keepalives_in == before + 1; }));
        server.send_out_of_session();
        REQUIRE(pump_until(server, *s, [&] { return s->state() == SessionState::Disconnected; }));
        CHECK(s->ended_by() == SessionEnd::OutOfSession);
    }
    {
        test::SoeEndpoint server;
        auto s = Session::create(o);
        s->connect("127.0.0.1", server.port());
        REQUIRE(pump_until(server, *s, [&] { return s->state() == SessionState::Connected; }));
        s->simulate_socket_loss();
        REQUIRE(pump_until(server, *s, [&] { return s->state() == SessionState::Disconnected; }));
        CHECK(s->ended_by() == SessionEnd::Socket);
    }
    {
        test::SoeEndpoint server;
        auto s = Session::create(o);
        s->connect("127.0.0.1", server.port());
        REQUIRE(pump_until(server, *s, [&] { return s->state() == SessionState::Connected; }));
        CHECK(s->ended_by() == SessionEnd::None);
        server.send_disconnect();
        REQUIRE(pump_until(server, *s, [&] { return s->state() == SessionState::Disconnected; }));
        CHECK(s->ended_by() == SessionEnd::Server);
        s->send_keepalive(); // not connected: nothing
    }
    {
        test::SoeEndpoint server;
        auto s = Session::create(o);
        s->connect("127.0.0.1", server.port());
        REQUIRE(pump_until(server, *s, [&] { return s->state() == SessionState::Connected; }));
        s->disconnect();
        REQUIRE(pump_until(server, *s, [&] { return s->state() == SessionState::Disconnected; }));
        CHECK(s->ended_by() == SessionEnd::Owner);
    }
    {
        // Nobody answers: the connect timeout.
        test::SoeEndpoint silent;
        auto s = Session::create(o);
        s->connect("127.0.0.1", silent.port());
        clock.advance(11s);
        REQUIRE(test::pump([&] { s->update(); }, [&] { return s->state() == SessionState::Disconnected; }));
        CHECK(s->ended_by() == SessionEnd::Timeout);
        CHECK_FALSE(s->last_received());
    }
}

// ---- the connection against the mock server ----

namespace {

test::MockConfig resume_world(std::uint32_t caps = kCapLiveTables | kCapResume) {
    auto config = test::MockConfig::standard();
    config.hailstone_hello = ServerHello{.protocol = 1, .min_client_protocol = 1, .caps = caps};
    return config;
}

// The resume hellos an endpoint received.
std::vector<ResumeRequest> hellos(const test::SoeEndpoint& e) {
    std::vector<ResumeRequest> out;
    for (const auto& p : e.inbox)
        if (auto r = decode_resume_request(p); r && r->kind == static_cast<std::uint16_t>(ResumeRequestKind::Hello))
            out.push_back(*r);
    return out;
}

template <typename Log> int count_op(const Log& log, Op op) {
    return static_cast<int>(
        std::count_if(log.begin(), log.end(), [&](const AppPacket& p) { return p.opcode == to_wire(op); }));
}

ResumePacket resync_bracket(ResumeKind kind, std::uint32_t id) {
    ResumePacket v;
    v.kind = static_cast<std::uint16_t>(kind);
    v.resync_id = id;
    v.scope = 1u << 5; // time and weather: nothing swept
    v.resync_reason = 3;
    return v;
}

net::ConnectionOptions clocked_options(const test::ManualClock& c) {
    auto o = test::quick_options();
    o.session.clock = c.source();
    return o;
}

struct ResumeRig {
    test::ManualClock clock;
    test::Rig rig;
    test::SoeEndpoint host; // the zone's host as the offer names it
    bool poll_host = true;

    explicit ResumeRig(test::MockConfig config = resume_world()) : rig(std::move(config), clocked_options(clock)) {
        rig.on_step = [this] {
            if (poll_host) host.poll();
        };
    }
    ResumePacket offer(std::uint8_t token = 1) const { return make_offer({owner("127.0.0.1", host.port())}, token); }
    // In the zone with the offer held, the clock held.
    bool ready() {
        if (!rig.to_zone()) return false;
        rig.server.zone.send_reliable(encode(offer()));
        if (!rig.until([&] { return rig.conn.resume_armed(); })) return false;
        clock.hold();
        rig.step();
        return true;
    }
    bool until(const std::function<bool()>& done) { return rig.until(done); }
};

} // namespace

TEST_CASE("resume connection: silence resumes at the offer's owner, without a zone load; the gap's rules") {
    ResumeRig r;
    REQUIRE(r.ready());
    auto& conn = r.rig.conn;
    const auto spawns_before = conn.world().spawns.size();
    REQUIRE(spawns_before > 1);
    std::map<std::uint32_t, std::uint64_t> incarnations;
    for (const auto& [id, s] : conn.world().spawns) incarnations[id] = s.incarnation;
    const int zone_entries = r.rig.server.zone_entries;

    // The zone goes silent (what arrives is dropped); 1.9 s is not yet a resume.
    REQUIRE(conn.simulate_zone_silence(60s));
    r.clock.advance(1900ms);
    r.rig.run_for(20ms);
    CHECK_FALSE(conn.resuming());
    const int keepalives = r.rig.server.zone.stats.keepalives_in;
    r.clock.advance(200ms);
    REQUIRE(r.until([&] { return !hellos(r.host).empty(); }));
    CHECK(conn.resuming());
    CHECK(conn.resume_banner());
    CHECK(conn.resume_starts() == 1);
    // The entry KeepAlive on the old session.
    REQUIRE(r.until([&] { return r.rig.server.zone.stats.keepalives_in > keepalives; }));
    const auto h = hellos(r.host).front();
    CHECK(h.flags == kResumeHelloSilence);
    CHECK(h.attempt == 1);
    CHECK(h.move_id == 0);
    CHECK(h.token == token_of(1));
    CHECK(h.x == doctest::Approx(r.rig.server.current_zone_def().start_x));
    CHECK(h.y == doctest::Approx(r.rig.server.current_zone_def().start_y));
    CHECK(conn.resume_last_hello_token() == token_of(1));

    // The gap: chat waits (16 lines), /camp is held, an action is refused with the line, movement stays local.
    r.rig.chat();
    for (int i = 0; i < 17; ++i)
        conn.send_zone_packet(AppPacket(to_wire(Op::ChannelMessage), {static_cast<std::byte>(i)}));
    conn.send_zone_packet(encode_camp(0));
    conn.send_zone_packet(AppPacket(to_wire(Op::MoveItem), std::vector<std::byte>(12)));
    conn.send_zone_packet(AppPacket(to_wire(Op::ClientUpdate), std::vector<std::byte>(40)));
    int refused_lines = 0;
    for (const auto& c : r.rig.chat())
        if (c.text == kResumeRefusedLine) ++refused_lines;
    CHECK(refused_lines == 1); // the 17th line and the item move, once a second

    // The zone takes the client back: accepted, a resync, a fresh offer.
    r.host.send_reliable(encode(accepted(r.rig.server.config.own_spawn_id, 5)));
    r.host.send_reliable(encode(resync_bracket(ResumeKind::ResyncBegin, 5)));
    r.host.send_reliable(encode(resync_bracket(ResumeKind::ResyncEnd, 5)));
    r.host.send_reliable(encode(r.offer(2)));
    REQUIRE(r.until(
        [&] { return conn.resumes() == 1 && conn.resume_offer() && conn.resume_offer()->token == token_of(2); }));
    CHECK_FALSE(conn.resuming());
    CHECK_FALSE(conn.resume_banner());
    REQUIRE(conn.last_resume());
    CHECK(conn.last_resume()->end == ResumeEnd::Resumed);
    CHECK(conn.last_resume()->where == "127.0.0.1:" + std::to_string(r.host.port()));
    CHECK(conn.last_resume()->accepted_flags == kResumeAcceptedSameHost);
    CHECK(conn.last_resume()->gap >= 2100ms);
    REQUIRE(conn.last_resync());
    CHECK(conn.last_resync()->resync_id == 5);
    // The queued chat and the held /camp went to the new session, in order; nothing refused, no movement.
    REQUIRE(r.until([&] { return count_op(r.host.inbox, Op::Camp) == 1; }));
    CHECK(count_op(r.host.inbox, Op::ChannelMessage) == 16);
    CHECK(count_op(r.host.inbox, Op::MoveItem) == 0);
    CHECK(count_op(r.host.inbox, Op::ClientUpdate) == 0);
    std::vector<int> order;
    for (const auto& p : r.host.inbox)
        if (p.opcode == to_wire(Op::ChannelMessage)) order.push_back(std::to_integer<int>(p.data.at(0)));
    CHECK(order == std::vector<int>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15});
    // The old session was closed (best effort: the silence drops nothing outgoing).
    REQUIRE(r.until([&] { return r.rig.server.zone.client_disconnected(); }));
    // No zone load, no zone-in: the zone and its spawns are the same.
    CHECK(conn.state() == ConnectionState::InZone);
    CHECK(r.rig.server.zone_entries == zone_entries);
    CHECK(conn.world().spawns.size() == spawns_before);
    for (const auto& [id, inc] : incarnations) {
        CAPTURE(id);
        REQUIRE(conn.world().spawns.count(id));
        CHECK(conn.world().spawns.at(id).incarnation == inc);
    }
    // Sends go to the new session now.
    conn.send_zone_packet(AppPacket(to_wire(Op::MoveItem), std::vector<std::byte>(12)));
    REQUIRE(r.until([&] { return count_op(r.host.inbox, Op::MoveItem) == 1; }));

    // A second silence resumes again, with the fresh token.
    REQUIRE(conn.simulate_zone_silence(60s));
    r.host.inbox.clear();
    r.clock.advance(2100ms);
    REQUIRE(r.until([&] { return !hellos(r.host).empty(); }));
    CHECK(hellos(r.host).front().token == token_of(2));
    CHECK(conn.resume_starts() == 2);
}

TEST_CASE("resume connection: OP_OutOfSession resumes at once; loading, a named owner, then a dead token") {
    ResumeRig r;
    REQUIRE(r.ready());
    auto& conn = r.rig.conn;
    test::SoeEndpoint other; // the owner the first host names
    r.rig.on_step = [&] {
        r.host.poll();
        other.poll();
    };
    r.rig.server.zone.send_out_of_session();
    REQUIRE(r.until([&] { return !hellos(r.host).empty(); }));
    CHECK(conn.resuming());
    CHECK_FALSE(conn.resume_banner()); // the zone was heard just now
    CHECK(hellos(r.host).front().flags == kResumeHelloOutOfSession);
    CHECK(conn.state() == ConnectionState::InZone);
    // Loading: the same host after retry_ms.
    r.host.send_reliable(encode(refused(kResumeRefusedLoading, 700)));
    REQUIRE(r.until([&] { return !conn.resume_attempt(); }));
    r.clock.advance(600ms);
    r.rig.run_for(30ms);
    CHECK(r.host.sessions() == 1);
    r.clock.advance(100ms);
    REQUIRE(r.until([&] { return r.host.sessions() == 2 && hellos(r.host).size() == 2; }));
    CHECK(hellos(r.host).back().attempt == 2);
    CHECK(hellos(r.host).back().flags == kResumeHelloOutOfSession);
    // Not the owner: the endpoint it names, at once.
    r.host.send_reliable(encode(refused(kResumeRefusedNotOwner, 0, owner("127.0.0.1", other.port()))));
    REQUIRE(r.until([&] { return !hellos(other).empty(); }));
    CHECK(hellos(other).front().attempt == 3);
    // A refused token ends in the stock link death.
    other.send_reliable(encode(refused(kResumeRefusedSuperseded)));
    REQUIRE(r.until([&] { return conn.state() == ConnectionState::Disconnected; }));
    REQUIRE(conn.link_death());
    CHECK(conn.link_death()->in_game);
    CHECK(conn.error().find("lost the connection to the zone server") == 0);
    CHECK(conn.error().find("superseded") != std::string::npos);
    CHECK_FALSE(conn.resuming());
}

TEST_CASE("resume connection: nothing answers; the window runs out into the stock link death") {
    ResumeRig r;
    r.poll_host = false; // the host never answers its session requests
    REQUIRE(r.ready());
    auto& conn = r.rig.conn;
    REQUIRE(conn.simulate_zone_silence(200s));
    r.clock.advance(2100ms);
    REQUIRE(r.until([&] { return conn.resume_attempt().has_value(); }));
    CHECK(conn.resume_attempt()->number == 1);
    // Each attempt: 2 s to connect, then the backoff.
    r.clock.advance(2100ms);
    REQUIRE(r.until([&] { return !conn.resume_attempt(); }));
    r.clock.advance(500ms);
    REQUIRE(r.until([&] { return conn.resume_attempt() && conn.resume_attempt()->number == 2; }));
    for (int i = 0; i < 45 && conn.state() == ConnectionState::InZone; ++i) {
        r.clock.advance(2100ms);
        r.rig.run_for(5ms);
    }
    REQUIRE(r.until([&] { return conn.state() == ConnectionState::Disconnected; }));
    REQUIRE(conn.link_death());
    CHECK(conn.link_death()->in_game);
    CHECK(conn.error().find("could not reconnect within 90 s") != std::string::npos);
}

TEST_CASE("resume connection: the zone heard again before an attempt is accepted") {
    SUBCASE("no hello out: the old session goes on") {
        ResumeRig r;
        r.poll_host = false;
        REQUIRE(r.ready());
        auto& conn = r.rig.conn;
        REQUIRE(conn.simulate_zone_silence(2500ms));
        r.clock.advance(2100ms);
        REQUIRE(r.until([&] { return conn.resume_attempt().has_value(); }));
        conn.send_zone_packet(AppPacket(to_wire(Op::ChannelMessage), {std::byte{9}}));
        r.clock.advance(500ms); // the silence is over
        r.rig.server.zone.send_keepalive();
        REQUIRE(r.until([&] { return !conn.resuming(); }));
        REQUIRE(conn.last_resume());
        CHECK(conn.last_resume()->end == ResumeEnd::Recovered);
        CHECK(conn.resumes() == 0);
        CHECK(conn.state() == ConnectionState::InZone);
        // The queued line goes out on the old session.
        REQUIRE(r.until([&] {
            return !r.rig.server.zone_log.empty() && r.rig.server.zone_log.back().opcode == to_wire(Op::ChannelMessage);
        }));
    }
    SUBCASE("a hello out: its refusal leaves the old session") {
        ResumeRig r;
        REQUIRE(r.ready());
        auto& conn = r.rig.conn;
        REQUIRE(conn.simulate_zone_silence(2500ms));
        r.clock.advance(2100ms);
        REQUIRE(r.until([&] { return !hellos(r.host).empty(); }));
        r.rig.run_for(10ms);
        r.clock.advance(500ms);
        r.rig.server.zone.send_keepalive();
        r.rig.run_for(30ms);
        CHECK(conn.resuming()); // waiting for the hello's answer
        CHECK_FALSE(conn.resume_banner()); // the zone is live again: no banner while the answer is awaited
        r.host.send_reliable(encode(refused(kResumeRefusedRateLimited, 500)));
        REQUIRE(r.until([&] { return !conn.resuming(); }));
        CHECK(conn.last_resume()->end == ResumeEnd::Recovered);
        CHECK(conn.state() == ConnectionState::InZone);
        for (int i = 0; i < 5; ++i) { // the zone's keepalives go on (Hailstorm's 500 ms; one a second here)
            r.clock.advance(1s);
            r.rig.server.zone.send_keepalive();
            r.rig.run_for(10ms);
        }
        CHECK(hellos(r.host).size() == 1); // no more attempts
        CHECK(conn.resume_starts() == 1);
    }
}

TEST_CASE("resume connection: a stock server, or no offer, never resumes") {
    for (const int setup : {0, 1, 2}) {
        CAPTURE(setup);
        // 0 a stock world (no handshake) whose zone sends a 0x1443 offer; 1 a world without bit 3 that offers; 2 bit 3
        // granted, no offer.
        ResumeRig r(setup == 0 ? test::MockConfig::standard()
                               : resume_world(setup == 1 ? kCapLiveTables : kCapLiveTables | kCapResume));
        REQUIRE(r.rig.to_zone());
        if (setup != 2) r.rig.server.zone.send_reliable(encode(r.offer()));
        r.rig.run_for(50ms);
        CHECK_FALSE(r.rig.conn.resume_armed());
        r.clock.hold();
        REQUIRE(r.rig.conn.simulate_zone_silence(300s));
        r.clock.advance(5s);
        r.rig.run_for(50ms);
        CHECK_FALSE(r.rig.conn.resuming());
        CHECK_FALSE(r.rig.conn.resume_banner());
        // A send is the stock one (nothing queued or refused).
        r.rig.chat();
        r.rig.conn.send_zone_packet(AppPacket(to_wire(Op::MoveItem), std::vector<std::byte>(12)));
        for (const auto& c : r.rig.chat()) CHECK(c.text != kResumeRefusedLine);
        // The stock link death at the idle limit (180 s).
        r.clock.advance(180s);
        REQUIRE(r.until([&] { return r.rig.conn.state() == ConnectionState::Disconnected; }));
        REQUIRE(r.rig.conn.link_death());
        CHECK(r.rig.conn.error().find("timed out") != std::string::npos);
        CHECK(hellos(r.host).empty());
        CHECK(r.host.sessions() == 0);
        CHECK(r.rig.conn.resume_starts() == 0);
    }
    // OP_OutOfSession from a stock server: the stock link death at once.
    ResumeRig r(test::MockConfig::standard());
    REQUIRE(r.rig.to_zone());
    r.rig.server.zone.send_out_of_session();
    REQUIRE(r.until([&] { return r.rig.conn.state() == ConnectionState::Disconnected; }));
    REQUIRE(r.rig.conn.link_death());
    CHECK(r.rig.conn.error().find("OP_OutOfSession") != std::string::npos);
    CHECK(r.host.sessions() == 0);
}

// ---- the review of C5-4c ----

namespace {
std::vector<ResumeRequest> resync_requests(const std::vector<AppPacket>& log) {
    std::vector<ResumeRequest> out;
    for (const auto& p : log)
        if (auto r = decode_resume_request(p); r && r->kind == static_cast<std::uint16_t>(ResumeRequestKind::ResyncRequest))
            out.push_back(*r);
    return out;
}
} // namespace

TEST_CASE("resume connection: the hello waits for this thread to see the attempt connected") {
    // The attempt's session connects on its own service thread between two frames. Its hello must not go out there:
    // the old session heard in the next frame would then drop an attempt whose hello is already out (6.1 step 4).
    ResumeRig r;
    r.poll_host = false;
    REQUIRE(r.ready());
    auto& conn = r.rig.conn;
    REQUIRE(conn.simulate_zone_silence(2500ms));
    r.clock.advance(2100ms);
    REQUIRE(r.until([&] { return conn.resume_attempt().has_value(); }));
    // The host answers the SessionRequest; no frame runs meanwhile.
    for (int i = 0; i < 60; ++i) {
        r.host.poll();
        std::this_thread::sleep_for(5ms);
    }
    REQUIRE(r.host.connected());
    CHECK(hellos(r.host).empty());
    // The old session is heard again in the next frame: nothing went out, so the attempt is dropped.
    r.clock.advance(500ms);
    r.rig.server.zone.send_keepalive();
    r.poll_host = true;
    REQUIRE(r.until([&] { return !conn.resuming(); }));
    REQUIRE(conn.last_resume());
    CHECK(conn.last_resume()->end == ResumeEnd::Recovered);
    CHECK(conn.state() == ConnectionState::InZone);
    REQUIRE(r.until([&] { return r.host.client_disconnected(); }));
    CHECK(hellos(r.host).empty());
}

TEST_CASE("resume connection: the banner after 2 s of silence") {
    ResumeRig r;
    REQUIRE(r.ready());
    auto& conn = r.rig.conn;
    r.rig.server.zone.send_out_of_session();
    REQUIRE(r.until([&] { return conn.resuming(); }));
    CHECK_FALSE(conn.resume_banner());
    r.clock.advance(1900ms);
    CHECK_FALSE(conn.resume_banner());
    r.clock.advance(100ms);
    CHECK(conn.resume_banner());
}

TEST_CASE("resume connection: a late accepted switches; refused 6 waits for it") {
    ResumeRig r;
    REQUIRE(r.ready());
    auto& conn = r.rig.conn;
    test::SoeEndpoint bk; // the backup, asked first
    r.rig.on_step = [&] {
        r.host.poll();
        bk.poll();
    };
    r.rig.server.zone.send_reliable(encode(make_offer({owner("127.0.0.1", r.host.port()), backup("127.0.0.1", bk.port())}, 3)));
    REQUIRE(r.until([&] { return conn.resume_offer() && conn.resume_offer()->targets.size() == 2; }));
    r.rig.server.zone.send_out_of_session();
    REQUIRE(r.until([&] { return !hellos(bk).empty(); }));
    r.rig.run_for(10ms);
    // The backup does not answer in 2 s: its session is kept, the owner is asked after the backoff.
    r.clock.advance(2100ms);
    REQUIRE(r.until([&] { return conn.resume_late_attempt().has_value(); }));
    CHECK(conn.resume_late_attempt()->number == 1);
    r.clock.advance(500ms);
    REQUIRE(r.until([&] { return !hellos(r.host).empty(); }));
    CHECK(hellos(r.host).front().token == token_of(3));
    // The owner says superseded (the backup took the token): the late attempt's answer decides.
    r.host.send_reliable(encode(refused(kResumeRefusedSuperseded)));
    REQUIRE(r.until([&] { return !conn.resume_attempt(); }));
    r.rig.run_for(20ms);
    CHECK(conn.resuming());
    CHECK(conn.state() == ConnectionState::InZone);
    // The backup's accepted came late: the client switches to it.
    bk.send_reliable(encode(accepted(r.rig.server.config.own_spawn_id, 8)));
    bk.send_reliable(encode(make_offer({owner("127.0.0.1", r.host.port())}, 4)));
    REQUIRE(r.until([&] { return conn.resumes() == 1 && conn.resume_offer() && conn.resume_offer()->token == token_of(4); }));
    REQUIRE(conn.last_resume());
    CHECK(conn.last_resume()->end == ResumeEnd::Resumed);
    CHECK(conn.last_resume()->where == "127.0.0.1:" + std::to_string(bk.port()));
    CHECK(conn.last_resume()->resync_id == 8);
    CHECK(conn.state() == ConnectionState::InZone);
    conn.send_zone_packet(AppPacket(to_wire(Op::MoveItem), std::vector<std::byte>(12)));
    REQUIRE(r.until([&] { return count_op(bk.inbox, Op::MoveItem) == 1; }));
}

TEST_CASE("resume connection: refused 6 stands when the late attempt says nothing") {
    ResumeRig r;
    REQUIRE(r.ready());
    auto& conn = r.rig.conn;
    test::SoeEndpoint bk;
    r.rig.on_step = [&] {
        r.host.poll();
        bk.poll();
    };
    r.rig.server.zone.send_reliable(encode(make_offer({owner("127.0.0.1", r.host.port()), backup("127.0.0.1", bk.port())}, 3)));
    REQUIRE(r.until([&] { return conn.resume_offer() && conn.resume_offer()->targets.size() == 2; }));
    r.rig.server.zone.send_out_of_session();
    REQUIRE(r.until([&] { return !hellos(bk).empty(); }));
    r.rig.run_for(10ms);
    r.clock.advance(2100ms);
    REQUIRE(r.until([&] { return conn.resume_late_attempt().has_value(); }));
    r.clock.advance(500ms);
    REQUIRE(r.until([&] { return !hellos(r.host).empty(); }));
    r.host.send_reliable(encode(refused(kResumeRefusedSuperseded)));
    REQUIRE(r.until([&] { return !conn.resume_attempt(); }));
    r.clock.advance(1900ms);
    r.rig.run_for(20ms);
    CHECK(conn.resuming());
    CHECK(r.host.sessions() == 1); // no attempt while the late one is awaited
    r.clock.advance(100ms);
    REQUIRE(r.until([&] { return conn.state() == ConnectionState::Disconnected; }));
    REQUIRE(conn.link_death());
    CHECK(conn.error().find("superseded") != std::string::npos);
}

TEST_CASE("resume connection: a gap that ends on the old session puts back the target and asks for a resync") {
    ResumeRig r;
    r.poll_host = false;
    REQUIRE(r.ready());
    auto& conn = r.rig.conn;
    std::uint32_t other = 0;
    for (const auto& [id, s] : conn.world().spawns)
        if (id != conn.world().player_id && id != conn.world().target_id) other = id;
    REQUIRE(other != 0);
    REQUIRE(conn.simulate_zone_silence(2500ms));
    r.clock.advance(2100ms);
    REQUIRE(r.until([&] { return conn.resume_attempt().has_value(); }));
    const auto log_before = r.rig.server.zone_log.size();
    r.rig.chat();
    conn.set_target(other);
    CHECK(conn.world().target_id == other);
    conn.send_zone_packet(AppPacket(to_wire(Op::MoveMultipleItems), std::vector<std::byte>(16)));
    CHECK(test::has_line(r.rig.chat(), kResumeRefusedLine));
    r.rig.run_for(20ms);
    CHECK(r.rig.server.zone_log.size() == log_before);
    r.clock.advance(500ms);
    r.rig.server.zone.send_keepalive();
    REQUIRE(r.until([&] { return !conn.resuming(); }));
    CHECK(conn.last_resume()->end == ResumeEnd::Recovered);
    REQUIRE(r.until([&] { return !resync_requests(r.rig.server.zone_log).empty(); }));
    CHECK(resync_requests(r.rig.server.zone_log).front().reason == kResyncAskInconsistent);
    CHECK(conn.resume_gap_resyncs() == 1);
    bool target_sent = false;
    for (std::size_t i = log_before; i < r.rig.server.zone_log.size(); ++i) {
        const auto& p = r.rig.server.zone_log[i];
        if (p.opcode == to_wire(Op::TargetMouse) && p.data.size() >= 4)
            target_sent = std::to_integer<std::uint32_t>(p.data[0]) == (other & 0xff);
    }
    CHECK(target_sent);
    CHECK(count_op(r.rig.server.zone_log, Op::MoveMultipleItems) == 0);
}

TEST_CASE("resume connection: a gap with nothing refused asks for no resync") {
    ResumeRig r;
    r.poll_host = false;
    REQUIRE(r.ready());
    auto& conn = r.rig.conn;
    REQUIRE(conn.simulate_zone_silence(2500ms));
    r.clock.advance(2100ms);
    REQUIRE(r.until([&] { return conn.resume_attempt().has_value(); }));
    conn.send_zone_packet(AppPacket(to_wire(Op::ClientUpdate), std::vector<std::byte>(40))); // movement: local
    r.clock.advance(500ms);
    r.rig.server.zone.send_keepalive();
    REQUIRE(r.until([&] { return !conn.resuming(); }));
    r.rig.run_for(30ms);
    CHECK(resync_requests(r.rig.server.zone_log).empty());
    CHECK(conn.resume_gap_resyncs() == 0);
}

TEST_CASE("resume connection: a pending zone change waits through the gap") {
    ResumeRig r;
    r.poll_host = false;
    REQUIRE(r.ready());
    auto& conn = r.rig.conn;
    r.rig.server.zone_change_answers = {-1}; // not ready: the client asks again 500 ms later
    r.rig.server.request_zone_change(2, 10, 20, 30);
    REQUIRE(r.until([&] { return count_op(r.rig.server.zone_log, Op::ZoneChange) == 1; }));
    r.rig.run_for(30ms); // the "not ready" answer
    REQUIRE(conn.zone_change_pending());
    REQUIRE(conn.simulate_zone_silence(2500ms));
    r.clock.advance(2100ms);
    REQUIRE(r.until([&] { return conn.resuming(); }));
    r.rig.chat();
    r.rig.run_for(700ms); // past the retry
    CHECK(count_op(r.rig.server.zone_log, Op::ZoneChange) == 1);
    CHECK_FALSE(test::has_line(r.rig.chat(), kResumeRefusedLine));
    CHECK(conn.zone_change_pending());
    // The gap ends on the old session: the retry goes out there.
    r.clock.advance(500ms);
    r.rig.server.zone.send_keepalive();
    REQUIRE(r.until([&] { return count_op(r.rig.server.zone_log, Op::ZoneChange) == 2; }));
}

TEST_CASE("resume connection: an item move and auto attack are refused before the client shows them") {
    ResumeRig r;
    r.poll_host = false;
    REQUIRE(r.ready());
    auto& conn = r.rig.conn;
    REQUIRE(conn.simulate_zone_silence(2500ms));
    r.clock.advance(2100ms);
    REQUIRE(r.until([&] { return conn.resume_attempt().has_value(); }));
    r.rig.chat();
    conn.set_auto_attack(true);
    CHECK_FALSE(conn.auto_attack());
    CHECK(test::has_line(r.rig.chat(), kResumeRefusedLine));
    // An item picked up: refused, and the item stays where the zone has it.
    std::int16_t held = -1;
    for (std::int16_t slot = kSlotGeneral1; slot <= kSlotGeneral10 && held < 0; ++slot)
        if (conn.inventory().at(ItemSlot::possessions(slot))) held = slot;
    REQUIRE(held >= 0);
    REQUIRE_FALSE(conn.inventory().cursor());
    conn.click_slot(ItemSlot::possessions(held), false, false);
    CHECK_FALSE(conn.inventory().cursor());
    CHECK(conn.inventory().at(ItemSlot::possessions(held)));
    r.rig.run_for(20ms);
    CHECK(count_op(r.rig.server.zone_log, Op::MoveItem) == 0);
}

// ---- the planned move (change CR4; Hailstorm's client-resume.md section 8) ----

namespace {
ResumePacket make_move(std::uint32_t move_id, std::vector<ResumeTarget> targets, std::uint8_t token = 9) {
    ResumePacket v;
    v.kind = static_cast<std::uint16_t>(ResumeKind::Move);
    v.move_id = move_id;
    v.flags = 1; // hot patch
    v.deadline_s = 30;
    v.token = token_of(token);
    v.targets = std::move(targets);
    return v;
}
std::vector<ResumeRequest> fences(const std::vector<AppPacket>& log) {
    std::vector<ResumeRequest> out;
    for (const auto& p : log)
        if (auto r = decode_resume_request(p); r && r->kind == static_cast<std::uint16_t>(ResumeRequestKind::Fence))
            out.push_back(*r);
    return out;
}
} // namespace

TEST_CASE("resume engine: a move starts at once at its target, then its backup; the old session's news is ignored") {
    const auto t0 = Clock::time_point{} + 1h;
    ResumeEngine e;
    // Unarmed (no offer): nothing.
    CHECK_FALSE(e.move(make_move(4, {owner("t")}), t0));
    CHECK_FALSE(e.resuming());
    e.offer(make_offer({owner("p"), backup("b")}, 1, 3000, 60));
    // Without a target: nothing.
    CHECK_FALSE(e.move(make_move(4, {}), t0));
    CHECK_FALSE(e.resuming());

    REQUIRE(e.move(make_move(4, {owner("t", 7001), backup("u", 7002)}), t0));
    REQUIRE(e.resuming());
    CHECK(e.moving());
    CHECK(e.move_id() == 4);
    CHECK(e.causes() == kResumeHelloMove);
    CHECK(e.silence_began() == t0);
    CHECK(e.token() == token_of(9));                      // the move's token
    CHECK(e.held_offer()->targets.front() == owner("t", 7001)); // and its hosts
    CHECK(e.silence() == 3000ms);                         // the offer's numbers stay
    CHECK(e.window() == 60000ms);
    // The target first (it owns the zone now), at once.
    auto a = e.next_attempt(t0);
    REQUIRE(a);
    CHECK(a->target == owner("t", 7001));
    CHECK(a->flags == kResumeHelloMove);
    // The old host's keepalives on the old session: no recovery, the attempt stays.
    CHECK_FALSE(e.old_heard());
    CHECK_FALSE(e.recovering());
    CHECK(e.in_flight());
    // No answer: the backup next, after the backoff; then the target again.
    CHECK(e.attempt_failed(t0 + 2s) == ResumeEngine::Step::Continue);
    a = e.next_attempt(t0 + 2500ms);
    REQUIRE(a);
    CHECK(a->target == backup("u", 7002));
    CHECK(e.attempt_failed(t0 + 4500ms) == ResumeEngine::Step::Continue);
    a = e.next_attempt(t0 + 5500ms);
    REQUIRE(a);
    CHECK(a->target == owner("t", 7001));
    CHECK(e.answer(accepted(7, 11, 0), t0 + 6s) == ResumeEngine::Step::Switch);
    const auto s = e.finish(ResumeEnd::Resumed, t0 + 6s);
    CHECK(s.move);
    CHECK(s.move_id == 4);
    CHECK(s.where == "t:7001");
    CHECK(s.gap == 6s);
    CHECK_FALSE(e.moving());
    CHECK(e.move_id() == 0);
    // A later silence resume from the move's hosts: the backup first again, no move bit.
    e.start(kResumeHelloSilence, t0 + 10s, t0 + 13s);
    a = e.next_attempt(t0 + 13s);
    REQUIRE(a);
    CHECK(a->target == backup("u", 7002));
    CHECK(a->flags == kResumeHelloSilence);
    CHECK(e.move_id() == 0);
    CHECK(e.token() == token_of(9));
}

TEST_CASE("resume engine: a move replaces a resume under way; its window counts from the move") {
    const auto t0 = Clock::time_point{} + 1h;
    ResumeEngine e;
    e.offer(make_offer({owner("p")}));
    e.start(kResumeHelloSilence, t0, t0 + 2s);
    REQUIRE(e.next_attempt(t0 + 2s));
    e.hello_sent(t0 + 2100ms);
    REQUIRE(e.move(make_move(8, {owner("t")}), t0 + 3s));
    CHECK(e.moving());
    CHECK_FALSE(e.in_flight());
    CHECK_FALSE(e.hello_out());
    CHECK(e.causes() == kResumeHelloMove);
    auto a = e.next_attempt(t0 + 3s);
    REQUIRE(a);
    CHECK(a->number == 1);
    CHECK(a->target == owner("t"));
    CHECK_FALSE(e.expired(t0 + 3s + 90s - 1ms));
    CHECK(e.expired(t0 + 3s + 90s));
    // A dead token ends it as any resume.
    CHECK(e.answer(refused(kResumeRefusedExpired), t0 + 4s) == ResumeEngine::Step::Stop);
    CHECK(e.stop_reason() == ResumeEnd::Refused);
    const auto s = e.finish(ResumeEnd::Refused, t0 + 4s);
    CHECK(s.move);
    CHECK(s.move_id == 8);
}

TEST_CASE("resume engine: a move's hello waits past the target's 3 s fence wait") {
    const auto t0 = Clock::time_point{} + 1h;
    ResumeEngine e;
    e.offer(make_offer({owner("p"), backup("b")}));
    REQUIRE(e.move(make_move(4, {owner("t"), backup("u")}), t0));
    CHECK(e.answer_wait() == kResumeMoveAnswerWait);
    REQUIRE(e.next_attempt(t0));
    e.hello_sent(t0 + 100ms);
    // T holds the hello until the fence's input is applied or 3 s after the move: not overdue then.
    CHECK_FALSE(e.answer_overdue(t0 + 3100ms));
    CHECK_FALSE(e.answer_overdue(t0 + 4099ms));
    CHECK(e.answer_overdue(t0 + 4100ms));
    // A refused 6 with a late attempt kept waits as long for the late answer.
    CHECK(e.attempt_failed(t0 + 4100ms, true) == ResumeEngine::Step::Continue);
    auto a = e.next_attempt(t0 + 4600ms);
    REQUIRE(a);
    CHECK(a->target == backup("u"));
    e.hello_sent(t0 + 4700ms);
    CHECK(e.answer(refused(kResumeRefusedSuperseded), t0 + 5s) == ResumeEngine::Step::Continue);
    CHECK(e.waiting_late());
    CHECK(e.late_tick(t0 + 5s + kResumeMoveAnswerWait - 1ms) == ResumeEngine::Step::Continue);
    CHECK(e.late_tick(t0 + 5s + kResumeMoveAnswerWait) == ResumeEngine::Step::Stop);
    e.finish(ResumeEnd::Refused, t0 + 9s);
    // A silence resume keeps the 2 s.
    e.start(kResumeHelloSilence, t0 + 10s, t0 + 12s);
    CHECK(e.answer_wait() == kResumeAnswerWait);
    REQUIRE(e.next_attempt(t0 + 12s));
    e.hello_sent(t0 + 12s);
    CHECK(e.answer_overdue(t0 + 14s));
}

namespace {
// A rig whose zone moves: `target` is the move's T, the rig's host the offer's owner and the move's backup.
struct MoveRig : ResumeRig {
    test::SoeEndpoint target;
    bool poll_target = true;
    explicit MoveRig(test::MockConfig config = resume_world()) : ResumeRig(std::move(config)) {
        rig.on_step = [this] {
            if (poll_host) host.poll();
            if (poll_target) target.poll();
        };
    }
    ResumePacket move(std::uint32_t id = 77) {
        return make_move(id, {owner("127.0.0.1", target.port()), backup("127.0.0.1", host.port())});
    }
};
} // namespace

TEST_CASE("resume connection: a planned move fences the old session and resumes at its target, without a zone load") {
    MoveRig r;
    REQUIRE(r.ready());
    auto& conn = r.rig.conn;
    const auto spawns_before = conn.world().spawns.size();
    std::map<std::uint32_t, std::uint64_t> incarnations;
    for (const auto& [id, s] : conn.world().spawns) incarnations[id] = s.incarnation;
    const int zone_entries = r.rig.server.zone_entries;

    // Something the zone sent before the move is handled before it (the stream is ordered): a chat line here.
    r.rig.chat();
    r.rig.server.zone.send_reliable(AppPacket(to_wire(Op::ChannelMessage), {}));
    r.rig.server.zone.send_reliable(encode(r.move(77)));
    REQUIRE(r.until([&] { return !hellos(r.target).empty(); }));
    CHECK(conn.resume_moves() == 1);
    CHECK(conn.resume_fences() == 1);
    CHECK(conn.resuming());
    CHECK(conn.resume_moving());
    CHECK(conn.resume_starts() == 1);
    // The fence went out on the old session with the move's id.
    REQUIRE(r.until([&] { return !fences(r.rig.server.zone_log).empty(); }));
    CHECK(fences(r.rig.server.zone_log).front().move_id == 77);
    // The hello at the target, first: "move", the move's id and token.
    const auto h = hellos(r.target).front();
    CHECK(h.flags == kResumeHelloMove);
    CHECK(h.move_id == 77);
    CHECK(h.attempt == 1);
    CHECK(h.token == token_of(9));
    CHECK(hellos(r.host).empty());
    CHECK(conn.resume_last_hello_token() == token_of(9));

    // The old host's keepalives go on: the move's resume does not end (no recovery to the old session).
    for (int i = 0; i < 3; ++i) {
        r.clock.advance(400ms);
        r.rig.server.zone.send_keepalive();
        r.rig.run_for(10ms);
    }
    CHECK(conn.resuming());
    // The banner past 1.5 s since the move.
    CHECK_FALSE(conn.resume_banner());
    r.clock.advance(400ms);
    CHECK(conn.resume_banner());

    // The gap: chat waits for the target, an action is refused; nothing goes to the old host after the fence.
    conn.send_zone_packet(AppPacket(to_wire(Op::ChannelMessage), {std::byte{5}}));
    conn.send_zone_packet(AppPacket(to_wire(Op::MoveItem), std::vector<std::byte>(12)));
    CHECK(test::has_line(r.rig.chat(), kResumeRefusedLine));
    r.rig.run_for(20ms);
    REQUIRE_FALSE(r.rig.server.zone_log.empty());
    CHECK(decode_resume_request(r.rig.server.zone_log.back()).has_value()); // the fence is the last

    // The target takes the client: accepted, a resync, its offer.
    r.target.send_reliable(encode(accepted(r.rig.server.config.own_spawn_id, 12, 0)));
    r.target.send_reliable(encode(resync_bracket(ResumeKind::ResyncBegin, 12)));
    r.target.send_reliable(encode(resync_bracket(ResumeKind::ResyncEnd, 12)));
    r.target.send_reliable(encode(make_offer({owner("127.0.0.1", r.target.port())}, 10)));
    REQUIRE(r.until(
        [&] { return conn.resumes() == 1 && conn.resume_offer() && conn.resume_offer()->token == token_of(10); }));
    CHECK_FALSE(conn.resuming());
    CHECK_FALSE(conn.resume_moving());
    REQUIRE(conn.last_resume());
    CHECK(conn.last_resume()->end == ResumeEnd::Resumed);
    CHECK(conn.last_resume()->move);
    CHECK(conn.last_resume()->move_id == 77);
    CHECK(conn.last_resume()->where == "127.0.0.1:" + std::to_string(r.target.port()));
    REQUIRE(conn.last_resync());
    CHECK(conn.last_resync()->resync_id == 12);
    // The queued line went to the target, the refused move nowhere; the old session was closed.
    REQUIRE(r.until([&] { return count_op(r.target.inbox, Op::ChannelMessage) == 1; }));
    CHECK(count_op(r.target.inbox, Op::MoveItem) == 0);
    CHECK(count_op(r.rig.server.zone_log, Op::MoveItem) == 0);
    REQUIRE(r.until([&] { return r.rig.server.zone.client_disconnected(); }));
    // No zone load: the same zone, the same spawns.
    CHECK(conn.state() == ConnectionState::InZone);
    CHECK(r.rig.server.zone_entries == zone_entries);
    CHECK(conn.world().spawns.size() == spawns_before);
    for (const auto& [id, inc] : incarnations) {
        CAPTURE(id);
        REQUIRE(conn.world().spawns.count(id));
        CHECK(conn.world().spawns.at(id).incarnation == inc);
    }
    // Sends go to the target now.
    conn.send_zone_packet(AppPacket(to_wire(Op::MoveItem), std::vector<std::byte>(12)));
    REQUIRE(r.until([&] { return count_op(r.target.inbox, Op::MoveItem) == 1; }));
    CHECK(conn.resume_fences() == 1);
}

TEST_CASE("resume connection: a move whose target does not answer goes to its backup") {
    MoveRig r;
    r.poll_target = false; // T never answers its session requests
    REQUIRE(r.ready());
    auto& conn = r.rig.conn;
    r.rig.server.zone.send_reliable(encode(r.move(5)));
    REQUIRE(r.until([&] { return conn.resume_attempt().has_value(); }));
    CHECK(conn.resume_attempt()->target.port == r.target.port());
    r.clock.advance(2100ms); // 2 s to connect
    REQUIRE(r.until([&] { return !conn.resume_attempt(); }));
    r.clock.advance(500ms); // the backoff
    REQUIRE(r.until([&] { return !hellos(r.host).empty(); }));
    const auto h = hellos(r.host).front();
    CHECK(h.flags == kResumeHelloMove);
    CHECK(h.move_id == 5);
    CHECK(h.attempt == 2);
    r.host.send_reliable(encode(accepted(r.rig.server.config.own_spawn_id, 3, kResumeAcceptedFailover)));
    REQUIRE(r.until([&] { return conn.resumes() == 1; }));
    CHECK(conn.last_resume()->move_id == 5);
    CHECK(conn.state() == ConnectionState::InZone);
}

TEST_CASE("resume connection: a move that fails ends in the stock link death") {
    MoveRig r;
    REQUIRE(r.ready());
    auto& conn = r.rig.conn;
    r.rig.server.zone.send_reliable(encode(r.move(6)));
    REQUIRE(r.until([&] { return !hellos(r.target).empty(); }));
    r.target.send_reliable(encode(refused(kResumeRefusedNotHere)));
    REQUIRE(r.until([&] { return conn.state() == ConnectionState::Disconnected; }));
    REQUIRE(conn.link_death());
    CHECK(conn.link_death()->in_game);
    CHECK(conn.error().find("character not here") != std::string::npos);
    CHECK(test::has_line(r.rig.chat(), "Could not reconnect to the zone."));
}

TEST_CASE("resume connection: a move on a stock server, without bit 3 or without an offer is not acted on") {
    for (const int setup : {0, 1, 2}) {
        CAPTURE(setup);
        // 0 a stock world (no handshake) whose zone sends a 0x1443 move; 1 a world without bit 3; 2 bit 3 granted, no
        // offer held.
        MoveRig r(setup == 0 ? test::MockConfig::standard()
                             : resume_world(setup == 1 ? kCapLiveTables : kCapLiveTables | kCapResume));
        REQUIRE(r.rig.to_zone());
        r.clock.hold();
        r.rig.server.zone.send_reliable(encode(r.move(3)));
        r.rig.server.zone.send_reliable(AppPacket(to_wire(Op::ChannelMessage), {})); // after the move: handled
        r.rig.run_for(80ms);
        auto& conn = r.rig.conn;
        CHECK_FALSE(conn.resuming());
        CHECK(conn.resume_moves() == 0);
        CHECK(conn.resume_fences() == 0);
        CHECK(fences(r.rig.server.zone_log).empty());
        CHECK(r.target.sessions() == 0);
        CHECK(r.host.sessions() == 0);
        CHECK(conn.state() == ConnectionState::InZone);
        // Sends are the stock ones.
        r.rig.chat();
        conn.send_zone_packet(AppPacket(to_wire(Op::MoveItem), std::vector<std::byte>(12)));
        for (const auto& c : r.rig.chat()) CHECK(c.text != kResumeRefusedLine);
        REQUIRE(r.until([&] { return count_op(r.rig.server.zone_log, Op::MoveItem) == 1; }));
    }
}

TEST_CASE("resume connection: a second move while one is under way is ignored") {
    MoveRig r;
    r.poll_target = false;
    REQUIRE(r.ready());
    auto& conn = r.rig.conn;
    r.rig.server.zone.send_reliable(encode(r.move(21)));
    r.rig.server.zone.send_reliable(encode(r.move(22)));
    REQUIRE(r.until([&] { return conn.resume_attempt().has_value(); }));
    r.rig.run_for(40ms);
    CHECK(conn.resume_moves() == 1);
    CHECK(conn.resume_fences() == 1);
    CHECK(fences(r.rig.server.zone_log).size() == 1);
    CHECK(conn.resume_moving());
}

TEST_CASE("resume connection: a move's target that holds the hello 2.9 s is waited for; no second attempt") {
    MoveRig r;
    REQUIRE(r.ready());
    auto& conn = r.rig.conn;
    r.rig.server.zone.send_reliable(encode(r.move(31)));
    REQUIRE(r.until([&] { return !hellos(r.target).empty(); }));
    // T holds the hello (the fence was late): 2.9 s pass without an answer.
    for (int i = 0; i < 29; ++i) {
        r.clock.advance(100ms);
        r.rig.run_for(2ms);
    }
    r.rig.run_for(20ms);
    CHECK(conn.resuming());
    REQUIRE(conn.resume_attempt());
    CHECK(conn.resume_attempt()->number == 1);
    CHECK_FALSE(conn.resume_late_attempt());
    CHECK(hellos(r.target).size() == 1);
    CHECK(hellos(r.host).empty()); // the backup was not asked
    CHECK(r.host.sessions() == 0);
    r.target.send_reliable(encode(accepted(r.rig.server.config.own_spawn_id, 13, 0)));
    REQUIRE(r.until([&] { return conn.resumes() == 1; }));
    CHECK(conn.last_resume()->attempts == 1);
    CHECK(conn.last_resume()->move_id == 31);
    CHECK(conn.state() == ConnectionState::InZone);
    CHECK(hellos(r.target).size() == 1);
}

TEST_CASE("resume connection: a move while a silence resume has its hello out at the backup") {
    MoveRig r;
    test::SoeEndpoint b; // the silence resume's backup
    r.rig.on_step = [&] {
        r.host.poll();
        r.target.poll();
        b.poll();
    };
    REQUIRE(r.ready());
    auto& conn = r.rig.conn;
    // The zone's offer names its backup too.
    r.rig.server.zone.send_reliable(encode(make_offer({owner("127.0.0.1", r.host.port()), backup("127.0.0.1", b.port())}, 1)));
    REQUIRE(r.until([&] { return conn.resume_offer() && conn.resume_offer()->targets.size() == 2; }));
    const int old_chat = count_op(r.rig.server.zone_log, Op::ChannelMessage);

    // P stalls: a silence resume, its hello out at the backup (first for a silence resume).
    REQUIRE(conn.simulate_zone_silence(2500ms));
    r.clock.advance(2100ms);
    REQUIRE(r.until([&] { return !hellos(b).empty(); }));
    r.rig.run_for(10ms);
    CHECK(conn.resume_starts() == 1);
    CHECK(hellos(b).front().flags == kResumeHelloSilence);
    // A chat line waits in the gap.
    conn.send_zone_packet(AppPacket(to_wire(Op::ChannelMessage), {std::byte{7}}));

    // P wakes and its first packet is the move.
    r.clock.advance(500ms);
    r.rig.server.zone.send_reliable(encode(r.move(41)));
    REQUIRE(r.until([&] { return !hellos(r.target).empty(); }));
    CHECK(conn.resuming());
    CHECK(conn.resume_moving());
    CHECK_FALSE(conn.resume_late_attempt());
    CHECK(conn.resume_moves() == 1);
    CHECK(conn.resume_fences() == 1);
    CHECK(conn.resume_starts() == 1); // one gap, one start
    REQUIRE(r.until([&] { return !fences(r.rig.server.zone_log).empty(); }));
    CHECK(fences(r.rig.server.zone_log).front().move_id == 41);
    const auto h = hellos(r.target).front();
    CHECK(h.flags == kResumeHelloMove);
    CHECK(h.move_id == 41);
    CHECK(h.attempt == 1);
    CHECK(h.token == token_of(9));
    // The backup's attempt was let go.
    REQUIRE(r.until([&] { return b.client_disconnected(); }));
    // Its answer, if it comes now, is no one's.
    b.send_reliable(encode(accepted(r.rig.server.config.own_spawn_id, 2)));
    r.rig.run_for(20ms);
    CHECK(conn.resuming());
    CHECK(conn.resumes() == 0);

    // T accepts: the queued line goes to T, nowhere else.
    r.target.send_reliable(encode(accepted(r.rig.server.config.own_spawn_id, 14, 0)));
    REQUIRE(r.until([&] { return conn.resumes() == 1; }));
    REQUIRE(conn.last_resume());
    CHECK(conn.last_resume()->end == ResumeEnd::Resumed);
    CHECK(conn.last_resume()->move_id == 41);
    CHECK(conn.last_resume()->attempts == 1);
    CHECK(conn.last_resume()->where == "127.0.0.1:" + std::to_string(r.target.port()));
    REQUIRE(r.until([&] { return count_op(r.target.inbox, Op::ChannelMessage) == 1; }));
    r.rig.run_for(20ms);
    CHECK(count_op(r.rig.server.zone_log, Op::ChannelMessage) == old_chat);
    CHECK(count_op(b.inbox, Op::ChannelMessage) == 0);
    CHECK(conn.resume_starts() == 1);
    CHECK(conn.state() == ConnectionState::InZone);
}

// ---- a crash takeover's clean-up (CR6, client-resume.md section 9) ----

namespace {

using A = GameConnectionTestAccess;

// A spawn beside the player (`corpse`: an NPC's corpse), within reach of a trade, a merchant or a loot.
std::uint32_t add_near(GameConnection& conn, std::uint32_t id, bool corpse) {
    auto& w = A::world(conn);
    const game::Spawn* me = w.player();
    REQUIRE(me);
    game::Spawn s;
    s.id = id;
    s.name = corpse ? "a_rat's_corpse01" : "Trader_Joe00";
    s.is_npc = true;
    s.is_corpse = corpse;
    s.position = me->position + glm::vec3(2.0f, 0.0f, 0.0f);
    s.heights.avatar_height = 6.0f;
    w.spawns[s.id] = s;
    return s.id;
}

constexpr std::uint32_t kTakeoverSpell = 7001;
constexpr int kTakeoverGem = 2;
constexpr std::uint32_t kCorpse = 4100, kPartner = 4101, kMerchant = 4102;

// What a player had going when the zone's host died: a cast from gem 3 (its CastSpell lock on the gem and the
// recovery, a request the server never answered), a corpse's loot window open on its target, a trade open, a merchant
// open, a quantity window of an inventory slot and a sort job between two clicks.
void busy(GameConnection& conn) {
    auto& spells = A::spells(conn);
    const auto lock = GameConnection::eq_time() + 10000;
    spells.gems[kTakeoverGem].spell = kTakeoverSpell;
    spells.gems[kTakeoverGem].ready = lock;
    spells.recovery_ready = lock;
    spells.casting = {};
    spells.casting.spell = kTakeoverSpell;
    spells.casting.slot = kTakeoverGem;
    spells.casting.cast_time = 6000;
    spells.casting.eta_ms = GameConnection::now_ms() + 600000;
    spells.pending = 1;
    add_near(conn, kCorpse, true);
    add_near(conn, kPartner, false);
    add_near(conn, kMerchant, false);
    A::world(conn).target_id = kCorpse;
    A::loot(conn) = GameConnection::LootSession{};
    A::loot(conn)->corpse_id = kCorpse;
    A::loot(conn)->open = true;
    A::trade(conn) = TradeSession{};
    A::trade(conn)->partner_id = kPartner;
    A::trade(conn)->with_npc = true;
    A::trade(conn)->open = true;
    A::merchant(conn) = MerchantSession{};
    A::merchant(conn)->npc_id = kMerchant;
    A::merchant(conn)->open = true;
    A::quantity(conn) = QuantityRequest{ItemSlot::possessions(kSlotGeneral1), 20, 1, QuantityOp::Inventory};
    A::park_item_job(conn);
    // Requests the dead host never answered besides the cast: a buy at the merchant and a parcel claim, a combine and
    // a recipe's auto-combine, a memorise the book sent, a training request, a bazaar purchase and a guild bank deposit.
    A::merchant(conn)->pending = 1;
    A::merchant(conn)->parcel_pending = true;
    A::merchant(conn)->parcel_sent_ms = GameConnection::now_ms();
    A::merchant(conn)->claiming = {7, 8};
    A::combine_pending(conn) = true;
    A::tradeskill(conn).combining = true;
    spells.memorize_sent_gem = 4;
    A::training_requested(conn) = kMerchant;
    A::search_pending(conn) = 2;
    A::guild_bank_pending(conn) = 1;
}

// The requests busy() left out besides the cast, as they stand: kept (not a takeover) or let go (a takeover).
void check_requests(GameConnection& conn, bool kept) {
    CAPTURE(kept);
    REQUIRE(A::merchant(conn));
    CHECK((A::merchant(conn)->pending == 1) == kept);
    CHECK(A::merchant(conn)->parcel_pending == kept);
    CHECK(A::merchant(conn)->claiming.empty() != kept);
    CHECK(conn.combine_pending() == kept);
    CHECK(conn.tradeskill().combining == kept);
    CHECK((conn.spell_state().memorize_sent_gem == 4) == kept);
    CHECK((A::training_requested(conn) == kMerchant) == kept);
    CHECK((A::search_pending(conn) == 2) == kept);
    CHECK((A::guild_bank_pending(conn) == 1) == kept);
}

// Resumes at the offer's owner after a silence, with an accepted of `flags`; the zone's resync and fresh offer follow.
void resume_with(ResumeRig& r, std::uint32_t flags) {
    auto& conn = r.rig.conn;
    REQUIRE(conn.simulate_zone_silence(60s));
    r.clock.advance(2100ms);
    REQUIRE(r.until([&] { return !hellos(r.host).empty(); }));
    r.host.inbox.clear();
    r.host.send_reliable(encode(accepted(r.rig.server.config.own_spawn_id, 5, flags)));
    r.host.send_reliable(encode(resync_bracket(ResumeKind::ResyncBegin, 5)));
    r.host.send_reliable(encode(resync_bracket(ResumeKind::ResyncEnd, 5)));
    r.host.send_reliable(encode(r.offer(2)));
    REQUIRE(r.until([&] { return conn.resumes() == 1 && conn.resume_offer() && conn.resume_offer()->token == token_of(2); }));
    r.rig.run_for(50ms);
}

} // namespace

TEST_CASE("resume connection: a placed takeover adopts its own spawn and sweeps the former id") {
    for (const auto id : {7u, 77u}) {
        ResumeRig r;
        REQUIRE(r.ready());
        auto& conn = r.rig.conn;
        REQUIRE(conn.simulate_zone_silence(60s));
        r.clock.advance(2100ms);
        REQUIRE(r.until([&] { return !hellos(r.host).empty(); }));
        r.host.send_reliable(encode(accepted(id, 5, kResumeAcceptedFailover | kResumeAcceptedFresh | kResumeAcceptedPlaced)));
        auto begin = resync_bracket(ResumeKind::ResyncBegin, 5);
        begin.scope = kResyncScopeSpawns;
        r.host.send_reliable(encode(begin));
        r.host.send_reliable(encode(test::make_spawn(test::MockCharacter{}.name, id, 0, 1, 42.0f, 20.0f, 3.0f, 64.0f)));
        auto end = resync_bracket(ResumeKind::ResyncEnd, 5);
        end.id_hash = resync_id_hash({id});
        r.host.send_reliable(encode(end));
        REQUIRE(r.until([&] { return conn.last_resync().has_value(); }));
        CHECK(conn.world().player_id == id);
        CHECK(conn.world().spawns.size() == 1);
        CHECK(conn.last_resync()->client_hash == end.id_hash);
        const auto placement = conn.take_respawn_placement();
        REQUIRE(placement.has_value());
        CHECK(placement->heading == doctest::Approx(64.0f));
        CHECK_FALSE(conn.take_respawn_placement().has_value());
    }
}

TEST_CASE("resume connection: a takeover ends the cast, closes loot and trade, drops slot moves; a merchant stays") {
    ResumeRig r;
    REQUIRE(r.ready());
    auto& conn = r.rig.conn;
    busy(conn);
    const auto& spells = conn.spell_state();
    CHECK(conn.resume_takeovers() == 0);
    CHECK_FALSE(conn.last_takeover_cleanup());

    resume_with(r, kResumeAcceptedFailover);
    CHECK(conn.state() == ConnectionState::InZone);
    CHECK(conn.resume_takeovers() == 1);
    REQUIRE(conn.last_takeover_cleanup());
    const auto& c = *conn.last_takeover_cleanup();
    CHECK(c.cast_spell == kTakeoverSpell);
    CHECK(c.requests == 1);
    CHECK(c.loot_corpse == kCorpse);
    CHECK(c.trade_partner == kPartner);
    CHECK(c.trade_open);
    CHECK(c.quantity);
    CHECK(c.item_job);
    CHECK(c.locks == 1); // the cast's gem with the recovery (busy() set no CastSpell record of its own)
    CHECK(c.merchant_requests == 2);
    CHECK(c.combine);
    CHECK(c.other_requests == 5); // the memorise, the training, two bazaar purchases, the guild bank deposit
    CHECK(c.any());
    // The cast: gone, and the lock CastSpell put on its gem and the recovery lifted, as the zone's spell-bar enable
    // would have done; nothing pending.
    CHECK_FALSE(spells.casting.casting());
    CHECK(spells.pending == 0);
    CHECK(spells.gems[kTakeoverGem].ready <= GameConnection::eq_time());
    CHECK(spells.recovery_ready <= GameConnection::eq_time());
    CHECK(spells.gem_castable(kTakeoverGem, GameConnection::eq_time()));
    // Loot and trade closed, the target kept (the zone kept the one the hello named); the merchant stays.
    CHECK_FALSE(conn.loot_session());
    CHECK_FALSE(conn.trade());
    CHECK(conn.world().target_id == kCorpse);
    REQUIRE(A::merchant(conn));
    CHECK(A::merchant(conn)->open);
    CHECK_FALSE(conn.quantity_request());
    CHECK_FALSE(conn.item_job());
    // The merchant's buy, the combine and the rest let go (else every buy, sell and Combine is refused).
    check_requests(conn, false);
    // None of it is told to the zone: it ended them itself.
    CHECK(count_op(r.host.inbox, Op::EndLootRequest) == 0);
    CHECK(count_op(r.host.inbox, Op::LootComplete) == 0);
    CHECK(count_op(r.host.inbox, Op::CancelTrade) == 0);
    CHECK(count_op(r.host.inbox, Op::ManaChange) == 0);
    CHECK(count_op(r.host.inbox, Op::ShopEnd) == 0);
}

TEST_CASE("resume connection: a resume that is not a takeover clears nothing") {
    for (const std::uint32_t flags : {kResumeAcceptedSameHost, std::uint32_t{0}, kResumeAcceptedFresh | kResumeAcceptedPlaced}) {
        CAPTURE(flags);
        ResumeRig r;
        REQUIRE(r.ready());
        auto& conn = r.rig.conn;
        busy(conn);
        resume_with(r, flags);
        CHECK(conn.resume_takeovers() == 0);
        CHECK_FALSE(conn.last_takeover_cleanup());
        const auto& spells = conn.spell_state();
        CHECK(spells.casting.spell == kTakeoverSpell);
        CHECK(spells.pending == 1);
        CHECK(spells.gems[kTakeoverGem].ready > GameConnection::eq_time());
        CHECK(conn.loot_session());
        CHECK(conn.trade());
        CHECK(conn.quantity_request());
        CHECK(conn.item_job());
        check_requests(conn, true);
    }
}

TEST_CASE("resume connection: a takeover with nothing under way clears nothing and says so") {
    ResumeRig r;
    REQUIRE(r.ready());
    auto& conn = r.rig.conn;
    const auto target = conn.world().target_id;
    resume_with(r, kResumeAcceptedFailover | kResumeAcceptedSameHost);
    CHECK(conn.resume_takeovers() == 1);
    REQUIRE(conn.last_takeover_cleanup());
    CHECK_FALSE(conn.last_takeover_cleanup()->any());
    CHECK(conn.last_takeover_cleanup()->cast_spell == game::kNoSpell);
    CHECK(conn.world().target_id == target);
    CHECK(conn.state() == ConnectionState::InZone);
}

TEST_CASE("resume connection: a takeover ends a bard's song as one the server ended") {
    test::MockConfig cfg = resume_world();
    cfg.characters[0].class_ = 8;
    ResumeRig r(cfg);
    REQUIRE(r.ready());
    auto& conn = r.rig.conn;
    auto table = std::make_shared<game::SpellTable>();
    REQUIRE(table->parse(mq_test::spell_line({{0, "6800"}, {1, "Fixture Song"}, {13, "60000"}, {83, "1"}, {98, "6"},
                                              {111, "1"}, {122, "3"}, {213, "1"}, {214, "1"}})) == 1);
    conn.set_spell_table_for_test(table);
    auto& spells = A::spells(conn);
    spells.gems[0].spell = 6800;
    spells.gems[0].ready = 0;
    spells.recovery_ready = 0;
    conn.cast_gem(0);
    REQUIRE(spells.casting.spell == 6800);
    r.rig.chat();
    resume_with(r, kResumeAcceptedFailover);
    CHECK_FALSE(conn.spell_state().casting.casting());
    CHECK(conn.spell_state().pending == 0);
    REQUIRE(conn.last_takeover_cleanup());
    CHECK(conn.last_takeover_cleanup()->cast_spell == 6800);
    // StopSpellCast(3) for a song: "Your song ends." (12687), as when the server ends one.
    const auto lines = r.rig.chat();
    CHECK(std::any_of(lines.begin(), lines.end(), [](const ChatEvent& e) { return e.text.find("12687") != std::string::npos; }));
}

TEST_CASE("resume connection: a takeover lifts an instant cast's unanswered locks, not a timer the server set") {
    for (const bool answered : {false, true}) {
        CAPTURE(answered);
        test::MockConfig cfg = resume_world();
        cfg.characters[0].class_ = 2;
        ResumeRig r(cfg);
        REQUIRE(r.ready());
        auto& conn = r.rig.conn;
        // An instant self heal (cast time 0): CastSpell's 10 s lock on gem 1 and on the recovery (so on every gem)
        // until the server's OP_ManaChange, which the mock never sends. Gem 2 holds a real recast of its own.
        auto table = std::make_shared<game::SpellTable>();
        REQUIRE(table->parse(mq_test::spell_line({{0, "6901"}, {1, "Quick Heal"}, {9, "100"}, {13, "0"}, {83, "1"},
                                                  {98, "6"}, {105, "1"}, {122, "3"}, {213, "1"}, {214, "1"}})) == 1);
        conn.set_spell_table_for_test(table);
        auto& spells = A::spells(conn);
        spells.gems[0].spell = 6901;
        spells.gems[0].ready = 0;
        spells.recovery_ready = 0;
        const std::uint32_t recast = GameConnection::eq_time() + 600000;
        spells.gems[1].ready = recast;
        conn.cast_gem(0);
        REQUIRE_FALSE(spells.casting.casting());
        REQUIRE(spells.pending == 1);
        REQUIRE(spells.gems[0].ready > GameConnection::eq_time() + 9000);
        REQUIRE(spells.recovery_ready > GameConnection::eq_time() + 9000);
        std::uint32_t real = 0;
        if (answered) {
            // The server answered before the crash and set the real timers (OP_MemorizeSpell(3)'s recast), though a
            // request is still counted: those are not CastSpell's locks and stay.
            real = GameConnection::eq_time() + 300000;
            spells.gems[0].ready = real;
            spells.recovery_ready = real;
        }
        resume_with(r, kResumeAcceptedFailover);
        REQUIRE(conn.last_takeover_cleanup());
        const auto& c = *conn.last_takeover_cleanup();
        CHECK(c.cast_spell == game::kNoSpell);
        CHECK(c.requests == 1);
        CHECK(spells.pending == 0);
        CHECK(spells.gems[1].ready == recast);
        if (answered) {
            CHECK(c.locks == 0);
            CHECK(spells.gems[0].ready == real);
            CHECK(spells.recovery_ready == real);
        } else {
            CHECK(c.locks == 2);
            CHECK(spells.gems[0].ready <= GameConnection::eq_time());
            CHECK(spells.recovery_ready <= GameConnection::eq_time());
            CHECK(spells.gem_castable(0, GameConnection::eq_time()));
        }
    }
}

TEST_CASE("resume connection: an accepted on the zone session, or from a stock server, is no takeover") {
    for (const int setup : {0, 1}) {
        CAPTURE(setup);
        // 0 a stock world (no handshake) whose zone sends a 0x1443 accepted with the failover bit; 1 bit 3 granted, an
        // offer held, the same packet on the zone session (answers come only on an attempt's session).
        ResumeRig r(setup == 0 ? test::MockConfig::standard() : resume_world());
        if (setup == 0) REQUIRE(r.rig.to_zone());
        else REQUIRE(r.ready());
        auto& conn = r.rig.conn;
        busy(conn);
        r.rig.server.zone.send_reliable(encode(accepted(r.rig.server.config.own_spawn_id, 5, kResumeAcceptedFailover)));
        r.rig.run_for(100ms);
        CHECK(conn.resume_takeovers() == 0);
        CHECK(conn.resumes() == 0);
        CHECK(conn.spell_state().casting.spell == kTakeoverSpell);
        CHECK(conn.loot_session());
        CHECK(conn.trade());
        CHECK(conn.quantity_request());
        CHECK(conn.item_job());
        check_requests(conn, true);
    }
}
