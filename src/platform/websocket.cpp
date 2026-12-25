#include "platform/websocket.h"
#include "platform/thread_name.h"

// How nothing waits: each connection has one worker thread (three on Windows), which alone makes the system's calls
// for it: the connect, TLS and the upgrade, which block for seconds, and then every send and receive. The caller's
// side (the game's thread) only queues messages and takes bytes, under Shared::mutex, and wakes the worker. The
// libraries' own non-blocking modes would do the TLS work on the game's thread and still need a thread for WinHTTP's
// synchronous calls; a thread per connection keeps both back ends alike and the caller's calls short. A plugin has
// at most a few connections (HAILSTONE_WS_MAX).
//
// Thread safety: Shared is the only state both sides touch, always under its mutex, and no library call is made
// while holding it. The worker owns its library handles alone. The WebSocket object and the worker each hold a
// shared_ptr to Shared, so closing (~WebSocket) only sets `stop` and wakes the worker, which closes cleanly and ends
// on its own: closing never waits for the network. The libcurl worker drives its handshake itself (handshake():
// libcurl's non-blocking multi interface, on the worker's thread), so a close or the deadline ends it at once; the
// WinHTTP worker sees a close while connecting only between its blocking calls, which end at their timeouts (nothing
// documented ends a synchronous WinHttpSendRequest or WinHttpReceiveResponse from another thread; WinHTTP's
// asynchronous mode would, docs/todo.md). The worker is detached; websocket_wait_stopped lets the client's exit wait a
// bounded time for the last ones.

#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include "platform/curl_dl.h"
#endif

namespace hailstone::platform {

namespace {

// The running workers, for websocket_wait_stopped. Never destroyed: a worker left behind at exit still counts down.
struct Workers {
    std::mutex mutex;
    std::condition_variable cv;
    std::size_t count = 0;
};

Workers& workers() {
    static auto* w = new Workers;
    return *w;
}

// One running worker, counted from before its thread starts (so a wait right after open() sees it) until the thread
// lets go of it as its last act.
class WorkerToken {
public:
    WorkerToken() {
        std::lock_guard l(workers().mutex);
        ++workers().count;
    }
    WorkerToken(WorkerToken&& o) noexcept : live_(std::exchange(o.live_, false)) {}
    WorkerToken& operator=(WorkerToken&&) = delete;
    WorkerToken(const WorkerToken&) = delete;
    ~WorkerToken() {
        if (!live_) return;
        Workers& w = workers();
        std::lock_guard l(w.mutex);
        --w.count;
        w.cv.notify_all();
    }

private:
    bool live_ = true;
};

bool starts_with_nocase(std::string_view s, std::string_view prefix) {
    if (s.size() < prefix.size()) return false;
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c != prefix[i]) return false;
    }
    return true;
}

bool is_alnum(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }
bool is_hex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

std::string refused_upgrade(long status) {
    return "the server refused the WebSocket upgrade (HTTP " + std::to_string(status) + ")";
}

std::string peer_closed(unsigned code, std::string_view reason) {
    std::string s = "the server closed the connection (code " + std::to_string(code) + ")";
    if (!reason.empty()) s += ": " + std::string(reason);
    return s;
}

constexpr std::string_view kTextRefused = "the server sent a text message; only binary messages are taken";
constexpr std::string_view kSendFull = "the peer stopped reading (too much waiting to be sent)";

} // namespace

std::optional<WebSocketUrl> parse_websocket_url(std::string_view url) {
    if (url.empty() || url.size() > WebSocket::kMaxUrl) return std::nullopt;
    for (const char ch : url) {
        const auto u = static_cast<unsigned char>(ch);
        if (u <= 0x20 || u >= 0x7f || ch == '#') return std::nullopt;
    }
    WebSocketUrl r;
    std::string_view rest;
    if (starts_with_nocase(url, "wss://")) {
        r.secure = true;
        rest = url.substr(6);
    } else if (starts_with_nocase(url, "ws://")) {
        rest = url.substr(5);
    } else {
        return std::nullopt;
    }
    const std::size_t end = rest.find_first_of("/?");
    const std::string_view authority = rest.substr(0, end);
    if (end == std::string_view::npos) r.path = "/";
    else if (rest[end] == '?') r.path = "/" + std::string(rest.substr(end));
    else r.path = std::string(rest.substr(end));
    if (authority.empty() || authority.find('@') != std::string_view::npos) return std::nullopt;

    std::string_view host, port;
    bool has_port = false;
    if (authority.front() == '[') {
        const std::size_t close = authority.find(']');
        if (close == std::string_view::npos) return std::nullopt;
        host = authority.substr(1, close - 1);
        const std::string_view after = authority.substr(close + 1);
        if (!after.empty()) {
            if (after.front() != ':') return std::nullopt;
            port = after.substr(1);
            has_port = true;
        }
        if (host.empty() || host.find(':') == std::string_view::npos) return std::nullopt;
        for (const char c : host)
            if (!is_hex(c) && c != ':' && c != '.') return std::nullopt;
    } else {
        const std::size_t colon = authority.find(':');
        host = authority.substr(0, colon);
        if (colon != std::string_view::npos) {
            port = authority.substr(colon + 1);
            has_port = true;
        }
        if (host.empty()) return std::nullopt;
        for (const char c : host)
            if (!is_alnum(c) && c != '-' && c != '.' && c != '_') return std::nullopt;
    }
    if (has_port) {
        if (port.empty() || port.size() > 5) return std::nullopt;
        unsigned value = 0;
        for (const char c : port) {
            if (c < '0' || c > '9') return std::nullopt;
            value = value * 10 + static_cast<unsigned>(c - '0');
        }
        if (value == 0 || value > 65535) return std::nullopt;
        r.port = static_cast<std::uint16_t>(value);
    } else {
        r.port = r.secure ? 443 : 80;
    }
    r.host = std::string(host);
    return r;
}

struct WebSocket::Shared {
    mutable std::mutex mutex;
    std::condition_variable cv; // Windows: the worker's threads wait on it for messages, room or the end
    State state = State::Connecting;
    bool stop = false; // the caller closed it
    std::string error;
    std::deque<std::vector<std::byte>> out; // messages not yet handed to the system
    std::size_t out_bytes = 0;              // their bytes, and the one being handed over
    std::vector<std::byte> in;              // from in_read on: what arrived and recv() has not taken
    std::size_t in_read = 0;

    std::string url;
    WebSocketUrl parts;
    WebSocketOptions options;
#ifndef _WIN32
    int wake_read = -1, wake_write = -1; // a pipe: a byte in it wakes the worker's poll
#endif

    Shared() = default;
    Shared(const Shared&) = delete;
    Shared& operator=(const Shared&) = delete;
    ~Shared() {
#ifndef _WIN32
        if (wake_read >= 0) ::close(wake_read);
        if (wake_write >= 0) ::close(wake_write);
#endif
    }

    // Under the mutex.
    bool over() const { return stop || state == State::Closed; }
    std::size_t received_waiting() const { return in.size() - in_read; }
    std::size_t room() const {
        const std::size_t waiting = received_waiting();
        return waiting < options.recv_buffer_max ? options.recv_buffer_max - waiting : 0;
    }
    void fail(std::string_view why) {
        if (state == State::Closed) return;
        state = State::Closed;
        if (error.empty()) error = std::string(why);
        out.clear();
        out_bytes = 0;
    }
    void append(const std::byte* data, std::size_t n) { in.insert(in.end(), data, data + n); }

    // Not under the mutex: tells the worker to look again.
    void wake() {
#ifdef _WIN32
        cv.notify_all();
#else
        if (wake_write >= 0) {
            const char b = 1;
            const auto ignored = ::write(wake_write, &b, 1); // full: a wake is already waiting
            (void)ignored;
        }
#endif
    }
};

WebSocket::~WebSocket() {
    {
        std::lock_guard l(shared_->mutex);
        shared_->stop = true;
    }
    shared_->wake();
}

WebSocket::State WebSocket::state() const {
    std::lock_guard l(shared_->mutex);
    return shared_->state;
}

bool WebSocket::send(std::span<const std::byte> data) {
    Shared& s = *shared_;
    bool full = false;
    {
        std::lock_guard l(s.mutex);
        if (s.over()) return false;
        const std::size_t max = s.options.send_buffer_max;
        // Written so that it cannot wrap, whatever size the caller passes.
        if (data.size() > max - std::min(max, s.out_bytes)) {
            s.fail(kSendFull);
            full = true;
        } else {
            s.out.emplace_back(data.begin(), data.end());
            s.out_bytes += data.size();
        }
    }
    // Also after an overflow: the worker closes the connection now, not at its next event.
    s.wake();
    return !full;
}

std::optional<std::size_t> WebSocket::recv(std::span<std::byte> out) {
    Shared& s = *shared_;
    bool was_full = false;
    std::size_t n = 0;
    {
        std::lock_guard l(s.mutex);
        const std::size_t waiting = s.received_waiting();
        if (waiting == 0) {
            if (s.state == State::Closed) return std::nullopt;
            return std::size_t{0};
        }
        was_full = s.room() == 0;
        n = std::min(waiting, out.size());
        if (n) std::memcpy(out.data(), s.in.data() + s.in_read, n);
        s.in_read += n;
        if (s.in_read == s.in.size()) {
            s.in.clear();
            s.in_read = 0;
        } else if (s.in_read >= s.in.size() / 2) {
            // Half or more taken: move the rest down, so each byte is moved at most once on average.
            s.in.erase(s.in.begin(), s.in.begin() + static_cast<std::ptrdiff_t>(s.in_read));
            s.in_read = 0;
        }
    }
    // The worker stopped reading while the buffer was full: there is room again.
    if (was_full && n) s.wake();
    return n;
}

std::string WebSocket::error() const {
    std::lock_guard l(shared_->mutex);
    return shared_->error;
}

std::size_t WebSocket::received_waiting_for_test() const {
    std::lock_guard l(shared_->mutex);
    return shared_->received_waiting();
}

std::size_t WebSocket::send_waiting_for_test() const {
    std::lock_guard l(shared_->mutex);
    return shared_->out_bytes;
}

std::size_t websocket_workers() {
    std::lock_guard l(workers().mutex);
    return workers().count;
}

bool websocket_wait_stopped(std::chrono::milliseconds max_wait) {
    Workers& w = workers();
    std::unique_lock l(w.mutex);
    return w.cv.wait_for(l, max_wait, [&] { return w.count == 0; });
}

namespace {

void run_worker(WebSocket::Shared& s);

} // namespace

std::unique_ptr<WebSocket> WebSocket::open(std::string_view url, const WebSocketOptions& options,
                                           std::string& error) {
    auto parts = parse_websocket_url(url);
    if (!parts) {
        error = "not a ws:// or wss:// address";
        return nullptr;
    }
    std::string why;
    if (!websocket_available(&why)) {
        error = why;
        return nullptr;
    }
    auto shared = std::make_shared<Shared>();
    shared->url = std::string(url);
    shared->parts = std::move(*parts);
    shared->options = options;
#ifndef _WIN32
    // Never inherited by a child process (as tcp_socket.h's sockets), and never blocking either side. Linux makes
    // the pipe so at once; macOS has no pipe2, and there a child started in the moment between could inherit it.
    int fds[2] = {-1, -1};
#ifdef __linux__
    const bool made = ::pipe2(fds, O_CLOEXEC | O_NONBLOCK) == 0;
#else
    const bool made = ::pipe(fds) == 0;
#endif
    if (!made) {
        error = "could not make a pipe for the connection's thread";
        return nullptr;
    }
    shared->wake_read = fds[0];
    shared->wake_write = fds[1];
#ifndef __linux__
    for (const int fd : fds) {
        ::fcntl(fd, F_SETFD, FD_CLOEXEC);
        ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
    }
#endif
#endif
    try {
        std::thread([s = shared, token = WorkerToken()]() mutable {
            name_thread("websocket");
            run_worker(*s);
            s.reset(); // before the token counts this worker out
        }).detach();
    } catch (const std::system_error&) {
        error = "could not start the connection's thread";
        return nullptr;
    }
    return std::unique_ptr<WebSocket>(new WebSocket(std::move(shared)));
}

#ifdef _WIN32

// The WinHTTP back end below is built with MSVC and clang-cl. Its loopback tests run on Windows and under Wine,
// whose WinHTTP differs in places (docs/ci.md). HAILSTONE_WINHTTP_WEBSOCKET=OFF switches it off: websocket_available() then
// says no and nothing reaches it. It is compiled either way.
#ifndef HAILSTONE_WINHTTP_WEBSOCKET
#define HAILSTONE_WINHTTP_WEBSOCKET 1
#endif

namespace {

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

// WSAETIMEDOUT (winsock2.h, not included for this one value). WinHTTP documents ERROR_WINHTTP_TIMEOUT for its
// timeouts (WinHttpSendRequest, WinHttpReceiveResponse); Wine's passes the socket's own error on instead.
constexpr DWORD kSocketTimedOut = 10060;

std::string win_error(const char* what, DWORD code) {
    if (code == ERROR_WINHTTP_SECURE_FAILURE)
        return "the server's certificate was refused (WinHTTP error " + std::to_string(code) + ")";
    if (code == ERROR_WINHTTP_TIMEOUT || code == kSocketTimedOut) return std::string(what) + " timed out";
    return std::string(what) + " failed (WinHTTP error " + std::to_string(code) + ")";
}

struct Handle {
    HINTERNET h = nullptr;
    Handle() = default;
    explicit Handle(HINTERNET v) : h(v) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() {
        if (h) WinHttpCloseHandle(h);
    }
};

// The WebSocket handle, shared by the reader, the sender and the watcher thread, guarded as http_get.cpp's Request
// guards its request handle: closing a handle from another thread is meant to end a synchronous call on it (Microsoft
// documents that for asynchronous requests only, WinHttpCloseHandle; Wine's does not end a synchronous one;
// docs/unknowns.md), so cancel() closes it only while a call is in progress (WinHTTP keeps it alive until that call
// returns), and once cancelled no
// further call is made on it: its value may already name another connection's new handle. Without a call in
// progress cancel() only refuses the later calls, and the handle is closed here at the end. The one window left is
// between call() marking itself in progress and WinHTTP taking the handle, a few instructions. Its own mutex, never
// held together with Shared::mutex.
class WsHandle {
public:
    explicit WsHandle(HINTERNET h) : h_(h) {}
    WsHandle(const WsHandle&) = delete;
    WsHandle& operator=(const WsHandle&) = delete;
    ~WsHandle() {
        if (!closed_) WinHttpCloseHandle(h_);
    }

    // f(handle), unless cancelled first; false when cancelled before or during the call (`*result` is f's answer
    // when f ran).
    template <class R, class F> bool call(F&& f, R* result) {
        {
            std::lock_guard l(mutex_);
            if (cancelled_) return false;
            ++in_calls_;
        }
        *result = f(h_);
        std::lock_guard l(mutex_);
        --in_calls_;
        return !closed_;
    }
    void cancel() {
        std::lock_guard l(mutex_);
        cancelled_ = true;
        if (in_calls_ > 0 && !closed_) {
            WinHttpCloseHandle(h_);
            closed_ = true;
        }
    }
    // The close code the sender answers with when the connection ends without the caller closing it (the peer's
    // close echoed, 1003 for a text message), 0 for none.
    void set_reply(USHORT code) {
        std::lock_guard l(mutex_);
        reply_ = code;
    }
    USHORT reply() {
        std::lock_guard l(mutex_);
        return reply_;
    }

private:
    std::mutex mutex_;
    HINTERNET h_ = nullptr;
    int in_calls_ = 0;
    bool cancelled_ = false, closed_ = false;
    USHORT reply_ = 0;
};

// Give the peer time to acknowledge the close before cancelling the handle. A send to a peer that stopped reading
// may never end on its own: no send timeout of the WebSocket handle's is documented.
constexpr std::chrono::milliseconds kCloseGrace{1000};
// Bound the outgoing fragments. With larger frames we observed an automatic pong interrupt a frame in
// the middle of its payload on Windows.
constexpr std::size_t kSendFragmentSize = 8 * 1024;

// Fragment large messages so WinHTTP can send control frames between fragments of a blocking upload.
// `done` (under Shared::mutex) tells the watcher that the sender has finished.
void send_loop(WebSocket::Shared& s, WsHandle& ws, bool& done) {
    name_thread("websocket send");
    for (;;) {
        std::vector<std::byte> msg;
        {
            std::unique_lock l(s.mutex);
            s.cv.wait(l, [&] { return s.over() || !s.out.empty(); });
            if (s.over()) break;
            msg = std::move(s.out.front());
            s.out.pop_front();
        }
        DWORD e = NO_ERROR;
        std::size_t offset = 0;
        do {
            const auto length = std::min(kSendFragmentSize, msg.size() - offset);
            const auto type = offset + length == msg.size() ? WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE
                                                           : WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE;
            if (!ws.call(
                    [&](HINTERNET h) {
                        return WinHttpWebSocketSend(h, type, msg.empty() ? nullptr : msg.data() + offset,
                                                    static_cast<DWORD>(length));
                    },
                    &e) ||
                e != NO_ERROR)
                break;
            offset += length;
            if (offset < msg.size()) {
                std::lock_guard l(s.mutex);
                if (s.over()) break;
            }
        } while (offset < msg.size());
        std::lock_guard l(s.mutex);
        s.out_bytes -= std::min(s.out_bytes, msg.size());
        if (e != NO_ERROR) {
            s.fail(win_error("sending", e));
            break;
        }
        if (s.over()) break;
    }
    USHORT code = 0;
    {
        std::lock_guard l(s.mutex);
        if (s.stop) code = static_cast<USHORT>(WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS);
    }
    if (!code) code = ws.reply();
    // Shutdown sends the close frame without consuming the peer's reply. Leave the reader alive to collect that
    // reply, or let the watcher cancel it if the peer stays silent.
    DWORD e = NO_ERROR;
    if (!code || !ws.call([&](HINTERNET h) { return WinHttpWebSocketShutdown(h, code, nullptr, 0); }, &e) ||
        e != NO_ERROR)
        ws.cancel();
    {
        std::lock_guard l(s.mutex);
        done = true;
    }
    s.cv.notify_all();
}

// Cancel the handle if the sender or reader is still in WinHTTP after the close grace period (docs/unknowns.md).
void watch(WebSocket::Shared& s, WsHandle& ws, const bool& sender_done, const bool& reader_done) {
    name_thread("websocket watch");
    std::unique_lock l(s.mutex);
    s.cv.wait(l, [&] { return s.over(); });
    if (s.cv.wait_for(l, kCloseGrace, [&] { return sender_done && reader_done; })) return;
    l.unlock();
    ws.cancel();
}

void run_worker(WebSocket::Shared& s) {
    auto fail = [&](const std::string& why) {
        std::lock_guard l(s.mutex);
        s.fail(why);
    };
    auto stopped = [&] {
        std::lock_guard l(s.mutex);
        return s.over();
    };
    // The address as WinHTTP cracks it, through its http(s) twin (the parser already refused anything odd), so the
    // host, port and path are what http_get.cpp hands WinHTTP for the same text.
    const std::string http_url = std::string(s.parts.secure ? "https://" : "http://") + s.url.substr(s.url.find("://") + 3);
    const std::wstring wurl = widen(http_url);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (wurl.empty() || !WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &parts))
        return fail("not a valid address");
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.lpszExtraInfo) path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    if (path.empty()) path = L"/";
    const std::wstring agent = widen(s.options.user_agent);
    // WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY (the system's proxy settings) is Windows 8.1 and later.
    Handle session(WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                               WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session.h) {
        session.h = WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                                WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!session.h) return fail(win_error("WinHttpOpen", GetLastError()));
    const int connect_ms = static_cast<int>(std::max<long long>(1, s.options.connect_timeout.count()));
    const int handshake_ms = static_cast<int>(std::max<long long>(1, s.options.handshake_timeout.count()));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(handshake_ms);
    // WinHTTP's timeouts are per phase, not one for the whole handshake (WinHttpSetTimeouts): the lookup and each
    // address's connect take the connect timeout, each send and receive of TLS and of the request the handshake
    // timeout. So WinHttpSendRequest has no bound of its own; the deadline is checked when it returns, and the wait
    // for the answer gets what is left (below).
    WinHttpSetTimeouts(session.h, connect_ms, connect_ms, handshake_ms, handshake_ms);
    Handle connection(WinHttpConnect(session.h, host.c_str(), parts.nPort, 0));
    if (!connection.h) return fail(win_error("WinHttpConnect", GetLastError()));
    // The path and query go out as given (as libcurl sends them): the parser let through printable ASCII only.
    Handle request(WinHttpOpenRequest(connection.h, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                      WINHTTP_DEFAULT_ACCEPT_TYPES,
                                      (s.parts.secure ? WINHTTP_FLAG_SECURE : 0) | WINHTTP_FLAG_ESCAPE_DISABLE |
                                          WINHTTP_FLAG_ESCAPE_DISABLE_QUERY));
    if (!request.h) return fail(win_error("WinHttpOpenRequest", GetLastError()));
    // Redirects are not followed and no cookies are sent; WinHTTP adds no Origin header. Certificates and host names
    // are checked by default, and no option here turns that off.
    DWORD never = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    if (!WinHttpSetOption(request.h, WINHTTP_OPTION_REDIRECT_POLICY, &never, sizeof(never)))
        return fail(win_error("WinHttpSetOption(REDIRECT_POLICY)", GetLastError()));
    DWORD no_cookies = WINHTTP_DISABLE_COOKIES;
    if (!WinHttpSetOption(request.h, WINHTTP_OPTION_DISABLE_FEATURE, &no_cookies, sizeof(no_cookies)))
        return fail(win_error("WinHttpSetOption(DISABLE_FEATURE)", GetLastError()));
    if (!WinHttpSetOption(request.h, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0))
        return fail(win_error("WinHttpSetOption(UPGRADE_TO_WEB_SOCKET)", GetLastError()));
    // The wait for the answer's headers has a timeout of its own, 90 s by default
    // (WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT); Wine's WinHTTP waits for the answer with it alone (21 s by default).
    // Set before the request goes out, and again to what is left of the deadline once it has. Best effort, as the
    // receive timeout bounds the wait on Windows anyway (below).
    auto bound_answer = [&](DWORD ms) {
        WinHttpSetOption(request.h, WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT, &ms, sizeof(ms));
    };
    bound_answer(static_cast<DWORD>(handshake_ms));
    // No cancelling these: a close meanwhile is seen after each call, and each ends within its timeouts above.
    if (!WinHttpSendRequest(request.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0))
        return fail(win_error("connecting", GetLastError()));
    if (stopped()) return;
    const auto left =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
    if (left.count() <= 0)
        return fail("the WebSocket upgrade did not finish within " + std::to_string(handshake_ms) + " ms");
    // Windows checks the answer's timeout only when data arrives, so against a server that sends nothing the receive
    // timeout is what ends the wait (WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT): both get what is left.
    DWORD left_ms = static_cast<DWORD>(left.count());
    WinHttpSetOption(request.h, WINHTTP_OPTION_RECEIVE_TIMEOUT, &left_ms, sizeof(left_ms));
    bound_answer(left_ms);
    if (!WinHttpReceiveResponse(request.h, nullptr)) return fail(win_error("the upgrade", GetLastError()));
    if (stopped()) return;
    DWORD status = 0, size = sizeof(status);
    if (!WinHttpQueryHeaders(request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX))
        return fail(win_error("reading the answer", GetLastError()));
    if (status != 101) return fail(refused_upgrade(static_cast<long>(status)));
    // An open connection may be quiet for any time: no receive timeout from here on (whether the WebSocket handle
    // takes this over from the request is not documented; docs/unknowns.md).
    DWORD forever = 0;
    WinHttpSetOption(request.h, WINHTTP_OPTION_RECEIVE_TIMEOUT, &forever, sizeof(forever));
    HINTERNET upgraded = WinHttpWebSocketCompleteUpgrade(request.h, 0);
    if (!upgraded) return fail(win_error("WinHttpWebSocketCompleteUpgrade", GetLastError()));
    WinHttpCloseHandle(request.h);
    request.h = nullptr;
    WsHandle ws(upgraded); // closed when this function returns, after the other threads are done with it
    {
        std::lock_guard l(s.mutex);
        if (s.state == WebSocket::State::Connecting && !s.stop) s.state = WebSocket::State::Open;
    }

    bool sender_done = false, reader_done = false; // under s.mutex
    std::thread sender, watcher;
    try {
        sender = std::thread([&s, &ws, &sender_done] { send_loop(s, ws, sender_done); });
        watcher = std::thread([&s, &ws, &sender_done, &reader_done] { watch(s, ws, sender_done, reader_done); });
    } catch (const std::system_error&) {
        fail("could not start the connection's thread");
        if (sender.joinable()) {
            s.cv.notify_all();
            ws.cancel(); // in case the sender is already inside a send
            sender.join();
        }
        return;
    }
    std::vector<std::byte> buf(64 * 1024);
    for (;;) {
        std::size_t room = 0;
        {
            std::unique_lock l(s.mutex);
            // Apply backpressure until the caller closes. Then receive the peer's close even if the queue is full.
            s.cv.wait(l, [&] { return s.over() || s.room() > 0; });
            if (s.state == WebSocket::State::Closed) break;
            room = s.stop ? buf.size() : std::min(buf.size(), s.room());
        }
        DWORD got = 0, e = NO_ERROR;
        WINHTTP_WEB_SOCKET_BUFFER_TYPE type{};
        if (!ws.call([&](HINTERNET h) { return WinHttpWebSocketReceive(h, buf.data(), static_cast<DWORD>(room), &got, &type); },
                     &e)) {
            fail("closed"); // cancelled: the connection is over already
            break;
        }
        if (e != NO_ERROR) {
            std::lock_guard l(s.mutex);
            s.fail(s.stop ? std::string("closed") : win_error("receiving", e));
            break;
        }
        if (type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE ||
            type == WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE) {
            std::lock_guard l(s.mutex);
            if (!s.over()) s.append(buf.data(), got);
        } else if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
            // Asked outside Shared::mutex, as every WinHTTP call.
            USHORT code = 1005; // none given (RFC 6455 7.4.1)
            char reason[WINHTTP_WEB_SOCKET_MAX_CLOSE_REASON_LENGTH] = {};
            DWORD reason_size = 0, qe = NO_ERROR;
            const bool asked = ws.call(
                [&](HINTERNET h) {
                    return WinHttpWebSocketQueryCloseStatus(h, &code, reason, sizeof(reason), &reason_size);
                },
                &qe);
            if (!asked || qe != NO_ERROR) {
                code = 1005;
                reason_size = 0;
            }
            ws.set_reply(code == 1005 ? static_cast<USHORT>(1000) : code);
            fail(peer_closed(code, std::string_view(reason, reason_size)));
            break;
        } else {
            ws.set_reply(1003); // unsupported data (RFC 6455 7.4.1)
            fail(std::string(kTextRefused));
            break;
        }
    }
    {
        std::lock_guard l(s.mutex);
        reader_done = true;
    }
    s.cv.notify_all();
    sender.join();
    watcher.join();
}

} // namespace

bool websocket_available(std::string* why) {
#if HAILSTONE_WINHTTP_WEBSOCKET
    if (why) why->clear();
    return true;
#else
    if (why) {
        *why = "WebSocket connections are switched off in this Windows build (HAILSTONE_WINHTTP_WEBSOCKET)";
    }
    return false;
#endif
}

#else // libcurl

namespace {

using curl_dl::Curl;
using curl_dl::CurlHandle;
using curl_dl::curl;
using curl_dl::kOk;
using curl_dl::WsFrame;

// Values from curl/curl.h and curl/websockets.h (libcurl 8.23.0).
constexpr int kOptErrorBuffer = 10010;        // CURLOPT_ERRORBUFFER (OBJECTPOINT, 10)
constexpr int kOptUrl = 10002;                // CURLOPT_URL (STRINGPOINT, 2)
constexpr int kOptUserAgent = 10018;          // CURLOPT_USERAGENT (STRINGPOINT, 18)
constexpr int kOptFollowLocation = 52;        // CURLOPT_FOLLOWLOCATION (LONG, 52)
constexpr int kOptSslVerifyPeer = 64;         // CURLOPT_SSL_VERIFYPEER (LONG, 64)
constexpr int kOptSslVerifyHost = 81;         // CURLOPT_SSL_VERIFYHOST (LONG, 81)
constexpr int kOptNoSignal = 99;              // CURLOPT_NOSIGNAL (LONG, 99)
constexpr int kOptConnectOnly = 141;          // CURLOPT_CONNECT_ONLY (LONG, 141; 2: WebSocket, libcurl 7.86.0)
constexpr int kOptTimeoutMs = 155;            // CURLOPT_TIMEOUT_MS (LONG, 155)
constexpr int kOptConnectTimeoutMs = 156;     // CURLOPT_CONNECTTIMEOUT_MS (LONG, 156)
constexpr int kOptProtocolsStr = 10318;       // CURLOPT_PROTOCOLS_STR (STRINGPOINT, 318; libcurl 7.85.0)
constexpr int kOptWsOptions = 320;            // CURLOPT_WS_OPTIONS (LONG, 320)
constexpr int kOptQuickExit = 322;            // CURLOPT_QUICK_EXIT (LONG, 322; libcurl 7.87.0)
constexpr int kMultiOptQuickExit = 21;        // CURLMOPT_QUICK_EXIT (LONG, 21; libcurl 8.20.0)
constexpr int kMultiCallAgain = -1;           // CURLM_CALL_MULTI_PERFORM (old libcurl: "call again", not an error)
constexpr long kWsNoAutoPong = 1L << 1;       // CURLWS_NOAUTOPONG (libcurl 8.14.0)
constexpr int kInfoResponseCode = 0x200002;   // CURLINFO_RESPONSE_CODE (CURLINFO_LONG 0x200000 + 2)
constexpr int kInfoActiveSocket = 0x50002c;   // CURLINFO_ACTIVESOCKET (CURLINFO_SOCKET 0x500000 + 44)
constexpr int kGotNothing = 52;               // CURLE_GOT_NOTHING
constexpr int kPeerFailedVerification = 60;   // CURLE_PEER_FAILED_VERIFICATION
constexpr int kAgain = 81;                    // CURLE_AGAIN
constexpr unsigned kWsText = 1u << 0;         // CURLWS_TEXT
constexpr unsigned kWsBinary = 1u << 1;       // CURLWS_BINARY (what curl_ws_send sends)
constexpr unsigned kWsClose = 1u << 3;        // CURLWS_CLOSE
constexpr unsigned kWsPing = 1u << 4;         // CURLWS_PING
constexpr unsigned kWsPong = 1u << 6;         // CURLWS_PONG
constexpr std::size_t kErrorSize = 256;       // CURL_ERROR_SIZE
constexpr std::size_t kMaxControl = 125;      // a control frame's largest payload (RFC 6455 5.5)
// The first libcurl this takes (libcurl's lib/ws.c at each release): 8.11 corrupts a message whose flush meets
// EAGAIN (fixed in 8.12.0, "websocket: fix message send corruption"), and CURLWS_NOAUTOPONG, which lets the worker
// answer pings itself, is 8.14.0. libcurl's own answers are not used: 8.12 to 8.15 fail when a ping comes while one
// of our messages is part sent, and 8.21 on leave the pong unsent on an idle connection.
constexpr unsigned kMinVersion = 0x080e00;    // 8.14.0
// How long the worker's poll sleeps when nothing happens; a wake (a send, a close, room made) ends it at once.
constexpr int kIdlePollMs = 1000;
// One pass of pump()'s read loop takes at most this much data, and at most this many control frames, before it looks
// at the caller's state, its queue and a pending pong again; a complete ping ends the pass at once.
constexpr std::size_t kReadPerPass = 256 * 1024;
constexpr int kControlPerPass = 16;
// handshake()'s deadline is the option's handshake_timeout held within these, so neither zero nor an absurd value
// reaches the clock arithmetic.
constexpr std::chrono::milliseconds kHandshakeMin{100};
constexpr std::chrono::milliseconds kHandshakeMax{std::chrono::minutes(10)};

std::string curl_error(const Curl& c, int code, const char* buffer) {
    std::string text = buffer && *buffer ? std::string(buffer) : std::string();
    if (text.empty()) {
        const char* s = c.easy_strerror(code);
        text = s ? s : "libcurl error " + std::to_string(code);
    }
    if (code == kPeerFailedVerification) return "the server's certificate was refused: " + text;
    return text;
}

bool has_protocol(const curl_dl::VersionInfo& v, std::string_view name) {
    if (!v.protocols) return false;
    for (const char* const* p = v.protocols; *p; ++p)
        if (name == *p) return true;
    return false;
}

// A close frame's payload, two bytes of the code (network order): sent back best effort, so the peer sees the close
// answered.
void send_close(const Curl& c, CurlHandle* h, unsigned code) {
    const unsigned char payload[2] = {static_cast<unsigned char>(code >> 8), static_cast<unsigned char>(code & 0xff)};
    std::size_t sent = 0;
    c.ws_send(h, payload, sizeof(payload), &sent, 0, kWsClose);
}

// What the worker hands curl_ws_send: one of the caller's binary messages, or a pong.
struct Outgoing {
    std::vector<std::byte> data;
    unsigned flags = kWsBinary;
    std::size_t at = 0; // what libcurl has taken
};

// The connection after the upgrade: the queued messages go out, pings are answered, and what arrives comes in while
// there is room, until the caller closes it or it fails. Waits in poll() on the socket and the wake pipe, never with
// the mutex held. Returns the failure, or "" when the caller closed it (or a send overflowed). `frame_open`: one of
// our frames is part sent, so no other frame (a close, a pong) may go out until it is done: libcurl would add its
// bytes to that frame's payload or refuse it.
std::string pump(WebSocket::Shared& s, const Curl& c, CurlHandle* h, int sock, bool& frame_open) {
    std::optional<Outgoing> sending;
    std::optional<std::vector<std::byte>> pong; // the latest ping's payload, answered between our messages
    std::vector<std::byte> control;             // a ping or close frame that comes in pieces
    std::vector<std::byte> buf(64 * 1024);
    frame_open = false;
    // The next thing to send: a pong first, then the caller's next message (under the mutex for that).
    auto take_next = [&] {
        if (pong) {
            sending = Outgoing{std::move(*pong), kWsPong, 0};
            pong.reset();
            return;
        }
        if (!s.out.empty()) {
            sending = Outgoing{std::move(s.out.front()), kWsBinary, 0};
            s.out.pop_front();
        }
    };
    for (;;) {
        // Drained before the state is read: a wake that lands after this stays in the pipe and ends the next poll.
        for (char drain[64]; ::read(s.wake_read, drain, sizeof(drain)) > 0;) {
        }
        std::size_t room = 0;
        {
            std::lock_guard l(s.mutex);
            if (s.over()) return {};
            if (!sending) take_next();
            room = s.room();
        }
        bool moved = false, want_write = false;

        while (sending) {
            Outgoing& o = *sending;
            std::size_t sent = 0;
            const int r = c.ws_send(h, o.data.data() + o.at, o.data.size() - o.at, &sent, 0, o.flags);
            // What it took counts also when it asks to be called again (from 8.12 on CURLE_AGAIN can follow bytes
            // already taken in the same call); the next call then gives the rest, with the same flags.
            o.at += sent;
            frame_open = o.at < o.data.size() || r != kOk;
            if (r == kAgain) {
                want_write = true;
                break;
            }
            if (r != kOk) return curl_error(c, r, nullptr);
            if (o.at < o.data.size()) continue;
            frame_open = false;
            moved = true;
            const bool caller_message = o.flags == kWsBinary;
            const std::size_t done = o.data.size();
            sending.reset();
            std::lock_guard l(s.mutex);
            if (caller_message) s.out_bytes -= std::min(s.out_bytes, done);
            take_next();
        }

        std::size_t read_this_pass = 0;
        int control_this_pass = 0;
        while (room > 0 && read_this_pass < kReadPerPass && control_this_pass < kControlPerPass) {
            std::size_t got = 0;
            const WsFrame* meta = nullptr;
            const int r = c.ws_recv(h, buf.data(), std::min(buf.size(), room), &got, &meta);
            if (r == kAgain) break;
            if (r == kGotNothing) return "the server dropped the connection";
            if (r != kOk) return curl_error(c, r, nullptr);
            if (!meta) continue;
            const auto flags = static_cast<unsigned>(meta->flags);
            if (flags & kWsText) {
                if (!frame_open) send_close(c, h, 1003); // unsupported data (RFC 6455 7.4.1)
                return std::string(kTextRefused);
            }
            if (flags & (kWsClose | kWsPing)) {
                // Gathered whole, also when it comes a byte at a time because the buffer is nearly full.
                if (meta->offset == 0) control.clear();
                if (control.size() < kMaxControl)
                    control.insert(control.end(), buf.begin(),
                                   buf.begin() + static_cast<std::ptrdiff_t>(std::min(got, kMaxControl - control.size())));
                moved = true;
                if (meta->bytesleft > 0) continue;
                ++control_this_pass;
                if (flags & kWsPing) {
                    // Answered at the top of the next pass (or once our part-sent frame is done): end this one.
                    pong = std::move(control);
                    control.clear();
                    break;
                }
                unsigned code = 1005; // none given (RFC 6455 7.4.1)
                std::string_view reason;
                if (control.size() >= 2) {
                    code = (std::to_integer<unsigned>(control[0]) << 8) | std::to_integer<unsigned>(control[1]);
                    reason = std::string_view(reinterpret_cast<const char*>(control.data()) + 2, control.size() - 2);
                }
                std::string why = peer_closed(code, reason);
                if (!frame_open) send_close(c, h, code == 1005 ? 1000 : code);
                return why;
            }
            if (flags & kWsPong) {
                ++control_this_pass; // nothing for the caller, but it was read: no poll() before the next pass
                moved = true;
                continue;
            }
            // Binary, also a continuation frame that names no type (older libcurl flags those CURLWS_CONT alone).
            if (got) {
                std::lock_guard l(s.mutex);
                s.append(buf.data(), got);
            }
            room -= std::min(room, got);
            read_this_pass += got;
            moved = true;
        }
        // A pass that ended on one of its bounds rather than on CURLE_AGAIN may leave frames inside libcurl that no
        // poll() would report: look again at once.
        if (read_this_pass >= kReadPerPass || control_this_pass >= kControlPerPass) moved = true;
        if (moved) continue;

        // Not reading while full (backpressure), and then not watching the socket at all, or a hang-up would wake the
        // poll at once, again and again.
        pollfd fds[2] = {};
        const short events = static_cast<short>((room > 0 ? POLLIN : 0) | (want_write ? POLLOUT : 0));
        fds[0].fd = events ? sock : -1;
        fds[0].events = events;
        fds[1].fd = s.wake_read;
        fds[1].events = POLLIN;
        ::poll(fds, 2, kIdlePollMs);
    }
}

// The handshake (name lookup, TCP connect, TLS, the upgrade), driven through the multi interface so that the worker
// bounds it and ends it itself. curl_easy_perform cannot be bounded so with libcurl 8.23.0 (checked against a local
// listener that accepts and never answers): while it waits for the 101 it ignores CURLOPT_TIMEOUT_MS and only the
// progress callback runs (about once a second), and while TLS waits the timeout works but the callback is never
// called. Here curl_multi_poll waits at most until the deadline, and also on the wake pipe, so a close (or a send that
// overflowed) ends the wait at once. With a threaded resolver (AsynchDNS) the lookup does not block
// curl_multi_perform; a libcurl built with a blocking resolver holds the loop for the length of a lookup.
// Returns the transfer's result, or nullopt when it ended otherwise: `failure` set when the multi interface itself
// failed (its calls' own error, not a timeout), `timed_out` when the deadline passed first, neither when the
// connection was closed meanwhile.
std::optional<int> handshake(WebSocket::Shared& s, const Curl& c, void* multi, CurlHandle* h, bool& timed_out,
                             std::string& failure) {
    timed_out = false;
    const auto deadline =
        std::chrono::steady_clock::now() + std::clamp(s.options.handshake_timeout, kHandshakeMin, kHandshakeMax);
    for (;;) {
        for (char drain[64]; ::read(s.wake_read, drain, sizeof(drain)) > 0;) {
        }
        {
            std::lock_guard l(s.mutex);
            if (s.over()) return std::nullopt;
        }
        int running = 0;
        const int performed = c.multi_perform(multi, &running);
        if (performed != kOk && performed != kMultiCallAgain) {
            failure = "libcurl's curl_multi_perform failed (CURLMcode " + std::to_string(performed) + ")";
            return std::nullopt;
        }
        int left = 0;
        while (curl_dl::MultiMsg* m = c.multi_info_read(multi, &left))
            if (m->msg == curl_dl::kMsgDone && m->easy == h) return m->data.result;
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            timed_out = true;
            return std::nullopt;
        }
        const auto wait = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count() + 1;
        curl_dl::WaitFd wake{s.wake_read, curl_dl::kWaitPollIn, 0};
        const int polled = c.multi_poll(multi, &wake, 1, static_cast<int>(std::min<long long>(wait, kIdlePollMs)), nullptr);
        if (polled != kOk) {
            failure = "libcurl's curl_multi_poll failed (CURLMcode " + std::to_string(polled) + ")";
            return std::nullopt;
        }
    }
}

void run_worker(WebSocket::Shared& s) {
    const Curl& c = curl();
    CurlHandle* h = c.easy_init();
    void* multi = h ? c.multi_init() : nullptr;
    if (!h || !multi) {
        if (h) c.easy_cleanup(h);
        std::lock_guard l(s.mutex);
        s.fail("libcurl could not start a connection");
        return;
    }
    char error_buffer[kErrorSize] = {};
    c.easy_setopt(h, kOptUrl, s.url.c_str());
    c.easy_setopt(h, kOptConnectOnly, 2L); // the upgrade, then the connection is ours (curl_ws_send / curl_ws_recv)
    c.easy_setopt(h, kOptProtocolsStr, "ws,wss");
    // No Origin header, no cookies (no cookie engine is started), no subprotocol: libcurl adds none of them. A
    // redirect answers the upgrade with its 3xx, which is refused like any other status.
    c.easy_setopt(h, kOptUserAgent, s.options.user_agent.c_str());
    c.easy_setopt(h, kOptFollowLocation, 0L);
    c.easy_setopt(h, kOptSslVerifyPeer, 1L);
    c.easy_setopt(h, kOptSslVerifyHost, 2L);
    c.easy_setopt(h, kOptErrorBuffer, error_buffer);
    // Several connections and downloads run at once: no SIGALRM for the resolver's timeout (CURLOPT_NOSIGNAL).
    c.easy_setopt(h, kOptNoSignal, 1L);
    // A close or a deadline during a name lookup does not wait in the cleanup for the resolver's thread. Up to 8.19
    // that thread is the transfer's and the easy option covers it; from 8.20.0 the threads belong to the multi
    // handle, and only the multi's own option (set below) keeps curl_multi_cleanup from waiting for them.
    c.easy_setopt(h, kOptQuickExit, 1L);
    // libcurl's own limits, inside handshake()'s deadline, which is what holds.
    c.easy_setopt(h, kOptConnectTimeoutMs, static_cast<long>(std::max<long long>(1, s.options.connect_timeout.count())));
    c.easy_setopt(h, kOptTimeoutMs, static_cast<long>(std::max<long long>(1, s.options.handshake_timeout.count())));
    std::string failure;
    // Pings come to pump(), which answers them between our messages (kMinVersion says why).
    if (c.easy_setopt(h, kOptWsOptions, kWsNoAutoPong) != kOk) failure = "the system's libcurl refused CURLWS_NOAUTOPONG";
    // CURLM_UNKNOWN_OPTION before 8.20.0, where the easy option above does the same: ignored.
    if (c.multi_setopt) c.multi_setopt(multi, kMultiOptQuickExit, 1L);
    // Added for the connection's whole life: a connect-only transfer made through a multi handle must stay in it for
    // curl_ws_send / curl_ws_recv to work (CURLOPT_CONNECT_ONLY).
    const bool added = failure.empty() && c.multi_add_handle(multi, h) == kOk;
    if (failure.empty() && !added) failure = "libcurl could not start a connection";

    bool timed_out = false;
    std::string multi_failure;
    const std::optional<int> code =
        added ? handshake(s, c, multi, h, timed_out, multi_failure) : std::optional<int>(kOk);
    long status = 0;
    c.easy_getinfo(h, kInfoResponseCode, &status);
    bool over = false;
    {
        std::lock_guard l(s.mutex);
        over = s.over();
    }
    const bool upgraded = failure.empty() && code && *code == kOk && status == 101;
    if (!failure.empty()) {
        // as set above
    } else if (!multi_failure.empty()) {
        failure = multi_failure;
    } else if (timed_out) {
        failure = "the WebSocket upgrade did not finish within " +
                  std::to_string(static_cast<long long>(
                      std::clamp(s.options.handshake_timeout, kHandshakeMin, kHandshakeMax).count())) +
                  " ms";
    } else if (!code || over) {
        // Closed while connecting. The upgrade may have finished just before: then the server is told.
        if (upgraded) send_close(c, h, 1000);
    } else if (status != 0 && status != 101) {
        failure = refused_upgrade(status);
    } else if (*code != kOk) {
        failure = curl_error(c, *code, error_buffer);
    } else if (status != 101) {
        failure = "the server did not answer the WebSocket upgrade";
    }
    int sock = -1; // curl_socket_t is an int here
    if (!over && failure.empty() && upgraded) {
        c.easy_getinfo(h, kInfoActiveSocket, &sock);
        if (sock < 0) failure = "libcurl gave no socket for the connection";
    }
    if (!over && failure.empty() && upgraded) {
        // The timeout was the handshake's; an open connection may be quiet for any time.
        c.easy_setopt(h, kOptTimeoutMs, 0L);
        {
            std::lock_guard l(s.mutex);
            // Not when a send overflowed while it connected: that closed it for good.
            if (s.state == WebSocket::State::Connecting && !s.stop) s.state = WebSocket::State::Open;
        }
        bool frame_open = false;
        failure = pump(s, c, h, sock, frame_open);
        if (failure.empty() && !frame_open) send_close(c, h, 1000); // the caller closed it: a normal closure
    }
    // The outcome is the caller's before the cleanup, which may still wait for libcurl's threads (a resolver
    // without quick exit); the worker counts as running until it has really ended.
    {
        std::lock_guard l(s.mutex);
        s.fail(failure.empty() ? "closed" : failure);
    }
    if (added) c.multi_remove_handle(multi, h);
    c.easy_cleanup(h);
    c.multi_cleanup(multi);
}

} // namespace

bool websocket_available(std::string* why) {
    static const std::string reason = [] {
        const Curl& c = curl();
        if (!c.lib) return c.why;
        if (!c.version_info || !c.ws_send || !c.ws_recv)
            return std::string("the system's libcurl has no WebSocket calls (they need libcurl 8.14.0 or later)");
        if (!c.multi_init || !c.multi_add_handle || !c.multi_remove_handle || !c.multi_perform || !c.multi_poll ||
            !c.multi_info_read || !c.multi_cleanup)
            return std::string("the system's libcurl lacks a multi-interface function Hailstone needs");
        const curl_dl::VersionInfo* v = c.version_info(0); // CURLVERSION_FIRST
        if (!v) return std::string("the system's libcurl does not say its version");
        if (v->version_num < kMinVersion) {
            return "the system's libcurl " + std::string(v->version ? v->version : "?") +
                   " is older than 8.14.0, the first whose WebSocket support Hailstone can use";
        }
        if (!has_protocol(*v, "ws") || !has_protocol(*v, "wss"))
            return std::string("the system's libcurl was built without WebSocket support (ws and wss)");
        return std::string();
    }();
    if (why) *why = reason;
    return reason.empty();
}

#endif

} // namespace hailstone::platform
