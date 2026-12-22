#pragma once

// The stream's transport between the headless boxes and the display (Hailstone's own; docs/research/headless-boxes.md,
// "Transport", step 2d): ZeroMQ PUB/SUB on the loopback address (platform/zmq_pubsub.h), apart from the actors' mesh.
//
// Each end binds a publisher on a free port and says where in the box files (core/box_status.h): a box its port and
// epoch in its <account>.status, the display its port in display.stream while it holds display.lock. A box publishes
// its messages (net/box_stream.h) on kStreamTopic, read only by the display, which tells the boxes apart by the
// epoch in each message's header. The display publishes to a box on box_topic(its epoch), the one topic that box
// subscribes to. PUB/SUB loses messages silently (a slow joiner, the high water mark, a reconnect): the stream's
// sequence numbers and resyncs mend that (net/box_receiver.h), and the display repeats each box's watch every
// kWatchRepeat, which the box answers with its own state.
//
// The sockets run on a thread of their own (LinkSocket); the owner's thread only queues and takes.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "net/box_stream.h"

namespace hailstone::core { class LoopWake; }

namespace hailstone::net::box {

inline constexpr std::string_view kStreamTopic = "s";
// A box's topic: "b" and its epoch's 32 hexadecimal digits.
std::string box_topic(const Epoch& epoch);
// An epoch's 32 lower-case hexadecimal digits (epoch_from_uuid's inverse).
std::string epoch_hex(const Epoch& epoch);
// A new box run's epoch: 16 random bytes.
Epoch new_epoch();
// The epoch in a message's header, read without parsing the rest; nullopt for a message too short to have one.
std::optional<Epoch> message_epoch(std::span<const std::byte> bytes);
// Likewise the kind (any value, a known kind or not).
std::optional<std::uint16_t> message_kind(std::span<const std::byte> bytes);

// One publisher and one subscriber (platform::ZmqPubSub) on a thread of their own. Everything but port() is queued
// for that thread; receive() takes what it got.
class LinkSocket {
public:
    struct Message {
        std::string topic;
        std::vector<std::byte> body;
    };
    // Bound to a free port on 127.0.0.1 and subscribed to `topic`; nullptr (and `error`) when ZeroMQ is missing or
    // the bind fails. `wake` (may be null) is notified when messages are queued for receive(); it outlives the socket.
    static std::unique_ptr<LinkSocket> open(std::string topic, core::LoopWake* wake, std::string& error);
    ~LinkSocket();
    LinkSocket(const LinkSocket&) = delete;
    LinkSocket& operator=(const LinkSocket&) = delete;

    std::uint16_t port() const;
    void connect(std::uint16_t port);
    void disconnect(std::uint16_t port);
    void publish(std::string topic, std::vector<std::byte> body);
    std::vector<Message> receive();
    // Tests: waits up to wait_ms for something to receive().
    void wait(int wait_ms);

private:
    struct State;
    LinkSocket();
    std::unique_ptr<State> state_;
};

// The display's end: the boxes it reaches, by epoch, and the watch it keeps for each.
class DisplayLink {
public:
    using Clock = std::chrono::steady_clock;
    // How often a box's watch is sent again: a lost one is mended, and the box answers with its own state.
    static constexpr std::chrono::milliseconds kWatchRepeat{1000};

    static std::unique_ptr<DisplayLink> open(core::LoopWake* wake, std::string& error);
    std::uint16_t port() const { return socket_->port(); }

    // A box from its status file: its publisher connected to (again when the port changed).
    void add_box(const Epoch& epoch, std::uint16_t port);
    // A box gone (its lock let go, or a new epoch for its account): left, and its messages dropped.
    void remove_box(const Epoch& epoch);
    bool has_box(const Epoch& epoch) const { return boxes_.contains(epoch); }
    // What the display wants of the box: sent now and again every kWatchRepeat.
    void set_watch(const Epoch& epoch, Watch watch, Clock::time_point now);
    // Any other message to the box (a resync).
    void send(const Epoch& epoch, std::vector<std::byte> message);

    struct Incoming {
        Epoch box{};
        std::vector<std::byte> message;
    };
    // What the known boxes sent, in order; a message from no box added is dropped.
    std::vector<Incoming> receive();
    // The watches due again.
    void tick(Clock::time_point now);
    void wait(int wait_ms) { socket_->wait(wait_ms); }

private:
    struct Box {
        std::uint16_t port = 0;
        Watch watch = Watch::None;
        Clock::time_point watch_due{};
    };
    explicit DisplayLink(std::unique_ptr<LinkSocket> socket) : socket_(std::move(socket)) {}
    void send_watch(const Epoch& epoch, Box& entry, Clock::time_point now);

    std::unique_ptr<LinkSocket> socket_;
    std::map<Epoch, Box> boxes_;
};

} // namespace hailstone::net::box
