#pragma once

// The client's zone resume engine (Hailstorm's client-resume.md sections 6 and 12, change CR3): when the zone link
// goes silent, or the zone's process says it no longer knows the session, the client opens a new session to the zone's
// host and proves who it is with the zone's newest token (OP_HailstoneResumeRequest kind 1, the hello). The zone
// answers accepted (the new session is the zone session from then on, and a resync follows) or refused. The zone is
// never unloaded and no zone-in runs. An extension past RoF2, armed only by an offer (OP_HailstoneResume kind 1) that
// came on the current zone session while world granted capability bit 3 (GameConnection::resume_granted()); a stock
// EQEmu server never sends one, so this never arms there and every link death is the stock one.
//
// Pure decisions, no sessions: GameConnection (net/game_connection_resume.cpp) makes the attempt sessions, sends the
// hello, reads the answers and switches sessions as this says.
//
// The numbers (client-resume.md 3.4): silence before resuming from the offer (2000 ms, kept within 1000-10000 ms);
// the window from the offer (90 s, counted from the last datagram the old session heard); each attempt a new session
// that asks every 250 ms and gives up after 2 s, then 2 s for the hello's answer; between attempts that got no answer
// 0.5, 1, 2, 2, 2... s. Attempt order: the offer's backup first when it names one, then the owner; with one target the
// owner at once. Answers: refused 3 (not owner) with the owner's endpoint tries that endpoint next (one that then does
// not answer drops out of this resume); refused 3 without one, 4 (loading) and 7 (rate limited) wait retry_ms (500 ms
// when 0) and ask the same host again, except refused 3 with retry_ms 0, which drops that host; refused 1, 2, 5, 6, 8
// and any other reason end the resume (the token is dead), as does a window that runs out or no host left: the stock
// link death then follows.
//
// An attempt whose hello got no answer in time is kept ("late") while the next ones run: the zone may have accepted it
// all the same (a lost datagram, a resent answer), and has then raised its token generation, so the next attempt's
// hello with the same token is refused 6 (superseded). A late accepted switches to the late attempt's session; a
// refused 6 while a late attempt is kept waits up to kResumeAnswerWait (a move's: kResumeMoveAnswerWait) for its answer
// before the resume ends.
//
// The old session stays open while resuming (a host that only stalled may wake up): when it hears the server again
// before an attempt is accepted, an attempt that has not sent its hello is dropped and the resume ends ("recovered",
// the old session goes on); one whose hello is out waits for its answer, and switches on accepted (the zone has moved
// its client to the new session already) or ends the resume as recovered on anything else.
//
// A planned move (OP_HailstoneResume kind 2, change CR4; client-resume.md section 8) starts a resume at once, while the
// old session is still alive: the zone has moved to the target host T, and the old host sends the move as the last
// packet for this client. The move's token and targets replace the held offer's (its silence and window stay), the
// hellos carry kResumeHelloMove and the move's id, and T (the move's owner) is asked first, then the host that would
// take the zone over if T failed (its backup): T owns the zone already, and the backup is only for T dying meanwhile
// (8 step 8, 8.1). The window counts from the move. T holds a move's hello until the player's input up to the fence is
// applied, or 3 s after the move (7.3 case B): a move's hello is answered within kResumeMoveAnswerWait, not 2 s. The old session hearing the server again does not end a move's
// resume: the old host keeps the session open, with its keepalives, until the client closes it (8 step 9).

#include <chrono>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <vector>

#include "net/resume_packets.h"

namespace hailstone::net {

// client-resume.md 3.4.
inline constexpr std::chrono::milliseconds kResumeAttemptRequestInterval{250};
inline constexpr std::chrono::milliseconds kResumeAttemptConnectTimeout{2000};
inline constexpr std::chrono::milliseconds kResumeAnswerWait{2000};
// A planned move's hello (CR4): the target holds it until this player's input up to the fence has been applied, or 3 s
// have passed since the move (client-resume.md 3.4 "fence wait", 7.3 case B, 8 step 8). The client waits for that
// answer the fence wait and a second more, so a late fence does not make it ask the backup, or T again, while T still
// holds the first hello.
inline constexpr std::chrono::milliseconds kResumeMoveFenceWait{3000};
inline constexpr std::chrono::milliseconds kResumeMoveAnswerWait{kResumeMoveFenceWait + std::chrono::milliseconds(1000)};
inline constexpr std::chrono::milliseconds kResumeSilenceDefault{2000};
inline constexpr std::chrono::milliseconds kResumeSilenceMin{1000};
inline constexpr std::chrono::milliseconds kResumeSilenceMax{10000};
inline constexpr std::chrono::seconds kResumeWindowDefault{90};
inline constexpr std::chrono::milliseconds kResumeRetryDefault{500}; // refused 3, 4 or 7 without retry_ms
// Chat lines a gap keeps for the new session (client-resume.md 12); more are refused.
inline constexpr std::size_t kResumeChatQueue = 16;
// The system line for an action refused during a gap (client-resume.md 12; step5-plan.md 4.13).
inline constexpr const char* kResumeRefusedLine = "You cannot do that while reconnecting.";
// The banner over the HUD while resuming (client-resume.md 12).
inline constexpr const char* kResumeBannerText = "Reconnecting to the zone...";

// The backoff after the n-th attempt that got no answer (n from 0): 0.5, 1, then 2 s.
std::chrono::milliseconds resume_backoff(std::uint32_t n);

// Refused reasons (client-resume.md 4.1, kind 4).
inline constexpr std::uint16_t kResumeRefusedBadToken = 1;
inline constexpr std::uint16_t kResumeRefusedExpired = 2;
inline constexpr std::uint16_t kResumeRefusedNotOwner = 3;
inline constexpr std::uint16_t kResumeRefusedLoading = 4;
inline constexpr std::uint16_t kResumeRefusedNotHere = 5;
inline constexpr std::uint16_t kResumeRefusedSuperseded = 6;
inline constexpr std::uint16_t kResumeRefusedRateLimited = 7;
inline constexpr std::uint16_t kResumeRefusedUnknown = 8;
const char* resume_refused_name(std::uint16_t reason);

// Accepted flags (client-resume.md 4.1, kind 3).
inline constexpr std::uint32_t kResumeAcceptedFailover = 1u << 0;
inline constexpr std::uint32_t kResumeAcceptedFresh = 1u << 1;
inline constexpr std::uint32_t kResumeAcceptedPlaced = 1u << 2;
inline constexpr std::uint32_t kResumeAcceptedSameHost = 1u << 3;

// How a resume ended.
enum class ResumeEnd : std::uint8_t {
    Resumed,      // an attempt was accepted: its session is the zone session now
    Recovered,    // the old session heard the server again: it goes on, nothing switched
    Refused,      // the zone refused the token (1, 2, 5, 6, 8 or an unknown reason): the stock link death
    WindowPassed, // the resume window ran out: the stock link death
    NoHost,       // every host dropped out: the stock link death
    Left,         // the zone was left or the connection ended meanwhile
};
const char* to_string(ResumeEnd e);

// What the client does with a zone packet it would send during a gap (client-resume.md 12).
enum class ResumeGapRule : std::uint8_t {
    Send,   // not in a gap
    Drop,   // movement (OP_ClientUpdate): kept local, the first position after the gap carries it
    Queue,  // chat (OP_ChannelMessage, OP_Emote): up to kResumeChatQueue lines, sent on the new session
    Hold,   // /camp (OP_Camp): sent when the gap ends
    Refuse, // an action that changes state (inventory, loot, trade, merchants, tradeskills, casting, combat abilities and
            // skills, pets, zoning, doors, objects): not sent, and the player told kResumeRefusedLine; when the gap
            // ends a resync puts back what the client changed in its own view
    Target, // a target change (OP_TargetMouse, OP_TargetCommand): not sent; the target as it stands then goes out when
            // the gap ends
    Quiet,  // anything else the client sends by itself: not sent, nothing said
};
ResumeGapRule resume_gap_rule(std::uint16_t wire_opcode);

// One attempt: a new session to `target` and a hello.
struct ResumeAttempt {
    ResumeTarget target;
    std::uint16_t number = 0; // the hello's attempt (1, 2, ...)
    std::uint32_t flags = 0;  // the hello's flags (kResumeHello*)
    bool named = false;       // the endpoint a refused 3 named (dropped when it then does not answer)
};

// One resume, as it ended.
struct ResumeSummary {
    ResumeEnd end = ResumeEnd::Resumed;
    std::uint32_t flags = 0;              // why it started (kResumeHello*), every cause seen
    std::uint16_t attempts = 0;           // attempts started
    std::chrono::milliseconds gap{0};     // from the last datagram the old session heard to the end
    std::chrono::milliseconds resuming{0}; // from the start of the resume to the end
    std::string where;                    // Resumed: the host:port that accepted; Refused: the one that refused
    std::uint16_t reason = 0;             // Refused: the zone's reason
    std::uint32_t accepted_flags = 0, player_id = 0, resync_id = 0; // Resumed: the accepted's fields
    bool move = false;                    // a planned move's resume (CR4)
    std::uint32_t move_id = 0;            // its move id
};

class ResumeEngine {
public:
    using Clock = std::chrono::steady_clock;

    // An offer of the current zone session (kind 1 with a target). The newest is kept: its token, targets and numbers
    // are what the next attempt uses (an offer the old session still receives while resuming included).
    void offer(const ResumePacket& offer);
    bool armed() const { return offer_.has_value(); }
    const std::optional<ResumePacket>& held_offer() const { return offer_; }
    // The silence that starts a resume, and its window, from the newest offer (defaults without one).
    std::chrono::milliseconds silence() const;
    std::chrono::milliseconds window() const;
    // The zone was left or the connection ended: forgets the offer and any resume (no summary).
    void disarm();

    // A planned move (kind 2 with a target) while armed: the move's token and targets become the held offer's (its
    // silence and window stay), and a move's resume starts now, replacing a resume under way (the caller lets go of its
    // sessions first; it gets no summary). Ignored unarmed or without a target. True when the move's resume started.
    bool move(const ResumePacket& move, Clock::time_point now);
    // The resume under way answers a planned move, and that move's id (0 otherwise).
    bool moving() const { return run_ && run_->move; }
    std::uint32_t move_id() const { return run_ && run_->move ? run_->move_id : 0; }

    // ---- one resume ----
    bool resuming() const { return run_.has_value(); }
    // Starts resuming (armed, not resuming): `why` a kResumeHello* bit, `silence_began` when the old session last heard
    // the server (the window counts from it).
    void start(std::uint32_t why, Clock::time_point silence_began, Clock::time_point now);
    // Another cause seen while resuming (the old session's OP_OutOfSession after the silence): the next hellos carry it.
    void add_cause(std::uint32_t why);
    std::uint32_t causes() const { return run_ ? run_->flags : 0; }
    Clock::time_point silence_began() const { return run_ ? run_->silence_began : Clock::time_point{}; }
    Clock::time_point started() const { return run_ ? run_->started : Clock::time_point{}; }
    // The window ran out: the resume must end with WindowPassed.
    bool expired(Clock::time_point now) const { return run_ && now >= run_->silence_began + window(); }

    // The next attempt, when one is due: none in flight, its time has come, a host is left, and not recovering.
    // Marks it in flight.
    std::optional<ResumeAttempt> next_attempt(Clock::time_point now);
    bool in_flight() const { return run_ && run_->attempt.has_value(); }
    const std::optional<ResumeAttempt>& attempt() const;
    // The attempt's session connected and the hello went out: the answer is due within answer_wait().
    void hello_sent(Clock::time_point now);
    bool hello_out() const { return run_ && run_->attempt && run_->hello_at; }
    // How long a hello's answer is waited for: kResumeAnswerWait, kResumeMoveAnswerWait for a move's resume.
    std::chrono::milliseconds answer_wait() const {
        return run_ && run_->move ? kResumeMoveAnswerWait : kResumeAnswerWait;
    }
    // The hello's answer is overdue.
    bool answer_overdue(Clock::time_point now) const {
        return hello_out() && now - *run_->hello_at >= answer_wait();
    }
    // When there is nothing to do before (the next attempt's time); nullopt when an attempt is in flight.
    std::optional<Clock::time_point> next_at() const;

    // What the resume does after an attempt's outcome.
    enum class Step : std::uint8_t {
        Continue, // more attempts follow (next_attempt says when)
        Switch,   // accepted: switch to the attempt's session (the summary is ready)
        Stop,     // the resume ended (Recovered, Refused, NoHost): finish() gives its summary
    };
    // The attempt got nowhere: its session did not connect, or ended, or the answer did not come in time. `keep_late`:
    // its hello is out and its session is kept to hear a late answer (it becomes late(), replacing an older one).
    Step attempt_failed(Clock::time_point now, bool keep_late = false);
    // The late attempt (above), while one is kept.
    const std::optional<ResumeAttempt>& late() const;
    // The late attempt's answer: accepted switches to its session; anything else lets it go.
    Step late_answer(const ResumePacket& v);
    // The late attempt's session ended without an answer, or the caller let it go.
    Step late_gone();
    // A refused 6 waits for the late attempt's answer: true while it does (no next attempt meanwhile).
    bool waiting_late() const { return run_ && run_->late_wait.has_value(); }
    // The late attempt's wait ran out: Stop (Refused) when it did.
    Step late_tick(Clock::time_point now);
    // The attempt's answer (kind 3 or 4; anything else is ignored and gives Continue with the attempt still in flight).
    Step answer(const ResumePacket& v, Clock::time_point now);
    // The old session heard the server again. True when the resume ends now (Recovered: no hello was out, the attempt
    // is dropped); false while a hello is out (its answer decides), when not resuming, and for a move's resume (the old
    // host keeps the session alive after the move; it is no longer the zone's).
    bool old_heard();
    bool recovering() const { return run_ && run_->recovering; }

    // Ends the resume (a Stop or a Switch, a window that ran out, the zone left) and gives its summary.
    ResumeSummary finish(ResumeEnd end, Clock::time_point now);
    // Why a Stop ended it.
    ResumeEnd stop_reason() const { return run_ ? run_->stop : ResumeEnd::Left; }

    // The token the hellos send (the newest offer's).
    const ResumeToken& token() const;

private:
    struct Run {
        std::uint32_t flags = 0;
        Clock::time_point silence_began{}, started{};
        std::deque<ResumeTarget> named;    // endpoints a refused 3 named, tried before the rotation
        std::vector<ResumeTarget> dropped; // hosts that are out for the rest of this resume
        std::size_t rotation = 0;          // the next of rotation_targets()
        std::optional<ResumeTarget> again; // the same host once more (refused 3, 4, 7 with a retry)
        std::optional<ResumeAttempt> attempt;
        std::optional<Clock::time_point> hello_at;
        std::optional<ResumeAttempt> late;           // an overdue attempt still heard
        std::optional<Clock::time_point> late_wait;  // a refused 6 waits for the late attempt until then
        std::string late_wait_where;                 // the host that refused 6
        Clock::time_point next{};
        std::uint32_t backoffs = 0;
        std::uint16_t attempts = 0;
        bool recovering = false;
        ResumeEnd stop = ResumeEnd::Left;
        std::string where;
        std::uint16_t reason = 0;
        std::uint32_t accepted_flags = 0, player_id = 0, resync_id = 0;
        bool move = false; // a planned move's: its owner (T) first, the old session's news ignored
        std::uint32_t move_id = 0;
    };
    // The offer's hosts in attempt order (backup first; a move's owner first), without the dropped ones.
    std::vector<ResumeTarget> rotation_targets() const;
    bool is_dropped(const ResumeTarget& t) const;
    Step stop(ResumeEnd why);

    std::optional<ResumePacket> offer_;
    std::optional<Run> run_;
};

} // namespace hailstone::net
