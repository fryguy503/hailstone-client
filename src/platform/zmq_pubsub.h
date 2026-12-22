#pragma once

// One ZeroMQ publisher and one subscriber, for the actors' mesh (net/actor_mesh.h): the publisher is bound to a port
// the system picks on the loopback address, and the subscriber connects to the other clients' publishers. Every
// message is two frames, a topic (what a subscriber filters on, by prefix) and a body. Built only with libzmq
// (HAILSTONE_ACTORS_ZMQ, cmake/Dependencies.cmake); without it open() fails and nothing else does anything.
//
// One thread uses it (the mesh's network thread): ZeroMQ's sockets are not to be shared. The exception is wake(),
// which another thread calls (always the same one) to end that thread's receive() wait early: it sends on an
// in-process socket of its own, made here and used only by it.
//
// The sockets do not wait: publish drops a message a slow subscriber has no room for (ZeroMQ's high-water mark), and
// one sent before a subscriber has connected (ZeroMQ's "slow joiner") reaches only those connected already.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hailstone::platform {

class ZmqPubSub {
public:
    struct Message {
        std::string topic;
        std::vector<std::byte> body;
    };

    ZmqPubSub();
    ~ZmqPubSub();
    ZmqPubSub(const ZmqPubSub&) = delete;
    ZmqPubSub& operator=(const ZmqPubSub&) = delete;

    // Whether this build has ZeroMQ at all.
    static bool available();

    // Makes the sockets and binds the publisher on `host` (an IPv4 address, "127.0.0.1"), port 0 for any free one.
    // A body larger than max_body is refused by the subscriber (the connection that sent it is dropped).
    bool open(const std::string& host, std::uint16_t port, std::size_t max_body, std::string& error);
    // On the thread that used the sockets, or once it has ended.
    void close();
    bool is_open() const;
    // The publisher's port (0 before open).
    std::uint16_t port() const { return port_; }

    void subscribe(std::string_view topic_prefix);
    // The subscriber connects to, or leaves, another publisher: ZeroMQ reconnects by itself after a drop.
    bool connect(const std::string& host, std::uint16_t port);
    void disconnect(const std::string& host, std::uint16_t port);

    // False when it was dropped (not open, or no room).
    bool publish(std::string_view topic, std::span<const std::byte> body);
    // The same, the body handed over rather than copied when it is at least kHandOverAt bytes (ZeroMQ frees it once
    // sent, on its own thread). The caller's vector is not to be read after.
    static constexpr std::size_t kHandOverAt = 256;
    bool publish(std::string_view topic, std::vector<std::byte>&& body);
    // Up to `max` messages that arrived, waiting at most wait_ms for the first or for a wake() (0: not at all).
    std::vector<Message> receive(std::size_t max, int wait_ms = 0);

    // From the other thread: the current or next receive() returns at once.
    void wake();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::uint16_t port_ = 0;
    std::mutex wake_mutex_; // wake() against close()
};

} // namespace hailstone::platform
