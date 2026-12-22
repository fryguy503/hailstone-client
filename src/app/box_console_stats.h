#pragma once

// A headless box's console status line (docs/research/headless-boxes.md "The box's console"): once a second, its
// stream link's traffic both ways (net/box_link.h: to the display and from it), the remote windows' share and frame
// rate, the catch-ups sent, the game server's zone session (net::SessionStats), and the box's own pass time. The
// console keeps it on its last line while the log and chat scroll above (log::console_status).

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "net/session.h"

namespace hailstone::app {

class BoxConsoleStats {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::seconds kEvery{1};

    // A message of the stream link, as it went out or came in.
    void sent(std::span<const std::byte> message);
    void received(std::span<const std::byte> message);
    // One pass of the box's loop, its time.
    void pass(Clock::duration took);

    struct Now {
        bool linked = false;   // a display runs (its port read)
        bool attached = false; // the display shows this box
        std::uint64_t ui_frames = 0; // the remote windows' frames made so far
        std::optional<net::SessionStats> zone; // the zone session's counters so far (none outside a zone)
    };
    // The status lines once kEvery has passed since the last (the rates over that time), else nothing: the display
    // connection's, the game server's, then the box's own (shown, resyncs, pass time). The first call only starts the
    // clock.
    using Lines = std::array<std::string, 3>;
    std::optional<Lines> lines(Clock::time_point now, const Now& state);
    // Colours (VT SGR codes, which log::console_status keeps): on by default; off, plain text (tests).
    void set_colors(bool on) { colors_ = on; }

private:
    struct Count {
        std::uint64_t messages = 0, bytes = 0;
    };
    Count sent_, sent_ui_, received_;
    std::uint64_t catchups_ = 0, catchups_at_ = 0;
    bool colors_ = true;
    Clock::duration pass_total_{}, pass_worst_{};
    std::uint64_t passes_ = 0;
    // At the last line.
    std::optional<Clock::time_point> at_;
    Count sent_at_, sent_ui_at_, received_at_;
    std::uint64_t ui_frames_at_ = 0;
    std::optional<net::SessionStats> zone_at_;
};

} // namespace hailstone::app
