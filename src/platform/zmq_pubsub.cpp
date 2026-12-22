#include "platform/zmq_pubsub.h"

#include <charconv>

#if HAILSTONE_HAVE_ZMQ
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif
#include <zmq.h>
#endif

namespace hailstone::platform {

namespace {

std::string endpoint(const std::string& host, std::uint16_t port) {
    return "tcp://" + host + ":" + (port ? std::to_string(port) : std::string("*"));
}

} // namespace

#if HAILSTONE_HAVE_ZMQ

namespace {

// How many messages each socket queues for one peer before it drops (ZeroMQ's high-water mark).
constexpr int kHighWater = 10000;

std::string zmq_error(const char* what) { return std::string(what) + ": " + zmq_strerror(zmq_errno()); }

void set_int(void* socket, int option, int value) { zmq_setsockopt(socket, option, &value, sizeof value); }

} // namespace

// The wake sockets' in-process address: one per context, so one name does for every ZmqPubSub.
constexpr const char* kWakeEndpoint = "inproc://hailstone-wake";

struct ZmqPubSub::Impl {
    void* context = nullptr;
    void* pub = nullptr;
    void* sub = nullptr;
    void* wake_pull = nullptr; // read by receive()'s thread
    void* wake_push = nullptr; // written by wake()'s
};

ZmqPubSub::ZmqPubSub() : impl_(std::make_unique<Impl>()) {}
ZmqPubSub::~ZmqPubSub() { close(); }

bool ZmqPubSub::available() { return true; }

bool ZmqPubSub::open(const std::string& host, std::uint16_t port, std::size_t max_body, std::string& error) {
    close();
    Impl& m = *impl_;
    m.context = zmq_ctx_new();
    if (!m.context) {
        error = zmq_error("zmq_ctx_new");
        return false;
    }
    zmq_ctx_set(m.context, ZMQ_IO_THREADS, 1);
    zmq_ctx_set(m.context, ZMQ_BLOCKY, 0); // closing never waits for unsent messages
    m.pub = zmq_socket(m.context, ZMQ_PUB);
    m.sub = zmq_socket(m.context, ZMQ_SUB);
    m.wake_pull = zmq_socket(m.context, ZMQ_PULL);
    m.wake_push = zmq_socket(m.context, ZMQ_PUSH);
    if (!m.pub || !m.sub || !m.wake_pull || !m.wake_push) {
        error = zmq_error("zmq_socket");
        close();
        return false;
    }
    for (void* s : {m.pub, m.sub, m.wake_pull, m.wake_push}) set_int(s, ZMQ_LINGER, 0);
    set_int(m.wake_push, ZMQ_SNDHWM, 1); // one wake waiting is as good as many
    if (zmq_bind(m.wake_pull, kWakeEndpoint) != 0 || zmq_connect(m.wake_push, kWakeEndpoint) != 0) {
        error = zmq_error("the wake socket");
        close();
        return false;
    }
    set_int(m.pub, ZMQ_SNDHWM, kHighWater);
    set_int(m.sub, ZMQ_RCVHWM, kHighWater);
    const auto max = static_cast<std::int64_t>(max_body);
    zmq_setsockopt(m.sub, ZMQ_MAXMSGSIZE, &max, sizeof max);
    if (zmq_bind(m.pub, endpoint(host, port).c_str()) != 0) {
        error = zmq_error("zmq_bind");
        close();
        return false;
    }
    char bound[256] = {};
    std::size_t len = sizeof bound - 1;
    if (zmq_getsockopt(m.pub, ZMQ_LAST_ENDPOINT, bound, &len) != 0) {
        error = zmq_error("ZMQ_LAST_ENDPOINT");
        close();
        return false;
    }
    const std::string_view text(bound);
    const auto colon = text.rfind(':');
    std::uint16_t p = 0;
    if (colon == std::string_view::npos ||
        std::from_chars(text.data() + colon + 1, text.data() + text.size(), p).ec != std::errc{} || p == 0) {
        error = "zmq_bind: no port in " + std::string(text);
        close();
        return false;
    }
    port_ = p;
    return true;
}

void ZmqPubSub::close() {
    Impl& m = *impl_;
    {
        std::lock_guard lock(wake_mutex_);
        if (m.wake_push) zmq_close(m.wake_push);
        m.wake_push = nullptr;
    }
    for (void* s : {m.pub, m.sub, m.wake_pull})
        if (s) zmq_close(s);
    if (m.context) zmq_ctx_term(m.context);
    m = Impl{};
    port_ = 0;
}

void ZmqPubSub::wake() {
    std::lock_guard lock(wake_mutex_);
    if (impl_->wake_push) zmq_send(impl_->wake_push, "", 0, ZMQ_DONTWAIT);
}

bool ZmqPubSub::is_open() const { return impl_->pub != nullptr; }

void ZmqPubSub::subscribe(std::string_view topic_prefix) {
    if (impl_->sub) zmq_setsockopt(impl_->sub, ZMQ_SUBSCRIBE, topic_prefix.data(), topic_prefix.size());
}

bool ZmqPubSub::connect(const std::string& host, std::uint16_t port) {
    return impl_->sub && port != 0 && zmq_connect(impl_->sub, endpoint(host, port).c_str()) == 0;
}

void ZmqPubSub::disconnect(const std::string& host, std::uint16_t port) {
    if (impl_->sub && port != 0) zmq_disconnect(impl_->sub, endpoint(host, port).c_str());
}

bool ZmqPubSub::publish(std::string_view topic, std::span<const std::byte> body) {
    void* pub = impl_->pub;
    if (!pub) return false;
    if (zmq_send(pub, topic.data(), topic.size(), ZMQ_SNDMORE | ZMQ_DONTWAIT) < 0) return false;
    return zmq_send(pub, body.data(), body.size(), ZMQ_DONTWAIT) >= 0;
}

bool ZmqPubSub::publish(std::string_view topic, std::vector<std::byte>&& body) {
    // A small body is copied as before (ZeroMQ keeps one that small inside the message anyway).
    if (body.size() < kHandOverAt) return publish(topic, std::span<const std::byte>(body));
    void* pub = impl_->pub;
    if (!pub) return false;
    if (zmq_send(pub, topic.data(), topic.size(), ZMQ_SNDMORE | ZMQ_DONTWAIT) < 0) return false;
    // The buffer handed over: ZeroMQ frees it (on its own thread) once every subscriber has been sent it.
    auto* owned = new std::vector<std::byte>(std::move(body));
    zmq_msg_t msg;
    if (zmq_msg_init_data(&msg, owned->data(), owned->size(),
                          [](void*, void* hint) { delete static_cast<std::vector<std::byte>*>(hint); }, owned) != 0) {
        delete owned;
        return false;
    }
    if (zmq_msg_send(&msg, pub, ZMQ_DONTWAIT) < 0) {
        zmq_msg_close(&msg); // (frees it)
        return false;
    }
    return true;
}

std::vector<ZmqPubSub::Message> ZmqPubSub::receive(std::size_t max, int wait_ms) {
    std::vector<Message> out;
    void* sub = impl_->sub;
    if (!sub) return out;
    if (wait_ms > 0) {
        zmq_pollitem_t items[2]{};
        items[0].socket = sub;
        items[0].events = ZMQ_POLLIN;
        items[1].socket = impl_->wake_pull;
        items[1].events = ZMQ_POLLIN;
        zmq_poll(items, 2, wait_ms);
    }
    // Wakes are taken, whatever woke the wait: they say only "look again".
    char none[1];
    while (zmq_recv(impl_->wake_pull, none, sizeof none, ZMQ_DONTWAIT) >= 0) {
    }
    while (out.size() < max) {
        // A message's frames: the topic, then the body. One with other than two is taken whole and dropped.
        std::vector<std::vector<std::byte>> frames;
        bool more = true;
        while (more) {
            zmq_msg_t part;
            zmq_msg_init(&part);
            if (zmq_msg_recv(&part, sub, frames.empty() ? ZMQ_DONTWAIT : 0) < 0) {
                zmq_msg_close(&part);
                return out; // nothing more waiting
            }
            const auto* data = static_cast<const std::byte*>(zmq_msg_data(&part));
            frames.emplace_back(data, data + zmq_msg_size(&part));
            more = zmq_msg_more(&part) != 0;
            zmq_msg_close(&part);
        }
        if (frames.size() != 2) continue;
        out.push_back({std::string(reinterpret_cast<const char*>(frames[0].data()), frames[0].size()),
                       std::move(frames[1])});
    }
    return out;
}

#else // no ZeroMQ in this build

struct ZmqPubSub::Impl {};

ZmqPubSub::ZmqPubSub() : impl_(std::make_unique<Impl>()) {}
ZmqPubSub::~ZmqPubSub() = default;
bool ZmqPubSub::available() { return false; }
bool ZmqPubSub::open(const std::string& host, std::uint16_t port, std::size_t, std::string& error) {
    error = "this build has no ZeroMQ (HAILSTONE_ACTORS_ZMQ), so no " + endpoint(host, port);
    return false;
}
void ZmqPubSub::close() {}
void ZmqPubSub::wake() {}
bool ZmqPubSub::is_open() const { return false; }
void ZmqPubSub::subscribe(std::string_view) {}
bool ZmqPubSub::connect(const std::string&, std::uint16_t) { return false; }
void ZmqPubSub::disconnect(const std::string&, std::uint16_t) {}
bool ZmqPubSub::publish(std::string_view, std::span<const std::byte>) { return false; }
bool ZmqPubSub::publish(std::string_view, std::vector<std::byte>&&) { return false; }
std::vector<ZmqPubSub::Message> ZmqPubSub::receive(std::size_t, int) { return {}; }

#endif

} // namespace hailstone::platform
