#include "game/qol_options.h"

#include <array>
#include <charconv>
#include <cstdint>
#include <format>
#include <system_error>

#include "core/config.h"
#include "game/eq_names.h"
#include "game/world_state.h"

namespace hailstone::game {
namespace {

struct Switch {
    std::string_view option; // hs.Option name
    std::string_view key;    // hailstone.ini key
    bool QolOptions::*field;
};

constexpr std::array<Switch, 5> kSwitches{{
    {"qol_npc_level", "qol.npc_level", &QolOptions::npc_level},
    {"qol_npc_class", "qol.npc_class", &QolOptions::npc_class},
    {"qol_map_click_target", "qol.map_click_target", &QolOptions::map_click_target},
    {"qol_map_shift_nav", "qol.map_shift_nav", &QolOptions::map_shift_nav},
    {"qol_buff_slot_details", "qol.buff_slot_details", &QolOptions::buff_slot_details},
}};

struct Colour {
    std::string_view option;
    std::string_view key;
    std::uint32_t SpellSlotColors::*field;
};

constexpr std::array<Colour, 8> kColours{{
    {"qol_color_label", "qol.color_label", &SpellSlotColors::label},
    {"qol_color_number", "qol.color_number", &SpellSlotColors::number},
    {"qol_color_duration", "qol.color_duration", &SpellSlotColors::duration},
    {"qol_color_message", "qol.color_message", &SpellSlotColors::message},
    {"qol_color_description", "qol.color_description", &SpellSlotColors::description},
    {"qol_color_recast", "qol.color_recast", &SpellSlotColors::recast},
    {"qol_color_effect", "qol.color_effect", &SpellSlotColors::effect},
    {"qol_color_slot_text", "qol.color_slot_text", &SpellSlotColors::slot_text},
}};

constexpr std::uint32_t kOpaque = 0xff000000u;

// "RRGGBB" (a leading '#' allowed): the colour, opaque; nullopt for anything else.
std::optional<std::uint32_t> parse_rgb(std::string_view text) {
    if (text.starts_with('#')) text.remove_prefix(1);
    if (text.size() != 6) return std::nullopt;
    std::uint32_t v = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), v, 16);
    if (ec != std::errc() || end != text.data() + text.size()) return std::nullopt;
    return kOpaque | v;
}

} // namespace

QolOptions load_qol_options(const Config& config) {
    QolOptions o;
    for (const auto& s : kSwitches) o.*s.field = config.get_bool(s.key, o.*s.field);
    for (const auto& c : kColours)
        if (auto v = parse_rgb(config.get_string(c.key, ""))) o.slot_colors.*c.field = *v;
    return o;
}

void store_qol_options(const QolOptions& o, Config& config) {
    for (const auto& s : kSwitches) config.set_bool(s.key, o.*s.field);
    const SpellSlotColors defaults;
    for (const auto& c : kColours) {
        const std::uint32_t v = o.slot_colors.*c.field;
        if (v == defaults.*c.field) config.erase(c.key);
        else config.set(c.key, std::format("{:06X}", v & 0xffffffu));
    }
}

std::optional<int> qol_option(const QolOptions& o, std::string_view name) {
    for (const auto& s : kSwitches)
        if (name == s.option) return o.*s.field ? 1 : 0;
    for (const auto& c : kColours)
        if (name == c.option) return static_cast<int>(o.slot_colors.*c.field & 0xffffffu);
    if (name == "qol_colors") { // read only: a fingerprint of all eight (FNV-1a), for a window's cache key
        std::uint32_t h = 2166136261u;
        for (const auto& c : kColours) {
            h ^= o.slot_colors.*c.field;
            h *= 16777619u;
        }
        return static_cast<int>(h & 0x7fffffffu);
    }
    return std::nullopt;
}

bool set_qol_option(QolOptions& o, std::string_view name, int value) {
    for (const auto& s : kSwitches) {
        if (name != s.option) continue;
        o.*s.field = value != 0;
        return true;
    }
    for (const auto& c : kColours) {
        if (name != c.option) continue;
        o.slot_colors.*c.field =
            value < 0 ? SpellSlotColors{}.*c.field : kOpaque | (static_cast<std::uint32_t>(value) & 0xffffffu);
        return true;
    }
    return false;
}

void append_npc_tag(std::string& out, const Spawn& s, bool level, bool cls) {
    if (!s.is_npc || s.is_corpse || (!level && !cls)) return;
    constexpr std::uint8_t kLastPlayableClass = 16; // Berserker
    const bool playable = s.class_id >= 1 && s.class_id <= kLastPlayableClass;
    const bool service = s.class_id > kLastPlayableClass;
    const bool show_level = level && !service && s.level > 0;
    const bool show_class = cls && playable;
    if (!show_level && !show_class) return;
    out += " [";
    if (show_level) {
        char digits[4];
        const auto end = std::to_chars(digits, digits + sizeof digits, static_cast<unsigned>(s.level)).ptr;
        out.append(digits, end);
    }
    if (show_class) {
        if (show_level) out += ' ';
        out += class_short_name(s.class_id);
    }
    out += ']';
}

} // namespace hailstone::game
