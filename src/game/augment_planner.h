#pragma once

// Hailstone's read-only inventory of augment sources and targets. Indices are zero-based
// within one snapshot only. Refresh the snapshot and clear choices when inventory changes.

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "game/augments.h"

namespace hailstone::game {

class Inventory;
struct BankSnapshot;

using AugmentStats = std::array<std::int64_t, 3>; // AC, HP, mana contributed by augments, before character caps

struct PlannerSocket {
    net::ItemSlot at;        // host location (aug = -1)
    int index = 0;           // socket number on that host
    std::uint32_t type = 0, icon = 0;
    std::string host, location;
    int current = -1;        // index in augments, -1 empty
    bool worn = false, stale = false;
};

struct PlannerAugment {
    net::ItemSlot at;        // loose item (aug = -1) or host with aug set to its socket number
    std::uint32_t id = 0, icon = 0, distiller = 0; // required distiller id for removal, 0 if free or loose
    std::string name, location, host; // location includes the host name and socket for installed augments
    int source = -1;         // index in sockets, -1 loose
    bool bank = false, stale = false;
    AugmentStats stats{};
    std::uint32_t quantity = 1; // units in this loose stack, always one for a socketed augment
};

struct AugmentMatch {
    int augment = -1;
    AugmentStats change{}; // net worn change if moved here, including removal from the source
    int distillers = 0;
};

struct AugmentOptions {
    int goal = 0;            // 0 AC, 1 HP, 2 mana
    bool bank = true;
    int removals = 0;        // 0 any, 1 free only, 2 none
    std::map<int, int> pins; // worn socket index -> augment index (-1 keep empty)
};

struct AugmentPlan {
    bool valid = false;
    bool approximate = false; // interacting scaling sockets or a bounded search for conflicting combinations
    std::vector<int> proposed; // by worn socket index, -1 empty. A loose stack can supply several sockets.
    AugmentStats before{}, after{};
    std::vector<int> remove; // indices in augments, includes a displaced augment even if not reused
    int distillers = 0;
};

class AugmentPlanner {
public:
    AugmentPlanner() = default;
    AugmentPlanner(const Inventory& inventory, const BankSnapshot* last_seen, const AugmentContext& context);

    std::vector<PlannerSocket> sockets;
    int worn_count = 0; // the first worn_count sockets are on equipped items
    std::vector<PlannerAugment> augments;

    const net::Item& gem(int index) const { return gems_[index].item; }
    const net::Item& host(int socket) const { return hosts_[host_of_[socket]].item; }
    std::vector<AugmentMatch> matches(int socket) const;
    AugmentPlan optimize(const AugmentOptions& options) const;

private:
    struct Entry {
        net::Item item;
        bool usable, prestige;
    };
    std::vector<Entry> hosts_, gems_;
    std::vector<int> host_of_;
    std::uint32_t worn_classes_ = 0;
    bool appearance_ = true;
    bool fits(const net::Item& host, int socket, int augment) const;
};

} // namespace hailstone::game
