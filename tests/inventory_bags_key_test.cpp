// The OPEN_INV_BAGS / CLOSE_INV_BAGS / TOGGLE_INV_BAGS keys (Shift+B toggles by default) and CMD_TOGGLE_BANK_BAGS on
// the Lua bag windows (UiApi::open_all_bags and the rest, app/lua_ui_items.cpp), against the mock server.
#include <doctest/doctest.h>

#include <string>
#include <utility>
#include <vector>

#include <imgui.h>
#include <lua.hpp>

#include "app/lua_ui.h"
#include "app/lua_ui_windows.h"
#include "mock_server/harness.h"
#include "net/item_packets.h"

using namespace hailstone;
using namespace hailstone::test;

namespace {

net::Item item(std::uint32_t id, const char* name, std::int16_t slot, bool bag, std::int16_t type = net::kInvPossessions) {
    net::Item it;
    it.id = id;
    it.name = name;
    it.slot = {type, slot, -1, -1, 0, 0};
    if (bag) {
        it.item_class = 1;
        it.bag_slots = 8;
    }
    return it;
}

// The Individual Sounds volume each Wave cue plays at (Bags or Bank bags), by the bag's slot.
std::vector<std::pair<std::int32_t, net::SoundCue::Context>> wave_cues_with_context(net::GameConnection& c) {
    std::vector<std::pair<std::int32_t, net::SoundCue::Context>> out;
    for (const net::SoundCue& cue : c.take_sound_cues())
        if (cue.kind == net::SoundCue::Kind::Wave) out.emplace_back(static_cast<std::int32_t>(cue.spell), cue.context);
    return out;
}

} // namespace

TEST_CASE("inventory bags keys: every bag in the general slots opens, closes and toggles") {
    ImGuiContext* ctx = ImGui::CreateContext(); // the hs API reads the keyboard's modifiers
    MockConfig config = MockConfig::standard();
    config.characters[0].inventory.push_back(item(1003, "Backpack", 23, true));
    config.characters[0].inventory.push_back(item(13005, "Iron Ration", 24, false));
    config.characters[0].inventory.push_back(item(1004, "Large Sack", 27, true));
    Rig rig(std::move(config));
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());

    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    app::UiApi api(host);
    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    lua_newtable(L);
    api.register_functions(L);
    lua_setglobal(L, "hs");
    // The titles of the bag windows of general slots 23 and 27, Pack1 and Pack5 ("" for a closed one).
    auto open = [&] {
        std::string out;
        for (const char* window : {"Pack1", "Pack5"}) {
            std::string chunk = std::string("return (hs.BagInfo('") + window + "'))";
            REQUIRE(luaL_dostring(L, chunk.c_str()) == LUA_OK);
            const char* name = lua_tostring(L, -1);
            out += std::string(name ? name : "") + "|";
            lua_settop(L, 0);
        }
        return out;
    };
    REQUIRE(open() == "||");

    api.toggle_all_bags(); // the first press opens (CInvSlotMgr's constructor sets +0x2010)
    CHECK(open() == "Backpack|Large Sack|");
    api.toggle_all_bags();
    CHECK(open() == "||");

    // One bag opened by hand: the toggle opens the other beside it, and the next press closes both.
    api.right_click_item(net::ItemSlot::possessions(27));
    CHECK(open() == "|Large Sack|");
    api.toggle_all_bags();
    CHECK(open() == "Backpack|Large Sack|");
    api.toggle_all_bags();
    CHECK(open() == "||");

    // Open and close act whatever the toggle's state; opening twice opens nothing more.
    api.open_all_bags();
    api.open_all_bags();
    CHECK(open() == "Backpack|Large Sack|");
    api.close_all_bags();
    CHECK(open() == "||");
    api.close_all_bags();
    api.toggle_all_bags(); // after a close the toggle opens
    CHECK(open() == "Backpack|Large Sack|");
    api.close_all_bags();

    lua_close(L);
    ImGui::DestroyContext(ctx);
}

TEST_CASE("bank bags key: the bank's and the shared bank's bags open while the bank shows, and close") {
    ImGuiContext* ctx = ImGui::CreateContext();
    MockConfig config = MockConfig::standard();
    config.characters[0].inventory.push_back(item(1005, "Bank Sack", 2, true, net::kInvBank));
    config.characters[0].inventory.push_back(item(13005, "Iron Ration", 3, false, net::kInvBank));
    config.characters[0].inventory.push_back(item(1006, "Shared Box", 1, true, net::kInvSharedBank));
    config.characters[0].inventory.push_back(item(1007, "Pouch", 25, true));
    Rig rig(std::move(config));
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    REQUIRE(rig.until([&] { return conn.inventory().at({net::kInvSharedBank, 1, -1, -1, 0, 0}) != nullptr; }));

    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    app::UiApi api(host);
    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    lua_newtable(L);
    api.register_functions(L);
    lua_setglobal(L, "hs");
    auto open = [&] {
        std::string out;
        // The windows of bank slot 2, shared bank slot 1 and general slot 25 (BankPack3, SharedBankPack2, Pack3).
        for (const char* window : {"BankPack3", "SharedBankPack2", "Pack3"}) {
            std::string chunk = std::string("return (hs.BagInfo('") + window + "'))";
            REQUIRE(luaL_dostring(L, chunk.c_str()) == LUA_OK);
            const char* name = lua_tostring(L, -1);
            out += std::string(name ? name : "") + "|";
            lua_settop(L, 0);
        }
        return out;
    };
    REQUIRE(open() == "|||");

    // Without the bank window nothing opens (OpenAllBankBags' IsReallyVisible), and the toggle stays on open.
    api.toggle_all_bank_bags();
    CHECK(open() == "|||");
    rig.server.add_spawn(make_spawn("Banker", 60, 1, 1, 5.0f, 5.0f, 3.0f));
    REQUIRE(rig.until([&] { return conn.world().spawns.count(60) == 1; }));
    REQUIRE(conn.activate_bank(60));
    api.toggle_all_bank_bags();
    CHECK(open() == "Bank Sack|Shared Box||");
    // The inventory's bags are not the bank key's: the next press closes the bank's alone.
    api.right_click_item(net::ItemSlot::possessions(25));
    CHECK(open() == "Bank Sack|Shared Box|Pouch|");
    conn.take_sound_cues();
    api.toggle_all_bank_bags();
    CHECK(open() == "||Pouch|");
    // The bank bags' close waves are on the Bank bags volume.
    using X = net::SoundCue::Context;
    using Cue = std::pair<std::int32_t, X>;
    CHECK(wave_cues_with_context(conn) == std::vector<Cue>{{0x91, X::BankBag}, {0x91, X::BankBag}});
    api.toggle_all_bank_bags();
    CHECK(open() == "Bank Sack|Shared Box|Pouch|");
    api.toggle_all_bank_bags();
    api.right_click_item(net::ItemSlot::possessions(25));
    CHECK(open() == "|||");

    // Closing the bank closes every container, carried bags too, and sets both keys back to open
    // (CBankWnd::OnShow @0x627760: CContainerMgr::CloseAllContainers, 0x697e40). Reopening the same banker
    // before the next UI frame must still close the old bags.
    api.toggle_all_bags();
    api.toggle_all_bank_bags();
    CHECK(open() == "Bank Sack|Shared Box|Pouch|");
    // The bank's hide closes every open container, carried bags too, each with its close wave: the three bags are
    // type 0, so the shared container sound. Checked before the next UI frame, as the hide is.
    conn.take_sound_cues();
    conn.close_bank();
    app::prune_bag_windows(conn);
    // Each close wave is on its own bag's volume: the carried Pouch on Bags, the bank's two on Bank bags.
    CHECK(wave_cues_with_context(conn) == std::vector<Cue>{{0x91, X::Bag}, {0x91, X::BankBag}, {0x91, X::BankBag}});
    REQUIRE(conn.activate_bank(60));
    CHECK(open() == "|||");
    api.toggle_all_bank_bags();
    CHECK(open() == "Bank Sack|Shared Box||");
    api.right_click_item(net::ItemSlot::possessions(25));
    CHECK(open() == "Bank Sack|Shared Box|Pouch|");
    conn.close_bank();
    CHECK(open() == "|||");
    api.toggle_all_bags(); // the inventory key opens again: its flag was set
    CHECK(open() == "||Pouch|");

    lua_close(L);
    ImGui::DestroyContext(ctx);
}

TEST_CASE("bag keys: a new UI session or a /loadskin starts with no bag open and the keys set to open") {
    ImGuiContext* ctx = ImGui::CreateContext();
    MockConfig config = MockConfig::standard();
    config.characters[0].inventory.push_back(item(1003, "Backpack", 23, true));
    Rig rig(std::move(config));
    REQUIRE(rig.to_zone());

    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &rig.conn;
    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    const auto first_bag = [&](app::UiApi& api) {
        lua_newtable(L);
        api.register_functions(L);
        lua_setglobal(L, "hs");
        REQUIRE(luaL_dostring(L, "return (hs.BagInfo('Pack1'))") == LUA_OK);
        const char* name = lua_tostring(L, -1);
        std::string out = name ? name : "";
        lua_settop(L, 0);
        return out;
    };
    {
        app::UiApi api(host);
        api.toggle_all_bags(); // opens, and leaves the keys at "close"
        CHECK(first_bag(api) == "Backpack");
    }
    app::UiApi again(host);
    CHECK(first_bag(again).empty());
    again.toggle_all_bags(); // the first press opens again
    CHECK(first_bag(again) == "Backpack");
    // A /loadskin keeps the UiApi and resets its bags the same way.
    again.reset_bags();
    CHECK(first_bag(again).empty());
    again.toggle_all_bags();
    CHECK(first_bag(again) == "Backpack");

    lua_close(L);
    ImGui::DestroyContext(ctx);
}
