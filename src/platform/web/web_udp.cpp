// platform::UdpSocket and name lookup in a browser, which has no UDP: each socket is a WebSocket to the gateway that
// serves the page (web/serve.py; the messages are in docs/web.md "The gateway").

#include "platform/udp_socket.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <format>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>

#include <emscripten/em_js.h>
#include <emscripten/emscripten.h>
#include <emscripten/proxying.h>
#include <emscripten/threading.h>

// The WebSockets are the page's: the program's threads wait in C++ and never get to a browser event.
EM_JS(void, hailstone_udp_open, (int id), {
    const links = Module['udpLinks'] ||= new Map();
    const link = {waiting: []};
    links.set(id, link);
    const closed = () => {
        if (links.delete(id)) _hailstone_udp_closed(id);
    };
    // The gateway keeps the UDP socket under this name for a minute after a lost connection, so the server goes on
    // knowing the player. Meanwhile datagrams are lost or late, as on any bad network.
    const random = Array.from(crypto.getRandomValues(new Uint8Array(16)), b => b.toString(16).padStart(2, '0'));
    const name = 'hailstone-' + random.join("");
    let lostAt = null;
    const connect = () => {
        if (links.get(id) !== link) return;
        try {
            link.socket = new WebSocket(location.origin.replace('http', 'ws') + '/udp', name);
        } catch (error) {
            closed();
            return;
        }
        link.socket.binaryType = 'arraybuffer';
        link.socket.onopen = () => {
            link.opened = true;
            lostAt = null;
            for (const message of link.waiting) link.socket.send(message);
            link.waiting = [];
        };
        link.socket.onmessage = ({data}) => {
            if (links.get(id) !== link || !(data instanceof ArrayBuffer)) return;
            const to = _hailstone_udp_buffer(data.byteLength); // may grow the memory, so before HEAPU8 is looked at
            HEAPU8.set(new Uint8Array(data), to >>> 0);
            _hailstone_udp_received(id, data.byteLength);
        };
        link.socket.onclose = ({code}) => {
            lostAt ??= Date.now();
            // 1006: no goodbye. Any other code is the gateway's own refusal.
            if (!link.opened || code !== 1006 || Date.now() - lostAt > 60000) closed();
            else setTimeout(connect, 500);
        };
    };
    connect();
});
EM_JS(void, hailstone_udp_send, (int id, const std::byte* data, int size), {
    const link = Module['udpLinks']?.get(id);
    if (!link) return;
    const message = HEAPU8.slice(data >>> 0, (data >>> 0) + size); // send() refuses shared memory
    if (link.socket.readyState !== WebSocket.OPEN) {
        if (link.waiting.length < 256) link.waiting.push(message);
    } else if (link.socket.bufferedAmount < 1 << 20) { // a full send buffer loses datagrams, as UDP's does
        link.socket.send(message);
    }
});
EM_JS(void, hailstone_udp_close, (int id), {
    const link = Module['udpLinks']?.get(id);
    if (!link) return;
    Module['udpLinks'].delete(id);
    // What was sent before the close still goes, as on UDP (a session's last disconnect).
    if (link.socket.readyState === WebSocket.CONNECTING) {
        const flush = link.socket.onopen;
        link.socket.onopen = () => {
            flush();
            link.socket.close();
        };
    } else {
        link.socket.close();
    }
});

namespace hailstone::platform {
namespace {

using namespace std::chrono_literals;
using Message = std::vector<std::byte>;

constexpr std::byte kDatagram{1}, kLookup{2}, kAddresses{2};
constexpr std::size_t kMaxWaiting = 8192; // about what the 2 MiB receive buffer elsewhere holds
constexpr const char* kGone = "the connection to the gateway is closed";

struct Link {
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Message> messages;
    bool closed = false;

    bool wait(std::chrono::milliseconds timeout) {
        std::unique_lock lock(mutex);
        changed.wait_for(lock, timeout, [this] { return closed || !messages.empty(); });
        return !messages.empty();
    }
    std::optional<Message> next() {
        std::lock_guard lock(mutex);
        if (messages.empty()) return std::nullopt;
        Message m = std::move(messages.front());
        messages.pop_front();
        return m;
    }
    void close() {
        {
            std::lock_guard lock(mutex);
            closed = true;
        }
        changed.notify_all();
    }
    bool is_closed() {
        std::lock_guard lock(mutex);
        return closed;
    }
};

struct Links {
    std::mutex mutex;
    std::unordered_map<std::intptr_t, std::shared_ptr<Link>> by_id;
    emscripten::ProxyingQueue page;
};

Links& links() {
    static auto* all = new Links; // used by threads that outlive main
    return *all;
}

std::shared_ptr<Link> find_link(std::intptr_t id) {
    std::lock_guard lock(links().mutex);
    const auto it = links().by_id.find(id);
    return it == links().by_id.end() ? nullptr : it->second;
}

// Runs on the page's thread, in the order of the calls, without waiting for it.
void on_page(std::function<void()> work) { links().page.proxyAsync(emscripten_main_runtime_thread_id(), std::move(work)); }

std::intptr_t open_link() {
    static std::atomic<int> last{0};
    const int id = ++last;
    {
        std::lock_guard lock(links().mutex);
        links().by_id.emplace(id, std::make_shared<Link>());
    }
    on_page([id] { hailstone_udp_open(id); });
    return id;
}

void close_link(std::intptr_t id) {
    if (auto link = find_link(id)) link->close(); // ends a wait on another thread
    {
        std::lock_guard lock(links().mutex);
        links().by_id.erase(id);
    }
    on_page([id] { hailstone_udp_close(static_cast<int>(id)); });
}

void send_message(std::intptr_t id, Message message) {
    on_page([id, message = std::move(message)] {
        hailstone_udp_send(static_cast<int>(id), message.data(), static_cast<int>(message.size()));
    });
}

std::size_t address_size(Endpoint::Family family) { return family == Endpoint::Family::V4 ? 4 : 16; }

// A family byte and its address at `at`, which moves past them.
std::optional<Endpoint> read_address(std::span<const std::byte> m, std::size_t& at) {
    if (at >= m.size() || (m[at] != std::byte{4} && m[at] != std::byte{6})) return std::nullopt;
    Endpoint ep;
    ep.family = m[at] == std::byte{4} ? Endpoint::Family::V4 : Endpoint::Family::V6;
    const std::size_t size = address_size(ep.family);
    if (m.size() - at - 1 < size) return std::nullopt;
    for (std::size_t i = 0; i < size; ++i) ep.address[i] = std::to_integer<std::uint8_t>(m[at + 1 + i]);
    at += 1 + size;
    return ep;
}

std::vector<std::byte>& page_buffer() {
    static auto* buffer = new std::vector<std::byte>; // the page's thread alone uses it
    return *buffer;
}

} // namespace

// What the page calls (above), on its own thread.
extern "C" {
EMSCRIPTEN_KEEPALIVE std::byte* hailstone_udp_buffer(int size) {
    page_buffer().resize(static_cast<std::size_t>(std::max(size, 1)));
    return page_buffer().data();
}
EMSCRIPTEN_KEEPALIVE void hailstone_udp_received(int id, int size) {
    const auto link = find_link(id);
    if (!link) return;
    Message message(page_buffer().begin(), page_buffer().begin() + size);
    {
        std::lock_guard lock(link->mutex);
        if (link->messages.size() >= kMaxWaiting) return; // a full receive buffer loses the newest
        link->messages.push_back(std::move(message));
    }
    link->changed.notify_all();
}
EMSCRIPTEN_KEEPALIVE void hailstone_udp_closed(int id) {
    if (const auto link = find_link(id)) link->close();
}
}

std::vector<Endpoint> resolve(const std::string& host, std::uint16_t port, std::string& error) {
    if (auto numeric = numeric_endpoint(host, port)) return {*numeric};
    std::vector<Endpoint> out;
    const std::intptr_t id = open_link();
    const auto link = find_link(id);
    Message ask{kLookup};
    for (char c : host) ask.push_back(static_cast<std::byte>(c));
    send_message(id, std::move(ask));
    std::string why = "the gateway does not answer";
    if (link->wait(15s)) {
        const Message answer = *link->next();
        if (!answer.empty() && answer[0] == kAddresses) {
            std::size_t at = 1;
            while (auto ep = read_address(answer, at)) {
                ep->port = port;
                out.push_back(*ep);
            }
            why = "no usable address";
        } else if (answer.size() > 1) {
            why.clear();
            for (std::size_t i = 1; i < answer.size(); ++i) why += std::to_integer<char>(answer[i]);
        }
    }
    close_link(id);
    if (out.empty()) error = std::format("cannot resolve {}: {}", host, why);
    return out;
}

UdpSocket::~UdpSocket() { close(); }

UdpSocket::UdpSocket(UdpSocket&& other) noexcept
    : handle_(std::exchange(other.handle_, -1)), error_(std::move(other.error_)) {}

UdpSocket& UdpSocket::operator=(UdpSocket&& other) noexcept {
    if (this != &other) {
        close();
        handle_ = std::exchange(other.handle_, -1);
        error_ = std::move(other.error_);
    }
    return *this;
}

bool UdpSocket::is_open() const { return handle_ != -1; }

bool UdpSocket::inherited_by_children() const { return false; }

void UdpSocket::close() {
    if (is_open()) close_link(handle_);
    handle_ = -1;
}

// Returns before the gateway has answered: what is sent meanwhile waits for it on the page.
bool UdpSocket::open(Endpoint::Family, std::string& error, const Endpoint* bind_to) {
    close();
    error_.clear();
    if (bind_to) {
        error = "a browser cannot choose the local address";
        return false;
    }
    handle_ = open_link();
    return true;
}

std::optional<Endpoint> UdpSocket::local_endpoint() const { return std::nullopt; } // the gateway's, not known here

bool UdpSocket::send_to(const Endpoint& to, std::span<const std::byte> data) {
    if (!is_open()) return false;
    error_.clear();
    const auto link = find_link(handle_);
    if (!link || link->is_closed()) {
        error_ = kGone;
        return false;
    }
    Message m;
    m.reserve(data.size() + 20);
    m.push_back(kDatagram);
    m.push_back(to.family == Endpoint::Family::V4 ? std::byte{4} : std::byte{6});
    for (std::size_t i = 0; i < address_size(to.family); ++i) m.push_back(static_cast<std::byte>(to.address[i]));
    m.push_back(static_cast<std::byte>(to.port >> 8));
    m.push_back(static_cast<std::byte>(to.port & 0xFF));
    m.insert(m.end(), data.begin(), data.end());
    send_message(handle_, std::move(m));
    return true;
}

std::optional<std::size_t> UdpSocket::recv_from(std::span<std::byte> buffer, Endpoint& from) {
    if (!is_open()) return std::nullopt;
    error_.clear();
    const auto link = find_link(handle_);
    for (int skipped = 0; link && skipped < kMaxSkippedPerRecv; ++skipped) {
        const auto m = link->next();
        if (!m) break;
        std::size_t at = 1;
        if (m->empty() || (*m)[0] != kDatagram) continue;
        auto ep = read_address(*m, at);
        if (!ep || m->size() - at < 2 || m->size() - at - 2 > buffer.size()) continue;
        ep->port = static_cast<std::uint16_t>((std::to_integer<unsigned>((*m)[at]) << 8) |
                                              std::to_integer<unsigned>((*m)[at + 1]));
        from = *ep;
        std::copy(m->begin() + static_cast<std::ptrdiff_t>(at + 2), m->end(), buffer.begin());
        return m->size() - at - 2;
    }
    if (!link || link->is_closed()) error_ = kGone;
    return std::nullopt;
}

bool UdpSocket::wait_readable(std::chrono::milliseconds timeout) const { return wait_socket_readable(handle_, timeout); }

bool wait_socket_readable(std::intptr_t handle, std::chrono::milliseconds timeout) {
    const auto link = find_link(handle);
    return link && link->wait(timeout);
}

} // namespace hailstone::platform
