#pragma once

// playprobe's resume steps (tools/quest_probe_resume.inc; Hailstorm's client-resume.md, slice C5-0): the parts that
// read no connection, kept apart so tests/resume_probe_checks_test.cpp pins them. Test tool code: nothing in the
// client calls it.
//
// The wire layouts are client-resume.md section 4 and 5.1, and the client's own (net/resume_packets.h, change CR1): the
// probe reads the zone's OP_HailstoneResume (0x1443) with the client's decoder and writes the probe-only hello
// (OP_HailstoneResumeRequest 0x1445, kind 1) with its encoder. What stays here is the probe's own: the token's fields
// (the client never reads them), the log lines, the spawn id hash and each step's words.

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <glm/vec3.hpp>

#include "core/byte_io.h"
#include "net/handshake_packets.h"
#include "net/packet.h"
#include "net/resume_engine.h"
#include "net/resume_packets.h"
#include "net/resync_state.h"

namespace hailstone::probe {

using net::decode_resume;
using net::kOpHailstoneResume;
using net::kOpHailstoneResumeRequest;
using net::kResumeFormat;
using net::kResumeHelloSize;
using net::kResumeMagic;
using net::kResumeRequestMagic;
using net::kResumeTokenMagic;
using net::kResumeTokenSize;
using net::ResumeKind;
using net::ResumePacket;
using net::ResumeTarget;
using net::ResumeToken;
// Capability bit 3, HAILSTONE_CAP_RESUME (step5-plan.md 1.1): the client's own kCapResume.
inline constexpr std::uint32_t kProbeCapResume = net::kCapResume;

// The token's fields (5.1). The client never reads them; the probe does, to report the generation and the expiry.
struct TokenInfo {
    std::uint8_t format = 0, key_id = 0;
    std::uint16_t flags = 0;
    std::uint64_t session = 0;
    std::uint32_t character_id = 0, account_id = 0, zone_id = 0;
    std::uint16_t instance_id = 0, entity_id = 0;
    std::uint32_t generation = 0, issued_at = 0, expires_at = 0, caps = 0;
    std::uint16_t protocol = 0;
    std::uint32_t issuer = 0;
};

inline std::optional<TokenInfo> token_info(const ResumeToken& t) {
    ByteReader r{std::span<const std::byte>(t)};
    if (r.le<std::uint32_t>() != kResumeTokenMagic) return std::nullopt;
    TokenInfo i;
    i.format = r.le<std::uint8_t>();
    i.key_id = r.le<std::uint8_t>();
    i.flags = r.le<std::uint16_t>();
    i.session = r.le<std::uint64_t>();
    i.character_id = r.le<std::uint32_t>();
    i.account_id = r.le<std::uint32_t>();
    i.zone_id = r.le<std::uint32_t>();
    i.instance_id = r.le<std::uint16_t>();
    i.entity_id = r.le<std::uint16_t>();
    i.generation = r.le<std::uint32_t>();
    i.issued_at = r.le<std::uint32_t>();
    i.expires_at = r.le<std::uint32_t>();
    i.caps = r.le<std::uint32_t>();
    i.protocol = r.le<std::uint16_t>();
    r.skip(2);
    i.issuer = r.le<std::uint32_t>();
    return i;
}

// Server direction, for the tests.
inline net::AppPacket encode_resume(const ResumePacket& v) { return net::encode(v); }

inline const char* resume_kind_name(std::uint16_t kind) {
    switch (kind) {
    case 1: return "offer";
    case 2: return "move";
    case 3: return "accepted";
    case 4: return "refused";
    case 5: return "resync begin";
    case 6: return "resync end";
    default: return "unknown";
    }
}

inline const char* refusal_name(std::uint16_t reason) {
    switch (reason) {
    case 1: return "bad token";
    case 2: return "expired";
    case 3: return "not owner";
    case 4: return "loading";
    case 5: return "character not here";
    case 6: return "superseded";
    case 7: return "rate limited";
    case 8: return "unknown format or kind";
    default: return "unknown reason";
    }
}

inline std::string describe_target(const ResumeTarget& t) {
    return std::string(t.role == 1 ? "owner " : t.role == 2 ? "backup " : "role " + std::to_string(t.role) + " ") +
           t.host + ":" + std::to_string(t.port);
}

// One line for the log.
inline std::string describe(const ResumePacket& v) {
    std::string s = resume_kind_name(v.kind);
    if (!v.known) return "format " + std::to_string(v.format) + " kind " + std::to_string(v.kind) + " (not known here)";
    const auto targets = [&] {
        std::string t;
        for (const auto& x : v.targets) t += ", " + describe_target(x);
        return t;
    };
    switch (static_cast<ResumeKind>(v.kind)) {
    case ResumeKind::Offer:
    case ResumeKind::Move: {
        const auto info = token_info(v.token);
        if (v.kind == 1)
            s += ": silence " + std::to_string(v.silence_ms) + " ms, window " + std::to_string(v.window_s) + " s, refresh " +
                 std::to_string(v.refresh_s) + " s";
        else
            s += ": move " + std::to_string(v.move_id) + " flags " + std::to_string(v.flags) + ", deadline " +
                 std::to_string(v.deadline_s) + " s";
        s += info ? ", token generation " + std::to_string(info->generation) + " key " + std::to_string(info->key_id) +
                        " expires " + std::to_string(info->expires_at)
                  : std::string(", token without its magic");
        return s + targets();
    }
    case ResumeKind::Accepted:
        return s + ": flags " + std::to_string(v.flags) + ", player " + std::to_string(v.player_id) + ", resync " +
               std::to_string(v.resync_id);
    case ResumeKind::Refused:
        return s + " " + std::to_string(v.reason) + " (" + refusal_name(v.reason) + "), retry " + std::to_string(v.retry_ms) +
               " ms" + targets();
    case ResumeKind::ResyncBegin:
        return s + ": resync " + std::to_string(v.resync_id) + " scope " + std::to_string(v.scope) + " reason " +
               std::to_string(v.resync_reason) + ", " + std::to_string(v.spawn_count) + " spawns";
    case ResumeKind::ResyncEnd:
        return s + ": resync " + std::to_string(v.resync_id) + ", " + std::to_string(v.spawns_sent) + " spawns sent, id hash " +
               std::to_string(v.id_hash);
    }
    return s;
}

// OP_HailstoneResumeRequest kind 1, the hello: exactly 136 bytes, the first application packet on a new session.
using ResumeHello = net::ResumeRequest;

inline net::AppPacket encode_resume_hello(ResumeHello h) {
    h.kind = static_cast<std::uint16_t>(net::ResumeRequestKind::Hello);
    return net::encode(h);
}

// The tests' reading of what encode_resume_hello wrote: nullopt unless it is a 136-byte hello.
inline std::optional<ResumeHello> decode_resume_hello(const net::AppPacket& p) {
    auto v = net::decode_resume_request(p);
    if (!v || v->kind != static_cast<std::uint16_t>(net::ResumeRequestKind::Hello)) return std::nullopt;
    return v;
}

// The resync end's id_hash as the probe works it out from its own spawn table, to compare (the client's own,
// net::resync_id_hash, since CR2). The definition, which client-resume.md 4.1 states and C5-2's server code follows:
//   - the ids: every spawn id alive for this client at the end of the bracket, that is every entity the client was
//     sent and not told to delete: the client's own spawn included (although SendResyncSpawns does not send it),
//     NPC and player corpses included, pets, mercenaries and bots included;
//   - the bytes: those ids sorted ascending, without duplicates, each as its 4 little-endian bytes;
//   - the hash: 32-bit FNV-1a (offset basis 2166136261, prime 16777619) over those bytes; no ids gives the basis.
inline std::uint32_t spawn_id_hash(std::vector<std::uint32_t> ids) { return net::resync_id_hash(std::move(ids)); }

// The client's merge of a resync bracket (GameConnection::last_resync(), CR2), for resume status.
inline std::string describe_merge(const net::ResyncSummary& r) {
    std::string out = "resync " + std::to_string(r.resync_id) + " reason " + std::to_string(r.reason) + " scope " +
                      std::to_string(r.scope) + ", " + net::to_string(r.closed) + ": " + std::to_string(r.records) +
                      " records (" + std::to_string(r.in_place) + " in place, " + std::to_string(r.replaced) +
                      " replaced, " + std::to_string(r.added) + " new), " + std::to_string(r.deleted) + " deleted";
    if (r.closed != net::ResyncClose::End) return out + ", no sweep";
    out += "; swept " + std::to_string(r.swept_spawns) + " spawns, " + std::to_string(r.swept_doors) + " doors, " +
           std::to_string(r.swept_objects) + " objects; zone sent " + std::to_string(r.spawns_sent) + " records" +
           (r.count_matches ? "" : " (count differs)") + ", id hash " + std::to_string(r.server_hash) +
           (r.hash_matches ? " (the client's agrees)" : ", the client's " + std::to_string(r.client_hash));
    return out;
}
// The client's last resume (GameConnection::last_resume(), CR3), for resume status.
inline std::string describe_resume(const net::ResumeSummary& r) {
    std::string out = std::string(net::to_string(r.end)) + " after " + std::to_string(r.gap.count()) +
                      (r.move ? " ms since move " + std::to_string(r.move_id) + " (" : std::string(" ms of silence (")) + std::to_string(r.resuming.count()) + " ms resuming, " +
                      std::to_string(r.attempts) + " attempt" + (r.attempts == 1 ? "" : "s") + ", cause 0x";
    char buf[16];
    std::snprintf(buf, sizeof buf, "%x", r.flags);
    out += buf;
    out += ")";
    if (r.end == net::ResumeEnd::Resumed) {
        std::snprintf(buf, sizeof buf, "%x", r.accepted_flags);
        out += " at " + r.where + ", accepted flags 0x" + buf + ", player " + std::to_string(r.player_id) + ", resync " +
               std::to_string(r.resync_id);
    } else if (r.end == net::ResumeEnd::Refused) {
        out += " by " + r.where + ": " + std::to_string(r.reason) + " (" + net::resume_refused_name(r.reason) + ")";
    }
    return out;
}

// resume status merged: the bracket ended by its end, and the zone's count and hash are the client's.
inline bool resync_merged(const net::ResyncSummary& r) {
    return r.closed == net::ResyncClose::End && r.count_matches && r.hash_matches;
}

// ---- the steps' words ----

// A capability by name (feed, policy, live-tables, resume, select-message) or bit number 0-31, as --cap / --nocap take it.
inline std::optional<std::uint32_t> cap_mask(std::string_view name) {
    std::string n(name);
    for (char& c : n) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (n == "feed" || n == "content-feed") return net::kCapContentFeed;
    if (n == "policy") return net::kCapPolicy;
    if (n == "live-tables") return net::kCapLiveTables;
    if (n == "resume") return kProbeCapResume;
    if (n == "select-message") return net::kCapSelectMessage;
    if (n.empty() || n.size() > 2 || !std::all_of(n.begin(), n.end(), [](char c) { return c >= '0' && c <= '9'; }))
        return std::nullopt;
    const int bit = std::atoi(n.c_str());
    if (bit > 31) return std::nullopt;
    return 1u << bit;
}

// playprobe --cap / --nocap: the caps of the Hailstone hello inside OP_SendLoginInfo (net/handshake_packets.h) with
// `add` set and `remove` cleared. The new caps, or nullopt (the packet unchanged) when the packet carries no hello.
inline std::optional<std::uint32_t> set_hello_caps(net::AppPacket& p, std::uint32_t add, std::uint32_t remove) {
    constexpr std::size_t kCapsAt = net::kClientHelloOffset + 8; // magic, protocol, reserved
    if (p.data.size() < net::kClientHelloOffset + net::kClientHelloSize) return std::nullopt;
    ByteReader r(std::span<const std::byte>(p.data).subspan(net::kClientHelloOffset, net::kClientHelloSize));
    const auto hello = net::read_client_hello(r);
    if (!hello) return std::nullopt;
    const std::uint32_t caps = (hello->caps | add) & ~remove;
    for (std::size_t i = 0; i < 4; ++i) p.data[kCapsAt + i] = static_cast<std::byte>((caps >> (8 * i)) & 0xffu);
    return caps;
}

// A step's length in seconds ("10", "2.5"): more than 0 and at most an hour, as milliseconds.
inline std::optional<std::int64_t> seconds_arg(std::string_view word) {
    const std::string w(word);
    if (w.empty()) return std::nullopt;
    char* end = nullptr;
    const double s = std::strtod(w.c_str(), &end);
    if (end != w.c_str() + w.size() || !(s > 0.0) || s > 3600.0) return std::nullopt;
    return static_cast<std::int64_t>(s * 1000.0 + 0.5);
}

inline std::vector<std::string> words_of(std::string_view rest) {
    std::istringstream in{std::string(rest)};
    std::vector<std::string> out;
    for (std::string w; in >> w;) out.push_back(w);
    return out;
}

inline std::optional<std::pair<std::string, std::uint16_t>> host_port(std::string_view text) {
    const auto colon = text.rfind(':');
    if (colon == std::string_view::npos || colon == 0 || colon + 1 >= text.size()) return std::nullopt;
    const std::string port(text.substr(colon + 1));
    if (!std::all_of(port.begin(), port.end(), [](char c) { return c >= '0' && c <= '9'; }) || port.size() > 5)
        return std::nullopt;
    const long n = std::strtol(port.c_str(), nullptr, 10);
    if (n < 1 || n > 65535) return std::nullopt;
    std::string host(text.substr(0, colon));
    if (host.size() > 2 && host.front() == '[' && host.back() == ']') host = host.substr(1, host.size() - 2);
    return std::pair{host, static_cast<std::uint16_t>(n)};
}

// find NAME [MIN_POINTS]: the /find path to the nearest spawn named NAME (zone hosts' H5-5b run). MIN_POINTS (0 to
// 1000, default 0: any answer, an empty one too) is the fewest points the zone's answer must hold.
struct FindArgs {
    std::string name;
    int min_points = 0;
};
inline std::optional<FindArgs> find_args(std::string_view rest) {
    const auto w = words_of(rest);
    if (w.empty() || w.size() > 2) return std::nullopt;
    FindArgs a{w[0], 0};
    if (w.size() == 2) {
        char* end = nullptr;
        const long n = std::strtol(w[1].c_str(), &end, 10);
        if (end != w[1].c_str() + w[1].size() || w[1].empty() || n < 0 || n > 1000) return std::nullopt;
        a.min_points = static_cast<int>(n);
    }
    return a;
}

// The path an OP_FindPersonReply holds, from its wire points (net::decode_find_person_reply's, every point as sent).
// EQEmu's Client::SendCulledPathPacket puts the destination first (FindPersonResult_Struct::dest), then the path's
// points, then the path's last point once more ("last element must be the same as dest"): a path of N points is N + 2
// on the wire. The leading destination is dropped when it is the last point, and a repeated last point after it, so
// the count is the zone's own path (Client::SendPath): 2 for the straight line (no path map, Pathing:Find off), 3 or
// more from the path map (the end, the start, the route's nodes, the target; a teleporter's route stops before it).
// The client's own encode_find_person_reply (destination, then the path, no repeat) gives its path back unchanged.
inline std::size_t find_path_points(std::span<const glm::vec3> wire) {
    std::size_t first = 0, last = wire.size();
    if (last - first >= 2 && wire[first] == wire[last - 1]) ++first;
    if (last - first >= 2 && wire[last - 1] == wire[last - 2]) --last;
    return last - first;
}

// resume status [offered | not-offered | granted | not-granted | max-gap MS | offers N]
struct StatusArgs {
    // resumed N: the client's resume engine (CR3) resumed exactly N times this connection (waits while fewer and one
    // may still come); banner: its banner showed since the last fault step.
    // takeovers N: exactly N resumes this connection were takeovers (accepted with the failover bit, CR6); cleared
    // cast|nothing: the newest takeover's clean-up ended a cast (value 1), or cleared nothing (value 0).
    enum class Expect : std::uint8_t {
        None, Offered, NotOffered, Granted, NotGranted, MaxGap, Offers, Merged, Asks, Resumed, Banner, Takeovers, Cleared
    } expect = Expect::None;
    std::int64_t value = 0;
};
inline std::optional<StatusArgs> status_args(std::string_view rest) {
    const auto w = words_of(rest);
    if (w.empty() || w[0] != "status") return std::nullopt;
    StatusArgs a;
    if (w.size() == 1) return a;
    const std::string& e = w[1];
    using E = StatusArgs::Expect;
    if (w.size() == 2) {
        if (e == "offered") a.expect = E::Offered;
        else if (e == "not-offered") a.expect = E::NotOffered;
        else if (e == "granted") a.expect = E::Granted;
        else if (e == "not-granted") a.expect = E::NotGranted;
        else if (e == "merged") a.expect = E::Merged;
        else if (e == "banner") a.expect = E::Banner;
        else return std::nullopt;
        return a;
    }
    if (w.size() == 3 && e == "cleared") {
        if (w[2] != "cast" && w[2] != "nothing") return std::nullopt;
        a.expect = E::Cleared;
        a.value = w[2] == "cast" ? 1 : 0;
        return a;
    }
    if (w.size() != 3 || (e != "max-gap" && e != "offers" && e != "asks" && e != "resumed" && e != "takeovers"))
        return std::nullopt;
    char* end = nullptr;
    const long long n = std::strtoll(w[2].c_str(), &end, 10);
    // asks N: the resync requests the client sent (CR5), none counting too; resumed N and takeovers N likewise.
    const bool zero_ok = e == "asks" || e == "resumed" || e == "takeovers";
    if (end != w[2].c_str() + w[2].size() || n < (zero_ok ? 0 : 1) || n > 3600000) return std::nullopt;
    a.expect = e == "max-gap" ? E::MaxGap
             : e == "offers"  ? E::Offers
             : e == "asks"    ? E::Asks
             : e == "resumed" ? E::Resumed
                              : E::Takeovers;
    a.value = n;
    return a;
}

// resume begin-cast GEM: the gem (1-12) to start a cast from, without waiting for it to land (CR6's takeover runs
// with a cast in progress); nullopt for anything else.
inline std::optional<int> begin_cast_args(std::string_view rest) {
    const auto w = words_of(rest);
    if (w.size() != 2 || w[0] != "begin-cast") return std::nullopt;
    char* end = nullptr;
    const long gem = std::strtol(w[1].c_str(), &end, 10);
    if (end != w[1].c_str() + w[1].size() || gem < 1 || gem > 12) return std::nullopt;
    return static_cast<int>(gem);
}

// resume inject-offer held|ignored: whether the client is to hold the offer the step hands it (true: held).
inline std::optional<bool> inject_args(std::string_view rest) {
    const auto w = words_of(rest);
    if (w.size() != 2 || w[0] != "inject-offer") return std::nullopt;
    if (w[1] == "held") return true;
    if (w[1] == "ignored") return false;
    return std::nullopt;
}

// resume inject-resync swept|ignored: whether the client is to take the empty bracket the step hands it (true: swept).
inline std::optional<bool> inject_resync_args(std::string_view rest) {
    const auto w = words_of(rest);
    if (w.size() != 2 || w[0] != "inject-resync") return std::nullopt;
    if (w[1] == "swept") return true;
    if (w[1] == "ignored") return false;
    return std::nullopt;
}

// The bracket resume inject-resync hands the client: a begin of spawns only (reason 6, GM) with no record after it,
// and its end. An id no zone uses this early (a zone counts its resyncs up from 1), so it is told from a real one.
inline constexpr std::uint32_t kInjectedResyncId = 0xfffffff0u;
inline std::pair<ResumePacket, ResumePacket> injected_resync() {
    ResumePacket begin, end;
    begin.kind = static_cast<std::uint16_t>(ResumeKind::ResyncBegin);
    begin.resync_id = end.resync_id = kInjectedResyncId;
    begin.scope = net::kResyncScopeSpawns;
    begin.resync_reason = 6;
    end.kind = static_cast<std::uint16_t>(ResumeKind::ResyncEnd);
    return {begin, end};
}

// resume status merged's verdict. It judges only a bracket that closed after the step's baseline (`closed`, the
// client's count of closed brackets, above `baseline`: the count when the last spawn-mark, inject-resync or merged
// step ran) and that is not an injected one: an older bracket, which may have agreed or not, says nothing of the
// resync the quest asked for since. done: stop waiting (one judged, closed and none open after it); ok: it merged.
struct MergeVerdict {
    bool fresh = false, done = false, ok = false;
};
inline MergeVerdict merge_verdict(const std::optional<net::ResyncSummary>& last, std::uint64_t closed,
                                  std::uint64_t baseline, bool open) {
    MergeVerdict v;
    v.fresh = last && closed > baseline && last->resync_id != kInjectedResyncId;
    v.ok = v.fresh && resync_merged(*last);
    v.done = v.ok || (v.fresh && !open);
    return v;
}

// The offer resume inject-offer hands the client: one owner at a documentation address (RFC 5737) that no server
// names, so it is told from a real one, and a token of zeros.
inline ResumePacket injected_offer() {
    ResumePacket v;
    v.kind = static_cast<std::uint16_t>(ResumeKind::Offer);
    v.silence_ms = 2000;
    v.window_s = 90;
    v.refresh_s = 30;
    v.targets = {{net::kResumeRoleOwner, 7000, "192.0.2.1"}};
    return v;
}

// resume inject-move followed|ignored: whether the client is to act on the move the step hands it (true: followed).
inline std::optional<bool> inject_move_args(std::string_view rest) {
    const auto w = words_of(rest);
    if (w.size() != 2 || w[0] != "inject-move") return std::nullopt;
    if (w[1] == "followed") return true;
    if (w[1] == "ignored") return false;
    return std::nullopt;
}

// The move resume inject-move hands the client (CR4): with an offer held, a move to that offer's own hosts with its
// token (the zone has not moved: its owner, the target here, takes the hello as a same-host reconnect, so the client's
// side of a move can be run against a server without planned moves); without one, the documentation address of
// injected_offer() and a token of zeros. A move id no zone uses this early (a zone counts its moves up from 1).
inline constexpr std::uint32_t kInjectedMoveId = 0xfffffff0u;
inline ResumePacket injected_move(const std::optional<ResumePacket>& offer) {
    ResumePacket v;
    v.kind = static_cast<std::uint16_t>(ResumeKind::Move);
    v.move_id = kInjectedMoveId;
    v.flags = 4; // maintenance
    v.deadline_s = 30;
    if (offer && !offer->targets.empty()) {
        v.token = offer->token;
        v.targets = offer->targets;
    } else {
        v.targets = injected_offer().targets;
    }
    return v;
}

// hello [newest | first | tampered | replay | zero] [to owner|backup|zone|world|HOST:PORT]
//       [expect accepted | refused [REASON] | no-answer | not-offered] [wait SECONDS]
struct HelloArgs {
    // engine: the token the client's resume engine (CR3) sent in its last hello (a replay of an accepted one).
    enum class Token : std::uint8_t { Newest, First, Tampered, Replay, Zero, Engine } token = Token::Newest;
    std::string to;                      // empty: the newest offer's owner, else the zone's address
    enum class Expect : std::uint8_t { None, Accepted, Refused, NoAnswer, NotOffered } expect = Expect::None;
    std::uint16_t reason = 0;            // with Refused: 0 any reason
    std::int64_t wait_ms = 2000;         // how long the answer is waited for once the hello went (client-resume.md 3.4)
};
inline std::optional<HelloArgs> hello_args(std::string_view rest) {
    const auto w = words_of(rest);
    HelloArgs a;
    std::size_t i = 0;
    if (i < w.size()) {
        using T = HelloArgs::Token;
        const std::string& t = w[i];
        bool token = true;
        if (t == "newest") a.token = T::Newest;
        else if (t == "first") a.token = T::First;
        else if (t == "tampered") a.token = T::Tampered;
        else if (t == "replay") a.token = T::Replay;
        else if (t == "zero") a.token = T::Zero;
        else if (t == "engine") a.token = T::Engine;
        else token = false;
        if (token) ++i;
    }
    bool saw_to = false, saw_expect = false, saw_wait = false;
    while (i < w.size()) {
        const std::string& k = w[i++];
        if (k == "to" && !saw_to && i < w.size()) {
            saw_to = true;
            a.to = w[i++];
            if (a.to != "owner" && a.to != "backup" && a.to != "zone" && a.to != "world" && !host_port(a.to))
                return std::nullopt;
        } else if (k == "expect" && !saw_expect && i < w.size()) {
            saw_expect = true;
            const std::string& e = w[i++];
            using E = HelloArgs::Expect;
            if (e == "accepted") a.expect = E::Accepted;
            else if (e == "no-answer") a.expect = E::NoAnswer;
            else if (e == "not-offered") a.expect = E::NotOffered;
            else if (e == "refused") {
                a.expect = E::Refused;
                if (i < w.size() && std::all_of(w[i].begin(), w[i].end(), [](char c) { return c >= '0' && c <= '9'; }) &&
                    w[i].size() <= 3) {
                    const int r = std::atoi(w[i].c_str());
                    if (r < 1 || r > 255) return std::nullopt;
                    a.reason = static_cast<std::uint16_t>(r);
                    ++i;
                }
            } else {
                return std::nullopt;
            }
        } else if (k == "wait" && !saw_wait && i < w.size()) {
            saw_wait = true;
            const auto ms = seconds_arg(w[i++]);
            if (!ms || *ms > 60000) return std::nullopt;
            a.wait_ms = *ms;
        } else {
            return std::nullopt;
        }
    }
    return a;
}

// expect-link-death MIN MAX: the zone link dies between MIN and MAX seconds after the last fault step began.
struct LinkDeathArgs {
    std::int64_t min_ms = 0, max_ms = 0;
};
inline std::optional<LinkDeathArgs> link_death_args(std::string_view rest) {
    const auto w = words_of(rest);
    if (w.size() != 2) return std::nullopt;
    const auto at_least = w[0] == "0" ? std::optional<std::int64_t>(0) : seconds_arg(w[0]);
    const auto at_most = seconds_arg(w[1]);
    if (!at_least || !at_most || *at_least > *at_most) return std::nullopt;
    return LinkDeathArgs{*at_least, *at_most};
}
// expect-link-death's verdict: the connection ended as a zone link death (GameConnection::zone_link_death's text, also
// after a hello's attach closed the game session, or a resume that gave up), SINCE_FAULT_MS after the fault step began
// (measured to when the game session closed, not to when the step is judged), within the step's MIN..MAX.
inline bool link_death_passes(std::string_view error, std::int64_t since_fault_ms,
                              const std::optional<LinkDeathArgs>& a) {
    return a && error.find("lost the connection to the zone server") != std::string_view::npos &&
           since_fault_ms >= a->min_ms && since_fault_ms <= a->max_ms;
}

// What playprobe does when its game connection ends while a quest runs. A hello that attaches (client-resume.md 7.3
// A2, and A1 through a zone host's resume endpoint, zone-hosts.md 4.11) makes the hello's session the player's, and
// the zone closes the old game session as it answers: the close can reach the probe before the accept does. So the
// end of the connection while a hello step waits for its answer (the step's phase 1, connecting, or 2, sent) is
// expected: the probe keeps working that step until it is judged (its own connect and answer waits), or until the
// step's time limit. Any other step, or a hello not yet sent (phase 0), stops the run as before.
enum class LinkLossAction : std::uint8_t {
    Stop,         // the run ends here (an expect-link-death step is judged)
    WaitForHello, // keep the hello's session going until its answer, or none, judges the step
    HelloTimedOut // the hello step outlived its time limit: fail it, then stop
};
inline LinkLossAction link_loss_action(std::string_view step, int phase, std::int64_t step_ms,
                                       std::int64_t step_limit_ms) {
    if (step != "hello" || phase < 1) return LinkLossAction::Stop;
    return step_ms > step_limit_ms ? LinkLossAction::HelloTimedOut : LinkLossAction::WaitForHello;
}

// expect-spawns-kept [ignore NAME|NAME...]: the name fragments (lower case, '_' for ' ') whose spawns are not checked.
inline std::optional<std::vector<std::string>> spawns_kept_args(std::string_view rest) {
    const auto w = words_of(rest);
    if (w.empty()) return std::vector<std::string>{};
    if (w.size() != 2 || w[0] != "ignore") return std::nullopt;
    std::vector<std::string> out;
    std::size_t from = 0;
    const std::string& list = w[1];
    while (from <= list.size()) {
        std::size_t bar = list.find('|', from);
        if (bar == std::string::npos) bar = list.size();
        std::string part = list.substr(from, bar - from);
        for (char& c : part) c = c == ' ' ? '_' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (part.empty()) return std::nullopt;
        out.push_back(part);
        from = bar + 1;
    }
    return out;
}

} // namespace hailstone::probe
