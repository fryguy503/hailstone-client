#pragma once

// A character's look as character select sends it (net::CharacterSelectEntry), in a compact text for server.ini:
// the header numbers separated by spaces, then each equipment slot that is not all zero as " |<slot>:<six numbers>".
// race and class_id are the shroud's when there is one. parse_look refuses another version, missing or extra
// fields, numbers outside their type and unknown or repeated slots; a broken look saved in a file is read as none.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace hailstone {

struct CharacterLook {               // race and class_id: the shroud's when there is one
    std::uint32_t race = 0, deity = 0, drakkin_heritage = 0, drakkin_tattoo = 0, drakkin_details = 0;
    std::uint32_t primary_id_file = 0, secondary_id_file = 0;
    std::uint8_t class_id = 0, gender = 0, face = 0, hair_style = 0, hair_color = 0, beard = 0, beard_color = 0;
    std::uint8_t eye_color1 = 0, eye_color2 = 0, texture = 0xff, helm = 0xff;
    struct Slot { std::uint32_t material=0, variation=0, elite_material=0, hero_forge=0, new_armor_type=0, tint=0; bool operator==(const Slot&) const = default; };
    std::array<Slot, 9> equip{};
    bool operator==(const CharacterLook&) const = default;
};
std::string look_text(const CharacterLook&);
std::optional<CharacterLook> parse_look(std::string_view);

} // namespace hailstone
