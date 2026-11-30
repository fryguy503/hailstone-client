// SPDX-License-Identifier: GPL-2.0-only
// The actors' post office (net/actor_bus.h). The matching and the call bookkeeping follow MacroQuest's src/routing
// (GPL-2.0, THIRD_PARTY.md).
#include "net/actor_bus.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <random>
#include <stdexcept>
#include <utility>

#include "core/byte_io.h"

namespace hailstone::net::actors {

namespace {

constexpr std::uint8_t kVersion = 1;

// The fields an address carries (the bits of its first byte).
enum : std::uint8_t {
    kUuid = 1u << 0,
    kPid = 1u << 1,
    kName = 1u << 2,
    kAccount = 1u << 3,
    kServer = 1u << 4,
    kCharacter = 1u << 5,
    kMailbox = 1u << 6,
};

char lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

void put_string(ByteWriter& w, const std::string& s) {
    const std::size_t n = std::min(s.size(), kMaxField);
    w.le(static_cast<std::uint16_t>(n));
    w.bytes(std::as_bytes(std::span(s.data(), n)));
}

std::string get_string(ByteReader& r) {
    const auto n = r.le<std::uint16_t>();
    if (n > kMaxField) throw std::out_of_range("field too long");
    const auto b = r.bytes(n);
    return std::string(reinterpret_cast<const char*>(b.data()), b.size());
}

void put_address(ByteWriter& w, const Address& a) {
    std::uint8_t flags = 0;
    if (a.uuid) flags |= kUuid;
    if (a.pid) flags |= kPid;
    if (a.name) flags |= kName;
    if (a.account) flags |= kAccount;
    if (a.server) flags |= kServer;
    if (a.character) flags |= kCharacter;
    if (a.mailbox) flags |= kMailbox;
    w.le(flags);
    if (a.uuid) put_string(w, *a.uuid);
    if (a.pid) w.le(*a.pid);
    if (a.name) put_string(w, *a.name);
    if (a.account) put_string(w, *a.account);
    if (a.server) put_string(w, *a.server);
    if (a.character) put_string(w, *a.character);
    if (a.mailbox) put_string(w, *a.mailbox);
}

Address get_address(ByteReader& r) {
    const auto flags = r.le<std::uint8_t>();
    if (flags & 0x80) throw std::out_of_range("unknown address field");
    Address a;
    if (flags & kUuid) a.uuid = get_string(r);
    if (flags & kPid) a.pid = r.le<std::uint32_t>();
    if (flags & kName) a.name = get_string(r);
    if (flags & kAccount) a.account = get_string(r);
    if (flags & kServer) a.server = get_string(r);
    if (flags & kCharacter) a.character = get_string(r);
    if (flags & kMailbox) a.mailbox = get_string(r);
    return a;
}

std::optional<std::string> nonempty(const std::string& s) {
    if (s.empty()) return std::nullopt;
    return s;
}

} // namespace

bool ci_equals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (lower(a[i]) != lower(b[i])) return false;
    return true;
}

bool ci_ends_with(std::string_view s, std::string_view suffix) {
    return s.size() >= suffix.size() && ci_equals(s.substr(s.size() - suffix.size()), suffix);
}

std::vector<std::byte> encode(const Envelope& e) {
    ByteWriter w;
    w.reserve(64 + (e.payload ? e.payload->size() : 0));
    w.le(kVersion);
    w.le(static_cast<std::uint8_t>(e.mode));
    w.le(e.status);
    w.le(e.sequence);
    put_address(w, e.to);
    put_address(w, e.from);
    w.le(static_cast<std::uint8_t>(e.payload ? 1 : 0));
    if (e.payload) {
        w.le(static_cast<std::uint32_t>(e.payload->size()));
        w.bytes(std::as_bytes(std::span(e.payload->data(), e.payload->size())));
    }
    return w.take();
}

std::optional<Envelope> decode(std::span<const std::byte> bytes) {
    if (bytes.size() > kMaxEnvelope) return std::nullopt;
    try {
        ByteReader r(bytes);
        if (r.le<std::uint8_t>() != kVersion) return std::nullopt;
        Envelope e;
        const auto mode = r.le<std::uint8_t>();
        if (mode > static_cast<std::uint8_t>(Mode::Reply)) return std::nullopt;
        e.mode = static_cast<Mode>(mode);
        e.status = r.le<std::int32_t>();
        e.sequence = r.le<std::uint32_t>();
        e.to = get_address(r);
        e.from = get_address(r);
        const auto has = r.le<std::uint8_t>();
        if (has > 1) return std::nullopt;
        if (has) {
            const auto n = r.le<std::uint32_t>();
            const auto b = r.bytes(n);
            e.payload = std::string(reinterpret_cast<const char*>(b.data()), b.size());
        }
        if (!r.empty()) return std::nullopt;
        return e;
    } catch (const std::out_of_range&) {
        return std::nullopt;
    }
}

bool is_recipient(const Address& to, const Identity& id) {
    // The container: a uuid must be this one, and a process id this process's (ServerPostOffice::IsRecipient's
    // Process case; a client here is always a process, never MQ's network peer).
    if (to.uuid && *to.uuid != id.uuid) return false;
    if (to.pid && *to.pid != id.pid) return false;
    // The address: an application's name matches no client; each client field given must match, any case.
    if (to.name) return false;
    if (to.account && !ci_equals(*to.account, id.account)) return false;
    if (to.server && !ci_equals(*to.server, id.server)) return false;
    if (to.character && !ci_equals(*to.character, id.character)) return false;
    return true;
}

std::string new_uuid() {
    std::random_device device;
    std::array<std::uint32_t, 4> bits{};
    for (auto& b : bits) b = device();
    // A random_device that is not random (some C libraries' fallback) still gives clients started apart in time
    // different ones.
    const auto now = static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    bits[0] ^= static_cast<std::uint32_t>(now);
    bits[1] ^= static_cast<std::uint32_t>(now >> 32);
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(32);
    for (std::uint32_t b : bits)
        for (int shift = 28; shift >= 0; shift -= 4) out.push_back(kHex[(b >> shift) & 0xf]);
    return out;
}

Bus::Bus(std::string uuid, std::uint32_t pid, std::unique_ptr<Network> network) : network_(std::move(network)) {
    self_.uuid = std::move(uuid);
    self_.pid = pid;
    if (network_) network_->announce(self_);
}

// Calls still waiting are dropped, not answered: what made them (the scripts) is gone first.
Bus::~Bus() = default;

void Bus::set_client(std::string account, std::string server, std::string character) {
    if (self_.account == account && self_.server == server && self_.character == character) return;
    self_.account = std::move(account);
    self_.server = std::move(server);
    self_.character = std::move(character);
    if (network_) network_->announce(self_);
}

bool Bus::add_mailbox(const std::string& name, Receive receive) {
    if (find_exact(name)) return false;
    boxes_.push_back({name, std::move(receive)});
    return true;
}

void Bus::remove_mailbox(const std::string& name) {
    std::erase_if(boxes_, [&](const Box& b) { return ci_equals(b.name, name); });
}

bool Bus::has_mailbox(const std::string& name) const { return find_exact(name) != nullptr; }

const Bus::Box* Bus::find_exact(std::string_view mailbox) const {
    for (const Box& b : boxes_)
        if (ci_equals(b.name, mailbox)) return &b;
    return nullptr;
}

void Bus::post(const std::string& from, const Address& to, std::string payload, ReplyFn on_reply,
               std::uint64_t owner) {
    Envelope e;
    e.to = to;
    e.from.uuid = self_.uuid;
    e.from.pid = self_.pid;
    e.from.account = nonempty(self_.account);
    e.from.server = nonempty(self_.server);
    e.from.character = nonempty(self_.character);
    if (!from.empty()) e.from.mailbox = from;
    if (++next_sequence_ == 0) ++next_sequence_;
    e.sequence = next_sequence_;
    e.payload = std::move(payload);
    if (on_reply) {
        e.mode = Mode::Call;
        calls_[e.sequence] = Call{std::move(on_reply), {}, owner};
        // A call from no mailbox has nowhere for its reply to come back to (MQActorAPI::SendToActor: "No dropbox
        // registered"); one past kMaxPendingCalls is Hailstone's limit.
        if (from.empty() || calls_.size() > kMaxPendingCalls) {
            fail(e, kRoutingFailed);
            return;
        }
    }
    route(std::move(e));
}

void Bus::reply(const std::string& from, const Envelope& message, std::string payload, int status) {
    // MQ sends a reply to a plain message too, and its sender drops it (no call waits on that sequence).
    if (message.mode != Mode::Call) return;
    Envelope r;
    r.to = message.from;
    r.from.uuid = self_.uuid;
    r.from.pid = self_.pid;
    r.from.account = nonempty(self_.account);
    r.from.server = nonempty(self_.server);
    r.from.character = nonempty(self_.character);
    if (!from.empty()) r.from.mailbox = from;
    r.mode = Mode::Reply;
    r.status = status;
    r.sequence = message.sequence;
    r.payload = std::move(payload);
    route(std::move(r));
}

void Bus::forget_calls(std::uint64_t owner) {
    std::erase_if(calls_, [owner](const auto& c) { return c.second.owner == owner; });
}

void Bus::fail(const Envelope& call, int status) {
    if (call.mode != Mode::Call) return;
    Envelope r;
    r.to = call.from;
    r.from.uuid = self_.uuid;
    r.from.pid = self_.pid;
    r.mode = Mode::Reply;
    r.status = status;
    r.sequence = call.sequence;
    route(std::move(r));
}

void Bus::queue(Envelope e) {
    inbox_.push_back(std::move(e));
    if (inbox_.size() > kMaxQueued) inbox_.pop_front();
}

void Bus::route(Envelope e) {
    const bool here = is_recipient(e.to, self_);
    std::vector<std::string> there;
    if (network_)
        for (const Identity& p : network_->peers())
            if (p.uuid != self_.uuid && is_recipient(e.to, p)) there.push_back(p.uuid);

    if (e.mode == Mode::Call) {
        const std::size_t count = (here ? 1 : 0) + there.size();
        if (count != 1) {
            fail(e, count == 0 ? kRoutingFailed : kAmbiguousRecipient);
            return;
        }
        if (auto it = calls_.find(e.sequence); it != calls_.end() && e.from.uuid == self_.uuid)
            it->second.to_uuid = here ? std::string() : there.front();
        if (here) queue(std::move(e));
        else network_->send(there.front(), encode(e));
        return;
    }
    if (!there.empty()) {
        // One post office by its uuid; several by one message to all, each checking the address itself.
        if (there.size() == 1) network_->send(there.front(), encode(e));
        else network_->send({}, encode(e));
    }
    if (here) queue(std::move(e));
}

void Bus::arrive(Envelope e) {
    if (e.mode == Mode::Reply) {
        auto it = calls_.find(e.sequence);
        if (it == calls_.end()) return; // no call waits (a reply to a plain message, or one forgotten)
        ReplyFn fn = std::move(it->second.fn);
        calls_.erase(it);
        fn(e.status, e);
        return;
    }
    // ClientPostOffice::OnIncomingMessage and PostOffice::DeliverTo: a call must find exactly one mailbox the
    // address ends with, and then the mailbox of that exact name; a plain message only the exact name.
    if (!e.to.mailbox) {
        fail(e, kRoutingFailed); // (MQ hands it to its pipe client, which drops it: a call there never hears back)
        return;
    }
    const std::string& mailbox = *e.to.mailbox;
    if (e.mode == Mode::Call) {
        const auto ends = std::count_if(boxes_.begin(), boxes_.end(),
                                        [&](const Box& b) { return ci_ends_with(b.name, mailbox); });
        if (ends != 1) {
            fail(e, ends == 0 ? kRoutingFailed : kAmbiguousRecipient);
            return;
        }
    }
    const Box* box = find_exact(mailbox);
    if (!box) {
        fail(e, kRoutingFailed);
        return;
    }
    Receive receive = box->receive; // (the receiver may remove its mailbox)
    receive(e);
}

void Bus::process() {
    if (network_) {
        network_->tick();
        for (const auto& bytes : network_->receive()) {
            auto e = decode(bytes);
            if (!e) continue;
            // A message to all comes to every post office: each keeps what its address matches. A reply or call
            // came by this one's uuid.
            if (!is_recipient(e->to, self_)) continue;
            queue(std::move(*e));
        }
        // Calls to a post office that is gone: ConnectionClosed (MQ's, when its pipe closes).
        const auto peers = network_->peers();
        for (auto it = calls_.begin(); it != calls_.end();) {
            const std::string& to = it->second.to_uuid;
            const bool gone = !to.empty() && std::none_of(peers.begin(), peers.end(),
                                                          [&](const Identity& p) { return p.uuid == to; });
            if (!gone) {
                ++it;
                continue;
            }
            Envelope r;
            r.mode = Mode::Reply;
            r.status = kConnectionClosed;
            r.sequence = it->first;
            r.from.uuid = to;
            ReplyFn fn = std::move(it->second.fn);
            it = calls_.erase(it);
            fn(kConnectionClosed, r);
        }
    }
    // What arrives while these are delivered (a handler's own sends) waits for the next process().
    std::deque<Envelope> now;
    now.swap(inbox_);
    for (auto& e : now) arrive(std::move(e));
}

} // namespace hailstone::net::actors
