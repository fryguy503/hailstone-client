#pragma once

// A spawn by name for the lookups the UI makes every frame (each group member's gauge and label): an index of the
// zone's spawns by name, made again only when the spawn set changes (WorldState::spawn_set_serial: a spawn added,
// taken out, replaced or renamed), so a lookup is a hash probe rather than a walk over every spawn.
//
// The name a group member has is a player's: an exact name (case ignored) wins over a display name ("a_rat01" shown
// as "a rat"), and a player over an NPC of the same name, so an NPC whose name or display name matches does not stand
// in for the member. Between equals the lowest id is taken (the spawn map's order is not fixed).

#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>

#include "core/ascii_case.h"
#include "game/group.h"
#include "game/world_state.h"

namespace hailstone::game {

class SpawnNameLookup {
public:
    // Only group lookups restrict the spawn kind. A roster can omit the mercenary flag or an NPC spawn can
    // omit its mercenary flag. In all other cases an NPC is ineligible, even with an exact name.
    const Spawn* find(const WorldState& w, std::string_view name, bool display, const GroupMember* member = nullptr) {
        if (name.empty()) return nullptr;
        refresh(w);
        key_.clear();
        for (char c : name) key_ += ascii_lower(c);
        const Spawn* best = nullptr;
        const auto rank = [member](const Spawn& s) {
            return std::tuple{s.is_corpse, member && member->merc && !s.mercenary, s.is_npc, s.id};
        };
        const auto consider = [&](const Index& index) {
            auto [it, end] = index.equal_range(key_);
            for (; it != end; ++it) {
                const auto candidate = w.spawns.find(it->second);
                if (candidate == w.spawns.end()) continue;
                const auto& s = candidate->second;
                if (member) {
                    if (s.is_npc && !s.mercenary && !member->merc) continue;
                    if (member->merc && !s.is_npc && !s.mercenary) continue;
                    if (Spawn::GetSpawnType(&s) == eSpawnType::MOUNT) continue;
                }
                if (!best || rank(s) < rank(*best)) best = &s;
            }
        };
        consider(exact_);
        if (display && (!best || best->is_corpse)) consider(shown_);
        return best;
    }

    // The spawn set does not change on a charm or MasterID update.
    void owners_changed() { owners_dirty_ = true; }

    const Spawn* pet_of(const WorldState& w, std::uint32_t owner) {
        if (!owner) return nullptr;
        refresh(w);
        if (owners_dirty_) {
            pets_.clear();
            for (const auto& [id, s] : w.spawns)
                if (s.pet_owner_id) pets_.emplace(s.pet_owner_id, id);
            owners_dirty_ = false;
        }
        // Recheck live flags at lookup. Mercenaries can carry MasterID too. RoF2 reads the owner's PetID
        // (+0x2b4) instead; which spawns it can name is not traced (docs/unknowns.md "Group pet targeting").
        const Spawn* best = nullptr;
        auto [it, end] = pets_.equal_range(owner);
        for (; it != end; ++it) {
            const auto candidate = w.spawns.find(it->second);
            if (candidate == w.spawns.end()) continue;
            const auto& s = candidate->second;
            if (s.pet_owner_id == owner && s.id != owner && s.targetable && !s.is_corpse && !s.temp_pet &&
                !s.mercenary && Spawn::GetSpawnType(&s) == eSpawnType::PET && (!best || s.id < best->id))
                best = &s;
        }
        return best;
    }

private:
    using Index = std::unordered_multimap<std::string, std::uint32_t>;

    void refresh(const WorldState& w) {
        if (&w == world_ && w.spawn_set_serial == serial_ && w.spawns.size() == count_) return;
        exact_.clear();
        shown_.clear();
        pets_.clear();
        owners_dirty_ = false;
        for (const auto& [id, s] : w.spawns) {
            if (s.pet_owner_id) pets_.emplace(s.pet_owner_id, id);
            std::string key;
            for (char c : s.name) key += ascii_lower(c);
            std::string shown;
            for (char c : display_name(s.name)) shown += ascii_lower(c);
            // Some servers send a clean group name with only the numeric suffix removed.
            const auto n = key.find_last_not_of("0123456789") + 1;
            if (n && n < key.size() && key.compare(0, n, shown) != 0) shown_.emplace(key.substr(0, n), id);
            if (shown != key) shown_.emplace(std::move(shown), id);
            exact_.emplace(std::move(key), id);
        }
        world_ = &w;
        serial_ = w.spawn_set_serial;
        count_ = w.spawns.size();
    }

    const WorldState* world_ = nullptr;
    std::uint64_t serial_ = 0;
    std::size_t count_ = 0;
    Index exact_, shown_;
    bool owners_dirty_ = false;
    std::unordered_multimap<std::uint32_t, std::uint32_t> pets_;
    std::string key_;
};

} // namespace hailstone::game
