// The bag windows (app/lua_ui_items.cpp Containers, through the hs API) and item moves while casting
// (GameConnection::move_blocked_by_cast), against the mock server: each bag slot has its window (Pack<n> for general
// slot 22 + n), a bag swapped into an open bag's slot closes that bag's window (and a tradeskill window showing it),
// and no OP_MoveItem out of a slot other than the cursor goes out during a cast that is not a bard song.
#include <doctest/doctest.h>

#include <array>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include <imgui.h>
#include <lua.hpp>

#include "app/lua_ui.h"
#include "game/spells.h"
#include "mock_server/harness.h"
#include "mq_test_world.h"
#include "net/ability_packets.h"
#include "net/item_packets.h"

using namespace hailstone;
using namespace hailstone::test;

namespace {

using A = net::GameConnectionTestAccess;

net::Item item(std::uint32_t id, const char* name, std::int16_t slot, const char* serial) {
    net::Item it;
    it.id = id;
    it.name = name;
    it.serial = serial;
    it.slot = net::ItemSlot::possessions(slot);
    return it;
}

net::Item bag(std::uint32_t id, const char* name, std::int16_t slot, const char* serial, std::uint8_t type = 0) {
    net::Item it = item(id, name, slot, serial);
    it.item_class = 1;
    it.bag_slots = 8;
    it.bag_type = type;
    return it;
}

std::string run(lua_State* L, const std::string& code) {
    if (luaL_dostring(L, code.c_str()) != LUA_OK) {
        std::string e = lua_tostring(L, -1);
        lua_settop(L, 0);
        return "error: " + e;
    }
    std::string out = lua_isnil(L, -1) ? "nil" : luaL_tolstring(L, -1, nullptr);
    lua_settop(L, 0);
    return out;
}

// The mock's profile has coin on the cursor: into the purse, so that clicks pick up and put down items.
void clear_cursor_coin(net::GameConnection& conn) {
    for (int t = 0; t < 4; ++t)
        if (conn.cursor_coins()[static_cast<std::size_t>(3 - t)]) conn.inventory_money_button(t, -1, nullptr);
}

// A spells_us.txt line with every column "0" except the given ones (no effects in slots 1..12: 254).
std::string spell_line(std::initializer_list<std::pair<int, std::string>> set) {
    std::vector<std::string> cols(237, "0");
    for (int i = 1; i <= 8; ++i) cols[static_cast<std::size_t>(i)].clear();
    for (int i = 86; i <= 97; ++i) cols[static_cast<std::size_t>(i)] = "254";
    for (const auto& [c, v] : set) cols[static_cast<std::size_t>(c)] = v;
    std::string line;
    for (std::size_t i = 0; i < cols.size(); ++i) line += (i ? "^" : "") + cols[i];
    return line;
}

struct Lua {
    app::UiHost host;
    std::unique_ptr<app::UiApi> api;
    lua_State* L = nullptr;
    explicit Lua(net::GameConnection& conn) {
        host.in_game = host.ui_ready = true;
        host.conn = &conn;
        api = std::make_unique<app::UiApi>(host);
        L = luaL_newstate();
        luaL_openlibs(L);
        lua_newtable(L);
        api->register_functions(L);
        lua_setglobal(L, "hs");
    }
    ~Lua() { lua_close(L); }
    Lua(const Lua&) = delete;
    Lua& operator=(const Lua&) = delete;
    std::string operator()(const std::string& code) { return run(L, code); }
};

// An ImGui context for the test, made first and so gone last.
struct ImGuiScope {
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGuiScope() = default;
    ~ImGuiScope() { ImGui::DestroyContext(ctx); }
    ImGuiScope(const ImGuiScope&) = delete;
    ImGuiScope& operator=(const ImGuiScope&) = delete;
};

int moves(Rig& rig) { return MockEqServer::count(rig.server.zone_log, net::Op::MoveItem); }

} // namespace

TEST_CASE("bag windows: each bag slot has its own window, whatever else opens or closes") {
    ImGuiScope imgui; // the hs API reads the keyboard's modifiers
    MockConfig config = MockConfig::standard();
    config.characters[0].inventory.push_back(bag(1001, "Bag A", 23, "0000000000000011"));
    config.characters[0].inventory.push_back(bag(1002, "Bag B", 24, "0000000000000012"));
    config.characters[0].inventory.push_back(bag(1003, "Bag C", 25, "0000000000000013"));
    config.characters[0].inventory.push_back(bag(1004, "Bag J", 32, "0000000000000014"));
    Rig rig(std::move(config));
    REQUIRE(rig.to_zone());
    Lua lua(rig.conn);

    // General slot 23 + n - 1 is Pack<n>, open or not.
    for (int s = 23; s <= 25; ++s) CHECK(lua("return hs.ClickSlot(" + std::to_string(s) + ", nil, 'right')") == "true");
    CHECK(lua("return (hs.BagInfo('Pack1'))") == "Bag A");
    CHECK(lua("return (hs.BagInfo('Pack2'))") == "Bag B");
    CHECK(lua("return (hs.BagInfo('Pack3'))") == "Bag C");
    CHECK(lua("return select(5, hs.BagInfo('Pack3'))") == "25");

    // One closes: the others stay in their windows.
    lua("hs.ShowWindow('Pack1', false)");
    CHECK(lua("return hs.WindowShown('Pack1')") == "false");
    CHECK(lua("return (hs.BagInfo('Pack2'))") == "Bag B");
    CHECK(lua("return (hs.BagInfo('Pack3'))") == "Bag C");

    // The tenth general slot's bag opens in Pack10, not in the window just freed.
    CHECK(lua("return hs.ClickSlot(32, nil, 'right')") == "true");
    CHECK(lua("return (hs.BagInfo('Pack10'))") == "Bag J");
    CHECK(lua("return hs.WindowShown('Pack1')") == "false");

    // Its slot's right click closes the bag in its own window.
    CHECK(lua("return hs.ClickSlot(24, nil, 'right')") == "true");
    CHECK(lua("return hs.WindowShown('Pack2')") == "false");
    CHECK(lua("return (hs.BagInfo('Pack3'))") == "Bag C");

    // No other names: the old pool's, past a family's end, or with a leading zero.
    for (const char* name : {"Bag1", "Pack0", "Pack11", "Pack03", "BankPack25", "SharedBankPack3", "pack3"})
        CHECK(lua(std::string("return hs.BagInfo('") + name + "')") == "nil");
}

TEST_CASE("bag windows: a mixing bowl opens the recipe window at zero Baking") {
    constexpr std::uint32_t baking = 60;
    constexpr std::uint32_t alchemy = 59;
    ImGuiScope imgui;
    MockConfig config = MockConfig::standard();
    config.characters[0].level = 1;
    config.characters[0].inventory.push_back(bag(1001, "Mixing Bowl", 23, "0000000000000011", 14));
    config.characters[0].inventory.push_back(bag(1002, "Medicine Bag", 24, "0000000000000012", 9));
    Rig rig(std::move(config));
    // Baking is available to this warrior at level 1. The fixture gives no Alchemy cap.
    std::filesystem::create_directories(rig.dir.path() / "Resources");
    std::ofstream(rig.dir.path() / "Resources/SkillCaps.txt") << "1^60^1^5^0\n1^60^100^250^0\n";
    rig.game.rescan();
    rig.conn.reload_game_files();
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    Lua lua(conn);

    conn.receive_zone_packet_for_test(net::encode_skill_update({baking, 0, 0}));
    REQUIRE(conn.skill_value(baking) == 0);
    CHECK(lua("return hs.ClickSlot(23, nil, 'right')") == "true");
    REQUIRE(conn.tradeskill().open);
    CHECK(conn.tradeskill().container_id == 1001);
    CHECK(lua("return hs.WindowShown('Pack1')") == "false");
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, net::Op::RecipesFavorite) == 1; }));
    lua("hs.ShowWindow('TradeskillWnd', false)");
    REQUIRE_FALSE(conn.tradeskill().open);

    conn.receive_zone_packet_for_test(net::encode_skill_update({baking, 1, 0}));
    REQUIRE(conn.skill_value(baking) == 1);
    CHECK(lua("return hs.ClickSlot(23, nil, 'right')") == "true");
    REQUIRE(conn.tradeskill().open);
    CHECK(conn.tradeskill().container_id == 1001);
    lua("hs.ShowWindow('TradeskillWnd', false)");
    REQUIRE_FALSE(conn.tradeskill().open);

    conn.receive_zone_packet_for_test(net::encode_skill_update({alchemy, 0, 0}));
    CHECK(lua("return hs.ClickSlot(24, nil, 'right')") == "true");
    CHECK_FALSE(conn.tradeskill().open);
    CHECK(lua("return hs.WindowShown('Pack2')") == "true");
}

TEST_CASE("bag windows: a bag swapped into an open bag's slot closes its window and tradeskill window") {
    ImGuiScope imgui;
    MockConfig config = MockConfig::standard();
    config.characters[0].inventory.push_back(bag(1001, "Bag A", 23, "0000000000000011"));
    config.characters[0].inventory.push_back(bag(1002, "Bag B", 24, "0000000000000012"));
    config.characters[0].inventory.push_back(bag(1003, "Sewing Kit", 25, "0000000000000013", 16));
    config.characters[0].inventory.push_back(bag(1004, "Bag D", 26, "0000000000000014"));
    Rig rig(std::move(config));
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    clear_cursor_coin(conn);
    REQUIRE(conn.cursor_coins() == std::array<std::uint32_t, 4>{});
    Lua lua(conn);

    CHECK(lua("return hs.ClickSlot(23, nil, 'right')") == "true");
    REQUIRE(lua("return (hs.BagInfo('Pack1'))") == "Bag A");

    // Bag B onto the cursor, then down on Bag A's slot: A goes to the cursor, B stands in the slot. A's window
    // closes rather than show B.
    conn.click_slot(net::ItemSlot::possessions(24), false, false);
    REQUIRE(conn.inventory().cursor());
    conn.click_slot(net::ItemSlot::possessions(23), false, false);
    REQUIRE(conn.inventory().cursor());
    REQUIRE(conn.inventory().cursor()->name == "Bag A");
    CHECK(lua("return hs.WindowShown('Pack1')") == "false");

    // Opened again, it is B's window.
    CHECK(lua("return hs.ClickSlot(23, nil, 'right')") == "true");
    CHECK(lua("return (hs.BagInfo('Pack1'))") == "Bag B");

    // A tradeskill window showing the sewing kit closes when another bag takes its slot.
    conn.click_slot(net::ItemSlot::possessions(24), false, false); // Bag A down in the empty slot 24
    REQUIRE_FALSE(conn.inventory().cursor());
    conn.open_tradeskill_bag(net::ItemSlot::possessions(25));
    REQUIRE(conn.tradeskill().open);
    lua("return hs.WindowShown('Pack1')"); // (a frame: the windows are checked)
    CHECK(conn.tradeskill().open);         // still the kit
    conn.click_slot(net::ItemSlot::possessions(26), false, false); // Bag D onto the cursor
    conn.click_slot(net::ItemSlot::possessions(25), false, false); // and swapped for the kit
    REQUIRE(conn.inventory().cursor());
    REQUIRE(conn.inventory().cursor()->name == "Sewing Kit");
    lua("return hs.WindowShown('Pack1')");
    CHECK_FALSE(conn.tradeskill().open);
}

TEST_CASE("item moves while casting: nothing leaves a slot but the cursor during a cast that is not a song") {
    std::uint8_t player_class = 2;
    bool song = false;
    SUBCASE("a cleric's spell") {}
    SUBCASE("a bard's song") {
        player_class = 8;
        song = true;
    }
    constexpr std::uint32_t kSpell = 6810;
    MockConfig config = MockConfig::standard();
    config.characters[0].class_ = player_class;
    config.characters[0].inventory.push_back(item(13005, "Potion", 25, "0000000000000020"));
    Rig rig(std::move(config));
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    clear_cursor_coin(conn);
    REQUIRE(conn.cursor_coins() == std::array<std::uint32_t, 4>{});
    // A spell bards sing at level 10 (class 8's level column, 111), none else.
    auto table = std::make_shared<game::SpellTable>();
    REQUIRE(table->parse(spell_line({{0, std::to_string(kSpell)}, {1, "Test Verse"}, {111, "10"}})) == 1);
    conn.set_spell_table_for_test(table);
    const net::ItemSlot potion_slot = net::ItemSlot::possessions(25);
    const net::ItemSlot empty_slot = net::ItemSlot::possessions(26);

    A::spells(conn).casting.spell = kSpell;
    rig.server.zone_log.clear();
    conn.click_slot(potion_slot, false, false);
    rig.run_for(std::chrono::milliseconds(50));
    if (!song) {
        // EQEmu's Handle_OP_MoveItem would kick: the pickup does nothing, and nothing goes out.
        CHECK_FALSE(conn.inventory().cursor());
        CHECK(conn.inventory().at(potion_slot));
        CHECK(moves(rig) == 0);
        // Not casting: it is picked up.
        A::spells(conn).casting.spell = game::kNoSpell;
        conn.click_slot(potion_slot, false, false);
        REQUIRE(rig.until([&] { return moves(rig) == 1; }));
        REQUIRE(conn.inventory().cursor());
        A::spells(conn).casting.spell = kSpell;
    } else {
        // A bard's song does not count.
        REQUIRE(rig.until([&] { return moves(rig) == 1; }));
        REQUIRE(conn.inventory().cursor());
    }
    // From the cursor, a cast or not: it goes down.
    conn.click_slot(empty_slot, false, false);
    REQUIRE(rig.until([&] { return moves(rig) == 2; }));
    CHECK_FALSE(conn.inventory().cursor());
    CHECK(conn.inventory().at(empty_slot));
}

TEST_CASE("item moves while casting: with cast_put_down off, every slot click does nothing, as in RoF2") {
    std::uint8_t player_class = 2;
    bool song = false;
    SUBCASE("a cleric's spell") {}
    SUBCASE("a bard's song") {
        player_class = 8;
        song = true;
    }
    constexpr std::uint32_t kSpell = 6810;
    MockConfig config = MockConfig::standard();
    config.characters[0].class_ = player_class;
    config.characters[0].inventory.push_back(item(13005, "Potion", 25, "0000000000000020"));
    Rig rig(std::move(config));
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    clear_cursor_coin(conn);
    conn.set_cast_put_down(false);
    auto table = std::make_shared<game::SpellTable>();
    REQUIRE(table->parse(spell_line({{0, std::to_string(kSpell)}, {1, "Test Verse"}, {111, "10"}})) == 1);
    conn.set_spell_table_for_test(table);
    const net::ItemSlot potion_slot = net::ItemSlot::possessions(25);
    const net::ItemSlot empty_slot = net::ItemSlot::possessions(26);

    // Picked up before the cast.
    conn.click_slot(potion_slot, false, false);
    REQUIRE(rig.until([&] { return moves(rig) == 1; }));
    REQUIRE(conn.inventory().cursor());
    A::spells(conn).casting.spell = kSpell;
    while (conn.poll_chat()) {}
    conn.click_slot(empty_slot, false, false);
    rig.run_for(std::chrono::milliseconds(50));
    if (!song) {
        // CInvSlot::HandleLButtonUp @0x695670: the put-down does nothing either, and says nothing.
        CHECK(moves(rig) == 1);
        CHECK(conn.inventory().cursor());
        CHECK_FALSE(conn.inventory().at(empty_slot));
        CHECK_FALSE(conn.poll_chat());
        A::spells(conn).casting.spell = game::kNoSpell;
        conn.click_slot(empty_slot, false, false);
    }
    // A bard's song lets it through (BardCastBard @0x432960); after the cast, it goes down.
    REQUIRE(rig.until([&] { return moves(rig) == 2; }));
    CHECK_FALSE(conn.inventory().cursor());
    CHECK(conn.inventory().at(empty_slot));
}
