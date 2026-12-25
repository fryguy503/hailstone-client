// platform::http_get in a browser. Another site's files are closed to a page unless that site opens them, which GitHub's
// release files are not: the gateway that serves the page fetches them (web/serve.py; docs/web.md "Downloads").

#include "platform/http_get.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

#include <emscripten/em_js.h>
#include <emscripten/emscripten.h>
#include <emscripten/proxying.h>
#include <emscripten/threading.h>

// The fetch is the page's: the program's threads wait in C++ and never get to a browser event.
EM_JS(void, hailstone_http_open, (int id, const char* url), {
    const fetches = Module['httpFetches'] ||= new Map();
    const abort = new AbortController();
    fetches.set(id, abort);
    const text = (value, call) => {
        const bytes = new TextEncoder().encode(value);
        const to = _hailstone_http_buffer(bytes.length); // may grow the memory, so before HEAPU8 is looked at
        HEAPU8.set(bytes, to >>> 0);
        call(bytes.length);
    };
    const run = async () => {
        const response = await fetch('/fetch?url=' + encodeURIComponent(UTF8ToString(url)),
                                     {headers: {'X-Hailstone-Fetch': '1'}, signal: abort.signal, cache: 'no-store'});
        const status = response.headers.get('X-Hailstone-Status');
        if (status === null) throw new Error("this page's server does not fetch add-ons (web/serve.py does)");
        if (!response.ok && status === '0') throw new Error((await response.text()).slice(0, 300));
        text(response.headers.get('X-Hailstone-Url') || "", size =>
            _hailstone_http_answered(id, Number(status), Number(response.headers.get('Content-Length') || 0), size));
        if (!response.ok) return;
        const reader = response.body.getReader();
        for (;;) {
            const {done, value} = await reader.read();
            if (done) return;
            HEAPU8.set(value, _hailstone_http_buffer(value.length) >>> 0);
            _hailstone_http_received(id, value.length);
            // The program writes slower than a fast line delivers: what waits stays small.
            while (_hailstone_http_waiting(id) > 4 << 20) await new Promise(next => setTimeout(next, 10));
        }
    };
    run().then(() => "", error => String(error?.message || error) || 'the download failed').then(error => {
        fetches.delete(id);
        text(error, size => _hailstone_http_ended(id, size));
    });
});
EM_JS(void, hailstone_http_abort, (int id), { Module['httpFetches']?.get(id)?.abort(); });

namespace hailstone::platform {
namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

struct Fetch {
    std::mutex mutex;
    std::condition_variable changed;
    bool answered = false;
    int status = 0;
    std::uint64_t total = 0;
    std::string url;
    std::deque<std::vector<std::byte>> pieces;
    std::size_t waiting = 0; // bytes of pieces
    bool ended = false;
    std::string error; // of an ended one; "" when it was read to the end
};

struct Fetches {
    std::mutex mutex;
    std::unordered_map<int, std::shared_ptr<Fetch>> by_id;
    emscripten::ProxyingQueue page;
};

Fetches& fetches() {
    static auto* all = new Fetches; // used by threads that outlive main
    return *all;
}

std::shared_ptr<Fetch> find_fetch(int id) {
    std::lock_guard lock(fetches().mutex);
    const auto it = fetches().by_id.find(id);
    return it == fetches().by_id.end() ? nullptr : it->second;
}

std::vector<std::byte>& page_buffer() {
    static auto* buffer = new std::vector<std::byte>; // the page's thread alone uses it
    return *buffer;
}

std::string page_text(int size) {
    return {reinterpret_cast<const char*>(page_buffer().data()), static_cast<std::size_t>(size)};
}

template <class F>
void update(int id, F&& change) {
    const auto fetch = find_fetch(id);
    if (!fetch) return;
    {
        std::lock_guard lock(fetch->mutex);
        change(*fetch);
    }
    fetch->changed.notify_all();
}

// A fetch the page has under way, ended there too when this goes.
class PageFetch {
public:
    explicit PageFetch(const std::string& url) {
        static std::atomic<int> last{0};
        id_ = ++last;
        {
            std::lock_guard lock(fetches().mutex);
            fetches().by_id.emplace(id_, fetch_);
        }
        on_page([id = id_, url] { hailstone_http_open(id, url.c_str()); });
    }
    PageFetch(const PageFetch&) = delete;
    PageFetch& operator=(const PageFetch&) = delete;
    ~PageFetch() {
        {
            std::lock_guard lock(fetches().mutex);
            fetches().by_id.erase(id_);
        }
        on_page([id = id_] { hailstone_http_abort(id); });
    }
    Fetch& operator*() const { return *fetch_; }

private:
    static void on_page(std::function<void()> work) {
        fetches().page.proxyAsync(emscripten_main_runtime_thread_id(), std::move(work));
    }
    int id_ = 0;
    std::shared_ptr<Fetch> fetch_ = std::make_shared<Fetch>();
};

} // namespace

// What the page calls (above), on its own thread.
extern "C" {
EMSCRIPTEN_KEEPALIVE std::byte* hailstone_http_buffer(int size) {
    page_buffer().resize(static_cast<std::size_t>(std::max(size, 1)));
    return page_buffer().data();
}
EMSCRIPTEN_KEEPALIVE void hailstone_http_answered(int id, int status, double total, int url_size) {
    update(id, [&](Fetch& f) {
        f.answered = true;
        f.status = status;
        f.total = total > 0 ? static_cast<std::uint64_t>(total) : 0;
        f.url = page_text(url_size);
    });
}
EMSCRIPTEN_KEEPALIVE void hailstone_http_received(int id, int size) {
    update(id, [&](Fetch& f) {
        f.pieces.emplace_back(page_buffer().begin(), page_buffer().begin() + size);
        f.waiting += static_cast<std::size_t>(size);
    });
}
EMSCRIPTEN_KEEPALIVE int hailstone_http_waiting(int id) {
    const auto fetch = find_fetch(id);
    if (!fetch) return 0;
    std::lock_guard lock(fetch->mutex);
    return static_cast<int>(fetch->waiting);
}
EMSCRIPTEN_KEEPALIVE void hailstone_http_ended(int id, int error_size) {
    update(id, [&](Fetch& f) {
        f.ended = true;
        f.error = page_text(error_size);
    });
}
}

bool http_available(std::string* why) {
    if (why) why->clear();
    return true; // a page served by something else than the gateway is found out by the first fetch
}

HttpGetResult http_get(const std::string& url, const HttpGetOptions& options,
                       const std::function<bool(std::span<const std::byte>)>& sink,
                       const std::function<bool(std::uint64_t, std::uint64_t)>& progress) {
    HttpGetResult r;
    const auto fail = [&r](std::string why) {
        r.error = std::move(why);
        return r;
    };
    if (!url.starts_with("https://")) return fail("not an https address");
    const PageFetch page(url);
    Fetch& f = *page;
    // The gateway connects and waits on the page's behalf, so its answer may take both times.
    const auto patience = std::chrono::seconds(std::max(1, options.connect_timeout_s) + std::max(1, options.stall_timeout_s));
    auto heard = Clock::now();
    bool started = false;
    std::uint64_t received = 0;
    for (;;) {
        std::vector<std::byte> piece;
        bool ended = false;
        {
            std::unique_lock lock(f.mutex);
            f.changed.wait_for(lock, 100ms, [&] { return (f.answered && !started) || !f.pieces.empty() || f.ended; });
            if (f.answered && !started) {
                started = true;
                heard = Clock::now();
                r.status = f.status;
                if (f.status < 200 || f.status > 299)
                    return fail("the server answered HTTP " + std::to_string(f.status));
                if (options.allow_url && !options.allow_url(f.url))
                    return fail("the download was sent to an address it may not come from");
                if (options.max_bytes && f.total > options.max_bytes) return fail("the answer is larger than allowed");
            }
            if (!f.pieces.empty()) {
                piece = std::move(f.pieces.front());
                f.pieces.pop_front();
                f.waiting -= piece.size();
                heard = Clock::now();
            } else if (f.ended) {
                if (!f.error.empty()) return fail(f.error);
                ended = true;
            }
        }
        if (options.cancelled && options.cancelled()) return fail("cancelled");
        if (ended) break;
        if (!piece.empty()) {
            received += piece.size();
            if (options.max_bytes && received > options.max_bytes) return fail("the answer is larger than allowed");
            if (!sink(piece)) return fail("cancelled");
        } else if (Clock::now() - heard > patience) {
            return fail("the download stalled");
        }
        if (progress && !progress(received, f.total)) return fail("cancelled"); // total is set once, before any piece
    }
    if (f.total && received != f.total) return fail("the answer ended early");
    r.ok = true;
    return r;
}

} // namespace hailstone::platform
