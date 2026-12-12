#pragma once

// An item's model shown alone (the item preview's item, the viewer's item pictures): IT<n>'s mesh on a one-bone
// stand-in character at rest, its actor emitters on that bone, as the original's preview shows the item's actor alone
// (0x577440).

#include <cstdint>
#include <memory>
#include <optional>

#include "assets/character.h"

namespace hailstone::assets {

struct ItemStandIn {
    std::shared_ptr<CharacterModel> model; // its bounds the mesh's (or its emitters' when it has no vertices)
    std::shared_ptr<CharacterMesh> mesh;
};

// IT<number>'s stand-in from `library`, or nullopt when the item has no model, or nothing to show.
std::optional<ItemStandIn> item_stand_in(const CharacterLibrary& library, std::uint32_t number);

} // namespace hailstone::assets
