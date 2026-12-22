#pragma once

// A headless box's catch-up log (Hailstone's own; docs/research/headless-boxes.md, "Catch-up log", step 1e): what it
// sends to build the display's copy from nothing. The forwarding table (net/forwarding.h) says what each received
// packet is: kept, kept as the newest per key, or not logged (presentation, the box's own, transactions, and what is
// made again from live state). Two scopes: the login's entries stay until the box logs out; the zone's go at a zone
// change, which the next zone-in's burst replaces. A spawn that goes takes its keyed entries (its position, hit
// points, appearance) with it; its DeleteSpawn stays, since the spawn may have come in a ZoneSpawns batch that cannot
// be cut. Packets that only the box's live state can give right (timers, buffs, the AA table, the time of day) are
// added at the catch-up by the box (app/box_streamer.h).

#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <vector>

#include "net/box_stream.h"
#include "net/forwarding.h"

namespace hailstone::net::box {

class CatchupLog {
public:
    // A packet a session received, in the zone generation it came in. A new generation clears the zone's entries.
    void record(Stream stream, const AppPacket& p, std::uint32_t zone_generation);
    // The log in the order received, the login's and the zone's together.
    std::vector<StreamPacket> packets() const;
    std::size_t size() const { return live_; }
    // A new login (the box back at character select, or its connection made again).
    void clear();

private:
    struct Entry {
        StreamPacket packet;
        LogScope scope = LogScope::Login;
        std::optional<std::uint64_t> key; // Latest's
        std::optional<std::uint32_t> spawn; // the spawn its key names, for a despawn
        bool erased = false;
    };
    void erase(std::size_t i);
    void compact();

    std::vector<Entry> entries_;
    std::unordered_map<std::uint64_t, std::size_t> latest_; // key -> entry
    std::size_t live_ = 0;
    std::uint32_t generation_ = 0;
    bool any_ = false;
};

// The key a Latest packet is kept by, and the spawn it names (nullopt key: the packet could not be read, and is kept
// rather than lost).
struct LogKeyValue {
    std::uint64_t key = 0;
    std::optional<std::uint32_t> spawn;
};
std::optional<LogKeyValue> log_key(const AppPacket& p, const ForwardRule& rule);

} // namespace hailstone::net::box
