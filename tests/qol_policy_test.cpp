// The server's [qol] over the QoL tab's options (app/qol_policy.h, plugin::QolRules).

#include <doctest/doctest.h>

#include "app/qol_policy.h"
#include "plugin/policy.h"

using namespace hailstone;

TEST_CASE("qol policy: [qol] parses each feature, all on by default") {
    const auto none = plugin::parse_server_cfg("");
    CHECK(none.qol.all_on());

    std::vector<std::string> warnings;
    const auto r = plugin::parse_server_cfg("[qol]\nnpc_level = off\nmap_shift_nav = off\nmap_npcs = on\n", &warnings);
    CHECK(warnings.empty());
    CHECK_FALSE(r.qol.npc_level);
    CHECK_FALSE(r.qol.map_shift_nav);
    CHECK(r.qol.npc_class);
    CHECK(r.qol.spell_slot_details);
    CHECK(r.qol.map_npcs);
    CHECK(r.qol.map_target_line);
    CHECK(r.qol.map_click_target);
    CHECK_FALSE(r.qol.all_on());
    CHECK(r.script_sections.find("qol") == r.script_sections.end()); // one of Hailstone's own sections

    warnings.clear();
    const auto bad = plugin::parse_server_cfg("[qol]\nnpc_class = maybe\nflying = off\n", &warnings);
    CHECK(bad.qol.npc_class); // a value that is not on or off leaves the default
    CHECK(warnings.size() == 2);
}

TEST_CASE("qol policy: a feature the server turns off reads 0 and says it is blocked") {
    CHECK(app::qol_allowed(nullptr, "qol_npc_level") == true); // no rules: nothing blocked
    CHECK(app::qol_blocked_option(nullptr, "qol_npc_level_blocked") == false);

    plugin::Rules rules = plugin::parse_server_cfg("[qol]\nspell_slot_details = off\nmap_target_line = off\n");
    CHECK(app::qol_allowed(&rules, "show_extended_spell_data") == false);
    CHECK(app::qol_allowed(&rules, "qol_map_target_line") == false);
    CHECK(app::qol_allowed(&rules, "qol_npc_level") == true);
    CHECK(app::qol_blocked_option(&rules, "show_extended_spell_data_blocked") == true);
    CHECK(app::qol_blocked_option(&rules, "qol_map_npcs_blocked") == false);

    // Options [qol] does not cover are none of its business.
    CHECK_FALSE(app::qol_allowed(&rules, "fast_camp"));
    CHECK_FALSE(app::qol_allowed(&rules, "qol_map_held"));
    CHECK_FALSE(app::qol_blocked_option(&rules, "fast_camp_blocked"));
    CHECK_FALSE(app::qol_blocked_option(&rules, "_blocked"));
    CHECK_FALSE(app::qol_blocked_option(&rules, "qol_npc_level"));
}

TEST_CASE("qol policy: every [qol] key has an option and the reverse") {
    for (const auto& k : plugin::kQolRuleKeys) {
        plugin::Rules rules;
        rules.qol.*k.field = false;
        int blocked = 0;
        for (auto option : {"qol_npc_level", "qol_npc_class", "show_extended_spell_data", "qol_buff_slot_details", "qol_map_npcs",
                            "qol_map_target_line", "qol_map_click_target", "qol_map_shift_nav"})
            if (app::qol_allowed(&rules, option) == false) ++blocked;
        CAPTURE(k.key);
        CHECK(blocked == 1);
    }
}
