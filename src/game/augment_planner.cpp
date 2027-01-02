#include "game/augment_planner.h"

#include <algorithm>
#include <bitset>
#include <format>
#include <limits>
#include <utility>

#include "game/bank_snapshot.h"
#include "game/mechanics/item_stats.h"

namespace hailstone::game {

namespace {

using net::Item;
using net::ItemSlot;

AugmentStats stats(const Item& item, bool recurse = true) {
    return {mechanics::item_ac(item, recurse),
            mechanics::item_stat(item, [](const Item& i) { return i.hp; }, recurse),
            mechanics::item_stat(item, [](const Item& i) { return i.mana; }, recurse)};
}

void add_difference(AugmentStats& total, const AugmentStats& after, const AugmentStats& before) {
    for (std::size_t i = 0; i < total.size(); ++i) total[i] += after[i] - before[i];
}

void clear_socket(Item& item, int index) {
    std::erase_if(item.contents, [index](const net::BagItem& b) { return b.index == static_cast<unsigned>(index); });
}

} // namespace

AugmentPlanner::AugmentPlanner(const Inventory& inv, const BankSnapshot* last_seen, const AugmentContext& context)
    : worn_classes_(context.worn_classes), appearance_(context.appearance_feature) {
    // Keep only the items involved and the answers we need from the live connection. No callback or
    // inventory pointer may survive this constructor: the assignment can run on a different thread.
    auto capture = [&](const Item& item, ItemSlot at) {
        Entry e{item, !context.can_use || context.can_use(item),
                !context.can_use_prestige || context.can_use_prestige(item)};
        e.item.slot = at;
        return e;
    };
    auto collect = [&](const Item& item, ItemSlot at, const std::string& place, bool stale) {
        if (item.item_class != 0) return;
        const bool bank = at.type != net::kInvPossessions;
        // Character::process_all_stats and calc_ac stop before Ammo. Keep it in the
        // finder as a source or destination, but give it no worn contribution.
        const bool worn = !bank && at.top_level() && at.slot < net::kSlotAmmo;
        auto add_gem = [&](const Item& aug, int source) {
            const auto quantity = source < 0 && aug.stackable() ? std::min(aug.stack_count, aug.max_stack) : 1u;
            if (!quantity) return;
            ItemSlot from = at;
            std::string location = place;
            if (source >= 0) {
                from.aug = static_cast<std::int16_t>(sockets[source].index);
                location += std::format(" · {} · Socket {}", item.name, from.aug + 1);
            } else if (quantity > 1) {
                location += std::format(" · Stack of {}", quantity);
            }
            gems_.push_back(capture(aug, from));
            // Insert and swap require a single unit on the cursor. Keep one source
            // location and simulate each insertion after splitting off that unit.
            gems_.back().item.stack_count = 1;
            augments.push_back({from, aug.id, item_icon(aug), source < 0 ? 0u : aug.aug_distiller, aug.name,
                                std::move(location), source < 0 ? "" : item.name, source, bank, stale, stats(aug), quantity});
        };
        if (item.aug_type != 0) {
            add_gem(item, -1);
            return;
        }
        int h = -1;
        for (int n = 0; n < kAugSockets; ++n) {
            if (!aug_socket_valid(item, n) || !aug_socket_visible(item, n)) continue;
            if (h < 0) {
                h = static_cast<int>(hosts_.size());
                hosts_.push_back(capture(item, at));
            }
            host_of_.push_back(h);
            sockets.push_back({at, n, aug_socket_type(item, n), item_icon(item), item.name, place, -1, worn, stale});
            if (worn) ++worn_count;
            if (const Item* aug = augment_in(item, n)) {
                sockets.back().current = static_cast<int>(augments.size());
                add_gem(*aug, static_cast<int>(sockets.size()) - 1);
            }
        }
    };
    auto scan = [&](const Item& item, ItemSlot at, bool stale) {
        std::string place;
        if (at.type == net::kInvPossessions) {
            if (at.slot < 0 || at.slot > net::kSlotCursor) return;
            place = net::possessions_slot_name(at.slot);
        } else {
            if (at.type != net::kInvBank && at.type != net::kInvSharedBank) return;
            place = std::format("{} {}{}", at.type == net::kInvBank ? "Bank" : "Shared bank",
                                at.slot + 1, stale ? " (last seen)" : "");
        }
        if (!item.is_bag()) {
            collect(item, at, place, stale);
            return;
        }
        if (at.type == net::kInvPossessions && at.slot <= net::kSlotAmmo) return; // never index a bag as gear
        std::bitset<net::kMaxBagContents> seen;
        for (const auto& child : item.contents) {
            // Every child header on the wire may carry the same slot. Its bag index is authoritative.
            if (child.index >= seen.size() || seen.test(child.index)) continue;
            seen.set(child.index);
            at.sub = static_cast<std::int16_t>(child.index);
            collect(child.item, at, std::format("{} · {} · Slot {}", place, item.name, child.index + 1), stale);
        }
    };
    for (const auto& [key, item] : inv.items()) {
        if (last_seen && key.first != net::kInvPossessions) continue;
        scan(item, {key.first, key.second, -1, -1, 0, 0}, false);
    }
    if (last_seen) {
        std::map<Inventory::Key, const Item*> bank;
        for (const Item& item : last_seen->items) {
            if (item.slot.type == net::kInvBank || item.slot.type == net::kInvSharedBank)
                bank[{item.slot.type, item.slot.slot}] = &item;
        }
        for (const auto& entry : bank) scan(*entry.second, entry.second->slot.parent(), true);
    }
}

bool AugmentPlanner::fits(const Item& host, int socket, int augment) const {
    const auto& candidate = gems_[augment];
    const int n = sockets[socket].index;
    if (can_gem_fit_in_slot(host, &candidate.item, static_cast<unsigned>(n), true, true, worn_classes_)) return false;
    AugmentContext check;
    check.appearance_feature = appearance_;
    check.can_use_prestige = [&](const Item&) { return candidate.prestige; };
    check.can_use = [usable = hosts_[host_of_[socket]].usable && candidate.usable](const Item&) { return usable; };
    return augment_usability_error(host, candidate.item, n, check) == 0;
}

std::vector<AugmentMatch> AugmentPlanner::matches(int socket) const {
    std::vector<AugmentMatch> out;
    if (socket < 0 || socket >= static_cast<int>(sockets.size())) return out;
    const auto& target = sockets[socket];
    const Item& original = hosts_[host_of_[socket]].item;
    const auto before = stats(original);
    const int replace = target.current >= 0 && augments[target.current].distiller != 0 ? 1 : 0;
    Item empty = original;
    clear_socket(empty, target.index);
    // Simulate removing both donor and displaced augments before insertion. Compute differences on
    // complete hosts so that purity and scaled sockets affect neighboring augments too.
    for (int i = 0; i < static_cast<int>(augments.size()); ++i) {
        const auto& a = augments[i];
        if (a.source == socket) continue;
        const bool same = a.source >= 0 && host_of_[a.source] == host_of_[socket];
        Item moved;
        if (same) {
            moved = empty;
            clear_socket(moved, a.at.aug);
        }
        auto& destination = same ? moved : empty;
        if (!fits(destination, socket, i)) continue;
        AugmentMatch match{i, {}, replace + (a.distiller ? 1 : 0)};
        if (target.worn) {
            destination.contents.push_back({static_cast<unsigned>(target.index), gems_[i].item});
            add_difference(match.change, stats(destination), before);
            destination.contents.pop_back();
        }
        if (!same && a.source >= 0 && sockets[a.source].worn) {
            Item donor = hosts_[host_of_[a.source]].item;
            const auto old = stats(donor);
            clear_socket(donor, a.at.aug);
            add_difference(match.change, stats(donor), old);
        }
        out.push_back(match);
    }
    return out;
}

namespace {

using Cost = std::int64_t;
constexpr Cost kImpossible = std::numeric_limits<Cost>::max() / 4;
using Matrix = std::vector<std::vector<Cost>>;

// Rectangular Hungarian assignment. A row is a free socket, a column is one physical
// augment or that row's private "leave empty" choice. Even an item with no matches
// has an augmenting path. Row/column zero stand for the start of that path.
std::vector<int> assign(const Matrix& cost, std::vector<std::uint32_t> available) {
    if (cost.empty()) return {};
    const int rows = static_cast<int>(cost.size());
    int columns = static_cast<int>(cost.front().size());
    // Unused units in a stack have identical costs and zero column potential. Show
    // just one free unit at a time. Each augmenting path consumes one free column,
    // so even the largest stacks need at most one extra column per worn socket.
    const int size = columns + rows + 1;
    std::vector<int> source(size);
    for (int j = 1; j <= columns; ++j) source[j] = j - 1;
    std::vector<Cost> u(rows + 1), v(size), best(size);
    std::vector<int> owner(size), from(size);
    std::vector<bool> used(size);
    for (int row = 1; row <= rows; ++row) {
        std::fill(best.begin(), best.end(), kImpossible);
        std::fill(used.begin(), used.end(), false);
        owner[0] = row;
        int col = 0;
        do {
            used[col] = true;
            const int r = owner[col];
            Cost step = kImpossible;
            int next = 0;
            for (int j = 1; j <= columns; ++j) {
                if (used[j]) continue;
                const Cost price = cost[r - 1][source[j]];
                if (price != kImpossible && price - u[r] - v[j] < best[j]) {
                    best[j] = price - u[r] - v[j];
                    from[j] = col;
                }
                if (best[j] < step) {
                    step = best[j];
                    next = j;
                }
            }
            for (int j = 0; j <= columns; ++j) {
                if (used[j]) {
                    u[owner[j]] += step;
                    v[j] -= step;
                } else if (best[j] != kImpossible) {
                    best[j] -= step;
                }
            }
            col = next;
        } while (owner[col]);
        const int taken = source[col];
        if (std::cmp_less(taken, available.size()) && --available[taken] > 0) source[++columns] = taken;
        while (col) {
            owner[col] = owner[from[col]];
            col = from[col];
        }
    }
    std::vector<int> match(rows);
    for (int j = 1; j <= columns; ++j)
        if (owner[j]) match[owner[j] - 1] = source[j];
    return match;
}

} // namespace

AugmentPlan AugmentPlanner::optimize(const AugmentOptions& options) const {
    AugmentPlan result;
    if (options.goal < 0 || options.goal > 2 || options.removals < 0 || options.removals > 2) return result;
    const int count = static_cast<int>(augments.size());
    for (const auto& [s, a] : options.pins)
        if (s < 0 || s >= worn_count || a < -1 || a >= count) return result;

    auto movable = [&](int a) {
        if (a < 0) return true;
        const auto& aug = augments[a];
        return (!aug.bank || options.bank) &&
               (aug.source < 0 || options.removals == 0 || (options.removals == 1 && !aug.distiller));
    };
    std::vector<int> initial(worn_count), fixed(worn_count, -1), rows;
    std::vector<std::uint32_t> available;
    available.reserve(augments.size());
    for (const auto& a : augments) available.push_back(a.quantity);
    std::vector<Item> base;
    bool unchanged_allowed = true;
    for (int s = 0; s < worn_count; ++s) {
        const auto& slot = sockets[s];
        const int old = initial[s] = slot.current;
        const auto pin = options.pins.find(s);
        // Never strip an ornament to improve a numerical score. Its own explicit pin can change it.
        const bool locked = !movable(old) || is_ornament_socket_type(slot.type);
        if (pin == options.pins.end() && !locked) rows.push_back(s);
        else {
            const int a = fixed[s] = pin == options.pins.end() ? old : pin->second;
            if (a != old) {
                if (!movable(old) || !movable(a)) return result;
                unchanged_allowed = false;
            }
            if (a >= 0) {
                if (!available[a]) return result;
                --available[a];
            }
        }
        if (host_of_[s] == static_cast<int>(base.size())) {
            base.push_back(hosts_[host_of_[s]].item);
            add_difference(result.before, stats(base.back()), stats(base.back(), false));
        }
        if (fixed[s] != old) clear_socket(base.back(), slot.index);
    }
    auto install = [&](Item& item, int s, int a) {
        item.contents.push_back({static_cast<unsigned>(sockets[s].index), gems_[a].item});
    };
    for (int s = 0; s < worn_count; ++s) {
        if (fixed[s] < 0 || fixed[s] == initial[s]) continue;
        auto& item = base[host_of_[s]];
        if (!fits(item, s, fixed[s])) return result;
        install(item, s, fixed[s]);
    }

    // One point always beats all tie-breakers across the 22 x 6 worn sockets. Prefer
    // using fewer distillers, then fewer operations and trips to the bank.
    constexpr Cost point = 1000000;
    auto expense = [&](int s, int a) -> Cost {
        if (initial[s] == a) return 0;
        Cost price = 0;
        if (initial[s] >= 0) price += augments[initial[s]].distiller ? 2003 : 3;
        if (a >= 0) {
            const auto& aug = augments[a];
            price += aug.bank ? 4 : 3;
            // A worn donor's removal is already charged to that socket when its occupant changes.
            if (aug.source >= worn_count) price += aug.distiller ? 2003 : 3;
        }
        return price;
    };
    const int n = static_cast<int>(rows.size());
    Matrix cost(n, std::vector<Cost>(count + n, kImpossible));
    for (int r = 0; r < n; ++r) {
        const int s = rows[r];
        auto& item = base[host_of_[s]];
        const auto bare = stats(item)[options.goal];
        cost[r][count + r] = expense(s, -1);
        for (int a = 0; a < count; ++a) {
            if (!available[a] || !movable(a) || !fits(item, s, a)) continue;
            install(item, s, a);
            const auto gain = stats(item)[options.goal] - bare;
            item.contents.pop_back();
            cost[r][a] = expense(s, a) - gain * point;
            // Purity can change the value of a neighboring scaled socket. Assignment
            // scores each placement separately; the final totals below always use the whole item.
            if (!result.approximate && mechanics::aug_stat_percent(gems_[a].item) > 0) {
                for (int t : rows)
                    if (s != t && host_of_[s] == host_of_[t] && item.aug_sockets[sockets[t].index].unknown)
                        result.approximate = true;
            }
        }
    }

    // Evaluate just as a player following a checklist would: leave all retained items in
    // place, remove the others, then check each insert against the preceding inserts.
    // Return the host whose combination failed, or -1 for a legal assignment.
    Cost best = kImpossible;
    auto evaluate = [&](const std::vector<int>& plan) {
        std::vector<Item> worn;
        Cost price = 0;
        for (int s = 0; s < worn_count; ++s) {
            if (host_of_[s] == static_cast<int>(worn.size())) worn.push_back(hosts_[host_of_[s]].item);
            if (initial[s] != plan[s]) clear_socket(worn.back(), sockets[s].index);
            price += expense(s, plan[s]);
        }
        for (int s = 0; s < worn_count; ++s) {
            if (plan[s] < 0 || initial[s] == plan[s]) continue;
            auto& item = worn[host_of_[s]];
            if (!fits(item, s, plan[s])) return host_of_[s];
            install(item, s, plan[s]);
        }
        AugmentStats after{};
        for (const Item& item : worn) add_difference(after, stats(item), stats(item, false));
        price -= point * after[options.goal];
        if (price < best) {
            best = price;
            result.valid = true;
            result.proposed = plan;
            result.after = after;
        }
        return -1;
    };
    if (unchanged_allowed) evaluate(initial);
    if (!unchanged_allowed) evaluate(fixed);

    // A host may reject a pair of otherwise legal placements (e.g. two copies of
    // one augment). In that case any legal solution must change at least one of
    // the occupied, unpinned sockets on that host. Re-solve with each exclusion.
    // Bound the work for pathological inventories with many interdependent choices.
    using Exclusions = std::vector<std::pair<int, int>>;
    std::vector<Exclusions> pending(1);
    const Cost work = static_cast<Cost>(n) * n * (count + n);
    int budget = static_cast<int>(std::clamp<Cost>(16000000 / (work + 1), 3, 128));
    while (!pending.empty() && budget-- > 0) {
        Exclusions banned = std::move(pending.back());
        pending.pop_back();
        std::vector<Cost> restore;
        for (const auto& [r, a] : banned) {
            restore.push_back(cost[r][a]);
            cost[r][a] = kImpossible;
        }
        const auto match = assign(cost, available);
        for (std::size_t k = 0; k < banned.size(); ++k) cost[banned[k].first][banned[k].second] = restore[k];
        auto proposal = fixed;
        for (int r = 0; r < n; ++r)
            if (match[r] < count) proposal[rows[r]] = match[r];
        const int bad = evaluate(proposal);
        if (bad < 0) continue;
        for (int r = 0; r < n; ++r) {
            if (host_of_[rows[r]] != bad || match[r] >= count) continue;
            pending.push_back(banned);
            pending.back().emplace_back(r, match[r]);
        }
    }
    if (!pending.empty()) {
        // Large numbers of duplicate copies can exhaust the search before it finds even
        // one conflict-free match. Build a feasible alternative with every preceding
        // placement already installed, and retain the better of it and the best so far.
        result.approximate = true;
        auto fallback = fixed;
        for (int r = 0; r < n; ++r) {
            int s = rows[r];
            auto& item = base[host_of_[s]];
            Cost price = cost[r][count + r];
            for (int a = 0; a < count; ++a) {
                if (!available[a] || cost[r][a] >= price || !fits(item, s, a)) continue;
                fallback[s] = a;
                price = cost[r][a];
            }
            if (fallback[s] < 0) continue;
            --available[fallback[s]];
            install(item, s, fallback[s]);
        }
        evaluate(fallback);
    }
    if (result.valid) {
        for (int a = 0; a < count; ++a) {
            const auto& aug = augments[a];
            if (aug.source < 0) continue;
            if (aug.source < worn_count ? result.proposed[aug.source] == a :
                std::find(result.proposed.begin(), result.proposed.end(), a) == result.proposed.end()) continue;
            result.remove.push_back(a);
            if (aug.distiller) ++result.distillers;
        }
    }
    return result;
}

} // namespace hailstone::game
