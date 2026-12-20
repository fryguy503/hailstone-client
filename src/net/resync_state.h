#pragma once

// The client's side of a zone resync (Hailstorm's client-resume.md section 10.2, change CR2): the bracket that
// OP_HailstoneResume's resync begin (kind 5) opens and its end (kind 6) closes, and what the client counted inside it.
// An extension past RoF2, used only while world granted capability bit 3 (GameConnection::resume_granted()); a stock
// EQEmu server never sends the bracket.
//
// Inside an open bracket every spawn record, door and ground object the zone sends is marked seen (the connection
// still applies each one: a spawn of the same identity in place, keeping its incarnation and actor). At the end, for
// the scopes the begin named, whatever was not seen is swept: every spawn but the own and the own eye, every door,
// every ground object. A begin while a bracket is open closes the old one without a sweep; so does a bracket left
// open past kOpenLimit (deleting on partial information would be worse than keeping a ghost), and leaving the zone.
// An end of another resync id is ignored. Its spawns_sent and id_hash are compared with what the client counted and
// what its table holds after the sweep; a mismatch is reported, never acted on.
//
// Pure bookkeeping: the connection (net/game_connection_resume.cpp) does the removals the sweep names.

#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <unordered_set>
#include <vector>

#include "net/resume_packets.h"

namespace hailstone::net {

// The resync begin's scope bits (client-resume.md 4.1) that the bracket sweeps.
inline constexpr std::uint32_t kResyncScopeSpawns = 1u << 0;
inline constexpr std::uint32_t kResyncScopeDoors = 1u << 1;
inline constexpr std::uint32_t kResyncScopeObjects = 1u << 2;

// The resync end's id_hash (client-resume.md 4.1): the ids sorted ascending, each once, each as its 4 little-endian
// bytes, hashed with 32-bit FNV-1a (offset basis 2166136261, prime 16777619); no ids give the basis. The ids are
// every spawn the client holds at the end, its own included.
std::uint32_t resync_id_hash(std::vector<std::uint32_t> ids);

// How a spawn record inside the bracket was applied.
enum class ResyncRecord : std::uint8_t {
    InPlace,  // the id was known with the same identity: updated, incarnation and actor kept
    Replaced, // the id was known with another identity: the old spawn removed, the record added
    Added,    // the id was not known
};

// Why a bracket closed.
enum class ResyncClose : std::uint8_t {
    End,        // its end came: swept
    TimedOut,   // open past ResyncState::kOpenLimit: no sweep
    Superseded, // another begin came while it was open: no sweep
    Left,       // the zone was left or the connection ended: no sweep
};
const char* to_string(ResyncClose c);

// One bracket, as the client saw it.
struct ResyncSummary {
    std::uint32_t resync_id = 0, scope = 0, reason = 0;
    std::uint32_t announced = 0;                      // begin's spawn_count
    std::uint32_t records = 0;                        // spawn records inside the bracket
    std::uint32_t in_place = 0, replaced = 0, added = 0;
    std::uint32_t deleted = 0;                        // OP_DeleteSpawn inside it
    std::uint32_t swept_spawns = 0, swept_doors = 0, swept_objects = 0;
    ResyncClose closed = ResyncClose::End;
    // End only: the zone's counts, and the client's hash of its spawn table after the sweep.
    std::uint32_t spawns_sent = 0, server_hash = 0, client_hash = 0;
    // End only: whether spawns_sent equals `records` and the hashes agree (false otherwise, and for the other closes).
    bool count_matches = false, hash_matches = false;
};

class ResyncState {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::seconds kOpenLimit{30};

    // A resync begin (kind 5). Opens a bracket; one already open is closed without a sweep and returned.
    std::optional<ResyncSummary> begin(const ResumePacket& v, Clock::time_point now);

    bool open() const { return open_.has_value(); }
    std::uint32_t resync_id() const { return open_ ? open_->summary.resync_id : 0; }
    // Whether the open bracket names this scope bit (kResyncScope*); false when none is open.
    bool covers(std::uint32_t scope_bit) const { return open_ && (open_->summary.scope & scope_bit) != 0; }

    // What arrived inside the open bracket (ignored when none is open).
    void spawn_record(std::uint32_t id, ResyncRecord how);
    void spawn_deleted(std::uint32_t id);
    void door(std::uint32_t id);
    void object(std::uint32_t drop_id);

    // The ids an end sweeps, and the closed bracket's summary.
    struct Sweep {
        std::vector<std::uint32_t> spawns, doors, objects;
        ResyncSummary summary;
    };
    // What the client holds when the end arrives: every spawn id, its own spawn and eye (0: none), every door and
    // ground object.
    struct Tables {
        std::span<const std::uint32_t> spawns;
        std::uint32_t own = 0, eye = 0;
        std::span<const std::uint32_t> doors, objects;
    };
    // A resync end (kind 6). nullopt, and the bracket left as it is, when none is open or the end is another
    // resync's. A bracket open past the limit closes without a sweep (the summary says TimedOut, the lists are
    // empty).
    std::optional<Sweep> end(const ResumePacket& v, Clock::time_point now, const Tables& tables);

    // Closes a bracket open past kOpenLimit, without a sweep; nullopt when none was.
    std::optional<ResyncSummary> expire(Clock::time_point now);
    // Closes an open bracket without a sweep (the zone left, the connection ended); nullopt when none was.
    std::optional<ResyncSummary> abandon();

private:
    struct Open {
        ResyncSummary summary;
        Clock::time_point opened{};
        std::unordered_set<std::uint32_t> spawns, doors, objects;
    };
    std::optional<ResyncSummary> close(ResyncClose why);
    std::optional<Open> open_;
};

} // namespace hailstone::net
