// Zone resume, change CR5 (net/resync_ask.h; Hailstorm's client-resume.md section 11): the client asks the zone for a
// resync (OP_HailstoneResumeRequest kind 3) after a window back from 5 min or more minimized (reason 1) or a frame that
// stalled 10 s or more (reason 2), only while world granted capability bit 3 and the connection is in a zone. A stock
// EQEmu server, or a Hailstorm world that did not grant the bit, is never asked.
#include <doctest/doctest.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include "manual_clock.h"
#include "mock_server/harness.h"
#include "net/handshake_packets.h"
#include "net/resume_packets.h"
#include "net/resync_ask.h"

using namespace hailstone;
using namespace hailstone::net;
using namespace std::chrono_literals;

namespace {

using Clock = ResyncAskTrigger::Clock;

test::MockConfig resume_world(std::uint32_t caps = kCapLiveTables | kCapResume) {
    auto config = test::MockConfig::standard();
    config.hailstone_hello = ServerHello{.protocol = 1, .min_client_protocol = 1, .caps = caps};
    return config;
}

// The resync requests (kind 3) the zone received, by reason.
std::vector<std::uint32_t> asks(const test::MockEqServer& server) {
    std::vector<std::uint32_t> out;
    for (const auto& p : server.zone_log)
        if (auto r = decode_resume_request(p);
            r && r->kind == static_cast<std::uint16_t>(ResumeRequestKind::ResyncRequest))
            out.push_back(r->reason);
    return out;
}

// The window minimized for `away`, frames going on meanwhile (a minimized window still runs at 30 a second), then back.
void minimize(test::Rig& rig, test::ManualClock& clock, std::chrono::milliseconds away) {
    rig.conn.note_window_minimized(true);
    for (std::chrono::milliseconds gone{0}; gone < away; gone += 5s) {
        clock.advance(5s);
        rig.conn.note_window_minimized(true);
        rig.run_for(2ms);
    }
    rig.conn.note_window_minimized(false);
}

} // namespace

TEST_CASE("resync ask: the thresholds are the server's record, minimized first") {
    // Hailstorm's common/hailstone_resume.h: HAILSTONE_RESUME_ASK_MINIMIZED_MS 300000, _STALL_MS 10000, reasons 1-3.
    CHECK(kResyncAskMinimizedFor == 300000ms);
    CHECK(kResyncAskStallFor == 10000ms);
    CHECK(kResyncAskMinimized == 1);
    CHECK(kResyncAskStalled == 2);
    CHECK(kResyncAskInconsistent == 3);
    CHECK(resync_ask_for(0ms, 0ms) == 0);
    CHECK(resync_ask_for(299999ms, 9999ms) == 0);
    CHECK(resync_ask_for(300000ms, 0ms) == kResyncAskMinimized);
    CHECK(resync_ask_for(0ms, 10000ms) == kResyncAskStalled);
    CHECK(resync_ask_for(600000ms, 600000ms) == kResyncAskMinimized);
    CHECK(std::string(resync_ask_reason_name(2)) == "frame stalled");
    CHECK(std::string(resync_ask_reason_name(9)) == "unknown");
}

TEST_CASE("resync ask: a stalled frame asks once per stall, after the settle, only while eligible") {
    ResyncAskTrigger t;
    const auto t0 = Clock::time_point{} + 1h;
    CHECK(t.frame(t0, true) == 0); // the first eligible frame measures nothing
    // A gap that starts inside the settle (the zone-in's own work) is not counted.
    CHECK(t.frame(t0 + 12s, true) == 0);
    // Later: a 10 s gap asks, a 9.9 s one does not.
    auto now = t0 + 12s;
    CHECK(t.frame(now += 16ms, true) == 0);
    CHECK(t.frame(now += 10s, true) == kResyncAskStalled);
    CHECK(t.last_gap() == 10s);
    CHECK(t.frame(now += 16ms, true) == 0);
    CHECK(t.frame(now += 9900ms, true) == 0);
    // Every stall asks: the client keeps no limit (the zone's 30 s limit is the one).
    CHECK(t.frame(now += 15s, true) == kResyncAskStalled);
    // Frames while not eligible measure nothing, and the settle starts again.
    CHECK(t.frame(now += 1s, false) == 0);
    CHECK(t.frame(now += 30s, false) == 0);
    CHECK(t.frame(now += 1s, true) == 0);
    CHECK(t.frame(now += 11s, true) == 0); // inside the new settle
    CHECK(t.frame(now += 11s, true) == kResyncAskStalled);
}

TEST_CASE("resync ask: a window back from 5 min minimized asks with reason 1, at the next frame") {
    ResyncAskTrigger t;
    auto now = Clock::time_point{} + 1h;
    // Frames every second for `d` (a minimized window still runs at 30 a second), minimized or not; none asks.
    const auto frames = [&](std::chrono::milliseconds d, bool minimized) {
        for (std::chrono::milliseconds gone{0}; gone < d; gone += 1s) {
            now += 1s;
            t.window_minimized(minimized, now);
            CHECK(t.frame(now, true) == 0);
        }
    };
    CHECK(t.frame(now, true) == 0);
    frames(6s, false);
    t.window_minimized(true, now);
    frames(300s, true);
    t.window_minimized(false, now);
    CHECK(t.frame(now += 33ms, true) == kResyncAskMinimized);
    CHECK(t.last_minimized() == 300s);
    CHECK(t.frame(now += 33ms, true) == 0); // counted once
    // A shorter minimize asks nothing.
    t.window_minimized(true, now);
    frames(299s, true);
    t.window_minimized(false, now);
    CHECK(t.frame(now += 33ms, true) == 0);
    // The machine slept while minimized: no request while still minimized, then one, reason 1, once back.
    t.window_minimized(true, now);
    frames(2s, true);
    CHECK(t.frame(now += 20min, true) == 0);
    frames(2s, true);
    t.window_minimized(false, now);
    CHECK(t.frame(now += 33ms, true) == kResyncAskMinimized);
    // A short minimize with a stall inside it: reason 2, once back.
    t.window_minimized(true, now);
    frames(2s, true);
    CHECK(t.frame(now += 30s, true) == 0);
    t.window_minimized(false, now);
    CHECK(t.frame(now += 33ms, true) == kResyncAskStalled);
    CHECK(t.last_gap() == 30s);
    CHECK(t.frame(now += 33ms, true) == 0);
    // A window back while the connection could not ask (zoning, character select) is forgotten.
    t.window_minimized(true, now);
    for (int i = 0; i < 600; ++i) CHECK(t.frame(now += 1s, false) == 0);
    t.window_minimized(false, now);
    CHECK(t.frame(now += 1s, false) == 0);
    CHECK(t.frame(now += 1s, true) == 0);
    frames(6s, false);
}

TEST_CASE("resync ask: the connection sends kind 3 after a stall, only with bit 3 granted, in a zone") {
    test::ManualClock clock;
    auto options = test::quick_options();
    options.session.clock = clock.source();
    test::Rig rig(resume_world(), options);
    REQUIRE(rig.to_zone());
    REQUIRE(rig.conn.resume_granted());
    clock.hold();
    rig.step();
    clock.advance(6s); // past the settle
    rig.step();
    rig.step();
    CHECK(asks(rig.server).empty());
    clock.advance(15s); // the frame is held 15 s
    rig.step();
    REQUIRE(rig.until([&] { return !asks(rig.server).empty(); }));
    CHECK(asks(rig.server) == std::vector<std::uint32_t>{kResyncAskStalled});
    CHECK(rig.conn.resync_asks() == 1);
    CHECK(rig.conn.last_resync_ask() == kResyncAskStalled);
    // A second stall asks again (the zone's limit drops it, not the client).
    clock.advance(15s);
    rig.step();
    REQUIRE(rig.until([&] { return asks(rig.server).size() == 2; }));
    // A window back from minimized.
    minimize(rig, clock, 301s);
    CHECK(asks(rig.server).size() == 2); // the minimize's own frames asked nothing
    rig.step();
    REQUIRE(rig.until([&] { return asks(rig.server).size() == 3; }));
    CHECK(asks(rig.server).back() == kResyncAskMinimized);
    CHECK(rig.conn.state() == ConnectionState::InZone);
}

TEST_CASE("resync ask: a stock server, or a world that did not grant bit 3, is never asked") {
    for (const bool hello : {false, true}) {
        CAPTURE(hello);
        test::ManualClock clock;
        auto options = test::quick_options();
        options.session.clock = clock.source();
        test::Rig rig(hello ? resume_world(kCapLiveTables) : test::MockConfig::standard(), options);
        REQUIRE(rig.to_zone());
        REQUIRE_FALSE(rig.conn.resume_granted());
        clock.hold();
        rig.step();
        clock.advance(6s);
        rig.step();
        clock.advance(15s);
        rig.step();
        minimize(rig, clock, 301s);
        rig.run_for(200ms);
        CHECK(asks(rig.server).empty());
        for (const auto& p : rig.server.zone_log) CHECK(p.opcode != kOpHailstoneResumeRequest);
        CHECK(rig.conn.state() == ConnectionState::InZone);
        CHECK(rig.conn.resync_asks() == 0);
    }
}

TEST_CASE("resync ask: the clock that counts a suspend moves with real time") {
    // The suspend itself cannot be made here; this checks the clock is a usable one (it goes forward, at real speed).
    const auto a = resync_ask_clock_now();
    const auto s0 = std::chrono::steady_clock::now();
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    const auto b = resync_ask_clock_now();
    const auto real = std::chrono::steady_clock::now() - s0;
    CHECK(b >= a);
    const auto moved = std::chrono::duration_cast<std::chrono::milliseconds>(b - a);
    CHECK(moved.count() >= 40); // GetTickCount64's 16 ms steps on Windows
    CHECK(moved <= std::chrono::duration_cast<std::chrono::milliseconds>(real) + std::chrono::milliseconds(40));
}
