// Moving spells within the spell book (GameConnection::spell_book_swap_click): CSpellBookWnd's quick right click
// (Send_OP_SwapSpell @0x75ceb0) and the server's echo (Handle_OP_SwapSpell @0x75d380), against the mock EQEmu.

#include <doctest/doctest.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <imgui.h>
#include <lua.hpp>

#include "app/lua_ui.h"
#include "game/keymap.h"
#include "mock_server/harness.h"
#include "mq_test_world.h"
#include "net/social_packets.h"
#include "net/spell_packets.h"
#include "net/zone_packets.h"
#include "plugin/hooks.h"

using namespace hailstone;
using namespace hailstone::net;
using namespace hailstone::test;

namespace {

std::uint32_t u32_at(const AppPacket& p, std::size_t at) {
    std::uint32_t v = 0;
    std::memcpy(&v, p.data.data() + at, 4);
    return v;
}

const AppPacket& last_swap(const std::vector<AppPacket>& log) {
    for (auto it = log.rbegin(); it != log.rend(); ++it)
        if (from_wire(it->opcode) == Op::SwapSpell) return *it;
    FAIL("no OP_SwapSpell sent");
    return log.back();
}

std::vector<std::string> drain_chat(GameConnection& c) {
    std::vector<std::string> lines;
    while (auto e = c.poll_chat()) lines.push_back(e->text);
    return lines;
}

// spells_us.txt lines: id, name, field 149 (Deletable).
std::shared_ptr<game::SpellTable> two_spells() {
    auto line = [](const char* id, const char* name, const char* deletable) {
        std::vector<std::string> f(237, "0");
        f[0] = id;
        f[1] = name;
        f[149] = deletable;
        std::string s;
        for (std::size_t i = 0; i < f.size(); ++i) s += (i ? "^" : "") + f[i];
        return s;
    };
    auto table = std::make_shared<game::SpellTable>();
    REQUIRE(table->parse(line("200", "Minor Healing", "0") + "\n" + line("201", "Courage", "1")) == 2);
    return table;
}

constexpr std::uint32_t kTestMount = 9000;

void mount_cleric(GameConnection& conn) {
    conn.set_spell_table_for_test(two_spells());
    REQUIRE(conn.profile());
    PlayerProfile pp = *conn.profile();
    pp.class_ = 2;
    conn.set_profile_for_test(pp);
    // The mock profile starts with Minor Healing both scribed and memorized.
    auto& spells = GameConnectionTestAccess::spells(conn);
    spells.book[0] = game::kNoSpell;
    spells.gems[0] = {};
    auto& world = conn.world_for_test();
    REQUIRE(world.player());
    auto& mount = world.spawns[kTestMount];
    mount.id = kTestMount;
    mount.race = 216;
    mount.is_npc = true;
    mount.rider_id = world.player_id;
    world.spawns.at(world.player_id).mount_id = mount.id;
    REQUIRE_FALSE(conn.sitting());
}

} // namespace

TEST_CASE("OP_SwapSpell: {u32 from, u32 to}") {
    AppPacket p = encode(SwapSpell{3, 17});
    CHECK(from_wire(p.opcode) == Op::SwapSpell);
    REQUIRE(p.data.size() == kSwapSpellSize);
    CHECK(u32_at(p, 0) == 3);
    CHECK(u32_at(p, 4) == 17);
    auto d = decode_swap_spell(p);
    REQUIRE(d);
    CHECK(d->from_slot == 3);
    CHECK(d->to_slot == 17);
}

TEST_CASE("spell book: a right click picks a slot up, the next sends OP_SwapSpell, the echo swaps the slots") {
    Rig rig;
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    conn.set_spell_table_for_test(two_spells());
    // Two spells scribed into book slots 0 and 9 (OP_MemorizeSpell, scribing 0).
    conn.receive_zone_packet_for_test(encode(MemorizeSpell{0, 200, kMemScribe, 0}));
    conn.receive_zone_packet_for_test(encode(MemorizeSpell{9, 201, kMemScribe, 0}));
    REQUIRE(conn.spell_state().book[0] == 200);
    REQUIRE(conn.spell_state().book[9] == 201);
    auto swaps = [&] { return MockEqServer::count(rig.server.zone_log, Op::SwapSpell); };

    // Moving (the controlled spawn's SpeedRun above 0) and standing: nothing.
    conn.set_speed_run(1.0f);
    conn.spell_book_swap_click(0);
    CHECK(conn.spell_book_swap_slot() == -1);
    conn.set_sitting(true);
    REQUIRE(conn.sitting());
    drain_chat(conn);

    // The first click picks slot 0 up (12046); the same slot again puts it back, silently.
    conn.spell_book_swap_click(0);
    CHECK(conn.spell_book_swap_slot() == 0);
    auto lines = drain_chat(conn);
    REQUIRE(lines.size() == 1);
    CHECK(lines[0].rfind("[12046]", 0) == 0); // no eqstr_us.txt here: the id
    conn.spell_book_swap_click(0);
    CHECK(conn.spell_book_swap_slot() == -1);
    CHECK(drain_chat(conn).empty());

    // A Deletable spell adds 4027.
    conn.spell_book_swap_click(9);
    CHECK(conn.spell_book_swap_slot() == 9);
    lines = drain_chat(conn);
    REQUIRE(lines.size() == 2);
    CHECK(lines[1].rfind("[4027]", 0) == 0);

    // Another slot sends {picked, slot}; the pick stays until the echo, and the book is unchanged until then.
    conn.spell_book_swap_click(20);
    REQUIRE(rig.until([&] { return swaps() == 1; }));
    const AppPacket sent = last_swap(rig.server.zone_log);
    REQUIRE(sent.data.size() == kSwapSpellSize);
    CHECK(u32_at(sent, 0) == 9);
    CHECK(u32_at(sent, 4) == 20);
    CHECK(conn.spell_book_swap_slot() == 9);
    CHECK(conn.spell_state().book[9] == 201);

    // EQEmu echoes the packet: the slots swap (an empty slot too), 1388, the pick is dropped.
    conn.receive_zone_packet_for_test(sent);
    CHECK(conn.spell_state().book[20] == 201);
    CHECK(conn.spell_state().book[9] == game::kNoSpell);
    CHECK(conn.spell_book_swap_slot() == -1);
    lines = drain_chat(conn);
    REQUIRE(lines.size() == 1);
    CHECK(lines[0].rfind("[1388]", 0) == 0); // Swapping Spell Book Scribe slots.

    // Two spells swap places.
    conn.spell_book_swap_click(20);
    conn.spell_book_swap_click(0);
    REQUIRE(rig.until([&] { return swaps() == 2; }));
    conn.receive_zone_packet_for_test(last_swap(rig.server.zone_log));
    CHECK(conn.spell_state().book[0] == 201);
    CHECK(conn.spell_state().book[20] == 200);

    // An echo with a slot out of the book is ignored (the original breaks into the debugger).
    conn.receive_zone_packet_for_test(encode(SwapSpell{0, 720}));
    CHECK(conn.spell_state().book[0] == 201);
}

TEST_CASE("hs.SpellBookMemorize: with replace_gem_spell off, an empty gem only (StartSpellMemorization, bReplace 0)") {
    Rig rig;
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    conn.set_spell_table_for_test(two_spells());
    REQUIRE(conn.profile());
    PlayerProfile pp = *conn.profile();
    pp.class_ = 2; // a cleric: the book opens
    conn.set_profile_for_test(pp);
    conn.receive_zone_packet_for_test(encode(MemorizeSpell{0, 200, kMemScribe, 0}));
    conn.receive_zone_packet_for_test(encode(MemorizeSpell{1, 201, kMemScribe, 0}));
    // Gem 0 holds Minor Healing (OP_MemorizeSpell, memorize).
    conn.receive_zone_packet_for_test(encode(MemorizeSpell{0, 200, kMemMemorize, 0}));
    REQUIRE(conn.spell_state().gems[0].spell == 200);
    conn.set_sitting(true);
    ImGuiContext* ctx = ImGui::CreateContext();
    {
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.conn = &conn;
        host.get_option = [](std::string_view o) { return o == "replace_gem_spell" ? 0 : 1; };
        app::UiApi api(host);
        lua_State* L = luaL_newstate();
        luaL_openlibs(L);
        lua_newtable(L);
        api.register_functions(L);
        lua_setglobal(L, "hs");
        host.cursor_spell = 1;
        REQUIRE(luaL_dostring(L, "hs.SpellBookMemorize(1, 0)") == LUA_OK); // gem 0 is taken: nothing
        CHECK_FALSE(conn.spell_state().memorizing.has_value());
        CHECK(host.cursor_spell == 1);
        conn.set_sitting(false); // standing: memorize refuses, and the spell stays on the cursor
        REQUIRE(luaL_dostring(L, "hs.SpellBookMemorize(1, 1)") == LUA_OK);
        CHECK_FALSE(conn.spell_state().memorizing.has_value());
        CHECK(host.cursor_spell == 1);
        conn.set_sitting(true);
        REQUIRE(luaL_dostring(L, "hs.SpellBookMemorize(1, 1)") == LUA_OK); // gem 1 is empty
        REQUIRE(conn.spell_state().memorizing.has_value());
        CHECK_FALSE(host.cursor_spell.has_value()); // started: off the cursor
        CHECK(conn.spell_state().memorizing->gem == 1);
        CHECK(conn.spell_state().memorizing->spell == 201);
        lua_close(L);
    }
    ImGui::DestroyContext(ctx);
}

// Hailstone's replace_gem_spell (on by default): a book spell dropped on a gem that holds another spell memorizes
// there as into an empty gem. OP_MemorizeSpell goes out for that gem; EQEmu's Client::MemSpell forgets the old spell
// (OP_MemorizeSpell 2) and memorizes the new (1), and the forget says nothing ("You forget" is for a forget asked
// for). The gem keeps its spell until then. A spell already in a gem is still refused.
TEST_CASE("hs.SpellBookMemorize: with replace_gem_spell on, a spell memorizes over the gem's spell") {
    Rig rig;
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    conn.set_spell_table_for_test(two_spells());
    REQUIRE(conn.profile());
    PlayerProfile pp = *conn.profile();
    pp.class_ = 2; // a cleric: the book opens
    conn.set_profile_for_test(pp);
    conn.receive_zone_packet_for_test(encode(MemorizeSpell{0, 200, kMemScribe, 0}));
    conn.receive_zone_packet_for_test(encode(MemorizeSpell{1, 201, kMemScribe, 0}));
    conn.receive_zone_packet_for_test(encode(MemorizeSpell{0, 200, kMemMemorize, 0})); // gem 0: Minor Healing
    REQUIRE(conn.spell_state().gems[0].spell == 200);
    conn.set_sitting(true);
    ImGuiContext* ctx = ImGui::CreateContext();
    {
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.conn = &conn;
        bool replace = true;
        host.get_option = [&replace](std::string_view o) { return o == "replace_gem_spell" ? (replace ? 1 : 0) : 0; };
        CHECK(host.gem_takes_book_spell(0));
        CHECK(host.gem_takes_book_spell(1));
        CHECK_FALSE(host.gem_takes_book_spell(-1));
        CHECK_FALSE(host.gem_takes_book_spell(game::kSpellGems));
        replace = false;
        CHECK_FALSE(host.gem_takes_book_spell(0));
        CHECK(host.gem_takes_book_spell(1));
        replace = true;
        app::UiApi api(host);
        lua_State* L = luaL_newstate();
        luaL_openlibs(L);
        lua_newtable(L);
        api.register_functions(L);
        lua_setglobal(L, "hs");
        // the gem's own spell again: refused as already memorized
        REQUIRE(luaL_dostring(L, "hs.SpellBookMemorize(0, 0)") == LUA_OK);
        CHECK_FALSE(conn.spell_state().memorizing.has_value());
        REQUIRE(luaL_dostring(L, "hs.SpellBookMemorize(1, 0)") == LUA_OK);
        REQUIRE(conn.spell_state().memorizing.has_value());
        CHECK(conn.spell_state().memorizing->gem == 0);
        CHECK(conn.spell_state().memorizing->spell == 201);
        CHECK(conn.spell_state().gems[0].spell == 200); // kept until the server answers
        // the memorize runs to its end: OP_MemorizeSpell {gem 0, 201, memorize}
        auto mems = [&] { return MockEqServer::count(rig.server.zone_log, Op::MemorizeSpell); };
        const auto before = mems();
        std::vector<std::int64_t> steps;
        const std::int64_t t0 = GameConnection::now_ms();
        for (int i = 1; i <= 400; ++i) steps.push_back(t0 + i * 1000);
        conn.set_game_steps(steps);
        REQUIRE(rig.until([&] { return mems() > before; }));
        conn.set_game_steps(std::nullopt);
        const AppPacket* sent = nullptr;
        for (auto it = rig.server.zone_log.rbegin(); it != rig.server.zone_log.rend(); ++it)
            if (from_wire(it->opcode) == Op::MemorizeSpell) {
                sent = &*it;
                break;
            }
        REQUIRE(sent != nullptr);
        auto d = decode_memorize_spell(*sent);
        REQUIRE(d);
        CHECK(d->slot == 0);
        CHECK(d->spell_id == 201);
        CHECK(d->scribing == kMemMemorize);
        drain_chat(conn);
        // EQEmu's answer: forget gem 0, then memorize 201 into it
        conn.receive_zone_packet_for_test(encode(MemorizeSpell{0, 200, kMemForget, 0}));
        conn.receive_zone_packet_for_test(encode(MemorizeSpell{0, 201, kMemMemorize, 0}));
        CHECK(conn.spell_state().gems[0].spell == 201);
        CHECK_FALSE(conn.spell_state().memorizing.has_value());
        for (const auto& line : drain_chat(conn)) CHECK(line.find("12496") == std::string::npos); // no You forget
        // A spell picked up from the book and clicked onto the full gem (HandleSpellLeftClick) memorizes there too;
        // with the option off it does not.
        host.cursor_spell = 0; // Minor Healing
        replace = false;
        REQUIRE(luaL_dostring(L, "hs.SpellGemClick('CSPW_Spell0', 'left')") == LUA_OK);
        CHECK_FALSE(conn.spell_state().memorizing.has_value());
        replace = true;
        REQUIRE(luaL_dostring(L, "hs.SpellGemClick('CSPW_Spell0', 'left')") == LUA_OK);
        REQUIRE(conn.spell_state().memorizing.has_value());
        CHECK(conn.spell_state().memorizing->gem == 0);
        CHECK(conn.spell_state().memorizing->spell == 200);
        // While a window shows a headless box (step 4c) a gem's left click is its key, sent to the box (CAST1 + gem);
        // a right click or a book spell on the cursor is refused (-1). Neither touches the shown copy.
        std::vector<int> sent_keys;
        host.box_key = [&](int command) {
            sent_keys.push_back(command);
            return true;
        };
        host.cursor_spell.reset();
        const auto gem0 = conn.spell_state().gems[0];
        REQUIRE(luaL_dostring(L, "hs.SpellGemClick('CSPW_Spell2', 'left')") == LUA_OK);
        REQUIRE(luaL_dostring(L, "hs.SpellGemClick('CSPW_Spell0', 'right')") == LUA_OK);
        host.cursor_spell = 0;
        REQUIRE(luaL_dostring(L, "hs.SpellGemClick('CSPW_Spell0', 'left')") == LUA_OK);
        CHECK(sent_keys == std::vector<int>{static_cast<int>(game::KeyCommand::CAST1) + 2, -1, -1});
        CHECK(conn.spell_state().gems[0].spell == gem0.spell);
        CHECK_FALSE(conn.spell_state().casting.casting());
        host.box_key = nullptr;
        lua_close(L);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("spell book: a stopped rider can memorize spells and sets, and scribe scrolls") {
    Rig rig;
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    mount_cleric(conn);

    using Access = GameConnectionTestAccess;
    const auto round_trip = [&](std::uint32_t slot, std::uint32_t spell, std::uint32_t action) {
        const auto count_requests = [&] { return MockEqServer::count(rig.server.zone_log, Op::MemorizeSpell); };
        const int before = count_requests();
        std::vector<std::int64_t> steps;
        const auto start = GameConnection::now_ms();
        for (int i = 1; i <= 32; ++i) steps.push_back(start + i * 1000);
        conn.set_game_steps(steps);
        REQUIRE(rig.until([&] { return count_requests() > before; }));
        conn.set_game_steps(std::nullopt);
        REQUIRE(count_requests() == before + 1);
        const auto& log = rig.server.zone_log;
        auto sent = std::find_if(log.rbegin(), log.rend(), [](const AppPacket& packet) {
            return from_wire(packet.opcode) == Op::MemorizeSpell;
        });
        REQUIRE(sent != log.rend());
        auto request = decode_memorize_spell(*sent);
        REQUIRE(request);
        CHECK(request->slot == slot);
        CHECK(request->spell_id == spell);
        CHECK(request->scribing == action);
        conn.receive_zone_packet_for_test(encode(MemorizeSpell{slot, spell, action, 0}));
    };
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ctx(ImGui::CreateContext(), ImGui::DestroyContext);
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    app::UiApi api(host);
    std::unique_ptr<lua_State, decltype(&lua_close)> lua(luaL_newstate(), lua_close);
    auto* L = lua.get();
    luaL_openlibs(L);
    lua_newtable(L);
    api.register_functions(L);
    lua_setglobal(L, "hs");
    const auto run_lua = [L](const char* code) {
        const int result = luaL_dostring(L, code);
        INFO((result == LUA_OK ? "" : lua_tostring(L, -1)));
        REQUIRE(result == LUA_OK);
    };

    SUBCASE("an individual spell picked up from the book reaches its gem") {
        conn.receive_zone_packet_for_test(encode(MemorizeSpell{0, 200, kMemScribe, 0}));
        REQUIRE(conn.open_spell_book());
        run_lua("local st = hs.SpellBookState(); assert(not st.sitting and st.sittingOrMounted)");
        run_lua("assert(hs.SpellBookClick(0)); hs.SpellBookMemorize(0, 0)");
        REQUIRE(conn.spell_state().memorizing);
        CHECK_FALSE(host.cursor_spell);
        round_trip(0, 200, kMemMemorize);
        CHECK(conn.spell_state().gems[0].spell == 200);
    }
    SUBCASE("a gem menu choice follows the spell through a swap before and during its gauge") {
        conn.receive_zone_packet_for_test(encode(MemorizeSpell{0, 200, kMemScribe, 0}));
        conn.receive_zone_packet_for_test(encode(MemorizeSpell{1, 201, kMemScribe, 0}));
        conn.memorize_from_cursor(200, 0);
        conn.receive_zone_packet_for_test(encode(SwapSpell{0, 1}));
        Access::start_scheduled_memorization(conn);
        REQUIRE(conn.spell_state().memorizing);
        CHECK(conn.spell_state().memorizing->book_slot == 1);
        CHECK(conn.spell_state().memorizing->spell == 200);
        conn.receive_zone_packet_for_test(encode(SwapSpell{1, 9}));
        round_trip(0, 200, kMemMemorize);
        CHECK(conn.spell_state().gems[0].spell == 200);
    }
    SUBCASE("a set rechecks both spells and skips a removed spell or newly occupied gem") {
        conn.receive_zone_packet_for_test(encode(MemorizeSpell{0, 200, kMemScribe, 0}));
        conn.receive_zone_packet_for_test(encode(MemorizeSpell{1, 201, kMemScribe, 0}));
        game::SpellLoadout loadout;
        loadout.spells[0] = 200;
        loadout.spells[1] = 201;
        REQUIRE(conn.memorize_set(loadout.spells));
        SUBCASE("swapped") {
            conn.receive_zone_packet_for_test(encode(SwapSpell{0, 1}));
            Access::start_scheduled_memorization(conn);
            round_trip(0, 200, kMemMemorize);
            conn.receive_zone_packet_for_test(encode(SwapSpell{0, 1}));
        }
        SUBCASE("removed") {
            Access::spells(conn).book[0] = game::kNoSpell;
            Access::start_scheduled_memorization(conn);
            REQUIRE_FALSE(conn.spell_state().memorizing);
        }
        SUBCASE("occupied") {
            Access::spells(conn).gems[0].spell = 201;
            Access::start_scheduled_memorization(conn);
            REQUIRE_FALSE(conn.spell_state().memorizing);
            Access::spells(conn).gems[0] = {};
        }
        Access::start_scheduled_memorization(conn);
        REQUIRE(conn.spell_state().memorizing);
        round_trip(1, 201, kMemMemorize);
        CHECK_FALSE(conn.memorizing_set());
        CHECK_FALSE(conn.spell_book_open());
    }
    SUBCASE("a saved set memorizes each gem and closes the book it opened") {
        conn.receive_zone_packet_for_test(encode(MemorizeSpell{0, 200, kMemScribe, 0}));
        conn.receive_zone_packet_for_test(encode(MemorizeSpell{1, 201, kMemScribe, 0}));
        game::SpellLoadout loadout;
        loadout.spells[0] = 200;
        loadout.spells[1] = 201;
        REQUIRE(conn.spell_loadouts().save_set("Mounted", loadout.spells) == game::SpellLoadouts::SaveResult::Saved);
        run_lua("assert(hs.MemorizeSpellSet(1))");
        REQUIRE(conn.spell_book_open());
        Access::start_scheduled_memorization(conn);
        round_trip(0, 200, kMemMemorize);
        Access::start_scheduled_memorization(conn);
        round_trip(1, 201, kMemMemorize);
        CHECK(MockEqServer::count(rig.server.zone_log, Op::LoadSpellSet) == 1);
        CHECK(conn.spell_state().gems[0].spell == 200);
        CHECK(conn.spell_state().gems[1].spell == 201);
        CHECK_FALSE(conn.spell_book_open());
        CHECK_FALSE(conn.memorizing_set());
    }
    SUBCASE("a scroll can be scribed from the saddle") {
        Item scroll;
        scroll.item_type = kItemTypeScroll;
        scroll.effects[kEffectScroll].effect = 200;
        REQUIRE(Access::inventory(conn).put(ItemSlot::possessions(kSlotCursor), scroll));
        REQUIRE(conn.open_spell_book());
        run_lua("assert(hs.SpellBookClick(0))");
        REQUIRE(conn.spell_state().scribing);
        SUBCASE("the scroll reaches the book after the server replies") {
            round_trip(0, 200, kMemScribe);
            CHECK(conn.spell_state().book[0] == 200);
        }
        SUBCASE("moving closes the book and cancels the pending scribe") {
            drain_chat(conn);
            conn.set_player_motion(conn.world().player()->position, 0.0f, {1.0f, 0.0f, 0.0f}, true);
            CHECK_FALSE(conn.spell_book_open());
            CHECK_FALSE(conn.spell_state().scribing);
            // HideWorker: "Aborting scribing of spell."
            const auto lines = drain_chat(conn);
            REQUIRE(lines.size() == 1);
            CHECK(lines[0].rfind("[12044]", 0) == 0);
            CHECK(MockEqServer::count(rig.server.zone_log, Op::MemorizeSpell) == 0);
        }
    }
    CHECK_FALSE(conn.sitting());
    CHECK(conn.mount_id() == kTestMount);
    CHECK(MockEqServer::count(rig.server.zone_log, Op::SpawnAppearance) == 0);
}

TEST_CASE("spell book: only a queued scribe of the original scroll waits for a reply") {
    plugin::Hooks hooks;
    ManualClock clock;
    auto options = quick_options();
    options.session.clock = clock.source();
    options.hooks = &hooks;
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    auto& c = rig.conn;
    mount_cleric(c);
    for (int i = 0; i < 4; ++i) c.drop_on_doll();
    auto& inventory = GameConnectionTestAccess::inventory(c);
    const auto cursor = ItemSlot::possessions(kSlotCursor);
    auto scroll = make_item(8081, "Scroll", kSlotCursor);
    scroll.equip_slots = 0;
    scroll.item_type = kItemTypeScroll;
    scroll.effects[kEffectScroll].effect = 200;
    REQUIRE(inventory.put(cursor, scroll));
    REQUIRE(c.open_spell_book());
    c.scribe_cursor(0);
    REQUIRE(c.spell_state().scribing);
    clock.hold();
    auto finish_gauge = [&] {
        std::vector<std::int64_t> steps;
        const auto start = GameConnection::now_ms();
        for (int i = 1; i <= 32; ++i) steps.push_back(start + i * 10);
        c.set_game_steps(steps);
        c.update();
        c.set_game_steps(std::nullopt);
        const auto before = MockEqServer::count(rig.server.zone_log, Op::RandomReq);
        c.send_zone_packet(encode_random_request(1, 2));
        REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, Op::RandomReq) > before; }));
        return MockEqServer::count(rig.server.zone_log, Op::MemorizeSpell);
    };
    SUBCASE("put away") {
        REQUIRE(c.auto_inventory());
        CHECK(finish_gauge() == 0);
    }
    SUBCASE("an identical scroll put back is another placement") {
        REQUIRE(inventory.take(cursor));
        REQUIRE(inventory.put(cursor, scroll));
        CHECK(finish_gauge() == 0);
    }
    SUBCASE("canceled send then successful retry") {
        int attempts = 0;
        hooks.on_packet(plugin::Hooks::kClient, plugin::Stream::Zone, plugin::Direction::Out, to_wire(Op::MemorizeSpell),
                        [&](AppPacket&) { return ++attempts == 1 ? plugin::Flow::Drop : plugin::Flow::Continue; });
        CHECK(finish_gauge() == 0);
        CHECK(c.spell_state().pending == 0);
        CHECK_FALSE(c.spell_state().scribing);
        c.scribe_cursor(0);
        REQUIRE(finish_gauge() == 1);
        CHECK(c.spell_state().pending == 1);
        c.receive_zone_packet_for_test(encode(MemorizeSpell{0, 200, kMemScribe, 0}));
        CHECK(c.spell_state().book[0] == 200);
    }
    SUBCASE("a hook moves the scroll before queueing") {
        hooks.on_packet(plugin::Hooks::kClient, plugin::Stream::Zone, plugin::Direction::Out, to_wire(Op::MemorizeSpell),
                        [&](AppPacket&) {
                            inventory.take(cursor);
                            return plugin::Flow::Continue;
                        });
        CHECK(finish_gauge() == 0);
        CHECK_FALSE(inventory.cursor());
    }
    SUBCASE("a missing acknowledgement expires even after closing the book") {
        REQUIRE(finish_gauge() == 1);
        c.close_spell_book();
        c.receive_zone_packet_for_test(encode(ManaChange{100, 100, 0, 1, -1}));
        REQUIRE(c.spell_state().pending == 1);
        clock.advance(29s);
        c.update();
        REQUIRE(c.spell_state().pending == 1);
        clock.advance(1s);
        c.update();
        CHECK(c.spell_state().pending == 0);
        CHECK_FALSE(c.spell_state().scribing);
        CHECK(c.spell_state().book[0] == game::kNoSpell);
        REQUIRE(inventory.take(cursor));
        scroll.effects[kEffectScroll].effect = 201;
        REQUIRE(inventory.put(cursor, scroll));
        REQUIRE(c.open_spell_book());
        c.scribe_cursor(1);
        REQUIRE(finish_gauge() == 2);
        c.receive_zone_packet_for_test(encode(MemorizeSpell{0, 200, kMemScribe, 0}));
        CHECK(c.spell_state().book[0] == 200);
        CHECK(c.spell_state().pending == 1);
        REQUIRE(c.spell_state().scribing);
        CHECK(c.spell_state().scribing->spell == 201);
        c.receive_zone_packet_for_test(encode(MemorizeSpell{1, 201, kMemScribe, 0}));
    }
    SUBCASE("timeout leaves another request pending") {
        REQUIRE(finish_gauge() == 1);
        auto& state = GameConnectionTestAccess::spells(c);
        ++state.pending;
        clock.advance(30s);
        c.update();
        CHECK_FALSE(state.scribing);
        CHECK(state.pending == 1);
        c.receive_zone_packet_for_test(encode(MemorizeSpell{0, 200, kMemScribe, 0}));
        CHECK(state.pending == 1);
        c.receive_zone_packet_for_test(encode(ManaChange{100, 100, 0, 1, -1}));
    }
    CHECK_FALSE(c.spell_state().scribing);
    CHECK(c.spell_state().pending == 0);
}

TEST_CASE("spell book: dismounting cancels a queued spell set") {
    Rig rig;
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    mount_cleric(conn);
    conn.receive_zone_packet_for_test(encode(MemorizeSpell{0, 200, kMemScribe, 0}));

    game::SpellLoadout loadout;
    loadout.spells[0] = 200;
    REQUIRE(conn.memorize_set(loadout.spells));
    REQUIRE(conn.memorizing_set());
    conn.dismount_command();
    CHECK(conn.mount_id() == 0);
    CHECK_FALSE(conn.spell_book_open());
    CHECK_FALSE(conn.memorizing_set());
    REQUIRE(conn.open_spell_book());
    GameConnectionTestAccess::start_scheduled_memorization(conn);
    CHECK_FALSE(conn.spell_state().memorizing);
}

TEST_CASE("spell gems: a favorite opens the same memorize action, and occupied gems still forget") {
    MockConfig config = MockConfig::standard();
    config.characters[0].class_ = 2;
    Rig rig(config);
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    auto table = std::make_shared<game::SpellTable>();
    REQUIRE(table->parse(mq_test::spell_line({{0, "200"}, {1, "Ward"}, {83, "1"}, {98, "5"}, {105, "1"},
                                              {144, "34"}, {156, "42"}, {157, "43"}}) + "\n" +
                         mq_test::spell_line({{0, "201"}, {1, "Burst"}, {98, "8"}, {105, "1"}, {144, "35"},
                                              {156, "42"}, {157, "43"}}) + "\n" +
                         mq_test::spell_line({{0, "202"}, {1, "Unscribed"}})) == 3);
    conn.set_spell_table_for_test(table);
    conn.receive_zone_packet_for_test(encode(MemorizeSpell{0, 200, kMemScribe, 0}));
    conn.receive_zone_packet_for_test(encode(MemorizeSpell{9, 201, kMemScribe, 0}));
    conn.receive_zone_packet_for_test(encode(MemorizeSpell{0, 200, kMemMemorize, 0}));

    const std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> imgui(ImGui::CreateContext(),
                                                                               ImGui::DestroyContext);
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    bool enabled = false;
    std::string stars = "202,201,201,200x,,0,-1,4294967296";
    host.layout_setting = [&](std::string_view key) -> std::string {
        if (key == "spellbar.favorites") return enabled ? "1" : "0";
        return key == "spellbar.stars" ? stars : "";
    };
    app::UiApi api(host);
    const std::unique_ptr<lua_State, decltype(&lua_close)> lua(luaL_newstate(), lua_close);
    auto* L = lua.get();
    luaL_openlibs(L);
    lua_newtable(L);
    api.register_functions(L);
    lua_setglobal(L, "hs");
    REQUIRE(luaL_dostring(L, R"lua(
        local info = hs.UI.spells.GemInfo
        local r = info("CastSpellWnd", "CSPW_Spell0")
        assert(r.spellId == 200 and r.icon == 34 and r.beneficial and not r.area and r.targetColor == 0xde2121)
        assert(info("CastSpellWnd", "CSPW_Spell2", r) == r)
        assert(r.spellId == 0 and r.icon == 0 and not r.beneficial and not r.area and r.targetColor == 0)
    )lua") == LUA_OK);

    const auto open = [&] {
        host.menus.clear();
        REQUIRE(luaL_dostring(L, "assert(hs.UI.spells.GemClick('CSPW_Spell2', 'right'))") == LUA_OK);
        REQUIRE(host.menus.size() == 1);
    };
    open();
    REQUIRE(host.menus[0].rows.size() == 1);
    const auto category = host.menus[0].rows.front().text;
    enabled = true;
    open();
    REQUIRE(host.menus[0].rows.size() == 2);
    CHECK(host.menus[0].rows[0].text == "Favorite spells");
    CHECK(host.menus[0].rows[1].text == category);
    REQUIRE(api.menu_click(0, 1));
    REQUIRE(api.menu_click(1, 0));
    REQUIRE(host.menus.size() == 3);
    REQUIRE(host.menus[2].rows.size() == 2);
    const auto label = host.menus[2].rows[1].text;
    CHECK(label == "01 - Burst");
    REQUIRE(api.menu_click(0, 0));
    REQUIRE(host.menus.size() == 2);
    REQUIRE(host.menus[1].rows.size() == 1);
    CHECK(host.menus[1].rows[0].text == label);
    CHECK(host.menus[1].rows[0].rgb == 0x42de63);
    REQUIRE(api.menu_click(1, 0));
    CHECK(host.menus.empty());
    GameConnectionTestAccess::start_scheduled_memorization(conn);
    REQUIRE(conn.spell_state().memorizing);
    CHECK(conn.spell_state().memorizing->spell == 201);
    CHECK(conn.spell_state().memorizing->gem == 2);
    CHECK(conn.spell_state().memorizing->book_slot == 9);
    const auto check_and_echo = [&](int count, std::uint32_t action) {
        const auto& log = rig.server.zone_log;
        REQUIRE(rig.until([&] { return MockEqServer::count(log, Op::MemorizeSpell) == count; }));
        const auto sent = std::find_if(log.rbegin(), log.rend(), [](const AppPacket& p) {
            return from_wire(p.opcode) == Op::MemorizeSpell;
        });
        REQUIRE(sent != log.rend());
        const auto req = decode_memorize_spell(*sent);
        REQUIRE(req);
        CHECK(req->slot == 2);
        CHECK(req->spell_id == 201);
        CHECK(req->scribing == action);
        conn.receive_zone_packet_for_test(encode(*req));
    };
    std::vector<std::int64_t> steps;
    const auto start = GameConnection::now_ms();
    for (int i = 1; i <= 32; ++i) steps.push_back(start + i * 1000);
    conn.set_game_steps(std::move(steps));
    check_and_echo(1, kMemMemorize);
    conn.set_game_steps(std::nullopt);
    REQUIRE(luaL_dostring(L, R"lua(
        local r = hs.UI.spells.GemInfo("CastSpellWnd", "CSPW_Spell2")
        assert(r.spellId == 201 and r.icon == 35 and not r.beneficial and r.area and r.targetColor == 0x42de63)
        assert(hs.UI.spells.GemClick("CSPW_Spell2", "right"))
    )lua") == LUA_OK);
    CHECK(host.menus.empty());
    check_and_echo(2, kMemForget);
    stars = "202";
    open();
    REQUIRE(host.menus[0].rows.size() == 1);
    CHECK(host.menus[0].rows.front().text == category);

    // Long menus split into bounded ranges. A spell removed while the menu is open cannot be offered.
    std::string lines;
    for (int i = 0; i < 13; ++i) {
        const auto id = std::to_string(300 + i);
        lines += mq_test::spell_line({{0, id}, {1, "Spell " + id}, {105, "1"}}) + "\n";
        stars += "," + id;
    }
    auto many = std::make_shared<game::SpellTable>();
    REQUIRE(many->parse(lines) == 13);
    conn.set_spell_table_for_test(many);
    auto& book = GameConnectionTestAccess::spells(conn).book;
    for (std::size_t i = 0; i < 13; ++i) book[i] = 300 + static_cast<std::uint32_t>(i);
    open();
    REQUIRE(api.menu_click(0, 0));
    REQUIRE(host.menus.size() == 2);
    REQUIRE(host.menus[1].rows.size() == 2);
    book[0] = game::kNoSpell;
    REQUIRE(api.menu_click(1, 0));
    REQUIRE(host.menus.size() == 3);
    REQUIRE(host.menus[2].rows.size() == 6);
    CHECK(host.menus[2].rows.front().text == "01 - Spell 301");
    REQUIRE(api.menu_click(1, 1));
    REQUIRE(host.menus[2].rows.size() == 6);
    CHECK(host.menus[2].rows.back().text == "01 - Spell 312");
}

TEST_CASE("spell book: spell changes remain available through the camp countdown until logout") {
    MockConfig config = MockConfig::standard();
    config.characters[0].class_ = 2;
    Rig rig(config);
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    conn.set_spell_table_for_test(two_spells());
    conn.receive_zone_packet_for_test(encode(MemorizeSpell{0, 200, kMemScribe, 0}));
    conn.receive_zone_packet_for_test(encode(MemorizeSpell{0, 200, kMemMemorize, 0}));
    conn.camp();
    REQUIRE(conn.state() == ConnectionState::Camping);
    REQUIRE(conn.sitting());
    REQUIRE_FALSE(conn.spell_book_open());

    const auto memorize_requests = [&] { return MockEqServer::count(rig.server.zone_log, Op::MemorizeSpell); };
    const auto check_request = [&](std::uint32_t slot, std::uint32_t spell, std::uint32_t action) {
        const auto& log = rig.server.zone_log;
        const auto sent = std::find_if(log.rbegin(), log.rend(), [](const AppPacket& packet) {
            return from_wire(packet.opcode) == Op::MemorizeSpell;
        });
        REQUIRE(sent != log.rend());
        const auto request = decode_memorize_spell(*sent);
        REQUIRE(request);
        CHECK(request->slot == slot);
        CHECK(request->spell_id == spell);
        CHECK(request->scribing == action);
        conn.receive_zone_packet_for_test(encode(MemorizeSpell{slot, spell, action, 0}));
    };
    const auto advance_game_time = [&] {
        const auto now = GameConnection::now_ms();
        std::vector<std::int64_t> steps;
        for (int n = 1; n <= 32; ++n) steps.push_back(now + n * 1000);
        conn.set_game_steps(std::move(steps));
    };

    SUBCASE("the spell gem and book UI can forget and memorize a spell") {
        const std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> imgui(ImGui::CreateContext(),
                                                                                  ImGui::DestroyContext);
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.conn = &conn;
        app::UiApi api(host);
        const std::unique_ptr<lua_State, decltype(&lua_close)> lua(luaL_newstate(), lua_close);
        auto* L = lua.get();
        luaL_openlibs(L);
        lua_newtable(L);
        api.register_functions(L);
        lua_setglobal(L, "hs");

        REQUIRE(luaL_dostring(L, "hs.SpellGemClick('CSPW_Spell0', 'right')") == LUA_OK);
        REQUIRE(rig.until([&] { return memorize_requests() == 1; }));
        check_request(0, 200, kMemForget);
        CHECK(conn.spell_state().gems[0].spell == game::kNoSpell);

        REQUIRE(conn.open_spell_book());
        REQUIRE(luaL_dostring(L, "assert(hs.SpellBookClick(0)); hs.SpellBookMemorize(0, 0)") == LUA_OK);
        REQUIRE(conn.spell_state().memorizing);
        advance_game_time();
        REQUIRE(rig.until([&] { return memorize_requests() == 2; }));
        conn.set_game_steps(std::nullopt);
        check_request(0, 200, kMemMemorize);
        CHECK(conn.spell_state().gems[0].spell == 200);

        conn.close_spell_book();
        CHECK_FALSE(conn.spell_book_open());
    }

    SUBCASE("a scroll scribes and the written spell can be moved within the book") {
        Item scroll;
        scroll.item_type = kItemTypeScroll;
        scroll.effects[kEffectScroll].effect = 201;
        REQUIRE(GameConnectionTestAccess::inventory(conn).put(ItemSlot::possessions(kSlotCursor), scroll));
        REQUIRE(conn.open_spell_book());
        conn.scribe_cursor(1);
        REQUIRE(conn.spell_state().scribing);
        advance_game_time();
        REQUIRE(rig.until([&] { return memorize_requests() == 1; }));
        conn.set_game_steps(std::nullopt);
        check_request(1, 201, kMemScribe);
        CHECK(conn.spell_state().book[1] == 201);
        conn.spell_book_swap_click(1);
        conn.spell_book_swap_click(9);
        REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, Op::SwapSpell) == 1; }));
        const auto request = decode_swap_spell(last_swap(rig.server.zone_log));
        REQUIRE(request);
        CHECK(request->from_slot == 1);
        CHECK(request->to_slot == 9);
    }

    SUBCASE("a spell set queues and completes a gem") {
        conn.receive_zone_packet_for_test(encode(MemorizeSpell{1, 201, kMemScribe, 0}));
        game::SpellLoadout loadout;
        loadout.spells[0] = 200;
        loadout.spells[1] = 201;
        REQUIRE(conn.memorize_set(loadout.spells));
        REQUIRE(conn.memorizing_set());
        GameConnectionTestAccess::start_scheduled_memorization(conn);
        REQUIRE(conn.spell_state().memorizing);
        advance_game_time();
        REQUIRE(rig.until([&] { return memorize_requests() == 1; }));
        conn.set_game_steps(std::nullopt);
        check_request(1, 201, kMemMemorize);
        CHECK(MockEqServer::count(rig.server.zone_log, Op::LoadSpellSet) == 1);
        CHECK(conn.spell_state().gems[1].spell == 201);
        CHECK_FALSE(conn.spell_book_open());
    }

    SUBCASE("a pending memorize from the empty-gem menu stops at logout") {
        conn.receive_zone_packet_for_test(encode(MemorizeSpell{1, 201, kMemScribe, 0}));
        conn.memorize_from_cursor(201, 1);
        REQUIRE(conn.spell_book_open());
        GameConnectionTestAccess::start_scheduled_memorization(conn);
        REQUIRE(conn.spell_state().memorizing);
        advance_game_time();
    }

    CHECK(conn.state() == ConnectionState::Camping);
    CHECK(conn.sitting());
    CHECK(rig.server.logouts == 0);
    const auto before = memorize_requests();
    rig.server.drop_on_logout = false;
    conn.set_fast_camp(true);
    REQUIRE(rig.until([&] { return rig.server.logouts == 1; }));
    REQUIRE(conn.state() == ConnectionState::Camping);
    CHECK_FALSE(conn.open_spell_book());
    conn.forget_gem(0);
    conn.send_zone_packet(encode_random_request(1, 1));
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, Op::RandomReq) == 1; }));
    conn.set_game_steps(std::nullopt);
    CHECK(memorize_requests() == before);
}

TEST_CASE("spell actions: stopping a cast and dropping invisibility leave the camp countdown running") {
    Rig rig;
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    conn.camp();
    REQUIRE(conn.state() == ConnectionState::Camping);

    auto& spells = GameConnectionTestAccess::spells(conn);
    spells.casting.spell = 200;
    spells.casting.eta_ms = GameConnection::now_ms() + 3000;
    conn.send_command("/stopcast");
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, Op::ManaChange) == 1; }));

    const auto player = static_cast<std::uint16_t>(conn.world().player_id);
    conn.receive_zone_packet_for_test(encode(SpawnAppearance{player, 3, 1}));
    REQUIRE(conn.invisible());
    conn.make_me_visible(false);
    CHECK_FALSE(conn.invisible());
    REQUIRE(rig.until([&] {
        return std::any_of(rig.server.zone_log.begin(), rig.server.zone_log.end(), [&](const AppPacket& packet) {
            const auto appearance = decode_spawn_appearance(packet);
            return from_wire(packet.opcode) == Op::SpawnAppearance && appearance &&
                   appearance->spawn_id == player && appearance->type == 3 && appearance->parameter == 0;
        });
    }));
    CHECK(conn.state() == ConnectionState::Camping);
    CHECK(rig.server.logouts == 0);
}

TEST_CASE("spell book: only queued requests block retries") {
    using Access = GameConnectionTestAccess;
    plugin::Hooks hooks;
    auto options = quick_options();
    options.hooks = &hooks;
    Rig rig(MockConfig::standard(), options);
    REQUIRE(rig.to_zone());
    auto& conn = rig.conn;
    mount_cleric(conn);
    conn.receive_zone_packet_for_test(encode(MemorizeSpell{0, 200, kMemScribe, 0}));
    conn.set_game_steps(std::vector<std::int64_t>{});
    int attempts = 0;
    bool remove_spell = false;
    hooks.on_packet(plugin::Hooks::kClient, plugin::Stream::Zone, plugin::Direction::Out, to_wire(Op::MemorizeSpell),
                    [&](AppPacket&) {
                        if (++attempts > 1) return plugin::Flow::Continue;
                        if (!remove_spell) return plugin::Flow::Drop;
                        Access::spells(conn).book[0] = game::kNoSpell;
                        return plugin::Flow::Continue;
                    });
    const auto memorize = [&] {
        conn.memorize_from_cursor(200, 0);
        Access::start_scheduled_memorization(conn);
        REQUIRE(conn.spell_state().memorizing);
        for (int tick = 1; tick <= 32; ++tick) Access::memorize_tick(conn, tick * 1000);
        REQUIRE_FALSE(conn.spell_state().memorizing);
    };
    SUBCASE("a rejected load does not start any gauges") {
        hooks.on_packet(plugin::Hooks::kClient, plugin::Stream::Zone, plugin::Direction::Out, to_wire(Op::LoadSpellSet),
                        [](AppPacket&) { return plugin::Flow::Drop; });
        game::SpellLoadout loadout;
        loadout.spells[0] = 200;
        CHECK_FALSE(conn.memorize_set(loadout.spells));
        Access::start_scheduled_memorization(conn);
        CHECK_FALSE(conn.spell_state().memorizing);
        CHECK_FALSE(conn.memorizing_set());
        CHECK_FALSE(conn.spell_book_open());
        return;
    }
    SUBCASE("forget") {
        conn.receive_zone_packet_for_test(encode(MemorizeSpell{0, 200, kMemMemorize, 0}));
        conn.forget_gem(0);
        CHECK(conn.spell_state().pending == 0);
        CHECK(conn.spell_state().gems[0].spell == 200);
        conn.forget_gem(0);
    }
    SUBCASE("memorize") {
        SUBCASE("hook canceled") {}
        SUBCASE("spell removed in the hook") { remove_spell = true; }
        memorize();
        CHECK(conn.spell_state().pending == 0);
        CHECK(conn.spell_state().memorize_sent_gem == -1);
        CHECK_FALSE(conn.spell_book_open());
        Access::spells(conn).book[0] = 200;
        memorize();
        CHECK(conn.spell_state().memorize_sent_gem == 0);
    }
    CHECK(attempts == 2);
    CHECK(conn.spell_state().pending == 1);
    conn.send_zone_packet(encode_random_request(1, 1));
    REQUIRE(rig.until([&] { return MockEqServer::count(rig.server.zone_log, Op::RandomReq) == 1; }));
    CHECK(MockEqServer::count(rig.server.zone_log, Op::MemorizeSpell) == 1);
}

namespace {

// Three spells in the book (0 = 200, 1 = 201, 9 = 201), a sitting cleric, gem 0 empty.
void book_three_spells(Rig& rig) {
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    conn.set_spell_table_for_test(two_spells());
    REQUIRE(conn.profile());
    PlayerProfile pp = *conn.profile();
    pp.class_ = 2; // a cleric: the book opens
    conn.set_profile_for_test(pp);
    GameConnectionTestAccess::spells(conn).gems[0] = {}; // the mock profile starts with Minor Healing memorized
    conn.receive_zone_packet_for_test(encode(MemorizeSpell{0, 200, kMemScribe, 0}));
    conn.receive_zone_packet_for_test(encode(MemorizeSpell{1, 201, kMemScribe, 0}));
    conn.receive_zone_packet_for_test(encode(MemorizeSpell{9, 201, kMemScribe, 0}));
    REQUIRE(conn.spell_state().book[0] == 200);
    REQUIRE(conn.spell_state().book[1] == 201);
    REQUIRE(conn.spell_state().book[9] == 201);
    conn.set_sitting(true);
    drain_chat(conn);
}

struct BookRig {
    plugin::Hooks hooks;
    ManualClock clock;
    Rig rig;
    BookRig()
        : rig(MockConfig::standard(), [this] {
              auto options = quick_options();
              options.session.clock = clock.source();
              options.hooks = &hooks;
              return options;
          }()) {
        book_three_spells(rig);
        clock.hold();
    }
};

} // namespace

TEST_CASE("spell book: one unanswered swap or delete at a time") {
    using Access = GameConnectionTestAccess;
    const char* const busy = "You cannot delete that spell right now.";
    const auto count = [](Rig& rig, Op op) { return MockEqServer::count(rig.server.zone_log, op); };

    SUBCASE("a swap waits for its own echo") {
        BookRig t;
        auto& conn = t.rig.conn;
        conn.spell_book_swap_click(9);
        conn.spell_book_swap_click(0);
        REQUIRE(t.rig.until([&] { return count(t.rig, Op::SwapSpell) == 1; }));
        drain_chat(conn);
        CHECK_FALSE(conn.delete_spell(9, 201));
        t.rig.step();
        CHECK(count(t.rig, Op::DeleteSpell) == 0);
        auto lines = drain_chat(conn);
        REQUIRE(lines.size() == 1);
        CHECK(lines[0] == busy);
        // An echo of another swap does not free it.
        conn.receive_zone_packet_for_test(encode(SwapSpell{1, 2}));
        drain_chat(conn);
        CHECK_FALSE(conn.delete_spell(9, 201));
        t.rig.step();
        CHECK(count(t.rig, Op::DeleteSpell) == 0);
        CHECK(conn.spell_state().book[9] == 201);
        // Its own echo frees it and swaps the two slots.
        conn.receive_zone_packet_for_test(encode(SwapSpell{9, 0}));
        CHECK(conn.spell_state().book[0] == 201);
        drain_chat(conn);
        CHECK(conn.delete_spell(0, 201));
        REQUIRE(t.rig.until([&] { return count(t.rig, Op::DeleteSpell) == 1; }));
    }

    SUBCASE("a delete blocks a second delete, swaps and memorising that spell") {
        BookRig t;
        auto& conn = t.rig.conn;
        REQUIRE(conn.delete_spell(9, 201));
        REQUIRE(t.rig.until([&] { return count(t.rig, Op::DeleteSpell) == 1; }));
        drain_chat(conn);
        CHECK_FALSE(conn.delete_spell(9, 201));
        t.rig.step();
        CHECK_FALSE(conn.delete_spell(1, 201));
        t.rig.step();
        CHECK(count(t.rig, Op::DeleteSpell) == 1);
        // A swap click picks a slot up but sends nothing while the delete is open.
        conn.spell_book_swap_click(0);
        conn.spell_book_swap_click(20);
        t.rig.step();
        CHECK(count(t.rig, Op::SwapSpell) == 0);
        CHECK(conn.spell_book_swap_slot() == 0);
        // The spell being deleted cannot start memorising; another can.
        CHECK_FALSE(conn.can_start_memming(9));
        CHECK_FALSE(conn.can_start_memming(1));
        CHECK(conn.can_start_memming(0));
        conn.memorize_from_cursor(201, 0);
        CHECK_FALSE(conn.spell_book_open());
    }

    SUBCASE("a delete answer for another slot leaves the request open") {
        BookRig t;
        auto& conn = t.rig.conn;
        REQUIRE(conn.delete_spell(9, 201));
        REQUIRE(t.rig.until([&] { return count(t.rig, Op::DeleteSpell) == 1; }));
        // /unscribe: a success for another slot clears that slot but not the request.
        conn.receive_zone_packet_for_test(encode(DeleteSpell{1, 1}));
        CHECK(conn.spell_state().book[1] == game::kNoSpell);
        drain_chat(conn);
        CHECK_FALSE(conn.delete_spell(9, 201));
        t.rig.step();
        CHECK(count(t.rig, Op::DeleteSpell) == 1);
        // The answer for the request's slot frees it (a failure leaves the slot).
        conn.receive_zone_packet_for_test(encode(DeleteSpell{9, 0}));
        CHECK(conn.spell_state().book[9] == 201);
        drain_chat(conn);
        CHECK(conn.delete_spell(9, 201));
        REQUIRE(t.rig.until([&] { return count(t.rig, Op::DeleteSpell) == 2; }));
    }

    SUBCASE("a successful delete answer for the request's slot frees it") {
        BookRig t;
        auto& conn = t.rig.conn;
        REQUIRE(conn.delete_spell(9, 201));
        REQUIRE(t.rig.until([&] { return count(t.rig, Op::DeleteSpell) == 1; }));
        conn.receive_zone_packet_for_test(encode(DeleteSpell{9, 1}));
        CHECK(conn.spell_state().book[9] == game::kNoSpell);
        drain_chat(conn);
        CHECK(conn.delete_spell(1, 201));
        REQUIRE(t.rig.until([&] { return count(t.rig, Op::DeleteSpell) == 2; }));
    }

    SUBCASE("a second swap is not sent while a swap is open") {
        BookRig t;
        auto& conn = t.rig.conn;
        conn.spell_book_swap_click(9);
        conn.spell_book_swap_click(0);
        REQUIRE(t.rig.until([&] { return count(t.rig, Op::SwapSpell) == 1; }));
        // The pick is still 9; another slot would normally send a second swap.
        conn.spell_book_swap_click(1);
        t.rig.step();
        CHECK(count(t.rig, Op::SwapSpell) == 1);
        CHECK(conn.spell_book_swap_slot() == 9);
    }

    SUBCASE("an unanswered delete lapses after 30 seconds") {
        BookRig t;
        auto& conn = t.rig.conn;
        REQUIRE(conn.delete_spell(9, 201));
        REQUIRE(t.rig.until([&] { return count(t.rig, Op::DeleteSpell) == 1; }));
        t.clock.advance(29999ms);
        drain_chat(conn);
        CHECK_FALSE(conn.delete_spell(9, 201));
        t.rig.step();
        CHECK(count(t.rig, Op::DeleteSpell) == 1);
        t.clock.advance(1ms);
        CHECK(conn.delete_spell(9, 201));
        REQUIRE(t.rig.until([&] { return count(t.rig, Op::DeleteSpell) == 2; }));
    }

    SUBCASE("an unanswered swap lapses after 30 seconds") {
        BookRig t;
        auto& conn = t.rig.conn;
        conn.spell_book_swap_click(9);
        conn.spell_book_swap_click(0);
        REQUIRE(t.rig.until([&] { return count(t.rig, Op::SwapSpell) == 1; }));
        t.clock.advance(29999ms);
        conn.spell_book_swap_click(1);
        t.rig.step();
        CHECK(count(t.rig, Op::SwapSpell) == 1);
        t.clock.advance(1ms);
        conn.spell_book_swap_click(1);
        REQUIRE(t.rig.until([&] { return count(t.rig, Op::SwapSpell) == 2; }));
    }

    SUBCASE("a swap from an empty slot is not tracked") {
        BookRig t;
        auto& conn = t.rig.conn;
        conn.spell_book_swap_click(20);
        conn.spell_book_swap_click(9);
        REQUIRE(t.rig.until([&] { return count(t.rig, Op::SwapSpell) == 1; }));
        const AppPacket& sent = last_swap(t.rig.server.zone_log);
        CHECK(u32_at(sent, 0) == 20);
        CHECK(u32_at(sent, 4) == 9);
        drain_chat(conn);
        CHECK(conn.delete_spell(9, 201));
        REQUIRE(t.rig.until([&] { return count(t.rig, Op::DeleteSpell) == 1; }));
    }

    SUBCASE("a delete the hook dropped is not tracked") {
        BookRig t;
        auto& conn = t.rig.conn;
        int attempts = 0;
        t.hooks.on_packet(plugin::Hooks::kClient, plugin::Stream::Zone, plugin::Direction::Out, to_wire(Op::DeleteSpell),
                          [&](AppPacket&) { return ++attempts == 1 ? plugin::Flow::Drop : plugin::Flow::Continue; });
        drain_chat(conn);
        CHECK_FALSE(conn.delete_spell(9, 201));
        t.rig.step();
        CHECK(count(t.rig, Op::DeleteSpell) == 0);
        CHECK(conn.delete_spell(9, 201));
        REQUIRE(t.rig.until([&] { return count(t.rig, Op::DeleteSpell) == 1; }));
    }

    SUBCASE("a swap the hook dropped is not tracked") {
        BookRig t;
        auto& conn = t.rig.conn;
        t.hooks.on_packet(plugin::Hooks::kClient, plugin::Stream::Zone, plugin::Direction::Out, to_wire(Op::SwapSpell),
                          [](AppPacket&) { return plugin::Flow::Drop; });
        conn.spell_book_swap_click(9);
        conn.spell_book_swap_click(0);
        t.rig.step();
        CHECK(count(t.rig, Op::SwapSpell) == 0);
        drain_chat(conn);
        CHECK(conn.delete_spell(9, 201));
        REQUIRE(t.rig.until([&] { return count(t.rig, Op::DeleteSpell) == 1; }));
    }

    SUBCASE("a zone change drops an open delete") {
        BookRig t;
        auto& conn = t.rig.conn;
        REQUIRE(conn.delete_spell(9, 201));
        REQUIRE(t.rig.until([&] { return count(t.rig, Op::DeleteSpell) == 1; }));
        const int entries = t.rig.server.zone_entries;
        t.rig.server.request_zone_change(1, 20.0f, 10.0f, 3.0f);
        REQUIRE(t.rig.until([&] {
            return t.rig.server.zone_entries == entries + 1 && conn.state() == ConnectionState::InZone;
        }));
        REQUIRE(t.rig.until([&] { return conn.player_status().max_hp != 0; }));
        // The mock's zone-in sends its own book (Minor Healing only); put the deletable spell back for the check.
        Access::spells(conn).book[9] = 201;
        conn.set_sitting(true);
        drain_chat(conn);
        CHECK(conn.delete_spell(9, 201));
        REQUIRE(t.rig.until([&] { return count(t.rig, Op::DeleteSpell) == 2; }));
    }
}

TEST_CASE("spell book: delete_spell sends OP_DeleteSpell and follows the server's answer") {
    Rig rig;
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    conn.set_spell_table_for_test(two_spells());
    // Two spells scribed into book slots 0 and 9 (OP_MemorizeSpell, scribing 0).
    conn.receive_zone_packet_for_test(encode(MemorizeSpell{0, 200, kMemScribe, 0}));
    conn.receive_zone_packet_for_test(encode(MemorizeSpell{9, 201, kMemScribe, 0}));
    REQUIRE(conn.spell_state().book[0] == 200);
    REQUIRE(conn.spell_state().book[9] == 201);
    conn.set_sitting(true);
    drain_chat(conn);
    using Access = GameConnectionTestAccess;
    const auto deletes = [&] { return MockEqServer::count(rig.server.zone_log, Op::DeleteSpell); };
    const auto last_delete = [&]() -> std::optional<DeleteSpell> {
        for (auto it = rig.server.zone_log.rbegin(); it != rig.server.zone_log.rend(); ++it)
            if (from_wire(it->opcode) == Op::DeleteSpell) return decode_delete_spell(*it);
        return std::nullopt;
    };
    const auto refused = [&](int slot, std::uint32_t id, const char* line) {
        const int before = deletes();
        drain_chat(conn);
        CHECK_FALSE(conn.delete_spell(slot, id));
        rig.step();
        CHECK(deletes() == before);
        const auto lines = drain_chat(conn);
        REQUIRE(lines.size() == 1);
        CHECK(lines[0] == line);
    };
    const auto silent_refusal = [&](int slot, std::uint32_t id) {
        const int before = deletes();
        drain_chat(conn);
        CHECK_FALSE(conn.delete_spell(slot, id));
        rig.step();
        CHECK(deletes() == before);
        CHECK(drain_chat(conn).empty());
    };

    SUBCASE("sitting, slot 9 with spell 201 sends {9, 0}; the book and the pick wait for the answer") {
        conn.spell_book_swap_click(9);
        REQUIRE(conn.spell_book_swap_slot() == 9);
        drain_chat(conn);
        const int before = deletes();
        CHECK(conn.delete_spell(9, 201));
        REQUIRE(rig.until([&] { return deletes() == before + 1; }));
        const auto d = last_delete();
        REQUIRE(d);
        CHECK(d->book_slot == 9);
        CHECK(d->success == 0);
        CHECK(conn.spell_state().book[9] == 201);
        CHECK(conn.spell_book_swap_slot() == 9);
        CHECK(drain_chat(conn).empty());
    }
    SUBCASE("the successful answer clears the slot, says 4028 and drops the pick") {
        conn.spell_book_swap_click(9);
        drain_chat(conn);
        REQUIRE(conn.delete_spell(9, 201));
        conn.receive_zone_packet_for_test(encode(DeleteSpell{9, 1}));
        CHECK(conn.spell_state().book[9] == game::kNoSpell);
        CHECK(conn.spell_state().book[0] == 200);
        CHECK(conn.spell_book_swap_slot() == -1);
        const auto lines = drain_chat(conn);
        REQUIRE(lines.size() == 1);
        CHECK(lines[0].rfind("[4028]", 0) == 0);
    }
    SUBCASE("a failed answer says 4029 and changes neither the slot nor the pick") {
        conn.spell_book_swap_click(9);
        drain_chat(conn);
        REQUIRE(conn.delete_spell(9, 201));
        conn.receive_zone_packet_for_test(encode(DeleteSpell{9, 0}));
        CHECK(conn.spell_state().book[9] == 201);
        CHECK(conn.spell_book_swap_slot() == 9);
        auto lines = drain_chat(conn);
        REQUIRE(lines.size() == 1);
        CHECK(lines[0].rfind("[4029]", 0) == 0);
        // A success answer for a slot outside the book is refused the same way.
        conn.receive_zone_packet_for_test(encode(DeleteSpell{720, 1}));
        CHECK(conn.spell_state().book[9] == 201);
        CHECK(conn.spell_book_swap_slot() == 9);
        lines = drain_chat(conn);
        REQUIRE(lines.size() == 1);
        CHECK(lines[0].rfind("[4029]", 0) == 0);
    }
    SUBCASE("the last book slot 719 is in range") {
        Access::spells(conn).book[719] = 201;
        const int before = deletes();
        CHECK(conn.delete_spell(719, 201));
        REQUIRE(rig.until([&] { return deletes() == before + 1; }));
        const auto d = last_delete();
        REQUIRE(d);
        CHECK(d->book_slot == 719);
        CHECK(d->success == 0);
    }
    SUBCASE("refusals send nothing and say why") {
        const char* const wrong = "That spell is no longer in that book slot. Nothing was deleted.";
        const char* const undeletable = "That spell cannot be deleted.";
        const char* const busy = "You cannot delete that spell right now.";
        refused(9, 200, wrong); // a different spell than the slot holds
        refused(5, 201, wrong); // empty slot
        silent_refusal(-1, 201);
        silent_refusal(720, 201);
        refused(0, 200, undeletable);
        // Standing, moving (SpeedRun 1): refused; standing still: allowed.
        conn.set_sitting(false);
        conn.set_speed_run(1.0f);
        refused(9, 201, busy);
        conn.set_speed_run(0.0f);
        const int before = deletes();
        CHECK(conn.delete_spell(9, 201));
        REQUIRE(rig.until([&] { return deletes() == before + 1; }));
        conn.receive_zone_packet_for_test(encode(DeleteSpell{9, 0}));
        drain_chat(conn);
        conn.set_sitting(true);
        // A scribe under way.
        Access::spells(conn).scribing = game::Scribing{};
        refused(9, 201, busy);
        Access::spells(conn).scribing.reset();
        // That spell being memorized; memorizing another spell does not block it.
        auto& spells = Access::spells(conn);
        spells.memorizing = game::Memorizing{};
        spells.memorizing->spell = 201;
        refused(9, 201, busy);
        spells.memorizing->spell = 200;
        const int before_mem = deletes();
        CHECK(conn.delete_spell(9, 201));
        REQUIRE(rig.until([&] { return deletes() == before_mem + 1; }));
        conn.receive_zone_packet_for_test(encode(DeleteSpell{9, 0}));
        drain_chat(conn);
        spells.memorizing.reset();
        // A queued memorization from the cursor (set_mem_.mode 1) under way.
        REQUIRE(conn.profile());
        PlayerProfile pp = *conn.profile();
        pp.class_ = 2; // a cleric, so the book can open
        conn.set_profile_for_test(pp);
        conn.memorize_from_cursor(201, 0);
        REQUIRE(conn.spell_book_open());
        refused(9, 201, busy);
    }
}

TEST_CASE("hs.SpellBookDelete: true when sent, lets go of that slot's cursor spell, false in a shown box") {
    plugin::Hooks hooks;
    auto options = quick_options();
    options.hooks = &hooks;
    Rig rig(MockConfig::standard(), options);
    auto& conn = rig.conn;
    REQUIRE(rig.to_zone());
    conn.set_spell_table_for_test(two_spells());
    conn.receive_zone_packet_for_test(encode(MemorizeSpell{0, 200, kMemScribe, 0}));
    conn.receive_zone_packet_for_test(encode(MemorizeSpell{9, 201, kMemScribe, 0}));
    REQUIRE(conn.spell_state().book[9] == 201);
    conn.set_sitting(true);
    const auto deletes = [&] { return MockEqServer::count(rig.server.zone_log, Op::DeleteSpell); };

    ImGuiContext* ctx = ImGui::CreateContext();
    {
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.conn = &conn;
        app::UiApi api(host);
        lua_State* L = luaL_newstate();
        luaL_openlibs(L);
        lua_newtable(L);
        api.register_functions(L);
        lua_setglobal(L, "hs");
        // hs.SpellBook() reports whether each spell may be deleted.
        REQUIRE(luaL_dostring(L, R"lua(
            local seen = {}
            for _, e in ipairs(hs.SpellBook()) do seen[e.id] = e.deletable end
            assert(seen[200] == false and seen[201] == true)
        )lua") == LUA_OK);
        // A spell on the cursor from another slot stays held.
        host.cursor_spell = 5;
        REQUIRE(luaL_dostring(L, "assert(hs.SpellBookDelete(9, 201))") == LUA_OK);
        CHECK(host.cursor_spell == 5);
        REQUIRE(rig.until([&] { return deletes() == 1; }));
        conn.receive_zone_packet_for_test(encode(DeleteSpell{9, 0}));
        // The same slot's spell on the cursor is let go.
        host.cursor_spell = 9;
        REQUIRE(luaL_dostring(L, "assert(hs.SpellBookDelete(9, 201))") == LUA_OK);
        CHECK_FALSE(host.cursor_spell.has_value());
        REQUIRE(rig.until([&] { return deletes() == 2; }));
        conn.receive_zone_packet_for_test(encode(DeleteSpell{9, 0}));
        // A shown box's character only has the copy: nothing is sent and the cursor is kept.
        host.box_call = [](const app::UiCall&) { return true; };
        host.cursor_spell = 9;
        REQUIRE(luaL_dostring(L, "assert(not hs.SpellBookDelete(9, 201))") == LUA_OK);
        rig.step();
        CHECK(deletes() == 2);
        CHECK(host.cursor_spell == 9);
        // A request the hook dropped sends nothing and keeps the cursor's spell.
        host.box_call = {};
        hooks.on_packet(plugin::Hooks::kClient, plugin::Stream::Zone, plugin::Direction::Out, to_wire(Op::DeleteSpell),
                        [](AppPacket&) { return plugin::Flow::Drop; });
        REQUIRE(luaL_dostring(L, "assert(not hs.SpellBookDelete(9, 201))") == LUA_OK);
        rig.step();
        CHECK(deletes() == 2);
        CHECK(host.cursor_spell == 9);
        lua_close(L);
    }
    ImGui::DestroyContext(ctx);
}
