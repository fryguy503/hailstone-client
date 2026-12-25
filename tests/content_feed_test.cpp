// The content feed's client side (net/content_feed.h, net/game_connection_content.cpp; docs/protocol/content-feed.md):
// the transfer state machine against a server in memory, the cache file, the rows over each store, and the feed on a
// connection to the mock server, with and without the handshake that turns it on. The packets' layouts are pinned
// in net_packets_test.cpp.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include "app/lua_ui_windows.h"
#include "app/stats_ui.h"
#include "core/atomic_file.h"
#include "core/file_writer.h"
#include "core/game_dir.h"
#include "fellowship_fixture.h"
#include "fuzz_support.h"
#include "game/eq_strings.h"
#include "game/mechanics/character.h"
#include "game/mechanics/character_sheet.h"
#include "game/mechanics/tables.h"
#include "game/spells.h"
#include "game/zone_names.h"
#include "manual_clock.h"
#include "mock_server/harness.h"
#include "game/alt_adv.h"
#include "net/aa_packets.h"
#include "net/content_feed.h"
#include "net/content_feed_packets.h"
#include "net/fellowship_packets.h"
#include "net/handshake_packets.h"
#include "net/session_packets.h"
#include "net/settings_packets.h"
#include "plugin/policy.h"
#include "scratch_dir.h"
#include "server_files_fixture.h"

namespace fs = std::filesystem;
using namespace hailstone;
using namespace hailstone::net;
using namespace hailstone::test;

namespace {

constexpr std::uint64_t kSet = 0x0123456789abcdefull;
constexpr std::uint64_t kOtherSet = 0x0fedcba987654321ull;
constexpr std::uint8_t kStrings = 1, kSpells = 2, kBaseData = 3, kSkillCaps = 4, kZones = 5, kPolicy = 6, kKitCategories = 7;

// A spells_us.txt line of RoF2's 237 fields: the id, the name, and zeros.
std::string spell_line(std::uint32_t id, const std::string& name) {
    std::string line = std::to_string(id) + "^" + name;
    for (int i = 2; i < 237; ++i) line += "^0";
    return line;
}

// A skill caps row's payload: {u16 count; count x u16 cap}.
std::string caps_payload(const std::vector<std::uint16_t>& caps) {
    ByteWriter w;
    w.le(static_cast<std::uint16_t>(caps.size()));
    for (auto c : caps) w.le(c);
    const auto bytes = w.take();
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

// Bytes zlib cannot shrink, so a transfer of them has as many pieces as its size says.
std::string noise(std::size_t n, std::uint32_t seed) {
    std::mt19937 rng(seed);
    std::string out(n, '\0');
    for (char& c : out) c = static_cast<char>(rng() & 0xff);
    return out;
}

// World's side of the feed, in memory: the journal of rows with the version each last changed at (a deleted one
// stays as a tombstone), transfers built from it and kept, and the answers of the protocol.
struct FakeFeed {
    std::uint64_t set = kSet;
    std::uint32_t version = 0;
    struct Row {
        std::uint32_t version = 0;
        std::optional<std::string> payload; // nullopt: deleted
    };
    std::map<ContentStore::Key, Row> rows;
    std::map<ContentStore::Key, std::optional<std::string>> pending;

    bool answer = true;
    int damage = 0;             // this many of the next transfers built have a byte flipped
    int restart_pieces = 0;     // this many of the next requests for more pieces get a restart (the transfer is gone)
    bool twice = false;         // every piece is sent two times
    std::set<std::size_t> drop; // requests (1, 2 ... as they come) left unanswered
    std::deque<AppPacket> replies;
    std::vector<ContentRequest> requests;
    std::size_t transfers_built = 0;

    struct Transfer {
        ContentHeader header;
        std::vector<std::byte> bytes;
    };
    std::map<std::pair<std::uint32_t, std::uint32_t>, Transfer> kept; // by (from, to)

    void upsert(std::uint8_t domain, const std::string& key, const std::string& payload) { pending[{domain, key}] = payload; }
    void erase(std::uint8_t domain, const std::string& key) { pending[{domain, key}] = std::nullopt; }
    // "#content apply": what was edited gets the next version.
    void apply() {
        ++version;
        for (auto& [key, payload] : pending) rows[key] = Row{version, std::move(payload)};
        pending.clear();
    }

    ContentBody body(std::uint32_t from) const {
        ContentBody b{.set = set, .from = from, .to = version, .records = {}};
        for (const auto& [key, row] : rows) { // the map's order is by domain
            if (row.version <= from) continue;
            if (from == 0 && !row.payload) continue; // a whole copy has no deletes
            b.records.push_back({.domain = key.first, .op = row.payload ? kContentUpsert : kContentDelete, .key = key.second,
                                 .payload = row.payload.value_or(std::string())});
        }
        return b;
    }

    ContentHeader header(ContentKind kind) const { return ContentHeader{.kind = kind, .set = set, .to = version}; }
    AppPacket notice() const { return encode(header(ContentKind::Notice)); }

    const Transfer& build(std::uint32_t from) {
        const auto raw = encode_content_body(body(from));
        auto packed = deflate_content(raw);
        if (damage > 0) {
            --damage;
            packed[packed.size() / 2] ^= std::byte{0x40};
        }
        Transfer t;
        t.header = ContentHeader{.kind = ContentKind::Piece, .set = set, .from = from, .to = version, .piece = 0,
                                 .pieces = content_piece_count(static_cast<std::uint32_t>(packed.size())),
                                 .total_size = static_cast<std::uint32_t>(packed.size()),
                                 .raw_size = static_cast<std::uint32_t>(raw.size())};
        t.bytes = std::move(packed);
        ++transfers_built;
        return kept[{from, version}] = std::move(t);
    }

    void receive(const AppPacket& p) {
        const auto r = decode_content_request(p);
        REQUIRE(r);
        requests.push_back(*r);
        if (!answer || drop.contains(requests.size())) return;
        // The server's reading of a request (docs/hailstorm/content-feed.md "How the server reads a request").
        auto restart = [&] { replies.push_back(encode(header(ContentKind::Restart))); };
        if (r->have_version != 0 && r->have_set != set) return restart(); // the set matters only with a version
        const std::uint32_t to = r->want_version ? r->want_version : version;
        if (to > version) return restart();
        if (r->have_version == to) {
            replies.push_back(encode(header(ContentKind::Current)));
            return;
        }
        // A client ahead of the server (the database was put back under the same set) gets the whole copy.
        const std::uint32_t from = r->have_version > to ? 0 : r->have_version;
        const Transfer* t = nullptr;
        if (r->want_version == 0) {
            t = &build(from);
        } else {
            const auto found = kept.find({from, to});
            if (found == kept.end() || restart_pieces > 0) {
                if (restart_pieces > 0) --restart_pieces;
                return restart();
            }
            t = &found->second;
        }
        if (r->first_piece >= t->header.pieces) return restart();
        for (std::uint32_t i = r->first_piece; i < r->first_piece + r->piece_count && i < t->header.pieces; ++i) {
            ContentHeader h = t->header;
            h.piece = i;
            const auto length = content_piece_length(h.total_size, i);
            const std::span<const std::byte> bytes(t->bytes.data() + std::size_t{i} * kContentPieceSize, length);
            replies.push_back(encode(h, bytes));
            if (twice) replies.push_back(encode(h, bytes));
        }
    }
};

struct Run {
    ContentFeed::State state = ContentFeed::State::Idle;
    std::optional<ContentBody> body;
    std::uint32_t most_outstanding = 0;
    bool set_changed = false;
    std::string error;
    std::chrono::seconds waited{0};
};

// Runs one fetch against the fake server until it ends, a second of the feed's clock at a time while nothing comes.
Run drive(FakeFeed& server, std::uint64_t have_set, std::uint32_t have_version) {
    ContentFeed feed;
    auto now = ContentFeed::Clock::now();
    Run run;
    feed.start([&](AppPacket p) { server.receive(p); }, have_set, have_version, now);
    for (int steps = 0; feed.active() && steps < 100000; ++steps) {
        run.most_outstanding = std::max(run.most_outstanding, feed.outstanding());
        if (server.replies.empty()) {
            now += std::chrono::seconds(1);
            run.waited += std::chrono::seconds(1);
            feed.update(now);
            continue;
        }
        const auto p = server.replies.front();
        server.replies.pop_front();
        const auto reply = decode_content(p);
        REQUIRE(reply);
        feed.handle(*reply, now);
        run.set_changed |= feed.take_set_changed();
    }
    run.state = feed.state();
    run.error = feed.error();
    run.body = feed.take_body();
    return run;
}

// Content of every domain, small enough for one piece.
void small_content(FakeFeed& f) {
    f.upsert(kStrings, "6:40", "Fed description");
    f.upsert(kStrings, "6:99", "A row the file lacks");
    f.upsert(kSpells, "13", spell_line(13, "Fed Heal"));
    f.upsert(kSpells, "20000", spell_line(20000, "Brand New"));
    f.upsert(kBaseData, "10:1", "10^1^777.5^1^2^3^4^5^6^7");
    f.upsert(kSkillCaps, "1:0", caps_payload({0, 5, 10, 15, 20, 25, 30, 35, 40, 45, 99}));
    f.upsert(kZones, "2", "qeynos2^Fed Qeynos^3");
    f.upsert(kZones, "9999", "newzone^A New Zone^7");
    f.apply();
}

// Enough incompressible rows for about a hundred pieces.
void large_content(FakeFeed& f) {
    for (std::uint32_t i = 0; i < 64; ++i) f.upsert(kStrings, "1:" + std::to_string(i), noise(50000, i + 1));
    f.apply();
}

struct ClearZoneNames { // game/zone_names.h's rows are the process's
    ~ClearZoneNames() { game::clear_zone_name_overrides(); }
};

} // namespace

// ---------------------------------------------------------------- the transfer state machine

TEST_CASE("content feed: a whole copy comes in pieces, at most 16 a request and 32 outstanding") {
    FakeFeed server;
    large_content(server);
    Run run = drive(server, 0, 0);
    REQUIRE(run.state == ContentFeed::State::Ready);
    REQUIRE(run.body);
    CHECK(run.body->set == kSet);
    CHECK(run.body->from == 0);
    CHECK(run.body->to == 1);
    CHECK(run.body->records.size() == 64);
    CHECK(run.body->records[0].key == "1:0");
    CHECK(run.body->records[0].payload == noise(50000, 1));
    CHECK(run.waited == std::chrono::seconds(0)); // nothing was asked for twice

    const auto pieces = server.kept.at({0, 1}).header.pieces;
    REQUIRE(pieces > 64); // (the test's premise: several windows' worth)
    // The first request names no transfer; those after it name the one being fetched.
    REQUIRE(server.requests.size() > 2);
    CHECK(server.requests[0].have_set == 0);
    CHECK(server.requests[0].have_version == 0);
    CHECK(server.requests[0].want_version == 0);
    CHECK(server.requests[0].first_piece == 0);
    CHECK(server.requests[0].piece_count == 16);
    std::vector<bool> asked(pieces, false);
    for (std::size_t i = 0; i < server.requests.size(); ++i) {
        const auto& r = server.requests[i];
        CHECK(r.piece_count >= 1);
        CHECK(r.piece_count <= 16);
        if (i > 0) CHECK(r.want_version == 1);
        for (std::uint32_t n = r.first_piece; n < r.first_piece + r.piece_count && n < pieces; ++n) {
            CHECK_FALSE(asked[n]); // each piece once
            asked[n] = true;
        }
    }
    CHECK(std::all_of(asked.begin(), asked.end(), [](bool b) { return b; }));
    CHECK(run.most_outstanding == ContentFeed::kWindow); // the window is used, and never passed
}

TEST_CASE("content feed: a client that holds a version gets what changed since") {
    FakeFeed server;
    small_content(server); // version 1
    server.upsert(kStrings, "6:40", "Changed");
    server.erase(kStrings, "6:99");
    server.apply(); // version 2
    Run run = drive(server, kSet, 1);
    REQUIRE(run.state == ContentFeed::State::Ready);
    REQUIRE(run.body);
    CHECK(run.body->from == 1);
    CHECK(run.body->to == 2);
    REQUIRE(run.body->records.size() == 2);
    CHECK(run.body->records[0] == ContentRecord{.domain = kStrings, .op = kContentUpsert, .key = "6:40", .payload = "Changed"});
    CHECK(run.body->records[1] == ContentRecord{.domain = kStrings, .op = kContentDelete, .key = "6:99", .payload = ""});
    REQUIRE(server.requests.size() == 1); // one piece: nothing more to ask
    CHECK(server.requests[0].have_set == kSet);
    CHECK(server.requests[0].have_version == 1);
    CHECK_FALSE(run.set_changed);
}

TEST_CASE("content feed: a client ahead of the server gets the whole copy, which fits any client") {
    FakeFeed server;
    small_content(server); // the database was put back: version 1 again, under the same set
    Run run = drive(server, kSet, 5);
    REQUIRE(run.state == ContentFeed::State::Ready);
    REQUIRE(run.body);
    CHECK(run.body->from == 0);
    CHECK(run.body->to == 1);
    CHECK(run.body->records.size() == 8);
    CHECK_FALSE(run.set_changed);
    ContentStore store;
    ContentBody ahead{.set = kSet, .from = 0, .to = 5, .records = {{.domain = kStrings, .op = kContentUpsert, .key = "1:1", .payload = "x"}}};
    store.apply(ahead);
    REQUIRE(store.fits(*run.body));
    store.apply(*run.body);
    CHECK(store.version() == 1);
    CHECK(store.rows().size() == 8);
}

TEST_CASE("content feed: 'current' ends the fetch with nothing to apply") {
    FakeFeed server;
    small_content(server);
    ContentFeed feed;
    const auto now = ContentFeed::Clock::now();
    feed.start([&](AppPacket p) { server.receive(p); }, kSet, 1, now);
    REQUIRE(server.replies.size() == 1);
    feed.handle(*decode_content(server.replies.front()), now);
    CHECK(feed.state() == ContentFeed::State::Current);
    CHECK(feed.current_set() == kSet);
    CHECK(feed.current_version() == 1);
    CHECK_FALSE(feed.take_body());
    CHECK(server.requests.size() == 1);
}

TEST_CASE("content feed: a restart for a transfer the server no longer keeps starts again from the first request") {
    FakeFeed server;
    large_content(server);
    server.restart_pieces = 1;
    Run run = drive(server, 0, 0);
    REQUIRE(run.state == ContentFeed::State::Ready);
    REQUIRE(run.body);
    CHECK(run.body->records.size() == 64);
    // After the restart: a request that names no transfer again.
    int firsts = 0;
    for (const auto& r : server.requests)
        if (r.want_version == 0) {
            ++firsts;
            CHECK(r.first_piece == 0);
        }
    CHECK(firsts == 2);
    CHECK_FALSE(run.set_changed);

    // A server that restarts every time is given up on, not asked forever.
    FakeFeed stuck;
    large_content(stuck);
    stuck.restart_pieces = 1000;
    run = drive(stuck, 0, 0);
    CHECK(run.state == ContentFeed::State::Failed);
    CHECK_FALSE(run.error.empty());
    CHECK(stuck.requests.size() < 100);
}

TEST_CASE("content feed: a restart for another content set drops what the client held and asks from nothing") {
    FakeFeed server;
    small_content(server);
    Run run = drive(server, kOtherSet, 5);
    REQUIRE(run.state == ContentFeed::State::Ready);
    CHECK(run.set_changed); // the caller drops its rows
    REQUIRE(run.body);
    CHECK(run.body->set == kSet);
    CHECK(run.body->from == 0);
    REQUIRE(server.requests.size() == 2);
    CHECK(server.requests[0].have_set == kOtherSet);
    CHECK(server.requests[0].have_version == 5);
    CHECK(server.requests[1].have_set == 0);
    CHECK(server.requests[1].have_version == 0);
    CHECK(server.requests[1].want_version == 0);
}

TEST_CASE("content feed: a damaged transfer is not applied and is fetched again from version 0") {
    FakeFeed server;
    small_content(server);
    server.upsert(kStrings, "6:40", "Changed");
    server.apply();
    server.damage = 1;
    Run run = drive(server, kSet, 1);
    REQUIRE(run.state == ContentFeed::State::Ready);
    REQUIRE(run.body);
    CHECK(run.body->from == 0); // the whole copy, not the change again
    CHECK(run.body->to == 2);
    REQUIRE(server.requests.size() == 2);
    CHECK(server.requests[0].have_version == 1);
    CHECK(server.requests[1].have_version == 0);
    CHECK(server.requests[1].want_version == 0);

    // Damaged every time: given up on.
    FakeFeed bad;
    small_content(bad);
    bad.damage = 1000;
    run = drive(bad, 0, 0);
    CHECK(run.state == ContentFeed::State::Failed);
    CHECK_FALSE(run.body);
    CHECK(bad.requests.size() == static_cast<std::size_t>(ContentFeed::kRestarts) + 1);
}

TEST_CASE("content feed: a transfer that does not continue the held version is refused") {
    // The client holds version 3; a change from 5 to 9 skips two versions.
    std::vector<ContentRequest> sent;
    ContentFeed feed;
    const auto now = ContentFeed::Clock::now();
    feed.start([&](AppPacket p) { sent.push_back(*decode_content_request(p)); }, kSet, 3, now);
    const ContentBody body{.set = kSet, .from = 5, .to = 9, .records = {}};
    const auto raw = encode_content_body(body);
    const auto packed = deflate_content(raw);
    ContentHeader h{.kind = ContentKind::Piece, .set = kSet, .from = 5, .to = 9, .piece = 0, .pieces = 1,
                    .total_size = static_cast<std::uint32_t>(packed.size()), .raw_size = static_cast<std::uint32_t>(raw.size())};
    feed.handle(*decode_content(encode(h, packed)), now);
    CHECK(feed.state() == ContentFeed::State::Asking);
    REQUIRE(sent.size() == 2);
    CHECK(sent[1].have_version == 0);
    CHECK(sent[1].want_version == 0);
    // Asked from nothing, a change is not the answer (a piece of the fetch given up): it is left alone.
    feed.handle(*decode_content(encode(h, packed)), now);
    CHECK(feed.state() == ContentFeed::State::Asking);
    CHECK(sent.size() == 2);
    // A change of another set is refused the same way.
    ContentFeed other;
    sent.clear();
    other.start([&](AppPacket p) { sent.push_back(*decode_content_request(p)); }, kSet, 3, now);
    h.set = kOtherSet;
    h.from = 2;
    other.handle(*decode_content(encode(h, packed)), now);
    CHECK(other.state() == ContentFeed::State::Asking);
    CHECK(sent.size() == 2);
    // A body that is not the transfer its header named.
    ContentFeed lying;
    sent.clear();
    lying.start([&](AppPacket p) { sent.push_back(*decode_content_request(p)); }, kSet, 3, now);
    h.set = kSet;
    h.from = 3; // the header fits, the body inside says 5
    lying.handle(*decode_content(encode(h, packed)), now);
    CHECK(lying.state() == ContentFeed::State::Asking);
    REQUIRE(sent.size() == 2);
    CHECK(sent[1].have_version == 0);
}

TEST_CASE("content feed: a lost reply is asked for again") {
    SUBCASE("the first request") {
        FakeFeed server;
        small_content(server);
        server.drop = {1};
        Run run = drive(server, 0, 0);
        REQUIRE(run.state == ContentFeed::State::Ready);
        CHECK(server.requests.size() == 2);
        CHECK(run.waited == ContentFeed::kAskRetry);
    }
    SUBCASE("a request for more pieces") {
        FakeFeed server;
        large_content(server);
        server.drop = {2};
        Run run = drive(server, 0, 0);
        REQUIRE(run.state == ContentFeed::State::Ready);
        REQUIRE(run.body);
        CHECK(run.body->records.size() == 64);
        CHECK(run.waited >= ContentFeed::kPieceRetry);
        CHECK(run.waited < ContentFeed::kStall);
        CHECK(run.most_outstanding <= ContentFeed::kWindow);
        for (const auto& r : server.requests) CHECK(r.piece_count <= 16);
    }
    SUBCASE("pieces sent twice are taken once") {
        FakeFeed server;
        large_content(server);
        server.twice = true;
        Run run = drive(server, 0, 0);
        REQUIRE(run.state == ContentFeed::State::Ready);
        REQUIRE(run.body);
        for (const auto& rec : run.body->records) { // every row whole, whichever pieces carried it
            const auto n = static_cast<std::uint32_t>(std::stoul(rec.key.substr(2)));
            CHECK(rec.payload == noise(50000, n + 1));
        }
        CHECK(run.most_outstanding <= ContentFeed::kWindow);
    }
}

// The streams are reliable and in order: on a slow link a piece is late because it is queued behind the others. The
// replies here come one per `gap` of the feed's clock, in the order the server queued them (a second copy asked for
// would queue behind, as on the wire).
struct SlowRun {
    ContentFeed::State state = ContentFeed::State::Idle;
    std::vector<int> asked; // how often each piece was asked for
    std::uint32_t most_outstanding = 0;
    std::size_t records = 0;
};

SlowRun drive_slowly(FakeFeed& server, std::chrono::milliseconds gap) {
    ContentFeed feed;
    auto now = ContentFeed::Clock::now();
    SlowRun run;
    feed.start([&](AppPacket p) { server.receive(p); }, 0, 0, now);
    for (int steps = 0; feed.active() && steps < 100000; ++steps) {
        now += gap;
        feed.update(now);
        if (!feed.active() || server.replies.empty()) continue;
        const auto reply = decode_content(server.replies.front());
        server.replies.pop_front();
        REQUIRE(reply);
        feed.handle(*reply, now);
        run.most_outstanding = std::max(run.most_outstanding, feed.outstanding());
    }
    run.state = feed.state();
    if (const auto body = feed.take_body()) run.records = body->records.size();
    const std::uint32_t pieces = server.kept.empty() ? 0 : server.kept.begin()->second.header.pieces;
    run.asked.assign(pieces, 0);
    for (const auto& r : server.requests)
        for (std::uint32_t i = r.first_piece; i < r.first_piece + r.piece_count && i < pieces; ++i) ++run.asked[i];
    return run;
}

TEST_CASE("content feed: a slow link's late pieces are not asked for again") {
    // 32 KiB every half second is 64 KB/s, every 2 s is 16 KB/s, every 4 s is 8 KB/s: the last of a window of 32
    // then comes 16, 64 and 128 s after it was asked for, far past the retry wait.
    for (const auto gap : {std::chrono::milliseconds(500), std::chrono::milliseconds(2000), std::chrono::milliseconds(4000)}) {
        CAPTURE(gap.count());
        FakeFeed server;
        large_content(server);
        SlowRun run = drive_slowly(server, gap);
        REQUIRE(run.state == ContentFeed::State::Ready);
        CHECK(run.records == 64);
        REQUIRE(run.asked.size() > 64);
        for (int asked : run.asked) CHECK(asked == 1);
        CHECK(run.most_outstanding <= ContentFeed::kWindow);
    }
}

TEST_CASE("content feed: a request lost on a slow link is asked again once, when the rest has come") {
    FakeFeed server;
    large_content(server);
    server.drop = {2}; // pieces 16-31
    SlowRun run = drive_slowly(server, std::chrono::milliseconds(500));
    REQUIRE(run.state == ContentFeed::State::Ready);
    CHECK(run.records == 64);
    for (std::size_t i = 0; i < run.asked.size(); ++i) CHECK(run.asked[i] == (i >= 16 && i < 32 ? 2 : 1));
}

TEST_CASE("content feed: a server that stops answering ends the fetch as failed, not as a hang") {
    SUBCASE("no answer at all") {
        FakeFeed server;
        small_content(server);
        server.answer = false;
        Run run = drive(server, kSet, 1);
        CHECK(run.state == ContentFeed::State::Failed);
        CHECK_FALSE(run.error.empty());
        CHECK(server.requests.size() == static_cast<std::size_t>(ContentFeed::kAskTries));
        CHECK(run.waited == ContentFeed::kAskRetry * ContentFeed::kAskTries);
    }
    SUBCASE("silence in the middle of a transfer") {
        FakeFeed server;
        large_content(server);
        for (std::size_t i = 2; i < 200; ++i) server.drop.insert(i);
        Run run = drive(server, 0, 0);
        CHECK(run.state == ContentFeed::State::Failed);
        CHECK_FALSE(run.error.empty());
        CHECK(run.waited <= ContentFeed::kStall + std::chrono::seconds(1));
        CHECK(server.requests.size() < 200);
    }
}

TEST_CASE("content feed: replies with no fetch under way, notices and stale restarts change nothing") {
    FakeFeed server;
    small_content(server);
    ContentFeed feed;
    const auto now = ContentFeed::Clock::now();
    feed.handle(*decode_content(server.notice()), now); // idle
    CHECK(feed.state() == ContentFeed::State::Idle);
    feed.start([&](AppPacket p) { server.receive(p); }, kSet, 0, now);
    feed.handle(*decode_content(server.notice()), now);
    CHECK(feed.state() == ContentFeed::State::Asking);
    // A restart naming the set the client named, while the first request's answer is awaited, answers a request
    // of a fetch given up: nothing is asked again for it.
    feed.handle(*decode_content(encode(server.header(ContentKind::Restart))), now);
    CHECK(feed.state() == ContentFeed::State::Asking);
    CHECK(server.requests.size() == 1);
    feed.cancel();
    CHECK(feed.state() == ContentFeed::State::Idle);
    feed.handle(*decode_content(server.replies.front()), now);
    CHECK(feed.state() == ContentFeed::State::Idle);
}

// ---------------------------------------------------------------- keys, the store and its cache file

TEST_CASE("content feed: row keys are plain decimal numbers") {
    CHECK(content_key_id("13") == 13u);
    CHECK(content_key_id("4294967295") == 4294967295u);
    CHECK_FALSE(content_key_id("4294967296"));
    CHECK_FALSE(content_key_id(""));
    CHECK_FALSE(content_key_id("-1"));
    CHECK_FALSE(content_key_id("+1"));
    CHECK_FALSE(content_key_id(" 1"));
    CHECK_FALSE(content_key_id("1x"));
    CHECK_FALSE(content_key_id("0x10"));
    CHECK(content_key_pair("6:40") == std::pair<std::uint32_t, std::uint32_t>{6, 40});
    CHECK_FALSE(content_key_pair("6"));
    CHECK_FALSE(content_key_pair("6:"));
    CHECK_FALSE(content_key_pair(":40"));
    CHECK_FALSE(content_key_pair("6:40:1"));
    CHECK_FALSE(content_key_pair("6: 40"));
}

TEST_CASE("content feed: the store takes whole copies and changes, and knows which continue it") {
    FakeFeed server;
    small_content(server);
    ContentStore store;
    CHECK(store.empty());
    CHECK(store.fits(server.body(0)));
    store.apply(server.body(0));
    CHECK(store.set() == kSet);
    CHECK(store.version() == 1);
    CHECK(store.rows().size() == 8);
    CHECK(store.rows().at({kStrings, "6:40"}) == "Fed description");

    server.upsert(kStrings, "6:40", "Changed");
    server.erase(kStrings, "6:99");
    server.upsert(kZones, "7", "z^Z^1");
    server.apply(); // 2
    server.upsert(kStrings, "6:1", "Later");
    server.apply(); // 3
    // A change from 2 skips what version 2 did; one from 1, or from 0, continues version 1.
    CHECK_FALSE(store.fits(server.body(2)));
    CHECK(store.fits(server.body(1)));
    CHECK(store.fits(server.body(0)));
    ContentBody other_set = server.body(1);
    other_set.set = kOtherSet;
    CHECK_FALSE(store.fits(other_set));
    store.apply(server.body(1));
    CHECK(store.version() == 3);
    CHECK(store.rows().at({kStrings, "6:40"}) == "Changed");
    CHECK_FALSE(store.rows().contains({kStrings, "6:99"}));
    CHECK(store.rows().at({kZones, "7"}) == "z^Z^1");
    CHECK(store.rows().size() == 9);
    // Applying the same change again changes nothing (upserts and deletes are idempotent).
    store.apply(server.body(1));
    CHECK(store.rows().size() == 9);
    // A whole copy replaces every row, the ones it does not name included.
    ContentBody whole{.set = kOtherSet, .from = 0, .to = 4, .records = {{.domain = kStrings, .op = kContentUpsert, .key = "1:1", .payload = "Only"}}};
    store.apply(whole);
    CHECK(store.set() == kOtherSet);
    CHECK(store.version() == 4);
    CHECK(store.rows().size() == 1);
    store.clear();
    CHECK(store.empty());
}

TEST_CASE("content feed: the cache file round-trips, and a damaged or cut one is no cache") {
    FakeFeed server;
    small_content(server);
    server.upsert(200, "77", std::string("a domain\0this build lacks", 25)); // carried all the same
    server.apply();
    ContentStore store;
    store.apply(server.body(0));
    const std::string bytes = store.encode();
    // {u32 'HSCC'; u16 format 1; u16 0; u64 set; u32 version; u32 rows; u64 row bytes; u32 crc; u32 0}
    REQUIRE(bytes.size() > kContentCacheHeaderSize);
    CHECK(bytes.substr(0, 4) == "HSCC");
    CHECK(bytes[4] == 1);
    CHECK(bytes[16] == 2); // version
    CHECK(bytes[20] == 9); // rows
    const auto back = ContentStore::decode(bytes);
    REQUIRE(back);
    CHECK(back->set() == kSet);
    CHECK(back->version() == 2);
    CHECK(back->rows() == store.rows());

    // Unsealed (the checksum is the file thread's work), it is not yet a cache; sealed, the same bytes.
    std::string unsealed = store.encode(false);
    CHECK_FALSE(ContentStore::decode(unsealed));
    ContentStore::seal(unsealed);
    CHECK(unsealed == bytes);

    // Cut anywhere, or with bytes after it.
    for (std::size_t n = 0; n < bytes.size(); n += n < 64 ? 1 : 37) CHECK_FALSE(ContentStore::decode(bytes.substr(0, n)));
    CHECK_FALSE(ContentStore::decode(bytes + '\0'));
    // Any byte the checksum covers, changed.
    for (std::size_t i = 0; i < bytes.size(); i += i < 64 ? 1 : 53) {
        if (i >= 36 && i < 40) continue; // reserved, not summed
        std::string bad = bytes;
        bad[i] = static_cast<char>(bad[i] ^ 0x21);
        CHECK_MESSAGE(!ContentStore::decode(bad), "byte " << i);
    }
    CHECK_FALSE(ContentStore::decode(""));
    CHECK_FALSE(ContentStore::decode("not a cache at all, just some text that is long enough to hold a header"));
    // The header alone names the set and version, for a file of the length it says.
    const auto head = ContentStore::peek(bytes.substr(0, kContentCacheHeaderSize), bytes.size());
    REQUIRE(head);
    CHECK(head->first == kSet);
    CHECK(head->second == 2);
    CHECK(ContentStore::peek(bytes, bytes.size()));
    CHECK_FALSE(ContentStore::peek(bytes.substr(0, kContentCacheHeaderSize - 1), bytes.size()));
    CHECK_FALSE(ContentStore::peek(bytes.substr(0, kContentCacheHeaderSize), bytes.size() - 1)); // cut short
    CHECK_FALSE(ContentStore::peek(bytes.substr(0, kContentCacheHeaderSize), bytes.size() + 1));
    CHECK_FALSE(ContentStore::peek(bytes.substr(0, kContentCacheHeaderSize), 0));
    CHECK_FALSE(ContentStore::peek("not a cache at all, just some text that is long enough to hold a header", 71));
    // An empty store is a cache too.
    const auto none = ContentStore::decode(ContentStore().encode());
    REQUIRE(none);
    CHECK(none->empty());

    // Random damage never throws, hangs or allocates by a forged count.
    fuzz::QuietLog quiet;
    fuzz::Rng rng(0xc0ffee);
    for (int i = 0; i < 300; ++i) {
        std::vector<std::byte> seed(reinterpret_cast<const std::byte*>(bytes.data()),
                                    reinterpret_cast<const std::byte*>(bytes.data()) + bytes.size());
        const auto mutated = fuzz::mutate(seed, rng);
        CHECK(fuzz::run_case("ContentStore::decode", mutated, fuzz::Throws::Never, [&](std::span<const std::byte> d) {
            (void)ContentStore::decode(std::string_view(reinterpret_cast<const char*>(d.data()), d.size()));
        }));
    }
}

TEST_CASE("fuzz: the content feed's transfer body reader never throws or over-allocates") {
    fuzz::QuietLog quiet;
    FakeFeed server;
    small_content(server);
    const auto raw = encode_content_body(server.body(0));
    fuzz::Rng rng(0xfeed);
    for (int i = 0; i < 500; ++i) {
        const auto mutated = fuzz::mutate(raw, rng);
        CHECK(fuzz::run_case("read_content_body", mutated, fuzz::Throws::Never,
                             [&](std::span<const std::byte> d) { (void)read_content_body(d); }));
    }
    const auto packed = deflate_content(raw);
    for (int i = 0; i < 300; ++i) {
        const auto mutated = fuzz::mutate(packed, rng);
        CHECK(fuzz::run_case("inflate_content", mutated, fuzz::Throws::Never, [&](std::span<const std::byte> d) {
            (void)inflate_content(d, static_cast<std::uint32_t>(raw.size()));
            (void)inflate_content(d, kContentMaxRawSize); // a forged size allocates nothing by itself
        }));
    }
}

// ---------------------------------------------------------------- the rows over each store

TEST_CASE("content feed: dbstr rows lie over the file's, and a reload after clear_files() does not mix two reads") {
    EmptyGameDir dir;
    std::ofstream(dir.path() / "dbstr_us.txt") << "40^6^File description\n41^6^Other\n";
    GameDir game(dir.path());
    game::EqStrings strings;
    strings.load(game);
    CHECK(strings.db_string(40, 6) == "File description");
    strings.set_db(40, 6, "Fed");
    strings.set_db(99, 6, "New");
    strings.set_db(41, 6, ""); // an empty text is the server's text too
    CHECK(strings.db_string(40, 6) == "Fed");
    CHECK(strings.db_string(99, 6) == "New");
    CHECK(strings.db_string(41, 6).empty());
    CHECK(strings.db_string(40, 7).empty()); // another type
    CHECK(strings.db_override_count() == 3);
    // Deleted: the file's row again, or none.
    strings.erase_db(40, 6);
    strings.erase_db(99, 6);
    CHECK(strings.db_string(40, 6) == "File description");
    CHECK(strings.db_string(99, 6).empty());
    // A reload reads the files anew: a row and a template they no longer have are gone, the server's rows stay.
    CHECK(strings.has(1410));
    std::ofstream(dir.path() / "dbstr_us.txt") << "40^6^Second file\n";
    std::ofstream(dir.path() / "eqstr_us.txt") << "EQST0002\n7 Seven\n";
    game.rescan();
    // Without the feed a reload reads over what is held, as it always did (a server's file of its own lines alone).
    strings.load(game);
    CHECK(strings.db_string(40, 6) == "Second file");
    CHECK(strings.has(1410));
    CHECK(strings.has(7));
    strings.erase_db(41, 6);
    CHECK(strings.db_string(41, 6) == "Other");
    strings.set_db(41, 6, "");
    // The feed's reload clears first.
    strings.clear_files();
    strings.load(game);
    CHECK(strings.db_string(40, 6) == "Second file");
    CHECK(strings.db_string(41, 6).empty()); // (the server's empty text)
    strings.erase_db(41, 6);
    CHECK(strings.db_string(41, 6).empty()); // and the file's row 41 did not survive the reload
    CHECK_FALSE(strings.has(1410));
    CHECK(strings.has(7));
    strings.clear_db_overrides();
    CHECK(strings.db_override_count() == 0);
}

TEST_CASE("content feed: a fed spell line is the file's line, CRC included; a deleted one falls back") {
    game::SpellTable file;
    REQUIRE(file.parse(spell_line(13, "File Heal") + "\n" + spell_line(14, "File Bolt") + "\n") == 2);
    game::SpellTable table = file;
    const std::string fed = spell_line(13, "Fed Heal");
    REQUIRE(table.set_feed_line(13, fed));
    REQUIRE(table.set_feed_line(20000, spell_line(20000, "Brand New")));
    table.finish_feed_rows();
    REQUIRE(table.get(13));
    CHECK(table.get(13)->name == "Fed Heal");
    CHECK(table.find_by_name("fed heal") == table.get(13));
    CHECK(table.find_by_name("file heal") == nullptr);
    CHECK(table.get(20000)->name == "Brand New");
    CHECK(table.get(14)->name == "File Bolt");
    // The CRC OP_CastSpell carries is the one a spells_us.txt with that line gives.
    game::SpellTable as_file;
    as_file.parse(fed + "\n");
    CHECK(table.spell_crc(13) == as_file.spell_crc(13));
    CHECK(table.spell_crc(13) != file.spell_crc(13));
    // Not a spell record, or a line of another id: refused, nothing changed.
    CHECK_FALSE(table.set_feed_line(14, "not a spell line"));
    CHECK_FALSE(table.set_feed_line(14, spell_line(15, "Wrong Id")));
    CHECK(table.get(14)->name == "File Bolt");
    // Deleted: the file's record, or the Unknown Spell where the file has none.
    table.remove_feed_row(13, file);
    table.remove_feed_row(20000, file);
    table.finish_feed_rows();
    CHECK(table.get(13)->name == "File Heal");
    CHECK(table.spell_crc(13) == file.spell_crc(13));
    CHECK(table.get(20000) == nullptr);
    CHECK(table.spell_crc(20000) == game::SpellTable().spell_crc(20000)); // the Unknown Spell's
    CHECK(table.find_by_name("brand new") == nullptr);
}

TEST_CASE("content feed: base data and skill cap rows change the tables in place") {
    using namespace game::mechanics;
    ClassLevelTable levels;
    levels.parse("10^1^100.0^0^50^1^1^2.5^0^0\n");
    const auto line = ClassLevelTable::parse_line("10^1^777.5^1^2^3^4^5^6^7");
    REQUIRE(line);
    CHECK(line->level == 10);
    CHECK(line->cls == 1);
    CHECK(line->row.base_hp == doctest::Approx(777.5));
    CHECK(line->row.endurance_per_stat == doctest::Approx(7.0));
    CHECK_FALSE(ClassLevelTable::parse_line("101^1^1^1^1^1^1^1^1^1")); // above level 100, as the file's are
    levels.set(line->level, line->cls, line->row);
    REQUIRE(levels.row(10, 1));
    CHECK(levels.row(10, 1)->base_hp == doctest::Approx(777.5));
    levels.erase(10, 1);
    CHECK(levels.row(10, 1) == nullptr);

    SkillCapTable caps;
    CHECK(caps.empty());
    CHECK(caps.set(1, 0, 10, 99)); // a table never loaded is made first
    CHECK(caps.cap(1, 0, 10) == 99);
    CHECK(caps.cap(1, 0, 11) == 0);
    CHECK(caps.min_level(0, 1) == 10);
    CHECK_FALSE(caps.set(36, 0, 10, 1));
    CHECK_FALSE(caps.set(1, 100, 10, 1));
    CHECK_FALSE(caps.set(1, 0, 101, 1));
}

TEST_CASE("content feed: zone rows are answered before the compiled table by every lookup") {
    ClearZoneNames clear;
    game::clear_zone_name_overrides();
    REQUIRE(game::zone_long_name(2) == "North Qeynos");
    const auto flags = game::zone_flags(2);
    const auto revision = game::zone_names_revision();
    REQUIRE(game::set_zone_name_override(2, "northq", "Fed Qeynos", 3));
    REQUIRE(game::set_zone_name_override(9999, "newzone", "A New Zone", 7));
    CHECK(game::zone_names_revision() != revision);
    CHECK(game::zone_name_override_count() == 2);
    CHECK(game::zone_short_name(2) == "northq");
    CHECK(game::zone_long_name(2) == "Fed Qeynos");
    CHECK(game::zone_expansion(2) == 3);
    CHECK(game::zone_flags(2) == flags); // the table's own
    CHECK(game::is_newbie_zone(2) == ((flags & 0x2) != 0));
    CHECK(game::zone_id_by_short_name("NorthQ") == 2);
    CHECK(game::zone_id_by_short_name("qeynos2") == 0); // the id's old name no longer finds it
    CHECK(game::zone_id_by_short_name("qeynos") == 1);  // an id without a row: the table's
    CHECK(game::zone_long_name(1) == "South Qeynos");
    CHECK(game::zone_short_name(9999) == "newzone");
    CHECK(game::zone_long_name(9999) == "A New Zone");
    CHECK(game::zone_expansion(9999) == 7);
    CHECK(game::zone_id_by_short_name("newzone") == 9999);
    CHECK(game::zone_flags(9999) == 0);
    // Refused: no id, no short name, a control character.
    CHECK_FALSE(game::set_zone_name_override(0, "a", "A", 0));
    CHECK_FALSE(game::set_zone_name_override(3, "", "A", 0));
    CHECK_FALSE(game::set_zone_name_override(3, "a\n", "A", 0));
    CHECK_FALSE(game::set_zone_name_override(3, "a", "A\x01", 0));
    // Deleted: the table's names, or none.
    game::erase_zone_name_override(2);
    game::erase_zone_name_override(9999);
    CHECK(game::zone_short_name(2) == "qeynos2");
    CHECK(game::zone_long_name(2) == "North Qeynos");
    CHECK(game::zone_id_by_short_name("qeynos2") == 2);
    CHECK(game::zone_long_name(9999).empty());
    CHECK(game::zone_name_override_count() == 0);
}

TEST_CASE("content feed: a spell lookup that owns its table outlives the table's other holders") {
    auto table = std::make_shared<game::SpellTable>();
    table->parse(spell_line(13, "File Heal") + "\n");
    std::weak_ptr<const game::SpellTable> watch = table;
    auto lookup = game::mechanics::spell_lookup(std::shared_ptr<const game::SpellTable>(table));
    table.reset(); // the connection swapped its table for a new one
    CHECK_FALSE(watch.expired());
    REQUIRE(lookup(13));
    CHECK(lookup(13)->name == "File Heal");
    CHECK(lookup(14) == nullptr);
    CHECK(lookup(0) == nullptr);
    lookup = nullptr;
    CHECK(watch.expired());
}

// ---------------------------------------------------------------- on a connection, against the mock server

namespace {

// The game folder's own rows, which fed rows lie over and deleted ones fall back to.
struct GameFiles {
    EmptyGameDir dir;
    GameFiles() {
        std::ofstream(dir.path() / "dbstr_us.txt") << "40^6^File description\n41^6^Other file text\n";
        std::ofstream(dir.path() / "spells_us.txt") << spell_line(13, "File Heal") << "\n" << spell_line(14, "File Bolt") << "\n";
        fs::create_directories(dir.path() / "Resources");
        std::ofstream(dir.path() / "Resources" / "BaseData.txt") << "10^1^100.0^0^50^1^1^2.5^0^0\n";
        std::ofstream(dir.path() / "Resources" / "SkillCaps.txt") << "1^0^10^55^0\n";
    }
};

MockConfig feed_world(const FakeFeed& feed, std::uint32_t caps = kCapContentFeed) {
    auto config = MockConfig::standard();
    config.hailstone_hello = ServerHello{.protocol = 1, .min_client_protocol = 1, .caps = caps,
                                         .content_version = feed.version, .content_set_id = feed.set};
    return config;
}

ConnectionOptions with_cache(const fs::path& dir, ConnectionOptions options = quick_options()) {
    options.content_cache_dir = dir;
    return options;
}

// A connection and the mock server, with the fake feed answering on whichever stream a request came on.
struct FeedRig {
    GameFiles files;
    MockEqServer server;
    GameDir game;
    GameConnection conn;
    FakeFeed& feed;
    bool hold = false; // requests wait unanswered (and unseen by the feed) until it is false
    std::size_t world_next = 0, zone_next = 0;
    std::function<void()> on_step; // after each update (the server's files: serve_files)

    FeedRig(FakeFeed& f, MockConfig config, ConnectionOptions options = quick_options())
        : server(std::move(config)), game(files.dir.path()), conn(game, std::move(options)), feed(f) {}

    void serve(const std::vector<AppPacket>& log, std::size_t& next, SoeEndpoint& stream) {
        while (!hold && next < log.size()) {
            const AppPacket request = log[next++];
            if (request.opcode != kOpHailstoneContentRequest) continue;
            feed.receive(request);
            while (!feed.replies.empty()) {
                stream.send_reliable(feed.replies.front());
                feed.replies.pop_front();
            }
        }
    }
    void step() {
        conn.update();
        if (on_step) on_step();
        serve(server.world_log, world_next, server.world);
        serve(server.zone_log, zone_next, server.zone);
        server.poll();
    }
    bool until(const std::function<bool()>& done, std::chrono::milliseconds limit = 10s) {
        return pump([&] { step(); }, done, limit);
    }
    void run_for(std::chrono::milliseconds t) {
        const auto end = std::chrono::steady_clock::now() + t;
        while (std::chrono::steady_clock::now() < end) {
            step();
            std::this_thread::sleep_for(1ms);
        }
    }
    bool to_character_select() {
        conn.start(server.ticket());
        return until([&] { return conn.state() == ConnectionState::CharacterSelect; });
    }
    bool to_zone() {
        if (!to_character_select()) return false;
        conn.enter_world(test::MockCharacter{}.name);
        return until([&] { return conn.state() == ConnectionState::InZone; }) &&
               until([&] { return conn.player_status().max_hp != 0; });
    }
    // The zone tells the client the content's version, as it does at each zone-in and after each change.
    void notice() { server.zone.send_reliable(feed.notice()); }

    static std::vector<ContentRequest> requests(const std::vector<AppPacket>& log) {
        std::vector<ContentRequest> out;
        for (const auto& p : log)
            if (p.opcode == kOpHailstoneContentRequest) out.push_back(*decode_content_request(p));
        return out;
    }
    static int count(const std::vector<AppPacket>& log, std::uint16_t opcode) {
        return static_cast<int>(std::count_if(log.begin(), log.end(), [&](const AppPacket& p) { return p.opcode == opcode; }));
    }
};

// What small_content()'s version 1 looks like through the connection.
void check_small_content(const GameConnection& conn) {
    CHECK(conn.strings().db_string(40, 6) == "Fed description");
    CHECK(conn.strings().db_string(99, 6) == "A row the file lacks");
    CHECK(conn.strings().db_string(41, 6) == "Other file text"); // a file row the server did not feed
    REQUIRE(conn.spell_table().get(13));
    CHECK(conn.spell_table().get(13)->name == "Fed Heal");
    REQUIRE(conn.spell_table().get(20000));
    CHECK(conn.spell_table().get(20000)->name == "Brand New");
    CHECK(conn.spell_table().get(14)->name == "File Bolt");
    REQUIRE(conn.stat_tables().class_levels.row(10, 1));
    CHECK(conn.stat_tables().class_levels.row(10, 1)->base_hp == doctest::Approx(777.5));
    CHECK(conn.stat_tables().skill_caps.cap(1, 0, 10) == 99);
    CHECK(conn.stat_tables().skill_caps.cap(1, 0, 3) == 15);
    CHECK(conn.stat_tables().skill_caps.cap(1, 0, 11) == 0); // past the row's count: no cap
    CHECK(game::zone_long_name(2) == "Fed Qeynos");
    CHECK(game::zone_expansion(2) == 3);
    CHECK(game::zone_long_name(9999) == "A New Zone");
    CHECK(game::zone_id_by_short_name("newzone") == 9999);
}

void check_files_only(const GameConnection& conn) {
    CHECK(conn.strings().db_string(40, 6) == "File description");
    CHECK(conn.strings().db_string(99, 6).empty());
    REQUIRE(conn.spell_table().get(13));
    CHECK(conn.spell_table().get(13)->name == "File Heal");
    CHECK(conn.spell_table().get(20000) == nullptr);
    REQUIRE(conn.stat_tables().class_levels.row(10, 1));
    CHECK(conn.stat_tables().class_levels.row(10, 1)->base_hp == doctest::Approx(100.0));
    CHECK(conn.stat_tables().skill_caps.cap(1, 0, 10) == 55);
    CHECK(game::zone_long_name(2) == "North Qeynos");
    CHECK(game::zone_long_name(9999).empty());
    CHECK(game::zone_name_override_count() == 0);
}

// A cache file as an earlier login to a feed server left it.
void write_cache(const fs::path& dir, const FakeFeed& feed) {
    ContentStore store;
    store.apply(feed.body(0));
    REQUIRE(write_file_atomic(dir / "feed.bin", store.encode()));
}

std::optional<ContentStore> read_cache(const fs::path& dir) {
    core::file_writer().flush();
    const auto bytes = read_text_file(dir / "feed.bin");
    return bytes ? ContentStore::decode(*bytes) : std::nullopt;
}

} // namespace

TEST_CASE("content feed: a stock server, which sends no handshake, is sent nothing new and its files are read as before") {
    ClearZoneNames clear;
    ScratchDir cache("content_feed");
    FakeFeed feed;
    small_content(feed);
    // Even with a cache from another time in the profile, and a server that (wrongly) sends feed packets.
    write_cache(cache.path(), feed);
    FeedRig rig(feed, MockConfig::standard(), with_cache(cache.path()));
    REQUIRE(rig.to_zone());
    rig.notice();
    rig.server.world.send_reliable(feed.notice());
    rig.run_for(200ms);
    CHECK_FALSE(rig.conn.server_hello());
    CHECK_FALSE(rig.conn.content_feed());
    CHECK(rig.conn.content_version() == 0);
    CHECK(rig.conn.content_set() == 0);
    CHECK(rig.conn.content_download() == nullptr);
    // Neither feed opcode went to the world or the zone.
    CHECK(FeedRig::count(rig.server.world_log, kOpHailstoneContentRequest) == 0);
    CHECK(FeedRig::count(rig.server.zone_log, kOpHailstoneContentRequest) == 0);
    CHECK(FeedRig::count(rig.server.world_log, kOpHailstoneContent) == 0);
    CHECK(FeedRig::count(rig.server.zone_log, kOpHailstoneContent) == 0);
    // The world saw the login's usual packets and no other: the same ones a connection without any cache sends.
    FakeFeed none;
    FeedRig plain(none, MockConfig::standard());
    REQUIRE(plain.to_zone());
    plain.run_for(200ms);
    CHECK(MockEqServer::ops(rig.server.world_log) == MockEqServer::ops(plain.server.world_log));
    auto opcodes = [](const std::vector<AppPacket>& log) {
        std::set<std::uint16_t> seen;
        for (const auto& p : log) seen.insert(p.opcode);
        return seen;
    };
    CHECK(opcodes(rig.server.zone_log) == opcodes(plain.server.zone_log));
    // Nothing of the cache is over the files.
    check_files_only(rig.conn);
    CHECK(rig.conn.kit_categories().empty());
    CHECK(rig.conn.kit_categories_serial() == 0);
    // Its rows were never read: the header alone, for the hello's version.
    CHECK(rig.conn.content_rows_held() == 0);
    REQUIRE(rig.server.login_infos.size() == 1);
    REQUIRE(rig.server.login_infos[0].hello);
    CHECK(rig.server.login_infos[0].hello->content_version == 1);
    // A reload reads the string files over what is held, as it always did: a server's file of its own lines alone
    // leaves the game folder's other lines in place for the session.
    std::ofstream(rig.files.dir.path() / "dbstr_us.txt") << "40^6^The server's line\n";
    rig.game.rescan();
    rig.conn.reload_game_files();
    CHECK(rig.conn.strings().db_string(40, 6) == "The server's line");
    CHECK(rig.conn.strings().db_string(41, 6) == "Other file text");
    // The cache file is as it was.
    const auto kept = read_cache(cache.path());
    REQUIRE(kept);
    CHECK(kept->version() == 1);
    // What does go out is inside the login packet a stock world already ignores: the hello's capability bit.
    REQUIRE(rig.server.login_infos.size() == 1);
    REQUIRE(rig.server.login_infos[0].hello);
    CHECK((rig.server.login_infos[0].hello->caps & kCapContentFeed) != 0);
}

TEST_CASE("content feed: a handshake without the capability bit is not feed mode either") {
    ClearZoneNames clear;
    FakeFeed feed;
    small_content(feed);
    FeedRig rig(feed, feed_world(feed, 1u << 30)); // some other capability
    REQUIRE(rig.to_zone());
    rig.notice();
    rig.run_for(150ms);
    REQUIRE(rig.conn.server_hello());
    CHECK_FALSE(rig.conn.content_feed());
    CHECK(FeedRig::count(rig.server.world_log, kOpHailstoneContentRequest) == 0);
    CHECK(FeedRig::count(rig.server.zone_log, kOpHailstoneContentRequest) == 0);
    check_files_only(rig.conn);
    CHECK(rig.conn.kit_categories().empty());
    CHECK(rig.conn.kit_categories_serial() == 0);
}

TEST_CASE("content feed: a login with the capability bit syncs before the world is entered, and keeps a cache") {
    ClearZoneNames clear;
    ScratchDir cache("content_feed");
    FakeFeed feed;
    small_content(feed);
    FeedRig rig(feed, feed_world(feed), with_cache(cache.path()));
    const auto revision = rig.conn.content_revision();
    rig.hold = true; // the server is slow to answer
    REQUIRE(rig.to_character_select());
    CHECK(rig.conn.content_feed());
    REQUIRE(rig.conn.server_hello());
    CHECK(rig.conn.server_hello()->content_version == 1);
    CHECK(rig.conn.server_hello()->content_set_id == kSet);
    CHECK(rig.conn.content_version() == 0);

    // Entering the world waits for the transfer: OP_EnterWorld is not sent yet.
    rig.conn.enter_world(test::MockCharacter{}.name);
    rig.run_for(150ms);
    CHECK(rig.conn.state() == ConnectionState::EnteringWorld);
    CHECK(MockEqServer::count(rig.server.world_log, Op::EnterWorld) == 0);
    REQUIRE(rig.conn.content_download() != nullptr);
    CHECK(rig.conn.status().rfind("Updating game data", 0) == 0);
    check_files_only(rig.conn);

    rig.hold = false;
    REQUIRE(rig.until([&] { return rig.conn.state() == ConnectionState::InZone; }));
    CHECK(MockEqServer::count(rig.server.world_log, Op::EnterWorld) == 1);
    CHECK(rig.conn.content_download() == nullptr);
    CHECK(rig.conn.content_feed());
    CHECK(rig.conn.content_set() == kSet);
    CHECK(rig.conn.content_version() == 1);
    CHECK(rig.conn.content_rows() == 8);
    CHECK(rig.conn.content_revision() != revision);
    check_small_content(rig.conn);
    // The fed spell's CRC is the one its line gives in a spells_us.txt.
    game::SpellTable as_file;
    as_file.parse(spell_line(13, "Fed Heal") + "\n");
    CHECK(rig.conn.spell_table().spell_crc(13) == as_file.spell_crc(13));

    // Asked on the world stream, from nothing; the transfer was in the order of the content before OP_EnterWorld.
    const auto asked = FeedRig::requests(rig.server.world_log);
    REQUIRE(asked.size() == 1);
    CHECK(asked[0].have_set == 0);
    CHECK(asked[0].have_version == 0);
    CHECK(asked[0].want_version == 0);
    CHECK(FeedRig::count(rig.server.zone_log, kOpHailstoneContentRequest) == 0);
    REQUIRE(rig.server.login_infos.size() == 1);
    CHECK(rig.server.login_infos[0].hello->content_version == 0); // no cache yet

    const auto saved = read_cache(cache.path());
    REQUIRE(saved);
    CHECK(saved->set() == kSet);
    CHECK(saved->version() == 1);
    CHECK(saved->rows().size() == 8);

    // Leaving the server takes its rows back.
    rig.conn.disconnect();
    CHECK(rig.conn.content_version() == 0);
    check_files_only(rig.conn);
}

TEST_CASE("content feed: the OP_EnterWorld the transfer held back goes at once, not after the hold") {
    // finish_content_sync sends the world entry only when the transfer has ended; the world answers it with the
    // zone's address, so it is handed over like the login's own (GameConnection::hand_over): the transfer's end
    // costs no 150 ms of the multi-buffer's hold on top.
    ClearZoneNames clear;
    ScratchDir cache("content_feed");
    FakeFeed feed;
    small_content(feed);
    ManualClock clock;
    auto options = with_cache(cache.path());
    options.session.clock = clock.source();
    options.session.hold_time = std::chrono::milliseconds(150);
    FeedRig rig(feed, feed_world(feed), options);
    rig.hold = true; // the transfer's pieces wait, so OP_EnterWorld is held back
    REQUIRE(rig.to_character_select());
    rig.conn.enter_world(test::MockCharacter{}.name);
    rig.run_for(50ms);
    CHECK(rig.conn.state() == ConnectionState::EnteringWorld);
    CHECK(MockEqServer::count(rig.server.world_log, Op::EnterWorld) == 0);
    // The clock is held from here on, a millisecond a pass: the transfer's own messages still need the hold, so it
    // ends. The entry that ends it then goes at once; without that it would need another hold, 150 passes.
    clock.hold();
    rig.hold = false;
    int after_end = -1, passes = 0;
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (std::chrono::steady_clock::now() < deadline &&
           MockEqServer::count(rig.server.world_log, Op::EnterWorld) == 0) {
        clock.advance(std::chrono::milliseconds(1));
        rig.step();
        ++passes;
        if (rig.conn.content_download() == nullptr) {
            if (after_end < 0) after_end = passes;
        }
        std::this_thread::sleep_for(1ms);
    }
    CHECK(MockEqServer::count(rig.server.world_log, Op::EnterWorld) == 1);
    REQUIRE(after_end > 0);
    CHECK(passes - after_end < 20); // at once, not a hold after the transfer ended
}

TEST_CASE("content feed: the next login applies the cache, says its version, and asks only for what changed") {
    ClearZoneNames clear;
    ScratchDir cache("content_feed");
    FakeFeed feed;
    small_content(feed);
    write_cache(cache.path(), feed);
    {
        // The server is where the cache is: nothing is asked, and the cache is over the files at character select.
        FeedRig rig(feed, feed_world(feed), with_cache(cache.path()));
        REQUIRE(rig.to_character_select());
        REQUIRE(rig.server.login_infos.size() == 1);
        CHECK(rig.server.login_infos[0].hello->content_version == 1);
        CHECK(rig.conn.content_feed());
        CHECK(rig.conn.content_version() == 1);
        check_small_content(rig.conn);
        rig.conn.enter_world(test::MockCharacter{}.name);
        REQUIRE(rig.until([&] { return rig.conn.state() == ConnectionState::InZone; }));
        CHECK(FeedRig::count(rig.server.world_log, kOpHailstoneContentRequest) == 0);
        // The zone-in's notice names the version held: still nothing to ask.
        rig.notice();
        rig.run_for(100ms);
        CHECK(FeedRig::count(rig.server.zone_log, kOpHailstoneContentRequest) == 0);
    }
    game::clear_zone_name_overrides();
    // The server moved on while the player was away.
    feed.upsert(kStrings, "6:40", "Changed while away");
    feed.erase(kSpells, "20000");
    feed.apply();
    {
        FeedRig rig(feed, feed_world(feed), with_cache(cache.path()));
        REQUIRE(rig.to_zone());
        const auto asked = FeedRig::requests(rig.server.world_log);
        REQUIRE(asked.size() == 1);
        CHECK(asked[0].have_set == kSet);
        CHECK(asked[0].have_version == 1);
        CHECK(rig.conn.content_version() == 2);
        CHECK(rig.conn.strings().db_string(40, 6) == "Changed while away");
        CHECK(rig.conn.strings().db_string(99, 6) == "A row the file lacks"); // from the cache, unchanged
        CHECK(rig.conn.spell_table().get(20000) == nullptr);
        CHECK(rig.conn.spell_table().get(13)->name == "Fed Heal");
        const auto saved = read_cache(cache.path());
        REQUIRE(saved);
        CHECK(saved->version() == 2);
        CHECK(saved->rows().size() == 7);
    }
}

TEST_CASE("content feed: a cache of another content set, or one that cannot be read, is no cache") {
    ClearZoneNames clear;
    SUBCASE("another set") {
        ScratchDir cache("content_feed");
        FakeFeed old;
        old.set = kOtherSet;
        old.upsert(kStrings, "6:41", "From the old database");
        old.upsert(kZones, "8888", "oldzone^Old Zone^1");
        old.apply();
        old.apply();
        old.apply(); // version 3 of the other set
        write_cache(cache.path(), old);
        FakeFeed feed;
        small_content(feed);
        FeedRig rig(feed, feed_world(feed), with_cache(cache.path()));
        REQUIRE(rig.to_zone());
        const auto asked = FeedRig::requests(rig.server.world_log);
        REQUIRE(asked.size() == 1);
        CHECK(asked[0].have_set == 0); // the old set's rows are not this server's
        CHECK(asked[0].have_version == 0);
        CHECK(rig.conn.content_set() == kSet);
        CHECK(rig.conn.content_version() == 1);
        check_small_content(rig.conn);
        CHECK(game::zone_long_name(8888).empty());
        const auto saved = read_cache(cache.path());
        REQUIRE(saved);
        CHECK(saved->set() == kSet);
    }
    SUBCASE("damaged") {
        ScratchDir cache("content_feed");
        FakeFeed feed;
        small_content(feed);
        write_cache(cache.path(), feed);
        auto bytes = *read_text_file(cache.path() / "feed.bin");
        bytes[bytes.size() - 3] ^= 0x10;
        REQUIRE(write_file_atomic(cache.path() / "feed.bin", bytes));
        fuzz::QuietLog quiet;
        FeedRig rig(feed, feed_world(feed), with_cache(cache.path()));
        REQUIRE(rig.to_zone());
        // The hello said the header's version (the rows are read, and found damaged, only once the world offered
        // the feed); the request, which is what the world answers, says the truth.
        CHECK(rig.server.login_infos[0].hello->content_version == 1);
        const auto asked = FeedRig::requests(rig.server.world_log);
        REQUIRE(asked.size() == 1);
        CHECK(asked[0].have_version == 0);
        check_small_content(rig.conn);
    }
    SUBCASE("cut short") {
        ScratchDir cache("content_feed");
        FakeFeed feed;
        small_content(feed);
        write_cache(cache.path(), feed);
        const auto bytes = *read_text_file(cache.path() / "feed.bin");
        REQUIRE(write_file_atomic(cache.path() / "feed.bin", bytes.substr(0, bytes.size() / 2)));
        fuzz::QuietLog quiet;
        FeedRig rig(feed, feed_world(feed), with_cache(cache.path()));
        REQUIRE(rig.to_zone());
        CHECK(rig.server.login_infos[0].hello->content_version == 0);
        check_small_content(rig.conn);
    }
}

TEST_CASE("content feed: a notice in the zone brings the change live; deleted rows fall back; a reload keeps it all") {
    ClearZoneNames clear;
    FakeFeed feed;
    small_content(feed);
    FeedRig rig(feed, feed_world(feed)); // no cache folder: the rows are kept for the session only
    REQUIRE(rig.to_zone());
    check_small_content(rig.conn);
    const auto* tables = &rig.conn.stat_tables();
    const auto revision = rig.conn.content_revision();

    // The stats window's player is built from the tables as they are now.
    app::StatsUi stats(rig.game);
    stats.update(rig.conn);
    REQUIRE(stats.character() != nullptr);
    CHECK(&stats.character()->tables() == tables); // the connection's own, not a copy
    const auto built = stats.rebuilds_for_test();
    std::weak_ptr<const game::SpellTable> old_spells = rig.conn.spell_table_ptr();

    // An admin edits every domain and applies the change: version 2, with deletes.
    feed.erase(kStrings, "6:40");                               // -> the file's text
    feed.erase(kStrings, "6:99");                               // -> none
    feed.upsert(kStrings, "6:41", "Changed live");
    feed.erase(kSpells, "13");                                  // -> spells_us.txt's row
    feed.erase(kSpells, "20000");                               // -> the Unknown Spell
    feed.upsert(kSpells, "14", spell_line(14, "Fed Bolt"));
    feed.erase(kBaseData, "10:1");                              // -> BaseData.txt's row
    feed.upsert(kBaseData, "11:1", "11^1^888.25^0^0^0^0^0^0^0");
    feed.erase(kSkillCaps, "1:0");                              // -> SkillCaps.txt's row
    feed.upsert(kSkillCaps, "2:1", caps_payload({0, 7, 14}));
    feed.erase(kZones, "2");                                    // -> the compiled table's names
    feed.erase(kZones, "9999");                                 // -> unknown
    feed.upsert(kZones, "9998", "second^Second New Zone^2");
    feed.upsert(77, "1:2:3", "a domain this build does not know"); // skipped, carried
    feed.apply();
    rig.notice();
    REQUIRE(rig.until([&] { return rig.conn.content_version() == 2; }));
    CHECK(rig.conn.content_revision() != revision);

    auto check_version_2 = [&] {
        CHECK(rig.conn.strings().db_string(40, 6) == "File description");
        CHECK(rig.conn.strings().db_string(99, 6).empty());
        CHECK(rig.conn.strings().db_string(41, 6) == "Changed live");
        REQUIRE(rig.conn.spell_table().get(13));
        CHECK(rig.conn.spell_table().get(13)->name == "File Heal");
        CHECK(rig.conn.spell_table().get(20000) == nullptr);
        CHECK(rig.conn.spell_table().spell_crc(20000) == game::SpellTable().spell_crc(20000));
        CHECK(rig.conn.spell_table().get(14)->name == "Fed Bolt");
        CHECK(rig.conn.spell_table().find_by_name("fed bolt") != nullptr);
        CHECK(rig.conn.spell_table().find_by_name("fed heal") == nullptr);
        REQUIRE(rig.conn.stat_tables().class_levels.row(10, 1));
        CHECK(rig.conn.stat_tables().class_levels.row(10, 1)->base_hp == doctest::Approx(100.0));
        REQUIRE(rig.conn.stat_tables().class_levels.row(11, 1));
        CHECK(rig.conn.stat_tables().class_levels.row(11, 1)->base_hp == doctest::Approx(888.25));
        CHECK(rig.conn.stat_tables().skill_caps.cap(1, 0, 10) == 55);
        CHECK(rig.conn.stat_tables().skill_caps.cap(1, 0, 3) == 0);
        CHECK(rig.conn.stat_tables().skill_caps.cap(2, 1, 2) == 14);
        CHECK(game::zone_long_name(2) == "North Qeynos");
        CHECK(game::zone_long_name(9999).empty());
        CHECK(game::zone_long_name(9998) == "Second New Zone");
        CHECK(game::zone_name_override_count() == 1);
    };
    check_version_2();
    CHECK(&rig.conn.stat_tables() == tables); // changed in place
    CHECK(rig.conn.content_rows() == 6);      // 5 this build applies, and the unknown domain's

    // The transfer went over the zone stream, from the version held.
    CHECK(FeedRig::requests(rig.server.world_log).size() == 1);
    const auto asked = FeedRig::requests(rig.server.zone_log);
    REQUIRE(asked.size() == 1);
    CHECK(asked[0].have_set == kSet);
    CHECK(asked[0].have_version == 1);
    CHECK(asked[0].want_version == 0);

    // The stats window's player still reads the table it was built from (the swap did not free it under it), and
    // is built again, once, from the new one.
    CHECK_FALSE(old_spells.expired());
    CHECK(old_spells.lock() != rig.conn.spell_table_ptr());
    stats.update(rig.conn);
    CHECK(stats.rebuilds_for_test() == built + 1);
    stats.update(rig.conn);
    CHECK(stats.rebuilds_for_test() == built + 1);
    CHECK(&stats.character()->tables() == tables);

    // The same notice again asks nothing.
    rig.notice();
    rig.run_for(100ms);
    CHECK(FeedRig::requests(rig.server.zone_log).size() == 1);

    // The client reads its files again (a server files change): the fed rows are over the new file rows.
    std::ofstream(rig.files.dir.path() / "dbstr_us.txt") << "40^6^Second file text\n41^6^Other file text\n";
    rig.game.rescan();
    const auto before_reload = rig.conn.content_revision();
    rig.conn.reload_game_files();
    CHECK(rig.conn.content_revision() != before_reload);
    CHECK(&rig.conn.stat_tables() == tables); // still the one object
    CHECK(rig.conn.strings().db_string(40, 6) == "Second file text");
    CHECK(rig.conn.strings().db_string(41, 6) == "Changed live");
    CHECK(rig.conn.spell_table().get(14)->name == "Fed Bolt");
    CHECK(rig.conn.spell_table().get(13)->name == "File Heal");
    CHECK(rig.conn.stat_tables().class_levels.row(11, 1)->base_hp == doctest::Approx(888.25));
    CHECK(rig.conn.stat_tables().class_levels.row(10, 1)->base_hp == doctest::Approx(100.0));
    CHECK(rig.conn.stat_tables().skill_caps.cap(2, 1, 2) == 14);
    CHECK(rig.conn.stat_tables().skill_caps.cap(1, 0, 10) == 55);
    CHECK(game::zone_long_name(9998) == "Second New Zone");
    CHECK(rig.conn.content_version() == 2);

    // And a delete after the reload still finds the file's row.
    feed.erase(kBaseData, "11:1");
    feed.erase(kStrings, "6:41");
    feed.apply();
    rig.notice();
    REQUIRE(rig.until([&] { return rig.conn.content_version() == 3; }));
    CHECK(rig.conn.stat_tables().class_levels.row(11, 1) == nullptr);
    CHECK(rig.conn.strings().db_string(41, 6) == "Other file text");
}

TEST_CASE("content feed: feed mode holds through a zone change, and the next zone's notice catches up") {
    ClearZoneNames clear;
    FakeFeed feed;
    small_content(feed);
    FeedRig rig(feed, feed_world(feed));
    REQUIRE(rig.to_zone());
    REQUIRE(rig.conn.content_version() == 1);
    // A change is applied while the client is between zones: its notice is lost with the old zone's stream.
    feed.upsert(kStrings, "6:40", "Changed between zones");
    feed.apply();
    rig.server.config.hailstone_hello->content_version = feed.version;
    const int entries = rig.server.zone_entries;
    rig.server.request_zone_change(1, 20.0f, 10.0f, 3.0f);
    REQUIRE(rig.until([&] { return rig.server.zone_entries == entries + 1 && rig.conn.state() == ConnectionState::InZone; }));
    // The zoning login said the version held, and asked for nothing on the world stream.
    REQUIRE(rig.server.login_infos.size() == 2);
    CHECK(rig.server.login_infos[1].zoning);
    CHECK(rig.server.login_infos[1].hello->content_version == 1);
    CHECK(FeedRig::requests(rig.server.world_log).size() == 1); // the login's own
    CHECK(rig.conn.content_feed());
    CHECK(rig.conn.content_version() == 1);
    CHECK(rig.conn.strings().db_string(40, 6) == "Fed description");
    // The new zone's notice at the zone-in.
    rig.notice();
    REQUIRE(rig.until([&] { return rig.conn.content_version() == 2; }));
    CHECK(rig.conn.strings().db_string(40, 6) == "Changed between zones");
    const auto asked = FeedRig::requests(rig.server.zone_log);
    REQUIRE_FALSE(asked.empty());
    CHECK(asked.back().have_version == 1);

    // A notice naming another content set (the database was replaced under the server): the old set's rows go, the
    // new set comes whole.
    FakeFeed replaced;
    replaced.set = kOtherSet;
    replaced.upsert(kStrings, "6:41", "The new database's text");
    replaced.apply();
    feed = replaced;
    rig.notice();
    REQUIRE(rig.until([&] { return rig.conn.content_set() == kOtherSet; }));
    CHECK(rig.conn.content_version() == 1);
    CHECK(rig.conn.strings().db_string(41, 6) == "The new database's text");
    CHECK(rig.conn.strings().db_string(40, 6) == "File description");
    CHECK(rig.conn.spell_table().get(13)->name == "File Heal");
    CHECK(game::zone_long_name(2) == "North Qeynos");
    CHECK(FeedRig::requests(rig.server.zone_log).back().have_set == 0);

    // The world stops offering the feed at a later zone change: what is applied stays, nothing more is asked.
    rig.server.config.hailstone_hello->caps = 0;
    const int again = rig.server.zone_entries;
    const auto sent = FeedRig::requests(rig.server.zone_log).size();
    rig.server.request_zone_change(2, 0.0f, 0.0f, 3.0f);
    REQUIRE(rig.until([&] { return rig.server.zone_entries == again + 1 && rig.conn.state() == ConnectionState::InZone; }));
    CHECK_FALSE(rig.conn.content_feed());
    CHECK(rig.conn.strings().db_string(41, 6) == "The new database's text");
    feed.upsert(kStrings, "6:41", "Not fetched");
    feed.apply();
    rig.notice();
    rig.run_for(100ms);
    CHECK(FeedRig::requests(rig.server.zone_log).size() == sent);
    CHECK(rig.conn.strings().db_string(41, 6) == "The new database's text");
}

TEST_CASE("content feed: a world that never answers does not keep the player out") {
    ClearZoneNames clear;
    ScratchDir cache("content_feed");
    FakeFeed feed;
    small_content(feed);
    write_cache(cache.path(), feed); // the client holds version 1
    feed.upsert(kStrings, "6:40", "Never fetched");
    feed.apply();
    feed.answer = false;
    ManualClock clock;
    auto options = with_cache(cache.path());
    options.session.clock = clock.source();
    fuzz::QuietLog quiet;
    FeedRig rig(feed, feed_world(feed), options);
    REQUIRE(rig.to_character_select());
    rig.conn.enter_world(test::MockCharacter{}.name);
    rig.run_for(100ms);
    CHECK(MockEqServer::count(rig.server.world_log, Op::EnterWorld) == 0);
    REQUIRE(rig.conn.content_download() != nullptr);
    // The feed's clock runs out: the first request three times, then the login goes on with the cache.
    clock.hold();
    bool entered = false;
    for (int i = 0; i < 4000 && !entered; ++i) {
        clock.advance(std::chrono::milliseconds(20));
        rig.step();
        std::this_thread::sleep_for(1ms);
        entered = MockEqServer::count(rig.server.world_log, Op::EnterWorld) == 1;
    }
    REQUIRE(entered);
    CHECK(rig.conn.content_download() == nullptr);
    CHECK(FeedRig::requests(rig.server.world_log).size() == static_cast<std::size_t>(ContentFeed::kAskTries));
    bool in_zone = false;
    for (int i = 0; i < 20000 && !in_zone; ++i) {
        clock.advance(std::chrono::milliseconds(2));
        rig.step();
        std::this_thread::sleep_for(1ms);
        in_zone = rig.conn.state() == ConnectionState::InZone;
    }
    REQUIRE(in_zone);
    CHECK(rig.conn.content_feed());
    CHECK(rig.conn.content_version() == 1); // what the cache has
    check_small_content(rig.conn);
}

// ---------------------------------------------------------------- Fellowship kit categories (domain 7, C2)

namespace {

// Hailstorm's seeded categories (RoF2's ids; hailstone-native.md "Tables").
void kit_categories(FakeFeed& f) {
    f.upsert(kKitCategories, "1", "Type: General");
    f.upsert(kKitCategories, "6", "Type: Illusions");
    f.upsert(kKitCategories, "7", "Type: Buffs");
}

std::map<std::uint32_t, std::string> seeded_categories() {
    return {{1, "Type: General"}, {6, "Type: Illusions"}, {7, "Type: Buffs"}};
}

// The fellowship window's model on a feed connection, as fellowship_ui_test.cpp drives it.
struct FellowshipWindowRig {
    app::UiHost host;
    std::vector<std::unique_ptr<app::StockWindow>> windows;
    app::StockWindow* window = nullptr;
    explicit FellowshipWindowRig(FeedRig& rig) {
        host.conn = &rig.conn;
        host.game = &rig.game;
        host.in_game = host.ui_ready = true;
        app::add_fellowship_windows(windows);
        for (auto& w : windows) if (w->screen() == "FellowshipWnd") window = w.get();
        REQUIRE(window);
    }
    std::vector<std::string> choices() {
        const auto* combo = window->combo(host, "CampsiteFilter");
        REQUIRE(combo);
        return combo->choices;
    }
    int selected() { return window->combo(host, "CampsiteFilter")->selected; }
};

// A live install's campsitecategories.txt (1 General, 2 Illusions, each line closed with a '^').
void live_category_file(FeedRig& rig) {
    fs::create_directories(rig.files.dir.path() / "Resources");
    std::ofstream(rig.files.dir.path() / "Resources" / "campsitecategories.txt", std::ios::binary)
        << "1^Type: General^\n2^Type: Illusions^\n";
    rig.game.rescan();
}

// The category mask of the kit requests (OP_CampsiteKitRequest: u32 available only, u32 mask) the zone got.
std::vector<std::uint32_t> kit_request_masks(const std::vector<AppPacket>& log) {
    std::vector<std::uint32_t> out;
    for (const auto& p : log) {
        if (p.opcode != kOpCampsiteKitRequest) continue;
        ByteReader r(p.data);
        r.skip(4);
        out.push_back(r.le<std::uint32_t>());
    }
    return out;
}

} // namespace

TEST_CASE("content feed: kit categories (domain 7) are applied, changed live and taken back with the server") {
    ClearZoneNames clear;
    FakeFeed feed;
    kit_categories(feed);
    // Rows the server's validation refuses are skipped, not applied: no bit, a label empty, too long or with a line end.
    feed.upsert(kKitCategories, "0", "No bit");
    feed.upsert(kKitCategories, "32", "Past the mask");
    feed.upsert(kKitCategories, "2", "");
    feed.upsert(kKitCategories, "3", std::string(kContentMaxKitCategoryLabel + 1, 'x'));
    feed.upsert(kKitCategories, "4", "Two\nlines");
    feed.upsert(kKitCategories, "8", "Carriage\rreturn");
    feed.upsert(kKitCategories, "10", std::string("With\0NUL", 8));
    feed.upsert(kKitCategories, "5", std::string(kContentMaxKitCategoryLabel, 'y')); // the longest label, kept
    // The server takes a tab (only a NUL or a line end is refused), so the client keeps the row: shown as a space.
    feed.upsert(kKitCategories, "11", "Type:\tPasted\x7f");
    feed.apply();
    FeedRig rig(feed, feed_world(feed));
    CHECK(rig.conn.kit_categories_serial() == 0);
    REQUIRE(rig.to_zone());
    auto want = seeded_categories();
    want[5] = std::string(kContentMaxKitCategoryLabel, 'y');
    want[11] = "Type: Pasted ";
    CHECK(rig.conn.kit_categories() == want);
    const auto first = rig.conn.kit_categories_serial();
    CHECK(first != 0);

    // A version that changes no category leaves the serial alone.
    feed.upsert(kStrings, "6:40", "Unrelated");
    feed.apply();
    rig.notice();
    REQUIRE(rig.until([&] { return rig.conn.content_version() == 2; }));
    CHECK(rig.conn.kit_categories_serial() == first);

    // Relabelled, deleted and added live, in the zone: one notice, the serial moves.
    feed.upsert(kKitCategories, "6", "Type: Illusions (relabelled)");
    feed.erase(kKitCategories, "5");
    feed.erase(kKitCategories, "7");
    feed.erase(kKitCategories, "11");
    feed.upsert(kKitCategories, "9", "Type: New");
    feed.apply();
    rig.notice();
    REQUIRE(rig.until([&] { return rig.conn.content_version() == 3; }));
    CHECK(rig.conn.kit_categories() ==
          std::map<std::uint32_t, std::string>{{1, "Type: General"}, {6, "Type: Illusions (relabelled)"}, {9, "Type: New"}});
    const auto second = rig.conn.kit_categories_serial();
    CHECK(second != first);

    // A bad relabel is skipped and the label stays; a delete of one never fed changes nothing.
    feed.upsert(kKitCategories, "1", "");
    feed.upsert(kKitCategories, "6", "Type:\nIllusions");
    feed.erase(kKitCategories, "30");
    feed.apply();
    rig.notice();
    REQUIRE(rig.until([&] { return rig.conn.content_version() == 4; }));
    CHECK(rig.conn.kit_categories().at(1) == "Type: General");
    CHECK(rig.conn.kit_categories().at(6) == "Type: Illusions (relabelled)");
    CHECK(rig.conn.kit_categories_serial() == second);

    // Leaving the server takes them back: the files' categories again.
    rig.conn.disconnect();
    CHECK(rig.conn.kit_categories().empty());
    CHECK(rig.conn.kit_categories_serial() != second);
}

TEST_CASE("content feed: kit categories come from the cache at the next login, then with what changed since") {
    ClearZoneNames clear;
    ScratchDir cache("content_feed");
    FakeFeed feed;
    kit_categories(feed);
    feed.apply();
    write_cache(cache.path(), feed);
    feed.upsert(kKitCategories, "7", "Type: Buffs (changed)");
    feed.apply();
    FeedRig rig(feed, feed_world(feed), with_cache(cache.path()));
    rig.hold = true; // the cache is applied at the handshake, before any transfer
    REQUIRE(rig.to_character_select());
    CHECK(rig.conn.kit_categories() == seeded_categories());
    const auto from_cache = rig.conn.kit_categories_serial();
    CHECK(from_cache != 0);
    rig.hold = false;
    rig.conn.enter_world(test::MockCharacter{}.name);
    REQUIRE(rig.until([&] { return rig.conn.state() == ConnectionState::InZone; }));
    const auto asked = FeedRig::requests(rig.server.world_log);
    REQUIRE(asked.size() == 1);
    CHECK(asked[0].have_version == 1); // a change from version 1, not a whole copy
    CHECK(rig.conn.content_version() == 2);
    CHECK(rig.conn.kit_categories().at(7) == "Type: Buffs (changed)");
    CHECK(rig.conn.kit_categories_serial() != from_cache);
}

TEST_CASE("content feed: a whole copy replaces the kit categories held; one it lacks is gone") {
    ClearZoneNames clear;
    ScratchDir cache("content_feed");
    // The cache is ahead of the server: version 3 of this set, with a category the server no longer has.
    FakeFeed ahead;
    kit_categories(ahead);
    ahead.upsert(kKitCategories, "9", "Type: Stale");
    ahead.apply();
    ahead.apply();
    ahead.apply();
    write_cache(cache.path(), ahead);
    // The database was put back under the same set: version 1, without 7 and 9, 6 relabelled.
    FakeFeed feed;
    feed.upsert(kKitCategories, "1", "Type: General");
    feed.upsert(kKitCategories, "6", "Type: Illusions (restored)");
    feed.apply();
    FeedRig rig(feed, feed_world(feed), with_cache(cache.path()));
    rig.hold = true;
    REQUIRE(rig.to_character_select());
    auto held = seeded_categories();
    held[9] = "Type: Stale";
    CHECK(rig.conn.kit_categories() == held);
    const auto from_cache = rig.conn.kit_categories_serial();
    CHECK(from_cache != 0);
    rig.hold = false;
    rig.conn.enter_world(test::MockCharacter{}.name);
    REQUIRE(rig.until([&] { return rig.conn.state() == ConnectionState::InZone; }));
    const auto asked = FeedRig::requests(rig.server.world_log);
    REQUIRE(asked.size() == 1);
    CHECK(asked[0].have_version == 3);
    CHECK(rig.conn.content_version() == 1);
    CHECK(rig.conn.kit_categories() ==
          std::map<std::uint32_t, std::string>{{1, "Type: General"}, {6, "Type: Illusions (restored)"}});
    CHECK(rig.conn.kit_categories_serial() != from_cache);
}

TEST_CASE("content feed: another content set drops the kit categories held") {
    ClearZoneNames clear;
    FakeFeed feed;
    kit_categories(feed);
    feed.apply();
    FeedRig rig(feed, feed_world(feed));
    REQUIRE(rig.to_zone());
    REQUIRE(rig.conn.kit_categories() == seeded_categories());
    const auto fed = rig.conn.kit_categories_serial();
    // The database was replaced: a new set, whose content has no categories. Its notice reaches the zone.
    feed.set = kOtherSet;
    feed.version = 0;
    feed.rows.clear();
    feed.kept.clear();
    feed.upsert(kStrings, "6:40", "From the new database");
    feed.apply();
    rig.notice();
    REQUIRE(rig.until([&] { return rig.conn.content_set() == kOtherSet && rig.conn.content_version() == 1; }));
    CHECK(rig.conn.strings().db_string(40, 6) == "From the new database");
    CHECK(rig.conn.kit_categories().empty());
    CHECK(rig.conn.kit_categories_serial() != fed);
}

TEST_CASE("content feed: a stock server's kit categories are never the feed's, even with feed packets and a cache") {
    ClearZoneNames clear;
    ScratchDir cache("content_feed");
    FakeFeed feed;
    kit_categories(feed);
    feed.apply();
    write_cache(cache.path(), feed);
    FeedRig rig(feed, MockConfig::standard(), with_cache(cache.path()));
    live_category_file(rig);
    REQUIRE(rig.to_zone());
    rig.notice();
    rig.run_for(150ms);
    CHECK(rig.conn.kit_categories().empty());
    CHECK(rig.conn.kit_categories_serial() == 0);
    // The window lists the file's categories, as it always did.
    FellowshipWindowRig ui(rig);
    CHECK(ui.choices() == std::vector<std::string>{"All categories", "Type: General", "Type: Illusions"});
}

TEST_CASE("fellowship window: Hailstorm's fed kit categories replace the file's, live, with the window open") {
    ClearZoneNames clear;
    FakeFeed feed;
    kit_categories(feed);
    feed.apply();
    FeedRig rig(feed, feed_world(feed));
    live_category_file(rig); // the live install's 1/2, which do not match the server's kit ids
    REQUIRE(rig.to_zone());
    rig.conn.receive_zone_packet_for_test(test::roster(test::members(3)));
    REQUIRE(rig.conn.fellowship().active());
    FellowshipWindowRig ui(rig);
    ui.window->set_shown(ui.host, true);
    CHECK(ui.choices() == std::vector<std::string>{"All categories", "Type: General", "Type: Illusions", "Type: Buffs"});
    // Choosing "Type: Buffs" asks with the server's bit for it.
    REQUIRE(ui.window->combo_select(ui.host, "CampsiteFilter", 3));
    rig.run_for(100ms);
    REQUIRE_FALSE(kit_request_masks(rig.server.zone_log).empty());
    CHECK(kit_request_masks(rig.server.zone_log).back() == (1u << 7));
    const auto asked = kit_request_masks(rig.server.zone_log).size();

    // Relabelled while open: the labels follow, the choice stays, nothing is asked again.
    feed.upsert(kKitCategories, "7", "Type: Campfire Buffs");
    feed.apply();
    rig.notice();
    REQUIRE(rig.until([&] { return rig.conn.content_version() == 2; }));
    CHECK(ui.choices() == std::vector<std::string>{"All categories", "Type: General", "Type: Illusions", "Type: Campfire Buffs"});
    CHECK(ui.selected() == 3);
    rig.run_for(100ms);
    CHECK(kit_request_masks(rig.server.zone_log).size() == asked);

    // The chosen category deleted: back to all categories, and the list is asked for again with every bit.
    feed.erase(kKitCategories, "7");
    feed.apply();
    rig.notice();
    REQUIRE(rig.until([&] { return rig.conn.content_version() == 3; }));
    CHECK(ui.choices() == std::vector<std::string>{"All categories", "Type: General", "Type: Illusions"});
    CHECK(ui.selected() == 0);
    rig.run_for(100ms);
    REQUIRE(kit_request_masks(rig.server.zone_log).size() == asked + 1);
    CHECK(kit_request_masks(rig.server.zone_log).back() == 0xffffffffu);
    REQUIRE(ui.window->combo_select(ui.host, "CampsiteFilter", 2));
    rig.run_for(100ms);
    REQUIRE(kit_request_masks(rig.server.zone_log).size() == asked + 2);
    CHECK(kit_request_masks(rig.server.zone_log).back() == (1u << 6)); // the server's Illusions

    // Every category deleted: the file's categories again, so "Type: Illusions" is the file's 2.
    feed.erase(kKitCategories, "1");
    feed.erase(kKitCategories, "6");
    feed.apply();
    rig.notice();
    REQUIRE(rig.until([&] { return rig.conn.content_version() == 4; }));
    CHECK(rig.conn.kit_categories().empty());
    CHECK(ui.choices() == std::vector<std::string>{"All categories", "Type: General", "Type: Illusions"});
    CHECK(ui.selected() == 0); // the file has no category 6
    REQUIRE(ui.window->combo_select(ui.host, "CampsiteFilter", 2));
    rig.run_for(100ms);
    CHECK(kit_request_masks(rig.server.zone_log).back() == (1u << 2));
}

// ---------------------------------------------------------------- the live AA table (kCapLiveTables, kind 5)

namespace {

game::AltAbility aa_rank(std::uint32_t id, std::int32_t cost) {
    game::AltAbility a;
    a.id = id;
    a.group = static_cast<std::int32_t>(id);
    a.rank = 1;
    a.max_rank = 1;
    a.cost = cost;
    a.type = 1;
    a.classes = 0xffff;
    return a;
}

// The zone sends ranks as it does after OP_SendAATable's request, and the client holds them.
bool send_aa_table(FeedRig& rig, const std::vector<std::pair<std::uint32_t, std::int32_t>>& ranks) {
    for (const auto& [id, cost] : ranks) rig.server.zone.send_reliable(encode_send_aa_table(aa_rank(id, cost)));
    return rig.until([&] {
        return std::all_of(ranks.begin(), ranks.end(), [&](const auto& r) {
            const auto* a = rig.conn.alt_adv().get(r.first);
            return a && a->cost == r.second;
        });
    });
}

// A reset, then a marker rank: once the marker is in, the reset before it was handled (or ignored).
bool send_reset_and_marker(FeedRig& rig, std::uint32_t tables) {
    rig.server.zone.send_reliable(encode_content_reset(rig.feed.set, rig.feed.version, tables));
    return send_aa_table(rig, {{9999, 9}});
}

} // namespace

TEST_CASE("live tables: a world with capability bit 2 resets the AA table, which the server then sends again") {
    ClearZoneNames clear;
    FakeFeed feed;
    small_content(feed);
    FeedRig rig(feed, feed_world(feed, kCapContentFeed | kCapLiveTables));
    REQUIRE(rig.to_zone());
    CHECK(rig.conn.content_feed());
    CHECK(rig.conn.live_tables());
    REQUIRE(send_aa_table(rig, {{5100, 1}, {5200, 2}, {5300, 3}}));
    rig.server.zone.send_reliable(encode(RespondAA{.spent = 2, .assigned = {}, .owned = {{.id = 5200, .value = 2}}}));
    REQUIRE(rig.until([&] { return rig.conn.alt_adv().has(5200); }));
    const auto table_before = rig.conn.alt_adv().table.size();
    const auto zone_requests = FeedRig::count(rig.server.zone_log, kOpHailstoneContentRequest);

    // The server disabled 5200 and changed 5300's cost: the reset, then the whole table as it is now.
    rig.server.zone.send_reliable(encode_content_reset(feed.set, feed.version, kContentResetAaTable));
    REQUIRE(rig.until([&] { return rig.conn.alt_adv().table.empty(); }));
    CHECK(table_before >= 3);
    // Only the table: the owned list and the points spent are the character's and stay.
    CHECK(rig.conn.alt_adv().has(5200));
    CHECK(rig.conn.alt_adv().spent == 2);
    REQUIRE(send_aa_table(rig, {{5100, 1}, {5300, 4}}));
    CHECK(rig.conn.alt_adv().get(5200) == nullptr);
    CHECK(rig.conn.alt_adv().table.size() == 2);
    CHECK(rig.conn.alt_adv().owned_rank(5200) == nullptr); // owned, but no longer in the table: no effects from it
    // The reset is not part of a transfer: no request went out, and the content held is as it was.
    rig.run_for(50ms);
    CHECK(FeedRig::count(rig.server.zone_log, kOpHailstoneContentRequest) == zone_requests);
    check_small_content(rig.conn);

    // A reset naming only tables this build does not know changes nothing.
    REQUIRE(send_reset_and_marker(rig, 0x2 | 0x80000000u));
    CHECK(rig.conn.alt_adv().get(5100) != nullptr);
    CHECK(rig.conn.alt_adv().get(5300) != nullptr);
    // A bad one (cut short) is ignored too.
    AppPacket cut = encode_content_reset(feed.set, feed.version, kContentResetAaTable);
    cut.data.resize(42);
    rig.server.zone.send_reliable(cut);
    REQUIRE(send_aa_table(rig, {{9998, 1}}));
    CHECK(rig.conn.alt_adv().get(5100) != nullptr);
}

TEST_CASE("live tables: bit 2 alone takes the reset, and nothing of the feed") {
    ClearZoneNames clear;
    FakeFeed feed;
    small_content(feed);
    FeedRig rig(feed, feed_world(feed, kCapLiveTables));
    REQUIRE(rig.to_zone());
    CHECK_FALSE(rig.conn.content_feed());
    CHECK(rig.conn.live_tables());
    REQUIRE(send_aa_table(rig, {{5100, 1}}));
    rig.notice(); // the feed's packets stay unused
    rig.server.zone.send_reliable(encode_content_reset(feed.set, feed.version, kContentResetAaTable));
    REQUIRE(rig.until([&] { return rig.conn.alt_adv().table.empty(); }));
    rig.run_for(100ms);
    CHECK(FeedRig::count(rig.server.world_log, kOpHailstoneContentRequest) == 0);
    CHECK(FeedRig::count(rig.server.zone_log, kOpHailstoneContentRequest) == 0);
    check_files_only(rig.conn);
}

TEST_CASE("live tables: without bit 2 a reset is ignored and the AA table stays as RoF2's") {
    ClearZoneNames clear;
    FakeFeed feed;
    small_content(feed);
    SUBCASE("a world with the feed alone") {
        FeedRig rig(feed, feed_world(feed, kCapContentFeed));
        REQUIRE(rig.to_zone());
        CHECK(rig.conn.content_feed());
        CHECK_FALSE(rig.conn.live_tables());
        REQUIRE(send_aa_table(rig, {{5100, 1}, {5200, 2}}));
        REQUIRE(send_reset_and_marker(rig, kContentResetAaTable));
        CHECK(rig.conn.alt_adv().get(5100) != nullptr);
        CHECK(rig.conn.alt_adv().get(5200) != nullptr);
        check_small_content(rig.conn);
    }
    SUBCASE("a stock world, which sends no handshake") {
        FeedRig rig(feed, MockConfig::standard());
        REQUIRE(rig.to_zone());
        CHECK_FALSE(rig.conn.server_hello());
        CHECK_FALSE(rig.conn.live_tables());
        REQUIRE(send_aa_table(rig, {{5100, 1}, {5200, 2}}));
        REQUIRE(send_reset_and_marker(rig, kContentResetAaTable));
        CHECK(rig.conn.alt_adv().get(5100) != nullptr);
        CHECK(rig.conn.alt_adv().get(5200) != nullptr);
        // And the client asked for nothing new: no feed opcode went out.
        CHECK(FeedRig::count(rig.server.zone_log, kOpHailstoneContentRequest) == 0);
        CHECK(FeedRig::count(rig.server.world_log, kOpHailstoneContentRequest) == 0);
        // RoF2's table: a known rank id is replaced, nothing is removed.
        REQUIRE(send_aa_table(rig, {{5100, 7}}));
        CHECK(rig.conn.alt_adv().get(5200) != nullptr);
    }
}

TEST_CASE("live tables: a refill cut short by a zone change is made whole by the next zone") {
    ClearZoneNames clear;
    FakeFeed feed;
    small_content(feed);
    FeedRig rig(feed, feed_world(feed, kCapContentFeed | kCapLiveTables));
    REQUIRE(rig.to_zone());
    const auto aa_requests = [&] { return FeedRig::count(rig.server.zone_log, to_wire(Op::SendAATable)); };
    CHECK(aa_requests() == 1); // the first zone-in's, for the empty table
    REQUIRE(send_aa_table(rig, {{5100, 1}, {5200, 2}, {5300, 3}, {5400, 4}}));
    CHECK_FALSE(rig.conn.aa_table_refill());

    // The reset, then only part of the table before the player zones: the old zone's queue goes with its link.
    rig.server.zone.send_reliable(encode_content_reset(feed.set, feed.version, kContentResetAaTable));
    REQUIRE(rig.until([&] { return rig.conn.alt_adv().table.empty(); }));
    CHECK(rig.conn.aa_table_refill());
    REQUIRE(send_aa_table(rig, {{5100, 1}}));
    CHECK(rig.conn.alt_adv().table.size() == 1);

    int entries = rig.server.zone_entries;
    rig.server.request_zone_change(1, 20.0f, 10.0f, 3.0f);
    REQUIRE(rig.until([&] { return rig.server.zone_entries == entries + 1 && rig.conn.state() == ConnectionState::InZone; }));
    // The new zone is asked for the whole table although the client held part of it, and the part is dropped.
    REQUIRE(rig.until([&] { return aa_requests() == 2; }));
    CHECK_FALSE(rig.conn.aa_table_refill());
    CHECK(rig.conn.alt_adv().table.empty());
    REQUIRE(send_aa_table(rig, {{5100, 1}, {5300, 3}, {5400, 5}}));
    CHECK(rig.conn.alt_adv().table.size() == 3);
    CHECK(rig.conn.alt_adv().get(5200) == nullptr);

    // Made whole: the zone after it asks for nothing, as RoF2 does with a loaded table.
    entries = rig.server.zone_entries;
    rig.server.request_zone_change(2, 0.0f, 0.0f, 3.0f);
    REQUIRE(rig.until([&] { return rig.server.zone_entries == entries + 1 && rig.conn.state() == ConnectionState::InZone; }));
    rig.run_for(100ms);
    CHECK(aa_requests() == 2);
    CHECK(rig.conn.alt_adv().table.size() == 3);

    // A reset whose refill the session never saw through (the player logs out): the table goes with the session,
    // so the next login's zone-in asks for it whole.
    rig.server.zone.send_reliable(encode_content_reset(feed.set, feed.version, kContentResetAaTable));
    REQUIRE(rig.until([&] { return rig.conn.aa_table_refill(); }));
    REQUIRE(send_aa_table(rig, {{5100, 1}}));
    rig.conn.disconnect();
    CHECK_FALSE(rig.conn.aa_table_refill());
    CHECK(rig.conn.alt_adv().table.empty());
}

// ---------------------------------------------------------------- the server policy (domain 6, bit 1, C1)

namespace {

// The server's files as Hailstone's script lists them: a hailstone.cfg of its own (which a bit-1 client must not read
// when it has the fed policy) and one script.
void listed_files(FakeServerFiles& files) {
    files.files["hailstone.cfg"] = "[map]\nvanilla = on\n\n[client]\ndeny = on\n";
    files.files["scripts/greet.lua"] = "print('hi')\n";
}

constexpr std::uint32_t kPolicyCaps = kCapContentFeed | kCapPolicy;

ConnectionOptions with_profile(const fs::path& dir, ConnectionOptions options = quick_options()) {
    options.server_files_dir = dir;
    return options;
}

bool rules_made(const GameConnection& conn) { return conn.server_rules() && !conn.server_rules()->provisional; }

// Every value parse_server_cfg sets, as text, so two readings compare whole.
std::string describe(const plugin::Rules& r) {
    std::string out;
    auto add = [&](std::string_view name, const auto& v) {
        out += name;
        out += '=';
        if constexpr (std::is_same_v<std::decay_t<decltype(v)>, bool>) out += v ? "on" : "off";
        else if constexpr (std::is_arithmetic_v<std::decay_t<decltype(v)>>) out += std::to_string(v);
        else if constexpr (std::is_convertible_v<decltype(v), std::string_view>) out += std::string_view(v);
        else
            for (const auto& e : v) {
                if constexpr (std::is_convertible_v<decltype(e), std::string_view>) out += std::string_view(e);
                else out += e.first;
                out += ',';
            }
        out += '\n';
    };
    add("configured", r.configured);
    add("deny", r.deny_client);
    add("management_min_status", r.management_min_status);
    add("player_script_caps", r.player_script_caps);
    add("player_plugin_caps", r.player_plugin_caps);
    add("player_assets", r.player_assets);
    add("run", r.run_scripts);
    add("social_mode", static_cast<int>(r.social_mode));
    add("social_caps", r.social_caps);
    add("social_press_commands", r.social_press_commands);
    add("social_faces", r.social_faces);
    add("autoskill", r.autoskill);
    add("client_fast_camp", r.client_fast_camp);
    add("map_vanilla", r.map_vanilla);
    add("npc_collision", r.npc_collision);
    add("passable_ladders", r.passable_ladders);
    add("solid_ladders", r.solid_ladders);
    for (const auto& q : plugin::kQolRuleKeys) add(q.key, r.qol.*q.field);
    add("web_allow", r.web_allow);
    add("suggest", r.suggest_addons);
    add("addons.enabled", r.addons.enabled);
    add("addons.default_allow", r.addons.default_allow);
    add("addons.required", r.addons.required);
    add("addons.allow", r.addons.allow);
    add("addons.block", r.addons.block);
    for (const auto& [repo, v] : r.addons.minimum_versions) add("addons.minimum." + repo, v.to_string());
    add("addons.error", r.addons.error);
    add("commands.enabled", r.commands.enabled);
    add("commands.default_allow", r.commands.default_allow);
    add("commands.allow", r.commands.allow);
    add("commands.block", r.commands.block);
    add("commands.allow_groups", r.commands.allow_groups);
    add("commands.block_groups", r.commands.block_groups);
    for (const auto& [name, status] : r.commands.gm) add("commands.gm." + name, status.value_or(-1));
    add("commands.blocked_message", r.commands.blocked_message);
    add("tlos.default_allow", r.tlos.default_allow);
    add("tlos.allow", r.tlos.allow);
    add("tlos.block", r.tlos.block);
    for (const auto& [repo, names] : r.tlos.addon_allow) add("tlos.addon_allow." + repo, names);
    for (const auto& [section, keys] : r.script_sections)
        for (const auto& [key, value] : keys) add("[" + section + "] " + key, value);
    return out;
}

} // namespace

TEST_CASE("server policy: with bit 1 the fed policy is the rules, changes live, and the listed hailstone.cfg is unread") {
    ClearZoneNames clear;
    ScratchDir profile("server_policy");
    FakeFeed feed;
    small_content(feed);
    // [client] deny in the fed text does not refuse the client (Hailstorm refuses it; the client never does then).
    feed.upsert(kPolicy, "1", "[client]\ndeny = on\n\n[map]\nvanilla = off\n\n[qol]\nnpc_level = off\n");
    feed.apply();
    FakeServerFiles files;
    listed_files(files);
    FeedRig rig(feed, feed_world(feed, kPolicyCaps), with_profile(profile.path()));
    rig.on_step = [&, next = std::size_t{0}]() mutable { serve_files_step(rig.server, files, next); };
    REQUIRE(rig.to_zone());
    REQUIRE(rig.until([&] { return rules_made(rig.conn); }));
    CHECK(rig.conn.server_policy());
    CHECK(rig.conn.server_policy_fed());
    CHECK(rig.conn.state() == ConnectionState::InZone);
    const auto* rules = &*rig.conn.server_rules();
    CHECK(rules->configured);
    CHECK_FALSE(rules->map_vanilla);
    CHECK_FALSE(rules->qol.npc_level);
    CHECK(rules->dir == profile.path());
    // The files still say which scripts are the server's own.
    REQUIRE(rules->server_files.size() == 1);
    CHECK(rules->server_files[0].path == "scripts/greet.lua");
    // ...and the settings are not asked for: the server pushes them.
    CHECK(FeedRig::count(rig.server.zone_log, kOpHailstoneSettingsRequest) == 0);
    const auto first = rig.conn.server_rules_serial();

    // A version that leaves the policy alone does not make the rules again.
    feed.upsert(kStrings, "6:40", "Unrelated");
    feed.apply();
    rig.notice();
    REQUIRE(rig.until([&] { return rig.conn.content_version() == 3; }));
    CHECK(rig.conn.server_rules_serial() == first);

    // Changed live, in the zone: the rules follow without a zone change.
    feed.upsert(kPolicy, "1", "[map]\nvanilla = on\n");
    feed.apply();
    rig.notice();
    REQUIRE(rig.until([&] { return rig.conn.content_version() == 4; }));
    CHECK(rig.conn.server_rules_serial() != first);
    rules = &*rig.conn.server_rules();
    CHECK(rules->configured);
    CHECK(rules->map_vanilla);
    CHECK(rules->qol.npc_level);
    CHECK(rules->server_files.size() == 1);
    const auto second = rig.conn.server_rules_serial();

    // Deleted (Hailstorm's empty policy): no rules, as a server without hailstone.cfg; the file is still not read.
    feed.erase(kPolicy, "1");
    feed.apply();
    rig.notice();
    REQUIRE(rig.until([&] { return rig.conn.content_version() == 5; }));
    CHECK(rig.conn.server_rules_serial() != second);
    CHECK(rig.conn.server_policy_fed());
    CHECK_FALSE(rig.conn.server_rules()->configured);
    CHECK_FALSE(rig.conn.server_rules()->map_vanilla);
    CHECK(rig.conn.state() == ConnectionState::InZone);

    // A new policy, which holds through a zone change.
    feed.upsert(kPolicy, "1", "[qol]\nmap_npcs = off\n");
    feed.apply();
    rig.notice();
    REQUIRE(rig.until([&] { return rig.conn.content_version() == 6; }));
    CHECK_FALSE(rig.conn.server_rules()->qol.map_npcs);
    const int entries = rig.server.zone_entries;
    rig.server.request_zone_change(1, 20.0f, 10.0f, 3.0f);
    REQUIRE(rig.until([&] { return rig.server.zone_entries == entries + 1 && rig.conn.state() == ConnectionState::InZone; }));
    rig.run_for(100ms);
    REQUIRE(rig.conn.server_rules());
    CHECK_FALSE(rig.conn.server_rules()->qol.map_npcs);
    CHECK(rig.conn.server_policy_fed());
}

TEST_CASE("server policy: without bit 1 the listed hailstone.cfg is the rules, whatever domain 6 holds") {
    ClearZoneNames clear;
    ScratchDir profile("server_policy");
    FakeFeed feed;
    small_content(feed);
    feed.upsert(kPolicy, "1", "[map]\nvanilla = off\n\n[qol]\nnpc_level = off\n");
    feed.apply();
    FakeServerFiles files;
    files.files["hailstone.cfg"] = "[map]\nvanilla = on\n";
    FeedRig rig(feed, feed_world(feed, kCapContentFeed), with_profile(profile.path()));
    rig.on_step = [&, next = std::size_t{0}]() mutable { serve_files_step(rig.server, files, next); };
    REQUIRE(rig.to_zone());
    REQUIRE(rig.until([&] { return rules_made(rig.conn); }));
    CHECK_FALSE(rig.conn.server_policy());
    CHECK_FALSE(rig.conn.server_policy_fed());
    CHECK(rig.conn.content_version() == 2); // the feed itself runs
    CHECK(rig.conn.server_rules()->configured);
    CHECK(rig.conn.server_rules()->map_vanilla);
    CHECK(rig.conn.server_rules()->qol.npc_level);
    // The settings are asked for, as always.
    REQUIRE(rig.until([&] { return FeedRig::count(rig.server.zone_log, kOpHailstoneSettingsRequest) == 1; }));
    // A live domain-6 change is carried and does nothing.
    const auto serial = rig.conn.server_rules_serial();
    feed.upsert(kPolicy, "1", "[map]\nvanilla = off\n");
    feed.apply();
    rig.notice();
    REQUIRE(rig.until([&] { return rig.conn.content_version() == 3; }));
    CHECK(rig.conn.server_rules_serial() == serial);
    CHECK(rig.conn.server_rules()->map_vanilla);

    // And a listed [client] deny still refuses the client there, as before.
    ScratchDir other("server_policy");
    FakeFeed denying;
    small_content(denying);
    FakeServerFiles deny_files;
    deny_files.files["hailstone.cfg"] = "[client]\ndeny = on\n";
    FeedRig refused(denying, feed_world(denying, kCapContentFeed), with_profile(other.path()));
    refused.on_step = [&, next = std::size_t{0}]() mutable { serve_files_step(refused.server, deny_files, next); };
    REQUIRE(refused.to_character_select());
    refused.conn.enter_world(test::MockCharacter{}.name);
    REQUIRE(refused.until([&] { return refused.conn.state() == ConnectionState::Disconnected; }));
    CHECK(refused.conn.error() == "This server does not allow Hailstone. Please contact the server owner.");
}

TEST_CASE("server policy: with bit 1 and nothing fed, the listed hailstone.cfg is the rules until the feed brings one") {
    ClearZoneNames clear;
    ScratchDir profile("server_policy");
    FakeFeed feed;
    small_content(feed);
    feed.upsert(kPolicy, "1", "[qol]\nnpc_class = off\n");
    feed.apply();
    feed.answer = false; // the login's first transfer fails, and there is no cache
    FakeServerFiles files;
    files.files["hailstone.cfg"] = "[map]\nvanilla = on\n";
    ManualClock clock;
    auto options = with_profile(profile.path());
    options.session.clock = clock.source();
    fuzz::QuietLog quiet;
    FeedRig rig(feed, feed_world(feed, kPolicyCaps), options);
    rig.on_step = [&, next = std::size_t{0}]() mutable { serve_files_step(rig.server, files, next); };
    REQUIRE(rig.to_character_select());
    rig.conn.enter_world(test::MockCharacter{}.name);
    clock.hold();
    bool made = false;
    for (int i = 0; i < 20000 && !made; ++i) {
        clock.advance(std::chrono::milliseconds(20));
        rig.step();
        std::this_thread::sleep_for(1ms);
        made = rig.conn.state() == ConnectionState::InZone && rules_made(rig.conn);
    }
    REQUIRE(made);
    CHECK(rig.conn.content_version() == 0);
    CHECK(rig.conn.server_policy());
    CHECK_FALSE(rig.conn.server_policy_fed());
    CHECK(rig.conn.server_rules()->configured);
    CHECK(rig.conn.server_rules()->map_vanilla);
    CHECK(rig.conn.server_rules()->qol.npc_class);

    // The zone's notice brings the feed after all: the fed policy replaces the file's, live.
    feed.answer = true;
    const auto serial = rig.conn.server_rules_serial();
    rig.notice();
    REQUIRE(rig.until([&] { return rig.conn.content_version() == 2; }));
    CHECK(rig.conn.server_policy_fed());
    CHECK(rig.conn.server_rules_serial() != serial);
    CHECK_FALSE(rig.conn.server_rules()->map_vanilla);
    CHECK_FALSE(rig.conn.server_rules()->qol.npc_class);
}

TEST_CASE("server policy: a cache without domain 6 is no policy only once the server confirms its version") {
    ClearZoneNames clear;
    ScratchDir dir("server_policy");
    FakeFeed feed;
    small_content(feed);
    // The cache was written before the server fed domain 6 (a pre-N8c build of the same content set): version 1, no
    // policy row. The server now feeds one, at version 2.
    write_cache(dir.path(), feed);
    feed.upsert(kPolicy, "1", "[qol]\nnpc_class = off\n");
    feed.apply();
    feed.answer = false; // and the login's first transfer fails
    FakeServerFiles files;
    files.files["hailstone.cfg"] = "[map]\nvanilla = on\n";
    ManualClock clock;
    auto options = with_profile(dir.path(), with_cache(dir.path()));
    options.session.clock = clock.source();
    fuzz::QuietLog quiet;
    FeedRig rig(feed, feed_world(feed, kPolicyCaps), options);
    rig.on_step = [&, next = std::size_t{0}]() mutable { serve_files_step(rig.server, files, next); };
    REQUIRE(rig.to_character_select());
    rig.conn.enter_world(test::MockCharacter{}.name);
    clock.hold();
    bool made = false;
    for (int i = 0; i < 20000 && !made; ++i) {
        clock.advance(std::chrono::milliseconds(20));
        rig.step();
        std::this_thread::sleep_for(1ms);
        made = rig.conn.state() == ConnectionState::InZone && rules_made(rig.conn);
    }
    REQUIRE(made);
    // The cache's version, unconfirmed and without the row: the listed hailstone.cfg is the policy, not "none".
    CHECK(rig.conn.content_version() == 1);
    CHECK_FALSE(rig.conn.server_policy_fed());
    CHECK(rig.conn.server_rules()->configured);
    CHECK(rig.conn.server_rules()->map_vanilla);

    // The zone's notice brings version 2 and its row: the fed policy, live.
    feed.answer = true;
    rig.notice();
    REQUIRE(rig.until([&] { return rig.conn.content_version() == 2; }));
    CHECK(rig.conn.server_policy_fed());
    CHECK_FALSE(rig.conn.server_rules()->map_vanilla);
    CHECK_FALSE(rig.conn.server_rules()->qol.npc_class);

    // The server empties its policy; a later login finds the cache current (the server confirms it at the
    // handshake, nothing is transferred): no row then means no policy.
    feed.erase(kPolicy, "1");
    feed.apply();
    rig.notice();
    REQUIRE(rig.until([&] { return rig.conn.content_version() == 3; }));
    rig.conn.disconnect();
    core::file_writer().flush();
    FeedRig next(feed, feed_world(feed, kPolicyCaps), with_profile(dir.path(), with_cache(dir.path())));
    next.on_step = [&, n = std::size_t{0}]() mutable { serve_files_step(next.server, files, n); };
    REQUIRE(next.to_zone());
    REQUIRE(next.until([&] { return rules_made(next.conn); }));
    CHECK(FeedRig::requests(next.server.world_log).empty());
    CHECK(next.conn.content_version() == 3);
    CHECK(next.conn.server_policy_fed());
    CHECK_FALSE(next.conn.server_rules()->configured);
    CHECK_FALSE(next.conn.server_rules()->map_vanilla);
}

TEST_CASE("server policy: a later world without bit 1 puts the rules back on the files and asks for the status") {
    ClearZoneNames clear;
    ScratchDir profile("server_policy");
    FakeFeed feed;
    small_content(feed);
    feed.upsert(kPolicy, "1", "[map]\nvanilla = off\n");
    feed.apply();
    FakeServerFiles files;
    files.files["hailstone.cfg"] = "[map]\nvanilla = on\n";
    FeedRig rig(feed, feed_world(feed, kPolicyCaps), with_profile(profile.path()));
    rig.on_step = [&, next = std::size_t{0}]() mutable { serve_files_step(rig.server, files, next); };
    REQUIRE(rig.to_zone());
    REQUIRE(rig.until([&] { return rules_made(rig.conn); }));
    REQUIRE(rig.conn.server_policy_fed());
    CHECK_FALSE(rig.conn.server_rules()->map_vanilla);
    rig.server.zone.send_reliable(encode(HailstoneSession{0, 250}));
    REQUIRE(rig.until([&] { return rig.conn.command_account_status() == 250; }));
    CHECK(FeedRig::count(rig.server.zone_log, kOpHailstoneSettingsRequest) == 0);
    const auto serial = rig.conn.server_rules_serial();

    // The world restarts with the feed off while the player zones: its hello lacks bit 1.
    rig.server.config.hailstone_hello->caps = 0;
    const int entries = rig.server.zone_entries;
    rig.server.request_zone_change(2, 0.0f, 0.0f, 3.0f);
    REQUIRE(rig.until([&] { return rig.server.zone_entries == entries + 1 && rig.conn.state() == ConnectionState::InZone; }));
    rig.run_for(100ms);
    CHECK_FALSE(rig.conn.server_policy());
    CHECK_FALSE(rig.conn.server_policy_fed());
    CHECK(rig.conn.server_rules_serial() != serial);
    CHECK(rig.conn.server_rules()->configured);
    CHECK(rig.conn.server_rules()->map_vanilla);
    // The status is then a stock server's: asked of the zone at the zone-in, and its answer is the status.
    REQUIRE(rig.until([&] { return FeedRig::count(rig.server.zone_log, kOpHailstoneSettingsRequest) == 1; }));
    rig.server.zone.send_reliable(encode(HailstoneSettings{0, 250}));
    REQUIRE(rig.until([&] { return rig.conn.command_account_status() == 250; }));
    // And the zone's OP_HailstoneSession is no longer heeded.
    rig.server.zone.send_reliable(encode(HailstoneSession{0, 100}));
    rig.run_for(100ms);
    CHECK(rig.conn.command_account_status() == 250);
}

TEST_CASE("server policy: Hailstorm's renderings read to the rules their hailstone.cfg sets") {
    // tests/data/policy/: the server's own vectors (Hailstorm tests/fixtures/policy/, README.md there). The server
    // renders the client's form of each valid case; parse_server_cfg must read it as it reads the admin's file, so a
    // key the server learns and the client does not (or the other way) shows here.
    const fs::path dir = fs::path(HAILSTONE_TEST_DATA_DIR) / "policy";
    int compared = 0;
    for (const auto& entry : fs::directory_iterator(dir)) {
        if (entry.path().extension() != ".expect") continue;
        CAPTURE(entry.path().filename().string());
        const auto expect = read_text_file(entry.path());
        REQUIRE(expect);
        const auto marker = expect->find("--- client\n");
        if (marker == std::string::npos) continue; // an error case: the server never renders it
        const std::string rendering = expect->substr(marker + 11);
        auto cfg_path = entry.path();
        cfg_path.replace_extension(".cfg");
        const auto cfg = read_text_file(cfg_path);
        REQUIRE(cfg);
        auto from_file = plugin::parse_server_cfg(*cfg);
        const auto from_feed = plugin::parse_server_cfg(rendering);
        // [client] min_build is the server's and is left out of the client's form; the client never read it.
        CHECK(describe(from_feed) == describe(from_file));
        ++compared;
    }
    CHECK(compared >= 10);
}
