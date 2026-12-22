#pragma once

// The display's end of one box's stream (Hailstone's own; docs/research/headless-boxes.md, "Transport", step 1e).
// PUB/SUB loses messages silently (a slow joiner, the high water mark, a reconnect), so every live message is
// numbered: a gap, a message that cannot be read or a new epoch (the box started again) makes the copy invalid and
// asks the box for a resync, which it answers with its catch-up log. Until the catch-up's end, live messages are
// dropped; after it the stream goes on from the sequence the end names.
//
// receive() says what to do with the copy: build it again from nothing (`reset`) or follow the box to another zone
// (`zone_changed`), then apply `packets` in order, `own` and `possessions`. The copy itself (an observer GameConnection) is the display's, step 2.

#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "net/box_stream.h"

namespace hailstone::net::box {

class StreamReceiver {
public:
    using Clock = std::chrono::steady_clock;
    // A resync asked for and not answered is asked again after this long.
    static constexpr std::chrono::milliseconds kResyncRetry{1000};

    enum class State {
        NoCopy,     // waiting for a catch-up (a resync asked for)
        CatchingUp, // the catch-up's parts arriving
        Live,       // the copy follows the live stream
    };

    struct Result {
        bool reset = false;               // the copy is built again from nothing, before `packets`
        // The box changed zone (the message's zone generation went up): the copy forgets the old zone
        // (GameConnection::observe_zone_change) before `packets` and `own`. Never with `reset`.
        bool zone_changed = false;
        std::vector<StreamPacket> packets; // to apply in order
        std::optional<OwnState> own;
        std::optional<Possessions> possessions;
        std::vector<ChatLine> chat; // the box's chat lines (attached), in order
        // The box's remote windows (attached): one of these a message, in the stream's order (ui/remote_frame.h).
        std::optional<UiFrame> ui_frame;
        std::optional<UiTexture> ui_texture;
        std::vector<UiName> ui_names;
        std::optional<std::vector<std::pair<std::string, std::string>>> chat_layout; // Kind::ChatLayout
        std::optional<std::vector<std::pair<std::string, std::string>>> ui_settings; // Kind::UiSettings
        bool ui_settings_whole = false;
        std::optional<DisplayRequest> display_request; // Kind::DisplayRequest: the box's windows ask the display
        std::optional<std::vector<std::byte>> resync; // a Resync message to send to the box
    };

    Result receive(std::span<const std::byte> bytes, Clock::time_point now);
    // A resync again, when the last one went unanswered for kResyncRetry.
    std::optional<std::vector<std::byte>> tick(Clock::time_point now);
    // A catch-up is on its way unasked (the watch that made the copy brings it): what arrives ahead of it (the box's
    // answer to the watch, its own state) asks for none, unless none has begun within kResyncRetry.
    void expect_catchup(Clock::time_point now) { resync_at_ = now; }

    State state() const { return state_; }
    bool valid() const { return state_ == State::Live; }
    std::uint64_t expected() const { return expected_; }
    std::uint32_t zone_generation() const { return zone_generation_; }
    std::uint64_t resyncs_asked() const { return resyncs_; }

private:
    void invalidate(Result& r, Clock::time_point now);
    std::vector<std::byte> resync_message(Clock::time_point now);

    State state_ = State::NoCopy;
    std::optional<Epoch> epoch_;
    std::uint64_t expected_ = 0;
    std::uint32_t zone_generation_ = 0;
    std::uint32_t parts_expected_ = 0;
    std::vector<std::vector<StreamPacket>> parts_;
    std::optional<Clock::time_point> resync_at_;
    std::uint64_t resyncs_ = 0;
};

} // namespace hailstone::net::box
