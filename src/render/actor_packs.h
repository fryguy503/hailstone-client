#pragma once

// An animation pack's choices for a spawn (docs/research/animation-packs.md), the same whichever renderer draws it
// (render/actor_renderer.h, render/portable_actors.h): what its `style=`, `combat` and `weapon=` rules read, and which
// of a slot's set it plays. A Hailstone extension, look-only.

#include <cstdint>
#include <map>
#include <random>
#include <string>
#include <string_view>

#include "assets/character.h"

namespace hailstone::game { struct Spawn; }

namespace hailstone::render {

// What an animation pack's `style=` and `combat` conditions read for a spawn ("Weapon styles"): a shield in the
// secondary is SH, something in both hands DW, an instrument or empty hands none. A primary alone is taken as
// two-handed, the proposal's guess before an attack tells; the attack that would correct it, the local player's own
// item types and the two-handed kinds are not read yet. Shields are the stock list's (game::is_shield_model without
// ActorTagInfo.txt's table, which the renderer does not hold).
assets::PackState spawn_pack_state(const game::Spawn& s);

// A spawn's plays of the slots an animation pack gives sets ("Variety"): one play per OP_Animation the spawn receives
// (Spawn::action_seq), the choice the same however often it is asked during that play. Each slot keeps its own count.
class SpawnPackPlays final : public assets::PackChooser {
public:
    // Drawing from the renderer's generator, or from one of its own seeded with `seed` (kept behind a pointer: the
    // chooser is not copied or moved).
    explicit SpawnPackPlays(std::minstd_rand& rng) : rng_(&rng) {}
    explicit SpawnPackPlays(std::uint32_t seed) : own_(seed), rng_(&own_) {}
    SpawnPackPlays(const SpawnPackPlays&) = delete;
    SpawnPackPlays& operator=(const SpawnPackPlays&) = delete;
    void set_play(std::uint32_t seq) { seq_ = seq; }
    const std::string* choose(std::string_view slot, const assets::PackSet& set) const override;

private:
    struct Slot {
        bool started = false;
        std::uint32_t seq = 0, singles = 0, next_combo = 0, sequence = 0;
        std::string chosen;
    };
    std::minstd_rand own_;
    std::minstd_rand* rng_;
    std::uint32_t seq_ = 0;
    mutable std::map<std::string, Slot, std::less<>> slots_;
};

} // namespace hailstone::render
