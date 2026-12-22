#pragma once

// A session with no socket, for the display's copy of a headless box (Hailstone's own;
// docs/research/headless-boxes.md, "The display's copies"). The copy is an ordinary GameConnection whose world and
// zone sessions are mirror sessions: receive() gives the packets the box's stream brought (queued with the feed), so
// update() and every handler run as they do with a server; send() drops what the copy would send, since the box is
// the one that talks to the server.
//
// Threading: no lock. The copy's owner queues packets and runs the connection on one thread.

#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "net/packet.h"
#include "net/session.h"

namespace hailstone::net {

class MirrorSession final : public Session {
public:
    // Shared by the session (which the connection owns, and may drop) and the copy's owner.
    struct Feed {
        std::deque<AppPacket> in;
        std::uint64_t dropped = 0; // packets the connection sent, none of which went anywhere
    };

    explicit MirrorSession(std::shared_ptr<Feed> feed) : feed_(std::move(feed)) {}

    void connect(const std::string&, std::uint16_t) override {}
    void update() override {}
    // Always connected: the link is the box's. A copy whose box camps or goes away is dropped by its owner, not
    // ended through its sessions.
    SessionState state() const override { return SessionState::Connected; }
    std::string error() const override { return {}; }
    void send(const AppPacket&, bool) override { ++feed_->dropped; }
    std::optional<AppPacket> receive() override {
        if (feed_->in.empty()) return std::nullopt;
        AppPacket p = std::move(feed_->in.front());
        feed_->in.pop_front();
        return p;
    }
    void disconnect() override {}

private:
    std::shared_ptr<Feed> feed_;
};

} // namespace hailstone::net
