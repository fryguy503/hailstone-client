// A headless box's console status line (app/box_console_stats.h): the stream link's traffic both ways, the remote
// windows' share, the catch-ups, the zone session's traffic and the box's pass time, as rates over each second; and
// the VT text that keeps it on the console's last row (log::console_status).
#include <doctest/doctest.h>

#include <chrono>
#include <cstddef>
#include <string>
#include <vector>

#include "app/box_console_stats.h"
#include "core/log.h"
#include "net/box_stream.h"

using namespace hailstone;
using namespace std::chrono_literals;

TEST_CASE("Box console stats: the link's and the zone's traffic each second, and the pass time") {
    app::BoxConsoleStats stats;
    stats.set_colors(false); // (the plain text; the colours are VT codes around the same words)
    const auto t0 = app::BoxConsoleStats::Clock::time_point{} + 1h;
    app::BoxConsoleStats::Now state;
    state.linked = true;
    state.attached = true;
    net::SessionStats zone;
    state.zone = zone;
    CHECK_FALSE(stats.lines(t0, state)); // (the first call starts the clock)
    // A second's traffic: 10 messages out of 1024 bytes each; 5 in of 100 bytes.
    for (int i = 0; i < 10; ++i) stats.sent(std::vector<std::byte>(1024));
    for (int i = 0; i < 5; ++i) stats.received(std::vector<std::byte>(100));
    stats.pass(2ms);
    stats.pass(4ms);
    state.ui_frames = 30;
    zone.datagrams_sent = 9;
    zone.bytes_sent = 2048;
    zone.datagrams_received = 24;
    zone.bytes_received = 3072;
    zone.rtt_ms = 42;
    zone.timeout_resends = 1;
    state.zone = zone;
    CHECK_FALSE(stats.lines(t0 + 500ms, state)); // (not a second yet)
    const auto lines = stats.lines(t0 + 1s, state);
    REQUIRE(lines);
    const std::string& link = (*lines)[0];
    const std::string& game = (*lines)[1];
    const std::string& box = (*lines)[2];
    CHECK(link.starts_with("display connection  out: 10 msg/s  10.0 KB/s (ui 0.0 KB/s)   in: 5 msg/s  0.5 KB/s"));
    CHECK(box.starts_with("box  shown: yes, ui 30 fps"));
    CHECK(box.find(" | resyncs: 0") != std::string::npos);
    CHECK(game.starts_with("eq/zone connection  out: 9 msg/s  2.0 KB/s   in: 24 msg/s  3.0 KB/s | rtt: 42 ms | resends: 1"));
    CHECK(box.find(" | pass: 3.0 ms avg, 4.0 ms worst") != std::string::npos);
    // The next second: rates over it alone.
    const auto quiet = stats.lines(t0 + 2s, state);
    REQUIRE(quiet);
    CHECK((*quiet)[0].starts_with("display connection  out: 0 msg/s  0.0 KB/s"));
    CHECK((*quiet)[1].find("resends: 0") != std::string::npos);
    // No display, no zone.
    state.linked = false;
    state.zone.reset();
    const auto alone = stats.lines(t0 + 3s, state);
    REQUIRE(alone);
    CHECK((*alone)[0] == "display connection  none");
    CHECK((*alone)[1].starts_with("eq/zone connection  none"));
}

TEST_CASE("Box console stats: the remote windows' messages and the catch-ups are told apart by their kind") {
    app::BoxConsoleStats stats;
    stats.set_colors(false); // (the plain text; the colours are VT codes around the same words)
    const auto t0 = app::BoxConsoleStats::Clock::time_point{} + 1h;
    app::BoxConsoleStats::Now state;
    state.linked = true;
    (void)stats.lines(t0, state);
    const std::vector<net::box::UiName> names = {{1, std::string(2000, 'a')}};
    stats.sent(net::box::encode_ui_names({}, names));
    stats.sent(net::box::encode_catchup_begin({}, 1));
    const auto lines = stats.lines(t0 + 1s, state);
    REQUIRE(lines);
    CHECK((*lines)[0].find("(ui 2.0 KB/s)") != std::string::npos); // (the names message counted as the windows')
    CHECK((*lines)[2].find("resyncs: 1") != std::string::npos);
}

TEST_CASE("Box console stats: the status lines' VT text keeps them on the last rows") {
    log::ConsoleStatusRegion region;
    const std::vector<std::string> two = {"link", "zone"};
    // First: two rows made free, the region every row above them, then each line on its row.
    CHECK(log::console_status_text(two, 80, 25, region) ==
          "\n\n\033[2A\033" "7\033[1;23r\033" "8\033" "7\033[24;1H\033[2Klink\033[0m\033[25;1H\033[2Kzone\033[0m\033" "8");
    CHECK(region.rows == 25);
    CHECK(region.lines == 2);
    // Again at the same size: the lines alone, cut to the width, control characters left out.
    const std::vector<std::string> odd = {"a\tb\nc", std::string(100, 'x')};
    CHECK(log::console_status_text(odd, 20, 25, region) ==
          "\033" "7\033[24;1H\033[2Kabc\033[0m\033[25;1H\033[2K" + std::string(19, 'x') + "\033[0m\033" "8");
    // Colour codes kept, taking no column; another escape left out.
    const std::vector<std::string> colored = {"\033[1;36mab\033[0m\033]0;x", "z"};
    CHECK(log::console_status_text(colored, 12, 25, region) ==
          "\033" "7\033[24;1H\033[2K\033[1;36mab\033[0m]0;x\033[0m\033[25;1H\033[2Kz\033[0m\033" "8");
    // Resized: the region set again.
    CHECK(log::console_status_text(two, 80, 30, region).starts_with("\n\n\033[2A\033" "7\033[1;28r\033" "8"));
    // Taken away: the region reset, both rows cleared; once only.
    CHECK(log::console_status_text({}, 80, 30, region) == "\033" "7\033[r\033[29;1H\033[2K\033[30;1H\033[2K\033" "8");
    CHECK(region.rows == 0);
    CHECK(log::console_status_text({}, 80, 30, region).empty());
}
