#include "render/actor_packs.h"

#include "game/appearance.h"
#include "game/world_state.h"

namespace hailstone::render {

assets::PackState spawn_pack_state(const game::Spawn& s) {
    assets::PackState st;
    st.class_id = s.class_id;
    // +0x14c's 0x4 / 0x8: aggressive, the flags the EQG ready stance reads (game/spawn_animation.h).
    st.combat = (s.player_state & 0xcu) != 0;
    const std::uint32_t primary = s.appearance.material[game::kSlotPrimary];
    const std::uint32_t secondary = s.appearance.material[game::kSlotSecondary];
    if (game::holds_instrument(s) || (!primary && !secondary)) st.style = assets::kPackStyleNone;
    else if (secondary && game::is_shield_model(secondary, nullptr)) st.style = assets::kPackStyleSH;
    else if (primary && secondary) st.style = assets::kPackStyleDW;
    else if (primary) st.style = assets::kPackStyle2H;
    else st.style = assets::kPackStyle1H;
    // `weapon=`: the hands' item types as known (game::held_types): the local player's exact, another spawn's from
    // its attacks; a weapon not known yet matches no weapon= rule.
    static_assert(game::kHeldNothing == assets::kPackHandNothing && game::kHeldUnknown == assets::kPackHandUnknown);
    const game::HeldTypes held = game::held_types(s, nullptr);
    assets::set_pack_weapons(st, held.primary, held.secondary);
    return st;
}

const std::string* SpawnPackPlays::choose(std::string_view slot, const assets::PackSet& set) const {
    if (set.single.empty()) return nullptr;
    auto it = slots_.find(slot);
    if (it == slots_.end()) it = slots_.emplace(std::string(slot), Slot{}).first;
    Slot& p = it->second;
    if (p.started && p.seq == seq_) return &p.chosen;
    p.started = true;
    p.seq = seq_;
    auto draw = [this](std::size_t n) { return n ? static_cast<std::size_t>((*rng_)() % n) : 0; };
    const bool combos = !set.combo.empty() && set.combo_every_min > 0;
    if (combos && p.next_combo == 0)
        p.next_combo = set.combo_every_min +
                       static_cast<std::uint32_t>(draw(set.combo_every_max - set.combo_every_min + 1));
    if (combos && p.singles >= p.next_combo) {
        // The combo plays whole on this play (combo_play = run).
        p.chosen = set.combo[set.combo_pick ? draw(set.combo.size()) : 0];
        p.singles = 0;
        p.next_combo = 0;
        return &p.chosen;
    }
    ++p.singles;
    switch (set.single_mode) {
    case assets::PackSet::Mode::Pick: p.chosen = set.single[draw(set.single.size())]; break;
    case assets::PackSet::Mode::Sequence: p.chosen = set.single[p.sequence++ % set.single.size()]; break;
    default: p.chosen = set.single.front(); break;
    }
    return &p.chosen;
}

} // namespace hailstone::render
