#include "net/box_link.h"

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <future>
#include <iterator>
#include <mutex>
#include <random>
#include <thread>
#include <utility>
#include <variant>

#include "core/byte_io.h"
#include "core/log.h"
#include "core/loop_wake.h"
#include "platform/thread_name.h"
#include "platform/zmq_pubsub.h"

namespace hailstone::net::box {

namespace {

constexpr std::string_view kHost = "127.0.0.1";
// The most taken from the sockets at one wake, and the most queued for the owner (past it the oldest go: a gap the
// stream's sequence numbers see).
constexpr std::size_t kMaxReceivePerWake = 4096;
constexpr std::size_t kMaxQueued = 10000;
// A message's topic and body; the body at most a box message.
constexpr std::size_t kMaxBody = kMaxMessage;
// How long the thread waits on its sockets when nothing wakes it.
constexpr int kIdleWaitMs = 1000;

} // namespace

std::string epoch_hex(const Epoch& epoch) {
    constexpr char kDigits[] = "0123456789abcdef";
    std::string out;
    out.reserve(32);
    for (const std::uint8_t b : epoch) {
        out += kDigits[b >> 4];
        out += kDigits[b & 15];
    }
    return out;
}

Epoch new_epoch() {
    std::random_device rd;
    Epoch e{};
    for (std::size_t i = 0; i < e.size(); i += 4) {
        const std::uint32_t v = rd();
        for (std::size_t k = 0; k < 4; ++k) e[i + k] = static_cast<std::uint8_t>(v >> (8 * k));
    }
    return e;
}

std::string box_topic(const Epoch& epoch) { return "b" + epoch_hex(epoch); }

std::optional<Epoch> message_epoch(std::span<const std::byte> bytes) {
    // The header: version u16, kind u16, then the epoch (net/box_stream.h).
    if (bytes.size() < kHeaderSize) return std::nullopt;
    ByteReader r(bytes);
    r.skip(4);
    Epoch e{};
    for (auto& b : e) b = r.le<std::uint8_t>();
    return e;
}

std::optional<std::uint16_t> message_kind(std::span<const std::byte> bytes) {
    if (bytes.size() < kHeaderSize) return std::nullopt;
    ByteReader r(bytes);
    r.skip(2);
    return r.le<std::uint16_t>();
}

struct LinkSocket::State {
    struct Connect { std::uint16_t port; };
    struct Disconnect { std::uint16_t port; };
    struct Publish { std::string topic; std::vector<std::byte> body; };
    using Work = std::variant<Connect, Disconnect, Publish>;

    platform::ZmqPubSub pubsub; // the thread's, but for wake()
    std::string topic;
    core::LoopWake* wake = nullptr;
    std::uint16_t port = 0; // set before open() returns

    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Work> outgoing;
    std::deque<Message> incoming;
    bool stop = false;
    std::thread thread;

    void run(std::promise<std::string> started);
};

void LinkSocket::State::run(std::promise<std::string> started) {
    {
        std::string error;
        if (!pubsub.open(std::string(kHost), 0, kMaxBody, error)) {
            pubsub.close();
            started.set_value(error.empty() ? std::string("cannot open the sockets") : error);
            return;
        }
        pubsub.subscribe(topic);
        port = pubsub.port();
        started.set_value({});
    }
    try {
        for (;;) {
            std::deque<Work> work;
            {
                std::lock_guard g(mutex);
                if (stop) break;
                work.swap(outgoing);
            }
            for (auto& w : work) {
                if (auto* c = std::get_if<Connect>(&w)) pubsub.connect(std::string(kHost), c->port);
                else if (auto* d = std::get_if<Disconnect>(&w)) pubsub.disconnect(std::string(kHost), d->port);
                else if (auto* p = std::get_if<Publish>(&w)) pubsub.publish(p->topic, std::move(p->body));
            }
            auto got = pubsub.receive(kMaxReceivePerWake, kIdleWaitMs);
            if (got.empty()) continue;
            {
                std::lock_guard g(mutex);
                for (auto& m : got) incoming.push_back({std::move(m.topic), std::move(m.body)});
                while (incoming.size() > kMaxQueued) incoming.pop_front();
            }
            changed.notify_all();
            if (wake) wake->notify();
        }
    } catch (const std::exception& e) {
        log::warn("box link: the socket thread stopped: {}", e.what());
    }
    pubsub.close();
}

LinkSocket::LinkSocket() : state_(std::make_unique<State>()) {}

std::unique_ptr<LinkSocket> LinkSocket::open(std::string topic, core::LoopWake* wake, std::string& error) {
    if (!platform::ZmqPubSub::available()) {
        error = "built without ZeroMQ";
        return nullptr;
    }
    std::unique_ptr<LinkSocket> link(new LinkSocket());
    State& s = *link->state_;
    s.topic = std::move(topic);
    s.wake = wake;
    std::promise<std::string> started;
    auto result = started.get_future();
    s.thread = std::thread([&s, p = std::move(started)]() mutable {
        platform::name_thread("box link");
        s.run(std::move(p));
    });
    error = result.get();
    if (!error.empty()) {
        s.thread.join();
        return nullptr;
    }
    return link;
}

LinkSocket::~LinkSocket() {
    {
        std::lock_guard g(state_->mutex);
        state_->stop = true;
    }
    state_->pubsub.wake();
    if (state_->thread.joinable()) state_->thread.join();
}

std::uint16_t LinkSocket::port() const { return state_->port; }

void LinkSocket::connect(std::uint16_t port) {
    {
        std::lock_guard g(state_->mutex);
        state_->outgoing.emplace_back(State::Connect{port});
    }
    state_->pubsub.wake();
}

void LinkSocket::disconnect(std::uint16_t port) {
    {
        std::lock_guard g(state_->mutex);
        state_->outgoing.emplace_back(State::Disconnect{port});
    }
    state_->pubsub.wake();
}

void LinkSocket::publish(std::string topic, std::vector<std::byte> body) {
    {
        std::lock_guard g(state_->mutex);
        state_->outgoing.emplace_back(State::Publish{std::move(topic), std::move(body)});
        // (only publishes are ever dropped here: a connect or disconnect is never past the oldest publish for long)
        while (state_->outgoing.size() > kMaxQueued) {
            auto it = std::find_if(state_->outgoing.begin(), state_->outgoing.end(),
                                   [](const State::Work& w) { return std::holds_alternative<State::Publish>(w); });
            if (it == state_->outgoing.end()) break;
            state_->outgoing.erase(it);
        }
    }
    state_->pubsub.wake();
}

std::vector<LinkSocket::Message> LinkSocket::receive() {
    std::deque<Message> got;
    {
        std::lock_guard g(state_->mutex);
        got.swap(state_->incoming);
    }
    return {std::make_move_iterator(got.begin()), std::make_move_iterator(got.end())};
}

void LinkSocket::wait(int wait_ms) {
    std::unique_lock g(state_->mutex);
    state_->changed.wait_for(g, std::chrono::milliseconds(wait_ms), [&] { return !state_->incoming.empty(); });
}

std::unique_ptr<DisplayLink> DisplayLink::open(core::LoopWake* wake, std::string& error) {
    auto socket = LinkSocket::open(std::string(kStreamTopic), wake, error);
    if (!socket) return nullptr;
    return std::unique_ptr<DisplayLink>(new DisplayLink(std::move(socket)));
}

void DisplayLink::add_box(const Epoch& epoch, std::uint16_t port) {
    auto [it, added] = boxes_.try_emplace(epoch);
    if (!added && it->second.port == port) return;
    if (!added && it->second.port != 0) socket_->disconnect(it->second.port);
    it->second.port = port;
    socket_->connect(port);
    it->second.watch_due = {}; // its watch goes at the next tick (a slow joiner may miss it; it is repeated)
}

void DisplayLink::remove_box(const Epoch& epoch) {
    const auto it = boxes_.find(epoch);
    if (it == boxes_.end()) return;
    socket_->disconnect(it->second.port);
    boxes_.erase(it);
}

void DisplayLink::send_watch(const Epoch& epoch, Box& entry, Clock::time_point now) {
    Header h;
    h.epoch = epoch;
    socket_->publish(box_topic(epoch), encode_watch(h, entry.watch));
    entry.watch_due = now + kWatchRepeat;
}

void DisplayLink::set_watch(const Epoch& epoch, Watch watch, Clock::time_point now) {
    const auto it = boxes_.find(epoch);
    if (it == boxes_.end()) return;
    it->second.watch = watch;
    send_watch(epoch, it->second, now);
}

void DisplayLink::send(const Epoch& epoch, std::vector<std::byte> message) {
    if (!boxes_.contains(epoch)) return;
    socket_->publish(box_topic(epoch), std::move(message));
}

std::vector<DisplayLink::Incoming> DisplayLink::receive() {
    std::vector<Incoming> out;
    for (auto& m : socket_->receive()) {
        const auto epoch = message_epoch(m.body);
        if (!epoch || !boxes_.contains(*epoch)) continue;
        out.push_back({*epoch, std::move(m.body)});
    }
    return out;
}

void DisplayLink::tick(Clock::time_point now) {
    for (auto& [epoch, entry] : boxes_)
        if (now >= entry.watch_due) send_watch(epoch, entry, now);
}

} // namespace hailstone::net::box
