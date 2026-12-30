#include <doctest/doctest.h>

#include <array>
#include <filesystem>
#include <memory>
#include <string>

#include "app/actions_ui.h"
#include "app/hotbutton_diagnostics.h"
#include "app/lua_ui.h"
#include "core/config.h"
#include "core/game_dir.h"
#include "core/ini_file.h"
#include "game/hot_button_menu.h"
#include "mq_test_world.h"
#include "scratch_dir.h"

using namespace hailstone;

namespace {

using game::HotButtonType;

struct DiagnosticFixture {
    test::ScratchDir files{"hotbutton_diagnostics"};
    GameDir game_dir{files.path()};
    std::unique_ptr<net::GameConnection> conn = std::make_unique<net::GameConnection>(game_dir);
    Config config;
    std::unique_ptr<app::ActionsUi> actions = std::make_unique<app::ActionsUi>(config, files.path() / "hailstone.ini");
    game::HotButtonStore& store = actions->hot_buttons();
    game::SpellState& spells = net::GameConnectionTestAccess::spells(*conn);
    game::Inventory& inventory = net::GameConnectionTestAccess::inventory(*conn);
    app::UiHost host;

    DiagnosticFixture() {
        actions->enter_zone(files.path() / "hotbuttons.ini");
        host.in_game = host.ui_ready = true;
        host.actions = actions.get();
        host.hot_buttons = &store;
        host.conn = conn.get();
    }

    game::HotButton& set(int index, HotButtonType type, int slot) {
        auto& button = store.at(9, 9, index);
        button.type = type;
        button.slot = slot;
        return button;
    }
};

app::HotbuttonRepair choose(const app::HotbuttonDiagnostic& row, std::size_t index = 0) {
    const auto& option = row.choices.at(index);
    return {row.bar, row.page, row.slot, row.identity, option.button, option.target};
}

} // namespace

TEST_CASE("Hotbutton diagnostics: only broken references, including on a hidden last page") {
    DiagnosticFixture f;
    f.set(0, HotButtonType::InventorySlot, 23); // The slot itself remains a valid shortcut.
    f.set(1, HotButtonType::Social, game::kSocialCount + 5); // Alternate advancement.
    f.set(2, HotButtonType::Social, 1);
    f.store.social(1).lua.press = "return";
    f.set(3, HotButtonType::Social, 2);
    f.store.social(2).lines[0] = "/addoncommand";
    f.set(4, HotButtonType::Skill, game::mechanics::skill::kSlam);
    f.set(5, HotButtonType::PetCommand, 0);
    f.set(6, HotButtonType::SpellGem, 0);
    f.spells.gems[0] = {25, 9000}; // Waiting on a timer is not a broken link.
    f.set(7, HotButtonType::SpellGem, 1);
    f.spells.memorizing.emplace().gem = 1;
    f.set(8, HotButtonType::SpellGem, 2);
    f.spells.memorize_sent_gem = 2;
    f.set(9, HotButtonType::CombatSkill, 3);
    f.set(10, HotButtonType::Social, 119);
    f.store.social(119).name = "Assist";
    f.store.social(119).lines[3] = "  ";
    f.set(11, HotButtonType::SpellGem, 3);
    const auto revision = app::hotbutton_diagnostics_revision(f.host);
    const auto rows = app::scan_hotbuttons(f.host);
    REQUIRE(rows.size() == 3);
    CHECK(rows[0].slot == 9);
    CHECK(rows[1].slot == 10);
    CHECK(rows[1].reason.find("page 10, slot 12") != std::string::npos);
    CHECK(rows[2].bar == 9);
    CHECK(rows[2].page == 9);
    CHECK(rows[2].slot == 11);
    CHECK(rows[2].gem == 4);
    REQUIRE(rows[2].choices.size() == 2);
    CHECK(rows[2].choices[0].button.slot == 0);
    CHECK(rows[2].choices[1].button.empty());
    CHECK(f.store.page(9) == 0);
    CHECK_FALSE(f.actions->unsaved());
    CHECK_FALSE(std::filesystem::exists(f.actions->char_ini_path()));
    f.spells.gems[0].ready = 0;
    f.store.set_page(9, 2);
    CHECK(app::hotbutton_diagnostics_revision(f.host) == revision);
    f.spells.memorizing.reset();
    CHECK_FALSE(app::hotbutton_diagnostics_revision(f.host) == revision);
    CHECK(app::scan_hotbuttons(f.host).size() == 4);
    const auto before_skill = app::hotbutton_diagnostics_revision(f.host);
    f.actions->set_ability_button(true, 3, 30);
    CHECK_FALSE(app::hotbutton_diagnostics_revision(f.host) == before_skill);
    CHECK(app::scan_hotbuttons(f.host).size() == 3);
    f.actions->set_read_only(true); // No asynchronous save at teardown.
    f.host.in_game = false;
    CHECK(app::scan_hotbuttons(f.host).empty());
}

TEST_CASE("Hotbutton diagnostics: item lookup and replacement follow carried items across bags") {
    DiagnosticFixture f;
    net::Item potion;
    potion.id = 120;
    potion.name = "Potion";
    potion.serial = "0000000000000031";
    potion.effects[net::kEffectClick].effect = 19;
    net::Item bag;
    bag.item_class = 1;
    bag.bag_slots = 8;
    bag.contents.push_back({3, potion});
    REQUIRE(f.inventory.put(net::ItemSlot::possessions(23), bag));
    net::Item ordinary;
    ordinary.id = 100;
    REQUIRE(f.inventory.put(net::ItemSlot::possessions(25), ordinary));
    net::Item missing = potion;
    missing.id = 121;
    missing.serial = "0000000000000041";
    REQUIRE(f.inventory.put(net::ItemSlot::possessions(net::kSlotCursor), missing));
    REQUIRE(f.inventory.put({net::kInvBank, 1}, missing));
    f.set(0, HotButtonType::ItemLink, -1).guid = potion.serial;
    f.set(1, HotButtonType::ItemLink, -1).item_id = 120;
    f.set(2, HotButtonType::ItemLink, -1).item_id = 100;
    auto& broken = f.set(3, HotButtonType::ItemLink, -1);
    broken.guid = missing.serial;
    broken.item_id = 121;
    const auto rows = app::scan_hotbuttons(f.host);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].slot == 3);
    REQUIRE(rows[0].choices.size() == 2);
    CHECK(rows[0].choices[0].label == potion.name);
    const std::array edits{choose(rows[0])};
    CHECK(edits[0].button.guid == potion.serial);
    CHECK(edits[0].button.item_id == 120);
    std::string error;
    const auto before = app::hotbutton_diagnostics_revision(f.host);
    REQUIRE(f.inventory.take(net::ItemSlot::possessions(23, 3)));
    CHECK_FALSE(app::hotbutton_diagnostics_revision(f.host) == before);
    CHECK_FALSE(app::apply_hotbutton_repairs(f.host, edits, false, error));
    CHECK(broken.item_id == 121);
    REQUIRE(f.inventory.put(net::ItemSlot::possessions(27), potion));
    REQUIRE(app::apply_hotbutton_repairs(f.host, edits, false, error));
    CHECK(broken.guid == potion.serial);
    CHECK(app::scan_hotbuttons(f.host).empty());
}

TEST_CASE("Hotbutton diagnostics: validate the entire batch, then save once without changing pages or bindings") {
    DiagnosticFixture f;
    f.set(0, HotButtonType::SpellGem, 2);
    f.set(1, HotButtonType::Social, 4);
    f.set(2, HotButtonType::Ability, 1);
    f.set(3, HotButtonType::CombatSkill, 3);
    f.store.social(17).name = "Assist";
    f.store.social(17).lines[0] = "/assist";
    f.store.abilities[5] = 27;
    f.spells.gems[1].spell = 12;
    f.store.set_page(9, 5);
    const auto bindings = f.actions->keymap();
    const auto rows = app::scan_hotbuttons(f.host);
    REQUIRE(rows.size() == 4);
    REQUIRE(rows[0].choices.size() == 2);
    REQUIRE(rows[1].choices.size() == 2);
    REQUIRE(rows[2].choices.size() == 2);
    REQUIRE(rows[3].choices.size() == 1);
    const std::array edits{choose(rows[0]), choose(rows[1]), choose(rows[2]), choose(rows[3])};
    std::string error;
    REQUIRE(app::apply_hotbutton_repairs(f.host, edits, true, error));
    CHECK_FALSE(std::filesystem::exists(f.actions->char_ini_path()));
    const auto before = app::hotbutton_diagnostics_revision(f.host);
    f.spells.gems[1].spell = 25;
    CHECK_FALSE(app::apply_hotbutton_repairs(f.host, edits, false, error));
    f.spells.gems[1].spell = 12;
    f.store.social(17).lines[0] = "/sit";
    CHECK_FALSE(app::apply_hotbutton_repairs(f.host, edits, false, error));
    f.store.social(17).lines[0] = "/assist";
    f.store.abilities[5] = 53;
    CHECK_FALSE(app::apply_hotbutton_repairs(f.host, edits, false, error));
    f.store.abilities[5] = 27;
    f.store.combat_skills[3] = 30;
    CHECK_FALSE(app::apply_hotbutton_repairs(f.host, edits, false, error));
    f.store.combat_skills[3] = -1;
    CHECK(f.store.at(9, 9, 0).slot == 2);
    CHECK_FALSE(std::filesystem::exists(f.actions->char_ini_path()));
    auto& unrelated = f.store.at(9, 5, 0);
    unrelated.type = HotButtonType::MenuButton;
    unrelated.label = "Who";
    REQUIRE(app::apply_hotbutton_repairs(f.host, edits, false, error));
    CHECK_FALSE(app::hotbutton_diagnostics_revision(f.host) == before);
    CHECK(f.store.page(9) == 5);
    CHECK(f.store.current(9, 0).label == "Who");
    CHECK(bindings.same_bindings(f.actions->keymap()));
    CHECK(app::scan_hotbuttons(f.host).empty());
    CHECK_FALSE(app::apply_hotbutton_repairs(f.host, edits, false, error));
    IniFile disk;
    REQUIRE(disk.load(f.actions->char_ini_path()));
    for (const auto& edit : edits) {
        const auto text = disk.get_string("HotButtons10", "Page10Button" + std::to_string(edit.slot + 1));
        CHECK(game::parse_hot_button(text) == edit.button);
    }
}

TEST_CASE("Hotbutton diagnostics: locks, character switches and external changes veto pending edits") {
    DiagnosticFixture f;
    auto& button = f.set(11, HotButtonType::Ability, 5);
    auto rows = app::scan_hotbuttons(f.host);
    REQUIRE(rows.size() == 1);
    const std::array edits{choose(rows[0])};
    std::string error;
    for (const auto* lock : {"hud.lockLayout.HotButtonWnd10", "hud.hotbar.10.buttonsLocked", "hud.hotbar.global.buttonsLocked"}) {
        f.host.layout_setting = [lock](std::string_view key) { return key == lock ? "1" : ""; };
        rows = app::scan_hotbuttons(f.host);
        REQUIRE(rows.size() == 1);
        CHECK(rows[0].choices.empty());
        CHECK_FALSE(app::apply_hotbutton_repairs(f.host, edits, true, error));
    }
    f.host.layout_setting = {};
    CHECK_FALSE(app::apply_hotbutton_repairs(f.host, std::array{edits[0], edits[0]}, false, error));
    auto invalid = edits;
    invalid[0].page = game::kHotPages;
    CHECK_FALSE(app::apply_hotbutton_repairs(f.host, invalid, false, error));
    invalid = edits;
    invalid[0].button.type = HotButtonType::MenuButton;
    CHECK_FALSE(app::apply_hotbutton_repairs(f.host, invalid, false, error));
    button.label = "Changed";
    CHECK_FALSE(app::apply_hotbutton_repairs(f.host, edits, false, error));
    button.label.clear();
    f.host.trusted_ui = false;
    CHECK_FALSE(app::apply_hotbutton_repairs(f.host, edits, false, error));
    f.host.trusted_ui = true;
    f.actions->set_read_only(true);
    CHECK_FALSE(app::apply_hotbutton_repairs(f.host, edits, false, error));
    f.actions->set_read_only(false);
    REQUIRE(app::apply_hotbutton_repairs(f.host, edits, true, error));
    IniFile external;
    external.set_int("BlockedSpells", "BlockedSpellID0", 74);
    REQUIRE(external.save(f.actions->char_ini_path()));
    CHECK_FALSE(app::apply_hotbutton_repairs(f.host, edits, false, error));
    CHECK(button.type == HotButtonType::Ability);
    f.actions->enter_zone(f.files.path() / "other.ini");
    f.set(11, HotButtonType::Ability, 5);
    CHECK_FALSE(app::apply_hotbutton_repairs(f.host, edits, false, error));
    CHECK_FALSE(std::filesystem::exists(f.actions->char_ini_path()));
}
