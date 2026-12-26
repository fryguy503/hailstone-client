#include "core/character_look.h"

#include <array>
#include <cstddef>
#include <format>
#include <limits>
#include <vector>

namespace hailstone {

namespace {

constexpr std::size_t kMaxLookText = 1024;
constexpr std::size_t kHeaderFields = 19;
constexpr std::uint32_t kMaxRace = 65535;
constexpr std::size_t kSlotCount = 9;
constexpr std::size_t kSlotFields = 6;

// One unsigned decimal number, no sign or blanks, at most `max`.
bool parse_number(std::string_view text, std::uint32_t max, std::uint32_t& out) {
    if (text.empty()) return false;
    std::uint32_t value = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return false;
        const auto digit = static_cast<std::uint32_t>(c - '0');
        if (digit > max || value > (max - digit) / 10) return false;
        value = value * 10 + digit;
    }
    out = value;
    return true;
}

bool parse_u8(std::string_view text, std::uint8_t& out) {
    std::uint32_t value = 0;
    if (!parse_number(text, 255, value)) return false;
    out = static_cast<std::uint8_t>(value);
    return true;
}

bool parse_u32(std::string_view text, std::uint32_t& out) {
    return parse_number(text, std::numeric_limits<std::uint32_t>::max(), out);
}

std::vector<std::string_view> split_fields(std::string_view text, char separator) {
    std::vector<std::string_view> out;
    std::size_t start = 0;
    while (true) {
        const std::size_t at = text.find(separator, start);
        out.push_back(text.substr(start, at == std::string_view::npos ? std::string_view::npos : at - start));
        if (at == std::string_view::npos) break;
        start = at + 1;
    }
    return out;
}

} // namespace

std::string look_text(const CharacterLook& look) {
    std::string out = std::format(
        "1 {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {}", look.race, look.class_id, look.deity, look.gender,
        look.face, look.hair_style, look.hair_color, look.beard, look.beard_color, look.eye_color1, look.eye_color2,
        look.texture, look.helm, look.drakkin_heritage, look.drakkin_tattoo, look.drakkin_details, look.primary_id_file,
        look.secondary_id_file);
    for (std::size_t s = 0; s < look.equip.size(); ++s) {
        const CharacterLook::Slot& slot = look.equip[s];
        if (slot.material == 0 && slot.variation == 0 && slot.elite_material == 0 && slot.hero_forge == 0 &&
            slot.new_armor_type == 0 && slot.tint == 0)
            continue;
        out += std::format(" |{}:{},{},{},{},{},{}", s, slot.material, slot.variation, slot.elite_material,
                           slot.hero_forge, slot.new_armor_type, slot.tint);
    }
    return out;
}

std::optional<CharacterLook> parse_look(std::string_view text) {
    if (text.size() > kMaxLookText) return std::nullopt;
    const std::size_t bar = text.find(" |");
    const std::string_view header = text.substr(0, bar == std::string_view::npos ? text.size() : bar);
    const std::vector<std::string_view> fields = split_fields(header, ' ');
    if (fields.size() != kHeaderFields) return std::nullopt;

    std::uint32_t version = 0;
    if (!parse_u32(fields[0], version) || version != 1) return std::nullopt;

    CharacterLook look;
    if (!parse_number(fields[1], kMaxRace, look.race) || look.race == 0) return std::nullopt;
    if (!parse_u8(fields[2], look.class_id)) return std::nullopt;
    if (!parse_u32(fields[3], look.deity)) return std::nullopt;
    if (!parse_u8(fields[4], look.gender)) return std::nullopt;
    if (!parse_u8(fields[5], look.face)) return std::nullopt;
    if (!parse_u8(fields[6], look.hair_style)) return std::nullopt;
    if (!parse_u8(fields[7], look.hair_color)) return std::nullopt;
    if (!parse_u8(fields[8], look.beard)) return std::nullopt;
    if (!parse_u8(fields[9], look.beard_color)) return std::nullopt;
    if (!parse_u8(fields[10], look.eye_color1)) return std::nullopt;
    if (!parse_u8(fields[11], look.eye_color2)) return std::nullopt;
    if (!parse_u8(fields[12], look.texture)) return std::nullopt;
    if (!parse_u8(fields[13], look.helm)) return std::nullopt;
    if (!parse_u32(fields[14], look.drakkin_heritage)) return std::nullopt;
    if (!parse_u32(fields[15], look.drakkin_tattoo)) return std::nullopt;
    if (!parse_u32(fields[16], look.drakkin_details)) return std::nullopt;
    if (!parse_u32(fields[17], look.primary_id_file)) return std::nullopt;
    if (!parse_u32(fields[18], look.secondary_id_file)) return std::nullopt;

    std::array<bool, kSlotCount> seen{};
    std::size_t at = bar;
    while (at != std::string_view::npos) {
        const std::size_t start = at + 2; // past " |"
        const std::size_t next = text.find(" |", start);
        const std::string_view entry =
            text.substr(start, next == std::string_view::npos ? std::string_view::npos : next - start);
        at = next;

        const std::size_t colon = entry.find(':');
        if (colon == std::string_view::npos) return std::nullopt;
        std::uint32_t index = 0;
        if (!parse_number(entry.substr(0, colon), static_cast<std::uint32_t>(kSlotCount - 1), index)) return std::nullopt;
        if (seen[index]) return std::nullopt;
        seen[index] = true;

        const std::vector<std::string_view> values = split_fields(entry.substr(colon + 1), ',');
        if (values.size() != kSlotFields) return std::nullopt;
        CharacterLook::Slot& slot = look.equip[index];
        if (!parse_u32(values[0], slot.material) || !parse_u32(values[1], slot.variation) ||
            !parse_u32(values[2], slot.elite_material) || !parse_u32(values[3], slot.hero_forge) ||
            !parse_u32(values[4], slot.new_armor_type) || !parse_u32(values[5], slot.tint))
            return std::nullopt;
    }
    return look;
}

} // namespace hailstone
