// The Options window's QoL tab switches (game/qol_options.h): defaults, option names and settings keys.

#include <doctest/doctest.h>

#include <fstream>
#include <iterator>
#include <string>

#include "core/config.h"
#include "game/qol_options.h"
#include "game/world_state.h"

using namespace hailstone;
using namespace hailstone::game;

TEST_CASE("qol options: every switch is on by default") {
    Config c;
    QolOptions o = load_qol_options(c);
    CHECK(o.npc_level);
    CHECK(o.npc_class);
    CHECK(o.map_click_target);
    CHECK(o.map_shift_nav);
    CHECK(o.buff_slot_details);
    for (auto name : {"qol_npc_level", "qol_npc_class", "qol_map_click_target", "qol_map_shift_nav", "qol_buff_slot_details"})
        CHECK(qol_option(o, name) == 1);
}

TEST_CASE("qol options: qol_colors changes with any colour and cannot be set") {
    QolOptions o;
    const auto before = qol_option(o, "qol_colors");
    REQUIRE(before);
    CHECK(*before >= 0);
    CHECK(set_qol_option(o, "qol_color_slot_text", 0x102030));
    CHECK(qol_option(o, "qol_colors") != before);
    CHECK(set_qol_option(o, "qol_color_slot_text", -1));
    CHECK(qol_option(o, "qol_colors") == before);
    CHECK_FALSE(set_qol_option(o, "qol_colors", 5));
}

TEST_CASE("qol options: set by option name, stored under qol.* and loaded again") {
    QolOptions o;
    CHECK(set_qol_option(o, "qol_npc_class", 0));
    CHECK(set_qol_option(o, "qol_map_shift_nav", 0));
    CHECK_FALSE(o.npc_class);
    CHECK_FALSE(o.map_shift_nav);
    CHECK(set_qol_option(o, "qol_map_shift_nav", 5)); // any non-zero value is on
    CHECK(o.map_shift_nav);
    CHECK(set_qol_option(o, "qol_map_shift_nav", 0));

    Config c;
    store_qol_options(o, c);
    CHECK(c.get_string("qol.npc_class", "") == "0");
    CHECK(c.get_string("qol.npc_level", "") == "1");
    QolOptions back = load_qol_options(c);
    CHECK(back.npc_level);
    CHECK_FALSE(back.npc_class);
    CHECK(back.map_click_target);
    CHECK_FALSE(back.map_shift_nav);
    CHECK(qol_option(back, "qol_npc_class") == 0);
}

TEST_CASE("qol options: Spell Slot Details' colours, stored as RRGGBB only when not the default") {
    Config c;
    QolOptions o = load_qol_options(c);
    CHECK(qol_option(o, "qol_color_label") == 0x6FC8C8);
    CHECK(qol_option(o, "qol_color_number") == 0xE6C86E);
    CHECK(qol_option(o, "qol_color_duration") == 0x8FD18F);
    CHECK(qol_option(o, "qol_color_message") == 0xEDE3A6);

    CHECK(set_qol_option(o, "qol_color_number", 0x7FD4E0));
    CHECK(o.slot_colors.number == 0xff7fd4e0u); // kept opaque
    store_qol_options(o, c);
    CHECK(c.get_string("qol.color_number", "") == "7FD4E0");
    CHECK_FALSE(c.get("qol.color_label")); // the default is not written
    QolOptions back = load_qol_options(c);
    CHECK(qol_option(back, "qol_color_number") == 0x7FD4E0);
    CHECK(back.slot_colors.label == SpellSlotColors{}.label);

    CHECK(set_qol_option(back, "qol_color_number", -1)); // the default again, and its key gone
    CHECK(back.slot_colors.number == SpellSlotColors{}.number);
    store_qol_options(back, c);
    CHECK_FALSE(c.get("qol.color_number"));

    // A hand-edited value: a leading '#' is fine, anything else keeps the default.
    c.set("qol.color_label", "#123abc");
    c.set("qol.color_message", "nope");
    QolOptions edited = load_qol_options(c);
    CHECK(qol_option(edited, "qol_color_label") == 0x123ABC);
    CHECK(edited.slot_colors.message == SpellSlotColors{}.message);
}

TEST_CASE("qol options: other names are not theirs") {
    QolOptions o;
    CHECK_FALSE(qol_option(o, "npc_level"));
    CHECK_FALSE(qol_option(o, "qol_map_npcs")); // the /mapfilter rows are answered by the client, not here
    CHECK_FALSE(set_qol_option(o, "plate_font_size", 20));
    CHECK(o.npc_level);
}

TEST_CASE("qol options: both UI packs' Options windows have the QoL tab, which holds Spell Slot Details") {
    for (const char* pack : {"modern", "gamepad"}) {
        std::ifstream in(std::string(HAILSTONE_SOURCE_DIR "/ui/") + pack + "/options.lua", std::ios::binary);
        REQUIRE(in);
        const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        INFO(pack);
        CHECK(text.find("\"QoL\"") != std::string::npos);
        for (const char* name : {"\"qol_map_npcs\"", "\"qol_map_target_line\"", "\"qol_map_held\""}) {
            CAPTURE(name);
            CHECK(text.find(name) != std::string::npos);
        }
        // moved, not copied: one row, at the top of the QoL tab's own function (modern) or page (gamepad)
        const auto tab = text.find(std::string(pack) == "modern" ? "local function qolTab()" : "{ \"QoL\", function()");
        const auto first = text.find("\"show_extended_spell_data\"");
        REQUIRE(tab != std::string::npos);
        REQUIRE(first != std::string::npos);
        CHECK(first > tab);
        CHECK(first < tab + 1000);
        CHECK(text.find("\"show_extended_spell_data\"", first + 1) == std::string::npos);
    }
}

TEST_CASE("qol options: the NPC tag after a living NPC's name") {
    game::Spawn npc;
    npc.is_npc = true;
    npc.level = 12;
    npc.class_id = 1; // Warrior
    auto tag = [&](const game::Spawn& s, bool level, bool cls) {
        std::string out = "a gnoll";
        append_npc_tag(out, s, level, cls);
        return out;
    };
    CHECK(tag(npc, true, true) == "a gnoll [12 WAR]");
    CHECK(tag(npc, true, false) == "a gnoll [12]");
    CHECK(tag(npc, false, true) == "a gnoll [WAR]");
    CHECK(tag(npc, false, false) == "a gnoll");

    game::Spawn berserker = npc;
    berserker.class_id = 16;
    berserker.level = 115;
    CHECK(tag(berserker, true, true) == "a gnoll [115 BER]");

    // No class (0): the level alone.
    game::Spawn plain = npc;
    plain.class_id = 0;
    CHECK(tag(plain, true, true) == "a gnoll [12]");
    CHECK(tag(plain, false, true) == "a gnoll");

    // Service classes (past the playable 16: guildmasters, bankers, merchants): neither.
    for (int id : {17, 20, 35, 40, 41, 61, 70}) {
        game::Spawn service = npc;
        service.class_id = static_cast<std::uint8_t>(id);
        CAPTURE(id);
        CHECK(tag(service, true, true) == "a gnoll");
    }

    // Level 0 shows none.
    game::Spawn unknown = npc;
    unknown.level = 0;
    CHECK(tag(unknown, true, true) == "a gnoll [WAR]");

    // Players and corpses never.
    game::Spawn player = npc;
    player.is_npc = false;
    CHECK(tag(player, true, true) == "a gnoll");
    game::Spawn corpse = npc;
    corpse.is_corpse = true;
    CHECK(tag(corpse, true, true) == "a gnoll");
}
