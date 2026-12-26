// The one-call slot reads the packs draw hot bars, spell gems and buff trays with (app/lua_ui.cpp): hs.HotButtonInfo,
// hs.GemInfo and hs.BuffSlot's overlays give what hs.HotButton / HotButtonFace / HotButtonState, hs.ChildShown /
// ChildTooltip / ChildArt / GemTint / GemOverlay and hs.BuffOverlay give, and a record passed in is refilled.
#include <doctest/doctest.h>

#include <fstream>

#include <algorithm>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>
#include <lua.hpp>

#include "lua_ui_api_mock.h"
#include "mq_test_world.h"

#include "app/actions_ui.h"
#include "app/gamepad.h"
#include "app/lua_ui.h"
#include "app/lua_ui_windows.h"
#include "core/config.h"
#include "core/game_dir.h"
#include "core/sha256.h"
#include "game/counter_spas.h"
#include "game/hotbuttons.h"
#include "game/lua_social.h"
#include "game/mechanics/character.h"
#include "game/mechanics/tables.h"
#include "game/pet_buttons.h"
#include "game/spells.h"
#include "net/game_connection.h"
#include "net/pet_packets.h"
#include "net/spell_packets.h"
#include "platform/window.h"
#include "scratch_dir.h"
#include "ui/dev_screens.h"
#include "ui/lua/lua_host.h"

using namespace hailstone;

namespace {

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

// spells_us.txt lines: id, name and the fields given (the rest 0).
std::shared_ptr<game::SpellTable> spells() {
    auto line = [](const char* id, const char* name, std::vector<std::pair<int, const char*>> set) {
        std::vector<std::string> f(237, "0");
        f[0] = id;
        f[1] = name;
        for (const auto& [k, v] : set) f[static_cast<std::size_t>(k)] = v;
        std::string out;
        for (std::size_t i = 0; i < f.size(); ++i) out += (i ? "^" : "") + f[i];
        return out;
    };
    auto table = std::make_shared<game::SpellTable>();
    // 300: permanent (duration formula 50), a poison counter of 5 (SPA 36) and 3 hits (the limit overlay)
    REQUIRE(table->parse(line("200", "Minor Healing", {}) + "\n" +
                         line("201", "Courage", {{9, "50"}, {15, "120000"}, {98, "5"}, {231, "5"}}) + "\n" +
                         line("300", "Venom", {{16, "50"}, {20, "5"}, {86, "36"}, {175, "1"}, {176, "3"}})) == 3);
    return table;
}

// Lua: each new call against the old ones, field by field; "ok" or the first difference.
constexpr const char* kCompare = R"(
local function eqv(a, b, what) if a ~= b then error(what .. ': ' .. tostring(a) .. ' ~= ' .. tostring(b), 0) end end
function checkHot(w, id, rec)
  local info = hs.HotButtonInfo(w, id, rec, 10, 50)
  if rec then eqv(info, rec, 'record') end
  local k, l, tex, u0, v0, u1, v1 = hs.HotButton(w, id)
  eqv(info.kind, k, 'kind') eqv(info.label, l, 'label') eqv(info.tex, tex, 'tex')
  eqv(info.u0, u0, 'u0') eqv(info.v0, v0, 'v0') eqv(info.u1, u1, 'u1') eqv(info.v1, v1, 'v1')
  local face = hs.HotButtonFace(w, id)
  eqv(info.social, face ~= nil, 'social')
  if face then
    for i = 1, 3 do eqv(info.color[i], face.color[i], 'color') end
    eqv(info.lua, face.lua, 'lua') eqv(info.running, face.running, 'running') eqv(info.enabled, face.enabled, 'enabled')
    eqv(info.faceCooldown, face.cooldown, 'faceCooldown') eqv(info.overlay, face.overlay, 'overlay')
    eqv(info.tooltip, face.tooltip, 'tooltip')
  else
    eqv(info.color, nil, 'color') eqv(info.tooltip, nil, 'tooltip') eqv(info.enabled, nil, 'enabled')
  end
  local st = hs.HotButtonState(w, id, 10, 50)
  eqv(info.state, st ~= nil, 'state')
  if st then
    eqv(info.checked, st.checked, 'checked') eqv(info.left, st.left, 'left') eqv(info.cooldown, st.cooldown, 'cooldown')
    eqv(info.top, st.top, 'top')
    if st.tint then
      for i = 1, 4 do eqv(info.tint[i], st.tint[i], 'tint') end
      eqv(info.iconAlpha, st.tint[4], 'iconAlpha')
    else
      eqv(info.tint, nil, 'tint') eqv(info.iconAlpha, nil, 'iconAlpha')
    end
  else
    eqv(info.checked, nil, 'checked') eqv(info.left, nil, 'left') eqv(info.cooldown, nil, 'cooldown')
    eqv(info.tint, nil, 'tint')
  end
  return 'ok'
end
function checkGem(id, y0, y1, rec)
  local W = 'CastSpellWnd'
  local info = hs.GemInfo(W, id, rec, y0, y1)
  if rec then eqv(info, rec, 'record') end
  eqv(info.shown, hs.ChildShown(W, id), 'shown') eqv(info.tooltip, hs.ChildTooltip(W, id), 'tooltip')
  local tex, u0, v0, u1, v1 = hs.ChildArt(W, id, 'spellicon')
  eqv(info.tex, tex, 'tex') eqv(info.u0, u0, 'u0') eqv(info.v0, v0, 'v0') eqv(info.u1, u1, 'u1') eqv(info.v1, v1, 'v1')
  local r, g, b, a = hs.GemTint(W, id)
  eqv(info.tintR, r, 'tintR') eqv(info.tintG, g, 'tintG') eqv(info.tintB, b, 'tintB') eqv(info.tintA, a, 'tintA')
  local top, cr, cg, cb, ca = hs.GemOverlay(W, id, y0, y1)
  eqv(info.top, top, 'top') eqv(info.overlay ~= nil, top ~= nil, 'overlay')
  eqv(info.coolR, cr, 'coolR') eqv(info.coolG, cg, 'coolG') eqv(info.coolB, cb, 'coolB') eqv(info.coolA, ca, 'coolA')
  if info.overlay then
    local expected = table.pack(hs.GemOverlay(W, id, y0 + 0.75, y1 + 0.25))
    local reused = table.pack(hs.GemOverlay(W, id, y0 + 0.75, y1 + 0.25, info.overlay))
    eqv(reused.n, expected.n, 'reused overlay count')
    for i = 1, expected.n do eqv(reused[i], expected[i], 'reused overlay ' .. i) end
  end
  return 'ok'
end
function checkBuff(w, id)
  local a = table.pack(hs.BuffSlot(w, id, true))
  local b = table.pack(hs.BuffSlot(w, id))
  if b[1] == nil then
    eqv(a.n, 1, 'count') eqv(a[1], nil, 'empty')
    return 'ok'
  end
  eqv(b.n, 5, 'plain count') eqv(a.n, 13, 'count')
  for i = 1, 5 do eqv(a[i], b[i], 'slot ' .. i) end
  local c = table.pack(hs.BuffOverlay(w, id, 'counter'))
  for i = 1, 4 do eqv(a[5 + i], c[i], 'counter ' .. i) end
  local l = table.pack(hs.BuffOverlay(w, id, 'limit'))
  for i = 1, 4 do eqv(a[9 + i], l[i], 'limit ' .. i) end
  return 'ok'
end
)";

} // namespace

TEST_CASE("Lua slot reads: hs.HotButtonInfo, hs.GemInfo and hs.BuffSlot's overlays give what the separate calls do") {
    ImGuiContext* ctx = ImGui::CreateContext();
    {
        hailstone::test::ScratchDir scratch("lua_slot_info");
        GameDir game(scratch.path());
        net::GameConnection conn(game, {});
        conn.set_spell_table_for_test(spells());
        conn.world_for_test().player_id = 7;
        game::HotButtonStore store;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.conn = &conn;
        host.hot_buttons = &store;
        host.set_hot_button = [&](int bar, int button, const game::HotButton& b) { store.current(bar, button) = b; };
        app::UiApi api(host);
        lua_State* L = luaL_newstate();
        luaL_openlibs(L);
        lua_newtable(L);
        api.register_functions(L);
        lua_setglobal(L, "hs");
        REQUIRE(run(L, kCompare) == "nil");
        api.begin_frame(); // the pet window links itself to the connection (its toggle states) on its first frame

        // a gem memorized (gem 1), and the buffs: a permanent one with hits in slot 2, an empty slot before it
        conn.receive_zone_packet_for_test(net::encode(net::MemorizeSpell{1, 201, net::kMemMemorize, 0}));
        REQUIRE(conn.spell_state().gems[1].spell == 201);
        net::BuffPacket bp;
        bp.entity_id = 7;
        bp.buff.effect_type = 2;
        bp.buff.spell_id = 300;
        bp.buff.duration = -2;
        bp.buff.num_hits = 2;
        bp.slot = 2;
        conn.receive_zone_packet_for_test(net::encode(bp));
        REQUIRE(conn.spell_state().buffs[2].spell == 300);

        // bar 1: a social, a pet command (lower case: the pet word is matched without case), the gem's button, an
        // empty one, a menu button
        const std::string pet = conn.strings().format(game::kStrPet, {});
        store.social(0).name = "Hello";
        store.social(0).color = 5;
        store.current(0, 0) = {game::HotButtonType::Social, 0};
        game::HotButton follow{game::HotButtonType::PetCommand, 1};
        for (char ch : pet) follow.label += static_cast<char>(ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch);
        follow.label += " follow";
        store.current(0, 1) = follow;
        store.current(0, 2) = {game::HotButtonType::SpellGem, 1};
        store.current(0, 4) = {game::HotButtonType::MenuButton, 4, -1, -1, "0000000000000000", 0, "Sit"};
        conn.receive_zone_packet_for_test(net::encode(net::PetCommandState{3, 1})); // follow on
        api.begin_frame();
        REQUIRE(run(L, "return hs.HotButtonChecked('HotButtonWnd', 'HB_Button2')") == "true");

        CHECK(run(L, "return (hs.HotButtonInfo('HotButtonWnd', 'HB_Button2').checked)") == "true");
        for (int i = 1; i <= 12; ++i) {
            INFO(i);
            CHECK(run(L, "return checkHot('HotButtonWnd', 'HB_Button" + std::to_string(i) + "')") == "ok");
            CHECK(run(L, "return checkHot('HotButtonWnd5', 'HB_Button" + std::to_string(i) + "')") == "ok");
        }
        CHECK(run(L, "return checkHot('NoSuchWnd', 'HB_Button1')") == "ok");
        CHECK(run(L, "return hs.HotButtonInfo('HotButtonWnd', 'HB_Button1').social") == "true");
        CHECK(run(L, "return hs.HotButtonInfo('HotButtonWnd', 'HB_Button3').iconAlpha ~= nil") == "true");
        constexpr auto range_cue = "return hs.HotButtonInfo('HotButtonWnd', 'HB_Button3').outOfRange";
        auto& world = conn.world_for_test();
        world.target_id = 8;
        world.spawns[world.player_id].position = {0, 0, 0};
        auto& target = world.spawns[world.target_id];
        target.position = {100, 0, 0};
        CHECK(run(L, range_cue) == "false"); // not asked for this frame (hs.HotBarCheckRange): not worked out
        CHECK(run(L, "hs.HotBarCheckRange(true) return hs.HotButtonPageInfo(1, 1, 3).outOfRange") == "true");
        api.begin_frame(); // each frame starts with the check off
        CHECK(run(L, range_cue) == "false");
        REQUIRE(run(L, "hs.HotBarCheckRange(true) return 'ok'") == "ok");
        world.target_id = 0;
        CHECK(run(L, range_cue) == "false"); // a missing target cannot prove the spell is out of range
        world.target_id = 8;
        CHECK(run(L, range_cue) == "true");
        target.position = {50, 0, 100}; // at the horizontal range boundary, as the cast distance is measured
        CHECK(run(L, range_cue) == "false");
        target.position = {1, 0, 0};
        CHECK(run(L, range_cue) == "true"); // inside the spell's minimum
        world.target_id = 0;
        // one record through a social, the gem, an empty button and the social again: each read whole
        CHECK(run(L, "rec = {} return checkHot('HotButtonWnd', 'HB_Button1', rec)") == "ok");
        CHECK(run(L, "return checkHot('HotButtonWnd', 'HB_Button3', rec)") == "ok");
        CHECK(run(L, "return checkHot('HotButtonWnd', 'HB_Button4', rec)") == "ok");
        CHECK(run(L, "return checkHot('HotButtonWnd', 'HB_Button1', rec)") == "ok");
        CHECK(run(L, "return checkHot('HotButtonWnd', 'HB_Button3', rec)") == "ok");

        for (int g = 0; g < game::kSpellGems; ++g) {
            INFO(g);
            CHECK(run(L, "return checkGem('CSPW_Spell" + std::to_string(g) + "', 100, 140)") == "ok");
            CHECK(run(L, "gemrec = gemrec or {} return checkGem('CSPW_Spell" + std::to_string(g) + "', 100, 140, gemrec)") == "ok");
        }
        CHECK(run(L, "return hs.GemInfo('CastSpellWnd', 'CSPW_Spell1').tooltip") == "Courage");
        CHECK(run(L, "return hs.GemInfo('CastSpellWnd', 'CSPW_Spell11').shown") == "false");
        CHECK(run(L, "return hs.GemInfo('CastSpellWnd', 'CSPW_Spell1').top") == "nil"); // no span given

        // The spell bar's refresh after casting supplies the gem's remaining milliseconds, including the
        // server's recast reduction. Reading into the same table after the spell becomes ready clears it.
        conn.receive_zone_packet_for_test(net::encode(net::MemorizeSpell{1, 201, net::kMemSpellBar, 30000}));
        api.begin_frame();
        CHECK(run(L, R"lua(
local rec = hs.GemInfo('CastSpellWnd', 'CSPW_Spell1', gemrec, 100, 140)
return rec == gemrec and rec.overlay ~= nil and rec.left > 60000 and rec.left <= 90000 and rec.duration == 120000
   and rec.spellId == 201 and rec.targetColor == 0xde2121 and not rec.area
)lua") == "true");
        conn.receive_zone_packet_for_test(net::encode(net::MemorizeSpell{1, 201, net::kMemSpellBar, 120000}));
        api.begin_frame();
        CHECK(run(L, R"lua(
local rec = hs.GemInfo('CastSpellWnd', 'CSPW_Spell1', gemrec, 100, 140)
return rec.tooltip == 'Courage' and rec.overlay == nil and rec.left == 0 and rec.duration == 0
)lua") == "true");

        for (int i = 0; i < game::kLongBuffSlots; ++i) {
            INFO(i);
            CHECK(run(L, "return checkBuff('BuffWindow', 'Buff" + std::to_string(i) + "')") == "ok");
        }
        for (const char* w : {"ShortDurationBuffWindow", "TargetWindow", "NoSuchWnd"})
            CHECK(run(L, std::string("return checkBuff('") + w + "', 'Buff0')") == "ok");
        CHECK(run(L, "return checkBuff('PetInfoWindow', 'PetBuff0')") == "ok");
        CHECK(run(L, "return (select(10, hs.BuffSlot('BuffWindow', 'Buff2', true)))") == "2"); // the hits left
        CHECK(run(L, "return (hs.BuffOverlay('BuffWindow', 'Buff2', 'nonsense'))") == "nil");
        // a missing child is a Lua error before anything is made; NaN and huge spans are held
        CHECK(run(L, "return (pcall(hs.HotButtonInfo, 'HotButtonWnd'))") == "false");
        CHECK(run(L, "return (pcall(hs.GemInfo, 'CastSpellWnd'))") == "false");
        CHECK(run(L, "return (pcall(hs.BuffSlot, 'BuffWindow'))") == "false");
        CHECK(run(L, "return (pcall(hs.HotButtonInfo, 'HotButtonWnd', 'HB_Button3', nil, 0/0, 1e300))") == "true");
        CHECK(run(L, "return (pcall(hs.GemInfo, 'CastSpellWnd', 'CSPW_Spell1', nil, -math.huge, 0/0))") == "true");
        lua_close(L);
    }
    ImGui::DestroyContext(ctx);
}

// hs.BuffSlot's fifth argument (the Buff & Song Bar Manager's layouts, a Hailstone extension): the nominal duration
// and the cure type, and each slot's own counters and hits in place of CBuffWindow::PostDraw's sums.
TEST_CASE("Lua slot reads: hs.BuffSlot's presentation details and its reused name") {
    namespace mech = game::mechanics;
    std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
    hailstone::test::ScratchDir scratch("lua_buff_presentation");
    GameDir game(scratch.path());
    net::GameConnection conn(game, {});
    conn.world_for_test().player_id = 7;
    // 400: duration formula 3 (30 x level ticks) capped at 600, a disease counter of 20 (SPA 35), 20 hits; its name
    // is longer than Lua's interned strings, so a new copy of it is an allocation
    const std::string name = "A long protective enchantment for a mountain encampment";
    std::vector<std::string> f(237, "0");
    f[0] = "400";
    f[1] = name;
    f[16] = "3";
    f[17] = "600";
    f[20] = "20";
    f[86] = std::to_string(game::kSpaDiseaseCounter);
    f[176] = "20";
    std::string line;
    for (std::size_t i = 0; i < f.size(); ++i) line += (i ? "^" : "") + f[i];
    auto table = std::make_shared<game::SpellTable>();
    REQUIRE(table->parse(line) == 1);
    conn.set_spell_table_for_test(table);
    conn.set_client_option_for_session(game::ClientOption::ShowBuffCounters, 1);
    conn.set_client_option_for_session(game::ClientOption::ShowBuffLimitUse, 1);
    // two copies of the spell: slot 0's counters known (3 left), slot 1's not (5 in its slot data)
    auto& buffs = net::GameConnectionTestAccess::spells(conn).buffs;
    for (std::size_t i = 0; i < 2; ++i) {
        buffs[i].spell = 400;
        buffs[i].level = 10; // 300 ticks by the formula
        buffs[i].tics = 10;
        buffs[i].received_ms = net::GameConnection::now_ms();
    }
    buffs[0].counters_known = true;
    buffs[0].slot_data[0] = 3;
    buffs[1].slot_data[0] = 5;
    buffs[0].num_hits = 11;
    buffs[1].num_hits = 7;

    mech::GameTables tables;
    mech::CharacterSheet sheet;
    sheet.class_id = 2;
    sheet.level = 50;
    mech::Character character(sheet, tables, [](std::int32_t) -> const game::SpellData* { return nullptr; });
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    host.character = &character;
    app::UiApi api(host);
    lua_State* L = luaL_newstate();
    luaL_openlibs(L);
    lua_newtable(L);
    api.register_functions(L);
    lua_setglobal(L, "hs");
    api.begin_frame();

    // spellId .. fade, counter + rgb, limit + rgb, then nominalMs and counterType (no removal details asked)
    REQUIRE(run(L, R"lua(
function details(child, ...)
  local r = table.pack(hs.BuffSlot('BuffWindow', child, true, false, true, ...))
  return r
end
return 'ok'
)lua") == "ok");
    CHECK(run(L, "return details('Buff0').n") == "15");
    CHECK(run(L, "return details('Buff0')[14]") == "1800000"); // 300 ticks, not the 10 left
    CHECK(run(L, "return details('Buff0')[6]") == "3");        // this slot's own counters
    CHECK(run(L, "return details('Buff0')[15]") == "D");
    CHECK(run(L, "return details('Buff0')[10]") == "11"); // this slot's own hits
    CHECK(run(L, "return details('Buff1')[6]") == "nil"); // counters not sent for this slot: none shown
    CHECK(run(L, "return details('Buff1')[15]") == "nil");
    CHECK(run(L, "return details('Buff1')[10]") == "7");
    // without the fifth argument, PostDraw's rule: the counters summed over both copies, the hits of the last
    CHECK(run(L, "return select('#', hs.BuffSlot('BuffWindow', 'Buff0', true))") == "13");
    CHECK(run(L, "return (select(6, hs.BuffSlot('BuffWindow', 'Buff0', true)))") == "8");
    CHECK(run(L, "return (select(10, hs.BuffSlot('BuffWindow', 'Buff1', true)))") == "7");
    // with removal details too, the two come after the pet's entity and slot
    CHECK(run(L, "local r = table.pack(hs.BuffSlot('BuffWindow', 'Buff0', false, true, true)) return r.n .. ' ' .. r[8]") ==
          "9 1800000");

    // the nominal duration is never shorter than the ticks the server sent
    buffs[1].tics = 400;
    buffs[1].received_ms = net::GameConnection::now_ms();
    CHECK(run(L, "return details('Buff1')[14]") == "2400000");
    CHECK(run(L, "local d = details('Buff1') return d[14] >= d[2]") == "true");
    // a permanent buff has none
    buffs[1].tics = -1;
    CHECK(run(L, "return details('Buff1')[14]") == "nil");
    // without the character's formula, the ticks the server sent
    host.character = nullptr;
    CHECK(run(L, "return details('Buff0')[14]") == "60000");
    host.character = &character;

    // previousName: an unchanged name is the caller's own string, so polling makes none
    CHECK(run(L, R"lua(
local previous = (select(3, hs.BuffSlot('BuffWindow', 'Buff0')))
local function poll(prev)
  collectgarbage('collect')
  collectgarbage('stop')
  local before = collectgarbage('count')
  for _ = 1, 200 do
    local _, _, n = hs.BuffSlot('BuffWindow', 'Buff0', true, false, true, prev)
    assert(n == previous)
  end
  local grown = (collectgarbage('count') - before) * 1024
  collectgarbage('restart')
  return grown
end
local reused, fresh = poll(previous), poll(nil)
assert(fresh >= 200 * #previous, ('fresh %d bytes'):format(fresh))
assert(reused < 1024, ('reused %d bytes'):format(reused))
-- a different name passed is not returned
local _, _, other = hs.BuffSlot('BuffWindow', 'Buff0', false, false, false, 'Another name entirely')
assert(other == previous)
return 'ok'
)lua") == "ok");
    lua_close(L);
}

TEST_CASE("Hotbar activation sees a physical Shift chord that starts and ends in one frame") {
    test::ScratchDir scratch("hotbar_activation_modifiers");
    GameDir game_dir(scratch.path());
    net::GameConnection conn(game_dir, {});
    Config config;
    app::ActionsUi actions(config, scratch.path() / "hailstone.ini");
    constexpr int command = static_cast<int>(game::KeyCommand::HOT1_1);
    const game::KeyCombo chord{0x02, true, false, false}; // Shift+1
    REQUIRE(actions.keymap().bind(command, 1, chord));
    auto& store = actions.hot_buttons();
    store.set_paging_rules(0, {0, {5, -1, -1, -1, -1}});
    store.at(0, 5, 0) = {game::HotButtonType::MenuButton, static_cast<int>(game::MenuButton::ToggleView)};
    int toggles = 0;
    app::HotButtonHooks hooks;
    hooks.toggle_view = [&] { ++toggles; };
    actions.set_hooks(std::move(hooks));

    platform::InputState input; // no keys held at the end of the frame
    input.key_events = {{0x36, true, false}, {0x02, true, false}, {0x02, false, false}, {0x36, false, false}};
    actions.update_hotbar_paging(input, &conn);
    const auto events = actions.process_keys(input, true);
    const auto press = std::ranges::find_if(events, [](const auto& e) { return e.command == command && e.down; });
    REQUIRE(press != events.end());
    CHECK(press->key == chord);
    CHECK(store.page(0) == 0);
    actions.hot_button(conn, nullptr, {}, 0, 0, false, press->key);
    CHECK(toggles == 1);
    actions.hot_button(conn, nullptr, {}, 0, 0, true);
    CHECK(toggles == 1);

    input.key_down[0x2a] = true;
    actions.update_hotbar_paging(input, &conn);
    CHECK(store.page(0) == 5);
    actions.hot_button(conn, nullptr, {}, 0, 0, true);
    CHECK(toggles == 2);
    input.focused = false;
    actions.update_hotbar_paging(input, &conn);
    CHECK(store.page(0) == 0);
}

TEST_CASE("Lua hotbar paging saves starting rules and inspects other pages without navigating") {
    ImGuiContext* ctx = ImGui::CreateContext();
    {
        test::ScratchDir scratch("lua_hotbar_paging");
        const auto layout = scratch.path() / "UI.ini";
        game::HotButtonStore store;
        store.at(5, 0, 0) = {game::HotButtonType::MenuButton, 4, -1, -1, "", 0, "Starting action"};
        store.at(5, 4, 0) = {game::HotButtonType::MenuButton, 4, -1, -1, "", 0, "Another action"};
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.hot_buttons = &store;
        app::UiApi api(host);
        api.load_layout({}, layout, {});
        lua_State* L = luaL_newstate();
        luaL_openlibs(L);
        lua_newtable(L);
        api.register_functions(L);
        lua_setglobal(L, "hs");
        CHECK(run(L, R"(
local h = hs.UI.hotbars
hotbarPaging, hotbarContext = {}, {}
assert(rawequal(h.Paging(6, hotbarPaging), hotbarPaging))
assert(rawequal(h.Context(hotbarContext), hotbarContext))
assert(not h.Context().shift and not rawequal(h.Paging(6), h.Paging(6)))
local view = setmetatable({}, {__newindex = function() error('wrote into a view') end})
assert(not rawequal(h.Context(view), view) and not rawequal(h.Paging(6, view), view))
local slot = {}
assert(h.PageInfo(6, 5, 1, slot) == slot)
assert(slot.label == 'Another action')
assert(h.PageInfo(6, 5, 2, slot).kind == 'empty')
assert(slot.label == '')
assert(h.PageInfo(6, 0, 1) == nil and h.PageInfo(6, 5, 13) == nil)
assert(h.Info('HotButtonWnd6', 'HB_Button1').label == 'Starting action')
return h.Paging(6).effectivePage
)") == "1");
        // The settings revision moves with each change the bars' settings are read from, and only then.
        const std::string rev0 = run(L, "return hs.UI.hotbars.SettingsRevision()");
        CHECK(run(L, "return hs.UI.hotbars.SettingsRevision()") == rev0);
        CHECK(run(L, R"(
return hs.UI.hotbars.SetPaging(6, {
  defaultPage = 5, shiftPage = 2, ctrlPage = 3, altPage = 0, combatPage = 7, petPage = 10
})
)") == "nil");
        const std::string rev1 = run(L, "return hs.UI.hotbars.SettingsRevision()");
        CHECK(rev1 != rev0);
        CHECK(run(L, "return hs.UI.hotbars.SettingsRevision()") == rev1);
        CHECK(run(L, "hs.SetUiIni('Main', 'GlobalFadeDelay', '1500') return 'ok'") == "ok");
        const std::string rev2 = run(L, "return hs.UI.hotbars.SettingsRevision()");
        CHECK(rev2 != rev1);
        CHECK(run(L, "hs.SetUiIni('Main', 'GlobalFadeDelay', '1500') return 'ok'") == "ok"); // the same value
        CHECK(run(L, "return hs.UI.hotbars.SettingsRevision()") == rev2);
        CHECK(run(L, "return hs.UI.hotbars.Paging(6).basePage") == "5");
        store.set_paging_context({true, true, true, true, true});
        CHECK(run(L, "return hs.UI.hotbars.Paging(6).effectivePage") == "2");
        CHECK(run(L, R"(
local h = hs.UI.hotbars
assert(rawequal(h.Paging(6, hotbarPaging), hotbarPaging) and hotbarPaging.effectivePage == 2)
assert(rawequal(h.Context(hotbarContext), hotbarContext) and hotbarContext.shift and hotbarContext.ctrl)
return true
)") == "true");
        CHECK(api.click_child("HotButtonWnd6", "HB_PageDownButton", "left"));
        CHECK(run(L, "return hs.UI.hotbars.Paging(6).basePage") == "6");
        CHECK(store.page(5) == 1);
        store.set_paging_context({});
        CHECK(store.page(5) == 5);
        CHECK(run(L, "hs.UI.hotbars.Context(hotbarContext) return hotbarContext.shift") == "false");
        CHECK(run(L, R"(
return hs.UI.hotbars.SetPaging(6, {
  defaultPage = 4, shiftPage = 11, ctrlPage = 0, altPage = 0, combatPage = 0, petPage = 0
})
)") != "nil");
        CHECK(store.paging_rules(5).start == 4);
        CHECK(run(L, "return hs.UI.hotbars.SetSetting(6, 'PercentSize', 72)") == "true");
        CHECK(run(L, "return hs.UI.hotbars.Setting(6, 'PercentSize')") == "72");
        CHECK(run(L, "return hs.UI.hotbars.SetSetting(6, 'PercentSize', 39)") == "false");
        CHECK(run(L, "return hs.UI.hotbars.SetSetting(6, 'ShowSpinner', false)") == "true");
        api.save_layout();

        store.reset_pages();
        api.load_layout({}, layout, {});
        CHECK(store.page(5) == 4);
        CHECK(run(L, "return hs.UI.hotbars.Paging(6).petPage") == "10");
        CHECK(run(L, "return hs.UI.hotbars.Setting(6, 'ShowSpinner')") == "false");
        CHECK(run(L, "return hs.UI.hotbars.Setting(6, 'PercentSize')") == "72");
        CHECK(store.at(5, 0, 0).label == "Starting action");
        lua_close(L);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Lua hotbar action batches validate every original slot before saving cross-page moves") {
    ImGuiContext* ctx = ImGui::CreateContext();
    {
        test::ScratchDir scratch("lua_hotbar_action_batch");
        const auto hotbuttons = scratch.path() / "hotbuttons.ini";
        Config config;
        app::ActionsUi actions(config, scratch.path() / "hailstone.ini");
        actions.enter_zone(hotbuttons);
        auto& store = actions.hot_buttons();
        store.at(0, 0, 1) = {game::HotButtonType::MenuButton, 4, -1, -1, "", 0, "Sit"};
        store.at(2, 1, 9) = {game::HotButtonType::MenuButton, 8, -1, -1, "", 0, "View"};
        store.set_paging_rules(2, {1, {0, -1, -1, -1, -1}});
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.hot_buttons = &store;
        host.actions = &actions;
        app::UiApi api(host);
        lua_State* L = luaL_newstate();
        luaL_openlibs(L);
        lua_newtable(L);
        api.register_functions(L);
        lua_setglobal(L, "hs");
        REQUIRE(run(L, R"(
local h = hs.UI.hotbars
first = h.ActionSpec(1, 1, 2)
second = h.ActionSpec(3, 2, 10)
empty = h.ActionSpec(4, 10, 12)
assert(first and second and empty == '')
moves = {
  {from={1,1,2}, to={3,2,10}, fromSpec=first, toSpec=second},
  {from={3,2,10}, to={4,10,12}, fromSpec=second, toSpec=empty},
}
return h.SwapActions(moves, true)
)") == "true");
        CHECK(store.at(0, 0, 1).label == "Sit");
        CHECK_FALSE(std::filesystem::exists(hotbuttons));
        CHECK(run(L, R"(
moves[2].toSpec = 'stale'
local ok = hs.UI.hotbars.SwapActions(moves)
moves[2].toSpec = empty
return ok
)") == "false");
        CHECK(store.at(2, 1, 9).label == "View");
        CHECK(store.at(3, 9, 11).empty());
        CHECK(run(L, "local ok = hs.UI.hotbars.SwapActions(moves) return ok") == "true");
        CHECK(store.at(0, 0, 1).label == "View");
        CHECK(store.at(2, 1, 9).empty());
        CHECK(store.at(3, 9, 11).label == "Sit");
        CHECK(store.base_page(2) == 1);
        CHECK(store.paging_rules(2).overrides[0] == 0);
        CHECK(run(L, "local ok = hs.UI.hotbars.SwapActions(moves) return ok") == "false");
        IniFile ini;
        REQUIRE(ini.load(hotbuttons));
        CHECK(game::parse_hot_button(ini.get_string("HotButtons4", "Page10Button12")).label == "Sit");
        ini.set_int("BlockedSpells", "BlockedSpellID0", 5);
        REQUIRE(ini.save(hotbuttons));
        CHECK(run(L, R"(
local h = hs.UI.hotbars
local move = {from={1,1,2}, to={3,2,10}, fromSpec=h.ActionSpec(1,1,2), toSpec=h.ActionSpec(3,2,10)}
local ok = h.SwapActions({move})
return ok
)") == "false");
        CHECK(store.at(0, 0, 1).label == "View");
        lua_close(L);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Lua hotbar action batches: a social line's trailing blank is not a changed file") {
    ImGuiContext* ctx = ImGui::CreateContext();
    {
        test::ScratchDir scratch("lua_hotbar_action_blank");
        const auto hotbuttons = scratch.path() / "hotbuttons.ini";
        {
            std::ofstream out(hotbuttons, std::ios::binary);
            out << "[Socials]\nPage1Button1Name=Wave\nPage1Button1Line1=/wave \n";
        }
        Config config;
        app::ActionsUi actions(config, scratch.path() / "hailstone.ini");
        actions.enter_zone(hotbuttons);
        actions.hot_buttons().at(0, 0, 1) = {game::HotButtonType::MenuButton, 4, -1, -1, "", 0, "Sit"};
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.hot_buttons = &actions.hot_buttons();
        host.actions = &actions;
        app::UiApi api(host);
        lua_State* L = luaL_newstate();
        luaL_openlibs(L);
        lua_newtable(L);
        api.register_functions(L);
        lua_setglobal(L, "hs");
        // The file is read keeping the blank; its copy on disk is compared the same way, so the move goes through.
        CHECK(run(L, R"(
local h = hs.UI.hotbars
local move = {from={1,1,2}, to={1,1,3}, fromSpec=h.ActionSpec(1,1,2), toSpec=h.ActionSpec(1,1,3)}
local ok, err = h.SwapActions({move})
return tostring(ok) .. (err and (" " .. err) or "")
)") == "true");
        CHECK(actions.hot_buttons().at(0, 0, 2).label == "Sit");
        lua_close(L);
    }
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Actions: the skill picker lists Slam and saved Slam buttons work by the current form") {
    namespace mech = game::mechanics;
    test::ScratchDir scratch("slam_actions");
    GameDir game(scratch.path());
    net::GameConnection conn(game, {});
    auto& world = conn.world_for_test();
    world.player_id = 7;
    auto& player = world.spawns[world.player_id];
    player.id = world.player_id;
    player.race = 5; // High Elf

    mech::GameTables tables;
    mech::CharacterSheet sheet;
    sheet.race = player.race;
    sheet.class_id = 13; // Magician
    sheet.level = 1;
    mech::Character character(sheet, tables, [](std::int32_t) -> const game::SpellData* { return nullptr; });
    Config config;
    app::ActionsUi actions(config, scratch.path() / "hailstone.ini");
    auto& store = actions.hot_buttons();
    app::UiHost host;
    host.in_game = host.ui_ready = true;
    host.conn = &conn;
    host.character = &character;
    host.actions = &actions;
    host.hot_buttons = &store;
    host.skill_name = [&](std::uint32_t skill) { return actions.skill_label(conn, skill); };
    host.hot_button_label = [&](int bar, int button) { return actions.button_label(conn, store.current(bar, button)); };
    int presses = 0;
    host.run_button = [&](const game::HotButton&) { ++presses; };
    host.press_hot_button = [&](int, int, bool) { ++presses; };
    app::UiApi api(host);
    std::unique_ptr<lua_State, decltype(&lua_close)> lua(luaL_newstate(), lua_close);
    REQUIRE(lua.get() != nullptr);
    luaL_openlibs(lua.get());
    lua_newtable(lua.get());
    api.register_functions(lua.get());
    lua_setglobal(lua.get(), "hs");

    constexpr std::string_view window = "ActionsWindow", slot = "ACP_FirstAbilityButton";
    constexpr std::string_view picker = "SkillsSelectWindow", list = "SKSW_SkillSelectorList";
    const std::vector<std::string> empty{"(none)"};
    const std::vector<std::string> slam{"(none)", "Slam"};

    REQUIRE(api.click_child(window, slot, "right"));
    CHECK(api.list_texts(picker, list) == empty);
    player.race = 90; // Barbarian citizen form: listed from the innate slot alone, as RoF2's picker lists it
    CHECK(api.list_texts(picker, list) == slam);
    player.race = 2; // Barbarian illusion grants Slam to the same Magician
    REQUIRE(api.list_texts(picker, list) == slam);
    player.race = 5;
    CHECK_FALSE(api.click_list(picker, list, 1, 0)); // the previously displayed Slam row is gone
    player.race = 2;
    REQUIRE(api.list_texts(picker, list) == slam);
    REQUIRE(api.click_list(picker, list, 1, 0));
    CHECK(store.combat_skills[0] == mech::skill::kSlam);

    store.current(0, 0) = {game::HotButtonType::CombatSkill, 0};
    store.current(0, 1) = {game::HotButtonType::Skill, mech::skill::kSlam};
    constexpr auto read_hotbars = R"(
        return tostring(hs.HotButtonInfo('HotButtonWnd', 'HB_Button1').unavailable) .. ',' ..
               tostring(hs.HotButtonInfo('HotButtonWnd', 'HB_Button2').unavailable)
    )";
    player.race = 5; // illusion wears off
    CHECK(api.child_state(window, slot) == false);
    CHECK(api.child_text(window, slot) == "Slam");
    CHECK(run(lua.get(), read_hotbars) == "true,true");
    CHECK_FALSE(api.click_child(window, slot));
    CHECK(api.click_hot_button("HotButtonWnd", "HB_Button1"));
    CHECK(api.click_hot_button("HotButtonWnd", "HB_Button2"));
    CHECK(presses == 0);
    CHECK(api.click_child(window, slot, "right")); // can still reassign or clear
    CHECK(api.list_texts(picker, list) == empty);
    api.show(picker, false);

    player.race = 90; // the citizen form lists Slam but, without Bash, cannot use it: the saved buttons stay dimmed
    CHECK(api.child_state(window, slot) == false);
    CHECK(run(lua.get(), read_hotbars) == "true,true");
    CHECK_FALSE(api.click_child(window, slot));
    CHECK(api.click_hot_button("HotButtonWnd", "HB_Button1"));
    CHECK(presses == 0);

    player.race = 9; // Troll illusion re-enables the same saved assignments
    CHECK(api.child_state(window, slot) == true);
    CHECK(run(lua.get(), read_hotbars) == "false,false");
    CHECK(api.click_child(window, slot));
    CHECK(api.click_hot_button("HotButtonWnd", "HB_Button1"));
    CHECK(api.click_hot_button("HotButtonWnd", "HB_Button2"));
    CHECK(presses == 3);
    CHECK(store.combat_skills[0] == mech::skill::kSlam);
}

TEST_CASE("Lua slot reads: both packs' hot bars, spell gems and buff trays draw over them without script errors") {
    namespace fs = std::filesystem;
    for (const char* pack : {"modern", "gamepad"}) {
        INFO(pack);
        hailstone::test::ScratchDir scratch("lua_slot_info_packs");
        const fs::path dir = scratch.path();
        fs::create_directories(dir / "game");
        fs::copy(fs::path(__FILE__).parent_path().parent_path() / "ui" / pack, dir / pack, fs::copy_options::recursive);
        ImGuiContext* ctx = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 1.92: the atlas is built by NewFrame
        {
            GameDir game(dir / "game");
            net::GameConnection conn(game, {});
            conn.set_spell_table_for_test(spells());
            conn.world_for_test().player_id = 7;
            ui::ChatView view;
            game::HotButtonStore store;
            Config config;
            app::Gamepad gamepad(config, dir / "gamepad.ini");
            app::UiHost host;
            host.game = &game;
            host.conn = &conn;
            host.chat = &view;
            host.gamepad = &gamepad;
            host.hot_buttons = &store;
            host.in_game = host.ui_ready = true;
            app::UiApi api(host);
            ui::lua::LuaUi lua(dir / pack, dir / "ui.txt");
            lua.add_ui_api([&api](lua_State* L) {
                api.register_functions(L);
                lua_pushcfunction(L, [](lua_State* S) { lua_pushboolean(S, 1); return 1; });
                lua_setfield(L, -2, "InGame");
                hailstone::test::sync_ui_api_aliases(L);
            });
            api.load_layout(dir / "defaults.ini", dir / "UI_Test_Server.ini", {});
            auto frames = [&](int n) {
                for (int i = 0; i < n; ++i) {
                    ImGui::GetIO().DisplaySize = ImVec2(1600, 900);
                    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
                    api.begin_frame();
                    ImGui::NewFrame();
                    lua.frame();
                    ImGui::Render();
                }
            };
            frames(1);
            conn.receive_zone_packet_for_test(net::encode(net::MemorizeSpell{1, 201, net::kMemMemorize, 0}));
            net::BuffPacket bp;
            bp.entity_id = 7;
            bp.buff.effect_type = 2;
            bp.buff.spell_id = 300;
            bp.buff.duration = -2;
            bp.buff.num_hits = 2;
            for (std::uint32_t slot : {2u, 5u, 43u}) { // two buffs (a gap between) and a song
                bp.slot = slot;
                conn.receive_zone_packet_for_test(net::encode(bp));
            }
            bp.buff.spell_id = 200; // and one running out: its time left shows
            bp.buff.duration = 3;
            bp.slot = 7;
            conn.receive_zone_packet_for_test(net::encode(bp));
            store.social(0).name = "A long social name";
            store.social(0).color = 5;
            net::Item arrows;
            arrows.id = 8005;
            arrows.name = "Arrow";
            arrows.slot = net::ItemSlot::possessions(25);
            arrows.max_stack = 200;
            arrows.stack_count = 37;
            net::Item spare = arrows;
            spare.slot = net::ItemSlot::possessions(26);
            spare.stack_count = 137;
            conn.receive_zone_packet_for_test(net::encode_char_inventory({arrows, spare}));
            for (int bar : {0, 1}) {
                store.current(bar, 0) = {game::HotButtonType::Social, 0};
                store.current(bar, 0).label = store.social(0).name;
                store.current(bar, 2) = {game::HotButtonType::SpellGem, 1};
                store.current(bar, 4) = {game::HotButtonType::MenuButton, 4, -1, -1, "0000000000000000", 0, "Sit"};
            }
            store.current(0, 3) = {game::HotButtonType::InventorySlot, 25, -1, -1, "0000000000000000", 0, "Arrow"};
            // Only the first eight slots are mapped to the crossbar by default.
            store.current(1, 8) = {game::HotButtonType::InventorySlot, 26, -1, -1, "0000000000000000", 0, "Arrow"};
            lua_State* L = lua.state();
            for (const char* screen : {"HotButtonWnd", "HotButtonWnd2", "CastSpellWnd", "BuffWindow",
                                       "ShortDurationBuffWindow", "TargetWindow", "PetInfoWindow"}) {
                std::string show = std::string("hs.ShowWindow('") + screen + "', true)";
                REQUIRE(luaL_dostring(L, show.c_str()) == LUA_OK);
            }
            REQUIRE(luaL_dostring(L, R"lua(
hotbarText = {}
local draw = ui.DrawText
ui.DrawText = function(x, y, r, g, b, a, text, ...)
  if text == '37' or text == '137' then hotbarText[text] = true end
  return draw(x, y, r, g, b, a, text, ...)
end
)lua") == LUA_OK);
            frames(3);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
            CHECK(run(L, "return hotbarText['37'] and hotbarText['137']") == "true");
            // the social renamed, the gem forgotten: the records kept from frame to frame are read again
            store.social(0).name = "Hi";
            conn.receive_zone_packet_for_test(net::encode(net::MemorizeSpell{1, 201, net::kMemForget, 0}));
            frames(2);
            CHECK(ImGui::FindWindowByName("UI errors") == nullptr);
        }
        ImGui::DestroyContext(ctx);
    }
}

// hs.SetLuaSocial reads every field before it builds anything: a table whose __index raises changes nothing (and
// leaves no C++ string behind), and one whose __index gives the fields is read as before.
TEST_CASE("Lua socials: hs.SetLuaSocial reads a table's fields, metamethods included, before building the social") {
    ImGuiContext* ctx = ImGui::CreateContext();
    {
        hailstone::test::ScratchDir scratch("lua_set_social");
        GameDir game(scratch.path());
        net::GameConnection conn(game, {});
        game::HotButtonStore store;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.conn = &conn;
        host.hot_buttons = &store;
        app::UiApi api(host);
        lua_State* L = luaL_newstate();
        luaL_openlibs(L);
        lua_newtable(L);
        api.register_functions(L);
        lua_setglobal(L, "hs");
        CHECK(run(L, R"lua(
local ok, err = pcall(hs.SetLuaSocial, 0, setmetatable({name = 'a name past the short string buffer'},
                                                       {__index = function() error('boom') end}))
return tostring(ok) .. ' ' .. tostring(err):match('boom')
)lua") == "false boom");
        CHECK(store.social(0).name.empty());
        CHECK(run(L, R"lua(
return tostring(hs.SetLuaSocial(0, setmetatable({name = 'Proxy'}, {__index = function(t, k)
  if k == 'press' then return "mq.cmd('/sit')" end
  if k == 'color' then return 4 end
end})))
)lua") == "true");
        CHECK(store.social(0).name == "Proxy");
        CHECK(store.social(0).color == 4);
        CHECK(store.social(0).lua.press == "mq.cmd('/sit')");
        lua_close(L);
    }
    ImGui::DestroyContext(ctx);
}

// hs.LuaSocial's hash is kept per social while its code stays the same, and follows any change to the code, whoever
// makes it (hs.SetLuaSocial, or the store written directly as an import or the file does).
TEST_CASE("Lua socials: hs.LuaSocial's hash follows the code") {
    ImGuiContext* ctx = ImGui::CreateContext();
    {
        hailstone::test::ScratchDir scratch("lua_social_hash_cache");
        GameDir game(scratch.path());
        net::GameConnection conn(game, {});
        game::HotButtonStore store;
        app::UiHost host;
        host.in_game = host.ui_ready = true;
        host.conn = &conn;
        host.hot_buttons = &store;
        app::UiApi api(host);
        lua_State* L = luaL_newstate();
        luaL_openlibs(L);
        lua_newtable(L);
        api.register_functions(L);
        lua_setglobal(L, "hs");
        auto hash_of = [](const game::LuaSocial& l) { return to_hex(game::lua_social_hash(l)); };
        CHECK(run(L, "return hs.LuaSocial(3)") == "nil");
        CHECK(run(L, "return tostring(hs.SetLuaSocial(3, {name = 'Sit', press = \"mq.cmd('/sit')\"}))") == "true");
        const std::string sit = hash_of(game::LuaSocial{"mq.cmd('/sit')", ""});
        CHECK(run(L, "return hs.LuaSocial(3).hash") == sit);
        CHECK(run(L, "return hs.LuaSocial(3).hash") == sit);
        CHECK(run(L, "hs.SetLuaSocial(3, {name = 'Sit', press = \"mq.cmd('/sit')\", face = 'return {}'}) "
                     "return hs.LuaSocial(3).hash") == hash_of(game::LuaSocial{"mq.cmd('/sit')", "return {}"}));
        store.social(3).lua = game::LuaSocial{"mq.cmd('/stand')", ""};
        CHECK(run(L, "return hs.LuaSocial(3).hash") == hash_of(store.social(3).lua));
        store.social(3).lua = game::LuaSocial{"mq.cmd('/sit')", ""};
        CHECK(run(L, "return hs.LuaSocial(3).hash") == sit);
        // Each social has its own.
        store.social(4) = store.social(3);
        store.social(4).lua.press = "mq.cmd('/stand')";
        CHECK(run(L, "return hs.LuaSocial(4).hash") == hash_of(store.social(4).lua));
        CHECK(run(L, "return hs.LuaSocial(3).hash") == sit);
        lua_close(L);
    }
    ImGui::DestroyContext(ctx);
}
