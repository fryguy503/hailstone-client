#include "app/qol_policy.h"

#include <array>

#include "plugin/policy.h"

namespace hailstone::app {
namespace {

struct Gate {
    std::string_view option; // hs.Option name
    bool plugin::QolRules::*rule;
};

constexpr std::array<Gate, 8> kGates{{
    {"qol_npc_level", &plugin::QolRules::npc_level},
    {"qol_npc_class", &plugin::QolRules::npc_class},
    {"show_extended_spell_data", &plugin::QolRules::spell_slot_details},
    {"qol_buff_slot_details", &plugin::QolRules::buff_slot_details},
    {"qol_map_npcs", &plugin::QolRules::map_npcs},
    {"qol_map_target_line", &plugin::QolRules::map_target_line},
    {"qol_map_click_target", &plugin::QolRules::map_click_target},
    {"qol_map_shift_nav", &plugin::QolRules::map_shift_nav},
}};

constexpr std::string_view kBlocked = "_blocked";

} // namespace

std::optional<bool> qol_allowed(const plugin::Rules* rules, std::string_view option) {
    for (const auto& g : kGates)
        if (option == g.option) return !rules || rules->qol.*g.rule;
    return std::nullopt;
}

std::optional<bool> qol_blocked_option(const plugin::Rules* rules, std::string_view name) {
    if (name.size() <= kBlocked.size() || !name.ends_with(kBlocked)) return std::nullopt;
    const auto allowed = qol_allowed(rules, name.substr(0, name.size() - kBlocked.size()));
    if (!allowed) return std::nullopt;
    return !*allowed;
}

} // namespace hailstone::app
