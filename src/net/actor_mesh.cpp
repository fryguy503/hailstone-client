#include "net/actor_mesh.h"

#include <algorithm>
#include <charconv>
#include <condition_variable>
#include <deque>
#include <fstream>
#include <future>
#include <iterator>
#include <map>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

#include "core/log.h"
#include "core/loop_wake.h"
#include "core/path_utf8.h"
#include "platform/private_file.h"
#include "platform/process.h"
#include "platform/thread_name.h"
#include "platform/zmq_pubsub.h"

namespace hailstone::net::actors {

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

constexpr std::string_view kFirstLine = "hailstone-actors 1";
constexpr std::string_view kPeerSuffix = ".peer";
constexpr std::string_view kLockSuffix = ".lock";
constexpr std::size_t kMaxPresenceFile = 4096;
constexpr std::size_t kMaxReceivePerWake = 4096;
// A presence file that could not be written (a reader held it on Windows) is tried again this soon.
constexpr std::chrono::milliseconds kRetryWrite{100};

// A value as one line: a line break in it (none is expected in a name) ends it.
std::string one_line(std::string_view v) {
    const auto end = v.find_first_of("\r\n");
    return std::string(v.substr(0, std::min(end, kMaxField)));
}

template <class T> bool number(std::string_view text, T& out) {
    return !text.empty() && std::from_chars(text.data(), text.data() + text.size(), out).ec == std::errc{};
}

std::string topic_for(const std::string& uuid) { return uuid.empty() ? std::string("a") : "u" + uuid; }

} // namespace

std::string presence_text(const Presence& p) {
    std::string out(kFirstLine);
    out += "\nuuid=" + one_line(p.id.uuid);
    out += "\npid=" + std::to_string(p.id.pid);
    out += "\nport=" + std::to_string(p.port);
    out += "\naccount=" + one_line(p.id.account);
    out += "\nserver=" + one_line(p.id.server);
    out += "\ncharacter=" + one_line(p.id.character);
    out += "\n";
    return out;
}

std::optional<Presence> parse_presence(std::string_view text) {
    if (text.size() > kMaxPresenceFile) return std::nullopt;
    Presence p;
    bool first = true, have_port = false;
    while (!text.empty()) {
        const auto end = text.find('\n');
        std::string_view line = text.substr(0, end);
        text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (first) {
            if (line != kFirstLine) return std::nullopt;
            first = false;
            continue;
        }
        const auto eq = line.find('=');
        if (eq == std::string_view::npos) continue;
        const std::string_view key = line.substr(0, eq), value = line.substr(eq + 1);
        if (value.size() > kMaxField) return std::nullopt;
        if (key == "uuid") p.id.uuid = value;
        else if (key == "pid") number(value, p.id.pid);
        else if (key == "port") have_port = number(value, p.port) && p.port != 0;
        else if (key == "account") p.id.account = value;
        else if (key == "server") p.id.server = value;
        else if (key == "character") p.id.character = value;
    }
    if (first || p.id.uuid.empty() || !have_port) return std::nullopt;
    // The uuid names the files and the topic: only what new_uuid makes.
    for (char c : p.id.uuid)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return std::nullopt;
    return p;
}

struct MeshNetwork::State {
    MeshOptions options;
    platform::ZmqPubSub pubsub; // the thread's, but for wake()
    std::uint16_t port = 0;     // set before open() returns

    // Between the threads.
    std::mutex mutex;
    std::condition_variable changed; // something to receive, a scan done
    std::deque<std::pair<std::string, std::vector<std::byte>>> outgoing;
    std::optional<Identity> identity; // a new one to say
    bool stop = false;
    std::uint64_t scans_wanted = 0, scans_done = 0;
    std::deque<std::vector<std::byte>> incoming;
    std::vector<Identity> peers;

    // The thread's own.
    std::thread thread;
    Identity self;
    platform::HeldLock lock;
    bool presence_dirty = false;
    std::map<std::string, std::uint16_t> connected; // by uuid: the port subscribed to

    fs::path file(const std::string& uuid, std::string_view suffix) const {
        return options.dir / (uuid + std::string(suffix));
    }
    void run(std::promise<std::string> started);
    void take_identity(const Identity& id);
    void write_presence();
    std::vector<Identity> scan();
};

void MeshNetwork::State::take_identity(const Identity& id) {
    if (!self.uuid.empty() && id.uuid != self.uuid) {
        log::warn("actors: a post office's uuid cannot change");
        return;
    }
    if (self.uuid.empty()) {
        // The lock first: a .peer is only ever there while its .lock is held, so no other client takes a starting
        // one for gone.
        std::string why;
        if (!lock.take(file(id.uuid, kLockSuffix), why))
            log::warn("actors: the other clients will not see this one: {} {}", path_utf8(file(id.uuid, kLockSuffix)), why);
        pubsub.subscribe(topic_for({}));
        pubsub.subscribe(topic_for(id.uuid));
    }
    if (self == id) return;
    self = id;
    presence_dirty = true;
}

void MeshNetwork::State::write_presence() {
    if (self.uuid.empty() || !lock.held()) {
        presence_dirty = false;
        return;
    }
    const fs::path to = file(self.uuid, kPeerSuffix);
    fs::path tmp = to;
    tmp += ".tmp";
    std::error_code ec;
    fs::remove(tmp, ec);
    // Written whole beside it, then put in its place: a reader never sees half a file. A rename that fails (a reader
    // holds the file on Windows) is tried again soon.
    if (!platform::write_private_file(tmp, presence_text({self, port}))) return;
    fs::rename(tmp, to, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return;
    }
    presence_dirty = false;
}

std::vector<Identity> MeshNetwork::State::scan() {
    std::map<std::string, Presence> live;
    std::error_code ec;
    for (fs::directory_iterator it(options.dir, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path& path = it->path();
        if (path.extension() != fs::path(kPeerSuffix)) continue;
        std::error_code size_ec;
        if (!it->is_regular_file(size_ec) || it->file_size(size_ec) > kMaxPresenceFile) continue;
        std::string text;
        {
            std::ifstream in(path, std::ios::binary);
            text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        auto p = parse_presence(text);
        if (!p || p->id.uuid == self.uuid) continue;
        if (path.stem() != fs::path(p->id.uuid)) continue; // a file under another's name
        if (!platform::lock_file_held(file(p->id.uuid, kLockSuffix))) {
            // Its client is gone, crashed without removing its files: they go now.
            std::error_code rm;
            fs::remove(path, rm);
            fs::remove(file(p->id.uuid, kLockSuffix), rm);
            continue;
        }
        live[p->id.uuid] = std::move(*p);
    }
    // Subscriptions follow the live files: a new client, a new port, a client gone.
    for (auto it = connected.begin(); it != connected.end();) {
        auto p = live.find(it->first);
        if (p != live.end() && p->second.port == it->second) {
            ++it;
            continue;
        }
        pubsub.disconnect(options.host, it->second);
        it = connected.erase(it);
    }
    for (const auto& [uuid, p] : live)
        if (!connected.contains(uuid) && pubsub.connect(options.host, p.port)) connected[uuid] = p.port;
    std::vector<Identity> out;
    out.reserve(live.size());
    for (auto& [uuid, p] : live) out.push_back(std::move(p.id));
    return out;
}

void MeshNetwork::State::run(std::promise<std::string> started) {
    {
        std::string error;
        if (!pubsub.open(options.host, 0, kMaxEnvelope, error)) {
            pubsub.close();
            started.set_value(error.empty() ? std::string("cannot open the sockets") : error);
            return;
        }
        port = pubsub.port();
        started.set_value({});
    }
    try {
        auto next_scan = Clock::now();
        std::uint64_t scans_seen = 0;
        for (;;) {
            std::deque<std::pair<std::string, std::vector<std::byte>>> out;
            std::optional<Identity> id;
            std::uint64_t wanted = 0;
            {
                std::lock_guard g(mutex);
                if (stop) break;
                out.swap(outgoing);
                id.swap(identity);
                wanted = scans_wanted;
            }
            if (id) take_identity(*id);
            if (presence_dirty) write_presence();
            for (const auto& [topic, body] : out) pubsub.publish(topic, body);

            const auto now = Clock::now();
            if (now >= next_scan || wanted > scans_seen) {
                auto found = scan();
                next_scan = now + options.scan_every;
                scans_seen = wanted;
                {
                    std::lock_guard g(mutex);
                    peers = std::move(found);
                    scans_done = wanted;
                }
                changed.notify_all();
            }

            auto wait = std::chrono::duration_cast<std::chrono::milliseconds>(next_scan - Clock::now());
            if (presence_dirty) wait = std::min(wait, kRetryWrite);
            const int wait_ms = static_cast<int>(std::clamp<std::int64_t>(wait.count(), 1, options.scan_every.count()));
            auto got = pubsub.receive(kMaxReceivePerWake, wait_ms);
            if (got.empty()) continue;
            {
                std::lock_guard g(mutex);
                for (auto& m : got) incoming.push_back(std::move(m.body));
                while (incoming.size() > kMaxQueued) incoming.pop_front();
            }
            changed.notify_all();
            if (options.wake) options.wake->notify();
        }
    } catch (const std::exception& e) {
        log::warn("actors: the network thread stopped: {}", e.what());
    }
    // This client's files go: the .peer first, while the lock still says it is ours.
    if (!self.uuid.empty()) {
        std::error_code ec;
        fs::remove(file(self.uuid, kPeerSuffix), ec);
    }
    lock.release();
    pubsub.close();
}

MeshNetwork::MeshNetwork() : state_(std::make_unique<State>()) {}

std::unique_ptr<MeshNetwork> MeshNetwork::open(MeshOptions options, std::string& error) {
    std::unique_ptr<MeshNetwork> mesh(new MeshNetwork());
    State& s = *mesh->state_;
    s.options = std::move(options);
    std::error_code ec;
    fs::create_directories(s.options.dir, ec);
    if (ec) {
        error = "cannot make " + path_utf8(s.options.dir) + ": " + ec.message();
        return nullptr;
    }
    std::promise<std::string> started;
    auto result = started.get_future();
    s.thread = std::thread([&s, p = std::move(started)]() mutable {
        platform::name_thread("actor mesh");
        s.run(std::move(p));
    });
    error = result.get();
    if (!error.empty()) {
        s.thread.join();
        return nullptr;
    }
    return mesh;
}

MeshNetwork::~MeshNetwork() {
    State& s = *state_;
    {
        std::lock_guard g(s.mutex);
        s.stop = true;
    }
    s.pubsub.wake();
    if (s.thread.joinable()) s.thread.join();
}

std::uint16_t MeshNetwork::port() const { return state_->port; }

void MeshNetwork::announce(const Identity& self) {
    {
        std::lock_guard g(state_->mutex);
        state_->identity = self;
    }
    state_->pubsub.wake();
}

std::vector<Identity> MeshNetwork::peers() const {
    std::lock_guard g(state_->mutex);
    return state_->peers;
}

void MeshNetwork::send(const std::string& uuid, std::vector<std::byte> bytes) {
    {
        std::lock_guard g(state_->mutex);
        state_->outgoing.emplace_back(topic_for(uuid), std::move(bytes));
        while (state_->outgoing.size() > kMaxQueued) state_->outgoing.pop_front();
    }
    state_->pubsub.wake();
}

std::vector<std::vector<std::byte>> MeshNetwork::receive() {
    std::deque<std::vector<std::byte>> got;
    {
        std::lock_guard g(state_->mutex);
        got.swap(state_->incoming);
    }
    return {std::make_move_iterator(got.begin()), std::make_move_iterator(got.end())};
}

void MeshNetwork::wait(int wait_ms) {
    std::unique_lock g(state_->mutex);
    state_->changed.wait_for(g, std::chrono::milliseconds(wait_ms), [&] { return !state_->incoming.empty(); });
}

bool MeshNetwork::scan_now(int wait_ms) {
    State& s = *state_;
    std::uint64_t target = 0;
    {
        std::lock_guard g(s.mutex);
        target = ++s.scans_wanted;
    }
    s.pubsub.wake();
    std::unique_lock g(s.mutex);
    return s.changed.wait_for(g, std::chrono::milliseconds(wait_ms), [&] { return s.scans_done >= target; });
}

} // namespace hailstone::net::actors
