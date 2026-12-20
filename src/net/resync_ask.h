#pragma once

// The client-asked resync (Hailstorm's client-resume.md section 11, change CR5): after the window comes back from a
// long minimize, or after a frame that stalled (the machine slept, a debugger held it), the client asks the zone for a
// resync of everything nearby (OP_HailstoneResumeRequest kind 3) and merges it as any other (CR2, net/resync_state.h).
// An extension past RoF2, sent only while world granted capability bit 3 (GameConnection::resume_granted()); a stock
// EQEmu server is never asked.
//
// The thresholds mirror Hailstorm's common/hailstone_resume.h (HAILSTONE_RESUME_ASK_MINIMIZED_MS and _STALL_MS) and
// resync_ask_for its hs::resume::ResyncAskFor. The server never checks them: it answers any request, at most one per
// Zone:ResumeRequestMinIntervalS (30 s), and drops the rest. The client keeps no limit of its own, so every trigger is
// sent and the server's limit is the one that counts.
//
// Pure bookkeeping on a clock the caller passes in (GameConnection: resync_ask_clock_now(), which counts a suspend,
// or the test clock): GameConnection::update() calls frame() once a frame and the app reports the window's minimized
// state (GameConnection::note_window_minimized).

#include <chrono>
#include <cstdint>
#include <optional>

namespace hailstone::net {

// The request's reasons (kind 3's `reason`; the server logs them by name and answers every one the same way).
inline constexpr std::uint32_t kResyncAskMinimized = 1;    // the window came back from minimized
inline constexpr std::uint32_t kResyncAskStalled = 2;      // a frame stalled
inline constexpr std::uint32_t kResyncAskInconsistent = 3; // the client found its tables wrong (a resume gap that
                                                            // refused or dropped an action)

inline constexpr std::chrono::milliseconds kResyncAskMinimizedFor{5 * 60 * 1000};
inline constexpr std::chrono::milliseconds kResyncAskStallFor{10 * 1000};

// The reason to ask after a window minimized for `minimized` came back, or after a frame that took `frame`; 0 for no
// request. Minimized first: a minimized window also draws slow frames, and "minimized" is the truer reason.
constexpr std::uint32_t resync_ask_for(std::chrono::milliseconds minimized, std::chrono::milliseconds frame) {
    if (minimized >= kResyncAskMinimizedFor) return kResyncAskMinimized;
    if (frame >= kResyncAskStallFor) return kResyncAskStalled;
    return 0;
}

const char* resync_ask_reason_name(std::uint32_t reason);

class ResyncAskTrigger {
public:
    using Clock = std::chrono::steady_clock;
    // A gap that starts this soon after the connection became able to ask is not counted: the zone-in's own work (the
    // zone's files loaded, the scene built) can hold the frame that long, and the zone-in has just sent everything.
    static constexpr std::chrono::milliseconds kSettle{5000};

    // The window's minimized state, as the app sees it each frame. Minimized from the first call that says so; the
    // time it stayed so is counted at the call that says it is back.
    void window_minimized(bool minimized, Clock::time_point now);

    // Once a frame. `eligible`: the connection may ask now (in a zone, bit 3 granted). Returns the reason to ask now,
    // or 0. A gap is the time since the previous eligible frame; frames while not eligible measure nothing, and a
    // window that came back while not eligible is forgotten. While the window is minimized nothing is asked: a gap
    // then (the machine slept) is held, and asked about with the minimize at the first frame after it is back.
    std::uint32_t frame(Clock::time_point now, bool eligible);

    // What the last non-zero frame() measured, for the log.
    std::chrono::milliseconds last_minimized() const { return last_minimized_; }
    std::chrono::milliseconds last_gap() const { return last_gap_; }

private:
    std::optional<Clock::time_point> minimized_since_;
    std::chrono::milliseconds restored_after_{0}; // a minimize that ended and is not yet counted
    std::chrono::milliseconds held_gap_{0};       // the longest gap while minimized, not yet counted
    std::optional<Clock::time_point> eligible_since_, last_frame_;
    std::chrono::milliseconds last_minimized_{0}, last_gap_{0};
};

// The trigger's clock when no test clock is given (GameConnection): one that goes on while the machine is suspended
// (CLOCK_BOOTTIME on Linux, CLOCK_MONOTONIC on macOS, GetTickCount64 on Windows), as a ResyncAskTrigger::Clock time
// point. steady_clock stops during a suspend on Linux and macOS, so a lid closed for 20 s would read as one short
// frame and the stall (the machine slept) would never be asked about. Only the trigger's own times use it: they are
// compared with each other, never with another steady_clock reading.
ResyncAskTrigger::Clock::time_point resync_ask_clock_now();

} // namespace hailstone::net
