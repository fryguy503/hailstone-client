#pragma once

// WebSocket connections (RFC 6455), ws:// and wss://, for the plugins' own services (the plugin SDK's ws_*
// functions). The system's own HTTP and TLS, as http_get.h. Linux and macOS: the system's libcurl, loaded at run
// time, from 8.14.0 on and built with WebSocket support (`ws` and `wss` in its protocols); without it there are no
// connections (websocket_available() says why). Windows: WinHTTP's WebSocket calls, tested under Wine but not yet run
// on Windows itself (HAILSTONE_WINHTTP_WEBSOCKET switches them off, websocket.cpp). Certificates and host names are
// always checked for wss://, with the system's certificates. Pings are answered by the worker (libcurl), between the
// caller's messages, or by WinHTTP itself.
//
// Nothing here waits for the network: each connection has a worker thread of its own, and every call only takes a
// lock and moves bytes between the caller and that thread's queues (websocket.cpp says why). One exception: the
// first open() of a session loads the system's libcurl (once, unless a download already did).

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace hailstone::platform {

struct WebSocketUrl {
    bool secure = false;     // wss://
    std::string host;        // without the brackets of an IPv6 address
    std::uint16_t port = 0;  // 80 or 443 when the address has none
    std::string path;        // from the first '/' on, with the query; "/" when the address has none
};

// A ws:// or wss:// address with a host, an optional port (1 to 65535) and an optional path and query; nullopt for
// any other: another scheme, a user name or password in it, a fragment ('#'), a space or control character, or
// longer than kMaxUrl.
std::optional<WebSocketUrl> parse_websocket_url(std::string_view url);

struct WebSocketOptions {
    std::string user_agent;
    // TCP connect (with the name's lookup), and the whole of lookup, connect, TLS and the upgrade, enforced by the
    // worker itself (WinHTTP: each phase).
    std::chrono::milliseconds connect_timeout{10000};
    std::chrono::milliseconds handshake_timeout{20000};
    // What send() keeps that the system has not taken yet; past it the connection closes ("the peer stopped reading").
    std::size_t send_buffer_max = std::size_t{16} << 20;
    // What arrived that recv() has not taken; at it the worker stops reading from the system until recv() makes room,
    // so a peer that sends faster than the caller takes is held back by TCP itself.
    std::size_t recv_buffer_max = std::size_t{4} << 20;
};

class WebSocket {
public:
    enum class State : std::uint8_t { Connecting, Open, Closed };

    static constexpr std::size_t kMaxUrl = 2048;

    // Starts connecting without waiting. Null, with `error` set, for an address parse_websocket_url refuses or a
    // system without WebSocket support (websocket_available).
    static std::unique_ptr<WebSocket> open(std::string_view url, const WebSocketOptions& options,
                                           std::string& error);

    // Closes without waiting: a clean close is sent if the connection is open, and the worker ends on its own: at
    // once, also while it connects (lookup, TLS, upgrade), except during a name lookup with a libcurl built with a
    // blocking resolver, and on Windows: there a close while connecting takes effect when the blocking call it lands
    // in times out (the handshake's timeouts, docs/plugins.md), and a send in progress gets a second to finish.
    ~WebSocket();
    WebSocket(const WebSocket&) = delete;
    WebSocket& operator=(const WebSocket&) = delete;

    State state() const;
    // Queues `data` as one binary message (empty: an empty message): true, or false once closed. Messages sent while
    // connecting wait for the upgrade. False also when it would take what waits past send_buffer_max; the connection
    // is then closed for good and error() says so.
    bool send(std::span<const std::byte> data);
    // The next bytes of the binary messages that arrived, as one stream (message boundaries are not kept): the count,
    // 0 for nothing yet, nullopt once closed with nothing left.
    std::optional<std::size_t> recv(std::span<std::byte> out);
    // Why it closed: the HTTP status of a refused upgrade, a TLS or certificate failure, the peer's close code, ...
    std::string error() const;

    // Tests: the bytes that arrived and wait for recv(), and those that wait to be sent.
    std::size_t received_waiting_for_test() const;
    std::size_t send_waiting_for_test() const;

    struct Shared;

private:
    explicit WebSocket(std::shared_ptr<Shared> shared) : shared_(std::move(shared)) {}
    std::shared_ptr<Shared> shared_;
};

// Whether this system can open WebSocket connections at all (Linux/macOS: a libcurl new enough, with ws and wss),
// and why not.
bool websocket_available(std::string* why = nullptr);

// The workers still running (closed connections whose thread has not ended yet included).
std::size_t websocket_workers();
// Waits up to `max_wait` for every worker to end; true when none runs. For the client's exit, after every connection
// was closed, so no worker is inside the system's TLS library while the process tears it down. Bounded: a worker
// stuck in a system call is left behind rather than holding up the exit.
bool websocket_wait_stopped(std::chrono::milliseconds max_wait);

} // namespace hailstone::platform
