// playprobe's resume steps, the parts that read no connection (tools/resume_probe_checks.h; Hailstorm's
// client-resume.md, slice C5-0): OP_HailstoneResume as the probe reads it, the hello it writes, the token's fields it
// reports, the --cap / --nocap rewrite of the world login's hello, and each step's words.
#include <doctest/doctest.h>

#include <chrono>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "../tools/resume_probe_checks.h"
#include "core/byte_io.h"
#include "net/movement_packets.h"
#include "net/packet_io.h"
#include "net/world_packets.h"

using namespace hailstone;
using namespace hailstone::probe;

namespace {

ResumeToken make_token(std::uint32_t generation, std::uint32_t expires_at) {
    ByteWriter w;
    w.le<std::uint32_t>(kResumeTokenMagic);
    w.le<std::uint8_t>(1);           // format
    w.le<std::uint8_t>(7);           // key id
    w.le<std::uint16_t>(1);          // flags
    w.le<std::uint64_t>(0x1122334455667788ull);
    w.le<std::uint32_t>(42);         // character
    w.le<std::uint32_t>(9);          // account
    w.le<std::uint32_t>(2);          // zone
    w.le<std::uint16_t>(0);          // instance
    w.le<std::uint16_t>(318);        // entity
    w.le<std::uint32_t>(generation);
    w.le<std::uint32_t>(expires_at - 120);
    w.le<std::uint32_t>(expires_at);
    w.le<std::uint32_t>(0xf);        // caps
    w.le<std::uint16_t>(1);          // protocol
    w.le<std::uint16_t>(0);
    w.le<std::uint32_t>(3);          // issuer
    w.zeros(8);
    w.zeros(32);                     // mac
    ResumeToken t{};
    REQUIRE(w.size() == t.size());
    std::copy(w.data().begin(), w.data().end(), t.begin());
    return t;
}

std::uint32_t u32_at(const net::AppPacket& p, std::size_t at) {
    ByteReader r(std::span<const std::byte>(p.data).subspan(at, 4));
    return r.le<std::uint32_t>();
}

} // namespace

TEST_CASE("resume probe: an offer as client-resume.md 4.1 lays it out") {
    ResumePacket offer;
    offer.kind = 1;
    offer.silence_ms = 2000;
    offer.window_s = 90;
    offer.refresh_s = 30;
    offer.token = make_token(5, 1000);
    offer.targets = {{1, 7001, "192.0.2.10"}, {2, 7002, "zonehost-b"}};
    const auto p = encode_resume(offer);
    CHECK(p.opcode == 0x1443);
    CHECK(p.data.size() == 116 + 4 + 10 + 4 + 10); // ≤ 250
    CHECK(u32_at(p, 0) == 0x53525348);
    CHECK(std::to_integer<int>(p.data[18]) == 2);  // target count
    CHECK(std::to_integer<int>(p.data[20]) == 'H'); // the token starts at 20 ("HSRT")
    const auto v = decode_resume(p);
    REQUIRE(v);
    CHECK(v->known);
    CHECK(v->kind == 1);
    CHECK(v->silence_ms == 2000);
    CHECK(v->window_s == 90);
    CHECK(v->refresh_s == 30);
    REQUIRE(v->targets.size() == 2);
    CHECK(v->targets[0].role == 1);
    CHECK(v->targets[0].host == "192.0.2.10");
    CHECK(v->targets[0].port == 7001);
    CHECK(v->targets[1].host == "zonehost-b");
    const auto info = token_info(v->token);
    REQUIRE(info);
    CHECK(info->generation == 5);
    CHECK(info->expires_at == 1000);
    CHECK(info->issued_at == 880);
    CHECK(info->key_id == 7);
    CHECK(info->session == 0x1122334455667788ull);
    CHECK(info->character_id == 42);
    CHECK(info->entity_id == 318);
    CHECK(info->issuer == 3);
    CHECK(describe(*v).find("generation 5") != std::string::npos);
    // Every shorter packet is refused, never read past its end.
    for (std::size_t n = 0; n < p.data.size(); ++n) {
        net::AppPacket cut(p.opcode, std::vector<std::byte>(p.data.begin(), p.data.begin() + static_cast<std::ptrdiff_t>(n)));
        CHECK_FALSE(decode_resume(cut));
    }
    // Bytes past the known fields are ignored (a later format appends).
    auto longer = p;
    longer.data.resize(longer.data.size() + 9);
    CHECK(decode_resume(longer));
}

TEST_CASE("resume probe: move, accepted, refused and the resync bracket") {
    ResumePacket move;
    move.kind = 2;
    move.move_id = 77;
    move.flags = 1;
    move.deadline_s = 30;
    move.token = make_token(6, 2000);
    move.targets = {{1, 7100, "t"}};
    auto v = decode_resume(encode_resume(move));
    REQUIRE(v);
    CHECK(v->move_id == 77);
    CHECK(v->flags == 1);
    CHECK(v->deadline_s == 30);
    CHECK(token_info(v->token)->generation == 6);

    ResumePacket acc;
    acc.kind = 3;
    acc.flags = 8;
    acc.player_id = 318;
    acc.resync_id = 4;
    const auto ap = encode_resume(acc);
    CHECK(ap.data.size() == 24);
    v = decode_resume(ap);
    REQUIRE(v);
    CHECK(v->player_id == 318);
    CHECK(v->resync_id == 4);
    CHECK(v->flags == 8);

    ResumePacket ref;
    ref.kind = 4;
    ref.reason = 3;
    ref.retry_ms = 500;
    ref.targets = {{1, 7001, std::string(63, 'h')}};
    const auto rp = encode_resume(ref);
    CHECK(rp.data.size() == 83); // the largest refused
    v = decode_resume(rp);
    REQUIRE(v);
    CHECK(v->reason == 3);
    CHECK(v->retry_ms == 500);
    REQUIRE(v->targets.size() == 1);
    CHECK(v->targets[0].host.size() == 63);
    CHECK(describe(*v).find("not owner") != std::string::npos);
    ref.targets.clear();
    ref.reason = 2;
    const auto bare = encode_resume(ref);
    CHECK(bare.data.size() == 16);
    v = decode_resume(bare);
    REQUIRE(v);
    CHECK(v->targets.empty());
    CHECK(describe(*v).find("expired") != std::string::npos);

    ResumePacket begin;
    begin.kind = 5;
    begin.resync_id = 4;
    begin.scope = 0x7f;
    begin.resync_reason = 3;
    begin.spawn_count = 120;
    CHECK(encode_resume(begin).data.size() == 24);
    v = decode_resume(encode_resume(begin));
    REQUIRE(v);
    CHECK(v->scope == 0x7f);
    CHECK(v->resync_reason == 3);
    CHECK(v->spawn_count == 120);

    ResumePacket end;
    end.kind = 6;
    end.resync_id = 4;
    end.spawns_sent = 119;
    end.id_hash = 0xdeadbeef;
    CHECK(encode_resume(end).data.size() == 20);
    v = decode_resume(encode_resume(end));
    REQUIRE(v);
    CHECK(v->spawns_sent == 119);
    CHECK(v->id_hash == 0xdeadbeef);
}

TEST_CASE("resume probe: another opcode, magic, format or kind") {
    ResumePacket acc;
    acc.kind = 3;
    auto p = encode_resume(acc);
    auto other = p;
    other.opcode = 0x1444; // stock OP_GuildRemove
    CHECK_FALSE(decode_resume(other));
    auto bad_magic = p;
    bad_magic.data[0] = std::byte{0};
    CHECK_FALSE(decode_resume(bad_magic));
    auto kind9 = p;
    kind9.data[6] = std::byte{9};
    auto v = decode_resume(kind9);
    REQUIRE(v);
    CHECK_FALSE(v->known);
    auto format2 = p;
    format2.data[4] = std::byte{2};
    v = decode_resume(format2);
    REQUIRE(v);
    CHECK_FALSE(v->known);
    CHECK(describe(*v).find("not known") != std::string::npos);
    CHECK_FALSE(token_info(ResumeToken{}));
}

TEST_CASE("resume probe: the hello is 136 bytes with the token at 40") {
    ResumeHello h;
    h.flags = 2;
    h.attempt = 3;
    h.move_id = 77;
    h.x = 1.5f;
    h.y = -20.0f;
    h.z = 3.25f;
    h.heading = 128.0f;
    h.target_id = 99;
    h.token = make_token(5, 1000);
    const auto p = encode_resume_hello(h);
    CHECK(p.opcode == 0x1445);
    REQUIRE(p.data.size() == 136);
    CHECK(u32_at(p, 0) == 0x51525348);
    CHECK(u32_at(p, 4) == 0x00010001); // format 1, kind 1
    CHECK(u32_at(p, 8) == 2);
    CHECK(u32_at(p, 16) == 77);
    CHECK(u32_at(p, 36) == 99);
    CHECK(u32_at(p, 40) == kResumeTokenMagic);
    const auto back = decode_resume_hello(p);
    REQUIRE(back);
    CHECK(back->attempt == 3);
    CHECK(back->x == 1.5f);
    CHECK(back->y == -20.0f);
    CHECK(back->heading == 128.0f);
    CHECK(back->token == h.token);
    auto cut = p;
    cut.data.pop_back();
    CHECK_FALSE(decode_resume_hello(cut)); // 135 bytes is no hello
}

TEST_CASE("resume probe: the spawn id hash is FNV-1a over the sorted ids") {
    CHECK(spawn_id_hash({}) == 2166136261u);
    CHECK(spawn_id_hash({70000, 3, 1}) == 3909055557u);
    CHECK(spawn_id_hash({1, 3, 70000}) == spawn_id_hash({3, 70000, 1}));
    CHECK(spawn_id_hash({1, 2}) != spawn_id_hash({1, 3}));
    // Each id is its 4 little-endian bytes: id 1 is 01 00 00 00, hashed by hand here.
    std::uint32_t h = 2166136261u;
    for (const std::uint32_t b : {1u, 0u, 0u, 0u}) {
        h ^= b;
        h *= 16777619u;
    }
    CHECK(spawn_id_hash({1}) == h);
    CHECK(spawn_id_hash({1, 1}) == h); // an id counts once
}

TEST_CASE("resume probe: --cap and --nocap rewrite only the hello's caps") {
    CHECK(cap_mask("resume") == kProbeCapResume);
    CHECK(cap_mask("RESUME") == kProbeCapResume);
    CHECK(cap_mask("feed") == net::kCapContentFeed);
    CHECK(cap_mask("policy") == net::kCapPolicy);
    CHECK(cap_mask("live-tables") == net::kCapLiveTables);
    CHECK(cap_mask("select-message") == net::kCapSelectMessage);
    CHECK(cap_mask("Select-Message") == 16u);
    CHECK(cap_mask("3") == kProbeCapResume);
    CHECK(cap_mask("31") == (1u << 31));
    CHECK_FALSE(cap_mask("32"));
    CHECK_FALSE(cap_mask("-1"));
    CHECK_FALSE(cap_mask("resumes"));
    CHECK_FALSE(cap_mask(""));

    net::LoginInfo info;
    info.account_id = "12";
    info.session_key = "abcdefghij";
    info.custom_files_key = "files";
    info.hello = net::ClientHello{.content_version = 9, .build = "0.7.6"};
    net::AppPacket p = net::encode(info);
    const auto before = p.data;
    const auto caps = set_hello_caps(p, kProbeCapResume, 0);
    REQUIRE(caps);
    CHECK(*caps == (net::kClientCaps | kProbeCapResume));
    ByteReader r(std::span<const std::byte>(p.data).subspan(net::kClientHelloOffset, net::kClientHelloSize));
    const auto hello = net::read_client_hello(r);
    REQUIRE(hello);
    CHECK(hello->caps == (net::kClientCaps | kProbeCapResume));
    CHECK(hello->build == "0.7.6");
    CHECK(hello->content_version == 9);
    for (std::size_t i = 0; i < p.data.size(); ++i)
        if (i < net::kClientHelloOffset + 8 || i >= net::kClientHelloOffset + 12) CHECK(p.data[i] == before[i]);
    // --nocap resume after it (the client asks for bit 3 itself since CR1), and a stock login without the hello is
    // left alone.
    CHECK((net::kClientCaps & kProbeCapResume) != 0);
    CHECK(set_hello_caps(p, 0, kProbeCapResume) == (net::kClientCaps & ~kProbeCapResume));
    CHECK(set_hello_caps(p, 0, net::kCapPolicy) == (net::kClientCaps & ~net::kCapPolicy & ~kProbeCapResume));
    net::LoginInfo stock_info;
    stock_info.account_id = "12";
    stock_info.session_key = "abcdefghij";
    net::AppPacket stock = net::encode(stock_info);
    const auto stock_before = stock.data;
    CHECK_FALSE(set_hello_caps(stock, kProbeCapResume, 0));
    CHECK(stock.data == stock_before);
}

TEST_CASE("resume probe: inject-resync's words and its bracket") {
    CHECK(inject_resync_args("inject-resync swept") == true);
    CHECK(inject_resync_args("inject-resync ignored") == false);
    CHECK_FALSE(inject_resync_args("inject-resync"));
    CHECK_FALSE(inject_resync_args("inject-resync held"));
    CHECK_FALSE(inject_resync_args("inject-resync swept extra"));
    const auto [begin, end] = injected_resync();
    CHECK(begin.kind == 5);
    CHECK(end.kind == 6);
    CHECK(begin.resync_id == kInjectedResyncId);
    CHECK(end.resync_id == kInjectedResyncId);
    CHECK(begin.scope == net::kResyncScopeSpawns);
    const auto b = net::decode_resume(encode_resume(begin));
    REQUIRE(b);
    CHECK(b->scope == 1);
    CHECK(b->resync_id == kInjectedResyncId);
}

TEST_CASE("resume probe: inject-offer's words and its offer") {
    CHECK(inject_args("inject-offer held") == true);
    CHECK(inject_args("inject-offer ignored") == false);
    CHECK_FALSE(inject_args("inject-offer"));
    CHECK_FALSE(inject_args("inject-offer maybe"));
    CHECK_FALSE(inject_args("inject-offer held extra"));
    CHECK_FALSE(inject_args("status held"));
    // The offer goes through the client's own decoder whole: one owner, nothing a server would name.
    const auto v = decode_resume(encode_resume(injected_offer()));
    REQUIRE(v);
    CHECK(v->known);
    CHECK(v->kind == 1);
    REQUIRE(v->targets.size() == 1);
    CHECK(v->targets[0].role == 1);
    CHECK(v->targets[0].host == "192.0.2.1");
}

TEST_CASE("resume probe: inject-move's words and its move") {
    CHECK(inject_move_args("inject-move followed") == true);
    CHECK(inject_move_args("inject-move ignored") == false);
    CHECK_FALSE(inject_move_args("inject-move"));
    CHECK_FALSE(inject_move_args("inject-move held"));
    CHECK_FALSE(inject_move_args("inject-move followed extra"));
    CHECK_FALSE(inject_move_args("inject-offer followed"));
    // Without an offer: the documentation address and a token of zeros, through the client's own decoder.
    auto v = decode_resume(encode_resume(injected_move(std::nullopt)));
    REQUIRE(v);
    CHECK(v->known);
    CHECK(v->kind == 2);
    CHECK(v->move_id == kInjectedMoveId);
    REQUIRE(v->targets.size() == 1);
    CHECK(v->targets[0].host == "192.0.2.1");
    CHECK(v->token == ResumeToken{});
    // With one: the offer's own hosts and token.
    ResumePacket offer = injected_offer();
    offer.targets = {{net::kResumeRoleOwner, 7010, "192.0.2.5"}, {net::kResumeRoleBackup, 7011, "192.0.2.6"}};
    offer.token.fill(std::byte{7});
    v = decode_resume(encode_resume(injected_move(offer)));
    REQUIRE(v);
    CHECK(v->targets == offer.targets);
    CHECK(v->token == offer.token);
    // The last resume's line says a move's.
    net::ResumeSummary s;
    s.move = true;
    s.move_id = 12;
    s.gap = std::chrono::milliseconds(300);
    CHECK(describe_resume(s).find("300 ms since move 12") != std::string::npos);
}

TEST_CASE("resume probe: the steps' words") {
    CHECK(seconds_arg("10") == 10000);
    CHECK(seconds_arg("2.5") == 2500);
    CHECK(seconds_arg("200") == 200000);
    CHECK_FALSE(seconds_arg("0"));
    CHECK_FALSE(seconds_arg("-1"));
    CHECK_FALSE(seconds_arg("3601"));
    CHECK_FALSE(seconds_arg("10s"));
    CHECK_FALSE(seconds_arg(""));

    using SE = StatusArgs::Expect;
    CHECK(status_args("status")->expect == SE::None);
    CHECK(status_args("status offered")->expect == SE::Offered);
    CHECK(status_args("status not-offered")->expect == SE::NotOffered);
    CHECK(status_args("status granted")->expect == SE::Granted);
    CHECK(status_args("status not-granted")->expect == SE::NotGranted);
    CHECK(status_args("status max-gap 600")->value == 600);
    CHECK(status_args("status max-gap 600")->expect == SE::MaxGap);
    CHECK(status_args("status offers 3")->expect == SE::Offers);
    CHECK(status_args("status merged")->expect == SE::Merged);
    CHECK_FALSE(status_args("status merged 1"));
    CHECK(find_args("Guard_Bob")->name == "Guard_Bob"); // find NAME [MIN_POINTS]
    CHECK(find_args("Guard_Bob")->min_points == 0);
    CHECK(find_args("rat 2")->min_points == 2);
    CHECK(find_args("rat 0")->min_points == 0);
    CHECK_FALSE(find_args(""));
    CHECK_FALSE(find_args("rat -1"));
    CHECK_FALSE(find_args("rat 2x"));
    CHECK_FALSE(find_args("rat 1001"));
    CHECK_FALSE(find_args("rat 2 3"));
    CHECK(status_args("status asks 0")->expect == SE::Asks); // CR5: none sent counts
    CHECK(status_args("status asks 0")->value == 0);
    CHECK(status_args("status asks 2")->value == 2);
    CHECK_FALSE(status_args("status asks"));
    CHECK_FALSE(status_args("status asks -1"));
    CHECK_FALSE(status_args("status offers 0"));
    CHECK_FALSE(status_args(""));
    CHECK_FALSE(status_args("state"));
    CHECK_FALSE(status_args("status maybe"));
    CHECK_FALSE(status_args("status max-gap"));
    CHECK(status_args("status resumed 0")->expect == SE::Resumed); // CR3
    CHECK(status_args("status resumed 2")->value == 2);
    CHECK(status_args("status banner")->expect == SE::Banner);
    CHECK_FALSE(status_args("status resumed"));
    CHECK_FALSE(status_args("status resumed -1"));
    CHECK_FALSE(status_args("status banner 1"));
    CHECK_FALSE(status_args("status max-gap 0"));
    CHECK_FALSE(status_args("status offers 2x"));
    CHECK_FALSE(status_args("status offered extra"));
    CHECK(status_args("status takeovers 0")->expect == SE::Takeovers); // CR6
    CHECK(status_args("status takeovers 1")->value == 1);
    CHECK_FALSE(status_args("status takeovers"));
    CHECK_FALSE(status_args("status takeovers -1"));
    CHECK(status_args("status cleared cast")->expect == SE::Cleared);
    CHECK(status_args("status cleared cast")->value == 1);
    CHECK(status_args("status cleared nothing")->value == 0);
    CHECK_FALSE(status_args("status cleared"));
    CHECK_FALSE(status_args("status cleared loot"));
    CHECK(begin_cast_args("begin-cast 1") == 1);
    CHECK(begin_cast_args("begin-cast 12") == 12);
    CHECK_FALSE(begin_cast_args("begin-cast 0"));
    CHECK_FALSE(begin_cast_args("begin-cast 13"));
    CHECK_FALSE(begin_cast_args("begin-cast"));
    CHECK_FALSE(begin_cast_args("begin-cast 3x"));
    CHECK_FALSE(begin_cast_args("status takeovers 1"));

    using T = HelloArgs::Token;
    using HE = HelloArgs::Expect;
    auto h = hello_args("");
    REQUIRE(h);
    CHECK(h->token == T::Newest);
    CHECK(h->to.empty());
    CHECK(h->expect == HE::None);
    CHECK(h->wait_ms == 2000);
    h = hello_args("tampered expect refused 1");
    REQUIRE(h);
    CHECK(h->token == T::Tampered);
    CHECK(h->expect == HE::Refused);
    CHECK(h->reason == 1);
    h = hello_args("first to owner expect refused");
    REQUIRE(h);
    CHECK(h->token == T::First);
    CHECK(h->to == "owner");
    CHECK(h->reason == 0);
    h = hello_args("zero to world expect no-answer wait 3");
    REQUIRE(h);
    CHECK(h->token == T::Zero);
    CHECK(h->to == "world");
    CHECK(h->expect == HE::NoAnswer);
    CHECK(h->wait_ms == 3000);
    h = hello_args("replay to 192.0.2.4:7001 expect accepted");
    REQUIRE(h);
    CHECK(h->token == T::Replay);
    CHECK(h->to == "192.0.2.4:7001");
    CHECK(h->expect == HE::Accepted);
    h = hello_args("engine to owner expect refused 6"); // CR3: the engine's last token, replayed
    REQUIRE(h);
    CHECK(h->token == T::Engine);
    CHECK(h->to == "owner");
    CHECK(h->reason == 6);
    CHECK(hello_args("expect not-offered")->expect == HE::NotOffered);
    CHECK(hello_args("to zone")->to == "zone");
    CHECK(hello_args("to backup")->to == "backup");
    CHECK_FALSE(hello_args("stale"));
    CHECK_FALSE(hello_args("to nowhere"));
    CHECK_FALSE(hello_args("to host:99999"));
    CHECK_FALSE(hello_args("expect"));
    CHECK_FALSE(hello_args("expect maybe"));
    CHECK_FALSE(hello_args("expect refused 0"));
    CHECK_FALSE(hello_args("wait 61"));
    CHECK_FALSE(hello_args("to zone to world"));
    CHECK_FALSE(hello_args("newest newest"));

    CHECK(host_port("zone.example:7000") == std::pair<std::string, std::uint16_t>{"zone.example", 7000});
    CHECK(host_port("[::1]:7000") == std::pair<std::string, std::uint16_t>{"::1", 7000});
    CHECK_FALSE(host_port("7000"));
    CHECK_FALSE(host_port(":7000"));
    CHECK_FALSE(host_port("host:"));
    CHECK_FALSE(host_port("host:0"));

    const auto d = link_death_args("170 200");
    REQUIRE(d);
    CHECK(d->min_ms == 170000);
    CHECK(d->max_ms == 200000);
    CHECK(link_death_args("0 30")->min_ms == 0);
    CHECK_FALSE(link_death_args("30 10"));
    CHECK_FALSE(link_death_args("30"));
    CHECK_FALSE(link_death_args("a b"));

    CHECK(spawns_kept_args("")->empty());
    const auto ig = spawns_kept_args("ignore Probe_Namer|A_Rat");
    REQUIRE(ig);
    CHECK(*ig == std::vector<std::string>{"probe_namer", "a_rat"});
    CHECK_FALSE(spawns_kept_args("ignore"));
    CHECK_FALSE(spawns_kept_args("skip x"));
    CHECK_FALSE(spawns_kept_args("ignore a||b"));
}

TEST_CASE("resume probe checks: the client's merge as resume status prints and judges it") {
    net::ResyncSummary r;
    r.resync_id = 17;
    r.reason = 6;
    r.scope = 1023;
    r.records = 4;
    r.in_place = 2;
    r.replaced = 1;
    r.added = 1;
    r.swept_spawns = 1;
    r.spawns_sent = 4;
    r.server_hash = r.client_hash = 1234;
    r.count_matches = r.hash_matches = true;
    CHECK(describe_merge(r) == "resync 17 reason 6 scope 1023, end: 4 records (2 in place, 1 replaced, 1 new), 0 "
                               "deleted; swept 1 spawns, 0 doors, 0 objects; zone sent 4 records, id hash 1234 (the "
                               "client's agrees)");
    CHECK(resync_merged(r));
    r.hash_matches = false;
    r.client_hash = 99;
    CHECK_FALSE(resync_merged(r));
    CHECK(describe_merge(r).ends_with("id hash 1234, the client's 99"));
    r.hash_matches = true;
    r.count_matches = false;
    CHECK_FALSE(resync_merged(r));
    r.count_matches = true;
    r.closed = net::ResyncClose::TimedOut;
    CHECK_FALSE(resync_merged(r));
    CHECK(describe_merge(r).ends_with("timed out: 4 records (2 in place, 1 replaced, 1 new), 0 deleted, no sweep"));
}

TEST_CASE("resume probe checks: the client's last resume as resume status prints it") {
    net::ResumeSummary r;
    r.end = net::ResumeEnd::Resumed;
    r.flags = net::kResumeHelloSilence;
    r.attempts = 1;
    r.gap = std::chrono::milliseconds(2340);
    r.resuming = std::chrono::milliseconds(340);
    r.where = "192.0.2.5:7000";
    r.accepted_flags = net::kResumeAcceptedSameHost;
    r.player_id = 12;
    r.resync_id = 4;
    CHECK(describe_resume(r) == "resumed after 2340 ms of silence (340 ms resuming, 1 attempt, cause 0x2) at "
                                "192.0.2.5:7000, accepted flags 0x8, player 12, resync 4");
    r.end = net::ResumeEnd::Refused;
    r.attempts = 3;
    r.reason = 6;
    CHECK(describe_resume(r).ends_with("3 attempts, cause 0x2) by 192.0.2.5:7000: 6 (superseded)"));
    r.end = net::ResumeEnd::WindowPassed;
    CHECK(describe_resume(r).ends_with("3 attempts, cause 0x2)"));
}

TEST_CASE("resume probe checks: merged judges only a zone bracket closed after the baseline") {
    net::ResyncSummary good;
    good.resync_id = 3;
    good.records = good.spawns_sent = 2;
    good.server_hash = good.client_hash = 77;
    good.count_matches = good.hash_matches = true;
    net::ResyncSummary bad = good;
    bad.hash_matches = false;
    net::ResyncSummary injected = bad;
    injected.resync_id = kInjectedResyncId;

    // None closed, or none since the baseline: wait, whatever the old one said.
    auto v = merge_verdict(std::nullopt, 0, 0, false);
    CHECK_FALSE(v.fresh);
    CHECK_FALSE(v.done);
    v = merge_verdict(good, 4, 4, false); // an earlier bracket that agreed (an idle exit before the #resync)
    CHECK_FALSE(v.fresh);
    CHECK_FALSE(v.done);
    CHECK_FALSE(v.ok);
    // The injected bracket (its end carries hash 0) is never judged, even counted after the baseline.
    v = merge_verdict(injected, 5, 4, false);
    CHECK_FALSE(v.fresh);
    CHECK_FALSE(v.done);
    // A new one: merged passes; one that disagrees fails once nothing is open after it, and waits while one is.
    v = merge_verdict(good, 5, 4, false);
    CHECK(v.fresh);
    CHECK(v.done);
    CHECK(v.ok);
    v = merge_verdict(bad, 5, 4, true);
    CHECK(v.fresh);
    CHECK_FALSE(v.done);
    v = merge_verdict(bad, 5, 4, false);
    CHECK(v.done);
    CHECK_FALSE(v.ok);
}

TEST_CASE("find: the reply's path without the leading destination and the repeated end") {
    using V = glm::vec3;
    const V a{1, 2, 3}, b{4, 5, 6}, c{7, 8, 9}, d{10, 11, 12};
    // EQEmu's SendCulledPathPacket: dest, the path, its last point again (a path of N points is N + 2 on the wire).
    auto server_reply = [](const std::vector<V>& path) {
        ByteWriter w;
        auto put = [&](const V& v) {
            for (float f : {v.x, v.y, v.z}) w.le(std::bit_cast<std::uint32_t>(f));
        };
        put(path.back());
        for (const auto& v : path) put(v);
        put(path.back());
        return net::decode_find_person_reply(net::make_packet(net::Op::FindPersonReply, std::move(w)));
    };
    const auto straight = server_reply({a, b}); // no path map, or Pathing:Find off
    REQUIRE(straight);
    CHECK(straight->size() == 4);
    CHECK(find_path_points(*straight) == 2);
    const auto mapped = server_reply({d, a, b, c, d}); // the end, the start, the route, the target
    REQUIRE(mapped);
    CHECK(find_path_points(*mapped) == 5);
    // The client's own encoder (dest, then the path, no repeat) gives its path back.
    const auto own = net::decode_find_person_reply(net::encode_find_person_reply({a, b, c}));
    REQUIRE(own);
    CHECK(find_path_points(*own) == 3);
    CHECK(find_path_points(std::vector<V>{}) == 0); // the zone has no path
    CHECK(find_path_points(std::vector<V>{a}) == 1);
}

TEST_CASE("resume probe: the game session's close while a hello waits for its answer is the attach's, not the end") {
    // H5-5d and A2: the zone closes the old game session as it attaches the hello's, and the close can come first.
    CHECK(link_loss_action("hello", 1, 500, 70000) == LinkLossAction::WaitForHello);  // connecting
    CHECK(link_loss_action("hello", 2, 3000, 70000) == LinkLossAction::WaitForHello); // sent, answer awaited
    CHECK(link_loss_action("hello", 2, 70001, 70000) == LinkLossAction::HelloTimedOut);
    // A hello not sent yet, or any other step: the run stops there as before (expect-link-death is judged).
    CHECK(link_loss_action("hello", 0, 0, 70000) == LinkLossAction::Stop);
    CHECK(link_loss_action("expect-link-death", 1, 500, 25000) == LinkLossAction::Stop);
    CHECK(link_loss_action("wait", 1, 500, 70000) == LinkLossAction::Stop);
    CHECK(link_loss_action("say", 2, 500, 70000) == LinkLossAction::Stop);
}

TEST_CASE("resume probe: expect-link-death passes on the zone link death an attach's close makes") {
    // The game session the zone closes (its own disconnect, the stock path) ends in GameConnection::zone_link_death,
    // the text mock_game_test pins; a resume that gives up ends the same way.
    const auto a = link_death_args("0 20");
    const std::string closed = "lost the connection to the zone server: the server closed the session";
    CHECK(link_death_passes(closed, 0, a));
    CHECK(link_death_passes(closed, 20000, a));
    CHECK(link_death_passes("lost the connection to the zone server: could not reconnect within 30 s", 4000, a));
    // Measured to the close: judged after the hello's 70 s wait instead, it would be outside the window.
    CHECK_FALSE(link_death_passes(closed, 20001, a));
    // Not a zone link death (the world, the login), or a step whose arguments did not parse.
    CHECK_FALSE(link_death_passes("lost the connection to the world server", 0, a));
    CHECK_FALSE(link_death_passes("", 0, a));
    CHECK_FALSE(link_death_passes(closed, 0, std::nullopt));
}
