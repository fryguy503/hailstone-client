// SPDX-License-Identifier: GPL-2.0-only
#pragma once

// Actors: MacroQuest's post office for messages between scripts (MQ's src/routing, its Lua `actors` module), here
// without MQ's launcher. Each client is a post office with mailboxes ("lua:<script>[:<name>]"); a message goes to an
// address, and every client and mailbox the address matches gets it (an address that leaves a field out matches every
// value of it, so one send is both a tell and a broadcast). A message sent with a reply callback is a call: it must
// match exactly one mailbox, and its reply, or the reason there is none (ResponseStatus), comes back to the callback.
//
// The other clients are reached through a Network (net/actor_mesh.h: every client on the machine, peer to peer);
// without one, only the mailboxes of this client. docs/plugins.md "Actors".
//
// Ported in part from MacroQuest (GPL-2.0, THIRD_PARTY.md): ServerPostOffice::IsRecipient's matching, the
// PostOffice's call/reply bookkeeping and ClientPostOffice's mailbox checks. The wire format is Hailstone's own.

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace hailstone::net::actors {

// What a reply's status says when there is no reply (MQ's postoffice::ResponseStatus, the Lua ResponseStatus table).
inline constexpr int kConnectionClosed = -1;  // the client a call went to is gone
inline constexpr int kNoConnection = -2;      // (MQ: no pipe to its launcher; not used here)
inline constexpr int kRoutingFailed = -3;     // nothing has the address
inline constexpr int kAmbiguousRecipient = -4; // a call matched more than one mailbox

enum class Mode : std::uint8_t { Message = 0, Call = 1, Reply = 2 }; // MQRequestMode

// Limits of the wire format (Hailstone's): a name or field, and a whole envelope.
inline constexpr std::size_t kMaxField = 1024;
inline constexpr std::size_t kMaxEnvelope = (std::size_t{16} << 20) + (std::size_t{64} << 10);
// Calls waiting for their reply, per post office: past it a new call fails at once (kRoutingFailed). MQ keeps them
// without a bound (its "TODO: handle timeouts").
inline constexpr std::size_t kMaxPendingCalls = 10000;
// Messages queued for this client's mailboxes before process() delivers them; past it the oldest go.
inline constexpr std::size_t kMaxQueued = 10000;

// An address, or a sender's return address (MQ's proto Address). A field left out matches every value.
struct Address {
    std::optional<std::string> uuid;   // one post office
    std::optional<std::uint32_t> pid;  // one process
    std::optional<std::string> name;   // an external application's name (MQ's launcher); no client has one
    std::optional<std::string> account, server, character;
    std::optional<std::string> mailbox; // matched exactly (any case); a call also checks it as a suffix
    bool operator==(const Address&) const = default;
};

// A post office: one client.
struct Identity {
    std::string uuid;
    std::uint32_t pid = 0;
    std::string account, server, character;
    bool operator==(const Identity&) const = default;
};

struct Envelope {
    Address to, from;
    Mode mode = Mode::Message;
    std::int32_t status = 0;
    std::uint32_t sequence = 0;
    std::optional<std::string> payload;
    bool operator==(const Envelope&) const = default;
};

std::vector<std::byte> encode(const Envelope& e);
// nullopt for bytes that are not an envelope (short, too long, a field past kMaxField, a bad mode).
std::optional<Envelope> decode(std::span<const std::byte> bytes);

// Whether a post office is one the address goes to (MQ's ServerPostOffice::IsRecipient, for a client identity: an
// address naming an application, `name`, matches no client).
bool is_recipient(const Address& to, const Identity& id);

// ASCII case-insensitive equality and suffix (MQ's ci_equals / ci_ends_with).
bool ci_equals(std::string_view a, std::string_view b);
bool ci_ends_with(std::string_view s, std::string_view suffix);

// How a post office reaches the others (net/actor_mesh.h). Called on the main thread only.
class Network {
public:
    virtual ~Network() = default;
    // This post office's identity, again when its account, server or character changed.
    virtual void announce(const Identity& self) = 0;
    // Keeps the network up: presence, connections. Called once per process().
    virtual void tick() = 0;
    // The other post offices known now.
    virtual std::vector<Identity> peers() const = 0;
    // To one post office by uuid, or to every one ("").
    virtual void send(const std::string& uuid, std::vector<std::byte> bytes) = 0;
    // What arrived since the last call.
    virtual std::vector<std::vector<std::byte>> receive() = 0;
};

class Bus {
public:
    using Receive = std::function<void(const Envelope&)>;
    // A call's reply (status 0, or the replier's), or why there is none (k* above, with no payload).
    using ReplyFn = std::function<void(int status, const Envelope&)>;

    // `uuid`: this post office's, made by the caller (new_uuid()); `network` may be null (this client only).
    Bus(std::string uuid, std::uint32_t pid, std::unique_ptr<Network> network = nullptr);
    ~Bus();
    Bus(const Bus&) = delete;
    Bus& operator=(const Bus&) = delete;

    const Identity& self() const { return self_; }
    // The client's account, server and character (empty: unknown yet); the others learn a change.
    void set_client(std::string account, std::string server, std::string character);
    bool networked() const { return network_ != nullptr; }

    // A mailbox, its name unique in any case; false when one has it already. Its messages come to `receive` from
    // process(), never from inside post().
    bool add_mailbox(const std::string& name, Receive receive);
    void remove_mailbox(const std::string& name);
    bool has_mailbox(const std::string& name) const;

    // Sends `payload` from mailbox `from` ("" for none) to `to`. With `on_reply` it is a call (Mode::Call) whose
    // reply comes to on_reply from process(): a call from no mailbox fails at once with kRoutingFailed, as MQ's.
    // `owner` tags the call for forget_calls.
    void post(const std::string& from, const Address& to, std::string payload, ReplyFn on_reply = nullptr,
              std::uint64_t owner = 0);
    // Replies to a call `message` (received in mailbox `from`); a message that is not a call has no reply.
    void reply(const std::string& from, const Envelope& message, std::string payload, int status = 0);
    // Drops the calls `owner` waits on: their callbacks are not called.
    void forget_calls(std::uint64_t owner);

    // Takes what the network brought and delivers what is queued: mailboxes' messages, then replies.
    void process();

    std::size_t pending_calls() const { return calls_.size(); }

private:
    struct Call {
        ReplyFn fn;
        std::string to_uuid; // the post office it went to ("" for this one)
        std::uint64_t owner = 0;
    };
    struct Box {
        std::string name;
        Receive receive;
    };

    void route(Envelope e);                     // an envelope posted here, out to where it goes
    void arrive(Envelope e);                    // an envelope for this post office
    void fail(const Envelope& call, int status); // a call that cannot go on: its reply, with `status`
    const Box* find_exact(std::string_view mailbox) const;
    void queue(Envelope e);

    Identity self_;
    std::unique_ptr<Network> network_;
    std::vector<Box> boxes_;
    std::map<std::uint32_t, Call> calls_;
    std::deque<Envelope> inbox_;
    std::uint32_t next_sequence_ = 0;
};

// 128 random bits as 32 hexadecimal digits: a post office's uuid.
std::string new_uuid();

} // namespace hailstone::net::actors
