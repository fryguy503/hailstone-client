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
#include <unordered_map>

namespace hailstone::game {

struct GroupMember;
struct Spawn;
struct WorldState;

class SpawnNameLookup {
public:
    // Only group lookups restrict the spawn kind. A roster can omit the mercenary flag or an NPC spawn can
    // omit its mercenary flag. In all other cases an NPC is ineligible, even with an exact name.
    const Spawn* find(const WorldState& w, std::string_view name, bool display, const GroupMember* member = nullptr);

    // The spawn set does not change on a charm or MasterID update.
    void owners_changed() { owners_dirty_ = true; }

    const Spawn* pet_of(const WorldState& w, std::uint32_t owner);

private:
    using Index = std::unordered_multimap<std::string, std::uint32_t>;
    void refresh(const WorldState& w);

    const WorldState* world_ = nullptr;
    std::uint64_t serial_ = 0;
    std::size_t count_ = 0;
    Index exact_, shown_;
    bool owners_dirty_ = false;
    std::unordered_multimap<std::uint32_t, std::uint32_t> pets_;
    std::string key_;
};

} // namespace hailstone::game
