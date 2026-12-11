// platform/websocket.h on the loopback, against the in-process server of tests/ws_test_server.h (plain ws://; TLS is
// not tested here, as there are no certificates in the tests): the upgrade request, binary data both ways in small
// and large messages, pings answered (idle and in the middle of large transfers both ways), the peer's close and
// drop, a refused upgrade, a text message, closing while connecting, the handshake timeout, messages sent while
// connecting, and both buffers' limits. Every case that connects needs the system's WebSocket support (on Linux and
// macOS a libcurl 8.14.0 or later with ws; on Windows WinHTTP, unless the build switched it off); without it the case
// checks nothing and says so in a MESSAGE. Under Wine, whose WinHTTP answers a ping wrongly (docs/ci.md), the cases
// with a ping that carries a payload check less or nothing, and say so.
#include <doctest/doctest.h>

#include <chrono>
#include <cstddef>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN // without rpcndr.h, whose `small` macro would break the cases below
#endif
#include <windows.h>
#endif

#include "platform/websocket.h"
#include "ws_test_server.h"

using namespace hailstone::platform;

namespace {

// Running as a Windows program under Wine (its ntdll exports wine_get_version); the test's only OS call.
bool under_wine() {
#ifdef _WIN32
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    return ntdll && GetProcAddress(ntdll, "wine_get_version") != nullptr;
#else
    return false;
#endif
}

// Wine's WinHTTP answers a ping with an empty pong and then reads the ping's payload as the next frame's header,
// which breaks the connection (dlls/winhttp/socket.c, socket_send_pong and handle_control_frame, Wine 11.23). A
// case that needs a ping with a payload answered checks nothing there.
bool wine_breaks_payload_pings() {
    if (!under_wine()) return false;
    MESSAGE("under Wine, nothing checked: its WinHTTP breaks the connection on a ping with a payload (docs/ci.md)");
    return true;
}

// Polls `ready` for up to 30 seconds; this only bounds a broken run.
template <typename F> bool eventually(F&& ready) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (std::chrono::steady_clock::now() < until) {
        if (ready()) return true;
        std::this_thread::yield();
    }
    return ready();
}

bool unsupported() {
    std::string why;
    if (websocket_available(&why)) return false;
    MESSAGE("no WebSocket support on this system, nothing checked: " << why);
    return true;
}

WebSocketOptions test_options() {
    WebSocketOptions o;
    o.user_agent = "hailstone-test";
    return o;
}

std::span<const std::byte> as_bytes(const std::string& s) {
    return {reinterpret_cast<const std::byte*>(s.data()), s.size()};
}

std::vector<std::byte> pattern(std::size_t n, unsigned seed) {
    std::vector<std::byte> v(n);
    for (std::size_t i = 0; i < n; ++i) v[i] = static_cast<std::byte>((i * 31u + seed) & 0xff);
    return v;
}

// A connection to the server, upgraded and open.
std::unique_ptr<WebSocket> connect(ws_test::Server& server, const WebSocketOptions& options = test_options(),
                                   const std::string& path = "/socket") {
    std::string error;
    auto ws = WebSocket::open(server.url(path), options, error);
    REQUIRE_MESSAGE(ws, error);
    REQUIRE(eventually([&] {
        server.pump();
        return ws->state() == WebSocket::State::Open;
    }));
    REQUIRE(server.upgraded());
    return ws;
}

// Everything the connection gives until `n` bytes came (the server pumped meanwhile).
std::vector<std::byte> receive(WebSocket& ws, ws_test::Server& server, std::size_t n) {
    std::vector<std::byte> got, buf(50000);
    eventually([&] {
        server.pump();
        const auto r = ws.recv(buf);
        if (r) got.insert(got.end(), buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(*r));
        return got.size() >= n || !r;
    });
    return got;
}

} // namespace

TEST_CASE("websocket: only ws and wss addresses with a host are taken") {
    auto u = parse_websocket_url("wss://service.example.net/play?room=1");
    REQUIRE(u);
    CHECK(u->secure);
    CHECK(u->host == "service.example.net");
    CHECK(u->port == 443);
    CHECK(u->path == "/play?room=1");
    u = parse_websocket_url("WS://127.0.0.1:8080");
    REQUIRE(u);
    CHECK_FALSE(u->secure);
    CHECK(u->port == 8080);
    CHECK(u->path == "/");
    u = parse_websocket_url("ws://[::1]:9000?x");
    REQUIRE(u);
    CHECK(u->host == "::1");
    CHECK(u->port == 9000);
    CHECK(u->path == "/?x");
    for (const char* bad : {"", "http://example.net/", "ws://", "ws:///path", "ws://user:pw@example.net/",
                            "ws://example.net:0/", "ws://example.net:65536/", "ws://example.net:/",
                            "ws://example.net:80x/", "ws://exa mple.net/", "ws://example.net/#frag",
                            "ws://[::1/", "ws://[::1]x/", "ws://a:b:c/", "ws://ex\x01ample.net/"})
        CHECK_MESSAGE(!parse_websocket_url(bad), bad);
    CHECK_FALSE(parse_websocket_url("ws://example.net/" + std::string(WebSocket::kMaxUrl, 'a')));
    std::string error;
    CHECK_FALSE(WebSocket::open("http://example.net/", test_options(), error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("websocket: the test server's accept key is RFC 6455's") {
    // libcurl does not check Sec-WebSocket-Accept, so the tests' connections do not prove the server's key; the
    // RFC's own example does (RFC 6455 1.3).
    CHECK(ws_test::accept_key("dGhlIHNhbXBsZSBub25jZQ==") == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
}

TEST_CASE("websocket: websocket_available answers and gives a reason when it cannot") {
    std::string why = "unchanged";
    const bool available = websocket_available(&why);
    if (available) CHECK(why.empty());
    else CHECK_FALSE(why.empty());
    CHECK(websocket_available() == available);
}

TEST_CASE("websocket: the upgrade request carries no Origin, cookie or subprotocol, and data goes both ways") {
    if (unsupported()) return;
    ws_test::Server server;
    std::string error;
    REQUIRE(server.listen(error));
    auto ws = connect(server, test_options(), "/socket?room=7");
    CHECK(server.request_line == "GET /socket?room=7 HTTP/1.1");
    CHECK_FALSE(server.header("origin"));
    CHECK_FALSE(server.header("cookie"));
    CHECK_FALSE(server.header("sec-websocket-protocol"));
    CHECK(server.header("user-agent") == "hailstone-test");
    CHECK(server.header("sec-websocket-version") == "13");

    CHECK(ws->send(as_bytes("hello")));
    REQUIRE(eventually([&] {
        server.pump();
        return server.binary.size() >= 5;
    }));
    CHECK(std::string(reinterpret_cast<const char*>(server.binary.data()), server.binary.size()) == "hello");
    CHECK(server.binary_messages == 1);

    server.send_binary("wor");
    // Under Wine an empty ping, the one its WinHTTP answers without breaking the stream (wine_breaks_payload_pings).
    if (under_wine()) MESSAGE("under Wine the ping between the messages carries no payload");
    server.send_ping(under_wine() ? "" : "are you there");
    server.send_binary("ld");
    const auto got = receive(*ws, server, 5);
    CHECK(std::string(reinterpret_cast<const char*>(got.data()), got.size()) == "world");
    CHECK(ws->state() == WebSocket::State::Open);
}

TEST_CASE("websocket: a large transfer in small and large messages arrives whole and in order") {
    if (unsupported()) return;
    ws_test::Server server;
    std::string error;
    REQUIRE(server.listen(error));
    auto ws = connect(server);

    // Client to server: one 2 MiB message, then 2000 small ones.
    const auto big = pattern(std::size_t{2} << 20, 1);
    REQUIRE(ws->send(big));
    std::vector<std::byte> expected = big;
    for (unsigned i = 0; i < 2000; ++i) {
        const auto small = pattern(37, i);
        REQUIRE(ws->send(small));
        expected.insert(expected.end(), small.begin(), small.end());
    }
    REQUIRE(eventually([&] {
        server.pump();
        return server.binary.size() >= expected.size();
    }));
    CHECK(server.binary == expected);
    CHECK(server.binary_messages == 2001);

    // Server to client: a 3 MiB message in 64 KiB fragments, then 2000 small messages.
    const auto large = pattern(std::size_t{3} << 20, 7);
    server.send_binary(large, 64 * 1024);
    expected = large;
    for (unsigned i = 0; i < 2000; ++i) {
        const auto small = pattern(41, i + 3);
        server.send_binary(small);
        expected.insert(expected.end(), small.begin(), small.end());
    }
    const auto got = receive(*ws, server, expected.size());
    CHECK(got == expected);
}

TEST_CASE("websocket: the peer's close ends the connection after what came before it, with its code") {
    if (unsupported()) return;
    ws_test::Server server;
    std::string error;
    REQUIRE(server.listen(error));
    auto ws = connect(server);
    server.send_binary("last");
    server.send_close(4001, "game over");
    std::vector<std::byte> got, buf(64);
    REQUIRE(eventually([&] {
        server.pump();
        const auto r = ws->recv(buf);
        if (r) got.insert(got.end(), buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(*r));
        return !r;
    }));
    CHECK(std::string(reinterpret_cast<const char*>(got.data()), got.size()) == "last");
    CHECK(ws->state() == WebSocket::State::Closed);
    CHECK(ws->error() == "the server closed the connection (code 4001): game over");
    CHECK_FALSE(ws->send(as_bytes("x")));
    // The close was answered with the same code.
    REQUIRE(eventually([&] {
        server.pump();
        return server.close_code != -1 || server.closed();
    }));
    CHECK(server.close_code == 4001);
}

TEST_CASE("websocket: a dropped connection closes with a reason") {
    if (unsupported()) return;
    ws_test::Server server;
    std::string error;
    REQUIRE(server.listen(error));
    auto ws = connect(server);
    server.drop();
    REQUIRE(eventually([&] { return ws->state() == WebSocket::State::Closed; }));
    CHECK_FALSE(ws->error().empty());
    std::vector<std::byte> buf(16);
    CHECK_FALSE(ws->recv(buf));
    CHECK_FALSE(ws->send(as_bytes("x")));
}

TEST_CASE("websocket: a refused upgrade says the HTTP status") {
    if (unsupported()) return;
    ws_test::Server server;
    std::string error;
    REQUIRE(server.listen(error));
    server.refuse_with = 403;
    auto ws = WebSocket::open(server.url(), test_options(), error);
    REQUIRE(ws);
    REQUIRE(eventually([&] {
        server.pump();
        return ws->state() == WebSocket::State::Closed;
    }));
    CHECK(ws->error() == "the server refused the WebSocket upgrade (HTTP 403)");
}

TEST_CASE("websocket: a text message closes the connection, unsupported") {
    if (unsupported()) return;
    ws_test::Server server;
    std::string error;
    REQUIRE(server.listen(error));
    auto ws = connect(server);
    server.send_text("{\"hello\":1}");
    REQUIRE(eventually([&] {
        server.pump();
        return ws->state() == WebSocket::State::Closed;
    }));
    CHECK(ws->error().find("text message") != std::string::npos);
    std::vector<std::byte> buf(64);
    CHECK_FALSE(ws->recv(buf)); // nothing of it was delivered
    REQUIRE(eventually([&] {
        server.pump();
        return server.close_code != -1 || server.closed();
    }));
    CHECK(server.close_code == 1003);
}

TEST_CASE("websocket: closing while connecting or while open does not wait, and the thread ends") {
    if (unsupported()) return;
    ws_test::Server server;
    std::string error;
    REQUIRE(server.listen(error));
    server.hold_answer = true;
    WebSocketOptions options = test_options();
#ifdef _WIN32
    // WinHTTP: nothing ends the synchronous wait for the upgrade's answer from another thread, so the close takes
    // effect at the handshake timeout (docs/plugins.md); a short one, and the wait below past it.
    options.handshake_timeout = std::chrono::seconds(2);
    const auto wait = options.handshake_timeout + std::chrono::seconds(5);
#else
    // Well inside the 20 s handshake timeout: the close ends the connect.
    const auto wait = std::chrono::seconds(5);
#endif
    {
        auto ws = WebSocket::open(server.url(), options, error);
        REQUIRE(ws);
        REQUIRE(eventually([&] {
            server.pump();
            return server.request_read();
        }));
        CHECK(ws->state() == WebSocket::State::Connecting);
        const auto closed_at = std::chrono::steady_clock::now();
        ws.reset(); // only sets a flag and wakes the worker
        CHECK(std::chrono::steady_clock::now() - closed_at < std::chrono::seconds(1));
    }
    CHECK(websocket_wait_stopped(wait));

    ws_test::Server open_server;
    REQUIRE(open_server.listen(error));
    auto ws = connect(open_server);
    ws.reset();
    REQUIRE(eventually([&] {
        open_server.pump();
        return open_server.close_code != -1;
    }));
    CHECK(open_server.close_code == 1000);
    CHECK(websocket_wait_stopped(std::chrono::seconds(5)));
}

TEST_CASE("websocket: an unread receive queue stays bounded and resumes without losing bytes") {
    if (unsupported()) return;
    ws_test::Server server;
    std::string error;
    REQUIRE(server.listen(error));
    WebSocketOptions options = test_options();
    options.recv_buffer_max = 256 * 1024;
    auto ws = connect(server, options);
    // Queue much more than the application can receive before its caller starts draining it.
    const auto data = pattern(std::size_t{32} << 20, 5);
    for (std::size_t at = 0; at < data.size(); at += 64 * 1024)
        server.send_binary(std::span<const std::byte>(data).subspan(at, 64 * 1024));
    REQUIRE(eventually([&] {
        server.pump();
        return ws->received_waiting_for_test() == options.recv_buffer_max;
    }));
    for (int i = 0; i < 200; ++i) {
        server.pump();
        std::this_thread::yield();
    }
    // The transport may accept all of the peer's bytes while the application queue is full.
    CHECK(ws->received_waiting_for_test() == options.recv_buffer_max);
    std::size_t most = 0;
    std::vector<std::byte> got, buf(100000);
    REQUIRE(eventually([&] {
        server.pump();
        most = std::max(most, ws->received_waiting_for_test());
        const auto r = ws->recv(buf);
        REQUIRE(r);
        got.insert(got.end(), buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(*r));
        return got.size() >= data.size();
    }));
    CHECK(got == data);
    CHECK(most <= options.recv_buffer_max);
}

TEST_CASE("websocket: a peer that stops reading closes the connection once too much waits to be sent") {
    if (unsupported()) return;
    ws_test::Server server;
    std::string error;
    REQUIRE(server.listen(error));
    WebSocketOptions options = test_options();
    options.send_buffer_max = std::size_t{1} << 20;
    auto ws = connect(server, options);
    server.reading = false;
    const auto chunk = pattern(64 * 1024, 9);
    std::size_t accepted = 0;
    REQUIRE(eventually([&] {
        if (!ws->send(chunk)) return true;
        accepted += chunk.size();
        return false;
    }));
    CHECK(accepted >= options.send_buffer_max - chunk.size());
    CHECK(ws->state() == WebSocket::State::Closed);
    CHECK(ws->error().find("stopped reading") != std::string::npos);
    CHECK_FALSE(ws->send(as_bytes("x")));
    // A single message larger than the limit is refused too.
    ws_test::Server second;
    REQUIRE(second.listen(error));
    auto ws2 = connect(second, options);
    CHECK_FALSE(ws2->send(pattern(options.send_buffer_max + 1, 2)));
    CHECK(ws2->state() == WebSocket::State::Closed);
}

TEST_CASE("websocket: a ping on an idle connection is answered with its payload") {
    if (unsupported()) return;
    ws_test::Server server;
    std::string error;
    REQUIRE(server.listen(error));
    auto ws = connect(server);
    if (under_wine()) {
        // Only the empty ping, which Wine's WinHTTP answers without breaking the stream (wine_breaks_payload_pings).
        MESSAGE("under Wine only an empty ping is checked: its WinHTTP breaks the connection on one with a payload");
        server.send_ping("");
        REQUIRE(eventually([&] {
            server.pump();
            return server.pongs.size() == 1;
        }));
        CHECK(server.pongs[0].empty());
        CHECK(ws->state() == WebSocket::State::Open);
        return;
    }
    // Nothing else moves: no data from either side that could carry the pong out with it.
    server.send_ping("keepalive 1");
    REQUIRE(eventually([&] {
        server.pump();
        return server.has_pong("keepalive 1");
    }));
    server.send_ping("");
    REQUIRE(eventually([&] {
        server.pump();
        return server.pongs.size() == 2;
    }));
    CHECK(server.pongs[1].empty());
    CHECK(server.binary.empty());
    CHECK(ws->state() == WebSocket::State::Open);
}

TEST_CASE("websocket: a ping during a large upload is answered, and the upload arrives whole") {
    if (unsupported() || wine_breaks_payload_pings()) return;
    ws_test::Server server;
    std::string error;
    REQUIRE(server.listen(error));
    auto ws = connect(server);
    // The server stops reading, so the client is left in the middle of its message (8 MiB is more than the loopback's
    // buffers hold); the ping reaches it there. A pong cut into the message would break the server's frame parsing.
    server.reading = false;
    const auto data = pattern(std::size_t{8} << 20, 11);
    REQUIRE(ws->send(data));
    // Time for the worker to start the message and fill the system's buffers (nothing outside can tell how far it
    // got; the message cannot be done, as nobody reads it).
    for (int i = 0; i < 1000; ++i) {
        server.pump();
        std::this_thread::yield();
    }
    // On a system whose loopback buffers hold the whole 8 MiB the message is already handed over; the case then
    // still checks the pong and the data, but not the "in the middle" part.
    if (ws->send_waiting_for_test() == 0) MESSAGE("the system took the whole upload at once: the ping did not land mid-message");
    server.send_ping("mid-upload");
    for (int i = 0; i < 100; ++i) {
        server.pump(); // sends the ping; reads nothing
        std::this_thread::yield();
    }
    server.reading = true;
    const bool delivered = eventually([&] {
        server.pump();
        return server.binary.size() >= data.size() && server.has_pong("mid-upload");
    });
    const auto socket_error = ws->error();
    CAPTURE(server.binary.size());
    CAPTURE(data.size());
    CAPTURE(server.binary_messages);
    CAPTURE(server.pongs.size());
    CAPTURE(server.has_pong("mid-upload"));
    CAPTURE(ws->send_waiting_for_test());
    CAPTURE(static_cast<int>(ws->state()));
    CAPTURE(socket_error);
    REQUIRE(delivered);
    CHECK(server.binary == data);
    CHECK(server.binary_messages == 1);
    CHECK(ws->state() == WebSocket::State::Open);
}

TEST_CASE("websocket: a ping between the fragments of a large download is answered, and the data arrives whole") {
    if (unsupported() || wine_breaks_payload_pings()) return;
    ws_test::Server server;
    std::string error;
    REQUIRE(server.listen(error));
    WebSocketOptions options = test_options();
    options.recv_buffer_max = 256 * 1024; // the download also runs into the receive limit on the way
    auto ws = connect(server, options);
    const auto data = pattern(std::size_t{6} << 20, 13);
    server.send_binary(data, 64 * 1024, "mid-download");
    const auto got = receive(*ws, server, data.size());
    CHECK(got == data);
    REQUIRE(eventually([&] {
        server.pump();
        return server.has_pong("mid-download");
    }));
    CHECK(ws->state() == WebSocket::State::Open);
}

TEST_CASE("websocket: a close that comes while the receive buffer is nearly full keeps its code") {
    if (unsupported()) return;
    ws_test::Server server;
    std::string error;
    REQUIRE(server.listen(error));
    WebSocketOptions options = test_options();
    options.recv_buffer_max = 1000;
    auto ws = connect(server, options);
    server.send_binary(std::span<const std::byte>(pattern(999, 3))); // room for one byte more
    server.send_close(4002, "almost full");
    REQUIRE(eventually([&] {
        server.pump();
        return ws->state() == WebSocket::State::Closed;
    }));
    CHECK(ws->error() == "the server closed the connection (code 4002): almost full");
    CHECK(ws->received_waiting_for_test() == 999);
}

TEST_CASE("websocket: an upgrade that is never answered ends at the handshake timeout") {
    if (unsupported()) return;
    ws_test::Server server;
    std::string error;
    REQUIRE(server.listen(error));
    server.hold_answer = true;
    WebSocketOptions options = test_options();
    options.handshake_timeout = std::chrono::milliseconds(1000); // a starved worker still gets its request out
    auto ws = WebSocket::open(server.url(), options, error);
    REQUIRE(ws);
    REQUIRE(eventually([&] {
        server.pump();
        return ws->state() == WebSocket::State::Closed;
    }));
    // The worker's own deadline ("did not finish within"), or libcurl's timeout where it covers the phase and fires
    // first; never another failure.
    const std::string why = ws->error();
    CHECK_MESSAGE((why.find("within") != std::string::npos || why.find("timed out") != std::string::npos), why);
    if (!server.request_read()) MESSAGE("the worker did not get its request out before the deadline (a loaded machine)");
}

TEST_CASE("websocket: messages sent while connecting go out after the upgrade, an empty one too") {
    if (unsupported()) return;
    ws_test::Server server;
    std::string error;
    REQUIRE(server.listen(error));
    server.hold_answer = true;
    auto ws = WebSocket::open(server.url(), test_options(), error);
    REQUIRE(ws);
    REQUIRE(eventually([&] {
        server.pump();
        return server.request_read();
    }));
    const auto first = pattern(600, 1);
    CHECK(ws->send(first));
    CHECK(ws->send({})); // an empty message
    CHECK(ws->send(as_bytes("end")));
    CHECK(ws->state() == WebSocket::State::Connecting);
    server.hold_answer = false;
    REQUIRE(eventually([&] {
        server.pump();
        return server.binary_messages == 3;
    }));
    std::vector<std::byte> expected = first;
    for (const char c : std::string("end")) expected.push_back(static_cast<std::byte>(c));
    CHECK(server.binary == expected);
    CHECK(ws->state() == WebSocket::State::Open);
}

TEST_CASE("websocket: a send that overflows while connecting closes the connection for good") {
    if (unsupported()) return;
    REQUIRE(websocket_wait_stopped(std::chrono::seconds(5))); // no other test's worker left to count
    ws_test::Server server;
    std::string error;
    REQUIRE(server.listen(error));
    server.hold_answer = true;
    WebSocketOptions options = test_options();
    options.send_buffer_max = 1000;
    auto ws = WebSocket::open(server.url(), options, error);
    REQUIRE(ws);
    REQUIRE(eventually([&] {
        server.pump();
        return server.request_read();
    }));
    CHECK(ws->send(pattern(600, 1)));
    CHECK_FALSE(ws->send(pattern(600, 2)));
    CHECK(ws->state() == WebSocket::State::Closed);
    const std::string why = ws->error();
    CHECK(why.find("stopped reading") != std::string::npos);
    // The server answers now: the connection must not come back open.
    server.hold_answer = false;
    REQUIRE(eventually([&] {
        server.pump();
        return websocket_workers() == 0;
    }));
    CHECK(ws->state() == WebSocket::State::Closed);
    CHECK(ws->error() == why);
    CHECK_FALSE(ws->send(as_bytes("x")));
}

TEST_CASE("websocket: the peer closing just as the client closes: the worker ends, and a close it sent has a valid code") {
    if (unsupported()) return;
    ws_test::Server server;
    std::string error;
    REQUIRE(server.listen(error));
    auto ws = connect(server);
    server.send_close(1001, "going away");
    server.pump();
    ws.reset();
    CHECK(websocket_wait_stopped(std::chrono::seconds(5)));
    REQUIRE(eventually([&] {
        server.pump();
        return server.close_code != -1 || server.closed();
    }));
    // What this proves: neither side hangs, and the worker ends. Which close went first is a race: the client's own
    // (1000), its echo of the server's (1001), or none when the client had already dropped the connection, as it may
    // once its close is sent; only a close frame that did arrive is checked.
    if (server.close_code != -1) CHECK((server.close_code == 1000 || server.close_code == 1001));
}

TEST_CASE("websocket: closing while a send is stuck on a peer that stopped reading: the worker ends") {
    if (unsupported()) return;
    ws_test::Server server;
    std::string error;
    REQUIRE(server.listen(error));
    auto ws = connect(server);
    // As in the upload case: the server stops reading, so the worker is left inside its send of the message.
    server.reading = false;
    REQUIRE(ws->send(pattern(std::size_t{8} << 20, 17)));
    for (int i = 0; i < 1000; ++i) {
        server.pump();
        std::this_thread::yield();
    }
    // Nothing waiting means the system took the whole message and no send was stuck. Anything waiting cannot tell a
    // stuck send from a worker that has not started the message yet (the count covers both).
    if (ws->send_waiting_for_test() == 0) MESSAGE("the system took the whole message at once: no send was stuck");
    ws.reset();
    // libcurl drops the part-sent message at once; WinHTTP's sender gets a second, then the handle is cancelled.
    const bool stopped = websocket_wait_stopped(std::chrono::seconds(5));
    if (!under_wine()) {
        CHECK(stopped);
        return;
    }
    // Wine's WinHTTP does not end a synchronous call when the handle is closed (as http_get_test's stalled case).
    // There the server drops the connection: unread data makes that a reset, which fails the stuck send, so no
    // worker is left for a later case that counts them.
    WARN(stopped);
    server.drop();
    CHECK(websocket_wait_stopped(std::chrono::seconds(10)));
}

TEST_CASE("websocket: a burst of control frames followed by data does not leave the data waiting for the idle poll") {
    if (unsupported()) return;
    ws_test::Server server;
    std::string error;
    REQUIRE(server.listen(error));
    auto ws = connect(server);
    // 64 unsolicited pongs (four times the 16 control frames one read pass takes) and a data message, written at once:
    // libcurl takes them off the socket in one read, so after a pass ends on its bound nothing makes the socket
    // readable again. A worker that then waited in poll() would sleep its idle interval (1 s) per pass, 4 s here.
    for (int i = 0; i < 64; ++i) server.send_pong("hb");
    server.send_binary("after");
    const auto start = std::chrono::steady_clock::now();
    const auto got = receive(*ws, server, 5);
    const auto took = std::chrono::steady_clock::now() - start;
    CHECK(std::string(reinterpret_cast<const char*>(got.data()), got.size()) == "after");
    // Half the 4 s the old behaviour takes, and far above what a working pass needs (milliseconds): a wide margin.
    CHECK_MESSAGE(took < std::chrono::seconds(2), std::chrono::duration<double>(took).count() << " s");
}
