#pragma once

// The server's [qol] over the Options window's QoL tab (plugin::QolRules; docs/dev-ui.md "QoL tab"), as Fast Camp's
// rule is over its option (app/fast_camp_option.h). For qol_npc_level, qol_npc_class, show_extended_spell_data,
// qol_buff_slot_details, qol_map_npcs, qol_map_target_line, qol_map_click_target and qol_map_shift_nav:
//   <option>          reads 0 while the server turns its feature off; setting it then leaves the saved choice alone,
//                     so it returns on another server
//   <option>_blocked  read only: 1 while the server turns it off
// No rules (no session, no hailstone.cfg) block nothing.

#include <optional>
#include <string_view>

namespace hailstone::plugin {
struct Rules;
}

namespace hailstone::app {

// true: `option`'s feature is allowed; false: the server's [qol] turns it off; nullopt: [qol] does not cover it.
std::optional<bool> qol_allowed(const plugin::Rules* rules, std::string_view option);
// For "<option>_blocked" of an option above: whether the server turns it off; nullopt for any other name.
std::optional<bool> qol_blocked_option(const plugin::Rules* rules, std::string_view name);

} // namespace hailstone::app
