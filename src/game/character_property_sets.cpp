#include "game/character_property_sets.h"

#include <algorithm>
#include <charconv>
#include <optional>
#include <utility>

#include "game/eq_strings.h"

namespace hailstone::game {
namespace {

std::optional<std::uint32_t> parse_id(std::string_view field) {
    const auto first = field.find_first_not_of(" \t\r");
    if (first == std::string_view::npos) return std::nullopt;
    field = field.substr(first, field.find_last_not_of(" \t\r") - first + 1);
    const bool hex = field.starts_with("0x") || field.starts_with("0X");
    if (hex) field.remove_prefix(2);
    std::uint32_t value = 0;
    const auto end = field.data() + field.size();
    const auto result = std::from_chars(field.data(), end, value, hex ? 16 : 10);
    if (result.ec != std::errc{} || result.ptr != end) return std::nullopt;
    return value;
}

} // namespace

CharacterPropertySets CharacterPropertySets::parse(std::string_view text) {
    CharacterPropertySets table;
    if (text.starts_with("\xef\xbb\xbf")) text.remove_prefix(3);
    while (!text.empty()) {
        const auto newline = text.find('\n');
        const auto line = text.substr(0, newline);
        text.remove_prefix(newline == std::string_view::npos ? text.size() : newline + 1);
        const auto sep = line.find('^');
        if (sep == std::string_view::npos) continue;
        const auto set_id = parse_id(line.substr(0, sep));
        const auto property = parse_id(line.substr(sep + 1));
        if (!set_id || !property) continue;
        auto& members = table.sets_[*set_id];
        if (std::find(members.begin(), members.end(), *property) == members.end())
            members.push_back(*property);
    }
    return table;
}

std::span<const std::uint32_t> CharacterPropertySets::find(std::uint32_t set_id) const {
    auto it = sets_.find(set_id);
    return it == sets_.end() ? std::span<const std::uint32_t>{} : std::span<const std::uint32_t>(it->second);
}

std::string CharacterPropertySets::body_description(std::uint32_t set_id, const EqStrings& strings) const {
    if (!empty()) {
        constexpr std::pair<std::uint32_t, std::uint32_t> labels[] = {
            {21, 2437}, {5, 2438}, {26, 2439}, {24, 2440}, {6, 2441}, {4, 2442}, {1, 2443}, {22, 2444},
            {2, 2445}, {7, 2446}, {23, 2447}, {25, 2448}, {3, 2449}, {13, 2450}, {14, 2451}, {15, 2452},
            {12, 2453}, {28, 2454}, {19, 5754}, {20, 5786}, {34, 5841}, {18, 664},
        };
        const auto members = find(set_id);
        std::uint32_t label = 2455;
        for (const auto& [property, string_id] : labels) {
            if (std::ranges::find(members, property) == members.end()) continue;
            label = string_id;
            break;
        }
        if (strings.has(label)) return strings.format(label, {});
    }
    return "body type " + std::to_string(set_id);
}

} // namespace hailstone::game
