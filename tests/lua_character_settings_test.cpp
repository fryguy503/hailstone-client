// The Lua UI's settings per character (src/ui/lua/lua_host.h LuaUi::set_character_settings): the window layout
// keys go to the character's file and fall back to the shared one; the other keys stay shared; the layout copy.
#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <imgui.h>
#include <lua.hpp>

#include "app/lua_ui.h"
#include "core/file_writer.h"
#include "core/log.h"
#include "game/eq_names.h"
#include "ui/lua/lua_host.h"
#include "scratch_dir.h"

namespace fs = std::filesystem;

namespace {
std::string run(lua_State* L, const std::string& code) {
    REQUIRE(luaL_dostring(L, code.c_str()) == LUA_OK);
    std::string v = lua_isstring(L, -1) ? lua_tostring(L, -1) : "nil";
    lua_settop(L, 0);
    return v;
}
std::string read(const fs::path& p) {
    std::ifstream f(p);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}
} // namespace

TEST_CASE("Class colors migrate raid overrides and stay with the character through resets and reloads") {
    using namespace hailstone;
    test::ScratchDir scratch("class_colors");
    const auto first = scratch.path() / "First.ini", second = scratch.path() / "Second.ini";
    // Legacy buttons 0 and 13 are Bard and Warrior respectively. Old clients seeded every missing key with -1.
    std::ofstream(first) << "[RaidWindow]\nClassColor0=-16711936\nClassColor13=-1\n"
                          "[ClassColors]\nColor2=16777216\nColor3=16777215\n";
    app::UiHost host;
    app::UiApi api(host);
    CHECK_FALSE(host.pick_class_color(1));
    CHECK_FALSE(host.class_colors.color(0).has_value());
    CHECK_FALSE(host.class_colors.color(17).has_value());
    api.load_layout({}, first, {});
    CHECK(host.class_colors.color(8) == 0x00ff00u);
    CHECK(host.class_colors.color(1) == game::chat_class_color(1));
    CHECK(host.class_colors.color(2) == game::chat_class_color(2));
    CHECK(host.class_colors.color(3) == 0xffffffu);

    const auto revision = host.class_colors.revision();
    REQUIRE(api.click_child("RaidOptionsWindow", "RAIDOPTIONS_ClassColor13", "left"));
    REQUIRE(host.color_pick);
    CHECK(host.color_pick->rgb == game::chat_class_color(1));
    host.color_pick->done(0xff000000u);
    CHECK(host.class_colors.color(1) == 0u);
    CHECK(host.class_colors.revision() > revision);
    REQUIRE(api.save_layout());
    CHECK(read(first).find("Color8=65280") != std::string::npos);

    api.load_layout({}, second, {});
    CHECK_FALSE(host.color_pick);
    for (std::uint32_t c = 1; c <= 16; ++c)
        CHECK(host.class_colors.color(c) == game::chat_class_color(c));

    api.load_layout({}, first, {});
    CHECK(host.class_colors.color(1) == 0u);
    CHECK(host.class_colors.color(8) == 0x00ff00u);
    REQUIRE(host.class_colors.reset(8));
    REQUIRE(api.save_layout());
    api.load_layout({}, first, {});
    CHECK(host.class_colors.color(1) == 0u);
    CHECK(host.class_colors.color(8) == game::chat_class_color(8));
    REQUIRE(host.class_colors.reset());
    REQUIRE(api.save_layout());
    api.load_layout({}, first, {});
    CHECK(host.class_colors.color(1) == game::chat_class_color(1));
    CHECK(host.class_colors.color(3) == game::chat_class_color(3));
}

TEST_CASE("Layout profiles: pack placement and chat settings restore without changing task or shared preferences") {
    using hailstone::ui::lua::LuaUi;
    hailstone::test::ScratchDir scratch("lua_named_layouts");
    const auto shared = scratch.path() / "pack.txt";
    const auto character = scratch.path() / "character" / "ui-pack.txt";
    std::ofstream(shared) << "hud.pos.GroupWindow=10,10\nchat.timestamps=off\npalette=Midnight\n";
    auto* ctx = ImGui::CreateContext();
    {
        LuaUi lua(scratch.path(), shared);
        lua.set_character_settings(character);
        REQUIRE(lua.set_setting("hotbar.vertical.HotButtonWnd", "1"));
        REQUIRE(lua.set_setting("chat.tabFont.2", "20"));
        const auto profile = lua.capture_layout_profile_settings();
        REQUIRE(lua.set_setting("tasks.tracked.12", "1"));
        REQUIRE(lua.set_setting("hud.pos.GroupWindow", "150,150"));
        REQUIRE(lua.set_setting("chat.timestamps", "on"));
        REQUIRE(lua.set_setting("hotbar.vertical.HotButtonWnd", "0"));
        REQUIRE(lua.set_setting("chat.tabFont.2", "30"));
        REQUIRE(lua.set_setting("hud.unlocked", "1"));
        REQUIRE(lua.apply_layout_profile_settings(profile + "tasks.tracked.12=0\npalette=Ember\n"));
        CHECK(lua.setting("hud.pos.GroupWindow") == "10,10");
        CHECK(lua.setting("chat.timestamps") == "off");
        CHECK(lua.setting("hotbar.vertical.HotButtonWnd") == "1");
        CHECK(lua.setting("chat.tabFont.2") == "20");
        CHECK(lua.setting("tasks.tracked.12") == "1");
        CHECK(lua.setting("hud.unlocked") == "1");
        CHECK(lua.setting("palette") == "Midnight");
        lua.set_character_settings({});
        CHECK(lua.setting("chat.tabFont.2").empty()); // the character's, not the shared file's
        lua.set_character_settings(character);
        CHECK(lua.setting("hotbar.vertical.HotButtonWnd") == "1");
        CHECK(lua.setting("chat.tabFont.2") == "20");
        CHECK(lua.setting("tasks.tracked.12") == "1");
    }
    CHECK(read(shared).find("chat.tabFont") == std::string::npos);
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Lua UI: the window layout per character, the other settings shared") {
    using hailstone::ui::lua::LuaUi;
    CHECK(LuaUi::character_setting("hud.pos.AAWindow"));
    CHECK(LuaUi::character_setting("hud.scale"));
    CHECK(LuaUi::character_setting("tasks.listw"));
    CHECK(LuaUi::character_setting("chat.tabFont.2")); // (a chat window's tab names' size, as its tabs are)
    CHECK_FALSE(LuaUi::character_setting("palette"));
    CHECK_FALSE(LuaUi::character_setting("book.sort"));
    // the item marks are the character's (its file is per server) but not its layout
    CHECK(LuaUi::character_setting("items.Anna.junk"));
    CHECK_FALSE(LuaUi::layout_setting("items.Anna.junk"));
    CHECK(LuaUi::layout_setting("hud.pos.AAWindow"));
    CHECK(LuaUi::character_setting("tasks.tracked.101"));
    CHECK(LuaUi::character_setting("tasks.tracker.visible"));
    CHECK(LuaUi::character_setting("tasks.tracker.collapsed.101"));
    CHECK(LuaUi::character_setting("tasks.section.101"));
    CHECK(LuaUi::character_setting("tasks.category"));
    CHECK_FALSE(LuaUi::layout_setting("tasks.tracked.101"));
    CHECK_FALSE(LuaUi::layout_setting("tasks.tracker.visible"));

    hailstone::test::ScratchDir scratch("lua_character_settings_test");
    const fs::path pack = scratch.path() / "pack", shared = scratch.path() / "shared.txt";
    const fs::path anna = scratch.path() / "anna" / "ui-pack.txt", bob = scratch.path() / "bob" / "ui-pack.txt";
    fs::create_directories(pack);
    std::ofstream(shared) << "hud.pos.AAWindow=10,10\npalette=Midnight\n";

    ImGuiContext* ctx = ImGui::CreateContext();
    {
        LuaUi lua(pack, shared);
        lua_State* L = lua.state();
        // before a character: the shared file
        CHECK(run(L, "return ui.GetSetting('hud.pos.AAWindow')") == "10,10");

        // a character with no layout of its own starts from the shared one; its changes are its own
        lua.set_character_settings(anna);
        CHECK(run(L, "return ui.GetSetting('hud.pos.AAWindow')") == "10,10");
        run(L, "ui.SetSetting('hud.pos.AAWindow', '50,60') ui.SetSetting('palette', 'Ember')");
        CHECK(run(L, "return ui.GetSetting('hud.pos.AAWindow')") == "50,60");

        // another character: the shared layout, the shared palette Anna changed
        lua.set_character_settings(bob);
        CHECK(read(anna) == "hud.pos.AAWindow=50,60\n");
        CHECK(run(L, "return ui.GetSetting('hud.pos.AAWindow')") == "10,10");
        CHECK(run(L, "return ui.GetSetting('palette')") == "Ember");
        run(L, "ui.SetSetting('hud.scale.AAWindow', '1.5')");

        // the layout copy: Anna's layout replaces Bob's; from no character, the shared layout
        lua.copy_character_layout(anna);
        CHECK(read(bob) == "hud.pos.AAWindow=50,60\n");
        CHECK(run(L, "return ui.GetSetting('hud.scale.AAWindow') or 'none'") == "none");
        lua.copy_character_layout({});
        CHECK(run(L, "return ui.GetSetting('hud.pos.AAWindow')") == "10,10");

        lua.set_character_settings(anna);
        CHECK(run(L, "return ui.GetSetting('hud.pos.AAWindow')") == "50,60");
        lua.set_character_settings({});
        CHECK(run(L, "return ui.GetSetting('hud.pos.AAWindow')") == "10,10");
    }
    // the shared file kept the shared layout and took the palette (written when the UI closed)
    CHECK(read(shared) == "hud.pos.AAWindow=10,10\npalette=Ember\n");
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Lua UI: item marks kept per server and character, and a layout copy leaves them") {
    using hailstone::ui::lua::LuaUi;
    hailstone::test::ScratchDir scratch("lua_character_items_test");
    const fs::path pack = scratch.path() / "pack", shared = scratch.path() / "shared.txt";
    // the same name on two servers: one file each (servers/<profile>/<character>/ui-<pack>.txt)
    const fs::path here = scratch.path() / "srvA" / "anna" / "ui-pack.txt";
    const fs::path there = scratch.path() / "srvB" / "anna" / "ui-pack.txt";
    fs::create_directories(pack);
    // marks from before they were per server: read until the character next changes them
    std::ofstream(shared) << "items.Anna.junk=7\n";

    ImGuiContext* ctx = ImGui::CreateContext();
    {
        LuaUi lua(pack, shared);
        lua_State* L = lua.state();
        lua.set_character_settings(here);
        CHECK(run(L, "return ui.GetSetting('items.Anna.junk')") == "7");
        run(L, "ui.SetSetting('items.Anna.junk', '7,9') ui.SetSetting('hud.pos.AAWindow', '1,2')");

        lua.set_character_settings(there);
        CHECK(read(here) == "hud.pos.AAWindow=1,2\nitems.Anna.junk=7,9\n");
        CHECK(run(L, "return ui.GetSetting('items.Anna.junk')") == "7"); // not the other server's marks
        run(L, "ui.SetSetting('items.Anna.junk', '3')");

        // copying the other character's layout brings its window keys, not its marks, and keeps this one's
        lua.copy_character_layout(here);
        CHECK(read(there) == "hud.pos.AAWindow=1,2\nitems.Anna.junk=3\n");
        lua.set_character_settings({});
    }
    CHECK(read(shared) == "items.Anna.junk=7\n");
    ImGui::DestroyContext(ctx);
}

TEST_CASE("Lua UI: spell favorites follow the character, even when hidden or after a layout copy") {
    using hailstone::ui::lua::LuaUi;
    hailstone::test::ScratchDir scratch("lua_character_spells_test");
    const auto pack = scratch.path() / "pack", shared = scratch.path() / "shared.txt";
    const auto first = scratch.path() / "first.txt", second = scratch.path() / "second.txt";
    fs::create_directories(pack);
    std::ofstream(shared) << "spellbar.stars=123\nspellbar.favorites=1\n";
    ImGuiContext* context = ImGui::CreateContext();
    {
        LuaUi lua(pack, shared);
        lua.set_character_settings(first);
        CHECK(lua.setting("spellbar.stars").empty());
        CHECK(lua.setting("spellbar.favorites").empty());
        lua.set_setting("spellbar.stars", "200,201");
        lua.set_setting("spellbar.favorites", "1");
        lua.set_character_settings(second);
        CHECK(lua.setting("spellbar.stars").empty());
        lua.set_setting("spellbar.stars", "345");
        lua.set_setting("spellbar.favorites", "0");
        lua.copy_character_layout(first);
        CHECK(lua.setting("spellbar.stars") == "345");
        CHECK(lua.setting("spellbar.favorites") == "0");
        lua.set_character_settings(first);
        CHECK(lua.setting("spellbar.stars") == "200,201");
        CHECK(lua.setting("spellbar.favorites") == "1");
    }
    ImGui::DestroyContext(context);
}

TEST_CASE("Lua UI: tracked objectives and journal sections are per character and not copied with a layout") {
    using hailstone::ui::lua::LuaUi;
    hailstone::test::ScratchDir scratch("lua_character_tasks_test");
    const auto pack = scratch.path() / "pack", shared = scratch.path() / "shared.txt";
    const auto first = scratch.path() / "first.txt", second = scratch.path() / "second.txt";
    fs::create_directories(pack);
    std::ofstream(shared) << "tasks.tracked.999=1\ntasks.tracker.visible=0\n"
                            "achievements.tracked=999\nachievements.collapsed.101=1\n";
    ImGuiContext* context = ImGui::CreateContext();
    {
        LuaUi lua(pack, shared);
        lua_State* L = lua.state();
        lua.set_character_settings(first);
        CHECK(run(L, "return ui.GetSetting('tasks.tracked.999')") == "nil");
        CHECK(run(L, "return ui.GetSetting('tasks.tracker.visible')") == "nil");
        CHECK(run(L, "return ui.GetSetting('achievements.tracked')") == "nil");
        CHECK(run(L, "return ui.GetSetting('achievements.collapsed.101')") == "nil");
        run(L, R"lua(
            ui.SetSetting('tasks.tracked.101', '1')
            ui.SetSetting('tasks.tracker.visible', '1')
            ui.SetSetting('tasks.tracker.collapsed.101', '1')
            ui.SetSetting('tasks.section.101', 'rewards')
            ui.SetSetting('tasks.category', 'shared')
            ui.SetSetting('achievements.tracked', '101,4294967295')
            ui.SetSetting('achievements.collapsed.101', '1')
            ui.SetSetting('hud.pos.QuestTracker', '20,30')
        )lua");
        lua.set_character_settings(second);
        CHECK(run(L, "return ui.GetSetting('tasks.tracked.101')") == "nil");
        CHECK(run(L, "return ui.GetSetting('tasks.category')") == "nil");
        CHECK(run(L, "return ui.GetSetting('achievements.tracked')") == "nil");
        CHECK(run(L, "return ui.GetSetting('achievements.collapsed.101')") == "nil");
        run(L, "ui.SetSetting('tasks.tracked.201', '1'); ui.SetSetting('achievements.tracked', '201')");
        lua.copy_character_layout(first);
        CHECK(run(L, "return ui.GetSetting('hud.pos.QuestTracker')") == "20,30");
        CHECK(run(L, "return ui.GetSetting('tasks.tracked.201')") == "1");
        CHECK(run(L, "return ui.GetSetting('achievements.tracked')") == "201");
        CHECK(run(L, "return ui.GetSetting('achievements.collapsed.101')") == "nil");
        CHECK(run(L, "return ui.GetSetting('tasks.tracked.101')") == "nil");
        CHECK(run(L, "return ui.GetSetting('tasks.section.101')") == "nil");
        lua.set_character_settings(first);
        CHECK(run(L, "return ui.GetSetting('tasks.tracked.101')") == "1");
        CHECK(run(L, "return ui.GetSetting('tasks.tracker.collapsed.101')") == "1");
        CHECK(run(L, "return ui.GetSetting('tasks.section.101')") == "rewards");
        CHECK(run(L, "return ui.GetSetting('tasks.category')") == "shared");
        CHECK(run(L, "return ui.GetSetting('achievements.tracked')") == "101,4294967295");
        CHECK(run(L, "return ui.GetSetting('achievements.collapsed.101')") == "1");
        // Returning tracked objectives to their defaults removes their stored keys.
        run(L, R"lua(
            ui.SetSetting('tasks.tracked.101', '0')
            ui.SetSetting('tasks.tracker.collapsed.101', '0')
            ui.SetSetting('tasks.section.101', 'objectives')
            ui.SetSetting('tasks.tracker.visible', '0')
            ui.SetSetting('achievements.tracked', '')
            ui.SetSetting('achievements.collapsed.101', '0')
        )lua");
        CHECK(run(L, "return ui.GetSetting('tasks.tracked.101')") == "nil");
        CHECK(run(L, "return ui.GetSetting('tasks.section.101')") == "nil");
        CHECK(run(L, "return ui.GetSetting('achievements.tracked')") == "nil");
        CHECK(run(L, "return ui.GetSetting('achievements.collapsed.101')") == "nil");
        lua.set_character_settings(second);
    }
    ImGui::DestroyContext(context);
    std::ifstream in(first);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(text.find("tasks.tracked.101") == std::string::npos);
    CHECK(text.find("tasks.tracker.collapsed.101") == std::string::npos);
    CHECK(text.find("tasks.section.101") == std::string::npos);
    CHECK(text.find("tasks.tracker.visible=0") != std::string::npos);
    CHECK(text.find("tasks.category=shared") != std::string::npos);
    CHECK(text.find("achievements.tracked") == std::string::npos);
    CHECK(text.find("achievements.collapsed.101") == std::string::npos);
}

TEST_CASE("Lua UI: a box's display is fed the character's settings, sends its own to the box and saves none") {
    using hailstone::ui::lua::LuaUi;
    hailstone::test::ScratchDir scratch("lua_fed_settings");
    const auto shared = scratch.path() / "pack.txt";
    const auto character = scratch.path() / "character" / "ui-pack.txt";
    std::filesystem::create_directories(character.parent_path());
    std::ofstream(shared) << "palette=Midnight\n";
    std::ofstream(character) << "hud.pos.GroupWindow=10,10\n";
    auto* ctx = ImGui::CreateContext();
    {
        LuaUi lua(scratch.path(), shared);
        std::vector<std::pair<std::string, std::string>> sent;
        lua.feed_character_settings([&](std::string_view k, std::string_view v) { sent.emplace_back(k, v); });
        lua.set_character_settings(character); // (fed: the box's stand, the file is not read)
        CHECK(lua.setting("hud.pos.GroupWindow").empty());
        // The box's, whole, then a change and a key gone.
        const std::vector<std::pair<std::string, std::string>> whole = {{"hud.pos.GroupWindow", "300,40"},
                                                                         {"hud.pos.TargetWindow", "5,5"}};
        lua.take_character_settings(whole, true);
        CHECK(lua.setting("hud.pos.GroupWindow") == "300,40");
        const std::vector<std::pair<std::string, std::string>> changes = {{"hud.pos.TargetWindow", ""},
                                                                           {"items.lock.5", "1"}};
        lua.take_character_settings(changes, false);
        CHECK(lua.setting("hud.pos.TargetWindow").empty());
        CHECK(lua.setting("items.lock.5") == "1");
        // A HUD window moved here: shown at once, sent to the box, never saved; a shared key stays the display's.
        REQUIRE(lua.set_setting("hud.pos.GroupWindow", "320,40"));
        CHECK(lua.setting("hud.pos.GroupWindow") == "320,40");
        REQUIRE(sent.size() == 1);
        CHECK(sent[0] == std::pair<std::string, std::string>{"hud.pos.GroupWindow", "320,40"});
        REQUIRE(lua.set_setting("palette", "Ember"));
        CHECK(sent.size() == 1);
        CHECK(lua.character_settings().size() == 2);
        // The feed ends: the character's file again, untouched.
        lua.feed_character_settings(nullptr);
        CHECK(lua.setting("hud.pos.GroupWindow") == "10,10");
    }
    ImGui::DestroyContext(ctx);
    CHECK(read(character) == "hud.pos.GroupWindow=10,10\n");
}

TEST_CASE("Lua UI: a box sends a pack-wide setting its windows set to its display, which saves it") {
    using hailstone::ui::lua::LuaUi;
    hailstone::test::ScratchDir scratch("lua_box_shared_settings");
    const auto shared = scratch.path() / "pack.txt";
    std::ofstream(shared) << "palette=Midnight\n";
    const auto told = [] {
        std::string lines(std::size_t{1} << 16, '\0');
        lines.resize(hailstone::log::copy_recent_lines(lines.data(), lines.size()));
        std::size_t n = 0;
        for (auto at = lines.find("pack-wide setting aa.test.columns"); at != std::string::npos;
             at = lines.find("pack-wide setting aa.test.columns", at + 1))
            ++n;
        return n;
    };
    const std::size_t before = told();
    std::vector<std::pair<std::string, std::string>> sent;
    bool display = true;
    auto* ctx = ImGui::CreateContext();
    {
        LuaUi lua(scratch.path(), shared);
        lua.send_shared_settings([&](std::string_view key, std::string_view value) {
            if (display) sent.emplace_back(key, value);
            return display;
        });
        REQUIRE(lua.set_setting("aa.test.columns", "3"));
        CHECK(lua.setting("aa.test.columns") == "3");
        REQUIRE(sent.size() == 1);
        CHECK(sent[0] == std::pair<std::string, std::string>{"aa.test.columns", "3"});
        CHECK(told() == before); // (sent: nothing to say)
        // No display to keep it: for this run only, said once.
        display = false;
        REQUIRE(lua.set_setting("aa.test.columns", "4"));
        REQUIRE(lua.set_setting("aa.test.columns", "5"));
        CHECK(lua.setting("aa.test.columns") == "5");
        CHECK(told() == before + 1);
        // A character's setting is not the pack's: never sent (it is the box's own).
        REQUIRE(lua.set_setting("hud.pos.GroupWindow", "10,10"));
        CHECK(sent.size() == 1);
    }
    ImGui::DestroyContext(ctx);
    CHECK(read(shared) == "palette=Midnight\n"); // (the box never writes the display's file)
    // The display's side: set and saved as its own windows set it; a character's key refused.
    ctx = ImGui::CreateContext();
    {
        LuaUi display_ui(scratch.path(), shared);
        CHECK(display_ui.set_shared_setting("aa.test.columns", "3"));
        CHECK(display_ui.setting("aa.test.columns") == "3");
        CHECK_FALSE(display_ui.set_shared_setting("hud.pos.GroupWindow", "10,10"));
    }
    ImGui::DestroyContext(ctx);
    hailstone::core::file_writer().flush();
    CHECK(read(shared).find("aa.test.columns=3") != std::string::npos);
}
