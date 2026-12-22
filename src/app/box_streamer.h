#pragma once

// A headless box's stream to the display (docs/research/headless-boxes.md, "The stream", steps 1d and 2b): its own
// state when it changes and, while the display keeps a copy of the box, the packets its sessions receive, filtered
// by the forwarding table (net/forwarding.h), one batch a loop pass; numbered in one sequence per epoch (the box
// run's presence uuid). What goes follows the display's watch (net::box::Watch): with none, the own state alone;
// for a kept copy, the filtered stream with the position updates coalesced (the latest per spawn, at most every
// position_interval); attached, everything forwarded as it comes. Unattached, the own state goes at most every
// own_interval. While the display keeps a copy, the box's possessions (net::box::Possessions) go too when they
// change, at the same rate, and after every catch-up.
//
// Chat (step 3c): the box's own chat lines, numbered as it makes them (net::box::ChatLine), the ones a script or plugin
// writes too. It keeps the last kChatRingPerKind of each kind in a ring, whether a display listens or not. Attached,
// the ring goes first (on the pass the watch turns to attached, and after a catch-up while attached), then each new
// line as it comes, after that pass's packets. The ring's lines carry no bubble speech: it is for the line as it was
// said, not again. The display shows a line it was given twice (the ring again) once, by its number.
//
// It builds the messages and hands them to `send`; the transport (app/box_stream_link.h, to the display) is the
// caller's.

#include <chrono>
#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <span>
#include <vector>

#include "net/box_stream.h"
#include "net/packet.h"

namespace hailstone::net { class GameConnection; }

namespace hailstone::app {

class BoxStreamer {
public:
    using Clock = std::chrono::steady_clock;

    struct Options {
        net::box::Epoch epoch{};
        // One encoded message (net/box_stream.h). Null: nothing is built.
        std::function<void(std::vector<std::byte>)> send;
        // Unattached, the coalesced position updates go at most this often.
        std::chrono::milliseconds position_interval{100};
        // Unattached, a changed own state goes at most this often (attached: at once). It moves with the body on
        // every pass, and a box list or a copy not drawn needs no more.
        std::chrono::milliseconds own_interval{100};
    };

    explicit BoxStreamer(Options options) : opt_(std::move(options)) {}

    // A packet a session received (the connection's taps), in the zone generation it came in.
    void packet(net::box::Stream stream, const net::AppPacket& p, std::uint32_t zone_generation);
    // What the display wants: Watch::None drops what was gathered and sends the own state alone; Copy the filtered
    // stream; Attached everything forwarded, presentation too, and positions not coalesced (what was held goes now).
    // A copy built from nothing needs a catch-up too, which is the caller's (send_catchup).
    void set_watch(net::box::Watch watch);
    net::box::Watch watch() const { return watch_; }
    bool attached() const { return watch_ == net::box::Watch::Attached; }
    // Once a loop pass: the batch, if anything is in it, then the own state if it changed, then the possessions if
    // they changed (set_possessions) and the display keeps a copy.
    void flush(Clock::time_point now, const net::box::OwnState& own);
    // The box's possessions as they are now; the caller gives them only when they change (they are large).
    void set_possessions(net::box::Possessions possessions);
    // The own state goes again at the next flush, changed or not (the display's watch asks for it).
    void resend_own() {
        own_sent_.reset();
        own_due_ = {};
    }

    // One of the box's chat lines (GameConnection::poll_chat), into the ring and, attached, to the display.
    void chat(net::ChatEvent line);
    static constexpr std::size_t kChatRingPerKind = 100;
    // The ring's lines, oldest first.
    std::vector<net::box::ChatLine> chat_ring() const;

    // One of the remote windows' messages (net/box_stream.h UiFrame, UiTexture, UiNames), sent now in the stream's
    // order: `encode` makes it from the header given. Attached only: otherwise nothing is sent (false).
    bool send_ui(const std::function<std::vector<std::byte>(net::box::Header)>& encode);

    std::uint64_t next_sequence() const { return sequence_; }
    // Asks the display to attach to this box (/foreground, step 3a): a message outside the stream's numbering, in the
    // current zone generation. What the box forwards follows the display's watch, not this.
    void request_attach();
    // The catch-up (a display's resync, step 1e): what is gathered goes first, then begin, the parts of `packets` and
    // end, which names the next live message's sequence; the own state is sent again after it.
    void send_catchup(Clock::time_point now, const net::box::OwnState& own, std::span<const net::box::StreamPacket> packets,
                      std::uint32_t zone_generation);

private:
    void send_batch();
    void send_chat();
    void take_positions();

    Options opt_;
    net::box::Watch watch_ = net::box::Watch::None;
    std::uint64_t sequence_ = 0;
    std::uint32_t generation_ = 0; // the batch's and the coalesced positions' zone generation
    std::vector<net::box::StreamPacket> batch_;
    // The latest position update per spawn, unattached: a flat list, and each spawn's place in it (kNoPosition: none),
    // so holding one allocates nothing new once the list has grown, and a newer update reuses the older's buffer.
    struct HeldPosition {
        std::uint16_t spawn = 0;
        net::box::StreamPacket packet;
    };
    static constexpr std::uint16_t kNoPosition = 0xffff;
    std::vector<HeldPosition> positions_;
    std::vector<std::uint16_t> position_at_; // by spawn id (65536 of them), made with the first held position
    void hold_position(std::uint16_t spawn, net::box::Stream stream, const net::AppPacket& p);
    void drop_position(std::uint16_t spawn);
    void clear_positions();
    Clock::time_point positions_due_{};
    Clock::time_point own_due_{};
    std::optional<net::box::OwnState> own_sent_;
    std::optional<net::box::Possessions> possessions_; // the latest
    bool possessions_pending_ = false;                  // not sent since they changed, or since a catch-up
    Clock::time_point possessions_due_{};
    std::uint64_t chat_number_ = 0; // the last line's
    std::array<std::deque<net::box::ChatLine>, static_cast<std::size_t>(net::ChatEvent::Kind::Other) + 1> chat_ring_;
    std::vector<net::box::ChatLine> chat_pending_; // attached: new lines not yet sent
    bool ring_pending_ = false;                    // attached: the ring goes at the next flush
};

// The packets a catch-up makes from the box's live state instead of its log (forwarding table "live"): the time of
// day, the AA table, the abilities owned, AA experience and the AA timers started, every buff slot (a fresh time
// left, or removed when empty), the target's and the pet's buff windows, and the discipline, linked reuse, item
// recast type and tribute timers, each with its time left now. `unix_now`: the system clock's seconds; `now_ms`:
// GameConnection::now_ms(). The mercenary and task timers are not made: the client keeps nothing from them (it has no
// OP_MercenaryTimer handler and only sends OP_TaskTimers). The possessions go in a message of their own.
std::vector<net::box::StreamPacket> live_catchup_packets(const net::GameConnection& conn, std::int64_t unix_now,
                                                         std::int64_t now_ms);

} // namespace hailstone::app
