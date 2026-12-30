#pragma once

#include "assets/character.h"

namespace hailstone::assets {

// One self-contained glTF skin. The atlas stays with the model in the shared character store.
struct NativeCharacter {
    CharacterModel model;
    std::vector<std::byte> atlas;
};

NativeCharacter read_native_character(std::span<const std::byte> bytes, std::string_view code);

} // namespace hailstone::assets
