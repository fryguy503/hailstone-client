#pragma once

// The content feed, the client's side (docs/protocol/content-feed.md; the packets are net/content_feed_packets.h).
// An extension past RoF2, used only with a world whose OP_HailstoneHandshake carried kCapContentFeed.
//
// ContentStore is every row the server has fed, with the content set and version they are at: what the cache file
// servers/<profile>/content/feed.bin holds, and what GameConnection lays over the tables read from the game folder.
// ContentFeed fetches one transfer (what changed since the version the store holds) over whichever stream it is
// given, the world's at a login and the zone's in game, and hands back its body checked whole. It asks at most 16
// pieces a request and keeps at most 32 asked for and not yet here, so a full copy of the content neither floods the
// server's unpaced sender nor the session's receive queue. Both streams are reliable and in order, so a piece that
// is late is behind the others, not lost: only when nothing of the transfer comes for a while is what is outstanding
// asked for again (a request the server's meter dropped), and a transfer that stops ends as Failed: the caller goes
// on with what it holds.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "net/content_feed_packets.h"
#include "net/packet.h"

namespace hailstone::net {

// A row's key read as the feed writes it: plain decimal numbers, one ("<id>") or two joined by ':'
// ("<type>:<id>"). nullopt for anything else (a sign, a space, an empty part, a number past 32 bits).
std::optional<std::uint32_t> content_key_id(std::string_view key);
std::optional<std::pair<std::uint32_t, std::uint32_t>> content_key_pair(std::string_view key);

class ContentStore {
public:
    using Key = std::pair<std::uint8_t, std::string>; // domain, the row's key
    using Rows = std::map<Key, std::string>;          // in the order rows are applied: by domain, then key

    std::uint64_t set() const { return set_; }
    std::uint32_t version() const { return version_; }
    const Rows& rows() const { return rows_; }
    bool empty() const { return set_ == 0 && version_ == 0 && rows_.empty(); }
    void clear();

    // Whether `body` continues what this holds: a copy from version 0 always does, a change only for the same set
    // and a range that has this version in it.
    bool fits(const ContentBody& body) const;
    // Takes the body in: a copy from version 0 replaces every row, a change upserts and deletes. The store is then
    // at the body's set and its `to`. The caller checks fits() first.
    void apply(const ContentBody& body);

    // The cache file's bytes: {u32 magic 'HSCC'; u16 format 1; u16 reserved 0; u64 set; u32 version; u32 row count;
    // u64 bytes of rows; u32 CRC-32 of the 32 bytes before it and of the rows; u32 reserved 0}, then per row
    // {u8 domain; u8 reserved 0; u16 key length; key; u32 payload length; payload}. `sealed` false leaves the CRC
    // for seal(), so a large cache is summed on the file thread and not on the frame.
    std::string encode(bool sealed = true) const;
    static void seal(std::string& bytes);
    // nullopt for a file that is cut short, has bytes left over, fails its CRC, or is of another format: such a file
    // is no cache.
    static std::optional<ContentStore> decode(std::string_view bytes);
    // The set and version a cache file's first kContentCacheHeaderSize bytes name, without its rows: nullopt for a
    // short header, another format's, or a file of `file_size` bytes that is not the length the header says (cut
    // short). Not checked against the CRC, which takes the whole file; decode() does.
    static std::optional<std::pair<std::uint64_t, std::uint32_t>> peek(std::string_view head, std::uint64_t file_size);

private:
    std::uint64_t set_ = 0;
    std::uint32_t version_ = 0;
    Rows rows_;
};

inline constexpr std::uint32_t kContentCacheMagic = 0x43435348; // "HSCC" on disk
inline constexpr std::uint16_t kContentCacheFormat = 1;
inline constexpr std::size_t kContentCacheHeaderSize = 40;

class ContentFeed {
public:
    using Clock = std::chrono::steady_clock;
    using Send = std::function<void(AppPacket)>;

    // Idle: nothing asked. Asking: the first request is out and the transfer's size is not known yet. Fetching: its
    // pieces are coming. Ready: the body is here (take_body). Current: the server said the client is up to date.
    // Failed: no answer, or a transfer that kept failing (error()).
    enum class State { Idle, Asking, Fetching, Ready, Current, Failed };

    static constexpr std::uint32_t kWindow = 32; // pieces asked for and not yet here, at most
    // The first request again when no answer came, and how often before giving up.
    static constexpr std::chrono::seconds kAskRetry{5};
    static constexpr int kAskTries = 3;
    // The pieces outstanding again when none of the transfer came for this long, and how often one piece at most;
    // and the longest silence before the fetch ends as failed. The wait is longer on a slow link: twice the longest
    // gap seen between two pieces, up to kPieceRetryMost, so pieces that are only queued are not sent twice.
    static constexpr std::chrono::seconds kPieceRetry{3};
    static constexpr std::chrono::seconds kPieceRetryMost{10};
    static constexpr int kPieceRetries = 5;
    static constexpr std::chrono::seconds kStall{30};
    // How often one fetch starts over (a restart from the server, a transfer that does not check out).
    static constexpr int kRestarts = 5;

    // Asks for what changed since `have_version` of set `have_set` (0, 0: holding nothing).
    void start(Send send, std::uint64_t have_set, std::uint32_t have_version, Clock::time_point now);
    // A piece, restart or current reply from the stream start() was given. A notice is the caller's.
    void handle(const ContentPacket& packet, Clock::time_point now);
    // The timers.
    void update(Clock::time_point now);
    // Drops the fetch (its stream is gone): Idle.
    void cancel();

    State state() const { return state_; }
    bool active() const { return state_ == State::Asking || state_ == State::Fetching; }
    // Ready's body, once; the feed is Idle after.
    std::optional<ContentBody> take_body();
    // Current's set and version, as the server gave them.
    std::uint64_t current_set() const { return current_set_; }
    std::uint32_t current_version() const { return current_version_; }
    // Set once when the server said the set this client holds is not its own: the caller drops its rows (the feed
    // already asks again from nothing).
    bool take_set_changed() { return std::exchange(set_changed_, false); }
    const std::string& error() const { return error_; }

    // For a status line and its bar.
    std::string status() const;
    float progress() const;
    std::uint32_t pieces() const { return transfer_ ? transfer_->pieces : 0; }
    std::uint32_t pieces_received() const { return received_; }
    // Pieces asked for and not yet here (tests: never above kWindow).
    std::uint32_t outstanding() const { return asked_ - received_; }

private:
    void ask_first(Clock::time_point now);
    void ask_more();
    void request(std::uint32_t first, std::uint32_t count);
    void begin_transfer(const ContentHeader& header, Clock::time_point now);
    void restart(bool from_nothing, std::string_view why, Clock::time_point now);
    void finish(Clock::time_point now);
    void heard(Clock::time_point now);
    Clock::duration retry_wait() const;
    void fail(std::string message);
    bool fits(std::uint64_t set, std::uint32_t from, std::uint32_t to) const;

    Send send_;
    State state_ = State::Idle;
    std::uint64_t have_set_ = 0;     // what the caller holds
    std::uint32_t have_version_ = 0;
    std::uint32_t ask_version_ = 0;  // the have version the requests carry: have_version_, or 0 after a bad transfer
    std::optional<ContentHeader> transfer_; // the transfer being fetched (its piece field unused)
    std::vector<std::vector<std::byte>> pieces_;
    std::vector<bool> here_;
    std::vector<std::uint8_t> retries_; // how often each piece was asked for again
    std::uint32_t next_ = 0;     // the first piece not asked for yet
    std::uint32_t asked_ = 0;    // == next_
    std::uint32_t received_ = 0;
    Clock::time_point first_asked_{};
    Clock::time_point last_heard_{}; // the last piece of this transfer, one sent twice too: the link is alive
    Clock::time_point last_asked_{}; // last_heard_, or the last time the outstanding pieces were asked for again
    Clock::duration slowest_{};      // the longest gap between two pieces so far
    int tries_ = 0, restarts_ = 0;
    std::optional<ContentBody> body_;
    std::uint64_t current_set_ = 0;
    std::uint32_t current_version_ = 0;
    bool set_changed_ = false;
    std::string error_;
};

} // namespace hailstone::net
